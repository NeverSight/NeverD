//===- X86SystemState.h - System instruction contracts -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Operand widths and completion for bounded x86 system instructions. Hidden
/// processor state remains owned by the instruction, including faults and
/// conditional descriptor accesses. This is not a software CPU-state model.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_X86_X86SYSTEMSTATE_H
#define NEVERD_IR_INTRINSICS_X86_X86SYSTEMSTATE_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/X86/X86SegmentedBlock.h"

#include <array>
#include <cstdint>
#include <optional>

namespace neverd {

struct X86SystemStateShape {
  Arch TargetArch = Arch::Unknown;
  NdMemoryOrdering MemoryOrdering = NdMemoryOrdering::None;
  NdMemoryAddressSpace MemoryAddressSpace = NdMemoryAddressSpace::Default;
  // A segmented block carries its selector first. A source projection of
  // a known register exchange carries its input mask last, never in LowIR.
  std::optional<uint16_t> SegmentedBlockSelector;
  std::optional<uint16_t> ExchangeMask;
  std::optional<uint16_t> selector() const {
    return ExchangeMask ? ExchangeMask : SegmentedBlockSelector;
  }
  std::optional<uint8_t> TransactionAbortCode;
  // Immediate CS or packed selector:offset, never a relocated process VA.
  std::optional<uint64_t> FarImmediate;
  bool ValidId = false;
  bool WritableOutput = false;
  uint16_t OutputSize = 0;
  uint8_t Arguments = 0;
  std::array<uint16_t, 7> InputSizes{};
  std::array<bool, 7> ScalarInputs{};
};

struct X86SystemStateLayout {
  uint16_t OutputSize = 0;
  uint8_t Arguments = 0;
  std::array<uint16_t, 7> InputSizes{};
  // Two-output forms pack the value below a byte containing ZF. Flag-only
  // forms return a byte containing their documented completion flag.
  uint16_t ValueSize = 0;
  bool HasFlag = false;
};

// In X86GuestRegisters order. A short call is not a valid exchange by
// itself: the last operand must explicitly identify an admitted binding.
// All physical outputs (including far-call CF) retain their original offsets.
inline constexpr uint16_t X86GuestInputMasks[] = {0x03, 0x0f, 0x3f};
inline constexpr uint16_t X86FarInputMasks[] = {0x31, 0x33, 0x3b};

inline bool x86RegisterExchange(Intrinsic Id) {
  return Id == Intrinsic::X86GuestVmcall || Id == Intrinsic::X86GuestVmmcall ||
         Id == Intrinsic::X86FarCall32;
}

inline std::optional<X86SystemStateLayout>
x86SystemStateLayout(Intrinsic Id, Arch TargetArch, uint16_t Width,
                     std::optional<uint16_t> Selector = std::nullopt) {
  if (TargetArch != Arch::Unknown && TargetArch != Arch::X86 &&
      TargetArch != Arch::X64)
    return std::nullopt;
  const auto C = x86SystemStateContract(Id);
  if (!C.Mnemonic)
    return std::nullopt;
  using K = X86SystemStateKind;
  if (Selector && x86RegisterExchange(Id)) {
    const bool Far = Id == Intrinsic::X86FarCall32;
    const bool Long = !Far && Width == 64;
    if ((Far && Width != 32) || (Long && TargetArch == Arch::X86) ||
        (!Long && (TargetArch == Arch::X64 || Width != 32)))
      return std::nullopt;
    const auto &Masks = Far ? X86FarInputMasks : X86GuestInputMasks;
    for (auto Mask : Masks) {
      if (Mask != *Selector || (!Long && Mask == 0x3f))
        continue;
      X86SystemStateLayout L;
      L.OutputSize = Width;
      if (Far)
        L.InputSizes[L.Arguments++] = 8;
      for (unsigned I = 0; I < 6; ++I)
        if (Mask & (1u << I))
          L.InputSizes[L.Arguments++] = Long ? 8 : 4;
      L.InputSizes[L.Arguments++] = 1;
      return L;
    }
    return std::nullopt;
  }
  switch (C.Kind) {
  case K::SegmentedBlock: {
    if (TargetArch == Arch::X64 || !Selector ||
        !x86SegmentedBlockSelectorIsValid(*Selector))
      return std::nullopt;
    const bool Flag = x86SegmentedBlockHasFlag(*Selector);
    return X86SystemStateLayout{
        static_cast<uint16_t>(Flag), 3, {2, 4, 4}, 0, Flag};
  }
  case K::ReadPid:
    if ((Width != 4 && Width != 8) || (TargetArch == Arch::X86 && Width != 4) ||
        (TargetArch == Arch::X64 && Width != 8))
      return std::nullopt;
    return X86SystemStateLayout{Width, 0, {}, Width};
  case K::ReadBase:
  case K::WriteBase:
    if (TargetArch == Arch::X86 || (Width != 4 && Width != 8))
      return std::nullopt;
    if (C.Kind == K::ReadBase)
      return X86SystemStateLayout{Width, 0, {}, Width};
    return X86SystemStateLayout{0, 1, {Width}};
  case K::Void:
    return X86SystemStateLayout{};
  case K::GuestPage:
    if (TargetArch == Arch::X86)
      return std::nullopt;
    // PVALIDATE also returns the no-update indication in CF.
    if (Id == Intrinsic::X86GuestPvalidate)
      return X86SystemStateLayout{8, 3, {8, 4, 4}, 4, true};
    return X86SystemStateLayout{4, 3, {8, 4, 8}, 4};
  case K::GuestCall:
    // Linux guest register exchange. The last long-mode input packs
    // R10:R8 to fit the fixed LowIR input budget.
    if (Width == 64 && TargetArch != Arch::X86)
      return X86SystemStateLayout{64, 7, {8, 8, 8, 8, 8, 8, 16}};
    if (Width == 32 && TargetArch != Arch::X64)
      return X86SystemStateLayout{32, 6, {4, 4, 4, 4, 4, 4}};
    return std::nullopt;
  case K::LoadCS:
    return X86SystemStateLayout{0, 1, {2}};
  case K::FarCall:
    if (TargetArch == Arch::X64)
      return std::nullopt;
    // Pointer to m16:16/m16:32 or immediate CS:IP, six GPRs and CF.
    return X86SystemStateLayout{32, 7, {8, 4, 4, 4, 4, 4, 4}};
  case K::FarJump:
    return X86SystemStateLayout{0, 1, {8}};
  case K::LoadSS:
    if (TargetArch == Arch::X64)
      return std::nullopt;
    return X86SystemStateLayout{4, 1, {8}, 4};
  case K::ShadowAdvance:
    if ((Width != 4 && Width != 8) || (TargetArch == Arch::X86 && Width == 8))
      return std::nullopt;
    return X86SystemStateLayout{0, 1, {Width}};
  case K::ShadowTokenCarry:
    // Both token operations write CF after their eight-byte shadow access.
    return X86SystemStateLayout{1, 1, {8}, 0, true};
  case K::ShadowSave:
    // Bit zero carries the architectural CF. The full register lets BT set
    // the native flag without allocating a high-byte subregister.
    return X86SystemStateLayout{0, 1, {4}};
  case K::TransactionAbort:
    return X86SystemStateLayout{0, 1, {1}};
  case K::Void64:
  case K::TestUserInterrupt:
  case K::SendUserInterrupt:
  case K::LoadKernelGs:
    if (TargetArch == Arch::X86)
      return std::nullopt;
    if (C.Kind == K::Void64)
      return X86SystemStateLayout{};
    if (C.Kind == K::TestUserInterrupt)
      return X86SystemStateLayout{1, 0, {}, 0, true};
    if (C.Kind == K::SendUserInterrupt)
      return X86SystemStateLayout{0, 1, {8}};
    return X86SystemStateLayout{
        0, 1, {C.MemoryArgument == 0 ? uint16_t{8} : uint16_t{2}}};
  case K::HistoryReset:
    // Intel specifies that imm8 is ignored. Only EAX controls the reset.
    return X86SystemStateLayout{0, 1, {4}};
  case K::SecureLaunch:
    // EAX is a physical SLB address in every code mode. Native admission
    // precedes the processor's alignment and reset; preserve all 32 bits.
    return X86SystemStateLayout{0, 1, {4}};
  case K::TlbSync:
    if ((Width != 4 && Width != 8) || (TargetArch == Arch::X86 && Width != 4) ||
        (TargetArch == Arch::X64 && Width != 8))
      return std::nullopt;
    // EnhancedTlbi consumes rAX, including reserved bits that can cause #GP.
    // This input is code-mode sized, independent of address-size prefixes.
    return X86SystemStateLayout{0, 1, {Width}};
  case K::InvalidateBroadcast:
    if ((Width != 4 && Width != 8) || (TargetArch == Arch::X86 && Width != 4))
      return std::nullopt;
    // rAX contains the address AND control bits; it is not a memory operand.
    return X86SystemStateLayout{0, 3, {Width, 4, 4}};
  case K::Monitor:
  case K::CacheZero:
    // Addresses use LowIR's canonical 64-bit carrier on both architectures.
    return X86SystemStateLayout{0, 1, {8}};
  case K::Wait:
    return X86SystemStateLayout{1, 3, {4, 4, 4}, 0, true};
  case K::AccessRights:
    if ((Width != 2 && Width != 4 && Width != 8) ||
        (TargetArch == Arch::X86 && Width == 8))
      return std::nullopt;
    return X86SystemStateLayout{
        static_cast<uint16_t>(2 * Width),
        1,
        {C.MemoryArgument == 0 ? uint16_t{8} : uint16_t{2}},
        Width,
        true};
  case K::AdjustRpl:
    if (TargetArch == Arch::X64)
      return std::nullopt;
    if (C.MemoryArgument == 0)
      return X86SystemStateLayout{1, 2, {8, 2}, 0, true};
    return X86SystemStateLayout{4, 2, {2, 2}, 2, true};
  case K::LockedBit:
    if ((Width != 2 && Width != 4 && Width != 8) ||
        (TargetArch == Arch::X86 && Width == 8))
      return std::nullopt;
    return X86SystemStateLayout{1, 2, {8, Width}, 0, true};
  case K::LockedLogic:
    if ((Width != 1 && Width != 2 && Width != 4 && Width != 8) ||
        (TargetArch == Arch::X86 && Width == 8))
      return std::nullopt;
    // PF and ZF occupy separate bytes of a word; SF is the upper flag byte.
    // No unlocked read is used to reconstruct the transaction's result.
    return X86SystemStateLayout{4, 2, {8, Width}, 2, true};
  case K::ShadowWrite:
  case K::DirectStore:
    if ((Width != 4 && Width != 8) || (TargetArch == Arch::X86 && Width != 4))
      return std::nullopt;
    return X86SystemStateLayout{0, 2, {8, Width}};
  case K::StreamStore128:
    if (Width != 16)
      return std::nullopt;
    return X86SystemStateLayout{0, 2, {8, 16}};
  case K::Enqueue:
    // Non-long-mode ES bases and limits need an explicit segment contract.
    if (TargetArch == Arch::X86)
      return std::nullopt;
    return X86SystemStateLayout{1, 2, {8, 8}, 0, true};
  case K::DirectStore64B:
    if (TargetArch == Arch::X86)
      return std::nullopt;
    return X86SystemStateLayout{0, 2, {8, 8}};
  case K::WriteMsr:
    // ECX selects the MSR; EAX and EDX supply its low and high halves.
    return X86SystemStateLayout{0, 3, {4, 4, 4}};
  case K::MsrList:
    if (TargetArch == Arch::X86)
      return std::nullopt;
    // Two linear table addresses and a read/write mask. The instruction owns
    // every table access and restartable partial completion in RCX.
    return X86SystemStateLayout{8, 3, {8, 8, 8}, 8};
  }
  return std::nullopt;
}

inline uint16_t x86SystemStateWidth(Intrinsic Id,
                                    const X86SystemStateShape &Shape) {
  switch (x86SystemStateContract(Id).Kind) {
  case X86SystemStateKind::LockedBit:
  case X86SystemStateKind::LockedLogic:
  case X86SystemStateKind::ShadowWrite:
  case X86SystemStateKind::DirectStore:
  case X86SystemStateKind::StreamStore128:
    return Shape.InputSizes[1];
  case X86SystemStateKind::WriteBase:
  case X86SystemStateKind::ShadowAdvance:
  case X86SystemStateKind::InvalidateBroadcast:
  case X86SystemStateKind::TlbSync:
    return Shape.InputSizes[0];
  case X86SystemStateKind::AccessRights:
    return Shape.OutputSize / 2;
  default:
    return Shape.OutputSize;
  }
}

inline uint16_t x86SystemStateMemoryBytes(Intrinsic Id, uint16_t Width) {
  switch (x86SystemStateContract(Id).Kind) {
  case X86SystemStateKind::FarCall:
    return Id == Intrinsic::X86FarCall16 ? 4 : 6;
  case X86SystemStateKind::LoadSS:
  case X86SystemStateKind::FarJump:
    return 6;
  case X86SystemStateKind::Monitor:
  case X86SystemStateKind::CacheZero:
    // CLZERO owns the containing cache line, whose size is CPU-defined. This
    // carrier must not cause an eager load, an alignment guard or a fixed-size
    // software clear of bytes starting at the possibly unaligned address.
    return 1;
  case X86SystemStateKind::LockedBit:
  case X86SystemStateKind::LockedLogic:
  case X86SystemStateKind::ShadowWrite:
  case X86SystemStateKind::DirectStore:
  case X86SystemStateKind::StreamStore128:
    return Width;
  case X86SystemStateKind::Enqueue:
  case X86SystemStateKind::DirectStore64B:
    return 64;
  case X86SystemStateKind::MsrList:
    // A table entry, not an unconditional access to the whole table. Sparse
    // and empty masks must not cause eager loads or page/alignment checks.
    return 8;
  case X86SystemStateKind::ShadowTokenCarry:
    return 8;
  default:
    return 2;
  }
}

inline bool x86SystemStateShapeIsValid(Intrinsic Id,
                                       const X86SystemStateShape &Shape) {
  const auto C = x86SystemStateContract(Id);
  if ((Shape.ExchangeMask && !x86RegisterExchange(Id)) ||
      (Shape.SegmentedBlockSelector &&
       C.Kind != X86SystemStateKind::SegmentedBlock))
    return false;
  const auto L = x86SystemStateLayout(
      Id, Shape.TargetArch, x86SystemStateWidth(Id, Shape), Shape.selector());
  const auto Ordering = (C.Kind == X86SystemStateKind::LockedLogic ||
                         C.Kind == X86SystemStateKind::LockedBit)
                            ? NdMemoryOrdering::SequentiallyConsistent
                            : NdMemoryOrdering::None;
  if (!L || !Shape.ValidId || Shape.MemoryOrdering != Ordering ||
      !isKnownMemoryAddressSpace(Shape.MemoryAddressSpace) ||
      ((C.MemoryArgument < 0 || C.Kind == X86SystemStateKind::MsrList) &&
       Shape.MemoryAddressSpace != NdMemoryAddressSpace::Default) ||
      Shape.OutputSize != L->OutputSize ||
      (Shape.OutputSize && !Shape.WritableOutput) ||
      Shape.Arguments != L->Arguments)
    return false;
  if (C.Kind == X86SystemStateKind::TransactionAbort &&
      !Shape.TransactionAbortCode)
    return false;
  if (Id == Intrinsic::X86LoadCS &&
      (!Shape.FarImmediate || !*Shape.FarImmediate ||
       *Shape.FarImmediate > UINT16_MAX || (*Shape.FarImmediate & 7)))
    return false;
  if (Id == Intrinsic::X86FarCallImmediate32 &&
      (!Shape.FarImmediate || (*Shape.FarImmediate >> 48)))
    return false;
  for (uint8_t I = 0; I < L->Arguments; ++I)
    if (!Shape.ScalarInputs[I] || Shape.InputSizes[I] != L->InputSizes[I])
      return false;
  return true;
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_X86_X86SYSTEMSTATE_H
