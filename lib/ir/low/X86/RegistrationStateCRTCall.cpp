//===- RegistrationStateCRTCall.cpp - Invocation-bound CRT output words ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Transfers authenticated CRT effects through PE32 registration states.

#include "RegistrationStateSolver.h"

#include "neverd/ir/RegistrationCRTControl.h"
#include "neverd/lift/X86/X86Regs.h"

#include <bit>

namespace neverd::registration_state {

void RegistrationStateSolver::collectCRTInitializer(const LowBlock &Block,
                                                    const LowOp &Call) {
  if (Call.NumInputs != 1 || !Call.Inputs[0].isConst() ||
      Call.Inputs[0].Size != 4 ||
      !charge(1 + std::bit_width(InitializerTargets.size())))
    return;
  const auto It = InitializerTargets.find(
      {Call.Inputs[0].Offset, Call.Opcode == NdOp::INDIR_CALL});
  if (It == InitializerTargets.end())
    return;
  const auto Binding =
      JumpRuntime->InitializerBindings(Block, Call, It->second, WorkUsed);
  if (!Binding || !charge(Binding->RequiredImports.size() + 1))
    return;
  // Discover even the last callback's imports before the first store can
  // invalidate one of them. The runtime may return after any callback.
  StackImportSlots.insert(Binding->RequiredImports.begin(),
                          Binding->RequiredImports.end());
  InitializerTables.emplace(&Call, Binding->Table);
}

bool RegistrationStateSolver::preservesCRTInitializerBindings(
    const Domain &State, const BlockFacts &Facts, const LowBlock &Block,
    const LowInstructionBoundary &Boundary, const LowOp &Call) {
  if (InitializerTables.empty() || !State.Frame.ImportBindingsIntact ||
      !charge(1 + std::bit_width(InitializerTables.size())))
    return false;
  const auto It = InitializerTables.find(&Call);
  if (It == InitializerTables.end())
    return false;
  const auto SP = privateCallerWordOffset(State, Facts, Boundary, Call,
                                          size_t(&Call - Block.Ops.data()));
  if (!SP || *SP > -8 ||
      !frameObjectIsDisjointFromAdministration(*SP, int64_t(*SP) + 8) ||
      !charge(State.Frame.memoryAccessWork(FrameValue::frame(*SP), 4) +
              State.Frame.memoryAccessWork(FrameValue::frame(*SP + 4), 4)))
    return false;
  return State.Frame.load(*SP, 4).ImageAddress == It->second.Begin &&
         State.Frame.load(*SP + 4, 4).ImageAddress == It->second.End;
}

std::optional<FrameValue> RegistrationStateSolver::standardStreamReturn(
    const Domain &State, const BlockFacts &Facts, const LowBlock &Block,
    const LowInstructionBoundary &Boundary, const LowOp &Call,
    const RegistrationCalleeStackContract &Stack) {
  if (KnownCxx || !State.Frame.ImportBindingsIntact ||
      !Call.Inputs[0].isConst() || !JumpRuntime ||
      !JumpRuntime->StandardStreamIndex)
    return std::nullopt;
  // The validated stack contract names either the IAT or its single veneer.
  const va_t Slot =
      Stack.Indirect ? Stack.Target : Stack.RequiredImports.front();
  const auto Index =
      JumpRuntime->StandardStreamIndex(Block, Call, Slot, WorkUsed);
  if (!Index || *Index >= 3)
    return std::nullopt;
  const auto SP = privateCallerWordOffset(State, Facts, Boundary, Call,
                                          size_t(&Call - Block.Ops.data()));
  if (!SP || !charge(State.Frame.memoryAccessWork(FrameValue::frame(*SP), 4)) ||
      State.Frame.load(*SP, 4) != FrameValue::constant(*Index))
    return std::nullopt;
  return FrameValue::standardStream(
      {static_cast<uint32_t>(Slot), static_cast<uint8_t>(*Index)});
}

std::optional<FrameValue> RegistrationStateSolver::transferControlFP(
    const Domain &Before, Domain &After, const LowOp &Op,
    const BlockFacts &Facts, std::optional<Domain> &CallException) {
  if (!JumpRuntime || !JumpRuntime->ControlFP || KnownCxx || EH4 ||
      After.Unknown || Facts.Invalid || !After.Parent || After.Callback ||
      !After.Installed || After.Uninstalled || !After.JumpBindingsIntact)
    return std::nullopt;
  const auto SP = After.Frame.Registers[x86reg::RSP / x86reg::GeneralRegStride];
  if (!SP.Offset || *SP.Offset > int64_t(*Chain.RegistrationOffset) - 20)
    return std::nullopt;
  const auto Output = After.Frame.load(*SP.Offset, 4);
  const auto Control = After.Frame.load(*SP.Offset + 4, 4);
  const auto Mask = After.Frame.load(*SP.Offset + 8, 4);
  const bool NullOutput = Output == FrameValue::constant(0);
  // Exception masks cannot invoke a parameter-error hook. Null-output calls
  // additionally admit a complete, valid PE32 precision setting. Keep its
  // actual scalar arguments in the native recipe and retain the FP effects.
  if (Control.MayBeFrame || Mask.MayBeFrame || !Mask.Constant ||
      ((*Mask.Constant & ~registration_crt::kControlFPExceptionMask) &&
       !(NullOutput && Control.Constant &&
         registration_crt::isX86ControlFPPrecisionSetting(*Control.Constant,
                                                          *Mask.Constant))) ||
      (!NullOutput &&
       (!Output.Offset || Output.ReturnPC || Output.CallbackAddress ||
        Output.EntryOffset || Output.SEHException ||
        *Output.Offset < int64_t(*SP.Offset) + 12 ||
        !frameObjectIsDisjointFromAdministration(*Output.Offset,
                                                 int64_t(*Output.Offset) + 4) ||
        *Output.Offset > -4)) ||
      !JumpRuntime->ControlFP(Op, WorkUsed) ||
      !charge(Before.Frame.cellCount() + After.Frame.cellCount() + 4))
    return std::nullopt;
  if (!CallException)
    CallException = Before;
  recordSEHRuntimeCall(After, Op, RegistrationSEHBoundCall::Kind::ControlFP,
                       Output.Offset);
  if (!NullOutput) {
    invalidateJumpCaptures(After, Output, 4);
    invalidateJumpCaptures(*CallException, Output, 4);
    After.Frame.store(*Output.Offset, 4, {});
    CallException->Frame.store(*Output.Offset, 4, {});
  }
  Result.HasBoundSEHCallees = true;
  // The original CALL remains in LowIR, including its floating-point state
  // effects. This returning memory fact is distinct from native admission.
  return SP;
}

} // namespace neverd::registration_state
