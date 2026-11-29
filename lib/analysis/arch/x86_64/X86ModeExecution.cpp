//===- X86ModeExecution.cpp - Continuous x86 machine execution -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Full-width state ownership and terminal routing of non-64-bit events.
//===----------------------------------------------------------------------===//

#include "neverd/analysis/arch/x86_64/X86ModeExecution.h"

#include "X64EncluEncoding.h"
#include "X86ModeStartup.h"
#include "X86ModeState.h"
#include "X86ModeSystemInstruction.h"
#include "X86SgxExecution.h"
#include "X86SmmExecution.h"

#include "neverd/analysis/arch/x86_64/X86InterruptRouter.h"

#include "llvm/Support/Errc.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <utility>

namespace neverd::analysis {
using namespace translate;
using detail::modeRegisters;

namespace detail {
struct X86ModeContinuation {
  X86ModeState Expected;
  X86PagingState Controls;
  X86PagingFeatures Features;
  X86ModeExecutionOptions Options;
  X86ModeInstruction Instruction;
  X86LegacyExecutionState Low;
  analysis::X64PagedInstructionContinuation WideInstruction;
  std::optional<X64ContinuationEventV1> Event;
  std::optional<X64PagedEventContinuation> WideEvent;
  std::optional<detail::X86RsmProgress> PendingRSM;
  std::optional<detail::X86SgxInstructionProgress> PendingSGX;
  std::shared_ptr<const X86SgxMemory> EnclaveBank;
  uint64_t EnclaveGeneration = 0;
  bool AttemptConsumed = false;
  bool PendingSystemFetch = false;
  // A bitmap check and the original instruction share one charged attempt.
  std::optional<bool> IBTAttemptReported;
  X86InterruptRouter *PendingRouter = nullptr;
  uint32_t PendingAPICID = 0;
  bool SoftwareINT = false;
  bool CompletionReported = false;
  bool AcceptanceReported = false;

  bool eventPending() const { return Event || WideEvent || Low.PendingEvent; }
  bool instructionPending() const {
    return PendingSystemFetch || WideInstruction || PendingRSM || PendingSGX ||
           x86LegacyInstructionPending(Low);
  }
};
} // namespace detail

namespace {
llvm::Error invalid(const char *Message) {
  return llvm::createStringError(llvm::errc::invalid_argument, Message);
}

llvm::Error routeCMCI(X86ModeInterrupts &Inputs) {
  if (!Inputs.LocalVectorCMCI)
    return invalid(
        "CMCI notification requires a local APIC CMCI vector-table binding");
  const uint32_t LVT = *Inputs.LocalVectorCMCI;
  constexpr uint32_t Masked = 1u << 16;
  if (LVT & ~(Masked | 0x7ffu))
    return invalid("CMCI LVT contains unsupported interrupt-controller state");
  switch ((LVT >> 8) & 7) {
  case 0:
    if (!(LVT & Masked) &&
        Inputs.APIC.receiveFixedInterrupt(uint8_t(LVT), false, true) ==
            X86LocalApicArrival::RejectedVector)
      return invalid("fixed CMCI delivery requires a legal APIC vector");
    break;
  case 2:
    Inputs.SMIPending |= !(LVT & Masked);
    break;
  case 4:
    Inputs.NMIPending |= !(LVT & Masked);
    break;
  default:
    return invalid("CMCI LVT requires fixed, SMI or NMI delivery");
  }
  return llvm::Error::success();
}

std::optional<bool> systemLockPrefix(llvm::ArrayRef<uint8_t> Bytes,
                                     llvm::ArrayRef<uint8_t> Opcode,
                                     bool Long64) {
  if (Bytes.size() < Opcode.size() || Bytes.size() > 15 ||
      Bytes.take_back(Opcode.size()) != Opcode)
    return {};
  bool Lock = false;
  for (auto B : Bytes.drop_back(Opcode.size())) {
    if (Long64 && (B & 0xf0) == 0x40)
      continue;
    switch (B) {
    case 0xf0:
      Lock = true;
      break;
    case 0xf2:
    case 0xf3:
      Lock = false;
      break;
    case 0x26:
    case 0x2e:
    case 0x36:
    case 0x3e:
    case 0x64:
    case 0x65:
    case 0x66:
    case 0x67:
      break;
    default:
      return {};
    }
  }
  return Lock;
}

void reportReceipts(detail::X86ModeContinuation &P, X86ModeExecutionResult &R) {
  if (P.IBTAttemptReported) {
    R.InstructionAttempted = !*P.IBTAttemptReported;
    P.IBTAttemptReported = true;
    P.AttemptConsumed = true;
  }
  if (R.InstructionCompleted) {
    R.InstructionCompleted = !P.CompletionReported;
    P.CompletionReported = true;
  }
  if (R.EventAccepted) {
    R.EventAccepted = !P.AcceptanceReported;
    P.AcceptanceReported = true;
  }
}

void retain(X86ModeState &S, const X86PagedMemory &M,
            std::shared_ptr<detail::X86ModeContinuation> P) {
  if (!P->eventPending() && !P->instructionPending()) {
    S.Pending.reset();
    return;
  }
  P->Expected = S;
  P->Expected.Pending.reset();
  P->Controls = M.controls();
  P->Features = M.features();
  P->EnclaveBank = M.sgxBank();
  P->EnclaveGeneration = P->EnclaveBank ? P->EnclaveBank->generation() : 0;
  S.Pending = std::move(P);
}

void mergeEvent(X86ModeExecutionResult &R,
                const X86LegacyExecutionResult &Event) {
  const bool Attempted = R.InstructionAttempted;
  const bool Completed = R.InstructionCompleted;
  const bool CR2Written = R.CR2Written, CSWritten = R.CSWritten,
             SSWritten = R.SSWritten;
  const auto DataSegmentsWritten = R.DataSegmentsWritten;
  const bool TaskStateWritten = R.TaskStateWritten;
  const auto SegmentWritten = R.SegmentWritten;
  const auto DebugAddressWritten = R.DebugAddressWritten;
  auto Effects = std::move(R.SelfModifications);
  const auto Exception = R.Exception;
  static_cast<X86LegacyExecutionResult &>(R) = Event;
  R.InstructionAttempted = Attempted;
  R.InstructionCompleted = Completed || Event.SoftwareCompleted;
  R.CR2Written |= CR2Written;
  R.CSWritten |= CSWritten;
  R.SSWritten |= SSWritten;
  R.DataSegmentsWritten |= DataSegmentsWritten;
  R.TaskStateWritten |= TaskStateWritten;
  if (SegmentWritten)
    R.SegmentWritten = SegmentWritten;
  if (DebugAddressWritten)
    R.DebugAddressWritten = DebugAddressWritten;
  if (!R.Exception)
    R.Exception = Exception;
  R.SelfModifications.insert(R.SelfModifications.begin(), Effects.begin(),
                             Effects.end());
}

void mergeEvent(X86ModeExecutionResult &R, const X64PagedEventResult &Event) {
  R.EventAccepted = Event.InputAccepted;
  R.SoftwareCompleted = Event.SoftwareCompleted;
  R.InstructionCompleted |= Event.SoftwareCompleted;
  R.DeliveredVector = Event.DeliveredVector;
  R.DeliveryAttempts = Event.DeliveryAttempts;
  R.BackingFault = Event.BackingFault;
  if (Event.LastException)
    R.Exception = Event.LastException;
  switch (Event.Status) {
  case X64PagedEventStatus::Delivered:
    R.Status = X86LegacyExecutionStatus::EventDelivered;
    break;
  case X64PagedEventStatus::Deferred:
    R.Status = X86LegacyExecutionStatus::EventDeferred;
    break;
  case X64PagedEventStatus::InvalidState:
    R.Status = X86LegacyExecutionStatus::ModeUnavailable;
    break;
  case X64PagedEventStatus::BackingFault:
    R.Status = X86LegacyExecutionStatus::BackingFault;
    break;
  case X64PagedEventStatus::Shutdown:
    R.Status = X86LegacyExecutionStatus::Shutdown;
    break;
  case X64PagedEventStatus::BudgetExhausted:
    R.Status = X86LegacyExecutionStatus::EventBudgetExhausted;
    break;
  }
}

llvm::Error admit(const X86ModeState &S, const X86ModeExecutionOptions &O,
                  const X86PagedMemory &M) {
  const auto &R = modeRegisters(S);
  const auto &V = S.Core.Core;
  const auto &Controls = V.Core.Core.Core;
  if (M.sgxMemory() && M.sgxMemory()->active() &&
      !M.sgxMemory()->hasRunningThread())
    return invalid(
        "mixed-mode enclave execution requires a complete running thread");
  if (S.XFD && !S.XFD->valid())
    return invalid("XFD state includes a component without CPUID.D support");
  if (V.NMIBlocked > 1 || Controls.CR8 > 15 || Controls.Reserved ||
      Controls.ReservedTail || V.Core.Core.Reserved || V.Core.Reserved ||
      V.GDTR.Reserved || V.GDTR.ReservedTail || V.IDTR.Reserved ||
      V.IDTR.ReservedTail || S.Core.Reserved ||
      S.Core.SysenterCS > UINT32_MAX ||
      std::any_of(std::begin(V.Reserved), std::end(V.Reserved),
                  [](uint8_t Byte) { return Byte != 0; }))
    return invalid("mixed-mode execution requires valid complete CPU metadata");
  if (!O.Undefined || !O.MXCSRMask || O.Long.Debug || O.Legacy.Non64Mode ||
      !O.Legacy.Segments.FullLimitChoice ||
      (O.PagingAddressBits != 48 && O.PagingAddressBits != 57) ||
      (S.Core.Core.Core.Core.Core.MXCSR & ~O.MXCSRMask))
    return invalid(
        "mixed-mode execution requires full CPU and undefined-value bindings");
  if (O.Legacy.FastSystem == X86LegacyFastSystemProfile::IntelSEP) {
    const auto ValidMSR = [&](uint64_t Address) {
      return M.features().LongMode
                 ? llvm::isIntN(M.features().LA57 ? 57 : 48, int64_t(Address))
                 : Address <= UINT32_MAX;
    };
    if (!ValidMSR(S.Core.SysenterEIP) || !ValidMSR(S.Core.SysenterESP) ||
        ((M.controls().CR4 & (1u << 23)) &&
         (!M.sgxMemory() || !M.sgxMemory()->cet())))
      return invalid("Intel SEP requires valid SYSENTER MSRs and a binding for "
                     "enabled CET");
  }
  const bool VM86 = R.RFlags & 0x20000;
  if (S.RetainedRealCS &&
      (!(M.controls().CR0 & 1) || VM86 || (V.Core.CS.Attributes & 0x2000)))
    return invalid("pre-PE code cache requires protected non-64-bit execution");
  if (S.SMM && O.Legacy.ControlRegisters &&
      (O.Legacy.ControlRegisters->OtherCR4Features &
       ~kX86LegacyOtherCR4FeatureMask))
    return invalid("SMM requires paging feature bits at their paging owner");
  if ((VM86 && ((M.controls().EFER & 0x400) ||
                O.Legacy.Virtual8086 != X86LegacyVM86Profile::IntelVME)) ||
      (R.RFlags & ~uint64_t(0x3f7fd7)) || !(R.RFlags & 2) ||
      bool(S.Debug) != bool(O.Legacy.Debug) ||
      (S.Debug &&
       (*O.Legacy.Debug != O.Long.DebugProfile ||
        !x86InstructionDebugValid(S.Debug->DR6, S.Debug->DR7, S.Debug->DebugCTL,
                                  O.Long.DebugProfile, M.controls().CR4,
                                  S.Debug->PendingData))))
    return invalid(
        "mixed-mode execution requires protected flags and one debug bank");
  if ((S.STIBlocked && !(R.RFlags & 0x200)) ||
      (S.Halted && (VM86 ||
                    ((M.controls().CR0 & 1) && !S.RetainedRealCS &&
                     (V.Core.CS.Selector & 3)) ||
                    S.STIBlocked || S.SSBlocked)))
    return invalid("mixed-mode halt/shadow state is inconsistent");
  if (!x86DescriptorCanonicalityValid(O.Long.EventDescriptorCanonicality))
    return invalid("invalid event descriptor canonicality profile");
  if (!O.Legacy.EventDelivery.MaxAttempts || !O.Long.EventDelivery.MaxAttempts)
    return invalid("mixed-mode event owners require positive work budgets");
  return llvm::Error::success();
}

// This is a terminal handoff: no low view is published after the wide owner
// has installed a handler or retained a partly completed frame.
void deliver(X86ModeState &S, X86PagedMemory &M, detail::X86ModeContinuation &P,
             X86ModeExecutionResult &R) {
  const auto &O = P.Options;
  if (M.controls().EFER & 0x400) {
    auto Got =
        P.WideEvent
            ? resumeX64PagedEvent(S.Core.Core, M, *P.WideEvent, O.MXCSRMask,
                                  S.Debug ? &*S.Debug : nullptr,
                                  O.Long.DebugProfile, O.Long.EventDelivery)
            : deliverX64PagedEvent(S.Core.Core, M, *P.Event, O.MXCSRMask,
                                   S.Debug ? &*S.Debug : nullptr,
                                   O.Long.DebugProfile, O.Long.EventDelivery,
                                   O.Long.EventDescriptorCanonicality);
    if (!Got) {
      R.OwnerError = llvm::toString(Got.takeError());
      R.Status = X86LegacyExecutionStatus::ModeUnavailable;
      return;
    }
    mergeEvent(R, *Got);
    const bool Invalid = Got->Status == X64PagedEventStatus::InvalidState;
    if (Invalid)
      R.OwnerError = "IA-32e event owner refused the committed state";
    if (Got->InputAccepted || P.WideEvent) {
      S.STIBlocked = S.SSBlocked = S.Halted = false;
    }
    P.WideEvent = std::move(Got->Continuation);
    if (!Invalid && !P.WideEvent)
      P.Event.reset();
  } else {
    const bool Continuing = P.Low.PendingEvent.has_value();
    auto EventOptions = O.Legacy;
    EventOptions.Non64Mode.reset();
    auto Got =
        P.Low.PendingEvent
            ? resumeX86LegacyEvent(P.Low, M, EventOptions)
            : deliverX86LegacyEvent(
                  P.Low, M,
                  {uint32_t(P.Event->SavedPC), uint32_t(P.Event->ErrorCode),
                   uint32_t(P.Event->FaultAddress), P.Event->Vector,
                   P.Event->Kind, P.SoftwareINT},
                  EventOptions, S.Debug ? &S.Debug->DR : nullptr);
    if (!Got) {
      R.OwnerError = llvm::toString(Got.takeError());
      R.Status = X86LegacyExecutionStatus::ModeUnavailable;
      // Legacy entry can retain architectural CR2/NMI and journal effects even
      // when a subsequent owner refuses. Preserve its view and progress.
      if (P.Low.PendingEvent) {
        R.EventAccepted = true;
        R.CR2Written |= P.Low.PendingEvent->CR2Written;
        R.CSWritten |= P.Low.PendingEvent->CSWritten;
        R.SSWritten |= P.Low.PendingEvent->SSWritten;
        R.DataSegmentsWritten |= P.Low.PendingEvent->DataSegmentsWritten;
        R.TaskStateWritten |= P.Low.PendingEvent->TaskStateWritten;
        detail::publishNon64(S, P.Low, R);
      }
      return;
    }
    if (Got->EventAccepted || Continuing)
      detail::publishNon64(S, P.Low, *Got);
    mergeEvent(R, *Got);
    if (!P.Low.PendingEvent)
      P.Event.reset();
  }
  if (R.Status == X86LegacyExecutionStatus::Shutdown)
    S.Shutdown = true;
}
} // namespace

llvm::Expected<X86PagedMemory &>
X86ModeExecution::memoryFor(const X86ModeState &S) const {
  if (S.SMM && S.SMM->Active) {
    if (!SMRAM || SMRAM == &NormalMemory ||
        SMRAM->features() != NormalMemory.features())
      return invalid("active SMM requires its separate matching SMRAM bank");
    return *SMRAM;
  }
  return NormalMemory;
}

llvm::Expected<X86ModeExecutionResult>
X86ModeExecution::systemManagementInterrupt(X86ModeState &S) {
  if (S.Startup && S.Startup->WaitingForSIPI) {
    X86ModeExecutionResult R;
    R.Status = X86LegacyExecutionStatus::EventDeferred;
    return R;
  }
  if (!S.SMM || !SMRAM || SMRAM == &NormalMemory ||
      NormalMemory.features() != SMRAM->features())
    return invalid(
        "software SMI requires a bound SMM state and separate matching SMRAM");
  if (S.Pending || S.Shutdown)
    return invalid("software SMI requires a live instruction boundary");
  if (S.SMM->Active) {
    X86ModeExecutionResult R;
    R.Status = X86LegacyExecutionStatus::EventDeferred;
    return R;
  }
  if (auto Error = admit(S, Options, NormalMemory))
    return std::move(Error);
  return detail::enterX86Smm(S, NormalMemory, *SMRAM, Options);
}

llvm::Expected<X86ExecutionMode>
X86ModeExecution::mode(const X86ModeState &S) const {
  auto Active = memoryFor(S);
  if (!Active)
    return Active.takeError();
  auto &Memory = *Active;
  const auto &C = Memory.controls();
  if (auto Error = validateX86PagingState(Memory.features(), C))
    return std::move(Error);
  const auto &CS = S.Core.Core.Core.CS;
  const bool VM86 = modeRegisters(S).RFlags & 0x20000;
  if (!(C.CR0 & 1) && !VM86 && !(CS.Attributes & 0x2000) &&
      modeRegisters(S).PC <= UINT32_MAX)
    return CS.Attributes & 0x4000 ? X86ExecutionMode::Real32
                                  : X86ExecutionMode::Real16;
  if (!(C.CR0 & 1) || (VM86 && (C.EFER & 0x400)) ||
      ((CS.Attributes & 0x2000) &&
       (!(C.EFER & 0x400) || (CS.Attributes & 0x4000))))
    return invalid("mixed-mode dispatch requires protected or IA-32e state");
  if ((C.EFER & 0x400) && (CS.Attributes & 0x2000))
    return X86ExecutionMode::Long64;
  if (modeRegisters(S).PC > UINT32_MAX)
    return invalid(
        "non-64-bit execution requires a representable instruction offset");
  if (VM86)
    return X86ExecutionMode::Virtual8086;
  if (C.EFER & 0x400)
    return CS.Attributes & 0x4000 ? X86ExecutionMode::Compatibility32
                                  : X86ExecutionMode::Compatibility16;
  return CS.Attributes & 0x4000 ? X86ExecutionMode::Protected32
                                : X86ExecutionMode::Protected16;
}

llvm::Expected<X86ModeExecutionResult>
X86ModeExecution::step(X86ModeState &S, const X86ModeInstruction *I,
                       const X86InterruptEndpoint *Endpoint) {
  auto Active = memoryFor(S);
  if (!Active)
    return Active.takeError();
  auto &Memory = *Active;
  std::shared_ptr<detail::X86ModeContinuation> P;
  if (S.Pending) {
    P = std::make_shared<detail::X86ModeContinuation>(*S.Pending);
  } else {
    if (!I)
      return invalid("mixed-mode instruction binding is missing");
    if (auto Error = admit(S, Options, Memory))
      return std::move(Error);
    P = std::make_shared<detail::X86ModeContinuation>();
    P->Options = Options;
    P->Instruction = *I;
    P->Low = detail::projectNon64(S, !(Memory.controls().CR0 & 1));
  }
  X86ModeExecutionResult R;
  if (P->eventPending()) {
    deliver(S, Memory, *P, R);
    reportReceipts(*P, R);
    retain(S, Memory, std::move(P));
    return R;
  }
  const auto &Binding = P->Instruction;
  const auto &O = P->Options;
  auto Mode = P->Low.PendingTask
                  ? llvm::Expected<X86ExecutionMode>(Binding.Mode)
                  : mode(S);
  if (!Mode)
    return Mode.takeError();
  const uint64_t Address =
      detail::modeInstructionAddress(S, *Mode == X86ExecutionMode::Long64);
  // A published task may suspend while validating its incoming selectors.
  // The journal still belongs to the already authenticated outgoing opcode.
  if (!P->Low.PendingTask &&
      (Binding.Mode != *Mode || Binding.Address != Address))
    return invalid("original instruction binding disagrees with the full "
                   "address and execution mode");
  const auto FinishSystem =
      [&](X86ModeExecutionResult Result,
          X86EventKind FaultKind =
              X86EventKind::Fault) -> llvm::Expected<X86ModeExecutionResult> {
    auto Destination = memoryFor(S);
    if (!Destination)
      return Destination.takeError();
    P->AttemptConsumed |= Result.InstructionAttempted;
    if (Result.Exception) {
      const auto &E = *Result.Exception;
      P->Event = X64ContinuationEventV1{
          modeRegisters(S).PC,
          E.ErrorCode,
          E.CR2.value_or(0),
          E.Vector,
          Result.InstructionCompleted ? X86EventKind::Trap : FaultKind,
          uint8_t(S.STIBlocked),
          uint8_t(S.SSBlocked),
          uint8_t(O.Legacy.NMIBlockedBySTI.value_or(false))};
      // RSM may have restored a different address space and privilege context.
      // A post-retirement trap uses that CPU image for its entire IDT entry.
      P->Low = detail::projectNon64(S, !(Destination->controls().CR0 & 1));
      // A compatibility system fault or trap enters the wide IDT with the
      // same GPR witnesses as an ordinary instruction. A successful RSM
      // switches memory owners and has already installed the full save image.
      if (&*Destination == &Memory && !Result.CSWritten &&
          (*Mode == X86ExecutionMode::Compatibility16 ||
           *Mode == X86ExecutionMode::Compatibility32))
        detail::publishNon64(S, P->Low, {});
      deliver(S, *Destination, *P, Result);
    }
    reportReceipts(*P, Result);
    retain(S, *Destination, std::move(P));
    return Result;
  };
  static constexpr uint8_t RsmOpcode[]{0x0f, 0xaa}, HaltOpcode[]{0xf4},
      ReadMSR[]{0x0f, 0x32}, WriteMSR[]{0x0f, 0x30}, EnterOpcode[]{0x0f, 0x34},
      ExitOpcode[]{0x0f, 0x35};
  using SystemOp = detail::X86ModeSystemOp;
  SystemOp Op = SystemOp::Halt;
  const bool Long64 = *Mode == X86ExecutionMode::Long64;
  if (Long64 && Memory.sgxMemory()) {
    if (detail::X86SgxExecution::missingEndBranch(S, Memory, Binding.Bytes)) {
      X86EventKind Kind = X86EventKind::Fault;
      auto Allowed = detail::X86SgxExecution::checkIndirectTarget(
          S, Memory, Binding.Bytes, P->AttemptConsumed, R, Kind);
      if (!Allowed)
        return Allowed.takeError();
      if (R.InstructionAttempted && !P->IBTAttemptReported)
        P->IBTAttemptReported.emplace(false);
      P->PendingSystemFetch = R.Status == X86LegacyExecutionStatus::BackingFault;
      if (!*Allowed)
        return FinishSystem(std::move(R), Kind);
      // Restart at this RIP without polling interrupt producers or consuming
      // another unit of the caller's budget, even across a backing repair.
      P->AttemptConsumed = false;
    }
    if (auto Register = detail::X86SgxExecution::registerOperation(
            Binding.Bytes, Memory, detail::modeCPL(S, Memory.controls()))) {
      X86EventKind Kind = X86EventKind::Fault;
      if (!P->PendingSGX)
        P->PendingSGX.emplace();
      auto Got = detail::X86SgxExecution::executeRegister(
          S, Memory, Binding.Bytes, *Register, Kind, *P->PendingSGX,
          P->AttemptConsumed);
      if (!Got)
        return Got.takeError();
      P->PendingSystemFetch =
          Got->Status == X86LegacyExecutionStatus::BackingFault;
      if (!P->PendingSystemFetch)
        P->PendingSGX.reset();
      if (Got->InstructionCompleted) {
        S.STIBlocked = S.SSBlocked = false;
        auto Controls = Memory.controls();
        Controls.RFlags = modeRegisters(S).RFlags;
        llvm::cantFail(Memory.bindControls(Controls));
      }
      return FinishSystem(std::move(*Got), Kind);
    }
  }
  std::optional<bool> Locked;
  if (Long64)
    Locked = systemLockPrefix(Binding.Bytes, HaltOpcode, true);
  const bool SEP = O.Legacy.FastSystem == X86LegacyFastSystemProfile::IntelSEP;
  if (!Locked && SEP) {
    Op = SystemOp::Sysenter;
    Locked = systemLockPrefix(Binding.Bytes, EnterOpcode, Long64);
    if (!Locked) {
      Locked = systemLockPrefix(Binding.Bytes, ExitOpcode, Long64);
      // A REX prefix is effective only immediately before the opcode.
      const bool RexW =
          Locked && Long64 && Binding.Bytes.size() > 2 &&
          (Binding.Bytes[Binding.Bytes.size() - 3] & 0xf8) == 0x48;
      Op = RexW ? SystemOp::SysexitQ : SystemOp::Sysexit;
    }
  }
  const auto Index = uint32_t(modeRegisters(S).GPR[1]);
  const bool APICMSR = Endpoint && X86InterruptRouter::ownsMSR(Index);
  const bool CETMSR = Memory.sgxMemory() && Memory.sgxMemory()->cet() &&
                      detail::X86SgxExecution::ownsCETMSR(Index);
  if (!Locked && (APICMSR || CETMSR ||
                  (S.XFD && X86ExtendedFeatureDisable::ownsMSR(Index)) ||
                  (S.MCA && X86MachineCheckState::ownsMSR(Index)) ||
                  (S.DeadlineTimer && Index == X86TscDeadlineTimer::MSR) ||
                  (SEP && detail::sysenterMSR(Index)))) {
    Op = SystemOp::ReadMSR;
    Locked = systemLockPrefix(Binding.Bytes, ReadMSR, Long64);
    if (!Locked) {
      Op = SystemOp::WriteMSR;
      Locked = systemLockPrefix(Binding.Bytes, WriteMSR, Long64);
    }
  }
  if (Locked) {
    X86EventKind Kind = X86EventKind::Fault;
    auto Got = detail::executeModeSystemInstruction(
        S, Memory, Binding, O, Op, *Locked, Kind, NormalMemory.sgxMemory(),
        Endpoint);
    if (!Got)
      return Got.takeError();
    P->PendingSystemFetch =
        Got->Status == X86LegacyExecutionStatus::BackingFault;
    if (P->PendingSystemFetch && APICMSR &&
        (Op == SystemOp::ReadMSR || Op == SystemOp::WriteMSR)) {
      P->PendingRouter = &Endpoint->Router;
      P->PendingAPICID = Endpoint->APICID;
    } else {
      P->PendingRouter = nullptr;
    }
    return FinishSystem(std::move(*Got), Kind);
  }
  auto Rsm = systemLockPrefix(Binding.Bytes, RsmOpcode,
                              *Mode == X86ExecutionMode::Long64);
  if (S.SMM && Rsm) {
    if (!P->PendingRSM)
      P->PendingRSM.emplace();
    X86EventKind FaultKind = X86EventKind::Fault;
    auto Got =
        detail::executeX86Rsm(S, NormalMemory, Memory, Binding.Bytes, *Rsm,
                              P->AttemptConsumed, O, *P->PendingRSM, FaultKind);
    if (!Got)
      return Got.takeError();
    if (Got->Status != X86LegacyExecutionStatus::BackingFault)
      P->PendingRSM.reset();
    return FinishSystem(std::move(*Got), FaultKind);
  }
  const auto Enclu = Long64 && Memory.sgxMemory()
                         ? detail::x64EncluEncoding(Binding.Bytes)
                         : std::nullopt;
  const auto Encls = Long64 && Memory.sgxMemory()
                         ? detail::x64EnclsEncoding(Binding.Bytes)
                         : std::nullopt;
  std::optional<uint8_t> EnclaveException;
  if (Enclu == detail::X64EncluForm::Undefined)
    EnclaveException = 6;
  else if (!Enclu && !Encls && Memory.sgxMemory() &&
           Memory.sgxMemory()->active() &&
           (!Binding.Body || !Binding.Validate)) {
    auto Denied = detail::X86SgxExecution::instructionException(
        Binding.Bytes, Binding.Address, Memory);
    if (!Denied)
      return Denied.takeError();
    EnclaveException = *Denied;
  }
  if (Long64 && Memory.sgxMemory() && (Encls || Enclu || EnclaveException)) {
    if (!P->PendingSGX)
      P->PendingSGX.emplace();
    X86EventKind FaultKind = X86EventKind::Fault;
    auto Got =
        Encls ? detail::X86SgxExecution::supervisor(
                    S, Memory, Binding.Bytes, P->AttemptConsumed,
                    *Encls == detail::X64EncluForm::Undefined, *P->PendingSGX,
                    FaultKind, O.EinitUnmaskedEvent)
              : detail::X86SgxExecution::instruction(
                    S, Memory, P->AttemptConsumed, Binding.Bytes,
                    EnclaveException, *P->PendingSGX, O.MXCSRMask, FaultKind);
    if (!Got)
      return Got.takeError();
    R = std::move(*Got);
    if (R.Status != X86LegacyExecutionStatus::BackingFault)
      P->PendingSGX.reset();
    if (R.InstructionCompleted) {
      S.STIBlocked = S.SSBlocked = false;
      auto Controls = Memory.controls();
      Controls.RFlags = modeRegisters(S).RFlags;
      llvm::cantFail(Memory.bindControls(Controls));
    }
    return FinishSystem(std::move(R), FaultKind);
  }
  const uint64_t OldEFER = Memory.controls().EFER;
  const bool OldPE = Memory.controls().CR0 & 1;
  if (*Mode == X86ExecutionMode::Long64) {
    if (!Binding.Body || !Binding.Validate)
      return invalid(
          "64-bit mode requires matching generated source body and validator");
    auto WideOptions = O.Long;
    X64PagedDebugState EmptyDebug;
    WideOptions.Debug = S.Debug ? &*S.Debug : &EmptyDebug;
    if (!S.Debug)
      WideOptions.DebugProfile = X86InstructionDebugProfile::InstructionStep;
    X64PagedExecution Wide(Memory, WideOptions, P->WideInstruction);
    auto Got =
        Wide.execute(S.Core.Core, Binding.Address, Binding.Bytes, Binding.Body,
                     Binding.Validate, O.MXCSRMask, O.PagingAddressBits,
                     S.SSBlocked, Binding.BranchDebug);
    P->WideInstruction = Wide.continuation();
    const auto &W = Got ? *Got : Wide.lastResult();
    P->Event = W.RequestedEvent;
    R.InstructionAttempted = W.InstructionAttempted;
    R.InstructionCompleted = W.InstructionCompleted;
    R.CR8Written = W.CR8Written;
    R.Exception = W.Exception;
    R.BackingFault = W.BackingFault;
    R.DeviceTransferCompleted = W.DeviceTransferCompleted;
    R.PortInputBytesWritten = W.PortInputBytesWritten;
    P->AttemptConsumed =
        bool(Wide.pendingProgress() & kX64PagedAttemptConsumed);
    if (W.Delivery) {
      mergeEvent(R, *W.Delivery);
      P->WideEvent = W.Delivery->Continuation;
      if (W.Delivery->InputAccepted || P->WideEvent)
        S.STIBlocked = S.SSBlocked = S.Halted = false;
    } else if (W.InstructionCompleted ||
               W.Exit == uint64_t(X64PagedExit::RepeatContinue)) {
      S.STIBlocked = W.StartsSTIShadow;
      S.SSBlocked = W.StartsSSShadow;
    }
    if (!Got) {
      if (!W.InstructionAttempted && !W.InstructionCompleted &&
          !P->instructionPending() && !P->eventPending()) {
        retain(S, Memory, std::move(P));
        return Got.takeError();
      }
      R.OwnerError = llvm::toString(Got.takeError());
      R.Status = X86LegacyExecutionStatus::ModeUnavailable;
    } else if (!W.Delivery) {
      if (W.Exit == uint64_t(X64PagedExit::BackingFault))
        R.Status = X86LegacyExecutionStatus::BackingFault;
      else if (W.Exit == uint64_t(X64PagedExit::CodeChanged))
        R.Status = X86LegacyExecutionStatus::CodeChanged;
      else if (W.Exit == uint64_t(X64PagedExit::RepeatContinue))
        R.Status = X86LegacyExecutionStatus::RepeatContinue;
      else if (W.Exit == uint64_t(X64PagedExit::DeviceUnavailable))
        R.Status = X86LegacyExecutionStatus::DeviceUnavailable;
      else if (W.Exit == uint64_t(X64ContinuationExitV1::InvalidState) ||
               W.Exit == uint64_t(X64ContinuationExitV1::NativeInstruction))
        R.Status = X86LegacyExecutionStatus::ModeUnavailable;
    }
  } else {
    auto LowOptions = O.Legacy;
    const auto &V = S.Core.Core;
    LowOptions.Non64Mode =
        X86Non64ModeBinding{V.GDTR.Base, V.LDTR.Base,
                            S.Debug ? S.Debug->DR : std::array<uint64_t, 4>{},
                            O.EFERSystemCall, V.TR.Base};
    auto Got =
        executeX86Non64Instruction(P->Low, Memory, Binding.Bytes, LowOptions);
    P->AttemptConsumed = P->Low.PendingInstructionAttempted;
    if (!Got) {
      if (P->instructionPending())
        detail::publishNon64(S, P->Low, R);
      retain(S, Memory, std::move(P));
      return Got.takeError();
    }
    static_cast<X86LegacyExecutionResult &>(R) = *Got;
    detail::publishNon64(S, P->Low, R);
    if (OldPE != bool(Memory.controls().CR0 & 1))
      S.RetainedRealCS = P->Low.Core.Segments[1].RetainedRealCS = !OldPE;
    if ((OldEFER ^ Memory.controls().EFER) & 0x400) {
      auto &Registers = modeRegisters(S);
      std::copy(O.Undefined->GPR.begin(), O.Undefined->GPR.end(),
                Registers.GPR + 8);
      for (unsigned N = 0; N != 8; ++N)
        std::copy(O.Undefined->XMM[N].begin(), O.Undefined->XMM[N].end(),
                  Registers.ZMM[N + 8]);
    }
    if (R.RequestedEvent) {
      const auto &E = *R.RequestedEvent;
      P->SoftwareINT = E.SoftwareINT;
      P->Event = X64ContinuationEventV1{
          R.WideFarTransfer && R.InstructionCompleted ? R.WideFarTransfer->PC
                                                      : E.SavedEIP,
          E.ErrorCode,
          R.Exception ? R.Exception->CR2.value_or(E.FaultAddress)
                      : E.FaultAddress,
          E.Vector,
          E.Kind,
          uint8_t(S.STIBlocked),
          uint8_t(S.SSBlocked),
          uint8_t(O.Legacy.NMIBlockedBySTI.value_or(false))};
      deliver(S, Memory, *P, R);
      R.RequestedEvent.reset();
    }
  }
  if (R.Status == X86LegacyExecutionStatus::Shutdown)
    S.Shutdown = true;
  reportReceipts(*P, R);
  retain(S, Memory, std::move(P));
  return R;
}

llvm::Expected<X86ModeExecutionResult>
X86ModeExecution::interrupt(X86ModeState &S, X86EventKind Kind,
                            uint8_t Vector) {
  if ((Kind != X86EventKind::Interrupt && Kind != X86EventKind::NMI) ||
      (Kind == X86EventKind::NMI && Vector != 2))
    return invalid("external input requires an IRQ or vector-2 NMI");
  if (S.Startup && S.Startup->WaitingForSIPI) {
    X86ModeExecutionResult R;
    R.Status = X86LegacyExecutionStatus::EventDeferred;
    return R;
  }
  return externalEvent(S, Kind, Vector);
}

llvm::Expected<X86ModeExecutionResult>
X86ModeExecution::externalEvent(X86ModeState &S, X86EventKind Kind,
                                uint8_t Vector) {
  auto Active = memoryFor(S);
  if (!Active)
    return Active.takeError();
  auto &Memory = *Active;
  if (S.Pending)
    return invalid(
        "resume pending mixed-mode work before supplying an interrupt");
  if (S.Shutdown)
    return invalid("a shutdown CPU requires explicit reset state");
  if (auto Error = admit(S, Options, Memory))
    return std::move(Error);
  auto Current = mode(S);
  if (!Current)
    return Current.takeError();
  if (Kind == X86EventKind::NMI && S.STIBlocked && !S.SSBlocked &&
      !S.Core.Core.NMIBlocked && !Options.Legacy.NMIBlockedBySTI)
    return invalid("NMI under STI requires a bound inhibition policy");

  auto P = std::make_shared<detail::X86ModeContinuation>();
  P->Options = Options;
  P->Low = detail::projectNon64(S, !(Memory.controls().CR0 & 1));
  P->Event = X64ContinuationEventV1{
      modeRegisters(S).PC,
      0,
      0,
      Vector,
      Kind,
      uint8_t(S.STIBlocked),
      uint8_t(S.SSBlocked),
      uint8_t(Options.Legacy.NMIBlockedBySTI.value_or(false))};
  auto Next = S;
  // Compatibility interrupt entry observes complete GPRs, including the old
  // stack pointer. Apply the supplied undefined high halves only if this
  // event is accepted, while preserving every extended bank across LMA=1.
  if (*Current != X86ExecutionMode::Long64)
    detail::publishNon64(Next, P->Low, {});
  const auto OriginalControls = Memory.controls();
  X86ModeExecutionResult R;
  deliver(Next, Memory, *P, R);
  if (!R.EventAccepted) {
    // Both lower owners synchronize their flags cache before admission or
    // inhibition. An unaccepted event performed no RAM accesses; retain the
    // original cache too, without publishing the trial CPU or pending input.
    llvm::cantFail(Memory.bindControls(OriginalControls));
    return R;
  }
  if (Kind == X86EventKind::Abort && Vector == 18 && NormalMemory.sgxMemory())
    NormalMemory.sgxMemory()->disableAfterMachineCheck();
  reportReceipts(*P, R);
  retain(Next, Memory, std::move(P));
  S = std::move(Next);
  return R;
}

llvm::Expected<X86ModeExecutionResult>
X86ModeExecution::run(X86ModeState &S,
                      llvm::ArrayRef<X86ModeInstruction> Instructions,
                      uint64_t &Budget) {
  return runBoundaries(S, Instructions, Budget, nullptr);
}

llvm::Expected<X86ModeExecutionResult>
X86ModeExecution::run(X86ModeState &S,
                      llvm::ArrayRef<X86ModeInstruction> Instructions,
                      uint64_t &Budget, X86ModeInterrupts &Interrupts) {
  return runBoundaries(S, Instructions, Budget, &Interrupts);
}

llvm::Expected<X86ModeExecutionResult>
X86ModeExecution::run(X86ModeState &S,
                      llvm::ArrayRef<X86ModeInstruction> Instructions,
                      uint64_t &Budget, X86InterruptEndpoint Endpoint) {
  auto Inputs = Endpoint.Router.inputs(Endpoint.APICID);
  if (!Inputs)
    return Inputs.takeError();
  return runBoundaries(S, Instructions, Budget, &*Inputs, &Endpoint);
}

llvm::Expected<X86ModeExecutionResult>
X86ModeExecution::runBoundaries(X86ModeState &S,
                                llvm::ArrayRef<X86ModeInstruction> Instructions,
                                uint64_t &Budget, X86ModeInterrupts *Interrupts,
                                const X86InterruptEndpoint *Endpoint) {
  uint64_t Attempts = 0, Completions = 0;
  X86ModeExecutionResult Last;
  const auto Finish = [&]() {
    Last.Attempts = Attempts;
    Last.Completions = Completions;
    return Last;
  };
  for (;;) {
    auto Active = memoryFor(S);
    if (!Active)
      return Active.takeError();
    auto &Memory = *Active;
    if (S.Pending) {
      if ((S.Pending->PendingRouter &&
           (!Endpoint || &Endpoint->Router != S.Pending->PendingRouter ||
            Endpoint->APICID != S.Pending->PendingAPICID)) ||
          !detail::sameModeState(S, S.Pending->Expected) ||
          Memory.controls() != S.Pending->Controls ||
          Memory.features() != S.Pending->Features ||
          Memory.sgxBank() != S.Pending->EnclaveBank ||
          (Memory.sgxMemory() &&
           Memory.sgxMemory()->generation() != S.Pending->EnclaveGeneration))
        return invalid("resume mixed-mode progress with the retained complete "
                       "state and controls");
    }
    if (S.Shutdown || (S.Startup && S.Startup->WaitingForSIPI)) {
      if (S.Pending)
        return invalid(
            "an inactive processor cannot retain an instruction or event");
      auto Startup = detail::pollX86Startup(S, NormalMemory, Interrupts, Last);
      if (!Startup)
        return Startup.takeError();
      if (*Startup)
        return Finish();
      Last.Status = X86LegacyExecutionStatus::Shutdown;
      return Finish();
    }
    if (Interrupts && !S.Pending) {
      if (Interrupts->APIC.readCr8() != S.Core.Core.Core.Core.Core.CR8)
        return invalid("CPU CR8 and local APIC task priority disagree");
      if (S.DeadlineTimer && Interrupts->SampledTSC)
        S.DeadlineTimer->poll(*Interrupts->SampledTSC, Interrupts->APIC);
      if (Interrupts->MachineCheck) {
        if (!S.MCA)
          return invalid("machine-check reports require a bound MCA bank");
        auto Next = S;
        auto Action = Next.MCA->report(*Interrupts->MachineCheck,
                                       Memory.controls().CR4 & 0x40);
        if (!Action)
          return Action.takeError();
        if (*Action == X86MachineCheckAction::Deliver) {
          auto Got = externalEvent(Next, X86EventKind::Abort, 18);
          if (!Got)
            return Got.takeError();
          Last = std::move(*Got);
          if (Last.EventAccepted) {
            Interrupts->MachineCheck.reset();
            S = std::move(Next);
          }
          return Finish();
        }
        if (*Action == X86MachineCheckAction::NotifyCMCI)
          if (auto E = routeCMCI(*Interrupts))
            return std::move(E);
        Interrupts->MachineCheck.reset();
        S.MCA = std::move(Next.MCA);
        if (*Action == X86MachineCheckAction::Shutdown) {
          S.Shutdown = true;
          Last.Status = X86LegacyExecutionStatus::Shutdown;
          Last.EventAccepted = true;
          return Finish();
        }
      }
      if (Interrupts->SMIPending) {
        auto Got = systemManagementInterrupt(S);
        if (!Got)
          return Got.takeError();
        if (Got->Status != X86LegacyExecutionStatus::EventDeferred) {
          if (Got->EventAccepted)
            Interrupts->SMIPending = false;
          Last = std::move(*Got);
          return Finish();
        }
      }
      auto Startup = detail::pollX86Startup(S, NormalMemory, Interrupts, Last);
      if (!Startup)
        return Startup.takeError();
      if (*Startup)
        return Finish();
      const auto Fixed = Interrupts->APIC.nextFixedInterrupt();
      for (auto Kind : {X86EventKind::NMI, X86EventKind::Interrupt}) {
        const bool NMI = Kind == X86EventKind::NMI;
        if (NMI ? !Interrupts->NMIPending : !Fixed)
          continue;
        const auto Vector = NMI ? uint8_t{2} : *Fixed;
        auto Got = interrupt(S, Kind, Vector);
        if (!Got)
          return Got.takeError();
        if (Got->Status == X86LegacyExecutionStatus::EventDeferred)
          continue;
        if (Got->EventAccepted) {
          if (NMI)
            Interrupts->NMIPending = false;
          else if (!Interrupts->APIC.acceptFixedInterrupt(Vector))
            llvm_unreachable("serialized APIC candidate changed during entry");
        }
        Last = std::move(*Got);
        return Finish();
      }
    }
    const bool Event = S.Pending && S.Pending->eventPending();
    const bool Paid = S.Pending && S.Pending->instructionPending() &&
                      S.Pending->AttemptConsumed;
    if (!Event && S.Halted) {
      Last.Status = X86LegacyExecutionStatus::Halted;
      return Finish();
    }
    if (!Event && !Paid && !Budget) {
      Last.BudgetExhausted = true;
      return Finish();
    }
    const X86ModeInstruction *I = nullptr;
    if (!S.Pending) {
      auto Current = mode(S);
      if (!Current)
        return Current.takeError();
      const auto Address = detail::modeInstructionAddress(
          S, *Current == X86ExecutionMode::Long64);
      for (const auto &Candidate : Instructions)
        if (Candidate.Mode == *Current && Candidate.Address == Address) {
          if (I)
            return invalid(
                "duplicate instruction binding for address and mode");
          I = &Candidate;
        }
      if (!I) {
        Last.MissingInstruction = true;
        return Finish();
      }
    }
    auto Got = step(S, I, Endpoint);
    if (!Got)
      return Got.takeError();
    Last = std::move(*Got);
    if (Last.CR8Written && Interrupts &&
        !Interrupts->APIC.writeCr8(S.Core.Core.Core.Core.Core.CR8))
      llvm_unreachable("completed CR8 write was out of range");
    if (Last.InstructionAttempted) {
      ++Attempts;
      --Budget;
    }
    Completions += Last.InstructionCompleted;
    if (Interrupts && Last.Status == X86LegacyExecutionStatus::Halted &&
        Last.InstructionCompleted)
      continue;
    if (!Last.OwnerError.empty() ||
        Last.Status != X86LegacyExecutionStatus::Completed)
      return Finish();
    if (!Last.InstructionAttempted && !Last.InstructionCompleted && !S.Pending)
      return invalid("mixed-mode instruction made no architectural progress");
  }
}

} // namespace neverd::analysis
