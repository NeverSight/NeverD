//===- RegistrationStateBoundCall.cpp - Original SEH helper transfers -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind original helper effects to one checked caller occurrence.

#include "RegistrationStateSolver.h"

#include "neverd/lift/X86/X86Regs.h"

namespace neverd::registration_state {

bool RegistrationStateSolver::checkEnclosingSEHSearch(
    const Domain &State, int32_t SP, BoundCalleeEffect &Effect) {
  if (Effect.EnclosingSearches.empty())
    return true;
  if (Effect.NativeCall || !Chain.TryLevelOffset || State.Levels.empty() ||
      *State.Levels.begin() < 0 || !Effect.JumpResumes.empty() ||
      !charge(State.snapshotWork() + Effect.Writes.size()))
    return false;
  FrameState Parent = State.Frame;
  // A child can write borrowed words before its raise and again during
  // unwind. Neither search nor the parent's cleanup may assume their values.
  for (const auto &Write : Effect.Writes)
    Parent.forgetCellValues(Write.Begin, uint32_t(Write.End - Write.Begin));
  std::vector<RegistrationObjectExtent> Writes;
  SEHHandlerOutcomes Ready;
  for (const auto &Origin : Effect.EnclosingSearches)
    for (int32_t From : State.Levels) {
      Parent.store(*Chain.TryLevelOffset, 4,
                   FrameValue::constant(uint32_t(From)));
      SEHFrameOutcomes Continued;
      SEHHandlerOutcomes Selected;
      if (!runSEHFilterSearch(Origin, Parent, &Writes, Continued, true,
                              &Selected, nullptr) ||
          !Continued.empty() || Selected.empty())
        return false;
      for (const auto &[Scope, Frames] : Selected)
        for (const auto &[Level, Frame] : Frames) {
          SEHFrameOutcomes Unwound;
          if (Level != From ||
              !runSEHUnwind(Frame, Level, Scope, Unwound, Writes) ||
              Unwound.size() != 1 || !Unwound.contains(int32_t(Scope)))
            return false;
          if (!Effect.HasOrdinaryReturn &&
              !mergeSEHFrameOutcome(Ready[Scope],
                                    std::move(Unwound.begin()->second)))
            return false;
        }
    }
  // The selected caller can write its own local temporaries. A write into
  // the suspended argument area or the child's borrows requires their order
  // to be replayed across frames, including on the intervening cleanup.
  const auto &Args = Effect.SourceOnlyArguments;
  const int64_t End = int64_t(SP) + int64_t(Args.size()) * 4;
  for (const auto &Write : Writes) {
    if (!charge(Args.size() + 1) || Write.Begin < End || Write.End > 0 ||
        !frameObjectIsDisjointFromAdministration(Write.Begin, Write.End))
      return false;
    for (const auto &Arg : Args)
      if (Arg.ArgumentKind == RegistrationSEHBoundArgument::Kind::Object &&
          Write.Begin < int64_t(Arg.Offset) + 4 && Arg.Offset < Write.End)
        return false;
  }
  Effect.Writes.insert(Effect.Writes.end(), Writes.begin(), Writes.end());
  for (auto &[Scope, Frames] : Ready)
    for (auto &[Level, Frame] : Frames) {
      if (!charge(State.snapshotWork()))
        return false;
      Domain Source = State;
      Source.Frame = std::move(Frame);
      for (const auto &Write : Effect.Writes)
        invalidateJumpCaptures(Source, FrameValue::frame(Write.Begin),
                               uint16_t(Write.End - Write.Begin));
      const auto &Row = Chain.Scopes[Scope];
      dispatch(Row.HandlerVA, {Row.EnclosingLevel}, Source, false, false,
               false);
    }
  return !Exhausted;
}

bool RegistrationStateSolver::transferBoundSEHCallee(
    size_t I, const Domain &Before, Domain &After, const LowOp &Op,
    BlockFacts &Facts, std::optional<FrameValue> &CallSP,
    std::optional<Domain> &CallException,
    std::optional<FrameValue> &CallResult) {
  const auto &Block = Function.Blocks[I];
  if (!CallSP && BoundCallees && !KnownCxx && !After.Unknown &&
      !Facts.Invalid && After.Parent && !After.Callback &&
      After.JumpBindingsIntact && !After.Frame.CallbackEntry &&
      After.Installed && !After.Uninstalled &&
      (!EH4 || (CompleteCookies && cookiesReady(After.Frame))) &&
      After.Frame.Registers[x86reg::RBP / x86reg::GeneralRegStride].Offset ==
          0 &&
      Chain.RegistrationOffset == -16 && Chain.TryLevelOffset == -4 &&
      !Chain.RealignedFrame && Function.hasCompleteLiftCoverage() &&
      Op.Opcode == NdOp::CALL &&
      !FinallyTargets.count(Op.NumInputs && Op.Inputs[0].isConst()
                                ? Op.Inputs[0].Offset
                                : InvalidVA))
    if (const auto Source = Boundaries.find(Op.Addr);
        Op.Seq >= 0 && Source != Boundaries.end() &&
        Source->second.first == Block.Id &&
        Source->second.second.Control == LowInstructionControl::Call &&
        Op.NumInputs == 1 && Op.Inputs[0].isConst() && Op.Inputs[0].Size == 4 &&
        Source->second.second.Immediate == Op.Inputs[0].Offset &&
        size_t(&Op - Block.Ops.data()) >= Source->second.second.FirstOp &&
        size_t(&Op - Block.Ops.data()) - Source->second.second.FirstOp <
            Source->second.second.OpCount)
      if (auto Effect =
              (*BoundCallees)(Op, After.Frame, WorkUsed, After.JumpCaptures)) {
        const auto SP = parentStackOffset(After);
        if (SP && int64_t(*SP) + Effect->StackPopBytes <= INT32_MAX) {
          // A conditional helper proves its borrowed accesses in caller
          // coordinates. The caller owns the registration and cookie layout;
          // no borrowed object may expose those cells, including partial
          // overlaps or an address argument that the helper never dereferences.
          auto PrivateObject = [&](int64_t Begin, int64_t End) {
            return charge(1) && Begin >= *SP && End <= 0 &&
                   End - Begin <= UINT16_MAX &&
                   frameObjectIsDisjointFromAdministration(Begin, End);
          };
          auto PrivateExtent = [&](const RegistrationObjectExtent &Extent) {
            return PrivateObject(Extent.Begin, Extent.End);
          };
          if (!llvm::all_of(Effect->Reads, PrivateExtent) ||
              !llvm::all_of(Effect->Writes, PrivateExtent))
            return true;
          const auto &Arguments = Effect->NativeCall
                                      ? Effect->NativeCall->Arguments
                                      : Effect->SourceOnlyArguments;
          for (const auto &Argument : Arguments)
            if (Argument.ArgumentKind ==
                    RegistrationSEHBoundArgument::Kind::Object &&
                !PrivateObject(Argument.Offset, int64_t(Argument.Offset) + 4))
              return true;
          if (!checkEnclosingSEHSearch(After, *SP, *Effect))
            return true;
          Result.HasBoundSEHCallees = true;
          if (Effect->NativeCall) {
            const auto [It, New] = BoundCalls.emplace(
                std::make_pair(Op.Addr, Op.Seq), *Effect->NativeCall);
            if (!New) {
              // The same physical call can have several source invocations.
              // Different ordinary values lose the constant-return fact, not
              // an otherwise identical private argument/frame contract.
              if (It->second.ConstantReturn !=
                  Effect->NativeCall->ConstantReturn)
                It->second.ConstantReturn.reset();
              Effect->NativeCall->ConstantReturn = It->second.ConstantReturn;
              if (It->second != *Effect->NativeCall)
                Result.SEHBoundCallsComplete = false;
            }
          } else
            Result.SEHBoundCallsComplete = false;
          CallSP =
              FrameValue::frame(int32_t(int64_t(*SP) + Effect->StackPopBytes));
          if (Effect->HasOrdinaryReturn && hasX86ScalarCallOutput(Op))
            CallResult = Effect->ReturnValue;
          if (!Effect->Writes.empty()) {
            if (!charge(Before.Frame.cellCount() + 1))
              return false;
            if (!CallException)
              CallException = Before;
          }
          for (const auto &Write : Effect->Writes) {
            const auto Width = uint16_t(Write.End - Write.Begin);
            invalidateJumpCaptures(After, FrameValue::frame(Write.Begin),
                                   Width);
            After.Frame.store(Write.Begin, Width, {});
            // A fault can dispatch the caller after a partial helper effect.
            // Do not lend pre-call object contents to its filters.
            CallException->Frame.store(Write.Begin, Width, {});
            invalidateJumpCaptures(*CallException,
                                   FrameValue::frame(Write.Begin), Width);
          }
          const auto ApplyWords =
              [&](FrameState &Frame, const std::map<int32_t, uint32_t> &Words) {
                for (const auto &[Offset, Word] : Words) {
                  if (!charge(Frame.memoryAccessWork(FrameValue::frame(Offset),
                                                     4, true)))
                    return false;
                  Frame.store(Offset, 4, FrameValue::constant(Word));
                }
                return true;
              };
          for (const auto &Resume : Effect->JumpResumes) {
            const auto Capture =
                llvm::find_if(After.JumpCaptures, [&](const auto &Item) {
                  return Item.second.Call == Resume.CaptureCall;
                });
            if (!After.JumpBindingsIntact ||
                Capture == After.JumpCaptures.end() ||
                !hasSEHJumpCapture(After.Frame, Capture->second)) {
              Facts.Invalid = After.Unknown = true;
              After.Levels.clear();
              Result.SEHJumpResumptionsComplete = false;
              break;
            }
            // Each child invocation enters the caller's unwind with its own
            // borrowed writes. A normal return and a fault use separate edges.
            for (const auto &[Invocation, Words] : Resume.ObjectWords) {
              std::optional<Domain> WithWords;
              if (!Words.empty()) {
                if (!charge(After.snapshotWork()))
                  return false;
                WithWords.emplace(After);
                if (!ApplyWords(WithWords->Frame, Words))
                  return false;
              }
              BlockFacts ResumeFacts = Facts;
              resumeJumpCapture(WithWords ? *WithWords : After, ResumeFacts, Op,
                                Capture->second, Resume.Value,
                                Op.Inputs[0].Offset, Resume.Address);
              if (ResumeFacts.Invalid) {
                Facts.Invalid = After.Unknown = true;
                After.Levels.clear();
                break;
              }
            }
            if (Facts.Invalid)
              break;
          }
          if (Effect->HasOrdinaryReturn && !Facts.Invalid &&
              !ApplyWords(After.Frame, Effect->NormalReturnWords))
            return false;
          if (!Effect->HasOrdinaryReturn &&
              (!Effect->JumpResumes.empty() ||
               !Effect->EnclosingSearches.empty()))
            Facts.InvocationAtExit = true;
        }
      }
  return true;
}

} // namespace neverd::registration_state
