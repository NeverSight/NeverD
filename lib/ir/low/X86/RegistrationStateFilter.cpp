//===- RegistrationStateFilter.cpp - Resumed SEH filter state -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "RegistrationStateSolver.h"

#include "neverd/lift/X86/X86Regs.h"

#include <utility>

namespace neverd::registration_state {

bool RegistrationStateSolver::canReplayParentDispatch(
    const Domain &State, const BlockFacts &Facts) const {
  return !KnownCxx && !State.Unknown && !Facts.Invalid && State.Parent &&
         !State.Callback && State.Installed && !State.Uninstalled &&
         State.JumpBindingsIntact && !Chain.RealignedFrame &&
         Chain.RegistrationOffset == -16 && Chain.TryLevelOffset == -4 &&
         (!EH4 || (CompleteCookies && cookiesReady(State.Frame))) &&
         Function.hasCompleteLiftCoverage();
}

std::optional<FrameValue> RegistrationStateSolver::transferConditionalDispatch(
    size_t I, const Domain &Before, Domain &After, const LowOp &Op,
    const BlockFacts &Facts, const ConditionalCallResult *Invocation,
    std::optional<Domain> &CallException) {
  if (!canReplayParentDispatch(After, Facts) ||
      (Invocation && !After.Frame.ImportBindingsIntact))
    return std::nullopt;
  // This ordinary helper returns into the current instruction stream. Unlike
  // a finally invocation, its CALL need not terminate the LowIR block.
  const auto &Block = Function.Blocks[I];
  const auto Source = Boundaries.find(Op.Addr);
  if (Source == Boundaries.end() || Source->second.first != Block.Id ||
      Op.Opcode != NdOp::CALL || Op.NumInputs != 1 || !Op.Inputs[0].isConst() ||
      Op.Inputs[0].Size != 4 || Op.Seq < 0)
    return std::nullopt;
  const auto &Insn = Source->second.second;
  if (Insn.Size != 5 || Insn.FirstOp != size_t(&Op - Block.Ops.data()) ||
      Insn.OpCount != 1 || Insn.Mode != InstructionMode::Default ||
      Insn.TargetMode != LowInstructionTargetMode::Preserve ||
      Insn.Control != LowInstructionControl::Call ||
      Insn.ControlFlags != LowInstructionControlFlag::Call ||
      Insn.Immediate != Op.Inputs[0].Offset)
    return std::nullopt;
  ConditionalCallResult ParentInvocation;
  if (!Invocation) {
    const auto It = StackContracts.find({Op.Inputs[0].Offset, false});
    // The returning-stack index identifies a candidate, including its only
    // import dependency. Bind the live argument to this CALL before replay.
    if (Conditional || !JumpRuntime || !JumpRuntime->RaiseWrapper ||
        It == StackContracts.end() || !It->second->StackPopRequiresCallerWord ||
        It->second->StackPopBytes || It->second->RequiredImports.size() != 1 ||
        !hasLiveStackImports(After, *It->second) ||
        !hasReadableCallerWord(After, Facts, Insn, Op,
                               size_t(&Op - Block.Ops.data())) ||
        !JumpRuntime->RaiseWrapper(Op, It->second->RequiredImports.front(),
                                   After.Frame, After.InitializedFrameBytes,
                                   ParentInvocation, WorkUsed) ||
        ParentInvocation.StackPopBytes != 0 || !ParentInvocation.Dispatch ||
        !ParentInvocation.Dispatch->Raise ||
        ParentInvocation.Dispatch->RaiseImport !=
            It->second->RequiredImports.front() ||
        ParentInvocation.Dispatch->ArgumentEnd != 12)
      return std::nullopt;
    Invocation = &ParentInvocation;
  }
  const auto SP = parentStackOffset(After);
  if (!Invocation->Dispatch || !Invocation->StackPopBytes || !SP ||
      int64_t(*SP) + *Invocation->StackPopBytes >
          *Chain.RegistrationOffset - 8 ||
      !applyClosedDispatchEffects(
          Before, After, Invocation->Dispatch->Raise,
          int64_t(*SP) + Invocation->Dispatch->ArgumentEnd - 8, CallException))
    return std::nullopt;
  return FrameValue::frame(int32_t(int64_t(*SP) + *Invocation->StackPopBytes));
}

bool RegistrationStateSolver::preservesParentRaiseBindings(
    const Domain &Before, Domain &After, const LowOp &Raise,
    const BlockFacts &Facts, int32_t SP, std::optional<Domain> &CallException) {
  if (Conditional || !After.Frame.ImportBindingsIntact ||
      !canReplayParentDispatch(After, Facts) || After.Levels.empty() ||
      *After.Levels.begin() < 0 ||
      !charge(After.Frame.memoryAccessWork(FrameValue::frame(SP), 8, false) +
              1))
    return false;
  // The caller has already authenticated the physical RaiseException call,
  // its private four-word argument area and the empty argument array.
  const auto Code = After.Frame.load(SP, 4).Constant;
  if (!Code || After.Frame.load(SP + 4, 4).Constant != 0)
    return false;
  return applyClosedDispatchEffects(
      Before, After, SEHExceptionOrigin{Raise.Addr, Raise.Seq, *Code},
      int64_t(SP) + 16, CallException);
}

bool RegistrationStateSolver::applyClosedDispatchEffects(
    const Domain &Before, Domain &After,
    std::optional<SEHExceptionOrigin> Origin, int64_t ArgumentEnd,
    std::optional<Domain> &CallException) {
  if (After.Levels.empty() || !charge(After.snapshotWork()))
    return false;
  FrameState Effects = After.Frame;
  std::vector<RegistrationObjectExtent> Writes;
  auto Join = [&](const FrameState &Frame) {
    if (!charge(Effects.cellCount() + Frame.cellCount() +
                Effects.OtherRegisterBytes.size() +
                Frame.OtherRegisterBytes.size() + 10))
      return false;
    Effects.merge(Frame);
    return true;
  };
  if (Origin)
    for (int32_t From : After.Levels) {
      if (!charge(After.Frame.cellCount() + 1))
        return false;
      FrameState Parent = After.Frame;
      Parent.store(*Chain.TryLevelOffset, 4,
                   FrameValue::constant(uint32_t(From)));
      SEHFrameOutcomes Continued;
      SEHHandlerOutcomes Selected;
      if (!runSEHFilterSearch(Origin, Parent, &Writes, Continued,
                              /*RequireResume=*/true, &Selected, nullptr))
        return false;
      for (const auto &[Level, Frame] : Continued)
        if (Level != From || !Join(Frame))
          return false;
      for (const auto &[Scope, Frames] : Selected)
        for (const auto &[Level, Frame] : Frames) {
          SEHFrameOutcomes Unwound;
          if (Level != From || !Join(Frame) ||
              !runSEHUnwind(Frame, Level, Scope, Unwound, Writes))
            return false;
          for (const auto &[UnwoundLevel, UnwoundFrame] : Unwound)
            if (!Join(UnwoundFrame))
              return false;
        }
    }
  // The callback cannot alter any suspended helper input or its private
  // stack. State changes, external searches and nonlocal exits need a richer
  // invocation proof; stack balance alone cannot retain these bindings.
  for (const auto &Write : Writes)
    if (!charge(1) || Write.Begin < ArgumentEnd ||
        !frameObjectIsDisjointFromAdministration(Write.Begin, Write.End))
      return false;
  if (!Writes.empty() && !CallException) {
    if (!charge(Before.snapshotWork()))
      return false;
    CallException = Before;
  }
  for (const auto &Write : Writes) {
    const auto Width = uint16_t(Write.End - Write.Begin);
    if (!charge(Effects.cellCount() + After.Frame.cellCount() +
                CallException->Frame.cellCount() + 1))
      return false;
    // These are may-writes. Retain frame provenance from every checked exit
    // while discarding scalar values, including effects before selection.
    const auto Value = join(Effects.load(Write.Begin, Width), {});
    After.Frame.store(Write.Begin, Width, Value);
    CallException->Frame.store(
        Write.Begin, Width,
        join(Value, join(CallException->Frame.load(Write.Begin, Width), {})));
    invalidateJumpCaptures(After, FrameValue::frame(Write.Begin), Width);
    invalidateJumpCaptures(*CallException, FrameValue::frame(Write.Begin),
                           Width);
  }
  if (!Conditional)
    HasSourceOnlyCallEffects = true;
  return true;
}

bool RegistrationStateSolver::applySEHContinueFilters(Domain &State,
                                                      const LowOp &Raise,
                                                      const BlockFacts &Facts) {
  const auto &SP =
      State.Frame.Registers[x86reg::RSP / x86reg::GeneralRegStride];
  const bool ParentRaise = SP.Offset.has_value();
  FrameValue Flags;
  if (ParentRaise && *SP.Offset <= INT32_MAX - 4)
    Flags = State.Frame.load(*SP.Offset + 4, 4);
  else if (SP.CallbackAddress && SP.CallbackAddress->Offset <= INT32_MAX - 4)
    Flags = State.Frame.loadCallback(SP.CallbackAddress->Offset + 4, 4);
  if (Flags.Constant != 0 || State.Levels.empty())
    return false;

  SEHFrameOutcomes Continued;
  SEHHandlerOutcomes Selected;
  SEHUnwindJump Jump{State.JumpCaptures, {}};
  std::vector<RegistrationObjectExtent> Writes;
  for (int32_t Level : State.Levels) {
    if (!validLevel(Level) ||
        !charge(State.Frame.cellCount() +
                State.Frame.OtherRegisterBytes.size() + 10))
      return false;
    FrameState Frame = State.Frame;
    Frame.store(*Chain.TryLevelOffset, 4,
                FrameValue::constant(uint32_t(Level)));
    if (!runSEHFilterSearch(
            Raise, Frame,
            ParentRaise && !State.JumpCaptures.empty() ? &Writes : nullptr,
            Continued, /*RequireResume=*/false, &Selected,
            ParentRaise ? nullptr : &Jump))
      return false;
  }
  for (const auto &Write : Writes)
    invalidateJumpCaptures(State, FrameValue::frame(Write.Begin),
                           uint16_t(Write.End - Write.Begin));

  // A selected filter can activate a new cleanup before handler entry. Seed
  // its exceptional roots with that actual frame even though the suspended
  // invocation never continues. Handler entry itself has a separate owner.
  for (const auto &[Scope, Frames] : Selected)
    for (const auto &[Level, Frame] : Frames) {
      if (!charge(State.snapshotWork() + Frame.cellCount() + 10))
        return false;
      Domain Search = State;
      Search.Levels = {Level};
      Search.Frame = Frame;
      queueSEHScopes(Search, Facts.Invalid);
    }

  // Selection and nonlocal jumps retire the suspended invocation. Keeping
  // its existing overapproximation cannot supply a returning frame; source
  // callback occurrences and nonlocal unwind independently close those exits.
  if (Continued.empty())
    return true;

  // Publish the checked returning effects only after every local search.
  // A callback can activate a scope which no ordinary parent block entered.
  // Its exceptional roots need the actual returned frame, before joining
  // different filter-written levels for subsequent ordinary instructions.
  std::optional<FrameState> Joined;
  if (ParentRaise) {
    // A prior handler may resume the parent before this registration is
    // searched. Its returning path joins the checked local filter effects.
    if (!charge(State.snapshotWork()))
      return false;
    Joined = State.Frame;
  } else
    State.Levels.clear();
  for (const auto &[Level, Frame] : Continued) {
    if (!charge(Frame.cellCount() + Frame.OtherRegisterBytes.size() +
                State.catchCellCount() + State.sehCallerCellCount() + 10))
      return false;
    Domain Resumed = State;
    Resumed.Levels = {Level};
    Resumed.Frame = Frame;
    queueSEHScopes(Resumed, Facts.Invalid);
    State.Levels.insert(Level);
    if (!Joined)
      Joined = Frame;
    else
      Joined->merge(Frame);
  }
  if (!Joined)
    return false;
  State.Frame = std::move(*Joined);
  return !Exhausted;
}

} // namespace neverd::registration_state
