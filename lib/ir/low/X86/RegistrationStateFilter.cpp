//===- RegistrationStateFilter.cpp - Resumed SEH filter state -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "RegistrationStateSolver.h"

#include "neverd/ir/Limits.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/RegistrationScopeGraph.h"

#include <bit>
#include <utility>

namespace neverd::registration_state {

bool RegistrationStateSolver::deferCleanupSearch(
    const FrameState &Parent, int32_t From, int32_t SP,
    const SEHExceptionOrigin &Origin) {
  const int32_t Outside = registrationOutsideTryLevel(EH4);
  SEHFrameOutcomes Unwound;
  std::vector<RegistrationObjectExtent> Writes;
  if (!runSEHUnwind(Parent, From, uint32_t(Outside), Unwound, Writes, nullptr,
                    nullptr, nullptr, SP) ||
      Unwound.size() != 1 || !Unwound.contains(Outside) ||
      !charge(Conditional->EnclosingSearches->size() + 1))
    return false;
  Conditional->EnclosingSearches->insert(Origin);
  Conditional->NativeFramePrivate = false;
  return true;
}

bool RegistrationStateSolver::transferSelectedReadFault(
    const LowOp &Call, const Domain &State, const BlockFacts &Facts) {
  if (KnownCxx || !JumpRuntime || !JumpRuntime->PlainReadFault ||
      !State.Parent || State.Callback || State.Unknown || Facts.Invalid ||
      !State.Installed || State.Uninstalled || !State.JumpBindingsIntact ||
      State.Levels.size() != 1 || *State.Levels.begin() < 0 ||
      Chain.RealignedFrame || !Chain.TryLevelOffset ||
      !Function.hasCompleteLiftCoverage() || Call.Opcode != NdOp::CALL)
    return false;
  // Look for a null pointer and a live frame borrow in the initialized
  // outgoing words. The child proof authenticates the actual use of both.
  const auto SP = parentStackOffset(State);
  if (!SP)
    return false;
  bool HasNull = false, HasBorrow = false;
  constexpr auto Limit = limits::ir::
      kRegistrationConditionalCallHasConditionalCallFrameOffsetLimit;
  for (int64_t At = *SP;
       At + 4 <= std::min<int64_t>(0, int64_t(*SP) + Limit - 4); At += 4) {
    if (!charge(1) || !State.InitializedFrameBytes.count(int32_t(At)))
      break;
    const auto Word = State.Frame.load(int32_t(At), 4);
    HasNull |= Word == FrameValue::constant(0);
    HasBorrow |= Word.Offset && Word == FrameValue::frame(*Word.Offset);
    if (HasNull && HasBorrow)
      break;
  }
  if (!HasNull || !HasBorrow)
    return false;
  const auto Origin = JumpRuntime->PlainReadFault(
      Call, State.Frame, State.InitializedFrameBytes, WorkUsed);
  if (!Origin)
    return false;
  const auto From = *State.Levels.begin();
  FrameState Parent = State.Frame;
  Parent.store(*Chain.TryLevelOffset, 4, FrameValue::constant(uint32_t(From)));
  if (Conditional)
    return Conditional->EnclosingSearches && charge(Chain.Scopes.size() + 1) &&
           llvm::all_of(Chain.Scopes,
                        [](const auto &Scope) { return Scope.IsFinally; }) &&
           deferCleanupSearch(Parent, From, *SP, *Origin);
  SEHFrameOutcomes Continued;
  SEHHandlerOutcomes Selected;
  std::vector<RegistrationObjectExtent> Writes;
  if (!runSEHFilterSearch(Origin, Parent, &Writes, Continued, true, &Selected,
                          nullptr) ||
      !Continued.empty() || Selected.empty())
    return false;
  SEHHandlerOutcomes Ready;
  for (const auto &[Scope, Frames] : Selected)
    for (const auto &[Level, Frame] : Frames) {
      SEHFrameOutcomes Unwound;
      if (!runSEHUnwind(Frame, Level, Scope, Unwound, Writes) ||
          Unwound.empty())
        return false;
      for (auto &[After, Out] : Unwound) {
        if (After != int32_t(Scope) ||
            !mergeSEHFrameOutcome(Ready[Scope], std::move(Out)))
          return false;
      }
    }
  for (auto &[Scope, Frames] : Ready)
    for (auto &[Level, Frame] : Frames) {
      if (!charge(State.snapshotWork()))
        return false;
      Domain Source = State;
      Source.Frame = std::move(Frame);
      for (const auto &Write : Writes)
        invalidateJumpCaptures(Source, FrameValue::frame(Write.Begin),
                               uint16_t(Write.End - Write.Begin));
      const auto &Handler = Chain.Scopes[Scope];
      dispatch(Handler.HandlerVA, {Handler.EnclosingLevel}, Source, false,
               false, false);
    }
  return !Exhausted;
}

std::optional<FrameValue> RegistrationStateSolver::transferConditionalDispatch(
    size_t I, const Domain &Before, Domain &After, const LowOp &Op,
    const BlockFacts &Facts, const ConditionalCallResult *Invocation,
    std::optional<Domain> &CallException) {
  if (KnownCxx || After.Unknown || Facts.Invalid || !After.Parent ||
      After.Callback || !After.Installed || After.Uninstalled ||
      !After.JumpBindingsIntact || Chain.RealignedFrame ||
      (Conditional && !Invocation) || Chain.RegistrationOffset != -16 ||
      Chain.TryLevelOffset != -4 ||
      (EH4 && (!CompleteCookies || !cookiesReady(After.Frame))) ||
      !Function.hasCompleteLiftCoverage())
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
  const auto SP = parentStackOffset(After);
  if (!SP || After.Levels.empty() || *SP > *Chain.RegistrationOffset - 8)
    return std::nullopt;
  ConditionalCallResult Plain;
  if (!Conditional) {
    if (!JumpRuntime || !JumpRuntime->PlainRaise || CheckCalls ||
        After.Frame.CallbackEntry || *After.Levels.begin() < 0 ||
        After.Frame.Registers[x86reg::RBP / x86reg::GeneralRegStride] !=
            FrameValue::frame(0))
      return std::nullopt;
    const auto It = StackContracts.find({Op.Inputs[0].Offset, false});
    if (It == StackContracts.end() || It->second->ImportVeneer ||
        It->second->RequiredImports.size() != 1)
      return std::nullopt;
    const va_t Slot = It->second->RequiredImports.front();
    if (!charge(1 + std::bit_width(JumpRuntime->ImportSlots.size())) ||
        !JumpRuntime->ImportSlots.count(Slot) ||
        !JumpRuntime->PlainRaise(Op, Slot, After.Frame,
                                 After.InitializedFrameBytes, WorkUsed,
                                 Plain) ||
        !Plain.Dispatch || !Plain.Dispatch->Raise ||
        Plain.StackPopBytes != It->second->StackPopBytes)
      return std::nullopt;
    Invocation = &Plain;
  }
  if (!Invocation->Dispatch || !Invocation->StackPopBytes ||
      int64_t(*SP) + *Invocation->StackPopBytes >
          *Chain.RegistrationOffset - 8 ||
      !charge(After.snapshotWork()))
    return std::nullopt;
  const auto &Dispatch = *Invocation->Dispatch;
  if (Conditional && !After.Frame.ImportBindingsIntact &&
      (!Dispatch.Raise || !Dispatch.RaiseSlot || !JumpRuntime ||
       !charge(1 + std::bit_width(JumpRuntime->ImportSlots.size())) ||
       !JumpRuntime->ImportSlots.contains(Dispatch.RaiseSlot)))
    return std::nullopt;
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
  if (Dispatch.Raise)
    for (int32_t From : After.Levels) {
      if (!charge(After.Frame.cellCount() + 1))
        return std::nullopt;
      FrameState Parent = After.Frame;
      Parent.store(*Chain.TryLevelOffset, 4,
                   FrameValue::constant(uint32_t(From)));
      if (Conditional && Conditional->EnclosingSearches &&
          charge(Chain.Scopes.size() + 1) &&
          llvm::all_of(Chain.Scopes,
                       [](const auto &Scope) { return Scope.IsFinally; })) {
        // Search skips termination handlers. If an enclosing filter selects,
        // unwind this registration before the enclosing handler can run.
        // The debugger's independent ordinary resume still starts in Parent.
        if (!deferCleanupSearch(Parent, From, *SP, *Dispatch.Raise))
          return std::nullopt;
        continue;
      }
      SEHFrameOutcomes Continued;
      SEHHandlerOutcomes Selected;
      if (!runSEHFilterSearch(Dispatch.Raise, Parent, &Writes, Continued,
                              /*RequireResume=*/true, &Selected, nullptr))
        return std::nullopt;
      for (const auto &[Level, Frame] : Continued)
        if (Level != From || !Join(Frame))
          return std::nullopt;
      for (const auto &[Scope, Frames] : Selected)
        for (const auto &[Level, Frame] : Frames) {
          SEHFrameOutcomes Unwound;
          if (Level != From || !Join(Frame) ||
              !runSEHUnwind(Frame, Level, Scope, Unwound, Writes))
            return std::nullopt;
          for (const auto &[UnwoundLevel, UnwoundFrame] : Unwound)
            if (!Join(UnwoundFrame))
              return std::nullopt;
        }
    }
  // The callback cannot alter any suspended helper input or its private
  // stack. State changes, external searches and nonlocal exits need a richer
  // invocation proof; stack balance alone cannot retain these bindings.
  const int64_t ArgumentEnd = int64_t(*SP) + Dispatch.ArgumentEnd - 8;
  for (const auto &Write : Writes)
    if (!charge(1) || Write.Begin < ArgumentEnd ||
        !frameObjectIsDisjointFromAdministration(Write.Begin, Write.End))
      return std::nullopt;
  if (!Writes.empty() && !CallException) {
    if (!charge(Before.snapshotWork()))
      return std::nullopt;
    CallException = Before;
  }
  for (const auto &Write : Writes) {
    const auto Width = uint16_t(Write.End - Write.Begin);
    if (!charge(Effects.cellCount() + After.Frame.cellCount() +
                CallException->Frame.cellCount() + 1))
      return std::nullopt;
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
  return FrameValue::frame(int32_t(int64_t(*SP) + *Invocation->StackPopBytes));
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
