//===- HighCFuncWriter.cpp - HighIR function-level rendering --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Function-level orchestration for the HighIR C emitter: analysis pass
/// scheduling, local variable declaration emission, and function signature
/// rendering.  Statement-level rendering lives in HighCStmtWriter.cpp.
///
//===----------------------------------------------------------------------===//

#include "../CDeferredValue.h"
#include "../CExceptionSupport.h"
#include "../CFrameMemory.h"
#include "../CIdentifier.h"
#include "../COFFArm64RegisterLeaf.h"
#include "../COFFRegisterThunk.h"
#include "../COFFSEHFaults.h"
#include "../COFFSEHTransfer.h"
#include "../COFFWin32ContextReport.h"
#include "../COFFWin32RegistrationPrologue.h"
#include "../COFFWin32StackReport.h"
#include "../CVariableName.h"
#include "../HeaderPrototype.h"
#include "../VariadicImportStub.h"
#include "../X86/Win32Onexit.h"
#include "../X86/X64DispatchFrame.h"
#include "../X86/X86GetPcThunk.h"
#include "../render/ARM/AArch64SVEContextRestore.h"
#include "../render/X86/I386Regparm.h"
#include "../render/X86/I386WideStackArguments.h"
#include "../render/X86/Win64CallStackInput.h"
#include "../render/X86/X86LinuxThunk.h"
#include "../render/X86/X86NativeFeatures.h"
#include "../render/X86/X86SystemState.h"
#include "../render/X86/X86UD0.h"
#include "HighCWriter.h"
#include "X86/HighCWindowsStartup.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/MIPS/MIPSSourceCompiler.h"
#include "neverd/backend/c/render/AArch64/AArch64ResultStorageC.h"
#include "neverd/backend/c/render/AArch64/AArch64ReturnProtectionC.h"
#include "neverd/backend/c/render/AArch64/AArch64SVEVectorState.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/HighPointerTypeInference.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/ItaniumHandlers.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/X86/X64CallRegisterScrub.h"
#include "neverd/ir/low/X86/X86LinuxRetpoline.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/X86/X86LinuxNativeFrame.h"
#include "neverd/libc/LibCFloatingArguments.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCRecordArguments.h"
#include "neverd/libc/LibCResult.h"
#include "neverd/libc/LibCVariadicArguments.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace neverd {

namespace {

#define NEVERD_A64_SVE_VECTOR_C_TYPE(Name, Text) constexpr char Name[] = Text;
#include "neverd/backend/c/render/AArch64/AArch64SVEVectorC.def"

uint64_t checkedStackAdd(uint64_t Left, uint64_t Right) {
  if (Left > std::numeric_limits<uint64_t>::max() - Right)
    llvm::report_fatal_error("HighC synthetic stack size overflow");
  return Left + Right;
}

uint64_t checkedStackAlign(uint64_t Size) {
  constexpr uint64_t Mask = kSyntheticStackAlignment - 1;
  return checkedStackAdd(Size, Mask) & ~Mask;
}

bool isWindowsLanguagePersonality(ExceptionPersonality Personality) {
  switch (Personality) {
  case ExceptionPersonality::CSpecificHandler:
  case ExceptionPersonality::CxxFrameHandler3:
  case ExceptionPersonality::CxxFrameHandler4:
  case ExceptionPersonality::GSHandlerCheckSEH:
  case ExceptionPersonality::GSHandlerCheck:
  case ExceptionPersonality::GSHandlerCheckEH:
  case ExceptionPersonality::GSHandlerCheckEH4:
  case ExceptionPersonality::ExceptHandler3:
  case ExceptionPersonality::ExceptHandler4:
  case ExceptionPersonality::CxxFrameHandlerX86:
  case ExceptionPersonality::GxxPersonalitySEH0:
  case ExceptionPersonality::GccPersonalitySEH0:
  case ExceptionPersonality::GnuObjCPersonalitySEH0:
  case ExceptionPersonality::GnatPersonalitySEH0:
  case ExceptionPersonality::GdcPersonalitySEH0:
  case ExceptionPersonality::DelphiX86Handler:
  case ExceptionPersonality::DelphiExceptionHandler:
  case ExceptionPersonality::GoSEHTrampoline:
    return true;
  default:
    return false;
  }
}

bool hasX64LanguageHandlerFlags(const ExceptionFunction &EH) {
  if (EH.Encoding != ExceptionEncoding::X64UnwindV1 &&
      EH.Encoding != ExceptionEncoding::X64UnwindV2 &&
      EH.Encoding != ExceptionEncoding::X64UnwindV3)
    return false;
  // UNW_FLAG_EHANDLER and UNW_FLAG_UHANDLER are the low two flag bits.  The
  // third bit is a structural chained-unwind record and remains executable.
  return (EH.UnwindFlags & 0x3u) != 0;
}

bool carriesWindowsLanguageSemantics(const ExceptionFunction &EH) {
  if (EH.SEH || EH.Cxx || EH.GSCookie || EH.Registration || EH.Delphi ||
      EH.DelphiScopes)
    return true;

  const ExceptionModel Model = EH.model();
  if (isWindowsLanguagePersonality(EH.Personality))
    return true;

  // Every normalized registration record is itself language dispatch data;
  // there is no unwind-only x86 registration encoding in this model.
  if (Model == ExceptionModel::WindowsRegistration)
    return true;

  if (Model != ExceptionModel::WindowsTable)
    return false;

  // A Windows table record is executable only after positively proving that
  // it carries unwind state and nothing that could dispatch a handler.  Missing
  // or internally inconsistent decode evidence therefore fails closed.
  if (EH.ParseStatus != ExceptionParseStatus::Complete ||
      EH.Personality != ExceptionPersonality::None ||
      !EH.PersonalityName.empty() || EH.PersonalityVA != 0 ||
      EH.HandlerDataVA != 0 || hasX64LanguageHandlerFlags(EH) || EH.Rust ||
      EH.ObjC || EH.Go)
    return true;

  if (EH.DecodeProvenance && (EH.DecodeProvenance->Structural.ParseStatus !=
                                  ExceptionParseStatus::Complete ||
                              EH.DecodeProvenance->Language.ParseStatus !=
                                  ExceptionParseStatus::Complete))
    return true;

  return false;
}

struct X86CIntrinsicFeatures {
  unsigned GfniWidth = 0;
  bool HasVdbpsadbw = false;
  bool NeedsVdbpsadbwVL = false;
  /// The features X86IntrinsicTargetFeatures.def names.
  std::set<std::string> Named;
};

X86CIntrinsicFeatures collectX86CIntrinsicFeatures(const HighFunc &Func) {
  X86CIntrinsicFeatures Features;
  HighExprSet Seen;
  std::function<void(const HighExpr &)> Visit = [&](const HighExpr &Expr) {
    if (!Seen.insert(&Expr).second)
      return;
    using I = Intrinsic;
    if (Expr.IntrinsicId == I::Gf2p8MulB ||
        Expr.IntrinsicId == I::Gf2p8AffineQb ||
        Expr.IntrinsicId == I::Gf2p8AffineInvQb) {
      if (Expr.Type)
        Features.GfniWidth =
            std::max<unsigned>(Features.GfniWidth, Expr.Type->Size);
    } else if (Expr.IntrinsicId == I::Vdbpsadbw) {
      Features.HasVdbpsadbw = true;
      if (Expr.Type && Expr.Type->Size != 64)
        Features.NeedsVdbpsadbwVL = true;
    }
    switch (Expr.IntrinsicId) {
#define NEVERD_X86_TARGET_FEATURE(Intrinsic, Feature)                          \
  case I::Intrinsic:                                                           \
    Features.Named.insert(Feature);                                            \
    break;
#include "neverd/backend/c/render/X86/X86IntrinsicTargetFeatures.def"
    default:
      break;
    }
    // A VEX.256 or EVEX.512 form of an SSE operation takes the features its
    // own intrinsic's header declares it with (pshufb's _mm256_shuffle_epi8
    // AVX2's), which GFNI's and vdbpsadbw's above choose by width already.
    if (Expr.IntrinsicId != I::Gf2p8MulB &&
        Expr.IntrinsicId != I::Gf2p8AffineQb &&
        Expr.IntrinsicId != I::Gf2p8AffineInvQb &&
        Expr.IntrinsicId != I::Vdbpsadbw && Expr.Type &&
        Expr.Type->Kind == NdTypeKind::Int)
      if (const auto Widened =
              x86WidenedIntrinsic(Expr.IntrinsicId, Expr.Type->Size))
        for (llvm::StringRef Feature :
             llvm::split(llvm::StringRef(Widened->Features), ','))
          Features.Named.insert(Feature.str());
    for (const ExprPtr &Operand : Expr.Operands)
      if (Operand)
        Visit(*Operand);
  };
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    forEachExprAndFilter(Stmt, [&](const ExprPtr &Expr) {
      if (Expr)
        Visit(*Expr);
    });
  });
  return Features;
}

/// The target features the Arm C intrinsics \p Func calls need
/// (ARMIntrinsicTargetFeatures.def), comma separated.
std::string armCIntrinsicTargetFeatures(const HighFunc &Func) {
  std::set<std::string> Features;
  HighExprSet Seen;
  std::function<void(const HighExpr &)> Visit = [&](const HighExpr &Expr) {
    if (!Seen.insert(&Expr).second)
      return;
    switch (Expr.IntrinsicId) {
#define NEVERD_ARM_TARGET_FEATURE(Name, Feature)                               \
  case Intrinsic::Name:                                                        \
    Features.insert(Feature);                                                  \
    break;
#include "neverd/backend/c/render/ARM/ARMIntrinsicTargetFeatures.def"
    default:
      break;
    }
    for (const ExprPtr &Operand : Expr.Operands)
      if (Operand)
        Visit(*Operand);
  };
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    forEachExprAndFilter(Stmt, [&](const ExprPtr &Expr) {
      if (Expr)
        Visit(*Expr);
    });
  });
  std::string Result;
  for (const std::string &Feature : Features)
    Result += (Result.empty() ? "" : ",") + Feature;
  return Result;
}

std::string x86CIntrinsicTargetFeatures(const HighFunc &Func) {
  const X86CIntrinsicFeatures Required = collectX86CIntrinsicFeatures(Func);
  std::vector<std::string> Features;
  if (Required.GfniWidth == 32)
    Features.emplace_back("avx");
  else if (Required.GfniWidth == 64)
    Features.emplace_back("avx512f");
  if (Required.HasVdbpsadbw)
    Features.emplace_back("avx512bw");
  if (Required.NeedsVdbpsadbwVL)
    Features.emplace_back("avx512vl");
  if (Required.GfniWidth != 0)
    Features.emplace_back("gfni");
  for (const std::string &Feature : Required.Named)
    if (!llvm::is_contained(Features, Feature))
      Features.push_back(Feature);

  std::string Result;
  for (const std::string &Feature : Features) {
    if (!Result.empty())
      Result += ",";
    Result += Feature;
  }
  return Result;
}

} // anonymous namespace

uint16_t pointerBytes(Arch A) { return getTargetRegInfo(A).PointerSize; }

uint16_t countedBytes(const HighExpr &Operand, Arch A) {
  if (Operand.Type) {
    // A tagged address can retain its pointer type through a shift or
    // mask. A pointer type's default size need not match the target.
    if (Operand.Type->Kind == NdTypeKind::Ptr)
      return pointerBytes(A);
    return Operand.Type->Kind == NdTypeKind::Int ? Operand.Type->Size : 0;
  }
  return Operand.Kind == ExprKind::Var || Operand.Kind == ExprKind::Phi
             ? Operand.Var.Size
             : 0;
}

unsigned countedBits(uint16_t Bytes) {
  switch (Bytes) {
  case 1:
  case 2:
  case 4:
    return 32;
  case 8:
    return 64;
  default:
    return 0;
  }
}

std::string
HighCWriter::conventionPrefix(const HighFunc &Func,
                              const std::optional<FunctionSym> &DebugFn) const {
  if (Func.SourceTypeHint)
    return sourceConventionAttribute(Func.SourceTypeHint->Convention).str();
  if (Func.I386Regparm)
    return i386RegparmAttribute(*Func.I386Regparm).str();
  if (Opts.TheArch == Arch::X86 && Opts.Image && Func.Params.size() == 1 &&
      !Func.IsVariadic &&
      !i386LinuxECXFrame(*Opts.Image, Func.Entry, Func.Name).empty())
    return I386ECXConvention.str();
  if (Opts.Image &&
      isX86LinuxPreemptDefinition(*Opts.Image, Func.Entry, Func.Name))
    return X86LinuxPreemptConvention.str();
  if (Opts.TheArch == Arch::X64 && DebugFn) {
    // A Win64 member, an indirect result or a stated fastcall callee takes
    // the Microsoft convention. On System V (ELF and Mach-O) nothing differs
    // from the platform's one, which no attribute names.
    const bool Win64 =
        Opts.Format != BinaryFormat::ELF && Opts.Format != BinaryFormat::MachO;
    const bool Member =
        Win64 && !DebugFn->Params.empty() && DebugFn->Params[0].first == "this";
    const bool Sret =
        isMsvcIndirectReturn(DebugFn->ReturnType, Opts.TheArch, Opts.Format);
    DebugCallConv CC = DebugFn->CallConv;
    if (CC == DebugCallConv::Thiscall)
      CC = DebugCallConv::Fastcall;
    if (!Win64 && CC == DebugCallConv::Fastcall)
      CC = DebugCallConv::Unknown;
    if (Member || Sret || CC == DebugCallConv::Fastcall)
      return "__fastcall ";
    if (CC != DebugCallConv::Cdecl && CC != DebugCallConv::Unknown)
      return debugCallConvAttribute(CC).str();
    return std::string();
  }
  if (DebugFn && DebugFn->CallConv != DebugCallConv::Unknown)
    return debugCallConvAttribute(DebugFn->CallConv).str();
  // Materialized variadic words make a fixed C signature. Keep the whole
  // proven stack prefix there even under the i386 kernel's -mregparm=3.
  if (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::ELF &&
      Func.IsVariadic && !Func.UsesNativeVariadicStack &&
      !Func.Params.empty() && Opts.Image &&
      isLinuxKernelTypeImage(*Opts.Image) &&
      llvm::all_of(Func.Params, [](const HighParam &P) {
        return P.MedIndex >= 0 && P.RegOff == kNoParamReg;
      }))
    return i386RegparmAttribute(0).str();
  return std::string();
}

std::optional<FunctionSym>
HighCWriter::debugFunction(const HighFunc &Function) const {
  const auto *Debug = functionDebugContext(Function);
  std::optional<FunctionSym> Declared =
      Debug ? Debug->resolveFunction(Function.Entry) : std::nullopt;
  if (Declared && !Declared->enteredAt(Function.Entry))
    return std::nullopt;
  return Declared;
}

std::optional<mips::CRecordEntry>
HighCWriter::mipsRecordEntry(const HighFunc &Func, const FunctionSym &DebugFn,
                             const TypeRef &ReturnType) const {
  if (PortableInterface || Func.SourceTypeHint || Func.Body.empty() ||
      !isMIPS(Opts.TheArch) || !mips::hasRecordEntryDeclaration(DebugFn))
    return std::nullopt;
  std::vector<mips::CEntryCarrier> Inputs;
  const auto Indices = emittedParamIndices(Func);
  ParamIndicesInProgress.insert(&Func);
  const auto Done =
      llvm::make_scope_exit([&] { ParamIndicesInProgress.erase(&Func); });
  const auto Used = readParamIndices(Func);
  for (const auto I : Indices) {
    const auto &P = Func.Params[I];
    const auto Type = emittedParamType(Func, I);
    Inputs.push_back({{P.RegOff, P.MedIndex, Type->Size},
                      Type->Kind,
                      declaredAs(Type, ""),
                      {},
                      !Used.contains(static_cast<int>(I))});
  }
  mips::CEntryCarrier Result{{kNoParamReg, -1, ReturnType->Size},
                             ReturnType->Kind,
                             declaredAs(ReturnType, ""),
                             {}};
  if (ReturnType->RegisterReturnRecord)
    for (unsigned I = 0; I < ReturnType->Fields.size(); ++I)
      Result.Fields.push_back({ReturnType->Fields[I]->Kind,
                               ReturnType->FieldOffsets[I],
                               ReturnType->Fields[I]->Size});
  return mips::cRecordEntry(Opts, functionDebugContext(Func), DebugFn,
                            Func.Entry, functionIdentifier(Func), Inputs,
                            Result);
}

TypeRef HighCWriter::declaredFunctionReturnType(const HighFunc &Func) const {
  if (PortableInterface)
    return NdType::makeInt(4, false);
  // A bound source ABI is authoritative even when optional debug information
  // disagrees. Debug-only projections still use one type for their declaration,
  // body and return-value conversion.
  if (Func.SourceTypeHint && Func.SourceTypeHint->ReturnType)
    return Func.SourceTypeHint->ReturnType;
  const auto DebugFn = debugFunction(Func);
  if (!DebugFn || !DebugFn->ReturnType) {
    // An MSVC destructor's decoration has no return type, and its callers
    // declare it void: what its tail call leaves in RAX is not a result.
    if (isMsvcDestructorName(Func.Name))
      return NdType::makeVoid();
    return {};
  }
  // A signature not of the platform's C convention locates no result, as it
  // locates no parameter: Go's DWARF gives OnesCount64 its one int, where
  // the lift recovered three result words, which its body returns and its
  // callers read as a record (keptDefinitionResult).
  if (!DebugFn->PlatformConvention && Func.ReturnType &&
      Func.ReturnType->Kind == NdTypeKind::Struct && !Func.ReturnType->IsEnum &&
      Func.ReturnType->Size != DebugFn->ReturnType->Size)
    return {};
  // Complete record fields describe a C value, not its physical result
  // carriers. MIPS can return equal-sized records through different register
  // banks or a hidden buffer. Only a bound source entry contract may replace
  // the recovered result with that logical record type.
  if (isMIPS(Opts.TheArch) && DebugFn->ReturnType->Kind == NdTypeKind::Struct &&
      !DebugFn->ReturnType->IsEnum &&
      !sourceComplexComponentBytes(DebugFn->ReturnType))
    return {};
  if (isMsvcIndirectReturn(DebugFn->ReturnType, Opts.TheArch, Opts.Format)) {
    const NdType *Record = msvcIndirectReturnRecord(DebugFn->ReturnType,
                                                    Opts.TheArch, Opts.Format);
    return NdType::makePtr(
        NdType::makeNamedRecord(cNamedTypeSpelling(Record->SourceName),
                                Record->Size ? Record->Size : 8));
  }
  if (Opts.TheArch == Arch::AArch64 && DebugFn->PlatformConvention) {
    if (Dbg)
      Dbg->completeType(DebugFn->ReturnType);
    const auto Placement = placeSourceParameters(Opts.TheArch, Opts.Format,
                                                 DebugFn->ReturnType, {});
    if (Placement && Placement->ResultPointer &&
        llvm::any_of(Func.Params, [&](const HighParam &Parameter) {
          return Parameter.RegOff == Placement->ResultPointer->RegisterOffset;
        }))
      // The explicit result-buffer parameter carries the object. AAPCS64
      // promises no scalar result in X0 for this return convention.
      return NdType::makeVoid();
  }
  // A return type C cannot spell keeps the recovered machine type, as a
  // parameter's does.
  if (!hasCValueLayout(DebugFn->ReturnType))
    return {};
  return DebugFn->ReturnType;
}

void HighCWriter::prepareFunctionReturns(std::vector<HighFunc> &Funcs) const {
  // The declared types come from the debug context, on this thread. What a
  // void function's body then needs reads and writes that function alone.
  std::vector<TypeRef> DeclaredTypes(Funcs.size());
  std::vector<bool> ReturnsNothing(Funcs.size());
  for (size_t I = 0; I < Funcs.size(); ++I) {
    HighFunc &Func = Funcs[I];
    const TypeRef Declared = declaredFunctionReturnType(Func);
    if (Declared)
      Func.ReturnType = Declared;
    DeclaredTypes[I] = Declared;
    ReturnsNothing[I] =
        Declared ? Declared->Kind == NdTypeKind::Void : analyzeVoidReturn(Func);
  }
  const auto PrepareBody = [&](size_t Index) {
    if (!ReturnsNothing[Index])
      return;
    HighFunc &Func = Funcs[Index];
    const TypeRef &Declared = DeclaredTypes[Index];

    // A discarded result is not a discarded evaluation. Materialize effects
    // at the original return before liveness and frame analysis, so their
    // operands remain defined and their storage stays alive.
    auto Prepare = [&](auto &&Self, std::vector<HighStmt> &Body) -> void {
      std::vector<HighStmt> Projected;
      Projected.reserve(Body.size());
      for (HighStmt &Stmt : Body) {
        Self(Self, Stmt.Body);
        Self(Self, Stmt.ElseBody);
        Self(Self, Stmt.DefaultBody);
        for (auto &Case : Stmt.Cases)
          Self(Self, Case.Body);
        for (auto &Clause : Stmt.EHClauseBodies)
          Self(Self, Clause);
        if (Stmt.Kind == StmtKind::Return && Stmt.RetVal &&
            Stmt.CxxContinuationReturnTargets.empty()) {
          // An inferred void tail still carries the machine result width of
          // its callee. Keep that declaration evidence with the returned call;
          // the statement writer already emits its effects and a bare return.
          // A declared void ABI has no such result carrier to preserve.
          if (!Declared && returnedCall(*Stmt.RetVal)) {
            Projected.push_back(std::move(Stmt));
            continue;
          }
          if (highCExpressionHasEffect(*Stmt.RetVal)) {
            HighStmt Evaluate;
            Evaluate.Kind = StmtKind::ExprStmt;
            Evaluate.Addr = Stmt.Addr;
            Evaluate.Val = Stmt.RetVal;
            Stmt.Addr = 0;
            Projected.push_back(std::move(Evaluate));
          }
          Stmt.RetVal.reset();
        }
        Projected.push_back(std::move(Stmt));
      }
      Body = std::move(Projected);
    };
    Prepare(Prepare, Func.Body);
    // Removing the return observation can make only some definitions of a
    // reused local dead. Reuse the source graph's per-definition proof before
    // unknown-value transport gives those dead PHI inputs availability flags.
    eliminateHighDeadResults(Func);
  };
  if (Funcs.size() < limits::kMinParallelCFunctionDefinitions ||
      workerThreadCount() < 2) {
    for (size_t I = 0; I < Funcs.size(); ++I)
      PrepareBody(I);
    return;
  }
  std::vector<uint64_t> Weight(Funcs.size(), 0);
  for (size_t I = 0; I < Funcs.size(); ++I)
    if (ReturnsNothing[I])
      walkStmts(Funcs[I].Body, [&](const HighStmt &) { ++Weight[I]; });
  parallelForEachWeighted(Weight, [&](auto Claim, size_t Total) {
    for (size_t I = Claim(); I < Total; I = Claim())
      PrepareBody(I);
  });
}

bool HighCWriter::highIRIncludesIndirectReturn(const HighFunc &Func,
                                               const FunctionSym &FS) const {
  return isMsvcIndirectReturn(FS.ReturnType, Opts.TheArch, Opts.Format) &&
         Func.Params.size() == FS.Params.size() + 1;
}

bool HighCWriter::isWin64MemberIndirectReturn(const FunctionSym &FS) const {
  return isMsvcIndirectReturn(FS.ReturnType, Opts.TheArch, Opts.Format) &&
         !FS.Params.empty() && FS.Params[0].first == "this";
}

int HighCWriter::indirectReturnParamId(const FunctionSym &FS) const {
  return isWin64MemberIndirectReturn(FS) ? 1 : 0;
}

bool HighCWriter::isAnalysisOnlyFunction(const HighFunc &Func) const {
  if (Func.AnalysisOnly || MsvcRefusals.count(&Func))
    return true;
  // A Go flow the C cannot state keeps its readable form.
  if (GoRefusals.count(&Func))
    return true;
  // So do landing pads the support library cannot enter.
  if (!itaniumSupportGap(Func).empty())
    return true;
  // C++ tables the C lowers (lowersMsvcExceptions) are executable C.
  if (lowersMsvcExceptions(Func)) {
    bool HasSEH = false;
    walkStmts(Func.Body, [&](const HighStmt &Stmt) {
      HasSEH |= Stmt.Kind == StmtKind::SEHTry;
    });
    if (!HasSEH)
      return false;
  }
  // A Go record on a Windows unwind record is the Go lowering's, which states
  // its flow or keeps it readable with its own reason (GoRefusals): no
  // Windows dispatch.
  if (Func.ExceptionMetadata &&
      carriesWindowsLanguageSemantics(*Func.ExceptionMetadata)) {
    if (!Func.ExceptionMetadata->Go)
      return true;
    ExceptionFunction Rest = *Func.ExceptionMetadata;
    Rest.Go.reset();
    if (carriesWindowsLanguageSemantics(Rest))
      return true;
  }

  bool HasWindowsRegion = false;
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    HasWindowsRegion |=
        Stmt.Kind == StmtKind::SEHTry || Stmt.Kind == StmtKind::CxxTry;
  });
  return HasWindowsRegion;
}

HighCWriter::PrintedReturn
HighCWriter::printedReturn(const HighFunc &Func) const {
  const TypeRef DeclaredReturn = declaredFunctionReturnType(Func);
  const bool Void = DeclaredReturn ? DeclaredReturn->Kind == NdTypeKind::Void
                                   : analyzeVoidReturn(Func);
  if (Void)
    return {true, nullptr};
  return {false, DeclaredReturn ? DeclaredReturn : Func.ReturnType};
}

/// Decides which addresses get a label: where a jump the text prints lands,
/// and where the exception runtime enters.  The exits of a try are settled
/// against the statements the current frame projection prints, so a jump that
/// falls through asks for no label.
void HighCWriter::collectLabelTargets(const HighFunc &Func) {
  GotoTargets.clear();
  EmittedLabels.clear();
  GotoTargetUses.clear();
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    if (Stmt.Kind == StmtKind::Goto && !Stmt.LeavesTry)
      ++GotoTargetUses[Stmt.GotoTarget];
  });
  decideExceptArms(Func);
  // Handler labels first: a try body keeps a trailing goto that owns one.
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    for (const HighEHClause &Clause : Stmt.EHClauses) {
      auto Reachable = [&](va_t Address) {
        return Address && Func.ExceptionMetadata &&
               Func.ExceptionMetadata->ownsCode(Address);
      };
      if (!Stmt.EHIsReducible) {
        // Native dispatch enters these bodies after ordinary code has left
        // through a branch or return. Their labels must survive unreachable
        // statement pruning even though no machine goto names the entry.
        if (Reachable(Clause.FilterOrActionVA))
          GotoTargets.insert(Clause.FilterOrActionVA);
        if (Reachable(Clause.HandlerVA))
          GotoTargets.insert(Clause.HandlerVA);
        for (va_t Continuation : Clause.ContinuationVAs)
          if (Reachable(Continuation))
            GotoTargets.insert(Continuation);
      }
      if (Clause.Kind == HighEHClauseKind::SEHExcept &&
          Reachable(Clause.HandlerVA)) {
        // An attached `__except` body is already printed in-place.  A label
        // is only required when HighC still has to `goto` the handler, which
        // an arm resuming where its try falls through does not.
        const size_t Index = &Clause - Stmt.EHClauses.data();
        if (Index < Stmt.EHClauseBodies.size() &&
            !Stmt.EHClauseBodies[Index].empty())
          continue;
        if (!FallthroughExceptArms.count(&Stmt))
          GotoTargets.insert(Clause.HandlerVA);
      }
      // An Itanium landing pad is a block of this function, so the clause
      // comment can point at a real label instead of a bare address.
      for (va_t Pad : Clause.LandingPadVAs)
        if (Reachable(Pad))
          GotoTargets.insert(Pad);
    }
  });
  // Every landing pad the call-site table names is entered by the unwinder,
  // including one that only runs cleanups and resumes: no clause names it,
  // and without a label its code would read as dead after a return.
  LandingPadLabels.clear();
  if (Func.ExceptionMetadata && Func.ExceptionMetadata->Itanium &&
      Func.ExceptionMetadata->Itanium->IsCallSiteAddressForm)
    for (const ItaniumCallSite &Site :
         Func.ExceptionMetadata->Itanium->CallSites)
      if (Site.LandingPadVA &&
          Func.ExceptionMetadata->ownsCode(Site.LandingPadVA) &&
          GotoTargets.insert(Site.LandingPadVA).second)
        LandingPadLabels.insert(Site.LandingPadVA);
  // A catch continuation that follows its try is where the try completes.
  // Any other one, as after a return or after another continuation, only the
  // runtime enters: without a label its code would read as dead.  Where a
  // jump names it, as an attached catch body's does, the label needs no note.
  CatchContinuationLabels.clear();
  if (!Func.CxxContinuationTargets.empty()) {
    // The continuations a statement completes into: its own, and those of a
    // try that ends its body.
    std::function<bool(const HighStmt &, va_t)> CompletesInto =
        [&](const HighStmt &Stmt, va_t Target) {
          if (Stmt.Kind != StmtKind::CxxTry)
            return false;
          for (const HighEHClause &Clause : Stmt.EHClauses)
            if (llvm::is_contained(Clause.ContinuationVAs, Target))
              return true;
          return !Stmt.Body.empty() && CompletesInto(Stmt.Body.back(), Target);
        };
    std::set<va_t> Seen;
    std::function<void(const std::vector<HighStmt> &)> Visit =
        [&](const std::vector<HighStmt> &Stmts) {
          for (size_t I = 0; I < Stmts.size(); ++I) {
            const HighStmt &Stmt = Stmts[I];
            if (Func.CxxContinuationTargets.count(Stmt.Addr) &&
                Seen.insert(Stmt.Addr).second) {
              size_t Previous = I;
              while (Previous && stmtHiddenFromC(Stmts[Previous - 1]))
                --Previous;
              if ((!Previous ||
                   !CompletesInto(Stmts[Previous - 1], Stmt.Addr)) &&
                  GotoTargets.insert(Stmt.Addr).second &&
                  !GotoTargetUses.count(Stmt.Addr))
                CatchContinuationLabels.insert(Stmt.Addr);
            }
            Visit(Stmt.Body);
            Visit(Stmt.ElseBody);
            for (const auto &Case : Stmt.Cases)
              Visit(Case.Body);
            Visit(Stmt.DefaultBody);
            for (const auto &ClauseBody : Stmt.EHClauseBodies)
              Visit(ClauseBody);
          }
        };
    Visit(Func.Body);
  }
  // Each continuation a catch of lowered tables returns, which an invoke
  // jumps to (writeMsvcInvokeCall).
  if (lowersMsvcExceptions(Func)) {
    for (va_t Continuation : Func.CxxContinuationTargets)
      if (Func.ExceptionMetadata->ownsCode(Continuation))
        GotoTargets.insert(Continuation);
    for (const CxxTryBlock &Try : Func.ExceptionMetadata->Cxx->TryBlocks)
      for (const CxxCatchHandler &Handler : Try.Handlers)
        for (va_t Continuation : Handler.ContinuationVAs)
          if (Func.ExceptionMetadata->ownsCode(Continuation))
            GotoTargets.insert(Continuation);
  }
  // A recovery jumps to a Go function's deferreturn path (writeGoEntry).
  if (GoLowered && Func.GoSource->Defers)
    GotoTargets.insert(Func.GoSource->DeferReturn);
  FallthroughTryExits.clear();
  {
    std::set<std::pair<va_t, va_t>> Kept;
    decideTryExits(Func.Body, {}, Kept);
    for (const auto &Exit : Kept)
      FallthroughTryExits.erase(Exit);
  }
  planSEHStates(Func);
  collectGotoTargets(Func.Body);
}

// The registration level in the original frame is not the one installed
// by Clang. Accept only the CRT capture matching this frame's personality.
// The arguments the macro replaces must not contain an effect or a load.
bool HighCWriter::isRegistrationCapture(const HighExpr &Call, bool EH4) const {
  if (Call.IsIndirectCall || Call.IntrinsicId != Intrinsic::None ||
      Call.Operands.size() != (EH4 ? 5u : 4u) ||
      !llvm::all_of(Call.Operands, [](const auto &Arg) {
        return Arg && Arg->Type && Arg->Type->Size == sizeof(uint32_t);
      }))
    return false;
  if (!c_stub::isRegistrationImportThunk(*Opts.Image, Call.CallAddr,
                                         "_setjmp3"))
    return false;
  const auto &Count = *Call.Operands[1];
  const auto &Level = *Call.Operands[3];
  if (Count.Kind != ExprKind::Const ||
      Count.ConstVal != Call.Operands.size() - 2 ||
      (Level.Kind != ExprKind::Var && Level.Kind != ExprKind::Const))
    return false;
  if (EH4) {
    const auto Cookie = constAddress(*Call.Operands[4]);
    if (!Cookie || !isImageDataAt(*Opts.Image, *Cookie))
      return false;
  }
  const auto Callback = constAddress(*Call.Operands[2]);
  return Callback &&
         c_stub::isRegistrationUnwindThunk(*Opts.Image, *Callback, EH4);
}

void HighCWriter::runAnalysisPasses(const HighFunc &Func) {
  SEHExceptionCodeNames.clear();
  RegistrationCaptures.clear();
  const auto *EH = EmitFunctionWrapper && Opts.TheArch == Arch::X86 &&
                           Opts.Format == BinaryFormat::COFF && Opts.Image &&
                           Opts.Image->Bits == Bitness::Bits32 &&
                           Func.ExceptionMetadata &&
                           Func.ExceptionMetadata->Registration
                       ? &*Func.ExceptionMetadata
                       : nullptr;
  const bool EH4 =
      EH && EH->Personality == ExceptionPersonality::ExceptHandler4;
  const bool Registration =
      EH4 || (EH && EH->Personality == ExceptionPersonality::ExceptHandler3);
  HighExprSet Seen;
  auto Visit = [&](auto &&Self, const HighExpr &E) -> void {
    if (!Seen.insert(&E).second)
      return;
    if (isNamedValueExpr(E) && E.Var.Kind == MedVar::SEHExceptionCode)
      SEHExceptionCodeNames.emplace(E.Var.ConstVal, varName(E.Var));
    if (Registration && E.Kind == ExprKind::Call &&
        isRegistrationCapture(E, EH4))
      RegistrationCaptures.insert(&E);
    E.forEachChildExpr([&](const ExprPtr &Child) { Self(Self, *Child); });
  };
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    for (const ExprPtr *E :
         {&Stmt.Cond, &Stmt.Dst, &Stmt.Val, &Stmt.CallExpr, &Stmt.RetVal,
          &Stmt.StoreAddr, &Stmt.StoreVal, &Stmt.SwitchExpr})
      if (*E)
        Visit(Visit, **E);
  });
  collectLabelTargets(Func);

  auto VarFn = [this](const MedVar &V) { return varName(V); };
  auto ExprFn = [this](const HighExpr &E) { return exprStr(E); };
  auto ArgLimit = [this](const HighExpr &E) {
    return renderedCallOperandBound(E);
  };
  auto AllArgs = [](const HighExpr &E) { return E.Operands.size(); };
  collectUnknownOnlyNames(Func);
  collectCapturedEntryRegisters(Func);
  UnwindActionParent = x86UnwindActionParent(Func.Entry);
  collectEntryVectorSpills(Func);
  // Whether C shows the function `void` decides what its returns read.
  const PrintedReturn Return = printedReturn(Func);
  InferredVoid = Return.Void;
  Analysis.VoidReturns = InferredVoid;
  analyzeDeadStores(Analysis, Func, VarFn, ExprFn);
  analyzeUnusedAssigns(Analysis, Func, VarFn, AllArgs);
  analyzeUnusedCallResults(Analysis, Func, VarFn, ArgLimit);
  analyzeStoreForwarding(Analysis, Func, VarFn, ExprFn);
  Analysis.AssignedVars.clear();
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (Analysis.DeadStmts.count(&S))
      return;
    const HighExpr *Call =
        S.Kind == StmtKind::Call ? S.CallExpr.get() : S.Val.get();
    if (Call && Call->Kind == ExprKind::Call)
      for (const MedVar &Output : Call->IntrinsicOutputs)
        Analysis.AssignedVars.insert(VarFn(Output));
    if (S.Kind != StmtKind::Assign || !S.Dst || S.Dst->Kind != ExprKind::Var)
      return;
    const HighExpr *Val = S.Val.get();
    if (Val &&
        (isNoreturnCallExpr(*Val) || Analysis.OmittedCallResults.count(&S)))
      return;
    Analysis.AssignedVars.insert(VarFn(S.Dst->Var));
  });
  // GetExceptionCode() assignments are emitted at handler entry rather than
  // represented by ordinary HighIR Assign statements.
  for (const auto &[HandlerVA, Name] : SEHExceptionCodeNames) {
    (void)HandlerVA;
    Analysis.AssignedVars.insert(Name);
  }

  HiLoPairs.clear();
  auto RegisterHiLo = [this](const HighStmt &S, const HighExpr &CE) {
    if (CE.IntrinsicOutputs.size() < 2)
      return;
    const char *Collapse = hiloCollapseExpr(CE.IntrinsicId);
    if (!Collapse)
      return;
    std::string Lo = varName(CE.IntrinsicOutputs[0]);
    std::string Hi = varName(CE.IntrinsicOutputs[1]);
    if (!Analysis.DeadVars.count(Lo) && !Analysis.DeadVars.count(Hi))
      HiLoPairs.push_back({Lo, Hi, Collapse, &S});
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (Analysis.DeadStmts.count(&S))
      return;
    if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        S.Dst->Kind == ExprKind::Var && S.Val->Kind == ExprKind::Call &&
        !S.Val->IntrinsicOutputs.empty()) {
      auto Rendered = MultiOutputRender{Opts.Format != BinaryFormat::COFF}(
          Opts.TheArch, S.Val->IntrinsicId, S.Val->IntrinsicOutputs,
          S.Val->Operands, [this](const HighExpr &E) { return exprStr(E); },
          [this](const MedVar &V) { return varName(V); },
          [this](const MedVar &V) {
            return !Analysis.DeadVars.count(varName(V));
          });
      if (!Rendered.empty())
        Analysis.DeadVars.insert(varName(S.Dst->Var));
      RegisterHiLo(S, *S.Val);
    }
    if (S.Kind == StmtKind::Call && S.CallExpr &&
        !S.CallExpr->IntrinsicOutputs.empty())
      RegisterHiLo(S, *S.CallExpr);
  });

  if (InferredVoid)
    analyzeVoidDeadChain(Analysis, Func, VarFn);

  if (!HiLoPairs.empty() && !InferredVoid) {
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Return || !S.RetVal)
        return;
      auto Collapsed = collapseHiLo(*S.RetVal);
      (void)Collapsed;
    });
  }

  FuncReturnType = Return.Type;
}

void HighCWriter::collectDeferredUnknowns(const HighFunc &Func) {
  std::vector<CValueTransfer<std::string>> Transfers;
  std::vector<uint16_t> Widths;
  std::set<std::string> Partial;
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    if (Stmt.Kind != StmtKind::Assign || !Stmt.Dst || !Stmt.Val ||
        stmtSuppressedAsDead(Stmt) ||
        (Stmt.Dst->Kind != ExprKind::Var && Stmt.Dst->Kind != ExprKind::Phi) ||
        !Stmt.Dst->Type || Stmt.Dst->Type->Kind != NdTypeKind::Int ||
        Stmt.Dst->Type->IsEnum)
      return;
    const std::string Name = varName(Stmt.Dst->Var);
    if (!DeclaredCNames.count(Name) || UnknownOnlyNames.count(Name) ||
        printedForwardedVar(Name, 0) != Name)
      return;
    const unsigned Width = deferredPrefixDemand(*Stmt.Dst, *Stmt.Dst);
    const auto addTransfer = [&](const HighExpr &Arm) {
      Widths.push_back(Width);
      if (const auto *Low = Width ? deferredLowPart(Arm) : nullptr;
          Low && Low->Type->Size < Width)
        Partial.insert(Name);
      CValueTransfer<std::string> Transfer{Name, std::nullopt,
                                           knownVoidCall(Arm) ||
                                               isDeferredUnknownInput(&Arm)};
      const HighExpr *Value = deferredScalarSource(Arm);
      if (Value &&
          (Value->Kind == ExprKind::Var || Value->Kind == ExprKind::Phi))
        Transfer.Source = copyForwardName(varName(Value->Var));
      Transfers.push_back(std::move(Transfer));
    };
    if (isDeferredScalarSelect(*Stmt.Val)) {
      addTransfer(*Stmt.Val->Operands[1]);
      addTransfer(*Stmt.Val->Operands[2]);
    } else {
      addTransfer(*Stmt.Val);
    }
  });
  const auto Deferred = deferredCValues(Transfers);
  if (!Partial.empty()) {
    for (auto &Transfer : Transfers)
      Transfer.UnknownPhiInput = Partial.count(Transfer.Destination) != 0;
    const auto Reached = deferredCValues(Transfers);
    for (size_t I = 0; I < Transfers.size(); ++I) {
      const std::string &Name = Transfers[I].Destination;
      if (Reached.count(Name) && Deferred.count(Name)) {
        auto [At, Added] = DeferredPartialWidths.emplace(Name, Widths[I]);
        if (!Added && At->second != Widths[I])
          At->second = 0;
      }
    }
    std::erase_if(DeferredPartialWidths,
                  [](const auto &Entry) { return !Entry.second; });
  }
  for (const std::string &Name : Deferred) {
    const auto Suffix =
        DeferredPartialWidths.count(Name) ? "_known_bytes" : "_known";
    const std::string Flag = MemoryIdentifiers.allocate(Name + Suffix);
    DeferredUnknownFlags.emplace(Name, Flag);
    emitIndent(1);
    OS << "uint8_t " << Flag << " = 0;\n";
  }
}

void HighCWriter::setFrameStorageSlots(
    std::map<int64_t, NamedFrameSlot> Slots) {
  FrameStorageSlots = std::move(Slots);
  FrameStorageSlotOffsets.clear();
  for (const auto &[Disp, Slot] : FrameStorageSlots)
    FrameStorageSlotOffsets.try_emplace(Slot.Name, Disp);
}

const std::pair<const int64_t, HighCWriter::NamedFrameSlot> *
HighCWriter::frameStorageSlotNamed(llvm::StringRef Name) const {
  const auto It = FrameStorageSlotOffsets.find(Name);
  return It == FrameStorageSlotOffsets.end()
             ? nullptr
             : &*FrameStorageSlots.find(It->second);
}

void HighCWriter::emitLocalDecls(const HighFunc &Func,
                                 const std::set<std::string> &ParamNames) {
  auto IsStorageSlotName = [this](llvm::StringRef Name) {
    if (!ProjectFrameAliasesIntoStorage)
      return false;
    return frameStorageSlotNamed(Name) && !isCxxCatchObjectName(Name);
  };
  auto VarFn = [this](const MedVar &V) {
    if (isCatchFuncletParentFrame(V))
      return std::string();
    return varName(V);
  };
  // Copy-forwarded temps print as their source (`arg0`), so collecting the
  // IR destination would declare a name that never appears in the body.
  auto PrintedVarFn = [this, &VarFn, &IsStorageSlotName](const MedVar &V) {
    if (isCatchFuncletParentFrame(V))
      return std::string();
    const std::string Name = copyForwardName(VarFn(V));
    // Frame-pointer temps print as `&var_N` / slot names, not `v0`.
    if (Name.find('.') != std::string::npos)
      return std::string();
    for (const auto &[Disp, Slot] : FrameSlots)
      if (Slot.Name == Name)
        return std::string();
    if (FrameAliases.count(Name) || IsStorageSlotName(Name) ||
        FieldForward.count(Name) || ValueForward.count(Name) ||
        CatchAliasTemps.count(Name) || UnknownOnlyNames.count(Name))
      return std::string();
    if (auto It = ProjectedResultNames.find(Name);
        It != ProjectedResultNames.end())
      return It->second;
    return Name;
  };

  std::map<std::string, TypeRef> UsedVars;
  std::vector<TypeRef> ParameterTypes;
  for (size_t I = 0; I < Func.Params.size(); ++I)
    ParameterTypes.push_back(emittedParamType(Func, I));
  const auto PointerFacts = pointerTypeFacts(
      Func, ParameterTypes, &RecordPointerLocations, &RecordPointerUses);
  // The first statement dominates its ordinary readers. Keep the initializer
  // at that statement so its test runs exactly once, after any entry setup.
  std::string InitialPointer;
  if (!PointerFacts.empty() && !Func.Body.empty() && GotoTargets.empty() &&
      !Func.ExceptionMetadata && !GoLowered) {
    const auto &First = Func.Body.front();
    if (First.Kind == StmtKind::Assign && !First.IsPhiCopy && First.Dst &&
        First.Dst->Kind == ExprKind::Var && First.Val &&
        First.Val->Kind == ExprKind::BinOp && First.Val->Op == NdOp::SELECT &&
        (First.Dst->Var.Kind == MedVar::Temp ||
         First.Dst->Var.Kind == MedVar::Reg || First.Dst->Var.RenameTag >= 0) &&
        PointerFacts.count(highSourceLocalIdentity(First.Dst->Var)) &&
        !stmtSuppressedAsDead(First) && !stmtHiddenFromC(First) &&
        !isHiddenCopyForwardAssign(First)) {
      const auto Name = varName(First.Dst->Var);
      if (PrintedVarFn(First.Dst->Var) == Name &&
          !statedVariableTypeNamed(Name) && !AddressTakenNames.count(Name) &&
          !JoinPhiNames.count(Name))
        InitialPointer = Name;
    }
  }
  // Scalar bit carriers used as floats can be declared as floats. All
  // integer reads still go through reinterpretedBits, including mixed uses.
  // A coalesced name of differing widths must retain its machine carrier.
  std::map<std::string, TypeRef> FloatingViews;
  std::map<std::string, uint16_t> CarrierWidths;
  std::set<std::string> VisibleAssigned;
  llvm::SmallPtrSet<const HighExpr *, 32> SeenLocalViews;
  std::function<void(const ExprPtr &)> CollectLocalViews =
      [&](const ExprPtr &E) {
        if (!E || !SeenLocalViews.insert(E.get()).second)
          return;
        if (isNamedValueExpr(*E)) {
          // The unwinder supplies these landing-pad inputs without a C
          // assignment. The declaration walk also sees hidden statements.
          if (E->Var.Kind == MedVar::EHException ||
              E->Var.Kind == MedVar::EHSelector)
            VisibleAssigned.insert(varName(E->Var));
          const std::string Name = PrintedVarFn(E->Var);
          if (!Name.empty()) {
            const uint16_t Size = E->Type ? E->Type->Size : E->Var.Size;
            const auto [It, Inserted] = CarrierWidths.emplace(Name, Size);
            if (!Inserted && It->second != Size)
              It->second = 0;
          }
        }
        if (E->Kind == ExprKind::BitCast && E->Type &&
            E->Type->Kind == NdTypeKind::Float &&
            (E->Type->Size == 4 || E->Type->Size == 8) &&
            E->Operands.size() == 1 && E->Operands[0] &&
            (E->Operands[0]->Kind == ExprKind::Var ||
             E->Operands[0]->Kind == ExprKind::Phi)) {
          const std::string Name = PrintedVarFn(E->Operands[0]->Var);
          if (!Name.empty())
            FloatingViews.emplace(Name, E->Type);
        }
        E->forEachChildExpr(CollectLocalViews);
      };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachExprAndFilter(S, CollectLocalViews);
  });
  // Store forwarding has already rendered these integer carriers into text.
  // Changing their declarations to float would turn the cached integer casts
  // into numeric conversions instead of reads of their original bits.
  for (const auto &[Address, Names] : Analysis.StoreFwdDeps)
    for (const std::string &Name : Names)
      FloatingViews.erase(Name);
  // An enumeration that a call returns types the local of its result
  // (CallResultTypes), but not one that another assignment gives more bytes
  // than the enumeration has.
  std::set<std::string> WiderThanResult;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val ||
        !isNamedValueExpr(*S.Dst))
      return;
    const std::string Name = printedForwardedVar(varName(S.Dst->Var), 0);
    const auto Result = CallResultTypes.find(Name);
    if (Result == CallResultTypes.end() || !Result->second ||
        !Result->second->IsEnum)
      return;
    const uint16_t Bytes = Result->second->Size;
    const TypeRef Given =
        S.Val->Kind == ExprKind::Call ? callResultType(*S.Val) : S.Val->Type;
    if (!Given || (Given->Size > Bytes &&
                   (S.Val->Kind != ExprKind::Const ||
                    !llvm::isUIntN(Bytes * CHAR_BIT, S.Val->ConstVal))))
      WiderThanResult.insert(Name);
  });
  // A type's C spelling, empty where C has none.
  const auto Spelling = [this](const TypeRef &Type) {
    const TypeRef Display = Type;
    return hasCSpelling(Display) ? typeToC(Display) : std::string();
  };
  std::map<std::string, TypeRef> TransportedPointers;
  // An assignment whose machine type is another object pointer is written
  // as that pointer (writeStmtImpl), so its local keeps that type.
  std::set<std::string> Retyped;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst ||
        (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi))
      return;
    const auto Found = PointerFacts.find(highSourceLocalIdentity(S.Dst->Var));
    if (Found == PointerFacts.end())
      return;
    const std::string Name = varName(S.Dst->Var);
    TransportedPointers[Name] = Found->second;
    if (S.Dst->Type && S.Dst->Type->Kind == NdTypeKind::Ptr &&
        !pointsToVoid(S.Dst->Type) &&
        Spelling(S.Dst->Type) != Spelling(Found->second))
      Retyped.insert(Name);
  });
  for (const std::string &Name : Retyped)
    TransportedPointers.erase(Name);
  std::map<std::string, DeferredDecl> ExplicitDeclarations;
  auto EmitDeclaration = [&](const std::string &Name, TypeRef Type,
                             const auto &Explicit) {
    const DeferredDecl Decl = Explicit == ExplicitDeclarations.end()
                                  ? DeferredDecl{Type, {}}
                                  : Explicit->second;
    // Retain the actual declaration's type even when an operation requires
    // a different carrier than the local's inferred type.
    if (Decl.Type)
      DeclaredCTypes[Name] = Decl.Type;
    OS << (Decl.Text.empty() ? declarationToC(Decl.Type, Name) : Decl.Text)
       << ";\n";
  };
  const auto VectorNames =
      aarch64SVEVectorLocalNames(Func, Opts.TheArch, VarFn);
  std::set<std::string> CanonicalVectorNames;
  auto DeclareVector = [&](const std::string &Name) {
    if (!Name.empty()) {
      CanonicalVectorNames.insert(Name);
      ExplicitDeclarations[Name].Text =
          llvm::formatv(kVectorDeclaration, Name).str();
    }
  };
  for (const auto &Name : VectorNames) {
    DeclareVector(Name);
    DeclareVector(copyForwardName(Name));
    DeclareVector(printedForwardedVar(Name, 0));
  }
  HighExprSet PrintedUses;
  std::function<void(const std::vector<HighStmt> &, bool)> CollectPrinted;
  CollectPrinted = [&](const std::vector<HighStmt> &Stmts, bool InCleanup) {
    for (const HighStmt &S : Stmts) {
      if (!stmtSuppressedAsDead(S) && !stmtHiddenFromC(S)) {
        if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
            S.Dst->Kind == ExprKind::Var) {
          std::string Name = varName(S.Dst->Var);
          if (S.Val->Kind == ExprKind::BinOp &&
              (S.Val->Op == NdOp::ATOMIC_ADD ||
               S.Val->Op == NdOp::ATOMIC_CMPXCHG) &&
              S.Val->Type) {
            ExplicitDeclarations[Name] = {S.Val->Type, {}};
          } else if (S.Val->Kind == ExprKind::Call &&
                     S.Val->IntrinsicId == Intrinsic::A64_SvePtrue) {
            ExplicitDeclarations[Name].Text = "svbool_t " + Name;
          }
        }
        const HighExpr *Call =
            S.Kind == StmtKind::Call ? S.CallExpr.get() : S.Val.get();
        if (Call && Call->Kind == ExprKind::Call) {
          for (const MedVar &Output : Call->IntrinsicOutputs) {
            const std::string Name = varName(Output);
            if (Analysis.DeadVars.count(Name) || ParamNames.count(Name) ||
                Output.Size == 0)
              continue;
            UsedVars.try_emplace(Name, NdType::makeInt(Output.Size, false));
            VisibleAssigned.insert(Name);
          }
        }
        const bool SkipCleanupReturn = InCleanup && S.Kind == StmtKind::Return;
        if (!SkipCleanupReturn &&
            !(InferredVoid && S.Kind == StmtKind::Return)) {
          forEachRhsExprAndFilter(S, [&](const ExprPtr &E) {
            if (!E)
              return;
            int64_t Delta = 0;
            if (S.Kind == StmtKind::Store && E.get() == S.StoreVal.get() &&
                isInplaceAddStore(S, Delta))
              return;
            // `&var_N` / `var_N` frame addresses are already declared as
            // slots.  Walking into them would collect the frame-pointer
            // temp (`v2`) that never appears in C.
            std::function<void(const HighExpr &)> Rec = [&](const HighExpr &N) {
              if (!PrintedUses.insert(&N).second || namedFrameSlot(N))
                return;
              if (N.Kind == ExprKind::Load && !N.Operands.empty() &&
                  N.Operands[0] && namedFrameSlot(*N.Operands[0]))
                return;
              if (isNamedValueExpr(N)) {
                if (const std::string Name = PrintedVarFn(N.Var);
                    !Name.empty() && UsedVars.find(Name) == UsedVars.end())
                  UsedVars[Name] = N.Type;
                return;
              }
              size_t Limit = N.Operands.size();
              if (N.Kind == ExprKind::Call)
                Limit = std::min(Limit, debugCallArgLimit(N));
              for (size_t I = 0; I < Limit; ++I)
                if (N.Operands[I])
                  Rec(*N.Operands[I]);
              if (N.IndirectTarget)
                Rec(*N.IndirectTarget);
            };
            Rec(*E);
          });
        }
        if (S.Kind == StmtKind::Assign && S.Dst &&
            (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
            !isHiddenCopyForwardAssign(S)) {
          const HighExpr *Val = S.Val.get();
          const bool ResultOmitted =
              Val && (isNoreturnCallExpr(*Val) ||
                      Analysis.OmittedCallResults.count(&S));
          if (!ResultOmitted) {
            // Copy-forward aliases affect RHS uses, not a printed lvalue.
            // The assignment still names its destination (`t8_1 = var_m10`).
            const std::string Name =
                printedForwardedVar(varName(S.Dst->Var), 0);
            const bool Identifier =
                !Name.empty() &&
                (std::isalpha(static_cast<unsigned char>(Name.front())) ||
                 Name.front() == '_') &&
                std::all_of(Name.begin(), Name.end(), [](char C) {
                  return std::isalnum(static_cast<unsigned char>(C)) ||
                         C == '_';
                });
            // A frame alias that still prints as an ordinary assignment needs
            // its own C local. Only assignments projected to a storage slot
            // are suppressed by stmtHiddenFromC above.
            if (Identifier && !ParamNames.count(Name) &&
                !IsStorageSlotName(Name)) {
              UsedVars.try_emplace(Name, S.Dst->Type);
              VisibleAssigned.insert(Name);
            }
          }
        }
      }
      CollectPrinted(S.Body, InCleanup);
      CollectPrinted(S.ElseBody, InCleanup);
      for (const auto &C : S.Cases)
        CollectPrinted(C.Body, InCleanup);
      CollectPrinted(S.DefaultBody, InCleanup);
      for (size_t I = 0; I < S.EHClauseBodies.size(); ++I) {
        const bool Cleanup =
            I < S.EHClauses.size() &&
            S.EHClauses[I].Kind == HighEHClauseKind::CxxCleanup;
        CollectPrinted(S.EHClauseBodies[I], Cleanup);
      }
    }
  };
  CollectPrinted(Func.Body, false);

  if (!Analysis.StoreFwd.empty()) {
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Store || !S.StoreAddr || !S.StoreVal)
        return;
      std::string Addr = exprStr(*S.StoreAddr);
      bool Forwarded = Analysis.StoreFwd.count(Addr) != 0;
      if (!Forwarded) {
        auto Key = Analysis.AddressKeys.find(S.StoreAddr.get());
        Forwarded = Key != Analysis.AddressKeys.end() &&
                    Analysis.StoreFwdByAddressKey.count(Key->second) != 0;
      }
      if (Forwarded)
        collectUsedVarsExpr(*S.StoreVal, UsedVars, PrintedVarFn);
    });
  }

  // Each `__except` arm captures GetExceptionCode() into its handler's name,
  // so the name is declared here even when no printed statement reads it,
  // and never again as a late declaration.
  for (const auto &[HandlerVA, Name] : SEHExceptionCodeNames) {
    (void)HandlerVA;
    UsedVars.try_emplace(Name, NdType::makeInt(4, false));
    VisibleAssigned.insert(Name);
  }
  // Every variable the IR mentions, under its own and its forwarded name, is
  // a candidate for a late declaration if the rendered body names it.
  {
    std::map<std::string, TypeRef> AllVars;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      forEachExprAndFilter(S, [&](const ExprPtr &E) {
        if (!E)
          return;
        collectUsedVarsExpr(*E, AllVars, VarFn);
        // Apart from forwarded and projected results, the printed view
        // only filters names already seen under their original spelling.
        if (!CopyForward.empty() || !ProjectedResultNames.empty())
          collectUsedVarsExpr(*E, AllVars, PrintedVarFn);
      });
    });
    for (const auto &[Name, Ty] : AllVars)
      if (!Name.empty() && !UsedVars.count(Name))
        DeferredDecls.emplace(Name, ExplicitDeclarations.count(Name)
                                        ? ExplicitDeclarations.at(Name)
                                        : DeferredDecl{Ty, {}});
  }

  // The writer can return both arms of a terminal choice directly. Keep
  // the carrier's type during rendering, but declare it only if its name
  // survives (for example, a third arm still reads an earlier definition).
  std::string ChoiceLocal;
  if (const auto *Join = finalJoinControl(Func.Body);
      Join &&
      (Join->Kind == StmtKind::IfElse || Join->Kind == StmtKind::While)) {
    const auto &Value = Func.Body.back().RetVal;
    if (Value && Value->Kind == ExprKind::Var &&
        (Value->Var.Kind == MedVar::Temp || Value->Var.Kind == MedVar::Reg))
      ChoiceLocal = varName(Value->Var);
  }
  // A published pointer can go directly from the call to the slot.
  // Defer its temporary just as for a final choice.
  if (Published && Published->Function == &Func)
    ChoiceLocal = varName(Func.Body.front().Dst->Var);
  std::set<std::string> DeclaredNames(ParamNames);
  // The parameters are declared already; a blank line ends the locals.
  const size_t Parameters = DeclaredNames.size();
  for (auto &Local : Func.Locals) {
    MedVar StackVar;
    StackVar.Kind = MedVar::Stack;
    StackVar.StackOff = Local.StackOff;
    StackVar.Size = Local.Type ? Local.Type->Size : 0;
    const std::string Name = varName(StackVar);
    if (DeclaredNames.count(Name) || IsStorageSlotName(Name))
      continue;
    if (UsedVars.find(Name) == UsedVars.end() &&
        UsedVars.find(Local.Name) == UsedVars.end())
      continue;
    if ((CopyForward.count(Name) || CopyForward.count(Local.Name)) &&
        !VisibleAssigned.count(Name) && !VisibleAssigned.count(Local.Name)) {
      DeferredDecls.emplace(Name, DeferredDecl{Local.Type, {}});
      continue;
    }
    DeclaredNames.insert(Name);
    emitIndent(1);
    TypeRef Ty = Local.Type;
    // A result may now be printed directly under its stack home's name.
    if (auto Saved = CallResultTypes.find(Name);
        Saved != CallResultTypes.end() && Saved->second && Ty &&
        Ty->Kind == NdTypeKind::Int && Ty->Size == Saved->second->Size &&
        Saved->second->Kind == NdTypeKind::Ptr)
      Ty = Saved->second;
    if (CurrentFunc)
      if (TypeRef DebugTy =
              debugTypeForDisplacement(*CurrentFunc, Local.StackOff))
        Ty = std::move(DebugTy);
    auto ExplicitTy = ExplicitDeclarations.find(Name);
    if (ExplicitTy == ExplicitDeclarations.end())
      ExplicitTy = ExplicitDeclarations.find(Local.Name);
    if (TypeRef Stated = statedVariableTypeNamed(Name);
        Stated && !CanonicalVectorNames.count(Name)) {
      Ty = Stated;
      ExplicitTy = ExplicitDeclarations.end();
    }
    EmitDeclaration(Name, Ty, ExplicitTy);
  }

  for (auto &[Name, Ty] : UsedVars) {
    auto Printf = PrintfLoads.find(Name);
    if (Printf != PrintfLoads.end() && Ty && Ty->Kind == NdTypeKind::Int &&
        Ty->Size == Printf->second.View->Size && !Ty->IsEnum &&
        Ty->SourceName.empty())
      Ty = Printf->second.View;
    // A call's pointer parameter types the local's assignments and the
    // arguments it passes (PointerArgDestTypes): a transported source type
    // declares it only where C spells the two alike.
    if (const auto Found = TransportedPointers.find(Name);
        Found != TransportedPointers.end()) {
      const std::string Transported = Spelling(Found->second);
      const auto Argument = PointerArgDestTypes.find(Name);
      if (!Transported.empty() &&
          (Argument == PointerArgDestTypes.end() || !Argument->second ||
           Spelling(Argument->second) == Transported))
        Ty = Found->second;
    }
    // The assignments of a pointer write one (writeStmtImpl), also of a call
    // that is declared to return the address as a number.
    if (auto It = CallResultTypes.find(Name);
        It != CallResultTypes.end() && It->second &&
        !WiderThanResult.contains(Name) &&
        !(Ty && Ty->Kind == NdTypeKind::Ptr &&
          It->second->Kind == NdTypeKind::Int && It->second->Size == Ty->Size))
      Ty = It->second;
    const auto Argument = ArgumentLocals.find(Name);
    if (Argument != ArgumentLocals.end() && Argument->second.View && Ty &&
        Ty->Kind == NdTypeKind::Int && Ty->SourceName.empty() &&
        Ty->Size == Argument->second.View->Size)
      Ty = Argument->second.View;
    if (auto It = PointerArgDestTypes.find(Name);
        It != PointerArgDestTypes.end() && It->second) {
      if (!Ty || Ty->Kind == NdTypeKind::Int ||
          Ty->Kind == NdTypeKind::Unknown ||
          (Ty->Kind == NdTypeKind::Ptr &&
           (!Ty->Pointee || Ty->Pointee->Kind != NdTypeKind::Struct ||
            Ty->Pointee->SourceName.empty())))
        Ty = It->second;
    }
    if (auto It = FieldForwardTypes.find(Name);
        It != FieldForwardTypes.end() && It->second) {
      const TypeRef Fwd = It->second;
      // Map cursor: untyped `int64_t v1` from `bins[i]` is a node pointer.
      // A join dest (`v5 = p->field`) must stay the scalar, not the
      // containing record FieldForwardTypes may have attached.  A record
      // the unit declares no typedef of keeps the scalar too: C spells it
      // by its tag alone.
      if (spellsRecordPointer(Fwd) &&
          (!Ty || Ty->Kind == NdTypeKind::Int ||
           Ty->Kind == NdTypeKind::Unknown ||
           (Ty->Kind == NdTypeKind::Ptr &&
            (!Ty->Pointee || Ty->Pointee->Kind != NdTypeKind::Struct ||
             Ty->Pointee->SourceName.empty()))))
        Ty = Fwd;
    }
    if (Name.empty() || DeclaredNames.count(Name) || IsStorageSlotName(Name) ||
        (ProjectFrameAliasesIntoStorage && FrameAliases.count(Name) &&
         !VisibleAssigned.count(Name)))
      continue;
    if (const auto Floating = FloatingViews.find(Name);
        Floating != FloatingViews.end() && Ty && Ty->Kind == NdTypeKind::Int &&
        !Ty->IsEnum && Ty->Size == Floating->second->Size &&
        CarrierWidths.at(Name) == Ty->Size && !AddressTakenNames.count(Name))
      Ty = Floating->second;
    if (TypeRef Stated = statedVariableTypeNamed(Name);
        Stated && !CanonicalVectorNames.count(Name)) {
      Ty = Stated;
      ExplicitDeclarations.erase(Name);
    }
    if (CopyForward.count(Name) && !VisibleAssigned.count(Name)) {
      auto ExplicitTy = ExplicitDeclarations.find(Name);
      DeferredDecls.emplace(Name, ExplicitTy == ExplicitDeclarations.end()
                                      ? DeferredDecl{Ty, {}}
                                      : ExplicitTy->second);
      continue;
    }
    // Frame-pointer temps and other HighIR names that never appear as a
    // C assignment must not be declared (`v2` inside `&var_m48`).
    // A join dest can still be used after both arm writes were hidden.
    if (!VisibleAssigned.count(Name) && !isEmittedParamName(Name) &&
        !JoinPhiNames.count(Name))
      continue;
    auto ExplicitTy = ExplicitDeclarations.find(Name);
    if (Name == InitialPointer && TransportedPointers.count(Name) &&
        Ty == TransportedPointers.at(Name) &&
        !Ty->Pointee->SourceName.empty() &&
        ExplicitTy == ExplicitDeclarations.end() &&
        !Analysis.DeadVars.count(Name)) {
      std::string Stem = Ty->Pointee->SourceName;
      Stem.front() = llvm::toLower(Stem.front());
      const auto Local = MemoryIdentifiers.allocate(Stem);
      if (!namesFileScope(Local) && !UsedVars.count(Local) &&
          !DeclaredNames.count(Local) && !DeferredDecls.count(Local)) {
        ProjectedResultNames[Name] = Local;
        DeclaredCTypes[Local] = Ty;
        DeclaredCNames.insert(Local);
        PointerInitializer = &Func.Body.front();
        continue;
      }
    }
    if (Name == ChoiceLocal && Ty && Ty->Kind == NdTypeKind::Int &&
        ExplicitTy == ExplicitDeclarations.end()) {
      DeferredDecls[Name] = DeferredDecl{Ty, {}};
      DeclaredCTypes[Name] = Ty;
      DeclaredCNames.insert(Name);
    } else {
      DeclaredNames.insert(Name);
      emitIndent(1);
      EmitDeclaration(Name, Ty, ExplicitTy);
    }
    const HighExpr *Inferred = nullptr;
    if (Printf != PrintfLoads.end() && Ty == Printf->second.View)
      Inferred = Printf->second.Destination;
    if (Argument != ArgumentLocals.end() && Ty && Ty == Argument->second.View)
      Inferred = Argument->second.Destination;
    if (Opts.SourceMap && Inferred &&
        ExplicitTy == ExplicitDeclarations.end()) {
      const auto Id = highSourceVariableId(Inferred->Var);
      auto &Vars = Opts.SourceMap->Variables;
      if (auto It = Vars.find({Func.Entry, Id}); It != Vars.end())
        It->second.Type = Ty;
    }
  }
  DeclaredCNames.insert(DeclaredNames.begin(), DeclaredNames.end());
  if (DeclaredNames.size() > Parameters)
    OS << "\n";
}

void HighCWriter::writeExceptionAnnotation(const HighFunc &Func) {
  if (!Opts.EmitComments || !Func.ExceptionMetadata)
    return;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  const ExceptionAddressRange Code =
      exceptionAnnotationCodeRange(Opts.Image, Func.Entry, EH);
  OS << "/* neverd.exception: encoding="
     << getExceptionEncodingName(EH.Encoding)
     << ", status=" << getExceptionParseStatusName(EH.ParseStatus)
     << ", personality=" << getExceptionPersonalityName(EH.Personality) << "\n";
  OS << " * code=[0x" << llvm::utohexstr(Code.Begin) << ", 0x"
     << llvm::utohexstr(Code.End) << ")";
  if (EH.UnwindInfoVA)
    OS << ", unwind=0x" << llvm::utohexstr(EH.UnwindInfoVA);
  OS << "\n";
  OS << " * highir.structured_regions=" << Func.StructuredExceptionRegions
     << ", fallback_regions=" << Func.UnstructuredExceptionRegions << "\n";

  writeSEHScopeAnnotation(Func);
  writeRegistrationAnnotation(Func);
  writeCxxScopeAnnotation(Func);
  if (EH.Itanium) {
    const ItaniumEHInfo &LSDA = *EH.Itanium;
    OS << " * itanium.lsda=0x" << llvm::utohexstr(LSDA.LSDAVA)
       << ", form=" << (LSDA.IsCallSiteAddressForm ? "call-site" : "sjlj")
       << ", call_sites=" << LSDA.CallSites.size()
       << ", actions=" << LSDA.Actions.size()
       << ", types=" << LSDA.TypeTable.size()
       << ", specs=" << LSDA.ExceptionSpecs.size() << "\n";
    for (size_t I = 0; I < LSDA.CallSites.size(); ++I) {
      const ItaniumCallSite &Site = LSDA.CallSites[I];
      OS << " * itanium.call_site[" << I << "]: ";
      if (LSDA.IsCallSiteAddressForm) {
        OS << "[0x" << llvm::utohexstr(Site.GuardedRange.Begin) << ", 0x"
           << llvm::utohexstr(Site.GuardedRange.End) << ")";
        if (Site.LandingPadVA)
          OS << " pad=0x" << llvm::utohexstr(Site.LandingPadVA);
        else
          OS << " pad=none";
      } else {
        // An SJLJ entry names neither a range nor a pad address.  What it has
        // is the number the frame stores to select it and the selector its
        // dispatch switch runs on, so those are what get reported rather than
        // a pair of zeroes dressed up as a range.
        OS << "index=" << Site.CallSiteIndex
           << " select=" << Site.NativeLandingPad;
      }
      if (Site.FirstActionOffset)
        OS << " action=+" << *Site.FirstActionOffset;
      OS << "\n";
    }
    for (const ItaniumAction &Action : LSDA.Actions) {
      OS << " * itanium.action[+" << Action.TableOffset
         << "]: filter=" << Action.TypeFilter;
      if (Action.NextActionOffset)
        OS << ", next=+" << *Action.NextActionOffset;
      OS << "\n";
    }
    for (const ItaniumTypeEntry &Type : LSDA.TypeTable) {
      OS << " * itanium.type[" << Type.Index << "]: ";
      if (Type.IsCatchAll)
        OS << "catch-all";
      else
        OS << "typeinfo=0x" << llvm::utohexstr(Type.TypeInfoVA);
      if (!Type.TypeName.empty())
        OS << " name=" << Type.TypeName;
      OS << "\n";
    }
    for (const ItaniumExceptionSpec &Spec : LSDA.ExceptionSpecs) {
      OS << " * itanium.spec[" << Spec.Index << "]: types=";
      if (Spec.TypeIndices.empty()) {
        OS << "none";
      } else {
        for (size_t I = 0; I < Spec.TypeIndices.size(); ++I)
          OS << (I ? "," : "") << Spec.TypeIndices[I];
      }
      OS << "\n";
    }
  }
  if (EH.GSCookie) {
    const GSCookieInfo &GS = *EH.GSCookie;
    OS << " * gs.cookie_offset=" << GS.CookieOffset
       << ", ehandler=" << GS.HasExceptionHandler
       << ", uhandler=" << GS.HasUnwindHandler;
    if (GS.HasAlignment)
      OS << ", alignment_base=" << GS.AlignmentBaseOffset
         << ", alignment=" << GS.Alignment;
    OS << "\n";
  }
  for (const std::string &Diagnostic : EH.Diagnostics)
    OS << " * diagnostic: " << Diagnostic << "\n";
  OS << " */\n";
}

const std::optional<X64DispatchFrame> &
HighCWriter::dispatchFrame(va_t Entry) const {
  auto [Known, Fresh] = DispatchFrames.try_emplace(Entry);
  if (Fresh)
    Known->second =
        SharedNameIndex
            ? x64DispatchFrame(*Opts.Image, Entry,
                               [&](va_t Addr) {
                                 return SharedNameIndex->functionNameAt(
                                     *Opts.Image, Addr);
                               })
            : x64DispatchFrame(*Opts.Image, Entry);
  return Known->second;
}

static bool isRegisterTailTransfer(const HighFunc &Func,
                                   const c_stub::COFFRegisterThunk &Thunk,
                                   Arch Architecture) {
  if (Func.Body.size() != 2 || Func.AnalysisOnly || Func.DoesNotReturn ||
      Func.SourceTypeHint || Func.IsVariadic || !Func.Params.empty() ||
      !Func.ReturnType || Func.ReturnType->Kind != NdTypeKind::Int ||
      Func.ReturnType->Size != sizeof(uint64_t) || Func.HasUnresolvedSEHFrame ||
      Func.ReturnProtection || !Func.ExceptionMetadata ||
      !Func.ExceptionMetadata->describesUnwindOnly() ||
      Func.ExceptionMetadata->CodeRange.Begin != Func.Entry ||
      Func.OriginalSize != Thunk.Size ||
      Func.ExceptionMetadata->CodeRange.size() != Thunk.Size)
    return false;
  const auto &Assign = Func.Body.front();
  const auto &Return = Func.Body.back();
  if (Assign.Kind != StmtKind::Assign || Assign.Addr != Func.Entry ||
      !Assign.Dst || Assign.Dst->Kind != ExprKind::Var ||
      Return.Kind != StmtKind::Return || Return.Addr != Func.Entry ||
      !Return.RetVal || Return.RetVal->Kind != ExprKind::Var ||
      Return.RetVal->Var != Assign.Dst->Var ||
      Return.RetVal->Var.Size != sizeof(uint64_t) ||
      Assign.Dst->Var.Size != sizeof(uint64_t))
    return false;
  const auto &Call = Assign.Val;
  if (!Call || Call->Kind != ExprKind::Call || !Call->IsIndirectCall ||
      !Call->IsTailCall || Call->CallSiteAddr != Func.Entry ||
      Call->DoesNotReturn || !Call->Operands.empty() || !Call->IndirectTarget)
    return false;
  const auto &Target = *Call->IndirectTarget;
  if (Thunk.DispatchSlot)
    return Target.Kind == ExprKind::Load && Target.Type &&
           Target.Type->Size == sizeof(uint64_t) &&
           Target.MemoryOrdering == NdMemoryOrdering::None &&
           Target.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Target.Operands.size() == 1 && Target.Operands.front() &&
           Target.Operands.front()->Kind == ExprKind::Const &&
           Target.Operands.front()->ConstVal == Thunk.DispatchSlot;
  if (Target.Kind != ExprKind::Var)
    return false;
  const MedVar &Reg = Target.Var;
  return Reg.Kind == MedVar::Reg && Reg.TheArch == Architecture &&
         Reg.Size == sizeof(uint64_t) && Reg.RegOff == Thunk.Register &&
         Reg.SSAVer == 0;
}

void HighCWriter::writeFunction(const HighFunc &Func) {
  // Native exception region labels are a definition's own: C labels have
  // function scope, and writeFunctionsInParallel writes each definition with
  // a writer copy that may have written any of the others first.
  NativeExceptionRegionNumber = 0;
  if (const auto Unbacked = UnbackedEscapes.find(&Func);
      Unbacked != UnbackedEscapes.end())
    throw std::invalid_argument("escaped image address 0x" +
                                llvm::utohexstr(Unbacked->second) +
                                " has no materializable storage extent");
  if (const auto Unmapped = UnmappedRepeatedAccesses.find(&Func);
      Unmapped != UnmappedRepeatedAccesses.end())
    throw std::invalid_argument("repeated image access at 0x" +
                                llvm::utohexstr(Unmapped->second) +
                                " crosses its mapped storage");
  const auto SourceBody = sourceBodyOrigin(Func);
  llvm::SaveAndRestore<CSourceMap *> SourceMapScope(
      Opts.SourceMap, SourceBody ? nullptr : Opts.SourceMap);
  llvm::SaveAndRestore<CSourceRecorder *> RecorderScope(
      SourceRecorder, SourceBody ? nullptr : SourceRecorder);
  if (SourceBody && Opts.EmitComments)
    OS << "/* Specialized C body of 0x" << llvm::utohexstr(*SourceBody)
       << "; signature belongs to this source helper. */\n";
  if (Opts.Image && !Func.SourceTypeHint && dispatchFrame(Func.Entry) &&
      (!EmitFunctionWrapper || Opts.TheArch != Arch::X64))
    throw std::invalid_argument(
        "physical dispatch bridges require a complete x64 function");
  if (const auto It = Win32MathThunks.find(&Func);
      EmitFunctionWrapper && It != Win32MathThunks.end()) {
    OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry) << " */\n";
    It->second.writeThunk(OS, functionIdentifier(Func));
    return;
  }
  if (EmitFunctionWrapper && !SourceBody && !PortableInterface && Opts.Image &&
      Opts.PrecallMemory == Win64PrecallMemory::None &&
      Opts.Format == BinaryFormat::COFF && Opts.TheArch == Arch::X86 &&
      !Func.SourceTypeHint && Func.Params.size() <= 3) {
    const auto EmitContext = [&]() {
      const auto Get = [&](va_t VA) -> const HighFunc * {
        const auto It = DefinedFunctionsByAddress.find(VA);
        return It == DefinedFunctionsByAddress.end() ? nullptr : It->second;
      };
      const auto Plain = [&](const HighFunc &F) {
        return !F.SourceTypeHint && !F.IsVariadic && !F.AnalysisOnly &&
               !F.ReturnsNoValue && !F.HasUnresolvedSEHFrame &&
               !F.ReturnProtection && !debugFunction(F) &&
               !sourceBodyOrigin(F) &&
               !userDeclaresCallee(functionIdentifier(F)) &&
               !Opts.Image->functionHasBytePatch(F.Entry);
      };
      if (Func.Params.size() == 3 && Plain(Func) &&
          typeToC(Func.ReturnType) == "int8_t" &&
          typeToC(Func.Params[0].Type) == "void*" &&
          typeToC(Func.Params[1].Type) == "int32_t" &&
          typeToC(Func.Params[2].Type) == "int32_t") {
        if (auto Init = c_stub::Win32Onexit::read(*Opts.Image, Func.Entry)) {
          const auto Binds = [&](va_t PC, llvm::StringRef Name, size_t Args) {
            if (userDeclaresCallee(Name))
              return false;
            if (auto *Target = Get(PC))
              return Plain(*Target) && Target->Params.size() == Args &&
                     functionIdentifier(*Target) == Name;
            return DefinedFunctionsByAddress.size() == 1 &&
                   imageFunctionSymbol(PC).empty();
          };
          const auto &I = Init->Code;
          if (Func.OriginalSize != I.End - Func.Entry ||
              !Binds(I.Query, Init->Query, 0) ||
              !Binds(I.Report, Init->Report, 1) ||
              userDeclaresCallee("_initialize_onexit_table") ||
              userDeclaresCallee("_seh_filter_dll"))
            return false;
          for (const auto &B : ImageBackings) {
            if (I.Flag < B.Base || I.Flag >= B.End || I.Table < B.Base ||
                I.Table + 24 > B.End || B.Header || B.External ||
                B.UsesOriginalAddress)
              continue;
            OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry)
               << " */\n";
            const auto Decl = "int8_t " + functionIdentifier(Func) +
                              "(void* arg0, int32_t arg1, int32_t arg2)";
            Init->write(OS, Decl, backingObject(B), B.Base, B.Pad);
            return true;
          }
          return false;
        }
      }
      if (Func.Params.size() == 1) {
        if (auto R = c_stub::Win32StackReport::read(*Opts.Image, Func.Entry)) {
          const auto Type = typeToC(Func.ReturnType);
          if (!Plain(Func) || R->End != Func.Entry + Func.OriginalSize ||
              (Type != "int32_t" && Type != "uint32_t") ||
              typeToC(Func.Params[0].Type) != Type ||
              userDeclaresCallee("memset") ||
              userDeclaresCallee("IsProcessorFeaturePresent") ||
              userDeclaresCallee("IsDebuggerPresent") ||
              userDeclaresCallee("SetUnhandledExceptionFilter") ||
              userDeclaresCallee("UnhandledExceptionFilter"))
            return false;
          // A standalone selection can omit the one-store helper, the
          // only reference to this word. Use the original image storage
          // contract just as the LLVM writer does. Never shadow a backing.
          if (DefinedFunctionsByAddress.size() == 1 && ImageBackings.empty() &&
              ImageObjects.empty()) {
            const std::string Base = "unk_" + llvm::utohexstr(Opts.Image->Base);
            OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry)
               << " */\n";
            R->writeOriginal(OS, functionIdentifier(Func), Type, Base,
                             Opts.Image->Base);
            return true;
          }
          for (const auto &B : ImageBackings) {
            if (R->ResetWord < B.Base || va_t(R->ResetWord) + 4 > B.End ||
                B.Header || B.External || B.UsesOriginalAddress)
              continue;
            const std::string Storage =
                backingObject(B) + "+" +
                std::to_string(B.Pad + (R->ResetWord - B.Base));
            OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry)
               << " */\n";
            R->write(OS, functionIdentifier(Func), Type, Storage);
            return true;
          }
          return false;
        }
      }
      if (Func.Params.size() == 2) {
        if (!Plain(Func) || UnitCallTargets.count(functionIdentifier(Func)) ||
            AddressTakenDefinitions.count(&Func) ||
            userDeclaresCallee("_except_handler4_common"))
          return false;
        const auto Frame =
            c_stub::Win32RegistrationPrologue::read(*Opts.Image, Func.Entry);
        if (!Frame || Func.OriginalSize != Frame->Size)
          return false;
        const auto *Translate = Get(Frame->Translate);
        const auto *Check = Get(Frame->Check);
        const auto Type = typeToC(Func.ReturnType);
        if (!Translate || Translate->Params.size() != 1 || !Plain(*Translate) ||
            !Check || Check->Params.size() != 1 || Check->SourceTypeHint ||
            Check->IsVariadic || Check->AnalysisOnly || debugFunction(*Check) ||
            sourceBodyOrigin(*Check) ||
            userDeclaresCallee(functionIdentifier(*Check)) ||
            (Type != "int32_t" && Type != "uint32_t") ||
            typeToC(Func.Params[0].Type) != Type ||
            typeToC(Func.Params[1].Type) != Type)
          return false;
        for (const auto &B : ImageBackings) {
          if (Frame->Cookie < B.Base || Frame->Cookie + 4 > B.End || B.Header ||
              B.External || B.UsesOriginalAddress)
            continue;
          const std::string Storage =
              backingObject(B) + "+" +
              std::to_string(B.Pad + (Frame->Cookie - B.Base));
          OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry) << " */\n";
          Frame->write(OS, functionIdentifier(Func), Type, Storage,
                       functionIdentifier(*Translate),
                       functionIdentifier(*Check));
          return true;
        }
        return false;
      }
      constexpr unsigned Prologue = 3;
      const HighFunc *Start = &Func;
      const HighFunc *Body = &Func;
      // Splitting the fall-through adds a synthetic call at the boundary.
      // Check the return of that very call instead of trusting the inferred
      // extent of the prologue, which includes the synthetic operation.
      const auto Forwards = [&](const HighFunc &F, const HighFunc *Target) {
        if (!Target || !F.Params.empty() || !Target->Params.empty() ||
            F.Body.size() != 2 || F.Entry + Prologue != Target->Entry)
          return false;
        const auto &Assign = F.Body.front();
        const auto &Ret = F.Body.back();
        return Assign.Kind == StmtKind::Assign && Assign.Dst &&
               Assign.Dst->Kind == ExprKind::Var && Assign.Val &&
               Assign.Val->Kind == ExprKind::Call &&
               !Assign.Val->IsIndirectCall && Assign.Val->Operands.empty() &&
               calledDefinition(*Assign.Val) == Target &&
               Ret.Kind == StmtKind::Return && Ret.RetVal &&
               Ret.RetVal->Kind == ExprKind::Var &&
               Ret.RetVal->Var == Assign.Dst->Var;
      };
      if (Func.Params.empty()) {
        if (const auto *Next = Get(Func.Entry + Prologue); Forwards(Func, Next))
          Body = Next;
        else if (Func.Entry >= Prologue)
          if (const auto *Prior = Get(Func.Entry - Prologue);
              Prior && Forwards(*Prior, &Func))
            Start = Prior;
      }
      const auto R = c_stub::Win32ContextReport::read(*Opts.Image, Start->Entry,
                                                      Body->Params.size());
      if (!R)
        return false;
      const auto *Submit = Get(R->Submit);
      if (!Submit || !Plain(*Body) || !Plain(*Start) ||
          Submit->Params.size() != 1 ||
          R->End != Body->Entry + Body->OriginalSize)
        return false;
      const auto Eax = imageBackingAddress(R->Eax);
      const auto Record = imageBackingAddress(R->Record);
      const auto Info = imageBackingAddress(R->Info);
      if (!Eax || !Record || !Info)
        return false;
      c_stub::Win32ContextReport::Bindings Storage;
      Storage.Eax = *Eax;
      Storage.Record = *Record;
      Storage.Info = *Info;
      if (!R->Args)
        for (unsigned I = 0; I != 2; ++I) {
          const auto Cookie = imageBackingAddress(R->Cookies[I]);
          if (!Cookie)
            return false;
          Storage.Cookies[I] = *Cookie;
        }
      const auto Type = typeToC(Func.ReturnType);
      if (Type != "int32_t" && Type != "uint32_t")
        return false;
      std::vector<std::string> Parameters;
      for (const HighParam &P : Func.Params) {
        const std::string Param = typeToC(P.Type);
        if (Param != "int32_t" && Param != "uint32_t" && Param != "void*")
          return false;
        Parameters.push_back(Param);
      }
      OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry) << " */\n";
      if (&Func != Body)
        OS << "__attribute__((naked)) " << Type << " "
           << functionIdentifier(Func)
           << "(void) {\n"
              "    __asm__(\"pushl %ebp\\n\\tmovl %esp, %ebp\\n\\tjmp _"
           << functionIdentifier(*Body) << "\");\n}\n";
      else
        R->write(OS, functionIdentifier(Func), Storage,
                 functionIdentifier(*Submit), Start != Body, Type, Parameters);
      return true;
    };
    if (EmitContext())
      return;
  }
  if (EmitFunctionWrapper && !SourceBody && !PortableInterface && Opts.Image &&
      Opts.PrecallMemory == Win64PrecallMemory::None &&
      Opts.TheArch == Arch::AArch64 && Opts.Format == BinaryFormat::COFF &&
      !Func.AnalysisOnly && !Func.DoesNotReturn && !Func.SourceTypeHint &&
      !Func.IsVariadic && Func.Params.empty() && !Func.ReturnProtection &&
      !Func.HasUnresolvedSEHFrame && !debugFunction(Func) &&
      Func.ExceptionMetadata && Func.ExceptionMetadata->describesUnwindOnly() &&
      (Func.ReturnsNoValue ||
       (Func.ReturnType && Func.ReturnType->Kind == NdTypeKind::Void)))
    if (auto Leaf = c_stub::coffArm64RegisterLeaf(*Opts.Image, Func.Entry)) {
      OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry) << " */\n";
      writeExceptionAnnotation(Func);
      Leaf->write(OS, functionIdentifier(Func));
      return;
    }
  if (EmitFunctionWrapper && !SourceBody && !PortableInterface && Opts.Image &&
      Opts.PrecallMemory == Win64PrecallMemory::None &&
      Opts.Format == BinaryFormat::COFF && Func.Body.size() == 2)
    if (auto Thunk =
            c_stub::coffRegisterThunk(*Opts.Image, Func.Entry, Opts.TheArch);
        Thunk && isRegisterTailTransfer(Func, *Thunk, Opts.TheArch) &&
        !debugFunction(Func)) {
      const std::string Identifier = functionIdentifier(Func);
      std::string Symbol;
      if (auto It = FunctionSymbolNames.find(&Func);
          Opts.EmitComments && It != FunctionSymbolNames.end())
        Symbol = symbolComment(It->second, Identifier);
      OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry) << " */\n";
      writeExceptionAnnotation(Func);
      std::string SlotAddress;
      if (const auto Slot = Thunk->DispatchSlot) {
        if (auto Address = imageBackingAddress(Slot))
          SlotAddress = *Address;
        else if (auto Name = imageObjectName(Slot))
          SlotAddress = "&" + *Name;
        else {
          // A standalone function has no backing definition. Bind the
          // same pointer-sized external object as the LLVM C listing.
          const auto Object = makeDataName(Slot, true, sizeof(uint64_t));
          OS << "extern uint64_t " << Object << ";\n";
          SlotAddress = "&" + Object;
        }
      }
      Thunk->write(OS, Identifier, typeToC(Func.ReturnType), Symbol,
                   SlotAddress);
      return;
    }
  if (Opts.Image && EmitFunctionWrapper)
    if (auto Reg = x86GetPcThunkRegister(*Opts.Image, Func.Entry)) {
      const std::string Identifier = functionIdentifier(Func);
      std::string Symbol;
      if (auto It = FunctionSymbolNames.find(&Func);
          Opts.EmitComments && It != FunctionSymbolNames.end())
        Symbol = symbolComment(It->second, Identifier);
      c_stub::writeGetPcThunk(OS, Identifier, typeToC(Func.ReturnType), *Reg,
                              Symbol);
      return;
    }

  if (Opts.Image)
    if (const std::string Import =
            c_stub::variadicImportOfStub(*Opts.Image, Func.Entry);
        !Import.empty()) {
      if (EmitFunctionWrapper)
        OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry) << " */\n";
      HighExpr Slot;
      Slot.CallAddr = Func.Entry;
      c_stub::writeVariadicImportStub(
          OS,
          c_stub::variadicStubName(functionIdentifier(Func), Import,
                                   Func.Entry),
          Import, importSlotIdentifier(Slot), libc::libcVariadicForward(Import),
          Opts.libcVariant(), Opts.TheArch, Opts.Format, Opts.Image,
          Func.Entry);
      return;
    }
  // So does one of a variadic routine this file defines, which the image
  // reaches through its own symbol's PLT slot: C passes no `...` on.
  if (const HighFunc *Routine = variadicOwnRoutineOfStub(Func)) {
    if (EmitFunctionWrapper)
      OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry) << " */\n";
    c_stub::writeVariadicImportStub(
        OS, functionIdentifier(Func), functionIdentifier(*Routine), {}, nullptr,
        Opts.libcVariant(), Opts.TheArch, Opts.Format);
    return;
  }
  if (EmitFunctionWrapper)
    OS << x86NativeFunctionPreamble(Func, Opts.TheArch);
  if (GuardAnalysisOnlyFunctions && isAnalysisOnlyFunction(Func)) {
    writeAnalysisOnlyFunction(Func);
    return;
  }
  writeFunctionProjection(Func);
}

void HighCWriter::writeAnalysisOnlyFunction(const HighFunc &Func) {
  if (Opts.Format == BinaryFormat::COFF && !Opts.StructuredExceptionSyntax &&
      Func.ExceptionMetadata)
    if (auto Why = coff_loader::msvcCxxBridgeRefusal(
            Opts.TheArch, *Func.ExceptionMetadata, /*Image=*/nullptr);
        !Why.empty())
      OS << "#error \"" << Why << "\"\n";
  if (Opts.EmitComments) {
    if (Func.AnalysisOnly)
      OS << "/* neverd.analysis-only: tentative control flow or deferred "
            "native state proof; not binary-output evidence. */\n";
    else if (const auto Refusal = MsvcRefusals.find(&Func);
             Refusal != MsvcRefusals.end())
      OS << "/* neverd.analysis-only: recovered Windows SEH/C++ as readable C; "
         << Refusal->second << ". */\n";
    else if (const auto Go = GoRefusals.find(&Func); Go != GoRefusals.end())
      OS << "/* neverd.analysis-only: recovered Go defer, panic and recover "
            "as readable C; "
         << Go->second << ". */\n";
    else if (const std::string Gap = itaniumSupportGap(Func); !Gap.empty())
      OS << "/* neverd.analysis-only: recovered C++ exception flow as readable "
            "C; "
         << Gap << ". */\n";
    else
      OS << "/* neverd.analysis-only: recovered Windows SEH/C++ as readable C. "
            "*/\n";
  }
  if (Func.HasUnresolvedSEHFrame)
    OS << "/* neverd.seh: runtime stack has no recovered frame; entry values "
          "stay explicit. Native reconstruction is unavailable. */\n";
  writeFunctionProjection(Func);
}

void HighCWriter::indexFrameSlotNames() {
  auto &Index = FrameSlotOffsetsByName.emplace();
  for (const auto &[Offset, Slot] : FrameSlots)
    Index[Slot.Name].push_back(Offset);
}

void HighCWriter::collectFrameAliases(const HighFunc &Func) {
  FrameAliases.clear();
  AmbiguousFrameAliases.clear();
  // Each assignment to a name, and the assigned names its value reads. A name
  // is an alias of one place of the frame where every assignment gives it that
  // place. A loop reads a name before the assignment that says what it holds:
  // what depends on it waits until that is known.
  struct Assignment {
    unsigned Name;
    const HighExpr *Value;
    bool InHandler;
    llvm::SmallVector<unsigned, 2> Reads = {};
    bool Waits = true;
  };
  struct AssignedName {
    std::string Text;
    /// The assignments that read it.
    llvm::SmallVector<unsigned, 2> Readers = {};
    /// Whether some assignment gives it a value that is no frame address.
    bool Other = false;
  };
  std::vector<Assignment> Assignments;
  std::vector<AssignedName> Names;
  llvm::StringMap<unsigned> Numbers;
  const std::function<void(const std::vector<HighStmt> &, bool)> Collect =
      [&](const std::vector<HighStmt> &Stmts, bool InHandler) {
        for (const HighStmt &S : Stmts) {
          if (!Analysis.DeadStmts.count(&S) && S.Kind == StmtKind::Assign &&
              S.Dst && S.Val && isNamedValueExpr(*S.Dst) &&
              S.Dst->Var.Kind != MedVar::Param)
            if (std::string Name = varName(S.Dst->Var); !Name.empty()) {
              const auto [It, New] = Numbers.try_emplace(
                  Name, static_cast<unsigned>(Names.size()));
              if (New)
                Names.push_back({std::move(Name)});
              Assignments.push_back({It->second, S.Val.get(), InHandler});
            }
          Collect(S.Body, InHandler);
          Collect(S.ElseBody, InHandler);
          for (const SwitchCase &C : S.Cases)
            Collect(C.Body, InHandler);
          Collect(S.DefaultBody, InHandler);
          // A cleanup's registers are its own.
          for (size_t I = 0; I < S.EHClauseBodies.size(); ++I)
            if (I >= S.EHClauses.size() ||
                S.EHClauses[I].Kind != HighEHClauseKind::CxxCleanup)
              Collect(S.EHClauseBodies[I], true);
        }
      };
  Collect(Func.Body, false);
  for (unsigned At = 0; At < Assignments.size(); ++At) {
    const std::function<void(const HighExpr &)> Read = [&](const HighExpr &E) {
      if (isNamedValueExpr(E))
        if (const auto It = Numbers.find(varName(E.Var)); It != Numbers.end())
          if (!llvm::is_contained(Assignments[At].Reads, It->second)) {
            Assignments[At].Reads.push_back(It->second);
            Names[It->second].Readers.push_back(At);
          }
      E.forEachChildExpr([&](const ExprPtr &Child) {
        if (Child)
          Read(*Child);
      });
    };
    Read(*Assignments[At].Value);
  }
  const auto IsKnown = [&](const AssignedName &Name) {
    return Name.Other || FrameAliases.count(Name.Text) ||
           AmbiguousFrameAliases.count(Name.Text);
  };
  // Tells what the assignment makes of its name. Returns whether the name
  // changed: from an unknown one to an alias, and from that to none.
  const auto Settle = [&](const Assignment &A) {
    AssignedName &Name = Names[A.Name];
    if (Name.Other)
      return false;
    const bool ReadsOther =
        llvm::any_of(A.Reads, [&](unsigned Read) { return Names[Read].Other; });
    if (!ReadsOther) {
      if (llvm::any_of(A.Reads,
                       [&](unsigned Read) { return !IsKnown(Names[Read]); }))
        return false;
      const llvm::SaveAndRestore Handler(InEHClauseBody, A.InHandler);
      if (const auto Disp = frameDisplacement(*A.Value)) {
        if (AmbiguousFrameAliases.count(Name.Text))
          return false;
        const auto [It, New] = FrameAliases.try_emplace(Name.Text, *Disp);
        if (New || It->second == *Disp)
          return New;
        FrameAliases.erase(It);
        AmbiguousFrameAliases.insert(Name.Text);
        return true;
      }
      if (!constAddress(*A.Value) && typedMemberAccess(*A.Value)) {
        FrameAliases.erase(Name.Text);
        return AmbiguousFrameAliases.insert(Name.Text).second;
      }
    }
    Name.Other = true;
    FrameAliases.erase(Name.Text);
    return true;
  };
  std::vector<unsigned> Work;
  const auto Wait = [&](unsigned At) {
    if (!Assignments[At].Waits) {
      Assignments[At].Waits = true;
      Work.push_back(At);
    }
  };
  for (unsigned At = Assignments.size(); At-- > 0;)
    Work.push_back(At);
  const auto Run = [&] {
    while (!Work.empty()) {
      const unsigned At = Work.back();
      Work.pop_back();
      Assignments[At].Waits = false;
      if (Settle(Assignments[At]))
        llvm::for_each(Names[Assignments[At].Name].Readers, Wait);
    }
  };
  Run();
  // What only its own assignments say starts nowhere.
  for (AssignedName &Name : Names)
    if (!IsKnown(Name)) {
      Name.Other = true;
      llvm::for_each(Name.Readers, Wait);
    }
  Run();
}

void HighCWriter::collectNamedFrameSlots(const HighFunc &Func) {
  FrameSlotOffsetsByName.reset();
  FrameSlots.clear();
  FrameAddressEscapes = false;
  collectFrameAliases(Func);
  std::map<int64_t, TypeRef> InferredSlotTypes;
  auto Note = [&](const HighExpr *Addr, const TypeRef &Ty,
                  bool AddressTaken = false, bool IsStore = false,
                  uint64_t Bytes = 0) {
    if (!Addr)
      return;
    const auto Disp = frameDisplacement(*Addr);
    if (!Disp)
      return;
    if (Ty) {
      auto &Inferred = InferredSlotTypes[*Disp];
      if (!Inferred || Ty->Size > Inferred->Size ||
          (Ty->Size == Inferred->Size && Ty->Kind == NdTypeKind::Struct &&
           Inferred->Kind != NdTypeKind::Struct))
        Inferred = Ty;
    }
    NamedFrameSlot &Slot = FrameSlots[*Disp];
    if (Bytes && certifiedFrameStorageDisplacement(*Addr) != Disp)
      Bytes = 0;
    if (AddressTaken) {
      if (!Slot.AddressTaken || !Bytes)
        Slot.BorrowedBytes = Bytes;
      else if (Slot.BorrowedBytes)
        Slot.BorrowedBytes = std::max(Slot.BorrowedBytes, Bytes);
      Slot.AddressTaken = true;
    } else {
      Slot.UsedAsMemory = true;
    }
    const std::string Synthetic = frameSlotName(*Disp);
    const std::string DebugName = debugNameForDisplacement(Func, *Disp);
    if (!DebugName.empty())
      Slot.Name = DebugName;
    else if (Slot.Name.empty() || isReservedParamDisplayName(Slot.Name))
      Slot.Name = Synthetic;
    if (const TypeRef DebugTy = debugTypeForDisplacement(Func, *Disp))
      Slot.Type = DebugTy;
    else if (Ty &&
             (!Slot.Type || Ty->Size > Slot.Type->Size ||
              (Ty->Size == Slot.Type->Size && Ty->Kind == NdTypeKind::Struct &&
               Slot.Type->Kind != NdTypeKind::Struct)))
      Slot.Type = Ty;
    if (IsStore && Ty && Ty->Size &&
        (!Slot.MinStoreSize || Ty->Size < Slot.MinStoreSize))
      Slot.MinStoreSize = Ty->Size;
  };
  // A frame displacement used as a value prints as `&var_N`. Mark it
  // address-taken so copy-forward/DeadVars cannot drop the declaration.
  // The width of the access whose address Walk is in, and each slot a
  // run-time choice picks as such an address, with that width.
  uint16_t AccessBytes = 0;
  std::vector<std::pair<int64_t, uint16_t>> ChosenAccesses;
  const std::map<std::string, TypeRef> Accessed = accessedTypes(Func);
  std::function<void(const HighExpr &, bool, uint64_t)> Visit;
  const auto Walk = [&](const HighExpr &E, bool AsAddress, uint64_t Bytes = 0) {
    Visit(E, AsAddress, Bytes);
  };
  const auto WalkAccessAddress = [&](const HighExpr &Address,
                                     const TypeRef &Access) {
    const uint16_t Saved = AccessBytes;
    AccessBytes = Access ? Access->Size : 0;
    Walk(Address, true);
    AccessBytes = Saved;
  };
  Visit = [&](const HighExpr &E, bool AsAddress, uint64_t Bytes) {
    if (E.Kind == ExprKind::Load && !E.Operands.empty() && E.Operands[0]) {
      Note(E.Operands[0].get(), E.Type);
      WalkAccessAddress(*E.Operands[0], E.Type);
      return;
    }
    if (E.Kind == ExprKind::Store && E.Operands.size() >= 2) {
      Note(E.Operands[0].get(), E.Operands[1] ? E.Operands[1]->Type : nullptr,
           /*AddressTaken=*/false, /*IsStore=*/true);
      if (const auto Disp =
              E.Operands[0] ? frameDisplacement(*E.Operands[0]) : std::nullopt)
        FrameSlots[*Disp].FilterWrites = true;
      if (E.Operands[0])
        WalkAccessAddress(*E.Operands[0],
                          E.Operands[1] ? E.Operands[1]->Type : nullptr);
      if (E.Operands[1])
        Walk(*E.Operands[1], false);
      return;
    }
    if (E.Kind == ExprKind::Addr && !E.Operands.empty() && E.Operands[0] &&
        E.Operands[0]->Kind == ExprKind::Load &&
        !E.Operands[0]->Operands.empty()) {
      Note(E.Operands[0]->Operands[0].get(), E.Operands[0]->Type,
           /*AddressTaken=*/true, /*IsStore=*/false, Bytes);
      if (E.Operands[0]->Operands[0])
        Walk(*E.Operands[0]->Operands[0], true);
      return;
    }
    if (!AsAddress && frameDisplacement(E)) {
      // The slot an indexed access starts at is not as wide as its address.
      Note(&E, Bytes || AccessBytes ? nullptr : E.Type, /*AddressTaken=*/true,
           /*IsStore=*/false, Bytes);
      return;
    }
    // A run-time choice of an access's address (`(p & m) | (&slot & ~m)`,
    // `csel` between slots) picks a whole slot or other frame bytes; which
    // one is settled once the slots have their types.
    if (AsAddress && E.Kind == ExprKind::BinOp &&
        (E.Op == NdOp::INT_AND || E.Op == NdOp::INT_OR ||
         E.Op == NdOp::INT_XOR || E.Op == NdOp::SELECT)) {
      // Rounding a known frame base down to a proved alignment is not a
      // choice between addresses. The access is to the final displacement,
      // not also to a fictitious word at the unaligned base.
      if (E.Op == NdOp::INT_AND && certifiedFrameStorageDisplacement(E))
        return;
      for (const ExprPtr &Op : E.Operands) {
        if (!Op)
          continue;
        if (const auto Disp = frameDisplacement(*Op)) {
          Note(Op.get(), nullptr);
          ChosenAccesses.push_back({*Disp, AccessBytes});
        } else {
          Walk(*Op, true);
        }
      }
      return;
    }
    // A non-affine access consumes its component addresses as values. They
    // still need storage and initializers when split into bytes or rebuilt
    // by arithmetic, even though the complete address names no fixed slot.
    const bool ChildIsAddress = AsAddress && frameDisplacement(E);
    // What a call inside such an address gets is a value of its own.
    const uint16_t Saved = AccessBytes;
    if (E.Kind == ExprKind::Call)
      AccessBytes = 0;
    for (const ExprPtr &Op : E.Operands)
      if (Op)
        Walk(*Op, ChildIsAddress);
    // An indirect call's target is read like an operand: a function pointer
    // kept in a frame slot is that slot.
    if (E.IndirectTarget)
      Walk(*E.IndirectTarget, false);
    AccessBytes = Saved;
  };
  // A used return can expose the destination's address. Pass a count
  // only to an immediate argument, never into the expression computing it.
  const auto WalkDiscardedCall = [&](const HighExpr &Call) {
    if (frameStorageAlignmentHolds(Call))
      return;
    const auto Arity = Call.Operands.size();

    if (Call.Kind != ExprKind::Call || !Opts.Image || !Call.CallAddr ||
        (Arity != 2 && Arity != 3) || !Call.Operands.back() ||
        Call.Operands.back()->Kind != ExprKind::Const ||
        !Call.Operands.back()->ConstVal || calledDefinition(Call)) {
      Walk(Call, false);
      return;
    }
    const unsigned Pointers =
        importBytePointerCount(*Opts.Image, Call.CallAddr, Arity);
    if (!Pointers) {
      Walk(Call, false);
      return;
    }
    if (const auto FS = debugCallee(Call);
        FS && isUserFunctionDeclaration(*FS)) {
      Walk(Call, false);
      return;
    }
    for (size_t I = 0; I < Arity; ++I)
      if (const auto &Operand = Call.Operands[I])
        Walk(*Operand, false,
             I < Pointers ? Call.Operands.back()->ConstVal : 0);
    if (Call.IndirectTarget)
      Walk(*Call.IndirectTarget, false);
  };
  std::function<void(const std::vector<HighStmt> &, bool)> WalkNotes;
  WalkNotes = [&](const std::vector<HighStmt> &Stmts, bool InHandler) {
    const bool Saved = InEHClauseBody;
    InEHClauseBody = InHandler;
    for (const HighStmt &S : Stmts) {
      if (!Analysis.DeadStmts.count(&S) && !stmtHiddenFromC(S)) {
        if (S.Kind == StmtKind::Store && S.StoreAddr)
          Note(S.StoreAddr.get(), S.StoreVal ? S.StoreVal->Type : nullptr,
               /*AddressTaken=*/false, /*IsStore=*/true);
        if (S.Kind == StmtKind::Assign && S.Dst &&
            S.Dst->Kind == ExprKind::Load && !S.Dst->Operands.empty())
          Note(S.Dst->Operands[0].get(), S.Dst->Type, /*AddressTaken=*/false,
               /*IsStore=*/true);
        if (S.StoreAddr)
          WalkAccessAddress(*S.StoreAddr,
                            S.StoreVal ? S.StoreVal->Type : nullptr);
        if (S.StoreVal)
          Walk(*S.StoreVal, false);
        if (S.Dst)
          Walk(*S.Dst, S.Dst->Kind == ExprKind::Load);
        if (S.Val) {
          // A choice that several accesses share stands in a variable.
          const bool Chooses = S.Dst && isNamedValueExpr(*S.Dst) &&
                               S.Val->Kind == ExprKind::BinOp &&
                               S.Val->Op == NdOp::SELECT;
          const auto Through =
              Chooses ? Accessed.find(varName(S.Dst->Var)) : Accessed.end();
          if (S.Val->Kind == ExprKind::Call &&
              (Analysis.OmittedCallResults.count(&S) || knownVoidCall(*S.Val)))
            WalkDiscardedCall(*S.Val);
          else if (Through != Accessed.end() && Through->second)
            WalkAccessAddress(*S.Val, Through->second);
          else
            Walk(*S.Val, false);
        }
        if (S.Cond)
          Walk(*S.Cond, false);
        if (S.RetVal)
          Walk(*S.RetVal, false);
        if (S.CallExpr)
          WalkDiscardedCall(*S.CallExpr);
        if (S.SwitchExpr)
          Walk(*S.SwitchExpr, false);
        // What a filter's value reads and writes of the frame it names as the
        // try's own code does (HighEHClause::FilterValue).
        for (const HighEHClause &Clause : S.EHClauses)
          if (Clause.FilterValue)
            Walk(*Clause.FilterValue, false);
      }
      WalkNotes(S.Body, InHandler);
      WalkNotes(S.ElseBody, InHandler);
      for (const auto &C : S.Cases)
        WalkNotes(C.Body, InHandler);
      WalkNotes(S.DefaultBody, InHandler);
      for (const auto &ClauseBody : S.EHClauseBodies)
        WalkNotes(ClauseBody, true);
    }
    InEHClauseBody = Saved;
  };
  WalkNotes(Func.Body, false);
  // Variables of several scopes can have one name, which one object keeps.
  // The others go by their places.
  std::set<std::string> SlotNames;
  for (auto &[Disp, Slot] : FrameSlots)
    if (!SlotNames.insert(Slot.Name).second)
      Slot.Name = frameSlotName(Disp);
  // The names of the slots tell what more of the values are.
  collectFrameAliases(Func);
  for (auto &[Disp, Slot] : FrameSlots)
    if (!Slot.Type)
      Slot.Type = NdType::makeInt(4);
  for (auto &[Disp, Slot] : FrameSlots) {
    if (Opts.FrameVariables)
      if (const auto It = Opts.FrameVariables->find(Disp);
          It != Opts.FrameVariables->end()) {
        if (Slot.Type->Size != It->second.Type->Size)
          throw std::runtime_error(
              "The named stack slot has an incompatible source extent");
        Slot.Name = It->second.Name;
        Slot.Type = It->second.Type;
        StatedLocalTypes[Slot.Name] = Slot.Type;
      }
    const std::string Id = "stack:" + std::to_string(Disp);
    if (Opts.SourceMap && !sourceBodyOrigin(Func)) {
      SourceVariable Variable;
      Variable.Function = Func.Entry;
      Variable.Id = Id;
      Variable.Name = Slot.Name;
      Variable.Bytes = Slot.Type->Size;
      Variable.Type = Slot.Type;
      Variable.StackOffset = Disp;
      recordSourceVariable(Opts.SourceMap->Variables, std::move(Variable));
    }
    if (Opts.VariableTypes)
      if (TypeRef Stated =
              Opts.VariableTypes->local(Func.Entry, Id, Slot.Type->Size)) {
        if (!SourceVariableTypes::compatible(Slot.Type, Slot.Type->Size))
          throw std::runtime_error(
              "source slot typing requires a scalar or pointer value");
        if ((Stated->Kind == NdTypeKind::Float) !=
            (Slot.Type->Kind == NdTypeKind::Float))
          throw std::runtime_error(
              "source slot type changes floating-point bit interpretation");
        Slot.Type = Stated;
        StatedLocalTypes[Slot.Name] = Stated;
      }
  }
  // A choice that picks a whole slot for an access of its width leaves the
  // slot a named local; another access through it reaches bytes no single
  // local holds.
  for (const auto &[Disp, Bytes] : ChosenAccesses)
    if (const auto It = FrameSlots.find(Disp); It != FrameSlots.end()) {
      if (Bytes && It->second.Type->Size == Bytes)
        It->second.Chosen = true;
      else {
        It->second.AddressTaken = true;
        It->second.BorrowedBytes = 0;
      }
    }

  // Slots that only share bytes keep their addresses to themselves; the
  // slots marked below are address-taken for their storage, not escapes.
  FrameAddressEscapes = llvm::any_of(
      FrameSlots, [](const auto &Entry) { return Entry.second.AddressTaken; });

  // Slots that share bytes are one object, not separate variables: a byte
  // stored at -0x82 changes what a later read of the eight bytes at -0x84
  // sees.  Each group of overlapping slots lives in one storage, the group's
  // first slot; when that slot does not cover the whole group it is declared
  // as a byte array (the binary guarantees no alignment for it).  The other
  // slots are accessed through it.
  SharedFrameStorage.clear();
  auto SlotEnd = [](const std::pair<const int64_t, NamedFrameSlot> &Entry) {
    return Entry.first +
           static_cast<int64_t>(std::max<uint64_t>(Entry.second.Type->Size, 1));
  };
  for (auto It = FrameSlots.begin(); It != FrameSlots.end();) {
    auto First = It;
    int64_t End = SlotEnd(*It);
    for (++It; It != FrameSlots.end() && It->first < End; ++It)
      End = std::max(End, SlotEnd(*It));
    if (std::next(First) == It)
      continue;
    NamedFrameSlot &Owner = First->second;
    const bool Covers = SlotEnd(*First) >= End;
    if (!Covers)
      Owner.RegionBytes = End - First->first;
    for (auto Member = First; Member != It; ++Member) {
      if (Member == First && Covers)
        continue;
      NamedFrameSlot &Slot = Member->second;
      Slot.Outer = Owner.Name;
      Slot.OuterOffset = Member->first - First->first;
      Slot.Interior = "(*(" + memoryTypeName(Slot.Type) + " *)((char *)&" +
                      Slot.Outer + " + " + std::to_string(Slot.OuterOffset) +
                      "))";
      SharedFrameStorage.insert(Slot.Interior);
    }
    SharedFrameStorage.insert(Owner.Name);
  }
  // A store narrower than its slot changes only some of the slot's bytes.
  for (auto &[Disp, Slot] : FrameSlots)
    if (Slot.Interior.empty() && Slot.MinStoreSize &&
        Slot.MinStoreSize < Slot.Type->Size)
      SharedFrameStorage.insert(Slot.Name);
  for (auto &[Disp, Slot] : FrameSlots)
    if (SharedFrameStorage.count(Slot.Name))
      Slot.AddressTaken = true;
  // The funclets an invoke runs read the frame at any offset from the
  // establisher frame, a spill this body never reads back included, and so
  // does an SEH callback that is handed the frame: each slot is the frame's
  // memory, which no copy forwarding stands in for.
  if ((!MsvcInvokes.empty() && !MsvcCatchFunclet) ||
      sehCallbackReadsFrame(Func))
    for (auto &[Disp, Slot] : FrameSlots)
      Slot.AddressTaken = true;
  indexFrameSlotNames();
}

/// An ordinary whole-word read can still pass its bits to an integer local.
/// Do not turn arithmetic, a narrower access, or an observed read of that
/// word into an operation on a C pointer.
static bool readsTextHome(HighCWriter &W, const HighStmt &S,
                          const HighExpr &Load, const HighExpr *Parent) {
  if (Load.SourceObservedLoad ||
      Load.MemoryOrdering != NdMemoryOrdering::None ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  if (!Parent)
    return (S.Kind == StmtKind::Assign && S.Val.get() == &Load && S.Dst &&
            S.Dst->Kind == ExprKind::Var) ||
           S.Kind == StmtKind::Return || S.Cond.get() == &Load;
  if (Parent->Kind == ExprKind::BinOp &&
      (Parent->Op == NdOp::INT_EQUAL || Parent->Op == NdOp::INT_NOTEQUAL))
    return llvm::any_of(Parent->Operands, [](const ExprPtr &E) {
      return E->Kind == ExprKind::Const && !E->ConstVal;
    });
  if (Parent->Kind != ExprKind::Call || Parent->IndirectTarget)
    return false;
  const auto Target = W.debugCallee(*Parent);
  if (!Target || !W.positionalDebugSignature(*Target, Parent))
    return false;
  for (const auto &[I, Arg] : llvm::enumerate(Parent->Operands))
    if (Arg.get() == &Load &&
        (I >= Target->Params.size() || !Target->Params[I].second ||
         Target->Params[I].second->Kind != NdTypeKind::Ptr))
      return false;
  return true;
}

/// A saved text pointer may be initialized with zero. Require a single
/// declared producer for every other write. Only consider frames which
/// were already shown to have independent, unescaped slots.
static void typeSavedTextPointers(HighCWriter &W, const HighFunc &Func) {
  const auto Width = pointerBytes(W.Opts.TheArch);
  if (!Width || (W.FrameSlots.empty() && Func.Locals.empty()) ||
      W.FrameAddressEscapes || W.CallResultTypes.empty())
    return;
  struct Result {
    TypeRef Type;
    const HighExpr *Definition = nullptr;
    unsigned Stores = 0;
  };
  std::map<std::string, Result> Results;
  for (const auto &[Name, T] : W.CallResultTypes)
    if (T && T->Kind == NdTypeKind::Ptr && T->Size == Width && T->Pointee &&
        T->Pointee->Kind == NdTypeKind::Int && T->Pointee->Size == 1 &&
        T->Pointee->SourceName == "char" && !T->DisplayPointeeConst &&
        !T->DisplayPointeeVolatile && T->TypedefName.empty() &&
        !W.AddressTakenNames.count(Name))
      Results.emplace(Name, Result{T});
  if (Results.empty())
    return;

  const auto Word = [&](const TypeRef &T) {
    return T && T->Kind == NdTypeKind::Int && !T->IsEnum && T->Size == Width &&
           T->SourceName.empty() && T->TypedefName.empty();
  };
  struct Home {
    const HighExpr *Value = nullptr;
    bool Conflict = false;
    bool Null = false;
    bool Read = false;
    bool Hidden = false;
  };
  std::map<int64_t, Home> Homes;
  HighExprSet Seen;
  llvm::SmallVector<std::pair<const HighExpr *, const HighExpr *>, 16> Pending;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Dst &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)) {
      auto R = Results.find(W.varName(S.Dst->Var));
      if (R != Results.end()) {
        if (R->second.Definition || S.Kind != StmtKind::Assign ||
            S.Dst->Kind != ExprKind::Var || S.IsPhiCopy ||
            S.Dst->Var.Size != Width || !S.Val ||
            S.Val->Kind != ExprKind::Call || !S.Val->Type ||
            S.Val->Type->Size != Width)
          Results.erase(R);
        else
          R->second.Definition = S.Dst.get();
      }
    }
    if (S.Kind == StmtKind::Store && S.StoreAddr) {
      if (auto D = W.frameDisplacement(*S.StoreAddr)) {
        auto &H = Homes[*D];
        const auto &V = S.StoreVal;
        if (!V || !Word(V->Type) || S.ObservedStore ||
            S.MemoryOrdering != NdMemoryOrdering::None ||
            S.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          H.Conflict = true;
        else if (V->Kind == ExprKind::Const && !V->ConstVal)
          H.Null = true;
        else if (V->Kind == ExprKind::Var && !H.Value) {
          H.Value = V.get();
          H.Hidden = W.Analysis.DeadStmts.count(&S);
          if (auto R = Results.find(W.varName(V->Var)); R != Results.end())
            ++R->second.Stores;
        } else
          H.Conflict = true;
      }
    }
    forEachExprAndFilter(S, [&](const ExprPtr &Root) {
      Pending.emplace_back(Root.get(), nullptr);
      while (!Pending.empty()) {
        auto [E, Parent] = Pending.pop_back_val();
        if (E->Kind == ExprKind::Load || E->Kind == ExprKind::Store) {
          if (auto D = W.frameDisplacement(*E->Operands.front())) {
            auto &H = Homes[*D];
            H.Read = true;
            if (E->Kind == ExprKind::Store || !Word(E->Type) ||
                !readsTextHome(W, S, *E, Parent))
              H.Conflict = true;
          }
        }
        if (Seen.insert(E).second)
          E->forEachChildExpr([&](const ExprPtr &Child) {
            Pending.emplace_back(Child.get(), E);
          });
      }
    });
  });

  std::set<int64_t> Locals;
  for (const auto &Local : Func.Locals)
    if (Word(Local.Type))
      Locals.insert(Local.StackOff);
  for (const auto &[D, H] : Homes) {
    if (H.Conflict || !H.Value || H.Value->Var.Size != Width || D >= 0 ||
        D % Width || Func.FrameSize <= 0 || D < -Func.FrameSize)
      continue;
    const auto Name = W.varName(H.Value->Var);
    const auto R = Results.find(Name);
    if (R == Results.end() || !R->second.Definition ||
        R->second.Definition->Var != H.Value->Var)
      continue;
    // Never replace a frame edit, value binding or source declaration.
    const auto Id = "stack:" + std::to_string(D);
    if ((W.Opts.FrameVariables && W.Opts.FrameVariables->count(D)) ||
        (W.Opts.VariableTypes &&
         W.Opts.VariableTypes->Locals.count({Func.Entry, Id})) ||
        W.statedVariableType(H.Value->Var) ||
        W.debugTypeForDisplacement(Func, D) ||
        !W.debugNameForDisplacement(Func, D).empty())
      continue;
    const auto &Type = R->second.Type;
    const auto SlotName = frameSlotName(D);
    auto I = W.FrameSlots.find(D);
    if (I == W.FrameSlots.end()) {
      // All reads of a single spill may have forwarded to the captured
      // result. Keep the recovered local, not a second store or a second
      // execution of the call. The machine value retains its own identity.
      if (!H.Hidden || H.Null || H.Read || !Locals.count(D) ||
          R->second.Stores != 1 || W.ProjectedResultNames.count(Name) ||
          W.namesFileScope(SlotName) || W.isReservedParamDisplayName(SlotName))
        continue;
      W.ProjectedResultNames[Name] = SlotName;
      W.CallResultTypes[SlotName] = Type;
    } else {
      auto &Slot = I->second;
      if (H.Hidden || !Word(Slot.Type) || Slot.AddressTaken || Slot.Chosen ||
          Slot.FilterWrites || Slot.RegionBytes || !Slot.Interior.empty() ||
          Slot.MinStoreSize != Width || Slot.Name != SlotName ||
          W.CopyForward.count(Slot.Name))
        continue;
      Slot.Type = Type;
      W.DeclaredCTypes[Slot.Name] = Type;
    }
    if (W.Opts.SourceMap) {
      auto &Variables = W.Opts.SourceMap->Variables;
      if (auto Entry = Variables.find({Func.Entry, Id});
          Entry != Variables.end())
        Entry->second.Type = Type;
    }
  }
}

void HighCWriter::forEachNameRead(
    const HighStmt &Stmt, llvm::function_ref<void(std::string)> Fn) const {
  const std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
    if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
      if (std::string Name = varName(E.Var); !Name.empty())
        Fn(std::move(Name));
      return;
    }
    E.forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        Visit(*Child);
    });
  };
  // A return of a function printed `void` reads only the call it hands back,
  // which prints as a statement.
  if (Analysis.VoidReturns && Stmt.Kind == StmtKind::Return) {
    if (const HighExpr *Call =
            Stmt.RetVal ? returnedCall(*Stmt.RetVal) : nullptr)
      Visit(*Call);
    return;
  }
  if (Stmt.Dst && !isNamedValueExpr(*Stmt.Dst))
    Visit(*Stmt.Dst);
  forEachRhsExprAndFilter(Stmt, [&](const ExprPtr &E) {
    if (E)
      Visit(*E);
  });
}

std::map<std::string, std::vector<const HighStmt *>>
HighCWriter::definitionsByName(const HighFunc &Func) const {
  std::map<std::string, std::vector<const HighStmt *>> Definitions;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst && isNamedValueExpr(*S.Dst))
      Definitions[varName(S.Dst->Var)].push_back(&S);
  });
  return Definitions;
}

std::map<std::string, TypeRef>
HighCWriter::accessedTypes(const HighFunc &Func) const {
  std::map<std::string, TypeRef> Types;
  // Access is the type of what E is the address of, if it is one.
  const std::function<void(const HighExpr &, const TypeRef &)> Visit =
      [&](const HighExpr &E, const TypeRef &Access) {
        if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
          const auto [It, First] = Types.try_emplace(varName(E.Var), Access);
          if (!First &&
              (!Access || !It->second || It->second->Size != Access->Size))
            It->second = nullptr;
          return;
        }
        const HighExpr *Address = nullptr;
        TypeRef Of;
        if (E.Kind == ExprKind::Load && !E.Operands.empty()) {
          Address = E.Operands[0].get();
          Of = E.Type;
        } else if (E.Kind == ExprKind::Store && E.Operands.size() >= 2 &&
                   E.Operands[1]) {
          Address = E.Operands[0].get();
          Of = E.Operands[1]->Type;
        }
        E.forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            Visit(*Child, Child.get() == Address ? Of : nullptr);
        });
      };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (Analysis.DeadStmts.count(&S))
      return;
    if (S.Dst && !isNamedValueExpr(*S.Dst))
      Visit(*S.Dst, nullptr);
    forEachRhsExprAndFilter(S, [&](const ExprPtr &E) {
      if (E)
        Visit(*E, E == S.StoreAddr && S.StoreVal ? S.StoreVal->Type : nullptr);
    });
  });
  return Types;
}

std::set<std::string> HighCWriter::namesRead(
    const HighFunc &Func,
    const std::map<std::string, std::vector<const HighStmt *>> &Definitions,
    llvm::function_ref<bool(const HighStmt &)> Prints) const {
  std::set<std::string> Read;
  std::vector<std::string> Work;
  const auto Reach = [&](std::string Name) {
    if (Read.insert(Name).second)
      Work.push_back(std::move(Name));
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (Prints(S))
      forEachNameRead(S, Reach);
  });
  while (!Work.empty()) {
    const std::string Name = std::move(Work.back());
    Work.pop_back();
    if (const auto It = Definitions.find(Name); It != Definitions.end())
      for (const HighStmt *Definition : It->second)
        forEachNameRead(*Definition, Reach);
  }
  return Read;
}

void HighCWriter::invalidateJoinPhiFrameAliases(const HighFunc &Func) {
  std::set<std::string> HasFrame;
  std::set<std::string> HasOtherAddr;
  std::map<std::string, unsigned> AssignCount;
  std::function<void(const std::vector<HighStmt> &)> Walk;
  Walk = [&](const std::vector<HighStmt> &Stmts) {
    for (const HighStmt &S : Stmts) {
      if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
          S.Val->Kind != ExprKind::Undef &&
          (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
          S.Dst->Var.Kind != MedVar::Param) {
        const std::string Name = varName(S.Dst->Var);
        if (!Name.empty()) {
          ++AssignCount[Name];
          // Any other value the name takes moves it off the slot, not only
          // address arithmetic: a copy of the pointer a loop advances
          // (`lo = t89`) is neither a member access nor an addition. An
          // address inside a record of the frame is a place like any other: a
          // frame pointer goes from there to objects outside the record.
          (frameDisplacement(*S.Val) ? HasFrame : HasOtherAddr).insert(Name);
        }
      }
      Walk(S.Body);
      Walk(S.ElseBody);
      for (const auto &C : S.Cases)
        Walk(C.Body);
      Walk(S.DefaultBody);
      for (size_t I = 0; I < S.EHClauseBodies.size(); ++I) {
        const bool Cleanup =
            I < S.EHClauses.size() &&
            S.EHClauses[I].Kind == HighEHClauseKind::CxxCleanup;
        if (!Cleanup)
          Walk(S.EHClauseBodies[I]);
      }
    }
  };
  Walk(Func.Body);
  for (const auto &[Name, Count] : AssignCount) {
    if (!HasOtherAddr.count(Name))
      continue;
    if (!HasFrame.count(Name) && Count < 2)
      continue;
    FrameAliases.erase(Name);
    CopyForward.erase(Name);
    AmbiguousFrameAliases.insert(Name);
  }
  if (AmbiguousFrameAliases.empty())
    return;
  // The alias prints by name, so its definitions print again only when a
  // printed statement reads it.  The definitions of a name nothing printed
  // reads stay hidden.
  std::map<std::string, std::vector<const HighStmt *>> Definitions =
      definitionsByName(Func);
  const std::set<std::string> Read =
      namesRead(Func, Definitions, [&](const HighStmt &S) {
        return !Analysis.DeadStmts.count(&S);
      });
  for (auto It = AmbiguousFrameAliases.begin();
       It != AmbiguousFrameAliases.end();)
    It = Read.count(*It) ? std::next(It) : AmbiguousFrameAliases.erase(It);
  // A revived definition prints, so every definition it reads must print as
  // well, though an earlier pass may have dropped it as unused.
  std::set<std::string> Revived;
  std::vector<std::string> Work;
  auto Revive = [&](std::string Name) {
    if (Revived.insert(Name).second)
      Work.push_back(std::move(Name));
  };
  for (const std::string &Name : AmbiguousFrameAliases) {
    Analysis.DeadVars.erase(Name);
    Revive(Name);
  }
  while (!Work.empty()) {
    const std::string Name = std::move(Work.back());
    Work.pop_back();
    for (const HighStmt *Def : Definitions[Name])
      if (Analysis.DeadStmts.erase(Def)) {
        Analysis.DeadVars.erase(Name);
        forEachNameRead(*Def, Revive);
      }
  }
}

void HighCWriter::applyDebugCallSlotTypes(const HighFunc &Func) {
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const HighExpr *Call = nullptr;
    if (S.Kind == StmtKind::Call && S.CallExpr)
      Call = S.CallExpr.get();
    else if (S.Val && S.Val->Kind == ExprKind::Call)
      Call = S.Val.get();
    if (!Call)
      return;
    const size_t Limit = debugCallArgLimit(*Call);
    for (size_t I = 0; I < Call->Operands.size() && I < Limit; ++I) {
      const HighExpr *Op = Call->Operands[I].get();
      if (!Op)
        continue;
      const TypeRef Expected = displayCallArgType(*Call, I);
      if (!Expected || Expected->Kind != NdTypeKind::Ptr || !Expected->Pointee)
        continue;
      const HighExpr *Inner = unwrapIntegerView(Op);
      if (!Inner)
        Inner = Op;
      if (Inner->Kind == ExprKind::Addr && !Inner->Operands.empty() &&
          Inner->Operands[0]) {
        Inner = unwrapIntegerView(Inner->Operands[0].get());
        if (!Inner)
          continue;
        if (Inner->Kind == ExprKind::Load && !Inner->Operands.empty() &&
            Inner->Operands[0])
          Inner = unwrapIntegerView(Inner->Operands[0].get());
        if (!Inner)
          continue;
      }
      if (!namedFrameSlot(*Inner))
        continue;
      const auto Disp = frameDisplacement(*Inner);
      if (!Disp)
        continue;
      auto It = FrameSlots.find(*Disp);
      if (It == FrameSlots.end())
        continue;
      TypeRef Next = Expected->Pointee;
      // A unit that defines the program's records reads members only of
      // those it holds complete (prepareRecordDefinitions), its own or a
      // system header's: the callee's record names no member of another.
      if (Next && Next->Kind == NdTypeKind::Struct && !Next->IsEnum &&
          !Next->SourceName.empty() && !definesRecord(Next)) {
        wantRecord(Next);
        continue;
      }
      if (Next && (!It->second.CallType ||
                   Next->FieldDisplayNames.size() >=
                       It->second.CallType->FieldDisplayNames.size()))
        It->second.CallType = Next;
      if (It->second.Type && It->second.Type->FieldDisplayNames.size() >
                                 (Next ? Next->FieldDisplayNames.size() : 0))
        continue;
      It->second.Type = std::move(Next);
    }
  });
}

void HighCWriter::propagateFrameSlotCopyTypes(const HighFunc &Func) {
  if (Dbg)
    for (auto &[Disp, Slot] : FrameSlots) {
      (void)Disp;
      if (Slot.Type)
        Dbg->completeType(Slot.Type);
    }
  // SourceName is enough: PDB TPtr may still have an empty field list
  // when the packed Value sibling is typed from an ArgList overlay.
  auto NamedRecord = [](const TypeRef &Ty) {
    return Ty && Ty->Kind == NdTypeKind::Struct && !Ty->IsEnum &&
           !Ty->SourceName.empty();
  };
  auto Weaker = [&](const TypeRef &Ty) { return !NamedRecord(Ty); };
  auto Apply = [&](int64_t DestDisp, const TypeRef &SrcTy) {
    if (!NamedRecord(SrcTy))
      return false;
    auto It = FrameSlots.find(DestDisp);
    if (It == FrameSlots.end())
      return false;
    const uint16_t DestSize =
        It->second.Type && It->second.Type->Size ? It->second.Type->Size : 0;
    const uint16_t SrcSize = SrcTy->Size ? SrcTy->Size : DestSize;
    const bool ReplaceNamed =
        NamedRecord(It->second.Type) &&
        It->second.Type->SourceName != SrcTy->SourceName && DestSize &&
        SrcSize && DestSize == SrcSize;
    if (!Weaker(It->second.Type) && !ReplaceNamed)
      return false;
    if (DestSize && SrcSize && DestSize != SrcSize)
      return false;
    TypeRef Next = SrcTy;
    It->second.Type = Next;
    // A TPtr/ArgList overlay dest keeps CallType so `values_` still prints.
    if (!ReplaceNamed &&
        (!It->second.CallType || It->second.CallType->FieldDisplayNames.size() <
                                     Next->FieldDisplayNames.size()))
      It->second.CallType = Next;
    return true;
  };

  // Types can change at each propagation step, but slot names and positions
  // do not. Keep all same-name slots so destinations still require a unique
  // owner and sources still choose the first currently named record.
  llvm::StringMap<
      llvm::SmallVector<std::pair<const int64_t, NamedFrameSlot> *, 1>>
      SlotsByName;
  for (auto &Entry : FrameSlots)
    SlotsByName[Entry.second.Name].push_back(&Entry);
  bool Changed = true;
  unsigned Guard = 0;
  while (Changed && Guard++ < limits::kMaxFrameAliasFixedPoint) {
    Changed = false;
    std::map<std::tuple<uint8_t, int, int>, TypeRef> TempTypes;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
        return;
      if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
        return;
      const HighExpr *Val = unwrapIntegerView(S.Val.get());
      if (!Val || Val->Kind != ExprKind::Load || Val->Operands.empty() ||
          !Val->Operands[0])
        return;
      const auto SrcDisp = frameDisplacement(*Val->Operands[0]);
      if (!SrcDisp)
        return;
      auto It = FrameSlots.find(*SrcDisp);
      if (It == FrameSlots.end() || !NamedRecord(It->second.Type))
        return;
      TempTypes[{static_cast<uint8_t>(S.Dst->Var.Kind), S.Dst->Var.Id,
                 S.Dst->Var.SSAVer}] = It->second.Type;
    });
    auto SlotDispByName =
        [&](const std::string &Name) -> std::optional<int64_t> {
      if (Name.empty())
        return std::nullopt;
      if (auto Alias = FrameAliases.find(Name); Alias != FrameAliases.end())
        return Alias->second;
      const auto It = SlotsByName.find(Name);
      if (It == SlotsByName.end() || It->second.size() != 1)
        return std::nullopt;
      return It->second.front()->first;
    };
    walkStmts(Func.Body, [&](const HighStmt &S) {
      const HighExpr *Addr = nullptr;
      const HighExpr *Val = nullptr;
      std::optional<int64_t> Dest;
      if (S.Kind == StmtKind::Store && S.StoreAddr && S.StoreVal) {
        Addr = S.StoreAddr.get();
        Val = S.StoreVal.get();
      } else if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
                 S.Dst->Kind == ExprKind::Load && !S.Dst->Operands.empty()) {
        Addr = S.Dst->Operands[0].get();
        Val = S.Val.get();
      } else if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
                 (S.Dst->Kind == ExprKind::Var ||
                  S.Dst->Kind == ExprKind::Phi)) {
        Dest = SlotDispByName(copyForwardName(varName(S.Dst->Var)));
        Val = S.Val.get();
      }
      if (!Val)
        return;
      if (!Dest && Addr)
        Dest = frameDisplacement(*Addr);
      if (!Dest)
        return;
      Val = unwrapIntegerView(Val);
      if (!Val)
        return;
      TypeRef SrcTy;
      if (Val->Kind == ExprKind::Load && !Val->Operands.empty() &&
          Val->Operands[0]) {
        if (const auto SrcDisp = frameDisplacement(*Val->Operands[0])) {
          auto It = FrameSlots.find(*SrcDisp);
          if (It != FrameSlots.end())
            SrcTy = It->second.Type;
        }
      } else if (Val->Kind == ExprKind::Var || Val->Kind == ExprKind::Phi) {
        auto It = TempTypes.find({static_cast<uint8_t>(Val->Var.Kind),
                                  Val->Var.Id, Val->Var.SSAVer});
        if (It != TempTypes.end())
          SrcTy = It->second;
        const std::string Name = copyForwardName(varName(Val->Var));
        if (!NamedRecord(SrcTy)) {
          if (auto Alias = FrameAliases.find(Name);
              Alias != FrameAliases.end()) {
            auto Slot = FrameSlots.find(Alias->second);
            if (Slot != FrameSlots.end() && NamedRecord(Slot->second.Type))
              SrcTy = Slot->second.Type;
          }
        }
        if (!NamedRecord(SrcTy)) {
          if (const auto Found = SlotsByName.find(Name);
              Found != SlotsByName.end())
            for (const auto *Entry : Found->second)
              if (NamedRecord(Entry->second.Type)) {
                SrcTy = Entry->second.Type;
                break;
              }
        }
      }
      if (const auto SrcDisp = frameDisplacement(*Val)) {
        auto It = FrameSlots.find(*SrcDisp);
        if (It != FrameSlots.end() && NamedRecord(It->second.Type))
          SrcTy = It->second.Type;
      }
      if (NamedRecord(Val->Type) &&
          (!NamedRecord(SrcTy) || (SrcTy->SourceName == Val->Type->SourceName &&
                                   SrcTy->FieldDisplayNames.size() <
                                       Val->Type->FieldDisplayNames.size())))
        SrcTy = Val->Type;
      if (Apply(*Dest, SrcTy))
        Changed = true;
    });
  }

  // Same-size leftover after `&first` inherits that record so the sibling
  // is not `__int128`. Do not walk `values_` here: that ran before
  // hideInterior and collapsed the pack slot.
  for (auto It = FrameSlots.begin(); It != FrameSlots.end(); ++It) {
    if (!Weaker(It->second.Type))
      continue;
    const uint16_t Size =
        It->second.Type && It->second.Type->Size ? It->second.Type->Size : 0;
    if (Size < 8)
      continue;
    auto Prev = FrameSlots.find(It->first - static_cast<int64_t>(Size));
    if (Prev == FrameSlots.end() || !Prev->second.AddressTaken)
      continue;
    TypeRef Src;
    if (NamedRecord(Prev->second.CallType))
      Src = Prev->second.CallType;
    else if (NamedRecord(Prev->second.Type))
      Src = Prev->second.Type;
    if (Src)
      Apply(It->first, Src);
  }
}

void HighCWriter::hideInteriorRecordFieldSlots() {
  std::vector<int64_t> Drop;
  for (const auto &[Disp, Slot] : FrameSlots) {
    if (!llvm::StringRef(Slot.Name).starts_with("var_"))
      continue;
    if (!frameTypedMemberAccess(Disp))
      continue;
    Drop.push_back(Disp);
  }
  for (int64_t Disp : Drop)
    FrameSlots.erase(Disp);
  indexFrameSlotNames();
}

void HighCWriter::overlayPackedValueHomes(const HighFunc &Func) {
  auto NamedRecord = [](const TypeRef &Ty) {
    return Ty && Ty->Kind == NdTypeKind::Struct && !Ty->IsEnum &&
           !Ty->SourceName.empty();
  };
  auto Weaker = [&](const TypeRef &Ty) { return !NamedRecord(Ty); };
  auto HasField = [](const TypeRef &Ty, int64_t Off,
                     llvm::StringRef Name) -> bool {
    if (!Ty || Ty->FieldDisplayOffsets.size() != Ty->FieldDisplayNames.size())
      return false;
    for (size_t I = 0; I < Ty->FieldDisplayOffsets.size(); ++I) {
      if (Ty->FieldDisplayOffsets[I] == Off && Ty->FieldDisplayNames[I] == Name)
        return true;
    }
    return false;
  };
  auto IsArgList = [&](const TypeRef &Ty) {
    return NamedRecord(Ty) &&
           (Ty->SourceName == "ArgList" ||
            (HasField(Ty, 0, "types_") && HasField(Ty, 8, "values_")));
  };
  auto ArgListOf = [&](const NamedFrameSlot &Slot) -> TypeRef {
    if (IsArgList(Slot.CallType))
      return Slot.CallType;
    if (IsArgList(Slot.Type))
      return Slot.Type;
    return {};
  };
  auto Overlay = [&](int64_t DestDisp, const TypeRef &Src, bool ReplaceNamed) {
    if (!NamedRecord(Src))
      return;
    auto It = FrameSlots.find(DestDisp);
    if (It == FrameSlots.end())
      return;
    if (Weaker(It->second.Type) ||
        (ReplaceNamed && NamedRecord(It->second.Type) &&
         It->second.Type->SourceName != Src->SourceName &&
         It->second.Type->Size == Src->Size)) {
      It->second.Type = Src;
      It->second.CallType = Src;
    }
  };

  std::map<int64_t, TypeRef> TakenArgList;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const HighExpr *Addr = nullptr;
    const HighExpr *Val = nullptr;
    if (S.Kind == StmtKind::Store && S.StoreAddr && S.StoreVal) {
      Addr = S.StoreAddr.get();
      Val = S.StoreVal.get();
    } else if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
               S.Dst->Kind == ExprKind::Load && !S.Dst->Operands.empty()) {
      Addr = S.Dst->Operands[0].get();
      Val = S.Val.get();
    }
    if (!Addr || !Val)
      return;
    Val = unwrapIntegerView(Val);
    if (!Val)
      return;
    const HighExpr *AddrOf = Val;
    if (Val->Kind == ExprKind::Addr && !Val->Operands.empty() &&
        Val->Operands[0])
      AddrOf = Val->Operands[0].get();
    if (AddrOf->Kind == ExprKind::Load && !AddrOf->Operands.empty() &&
        AddrOf->Operands[0])
      AddrOf = AddrOf->Operands[0].get();
    std::optional<int64_t> Dest = frameDisplacement(*AddrOf);
    if (!Dest && (Val->Kind == ExprKind::Var || Val->Kind == ExprKind::Phi)) {
      const std::string Name = copyForwardName(varName(Val->Var));
      if (auto Alias = FrameAliases.find(Name); Alias != FrameAliases.end())
        Dest = Alias->second;
    }
    if (!Dest)
      return;
    auto DestIt = FrameSlots.find(*Dest);
    if (DestIt == FrameSlots.end() || !DestIt->second.AddressTaken)
      return;
    // Guest stores `*(fp+k) = (fp+n)`. The store address is the field
    // displacement (`values_` at +8), not `ADD(slot, 8)` of a named base.
    const auto StoreDisp = frameDisplacement(*Addr);
    if (!StoreDisp)
      return;
    std::optional<int64_t> Owner;
    int64_t Rel = 0;
    if (FrameSlots.count(*StoreDisp)) {
      Owner = *StoreDisp;
    } else {
      for (const auto &[SlotDisp, Slot] : FrameSlots) {
        uint16_t Size = Slot.Type && Slot.Type->Size ? Slot.Type->Size : 0;
        if (!Size && Slot.CallType)
          Size = Slot.CallType->Size;
        if (Size < 8)
          continue;
        if (SlotDisp <= *StoreDisp &&
            *StoreDisp < SlotDisp + static_cast<int64_t>(Size)) {
          Owner = SlotDisp;
          Rel = *StoreDisp - SlotDisp;
          break;
        }
      }
    }
    if (!Owner)
      return;
    auto OwnIt = FrameSlots.find(*Owner);
    if (OwnIt == FrameSlots.end())
      return;
    TypeRef Src = ArgListOf(OwnIt->second);
    if (!Src)
      return;
    if (!HasField(Src, Rel, "values_") &&
        !HasField(OwnIt->second.CallType, Rel, "values_"))
      return;
    TakenArgList[*Dest] = Src;
    if (Weaker(DestIt->second.Type))
      Overlay(*Dest, Src, /*ReplaceNamed=*/false);
  });

  for (auto It = FrameSlots.begin(); It != FrameSlots.end(); ++It) {
    if (It->second.AddressTaken)
      continue;
    TypeRef Src;
    for (const auto &[PrevDisp, Prev] : FrameSlots) {
      if (!Prev.AddressTaken)
        continue;
      const uint16_t PrevSize =
          Prev.Type && Prev.Type->Size ? Prev.Type->Size : 0;
      if (PrevSize < 8 ||
          PrevDisp + static_cast<int64_t>(PrevSize) != It->first)
        continue;
      auto Taken = TakenArgList.find(PrevDisp);
      if (Taken != TakenArgList.end())
        Src = Taken->second;
      else if (IsArgList(Prev.CallType))
        Src = Prev.CallType;
      else if (IsArgList(Prev.Type))
        Src = Prev.Type;
      if (Src)
        break;
    }
    if (Src)
      Overlay(It->first, Src, /*ReplaceNamed=*/true);
  }
}

namespace {
// FieldForward prints only the projected member/index. Keep any narrowing in
// the original assignment, including narrowing followed by a later widening.
bool fieldProjectionDoesNotNarrow(const HighExpr *Expr,
                                  const HighExpr *Source) {
  unsigned Depth = 0;
  while (Expr && Expr != Source &&
         Depth++ < limits::kMaxIntegerViewUnwrapDepth) {
    if (Expr->Operands.empty() || !Expr->Operands[0])
      return false;
    const HighExpr *Inner = Expr->Operands[0].get();
    const TypeRef &ViewType = Expr->Kind == ExprKind::Cast && Expr->CastTo
                                  ? Expr->CastTo
                                  : Expr->Type;
    if (!ViewType || !ViewType->Size || !Inner->Type || !Inner->Type->Size ||
        ViewType->Size < Inner->Type->Size)
      return false;
    Expr = Inner;
  }
  return Expr == Source;
}
} // namespace

llvm::StringRef debugCallConvAttribute(DebugCallConv CC) {
  switch (CC) {
  case DebugCallConv::Cdecl:
    return "__attribute__((cdecl)) ";
  case DebugCallConv::Stdcall:
    return "__attribute__((stdcall)) ";
  case DebugCallConv::Thiscall:
    return "__attribute__((thiscall)) ";
  case DebugCallConv::Fastcall:
    return "__fastcall ";
  case DebugCallConv::GoRegisterABI:
    // The unit defines a Go function as a C function: no attribute.
  case DebugCallConv::Unknown:
    return "";
  }
  return "";
}

void HighCWriter::collectFieldLoadTypes(const HighFunc &Func) {
  // A cursor can acquire its pointer type through bins[i] and a copy before
  // its fields become recognizable. Discover those types without replacing
  // any value: the forwarding proof below must see the original definitions.
  // Retain types already proved when the frame layout supplies more members.
  bool Changed = true;
  unsigned Iteration = 0;
  while (Changed && Iteration++ < limits::kMaxIntegerViewUnwrapDepth) {
    Changed = false;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val ||
          (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi))
        return;
      const std::string Name = varName(S.Dst->Var);
      if (JoinPhiNames.count(Name) || FieldForwardTypes.count(Name))
        return;
      const HighExpr *Val = peelIntegerViewOps(S.Val.get());
      if (!Val || !fieldProjectionDoesNotNarrow(S.Val.get(), Val))
        return;
      TypeRef Type;
      if (Val->Kind == ExprKind::Load && !Val->Operands.empty() &&
          Val->Operands[0] && Val->MemoryOrdering == NdMemoryOrdering::None &&
          Val->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        const uint16_t Size = Val->Type ? Val->Type->Size : 0;
        Type = typedMemberType(*Val->Operands[0], Size, accessClassOf(Val));
        if (!Type)
          if (auto Index =
                  typedIndexAccess(*Val->Operands[0], Size, accessClassOf(Val)))
            Type = Index->ElemType;
      } else if (Val->Kind == ExprKind::Var || Val->Kind == ExprKind::Phi) {
        if (auto It = FieldForwardTypes.find(varName(Val->Var));
            It != FieldForwardTypes.end())
          Type = It->second;
      }
      if (Type) {
        FieldForwardTypes.emplace(Name, std::move(Type));
        Changed = true;
      }
    });
  }
}

void HighCWriter::respellFieldForwards() {
  // A forwarded field was spelled before the names of call results, the
  // declarations and the record pointers they hold were settled: the
  // variable it is read through could take another name, or a declaration
  // of another record's pointer.  Each is spelled again from its load as the
  // body will print, where that load still reads a typed member or element.
  for (auto &[Dest, Text] : FieldForward) {
    const auto Source = FieldForwardSources.find(Dest);
    if (Source == FieldForwardSources.end() || !Source->second)
      continue;
    const HighExpr *Val = peelIntegerViewOps(Source->second);
    if (!Val || Val->Kind != ExprKind::Load || Val->Operands.empty() ||
        !Val->Operands[0] || Val->MemoryOrdering != NdMemoryOrdering::None)
      continue;
    const uint16_t AccessSize = Val->Type ? Val->Type->Size : 0;
    if (auto Member =
            typedMemberAccess(*Val->Operands[0], AccessSize,
                              /*EnterNestedAtZero=*/true, accessClassOf(Val)))
      Text = *Member;
    else if (auto Index = typedIndexAccess(*Val->Operands[0], AccessSize,
                                           accessClassOf(Val)))
      Text = Index->text();
  }
}

void HighCWriter::collectFieldLoadForward(const HighFunc &Func) {
  FieldForward.clear();
  FieldForwardSources.clear();
  std::map<std::string, unsigned> AssignCount;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst)
      return;
    if (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)
      AssignCount[varName(S.Dst->Var)]++;
  });
  // The member a forwarded variable prints as also stands for a copy whose
  // views keep that member's value.
  const auto KeepsForwarded = [&](const HighExpr &Copy, const HighExpr &Var) {
    const auto Type = FieldForwardTypes.find(varName(Var.Var));
    return readsAsDeclared(
        Copy, Var, Type == FieldForwardTypes.end() ? nullptr : Type->second);
  };
  // A local that several definitions give a value has the type of the last,
  // but one that loads a record's pointer stays a pointer where another reads
  // an integer of its size: the walk of a list whose link shares its place
  // with a number (`union { size_t length; struct node *next; }`) reads that
  // place as either, and an assignment converts what it takes.
  const auto NoteType = [&](const std::string &Dest, TypeRef Type) {
    TypeRef &Known = FieldForwardTypes[Dest];
    if (AssignCount[Dest] > 1 && spellsRecordPointer(Known) &&
        Type->Kind == NdTypeKind::Int && Type->Size == Known->Size)
      return;
    Known = std::move(Type);
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (stmtHiddenFromC(S) && !Analysis.DeadStmts.count(&S)) {
      const HighExpr *HiddenVal = S.Kind == StmtKind::Assign
                                      ? peelIntegerViewOps(S.Val.get())
                                      : nullptr;
      // Hidden CopyForward of a bins load (`v1 = t22`) must still publish
      // FieldForwardTypes onto the loop cursor.  Skipping non-Load dests
      // left `t19_2 = v1->m_nHash` unforwarded.
      if (!HiddenVal || (HiddenVal->Kind != ExprKind::Load &&
                         HiddenVal->Kind != ExprKind::Var &&
                         HiddenVal->Kind != ExprKind::Phi))
        return;
    }
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    const HighExpr *Val = peelIntegerViewOps(S.Val.get());
    if (!Val || !fieldProjectionDoesNotNarrow(S.Val.get(), Val))
      return;
    const std::string DestName = varName(S.Dst->Var);
    if (JoinPhiNames.count(DestName))
      return;
    // Live definitions may move to their uses only after the common proof
    // checks address dependencies, intervening writes and all use regions.
    // Dead loads retain display metadata for the legacy undefined-register
    // recovery below; they do not authorize replacing a live definition.
    const bool ForwardName =
        AssignCount[DestName] <= 1 &&
        (ValueForward.count(DestName) || Analysis.DeadStmts.count(&S));
    if (Val->Kind == ExprKind::Load && !Val->Operands.empty() &&
        Val->Operands[0] && Val->MemoryOrdering == NdMemoryOrdering::None) {
      const uint16_t AccessSize = Val->Type ? Val->Type->Size : 0;
      if (auto Member = typedMemberAccess(*Val->Operands[0], AccessSize,
                                          /*EnterNestedAtZero=*/true,
                                          accessClassOf(Val))) {
        TypeRef Ty =
            typedMemberType(*Val->Operands[0], AccessSize, accessClassOf(Val));
        if (ForwardName && readsAsDeclared(*S.Val, *Val, Ty)) {
          FieldForward[DestName] = *Member;
          FieldForwardSources[DestName] = S.Val.get();
        }
        if (Ty)
          NoteType(DestName, std::move(Ty));
      } else if (auto Index = typedIndexAccess(*Val->Operands[0], AccessSize,
                                               accessClassOf(Val))) {
        if (ForwardName && readsAsDeclared(*S.Val, *Val, Index->ElemType)) {
          FieldForward[DestName] = Index->text();
          FieldForwardSources[DestName] = S.Val.get();
        }
        if (Index->ElemType)
          NoteType(DestName, Index->ElemType);
      }
      return;
    }
    if ((Val->Kind == ExprKind::Var || Val->Kind == ExprKind::Phi)) {
      const std::string Src = varName(Val->Var);
      if (ForwardName) {
        if (auto It = FieldForward.find(Src);
            It != FieldForward.end() && KeepsForwarded(*S.Val, *Val)) {
          FieldForward[DestName] = It->second;
          if (auto Source = FieldForwardSources.find(Src);
              Source != FieldForwardSources.end())
            FieldForwardSources[DestName] = Source->second;
        }
      }
      if (auto TypeIt = FieldForwardTypes.find(Src);
          TypeIt != FieldForwardTypes.end() && TypeIt->second)
        NoteType(DestName, TypeIt->second);
    }
  });
  // A later `v1 = t22` may be the first time FieldForwardTypes reaches the
  // loop cursor.  Re-walk member loads so `t19_2 = v1->m_nHash` can hide.
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    const std::string DestName = varName(S.Dst->Var);
    if (JoinPhiNames.count(DestName) || FieldForward.count(DestName) ||
        AssignCount[DestName] > 1 ||
        (!ValueForward.count(DestName) && !Analysis.DeadStmts.count(&S)))
      return;
    const HighExpr *Val = peelIntegerViewOps(S.Val.get());
    if (!Val || !fieldProjectionDoesNotNarrow(S.Val.get(), Val) ||
        Val->Kind != ExprKind::Load || Val->Operands.empty() ||
        !Val->Operands[0] || Val->MemoryOrdering != NdMemoryOrdering::None)
      return;
    const uint16_t AccessSize = Val->Type ? Val->Type->Size : 0;
    if (auto Member =
            typedMemberAccess(*Val->Operands[0], AccessSize,
                              /*EnterNestedAtZero=*/true, accessClassOf(Val))) {
      TypeRef Ty =
          typedMemberType(*Val->Operands[0], AccessSize, accessClassOf(Val));
      if (!readsAsDeclared(*S.Val, *Val, Ty))
        return;
      FieldForward[DestName] = *Member;
      FieldForwardSources[DestName] = S.Val.get();
      if (Ty)
        FieldForwardTypes[DestName] = std::move(Ty);
    }
  });

  // A skipped Med COPY of a field load leaves the compare on the register
  // (v98) while the load dest is unused and dead. Alias that undeclared
  // same-size var when the list has exactly one unused field load.
  std::set<std::string> Assigned;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const HighExpr *Call =
        S.Kind == StmtKind::Call ? S.CallExpr.get() : S.Val.get();
    if (Call && Call->Kind == ExprKind::Call)
      for (const MedVar &Output : Call->IntrinsicOutputs)
        Assigned.insert(varName(Output));
    if (S.Kind != StmtKind::Assign || !S.Dst)
      return;
    if (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)
      Assigned.insert(varName(S.Dst->Var));
  });
  std::function<void(const std::vector<HighStmt> &)> Alias =
      [&](const std::vector<HighStmt> &Body) {
        for (const HighStmt &S : Body) {
          Alias(S.Body);
          Alias(S.ElseBody);
          Alias(S.DefaultBody);
          for (const auto &C : S.Cases)
            Alias(C.Body);
          for (const auto &Clause : S.EHClauseBodies)
            Alias(Clause);
        }
        std::string UnusedName;
        uint16_t UnusedSize = 0;
        unsigned UnusedCount = 0;
        for (const HighStmt &S : Body) {
          if (!Analysis.DeadStmts.count(&S) || S.Kind != StmtKind::Assign ||
              !S.Dst ||
              (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi))
            continue;
          const std::string Name = varName(S.Dst->Var);
          if (!FieldForward.count(Name))
            continue;
          ++UnusedCount;
          UnusedName = Name;
          UnusedSize = S.Dst->Var.Size;
        }
        if (UnusedCount != 1 || UnusedName.empty())
          return;
        const std::string Member = FieldForward[UnusedName];
        TypeRef MemberType;
        if (auto It = FieldForwardTypes.find(UnusedName);
            It != FieldForwardTypes.end())
          MemberType = It->second;
        std::function<void(const HighExpr &)> Note = [&](const HighExpr &E) {
          if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
            const std::string Name = varName(E.Var);
            const bool SizeOk = E.Var.Size == UnusedSize ||
                                (UnusedSize == 4 && E.Var.Size == 8);
            // A register's entry value is what the caller left in it. It is
            // never the skipped copy of a load this function makes later.
            const bool EntryValue =
                (E.Var.Kind == MedVar::Reg || E.Var.Kind == MedVar::Flag) &&
                E.Var.RenameTag < 0 && E.Var.SSAVer == 0;
            if (!Name.empty() && !EntryValue && E.Var.Kind != MedVar::Param &&
                !isReservedParamDisplayName(Name) && !Assigned.count(Name) &&
                !FieldForward.count(Name) && !JoinPhiNames.count(Name) &&
                SizeOk) {
              FieldForward[Name] = Member;
              if (MemberType)
                FieldForwardTypes[Name] = MemberType;
            }
          }
          E.forEachChildExpr([&](const ExprPtr &Op) { Note(*Op); });
        };
        for (const HighStmt &S : Body) {
          if (Analysis.DeadStmts.count(&S) || stmtHiddenFromC(S))
            continue;
          forEachRhsExprAndFilter(S, [&](const ExprPtr &E) {
            if (E)
              Note(*E);
          });
        }
      };
  Alias(Func.Body);

  // Alias maps an unused field load onto the skipped Med COPY register
  // (`v98`). A later `v97 = (v98 ?Op? 0)` is an assigned dest, so Alias
  // will not name it. Copy FieldForward through integer-view assigns so
  // cond/store uses print the member and the dest assign is hidden.
  auto PropagateViewCopies = [&] {
    bool Changed = true;
    unsigned Guard = 0;
    while (Changed && Guard++ < limits::kMaxIntegerViewUnwrapDepth) {
      Changed = false;
      walkStmts(Func.Body, [&](const HighStmt &S) {
        if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
          return;
        if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
          return;
        const std::string Dest = varName(S.Dst->Var);
        if (Dest.empty() || FieldForward.count(Dest))
          return;
        if (AssignCount[Dest] > 1 ||
            (!ValueForward.count(Dest) && !Analysis.DeadStmts.count(&S)))
          return;
        const HighExpr *Val = peelIntegerViewOps(S.Val.get());
        if (!Val || !fieldProjectionDoesNotNarrow(S.Val.get(), Val) ||
            (Val->Kind != ExprKind::Var && Val->Kind != ExprKind::Phi))
          return;
        auto It = FieldForward.find(varName(Val->Var));
        if (It == FieldForward.end() || !KeepsForwarded(*S.Val, *Val))
          return;
        FieldForward[Dest] = It->second;
        if (auto Source = FieldForwardSources.find(varName(Val->Var));
            Source != FieldForwardSources.end())
          FieldForwardSources[Dest] = Source->second;
        if (auto TypeIt = FieldForwardTypes.find(varName(Val->Var));
            TypeIt != FieldForwardTypes.end())
          FieldForwardTypes[Dest] = TypeIt->second;
        Changed = true;
      });
    }
  };
  PropagateViewCopies();

  // `if (this->field) foo(t)` after Med inlined the load into the cond: t is
  // the same pointer and was never assigned. Alias only a standalone
  // null-check; `p && IsKind` must not steal later sibling-field args.
  auto IsZeroConst = [](const HighExpr *E) {
    return E && E->Kind == ExprKind::Const && E->ConstVal == 0;
  };
  auto IsAndOr = [](const HighExpr *E) {
    return E && E->Kind == ExprKind::BinOp &&
           (E->Op == NdOp::BOOL_AND || E->Op == NdOp::BOOL_OR);
  };
  std::function<std::optional<std::pair<std::string, TypeRef>>(
      const HighExpr *)>
      MemberOf = [&](const HighExpr *E)
      -> std::optional<std::pair<std::string, TypeRef>> {
    E = unwrapIntegerView(E);
    if (!E)
      return std::nullopt;
    if (E->Kind == ExprKind::Load && !E->Operands.empty() && E->Operands[0]) {
      if (auto Path = loadedMemberAccess(*E))
        return std::make_pair(*Path, loadedMemberType(*E));
      return std::nullopt;
    }
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      const std::string Name = varName(E->Var);
      if (auto It = FieldForward.find(Name); It != FieldForward.end()) {
        TypeRef Ty;
        if (auto TypeIt = FieldForwardTypes.find(Name);
            TypeIt != FieldForwardTypes.end())
          Ty = TypeIt->second;
        return std::make_pair(It->second, Ty);
      }
    }
    return std::nullopt;
  };
  auto GuardMember = [&](const HighExpr &Cond)
      -> std::optional<std::tuple<std::string, TypeRef, bool>> {
    const HighExpr *E = unwrapIntegerView(&Cond);
    if (!E || IsAndOr(E))
      return std::nullopt;
    if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
        !E->Operands.empty() && E->Operands[0]) {
      const HighExpr *Inner = unwrapIntegerView(E->Operands[0].get());
      if (!Inner || IsAndOr(Inner))
        return std::nullopt;
      if (Inner->Kind == ExprKind::BinOp && Inner->Operands.size() == 2 &&
          (Inner->Op == NdOp::INT_EQUAL || Inner->Op == NdOp::INT_NOTEQUAL) &&
          Inner->Operands[0] && Inner->Operands[1]) {
        const HighExpr *LHS = unwrapIntegerView(Inner->Operands[0].get());
        const HighExpr *RHS = unwrapIntegerView(Inner->Operands[1].get());
        const HighExpr *Val = IsZeroConst(RHS)   ? LHS
                              : IsZeroConst(LHS) ? RHS
                                                 : nullptr;
        if (auto M = MemberOf(Val))
          return std::make_tuple(M->first, M->second,
                                 Inner->Op == NdOp::INT_EQUAL);
      }
      if (auto M = MemberOf(Inner))
        return std::make_tuple(M->first, M->second, false);
      return std::nullopt;
    }
    if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2 &&
        (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL) &&
        E->Operands[0] && E->Operands[1]) {
      const HighExpr *LHS = unwrapIntegerView(E->Operands[0].get());
      const HighExpr *RHS = unwrapIntegerView(E->Operands[1].get());
      const HighExpr *Val = IsZeroConst(RHS)   ? LHS
                            : IsZeroConst(LHS) ? RHS
                                               : nullptr;
      if (auto M = MemberOf(Val))
        return std::make_tuple(M->first, M->second,
                               E->Op == NdOp::INT_NOTEQUAL);
      return std::nullopt;
    }
    if (auto M = MemberOf(E))
      return std::make_tuple(M->first, M->second, true);
    return std::nullopt;
  };
  std::function<void(const std::vector<HighStmt> &)> GuardAlias =
      [&](const std::vector<HighStmt> &Body) {
        for (const HighStmt &S : Body) {
          GuardAlias(S.Body);
          GuardAlias(S.ElseBody);
          GuardAlias(S.DefaultBody);
          for (const auto &C : S.Cases)
            GuardAlias(C.Body);
          for (const auto &Clause : S.EHClauseBodies)
            GuardAlias(Clause);
          if ((S.Kind != StmtKind::If && S.Kind != StmtKind::IfElse) || !S.Cond)
            continue;
          auto Guard = GuardMember(*S.Cond);
          if (!Guard) {
            const HighExpr *Or = unwrapIntegerView(S.Cond.get());
            auto IsCompareDisjunct = [&](auto &&Self,
                                         const HighExpr *E) -> bool {
              E = unwrapIntegerView(E);
              if (!E)
                return false;
              if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
                  !E->Operands.empty())
                return Self(Self, E->Operands[0].get());
              if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
                return E->Kind == ExprKind::Call || MemberOf(E).has_value();
              switch (E->Op) {
              case NdOp::INT_EQUAL:
              case NdOp::INT_NOTEQUAL:
              case NdOp::INT_LESS:
              case NdOp::INT_SLESS:
              case NdOp::INT_LESSEQUAL:
              case NdOp::INT_SLESSEQUAL:
              case NdOp::BOOL_OR:
              case NdOp::BOOL_AND:
                return true;
              case NdOp::INT_OR:
                return Self(Self, E->Operands[0].get()) &&
                       Self(Self, E->Operands[1].get());
              default:
                return false;
              }
            };
            auto IsLogicalOr = [&](const HighExpr *E) {
              if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
                return false;
              if (E->Op == NdOp::BOOL_OR)
                return true;
              return E->Op == NdOp::INT_OR &&
                     IsCompareDisjunct(IsCompareDisjunct,
                                       E->Operands[0].get()) &&
                     IsCompareDisjunct(IsCompareDisjunct, E->Operands[1].get());
            };
            if (IsLogicalOr(Or)) {
              std::vector<std::pair<std::string, TypeRef>> Live;
              bool Failed = false;
              std::function<void(const HighExpr *)> CollectOr =
                  [&](const HighExpr *E) {
                    E = unwrapIntegerView(E);
                    if (!E || Failed)
                      return;
                    if (E->Kind == ExprKind::BinOp && E->Op == NdOp::BOOL_AND) {
                      Failed = true;
                      return;
                    }
                    if (IsLogicalOr(E)) {
                      CollectOr(E->Operands[0].get());
                      CollectOr(E->Operands[1].get());
                      return;
                    }
                    if (auto One = GuardMember(*E)) {
                      Live.emplace_back(std::get<0>(*One), std::get<1>(*One));
                      return;
                    }
                  };
              CollectOr(Or);
              if (!Failed && Live.size() == 1)
                Guard = std::make_tuple(Live[0].first, Live[0].second, false);
            }
          }
          if (!Guard)
            continue;
          const std::string Member = std::get<0>(*Guard);
          const TypeRef MemberType = std::get<1>(*Guard);
          // Null-check alias is for pointer fields (`if (this->p) foo(t)`).
          // An integer field (`if (this->cnt)`) must not steal later
          // undeclared 8-byte call results (`cstr` / `GetLength`).
          if (!MemberType || MemberType->Kind != NdTypeKind::Ptr)
            continue;
          const std::vector<HighStmt> &Arm =
              std::get<2>(*Guard) ? S.Body : S.ElseBody;
          const uint16_t PtrSize = pointerBytes(Opts.TheArch);
          std::function<void(const HighExpr &, unsigned)> Note = [&](const HighExpr
                                                                         &E,
                                                                     unsigned
                                                                         Depth) {
            if (Depth >
                ::neverd::limits::backend::
                    kHighCFuncWriterHighCWriterCollectFieldLoadForwardGuardAliasNoteDepthLimit)
              return;
            if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
              const std::string Name = varName(E.Var);
              const bool SizeOk = E.Var.Size == 0 || E.Var.Size == PtrSize;
              if (!Name.empty() && E.Var.Kind != MedVar::Param &&
                  !isReservedParamDisplayName(Name) && !Assigned.count(Name) &&
                  !FieldForward.count(Name) && SizeOk) {
                FieldForward[Name] = Member;
                if (MemberType)
                  FieldForwardTypes[Name] = MemberType;
              }
              if (auto It = ValueForward.find(Name);
                  It != ValueForward.end() && It->second && It->second != &E)
                Note(*It->second, Depth + 1);
            }
            for (const ExprPtr &Op : E.Operands)
              if (Op)
                Note(*Op, Depth);
          };
          for (const HighStmt &ArmS : Arm) {
            if (Analysis.DeadStmts.count(&ArmS) || stmtHiddenFromC(ArmS)) {
              if (ArmS.Kind == StmtKind::Assign && ArmS.Val && ArmS.Dst &&
                  (ArmS.Dst->Kind == ExprKind::Var ||
                   ArmS.Dst->Kind == ExprKind::Phi) &&
                  ValueForward.count(varName(ArmS.Dst->Var)))
                Note(*ArmS.Val, 0);
              continue;
            }
            forEachRhsExprAndFilter(ArmS, [&](const ExprPtr &E) {
              if (E)
                Note(*E, 0);
            });
          }
        }
      };
  GuardAlias(Func.Body);
  PropagateViewCopies();
  // A join dest that also takes `0` / another value is not the member.
  // Forwarding it prints `this->m.p->id = 0` and composes Find's nKey.
  std::set<std::string> DropJoin;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    const std::string Name = varName(S.Dst->Var);
    auto It = FieldForward.find(Name);
    if (It == FieldForward.end())
      return;
    const HighExpr *Val = peelIntegerViewOps(S.Val.get());
    if (!Val)
      return;
    if (Val->Kind == ExprKind::Load && !Val->Operands.empty() &&
        Val->Operands[0]) {
      const uint16_t AccessSize = Val->Type ? Val->Type->Size : 0;
      if (auto Member =
              typedMemberAccess(*Val->Operands[0], AccessSize,
                                /*EnterNestedAtZero=*/true, accessClassOf(Val));
          Member && *Member == It->second)
        return;
      if (auto Index = typedIndexAccess(*Val->Operands[0], AccessSize,
                                        accessClassOf(Val))) {
        if (Index->text() == It->second)
          return;
      }
    }
    if (Val->Kind == ExprKind::Var || Val->Kind == ExprKind::Phi) {
      auto Src = FieldForward.find(varName(Val->Var));
      if (Src != FieldForward.end() && Src->second == It->second)
        return;
    }
    DropJoin.insert(Name);
  });
  for (const std::string &Name : JoinPhiNames)
    DropJoin.insert(Name);
  std::set<std::string> DropTypes;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    const std::string Name = varName(S.Dst->Var);
    if (!DropJoin.count(Name))
      return;
    const HighExpr *Val = peelIntegerViewOps(S.Val.get());
    if (Val && Val->Kind == ExprKind::Const)
      DropTypes.insert(Name);
  });
  for (const std::string &Name : JoinPhiNames)
    DropTypes.insert(Name);
  for (const std::string &Name : DropJoin)
    FieldForward.erase(Name);
  for (const std::string &Name : DropTypes)
    FieldForwardTypes.erase(Name);
  // A multi-assign map cursor (`v1 = bins[i]; v1 = v1->m_pNext`) must stay
  // a real variable.  CopyForward onto the bins temp would hide `v1 = t22`
  // and then rewrite `if (v1)` onto `t2_3`.
  for (const auto &[Name, Count] : AssignCount) {
    if (Count > 1) {
      FieldForward.erase(Name);
      if (FieldForwardTypes.count(Name))
        CopyForward.erase(Name);
    }
  }
}

void HighCWriter::noteDebugExtern(const std::string &Name,
                                  const FunctionSym &FS, const HighExpr &Call) {
  // A program can export a routine under a library name. A name-based
  // variadic declaration whose fixed prefix is longer than a direct call
  // in the image is not a declaration of that routine. Do not synthesize
  // missing operands or use the prototype from another call to the name.
  if (FS.PrototypeFromCLibrary && FS.IsVariadic &&
      Call.Operands.size() < FS.Params.size() &&
      !isUserFunctionDeclaration(FS) && Opts.Format == BinaryFormat::ELF &&
      Opts.Image && Call.CallAddr && Opts.Image->isCodeAddress(Call.CallAddr) &&
      !Opts.Image->findImportAt(Call.CallAddr) &&
      !Opts.Image->findImportStubAt(Call.CallAddr)) {
    ConflictingDebugExternSigs.insert(Name);
    return;
  }
  // A call binds a routine known by its Microsoft C++ decorated name with
  // the arguments it finds, not with the prototype the name states, which
  // call binding does not read: a call of another number of them keeps the
  // routine declared without that prototype, as an import thunk's
  // forwarding call is.
  if (FS.PrototypeLibrary == DecoratedNamePrototypeLibrary &&
      Call.Operands.size() != FS.Params.size()) {
    ConflictingDebugExternSigs.insert(Name);
    return;
  }
  // A prototype in signature order would not take a call's arguments, which
  // come in the convention's order; the callee is declared without it.
  if (!positionalDebugSignature(FS, &Call)) {
    if (i386WideStackArguments(FS, Opts.TheArch, Opts.Format) ||
        c_library::standaloneIntegerRecord(FS, Opts))
      ConflictingDebugExternSigs.insert(Name);
    return;
  }
  auto [It, Added] = DebugExternSigs.emplace(Name, FS);
  if (Added)
    return;
  if (debugSignatureKey(It->second) == debugSignatureKey(FS))
    return;
  if (debugSymRichness(FS) > debugSymRichness(It->second)) {
    DebugExternAlts[Name].push_back(It->second);
    It->second = FS;
    return;
  }
  DebugExternAlts[Name].push_back(FS);
}

void HighCWriter::noteDebugExternCallSret(const std::string &Name,
                                          const FunctionSym &FS,
                                          const HighExpr &Call) {
  if (!isMsvcPointerEncodedClassReturn(FS.ReturnType, Opts.TheArch,
                                       Opts.Format))
    return;
  const size_t SretIdx =
      isWin64MemberIndirectReturn(FS) ? static_cast<size_t>(1) : 0;
  if (SretIdx < Call.Operands.size() &&
      looksLikeHiddenSretOperand(Call.Operands[SretIdx].get()))
    DebugExternHiddenSret.insert(Name);
}

std::optional<std::string> HighCWriter::enumeratorDisplay(const TypeRef &Ty,
                                                          uint64_t Val) const {
  if (!Ty || Ty->Kind != NdTypeKind::Struct || !Ty->IsEnum)
    return std::nullopt;
  if (Dbg)
    Dbg->completeType(Ty);
  return c_detail::enumeratorName(*Ty, Val);
}

TypeRef HighCWriter::enumTypeOfExpr(const HighExpr &E) const {
  const HighExpr *Inner = unwrapIntegerView(&E);
  if (!Inner)
    return nullptr;
  if (Inner->Kind == ExprKind::Load && !Inner->Operands.empty() &&
      Inner->Operands[0]) {
    if (TypeRef Member = typedMemberType(*Inner->Operands[0]);
        Member && Member->Kind == NdTypeKind::Struct && Member->IsEnum)
      return Member;
    if (Inner->Type && Inner->Type->Kind == NdTypeKind::Struct &&
        Inner->Type->IsEnum)
      return Inner->Type;
  }
  if (Inner->Kind != ExprKind::Var && Inner->Kind != ExprKind::Phi)
    return nullptr;
  const std::string Name = copyForwardName(varName(Inner->Var));
  if (auto It = FieldForwardTypes.find(Name);
      It != FieldForwardTypes.end() && It->second &&
      It->second->Kind == NdTypeKind::Struct && It->second->IsEnum)
    return It->second;
  if (auto It = ArgumentLocals.find(Name);
      It != ArgumentLocals.end() && It->second.View && It->second.View->IsEnum)
    return It->second.View;
  if (Inner->Type && Inner->Type->Kind == NdTypeKind::Struct &&
      Inner->Type->IsEnum)
    return Inner->Type;
  return nullptr;
}

TypeRef HighCWriter::enumTypeForCallArg(const HighExpr &Call, size_t Index,
                                        std::optional<uint64_t> Val) const {
  auto Consider = [&](const FunctionSym &FS) -> TypeRef {
    const TypeRef Ty = expectedDebugCallArgType(FS, Index, &Call);
    if (!Ty || Ty->Kind != NdTypeKind::Struct || !Ty->IsEnum)
      return nullptr;
    if (Dbg)
      Dbg->completeType(Ty);
    if (Val && !enumeratorDisplay(Ty, *Val))
      return nullptr;
    return Ty;
  };
  // Site FunctionSym first. debugCallee falls back to the colliding stem
  // winner when that site has no S_LOCAL params, which would hide an
  // enum overload behind a pointer prototype.
  if (auto FS = debugFunctionCalled(Call))
    if (TypeRef Ty = Consider(*FS))
      return Ty;
  if (auto FS = debugCallee(Call))
    if (TypeRef Ty = Consider(*FS))
      return Ty;
  const std::string Name = callIdentifier(Call);
  if (auto It = DebugExternSigs.find(Name); It != DebugExternSigs.end())
    if (TypeRef Ty = Consider(It->second))
      return Ty;
  if (auto It = DebugExternAlts.find(Name); It != DebugExternAlts.end()) {
    for (const FunctionSym &FS : It->second)
      if (TypeRef Ty = Consider(FS))
        return Ty;
  }
  return nullptr;
}

namespace {
bool scalarArgumentLiteral(const HighExpr &E) {
  return E.Kind == ExprKind::Const && E.Type &&
         E.Type->Kind == NdTypeKind::Int &&
         (E.ConstProvenance == ConstantAddressProvenance::Unknown ||
          E.ConstProvenance == ConstantAddressProvenance::Scalar);
}

bool argumentBitOperation(const HighExpr &E) {
  return E.Kind == ExprKind::BinOp &&
         (E.Op == NdOp::INT_OR || E.Op == NdOp::INT_AND ||
          E.Op == NdOp::INT_XOR);
}

enum class ArgumentView { None, Full, Low };

ArgumentView argumentView(const HighExpr &E) {
  if (E.Operands.empty() || !E.Operands[0] || !E.Type ||
      E.Type->Kind != NdTypeKind::Int || !E.Operands[0]->Type ||
      E.Operands[0]->Type->Kind != NdTypeKind::Int)
    return ArgumentView::None;
  const auto From = E.Operands[0]->Type->Size;
  const auto To = E.Type->Size;
  if (E.Operands.size() == 1) {
    if ((E.Kind == ExprKind::BitCast && From == To) ||
        (E.Kind == ExprKind::UnaryOp && E.Op == NdOp::INT_ZEXT && From == 4 &&
         To == 8))
      return ArgumentView::Full;
    if (E.Kind != ExprKind::Cast)
      return ArgumentView::None;
  } else if (E.Kind != ExprKind::BinOp || E.Op != NdOp::SUBBYTES ||
             E.Operands.size() != 2 || !E.Operands[1] ||
             E.Operands[1]->Kind != ExprKind::Const ||
             E.Operands[1]->ConstVal) {
    return ArgumentView::None;
  }
  return From == To  ? ArgumentView::Full
         : From > To ? ArgumentView::Low
                     : ArgumentView::None;
}
} // namespace

const std::string *
HighCWriter::localArgumentConstant(const std::string &Name,
                                   const HighExpr &Value) const {
  const auto It = ArgumentLocals.find(Name);
  if (It == ArgumentLocals.end())
    return nullptr;
  const auto Text = LocalArgumentTexts.find({It->second.Destination, &Value});
  return Text == LocalArgumentTexts.end() ? nullptr : &Text->second;
}

std::string HighCWriter::argumentOperand(const HighExpr &Owner,
                                         const HighExpr &Value,
                                         int Precedence) {
  if (auto It = LocalArgumentTexts.find({&Owner, &Value});
      It != LocalArgumentTexts.end())
    return SourceRecorder && CurrentFunc
               ? SourceRecorder->expression(CurrentFunc->Entry, Value,
                                            It->second)
               : It->second;
  return floatOperandStr(Value, Precedence);
}

const std::string *HighCWriter::comparisonConstant(const HighExpr &E) const {
  if (ComparisonTexts.empty())
    return nullptr;
  auto It = ComparisonTexts.find({E.Operands[0].get(), E.Operands[1].get()});
  return It == ComparisonTexts.end() ? nullptr : &It->second;
}

void HighCWriter::collectArgumentDomains(const HighFunc &Func,
                                         llvm::ArrayRef<const HighExpr *> Calls,
                                         const HighExprSet &Expressions) {
  using c_detail::ArgumentDomain;
  if (WindowsArgumentDomains.empty() && !Dbg)
    return;
  // Each use has its own role, even when two arguments share an expression.
  llvm::SmallVector<std::pair<const HighExpr *, ArgumentDomain>, 8> Uses;
  bool HasDomain = false;
  for (const HighExpr *Call : Calls) {
    std::optional<size_t> Limit;
    for (unsigned I = 0; I < Call->Operands.size(); ++I) {
      const auto *Arg = Call->Operands[I].get();
      if (!Arg || Arg->Kind == ExprKind::Const)
        continue;
      auto Domain = WindowsArgumentDomains.lookup({Call, I});
      if (!Domain && Dbg && !Call->SourceCalleeType) {
        if (auto Type = enumTypeForCallArg(*Call, I)) {
          if (!Limit)
            Limit = debugCallArgLimit(*Call);
          if (I < *Limit)
            Domain =
                ArgumentDomain::parameter(c_detail::WindowsArgument::Raw, Type);
        }
      }
      Uses.emplace_back(Arg, Domain);
      HasDomain |= bool(Domain);
    }
  }
  if (!HasDomain)
    return;

  // Different reads (including both arms of a join) can name one C local.
  // Key its constraints by the first destination, not by a literal node.
  struct Definition {
    const HighExpr *Key = nullptr;
    llvm::SmallVector<const HighStmt *, 2> Writes;
  };
  std::map<std::string, Definition> Definitions;
  llvm::SmallVector<const HighStmt *, 4> Switches;
  llvm::SmallVector<const HighExpr *, 8> Tests, Bits;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)) {
      auto &Def = Definitions[varName(S.Dst->Var)];
      if (!Def.Key)
        Def.Key = S.Dst.get();
      Def.Writes.push_back(&S);
    } else if (!stmtSuppressedAsDead(S) &&
               !(S.Kind == StmtKind::Store && stmtHiddenFromC(S))) {
      forEachRhsExprAndFilter(S, [&](const ExprPtr &E) {
        if (S.Kind == StmtKind::Switch && S.SwitchExpr == E)
          Switches.push_back(&S);
        else if (S.Cond == E && E->Kind == ExprKind::BinOp &&
                 E->Op == NdOp::INT_AND)
          Tests.push_back(E.get());
        else if (E->Kind != ExprKind::Call)
          Uses.emplace_back(E.get(), ArgumentDomain{});
      });
    }
  });
  c_detail::ArgumentFlow<HighExpr> Flow;
  const auto Require = [&](const HighExpr *E, ArgumentDomain Domain) {
    if (!E || E->Kind == ExprKind::Const)
      return;
    if (!E->Type || E->Type->Kind != NdTypeKind::Int ||
        E->Type->Size < Domain.width())
      Domain = {};
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      const std::string Name = varName(E->Var);
      auto It = Definitions.find(Name);
      // An input has a stable identity but no assignment to retype.
      if (It == Definitions.end()) {
        if (E->Var.Kind != MedVar::Param)
          return;
        It = Definitions.try_emplace(Name).first;
        It->second.Key = E;
      }
      if ((!It->second.Writes.empty() && isReservedParamDisplayName(Name)) ||
          AddressTakenNames.count(Name) || statedVariableTypeNamed(Name) ||
          !E->Type || E->Var.Size != E->Type->Size ||
          E->Var.Size != It->second.Key->Var.Size)
        Domain = {};
      E = It->second.Key;
    } else if (argumentBitOperation(*E)) {
      if (!Domain.isMask())
        Domain = {};
    } else {
      const auto View = argumentView(*E);
      if (View == ArgumentView::None)
        return;
      if (View == ArgumentView::Low)
        Domain = {}; // Truncation is not a copy, even for a mask.
    }
    Flow.require(E, Domain);
  };
  for (const auto &[E, Domain] : Uses)
    Require(E, Domain);
  // Arithmetic, addresses and other untyped consumers do not supply
  // evidence for a domain and veto naming a shared producer.
  for (const auto *E : Expressions) {
    if (E->Operands.empty() || E->Kind == ExprKind::Call)
      continue;
    if (argumentBitOperation(*E)) {
      Bits.push_back(E);
      continue;
    }
    if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2 &&
        E->Operands[0] && E->Operands[1] &&
        (scalarArgumentLiteral(*E->Operands[0]) ||
         scalarArgumentLiteral(*E->Operands[1]))) {
      if (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL) {
        Tests.push_back(E);
        continue;
      }
      // A jump-table range check observes the selector. Its bound is
      // an integer limit, not necessarily one of the alternatives.
      if (E->Op == NdOp::INT_LESS || E->Op == NdOp::INT_LESSEQUAL ||
          E->Op == NdOp::INT_SLESS || E->Op == NdOp::INT_SLESSEQUAL)
        continue;
    }
    if (argumentView(*E) == ArgumentView::None)
      for (const auto &Operand : E->Operands)
        Require(Operand.get(), {});
  }
  Flow.propagate([&](const HighExpr *E, ArgumentDomain Domain) {
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      const auto &Defs = Definitions.at(varName(E->Var)).Writes;
      for (const auto *S : Defs) {
        if (!S->Dst->Type || !S->Val->Type ||
            S->Dst->Type->Kind != NdTypeKind::Int ||
            S->Dst->Type->Size != E->Var.Size ||
            S->Val->Type->Size != E->Var.Size) {
          Flow.require(E, {});
          Domain = {};
        }
        Require(S->Val.get(), Domain);
      }
    } else {
      for (const auto &Operand : E->Operands)
        Require(Operand.get(), Domain);
    }
  });
  // Plan spellings before the signature. The writer for this definition
  // owns its extra macros, independent of the order of parallel emission.
  using c_detail::ConstantUse;
  const auto Plan = [&](const HighExpr *Owner, const HighExpr *Value,
                        ArgumentDomain Domain, ConstantUse Use) {
    const auto *Literal = Value;
    for (unsigned Depth = 0; Depth < limits::kMaxIntegerViewUnwrapDepth &&
                             argumentView(*Literal) == ArgumentView::Full;
         ++Depth)
      Literal = Literal->Operands[0].get();
    if (!scalarArgumentLiteral(*Literal))
      return;
    auto Text = LocalConstants.constant(Domain, Literal->ConstVal,
                                        Literal->Type->Size, Use);
    if (!Text.empty())
      LocalArgumentTexts.try_emplace(std::make_pair(Owner, Value),
                                     std::move(Text));
  };
  for (const auto &[Name, Def] : Definitions) {
    if (Def.Writes.empty())
      continue;
    const HighExpr *Dest = Def.Key;
    auto Domain = Flow.lookup(Dest);
    if (!Domain)
      continue;
    TypeRef View = Domain.Enum;
    if (!View && Domain.isMask() && Dest->Type->Size == Domain.width() &&
        Domain.Role != c_detail::WindowsArgument::Pool &&
        Domain.Role != c_detail::WindowsArgument::QuotaPool)
      View = NdType::makeInt(Domain.width(), false);
    ArgumentLocals.emplace(Name, ArgumentLocal{View, Dest});
    for (const auto *S : Def.Writes)
      Plan(Dest, S->Val.get(), Domain, ConstantUse::Assignment);
  }
  for (const auto *E : Bits) {
    if (auto Domain = Flow.lookup(E))
      for (const auto &Operand : E->Operands)
        if (Operand && Operand->Type && Operand->Type->Size == E->Type->Size)
          Plan(E, Operand.get(), Domain,
               E->Op == NdOp::INT_AND ? ConstantUse::AndOperand
                                      : ConstantUse::BitOperand);
  }

  // These are observations, never seeds. Resolve them only after every
  // incompatible call or ordinary integer use has had a chance to veto.
  const auto DomainOf = [&](const HighExpr *E) -> ArgumentDomain {
    for (unsigned Depth = 0; Depth < limits::kMaxIntegerViewUnwrapDepth &&
                             argumentView(*E) == ArgumentView::Full;
         ++Depth)
      E = E->Operands[0].get();
    // A selector may have been saved before the original was passed.
    // Follow only plain, single-definition copies. A conflict is final.
    for (unsigned Depth = 0; Depth < limits::kMaxCopyForwardAliasDepth;
         ++Depth) {
      if (E->Kind != ExprKind::Var && E->Kind != ExprKind::Phi)
        return Flow.lookup(E);
      const auto It = Definitions.find(varName(E->Var));
      if (It == Definitions.end() || !E->Type ||
          E->Type->Kind != NdTypeKind::Int ||
          E->Type->Size != It->second.Key->Var.Size)
        return {};
      const auto &Def = It->second;
      if (Flow.constrained(Def.Key))
        return Flow.lookup(Def.Key);
      if (Def.Writes.size() != 1 || AddressTakenNames.count(It->first) ||
          statedVariableTypeNamed(It->first) ||
          isReservedParamDisplayName(It->first))
        return {};
      const auto *Source = Def.Writes.front()->Val.get();
      if (!Source->Type || Source->Type->Size != E->Type->Size)
        return {};
      E = Source;
    }
    return {};
  };
  const auto TestDomain = [&](const HighExpr *E) -> ArgumentDomain {
    if (E->Kind != ExprKind::BinOp || E->Op != NdOp::INT_AND)
      return DomainOf(E);
    if (E->Operands.size() != 2 || !E->Operands[0] || !E->Operands[1] ||
        !E->Type)
      return {};
    const unsigned I = scalarArgumentLiteral(*E->Operands[0]) ? 0 : 1;
    const auto *Mask = E->Operands[I].get();
    const auto *Value = E->Operands[1 - I].get();
    if (!scalarArgumentLiteral(*Mask) || !Value->Type ||
        Mask->Type->Size != E->Type->Size || Value->Type->Size != E->Type->Size)
      return {};
    // A low-byte TEST reads the same flag bits, not a narrower enum.
    // Keep the cast and never complement the mask at a different width.
    const bool Low = argumentView(*Value) == ArgumentView::Low;
    auto Domain = DomainOf(Low ? Value->Operands[0].get() : Value);
    if (!Domain.isMask())
      return {};
    Plan(E, Mask, Domain, Low ? ConstantUse::LowMask : ConstantUse::AndOperand);
    return Domain;
  };
  const auto TestText = [&](const HighExpr &Value, ArgumentDomain Domain,
                            uint64_t Bits) {
    const bool Masked =
        Value.Kind == ExprKind::BinOp && Value.Op == NdOp::INT_AND;
    return LocalConstants.constant(Domain, Bits, Value.Type->Size,
                                   Masked ? ConstantUse::BitOperand
                                          : ConstantUse::Test);
  };
  for (const auto *E : Tests) {
    if (E->Op == NdOp::INT_AND) {
      TestDomain(E);
      continue;
    }
    const unsigned I = scalarArgumentLiteral(*E->Operands[0]) ? 0 : 1;
    const auto &Literal = *E->Operands[I];
    const auto &Value = *E->Operands[1 - I];
    if (!Value.Type || Value.Type->Size != Literal.Type->Size)
      continue;
    if (auto Domain = TestDomain(&Value)) {
      auto Text = TestText(Value, Domain, Literal.ConstVal);
      if (!Text.empty())
        ComparisonTexts.try_emplace(
            std::make_pair(E->Operands[0].get(), E->Operands[1].get()),
            std::move(Text));
    }
  }
  for (const auto *S : Switches) {
    const auto &Value = *S->SwitchExpr;
    if (auto Domain = TestDomain(&Value))
      for (const auto &C : S->Cases) {
        auto Text = TestText(Value, Domain, C.Value);
        if (!Text.empty())
          CaseTexts.try_emplace(&C, std::move(Text));
      }
  }
}

void HighCWriter::collectTypedPointerArgDests(const HighFunc &Func) {
  PointerArgDestTypes.clear();
  std::map<std::string, TypeRef> UsedAsPtr;
  std::set<std::string> Conflict;
  // A fixed prototype types the local any call goes through; only a
  // statement's own call types the locals it passes as arguments.
  std::vector<const HighExpr *> Calls;
  HighExprSet Seen, StatementCalls;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Call && S.CallExpr)
      StatementCalls.insert(S.CallExpr.get());
    else if (S.Val && S.Val->Kind == ExprKind::Call)
      StatementCalls.insert(S.Val.get());
    forEachRhsExprAndFilter(S, [&](const ExprPtr &Root) {
      llvm::SmallVector<const HighExpr *, 8> Pending{Root.get()};
      while (!Pending.empty()) {
        const auto E = Pending.back();
        Pending.pop_back();
        if (!E || !Seen.insert(E).second)
          continue;
        if (E->Kind == ExprKind::Call)
          Calls.push_back(E);
        E->forEachChildExpr(
            [&](const ExprPtr &Child) { Pending.push_back(Child.get()); });
      }
    });
  });
  collectArgumentDomains(Func, Calls, Seen);
  collectPrintfLoadTypes(Func, StatementCalls);
  for (const HighExpr *Call : Calls) {
    if (const auto Function = indirectCallFunctionType(*Call)) {
      const HighExpr *Target = Call->IndirectTarget.get();
      const auto Bytes = getTargetRegInfo(Opts.TheArch).PointerSize;
      for (unsigned Depth = 0;
           Target && Depth < limits::kMaxIntegerViewUnwrapDepth; ++Depth) {
        if ((Target->Kind != ExprKind::Cast &&
             Target->Kind != ExprKind::BitCast) ||
            !Target->Type || Target->Type->Size != Bytes ||
            Target->Type->Kind != NdTypeKind::Int ||
            (Target->Kind == ExprKind::Cast &&
             (!Target->CastTo || Target->CastTo->Kind != NdTypeKind::Int ||
              Target->CastTo->Size != Bytes ||
              Target->CastTo->IsSigned != Target->Type->IsSigned)) ||
            Target->Operands.size() != 1 || !Target->Operands[0] ||
            !Target->Operands[0]->Type ||
            Target->Operands[0]->Type->Size != Bytes ||
            Target->Operands[0]->Type->Kind != NdTypeKind::Int ||
            Target->MemoryOrdering != NdMemoryOrdering::None ||
            Target->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Target->IntrinsicId != Intrinsic::None ||
            !Target->IntrinsicOutputs.empty() || Target->IndirectTarget)
          break;
        Target = Target->Operands[0].get();
      }
      if (Target && Target->Kind == ExprKind::Var && Target->Operands.empty() &&
          Target->Type &&
          Target->Type->Size == getTargetRegInfo(Opts.TheArch).PointerSize &&
          Target->Var.Size == Target->Type->Size) {
        const auto Name = varName(Target->Var);
        const auto Pointer = NdType::makePtr(Function);
        if (!Name.empty() && !isReservedParamDisplayName(Name)) {
          const auto It = UsedAsPtr.find(Name);
          if (It != UsedAsPtr.end() && typeToC(It->second) != typeToC(Pointer))
            Conflict.insert(Name);
          else
            UsedAsPtr[Name] = Pointer;
        }
      }
    }
    if (!StatementCalls.count(Call))
      continue;
    const size_t Limit = debugCallArgLimit(*Call);
    for (size_t I = 0; I < Call->Operands.size() && I < Limit; ++I) {
      const HighExpr *Op = unwrapIntegerView(Call->Operands[I].get());
      if (!Op)
        continue;
      const TypeRef Expected = displayCallArgType(*Call, I);
      if (!Expected)
        continue;
      if (Op->Kind != ExprKind::Var && Op->Kind != ExprKind::Phi)
        continue;
      const std::string Name = varName(Op->Var);
      if (Name.empty() || isReservedParamDisplayName(Name))
        continue;
      auto It = UsedAsPtr.find(Name);
      if (It != UsedAsPtr.end() &&
          (!It->second || !It->second->Pointee || !Expected->Pointee ||
           It->second->Pointee->SourceName != Expected->Pointee->SourceName ||
           ((It->second->Pointee->Kind == NdTypeKind::Func ||
             Expected->Pointee->Kind == NdTypeKind::Func) &&
            typeToC(It->second) != typeToC(Expected))))
        Conflict.insert(Name);
      else
        UsedAsPtr[Name] = Expected;
    }
  }
  for (const auto &[Name, Ty] : UsedAsPtr) {
    if (!Conflict.count(Name))
      PointerArgDestTypes[Name] = Ty;
  }
}

namespace {
const HighExpr *peelCxxThrowDisplay(const HighExpr *E);
}

bool HighCWriter::isForwardableValueExpr(const HighExpr &E) const {
  // ABI widening of a parameter (`t = (i64)arg0`) is not source. Inline the
  // parameter when collectValueForward proves a single same-region use.
  if (isParamCopy(E))
    return true;
  if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
    const std::string Name = varName(E.Var);
    if (auto It = ValueForward.find(Name);
        It != ValueForward.end() && It->second)
      return isForwardableValueExpr(*It->second);
    if (CopyForward.count(Name) || FieldForward.count(Name))
      return true;
    return E.Var.Kind != MedVar::Param;
  }
  if (const HighExpr *Inner = unwrapIntegerView(&E);
      Inner && Inner->Kind == ExprKind::Const)
    return true;
  if (const HighExpr *Inner = unwrapIntegerView(&E); Inner && Inner != &E)
    return isForwardableValueExpr(*Inner);
  if (E.Kind == ExprKind::BinOp && !E.Operands.empty() && E.Operands[0] &&
      E.MemoryOrdering == NdMemoryOrdering::None &&
      (E.Op == NdOp::INT_ZEXT || E.Op == NdOp::INT_SEXT ||
       (E.Op == NdOp::SUBBYTES && E.Operands.size() == 2 && E.Operands[1] &&
        E.Operands[1]->Kind == ExprKind::Const &&
        E.Operands[1]->ConstVal == 0)))
    return isForwardableValueExpr(*E.Operands[0]);
  if (E.Kind == ExprKind::BinOp && E.MemoryOrdering == NdMemoryOrdering::None &&
      (E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_SUB ||
       E.Op == NdOp::INT_MULT)) {
    if (E.Operands.empty())
      return false;
    for (const ExprPtr &Op : E.Operands) {
      if (!Op || !isForwardableValueExpr(*Op))
        return false;
    }
    return true;
  }
  if (E.Kind == ExprKind::Load && !E.Operands.empty() && E.Operands[0] &&
      E.MemoryOrdering == NdMemoryOrdering::None &&
      E.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
    if (auto Slot = namedFrameSlot(*E.Operands[0])) {
      if (copyForwardName(*Slot) != *Slot)
        return true;
      // hideUnused already observed this load.  A single later use can
      // print the slot (`return var_m3C`) without dropping the store.
      // Catch objects stay on the pointer-temp path so `e.Value` remains.
      // A differently-typed carrier of a pointer slot must stay so the
      // bitcast remains (`t19 = (int64_t)(uintptr_t)(var_m8)`).
      if (!isCxxCatchObjectName(*Slot)) {
        if (const auto Disp = frameDisplacement(*E.Operands[0])) {
          if (auto It = FrameSlots.find(*Disp);
              It != FrameSlots.end() && It->second.Type && E.Type &&
              It->second.Type->Kind != E.Type->Kind) {
            // 16-byte xmm/record memcpy of an ArgList slot. 8-byte pointer
            // carriers stay so `(int64_t)(uintptr_t)(var_m8)` remains.
            if (E.Type->Size >= 16 && It->second.Type->Size == E.Type->Size)
              return true;
            // PDB names a record on a pointer-sized home. Printing already
            // uses the slot (`t2 = recordName`); keep pointer-as-int.
            if (It->second.Type->Kind == NdTypeKind::Struct &&
                !It->second.Type->IsEnum &&
                (E.Type->Kind == NdTypeKind::Int ||
                 E.Type->Kind == NdTypeKind::Ptr) &&
                E.Type->Size == getTargetRegInfo(Opts.TheArch).PointerSize)
              return true;
            return false;
          }
        }
        return true;
      }
    }
  }
  if (E.Kind == ExprKind::Call) {
    // Calls are sequenced at their HighIR statement. Folding a single-use
    // result into a later expression can move the call past another call or
    // store, even when the result itself is a scalar integer view. Keep the
    // original statement as the evaluation point.
    return false;
  }
  if (E.Kind == ExprKind::BinOp &&
      (E.Op == NdOp::ATOMIC_ADD || E.Op == NdOp::ATOMIC_XCHG ||
       E.Op == NdOp::ATOMIC_CMPXCHG) &&
      E.MemoryOrdering != NdMemoryOrdering::None)
    return true;
  if (E.Kind != ExprKind::Load || E.Operands.empty() || !E.Operands[0] ||
      E.MemoryOrdering != NdMemoryOrdering::None ||
      E.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  if (typedMemberAccess(*E.Operands[0]))
    return true;
  if (cxxCatchFieldAccess(*E.Operands[0]) ||
      cxxCatchPointerName(*E.Operands[0]))
    return true;
  if (auto Slot = namedFrameSlot(*E.Operands[0]);
      Slot && isCxxCatchObjectName(*Slot))
    return true;
  const auto VA = constAddress(*E.Operands[0]);
  if (!VA)
    return false;
  const uint16_t Size = E.Type ? E.Type->Size : 0;
  return foldReadonlyScalar(*VA, Size).has_value() || imageObjectName(*VA);
}

bool HighCWriter::isImageObjectLoad(const HighExpr &E) const {
  const HighExpr *Cur = peelIntegerViewOps(&E);
  if (!Cur || Cur->Kind != ExprKind::Load || Cur->Operands.empty() ||
      !Cur->Operands[0] || Cur->MemoryOrdering != NdMemoryOrdering::None ||
      Cur->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto VA = constAddress(*Cur->Operands[0]);
  return VA && imageObjectName(*VA);
}

bool HighCWriter::isTypedMemberLoad(const HighExpr &E) const {
  const HighExpr *Cur = peelIntegerViewOps(&E);
  if (!Cur || Cur->Kind != ExprKind::Load || Cur->Operands.empty() ||
      !Cur->Operands[0] || Cur->MemoryOrdering != NdMemoryOrdering::None ||
      Cur->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  return typedMemberAccess(*Cur->Operands[0]).has_value();
}

bool HighCWriter::isTypedIndexLoad(const HighExpr &E) {
  const HighExpr *Cur = peelIntegerViewOps(&E);
  if (!Cur || Cur->Kind != ExprKind::Load || Cur->Operands.empty() ||
      !Cur->Operands[0] || Cur->MemoryOrdering != NdMemoryOrdering::None ||
      Cur->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  return typedIndexAccess(*Cur->Operands[0], Cur->Type ? Cur->Type->Size : 0,
                          accessClassOf(Cur))
      .has_value();
}

bool HighCWriter::isCxxCatchObjectName(llvm::StringRef Name) const {
  for (const auto &[Clause, CatchName] : CxxCatchNames)
    if (CatchName == Name)
      return true;
  return false;
}

std::optional<std::string>
HighCWriter::cxxCatchPointerName(const HighExpr &E) const {
  const HighExpr *Cur = peelCxxThrowDisplay(&E);
  if (!Cur)
    return std::nullopt;
  if (Cur->Kind == ExprKind::Var || Cur->Kind == ExprKind::Phi) {
    const std::string Name = copyForwardName(varName(Cur->Var));
    if (auto Reach = ReachingCatchPtrs.find(Name);
        Reach != ReachingCatchPtrs.end())
      return Reach->second;
    if (auto Fwd = ValueForward.find(Name);
        Fwd != ValueForward.end() && Fwd->second)
      return cxxCatchPointerName(*Fwd->second);
    if (isCxxCatchObjectName(Name))
      return Name;
    return std::nullopt;
  }
  if (Cur->Kind == ExprKind::Load && !Cur->Operands.empty() &&
      Cur->Operands[0]) {
    if (ProjectFrameAliasesIntoStorage)
      if (const auto Disp = frameDisplacement(*Cur->Operands[0]))
        if (auto It = FrameStorageSlots.find(*Disp);
            It != FrameStorageSlots.end() &&
            isCxxCatchObjectName(It->second.Name))
          return It->second.Name;
    // Inside a catch body a load of its object's slot, even one folded into
    // a larger expression, is the object that clause names.  The slot may
    // since have moved into backing storage, so match its displacement.
    if (!OpenCatchObjects.empty())
      if (const auto Disp = frameDisplacement(*Cur->Operands[0]))
        if (auto It = CxxCatchObjectDisps.find(*Disp);
            It != CxxCatchObjectDisps.end() &&
            llvm::is_contained(OpenCatchObjects, It->second))
          return It->second;
    if (auto Slot = namedFrameSlot(*Cur->Operands[0]);
        Slot && isCxxCatchObjectName(*Slot))
      return *Slot;
  }
  return std::nullopt;
}

std::optional<std::string>
HighCWriter::cxxCatchFieldAccess(const HighExpr &Addr) const {
  const HighExpr *Cur = peelCxxThrowDisplay(&Addr);
  if (!Cur)
    return std::nullopt;
  uint64_t Off = 0;
  if (Cur->Kind == ExprKind::BinOp && Cur->Operands.size() == 2 &&
      Cur->Operands[0] && Cur->Operands[1] &&
      (Cur->Op == NdOp::INT_ADD || Cur->Op == NdOp::INT_SUB)) {
    const HighExpr *Base = peelCxxThrowDisplay(Cur->Operands[0].get());
    const HighExpr *Imm = peelCxxThrowDisplay(Cur->Operands[1].get());
    if (Imm && Imm->Kind != ExprKind::Const) {
      Base = peelCxxThrowDisplay(Cur->Operands[1].get());
      Imm = peelCxxThrowDisplay(Cur->Operands[0].get());
    }
    if (!Base || !Imm || Imm->Kind != ExprKind::Const)
      return std::nullopt;
    Off = Imm->ConstVal;
    if (Cur->Op == NdOp::INT_SUB)
      return std::nullopt;
    Cur = Base;
  }
  const auto Name = cxxCatchPointerName(*Cur);
  if (!Name)
    return std::nullopt;
  if (Off != 0 && Off != 8)
    return std::nullopt;
  return *Name + ".Value";
}

namespace {

bool valueForwardSplitsRegion(StmtKind Kind) {
  switch (Kind) {
  case StmtKind::If:
  case StmtKind::IfElse:
  case StmtKind::While:
  case StmtKind::DoWhile:
  case StmtKind::For:
  case StmtKind::Switch:
  case StmtKind::SEHTry:
  case StmtKind::CxxTry:
  case StmtKind::ItaniumTry:
    return true;
  default:
    return false;
  }
}

bool isTryKind(StmtKind Kind) {
  return Kind == StmtKind::SEHTry || Kind == StmtKind::CxxTry ||
         Kind == StmtKind::ItaniumTry;
}

bool isCxxThrowTypeIdent(llvm::StringRef Name) {
  if (Name.empty() ||
      (!std::isalpha(static_cast<unsigned char>(Name.front())) &&
       Name.front() != '_'))
    return false;
  return llvm::all_of(Name, [](char Ch) {
    return std::isalnum(static_cast<unsigned char>(Ch)) || Ch == '_';
  });
}

bool isMsvcZeroArgConstructor(llvm::StringRef Name) {
  // In a decorated MSVC constructor name, the final @XZ encodes a void
  // parameter list. Recovered call operands after `this` may be stale live
  // registers; they are not constructor arguments when this suffix is exact.
  return Name.starts_with("??0") &&
         Name.find("@@", 3) != llvm::StringRef::npos && Name.ends_with("@XZ");
}

std::optional<uint32_t> readImageU32(const BinaryImage &Img, va_t Addr) {
  const uint8_t *P = Img.readVA(Addr, 4);
  if (!P)
    return std::nullopt;
  return llvm::support::endian::read32le(P);
}

std::optional<va_t> msvcRvaOrVA(const BinaryImage &Img, uint32_t Encoded) {
  if (!Encoded)
    return std::nullopt;
  const va_t FromRva = Img.Base + Encoded;
  if (Img.containsVA(FromRva))
    return FromRva;
  if (!Img.is64Bit() && Img.containsVA(Encoded))
    return Encoded;
  return std::nullopt;
}

std::string readMsvcTypeDescriptorName(const BinaryImage &Img,
                                       va_t DescriptorVA) {
  const size_t PointerSize = Img.is64Bit() ? 8 : 4;
  if (!DescriptorVA || DescriptorVA > InvalidVA - 2 * PointerSize)
    return {};
  const va_t NameVA = DescriptorVA + 2 * PointerSize;
  std::string Name;
  for (size_t I = 0; I < limits::kMaxMsvcTypeDescriptorNameBytes; ++I) {
    if (I > InvalidVA - NameVA)
      return {};
    const uint8_t *Byte = Img.readVA(NameVA + I, 1);
    if (!Byte)
      return {};
    if (*Byte == 0)
      break;
    Name.push_back(static_cast<char>(*Byte));
  }
  if (Name.empty())
    return {};
  if (const std::string Spelling = msvcRttiTypeSpelling(Name);
      !Spelling.empty())
    return Spelling;
  llvm::StringRef Mangled(Name);
  if (Mangled.starts_with(".?A") && Mangled.size() > 4) {
    llvm::StringRef Rest = Mangled.drop_front(4);
    const size_t At = Rest.find('@');
    if (At != llvm::StringRef::npos)
      Rest = Rest.take_front(At);
    if (isCxxThrowTypeIdent(Rest))
      return Rest.str();
  }
  return {};
}

std::string readMsvcThrowInfoFirstType(const BinaryImage &Img,
                                       va_t ThrowInfoVA) {
  const auto CatchableArrayRva = readImageU32(Img, ThrowInfoVA + 12);
  if (!CatchableArrayRva)
    return {};
  const auto CatchableArray = msvcRvaOrVA(Img, *CatchableArrayRva);
  if (!CatchableArray)
    return {};
  const auto NumTypes = readImageU32(Img, *CatchableArray);
  if (!NumTypes || *NumTypes == 0)
    return {};
  const auto FirstTypeRva = readImageU32(Img, *CatchableArray + 4);
  if (!FirstTypeRva)
    return {};
  const auto CatchableType = msvcRvaOrVA(Img, *FirstTypeRva);
  if (!CatchableType)
    return {};
  const auto TypeDescRva = readImageU32(Img, *CatchableType + 4);
  if (!TypeDescRva)
    return {};
  const auto TypeDesc = msvcRvaOrVA(Img, *TypeDescRva);
  if (!TypeDesc)
    return {};
  return readMsvcTypeDescriptorName(Img, *TypeDesc);
}

const HighExpr *stmtCallExpr(const HighStmt &S) {
  if (S.Kind == StmtKind::Call && S.CallExpr)
    return S.CallExpr.get();
  if ((S.Kind == StmtKind::Assign || S.Kind == StmtKind::ExprStmt) && S.Val &&
      S.Val->Kind == ExprKind::Call)
    return S.Val.get();
  return nullptr;
}

const HighExpr *peelCxxThrowDisplay(const HighExpr *E) {
  unsigned Depth = 0;
  while (E && Depth++ < ::neverd::limits::backend::
                            kHighCFuncWriterPeelCxxThrowDisplayDepthLimit) {
    if ((E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast) &&
        !E->Operands.empty()) {
      E = E->Operands[0].get();
      continue;
    }
    if (E->Kind == ExprKind::UnaryOp && !E->Operands.empty() &&
        (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT ||
         E->Op == NdOp::SUBBYTES)) {
      E = E->Operands[0].get();
      continue;
    }
    break;
  }
  return E;
}

} // namespace

void HighCWriter::foldSignedJleConds(std::vector<HighStmt> &Stmts) {
  auto IsZero = [&](const HighExpr *Op) {
    Op = unwrapIntegerView(Op);
    return Op && Op->Kind == ExprKind::Const && Op->ConstVal == 0;
  };
  auto SameScalar = [&](const HighExpr *A, const HighExpr *B) {
    auto Peel = [&](const HighExpr *E) {
      unsigned Depth = 0;
      while (
          E &&
          Depth++ <
              ::neverd::limits::backend::
                  kHighCFuncWriterHighCWriterFoldSignedJleCondsSameScalarPeelDepthLimit) {
        E = forwardedExpr(E);
        E = unwrapIntegerView(E);
        if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
          return E;
        if (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL ||
            E->Op == NdOp::INT_LESS || E->Op == NdOp::INT_LESSEQUAL ||
            E->Op == NdOp::INT_SLESS || E->Op == NdOp::INT_SLESSEQUAL)
          return E;
        if (IsZero(E->Operands[1].get()) && E->Operands[0]) {
          E = E->Operands[0].get();
          continue;
        }
        if (IsZero(E->Operands[0].get()) && E->Operands[1]) {
          E = E->Operands[1].get();
          continue;
        }
        return E;
      }
      return E;
    };
    A = Peel(A);
    B = Peel(B);
    return A && B && (A->Kind == ExprKind::Var || A->Kind == ExprKind::Phi) &&
           A->Kind == B->Kind && A->Var.Kind == B->Var.Kind &&
           A->Var.Id == B->Var.Id;
  };
  auto AsEqZero = [&](const HighExpr *Op, ExprPtr &X) {
    Op = forwardedExpr(Op);
    Op = unwrapIntegerView(Op);
    if (!Op || Op->Kind != ExprKind::BinOp || Op->Op != NdOp::INT_EQUAL ||
        Op->Operands.size() != 2)
      return false;
    if (IsZero(Op->Operands[1].get()) && Op->Operands[0]) {
      X = Op->Operands[0];
      return true;
    }
    if (IsZero(Op->Operands[0].get()) && Op->Operands[1]) {
      X = Op->Operands[1];
      return true;
    }
    return false;
  };
  auto AsSignedLtZero = [&](const HighExpr *Op, ExprPtr &X, uint16_t &Bytes) {
    Op = forwardedExpr(Op);
    Op = unwrapIntegerView(Op);
    if (Op && Op->Kind == ExprKind::BinOp && Op->Op == NdOp::INT_NOTEQUAL &&
        Op->Operands.size() == 2) {
      const HighExpr *A = unwrapIntegerView(Op->Operands[0].get());
      const HighExpr *B = unwrapIntegerView(Op->Operands[1].get());
      if (A && A->Kind == ExprKind::BinOp && A->Op == NdOp::INT_SLESS &&
          IsZero(Op->Operands[1].get()))
        Op = A;
      else if (B && B->Kind == ExprKind::BinOp && B->Op == NdOp::INT_SLESS &&
               IsZero(Op->Operands[0].get()))
        Op = B;
    }
    if (!Op || Op->Kind != ExprKind::BinOp || Op->Op != NdOp::INT_SLESS ||
        Op->Operands.size() != 2 || !IsZero(Op->Operands[1].get()) ||
        !Op->Operands[0])
      return false;
    X = Op->Operands[0];
    Bytes = zeroTestBytes(*Op->Operands[0], *Op->Operands[1]);
    return Bytes != 0;
  };
  std::function<void(ExprPtr &)> Fold = [&](ExprPtr &E) {
    if (!E)
      return;
    for (ExprPtr &Op : E->Operands)
      Fold(Op);
    if (E->Kind != ExprKind::UnaryOp || E->Op != NdOp::BOOL_NOT ||
        E->Operands.empty() || !E->Operands[0])
      return;
    const HighExpr *Inner = forwardedExpr(E->Operands[0].get());
    Inner = unwrapIntegerView(Inner);
    if (!Inner || Inner->Kind != ExprKind::BinOp ||
        (Inner->Op != NdOp::BOOL_OR && Inner->Op != NdOp::INT_OR) ||
        Inner->Operands.size() != 2)
      return;
    ExprPtr XEq;
    ExprPtr XLt;
    uint16_t Bytes = 0;
    const bool LeftEq = AsEqZero(Inner->Operands[0].get(), XEq) &&
                        AsSignedLtZero(Inner->Operands[1].get(), XLt, Bytes);
    const bool RightEq = AsEqZero(Inner->Operands[1].get(), XEq) &&
                         AsSignedLtZero(Inner->Operands[0].get(), XLt, Bytes);
    if (!(LeftEq || RightEq) || !SameScalar(XEq.get(), XLt.get()) ||
        !readsSameBytes(Inner->Operands[0].get(), Inner->Operands[1].get()))
      return;
    E = HighExpr::makeUnary(NdOp::BOOL_NOT,
                            HighExpr::makeBinop(NdOp::INT_SLESSEQUAL, XLt,
                                                HighExpr::makeConst(0, Bytes)));
  };
  std::function<void(std::vector<HighStmt> &)> Walk =
      [&](std::vector<HighStmt> &Body) {
        for (HighStmt &S : Body) {
          if (S.Cond)
            Fold(S.Cond);
          Walk(S.Body);
          Walk(S.ElseBody);
          for (SwitchCase &Case : S.Cases)
            Walk(Case.Body);
          Walk(S.DefaultBody);
          for (auto &ClauseBody : S.EHClauseBodies)
            Walk(ClauseBody);
        }
      };
  Walk(Stmts);
}

bool HighCWriter::anyNameRead(
    const HighExpr &E,
    llvm::function_ref<bool(const std::string &)> Wanted) const {
  std::set<std::string> Followed;
  // Expressions share subexpressions: one explored without finding the name
  // does not read it from anywhere else either.
  HighExprSet Explored;
  std::function<bool(const HighExpr &)> Reads = [&](const HighExpr &Cur) {
    if (!Explored.insert(&Cur).second)
      return false;
    if (Cur.Kind == ExprKind::Var || Cur.Kind == ExprKind::Phi) {
      const std::string Read = varName(Cur.Var);
      const std::string Printed = copyForwardName(Read);
      if (Wanted(Read) || Wanted(Printed))
        return true;
      const auto Fwd = ValueForward.find(Printed);
      return Fwd != ValueForward.end() && Fwd->second &&
             Followed.insert(Printed).second && Reads(*Fwd->second);
    }
    bool Found = false;
    Cur.forEachChildExpr(
        [&](const ExprPtr &Child) { Found = Found || Reads(*Child); });
    return Found;
  };
  return Reads(E);
}

bool HighCWriter::readsThroughForwards(const HighExpr &E,
                                       const std::string &Name) const {
  return anyNameRead(E, [&](const std::string &Read) { return Read == Name; });
}

void HighCWriter::collectValueForward(
    const HighFunc &Func, std::vector<ExprPtr> &CaptureConversions) {
  ValueForward.clear();
  auto containsName = [&](const HighExpr &E, const std::string &Name,
                          auto &&Self) -> bool {
    if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
        varName(E.Var) == Name)
      return true;
    for (const ExprPtr &Op : E.Operands)
      if (Op && Self(*Op, Name, Self))
        return true;
    return false;
  };
  struct Site {
    const HighStmt *Stmt = nullptr;
    std::string Name;
    uint64_t Region = 0;
    size_t Index = 0;
    bool Cleanup = false;
    bool Handler = false;
  };
  // An address the function computes from a frame address and a run-time
  // value may be any frame byte.  What a load returns is no such
  // computation: a frame address stored to memory has escaped.
  std::function<bool(const HighExpr &, unsigned)> ComputedFromFrame =
      [&](const HighExpr &E, unsigned Depth) -> bool {
    if (Depth > limits::kMaxFrameDisplacementDepth || frameDisplacement(E))
      return true;
    if (E.Kind == ExprKind::Load || E.Kind == ExprKind::Call)
      return false;
    bool Hit = false;
    E.forEachChildExpr([&](const ExprPtr &Child) {
      Hit = Hit || (Child && ComputedFromFrame(*Child, Depth + 1));
    });
    return Hit;
  };
  std::map<const HighStmt *, Site> Sites;
  // The sites in program order, as the walk meets them. Candidates and the
  // per-name site lists follow it: a fold changes what later candidates see,
  // so their order cannot be where the statements were allocated.
  std::vector<const HighStmt *> SiteOrder;
  std::map<uint64_t, std::vector<const HighStmt *>> Linear;
  std::map<uint64_t, uint64_t> JoinAfterTry;
  std::map<uint64_t, uint64_t> RegionParent;
  std::map<uint64_t, const HighStmt *> RegionSplit;
  std::map<uint64_t, const HighStmt *> TryForBody;
  uint64_t NextRegion = 1;
  std::function<bool(const std::vector<HighStmt> &)> RegionExits;
  RegionExits = [&](const std::vector<HighStmt> &Stmts) -> bool {
    const HighStmt *Last = nullptr;
    for (const HighStmt &S : Stmts) {
      if (Analysis.DeadStmts.count(&S) || stmtHiddenFromC(S) ||
          S.Kind == StmtKind::Nop)
        continue;
      Last = &S;
    }
    if (!Last)
      return false;
    if (Last->Kind == StmtKind::Return || Last->Kind == StmtKind::Goto)
      return true;
    if (CxxThrowPrints.count(Last))
      return true;
    if (Last->Kind == StmtKind::IfElse)
      return RegionExits(Last->Body) && RegionExits(Last->ElseBody);
    if (isTryKind(Last->Kind)) {
      if (!RegionExits(Last->Body))
        return false;
      if (Last->EHClauseBodies.empty())
        return true;
      for (const auto &ClauseBody : Last->EHClauseBodies)
        if (!RegionExits(ClauseBody))
          return false;
      return true;
    }
    const HighExpr *Call = stmtCallExpr(*Last);
    return Call && isMsvcCxxThrowCallName(Call->CallTarget);
  };
  auto catchJoinAfterTry = [&](const HighStmt &S) {
    bool HasCatch = false;
    for (size_t I = 0; I < S.EHClauseBodies.size(); ++I) {
      if (I < S.EHClauses.size() &&
          S.EHClauses[I].Kind == HighEHClauseKind::CxxCleanup)
        continue;
      HasCatch = true;
      if (!RegionExits(S.EHClauseBodies[I]))
        return false;
    }
    return HasCatch || S.EHClauseBodies.empty();
  };
  std::function<void(const std::vector<HighStmt> &, uint64_t, bool, bool)> Walk;
  Walk = [&](const std::vector<HighStmt> &Stmts, uint64_t Region, bool Cleanup,
             bool Handler) {
    auto &Seq = Linear[Region];
    for (const HighStmt &S : Stmts) {
      Site Info;
      Info.Stmt = &S;
      Info.Region = Region;
      Info.Index = Seq.size();
      Info.Cleanup = Cleanup;
      Info.Handler = Handler;
      Sites[&S] = Info;
      SiteOrder.push_back(&S);
      Seq.push_back(&S);
      if (valueForwardSplitsRegion(S.Kind)) {
        const uint64_t BodyRegion = NextRegion++;
        RegionParent[BodyRegion] = Region;
        RegionSplit[BodyRegion] = &S;
        Walk(S.Body, BodyRegion, false, Handler);
        if (isTryKind(S.Kind) && catchJoinAfterTry(S)) {
          JoinAfterTry[BodyRegion] = Region;
          TryForBody[BodyRegion] = &S;
        }
        if (!S.ElseBody.empty()) {
          const uint64_t ElseRegion = NextRegion++;
          RegionParent[ElseRegion] = Region;
          RegionSplit[ElseRegion] = &S;
          Walk(S.ElseBody, ElseRegion, false, Handler);
        }
        for (const SwitchCase &Case : S.Cases) {
          const uint64_t CaseRegion = NextRegion++;
          RegionParent[CaseRegion] = Region;
          RegionSplit[CaseRegion] = &S;
          Walk(Case.Body, CaseRegion, false, Handler);
        }
        if (!S.DefaultBody.empty()) {
          const uint64_t DefaultRegion = NextRegion++;
          RegionParent[DefaultRegion] = Region;
          RegionSplit[DefaultRegion] = &S;
          Walk(S.DefaultBody, DefaultRegion, false, Handler);
        }
        for (size_t I = 0; I < S.EHClauseBodies.size(); ++I) {
          const bool ClauseCleanup =
              I < S.EHClauses.size() &&
              S.EHClauses[I].Kind == HighEHClauseKind::CxxCleanup;
          const uint64_t ClauseRegion = NextRegion++;
          RegionParent[ClauseRegion] = Region;
          RegionSplit[ClauseRegion] = &S;
          Walk(S.EHClauseBodies[I], ClauseRegion, ClauseCleanup, true);
        }
        continue;
      }
      Walk(S.Body, Region, Cleanup, Handler);
      Walk(S.ElseBody, Region, Cleanup, Handler);
      for (const SwitchCase &Case : S.Cases)
        Walk(Case.Body, Region, Cleanup, Handler);
      Walk(S.DefaultBody, Region, Cleanup, Handler);
      for (const auto &ClauseBody : S.EHClauseBodies)
        Walk(ClauseBody, Region, Cleanup, true);
    }
  };
  Walk(Func.Body, NextRegion++, false, false);
  const bool LocalOnly = Sites.size() > limits::kMaxValueForwardSites;

  auto regionDominatedBy = [&](uint64_t Child, uint64_t Ancestor) {
    unsigned Depth = 0;
    while (
        Child &&
        Depth++ <
            ::neverd::limits::backend::
                kHighCFuncWriterHighCWriterCollectValueForwardRegionDominatedByDepthLimit) {
      if (Child == Ancestor)
        return true;
      auto It = RegionParent.find(Child);
      if (It == RegionParent.end())
        return false;
      Child = It->second;
    }
    return false;
  };

  // isForwardableValueExpr keeps a call at its own statement so that folding
  // cannot reorder it with another call or store. Returning the result from
  // the next printed statement moves nothing: `v = f(x); return v;` is
  // `return f(x);`. That return must print its value, and no label may let
  // another path reach it without making the call.
  auto callResultReturnedNext = [&](const HighStmt &Def, const Site &Info) {
    const HighExpr &Call = *Def.Val;
    if (Call.Kind != ExprKind::Call || Info.Cleanup || Info.Handler ||
        InferredVoid || !IndirectReturnName.empty() ||
        Call.IntrinsicId != Intrinsic::None ||
        Call.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        (Call.CallTarget.empty() && Call.CallAddr == 0) ||
        isNoreturnCallExpr(Call) || isMsvcCxxThrowCallName(Call.CallTarget) ||
        knownVoidCall(Call) || isVoidSelfCall(Call))
      return false;
    const auto SeqIt = Linear.find(Info.Region);
    if (SeqIt == Linear.end())
      return false;
    const std::vector<const HighStmt *> &Seq = SeqIt->second;
    for (size_t I = Info.Index + 1; I < Seq.size(); ++I) {
      const HighStmt &Next = *Seq[I];
      if (isLabelAddress(Next.Addr))
        return false;
      if (Analysis.DeadStmts.count(&Next) || stmtHiddenFromC(Next) ||
          Next.Kind == StmtKind::Block)
        continue;
      if (Next.Kind != StmtKind::Return || !Next.RetVal)
        return false;
      const HighExpr *Returned = peelIntegerViewOps(Next.RetVal.get());
      return Returned &&
             (Returned->Kind == ExprKind::Var ||
              Returned->Kind == ExprKind::Phi) &&
             varName(Returned->Var) == varName(Def.Dst->Var);
    }
    return false;
  };

  // A test of the result right after the call moves nothing either:
  // `v = f(x); if (v < 0)` is `if (f(x) < 0)`.  The condition holds no
  // other variable, whose own folding could put a read beside the call, and
  // reaches the result only through operators that print each operand once
  // and always evaluate it, so the call runs once, where it ran.
  auto callResultTestedNext = [&](const HighStmt &Def, const Site &Info) {
    // A lifted integer result can arrive as the low word of a wider
    // call. Keep that slice (and its capture conversion) in the test;
    // only look through it for the call-contract checks below.
    const auto &Value = *Def.Val;
    const auto &Dst = Def.Dst->Type;
    const bool LowWord =
        Value.Kind == ExprKind::BinOp && Value.Op == NdOp::SUBBYTES &&
        Value.Operands.size() == 2 &&
        Value.Operands[1]->Kind == ExprKind::Const &&
        !Value.Operands[1]->ConstVal && Value.Type &&
        Value.Type->Kind == NdTypeKind::Int && !Value.Type->IsEnum && Dst &&
        Dst->Kind == NdTypeKind::Int && !Dst->IsEnum &&
        Dst->Size == Value.Type->Size && Value.Operands[0]->Type &&
        Value.Operands[0]->Type->Kind == NdTypeKind::Int &&
        Value.Operands[0]->Type->Size > Dst->Size &&
        !isSourceBooleanType(Dst) && Value.IntrinsicId == Intrinsic::None &&
        Value.IntrinsicOutputs.empty() &&
        Value.MemoryOrdering == NdMemoryOrdering::None &&
        Value.MemoryAddressSpace == NdMemoryAddressSpace::Default;
    const auto &Call = LowWord ? *Value.Operands[0] : Value;
    if (Call.Kind != ExprKind::Call || Info.Cleanup || Info.Handler ||
        Def.Dst->Var.Kind == MedVar::Stack ||
        Call.IntrinsicId != Intrinsic::None || !Call.IntrinsicOutputs.empty() ||
        Call.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        (Call.CallTarget.empty() && Call.CallAddr == 0) ||
        isNoreturnCallExpr(Call) || isMsvcCxxThrowCallName(Call.CallTarget) ||
        knownVoidCall(Call) || isVoidSelfCall(Call))
      return false;
    const auto SeqIt = Linear.find(Info.Region);
    if (SeqIt == Linear.end())
      return false;
    const std::vector<const HighStmt *> &Seq = SeqIt->second;
    const std::string Name = varName(Def.Dst->Var);
    for (size_t I = Info.Index + 1; I < Seq.size(); ++I) {
      const HighStmt &Next = *Seq[I];
      if (isLabelAddress(Next.Addr) || (LocalOnly && I != Info.Index + 1))
        return false;
      if (Analysis.DeadStmts.count(&Next) || stmtHiddenFromC(Next) ||
          Next.Kind == StmtKind::Block)
        continue;
      if ((Next.Kind != StmtKind::If && Next.Kind != StmtKind::IfElse) ||
          !Next.Cond)
        return false;
      if (LocalOnly) {
        const bool NeedsTest = llvm::any_of(Next.Body, [&](const HighStmt &S) {
          return S.Kind == StmtKind::Return && !Analysis.DeadStmts.count(&S) &&
                 !stmtHiddenFromC(S);
        });
        if (!NeedsTest || Func.CxxContinuationTargets.count(Next.Addr))
          return false;
      }
      unsigned Reads = 0;
      std::function<bool(const HighExpr &)> Plain = [&](const HighExpr &E) {
        if (E.Kind == ExprKind::Const)
          return true;
        if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
          ++Reads;
          return varName(E.Var) == Name;
        }
        const bool Once =
            (E.Kind == ExprKind::Cast || E.Kind == ExprKind::BitCast) ||
            (E.Kind == ExprKind::UnaryOp &&
             (E.Op == NdOp::INT_ZEXT || E.Op == NdOp::INT_SEXT ||
              E.Op == NdOp::BOOL_NOT)) ||
            (E.Kind == ExprKind::BinOp &&
             (E.Op == NdOp::INT_EQUAL || E.Op == NdOp::INT_NOTEQUAL ||
              E.Op == NdOp::INT_LESS || E.Op == NdOp::INT_LESSEQUAL ||
              E.Op == NdOp::INT_SLESS || E.Op == NdOp::INT_SLESSEQUAL ||
              E.Op == NdOp::INT_AND || E.Op == NdOp::SUBBYTES));
        if (!Once || E.IntrinsicId != Intrinsic::None ||
            !E.IntrinsicOutputs.empty() || E.IndirectTarget)
          return false;
        if (E.Kind == ExprKind::BinOp && E.Op == NdOp::SUBBYTES &&
            (E.Operands.size() != 2 || !E.Operands[1] ||
             E.Operands[1]->Kind != ExprKind::Const ||
             E.Operands[1]->ConstVal != 0))
          return false;
        return llvm::all_of(E.Operands, [&](const ExprPtr &Operand) {
          return Operand && Plain(*Operand);
        });
      };
      return Plain(*Next.Cond) && Reads == 1;
    }
    return false;
  };

  struct Candidate {
    const HighStmt *Stmt = nullptr;
    std::string Name;
    uint64_t Region = 0;
    size_t Index = 0;
    bool PureLoad = false;
    bool Cleanup = false;
  };
  std::vector<Candidate> Candidates;
  std::set<const HighStmt *> CandidateStmts;
  for (const HighStmt *Stmt : SiteOrder) {
    const Site &Info = Sites.at(Stmt);
    (void)Info;
    if (Analysis.DeadStmts.count(Stmt) || stmtHiddenFromC(*Stmt))
      continue;
    if (Stmt->Kind != StmtKind::Assign || !Stmt->Dst || !Stmt->Val)
      continue;
    if (Stmt->Dst->Kind != ExprKind::Var)
      continue;
    if (Stmt->Dst->Var.Kind == MedVar::Param)
      continue;
    if (Stmt->Dst->Var.Kind == MedVar::Stack) {
      const int64_t Off = Stmt->Dst->Var.StackOff;
      // A named source local is part of the useful C projection. Keep its
      // assignment and declaration instead of folding it into the return.
      if (const auto *Debug = functionDebugContext(Func))
        if (auto Var = Debug->resolveFrameVariable(Func.Entry, Off);
            Var && !Var->Name.empty())
          continue;
      const std::string Generated = frameSlotName(Off);
      bool SourceNamed = false;
      for (const HighLocal &Local : Func.Locals)
        if (Local.StackOff == Off && !Local.Name.empty() &&
            Local.Name != Generated) {
          SourceNamed = true;
          break;
        }
      if (SourceNamed)
        continue;
    }
    if (Stmt->IsPhiCopy || Stmt->KeepsName ||
        (Stmt->Dst->Var.Kind == MedVar::Temp &&
         LoopIndexNames.count({Stmt->Dst->Var.Id, Stmt->Dst->Var.SSAVer})))
      continue;
    if (LocalOnly) {
      // Large functions keep the bounded case of a direct call followed by
      // its test. Use the existing same-region and effect checks below.
      const auto &Value = *Stmt->Val;
      const auto &Type = Stmt->Dst->Type;
      if (Value.Kind != ExprKind::Call || Value.IsIndirectCall || !Type ||
          Type->Kind != NdTypeKind::Int || Type->IsEnum ||
          !equalSourceTypes(Type, Value.Type))
        continue;
      if (const auto Return = knownCallReturnType(Value);
          Return && !equalSourceTypes(Type, Return))
        continue;
    }
    const bool SavedEH = InEHClauseBody;
    if (Info.Handler)
      InEHClauseBody = true;
    const bool Fwdable =
        (!LocalOnly &&
         (isForwardableValueExpr(*Stmt->Val) || isTypedIndexLoad(*Stmt->Val) ||
          callResultReturnedNext(*Stmt, Info))) ||
        callResultTestedNext(*Stmt, Info);
    const HighExpr *Src = peelIntegerViewOps(Stmt->Val.get());
    const bool LosesFieldNarrowing =
        Src && !fieldProjectionDoesNotNarrow(Stmt->Val.get(), Src) &&
        (Src->Kind == ExprKind::Load ||
         ((Src->Kind == ExprKind::Var || Src->Kind == ExprKind::Phi) &&
          FieldForwardTypes.count(varName(Src->Var))));
    const bool NamedSlotLoad = Src && Src->Kind == ExprKind::Load &&
                               !Src->Operands.empty() && Src->Operands[0] &&
                               namedFrameSlot(*Src->Operands[0]);
    InEHClauseBody = SavedEH;
    if (Analysis.OmittedCallResults.count(Stmt) || !Fwdable ||
        LosesFieldNarrowing)
      continue;
    if (Info.Cleanup) {
      if (!Src || (Src->Kind != ExprKind::Var && Src->Kind != ExprKind::Phi &&
                   Src->Kind != ExprKind::Addr && !NamedSlotLoad))
        continue;
    }
    const std::string Name = varName(Stmt->Dst->Var);
    if (Name.empty() || FieldForward.count(Name) || CopyForward.count(Name) ||
        JoinPhiNames.count(Name) || isReservedParamDisplayName(Name) ||
        isAddressTakenSlot(Name) ||
        containsName(*Stmt->Val, Name, containsName))
      continue;
    // Store forwarding has already rendered these uses into cached text.
    // Hiding a definition here cannot rewrite the name inside that text, even
    // when the remaining HighIR contains only one ordinary use of it.
    if (llvm::any_of(Analysis.StoreFwdDeps, [&](const auto &Entry) {
          return Entry.second.count(Name) != 0;
        }))
      continue;
    Candidate C;
    C.Stmt = Stmt;
    C.Name = Name;
    C.Region = Info.Region;
    C.Index = Info.Index;
    C.PureLoad = Stmt->Val->Kind == ExprKind::Load;
    C.Cleanup = Info.Cleanup;
    Candidates.push_back(C);
    CandidateStmts.insert(Stmt);
  }

  if (Candidates.empty())
    return;
  // The candidate defining each name, whose value a fold may bring along.
  std::map<std::string, const HighStmt *> CandidateDefs;
  for (const Candidate &C : Candidates)
    CandidateDefs.emplace(C.Name, C.Stmt);
  // Which sites define each name, which name it, and how often each site
  // reads it, in site order: a candidate then looks only at the sites that
  // name it rather than rescanning every site.  A read in an assignment's
  // destination is counted apart, since it is skipped for the name the
  // destination writes.
  struct SiteNames {
    std::unordered_map<std::string, unsigned> Reads, DestReads;
    std::vector<std::string> ConditionalReads;
    std::string DestName;
  };
  std::unordered_map<const HighStmt *, SiteNames> NamesAt;
  std::unordered_map<std::string, std::vector<const HighStmt *>> DefsOf;
  std::unordered_map<std::string, std::vector<const HighStmt *>> SitesNaming;
  std::set<std::string> IntrinsicOutputs;
  std::function<void(const HighExpr &,
                     std::unordered_map<std::string, unsigned> &,
                     std::vector<std::string> &, bool)>
      CountReads = [&](const HighExpr &E,
                       std::unordered_map<std::string, unsigned> &Into,
                       std::vector<std::string> &ConditionalReads,
                       bool Conditional) {
        // A call's reads stop at its debug argument limit.
        if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
          std::string Name = varName(E.Var);
          ++Into[Name];
          if (Conditional)
            ConditionalReads.push_back(std::move(Name));
        }
        if (E.Kind == ExprKind::Call) {
          if (LocalOnly)
            for (const MedVar &Output : E.IntrinsicOutputs)
              IntrinsicOutputs.insert(varName(Output));
          const size_t Limit = debugCallArgLimit(E);
          for (size_t I = 0; I < E.Operands.size() && I < Limit; ++I)
            if (E.Operands[I])
              CountReads(*E.Operands[I], Into, ConditionalReads, Conditional);
          if (E.IndirectTarget)
            CountReads(*E.IndirectTarget, Into, ConditionalReads, Conditional);
          return;
        }
        for (size_t I = 0; I < E.Operands.size(); ++I)
          if (const ExprPtr &Op = E.Operands[I])
            CountReads(*Op, Into, ConditionalReads,
                       Conditional || highOperandMayBeSkipped(E, I));
      };
  for (const HighStmt *Stmt : SiteOrder) {
    SiteNames Names;
    const bool Assign = Stmt->Kind == StmtKind::Assign && Stmt->Dst;
    if (Assign)
      Names.DestName = varName(Stmt->Dst->Var);
    forEachExprAndFilter(*Stmt, [&](const ExprPtr &E) {
      if (E)
        CountReads(*E, Assign && E == Stmt->Dst ? Names.DestReads : Names.Reads,
                   Names.ConditionalReads, false);
    });
    std::set<std::string> Named;
    for (const auto &Entry : Names.Reads)
      Named.insert(Entry.first);
    for (const auto &Entry : Names.DestReads)
      Named.insert(Entry.first);
    if (Assign && (Stmt->Dst->Kind == ExprKind::Var ||
                   Stmt->Dst->Kind == ExprKind::Phi)) {
      DefsOf[Names.DestName].push_back(Stmt);
      Named.insert(Names.DestName);
    }
    if (Named.empty())
      continue;
    NamesAt.emplace(Stmt, std::move(Names));
    for (const std::string &Name : Named)
      SitesNaming[Name].push_back(Stmt);
  }
  static const std::vector<const HighStmt *> NoSites;
  auto sitesIn =
      [](const auto &Index,
         const std::string &Name) -> const std::vector<const HighStmt *> & {
    const auto It = Index.find(Name);
    return It == Index.end() ? NoSites : It->second;
  };
  auto scalarSourceRedefined = [&](const Candidate &C) {
    if (!C.Stmt->Val)
      return true;
    const HighExpr *Src = peelIntegerViewOps(C.Stmt->Val.get());
    if (!Src || (Src->Kind != ExprKind::Var && Src->Kind != ExprKind::Phi))
      return true;
    const std::string SrcName = varName(Src->Var);
    for (const HighStmt *DefStmt : sitesIn(DefsOf, SrcName)) {
      if (DefStmt == C.Stmt)
        continue;
      const Site &DefInfo = Sites.at(DefStmt);
      if (DefInfo.Region == C.Region && DefInfo.Index < C.Index)
        continue;
      if (DefInfo.Region != C.Region &&
          regionDominatedBy(C.Region, DefInfo.Region))
        continue;
      return true;
    }
    return false;
  };

  // The same captured name can be defined at multiple exits. Each exit
  // must return its own fresh read of exactly the same named slot. No
  // snapshot moves across a write, a label or a join.
  const auto SlotAtEveryReturn = [&](const Candidate &C) {
    const auto &Defs = sitesIn(DefsOf, C.Name);
    const auto &Naming = sitesIn(SitesNaming, C.Name);
    if (!C.PureLoad || C.Stmt != Defs.front() ||
        Naming.size() != 2 * Defs.size() || IntrinsicOutputs.count(C.Name) ||
        InferredVoid || FrameAddressEscapes || !FuncReturnType ||
        FuncReturnType->Kind != NdTypeKind::Int || FuncReturnType->IsEnum ||
        isSourceBooleanType(FuncReturnType))
      return false;
    const auto Word = [&](const TypeRef &T) {
      return T && T->Kind == NdTypeKind::Int && !T->IsEnum &&
             !isSourceBooleanType(T) && T->Size == FuncReturnType->Size;
    };
    const auto &Load = *C.Stmt->Val;
    if (Load.Operands.size() != 1 || !Load.Operands[0] ||
        !frameDisplacement(*Load.Operands[0]))
      return false;
    const auto Slot = namedFrameSlot(*Load.Operands[0]);
    if (!Slot || slotChangesUnseen(*Slot))
      return false;
    if (auto T = statedVariableTypeNamed(*Slot); T && !Word(T))
      return false;
    for (auto [I, Def] : llvm::enumerate(Defs)) {
      if (Naming[2 * I] != Def || !CandidateStmts.count(Def) ||
          !Word(Def->Dst->Type) || !Word(Def->Val->Type) ||
          Def->Dst->Kind != ExprKind::Var ||
          Def->Dst->Var.Size != FuncReturnType->Size ||
          Def->Val->Kind != ExprKind::Load || Def->Val->SourceObservedLoad ||
          Def->Val->MemoryOrdering != NdMemoryOrdering::None ||
          Def->Val->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !Load.structuralEq(*Def->Val) || isLabelAddress(Def->Addr) ||
          (Def->Dst->Var.Kind != MedVar::Temp &&
           Def->Dst->Var.Kind != MedVar::Reg))
        return false;
      const auto *Ret = Naming[2 * I + 1];
      const auto &Start = Sites.at(Def), &End = Sites.at(Ret);
      if (Ret->Kind != StmtKind::Return || !Ret->RetVal ||
          !Word(Ret->RetVal->Type) || Ret->RetVal->Kind != ExprKind::Var ||
          Ret->RetVal->Var.Size != Def->Dst->Var.Size ||
          highSourceLocalIdentity(Ret->RetVal->Var) !=
              highSourceLocalIdentity(Def->Dst->Var) ||
          Start.Region != End.Region || Start.Index >= End.Index ||
          Start.Cleanup || Start.Handler || End.Cleanup || End.Handler ||
          !Ret->CxxContinuationReturnTargets.empty() || stmtHiddenFromC(*Ret) ||
          isLabelAddress(Ret->Addr))
        return false;
      const auto &Seq = Linear.at(Start.Region);
      for (size_t J = Start.Index + 1; J < End.Index; ++J) {
        const auto *S = Seq[J];
        if ((S->Kind != StmtKind::Nop && S->Kind != StmtKind::Block) ||
            !stmtHiddenFromC(*S) || isLabelAddress(S->Addr))
          return false;
      }
    }
    return true;
  };
  // Candidates already settled; one refused stays a statement of its own.
  std::set<std::string> Decided;
  for (const Candidate &C : Candidates) {
    Decided.insert(C.Name);
    if (LocalOnly) {
      const auto &Naming = sitesIn(SitesNaming, C.Name);
      if (Naming.size() != 2 || Naming.front() != C.Stmt ||
          sitesIn(DefsOf, C.Name).size() != 1 || IntrinsicOutputs.count(C.Name))
        continue;
      const Site &Use = Sites.at(Naming.back());
      if (Use.Region != C.Region || Use.Index != C.Index + 1)
        continue;
    }
    unsigned Uses = 0;
    bool Redefined = false;
    bool OtherRegion = false;
    const HighStmt *UseStmt = nullptr;
    auto valIsReloadable = [&](const HighExpr &E) {
      if (isReloadableLoad(E))
        return true;
      const HighExpr *Cur = peelIntegerViewOps(&E);
      if (!Cur || (Cur->Kind != ExprKind::Var && Cur->Kind != ExprKind::Phi))
        return false;
      const std::string Src = varName(Cur->Var);
      for (const HighStmt *Stmt : sitesIn(DefsOf, Src))
        if (Stmt->Val && isReloadableLoad(*Stmt->Val))
          return true;
      return false;
    };
    const bool ReloadableLoad = C.Stmt->Val && valIsReloadable(*C.Stmt->Val);
    std::vector<const HighStmt *> UseStmts;
    std::set<uint64_t> DefiningRegions;
    for (const HighStmt *Stmt : sitesIn(DefsOf, C.Name))
      if (Stmt != C.Stmt)
        DefiningRegions.insert(Sites.at(Stmt).Region);
    if (!DefiningRegions.empty()) {
      if (SlotAtEveryReturn(C)) {
        ValueForward[C.Name] = C.Stmt->Val.get();
        AmbiguousFrameAliases.erase(C.Name);
      }
      continue;
    }
    // A site that neither reads nor writes the name changes nothing below.
    for (const HighStmt *Stmt : sitesIn(SitesNaming, C.Name)) {
      const Site &Info = Sites.at(Stmt);
      if (Stmt == C.Stmt || Analysis.DeadStmts.count(Stmt))
        continue;
      if (stmtHiddenFromC(*Stmt)) {
        // A dest already forwarded in this pass still consumes its source
        // (`t99 = (i32)v117` then Format(t99)). Skipping it drops Uses to 0
        // when pointer order forwards the widening first.
        const bool ForwardedDest = Stmt->Kind == StmtKind::Assign &&
                                   Stmt->Dst &&
                                   (Stmt->Dst->Kind == ExprKind::Var ||
                                    Stmt->Dst->Kind == ExprKind::Phi) &&
                                   ValueForward.count(varName(Stmt->Dst->Var));
        if (!ForwardedDest)
          continue;
      }
      if (Info.Region != C.Region && DefiningRegions.count(Info.Region))
        continue;
      if (Stmt->Kind == StmtKind::Assign && Stmt->Dst &&
          (Stmt->Dst->Kind == ExprKind::Var ||
           Stmt->Dst->Kind == ExprKind::Phi) &&
          varName(Stmt->Dst->Var) == C.Name) {
        Redefined = true;
        continue;
      }
      const SiteNames &Names = NamesAt.at(Stmt);
      const auto ReadsOf = [&](const auto &Reads) {
        const auto It = Reads.find(C.Name);
        return It == Reads.end() ? 0u : It->second;
      };
      const unsigned Local =
          ReadsOf(Names.Reads) +
          (Names.DestName == C.Name ? 0u : ReadsOf(Names.DestReads));
      if (!Local)
        continue;
      Uses += Local;
      UseStmts.push_back(Stmt);
      const bool JoinUse = !Info.Cleanup && C.PureLoad &&
                           JoinAfterTry.count(C.Region) &&
                           JoinAfterTry[C.Region] == Info.Region;
      const bool NestedScalarView =
          !Info.Cleanup && C.Stmt->Val && isIntegerViewOfScalar(*C.Stmt->Val) &&
          regionDominatedBy(Info.Region, C.Region) && !scalarSourceRedefined(C);
      const bool NestedReloadableLoad =
          ReloadableLoad && !Info.Cleanup &&
          regionDominatedBy(Info.Region, C.Region);
      const bool SameCleanupRegion =
          C.Cleanup && Info.Cleanup && Info.Region == C.Region;
      if (Info.Cleanup && !SameCleanupRegion)
        OtherRegion = true;
      else if (Info.Region != C.Region && !JoinUse && !NestedScalarView &&
               !NestedReloadableLoad)
        OtherRegion = true;
      else
        UseStmt = Stmt;
    }
    if (Redefined || OtherRegion || !UseStmt || Uses == 0)
      continue;
    if (!ReloadableLoad && Uses != 1)
      continue;
    const auto UseIt = Sites.find(UseStmt);
    if (UseIt == Sites.end())
      continue;
    if (UseIt->second.Region == C.Region) {
      if (UseIt->second.Index <= C.Index)
        continue;
    } else if (C.Stmt->Val && isIntegerViewOfScalar(*C.Stmt->Val) &&
               regionDominatedBy(UseIt->second.Region, C.Region)) {
    } else if (ReloadableLoad &&
               regionDominatedBy(UseIt->second.Region, C.Region)) {
    } else {
      const auto TryIt = TryForBody.find(C.Region);
      const auto TrySite =
          TryIt == TryForBody.end() ? Sites.end() : Sites.find(TryIt->second);
      if (TrySite == Sites.end() ||
          UseIt->second.Index <= TrySite->second.Index)
        continue;
    }
    // A folded value is evaluated again at its use.  Nothing that runs
    // between the definition and a use may assign a variable it reads,
    // including through other candidates folded into it, nor, for a load,
    // write the memory it reads.  Candidate statements count: one that is
    // not folded stays and may reassign a merged name.  What runs first at a
    // use: the statements of C's region up to the one holding it, then,
    // inside each compound statement on the way down, its controlling
    // expression and the statements before the use; a loop on the way runs
    // its whole body between two evaluations.  In the use statement itself
    // no other side effect may be unsequenced with a load: one top-level
    // call holding the use is fine.  A use right after the try whose body
    // defines the value (every catch leaves) sees the rest of that body and
    // the statements between.
    {
      std::set<std::string> Reads;
      bool ReadsMemory = false;
      bool EffectfulLoadAddress = false;
      auto ExprWrites = [&](const HighExpr &E, const auto &Self) -> bool {
        if (E.Kind == ExprKind::Call || E.Kind == ExprKind::Store ||
            E.MemoryOrdering != NdMemoryOrdering::None)
          return true;
        bool Hit = false;
        E.forEachChildExpr(
            [&](const ExprPtr &Child) { Hit = Hit || Self(*Child, Self); });
        return Hit;
      };
      std::function<void(const HighExpr &, unsigned)> Collect = [&](const HighExpr
                                                                        &E,
                                                                    unsigned
                                                                        Depth) {
        if (Depth >
            ::neverd::limits::backend::
                kHighCFuncWriterHighCWriterCollectValueForwardCollectDepthLimit) {
          ReadsMemory = true;
          EffectfulLoadAddress = true;
          return;
        }
        if (E.Kind == ExprKind::Load)
          E.forEachChildExpr([&](const ExprPtr &Address) {
            EffectfulLoadAddress |= ExprWrites(*Address, ExprWrites);
          });
        if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
          const std::string Read = varName(E.Var);
          if (!Reads.insert(Read).second)
            return;
          if (auto It = ValueForward.find(Read);
              It != ValueForward.end() && It->second)
            Collect(*It->second, Depth + 1);
          if (auto It = CandidateDefs.find(Read);
              It != CandidateDefs.end() && It->second->Val)
            Collect(*It->second->Val, Depth + 1);
        }
        if (E.Kind == ExprKind::Load || E.Kind == ExprKind::Call ||
            E.Kind == ExprKind::Store)
          ReadsMemory = true;
        E.forEachChildExpr(
            [&](const ExprPtr &Child) { Collect(*Child, Depth + 1); });
      };
      Collect(*C.Stmt->Val, 0);
      // A snapshot cannot replay calls, stores or ordered loads embedded in
      // its address, even when no statement between the definition and use
      // changes memory. This also checks loads reached through candidates.
      if (EffectfulLoadAddress)
        continue;
      // A folded atomic read-modify-write or call runs at its use, also one
      // folded into this value first: no other memory access may run
      // between, or sit unsequenced beside it in the use, including one
      // another fold brings there.
      std::set<std::string> WriteSeen{C.Name};
      std::function<bool(const HighExpr &, unsigned)> FoldWrites =
          [&](const HighExpr &E, unsigned Depth) -> bool {
        if (Depth >
                ::neverd::limits::backend::
                    kHighCFuncWriterHighCWriterCollectValueForwardFoldWritesDepthLimit ||
            E.Kind == ExprKind::Call || E.Kind == ExprKind::Store ||
            E.MemoryOrdering != NdMemoryOrdering::None)
          return true;
        if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
            WriteSeen.insert(varName(E.Var)).second) {
          const std::string Read = varName(E.Var);
          if (auto It = ValueForward.find(Read);
              It != ValueForward.end() && It->second &&
              FoldWrites(*It->second, Depth + 1))
            return true;
          if (auto It = CandidateDefs.find(Read);
              !Decided.count(Read) && It != CandidateDefs.end() &&
              It->second->Val && FoldWrites(*It->second->Val, Depth + 1))
            return true;
        }
        bool Hit = false;
        E.forEachChildExpr([&](const ExprPtr &Child) {
          Hit = Hit || FoldWrites(*Child, Depth + 1);
        });
        return Hit;
      };
      const bool WritesMemory = FoldWrites(*C.Stmt->Val, 0);
      std::set<std::string> AccessSeen{C.Name};
      std::function<bool(const HighExpr &, unsigned)> AccessesMemory =
          [&](const HighExpr &E, unsigned Depth) -> bool {
        if (Depth >
                ::neverd::limits::backend::
                    kHighCFuncWriterHighCWriterCollectValueForwardAccessesMemoryDepthLimit ||
            E.Kind == ExprKind::Load || E.Kind == ExprKind::Call ||
            E.Kind == ExprKind::Store ||
            E.MemoryOrdering != NdMemoryOrdering::None)
          return true;
        if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
            AccessSeen.insert(varName(E.Var)).second) {
          const std::string Read = varName(E.Var);
          if (auto It = ValueForward.find(Read);
              It != ValueForward.end() && It->second &&
              AccessesMemory(*It->second, Depth + 1))
            return true;
          if (auto It = CandidateDefs.find(Read);
              It != CandidateDefs.end() && It->second->Val &&
              AccessesMemory(*It->second->Val, Depth + 1))
            return true;
        }
        bool Hit = false;
        E.forEachChildExpr([&](const ExprPtr &Child) {
          Hit = Hit || AccessesMemory(*Child, Depth + 1);
        });
        return Hit;
      };
      auto StmtAccessesMemory = [&](const HighStmt &S) {
        bool Hit = false;
        forEachExprAndFilter(S, [&](const ExprPtr &E) {
          Hit = Hit || (E && AccessesMemory(*E, 0));
        });
        return Hit;
      };
      const HighExpr *Load = peelIntegerViewOps(C.Stmt->Val.get());
      if (!Load || Load->Kind != ExprKind::Load || Load->Operands.empty() ||
          !Load->Operands[0])
        Load = nullptr;
      const std::optional<int64_t> Slot =
          Load ? frameDisplacement(*Load->Operands[0]) : std::nullopt;
      const std::optional<std::string> SlotName =
          Load ? namedFrameSlot(*Load->Operands[0]) : std::nullopt;
      // Forwarding must not turn an earlier observation into a conditional
      // one. A read at a fixed frame displacement observes nothing beyond the
      // function's own frame, and materialized frame locals use their own
      // alias and lifetime rules, so such a read may still be skipped.
      if (ReadsMemory && !Slot &&
          (llvm::any_of(UseStmts,
                        [&](const HighStmt *S) {
                          return llvm::is_contained(
                              NamesAt.at(S).ConditionalReads, C.Name);
                        }) ||
           llvm::all_of(UseStmts, [&](const HighStmt *S) {
             const auto Region = Sites.at(S).Region;
             return Region != C.Region && regionDominatedBy(Region, C.Region);
           })))
        continue;
      // Memory reached otherwise than through this one named slot, which
      // any slot is once a frame address escapes.
      const bool Escapes =
          ReadsMemory &&
          (!Load || !Slot || !SlotName || FrameAddressEscapes ||
           slotChangesUnseen(*SlotName) || Load != C.Stmt->Val.get());
      const int64_t Width = Load && Load->Type ? Load->Type->Size : 8;
      auto Overlaps = [&](int64_t Disp, int64_t Size) {
        return Disp < *Slot + Width && *Slot < Disp + Size;
      };
      std::function<bool(const HighStmt &)> Changes =
          [&](const HighStmt &S) -> bool {
        if (Analysis.DeadStmts.count(&S))
          return false;
        if (WritesMemory &&
            (S.Kind == StmtKind::Store || StmtAccessesMemory(S)))
          return true;
        if (S.Kind == StmtKind::Assign && S.Dst &&
            (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
            Reads.count(varName(S.Dst->Var)))
          return true;
        if (ReadsMemory) {
          const HighExpr *WriteAddr = nullptr;
          TypeRef WriteType;
          if (S.Kind == StmtKind::Store && S.StoreAddr) {
            WriteAddr = S.StoreAddr.get();
            WriteType = S.StoreVal ? S.StoreVal->Type : nullptr;
          } else if (S.Kind == StmtKind::Assign && S.Dst &&
                     S.Dst->Kind == ExprKind::Load &&
                     !S.Dst->Operands.empty() && S.Dst->Operands[0]) {
            // A load used as an assignment destination writes its memory.
            WriteAddr = S.Dst->Operands[0].get();
            WriteType = S.Dst->Type;
          }
          if (WriteAddr) {
            const auto Disp = frameDisplacement(*WriteAddr);
            const int64_t Size = WriteType ? WriteType->Size : 8;
            if (Escapes ? !Disp || !Slot || Overlaps(*Disp, Size)
                : Disp  ? Overlaps(*Disp, Size)
                        : ComputedFromFrame(*WriteAddr, 0))
              return true;
          }
          if (S.Kind == StmtKind::Assign && S.Dst &&
              S.Dst->Kind == ExprKind::Var &&
              S.Dst->Var.Kind == MedVar::Stack &&
              (!Slot || Overlaps(S.Dst->Var.StackOff, S.Dst->Var.Size)))
            return true;
        }
        bool Hit = false;
        forEachExprAndFilter(S, [&](const ExprPtr &E) {
          if (!E)
            return;
          Hit = Hit || (Escapes && ExprWrites(*E, ExprWrites));
          if (E->Kind == ExprKind::Call)
            for (const MedVar &Output : E->IntrinsicOutputs)
              Hit = Hit || Reads.count(varName(Output)) != 0;
        });
        if (Hit)
          return true;
        for (const auto *Child : {&S.Body, &S.ElseBody, &S.DefaultBody})
          for (const HighStmt &Inner : *Child)
            if (Changes(Inner))
              return true;
        for (const SwitchCase &Case : S.Cases)
          for (const HighStmt &Inner : Case.Body)
            if (Changes(Inner))
              return true;
        for (const std::vector<HighStmt> &Clause : S.EHClauseBodies)
          for (const HighStmt &Inner : Clause)
            if (Changes(Inner))
              return true;
        return false;
      };
      bool Changed = false;
      const auto SeqIt = Linear.find(C.Region);
      if (SeqIt == Linear.end())
        continue;
      const auto &Seq = SeqIt->second;
      auto ChangesBefore = [&](uint64_t Region, size_t Index) {
        const auto RegionSeq = Linear.find(Region);
        if (RegionSeq == Linear.end())
          return true;
        for (size_t I = 0; I < Index && I < RegionSeq->second.size(); ++I)
          if (RegionSeq->second[I] && Changes(*RegionSeq->second[I]))
            return true;
        return false;
      };
      size_t Gate = C.Index;
      for (const HighStmt *US : UseStmts) {
        const auto UIt = Sites.find(US);
        if (UIt == Sites.end()) {
          Changed = true;
          break;
        }
        if (ReadsMemory) {
          const HighExpr *Top = US->CallExpr ? US->CallExpr.get()
                                : US->Kind == StmtKind::Return
                                    ? US->RetVal.get()
                                    : US->Val.get();
          bool OtherEffect = false;
          forEachExprAndFilter(*US, [&](const ExprPtr &E) {
            if (!E)
              return;
            if (E.get() == Top && E->Kind == ExprKind::Call) {
              E->forEachChildExpr([&](const ExprPtr &Arg) {
                OtherEffect = OtherEffect || ExprWrites(*Arg, ExprWrites);
              });
              return;
            }
            OtherEffect = OtherEffect || ExprWrites(*E, ExprWrites);
          });
          Changed = Changed || (OtherEffect && Escapes) ||
                    (OtherEffect && US->Kind == StmtKind::Store);
        }
        if (WritesMemory)
          Changed = Changed || StmtAccessesMemory(*US);
        if (const auto Join = JoinAfterTry.find(C.Region);
            Join != JoinAfterTry.end() && Join->second == UIt->second.Region) {
          const auto TryIt = TryForBody.find(C.Region);
          const auto TrySite = TryIt == TryForBody.end()
                                   ? Sites.end()
                                   : Sites.find(TryIt->second);
          const auto JoinSeq = Linear.find(UIt->second.Region);
          if (TrySite == Sites.end() || JoinSeq == Linear.end()) {
            Changed = true;
            break;
          }
          for (size_t I = C.Index + 1; !Changed && I < Seq.size(); ++I)
            Changed = Seq[I] && Changes(*Seq[I]);
          for (size_t I = TrySite->second.Index + 1;
               !Changed && I < UIt->second.Index && I < JoinSeq->second.size();
               ++I)
            Changed = JoinSeq->second[I] && Changes(*JoinSeq->second[I]);
          continue;
        }
        uint64_t Region = UIt->second.Region;
        size_t Index = UIt->second.Index;
        for (unsigned Depth = 0; !Changed && Region != C.Region; ++Depth) {
          const auto Parent = RegionParent.find(Region);
          const auto Split = RegionSplit.find(Region);
          if (Depth >=
                  ::neverd::limits::backend::
                      kHighCFuncWriterHighCWriterCollectValueForwardDepthLimit ||
              Parent == RegionParent.end() || Split == RegionSplit.end() ||
              !Split->second) {
            Changed = true;
            break;
          }
          const HighStmt &Holder = *Split->second;
          const auto HIt = Sites.find(&Holder);
          if (HIt == Sites.end()) {
            Changed = true;
            break;
          }
          if (Holder.Kind == StmtKind::While ||
              Holder.Kind == StmtKind::DoWhile ||
              Holder.Kind == StmtKind::For) {
            Changed = Changes(Holder);
          } else {
            Changed = ChangesBefore(Region, Index);
            forEachExprAndFilter(Holder, [&](const ExprPtr &E) {
              Changed = Changed || (E && Escapes && ExprWrites(*E, ExprWrites));
            });
          }
          Region = Parent->second;
          Index = HIt->second.Index;
        }
        if (Region != C.Region) {
          Changed = true;
          break;
        }
        Gate = std::max(Gate, Index);
      }
      for (size_t I = C.Index + 1; !Changed && I < Gate && I < Seq.size(); ++I)
        Changed = Seq[I] && Changes(*Seq[I]);
      if (Changed)
        continue;
    }
    auto stmtWrites = [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Store)
        return true;
      bool HasCall = S.CallExpr != nullptr;
      forEachExprAndFilter(S, [&](const ExprPtr &E) {
        if (E && E->Kind == ExprKind::Call)
          HasCall = true;
      });
      return HasCall;
    };
    if (ReloadableLoad && (Uses != 1 || UseIt->second.Region != C.Region)) {
      const auto SeqIt = Linear.find(C.Region);
      if (SeqIt == Linear.end())
        continue;
      const auto &Seq = SeqIt->second;
      size_t LastGate = C.Index;
      std::set<const HighStmt *> ParentUses;
      for (const HighStmt *US : UseStmts) {
        const auto UIt = Sites.find(US);
        if (UIt == Sites.end())
          continue;
        if (UIt->second.Region == C.Region) {
          LastGate = std::max(LastGate, UIt->second.Index);
          ParentUses.insert(US);
          continue;
        }
        uint64_t Child = UIt->second.Region;
        for (unsigned Depth = 0;
             Child &&
             Depth <
                 ::neverd::limits::backend::
                     kHighCFuncWriterHighCWriterCollectValueForwardDepthLimit;
             ++Depth) {
          auto Pit = RegionParent.find(Child);
          if (Pit == RegionParent.end())
            break;
          if (Pit->second == C.Region) {
            auto Sit = RegionSplit.find(Child);
            if (Sit != RegionSplit.end() && Sit->second) {
              auto SplitIt = Sites.find(Sit->second);
              if (SplitIt != Sites.end()) {
                LastGate = std::max(LastGate, SplitIt->second.Index);
                ParentUses.insert(Sit->second);
              }
            }
            break;
          }
          Child = Pit->second;
        }
      }
      bool Effect = false;
      for (size_t I = C.Index + 1; I <= LastGate && I < Seq.size(); ++I) {
        const HighStmt *Mid = Seq[I];
        if (!Mid || Analysis.DeadStmts.count(Mid) || stmtHiddenFromC(*Mid) ||
            CandidateStmts.count(Mid) || Mid->Kind == StmtKind::Nop ||
            Mid->Kind == StmtKind::Block)
          continue;
        if (ParentUses.count(Mid)) {
          if (stmtWrites(*Mid)) {
            for (const HighStmt *US : UseStmts) {
              const auto UIt = Sites.find(US);
              if (UIt != Sites.end() && UIt->second.Region != C.Region &&
                  regionDominatedBy(UIt->second.Region, C.Region)) {
                Effect = true;
                break;
              }
            }
          }
          if (Effect)
            break;
          continue;
        }
        if (stmtWrites(*Mid)) {
          Effect = true;
          break;
        }
      }
      if (Effect)
        continue;
    } else if (!C.PureLoad &&
               !(C.Stmt->Val && isIntegerViewOfScalar(*C.Stmt->Val))) {
      const auto SeqIt = Linear.find(C.Region);
      if (SeqIt == Linear.end())
        continue;
      const auto &Seq = SeqIt->second;
      bool Effect = false;
      for (size_t I = C.Index + 1; I < UseIt->second.Index && I < Seq.size();
           ++I) {
        const HighStmt *Mid = Seq[I];
        if (!Mid || Analysis.DeadStmts.count(Mid) || stmtHiddenFromC(*Mid) ||
            CandidateStmts.count(Mid) || Mid->Kind == StmtKind::Nop ||
            Mid->Kind == StmtKind::Block)
          continue;
        Effect = true;
        break;
      }
      if (Effect)
        continue;
    }
    if (C.Stmt->Dst->Type && C.Stmt->Dst->Type->Kind == NdTypeKind::Int &&
        C.Stmt->Val->Type && C.Stmt->Val->Type->Kind == NdTypeKind::Ptr) {
      // A pointer copied into an integer carrier must normally keep its
      // explicit uintptr_t bit view. The one display-only exception is a
      // single typed record-field access, which can name the source pointer
      // directly without changing the machine address or the field width.
      TypeRef Record = declaredRecordPointee(*C.Stmt->Val);
      if (!Record || Uses != 1)
        continue;
      if (Dbg)
        Dbg->completeType(Record);
      auto IsRecordFieldAddress = [&](const HighExpr &Addr,
                                      uint16_t AccessSize) {
        const auto Offset = typedPointerOffset(Addr);
        if (!Offset || !Offset->first ||
            (Offset->first->Kind != ExprKind::Var &&
             Offset->first->Kind != ExprKind::Phi) ||
            varName(Offset->first->Var) != C.Name)
          return false;
        return static_cast<bool>(
            Record->displayFieldPathAt(Offset->second, AccessSize));
      };
      bool TypedFieldUse = false;
      forEachExprAndFilter(*UseStmt, [&](const ExprPtr &E) {
        if (E && E->Kind == ExprKind::Load && !E->Operands.empty() &&
            E->Operands[0] &&
            IsRecordFieldAddress(*E->Operands[0], E->Type ? E->Type->Size : 0))
          TypedFieldUse = true;
      });
      if (UseStmt->Kind == StmtKind::Store && UseStmt->StoreAddr)
        TypedFieldUse |= IsRecordFieldAddress(
            *UseStmt->StoreAddr, UseStmt->StoreVal && UseStmt->StoreVal->Type
                                     ? UseStmt->StoreVal->Type->Size
                                     : 0);
      if (!TypedFieldUse)
        continue;
    }
    // A loop evaluates its condition again on every iteration.  A value read
    // there may be folded in only when it reads no memory and the loop
    // assigns none of its variables: a name can stand for several SSA values
    // (see coalesceHighPhiCopies), so the loop may change what it denotes.
    if (UseStmt->Kind == StmtKind::While ||
        UseStmt->Kind == StmtKind::DoWhile || UseStmt->Kind == StmtKind::For) {
      std::set<std::string> Reads;
      bool ReadsState = false;
      std::function<void(const HighExpr &, unsigned)> Collect = [&](const HighExpr
                                                                        &E,
                                                                    unsigned
                                                                        Depth) {
        if (Depth >
            ::neverd::limits::backend::
                kHighCFuncWriterHighCWriterCollectValueForwardCollectDepthLimit) {
          ReadsState = true;
          return;
        }
        if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
          const std::string Read = varName(E.Var);
          Reads.insert(Read);
          if (auto It = ValueForward.find(Read);
              It != ValueForward.end() && It->second)
            Collect(*It->second, Depth + 1);
        }
        if (E.Kind == ExprKind::Load || E.Kind == ExprKind::Store ||
            E.Kind == ExprKind::Call)
          ReadsState = true;
        E.forEachChildExpr(
            [&](const ExprPtr &Child) { Collect(*Child, Depth + 1); });
      };
      Collect(*C.Stmt->Val, 0);
      std::function<bool(const std::vector<HighStmt> &)> Assigns =
          [&](const std::vector<HighStmt> &Stmts) {
            for (const HighStmt &S : Stmts) {
              if (S.Kind == StmtKind::Assign && S.Dst &&
                  (S.Dst->Kind == ExprKind::Var ||
                   S.Dst->Kind == ExprKind::Phi) &&
                  Reads.count(varName(S.Dst->Var)))
                return true;
              bool Writes = false;
              forEachExprAndFilter(S, [&](const ExprPtr &E) {
                if (E && E->Kind == ExprKind::Call)
                  for (const MedVar &Output : E->IntrinsicOutputs)
                    Writes |= Reads.count(varName(Output)) != 0;
              });
              if (Writes || Assigns(S.Body) || Assigns(S.ElseBody) ||
                  Assigns(S.DefaultBody))
                return true;
              for (const SwitchCase &Case : S.Cases)
                if (Assigns(Case.Body))
                  return true;
              for (const std::vector<HighStmt> &Clause : S.EHClauseBodies)
                if (Assigns(Clause))
                  return true;
            }
            return false;
          };
      if (ReadsState || Assigns(UseStmt->Body) || Assigns(UseStmt->ElseBody))
        continue;
    }
    // A call through the exception support routine stays its own statement,
    // as does one a Go function's C states through the support library.
    if (ItaniumInvokes.count(C.Stmt) ||
        (GoLowered &&
         (GoLowered->Calls.count(C.Stmt) || GoLowered->Wrapped.count(C.Stmt))))
      continue;
    // A reinterpretation of one variable at its own width reads as that
    // variable; a narrowed or extended view keeps its conversion.
    const HighExpr *Fwd = C.Stmt->Val.get();
    if (Fwd && (isParamCopy(*Fwd) || isIntegerViewOfScalar(*Fwd)))
      if (const HighExpr *Inner = sameWidthVariable(*Fwd))
        Fwd = Inner;
    if (!Fwd || readsThroughForwards(*Fwd, C.Name))
      continue;
    // Removing the assignment removes its implicit C conversion. Keep the
    // integer type of the captured call result at its new use. A result
    // returned as it is converts to the return type there, and a conversion
    // through a type at least that wide keeps the same bits. A Boolean
    // return, spelled `_Bool` or (as MSVC declarations spell it) `bool`,
    // tests the whole value for zero instead.
    const TypeRef &Captured = C.Stmt->Dst->Type;
    const bool ReturnKeepsBits =
        UseStmt->Kind == StmtKind::Return && UseStmt->RetVal &&
        UseStmt->RetVal->Kind == ExprKind::Var &&
        varName(UseStmt->RetVal->Var) == C.Name && Captured && FuncReturnType &&
        FuncReturnType->Kind == NdTypeKind::Int && !FuncReturnType->IsEnum &&
        !isSourceBooleanType(FuncReturnType) &&
        FuncReturnType->SourceName != "bool" &&
        FuncReturnType->Size <= Captured->Size;
    if (!ReturnKeepsBits)
      if (auto View = integerCallCapture(C.Stmt->Val, Captured)) {
        Fwd = View.get();
        CaptureConversions.push_back(std::move(View));
      }
    ValueForward[C.Name] = Fwd;
    // A field value is not a frame-address alias, but that alone must not
    // force its definition to print after this proof has folded every use.
    // Otherwise the forwarded member would become the assignment's lvalue.
    AmbiguousFrameAliases.erase(C.Name);
  }
}

void HighCWriter::collectUnusedCallStoreAlias(const HighFunc &Func) {
  std::set<std::string> Assigned;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const HighExpr *Call =
        S.Kind == StmtKind::Call ? S.CallExpr.get() : S.Val.get();
    if (Call && Call->Kind == ExprKind::Call)
      for (const MedVar &Output : Call->IntrinsicOutputs)
        Assigned.insert(varName(Output));
    if (S.Kind != StmtKind::Assign || !S.Dst)
      return;
    if (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)
      Assigned.insert(varName(S.Dst->Var));
  });
  auto UniqueUndeclared = [&](const HighExpr *E,
                              uint16_t Size) -> std::optional<std::string> {
    std::string Found;
    std::function<void(const HighExpr *)> Walk = [&](const HighExpr *Cur) {
      Cur = unwrapIntegerView(Cur);
      if (!Cur)
        return;
      if (Cur->Kind == ExprKind::Var || Cur->Kind == ExprKind::Phi) {
        const std::string Name = varName(Cur->Var);
        const bool SizeOk = Cur->Var.Size == Size ||
                            (Size == 4 && Cur->Var.Size == 8) ||
                            (Size == 8 && Cur->Var.Size == 4);
        // The entry stack pointer is never assigned either, but the frame
        // storage defines it: it is no call's result.  Nor are the exception
        // object and selector the unwinder hands a landing pad, or the code
        // an SEH filter receives.
        if (Name.empty() || Cur->Var.Kind == MedVar::Param ||
            Cur->Var.Kind == MedVar::EHException ||
            Cur->Var.Kind == MedVar::EHSelector ||
            Cur->Var.Kind == MedVar::SEHExceptionCode ||
            isReservedParamDisplayName(Name) || Assigned.count(Name) ||
            ValueForward.count(Name) || FieldForward.count(Name) || !SizeOk ||
            isSyntheticEntryStackPointer(Cur->Var, Func, Opts.TheArch))
          return;
        if (Found.empty())
          Found = Name;
        else if (Found != Name)
          Found = "-";
        return;
      }
      for (const ExprPtr &Op : Cur->Operands)
        if (Op)
          Walk(Op.get());
    };
    Walk(E);
    if (Found.empty() || Found == "-")
      return std::nullopt;
    return Found;
  };
  std::function<void(const std::vector<HighStmt> &)> Alias =
      [&](const std::vector<HighStmt> &Body) {
        for (const HighStmt &S : Body) {
          Alias(S.Body);
          Alias(S.ElseBody);
          Alias(S.DefaultBody);
          for (const auto &C : S.Cases)
            Alias(C.Body);
          for (const auto &Clause : S.EHClauseBodies)
            Alias(Clause);
        }
        auto NextPrinted = [&](size_t I) -> const HighStmt * {
          for (size_t J = I + 1; J < Body.size(); ++J) {
            const HighStmt &N = Body[J];
            if (Analysis.DeadStmts.count(&N) || stmtHiddenFromC(N) ||
                N.Kind == StmtKind::Nop || N.Kind == StmtKind::Block)
              continue;
            return &N;
          }
          return nullptr;
        };
        for (size_t I = 0; I < Body.size(); ++I) {
          const HighStmt &S = Body[I];
          if (!Analysis.OmittedCallResults.count(&S) || !S.Val ||
              S.Val->Kind != ExprKind::Call || !S.Dst ||
              ItaniumInvokes.count(&S) ||
              (GoLowered &&
               (GoLowered->Calls.count(&S) || GoLowered->Wrapped.count(&S))))
            continue;
          // A multi-result intrinsic writes its auxiliary temporaries even
          // when the primary result is omitted. They cannot be replaced by
          // the call expression in a following store.
          if (S.Val->IntrinsicId != Intrinsic::None &&
              intrinsicOutputCount(S.Val->IntrinsicId) != 0)
            continue;
          if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
            continue;
          // A call that never returns leaves no result for what follows, and
          // a statement a jump or the unwinder enters stores what reaches it
          // from there too.
          const HighStmt *N = NextPrinted(I);
          if (!N || isNoreturnCallExpr(*S.Val) ||
              (N->Addr && GotoTargets.count(N->Addr)))
            continue;
          const HighExpr *Val = nullptr;
          if (N->Kind == StmtKind::Store && N->StoreVal)
            Val = N->StoreVal.get();
          else if (N->Kind == StmtKind::Assign && N->Val && N->Dst &&
                   N->Dst->Kind == ExprKind::Load)
            Val = N->Val.get();
          if (!Val)
            continue;
          auto Name = UniqueUndeclared(Val, S.Dst->Var.Size);
          if (!Name || readsThroughForwards(*S.Val, *Name))
            continue;
          ValueForward[*Name] = S.Val.get();
          Analysis.DeadStmts.insert(&S);
        }
      };
  Alias(Func.Body);
}

bool HighCWriter::debugCallReturnIsDeclared(const HighExpr &Call,
                                            const FunctionSym &Function) const {
  const std::string Name = callIdentifier(Call);
  // A header can declare a record-argument ABI even when the generic scalar
  // extern path cannot. Its call adapter and result use that declaration.
  return calledDefinition(Call) || positionalDebugSignature(Function, &Call) ||
         (Name == Function.Name && includesHeaderOf(Name));
}

TypeRef HighCWriter::integerCallResultCarrier(const HighExpr &Call,
                                              const TypeRef &Declared) {
  if (Call.Type && Call.Type->Kind == NdTypeKind::Int && !Call.Type->IsEnum &&
      Declared && Declared->Kind == NdTypeKind::Int && !Declared->IsEnum &&
      Call.Type->Size != Declared->Size)
    return Call.Type;
  return {};
}

bool HighCWriter::sourceRecordCallee(llvm::StringRef Name,
                                     const FunctionSym &Callee,
                                     const HighFunc *Definition) const {
  if (isMIPS(Opts.TheArch) && mips::hasRecordEntryDeclaration(Callee) &&
      isUserFunctionDeclaration(Callee) && Name == Callee.Name &&
      (!Definition || !Definition->SourceTypeHint))
    return true;
  return !Definition &&
         ((Name == Callee.Name &&
           (includesHeaderOf(Name) ||
            (DebugExternSigs.count(Callee.Name) &&
             !ConflictingDebugExternSigs.count(Callee.Name) &&
             c_library::standaloneIntegerRecord(Callee, Opts)))) ||
          libc::floatingCallArguments(Callee, Opts.TheArch, Opts.Format, Dbg));
}

TypeRef HighCWriter::recordCallResultCarrier(const HighExpr &Call,
                                             const FunctionSym &Callee) const {
  if (!Callee.ReturnType || Callee.ReturnType->Kind != NdTypeKind::Struct ||
      Callee.ReturnType->IsEnum ||
      !sourceRecordCallee(callIdentifier(Call), Callee, calledDefinition(Call)))
    return {};
  const auto Contract = libc::recordCallArguments(
      Callee, Opts.TheArch, Opts.Format, Opts.libcVariant());
  return Contract && (Contract->FloatingResult || Contract->RecordResult)
             ? Call.Type
             : nullptr;
}

TypeRef HighCWriter::keptDefinitionResult(const HighExpr &Call,
                                          const FunctionSym &Callee) const {
  if (Callee.PlatformConvention || !Callee.ReturnType)
    return {};
  const HighFunc *Defined = calledDefinition(Call);
  if (!Defined || Defined->SourceTypeHint ||
      declaredFunctionReturnType(*Defined))
    return {};
  return Defined->ReturnType;
}

TypeRef HighCWriter::callResultType(const HighExpr &Call) const {
  if (Call.SourceCallHint &&
      Call.SourceCallHint->CallKind == SourceCallTypeHint::Kind::Analyst) {
    const auto &Declared = Call.SourceCallHint->Signature.ReturnType;
    // renderSourceCallExpr preserves pointer/void results directly and
    // converts every other result to the expression's physical value type.
    // Locals must receive that converted value, including a complex result's
    // two-field register record, rather than redeclaring the callee's type.
    return Declared && (Declared->Kind == NdTypeKind::Void ||
                        Declared->Kind == NdTypeKind::Ptr)
               ? Declared
               : Call.Type;
  }
  // Any other call the source states converts its result to the
  // expression's value type (renderSourceCallExpr's sourceValue): a Darwin
  // SDK call `neverd_darwin_memmove` whose code holds the pointer as an
  // integer gives that integer, not the header's void *.
  if (Call.SourceCallHint) {
    const auto &Declared = Call.SourceCallHint->Signature.ReturnType;
    return Declared && Declared->Kind == NdTypeKind::Void ? Declared
                                                          : Call.Type;
  }
  TypeRef ReturnType;
  // An external prototype rejected by noteDebugExtern cannot supply the
  // printed result type: the fallback declaration returns its ABI carrier.
  if (const auto FS = debugCallee(Call);
      FS && debugCallReturnIsDeclared(Call, *FS)) {
    if (TypeRef Kept = keptDefinitionResult(Call, *FS))
      return Kept;
    if (Dbg)
      Dbg->completeType(FS->ReturnType);
    if (auto Carrier = recordCallResultCarrier(Call, *FS))
      return Carrier;
    ReturnType = FS->ReturnType;
    if (isMsvcIndirectReturn(FS->ReturnType, Opts.TheArch, Opts.Format) &&
        ReturnType && ReturnType->Kind != NdTypeKind::Ptr) {
      if (const NdType *Record = msvcIndirectReturnRecord(
              FS->ReturnType, Opts.TheArch, Opts.Format)) {
        if (ReturnType->Kind == NdTypeKind::Struct)
          ReturnType = NdType::makePtr(ReturnType);
        else
          ReturnType = NdType::makePtr(
              NdType::makeNamedRecord(cNamedTypeSpelling(Record->SourceName),
                                      Record->Size ? Record->Size : 8));
      }
    }
  } else if (const MsvcCallee *Msvc = msvcMember(callIdentifier(Call))) {
    ReturnType = msvcSyntheticReturn(Msvc->ReturnKind);
  } else if (const llvm::StringRef Symbol = headerDeclaredCallee(Call);
             !Symbol.empty() && callIdentifier(Call) == Symbol &&
             libc::libcResult(Symbol, Opts.libcVariant()) ==
                 libc::LibCResult::Pointer) {
    // A routine a C library header declares returns the pointer its
    // declaration says, which no prototype here gives where the header
    // declares the routine variadic: sem_open's sem_t *.  A call through
    // an import's slot returns what the slot's declaration says.
    ReturnType = NdType::makePtr();
    ReturnType->Size = pointerBytes(Opts.TheArch);
  }
  // A result whose type C cannot spell keeps the destination's type.
  if (ReturnType && !hasCValueLayout(ReturnType))
    ReturnType = nullptr;
  return ReturnType;
}

bool HighCWriter::bindIndirectReturnByLocation(const HighFunc &Func,
                                               const FunctionSym &FS) const {
  // Where the lift recovered other parameters than the declaration's, or
  // left some out, as a method that also reads a vector register it is not
  // declared to take does, their positions say nothing: each is bound where
  // it arrives (bindMsvcIndirectResultParams).
  if (highIRIncludesIndirectReturn(Func, FS) || Func.SourceTypeHint)
    return false;
  std::vector<RecoveredParamSite> Sites;
  for (const HighParam &Param : Func.Params)
    Sites.push_back({Param.RegOff, Param.MedIndex,
                     static_cast<uint16_t>(Param.Type ? Param.Type->Size : 0)});
  const auto Bound =
      bindMsvcIndirectResultParams(Opts.TheArch, Opts.Format, FS, Sites, Dbg);
  if (!Bound)
    return false;
  for (size_t PI = 0; PI < Func.Params.size(); ++PI) {
    ParamBindings[PI] = Bound->Params[PI];
    // The definition's `result`, a pointer to the record it returns.
    if (ParamBindings[PI].Result)
      if (const TypeRef Result = declaredFunctionReturnType(Func);
          Result && Result->Kind == NdTypeKind::Ptr)
        EmittedParamTypes[PI] = Result;
  }
  ParamsPlaced = true;
  IndirectReturnPlaced = true;
  return true;
}

// A call can convert a machine argument to a record pointer even if the
// caller's own signature never names the record. Only reserve names from
// this body, not every declaration that happens to share its C file.
static bool reserveCalleeTypeNames(
    CProjectionIdentifierAllocator &Names, const HighFunc &Func,
    llvm::function_ref<std::optional<FunctionSym>(const HighExpr &)> Resolve) {
  bool Reserved = false;
  HighExprSet Seen;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E || !Seen.insert(E.get()).second)
      return;
    if (E->Kind == ExprKind::Call && E->IntrinsicId == Intrinsic::None) {
      if (E->SourceCallHint) {
        const auto &Hint = E->SourceCallHint->Signature;
        Reserved |= reserveParameterTypeNames(Names, Hint.ReturnType);
        for (const auto &P : Hint.Parameters)
          Reserved |= reserveParameterTypeNames(Names, P.Type);
      } else if (const auto &Type = E->SourceCalleeType) {
        Reserved |= reserveParameterTypeNames(Names, Type->RetType);
        for (const auto &Param : Type->ParamTypes)
          Reserved |= reserveParameterTypeNames(Names, Param);
      } else if (auto Signature = Resolve(*E))
        Reserved |= reserveParameterTypeNames(Names, *Signature);
    }
    E->forEachChildExpr(Visit);
  };
  walkStmts(Func.Body,
            [&](const HighStmt &Stmt) { forEachExprAndFilter(Stmt, Visit); });
  return Reserved;
}

void HighCWriter::bindParams(const HighFunc &Func) const {
  if (ParamCacheOf == &Func && ParamCacheEntry == Func.Entry &&
      ParamBindings.size() == Func.Params.size())
    return;
  ParamCacheOf = &Func;
  ParamCacheEntry = Func.Entry;
  ParamBindings.assign(Func.Params.size(), {});
  ParamDebugNames.assign(Func.Params.size(), {});
  BoundParamTypes.assign(Func.Params.size(), nullptr);
  ParamsPlaced = false;
  IndirectReturnPlaced = false;
  EmittedParamTypes.clear();
  const auto MayBeRecord = [](const TypeRef &Type) {
    return Type && (Type->Kind == NdTypeKind::Struct ||
                    (Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
                     Type->Pointee->Kind == NdTypeKind::Struct));
  };
  HasRecordParamTypes = false;
  for (const HighParam &Param : Func.Params)
    EmittedParamTypes.push_back(Param.Type);
  for (const HighParam &Param : Func.Params)
    HasRecordParamTypes |= MayBeRecord(Param.Type);
  // A bound source ABI spells its own parameters (sourceParameterType).  A
  // function of a language with conventions of its own has no rules that say
  // where its parameters arrive, but Go code compiled for Go's register ABI
  // (bindDebugParams).
  const auto DebugFn = debugFunction(Func);
  if (DebugFn)
    for (const auto &Param : DebugFn->Params)
      HasRecordParamTypes |= MayBeRecord(Param.second);
  if (!DebugFn || Func.SourceTypeHint || !hasDebugParamConvention(*DebugFn))
    return;
  const size_t Count = DebugFn->Params.size();
  auto Bind = [&](size_t PI, size_t DI) {
    const bool Address = passesAddressOfCopy(Opts.TheArch, Opts.Format,
                                             DebugFn->Params[DI].second);
    ParamBindings[PI] = {static_cast<int>(DI), 0, !Address, Address};
  };
  if (isMsvcIndirectReturn(DebugFn->ReturnType, Opts.TheArch, Opts.Format) &&
      bindIndirectReturnByLocation(Func, *DebugFn)) {
    // Bound where each parameter arrives (bindIndirectReturnByLocation).
  } else if (isMsvcIndirectReturn(DebugFn->ReturnType, Opts.TheArch,
                                  Opts.Format)) {
    // MSVC's hidden result pointer keeps its own positions.
    const bool HighIRIncludesSret =
        highIRIncludesIndirectReturn(Func, *DebugFn);
    const int SretId = indirectReturnParamId(*DebugFn);
    for (size_t PI = 0; PI < Func.Params.size(); ++PI) {
      if (HighIRIncludesSret && static_cast<int>(PI) == SretId) {
        ParamBindings[PI].Result = true;
        // The definition's `result`, a pointer to the record it returns.
        if (const TypeRef Result = declaredFunctionReturnType(Func);
            Result && Result->Kind == NdTypeKind::Ptr)
          EmittedParamTypes[PI] = Result;
        continue;
      }
      const size_t DI =
          HighIRIncludesSret && static_cast<int>(PI) > SretId ? PI - 1 : PI;
      if (DI < Count)
        Bind(PI, DI);
    }
  } else {
    // Bound where the convention passes each parameter, as LLVM-C binds its
    // arguments (bindDebugParams).
    std::vector<RecoveredParamSite> Sites;
    for (const HighParam &Param : Func.Params)
      Sites.push_back(
          {Param.RegOff, Param.MedIndex,
           static_cast<uint16_t>(Param.Type ? Param.Type->Size : 0)});
    DebugParamBindings Bound =
        bindDebugParams(Opts.TheArch, Opts.Format, *DebugFn, Sites, Dbg,
                        Opts.Image && isMIPS(Opts.TheArch)
                            ? Opts.Image->instructionModeAt(Func.Entry)
                                  .value_or(InstructionMode::Default)
                            : InstructionMode::Default);
    ParamBindings = std::move(Bound.Params);
    ParamsPlaced = Bound.Placed;
    for (size_t PI = 0; PI < ParamBindings.size(); ++PI)
      if (ParamBindings[PI].Result && DebugFn->ReturnType)
        EmittedParamTypes[PI] = NdType::makePtr(DebugFn->ReturnType);
  }
  for (size_t PI = 0; PI < Func.Params.size(); ++PI) {
    const DebugParamBinding &B = ParamBindings[PI];
    if (B.Result)
      ParamDebugNames[PI] = "result";
    if (B.Index < 0 || static_cast<size_t>(B.Index) >= Count)
      continue;
    // A piece of a record is named as both writers name it
    // (debugParamName), with the type of the member it holds where it is
    // the piece's.  Go marks the name of a parameter its source leaves
    // unnamed (`~p0`) and of a generic function's dictionary (`.dict`); a
    // name C cannot spell otherwise, or one of its keywords, is no name.
    std::string Name =
        llvm::StringRef(DebugFn->Params[B.Index].first).ltrim("~.").str();
    if (Name.empty() || llvm::isDigit(Name.front()) ||
        !llvm::all_of(Name,
                      [](char C) { return llvm::isAlnum(C) || C == '_'; }) ||
        isCProjectionKeyword(Name) || isPredefinedCMacro(Name))
      Name.clear();
    else if (isWriterVariableName(Name))
      Name += '_';
    const auto Member =
        Name.empty() ? std::nullopt : debugParamMember(*DebugFn, B, Dbg);
    ParamDebugNames[PI] = debugPieceName(Name, B, Member);
    BoundParamTypes[PI] = boundParamType(*DebugFn, B);
    if (Member || !BoundParamTypes[PI]) {
      if (Member && hasCValueLayout(Member->Type) && Func.Params[PI].Type &&
          Func.Params[PI].Type->Size == B.Bytes)
        EmittedParamTypes[PI] = Member->Type;
      continue;
    }
    // A debug record's byte size alone does not describe a C type: a type C
    // cannot spell, such as a pointer to a record without a printable name or
    // validated fields, keeps the recovered machine parameter.
    if (hasCValueLayout(BoundParamTypes[PI]))
      EmittedParamTypes[PI] = BoundParamTypes[PI];
  }
  // A piece's name, `result` or a source name such as `arg1` can meet another
  // parameter's name; every parameter keeps its machine name then.
  const auto NameAt = [&](size_t PI) {
    const std::string &Machine = Func.Params[PI].Name;
    return !ParamDebugNames[PI].empty() ? ParamDebugNames[PI]
           : !Machine.empty()           ? Machine
                                        : "arg" + std::to_string(PI);
  };
  std::set<std::string> Spelled;
  for (size_t PI = 0; PI < Func.Params.size(); ++PI)
    if (!Spelled.insert(NameAt(PI)).second) {
      ParamDebugNames.assign(Func.Params.size(), {});
      break;
    }
  // A machine name chosen by the fallback can also shadow a type.
  CProjectionIdentifierAllocator Identifiers;
  bool Reserved = reserveParameterTypeNames(Identifiers, *DebugFn);
  if (!Func.Params.empty())
    Reserved |= reserveCalleeTypeNames(
        Identifiers, Func, [&](const HighExpr &E) { return debugCallee(E); });
  if (!Reserved)
    return;
  for (size_t PI = 0; PI < Func.Params.size(); ++PI) {
    const auto Name = NameAt(PI);
    if (auto Identifier = Identifiers.allocateVerbatim(Name);
        Identifier != Name)
      ParamDebugNames[PI] = std::move(Identifier);
  }
}

HighCWriter::DebugParamBinding
HighCWriter::debugParamBinding(const HighFunc &Func, size_t Index) const {
  if (Index >= Func.Params.size())
    return {};
  bindParams(Func);
  return ParamBindings[Index];
}

std::string HighCWriter::debugParamName(const HighFunc &Func,
                                        size_t Index) const {
  if (Index >= Func.Params.size())
    return {};
  bindParams(Func);
  return ParamDebugNames[Index];
}

bool HighCWriter::positionalDebugSignature(const FunctionSym &FS,
                                           const HighExpr *Call) const {
  // Windows variadic prefixes use their own ABI admission. Other platforms
  // retain the positional scalar signature below, including libSystem's
  // named pointer parameters before an Apple ARM64 stack-passed tail.
  if (FS.IsVariadic && Opts.Format == BinaryFormat::COFF) {
    // Debug information states the calls of a function of the image itself,
    // unless one passes more than the declaration lists: room for its result.
    const std::optional<FunctionSym> Stated =
        Dbg && FS.Addr ? Dbg->resolveCallSignature(FS.Addr) : std::nullopt;
    return libc::variadicCallArguments(
               Stated && Stated->Params.size() == FS.Params.size() ? *Stated
                                                                   : FS,
               Opts.TheArch, Opts.Format)
        .has_value();
  }
  // A call's arguments come in the order of the registers they travel in,
  // which a function the debug information says enters with them in
  // registers need not follow.
  if (!FS.takesParamsInOrder())
    return false;
  if (const auto Signature =
          libc::floatingCallArguments(FS, Opts.TheArch, Opts.Format, Dbg);
      Signature && (Opts.TheArch == Arch::X86 || !Signature->Scalars.empty() ||
                    Signature->ReturnElements))
    return true;
  if (isMsvcIndirectReturn(FS.ReturnType, Opts.TheArch, Opts.Format))
    return true;
  const uint16_t Word = pointerBytes(Opts.TheArch);
  // A record result in memory takes the first argument.
  if (FS.ReturnType && FS.ReturnType->Kind == NdTypeKind::Struct &&
      !FS.ReturnType->IsEnum && FS.ReturnType->Size > 2 * Word)
    return false;
  // i386 passes a double in two stack slots, which a call lists apart.
  // Windows x64 gives every parameter a place of its own, whichever register
  // file its type selects there, so both kinds may meet.
  bool Integers = true, Floats = Opts.TheArch != Arch::X86;
  bool Scalars = Opts.TheArch == Arch::X64 && Opts.Format == BinaryFormat::COFF;
  for (const auto &[Name, Type] : FS.Params) {
    (void)Name;
    if (!Type)
      return false;
    const bool Integer =
        Type->Size <= Word &&
        (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr ||
         (Type->Kind == NdTypeKind::Struct && Type->IsEnum));
    const bool Float =
        Type->Kind == NdTypeKind::Float && Type->Size <= sizeof(double);
    Integers &= Integer;
    Floats &= Float;
    Scalars &= Integer || Float;
  }
  if (Integers || Floats || Scalars)
    return true;
  if (const auto Layout = c_library::standaloneIntegerRecord(FS, Opts)) {
    if (!Call)
      return true;
    if (Layout->Positions > Layout->Registers &&
        !Call->DenseIntegerStackArguments)
      return false;
    return c_library::matchesIntegerRecordOperands(
        *Layout, Call->Operands.size(), [&](unsigned Index) {
          const auto &Arg = Call->Operands[Index];
          return Arg && Arg->Type &&
                         (Arg->Type->Kind == NdTypeKind::Int ||
                          Arg->Type->Kind == NdTypeKind::Ptr ||
                          Arg->Type->IsEnum)
                     ? Arg->Type->Size
                     : 0;
        });
  }
  if (const auto Wide = i386WideStackArguments(FS, Opts.TheArch, Opts.Format))
    return !Call || matchesWholeStackArguments(
                        *Wide, Call->Operands.size(), [&](size_t I) {
                          const auto &Arg = Call->Operands[I];
                          return Arg && Arg->Type &&
                                         (Arg->Type->Kind == NdTypeKind::Int ||
                                          Arg->Type->Kind == NdTypeKind::Ptr ||
                                          Arg->Type->IsEnum)
                                     ? Arg->Type->Size
                                     : 0;
                        });
  return false;
}

std::optional<FloatingCallTypes>
HighCWriter::boundCallTypes(const HighExpr &Call) const {
  const FloatingCallArguments *Signature = Call.FloatingCallSignature.get();
  // A record's calls name its fields apart, and a variadic call its own
  // arguments: neither lists its callee's parameters.
  if (Call.Kind != ExprKind::Call || Call.IsIndirectCall || !Signature ||
      Signature->FixedCount || Signature->ReturnElements ||
      !Signature->ParameterElements.empty())
    return std::nullopt;
  auto Types = floatingCallTypes(Opts.TheArch, Opts.Format, *Signature);
  if (!Types || Types->Parameters.size() != Call.Operands.size())
    return std::nullopt;
  return Types;
}

bool HighCWriter::boundCallDeclares(
    llvm::StringRef Identifier,
    const std::optional<FloatingCallTypes> &Bound) const {
  return Bound && (!msvcMember(Identifier) ||
                   llvm::any_of(Bound->Parameters, [](const TypeRef &Type) {
                     return Type->Kind == NdTypeKind::Float;
                   }));
}

TypeRef HighCWriter::emittedParamType(const HighFunc &Func,
                                      size_t Index) const {
  if (Index >= Func.Params.size())
    return nullptr;
  bindParams(Func);
  return EmittedParamTypes[Index];
}

TypeRef HighCWriter::emittedParamTypeAt(const HighFunc &Func,
                                        size_t Position) const {
  const std::vector<size_t> Indices = emittedParamIndices(Func);
  if (Position < Indices.size())
    return emittedParamType(Func, Indices[Position]);
  const std::vector<size_t> Unread = unreadDeclaredParams(Func);
  return Position - Indices.size() < Unread.size()
             ? unreadDeclaredParamType(Func, Unread[Position - Indices.size()])
             : nullptr;
}

size_t HighCWriter::emittedParamCount(const HighFunc &Func) const {
  return emittedParamIndices(Func).size() + unreadDeclaredParams(Func).size();
}

std::vector<size_t>
HighCWriter::unreadDeclaredParams(const HighFunc &Func) const {
  const auto DebugFn = debugFunction(Func);
  if (!DebugFn || Func.SourceTypeHint || DebugFn->Params.empty() ||
      ParamIndicesInProgress.count(&Func))
    return {};
  bindParams(Func);
  if (!ParamsPlaced)
    return {};
  const uint16_t Word = pointerBytes(Opts.TheArch);
  auto Scalar = [&](const TypeRef &Type) {
    return Type && Type->Size &&
           ((Type->Size <= Word &&
             (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr ||
              (Type->Kind == NdTypeKind::Struct && Type->IsEnum))) ||
            (Type->Kind == NdTypeKind::Float &&
             (Type->Size == sizeof(float) || Type->Size == sizeof(double))));
  };
  // Win64 passes any argument in one position, a record as its bytes or as
  // the address of a copy.
  const bool OnePosition =
      Opts.TheArch == Arch::X64 && Opts.Format == BinaryFormat::COFF;
  int Last = -1;
  for (const size_t PI : emittedParamIndices(Func)) {
    const DebugParamBinding &B = ParamBindings[PI];
    if (B.Result)
      continue;
    if (B.Index < 0 ||
        (!OnePosition && (!B.Whole || !Scalar(Func.Params[PI].Type))))
      return {};
    Last = std::max(Last, B.Index);
  }
  std::vector<size_t> Unread;
  for (size_t Index = static_cast<size_t>(Last + 1);
       Index < DebugFn->Params.size(); ++Index) {
    // Placement already accounts for independent integer and FP banks. An
    // unread floating suffix is still part of the declared interface.
    const TypeRef &Declared = DebugFn->Params[Index].second;
    if (!Scalar(Declared) && !(OnePosition && Declared && Declared->Size &&
                               Declared->Kind == NdTypeKind::Struct))
      return {};
    Unread.push_back(Index);
  }
  return Unread;
}

TypeRef HighCWriter::unreadDeclaredParamType(const HighFunc &Func,
                                             size_t Index) const {
  const auto DebugFn = debugFunction(Func);
  if (!DebugFn || Index >= DebugFn->Params.size())
    return nullptr;
  const TypeRef &Declared = DebugFn->Params[Index].second;
  if (Declared)
    Dbg->completeType(Declared);
  // A record's position holds its bytes, or the address of its copy.
  if (Declared && Declared->Kind == NdTypeKind::Struct && !Declared->IsEnum) {
    if (passesAddressOfCopy(Opts.TheArch, Opts.Format, Declared))
      if (const TypeRef Address = NdType::makePtr(Declared);
          hasCValueLayout(Address))
        return Address;
    const uint16_t Word = pointerBytes(Opts.TheArch);
    return NdType::makeInt(Declared->Size < Word &&
                                   llvm::isPowerOf2_32(Declared->Size)
                               ? Declared->Size
                               : Word,
                           false);
  }
  if (TypeRef Display = Declared; Display && hasCValueLayout(Display))
    return Display;
  return NdType::makeInt(Declared ? Declared->Size : pointerBytes(Opts.TheArch),
                         Declared && Declared->IsSigned);
}

std::set<int> HighCWriter::readParamIndices(const HighFunc &Func) const {
  std::set<int> Used;
  // Expressions can share children, and several call edges can query the same
  // definition. Visit each expression once and retain every completed answer.
  HighExprSet Visited;
  // An indirect call's target is a use too.  A call's operand that its
  // callee's definition does not declare is none: the call does not pass it.
  std::function<void(const HighExpr &)> Walk = [&](const HighExpr &E) {
    if (!Visited.insert(&E).second)
      return;
    if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
        E.Var.Kind == MedVar::Param)
      Used.insert(E.Var.Id);
    if (E.Kind == ExprKind::Call)
      if (const std::vector<size_t> Passed = printedCallOperands(E);
          !Passed.empty()) {
        for (size_t I : Passed)
          if (I < E.Operands.size() && E.Operands[I])
            Walk(*E.Operands[I]);
        return;
      }
    E.forEachChildExpr([&](const ExprPtr &Child) { Walk(*Child); });
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachExprAndFilter(S, [&](const ExprPtr &E) {
      if (E)
        Walk(*E);
    });
  });
  return Used;
}

std::vector<size_t>
HighCWriter::emittedParamIndices(const HighFunc &Func) const {
  const auto Key = std::make_pair(&Func, Func.Entry);
  std::vector<size_t> All;
  const auto DebugFn = debugFunction(Func);
  const size_t N = Func.Params.size();
  if (PortableInterface) {
    All.resize(N);
    for (size_t I = 0; I < N; ++I)
      All[I] = I;
    return All;
  }
  // A va_start forwarder declares its named parameters; the saved registers
  // are its `...`.
  if (const HighFunc::VaStartForwarder *Va = vaStartForwarder(Func)) {
    All.resize(std::min<size_t>(Va->NamedParams, N));
    for (size_t I = 0; I < All.size(); ++I)
      All[I] = I;
    EmittedParamIndices[Key] = All;
    return All;
  }
  if (DebugFn &&
      isMsvcIndirectReturn(DebugFn->ReturnType, Opts.TheArch, Opts.Format)) {
    All.resize(N);
    for (size_t I = 0; I < N; ++I)
      All[I] = I;
    EmittedParamIndices[Key] = All;
    return All;
  }
  if (auto It = EmittedParamIndices.find(Key);
      It != EmittedParamIndices.end() && It->second.size() <= N)
    return It->second;
  // The flat definition takes a record in the positions its source ABI
  // assigns. Compacting unused registers can move its stack pieces into
  // registers when another object calls this entry.
  if (DebugFn && libc::hasRecordCallParameters(*DebugFn, Opts.libcVariant()))
    if (const auto Layout = libc::recordCallArguments(
            *DebugFn, Opts.TheArch, Opts.Format, Opts.libcVariant());
        Layout && Layout->Positions == N) {
      for (size_t I = 0; I < N; ++I)
        All.push_back(I);
      EmittedParamIndices[Key] = All;
      return All;
    }
  ParamIndicesInProgress.insert(&Func);
  const auto Done =
      llvm::make_scope_exit([&] { ParamIndicesInProgress.erase(&Func); });
  auto Used = readParamIndices(Func);
  // Only a signature of the platform's convention lists its parameters one
  // to a position.  Go's places a value of several words in as many
  // registers, so its list says nothing of the positions a call fills.
  if (DebugFn && DebugFn->PlatformConvention && !DebugFn->Params.empty()) {
    bindParams(Func);
    if (ParamsPlaced) {
      // Placed by location, a parameter is one the signature describes or
      // the code reads; the lift's other registers are none, as they are
      // without a signature.
      std::set<int> Kept = Used;
      for (size_t I = 0; I < N; ++I)
        if (ParamBindings[I].Index >= 0 || ParamBindings[I].Result)
          Kept.insert(static_cast<int>(I));
      Used = std::move(Kept);
    } else {
      // As many parameters as the debug signature lists (a stdcall
      // definition pops what they fill), and every one up to the last the
      // code reads.
      size_t Count = std::min(N, DebugFn->Params.size());
      for (size_t I = 0; I < N; ++I)
        if (ParamBindings[I].Index >= 0 || Used.count(static_cast<int>(I)))
          Count = std::max(Count, I + 1);
      All.resize(Count);
      for (size_t I = 0; I < Count; ++I)
        All[I] = I;
      EmittedParamIndices[Key] = All;
      return All;
    }
  } else if (Func.SourceTypeHint || Func.I386Regparm) {
    // Removing even an unread word moves later words to different slots.
    All.resize(N);
    for (size_t I = 0; I < N; ++I)
      All[I] = I;
    EmittedParamIndices[Key] = All;
    return All;
  }
  // An unused position before a recovered argument is not padding. Moving
  // the sixth input to the second position changes the register or stack
  // slot read when a caller uses the original ABI. Keep the prefix through
  // the last proven position, not through unplaced or trailing guesses.
  size_t Prefix = 0;
  // A private ABI need not have one parameter per physical position, even
  // if a register happens to match the platform's (e.g. stripped Go).
  if (!Used.empty() && N >= Used.size() + limits::kMinUnusedParamsToCompact &&
      (!DebugFn || (DebugFn->PlatformConvention &&
                    DebugFn->CallConv != DebugCallConv::GoRegisterABI)) &&
      (!Opts.Image || !isGoCode(*Opts.Image, Func.Entry))) {
    // A stacked double can follow a full floating-point bank with all
    // integer registers free. A stack word only anchors an integer prefix
    // whose carriers match all the way to that word. On positional ABIs
    // either bank can supply the register for a given slot.
    const auto &TRI = getTargetRegInfo(Opts.TheArch);
    auto Regs = TRI.sourceIntegerArgumentLayout(Opts.Format).Registers;
    const auto *Convention = callArgumentConvention(Opts.TheArch, Opts.Format);
    // The public i386 layout is cdecl. A linked Linux callback can read
    // only ECX, with two unused registers and a trailing stack suffix.
    // Match the physical prefix before compacting, just as for SysV.
    if (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::ELF &&
        Convention && Opts.Image && Func.Params.front().RegOff != kNoParamReg &&
        isLinuxKernelTypeImage(*Opts.Image))
      Regs = Convention->AlternateRegisterOrder;
    for (size_t I = 0; I < N; ++I) {
      const auto &P = Func.Params[I];
      const bool FloatSlot = Convention &&
                             Convention->PositionalArgumentSlots &&
                             I < Regs.size() && I < TRI.FPParamRegs.size() &&
                             P.RegOff == TRI.FPParamRegs[I];
      if (!FloatSlot && P.RegOff != (I < Regs.size() ? Regs[I] : kNoParamReg))
        break;
      if (P.MedIndex >= 0 && Used.count(static_cast<int>(I)))
        Prefix = I + 1;
    }
  }
  for (size_t I = 0; I < N; ++I)
    if (I < Prefix || Used.count(static_cast<int>(I)))
      All.push_back(I);
  if (All.empty() || N - All.size() < limits::kMinUnusedParamsToCompact) {
    All.resize(N);
    for (size_t I = 0; I < N; ++I)
      All[I] = I;
  }
  EmittedParamIndices[Key] = All;
  return All;
}

void HighCWriter::foldCxxThrowConstructors(const HighFunc &Func) {
  if (!Opts.StructuredExceptionSyntax)
    return;
  if (!Opts.Image)
    return;
  // PE32 ThrowInfo identifies an object, not its source constructor or member
  // layout. Keep its initialization and exact runtime call until constructor
  // recovery supplies that proof. Sharing an object argument is insufficient.
  if (Opts.Image->Arch == Arch::X86)
    return;
  struct ThrownObject {
    std::optional<int64_t> Frame;
    std::optional<va_t> Image;
  };
  auto objectOf = [&](const HighExpr &E) -> ThrownObject {
    ThrownObject Obj;
    const HighExpr *Peeled = peelCxxThrowDisplay(&E);
    if (!Peeled)
      return Obj;
    Obj.Frame = frameDisplacement(*Peeled);
    Obj.Image = constAddress(*Peeled);
    return Obj;
  };
  auto sameObject = [](const ThrownObject &A, const ThrownObject &B) {
    if (A.Frame && B.Frame && *A.Frame == *B.Frame)
      return true;
    if (A.Image && B.Image && *A.Image == *B.Image)
      return true;
    return false;
  };
  auto foldRegion = [&](const std::vector<HighStmt> &Stmts,
                        auto &&Self) -> void {
    std::vector<const HighStmt *> Ctors;
    for (const HighStmt &S : Stmts) {
      switch (S.Kind) {
      case StmtKind::If:
      case StmtKind::While:
      case StmtKind::DoWhile:
      case StmtKind::For:
      case StmtKind::Block:
        Self(S.Body, Self);
        continue;
      case StmtKind::IfElse:
        Self(S.Body, Self);
        Self(S.ElseBody, Self);
        continue;
      case StmtKind::Switch:
        for (const SwitchCase &Case : S.Cases)
          Self(Case.Body, Self);
        Self(S.DefaultBody, Self);
        continue;
      case StmtKind::SEHTry:
      case StmtKind::CxxTry:
      case StmtKind::ItaniumTry:
        Self(S.Body, Self);
        for (const auto &ClauseBody : S.EHClauseBodies)
          Self(ClauseBody, Self);
        continue;
      default:
        break;
      }
      const HighExpr *Call = stmtCallExpr(S);
      if (!Call)
        continue;
      if (isMsvcCxxThrowCallName(Call->CallTarget)) {
        if (cxxScalarThrowType(*Call))
          continue;
        if (Call->Operands.size() < 2 || !Call->Operands[0] ||
            !Call->Operands[1])
          continue;
        const HighExpr *ObjExpr = peelCxxThrowDisplay(Call->Operands[0].get());
        if (!ObjExpr)
          continue;
        bool Rethrow = false;
        if (ObjExpr->Kind == ExprKind::Const && ObjExpr->ConstVal == 0)
          Rethrow = true;
        if (Rethrow)
          continue;
        const auto ThrowInfo = constAddress(*Call->Operands[1]);
        if (!ThrowInfo)
          continue;
        std::string Type = readMsvcThrowInfoFirstType(*Opts.Image, *ThrowInfo);
        if (Type.empty())
          continue;
        Type = cNamedTypeSpelling(Type);
        if (Type.empty() || !isCxxThrowTypeIdent(Type))
          continue;
        const ThrownObject Thrown = objectOf(*Call->Operands[0]);
        const HighStmt *Ctor = nullptr;
        for (auto It = Ctors.rbegin(); It != Ctors.rend(); ++It) {
          const HighExpr *CtorCall = stmtCallExpr(**It);
          if (!CtorCall || CtorCall->Operands.empty() || !CtorCall->Operands[0])
            continue;
          if (sameObject(objectOf(*CtorCall->Operands[0]), Thrown)) {
            Ctor = *It;
            break;
          }
        }
        if (!Ctor) {
          bool AfterThrow = false;
          for (const HighStmt &Later : Stmts) {
            if (&Later == &S) {
              AfterThrow = true;
              continue;
            }
            if (!AfterThrow)
              continue;
            const HighExpr *CtorCall = stmtCallExpr(Later);
            if (!CtorCall || CtorCall->Operands.empty() ||
                !CtorCall->Operands[0])
              continue;
            if (isMsvcCxxThrowCallName(CtorCall->CallTarget))
              break;
            if (sameObject(objectOf(*CtorCall->Operands[0]), Thrown)) {
              Ctor = &Later;
              break;
            }
          }
        }
        CxxThrowPrint Print;
        Print.Type = std::move(Type);
        if (Ctor) {
          const HighExpr *CtorCall = stmtCallExpr(*Ctor);
          const size_t ArgEnd =
              isMsvcZeroArgConstructor(resolvedCallTarget(*CtorCall))
                  ? 1
                  : CtorCall->Operands.size();
          for (size_t I = 1; I < ArgEnd; ++I) {
            if (const HighExpr *Arg =
                    peelCxxThrowDisplay(CtorCall->Operands[I].get()))
              Print.Args.push_back(Arg);
          }
          Analysis.DeadStmts.insert(Ctor);
          const std::string Resolved = resolvedCallTarget(*CtorCall);
          if (!Resolved.empty()) {
            HiddenCxxCtorIdentifiers.insert(Resolved);
            HiddenCxxCtorIdentifiers.insert(functionIdentifier(Resolved));
          }
        }
        CxxThrowPrints[&S] = std::move(Print);
        auto writesThrown = [&](const HighExpr &Addr) {
          const ThrownObject Dst = objectOf(Addr);
          if (sameObject(Dst, Thrown))
            return true;
          if (Thrown.Frame && Dst.Frame) {
            const int64_t Delta = *Dst.Frame - *Thrown.Frame;
            return Delta >= 0 && Delta < 32;
          }
          return false;
        };
        auto hideThrownStore = [&](const HighStmt &Prev) {
          const HighExpr *Addr = nullptr;
          if (Prev.Kind == StmtKind::Store && Prev.StoreAddr)
            Addr = Prev.StoreAddr.get();
          else if (Prev.Kind == StmtKind::Assign && Prev.Dst && Prev.Val &&
                   Prev.Dst->Kind == ExprKind::Load &&
                   !Prev.Dst->Operands.empty())
            Addr = Prev.Dst->Operands[0].get();
          if (Addr && writesThrown(*Addr))
            Analysis.DeadStmts.insert(&Prev);
        };
        std::function<void(const std::vector<HighStmt> &)> HideNested =
            [&](const std::vector<HighStmt> &Nested) {
              for (const HighStmt &Prev : Nested) {
                hideThrownStore(Prev);
                HideNested(Prev.Body);
                HideNested(Prev.ElseBody);
                HideNested(Prev.DefaultBody);
                for (const SwitchCase &Case : Prev.Cases)
                  HideNested(Case.Body);
                for (const auto &ClauseBody : Prev.EHClauseBodies)
                  HideNested(ClauseBody);
              }
            };
        HideNested(Stmts);
        continue;
      }
      if (!Call->Operands.empty() && Call->Operands[0])
        Ctors.push_back(&S);
    }
  };
  foldRegion(Func.Body, foldRegion);
}

void HighCWriter::discoverHiddenCxxThrowCtors(
    const std::vector<HighFunc> &Funcs) {
  HiddenCxxCtorIdentifiers.clear();
  for (const HighFunc &Func : Funcs) {
    CurrentFunc = &Func;
    foldCxxThrowConstructors(Func);
  }
  CurrentFunc = nullptr;
  Analysis = {};
  CxxThrowPrints.clear();
}

void HighCWriter::nameCxxCatchObjects(const HighFunc &Func) {
  CxxCatchNames.clear();
  CxxCatchObjectDisps.clear();
  OpenCatchObjects.clear();
  if (!Opts.StructuredExceptionSyntax)
    return;
  // Registration callbacks keep source-proved object homes and load snapshots
  // in the parent frame. A display alias is not a proof that a reference's
  // pointee remains unchanged, or that its first field is named `Value`.
  if (Func.ExceptionMetadata && Func.ExceptionMetadata->Registration)
    return;
  FrameSlotOffsetsByName.reset();
  auto nameTaken = [&](const std::string &Name) {
    if (Name.empty())
      return true;
    for (const auto &[Disp, Slot] : FrameSlots)
      if (Slot.Name == Name)
        return true;
    for (const auto &[Clause, Existing] : CxxCatchNames)
      if (Existing == Name)
        return true;
    return false;
  };
  auto allocateName = [&]() {
    std::string Name = "e";
    unsigned Suffix = 1;
    while (nameTaken(Name))
      Name = "e_" + std::to_string(Suffix++);
    return Name;
  };
  auto catchDisp = [&](int32_t Off) -> std::optional<int64_t> {
    if (!Off)
      return std::nullopt;
    const int64_t Direct = Off;
    const int64_t Rebased =
        static_cast<int64_t>(Off) - static_cast<int64_t>(Func.FrameSize);
    if (Off > 0 && Func.FrameSize > 0 && FrameSlots.count(Rebased))
      return Rebased;
    if (FrameSlots.count(Direct))
      return Direct;
    if (FrameSlots.count(-Direct))
      return -Direct;
    if (Off > 0 && Func.FrameSize > 0)
      return Rebased;
    return Direct;
  };
  // An Itanium handler that reads what it caught takes a parameter.
  auto BindsCaught = [](const std::vector<HighStmt> &Body) {
    bool Binds = false;
    std::function<void(const HighExpr *)> Visit = [&](const HighExpr *E) {
      if (!E || Binds)
        return;
      Binds =
          E->Operands.empty() && isItaniumRuntimeCall(*E, "__cxa_begin_catch");
      E->forEachChildExpr([&](const ExprPtr &C) { Visit(C.get()); });
    };
    walkStmts(Body, [&](const HighStmt &S) {
      forEachExprAndFilter(S, [&](const ExprPtr &E) { Visit(E.get()); });
    });
    return Binds;
  };
  std::function<void(const std::vector<HighStmt> &)> Walk =
      [&](const std::vector<HighStmt> &Stmts) {
        for (const HighStmt &S : Stmts) {
          if (hasItaniumHandlerBodies(S))
            for (size_t I = 0; I < S.EHClauses.size(); ++I) {
              const HighEHClause &Clause = S.EHClauses[I];
              if (!Clause.TypeName.empty() && !CxxCatchNames.count(&Clause) &&
                  BindsCaught(S.EHClauseBodies[I]))
                CxxCatchNames[&Clause] = allocateName();
            }
          if (S.Kind == StmtKind::CxxTry) {
            for (size_t I = 0; I < S.EHClauses.size(); ++I) {
              const HighEHClause &Clause = S.EHClauses[I];
              if (Clause.Kind != HighEHClauseKind::CxxCatch ||
                  Clause.TypeName.empty() || CxxCatchNames.count(&Clause))
                continue;
              std::optional<int64_t> Disp = catchDisp(Clause.CatchObjectOffset);
              if (!Disp || !FrameSlots.count(*Disp)) {
                Disp.reset();
                if (I < S.EHClauseBodies.size()) {
                  for (const HighStmt &BodyStmt : S.EHClauseBodies[I]) {
                    if (BodyStmt.Kind != StmtKind::Assign || !BodyStmt.Val)
                      continue;
                    const HighExpr *Loaded = BodyStmt.Val.get();
                    if (Loaded->Kind != ExprKind::Load ||
                        Loaded->Operands.empty() || !Loaded->Operands[0])
                      continue;
                    const auto BodyDisp =
                        frameDisplacement(*Loaded->Operands[0]);
                    if (!BodyDisp || !FrameSlots.count(*BodyDisp))
                      continue;
                    const std::string &Existing = FrameSlots[*BodyDisp].Name;
                    if (isCxxCatchObjectName(Existing))
                      continue;
                    Disp = BodyDisp;
                    break;
                  }
                }
              }
              if (!Disp || !FrameSlots.count(*Disp))
                continue;
              const std::string Name = allocateName();
              FrameSlots[*Disp].Name = Name;
              CxxCatchNames[&Clause] = Name;
              CxxCatchObjectDisps[*Disp] = Name;
            }
          }
          Walk(S.Body);
          Walk(S.ElseBody);
          for (const SwitchCase &Case : S.Cases)
            Walk(Case.Body);
          Walk(S.DefaultBody);
          for (const auto &ClauseBody : S.EHClauseBodies)
            Walk(ClauseBody);
        }
      };
  Walk(Func.Body);
  indexFrameSlotNames();
}

void HighCWriter::noteCatchReaching(const HighStmt &Stmt) {
  if (Stmt.Kind != StmtKind::Assign || !Stmt.Dst || !Stmt.Val ||
      Stmt.Dst->Kind != ExprKind::Var)
    return;
  const std::string Dest = varName(Stmt.Dst->Var);
  if (Dest.empty() || isCxxCatchObjectName(Dest))
    return;
  // FrameSlots may have been replaced by contiguous backing storage after
  // simulation hid this definition. Replay that exact statement's proof;
  // the reaching maps still follow the branch scopes of statement emission.
  if (auto It = CatchAliasDefinitions.find(&Stmt);
      It != CatchAliasDefinitions.end()) {
    if (It->second.IsPointer) {
      ReachingCatchPtrs[Dest] = It->second.Name;
      ReachingCatchFields.erase(Dest);
    } else {
      ReachingCatchFields[Dest] = It->second.Name;
      ReachingCatchPtrs.erase(Dest);
    }
    return;
  }
  if (auto Ptr = cxxCatchPointerName(*Stmt.Val)) {
    CatchAliasDefinitions[&Stmt] = {*Ptr, true};
    ReachingCatchPtrs[Dest] = *Ptr;
    ReachingCatchFields.erase(Dest);
    return;
  }
  if (Stmt.Val->Kind == ExprKind::Load && !Stmt.Val->Operands.empty() &&
      Stmt.Val->Operands[0]) {
    if (auto Field = cxxCatchFieldAccess(*Stmt.Val->Operands[0])) {
      CatchAliasDefinitions[&Stmt] = {*Field, false};
      ReachingCatchFields[Dest] = *Field;
      ReachingCatchPtrs.erase(Dest);
      return;
    }
  }
  ReachingCatchPtrs.erase(Dest);
  ReachingCatchFields.erase(Dest);
}

void HighCWriter::simulateCatchReaching(const HighFunc &Func) {
  CatchAliasTemps.clear();
  CatchAliasDefinitions.clear();
  ReachingCatchPtrs.clear();
  ReachingCatchFields.clear();
  auto Snapshot = [&]() {
    return std::pair{ReachingCatchPtrs, ReachingCatchFields};
  };
  auto Restore =
      [&](const std::pair<std::map<std::string, std::string>,
                          std::map<std::string, std::string>> &Saved) {
        ReachingCatchPtrs = Saved.first;
        ReachingCatchFields = Saved.second;
      };
  std::function<void(const std::vector<HighStmt> &)> Walk =
      [&](const std::vector<HighStmt> &Stmts) {
        for (const HighStmt &S : Stmts) {
          switch (S.Kind) {
          case StmtKind::If:
          case StmtKind::While:
          case StmtKind::DoWhile:
          case StmtKind::For:
          case StmtKind::Block: {
            const auto Saved = Snapshot();
            Walk(S.Body);
            Restore(Saved);
            continue;
          }
          case StmtKind::IfElse: {
            const auto Saved = Snapshot();
            Walk(S.Body);
            Restore(Saved);
            Walk(S.ElseBody);
            Restore(Saved);
            continue;
          }
          case StmtKind::Switch: {
            const auto Saved = Snapshot();
            for (const SwitchCase &Case : S.Cases) {
              Walk(Case.Body);
              Restore(Saved);
            }
            Walk(S.DefaultBody);
            Restore(Saved);
            continue;
          }
          case StmtKind::SEHTry:
          case StmtKind::CxxTry:
          case StmtKind::ItaniumTry: {
            const auto Saved = Snapshot();
            Walk(S.Body);
            Restore(Saved);
            for (const auto &ClauseBody : S.EHClauseBodies) {
              const auto ClauseSaved = Snapshot();
              Walk(ClauseBody);
              Restore(ClauseSaved);
            }
            continue;
          }
          default:
            break;
          }
          noteCatchReaching(S);
          if (S.Kind == StmtKind::Assign && S.Dst &&
              S.Dst->Kind == ExprKind::Var) {
            const std::string Dest = varName(S.Dst->Var);
            if (ReachingCatchPtrs.count(Dest) ||
                ReachingCatchFields.count(Dest)) {
              Analysis.DeadStmts.insert(&S);
              CatchAliasTemps.insert(Dest);
            }
          }
        }
      };
  Walk(Func.Body);
  ReachingCatchPtrs.clear();
  ReachingCatchFields.clear();
}

void HighCWriter::writeFunctionProjection(const HighFunc &Func) {
  HeldHandlers.clear();
  PrintedHolds.clear();
  Held.reset();
  // On x86 a `__finally` too is found by a number that some of the code
  // around it makes wrong.
  const bool Numbered = Opts.TheArch == Arch::X86;
  FinishesText = Win32Cleanup = false;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    for (const HighEHClause &Of : S.EHClauses) {
      Win32Cleanup |= Numbered && Of.Kind == HighEHClauseKind::SEHFinally;
      FinishesText |= Of.Kind == HighEHClauseKind::SEHExcept;
    }
  });
  FinishesText = EmitFunctionWrapper && (FinishesText || Win32Cleanup);
  if (!FinishesText) {
    renderFunctionProjection(Func);
    return;
  }
  // What a hold needs besides goes where the finished text says.
  std::string Text;
  const size_t FirstAnchor =
      SourceRecorder ? SourceRecorder->positionBuffer() : 0;
  {
    llvm::raw_string_ostream TextOS(Text);
    llvm::raw_ostream *Saved = OS.redirect(&TextOS);
    const auto Restore = llvm::make_scope_exit([&] { OS.redirect(Saved); });
    renderFunctionProjection(Func);
  }
  const bool Moves = SourceRecorder && SourceRecorder->recordsPositions();
  if (Held) {
    Held->Complete = PrintedHolds == HeldHandlers;
    Held->Numbered = Numbered;
    const llvm::StringSet<> Routines = calledRoutines(Func);
    Held->Routines = &Routines;
    const auto Finished = c_stub::finishHeldDefinition(
        Text, *Held, [&](llvm::ArrayRef<csyntax::Token> Tokens) {
          return fitsGeneralRegisters(Func, Tokens, Routines);
        });
    HoldNames |= Finished.Names;
    if (Moves)
      for (const auto &Insertion : llvm::reverse(Finished.Insertions))
        SourceRecorder->insertIntoPositionBuffer(FirstAnchor, Insertion.At,
                                                 Insertion.Text.size());
  }
  if (Moves)
    SourceRecorder->appendPositionBuffer(FirstAnchor, Text.size(), OS.tell());
  OS << Text;
}

/// Only the x87 effects survive dead register elimination. Replace them
/// with the compiler's complete register-clearing contract, not a set of
/// temporary stores. Keep any ordinary computation or alternate exit.
static llvm::ArrayRef<HighStmt> callRegisterScrub(HighCWriter &W,
                                                  const HighFunc &Func,
                                                  const BinaryImage &Image) {
  constexpr unsigned Slots = 8;
  if (Image.Arch != Arch::X64 || Func.Body.size() < 2 * Slots + 1)
    return {};
  const auto &Ret = Func.Body.back();
  const bool HasResult = Ret.RetVal != nullptr;
  if (Ret.Kind != StmtKind::Return ||
      !Ret.CxxContinuationReturnTargets.empty() ||
      HasResult == Func.ReturnsNoValue)
    return {};
  // A value already in RAX can survive the exact same scrub minus
  // XOR EAX,EAX. Do not move a computation past the scrub or assume
  // that a second return register, a vector or x87 value survives it.
  const auto *Value =
      HasResult ? W.peelIntegerViewOps(Ret.RetVal.get()) : nullptr;
  if (HasResult && !Value)
    return {};
  if (Value &&
      ((Value->Kind != ExprKind::Var && Value->Kind != ExprKind::Const) ||
       !Value->Type || Value->Type->Kind != NdTypeKind::Int ||
       !Value->Type->Size || Value->Type->Size > sizeof(uint64_t)))
    return {};
  const auto Start = x64CallRegisterScrub(Image, Ret.Addr,
                                          Value ? X64ScrubResult::Preserved
                                                : X64ScrubResult::Cleared);
  if (!Start || Image.functionHasBytePatch(Func.Entry))
    return {};
  const auto Tail = llvm::ArrayRef(Func.Body).drop_back().take_back(2 * Slots);
  for (unsigned I = 0; I != Slots; ++I) {
    const auto &Read = Tail[2 * I];
    const auto &Push = Tail[2 * I + 1];
    // A discarded x87 result may still have its original SSA name
    // until statement rendering. A live destination must remain explicit.
    const bool Discarded =
        Push.Kind == StmtKind::ExprStmt ||
        (Push.Kind == StmtKind::Assign && !Push.KeepsName && Push.Dst &&
         Push.Dst->Kind == ExprKind::Var &&
         W.Analysis.DeadVars.count(W.varName(Push.Dst->Var)));
    if (Read.Addr != *Start + 2 * I || Push.Addr != Read.Addr ||
        Read.Kind != StmtKind::Assign || Read.KeepsName || !Read.Val ||
        Read.Val->Kind != ExprKind::Call ||
        Read.Val->IntrinsicId != Intrinsic::X87ReadControl ||
        !Read.Val->Operands.empty() || !Read.Dst ||
        Read.Dst->Kind != ExprKind::Var || Read.Dst->Var.Kind != MedVar::Temp ||
        (Value && Value->Kind == ExprKind::Var &&
         highSourceLocalIdentity(Value->Var) ==
             highSourceLocalIdentity(Read.Dst->Var)) ||
        !Discarded || !Push.Val || Push.Val->Kind != ExprKind::Call ||
        Push.Val->IntrinsicId != Intrinsic::X87LoadConstant)
      return {};
    const auto &Args = Push.Val->Operands;
    if (Args.size() != 2 || !Args[0] || Args[0]->Kind != ExprKind::Const ||
        Args[0]->ConstVal != 6 || !Args[1] || Args[1]->Kind != ExprKind::Var ||
        highSourceLocalIdentity(Args[1]->Var) !=
            highSourceLocalIdentity(Read.Dst->Var))
      return {};
  }
  bool OtherExit = false;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    OtherExit |= S.Kind == StmtKind::Return && &S != &Ret;
  });
  return OtherExit ? llvm::ArrayRef<HighStmt>() : Tail;
}

// Name the scalar snapshot used by a loop test, not the backing
// storage. The slot can change between reads; keep every memory access.
static const MedVar *counterSnapshot(const ExprPtr &Value, const HighStmt &Step,
                                     llvm::ArrayRef<HighStmt> Prefix,
                                     const ExprPtr &Head) {
  if (Value->Kind != ExprKind::Var || Value->Var.Kind != MedVar::Temp ||
      Value->Var.RenameTag >= 0 || !Value->Type ||
      Value->Type->Kind != NdTypeKind::Int ||
      (Value->Var.Size != 4 && Value->Var.Size != 8) ||
      Value->Type->Size != Value->Var.Size)
    return nullptr;
  if (Step.Kind != StmtKind::Store || Step.ObservedStore ||
      Step.MemoryOrdering != NdMemoryOrdering::None ||
      Step.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Step.StoreAddr || Step.StoreAddr->Kind != ExprKind::BinOp ||
      (Step.StoreAddr->Op != NdOp::INT_ADD &&
       Step.StoreAddr->Op != NdOp::INT_SUB) ||
      !Step.StoreVal || Step.StoreVal->Kind != ExprKind::BinOp ||
      Step.StoreVal->Op != NdOp::INT_ADD || !Step.StoreVal->Type ||
      Step.StoreVal->Type->Size != Value->Var.Size)
    return nullptr;
  const auto &Base = Step.StoreAddr->Operands[0];
  const auto &At = Step.StoreAddr->Operands[1];
  const auto &One = Step.StoreVal->Operands[1];
  if (Base->Kind != ExprKind::Var || Base->Var.Kind != MedVar::Reg ||
      At->Kind != ExprKind::Const || One->Kind != ExprKind::Const ||
      One->ConstVal != 1)
    return nullptr;
  auto ReadsIndex = [&](const ExprPtr &E) {
    if (!E || E->Kind != ExprKind::Load || E->SourceObservedLoad || !E->Type ||
        E->Type->Kind != NdTypeKind::Int || E->Type->Size != Value->Var.Size ||
        E->MemoryOrdering != NdMemoryOrdering::None ||
        E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    const auto &Addr = E->Operands.front();
    if (!Addr || Addr->Kind != ExprKind::BinOp ||
        Addr->Op != Step.StoreAddr->Op)
      return false;
    const auto &A = Addr->Operands[0];
    const auto &D = Addr->Operands[1];
    return A->Kind == ExprKind::Var && A->Var == Base->Var &&
           A->Var.RenameTag == Base->Var.RenameTag &&
           A->Var.Size == Base->Var.Size && D->Kind == ExprKind::Const &&
           D->ConstVal == At->ConstVal;
  };
  if (!ReadsIndex(Step.StoreVal->Operands.front()) ||
      (Head && !ReadsIndex(Head)))
    return nullptr;
  for (const auto &S : Prefix) {
    if (S.Kind == StmtKind::Block && S.Body.empty())
      continue;
    if (S.Kind != StmtKind::Assign || !S.Dst || S.Dst->Kind != ExprKind::Var)
      return nullptr;
    if (highSourceLocalIdentity(S.Dst->Var) ==
        highSourceLocalIdentity(Value->Var))
      return S.Dst->Var.Size == Value->Var.Size && ReadsIndex(S.Val)
                 ? &Value->Var
                 : nullptr;
  }
  return nullptr;
}

static const MedVar *testedIndex(const HighCWriter &W, const HighStmt &Loop) {
  // A structured loop can already put the test in its header.
  // Give the body snapshot a name only if the test, the copy and
  // the increment all read the same word. Never substitute the
  // test for a reload after the call.
  if (Loop.Kind == StmtKind::While && Loop.Cond &&
      Loop.Cond->Kind == ExprKind::BinOp &&
      (Loop.Cond->Op == NdOp::INT_SLESS || Loop.Cond->Op == NdOp::INT_LESS) &&
      Loop.Body.size() >= 3) {
    auto Work = llvm::ArrayRef(Loop.Body).drop_back();
    while (!Work.empty() && Work.front().Kind == StmtKind::Block &&
           Work.front().Body.empty())
      Work = Work.drop_front();
    if (Work.size() != 2 || Work.front().Kind != StmtKind::Assign ||
        !Work.front().Dst)
      return nullptr;
    const auto *Call = stmtCallExpr(Work.back());
    if (!Call)
      return nullptr;
    const auto *Index =
        counterSnapshot(Work.front().Dst, Loop.Body.back(), Work.take_front(),
                        Loop.Cond->Operands[0]);
    if (!Index)
      return nullptr;
    auto IndexedLoad = [&](const ExprPtr &Arg) {
      const auto *E = W.unwrapIntegerView(Arg.get());
      if (!E || E->Kind != ExprKind::Load)
        return false;
      const auto &Addr = E->Operands.front();
      if (Addr->Kind != ExprKind::BinOp || Addr->Op != NdOp::INT_ADD)
        return false;
      return llvm::any_of(Addr->Operands, [&](const ExprPtr &Term) {
        return Term->Kind == ExprKind::Var && Term->Var.Size == Index->Size &&
               highSourceLocalIdentity(Term->Var) ==
                   highSourceLocalIdentity(*Index);
      });
    };
    return llvm::any_of(Call->Operands, IndexedLoad) ? Index : nullptr;
  }
  if (Loop.Kind != StmtKind::While ||
      (Loop.Cond &&
       (Loop.Cond->Kind != ExprKind::Const || !Loop.Cond->ConstVal)) ||
      Loop.Body.size() < 3 || Loop.Body.back().Kind != StmtKind::Break)
    return nullptr;
  const auto &Test = Loop.Body[Loop.Body.size() - 2];
  if (Test.Kind != StmtKind::IfElse || !Test.Cond ||
      Test.Cond->Kind != ExprKind::BinOp ||
      (Test.Cond->Op != NdOp::INT_SLESSEQUAL &&
       Test.Cond->Op != NdOp::INT_LESSEQUAL) ||
      Test.ElseBody.size() < 2 ||
      Test.ElseBody.back().Kind != StmtKind::Continue)
    return nullptr;
  return counterSnapshot(Test.Cond->Operands[1],
                         Test.ElseBody[Test.ElseBody.size() - 2],
                         llvm::ArrayRef(Loop.Body).drop_back(2), nullptr);
}

void HighCWriter::renderFunctionProjection(const HighFunc &Func) {
  LoopIndexNames.clear();
  RecordViewNames.clear();
  CurrentFunc = &Func;
  collectItaniumInvokes(Func);
  // A Go function's flow, planned with the unit (collectGoExceptionReferences).
  GoLowered.reset();
  if (lowersGoExceptions(Func))
    GoLowered = planGoLowering(Func);
  FrameSlotOffsetsByName.reset();
  // The unit's declarations may have settled names since the last answer.
  FileScopeNamesOf = nullptr;
  StatedLocalTypes.clear();
  SourceLocalClasses.clear();
  FrameStorageActive = false;
  ProjectFrameAliasesIntoStorage = false;
  setFrameStorageSlots({});
  FrameRecordMembers.clear();
  FrameReadBytes.clear();
  FrameReachedBytes.clear();
  FrameRecordStart = 0;
  CompactStorage.reset();
  IndirectFrameRecord = false;
  FrameSlotNamesBeforeStorage.clear();
  CopyForward.clear();
  JoinPhiNames.clear();
  FieldForward.clear();
  FieldForwardSources.clear();
  FieldForwardTypes.clear();
  ArgumentLocals.clear();
  LocalArgumentTexts.clear();
  ComparisonTexts.clear();
  CaseTexts.clear();
  LocalConstants = {};
  PointerArgDestTypes.clear();
  PrintfLoads.clear();
  AmbiguousFrameAliases.clear();
  ValueForward.clear();
  AssignedValuesByName.clear();
  AssignedValuesIndexed = false;
  ProjectedResultNames.clear();
  PointerInitializer = nullptr;
  CallResultTypes.clear();
  UnknownOnlyNames.clear();
  CapturedEntryRegisters.clear();
  HasInterruptedEntry = false;
  DeferredUnknownFlags.clear();
  DeferredPartialWidths.clear();
  DeferredFlagConstants.clear();
  ReadingDeferredPayload = false;
  EmittingStmt = nullptr;
  AvailabilityFlow.reset();
  AvailabilityPoints.clear();
  AvailabilityValues.clear();
  SelectTests.clear();
  AssignedNames.clear();
  CtorSourceNames.clear();
  CxxThrowPrints.clear();
  CxxCatchNames.clear();
  CatchAliasTemps.clear();
  CatchAliasDefinitions.clear();
  DeclaredCNames.clear();
  ReachingCatchPtrs.clear();
  ReachingCatchFields.clear();
  ParamDisplayNames.clear();
  // Fixed source declarations may omit parameter spellings. Allocate their
  // names before any body analysis so the declaration, uses and local-variable
  // exclusion all observe the same identifier. Debug declarations retain
  // their separate parameter mapping (including hidden result parameters).
  if (Func.SourceTypeHint) {
    CProjectionIdentifierAllocator Identifiers;
    reserveParameterTypeNames(Identifiers, Func.SourceTypeHint->ReturnType);
    for (const auto &Param : Func.Params)
      reserveParameterTypeNames(Identifiers, Param.Type);
    if (!Func.Params.empty())
      reserveCalleeTypeNames(Identifiers, Func,
                             [&](const HighExpr &E) { return debugCallee(E); });
    for (size_t I = 0; I < Func.Params.size(); ++I) {
      const auto &Name = Func.Params[I].Name;
      if (!Name.empty())
        if (auto Identifier = Identifiers.allocate(Name, "nd_arg");
            Identifier != Name)
          ParamDisplayNames[static_cast<int>(I)] = std::move(Identifier);
    }
    for (size_t I = 0; I < Func.Params.size(); ++I)
      if (Func.Params[I].Name.empty())
        ParamDisplayNames[static_cast<int>(I)] =
            Identifiers.allocate("arg" + std::to_string(I), "nd_arg");
  }
  MemoryIdentifiers = GlobalIdentifierAllocator.localScope();
  MemoryTemporaries.clear();
  AddressTakenNames.clear();
  DeclaredCTypes.clear();
  RecordPointerLocations.clear();
  RecordPointerUses.clear();
  BitFieldStatements.clear();
  PrintedIntegerTypes.clear();
  UnsignedCarrierTexts.clear();
  WiderMemberTexts.clear();
  DeclaredResultTexts.clear();
  for (const auto &Param : Func.Params)
    MemoryIdentifiers.reserveName(Param.Name);
  for (const auto &Local : Func.Locals)
    MemoryIdentifiers.reserveName(Local.Name);
  // Settle the spelling before collecting any source-map uses.
  if (!Opts.FrameVariables || Opts.FrameVariables->empty())
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (auto *Index = testedIndex(*this, S); Index && !debugFunction(Func)) {
        auto [It, Inserted] =
            LoopIndexNames.try_emplace(std::pair{Index->Id, Index->SSAVer});
        if (Inserted)
          It->second = MemoryIdentifiers.allocate("i");
      }
    });
  bool UsesEntryStack = false;
  HighExprSet MemorySeen;
  std::function<void(const ExprPtr &)> ReserveNames = [&](const ExprPtr &E) {
    if (!E || !MemorySeen.insert(E.get()).second)
      return;
    UsesEntryStack |= E->Kind == ExprKind::IncomingStack;
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      if (E->Type && Opts.VariableTypes && !Opts.VariableTypes->Locals.empty())
        SourceLocalClasses[{Func.Entry, highSourceVariableId(E->Var)}] |=
            !SourceVariableTypes::compatible(E->Type, E->Var.Size) ? 4u
            : E->Type->Kind == NdTypeKind::Float                   ? 1u
                                                                   : 2u;
      MemoryIdentifiers.reserveName(varName(E->Var));
      if (Opts.SourceMap) {
        const auto Key =
            std::make_pair(Func.Entry, highSourceVariableId(E->Var));
        if (auto It = Opts.SourceMap->Variables.find(Key);
            It != Opts.SourceMap->Variables.end())
          It->second.Type = E->Type;
      }
    }
    if (E->Kind == ExprKind::Addr && E->Operands.size() == 1 &&
        E->Operands[0] &&
        (E->Operands[0]->Kind == ExprKind::Var ||
         E->Operands[0]->Kind == ExprKind::Phi))
      AddressTakenNames.insert(varName(E->Operands[0]->Var));
    E->forEachChildExpr(ReserveNames);
  };
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    forEachExprAndFilter(Stmt, ReserveNames);
  });
  // Use the same allocator as other generated identifiers. The synthetic
  // view name cannot shadow an argument, a global or another record.
  if (Opts.RecordDefinitions)
    for (const auto &S : Func.Body)
      if (S.KeepsName && S.Dst && S.Dst->Kind == ExprKind::Var &&
          S.Dst->Var.RenameTag >= 0 && S.Val && S.Val->SourcePointerType &&
          S.Val->SourcePointerType == S.Dst->Type &&
          S.Val->Op == NdOp::INT_ZEXT) {
        const auto &Base = S.Val->Operands.front();
        const std::string Stem =
            Base->Kind == ExprKind::Var && Base->Var.Kind == MedVar::Param
                ? varName(Base->Var) + "_view"
                : "record";
        RecordViewNames.emplace(S.Dst->Var.RenameTag,
                                MemoryIdentifiers.allocate(Stem));
      }
  IndirectReturnName.clear();
  if (const auto DebugFn = debugFunction(Func);
      !Func.SourceTypeHint && DebugFn &&
      isMsvcIndirectReturn(DebugFn->ReturnType, Opts.TheArch, Opts.Format))
    IndirectReturnName = "result";
  PrintedIndirectReturn = false;
  // The list can occur in a forwarded expression before we emit local
  // declarations. Reserve its identifier along with the other frame names.
  VaListName.clear();
  if (const auto *Va = currentVaStart()) {
    for (size_t I = 0; I < Va->NamedParams; ++I)
      if (const std::string Name = debugParamName(Func, I); !Name.empty())
        MemoryIdentifiers.reserveName(Name);
    const std::string Name = debugNameForDisplacement(Func, Va->VaList);
    VaListName = MemoryIdentifiers.allocate(Name, "arguments");
  }
  Analysis = {};
  Analysis.RecordVariableUses =
      Opts.SourceMap ||
      (Opts.VariableTypes && !Opts.VariableTypes->Locals.empty());
  // The passes below ask which statements C hides, and a copy of a frame
  // address into a name that is an alias of it is one.  They run before this
  // definition collects its frame slots, so they read the aliases the
  // declaration pass found in it, which is what a unit of this definition
  // alone has always given them.  The slots and aliases of the definition
  // this writer printed before must not answer instead: the text would depend
  // on the order the definitions are printed in, and so on how the threads
  // that print them were scheduled.
  FrameSlots.clear();
  FrameAliases.clear();
  if (DeclaredFrameAliases)
    if (const auto Own = DeclaredFrameAliases->find(&Func);
        Own != DeclaredFrameAliases->end())
      FrameAliases = Own->second;
  RegistrationStatements.clear();
  runAnalysisPasses(Func);
  collectNamedFrameSlots(Func);
  collectRegistrationStatements(Func);
  // A fixed slot write can be read later through an indexed address even if
  // no named slot load mentions it. Preserve those writes before the
  // local-only dead-store pass runs; the backing store is selected below.
  bool HasDynamicFrameIndex = false;
  auto CheckDynamicFrameIndex = [&](auto &&Self, const HighExpr &Expr) -> void {
    if (HasDynamicFrameIndex)
      return;
    if (reachesFrameThroughIndex(Expr)) {
      HasDynamicFrameIndex = true;
      return;
    }
    // An indirect callee loaded through such an address reads the frame too.
    Expr.forEachChildExpr([&](const ExprPtr &Child) { Self(Self, *Child); });
  };
  FinallyTransfers.clear();
  FinallyLandings = 0;
  bool HasX87Wait = false;
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    if (Stmt.Kind == StmtKind::SEHTry && Opts.Format == BinaryFormat::COFF)
      planFinallyTransfer(Stmt);
    if (Stmt.CallExpr && Stmt.CallExpr->IntrinsicId == Intrinsic::X87Wait)
      HasX87Wait = true;
    if (Stmt.Dst)
      CheckDynamicFrameIndex(CheckDynamicFrameIndex, *Stmt.Dst);
    if (Stmt.StoreAddr)
      CheckDynamicFrameIndex(CheckDynamicFrameIndex, *Stmt.StoreAddr);
    forEachRhsExprAndFilter(Stmt, [&](const ExprPtr &Expr) {
      if (Expr)
        CheckDynamicFrameIndex(CheckDynamicFrameIndex, *Expr);
    });
  });
  // Escaping object addresses make neighboring fields observable even when
  // no named load reads them. Indexed and escaped frames keep their stores.
  const bool PreserveFrameStores =
      HasDynamicFrameIndex || llvm::any_of(FrameSlots, [](const auto &Entry) {
        return Entry.second.AddressTaken || Entry.second.Chosen;
      });
  // Copy propagation belongs to the HighIR passes, which prove reaching
  // definitions. A function-wide textual alias map cannot represent loop
  // backedges, branches, or a later redefinition of a printed variable.
  Analysis.DeadStmts.insert(RegistrationStatements.begin(),
                            RegistrationStatements.end());
  if (!PreserveFrameStores)
    hideUnusedFrameSlotWrites(Func);
  {
    auto VarFn = [this](const MedVar &V) { return varName(V); };
    auto ArgLimit = [this](const HighExpr &E) {
      return renderedCallOperandBound(E);
    };
    auto AllArgs = [](const HighExpr &E) { return E.Operands.size(); };
    markHiddenControlDead(Func.Body);
    analyzeUnusedAssigns(Analysis, Func, VarFn, AllArgs);
    analyzeUnusedCallResults(Analysis, Func, VarFn, ArgLimit);
  }
  // Epilogue reloads of callee-save / param homes become DeadStmts above.
  // Re-hide those stores so unused `var_m10 = this` / `var_m18 = 0` drop.
  if (!PreserveFrameStores)
    hideUnusedFrameSlotWrites(Func);
  hideBitClearSlotCopies(Func);
  hideX86CallPushSetup(Func);
  collectNamedFrameSlots(Func);
  applyDebugCallSlotTypes(Func);
  propagateFrameSlotCopyTypes(Func);
  hideInteriorRecordFieldSlots();
  overlayPackedValueHomes(Func);
  // Reviving a merged definition after proving a fold would omit a write
  // that the generated C still executes. Settle visibility before the proof.
  collectFieldLoadTypes(Func);
  invalidateJoinPhiFrameAliases(Func);
  // Display-only: one mention of `x` so ValueForward can compose GetLength.
  foldSignedJleConds(const_cast<std::vector<HighStmt> &>(Func.Body));
  std::vector<ExprPtr> CaptureConversions;
  collectValueForward(Func, CaptureConversions);
  hideCleanupSlotCopyIntoCall(Func);
  collectFieldLoadForward(Func);
  collectTypedPointerArgDests(Func);
  foldCxxThrowConstructors(Func);
  nameCxxCatchObjects(Func);
  simulateCatchReaching(Func);
  collectUnusedCallStoreAlias(Func);
  collectCtorSourceNames(Func);
  collectCallResultNames(Func);
  {
    const std::vector<size_t> Indices = emittedParamIndices(Func);
    if (Indices.size() != Func.Params.size())
      for (size_t I = 0; I < Indices.size(); ++I)
        ParamDisplayNames[static_cast<int>(Indices[I])] =
            "arg" + std::to_string(I);
    if (!Indices.empty() &&
        stripLeadingUnderscores(Func.Name) == "security_check_cookie")
      ParamDisplayNames[static_cast<int>(Indices[0])] = "StackCookie";
  }

  // Escaping frame addresses may designate a multi-field object (for example
  // a stack Block). Separate C locals do not preserve offsets or adjacency.
  // An access through an aligned copy of the stack pointer keeps the whole
  // frame, whose layout the copy was computed for.
  bool AlignedFrame = false;
  bool NeedsFrameStorage = llvm::any_of(FrameSlots, [&](const auto &Entry) {
    const auto &[Offset, Slot] = Entry;
    if (!Slot.AddressTaken)
      return false;
    return !Slot.UsedAsMemory || !Slot.Type ||
           Slot.Type->Kind != NdTypeKind::Int ||
           SharedFrameStorage.count(Slot.Name) || !Slot.Outer.empty() ||
           !frameScalarHoldsBytes(Offset, Slot.Type->Size, Slot.BorrowedBytes);
  });
  // A fixed-width transfer across several independently read words needs
  // adjacency, not an entry stack pointer. Keep checking every other use
  // before choosing the record's bounds.
  BorrowedFrameSpan Span;
  const bool BorrowedRecord =
      NeedsFrameStorage && !ProjectFrameAliasesIntoStorage &&
      llvm::all_of(
          FrameSlots,
          [&](const auto &Entry) {
            const auto &[Offset, Slot] = Entry;
            return Slot.UsedAsMemory && Slot.Type &&
                   Slot.Type->Kind == NdTypeKind::Int && !Slot.RegionBytes &&
                   Slot.Outer.empty() && !Slot.Chosen &&
                   !SharedFrameStorage.count(Slot.Name) &&
                   (!Slot.AddressTaken || Slot.BorrowedBytes) &&
                   Span.add(Offset, Slot.Type->Size, Slot.BorrowedBytes);
          }) &&
      Span.complete();
  if (BorrowedRecord)
    NeedsFrameStorage = false;
  auto ContainsAlignedFrame = [&](auto &&Self, const HighExpr &Expr,
                                  unsigned Depth) -> bool {
    if (Depth == limits::kMaxFrameDisplacementDepth)
      return false;
    const HighExpr *Inner = unwrapIntegerView(&Expr);
    if (!Inner)
      return false;
    // A covered field is referenced by its offset in the record. No
    // observer of this expression sees the aligned base used to reach it.
    // A bare mask, escaping pointer or indexed use still needs that base.
    if (BorrowedRecord)
      if (auto Offset = certifiedFrameStorageDisplacement(*Inner);
          Offset && FrameSlots.count(*Offset))
        return false;
    if (Inner->Kind == ExprKind::BinOp && Inner->Op == NdOp::INT_AND &&
        certifiedFrameStorageDisplacement(*Inner))
      return true;
    for (const ExprPtr &Operand : Inner->Operands)
      if (Operand && Self(Self, *Operand, Depth + 1))
        return true;
    return false;
  };
  // FS and GS take a numeric offset. The ordinary local that happens to
  // have the same displacement cannot supply its stack base.
  auto NoteSegmentOffset = [&](NdMemoryAddressSpace Space,
                               const ExprPtr &Address) {
    if (Space != NdMemoryAddressSpace::Default && Address &&
        frameDisplacement(*Address)) {
      NeedsFrameStorage = true;
      ProjectFrameAliasesIntoStorage = true;
    }
  };
  auto VisitFrameUses = [&](auto &&Self, const HighExpr &Expr) -> void {
    if (NeedsFrameStorage && ProjectFrameAliasesIntoStorage)
      return;
    // A frame alias plus a run-time index cannot be a standalone C local.
    // Fixed slot accesses must share its backing bytes, including across a
    // catch funclet where Param 1 is the parent's establisher frame.
    if (reachesFrameThroughIndex(Expr)) {
      NeedsFrameStorage = true;
      ProjectFrameAliasesIntoStorage = true;
      return;
    }
    if ((Expr.Kind == ExprKind::Load || Expr.Kind == ExprKind::Store) &&
        !Expr.Operands.empty())
      NoteSegmentOffset(Expr.MemoryAddressSpace, Expr.Operands[0]);
    if (isNamedFrameMemory(Expr) || namedFrameSlot(Expr) ||
        frameDisplacement(Expr))
      return;
    if (Expr.Kind == ExprKind::Load && !Expr.Operands.empty() &&
        Expr.Operands[0] && frameDisplacement(*Expr.Operands[0]))
      return;
    if (Expr.Kind == ExprKind::Load && !Expr.Operands.empty()) {
      std::string Addr = exprStr(*Expr.Operands[0]);
      auto FwdIt = Analysis.StoreFwd.find(Addr);
      if (FwdIt != Analysis.StoreFwd.end()) {
        auto DepIt = Analysis.StoreFwdDeps.find(Addr);
        NeedsFrameStorage |= DepIt != Analysis.StoreFwdDeps.end() &&
                             DepIt->second.count("frame_base") != 0;
        return;
      }
    }
    if (Expr.Kind == ExprKind::Var && varName(Expr.Var) == "frame_base") {
      NeedsFrameStorage = true;
      return;
    }
    for (const ExprPtr &Operand : Expr.Operands)
      if (Operand)
        Self(Self, *Operand);
    if (Expr.IndirectTarget)
      Self(Self, *Expr.IndirectTarget);
  };
  auto ConsiderFrameUse = [&](const HighStmt &Stmt) {
    if ((NeedsFrameStorage && ProjectFrameAliasesIntoStorage) ||
        Analysis.DeadStmts.count(&Stmt) ||
        (InferredVoid && Stmt.Kind == StmtKind::Return))
      return;
    // A masked alignment of an authenticated frame address still needs the
    // aligned byte backing, even when an enclosing constant offset or a named
    // slot would otherwise stop the ordinary frame-use walk early.
    auto NoteAlignedFrame = [&](const ExprPtr &Expr) {
      if (Expr && ContainsAlignedFrame(ContainsAlignedFrame, *Expr, 0)) {
        AlignedFrame = true;
        NeedsFrameStorage = true;
        ProjectFrameAliasesIntoStorage = true;
      }
    };
    NoteAlignedFrame(Stmt.Dst);
    NoteAlignedFrame(Stmt.StoreAddr);
    forEachRhsExprAndFilter(Stmt, NoteAlignedFrame);
    if (NeedsFrameStorage && ProjectFrameAliasesIntoStorage)
      return;
    if (Stmt.Kind == StmtKind::Assign && Stmt.Dst && Stmt.Val &&
        Stmt.Dst->Kind == ExprKind::Var &&
        Stmt.Dst->Var.Kind != MedVar::Param && frameDisplacement(*Stmt.Val))
      return;
    if (Stmt.Kind == StmtKind::Store)
      NoteSegmentOffset(Stmt.MemoryAddressSpace, Stmt.StoreAddr);
    if (Stmt.Kind == StmtKind::Store && Stmt.StoreAddr &&
        namedFrameSlot(*Stmt.StoreAddr)) {
      if (Stmt.StoreVal)
        VisitFrameUses(VisitFrameUses, *Stmt.StoreVal);
      return;
    }
    if (Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
        Stmt.Dst->Kind == ExprKind::Load && !Stmt.Dst->Operands.empty() &&
        Stmt.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        namedFrameSlot(*Stmt.Dst->Operands[0])) {
      if (Stmt.Val)
        VisitFrameUses(VisitFrameUses, *Stmt.Val);
      return;
    }
    if (Stmt.Kind == StmtKind::Assign && Stmt.Dst)
      VisitFrameUses(VisitFrameUses, *Stmt.Dst);
    forEachRhsExprAndFilter(Stmt, [&](const ExprPtr &Expr) {
      if (Expr)
        VisitFrameUses(VisitFrameUses, *Expr);
    });
  };
  std::function<void(const std::vector<HighStmt> &, bool)> WalkFrameUses;
  WalkFrameUses = [&](const std::vector<HighStmt> &Stmts, bool InHandler) {
    const bool Saved = InEHClauseBody;
    InEHClauseBody = InHandler;
    for (const HighStmt &Stmt : Stmts) {
      if (!NeedsFrameStorage && sehCallbackReadsFrame(Stmt))
        NeedsFrameStorage = true;
      ConsiderFrameUse(Stmt);
      WalkFrameUses(Stmt.Body, InHandler);
      WalkFrameUses(Stmt.ElseBody, InHandler);
      WalkFrameUses(Stmt.DefaultBody, InHandler);
      for (const auto &C : Stmt.Cases)
        WalkFrameUses(C.Body, InHandler);
      for (size_t I = 0; I < Stmt.EHClauseBodies.size(); ++I) {
        const bool Cleanup =
            I < Stmt.EHClauses.size() &&
            Stmt.EHClauses[I].Kind == HighEHClauseKind::CxxCleanup;
        if (!Cleanup)
          WalkFrameUses(Stmt.EHClauseBodies[I], true);
      }
    }
    InEHClauseBody = Saved;
  };
  WalkFrameUses(Func.Body, false);
  // The funclets an invoke runs read the frame at the offsets the original's
  // read its establisher frame at.
  if (!MsvcInvokes.empty() && !MsvcCatchFunclet)
    NeedsFrameStorage = true;
  // A Go activation keeps the frame's address: the deferreturn path a
  // recovery jumps to reads the function's results from it, and the
  // open-coded deferred calls' bits and closures lie in it.
  if (GoLowered && Func.GoSource->Defers)
    NeedsFrameStorage = true;
  const bool CompactRecord =
      BorrowedRecord && !NeedsFrameStorage && !GoLowered && !MsvcCatchFunclet;
  NeedsFrameStorage |= BorrowedRecord;
  FrameStorageActive = NeedsFrameStorage;
  // A certified frame address prints as the storage member it names at each
  // use, rather than through the variable the machine kept it in:
  // - a frame pointer joined across a try's normal and exceptional edges is
  //   one address, which the C assignment on only one of them would not be;
  // - rebuilt storage has the host's pointer width, which a target-width
  //   integer temporary would truncate when 32-bit source is recompiled on a
  //   64-bit host.
  if (NeedsFrameStorage)
    ProjectFrameAliasesIntoStorage = true;
  // Text chosen before the storage replaces the slots, rewritten once the
  // storage's members are known.
  struct StorageViewSlot {
    int64_t Disp;
    TypeRef Type;
    int64_t RegionBytes;
    /// The record whose members the text names in the slot.
    TypeRef Record;
  };
  std::map<std::string, StorageViewSlot> StorageViewSlots;
  auto RewriteStorageViews = [&] {
    if (StorageViewSlots.empty())
      return;
    std::map<std::string, std::string> StorageViews, RecordViews;
    for (const auto &[Name, Slot] : StorageViewSlots) {
      StorageViews[Name] =
          frameStorageView(Slot.Disp, Slot.Type, Slot.RegionBytes);
      // A region of bytes has no members: the record at its start does.
      if (Slot.Record)
        RecordViews[Name] =
            frameStorageView(Slot.Disp, Slot.Record, /*RegionBytes=*/0);
    }
    auto RewriteSlotNames = [&](std::string &Text) {
      const auto IsIdent = [](char C) {
        return std::isalnum(static_cast<unsigned char>(C)) || C == '_';
      };
      std::string Out;
      for (size_t Pos = 0; Pos < Text.size();) {
        if (!IsIdent(Text[Pos]) || (Pos && IsIdent(Text[Pos - 1]))) {
          Out += Text[Pos++];
          continue;
        }
        size_t End = Pos;
        while (End < Text.size() && IsIdent(Text[End]))
          ++End;
        const std::string Token = Text.substr(Pos, End - Pos);
        const bool Member =
            Pos && (Text[Pos - 1] == '.' ||
                    (Pos > 1 && Text[Pos - 1] == '>' && Text[Pos - 2] == '-'));
        const auto &Views =
            End < Text.size() && Text[End] == '.' && RecordViews.count(Token)
                ? RecordViews
                : StorageViews;
        const auto View = Member ? Views.end() : Views.find(Token);
        Out += View == Views.end() ? Token : View->second;
        Pos = End;
      }
      Text = std::move(Out);
    };
    for (auto &[Name, Text] : FieldForward)
      RewriteSlotNames(Text);
    for (auto &[Name, Source] : CopyForward)
      RewriteSlotNames(Source);
    StorageViewSlots.clear();
  };
  if (NeedsFrameStorage || !Analysis.StoreFwd.empty()) {
    // Integer store-to-load forwarding and named C locals are exclusive.
    // Mixing them leaves later loads on `frame_base` after the seed `arg0`
    // store has already been deleted.
    // Member text and copy aliases chosen before this point can name a slot
    // that byte storage now replaces. Rewrite each such name as a typed view
    // of the same storage bytes, once the storage's members are known.
    const auto RecordOf = [](const NamedFrameSlot &Slot) -> TypeRef {
      for (const TypeRef &Type : {Slot.Type, Slot.CallType})
        if (Type && Type->Kind == NdTypeKind::Struct && !Type->IsEnum)
          return Type;
      return nullptr;
    };
    for (const auto &[Disp, Slot] : FrameSlots)
      if (!Slot.Name.empty())
        StorageViewSlots[Slot.Name] = {
            Disp, Slot.Type ? Slot.Type : NdType::makeInt(1), Slot.RegionBytes,
            RecordOf(Slot)};
    if (!NeedsFrameStorage)
      RewriteStorageViews();
    if (ProjectFrameAliasesIntoStorage)
      setFrameStorageSlots(FrameSlots);
    for (const auto &[Disp, Slot] : FrameSlots)
      if (!Slot.Name.empty() && Slot.Outer.empty() && !Slot.RegionBytes)
        FrameSlotNamesBeforeStorage[Disp] = Slot.Name;
    FrameSlots.clear();
    FrameSlotOffsetsByName.emplace();
    if (!ProjectFrameAliasesIntoStorage)
      FrameAliases.clear();
  } else {
    if (!PreserveFrameStores)
      typeSavedTextPointers(*this, Func);
    walkStmts(Func.Body, [&](const HighStmt &Stmt) {
      if (Stmt.Kind != StmtKind::Assign || !Stmt.Dst || !Stmt.Val ||
          Stmt.Dst->Kind != ExprKind::Var ||
          Stmt.Dst->Var.Kind == MedVar::Param || !frameDisplacement(*Stmt.Val))
        return;
      const std::string Name = varName(Stmt.Dst->Var);
      // A join PHI of several `&slot` homes still prints (`v26 = &a` /
      // `v26 = &b`). Hiding it as a unique frame alias drops the
      // declaration while writeStmt keeps the assigns.
      if (AmbiguousFrameAliases.count(Name))
        return;
      Analysis.DeadStmts.insert(&Stmt);
      Analysis.DeadVars.insert(Name);
    });
  }

  const auto DebugFn = debugFunction(Func);
  TypeRef ReturnType = InferredVoid ? NdType::makeVoid() : FuncReturnType;
  TypeRef IndirectReturnPtr;
  if (!Func.SourceTypeHint && DebugFn &&
      isMsvcIndirectReturn(DebugFn->ReturnType, Opts.TheArch, Opts.Format)) {
    IndirectReturnName = "result";
    InferredVoid = false;
    IndirectReturnPtr = FuncReturnType;
    ReturnType = IndirectReturnPtr;
    FuncReturnType = IndirectReturnPtr;
  }

  std::string FName = functionIdentifier(Func);
  const bool PrecallEntry = Opts.PrecallMemory != Win64PrecallMemory::None &&
                            Func.Entry == Opts.PrecallEntry;
  if (PrecallEntry) {
    if (currentVaStart() || Func.UsesNativeVariadicStack)
      throw std::invalid_argument(
          "original_call_state requires a fixed C entry");
    FName += Win64PrecallSuffix;
  }
  const auto RecordEntry =
      EmitFunctionWrapper && isMIPS(Opts.TheArch) && DebugFn
          ? mipsRecordEntry(Func, *DebugFn, ReturnType)
          : std::nullopt;
  if (RecordEntry) {
    FName = RecordEntry->BodyName;
    if (RecordEntry->BodyReturnsVoid) {
      ReturnType = NdType::makeVoid();
      FuncReturnType = ReturnType;
      InferredVoid = true;
    }
  }
  // A function that takes AArch64 result storage in X8 as its last parameter
  // keeps its symbol for a native entry, which moves X8 to the register this
  // C takes the storage in and branches to the body under a name of its own
  // (stateAArch64IndirectResults on LLVM C's route).
  bool ResultRefused = false;
  const std::optional<unsigned> ResultRegister =
      PrecallEntry || RecordEntry
          ? std::nullopt
          : aarch64ResultEntryRegister(Func, ResultRefused);
  if (ResultRefused)
    throw std::invalid_argument(
        "AArch64 result storage in X8 has no C form: the function takes it "
        "where no entry can move it");
  const std::string ResultEntryName = FName;
  std::string ResultEntry;
  if (ResultRegister &&
      *ResultRegister >= kAArch64CallWithResultIntegerArguments)
    noteAArch64ABISupport(Opts);
  if (ResultRegister)
    FName = kAArch64IndirectResultBodyPrefix + FName;

  writeItaniumSupport(Func);
  writeGoSupport(Func);
  LocalConstants.omitDefinitionsFrom(WindowsConstants);
  LocalConstants.writeBegin(OS);
  const auto RestoreConstants =
      llvm::scope_exit([&] { LocalConstants.writeEnd(OS); });
  llvm::ArrayRef<HighStmt> Scrub;
  const bool ScalarResult =
      FuncReturnType && FuncReturnType->Kind == NdTypeKind::Int &&
      FuncReturnType->Size && FuncReturnType->Size <= sizeof(uint64_t);
  if (EmitFunctionWrapper && InferredVoid == Func.ReturnsNoValue &&
      (InferredVoid || ScalarResult) && !PortableInterface && Opts.Image &&
      GotoTargets.empty() && GotoTargetUses.empty() && !currentVaStart() &&
      !GoLowered && ItaniumInvokes.empty() && MsvcInvokes.empty() &&
      SEHLandings.empty() && !PrecallEntry)
    Scrub = callRegisterScrub(*this, Func, *Opts.Image);
  if (EmitFunctionWrapper && Func.Entry && !PortableInterface)
    OS << "/* neverd.entry: 0x" << llvm::utohexstr(Func.Entry) << " */\n";
  if (EmitFunctionWrapper && !PortableInterface && !Func.SourceTypeHint &&
      Opts.Image && x86LinuxVerwSelector(*Opts.Image, Func.Entry, Func.Name)) {
    OS << X86LinuxVerwObject;
    return;
  }
  // A definition whose identifier is not its symbol names the symbol as its
  // language does (`QDomNode::nodeType() const`, `main.main`) or as the image
  // spells it (`_fini`), unless the debug name's comment below says the same.
  const bool DebugNameComment =
      !Func.DebugName.empty() && Func.DebugName != Func.Name;
  if (Opts.EmitComments)
    if (auto Symbol = FunctionSymbolNames.find(&Func);
        Symbol != FunctionSymbolNames.end())
      if (const std::string Demangled = symbolComment(Symbol->second, FName);
          !Demangled.empty() &&
          !(DebugNameComment && Demangled == Func.DebugName)) {
        if (!EmitFunctionWrapper)
          emitIndent(1);
        OS << "/* " << Demangled << " */\n";
      }

  if (Opts.EmitComments && DebugNameComment) {
    if (!EmitFunctionWrapper)
      emitIndent(1);
    OS << "/* " << Func.DebugName;
    if (!Func.SourceFile.empty())
      OS << " @ " << Func.SourceFile << ":" << Func.SourceLine;
    OS << " */\n";
  }

  writeExceptionAnnotation(Func);
  if (Opts.EmitComments && DebugFn && !DebugFn->PrototypeLibrary.empty() &&
      !DebugFn->PrototypeDeclaration.empty()) {
    // The prototype the signature comes from, as its library declares it.
    std::string Declaration = DebugFn->PrototypeDeclaration;
    for (size_t At = Declaration.find("*/"); At != std::string::npos;
         At = Declaration.find("*/", At))
      Declaration.insert(At + 1, " ");
    OS << "/* neverd.prototype: " << DebugFn->PrototypeLibrary << ": "
       << Declaration << " */\n";
  } else if (Opts.EmitComments && DebugFn) {
    OS << "/* neverd.debug: return=";
    if (const TypeRef Return = DebugFn->ReturnType; !Return)
      OS << "(none)";
    else if (hasCSpelling(Return))
      OS << typeToC(Return);
    else
      OS << "(no C type)";
    OS << " params=" << DebugFn->Params.size() << " */\n";
  }

  if (!EmitFunctionWrapper && Func.AArch64SVEContextRestore) {
    writeAArch64SVEContextRestore(OS, *Func.AArch64SVEContextRestore);
    return;
  }
  const bool Win32WaitFrame =
      Opts.TheArch == Arch::X86 && HasX87Wait && !FinallyTransfers.empty();
  if (EmitFunctionWrapper) {
    if (!RegistrationCaptures.empty()) {
      OS << c_stub::ClangRegistrationCapture;
      // Keep the exceptional successor of a resume inside a cleanup. With
      // noreturn, Clang can remove the handler selected by the first pass.
      OS << R"c(#if defined(__clang__) && defined(_MSC_VER) && defined(__i386__)
extern void __cdecl __neverd_eh_resume_jump(int32_t *, int32_t) __asm__("__longjmpex");
#else
#define __neverd_eh_resume_jump _longjmpex
#endif
)c";
    }
    // With an aligned Win32 registration frame, Clang can allocate the frame
    // base to a register reserved by inline assembly. Keep FWAIT in its real
    // protected instruction range rather than moving it to a helper.
    c_stub::FaultCare Care = careOverFaults(Func);
    if (Win32WaitFrame)
      Care = c_stub::FaultCare::InMemory;
    const auto WriteCare = [&] {
      if (FinishesText)
        Held = c_stub::HeldDefinition{static_cast<size_t>(OS.tell()), Care};
      else
        c_stub::writeFaultCare(OS, Care);
    };
    if (!RecordEntry)
      WriteCare();
    // The runtime enters an unwind action with its parent's EBP. Reading
    // the saved frame link requires the action's own prologue.
    if (UnwindActionParent != InvalidVA)
      OS << "__attribute__((noinline)) ";
    if (isLocalWin64Definition(Func.Entry))
      OS << "static ";
    const auto UD0Entry = Opts.TheArch == Arch::X64
                              ? x86UD0EntryBody(Opts.Image, Func)
                              : std::nullopt;
    const auto LinuxFrame =
        Opts.Image && !Func.SourceTypeHint
            ? x86LinuxNativeFrame(*Opts.Image, Func.Entry, Func.Name)
            : std::string{};
    if (!LinuxFrame.empty())
      OS << "/* Physical Linux entry: incoming registers and stack, not a C "
            "call. */\n"
            "__attribute__((naked)) ";
    if (Func.AArch64SVEContextRestore && Opts.Image &&
        Opts.Image->AArch64LinuxKernel &&
        Opts.Image->AArch64LinuxKernel->isExceptionVectorTable(Func.Entry))
      OS << "__attribute__((aligned("
         << AArch64LinuxKernelMetadata::VectorAlignment << "))) ";
    const bool VariadicBridge =
        Func.AArch64SVEContextRestore && Func.IsVariadic;
    if (UD0Entry || (Func.AArch64SVEContextRestore && !VariadicBridge))
      OS << "__attribute__((naked)) ";
    if (RecordEntry) {
      OS << RecordEntry->Declaration << ";\n";
      WriteCare();
      OS << "static ";
    }
    if (isMIPS(Opts.TheArch))
      OS << mips::sourceCompilerCAttribute(
          Opts.TheArch, Opts.Image,
          MIPSScalarHelpers.count({Intrinsic::MIPSReadDSPControl, 0}) ||
              MIPSScalarHelpers.count({Intrinsic::MIPSWriteDSPControl, 0}));
    if (Opts.Image && isMIPS(Opts.TheArch))
      if (const auto Mode = Opts.Image->instructionModeAt(Func.Entry))
        OS << mips::instructionModeCAttribute(*Mode);
    if (Opts.Image && !Func.SourceTypeHint)
      if (dispatchFrame(Func.Entry))
        c_stub::writeDispatchFramePreamble(OS);
    std::string TargetFeatures =
        Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64
            ? x86CIntrinsicTargetFeatures(Func)
        : Opts.TheArch == Arch::ARM || Opts.TheArch == Arch::AArch64
            ? armCIntrinsicTargetFeatures(Func)
            : std::string();
    if (NeedsAArch64ShadowStack &&
        (!Func.ReturnProtection || !Func.ReturnProtection->ShadowCallStack))
      OS << kReturnProtectionCNoShadowStack;
    if (Opts.TheArch == Arch::AArch64 && Func.ReturnProtection) {
      if (!TargetFeatures.empty())
        TargetFeatures += ",";
      TargetFeatures += aarch64ReturnProtectionCTarget(*Func.ReturnProtection);
    }
    if (!TargetFeatures.empty())
      OS << "__attribute__((target(\"" << TargetFeatures << "\")))\n";
    if (!Scrub.empty()) {
      for (const auto &S : Scrub)
        Analysis.DeadStmts.insert(&S);
      auto Attribute = [&](auto &Self, size_t I) -> void {
        if (I == Scrub.size())
          OS << "__attribute__((zero_call_used_regs(\"all\")))\n";
        else
          writeObserved(Scrub[I], [&] { Self(Self, I + 1); });
      };
      Attribute(Attribute, 0);
    }

    // A word of the entry stack kept in a slot nothing reads prints nothing.
    if (UsesEntryStack) {
      UsesEntryStack = false;
      std::function<void(const ExprPtr &)> Reads = [&](const ExprPtr &E) {
        if (!E || UsesEntryStack)
          return;
        UsesEntryStack = E->Kind == ExprKind::IncomingStack;
        E->forEachChildExpr(Reads);
      };
      walkStmts(Func.Body, [&](const HighStmt &Stmt) {
        if (!Analysis.DeadStmts.count(&Stmt))
          forEachExprAndFilter(Stmt, Reads);
      });
    }
    const bool EntryStack = UsesEntryStack && (Opts.TheArch == Arch::X86 ||
                                               Opts.TheArch == Arch::X64);
    const bool NativeEntry =
        Func.UsesNativeVariadicStack && Opts.TheArch == Arch::AArch64;
    if (NativeEntry || EntryStack ||
        (Opts.Image && isX86LinuxPatchableEntry(*Opts.Image, Func.Entry)))
      OS << c_stack::kRetainStackFrame;
    if (Func.DoesNotReturn && !isProgramMain(Func))
      OS << "_Noreturn ";
    OS << conventionPrefix(Func, DebugFn);
    CProjectionIdentifierAllocator ParameterIdentifiers;
    std::string Declarator = FName + "(";
    const std::vector<size_t> ParamIndices = emittedParamIndices(Func);
    const bool Indirect = !IndirectReturnName.empty();
    size_t Emitted = 0;
    VaStartLastNamed.clear();
    const auto RememberParameter = [&](const TypeRef &Type,
                                       const std::string &Identifier) {
      // Machine expressions may read a declared float as integer bits.
      // Both ordinary and source-bound parameters have the declaration's
      // scalar type, just as local variables do.
      if (const TypeRef Display = Type;
          Display && ((Display->Kind == NdTypeKind::Int && !Display->IsEnum) ||
                      Display->Kind == NdTypeKind::Float))
        DeclaredCTypes.emplace(Identifier, Display);
    };
    // The parameters' identifiers, which a native entry passes on.
    std::vector<std::string> DeclaredParameters;
    auto emitParam = [&](TypeRef Ty, std::string Name) {
      if (Emitted > 0)
        Declarator += ", ";
      const std::string Identifier =
          ParameterIdentifiers.allocate(Name, "nd_arg");
      DeclaredParameters.push_back(Identifier);
      Declarator += declaredAs(Ty, Identifier);
      VaStartLastNamed = Identifier;
      RememberParameter(Ty, Identifier);
      ++Emitted;
    };
    const bool HighIRIncludesSret =
        Indirect && DebugFn && highIRIncludesIndirectReturn(Func, *DebugFn);
    const bool MemberSret =
        Indirect && DebugFn && isWin64MemberIndirectReturn(*DebugFn);
    const int SretId = DebugFn ? indirectReturnParamId(*DebugFn) : 0;
    auto emitHighIRParam = [&](size_t PI) {
      TypeRef Ty = emittedParamType(Func, PI);
      std::string Name = Func.Params[PI].Name;
      if (auto It = ParamDisplayNames.find(static_cast<int>(PI));
          It != ParamDisplayNames.end())
        Name = It->second;
      if (DebugFn && !Func.SourceTypeHint)
        if (std::string Debug = debugParamName(Func, PI); !Debug.empty())
          Name = std::move(Debug);
      if (Func.SourceTypeHint && PI < Func.SourceTypeHint->Parameters.size()) {
        if (Emitted)
          Declarator += ", ";
        auto Parameter = Func.SourceTypeHint->Parameters[PI];
        Parameter.Type = Ty;
        const std::string Identifier =
            ParameterIdentifiers.allocate(Name, "nd_arg");
        DeclaredParameters.push_back(Identifier);
        Declarator += sourceParameterType(Parameter, Identifier);
        RememberParameter(Ty, Identifier);
        ++Emitted;
      } else
        emitParam(Ty, Name);
    };
    if (MemberSret && HighIRIncludesSret) {
      if (!ParamIndices.empty())
        emitHighIRParam(ParamIndices[0]);
      emitParam(IndirectReturnPtr, IndirectReturnName);
      for (size_t I = 1; I < ParamIndices.size(); ++I) {
        const size_t PI = ParamIndices[I];
        if (static_cast<int>(PI) == SretId)
          continue;
        emitHighIRParam(PI);
      }
    } else {
      // A result pointer found where it arrives is a recovered parameter of
      // its own, printed in its place (bindIndirectReturnByLocation).
      if (DebugFn)
        bindParams(Func);
      const bool Placed = DebugFn && IndirectReturnPlaced;
      if (Indirect && !MemberSret && !Placed)
        emitParam(IndirectReturnPtr, IndirectReturnName);
      for (size_t I = 0; I < ParamIndices.size(); ++I) {
        const size_t PI = ParamIndices[I];
        if (HighIRIncludesSret && !MemberSret && PI == 0)
          continue;
        emitHighIRParam(PI);
      }
      if (Indirect && MemberSret && !HighIRIncludesSret && !Placed)
        emitParam(IndirectReturnPtr, IndirectReturnName);
    }
    // The declared parameters the code never reads, which its callers pass.
    for (const size_t Index :
         RecordEntry ? std::vector<size_t>() : unreadDeclaredParams(Func)) {
      const std::string &Name = DebugFn->Params[Index].first;
      emitParam(unreadDeclaredParamType(Func, Index),
                Name.empty() ? "unread" + std::to_string(Index) : Name);
    }
    if ((currentVaStart() || Func.UsesNativeVariadicStack) && Emitted > 0)
      Declarator += ", ...";
    if (PrecallEntry) {
      if (Emitted)
        Declarator += ", ";
      Declarator += win64PrecallParameters(Opts.PrecallMemory);
    } else if (Emitted == 0)
      Declarator += "void";
    // A unit of one function links back by the image's symbol for it when
    // its identifier is another, as Rust's drop glue
    // `core_ptr_drop_in_place`: a declaration before the definition names
    // the symbol. The image's own copy of a C library routine keeps out of
    // the routine's name, which it would otherwise take from the library.
    // The native entry of a function that takes result storage in X8,
    // printed after the body: the declarator's parameters, the entry's
    // name, and the symbol below.
    const std::string EntryDeclarator =
        ResultRegister ? ResultEntryName + Declarator.substr(FName.size())
                       : std::string();
    llvm::raw_string_ostream EntryOS(ResultEntry);
    std::string BridgeSymbol;
    if (linksSelectedDefinition(Func.Entry) && Opts.Image && Func.Entry &&
        !PrecallEntry && !RecordEntry && !HeaderRoutineCopies.count(&Func))
      if (const std::string &Symbol = imageFunctionNameAt(Func.Entry);
          !Symbol.empty() && !isSynthesizedFuncName(Symbol)) {
        const llvm::StringRef CName =
            cNameOfSymbol(Symbol, Opts.Format, Opts.TheArch);
        if (ResultRegister && CName != ResultEntryName) {
          EntryOS << declaredAs(ReturnType, EntryDeclarator + ")")
                  << " __asm__(\"";
          EntryOS.write_escaped(
              symbolOfCName(CName, Opts.Format, Opts.TheArch));
          EntryOS << "\");\n";
        } else if (!ResultRegister && CName != FName) {
          OS << declaredAs(ReturnType, Declarator + ")") << " __asm__(\"";
          OS.write_escaped(symbolOfCName(CName, Opts.Format, Opts.TheArch));
          OS << "\");\n";
          if (VariadicBridge)
            BridgeSymbol = symbolOfCName(CName, Opts.Format, Opts.TheArch);
        }
      }
    if (ResultRegister)
      EntryOS << aarch64ResultEntryC(
          declaredAs(ReturnType, EntryDeclarator + ")"), ResultEntryName,
          *ResultRegister, FName, DeclaredParameters,
          ReturnType && ReturnType->Kind != NdTypeKind::Void);
    // The native entry refers to this private body by its assembly name.
    if (ResultRegister)
      OS << "static __attribute__((used)) ";
    const auto Signature = declaredAs(ReturnType, Declarator + ")");
    // The snapshot thunk forwards platform arguments. Go assembly can
    // preserve the same registers but uses its own entry contract.
    if (Opts.TheArch == Arch::X64 && !CapturedEntryRegisters.empty() &&
        (!Opts.Image || !isGoCode(*Opts.Image, Func.Entry)) && !EntryStack &&
        !Indirect && !RecordEntry && !PrecallEntry && !Func.DoesNotReturn &&
        !Func.UsesNativeVariadicStack && TargetFeatures.empty() &&
        conventionPrefix(Func, DebugFn).empty() &&
        Emitted == ParamIndices.size() && ReturnType) {
      auto Word = [](const TypeRef &T) {
        return T &&
               (T->Kind == NdTypeKind::Int || T->Kind == NdTypeKind::Ptr) &&
               T->Size <= 8;
      };
      if ((ReturnType->Kind == NdTypeKind::Void || Word(ReturnType)) &&
          llvm::all_of(ParamIndices, [&](size_t I) {
            return Word(emittedParamType(Func, I));
          })) {
        llvm::SmallVector<uint64_t, 8> Registers(CapturedEntryRegisters.begin(),
                                                 CapturedEntryRegisters.end());
        HasInterruptedEntry =
            writeX64InterruptedEntry(OS, Signature, FName, typeToC(ReturnType),
                                     Declarator + ")", Emitted, Registers);
      }
    }
    const auto *First =
        Func.Body.empty() ? nullptr : Func.Body.front().Val.get();
    if (VariadicBridge) {
      if (BridgeSymbol.empty()) {
        OS << Signature << ";\n";
        BridgeSymbol = FName;
      }
      writeAArch64VariadicBridge(OS,
                                 GlobalIdentifierAllocator.allocate(
                                     "__neverd_tail_" + FName, "nd_tail"),
                                 BridgeSymbol);
    } else if (First && Opts.Format == BinaryFormat::COFF &&
               c_stub::isStartupCapture(Opts.TheArch, Func, *First))
      c_stub::writeStartupEntry(OS, Opts.TheArch, Signature, FName,
                                typeToC(ReturnType));
    else if (!HasInterruptedEntry)
      OS << Signature << " {\n";
    if (auto It = Win32CxxBodies.find(&Func);
        It != Win32CxxBodies.end() &&
        (typeToC(ReturnType) == "int32_t" ||
         typeToC(ReturnType) == "uint32_t") &&
        DeclaredParameters.size() == Func.Params.size() &&
        (DeclaredParameters.empty() ||
         (DeclaredParameters.front() == "arg0" &&
          (typeToC(emittedParamType(Func, 0)) == "int32_t" ||
           typeToC(emittedParamType(Func, 0)) == "uint32_t")))) {
      const auto &Body = It->second;
      std::optional<std::string> Address;
      if (Body.Word) {
        Address = imageBackingAddress(Body.Word);
        if (!Address)
          if (auto Name = imageObjectName(Body.Word))
            Address = "&" + *Name;
      }
      if (!Body.Word || Address) {
        OS << Body.render(Address.value_or(""));
        return;
      }
    }
    if (Func.AArch64SVEContextRestore) {
      writeAArch64SVEContextRestore(OS, *Func.AArch64SVEContextRestore);
      OS << "}\n";
      return;
    }
    if (!LinuxFrame.empty()) {
      c_stub::writeDispatchFrameBody(OS, LinuxFrame);
      return;
    }
    if (UD0Entry) {
      OS << *UD0Entry;
      return;
    }
    if (NativeEntry || EntryStack) {
      emitIndent(1);
      OS << llvm::formatv(
          c_stack::kStackIntrinsicDecl.data(), c_stack::kNativeEntrySPName,
          EntryStack
              ? llvm::StringRef("llvm.addressofreturnaddress.p0")
              : llvm::Intrinsic::getBaseName(llvm::Intrinsic::sponentry));
    }
    if (Opts.Image && !Func.SourceTypeHint)
      if (const auto &Frame = dispatchFrame(Func.Entry)) {
        c_stub::writeDispatchFrameBody(OS, x64DispatchFrameAssembly(*Frame));
        return;
      }
  }
  if (Opts.EmitComments) {
    writeSourceImageStringComments(OS, Func.ImageBytes);
    for (const auto &Bytes : Func.FrameBytes)
      if (const auto Text = sourceFrameStringComment(Bytes)) {
        emitIndent(1);
        OS << "/* " << *Text << " */\n";
      }
  }
  if (Func.Body.empty()) {
    // Conversion produced no statements.  An empty `{ }` looks like a
    // successful leaf; trap instead so coverage cannot treat this as a body.
    emitIndent(1);
    OS << "/* neverd: no structured body */\n";
    if (EmitFunctionWrapper) {
      emitIndent(1);
      OS << "__builtin_trap();\n";
      OS << "}\n";
    }
    return;
  }

  std::set<std::string> ParamNames;
  for (auto &P : Func.Params)
    ParamNames.insert(P.Name);
  if (!IndirectReturnName.empty())
    ParamNames.insert(IndirectReturnName);
  if (DebugFn) {
    for (const auto &Param : DebugFn->Params)
      if (!Param.first.empty())
        ParamNames.insert(Param.first);
    // What the parameters print as, such as `p_8` for a record's second
    // register.
    for (size_t PI = 0; PI < Func.Params.size(); ++PI)
      if (std::string Name = debugParamName(Func, PI); !Name.empty())
        ParamNames.insert(std::move(Name));
  }
  for (const auto &[_, Name] : ParamDisplayNames)
    if (!Name.empty())
      ParamNames.insert(Name);
  if (Func.FrameSize > 0 || Func.FrameHeadroom > 0)
    ParamNames.insert("frame_base");
  // The storage's base, declared once the body shows it reads it: every
  // access a member names reaches the storage through the member.
  std::string FrameBaseDeclaration;
  std::optional<uint64_t> GoFrameBase;
  if (NeedsFrameStorage && (Func.FrameSize > 0 || Func.FrameHeadroom > 0)) {
    uint64_t LowerSize = checkedStackAlign(
        Func.FrameSize > 0 ? static_cast<uint64_t>(Func.FrameSize) : 0);
    const auto Bias = Func.PrivateFrameBias;
    uint64_t UpperSize =
        checkedStackAlign(!Bias && Func.FrameHeadroom > 0
                              ? static_cast<uint64_t>(Func.FrameHeadroom)
                              : 0);
    uint64_t EntryResidue =
        Bias ? 0
             : syntheticEntryStackResidue(Opts.TheArch, Opts.Format,
                                          Func.EntryKind);
    uint64_t FrameBaseOffset = checkedStackAdd(LowerSize, EntryResidue);
    uint64_t StorageSize = checkedStackAdd(FrameBaseOffset, UpperSize);
    GoFrameBase = FrameBaseOffset;
    // What reads the frame by the original's layout keeps every byte of it: a
    // funclet or filter handed the frame, a recovery, a borrowed or realigned
    // record and text settled before the storage was chosen.
    const bool ReadByLayout =
        CompactRecord || Bias || Win32WaitFrame || AlignedFrame ||
        !MsvcInvokes.empty() || MsvcCatchFunclet || currentVaStart() ||
        (GoLowered && Func.GoSource->Defers) || sehCallbackReadsFrame(Func) ||
        llvm::any_of(Analysis.StoreFwdDeps, [](const auto &Entry) {
          return Entry.second.count("frame_base") != 0;
        });
    collectFrameRecordMembers(
        Func, static_cast<int64_t>(FrameBaseOffset) - Bias, StorageSize,
        ReadByLayout ? std::nullopt : Func.ObjectRegions);
    // Rebase only the exact scalar layout the borrow proof saw. A debug
    // overlay, raw byte view or any other kind of access keeps the full
    // backing and its original entry residue.
    if (CompactRecord && !Bias && !Win32WaitFrame &&
        !FrameRecordMembers.empty() &&
        FrameRecordMembers.size() == FrameStorageSlots.size() &&
        llvm::all_of(FrameRecordMembers, [&](const auto &Entry) {
          const auto &[Disp, Member] = Entry;
          const auto Slot = FrameStorageSlots.find(Disp);
          return Member.Type && Member.Type->Kind == NdTypeKind::Int &&
                 Slot != FrameStorageSlots.end() && Slot->second.Type &&
                 Slot->second.Type->Size == Member.Size;
        })) {
      FrameBaseOffset = static_cast<uint64_t>(-Span.first());
      StorageSize = static_cast<uint64_t>(Span.end() - Span.first());
    }
    FrameRecordStart = Bias - static_cast<int64_t>(FrameBaseOffset);
    // Any function that Clang expands into this one may hold an assembly.
    IndirectFrameRecord = Win32Cleanup && !CompactStorage;
    const std::string RecordAddress =
        (IndirectFrameRecord ? "" : "&") + kFrameStorageName.str();
    // The establisher frame, as far below the entry stack pointer in the
    // storage as in the original.
    if (!MsvcInvokes.empty() && !MsvcCatchFunclet &&
        MsvcEstablisherBytes <= FrameBaseOffset &&
        Func.ArmCxxLocalBytes <= FrameBaseOffset)
      MsvcEstablisherFrame =
          "(void *)((uint8_t *)" + RecordAddress + " + " +
          std::to_string(FrameBaseOffset - MsvcEstablisherBytes) + ")";
    const std::string FrameBaseInit =
        hasMIPS32BitAddressIn64BitGPR(Opts.TheArch)
            ? "const int64_t frame_base = (int64_t)(intptr_t)"
            : "const uintptr_t frame_base = (uintptr_t)";
    if (CompactStorage) {
      FrameBaseDeclaration = writeSplitFrameStorage(Func, FrameBaseInit);
    } else if (FrameRecordMembers.empty() && !IndirectFrameRecord) {
      emitIndent(1);
      OS << "_Alignas(" << kSyntheticStackAlignment << ") uint8_t "
         << kFrameStorageName << "[" << StorageSize << "];\n";
      FrameBaseDeclaration = FrameBaseInit + "(" + kFrameStorageName.str() +
                             " + " + std::to_string(FrameBaseOffset) + ")";
    } else {
      // The members at their byte offsets, the gaps named by offset as IDA
      // names a structure's gaps. The tag is the function's own: the C++,
      // Go and Rust views read every record into one namespace.
      const std::string Tag = "struct frame_" + llvm::utohexstr(Func.Entry);
      const FrameRegion Whole{FrameRecordStart,
                              FrameRecordStart +
                                  static_cast<int64_t>(StorageSize)};
      if (FrameRecordMembers.empty()) {
        OS << c_stub::win32AlignedBytes(StorageSize, kFrameStorageName);
      } else if (IndirectFrameRecord) {
        writeFrameRecord(Tag, FramePiece{Whole}, StorageSize, 1);
        OS << ";\n" << c_stub::win32AlignedRecord(Tag, kFrameStorageName);
      } else {
        writeFrameRecord(Tag, FramePiece{Whole}, StorageSize,
                         kSyntheticStackAlignment);
        OS << " " << kFrameStorageName << ";\n";
      }
      FrameBaseDeclaration = FrameBaseInit + "((uint8_t *)" + RecordAddress +
                             " + " + std::to_string(FrameBaseOffset) + ")";
    }
    // Form the architectural value in integer space, not as a pointer
    // before the beginning of the storage object.
    if (Bias)
      FrameBaseDeclaration += " - " + std::to_string(Bias);
    // The rebuilt storage has the host's pointer width, which a 64-bit
    // target's source is compiled with: frame arithmetic is uint64_t already.
    const uint16_t PointerBytes = getTargetRegInfo(Opts.TheArch).PointerSize;
    if (PointerBytes == sizeof(uint64_t))
      DeclaredCTypes.emplace("frame_base",
                             NdType::makeInt(PointerBytes, /*Signed=*/false));
  }
  RewriteStorageViews();
  // The shared frame layout may have proved a slot holds an out parameter's
  // record pointer. Publish that type through its loads and copies before
  // declaring locals and projecting their fields; keep the earlier value
  // forwarding proofs, so a later call cannot change a saved pointer's value.
  if (!FrameRecordMembers.empty())
    collectFieldLoadTypes(Func);
  // The final frame layout decides whether a compound update is legal.
  // Hiding its load while it still names an independent slot can leave an
  // undefined temporary when shared storage changes that decision.
  hideIncrementOnlyLoads(Func);
  std::set<std::string> PrintedAddrSlots;
  std::set<std::string> PrintedSlotStores;
  llvm::SmallVector<std::pair<const HighStmt *, std::string>> PrintedWrites;
  std::set<std::string> PrintedSlotLoads;
  std::set<std::string> SlotNames;
  for (const auto &[Disp, Slot] : FrameSlots)
    SlotNames.insert(Slot.Name);
  for (const auto &[Disp, Slot] : FrameStorageSlots)
    SlotNames.insert(Slot.Name);
  auto WalkPrintedAddr = [&](const HighExpr &Root, bool AsAddress = false) {
    std::function<void(const HighExpr &, bool)> Walk = [&](const HighExpr &N,
                                                           bool AsAddress) {
      if (N.Kind == ExprKind::Var || N.Kind == ExprKind::Phi) {
        if (!AsAddress)
          if (auto Slot = namedFrameSlot(N))
            PrintedAddrSlots.insert(*Slot);
        const std::string Own = varName(N.Var);
        const std::string Name = copyForwardName(Own);
        // A copy of a slot prints as the slot, which it reads there: a
        // clause's `t3 = var_m18` printed `longjmp(var_m18, 1)`, and the
        // parent's store of its argument to that home must stay.
        if (Name != Own && SlotNames.count(Name))
          PrintedSlotLoads.insert(Name);
        if (auto Fwd = ValueForward.find(Name);
            Fwd != ValueForward.end() && Fwd->second)
          Walk(*Fwd->second, AsAddress);
        return;
      }
      if (!AsAddress && N.Kind == ExprKind::Addr && !N.Operands.empty() &&
          N.Operands[0] && N.Operands[0]->Kind == ExprKind::Load &&
          !N.Operands[0]->Operands.empty() && N.Operands[0]->Operands[0]) {
        if (auto Name = namedFrameSlot(*N.Operands[0]->Operands[0])) {
          if (!isCxxCatchObjectName(*Name) &&
              !cxxCatchFieldAccess(*N.Operands[0]->Operands[0]) &&
              !cxxCatchPointerName(*N.Operands[0]->Operands[0]) &&
              !typedMemberAccess(*N.Operands[0]->Operands[0]))
            PrintedAddrSlots.insert(*Name);
        }
        Walk(*N.Operands[0]->Operands[0], true);
        return;
      }
      if (!AsAddress &&
          (N.Kind == ExprKind::BinOp || N.Kind == ExprKind::Addr)) {
        if (auto Name = namedFrameSlot(N)) {
          if (!isCxxCatchObjectName(*Name) && !cxxCatchFieldAccess(N) &&
              !cxxCatchPointerName(N) && !typedMemberAccess(N))
            PrintedAddrSlots.insert(*Name);
          for (const ExprPtr &Op : N.Operands)
            if (Op)
              Walk(*Op, true);
          return;
        }
      }
      if (N.Kind == ExprKind::Load && !N.Operands.empty() && N.Operands[0]) {
        if (auto Name = namedFrameSlot(*N.Operands[0]);
            Name && !isCxxCatchObjectName(*Name))
          PrintedSlotLoads.insert(*Name);
        Walk(*N.Operands[0], true);
        return;
      }
      if (N.Kind == ExprKind::Store && N.Operands.size() >= 2) {
        if (N.Operands[0]) {
          if (auto Name = namedFrameSlot(*N.Operands[0]);
              Name && !isCxxCatchObjectName(*Name))
            PrintedSlotStores.insert(*Name);
          Walk(*N.Operands[0], true);
        }
        if (N.Operands[1])
          Walk(*N.Operands[1], false);
        return;
      }
      const bool ChildIsAddress = AsAddress && frameDisplacement(N);
      for (const ExprPtr &Op : N.Operands)
        if (Op)
          Walk(*Op, ChildIsAddress);
      // An indirect call reads its target as a value.
      if (N.IndirectTarget)
        Walk(*N.IndirectTarget, false);
    };
    Walk(Root, AsAddress);
  };
  std::function<void(const std::vector<HighStmt> &, bool)> CollectPrinted;
  CollectPrinted = [&](const std::vector<HighStmt> &Stmts, bool InHandler) {
    const bool Saved = InEHClauseBody;
    InEHClauseBody = InHandler;
    for (size_t I = 0; I < Stmts.size(); ++I) {
      const HighStmt &S = Stmts[I];
      switch (S.Kind) {
      case StmtKind::If:
      case StmtKind::While:
      case StmtKind::DoWhile:
      case StmtKind::For:
      case StmtKind::Block:
        CollectPrinted(S.Body, InHandler);
        if (S.Cond)
          WalkPrintedAddr(*S.Cond);
        continue;
      case StmtKind::IfElse:
        CollectPrinted(S.Body, InHandler);
        CollectPrinted(S.ElseBody, InHandler);
        if (S.Cond)
          WalkPrintedAddr(*S.Cond);
        continue;
      case StmtKind::Switch:
        for (const SwitchCase &Case : S.Cases)
          CollectPrinted(Case.Body, InHandler);
        CollectPrinted(S.DefaultBody, InHandler);
        if (S.SwitchExpr)
          WalkPrintedAddr(*S.SwitchExpr);
        continue;
      case StmtKind::SEHTry:
      case StmtKind::CxxTry:
      case StmtKind::ItaniumTry:
        // writeTryBody keeps the outer InEHClauseBody, so a nested try
        // inside catch still rewrites `[frame]=val; return` as `return val`.
        CollectPrinted(S.Body, InHandler);
        for (const HighEHClause &Clause : S.EHClauses)
          if (Clause.FilterValue)
            WalkPrintedAddr(*Clause.FilterValue);
        for (const auto &ClauseBody : S.EHClauseBodies)
          CollectPrinted(ClauseBody, true);
        continue;
      default:
        break;
      }
      if (Analysis.DeadStmts.count(&S) || stmtHiddenFromC(S) ||
          CxxThrowPrints.count(&S))
        continue;
      const bool BecomesParentReturn =
          InHandler && !InferredVoid && parentFrameStoredValue(S);
      if (BecomesParentReturn) {
        size_t J = I + 1;
        while (J < Stmts.size() &&
               (stmtHiddenFromC(Stmts[J]) || Stmts[J].Kind == StmtKind::Nop))
          ++J;
        if (J < Stmts.size() && Stmts[J].Kind == StmtKind::Return)
          continue;
      }
      auto NotePrintedStore = [&](const HighExpr *Addr, const HighExpr *Val) {
        if (!Addr || !Val || isCompilerEHStore(S, *Val))
          return;
        if (auto Name = namedFrameSlot(*Addr);
            Name && !isCxxCatchObjectName(*Name))
          PrintedWrites.emplace_back(&S, std::move(*Name));
      };
      if (S.Kind == StmtKind::Store) {
        NotePrintedStore(S.StoreAddr.get(), S.StoreVal.get());
        if (S.StoreAddr)
          WalkPrintedAddr(*S.StoreAddr, true);
      }
      if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
          S.Dst->Kind == ExprKind::Load && !S.Dst->Operands.empty()) {
        NotePrintedStore(S.Dst->Operands[0].get(), S.Val.get());
        if (S.Dst->Operands[0])
          WalkPrintedAddr(*S.Dst->Operands[0], true);
      }
      forEachRhsExprAndFilter(S, [&](const ExprPtr &E) {
        if (!E)
          return;
        // A direct frame address identifies the destination, but a load
        // inside that address still reads its pointer home.
        WalkPrintedAddr(*E, S.Kind == StmtKind::Store &&
                                E.get() == S.StoreAddr.get());
      });
    }
    InEHClauseBody = Saved;
  };
  CollectPrinted(Func.Body, false);
  {
    auto ValIsUnusedHome = [&](const HighExpr &Val) {
      if (isUnknownCallOperand(&Val))
        return true;
      const HighExpr *Inner = unwrapIntegerView(&Val);
      if (!Inner)
        Inner = &Val;
      if (Inner->Kind == ExprKind::Const && Inner->ConstVal == 0)
        return true;
      return isParamCopy(Val) || isParamCopy(*Inner);
    };
    visitUnreadFrameWrites(
        Func,
        [&](const std::string &Name) {
          return PrintedAddrSlots.count(Name) || PrintedSlotLoads.count(Name);
        },
        [&](const UnreadFrameWrite &Write) {
          if (ValIsUnusedHome(Write.Value) && !typedMemberAccess(Write.Address))
            Analysis.DeadStmts.insert(&Write.Stmt);
        });
    // Another statement, or a nested store expression, may still need
    // the same declaration. Resolve statement writes after hiding homes.
    for (auto &[Stmt, Name] : PrintedWrites)
      if (!Analysis.DeadStmts.count(Stmt))
        PrintedSlotStores.insert(std::move(Name));
  }
  // An enclosing slot is printed whenever one of its interior accesses is.
  for (const auto &[Disp, Slot] : FrameSlots)
    if (!Slot.Interior.empty() && (PrintedAddrSlots.count(Slot.Interior) ||
                                   PrintedSlotStores.count(Slot.Interior) ||
                                   PrintedSlotLoads.count(Slot.Interior)))
      PrintedAddrSlots.insert(Slot.Outer);
  for (const auto &[Disp, Slot] : FrameSlots) {
    if (!Slot.Interior.empty() && !Slot.RegionBytes)
      continue;
    if (ParamNames.count(Slot.Name))
      continue;
    DeferredDecl Decl;
    if (Slot.RegionBytes)
      Decl.Text =
          "uint8_t " + Slot.Name + "[" + std::to_string(Slot.RegionBytes) + "]";
    else
      Decl.Type = Slot.Type;
    // A slot's name has its declared type, as a local's has, whether it is
    // declared here or after the body: `var_m24 < 0` is no signed test of a
    // uint32_t slot, nor one of the bits of a float.
    if (Decl.Type &&
        (Decl.Type->Kind == NdTypeKind::Float ||
         (Decl.Type->Kind == NdTypeKind::Int && !Decl.Type->IsEnum)))
      DeclaredCTypes.emplace(Slot.Name, Decl.Type);
    const bool Printed = PrintedAddrSlots.count(Slot.Name) ||
                         PrintedSlotStores.count(Slot.Name) ||
                         PrintedSlotLoads.count(Slot.Name);
    if (!Printed ||
        (!Slot.AddressTaken && (CopyForward.count(Slot.Name) ||
                                Analysis.DeadVars.count(Slot.Name)))) {
      DeferredDecls.emplace(Slot.Name, std::move(Decl));
      continue;
    }
    ParamNames.insert(Slot.Name);
    DeclaredCNames.insert(Slot.Name);
    emitIndent(1);
    OS << (Decl.Text.empty() ? declarationToC(Decl.Type, Slot.Name) : Decl.Text)
       << ";\n";
  }
  emitLocalDecls(Func, ParamNames);
  for (const auto &Name : DeclaredCNames)
    MemoryIdentifiers.reserveName(Name);
  for (const auto &[Name, Decl] : DeferredDecls)
    MemoryIdentifiers.reserveName(Name);
  for (const auto &Name : ParamNames)
    MemoryIdentifiers.reserveName(Name);
  if (EmitFunctionWrapper && hasWin32HandlerContinuation(Func))
    c_stub::preserveWin32HandlerRegisters(OS);
  collectDeferredUnknowns(Func);
  collectBitFieldStatements(Func);

  // A Go recovery's path reads the frame as the projection prints it.
  checkGoRecoveryPath(Func);
  // Frame projection can hide an ordinary-edge PHI copy after a try. Settle
  // clause exits against the statements that will actually be printed, and
  // the labels with them: one that only a jump the first pass kept asked for
  // would stand in the text with nothing to name it.
  collectLabelTargets(Func);
  respellFieldForwards();
  // Render the body first: a name the declaration pass expected to be
  // forwarded or dead may still be printed, and it must be declared.
  std::string Body;
  buildAvailabilityFlow(Func);
  const size_t FirstBodyAnchor =
      SourceRecorder ? SourceRecorder->positionBuffer() : 0;
  const HighStmt *Fallthrough = nullptr;
  {
    llvm::raw_string_ostream BodyOS(Body);
    llvm::raw_ostream *Saved = OS.redirect(&BodyOS);
    if (Scrub.empty() || !InferredVoid)
      Fallthrough = writeStmts(Func.Body, 1);
    else {
      writeStmts(Func.Body, 1, Scrub.data() - Func.Body.data());
      Fallthrough = &Func.Body.back();
    }
    OS.redirect(Saved);
  }
  // A call that may unwind into a landing pad and printed otherwise than
  // through its thunk would hide how the pad is entered, and a jump to a pad
  // the body prints no label for, as a loop's head, would go nowhere. A
  // statement the body leaves out, as one after a call that never returns,
  // runs nowhere. A call an exception ends the program at enters no pad.
  if (ItaniumCallOutsideBridge)
    throw std::invalid_argument(
        "C++ exception flow has no C form: the call at 0x" +
        llvm::utohexstr(*ItaniumCallOutsideBridge) +
        " that may unwind into a landing pad prints outside its statement");
  // The printed invokes are ordered by where they sit in memory, so name the
  // lowest pad: the reason then depends on the input alone.
  va_t Unlabelled = 0;
  for (const HighStmt *Printed : ItaniumInvokesPrinted) {
    va_t Landing = ItaniumInvokes.at(Printed).Landing;
    // A private landing either ends here or jumps to a common
    // cleanup. Only that transfer still needs its label.
    if (const auto I = ItaniumRelays.find(Landing);
        I != ItaniumRelays.end() && I->second.Printed) {
      const auto &Last = I->second.Body.back();
      if (isNoReturnCallStmt(Last))
        continue;
      Landing = Last.GotoTarget;
    }
    if (Landing && !EmittedLabels.count(Landing) &&
        (!Unlabelled || Landing < Unlabelled))
      Unlabelled = Landing;
  }
  if (Unlabelled)
    throw std::invalid_argument(
        "C++ exception flow has no C form: the landing pad at 0x" +
        llvm::utohexstr(Unlabelled) + " prints no label");
  for (va_t Continuation : MsvcContinuationJumps)
    if (!EmittedLabels.count(Continuation))
      throw std::invalid_argument(
          "Microsoft C++ exception flow has no C form: the continuation at 0x" +
          llvm::utohexstr(Continuation) + " prints no label");
  if (GoLowered && Func.GoSource->Defers &&
      !EmittedLabels.count(Func.GoSource->DeferReturn))
    throw std::invalid_argument(
        "Go defer, panic and recover have no C form: the deferreturn path at "
        "0x" +
        llvm::utohexstr(Func.GoSource->DeferReturn) + " prints no label");
  // Microsoft C++ invokes print as Itanium ones do, through their own
  // support routine.
  if (!ItaniumInvokesPrinted.empty() && lowersItaniumExceptions(Func))
    noteItaniumCExceptionSupport(Opts);
  if (MsvcSupportWritten)
    noteMsvcCExceptionSupport(Opts);
  if (GoSupportWritten)
    noteGoExceptionSupport(Opts);
  std::unordered_set<std::string_view> BodyIdents;
  if (!DeferredDecls.empty() || !MemoryTemporaries.empty() ||
      !FrameBaseDeclaration.empty()) {
    auto IsIdent = [](char C) {
      return std::isalnum(static_cast<unsigned char>(C)) || C == '_';
    };
    for (size_t Pos = 0; Pos < Body.size();) {
      if (!IsIdent(Body[Pos])) {
        ++Pos;
        continue;
      }
      size_t End = Pos;
      while (End < Body.size() && IsIdent(Body[End]))
        ++End;
      BodyIdents.insert(std::string_view(Body).substr(Pos, End - Pos));
      Pos = End;
    }
  }
  if (!FrameBaseDeclaration.empty() && BodyIdents.count("frame_base"))
    emitRenderedStatement(1, FrameBaseDeclaration + ";");
  for (const auto &[Name, Decl] : DeferredDecls) {
    if (ParamNames.count(Name) || !BodyIdents.count(Name))
      continue;
    ParamNames.insert(Name);
    emitIndent(1);
    OS << (Decl.Text.empty() ? declarationToC(Decl.Type, Name) : Decl.Text)
       << ";\n";
  }
  DeferredDecls.clear();
  for (const auto &[Name, Type] : MemoryTemporaries) {
    if (!BodyIdents.count(Name))
      continue;
    emitIndent(1);
    OS << Type << " " << Name << ";\n";
  }
  // A va_start forwarder's va_list is C's own.
  if (currentVaStart() && !VaStartLastNamed.empty()) {
    emitIndent(1);
    OS << "va_list " << VaListName << ";\n";
    emitIndent(1);
    OS << "va_start(" << VaListName << ", " << VaStartLastNamed << ");\n";
  }
  // A Go function's claim and activation begin as it is entered.
  writeGoEntry(Func, GoFrameBase);
  if (SourceRecorder && SourceRecorder->recordsPositions())
    SourceRecorder->appendPositionBuffer(FirstBodyAnchor, Body.size(),
                                         OS.tell());
  OS << Body;
  // Keep the original source identity for navigation and type edits. Publish
  // its visible spelling after recording the underlying machine uses.
  if (Opts.SourceMap && PointerInitializer) {
    const auto &Var = PointerInitializer->Dst->Var;
    auto &Variables = Opts.SourceMap->Variables;
    const auto It = Variables.find({Func.Entry, highSourceVariableId(Var)});
    if (It != Variables.end()) {
      const auto &Name = ProjectedResultNames.at(rawVarName(Var));
      It->second.Name = Name;
      It->second.Type = DeclaredCTypes.at(Name);
    }
  }
  if (EmitFunctionWrapper && !IndirectReturnName.empty() &&
      !PrintedIndirectReturn) {
    emitIndent(1);
    OS << "return " << IndirectReturnName << ";\n";
  }
  if (Fallthrough)
    writeMappedStmt(*Fallthrough, [&] { OS << "}\n"; });
  else if (EmitFunctionWrapper)
    OS << "}\n";
  if (RecordEntry)
    OS << RecordEntry->Definition;
  OS << ResultEntry;
}

} // namespace neverd
