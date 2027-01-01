//===- AArch64EntryMasks.cpp - Grouped AArch64 entry scans ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64EntryMasks.h"

#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include <algorithm>
#include <bit>

#if NEVERD_USE_HIGHWAY
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "AArch64EntryMasks.cpp"
#include "hwy/foreach_target.h"
#include "hwy/highway.h"
HWY_BEFORE_NAMESPACE();
namespace neverd::func_detect_detail::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

size_t entryMasks(llvm::ArrayRef<uint8_t> Bytes, AArch64EntryMasks &Out) {
#if HWY_TARGET == HWY_SCALAR
  (void)Bytes;
  (void)Out;
  return 0;
#else
  using namespace branch;
  constexpr size_t Words = AArch64EntryMasks::Words;
  constexpr size_t Width = A64InstructionBytes;
  const auto Count =
      std::min(AArch64EntryMasks::Capacity, Bytes.size() / (Words * Width));
  const hn::CappedTag<uint32_t, 16> D;
  const hn::Repartition<uint8_t, decltype(D)> Data;
  const size_t N = hn::Lanes(D);
  if (Words % N)
    return 0;
  const auto bits = [&](auto Matches) -> uint64_t {
    uint8_t Buffer[8] = {};
    hn::StoreMaskBits(D, Matches, Buffer);
    return (unsigned(Buffer[0]) | (unsigned(Buffer[1]) << 8)) & ((1u << N) - 1);
  };
  const auto forward = [](InstructionForm Form, BitField Offset) {
    const auto Sign = uint32_t{1} << (Offset.Low + Offset.Width - 1);
    return InstructionForm{Form.Mask | Sign, Form.Match};
  };
  for (size_t B = 0; B != Count; ++B) {
    uint64_t Calls = 0, Forward = 0, Markers = 0;
    for (size_t I = 0; I != Words; I += N) {
      auto W = hn::BitCast(
          D, hn::LoadU(Data, Bytes.data() + (B * Words + I) * Width));
      if constexpr (std::endian::native == std::endian::big)
        W = hn::ReverseLaneBytes(W);
      const auto matches = [&](InstructionForm Form) {
        return hn::Eq(hn::And(W, hn::Set(D, Form.Mask)),
                      hn::Set(D, Form.Match));
      };
      Calls |= bits(matches(A64BranchLink)) << I;
      Forward |=
          bits(hn::Or(
              matches(
                  forward(A64ConditionalBranch, A64ConditionalBranchOffset)),
              hn::Or(matches(
                         forward(A64CompareBranch, A64ConditionalBranchOffset)),
                     matches(forward(A64TestBranch, A64TestBranchOffset)))))
          << I;
      Markers |= bits(hn::Or(
                     hn::Eq(W, hn::Set(D, aarch64::kBTI_C)),
                     hn::Or(matches(AArch64FramePush), matches(AArch64SignLR))))
                 << I;
    }
    Out.Calls[B] = Calls;
    Out.Forward[B] = Forward;
    Out.Markers[B] = Markers;
  }
  return Count;
#endif
}

} // namespace neverd::func_detect_detail::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();
#endif

#if !NEVERD_USE_HIGHWAY || HWY_ONCE
namespace neverd::func_detect_detail {
#if NEVERD_USE_HIGHWAY
HWY_EXPORT(entryMasks);
#endif

size_t scanAArch64EntryMasks(llvm::ArrayRef<uint8_t> Bytes,
                             AArch64EntryMasks &Out) {
#if NEVERD_USE_HIGHWAY
  return HWY_DYNAMIC_DISPATCH(entryMasks)(Bytes, Out);
#else
  (void)Bytes;
  (void)Out;
  return 0;
#endif
}
} // namespace neverd::func_detect_detail
#endif
