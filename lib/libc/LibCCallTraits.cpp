//===- LibCCallTraits.cpp - libc/POSIX call trait lookup ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// libc/POSIX variadic, control-flow, and memory call trait recognition.
///
//===----------------------------------------------------------------------===//

#include "LibCVariantRows.h"

#include "neverd/Common.h"
#include "neverd/libc/LibCFortify.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LinuxKernelNoReturn.h"
#include "neverd/libc/NoReturnLoadedTarget.h"
#include "neverd/libc/StackProbeIndex.h"
#include "neverd/libc/WindowsCRT.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFStackProbe.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/support/ConstantNames.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Path.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <set>
#include <string_view>

namespace neverd::libc {
namespace {

// --- Variadic / va_list signature tables ---
//
// Most of the printf/scanf family's fixed-parameter count follows from the name
// suffix and is computed by pattern below; the handful of irregular cases that
// cannot be patterned live in the declarative tables here, kept table-driven in
// the same style as the kXxxArity tables rather than scattered as inline string
// comparisons inside varArgFixedCount/isVaListConsumer.

unsigned fortifiedChkFixedCount(std::string_view Core) {
  return llvm::StringSwitch<unsigned>(Core)
#define LIBC_FORTIFIED_CHK_FIXED(Name, Count) .Case(Name, Count)
#include "neverd/libc/LibCFortifiedChkFixed.inc"
#undef LIBC_FORTIFIED_CHK_FIXED
      .Default(0);
}

/// The category of each fixed parameter of the irregular variadic routine
/// \p Name, or none for any other routine.
llvm::ArrayRef<VarArgFixedParamKind>
irregularVarArgFixedKinds(std::string_view Name) {
  using enum VarArgFixedParamKind;
#define LIBC_IRREGULAR_VARARG(Routine, ...)                                    \
  if (Name == Routine) {                                                       \
    static constexpr VarArgFixedParamKind Kinds[] = {__VA_ARGS__};             \
    return Kinds;                                                              \
  }
#include "neverd/libc/LibCIrregularVarArg.inc"
#undef LIBC_IRREGULAR_VARARG
  return {};
}

/// The standard routine whose arguments a C library's variant \p Name takes
/// or implements, without leading underscores: glibc's ISO C conforming
/// alias `__isoc99_scanf` takes scanf's, and the Universal CRT's
/// `__stdio_common_vfprintf` implements vfprintf.  Otherwise \p Name itself.
std::string_view isoAliasTarget(std::string_view Name) {
  const std::string_view Bare = stripLeadingUnderscores(Name);
  for (const std::string_view Prefix : kIsoAliasPrefixes)
    if (Bare.starts_with(Prefix))
      return Bare.substr(Prefix.size());
  for (const auto Prefix : kUCRTCommonPrefixes)
    if (Bare.starts_with(Prefix)) {
      std::string_view Routine = Bare.substr(Prefix.size());
      for (const auto Suffix : kUCRTCommonSuffixes)
        if (Routine.ends_with(Suffix))
          Routine.remove_suffix(Suffix.size());
      return Routine;
    }
  return Name;
}

/// Windows' legacy/kernel and ISO wide formatters have different fixed
/// prefixes under the same name. Only the actual declaration can choose one.
bool wideFormatNeedsDeclaration(std::string_view Name, LibCVariant Variant) {
  if (Variant != LibCVariant::Windows)
    return false;
  Name = stripLeadingUnderscores(Name);
  return Name == "swprintf" || Name == "vswprintf";
}

} // anonymous namespace

unsigned varArgFixedCount(std::string_view Name, LibCVariant Variant) {
  Name = routineOfSymbol(Name, Variant);
  if (Variant == LibCVariant::Windows)
    if (const auto *Prototype = libcPrototype(Name, BinaryFormat::COFF))
      return Prototype->Variadic ? Prototype->ParamCount : 0;
  if (const std::string_view Routine = largeFileRoutine(Name); !Routine.empty())
    Name = Routine;
  if (const std::string_view Standard = isoAliasTarget(Name); Standard != Name)
    return varArgFixedCount(Standard, Variant);
  if (wideFormatNeedsDeclaration(Name, Variant))
    return 0;
  Name = stripLeadingUnderscores(Name);
  if (Variant != LibCVariant::GNU)
    if (const auto Kinds =
            variant_rows::variadic(stripLeadingUnderscores(Name), Variant))
      return Kinds->size();
  // Modern Darwin linkers specialize Objective-C dispatch through local
  // `_objc_msgSend$<selector>` stubs.  The stub materializes `_cmd` in x1,
  // while the caller supplies the receiver in x0 and one argument per colon
  // starting at x2.  Model the colon-counted prefix as fixed and leave an
  // ellipsis after it: ordinary methods simply pass no tail, while methods
  // such as stringWithFormat: preserve their true stack-passed varargs.
  constexpr std::string_view ObjCMsgSendPrefix = "objc_msgSend$";
  if (Name.starts_with(ObjCMsgSendPrefix)) {
    std::string_view Selector = Name.substr(ObjCMsgSendPrefix.size());
    if (Selector.empty())
      return 0;
    unsigned Fixed = 2; // receiver and linker-supplied _cmd
    for (char C : Selector)
      if (C == ':')
        ++Fixed;
    return Fixed;
  }

  // A routine that takes its further arguments as a va_list is not variadic,
  // whatever its name ends in: obstack_vprintf, Darwin's __svfscanf.
  if (isVaListConsumer(stripLeadingUnderscores(Name)))
    return 0;

  // Fortified _FORTIFY_SOURCE variants: __<core>_chk.  clang emits these for
  // the buffer-bounded printf family when the destination size is known
  // (default on macOS / glibc).  The caller has stripped at most one leading
  // '_' (a Mach-O symbol prefix), so the name arrives as "__snprintf_chk"
  // (Mach-O) or
  // "_snprintf_chk" (ELF over-strip); normalize by dropping every leading
  // underscore, then map the core name through LibCFortifiedChkFixed.inc.
  if (Name.ends_with("_chk")) {
    std::string_view Core = Name.substr(0, Name.size() - 4);
    while (!Core.empty() && Core.front() == '_')
      Core.remove_prefix(1);
    // v*_chk take a va_list, not "...", so they are not variadic.
    if (!Core.empty() && Core.front() == 'v')
      return 0;
    return fortifiedChkFixedCount(Core);
  }

  // Library-specific formatters may put the capacity before the buffer or
  // return an allocated string. Their exact prefix owns its argument order.
  if (auto Kinds = irregularVarArgFixedKinds(Name); !Kinds.empty())
    return Kinds.size();

  // The *printf / *scanf families: the fixed-parameter count follows from the
  // name suffix (covers printf, fprintf, snprintf, the wide w* forms, and
  // platform variants like _snprintf / swprintf).
  if (Name.ends_with("printf") || Name.ends_with("scanf")) {
    // v*printf / v*scanf take a va_list, NOT "..." — they are not variadic.
    if (Name.starts_with('v') && (Name.substr(1).ends_with("printf") ||
                                  Name.substr(1).ends_with("scanf")))
      return 0;
    // "printf" / "scanf" (and the wide w* forms) alone → 1 fixed (format
    // string).
    if (unsigned Count = llvm::StringSwitch<unsigned>(Name)
#define LIBC_VARARG_FORMAT_NAME(Name, FixedCount) .Case(Name, FixedCount)
#include "neverd/libc/LibCVarArgFormatNames.inc"
#undef LIBC_VARARG_FORMAT_NAME
                             .Default(0))
      return Count;
    // "snprintf", "snwprintf", "swprintf" → 3 fixed (buf + size + fmt).  C99
    // swprintf has the same signature shape as snprintf.
    if (Name.substr(0, 2) == "sn" || Name == "swprintf")
      return 3;
    // "fprintf", "fscanf", "sprintf", "sscanf", "dprintf", "asprintf", … → 2.
    return 2;
  }

  return 0;
}

VarArgFixedParamKind varArgFixedParamKind(std::string_view Name, unsigned Index,
                                          LibCVariant Variant) {
  Name = routineOfSymbol(Name, Variant);
  if (Variant == LibCVariant::Windows)
    if (const auto *Prototype = libcPrototype(Name, BinaryFormat::COFF)) {
      if (!Prototype->Variadic || Index >= Prototype->ParamCount)
        return VarArgFixedParamKind::Unknown;
      const auto Type = Prototype->Params[Index];
      return isPointerType(Type)    ? VarArgFixedParamKind::Pointer
             : isFloatingType(Type) ? VarArgFixedParamKind::Unknown
                                    : VarArgFixedParamKind::Integer;
    }
  Name = isoAliasTarget(stripLeadingUnderscores(Name));
  if (Variant != LibCVariant::GNU)
    if (const auto Kinds = variant_rows::variadic(Name, Variant))
      return Index < Kinds->size() ? (*Kinds)[Index]
                                   : VarArgFixedParamKind::Unknown;
  if (auto Kinds = irregularVarArgFixedKinds(Name); !Kinds.empty())
    return Index < Kinds.size() ? Kinds[Index] : VarArgFixedParamKind::Unknown;
  const unsigned FixedCount = varArgFixedCount(Name, Variant);
  if (Index >= FixedCount)
    return VarArgFixedParamKind::Unknown;

  constexpr std::string_view ObjCMsgSendPrefix = "objc_msgSend$";
  if (Name.starts_with(ObjCMsgSendPrefix)) {
    // The receiver and linker-supplied _cmd are pointers.  Selector arguments
    // can be arbitrary scalars, pointers, or aggregates, so retain the type
    // recovered from their actual registers.
    return Index < 2 ? VarArgFixedParamKind::Pointer
                     : VarArgFixedParamKind::Unknown;
  }

  if (Name.ends_with("_chk")) {
    std::string_view Core = Name.substr(0, Name.size() - 4);
    while (!Core.empty() && Core.front() == '_')
      Core.remove_prefix(1);

    if (Core == "printf")
      return Index == 0 ? VarArgFixedParamKind::Integer
                        : VarArgFixedParamKind::Pointer;
    if (Core == "fprintf" || Core == "asprintf")
      return Index == 1 ? VarArgFixedParamKind::Integer
                        : VarArgFixedParamKind::Pointer;
    if (Core == "dprintf")
      return Index < 2 ? VarArgFixedParamKind::Integer
                       : VarArgFixedParamKind::Pointer;
    if (Core == "sprintf")
      return Index == 0 || Index == 3 ? VarArgFixedParamKind::Pointer
                                      : VarArgFixedParamKind::Integer;
    if (Core == "snprintf")
      return Index == 0 || Index == 4 ? VarArgFixedParamKind::Pointer
                                      : VarArgFixedParamKind::Integer;
    return VarArgFixedParamKind::Unknown;
  }

  if (Name.ends_with("printf") || Name.ends_with("scanf")) {
    if (FixedCount == 1)
      return VarArgFixedParamKind::Pointer;
    if (FixedCount == 3)
      return Index == 1 ? VarArgFixedParamKind::Integer
                        : VarArgFixedParamKind::Pointer;
    if (FixedCount == 2) {
      // dprintf's file descriptor is the only scalar first parameter in the
      // ordinary two-fixed-parameter printf/scanf family.
      if (Name == "dprintf" && Index == 0)
        return VarArgFixedParamKind::Integer;
      return VarArgFixedParamKind::Pointer;
    }
  }

  return VarArgFixedParamKind::Unknown;
}

bool isVaListConsumer(std::string_view Name) {
  Name = isoAliasTarget(Name);
  // Fortified __v*_chk forms (e.g. __vsnprintf_chk) take a va_list just like
  // their plain v* base; strip the suffix and fall through to the v* check.
  if (Name.ends_with("_chk"))
    Name = Name.substr(0, Name.size() - 4);
  // The v-prefixed printf/scanf family: the trailing argument is a va_list, so
  // any function that routes its own varargs into one of these is variadic.
  if (Name.starts_with('v') &&
      (Name.ends_with("printf") || Name.ends_with("scanf")))
    return true;
  // Irregular va_list consumers (no printf/scanf suffix).
  return llvm::StringSwitch<bool>(Name)
#define LIBC_VA_LIST_CONSUMER(Name) .Case(Name, true)
#include "neverd/libc/LibCVaListConsumers.inc"
#undef LIBC_VA_LIST_CONSUMER
      .Default(false);
}

namespace {
/// A parameter of a routine, by its position.
struct RoutineParameter {
  std::string_view Name;
  unsigned Index;
};

/// The name of a row that names its routine as its header declares it
/// (`__fwriting`), as lookups ask for it: stripLeadingUnderscores of it.
constexpr auto kBareName = [](const auto &Row) {
  const std::string_view Name = Row.Name;
  return Name.substr(std::min(Name.find_first_not_of('_'), Name.size()));
};

/// The positions that \p Rows lists of each routine as a mask, at the row
/// its name finds in \p Names.
template <typename Mask, const auto &Rows, typename NamesT>
constexpr auto parameterMasks(NamesT Names) {
  std::array<Mask, std::size(Rows)> Masks{};
  // MSVC binds the range-for temporary to a pointer to the template array.
  for (size_t I = 0; I < std::size(Rows); ++I) {
    const auto &Row = Rows[I];
    Masks[Names.find(kBareName(Row))] |= Mask(1) << Row.Index;
  }
  return Masks;
}

constexpr RoutineParameter kStringParams[] = {
#define LIBC_STRING_PARAM(Name, Index) {Name, Index},
#include "neverd/libc/LibCStringParams.inc"
#undef LIBC_STRING_PARAM
};
constexpr auto kStringParamNames = constantNames<kStringParams>(kBareName);
static_assert(std::ranges::all_of(
    kStringParams, [](unsigned Index) { return Index < 8; },
    &RoutineParameter::Index));
constexpr auto kStringParamMasks =
    parameterMasks<uint8_t, kStringParams>(kStringParamNames);

// A row names the routine as its header declares it (`__fwriting`); the
// lookup ignores leading underscores on both sides, as the variant rows'.
// A large-file routine takes its strings where its routine does.
std::string_view stringParamRoutine(std::string_view Name) {
  const std::string_view Bare = stripLeadingUnderscores(Name);
  if (const std::string_view Routine = largeFileRoutine(Bare); !Routine.empty())
    return Routine;
  return Bare;
}
} // namespace

bool isCStringParameter(std::string_view Name, unsigned Index) {
  return Index < 8 && (cStringParameters(Name) >> Index & 1);
}

uint8_t cStringParameters(std::string_view Name) {
  const size_t Row = kStringParamNames.find(stringParamRoutine(Name));
  return Row == kStringParamNames.size() ? 0 : kStringParamMasks[Row];
}

namespace {
struct ParameterShapesRow {
  std::string_view Name;
  std::string_view Shapes;
};
constexpr ParameterShapesRow kParameterShapes[] = {
#define LIBC_PARAMETER_SHAPES(Name, Shapes) {Name, Shapes},
#include "neverd/libc/LibCParameterShapes.inc"
#undef LIBC_PARAMETER_SHAPES
};
constexpr auto kParameterShapeNames =
    constantNames<kParameterShapes>(kBareName);
constexpr auto kParameterShapeTexts = constantTexts<kParameterShapes>(
    [](const ParameterShapesRow &Row) { return Row.Shapes; });
} // namespace

std::string_view libcParameterShapes(std::string_view Name,
                                     LibCVariant Variant) {
  if (Variant != LibCVariant::GNU)
    return {};
  // A large-file routine takes what its routine takes: on an LP64 target the
  // offsets are as wide.
  std::string_view Bare =
      stripLeadingUnderscores(routineOfSymbol(Name, Variant));
  if (const std::string_view Routine = largeFileRoutine(Bare); !Routine.empty())
    Bare = Routine;
  const size_t Row = kParameterShapeNames.find(Bare);
  return Row == kParameterShapeNames.size() ? std::string_view()
                                            : kParameterShapeTexts.at(Row);
}

std::optional<std::string_view> functionPointerParameter(std::string_view Name,
                                                         unsigned Index,
                                                         LibCVariant Variant) {
  struct FunctionPointerParam {
    std::string_view Name;
    unsigned Index;
    std::string_view Type;
  };
  static constexpr FunctionPointerParam FunctionPointerParams[] = {
#define LIBC_FUNCTION_POINTER_PARAM(Name, Index, Type) {Name, Index, Type},
#include "neverd/libc/LibCFunctionPointerParams.inc"
#undef LIBC_FUNCTION_POINTER_PARAM
  };
  // A large-file routine has rows of its own: its function's type names the
  // large-file records (scandir64's comparison takes struct dirent64).
  const std::string_view Bare =
      stripLeadingUnderscores(routineOfSymbol(Name, Variant));
  if (Variant != LibCVariant::GNU)
    if (const auto Pointers = variant_rows::pointers(Bare, Variant))
      return Pointers->FunctionPointer == static_cast<int>(Index)
                 ? std::optional<std::string_view>(Pointers->Type)
                 : std::nullopt;
  for (const FunctionPointerParam &Param : FunctionPointerParams)
    if (Param.Index == Index &&
        std::string_view(stripLeadingUnderscores(Param.Name)) == Bare)
      return Param.Type;
  return std::nullopt;
}

namespace {
constexpr RoutineParameter kObjectPointerParams[] = {
#define LIBC_OBJECT_POINTER_PARAM(Name, Index) {Name, Index},
#include "neverd/libc/LibCObjectPointerParams.inc"
#undef LIBC_OBJECT_POINTER_PARAM
};
constexpr auto kObjectPointerNames =
    constantNames<kObjectPointerParams>(kBareName);
constexpr auto kObjectPointerMasks =
    parameterMasks<uint64_t, kObjectPointerParams>(kObjectPointerNames);
} // namespace

bool isObjectPointerParameter(std::string_view Name, unsigned Index,
                              LibCVariant Variant) {
  if (Index >= 64)
    return false;
  std::string_view Bare =
      stripLeadingUnderscores(routineOfSymbol(Name, Variant));
  if (const std::string_view Routine = largeFileRoutine(Bare); !Routine.empty())
    Bare = Routine;
  if (Variant != LibCVariant::GNU)
    if (const auto Pointers = variant_rows::pointers(Bare, Variant))
      return Pointers->ObjectPointers >> Index & 1;
  const size_t Row = kObjectPointerNames.find(Bare);
  return Row != kObjectPointerNames.size() &&
         (kObjectPointerMasks[Row] >> Index & 1);
}

namespace {
struct StackProbeRoutine {
  BinaryFormat Format;
  Arch Architecture;
  std::string_view Symbol;
  StackProbeEffect Effect;
};

constexpr StackProbeRoutine StackProbeRoutines[] = {
#define STACK_PROBE(Format, Architecture, Symbol, Effect)                      \
  {BinaryFormat::Format, Arch::Architecture, Symbol, StackProbeEffect::Effect},
#include "neverd/libc/StackProbeRoutines.inc"
};

bool stackProbeApplies(const StackProbeRoutine &R, const BinaryImage &Img) {
  return R.Format == Img.abiFormat() && R.Architecture == Img.Arch;
}

bool hasStackProbeRoutines(const BinaryImage &Img) {
  return std::any_of(
      std::begin(StackProbeRoutines), std::end(StackProbeRoutines),
      [&](const StackProbeRoutine &R) { return stackProbeApplies(R, Img); });
}

/// An x64 PE page probe proves itself by its bytes, as the MSVC runtime's
/// does in an image whose debug information names nothing there.
std::optional<StackProbeEffect> authenticatedStackProbe(const BinaryImage &Img,
                                                        va_t Target) {
  if (coff_loader::getCheckedX64StackProbeHelper(Img, Target))
    return StackProbeEffect::Probe;
  return std::nullopt;
}

/// The helper \p Name spells for \p Img's format and architecture.
std::optional<StackProbeEffect> stackProbeNamed(const BinaryImage &Img,
                                                std::string_view Name) {
  for (const StackProbeRoutine &R : StackProbeRoutines)
    if (!Name.empty() && stackProbeApplies(R, Img) && R.Symbol == Name)
      return R.Effect;
  return std::nullopt;
}
} // namespace

std::optional<StackProbeEffect> stackProbeEffect(const BinaryImage &Img,
                                                 va_t Target) {
  if (Img.functionHasBytePatch(Target))
    return std::nullopt;
  if (!hasStackProbeRoutines(Img))
    return std::nullopt;
  // Only a name the binary or its debug information states proves the
  // helper; one an analysis guessed does not drop a call.
  std::string_view Name;
  if (const Export *Exp = Img.findExportAt(Target); Exp && !Exp->Name.empty())
    Name = Exp->Name;
  else if (const Symbol *Sym = Img.findSymbolAt(Target);
           Sym && Sym->Origin >= NameOrigin::Stated)
    Name = Sym->Name;
  if (const auto Named = stackProbeNamed(Img, Name))
    return Named;
  return authenticatedStackProbe(Img, Target);
}

StackProbeIndex::StackProbeIndex(const BinaryImage &Img) : Image(&Img) {
  if (!hasStackProbeRoutines(Img))
    return;
  std::set<va_t> Named;
  for (const Export &Exp : Img.Exports)
    if (stackProbeNamed(Img, Exp.Name))
      Named.insert(Exp.Addr);
  for (const Symbol &Sym : Img.Symbols)
    if (stackProbeNamed(Img, Sym.Name))
      Named.insert(Sym.Addr);
  for (va_t Addr : Named)
    if (const auto Effect = stackProbeEffect(Img, Addr))
      Probes.emplace(Addr, *Effect);
}

std::optional<StackProbeEffect> StackProbeIndex::effect(const BinaryImage &Img,
                                                        va_t Target) const {
  if (Image != &Img)
    return stackProbeEffect(Img, Target);
  const auto It = Probes.find(Target);
  if (It == Probes.end())
    return Img.functionHasBytePatch(Target)
               ? std::nullopt
               : authenticatedStackProbe(Img, Target);
  return It->second;
}

std::optional<StackProbeEffect> stackProbeEffect(const BinaryImage &Img,
                                                 va_t Target,
                                                 const StackProbeIndex *Index) {
  return Index ? Index->effect(Img, Target) : stackProbeEffect(Img, Target);
}

namespace {
/// Whether \p Name names a routine of Rust's standard library whose
/// declaration returns `!` (RustRuntimeNoReturn.inc).  A mangled name is
/// matched by its demangled path without generic arguments; an unmangled one
/// by its name.
bool isRustNoReturnRoutine(std::string_view Name) {
  const llvm::StringRef Symbol(Name.data(), Name.size());
  const std::string Demangled = demangleRustName(Symbol);
  llvm::StringRef Path = Demangled;
  if (Demangled.empty()) {
    const std::string_view Bare = stripLeadingUnderscores(Name);
    Path = llvm::StringRef(Bare.data(), Bare.size());
  } else if (const size_t Generic = Path.find("::<");
             Generic != llvm::StringRef::npos) {
    Path = Path.take_front(Generic);
  }
  return llvm::StringSwitch<bool>(Path)
#define RUST_NO_RETURN_PATH(Path) .Case(Path, true)
#define RUST_NO_RETURN_PATH_PREFIX(Prefix) .StartsWith(Prefix, true)
#include "neverd/libc/RustRuntimeNoReturn.inc"
#undef RUST_NO_RETURN_PATH_PREFIX
#undef RUST_NO_RETURN_PATH
      .Default(false);
}
} // namespace

bool isNoReturnFunction(std::string_view Name) {
  // Every entry is unconditionally __attribute__((noreturn)) in its standard
  // header.  Names whose canonical form keeps a leading underscore appear here
  // already underscore-stripped (_exit -> "exit", _Exit -> "Exit").  Functions
  // that only *sometimes* return (warn/warnx, GNU error/error_at_line) are
  // deliberately excluded so the CFG builder never drops genuinely reachable
  // fall-through code.
  const bool Listed = llvm::StringSwitch<bool>(stripLeadingUnderscores(Name))
#define LIBC_NO_RETURN_SYMBOL(Name) .Case(Name, true)
#include "neverd/libc/CxxRuntimeNoReturn.inc"
#include "neverd/libc/DarwinExceptionNoReturn.def"
#include "neverd/libc/LibCNoReturn.inc"
#include "neverd/libc/WindowsNoReturn.inc"
#undef LIBC_NO_RETURN_SYMBOL
                          .Default(false);
  return Listed || isRustNoReturnRoutine(Name);
}

namespace {
/// The bytes of each parameter of a routine, as the rows give them.
template <size_t N, typename... Widths>
constexpr std::array<uint8_t, N> parameterWidths(Widths... W) {
  static_assert(sizeof...(W) <= N, "too many parameters");
  return {static_cast<uint8_t>(W)...};
}

struct WindowsKernelRow {
  std::string_view Name;
  WindowsKernelPrototype Prototype;
};
template <typename... Widths>
constexpr WindowsKernelRow windowsKernelRow(std::string_view Name,
                                            Widths... W) {
  return {Name, {parameterWidths<16>(W...), sizeof...(W)}};
}
constexpr WindowsKernelRow kWindowsKernelRows[] = {
#define ND_WINDOWS_DISPATCH_THUNK(Name)
#define ND_WINDOWS_PROTO(Name, ...) windowsKernelRow(Name, ##__VA_ARGS__),
#include "neverd/libc/WindowsKernelRoutines.inc"
#undef ND_WINDOWS_PROTO
#undef ND_WINDOWS_DISPATCH_THUNK
};
constexpr auto kWindowsKernelNames = constantNames<kWindowsKernelRows>();
constexpr auto kWindowsKernelPrototypes = constantColumn<kWindowsKernelRows>(
    [](const WindowsKernelRow &Row) { return Row.Prototype; });
} // namespace

const WindowsKernelPrototype *windowsKernelPrototype(std::string_view Name) {
  // The first prototype the table gives each name.
  const size_t Row = kWindowsKernelNames.find(stripLeadingUnderscores(Name));
  return Row == kWindowsKernelNames.size() ? nullptr
                                           : &kWindowsKernelPrototypes[Row];
}

namespace {
struct WindowsUserRow {
  std::string_view Name;
  WindowsUserRoutine Routine;
};
template <typename... Widths>
constexpr WindowsUserRow windowsUserRow(std::string_view Name,
                                        unsigned Floating, Widths... W) {
  return {Name,
          {static_cast<uint8_t>(Floating), sizeof...(W),
           parameterWidths<24>(W...)}};
}
constexpr WindowsUserRow kWindowsUserRows[] = {
#define ND_WINDOWS_USER_ROUTINE(Name, Floating, ...)                           \
  windowsUserRow(Name, Floating, __VA_ARGS__),
#include "neverd/libc/WindowsUserRoutines.inc"
#undef ND_WINDOWS_USER_ROUTINE
};
constexpr auto kWindowsUserNames = constantNames<kWindowsUserRows>();
constexpr auto kWindowsUserRoutines = constantColumn<kWindowsUserRows>(
    [](const WindowsUserRow &Row) { return Row.Routine; });
} // namespace

const WindowsUserRoutine *windowsUserRoutine(std::string_view Name) {
  const size_t Row = kWindowsUserNames.find(Name);
  return Row == kWindowsUserNames.size() ? nullptr : &kWindowsUserRoutines[Row];
}

bool isIndirectCallDispatchThunk(std::string_view Name) {
  return llvm::StringSwitch<bool>(stripLeadingUnderscores(Name))
#define ND_WINDOWS_DISPATCH_THUNK(Name) .Case(Name, true)
#define ND_WINDOWS_PROTO(Name, ...)
#include "neverd/libc/WindowsKernelRoutines.inc"
#undef ND_WINDOWS_PROTO
#undef ND_WINDOWS_DISPATCH_THUNK
      .Default(false);
}

namespace {
bool callsKernelPanic(const BinaryImage &Img, va_t Site) {
  const auto *Bytes = Img.readVA(Site, 5);
  if (!Bytes)
    return false;
  const auto Call =
      decodeDirectBranch(Img.Arch, Img.Mode, Bytes, 5, Site, {.Calls = true});
  if (!Call || !Call->target())
    return false;
  const auto *Panic = Img.findSymbolAt(*Call->target());
  return Panic && Panic->Name == "panic" && Panic->IsFunc &&
         Panic->Origin == NameOrigin::Stated && !Panic->IsBoundaryGuess &&
         Panic->Size && Img.isCodeRange(Panic->Addr, Panic->Size) &&
         !Img.functionHasBytePatch(Panic->Addr) &&
         Img.userNoReturnAt(Panic->Addr).value_or(true);
}

// The MCE timeout loop has no normal exit. Its panic may be split into
// a .cold symbol, so neither a loop nor a name alone proves this contract.
bool waitsForKernelPanic(const BinaryImage &Img, const Symbol &Sym) {
  if (Img.Arch != Arch::X86 || Sym.Name != "wait_for_panic" || Sym.Size < 8 ||
      !Img.isELF() || !isLinuxKernelTypeImage(Img) ||
      !Img.isCodeRange(Sym.Addr, Sym.Size))
    return false;
  const auto End = Sym.Addr + Sym.Size;
  const auto *Tail = Img.readVA(End - 8, 8);
  if (!Tail || Tail[0] != 0x0f || Tail[1] != 0x84 || Tail[6] != 0xeb ||
      static_cast<int8_t>(Tail[7]) >= -8 ||
      End + static_cast<int8_t>(Tail[7]) < Sym.Addr)
    return false;
  const auto ColdVA = static_cast<uint32_t>(
      End - 2 + llvm::support::endian::read32le(Tail + 2));
  const Symbol *Cold = Img.findSymbolAt(ColdVA);
  if (!Cold || !Cold->IsFunc || Cold->Origin != NameOrigin::Stated ||
      Cold->Name != "wait_for_panic.cold" || Cold->Size < 5 ||
      Cold->IsBoundaryGuess || !Img.isCodeRange(ColdVA, Cold->Size) ||
      Img.functionHasBytePatch(ColdVA) ||
      !Img.userNoReturnAt(ColdVA).value_or(true))
    return false;
  return callsKernelPanic(Img, ColdVA + Cold->Size - 5);
}

bool isNoReturnKernelDefinition(const BinaryImage &Img, const Symbol &Sym) {
  if (!Sym.IsFunc || Sym.Origin != NameOrigin::Stated)
    return false;
  if (Img.AArch64LinuxKernel)
    return isLinuxKernelNoReturnName(Sym.Name);
  // Match the linked Linux declarations, not an import or a user-space
  // homonym. The call remains observable. Only its impossible normal return
  // must not contribute clobbered flags and registers at the caller's join.
  if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64) || Sym.IsBoundaryGuess ||
      !Sym.Size)
    return false;
  const bool Overflow = Sym.Name == "handle_stack_overflow";
  if (!Overflow && Sym.Name != "panic" && Sym.Name != "fortify_panic" &&
      Sym.Name != "__fortify_panic" && !waitsForKernelPanic(Img, Sym))
    return false;
  if (!Img.isELF() || !isLinuxKernelTypeImage(Img) ||
      !Img.isCodeRange(Sym.Addr, Sym.Size))
    return false;
  // arch/x86/kernel/traps.c: this __noreturn handler calls panic even
  // if die returns. Require the linked terminal call, not the use of a
  // separate exception stack at its call site.
  return !Overflow ||
         (Sym.Size >= 5 && callsKernelPanic(Img, Sym.Addr + Sym.Size - 5));
}

/// A routine \p Imp's module exports under a name a program may also give a
/// returning routine of its own (WindowsNoReturnImports.inc).
bool isNoReturnModuleExport(const Import &Imp) {
  const llvm::StringRef Module(Imp.Module);
#define LIBC_NO_RETURN_IMPORT(Library, Routine)                                \
  if (Imp.Name == Routine && Module.equals_insensitive(Library))               \
    return true;
#include "neverd/libc/WindowsNoReturnImports.inc"
#undef LIBC_NO_RETURN_IMPORT
  return false;
}
} // namespace

bool isNoReturnImport(const Import &Imp) {
  return isNoReturnFunction(Imp.Name) || isNoReturnModuleExport(Imp);
}

bool isProgramDefinableNoReturn(std::string_view Name) {
  return llvm::StringSwitch<bool>(stripLeadingUnderscores(Name))
#define LIBC_NO_RETURN_SYMBOL(Name)
#define LIBC_DEFINABLE_NO_RETURN_SYMBOL(Name) .Case(Name, true)
#include "neverd/libc/LibCNoReturn.inc"
#undef LIBC_NO_RETURN_SYMBOL
      .Default(false);
}

bool isNoReturnWhereverDefined(std::string_view Name) {
  return isNoReturnFunction(Name) && !isProgramDefinableNoReturn(Name);
}

bool importsSharedCLibrary(const BinaryImage &Img) {
  const auto CLibrary = [](llvm::StringRef Path) {
    if (Path == "/usr/lib/libSystem.B.dylib")
      return true;
    const llvm::StringRef File = llvm::sys::path::filename(Path);
    return File == "libc.so" || File.starts_with("libc.so.") ||
           File.starts_with("libc.musl-");
  };
  return !CLibrary(Img.DynInfo.SOName) &&
         llvm::any_of(Img.DynInfo.NeededLibs, CLibrary);
}

bool isNoReturnTarget(const BinaryImage &Img, va_t Target) {
  if (Target == InvalidVA)
    return false;
  // The user's statement decides over every name.
  if (const auto Stated = Img.userNoReturnAt(Target))
    return *Stated;
  if (Img.functionHasBytePatch(Target))
    return false;
  if (const auto &Kernel = Img.AArch64LinuxKernel)
    if (const auto ABI = Kernel->RoutineABIs.find(Target);
        ABI != Kernel->RoutineABIs.end() &&
        aarch64LinuxNoReturnRoutine(ABI->second))
      return true;
  // A Go runtime routine Go's compiler gives no continuation.
  if (const auto &Go = Img.ExceptionMetadata.GoModule;
      Go && std::binary_search(Go->NoReturnEntries.begin(),
                               Go->NoReturnEntries.end(), Target))
    return true;
  // What a PE32's checked cookie check reports a mismatch through: its
  // `__report_gsfailure`, named or not.
  if (std::binary_search(Img.DynInfo.SecurityFailureVAs.begin(),
                         Img.DynInfo.SecurityFailureVAs.end(), Target))
    return true;
  const Import *Imp = Img.findImportAt(Target);
  if (Imp)
    if (isNoReturnImport(*Imp))
      return true;
  // A pointer slot the loader binds to an import (an ELF GLOB_DAT or
  // JUMP_SLOT, a Mach-O bind): x86 calls through it as `call [slot]`.
  // An exact IAT identity takes precedence over another storage spelling,
  // including a conflicting no-return name, as in NoReturnTargetIndex.
  if (!Imp || Imp->IATAddr != Target) {
    const ImportStorageSlotCollection Storage =
        Img.collectImportStorageSlot(Target);
    if (auto It = Storage.Slots.find(Target);
        It != Storage.Slots.end() && !Storage.Conflicts.count(Target) &&
        It->second.Addend == 0 && isNoReturnFunction(It->second.Name))
      return true;
  }
  // A routine the image defines, as its symbol names it or as it exports
  // it, which its own code calls; isProgramDefinableNoReturn's names only
  // where the image holds its C library's copy.
  const bool OwnNames = importsSharedCLibrary(Img);
  const auto DefinedNoReturn = [&](std::string_view Name) {
    return isNoReturnFunction(Name) &&
           !(OwnNames && isProgramDefinableNoReturn(Name));
  };
  if (const Symbol *Sym = Img.findSymbolAt(Target))
    if (isNoReturnKernelDefinition(Img, *Sym) || DefinedNoReturn(Sym->Name))
      return true;
  if (const Export *Exp = Img.findExportAt(Target))
    if (DefinedNoReturn(Exp->Name))
      return true;
  return false;
}

NoReturnTargetIndex::NoReturnTargetIndex(const BinaryImage &Img,
                                         NameResolver ResolveName,
                                         DeclaredNoReturn Declared)
    : NoReturnTargetIndex(QueryScope::LoadSelection, Img,
                          std::move(ResolveName), std::move(Declared)) {}

NoReturnTargetIndex::NoReturnTargetIndex(QueryScope Scope,
                                         const BinaryImage &Img,
                                         NameResolver ResolveName,
                                         DeclaredNoReturn Declared)
    : Image(&Img), SymbolsIndexed(Img.LoadOnlyFunctionEntries.empty() ||
                                  (Scope == QueryScope::AllFunctions &&
                                   !ResolveName && !Declared)),
      ResolveName(std::move(ResolveName)), Declared(std::move(Declared)) {
  const auto NoReturn = [&](llvm::StringRef Name) {
    return isNoReturnFunction(Name) ||
           (this->Declared && !Name.empty() && this->Declared(Name));
  };
  const auto NoReturnImport = [&](const Import &Imp) {
    return NoReturn(Imp.Name) || isNoReturnModuleExport(Imp);
  };
  // A routine the image defines under a name a program may also give its
  // own routine is that routine where the image imports its C library.
  const bool OwnNames = importsSharedCLibrary(Img);
  const auto DefinedNoReturn = [&](llvm::StringRef Name) {
    return NoReturn(Name) && !(OwnNames && isProgramDefinableNoReturn(Name));
  };
  // Preserve first-IAT precedence even when its name is empty or returning.
  // Only an address absent from the IAT map can use an exact stub spelling.
  // An import that has no slot states zero.
  for (const Import &Imp : Img.Imports)
    if (Imp.IATAddr && ImportAddresses.insert(Imp.IATAddr).second &&
        NoReturnImport(Imp))
      Targets.insert(Imp.IATAddr);
  for (const auto &[Address, Index] : Img.ImportStubIndices)
    if (!ImportAddresses.count(Address) && Index < Img.Imports.size() &&
        NoReturnImport(Img.Imports[Index]) && Img.findImportStubAt(Address))
      Targets.insert(Address);
  // Pointer slots the loader binds to imports, which x86 calls through as
  // `call [slot]`; an import directory entry for the same slot decides.
  const ImportStorageSlotCollection Storage = Img.collectImportStorageSlots();
  for (const auto &[SlotVA, Slot] : Storage.Slots)
    if (!ImportAddresses.count(SlotVA) && !Storage.Conflicts.count(SlotVA) &&
        Slot.Addend == 0 && NoReturn(Slot.Name))
      Targets.insert(SlotVA);

  // A returning import still permits the first same-address symbol to prove
  // no-return. Later symbol aliases do not override that first symbol.
  // `--func` already has the IAT map; walking every image symbol is the
  // whole-PE cost that single-function export is trying to skip.  The first
  // export at an address proves it too: the image's own code calls the
  // routines it exports, such as the kernel's ExRaiseStatus.
  if (SymbolsIndexed) {
    // Track first names for all 64-bit addresses. Nearby addresses share one
    // word. The word number also leaves DenseMap's reserved keys unused.
    constexpr unsigned WordBits = 64;
    const auto FirstAt = [](llvm::DenseMap<va_t, uint64_t> &Words, va_t Addr) {
      const uint64_t Mask = uint64_t{1} << (Addr % WordBits);
      uint64_t &Word = Words[Addr / WordBits];
      const bool First = (Word & Mask) == 0;
      Word |= Mask;
      return First;
    };
    llvm::DenseMap<va_t, uint64_t> SymbolWords;
    // The loader's sorted code ranges estimate how many distinct address
    // words to expect without counting every alias as a new function.
    // The estimate affects capacity only. Symbols outside it count too.
    const auto &Ranges = Img.KnownCodeRanges;
    if (!Ranges.empty()) {
      const va_t First = Ranges.front().first / WordBits;
      const va_t Last = Ranges.back().first / WordBits;
      if (Last >= First)
        SymbolWords.reserve(std::min<va_t>(
            {Img.Symbols.size(), Ranges.size(), Last - First + 1}));
    }
    for (const Symbol &Sym : Img.Symbols)
      if (!Sym.IsSection && FirstAt(SymbolWords, Sym.Addr) &&
          (isNoReturnKernelDefinition(Img, Sym) || DefinedNoReturn(Sym.Name)))
        Targets.insert(Sym.Addr);
    llvm::DenseMap<va_t, uint64_t> ExportWords;
    for (const Export &Exp : Img.Exports)
      if (FirstAt(ExportWords, Exp.Addr) && DefinedNoReturn(Exp.Name))
        Targets.insert(Exp.Addr);
  }
  // The Go runtime routines Go's compiler gives no continuation.
  if (const auto &Go = Img.ExceptionMetadata.GoModule)
    Targets.insert(Go->NoReturnEntries.begin(), Go->NoReturnEntries.end());
  // The routines a PE32's checked cookie checks report a mismatch through.
  Targets.insert(Img.DynInfo.SecurityFailureVAs.begin(),
                 Img.DynInfo.SecurityFailureVAs.end());
  if (const auto &Kernel = Img.AArch64LinuxKernel)
    for (const auto &[Entry, ABI] : Kernel->RoutineABIs)
      if (aarch64LinuxNoReturnRoutine(ABI))
        Targets.insert(Entry);
  Targets.erase(InvalidVA);
}

void NoReturnTargetIndex::clearMemoizedNames() {
  {
    std::lock_guard<std::mutex> Lock(LazyMutex);
    LazyAnswers.clear();
  }
  if (ImageOnly)
    ImageOnly->clearMemoizedNames();
}

const NoReturnTargetIndex &NoReturnTargetIndex::imageOnly() const {
  if (isImageOnly())
    return *this;
  std::call_once(ImageOnlyOnce, [&] {
    ImageOnly = std::make_unique<NoReturnTargetIndex>(*Image);
  });
  return *ImageOnly;
}

bool NoReturnTargetIndex::contains(const BinaryImage &Img, va_t Target) const {
  if (Image != &Img)
    return isNoReturnTarget(Img, Target);
  if (Target == InvalidVA)
    return false;
  if (const auto Stated = Img.userNoReturnAt(Target))
    return *Stated;
  if (Img.functionHasBytePatch(Target))
    return false;
  if (Targets.count(Target))
    return true;
  // A restricted x86 load may not have registered this decoded veneer, and
  // Thumb callers can use its mode-tagged spelling. Ask the same veneer owner
  // as the live lookup, retaining exact IAT precedence and memoizing the work.
  const bool ResolveImport =
      !ImportAddresses.count(Target) &&
      (Img.decodesImportThunks() ||
       normalizeCodeAddress(Target, Img.Arch, Img.Mode) != Target);
  if (SymbolsIndexed && !ResolveImport)
    return false;
  // The first symbol at Target decides, as in the whole-image walk; a name
  // the restricted load has not ingested comes from the resolver.
  std::lock_guard<std::mutex> Lock(LazyMutex);
  auto [It, Inserted] = LazyAnswers.try_emplace(Target, false);
  if (!Inserted)
    return It->second;
  const auto NoReturn = [&](llvm::StringRef Name) {
    return isNoReturnFunction(Name) ||
           (Declared && !Name.empty() && Declared(Name));
  };
  if (ResolveImport)
    if (const Import *Imp = Img.findImportStubAt(Target))
      It->second = NoReturn(Imp->Name) || isNoReturnModuleExport(*Imp);
  if (SymbolsIndexed || It->second)
    return It->second;
  // A definition, as in the whole-image walk.
  const bool OwnNames = importsSharedCLibrary(Img);
  const auto DefinedNoReturn = [&](llvm::StringRef Name) {
    return NoReturn(Name) && !(OwnNames && isProgramDefinableNoReturn(Name));
  };
  if (const Symbol *Sym = Img.findSymbolAt(Target))
    It->second =
        isNoReturnKernelDefinition(Img, *Sym) || DefinedNoReturn(Sym->Name);
  else if (ResolveName)
    if (std::optional<std::string> Name = ResolveName(Target))
      It->second = DefinedNoReturn(*Name);
  if (!It->second)
    if (const Export *Exp = Img.findExportAt(Target))
      It->second = DefinedNoReturn(Exp->Name);
  return It->second;
}

bool isNoReturnLoadedTarget(const BinaryImage &Image, va_t Slot,
                            const NoReturnTargetIndex *Index) {
  if (const auto Stated = Image.userNoReturnAt(Slot))
    return *Stated;
  if (isNoReturnTarget(Image, Slot, Index))
    return true;
  if (const auto Target = readImmutableImageCodePointer(Image, Slot))
    return isNoReturnTarget(Image, *Target, Index);
  return false;
}

bool isNoReturnTarget(const BinaryImage &Img, va_t Target,
                      const NoReturnTargetIndex *Index) {
  return Index ? Index->contains(Img, Target) : isNoReturnTarget(Img, Target);
}

bool isReturnsTwiceFunction(std::string_view Name) {
  // setjmp / _setjmp / sigsetjmp / __sigsetjmp all normalize to one of these.
  return llvm::StringSwitch<bool>(stripLeadingUnderscores(Name))
#define LIBC_RETURNS_TWICE_SYMBOL(Name) .Case(Name, true)
#include "neverd/libc/LibCReturnsTwice.inc"
#undef LIBC_RETURNS_TWICE_SYMBOL
      .Default(false);
}

bool isMemCopyName(std::string_view Name) {
  return llvm::StringSwitch<bool>(stripLeadingUnderscores(Name))
#define LIBC_MEM_COPY_SYMBOL(Name) .Case(Name, true)
#include "neverd/libc/LibCMemCopyNames.inc"
#undef LIBC_MEM_COPY_SYMBOL
      .Default(false);
}

bool isMemSetName(std::string_view Name) {
  return llvm::StringSwitch<bool>(stripLeadingUnderscores(Name))
#define LIBC_MEM_SET_SYMBOL(Name) .Case(Name, true)
#include "neverd/libc/LibCMemSetNames.inc"
#undef LIBC_MEM_SET_SYMBOL
      .Default(false);
}

const LibCPrintfFormat *libcPrintfFormat(std::string_view Name) {
  static constexpr LibCPrintfFormat Formats[] = {
#define LIBC_PRINTF_FORMAT(Routine, ReturnType, ...)                           \
  {Routine,                                                                    \
   ReturnType,                                                                 \
   {__VA_ARGS__},                                                              \
   static_cast<uint8_t>(                                                       \
       std::initializer_list<std::string_view>{__VA_ARGS__}.size())},
#include "neverd/libc/LibCPrintfFormats.inc"
#undef LIBC_PRINTF_FORMAT
  };
  for (const LibCPrintfFormat &Format : Formats)
    if (Format.Name == Name)
      return &Format;
  return nullptr;
}

bool variadicIn(const LibCVariadicForward &Forward, LibCVariant Variant) {
  if (wideFormatNeedsDeclaration(Forward.Name, Variant))
    return false;
  switch (Forward.Format) {
  case BinaryFormat::Unknown:
    return true;
  case BinaryFormat::ELF:
    return Variant == LibCVariant::GNU || Variant == LibCVariant::Musl ||
           Variant == LibCVariant::Bionic;
  case BinaryFormat::MachO:
    return Variant == LibCVariant::Darwin;
  case BinaryFormat::COFF:
    return Variant == LibCVariant::Windows;
  default:
    return false;
  }
}

std::string_view forwardFixedType(const LibCVariadicForward &Forward,
                                  size_t Index, LibCVariant Variant) {
  if (const auto Types = variant_rows::forwardFixed(Forward.Name, Variant);
      Types && Index < Types->size())
    return (*Types)[Index];
  return Forward.Fixed[Index];
}

bool declaresVariadic(std::string_view Name, BinaryFormat Format,
                      LibCVariant Variant) {
  if (const LibCPrototype *Prototype = libcPrototype(Name, Format))
    return Prototype->Variadic;
  // A routine some C libraries alone declare variadic, as Linux's ptrace,
  // is variadic in their programs only.
  if (const LibCVariadicForward *Forward = libcVariadicForward(Name))
    return variadicIn(*Forward, Variant);
  return isKnownFunction(Name) && varArgFixedCount(Name, Variant) > 0;
}

namespace {
using Kind = LibCVariadicForward::Kind;
#define NEVERD_FIXED_PARAMETERS(...)                                           \
  {__VA_ARGS__},                                                               \
      static_cast<uint8_t>(                                                    \
          std::initializer_list<std::string_view>{__VA_ARGS__}.size())
constexpr LibCVariadicForward kVariadicForwards[] = {
#define LIBC_VA_LIST_FORM(Routine, ReturnType, TypeHeader, Form, ...)          \
  {Kind::VaList,                                                               \
   Routine,                                                                    \
   ReturnType,                                                                 \
   TypeHeader,                                                                 \
   Form,                                                                       \
   NEVERD_FIXED_PARAMETERS(__VA_ARGS__),                                       \
   0,                                                                          \
   {},                                                                         \
   false},
#define LIBC_BOUNDED_VARARGS(Routine, ReturnType, TypeHeader, Read, ReadType,  \
                             ...)                                              \
  {Kind::Bounded, Routine,  ReturnType,                                        \
   TypeHeader,    Routine,  NEVERD_FIXED_PARAMETERS(__VA_ARGS__),              \
   Read,          ReadType, false},
#define LIBC_ELF_BOUNDED_VARARGS(Routine, ReturnType, TypeHeader, Read,        \
                                 ReadType, ...)                                \
  {Kind::Bounded, Routine,                                                     \
   ReturnType,    TypeHeader,                                                  \
   Routine,       NEVERD_FIXED_PARAMETERS(__VA_ARGS__),                        \
   Read,          ReadType,                                                    \
   false,         BinaryFormat::ELF},
#define LIBC_SENTINEL_VARARGS(Routine, ReturnType, TypeHeader, Vector,         \
                              WithEnvironment, ...)                            \
  {Kind::Sentinel,                                                             \
   Routine,                                                                    \
   ReturnType,                                                                 \
   TypeHeader,                                                                 \
   Vector,                                                                     \
   NEVERD_FIXED_PARAMETERS(__VA_ARGS__),                                       \
   0,                                                                          \
   {},                                                                         \
   WithEnvironment},
#include "neverd/libc/LibCVariadicForwards.inc"
};
#undef NEVERD_FIXED_PARAMETERS
constexpr auto kVariadicForwardNames = constantNames<kVariadicForwards>();

/// The two names of a format routine: its own, and that of the form of it
/// that takes a va_list.
struct FormatRoutineRow {
  std::string_view Name;
  uint8_t Forward;
};
constexpr auto kFormatRoutines = [] {
  constexpr size_t Count = std::ranges::count(kVariadicForwards, Kind::VaList,
                                              &LibCVariadicForward::TheKind);
  std::array<FormatRoutineRow, 2 * Count> Rows{};
  size_t At = 0;
  for (size_t I = 0; I < std::size(kVariadicForwards); ++I)
    if (kVariadicForwards[I].TheKind == Kind::VaList) {
      Rows[At++] = {kVariadicForwards[I].Name, static_cast<uint8_t>(I)};
      Rows[At++] = {kVariadicForwards[I].Target, static_cast<uint8_t>(I)};
    }
  return Rows;
}();
static_assert(std::size(kVariadicForwards) <= UINT8_MAX);
constexpr auto kFormatRoutineNames = constantNames<kFormatRoutines>();
constexpr auto kFormatRoutineForwards = constantColumn<kFormatRoutines>(
    [](const FormatRoutineRow &Row) { return Row.Forward; });
} // namespace

const LibCVariadicForward *libcVariadicForward(std::string_view Name) {
  const size_t Row = kVariadicForwardNames.find(Name);
  return Row == kVariadicForwardNames.size() ? nullptr
                                             : &kVariadicForwards[Row];
}

const LibCVariadicForward *libcFormatRoutine(std::string_view Name,
                                             LibCVariant Variant) {
  const size_t Row = kFormatRoutineNames.find(Name);
  if (Row == kFormatRoutineNames.size())
    return nullptr;
  const LibCVariadicForward &Forward =
      kVariadicForwards[kFormatRoutineForwards[Row]];
  return variadicIn(Forward, Variant) ? &Forward : nullptr;
}

std::optional<unsigned> vaListParameter(std::string_view Name,
                                        LibCVariant Variant) {
  // A va_list form takes the variadic routine's fixed parameters, then the
  // va_list.
  if (const auto *Forward = libcFormatRoutine(Name, Variant);
      Forward && Forward->Target == Name)
    return Forward->FixedCount;
  return std::nullopt;
}

} // namespace neverd::libc
