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
#include <vector>

using namespace neverd;

namespace {

LowFunc liftGuard(llvm::ArrayRef<uint32_t> Words, bool WithWrapper = false,
                  unsigned Entry = 0, std::vector<va_t> Starts = {},
                  bool Local = true) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  if (WithWrapper) {
    Kernel->EmbeddedTextStarts = {0x1000, 0x1008, 0x1010};
    Img.addSymbol("do_exit", 0x1010, 4, true);
  }
  if (!Starts.empty()) {
    for (auto Index : Starts) {
      Kernel->EmbeddedTextStarts.push_back(0x1000 + Index * 4);
      Kernel->LocalTextStarts.push_back(Local && Index != 0);
    }
    Kernel->LinkedTextBase = 0x1000;
  }
  Img.Base = 0x1000;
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
  return Builder.build(Img, Dec, 0x1000 + Entry * 4);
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

TEST(AArch64GuardCoverage, LocalCallersBoundNonzeroBitIndices) {
  // x22 = x10 & ((1<<33)-1); ANDS x8,x22,x8; B.EQ done.
  // w0 = CLZ(RBIT(x8)) via x19, used on both sides of a direct call.
  // The first guard's out-of-range edge enters the second guard.
  const std::vector<uint32_t> Loop{
      0x92408156, 0x9ac822e8, 0xea0802c8, 0x54000140, 0xdac00108, 0xdac01113,
      0x2a1303e0, 0x94000007, 0x2a1303e0, 0x94000008, 0xf100827f, 0x91000668,
      0x54fffea3, 0xd65f03c0, 0x7100801f, 0x54000048, 0xd65f03c0, 0x7100801f,
      0x54000048, 0xd65f03c0, 0xffffffff};
  for (unsigned Entry : {14u, 17u}) {
    const auto Lift = [&](const auto &Body, bool Local = true) {
      return liftGuard(Body, false, Entry, {0, 14, 17}, Local);
    };
    const auto Good = Lift(Loop);
    EXPECT_TRUE(Good.hasCompleteLiftCoverage());
    EXPECT_EQ(Good.DecodedInstructionCount, 3u);
    EXPECT_FALSE(Lift(Loop, false).hasCompleteLiftCoverage());
    for (auto [Index, Word] :
         std::initializer_list<std::pair<unsigned, uint32_t>>{
             {0, 0x92408556},  // mask includes bit 33
             {3, 0xd503201f},  // CLZ(0) is 64
             {4, 0xd503201f},  // no RBIT
             {6, 0x2a0303e0},  // the first call takes an unconstrained w3
             {11, 0xaa0103f6}, // clobber x22 on the backedge
         }) {
      auto Bad = Loop;
      Bad[Index] = Word;
      EXPECT_FALSE(Lift(Bad).hasCompleteLiftCoverage())
          << Index << " " << Entry;
    }
  }
}

TEST(AArch64GuardCoverage, AllCallersAndAllEqualityExitsAreRequired) {
  // Two call sites pass 1 and 2. Compare w2 - i with the *same* CSETM
  // for i=1,2,3. Only the last comparison is forced on its incoming path.
  const std::vector<uint32_t> Code{
      0x52800022, 0x94000004, 0x52800042, 0x94000002, 0xd65f03c0, 0xf100001f,
      0x5a9f13f3, 0x51000448, 0x6b13011f, 0x54000041, 0xd65f03c0, 0x2a0203f8,
      0x9400000b, 0x2a1803eb, 0x51000968, 0x6b13011f, 0x54ffff40, 0x94000006,
      0x51000f08, 0x6b13011f, 0x54fffec0, 0x94000002, 0xffffffff, 0xd65f03c0};
  const auto Lift = [](const auto &Body) {
    return liftGuard(Body, false, 5, {0, 5, 23});
  };
  const auto Good = Lift(Code);
  EXPECT_TRUE(Good.hasCompleteLiftCoverage());
  EXPECT_EQ(Good.DecodedInstructionCount, 16u);
  for (auto [Index, Word] :
       std::initializer_list<std::pair<unsigned, uint32_t>>{
           {2, 0x52800062},  // one additional value requires a fourth check
           {2, 0x2a0303e2},  // unknown second input
           {4, 0xd503201f},  // incoming fallthrough
           {9, 0x54000040},  // earlier test reversed
           {13, 0x2a0203eb}, // read caller-saved w2 after a call
           {17, 0x2a0103f3}, // clobber w19
       }) {
    auto Bad = Code;
    Bad[Index] = Word;
    EXPECT_FALSE(Lift(Bad).hasCompleteLiftCoverage()) << Index;
  }
  auto Escaped = Code;
  Escaped.insert(Escaped.end(), {0x1014u, 0u});
  EXPECT_FALSE(Lift(Escaped).hasCompleteLiftCoverage());
  for (uint32_t Reference : {0xffffffb4u,    // PREL32, not an FDE
                             0x10fffda0u,    // ADR x0, callee
                             0x17ffffeeu,    // branch bypassing the entry CMP
                             0x17ffffedu}) { // tail call
    auto Indirect = Code;
    Indirect.push_back(Reference);
    EXPECT_FALSE(Lift(Indirect).hasCompleteLiftCoverage()) << Reference;
  }
  auto Extra = Code;
  Extra.push_back(0x97ffffed); // unaccounted BL to the same entry
  EXPECT_FALSE(Lift(Extra).hasCompleteLiftCoverage());
}

} // namespace
