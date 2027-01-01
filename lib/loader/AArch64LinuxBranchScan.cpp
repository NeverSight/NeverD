//===- AArch64LinuxBranchScan.cpp - Arm64 kernel word searches -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxBranchScan.h"

#include "neverd/support/BranchEncoding.h"

#include "llvm/Support/Endian.h"

#include <bit>

#if NEVERD_USE_HIGHWAY
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "AArch64LinuxBranchScan.cpp"
#include "hwy/foreach_target.h"
#include "hwy/highway.h"
HWY_BEFORE_NAMESPACE();
#endif

namespace neverd::linux_arm64 {
#if NEVERD_USE_HIGHWAY
namespace HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;
#endif

namespace {
using namespace branch;
constexpr unsigned WordSize = A64InstructionBytes;
constexpr unsigned Low = A64TestBranchOffset.Low;
constexpr unsigned Buckets = 1u << A64TestBranchOffset.Width;
static_assert(A64ConditionalBranchOffset.Low == Low &&
              A64ConditionalBranchOffset.Width >= A64TestBranchOffset.Width);
static_assert(A64BranchOffset.Low == 0 &&
              A64BranchOffset.Width >= A64TestBranchOffset.Width);

// All immediate branches have the same major opcode. Empty buckets
// hold UINT32_MAX, which cannot match any masked word.
constexpr uint32_t MajorMask = 0x1c000000u;
constexpr uint32_t Major = A64BranchOrLink.Match;
static_assert((A64BranchOrLink.Match & MajorMask) == Major &&
              (A64TestBranch.Match & MajorMask) == Major &&
              (A64CompareBranch.Match & MajorMask) == Major &&
              (A64ConditionalBranch.Match & MajorMask) == Major);

// Search either for a comparison or for possible branch destinations.
// The scalar path handles short ranges, unaccelerated builds and the
// final partial vector. Never read a partial word or past the last lane.
template <bool Compare>
void scan(llvm::ArrayRef<uint8_t> Bytes, uint64_t Base, const uint32_t *Table,
          llvm::function_ref<void(size_t)> Visit) {
  const size_t Words = Bytes.size() / WordSize;
  size_t I = 0;
#if NEVERD_USE_HIGHWAY && HWY_TARGET != HWY_SCALAR
  const hn::CappedTag<uint32_t, 16> D;
  const hn::Repartition<uint8_t, decltype(D)> Data;
  const hn::Rebind<int32_t, decltype(D)> Indices;
  const size_t N = hn::Lanes(D);
  auto PC = hn::Iota(D, uint32_t(Base / WordSize));
  for (; Words >= 16 && I + N <= Words; I += N) {
    auto W = hn::BitCast(D, hn::LoadU(Data, Bytes.data() + I * WordSize));
    if constexpr (std::endian::native == std::endian::big)
      W = hn::ReverseLaneBytes(W);
    auto Match = hn::Eq(W, hn::Set(D, KCFICompare));
    if constexpr (!Compare) {
      const auto Direct = hn::Eq(hn::And(W, hn::Set(D, A64BranchOrLink.Mask)),
                                 hn::Set(D, A64BranchOrLink.Match));
      const auto Bits = hn::IfThenElse(Direct, W, hn::ShiftRight<Low>(W));
      const auto Index = hn::And(hn::Add(PC, Bits), hn::Set(D, Buckets - 1));
      const auto Expected =
          hn::GatherIndex(D, Table, hn::BitCast(Indices, Index));
      const auto Short = hn::Eq(hn::And(W, hn::Set(D, ShortCompareGroup.Mask)),
                                hn::Set(D, ShortCompareGroup.Match));
      Match =
          hn::Or(Short, hn::Eq(hn::And(W, hn::Set(D, MajorMask)), Expected));
      PC = hn::Add(PC, hn::Set(D, uint32_t(N)));
    }
    if (hn::AllFalse(D, Match))
      continue;
    uint8_t Bits[8] = {};
    hn::StoreMaskBits(D, Match, Bits);
    unsigned Mask =
        (unsigned(Bits[0]) | (unsigned(Bits[1]) << 8)) & ((1u << N) - 1);
    for (; Mask; Mask &= Mask - 1)
      Visit((I + std::countr_zero(Mask)) * WordSize);
  }
#endif
  for (; I < Words; ++I) {
    const auto W = llvm::support::endian::read32le(Bytes.data() + I * WordSize);
    if constexpr (Compare) {
      if (W == KCFICompare)
        Visit(I * WordSize);
    } else {
      const auto Bits = A64BranchOrLink.matches(W) ? W : W >> Low;
      if (ShortCompareGroup.matches(W) ||
          (W & MajorMask) == Table[(Base / WordSize + I + Bits) % Buckets])
        Visit(I * WordSize);
    }
  }
}

} // namespace

void scanKernelWords(llvm::ArrayRef<uint8_t> Bytes, uint64_t Base,
                     const uint32_t *Table,
                     llvm::function_ref<void(size_t)> Visit) {
  if (Table)
    scan<false>(Bytes, Base, Table, Visit);
  else
    scan<true>(Bytes, Base, nullptr, Visit);
}

#if NEVERD_USE_HIGHWAY
} // namespace HWY_NAMESPACE
#endif
} // namespace neverd::linux_arm64

#if NEVERD_USE_HIGHWAY
HWY_AFTER_NAMESPACE();
#endif

#if !NEVERD_USE_HIGHWAY || HWY_ONCE
namespace neverd::linux_arm64 {
#if NEVERD_USE_HIGHWAY
HWY_EXPORT(scanKernelWords);
#endif

namespace {
void visitWords(llvm::ArrayRef<uint8_t> Bytes, uint64_t Base,
                const uint32_t *Table, llvm::function_ref<void(size_t)> Visit) {
#if NEVERD_USE_HIGHWAY
  if (Bytes.size() >= 64) {
    HWY_DYNAMIC_DISPATCH(scanKernelWords)(Bytes, Base, Table, Visit);
    return;
  }
  HWY_STATIC_DISPATCH(scanKernelWords)(Bytes, Base, Table, Visit);
#else
  scanKernelWords(Bytes, Base, Table, Visit);
#endif
}
} // namespace

void visitKCFIComparisons(llvm::ArrayRef<uint8_t> Bytes,
                          llvm::function_ref<void(size_t)> Visit) {
  visitWords(Bytes, 0, nullptr, Visit);
}

void BranchTargetFilter::include(uint64_t Address) {
  constexpr unsigned Count = 1u << branch::A64TestBranchOffset.Width;
  if (Buckets.empty())
    Buckets.assign(Count, UINT32_MAX);
  Buckets[(Address / branch::A64InstructionBytes) % Count] =
      branch::A64BranchOrLink.Match;
}

void BranchTargetFilter::visit(
    llvm::ArrayRef<uint8_t> Bytes, uint64_t Base,
    llvm::function_ref<void(uint64_t, uint64_t)> Visit) const {
  if (Buckets.empty() || Base % branch::A64InstructionBytes)
    return;
  visitWords(Bytes, Base, Buckets.data(), [&](size_t Offset) {
    const auto W = llvm::support::endian::read32le(Bytes.data() + Offset);
    const auto Delta = branch::A64BranchOrLink.matches(W)
                           ? std::optional(branch::a64BranchDisplacement(W))
                           : kernelConditionalDisplacement(W);
    if (Delta)
      Visit(Base + Offset, Base + Offset + *Delta);
  });
}
} // namespace neverd::linux_arm64
#endif
