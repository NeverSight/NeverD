//===- AArch64LinuxBranchScanTests.cpp - Arm64 kernel word searches -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxBranchScan.h"
#include "gtest/gtest.h"

#include "neverd/support/BranchEncoding.h"

#include "llvm/Support/Endian.h"

#if NEVERD_TEST_HIGHWAY
#include "hwy/targets.h"
#endif

#include <cstdint>
#include <iterator>
#include <optional>
#include <vector>

using namespace neverd;
using namespace neverd::linux_arm64;

namespace {

template <class Test> void checkTargets(Test Run) {
#if NEVERD_TEST_HIGHWAY
  struct Reset {
    ~Reset() { hwy::SetSupportedTargetsForTest(0); }
  } Guard;
  const auto Targets = hwy::SupportedAndGeneratedTargets();
  ASSERT_FALSE(Targets.empty());
  for (const auto Target : Targets) {
    SCOPED_TRACE(hwy::TargetName(Target));
    hwy::SetSupportedTargetsForTest(Target);
    Run();
  }
#else
  Run();
#endif
}

TEST(AArch64LinuxBranchScan, MatchesScalarAtEveryLaneAndTail) {
  constexpr uint64_t Base = 0xffffffc001000000u;
  // Full-range negative and positive displacements in each branch
  // family, including conditions with bit 4 set and unrelated words.
  constexpr uint32_t Words[] = {0x14000000, 0x16000000, 0x95ffffff, 0x97ffffff,
                                0x34000021, 0x35800000, 0xb47fffff, 0xb5ffffff,
                                0x3604001f, 0x3703ffff, 0xb6000000, 0xb707ffe1,
                                0x54800010, 0x547fffff, 0xd65f03c0, 0xd503201f,
                                0x6b11021f, 0x6b11021e, 0x6b11021f};
  std::vector<uint8_t> Storage(4 * 65 + 16);
  checkTargets([&] {
    for (unsigned Bias = 0; Bias != 16; ++Bias) {
      auto *Code = Storage.data() + Bias;
      for (unsigned I = 0; I != 65; ++I)
        llvm::support::endian::write32le(Code + 4 * I,
                                         Words[(I + Bias) % std::size(Words)]);
      BranchTargetFilter Targets;
      std::vector<uint64_t> Expected;
      std::vector<size_t> Comparisons;
      for (size_t N = 0; N <= 4 * 65; ++N) {
        if (N && N % 4 == 0) {
          const auto W = llvm::support::endian::read32le(Code + N - 4);
          if (W == 0x6b11021f)
            Comparisons.push_back(N - 4);
          const auto Delta =
              branch::A64BranchOrLink.matches(W)
                  ? std::optional(branch::a64BranchDisplacement(W))
                  : branch::a64ConditionalBranchDisplacement(W);
          if (Delta) {
            const auto To = Base + N - 4 + *Delta;
            Targets.include(To);
            Expected.push_back(To);
          }
        }
        const llvm::ArrayRef<uint8_t> Bytes(Code, N);
        std::vector<size_t> Found;
        visitKCFIComparisons(Bytes,
                             [&](size_t Offset) { Found.push_back(Offset); });
        EXPECT_EQ(Comparisons, Found) << N;
        std::vector<uint64_t> Hits;
        Targets.visit(Bytes, Base,
                      [&](uint64_t, uint64_t To) { Hits.push_back(To); });
        EXPECT_EQ(Expected, Hits) << N;
      }
    }
  });
}

TEST(AArch64LinuxBranchScan, ShortCompareBranchesUseANineBitDisplacement) {
  constexpr uint64_t Base = 0xffffffc001000000u;
  std::vector<uint8_t> Code(4 * 67 + 3);
  // The surrounding bits must not enter the target bucket. Exercise
  // both signed limits, a fallthrough target, and the scalar tail.
  constexpr uint32_t Forms[] = {0x74c20081, 0xf4020001, 0x75010001, 0xf5018060};
  constexpr int Distances[] = {-1024, -4, 0, 4, 1020};
  std::vector<uint64_t> Expected;
  BranchTargetFilter Targets;
  for (size_t I = 0; I != 67; ++I) {
    const auto Offset = Distances[I % std::size(Distances)];
    const auto Word = (Forms[I % std::size(Forms)] & ~0x3fe0u) |
                      ((uint32_t(Offset / 4) & 0x1ff) << 5);
    llvm::support::endian::write32le(Code.data() + 4 * I, Word);
    const auto To = Base + 4 * I + Offset;
    Targets.include(To);
    Expected.push_back(To);
  }
  checkTargets([&] {
    std::vector<uint64_t> Hits;
    Targets.visit(Code, Base,
                  [&](uint64_t, uint64_t To) { Hits.push_back(To); });
    EXPECT_EQ(Expected, Hits);
  });
}

TEST(AArch64LinuxBranchScan, LowBitsNeverSubstituteForFullDestination) {
  constexpr uint64_t Base = 0x12345000;
  std::vector<uint8_t> Code(132);
  llvm::support::endian::write32le(Code.data(), 0x14004000);     // b .+65536
  llvm::support::endian::write32le(Code.data() + 4, 0x17ffffff); // b .-4
  llvm::support::endian::write32le(Code.data() + 8, 0x14000000); // unrelated
  checkTargets([&] {
    BranchTargetFilter Targets;
    std::vector<uint64_t> Hits;
    std::vector<uint64_t> Sites;
    auto Record = [&](uint64_t Site, uint64_t To) {
      Sites.push_back(Site);
      Hits.push_back(To);
    };
    Targets.visit(Code, Base, Record);
    EXPECT_TRUE(Hits.empty());
    Targets.include(Base);
    Targets.visit(Code, Base + 1, Record);
    EXPECT_TRUE(Hits.empty());
    Targets.visit(Code, Base, Record);
    EXPECT_EQ(Sites, (std::vector<uint64_t>{Base, Base + 4}));
    EXPECT_EQ(Hits, (std::vector<uint64_t>{Base + 65536, Base}));
  });
}

} // namespace
