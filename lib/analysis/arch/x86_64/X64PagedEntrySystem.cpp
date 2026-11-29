//===- X64PagedEntrySystem.cpp - Offline system instructions -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "X64PagedEntrySystem.h"

#include "neverd/translate/X86/X86ControlRegisters.h"

#include "llvm/Support/Errc.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::analysis::detail {
namespace {
using Exit = X64ContinuationExitV1;
using K = X64PagedSystemKind;
X64PagedSystemResult needInput() {
  return {static_cast<Exit>(X64PagedExit::InputRequired), {}};
}
X64PagedSystemResult fault(uint8_t Vector) { return {Exit::Exception, Vector}; }

// Registers owned by the V6 state. The CPU mask for a base-MSR write is
// independent of the active paging width and is supplied by the producer.
uint64_t *msrCell(X64ContinuationStateV6 &S, uint32_t Index) {
  auto &V2 = S.Core.Core.Core;
  switch (Index) {
  case 0xc0000081:
    return &S.Core.STAR;
  case 0xc0000100:
    return &V2.Core.FSBase;
  case 0xc0000101:
    return &V2.Core.GSBase;
  case 0xc0000102:
    return &V2.KernelGSBase;
  default:
    return nullptr;
  }
}
} // namespace

X64PagedSystemResult
applyX64PagedSystemForm(X64PagedSystemForm Form, uint64_t PC,
                        X64ContinuationStateV6 &Next,
                        translate::X86PagingState &Controls,
                        const translate::X86PagingFeatures &Features,
                        const X64PagedExecutionOptions &Options) {
  auto *Inputs = Options.EntryInputs;
  auto &Core = Next.Core.Core.Core.Core;
  const unsigned CPL = Next.Core.CS.Selector & 3;
  if (Form.Kind == K::Fence)
    // Authenticated LFENCE retires between two serialized offline steps.
    // Report the ordering event even though it has no register destination.
    return X64PagedSystemResult{static_cast<Exit>(X64PagedExit::LoadFence), {}};
  if (Form.Kind == K::SetAC || Form.Kind == K::ClearAC) {
    if (!Features.SMAP || CPL)
      return fault(6);
    if (Form.Kind == K::SetAC)
      Core.RFlags |= uint64_t{1} << 18;
    else
      Core.RFlags &= ~(uint64_t{1} << 18);
    return X64PagedSystemResult{};
  }
  const bool Timestamp = Form.Kind == K::Timestamp;
  if (CPL && (!Timestamp || (Controls.CR4 & 4)))
    return fault(13);
  if (Form.Kind == K::ReadControl) {
    Core.GPR[Form.GPR] = Form.Control == 3 ? Controls.CR3 : Controls.CR4;
    return X64PagedSystemResult{};
  }
  if (Form.Kind == K::WriteControl) {
    // Set bits in the original CR4 certify their own availability. An
    // independently enumerated feature mask is needed for newly enabled bits.
    const auto Value = Core.GPR[Form.GPR];
    constexpr auto OtherMask = translate::kX86OtherCR4FeatureMask;
    const uint32_t Active = static_cast<uint32_t>(Controls.CR4) & OtherMask;
    const bool Bound = Inputs && Inputs->OtherCR4Features.has_value();
    const uint32_t Other = Bound ? *Inputs->OtherCR4Features : Active;
    if (Form.Control == 4 && Bound &&
        ((Other & ~OtherMask) || (Active & ~Other)))
      return needInput();
    auto Plan = translate::planX86PagingControlWrite(
        Controls, Features, Other, Form.Control, Value, true, false);
    if (Plan.Exception) {
      // A missing optional capability can matter only if allowing every
      // such capability would eliminate the architectural fault.
      if (Form.Control == 4 && !Bound && (Value & (OtherMask & ~Active)) &&
          !translate::planX86PagingControlWrite(Controls, Features, OtherMask,
                                                4, Value, true, false)
               .Exception)
        return needInput();
      return fault(Plan.Exception->Vector);
    }
    // This engine requires long mode and excludes CET. Leave a legal
    // transition out of the admitted execution domain to its environment.
    // Transitions affecting virtualization or extended register state require
    // additional architectural inputs. This owner can change paging, flags,
    // instruction debug and legacy SSE controls.
    constexpr uint64_t OwnedChanges =
        (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 7) |
        (1u << 9) | (1u << 10) | (1u << 12) | (1u << 17) | (1u << 20) |
        (1u << 21) | (1u << 22) | (1u << 24);
    if (Plan.ReloadPDPTE ||
        ((Plan.Controls.CR4 ^ Controls.CR4) & ~OwnedChanges))
      return needInput();
    if (auto Err = translate::validateX86PagingState(Features, Plan.Controls)) {
      llvm::consumeError(std::move(Err));
      return needInput();
    }
    Controls = Plan.Controls;
    return X64PagedSystemResult{};
  }
  const bool Write = Form.Kind == K::WriteMSR;
  const uint32_t Index = Timestamp ? 0 : static_cast<uint32_t>(Core.GPR[1]);
  const uint64_t Value = (Core.GPR[2] << 32) | uint32_t(Core.GPR[0]);
  auto publishRead = [&](uint64_t Read) {
    Core.GPR[0] = uint32_t(Read);
    Core.GPR[2] = uint32_t(Read >> 32);
  };
  if (!Timestamp) {
    if (!Write && Index == 0x1d9 && Options.Debug) {
      publishRead(Options.Debug->DebugCTL);
      return {};
    }
    if (auto *Cell = msrCell(Next, Index)) {
      if (!Write)
        publishRead(*Cell);
      else {
        if (Index != 0xc0000081 && !llvm::isIntN(48, int64_t(Value))) {
          if (!llvm::isIntN(57, int64_t(Value)))
            return fault(13);
          if (!Inputs || !Inputs->BaseMSRAddressBits ||
              (*Inputs->BaseMSRAddressBits != 48 &&
               *Inputs->BaseMSRAddressBits != 57))
            return needInput();
          if (*Inputs->BaseMSRAddressBits == 48)
            return fault(13);
        }
        *Cell = Value;
      }
      return X64PagedSystemResult{};
    }
    if (!Write && Index == 0xc0000080) {
      publishRead(Controls.EFER);
      return X64PagedSystemResult{};
    }
  }
  using Operation = X64PagedObservedOperation;
  const auto Kind = Timestamp ? Operation::Timestamp
                    : Write   ? Operation::WriteMSR
                              : Operation::ReadMSR;
  if (!Inputs || Inputs->Consumed >= Inputs->Observations.size())
    return needInput();
  const auto &Record = Inputs->Observations[Inputs->Consumed];
  if (Record.PC != PC || Record.Operation != Kind || Record.Selector != Index ||
      (Write && Record.Value != Value))
    return needInput();
  if (Record.Outcome == X64PagedObservedOutcome::GeneralProtection) {
    if (Timestamp)
      return needInput(); // CR4.TSD/CPL has already decided this.
    ++Inputs->Consumed;
    return fault(13);
  }
  if (Record.Outcome != X64PagedObservedOutcome::Completed)
    return needInput();
  if (Write) {
    // These controls have external, non-RAM speculative effects. A recorded
    // successful write is a published boundary. Arbitrary device/control
    // MSRs can replace the paging or CPU state and cannot use this contract.
    if (Index == 0x1d9 && Options.Debug) {
      if (!x86InstructionDebugValid(Options.Debug->DR6, Options.Debug->DR7,
                                    Value, Options.DebugProfile, Controls.CR4,
                                    Options.Debug->PendingData))
        return needInput();
      Options.Debug->DebugCTL = Value;
    } else if (Index != 0x48 && Index != 0x49 && Index != 0x10b) {
      return needInput();
    }
    ++Inputs->Consumed;
    return X64PagedSystemResult{
        static_cast<Exit>(X64PagedExit::ObservedMSRWrite), {}};
  }
  publishRead(Record.Value);
  ++Inputs->Consumed;
  return X64PagedSystemResult{};
}
} // namespace neverd::analysis::detail
