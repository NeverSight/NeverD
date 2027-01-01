//===- LibCNames.cpp - libc/POSIX registry and lookup -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// libc/POSIX symbol registration and signature lookup.
///
//===----------------------------------------------------------------------===//

#include "neverd/libc/LibCNames.h"

#include "LibCVariantRows.h"

#include "neverd/libc/LibCAssert.h"
#include "neverd/libc/LibCCompilerRuntime.h"
#include "neverd/libc/LibCComplex.h"
#include "neverd/libc/LibCCtype.h"
#include "neverd/libc/LibCDirent.h"
#include "neverd/libc/LibCDlfcn.h"
#include "neverd/libc/LibCExceptionRuntime.h"
#include "neverd/libc/LibCFcntl.h"
#include "neverd/libc/LibCFenv.h"
#include "neverd/libc/LibCFnmatch.h"
#include "neverd/libc/LibCFortify.h"
#include "neverd/libc/LibCGetopt.h"
#include "neverd/libc/LibCGrp.h"
#include "neverd/libc/LibCInttypes.h"
#include "neverd/libc/LibCLanginfo.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCLink.h"
#include "neverd/libc/LibCLocale.h"
#include "neverd/libc/LibCMath.h"
#include "neverd/libc/LibCNlTypes.h"
#include "neverd/libc/LibCObjC.h"
#include "neverd/libc/LibCPoll.h"
#include "neverd/libc/LibCPthread.h"
#include "neverd/libc/LibCPwd.h"
#include "neverd/libc/LibCRegex.h"
#include "neverd/libc/LibCResult.h"
#include "neverd/libc/LibCSched.h"
#include "neverd/libc/LibCSearch.h"
#include "neverd/libc/LibCSemaphore.h"
#include "neverd/libc/LibCSetjmp.h"
#include "neverd/libc/LibCShadow.h"
#include "neverd/libc/LibCSignal.h"
#include "neverd/libc/LibCSpawn.h"
#include "neverd/libc/LibCStartup.h"
#include "neverd/libc/LibCStdbit.h"
#include "neverd/libc/LibCStdfix.h"
#include "neverd/libc/LibCStdio.h"
#include "neverd/libc/LibCStdioExt.h"
#include "neverd/libc/LibCStdlib.h"
#include "neverd/libc/LibCString.h"
#include "neverd/libc/LibCStrings.h"
#include "neverd/libc/LibCTermios.h"
#include "neverd/libc/LibCThreads.h"
#include "neverd/libc/LibCTime.h"
#include "neverd/libc/LibCUchar.h"
#include "neverd/libc/LibCUcontext.h"
#include "neverd/libc/LibCUnistd.h"
#include "neverd/libc/LibCUtime.h"
#include "neverd/libc/LibCWchar.h"
#include "neverd/libc/LibCWctype.h"
#include "neverd/libc/WindowsCRT.h"
#include "neverd/libc/arpa/LibCInet.h"
#include "neverd/libc/sys/LibCAuxv.h"
#include "neverd/libc/sys/LibCEpoll.h"
#include "neverd/libc/sys/LibCIoctl.h"
#include "neverd/libc/sys/LibCIpc.h"
#include "neverd/libc/sys/LibCMman.h"
#include "neverd/libc/sys/LibCPrctl.h"
#include "neverd/libc/sys/LibCPtrace.h"
#include "neverd/libc/sys/LibCRandom.h"
#include "neverd/libc/sys/LibCResource.h"
#include "neverd/libc/sys/LibCSelect.h"
#include "neverd/libc/sys/LibCSem.h"
#include "neverd/libc/sys/LibCSendfile.h"
#include "neverd/libc/sys/LibCSocket.h"
#include "neverd/libc/sys/LibCStat.h"
#include "neverd/libc/sys/LibCStatvfs.h"
#include "neverd/libc/sys/LibCTime.h"
#include "neverd/libc/sys/LibCUio.h"
#include "neverd/libc/sys/LibCUtsname.h"
#include "neverd/libc/sys/LibCWait.h"
#include "neverd/support/ConstantNames.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace neverd::libc {
namespace {

/// The headers whose routines are listed (LibCHeaders.def).
enum class HeaderId : uint8_t {
#define NEVERD_LIBC_HEADER(NAME) NAME,
#include "neverd/libc/LibCHeaders.def"
};

constexpr std::string_view kHeaders[] = {
#define NEVERD_LIBC_HEADER(NAME) k##NAME##Header,
#include "neverd/libc/LibCHeaders.def"
};

struct DeclaredRoutine {
  std::string_view Name;
  HeaderId Header;
};

/// The routines of every header, those of one after those of another.
constexpr auto kDeclared = [] {
  constexpr size_t Count = 0
#define NEVERD_LIBC_HEADER(NAME) +k##NAME##Functions.size()
#include "neverd/libc/LibCHeaders.def"
      ;
  std::array<DeclaredRoutine, Count> Rows{};
  size_t At = 0;
#define NEVERD_LIBC_HEADER(NAME)                                               \
  for (const std::string_view Name : k##NAME##Functions)                       \
    Rows[At++] = {Name, HeaderId::NAME};
#include "neverd/libc/LibCHeaders.def"
  return Rows;
}();
constexpr auto kDeclaredNames = constantNames<kDeclared>();
constexpr auto kDeclaringHeaders = constantColumn<kDeclared>(
    [](const DeclaredRoutine &Row) { return Row.Header; });

/// The arity of each non-variadic routine of \p Prototypes, keyed as the
/// arity tables key a name: without its leading underscores.  Every parameter
/// fills an integer or pointer argument.
template <const auto &Prototypes> constexpr auto prototypeArities() {
  constexpr size_t Count = [] {
    size_t Fixed = 0;
    for (const LibCPrototype &Prototype : Prototypes)
      Fixed += !Prototype.Variadic;
    return Fixed;
  }();
  std::array<LibCArityEntry, Count> Rows{};
  size_t At = 0;
  for (const LibCPrototype &Prototype : Prototypes) {
    if (Prototype.Variadic)
      continue;
    std::string_view Name = Prototype.Name;
    while (Name.starts_with('_'))
      Name.remove_prefix(1);
    Rows[At++] = {Name, {static_cast<int>(Prototype.ParamCount), 0}};
  }
  return Rows;
}

// Curated arity table for common NON-variadic libc functions whose signature is
// fixed and well known.  Used to bound argument recovery for an external call
// (the heuristic register/FP/stack scans otherwise over-collect: a dead
// incoming parameter still in its register, a SIMD scratch register, or a spill
// near the call -- which then makes the emitter declare the callee variadic and
// place the bogus overflow on the stack, corrupting the frame).  The per-header
// kXxxArity tables in libc_*.h list only entries we are confident about;
// anything absent is left to the heuristic scans unchanged.
constexpr auto kArityRows = joinedRows(
    kStdioArity, kStringArity, kStringsArity, kCtypeArity, kStdlibArity,
    kUnistdArity, kMathArity, kComplexArity, kTimeArity, kExceptionRuntimeArity,
    kCompilerRuntimeArity, kCompilerRuntimeIntegerArity, kSetjmpArity,
    kLibintlArity, kAssertArity, kDirentArity, kDlfcnArity, kFcntlArity,
    kFenvArity, kInttypesArity, kLinkArity, kLocaleArity, kNlTypesArity,
    kPollArity, kPthreadArity, kPwdArity, kGrpArity, kShadowArity, kRegexArity,
    kSchedArity, kSearchArity, kSemaphoreArity, kSignalArity, kSpawnArity,
    kTermiosArity, kThreadsArity, kUcontextArity, kUtimeArity, kWcharArity,
    kWcharFloatArity, kWctypeArity, kArpaInetArity, kSysAuxvArity,
    kSysEpollArity, kSysIpcArity, kSysMmanArity, kSysRandomArity,
    kSysResourceArity, kSysSelectArity, kSysSemArity, kSysSendfileArity,
    kSysSocketArity, kSysStatArity, kSysStatvfsArity, kSysTimeArity,
    kSysUioArity, kSysUtsnameArity, kSysWaitArity, kGetoptArity, kLanginfoArity,
    kFnmatchArity, kStdioExtArity, kUcharArity,
    // The Windows C runtime's names are those of other runtimes' routines
    // once their underscores go (`_lock`, `terminate`): its prototypes apply
    // by object format alone.
    prototypeArities<kStartupPrototypes>(),
    prototypeArities<kItaniumRuntimePrototypes>(),
    prototypeArities<kFortifyPrototypes>());
constexpr auto kArityNames = constantNames<kArityRows>();
constexpr auto kArities = constantColumn<kArityRows>(
    [](const LibCArityEntry &Row) { return Row.Arity; });
constexpr auto kNativeComplexNames = constantNames<kComplexArity>();

template <size_t N>
constexpr auto namesOf(const std::array<LibCPrototype, N> &Prototypes) {
  std::array<std::string_view, N> Names{};
  for (size_t I = 0; I < N; ++I)
    Names[I] = Prototypes[I].Name;
  return Names;
}

/// The prototypes of the routines no standard header declares, by C name.
constexpr auto kPrototypeRows =
    joinedRows(namesOf(kStartupPrototypes), namesOf(kItaniumRuntimePrototypes),
               namesOf(kFortifyPrototypes), namesOf(kWindowsCRTPrototypes),
               std::array{kDarwinFstatat64.Name});
constexpr auto kPrototypeNames =
    constantNames<kPrototypeRows>([](std::string_view Name) { return Name; });

/// The prototype of a row of kPrototypeRows, whose tables it counts through.
const LibCPrototype &prototypeAt(size_t Row) {
  for (const llvm::ArrayRef<LibCPrototype> Table :
       {llvm::ArrayRef<LibCPrototype>(kStartupPrototypes),
        llvm::ArrayRef<LibCPrototype>(kItaniumRuntimePrototypes),
        llvm::ArrayRef<LibCPrototype>(kFortifyPrototypes),
        llvm::ArrayRef<LibCPrototype>(kWindowsCRTPrototypes)}) {
    if (Row < Table.size())
      return Table[Row];
    Row -= Table.size();
  }
  return kDarwinFstatat64;
}

enum class LargeFileLayout { Routine, Own, OffsetResult };

struct LargeFileEntry {
  std::string_view Name;
  std::string_view Routine;
  LargeFileLayout Layout;
};

constexpr LargeFileEntry kLargeFiles[] = {
#define NEVERD_LIBC_LARGE_FILE(NAME, ROUTINE, ARGUMENTS)                       \
  {NAME, ROUTINE, LargeFileLayout::ARGUMENTS},
#include "neverd/libc/LibCLargeFile.def"
};
constexpr auto kLargeFileNames = constantNames<kLargeFiles>();

const LargeFileEntry *largeFileEntry(std::string_view Name) {
  const size_t Row = kLargeFileNames.find(Name);
  return Row == kLargeFileNames.size() ? nullptr : &kLargeFiles[Row];
}

/// The header that declares \p Name, or empty.
std::string_view declaringHeader(std::string_view Name) {
  size_t Row = kDeclaredNames.find(Name);
  // A large-file routine is its routine's header's (LibCLargeFile.def).
  if (Row == kDeclaredNames.size())
    if (const LargeFileEntry *Entry = largeFileEntry(Name))
      Row = kDeclaredNames.find(Entry->Routine);
  return Row == kDeclaredNames.size()
             ? std::string_view()
             : kHeaders[static_cast<size_t>(kDeclaringHeaders[Row])];
}

} // anonymous namespace

std::string_view largeFileRoutine(std::string_view Name) {
  const auto *Entry = largeFileEntry(Name);
  return Entry ? Entry->Routine : std::string_view();
}

bool returnsLargeFileOffset(std::string_view Name) {
  const auto *Entry = largeFileEntry(Name);
  return Entry && Entry->Layout == LargeFileLayout::OffsetResult;
}

std::string_view largeFileArgumentsRoutine(std::string_view Name,
                                           unsigned WordBytes) {
  const auto *Entry = largeFileEntry(Name);
  // An off64_t fills one word where a word holds a 64-bit integer.
  if (!Entry || (Entry->Layout != LargeFileLayout::Routine &&
                 WordBytes < sizeof(int64_t)))
    return {};
  return Entry->Routine;
}

bool isKnownFunction(std::string_view Name) {
  return !declaringHeader(Name).empty();
}

const char *headerFor(std::string_view Name) {
  const std::string_view Header = declaringHeader(Name);
  return Header.empty() ? nullptr : Header.data();
}

const char *headerFor(std::string_view Name, BinaryFormat Format) {
  if (Format == BinaryFormat::COFF && Name == "_exit")
    return "stdlib.h";
  const auto *Prototype = libcPrototype(Name, Format);
  if (Prototype && Prototype->Format != BinaryFormat::Unknown)
    return nullptr;
  return headerFor(Name);
}

std::optional<LibCArity> libcArity(std::string_view Name, LibCVariant Variant,
                                   unsigned WordBytes) {
  Name = routineOfSymbol(Name, Variant);
  // A large-file routine passing its routine's arguments word for word takes
  // the routine's count of them (LibCLargeFile.def).
  if (const std::string_view Routine =
          largeFileArgumentsRoutine(Name, WordBytes);
      !Routine.empty())
    Name = Routine;
  if (Variant != LibCVariant::GNU) {
    if (std::optional<LibCArity> Arity = variant_rows::arity(Name, Variant))
      return Arity;
    // A routine variadic there takes no fixed arguments alone.
    if (variant_rows::variadic(Name, Variant))
      return std::nullopt;
  }
  // Microsoft's complex.h uses _Dcomplex/_Fcomplex records, whose carrier
  // depends on the target ABI. The native _Complex FP-register shorthand
  // cannot describe them; their full header types own call classification.
  if (Variant == LibCVariant::Windows && kNativeComplexNames.contains(Name))
    return std::nullopt;
  const size_t Row = kArityNames.find(Name);
  if (Row == kArityNames.size())
    return std::nullopt;
  return kArities[Row];
}

const LibCPrototype *libcPrototype(std::string_view Name, BinaryFormat Format) {
  const size_t Row = kPrototypeNames.find(Name);
  if (Row == kPrototypeNames.size())
    return nullptr;
  const LibCPrototype &Prototype = prototypeAt(Row);
  return Prototype.Format == BinaryFormat::Unknown || Prototype.Format == Format
             ? &Prototype
             : nullptr;
}

namespace {
/// What a declaration says of a result: the kinds of LibCReturnKinds.inc,
/// where a pointer to characters and one to anything have their own.
enum class ReturnKind : uint8_t { Void, Value, Pointer, Characters, Anything };

struct ReturnKindRow {
  std::string_view Name;
  ReturnKind Kind;
};

constexpr ReturnKindRow kReturnKindRows[] = {
#define NEVERD_LIBC_RETURN_KIND(NAME, KIND) {NAME, ReturnKind::KIND},
#include "neverd/libc/LibCReturnKinds.inc"
#undef NEVERD_LIBC_RETURN_KIND
};
constexpr auto kReturnKindNames = constantNames<kReturnKindRows>();
constexpr auto kReturnKinds = constantColumn<kReturnKindRows>(
    [](const ReturnKindRow &Row) { return Row.Kind; });

/// The kind of the result type a prototype spells.
ReturnKind returnKind(std::string_view Type) {
  if (Type == "void")
    return ReturnKind::Void;
  if (!isPointerType(Type))
    return ReturnKind::Value;
  if (Type.starts_with("const "))
    Type.remove_prefix(std::string_view("const ").size());
  if (Type == "void *")
    return ReturnKind::Anything;
  if (Type == "char *" || Type == "unsigned char *" || Type == "signed char *")
    return ReturnKind::Characters;
  return ReturnKind::Pointer;
}

std::optional<ReturnKind> declaredReturn(std::string_view Name,
                                         LibCVariant Variant) {
  // A large-file routine returns what its routine does.
  if (const std::string_view Routine = largeFileRoutine(Name); !Routine.empty())
    return declaredReturn(Routine, Variant);
  Name = routineOfSymbol(Name, Variant);
  // A Windows C runtime's own prototypes are COFF's (LibCPrototype::Format).
  const BinaryFormat Format = Variant == LibCVariant::Windows
                                  ? BinaryFormat::COFF
                                  : BinaryFormat::Unknown;
  if (const LibCPrototype *Prototype = libcPrototype(Name, Format))
    return returnKind(Prototype->Return);
  if (const std::optional<LibCResult> Result =
          variant_rows::result(Name, Variant))
    return *Result == LibCResult::Void    ? ReturnKind::Void
           : *Result == LibCResult::Value ? ReturnKind::Value
                                          : ReturnKind::Pointer;
  const size_t Row = kReturnKindNames.find(Name);
  if (Row == kReturnKindNames.size())
    return std::nullopt;
  return kReturnKinds[Row];
}
} // namespace

std::optional<LibCResult> libcResult(std::string_view Name,
                                     LibCVariant Variant) {
  const std::optional<ReturnKind> Kind = declaredReturn(Name, Variant);
  if (!Kind)
    return std::nullopt;
  return *Kind == ReturnKind::Void    ? LibCResult::Void
         : *Kind == ReturnKind::Value ? LibCResult::Value
                                      : LibCResult::Pointer;
}

LibCPointee libcResultPointee(std::string_view Name, LibCVariant Variant) {
  const std::optional<ReturnKind> Kind = declaredReturn(Name, Variant);
  if (!Kind || *Kind == ReturnKind::Void || *Kind == ReturnKind::Value)
    return LibCPointee::NoPointer;
  return *Kind == ReturnKind::Characters ? LibCPointee::Characters
         : *Kind == ReturnKind::Anything ? LibCPointee::Anything
                                         : LibCPointee::Other;
}

std::optional<bool> libcReturnsValue(std::string_view Name,
                                     LibCVariant Variant) {
  const std::optional<LibCResult> Result = libcResult(Name, Variant);
  if (!Result)
    return std::nullopt;
  return *Result != LibCResult::Void;
}

namespace {
struct DataObjectRow {
  std::string_view Name;
  const char *Header;
  const char *Type;
};

constexpr DataObjectRow kDataObjects[] = {
#define NEVERD_LIBC_DATA_OBJECT(NAME, HEADER, TYPE) {NAME, HEADER, TYPE},
#include "neverd/libc/LibCDataObjects.def"
};
constexpr auto kDataObjectNames = constantNames<kDataObjects>();

struct DoubleWordRow {
  std::string_view Name;
  unsigned WordBytes;
};

constexpr DoubleWordRow kDoubleWordResults[] = {
#define NEVERD_DOUBLE_WORD_RESULT(NAME, WORD_BYTES) {NAME, WORD_BYTES},
#include "neverd/libc/CompilerRuntimeDoubleWord.def"
};
constexpr auto kDoubleWordNames = constantNames<kDoubleWordResults>();
} // namespace

const char *headerOfDataObject(std::string_view Name) {
  const size_t Row = kDataObjectNames.find(Name);
  return Row == kDataObjectNames.size() ? nullptr : kDataObjects[Row].Header;
}

const char *typeOfDataObject(std::string_view Name) {
  const size_t Row = kDataObjectNames.find(Name);
  return Row == kDataObjectNames.size() ? nullptr : kDataObjects[Row].Type;
}

bool returnsDoubleWord(std::string_view Name, unsigned WordBytes) {
  const size_t Row = kDoubleWordNames.find(Name);
  return Row != kDoubleWordNames.size() &&
         kDoubleWordResults[Row].WordBytes == WordBytes;
}

std::optional<unsigned> outlineAtomicResultBytes(std::string_view Name) {
  // __aarch64_<operation><bytes>_<ordering>
  if (!Name.starts_with("__aarch64_"))
    return std::nullopt;
  Name.remove_prefix(std::string_view("__aarch64_").size());
  const auto Operation = Name.find_first_of("0123456789");
  if (Operation == std::string_view::npos)
    return std::nullopt;
  const std::string_view Kind = Name.substr(0, Operation);
  if (Kind != "cas" && Kind != "swp" && Kind != "ldadd" && Kind != "ldclr" &&
      Kind != "ldeor" && Kind != "ldset")
    return std::nullopt;
  Name.remove_prefix(Operation);
  const auto Separator = Name.find('_');
  if (Separator == std::string_view::npos)
    return std::nullopt;
  const std::string_view Bytes = Name.substr(0, Separator);
  const std::string_view Ordering = Name.substr(Separator + 1);
  if (Ordering != "relax" && Ordering != "acq" && Ordering != "rel" &&
      Ordering != "acq_rel")
    return std::nullopt;
  // Only compare-and-swap has a 16-byte form.
  for (const unsigned Width : {1u, 2u, 4u, 8u, 16u})
    if (Bytes == std::to_string(Width) && (Width != 16 || Kind == "cas"))
      return Width;
  return std::nullopt;
}

std::optional<LibCArity> libcArityForSymbol(std::string_view Name,
                                            LibCVariant Variant,
                                            unsigned WordBytes) {
  // Mach-O prepends one underscore to the C identifier `__error`, producing
  // `___error`.  Do not normalize it to `error`: GNU error(3) is a distinct
  // variadic function, while Darwin __error(void) takes no arguments.
  if (Name == "___error")
    return LibCArity{};
  // The underscores are part of a name another routine goes by
  // (`__exp_finite`).
  Name = routineOfSymbol(Name, Variant);
  while (!Name.empty() && Name.front() == '_')
    Name.remove_prefix(1);
  return libcArity(Name, Variant, WordBytes);
}

} // namespace neverd::libc
