//===- MedToHigh.cpp - MedIR to HighIR conversion ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// MedIR to HighIR conversion: expression tree construction, use-def
/// chain building, and the top-level convert() pipeline.
///
/// Related files:
///   HighExpr.cpp            — HighExpr factory methods and intrinsic helpers
///   MedOpToExpr.cpp         — medOpToExpr (NdOp → expression tree mapping)
///   HighTypeInference.cpp   — type inference and return-size deduction
///   HighIRPrint.cpp         — display methods (HighExpr::str, HighStmt::str)
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/high/MedToHigh.h"

#include "../../../loader/Swift/SwiftErrorSourceProjection.h"
#include "../../AArch64/AAPCS64WordPair.h"
#include "../../med/MedMemoryGuard.h"
#include "../pass/HighDCEDetail.h"
#include "../pass/HighRuntimeEntries.h"
#include "../pass/HighSemanticSimplifier.h"
#include "../structure/HighSourceRegions.h"
#include "../structure/X86/WindowsStartupExit.h"
#include "../structure/X86/X86RegistrationDisplay.h"
#include "../structure/X86/X86RegistrationRegions.h"
#include "AnalysisCall.h"
#include "HighEntryStackOffsets.h"
#include "MedMutableToHigh.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighFlowOracle.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/AArch64/AArch64AuthenticatedCall.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedCatchReturns.h"
#include "neverd/ir/med/MedGoSourceFlow.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/MedScalarShapes.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/ReadUnknownArgument.h"
#include "neverd/ir/med/X86/I386PicAddress.h"
#include "neverd/ir/med/X86/Win64CallStackInput.h"
#include "neverd/ir/med/X86/WindowsStartup.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/SourceUnwind.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

#define DEBUG_TYPE "neverd-med-to-high"

namespace neverd {

void coalesceBranchEntryStatements(HighFunc &Func);

namespace {

TypeRef registerReturnType(std::vector<TypeRef> Members) {
  TypeRef Record = NdType::makeStruct(std::move(Members));
  if (!Record)
    return {};
  Record->RegisterReturnRecord = true;
  return !sourceAggregateMembers(Record).empty() ? Record : TypeRef();
}

/// The C record a struct returned across several registers is: one member
/// per field register, in the order the call site packs them (an AArch64
/// HFA, x86-64 SSE or mixed eightbytes).  A member is as wide as the bytes
/// read of its register, so a C compiler returns the record in those same
/// registers only where each member fills its own: an emitter that declares
/// a callee by it returns narrower integer members in the register pair
/// instead (HighCWriter::RegisterPairCallees).  Nothing for a field C has no
/// member for.
TypeRef multiRegisterReturnType(const std::vector<MedReturnReg> &Fields) {
  std::vector<TypeRef> Members;
  for (const MedReturnReg &Field : Fields) {
    const bool Supported = Field.IsFP ? Field.Size == 4 || Field.Size == 8
                                      : Field.Size == 1 || Field.Size == 2 ||
                                            Field.Size == 4 || Field.Size == 8;
    if (!Supported)
      return {};
    Members.push_back(Field.IsFP ? NdType::makeFloat(Field.Size)
                                 : NdType::makeInt(Field.Size, false));
  }
  return registerReturnType(std::move(Members));
}

/// Whether the code at \p Entry returns Go's results, which C carries as a
/// record however many words they take: Go's ABIs return a list of values,
/// so the two in X0 and X1 are no double-word integer, as AAPCS64's pair is.
/// Compiled code returns them in registers, and so does a routine of the
/// stack ABI once its stores are its results (materializeGoStackResults):
/// `runtime.sysMmap` returned `__int128` to calls that read its record.  A
/// direct call takes its callee's record as the callee's definition does.
bool returnsGoResults(const BinaryImage *Img, va_t Entry) {
  return Img && isGoCode(*Img, Entry);
}

// Temporary, opt-in observation of the actual source-recovery conversion.
// Keep this independent of the analysis state and remove it with the CI probe.
class HighConversionTrace {
  const MedFunc &Med;
  Arch Architecture;
  unsigned Invocation = 0;
  bool Enabled = false;
  static constexpr size_t MaxBytes = ::neverd::limits::ir::kMedToHighMaxBytes;
  static constexpr unsigned MaxRecords =
      ::neverd::limits::ir::kMedToHighMaxRecords;

  static void variable(llvm::raw_ostream &OS, const MedVar &V) {
    OS << static_cast<unsigned>(V.Kind) << ':' << V.Id << ':' << V.SSAVer << ':'
       << V.Size;
    if (V.Kind == MedVar::Const)
      OS << ":constant=" << V.ConstVal;
    else if (V.Kind == MedVar::Reg)
      OS << ":register=" << V.RegOff;
    else if (V.Kind == MedVar::Stack)
      OS << ":stack=" << V.StackOff;
  }

  static void expression(llvm::raw_ostream &OS, const char *Name,
                         const ExprPtr &E) {
    if (!E)
      return;
    OS << ' ' << Name << "={kind=" << static_cast<unsigned>(E->Kind)
       << " op=" << ndOpName(E->Op);
    if (E->Kind == ExprKind::Var) {
      OS << " var=";
      variable(OS, E->Var);
    } else if (E->Kind == ExprKind::Const) {
      OS << " constant=" << E->ConstVal;
    }
    OS << " size=" << (E->Type ? E->Type->Size : 0) << '}';
  }

  template <typename F> void record(const char *Phase, F &&Build) noexcept {
    if (!Enabled)
      return;
    const int SavedErrno = errno;
    try {
      llvm::SmallString<4096> Buffer;
      llvm::raw_svector_ostream OS(Buffer);
      OS << "[neverd-high-trace] begin invocation=" << Invocation
         << " phase=" << Phase
         << " arch=" << static_cast<unsigned>(Architecture) << " entry=0x"
         << llvm::utohexstr(Med.Entry) << " function=";
      OS.write_escaped(Med.Name);
      OS << '\n';
      unsigned Records = 0;
      bool Truncated = false;
      auto More = [&]() {
        if (Truncated || Records >= MaxRecords || Buffer.size() >= MaxBytes) {
          Truncated = true;
          return false;
        }
        ++Records;
        return true;
      };
      Build(OS, More, Truncated);
      if (Buffer.size() > MaxBytes) {
        Buffer.resize(MaxBytes);
        Truncated = true;
      }
      OS << "\n[neverd-high-trace] end invocation=" << Invocation
         << " phase=" << Phase << " records=" << Records
         << " truncated=" << (Truncated ? 1 : 0) << '\n';
      std::lock_guard<std::mutex> Lock(diagnosticMutex());
      llvm::raw_fd_ostream Sink(2, false, true);
      llvm::scope_exit ClearError([&Sink]() noexcept { Sink.clear_error(); });
      Sink.write(Buffer.data(), Buffer.size());
      Sink.flush();
    } catch (...) {
      // Failed diagnostics must not replace conversion results or errors.
    }
    errno = SavedErrno;
  }

  /// How many conversions of the selected function to trace
  /// (NEVERD_HIGH_TRACE_INVOCATIONS, default 1).  A function with SEH scopes
  /// is converted once per block layout, and the kept one may be the second.
  static unsigned invocationLimit() noexcept {
    const char *Value = std::getenv("NEVERD_HIGH_TRACE_INVOCATIONS");
    unsigned Limit = 0;
    if (!Value || llvm::StringRef(Value).getAsInteger(10, Limit))
      return 1;
    return Limit;
  }

public:
  HighConversionTrace(const MedFunc &Med, Arch Architecture) noexcept
      : Med(Med), Architecture(Architecture) {
    const int SavedErrno = errno;
    const char *Selected = std::getenv("NEVERD_HIGH_TRACE_FUNCTION");
    if (Selected && !Med.Name.empty() &&
        Med.Name.size() <= ::neverd::limits::ir::
                               kMedToHighHighConversionTraceMedNameSizeLimit &&
        std::string_view(Selected) == std::string_view(Med.Name)) {
      static std::atomic<unsigned> Count{0};
      Invocation = Count.fetch_add(1, std::memory_order_relaxed);
      Enabled = Invocation < invocationLimit();
    }
    errno = SavedErrno;
  }

  void med() noexcept {
    record("med-input", [&](auto &OS, auto &More, bool &Truncated) {
      for (const auto &Block : Med.Blocks) {
        if (!More())
          return;
        OS << "block id=" << Block.Id << " start=0x"
           << llvm::utohexstr(Block.StartAddr) << " end=0x"
           << llvm::utohexstr(Block.EndAddr) << '\n';
        for (int Pred : Block.Preds) {
          if (!More())
            return;
          OS << " pred=" << Pred << '\n';
        }
        for (int Succ : Block.Succs) {
          if (!More())
            return;
          OS << " succ=" << Succ << '\n';
        }
        for (const auto &Edge : Block.ExceptionalPreds) {
          if (!More())
            return;
          OS << " exceptional-pred=" << Edge.BlockId << " target=0x"
             << llvm::utohexstr(Edge.TargetVA) << '\n';
        }
        for (const auto &Edge : Block.ExceptionalSuccs) {
          if (!More())
            return;
          OS << " exceptional-succ=" << Edge.BlockId << " target=0x"
             << llvm::utohexstr(Edge.TargetVA) << '\n';
        }
        for (const auto &Phi : Block.Phis) {
          if (!More())
            return;
          OS << " phi=";
          variable(OS, Phi.Output);
          OS << '\n';
          for (const auto &[Pred, Value] : Phi.Args) {
            if (!More())
              return;
            OS << "  incoming=" << Pred << " value=";
            variable(OS, Value);
            OS << '\n';
          }
        }
        for (const auto &Op : Block.Ops) {
          if (!More())
            return;
          OS << " op address=0x" << llvm::utohexstr(Op.Addr)
             << " code=" << ndOpName(Op.Opcode) << " output=";
          variable(OS, Op.Output);
          for (size_t I = 0; I < Op.NumInputs && I < Op.Inputs.size(); ++I) {
            OS << " input=";
            variable(OS, Op.Inputs[I]);
          }
          OS << '\n';
          if (Op.NumInputs > Op.Inputs.size()) {
            OS << " invalid-input-count=" << static_cast<unsigned>(Op.NumInputs)
               << " available-inputs=" << Op.Inputs.size() << '\n';
            Truncated = true;
            return;
          }
        }
      }
    });
  }

  void high(const HighFunc &Func, const char *Phase) noexcept {
    record(Phase, [&](auto &OS, auto &More, bool &Truncated) {
      OS << "return-size=" << (Func.ReturnType ? Func.ReturnType->Size : 0)
         << '\n';
      unsigned Next = 0;
      auto Walk = [&](auto &&Self, const std::vector<HighStmt> &Body,
                      int Parent, const char *Edge, unsigned Arm,
                      unsigned Depth) -> void {
        if (Body.empty() || Truncated)
          return;
        if (Depth > ::neverd::limits::ir::kMedToHighHighWalkWalkDepthLimit) {
          Truncated = true;
          return;
        }
        for (size_t I = 0; I < Body.size(); ++I) {
          if (!More())
            return;
          const auto &S = Body[I];
          const unsigned Id = Next++;
          OS << "node id=" << Id << " parent=" << Parent << " edge=" << Edge
             << " arm=" << Arm << " index=" << I
             << " kind=" << static_cast<unsigned>(S.Kind) << " address=0x"
             << llvm::utohexstr(S.Addr) << " target=0x"
             << llvm::utohexstr(S.GotoTarget) << " loop-header=0x"
             << llvm::utohexstr(S.LoopHeaderAddr) << " phi=" << S.IsPhiCopy;
          expression(OS, "destination", S.Dst);
          expression(OS, "value", S.Val);
          expression(OS, "condition", S.Cond);
          expression(OS, "return", S.RetVal);
          OS << '\n';
          Self(Self, S.Body, Id, "body", 0, Depth + 1);
          Self(Self, S.ElseBody, Id, "else", 0, Depth + 1);
          for (size_t C = 0; C < S.Cases.size() && !Truncated; ++C)
            Self(Self, S.Cases[C].Body, Id, "case", C, Depth + 1);
          Self(Self, S.DefaultBody, Id, "default", 0, Depth + 1);
          for (size_t C = 0; C < S.EHClauseBodies.size() && !Truncated; ++C)
            Self(Self, S.EHClauseBodies[C], Id, "exception", C, Depth + 1);
        }
      };
      Walk(Walk, Func.Body, -1, "root", 0, 0);
    });
  }
};

} // anonymous namespace

const MedCallClobber *
MedToHighConverter::findCallClobber(const MedVar &V) const {
  if (!V.isConst()) {
    const auto It = CallClobberIndex.find({V.Kind, V.Id, V.SSAVer});
    return It == CallClobberIndex.end() ? nullptr : It->second;
  }
  auto It = std::find_if(
      CurMed->CallClobbers.begin(), CurMed->CallClobbers.end(),
      [&](const MedCallClobber &Clobber) { return Clobber.Value == V; });
  return It == CurMed->CallClobbers.end() ? nullptr : &*It;
}

void fillUnstructuredGotoSkeleton(HighFunc &Func, const MedFunc &Med) {
  Func.Body.clear();
  for (const auto &Block : Med.Blocks) {
    HighStmt Mark;
    Mark.Kind = StmtKind::Nop;
    Mark.Addr = Block.StartAddr;
    Func.Body.push_back(Mark);
    if (!Block.Succs.empty() && Block.Succs[0] >= 0 &&
        static_cast<size_t>(Block.Succs[0]) < Med.Blocks.size()) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      const size_t Succ = static_cast<size_t>(Block.Succs[0]);
      Jump.GotoTarget = Med.Blocks[Succ].StartAddr;
      Func.Body.push_back(Jump);
    } else {
      HighStmt Ret;
      Ret.Kind = StmtKind::Return;
      Func.Body.push_back(Ret);
    }
  }
}

//===----------------------------------------------------------------------===//
// MedToHighConverter — expression helpers
//===----------------------------------------------------------------------===//

ExprPtr MedToHighConverter::inlineableDefinition(VarKey Key) const {
  if (PhiOutputVars.count(Key) || MemoryReadOutputs.count(Key))
    return nullptr;
  auto It = DefExpr.find(Key);
  if (It == DefExpr.end() || !It->second ||
      It->second->Kind == ExprKind::EntryRegister ||
      It->second->MemoryOrdering != NdMemoryOrdering::None ||
      It->second->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return nullptr;
  // A call, or a conversion of one (the storage a run-time stack allocation
  // returns), runs once: each use reads the variable it set.
  const HighExpr *Value = It->second.get();
  while (Value &&
         (Value->Kind == ExprKind::Cast || Value->Kind == ExprKind::BitCast) &&
         Value->Operands.size() == 1)
    Value = Value->Operands[0].get();
  if (!Value || Value->Kind == ExprKind::Call)
    return nullptr;
  // A shared floating computation remains one assignment. Register-width
  // views and forced source slices must not expand it at every comparison.
  if (Value->Type && Value->Type->Kind == NdTypeKind::Float &&
      Value->Kind != ExprKind::Var && Value->Kind != ExprKind::Const)
    if (const auto Uses = UseCount.find(Key);
        Uses != UseCount.end() && Uses->second > 1)
      return nullptr;
  return It->second;
}

TypeRef MedToHighConverter::sourceCallResultType(const MedOp &Op) const {
  if (Op.SourceCallHint && sourceCallRetainsResultStorage(*Op.SourceCallHint))
    return NdType::makeVoid();
  if (Op.RegisterReturnFields &&
      llvm::any_of(*Op.RegisterReturnFields,
                   [](const auto &Field) { return Field.IsFP; }))
    return multiRegisterReturnType(*Op.RegisterReturnFields);
  // A call under Go's internal ABI returns its callee's results, a record as
  // the callee returns them (returnsGoResults), and so does a direct call of
  // any code that returns them.
  if (Op.RegisterReturnFields &&
      (Op.RegisterContract == CallRegisterContract::GoInternal ||
       (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
        returnsGoResults(Image, Op.Inputs[0].ConstVal)) ||
       !isWholeIntegerReturnPair(*Op.RegisterReturnFields,
                                 getTargetRegInfo(TargetArch))))
    if (TypeRef Record = multiRegisterReturnType(*Op.RegisterReturnFields))
      return Record;
  if (Op.ScalarCallSignature && !Op.ScalarCallSignature->ReturnBytes &&
      boundFloatingCallArguments(
          Op, TargetArch, Image ? Image->abiFormat() : BinaryFormat::Unknown))
    return NdType::makeVoid();
  if (Op.SourceCallHint &&
      isNativeSwiftErrorSourceCall(*Op.SourceCallHint, TargetArch))
    if (auto Type = swiftErrorCallResultType(Op.SourceCallHint->Signature);
        Type && Type->Size == Op.Output.Size)
      return Type;
  if (Op.SourceCallHint)
    if (auto Type = sourceABICallResultType(Op.SourceCallHint->Signature);
        Type && Type->Size == Op.Output.Size &&
        !sourceComplexComponentBytes(Type))
      return Type;
  if (Op.ScalarCallSignature &&
      Op.ScalarCallSignature->ReturnKind != NdTypeKind::Float)
    if (const auto Types = floatingCallTypes(
            TargetArch, Image ? Image->abiFormat() : BinaryFormat::Unknown,
            *Op.ScalarCallSignature))
      return Types->Result;
  // The packed MedIR temporary owns all HFA result registers. Keep those
  // fields in HighIR instead of inventing an integer wider than the C target
  // supports. The bound signature validates every result and argument lane.
  if (Op.ScalarCallSignature && Op.ScalarCallSignature->ReturnElements)
    if (const auto Signature = boundFloatingCallArguments(
            Op, TargetArch, Image ? Image->abiFormat() : BinaryFormat::Unknown))
      if (auto Type = registerReturnType(std::vector<TypeRef>(
              Signature->ReturnElements,
              NdType::makeFloat(Signature->ReturnBytes /
                                Signature->ReturnElements))))
        return Type;
  if (Op.CalleeFloatReturnBytes && Op.Output.Kind == MedVar::Reg &&
      (Op.Output.RegOff == getTargetRegInfo(TargetArch).FPReturnReg ||
       (Op.ScalarCallSignature && TargetArch == Arch::X86 &&
        getTargetRegInfo(TargetArch).isX87StackReg(Op.Output.RegOff))))
    return NdType::makeFloat(Op.CalleeFloatReturnBytes);
  if (Op.Output.Kind == MedVar::Reg && Op.Output.Size == 10 &&
      getTargetRegInfo(TargetArch).isX87StackReg(Op.Output.RegOff))
    return NdType::makeFloat(10);
  return NdType::makeInt(Op.Output.Size, false);
}

ExprPtr MedToHighConverter::medvarToExpr(const MedVar &V) {
  if (V.Kind == MedVar::Unspecified) {
    auto E = HighExpr::makeUndef(V.Size);
    if (Win64CallStackInput::from(V) || ReadUnknownArgument::is(V))
      E->Var = V;
    return E;
  }
  if (V.isConst()) {
    return HighExpr::makeConst(V.ConstVal, V.Size, V.Provenance,
                               V.AddressOwnerVA);
  }
  // The proven GOT base of an unlinked i386 object is address zero.
  if (I386GotBase.count(varKey(V)))
    return HighExpr::makeConst(0, V.Size, ConstantAddressProvenance::Scalar);
  // So is what nothing computed for a record's second register where no
  // caller reads it.
  if (!V.isConst() && UnsetHighValues.count(varKey(V)))
    return HighExpr::makeConst(0, V.Size, ConstantAddressProvenance::Scalar);
  // A proven get-PC value is the return address its call pushed, and a
  // PC-rooted sum the number it computes.
  if (const auto It = I386PcRootedValues.find(varKey(V));
      It != I386PcRootedValues.end() && It->second.second == V.Size)
    return i386PcRootedConstant(It->second.first, V.Size);
  // The zero register reads as zero, as the index of `[x11, xzr, lsl #3]`.
  if (const auto Zero = getTargetRegInfo(TargetArch).ZeroRegister;
      Zero && V.Kind == MedVar::Reg && V.RegOff == *Zero)
    return HighExpr::makeConst(0, V.Size, ConstantAddressProvenance::Scalar);

  auto SourceParameter = [&](MedVar Parameter, size_t Index) -> ExprPtr {
    const auto &Bindings = SourceParameters;
    if (Index >= Bindings.size())
      return HighExpr::makeUndef(V.Size);
    const auto &Binding = Bindings[Index];
    const auto &Declared =
        CurMed->SourceTypeHint->Parameters[Binding.ParameterIndex];
    if (Declared.TheRole == SourceParameterTypeHint::Role::SwiftErrorResult) {
      // The machine input is the slot's value, not its address. A dedicated
      // entry capture prevents a later memory effect from causing a reload.
      if (!SwiftErrorEntryInput)
        return HighExpr::makeUndef(V.Size);
      return sourceBitSlice(
          HighExpr::makeVar(*SwiftErrorEntryInput, Binding.Type), 0, V.Size);
    }
    Parameter.Id = static_cast<int>(Binding.ParameterIndex);
    Parameter.Size = Declared.Type->Size;
    if (!Declared.Components.empty())
      Parameter.RegOff = 0; // Logical record, not any one of its carriers.
    else if (Binding.Location.Kind == SourceABICarrierKind::Stack)
      Parameter.StackOff = Binding.Location.EntryStackOffset;
    auto Value = HighExpr::makeVar(Parameter, Declared.Type);
    if (!Declared.Components.empty())
      Value = HighExpr::makeRecordField(Value, Binding.ByteOffset,
                                        Binding.Type->Size);
    if (Binding.Type->Kind == NdTypeKind::Float)
      Value = HighExpr::makeBitCast(Value,
                                    NdType::makeInt(Binding.Type->Size, false));
    if (Binding.Location.ExtendTo32Bits && V.Size > Binding.Type->Size) {
      // Keep the logical parameter type while exposing only the carrier bytes
      // established by its source ABI. Wider machine reads still have an
      // unknown suffix, which sourceBitSlice preserves through saved copies.
      Value = HighExpr::makeUnary(
          Binding.Type->IsSigned ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Value);
      Value->Type = NdType::makeInt(std::min<uint16_t>(4, V.Size), false);
    }
    // A physical read keeps its requested width, including unknown bytes
    // outside the declared ABI carrier. Preserve those bytes before COPY,
    // PHI, or STORE lowering can turn a narrow expression into a C conversion.
    return sourceBitSlice(Value, 0, V.Size);
  };
  // Typed MedIR parameter IDs index physical source-ABI bindings, including
  // context registers and record leaves. Ordinary argument-register numbering
  // must not reinterpret these IDs.
  if (CurMed && CurMed->SourceTypeHint && V.Kind == MedVar::Param &&
      V.Id >= 0 && static_cast<size_t>(V.Id) < CurMed->TypedParams.size())
    return SourceParameter(V, static_cast<size_t>(V.Id));
  // A float or double parameter fills the low lane of its vector register;
  // the register's other bytes, which the function does not read, are zero.
  auto ScalarParameter = [&](MedVar Param, size_t Index) -> ExprPtr {
    if (!CurMed || CurMed->SourceTypeHint ||
        Index >= CurMed->TypedParams.size())
      return nullptr;
    const TypeRef &Scalar = CurMed->TypedParams[Index].Type;
    if (!Scalar || Scalar->Kind != NdTypeKind::Float || !V.Size)
      return nullptr;
    Param.Size = Scalar->Size;
    auto Bits = HighExpr::makeBitCast(HighExpr::makeVar(Param, Scalar),
                                      NdType::makeInt(Scalar->Size, false));
    if (V.Size == Scalar->Size)
      return Bits;
    ExprPtr Carrier = V.Size > Scalar->Size
                          ? HighExpr::makeUnary(NdOp::INT_ZEXT, Bits)
                          : HighExpr::makeBinop(NdOp::SUBBYTES, Bits,
                                                HighExpr::makeConst(0, 4));
    Carrier->Type = NdType::makeInt(V.Size, false);
    return Carrier;
  };
  if (CurMed && V.Kind == MedVar::Param) {
    const int Slot = abiParamIndex(V);
    if (Slot >= 0) {
      MedVar Param = V;
      Param.Kind = MedVar::Param;
      Param.Id = Slot;
      if (CurMed->SourceTypeHint &&
          static_cast<size_t>(Slot) < CurMed->TypedParams.size())
        return SourceParameter(Param, static_cast<size_t>(Slot));
      TypeRef Type;
      if (static_cast<size_t>(Slot) < CurMed->Params.size())
        Param.RegOff = CurMed->Params[static_cast<size_t>(Slot)].RegOff;
      if (auto Scalar = ScalarParameter(Param, static_cast<size_t>(Slot)))
        return Scalar;
      return HighExpr::makeVar(Param, Type);
    }
    // Call recovery names the entry value of a register a call passes on
    // this way before it knows the function's parameters.  One no parameter
    // arrives in is unknown, as the rename sentinel below is: a stack-ABI
    // routine takes nothing in RDI, whatever its dispatch through a table
    // passes on in it.
    if (V.Id < 0 && V.RegOff != kNoParamReg)
      return HighExpr::makeUndef(V.Size);
  }

  // SSA version -1 is the rename sentinel for a register no definition and
  // no alias write has replaced. It is the parameter that arrived there, at
  // that parameter's own width: a wider view must not gain unknown high
  // bytes. A register no parameter arrives in is still unknown.
  if (CurMed && V.Kind == MedVar::Reg && V.SSAVer < 0) {
    int Slot = -1;
    for (size_t I = 0; I < CurMed->Params.size(); ++I) {
      const MedVar &P = CurMed->Params[I];
      if (P.RegOff != kNoParamReg && P.RegOff == V.RegOff) {
        Slot = static_cast<int>(I);
        break;
      }
    }
    if (Slot >= 0) {
      const MedVar &P = CurMed->Params[static_cast<size_t>(Slot)];
      MedVar Param = P;
      Param.Kind = MedVar::Param;
      Param.Id = Slot;
      Param.SSAVer = 0;
      Param.Size = P.Size;
      TypeRef Type;
      if (static_cast<size_t>(Slot) < CurMed->TypedParams.size())
        Type = CurMed->TypedParams[static_cast<size_t>(Slot)].Type;
      if (Type && Type->Size != P.Size)
        Type = NdType::makeInt(P.Size);
      if (V.Size > P.Size) {
        auto Value = HighExpr::makeVar(Param, Type);
        if (Type && Type->Kind == NdTypeKind::Float)
          Value = HighExpr::makeBitCast(Value, NdType::makeInt(P.Size, false));
        return sourceBitSlice(Value, 0, V.Size);
      }
      if (auto Scalar = ScalarParameter(Param, static_cast<size_t>(Slot)))
        return Scalar;
      return HighExpr::makeVar(Param, Type);
    }
    return HighExpr::makeUndef(V.Size);
  }

  if (CurMed && V.Kind == MedVar::Reg) {
    for (size_t I = 0; I < CurMed->Params.size(); ++I) {
      const MedVar &P = CurMed->Params[I];
      if (P.RegOff == kNoParamReg || P.Id < 0 || P.RegOff != V.RegOff ||
          !isEntryLiveInValue(*CurMed, V, P.RegOff))
        continue;
      MedVar Param = V;
      Param.Kind = MedVar::Param;
      Param.Id = static_cast<int>(I);
      TypeRef Type;
      if (CurMed->SourceTypeHint && I < CurMed->TypedParams.size())
        return SourceParameter(Param, I);
      if (auto Scalar = ScalarParameter(Param, I))
        return Scalar;
      return HighExpr::makeVar(Param, Type);
    }
  }

  // Store a header's scalar result in its declared source type. Machine
  // consumers still see the numerically extended eighty-bit x87 carrier;
  // merely forwarding the result need not materialize its raw storage.
  if (auto It = SourceFloatCallValues.find(varKey(V));
      It != SourceFloatCallValues.end() && V.Size == 10) {
    auto Value = HighExpr::makeVar(V, It->second);
    auto Extended = HighExpr::makeUnary(NdOp::FLOAT_FLOAT2FLOAT, Value);
    Extended->Type = NdType::makeFloat(10);
    return HighExpr::makeBitCast(Extended, NdType::makeInt(10, false));
  }

  if (auto It = SourceRecordValues.find(varKey(V));
      It != SourceRecordValues.end() && V.Size == It->second->Size)
    return HighExpr::makeVar(V, It->second);

  // Win64: a callee-save that still holds the entry copy of rcx/rdx/r8/r9
  // is that parameter. `mov r14, r8` / `mov r8, r14` around a later call
  // must not keep the clobbered or reused argument register. MedIR may bump
  // the SSA version of rdi without a new def (`COPY r9.2 = rdi.2`); match the
  // register as well as the exact SSA pair.
  // A PHI of this register is a join, not the entry parameter copy.  MSVC
  // `__GSHandlerCheckCommon` saves rcx in r10, then overwrites r10 on the
  // GS_HANDLER_DATA bit-2 align edge; mapping every later r10 SSA to arg0
  // deletes that edge.
  if (CurMed && V.Kind == MedVar::Reg && TargetArch == Arch::X64 && Image &&
      Image->abiFormat() == BinaryFormat::COFF &&
      !PhiOutputVars.count(varKey(V))) {
    if (ParamCopyIndexFunc != CurMed) {
      // Build the indexes once per function, not once per variable reference.
      ParamCopyIndexFunc = CurMed;
      ParamSourceCopies.clear();
      DefinedVersions.clear();
      for (const auto &Blk : CurMed->Blocks) {
        for (const auto &Phi : Blk.Phis)
          if (Phi.Output.Kind == MedVar::Reg)
            DefinedVersions.insert(varKey(Phi.Output));
        for (const auto &Op : Blk.Ops)
          if (Op.Output.Kind == MedVar::Reg)
            DefinedVersions.insert(varKey(Op.Output));
      }
      for (const auto &Blk : CurMed->Blocks)
        for (const auto &Op : Blk.Ops) {
          if (Op.Opcode != NdOp::COPY || Op.NumInputs < 1 ||
              Op.Output.Kind != MedVar::Reg)
            continue;
          const MedVar &Src = Op.Inputs[0];
          int Idx = -1;
          if (Src.Kind == MedVar::Param)
            Idx = abiParamIndex(Src);
          else if (Src.Kind == MedVar::Reg &&
                   (isEntryLiveInValue(*CurMed, Src, Src.RegOff) ||
                    (Src.SSAVer == 0 && !DefinedVersions.count(varKey(Src)) &&
                     !findCallClobber(Src))))
            Idx = abiParamIndex(Src);
          if (Idx >= 0 && static_cast<size_t>(Idx) < CurMed->Params.size())
            ParamSourceCopies.push_back({&Op, Idx});
        }
    }
    int Fallback = -1;
    for (const auto &[OpPtr, Idx] : ParamSourceCopies) {
      {
        const MedOp &Op = *OpPtr;
        if (Op.Output.Id != V.Id && Op.Output.RegOff != V.RegOff)
          continue;
        if (Op.Output.Id == V.Id && Op.Output.SSAVer == V.SSAVer) {
          MedVar Param = V;
          Param.Kind = MedVar::Param;
          Param.Id = Idx;
          if (CurMed->SourceTypeHint &&
              static_cast<size_t>(Idx) < CurMed->TypedParams.size())
            return SourceParameter(Param, static_cast<size_t>(Idx));
          return HighExpr::makeVar(Param, TypeRef{});
        }
        // Only an SSA-bumped callee-save with no definition can use the
        // unchanged-register fallback. A COPY of a call result or another
        // register is still a new value, as is a conditional call clobber.
        // The value a callee-save holds at entry is the caller's, which the
        // prologue saves: no copy inside this function made it a parameter
        // (`push rbx` before `mov bl, r9b` saves the caller's rbx).
        if (Fallback < 0 && regToArgIdx(V.RegOff) < 0 &&
            !isEntryLiveInValue(*CurMed, V, V.RegOff)) {
          if (!DefinedVersions.count(varKey(V)) && !findCallClobber(V))
            Fallback = Idx;
        }
      }
    }
    if (Fallback >= 0) {
      MedVar Param = V;
      Param.Kind = MedVar::Param;
      Param.Id = Fallback;
      if (CurMed->SourceTypeHint &&
          static_cast<size_t>(Fallback) < CurMed->TypedParams.size())
        return SourceParameter(Param, static_cast<size_t>(Fallback));
      return HighExpr::makeVar(Param, TypeRef{});
    }
  }

  if (CurMed) {
    if (const MedCallClobber *Clobber = findCallClobber(V)) {
      // Do not remap a caller-saved clobber onto this function's parameters.
      // After GSHandlerCheckCommon, r8 is flags scratch, not ContextRecord;
      // call arguments are recovered from COPYs / homes in collectCallArgs.
      // Consecutive calls preserve the intersection of their known prefixes.
      // Follow exact SSA inputs before building an expression: nesting one
      // SUBBYTES/extension pair per call exhausts the ordinary slice budget
      // even when a long chain preserves the same D8-D15 value throughout.
      MedVar Input = V;
      uint16_t Known = V.Size;
      size_t Steps = 0;
      do {
        const auto &Before = Clobber->PreservedInput;
        if (++Steps > CurMed->CallClobbers.size() ||
            Clobber->Value.Kind != MedVar::Reg ||
            Clobber->Value.RegOff != Input.RegOff ||
            Clobber->Value.TheArch != Input.TheArch ||
            Input.Size > Clobber->Value.Size ||
            Clobber->PreservedPrefixSize == 0 ||
            Clobber->PreservedPrefixSize >= Clobber->Value.Size ||
            Before.Kind != MedVar::Reg || Before.Id != Input.Id ||
            Before.RegOff != Input.RegOff || Before.TheArch != Input.TheArch ||
            Before.Size != Clobber->Value.Size || Before == Input)
          return HighExpr::makeUndef(V.Size);
        Known = std::min(Known, Clobber->PreservedPrefixSize);
        Input = Before;
        Clobber = findCallClobber(Input);
      } while (Clobber);
      auto Low = sourceBitSlice(medvarToExpr(Input), 0, Known);
      // Calls do not zero the unpreserved suffix. Retain unknown bytes so a
      // later low slice can discard them without making a wide read defined.
      return sourceBitSlice(Low, 0, V.Size);
    }
  }

  auto Key = varKey(V);

  // A single counted use takes its definition inline.  So does a use no
  // count saw, such as a register argument the call-site scan finds after
  // counting: lowerGenericAssign emitted no assignment for that definition.
  auto UIt = UseCount.find(Key);
  const int Uses = UIt == UseCount.end() ? 0 : UIt->second;
  if (Uses == 1 || (Uses == 0 && !CallOutputs.count(Key)))
    if (auto Definition = inlineableDefinition(Key))
      return Definition;

  return HighExpr::makeVar(V);
}

void MedToHighConverter::indexMedDefinitions() {
  if (!CurMed || EntryOffsetDefsFor == CurMed)
    return;
  EntryStackOffsets = std::make_shared<detail::HighEntryStackOffsets>(
      *CurMed, TargetArch, Image ? Image->abiFormat() : BinaryFormat::Unknown);
  EntryOffsetDefsFor = CurMed;
}

const MedOp *MedToHighConverter::uniqueMedDefinition(const MedVar &V) {
  if (!CurMed)
    return nullptr;
  indexMedDefinitions();
  return EntryStackOffsets->uniqueDefinition(V);
}

const PhiNode *MedToHighConverter::uniqueMedPhi(const MedVar &V) {
  if (!CurMed)
    return nullptr;
  indexMedDefinitions();
  return EntryStackOffsets->uniquePhi(V);
}

ExprPtr MedToHighConverter::darwinVariadicStackAddress(
    DarwinVariadicStackValue Source) {
  if (!Source.Base || TargetArch != Arch::AArch64 || !Image || !CurMed ||
      !usesDarwinVariadicEntryStack(*CurMed, TargetArch, Image->abiFormat()))
    return nullptr;
  const MedVar &Value = *Source.Base;
  const auto &TRI = getTargetRegInfo(TargetArch);
  if (Value.Size != TRI.PointerSize)
    return nullptr;
  indexMedDefinitions();
  const auto BaseOffset = EntryStackOffsets->offset(Value);
  if (!BaseOffset)
    return nullptr;
  const int64_t Offset = Source.offsetFrom(*BaseOffset);

  ExprPtr Base;
  if (Offset >= CurMed->VariadicOverflowBase) {
    Base = std::make_shared<HighExpr>();
    Base->Kind = ExprKind::IncomingStack;
    Base->Type = NdType::makeInt(Value.Size, false);
  } else {
    // Locals and named homes belong to the reconstructed private frame.
    MedVar SP;
    SP.Kind = MedVar::Reg;
    SP.TheArch = TargetArch;
    SP.RegOff = TRI.StackPointer;
    SP.Size = Value.Size;
    Base = HighExpr::makeVar(SP);
  }
  if (!Offset)
    return Base;
  return HighExpr::makeBinop(NdOp::INT_ADD, std::move(Base),
                             HighExpr::makeConst(Offset, Value.Size));
}

ExprPtr MedToHighConverter::memoryAddressExpr(const MedVar &V,
                                              bool InlineDefinition) {
  if (auto Address = darwinVariadicStackAddress({&V}))
    return Address;
  // Project only the memory address, not the value of the 64-bit GPR.
  // The latter can have other users that observe the sign extension.
  if (CurMed && hasMIPS32BitAddressIn64BitGPR(TargetArch) && !V.isConst()) {
    indexMedDefinitions();
    const auto &TRI = getTargetRegInfo(TargetArch);
    // A bound n32 pointer can already be the low word consumed by the
    // call. Prove the stack coordinate on its complete register, not on
    // arbitrary narrow arithmetic or on the other uses of that register.
    const MedVar *Carrier = &V;
    if (V.Size == TRI.PointerSize) {
      const auto *Slice = EntryStackOffsets->uniqueDefinition(V);
      if (Slice && !Slice->Dead && Slice->Opcode == NdOp::SUBBYTES &&
          medScalarByteProjectionIsValid(*Slice) &&
          !Slice->Inputs[1].ConstVal && Slice->Output.Size == V.Size &&
          Slice->Inputs[0].Size == TRI.addressRegisterBytes())
        Carrier = &Slice->Inputs[0];
    }
    if (auto At = EntryStackOffsets->wordStackOffset(*Carrier);
        At && *At < 0 && *At >= -CurMed->FrameSize) {
      MedVar SP;
      SP.Kind = MedVar::Reg;
      SP.TheArch = TargetArch;
      SP.RegOff = TRI.StackPointer;
      SP.Size = Carrier->Size;
      return HighExpr::makeBinop(NdOp::INT_SUB, HighExpr::makeVar(SP),
                                 HighExpr::makeConst(-*At, Carrier->Size));
    }
  }
  if (CurMed && TargetArch == Arch::X86 && Image &&
      (!Image->isELF() || !Image->IsRelocatable))
    if (auto Address = foldI386PicAddress(*CurMed, V, [&](const MedVar &Value) {
          return uniqueMedDefinition(Value);
        }))
      return HighExpr::makeConst(*Address, V.Size,
                                 ConstantAddressProvenance::DataAddress);
  ExprPtr Address;
  if (InlineDefinition && V.Id >= 0) {
    const auto Key = varKey(V);
    Address = inlineableDefinition(Key);
    // A shared address choice already has an assignment. Expanding it here
    // would make its other use look single-use and duplicate the selection.
    if (Address && Address->Kind == ExprKind::BinOp &&
        Address->Op == NdOp::SELECT)
      if (const auto It = UseCount.find(Key);
          It != UseCount.end() && It->second > 1)
        Address.reset();
  }
  if (!Address)
    Address = medvarToExpr(V);

  // LowIR represents x86 effective addresses as 8-byte VAs even when their
  // arithmetic wraps at the target pointer width. Recover that width at the
  // memory boundary; do not narrow arbitrary wide arithmetic or sign-extended
  // addresses. The unsigned bit view preserves zero extension when bit 31 is
  // set, including when the emitted C runs on a 64-bit host.
  const uint16_t PointerBytes = getTargetRegInfo(TargetArch).PointerSize;
  if (!Address || !PointerBytes || PointerBytes >= 8 ||
      Address->Kind != ExprKind::UnaryOp || Address->Op != NdOp::INT_ZEXT ||
      Address->Operands.size() != 1 || !Address->Operands[0] ||
      !Address->Type || Address->Type->Kind != NdTypeKind::Int ||
      Address->Type->Size != 8 ||
      Address->MemoryOrdering != NdMemoryOrdering::None ||
      Address->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return Address;
  const ExprPtr &Source = Address->Operands[0];
  if (!Source->Type || Source->Type->Kind != NdTypeKind::Int ||
      Source->Type->Size != PointerBytes)
    return Address;
  return HighExpr::makeBitCast(Source, NdType::makeInt(PointerBytes, false));
}

ExprPtr MedToHighConverter::sourceBitSlice(const ExprPtr &Value,
                                           uint64_t ByteOffset, uint16_t Bytes,
                                           unsigned Depth) {
  if (!Value || !Bytes ||
      Depth > ::neverd::limits::ir::kMedToHighConverterSourceBitSliceDepthLimit)
    return HighExpr::makeUndef(Bytes);
  if (Value->Kind == ExprKind::Var)
    if (const auto Found = SourcePhiSlices.find(varKey(Value->Var));
        Found != SourcePhiSlices.end())
      if (const auto Slice = Found->second.find({ByteOffset, Bytes});
          Slice != Found->second.end())
        return HighExpr::makeVar(Slice->second, NdType::makeInt(Bytes, false));
  if (Value->Kind == ExprKind::Var && Value->Var.Kind != MedVar::Param)
    if (auto Definition = inlineableDefinition(varKey(Value->Var)))
      if (Definition.get() != Value.get())
        return sourceBitSlice(Definition, ByteOffset, Bytes, Depth + 1);
  // A source scalar describes only part of its machine carrier. Preserve a
  // partially overlapping slice's known bytes: a subsequent narrower read may
  // discard the unknown suffix. An entirely unknown slice stays unknown.
  if (!Value->Type || ByteOffset >= Value->Type->Size)
    return HighExpr::makeUndef(Bytes);
  if (Bytes > Value->Type->Size - ByteOffset) {
    const uint16_t Known = Value->Type->Size - ByteOffset;
    auto Slice = HighExpr::makeBinop(
        NdOp::CONCAT, HighExpr::makeUndef(Bytes - Known),
        sourceBitSlice(Value, ByteOffset, Known, Depth + 1));
    Slice->Type = NdType::makeInt(Bytes, false);
    return Slice;
  }
  if (Value->Type->Kind == NdTypeKind::Struct) {
    // A machine reader can observe part of a vector member (including its
    // upper word). Select the complete source member before slicing its bits;
    // record padding and slices spanning members are not source values.
    for (const auto &Member : sourceValueMembers(Value->Type))
      if (ByteOffset >= Member.ByteOffset &&
          ByteOffset + Bytes <= Member.ByteOffset + Member.Type->Size) {
        auto Field = HighExpr::makeBitCast(
            HighExpr::makeRecordField(Value, Member.ByteOffset,
                                      Member.Type->Size),
            NdType::makeInt(Member.Type->Size, false));
        return sourceBitSlice(Field, ByteOffset - Member.ByteOffset, Bytes,
                              Depth + 1);
      }
    return HighExpr::makeUndef(Bytes);
  }
  if (Value->Kind == ExprKind::BinOp && Value->Operands.size() >= 2) {
    if (Value->Op == NdOp::CONCAT && Value->Operands[1] &&
        Value->Operands[1]->Type) {
      const auto LowBytes = Value->Operands[1]->Type->Size;
      if (ByteOffset + Bytes <= LowBytes)
        return sourceBitSlice(Value->Operands[1], ByteOffset, Bytes, Depth + 1);
      if (ByteOffset >= LowBytes)
        return sourceBitSlice(Value->Operands[0], ByteOffset - LowBytes, Bytes,
                              Depth + 1);
    }
    if (Value->Op == NdOp::SUBBYTES && Value->Operands[1] &&
        Value->Operands[1]->Kind == ExprKind::Const &&
        Value->Operands[1]->ConstVal <= 16)
      return sourceBitSlice(Value->Operands[0],
                            ByteOffset + Value->Operands[1]->ConstVal, Bytes,
                            Depth + 1);
  }
  if (Value->Kind == ExprKind::UnaryOp &&
      (Value->Op == NdOp::INT_ZEXT || Value->Op == NdOp::INT_SEXT) &&
      Value->Operands.size() == 1 && Value->Operands[0] &&
      Value->Operands[0]->Type &&
      ByteOffset + Bytes <= Value->Operands[0]->Type->Size)
    return sourceBitSlice(Value->Operands[0], ByteOffset, Bytes, Depth + 1);
  if (ByteOffset == 0 && Value->Type->Size == Bytes)
    return Value;
  auto Slice = HighExpr::makeBinop(NdOp::SUBBYTES, Value,
                                   HighExpr::makeConst(ByteOffset, 4));
  Slice->Type = NdType::makeInt(Bytes, false);
  return Slice;
}

ExprPtr MedToHighConverter::packedRecordMember(const MedOp &Op) {
  if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
      !Op.Inputs[1].isConst())
    return {};
  const auto Found = SourceRecordValues.find(varKey(Op.Inputs[0]));
  if (Found == SourceRecordValues.end() || !Found->second->RegisterReturnRecord)
    return {};
  const TypeRef &Record = Found->second;
  const uint64_t From = Op.Inputs[1].ConstVal;
  uint64_t Packed = 0;
  for (size_t I = 0; I < Record->Fields.size(); ++I) {
    const TypeRef &Member = Record->Fields[I];
    if (From < Packed)
      return {};
    if (From - Packed < Member->Size) {
      const bool Floating = Member->Kind == NdTypeKind::Float;
      if ((!Floating && Op.Inputs[0].Size == Record->Size) ||
          Op.Output.Size > Member->Size - (From - Packed))
        return {};
      ExprPtr Value = HighExpr::makeRecordField(
          HighExpr::makeVar(Op.Inputs[0], Record),
          static_cast<uint16_t>(Record->FieldOffsets[I]), Member->Size);
      if (Floating)
        Value =
            HighExpr::makeBitCast(Value, NdType::makeInt(Member->Size, false));
      return sourceBitSlice(Value, From - Packed, Op.Output.Size);
    }
    Packed += Member->Size;
  }
  return {};
}

ExprPtr MedToHighConverter::sourceFloatValue(const MedVar &Value,
                                             uint16_t Bytes) {
  return sourceScalarValue(Value, NdType::makeFloat(Bytes));
}

ExprPtr MedToHighConverter::sourceScalarValue(const MedVar &Value,
                                              const TypeRef &Type) {
  auto Bits = sourceBitSlice(medvarToExpr(Value), 0, Type->Size);
  if (equalSourceTypes(Bits->Type, Type))
    return Bits;
  return HighExpr::makeBitCast(Bits, Type);
}

ExprPtr MedToHighConverter::forceInlineExpr(const ExprPtr &E, InlineUse Use) {
  struct DepthGuard {
    int &D;
    int &N;
    DepthGuard(int &Depth, int &Nodes) : D(Depth), N(Nodes) {
      if (D == 0)
        N = 0;
      ++D;
    }
    ~DepthGuard() { --D; }
  };
  static thread_local int Depth = 0;
  static thread_local int NodeCount = 0;
  static constexpr int kMaxNodes = limits::kMaxSSANodes;

  DepthGuard Guard(Depth, NodeCount);
  if (!E ||
      Depth >
          ::neverd::limits::ir::kMedToHighConverterForceInlineExprDepthLimit ||
      NodeCount > kMaxNodes)
    return E;
  ++NodeCount;

  if (E->Kind == ExprKind::Var && E->Var.Id >= 0 && !E->Var.isConst()) {
    auto Key = varKey(E->Var);
    if (auto Definition = inlineableDefinition(Key))
      if (Definition.get() != E.get())
        return forceInlineExpr(Definition, Use);
  }
  // A frame query reads the same substitutions in the same order, including
  // the depth and node bounds. Only a changed child needs a new parent.
  // These temporary expressions never appear in the emitted function.
  ExprPtr Result;
  if (Use == InlineUse::Output)
    Result = std::make_shared<HighExpr>(*E);
  const auto Expand = [&](const ExprPtr &Child) {
    auto Value = forceInlineExpr(Child, Use);
    if (!Result && Value != Child)
      Result = std::make_shared<HighExpr>(*E);
    return Value;
  };
  for (size_t I = 0; I < E->Operands.size(); ++I) {
    auto Value = Expand(E->Operands[I]);
    if (Result)
      Result->Operands[I] = std::move(Value);
  }
  if (E->IndirectTarget) {
    auto Target = Expand(E->IndirectTarget);
    if (Result)
      Result->IndirectTarget = std::move(Target);
  }
  if (!Result)
    return E;
  if (Use == InlineUse::Output && ExpressionCloneObserver)
    ExpressionCloneObserver(E, Result);
  return Result;
}

bool MedToHighConverter::memoryReadReachesCallTarget(const MedVar &Value,
                                                     bool ImportedSlot,
                                                     const MedBlock *Incoming) {
  const MedBlock *Block = CallTargetUse.Block;
  if (!Block || CallTargetUse.CallIdx > Block->Ops.size())
    return false;
  std::vector<CallTargetUseSite> Path;
  const MedBlock *ReadBlock = nullptr;
  size_t ReadIdx = 0;
  size_t Before = CallTargetUse.CallIdx;
  for (int Depth = 0; Depth < limits::kCallTargetSlotDepth; ++Depth) {
    if (llvm::any_of(Path, [&](const auto &Use) { return Use.Block == Block; }))
      return false;
    Path.push_back({Block, Before});
    for (size_t I = Before; I-- > 0;) {
      const MedOp &Op = Block->Ops[I];
      if (Op.Opcode == NdOp::LOAD && Op.Output.Kind == Value.Kind &&
          Op.Output.Id == Value.Id && Op.Output.SSAVer == Value.SSAVer) {
        ReadBlock = Block;
        ReadIdx = I;
        break;
      }
    }
    if (ReadBlock)
      break;
    if (Depth == 0 && Incoming) {
      if (!ImportedSlot || Block->isRuntimeEntry() ||
          !llvm::is_contained(Block->Preds, Incoming->Id))
        return false;
      Block = Incoming;
      Before = Block->Ops.size();
      continue;
    }
    // A single normal predecessor preserves the original observation's
    // path. Joins, exceptional entries and cycles need a separate must-proof.
    if (!CurMed || Block->Preds.size() != 1 || !Block->ExceptionalPreds.empty())
      return false;
    const auto Pred = llvm::find_if(CurMed->Blocks, [&](const MedBlock &B) {
      return B.Id == Block->Preds.front();
    });
    if (Pred == CurMed->Blocks.end())
      return false;
    Block = &*Pred;
    Before = Block->Ops.size();
  }
  if (!ReadBlock)
    return false;
  // A Linux callback checked in a predecessor is one observation. Forcing
  // its load into the call would fetch the slot again on the taken edge,
  // even when nothing in this function writes the table between the two.
  if (!ImportedSlot && ReadBlock != CallTargetUse.Block && Image &&
      Image->X86LinuxSites)
    if (auto Uses = UseCount.find(varKey(Value));
        Uses != UseCount.end() && Uses->second > 1)
      return false;
  const MedOp &Read = ReadBlock->Ops[ReadIdx];
  if (Read.SourceObserved || Read.MemoryOrdering != NdMemoryOrdering::None ||
      Read.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const uint64_t StackPointer = getTargetRegInfo(TargetArch).StackPointer;
  // Whether \p Address, used by the op at \p Before, is this function's own
  // stack: the stack pointer through copies, zero extensions and constant
  // offsets.
  auto frameAddress = [&](const MedBlock &Scope, size_t Before,
                          MedVar Address) {
    for (size_t I = Before; I-- > 0;) {
      if (Address.Kind == MedVar::Reg && Address.RegOff == StackPointer)
        return true;
      const MedOp &Def = Scope.Ops[I];
      if (Def.Output.Kind != Address.Kind || Def.Output.Id != Address.Id ||
          Def.Output.SSAVer != Address.SSAVer || Def.NumInputs < 1)
        continue;
      const bool Offset =
          (Def.Opcode == NdOp::INT_ADD || Def.Opcode == NdOp::INT_SUB) &&
          Def.NumInputs == 2 && Def.Inputs[1].isConst();
      if (Def.Opcode != NdOp::COPY && Def.Opcode != NdOp::INT_ZEXT && !Offset)
        return false;
      Address = Def.Inputs[0];
    }
    return Address.Kind == MedVar::Reg && Address.RegOff == StackPointer;
  };
  if (Read.NumInputs < 1)
    return false;
  // A store to this function's stack (outgoing arguments, spills) and a read
  // of image or heap memory name different storage, and so do a heap store
  // and a stack read.  A pointer the function loaded is assumed not to point
  // into its own frame.
  const bool ReadsFrame = frameAddress(*ReadBlock, ReadIdx, Read.Inputs[0]);
  for (const auto &Use : Path) {
    const size_t Begin = Use.Block == ReadBlock ? ReadIdx + 1 : 0;
    for (size_t I = Begin; I < Use.CallIdx; ++I) {
      const MedOp &Op = Use.Block->Ops[I];
      if (Op.MemoryOrdering != NdMemoryOrdering::None)
        return false;
      // A store, call or atomic can change the memory the read observed.
      switch (Op.Opcode) {
      case NdOp::STORE:
        if (Op.NumInputs != 2 ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        if (frameAddress(*Use.Block, I, Op.Inputs[0]) != ReadsFrame)
          continue;
        // A named image slot cannot alias a private spill, including one
        // addressed via a frame pointer defined in a predecessor. Do not
        // infer the same disjointness for an arbitrary loaded pointer.
        if (ImportedSlot && !ReadsFrame && CurMed && CurMed->FrameSize > 0) {
          indexMedDefinitions();
          const auto &Address = Op.Inputs[0];
          const auto Width = Op.Inputs[1].Size;
          if (EntryStackOffsets->inPrivateFrame(Address, Width,
                                                CurMed->FrameSize))
            continue;
          if (const auto At = EntryStackOffsets->wordStackOffset(Address);
              At && Width && *At >= -CurMed->FrameSize &&
              *At <= -int64_t(Width))
            continue;
        }
        return false;
      case NdOp::INTRINSIC:
        if (ImportedSlot && isMemoryPreservingGuard(Op, TargetArch))
          continue;
        if (Op.NumInputs >= 1 && Op.Inputs[0].isConst() &&
            writesOnlySupportState(
                static_cast<Intrinsic>(Op.Inputs[0].ConstVal)))
          continue;
        return false;
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::ATOMIC_XCHG:
      case NdOp::ATOMIC_ADD:
      case NdOp::ATOMIC_CMPXCHG:
        return false;
      default:
        break;
      }
    }
  }
  return true;
}

ExprPtr MedToHighConverter::forceInlineCallTarget(const ExprPtr &E) {
  struct DepthGuard {
    int &D;
    DepthGuard(int &Depth) : D(Depth) { ++D; }
    ~DepthGuard() { --D; }
  };
  static thread_local int Depth = 0;
  DepthGuard Guard(Depth);
  if (!E || Depth > ::neverd::limits::ir::
                        kMedToHighConverterForceInlineCallTargetDepthLimit)
    return E;
  if (E->Kind == ExprKind::Var && E->Var.Id >= 0 && !E->Var.isConst()) {
    auto Key = varKey(E->Var);
    // Keep a computed target shared with a guard or an argument. Resolution
    // already inspected its definition; expanding it here would evaluate
    // the same arithmetic again and defeat ordinary multi-use inlining.
    if (!MemoryReadOutputs.count(Key))
      if (auto Uses = UseCount.find(Key);
          Uses != UseCount.end() && Uses->second > 1)
        return E;
    if (!PhiOutputVars.count(Key) && (!MemoryReadOutputs.count(Key) ||
                                      memoryReadReachesCallTarget(E->Var))) {
      auto It = DefExpr.find(Key);
      if (It != DefExpr.end() && It->second &&
          It->second->Kind != ExprKind::Call &&
          It->second->Kind != ExprKind::Phi &&
          It->second->MemoryOrdering == NdMemoryOrdering::None &&
          It->second.get() != E.get())
        return forceInlineCallTarget(It->second);
    }
  }
  auto Result = std::make_shared<HighExpr>(*E);
  for (size_t I = 0; I < Result->Operands.size(); ++I)
    Result->Operands[I] = forceInlineCallTarget(Result->Operands[I]);
  if (Result->IndirectTarget)
    Result->IndirectTarget = forceInlineCallTarget(Result->IndirectTarget);
  if (ExpressionCloneObserver)
    ExpressionCloneObserver(E, Result);
  return Result;
}

//===----------------------------------------------------------------------===//
// buildExpressions
//===----------------------------------------------------------------------===//

void MedToHighConverter::collectSourcePhiSlices(const MedFunc &Med) {
  std::vector<const MedOp *> Requests;
  for (const auto &Block : Med.Blocks)
    for (const auto &Op : Block.Ops)
      if (!Op.Dead && Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
          Op.Inputs[1].isConst() && PhiOutputVars.count(varKey(Op.Inputs[0])))
        Requests.push_back(&Op);
  if (Requests.empty())
    return;
  VarKeyMap<const PhiNode *> Phis;
  for (const auto &Block : Med.Blocks)
    if (Block.ExceptionalPreds.empty())
      for (const auto &Phi : Block.Phis)
        if (!Phi.ExceptionalEntry)
          Phis.emplace(varKey(Phi.Output), &Phi);
  using SliceRange = std::pair<uint64_t, uint16_t>;
  std::vector<std::pair<VarKey, SliceRange>> Pending;
  const auto Add = [&](VarKey Key, SliceRange Range) {
    const auto Found = Phis.find(Key);
    if (Found == Phis.end() || Range.first >= Found->second->Output.Size ||
        !Range.second ||
        Range.second > Found->second->Output.Size - Range.first ||
        Range.second == Found->second->Output.Size)
      return;
    auto [It, Inserted] = SourcePhiSlices[Key].try_emplace(Range);
    if (!Inserted)
      return;
    MedVar &Value = It->second;
    Value.Kind = MedVar::Temp;
    Value.Id = NextHighTempId++;
    Value.Size = Range.second;
    Value.TheArch = TargetArch;
    PhiOutputVars.insert(varKey(Value));
    Pending.emplace_back(Key, Range);
  };
  for (const auto *Op : Requests)
    Add(varKey(Op->Inputs[0]), {Op->Inputs[1].ConstVal, Op->Output.Size});
  // A slice follows the same edges as its whole PHI. Index each (PHI, range)
  // once, including cycles, and keep effectful incoming definitions shared.
  for (size_t I = 0; I < Pending.size(); ++I) {
    const auto [Key, Range] = Pending[I];
    for (const auto &[Pred, Input] : Phis.at(Key)->Args) {
      (void)Pred;
      if (Input.Id >= 0)
        ++UseCount[varKey(Input)];
      Add(varKey(Input), Range);
    }
  }
}

// A register holding a word calculation can be widened once and then
// sliced many times. Recursively substituting through those slices turns
// a short sequence of rounds into an exponentially large expression.
// Count occurrences up to the same threshold as the late naming pass.
static bool largeSharedCalculation(const HighExpr &E) {
  if (E.Kind != ExprKind::BinOp || E.Op == NdOp::CONCAT ||
      E.Op == NdOp::SUBBYTES || !E.Type || E.Type->Kind != NdTypeKind::Int)
    return false;
  llvm::SmallVector<const HighExpr *, 16> Pending{&E};
  uint64_t Budget = ::neverd::limits::ir::kHighSharedExpressionsMinPrintedNodes;
  while (!Pending.empty()) {
    if (--Budget == 0)
      return true;
    const auto *Node = Pending.pop_back_val();
    Node->forEachChildExpr(
        [&](const ExprPtr &Child) { Pending.push_back(Child.get()); });
  }
  return false;
}

void MedToHighConverter::buildExpressions(const MedFunc &Med) {
  UseCount.clear();
  DefExpr.clear();
  SourceRecordValues.clear();
  SourceFloatCallValues.clear();
  SourcePhiSlices.clear();
  collectI386GotBase(Med);
  collectI386PcRootedValues(Med);
  UnsetHighValues.clear();
  for (const MedVar &Value :
       unreadUnsetValuesOf(Med, getTargetRegInfo(TargetArch)))
    UnsetHighValues.insert(varKey(Value));
  for (const auto &Block : Med.Blocks)
    for (const auto &Op : Block.Ops)
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          Op.Output.Size) {
        const auto Type = sourceCallResultType(Op);
        if (!Type)
          continue;
        if (Type->Kind == NdTypeKind::Struct)
          SourceRecordValues.emplace(varKey(Op.Output), Type);
        else if (Type->Kind == NdTypeKind::Float && Type->Size <= 8 &&
                 Op.Output.Size == 10 && Op.Output.Kind == MedVar::Reg &&
                 getTargetRegInfo(TargetArch).isX87StackReg(Op.Output.RegOff))
          SourceFloatCallValues.emplace(varKey(Op.Output), Type);
      }
  CallOutputs.clear();
  PhiOutputVars.clear();
  MemoryReadOutputs.clear();
  NextHighTempId = 0;
  SwiftErrorEntryInput.reset();
  auto ReserveIdentity = [&](const MedVar &Value) {
    if (Value.Id >= NextHighTempId && Value.Id < INT_MAX)
      NextHighTempId = Value.Id + 1;
  };
  for (const auto &Block : Med.Blocks) {
    for (const auto &Operation : Block.Ops) {
      ReserveIdentity(Operation.Output);
      for (unsigned I = 0; I < Operation.NumInputs; ++I)
        ReserveIdentity(Operation.Inputs[I]);
    }
    for (const auto &Phi : Block.Phis) {
      ReserveIdentity(Phi.Output);
      for (const auto &[Pred, Value] : Phi.Args)
        ReserveIdentity(Value);
    }
  }

  if (Med.SourceParametersBound && Med.SourceTypeHint)
    if (const auto Error = sourceABIErrorResult(*Med.SourceTypeHint)) {
      MedVar Input;
      Input.Kind = MedVar::Temp;
      Input.Id = NextHighTempId++;
      Input.Size = Error->Type->Size;
      Input.TheArch = TargetArch;
      SwiftErrorEntryInput = Input;
    }

  for (const MedCallClobber &Clobber : Med.CallClobbers)
    if (Clobber.PreservedPrefixSize > 0 && Clobber.PreservedInput.Id >= 0)
      UseCount[varKey(Clobber.PreservedInput)]++;

  for (auto &Blk : Med.Blocks) {
    for (auto &Op : Blk.Ops) {
      if (Op.Opcode == NdOp::LOAD && Op.Output.Id >= 0 && Op.Output.Size > 0)
        MemoryReadOutputs.insert(varKey(Op.Output));
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].Id >= 0)
          UseCount[varKey(Op.Inputs[I])]++;
    }
    for (auto &Phi : Blk.Phis) {
      for (auto &[PredId, Arg] : Phi.Args)
        if (Arg.Id >= 0)
          UseCount[varKey(Arg)]++;
      if (Phi.Output.Id >= 0 && Phi.Output.Size > 0)
        PhiOutputVars.insert(varKey(Phi.Output));
    }
  }
  // ABI recovery binds call operands after SSA, outside the MedOp input
  // array. They are real uses of their reaching definitions: omitting them
  // makes a computed outgoing register look dead before HighIR builds calls.
  // An operand the call's block also stores before the call (an i386 push)
  // is read once: that store is the argument itself, which dead-store
  // elimination drops, so a single-use definition still prints inline.
  std::map<int, const MedBlock *> BlockById;
  for (const auto &Blk : Med.Blocks)
    BlockById.emplace(Blk.Id, &Blk);
  for (const MedCallInfo &Call : Med.CallInfos) {
    VarKeySet Stored;
    if (auto It = BlockById.find(Call.BlockId); It != BlockById.end())
      for (int J = Call.OpIdx - 1;
           J >= 0 && J < static_cast<int>(It->second->Ops.size()); --J) {
        const MedOp &Op = It->second->Ops[static_cast<size_t>(J)];
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::INTRINSIC)
          break;
        if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
            Op.Inputs[1].Id >= 0)
          Stored.insert(varKey(Op.Inputs[1]));
      }
    for (const MedVar &Arg : Call.Args)
      if (Arg.Id >= 0 && !Stored.count(varKey(Arg)))
        UseCount[varKey(Arg)]++;
  }

  collectSourcePhiSlices(Med);

  // A scalar can have one immediate use (its widened register) and many
  // consumers through that register's views. Propagate sharing backwards
  // once through those transports, without expanding expression trees.
  VarKeyMap<VarKey> ViewInputs;
  for (const MedBlock &Block : Med.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Id >= 0 && Op.NumInputs && Op.Inputs[0].Id >= 0 &&
          (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
           Op.Opcode == NdOp::INT_SEXT ||
           (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
            Op.Inputs[1].isConst())))
        ViewInputs.emplace(varKey(Op.Output), varKey(Op.Inputs[0]));
  VarKeySet SharedViews;
  std::vector<VarKey> SharedWork;
  for (const auto &[Key, Count] : UseCount)
    if (Count > 1) {
      SharedViews.insert(Key);
      SharedWork.push_back(Key);
    }
  for (size_t I = 0; I != SharedWork.size(); ++I)
    if (const auto View = ViewInputs.find(SharedWork[I]);
        View != ViewInputs.end() && SharedViews.insert(View->second).second)
      SharedWork.push_back(View->second);

  // Build each definition before its uses: a use builds its single-use
  // definition inline, and a definition that is not yet built leaves a name
  // whose assignment is never emitted. Block order is not dominance order (a
  // loop entered at its bottom test lays that test out after the body that
  // uses its values), so walk each root's blocks in reverse post-order.
  std::vector<const MedBlock *> Order;
  {
    std::unordered_map<int, size_t> IndexOf;
    for (size_t I = 0; I < Med.Blocks.size(); ++I)
      IndexOf[Med.Blocks[I].Id] = I;
    std::vector<char> Seen(Med.Blocks.size(), 0);
    // The entry first, which a loop back to it may give predecessors, then
    // each block only an exception enters, then whatever no root reaches: a
    // block a later root alone reaches, as GCC's cold part a landing pad
    // jumps to, takes its definitions from it.
    std::vector<size_t> Starts;
    if (!Med.Blocks.empty())
      Starts.push_back(0);
    for (size_t I = 1; I < Med.Blocks.size(); ++I)
      if (Med.Blocks[I].Preds.empty())
        Starts.push_back(I);
    for (size_t I = 1; I < Med.Blocks.size(); ++I)
      Starts.push_back(I);
    for (const size_t Root : Starts) {
      if (Seen[Root])
        continue;
      std::vector<const MedBlock *> Post;
      std::vector<std::pair<size_t, size_t>> Stack{{Root, 0}};
      Seen[Root] = 1;
      while (!Stack.empty()) {
        const size_t B = Stack.back().first;
        const std::vector<int> &Succs = Med.Blocks[B].Succs;
        if (Stack.back().second < Succs.size()) {
          auto It = IndexOf.find(Succs[Stack.back().second++]);
          if (It != IndexOf.end() && !Seen[It->second]) {
            Seen[It->second] = 1;
            Stack.push_back({It->second, 0});
          }
          continue;
        }
        Post.push_back(&Med.Blocks[B]);
        Stack.pop_back();
      }
      Order.insert(Order.end(), Post.rbegin(), Post.rend());
    }
  }
  for (const MedBlock *Block : Order) {
    const MedBlock &Blk = *Block;
    for (auto &Op : Blk.Ops) {
      if (Op.Output.Id >= 0 && Op.Output.Size > 0) {
        auto Key = varKey(Op.Output);
        auto Definition = medOpToExpr(Op);
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::INTRINSIC)
          CallOutputs.insert(Key);
        if (SharedViews.count(Key) && Definition) {
          // Keep the original assignment, not a second expression for
          // sourceBitSlice or a forced inline use to expand again.
          if (largeSharedCalculation(*Definition)) {
            UseCount[Key] = std::max(UseCount[Key], 2);
            continue;
          }
          if (Definition->Kind == ExprKind::BitCast &&
              Definition->Operands.size() == 1 &&
              Definition->Operands[0]->Type &&
              Definition->Operands[0]->Type->Kind == NdTypeKind::Float)
            UseCount[Key] = std::max(UseCount[Key], 2);
        }
        DefExpr[Key] = std::move(Definition);
      }
    }
    for (auto &Phi : Blk.Phis) {
      if (Phi.Output.Id < 0 || Phi.Output.Size == 0)
        continue;
      auto Key = varKey(Phi.Output);
      if (DefExpr.count(Key))
        continue;
      int BestPred = INT_MAX;
      const MedVar *BestArg = nullptr;
      for (auto &[PredId, Arg] : Phi.Args) {
        if (PredId < BestPred) {
          BestPred = PredId;
          BestArg = &Arg;
        }
      }
      if (BestArg)
        DefExpr[Key] = medvarToExpr(*BestArg);
    }
  }
}

//===----------------------------------------------------------------------===//
// convert — top-level MedIR to HighIR pipeline
//===----------------------------------------------------------------------===//

void MedToHighConverter::collectItaniumCallFrameOffsets(HighFunc &Func,
                                                        const MedFunc &Med) {
  if (!Med.ExceptionMetadata || !Med.ExceptionMetadata->Itanium ||
      !Med.ExceptionMetadata->Itanium->IsCallSiteAddressForm ||
      getPersonalityRuntime(Med.ExceptionMetadata->Personality) !=
          SourceLanguageRuntime::CxxItanium ||
      (!Func.FrameSize && !Func.FrameHeadroom))
    return;
  const auto &TRI = getTargetRegInfo(TargetArch);
  const auto AddressBytes = TRI.addressRegisterBytes();
  const auto &LSDA = *Med.ExceptionMetadata->Itanium;
  const MedVar *EntryStack = nullptr;
  for (const MedOp &Op : Med.Blocks.front().Ops)
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
        Op.Output == Op.Inputs[0] && Op.Output.Kind == MedVar::Reg &&
        Op.Output.RegOff == TRI.StackPointer &&
        Op.Output.Size == AddressBytes && Op.Output.SSAVer == 0)
      EntryStack = &Op.Output;
  if (!EntryStack)
    return;
  // A saved register may also carry a frame address (for example x26 names
  // a local string). Snapshot these before calls, before an epilogue can
  // restore the caller's values. The affine proof below admits only exact
  // frame addresses; other machine faults retain the original range SSA.
  using FrameValues = std::vector<MedVar>;
  std::vector<uint64_t> Registers{TRI.StackPointer};
  for (uint64_t Register : TRI.CalleeSaveRegs)
    if (!TRI.isVectorReg(Register) && !llvm::is_contained(Registers, Register))
      Registers.push_back(Register);
  // These facts require a complete address register, not the argument scanner's
  // narrower register views. Index each block's full-width PHIs and last
  // writes once, then share predecessor queries across all protected calls.
  using RegisterKey = std::pair<int, size_t>;
  std::map<RegisterKey, MedVar> Entries, Exits;
  for (const MedBlock &Block : Med.Blocks) {
    for (size_t R = 0; R != Registers.size(); ++R) {
      for (const PhiNode &Phi : Block.Phis)
        if (Phi.Output.Kind == MedVar::Reg &&
            Phi.Output.RegOff == Registers[R] &&
            Phi.Output.Size == AddressBytes)
          Entries[{Block.Id, R}] = Phi.Output;
      for (const MedOp &Op : Block.Ops) {
        if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
            Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[1].isConst() &&
            Op.Inputs[1].ConstVal == 0 &&
            Op.Output.RegOff == Op.Inputs[0].RegOff &&
            Op.Output.Size <= Op.Inputs[0].Size)
          continue; // a synchronized view does not write the address
        const auto Write = [&](const MedVar &V) {
          if (V.Kind == MedVar::Reg && V.Size &&
              V.RegOff < Registers[R] + AddressBytes &&
              Registers[R] < V.RegOff + V.Size)
            Exits[{Block.Id, R}] =
                V.RegOff == Registers[R] && V.Size == AddressBytes
                    ? V
                    : MedVar::makeUnspecified(AddressBytes, TargetArch);
        };
        Write(Op.Output);
        for (const MedVar &V : Op.IntrinsicOutputs)
          Write(V);
        if (&Block == &Med.Blocks.front() && Op.Opcode == NdOp::COPY &&
            Op.NumInputs == 1 && Op.Output == Op.Inputs[0] &&
            Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == Registers[R] &&
            Op.Output.Size == AddressBytes)
          Entries[{Block.Id, R}] = Op.Output;
      }
    }
  }
  std::map<RegisterKey, std::vector<RegisterKey>> CarriedTo;
  for (const MedBlock &Block : Med.Blocks)
    for (size_t R = 0; R != Registers.size(); ++R) {
      const RegisterKey Key{Block.Id, R};
      if (Entries.count(Key))
        continue;
      for (int Pred : Block.Preds)
        CarriedTo[{Pred, R}].push_back(Key);
      if (Block.Preds.empty() && Registers[R] == TRI.StackPointer)
        for (const auto &Edge : Block.ExceptionalPreds)
          CarriedTo[{Edge.BlockId, R}].push_back(Key);
    }
  for (const auto &[Key, Value] : Entries)
    Exits.emplace(Key, Value);
  std::vector<RegisterKey> Pending;
  for (const auto &[Key, Value] : Exits)
    Pending.push_back(Key);
  // SSA supplies a PHI wherever reaching values differ. Without one,
  // every predecessor that defines this full-width value agrees. A seedless
  // loop stays unknown; each seeded block/register is propagated once.
  for (size_t I = 0; I != Pending.size(); ++I) {
    const RegisterKey Key = Pending[I];
    if (const auto Uses = CarriedTo.find(Key); Uses != CarriedTo.end())
      for (const RegisterKey &User : Uses->second)
        if (Entries.emplace(User, Exits.at(Key)).second &&
            Exits.emplace(User, Exits.at(Key)).second)
          Pending.push_back(User);
  }
  std::map<std::pair<int, va_t>, std::vector<FrameValues>> Calls;
  for (const MedBlock &Block : Med.Blocks) {
    if (Block.ExceptionalSuccs.empty())
      continue;
    FrameValues Current(Registers.size(),
                        MedVar::makeUnspecified(AddressBytes, TargetArch));
    for (size_t R = 0; R != Registers.size(); ++R)
      if (const auto Value = Entries.find({Block.Id, R});
          Value != Entries.end())
        Current[R] = Value->second;
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        std::set<va_t> Pads;
        for (const ItaniumCallSite &Site : LSDA.CallSites)
          if (Site.LandingPadVA && Op.Addr >= Site.GuardedRange.Begin &&
              Op.Addr < Site.GuardedRange.End)
            Pads.insert(Site.LandingPadVA);
        for (va_t Pad : Pads)
          Calls[{Block.Id, Pad}].push_back(Current);
      }
      const auto Written = [&](const MedVar &Value) {
        if (Value.Kind != MedVar::Reg || !Value.Size)
          return;
        for (size_t R = 0; R != Registers.size(); ++R)
          if (Value.RegOff < Registers[R] + AddressBytes &&
              Registers[R] < Value.RegOff + Value.Size)
            Current[R] =
                Value.RegOff == Registers[R] && Value.Size == AddressBytes
                    ? Value
                    : MedVar::makeUnspecified(AddressBytes, TargetArch);
      };
      Written(Op.Output);
      for (const MedVar &Aux : Op.IntrinsicOutputs)
        Written(Aux);
    }
  }
  if (Calls.empty())
    return;
  MedFunc AtCalls = Med;
  for (MedBlock &Block : AtCalls.Blocks) {
    if (Block.ExceptionalPreds.empty())
      continue;
    std::set<int> Exceptional;
    for (const auto &Edge : Block.ExceptionalPreds)
      Exceptional.insert(Edge.BlockId);
    for (PhiNode &Phi : Block.Phis) {
      const auto Register = llvm::find(Registers, Phi.Output.RegOff);
      if (Phi.Output.Kind != MedVar::Reg || Phi.Output.Size != AddressBytes ||
          Register == Registers.end())
        continue;
      decltype(Phi.Args) Inputs;
      for (const auto &[Pred, Value] : Phi.Args) {
        if (!Exceptional.count(Pred) || llvm::is_contained(Block.Preds, Pred)) {
          Inputs.emplace_back(Pred, Value);
          continue;
        }
        const auto At = Calls.find({Pred, Block.StartAddr});
        if (At != Calls.end())
          for (const FrameValues &Values : At->second)
            Inputs.emplace_back(Pred, Values[Register - Registers.begin()]);
      }
      Phi.Args = std::move(Inputs);
    }
  }
  detail::HighEntryStackOffsets Original(Med, TargetArch);
  detail::HighEntryStackOffsets Projected(AtCalls, TargetArch);
  for (const MedBlock &Block : Med.Blocks)
    for (const PhiNode &Phi : Block.Phis)
      if (!Original.offset(Phi.Output))
        if (const auto Offset = Projected.offset(Phi.Output)) {
          ExprPtr Address = HighExpr::makeBinop(
              NdOp::INT_ADD,
              HighExpr::makeVar(*EntryStack,
                                NdType::makeInt(AddressBytes, false)),
              HighExpr::makeConst(static_cast<uint64_t>(*Offset), AddressBytes,
                                  ConstantAddressProvenance::Scalar));
          Address->Type = NdType::makeInt(AddressBytes, false);
          Func.ItaniumCallFrameOffsets.emplace_back(Phi.Output,
                                                    std::move(Address));
        }
}

void MedToHighConverter::attachSEHHandlerEntryCopies(HighFunc &Func,
                                                     const MedFunc &Med) {
  // Shared handlers merge their runtime inputs with ordinary predecessors.
  // Source-only unknown SP inputs stay unknown instead of becoming variables.
  std::map<va_t, std::vector<HighStmt>> Copies;
  std::map<va_t, const MedBlock *> Handlers;
  for (const MedBlock &Block : Med.Blocks)
    for (const PhiNode &Phi : Block.Phis) {
      if (!Phi.ExceptionalEntry)
        continue;
      HighStmt Copy;
      Copy.Kind = StmtKind::Assign;
      Copy.Dst = HighExpr::makeVar(Phi.Output);
      ExprPtr Code = medvarToExpr(*Phi.ExceptionalEntry);
      if (Phi.Output.Size > Phi.ExceptionalEntry->Size) {
        Code = HighExpr::makeUnary(NdOp::INT_ZEXT, Code);
        Code->Type = NdType::makeInt(Phi.Output.Size, false);
      }
      Copy.Val = std::move(Code);
      Copies[Block.StartAddr].push_back(std::move(Copy));
      Handlers.emplace(Block.StartAddr, &Block);
    }
  if (Copies.empty())
    return;
  // The copies then resume the handler block's code at the first statement
  // it still has. Instructions that print nothing, such as the `nop` MinGW's
  // startup code resumes at before its epilogue, leave no statement at the
  // block's own address, so a jump there would name a label nothing carries.
  std::set<va_t> StmtAddrs;
  walkStmts(static_cast<const std::vector<HighStmt> &>(Func.Body),
            [&](const HighStmt &S) {
              if (S.Addr != 0 && S.Addr != InvalidVA)
                StmtAddrs.insert(S.Addr);
            });
  std::map<int, const MedBlock *> BlockById;
  for (const MedBlock &Block : Med.Blocks)
    BlockById.emplace(Block.Id, &Block);
  auto ResumeAddress = [&](const MedBlock &Handler) {
    const MedBlock *Block = &Handler;
    for (size_t Step = 0; Block && Step < Med.Blocks.size(); ++Step) {
      const auto It = StmtAddrs.lower_bound(Block->StartAddr);
      if (It != StmtAddrs.end() && *It < Block->EndAddr)
        return *It;
      if (Block->Succs.size() != 1)
        break;
      const auto Next = BlockById.find(Block->Succs.front());
      Block = Next == BlockById.end() ? nullptr : Next->second;
    }
    return Handler.StartAddr;
  };
  walkStmts(Func.Body, [&](HighStmt &S) {
    if (S.Kind != StmtKind::SEHTry)
      return;
    for (size_t C = 0; C < S.EHClauses.size(); ++C) {
      if (S.EHClauses[C].Kind != HighEHClauseKind::SEHExcept)
        continue;
      auto It = Copies.find(S.EHClauses[C].HandlerVA);
      if (It == Copies.end())
        continue;
      if (S.EHClauseBodies.size() <= C)
        S.EHClauseBodies.resize(C + 1);
      auto &Arm = S.EHClauseBodies[C];
      Arm.insert(Arm.begin(), It->second.begin(), It->second.end());
      if (Arm.size() == It->second.size()) {
        HighStmt Jump;
        Jump.Kind = StmtKind::Goto;
        Jump.GotoTarget = ResumeAddress(*Handlers.at(It->first));
        Arm.push_back(std::move(Jump));
      }
    }
  });
}

std::set<va_t> MedToHighConverter::dispatcherEntries() const {
  std::set<va_t> Entries;
  if (!CurMed)
    return Entries;
  for (const MedBlock &Block : CurMed->Blocks)
    if (!Block.ExceptionalPreds.empty() && Block.StartAddr != 0 &&
        Block.StartAddr != InvalidVA)
      Entries.insert(Block.StartAddr);
  // A termination handler's own local unwind lands here too, as the `goto` its
  // `__finally` clause makes of it, once that has run what the runtime brings.
  for (va_t Target : CurMed->SEHHandlerUnwindTargets)
    Entries.insert({Target, sehResumeEntry(Target)});
  for (const MedSEHLocalUnwindExit &Exit : CurMed->SEHLocalUnwindExits)
    Entries.insert(Exit.Target);
  // So does the runtime, at a continuation, once a catch returns.
  for (const auto &Entry : CurMed->CxxContinuationEntries)
    Entries.insert(Entry.Target);
  return Entries;
}

std::set<va_t>
MedToHighConverter::enteredAddresses(const HighFunc &Func) const {
  std::set<va_t> Entered = dispatcherEntries();
  Entered.merge(gotoTargets(Func.Body));
  return Entered;
}

void MedToHighConverter::anchorDispatcherEntries(HighFunc &Func) const {
  if (!CurMed)
    return;
  std::set<va_t> Present;
  walkStmts(static_cast<const std::vector<HighStmt> &>(Func.Body),
            [&](const HighStmt &S) { Present.insert(S.Addr); });
  // Whether what runs before the statement at \p At in \p Stmts belongs
  // ahead of a block that starts at \p Start, so the unwinder may jump past
  // it: nothing, a statement that does not fall through, another region (a
  // loop or a branch that runs on into the block), another block's anchor,
  // or a simple statement of an earlier instruction. A simple statement of a
  // later one, as a later test's flags folding moved ahead, is the block's
  // own work, which a jump past it would skip.
  auto Boundary = [](const std::vector<HighStmt> &Stmts, size_t At,
                     va_t Start) {
    while (At && Stmts[At - 1].Kind == StmtKind::Nop)
      --At;
    if (!At)
      return true;
    const HighStmt &Before = Stmts[At - 1];
    switch (Before.Kind) {
    case StmtKind::Return:
    case StmtKind::Goto:
    case StmtKind::Break:
    case StmtKind::Continue:
    case StmtKind::If:
    case StmtKind::IfElse:
    case StmtKind::While:
    case StmtKind::DoWhile:
    case StmtKind::For:
    case StmtKind::Switch:
    case StmtKind::Block:
    case StmtKind::SEHTry:
    case StmtKind::CxxTry:
    case StmtKind::ItaniumTry:
      return true;
    default:
      return Before.Addr != 0 && Before.Addr != InvalidVA &&
             Before.Addr < Start;
    }
  };
  // An empty anchor at \p Block's start, ahead of the first statement of the
  // block the body prints, in whichever list holds it: the block's code runs
  // on from there, as from its first instruction. Neither a landing pad nor
  // a local unwind can skip work that folding moved ahead of the statement.
  enum class Outcome { Missing, Placed, Refused };
  auto Place = [&](const MedBlock &Block) {
    // The block's first statement in printed order decides.
    std::function<Outcome(std::vector<HighStmt> &)> In =
        [&](std::vector<HighStmt> &Stmts) {
          for (size_t I = 0; I < Stmts.size(); ++I) {
            HighStmt &S = Stmts[I];
            if (S.Addr > Block.StartAddr && S.Addr < Block.EndAddr) {
              if (!Boundary(Stmts, I, Block.StartAddr))
                return Outcome::Refused;
              HighStmt Anchor;
              Anchor.Kind = StmtKind::Block;
              Anchor.Addr = Block.StartAddr;
              Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(I),
                           std::move(Anchor));
              return Outcome::Placed;
            }
            for (std::vector<HighStmt> *List :
                 {&S.Body, &S.ElseBody, &S.DefaultBody})
              if (const Outcome Found = In(*List); Found != Outcome::Missing)
                return Found;
            for (SwitchCase &Case : S.Cases)
              if (const Outcome Found = In(Case.Body);
                  Found != Outcome::Missing)
                return Found;
            for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
              if (const Outcome Found = In(Clause); Found != Outcome::Missing)
                return Found;
          }
          return Outcome::Missing;
        };
    const Outcome Result = In(Func.Body);
    if (Result == Outcome::Placed)
      Present.insert(Block.StartAddr);
    return Result;
  };
  // A landing pad whose first instructions folded away, as a pad entered
  // past another pad's lone branch to it, keeps its label where its code
  // printed: its code may be nested where the jumps around it led.
  // A catch continuation is also entered directly. Its first instruction
  // can fold into a later return without an ordinary exception predecessor.
  for (const MedBlock &Block : CurMed->Blocks)
    if ((!Block.ExceptionalPreds.empty() ||
         Func.CxxContinuationTargets.count(Block.StartAddr)) &&
        Block.StartAddr != 0 && Block.StartAddr != InvalidVA &&
        Block.EndAddr > Block.StartAddr && !Present.count(Block.StartAddr))
      Place(Block);
  // A local unwind resumes at the start of its target's block, which folding
  // can leave without a statement: the `goto` a `__finally` clause makes of it
  // lands there, wherever the block's code printed.
  std::set<va_t> Unwinds = Func.SEHHandlerUnwindTargets;
  for (const MedSEHLocalUnwindExit &Exit : Func.SEHLocalUnwindExits)
    Unwinds.insert(Exit.Target);
  for (const MedBlock &Block : CurMed->Blocks) {
    if (!Unwinds.count(Block.StartAddr) || Present.count(Block.StartAddr) ||
        Block.EndAddr <= Block.StartAddr)
      continue;
    // A refusal means the block has code. Placing a run-on anchor instead
    // would restore the same unproven jump.
    if (Place(Block) != Outcome::Missing)
      continue;
    // Nothing of the block printed: it only runs on, from inside each try that
    // guards it and past the end of the others.
    const va_t Target = Block.StartAddr;
    auto Guards = [&](const HighStmt &Try) {
      if (Try.EHRange.isValid() && Try.EHRange.contains(Target))
        return true;
      if (!CurMed->ExceptionMetadata || !CurMed->ExceptionMetadata->SEH)
        return false;
      const ExceptionFunction &EH = *CurMed->ExceptionMetadata;
      return llvm::any_of(EH.SEH->Scopes, [&](const SEHScopeRecord &Scope) {
        const auto Range = getSemanticSEHGuardedRange(Scope, TargetArch, EH);
        return Range && Range->contains(Target) &&
               llvm::any_of(Try.EHClauses, [&](const HighEHClause &Clause) {
                 return Clause.HandlerVA == Scope.HandlerVA &&
                        Clause.FilterOrActionVA == Scope.FilterOrFinallyVA;
               });
      });
    };
    std::function<bool(std::vector<HighStmt> &)> PlaceAtRunOn =
        [&](std::vector<HighStmt> &Stmts) {
          HighStmt Anchor;
          Anchor.Kind = StmtKind::Block;
          Anchor.Addr = Target;
          for (size_t I = 0; I < Stmts.size(); ++I) {
            HighStmt &S = Stmts[I];
            if (S.Addr > Target && S.Addr != InvalidVA &&
                !Func.SEHHandlerUnwindTargets.count(sehResumeEntry(S.Addr))) {
              Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(I),
                           std::move(Anchor));
              return true;
            }
            if (S.Kind == StmtKind::SEHTry && Guards(S)) {
              if (!PlaceAtRunOn(S.Body))
                S.Body.push_back(std::move(Anchor));
              return true;
            }
            if (S.Kind == StmtKind::SEHTry)
              continue;
            // An arm that goes on past the block holds it.
            bool Holds = false;
            for (std::vector<HighStmt> *Arm : {&S.Body, &S.ElseBody})
              walkStmts(static_cast<const std::vector<HighStmt> &>(*Arm),
                        [&](const HighStmt &Inner) {
                          Holds |=
                              Inner.Addr > Target && Inner.Addr != InvalidVA;
                        });
            if (Holds && (PlaceAtRunOn(S.Body) || PlaceAtRunOn(S.ElseBody)))
              return true;
          }
          return false;
        };
    if (PlaceAtRunOn(Func.Body))
      Present.insert(Target);
  }
  // An SEH `__except` handler the runtime enters after its filter, whose
  // block folded to a lone jump, keeps its label where that jump leads: an
  // empty arm resumes there, as the handler's jump did.
  if (!CurMed->ExceptionMetadata || !CurMed->ExceptionMetadata->SEH)
    return;
  std::set<va_t> Handlers;
  for (const SEHScopeRecord &Scope : CurMed->ExceptionMetadata->SEH->Scopes)
    if (Scope.Kind != SEHScopeKind::Finally && Scope.HandlerVA)
      Handlers.insert(Scope.HandlerVA);
  for (const MedBlock &Block : CurMed->Blocks) {
    if (!Handlers.count(Block.StartAddr) || Present.count(Block.StartAddr) ||
        Block.EndAddr <= Block.StartAddr || Block.Succs.size() != 1 ||
        Place(Block) != Outcome::Missing)
      continue;
    const int Next = Block.Succs.front();
    if (Next < 0 || static_cast<size_t>(Next) >= CurMed->Blocks.size())
      continue;
    const MedBlock &Successor = CurMed->Blocks[static_cast<size_t>(Next)];
    // Ahead of the successor's first statement in printed order, unless work
    // folding moved ahead of it would be skipped.
    std::function<Outcome(std::vector<HighStmt> &)> Ahead =
        [&](std::vector<HighStmt> &Stmts) {
          for (size_t I = 0; I < Stmts.size(); ++I) {
            HighStmt &S = Stmts[I];
            if (S.Addr >= Successor.StartAddr && S.Addr < Successor.EndAddr) {
              if (!Boundary(Stmts, I, Successor.StartAddr))
                return Outcome::Refused;
              HighStmt Anchor;
              Anchor.Kind = StmtKind::Block;
              Anchor.Addr = Block.StartAddr;
              Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(I),
                           std::move(Anchor));
              return Outcome::Placed;
            }
            for (std::vector<HighStmt> *List :
                 {&S.Body, &S.ElseBody, &S.DefaultBody})
              if (const Outcome Found = Ahead(*List); Found != Outcome::Missing)
                return Found;
            for (SwitchCase &Case : S.Cases)
              if (const Outcome Found = Ahead(Case.Body);
                  Found != Outcome::Missing)
                return Found;
            for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
              if (const Outcome Found = Ahead(Clause);
                  Found != Outcome::Missing)
                return Found;
          }
          return Outcome::Missing;
        };
    if (Ahead(Func.Body) == Outcome::Placed)
      Present.insert(Block.StartAddr);
  }
}

void MedToHighConverter::reduceLateGotos(HighFunc &Func,
                                         llvm::function_ref<void()> RunDCE) {
  if (Func.Body.size() > limits::kMaxLateGotoReductionStmts)
    return;
  // No late rewrite can start without a branch, a jump or a nested list.
  if (llvm::all_of(Func.Body, [](const HighStmt &S) {
        return S.Kind == StmtKind::Assign || S.Kind == StmtKind::ExprStmt ||
               S.Kind == StmtKind::Store || S.Kind == StmtKind::Call ||
               S.Kind == StmtKind::Return;
      }))
    return;
  // The join-default sink models Win64 register joins (structureIfElse).
  const bool LateJoinSink = !CurMed || CurMed->CC == CallingConv::Win64;
  // The dispatcher enters a landing pad without a jump, so one jump to a pad
  // is not its only way in.  Moving the pad's code to that jump would leave
  // its address with no code.
  const std::set<va_t> DispatcherEntries = dispatcherEntries();
  // Most functions need only a few of the late rewrites. Look for their
  // prerequisites together before building each pass's label and use maps.
  // A rewrite can introduce another kind of statement. Once one succeeds,
  // run the rest of that round unconditionally and inspect the new body at
  // the start of the next round.
  const auto Inspect = [&] {
    struct Kinds {
      bool Jump = false;
      bool Loop = false;
      bool Switch = false;
      bool Block = false;
      bool Try = false;
    } Has;
    walkStmts(std::as_const(Func.Body), [&](const HighStmt &S) {
      Has.Jump |= S.Kind == StmtKind::Goto;
      Has.Loop |= S.Kind == StmtKind::While || S.Kind == StmtKind::DoWhile ||
                  S.Kind == StmtKind::For;
      Has.Switch |= S.Kind == StmtKind::Switch;
      Has.Block |= S.Kind == StmtKind::Block;
      Has.Try |= S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::CxxTry ||
                 S.Kind == StmtKind::ItaniumTry;
    });
    return Has;
  };
  auto Has = Inspect();
  bool Dirty = Has.Try && hoistTryExitJumps(Func.Body, DispatcherEntries);
  // Cases that only jump to the same tail become one case first; copying
  // the tail into each of them would multiply it.
  Dirty |=
      (Dirty || Has.Switch) && groupSwitchCases(Func.Body, DispatcherEntries);
  Dirty |= (Dirty || Has.Jump) &&
           duplicateSmallReturnTails(Func.Body, /*PrintedSize=*/false,
                                     DispatcherEntries);
  // Region splices nest whole multi-block regions, so they run only after
  // the local rewrites have settled.  The late rewrites can leave new jumps
  // to a small return tail; those get one more tail-duplication pass.
  // Backward jumps become loops late, once fall-through joins no longer need
  // explicit jumps. Jumps from a loop to what follows it become breaks last:
  // until then they are joins that the rewrites turn into if/else.
  for (int Phase = 0; Phase < 6; ++Phase) {
    // Dead copies left by earlier rewrites can sit between a jump and
    // its label; clear them before the next phase looks.
    if (Phase != 0 && Dirty) {
      RunDCE();
      Dirty = false;
      Has = Inspect();
    }
    if (Phase >= 2) {
      bool Rewritten = false;
      if (Phase == 3)
        Rewritten = Has.Jump && loopifyBackwardGotos(Func.Body);
      else if (Phase == 5) {
        // A switch first takes the exit most of its jumps go to as what
        // follows it, so those jumps become its breaks.
        if (Has.Switch)
          Rewritten = busiestExitFollowsTheSwitch(Func.Body, DispatcherEntries);
        // An arm jumping past the rest of a list can form an else even
        // without a containing loop or switch.
        if (Has.Jump || Has.Switch || Has.Loop)
          Rewritten |= breakToTheLoopFollow(Func.Body, DispatcherEntries);
      } else if (Has.Jump) {
        Rewritten = duplicateSmallReturnTails(Func.Body, /*PrintedSize=*/false,
                                              DispatcherEntries);
        Rewritten |= duplicateSmallJumpTails(Func.Body, DispatcherEntries);
      }
      // The last phase always runs its rounds: the dead-code cleanup above
      // can leave a jump that now just falls through.
      if (!Rewritten && Phase != 5)
        continue;
      Dirty |= Rewritten;
    }
    for (int Round = 0;
         Round < ::neverd::limits::ir::
                     kMedToHighMedToHighConverterReduceLateGotosRoundLimit;
         ++Round) {
      if (Dirty)
        Has = Inspect();
      bool Grouped = false;
      const auto Apply = [&](bool Possible, auto Rewrite) {
        if (Grouped || Possible)
          Grouped |= Rewrite(Func.Body, DispatcherEntries);
      };
      Apply(Has.Switch, groupSwitchCases);
      Apply(Has.Jump, dropJumpsToTheNextStatement);
      Apply(Has.Try, hoistTryExitJumps);
      if (Phase != 0) {
        Apply(Has.Loop, rotateLoopsToTheirEntry);
        Apply(Has.Loop, hoistLoopExitTests);
        Apply(Has.Loop, moveLoopTailsToTheirBreak);
        Apply(Has.Switch, moveSwitchTailsToTheirExit);
        Apply(Has.Switch, absorbSwitchRangeGuards);
        Apply(Has.Loop, unwrapLoopsThatNeverRepeat);
        if (LateJoinSink)
          Grouped |= sinkJoinDefaultsLate(Func, DispatcherEntries);
        if (Grouped || Has.Loop)
          Grouped |= hoistLoopEntryLabels(Func.Body);
        Apply(Has.Block, flattenBlocks);
        Apply(Has.Jump, loopifyTrailingArmBodies);
        Apply(Has.Jump, hoistSharedArmTails);
      }
      if (!reduceSingleUseGotos(Func.Body, /*SpliceRegions=*/Phase != 0,
                                DispatcherEntries) &&
          !Grouped)
        break;
      Dirty = true;
    }
  }
  if (Dirty)
    RunDCE();
}

void MedToHighConverter::validateCallContracts(const MedFunc &Med) {
  for (const MedBlock &Block : Med.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.X87ImportArguments &&
          !(Med.AnalysisOnly && high_detail::hasAnalysisX87CallShape(Op)))
        throw std::runtime_error(
            "C source output requires a native x87 import call adapter");
}

HighFunc MedToHighConverter::convert(const MedFunc &Med, Arch TheArch) {
  if (Med.SkippedSSA) {
    if (Image)
      throw std::runtime_error(
          "mutable HighIR source does not support image relocation");
    return detail::lowerMedMutableToHigh(Med, TheArch, ExpressionObserver,
                                         StatementObserver);
  }
  if (const char *Error = validateAArch64SVEState(Med, TheArch))
    throw std::runtime_error(Error);
  validateCallContracts(Med);
  const ExceptionFunction *EH =
      Med.ExceptionMetadata ? &*Med.ExceptionMetadata : nullptr;
  if (!EH || !EH->SEH || EH->SEH->Scopes.empty() || EH->Cxx || EH->Itanium ||
      EH->Registration)
    return convertOnce(Med, TheArch);
  // Reverse postorder can scatter a guarded range so that no __try holds it,
  // which address order may keep whole, and folding the branches of either
  // can leave a range in parts of two arms.  The first layout that leaves the
  // fewest guarded ranges unstructured, and among those has the fewest tries
  // that jumps enter late, is kept.  How many gotos any prints never enters
  // the choice.  The observers see only the conversion that is kept.
  const auto Restore =
      llvm::make_scope_exit([&] { Layout = SEHLayout::ReversePostorder; });
  const auto Unobserved = [&](SEHLayout As) {
    auto Expression = std::exchange(ExpressionObserver, {});
    auto Clone = std::exchange(ExpressionCloneObserver, {});
    auto Statement = std::exchange(StatementObserver, {});
    Layout = As;
    HighFunc Func = convertOnce(Med, TheArch);
    ExpressionObserver = std::move(Expression);
    ExpressionCloneObserver = std::move(Clone);
    StatementObserver = std::move(Statement);
    return Func;
  };
  const bool Observed =
      ExpressionObserver || ExpressionCloneObserver || StatementObserver;
  // Reverse postorder is usually kept, so observers that can be told to
  // forget what they saw watch it, and another conversion only when it does
  // better.
  const bool Watched = Observed && ObservationReset;
  Layout = SEHLayout::ReversePostorder;
  HighFunc Func = Watched ? convertOnce(Med, TheArch)
                          : Unobserved(SEHLayout::ReversePostorder);
  SEHLayout Kept = SEHLayout::ReversePostorder;
  const auto Misses = [&](const HighFunc &Converted) {
    return std::pair(Converted.UnstructuredExceptionRegions, LateTryEntries);
  };
  auto Least = Misses(Func);
  for (SEHLayout Next : {SEHLayout::AddressOrder, SEHLayout::RegionsFirst}) {
    if (!Least.first && !Least.second)
      break;
    HighFunc Other = Unobserved(Next);
    if (const auto Missed = Misses(Other); Missed < Least) {
      Func = std::move(Other);
      Least = Missed;
      Kept = Next;
    }
  }
  if (Observed && !(Watched && Kept == SEHLayout::ReversePostorder)) {
    if (Watched)
      ObservationReset();
    Layout = Kept;
    Func = convertOnce(Med, TheArch);
  }
  return Func;
}

HighFunc MedToHighConverter::convertOnce(const MedFunc &Med, Arch TheArch) {
  detail::HighSemanticSimplifier Semantics;
  HighConversionTrace Trace(Med, TheArch);
  Trace.med();
  auto TStart = std::chrono::steady_clock::now();
  TargetArch = TheArch;
  CurMed = &Med;
  CallClobberIndex.clear();
  for (const auto &Clobber : Med.CallClobbers) {
    const auto &V = Clobber.Value;
    if (!V.isConst())
      CallClobberIndex.try_emplace({V.Kind, V.Id, V.SSAVer}, &Clobber);
  }
  ParamCopyIndexFunc = nullptr;
  ItaniumPadRowsFor = nullptr;
  OwnPlacesFor = nullptr;
  LeftByCallsFor = nullptr;
  EntryOffsetDefsFor = nullptr;
  DynamicStackFor = nullptr;
  EntryStackOffsets.reset();
  RegisterWalks.reset();
  SourceParameters = Med.SourceTypeHint
                         ? sourceABIParameters(*Med.SourceTypeHint)
                         : std::vector<SourceABIParameter>{};
  HighFunc Func;
  std::chrono::steady_clock::duration DCETime{};
  unsigned DCERuns = 0;
  const auto RunDCE = [&] {
    const auto Begin = std::chrono::steady_clock::now();
    eliminateDeadStmts(Func, Semantics);
    DCETime += std::chrono::steady_clock::now() - Begin;
    ++DCERuns;
  };
  const auto Milliseconds = [](auto Duration) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Duration)
        .count();
  };
  const auto ReportTiming = [&](std::chrono::steady_clock::time_point End,
                                std::chrono::steady_clock::time_point Finish,
                                llvm::function_ref<void(SyncDiag &)> Phases) {
    const auto TotalMs = Milliseconds(End - TStart);
    const char *Detail = std::getenv("NEVERD_HIGHIR_DETAIL");
    const bool WantDetail = Detail && Detail[0] == '1' && Detail[1] == '\0';
    if (WantDetail || TotalMs > limits::ir::kSlowMedToHighReportMilliseconds) {
      auto Message = syncWarning();
      Message << "m2h: " << Med.Name << " took " << TotalMs << "ms ("
              << Med.Blocks.size() << " blocks, " << Func.Body.size()
              << " stmts) [";
      Phases(Message);
      Message << "dce=" << Milliseconds(DCETime) << "ms dce_runs=" << DCERuns
              << " finish=" << Milliseconds(End - Finish - DCETime) << "ms]\n";
    }
    return WantDetail;
  };
  AArch64AuthenticatedCalls.clear();
  AArch64CallAuthentications.clear();
  if (TheArch == Arch::AArch64)
    for (const auto &Call : findAArch64AuthenticatedCalls(Med)) {
      AArch64AuthenticatedCalls.try_emplace(Call.Call, Call.Authentication);
      AArch64CallAuthentications.insert(Call.Authentication);
    }
  ReturnProtectionOps.clear();
  ReturnProtectionAddressReads.clear();
  if (TheArch == Arch::AArch64)
    if (auto Projection = findAArch64ReturnProtection(
            Med, Image ? Image->abiFormat() : BinaryFormat::Unknown,
            Image && Image->AArch64LinuxKernel)) {
      Func.ReturnProtection = Projection->Protection;
      ReturnProtectionOps = std::move(Projection->Operations);
      ReturnProtectionAddressReads = std::move(Projection->AddressReads);
    }
  Func.Entry = Med.Entry;
  Func.I386Regparm = Med.I386Regparm;
  Func.AArch64SVEContextRestore = Med.AArch64SVEContextRestore;
  Func.FrameBytes = Med.FrameBytes;
  Func.ImageBytes = Med.ImageBytes;
  Func.FrameSize = Med.FrameSize;
  Func.FrameHeadroom = Med.FrameHeadroom;
  Func.ObjectRegions = Med.ObjectRegions;
  Func.PrivateFrameBias = privateFrameBias(
      Med, TheArch, Image ? Image->abiFormat() : BinaryFormat::Unknown);
  // The incoming stack argument homes seeded below, written in place or read
  // in place by a variadic function's va_arg walk.
  std::vector<std::pair<int, int64_t>> IncomingStackHomes =
      Med.MutableStackParamHomes;
  if (Med.IsVariadic && Med.VariadicOverflowCount > 0 && !Med.SourceTypeHint) {
    const auto &TRI = getTargetRegInfo(TheArch);
    const int Count = Med.VariadicOverflowCount;
    const int First = static_cast<int>(Med.Params.size()) - Count;
    for (int I = 0; I < Count && First >= 0; ++I)
      IncomingStackHomes.emplace_back(
          First + I,
          Med.VariadicOverflowBase + static_cast<int64_t>(I) * TRI.PointerSize);
    // As the LLVM emitter reserves it, with the same slop past the last.
    Func.FrameHeadroom = std::max(
        Func.FrameHeadroom, Med.VariadicOverflowBase +
                                static_cast<int64_t>(Count) * TRI.PointerSize +
                                limits::kVariadicOverflowSlop);
  }
  Func.Name = Med.Name;
  // A routine whose calls resume at their return address is no `_Noreturn`
  // function to C, though its own code never returns: the scheduler resumes
  // the caller of `runtime.mcall` after the call (goCallResumesAfter), and a
  // C compiler told otherwise would drop what follows.
  Func.DoesNotReturn =
      Med.DoesNotReturn && !(Image && goCallResumesAfter(*Image, Med.Entry));
  Func.ReturnsNoValue = Med.ReturnsNoValue;
  Func.IsVariadic = Med.IsVariadic;
  Func.UsesNativeVariadicStack =
      Med.NativeIntegerVaList ||
      // A verified tail bridge transfers the entire incoming register and
      // stack suffix without materializing a va_list in the body.
      (Med.IsVariadic && Med.AArch64SVEContextRestore) ||
      isX86LinuxXenBridge(Image, Med) ||
      usesDarwinVariadicEntryStack(
          Med, TheArch, Image ? Image->abiFormat() : BinaryFormat::Unknown);
  Func.VaListDisplacement = Med.VaListDisplacement;
  Func.VaRegisterSaveArea = Med.VaRegisterSaveArea;
  Func.VaNamedIntegerRegisters = Med.VaNamedIntegerRegisters;
  Func.VaListCalls = Med.VaListCalls;
  Func.EntryKind = Med.EntryKind;
  Func.ExceptionMetadata = Med.ExceptionMetadata;
  Func.AnalysisOnly = Med.AnalysisOnly;
  Func.ArmCxxLocalBytes = Med.ArmCxxLocalBytes;
  Func.HasUnresolvedSEHFrame = Med.HasUnresolvedSEHFrame;
  Func.SEHTerminationFrameBytes = Med.SEHTerminationFrameBytes;
  Func.SEHHomedArguments = Med.SEHHomedArguments;
  Func.SEHFuncletRegisters = Med.SEHFuncletRegisters;
  Func.SEHHandlerUnwindTargets = Med.SEHHandlerUnwindTargets;
  Func.SEHLocalUnwindExits = Med.SEHLocalUnwindExits;
  for (const auto &Entry : Med.CxxContinuationEntries)
    Func.CxxContinuationTargets.insert(Entry.Target);
  // Any function of an x64 PE can be a catch funclet another's tables name,
  // with no C++ tables of its own (an FH4 catch funclet's unwind record names
  // no handler).
  // Only a certified ARM FH3 catch has a projected R0 or X0 result.
  if (Image && Image->isCOFF() &&
      (TheArch == Arch::X64 ||
       ((TheArch == Arch::AArch64 ||
         (TheArch == Arch::ARM && Med.ArmCxxLocalBytes)) &&
        Med.ExceptionMetadata && Med.ExceptionMetadata->Cxx &&
        Med.ExceptionMetadata->Cxx->IsCatchFunclet)))
    Func.CxxCatchReturns = catchFuncletReturns(Med);
  if (Image)
    Func.GoSource = goSourceFlow(Med, *Image);
  // A catch-all handler can fall into a tail also reached by its protected
  // code. Keep that protected region together before ordinary if recovery
  // nests only its prefix and leaves the shared continuation at outer scope.
  const bool SEHSharedFallthrough = [&] {
    if (!Med.ExceptionMetadata || !Med.ExceptionMetadata->SEH ||
        Med.ExceptionMetadata->SEH->Scopes.size() != 1)
      return false;
    const auto &Scope = Med.ExceptionMetadata->SEH->Scopes.front();
    if (Scope.Kind != SEHScopeKind::CatchAll)
      return false;
    const auto Handler = llvm::find_if(Med.Blocks, [&](const MedBlock &B) {
      return B.StartAddr == Scope.HandlerVA;
    });
    if (Handler == Med.Blocks.end() || Handler->Succs.size() != 1 ||
        Handler->Ops.empty())
      return false;
    const auto Opcode = Handler->Ops.back().Opcode;
    if (Opcode == NdOp::BRANCH || Opcode == NdOp::COND_BR ||
        Opcode == NdOp::INDIR_BR || Opcode == NdOp::RETURN)
      return false;
    const auto Tail = llvm::find_if(Med.Blocks, [&](const MedBlock &B) {
      return B.Id == Handler->Succs.front();
    });
    if (Tail == Med.Blocks.end() || Tail->StartAddr != Handler->EndAddr ||
        Scope.GuardedRange.contains(Tail->StartAddr))
      return false;
    return llvm::any_of(Med.Blocks, [&](const MedBlock &B) {
      return Scope.GuardedRange.contains(B.StartAddr) &&
             llvm::is_contained(B.Succs, Tail->Id);
    });
  }();
  // ARM64 may put the same two finally handlers on a terminal side
  // block and on nested ranges in the returning arm. Folding the branch
  // into an early return first pulls the unprotected tail into the inner
  // arm. Install both ranges while the branch to the side block is explicit.
  const auto SplitNestedFinally = [&] {
    if (TargetArch != Arch::AArch64 || !Med.ExceptionMetadata ||
        !Med.ExceptionMetadata->SEH ||
        Med.ExceptionMetadata->ParseStatus != ExceptionParseStatus::Complete)
      return false;
    const auto &EH = *Med.ExceptionMetadata;
    const auto &Scopes = EH.SEH->Scopes;
    if (Scopes.size() != 4 ||
        !llvm::all_of(Scopes,
                      [](const SEHScopeRecord &S) {
                        return S.ParseStatus ==
                                   ExceptionParseStatus::Complete &&
                               S.Kind == SEHScopeKind::Finally && S.HandlerVA &&
                               S.HandlerVA == S.FilterOrFinallyVA;
                      }) ||
        Scopes[0].HandlerVA == Scopes[1].HandlerVA ||
        Scopes[0].HandlerVA != Scopes[2].HandlerVA ||
        Scopes[1].HandlerVA != Scopes[3].HandlerVA)
      return false;
    auto Range = [&](unsigned I) {
      return getSemanticSEHGuardedRange(Scopes[I], TargetArch, EH);
    };
    auto Inner = Range(0), Outer = Range(1), Side = Range(2), Last = Range(3);
    if (!Inner || !Outer || !Side || !Last || !Outer->contains(*Inner) ||
        Outer->Begin == Inner->Begin || Outer->End == Inner->End ||
        Outer->End >= Side->Begin || Side->Begin != Last->Begin ||
        Side->End != Last->End || Side->End != EH.CodeRange.End)
      return false;
    return llvm::any_of(Med.Blocks, [&](const MedBlock &B) {
      return B.StartAddr == Side->Begin && B.EndAddr <= Side->End &&
             B.Preds.size() == 1 && B.Succs.empty() && !B.Ops.empty() &&
             B.Ops.back().Opcode == NdOp::CALL && B.Ops.back().DoesNotReturn;
    });
  }();
  // Catch returns enter the parent through edges absent from its ordinary
  // CFG. Publish those edges before control-flow cleanup can discard or move
  // their target statements; the funclet bodies are attached module-wide.
  const bool EarlyExceptionRegions =
      Layout == SEHLayout::RegionsFirst || SEHSharedFallthrough ||
      SplitNestedFinally || !Func.CxxContinuationTargets.empty() ||
      (Med.ExceptionMetadata && Med.ExceptionMetadata->Registration &&
       Med.ExceptionMetadata->Registration->hasCxxCallbackStack());
  const auto &ReturnTRI = getTargetRegInfo(TargetArch);
  Func.ReturnType = Med.ReturnType
                        ? Med.ReturnType
                        : inferReturnType(Med, ReturnTRI.IntReturnReg);
  // A whole vector returned in the FP return register is its bits, which C
  // carries as the unsigned 128-bit integer HighC holds vector registers in.
  if (Med.ReturnsVectorRegister && Func.ReturnType &&
      Func.ReturnType->Kind != NdTypeKind::Vector)
    Func.ReturnType = NdType::makeInt(Func.ReturnType->Size, false);
  if (!Med.SourceParametersBound && !Med.ExplicitMIPSRecordResult &&
      isWholeIntegerReturnPair(Med.MultiReturn, ReturnTRI) &&
      !returnsGoResults(Image, Med.Entry)) {
    // Keep the source fields when the proven register pair already has a
    // complete by-value declaration. Otherwise its only type is its bits.
    if (!Image || !Image->AArch64LinuxKernel || !Image->isELF() ||
        !isAAPCS64WordPairRecord(Med.ReturnType))
      Func.ReturnType = NdType::makeInt(2 * ReturnTRI.PointerSize);
  } else if (!Med.SourceParametersBound &&
             (Med.ExplicitMIPSRecordResult || Med.MultiReturn.size() >= 2) &&
             !sourceComplexComponentBytes(Func.ReturnType))
    if (TypeRef Record = multiRegisterReturnType(Med.MultiReturn))
      Func.ReturnType = std::move(Record);
  Func.SourceTypeHint = Med.SourceTypeHint;
  Func.RegisterCopyProjections = Med.RegisterCopyProjections;
  Func.ClassGetterCallFacts = Med.ClassGetterCallFacts;
  collectItaniumCallFrameOffsets(Func, Med);

  for (auto &ML : Med.Locals) {
    HighLocal HL;
    HL.Name = ML.display();
    HL.StackOff = ML.StackOff;
    HL.Type = NdType::makeInt(ML.Size);
    Func.Locals.push_back(HL);
  }

  auto PtrParamRegOffs = detectPtrParamRegs(Med);
  auto PtrParamIds = detectPtrParamIds(Med);
  const auto &TRI = getTargetRegInfo(TheArch);

  // Address-based loop recovery must target the machine header, not its
  // one-time initializers. Keep the physical PC on the captured expression.
  const bool SplitEntry =
      !Med.Blocks.empty() &&
      Med.Blocks.front().Role == MedBlockRole::EntryPreheader;
  const va_t SeedAddr = SplitEntry ? InvalidVA : Med.Entry;

  // Snapshot at entry, before instrumentation or calls can change the
  // physical register. A guest exchange is not a C prototype.
  WindowsStartup Startup;
  auto CaptureGuestInputs = [&] {
    if ((TheArch != Arch::X64 && TheArch != Arch::X86) || !Image)
      return;
    if (Image->abiFormat() == BinaryFormat::COFF)
      Startup = windowsStartup(*Image, Med);
    else if (Image->abiFormat() == BinaryFormat::ELF)
      Startup.Inputs = x86LinuxEntryRegisters(*Image, Med);
    for (const MedVar &V : Startup.Inputs) {
      HighStmt Capture;
      Capture.Kind = StmtKind::Assign;
      Capture.Addr = SeedAddr;
      Capture.KeepsName = true;
      auto Type = NdType::makeInt(V.Size, false);
      Capture.Dst = HighExpr::makeVar(V, Type);
      Capture.Val = HighExpr::makeVar(V, Type);
      Capture.Val->Kind = ExprKind::EntryRegister;
      Capture.Val->EntryVA = Capture.Val->EntryFunctionVA = Med.Entry;
      Func.Body.insert(Func.Body.begin(), std::move(Capture));
    }
  };

  auto CaptureSwiftError = [&] {
    if (!SwiftErrorEntryInput || !Med.SourceTypeHint)
      return;
    const auto Error = sourceABIErrorResult(*Med.SourceTypeHint);
    if (!Error)
      return;
    MedVar Slot;
    Slot.Kind = MedVar::Param;
    Slot.Id = static_cast<int>(Error->ParameterIndex);
    Slot.RegOff = Error->Location.RegisterOffset;
    Slot.Size = 8;
    Slot.TheArch = TheArch;
    HighStmt Capture;
    Capture.Kind = StmtKind::Assign;
    Capture.Dst = HighExpr::makeVar(*SwiftErrorEntryInput, Error->Type);
    Capture.Val = HighExpr::makeLoad(
        HighExpr::makeVar(
            Slot, Med.SourceTypeHint->Parameters[Error->ParameterIndex].Type),
        Error->Type);
    Func.Body.insert(Func.Body.begin(), std::move(Capture));
    Func.SwiftErrorEntry = HighFunc::SwiftErrorEntryProjection{
        *Med.SourceTypeHint, *SwiftErrorEntryInput};
  };

  // MedIR keeps the loads and stores of an incoming stack argument the
  // function writes in place as memory accesses to its home slot. Seed each
  // home with its parameter at entry, as the LLVM emitter does, so the first
  // read sees the argument rather than an uninitialized local.  A variadic
  // function's va_arg walk reads its overflow arguments in place the same
  // way: finalizeVariadicCallees gives each a trailing parameter.  The words
  // of a machine frame the function is entered below come from the stack.
  auto SeedMutableStackParamHomes = [&] {
    if ((IncomingStackHomes.empty() && Med.EntryFrameWords.empty()) ||
        Med.SourceTypeHint)
      return;
    std::optional<MedVar> EntrySP;
    for (const MedBlock &Block : Med.Blocks) {
      for (const MedOp &Op : Block.Ops)
        for (uint8_t I = 0; I < Op.NumInputs && !EntrySP; ++I)
          if (Op.Inputs[I].Kind == MedVar::Reg &&
              Op.Inputs[I].RegOff == TRI.StackPointer &&
              Op.Inputs[I].SSAVer == 0 && Op.Inputs[I].RenameTag < 0)
            EntrySP = Op.Inputs[I];
      if (EntrySP)
        break;
    }
    if (!EntrySP)
      return;
    std::vector<HighStmt> Seeds;
    const auto Store = [&](int64_t Offset, ExprPtr Value) {
      HighStmt Seed;
      Seed.Kind = StmtKind::Store;
      Seed.Addr = SeedAddr;
      Seed.StoreAddr = HighExpr::makeBinop(
          NdOp::INT_ADD, HighExpr::makeVar(*EntrySP),
          HighExpr::makeConst(static_cast<uint64_t>(Offset), EntrySP->Size));
      Seed.StoreVal = std::move(Value);
      Seeds.push_back(std::move(Seed));
    };
    for (const auto &[ParamIdx, Offset] : IncomingStackHomes) {
      if (ParamIdx < 0 || static_cast<size_t>(ParamIdx) >= Med.Params.size())
        continue;
      // The parameter keeps its own id: its index can be another's id, as
      // ARM32's r1 carries id 8, the ninth parameter's index.
      MedVar Param = Med.Params[ParamIdx];
      Param.Kind = MedVar::Param;
      Store(Offset, medvarToExpr(Param));
    }
    const auto At = [&](ExprPtr Base, int64_t Offset) {
      if (!Offset)
        return Base;
      auto Address = HighExpr::makeBinop(
          NdOp::INT_ADD, std::move(Base),
          HighExpr::makeConst(static_cast<uint64_t>(Offset), EntrySP->Size,
                              ConstantAddressProvenance::Scalar));
      Address->Type = NdType::makeInt(EntrySP->Size, false);
      return Address;
    };
    const auto Incoming = [&](int64_t Offset) {
      auto Stack = std::make_shared<HighExpr>();
      Stack->Kind = ExprKind::IncomingStack;
      Stack->Type = NdType::makeInt(EntrySP->Size, false);
      return At(std::move(Stack), Offset);
    };
    for (const auto &[Offset, Bytes] : Med.entryFrameRuns(EntrySP->Size)) {
      if (Bytes <= kX64MachineFrameBytes + kX64ErrorCodeBytes) {
        for (int64_t Word = Offset; Word < Offset + int64_t(Bytes);
             Word += EntrySP->Size)
          Store(Word,
                HighExpr::makeLoad(Incoming(Word),
                                   NdType::makeInt(EntrySP->Size, false)));
        continue;
      }
      const auto Pointer = [](ExprPtr Address) {
        auto Cast = std::make_shared<HighExpr>();
        Cast->Kind = ExprKind::Cast;
        Cast->Type = Cast->CastTo = NdType::makePtr(NdType::makeVoid());
        Cast->Operands.push_back(std::move(Address));
        return Cast;
      };
      HighStmt Copy;
      Copy.Kind = StmtKind::Call;
      Copy.Addr = SeedAddr;
      Copy.CallExpr = HighExpr::makeCall(
          "__builtin_memcpy", 0,
          {Pointer(At(HighExpr::makeVar(*EntrySP), Offset)),
           Pointer(Incoming(Offset)),
           HighExpr::makeConst(Bytes, EntrySP->Size,
                               ConstantAddressProvenance::Scalar)});
      Copy.CallExpr->Type = NdType::makePtr(NdType::makeVoid());
      Seeds.push_back(std::move(Copy));
    }
    Func.Body.insert(Func.Body.begin(), Seeds.begin(), Seeds.end());
  };

  if (Med.SourceTypeHint) {
    for (const auto &P : Med.SourceTypeHint->Parameters)
      Func.Params.push_back({P.Name, P.Type});
  } else
    for (size_t PI = 0; PI < Med.Params.size(); ++PI) {
      auto &MP = Med.Params[PI];
      HighParam HP;
      HP.Name = "arg" + std::to_string(PI);
      HP.RegOff = MP.RegOff;
      HP.MedIndex = MP.Id;
      if (PI < Med.TypedParams.size() &&
          (Med.SourceTypeHint ||
           ((TheArch == Arch::ARM || TheArch == Arch::AArch64) && Image &&
            Image->abiFormat() == BinaryFormat::COFF &&
            TRI.isCalleeSaveReg(MP.RegOff)))) {
        HP.Name = Med.TypedParams[PI].Name;
        HP.Type = Med.TypedParams[PI].Type;
      } else if (PI < Med.TypedParams.size() && Med.TypedParams[PI].Type &&
                 (Med.TypedParams[PI].Type->Kind == NdTypeKind::Ptr ||
                  Med.TypedParams[PI].Type->Kind == NdTypeKind::Float ||
                  (isPowerPC(TheArch) &&
                   Med.TypedParams[PI].Type->Kind == NdTypeKind::Vector))) {
        // Direct memory uses and exact forwarded call roles share the MedIR
        // parameter certificate with the LLVM backend.
        HP.Type = Med.TypedParams[PI].Type;
      } else if ((PtrParamRegOffs.count(MP.RegOff) &&
                  MP.RegOff != kNoParamReg &&
                  !TRI.isFrameOrLinkReg(MP.RegOff)) ||
                 PtrParamIds.count(MP.Id) ||
                 PtrParamIds.count(static_cast<int>(PI)))
        HP.Type = NdType::makePtr();
      else if (TheArch == Arch::X64 && Med.CC == CallingConv::Win64 &&
               MP.Id >= 0 && (MP.Size == 1 || MP.Size == 2) &&
               TRI.integerArgumentLayout(BinaryFormat::COFF)
                       .registerIndex(MP.RegOff) >= 0)
        // Win64 passes integer register arguments right-justified. Its C
        // ABI puts no sign/zero-extension obligation on the caller. Keep
        // the observed bits; signed operations interpret them at their use.
        HP.Type = NdType::makeInt(MP.Size, false);
      else
        // The code reads only part of a register it may extend itself, so the
        // C promises no more about the incoming value than an int.  A narrower
        // parameter is one AAPCS, Apple's arm64 ABI and Clang's SysV x86-64
        // have the caller extend, and its C would skip the code's own
        // extension.
        HP.Type = NdType::makeInt(
            MP.Size > 0 && MP.Size < TRI.CIntBytes ? TRI.CIntBytes : MP.Size);
      Func.Params.push_back(HP);
    }

  size_t MedOps = 0;
  for (const auto &Block : Med.Blocks)
    MedOps += Block.Ops.size();
  if (Med.Blocks.size() > limits::kMaxStructurableMedBlocks ||
      MedOps > limits::kMaxStructurableMedOps) {
    // Too large to structure: lower SSA operations block by block. Mutable
    // bodies use the separate explicit-storage lowering before this path.
    buildExpressions(Med);
    structureControlFlow(Func, Med);
    CaptureSwiftError();
    SeedMutableStackParamHomes();
    CaptureGuestInputs();
    if (EarlyExceptionRegions)
      structureExceptionRegions(Func, Med);
    Trace.high(Func, "structured");
    inferTypes(Func);
    eraseKeepingBranchEntries(
        Func.Body, enteredAddresses(Func), [](const HighStmt &S) {
          return S.Kind == StmtKind::Assign && S.Dst && S.Val &&
                 S.Dst->Kind == ExprKind::Var && S.Val->Kind == ExprKind::Var &&
                 S.Dst->Var == S.Val->Var;
        });
    ensureTrailingReturn(Func, Med);
    if (!EarlyExceptionRegions)
      structureExceptionRegions(Func, Med);
    attachSEHHandlerEntryCopies(Func, Med);
    // Keep value/effect cleanup independent of CFG structuring.
    simplifyAllExprs(Func.Body);
    zeroUndemandedUnknownBytes(Func, TargetArch);
    simplifyAllExprs(Func.Body);
    eliminateUnusedValues(Func);
    if (SymbolicSimplification) {
      Semantics.simplify(Func.Body, SemanticThreadLimit, runtimeEntries(Func));
      zeroUndemandedUnknownBytes(Func, TargetArch);
      simplifyAllExprs(Func.Body);
      eliminateUnusedValues(Func);
    }
    const auto Finish = std::chrono::steady_clock::now();
    reduceLateGotos(Func, RunDCE);
    nameRepeatedValues(Func);
    anchorDispatcherEntries(Func);
    finishRegistrationDisplay(Func, Med, TheArch);
    if (Startup.Exit)
      restoreWindowsStartupExit(Func, Startup);
    Trace.high(Func, "after-exceptions");
    ReportTiming(std::chrono::steady_clock::now(), Finish,
                 [&](SyncDiag &Message) {
                   Message << "flat=" << Milliseconds(Finish - TStart) << "ms ";
                 });
    return Func;
  }

  auto TExpr = std::chrono::steady_clock::now();
  buildExpressions(Med);
  auto TStruct = std::chrono::steady_clock::now();
  structureControlFlow(Func, Med);
  CaptureSwiftError();
  SeedMutableStackParamHomes();
  CaptureGuestInputs();
  if (EarlyExceptionRegions)
    structureExceptionRegions(Func, Med);
  Trace.high(Func, "structured");
  auto TSimp = std::chrono::steady_clock::now();
  simplifyControlFlow(Func, Med);
  Trace.high(Func, "simplified");
  auto TTypes = std::chrono::steady_clock::now();
  inferTypes(Func);
  auto TPost = std::chrono::steady_clock::now();

  eraseKeepingBranchEntries(
      Func.Body, enteredAddresses(Func), [](const HighStmt &S) {
        return S.Kind == StmtKind::Assign && S.Dst && S.Val &&
               S.Dst->Kind == ExprKind::Var && S.Val->Kind == ExprKind::Var &&
               S.Dst->Var == S.Val->Var;
      });

  stripPrologueEpilogue(Func);
  ensureTrailingReturn(Func, Med);

  auto TDceStart = std::chrono::steady_clock::now();
  Trace.high(Func, "before-dce");
  // Nest handler/filter bodies into try clauses before DCE.  Those blocks are
  // entered by the personality, so ordinary reachability would delete them
  // and leave empty __except/__catch arms.
  if (!EarlyExceptionRegions)
    structureExceptionRegions(Func, Med);
  attachSEHHandlerEntryCopies(Func, Med);
  auto TEh = std::chrono::steady_clock::now();
  RunDCE();
  auto TDead = std::chrono::steady_clock::now();
  // The exception dispatcher enters some addresses without a jump.
  const std::set<va_t> DispatcherEntries = dispatcherEntries();
  invertSkipGotos(Func, DispatcherEntries);
  Trace.high(Func, "after-dce");
  auto TInvert = std::chrono::steady_clock::now();
  foldStructuredContinuations(Func, &Med);
  coalesceBranchEntryStatements(Func);
  eliminateHighDeadPhiCopies(Func);
  reduceLateGotos(Func, RunDCE);
  // The last skip-goto inversion runs here rather than in the C emitter, so
  // that the flow check below sees the body that is printed.
  invertSkipGotos(Func, DispatcherEntries);
  elseArmsForFallthroughJumps(Func, DispatcherEntries);
  loopsForArmsJumpingBack(Func.Body, DispatcherEntries);
  loopsForNestedJumpsBack(Func.Body, DispatcherEntries);
  loopJumpsAsBreakAndContinue(Func.Body, DispatcherEntries);
  // Stripping the epilogue can leave a shared return without a statement
  // at the address where the unwinder resumes. Mark that entry before a
  // return-tail fold can substitute the fallthrough path's result.
  if (!DispatcherEntries.empty())
    anchorDispatcherEntries(Func);
  // Jumps to a return tail that structuring left become copies of it when
  // the tail prints short; earlier, such a jump may still become a break.
  duplicateSmallReturnTails(Func.Body, /*PrintedSize=*/true, DispatcherEntries);
  foldTempsInReturnTails(Func.Body, DispatcherEntries);
  foldDuplicateTerminalContinuations(Func, CurMed);
  mergeJumpsIntoNextIfArms(Func, DispatcherEntries);
  // Names merge last: every earlier pass may still move statements as if
  // each local had the definitions it had in SSA.
  coalesceHighPhiCopies(Func);
  // A read used once by the next statement moves into it, and a copy back
  // from a temporary joins its definition, once names merged.
  inlineAdjacentLoads(Func);
  foldCopiesIntoDefinitions(Func);
  // Width and signedness follow the merged names: one declaration, one type.
  narrowLocals(Func);
  chooseIntegerSignedness(Func);
  nameRepeatedValues(Func);
  // The passes since the last dead-code round fold and merge statements by
  // the jumps that enter them, so a landing pad can lose the statement its
  // label sits on.
  anchorDispatcherEntries(Func);
  recognizeVaStartForwarder(Func, TheArch);
  // What dead-code cleanup removed since the regions were placed can leave a
  // jump with nothing left to jump past.
  finishRegistrationDisplay(Func, Med, TheArch);
  if (Startup.Exit)
    restoreWindowsStartupExit(Func, Startup);
  // Structure the remaining explicit edges only after copy coalescing and
  // naming. The final flow oracle must see precisely the new control scopes.
  if (!Startup.Exit && DispatcherEntries.empty()) {
    // A late return or endless retry can cut the last falling edge.
    // Reuse the entry-aware cleanup: a jump into the following statements
    // still keeps its destination, including nested labels.
    auto CutsFallthrough = [&](const HighStmt &S) {
      return isEndlessLoop(S) ||
             (S.Kind == StmtKind::Return && &S != &Func.Body.back());
    };
    if (!Func.StructuredExceptionRegions &&
        !Func.UnstructuredExceptionRegions && !Func.HasUnresolvedSEHFrame &&
        Func.CxxContinuationTargets.empty() &&
        (!Func.ExceptionMetadata ||
         isPlainSourceUnwind(*Func.ExceptionMetadata)) &&
        llvm::any_of(Func.Body, CutsFallthrough) &&
        !gotoTargets(Func.Body).empty())
      removeUnreachableCode(Func.Body);
    recoverHighSourceRegions(Func, MovingBranchObserver);
  } else if (!Startup.Exit && Func.ExceptionMetadata &&
             Func.ExceptionMetadata->Itanium &&
             Func.ExceptionMetadata->Itanium->IsCallSiteAddressForm &&
             Func.ExceptionMetadata->Itanium->ParseStatus ==
                 ExceptionParseStatus::Complete) {
    shareLandingPadCopies(Func);
    recoverHighSourceRegions(Func, MovingBranchObserver, DispatcherEntries);
  }
  Trace.high(Func, "after-exceptions");
  auto TEnd = std::chrono::steady_clock::now();

  if (ReportTiming(TEnd, TDceStart, [&](SyncDiag &Message) {
        Message << "expr=" << Milliseconds(TStruct - TExpr)
                << "ms struct=" << Milliseconds(TSimp - TStruct)
                << "ms simp=" << Milliseconds(TTypes - TSimp)
                << "ms types=" << Milliseconds(TPost - TTypes)
                << "ms post=" << Milliseconds(TDceStart - TPost) << "ms ";
      }))
    syncWarning() << "m2h-dce: " << Med.Name
                  << " [eh=" << Milliseconds(TEh - TDceStart)
                  << "ms dead=" << Milliseconds(TDead - TEh)
                  << "ms invert=" << Milliseconds(TInvert - TDead)
                  << "ms fold=" << Milliseconds(TEnd - TInvert) << "ms]\n";

  LLVM_DEBUG(llvm::dbgs() << "MedIR -> HighIR: " << Func.Body.size()
                          << " statements for " << Func.Name << "\n");
  reportHighFlowOracle(Func, Med, "final");
  return Func;
}

} // namespace neverd
