//===- DecoderExecutionUnit.cpp - Delayed-control decode units -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Share semantic-unit decoding and lifting without changing disassembly's
/// physical instruction lengths or losing delay-slot byte provenance.
///
//===----------------------------------------------------------------------===//

#include "neverd/decode/Decoder.h"
#include "neverd/lift/MIPS/MIPSLifter.h"
#include "neverd/lift/SPARC/SPARCLifter.h"
#include "neverd/lift/X86/X86Lifter.h"
#include "neverd/lift/X86/X86PadLock.h"

#include "llvm/Support/Endian.h"

#include <cstddef>
#include <cstring>

namespace neverd {
namespace {

void snapshotMIPS(DecodedInsn &Insn, cs_insn &Storage, cs_detail &Detail,
                  bool HasDetail) {
  Storage = *Insn.Raw;
  // cs_malloc retains its detail allocation while CS_OPT_DETAIL is off, but
  // cs_disasm_iter does not populate it. MIPS lifting reads the encoded word,
  // so a discovery scan needs only the physical instruction snapshot.
  if (!HasDetail)
    Storage.detail = nullptr;
  if (const cs_detail *Source = Storage.detail) {
    // Capstone publishes the common header and exactly op_count MIPS operands.
    // Other architectures occupy the unused tail of the cs_detail union.
    const size_t Size = offsetof(cs_detail, mips) +
                        offsetof(cs_mips, operands) +
                        Source->mips.op_count * sizeof(cs_mips_op);
    std::memcpy(&Detail, Source, Size);
    Storage.detail = &Detail;
  }
  Insn.Raw = &Storage;
}

/// A SPARC instruction is read from its word alone: keep the decoded bytes
/// past the next decode into the shared buffer.
void snapshotWord(DecodedInsn &Insn, cs_insn &Storage) {
  Storage = *Insn.Raw;
  Storage.detail = nullptr;
  Insn.Raw = &Storage;
}

} // namespace

int Decoder::decodeUnitForLift(const uint8_t *Bytes, size_t Len, va_t Addr,
                               DecodedExecutionUnit &Out) {
  if (Out.HasDelaySlot) {
    Out.Slot = {};
    Out.HasDelaySlot = false;
  }
  const int Size = decodeOneForLift(Bytes, Len, Addr, Out.Head);
  if (Size <= 0) {
    Out.Head = {};
    return Size;
  }
  if (isSPARC(TargetArch)) {
    // Every SPARC transfer is followed by one instruction in its delay slot.
    if (Size != 4 || !sparc::hasDelaySlot(
                         llvm::support::endian::read32be(Out.Head.Raw->bytes)))
      return Size;
    if (Len < 8 || Addr > InvalidVA - 8 ||
        (TargetArch == Arch::SPARC32 && Addr > UINT32_MAX - 7))
      return 0;
    snapshotWord(Out.Head, Out.HeadStorage);
    if (decodeOneForLift(Bytes + 4, Len - 4, Addr + 4, Out.Slot) != 4) {
      Out.Slot = {};
      return 0;
    }
    snapshotWord(Out.Slot, Out.SlotStorage);
    Out.HasDelaySlot = true;
    return Out.spanBytes();
  }
  if (!MIPS)
    return Size;
  const unsigned RequiredSlot = MIPS->delaySlotBytes(*Out.Head.Raw);
  if (!RequiredSlot)
    return Size;
  if (Addr > InvalidVA - Size || Len <= size_t(Size) ||
      (!isMIPS64(TargetArch) && Addr > UINT32_MAX - Size))
    return 0;

  snapshotMIPS(Out.Head, Out.HeadStorage, Out.HeadDetail, Detail);
  const int SlotSize =
      decodeOneForLift(Bytes + Size, Len - Size, Addr + Size, Out.Slot);
  if (SlotSize <= 0 ||
      (RequiredSlot != 1 && unsigned(SlotSize) != RequiredSlot) ||
      Addr > InvalidVA - Size - SlotSize ||
      (!isMIPS64(TargetArch) && Addr > UINT32_MAX - Size - SlotSize + 1)) {
    Out.Slot = {};
    return 0;
  }
  snapshotMIPS(Out.Slot, Out.SlotStorage, Out.SlotDetail, Detail);
  Out.HasDelaySlot = true;
  return Out.spanBytes();
}

std::optional<LowDelaySlot>
Decoder::liftUnitToLow(const DecodedExecutionUnit &Unit,
                       std::vector<LowOp> &Ops,
                       llvm::ArrayRef<RelocatedAddressOperand> Relocs,
                       llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs) {
  if (!Unit.HasDelaySlot) {
    liftToLow(Unit.Head, Ops, Relocs, ScalarRelocs);
    return std::nullopt;
  }
  if (isSPARC(TargetArch))
    return sparc::liftUnit(TargetArch, *Unit.Head.Raw, *Unit.Slot.Raw, Ops);
  return MIPS->liftUnit(*Unit.Head.Raw, *Unit.Slot.Raw, Ops);
}

void Decoder::liftForControlFlow(const DecodedExecutionUnit &Unit,
                                 std::vector<LowOp> &Ops) {
  if (AArch64) {
    liftAArch64ToLow(Unit.Head, Ops, {}, true);
    return;
  }
  try {
    const auto &Head = Unit.Head;
    if (X86 && !Unit.HasDelaySlot && !Head.AArch64Occurrence) {
      const auto &L = inX86Code32(Head.Addr) ? X86Code32->X86 : X86;
      L->liftForControlFlow(Head.Raw, Ops, Head.UD0Tail);
      return;
    }
    liftUnitToLow(Unit, Ops);
  } catch (const UnliftedPadLock &) {
    // A transfer-only probe can follow the decoded fallthrough. The
    // ordinary lift still refuses the unknown memory and register effects.
    return;
  }
}

} // namespace neverd
