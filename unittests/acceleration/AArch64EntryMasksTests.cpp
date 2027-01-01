//===- AArch64EntryMasksTests.cpp - Grouped entry masks ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64EntryMasks.h"
#include "gtest/gtest.h"

#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/Support/Endian.h"

#if NEVERD_TEST_HIGHWAY
#include "hwy/targets.h"
#endif

#include <algorithm>
#include <iterator>
#include <random>
#include <vector>

using namespace neverd;
using namespace neverd::func_detect_detail;

namespace {
void checkEntryMasks() {
  using namespace branch;
  constexpr size_t Width = A64InstructionBytes;
  constexpr size_t Group = AArch64EntryMasks::Words * Width;
  constexpr size_t Limit = AArch64EntryMasks::Capacity * Group;
  constexpr uint32_t Samples[] = {
      0x94000000, 0x97ffffff, 0x14000000, 0x54000000, 0x54800000, 0x547fffff,
      0x34000020, 0xb5ffff81, 0x36040000, 0xb703ffff, 0xd503233f, 0xd503237f,
      0xd503245f, 0xd50324df, 0xa9bf7bfd, 0xa9bf7bfc, 0xd503201f, 0xd65f03c0};
  std::mt19937 Random(0x41a6);
  auto verify = [&](llvm::ArrayRef<uint8_t> Bytes) {
    AArch64EntryMasks Masks;
    const auto Count = scanAArch64EntryMasks(Bytes, Masks);
#if !NEVERD_TEST_HIGHWAY
    EXPECT_EQ(Count, 0u);
#endif
    if (!Count) {
#if NEVERD_TEST_HIGHWAY && HWY_ARCH_X86
      // The scalar target leaves the complete input to the caller.
      if (Bytes.size() >= Group)
        EXPECT_EQ(hwy::SupportedTargets() & ~HWY_SCALAR, 0);
#endif
      return;
    }
    ASSERT_EQ(Count, std::min(Bytes.size(), Limit) / Group);
    for (size_t B = 0; B != Count; ++B) {
      uint64_t Calls = 0, Forward = 0, Markers = 0;
      for (size_t I = 0; I != AArch64EntryMasks::Words; ++I) {
        const auto W = llvm::support::endian::read32le(Bytes.data() +
                                                       B * Group + I * Width);
        const uint64_t Bit = uint64_t{1} << I;
        if (A64BranchLink.matches(W))
          Calls |= Bit;
        if (a64ConditionalBranchDisplacement(W).value_or(-1) >= 0)
          Forward |= Bit;
        if (isFunctionEntryMarkerWordAArch64(W))
          Markers |= Bit;
      }
      ASSERT_EQ(Masks.Calls[B], Calls);
      ASSERT_EQ(Masks.Forward[B], Forward);
      ASSERT_EQ(Masks.Markers[B], Markers);
    }
  };
  for (size_t Offset = 0; Offset != Width; ++Offset) {
    for (size_t Length : {size_t{0}, Group - 1, Group, Group + 1, Limit - 1,
                          Limit, Limit + Group}) {
      std::vector<uint8_t> Raw(Offset + Length);
      for (size_t I = 0; (I + 1) * Width <= Length; ++I) {
        const auto W = (I % 3) ? Samples[(I + Offset) % std::size(Samples)]
                               : static_cast<uint32_t>(Random());
        llvm::support::endian::write32le(Raw.data() + Offset + I * Width, W);
      }
      verify(llvm::ArrayRef(Raw).drop_front(Offset));
    }
  }
}
} // namespace

TEST(AArch64EntryMasks, ScalarAgreementOnTailsAndUnalignedInput) {
#if NEVERD_TEST_HIGHWAY
  struct Reset {
    ~Reset() { hwy::SetSupportedTargetsForTest(0); }
  } ResetOnExit;
  const auto Targets = hwy::SupportedAndGeneratedTargets();
  ASSERT_FALSE(Targets.empty());
  for (const auto Target : Targets) {
    SCOPED_TRACE(hwy::TargetName(Target));
    hwy::SetSupportedTargetsForTest(Target);
    checkEntryMasks();
  }
#else
  checkEntryMasks();
#endif
}
