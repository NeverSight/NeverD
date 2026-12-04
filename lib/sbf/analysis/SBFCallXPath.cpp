//===- SBFCallXPath.cpp - Path-conditional CALLX bounds ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFCallXPath.h"

#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSemantics.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd::sbf {

llvm::Expected<std::optional<size_t>>
proveCallXPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots) {
  RegisterState State{};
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
    // A path consists of consecutive instructions in this frame. It cannot
    // omit another guest's execution or assume a host call returns.
    if (It->Call != CallKind::None || It->Op == Operation::Exit)
      return llvm::createStringError("intermediate call or return at slot %zu",
                                     Slot);

    const size_t Next = Slots[Step + 1];
    const size_t Fallthrough = Slot + It->SlotWidth;
    bool Allowed = Next == Fallthrough;
    if (It->Op == Operation::Jump) {
      Allowed = It->BranchTarget == Next;
    } else if (It->Semantics.Terminator == TerminatorKind::ConditionalJump) {
      const auto &Left = State[It->Dst];
      const auto Right =
          It->Semantics.Source == OperandSourceKind::SourceRegister
              ? State[It->Src]
              : RegisterValue{
                    RegisterValue::Kind::Constant,
                    normalizeImmediate(It->Immediate, It->Semantics.Immediate)};
      if (Left.ValueKind == RegisterValue::Kind::Constant &&
          Right.ValueKind == RegisterValue::Kind::Constant)
        Allowed =
            evaluateBranchCondition(It->Op, It->Width, Left.Value, Right.Value)
                ? It->BranchTarget == Next
                : Next == Fallthrough;
      else
        Allowed |= It->BranchTarget == Next;
    }
    if (!Allowed)
      return llvm::createStringError(
          "inconsistent path successor after slot %zu", Slot);
    applyRegisterTransfer(*It, State, Program.ExecutableImage);
  }
  return llvm::createStringError("empty CALLX path");
}
} // namespace neverd::sbf
