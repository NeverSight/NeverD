//===- AArch64CarryDispatchTests.cpp - Detached code slots ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/support/BinaryEncoding.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <set>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

constexpr va_t Base = 0x32000;
constexpr va_t pc(unsigned Index) { return Base + Index * 4; }

BinaryImage dispatchImage() {
  // A four-slot fragment selected by X9. The first slot is unreachable:
  // the carry bounds the sum to 0..3, and CBZ handles zero separately.
  constexpr uint32_t Words[] = {
      0xd503245f,             //  0: bti c
      0xaa0003e9,             //  1: mov x9, x0
      0x53017c25,             //  2: lsr w5, w1, #1
      0x52800086,             //  3: mov w6, #4
      0x6b0600bf,             //  4: cmp w5, w6
      0x1a86b0a5,             //  5: csel w5, w5, w6, lt
      0xab050129,             //  6: adds x9, x9, x5
      0x4ea11c20,             //  7: mov v0.16b, v1.16b
      0x54000082,             //  8: b.hs 12
      0xd65f03c0,             //  9: ret
      0xd503201f,             // 10: nop
      0xd65f03c0,             // 11: ret
      0x91000447,             // 12: add x7, x2, #1
      0xb4ffff89,             // 13: cbz x9, 9
      0x10000171,             // 14: adr x17, 25
      0xcb090e31,             // 15: sub x17, x17, x9, lsl #3
      0xd61f0220,             // 16: br x17
      0xd503245f, 0x6e0804a0, // 17: bti c; mov v0.d[0], v5.d[0]
      0xd503245f, 0x6e0804a1, // 19
      0xd503245f, 0x6e0804a2, // 21
      0xd503245f, 0x6e0804a3, // 23
      0x17fffff0,             // 25: b 9
  };
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Base = Img.Entry = Base;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedTextStarts = {Base};
  Img.AArch64LinuxKernel = Kernel;
  Segment Text;
  Text.VA = Base;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Size = Text.FileSz = sizeof(Words);
  Text.Data.resize(sizeof(Words));
  for (size_t I = 0; I < std::size(Words); ++I)
    writeLE<uint32_t>(Text.Data.data() + I * 4, Words[I]);
  Img.Segments.push_back(std::move(Text));
  return Img;
}

void patch(BinaryImage &Img, unsigned I, uint32_t Word) {
  writeLE<uint32_t>(Img.Segments.front().Data.data() + I * 4, Word);
}

bool firstSlotPublished(const BinaryImage &Img) {
  Decoder Dec;
  EXPECT_TRUE(Dec.init(Img));
  const auto Entries = FuncDetector().detect(Img, Dec);
  return std::any_of(Entries.begin(), Entries.end(),
                     [](const auto &E) { return E.first == pc(17); });
}

LowFunc lift(const BinaryImage &Img, const std::set<va_t> &Entries = {}) {
  Decoder Dec;
  EXPECT_TRUE(Dec.init(Img));
  Dec.setStrict(true);
  CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  return Builder.build(Img, Dec, Img.Entry);
}

TEST(AArch64CarryDispatch, OnlyNonzeroCarryResultsReachLocalSlots) {
  const auto Img = dispatchImage();
  EXPECT_FALSE(firstSlotPublished(Img));
  const auto F = lift(Img);
  EXPECT_TRUE(F.hasCompleteLiftCoverage());
  ASSERT_EQ(F.JumpTables.size(), 1u);
  const auto &JT = F.JumpTables.front();
  EXPECT_EQ(JT.InsnAddr, pc(16));
  EXPECT_TRUE(JT.OriginalAddressSelector);
  EXPECT_TRUE(JT.StorageRanges.empty());
  ASSERT_EQ(JT.SelectorUseRefs.size(), 1u);
  EXPECT_EQ(JT.SelectorUseRefs.front().ExpectedOpcode, NdOp::INDIR_BR);
  EXPECT_EQ(JT.Targets, (std::vector<va_t>{pc(19), pc(21), pc(23)}));
}

TEST(AArch64CarryDispatch, BrokenLayoutOrSelectorKeepsTheIndirectBranch) {
  constexpr std::pair<unsigned, uint32_t> Broken[] = {
      {2, 0x53007c25},  // zero shift permits negative signed values
      {2, 0x531f7c25},  // too few distinct selector values
      {3, 0x528000a6},  // larger cap
      {5, 0x1a86a0a5},  // CSEL GE
      {6, 0x2b050129},  // ADDS W9 instead of X9
      {7, 0xeb00001f},  // NZCV overwritten
      {8, 0x54000083},  // B.LO
      {12, 0x91000509}, // selector overwritten
      {13, 0x34ffff89}, // CBZ W9 instead of X9
      {15, 0xcb090a31}, // stride four
      {19, 0xd503201f}, // missing BTI
      {22, 0xd65f03c0}, // slot cannot fall through
      {25, 0x17fffff2}, // a different join
  };
  for (const auto &[Index, Word] : Broken) {
    SCOPED_TRACE(Index);
    auto Img = dispatchImage();
    patch(Img, Index, Word);
    const auto F = lift(Img);
    EXPECT_TRUE(F.JumpTables.empty());
    bool Indirect = false;
    for (const auto &Block : F.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Addr == pc(16))
          Indirect |=
              Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::INDIR_CALL;
    EXPECT_TRUE(Indirect);
  }
}

TEST(AArch64CarryDispatch, IndependentEntriesDoNotBorrowTheGuard) {
  auto Img = dispatchImage();
  patch(Img, 10, 0x94000007); // independent BL to first slot
  EXPECT_TRUE(firstSlotPublished(Img));
  EXPECT_TRUE(lift(Img, {pc(21)}).JumpTables.empty());

  Img = dispatchImage();
  patch(Img, 1, 0xb4000162); // CBZ X2, 12 bypasses the carry
  EXPECT_TRUE(lift(Img).JumpTables.empty());

  Img = dispatchImage();
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedTextStarts = {Base, pc(17)};
  Img.AArch64LinuxKernel = Kernel;
  EXPECT_TRUE(firstSlotPublished(Img));
  EXPECT_TRUE(lift(Img).JumpTables.empty());

  Kernel->EmbeddedTextStarts = {Base};
  Kernel->ReplacementRanges = {{pc(21), pc(23)}};
  EXPECT_TRUE(lift(Img).JumpTables.empty());
  Img = dispatchImage();
  Img.DataInCode.insert(pc(22));
  EXPECT_TRUE(lift(Img).JumpTables.empty());
  Img = dispatchImage();
  Img.AArch64LinuxKernel.reset();
  EXPECT_TRUE(lift(Img).JumpTables.empty());
  EXPECT_TRUE(firstSlotPublished(Img));
}

TEST(AArch64CarryDispatch, PhysicalAlternativesAndByteEditsInvalidateProof) {
  auto Img = dispatchImage();
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedTextStarts = {Base};
  Img.AArch64LinuxKernel = Kernel;
  // One complete alt_instr followed by its four-byte replacement. Neither
  // ADDS nor the replacement ADD branches, so the CFG index is empty.
  Kernel->TableStart = pc(26);
  Kernel->TableSize = 12;
  auto &Text = Img.Segments.front();
  Text.Size = Text.FileSz = 30 * 4;
  Text.Data.resize(Text.Size);
  patch(Img, 26, static_cast<uint32_t>(pc(6) - pc(26)));
  patch(Img, 27, static_cast<uint32_t>(pc(29) - pc(27)));
  patch(Img, 28, 0x04040001); // capability 1, old=4, new=4
  patch(Img, 29, 0x8b050129); // ADD X9, X9, X5 (does not set flags)
  EXPECT_TRUE(Kernel->Alternatives.empty());
  EXPECT_TRUE(lift(Img).JumpTables.empty());
  // An empty 0 -> 0 expansion at the same labels owns no code.
  patch(Img, 28, 0x00000001);
  EXPECT_EQ(lift(Img).JumpTables.size(), 1u);
  // Opaque callbacks have no bytes to model. Never treat them as NOPs.
  patch(Img, 26, static_cast<uint32_t>(pc(12) - pc(26)));
  patch(Img, 27, static_cast<uint32_t>(pc(9) - pc(27)));
  patch(Img, 28, 0x00048001);
  EXPECT_TRUE(lift(Img).JumpTables.empty());
  // An unrelated site is safe. A byte edit of the index, guard or fragment
  // invalidates the same proof even if the resulting bytes still look valid.
  patch(Img, 26, static_cast<uint32_t>(pc(10) - pc(26)));
  EXPECT_EQ(lift(Img).JumpTables.size(), 1u);
  for (unsigned I : {3u, 13u, 22u, 27u}) {
    Img.BytePatchRanges = {{pc(I) + 1, 1}};
    EXPECT_TRUE(lift(Img).JumpTables.empty()) << I;
  }
}

} // namespace
