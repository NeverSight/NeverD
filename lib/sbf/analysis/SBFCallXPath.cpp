//===- SBFCallXPath.cpp - Path-conditional CALLX bounds ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFCallXPath.h"

#include "neverd/sbf/SBFConstants.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSemantics.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <array>

namespace neverd::sbf {
namespace {

llvm::Expected<std::optional<size_t>>
replayPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots,
           MachineState &State, bool AcrossCalls,
           std::optional<size_t> AssumedCallbackStep) {
  if (AssumedCallbackStep &&
      (Slots.empty() || *AssumedCallbackStep >= Slots.size() - 1))
    return llvm::createStringError(
        "callback step must precede the final CALLX");
  struct Caller {
    size_t ReturnSlot;
    std::array<RegisterValue, kCalleeSavedRegisterCount + 1> Saved;
  };
  llvm::SmallVector<Caller, 4> Callers;
  auto ForgetFrame = [&] {
    const uint64_t Size = Program.Config.StackFrameSize;
    const auto Base = memoryAddress(State[kFramePointerRegister],
                                    -static_cast<int64_t>(Size));
    if (!Base || versionHasFeature(Program.Low.TheVersion,
                                   VersionFeature::ManualStackFrames)) {
      State.Scratch.clear();
      return;
    }
    State.Scratch.Memory.clear();
    State.Scratch.Values.invalidate(*Base, Size);
  };
  for (size_t Step = 0; Step < Slots.size(); ++Step) {
    const size_t Slot = Slots[Step];
    const auto &Instructions = Program.Med.Instructions;
    auto It = llvm::lower_bound(Instructions, Slot,
                                [](const MedInstruction &I, size_t Position) {
                                  return I.Slot < Position;
                                });
    if (It == Instructions.end() || It->Slot != Slot ||
        Program.Low.Instructions[Slot].isInvalid())
      return llvm::createStringError(
          "invalid instruction in CALLX path at step %zu", Step);
    const bool AssumeEntry = AssumedCallbackStep == Step;
    if (AssumeEntry &&
        (Slot == Slots.back() || It->Op != Operation::CallX ||
         It->Call != CallKind::Indirect ||
         State[It->CallRegister].ValueKind != RegisterValue::Kind::Unknown ||
         Slots[Step + 1] == Slot + It->SlotWidth))
      return llvm::createStringError(
          "expected a distinct unresolved guest CALLX at callback step %zu",
          Step);
    if (Step + 1 == Slots.size()) {
      if (It->Op != Operation::CallX)
        return llvm::createStringError(
            "CALLX path must end at a CALLX instruction");
      const auto &Value = State[It->CallRegister];
      if (Value.ValueKind != RegisterValue::Kind::Constant)
        return std::optional<size_t>{};
      return rawCallXTargetSlot(Value.Value, Program.Low.TextAddress,
                                Program.Low.Instructions.size());
    }
    if (!AcrossCalls &&
        (It->Call != CallKind::None || It->Op == Operation::Exit))
      return llvm::createStringError("intermediate call or return at slot %zu",
                                     Slot);

    const size_t Next = Slots[Step + 1];
    const size_t Fallthrough = Slot + It->SlotWidth;
    if (It->Op == Operation::Exit) {
      if (Callers.empty() || Callers.back().ReturnSlot != Next)
        return llvm::createStringError("unmatched return at slot %zu", Slot);
      ForgetFrame();
      llvm::copy(Callers.back().Saved,
                 State.Registers.begin() + kFirstCalleeSavedRegister);
      Callers.pop_back();
      continue;
    }
    if (It->Call != CallKind::None) {
      std::optional<size_t> Target = It->CallTarget;
      if (AssumeEntry) {
        // The next iteration validates the instruction boundary. Even on
        // this edge the callee register need not be an exact entry address.
        Target = Next;
      } else if (It->Op == Operation::CallX) {
        const auto &Callee = State[It->CallRegister];
        Target = Callee.ValueKind == RegisterValue::Kind::Constant
                     ? rawCallXTargetSlot(Callee.Value, Program.Low.TextAddress,
                                          Program.Low.Instructions.size())
                     : std::nullopt;
      }
      if (Next == Fallthrough) {
        if (Target == Fallthrough)
          return llvm::createStringError("ambiguous call edge at slot %zu",
                                         Slot);
        if (It->Call != CallKind::Internal && It->Call != CallKind::Indirect &&
            It->Call != CallKind::Syscall)
          return llvm::createStringError("unresolved call at slot %zu", Slot);
        // The contract supplies a normal return. The shared transfer applies
        // the appropriate clobbers and retains only certified scratch facts.
        applyTransfer(*It, State, Program.ExecutableImage,
                      ScratchLoadPolicy::ProvenValues);
      } else {
        if (!Target || Next != *Target ||
            (It->Call != CallKind::Internal && It->Call != CallKind::Indirect))
          return llvm::createStringError("unproven call edge at slot %zu",
                                         Slot);
        if (Callers.size() + 1 >= Program.Config.MaxCallDepth)
          return llvm::createStringError(
              "route exceeds the VM call depth at slot %zu", Slot);
        Caller &Frame = Callers.emplace_back();
        Frame.ReturnSlot = Fallthrough;
        std::copy(State.Registers.begin() + kFirstCalleeSavedRegister,
                  State.Registers.end(), Frame.Saved.begin());
        // Legacy dispatch may perform a host operation before guest entry.
        if (It->Dispatch == CallDispatchPolicy::LegacyRuntimeThenFunction &&
            Program.isSyscallRegistered(static_cast<uint32_t>(It->Immediate)))
          State = {};
        State.Registers[kReturnRegister] = {};
        pushAbstractFrame(State.Registers, Program);
        ForgetFrame();
      }
      continue;
    }
    bool Allowed = Next == Fallthrough;
    if (It->Op == Operation::Jump) {
      Allowed = It->BranchTarget == Next;
    } else if (It->Semantics.Terminator == TerminatorKind::ConditionalJump) {
      const auto &Left = State[It->Dst];
      const bool RegisterSource =
          It->Semantics.Source == OperandSourceKind::SourceRegister;
      const auto Right =
          RegisterSource
              ? State[It->Src]
              : RegisterValue{
                    RegisterValue::Kind::Constant,
                    normalizeImmediate(It->Immediate, It->Semantics.Immediate)};
      if (auto Reflexive = It->reflexiveComparisonResult())
        Allowed = *Reflexive ? It->BranchTarget == Next : Next == Fallthrough;
      else if (Left.ValueKind == RegisterValue::Kind::Constant &&
               Right.ValueKind == RegisterValue::Kind::Constant)
        Allowed =
            evaluateBranchCondition(It->Op, It->Width, Left.Value, Right.Value)
                ? It->BranchTarget == Next
                : Next == Fallthrough;
      else {
        Allowed |= It->BranchTarget == Next;
        // The slot sequence distinguishes the comparison outcomes only
        // when the two edges have different destinations. A 32-bit guard
        // cannot supply the high bits of a guest address.
        if (Allowed && It->Width == kDoubleWordBitWidth &&
            It->BranchTarget != Fallthrough &&
            ((It->Op == Operation::Eq && It->BranchTarget == Next) ||
             (It->Op == Operation::Ne && Next == Fallthrough))) {
          if (Left.ValueKind == RegisterValue::Kind::Unknown &&
              Right.ValueKind == RegisterValue::Kind::Constant)
            State.Registers[It->Dst] = Right;
          else if (RegisterSource &&
                   Right.ValueKind == RegisterValue::Kind::Unknown &&
                   Left.ValueKind == RegisterValue::Kind::Constant)
            State.Registers[It->Src] = Left;
        }
      }
    }
    if (!Allowed)
      return llvm::createStringError(
          "inconsistent path successor after slot %zu", Slot);
    if (AcrossCalls)
      applyTransfer(*It, State, Program.ExecutableImage,
                    ScratchLoadPolicy::ProvenValues);
    else
      applyRegisterTransfer(*It, State.Registers, Program.ExecutableImage);
  }
  return llvm::createStringError("empty CALLX path");
}
} // namespace

llvm::Expected<std::optional<size_t>>
proveCallXPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots) {
  MachineState State;
  return replayPath(Program, Slots, State, false, std::nullopt);
}

llvm::Expected<std::optional<size_t>>
proveCallXRoute(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots,
                const MachineState *Initial,
                std::optional<size_t> AssumedCallbackStep) {
  MachineState State;
  if (Initial)
    State = *Initial;
  const auto Limit =
      frameTranslationLimit(Program.Low.TheVersion, Program.Config);
  State.Scratch.Values.setFrameTranslationLimit(Limit);
  if (Limit &&
      State[kFramePointerRegister].ValueKind == RegisterValue::Kind::Unknown)
    State.Registers[kFramePointerRegister] =
        programEntryRegisterFacts(Program)[kFramePointerRegister];
  const ScopedRouteScratchCells Cells(kCallXRouteModeledScratchCells);
  return replayPath(Program, Slots, State, true, AssumedCallbackStep);
}
} // namespace neverd::sbf
