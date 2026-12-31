//===- AArch64LinuxCallbacks.h - Kernel callback types -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_IR_MED_AARCH64_AARCH64LINUXCALLBACKS_H
#define NEVERD_IR_MED_AARCH64_AARCH64LINUXCALLBACKS_H

#include "neverd/ir/NdOps.h"
#include "neverd/ir/SourceTypeHint.h"
#include "neverd/loader/AArch64LinuxKernel.h"

#include <utility>

namespace neverd {

/// A type check branches directly to its transfer or reaches it through
/// a single resumable KCFI breakpoint. Both paths carry the same register
/// setup. Do not cross a join with another entry or any intervening work.
template <class Block, class Lookup, class MatchesBreak>
const Block *aarch64LinuxCFISetup(const Block &Call, va_t Site, Lookup Find,
                                  MatchesBreak Matches) {
  if (Site < 8 || Call.StartAddr != Site || Call.Preds.size() != 2 ||
      !Call.ExceptionalPreds.empty())
    return nullptr;
  const Block *Check = Find(Call.Preds.front());
  const Block *Warn = Find(Call.Preds.back());
  if (!Check || !Warn || Check == Warn)
    return nullptr;
  if (Check->StartAddr == Site - 4)
    std::swap(Check, Warn);
  if (Warn->StartAddr != Site - 4 || Warn->Ops.size() != 1 ||
      Warn->Preds.size() != 1 || Warn->Preds.front() != Check->Id ||
      Warn->Succs.size() != 1 || Warn->Succs.front() != Call.Id ||
      !Warn->ExceptionalPreds.empty() || !Warn->ExceptionalSuccs.empty() ||
      Check->Succs.size() != 2 || !Check->ExceptionalSuccs.empty() ||
      Check->Ops.empty() || Check->Ops.back().Opcode != NdOp::COND_BR ||
      Check->Ops.back().Addr != Site - 8)
    return nullptr;
  const auto &Trap = Warn->Ops.front();
  return Trap.Addr == Site - 4 && Matches(Trap) ? Check : nullptr;
}

/// cpuidle_reflect forwards its device and signed index unchanged to the
/// governor. Only the low word of the index needs to survive a CFI check.
inline SourceFunctionTypeHint aarch64LinuxIdleReflectSignature() {
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = NdType::makeVoid();
  Hint.Parameters = {
      {"dev", NdType::makePtr(NdType::makeNamedRecord("cpuidle_device"))},
      {"index", NdType::makeInt(4, true)}};
  return Hint;
}

/// The checked EFI callback and virt_efi_reset_system implement the same
/// efi_reset_system_t. Unlike other runtime services this one returns void.
inline SourceFunctionTypeHint aarch64LinuxEFIResetSignature() {
  SourceFunctionTypeHint Hint;
  const auto Word = NdType::makeInt(8, false);
  Hint.ReturnType = NdType::makeVoid();
  Hint.Parameters = {{"reset_type", NdType::makeInt(4, true)},
                     {"status", Word},
                     {"data_size", Word},
                     {"data", NdType::makePtr(NdType::makeInt(2, false))}};
  return Hint;
}

/// irq_{get,set}_irqchip_state look up the descriptor by IRQ number;
/// the chip methods (including the parent and partition adapters) always
/// receive the full irq_data pointer. Only get has a pointer in slot 2.
inline SourceFunctionTypeHint
aarch64LinuxIRQSignature(AArch64LinuxRoutineABI ABI, bool Callback) {
  using Kind = AArch64LinuxRoutineABI;
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = NdType::makeInt(4, true);
  const auto Word = NdType::makeInt(4, false);
  if (!Callback && (ABI == Kind::IRQGetState || ABI == Kind::IRQSetState))
    Hint.Parameters = {{"irq", Word}};
  else
    Hint.Parameters = {
        {"data", NdType::makePtr(NdType::makeNamedRecord("irq_data"))}};
  Hint.Parameters.push_back(
      {ABI == Kind::IRQChipWord ? "value" : "which", Word});
  if (ABI != Kind::IRQChipWord) {
    const bool Get = ABI == Kind::IRQGetState || ABI == Kind::IRQChipGetState;
    const auto Byte = NdType::makeInt(1, false);
    Hint.Parameters.push_back({"state", Get ? NdType::makePtr(Byte) : Byte});
  }
  return Hint;
}

} // namespace neverd

#endif // NEVERD_IR_MED_AARCH64_AARCH64LINUXCALLBACKS_H
