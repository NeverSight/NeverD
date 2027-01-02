//===- HighCEmitter.cpp - High IR to C emitter ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Top-level orchestration for the HighIR C emitter: include generation,
/// forward declarations, and per-function dispatch.  Function and statement
/// rendering live in HighCFuncWriter.cpp and HighCStmtWriter.cpp; expression
/// rendering lives in HighCExprWriter.cpp and HighCExprBinOp.cpp.
///
//===----------------------------------------------------------------------===//

#include "neverd/backend/c/HighC/HighCEmitter.h"

#include "../../../loader/AArch64LinuxKallsyms.h"
#include "../../../loader/Swift/SwiftBooleanSourceBinding.h"
#include "../../../loader/Swift/SwiftErrorRuntime.h"
#include "../../AArch64ImmediateMemoryBase.h"
#include "../../AArch64LinuxAddress.h"
#include "../../ELFLinkNames.h"
#include "../../RelocatedCodePointer.h"
#include "../CCompilerRuntime.h"
#include "../CExceptionSupport.h"
#include "../CFloatConstant.h"
#include "../LibraryPrototype.h"
#include "../LinkedObjects.h"
#include "../NativeIntegerTypes.h"
#include "../OriginalImageSlotNotes.h"
#include "../UnalignedMemory.h"
#include "../VariadicImportStub.h"
#include "../WindowsPrintf.h"
#include "../render/MIPS/MIPSScalar.h"
#include "../render/X86/I386Regparm.h"
#include "../render/X86/Win64CallStackInput.h"
#include "../render/X86/X86AtomicRmw.h"
#include "../render/X86/X86Bound.h"
#include "../render/X86/X86DescriptorState.h"
#include "../render/X86/X86DivideError.h"
#include "../render/X86/X86FPStateHelpers.h"
#include "../render/X86/X86Flags.h"
#include "../render/X86/X86LinuxRegisterHelper.h"
#include "../render/X86/X86ScalarSystem.h"
#include "../render/X86/X86SegmentMemory.h"
#include "../render/X86/X86SystemRegister.h"
#include "../render/X86/X86SystemState.h"
#include "../render/X86/X86Virtualization.h"
#include "COFF/HighCWin64OpenCall.h"
#include "HighCWriter.h"

#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSSourceCompiler.h"
#include "neverd/backend/RISCV/RISCVCounterSource.h"
#include "neverd/backend/c/BitCast.h"
#include "neverd/backend/c/FloatingPointContract.h"
#include "neverd/backend/c/render/AArch64/AArch64AddressMemoryC.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthC.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthLoadC.h"
#include "neverd/backend/c/render/AArch64/AArch64ResultStorageC.h"
#include "neverd/backend/c/render/AArch64/AArch64ReturnProtectionC.h"
#include "neverd/backend/c/render/AArch64/AArch64WritebackMemoryC.h"
#include "neverd/backend/c/render/CRotateBuiltins.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/c/render/X86/X86SegmentAsm.h"
#include "neverd/backend/llvm/AArch64/AArch64SourceResultCall.h"
#include "neverd/backend/llvm/X86/LLVMX86DivideError.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X87Constant.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/ir/high/CxxObjectActions.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/HighExprVisits.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/HighSwiftErrorProjection.h"
#include "neverd/ir/high/ItaniumHandlers.h"
#include "neverd/ir/high/SEHFinallyBodies.h"
#include "neverd/ir/high/X86/X86FPStateShape.h"
#include "neverd/ir/intrinsics/AArch64/AArch64ExceptionReturn.h"
#include "neverd/ir/intrinsics/ARM/GameBoyAdvanceBIOS.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/intrinsics/X86/X86CompressExpand.h"
#include "neverd/ir/intrinsics/X86/X86FourSource.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/ir/intrinsics/X86/X86Unsupported.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedDynamicStack.h"
#include "neverd/ir/med/MedStackGuard.h"
#include "neverd/loader/AArch64MemoryImage.h"
#include "neverd/loader/ELF/ELFIndexedData.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"
#include "neverd/loader/ELF/PPC64FunctionDescriptor.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/loader/ObjC/ObjCFormattedCalls.h"

#define DEBUG_TYPE "neverd-highc-emitter"
#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/DataAccessWidths.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/c/render/HighC/HighCIntrinsicRender.h"
#include "neverd/backend/c/render/SyscallHelpers.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/NdMemoryNames.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/loader/MachO/DarwinRuntimeCalls.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/loader/StringLiteralSymbols.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86/X64DispatchFrame.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SaveAndRestore.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <bit>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

namespace neverd {

namespace {

/// Whether one pair of parentheses encloses all of \p Text.
bool enclosed(llvm::StringRef Text) {
  bool Enclosed = Text.size() >= 2 && Text.front() == '(';
  int Depth = 0;
  for (size_t I = 0; Enclosed && I < Text.size(); ++I) {
    const char C = Text[I];
    if (C == '"' || C == '\'') {
      // A literal's parentheses are no grouping.
      for (++I; I < Text.size() && Text[I] != C; ++I)
        if (Text[I] == '\\')
          ++I;
      continue;
    }
    Depth += C == '(' ? 1 : C == ')' ? -1 : 0;
    if (Depth == 0 && I + 1 < Text.size())
      Enclosed = false;
  }
  return Enclosed && Depth == 0;
}

/// `(uintptr_t)` applied to \p Address, keeping one pair of parentheses when
/// a pair already encloses all of it: `(uintptr_t)(frame_base - 80)`. An
/// address that is such a conversion already stays as it is:
/// `(uintptr_t)&stack_storage.var_m50`.
std::string uintptrOf(llvm::StringRef Address) {
  if (c_memory::integerConversion(Address))
    return Address.str();
  if (enclosed(Address))
    return "(uintptr_t)" + Address.str();
  return "(uintptr_t)(" + Address.str() + ")";
}

/// How many pointer words a long image initializer gives each line.
constexpr uint64_t ImageWordsPerLine = 8;
/// The characters a line of a long list or string of image bytes holds at
/// most, and from how many a string's line ends after a NUL or a newline.
constexpr uint64_t ImageLineChars = 96;
constexpr uint64_t ImageStringBreakChars = 48;

/// A byte as an element of a list of image bytes: text as its character, a
/// zero as 0, and any other byte in hexadecimal.
std::string byteListElement(uint8_t Byte) {
  if (!Byte)
    return "0";
  if (Byte == '\'' || Byte == '\\')
    return {'\'', '\\', static_cast<char>(Byte), '\''};
  if (Byte >= 32 && Byte < 127)
    return {'\'', static_cast<char>(Byte), '\''};
  return "0x" + llvm::utohexstr(Byte);
}

unsigned partialIntegerBytes(const TypeRef &Type) {
  if (!Type ||
      (Type->Kind != NdTypeKind::Int && Type->Kind != NdTypeKind::Unknown))
    return 0;
  const unsigned Size = Type->Size;
  return Size && (Size & (Size - 1)) ? Size : 0;
}

void validateAtomicIntegerWidth(const TypeRef &Type) {
  if (partialIntegerBytes(Type))
    llvm::report_fatal_error(
        "HighC atomic access requires a supported machine width");
}

const char *atomicOrderingToken(NdMemoryOrdering Ordering) {
  switch (Ordering) {
  case NdMemoryOrdering::Relaxed:
    return "__ATOMIC_RELAXED";
  case NdMemoryOrdering::Acquire:
    return "__ATOMIC_ACQUIRE";
  case NdMemoryOrdering::Release:
    return "__ATOMIC_RELEASE";
  case NdMemoryOrdering::AcquireRelease:
    return "__ATOMIC_ACQ_REL";
  case NdMemoryOrdering::SequentiallyConsistent:
    return "__ATOMIC_SEQ_CST";
  case NdMemoryOrdering::None:
    break;
  }
  llvm::report_fatal_error("plain memory access has no atomic order token");
}

const char *atomicCmpXchgFailureOrderingToken(NdMemoryOrdering Ordering) {
  switch (Ordering) {
  case NdMemoryOrdering::Relaxed:
  case NdMemoryOrdering::Release:
    return "__ATOMIC_RELAXED";
  case NdMemoryOrdering::Acquire:
  case NdMemoryOrdering::AcquireRelease:
    return "__ATOMIC_ACQUIRE";
  case NdMemoryOrdering::SequentiallyConsistent:
    return "__ATOMIC_SEQ_CST";
  case NdMemoryOrdering::None:
    break;
  }
  llvm::report_fatal_error("atomic compare-exchange requires memory ordering");
}

void validateAtomicLoadOrdering(NdMemoryOrdering Ordering) {
  if (Ordering == NdMemoryOrdering::Release ||
      Ordering == NdMemoryOrdering::AcquireRelease)
    llvm::report_fatal_error("release ordering is invalid on a load");
}

void validateAtomicStoreOrdering(NdMemoryOrdering Ordering) {
  if (Ordering == NdMemoryOrdering::Acquire ||
      Ordering == NdMemoryOrdering::AcquireRelease)
    llvm::report_fatal_error("acquire ordering is invalid on a store");
}

unsigned cMemoryAddressSpace(NdMemoryAddressSpace AddressSpace) {
  if (AddressSpace == NdMemoryAddressSpace::Default)
    llvm::report_fatal_error(
        "default memory does not have a target address-space attribute");
  return llvmX86MemoryAddressSpace(AddressSpace);
}

void validateMemoryAddressSpaceForC(NdMemoryAddressSpace AddressSpace,
                                    Arch TargetArch) {
  if (!isKnownMemoryAddressSpace(AddressSpace))
    llvm::report_fatal_error("unknown NeverD memory address space");
  if (AddressSpace != NdMemoryAddressSpace::Default &&
      TargetArch != Arch::X86 && TargetArch != Arch::X64)
    llvm::report_fatal_error(
        "FS/GS memory address spaces require an x86 C target");
}

std::string memoryHelperName(llvm::StringRef Operation, llvm::StringRef Type,
                             NdMemoryOrdering Ordering,
                             NdMemoryAddressSpace AddressSpace) {
  std::string Name = "neverd_mem_" + Operation.str() + "_";
  if (AddressSpace != NdMemoryAddressSpace::Default)
    Name += std::string(memoryAddressSpaceName(AddressSpace)) + "_";
  if (Ordering != NdMemoryOrdering::None)
    Name += std::string(memoryOrderingName(Ordering)) + "_";
  if (auto Suffix = c_memory::suffix(Type); !Suffix.empty())
    return Name + Suffix;
  if (Type.consume_front("unsigned _BitInt(") && Type.consume_back(")"))
    return Name + "u" + Type.str();
  if (Type.consume_front("_BitInt(") && Type.consume_back(")"))
    return Name + "i" + Type.str();
  return Name + canonicalizeCProjectionIdentifier(Type);
}

bool isBareCIntegerLiteral(llvm::StringRef S) {
  if (S.empty())
    return false;
  if (S.front() == '-')
    S = S.drop_front();
  if (S.empty())
    return false;
  if (S.starts_with("0x") || S.starts_with("0X")) {
    S = S.drop_front(2);
    return !S.empty() && llvm::all_of(S, llvm::isHexDigit);
  }
  return llvm::all_of(S, llvm::isDigit);
}

std::string atomicValueCast(llvm::StringRef Type, llvm::StringRef Val) {
  if (Val.starts_with("(" + Type.str() + ")"))
    return Val.str();
  if (isBareCIntegerLiteral(Val))
    return Val.str();
  return "(" + Type.str() + ")(" + Val.str() + ")";
}

std::string memoryPointerCast(llvm::StringRef Type, llvm::StringRef Address,
                              NdMemoryAddressSpace AddressSpace, bool IsConst) {
  std::string Qualified = IsConst ? "const " : "";
  Qualified += Type.str();
  if (AddressSpace != NdMemoryAddressSpace::Default)
    Qualified += " __attribute__((address_space(" +
                 std::to_string(cMemoryAddressSpace(AddressSpace)) + ")))";
  // addrStr already emits `(uintptr_t)base + imm` for typed pointer offsets.
  // Another integer round-trip is `*(T *)(uintptr_t)((uintptr_t)p + 8)`.
  // A displayed member's address can point to a pointer, signed integer or
  // floating object even when the machine operation accesses unsigned bits.
  // Retain the operation's exact pointee type for atomic builtin operands.
  if (Address.starts_with("&"))
    return "(" + Qualified + " *)(" + Address.str() + ")";
  if (Address.contains("(uintptr_t)"))
    return "(" + Qualified + " *)(" + Address.str() + ")";
  return "(" + Qualified + " *)" + uintptrOf(Address);
}

} // anonymous namespace

namespace {
/// Whether \p Id's C spelling needs the architecture's intrinsic headers.
/// A trap instruction C names __builtin_trap is the compiler's own builtin,
/// or the instruction as inline assembly, as LLVM C spells llvm.trap: no
/// header declares either.
bool intrinsicCNameNeedsHeader(Intrinsic Id) {
  // The alignment check and x87 operations use a builtin or assembly.
  // Scalar system operations have their own adapter and MSVC header rule.
  if (Id == Intrinsic::RequireAligned || isX87ConstantControlIntrinsic(Id) ||
      isX86ScalarSystemIntrinsic(Id))
    return false;
  const char *Name = intrinsicCName(Id);
  return Name && !spu::effect(Id) && llvm::StringRef(Name) != "__builtin_trap";
}

/// Whether C takes the signature \p Func is emitted with, its debug
/// information's where it has any (\p Declared), for a hosted program's
/// main: an int result and no parameter, or argc and argv, and maybe envp
/// (C11 5.1.2.2.1). A main that never returns is still main: the unit
/// declares it with no function specifier, which C allows none of there
/// (6.7.4), where it stepped aside under another name and the program the
/// unit builds had no main.
bool hasMainSignature(const HighFunc &Func,
                      const std::optional<FunctionSym> &Declared) {
  auto Int = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Int && Type->Size == 4;
  };
  // `char **`: plain char, which a signed or unsigned byte is not.
  auto Strings = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
           Type->Pointee->Kind == NdTypeKind::Ptr && Type->Pointee->Pointee &&
           Type->Pointee->Pointee->Kind == NdTypeKind::Int &&
           Type->Pointee->Pointee->Size == 1 &&
           Type->Pointee->Pointee->SourceName == "char";
  };
  std::vector<TypeRef> Params;
  TypeRef Result = Func.ReturnType;
  if (Declared && Declared->ReturnType) {
    Result = Declared->ReturnType;
    for (const auto &[Name, Type] : Declared->Params)
      Params.push_back(Type);
  } else {
    for (const HighParam &Param : Func.Params)
      Params.push_back(Param.Type);
  }
  if (!Int(Result) ||
      (Params.size() != 0 && Params.size() != 2 && Params.size() != 3))
    return false;
  return Params.empty() ||
         (Int(Params[0]) && llvm::all_of(llvm::drop_begin(Params), Strings));
}
} // namespace

bool HighCWriter::useMsvcSegmentedRead(const TypeRef &Ty) const {
  if (!Ty || (Ty->Kind != NdTypeKind::Int && Ty->Kind != NdTypeKind::Ptr) ||
      !x86SegmentedReadIntrinsic(false, Ty->Size))
    return false;
  // Realigned registration frames keep their explicit FS memory helpers.
  // Collection must choose those helpers whenever expression rendering does.
  if (CurrentFunc && preservesRegistrationMemory(*CurrentFunc))
    return false;
  return (CurrentFunc && CurrentFunc->ExceptionMetadata &&
          !exceptionEncodingIsOutsideWindows(
              CurrentFunc->ExceptionMetadata->Encoding)) ||
         (Opts.Image && Opts.Image->abiFormat() == BinaryFormat::COFF);
}

bool HighCWriter::isProgramMain(const HighFunc &Func) const {
  if (!Opts.WholeProgram)
    return false;
  const auto Identifier = FunctionIdentifiers.find(&Func);
  return Identifier != FunctionIdentifiers.end() &&
         Identifier->second == "main";
}

bool HighCWriter::takesMainSignature(const HighFunc &Func) const {
  return hasMainSignature(Func, Dbg && Func.Entry ? debugFunction(Func)
                                                  : std::nullopt);
}

static bool isAtomicReadModifyWrite(const HighExpr &E) {
  return E.Kind == ExprKind::BinOp &&
         (E.Op == NdOp::ATOMIC_ADD || E.Op == NdOp::ATOMIC_XCHG ||
          E.Op == NdOp::ATOMIC_CMPXCHG);
}

static bool isImageCursorBase(const HighExpr &E) {
  return E.Kind == ExprKind::Const &&
         (E.ConstProvenance == ConstantAddressProvenance::Address ||
          E.ConstProvenance == ConstantAddressProvenance::DataAddress);
}

// The import library's stdcall jump owns the API's name. The translated
// stub needs a different identifier even if it calls the API directly.
static bool namesWin32Import(const CEmitterOptions &Opts, const HighFunc &Func,
                             llvm::StringRef Name, const DebugContext *Debug) {
  if (!Func.Entry || !Opts.Image || Opts.TheArch != Arch::X86 ||
      Opts.Format != BinaryFormat::COFF)
    return false;
  const auto *Imp = Opts.Image->findImportStubAt(Func.Entry);
  return Imp && Imp->Name == Name &&
         c_library::win32ImportBytes(*Opts.Image, *Imp, Debug);
}

namespace {

// Each unit-wide inventory sees the statement's filters and computed callee.
// A child call can claim a symbol before its enclosing call, so allow the
// name inventory to visit children first without recursing on the C++ stack.
class UnitExpressions {
  struct Pending {
    const ExprPtr *Owner;
    bool Expanded = false;
  };
  HighExprSet Seen;
  llvm::SmallVector<Pending, 16> Work;

public:
  enum class Order { ParentFirst, ChildrenFirst };

  template <class F>
  void visit(const HighStmt &Stmt, F &&Check,
             Order VisitOrder = Order::ParentFirst) {
    forEachExprAndFilter(Stmt, [&](const ExprPtr &Root) {
      Work.push_back({&Root});
      while (!Work.empty()) {
        const auto [Owner, Expanded] = Work.pop_back_val();
        const auto &Expr = *Owner;
        if (Expanded) {
          Check(Expr.get());
          continue;
        }
        if (!firstVisitThroughOwner(Expr, Seen))
          continue;
        if (VisitOrder == Order::ChildrenFirst &&
            (!Expr->Operands.empty() || Expr->IndirectTarget))
          Work.push_back({Owner, true});
        else
          Check(Expr.get());
        if (Expr->IndirectTarget)
          Work.push_back({&Expr->IndirectTarget});
        for (const auto &Operand : llvm::reverse(Expr->Operands))
          Work.push_back({&Operand});
      }
    });
  }
};

} // namespace

void HighCWriter::prepareFunctionIdentifiers(
    const std::vector<HighFunc> &Funcs,
    llvm::SmallVectorImpl<const HighExpr *> &ExternalCalls) {
  GlobalIdentifierAllocator = CProjectionIdentifierAllocator{};
  // A function or an object steps around the names the definitions give
  // storage and values of their own, which would hide it.
  for (const llvm::StringLiteral Name : writerVariableNames())
    GlobalIdentifierAllocator.allocateVerbatim(Name);
  // The ordinary identifiers the record definitions declare are the
  // program's names (prepareRecordDefinitions): its typedefs, enumerators,
  // and a header's function named like its record (<sys/sysinfo.h>'s
  // sysinfo), which the unit's own names step around and no typedef of the
  // unit's declares again.
  for (const std::string &Name : RecordDefinitions.Identifiers)
    GlobalIdentifierAllocator.allocateVerbatim(Name);
  for (const std::string &Name : RecordDefinitions.Enumerations)
    GlobalIdentifierAllocator.allocateVerbatim(Name);
  FunctionIdentifiers.clear();
  FunctionSymbolNames.clear();
  FunctionIdentifiersBySourceName.clear();
  OrdinaryFunctions.clear();
  ExternalFunctionIdentifiers.clear();
  ExternalCallSources.clear();
  RegisterPairCallees.clear();
  StdcallImportPops = Opts.Image ? c_library::stdcallImportPops(*Opts.Image)
                                 : c_library::ImportPops();
  ExternalSourceIdentifiers.clear();
  DefinedFuncs.clear();
  DefinedFunctionsByIdentifier.clear();
  DefinedFunctionsByAddress.clear();

  // Imported runtime veneers are ordinary discovered functions, and can
  // therefore carry the same source spelling as the external API they jump
  // to.  Give the linked API first choice of that spelling so the veneer gets
  // a distinct C identifier instead of recursively calling itself.
  std::set<std::string> LinkedRuntimeNames;
  std::set<std::string> DarwinLinkNames;
  MayHaveCursorBase = false;
  UnitExpressions Expressions;
  const auto Visit = [&](const HighExpr *Expr) {
    MayHaveCursorBase |= isImageCursorBase(*Expr);
    // A native kernel signature still needs an image identifier when
    // its symbol collides with a C header and only the caller is emitted.
    if (Expr->Kind == ExprKind::Call && Expr->IntrinsicId == Intrinsic::None &&
        !Expr->IsIndirectCall &&
        (!Expr->SourceCallHint ||
         (Opts.Image && Opts.Image->AArch64LinuxKernel &&
          Expr->SourceCallHint->CallKind == SourceCallTypeHint::Kind::Native)))
      ExternalCalls.push_back(Expr);
    if (Expr->SourceCallHint) {
      const auto &Hint = *Expr->SourceCallHint;
      using Kind = SourceCallTypeHint::Kind;
      std::string Name;
      if (Hint.CallKind == Kind::ObjCRuntimeCall ||
          Hint.CallKind == Kind::SwiftRuntimeCall)
        Name = Hint.TargetName;
      else if (Hint.CallKind == Kind::DarwinRuntimeCall) {
        if (Hint.Signature.Origin ==
                SourceFunctionTypeHint::OriginKind::DarwinSDK ||
            (Hint.Signature.Origin ==
                 SourceFunctionTypeHint::OriginKind::DarwinRuntime &&
             Hint.TargetName == "__isPlatformVersionAtLeast")) {
          Name = "neverd_darwin_" + Hint.TargetName;
          DarwinLinkNames.insert(Hint.TargetName);
        } else
          Name = Hint.TargetName;
      }
      if (Hint.CallKind == Kind::SwiftBooleanProjection)
        Name = swiftBooleanSourceName(Hint.TargetName);
      if (!Name.empty())
        LinkedRuntimeNames.insert(std::move(Name));
    }
  };
  for (const auto &Func : Funcs)
    walkStmts(Func.Body, [&](const HighStmt &Stmt) {
      Expressions.visit(Stmt, Visit, UnitExpressions::Order::ChildrenFirst);
    });
  for (const auto &Name : LinkedRuntimeNames) {
    llvm::StringRef RenderedName(Name);
    // Darwin's underscored C runtime APIs already carry their source-level
    // underscore.  Other Mach-O imports have one platform decoration removed
    // before reaching the source-call layer.
    const bool ExactDarwinName = Name == "__stack_chk_fail" ||
                                 llvm::StringRef(Name).starts_with("_Block_");
    if (!ExactDarwinName)
      RenderedName.consume_front("_");
    const auto Identifier =
        GlobalIdentifierAllocator.allocate(RenderedName, "nd_external");
    ExternalFunctionIdentifiers.emplace(Name, Identifier);
    ExternalFunctionIdentifiers.try_emplace(RenderedName.str(), Identifier);
  }
  // The C alias and its assembler link name occupy different namespaces in
  // the declaration, but defining the latter as an ordinary C function still
  // interposes on the imported API. Reserve its exact source spelling too,
  // including underscores that belong to the Darwin API itself.
  for (const auto &Name : DarwinLinkNames)
    GlobalIdentifierAllocator.allocate(Name, "nd_external");

  for (const HighFunc &Func : Funcs) {
    std::string SourceName = Func.Name;
    if (Func.Entry &&
        (SourceName.empty() || isSynthesizedFuncName(SourceName))) {
      if (Dbg) {
        if (auto Sym = debugFunction(Func); Sym && !Sym->Name.empty())
          SourceName = std::move(Sym->Name);
      }
      if ((SourceName.empty() || isSynthesizedFuncName(SourceName)) &&
          Opts.Image) {
        const std::string &FromImage = imageFunctionNameAt(Func.Entry);
        if (!FromImage.empty() && !isSynthesizedFuncName(FromImage))
          SourceName = FromImage;
      }
    }
    if (SourceName.empty())
      continue;
    DefinedFuncs[SourceName] = &Func;
    if (Func.Entry) {
      auto [It, Added] = DefinedFunctionsByAddress.emplace(Func.Entry, &Func);
      if (!Added)
        It->second = nullptr;
    }
    const llvm::StringRef SymbolName =
        cNameOfSymbol(SourceName, Opts.Format, Opts.TheArch);
    // An ELF _foo and foo are distinct routines. Only the target ABI's
    // decoration creates another spelling of the same definition.
    if (SymbolName != SourceName)
      DefinedFuncs[SymbolName.str()] = &Func;
    FunctionSymbolNames.emplace(&Func, SymbolName.str());
    const llvm::StringRef RenderedName =
        cDefinitionName(SymbolName, Opts.Format);
    // The image's own copy of a C library routine steps aside from the
    // header's name, as LLVM-C's does: by the identifier it would take, as a
    // C++ `sigaddset(unsigned long*, int)` would take `sigaddset`, or by its
    // prototype, which a C library's headers give (`__strlen_chk`).
    std::string Stem = mips::entryStubDefinitionStem(Opts.Image, RenderedName);
    if (Stem.empty())
      Stem = RenderedName.str();
    Stem = canonicalizeCProjectionIdentifier(Stem, "nd_function");
    if (Func.Entry &&
        (copiesHeaderRoutine(Stem, Opts.Format, Opts.Image) ||
         libraryDeclaresDefinition(Func) ||
         (Opts.WholeProgram &&
          privateDoubleWordRoutine(Stem, Opts.Image) == Func.Entry))) {
      Stem += "_" + llvm::utohexstr(Func.Entry);
      HeaderRoutineCopies.insert(&Func);
    }
    // C holds a whole program's main to the result and parameters C gives
    // main, not those the code has (make's `_Noreturn void main(int32_t,
    // int64_t, void*)`): one whose signature C rejects steps aside as
    // LLVM-C's whole-module main does, the C runtime reaching it by its
    // address.
    else if (Opts.WholeProgram && Func.Entry && Stem == "main" &&
             !takesMainSignature(Func))
      Stem += "_" + llvm::utohexstr(Func.Entry);
    else if (namesWin32Import(Opts, Func, Stem, Dbg))
      Stem += "_" + llvm::utohexstr(Func.Entry);
    std::string Identifier = GlobalIdentifierAllocator.allocateVerbatim(Stem);
    noteFunctionSymbol(Identifier, SymbolName);
    FunctionIdentifiers.emplace(&Func, Identifier);
    DefinedFunctionsByIdentifier.emplace(Identifier, &Func);
    FunctionIdentifiersBySourceName.try_emplace(SourceName, Identifier);
    FunctionIdentifiersBySourceName.try_emplace(RenderedName.str(), Identifier);
  }
  readUnnamedCodeSlots();
}

std::string HighCWriter::sourceCallName(const HighExpr &E,
                                        const SourceCallTypeHint &Hint) const {
  // A kernel prototype supplies the type, not a unique ELF linkage name.
  // Keep its original spelling for a definition in this unit. For an
  // omitted routine use the same address owner as an untyped call.
  std::string Name = E.CallTarget.empty() ? Hint.TargetName : E.CallTarget;
  if (Opts.Image && Opts.Image->AArch64LinuxKernel &&
      Hint.CallKind == SourceCallTypeHint::Kind::Native && !E.IsIndirectCall &&
      E.CallAddr && E.CallAddr == Hint.TargetAddress &&
      !DefinedFunctionsByAddress.count(E.CallAddr))
    qualifyELFLinkName(ELFLinkOwners, *Opts.Image, E.CallAddr, Name);
  return Name;
}

void HighCWriter::prepareExternalFunctionIdentifiers(
    const std::vector<HighFunc> &Funcs,
    llvm::ArrayRef<const HighExpr *> ExternalCalls) {
  // An omitted ELF callback can share its linker spelling with another
  // file's function or object, even if neither definition is emitted.
  // Distinct C identifiers with the same asm label would still bind to
  // the same target.
  if (!AddressTakenFunctions.empty() && Opts.Image &&
      hasELFLinkNames(*Opts.Image)) {
    AddressTakenFunctions.clear();
    for (auto &[Addr, Target] : FunctionAddressNames) {
      if (Target.Definition)
        continue;
      auto &Name = Target.Symbol;
      const auto It = FunctionIdentifiersBySourceName.find(Name);
      const llvm::StringRef Local = It != FunctionIdentifiersBySourceName.end()
                                        ? llvm::StringRef(It->second)
                                        : llvm::StringRef();
      qualifyELFLinkName(ELFLinkOwners, *Opts.Image, Addr, Name, Local);
      AddressTakenFunctions.insert(Name);
    }
  }
  // Distinct external callees stay distinct.  Symbols whose identifiers are
  // spelled from them can share a stem: Itanium C++ overloads and constructor
  // variants (`_ZN12QDomNodeListC1Ev` and `...C2EP19...` are both
  // `QDomNodeList_ctor`), instances of one Rust generic, Go and GCC names
  // with punctuation, MSVC C++ overloads and instances of one template.  Each
  // symbol of such a stem takes its own identifier, in encounter order after a
  // symbol that is its own identifier: one declaration types every call to an
  // identifier, and links it to one function.
  std::map<std::string, std::vector<std::string>> SymbolsByStem;
  std::map<std::string, std::set<std::string>> SourcesBySymbol;
  ImageHeaderSymbols.clear();
  NumberedStems.clear();
  for (const HighExpr *Expr : ExternalCalls) {
    const auto &Hint = Expr->SourceCallHint;
    const std::string SourceName =
        Hint ? sourceCallName(*Expr, *Hint) : resolvedCallTarget(*Expr);
    if (SourceName.empty() ||
        FunctionIdentifiersBySourceName.count(SourceName) ||
        ExternalFunctionIdentifiers.count(SourceName))
      continue;
    const std::string Symbol =
        cNameOfSymbol(SourceName, Opts.Format, Opts.TheArch).str();
    std::string Stem = canonicalizeCProjectionIdentifier(Symbol, "nd_function");
    // A single-entry load can omit the callee's symbol. A direct target in
    // image code still owns its recovered signature and assembler link name.
    if (Expr->CallAddr && copiesHeaderRoutine(Stem, Opts.Format, Opts.Image) &&
        Opts.Image && !Opts.Image->findImportAt(Expr->CallAddr) &&
        !Opts.Image->findImportStubAt(Expr->CallAddr) &&
        (Opts.Image->isCodeAddress(Expr->CallAddr) ||
         isOwnFunctionName(SourceName, Funcs))) {
      Stem += "_" + llvm::utohexstr(Expr->CallAddr);
      const auto [It, Added] = ImageHeaderSymbols.try_emplace(
          Symbol, static_cast<int>(Expr->Operands.size()));
      // Only a consistent list of machine words gets a fixed word
      // declaration. Varying or non-integer operands keep their own types.
      if (Opts.Format != BinaryFormat::ELF ||
          (!Added && It->second != static_cast<int>(Expr->Operands.size())) ||
          llvm::any_of(Expr->Operands, [&](const auto &Arg) {
            return !Arg || !Arg->Type ||
                   (Arg->Type->Kind != NdTypeKind::Int &&
                    Arg->Type->Kind != NdTypeKind::Ptr) ||
                   Arg->Type->Size > pointerBytes(Opts.TheArch);
          }))
        It->second.reset();
    } else if (Hint)
      continue;
    auto &Symbols = SymbolsByStem[Stem];
    if (!llvm::is_contained(Symbols, Symbol))
      Symbols.push_back(Symbol);
    SourcesBySymbol[Symbol].insert(SourceName);
  }
  // A vtable may take the address of other instances of the function a
  // direct call reaches. Include those symbols when assigning the called
  // stem, so neither their slots nor the call bind to a different instance.
  for (const std::string &SourceName : AddressTakenFunctions) {
    const std::string Symbol =
        cNameOfSymbol(SourceName, Opts.Format, Opts.TheArch).str();
    const auto Called = SymbolsByStem.find(
        canonicalizeCProjectionIdentifier(Symbol, "nd_function"));
    if (Called == SymbolsByStem.end())
      continue;
    if (!llvm::is_contained(Called->second, Symbol))
      Called->second.push_back(Symbol);
    SourcesBySymbol[Symbol].insert(SourceName);
  }
  for (auto &[Stem, Symbols] : SymbolsByStem) {
    if (llvm::none_of(Symbols,
                      [&](const std::string &Symbol) {
                        return ImageHeaderSymbols.count(Symbol);
                      }) &&
        (Symbols.size() < 2 ||
         llvm::none_of(Symbols, identifierSpelledFromSymbol)))
      continue;
    std::stable_partition(Symbols.begin(), Symbols.end(),
                          [](const std::string &Symbol) {
                            return !identifierSpelledFromSymbol(Symbol);
                          });
    for (const std::string &Symbol : Symbols) {
      const std::string Identifier =
          GlobalIdentifierAllocator.allocate(Stem, "nd_external");
      ExternalFunctionIdentifiers.emplace(Identifier, Identifier);
      if (Identifier != Stem)
        NumberedStems.emplace(Identifier, Stem);
      noteFunctionSymbol(Identifier, Symbol);
      for (const std::string &SourceName : SourcesBySymbol[Symbol])
        ExternalSourceIdentifiers[SourceName] = Identifier;
    }
  }
  // The unit's functions, objects and types have their names: those of the
  // definitions' values keep clear of them from here on.
  ValueNumbersOf = nullptr;
  FileScopeNumbers = {};
  GlobalIdentifierAllocator.forEach(
      [&](llvm::StringRef Name) { FileScopeNumbers.hold(Name); });
  for (const auto &[Stem, Symbols] : SymbolsByStem)
    FileScopeNumbers.hold(Stem);
  for (const std::string &SourceName : AddressTakenFunctions)
    FileScopeNumbers.hold(cNameOfSymbol(SourceName, Opts.Format, Opts.TheArch));
}

llvm::StringRef HighCWriter::msvcMemberStem(llvm::StringRef Identifier) const {
  const auto It = NumberedStems.find(
      std::string_view(Identifier.data(), Identifier.size()));
  return It == NumberedStems.end() ? Identifier : llvm::StringRef(It->second);
}

const MsvcCallee *HighCWriter::msvcMember(llvm::StringRef Identifier) const {
  if (OrdinaryFunctions.contains(Identifier))
    return nullptr;
  return msvcCallee(msvcMemberStem(Identifier), Opts.Format,
                    Opts.ItaniumCxxABI);
}

void HighCWriter::noteFunctionSymbol(llvm::StringRef Identifier,
                                     llvm::StringRef Symbol) const {
  if (const MsvcCallee *Member = msvcMember(Identifier);
      Member && !isMsvcCallee(*Member, Symbol))
    OrdinaryFunctions.insert(Identifier);
}

std::string HighCWriter::functionIdentifier(const HighFunc &Func) const {
  if (auto It = FunctionIdentifiers.find(&Func);
      It != FunctionIdentifiers.end())
    return It->second;
  return canonicalizeCProjectionIdentifier(
      cDefinitionName(cNameOfSymbol(Func.Name, Opts.Format, Opts.TheArch),
                      Opts.Format),
      "nd_function");
}

std::string HighCWriter::functionIdentifier(llvm::StringRef SourceName) const {
  const std::string_view Name(SourceName.data(), SourceName.size());
  if (auto It = FunctionIdentifiersBySourceName.find(Name);
      It != FunctionIdentifiersBySourceName.end())
    return It->second;
  if (auto It = ExternalSourceIdentifiers.find(Name);
      It != ExternalSourceIdentifiers.end())
    return It->second;
  if (auto It = ExternalFunctionIdentifiers.find(Name);
      It != ExternalFunctionIdentifiers.end())
    return It->second;
  // A builtin a pass calls is spelled as C spells it; no symbol names it.
  if (SourceName.starts_with("__builtin_"))
    return SourceName.str();
  // A reference keeps its symbol's exact C name, which it links by.
  auto [Spelled, First] = ReferenceIdentifiers.try_emplace(SourceName);
  if (First) {
    Spelled->second = canonicalizeCProjectionIdentifier(
        cNameOfSymbol(SourceName, Opts.Format, Opts.TheArch), "nd_function");
    ReferencedFunctionSymbols.try_emplace(Spelled->second, SourceName.str());
    noteFunctionSymbol(Spelled->second, SourceName);
  }
  return Spelled->second;
}

std::string HighCWriter::memoryTypeName(const TypeRef &Ty) const {
  std::string Name = typeToC(Ty);
  return Name == "void" ? "uint32_t" : Name;
}

std::string HighCWriter::accessTypeName(const TypeRef &Ty) const {
  std::string Name = memoryTypeName(Ty);
  if (UnalignedTypesWritten)
    if (std::string Alias = c_memory::alias(Name, Opts.ScalarPointers);
        !Alias.empty())
      return Alias;
  return Name;
}

std::optional<c_float::Conversion>
HighCWriter::floatToIntegerConversion(const HighExpr &E) const {
  if (E.Kind != ExprKind::UnaryOp ||
      (E.Op != NdOp::FLOAT_FLOAT2INT && E.Op != NdOp::FLOAT_FLOAT2UINT &&
       E.Op != NdOp::FLOAT_TRUNC))
    return std::nullopt;
  if (E.Operands.size() != 1 || !E.Operands[0] || !E.Operands[0]->Type ||
      E.Operands[0]->Type->Kind != NdTypeKind::Float || !E.Type ||
      E.Type->Kind != NdTypeKind::Int)
    throw std::runtime_error("unsupported HighC float conversion shape");
  c_float::Conversion Shape{
      unsigned(E.Type->Size * 8), unsigned(E.Operands[0]->Type->Size * 8),
      E.Op != NdOp::FLOAT_FLOAT2UINT, fpToIntegerPolicy(Opts.TheArch)};
  Shape.validate();
  return Shape;
}

std::vector<TypeRef>
HighCWriter::collectMemoryTypes(const std::vector<HighFunc> &Funcs) {
  std::vector<TypeRef> FramePointers;
  std::set<std::string> Names;
  StackAllocationSizeHelper.clear();
  StackCheckHelper.clear();
  X86DivideErrorHelper.clear();
  GBADivisionHelper.clear();
  GBASqrtHelper.clear();
  FloatToIntegerHelpers.clear();
  RoundEvenHelpers.clear();
  FloatExtremaHelpers.clear();
  LeadingZeroHelpers.clear();
  SaturatingLaneHelpers.clear();
  AArch64MemoryHelpers.clear();
  ScalarLSEBuiltins.clear();
  PartialIntegerBytes.clear();
  SegmentedMemoryTypes.clear();
  AtomicLoadTypes.clear();
  AtomicStoreTypes.clear();
  RequiresClangAddressSpaces = false;
  WritesMISA = false;
  AccessedScalars = {};
  Has256BitInteger = false;
  Has512BitInteger = false;
  Int128AsBitInt = false;
  X87Helpers.clear();
  X86FPStateHelpers.clear();
  X86SignedDivideChecks.clear();
  MIPSScalarHelpers.clear();
  UsesX87Extended = false;
  // A unit can hold two bodies of one entry, and a later unit a body at a
  // freed one's address.
  ParamCacheOf = nullptr;
  EmittedParamIndices.clear();
  // Native SVE values use ACLE types despite their integer storage in HighIR.
  // x86 values and checked aggregate-call result bridges use scalar carriers.
  const bool ProjectsScalarWideIntegers =
      Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64;
  const bool TargetHasInt128 = cTargetHasInt128(Opts.TheArch);
  auto CollectWideType = [&](const TypeRef &Type, bool ScalarResult = false) {
    if (const unsigned Bytes = partialIntegerBytes(Type))
      PartialIntegerBytes.emplace(typeToC(Type), Bytes);
    const bool ScalarInteger = (ProjectsScalarWideIntegers || ScalarResult) &&
                               Type && Type->Kind == NdTypeKind::Int;
    Has256BitInteger |= ScalarInteger && Type->Size == 32;
    Has512BitInteger |= ScalarInteger && Type->Size == 64;
    Int128AsBitInt |= !TargetHasInt128 && Type &&
                      Type->Kind == NdTypeKind::Int && Type->Size == 16;
    UsesX87Extended |= Type && Type->Kind == NdTypeKind::Float &&
                       Type->Size == 10 && Type->SourceName.empty();
  };
  HighExprSet Seen;
  std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
    if (!Seen.insert(&E).second)
      return;
    if (StackAllocationSizeHelper.empty() && E.Kind == ExprKind::Call &&
        !E.IsIndirectCall && E.CallTarget == "__builtin_alloca" &&
        E.Operands.size() == 1 &&
        dynamicStackCallArea(Opts.TheArch, Opts.Format))
      StackAllocationSizeHelper =
          MemoryIdentifiers.allocate("neverd_stack_allocation_size");
    CollectWideType(E.Type, E.Kind == ExprKind::Call &&
                                E.FloatingCallSignature &&
                                E.FloatingCallSignature->ReturnElements);
    CollectWideType(E.CastTo);
    if (const auto Helper = x87HelperFor(E))
      X87Helpers.insert(*Helper);
    if (E.Kind == ExprKind::Call &&
        isAArch64AddressMemoryIntrinsic(E.IntrinsicId) &&
        aarch64AddressMemoryHighShapeIsValid(E) &&
        !imageReconstructedStackMemory(E)) {
      const auto Instruction = *aarch64AddressMemoryInstruction(
          E.Operands[kAddressMemoryWordOperand]->ConstVal);
      auto [It, Inserted] =
          AArch64MemoryHelpers.try_emplace(Instruction.scratchWord());
      if (Inserted)
        It->second = GlobalIdentifierAllocator.allocate(
            aarch64AddressMemoryCHelperName(Instruction), "nd_memory");
    }
    if (E.Kind == ExprKind::Call && isX86FPStateIntrinsic(E.IntrinsicId)) {
      const auto Shape = x86FPStateHighShape(E, Opts.TheArch);
      if (!x86FPStateShapeIsValid(E.IntrinsicId, Shape))
        llvm::report_fatal_error("invalid x86 FP state C contract");
      const unsigned Bytes = x86FPStateHelperLayout(E.IntrinsicId, Shape);
      auto [It, Inserted] =
          X86FPStateHelpers.try_emplace(std::pair{E.IntrinsicId, Bytes});
      if (Inserted)
        It->second = GlobalIdentifierAllocator.allocate(
            x86FPStateCHelper(E.IntrinsicId, Bytes), "nd_fp_state");
    }
    // Do not interpose another call between a Windows handler's frame
    // and the instruction which raises a native divide error.
    if (E.Kind == ExprKind::Call &&
        E.IntrinsicId == Intrinsic::X86RequireDivPrecondition &&
        !raisesX86DivideError(Opts.TheArch, Opts.Format)) {
      const auto Shape = x86DivisionCheckShape(Opts.TheArch, E);
      if (Shape.Kind == static_cast<uint64_t>(X86DivKind::Signed)) {
        auto [It, First] = X86SignedDivideChecks.try_emplace(Shape.DivisorSize);
        if (!First && It->second.empty())
          It->second = GlobalIdentifierAllocator.allocate(
              "neverd_check_idiv" + std::to_string(8 * Shape.DivisorSize),
              "nd_idiv");
      }
    }
    if (E.Kind == ExprKind::Call &&
        E.IntrinsicId == Intrinsic::X86RequireDivPrecondition &&
        raisesX86DivideError(Opts.TheArch, Opts.Format) &&
        X86DivideErrorHelper.empty())
      X86DivideErrorHelper = GlobalIdentifierAllocator.allocate(
          X86DivideErrorCHelper, "nd_divide_error");
    if (E.Kind == ExprKind::Call && gba::isDivision(E.IntrinsicId) &&
        GBADivisionHelper.empty())
      GBADivisionHelper = GlobalIdentifierAllocator.allocate(
          intrinsicName(Intrinsic::ArmGBADiv), "nd_gba_div");
    if (E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::ArmGBASqrt &&
        GBASqrtHelper.empty())
      GBASqrtHelper = GlobalIdentifierAllocator.allocate(
          intrinsicName(Intrinsic::ArmGBASqrt), "nd_gba_sqrt");
    if (E.Kind == ExprKind::UnaryOp && E.Op == NdOp::LZCOUNT &&
        !E.Operands.empty() && E.Operands[0]) {
      const unsigned Bits =
          countedBits(countedBytes(*E.Operands[0], Opts.TheArch));
      auto [It, Inserted] = LeadingZeroHelpers.try_emplace(Bits);
      if (Inserted && Bits)
        It->second = GlobalIdentifierAllocator.allocate(
            "neverd_clz" + std::to_string(Bits), "nd_clz");
    }
    if (E.Kind == ExprKind::Call && riscv::isMISAUpdate(E.IntrinsicId))
      WritesMISA = true;
    if (E.Kind == ExprKind::Call && isScalarLSEBuiltin(E.IntrinsicId))
      ScalarLSEBuiltins.insert(E.IntrinsicId);
    if (E.Kind == ExprKind::Call && mips::isScalarIntrinsic(E.IntrinsicId)) {
      if (!mipsScalarHighShapeIsValid(E, Opts.TheArch))
        throw std::runtime_error(mips::kMalformedScalar);
      const auto Key = mipsScalarHelperKey(E);
      auto [It, Inserted] = MIPSScalarHelpers.try_emplace(Key);
      if (Inserted) {
        std::string Name = intrinsicCName(E.IntrinsicId);
        if (mips::isMSAControl(E.IntrinsicId))
          Name += "_" + std::to_string(Key.second);
        It->second = GlobalIdentifierAllocator.allocate(Name, "nd_mips");
      }
    }
    if (const auto Bits = x86SaturatingLaneBits(E)) {
      auto [It, Inserted] =
          SaturatingLaneHelpers.try_emplace({E.IntrinsicId, *Bits});
      if (Inserted)
        It->second = GlobalIdentifierAllocator.allocate(
            x86SaturatingLaneHelperName(E.IntrinsicId, *Bits), "nd_saturate");
    }
    if (E.Kind == ExprKind::BinOp &&
        (E.Op == NdOp::FLOAT_MIN || E.Op == NdOp::FLOAT_MAX) && E.Type &&
        E.Type->Kind == NdTypeKind::Float) {
      const unsigned Bytes = E.Type->Size;
      if (Bytes == 2 || Bytes == 4 || Bytes == 8) {
        auto [It, Inserted] = FloatExtremaHelpers.try_emplace({E.Op, Bytes});
        if (Inserted) {
          const char *Base =
              E.Op == NdOp::FLOAT_MIN ? "neverd_minimum_f" : "neverd_maximum_f";
          It->second = GlobalIdentifierAllocator.allocate(
              Base + std::to_string(Bytes * 8), "nd_extremum");
        }
      }
    }
    // A float rounded to the nearest integral value, ties to even, which
    // x87's FRNDINT, rounding as its control word says, is not.
    if (E.Kind == ExprKind::UnaryOp && E.Op == NdOp::FLOAT_ROUNDEVEN &&
        E.Operands.size() == 1 && E.Operands[0] && E.Operands[0]->Type &&
        E.Operands[0]->Type->Kind == NdTypeKind::Float && !x87HelperFor(E) &&
        !isX87Value(*E.Operands[0])) {
      const unsigned Bits = E.Operands[0]->Type->Size * 8;
      if (Bits == 16 || Bits == 32 || Bits == 64) {
        auto [It, Inserted] = RoundEvenHelpers.try_emplace(Bits);
        if (Inserted)
          It->second = GlobalIdentifierAllocator.allocate(
              "neverd_roundeven_f" + std::to_string(Bits), "nd_roundeven");
      }
    }
    if (auto Shape = floatToIntegerConversion(E)) {
      auto [It, Inserted] = FloatToIntegerHelpers.try_emplace(Shape->key());
      if (Inserted) {
        const std::string Name = "neverd_fp_to_" +
                                 std::string(Shape->Signed ? "i" : "u") +
                                 std::to_string(Shape->Bits) + "_f" +
                                 std::to_string(Shape->FloatBits);
        It->second = GlobalIdentifierAllocator.allocate(Name, "nd_fp_convert");
      }
    }
    const bool MsvcSegmentedScalar =
        E.MemoryOrdering == NdMemoryOrdering::None &&
        E.MemoryAddressSpace != NdMemoryAddressSpace::Default &&
        (Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
        E.Kind == ExprKind::Load && useMsvcSegmentedRead(E.Type);
    if (E.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
      validateMemoryAddressSpaceForC(E.MemoryAddressSpace, Opts.TheArch);
      // These renderers pass raw offsets to native instructions. They do not
      // form C pointers in a target-specific segmented address space.
      const bool InstructionMemory =
          E.Kind == ExprKind::Call &&
          (x86VirtualizationContract(E.IntrinsicId).MemoryArgument >= 0 ||
           x86SystemStateContract(E.IntrinsicId).MemoryArgument >= 0 ||
           isX86DescriptorStateIntrinsic(E.IntrinsicId) ||
           isX86AtomicIntrinsic(E.IntrinsicId) ||
           isX86CompactMemory(E.IntrinsicId) ||
           E.IntrinsicId == Intrinsic::X86FourSourceMemory ||
           E.IntrinsicId == Intrinsic::X86AMXState);
      // A read MSVC's <intrin.h> spells for Windows, as __readgsqword.
      if (!MsvcSegmentedScalar && !InstructionMemory &&
          (E.MemoryOrdering != NdMemoryOrdering::None ||
           (E.Kind != ExprKind::Load && E.Kind != ExprKind::Store)))
        RequiresClangAddressSpaces = true;
      else if (MsvcSegmentedScalar && Opts.Format == BinaryFormat::COFF)
        NeedsMsvcIntrinsics = true;
      const bool IsMemoryExpr =
          E.Kind == ExprKind::Load || E.Kind == ExprKind::Store ||
          isAtomicReadModifyWrite(E) || E.Kind == ExprKind::Call;
      if (!IsMemoryExpr)
        llvm::report_fatal_error(
            "HighIR address space is attached to a non-memory expression");
    }
    if (E.Kind == ExprKind::Load) {
      std::string Type = memoryTypeName(E.Type);
      validateMemoryAddressSpaceForC(E.MemoryAddressSpace, Opts.TheArch);
      const bool OrdinaryMemory =
          E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          E.MemoryOrdering == NdMemoryOrdering::None;
      if (OrdinaryMemory)
        AccessedScalars.note(Type, Opts.ScalarPointers);
      const TypeRef AddressType =
          !E.Operands.empty() && E.Operands[0] ? E.Operands[0]->Type : nullptr;
      const bool DirectTypedLoad =
          OrdinaryMemory && partialIntegerBytes(E.Type) == 0 && AddressType &&
          AddressType->Kind == NdTypeKind::Ptr && AddressType->Pointee &&
          equalSourceTypes(AddressType->Pointee, E.Type);
      bool ExactImageBytes = false;
      if (E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          !E.Operands.empty() && E.Operands[0])
        if (auto VA = constAddress(*E.Operands[0]))
          ExactImageBytes = imageBackingAddress(*VA).has_value();
      // Raw machine addresses do not prove C alignment or effective type.
      // Image aliases also require byte-copy helpers to share exact storage.
      if ((!MsvcSegmentedScalar && !DirectTypedLoad) || ExactImageBytes)
        Names.insert(Type);
      if (E.MemoryAddressSpace != NdMemoryAddressSpace::Default &&
          !MsvcSegmentedScalar)
        SegmentedMemoryTypes.insert({Type, E.MemoryAddressSpace});
      if (E.MemoryOrdering != NdMemoryOrdering::None)
        AtomicLoadTypes.insert({Type, E.MemoryOrdering, E.MemoryAddressSpace});
    }
    if (E.Kind == ExprKind::Store && E.Operands.size() >= 2) {
      std::string Type = memoryTypeName(E.Operands[1]->Type);
      validateMemoryAddressSpaceForC(E.MemoryAddressSpace, Opts.TheArch);
      Names.insert(Type);
      if (E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          E.MemoryOrdering == NdMemoryOrdering::None)
        AccessedScalars.note(Type, Opts.ScalarPointers);
      if (E.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        SegmentedMemoryTypes.insert({Type, E.MemoryAddressSpace});
      if (E.MemoryOrdering != NdMemoryOrdering::None)
        AtomicStoreTypes.insert({Type, E.MemoryOrdering, E.MemoryAddressSpace});
    }
    // An indirect call prints its callee expression too.
    E.forEachChildExpr([&](const ExprPtr &Child) { Visit(*Child); });
  };

  auto Aliases = std::make_shared<
      std::unordered_map<const HighFunc *, std::map<std::string, int64_t>>>();
  for (const HighFunc &Func : Funcs) {
    CollectWideType(Func.ReturnType);
    for (const HighParam &Param : Func.Params)
      CollectWideType(Param.Type);
    if (Func.AArch64SVEContextRestore)
      continue;
    CurrentFunc = &Func;
    // Shared expressions can have different memory spellings in each body.
    Seen.clear();
    RegistrationStatements.clear();
    collectNamedFrameSlots(Func);
    collectRegistrationStatements(Func);
    // A debug pointer (e.g. a catch variable) can be recovered solely
    // from loads and stores. It need not have a HighLocal. Reuse the
    // slot's chosen type instead of guessing another debug coordinate.
    if (Opts.EmitIncludes)
      for (const auto &[Disp, Slot] : FrameSlots)
        if (Slot.Type && Slot.Type->Kind == NdTypeKind::Ptr)
          FramePointers.push_back(Slot.Type);
    // What this definition's analysis passes read before it collects its
    // slots again (writeFunctionProjection).
    if (!FrameAliases.empty())
      Aliases->emplace(&Func, FrameAliases);
    for (const HighLocal &Local : Func.Locals)
      CollectWideType(Local.Type);
    walkStmts(Func.Body, [&](const HighStmt &Stmt) {
      if (isRegistrationMaintenance(Stmt))
        return;
      if (Stmt.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
        validateMemoryAddressSpaceForC(Stmt.MemoryAddressSpace, Opts.TheArch);
        RequiresClangAddressSpaces |=
            Stmt.MemoryOrdering != NdMemoryOrdering::None;
        if (Stmt.Kind != StmtKind::Store)
          llvm::report_fatal_error(
              "HighIR address space is attached to a non-memory statement");
      }
      if (Stmt.Kind == StmtKind::Store && Stmt.StoreVal) {
        std::string Type = memoryTypeName(Stmt.StoreVal->Type);
        validateMemoryAddressSpaceForC(Stmt.MemoryAddressSpace, Opts.TheArch);
        Names.insert(Type);
        if (Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Stmt.MemoryOrdering == NdMemoryOrdering::None)
          AccessedScalars.note(Type, Opts.ScalarPointers);
        if (Stmt.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          SegmentedMemoryTypes.insert({Type, Stmt.MemoryAddressSpace});
        if (Stmt.MemoryOrdering != NdMemoryOrdering::None)
          AtomicStoreTypes.insert(
              {Type, Stmt.MemoryOrdering, Stmt.MemoryAddressSpace});
      }
      if (Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
          Stmt.Dst->Kind == ExprKind::Load) {
        const std::string Type = memoryTypeName(Stmt.Dst->Type);
        validateMemoryAddressSpaceForC(Stmt.Dst->MemoryAddressSpace,
                                       Opts.TheArch);
        Names.insert(Type);
        if (Stmt.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Stmt.Dst->MemoryOrdering == NdMemoryOrdering::None)
          AccessedScalars.note(Type, Opts.ScalarPointers);
        if (Stmt.Dst->MemoryAddressSpace != NdMemoryAddressSpace::Default) {
          RequiresClangAddressSpaces |=
              Stmt.Dst->MemoryOrdering != NdMemoryOrdering::None;
          SegmentedMemoryTypes.insert({Type, Stmt.Dst->MemoryAddressSpace});
        }
        if (Stmt.Dst->MemoryOrdering != NdMemoryOrdering::None)
          AtomicStoreTypes.insert(
              {Type, Stmt.Dst->MemoryOrdering, Stmt.Dst->MemoryAddressSpace});
        // The destination describes the store. Only its address is read.
        // A value use of the same node still needs its own load helper.
        CollectWideType(Stmt.Dst->Type);
        Stmt.Dst->forEachChildExpr(
            [&](const ExprPtr &Child) { Visit(*Child); });
      } else if (Stmt.Dst) {
        Visit(*Stmt.Dst);
      }
      forEachRhsExprAndFilter(Stmt, [&](const ExprPtr &E) {
        if (E)
          Visit(*E);
      });
    });
  }
  CurrentFunc = nullptr;
  FrameSlots.clear();
  FrameSlotOffsetsByName.emplace();
  DeclaredFrameAliases = std::move(Aliases);

  MemoryTypes = std::move(Names);
  return FramePointers;
}

bool HighCWriter::canInlineGuardWord() const {
  return !StackCheckHelper.empty() && Opts.TheArch == Arch::X64 &&
         Opts.Format == BinaryFormat::ELF && Opts.Image &&
         Opts.UseUnalignedPointers &&
         Opts.ScalarPointers ==
             CEmitterOptions::ScalarPointerSpelling::StandardTypes &&
         linuxLibC(*Opts.Image) == LinuxLibC::GNU &&
         elfInterpreterLibC(Opts.Image->ELFMetadata->Interpreter) ==
             LinuxLibC::GNU;
}

void HighCWriter::writeMemoryHelpers() {
  for (const auto &[Word, Name] : AArch64MemoryHelpers)
    writeAArch64AddressMemoryCHelper(OS, *aarch64AddressMemoryInstruction(Word),
                                     Name);
  if (!StackAllocationSizeHelper.empty()) {
    const uint64_t Area = dynamicStackCallArea(Opts.TheArch, Opts.Format);
    OS << "static inline uint64_t " << StackAllocationSizeHelper
       << "(uint64_t size) {\n"
       << "    if (size > UINT64_MAX - " << Area << ") __builtin_trap();\n"
       << "    return size + " << Area << ";\n}\n\n";
  }
  if (!X86DivideErrorHelper.empty())
    writeX86DivideErrorCHelper(OS, X86DivideErrorHelper, Opts.TheArch);
  if (!GBASqrtHelper.empty())
    OS << "static inline uint32_t " << GBASqrtHelper
       << "(uint32_t input) {\n"
          "    uint32_t root = 0;\n"
          "    for (uint32_t bit = "
       << gba::kFirstRootBit
       << "u; bit; bit >>= 1) {\n"
          "        uint32_t trial = root | bit;\n"
          "        if (trial * trial <= input)\n"
          "            root = trial;\n"
          "    }\n"
          "    return root;\n"
          "}\n\n";
  if (!GBADivisionHelper.empty()) {
    // A zero divisor has no specified returning BIOS result. Widen the
    // dividend before division to handle INT_MIN / -1 without C overflow.
    OS << "static inline uint32_t " << GBADivisionHelper
       << "(int32_t numerator, int32_t denominator) {\n"
          "    if (!denominator)\n"
          "        __builtin_trap();\n"
          "    return (uint32_t)((int64_t)numerator / denominator);\n"
          "}\n\n";
  }
  for (const auto &[Key, Name] : FloatToIntegerHelpers) {
    auto [Bits, FloatBits, Signed] = Key;
    c_float::writeConversion(
        OS, Name, {Bits, FloatBits, Signed, fpToIntegerPolicy(Opts.TheArch)});
  }
  for (const auto &[Bytes, Name] : X86SignedDivideChecks)
    if (!Name.empty())
      writeX86SignedDivideCheck(OS, Name, Bytes);
  for (const auto &[Bits, Name] : RoundEvenHelpers)
    c_float::writeRoundEven(OS, Name, Bits);
  // Older Clang lacks the IEEE builtins. C's fmin/fmax discard a single
  // NaN. Even a native minimum may return a signaling NaN unchanged, so
  // quiet it by addition before either path. Order -0 below +0 on a tie.
  for (const auto &[Key, Name] : FloatExtremaHelpers) {
    const auto [Op, Bytes] = Key;
    const bool Min = Op == NdOp::FLOAT_MIN;
    const std::string Type = typeToC(NdType::makeFloat(Bytes));
    const char *Builtin =
        Min ? "__builtin_elementwise_minimum" : "__builtin_elementwise_maximum";
    OS << "static inline " << Type << " " << Name << "(" << Type << " a, "
       << Type << " b) {\n"
       << "    if (__builtin_isunordered(a, b)) return a + b;\n"
       << "#if __has_builtin(" << Builtin << ")\n"
       << "    return " << Builtin << "(a, b);\n"
       << "#else\n"
       << "    if (a == b) return __builtin_signbit(a) ? "
       << (Min ? "a : b" : "b : a") << ";\n"
       << "    return a " << (Min ? "<" : ">") << " b ? a : b;\n"
       << "#endif\n}\n\n";
  }
  // The machine counts a zero's leading zeros as its width; C's builtins
  // leave that count undefined.
  for (const auto &[Bits, Name] : LeadingZeroHelpers) {
    if (Name.empty())
      continue;
    const std::string Type = "uint" + std::to_string(Bits) + "_t";
    OS << "static inline int " << Name << "(" << Type << " value) {\n"
       << "    return value ? "
       << (Bits == 32 ? "__builtin_clz" : "__builtin_clzll")
       << "(value) : " << Bits << ";\n}\n\n";
  }
  for (const auto &[Key, Name] : SaturatingLaneHelpers)
    writeX86SaturatingLaneHelper(OS, Name, Key.first, Key.second);
  writeScalarLSEFallbacks(OS, ScalarLSEBuiltins);
  writeMIPSScalarHelpers(OS, Opts.TheArch, MIPSScalarHelpers, Opts.Image);
  // The accesses' types or assumptions are written only when an access can
  // name a type; otherwise every access keeps its portable byte copy.
  UnalignedTypesWritten = Opts.UseUnalignedPointers && AccessedScalars.any();
  if (UnalignedTypesWritten)
    c_memory::writeTypes(OS, Opts.ScalarPointers, AccessedScalars);
  if (RequiresClangAddressSpaces)
    OS << "#if !defined(__clang__)\n"
          "#error \"segmented-memory output requires Clang target address "
          "spaces\"\n"
          "#endif\n\n";

  auto WriteHelpers = [&](const std::string &Type,
                          NdMemoryAddressSpace AddressSpace) {
    // Plain accesses of other types, and of a bit-precise integer a
    // little-endian target copies inline, need no helper.
    if (AddressSpace == NdMemoryAddressSpace::Default &&
        !accessesThroughHelpers(Type))
      return;
    const auto Partial = PartialIntegerBytes.find(Type);
    const bool ExactBytes = Partial != PartialIntegerBytes.end();
    // Even an increment and decrement with no net change are observable
    // per-CPU accesses. A volatile cell preserves both operations without
    // imposing alignment or aliasing requirements on the segment offset.
    const bool SegmentCell =
        AddressSpace != NdMemoryAddressSpace::Default && !ExactBytes;
    // Put the address-space qualifier on a typedef use. In a cast
    // through an anonymous record Clang can drop it from the field access.
    const llvm::StringRef Cell =
        SegmentCell ? "volatile neverd_segment_cell" : llvm::StringRef(Type);
    auto WriteCellType = [&] {
      OS << "    typedef " << Type
         << " neverd_segment_cell __attribute__((aligned(1), may_alias));\n";
    };
    const auto ReadPtr =
        AddressSpace == NdMemoryAddressSpace::Default
            ? "(const void *)address"
            : memoryPointerCast(Cell, "address", AddressSpace, true);
    const auto WritePtr =
        AddressSpace == NdMemoryAddressSpace::Default
            ? "(void *)address"
            : memoryPointerCast(Cell, "address", AddressSpace, false);
    const auto Copy = AddressSpace == NdMemoryAddressSpace::Default
                          ? "memcpy"
                          : "__builtin_memcpy";
    const auto LoadName =
        memoryHelperName("load", Type, NdMemoryOrdering::None, AddressSpace);
    const auto StoreName =
        memoryHelperName("store", Type, NdMemoryOrdering::None, AddressSpace);
    const bool Segmented = AddressSpace != NdMemoryAddressSpace::Default;
    if (Segmented)
      OS << "#if defined(__clang__)\n";
    // A bit-precise integer can have object padding. Assemble its numeric
    // value from exactly the IR bytes instead of copying sizeof(_BitInt(N)).
    // The generated C uses its target's native memory byte order, just as the
    // ordinary scalar helpers do, without depending on bit-integer layout.
    auto WriteByteIndex = [&](unsigned Bytes) {
      OS << "#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__\n"
         << "        unsigned shift = i * 8;\n"
         << "#elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__\n"
         << "        unsigned shift = (" << Bytes << " - 1 - i) * 8;\n"
         << "#else\n#error \"unsupported target byte order\"\n#endif\n";
    };
    OS << "static inline " << Type << " " << LoadName
       << "(uintptr_t address) {\n";
    if (ExactBytes) {
      const unsigned Bytes = Partial->second;
      const auto Unsigned = typeToC(NdType::makeInt(Bytes, false));
      OS << "    unsigned char bytes[" << Bytes << "];\n"
         << "    " << Copy << "(bytes, " << ReadPtr << ", " << Bytes << ");\n"
         << "    " << Unsigned << " bits = 0;\n"
         << "    for (unsigned i = 0; i < " << Bytes << "; ++i) {\n";
      WriteByteIndex(Bytes);
      OS << "        bits |= (" << Unsigned << ")bytes[i] << shift;\n"
         << "    }\n"
         << "    return __builtin_bit_cast(" << Type << ", bits);\n";
    } else if (SegmentCell) {
      WriteCellType();
      OS << "    return *(" << ReadPtr << ");\n";
    } else {
      OS << "    " << Type << " value;\n"
         << "    " << Copy << "(&value, " << ReadPtr << ", sizeof(value));\n"
         << "    return value;\n";
    }
    OS << "}\n\nstatic inline " << Type << " " << StoreName
       << "(uintptr_t address, " << Type << " value) {\n";
    if (ExactBytes) {
      const unsigned Bytes = Partial->second;
      const auto Unsigned = typeToC(NdType::makeInt(Bytes, false));
      OS << "    unsigned char bytes[" << Bytes << "];\n"
         << "    " << Unsigned << " bits = (" << Unsigned << ")value;\n"
         << "    for (unsigned i = 0; i < " << Bytes << "; ++i) {\n";
      WriteByteIndex(Bytes);
      OS << "        bytes[i] = (unsigned char)(bits >> shift);\n"
         << "    }\n"
         << "    " << Copy << "(" << WritePtr << ", bytes, " << Bytes << ");\n";
    } else if (SegmentCell) {
      WriteCellType();
      OS << "    *(" << WritePtr << ") = value;\n";
    } else {
      OS << "    " << Copy << "(" << WritePtr << ", &value, sizeof(value));\n";
    }
    OS << "    return value;\n}\n\n";
    if (!Segmented)
      return;
    // GCC cannot pass a named address-space pointer to generic memcpy.
    // Dereference a byte-aligned, aliasing member in that same segment.
    // Partial integers need an exact byte count, not a C object access.
    if (!c_memory::suffix(Type).empty()) {
      const bool FS = AddressSpace == NdMemoryAddressSpace::X86FS;
      const auto Access =
          c_memory::packedObject(Type, FS ? "__seg_fs" : "__seg_gs", "address");
      OS << "#elif defined(" << (FS ? "__SEG_FS" : "__SEG_GS")
         << ") && !defined(__cplusplus)\n"
         << "static inline " << Type << " " << LoadName
         << "(uintptr_t address) {\n    return " << Access << ";\n}\n\n"
         << "static inline " << Type << " " << StoreName
         << "(uintptr_t address, " << Type << " value) {\n    " << Access
         << " = value;\n    return value;\n}\n";
    }
    OS << "#else\n#error \"unsupported segmented memory access\"\n#endif\n\n";
  };
  for (const auto &Type : MemoryTypes)
    WriteHelpers(Type, NdMemoryAddressSpace::Default);
  for (const auto &[Type, AddressSpace] : SegmentedMemoryTypes) {
    validateMemoryAddressSpaceForC(AddressSpace, Opts.TheArch);
    WriteHelpers(Type, AddressSpace);
  }

  for (const auto &[Type, Ordering, AddressSpace] : AtomicLoadTypes) {
    if (PartialIntegerBytes.count(Type))
      llvm::report_fatal_error(
          "HighC atomic access requires a supported machine width");
    validateAtomicLoadOrdering(Ordering);
    validateMemoryAddressSpaceForC(AddressSpace, Opts.TheArch);
    OS << "static inline " << Type << " "
       << memoryHelperName("load", Type, Ordering, AddressSpace)
       << "(uintptr_t address) {\n"
       << "    return __atomic_load_n("
       << memoryPointerCast(Type, "address", AddressSpace, true) << ", "
       << atomicOrderingToken(Ordering) << ");\n"
       << "}\n\n";
  }

  for (const auto &[Type, Ordering, AddressSpace] : AtomicStoreTypes) {
    if (PartialIntegerBytes.count(Type))
      llvm::report_fatal_error(
          "HighC atomic access requires a supported machine width");
    validateAtomicStoreOrdering(Ordering);
    validateMemoryAddressSpaceForC(AddressSpace, Opts.TheArch);
    OS << "static inline " << Type << " "
       << memoryHelperName("store", Type, Ordering, AddressSpace)
       << "(uintptr_t address, " << Type << " value) {\n"
       << "    __atomic_store_n("
       << memoryPointerCast(Type, "address", AddressSpace, false) << ", value, "
       << atomicOrderingToken(Ordering) << ");\n"
       << "    return value;\n"
       << "}\n\n";
  }
}

std::string HighCWriter::memoryLoadExpr(
    const TypeRef &Ty, llvm::StringRef Addr, NdMemoryOrdering Ordering,
    NdMemoryAddressSpace AddressSpace, MemoryTarget Target,
    MemoryLoadDestination *Destination,
    std::optional<uint64_t> ConstantOffset) {
  validateMemoryAddressSpaceForC(AddressSpace, Opts.TheArch);
  // An image object's bytes are in this program's memory, which no segment
  // register reaches; an atomic access to them keeps the image's alignment
  // (collectImageObjects).
  if (Target == MemoryTarget::Image &&
      AddressSpace != NdMemoryAddressSpace::Default)
    throw std::invalid_argument("HighC cannot project a segmented image alias");
  std::string Type = memoryTypeName(Ty);
  // This word is naturally aligned in the GNU thread control block.
  // Both the entry read and the comparison must really reload it.
  if (InlineGuardWord && Ty && Ty->Kind == NdTypeKind::Int && !Ty->IsEnum &&
      AddressSpace == NdMemoryAddressSpace::X86FS &&
      Ordering == NdMemoryOrdering::None && ConstantOffset &&
      isThreadStackGuardWord(Opts.TheArch, AddressSpace, *ConstantOffset,
                             Ty->Size))
    return "(*(const volatile __seg_fs " + Type + " *)" + uintptrOf(Addr) + ")";
  // MSVC's FS/GS read intrinsics are a useful source-level spelling for
  // Windows targets. Other formats keep the target address-space-qualified
  // helper, so the segment remains explicit in the C memory type.
  if (useMsvcSegmentedRead(Ty) && Ordering == NdMemoryOrdering::None &&
      AddressSpace != NdMemoryAddressSpace::Default) {
    auto Read = renderX86SegmentedRead(
        Opts.TheArch, Ty->Size, Addr, AddressSpace, true, ConstantOffset,
        MemoryIdentifiers.allocate("segment_value"));
    if (Ty->Kind == NdTypeKind::Ptr)
      Read = "(" + typeToC(Ty) + ")(uintptr_t)(" + Read + ")";
    return Read;
  }
  if (UnalignedTypesWritten && Ordering == NdMemoryOrdering::None &&
      AddressSpace == NdMemoryAddressSpace::Default)
    if (auto Alias = c_memory::alias(Type, Opts.ScalarPointers); !Alias.empty())
      return "(" +
             c_memory::access(Alias, Addr,
                              Target == MemoryTarget::AbsoluteZero) +
             ")";
  // A bit-precise integer narrower than its storage (an x87 value's ten
  // bytes) fills the low bytes of a little-endian object, so a copy of its
  // bytes is its value; a big-endian target keeps the helper.
  const std::optional<unsigned> Bytes = inlineMemoryBytes(Type);
  if (Ordering == NdMemoryOrdering::None &&
      AddressSpace == NdMemoryAddressSpace::Default && Bytes) {
    const std::string Size = *Bytes ? std::to_string(*Bytes) : std::string();
    if (Destination && !Destination->Name.empty()) {
      Destination->Written = true;
      return c_memory::loadCopy(Destination->Name, Addr,
                                *Bytes ? Size
                                       : "sizeof(" + Destination->Name + ")");
    }
    const auto Value = memoryTemporary(Type, "memory_value");
    // Keep the copy at the expression's original evaluation point. Hoisting
    // it above a conditional or loop would execute guarded loads eagerly.
    return "(" +
           c_memory::loadCopy(Value, Addr,
                              *Bytes ? Size : "sizeof(" + Value + ")") +
           ", " + Value + ")";
  }
  auto It = MemoryTypes.find(Type);
  if (It == MemoryTypes.end())
    llvm::report_fatal_error("HighC memory load type was not collected");
  if (Ordering != NdMemoryOrdering::None)
    validateAtomicLoadOrdering(Ordering);
  return memoryHelperName("load", Type, Ordering, AddressSpace) + "(" +
         uintptrOf(Addr) + ")";
}

HighCWriter::MemoryTarget
HighCWriter::storeTarget(const HighExpr &Address,
                         NdMemoryAddressSpace Space) const {
  if (Space == NdMemoryAddressSpace::Default) {
    if (const auto VA = constAddress(Address)) {
      if (imageBackingAddress(*VA))
        return MemoryTarget::Image;
      if (*VA == 0)
        return MemoryTarget::AbsoluteZero;
    }
  }
  return MemoryTarget::Raw;
}

std::string HighCWriter::memoryStoreExpr(const TypeRef &Ty,
                                         llvm::StringRef Addr,
                                         llvm::StringRef Val,
                                         NdMemoryOrdering Ordering,
                                         NdMemoryAddressSpace AddressSpace,
                                         MemoryTarget Target) {
  validateMemoryAddressSpaceForC(AddressSpace, Opts.TheArch);
  // An image object's bytes are in this program's memory, which no segment
  // register reaches; an atomic access to them keeps the image's alignment
  // (collectImageObjects).
  if (Target == MemoryTarget::Image &&
      AddressSpace != NdMemoryAddressSpace::Default)
    throw std::invalid_argument("HighC cannot project a segmented image alias");
  std::string Type = memoryTypeName(Ty);
  const std::string Value = Ty && Ty->Kind == NdTypeKind::Ptr
                                ? "(" + Type + ")(uintptr_t)(" + Val.str() + ")"
                                : Val.str();
  // A machine address does not establish C alignment or effective type.
  if (UnalignedTypesWritten && Ordering == NdMemoryOrdering::None &&
      AddressSpace == NdMemoryAddressSpace::Default)
    if (auto Alias = c_memory::alias(Type, Opts.ScalarPointers); !Alias.empty())
      return "(" +
             c_memory::access(Alias, Addr,
                              Target == MemoryTarget::AbsoluteZero) +
             " = " + Value + ")";
  const std::optional<unsigned> Bytes = inlineMemoryBytes(Type);
  if (Ordering == NdMemoryOrdering::None &&
      AddressSpace == NdMemoryAddressSpace::Default && Bytes) {
    const auto Address = memoryTemporary("uintptr_t", "memory_address");
    const auto Stored = memoryTemporary(Type, "memory_value");
    return "(" + Address + " = " + uintptrOf(Addr) + ", " + Stored + " = " +
           Value + ", " +
           c_memory::storeCopy(Address, Stored,
                               *Bytes ? std::to_string(*Bytes)
                                      : "sizeof(" + Stored + ")") +
           ", " + Stored + ")";
  }
  auto It = MemoryTypes.find(Type);
  if (It == MemoryTypes.end())
    llvm::report_fatal_error("HighC memory store type was not collected");
  if (Ordering != NdMemoryOrdering::None)
    validateAtomicStoreOrdering(Ordering);
  return memoryHelperName("store", Type, Ordering, AddressSpace) + "(" +
         uintptrOf(Addr) + ", " + Value + ")";
}

std::optional<unsigned>
HighCWriter::inlineMemoryBytes(llvm::StringRef Type) const {
  const auto Partial = PartialIntegerBytes.find(Type.str());
  if (Partial == PartialIntegerBytes.end())
    return 0;
  // A little-endian target stores the value's bytes first in the object.
  if (archLittleEndian(Opts.TheArch))
    return Partial->second;
  return std::nullopt;
}

std::string HighCWriter::statementText(std::string Text) {
  // An assignment through an access needs no parentheses as a statement:
  // `*(_QWORD *)p = 0;`.
  return llvm::StringRef(Text).starts_with("(*(")
             ? c_memory::unparenthesized(Text)
             : Text;
}

std::string HighCWriter::memoryTemporary(llvm::StringRef Type,
                                         llvm::StringRef Base) {
  const auto Name = MemoryIdentifiers.allocate(Base);
  MemoryTemporaries.emplace(Name, Type.str());
  return Name;
}

void HighCWriter::writeMemoryStore(const TypeRef &Ty, llvm::StringRef Addr,
                                   llvm::StringRef Val,
                                   NdMemoryOrdering Ordering,
                                   NdMemoryAddressSpace AddressSpace,
                                   MemoryTarget Target, int Indent) {
  const std::string Type = memoryTypeName(Ty);
  if (Ordering != NdMemoryOrdering::None ||
      AddressSpace != NdMemoryAddressSpace::Default ||
      PartialIntegerBytes.count(Type) ||
      (UnalignedTypesWritten &&
       !c_memory::alias(Type, Opts.ScalarPointers).empty())) {
    emitIndent(Indent);
    OS << statementText(
              memoryStoreExpr(Ty, Addr, Val, Ordering, AddressSpace, Target))
       << ";\n";
    return;
  }
  // A fresh carrier cannot overlap the destination, even for a self-store
  // through an escaped source local. Its initialization also applies the
  // store's exact-width conversion before copying bytes.
  const auto Address = MemoryIdentifiers.allocate("memory_address");
  const auto Value = MemoryIdentifiers.allocate("memory_value");
  emitIndent(Indent);
  OS << "{\n";
  emitIndent(Indent + 1);
  OS << "uintptr_t " << Address << " = " << uintptrOf(Addr) << ";\n";
  emitIndent(Indent + 1);
  OS << Type << " " << Value << " = ";
  if (Ty && Ty->Kind == NdTypeKind::Ptr)
    OS << "(" << Type << ")(uintptr_t)(" << Val << ")";
  else
    OS << Val;
  OS << ";\n";
  emitIndent(Indent + 1);
  OS << c_memory::storeCopy(Address, Value, "sizeof(" + Value + ")") << ";\n";
  emitIndent(Indent);
  OS << "}\n";
}

std::string
HighCWriter::atomicExchangeExpr(const TypeRef &Ty, llvm::StringRef Addr,
                                llvm::StringRef Val, NdMemoryOrdering Ordering,
                                NdMemoryAddressSpace AddressSpace) const {
  if (Ordering == NdMemoryOrdering::None)
    llvm::report_fatal_error("atomic exchange requires memory ordering");
  validateAtomicIntegerWidth(Ty);
  validateMemoryAddressSpaceForC(AddressSpace, Opts.TheArch);
  if (const auto Plan = x86AtomicRmwPlan(Opts.TheArch, NdOp::ATOMIC_XCHG,
                                         Ty->Size, AddressSpace))
    return renderX86AtomicRmw(*Plan, Addr.str(), Val.str());
  std::string Type = memoryTypeName(Ty);
  return "__atomic_exchange_n(" +
         memoryPointerCast(Type, Addr, AddressSpace, false) + ", " +
         atomicValueCast(Type, Val) + ", " + atomicOrderingToken(Ordering) +
         ")";
}

std::string
HighCWriter::atomicFetchAddExpr(const TypeRef &Ty, llvm::StringRef Addr,
                                llvm::StringRef Val, NdMemoryOrdering Ordering,
                                NdMemoryAddressSpace AddressSpace) const {
  if (Ordering == NdMemoryOrdering::None)
    llvm::report_fatal_error("atomic fetch-add requires memory ordering");
  validateAtomicIntegerWidth(Ty);
  validateMemoryAddressSpaceForC(AddressSpace, Opts.TheArch);
  if (const auto Plan = x86AtomicRmwPlan(Opts.TheArch, NdOp::ATOMIC_ADD,
                                         Ty->Size, AddressSpace))
    return renderX86AtomicRmw(*Plan, Addr.str(), Val.str());
  std::string Type = memoryTypeName(Ty);
  return "__atomic_fetch_add(" +
         memoryPointerCast(Type, Addr, AddressSpace, false) + ", " +
         atomicValueCast(Type, Val) + ", " + atomicOrderingToken(Ordering) +
         ")";
}

std::string HighCWriter::atomicCompareExchangeExpr(
    const TypeRef &Ty, llvm::StringRef Addr, llvm::StringRef Expected,
    llvm::StringRef Desired, NdMemoryOrdering Ordering,
    NdMemoryAddressSpace AddressSpace, bool SuccessOnly) const {
  if (Ordering == NdMemoryOrdering::None)
    llvm::report_fatal_error(
        "atomic compare-exchange requires memory ordering");
  validateAtomicIntegerWidth(Ty);
  validateMemoryAddressSpaceForC(AddressSpace, Opts.TheArch);
  const std::string Type = memoryTypeName(Ty);
  // Both views use the same strong operation and the same failure order.
  // For a success test, the builtin can overwrite its private copy of the
  // expected word; the following code still sees the original register.
  const std::string Slot = SuccessOnly
                               ? "&(" + Type + "){" + Expected.str() + "}"
                               : "&neverd_expected";
  const std::string Pointer =
      Ty && c_memory::byteAlignedCompareExchange(Opts.TheArch, Ty->Size)
          ? c_memory::byteAlignedAtomicPointer(Type, Addr)
          : memoryPointerCast(Type, Addr, AddressSpace, false);
  std::string Call = "__atomic_compare_exchange_n(" + Pointer + ", " + Slot +
                     ", " + atomicValueCast(Type, Desired) + ", 0, " +
                     atomicOrderingToken(Ordering) + ", " +
                     atomicCmpXchgFailureOrderingToken(Ordering) + ")";
  if (SuccessOnly)
    return Call;
  return "({ " + Type +
         " neverd_expected = " + atomicValueCast(Type, Expected) + "; (void)" +
         Call + "; neverd_expected; })";
}

void HighCWriter::collectCallTargetsExpr(const HighExpr &Expr,
                                         std::set<std::string> &Targets) {
  HighExprSet Seen;
  llvm::SmallVector<const HighExpr *, 16> Work;
  const auto Schedule = [&](const HighExpr *E) {
    if (E && (E->Kind == ExprKind::Call || !E->Operands.empty() ||
              E->IndirectTarget))
      Work.push_back(E);
  };
  Schedule(&Expr);
  while (!Work.empty()) {
    const HighExpr &Ex = *Work.pop_back_val();
    if (!Seen.insert(&Ex).second)
      continue;
    // Preserve the first use of a name. Visit the operands left to right,
    // then the indirect target, including calls with source type hints.
    Schedule(Ex.IndirectTarget.get());
    for (const auto &Operand : llvm::reverse(Ex.Operands))
      Schedule(Operand.get());
    if (Ex.Kind == ExprKind::Call) {
      if (Ex.SourceCallHint) {
        const auto &Hint = *Ex.SourceCallHint;
        const bool DeclaredC =
            (Hint.CallKind == SourceCallTypeHint::Kind::DarwinRuntimeCall ||
             Hint.CallKind ==
                 SourceCallTypeHint::Kind::RuntimeCFunctionAddress) &&
            (Hint.Signature.Origin ==
                 SourceFunctionTypeHint::OriginKind::DarwinSDK ||
             (Hint.Signature.Origin ==
                  SourceFunctionTypeHint::OriginKind::DarwinRuntime &&
              Hint.TargetName == "__isPlatformVersionAtLeast"));
        const bool ClassReferenceAddress =
            Hint.CallKind ==
                SourceCallTypeHint::Kind::RuntimeClassReferenceAddress ||
            Hint.CallKind ==
                SourceCallTypeHint::Kind::RuntimeMetaclassReferenceAddress;
        if (DeclaredC && (Hint.ByteCount == 48 || Hint.ByteCount == 128) &&
            darwinIndirectAffineTransformSignature(Opts.TheArch,
                                                   Hint.TargetName))
          NeedsDarwinAffineTransformBridge = true;
        if (Hint.CallKind == SourceCallTypeHint::Kind::DarwinRuntimeCall &&
            !DeclaredC) {
          if (Hint.TargetName == "__stack_chk_fail")
            NeedsDarwinStackFailure = true;
          else if (llvm::StringRef(Hint.TargetName).starts_with("_Block_"))
            NeedsDarwinBlocks = true;
          else
            NeedsDarwinLocks = true;
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::DarwinRuntimeGlobalAddress) {
          if (Hint.Signature.Origin ==
                  SourceFunctionTypeHint::OriginKind::DarwinSDK ||
              Hint.Signature.Origin ==
                  SourceFunctionTypeHint::OriginKind::SwiftRuntime) {
            if (!SourceRuntimeDataIdentifiers.count(Hint.TargetName))
              SourceRuntimeDataIdentifiers.emplace(
                  Hint.TargetName,
                  GlobalIdentifierAllocator.allocate(
                      "neverd_darwin_data_" + Hint.TargetName, "nd_data"));
            const auto [Weak, Added] = SourceRuntimeDataWeakImports.emplace(
                Hint.TargetName, Hint.WeakImport);
            if (!Added && Weak->second != Hint.WeakImport)
              ConflictingSourceRuntimeDataIdentities.insert(Hint.TargetName);
          } else
            NeedsDarwinStackGuard |= Hint.TargetName == "__stack_chk_guard";
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::SwiftStringBridge) {
          NeedsSwiftStringBridge = true;
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::SwiftBooleanProjection) {
          if (isSwiftBooleanSourceBinding(Hint))
            SwiftBooleanProjectionImports.insert(Hint.TargetName);
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::SwiftStringFromNSString) {
          NeedsSwiftStringFromNSString = true;
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::SwiftValueWitness) {
          // The expression reloads the required witness from its runtime
          // metadata argument and therefore needs no linked declaration.
        } else if (Hint.CallKind == SourceCallTypeHint::Kind::SwiftVirtual) {
          // The proven target is a local value loaded before the call.
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::CFunctionParameterCall) {
          // This invokes the original C function-pointer parameter. It has
          // neither an external symbol nor Objective-C dispatch machinery.
        } else if (isAnonymousNativeCall(Ex, Hint)) {
          // The prototype belongs to the local function-pointer cast.
        } else if (Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeCFunctionAddress ||
                   Hint.CallKind == SourceCallTypeHint::Kind::Native ||
                   Hint.CallKind == SourceCallTypeHint::Kind::ObjCRuntimeCall ||
                   Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeObjCSuperGetter ||
                   Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeObjCMergedSetter ||
                   Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeObjCMetadataFactory ||
                   Hint.CallKind == SourceCallTypeHint::Kind::
                                        RuntimeObjCForwardedInitializer ||
                   Hint.CallKind ==
                       SourceCallTypeHint::Kind::SwiftRuntimeCall ||
                   DeclaredC) {
          const bool Runtime =
              Hint.CallKind ==
                  SourceCallTypeHint::Kind::RuntimeCFunctionAddress ||
              Hint.CallKind == SourceCallTypeHint::Kind::ObjCRuntimeCall ||
              Hint.CallKind == SourceCallTypeHint::Kind::SwiftRuntimeCall ||
              Hint.CallKind ==
                  SourceCallTypeHint::Kind::RuntimeObjCSuperGetter ||
              Hint.CallKind ==
                  SourceCallTypeHint::Kind::RuntimeObjCMergedSetter ||
              Hint.CallKind ==
                  SourceCallTypeHint::Kind::RuntimeObjCMetadataFactory ||
              Hint.CallKind ==
                  SourceCallTypeHint::Kind::RuntimeObjCForwardedInitializer ||
              DeclaredC;
          // Scalar ABI declarations use private C identifiers and exact linker
          // names, avoiding conflicting SDK typedefs or libc header prototypes.
          const std::string DeclaredName =
              DeclaredC ? "neverd_darwin_" + Hint.TargetName : "";
          std::string ResolvedName =
              Runtime ? Hint.TargetName : sourceCallName(Ex, Hint);
          if (DeclaredC)
            ResolvedName = DeclaredName;
          if (isSwiftWillThrowSourceCall(Hint, Opts.TheArch))
            ResolvedName = SwiftWillThrowValueSourceName;
          bool IsDefinedIdentifier = false;
          if (!Runtime)
            if (const auto *Definition =
                    sourceCallDefinition(Hint, ResolvedName)) {
              ResolvedName = functionIdentifier(*Definition);
              IsDefinedIdentifier = true;
            }
          llvm::StringRef Name(ResolvedName);
          if (!IsDefinedIdentifier)
            Name = cNameOfSymbol(Name, Opts.Format, Opts.TheArch);
          if (!Runtime && !IsDefinedIdentifier && !Ex.IsIndirectCall &&
              ImageHeaderSymbols.contains(Name))
            if (const auto It = ExternalSourceIdentifiers.find(ResolvedName);
                It != ExternalSourceIdentifiers.end())
              Name = It->second;
          if (!Name.empty()) {
            if (Runtime) {
              // A Darwin SDK alias need not spell the symbol seen by
              // the statement writer. Carry its direct-call proof just
              // like an ordinary import, without changing the ABI hints
              // checked here or treating an address as a call.
              if (Hint.CallKind ==
                      SourceCallTypeHint::Kind::DarwinRuntimeCall &&
                  !Ex.IsIndirectCall && isNoreturnCallExpr(Ex))
                NoReturnCallTargets.insert(Name.str());
              const auto [Effect, Fresh] =
                  SourceCallTermination.emplace(Name.str(), Hint.DoesNotReturn);
              if (!Fresh && Effect->second != Hint.DoesNotReturn)
                ConflictingSourceNativeSignatures.insert(Name.str());
              auto [Link, Added] =
                  SourceRuntimeLinkNames.emplace(Name.str(), Hint.TargetName);
              if (!Added && Link->second != Hint.TargetName)
                ConflictingSourceNativeSignatures.insert(Name.str());
            } else if (!IsDefinedIdentifier && !Ex.IsIndirectCall) {
              ExternalCallSources[Name.str()].insert(ResolvedName);
              // Another unit's routine is declared not to return only when
              // every binding of its calls says it does not.
              const auto [Effect, Fresh] =
                  SourceCallTermination.emplace(Name.str(), Hint.DoesNotReturn);
              if (!Fresh)
                Effect->second = Effect->second && Hint.DoesNotReturn;
            }
            Targets.insert(Name.str());
            const SourceNativeDeclaration Declaration{
                Hint.CallKind ==
                            SourceCallTypeHint::Kind::RuntimeCFunctionAddress &&
                        Hint.AddressedFunctionABI
                    ? &*Hint.AddressedFunctionABI
                    : &Hint.Signature,
                Hint.Format ? std::optional(Hint.Format->FixedCount)
                            : std::nullopt,
                Hint.WeakImport};
            auto [It, Added] =
                SourceNativeSignatures.emplace(Name.str(), Declaration);
            auto TypeSpelling = [](const SourceNativeDeclaration &D) {
              const auto &Signature = *D.Signature;
              std::string Result =
                  sourceConventionAttribute(Signature.Convention).str() +
                  typeToC(Signature.ReturnType) + "(";
              if (D.WeakImport)
                Result += "weak_import,";
              const auto Count =
                  D.VariadicFixedCount.value_or(Signature.Parameters.size());
              if (Count > Signature.Parameters.size())
                return std::string{};
              for (size_t I = 0; I < Count; ++I)
                Result += sourceParameterType(Signature.Parameters[I], {},
                                              /*DeclarationOnly=*/true) +
                          ",";
              if (D.VariadicFixedCount)
                Result += "...";
              return Result + ")";
            };
            if (!Added && TypeSpelling(It->second) != TypeSpelling(Declaration))
              ConflictingSourceNativeSignatures.insert(Name.str());
          }
        } else if (Hint.CallKind == SourceCallTypeHint::Kind::NativeAddress) {
          if (Hint.TargetAddress)
            if (const auto *Definition = sourceCallDefinition(Hint, {}))
              SourceAddressDefinitions.insert(Definition);
        } else if (Hint.CallKind == SourceCallTypeHint::Kind::RuntimeBlockIsa) {
          llvm::StringRef Name(Hint.TargetName);
          if (Name.starts_with("__"))
            Name = Name.drop_front();
          if (Name == "_NSConcreteStackBlock" ||
              Name == "_NSConcreteGlobalBlock")
            SourceBlockIsaNames.insert(Name.str());
        } else if (Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeBorrowedBytes ||
                   Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeReadOnlyBytes ||
                   Hint.CallKind == SourceCallTypeHint::Kind::
                                        RuntimeSwiftScalarStorageAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_borrowed_bytes_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_" +
                std::to_string(Hint.ByteCount) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeCStringStorage) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                std::string(Hint.ImmutablePointerSlot
                                ? "neverd_cstring_pointer_"
                                : "neverd_cstring_storage_") +
                llvm::utohexstr(Hint.ImmutablePointerSlot
                                    ? Hint.ImmutablePointerSlot
                                    : Hint.TargetAddress,
                                true) +
                "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeConstantObjectTable) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_objc_constant_object_table_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeConstantString ||
                   Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeConstantObject) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                std::string(
                    Hint.CallKind ==
                            SourceCallTypeHint::Kind::RuntimeConstantString
                        ? "neverd_objc_constant_string_"
                        : "neverd_objc_constant_object_") +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeProfileCounterStorage) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_profile_counters_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeAssociationKey) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_objc_association_key_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeKVOContext) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_objc_kvo_context_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeStaticIdentity) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_static_identity_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (ClassReferenceAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_objc_class_reference_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeSelectorReferenceAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_objc_selector_reference_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeLocalStorageAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_local_storage_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeSwiftSmallStringAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_small_string_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeSwiftTypeMetadataAddress) {
          if (Hint.SwiftTypeMetadata) {
            const auto &Pair = *Hint.SwiftTypeMetadata;
            const std::string Stem =
                "neverd_swift_type_metadata_" +
                llvm::utohexstr(Pair.CacheAddress, true) + "_" +
                llvm::utohexstr(Pair.ReferenceAddress, true);
            SourceObjectAddressHelpers.insert(Stem + "_cache_address");
            SourceObjectAddressHelpers.insert(Stem + "_reference_address");
          }
        } else if (Hint.CallKind == SourceCallTypeHint::Kind::
                                        RuntimeSwiftNominalDescriptorAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_nominal_descriptor_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::
                       RuntimeSwiftConformanceDescriptorAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_conformance_descriptor_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind == SourceCallTypeHint::Kind::
                                        RuntimeSwiftNominalMetadataAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_nominal_metadata_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::
                       RuntimeSwiftPrivateNominalMetadataAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_private_nominal_metadata_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeSwiftWitnessTableAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_witness_table_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeSwiftWitnessCacheAddress) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_witness_cache_" +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeSwiftWitnessAccessor) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_witness_accessor_" +
                llvm::utohexstr(Hint.TargetAddress, true));
        } else if (Hint.CallKind ==
                   SourceCallTypeHint::Kind::RuntimeSwiftOnceAccessor) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_swift_once_accessor_" +
                llvm::utohexstr(Hint.TargetAddress, true));
        } else if (Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeBlockDescriptor ||
                   Hint.CallKind ==
                       SourceCallTypeHint::Kind::RuntimeBlockLiteral) {
          if (Hint.TargetAddress)
            SourceObjectAddressHelpers.insert(
                "neverd_block_" +
                std::string(
                    Hint.CallKind ==
                            SourceCallTypeHint::Kind::RuntimeBlockDescriptor
                        ? "descriptor_"
                        : "literal_") +
                llvm::utohexstr(Hint.TargetAddress, true) + "_address");
        } else if (Hint.CallKind == SourceCallTypeHint::Kind::Analyst) {
          if (!Ex.IsIndirectCall)
            Targets.insert(Ex.CallTarget.empty() ? Hint.TargetName
                                                 : Ex.CallTarget);
        } else if (Hint.CallKind != SourceCallTypeHint::Kind::BlockInvoke) {
          NeedsObjCRuntime = true;
          NeedsObjCSuper2 |=
              Hint.CallKind == SourceCallTypeHint::Kind::ObjCSuper2;
        }
        continue;
      }
      if (Ex.IntrinsicId == Intrinsic::A64_Frinti)
        NeedsFEnvAccess = true;
      const bool IsX87Helper = x87HelperFor(Ex).has_value();
      if (Ex.IntrinsicId == Intrinsic::X64Syscall)
        NeedsX64SyscallHelper = true;
      else if (Ex.IntrinsicId == Intrinsic::X64WindowsSyscall)
        NeedsX64WindowsSyscallHelper = true;
      else if (Ex.IntrinsicId == Intrinsic::DarwinThreadLocalAddress)
        NeedsDarwinThreadLocalHelper = true;
      else if (modeledSyscallConvention(Ex.IntrinsicId))
        LinuxSyscallHelpers.insert(Ex.IntrinsicId);
      else if (isX86SystemStateIntrinsic(Ex.IntrinsicId))
        HasCIntrinsics |=
            x86SystemStateUsesCHeader(Ex.IntrinsicId, Ex.MemoryAddressSpace,
                                      Opts.Format == BinaryFormat::COFF);
      // The x87 helpers, collected with the unit's types, need no header.
      // The portable carrier emits its own scalar atomic fallbacks. The
      // target's vector headers need not exist on the host compiling the C.
      else if (Ex.IntrinsicId != Intrinsic::None && !IsX87Helper &&
               !(Opts.PortableCarrier && isScalarLSEBuiltin(Ex.IntrinsicId)) &&
               (intrinsicCNameNeedsHeader(Ex.IntrinsicId) ||
                x86MemoryIntrinsicUsesCHeader(Ex.IntrinsicId) ||
                armIntrinsicUsesCHeader(Ex.IntrinsicId)))
        HasCIntrinsics = true;
      if (Opts.Format == BinaryFormat::COFF &&
          (Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
          x86UsesMsvcIntrinsicHeader(Ex.IntrinsicId))
        NeedsMsvcIntrinsics = true;
      if ((Opts.TheArch == Arch::X64 || Opts.Format == BinaryFormat::COFF) &&
          x86SystemRegisterName(Ex.IntrinsicId, 0))
        NeedsX86SystemRegisterDispatch = true;
      if ((Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::X86) &&
          (Ex.IntrinsicId == Intrinsic::ReadSegment ||
           Ex.IntrinsicId == Intrinsic::WriteSegment))
        NeedsX86SegmentMoveDispatch = true;
      if (Opts.TheArch == Arch::X64 &&
          isX86DescriptorStateIntrinsic(Ex.IntrinsicId))
        NeedsX86DescriptorStateDispatch = true;
      if (Ex.IntrinsicId == Intrinsic::Bound) {
        (void)x86BoundHighPlan(Opts.TheArch, Ex);
        NeedsX86BoundDispatch = true;
      }
      if ((Ex.IntrinsicId == Intrinsic::Pushf && Ex.Type &&
           Ex.Type->Size == 2) ||
          (Ex.IntrinsicId == Intrinsic::Popf && Ex.Operands.size() == 1 &&
           Ex.Operands[0] && Ex.Operands[0]->Type &&
           Ex.Operands[0]->Type->Size == 2))
        NeedsX86Flags16Dispatch = true;
      if ((Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::X86) &&
          x86VirtualizationContract(Ex.IntrinsicId).Mnemonic)
        NeedsX86VirtualizationDispatch = true;
      if (Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::X86)
        for (const auto Id : X86SystemStateNativeInventory)
          NeedsX86SystemStateDispatch |= Id == Ex.IntrinsicId;
      if (Opts.Format != BinaryFormat::COFF &&
          (Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
          x86UsesGnuIntrinsicHeader(Ex.IntrinsicId))
        NeedsGnuX86Intrinsics = true;
      if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
          Ex.IntrinsicId == Intrinsic::Cpuid)
        NeedsCpuid = true;
      if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
          Opts.Format == BinaryFormat::COFF && Ex.IntrinsicId == Intrinsic::Ud2)
        NeedsUd2 = true;
      const std::string SourceName = resolvedCallTarget(Ex);
      std::string Name = SourceName;
      if (!Name.empty()) {
        if (Ex.IntrinsicId != Intrinsic::None) {
          CIntrinsicNames.insert(Name);
        }
        if (Ex.IntrinsicId == Intrinsic::None)
          Name = callIdentifier(Ex);
        if (((!isMsvcCxxThrowCallName(Name) &&
              !isMsvcCxxThrowCallName(Ex.CallTarget)) ||
             cxxThrowUsesRuntimeCall(Ex)) &&
            !HiddenCxxCtorIdentifiers.count(Name)) {
          const bool UnresolvedIndirect =
              Ex.IsIndirectCall || Name == "indirect";
          if (!UnresolvedIndirect) {
            ExternalCallSources[Name].insert(SourceName);
            // Termination can depend on the arguments. Only the first
            // observation can introduce a unit-wide promise; any ordinary
            // call that may return revokes it, in either encounter order.
            const bool First = Targets.insert(Name).second;
            if (!isNoreturnCallExpr(Ex))
              NoReturnCallTargets.erase(Name);
            else if (First)
              NoReturnCallTargets.insert(Name);
            // Only a callee named like a different definition calls through
            // its slot (callIdentifier).
            if (Name != functionIdentifier(SourceName) &&
                Name == importSlotIdentifier(Ex))
              ImportSlotIdentifiers.insert(Name);
            if (auto FS = debugCallee(Ex)) {
              noteDebugExtern(Name, *FS, Ex);
              noteDebugExternCallSret(Name, *FS, Ex);
            }
          }
        }
      }
    }
  }
}

void HighCWriter::collectCallTargets(const std::vector<HighStmt> &Stmts,
                                     std::set<std::string> &Targets) {
  for (auto &S : Stmts) {
    if (Analysis.DeadStmts.count(&S) || CxxThrowPrints.count(&S)) {
      collectCallTargets(S.Body, Targets);
      collectCallTargets(S.ElseBody, Targets);
      for (auto &C : S.Cases)
        collectCallTargets(C.Body, Targets);
      collectCallTargets(S.DefaultBody, Targets);
      for (auto &ClauseBody : S.EHClauseBodies)
        collectCallTargets(ClauseBody, Targets);
      continue;
    }
    // A filter folded into its `__except` expression calls what it called.
    forEachExprAndFilter(S, [&](const ExprPtr &Ex) {
      if (Ex)
        collectCallTargetsExpr(*Ex, Targets);
    });
    if (S.Kind == StmtKind::SEHTry && S.EHIsReducible &&
        S.EHClauses.size() == 1 && S.EHClauseBodies.size() == 1)
      if (const std::string Filter = sehFilterName(S.EHClauses.front());
          !Filter.empty())
        Targets.insert(Filter);
    collectCallTargets(S.Body, Targets);
    collectCallTargets(S.ElseBody, Targets);
    for (auto &C : S.Cases)
      collectCallTargets(C.Body, Targets);
    collectCallTargets(S.DefaultBody, Targets);
    for (auto &ClauseBody : S.EHClauseBodies)
      collectCallTargets(ClauseBody, Targets);
  }
}

// Without imports or a linker underscore, every name in the defined
// function index is also its exact C link identifier. On large images
// such as a kernel, keep one set of views into the symbol table.
static bool sameFunctionLinkNames(const BinaryImage &Image, BinaryFormat Format,
                                  Arch Target) {
  return Image.Imports.empty() && !hasABIUnderscore(Format, Target);
}

static std::unordered_set<std::string_view>
collectImageFunctionNameViews(const BinaryImage &Image) {
  std::unordered_set<std::string_view> Names;
  Names.reserve(Image.Symbols.size());
  for (const Symbol &Sym : Image.Symbols)
    if (Sym.IsFunc && !Sym.Name.empty() &&
        (Image.Imports.empty() || !Image.findImportAt(Sym.Addr)))
      Names.insert(Sym.Name);
  return Names;
}

bool HighCWriter::isOwnFunctionName(llvm::StringRef Name,
                                    const std::vector<HighFunc> &Funcs) {
  llvm::StringRef Clean = Name;
  Clean.consume_front("_");
  for (const HighFunc &F : Funcs) {
    llvm::StringRef Own = F.Name;
    if (Own == Name || Own == Clean || (Own.consume_front("_") && Own == Clean))
      return true;
  }
  if (!Opts.Image)
    return false;
  const auto *Names = SharedImageFunctionNames;
  if (!Names) {
    if (!ImageFunctionNames)
      ImageFunctionNames.emplace(collectImageFunctionNameViews(*Opts.Image));
    Names = &*ImageFunctionNames;
  }
  return Names->count({Name.data(), Name.size()}) ||
         Names->count({Clean.data(), Clean.size()}) ||
         Names->count(("_" + Clean).str());
}

std::set<std::string>
HighCWriter::writeIncludes(const std::vector<HighFunc> &Funcs,
                           llvm::ArrayRef<TypeRef> FramePointers) {
  // Block copy/dispose helpers can carry the runtime's opaque
  // _Block_object pointer in debug types. Block.h does not declare this
  // private type, so provide only the incomplete name needed for pointer
  // declarations and casts in a standalone translation unit.
  bool NeedsBlockObject = false;
  const bool HasMicroModes = isMIPS(Opts.TheArch) && Opts.Image &&
                             hasCompressedMIPSCode(Opts.Image->Mode);
  bool NeedsMicroMode = false;
  bool NeedsMicroModeReference = false;
  bool NeedsMIPS16Mode = false;
  bool NeedsBool = false;
  bool HasFloatingArithmetic = false;
  unsigned PossibleRotateWidths = 0;
  bool NeedsAArch64RawCall = false;
  bool NeedsSMEHeader = false;
  bool NeedsWindowsLseProbe = false;
  std::set<Intrinsic> SPUEffects;
  bool NeedsAArch64ResultStorageCall = false;
  // Executable C states AArch64 result storage in X8 as native code passes
  // it (AArch64ResultStorageC.h): a call that hands it over, or a function
  // that takes it as its last parameter.
  const uint64_t ResultStorage =
      Opts.TheArch == Arch::AArch64 && !Opts.StructuredExceptionSyntax
          ? getTargetRegInfo(Opts.TheArch).indirectResultReg()
          : 0;
  bool NeedsAArch64ResultStorage = false;
  const auto CheckType = [&](const TypeRef &Type) {
    const auto *Current = Type.get();
    while (Current && Current->Kind == NdTypeKind::Ptr)
      Current = Current->Pointee.get();
    NeedsBool |= Current && Current->SourceName == "bool";
    NeedsBlockObject |=
        Current && Current->Kind == NdTypeKind::Struct && !Current->IsEnum &&
        cNamedTypeSpelling(Current->SourceName) == "_Block_object";
  };
  for (const auto &[Addr, Obj] : ImageObjects)
    if (Obj.Declared) {
      TypeRef Element = Obj.Type;
      while (Element && Element->Kind == NdTypeKind::Array)
        Element = Element->ElemType;
      CheckType(Element);
    }
  c_detail::CallWrappers<HighFunc> Wrappers;
  const auto CheckExpr = [&](const HighExpr *Expr) {
    if (Opts.Format == BinaryFormat::COFF && isPlatformRegisterEntry(*Expr))
      NeedsMsvcIntrinsics = true;
    CheckType(Expr->Type);
    CheckType(Expr->CastTo);
    HasFloatingArithmetic |=
        Expr->Op == NdOp::FLOAT_ADD || Expr->Op == NdOp::FLOAT_SUB ||
        Expr->Op == NdOp::FLOAT_MULT || Expr->Op == NdOp::FLOAT_DIV;
    // renderBinOp may spell an integer shift/OR as a rotate builtin. Header
    // collection need not repeat that expression-equivalence proof: a guarded
    // unused macro has no runtime effect.
    if (Expr->Kind == ExprKind::BinOp && Expr->Op == NdOp::INT_OR &&
        Expr->Type && Expr->Type->Kind == NdTypeKind::Int &&
        Expr->Type->Size <= sizeof(uint64_t))
      PossibleRotateWidths |= 1u << Expr->Type->Size;
    if (Expr->Kind == ExprKind::Call) {
      if (Opts.Format == BinaryFormat::COFF && !Expr->IsIndirectCall &&
          !Expr->SourceCalleeType && Expr->IntrinsicId == Intrinsic::None)
        collectWindowsArguments(*Expr, Wrappers);
      NeedsSMEHeader |= Expr->IntrinsicId == Intrinsic::A64_SmeCntsb;
      if (spu::effect(Expr->IntrinsicId))
        SPUEffects.insert(Expr->IntrinsicId);
      if (Expr->IntrinsicId == Intrinsic::A64_WindowsLseProbe) {
        if (Opts.TheArch != Arch::AArch64 ||
            Opts.Format != BinaryFormat::COFF ||
            !Expr->IntrinsicOutputs.empty())
          throw std::invalid_argument("invalid Windows ARM64 LSE query");
        NeedsWindowsLseProbe = true;
      }
      NeedsAArch64ResultStorage |=
          ResultStorage && Expr->IndirectResultArgument;
      if (HasMicroModes && !Expr->IsIndirectCall && Expr->CallAddr) {
        const auto Mode = Opts.Image->instructionModeAt(Expr->CallAddr);
        NeedsMicroModeReference |= Mode == InstructionMode::MicroMIPS;
        NeedsMIPS16Mode |= Mode == InstructionMode::MIPS16;
      }
      NeedsAArch64ResultStorageCall |=
          Expr->SourceCallHint &&
          sourceCallUsesMachineABI(*Expr->SourceCallHint, Opts.Format,
                                   Expr->IsIndirectCall &&
                                       Expr->IndirectTarget &&
                                       Expr->IndirectTarget->IntrinsicId ==
                                           Intrinsic::A64_AuthBranch);
      NeedsAArch64RawCall |=
          (Expr->SourceCallHint &&
           sourceCallRetainsResultStorage(*Expr->SourceCallHint)) ||
          (Expr->IsIndirectCall &&
           (!Expr->IndirectTarget ||
            Expr->IndirectTarget->IntrinsicId != Intrinsic::A64_AuthBranch));
      CheckType(knownCallReturnType(*Expr));
      if (Expr->SourceCallHint) {
        CheckType(Expr->SourceCallHint->Signature.ReturnType);
        for (const auto &Parameter : Expr->SourceCallHint->Signature.Parameters)
          CheckType(Parameter.Type);
      }
      for (size_t I = 0;
           I < Expr->Operands.size() && I < debugCallArgLimit(*Expr); ++I)
        CheckType(displayCallArgType(*Expr, I));
    }
  };
  UnitExpressions Expressions;
  for (const auto &Function : Funcs) {
    if (HasMicroModes) {
      const auto Mode = Opts.Image->instructionModeAt(Function.Entry);
      NeedsMicroMode |= Mode == InstructionMode::MicroMIPS;
      NeedsMIPS16Mode |= Mode == InstructionMode::MIPS16;
    }
    CheckType(Function.ReturnType);
    for (const auto &Parameter : Function.Params)
      CheckType(Parameter.Type);
    // The function's native entry (aarch64ResultEntryRegister), which Go
    // code, whose R8 is an argument, has none of.
    if (ResultStorage) {
      bool Refused = false;
      NeedsAArch64ResultStorage |=
          aarch64ResultEntryRegister(Function, Refused).has_value();
    }
    if (Function.AArch64SVEContextRestore)
      continue;
    walkStmts(Function.Body, [&](const HighStmt &Statement) {
      Expressions.visit(Statement, CheckExpr);
    });
  }
  // Compiler helpers belong to the emitted unit even when its caller
  // supplies the headers. Collect dependencies before the header-only exit.
  // An analysis-only function also needs headers and prototypes. Physical
  // dispatch transfers have no ordinary C call signature.
  std::set<std::string> Called;
  for (const auto &Function : Funcs)
    if (!Function.AArch64SVEContextRestore &&
        (!Opts.Image || Function.SourceTypeHint ||
         !x64DispatchFrame(*Opts.Image, Function.Entry)))
      collectCallTargets(Function.Body, Called);
  // A separately emitted Win64 function can be addressed without being
  // called. Use the same unambiguous PDB signature as a direct caller,
  // keeping the function-list spelling even for overloaded local names.
  if (Dbg && Opts.Format == BinaryFormat::COFF && Opts.TheArch == Arch::X64)
    for (const auto &[Entry, Target] : FunctionAddressNames) {
      if (Target.Definition)
        continue;
      const auto Name = functionIdentifier(Target.Symbol);
      if (Called.count(Name) || SourceNativeSignatures.count(Name))
        continue;
      if (auto FS = Dbg->resolveCallSignature(Entry);
          FS && positionalDebugSignature(*FS))
        DebugExternSigs.try_emplace(Name, std::move(*FS));
    }
  // External declarations can retain a source type that the lowered call
  // expresses only as a machine word, including a pointer to C bool.
  for (const auto &[Name, Signature] : DebugExternSigs) {
    CheckType(Signature.ReturnType);
    for (const auto &Parameter : Signature.Params)
      CheckType(Parameter.second);
  }
  // Every spelling of a 16-byte integer, in types and in the intrinsics'
  // casts alike, takes the C23 type a 32-bit target has.
  auto WriteSPUEffects = [&] {
    for (Intrinsic Id : SPUEffects) {
      const auto E = *spu::effect(Id);
      const char *Name = intrinsicCName(Id);
      if (isOwnFunctionName(Name, Funcs))
        throw std::runtime_error(
            "SPU runtime name conflicts with an image function");
      const char *Result = E.ResultBytes == 0   ? "void"
                           : E.ResultBytes == 4 ? "unsigned int"
                                                : "unsigned __int128";
      OS << (E.terminates() ? "extern _Noreturn " : "extern ") << Result << " "
         << Name << "(";
      for (unsigned I = 0; I < E.wordInputs(); ++I)
        OS << (I ? ", " : "") << "unsigned int";
      for (unsigned I = 0; I < E.Quadwords; ++I)
        OS << (E.takesWord() || I ? ", " : "") << "unsigned __int128";
      if (!E.takesWord() && !E.Quadwords)
        OS << "void";
      OS << ");\n";
    }
    if (!SPUEffects.empty())
      OS << "\n";
  };
  auto WriteInt128Spelling = [&] {
    if (Int128AsBitInt)
      OS << "#define __int128 _BitInt(128)\n\n";
  };
  if (HasFloatingArithmetic)
    c_float::writeContractionPolicy(OS);
  for (const auto &Builtin : CRotateBuiltins)
    if (PossibleRotateWidths & (1u << Builtin.Bytes))
      OS << Builtin.Preamble;
  if (NeedsMicroMode)
    OS << mips::MicroModeCPrelude;
  if (NeedsMicroModeReference)
    OS << mips::MicroModeReferenceCPrelude;
  if (NeedsMIPS16Mode)
    OS << mips::MIPS16ModeCPrelude;
  if (wrapsRawAArch64Calls() && NeedsAArch64RawCall)
    OS << kAArch64PAuthCRawCallHeader;
  if (NeedsAArch64ResultStorageCall)
    OS << kResultCallCompilerContract;
  if (NeedsAArch64ResultStorage)
    OS << kAArch64ResultStorageCHeader;
  if (NeedsWindowsLseProbe) {
    noteAArch64ABISupport(Opts);
    OS << "extern unsigned int "
       << intrinsicCName(Intrinsic::A64_WindowsLseProbe) << "(void);\n\n";
  }
  if (!Opts.EmitIncludes) {
    WriteInt128Spelling();
    WriteSPUEffects();
    if (NeedsBlockObject)
      OS << "typedef struct _Block_object _Block_object;\n\n";
    if (Has256BitInteger)
      OS << "typedef unsigned _BitInt(256) uint256_t;\n"
            "typedef _BitInt(256) int256_t;\n\n";
    if (Has512BitInteger)
      OS << "typedef unsigned _BitInt(512) uint512_t;\n"
            "typedef _BitInt(512) int512_t;\n\n";
    return Called;
  }

  auto &Headers = IncludedHeaders;
  Headers.clear();
  Headers.insert("stdint.h");
  // SEH filters and handler captures use the platform's exception constants
  // and compiler-intrinsic aliases, just as the LLVM C projection does.
  if (Opts.Format == BinaryFormat::COFF)
    for (const HighFunc &Function : Funcs)
      walkStmts(Function.Body, [&](const HighStmt &Statement) {
        if (Statement.Kind == StmtKind::SEHTry)
          Headers.insert("excpt.h");
      });
  // The character types image strings are made of (characterTypeAliases).
  bool NeedsChar16 = false, NeedsChar32 = false;
  for (const auto &[Addr, Obj] : ImageObjects)
    for (const auto &String : {Obj.String, Obj.PointsTo})
      if (String && !imageBackingAddress(Addr)) {
        NeedsChar16 |= String->UnitBytes == 2;
        NeedsChar32 |= String->UnitBytes == 4;
      }
  // Only the helpers of a value narrower than its storage call memcpy; every
  // other access is spelled in place, a copy through __builtin_memcpy.
  if (llvm::any_of(MemoryTypes, [&](const std::string &Type) {
        return accessesThroughHelpers(Type);
      }))
    Headers.insert("string.h");
  // The objects a C library header declares, which the unit reaches as it
  // declares them, or as bytes at their addresses.
  for (const auto &[Addr, Obj] : ImageObjects)
    if (!Obj.Header.empty() && !imageBackingAddress(Addr))
      Headers.insert(Obj.Header);
  for (const ImageBacking &Backing : ImageBackings)
    if (Backing.Header)
      Headers.insert(ImageObjects.at(Backing.Base).Header);

  // Header selection also sees functions used only as addresses. Keep
  // their names separate until the prototype pass can choose an alias.
  auto CallTargets = Called;
  // A function whose address the code takes is declared as a callee is.
  for (const std::string &Symbol : AddressTakenFunctions) {
    const std::string Identifier = functionIdentifier(Symbol);
    CallTargets.insert(Identifier);
    ExternalCallSources[Identifier].insert(Symbol);
    // The address-only declaration below can use a runtime prototype even
    // when this image names the routine itself. Include that prototype's
    // types before the declaration, just as for an actual external call.
    if (!DefinedFunctionsByIdentifier.count(Identifier) &&
        !SourceNativeSignatures.count(Identifier) &&
        !DebugExternSigs.count(Identifier) && !userDeclaresCallee(Identifier))
      if (const auto *Prototype = prototypeForSymbol(Symbol);
          Prototype && !Prototype->Header.empty())
        Headers.insert(std::string(Prototype->Header));
  }

  // A stub of a variadic import passes its arguments on through stdarg.h.
  if (Opts.Image)
    for (const auto &F : Funcs)
      if (const std::string Import =
              c_stub::variadicImportOfStub(*Opts.Image, F.Entry);
          !Import.empty())
        if (const auto *Forward = libc::libcVariadicForward(Import))
          c_stub::addVariadicStubHeaders(Headers, *Forward);
  // So does a function that builds its va_list only to pass it on.
  for (const auto &F : Funcs)
    if (vaStartForwarder(F))
      Headers.insert("stdarg.h");
  // A Go activation's setjmp fills a jmp_buf (writeGoEntry).
  for (const auto &F : Funcs)
    if (lowersGoExceptions(F) && F.GoSource->Defers)
      Headers.insert("setjmp.h");

  for (auto &Name : CallTargets) {
    // A function of the image the name names steps aside from it where it
    // copies a header's routine, as an import's stub does
    // (`signal_140013F70`): a call by the name calls the header's routine,
    // which its header declares.
    if (DefinedFunctionsByIdentifier.count(Name) ||
        (isOwnFunctionName(Name, Funcs) &&
         !copiesHeaderRoutine(Name, Opts.Format)))
      continue;
    // A routine the user declares is declared as the user declares it
    // (writeForwardDecls), not by the header that declares the C library's.
    if (userDeclaresCallee(Name))
      continue;
    for (std::string &Header : calleeHeaders(Name))
      Headers.insert(std::move(Header));
  }
  if (NeedsObjCRuntime) {
    Headers.insert("objc/message.h");
    Headers.insert("objc/runtime.h");
  }
  if (NeedsDarwinLocks)
    Headers.insert("os/lock.h");
  if (NeedsDarwinBlocks)
    Headers.insert("Block.h");
  if (NeedsDarwinAffineTransformBridge)
    Headers.insert("string.h");

  if (NeedsSMEHeader)
    Headers.insert("arm_sme.h");
  if (HasCIntrinsics && !PortableInterface)
    for (const char *Hdr : getArchIntrinsicHeaders(Opts.TheArch))
      Headers.insert(Hdr);
  if (NeedsMsvcIntrinsics)
    Headers.insert("intrin.h");
  if (NeedsGnuX86Intrinsics)
    Headers.insert("x86intrin.h");
  if (NeedsCpuid && Opts.Format != BinaryFormat::COFF)
    Headers.insert("cpuid.h");

  // Resolve routine headers before declaring opaque pointees. They
  // can already own a typedef that a function parameter needs.
  std::set<std::string> Scalars;
  writeSourceRecordDeclarations(Funcs, Called, FramePointers, Scalars);
  if (NeedsBool || Scalars.count("bool"))
    Headers.insert("stdbool.h");
  if (Scalars.count("wchar_t"))
    Headers.insert("stddef.h");
  NeedsChar16 |= Scalars.count("char16_t") != 0;
  NeedsChar32 |= Scalars.count("char32_t") != 0;

  // The headers declare what the unit's types and routines name as NeverD
  // read them: with _GNU_SOURCE, for the GNU C Library, musl and bionic.
  if (libc::headersReadWithGnuSource(Opts.libcVariant()))
    OS << "#define _GNU_SOURCE 1\n";
  for (auto &H : Headers)
    emitTargetCHeader(OS, Opts.TheArch, H);
  // MinGW's stdio.h can own the _iob import pointer as FILE (*)[].
  // Reserve its C spelling so a less specific data-slot declaration does
  // not conflict with the header. The assembler label still owns the link.
  if (Opts.Format == BinaryFormat::COFF && Headers.count("stdio.h")) {
    const auto Slot = (importSlotPrefix(Opts.Format) +
                       symbolOfCName("_iob", Opts.Format, Opts.TheArch))
                          .str();
    GlobalIdentifierAllocator.allocateVerbatim(
        cNameOfSymbol(Slot, Opts.Format, Opts.TheArch));
  }
  OS << characterTypeAliases(NeedsChar16, NeedsChar32);
  // MinGW omits this declaration when Clang supplies the builtin, while
  // Clang's intrin.h declares it only for _MSC_VER. A builtin still needs its
  // prototype in C. Match the intrinsic's exact interface on either compiler.
  if (NeedsCpuid && Opts.Format == BinaryFormat::COFF)
    OS << "#ifndef __cpuidex\n"
          "extern void __cpuidex(int[4], int, int);\n"
          "#endif\n";
  // mingw-w64's <intrin.h> declares no __ud2, which GCC and Clang spell as
  // the trap they compile to UD2 on x86.
  if (NeedsUd2)
    OS << "#if !defined(_MSC_VER) && !defined(__ud2)\n"
          "#define __ud2() __builtin_trap()\n"
          "#endif\n";
  OS << c_library::messageLookupDirectives(Headers, Opts.libcVariant());
  OS << c_library::signalSetDirectives(Headers);
  if (NeedsFEnvAccess)
    OS << "#pragma STDC FENV_ACCESS ON\n";
  OS << "\n";
  WriteInt128Spelling();
  WriteSPUEffects();
  if (NeedsBlockObject)
    OS << "typedef struct _Block_object _Block_object;\n\n";
  if (Has256BitInteger)
    OS << "typedef unsigned _BitInt(256) uint256_t;\n"
          "typedef _BitInt(256) int256_t;\n\n";
  if (Has512BitInteger)
    OS << "typedef unsigned _BitInt(512) uint512_t;\n"
          "typedef _BitInt(512) int512_t;\n\n";
  // The program's records the unit names, as its local types define them.
  if (!RecordDefinitions.Text.empty())
    OS << RecordDefinitions.Text << "\n";
  // An enumeration's type is complete only where it is defined, and the
  // unit spells it by its tag's name.  One a header names by a typedef alone
  // has no tag, and the header's typedef is the unit's (<search.h>'s VISIT).
  bool EnumerationTypedefs = false;
  for (const std::string &Name : RecordDefinitions.Enumerations)
    if (!llvm::is_contained(RecordDefinitions.HeaderTypedefs, Name)) {
      OS << "typedef enum " << Name << " " << Name << ";\n";
      EnumerationTypedefs = true;
    }
  if (EnumerationTypedefs)
    OS << "\n";
  // The unit spells the records the definitions name by their names alone
  // too, as where a member it reads gives a local its type, unless an
  // ordinary identifier of the unit's or of a C library header's holds the
  // name, as <time.h>'s timezone does struct timezone's.
  bool Typedefs = false;
  for (const auto &[Tag, Union] : RecordDefinitions.Tags) {
    const std::string Name = cNamedTypeSpelling(Tag);
    if (Name.empty() || RecordTypedefs.count(Name))
      continue;
    if (llvm::is_contained(RecordDefinitions.HeaderTypedefs, Name)) {
      RecordTypedefs.insert(Name);
      continue;
    }
    if (GlobalIdentifierAllocator.holds(Name) || CallTargets.count(Name) ||
        libc::headerOfDataObject(Name) || libc::isKnownFunction(Name) ||
        isIntrinsicVectorName(Name)) {
      TagRecords.emplace(Name, Union);
      continue;
    }
    OS << "typedef " << (Union ? "union " : "struct ") << Name << " " << Name
       << ";\n";
    RecordTypedefs.insert(Name);
    Typedefs = true;
  }
  if (Typedefs)
    OS << "\n";
  return Called;
}

void HighCWriter::writeForwardDecls(const std::vector<HighFunc> &Funcs,
                                    std::set<std::string> CallTargets) {
  const auto WriteDefinitionAttributes = [&](const HighFunc &Function) {
    if (isLocalWin64Definition(Function.Entry))
      OS << "static ";
    if (isMIPS(Opts.TheArch))
      OS << mips::sourceCompilerCAttribute(
          Opts.TheArch, Opts.Image,
          MIPSScalarHelpers.count({Intrinsic::MIPSReadDSPControl, 0}) ||
              MIPSScalarHelpers.count({Intrinsic::MIPSWriteDSPControl, 0}));
    if (Opts.Image && isMIPS(Opts.TheArch))
      if (const auto Mode = Opts.Image->instructionModeAt(Function.Entry))
        OS << mips::instructionModeCAttribute(*Mode);
    if (Opts.Image && !Function.SourceTypeHint &&
        x64DispatchFrame(*Opts.Image, Function.Entry))
      OS << "__attribute__((ms_abi)) ";
  };
  if (NeedsDarwinStackGuard)
    OS << "extern long __stack_chk_guard[8];\n";
  if (NeedsDarwinStackFailure)
    OS << "extern void __stack_chk_fail(void) __attribute__((noreturn));\n";
  for (auto &F : Funcs) {
    DefinedFuncs[F.Name] = &F;
    const auto Name = cNameOfSymbol(F.Name, Opts.Format, Opts.TheArch);
    if (Name != F.Name)
      DefinedFuncs[Name.str()] = &F;
  }

  // How many bytes of each callee's result the code reads: a call a
  // statement assigns, its destination's; a call inside an expression, its
  // own type's, or all of it.  A function whose address the code only takes
  // reads none.
  struct CallUse {
    uint16_t ResultBytes = 0;
    bool IntegerCallsOnly = true;
    bool Win64WordPairCallsOnly = true;
    std::optional<uint8_t> I386Regparm;
    bool I386ECXArgument = false;
    bool X86LinuxRegisterHelper = false;
    bool Win32MathCallsOnly = true;
  };
  std::map<std::string, CallUse> CallUses;
  std::map<std::string, std::vector<const HighFunc *>> MathThunks;
  const bool Win32 =
      Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF;
  const bool Win64 =
      Opts.TheArch == Arch::X64 && Opts.Format == BinaryFormat::COFF;
  c_detail::Win64OpenCallDeclarations OpenCalls;
  std::map<std::string, TypeRef> SourceCalleeTypes;
  // equalSourceTypes deliberately rejects variadic function *values*.
  // Two direct declarations can nevertheless agree: compare their fixed
  // signatures without granting a variadic function-pointer ABI.
  const auto sameDeclaration = [](const TypeRef &A, const TypeRef &B) {
    if (!A->FunctionVariadic || !B->FunctionVariadic)
      return equalSourceTypes(A, B);
    return A->Kind == NdTypeKind::Func && B->Kind == NdTypeKind::Func &&
           A->FunctionConvention == types::CallingConvention::Unspecified &&
           B->FunctionConvention == types::CallingConvention::Unspecified &&
           !A->ParamTypes.empty() && equalSourceTypes(A->RetType, B->RetType) &&
           llvm::equal(A->ParamTypes, B->ParamTypes, equalSourceTypes);
  };
  std::map<std::string, TypeRef> FloatingResults;
  std::map<std::string, TypeRef> RegisterRecordResults;
  std::map<std::string, FloatingCallArguments> RegisterRecordSignatures;
  std::set<std::string> PairIntegerResults;
  // The scalar signature every call of a callee is bound to, and the callees
  // some call of which is bound to another or to none.
  std::map<std::string, FloatingCallArguments> BoundSignatures;
  std::set<std::string> ConflictingBoundSignatures;
  std::map<std::string, InstructionMode> MIPSCallModes;
  const bool HasMIPSCallModes = Opts.Image && isMIPS(Opts.TheArch) &&
                                hasCompressedMIPSCode(Opts.Image->Mode);
  bool NeedsExceptionReturn = false;
  const uint16_t RegisterBytes = pointerBytes(Opts.TheArch);
  // A call that disagrees with what another definition's call declared of
  // the callee they share belongs to one definition. A unit that names
  // what it leaves out leaves that definition out and is written again
  // (HighCDefinitionsRefused); any other fails at the first, as before.
  std::vector<CEmitterOptions::RefusedDefinition> Disagreeing;
  const HighFunc *Calling = nullptr;
  const auto Disagree = [&](std::string Reason) {
    if (!Opts.RefusedDefinitions || !Calling || Calling->Name.empty())
      throw std::runtime_error(Reason);
    if (Disagreeing.empty() || Disagreeing.back().Entry != Calling->Entry)
      Disagreeing.push_back({Calling->Entry, Calling->Name, std::move(Reason)});
  };
  // Each callee's register record as its callers read it: the spelling of
  // every reading, and the definitions that read it so, in the unit's
  // order. Most callers agree, so the reading of the most is the callee's.
  struct RecordReading {
    std::string Spelling;
    std::vector<const HighFunc *> Callers;
  };
  std::map<std::string, std::vector<RecordReading>> RecordReadings;
  // The reading of a callee's two registers as one integer of both.
  static constexpr char kRegisterPair[] = "an integer of both registers";
  // The callees some caller reads another way than as the pair of integer
  // registers: a record with a floating member or of more registers, or
  // what Go code returns, which is a list of values in registers of its
  // own and no double word.
  std::set<std::string> OtherThanPair;
  // The callees some caller reads one register of: the low half of a pair,
  // which a record's declaration gives an integer no way to read.
  std::set<std::string> ReadAsOneRegister;
  const auto GoCall = [&](const HighFunc &Caller, const HighExpr &Call) {
    return Opts.Image && (isGoCode(*Opts.Image, Caller.Entry) ||
                          (Call.CallAddr && Call.CallAddr != InvalidVA &&
                           isGoCode(*Opts.Image, Call.CallAddr)));
  };
  const auto NoteReading = [&](const std::string &Callee, std::string Spelling,
                               const HighFunc &Caller) {
    std::vector<RecordReading> &Readings = RecordReadings[Callee];
    auto Reading = llvm::find_if(
        Readings, [&](const auto &Each) { return Each.Spelling == Spelling; });
    if (Reading == Readings.end())
      Reading = Readings.insert(Readings.end(), {std::move(Spelling), {}});
    if (Reading->Callers.empty() || Reading->Callers.back() != &Caller)
      Reading->Callers.push_back(&Caller);
  };
  for (const HighFunc &F : Funcs) {
    if (F.AArch64SVEContextRestore)
      continue;
    Calling = &F;
    walkStmts(F.Body, [&](const HighStmt &S) {
      const HighExpr *Top =
          S.Kind == StmtKind::Call ? S.CallExpr.get() : S.Val.get();
      // A shared call may be discarded here and read in another statement.
      // Its top-level destination and caller are fixed only within this one.
      UnitExpressions Expressions;
      const auto Visit = [&](const HighExpr *Expr) {
        const HighExpr &E = *Expr;
        NeedsExceptionReturn |=
            E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::Eret;
        if (E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::None) {
          const std::string Name = callIdentifier(E);
          // An indirect prototype owns only this call's cast. It is not
          // a declaration of a shared external named "indirect".
          if (!E.IsIndirectCall && E.SourceCalleeType) {
            const auto [It, New] =
                SourceCalleeTypes.emplace(Name, E.SourceCalleeType);
            if (!New && !sameDeclaration(It->second, E.SourceCalleeType))
              Disagree("HighC external calls disagree on scalar projection: " +
                       Name);
          }
          if (HasMIPSCallModes && !E.IsIndirectCall && E.CallAddr)
            if (const auto Mode = Opts.Image->instructionModeAt(E.CallAddr)) {
              const auto [It, Inserted] = MIPSCallModes.emplace(Name, *Mode);
              if (!Inserted && It->second != *Mode)
                Disagree("HighC callees disagree on MIPS instruction mode");
            }
          auto [UseIt, First] = CallUses.try_emplace(Name);
          CallUse &Use = UseIt->second;
          if (First) {
            Use.I386ECXArgument = E.I386ECXArgument;
            Use.X86LinuxRegisterHelper = E.X86LinuxRegisterHelper;
            Use.I386Regparm = E.I386Regparm;
          } else if (Use.I386ECXArgument != E.I386ECXArgument)
            Disagree("HighC calls disagree on the ECX argument: " + Name);
          else if (Use.X86LinuxRegisterHelper != E.X86LinuxRegisterHelper)
            Disagree("HighC calls disagree on the kernel register ABI: " +
                     Name);
          else if (Use.I386Regparm != E.I386Regparm)
            Use.I386Regparm.reset();
          Use.Win64WordPairCallsOnly &= E.Win64WordPairCall;
          if (Win32 && Use.Win32MathCallsOnly &&
              c_stub::isWin32SSE2MathName(Name)) {
            const Import *Entry =
                c_stub::win32SSE2MathImport(Opts.Image, Name, E.CallAddr);
            const auto XMM = [](const TypeRef &Type) {
              return Type && Type->Kind == NdTypeKind::Int &&
                     Type->Size == c_stub::XMMBytes;
            };
            Use.Win32MathCallsOnly =
                Entry && E.CallTarget == Name && !E.IsIndirectCall &&
                !E.DoesNotReturn && !E.SourceCallHint && !E.SourceCalleeType &&
                !E.FloatingCallSignature && !E.IndirectResultArgument;
            if (Use.Win32MathCallsOnly && E.IsTailCall && E.Operands.empty() &&
                !F.SourceTypeHint &&
                Opts.Image->decodeImportThunkAt(F.Entry) == Entry &&
                !CallTargets.count(functionIdentifier(F)) &&
                !AddressTakenDefinitions.count(&F))
              MathThunks[Name].push_back(&F);
            else
              Use.Win32MathCallsOnly &= XMM(E.Type) && E.Operands.size() == 1 &&
                                        E.Operands.front() &&
                                        XMM(E.Operands.front()->Type);
          }
          if (Win64 && Use.IntegerCallsOnly)
            Use.IntegerCallsOnly = c_detail::isWin64IntegerCall(E);
          uint16_t &Bytes = Use.ResultBytes;
          // An indirect call declares no function: the record it returns is
          // its own, as Go's interface and closure calls each return theirs.
          if (E.Type && E.Type->RegisterReturnRecord && !E.IsIndirectCall) {
            RegisterRecordResults.emplace(Name, E.Type);
            if (!readsRegisterPair(E.Type) || GoCall(F, E))
              OtherThanPair.insert(Name);
            NoteReading(Name, typeToC(E.Type), F);
            if (E.FloatingCallSignature &&
                E.FloatingCallSignature->ReturnElements) {
              const auto [Signature, New] = RegisterRecordSignatures.emplace(
                  Name, *E.FloatingCallSignature);
              if (!New && Signature->second != *E.FloatingCallSignature)
                Disagree(
                    "HighC external calls disagree on floating record ABI: " +
                    Name);
            }
          }
          // A caller that uses the result as an integer or a pointer of up
          // to a register, or as the register it comes in with no type of
          // its own, reads the first register. One that reads any other
          // value, as a floating one, reads another register.
          if (!E.IsIndirectCall && !(E.Type && E.Type->RegisterReturnRecord) &&
              (&E != Top || S.Kind != StmtKind::Call)) {
            const bool Word = !E.Type || E.Type->Kind == NdTypeKind::Int ||
                              E.Type->Kind == NdTypeKind::Ptr;
            if (Word && (!E.Type || E.Type->Size <= RegisterBytes))
              ReadAsOneRegister.insert(Name);
            else if (E.Type->Kind != NdTypeKind::Void &&
                     (!Word || E.Type->Size != 2 * RegisterBytes))
              OtherThanPair.insert(Name);
          }
          // A recovered register-pair result is wider than one machine word.
          // Its call type supplies the width; a wider destination alone only
          // extends a scalar result and cannot establish a second register.
          if (E.Type && E.Type->Kind == NdTypeKind::Int &&
              E.Type->Size == 2 * RegisterBytes) {
            PairIntegerResults.insert(Name);
            // The register pair read as one integer is a reading of the
            // callee's result too, which no record's declaration assigns
            // to. A callee the unit defines returns what its definition
            // says, and a call that reads more of it keeps its own result.
            if (!E.IsIndirectCall && !DefinedFunctionsByIdentifier.count(Name))
              NoteReading(Name, kRegisterPair, F);
          }
          if (E.Type && E.Type->Kind == NdTypeKind::Float) {
            auto [It, Inserted] = FloatingResults.emplace(Name, E.Type);
            if (!Inserted && It->second->Size != E.Type->Size)
              Disagree("HighC external calls disagree on floating return "
                       "width: " +
                       Name);
          }
          if (!boundCallTypes(E))
            ConflictingBoundSignatures.insert(Name);
          else if (const auto [Bound, New] =
                       BoundSignatures.emplace(Name, *E.FloatingCallSignature);
                   !New && Bound->second != *E.FloatingCallSignature)
            ConflictingBoundSignatures.insert(Name);
          if (&E != Top)
            Bytes = std::max<uint16_t>(Bytes,
                                       E.Type ? E.Type->Size : RegisterBytes);
          else if (S.Kind == StmtKind::Assign && S.Dst)
            Bytes = std::max<uint16_t>(Bytes, S.Dst->Type ? S.Dst->Type->Size
                                                          : S.Dst->Var.Size);
        }
      };
      Expressions.visit(S, Visit);
    });
  }
  if (!Disagreeing.empty())
    throw HighCDefinitionsRefused(std::move(Disagreeing));
  // ERET names a runtime boundary, not a compiler builtin supplied by ACLE.
  // Its declaration must retain the terminal contract in compiled C too.
  if (NeedsExceptionReturn)
    OS << "extern void " << intrinsicCName(Intrinsic::Eret)
       << "(void) __attribute__((noreturn));\n";
  // A function whose address the code takes is declared as a callee is.
  for (const std::string &Symbol : AddressTakenFunctions) {
    const std::string Identifier = functionIdentifier(Symbol);
    if (!CallTargets.count(Identifier) &&
        !SourceNativeSignatures.count(Identifier) &&
        !DebugExternSigs.count(Identifier) && !prototypeForSymbol(Symbol) &&
        !msvcMember(Identifier)) {
      const std::string Alias = GlobalIdentifierAllocator.allocate(
          "neverd_code_" + Identifier, "neverd_code");
      FunctionAddressAliases.emplace(Symbol, Alias);
      // An address identifies the symbol but says nothing about its result
      // or parameters. An old-style int declaration can conflict with a
      // separately emitted definition, even when no call reads its result.
      OS << "extern unsigned char " << Alias << "[] __asm__(\"";
      OS.write_escaped(Symbol);
      OS << "\");\n";
      continue;
    }
    CallTargets.insert(Identifier);
    ExternalCallSources[Identifier].insert(Symbol);
  }
  UnitCallTargets = std::move(CallTargets);

  for (const auto &[Name, Identifier] : SourceRuntimeDataIdentifiers) {
    if (ConflictingSourceRuntimeDataIdentities.count(Name))
      continue;
    OS << "extern ";
    if (SourceRuntimeDataWeakImports.at(Name))
      OS << "__attribute__((weak_import)) ";
    OS << "unsigned char " << Identifier << "[] __asm__(\"";
    OS.write_escaped("_" + Name);
    OS << "\");\n";
  }
  if (NeedsObjCSuper2)
    OS << "extern void objc_msgSendSuper2(void);\n";
  for (const auto &Import : SwiftBooleanProjectionImports) {
    const auto Inputs = swiftBooleanRuntimeInputs("_" + Import);
    if (!Inputs)
      throw std::invalid_argument("Unsupported Swift Boolean runtime inputs");
    OS << "extern _Bool " << swiftBooleanSourceName(Import) << "(";
    for (unsigned I = 0; I != Inputs->Parameters.size(); ++I) {
      if (I)
        OS << ", ";
      OS << sourceParameterType(Inputs->Parameters[I]);
    }
    OS << ") __asm__(\"_" << Import << "\") "
       << sourceConventionAttribute(
              SourceFunctionTypeHint::ConventionKind::Swift)
              .rtrim()
       << ";\n";
  }
  if (NeedsSwiftStringBridge)
    OS << "extern void *neverd_swift_string_to_nsstring(uint64_t, void *) "
          "__asm__(\"_$sSS10FoundationE19_bridgeToObjectiveCSo8NSStringCyF\") "
       << sourceConventionAttribute(
              SourceFunctionTypeHint::ConventionKind::Swift)
              .rtrim()
       << ";\n";
  if (NeedsSwiftStringFromNSString)
    OS << "extern unsigned __int128 neverd_nsstring_to_swift_string(void *) "
          "__asm__(\"_$sSS10FoundationE36_"
          "unconditionallyBridgeFromObjectiveCySSSo8NSStringCSgFZ\") "
       << sourceConventionAttribute(
              SourceFunctionTypeHint::ConventionKind::Swift)
              .rtrim()
       << ";\n";
  for (const auto &Name : SourceBlockIsaNames)
    OS << "extern void *" << Name << "[];\n";
  for (const auto &Name : SourceObjectAddressHelpers)
    OS << "extern uintptr_t " << Name << "(void);\n";

  // A declaration shows only what its function returns. The definition runs
  // the whole analysis before it prints the body.
  const auto DeclaredReturnType = [&](const HighFunc &Function) {
    CurrentFunc = &Function;
    Analysis = {};
    const PrintedReturn Return = printedReturn(Function);
    InferredVoid = Return.Void;
    FuncReturnType = Return.Type;
    return InferredVoid ? NdType::makeVoid() : FuncReturnType;
  };
  const auto WriteRecordDeclaration = [&](const HighFunc &Function,
                                          const TypeRef &ReturnType) {
    if (isMIPS(Opts.TheArch))
      if (const auto F = debugFunction(Function))
        if (const auto Entry = mipsRecordEntry(Function, *F, ReturnType)) {
          OS << Entry->Declaration << ";\n";
          return true;
        }
    return false;
  };
  // The body of a function that takes AArch64 result storage in X8, which
  // calls of this unit call (aarch64ResultEntryRegister), is declared with
  // the function, whose symbol names its native entry.
  const auto DeclareResultBody = [&](const HighFunc &Function,
                                     const TypeRef &ReturnType,
                                     const std::string &Declarator) {
    bool Refused = false;
    if (!aarch64ResultEntryRegister(Function, Refused))
      return;
    OS << "static ";
    if (Function.DoesNotReturn)
      OS << "_Noreturn ";
    OS << declaredAs(ReturnType,
                     kAArch64IndirectResultBodyPrefix + Declarator + ")")
       << ";\n";
  };
  // A source-bound native helper can appear after its caller in the emitted
  // module. Declare its actual recovered function signature before any body.
  std::set<const HighFunc *> Prototyped;
  for (const auto &[Name, Declaration] : SourceNativeSignatures) {
    if (SourceRuntimeLinkNames.count(Name))
      continue;
    const auto *Signature = Declaration.Signature;
    auto Definition = DefinedFunctionsByIdentifier.find(Name);
    if (Definition == DefinedFunctionsByIdentifier.end() ||
        !Prototyped.insert(Definition->second).second)
      continue;
    const auto &Function = *Definition->second;
    const auto ReturnType = DeclaredReturnType(Function);
    if (WriteRecordDeclaration(Function, ReturnType))
      continue;
    const auto Convention = Function.SourceTypeHint
                                ? Function.SourceTypeHint->Convention
                                : SourceFunctionTypeHint::ConventionKind::C;
    if (typeToC(ReturnType) != typeToC(Signature->ReturnType) ||
        Convention != Signature->Convention)
      ConflictingSourceNativeSignatures.insert(Name);
    WriteDefinitionAttributes(Function);
    OS << sourceConventionAttribute(Convention);
    if (Function.DoesNotReturn)
      OS << "_Noreturn ";
    std::string Declarator = functionIdentifier(Function) + "(";
    const size_t ParamCount = emittedParamCount(Function);
    for (size_t I = 0; I < ParamCount; ++I) {
      if (I)
        Declarator += ", ";
      Declarator +=
          Function.SourceTypeHint &&
                  I < Function.SourceTypeHint->Parameters.size()
              ? sourceParameterType(Function.SourceTypeHint->Parameters[I])
              : declaredAs(emittedParamTypeAt(Function, I), "");
    }
    if ((vaStartForwarder(Function) || Function.UsesNativeVariadicStack) &&
        ParamCount)
      Declarator += ", ...";
    if (ParamCount == 0)
      Declarator += "void";
    OS << declaredAs(ReturnType, Declarator + ")") << ";\n";
    DeclareResultBody(Function, ReturnType, Declarator);
  }
  CurrentFunc = nullptr;
  Analysis = {};
  for (const auto *Function : SourceAddressDefinitions) {
    if (!Prototyped.insert(Function).second)
      continue;
    const auto ReturnType = DeclaredReturnType(*Function);
    if (WriteRecordDeclaration(*Function, ReturnType))
      continue;
    std::string Declarator = functionIdentifier(*Function) + "(";
    const size_t ParamCount = emittedParamCount(*Function);
    for (size_t I = 0; I < ParamCount; ++I) {
      if (I)
        Declarator += ", ";
      Declarator +=
          Function->SourceTypeHint &&
                  I < Function->SourceTypeHint->Parameters.size()
              ? sourceParameterType(Function->SourceTypeHint->Parameters[I])
              : declaredAs(emittedParamTypeAt(*Function, I), "");
    }
    if ((vaStartForwarder(*Function) || Function->UsesNativeVariadicStack) &&
        ParamCount)
      Declarator += ", ...";
    if (ParamCount == 0)
      Declarator += "void";
    WriteDefinitionAttributes(*Function);
    OS << conventionPrefix(*Function, debugFunction(*Function));
    OS << declaredAs(ReturnType, Declarator + ")") << ";\n";
    DeclareResultBody(*Function, ReturnType, Declarator);
  }
  CurrentFunc = nullptr;
  Analysis = {};

  // A unit of one function links its definition back by the image's symbol
  // for it where its identifier is another (writeFunction). An earlier use,
  // as an image object's initializer taking its address (a Rust vtable),
  // must see that label first: C takes none after a function's first use.
  const auto ImageSymbolLabel = [&](const HighFunc &Function,
                                    llvm::StringRef Name) {
    std::string Label;
    if (!linksSelectedDefinition(Function.Entry) || !Opts.Image ||
        !Function.Entry || isMIPS(Opts.TheArch) ||
        (Opts.PrecallMemory != Win64PrecallMemory::None &&
         Function.Entry == Opts.PrecallEntry) ||
        HeaderRoutineCopies.count(&Function))
      return Label;
    const std::string &Symbol = imageFunctionNameAt(Function.Entry);
    if (Symbol.empty() || isSynthesizedFuncName(Symbol))
      return Label;
    const llvm::StringRef CName =
        cNameOfSymbol(Symbol, Opts.Format, Opts.TheArch);
    if (CName == Name)
      return Label;
    llvm::raw_string_ostream Spelled(Label);
    Spelled << " __asm__(\"";
    Spelled.write_escaped(symbolOfCName(CName, Opts.Format, Opts.TheArch));
    Spelled << "\")";
    return Label;
  };
  // Direct calls can precede the callee's body in address order. Declare the
  // recovered internal signature before any body so C does not infer an
  // obsolete implicit int/no-parameter declaration at that call site.  A
  // function whose address the code takes is named before its body the same
  // way.
  for (const auto &[Name, Function] : DefinedFunctionsByIdentifier) {
    if ((!UnitCallTargets.count(Name) &&
         !AddressTakenDefinitions.count(Function)) ||
        !Prototyped.insert(Function).second)
      continue;
    // A stub of a variadic import, as a Go darwin libc trampoline is once
    // the loader pairs it (pairVariadicImportJumps), is declared as its
    // definition passes the import's arguments on.
    if (Opts.Image && Function->Entry)
      if (const std::string Import =
              c_stub::variadicImportOfStub(*Opts.Image, Function->Entry);
          !Import.empty())
        if (const libc::LibCVariadicForward *Forward =
                libc::libcVariadicForward(Import)) {
          OS << c_stub::variadicStubSignature(
                    c_stub::variadicStubName(Name, Import, Function->Entry),
                    *Forward, Opts.libcVariant())
             << ";\n";
          continue;
        }
    const auto ReturnType = DeclaredReturnType(*Function);
    if (WriteRecordDeclaration(*Function, ReturnType))
      continue;
    WriteDefinitionAttributes(*Function);
    OS << conventionPrefix(*Function, debugFunction(*Function));
    if (Function->DoesNotReturn && !isProgramMain(*Function))
      OS << "_Noreturn ";
    std::string Declarator = Name + "(";
    const size_t ParamCount = emittedParamCount(*Function);
    for (size_t I = 0; I < ParamCount; ++I) {
      if (I)
        Declarator += ", ";
      Declarator +=
          Function->SourceTypeHint &&
                  I < Function->SourceTypeHint->Parameters.size()
              ? sourceParameterType(Function->SourceTypeHint->Parameters[I])
              : declaredAs(emittedParamTypeAt(*Function, I), "");
    }
    if ((vaStartForwarder(*Function) || Function->UsesNativeVariadicStack) &&
        ParamCount)
      Declarator += ", ...";
    if (ParamCount == 0)
      Declarator += "void";
    OS << declaredAs(ReturnType, Declarator + ")")
       << ImageSymbolLabel(*Function, Name) << ";\n";
    DeclareResultBody(*Function, ReturnType, Declarator);
  }
  CurrentFunc = nullptr;
  Analysis = {};

  for (const auto &Name : UnitCallTargets) {
    if (HiddenCxxCtorIdentifiers.count(Name))
      continue;
    // A stub that steps aside from a routine the C library's headers declare
    // at it, though no table lists it, is called by the routine's name
    // (headerRoutineOfStub), which no header the unit includes declares:
    // glibc's `__isoc23_sscanf`.  The unit declares it itself.  A routine
    // the tables list (`calloc`) stays the header's.
    const auto Defined = DefinedFuncs.find(Name);
    const bool CopiedRoutine =
        Defined != DefinedFuncs.end() && Defined->second &&
        HeaderRoutineCopies.count(Defined->second) &&
        (!copiesHeaderRoutine(Name, Opts.Format) || externalPrototype(Name)) &&
        headerRoutineOfStub(*Defined->second) == Name;
    // A renamed import stub defines only its own identifier. A call
    // spelled with the original API name still needs its declaration.
    const bool Imported = Defined != DefinedFuncs.end() && Defined->second &&
                          namesWin32Import(Opts, *Defined->second, Name, Dbg);
    if (((Defined != DefinedFuncs.end() && !Imported) ||
         DefinedFunctionsByIdentifier.count(Name)) &&
        !SourceRuntimeLinkNames.count(Name) && !CopiedRoutine)
      continue;
    // A routine the user declares is declared as the user declares it, under
    // another identifier where a header the unit includes declares the C
    // library's routine of the name.
    const bool UserDeclared = userDeclaresCallee(Name);
    if (libc::headerFor(Name, Opts.Format) && !UserDeclared &&
        (!isOwnFunctionName(Name, Funcs) || includesHeaderOf(Name)))
      continue;
    if (CIntrinsicNames.count(Name))
      continue;
    // A compiler builtin (`__builtin_alloca`) needs no declaration, and one
    // would conflict with the compiler's own.
    if (llvm::StringRef(Name).starts_with("__builtin_"))
      continue;
    // `AbnormalTermination()` in a projected `__finally` is an <excpt.h>
    // intrinsic, included wherever an SEH region is printed; declaring it
    // would conflict with that header.
    if (Name == "AbnormalTermination" || Name == "GetExceptionCode" ||
        Name == "GetExceptionInformation")
      continue;

    const auto CleanName = cNameOfSymbol(Name, Opts.Format, Opts.TheArch);
    if (CleanName != Name && libc::headerFor(CleanName, Opts.Format) &&
        !UserDeclared &&
        (!isOwnFunctionName(Name, Funcs) || includesHeaderOf(CleanName)))
      continue;

    ExternFuncs.insert(Name);
  }

  // The types of the signature all calls of a callee are bound to.
  const auto BoundTypes =
      [&](const std::string &Name) -> std::optional<FloatingCallTypes> {
    const auto Bound = BoundSignatures.find(Name);
    if (Bound == BoundSignatures.end() ||
        ConflictingBoundSignatures.count(Name))
      return std::nullopt;
    return floatingCallTypes(Opts.TheArch, Opts.Format, Bound->second);
  };

  // A synthetic C++ special-member prototype names its class record. Declare
  // that record as an incomplete type so the prototype and casts to it are
  // valid C, unless the name is already an ordinary identifier.
  std::set<std::string> DeclaredSyntheticRecords;
  auto DeclareSyntheticThis = [&](llvm::StringRef Identifier) {
    const MsvcCallee *Msvc = msvcMember(Identifier);
    if (!Msvc)
      return;
    const std::string Record = cNamedTypeSpelling(
        msvcSyntheticRecord(msvcMemberStem(Identifier), *Msvc));
    if (Record.empty() || !DeclaredSyntheticRecords.insert(Record).second)
      return;
    if (ExternFuncs.count(Record) || isOwnFunctionName(Record, Funcs)) {
      TagRecords.emplace(Record, false);
      return;
    }
    OS << "typedef struct " << Record << " " << Record << ";\n";
    RecordTypedefs.insert(Record);
  };
  // Calls through an IAT slot and ordinary loads of that slot must link
  // against the same decorated data symbol.
  auto SlotLabel = [&](const std::string &Name) {
    std::string Text;
    const auto Slot = StdcallSlotSymbols.find(Name);
    if (Slot != StdcallSlotSymbols.end() && !Slot->second.empty()) {
      llvm::raw_string_ostream Label(Text);
      Label << " __asm__(\"";
      Label.write_escaped(Slot->second);
      Label << "\")";
    }
    return Text;
  };
  for (const std::string &Name : ExternFuncs) {
    // CallTargets already contains the C identifier returned by
    // functionIdentifier (or the source-call projection).  Removing another
    // leading underscore here declares a different function from the call.
    llvm::StringRef RenderedName(Name);
    // A call through an import's slot declares the slot, a function pointer
    // that links by its own name; its source names the import, and the thunk
    // named like it, not the slot.
    const bool ImportSlot = ImportSlotIdentifiers.count(Name);
    const auto Existing = ExternalFunctionIdentifiers.find(Name);
    // The header that declares the C library's routine of the name holds
    // the name, where a routine the user declares takes it: the user's
    // links by the symbol instead (LinkLabel).
    if (Existing == ExternalFunctionIdentifiers.end() && !ImportSlot &&
        userDeclaresCallee(Name) &&
        (includesHeaderOf(RenderedName) ||
         includesHeaderOf(RenderedName.ltrim('_'))))
      if (const std::string Held =
              canonicalizeCProjectionIdentifier(RenderedName, "nd_external");
          !GlobalIdentifierAllocator.holds(Held))
        GlobalIdentifierAllocator.allocateVerbatim(Held);
    std::string Identifier =
        Existing != ExternalFunctionIdentifiers.end() ? Existing->second
        : ImportSlot
            ? GlobalIdentifierAllocator.allocateVerbatim(Name)
            : GlobalIdentifierAllocator.allocate(RenderedName, "nd_external");
    ExternalFunctionIdentifiers.emplace(Name, Identifier);
    ExternalFunctionIdentifiers.try_emplace(RenderedName.str(), Identifier);
    // The statement writer ends a path at a call to a known noreturn function
    // (isNoreturnCallExpr); its declaration must say so, or C falls through.
    const bool NoReturn = libc::isNoReturnFunction(Name) ||
                          libc::isNoReturnFunction(Identifier) ||
                          NoReturnCallTargets.count(Name);
    // An import whose identifier is not its symbol links by the symbol, which
    // a comment spells as its language does.
    std::string LinkLabel, LinkComment;
    if (Win32 && ImportSlot)
      LinkLabel = SlotLabel(Name);
    llvm::StringRef VariadicHeaderName;
    const std::string Declared =
        ImportSlot ? "(*" + Identifier + ")" : Identifier;
    if (auto Sources = ExternalCallSources.find(Name);
        Sources != ExternalCallSources.end() && !ImportSlot) {
      for (const std::string &SourceName : Sources->second)
        ExternalSourceIdentifiers[SourceName] = Identifier;
      // A label naming a function this file defines would bind the call to
      // that definition, which is not the function it calls.
      if (Sources->second.size() == 1 &&
          !FunctionIdentifiersBySourceName.count(*Sources->second.begin())) {
        const llvm::StringRef CName =
            cNameOfSymbol(*Sources->second.begin(), Opts.Format, Opts.TheArch);
        if (linksByLabel(CName, Identifier)) {
          if (Win64 && includesHeaderOf(CName) &&
              libc::declaresVariadic(CName, Opts.Format, Opts.libcVariant()))
            VariadicHeaderName = CName;
          llvm::raw_string_ostream Label(LinkLabel);
          Label << " __asm__(\"";
          Label.write_escaped(symbolOfCName(CName, Opts.Format, Opts.TheArch));
          Label << "\")";
          // A name that reads as the label spells it needs no comment.
          if (const std::string Readable = demangledComment(CName);
              Opts.EmitComments && !Readable.empty() && Readable != CName)
            LinkComment = " /* " + Readable + " */";
        }
      }
    }
    if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
        Opts.Format == BinaryFormat::ELF && !ImportSlot && !NoReturn &&
        Identifier == Name && LinkLabel.empty() && !userDeclaresCallee(Name) &&
        !SourceNativeSignatures.count(Name) &&
        !AddressTakenFunctions.count(Name) && CallUses.count(Name) &&
        CallUses.at(Name).X86LinuxRegisterHelper) {
      writeX86LinuxRegisterHelper(OS, Name, Opts.TheArch);
      continue;
    }
    if (Win32 && c_stub::isWin32SSE2MathName(Name) && Identifier == Name &&
        !ImportSlot && !NoReturn && !userDeclaresCallee(Name) &&
        !SourceNativeSignatures.count(Name) &&
        !AddressTakenFunctions.count(Name) && CallUses.count(Name) &&
        CallUses.at(Name).Win32MathCallsOnly) {
      const auto Adapter = c_stub::writeWin32SSE2Math(
          OS, GlobalIdentifierAllocator, Name, /*LowHalfOnly=*/false);
      for (const HighFunc *Thunk : MathThunks[Name])
        Win32MathThunks.emplace(Thunk, Adapter);
      continue;
    }
    const auto DeclareWin64Call = [&](llvm::StringRef Result) {
      // An omitted CRT wrapper can link to an inline definition from a
      // header in this unit. With an incompatible (...) alias Clang drops
      // printf's variadic operands when it merges the two declarations.
      if (!VariadicHeaderName.empty())
        OS << "extern __typeof__(" << VariadicHeaderName << ") " << Identifier
           << LinkLabel << ";" << LinkComment << "\n";
      else
        OpenCalls.write(OS, Result, Identifier, LinkLabel, NoReturn,
                        LinkComment);
    };
    if (const auto Mode = MIPSCallModes.find(Name);
        Mode != MIPSCallModes.end() && !ImportSlot)
      OS << mips::instructionModeCAttribute(Mode->second, /*HasBody=*/false);
    if (Opts.TheArch == Arch::X86 && !ImportSlot)
      if (const auto It = CallUses.find(Name);
          It != CallUses.end() && It->second.I386Regparm)
        OS << i386RegparmAttribute(*It->second.I386Regparm);
    auto SourceSignature = SourceNativeSignatures.find(Name);
    if (SourceSignature != SourceNativeSignatures.end() &&
        !ConflictingSourceNativeSignatures.count(Name)) {
      const auto &Declaration = SourceSignature->second;
      const auto &Signature = *Declaration.Signature;
      llvm::StringRef AffineName(Name);
      const auto AffineSignature = AffineName.consume_front("neverd_darwin_")
                                       ? darwinIndirectAffineTransformSignature(
                                             Opts.TheArch, AffineName.str())
                                       : std::nullopt;
      if (NeedsDarwinAffineTransformBridge && AffineSignature) {
        if (Declaration.WeakImport || Declaration.VariadicFixedCount ||
            !equalSourceABIs(Signature, *AffineSignature))
          throw std::invalid_argument(
              "Invalid indirect CGAffineTransform source declaration");
        if (AffineName == "CGRectApplyAffineTransform") {
          const auto Record = typeToC(Signature.ReturnType);
          OS << "typedef struct { double a, b, c, d, tx, ty; } "
                "neverd_CGRectApplyAffineTransform_input;\n"
                "extern "
             << Record << " neverd_CGRectApplyAffineTransform_original("
             << Record
             << ", neverd_CGRectApplyAffineTransform_input) "
                "__asm__(\"_CGRectApplyAffineTransform\");\n"
                "static inline "
             << Record << " " << Identifier << "(" << Record
             << " rect, const void *transform) {\n"
                "  neverd_CGRectApplyAffineTransform_input value;\n"
                "  memcpy(&value, transform, sizeof(value));\n"
                "  return neverd_CGRectApplyAffineTransform_original(rect, "
                "value);\n"
                "}\n";
          continue;
        }
        if (AffineName != "CGContextConcatCTM") {
          const auto Record = typeToC(Signature.ReturnType);
          const auto Original = "neverd_" + AffineName.str() + "_original";
          OS << "extern " << Record << " " << Original << "(" << Record;
          for (size_t I = 1; I < Signature.Parameters.size(); ++I)
            OS << ", "
               << (Signature.Parameters[I].Type->Kind == NdTypeKind::Ptr
                       ? Record
                       : "double");
          OS << ") __asm__(\"_" << AffineName << "\");\n"
             << "static inline " << Record << " " << Identifier
             << "(const void *transform";
          for (size_t I = 1; I < Signature.Parameters.size(); ++I)
            if (Signature.Parameters[I].Type->Kind == NdTypeKind::Ptr)
              OS << ", const void *input_" << I;
            else
              OS << ", double value_" << I;
          OS << ") {\n  " << Record << " value;\n"
             << "  memcpy(&value, transform, sizeof(value));\n";
          for (size_t I = 1; I < Signature.Parameters.size(); ++I)
            if (Signature.Parameters[I].Type->Kind == NdTypeKind::Ptr)
              OS << "  " << Record << " value_" << I << ";\n"
                 << "  memcpy(&value_" << I << ", input_" << I
                 << ", sizeof(value_" << I << "));\n";
          OS << "  return " << Original << "(value";
          for (size_t I = 1; I < Signature.Parameters.size(); ++I)
            OS << ", value_" << I;
          OS << ");\n}\n";
          continue;
        }
        OS << "typedef struct { double a, b, c, d, tx, ty; } "
              "neverd_CGAffineTransform;\n"
              "extern void neverd_CGContextConcatCTM_original(void *, "
              "neverd_CGAffineTransform) "
              "__asm__(\"_CGContextConcatCTM\");\n"
              "static inline void "
           << Identifier
           << "(void *context, const void *transform) {\n"
              "  neverd_CGAffineTransform value;\n"
              "  memcpy(&value, transform, sizeof(value));\n"
              "  neverd_CGContextConcatCTM_original(context, value);\n"
              "}\n";
        continue;
      }
      if (hasSwiftErrorResult(Signature) &&
          Signature.Origin ==
              SourceFunctionTypeHint::OriginKind::SwiftRuntime) {
        const auto Expected = swiftWillThrowSourceSignature(Opts.TheArch);
        const auto Link = SourceRuntimeLinkNames.find(Name);
        if (!Expected || !equalSourceABIs(Signature, *Expected) ||
            Declaration.WeakImport || Declaration.VariadicFixedCount ||
            Link == SourceRuntimeLinkNames.end() ||
            Link->second != "swift_willThrow")
          throw std::invalid_argument(
              "Unsupported Swift error-slot declaration");
        const auto Original = GlobalIdentifierAllocator.allocate(
            Identifier + "_original", "nd_error_runtime");
        OS << "extern void " << Original << "("
           << sourceParameterType(Signature.Parameters[0]) << ", "
           << sourceParameterType(Signature.Parameters[1])
           << ") __asm__(\"_swift_willThrow\") __attribute__((swiftcall));\n"
              "static inline void "
           << Identifier
           << "(void *context, void *error) {\n"
              "  void *slot = error;\n"
              "  "
           << Original
           << "(context, &slot);\n"
              "}\n";
        continue;
      }
      std::string Declarator = Identifier + "(";
      const auto Count =
          Declaration.VariadicFixedCount.value_or(Signature.Parameters.size());
      if (Count > Signature.Parameters.size())
        continue;
      for (size_t I = 0; I < Count; ++I) {
        if (I)
          Declarator += ", ";
        Declarator += sourceParameterType(Signature.Parameters[I], {},
                                          /*DeclarationOnly=*/true);
      }
      if (Declaration.VariadicFixedCount)
        Declarator += ", ...";
      else if (Signature.Parameters.empty())
        Declarator += "void";
      OS << "extern ";
      if (Declaration.WeakImport)
        OS << "__attribute__((weak_import)) ";
      OS << sourceConventionAttribute(Signature.Convention);
      const auto Link = SourceRuntimeLinkNames.find(Name);
      if (auto Effect = SourceCallTermination.find(Name);
          (Effect != SourceCallTermination.end() && Effect->second) ||
          (Link != SourceRuntimeLinkNames.end() &&
           NoReturnCallTargets.count(Name)))
        OS << "__attribute__((noreturn)) ";
      OS << declarationToC(Signature.ReturnType, Declarator + ")");
      if (Link == SourceRuntimeLinkNames.end())
        OS << LinkLabel;
      else if (Link->second != Identifier) {
        OS << " __asm__(\"";
        OS.write_escaped("_" + Link->second);
        OS << "\")";
      }
      OS << ";" << LinkComment << "\n";
    } else if (const auto Use = CallUses.find(Name);
               (Win64 || (Opts.TheArch == Arch::AArch64 &&
                          Opts.Format == BinaryFormat::COFF)) &&
               Use != CallUses.end() && Use->second.Win64WordPairCallsOnly) {
      OS << "extern unsigned __int128 ";
      if (Win64)
        OS << "__attribute__((swiftcall)) ";
      OS << Declared << "(uint64_t)" << LinkLabel << ";" << LinkComment << "\n";
    } else if (!ConflictingSourceNativeSignatures.count(Name) &&
               !ConflictingDebugExternSigs.count(Name) &&
               DebugExternSigs.count(Name)) {
      DeclareSyntheticThis(Identifier);
      // A C library routine is declared as its header declares it where the
      // declaration needs nothing else: a re-spelling from its types would
      // lose `const`, and conflict with the header a unit includes too.
      const FunctionSym &Library = DebugExternSigs[Name];
      if (Win64 && !ImportSlot && c_detail::hasOnlyWin64SymbolName(Library) &&
          !msvcMember(Identifier)) {
        const auto Use = CallUses.find(Name);
        if (Use != CallUses.end() && Use->second.IntegerCallsOnly) {
          DeclareWin64Call("uint64_t");
          continue;
        }
      }
      if (Opts.EmitIncludes && Library.PrototypeFromCLibrary &&
          Identifier == Name && Declared == Identifier && LinkLabel.empty() &&
          c_library::selfContainedDeclaration(Library.PrototypeDeclaration,
                                              Name))
        OS << "extern " << headerTypedefSpelling(Library.PrototypeDeclaration);
      else
        OS << debugExternPrototype(Library, Declared, Name,
                                   PairIntegerResults.count(Name) != 0)
           << LinkLabel;
      if (NoReturn)
        OS << " __attribute__((noreturn))";
      OS << ";" << LinkComment << "\n";
    } else if (!ConflictingSourceNativeSignatures.count(Name) &&
               SourceCalleeTypes.count(Name)) {
      OS << "extern " << declaredAs(SourceCalleeTypes.at(Name), Declared)
         << LinkLabel;
      if (NoReturn)
        OS << " __attribute__((noreturn))";
      OS << ";" << LinkComment << "\n";
    } else if (!ConflictingSourceNativeSignatures.count(Name) &&
               msvcMember(Identifier) &&
               !boundCallDeclares(Identifier, BoundTypes(Name))) {
      DeclareSyntheticThis(Identifier);
      OS << debugExternPrototype(FunctionSym{}, Identifier) << LinkLabel << ";"
         << LinkComment << "\n";
    } else if (!ConflictingSourceNativeSignatures.count(Name)) {
      // The calls print as many arguments (debugCallArgLimit).  Calls
      // through an i386 stdcall thunk and its slot (`_Validate@8`,
      // `__imp__Validate@8`) name one routine, which pops what both spell.
      const auto Sources = ExternalCallSources.find(Name);
      llvm::StringRef Symbol = Name;
      if (Sources != ExternalCallSources.end() && !Sources->second.empty()) {
        const llvm::StringRef First = *Sources->second.begin();
        const std::optional<unsigned> Pops =
            stdcallArgumentBytes(First, Opts.Format, Opts.TheArch);
        if (Sources->second.size() == 1 ||
            (Pops && llvm::all_of(Sources->second, [&](const auto &Source) {
               return stdcallArgumentBytes(Source, Opts.Format, Opts.TheArch) ==
                      Pops;
             })))
          Symbol = First;
      }
      // A routine no header declares takes the prototype the C library tables
      // give it; its calls convert their arguments to its parameter types.
      if (const libc::LibCPrototype *Prototype = prototypeForSymbol(Symbol)) {
        if (LinkLabel.empty() && !NoReturn) {
          c_library::writeExtern(OS, *Prototype, Declared, Opts.TheArch,
                                 Opts.Format);
          continue;
        }
        // Only the library declaration establishes the zero-argument
        // terminal failure call. An in-unit definition or an analyst's
        // binding may have different effects.
        if (Opts.Format == BinaryFormat::ELF && NoReturn &&
            Name == "__stack_chk_fail" && Symbol == Name &&
            Identifier == Name && !SegmentedMemoryTypes.empty())
          StackCheckHelper =
              GlobalIdentifierAllocator.allocate("neverd_check_stack_guard");
        OS << "extern "
           << c_library::declaration(*Prototype, Declared, Opts.TheArch,
                                     Opts.Format);
      } else {
        const std::string Register =
            "int" + std::to_string(pointerBytes(Opts.TheArch) * 8) + "_t";
        // A callee nothing declares returns its register whole.  An int
        // holds the result while the code reads at most an int of it; a
        // 64-bit pointer read through one would lose its upper half.
        const auto Read = CallUses.find(Name);
        const bool WholeRegister = Read != CallUses.end() &&
                                   Read->second.ResultBytes > sizeof(int32_t);
        const auto Floating = FloatingResults.find(Name);
        const auto Record = RegisterRecordResults.find(Name);
        const auto Bound = BoundTypes(Name);
        // A compiler runtime routine that returns a double word returns it
        // in the register pair (CompilerRuntimeDoubleWord.def): `__udivti3`'s
        // calls read RDX as its high half.
        const bool DoubleWord =
            PairIntegerResults.count(Name) ||
            libc::returnsDoubleWord(
                cNameOfSymbol(Symbol, Opts.Format, Opts.TheArch),
                pointerBytes(Opts.TheArch));
        // A callee whose callers read its two registers as records of two
        // integer members returns the pair, as one read as an integer of
        // both does: each call builds its own record from it. A record of
        // two narrow members is one C returns in the first register alone,
        // or through a pointer. The one record every caller reads stays the
        // callee's where C returns it in the pair as it is; a caller that
        // reads only the first register reads the low half of the pair.
        const auto Readings = RecordReadings.find(Name);
        const bool Pair = Record != RegisterRecordResults.end() &&
                          returnsRegisterPairs() &&
                          !OtherThanPair.count(Name) &&
                          ((Readings != RecordReadings.end() &&
                            Readings->second.size() > 1) ||
                           ReadAsOneRegister.count(Name) ||
                           !recordFillsRegisterPair(Record->second));
        if (Pair)
          RegisterPairCallees.insert(Name);
        const char *RegisterPair =
            pointerBytes(Opts.TheArch) == 8 ? "unsigned __int128" : "uint64_t";
        const std::string Return =
            Pair                                    ? RegisterPair
            : Record != RegisterRecordResults.end() ? typeToC(Record->second)
            : Floating != FloatingResults.end()     ? typeToC(Floating->second)
            : Bound                                 ? typeToC(Bound->Result)
            : DoubleWord                            ? RegisterPair
            : WholeRegister                         ? Register
                                                    : "int";
        // A stdcall routine pops the arguments its calls push: C compiled
        // from the output leaves them to it, where its parameters fill the
        // slots its decoration spells.
        const auto Known = knownArity(Symbol, Name);
        if (Win64 && !ImportSlot && !Known && Read != CallUses.end() &&
            Read->second.IntegerCallsOnly && !DoubleWord &&
            Floating == FloatingResults.end() &&
            Record == RegisterRecordResults.end()) {
          DeclareWin64Call(Return);
          continue;
        }
        const std::optional<unsigned> Pops = stdcallPops(Symbol, Name);
        const bool Stdcall = Known && Known->FpArgs == 0 &&
                             Known->IntArgs >= 0 && Pops &&
                             *Pops == static_cast<unsigned>(Known->IntArgs) *
                                          pointerBytes(Opts.TheArch);
        // The compiler knows a second return only by the declaration, and
        // keeps no value in a register across the call then.
        const bool ReturnsTwice =
            !ImportSlot && libc::isReturnsTwiceFunction(Symbol);
        const bool ECX = Read != CallUses.end() && Read->second.I386ECXArgument;
        OS << "extern " << (Stdcall ? "__attribute__((stdcall)) " : "")
           << (ECX ? llvm::StringRef(I386ECXConvention) : llvm::StringRef{})
           << (ReturnsTwice ? "__attribute__((returns_twice)) " : "") << Return
           << " " << Declared << "(";
        if (ECX)
          OS << "uint32_t";
        else if (const auto Signature = RegisterRecordSignatures.find(Name);
                 Signature != RegisterRecordSignatures.end()) {
          const auto Types =
              floatingCallTypes(Opts.TheArch, Opts.Format, Signature->second);
          if (!Types)
            throw std::runtime_error("A floating record call lost its ABI");
          if (Types->Parameters.empty())
            OS << "void";
          for (size_t I = 0; I < Types->Parameters.size(); ++I) {
            if (I)
              OS << ", ";
            OS << typeToC(Types->Parameters[I]);
          }
        } else if (Bound) {
          if (Bound->Parameters.empty())
            OS << "void";
          for (size_t I = 0; I < Bound->Parameters.size(); ++I) {
            if (I)
              OS << ", ";
            OS << typeToC(Bound->Parameters[I]);
          }
        } else if (auto Arity = Known;
                   Arity && Arity->FpArgs == 0 && Arity->IntArgs >= 0) {
          // Each argument fills one integer register: an int64_t on a 32-bit
          // target would take two, and the arguments after it would move.
          if (Arity->IntArgs == 0)
            OS << "void";
          else {
            for (int I = 0; I < Arity->IntArgs; ++I) {
              if (I)
                OS << ", ";
              OS << Register;
            }
          }
        }
        OS << ")";
      }
      OS << LinkLabel;
      if (NoReturn)
        OS << " __attribute__((noreturn))";
      OS << ";" << LinkComment << "\n";
    }
  }
  // The callers of a callee that read its register record another way than
  // most do are the ones that disagree: earlier readings win a tie. A callee
  // declared as the pair of registers (RegisterPairCallees) gives each call
  // the record it reads, so its callers agree.
  std::set<std::pair<va_t, std::string>> Listed;
  for (const auto &Each : Disagreeing)
    Listed.insert({Each.Entry, Each.Name});
  for (const auto &[Name, Readings] : RecordReadings) {
    if (Readings.size() < 2 || RegisterPairCallees.count(Name))
      continue;
    const auto Most = std::max_element(
        Readings.begin(), Readings.end(), [](const auto &A, const auto &B) {
          return A.Callers.size() < B.Callers.size();
        });
    for (const RecordReading &Reading : Readings) {
      if (&Reading == &*Most)
        continue;
      for (const HighFunc *Caller : Reading.Callers) {
        std::string Reason =
            "HighC external calls disagree on register return fields: " + Name +
            " returns " + Most->Spelling + " to " +
            std::to_string(Most->Callers.size()) + " of its callers and " +
            Reading.Spelling + " here";
        if (!Opts.RefusedDefinitions || Caller->Name.empty())
          throw std::runtime_error(Reason);
        // A definition can read two callees another way than most.
        if (Listed.insert({Caller->Entry, Caller->Name}).second)
          Disagreeing.push_back(
              {Caller->Entry, Caller->Name, std::move(Reason)});
      }
    }
  }
  if (!Disagreeing.empty())
    throw HighCDefinitionsRefused(std::move(Disagreeing));

  OpenCalls.finish(OS);
  if (!ExternFuncs.empty())
    OS << "\n";

  // An import slot the code reads as data is a pointer the loader fills with
  // the import's address, declared by the name it links as.  A slot a call
  // goes through as well is already the function pointer the call declares.
  ImportDataSlotNames.clear();
  ImportDataSlotTypes.clear();
  bool DeclaredDataSlot = false;
  for (va_t Slot : ImportDataSlotReads) {
    const std::string Symbol = importDataSlotIdentifier(Slot);
    if (Symbol.empty())
      continue;
    if (ImportSlotIdentifiers.count(Symbol))
      if (const auto Declared = ExternalFunctionIdentifiers.find(Symbol);
          Declared != ExternalFunctionIdentifiers.end()) {
        ImportDataSlotNames.emplace(Slot, Declared->second);
        continue;
      }
    const std::string Identifier =
        GlobalIdentifierAllocator.allocateVerbatim(Symbol);
    HighExpr Query;
    Query.Kind = ExprKind::Call;
    Query.CallAddr = Slot;
    Query.CallTarget = "indirect";
    Query.IsIndirectCall = true;
    const auto Callee = debugCallee(Query);
    const auto Function = Callee ? fixedCalleeFunctionType(*Callee) : nullptr;
    if (Function) {
      const auto Pointer = NdType::makePtr(Function);
      OS << "extern " << declarationToC(Pointer, Identifier);
      ImportDataSlotTypes.emplace(Slot, Pointer);
    } else {
      OS << "extern void *" << Identifier;
    }
    if (const auto Label = SlotLabel(Symbol); !Label.empty())
      OS << Label;
    else if (Identifier != Symbol)
      OS << " __asm__(\"" << symbolOfCName(Symbol, Opts.Format, Opts.TheArch)
         << "\")";
    OS << ";\n";
    ImportDataSlotNames.emplace(Slot, Identifier);
    DeclaredDataSlot = true;
  }
  if (DeclaredDataSlot)
    OS << "\n";
}

// A mutable callback table needs relocatable initial bytes for a local
// definition. Its initial targets are not a proof of the runtime callee.
static bool isCodeInitializer(const BinaryImage &Image, va_t At) {
  return Image.CodePtrRelocSlots.count(At) ||
         (Image.X86LinuxSites &&
          Image.X86LinuxSites->CallbackInitializers.count(At));
}

static bool isDataInitializer(const BinaryImage &Image, va_t At) {
  return Image.DataPtrRelocSlots.count(At) ||
         (Image.X86LinuxSites &&
          Image.X86LinuxSites->StringInitializers.count(At));
}

std::optional<std::string>
HighCWriter::localPrintFormat(const HighExpr &Call) const {
  if (!Opts.Image || Opts.Format != BinaryFormat::COFF ||
      Call.IntrinsicId != Intrinsic::None || Call.IsIndirectCall ||
      Call.SourceCalleeType || Call.SourceCallHint || !Call.CallAddr ||
      Call.Operands.empty() || !Call.Operands.front())
    return std::nullopt;
  const auto &Arg = *Call.Operands.front();
  const auto *Value = unwrapIntegerView(&Arg);
  if (!Value || Value->Kind != ExprKind::Const ||
      !isExactAddressProvenance(Value->ConstProvenance) || !Arg.Type ||
      Arg.Type->Size != Opts.Image->getPointerSize() ||
      userDeclaresCallee(callIdentifier(Call)) ||
      !med_calling_conv_detail::windowsPrintForwarder(*Opts.Image,
                                                      Call.CallAddr))
    return std::nullopt;
  return imageStringLiteral(Opts.Image, Value->ConstVal, /*AllowEmpty=*/true,
                            /*Narrow=*/true, SharedRelocations, &SymbolSizes);
}

void HighCWriter::collectImageObjects(const std::vector<HighFunc> &Funcs) {
  ImageObjects.clear();
  HasDeclaredObjects = false;
  UnbackedEscapes.clear();
  UnmappedRepeatedAccesses.clear();
  ImageBackings.clear();
  ImageBackingsOverlap = false;
  ImageObjectsByName.reset();
  ReachesImageBase = false;
  ReachedObjectExterns.clear();
  ImageBaseIdentifier.clear();
  OriginalMemoryBases.clear();
  OriginalMemoryObjects.clear();
  // The emitter's bindings are this image's. Another image builds its own.
  if (SharedDataSymbolBindings) {
    DataSymbolBindings = SharedDataSymbolBindings;
  } else {
    OwnedDataSymbolBindings = Opts.Image
                                  ? collectDataSymbolBindings(*Opts.Image)
                                  : std::map<va_t, DataSymbolBinding>{};
    DataSymbolBindings = &OwnedDataSymbolBindings;
  }
  UsedDataBindings.clear();
  ExternalDataNames.clear();
  TextLabels.clear();
  ImportDataSlotReads.clear();
  FunctionAddressNames.clear();
  FunctionAddressAliases.clear();
  AddressTakenFunctions.clear();
  AddressTakenDefinitions.clear();
  // Resolve throw operands before computing the extent of escaping pointers.
  // A rebuilt ThrowInfo does not expose its original PE section.
  collectMsvcExceptionReferences(Funcs);
  if (!Opts.Image)
    return;
  DefinesImageStretches = false;
  if (Opts.TheArch == Arch::AArch64 && Opts.AllowMappedImageReferences) {
    HighExprSet Seen;
    std::function<void(const HighExpr &)> Look = [&](const HighExpr &E) {
      if (DefinesImageStretches || !Seen.insert(&E).second)
        return;
      DefinesImageStretches =
          E.Kind == ExprKind::Call &&
          (isAArch64AddressMemoryIntrinsic(E.IntrinsicId) ||
           isAArch64WritebackMemoryIntrinsic(E.IntrinsicId));
      E.forEachChildExpr([&](const ExprPtr &Child) { Look(*Child); });
    };
    for (const HighFunc &Func : Funcs)
      walkStmts(Func.Body, [&](const HighStmt &S) {
        forEachExpr(S, [&](const ExprPtr &E) {
          if (E)
            Look(*E);
        });
      });
  }
  // A selected parent need not include the destructor that names its
  // counter. Register that access before choosing shared image storage.
  Win32CxxBodies.clear();
  // A plain function view exposes the physical frame slots and the
  // explicit handler entries. A whole C program needs the transfers too.
  if ((Opts.StructuredExceptionSyntax || Opts.WholeProgram) &&
      Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF &&
      EmitFunctionWrapper && Opts.PrecallMemory == Win64PrecallMemory::None)
    for (const auto &F : Funcs) {
      if (!F.ExceptionMetadata || !F.ExceptionMetadata->Cxx ||
          F.SourceTypeHint || F.IsVariadic || F.Params.size() > 1 ||
          F.ReturnsNoValue || F.DoesNotReturn || debugFunction(F) ||
          sourceBodyOrigin(F) || userDeclaresCallee(functionIdentifier(F)))
        continue;
      const auto Syntax = Opts.StructuredExceptionSyntax
                              ? c_stub::Win32CxxSyntax::Cxx
                              : c_stub::Win32CxxSyntax::C;
      if (auto Body = c_stub::win32CxxBody(*Opts.Image, F.Entry,
                                           F.Params.size(), Syntax)) {
        if (Body->Word)
          noteImageObject(Body->Word, NdType::makeInt(4, false), true, true);
        Win32CxxBodies.emplace(&F, std::move(*Body));
      }
    }
  /// An image load an expression is, through integer views and the locals
  /// assigned one: its address and the bytes it reads.
  struct ImageLoad {
    va_t Addr;
    uint16_t Bytes;
  };
  VarKeyMap<ImageLoad> ImageLoadVars;
  auto imageLoad = [&](const HighExpr &E) -> std::optional<ImageLoad> {
    const HighExpr *Inner = unwrapIntegerView(&E);
    if (!Inner)
      return std::nullopt;
    if (Inner->Kind == ExprKind::Load &&
        Inner->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        Inner->MemoryOrdering == NdMemoryOrdering::None &&
        !Inner->Operands.empty() && Inner->Operands[0])
      if (const auto VA = constAddress(*Inner->Operands[0]))
        return ImageLoad{
            *VA, static_cast<uint16_t>(Inner->Type ? Inner->Type->Size : 0)};
    if (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi) {
      if (auto It = ImageLoadVars.find(varKey(Inner->Var));
          It != ImageLoadVars.end())
        return It->second;
    }
    return std::nullopt;
  };
  auto imageLoadVA = [&](const HighExpr &E) -> std::optional<va_t> {
    if (const auto Load = imageLoad(E))
      return Load->Addr;
    return std::nullopt;
  };
  auto ReadImageLoads = [&](const HighFunc &Func) {
    // SSA variable identities are local to the function being emitted.
    ImageLoadVars.clear();
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
        return;
      if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
        return;
      if (auto Load = imageLoad(*S.Val))
        ImageLoadVars[varKey(S.Dst->Var)] = *Load;
    });
  };
  // Symbols size the objects; the largest one at an address is the object.
  ReadsSharedDataObjects = SharedDataObjects != nullptr;
  if (!ReadsSharedDataObjects)
    OwnDataObjects = collectImageDataObjects(*Opts.Image);
  // The function the walk reads, and the statement in it.
  const HighFunc *Reading = nullptr;
  const HighStmt *ReadingStmt = nullptr;
  // Where each statement of the function being read sits: the list holding
  // it, its index there, and the statement holding that list.
  struct StmtPlace {
    const std::vector<HighStmt> *List = nullptr;
    size_t Index = 0;
    const HighStmt *Parent = nullptr;
  };
  std::unordered_map<const HighStmt *, StmtPlace> Places;
  // The statements a goto enters, or that hold one it enters: control
  // reaches them without passing what comes before them in their list.
  std::unordered_set<const HighStmt *> Entered;
  // The assignment of each register and temporary that the function assigns
  // once and never takes the address of.
  std::map<VarKey, const HighStmt *> SingleDefinitions;
  const HighFunc *DefinitionsOf = nullptr;
  // Read once the walk asks about a variable of the function.  Exception
  // dispatch enters handlers and landing pads at addresses no goto names, so
  // a function with any assigns nothing this reads.
  auto ReadDefinitions = [&] {
    if (DefinitionsOf == Reading)
      return;
    DefinitionsOf = Reading;
    Places.clear();
    Entered.clear();
    SingleDefinitions.clear();
    if (!Reading || Reading->ExceptionMetadata)
      return;
    std::set<va_t> Targets;
    bool Dispatched = false;
    walkStmts(Reading->Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Goto)
        Targets.insert(S.GotoTarget);
      Targets.insert(S.CxxContinuationReturnTargets.begin(),
                     S.CxxContinuationReturnTargets.end());
      Dispatched |= !S.EHClauses.empty();
    });
    if (Dispatched)
      return;
    std::map<VarKey, unsigned> Assignments;
    std::set<VarKey> AddressTaken;
    HighExprSet Seen;
    std::function<void(const HighExpr &)> NoteAddresses =
        [&](const HighExpr &E) {
          if (!Seen.insert(&E).second)
            return;
          if (E.Kind == ExprKind::Addr && !E.Operands.empty() &&
              E.Operands[0] &&
              (E.Operands[0]->Kind == ExprKind::Var ||
               E.Operands[0]->Kind == ExprKind::Phi))
            AddressTaken.insert(varKey(E.Operands[0]->Var));
          E.forEachChildExpr([&](const ExprPtr &Child) {
            if (Child)
              NoteAddresses(*Child);
          });
        };
    std::function<bool(const std::vector<HighStmt> &, const HighStmt *)> Place =
        [&](const std::vector<HighStmt> &List, const HighStmt *Parent) {
          bool Holds = false;
          for (size_t I = 0; I < List.size(); ++I) {
            const HighStmt &S = List[I];
            Places[&S] = {&List, I, Parent};
            bool In = S.Addr && Targets.count(S.Addr);
            In |= Place(S.Body, &S);
            In |= Place(S.ElseBody, &S);
            for (const SwitchCase &Case : S.Cases)
              In |= Place(Case.Body, &S);
            In |= Place(S.DefaultBody, &S);
            for (const std::vector<HighStmt> &Body : S.EHClauseBodies)
              In |= Place(Body, &S);
            if (In)
              Entered.insert(&S);
            Holds |= In;
            if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
                (S.Dst->Kind == ExprKind::Var ||
                 S.Dst->Kind == ExprKind::Phi)) {
              const VarKey Key = varKey(S.Dst->Var);
              if (++Assignments[Key] == 1 && (S.Dst->Var.Kind == MedVar::Reg ||
                                              S.Dst->Var.Kind == MedVar::Temp))
                SingleDefinitions[Key] = &S;
              else
                SingleDefinitions.erase(Key);
            }
            forEachExprAndFilter(S, [&](const ExprPtr &E) {
              if (E)
                NoteAddresses(*E);
            });
          }
          return Holds;
        };
    Place(Reading->Body, nullptr);
    for (const VarKey &Key : AddressTaken)
      SingleDefinitions.erase(Key);
  };
  // Whether \p Def runs before \p Use on every path that reaches it: it
  // comes first in a list that holds \p Use, and no goto enters between.
  auto Dominates = [&](const HighStmt &Def, const HighStmt &Use) {
    const auto Defined = Places.find(&Def);
    if (Defined == Places.end())
      return false;
    for (const HighStmt *At = &Use; At;) {
      const auto Place = Places.find(At);
      if (Place == Places.end())
        return false;
      if (Place->second.List == Defined->second.List) {
        if (Place->second.Index <= Defined->second.Index)
          return false;
        for (size_t I = Defined->second.Index + 1; I <= Place->second.Index;
             ++I)
          if (Entered.count(&(*Place->second.List)[I]))
            return false;
        return true;
      }
      At = Place->second.Parent;
    }
    return false;
  };
  // The largest unsigned value an integer expression takes at its width,
  // where its form proves one: a constant, a load's width, a mask, an
  // unsigned quotient or remainder, an extension or truncation of a value
  // whose sign is known, the sums, scales and shifts of those that cannot
  // wrap, and a register or temporary its one assignment before the
  // statement \p At gives.  Any other form proves nothing.
  const auto Ones = [](uint64_t Bytes) -> std::optional<uint64_t> {
    if (!Bytes || Bytes > 8)
      return std::nullopt;
    return Bytes == 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * Bytes)) - 1;
  };
  // Whether \p Value, as a \p Bytes-wide integer, is non-negative.
  const auto Nonnegative = [](uint64_t Value, uint64_t Bytes) {
    return Bytes && Bytes <= 8 && Value < (uint64_t{1} << (8 * Bytes - 1));
  };
  // \p Value, the largest a value of type \p From takes, once the value is
  // converted to \p Bytes: a narrowing keeps its low bytes, and a widening
  // keeps an unsigned or non-negative value.
  const auto Converted = [&](std::optional<uint64_t> Value, const TypeRef &From,
                             uint64_t Bytes) -> std::optional<uint64_t> {
    if (!Value || !From)
      return std::nullopt;
    if (From->Size > Bytes) {
      const auto Top = Ones(Bytes);
      if (!Top)
        return std::nullopt;
      return std::min(*Value, *Top);
    }
    if (From->Size == Bytes || From->Kind == NdTypeKind::Ptr ||
        (From->Kind == NdTypeKind::Int && !From->IsSigned) ||
        Nonnegative(*Value, From->Size))
      return Value;
    return std::nullopt;
  };
  std::function<std::optional<uint64_t>(const HighExpr &, const HighStmt *,
                                        unsigned)>
      Maximum = [&](const HighExpr &E, const HighStmt *At,
                    unsigned Depth) -> std::optional<uint64_t> {
    if (Depth > limits::kMaxIntegerViewUnwrapDepth || !E.Type)
      return std::nullopt;
    const uint64_t Width = E.Type->Size;
    // An operand's largest value as this expression's width reads it.
    const auto Of = [&](const HighExpr *Operand) -> std::optional<uint64_t> {
      if (!Operand || !Operand->Type)
        return std::nullopt;
      return Converted(Maximum(*Operand, At, Depth + 1), Operand->Type, Width);
    };
    const auto Within = [&](uint64_t Value) -> std::optional<uint64_t> {
      const auto Top = Ones(Width);
      if (!Top || Value > *Top)
        return std::nullopt;
      return Value;
    };
    const auto Operand = [&](size_t I) -> const HighExpr * {
      return I < E.Operands.size() ? E.Operands[I].get() : nullptr;
    };
    switch (E.Kind) {
    case ExprKind::Const:
      if (!Nonnegative(E.ConstVal, Width))
        return std::nullopt;
      return E.ConstVal;
    case ExprKind::Var:
    case ExprKind::Phi: {
      if (!At || (E.Var.Kind != MedVar::Reg && E.Var.Kind != MedVar::Temp))
        return std::nullopt;
      ReadDefinitions();
      const auto Definition = SingleDefinitions.find(varKey(E.Var));
      if (Definition == SingleDefinitions.end())
        return std::nullopt;
      const HighStmt &Def = *Definition->second;
      if (!Def.Dst->Type || !Def.Val->Type || Def.Dst->Type->Size != Width ||
          Def.Val->Type->Size != Width || !Dominates(Def, *At))
        return std::nullopt;
      const auto Value = Maximum(*Def.Val, &Def, Depth + 1);
      return Value ? Within(*Value) : std::nullopt;
    }
    case ExprKind::Load:
      if (E.Type->Kind != NdTypeKind::Int && E.Type->Kind != NdTypeKind::Ptr)
        return std::nullopt;
      return Ones(Width);
    case ExprKind::Cast:
    case ExprKind::BitCast: {
      const HighExpr *From = Operand(0);
      if (!From || !From->Type ||
          (From->Type->Kind != NdTypeKind::Int &&
           From->Type->Kind != NdTypeKind::Ptr) ||
          (E.Type->Kind != NdTypeKind::Int && E.Type->Kind != NdTypeKind::Ptr))
        return std::nullopt;
      return Of(From);
    }
    case ExprKind::UnaryOp: {
      const HighExpr *From = Operand(0);
      if (!From || !From->Type)
        return std::nullopt;
      const auto Value = Maximum(*From, At, Depth + 1);
      if (E.Op == NdOp::INT_ZEXT)
        return Value ? Value : Ones(From->Type->Size);
      if (E.Op == NdOp::INT_SEXT && Value &&
          Nonnegative(*Value, From->Type->Size))
        return Value;
      return std::nullopt;
    }
    case ExprKind::BinOp: {
      const HighExpr *Left = Operand(0);
      const HighExpr *Right = Operand(1);
      if (!Left || !Right)
        return std::nullopt;
      const auto RightConst = [&]() -> std::optional<uint64_t> {
        if (Right->Kind != ExprKind::Const)
          return std::nullopt;
        return Right->ConstVal;
      };
      switch (E.Op) {
      case NdOp::INT_AND: {
        const auto L = Of(Left);
        const auto R = Of(Right);
        if (L && R)
          return std::min(*L, *R);
        return L ? L : R;
      }
      case NdOp::INT_ADD: {
        const auto L = Of(Left);
        const auto R = Of(Right);
        if (!L || !R || *L > ~uint64_t{0} - *R)
          return std::nullopt;
        return Within(*L + *R);
      }
      case NdOp::INT_MULT: {
        const auto L = Of(Left);
        const auto R = Of(Right);
        if (!L || !R || (*R && *L > ~uint64_t{0} / *R))
          return std::nullopt;
        return Within(*L * *R);
      }
      case NdOp::INT_LEFT: {
        const auto L = Of(Left);
        const auto Shift = RightConst();
        if (!L || !Shift || *Shift >= 64 || (*L >> (63 - *Shift)) > 1)
          return std::nullopt;
        return Within(*L << *Shift);
      }
      case NdOp::INT_RIGHT: {
        auto L = Of(Left);
        if (!L)
          L = Ones(Width);
        const auto Shift = RightConst();
        if (!L)
          return std::nullopt;
        return Shift && *Shift < 64 ? *L >> *Shift : *L;
      }
      case NdOp::INT_REM:
        if (const auto Divisor = RightConst(); Divisor && *Divisor) {
          const auto L = Of(Left);
          return L ? std::min(*L, *Divisor - 1) : *Divisor - 1;
        }
        return std::nullopt;
      case NdOp::INT_DIV:
        if (const auto Divisor = RightConst(); Divisor && *Divisor) {
          auto L = Of(Left);
          if (!L)
            L = Ones(Width);
          if (!L)
            return std::nullopt;
          return *L / *Divisor;
        }
        return std::nullopt;
      case NdOp::SUBBYTES:
        if (const auto Offset = RightConst(); Offset && *Offset == 0) {
          const auto Top = Ones(Width);
          const auto L = Maximum(*Left, At, Depth + 1);
          if (!Top)
            return std::nullopt;
          return L ? std::min(*L, *Top) : *Top;
        }
        return std::nullopt;
      default:
        return std::nullopt;
      }
    }
    default:
      return std::nullopt;
    }
  };
  // The bytes from \p Base that an access of \p Bytes at \p Address
  // reaches, in whole accesses, when every term of the sum but \p Base
  // proves its range at the statement \p At.
  const unsigned AddressBytes = pointerBytes(Opts.TheArch);
  auto ProvenReach = [&](const HighExpr &Address, va_t Base, uint64_t Bytes,
                         const HighStmt *At) -> std::optional<uint64_t> {
    if (!Bytes || Bytes > (~uint64_t{0} >> 2))
      return std::nullopt;
    uint64_t Offset = 0;
    bool SawBase = false;
    std::function<bool(const HighExpr &, unsigned)> Terms =
        [&](const HighExpr &E, unsigned Depth) {
          if (Depth > limits::kMaxIntegerViewUnwrapDepth)
            return false;
          if (E.Kind == ExprKind::BinOp && E.Op == NdOp::INT_ADD &&
              E.Operands.size() == 2 && E.Operands[0] && E.Operands[1])
            return Terms(*E.Operands[0], Depth + 1) &&
                   Terms(*E.Operands[1], Depth + 1);
          // A view of the whole sum at its own width.
          if ((E.Kind == ExprKind::Cast || E.Kind == ExprKind::BitCast) &&
              E.Type && E.Operands.size() == 1 && E.Operands[0] &&
              E.Operands[0]->Type && E.Operands[0]->Type->Size == E.Type->Size)
            return Terms(*E.Operands[0], Depth + 1);
          if (!SawBase && E.Kind == ExprKind::Const && E.ConstVal == Base) {
            SawBase = true;
            return true;
          }
          const auto Value = Maximum(E, At, 0);
          const uint64_t Width = E.Type ? E.Type->Size : 0;
          if (!Value ||
              (Width != AddressBytes && !Nonnegative(*Value, Width)) ||
              *Value > (~uint64_t{0} >> 2) - Offset)
            return false;
          Offset += *Value;
          return true;
        };
    if (!Terms(Address, 0) || !SawBase)
      return std::nullopt;
    return (Offset + Bytes + Bytes - 1) / Bytes * Bytes;
  };
  // Whether a symbol sizes the object holding \p Addr, or a data symbol
  // begins \p Object, the stretch indexedObjectAt() gives \p Addr.
  auto SymbolBounds = [&](va_t Addr, const std::pair<va_t, uint64_t> &Object) {
    if (sizedObjectAt(Addr))
      return true;
    const auto &Starts = dataObjects().DataSymbolStarts;
    if (std::binary_search(Starts.begin(), Starts.end(), Object.first))
      return true;
    return Dbg && Dbg->dataSymbolsAround(Addr).first == Object.first;
  };
  // A table read or written at offsets whose range the code proves, in a
  // stretch no symbol bounds.  It is declared once the walk has shown what
  // else reaches that stretch.
  struct BoundedAccess {
    va_t Table;
    std::pair<va_t, uint64_t> Stretch;
    uint64_t Reach;
    TypeRef Access;
    bool Written;
  };
  std::vector<BoundedAccess> BoundedAccesses;
  // The stretches the code reaches whole.
  std::set<va_t> WholeStretches;
  // The code reaches all of an object through an address that varies or
  // points into it: the object is declared whole, as bytes.  Where no symbol
  // bounds it, the bytes from \p Addr that the access at \p Address
  // provably reaches may be all it declares (BoundedAccesses).
  auto NoteWhole = [&](va_t Addr, const TypeRef &Access, bool Written,
                       const HighExpr *Address = nullptr,
                       uint16_t Alignment = 0) {
    const auto Object = indexedObjectAt(Addr);
    if (!Object)
      return false;
    if (Address && Access && Addr - Object->first < Object->second &&
        !SymbolBounds(Addr, *Object))
      if (const auto Reach =
              ProvenReach(*Address, Addr, Access->Size, ReadingStmt);
          Reach && *Reach <= Object->second - (Addr - Object->first)) {
        BoundedAccesses.push_back({Addr, *Object, *Reach, Access, Written});
        return true;
      }
    WholeStretches.insert(Object->first);
    noteImageObject(Object->first, Access, Written, Access != nullptr);
    ImageObject &Obj = ImageObjects[Object->first];
    Obj.IndexedBytes = std::max(Obj.IndexedBytes, Object->second);
    Obj.AlignedBytes = std::max(Obj.AlignedBytes, Alignment);
    return true;
  };
  // A cursor can keep its image base outside the expression that reads it:
  // `p = &table; while (...) { use(*p); p += stride; }`. Follow storage
  // dependencies through every assignment, including backedges. This is a
  // may-reach observation, not a constant-value or dominance proof. Each
  // expression and variable is visited once per dependency-state combination.
  struct CursorStorageRoot {
    va_t Address;
    bool Written;
    // A stationary pointer reaches the observed bytes only. Zero denotes
    // a moving cursor. A retained register-offset operation or patchable
    // load needs the containing object's alignment at its access width.
    uint16_t Bytes;
    bool Retained;
    bool Atomic;
  };
  struct CursorAccess {
    va_t Start;
    va_t Address;
    uint64_t Bytes;
    bool Written;
  };
  // A comparison of a cursor with the address constant that is its operand
  // \p Side, and the address constants \p Starts that are all the cursor
  // starts at: constants alone move it from them. \p Shared holds those of
  // these constants that another operation takes too.
  struct CursorBound {
    const HighExpr *Comparison;
    unsigned Side;
    llvm::SmallVector<const HighExpr *, 2> Starts;
    llvm::SmallVector<const HighExpr *, 1> Shared;
  };
  // A kernel linker may combine anonymous narrow literals with writable
  // data. Read only a complete, unpatched string in its RO_DATA prefix.
  // The caller proves a text consumer; a printable prefix is not evidence.
  const auto *KernelImage = Opts.Image->AArch64LinuxKernel.get();
  const auto KernelTextAt = [&](va_t Addr) -> llvm::ArrayRef<uint8_t> {
    const auto Limit =
        std::min<uint64_t>(linux_arm64::constantDataBytes(*KernelImage, Addr),
                           limits::kMaxStringScanLen);
    if (!Limit)
      return {};
    const uint8_t *Text = Opts.Image->readVA(Addr, Limit);
    if (!Text)
      return {};
    const auto *Zero = std::find(Text, Text + Limit, 0);
    if (Zero == Text + Limit)
      return {};
    const uint64_t N = Zero - Text + 1;
    if (Opts.Image->hasBytePatchIn(Addr, N) ||
        overlapsRuntimeCallablePointerSlot(*Opts.Image, Addr, N,
                                           SharedRelocations) ||
        hasRelocationProvenanceIn(*Opts.Image, Addr >= 7 ? Addr - 7 : 0,
                                  Addr + N, SharedRelocations))
      return {};
    return {Text, N};
  };
  const auto KernelText = [&](const HighExpr &E) -> llvm::ArrayRef<uint8_t> {
    if (!KernelImage || !isImageCursorBase(E) || !E.Type ||
        E.Type->Size != Opts.Image->getPointerSize())
      return {};
    return KernelTextAt(E.ConstVal);
  };
  // What one function's cursors say: the image storage they start in, and
  // the comparisons that may bound their walks (WalkAddresses).
  struct CursorStorageFacts {
    llvm::SmallVector<CursorStorageRoot, 4> Roots;
    llvm::SmallVector<CursorAccess, 2> Displaced;
    // The widest access at an address that is no constant, or the strictest
    // alignment such an address is tested for.
    uint64_t Width = 1;
    llvm::SmallVector<CursorBound, 2> Bounds;
    llvm::SmallVector<const HighExpr *, 2> Text;
    llvm::SmallVector<const HighExpr *, 1> Compared;
    llvm::SmallVector<const HighExpr *, 1> CallArguments;
  };
  auto ReadCursorStorage = [&](const HighFunc &Func) {
    CursorStorageFacts Facts;
    auto &Roots = Facts.Roots;
    if (Func.AArch64SVEContextRestore)
      return Facts;
    enum class Purpose : uint8_t {
      Cursor,
      RetainedAccess,
      Atomic,
      Identity,
      CallArgument,
      DisplacementOnly
    };
    struct Use {
      const HighExpr *Expr;
      bool Moved = false;
      bool Written = false;
      bool Indirect = false;
      uint16_t Bytes = 0;
      Purpose Reason = Purpose::Cursor;
    };
    // An address can be selected on two paths and dereferenced at the
    // join without ever becoming an indexed address. Carry the actual
    // integer access width through the same address-preserving edges.
    const auto ScalarBytes = [](const HighExpr *Value) -> uint16_t {
      if (!Value || !Value->Type)
        return 0;
      const auto &Ty = *Value->Type;
      if ((Ty.Kind != NdTypeKind::Int && Ty.Kind != NdTypeKind::Ptr) ||
          Ty.Size > 8 || !llvm::isPowerOf2_32(Ty.Size))
        return 0;
      return Ty.Size;
    };
    // A floating or vector access can join adjacent objects, but its
    // width does not license an integer view of a stationary address.
    const auto MemoryUse = [&](const HighExpr *Addr, const HighExpr *Value,
                               bool Written) {
      Use U{Addr, false, Written};
      if (Value && Value->Type) {
        U.Bytes = Value->Type->Size;
        if (U.Bytes && !ScalarBytes(Value))
          U.Reason = Purpose::DisplacementOnly;
      }
      return U;
    };
    VarKeyMap<llvm::SmallVector<const HighExpr *, 2>> Definitions;
    // Variables something other than a whole assignment may write: a
    // narrower or a member's assignment, an operation's further outputs,
    // and whatever holds their address.
    VarKeySet WrittenOtherwise;
    // Comparisons with an address constant.
    llvm::SmallVector<const HighExpr *, 4> Comparisons;
    llvm::SmallVector<const HighExpr *, 16> Expressions;
    llvm::SmallVector<Use, 16> Pending;
    const unsigned PointerBytes = Opts.Image->getPointerSize();
    const auto NoteVariables = [&](const HighExpr &Within) {
      llvm::SmallVector<const HighExpr *, 4> Work{&Within};
      while (!Work.empty()) {
        const HighExpr *At = Work.pop_back_val();
        if (At->Kind == ExprKind::Var || At->Kind == ExprKind::Phi)
          WrittenOtherwise.insert(varKey(At->Var));
        At->forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            Work.push_back(Child.get());
        });
      }
    };
    const auto Widen = [&](const HighExpr &Address, uint64_t Bytes) {
      if (Address.Kind != ExprKind::Const)
        Facts.Width = std::max(Facts.Width, Bytes);
    };
    walkStmts(Func.Body, [&](const HighStmt &S) {
      const bool WholeVariable =
          S.Kind == StmtKind::Assign && S.Dst && S.Val && S.Dst->Type &&
          S.Dst->Type->Size == PointerBytes &&
          (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi);
      if (WholeVariable)
        Definitions[varKey(S.Dst->Var)].push_back(S.Val.get());
      else if (S.Kind == StmtKind::Assign && S.Dst)
        NoteVariables(*S.Dst);
      if (S.Kind == StmtKind::Store && S.StoreAddr &&
          S.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        const auto U = MemoryUse(S.StoreAddr.get(), S.StoreVal.get(), true);
        Widen(*S.StoreAddr, U.Bytes);
        Pending.push_back(U);
      }
      forEachExprAndFilter(S, [&](const ExprPtr &E) {
        if (E)
          Expressions.push_back(E.get());
      });
    });
    // An AArch64 register-offset operation can use an image constant as
    // its base directly, even in a function with no intermediate copies.
    if (Definitions.empty() && Opts.TheArch != Arch::AArch64)
      return Facts;
    llvm::SmallVector<const HighExpr *, 4> TextUses;
    llvm::SmallVector<std::pair<VarKey, uint64_t>, 2> StackText;
    const auto NoteTextArguments = [&](const HighExpr &E) {
      if (!KernelImage || E.IntrinsicId != Intrinsic::None ||
          E.IsIndirectCall || E.SourceCallHint)
        return;
      const auto &ABIs = KernelImage->RoutineABIs;
      const auto It = ABIs.find(E.CallAddr);
      if (It == ABIs.end())
        return;
      // arch_efi_call_virt and ___ratelimit pass a member or caller name,
      // not a printf format. Do not project surrounding anonymous rodata
      // (potentially the rest of a linked kernel) as one C array.
      const bool PlainName =
          It->second == AArch64LinuxRoutineABI::EFIRuntimeWrapper ||
          It->second == AArch64LinuxRoutineABI::RateLimit;
      const unsigned Fixed =
          PlainName ? 2 : aarch64LinuxFormatPrefix(It->second);
      if (!Fixed || E.Operands.size() < Fixed || !E.Operands[Fixed - 1] ||
          Opts.Image->functionHasBytePatch(E.CallAddr))
        return;
      const auto *Format = E.Operands[Fixed - 1].get();
      TextUses.push_back(Format);
      if (PlainName || E.Operands.size() == Fixed)
        return;
      const auto Bytes = KernelText(*Format);
      if (!llvm::is_contained(Bytes, 's'))
        return;
      llvm::SmallVector<uint16_t, 32> Units(Bytes.begin(), Bytes.end() - 1);
      const auto Args = linuxPrintfArgumentTypes(Units);
      if (!Args || Args->size() != E.Operands.size() - Fixed)
        return;
      for (size_t I = 0; I < Args->size(); ++I) {
        const auto &Type = (*Args)[I];
        if (Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
            Type->Pointee->Kind == NdTypeKind::Int &&
            Type->Pointee->Size == 1 && E.Operands[Fixed + I]) {
          const auto &Arg = E.Operands[Fixed + I];
          TextUses.push_back(Arg.get());
          if (Fixed + I >= 8 && Arg->Kind == ExprKind::Var)
            StackText.emplace_back(varKey(Arg->Var), (Fixed + I - 8) * 8);
        }
      }
    };
    HighExprSet Inspected;
    while (!Expressions.empty()) {
      const HighExpr *E = Expressions.pop_back_val();
      if (!Inspected.insert(E).second)
        continue;
      if (E->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        if (E->Kind == ExprKind::Load || E->Kind == ExprKind::Store ||
            (Opts.TheArch == Arch::AArch64 && isAtomicReadModifyWrite(*E))) {
          // The direct RMW case already owns its named scalar below.
          const bool Atomic = E->Kind == ExprKind::BinOp;
          if (!E->Operands.empty() && E->Operands[0] &&
              !(Atomic && isImageCursorBase(*E->Operands[0]))) {
            const HighExpr *Value = nullptr;
            if (E->Kind == ExprKind::Load || Atomic)
              Value = E;
            else if (E->Kind == ExprKind::Store && E->Operands.size() > 1)
              Value = E->Operands[1].get();
            auto U = MemoryUse(E->Operands[0].get(), Value,
                               E->Kind != ExprKind::Load);
            if (Atomic && U.Bytes && U.Reason == Purpose::Cursor)
              U.Reason = Purpose::Atomic;
            Widen(*E->Operands[0], U.Bytes);
            Pending.push_back(U);
          }
        } else if (E->Kind == ExprKind::Call &&
                   E->IntrinsicId == Intrinsic::RequireAligned) {
          if (E->Operands.size() >= 2 && E->Operands[0] && E->Operands[1] &&
              E->Operands[1]->Kind == ExprKind::Const)
            Widen(*E->Operands[0], E->Operands[1]->ConstVal);
        } else if (E->Kind == ExprKind::Call && Opts.TheArch == Arch::AArch64) {
          NoteTextArguments(*E);
          // A pointer may be hoisted out of a loop and passed through
          // several whole-word copies. Follow only the value reaching an
          // actual call, never an intrinsic's index or an arithmetic input.
          if (KernelImage && E->IntrinsicId == Intrinsic::None)
            for (const auto &Arg : E->Operands)
              if (Arg && Arg->Type && Arg->Type->Size == PointerBytes &&
                  (Arg->Kind != ExprKind::Const || isImageCursorBase(*Arg)))
                Pending.push_back(
                    {Arg.get(), false, false, false, 0, Purpose::CallArgument});
          // The alternative executes LDAR or LDAPR through the address,
          // even if the ordinary load of the same slot is unaligned-safe.
          if (E->IntrinsicId == Intrinsic::A64_LinuxAlternativeLoad &&
              E->Operands.size() == 4 && E->Operands[0])
            if (const auto Width = ScalarBytes(E))
              Pending.push_back({E->Operands[0].get(), false, false, false,
                                 Width, Purpose::RetainedAccess});
          // Either unscaled full-width word can carry a table address
          // (visitOriginalMemoryPointerInputs). This tracks storage only:
          // the retained instruction still owns address evaluation.
          if (isAArch64AddressMemoryIntrinsic(E->IntrinsicId) &&
              aarch64AddressMemoryHighShapeIsValid(*E)) {
            const auto Instruction = *aarch64AddressMemoryInstruction(
                E->Operands[kAddressMemoryWordOperand]->ConstVal);
            if (Instruction.hasRegisterIndex() && !Instruction.stackBase() &&
                !OriginalMemoryBases.count({&Func, E})) {
              const auto Track = [&](unsigned Operand) {
                Pending.push_back(
                    {E->Operands[Operand].get(), false, !Instruction.isLoad(),
                     false, static_cast<uint16_t>(Instruction.accessBytes()),
                     Purpose::RetainedAccess});
              };
              Track(kAddressMemoryBaseOperand);
              if (Instruction.usesFullWidthIndex() && !Instruction.indexShift())
                Track(kAddressMemoryIndexOperand);
            }
          }
          // A retry loop may reuse a stationary image address or displace
          // a per-CPU base. STXR returns a status, not the stored width.
          // HighIR omits the intrinsic ID from the operand list.
          if (const auto Roles = intrinsicMemoryAccessRoles(E->IntrinsicId);
              Roles && E->IntrinsicId != Intrinsic::A64_LinuxAlternativeLoad &&
              E->Operands.size() + 1 == Roles->NumInputs)
            if (const auto &Address = E->Operands[Roles->Address - 1]) {
              const auto &Size = E->Operands[Roles->AccessSize - 1];
              if (Size && Size->Kind == ExprKind::Const &&
                  Size->ConstVal <= kMaxAtomicAccessBytes &&
                  llvm::isPowerOf2_64(Size->ConstVal))
                Pending.push_back(
                    {Address.get(), false, Roles->StoredValue != 0, false,
                     static_cast<uint16_t>(Size->ConstVal), Purpose::Atomic});
              Widen(*Address, limits::kMaxEmbeddedDataAlignment);
            }
        }
      }
      for (const MedVar &Output : E->IntrinsicOutputs)
        WrittenOtherwise.insert(varKey(Output));
      if (E->Kind == ExprKind::Addr)
        NoteVariables(*E);
      if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2 &&
          E->Operands[0] && E->Operands[1] &&
          (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL ||
           E->Op == NdOp::INT_LESS || E->Op == NdOp::INT_LESSEQUAL)) {
        if (isImageCursorBase(*E->Operands[0]) ||
            isImageCursorBase(*E->Operands[1]))
          Comparisons.push_back(E);
        // Comparing a pointer against a type token needs its identity
        // even when the constant was assigned to a temporary. This does
        // not imply a load, a walk or a particular access width.
        if (KernelImage &&
            (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL))
          for (const auto &Side : E->Operands)
            if (Side->Type && Side->Type->Size == PointerBytes &&
                (Side->Kind != ExprKind::Const || isImageCursorBase(*Side)))
              Pending.push_back(
                  {Side.get(), false, false, false, 0, Purpose::Identity});
      }
      E->forEachChildExpr([&](const ExprPtr &Child) {
        if (Child)
          Expressions.push_back(Child.get());
      });
    }
    // Count each statement slot and each child slot of a distinct node.
    // The walk above already collected the latter nodes, even in a DAG.
    llvm::DenseMap<const HighExpr *, unsigned> Takers;
    if (!Comparisons.empty() || !TextUses.empty()) {
      Takers.reserve(Inspected.size());
      const auto Take = [&](const ExprPtr &E) {
        if (E)
          ++Takers[E.get()];
      };
      walkStmts(Func.Body,
                [&](const HighStmt &S) { forEachExprAndFilter(S, Take); });
      for (const HighExpr *E : Inspected)
        E->forEachChildExpr(Take);
    }
    // The address constants every value \p Cursor may hold starts at,
    // where constants alone move it from them: each of its assignments,
    // through the variables it copies. A register or a temporary has no
    // other writer; a parameter is its caller's, and a variable in memory
    // may be written through another view of its bytes. \p Shared gets the
    // constants an operation outside those assignments takes too.
    const auto CursorStarts =
        [&](const HighExpr &Cursor,
            llvm::SmallVectorImpl<const HighExpr *> &Shared)
        -> std::optional<llvm::SmallVector<const HighExpr *, 2>> {
      llvm::SmallVector<std::pair<const HighExpr *, bool>, 8> Work{
          {&Cursor, false}};
      HighExprSet Traced;
      VarKeySet TracedVariables;
      llvm::SmallVector<const HighExpr *, 2> Starts;
      while (!Work.empty()) {
        const auto [At, TakenAbove] = Work.pop_back_val();
        const HighExpr &E = *At;
        if (!Traced.insert(&E).second)
          continue;
        if (!E.Type || E.Type->Size != PointerBytes ||
            (E.Type->Kind != NdTypeKind::Int &&
             E.Type->Kind != NdTypeKind::Ptr))
          return std::nullopt;
        // The compared operand itself is the comparison's alone.
        const bool Taken =
            TakenAbove || (&E != &Cursor && Takers.lookup(&E) > 1);
        if (E.Kind == ExprKind::Var) {
          const VarKey Key = varKey(E.Var);
          const auto Found = Definitions.find(Key);
          if ((E.Var.Kind != MedVar::Temp && E.Var.Kind != MedVar::Reg) ||
              WrittenOtherwise.count(Key) || Found == Definitions.end())
            return std::nullopt;
          if (TracedVariables.insert(Key).second)
            for (const HighExpr *Value : Found->second)
              Work.push_back({Value, false});
        } else if (E.Kind == ExprKind::Const) {
          if (!isImageCursorBase(E) || E.AddressOwnerVA != InvalidVA)
            return std::nullopt;
          Starts.push_back(&E);
          if (Taken)
            Shared.push_back(&E);
        } else if (E.Operands.size() == 1 && E.Operands[0] &&
                   (E.Kind == ExprKind::Cast || E.Kind == ExprKind::BitCast)) {
          Work.push_back({E.Operands[0].get(), Taken});
        } else if (E.Kind == ExprKind::BinOp && E.Operands.size() == 2 &&
                   E.Operands[0] && E.Operands[1] &&
                   (E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_SUB)) {
          const auto Step = [](const HighExpr &Offset) {
            return Offset.Kind == ExprKind::Const &&
                   !isExactAddressProvenance(Offset.ConstProvenance);
          };
          if (Step(*E.Operands[1]))
            Work.push_back({E.Operands[0].get(), Taken});
          else if (E.Op == NdOp::INT_ADD && Step(*E.Operands[0]))
            Work.push_back({E.Operands[1].get(), Taken});
          else
            return std::nullopt;
        } else {
          return std::nullopt;
        }
      }
      if (Starts.empty())
        return std::nullopt;
      return Starts;
    };
    for (const HighExpr *Comparison : Comparisons)
      for (unsigned I = 0; I < 2; ++I) {
        const HighExpr &Side = *Comparison->Operands[I];
        if (!isImageCursorBase(Side) || Side.AddressOwnerVA != InvalidVA)
          continue;
        CursorBound Bound{Comparison, I, {}, {}};
        if (auto Starts =
                CursorStarts(*Comparison->Operands[1 - I], Bound.Shared)) {
          Bound.Starts = std::move(*Starts);
          if (Takers.lookup(&Side) > 1)
            Bound.Shared.push_back(&Side);
          Facts.Bounds.push_back(std::move(Bound));
          break;
        }
      }
    // The original store of an outgoing stack argument can survive even
    // when its value also appears in the call. Match the exact ABI slot,
    // only in a write-only private frame. Any reader or escape vetoes it.
    if (!StackText.empty()) {
      const auto SP = [](const HighExpr &E) {
        return (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
               E.Var.Kind == MedVar::Reg && E.Var.RegOff == a64reg::SP;
      };
      unsigned Stores = 0;
      llvm::SmallDenseMap<const HighExpr *, unsigned, 2> Shared;
      llvm::SmallVector<const HighExpr *, 2> Copies;
      walkStmts(Func.Body, [&](const HighStmt &S) {
        if (S.Kind != StmtKind::Store || !S.StoreAddr || !S.StoreVal ||
            S.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            S.MemoryOrdering != NdMemoryOrdering::None)
          return;
        const auto *Base = S.StoreAddr.get();
        uint64_t Offset = 0;
        if (Base->Kind == ExprKind::BinOp &&
            (Base->Op == NdOp::INT_ADD || Base->Op == NdOp::INT_SUB) &&
            Base->Operands.size() == 2 && Base->Operands[0] &&
            Base->Operands[1] && Base->Operands[1]->Kind == ExprKind::Const) {
          // The allocation may be folded directly into another store.
          Offset = Base->Op == NdOp::INT_SUB ? InvalidVA
                                             : Base->Operands[1]->ConstVal;
          Base = Base->Operands[0].get();
        }
        if (!SP(*Base))
          return;
        // A shared address expression takes SP once, even when two
        // branches store there. Each of its uses must itself be a store.
        const auto *Addr = S.StoreAddr.get();
        if (Base == Addr || Takers.lookup(Addr) == 1 || ++Shared[Addr] == 1)
          ++Stores;
        const auto &V = *S.StoreVal;
        if (V.Kind != ExprKind::Var || ScalarBytes(&V) != 8 ||
            !llvm::is_contained(StackText,
                                std::make_pair(varKey(V.Var), Offset)))
          return;
        const auto D = Definitions.find(varKey(Base->Var));
        if (D == Definitions.end() || D->second.size() != 1)
          return;
        const auto &Alloc = *D->second.front();
        if (Takers.lookup(&Alloc) == 1 && Alloc.Kind == ExprKind::BinOp &&
            Alloc.Op == NdOp::INT_SUB && Alloc.Operands.size() == 2 &&
            Alloc.Operands[0] && SP(*Alloc.Operands[0]) && Alloc.Operands[1] &&
            Alloc.Operands[1]->Kind == ExprKind::Const &&
            Offset + 8 <= Alloc.Operands[1]->ConstVal)
          Copies.push_back(&V);
      });
      if (!Copies.empty()) {
        unsigned Uses = 0;
        for (const auto &[Node, Count] : Takers)
          if (SP(*Node))
            Uses += Count;
        // One definition and the SP it subtracts from, plus stores only.
        if (Uses == Stores + 2 && llvm::all_of(Shared, [&](const auto &Pair) {
              return Takers.lookup(Pair.first) == Pair.second;
            }))
          TextUses.append(Copies);
      }
    }
    // The comparisons have finished with Takers. Consume one slot per
    // proven text use; a return, a non-text argument or an indexed read
    // keeps the ordinary owner. Only variable paths need a second count.
    VarKeyMap<unsigned> Remaining;
    while (!TextUses.empty()) {
      const HighExpr *E = TextUses.pop_back_val();
      if (!E || ScalarBytes(E) != PointerBytes)
        continue;
      if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
        const auto Key = varKey(E->Var);
        const auto D = Definitions.find(Key);
        if ((E->Var.Kind != MedVar::Temp && E->Var.Kind != MedVar::Reg) ||
            WrittenOtherwise.count(Key) || D == Definitions.end())
          continue;
        if (Remaining.empty())
          for (const auto &[Node, Uses] : Takers)
            if (Node->Kind == ExprKind::Var || Node->Kind == ExprKind::Phi)
              Remaining[varKey(Node->Var)] += Uses;
        // Each whole definition contributes one destination, not a read.
        if (--Remaining[Key] == D->second.size())
          TextUses.append(D->second.begin(), D->second.end());
      } else if (--Takers[E]) {
        continue;
      } else if (isImageCursorBase(*E)) {
        Facts.Text.push_back(E);
      } else if (isAArch64AddressMemoryIntrinsic(E->IntrinsicId) &&
                 aarch64AddressMemoryHighShapeIsValid(*E) &&
                 Takers.lookup(E->Operands[kAddressMemoryBaseOperand].get()) ==
                     1) {
        Facts.Text.push_back(E);
      } else if ((E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast) &&
                 E->Operands.size() == 1) {
        TextUses.push_back(E->Operands[0].get());
      } else if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SELECT &&
                 E->Operands.size() == 3) {
        TextUses.push_back(E->Operands[1].get());
        TextUses.push_back(E->Operands[2].get());
      }
    }
    // A selected array subscript can be a negative sentinel. Keep the
    // actual bytes reached on that arm, not a fabricated element zero.
    // This is a storage dependency, not a lower bound on other indices.
    const auto ObserveSelectedWord = [&](const HighExpr &Base,
                                         const HighExpr &Offset) {
      if (!isImageCursorBase(Base) || !Base.Type ||
          Base.Type->Size != PointerBytes || Offset.Kind != ExprKind::BinOp ||
          Offset.Op != NdOp::INT_MULT || Offset.Operands.size() != 2 ||
          !Offset.Operands[0] || !Offset.Operands[1])
        return;
      const HighExpr *Index = Offset.Operands[0].get();
      const HighExpr *Scale = Offset.Operands[1].get();
      if (Index->Kind == ExprKind::Const)
        std::swap(Index, Scale);
      if (Scale->Kind != ExprKind::Const || Scale->ConstVal != PointerBytes ||
          Index->Kind != ExprKind::BinOp || Index->Op != NdOp::SELECT)
        return;
      llvm::SmallVector<const HighExpr *, 4> Work{Index};
      HighExprSet Visited;
      VarKeySet Read;
      while (!Work.empty()) {
        const HighExpr *E = Work.pop_back_val();
        if (!E || !E->Type || E->Type->Size != PointerBytes ||
            !Visited.insert(E).second)
          continue;
        if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
          const auto Key = varKey(E->Var);
          if (!Read.insert(Key).second || WrittenOtherwise.count(Key))
            continue;
          if (auto It = Definitions.find(Key); It != Definitions.end())
            Work.append(It->second.begin(), It->second.end());
        } else if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SELECT &&
                   E->Operands.size() == 3) {
          Work.push_back(E->Operands[1].get());
          Work.push_back(E->Operands[2].get());
        } else if ((E->Kind == ExprKind::Cast ||
                    E->Kind == ExprKind::BitCast) &&
                   E->Operands.size() == 1) {
          Work.push_back(E->Operands[0].get());
        } else if (E->Kind == ExprKind::Const &&
                   (E->ConstProvenance == ConstantAddressProvenance::Scalar ||
                    E->ConstProvenance == ConstantAddressProvenance::Unknown)) {
          const uint64_t Back =
              (uint64_t{0} - E->ConstVal) &
              llvm::maskTrailingOnes<uint64_t>(8 * PointerBytes);
          if (Back && Back < (uint64_t{1} << (8 * PointerBytes - 1)) &&
              Back <= limits::kMaxSingleGlobalEmbedLen / PointerBytes &&
              Back * PointerBytes <= Base.ConstVal)
            Facts.Displaced.push_back({Base.ConstVal,
                                       Base.ConstVal - Back * PointerBytes,
                                       PointerBytes, false});
        }
      }
    };
    // A displacement at a load or store can step from one named object
    // into another. Also see the increment when the address is a copy of
    // the updated cursor. Only a single constant start and constant moves
    // give a displacement from that start.
    VarKeyMap<const HighExpr *> Origins;
    auto ObserveStep = [&](const Use &At, const HighExpr &Base,
                           const HighExpr &Offset, NdOp Op) {
      if (At.Moved || !At.Bytes || At.Reason == Purpose::RetainedAccess ||
          !Opts.Image->isELF() || Opts.Image->IsRelocatable)
        return;
      if (Op == NdOp::INT_ADD && !At.Written && At.Bytes == PointerBytes &&
          At.Reason == Purpose::Cursor && Offset.Type &&
          Offset.Type->Size == PointerBytes)
        ObserveSelectedWord(Base, Offset);
      if (Base.Kind != ExprKind::Var || Offset.Kind != ExprKind::Const ||
          !Offset.ConstVal || !Offset.Type ||
          Offset.Type->Size != PointerBytes ||
          isAddressProvenance(Offset.ConstProvenance))
        return;
      auto [It, Inserted] = Origins.try_emplace(varKey(Base.Var), nullptr);
      if (Inserted) {
        llvm::SmallVector<const HighExpr *, 1> Shared;
        if (const auto Starts = CursorStarts(Base, Shared);
            Starts && Starts->size() == 1)
          It->second = Starts->front();
      }
      if (!It->second)
        return;
      const va_t Start = It->second->ConstVal;
      const va_t Address = Op == NdOp::INT_ADD ? Start + Offset.ConstVal
                                               : Start - Offset.ConstVal;
      Facts.Displaced.push_back(
          {Start, Address & llvm::maskTrailingOnes<va_t>(8 * PointerBytes),
           At.Bytes, At.Written});
    };
    llvm::DenseMap<const HighExpr *, uint64_t> Seen;
    VarKeyMap<uint64_t> SeenVariables;
    while (!Pending.empty()) {
      const Use At = Pending.pop_back_val();
      const HighExpr &E = *At.Expr;
      if (!E.Type || E.Type->Size != PointerBytes ||
          (E.Type->Kind != NdTypeKind::Int && E.Type->Kind != NdTypeKind::Ptr))
        continue;
      // Keep unlike widths distinct even when they share a variable.
      // Unknown, moving, four scalar widths, five retained widths
      // (1 through 16 bytes), identity and non-integer displacement
      // x four paths. Stationary atomics have the same storage requirements
      // with or without a temporary, so need just two bits per width.
      const bool Atomic = At.Reason == Purpose::Atomic && !At.Moved;
      const bool Retained = At.Reason == Purpose::RetainedAccess;
      const bool Scalar = At.Reason == Purpose::Cursor && At.Bytes;
      const bool Argument = At.Reason == Purpose::CallArgument;
      const bool Identity = At.Reason == Purpose::Identity || Argument;
      constexpr unsigned DisplacementExtent = 12;
      const unsigned Extent = Identity   ? 11
                              : Retained ? 6 + llvm::countr_zero(At.Bytes)
                              : At.Moved ? 1
                              : At.Reason == Purpose::DisplacementOnly
                                  ? DisplacementExtent
                              : At.Bytes ? 2 + llvm::countr_zero(At.Bytes)
                                         : 0;
      constexpr unsigned AtomicStart = 4 * (DisplacementExtent + 1);
      static_assert(AtomicStart + 2 * std::bit_width(kMaxAtomicAccessBytes) <=
                    64);
      // Identity has no store width: distinguish its two consumers in
      // the bit used for writes by the other extents.
      const unsigned State =
          Atomic ? AtomicStart + 2 * llvm::countr_zero(At.Bytes) +
                       unsigned(At.Written)
                 : 4 * Extent + 2 * unsigned(At.Written || Argument) +
                       unsigned(At.Indirect);
      const uint64_t Bit = uint64_t{1} << State;
      uint64_t &Visited = Seen[&E];
      if (Visited & Bit)
        continue;
      Visited |= Bit;
      if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
        const VarKey Key = varKey(E.Var);
        uint64_t &Read = SeenVariables[Key];
        if (Read & Bit)
          continue;
        Read |= Bit;
        if (const auto Found = Definitions.find(Key);
            Found != Definitions.end())
          for (const HighExpr *Value : Found->second)
            Pending.push_back(
                {Value, At.Moved, At.Written, true, At.Bytes, At.Reason});
      } else if (Identity && isImageCursorBase(E)) {
        (Argument ? Facts.CallArguments : Facts.Compared).push_back(&E);
      } else if ((Atomic || Retained ||
                  (At.Indirect && (At.Moved || Scalar))) &&
                 isImageCursorBase(E)) {
        const uint16_t Bytes = At.Moved && !Retained ? 0 : At.Bytes;
        Roots.push_back({E.ConstVal, At.Written, Bytes, Retained, Atomic});
      } else if (E.Operands.size() == 1 && E.Operands[0] &&
                 (E.Kind == ExprKind::Cast || E.Kind == ExprKind::BitCast ||
                  (E.Kind == ExprKind::UnaryOp &&
                   (E.Op == NdOp::INT_ZEXT || E.Op == NdOp::INT_SEXT)))) {
        Pending.push_back({E.Operands[0].get(), At.Moved, At.Written,
                           At.Indirect, At.Bytes, At.Reason});
      } else if (E.Kind == ExprKind::BinOp && E.Op == NdOp::SELECT &&
                 E.Operands.size() == 3) {
        // A CSEL can choose the storage of a load or its list sentinel
        // without a temporary. Only its value arms carry that address;
        // the predicate does not inherit the access width or alignment.
        for (unsigned I : {1u, 2u})
          if (const auto &Arm = E.Operands[I])
            Pending.push_back(
                {Arm.get(), At.Moved, At.Written, true, At.Bytes, At.Reason});
      } else if (!Identity && E.Kind == ExprKind::BinOp &&
                 E.Operands.size() == 2 && E.Operands[0] && E.Operands[1] &&
                 (E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_SUB)) {
        for (unsigned I = 0; I < (E.Op == NdOp::INT_ADD ? 2u : 1u); ++I) {
          const HighExpr &Offset = *E.Operands[1 - I];
          ObserveStep(At, *E.Operands[I], Offset, E.Op);
          const bool Moved = At.Moved || Offset.Kind != ExprKind::Const ||
                             Offset.ConstVal != 0;
          Pending.push_back({E.Operands[I].get(), Moved, At.Written,
                             At.Indirect, At.Bytes, At.Reason});
        }
      }
      // A loaded pointer, narrowing conversion or non-address arithmetic
      // supplies no storage identity for its result.
    }
    return Facts;
  };
  // A relative table holds the offsets of its targets from its own start
  // (clang's `.rel` lookup tables), so the code reaches each target through
  // the table's address: the table's object spans the targets.  Code that
  // adds an entry back to the table proves it relative, and so does a loader
  // that relocated every entry as such a displacement
  // (BinaryImage::RelDataPtrRelocSlots); a target of a proven table may be
  // any string, in another section (an object's strings).  Otherwise each
  // entry is an offset the assembler fixed to a sized object or a string of
  // text after the table in its section; a relocated slot of such a table is
  // a pointer.
  auto StringExtent = [&](va_t Target) -> std::optional<uint64_t> {
    const auto Limit =
        std::min<uint64_t>(limits::kMaxStringScanLen, InvalidVA - Target);
    for (uint64_t Byte = 0; Byte < Limit; ++Byte) {
      const uint8_t *Unit = Opts.Image->readVA(Target + Byte, 1);
      if (!Unit)
        break;
      if (*Unit == 0) {
        // Include the terminator, not the next byte. Consult the unit's
        // relocation index once for the string, not once per byte.
        if (hasRelocationProvenanceIn(*Opts.Image, Target, Target + Byte + 1,
                                      SharedRelocations))
          break;
        return Byte + 1;
      }
    }
    return std::nullopt;
  };
  auto TextExtent = [&](va_t Target) -> std::optional<uint64_t> {
    if (const auto Text = imageCString(Opts.Image, Target, SharedRelocations))
      return Text->Bytes;
    return std::nullopt;
  };
  auto NoteRelativeTargets = [&](va_t Table, uint16_t EntryBytes,
                                 bool AddedBack) {
    auto Object = sizedObjectAt(Table);
    const Section *Sec = Opts.Image->getSectionFor(Table);
    // A table no symbol sizes (clang's `.Lswitch.table`) that code adds its
    // entries back to spans what the code indexes of it.
    if (AddedBack && (!Object || Object->first != Table))
      if (const auto It = ImageObjects.find(Table);
          It != ImageObjects.end() && It->second.IndexedBytes)
        Object = std::make_pair(Table, It->second.IndexedBytes);
    if (!Object || Object->first != Table ||
        Object->second > InvalidVA - Table ||
        (EntryBytes != 4 && EntryBytes != 8))
      return;
    const va_t TableEnd = Table + Object->second;
    bool Relocated = Object->second >= EntryBytes;
    for (va_t Slot = Table; Relocated && TableEnd - Slot >= EntryBytes;
         Slot += EntryBytes)
      Relocated = Opts.Image->RelDataPtrRelocSlots.count(Slot) != 0;
    const bool Proven = AddedBack || Relocated;
    if (!Proven &&
        (!Sec || Sec->Size > std::numeric_limits<va_t>::max() - Sec->VA))
      return;
    // A proven table may also reach targets before it (clang puts strings
    // ahead of the table in its section): one object then spans from the
    // first of them, so that the table and its targets keep their distance.
    va_t Start = Table, End = TableEnd;
    for (va_t Slot = Table; TableEnd - Slot >= EntryBytes; Slot += EntryBytes) {
      const uint8_t *Bytes = Opts.Image->readVA(Slot, EntryBytes);
      if (!Bytes)
        return;
      const int64_t Offset =
          EntryBytes == 4 ? static_cast<int64_t>(
                                static_cast<int32_t>(readLE<uint32_t>(Bytes)))
                          : static_cast<int64_t>(readLE<uint64_t>(Bytes));
      const bool Before = Offset < 0;
      const uint64_t Distance = Before ? uint64_t(0) - uint64_t(Offset)
                                       : static_cast<uint64_t>(Offset);
      if (Before
              ? !Proven || Distance > Table ||
                    Distance > limits::kMaxRelativeTableSpanBytes
              : Distance < Object->second ||
                    (Proven && Distance >= limits::kMaxRelativeTableSpanBytes))
        return;
      // A relocated entry of an unproven table is a pointer. Check that
      // slot start only, after rejecting non-offsets on their bits.
      if (!Proven && hasRelocationProvenanceIn(*Opts.Image, Slot, Slot + 1,
                                               SharedRelocations))
        return;
      const va_t Target = Before ? Table - Distance : Table + Distance;
      va_t TargetEnd = 0;
      if (const auto TargetObject = sizedObjectAt(Target);
          TargetObject && TargetObject->first == Target)
        TargetEnd = Target + TargetObject->second;
      else if (const auto String =
                   Proven ? StringExtent(Target) : TextExtent(Target))
        TargetEnd = Target + *String;
      else
        return;
      if (Before
              ? TargetEnd > Table
              : (Proven ? TargetEnd - Table > limits::kMaxRelativeTableSpanBytes
                        : TargetEnd > Sec->VA + Sec->Size))
        return;
      Start = std::min<va_t>(Start, Target);
      End = std::max<va_t>(End, TargetEnd);
    }
    ImageObject &Obj = ImageObjects[Table];
    Obj.IndexedBytes = std::max<uint64_t>(Obj.IndexedBytes, End - Table);
    if (Start < Table) {
      ImageObject &Span = ImageObjects[Start];
      Span.IndexedBytes = std::max<uint64_t>(Span.IndexedBytes, End - Start);
    }
  };
  // A variable holding an entry of an indexed image table: code that adds
  // it back to the table (`e = table[i]; *(table + e)`) reads a relative
  // table as surely as one that adds the load itself.
  // A variable a function assigns once, a constant address, stands for
  // that address: the code keeps a table's address in a register it indexes
  // and adds back to (`v0 = &table; e = *(v0 + i * 4); p = v0 + e`).
  auto ConstAddressVars = [&](const HighFunc &Func) {
    VarKeyMap<unsigned> Assigned;
    VarKeyMap<va_t> Addresses;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val ||
          (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi))
        return;
      const VarKey Key = varKey(S.Dst->Var);
      if (++Assigned[Key] == 1)
        if (const auto Address = constAddress(*S.Val))
          Addresses[Key] = *Address;
    });
    for (auto It = Addresses.begin(); It != Addresses.end();)
      It = Assigned[It->first] == 1 ? std::next(It) : Addresses.erase(It);
    return Addresses;
  };
  auto AddressOf = [&](const HighExpr &E,
                       const VarKeyMap<va_t> &Bases) -> std::optional<va_t> {
    if (const auto Address = constAddress(E))
      return Address;
    const HighExpr *Inner = peelIntegerViewOps(&E);
    if (Inner && (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi))
      if (const auto It = Bases.find(varKey(Inner->Var)); It != Bases.end())
        return It->second;
    return std::nullopt;
  };
  // The table an indexed address reads, its base a constant or such a
  // variable.
  auto IndexedTable = [&](const HighExpr &Address,
                          const VarKeyMap<va_t> &Bases) -> std::optional<va_t> {
    if (const HighExpr *Entries = indexedImageBase(Address))
      return Entries->ConstVal;
    const HighExpr *Sum = peelIntegerViewOps(&Address);
    if (!Sum || Sum->Kind != ExprKind::BinOp || Sum->Op != NdOp::INT_ADD ||
        Sum->Operands.size() != 2 || !Sum->Operands[0] || !Sum->Operands[1])
      return std::nullopt;
    for (unsigned I = 0; I < 2; ++I)
      if (const HighExpr *Base = peelIntegerViewOps(Sum->Operands[I].get());
          Base && (Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi))
        if (const auto It = Bases.find(varKey(Base->Var));
            It != Bases.end() && isImageDataAddress(It->second) &&
            !constAddress(*Sum->Operands[1 - I]))
          return It->second;
    return std::nullopt;
  };
  // Retaining the original instruction does not erase its table dependence.
  // This observation sizes the mirror; it neither folds the read nor replaces
  // the instruction's checked address with an integer effective address.
  auto TableRead = [&](const HighExpr &Expression, const VarKeyMap<va_t> &Bases)
      -> std::optional<std::pair<va_t, uint16_t>> {
    const HighExpr *Load = peelIntegerViewOps(&Expression);
    if (!Load)
      return std::nullopt;
    if (Load->Kind == ExprKind::Load && Load->Type &&
        Load->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !Load->Operands.empty() && Load->Operands[0]) {
      if (const auto Table = IndexedTable(*Load->Operands[0], Bases))
        return std::make_pair(*Table, Load->Type->Size);
      return std::nullopt;
    }
    if (Opts.TheArch != Arch::AArch64 ||
        !isAArch64AddressMemoryIntrinsic(Load->IntrinsicId) ||
        !aarch64AddressMemoryHighShapeIsValid(*Load))
      return std::nullopt;
    const auto Instruction = *aarch64AddressMemoryInstruction(
        Load->Operands[kAddressMemoryWordOperand]->ConstVal);
    if (!Instruction.isLoad() || Instruction.stackBase() ||
        !Instruction.hasRegisterIndex())
      return std::nullopt;
    const auto Table =
        AddressOf(*Load->Operands[kAddressMemoryBaseOperand], Bases);
    if (!Table || !isImageDataAddress(*Table))
      return std::nullopt;
    return std::make_pair(*Table,
                          static_cast<uint16_t>(Instruction.accessBytes()));
  };
  // An entry added back to its table proves the table relative, including a
  // sum folded into a later original memory operation's base operand.
  std::set<std::pair<va_t, uint16_t>> AddedBackTables;
  for (const HighFunc &Func : Funcs) {
    // Physical bodies name their addresses with assembler references.
    // The discarded C expressions do not own any image objects.
    if (Func.AArch64SVEContextRestore)
      continue;
    const VarKeyMap<va_t> Bases = ConstAddressVars(Func);
    Reading = &Func;
    ReadDefinitions();
    const bool LinkedDispatch =
        Opts.Image->isCOFF() && !Opts.Image->IsRelocatable;
    if (Opts.TheArch == Arch::AArch64 &&
        (LinkedDispatch ||
         (Opts.Image->IsRelocatable && !Func.ExceptionMetadata))) {
      std::set<HighSourceLocalIdentity> Used;
      std::map<const HighExpr *, size_t> ReadUses;
      HighExprSet Seen;
      std::function<void(const HighExpr &)> NoteUses =
          [&](const HighExpr &Expression) {
            if (!Seen.insert(&Expression).second)
              return;
            if (Expression.Kind == ExprKind::Call &&
                isAArch64AddressMemoryIntrinsic(Expression.IntrinsicId))
              ++ReadUses[&Expression];
            if (Expression.Kind == ExprKind::Var ||
                Expression.Kind == ExprKind::Phi)
              Used.insert(highSourceLocalIdentity(Expression.Var));
            Expression.forEachChildExpr(
                [&](const ExprPtr &Child) { NoteUses(*Child); });
          };
      walkStmts(Func.Body, [&](const HighStmt &Statement) {
        Seen.clear();
        forEachRhsExprAndFilter(Statement, [&](const ExprPtr &Expression) {
          NoteUses(*Expression);
        });
      });
      std::vector<const HighExpr *> Reads;
      std::vector<HighSourceUnsignedRangeQuery> Queries;
      walkStmts(Func.Body, [&](const HighStmt &Statement) {
        const HighExpr *Value = nullptr;
        if (Statement.Kind == StmtKind::Call && Statement.CallExpr)
          Value = Statement.CallExpr.get();
        else if (LinkedDispatch && Statement.Kind == StmtKind::ExprStmt)
          Value = Statement.Val.get();
        else if (Statement.Kind == StmtKind::Assign && Statement.Dst &&
                 Statement.Val &&
                 (Statement.Dst->Kind == ExprKind::Var ||
                  Statement.Dst->Kind == ExprKind::Phi) &&
                 !Used.count(highSourceLocalIdentity(Statement.Dst->Var)))
          Value = Statement.Val.get();
        const HighExpr *Read = peelIntegerViewOps(Value);
        if (!Read || !isAArch64AddressMemoryIntrinsic(Read->IntrinsicId) ||
            !aarch64AddressMemoryHighShapeIsValid(*Read))
          return;
        const auto Instruction = *aarch64AddressMemoryInstruction(
            Read->Operands[kAddressMemoryWordOperand]->ConstVal);
        if (!Instruction.isLoad() || Instruction.stackBase())
          return;
        if (LinkedDispatch && !Read->AArch64DispatchBytes)
          return;
        Reads.push_back(Read);
        Queries.push_back(
            {&Statement, Read->Operands[kAddressMemoryIndexOperand]});
      });
      const auto Bounds = Queries.empty() || LinkedDispatch
                              ? std::vector<std::optional<uint64_t>>{}
                              : highSourceUnsignedUpperBounds(Func, Queries);
      std::map<const HighExpr *,
               std::pair<AArch64OriginalMemoryStorage, size_t>>
          Unobserved;
      auto StorageFor =
          [&](size_t I) -> std::optional<AArch64OriginalMemoryStorage> {
        const auto &Read = *Reads[I];
        const auto Instruction = *aarch64AddressMemoryInstruction(
            Read.Operands[kAddressMemoryWordOperand]->ConstVal);
        const auto Base =
            AddressOf(*Read.Operands[kAddressMemoryBaseOperand], Bases);
        if (!Base)
          return std::nullopt;
        if (LinkedDispatch) {
          const auto Bytes = Read.AArch64DispatchBytes;
          if (Read.Operands[kAddressMemoryBaseOperand]->Kind !=
                  ExprKind::Const ||
              !Instruction.hasRegisterIndex() || Instruction.isVector() ||
              Bytes % Instruction.accessBytes() ||
              (uint64_t(1) << Instruction.indexShift()) !=
                  Instruction.accessBytes())
            return std::nullopt;
          const auto Span = Instruction.controlIndependentSpan(
              *Base, Bytes / Instruction.accessBytes() - 1);
          if (!Span || Span->Begin != *Base || Span->Bytes != Bytes)
            return std::nullopt;
          return aarch64OriginalDispatchStorage(*Opts.Image, *Base, Bytes,
                                                SharedRelocations);
        }
        if (Bounds.size() != Reads.size() || !Bounds[I])
          return std::nullopt;
        const auto Span = Instruction.controlIndependentSpan(*Base, *Bounds[I]);
        const auto Storage =
            Span ? aarch64OriginalMemoryStorage(*Opts.Image, Span->Begin)
                 : std::nullopt;
        if (!Storage || Span->Bytes > Storage->Bytes.size())
          return std::nullopt;
        return Storage;
      };
      for (size_t I = 0; I < Reads.size(); ++I) {
        const auto Storage = StorageFor(I);
        if (!Storage)
          continue;
        const auto It =
            Unobserved.emplace(Reads[I], std::make_pair(*Storage, 0)).first;
        ++It->second.second;
      }
      for (const auto &[Read, Observation] : Unobserved) {
        if (Observation.second != ReadUses[Read])
          continue;
        const auto &Storage = Observation.first;
        auto It = OriginalMemoryObjects.find(Storage.Base);
        if (It == OriginalMemoryObjects.end()) {
          const auto Name = GlobalIdentifierAllocator.allocate(
              kOriginalMemorySourcePrefix + llvm::utohexstr(Storage.Base));
          It = OriginalMemoryObjects
                   .emplace(Storage.Base, std::make_pair(Storage, Name))
                   .first;
        } else if (Storage.Bytes.size() > It->second.first.Bytes.size())
          It->second.first = Storage;
        OriginalMemoryBases.emplace(
            std::make_pair(&Func, Read),
            llvm::formatv(
                kOriginalMemoryCBase, It->second.second,
                Storage.Pad +
                    *AddressOf(*Read->Operands[kAddressMemoryBaseOperand],
                               Bases) -
                    Storage.Base)
                .str());
      }
    }
    std::function<std::optional<std::pair<va_t, uint16_t>>(const HighExpr &,
                                                           unsigned)>
        ReadEntry =
            [&](const HighExpr &Expression,
                unsigned Depth) -> std::optional<std::pair<va_t, uint16_t>> {
      if (Depth >= limits::kMaxIntegerViewUnwrapDepth)
        return std::nullopt;
      const HighExpr *Entry = peelIntegerViewOps(&Expression);
      if (!Entry)
        return std::nullopt;
      auto Read = TableRead(*Entry, Bases);
      if (!Read &&
          (Entry->Kind == ExprKind::Var || Entry->Kind == ExprKind::Phi))
        if (const auto It = SingleDefinitions.find(varKey(Entry->Var));
            It != SingleDefinitions.end())
          Read = ReadEntry(*It->second->Val, Depth + 1);
      if (Read && Expression.Type && Expression.Type->Size < Read->second)
        return std::nullopt;
      return Read;
    };
    std::function<void(const HighExpr &)> NoteAddedBack =
        [&](const HighExpr &Expression) {
          if (Expression.Kind == ExprKind::BinOp &&
              Expression.Op == NdOp::INT_ADD &&
              Expression.Operands.size() == 2 && Expression.Operands[0] &&
              Expression.Operands[1]) {
            for (unsigned I = 0; I < 2; ++I) {
              const auto Table = AddressOf(*Expression.Operands[I], Bases);
              const HighExpr *Entry =
                  peelIntegerViewOps(Expression.Operands[1 - I].get());
              if (!Table || !Entry)
                continue;
              const auto Read = ReadEntry(*Entry, 0);
              if (Read && Read->first == *Table)
                AddedBackTables.insert(*Read);
            }
          }
          Expression.forEachChildExpr([&](const ExprPtr &Child) {
            if (Child)
              NoteAddedBack(*Child);
          });
        };
    walkStmts(Func.Body, [&](const HighStmt &S) {
      forEachExprAndFilter(S, [&](const ExprPtr &Expression) {
        if (Expression)
          NoteAddedBack(*Expression);
      });
    });
  }
  // The original-memory owner has now chosen its reads. Its lookup is
  // read-only while the cursor workers run.
  // Independent function walks use the existing worker scheduler. Only the
  // ordered merge below consults the shared image/debug object owner and
  // changes its canonical storage declarations.
  std::vector<CursorStorageFacts> CursorStorage(Funcs.size());
  std::vector<uint64_t> CursorWeight;
  // Without a possible root no cursor can name image storage. In
  // particular, avoid dispatching a large-stack worker just to prove the
  // empty result for a small scalar caller and its wrappers.
  if (MayHaveCursorBase) {
    CursorWeight.reserve(Funcs.size());
    for (const HighFunc &Func : Funcs)
      CursorWeight.push_back(Func.Body.size());
  }
  parallelForEachWeighted(
      CursorWeight,
      [&](auto Claim, size_t Total) {
        for (size_t I = Claim(); I < Total; I = Claim())
          CursorStorage[I] = ReadCursorStorage(Funcs[I]);
      },
      limits::kMinParallelCFunctionDefinitions);
  // Record the operand slot, not its shared expression: the same constant
  // can address a load and also escape as a returned or stored value.
  std::set<const ExprPtr *> AccessOperands;
  std::set<const ExprPtr *> TextOperands;
  std::vector<const HighExpr *> ImageConstants;
  HighExprSet SeenImageConstants;
  HighExprSet KernelCallAddresses;
  // The function each image constant is read in: the one an escape of it
  // that has no extent fails.
  llvm::DenseMap<const HighExpr *, const HighFunc *> ImageConstantFunctions;
  auto NoteAccessAddress = [&](const ExprPtr &Address,
                               const TypeRef &Access = nullptr,
                               bool Written = false) {
    AccessOperands.insert(&Address);
    // An access the image's headers hold prints through `__ImageBase`, and
    // one in another module's storage through its symbol's declaration.
    if (!Address)
      return;
    if (const auto VA = constAddress(*Address)) {
      noteImageBaseAddress(*VA);
      noteObjectExternAddress(*VA);
      return;
    }
    // A stripped image can lack a symbol for the initial pointee. A
    // dereference gives its access width. Retain the load of the pointer
    // cell so subsequent stores to that cell still affect the program.
    if (!Access || !Access->Size || Opts.Image->DataPtrRelocSlots.empty())
      return;
    const auto Slot = imageLoad(*Address);
    const unsigned Bytes = Opts.Image->getPointerSize();
    if (!Slot || Slot->Bytes != Bytes ||
        !Opts.Image->DataPtrRelocSlots.count(Slot->Addr) ||
        DataSymbolBindings->count(Slot->Addr))
      return;
    if (const uint8_t *P = Opts.Image->readVA(Slot->Addr, Bytes)) {
      const va_t Target =
          readPtr(P, Bytes == 8, archLittleEndian(Opts.TheArch));
      if (Opts.Image->readVA(Target, Access->Size) && !sizedObjectAt(Target))
        noteImageObject(Target, Access, Written, true);
    }
  };
  // An atomic access needs its address as aligned in C as in the image.
  auto NoteAtomic = [&](const HighExpr &Address, const TypeRef &Access) {
    if (!Access)
      return;
    if (auto VA = constAddress(Address))
      if (auto It = ImageObjects.find(*VA); It != ImageObjects.end())
        It->second.AtomicBytes = std::max(It->second.AtomicBytes, Access->Size);
  };
  // An alignment precondition belongs to the access it guards: its address
  // is that access's, which needs the alignment in C as in the image.  The
  // guard comes before the access that declares the object, so the
  // alignment applies once the walk is done.
  std::map<va_t, uint16_t> GuardedAlignments;
  // The same for an address the code adds a base to (i386 PIC code keeps
  // the GOT register in its frame and adds the object's offset): the guard
  // tests that sum, which is as aligned in C as in the image when the
  // object keeps its address's residue.
  std::map<va_t, uint16_t> GuardedBaseAlignments;
  auto NoteAlignmentGuard = [&](const HighExpr &Call) {
    if (Call.Kind != ExprKind::Call ||
        Call.IntrinsicId != Intrinsic::RequireAligned ||
        Call.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Call.Operands.size() < 2 || !Call.Operands[0] || !Call.Operands[1] ||
        Call.Operands[1]->Kind != ExprKind::Const)
      return;
    NoteAccessAddress(Call.Operands[0]);
    const uint64_t Bytes = Call.Operands[1]->ConstVal;
    if (Bytes <= 1 || Bytes > UINT16_MAX)
      return;
    if (auto VA = constAddress(*Call.Operands[0]))
      GuardedAlignments[*VA] = std::max<uint16_t>(GuardedAlignments[*VA],
                                                  static_cast<uint16_t>(Bytes));
    else if (const HighExpr *Base = indexedImageBase(*Call.Operands[0]))
      GuardedBaseAlignments[Base->ConstVal] = std::max<uint16_t>(
          GuardedBaseAlignments[Base->ConstVal], static_cast<uint16_t>(Bytes));
  };
  // A bounded repeated copy/fill reaches every element, including bytes
  // beyond a guessed scalar or an embedded string's first terminator.
  // Record its memory operands before visiting their address constants so
  // the ordinary overlapping-object owner supplies one complete backing.
  auto NoteRepeatedAccess = [&](const ExprPtr &Operand, uint64_t Count,
                                const X86RepControl &Control, bool Backward,
                                bool Written) {
    if (!Operand)
      return;
    const auto Address = constAddress(*Operand);
    if (!Address || !isImageDataAddress(*Address))
      return;
    const auto *Segment = Opts.Image->getSegmentFor(*Address);
    const auto Span = x86RepAccessSpan(*Address, Count, Control, Backward,
                                       Segment->VA, Segment->Size);
    // No object can back it: its function refuses when it renders,
    // where a unit that names what it leaves out omits it.
    if (!Span) {
      if (!Reading)
        throw std::invalid_argument(
            "repeated image access crosses its mapped storage");
      UnmappedRepeatedAccesses.try_emplace(Reading, *Address);
      return;
    }
    const auto ElementType = NdType::makeInt(Control.ElementBytes, false);
    NoteAccessAddress(Operand);
    noteImageObject(Span->Begin, ElementType, Written, true);
    if (Span->Begin != *Address)
      noteImageObject(*Address, ElementType, Written, true);
    ImageObject &Object = ImageObjects[Span->Begin];
    Object.IndexedBytes = std::max(Object.IndexedBytes, Span->Bytes);
    Object.AddressTaken = true;
  };
  std::optional<AArch64ImmediateHighBases> ImageMemoryBases;
  std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
    if (MsvcThrowOperands.count(&E))
      return;
    // The format slot reads a C string. The same constant at any
    // other operand may still escape, requiring the whole backing.
    if (E.Kind == ExprKind::Call && !E.IsIndirectCall && !E.SourceCallHint &&
        E.SourceCalleeType && E.SourceCalleeType->FunctionVariadic &&
        Opts.Image->AArch64LinuxKernel) {
      const unsigned Prefix = E.SourceCalleeType->ParamTypes.size();
      if (Prefix && Prefix <= E.Operands.size()) {
        const auto &Arg = E.Operands[Prefix - 1];
        if (Arg && Arg->Kind == ExprKind::Const &&
            (Arg->ConstProvenance == ConstantAddressProvenance::Address ||
             Arg->ConstProvenance == ConstantAddressProvenance::DataAddress) &&
            !Opts.userName(Arg->ConstVal)) {
          const auto Text = Opts.Image->AArch64LinuxKernel->formatString(
              *Opts.Image, E.CallAddr, Prefix - 1, Arg->ConstVal);
          if (!Text.empty()) {
            AccessOperands.insert(&Arg);
            CallArgumentTexts.try_emplace(std::make_pair(&E, Prefix - 1),
                                          "\"" + escapeCString(Text) + "\"");
          }
        }
      }
    }
    if (E.Kind == ExprKind::Call && mips::mergeMemory(E.IntrinsicId) &&
        mipsScalarHighShapeIsValid(E, Opts.TheArch)) {
      const auto Load = *mips::mergeMemory(E.IntrinsicId);
      const bool Store = mips::mergeStore(E.IntrinsicId).has_value();
      NoteAccessAddress(E.Operands[0]);
      if (const auto VA = constAddress(*E.Operands[0])) {
        const auto Access =
            mips::mergeAccess(Load, *VA, archLittleEndian(Opts.TheArch));
        requireBoundImportMemory(Access.First, Access.Count);
        if (const auto *Segment = Opts.Image->getSegmentFor(*VA)) {
          if (!(Store ? Segment->isWritable() : Segment->isReadable()) ||
              Access.First < Segment->VA ||
              Access.First - Segment->VA > Segment->Size ||
              Access.Count > Segment->Size - (Access.First - Segment->VA))
            throw std::invalid_argument(kMIPSMergeImageAddress);
          noteImageObject(Access.First, NdType::makeInt(1, false), Store, true);
          noteImageObject(*VA, NdType::makeInt(1, false), Store, true);
          auto &Object = ImageObjects[Access.First];
          Object.IndexedBytes =
              std::max<uint64_t>(Object.IndexedBytes, Access.Count);
          Object.AddressTaken = true;
        }
      } else if (indexedImageBase(*E.Operands[0])) {
        throw std::invalid_argument(kMIPSMergeImageAddress);
      }
    }
    const auto NoteImmediateStorage = [&](const auto &Instruction,
                                          const ExprPtr &Base) {
      const auto *Constant =
          Instruction.hasRegisterIndex()
              ? nullptr
              : ImageMemoryBases->imageConstant(*Base, ReadingStmt);
      if (Constant) {
        const auto Span = aarch64ImmediateMemoryImageSpan(
            *Opts.Image, Instruction, Constant->ConstVal,
            Constant->ConstProvenance, Constant->AddressOwnerVA);
        if (Span) {
          const auto Object = indexedObjectAt(Span->Begin);
          if (!Object || Span->Begin < Object->first ||
              Span->Begin - Object->first > Object->second ||
              Span->Bytes > Object->second - (Span->Begin - Object->first))
            throw std::invalid_argument(
                kAddressMemoryImmediateImageUnsupported);
          NoteAccessAddress(Base);
          NoteWhole(Span->Begin, nullptr, !Instruction.isLoad());
          ImageObjects[Object->first].AddressTaken = true;
        }
      }
    };
    if (Opts.TheArch == Arch::AArch64) {
      if (isAArch64AddressMemoryIntrinsic(E.IntrinsicId) &&
          aarch64AddressMemoryHighShapeIsValid(E))
        NoteImmediateStorage(
            *aarch64AddressMemoryInstruction(
                E.Operands[kAddressMemoryWordOperand]->ConstVal),
            E.Operands[kAddressMemoryBaseOperand]);
      if (isAArch64WritebackMemoryIntrinsic(E.IntrinsicId) &&
          aarch64WritebackMemoryHighShapeIsValid(E))
        NoteImmediateStorage(*aarch64WritebackMemoryInstruction(
                                 E.Operands[kWritebackWordOperand]->ConstVal),
                             E.Operands[kWritebackBaseOperand]);
    }
    // A relocated object combined with low flags must keep the original
    // word alignment. A byte-array definition alone need not provide it.
    // Leave the expression and any shared backing's extent unchanged.
    if (E.Kind == ExprKind::BinOp && E.Op == NdOp::INT_OR &&
        Opts.Image->X86LinuxSites && E.Operands.size() == 2 && E.Operands[0] &&
        E.Operands[1] && E.Type &&
        E.Type->Size == Opts.Image->getPointerSize()) {
      const auto &Base = *E.Operands[0];
      const auto &Tag = *E.Operands[1];
      const auto Word = E.Type->Size;
      if (Base.Kind == ExprKind::Const &&
          Base.ConstProvenance == ConstantAddressProvenance::DataAddress &&
          Base.AddressOwnerVA != InvalidVA && Base.ConstVal % Word == 0 &&
          Tag.Kind == ExprKind::Const &&
          !isAddressProvenance(Tag.ConstProvenance) && Tag.ConstVal &&
          Tag.ConstVal < Word) {
        auto &Alignment = GuardedAlignments[Base.ConstVal];
        Alignment = std::max<uint16_t>(Alignment, Word);
      }
    }
    if ((E.IntrinsicId == Intrinsic::A64_LinuxAlternativeApplied &&
         E.Operands.size() == 2) ||
        (E.IntrinsicId == Intrinsic::X86LinuxJumpLabel &&
         E.Operands.size() == 3)) {
      if (const auto *Key = peelIntegerViewOps(E.Operands[0].get());
          Key && Key->Kind == ExprKind::Const &&
          isDataAddressProvenance(Key->ConstProvenance)) {
        // The tagged static-key reference uses its low two bits. Give the
        // backing object the alignment of the original key.
        const va_t Address = Key->ConstVal & ~va_t(3);
        NoteWhole(Address, nullptr, false);
        auto &Alignment = GuardedBaseAlignments[Address];
        Alignment = std::max<uint16_t>(Alignment, Address % 8 ? 4 : 8);
      }
    }
    if (OriginalMemoryBases.count({Reading, &E})) {
      for (size_t I = 0; I < E.Operands.size(); ++I)
        if (I != kAddressMemoryBaseOperand && E.Operands[I])
          Visit(*E.Operands[I]);
      return;
    }
    if (E.Kind == ExprKind::Const && isAddressProvenance(E.ConstProvenance))
      if (const auto Key = functionAddressKey(E)) {
        const bool Code = isCodeAddressProvenance(E.ConstProvenance);
        noteFunctionAddress(*Key, Funcs, Code);
        if (Code && !FunctionAddressNames.count(*Key))
          if (const auto *S =
                  linkedAssemblyLabel(Opts.Image, *Key, E.AddressOwnerVA)) {
            FunctionAddressNames.emplace(*Key, FunctionAddressTarget{S->Name});
            AddressTakenFunctions.insert(S->Name);
          }
      }
    if (isImageBaseConstant(E))
      ReachesImageBase = true;
    if (E.Kind == ExprKind::Const &&
        isExactAddressProvenance(E.ConstProvenance))
      noteObjectExternAddress(E.ConstVal);
    // An address anchored before its owner's section reaches the section's
    // first object, which the code indexes from there; what lies at the
    // address itself is no object the code uses.
    if (E.Kind == ExprKind::Const)
      if (const auto Owner = anchoredOwner(E)) {
        if (!stringLiteral(*Owner))
          NoteWhole(*Owner, nullptr, false);
        return;
      }
    if (E.Kind == ExprKind::Const && SeenImageConstants.insert(&E).second) {
      ImageConstants.push_back(&E);
      ImageConstantFunctions.try_emplace(&E, Reading);
    }
    // A direct import read, including LDAR, names the loader's slot. Only a
    // plain load can also look through a read-only pointer (MinGW .refptr).
    if (E.Kind == ExprKind::Load &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !E.Operands.empty() && E.Operands[0] &&
        (E.MemoryOrdering == NdMemoryOrdering::None ||
         (!E.SourceObservedLoad && constAddress(*E.Operands[0]))))
      if (const auto Slot =
              importDataSlotRead(*E.Operands[0], E.Type ? E.Type->Size : 0)) {
        ImportDataSlotReads.insert(*Slot);
        return;
      }
    if (E.Kind == ExprKind::Load &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        E.MemoryOrdering == NdMemoryOrdering::None && E.Type &&
        E.Type->Size == Opts.Image->getPointerSize() && !E.Operands.empty() &&
        E.Operands[0])
      if (const auto Slot = constAddress(*E.Operands[0]))
        if (const auto It = DataSymbolBindings->find(*Slot);
            It != DataSymbolBindings->end() && It->second.Immutable) {
          UsedDataBindings.insert(*Slot);
          if (It->second.Definition) {
            NoteWhole(*It->second.Definition, nullptr, false);
            noteImageAddress(*It->second.Definition);
          }
          return;
        }
    if (E.Kind == ExprKind::Load &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !E.Operands.empty() && E.Operands[0]) {
      NoteAccessAddress(E.Operands[0], E.Type);
      if (auto VA = constAddress(*E.Operands[0])) {
        const uint16_t Size = E.Type ? E.Type->Size : 0;
        if (E.SourceObservedLoad || !foldReadonlyScalar(*VA, Size))
          noteImageObject(*VA, E.Type, false, true);
        // A volatile word may share a byte backing with another member.
        // Retain its alignment (or residue) when the backing moves.
        if (E.SourceObservedLoad && Size > 1 && llvm::isPowerOf2_32(Size)) {
          auto &Alignment = GuardedAlignments[*VA];
          Alignment = std::max(Alignment, Size);
        }
      }
      if (E.MemoryOrdering != NdMemoryOrdering::None)
        NoteAtomic(*E.Operands[0], E.Type);
    }
    // A table read or written at a variable offset is the whole table.
    if ((E.Kind == ExprKind::Load || E.Kind == ExprKind::Store) &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !E.Operands.empty() && E.Operands[0])
      if (const HighExpr *Base = indexedImageBase(*E.Operands[0])) {
        const TypeRef Access =
            E.Kind == ExprKind::Load
                ? E.Type
                : (E.Operands.size() > 1 && E.Operands[1] ? E.Operands[1]->Type
                                                          : nullptr);
        NoteWhole(Base->ConstVal, Access, E.Kind == ExprKind::Store,
                  E.Operands[0].get());
      }
    if (E.Kind == ExprKind::Store &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        E.Operands.size() >= 2 && E.Operands[0]) {
      const auto Access = E.Operands[1] ? E.Operands[1]->Type : nullptr;
      NoteAccessAddress(E.Operands[0], Access, true);
      if (auto VA = constAddress(*E.Operands[0]))
        noteImageObject(*VA, Access, true, true);
      if (E.MemoryOrdering != NdMemoryOrdering::None)
        NoteAtomic(*E.Operands[0],
                   E.Operands[1] ? E.Operands[1]->Type : nullptr);
    }
    // A floating-point state instruction's memory form reads its operand at
    // the address it takes, as a load of that width would: a constant-pool
    // double that only MULSD reads is that double, not a weak placeholder.
    if (E.Kind == ExprKind::Call &&
        isX86FPStateMemoryIntrinsic(E.IntrinsicId) &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default && E.Type &&
        E.Operands.size() > 1 && E.Operands[0] && E.Operands[1] &&
        E.Operands[1]->Kind == ExprKind::Const)
      if (const unsigned Bytes = x86FPStateMemoryBytes(
              E.IntrinsicId, E.Type->Size,
              static_cast<unsigned>(E.Operands[1]->ConstVal))) {
        NoteAccessAddress(E.Operands[0]);
        if (auto VA = constAddress(*E.Operands[0]))
          noteImageObject(*VA, NdType::makeInt(Bytes, false), false, true);
        // Through a base the code adds (i386 PIC code adds the GOT register
        // to the constant's offset), the read is of the object there, as a
        // load at a variable offset is.
        else if (const HighExpr *Base = indexedImageBase(*E.Operands[0]))
          NoteWhole(Base->ConstVal, NdType::makeInt(Bytes, false), false);
      }
    // A direct kernel fill or copy spans its constant byte count, even
    // across linker labels. A copy also reads that span at its source.
    if (E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::None &&
        !E.IsIndirectCall && E.CallAddr && E.Operands.size() == 3 &&
        E.Operands[2] && Opts.Image->X86LinuxSites) {
      const bool Copy = libc::isMemCopyName(E.CallTarget);
      if (Copy || libc::isMemSetName(E.CallTarget))
        if (const auto Bytes = constAddress(*E.Operands[2]); Bytes && *Bytes) {
          const X86RepControl Byte{1, pointerBytes(Opts.TheArch), 0, false};
          NoteRepeatedAccess(E.Operands[0], *Bytes, Byte, false, true);
          if (Copy)
            NoteRepeatedAccess(E.Operands[1], *Bytes, Byte, false, false);
        }
    }
    if (E.Kind == ExprKind::Call &&
        (E.IntrinsicId == Intrinsic::X86RepMovsState ||
         E.IntrinsicId == Intrinsic::X86RepStosState) &&
        E.Operands.size() == 5 && E.Operands[3] && E.Operands[4] &&
        E.Operands[3]->Kind == ExprKind::Const &&
        E.Operands[4]->Kind == ExprKind::Const &&
        E.Operands[4]->ConstVal <= UINT32_MAX) {
      const bool Copy = E.IntrinsicId == Intrinsic::X86RepMovsState;
      const auto &Count = E.Operands[Copy ? 2 : 1];
      const auto Control =
          x86RepControl(E.IntrinsicId, Opts.TheArch,
                        static_cast<uint32_t>(E.Operands[4]->ConstVal));
      if (Control && !Control->Segment &&
          Control->AddressBytes == pointerBytes(Opts.TheArch) && Count &&
          Count->Kind == ExprKind::Const && Count->ConstVal) {
        const bool Backward =
            (E.Operands[3]->ConstVal >> X86RepDirectionShift) & 1;
        for (unsigned I = 0; I < (Copy ? 2u : 1u); ++I)
          NoteRepeatedAccess(E.Operands[I], Count->ConstVal, *Control, Backward,
                             !Copy || I == 1);
      }
    }
    // A read-modify-write reads and writes the object it addresses.
    if (isAtomicReadModifyWrite(E) &&
        E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !E.Operands.empty() && E.Operands[0]) {
      NoteAccessAddress(E.Operands[0]);
      const auto &Address = *E.Operands[0];
      if (auto VA = constAddress(Address)) {
        noteImageObject(*VA, E.Type, true, true);
        NoteAtomic(Address, E.Type);
      } else if (const HighExpr *Base = indexedImageBase(Address)) {
        // The RMW result describes one element, not the extent of the
        // declared table. Keep the base's alignment residue for every slot.
        if (const auto Object = sizedObjectAt(Base->ConstVal);
            Object && NoteWhole(Base->ConstVal, E.Type, true) && E.Type) {
          auto &Bytes = ImageObjects[Object->first].AtomicBytes;
          Bytes = std::max(Bytes, E.Type->Size);
        }
      }
    }
    if (E.Kind == ExprKind::Addr && !E.Operands.empty() && E.Operands[0] &&
        E.Operands[0]->Kind == ExprKind::Load &&
        E.Operands[0]->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !E.Operands[0]->Operands.empty() && E.Operands[0]->Operands[0]) {
      if (auto VA = constAddress(*E.Operands[0]->Operands[0])) {
        noteImageObject(*VA, E.Operands[0]->Type, false);
        ImageObjects[*VA].AddressTaken = true;
      }
    }
    if (E.Kind == ExprKind::BinOp &&
        (E.Op == NdOp::INT_EQUAL || E.Op == NdOp::INT_NOTEQUAL))
      for (const ExprPtr &Operand : E.Operands)
        if (const HighExpr *Value = unwrapIntegerView(Operand.get());
            Value && Value->Kind == ExprKind::Const && Value->Type &&
            Value->Type->Size == pointerBytes(Opts.TheArch) &&
            !isPlainNumber(*Value) && isImageDataAddress(Value->ConstVal) &&
            stringLiteral(Value->ConstVal)) {
          noteImageAddress(Value->ConstVal);
          ImageObject &Text = ImageObjects[Value->ConstVal];
          Text.AddressTaken = Text.Compared = true;
        }
    NoteAlignmentGuard(E);
    // An indirect callee is no printed operand, but the slot it loads is
    // image data all the same, named as the slot the code calls through.
    E.forEachChildExpr([&](const ExprPtr &Op) { Visit(*Op); });
    if (E.Kind != ExprKind::Call)
      return;
    if (E.IndirectTarget)
      if (auto VA = imageLoadVA(*E.IndirectTarget))
        if (auto It = ImageObjects.find(*VA); It != ImageObjects.end())
          It->second.CallSlot = true;
    const auto Callee = debugCallee(E);
    if (localPrintFormat(E))
      TextOperands.insert(&E.Operands.front());
    // Only direct text arguments can stop at the terminator. Even in
    // printf("%s", names[i]) the base of the addition is still a table.
    if (E.IntrinsicId == Intrinsic::None && !E.IsIndirectCall &&
        !E.SourceCalleeType && !calledDefinition(E) &&
        llvm::any_of(E.Operands, [&](const ExprPtr &Arg) {
          const HighExpr *Value = unwrapIntegerView(Arg.get());
          return Value && Value->Kind == ExprKind::Const &&
                 isExactAddressProvenance(Value->ConstProvenance);
        })) {
      const auto Name = callIdentifier(E);
      const bool WindowsCRT =
          Opts.Format == BinaryFormat::COFF && !userDeclaresCallee(Name);
      // A public PDB symbol can name the import without a prototype. At
      // this point the unit has not yet collected its headers. Require the
      // actual CRT slot before trusting the name of such a symbol.
      const auto *Imported =
          WindowsCRT && E.CallAddr && Callee && Callee->Params.empty() &&
                  !Callee->ReturnType && !isUserFunctionDeclaration(*Callee)
              ? Opts.Image->findImportAt(E.CallAddr)
              : nullptr;
      const bool CRTImport =
          Imported && !Imported->IsDelayImport && Imported->Name == Name &&
          (llvm::StringRef(Imported->Module).equals_insensitive("msvcrt.dll") ||
           coff_loader::isUCRTStdioProvider(Imported->Module));
      const auto *Stub = !Callee && !E.SourceCallHint && E.CallAddr &&
                                 !Opts.Image->ImportStubIndices.empty()
                             ? Opts.Image->findImportStubAt(E.CallAddr)
                             : nullptr;
      const auto Header = Callee && Callee->Name == Name &&
                                  (Callee->PrototypeFromCLibrary || CRTImport)
                              ? llvm::StringRef(Name)
                              : headerDeclaredCallee(E);
      const auto Printf = WindowsCRT
                              ? printfArguments(E, Name, E.Operands.size())
                              : c_detail::WindowsPrintfCall{E.Operands.size()};
      for (size_t I = 0; I < E.Operands.size(); ++I) {
        const auto &Arg = E.Operands[I];
        const auto *Expected = Printf.argument(I);
        const bool StubFormat = Stub && Stub->NarrowFormatArgument == I &&
                                Stub->Name == Name && !userDeclaresCallee(Name);
        const bool Text =
            (!Header.empty() && libc::isCStringParameter(
                                    Header.str(), static_cast<unsigned>(I))) ||
            (Printf.Fixed && I + 1 == Printf.Fixed) ||
            (Expected && (Expected->Type == "const char *" ||
                          Expected->Type == "const wchar_t *"));
        if (!Text && !StubFormat)
          continue;
        const HighExpr *Value = unwrapIntegerView(Arg.get());
        if (Value && Value->Kind == ExprKind::Const &&
            isExactAddressProvenance(Value->ConstProvenance))
          if (auto Literal = stringLiteral(Value->ConstVal);
              Literal && (Text || Literal->starts_with('"')))
            TextOperands.insert(&Arg);
      }
    }
    if (!Callee)
      return;
    for (size_t I = 0; I < E.Operands.size(); ++I) {
      if (!E.Operands[I])
        continue;
      const TypeRef Expected = expectedDebugCallArgType(*Callee, I, &E);
      if (!Expected || Expected->Kind != NdTypeKind::Ptr ||
          !Expected->Pointee || Expected->Pointee->SourceName.empty())
        continue;
      // The object holds the pointer only where the code reads it whole: a
      // narrower read widened for the parameter (make's 4-byte output_sync)
      // is an integer of its own width.
      if (const auto Load = imageLoad(*E.Operands[I]);
          Load && Load->Bytes == Expected->Size)
        noteImageObject(Load->Addr, Expected, false);
    }
  };
  // A stored or returned string must keep its image identity. Folding it
  // to an anonymous literal lets the linker merge distinct addresses. Use
  // the same string test as exprStr; a scalar or a slice stays numeric.
  auto NoteTextAddress = [&](const ExprPtr &Value) {
    if (!Value || Value->Kind != ExprKind::Const || !Value->Type ||
        Value->Type->Size != pointerBytes(Opts.TheArch) ||
        isPlainNumber(*Value) || !isImageDataAddress(Value->ConstVal))
      return;
    if (!stringLiteral(Value->ConstVal)) {
      // A merged one-character string or its terminator may only be
      // recognizable inside a longer literal. Keep the exact suffix,
      // including the zero, instead of a fresh literal plus an offset.
      const auto *Text = interiorStringAt(Value->ConstVal);
      if (!Text)
        return;
      const auto Bytes = Text->ArrayBytes - (Value->ConstVal - Text->Start);
      noteImageObject(Value->ConstVal, NdType::makeInt(1, false), false);
      auto &Object = ImageObjects[Value->ConstVal];
      Object.IndexedBytes = std::max(Object.IndexedBytes, Bytes);
      Object.AddressTaken = true;
      return;
    }
    noteImageAddress(Value->ConstVal);
    ImageObjects[Value->ConstVal].AddressTaken = true;
  };
  // Unsigned physical carriers for 1/2/4/8/16-byte accesses, allocated
  // only for widths observed in this unit.
  std::array<TypeRef, 5> CursorTypes;
  const auto CursorType = [&](uint16_t Bytes) -> const TypeRef & {
    auto &Type = CursorTypes[llvm::countr_zero(Bytes)];
    if (!Type)
      Type = NdType::makeInt(Bytes, false);
    return Type;
  };
  // Keep the offset into the adjacent object valid after C layout. Both
  // symbols still denote the same bytes as their direct reads and writes.
  const ELFIndexedData CursorData(*Opts.Image);
  auto NoteDisplaced = [&](const CursorAccess &Access) {
    if (!isImageDataAddress(Access.Start) ||
        !isImageDataAddress(Access.Address))
      return;
    auto A = sizedObjectAt(Access.Start);
    auto B = sizedObjectAt(Access.Address);
    // A negative index may land in the gap before a named object. Join
    // that span only if it is mapped in the same section, with no symbol
    // boundary or relocation in the intervening bytes. The symbol keeps
    // its own size; only the emitted backing starts earlier.
    if (A && !B && A->first == Access.Start && !Access.Written &&
        Access.Address < Access.Start) {
      const auto Prefix = Access.Start - Access.Address;
      if (Access.Bytes > Prefix || Prefix > limits::kMaxSingleGlobalEmbedLen ||
          A->second > limits::kMaxSingleGlobalEmbedLen - Prefix)
        return;
      const auto &Starts = dataObjects().DataSymbolStarts;
      if (std::binary_search(Starts.begin(), Starts.end(), Access.Address) ||
          !CursorData.hasTablePrefix(Access.Address, Access.Start, A->second))
        return;
      ImageObject &Span = ImageObjects[Access.Address];
      Span.IndexedBytes = std::max(Span.IndexedBytes, Prefix + A->second);
      Span.AlignedBytes = std::max<uint16_t>(Span.AlignedBytes,
                                             limits::kMaxEmbeddedDataAlignment);
      return;
    }
    if (!A || !B || A->first == B->first ||
        Access.Bytes > B->second - (Access.Address - B->first))
      return;
    if (A->first > B->first)
      std::swap(A, B);
    if (B->first - A->first != A->second ||
        A->second > limits::kMaxSingleGlobalEmbedLen ||
        B->second > limits::kMaxSingleGlobalEmbedLen - A->second ||
        !CursorData.sectionAnchorOwner(A->first, B->first, B->second,
                                       InvalidVA))
      return;
    if (!NoteWhole(Access.Start, nullptr, false) ||
        !NoteWhole(Access.Address, nullptr, Access.Written))
      return;
    ImageObject &Obj = ImageObjects[A->first];
    Obj.IndexedBytes = std::max(Obj.IndexedBytes, A->second + B->second);
    Obj.AlignedBytes =
        std::max<uint16_t>(Obj.AlignedBytes, limits::kMaxEmbeddedDataAlignment);
  };
  for (size_t I = 0; I < Funcs.size(); ++I) {
    const HighFunc &Func = Funcs[I];
    // A function that returns no value prints its returns bare (a returned
    // call as its statement): what the return register holds there names
    // nothing in C, such as the GOT address a get-PC sequence left in it.
    const TypeRef DeclaredReturn = declaredFunctionReturnType(Func);
    const bool BareReturns = DeclaredReturn
                                 ? DeclaredReturn->Kind == NdTypeKind::Void
                                 : analyzeVoidReturn(Func);
    Reading = &Func;
    ReadImageLoads(Func);
    for (const auto &[Address, Written, Bytes, Retained, Atomic] :
         CursorStorage[I].Roots) {
      if (!isImageDataAddress(Address))
        continue;
      if (Bytes && !Retained) {
        // Use the direct access owner. Another path may load the same
        // slot directly or alias just a few bytes of it.
        noteImageObject(Address, CursorType(Bytes), Written, true);
        auto &Object = ImageObjects[Address];
        Object.AddressTaken = true;
        if (Atomic)
          Object.AtomicBytes = std::max(Object.AtomicBytes, Bytes);
        // A packed slot can be only partially aligned. Preserve its
        // low address bits in the shared byte backing.
        if (Address & (Bytes - 1))
          Object.AlignedBytes = std::max(Object.AlignedBytes, Bytes);
        continue;
      }
      // Do not infer a retained instruction's object size from a single access.
      const auto Object =
          Retained ? sizedObjectAt(Address) : indexedObjectAt(Address);
      if (!Object || (Retained && Bytes > Object->second) ||
          !NoteWhole(Address, Retained ? CursorType(Bytes) : nullptr, Written))
        continue;
      ImageObject &Obj = ImageObjects[Object->first];
      Obj.AddressTaken |= Retained;
      // Indirect accesses retain the image's alignment residue even when
      // no direct access names the base.
      if (Retained)
        Obj.AlignedBytes = std::max(Obj.AlignedBytes, Bytes);
      else
        Obj.WalkedBytes = static_cast<uint16_t>(std::max<uint64_t>(
            Obj.WalkedBytes,
            std::min<uint64_t>(CursorStorage[I].Width,
                               limits::kMaxEmbeddedDataAlignment)));
    }
    for (const auto &Access : CursorStorage[I].Displaced)
      NoteDisplaced(Access);
    if (Opts.TheArch == Arch::AArch64)
      ImageMemoryBases.emplace(Func);
    walkStmts(Func.Body, [&](const HighStmt &S) {
      ReadingStmt = &S;
      if (BareReturns && S.Kind == StmtKind::Return && S.RetVal &&
          !highCExpressionHasEffect(*S.RetVal))
        return;
      if (Opts.Image->X86LinuxSites) {
        if (S.Kind == StmtKind::Store)
          NoteTextAddress(S.StoreVal);
        else if (S.Kind == StmtKind::Return)
          NoteTextAddress(S.RetVal);
        else if (S.Kind == StmtKind::Assign)
          NoteTextAddress(S.Val);
      }
      if (S.Kind == StmtKind::Store &&
          S.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          S.StoreAddr) {
        const auto Access = S.StoreVal ? S.StoreVal->Type : nullptr;
        NoteAccessAddress(S.StoreAddr, Access, true);
        if (auto VA = constAddress(*S.StoreAddr))
          noteImageObject(*VA, Access, true, true);
        if (S.MemoryOrdering != NdMemoryOrdering::None)
          NoteAtomic(*S.StoreAddr, S.StoreVal ? S.StoreVal->Type : nullptr);
        // A table written at a variable offset is the whole table too.
        if (const HighExpr *Base = indexedImageBase(*S.StoreAddr))
          NoteWhole(Base->ConstVal, S.StoreVal ? S.StoreVal->Type : nullptr,
                    true, S.StoreAddr.get());
      }
      forEachExprAndFilter(S, [&](const ExprPtr &E) {
        if (E)
          Visit(*E);
      });
    });
  }
  Reading = nullptr;
  ReadingStmt = nullptr;
  ReadDefinitions();
  // Classify each use after the memory owners have recorded their operand
  // slots. A shared node may have both kinds of use; bounded tables and
  // escaping image addresses consume this same classification.
  std::vector<va_t> Values;
  HighExprSet ValueExpressions, SeenAddresses, SeenValues;
  const HighFunc *ValueFunction = nullptr;
  // An escaping pointer needs its full object. A linked image view can refer
  // to the original storage. Other routes report an unknown extent when the
  // function that exposes the pointer is rendered.
  const bool SharedRustStorage = readsRustOriginalImageStorage();
  const auto NoteEscapingStorage = [&](va_t Addr, const HighFunc *Exposer) {
    if (SharedRustStorage)
      return;
    if (NoteWhole(Addr, nullptr, false))
      return;
    const auto *Kernel = Opts.Image->AArch64LinuxKernel.get();
    // A confirmed kernel mapping can preserve the original address,
    // not a guessed extent at its first use.
    const bool LargeKernelSpan = [&] {
      if (Opts.Image->X86LinuxSites) {
        // Linker labels for large tables and their boundaries are often
        // unsized. Require an actual data label, not a value merely inside
        // a mixed code/data load segment.
        const auto *Mapped = Opts.Image->getSegmentFor(Addr);
        if (!Mapped || Mapped->Size <= limits::kMaxSingleGlobalEmbedLen)
          return false;
        const auto &Objects = dataObjects();
        return std::binary_search(Objects.DataSymbolStarts.begin(),
                                  Objects.DataSymbolStarts.end(), Addr) &&
               !std::binary_search(Objects.CodeSymbolStarts.begin(),
                                   Objects.CodeSymbolStarts.end(), Addr);
      }
      // Text-only kallsyms omits object bounds.
      if (!Kernel)
        return false;
      if (const auto Span = Kernel->embeddedDataAt(Addr))
        return Span->second > limits::kMaxSingleGlobalEmbedLen;
      const auto *Mapped = Opts.Image->getSegmentFor(Addr);
      if (!Mapped || Mapped->Size <= limits::kMaxSingleGlobalEmbedLen ||
          (Opts.Image->Format != BinaryFormat::COFF &&
           (Opts.Image->Format != BinaryFormat::Raw || !Mapped->FileSz)))
        return false;
      if (!Mapped->isWritable())
        return !Mapped->isExecutable() && Addr >= Kernel->ReadOnlyData.first &&
               Addr < Kernel->ReadOnlyData.second;
      // The single RWX section in early EFI stubs is the same in raw
      // and native loads. Only its suffix beyond the last text entry is data.
      return !Mapped->isExecutable() ||
             (!Kernel->EmbeddedTextStarts.empty() &&
              Addr > Kernel->EmbeddedTextStarts.back());
    }();
    if ((Opts.AllowMappedImageReferences || LargeKernelSpan) &&
        !Opts.Image->IsRelocatable && isImageDataAddress(Addr)) {
      noteImageAddress(Addr);
      ImageObjects[Addr].UsesOriginalAddress = true;
    } else {
      UnbackedEscapes.try_emplace(Exposer, Addr);
    }
  };
  // The address constants of a cursor's walk: those it starts at and the
  // one a comparison holds it against (ReadCursorStorage), where exactly one
  // object, as the unit bounds it (indexedObjectAt), holds them all among
  // its bytes or one past their end. The unit writes each as that object's
  // address and an offset (WalkAddresses), so the cursor is as far from the
  // address it is compared with as it was in the image, which it is not
  // from the address of whatever else the unit declares at the same bytes
  // or after them. The address where one object ends and the next begins is
  // either's until then: a constant there that another operation takes too
  // keeps the reading of what begins there, and proves nothing.
  WalkAddresses.clear();
  llvm::SmallSetVector<va_t, 4> WalkedObjects;
  for (const CursorStorageFacts &Facts : CursorStorage)
    for (const CursorBound &Bound : Facts.Bounds) {
      using Object = std::pair<va_t, uint64_t>;
      llvm::SmallVector<const HighExpr *, 4> Addresses(Bound.Starts.begin(),
                                                       Bound.Starts.end());
      Addresses.push_back(Bound.Comparison->Operands[Bound.Side].get());
      // The objects that hold every address: one that begins at or before
      // it, and one that ends at it.
      llvm::SmallVector<Object, 2> Walked;
      for (const HighExpr *Address : Addresses) {
        const va_t At = Address->ConstVal;
        llvm::SmallVector<Object, 2> Holders;
        if (isImageDataAddress(At))
          if (const auto Begins = indexedObjectAt(At))
            Holders.push_back(*Begins);
        if (At && isImageDataAddress(At - 1))
          if (const auto Ends = indexedObjectAt(At - 1);
              Ends && Ends->second <= InvalidVA - Ends->first &&
              Ends->first + Ends->second == At)
            Holders.push_back(*Ends);
        if (Address == Addresses.front())
          Walked = Holders;
        else
          llvm::erase_if(Walked, [&](const Object &Held) {
            return !llvm::is_contained(Holders, Held);
          });
        if (Walked.empty())
          break;
      }
      if (Walked.size() != 1)
        continue;
      const va_t Start = Walked.front().first;
      const va_t End = Start + Walked.front().second;
      if (llvm::any_of(Bound.Shared, [&](const HighExpr *Address) {
            return Address->ConstVal == End;
          }))
        continue;
      for (const HighExpr *Address : Addresses)
        WalkAddresses.emplace(Address, Start);
      WalkedObjects.insert(Start);
    }
  // A different reader of the same address, even in another function,
  // still needs the ordinary storage owner.
  llvm::DenseSet<std::pair<const HighFunc *, const HighExpr *>> AsText;
  llvm::DenseSet<va_t> TextAddresses;
  llvm::SmallVector<const HighExpr *, 2> TextReads;
  HighExprSet Compared;
  if (KernelImage)
    for (size_t I = 0; I < CursorStorage.size(); ++I) {
      Compared.insert(CursorStorage[I].Compared.begin(),
                      CursorStorage[I].Compared.end());
      KernelCallAddresses.insert(CursorStorage[I].CallArguments.begin(),
                                 CursorStorage[I].CallArguments.end());
      for (const auto *E : CursorStorage[I].Text) {
        if (E->Kind != ExprKind::Const) {
          TextReads.push_back(E);
          continue;
        }
        AsText.insert({&Funcs[I], E});
        TextAddresses.insert(E->ConstVal);
      }
    }
  std::function<void(const HighExpr &, bool)> NoteValues =
      [&](const HighExpr &E, bool Addressing) {
        if (MsvcThrowOperands.count(&E))
          return;
        auto &Seen = Addressing ? SeenAddresses : SeenValues;
        if (!Seen.insert(&E).second)
          return;
        if (OriginalMemoryBases.count({ValueFunction, &E})) {
          for (size_t I = 0; I < E.Operands.size(); ++I)
            if (I != kAddressMemoryBaseOperand && E.Operands[I])
              NoteValues(*E.Operands[I], false);
          return;
        }
        if (E.Kind == ExprKind::Const) {
          if (!TextAddresses.empty() && isImageCursorBase(E) &&
              !AsText.count({ValueFunction, &E}))
            TextAddresses.erase(E.ConstVal);
          // An address of a walk is the walked object's, which is declared
          // whole below.
          if (!Addressing && !WalkAddresses.count(&E)) {
            Values.push_back(E.ConstVal);
            ValueExpressions.insert(&E);
          }
          return;
        }
        const auto Each = [&](bool Addresses) {
          E.forEachChildExpr([&](const ExprPtr &Child) {
            if (Child && !TextOperands.count(&Child))
              NoteValues(*Child, Addresses || AccessOperands.count(&Child));
          });
        };
        // What a load or store reads or writes at, as the sum of a base
        // and offsets in any view, is an address it uses, not a value; the
        // address of an element it would read is a value.
        switch (E.Kind) {
        case ExprKind::Addr:
          if (!E.Operands.empty() && E.Operands[0] &&
              E.Operands[0]->Kind == ExprKind::Load &&
              !E.Operands[0]->Operands.empty() && E.Operands[0]->Operands[0]) {
            NoteValues(*E.Operands[0]->Operands[0], false);
            return;
          }
          Each(false);
          return;
        case ExprKind::BinOp:
          Each(Addressing && E.Op == NdOp::INT_ADD);
          return;
        case ExprKind::Cast:
        case ExprKind::BitCast:
          Each(Addressing);
          return;
        case ExprKind::UnaryOp:
          Each(Addressing &&
               (E.Op == NdOp::INT_ZEXT || E.Op == NdOp::INT_SEXT));
          return;
        default:
          Each(false);
          return;
        }
      };
  for (const HighFunc &Func : Funcs) {
    if (Func.AArch64SVEContextRestore)
      continue;
    ValueFunction = &Func;
    SeenAddresses.clear();
    SeenValues.clear();
    const TypeRef DeclaredReturn = declaredFunctionReturnType(Func);
    const bool BareReturns = DeclaredReturn
                                 ? DeclaredReturn->Kind == NdTypeKind::Void
                                 : analyzeVoidReturn(Func);
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (BareReturns && S.Kind == StmtKind::Return && S.RetVal &&
          !highCExpressionHasEffect(*S.RetVal))
        return;
      forEachExprAndFilter(S, [&](const ExprPtr &E) {
        if (E)
          NoteValues(*E, AccessOperands.count(&E));
      });
    });
  }
  // The callee can walk an array whose endpoints are both supplied by
  // its caller. The source-ABI proof binds just that argument to the
  // preceding sized object, not to the relocation's containing section.
  if (Opts.Image->X86LinuxSites)
    for (const auto *Limit : ImageConstants) {
      const auto Owner = Limit->AddressOwnerVA;
      if (Limit->ConstProvenance != ConstantAddressProvenance::DataAddress ||
          Owner >= Limit->ConstVal)
        continue;
      const auto *Section = Opts.Image->getSectionFor(Owner);
      if (!Section || Section->VA == Owner)
        continue;
      if (auto Object = sizedObjectAt(Owner);
          Object && Object->first == Owner &&
          Object->second == Limit->ConstVal - Owner) {
        WalkAddresses.emplace(Limit, Owner);
        WalkedObjects.insert(Owner);
      }
    }
  for (const va_t Walked : WalkedObjects)
    NoteWhole(Walked, nullptr, false);
  for (const HighExpr *Constant : ImageConstants) {
    const HighExpr &E = *Constant;
    if (WalkAddresses.count(Constant))
      continue;
    // A number of a program its loader moves names nothing here, whatever
    // symbol its value meets; what is accessed at one is noted where it is.
    if (E.ConstProvenance == ConstantAddressProvenance::Unknown &&
        isPlainNumber(E))
      continue;
    const HighFunc *Exposer = ImageConstantFunctions.lookup(Constant);
    // A linker table can have a distinct symbol for every pointer.
    // The retained one-past operand names the whole section, not the
    // next object or just the first word reached by an indexed load.
    if (Opts.Image && Opts.Image->X86LinuxSites &&
        E.ConstProvenance == ConstantAddressProvenance::DataAddress &&
        E.AddressOwnerVA < E.ConstVal &&
        Opts.Image->DataPtrRelocSlots.count(E.AddressOwnerVA)) {
      const auto *Sec = Opts.Image->getSectionFor(E.AddressOwnerVA);
      if (Sec && Sec->VA == E.AddressOwnerVA &&
          Sec->Size == E.ConstVal - Sec->VA && !Sec->isWritable() &&
          !Sec->isExecutable()) {
        noteImageAddress(Sec->VA);
        auto &Table = ImageObjects[Sec->VA];
        Table.IndexedBytes = std::max(Table.IndexedBytes, Sec->Size);
        continue;
      }
    }
    if (E.ConstProvenance == ConstantAddressProvenance::DataAddress &&
        E.AddressOwnerVA != InvalidVA && Opts.Image &&
        Opts.Image->X86LinuxSites)
      if (const auto *Name = Opts.Image->X86LinuxSites->sectionLabel(
              E.AddressOwnerVA, E.ConstVal)) {
        externalDataIdentifier(*Name);
        continue;
      }
    if (const auto *Page = linuxLinkerAddress(
            Opts.Image, E.ConstVal, E.Type ? E.Type->Size : 0,
            E.ConstProvenance, E.AddressOwnerVA)) {
      // A guard can compare both ends, then rematerialize the table
      // start in another register for the loop. Its cursor must advance
      // in the same backing as the guard, not from an external symbol.
      // A one-past use in a different walk already has its own binding.
      if (!Page->Addend &&
          E.ConstProvenance == ConstantAddressProvenance::Address &&
          WalkedObjects.contains(E.ConstVal)) {
        WalkAddresses.emplace(Constant, E.ConstVal);
        continue;
      }
      externalDataIdentifier(Page->Name);
      continue;
    }
    if (E.ConstProvenance == ConstantAddressProvenance::DataAddress &&
        E.AddressOwnerVA == E.ConstVal && Opts.Image &&
        Opts.Image->X86LinuxSites && Opts.Image->isCodeAddress(E.ConstVal)) {
      const auto &Symbols = Opts.Image->Symbols;
      const auto Label = llvm::find_if(Symbols, [&](const Symbol &S) {
        return S.Addr == E.ConstVal && !S.IsSection && !S.IsFunc &&
               !S.IsBoundaryGuess && S.Origin == NameOrigin::Stated &&
               !S.Name.empty();
      });
      if (Label != Symbols.end()) {
        TextLabels.try_emplace(E.ConstVal, Label->Name);
        externalDataIdentifier(Label->Name);
        continue;
      }
    }
    // An address in a slot of labels (unnamedCodeSlots), which no stretch a
    // whole program's unit defines holds, reaches a table whose entries C
    // has no value for: the function that reads it there has no C form.
    if (Opts.WholeProgram && Exposer &&
        isExactAddressProvenance(E.ConstProvenance) &&
        isImageDataAddress(E.ConstVal) && !indexedObjectAt(E.ConstVal)) {
      const std::vector<va_t> &Unnamed = unnamedCodeSlots();
      const auto Next = llvm::upper_bound(Unnamed, E.ConstVal);
      if (Next != Unnamed.begin() &&
          E.ConstVal - *std::prev(Next) < pointerBytes(Opts.TheArch)) {
        UnbackedEscapes.try_emplace(Exposer, E.ConstVal);
        continue;
      }
    }
    // A writable load segment can also hold executable text. An exact
    // function address already names its code symbol, even when its value
    // escapes. Keep explicit data uses and tables embedded in code separate.
    if ((E.ConstProvenance == ConstantAddressProvenance::Address ||
         E.ConstProvenance == ConstantAddressProvenance::CodeAddress) &&
        FunctionAddressNames.contains(E.ConstVal) &&
        Opts.Image->isCodeAddress(E.ConstVal) &&
        !isCodeSectionData(Opts.Image, E.ConstVal))
      continue;
    if (SharedRustStorage && ValueExpressions.count(&E) &&
        (E.ConstProvenance == ConstantAddressProvenance::Address ||
         E.ConstProvenance == ConstantAddressProvenance::DataAddress) &&
        isImageDataAddress(E.ConstVal)) {
      noteImageAddress(E.ConstVal);
      ImageObjects[E.ConstVal].AddressTaken = true;
    }
    // An address into an object, not at its start, that the code keeps as a
    // value is a pointer it walks over the object (`p = &sig[2]; p++`).
    if (ValueExpressions.count(&E) &&
        (E.ConstProvenance == ConstantAddressProvenance::Address ||
         E.ConstProvenance == ConstantAddressProvenance::DataAddress)) {
      const auto Object = sizedObjectAt(E.ConstVal);
      // Kallsyms bounds a run of anonymous constants, not each literal.
      // Keep both exact offsets and aliasing between overlapping suffixes.
      const uint64_t Bytes =
          TextAddresses.count(E.ConstVal) && isImageDataAddress(E.ConstVal) &&
                  !imageSymbolAt(E.ConstVal) && !Opts.userName(E.ConstVal) &&
                  (!Object || (Object->first != E.ConstVal &&
                               !std::binary_search(
                                   dataObjects().SizedObjects.begin(),
                                   dataObjects().SizedObjects.end(), *Object)))
              ? KernelText(E).size()
              : 0;
      if (Bytes) {
        noteImageObject(E.ConstVal, CursorType(1), false);
        auto &Text = ImageObjects[E.ConstVal];
        Text.AddressTaken = true;
        Text.IndexedBytes = std::max(Text.IndexedBytes, Bytes);
        continue;
      }
      if (Object && Object->first != E.ConstVal)
        NoteWhole(E.ConstVal, nullptr, false);
    }
    // An unsized table can start like a complete string. Keep its
    // enclosing bytes and the offset into them when the address escapes.
    if (ValueExpressions.count(&E) && !SharedRustStorage &&
        (E.ConstProvenance == ConstantAddressProvenance::Address ||
         E.ConstProvenance == ConstantAddressProvenance::DataAddress) &&
        isImageDataAddress(E.ConstVal) && stringLiteral(E.ConstVal) &&
        !SymbolSizes.identifiesLiteral(*Opts.Image, Dbg, E.ConstVal)) {
      noteImageAddress(E.ConstVal);
      ImageObject &Obj = ImageObjects[E.ConstVal];
      Obj.NeedsEnclosingStorage = true;
      Obj.AddressTaken = true;
      NoteEscapingStorage(E.ConstVal, Exposer);
    }
    if (isImageDataAddress(E.ConstVal) && !stringLiteral(E.ConstVal)) {
      // An exact pointer escapes even without a load in the caller.
      // Kallsyms bounds the raw storage; linked ELF may instead leave an
      // anonymous record between sized objects. Use the usual section and
      // symbol bounds, including the offset of an interior argument.
      if (KernelImage && KernelCallAddresses.count(Constant)) {
        const auto *Data = Opts.Image->isELF() && !Opts.Image->IsRelocatable
                               ? Opts.Image->getSectionFor(E.ConstVal)
                               : nullptr;
        if (KernelImage->embeddedDataAt(E.ConstVal) ||
            (Data && Data->isWritable() && !Data->isExecutable()))
          NoteWhole(E.ConstVal, nullptr, false);
      }
      bool Named = Opts.userName(E.ConstVal) != nullptr;
      if (!Named && Dbg) {
        if (auto Data = Dbg->resolveDataObject(E.ConstVal);
            Data && !Data->Name.empty() && !isStringLiteralName(Data->Name))
          Named = true;
      }
      if (!Named && Opts.Image) {
        if (const Symbol *Sym = imageSymbolAt(E.ConstVal);
            Sym && !Sym->IsFunc && !Sym->Name.empty() &&
            llvm::StringRef(Sym->Name).find(kAutoFuncPrefix) != 0)
          Named = true;
      }
      // Empty/non-ASCII rdata stays a named object (`&pwstr`), not a hex
      // immediate. Printable C/wchar literals still fold at the call site.
      if (Named) {
        noteImageAddress(E.ConstVal);
        if (ValueExpressions.count(&E)) {
          ImageObjects[E.ConstVal].AddressTaken = true;
          if ((E.ConstProvenance == ConstantAddressProvenance::Address ||
               E.ConstProvenance == ConstantAddressProvenance::DataAddress) &&
              !sizedObjectAt(E.ConstVal))
            NoteEscapingStorage(E.ConstVal, Exposer);
        }
      } else if (ValueExpressions.count(&E) && Opts.Image &&
                 Opts.Image->isELF() && Opts.Image->IsRelocatable &&
                 (E.ConstProvenance == ConstantAddressProvenance::Address ||
                  E.ConstProvenance ==
                      ConstantAddressProvenance::DataAddress)) {
        // An unnamed object whose start the code keeps as a value, at an
        // address its relocation proves, is declared whole: the initializer
        // of a local table that -O0 code copies with memcpy. Without listing
        // names, only ELF object sections supply this implicit materialization;
        // linked images and Mach-O metadata retain their existing admission.
        NoteEscapingStorage(E.ConstVal, Exposer);
      } else if (ValueExpressions.count(&E) &&
                 (E.ConstProvenance == ConstantAddressProvenance::Address ||
                  E.ConstProvenance ==
                      ConstantAddressProvenance::DataAddress) &&
                 (Opts.dataAccessWidths() ||
                  (Opts.Image->X86LinuxSites &&
                   E.ConstProvenance ==
                       ConstantAddressProvenance::DataAddress &&
                   E.AddressOwnerVA != InvalidVA))) {
        // A listing can name this data by its access width. A retained
        // kernel relocation proves an address even without that listing:
        // a cursor may point at an unnamed zero byte rather than printable
        // text. Keep the enclosing storage and the exact offset into it.
        // A sized object containing an interior address was noted above.
        const auto Object = sizedObjectAt(E.ConstVal);
        if (!Object || Object->first == E.ConstVal) {
          noteImageAddress(E.ConstVal);
          ImageObjects[E.ConstVal].AddressTaken = true;
          // A caller may read past the scalar width observed here. Keep the
          // storage bounded by the same symbols and section as an indexed
          // access, including bytes before an interior address.
          if (!Object)
            NoteEscapingStorage(E.ConstVal, Exposer);
        }
      } else if (ValueExpressions.count(&E) && E.Type &&
                 E.Type->Size == Opts.Image->getPointerSize() &&
                 Opts.Image->AArch64LinuxKernel &&
                 (E.ConstProvenance == ConstantAddressProvenance::Address ||
                  E.ConstProvenance ==
                      ConstantAddressProvenance::DataAddress)) {
        // A batch without a listing may keep only the identity of a
        // writable object (e.g. a type comparison). Kallsyms bounds that
        // storage. The linker also bounds anonymous RO_DATA constants
        // even when they share a writable segment with ro_after_init.
        const auto &Kernel = *Opts.Image->AArch64LinuxKernel;
        const auto [Begin, End] = Kernel.ReadOnlyData;
        if ((E.ConstVal >= Begin && E.ConstVal < End) ||
            (Compared.count(&E) && Kernel.embeddedDataAt(E.ConstVal)))
          NoteWhole(E.ConstVal, nullptr, false);
      }
    }
  }
  // A stretch the code reaches whole is declared whole, and so is one that
  // holds an address the code keeps as a value: through it the code may
  // reach any byte of the stretch. Otherwise the bounded accesses declare
  // the bytes they reach of each table.
  if (!BoundedAccesses.empty()) {
    llvm::sort(Values);
    for (const BoundedAccess &Bounded : BoundedAccesses) {
      const auto [Begin, Bytes] = Bounded.Stretch;
      const auto Kept = llvm::lower_bound(Values, Begin);
      const bool Whole = WholeStretches.count(Begin) ||
                         (Kept != Values.end() && *Kept - Begin < Bytes);
      const va_t At = Whole ? Begin : Bounded.Table;
      noteImageObject(At, Bounded.Access, Bounded.Written,
                      Bounded.Access != nullptr);
      ImageObject &Obj = ImageObjects[At];
      Obj.IndexedBytes =
          std::max(Obj.IndexedBytes, Whole ? Bytes : Bounded.Reach);
    }
  }
  for (const auto &[VA, Bytes] : GuardedAlignments) {
    // A string an aligned access reads where it starts is the object C
    // aligns as the image does (`_Alignas`), declared as its array below, not
    // a literal C places where it likes.
    if (!ImageObjects.count(VA) && stringLiteral(VA))
      noteImageAddress(VA);
    if (auto It = ImageObjects.find(VA); It != ImageObjects.end())
      It->second.AlignedBytes = std::max(It->second.AlignedBytes, Bytes);
  }
  // The access the guard precedes declared the object that holds the base,
  // whole: that object carries the alignment, wherever in it the base lies.
  for (const auto &[VA, Bytes] : GuardedBaseAlignments) {
    auto It = ImageObjects.upper_bound(VA);
    if (It == ImageObjects.begin())
      continue;
    ImageObject &Obj = std::prev(It)->second;
    const uint64_t Extent = std::max<uint64_t>(
        Obj.IndexedBytes,
        Obj.String ? Obj.ArrayBytes : (Obj.Type ? Obj.Type->Size : 0));
    if (VA - std::prev(It)->first < Extent)
      Obj.AlignedBytes = std::max(Obj.AlignedBytes, Bytes);
  }

  // A table the code keeps only the address of, through a variable it
  // indexes, may be relative all the same: every entry an offset to a sized
  // object after it.
  for (const auto &[Table, EntryBytes] : AddedBackTables)
    NoteRelativeTargets(Table, EntryBytes, /*AddedBack=*/true);
  for (auto &[Addr, Obj] : ImageObjects)
    if (Obj.AddressTaken)
      NoteRelativeTargets(Addr, 4, /*AddedBack=*/false);

  // An object the debug information declares is one C object of its type.
  const auto CopiedObjects = collectCopiedDataObjects(*Opts.Image);
  std::set<va_t> DeclinedObjects;
  adoptDeclaredObjects(DeclinedObjects, CopiedObjects, GuardedAlignments);

  // A pointer slot the image relocates holds an address, not a number: a
  // table of functions or of data the code reaches through it.  Each target
  // is declared, data whole, so the slot can name it. A target table may
  // hold slots of its own.
  const unsigned PointerBytes = pointerBytes(Opts.TheArch);
  // Those slots and the ones a data symbol binds, in address order.  The
  // image's sets and the bindings are read where they are: an image
  // relocates tens of thousands of the one and binds thousands of the
  // other, a C++ program's type_infos among them.
  llvm::SmallVector<const std::set<va_t> *, 4> SlotSets{
      &Opts.Image->CodePtrRelocSlots, &Opts.Image->DataPtrRelocSlots};
  if (const auto *Sites = Opts.Image->X86LinuxSites.get()) {
    SlotSets.push_back(&Sites->CallbackInitializers);
    if (!Sites->StringInitializers.empty())
      SlotSets.push_back(&Sites->StringInitializers);
  }
  // The first of them at or after Addr.
  auto NextSlot = [&](va_t Addr) -> std::optional<va_t> {
    std::optional<va_t> Next;
    for (const std::set<va_t> *Slots : SlotSets)
      if (const auto It = Slots->lower_bound(Addr);
          It != Slots->end() && (!Next || *It < *Next))
        Next = *It;
    if (const auto Bound = DataSymbolBindings->lower_bound(Addr);
        Bound != DataSymbolBindings->end() && (!Next || Bound->first < *Next))
      Next = Bound->first;
    return Next;
  };
  auto SlotAfter = [&](va_t Slot) -> std::optional<va_t> {
    if (Slot == std::numeric_limits<va_t>::max())
      return std::nullopt;
    return NextSlot(Slot + 1);
  };
  // An object the code keeps the address of reaches each of its slots
  // through that address, whichever the code indexes (`T = c ? FA : FB;
  // T[i]` indexes neither table directly): its symbol sizes it.
  auto Extent = [&](va_t Addr, const ImageObject &Obj) -> uint64_t {
    uint64_t Bytes = std::max<uint64_t>(
        Obj.IndexedBytes,
        Obj.String ? Obj.ArrayBytes : (Obj.Type ? Obj.Type->Size : 0));
    if (Obj.AddressTaken)
      if (const auto Sized = sizedObjectAt(Addr); Sized && Sized->first == Addr)
        Bytes = std::max<uint64_t>(Bytes, Sized->second);
    return Bytes;
  };
  std::set<va_t> NotedSlots;
  // A retained indexed load can feed %s through a variable. Preserve the
  // load and each string's image identity, including overlapping suffixes.
  // Never rewrite the immutable bytes of the loaded image.
  llvm::SmallVector<va_t, 32> TableUses;
  if (!TextReads.empty()) {
    for (const HighExpr *E : ImageConstants)
      if (isImageCursorBase(*E))
        TableUses.push_back(E->ConstVal);
    llvm::sort(TableUses);
  }
  const auto TextTable = [&](const HighExpr &Read) {
    const auto Instruction = *aarch64AddressMemoryInstruction(
        Read.Operands[kAddressMemoryWordOperand]->ConstVal);
    const auto &Base = *Read.Operands[kAddressMemoryBaseOperand];
    if (!Instruction.isLoad() || !Instruction.hasRegisterIndex() ||
        Instruction.stackBase() || Instruction.accessBytes() != 8 ||
        Instruction.indexShift() != 3 || !isImageCursorBase(Base))
      return;
    const auto Bound =
        Maximum(*Read.Operands[kAddressMemoryIndexOperand], nullptr, 0);
    if (!Bound)
      return;
    const auto Span = Instruction.controlIndependentSpan(Base.ConstVal, *Bound);
    const auto Table = ImageObjects.find(Base.ConstVal);
    if (!Span || Table == ImageObjects.end() || Table->second.Written ||
        Table->second.UsesOriginalAddress ||
        Span->Bytes > Table->second.IndexedBytes ||
        Span->Bytes > limits::kMaxSingleGlobalEmbedLen)
      return;
    // No other address of the table, including an interior pointer, may
    // expose a wider (non-text) consumer through one of its slots.
    const auto Use = llvm::lower_bound(TableUses, Span->Begin);
    if (Use == TableUses.end() || *Use != Base.ConstVal ||
        (Use + 1 != TableUses.end() && Use[1] - Span->Begin < Span->Bytes))
      return;
    const auto Link = linux_arm64::pointerTableLinkBase(
        *Opts.Image, Span->Begin, Span->Bytes);
    const auto *Data = Opts.Image->readVA(Span->Begin, Span->Bytes);
    if (!Link || !Data ||
        (!Opts.Image->isELF() && SharedDataSymbolBindings &&
         !SharedDataSymbolBindings->empty()))
      return;
    llvm::SmallVector<std::pair<va_t, size_t>, 4> Strings;
    for (size_t I = 0; I < Span->Bytes; I += 8) {
      const va_t Pointer = readLE<uint64_t>(Data + I);
      if (Pointer < *Link || Pointer - *Link > InvalidVA - Opts.Image->Base ||
          DataSymbolBindings->count(Span->Begin + I))
        return;
      const va_t Target = Opts.Image->Base + (Pointer - *Link);
      const size_t N = KernelTextAt(Target).size();
      if (!N || !isImageDataAddress(Target) || imageSymbolAt(Target) ||
          Opts.userName(Target) ||
          (Target < Span->Begin + Span->Bytes && Span->Begin < Target + N))
        return;
      Strings.emplace_back(Target, N);
    }
    va_t Slot = Span->Begin;
    for (const auto &[Target, N] : Strings) {
      noteImageObject(Target, CursorType(1), false);
      auto &Text = ImageObjects[Target];
      Text.AddressTaken = true;
      Text.IndexedBytes = std::max<uint64_t>(Text.IndexedBytes, N);
      if (!Opts.Image->isELF()) {
        OwnedDataSymbolBindings[Slot].Definition = Target;
        DataSymbolBindings = &OwnedDataSymbolBindings;
        NotedSlots.insert(Slot);
      }
      Slot += 8;
    }
    Table->second.HoldsPointers = true;
  };
  for (const HighExpr *Read : TextReads)
    TextTable(*Read);
  // A kernel record reached through a relocated field can be consumed
  // outside this unit. Even without slots of its own, its byte backing
  // must keep the original pointer-width alignment (or weaker alignment
  // of a packed target). FinishGroup preserves an interior offset.
  const auto NotePointee = [&](va_t Target) {
    const uint16_t Alignment = KernelImage || Opts.Image->X86LinuxSites
                                   ? llvm::MinAlign(Target, PointerBytes)
                                   : 0;
    NoteWhole(Target, nullptr, false, nullptr, Alignment);
  };
  // The slots that lie in the Size bytes at Addr, which Obj holds.
  // A one-character suffix in a linked pointer table starts like a
  // UTF-16 code unit. The generic literal reader may reject the next
  // unrelated string as its continuation. Preserve separate storage only
  // when the narrow reader and the declaration agree on the exact bytes.
  const auto ShortSlotText = [&](va_t Addr, va_t Slot, va_t Target) {
    const auto &Sites = *Opts.Image->X86LinuxSites;
    if (Slot - Addr >= Sites.PointerArrays.lookup(Addr) &&
        !Sites.StringInitializers.count(Slot))
      return false;
    const auto *Bytes = Opts.Image->readVA(Target, 2);
    if (!Bytes || !Bytes[0] || Bytes[1] ||
        Opts.Image->hasBytePatchIn(Target, 2))
      return false;
    const auto Narrow = imageStringLiteral(Opts.Image, Target, false, true,
                                           SharedRelocations, &SymbolSizes);
    if (!Narrow)
      return false;
    const auto Text = imageCString(Opts.Image, Target, SharedRelocations);
    return Text && Text->UnitBytes == 1 && Text->Bytes == 2 &&
           Text->Literal == *Narrow;
  };
  const auto NoteSlots = [&](va_t Addr, uint64_t Size, ImageObject &Obj) {
    bool Changed = false;
    for (auto Slot = NextSlot(Addr);
         Slot && *Slot - Addr < Size && *Slot - Addr + PointerBytes <= Size;
         Slot = SlotAfter(*Slot)) {
      if (!NotedSlots.insert(*Slot).second)
        continue;
      Changed = true;
      if (const auto Binding = DataSymbolBindings->find(*Slot);
          Binding != DataSymbolBindings->end()) {
        UsedDataBindings.insert(*Slot);
        Obj.HoldsPointers = true;
        if (Binding->second.Definition) {
          const va_t Base = *Binding->second.Definition;
          NotePointee(Base);
          noteImageAddress(Base);
          if (const auto Page = mipsGOTPageBinding(*Opts.Image, *Slot)) {
            ImageObject &Storage = ImageObjects[Base];
            Storage.IndexedBytes = std::max(Storage.IndexedBytes, Page->Size);
          }
        }
        continue;
      }
      const uint8_t *Bytes = Opts.Image->readVA(*Slot, PointerBytes);
      if (!Bytes)
        continue;
      const va_t Target =
          readPtr(Bytes, PointerBytes == 8, archLittleEndian(Opts.TheArch));
      if (isCodeInitializer(*Opts.Image, *Slot)) {
        const auto Entry = relocatedCodePointerEntry(*Opts.Image, Target);
        if (!Entry)
          throw std::invalid_argument(codePointerTagConflict(*Opts.Image));
        noteFunctionAddress(*Entry, Funcs);
        if (!FunctionAddressNames.count(*Entry))
          if (const auto *S = linkedAssemblyLabel(Opts.Image, *Entry, *Entry)) {
            FunctionAddressNames.emplace(*Entry,
                                         FunctionAddressTarget{S->Name});
            AddressTakenFunctions.insert(S->Name);
          }
        Obj.HoldsPointers |= FunctionAddressNames.count(*Entry);
        continue;
      }
      // A slot holding a header address holds `__ImageBase`'s.
      const bool HeaderTarget = Opts.Image->imageBaseOffset(Target).has_value();
      if (HeaderTarget) {
        ReachesImageBase = true;
      } else if (linkedObjectAt(Target)) {
        // An object the program links by its symbol, as a type_info a table
        // points to: the slot names the program's own.
        noteObjectExternAddress(Target);
      } else if (sizedObjectAt(Target)) {
        NotePointee(Target);
      } else if (Opts.Image->isCOFF() && !Opts.Image->IsRelocatable &&
                 Opts.Image->DataPtrRelocSlots.count(*Slot) &&
                 isImageDataAddress(Target)) {
        // A relocated PE table can be the only reference to a writable
        // array. Keep the storage and the offset each entry selects.
        const auto *Data = Opts.Image->getSegmentFor(Target);
        if (Data && Data->isWritable() && !Data->isExecutable())
          Obj.HoldsPointers |= NoteWhole(Target, nullptr, false, nullptr,
                                         llvm::MinAlign(Target, PointerBytes));
      } else if (Opts.Image->X86LinuxSites && !ImageObjects.count(Target)) {
        // The address in a linked kernel table can escape through a load
        // or a whole-record copy. Give equal strings at distinct addresses
        // distinct storage instead of letting the compiler pool literals.
        const Segment *Seg = Opts.Image->getSegmentFor(Target);
        if (Seg && !Seg->isWritable() &&
            (stringLiteral(Target) || ShortSlotText(Addr, *Slot, Target)))
          noteImageAddress(Target);
      }
      // Only a slot whose target C names gains from holding its address.
      Obj.HoldsPointers |=
          HeaderTarget || linkedObjectAt(Target) || sizedObjectAt(Target) ||
          ImageObjects.count(Target) || stringLiteral(Target).has_value();
    }
    return Changed;
  };
  // The provider binds the shared Rust objects' slots. Walking their entire
  // enclosing section here would make this unit declare unrelated methods.
  for (bool Changed = !SharedRustStorage && NextSlot(0).has_value(); Changed;) {
    Changed = false;
    for (auto &[Addr, Obj] : ImageObjects)
      if (Obj.Declared)
        // Of an object defined whole, a slot the unit does not reach keeps
        // the image's number: its target needs no declaration.
        for (const auto &[Part, Bytes] : Obj.Reached)
          Changed |= NoteSlots(Part, Bytes, Obj);
      else
        Changed |= NoteSlots(Addr, Extent(Addr, Obj), Obj);
    // What the slots name are objects too, some of them parts of others.
    Changed |=
        adoptDeclaredObjects(DeclinedObjects, CopiedObjects, GuardedAlignments);
  }

  // One function can still reach hundreds of literals through a table.
  // Compare repeated linear scans of N fields with sorting N once. Count
  // both slots and reached objects so many aliases alone do not pay for it.
  std::optional<RelocationProvenanceIndex> LocalRelocations;
  const auto *StringRelocations = SharedRelocations;
  if (!StringRelocations && !NotedSlots.empty()) {
    const size_t SortDepth = std::bit_width(Opts.Image->BaseRelocations.size() +
                                            Opts.Image->Relocations.size());
    if (SortDepth &&
        std::min(NotedSlots.size(), ImageObjects.size()) > SortDepth)
      StringRelocations = &LocalRelocations.emplace(*Opts.Image);
  }

  // A string the code reaches by its address is declared as its array, and a
  // pointer slot the code only loads, holding the address of a read-only
  // string, as that string's pointer.
  for (auto &[Addr, Obj] : ImageObjects) {
    // A mapped object is a scalar lvalue macro, not a new C array. Marking
    // it as a string would make a relocated slot read its first byte in
    // place of taking its address.
    if (Obj.Declared || Obj.Written || Obj.UsesOriginalAddress ||
        (Obj.Type && Obj.Type->Kind != NdTypeKind::Int &&
         Obj.Type->Kind != NdTypeKind::Ptr))
      continue;
    // Without includes nothing declares char16_t and char32_t.
    auto Declarable = [&](const std::optional<ImageCString> &String) {
      return String && (String->UnitBytes == 1 || Opts.EmitIncludes);
    };
    // One that the code also reads by its address keeps all its bytes.
    if (Obj.Compared && !Obj.MemoryWidths.empty()) {
      if (const auto String = imageCString(Opts.Image, Addr, SharedRelocations))
        Obj.IndexedBytes = std::max(Obj.IndexedBytes, String->Bytes);
      continue;
    }
    if (Obj.MemoryWidths.empty()) {
      if (Obj.NeedsEnclosingStorage)
        continue;
      auto String = imageCString(Opts.Image, Addr, StringRelocations);
      if (!Declarable(String))
        continue;
      // The object's own extent holds the string; bytes after it are zero,
      // as the array's initializer leaves them.
      uint64_t Bytes = String->Bytes;
      if (const uint64_t Declared = SymbolSizes.largestAt(*Opts.Image, Addr)) {
        if (Declared < Bytes || Declared % String->UnitBytes)
          continue;
        const uint8_t *Tail =
            Opts.Image->readVA(Addr + Bytes, Declared - Bytes);
        if (Declared > Bytes &&
            (!Tail || !std::all_of(Tail, Tail + (Declared - Bytes),
                                   [](uint8_t Byte) { return Byte == 0; })))
          continue;
        Bytes = Declared;
      }
      if (Obj.IndexedBytes > Bytes)
        continue;
      Obj.String = std::move(String);
      Obj.ArrayBytes = Bytes;
    } else if (Obj.MemoryWidths.size() == 1 &&
               *Obj.MemoryWidths.begin() == PointerBytes &&
               (!Obj.Type || Obj.Type->Kind == NdTypeKind::Int ||
                !Obj.Type->Pointee || Obj.Type->Pointee->SourceName.empty())) {
      const uint8_t *Slot = Opts.Image->readVA(Addr, PointerBytes);
      if (!Slot)
        continue;
      const va_t Target =
          readPtr(Slot, PointerBytes == 8, archLittleEndian(Opts.TheArch));
      // A relocated kernel slot must use that same object even if this
      // unit only loads one pointer rather than indexing the whole table.
      if (Opts.Image->X86LinuxSites && isDataInitializer(*Opts.Image, Addr) &&
          ImageObjects.count(Target))
        continue;
      const Segment *Seg = Opts.Image->getSegmentFor(Target);
      if (!Seg || Seg->isWritable())
        continue;
      if (auto String = imageCString(Opts.Image, Target, StringRelocations);
          Declarable(String))
        Obj.PointsTo = std::move(String);
    }
  }

  // An object whose address the code uses as a value is reached whole
  // through it, unless its string or pointer declaration holds it already:
  // the integer that stands in for it holds at most eight of its bytes.
  for (auto &[Addr, Obj] : ImageObjects)
    if (Obj.AddressTaken && !Obj.Declared && !Obj.String && !Obj.PointsTo &&
        Obj.Type)
      if (const auto Object = sizedObjectAt(Addr);
          Object && Object->first == Addr && Object->second > Obj.Type->Size)
        Obj.IndexedBytes = std::max(Obj.IndexedBytes, Object->second);

  // A C _BitInt(80) object can occupy 16 bytes while the guest x87 value
  // occupies 10. Also, independently declared globals cannot represent two
  // image accesses whose guest address ranges overlap. Project each connected
  // alias range as one byte array and use exact-width memory helpers at uses.
  // COPY storage has runtime contents, never a file-byte initializer. Until
  // its interior aliases have an external backing contract, admit only exact
  // whole-object accesses; otherwise the overlap grouping below could replace
  // the external object with a zero-filled local array.
  for (const auto &[Base, Name] : CopiedObjects) {
    const uint64_t Bytes = SymbolSizes.largestAt(*Opts.Image, Base);
    for (const auto &[Addr, Obj] : ImageObjects) {
      const uint64_t Access =
          std::max<uint64_t>(Obj.IndexedBytes, Obj.Type ? Obj.Type->Size : 0);
      if (!Bytes || Addr >= Base + Bytes ||
          (Addr < Base && Access <= Base - Addr))
        continue;
      // A libc header already declares this external object in the source
      // target's layout. Its generic pointer type need not carry that target's
      // width internally; the machine access widths still must match.
      if (Addr != Base || (Obj.Header.empty() && Access != Bytes) ||
          Obj.IndexedBytes > Bytes ||
          llvm::any_of(Obj.MemoryWidths,
                       [&](uint64_t Width) { return Width != Bytes; }))
        throw std::invalid_argument(
            "HighC cannot project partial or overlapping runtime COPY object " +
            Name);
    }
  }
  keepReachedImageStorage();
  va_t GroupBase = 0, GroupEnd = 0;
  unsigned GroupCount = 0;
  bool NeedsBacking = false;
  bool GroupUsesOriginalAddress = false;
  // A backing that starts at a named object takes its name; the object is
  // only ever printed through the backing.  One that holds word-aligned
  // relocated pointer slots is words, so each slot can hold an address.
  auto FinishGroup = [&] {
    if (!GroupCount || !NeedsBacking)
      return;
    requireBoundImportMemory(GroupBase, GroupEnd - GroupBase);
    const auto First = ImageObjects.find(GroupBase);
    // The bytes of an object of a declared type are reached through its
    // address, which C aligns as the accesses in it need.
    if (GroupCount == 1 && First->second.Declared) {
      ImageBacking Object{GroupBase,
                          GroupEnd,
                          "((unsigned char *)&" + First->second.Name + ")",
                          {},
                          {}};
      Object.Declared = true;
      ImageBackings.push_back(std::move(Object));
      return;
    }
    // Bytes another object shares are one array's.
    for (auto It = First; It != ImageObjects.end() && It->first < GroupEnd;
         ++It)
      if (It->second.Declared)
        dropDeclaredObject(It->second);
    ImageBacking Backing{
        GroupBase,
        GroupEnd,
        First != ImageObjects.end() && !First->second.Name.empty()
            ? First->second.Name
            : GlobalIdentifierAllocator.allocate(
                  makeSyntheticGlobalName(GroupBase) + "_bytes", "g"),
        {},
        {}};
    // Every overlapping access must use the same bytes as an escaped
    // pointer. An authenticated slot retains its external storage contract.
    Backing.UsesOriginalAddress =
        GroupUsesOriginalAddress && !Opts.Image->hasMachOAuthenticatedPointerIn(
                                        GroupBase, GroupEnd - GroupBase);
    for (auto Slot = Backing.UsesOriginalAddress ? std::nullopt
                                                 : NextSlot(GroupBase);
         Slot && *Slot < GroupEnd; Slot = SlotAfter(*Slot)) {
      if ((*Slot - GroupBase) % PointerBytes ||
          *Slot + PointerBytes > GroupEnd) {
        Backing.PointerSlots.clear();
        break;
      }
      Backing.PointerSlots.push_back(*Slot);
    }
    // A statically linked kernel can omit both relocation records.
    // Rebase the initial links together with the compared address, but
    // never replace an explicit binding or an original-image view.
    if (!Backing.UsesOriginalAddress && Backing.PointerSlots.empty() &&
        GroupEnd - GroupBase == 2 * PointerBytes &&
        First != ImageObjects.end() && First->second.AddressTaken &&
        isX86LinuxCircularListHead(*Opts.Image, GroupBase))
      Backing.PointerSlots = {GroupBase, GroupBase + PointerBytes};
    if (!Backing.PointerSlots.empty()) {
      Backing.Words = Backing.Name;
      Backing.Name += ".b";
    }
    // An atomic access in the bytes, or one that requires its alignment,
    // needs its address as aligned in C as in the image: bytes before the
    // group give every address its residue modulo the widest one.  Words
    // take them as whole words, which keeps each slot word-aligned: a group
    // that starts at a word does (sort's table, 8 bytes past a 16-byte
    // boundary, which a 16-byte access in it requires).
    auto RequireAlignment = [&](va_t At, unsigned Align, bool Atomic) {
      if (Align <= 1)
        return;
      if (!Backing.Words.empty() && (GroupBase % Align) % PointerBytes)
        throw std::invalid_argument(
            std::string(Atomic ? "an atomic" : "an aligned") +
            " access in relocated image words at 0x" + llvm::utohexstr(At) +
            " is less aligned in C than in the image");
      Backing.Align = std::max(Backing.Align, Align);
    };
    for (auto It = ImageObjects.lower_bound(GroupBase);
         It != ImageObjects.end() && It->first < GroupEnd; ++It) {
      const ImageObject &Obj = It->second;
      const unsigned Align = static_cast<unsigned>(std::max<uint64_t>(
          Obj.AtomicBytes
              ? std::min<uint64_t>(llvm::PowerOf2Ceil(Obj.AtomicBytes),
                                   kMaxAtomicAccessBytes)
              : 0,
          Obj.alignment()));
      RequireAlignment(It->first, Align, Obj.AtomicBytes != 0);
    }
    // A named import can lose its load but retain its alignment guard.
    // The address still lies in this group, without a separate object
    // starting at that byte. Preserve the original residue in the backing.
    for (auto It = GuardedAlignments.lower_bound(GroupBase);
         It != GuardedAlignments.end() && It->first < GroupEnd; ++It)
      RequireAlignment(It->first, It->second, false);
    Backing.Pad = Backing.UsesOriginalAddress ? 0 : GroupBase % Backing.Align;
    // A C library header's object is the header's, and the reads of its
    // members within it: its bytes are its address's, as aligned as the
    // header declares it.
    const auto WithinHeaderObject = [&] {
      if (First == ImageObjects.end() || First->first != GroupBase ||
          First->second.Header.empty())
        return false;
      const uint64_t Own = SymbolSizes.largestAt(*Opts.Image, GroupBase);
      return GroupCount == 1 || (Own && GroupEnd - GroupBase <= Own);
    };
    if (WithinHeaderObject() && Backing.Words.empty()) {
      Backing.Name = "((unsigned char *)&" + First->second.Name + ")";
      Backing.Header = true;
      Backing.Align = 1;
      Backing.Pad = 0;
    }
    if (!Backing.Header)
      for (const auto &[Base, Name] : CopiedObjects)
        if (Base < GroupEnd &&
            GroupBase < Base + SymbolSizes.largestAt(*Opts.Image, Base))
          throw std::invalid_argument(
              "HighC cannot create local backing for runtime COPY object " +
              Name);
    ImageBackings.push_back(std::move(Backing));
  };
  for (const auto &[Addr, Obj] : ImageObjects) {
    const uint64_t Size = std::max<uint64_t>(
        Obj.IndexedBytes,
        Obj.String ? Obj.ArrayBytes : (Obj.Type ? Obj.Type->Size : 0));
    if (!Size || Addr > std::numeric_limits<va_t>::max() - Size)
      llvm::report_fatal_error("HighC image object has invalid extent");
    const va_t End = Addr + Size;
    if (GroupCount && Addr >= GroupEnd) {
      FinishGroup();
      GroupCount = 0;
      GroupEnd = 0;
      NeedsBacking = false;
      GroupUsesOriginalAddress = false;
    }
    if (!GroupCount)
      GroupBase = Addr;
    else
      NeedsBacking = true;
    GroupEnd = std::max(GroupEnd, End);
    GroupUsesOriginalAddress |= Obj.UsesOriginalAddress;
    ++GroupCount;
    // An object less aligned in the image than an access there requires
    // keeps that residue in bytes padded to the alignment: the access
    // faults in C as in the image.
    NeedsBacking |=
        Obj.Declared || Obj.MemoryWidths.size() > 1 || Obj.IndexedBytes ||
        Obj.HeaderBytes ||
        (Obj.HoldsPointers && !Obj.PointsTo && Size > PointerBytes) ||
        (Obj.alignment() > 1 && Addr % Obj.alignment());
    for (uint16_t Width : Obj.MemoryWidths)
      NeedsBacking |= Width && (Width & (Width - 1)) != 0;
  }
  FinishGroup();
  addImageBaseBacking();
  addObjectExternBackings();
  addOriginalImageStorage();
  va_t Reached = 0;
  for (const ImageBacking &Backing : ImageBackings) {
    ImageBackingsOverlap |= Backing.Base < Reached;
    Reached = std::max(Reached, Backing.End);
  }
}

void HighCWriter::noteFunctionAddress(va_t Addr,
                                      const std::vector<HighFunc> &Funcs,
                                      bool ProvenCodeAddress) {
  if (FunctionAddressNames.count(Addr))
    return;
  for (const HighFunc &Func : Funcs)
    if (Func.Entry == Addr && !Func.Name.empty()) {
      mips::requireNumericCodePointerSource(Opts.Image, Addr);
      FunctionAddressNames.emplace(Addr,
                                   FunctionAddressTarget{Func.Name, &Func});
      AddressTakenDefinitions.insert(&Func);
      return;
    }
  // A function the image names; this output declares it, by the name it is
  // listed under where several functions share the symbol's.
  const HighCImageFunctionSymbols &Symbols = imageFunctionSymbols();
  std::string Name;
  if (const auto Found = Symbols.find(Addr); Found != Symbols.end())
    Name = Opts.Image->functionListName(Addr, Found->second->Name);
  if (ProvenCodeAddress && Dbg &&
      !Opts.Image->LoadOnlyFunctionEntries.empty() &&
      isSynthesizedFuncName(Name))
    if (const auto Public = Dbg->functionName(Addr))
      Name = *Public;
  if (!Name.empty()) {
    mips::requireNumericCodePointerSource(Opts.Image, Addr);
    FunctionAddressNames.emplace(Addr, FunctionAddressTarget{Name});
    AddressTakenFunctions.insert(std::move(Name));
  }
}

std::string HighCWriter::functionAddressIdentifier(
    const FunctionAddressTarget &Target) const {
  if (const auto Alias = FunctionAddressAliases.find(Target.Symbol);
      !Target.Definition && Alias != FunctionAddressAliases.end())
    return Alias->second;
  return Target.Definition ? functionIdentifier(*Target.Definition)
                           : functionIdentifier(Target.Symbol);
}

bool HighCWriter::imageFunctionOwnsLinkIdentifier(llvm::StringRef Name) {
  if (SharedImageFunctionNames &&
      sameFunctionLinkNames(*Opts.Image, Opts.Format, Opts.TheArch))
    return SharedImageFunctionNames->contains({Name.data(), Name.size()});
  if (SharedFunctionLinkNames)
    return SharedFunctionLinkNames->contains(Name);
  if (!ImageFunctionLinkNames) {
    ImageFunctionLinkNames.emplace();
    for (const Symbol &Symbol : Opts.Image->Symbols)
      if (Symbol.IsFunc && !Symbol.Name.empty())
        ImageFunctionLinkNames->insert(
            cNameOfSymbol(Symbol.Name, Opts.Format, Opts.TheArch).str());
  }
  return ImageFunctionLinkNames->contains(Name);
}

void HighCWriter::writeImageObjects() {
  writeImageBaseDeclaration();
  writeObjectExternDeclarations();
  // The original loaded image storage, declared as LLVM C declares it, so
  // that units of either view link to the one array its provider supplies.
  if (OriginalImageStorage) {
    const std::string Symbol =
        "unk_" + llvm::utohexstr(OriginalImageStorage->Base);
    if (Opts.EmitComments || readsRustOriginalImageStorage())
      OS << "/* neverd.image: 0x" << llvm::utohexstr(OriginalImageStorage->Base)
         << " (original loaded image storage) */\n";
    OS << "extern uint8_t " << OriginalImageStorage->Name << "["
       << OriginalImageStorage->End - OriginalImageStorage->Base << "]";
    if (OriginalImageStorage->Name != Symbol)
      OS << " __asm__(\"" << Symbol << "\")";
    OS << ";\n";
    if (readsRustOriginalImageStorage()) {
      std::set<va_t> Addresses;
      for (const auto &[Addr, Obj] : ImageObjects)
        if (Obj.AddressTaken || !Obj.MemoryWidths.empty())
          Addresses.insert(Addr);
      OS << originalImageCodeSlotsNote(*Opts.Image, Dbg, Addresses,
                                       pointerBytes(Opts.TheArch))
         << originalImageDataSlotsNote(*DataSymbolBindings, Addresses);
    }
  }
  for (const auto &[Base, Object] : OriginalMemoryObjects) {
    (void)Base;
    const auto &[Storage, Name] = Object;
    std::string Initializer;
    uint64_t Count = 0;
    const auto Append = [&](uint8_t Byte) {
      if (Count++ % ImageWordsPerLine == 0)
        Initializer += kOriginalMemoryCIndent;
      Initializer += llvm::formatv(kOriginalMemoryCByte, unsigned(Byte)).str();
    };
    for (uint64_t I = 0; I < Storage.Pad; ++I)
      Append(0);
    for (uint8_t Byte : Storage.Bytes)
      Append(Byte);
    OS << llvm::formatv(kOriginalMemoryCStorage,
                        limits::kMaxEmbeddedDataAlignment, Name,
                        Storage.Pad + Storage.Bytes.size(), Initializer);
  }
  for (va_t Slot : UsedDataBindings) {
    const auto &Binding = DataSymbolBindings->at(Slot);
    if (Binding.Definition || ExternalDataNames.count(Binding.Name))
      continue;
    // A function's alias says it names code: `neverd_code_malloc`.
    const char *Kind = Binding.Function ? "neverd_code" : "neverd_data";
    const auto Identifier = GlobalIdentifierAllocator.allocate(
        std::string(Kind) + "_" + Binding.Name, Kind);
    ExternalDataNames.emplace(Binding.Name, Identifier);
    // An untyped byte alias binds the linker's identity without inventing a
    // source type or colliding with declarations such as stdio's stdout.
    OS << "extern unsigned char " << Identifier << "[] __asm__(\"";
    OS.write_escaped(Binding.Name);
    OS << "\")";
    if (Binding.Weak)
      OS << " __attribute__((weak))";
    OS << ";\n";
    if (!Binding.Weak)
      continue;
    // The symbol is one to the linker however many declarations name it,
    // and a compiler takes its linkage from the first it meets. The unit's
    // calls declared the function without saying its address may be null,
    // so that met first, the test of the alias would be taken for decided:
    // the callee's declaration again, weak, says it for both.
    for (const auto &[Callee, Sources] : ExternalCallSources) {
      // A builtin or an intrinsic has no declaration to say it again of.
      if (!Sources.count(Binding.Name) || !UnitCallTargets.count(Callee) ||
          DefinedFunctionsByIdentifier.count(Callee) ||
          ImportSlotIdentifiers.count(Callee) ||
          CIntrinsicNames.count(Callee) ||
          llvm::StringRef(Callee).starts_with("__builtin_"))
        continue;
      const auto Declared = ExternalFunctionIdentifiers.find(Callee);
      const std::string &Spelled = Declared != ExternalFunctionIdentifiers.end()
                                       ? Declared->second
                                       : Callee;
      OS << "extern __typeof__(" << Spelled << ") " << Spelled
         << " __attribute__((weak));\n";
    }
  }
  if (ImageObjects.empty())
    return;
  // Two separately translated functions may return pointers into the
  // same anonymous table. Give complete, immutable ELF and Mach-O arrays one
  // link identity. A fragment, named object or relocated slot can have a
  // different storage contract in another unit.
  const auto ShareBytes = [&](const ImageBacking &Backing) {
    if (Opts.WholeProgram ||
        (Opts.Format != BinaryFormat::ELF && !Opts.Image->isMachO()) ||
        Backing.Align != 1 || Opts.Image->IsRelocatable)
      return false;
    const auto First = ImageObjects.find(Backing.Base);
    if (First == ImageObjects.end() || !First->second.Name.empty())
      return false;
    const auto Stretch = dataStretchAt(Backing.Base);
    if (!Stretch || Stretch->Stated || Stretch->Begin != Backing.Base ||
        Stretch->End != Backing.End)
      return false;
    const unsigned Width = Opts.Image->getPointerSize();
    return Width && !hasRelocationProvenanceIn(
                        *Opts.Image,
                        Backing.Base >= Width ? Backing.Base - (Width - 1) : 0,
                        Backing.End, SharedRelocations);
  };
  for (const ImageBacking &Backing : ImageBackings) {
    if (!Backing.Words.empty() || Backing.Header || Backing.External ||
        Backing.Declared)
      continue;
    if (Backing.UsesOriginalAddress) {
      OS << "#define " << Backing.Name << " ((unsigned char *)(uintptr_t)0x"
         << llvm::utohexstr(Backing.Base)
         << "ULL) /* original image, unknown extent */\n";
      continue;
    }
    const bool Authenticated = Opts.Image->hasMachOAuthenticatedPointerIn(
        Backing.Base, Backing.End - Backing.Base);
    // A loader-filled slot can have no file relocation and live in an
    // otherwise read-only array. Its backing must accept the runtime
    // value, including when a view starts inside the slot.
    const auto Size = Backing.End - Backing.Base;
    const bool ReadOnly =
        !Authenticated &&
        Opts.Image->readOnlyAfterRelocations(Backing.Base, Size) &&
        !overlapsRuntimeCallablePointerSlot(*Opts.Image, Backing.Base, Size,
                                            SharedRelocations);
    // Keep the view's image annotation and sized initializer together.
    if (ReadOnly && ShareBytes(Backing))
      OS << "extern const unsigned char " << Backing.Name
         << "[] __asm__(\"neverd.ro." << llvm::utohexstr(Backing.Base) << "."
         << llvm::utohexstr(Backing.End)
         << "\") __attribute__((weak, visibility(\"hidden\")));\n";
    if (Opts.EmitComments)
      OS << "/* neverd.image: 0x" << llvm::utohexstr(Backing.Base) << " .. 0x"
         << llvm::utohexstr(Backing.End) << backingReadable(Backing) << " */\n";
    if (Backing.Align > 1)
      OS << "_Alignas(" << Backing.Align << ") ";
    if (Authenticated)
      OS << "extern ";
    // Passing an address to a callee that tries a write must still fault
    // when the entire mapped array is read-only after relocation.
    else if (ReadOnly)
      OS << "const ";
    OS << "unsigned char " << Backing.Name << "["
       << Backing.Pad + (Backing.End - Backing.Base) << "]";
    if (!Authenticated)
      writeBackingBytes(Backing);
    OS << ";\n";
  }
  // Every object has its name before any initializer names it.
  for (auto &[Addr, Obj] : ImageObjects) {
    if (imageBackingAddress(Addr) || !Obj.Name.empty())
      continue;
    // As the listing names it: a slot the loader relocates a pointer into,
    // or one the code only calls through; the code's reads give a slot it
    // loads a callee from their width.
    const auto *Widths = Opts.dataAccessWidths();
    const bool PointerSlot =
        isCodeInitializer(*Opts.Image, Addr) ||
        isDataInitializer(*Opts.Image, Addr) ||
        (Obj.CallSlot && !(Widths && Widths->at(Addr).has_value()));
    // A slot that exists to hold a symbol's address is named for it; a
    // data word an absolute relocation binds is a variable or an entry of
    // its own, named as the listing names it.
    const auto Binding = DataSymbolBindings->find(Addr);
    const bool Cell =
        Binding != DataSymbolBindings->end() && !Binding->second.Word;
    Obj.Name = GlobalIdentifierAllocator.allocate(
        Cell ? "got_" + Binding->second.Name
             : makeDataName(Addr,
                            PointerSlot || Binding != DataSymbolBindings->end(),
                            dataNameWidth(Addr, Obj)),
        "g");
  }
  ImageObjectsByName.emplace();
  for (const auto &[Addr, Obj] : ImageObjects)
    if (Obj.Type && !Obj.Name.empty())
      ImageObjectsByName->try_emplace(Obj.Name, Addr);
  // A pointer slot that names another object comes after the declarations
  // of everything it can name.
  std::vector<va_t> Deferred;
  const auto CopiedObjects = collectCopiedDataObjects(*Opts.Image);
  for (auto &[Addr, Obj] : ImageObjects) {
    if (Obj.Declared) {
      if (declaredObjectHoldsNames(Addr, Obj))
        Deferred.push_back(Addr);
      else
        writeDeclaredObject(Addr, Obj);
      continue;
    }
    // An object a C library header declares is the header's.
    if (imageBackingAddress(Addr) || !Obj.Header.empty())
      continue;
    const bool KernelBase =
        Opts.Image->AArch64LinuxKernel &&
        Opts.Image->AArch64LinuxKernel->KallsymsRelativeBase == Addr;
    if (const auto Copy = CopiedObjects.find(Addr);
        KernelBase || Copy != CopiedObjects.end()) {
      const llvm::StringRef Symbol =
          KernelBase ? "kallsyms_relative_base" : llvm::StringRef(Copy->second);
      OS << "extern " << declarationToC(Obj.Type, Obj.Name);
      if (Obj.Name != Symbol) {
        OS << " __asm__(\"";
        OS.write_escaped(Symbol);
        OS << "\")";
      }
      OS << (KernelBase ? "; /* kernel address base */\n"
                        : "; /* initialized by the dynamic loader */\n");
      continue;
    }
    const uint64_t ObjectBytes = std::max<uint64_t>(
        Obj.IndexedBytes,
        Obj.Type ? Obj.Type->Size : pointerBytes(Opts.TheArch));
    if (Opts.Image->hasMachOAuthenticatedPointerIn(Addr, ObjectBytes)) {
      OS << "extern " << declarationToC(Obj.Type, Obj.Name) << ";"
         << kArm64eAuthenticatedStorageComment << "\n";
      continue;
    }
    if (Obj.UsesOriginalAddress) {
      // Direct accesses retain their observed type without defining a short
      // replacement for the original storage.
      const auto Access = Obj.WeakType ? NdType::makeInt(1, false) : Obj.Type;
      OS << "#define " << Obj.Name << " (*(" << typeToC(NdType::makePtr(Access))
         << ")(uintptr_t)0x" << llvm::utohexstr(Addr)
         << "ULL) /* original image, unknown extent */\n";
      continue;
    }
    if (!Obj.String && !Obj.PointsTo && relocatedSlotInitializer(Addr, Obj)) {
      Deferred.push_back(Addr);
      continue;
    }
    if (Opts.EmitComments)
      OS << "/* neverd.image: 0x" << llvm::utohexstr(Addr)
         << (Obj.Readable.empty() ? "" : " ") << Obj.Readable << " */\n";
    // A definition so standalone HighC can link, with the value the image
    // holds.  LLVMC keeps `extern` because it projects LLVM `external global`.
    std::string Note;
    // As aligned as an access at its address requires, which the image's
    // address is: a less aligned one is bytes (above).
    if (Obj.alignment() > 1)
      OS << "_Alignas(" << Obj.alignment() << ") ";
    if (Obj.String) {
      const Segment *Seg = Opts.Image->getSegmentFor(Addr);
      OS << (Seg && !Seg->isWritable() ? "const " : "") << Obj.String->Element
         << " " << Obj.Name << "[";
      // The literal sizes an array that ends with the string.
      if (Obj.ArrayBytes != Obj.String->Bytes)
        OS << Obj.ArrayBytes / Obj.String->UnitBytes;
      OS << "] = " << Obj.String->Literal;
      Note = Obj.String->Note;
    } else if (Obj.PointsTo) {
      OS << "const " << Obj.PointsTo->Element << " *" << Obj.Name << " = "
         << Obj.PointsTo->Literal;
      Note = Obj.PointsTo->Note;
    } else {
      OS << declarationToC(Obj.Type, Obj.Name);
      if (auto Value = imageObjectInitializer(Addr, Obj)) {
        OS << " = " << *Value;
        if (Obj.Type && Obj.Type->Size == pointerBytes(Opts.TheArch))
          Note = relocatedTargetNote(Addr);
      }
    }
    if (Note.empty() && !Obj.String && !Obj.PointsTo && Opts.EmitComments)
      if (const auto Text = imageStringComment(Opts.Image, Addr))
        Note = *Text;
    OS << ";";
    if (Opts.EmitComments && !Note.empty())
      OS << " /* " << Note << " */";
    OS << "\n";
  }
  writePointerBackings(Deferred);
  OS << "\n";
}

void HighCWriter::writeBackingBytes(const ImageBacking &Backing) {
  // The bytes after the alignment padding are the image's; a byte it does
  // not hold is zero, and so is every byte past the last it holds, which is
  // not read.
  const uint64_t Total = Backing.Pad + (Backing.End - Backing.Base);
  const va_t Held = imageBytesEnd(Backing.Base, Backing.End);
  std::vector<uint8_t> Bytes(Backing.Pad + (Held - Backing.Base));
  for (va_t Addr = Backing.Base; Addr < Held; ++Addr)
    if (const uint8_t *Byte = Opts.Image->readVA(Addr, 1))
      Bytes[Backing.Pad + (Addr - Backing.Base)] = *Byte;
  // C zeroes what an initializer leaves out, so it stops at the last nonzero
  // byte.  A list gives the bytes in order and names an index only after
  // more zeros than it takes to write (" 0," each).
  size_t Used = Bytes.size();
  while (Used && !Bytes[Used - 1])
    --Used;
  if (!Used)
    return;
  std::vector<std::string> Elements;
  size_t ListChars = 0;
  for (size_t I = 0, Next = 0; I < Used; ++I) {
    if (!Bytes[I])
      continue;
    std::string Element = "[" + std::to_string(I) + "] = ";
    if ((I - Next) * 3 <= Element.size()) {
      Elements.insert(Elements.end(), I - Next, "0");
      Element.clear();
    }
    Elements.push_back(Element + byteListElement(Bytes[I]));
    Next = I + 1;
  }
  for (const std::string &Element : Elements)
    ListChars += Element.size() + 2;
  // A string is shorter for text, and reads as it.  C promises compilers
  // take strings of 4095 characters, and stores a NUL after them, so the
  // array needs a byte to spare (C++ and GCC's
  // -Wunterminated-string-initialization require it).
  if (Used <= ::neverd::limits::backend::kHighCEmitterImageStringMaxBytes &&
      Used < Total) {
    std::string Escaped;
    std::vector<size_t> Ends(Used);
    for (size_t I = 0; I < Used; ++I) {
      Escaped += escapeCString(
          llvm::StringRef(reinterpret_cast<const char *>(&Bytes[I]), 1));
      Ends[I] = Escaped.size();
    }
    if (Escaped.size() < ListChars) {
      // A line ends between bytes: after a NUL or a newline once it is long
      // enough, where the image's strings end, and before it runs too long.
      std::vector<std::pair<size_t, size_t>> Lines;
      size_t LineBegin = 0;
      for (size_t I = 0; I < Used; ++I) {
        const size_t PieceBegin = I ? Ends[I - 1] : 0;
        if (PieceBegin > LineBegin && Ends[I] - LineBegin > ImageLineChars) {
          Lines.emplace_back(LineBegin, PieceBegin);
          LineBegin = PieceBegin;
        }
        if ((!Bytes[I] || Bytes[I] == '\n') &&
            Ends[I] - LineBegin >= ImageStringBreakChars) {
          Lines.emplace_back(LineBegin, Ends[I]);
          LineBegin = Ends[I];
        }
      }
      if (LineBegin < Escaped.size())
        Lines.emplace_back(LineBegin, Escaped.size());
      if (Lines.size() == 1) {
        OS << " = \"" << Escaped << "\"";
        return;
      }
      OS << " =";
      for (const auto &[Begin, End] : Lines)
        OS << "\n  \"" << llvm::StringRef(Escaped).slice(Begin, End) << "\"";
      return;
    }
  }
  // A long list takes a few elements a line, so no line runs to the
  // object's size.
  const bool Wrapped = ListChars > ImageLineChars;
  OS << " = {";
  size_t Line = 0;
  for (const std::string &Element : Elements) {
    if (Wrapped && (!Line || Line + Element.size() + 2 > ImageLineChars)) {
      OS << "\n ";
      Line = 0;
    }
    OS << " " << Element << ",";
    Line += Element.size() + 2;
  }
  OS << (Wrapped ? "\n}" : " }");
}

std::string HighCWriter::backingReadable(const ImageBacking &Backing) const {
  const auto First = ImageObjects.find(Backing.Base);
  if (First == ImageObjects.end() || First->second.Readable.empty() ||
      First->second.Name !=
          (Backing.Words.empty() ? Backing.Name : Backing.Words))
    return {};
  return " " + First->second.Readable;
}

void HighCWriter::writePointerBackings(const std::vector<va_t> &Deferred) {
  // Slots that hold addresses come last: they name the objects above, and
  // each other by the declarations that come first.
  const unsigned PointerBytes = pointerBytes(Opts.TheArch);
  auto WordCount = [&](const ImageBacking &Backing) {
    return (Backing.Pad + (Backing.End - Backing.Base) + PointerBytes - 1) /
           PointerBytes;
  };
  for (const ImageBacking &Backing : ImageBackings) {
    if (Backing.Words.empty())
      continue;
    OS << "union " << Backing.Words << "_words { ";
    if (Backing.Align > PointerBytes)
      OS << "_Alignas(" << Backing.Align << ") ";
    OS << "uintptr_t w[" << WordCount(Backing) << "]; unsigned char b["
       << WordCount(Backing) * PointerBytes << "]; };\n"
       << "extern union " << Backing.Words << "_words " << Backing.Words
       << ";\n";
  }
  for (const va_t Addr : Deferred) {
    const ImageObject &Obj = ImageObjects.at(Addr);
    OS << "extern " << declarationToC(Obj.Type, Obj.Name) << ";\n";
  }
  // A slot of a stretch only a whole program's unit defines, whose target
  // the unit cannot name, holds a symbol nothing defines yet: the address
  // the image was linked at is no address of the program C builds.
  UnboundSlots.clear();
  for (const ImageBacking &Backing : ImageBackings) {
    if (Backing.Words.empty() ||
        Backing.End - Backing.Base <= limits::kMaxSingleGlobalEmbedLen)
      continue;
    for (const va_t Slot : Backing.PointerSlots) {
      if (relocatedSlotTarget(Slot))
        continue;
      const std::string Name = GlobalIdentifierAllocator.allocate(
          "neverd_unbound_" + llvm::utohexstr(Slot), "neverd_unbound");
      OS << "extern unsigned char " << Name << "[];";
      if (Opts.EmitComments)
        if (const uint8_t *Bytes = Opts.Image->readVA(Slot, PointerBytes))
          OS << " /* neverd.unbound: 0x" << llvm::utohexstr(Slot) << " holds 0x"
             << llvm::utohexstr(readPtr(Bytes, PointerBytes == 8,
                                        archLittleEndian(Opts.TheArch)))
             << " */";
      OS << "\n";
      UnboundSlots.emplace(Slot, Name);
    }
  }
  for (const va_t Addr : Deferred) {
    const ImageObject &Obj = ImageObjects.at(Addr);
    if (Obj.Declared) {
      writeDeclaredObject(Addr, Obj);
      continue;
    }
    if (Opts.EmitComments)
      OS << "/* neverd.image: 0x" << llvm::utohexstr(Addr)
         << (Obj.Readable.empty() ? "" : " ") << Obj.Readable << " */\n";
    OS << declarationToC(Obj.Type, Obj.Name) << " = "
       << *relocatedSlotInitializer(Addr, Obj) << ";\n";
  }
  for (const ImageBacking &Backing : ImageBackings) {
    if (Backing.Words.empty())
      continue;
    if (Opts.Image->hasMachOAuthenticatedPointerIn(Backing.Base,
                                                   Backing.End - Backing.Base))
      continue;
    if (Opts.EmitComments)
      OS << "/* neverd.image: 0x" << llvm::utohexstr(Backing.Base) << " .. 0x"
         << llvm::utohexstr(Backing.End) << backingReadable(Backing) << " */\n";
    OS << "union " << Backing.Words << "_words " << Backing.Words
       << " = { .w = {";
    // A long initializer takes a few words a line, so no line runs to the
    // object's size.
    const uint64_t Words = WordCount(Backing);
    const bool Wrapped = Words > ImageWordsPerLine;
    for (uint64_t I = 0; I < Words; ++I) {
      // The words before the group pad it; they hold no byte of the image.
      const va_t Slot = Backing.Base - Backing.Pad + I * PointerBytes;
      if (Wrapped && I % ImageWordsPerLine == 0)
        OS << (I ? ",\n  " : "\n  ");
      else
        OS << (I ? ", " : " ");
      // The backing lists its slots in address order.
      if (std::binary_search(Backing.PointerSlots.begin(),
                             Backing.PointerSlots.end(), Slot)) {
        if (auto Target = relocatedSlotTarget(Slot)) {
          OS << *Target;
          continue;
        }
        if (const auto Unbound = UnboundSlots.find(Slot);
            Unbound != UnboundSlots.end()) {
          OS << "(uintptr_t)" << Unbound->second;
          continue;
        }
      }
      // Bytes past the image's data, and outside the group, are zero.
      uint64_t Value = 0;
      for (unsigned Byte = 0; Byte < PointerBytes; ++Byte)
        if (Slot + Byte >= Backing.Base && Slot + Byte < Backing.End)
          if (const uint8_t *Data = Opts.Image->readVA(Slot + Byte, 1))
            Value |= uint64_t{*Data} << (8 * (archLittleEndian(Opts.TheArch)
                                                  ? Byte
                                                  : PointerBytes - Byte - 1));
      OS << (Value ? "0x" + llvm::utohexstr(Value) +
                         (PointerBytes == 8 ? "ull" : "u")
                   : std::string("0"));
    }
    OS << (Wrapped ? "\n} };\n" : " } };\n");
  }
}

std::optional<std::string> HighCWriter::stringLiteral(va_t Addr) const {
  auto [Known, Added] = StringLiterals.try_emplace(Addr);
  if (Added)
    Known->second = stringLiteralAt(Opts.Image, Dbg, Addr, false,
                                    SharedRelocations, &SymbolSizes);
  return Known->second;
}

std::optional<std::string> HighCWriter::dataSymbolAddress(va_t Slot) const {
  const auto It = DataSymbolBindings->find(Slot);
  if (It == DataSymbolBindings->end())
    return std::nullopt;
  const auto &Binding = It->second;
  std::string Address;
  if (Binding.Definition) {
    if (auto Storage = imageStorageAddress(*Binding.Definition))
      Address = *Storage;
    else if (auto Name = imageObjectName(*Binding.Definition)) {
      const auto &Obj = ImageObjects.at(*Binding.Definition);
      Address = (Obj.String ? "" : "&") + *Name;
    } else
      return std::nullopt;
  } else {
    const auto Name = ExternalDataNames.find(Binding.Name);
    if (Name == ExternalDataNames.end())
      return std::nullopt;
    Address = Name->second;
  }
  std::string Value = "(uintptr_t)" + Address;
  if (Binding.Addend)
    Value =
        "(" + Value + " + (uintptr_t)(" + std::to_string(Binding.Addend) + "))";
  return Value;
}

std::optional<std::string>
HighCWriter::immutableSlotAddress(const HighExpr &Load) const {
  if (Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load.MemoryOrdering != NdMemoryOrdering::None || !Load.Type ||
      !Opts.Image || Load.Type->Size != Opts.Image->getPointerSize())
    return std::nullopt;
  const auto Slot = constAddress(*Load.Operands[0]);
  if (!Slot)
    return std::nullopt;
  const auto It = DataSymbolBindings->find(*Slot);
  if (It == DataSymbolBindings->end() || !It->second.Immutable)
    return std::nullopt;
  return dataSymbolAddress(*Slot);
}

std::optional<std::string> HighCWriter::relocatedSlotTarget(va_t Slot) const {
  if (auto Address = dataSymbolAddress(Slot))
    return Address;
  const unsigned PointerBytes = pointerBytes(Opts.TheArch);
  const uint8_t *Bytes = Opts.Image->readVA(Slot, PointerBytes);
  if (!Bytes)
    return std::nullopt;
  va_t Target =
      readPtr(Bytes, PointerBytes == 8, archLittleEndian(Opts.TheArch));
  if (isCodeInitializer(*Opts.Image, Slot)) {
    const auto Entry = relocatedCodePointerEntry(*Opts.Image, Target);
    if (!Entry)
      throw std::invalid_argument(codePointerTagConflict(*Opts.Image));
    if (auto It = FunctionAddressNames.find(*Entry);
        It != FunctionAddressNames.end())
      return "(uintptr_t)&" + functionAddressIdentifier(It->second);
    return std::nullopt;
  }
  // The only implicit slots are the two links of a proven circular
  // head. A failed external binding is not evidence for a local link.
  if (!isDataInitializer(*Opts.Image, Slot) &&
      (DataSymbolBindings->count(Slot) ||
       (Slot != Target && Slot - Target != PointerBytes) ||
       !isX86LinuxCircularListHead(*Opts.Image, Target)))
    return std::nullopt;
  // The relocation identifies the member of a zero-based per-CPU template,
  // not a flat address. A copy of the table must still work when the user
  // of that field adds the CPU base (e.g. a GS-relative load).
  if (const auto *Seg = Opts.Image->getSegmentFor(Target);
      Seg && !Seg->VA && isLinkedPerCpuOffset(*Opts.Image, Target))
    return "0x" + llvm::utohexstr(Target) + (PointerBytes == 8 ? "ull" : "u");
  if (auto Storage = imageStorageAddress(Target))
    return "(uintptr_t)" + *Storage;
  if (auto Name = imageObjectName(Target)) {
    const auto Obj = ImageObjects.find(Target);
    const bool Array = Obj != ImageObjects.end() && Obj->second.String;
    return "(uintptr_t)" + std::string(Array ? "" : "&") + *Name;
  }
  if (auto Literal = stringLiteral(Target))
    return "(uintptr_t)" + *Literal;
  return std::nullopt;
}

std::string HighCWriter::relocatedTargetNote(va_t Slot) const {
  if (!Opts.Image->DataPtrRelocSlots.count(Slot))
    return {};
  const unsigned PointerBytes = pointerBytes(Opts.TheArch);
  const uint8_t *Bytes = Opts.Image->readVA(Slot, PointerBytes);
  if (!Bytes)
    return {};
  const va_t Target =
      readPtr(Bytes, PointerBytes == 8, archLittleEndian(Opts.TheArch));
  const ImageSymbolName Named = imageSymbolName(Target);
  // The listing names it by its symbol as the image spells it: the
  // underscore of `_IO_stdin_used` stays, though its C identifier drops it.
  if (!Named.Symbol.empty() && isPlainSymbolText(Named.Symbol) &&
      !llvm::StringRef(Named.Symbol).contains("*/"))
    return "&" + Named.Symbol;
  return Named.Raw.empty() ? std::string() : "&" + Named.Raw;
}

std::optional<std::string>
HighCWriter::relocatedSlotInitializer(va_t Addr, const ImageObject &Obj) const {
  const TypeRef &Type = Obj.Type;
  if (!Type || Type->Size != pointerBytes(Opts.TheArch) ||
      (Type->Kind != NdTypeKind::Int && Type->Kind != NdTypeKind::Ptr) ||
      (!isCodeInitializer(*Opts.Image, Addr) &&
       !isDataInitializer(*Opts.Image, Addr) &&
       !DataSymbolBindings->count(Addr)))
    return std::nullopt;
  auto Target = relocatedSlotTarget(Addr);
  if (!Target || Type->Kind == NdTypeKind::Int)
    return Target;
  return "(" + typeToC(Type) + ")" + *Target;
}

std::optional<std::string>
HighCWriter::imageObjectInitializer(va_t Addr, const ImageObject &Obj) {
  const TypeRef &Type = Obj.Type;
  // C has no 128-bit literal; the two halves make a constant expression.
  if (Type && Type->Kind == NdTypeKind::Int && !Type->IsEnum &&
      Type->Size == 16) {
    const uint8_t *Bytes = Opts.Image->readVA(Addr, 16);
    if (!Bytes)
      return std::nullopt;
    const bool Little = archLittleEndian(Opts.TheArch);
    const uint64_t Low =
        readTargetEndian<uint64_t>(Bytes + (Little ? 0 : 8), Little);
    const uint64_t High =
        readTargetEndian<uint64_t>(Bytes + (Little ? 8 : 0), Little);
    if (!Low && !High)
      return std::nullopt;
    std::string Value = "0x" + llvm::utohexstr(Low) + "ull";
    if (High)
      Value = "(unsigned __int128)0x" + llvm::utohexstr(High) + "ull << 64 | " +
              Value;
    if (!Type->IsSigned)
      return Value;
    // Both __int128 and its _BitInt(128) spelling keep the low 128 bits.
    // The GNU C fallback for bit_cast is not a file-scope constant.
    return "(" + typeToC(Type) + ")(" + Value + ")";
  }
  // A wider integer, a 256- or 512-bit constant vector, is the sum of its
  // 64-bit pieces shifted into place, a constant expression of the unsigned
  // type whose bits its conversion keeps.
  if (Type && Type->Kind == NdTypeKind::Int && !Type->IsEnum &&
      Type->Size > 16 && Type->Size % 8 == 0) {
    const uint8_t *Bytes = Opts.Image->readVA(Addr, Type->Size);
    if (!Bytes)
      return std::nullopt;
    const std::string Unsigned =
        typeToC(NdType::makeInt(Type->Size, /*Signed=*/false));
    std::string Value;
    for (unsigned Piece = Type->Size / 8; Piece-- > 0;) {
      const bool Little = archLittleEndian(Opts.TheArch);
      const unsigned Offset = Little ? Piece * 8 : Type->Size - (Piece + 1) * 8;
      const uint64_t Bits = readTargetEndian<uint64_t>(Bytes + Offset, Little);
      if (!Bits)
        continue;
      std::string Term = "(" + Unsigned + ")0x" + llvm::utohexstr(Bits) + "ull";
      if (Piece)
        Term = "(" + Term + " << " + std::to_string(Piece * 64) + ")";
      Value += (Value.empty() ? "" : " | ") + Term;
    }
    if (Value.empty())
      return std::nullopt;
    return Type->IsSigned ? "(" + typeToC(Type) + ")(" + Value + ")" : Value;
  }
  if (!Type || (Type->Size != 1 && Type->Size != 2 && Type->Size != 4 &&
                Type->Size != 8))
    return std::nullopt;
  // Bytes the image does not hold are zero, as static storage starts.
  const uint8_t *Bytes = Opts.Image->readVA(Addr, Type->Size);
  if (!Bytes)
    return std::nullopt;
  uint64_t Value = 0;
  for (unsigned I = 0; I < Type->Size; ++I)
    Value |= static_cast<uint64_t>(Bytes[I])
             << (8 * (archLittleEndian(Opts.TheArch) ? I : Type->Size - I - 1));
  if (!Value)
    return std::nullopt;
  switch (Type->Kind) {
  case NdTypeKind::Int:
    return Type->IsEnum ? std::nullopt
                        : std::optional<std::string>(constStr(Value, Type));
  case NdTypeKind::Ptr:
    return "(" + typeToC(Type) + ")" + constStr(Value);
  case NdTypeKind::Float:
    return floatConstantText(Value, Type);
  default:
    return std::nullopt;
  }
}

std::optional<std::string>
HighCWriter::floatConstantText(uint64_t Value, const TypeRef &Type) const {
  if (!Type || Type->Kind != NdTypeKind::Float ||
      (Type->Size != 4 && Type->Size != 8))
    return std::nullopt;
  if (auto Number = cFloatConstant(Value, Type->Size))
    return Number;
  // Infinities and NaNs take their bits.
  return "__builtin_bit_cast(" + typeToC(Type) + ", 0x" +
         llvm::utohexstr(Value) + (Type->Size == 4 ? "u" : "ull") + ")";
}

void HighCWriter::writeX64SyscallHelper() {
  if (!NeedsX64SyscallHelper)
    return;
  // Linux x86-64 SYSCALL uses rax for the number, then rdi/rsi/rdx/r10/r8/r9
  // for arguments. It returns rax and writes the pre-entry flags to r11.
  OS << "#if !defined(__linux__) || !defined(__x86_64__)\n"
        "#error \"neverd_x64_syscall requires Linux x86-64\"\n"
        "#endif\n"
        "static inline unsigned __int128 neverd_x64_syscall(\n"
        "    uint64_t number, uint64_t arg1, unsigned __int128 arg2_3,\n"
        "    unsigned __int128 arg4_5, uint64_t arg6) {\n"
        "    uint64_t result = number;\n"
        "    register uint64_t in_r10 __asm__(\"r10\") = (uint64_t)arg4_5;\n"
        "    register uint64_t in_r8 __asm__(\"r8\") =\n"
        "        (uint64_t)(arg4_5 >> 64);\n"
        "    register uint64_t in_r9 __asm__(\"r9\") = arg6;\n"
        "    register uint64_t out_r11 __asm__(\"r11\");\n"
        "    __asm__ volatile(\"syscall\"\n"
        "        : \"+a\"(result), \"=r\"(out_r11)\n"
        "        : \"D\"(arg1), \"S\"((uint64_t)arg2_3),\n"
        "          \"d\"((uint64_t)(arg2_3 >> 64)), \"r\"(in_r10),\n"
        "          \"r\"(in_r8), \"r\"(in_r9)\n"
        "        : \"rcx\", \"memory\", \"cc\");\n"
        "    return ((unsigned __int128)out_r11 << 64) | result;\n"
        "}\n\n";
}

void HighCWriter::writeLinuxSyscallHelpers() {
  for (Intrinsic Id : LinuxSyscallHelpers)
    if (const SyscallConvention *Convention = modeledSyscallConvention(Id))
      OS << linuxSyscallHelperDefinition(*Convention, intrinsicCName(Id));
}

void HighCWriter::writeDarwinThreadLocalHelper() {
  if (!NeedsDarwinThreadLocalHelper)
    return;
  // The thunk a thread-local variable's descriptor starts with, which dyld
  // points at tlv_get_addr, returns the address of the calling thread's copy
  // of the variable when called with the descriptor
  // (DarwinThreadLocalCalls.h).
  OS << "/* The address of the calling thread's copy of the thread-local\n"
        "   variable at descriptor, which the descriptor's thunk returns. */\n"
        "static inline uint64_t "
     << intrinsicCName(Intrinsic::DarwinThreadLocalAddress)
     << "(uint64_t descriptor) {\n"
        "    void *(*thunk)(uint64_t) =\n"
        "        *(void *(**)(uint64_t))(uintptr_t)descriptor;\n"
        "    return (uint64_t)(uintptr_t)thunk(descriptor);\n"
        "}\n\n";
}

void HighCWriter::writeX64WindowsSyscallHelper() {
  if (!NeedsX64WindowsSyscallHelper)
    return;
  // The NT system service convention puts the service number in EAX and the
  // first four arguments in R10, RDX, R8 and R9; later arguments are read
  // from the stack, whose layout C does not reproduce.  The handler returns
  // RAX and may change every volatile register, so all of them come back.
  OS << "#if !defined(_WIN64) || !defined(__x86_64__)\n"
        "#error \"neverd_x64_windows_syscall requires Windows x86-64\"\n"
        "#endif\n"
        "static inline unsigned _BitInt(384) neverd_x64_windows_syscall(\n"
        "    uint64_t number, uint64_t arg1, uint64_t arg2, uint64_t arg3,\n"
        "    uint64_t arg4) {\n"
        "    uint64_t rax = number, rdx = arg2;\n"
        "    register uint64_t r10 __asm__(\"r10\") = arg1;\n"
        "    register uint64_t r8 __asm__(\"r8\") = arg3;\n"
        "    register uint64_t r9 __asm__(\"r9\") = arg4;\n"
        "    register uint64_t r11 __asm__(\"r11\");\n"
        "    __asm__ volatile(\"syscall\"\n"
        "        : \"+a\"(rax), \"+d\"(rdx), \"+r\"(r10), \"+r\"(r8), "
        "\"+r\"(r9), \"=r\"(r11)\n"
        "        :\n"
        "        : \"rcx\", \"memory\", \"cc\");\n"
        "    unsigned _BitInt(384) result = r10;\n"
        "    result = (result << 64) | r9;\n"
        "    result = (result << 64) | r8;\n"
        "    result = (result << 64) | rdx;\n"
        "    result = (result << 64) | r11;\n"
        "    return (result << 64) | rax;\n"
        "}\n\n";
}

bool HighCWriter::isOutOfLineSEHCallback(va_t Entry) const {
  if (!OutOfLineSEHCallbacks) {
    std::set<va_t> &Callbacks = OutOfLineSEHCallbacks.emplace();
    const auto Note = [&](const ExceptionFunction &EH) {
      if (!EH.SEH)
        return;
      for (const SEHScopeRecord &Scope : EH.SEH->Scopes)
        if ((Scope.Kind == SEHScopeKind::Finally ||
             Scope.Kind == SEHScopeKind::Filter) &&
            Scope.FilterOrFinallyVA && !EH.ownsCode(Scope.FilterOrFinallyVA))
          Callbacks.insert(Scope.FilterOrFinallyVA);
    };
    // A view of the callback alone holds no parent; the image's tables name
    // it.
    if (SEHCallbackUnit)
      for (const HighFunc &Func : *SEHCallbackUnit)
        if (Func.ExceptionMetadata)
          Note(*Func.ExceptionMetadata);
    if (Opts.Image)
      for (const ExceptionFunction &EH :
           Opts.Image->ExceptionMetadata.Functions)
        Note(EH);
  }
  return OutOfLineSEHCallbacks->count(Entry) != 0;
}

std::string
HighCWriter::headerTypedefSpelling(llvm::StringRef Declaration) const {
  std::string Text = Declaration.str();
  const auto Word = [](char Ch) { return llvm::isAlnum(Ch) || Ch == '_'; };
  for (const std::string &Name : RecordDefinitions.HeaderTypedefs)
    for (llvm::StringRef Keyword : {"struct ", "union "}) {
      const std::string Tagged = (Keyword + Name).str();
      for (size_t At = Text.find(Tagged); At != std::string::npos;
           At = Text.find(Tagged, At + 1)) {
        const size_t End = At + Tagged.size();
        if ((At && Word(Text[At - 1])) ||
            (End < Text.size() && Word(Text[End])))
          continue;
        Text.erase(At, Keyword.size());
      }
    }
  return Text;
}

std::string HighCWriter::recordTypeName(llvm::StringRef Name) const {
  // A record the unit's headers name by a typedef alone has no tag there,
  // whatever a C library prototype's model calls it: `struct glob_t *`
  // declared another type than <glob.h>'s glob_t, and the unit's
  // declaration of glob contradicted the header's.
  for (const char *Keyword : {"struct ", "union "})
    if (llvm::StringRef Tagged = Name;
        Tagged.consume_front(Keyword) &&
        llvm::is_contained(RecordDefinitions.HeaderTypedefs, Tagged))
      return Tagged.str();
  return Opts.RecordTypeName ? Opts.RecordTypeName(Name) : std::string();
}

void HighCWriter::writeAll(const std::vector<HighFunc> &Funcs) {
  const auto TypeName = [this](llvm::StringRef Name) {
    return recordTypeName(Name);
  };
  CRecordNameSpelling Names(TypeName);
  c_memory::applyTargetAlignment(Opts, Opts.Image);
  // The unit spells the records it declares no typedef of, as a function or
  // an object has the name, by their tags.
  const auto TagKeyword = [this](llvm::StringRef Name) {
    return recordTagKeyword(Name);
  };
  CRecordTagSpelling Tags(TagKeyword);
  OutOfLineSEHCallbacks.reset();
  llvm::SaveAndRestore<const std::vector<HighFunc> *> CallbackUnit(
      SEHCallbackUnit, &Funcs);
  collectVirtualCallees(Funcs);
  prepareRecordDefinitions(Funcs);
  {
    // External names depend on object names, but their calls can be
    // collected while reserving the names of runtime functions.
    llvm::SmallVector<const HighExpr *, 16> ExternalCalls;
    prepareFunctionIdentifiers(Funcs, ExternalCalls);
    collectImageObjects(Funcs);
    prepareExternalFunctionIdentifiers(Funcs, ExternalCalls);
  }
  collectGoStaticClosures(Funcs);
  collectGoExceptionReferences(Funcs);
  const auto FramePointers = collectMemoryTypes(Funcs);
  discoverHiddenCxxThrowCtors(Funcs);
  auto Called = writeIncludes(Funcs, FramePointers);
  NeedsAArch64ShadowStack = Opts.TheArch == Arch::AArch64 &&
                            llvm::any_of(Funcs, [](const HighFunc &Func) {
                              return !Func.Name.empty() &&
                                     Func.ReturnProtection &&
                                     Func.ReturnProtection->ShadowCallStack;
                            });
  if (NeedsAArch64ShadowStack)
    OS << kReturnProtectionCShadowStackPrelude;
  if (WritesMISA)
    OS << riscv::MISACBegin;
  // Helpers are separate compiler functions even when spelled inline. Keep
  // their wide arithmetic from introducing unmodeled DSPControl writes too.
  const bool PreserveDSPControl =
      isMIPS(Opts.TheArch) &&
      (mips::sourcePreservesDSPControl(Opts.TheArch, Opts.Image) ||
       MIPSScalarHelpers.count({Intrinsic::MIPSReadDSPControl, 0}) ||
       MIPSScalarHelpers.count({Intrinsic::MIPSWriteDSPControl, 0}));
  const bool AvoidMSA = mips::sourceAvoidsMSA(Opts.TheArch, Opts.Image);
  if (isMIPS(Opts.TheArch))
    OS << mips::sourceCompilerCBegin(Opts.TheArch, Opts.Image,
                                     PreserveDSPControl, AvoidMSA);
  std::set<std::string> Records;
  std::function<void(const TypeRef &)> RecordType = [&](const TypeRef &Type) {
    if (Type && Type->Kind == NdTypeKind::Array) {
      RecordType(Type->ElemType);
      return;
    }
    if (!Type || Type->Kind != NdTypeKind::Struct ||
        !Type->SourceName.empty() || Type->Passing == NdRecordPassing::Complex)
      return;
    const auto Name = typeToC(Type);
    if (!Records.insert(Name).second)
      return;
    for (const auto &Field : Type->Fields)
      RecordType(Field);
    std::string Guard;
    if (Opts.EmitRecordGuards) {
      Guard = "NEVERD_SOURCE_" + llvm::StringRef(Name).drop_front(7).upper();
      OS << "#ifndef " << Guard << "\n#define " << Guard << "\n";
    }
    OS << Name << " {\n";
    for (size_t I = 0; I < Type->Fields.size(); ++I)
      OS << "    "
         << declarationToC(Type->Fields[I], "field_" + std::to_string(I))
         << ";\n";
    OS << "};\n_Static_assert(sizeof(" << Name << ") == " << Type->Size
       << ", \"source record size\");\n_Static_assert(_Alignof(" << Name
       << ") == " << Type->Alignment << ", \"source record alignment\");\n";
    for (size_t I = 0; I < Type->Fields.size(); ++I)
      OS << "_Static_assert(__builtin_offsetof(" << Name << ", field_" << I
         << ") == " << Type->FieldOffsets[I]
         << ", \"source record offset\");\n";
    if (Opts.EmitRecordGuards)
      OS << "#endif\n";
  };
  bool NeedsWin64CallStackInput = false;
  bool NeedsVmgexit = false;
  X86ScalarSystemUses ScalarSystem;
  std::set<Intrinsic> Transfers;
  UnitExpressions Helpers;
  const auto CollectHelper = [&](const HighExpr *E) {
    if (E->Kind == ExprKind::Call && isX87ContextIntrinsic(E->IntrinsicId))
      collectX87ContextHelper(*E);
    if (E->Kind == ExprKind::Undef && Win64CallStackInput::from(E->Var))
      NeedsWin64CallStackInput = true;
    if (E->IntrinsicId == Intrinsic::X86SevVmgexit)
      NeedsVmgexit = true;
    if ((Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
        isX86ScalarSystemIntrinsic(E->IntrinsicId))
      ScalarSystem.add(highX86ScalarSystemPlan(Opts.TheArch, *E));
    if (E->IntrinsicId == Intrinsic::Retf ||
        E->IntrinsicId == Intrinsic::Iret ||
        E->IntrinsicId == Intrinsic::Sysexitq ||
        E->IntrinsicId == Intrinsic::Sysretq)
      Transfers.insert(E->IntrinsicId);
    RecordType(E->Type);
    if (E->SourceCallHint) {
      RecordType(E->SourceCallHint->Signature.ReturnType);
      for (const auto &P : E->SourceCallHint->Signature.Parameters)
        RecordType(P.Type);
    }
  };
  for (const auto &Func : Funcs) {
    RecordType(Func.ReturnType);
    for (const auto &P : Func.Params)
      RecordType(P.Type);
    walkStmts(Func.Body, [&](const HighStmt &Stmt) {
      Helpers.visit(Stmt, CollectHelper);
    });
  }
  writeX87CHelpers(OS, UsesX87Extended, X87Helpers);
  if (!NeedsWin64CallStackInput)
    Opts.PrecallMemory = Win64PrecallMemory::None;
  else if (Opts.PrecallMemory == Win64PrecallMemory::None)
    OS << Win64CallStackInputPrelude;
  else {
    if (llvm::none_of(Funcs, [&](const auto &Func) {
          return Func.Entry == Opts.PrecallEntry;
        }))
      throw std::invalid_argument(
          "original_call_state requires its selected ordinary C entry");
    writeWin64PrecallReader(OS, Opts.PrecallMemory, Opts.Image);
  }
  if (NeedsVmgexit)
    OS << X86VmgexitCompilerDispatch;
  // Match the terminal helpers already exposed by LLVM C. A declaration
  // names a required external transfer; it supplies no implementation.
  for (const auto Id : Transfers) {
    const unsigned Cells =
        Id == Intrinsic::Iret ? (Opts.TheArch == Arch::X64 ? 5 : 3) : 2;
    OS << "extern __attribute__((noreturn)) void " << intrinsicCName(Id) << "(";
    for (unsigned I = 0; I < Cells; ++I)
      OS << (I ? ", " : "") << "uintptr_t";
    OS << ");\n";
  }
  if (NeedsX86SystemRegisterDispatch)
    OS << X86SystemRegisterCompilerDispatch;
  if (NeedsX86SegmentMoveDispatch)
    OS << X86SegmentMoveCompilerDispatch;
  if (NeedsX86DescriptorStateDispatch)
    OS << X86DescriptorStateCompilerDispatch;
  if (NeedsX86BoundDispatch)
    OS << X86BoundCompilerDispatch;
  if (NeedsX86Flags16Dispatch)
    OS << X86Flags16CompilerDispatch;
  ScalarSystem.writeBegin(OS);
  if (NeedsX86VirtualizationDispatch)
    OS << X86VirtualizationCompilerDispatch;
  if (NeedsX86SystemStateDispatch)
    OS << X86SystemStateCompilerDispatch;
  writeX87ContextHelpers();
  writeX86FPStateCHelpers(OS, X86FPStateHelpers);
  writeMemoryHelpers();
  writeX64SyscallHelper();
  writeX64WindowsSyscallHelper();
  writeLinuxSyscallHelpers();
  writeDarwinThreadLocalHelper();
  writeRegistrationEntryDeclarations(Funcs);
  writeForwardDecls(Funcs, std::move(Called));
  if (!StackCheckHelper.empty())
    OS << "static inline void " << StackCheckHelper << "(int intact) {\n"
       << "    if (!intact)\n"
       << "        __stack_chk_fail();\n"
       << "}\n\n";
  Published.reset();
  if (Funcs.size() == 1)
    preparePublishedRecord(Funcs.front());
  writeImageObjects();
  writeGoStaticClosures();
  WindowsConstants.writeBegin(OS);
  // Clang supplies __seg_fs on x86. When checking the same C on a
  // different host use the address space already used by the helpers.
  const bool GuardSpelling = canInlineGuardWord();
  if (GuardSpelling)
    OS << "#if defined(__clang__) && !defined(__SEG_FS)\n"
          "#pragma push_macro(\"__seg_fs\")\n"
          "#define __seg_fs __attribute__((address_space(257)))\n"
          "#endif\n";

  writeStackExitHelper(Funcs);

  // Every identifier a call can take is declared: the definitions, and each
  // copy of this writer that prints some of them, reuse callIdentifier's
  // answers.
  CallIdentifiers.emplace();
  const auto ForgetCallIdentifiers =
      llvm::make_scope_exit([this] { CallIdentifiers.reset(); });
  // The names its holds use go before the first definition that has one.
  c_stub::SEHHoldNames Declared;
  if (!writeFunctionsInParallel(Funcs))
    for (size_t I = 0; I < Funcs.size(); ++I) {
      if (Funcs[I].Name.empty())
        continue;
      auto Event = SourceRecorder ? SourceRecorder->function(Funcs[I].Entry)
                                  : std::nullopt;
      const size_t FirstAnchor =
          SourceRecorder ? SourceRecorder->positionBuffer() : 0;
      std::string Definition;
      {
        llvm::raw_string_ostream DefinitionOS(Definition);
        llvm::raw_ostream *Saved = OS.redirect(&DefinitionOS);
        const auto Restore = llvm::make_scope_exit([&] { OS.redirect(Saved); });
        writeFunction(Funcs[I]);
      }
      c_stub::declareSEHHoldNames(OS, HoldNames, Declared);
      if (SourceRecorder && SourceRecorder->recordsPositions()) {
        SourceRecorder->positionDefinition(Funcs[I].Entry, OS.tell());
        SourceRecorder->appendPositionBuffer(FirstAnchor, Definition.size(),
                                             OS.tell());
      } else if (SourceRecorder) {
        OS << SourceRecorder->definition(Funcs[I].Entry);
      }
      if (Event)
        OS << SourceRecorder->begin(*Event);
      OS << Definition;
      if (Event)
        OS << SourceRecorder->end(*Event);
      if (I + 1 < Funcs.size())
        OS << "\n";
    }
  recordSourceNames(Funcs);
  if (GuardSpelling)
    OS << "#if defined(__clang__) && !defined(__SEG_FS)\n"
          "#pragma pop_macro(\"__seg_fs\")\n"
          "#endif\n";
  WindowsConstants.writeEnd(OS);
  ScalarSystem.writeEnd(OS);
  if (WritesMISA)
    OS << riscv::MISACEnd;
  if (PreserveDSPControl || AvoidMSA)
    OS << mips::DSPSourceCEnd;
}

bool HighCWriter::writeFunctionsInParallel(const std::vector<HighFunc> &Funcs) {
  // A source recorder, a source map and the source names follow the text as
  // one pass prints it; a small unit is not worth a writer per thread,
  // unless it leaves out a definition that fails: a copy that threw starts
  // afresh, where the serial loop would go on from its broken state.
  const bool Refusing = Opts.RefusedDefinitions != nullptr;
  if (SourceRecorder || Opts.SourceMap || Opts.SourceNames ||
      (!Refusing && (Funcs.size() < limits::kMinParallelCFunctionDefinitions ||
                     workerThreadCount() < 2)))
    return false;
  std::vector<uint64_t> Weight(Funcs.size(), 0);
  for (size_t I = 0; I < Funcs.size(); ++I)
    walkStmts(Funcs[I].Body, [&](const HighStmt &) { ++Weight[I]; });
  std::vector<std::string> Texts(Funcs.size());
  std::vector<std::vector<TypeRef>> Wanted(WantedRecords ? Funcs.size() : 0);
  // Each definition notes the support files it calls into in a set of its
  // own, which the unit takes only from the definitions it keeps.
  std::vector<std::set<std::string>> Support(Opts.SupportFiles ? Funcs.size()
                                                               : 0);
  // Whether a definition needs what its holds use before it.
  std::vector<c_stub::SEHHoldNames> Holds(Funcs.size());
  std::vector<std::exception_ptr> Failures(Funcs.size());
  // The texts of the expressions the declarations printed are state each
  // definition clears before its own: clear them once instead of copying.
  PrintedIntegerTypes.clear();
  UnsignedCarrierTexts.clear();
  WiderMemberTexts.clear();
  DeclaredResultTexts.clear();
  // The caller keeps the image's linked objects without a lock, collected on
  // the first question: ask it before the threads do.
  if (Opts.Image && !Opts.WholeProgram)
    (void)linkedObjects(*Opts.Image, Opts, OwnLinkedObjects);
  parallelForEachWeighted(Weight, [&](auto Claim, size_t Total) {
    // The unit's declarations are written: each definition reads only what
    // they prepared and resets the rest, so a copy of this writer prints it
    // as the serial loop does, whichever definitions it wrote before.
    std::optional<HighCWriter> Worker(std::in_place, *this);
    const auto TagKeyword = [&Worker](llvm::StringRef Name) {
      return Worker->recordTagKeyword(Name);
    };
    CRecordTagSpelling Tags(TagKeyword);
    const auto TypeName = [this](llvm::StringRef Name) {
      return recordTypeName(Name);
    };
    CRecordNameSpelling Names(TypeName);
    for (size_t I = Claim(); I < Total; I = Claim()) {
      if (Funcs[I].Name.empty())
        continue;
      llvm::raw_string_ostream Text(Texts[I]);
      Worker->WantedRecords = WantedRecords ? &Wanted[I] : nullptr;
      Worker->Opts.SupportFiles = Opts.SupportFiles ? &Support[I] : nullptr;
      llvm::raw_ostream *Previous = Worker->OS.redirect(&Text);
      Worker->HoldNames = {};
      try {
        Worker->writeFunction(Funcs[I]);
        Worker->OS.redirect(Previous);
        Holds[I] = Worker->HoldNames;
      } catch (...) {
        Failures[I] = std::current_exception();
        // A definition that throws can leave the copy midway through its
        // state, which the serial loop never goes on from: start afresh.
        Worker.emplace(*this);
      }
    }
  });
  // The serial loop stops at the first definition that fails; a refusing
  // unit leaves out each one that threw an error it can name.
  std::vector<std::string> Refusals(Refusing ? Funcs.size() : 0);
  for (size_t I = 0; I < Funcs.size(); ++I) {
    if (!Failures[I])
      continue;
    if (!Refusing)
      std::rethrow_exception(Failures[I]);
    try {
      std::rethrow_exception(Failures[I]);
    } catch (const std::exception &Error) {
      Refusals[I] = Error.what();
    }
  }
  for (size_t I = 0; I < Funcs.size(); ++I) {
    if (Funcs[I].Name.empty())
      continue;
    if (Failures[I]) {
      Opts.RefusedDefinitions->push_back(
          {Funcs[I].Entry, Funcs[I].Name, std::move(Refusals[I])});
      continue;
    }
    c_stub::declareSEHHoldNames(OS, Holds[I], HoldNames);
    OS << Texts[I];
    if (I + 1 < Funcs.size())
      OS << "\n";
    if (WantedRecords)
      WantedRecords->insert(WantedRecords->end(), Wanted[I].begin(),
                            Wanted[I].end());
    if (Opts.SupportFiles)
      Opts.SupportFiles->insert(Support[I].begin(), Support[I].end());
  }
  return true;
}

//===----------------------------------------------------------------------===//
// Public API
//===----------------------------------------------------------------------===//

HighCImageDataObjects collectImageDataObjects(const BinaryImage &Image) {
  HighCImageDataObjects Objects;
  auto &SizedObjects = Objects.SizedObjects;
  auto &DataSymbolStarts = Objects.DataSymbolStarts;
  auto &CodeSymbolStarts = Objects.CodeSymbolStarts;
  for (const Symbol &Sym : Image.Symbols) {
    if (Sym.IsFunc) {
      CodeSymbolStarts.push_back(Sym.Addr);
      continue;
    }
    if (!isImageDataAt(Image, Sym.Addr))
      continue;
    DataSymbolStarts.push_back(Sym.Addr);
    if (Sym.Size && Sym.Size <= std::numeric_limits<va_t>::max() - Sym.Addr)
      SizedObjects.emplace_back(Sym.Addr, Sym.Size);
  }
  // Linker arrays may have one stated symbol per pointer and no symbol
  // for the array itself. Keep the complete backing when a cursor escapes.
  if (const auto &Sites = Image.X86LinuxSites)
    for (const auto &[Begin, Bytes] : Sites->PointerArrays)
      if (!Image.hasBytePatchIn(Begin, Bytes))
        SizedObjects.emplace_back(Begin, Bytes);
  llvm::sort(SizedObjects, [](const auto &A, const auto &B) {
    return A.first != B.first ? A.first < B.first : A.second > B.second;
  });
  SizedObjects.erase(std::unique(SizedObjects.begin(), SizedObjects.end(),
                                 [](const auto &A, const auto &B) {
                                   return A.first == B.first;
                                 }),
                     SizedObjects.end());
  auto &SizedObjectReach = Objects.SizedObjectReach;
  for (const auto &[Addr, Size] : SizedObjects)
    SizedObjectReach.push_back(
        std::max(SizedObjectReach.empty() ? va_t{0} : SizedObjectReach.back(),
                 Addr + Size));
  llvm::sort(DataSymbolStarts);
  DataSymbolStarts.erase(
      std::unique(DataSymbolStarts.begin(), DataSymbolStarts.end()),
      DataSymbolStarts.end());
  llvm::sort(CodeSymbolStarts);
  CodeSymbolStarts.erase(
      std::unique(CodeSymbolStarts.begin(), CodeSymbolStarts.end()),
      CodeSymbolStarts.end());
  return Objects;
}

HighCImageFunctionSymbols
collectImageFunctionSymbols(const BinaryImage &Image) {
  HighCImageFunctionSymbols Symbols;
  Symbols.reserve(Image.Symbols.size());
  for (const Symbol &Sym : Image.Symbols)
    if (Sym.IsFunc && !Sym.Name.empty())
      Symbols.try_emplace(Sym.Addr, &Sym);
  return Symbols;
}

namespace {
// An empty ELF object may have the same address as the next object in
// BSS. Only a unique named definition with a loader-verified extent can
// displace that first label, and only when naming data accesses.
bool emptyELFLabel(const BinaryImage &Image, const Symbol &S) {
  return !S.Size && !S.IsFunc && S.Origin == NameOrigin::Stated &&
         Image.isELF() && !Image.IsRelocatable &&
         !Image.ExactDataObjects.empty();
}

struct StorageAlias {
  const Symbol *Owner = nullptr;
  bool Ambiguous = false;

  void add(const Symbol &S) {
    if (!S.Size || S.IsFunc || S.IsSection || S.IsBoundaryGuess ||
        S.Origin != NameOrigin::Stated || S.Name.empty())
      return;
    if (Owner && (Owner->Name != S.Name || Owner->Size != S.Size))
      Ambiguous = true;
    Owner = &S;
  }

  bool matches(const ExactDataObjectExtent &E) const {
    return !Ambiguous && Owner && Owner->Addr == E.Base &&
           Owner->Size == E.Size &&
           E.Evidence == ExactDataObjectEvidence::ELFObjectSymbol;
  }
};
} // namespace

const Symbol *HighCWriter::imageStorageSymbolAt(va_t Addr) const {
  const auto *First = imageSymbolAt(Addr);
  if (!First || !emptyELFLabel(*Opts.Image, *First))
    return First;
  if (SharedNameIndex) {
    const auto &Aliases = SharedNameIndex->SizedELFAliases;
    const auto It = Aliases.find(Addr);
    return It == Aliases.end() ? First : It->second;
  }
  StorageAlias Alias;
  for (const auto &S : Opts.Image->Symbols)
    if (S.Addr == Addr)
      Alias.add(S);
  if (Alias.Owner &&
      llvm::any_of(Opts.Image->ExactDataObjects,
                   [&](const auto &E) { return Alias.matches(E); }))
    return Alias.Owner;
  return First;
}

static HighCImageNameIndex indexImageNames(const BinaryImage &Image,
                                           bool NamedFunctionsOnly) {
  HighCImageNameIndex Index;
  Index.NamedFunctionsOnly = NamedFunctionsOnly;
  Index.FirstExports.reserve(Image.Exports.size());
  Index.FirstSymbols.reserve(Image.Symbols.size());
  if (!NamedFunctionsOnly)
    Index.FunctionNameSymbols.reserve(Image.Symbols.size());
  llvm::DenseMap<va_t, StorageAlias> Candidates;
  for (const Export &Exp : Image.Exports)
    Index.FirstExports.try_emplace(Exp.Addr, &Exp);
  std::unordered_set<va_t> Slots;
  for (const Import &Imp : Image.Imports)
    if (Imp.IATAddr)
      Slots.insert(Imp.IATAddr);
  std::vector<llvm::StringRef> SlotPrefixes;
#define NEVERD_IMPORT_SLOT_PREFIX(FormatId, Prefix)                            \
  SlotPrefixes.push_back(Prefix);
#include "neverd/loader/SymbolDecorations.def"
  for (const Symbol &Sym : Image.Symbols) {
    Index.VirtualTables.add(Image, Sym);
    // As findSymbolAt finds: the first that is not a section's own.
    if (!Sym.IsSection) {
      const auto [First, Added] =
          Index.FirstSymbols.try_emplace(Sym.Addr, &Sym);
      if (!Added && Sym.Size && emptyELFLabel(Image, *First->second))
        Candidates[Sym.Addr].add(Sym);
      // A later stated function can outrank a synthesized first name.
      // Keep the first of equal rank, just as functionNameSymbolAt does.
      if (!Sym.Name.empty() &&
          (!NamedFunctionsOnly ||
           (!Added && BinaryImage::functionNameRank(Sym) >
                          BinaryImage::functionNameRank(*First->second)))) {
        auto [Best, Fresh] =
            Index.FunctionNameSymbols.try_emplace(Sym.Addr, &Sym);
        if (!Fresh && BinaryImage::functionNameRank(Sym) >
                          BinaryImage::functionNameRank(*Best->second))
          Best->second = &Sym;
      }
    }
    if (Slots.count(Sym.Addr))
      Index.ImportSlotSymbols[Sym.Addr].push_back(&Sym);
    if (llvm::any_of(SlotPrefixes, [&](llvm::StringRef Prefix) {
          return llvm::StringRef(Sym.Name).starts_with(Prefix);
        }))
      Index.ImportSlotNamed.try_emplace(Sym.Name, &Sym);
  }
  if (!Candidates.empty())
    for (const auto &E : Image.ExactDataObjects)
      if (auto It = Candidates.find(E.Base);
          It != Candidates.end() && It->second.matches(E))
        Index.SizedELFAliases.try_emplace(E.Base, It->second.Owner);
  return Index;
}

HighCImageNameIndex collectImageNameIndex(const BinaryImage &Image) {
  return indexImageNames(Image, false);
}

std::string HighCImageNameIndex::functionNameAt(const BinaryImage &Image,
                                                va_t Addr) const {
  // As BinaryImage::getFunctionNameAt reads the image.
  if (const auto Exp = FirstExports.find(Addr);
      Exp != FirstExports.end() && !Exp->second->Name.empty())
    return Exp->second->Name;
  if (const auto Best = FunctionNameSymbols.find(Addr);
      Best != FunctionNameSymbols.end())
    return Image.functionListName(Addr, Best->second->Name);
  if (NamedFunctionsOnly)
    if (const Symbol *First = symbolAt(Addr))
      return Image.functionListName(Addr, First->Name);
  return (kAutoFuncPrefix + llvm::utohexstr(Addr)).str();
}

std::unordered_set<std::string_view>
collectImageFunctionLinkNames(const BinaryImage &Image, BinaryFormat Format,
                              Arch Target) {
  std::unordered_set<std::string_view> Names;
  Names.reserve(Image.Symbols.size());
  for (const Symbol &Sym : Image.Symbols)
    if (Sym.IsFunc && !Sym.Name.empty()) {
      const llvm::StringRef Name = cNameOfSymbol(Sym.Name, Format, Target);
      Names.emplace(Name.data(), Name.size());
    }
  return Names;
}

void HighCEmitter::prepareImageFunctionNames(const BinaryImage &Image) {
  PreparedImage = nullptr;
  PreparedRelocations =
      std::make_shared<const RelocationProvenanceIndex>(Image);
  PreparedImageFunctionNames = collectImageFunctionNameViews(Image);
  PreparedDataObjects = collectImageDataObjects(Image);
  const bool NamedFunctionsOnly =
      llvm::all_of(Image.Symbols, [](const Symbol &S) {
        return S.IsFunc && !S.IsSection && !S.Name.empty();
      });
  PreparedNameIndex = indexImageNames(Image, NamedFunctionsOnly);
  PreparedFunctionSymbols = NamedFunctionsOnly
                                ? HighCImageFunctionSymbols{}
                                : collectImageFunctionSymbols(Image);
  PreparedImageFunctionLinkNames.clear();
  PreparedDataSymbolBindings.reset();
  if (!sameFunctionLinkNames(Image, Image.Format, Image.Arch))
    for (const Symbol &Symbol : Image.Symbols)
      if (Symbol.IsFunc && !Symbol.Name.empty())
        PreparedImageFunctionLinkNames.insert(
            cNameOfSymbol(Symbol.Name, Image.Format, Image.Arch));
  PreparedDataSymbolBindings =
      std::make_shared<const std::map<va_t, DataSymbolBinding>>(
          collectDataSymbolBindings(Image));
  PreparedImage = &Image;
}

bool HighCEmitter::emit(const std::vector<HighFunc> &Funcs,
                        llvm::raw_ostream &Out, const CEmitterOptions &Opts,
                        DebugContext *Dbg) {
  if (Opts.SourceMap)
    Opts.SourceMap->Variables.clear();
  // Check the complete supplied IR before source-only hiding or preparation
  // can discard an unreachable or malformed environment requirement.
  const bool Portable =
      PortableInterface && Funcs.size() == 1 && &Funcs.front() == PortableBody;
  HighExprSet Seen;
  std::optional<AArch64ImmediateHighBases> MemoryBases;
  const HighStmt *RequirementStatement = nullptr;
  std::function<void(const ExprPtr &)> CheckRequirement;
  CheckRequirement = [&](const ExprPtr &Expr) {
    if (!Expr || !Seen.insert(Expr.get()).second)
      return;
    if (Expr->Kind == ExprKind::Call &&
        mips::requiresSystemState(Expr->IntrinsicId)) {
      if (!mipsScalarHighShapeIsValid(*Expr, Opts.TheArch))
        throw std::runtime_error(mips::kMalformedScalar);
      throw std::runtime_error(mips::kStatefulSourceUnsupported);
    }
    if (isAArch64AddressMemoryIntrinsic(Expr->IntrinsicId)) {
      if (Opts.TheArch != Arch::AArch64 ||
          !aarch64AddressMemoryHighShapeIsValid(*Expr))
        throw std::invalid_argument(kAddressMemoryMalformed);
      const auto Instruction = *aarch64AddressMemoryInstruction(
          Expr->Operands[kAddressMemoryWordOperand]->ConstVal);
      const auto &Base = Expr->Operands[kAddressMemoryBaseOperand];
      // An image frame is not a raw SP. A stack-origin access fails closed
      // at its address later; refusing it here would drop the recovered
      // body. A non-stack immediate still needs a proved image span.
      if (Opts.Image && !Instruction.stackBase() &&
          !Instruction.hasRegisterIndex() &&
          !MemoryBases->supports(*Opts.Image, Instruction, *Base,
                                 RequirementStatement))
        throw std::invalid_argument(kAddressMemoryImmediateImageUnsupported);
      if (const char *Reason = Instruction.sourceBaseFailure(
              Opts.Image != nullptr,
              Instruction.stackBase() && !Opts.Image &&
                  MemoryBases->supportsRawSP(*Base, RequirementStatement)))
        if (!Opts.Image || Reason != kAddressMemorySPUnsupported)
          throw std::invalid_argument(Reason);
    }
    if (isAArch64WritebackMemoryIntrinsic(Expr->IntrinsicId)) {
      if (Opts.TheArch != Arch::AArch64 ||
          !aarch64WritebackMemoryHighShapeIsValid(*Expr))
        throw std::invalid_argument(kWritebackMalformed);
      const auto Instruction = *aarch64WritebackMemoryInstruction(
          Expr->Operands[kWritebackWordOperand]->ConstVal);
      const auto &Base = Expr->Operands[kWritebackBaseOperand];
      if (const char *Reason = Instruction.sourceBaseFailure(
              Opts.Image != nullptr,
              Instruction.stackBase() && !Opts.Image &&
                  MemoryBases->supportsRawSP(*Base, RequirementStatement)))
        if (!Opts.Image || Reason != kAddressMemorySPUnsupported)
          throw std::invalid_argument(Reason);
      if (Opts.Image && !Instruction.stackBase() &&
          !MemoryBases->supports(*Opts.Image, Instruction,
                                 *Expr->Operands[kWritebackBaseOperand],
                                 RequirementStatement))
        throw std::invalid_argument(kAddressMemoryImmediateImageUnsupported);
    }
    if (isAArch64PAuthLoadIntrinsic(Expr->IntrinsicId)) {
      if (Opts.TheArch != Arch::AArch64 ||
          !aarch64PAuthLoadHighShapeIsValid(*Expr))
        throw std::invalid_argument(kPAuthLoadMalformed);
      const auto Instruction =
          *aarch64PAuthLoadInstruction(Expr->Operands[1]->ConstVal);
      if (const char *Reason = Instruction.sourceBaseFailure(
              Opts.Image != nullptr,
              Instruction.stackBase() && !Opts.Image &&
                  MemoryBases->supportsRawSP(*Expr->Operands[0],
                                             RequirementStatement)))
        throw std::invalid_argument(Reason);
    }
    if (Expr->IntrinsicId == Intrinsic::Eret &&
        (Opts.TheArch != Arch::AArch64 ||
         !aarch64ExceptionReturnShapeIsValid(
             Expr->IntrinsicId, Expr->Operands.size() + 1,
             Expr->Type ? Expr->Type->Size : 0)))
      throw std::invalid_argument(kAArch64ExceptionReturnMalformed);
    if (const char *Reason =
            x86NonlocalControlTransferReason(Expr->IntrinsicId))
      throw std::invalid_argument(Reason);
    if (isPortableX87Intrinsic(Expr->IntrinsicId) && !Portable)
      throw std::invalid_argument(
          "portable x87 helpers require a prepared emission entry");
    if (isRawAnalysisIntrinsicId(static_cast<uint64_t>(Expr->IntrinsicId)) ||
        Expr->IntrinsicId == Intrinsic::ArchitecturalValueV1)
      throw std::invalid_argument(
          "raw environment requirement has no C runtime contract");
    Expr->forEachChildExpr(CheckRequirement);
  };
  // A unit that names the definitions it leaves out leaves out a function
  // whose requirements fail, as the pipeline leaves out one it refused: no
  // rendering reads it, and its callers call it as one outside the unit.
  // Recorded positions, a source map and source names follow one pass's
  // text, and structured exception syntax writes funclets inside their
  // parents, so those units fail at the first failure, as they do for a
  // function without a definition of its own or one whose body fills
  // another's `__finally`.
  const bool LeavesOut = Opts.RefusedDefinitions && !Opts.SourceMap &&
                         !Opts.SourceNames && !Opts.StructuredExceptionSyntax;
  std::set<va_t> FinallyBodies;
  if (LeavesOut)
    for (const HighFunc &Func : Funcs)
      if (Func.ExceptionMetadata && Func.ExceptionMetadata->SEH)
        for (const SEHScopeRecord &Scope : Func.ExceptionMetadata->SEH->Scopes)
          if (Scope.Kind == SEHScopeKind::Finally)
            FinallyBodies.insert(Scope.FilterOrFinallyVA);
  std::vector<CEmitterOptions::RefusedDefinition> Unmet;
  std::vector<bool> LeftOut(Funcs.size(), false);
  // An ELF image's entry for an import in its procedure linkage table is the
  // linker's, not the program's: every call of it is the import's, by the
  // import's name, and the link of the rebuilt program makes its own. A
  // whole program's unit leaves it out as it leaves out a PE veneer, with no
  // note, where it wrote one function a stub, hundreds in a C++ program:
  // each called a name nothing defined, so no such program linked again,
  // and one whose import returns in two registers failed its conversion.
  // It stays readable on its own.
  if (Opts.WholeProgram && Funcs.size() > 1 && Opts.Image &&
      Opts.Image->isELF()) {
    for (size_t I = 0; I < Funcs.size(); ++I) {
      const HighFunc &F = Funcs[I];
      if (!isSynthesizedFuncName(F.Name) || Opts.userName(F.Entry) ||
          Opts.Image->findExportAt(F.Entry) ||
          !Opts.Image->statedFunctionNameAt(F.Entry).empty())
        continue;
      const Import *Imported = Opts.Image->findImportStubAt(F.Entry);
      if (Imported && !Imported->Name.empty())
        LeftOut[I] = true;
    }
  }
  const auto Check = [&](size_t I, const auto &Requirements) {
    try {
      Requirements(Funcs[I]);
    } catch (const std::exception &Error) {
      if (!LeavesOut || Funcs[I].Name.empty() ||
          FinallyBodies.count(Funcs[I].Entry))
        throw;
      Unmet.push_back({Funcs[I].Entry, Funcs[I].Name, Error.what()});
      LeftOut[I] = true;
    }
  };
  for (size_t I = 0; I < Funcs.size(); ++I) {
    if (LeftOut[I])
      continue;
    Check(I, [&](const HighFunc &Func) {
      if (!Func.ConversionFailure.empty())
        throw std::invalid_argument("HighIR conversion failed: " +
                                    Func.ConversionFailure);
      if (Func.ReturnProtection && Opts.TheArch != Arch::AArch64)
        throw std::invalid_argument(
            "AArch64 return protection requires AArch64 source emission");
      Seen.clear();
      if (Opts.TheArch == Arch::AArch64)
        MemoryBases.emplace(Func);
      walkStmts(Func.Body, [&](const HighStmt &Stmt) {
        RequirementStatement = &Stmt;
        Seen.clear();
        forEachExprAndFilter(Stmt, CheckRequirement);
      });
    });
  }
  for (size_t I = 0; I < Funcs.size(); ++I)
    if (!LeftOut[I])
      Check(I, [&](const HighFunc &Func) {
        if (Func.SourceTypeHint &&
            (hasIndirectSourceParameters(*Func.SourceTypeHint) ||
             (hasSwiftErrorResult(*Func.SourceTypeHint) &&
              !isSwiftErrorEntryProjected(Func, Opts.TheArch))))
          throw std::invalid_argument("Indirect record or error-register "
                                      "source entries need a projection proof");
      });
  // A PE import library supplies the definition of its named linker veneer.
  // Keep it inspectable on its own. In a whole translation unit it is an
  // external declaration, so linking the original import library supplies
  // exactly one definition and the caller still reaches the imported API.
  if (Opts.WholeProgram && Funcs.size() > 1 && Opts.Image &&
      Opts.Format == BinaryFormat::COFF && Opts.TheArch == Arch::AArch64 &&
      !Opts.Image->ImportStubIndices.empty()) {
    for (size_t I = 0; I < Funcs.size(); ++I) {
      const HighFunc &F = Funcs[I];
      if (!Opts.Image->ImportStubIndices.contains(F.Entry) ||
          Opts.userName(F.Entry) || Opts.Image->findExportAt(F.Entry) ||
          !Opts.Image->statedFunctionNameAt(F.Entry).empty())
        continue;
      const Import *Imported = Opts.Image->findImportStubAt(F.Entry);
      if (Imported && !Imported->Name.empty() &&
          (F.Name == Imported->Name || isSynthesizedFuncName(F.Name)))
        LeftOut[I] = true;
    }
  }
  // The records the code reads members of through others, as
  // `l->head->child` reads a node, which only a rendering finds: each
  // rendering asks the local types for those an earlier one found.
  std::vector<TypeRef> Extra;
  std::set<std::string> Asked;
  // Literal checks consult relocation ranges. Share one immutable index
  // across the definitions and source-map renderings of this unit.
  const bool Prepared = Opts.Image && Opts.Image == PreparedImage;
  std::optional<RelocationProvenanceIndex> UnitRelocations;
  const auto *Relocations = Prepared ? PreparedRelocations.get() : nullptr;
  if (!Prepared && Opts.Image && Funcs.size() > 1)
    Relocations = &UnitRelocations.emplace(*Opts.Image);
  auto RenderOnce = [&](llvm::raw_ostream &OS, CSourceRecorder *Recorder,
                        std::vector<TypeRef> *Wanted = nullptr,
                        std::set<std::string> *Support = nullptr) {
    // The definitions the unit leaves out are those whose requirements
    // failed, then those of the text it keeps.
    if (Opts.RefusedDefinitions)
      *Opts.RefusedDefinitions = Unmet;
    std::vector<HighFunc> Working;
    Working.reserve(Funcs.size());
    for (size_t I = 0; I < Funcs.size(); ++I)
      if (!LeftOut[I])
        Working.push_back(Funcs[I]);
    // MSVC SEH `__try`/`__finally` is plain C, so a termination handler's body
    // fills its `__finally` in the plain-C view as well as the C++ one.
    attachSEHFinallyBodies(Working, Opts.TheArch);
    // Each callback also prints alone, reading its parent through the frame
    // the runtime passes it.
    spellSEHCallbackFrames(Working, Opts.TheArch);
    if (Opts.StructuredExceptionSyntax) {
      attachCxxFuncletBodies(Working);
      for (HighFunc &Func : Working) {
        attachCxxObjectActionCalls(Func, Opts.TheArch);
        attachItaniumHandlerBodies(Func);
        if (Func.StructuredExceptionRegions)
          eliminateHighDeadPhiCopies(Func);
      }
    }
    // The prepared names use the image's own format and architecture, which
    // is what cNameOfSymbol reads. Another format on the same image builds
    // its names for that emission.
    const bool SharedLinkNames = Prepared &&
                                 Opts.Format == PreparedImage->Format &&
                                 Opts.TheArch == PreparedImage->Arch;
    HighCWriter W(
        OS, Opts, Dbg, true, Prepared ? &PreparedImageFunctionNames : nullptr,
        Recorder, Prepared ? &PreparedDataObjects : nullptr,
        !Prepared                              ? nullptr
        : PreparedNameIndex.NamedFunctionsOnly ? &PreparedNameIndex.FirstSymbols
                                               : &PreparedFunctionSymbols,
        SharedLinkNames ? &PreparedImageFunctionLinkNames : nullptr,
        Prepared ? PreparedDataSymbolBindings.get() : nullptr,
        Portable ? PortableInterface : nullptr,
        Prepared ? &PreparedNameIndex : nullptr, Relocations);
    W.ExtraRecords = Extra;
    W.WantedRecords = Wanted;
    W.Opts.SupportFiles = Support;
    W.prepareFunctionReturns(Working);
    W.writeAll(Working);
  };
  // The declarations of a unit are made from every definition's calls, and
  // two definitions can disagree on a callee they share: the record it
  // returns in registers, which one reads whole and another in part. The
  // writer names the definitions that disagree (HighCDefinitionsRefused). A
  // unit that leaves definitions out leaves those out too, with the others
  // its requirements failed, and is written again without them: one
  // disagreement refused every function of a Rust program's unit before.
  auto Render = [&](llvm::raw_ostream &OS, CSourceRecorder *Recorder,
                    std::vector<TypeRef> *Wanted = nullptr,
                    std::set<std::string> *Support = nullptr) {
    // A unit that leaves nothing out fails on the first, as it did.
    const auto First = [](const HighCDefinitionsRefused &Refused) {
      return std::runtime_error(Refused.Definitions.empty()
                                    ? std::string(Refused.what())
                                    : Refused.Definitions.front().Reason);
    };
    if (!LeavesOut) {
      try {
        RenderOnce(OS, Recorder, Wanted, Support);
      } catch (const HighCDefinitionsRefused &Refused) {
        throw First(Refused);
      }
      return;
    }
    for (;;) {
      // What a rendering that fails wrote, noted and called into is not the
      // unit's.
      std::string Text;
      llvm::raw_string_ostream TextOS(Text);
      if (Wanted)
        Wanted->clear();
      if (Support)
        Support->clear();
      try {
        RenderOnce(TextOS, Recorder, Wanted, Support);
        OS << Text;
        return;
      } catch (const HighCDefinitionsRefused &Refused) {
        bool Any = false;
        for (const auto &Definition : Refused.Definitions)
          for (size_t I = 0; I < Funcs.size(); ++I)
            if (!LeftOut[I] && Funcs[I].Entry == Definition.Entry &&
                Funcs[I].Name == Definition.Name &&
                !FinallyBodies.count(Funcs[I].Entry)) {
              LeftOut[I] = true;
              Unmet.push_back(Definition);
              Any = true;
              break;
            }
        // One it cannot leave out fails the unit, as before.
        if (!Any)
          throw First(Refused);
      }
    }
  };
  // Whether rendering number \p Pass notes records for the next; and whether
  // \p Wanted, what one noted, asks for a record none asked for before.
  const auto Collects = [&](unsigned Pass) {
    return Opts.RecordDefinitions && Opts.EmitIncludes &&
           Pass + 1 < limits::kMaxHighCRecordDefinitionRenders;
  };
  const auto Grew = [&](std::vector<TypeRef> &Wanted) {
    bool Any = false;
    for (TypeRef &Record : Wanted)
      if (Asked.insert(Record->SourceName).second) {
        Extra.push_back(std::move(Record));
        Any = true;
      }
    return Any;
  };
  // Only the final spelling tells us whether the unit uses a bit cast.
  // Prefix it after all recordings have agreed, without another render or
  // a copy of the source. Maps use byte offsets from the start of the unit.
  const auto Write = [&](llvm::StringRef Text) {
    if (Text.contains(c_bit_cast::BitCastCallPrefix)) {
      const auto Prefix = c_bit_cast::BitCastCPrelude;
      Out << Prefix;
      if (auto *Map = Opts.SourceMap) {
        const auto Shift = [&](CSourceSpan &Span) {
          Span.Begin += Prefix.size();
          Span.End += Prefix.size();
        };
        for (auto &Definition : Map->Definitions)
          Definition.Begin += Prefix.size();
        for (auto &Region : Map->Regions)
          for (auto &Span : Region.Spans)
            Shift(Span);
        for (auto &Anchor : Map->Anchors)
          Shift(Anchor.Span);
        for (auto &Zero : Map->FrameZeros)
          Shift(Zero.Span);
      }
    }
    Out << Text;
  };
  // The support files the kept text calls into: those of the rendering that
  // printed it.
  std::set<std::string> Support;
  if (!Opts.SourceMap) {
    std::string Text;
    for (unsigned Pass = 0;; ++Pass) {
      Text.clear();
      Support.clear();
      llvm::raw_string_ostream TextOS(Text);
      std::vector<TypeRef> Wanted;
      Render(TextOS, nullptr, Collects(Pass) ? &Wanted : nullptr, &Support);
      if (!Grew(Wanted))
        break;
    }
    if (Opts.SupportFiles)
      *Opts.SupportFiles = std::move(Support);
    Write(Text);
    return true;
  }
  std::string Ordinary;
  std::optional<CSourceRecorder> Positions;
  for (unsigned Pass = 0;; ++Pass) {
    Ordinary.clear();
    Support.clear();
    llvm::raw_string_ostream OrdinaryOS(Ordinary);
    Positions.reset();
    if (!Opts.SourceMap->Recognitions ||
        Opts.SourceMap->Recognitions->empty()) {
      try {
        Positions.emplace(*Opts.SourceMap, llvm::StringRef(),
                          CSourceRecorder::Recording::Positions);
        Positions->prepareHighSources();
      } catch (const std::exception &) {
        Positions.reset();
      }
    }
    // Position recording adds no bytes and cannot influence expression
    // spelling.  Render failures are ordinary source failures, not optional
    // mapping failures.
    std::vector<TypeRef> Wanted;
    Render(OrdinaryOS, Positions ? &*Positions : nullptr,
           Collects(Pass) ? &Wanted : nullptr, &Support);
    if (!Grew(Wanted))
      break;
  }
  // The renderings that record positions print the same text again.
  if (Opts.SupportFiles)
    *Opts.SupportFiles = std::move(Support);
  if (Positions && Positions->finishPositions(Ordinary)) {
    Write(Ordinary);
    return true;
  }
  if (!Opts.SourceMap->Recognitions || Opts.SourceMap->Recognitions->empty()) {
    // Without library evidence there is no independent coverage proof to
    // protect. Verify definition and instruction locations together instead
    // of repeating every source analysis for a library render with no events.
    CSourceRecorder Combined(
        *Opts.SourceMap, Ordinary,
        CSourceRecorder::Recording::DefinitionsAndInstructions);
    bool Mapped = false;
    try {
      Combined.prepareHighSources();
      std::string Annotated;
      llvm::raw_string_ostream AnnotatedOS(Annotated);
      Render(AnnotatedOS, &Combined);
      Mapped = Combined.finish(Annotated, Ordinary);
    } catch (const std::exception &) {
      // Independent recordings below can still recover either mapping.
    }
    if (Mapped) {
      Write(Ordinary);
      return true;
    }
    // A failed combined proof must not lose a definition or instruction map
    // that the original, independent recordings could have established.
  }
  CSourceRecorder Recorder(*Opts.SourceMap, Ordinary);
  try {
    Recorder.prepareHighSources();
    std::string Annotated;
    llvm::raw_string_ostream AnnotatedOS(Annotated);
    Render(AnnotatedOS, &Recorder);
    Recorder.finish(Annotated, Ordinary);
  } catch (const std::exception &) {
    // Mapping is optional. A failed marked rendering cannot invalidate the
    // ordinary source that was already emitted successfully above.
  }
  // Statement markers must not affect expression spelling or the independent
  // library-region coverage proof. Each private render must reproduce Ordinary.
  CSourceRecorder Instructions(*Opts.SourceMap, Ordinary,
                               CSourceRecorder::Recording::Instructions);
  try {
    Instructions.prepareHighSources();
    std::string Annotated;
    llvm::raw_string_ostream OS(Annotated);
    Render(OS, &Instructions);
    Instructions.finish(Annotated, Ordinary);
  } catch (const std::exception &) {
    // Missing navigation evidence leaves the successful source and library map.
  }
  Write(Ordinary);
  return true;
}

bool HighCEmitter::emitToFile(const std::vector<HighFunc> &Funcs,
                              const std::string &Path,
                              const CEmitterOptions &Opts, DebugContext *Dbg) {
  std::error_code EC;
  llvm::raw_fd_ostream OS(Path, EC);
  if (EC) {
    llvm::WithColor::error() << "high_c_emitter: cannot open " << Path << ": "
                             << EC.message() << "\n";
    return false;
  }
  bool Ok = emit(Funcs, OS, Opts, Dbg);
  LLVM_DEBUG(llvm::dbgs() << "high_c_emitter: written to " << Path << "\n");
  return Ok;
}

} // namespace neverd
