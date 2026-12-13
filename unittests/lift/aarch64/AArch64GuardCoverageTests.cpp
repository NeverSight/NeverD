//===- AArch64GuardCoverageTests.cpp - Reachable switch guards ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/support/BinaryEncoding.h"

#include <initializer_list>
#include <memory>

using namespace neverd;

namespace {

LowFunc liftGuard(std::initializer_list<uint32_t> Words,
                  bool WithWrapper = false) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  if (WithWrapper) {
    Kernel->EmbeddedTextStarts = {0x1000, 0x1008, 0x1010};
    Img.addSymbol("do_exit", 0x1010, 4, true);
  }
  Img.AArch64LinuxKernel = Kernel;
  Segment Text;
  Text.VA = 0x1000;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Size = Text.FileSz = Words.size() * 4;
  Text.Data.resize(Text.Size);
  size_t Offset = 0;
  for (uint32_t Word : Words) {
    writeLE<uint32_t>(Text.Data.data() + Offset, Word);
    Offset += 4;
  }
  Img.Segments.push_back(std::move(Text));
  Decoder Dec;
  EXPECT_TRUE(Dec.init(Img));
  Dec.setStrict(true);
  CFGBuilder Builder;
  return Builder.build(Img, Dec, 0x1000);
}

TEST(AArch64GuardCoverage, BoundaryRequestsProofRatherThanImplyingNoReturn) {
  // BL wrapper; data; wrapper: BL do_exit; data; do_exit: B .
  const auto F = liftGuard(
      {0x94000002, 0xffffffff, 0x94000002, 0xffffffff, 0x14000000}, true);
  EXPECT_TRUE(F.hasCompleteLiftCoverage());
  EXPECT_EQ(F.DecodedInstructionCount, 1u);
  // With a returning wrapper the invalid continuation remains a failure.
  EXPECT_FALSE(
      liftGuard({0x94000002, 0xffffffff, 0xd65f03c0, 0xffffffff, 0x14000000},
                true)
          .hasCompleteLiftCoverage());
}

TEST(AArch64GuardCoverage, UnsignedMaskExcludesOnlyImpossibleDefault) {
  // AND w8,w0,#15; CMP w8,#15; B.HI data; RET. The data word is
  // deliberately not an instruction. It must not acquire semantics.
  const auto F =
      liftGuard({0x12000c08, 0x71003d1f, 0x54000048, 0xd65f03c0, 0xffffffff});
  EXPECT_TRUE(F.hasCompleteLiftCoverage());
  EXPECT_EQ(F.DecodedInstructionCount, 4u);
  EXPECT_EQ(F.LiftedInstructionCount, 4u);

  // Mask allows 16, CMP reads another register, or B.HS includes equality.
  for (auto Words : {
           std::initializer_list<uint32_t>{0x12001008, 0x71003d1f, 0x54000048,
                                           0xd65f03c0, 0xffffffff},
           {0x12000c08, 0x71003d3f, 0x54000048, 0xd65f03c0, 0xffffffff},
           {0x12000c08, 0x71003d1f, 0x54000042, 0xd65f03c0, 0xffffffff},
           // A direct edge into the CMP bypasses the mask.
           {0xb4000041, 0x12000c08, 0x71003d1f, 0x54000048, 0xd65f03c0,
            0xffffffff},
           // MOV w8,w2 replaces the bounded value.
           {0x12000c08, 0x2a0203e8, 0x71003d1f, 0x54000048, 0xd65f03c0,
            0xffffffff},
       })
    EXPECT_FALSE(liftGuard(Words).hasCompleteLiftCoverage());
}

TEST(AArch64GuardCoverage, RequiresABoundOnEveryIncomingPath) {
  // CBZ selects either a masked input or zero before the unsigned guard.
  for (const uint32_t Other : {0x2a1f03e8u, 0x2a0203e8u}) {
    const auto F = liftGuard({0xb4000063, 0x12000c08, 0x14000002, Other,
                              0x71003d1f, 0x54000048, 0xd65f03c0, 0xffffffff});
    EXPECT_EQ(F.hasCompleteLiftCoverage(), Other == 0x2a1f03e8u);
  }
  // CMP X8,#16; B.HS done bounds W8 on the fallthrough. Conversely a
  // W-register comparison cannot constrain the upper half of an X live-in.
  EXPECT_TRUE(liftGuard({0xf100411f, 0x54000062, 0x71003d1f, 0x54000048,
                         0xd65f03c0, 0xffffffff})
                  .hasCompleteLiftCoverage());
  EXPECT_FALSE(liftGuard({0x7100411f, 0x54000062, 0xf1003d1f, 0x54000048,
                          0xd65f03c0, 0xffffffff})
                   .hasCompleteLiftCoverage());
  // W8 does not carry an AND across a normal call.
  EXPECT_FALSE(liftGuard({0x12000c08, 0x94000005, 0x71003d1f, 0x54000048,
                          0xd65f03c0, 0xffffffff, 0xd65f03c0})
                   .hasCompleteLiftCoverage());
  // Inverted condition: only the taken B.LS edge is possible.
  EXPECT_TRUE(
      liftGuard({0x12000c08, 0x71003d1f, 0x54000049, 0xffffffff, 0xd65f03c0})
          .hasCompleteLiftCoverage());
}

TEST(AArch64GuardCoverage, CountedLoopChecksStepBoundAndExit) {
  // A write to n on the backedge invalidates the entry's count proof.
  EXPECT_FALSE(
      liftGuard({0x2a1f03e8, 0x12000c09, 0x11000529, 0x14000004, 0x11000508,
                 0x6b08013f, 0x540000a0, 0x71003d1f, 0x54000088, 0x2a1f03e9,
                 0x17fffffa, 0xd65f03c0, 0xffffffff})
          .hasCompleteLiftCoverage());
  // i = 0; n = (w0 & 15) + 1; do { guard(i); } while (++i != n).
  const auto Loop = [](uint32_t Mask, uint32_t Step, uint32_t Exit) {
    return liftGuard({0x2a1f03e8, Mask, 0x11000529, 0x14000004, Step,
                      0x6b08013f, Exit, 0x71003d1f, 0x54000068, 0x17fffffb,
                      0xd65f03c0, 0xffffffff})
        .hasCompleteLiftCoverage();
  };
  EXPECT_TRUE(Loop(0x12000c09, 0x11000508, 0x54000080));
  EXPECT_FALSE(Loop(0x12001009, 0x11000508, 0x54000080)); // mask 31
  EXPECT_FALSE(Loop(0x12000c09, 0x11000908, 0x54000080)); // i += 2
  EXPECT_FALSE(Loop(0x12000c09, 0x11000508, 0x54000081)); // B.NE
}

} // namespace
