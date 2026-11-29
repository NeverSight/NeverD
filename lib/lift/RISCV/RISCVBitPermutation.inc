//===- RISCVBitPermutation.inc - Zbkb bit permutations --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Each mask selects the low half of every pair of adjacent bit groups.
/// The first three stages exchange groups within a byte for BREV8. ZIP and
/// UNZIP use all five stages to spread or gather the bits of two halfwords.
//===----------------------------------------------------------------------===//

struct BitGroupStage {
  unsigned Distance;
  uint64_t LowMask;
};

constexpr BitGroupStage BitGroupStages[] = {
    {1, UINT64_C(0x5555555555555555)},  {2, UINT64_C(0x3333333333333333)},
    {4, UINT64_C(0x0f0f0f0f0f0f0f0f)},  {8, UINT64_C(0x00ff00ff00ff00ff)},
    {16, UINT64_C(0x0000ffff0000ffff)},
};

// Moving the upper 32-bit lane down by 31 interleaves its even bits with
// the even bits of the lower lane.
constexpr unsigned ZipLaneShift = 31;
