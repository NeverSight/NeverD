//===- RegistrationRoots.cpp - x86 SSA runtime definitions ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "RegistrationRoots.h"

#include "neverd/Limits.h"
#include "neverd/ir/RegistrationDisplay.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X86RegistrationCallback.h"
#include "neverd/ir/med/X86/X86RegistrationFrame.h"
#include "neverd/ir/med/X86/X86RegistrationSEHCall.h"
#include "neverd/ir/med/X86/X86RegistrationSEHRegisters.h"

#include "llvm/ADT/STLExtras.h"

#include <set>
#include <tuple>

namespace neverd::x86_registration {

bool hasNoReturnCallEffect(const LowFunc &Low, const LowBlock &Block,
                           size_t OpIndex,
                           const LowInstructionBoundary &Boundary) {
  if (!Low.RegistrationStates || OpIndex >= Block.Ops.size() ||
      Boundary.Control != LowInstructionControl::Call ||
      hasLowInstructionControlFlag(Boundary.ControlFlags,
                                   LowInstructionControlFlag::Conditional) ||
      !Boundary.Size || Boundary.Address < Block.StartAddr ||
      Boundary.Address >= Block.EndAddr ||
      Boundary.Size > Block.EndAddr - Boundary.Address ||
      Boundary.FirstOp > OpIndex ||
      Boundary.OpCount > Block.Ops.size() - Boundary.FirstOp ||
      OpIndex - Boundary.FirstOp >= Boundary.OpCount)
    return false;
  const auto &Op = Block.Ops[OpIndex];
  if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 || Op.Seq < 0 ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 4 ||
      Boundary.Address != Op.Addr || Boundary.Immediate != Op.Inputs[0].Offset)
    return false;
  const auto *Effect = Low.RegistrationStates->callFrameEffect(Op.Addr, Op.Seq);
  return Effect && Effect->DoesNotReturn &&
         Effect->Target == Op.Inputs[0].Offset &&
         Effect->EndAddress == Boundary.Address + Boundary.Size;
}

RegistrationRoots::RegistrationRoots(const LowFunc &Low, Arch Architecture,
                                     BinaryFormat Format)
    : Low(Low) {
  if (Architecture != Arch::X86 || !Low.ExceptionMetadata ||
      Low.ExceptionMetadata->ParseStatus != ExceptionParseStatus::Complete)
    return;
  const auto &EH = *Low.ExceptionMetadata;
  HasSEHFrame = EH.Encoding == ExceptionEncoding::X86ScopeTableEH3 ||
                EH.Encoding == ExceptionEncoding::X86ScopeTableEH4;
  HasCxxFrame = Format == BinaryFormat::COFF &&
                EH.Encoding == ExceptionEncoding::X86CxxFuncInfo && EH.Cxx &&
                EH.Cxx->hasValidStateGraph() &&
                (EH.Personality == ExceptionPersonality::CxxFrameHandler3 ||
                 EH.Personality == ExceptionPersonality::CxxFrameHandlerX86);
  if (Format != BinaryFormat::COFF || !hasFrame() || !EH.Registration)
    return;
  const auto &Chain = *EH.Registration;
  const auto *State =
      Low.RegistrationStates ? &*Low.RegistrationStates : nullptr;
  Direct =
      !Chain.RealignedFrame &&
      (HasCxxFrame
           ? (Chain.RegistrationOffset == -12 && Chain.TryLevelOffset == -4) ||
                 cxxRegistrationFrameCoordinate(EH, State).has_value()
           : (Chain.RegistrationOffset == -16 && Chain.TryLevelOffset == -4) ||
                 (State && State->Display && State->Display->FrameFromEntry));
  Realigned = HasCxxFrame && Low.Entry == EH.CodeRange.Begin &&
              realignedRegistrationFrameCoordinate(EH, State).has_value();
  // A handler prints in this frame, whatever stack the runtime runs it on: an
  // `__except` body on the frame's own, a filter and a `__finally` body one
  // call below it.  The return address that call pushes is no word of the
  // frame, whose lowest one a filter may write.
  if (Direct && HasSEHFrame && State && State->Display &&
      State->Display->StackFromEntry) {
    const int32_t Stack = *State->Display->StackFromEntry;
    const auto Enter = [&](va_t Root, bool Called) {
      if (Root)
        RestoredStacks.emplace(
            Root, std::make_pair(va_t(0), Stack + (Called ? 0 : 4)));
    };
    for (const auto &Scope : Chain.Scopes) {
      Enter(Scope.HandlerVA, Scope.IsFinally);
      Enter(Scope.FilterVA, true);
    }
  }
  if (HasSEHFrame && State && State->Display && State->Display->FrameFromEntry)
    for (const auto &Scope : Chain.Scopes)
      if (Scope.FilterVA)
        FilterFrames.emplace(
            Scope.FilterVA,
            static_cast<int32_t>(registration_display::runtimeFramePointer(
                *State->Display, Chain)));
  if (!(Direct || Realigned) || !HasCxxFrame || !State)
    return;
  // The decompile view reads a direct frame's continuations from its catches'
  // own code; they resume where the runtime puts them as proved ones do.
  const auto *Resumes =
      State->CxxContinuationsComplete ? &State->CxxContinuations
      : Low.AnalysisOnly && Direct    ? &State->AnalysisCxxContinuations
                                      : nullptr;
  if (!Resumes || Resumes->size() > limits::kMaxRegistrationEHRecords)
    return;
  for (const auto &Resume : *Resumes) {
    const bool Valid =
        EH.ownsCode(Resume.TargetVA) &&
        (Resume.SavedCallbackVA ? EH.ownsCode(Resume.SavedCallbackVA) &&
                                      Resume.SavedStackOffset <= 0
                                : Resume.SavedStackOffset <=
                                      int64_t(*Chain.RegistrationOffset) - 4);
    const auto Coordinate =
        std::make_pair(Resume.SavedCallbackVA, Resume.SavedStackOffset);
    auto [It, New] = RestoredStacks.emplace(Resume.TargetVA, Coordinate);
    if (!Valid || (!New && It->second != Coordinate))
      It->second.reset();
  }
}

void RegistrationRoots::disconnectNoReturnFallthroughs(MedFunc &Func) const {
  if (Direct && HasSEHFrame) {
    disconnectAdjacentSEHCalls(Func);
    return;
  }
  if (!(Direct || Realigned) || !HasCxxFrame || !Low.RegistrationStates ||
      !Low.RegistrationStates->Complete ||
      !Low.RegistrationStates->CallFrameEffectsComplete ||
      !Low.RegistrationStates->RegistrationLifetimeComplete)
    return;
  for (auto &Block : Func.Blocks) {
    if (Block.Id < 0 || size_t(Block.Id) >= Low.Blocks.size())
      continue;
    const auto &Source = Low.Blocks[Block.Id];
    if (Source.StartAddr != Block.StartAddr || Source.EndAddr != Block.EndAddr)
      continue;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const auto &Op = Block.Ops[I];
      if (Op.Opcode != NdOp::CALL || !Op.DoesNotReturn || Op.NumInputs != 1 ||
          !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 4)
        continue;
      const auto Boundary =
          llvm::find_if(Source.InstructionBoundaries,
                        [&](const auto &B) { return B.Address == Op.Addr; });
      const auto SourceOp = llvm::find_if(Source.Ops, [&](const auto &LowOp) {
        return LowOp.Addr == Op.Addr && LowOp.Seq == Op.OriginSeq;
      });
      if (Boundary == Source.InstructionBoundaries.end() ||
          SourceOp == Source.Ops.end() ||
          !hasNoReturnCallEffect(Low, Source, SourceOp - Source.Ops.begin(),
                                 *Boundary) ||
          SourceOp->Inputs[0].Offset != Op.Inputs[0].ConstVal ||
          llvm::any_of(Block.Succs, [&](int Succ) {
            return Succ < 0 || size_t(Succ) >= Func.Blocks.size();
          }))
        continue;
      for (int Succ : Block.Succs)
        std::erase(Func.Blocks[Succ].Preds, Block.Id);
      Block.Succs.clear();
      // CFG decoding can retain instructions after a source-proved terminal
      // call, for example LLVM's jump to an unreachable normal destination.
      // They cannot define SSA values or ordinary successors. Keep the source
      // interval, exceptional edges and independently rooted resume blocks.
      Block.Ops.resize(I + 1);
      break;
    }
  }
  removeUnreachedBlocks(Func);
}

std::optional<bool> RegistrationRoots::sehEntry(const MedBlock &Block) const {
  if (!HasSEHFrame || !Direct || !Low.ExceptionMetadata ||
      Low.Entry != Low.ExceptionMetadata->CodeRange.Begin ||
      Block.StartAddr == Low.Entry || !Block.Preds.empty() ||
      Low.OrdinaryModuleAnalysisRoots.count(Block.StartAddr))
    return std::nullopt;
  const auto &EH = *Low.ExceptionMetadata;
  const auto &Chain = *EH.Registration;
  if (!EH.ownsCode(Block.StartAddr) || !EH.ownsCode(Chain.ChainInstallVA) ||
      Chain.Scopes.size() > limits::kMaxRegistrationEHRecords ||
      !((EH.Encoding == ExceptionEncoding::X86ScopeTableEH3 &&
         EH.Personality == ExceptionPersonality::ExceptHandler3) ||
        (EH.Encoding == ExceptionEncoding::X86ScopeTableEH4 &&
         EH.Personality == ExceptionPersonality::ExceptHandler4)))
    return std::nullopt;
  std::optional<bool> Callback;
  for (const auto &Scope : Chain.Scopes) {
    const bool Filter = !Scope.IsFinally && Scope.FilterVA == Block.StartAddr;
    const bool Handler = Scope.HandlerVA == Block.StartAddr;
    if (!Filter && !Handler)
      continue;
    const bool IsCallback = Filter || Scope.IsFinally;
    if (Callback && *Callback != IsCallback)
      return std::nullopt;
    Callback = IsCallback;
  }
  return Callback;
}

bool RegistrationRoots::isCxxHandler(const MedBlock &Block) const {
  return HasCxxFrame && Block.StartAddr != Low.Entry &&
         !Low.OrdinaryModuleAnalysisRoots.count(Block.StartAddr) &&
         (llvm::any_of(Block.ExceptionalPreds,
                       [](const ExceptionalEdge &Edge) {
                         return Edge.Kind == ExceptionalEdgeKind::CxxCatch ||
                                Edge.Kind == ExceptionalEdgeKind::CxxCleanup;
                       }) ||
          isCxxCatchEntry(Block));
}

bool RegistrationRoots::isCxxCatchEntry(const MedBlock &Block) const {
  if (!Low.AnalysisOnly || !Direct || !Block.Preds.empty() ||
      Low.Entry != Low.ExceptionMetadata->CodeRange.Begin)
    return false;
  const auto &EH = *Low.ExceptionMetadata;
  if (!EH.ownsCode(Block.StartAddr) ||
      EH.Cxx->TryBlocks.size() > limits::kMaxRegistrationEHRecords)
    return false;
  for (const auto &Try : EH.Cxx->TryBlocks)
    for (const auto &Catch : Try.Handlers)
      if (Catch.HandlerVA == Block.StartAddr)
        return true;
  return false;
}

std::optional<std::pair<va_t, int32_t>>
RegistrationRoots::restoredStack(const MedBlock &Block) const {
  if (Block.StartAddr == Low.Entry || !Block.Preds.empty() ||
      Low.OrdinaryModuleAnalysisRoots.count(Block.StartAddr))
    return std::nullopt;
  const auto It = RestoredStacks.find(Block.StartAddr);
  return It == RestoredStacks.end() ? std::nullopt : It->second;
}

void RegistrationRoots::initialize(
    MedOp &Op, const MedBlock &Block, bool RuntimeRoot, bool Callback,
    std::optional<std::pair<va_t, int32_t>> RestoredSP) const {
  const auto &Value = Op.Output;
  if (!(Direct || Realigned) || !RuntimeRoot || Value.Kind != MedVar::Reg ||
      Value.Size != 4)
    return;
  const auto &TRI = getTargetRegInfo(Arch::X86);
  const auto *Display =
      Low.RegistrationStates && Low.RegistrationStates->Display
          ? &*Low.RegistrationStates->Display
          : nullptr;
  if (Value.RegOff == TRI.FramePointer && Display && Display->FrameFromEntry) {
    Op.RegistrationRoot = MedOp::RegistrationRootKind::DisplayFramePointer;
    const auto Filter = FilterFrames.find(Block.StartAddr);
    Op.RegistrationStackOffset = Filter == FilterFrames.end()
                                     ? *Display->FrameFromEntry
                                     : Filter->second;
  } else if (Value.RegOff == TRI.FramePointer) {
    Op.RegistrationRoot =
        Realigned ? MedOp::RegistrationRootKind::RealignedFramePointer
                  : MedOp::RegistrationRootKind::EstablishedFramePointer;
    if (HasCxxFrame &&
        Low.ExceptionMetadata->Registration->cxxRuntimeFrameOffset().value_or(
            0))
      Op.RegistrationRoot = MedOp::RegistrationRootKind::DisplacedFramePointer;
  } else if (Value.RegOff == TRI.StackPointer && RestoredSP) {
    Op.RegistrationRoot =
        RestoredSP->first
            ? MedOp::RegistrationRootKind::RestoredCallbackStackPointer
        : Realigned ? MedOp::RegistrationRootKind::RealignedRestoredStackPointer
                    : MedOp::RegistrationRootKind::RestoredStackPointer;
    Op.RegistrationStackOffset = RestoredSP->second;
  } else if (Value.RegOff == TRI.StackPointer && Callback)
    Op.RegistrationRoot = MedOp::RegistrationRootKind::CallbackStackPointer;
}

void discardUnusedNestedFinallyStackRoots(MedFunc &Function) {
  size_t Remaining = limits::kMaxRegistrationEHStateWork;
  const auto Charge = [&](size_t Count) {
    if (Count > Remaining)
      return false;
    Remaining -= Count;
    return true;
  };
  const auto &States = Function.RegistrationStates;
  if (!States || !States->Complete || !States->CallbackStatesComplete ||
      !States->SEHInvocationExitsComplete ||
      !States->SEHJumpResumptionsComplete ||
      !Charge(States->SEHInvocationExits.size()) ||
      !Charge(States->SEHJumpResumptions.size()) ||
      (llvm::none_of(States->SEHInvocationExits,
                     [](const auto &Exit) { return Exit.CallVA; }) &&
       llvm::none_of(States->SEHJumpResumptions,
                     [](const auto &Resume) { return Resume.OrdinaryCall; })))
    return;
  const auto Returning = getRegistrationSEHReturns(Function);
  const auto Nonlocal = getRegistrationSEHNonlocalCalls(Function);
  if (!Returning || !Nonlocal ||
      (Returning->ReturningCalls.empty() && Nonlocal->empty()))
    return;
  const auto Owners = registrationSEHCallbackOwners(Function);
  if (!Owners || Owners->empty())
    return;

  using Value = std::pair<int, int>;
  std::map<va_t, MedOp *> Roots;
  std::set<Value> StackReads;
  std::set<va_t> NestedCalls, OtherCalls;
  const auto ReadStack = [&](const MedVar &V) {
    if (V.Kind == MedVar::Reg && V.RegOff == x86reg::RSP)
      StackReads.emplace(V.Id, V.SSAVer);
  };
  for (auto &Block : Function.Blocks) {
    if (!Charge(1) || !Charge(Block.Phis.size()) || !Charge(Block.Ops.size()))
      return;
    const auto Owner = Owners->find(Block.Id);
    for (const auto &Phi : Block.Phis) {
      if (!Charge(Phi.Args.size()))
        return;
      if (Phi.ExceptionalEntry)
        ReadStack(*Phi.ExceptionalEntry);
      for (const auto &[Pred, V] : Phi.Args)
        ReadStack(V);
    }
    for (auto &Op : Block.Ops) {
      if (Op.NumInputs > Op.Inputs.size() || !Charge(Op.NumInputs))
        return;
      for (unsigned I = 0; I != Op.NumInputs; ++I)
        ReadStack(Op.Inputs[I]);
      if (Owner == Owners->end())
        continue;
      const va_t Entry = Owner->second.first;
      if (Op.RegistrationRoot ==
          MedOp::RegistrationRootKind::CallbackStackPointer) {
        if (!hasValidRegistrationRootShape(Op) || Op.Output.SSAVer <= 0 ||
            Entry != Block.StartAddr || Op.Addr != Entry ||
            !Roots.emplace(Entry, &Op).second)
          return;
      }
      if (Op.Opcode == NdOp::CALL) {
        const auto Identity = std::make_tuple(Block.Id, Op.Addr, Op.OriginSeq);
        if (Returning->ReturningCalls.count(Identity) ||
            Nonlocal->count(Identity))
          NestedCalls.insert(Entry);
        else
          OtherCalls.insert(Entry);
      } else if (Op.Opcode == NdOp::INDIR_CALL ||
                 (Op.Opcode == NdOp::INTRINSIC &&
                  !hasValidSEHRegisterShape(Op)))
        OtherCalls.insert(Entry);
    }
  }
  if (!Charge(Function.CallInfos.size()) ||
      !Charge(Function.CallClobbers.size()) ||
      !Charge(Function.Params.size()) ||
      !Charge(Function.StructReturnCandidates.size()))
    return;
  for (const auto &Call : Function.CallInfos) {
    if (!Charge(Call.Args.size()))
      return;
    for (const auto &Arg : Call.Args)
      ReadStack(Arg);
  }
  for (const auto &Clobber : Function.CallClobbers)
    if (Clobber.PreservedPrefixSize)
      ReadStack(Clobber.PreservedInput);
  for (const auto &V : Function.Params)
    ReadStack(V);
  for (const auto &Candidate : Function.StructReturnCandidates) {
    if (!Charge(Candidate.Fields.size()))
      return;
    for (const auto &Field : Candidate.Fields)
      ReadStack(Field);
  }
  for (const auto &[Entry, Op] : Roots)
    if (NestedCalls.count(Entry) && !OtherCalls.count(Entry) &&
        !StackReads.count({Op->Output.Id, Op->Output.SSAVer})) {
      // Each nested invocation receives its own private stack. Keep the
      // operation index stable for the ABI and source occurrence tables.
      Op->Dead = true;
      Op->RegistrationRoot = MedOp::RegistrationRootKind::None;
    }
}

} // namespace neverd::x86_registration
