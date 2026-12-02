//===- SupportWideIntegerTests.cpp - 128-bit bound arithmetic -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/support/WideInteger.h"

#include <cstdint>
#include <random>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

#if defined(__SIZEOF_INT128__)
// The portable words agree with the compiler's own 128-bit integers on the
// sums, differences and orders of 64-bit values that bound arithmetic uses,
// so a build without them (MSVC) decides every bound alike.
TEST(SupportWideInteger, PortableWordsAgreeWithTheNativeType) {
  std::mt19937_64 Random(20261202);
  std::vector<uint64_t> Values = {0,
                                  1,
                                  2,
                                  UINT64_MAX,
                                  UINT64_MAX - 1,
                                  INT64_MAX,
                                  uint64_t(INT64_MIN),
                                  uint64_t(INT64_MIN) + 1};
  for (int I = 0; I < 200; ++I)
    Values.push_back(Random());
  for (const uint64_t A : Values)
    for (const uint64_t B : Values) {
      const int64_t SA = static_cast<int64_t>(A), SB = static_cast<int64_t>(B);
      // Signed and unsigned sources extend as each type does.
      const __int128 NativeSum = __int128(SA) + __int128(B);
      const __int128 NativeDiff = __int128(A) - __int128(SB);
      const PortableWideInt Sum = PortableWideInt(SA) + PortableWideInt(B);
      const PortableWideInt Diff = PortableWideInt(A) - PortableWideInt(SB);
      const std::pair<PortableWideInt, __int128> Bounds[] = {
          {PortableWideInt(0), __int128(0)},
          {PortableWideInt(SA), __int128(SA)},
          {PortableWideInt(B), __int128(B)},
          {PortableWideInt(UINT64_MAX), __int128(UINT64_MAX)},
          {Sum, NativeSum}};
      for (const auto &[Bound, Native] : Bounds) {
        EXPECT_EQ(Sum < Bound, NativeSum < Native);
        EXPECT_EQ(Sum <= Bound, NativeSum <= Native);
        EXPECT_EQ(Diff > Bound, NativeDiff > Native);
        EXPECT_EQ(Diff >= Bound, NativeDiff >= Native);
        EXPECT_EQ(Sum == Bound, NativeSum == Native);
      }
      EXPECT_EQ(static_cast<uint64_t>(Sum), static_cast<uint64_t>(NativeSum));
      // The unsigned view orders the same words without a sign.
      EXPECT_EQ(static_cast<PortableWideUInt>(Diff) <= PortableWideUInt(A),
                static_cast<unsigned __int128>(NativeDiff) <=
                    static_cast<unsigned __int128>(A));
      EXPECT_EQ(static_cast<PortableWideUInt>(Sum) > PortableWideUInt(SB),
                static_cast<unsigned __int128>(NativeSum) >
                    static_cast<unsigned __int128>(SB));
    }
}
#endif

TEST(SupportWideInteger, BoundsHoldPastSixtyFourBits) {
  // A sum past UINT64_MAX stays above it, and a difference below zero
  // stays below it, where 64-bit arithmetic would wrap.
  const PortableWideInt Upper =
      PortableWideInt(UINT64_MAX) + PortableWideInt(1);
  EXPECT_TRUE(Upper > PortableWideInt(UINT64_MAX));
  const PortableWideInt Below =
      PortableWideInt(uint64_t{0}) - PortableWideInt(1);
  EXPECT_TRUE(Below < 0);
  EXPECT_TRUE(static_cast<PortableWideUInt>(Below) >
              PortableWideUInt(UINT64_MAX));
  EXPECT_EQ(static_cast<uint64_t>(Upper), uint64_t{0});
}

} // namespace
