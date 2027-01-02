//===- AArch64GuardCoverageTests.cpp - Reachable switch guards ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/support/BinaryEncoding.h"

#include <initializer_list>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

struct DataPatch {
  unsigned Site;
  uint32_t Word;
  bool Callback = false;
  bool KnownNop = false;
};

LowFunc liftGuard(llvm::ArrayRef<uint32_t> Words, bool WithWrapper = false,
                  unsigned Entry = 0, std::vector<va_t> Starts = {},
                  bool Local = true, std::optional<unsigned> Storage = {},
                  std::optional<unsigned> Callee = {},
                  std::optional<unsigned> EntryWords = {},
                  std::optional<DataPatch> Patch = {}) {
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
  if (EntryWords)
    Img.addSymbol("bounded", Img.Base + 4 * Entry, 4 * *EntryWords, true);
  if (Callee)
    Img.addSymbol("helper", Img.Base + 4 * *Callee,
                  4 * (Words.size() - *Callee), true);
  if (Storage) {
    const auto Address = Img.Base + *Storage * 4;
    Kernel->ReplacementRanges.emplace_back(Address, Address + 4);
    Img.DataInCode.insert(Address);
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
  if (Patch) {
    // The fixture records one non-control update separately from the
    // guarded destination at Storage. As in a real image, there is no
    // LowIR branch selector for such an update.
    const auto Site = Text.VA + 4 * Patch->Site;
    Kernel->TableStart = Text.VA + Offset;
    Kernel->TableSize = 12;
    const auto Replacement = Kernel->TableStart + Kernel->TableSize;
    Kernel->AlternativeSites.emplace_back(Site, Site + 4);
    Text.Size = Text.FileSz = Offset + Kernel->TableSize + 4;
    Text.Data.resize(Text.Size);
    auto *Record = Text.Data.data() + Offset;
    writeLE<uint32_t>(Record, static_cast<uint32_t>(Site - Kernel->TableStart));
    writeLE<uint32_t>(Record + 4, Kernel->TableSize - 4);
    writeLE<uint16_t>(Record + 8, Patch->Callback ? 0x8002 : 2);
    Record[10] = 4;
    Record[11] = Patch->Callback ? 0 : 4;
    writeLE<uint32_t>(Record + 12, Patch->Word);
    if (Patch->KnownNop)
      Kernel->NopCallback = {Replacement, 4};
  }
  Img.Segments.push_back(std::move(Text));
  Decoder Dec;
  EXPECT_TRUE(Dec.init(Img));
  Dec.setStrict(true);
  CFGBuilder Builder;
  return Builder.build(Img, Dec, 0x1000 + Entry * 4);
}

TEST(AArch64GuardCoverage, ShiftedPrivateSpillProvesUpperWord) {
  // LDRB W14,[X1]; STR X14,[SP,#8]; BL helper; optional overwrite;
  // LDR X11,[SP,#8]; LSR X8,X11,#4; CMP W8,#3; B.HI done. The table
  // reads all of X8. Only the byte source proves W8 and X8 agree.
  const auto Lift = [](uint32_t Source, uint32_t Arg, uint32_t Overwrite,
                       std::optional<DataPatch> Patch = {}) {
    return liftGuard({0xf81e0ffe, Source,     0xf90007ee, Arg,
                      0x94000012, 0xb4000043, Overwrite,  0xf94007eb,
                      0xd344fd68, 0x71000d1f, 0x54000148, 0x1000018a,
                      0x1000008b, 0x38686949, 0x8b09096b, 0xd61f0160,
                      0x14000004, 0x14000003, 0x14000002, 0x14000001,
                      0xf84207fe, 0xd65f03c0, 0xd65f03c0, 0x03020100},
                     false, 0, {}, true, {}, {}, {}, Patch);
  };
  constexpr uint32_t Byte = 0x3940002e, Zero = 0xaa1f03e0, Nop = 0xd503201f;
  for (const auto &F : {Lift(Byte, Zero, Nop),
                        Lift(Byte, Zero, 0xf9000be2)}) { // STR X2,[SP,#16]
    ASSERT_EQ(F.JumpTables.size(), 1u);
    EXPECT_EQ(F.JumpTables.front().Targets,
              (std::vector<va_t>{0x1040, 0x1044, 0x1048, 0x104c}));
  }
  EXPECT_TRUE(Lift(0xf940002e, Zero, Nop).JumpTables.empty()); // LDR X14
  EXPECT_TRUE(Lift(Byte, 0x910023e0, Nop).JumpTables.empty()); // X0 = SP+8
  EXPECT_TRUE(
      Lift(Byte, Zero, 0xf90007e2).JumpTables.empty()); // STR X2,[SP,#8]
  EXPECT_TRUE(
      Lift(Byte, Zero, 0xb9000fe2).JumpTables.empty()); // STR W2,[SP,#12]
  EXPECT_TRUE(
      Lift(Byte, Zero, Nop, DataPatch{1, 0xf940002e}).JumpTables.empty());
}

TEST(AArch64GuardCoverage, CheckedBreakKeepsOnlyAPrivateDispatchSpill) {
  // Save zero-extended W0 at SP+8; check and call X8; compare W10 after
  // reloading X10. A stale upper word could select outside this table.
  const std::vector<uint32_t> Code = {
      0xf81e0ffe, 0x2a0003ee, 0xf90007ee, 0xd538d089, // MRS X9,TPIDR_EL1
      0xaa0103e8, 0x528001d1, 0xb85fc110, 0x6b11021f, 0x54000040, 0xd4304500,
      0xd63f0100, 0xf94007ea, // BRK, BLR, LDR
      0x71000d5f, 0x54000148, 0x1000016b, 0x10000008, 0xb8aa7969, 0x8b090108,
      0xd61f0100, 0x14000004, 0x14000003, 0x14000002, 0x14000001, 0xf84207fe,
      0xd65f03c0, 16,         20,         24,         28};
  const auto Patched = [&](DataPatch Patch) {
    return liftGuard(Code, false, 0, {}, true, {}, {}, {}, Patch);
  };
  const auto HasCheckedBreak = [](const LowFunc &F) {
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (isLinuxCFIBreak(Op))
          return true;
    return false;
  };
  for (const auto &F : {liftGuard(Code), Patched({3, 0xd53cd049}),
                        Patched({19, 0xd503201f})}) { // case after dispatch
    EXPECT_TRUE(HasCheckedBreak(F));
    EXPECT_TRUE(F.hasCompleteLiftCoverage());
    ASSERT_EQ(F.JumpTables.size(), 1u);
    EXPECT_EQ(F.JumpTables.front().Targets,
              (std::vector<va_t>{0x104c, 0x1050, 0x1054, 0x1058}));
  }
  EXPECT_TRUE(Patched({3, 0xd53cd04a}).JumpTables.empty()); // different Rt
  EXPECT_TRUE(Patched({3, 0xd53cd049, true}).JumpTables.empty()); // callback
  EXPECT_TRUE(Patched({3, 0xf90007e0}).JumpTables.empty()); // STR X0,[SP,#8]
  for (unsigned I : {7u, 8u, 9u, 10u})
    EXPECT_FALSE(HasCheckedBreak(Patched({I, 0xd503201f}))) << I;
  auto Bad = Code;
  Bad[1] = 0xaa0003ee; // MOV X14,X0 leaves the high word unbounded.
  EXPECT_TRUE(liftGuard(Bad).JumpTables.empty());
  Bad = Code;
  Bad[5] = 0x910023f1; // The type input X17 exposes SP+8 to the handler.
  EXPECT_TRUE(liftGuard(Bad).JumpTables.empty());
}

TEST(AArch64GuardCoverage, RepeatedFieldAcrossCompareJoinUsesItsGuard) {
  // UBFX W8,W1,#24,#5; CBZ X2,cmp; NOP; cmp: CMP W8,#3; B.HI done;
  // UBFX X8,X1,#24,#5; four-slot byte table. No other slots exist.
  const auto Lift = [](uint32_t Arm, uint32_t Field,
                       std::optional<DataPatch> Patch = {}) {
    return liftGuard({0x53187028, 0xb4000042, Arm, 0x71000d1f, 0x54000168,
                      Field, 0x1000014a, 0x1000008b, 0x38686949, 0x8b09096b,
                      0xd61f0160, 0xd503201f, 0xd65f03c0, 0xd65f03c0,
                      0xd65f03c0, 0xd65f03c0, 0x03020100},
                     false, 0, {}, true, {}, {}, {}, Patch);
  };
  const auto F = Lift(0xd503201f, 0xd3587028);
  ASSERT_EQ(F.JumpTables.size(), 1u);
  EXPECT_EQ(F.JumpTables.front().Targets,
            (std::vector<va_t>{0x102c, 0x1030, 0x1034, 0x1038}));
  // MOV X1,X5 on one arm, or a different field: the CMP is no proof.
  EXPECT_TRUE(Lift(0xaa0503e1, 0xd3587028).JumpTables.empty());
  EXPECT_TRUE(Lift(0xd503201f, 0xd3597428).JumpTables.empty());
  // Installing MOV W1,W5 on the fallthrough arm separates the two
  // extracts. The same update in the first case cannot reach either one.
  EXPECT_TRUE(Lift(0xd503201f, 0xd3587028, DataPatch{2, 0x2a0503e1})
                  .JumpTables.empty());
  const auto Case = Lift(0xd503201f, 0xd3587028, DataPatch{11, 0x2a0503e1});
  ASSERT_EQ(Case.JumpTables.size(), 1u);
  EXPECT_EQ(Case.JumpTables.front().Targets, F.JumpTables.front().Targets);
}

TEST(AArch64GuardCoverage, RepeatedFieldThroughPostGuardWordCopy) {
  // An 8-bit mask covers 256 indices, but only four pass the guard.
  const auto Lift = [](uint32_t Copy, uint32_t Field,
                       uint32_t Before = 0xd503201f,
                       std::optional<DataPatch> Patch = {}) {
    return liftGuard(
        {0x53105c28, 0x71000d1f, 0x540001c8, // UBFX W8,W1,16,8; CMP; B.HI
         Before, Copy, 0x1000018a, Field,    // MOV W8,W1; ADR; UBFX X9,X8,16,8
         0x52800088, 0x1000008b, 0x3869694c, 0x8b0c096b, 0xd61f0160, 0xd65f03c0,
         0xd65f03c0, 0xd65f03c0, 0xd65f03c0, 0xd65f03c0, 0x03020100},
        false, 0, {}, true, {}, {}, {}, Patch);
  };
  for (auto [Copy, Field] :
       {std::pair{0x2a0103e8u, 0xd3505d09u},    // MOV W8,W1
        std::pair{0x2a0103e5u, 0xd3505ca9u},    // MOV W5,W1
        std::pair{0xaa0103e8u, 0xd3505d09u}}) { // MOV X8,X1
    auto F = Lift(Copy, Field);
    ASSERT_EQ(F.JumpTables.size(), 1u);
    EXPECT_EQ(F.JumpTables.front().Targets,
              (std::vector<va_t>{0x1030, 0x1034, 0x1038, 0x103c}));
    // A patch before the copy can change its source without changing the
    // branch. Once X9 holds the final field, a write to W8 is harmless.
    EXPECT_TRUE(Lift(Copy, Field, 0xd503201f, DataPatch{3, 0x2a0503e1})
                    .JumpTables.empty());
    auto Dead = Lift(Copy, Field, 0xd503201f, DataPatch{7, 0x2a0503e8});
    ASSERT_EQ(Dead.JumpTables.size(), 1u);
    EXPECT_EQ(Dead.JumpTables.front().Targets, F.JumpTables.front().Targets);
  }
  // Different register, different field, or a write to the source.
  EXPECT_TRUE(Lift(0x2a0503e8, 0xd3505d09).JumpTables.empty());
  EXPECT_TRUE(Lift(0x2a0103e8, 0xd3516109).JumpTables.empty());
  EXPECT_TRUE(Lift(0x2a0103e8, 0xd3505d09, 0x2a0203e1).JumpTables.empty());
  EXPECT_TRUE(Lift(0x2a0103e8, 0xd3505d09, 0xd503201f, DataPatch{4, 0x2a0503e8})
                  .JumpTables.empty());
}

TEST(AArch64GuardCoverage, RepeatedFieldWithOutOfLineSourceUpdate) {
  // The successful compare reaches the copy through an out-of-line block
  // after all four cases. Neither a scan between the two UBFX instructions
  // nor a check of just their own blocks sees the update.
  const auto Lift = [](uint32_t Update, std::optional<DataPatch> Patch = {}) {
    return liftGuard(
        {0x53105c28, 0x71000d1f, 0x540001c8, 0x1400000e, // B to Update
         0x2a0103e8, 0x100001ca, 0xd3505d09, 0x52800088, 0x1000008b, 0x3869694c,
         0x8b0c096b, 0xd61f0160, 0xd65f03c0, 0xd65f03c0, 0xd65f03c0, 0xd65f03c0,
         0xd65f03c0, Update,     0x17fffff2, // B back to MOV W8,W1
         0x03020100},
        false, 0, {}, true, {}, {}, {}, Patch);
  };
  constexpr uint32_t Nop = 0xd503201f, Move = 0x2a0503e1; // MOV W1,W5
  const auto F = Lift(Nop);
  ASSERT_EQ(F.JumpTables.size(), 1u);
  EXPECT_EQ(F.JumpTables.front().Targets,
            (std::vector<va_t>{0x1030, 0x1034, 0x1038, 0x103c}));
  EXPECT_TRUE(Lift(Move).JumpTables.empty());
  EXPECT_TRUE(Lift(Nop, DataPatch{17, Move}).JumpTables.empty());
}

TEST(AArch64GuardCoverage, EqualWBoundsOnBothIncomingCopyEdges) {
  // Two nested loops. The taken B.LS and the fallthrough of B.HI each
  // establish W26 <= 3 before MOV W8,W26. The table has exactly four slots.
  const auto Lift = [](uint32_t Taken, uint32_t Compare,
                       std::optional<DataPatch> Patch = {}) {
    return liftGuard(
        {0xaa1f03fa, 0xb940005c, 0x3400027c, 0xb4000080, 0x71000f5f, Taken,
         0x1400000d, Compare,    0x54000168, 0x2a1a03e8, 0x1000020a, 0x1000008b,
         0x38686949, 0x8b09096b, 0xd61f0160, 0x14000004, 0x14000003, 0x14000002,
         0x14000001, 0x7100079c, 0x54fffde1, 0x9100075a, 0xeb02035f, 0x54fffd4b,
         0xd65f03c0, 0xd65f03c0, 0x03020100},
        false, 0, {}, true, {}, {}, {}, Patch);
  };
  const auto F = Lift(0x54000089, 0x71000f5f);
  ASSERT_EQ(F.JumpTables.size(), 1u);
  EXPECT_EQ(F.JumpTables.front().Targets,
            (std::vector<va_t>{0x103c, 0x1040, 0x1044, 0x1048}));
  EXPECT_TRUE(Lift(0x14000004, 0x71000f5f).JumpTables.empty()); // B join
  EXPECT_TRUE(Lift(0x54000088, 0x71000f5f).JumpTables.empty()); // B.HI join
  EXPECT_TRUE(Lift(0x54000089, 0x71000c3f).JumpTables.empty()); // CMP W1
  EXPECT_TRUE(Lift(0x54000089, 0x71000f5f, DataPatch{7, 0x71000c3f})
                  .JumpTables.empty());
}

TEST(AArch64GuardCoverage, MaskedTakenEdgeSkipsTheAdjacentTailCall) {
  // AND W15,W0,#15; CMP W15,#15; B.LS local; B other_function.
  // Inverting the range check must not turn its unreachable default
  // into a call that consumes an uninitialized W1 from another function.
  const auto Lift = [](uint32_t Mask, uint32_t Compare,
                       std::optional<DataPatch> Patch = {},
                       uint32_t First = 0xd503201f) {
    return liftGuard({First, Mask, Compare, 0x54000049, 0x14000003, 0x2a0f03e0,
                      0xd65f03c0, 0x12000c20, 0xd65f03c0},
                     false, 0, {}, true, {}, 7, 7, Patch);
  };
  const auto CallsNeighbor = [](const LowFunc &F) {
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
            Op.Inputs[0].Offset == 0x101c)
          return true;
    return false;
  };
  constexpr uint32_t Mask = 0x12000c0f;
  constexpr uint32_t Compare = 0x71003dff;
  const auto Valid = Lift(Mask, Compare);
  EXPECT_TRUE(Valid.hasCompleteLiftCoverage());
  EXPECT_EQ(Valid.DecodedInstructionCount, 6u);
  EXPECT_FALSE(CallsNeighbor(Valid));
  // A larger domain, an independent way into CMP, or an alternative
  // changing the value leaves that very same transfer reachable.
  EXPECT_TRUE(CallsNeighbor(Lift(0x1200100f, Compare)));
  EXPECT_TRUE(CallsNeighbor(Lift(Mask, 0x710039ff)));
  EXPECT_TRUE(CallsNeighbor(Lift(Mask, Compare, {}, 0x34000042)));
  EXPECT_TRUE(CallsNeighbor(Lift(Mask, Compare, DataPatch{1, 0x1200100f})));
  // The default may also have a genuine incoming edge from before AND.
  EXPECT_TRUE(CallsNeighbor(Lift(Mask, Compare, {}, 0x34000082)));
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
  // A path bypassing the terminal call still reaches the undecodable word.
  EXPECT_FALSE(liftGuard({0x94000002, 0xffffffff, 0xb4000060, 0x94000001,
                          0x14000000, 0xffffffff},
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

TEST(AArch64GuardCoverage, DecodableReplacementIsNotAFunctionDefault) {
  // Even MOV; RET is foreign if it belongs to another site's alternative.
  // The metadata requests a value proof, never a cut at the storage label.
  const auto Lift = [](uint32_t Mask) {
    return liftGuard(
        {Mask, 0x71003d1f, 0x54000048, 0xd65f03c0, 0x528000e0, 0xd65f03c0},
        false, 0, {}, true, 4);
  };
  const auto Bounded = Lift(0x12000c08); // w8 = w0 & 15
  EXPECT_TRUE(Bounded.hasCompleteLiftCoverage());
  EXPECT_EQ(Bounded.DecodedInstructionCount, 4u);
  const auto Other = Lift(0x12001008); // w8 = w0 & 31
  EXPECT_TRUE(Other.hasCompleteLiftCoverage());
  EXPECT_EQ(Other.DecodedInstructionCount, 6u);
}

TEST(AArch64GuardCoverage, BiasedLengthRequiresNonzeroAndAnUpperBound) {
  // TST w2,#3; B.EQ done; CMP w2,#13; B.LO guard.
  // loop: SUB w2,w2,#12; CMP w2,#12; B.HI loop.
  // guard: SUB w11,w2,#1; CMP w11,#11; B.HI foreign.
  // The adds and EOR between tests and branches preserve NZCV and w2.
  const auto Count = [](uint32_t Zero, uint32_t Ordered, uint32_t Step,
                        uint32_t Latch) {
    return liftGuard({0x7200045f, 0x110004c6, Zero, 0x7100345f, Ordered,
                      0x540000a3, Step, 0x7100305f, Latch, 0x54ffffa8,
                      0x5100044b, 0x71002d7f, 0x54000048, 0xd65f03c0,
                      0x528000e0, 0xd65f03c0},
                     false, 0, {}, true, 14)
        .DecodedInstructionCount;
  };
  EXPECT_EQ(Count(0x54000160, 0x11000cc6, 0x51003042, 0x4a0700c6), 14u);
  // Admit zero; overwrite the tested register; allow subtraction to
  // produce zero; or change NZCV after the comparison. Retain both arms.
  EXPECT_EQ(Count(0x54000161, 0x11000cc6, 0x51003042, 0x4a0700c6), 16u);
  EXPECT_EQ(Count(0x54000160, 0x11000cc2, 0x51003042, 0x4a0700c6), 16u);
  EXPECT_EQ(Count(0x54000160, 0x11000cc6, 0x51003442, 0x4a0700c6), 16u);
  EXPECT_EQ(Count(0x54000160, 0x11000cc6, 0x51003042, 0x710030df), 16u);
}

TEST(AArch64GuardCoverage, CarryIntervalSurvivesOnlyPreservedInputs) {
  // SUB w8,w21,#21; CMN w8,#20; B.LO fail admits w21 in [1,20].
  // Across a direct call, both edges of CBZ must keep the same value
  // until SUB w8,w21,#1; CMP w8,#19; B.HI foreign.
  const auto Count = [](unsigned Reg, uint32_t Compare, uint32_t Join,
                        uint32_t Callee = 0xd65f03c0) {
    return liftGuard({0x51005408 | Reg << 5, Compare, 0x540000e3, 0x94000009,
                      0x34000040, Join, 0x51000408 | Reg << 5, 0x71004d1f,
                      0x54000048, 0xd65f03c0, 0x528000e0, 0xd65f03c0, Callee,
                      0xd65f03c0},
                     false, 0, {}, true, 10, 12)
        .DecodedInstructionCount;
  };
  EXPECT_EQ(Count(21, 0x3100511f, 0x11000400), 10u);
  EXPECT_EQ(Count(1, 0x3100511f, 0x11000400), 12u);  // caller-saved
  EXPECT_EQ(Count(21, 0x3100551f, 0x11000400), 12u); // CMN #21 admits 0
  EXPECT_EQ(Count(21, 0x3100511f, 0x11000415), 12u); // one arm writes W21
  // Assembly helpers need not implement the normal callee-save contract.
  EXPECT_EQ(Count(21, 0x3100511f, 0x11000400, 0x2a1f03f5), 12u); // W21 = 0
  EXPECT_EQ(Count(21, 0x3100511f, 0x11000400, 0xd61f0200), 12u); // BR X16
}

TEST(AArch64GuardCoverage, CalleeMustRestoreTheSamePrivateSlotOnEveryReturn) {
  // A one-based switch guard covers W21 across a BL. The helper overwrites
  // X21 between STP X21,LR,[SP,#-16]! and LDP X21,LR,[SP],#16.
  const auto Count = [](uint32_t Body, uint32_t Save = 0xa9bf7bf5,
                        uint32_t Restore = 0xa8c17bf5) {
    return liftGuard({0x510056a8, 0x3100511f, 0x540000e3, 0x94000009,
                      0x34000040, 0x11000400, 0x510006a8, 0x71004d1f,
                      0x54000048, 0xd65f03c0, 0x528000e0, 0xd65f03c0, Save,
                      0xaa0003f5, Body, Restore, 0xd65f03c0},
                     false, 0, {}, true, 10, 12)
        .DecodedInstructionCount;
  };
  EXPECT_EQ(Count(0xd503201f), 10u);
  EXPECT_EQ(Count(0x39001fe1), 12u);             // STRB W1,[SP,#7]
  EXPECT_EQ(Count(0xb4000040), 12u);             // CBZ X0 skips the restore
  EXPECT_EQ(Count(0x910003e2), 12u);             // SP escapes in X2
  EXPECT_EQ(Count(0xd503201f, 0xa9bf7bf6), 12u); // saved X22
  EXPECT_EQ(Count(0xd503201f, 0xa9bf7bf5, 0xa8c17bf6), 12u); // restored X22
}

TEST(AArch64GuardCoverage, DataPatchesCanInvalidateMaskAndLatchBounds) {
  // The retained guard enters valid foreign bytes if the mask widens
  // or the induction no longer increments by exactly one.
  const auto Mask = [](DataPatch Patch) {
    return liftGuard({0xd503201f, 0x12000c08, 0x71003d1f, 0x54000048,
                      0xd65f03c0, 0x528000e0, 0xd65f03c0},
                     false, 0, {}, true, 5, {}, {}, Patch)
        .DecodedInstructionCount;
  };
  EXPECT_EQ(Mask({0, 0x52800008}), 5u); // W8 killed by the AND
  EXPECT_EQ(Mask({1, 0x12001008}), 7u); // AND W8,W0,#31
  const auto Loop = [](DataPatch Patch) {
    return liftGuard({0x2a1f03e8, 0x12000c09, 0x11000529, 0x14000004,
                      0x11000508, 0x6b08013f, 0x54000080, 0x71003d1f,
                      0x54000068, 0x17fffffb, 0xd65f03c0, 0x528000e0,
                      0xd65f03c0},
                     false, 0, {}, true, 11, {}, {}, Patch)
        .DecodedInstructionCount;
  };
  EXPECT_EQ(Loop({1, 0x12001009}), 13u); // mask 31
  EXPECT_EQ(Loop({4, 0x11000908}), 13u); // i += 2
}

TEST(AArch64GuardCoverage, DataPatchesCanInvalidateACrossCallBound) {
  // The same W21 interval as above, with a DSB in the helper. A data-only
  // alternative has no CFG selector, even when it rewrites W21.
  const auto Count = [](DataPatch Patch) {
    return liftGuard({0x510056a8, 0x3100511f, 0x540000e3, 0x94000009,
                      0x34000040, 0x11000400, 0x510006a8, 0x71004d1f,
                      0x54000048, 0xd65f03c0, 0x528000e0, 0xd65f03c0,
                      0xd5033f9f, 0xd65f03c0},
                     false, 0, {}, true, 10, 12, {}, Patch)
        .DecodedInstructionCount;
  };
  for (unsigned Site : {5u, 12u}) {
    EXPECT_EQ(Count({Site, 0x52800015}), 12u); // MOV W21,#0
    EXPECT_EQ(Count({Site, 0x52800001}), 10u); // MOV W1,#0
  }
  EXPECT_EQ(Count({0, 0x51005aa8}), 12u);              // SUB W8,W21,#22
  EXPECT_EQ(Count({12, 0xd65f03c0, true}), 12u);       // unknown callback
  EXPECT_EQ(Count({12, 0xd65f03c0, true, true}), 10u); // DSB -> NOP
  // A replacement store into the private save can alter the returned X21.
  const auto Slot = liftGuard(
      {0x510056a8, 0x3100511f, 0x540000e3, 0x94000009, 0x34000040, 0x11000400,
       0x510006a8, 0x71004d1f, 0x54000048, 0xd65f03c0, 0x528000e0, 0xd65f03c0,
       0xa9bf7bf5, 0xaa0003f5, 0xd503201f, 0xa8c17bf5, 0xd65f03c0},
      false, 0, {}, true, 10, 12, {}, DataPatch{14, 0x39001fe1});
  EXPECT_EQ(Slot.DecodedInstructionCount, 12u);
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

TEST(AArch64GuardCoverage, PrivateCallsBoundAnUnguardedTableAtEntry) {
  // The callers supply set-bit positions 0..2. The callee starts with
  // MOV W8,W0 and dispatches using signed offsets from ADR X10, .
  const std::vector<uint32_t> Code{
      0x92400956, 0x9ac822e8, 0xea0802c8, 0x540000c0, 0xdac00108, 0xdac01113,
      0x2a1303e0, 0x94000003, 0xd503201f, 0xd65f03c0, 0x2a0003e8, 0x90000009,
      0x91017129, 0x1000000a, 0xb8a8792b, 0x8b0b014a, 0xd61f0140, 0x52800020,
      0xd65f03c0, 0x52800040, 0xd65f03c0, 0x52800060, 0xd65f03c0, 16,
      24,         32};
  const auto Lift = [](const auto &Body, bool Local = true,
                       std::optional<DataPatch> Patch = {}) {
    return liftGuard(Body, false, 10, {0, 10}, Local, {}, {}, 13, Patch);
  };
  const auto Good = Lift(Code);
  ASSERT_EQ(Good.JumpTables.size(), 1u);
  EXPECT_TRUE(Good.hasCompleteLiftCoverage());
  EXPECT_EQ(Good.DecodedInstructionCount, 13u);
  EXPECT_EQ(Good.JumpTables.front().Targets,
            (std::vector<va_t>{0x1044, 0x104c, 0x1054}));
  EXPECT_TRUE(Lift(Code, false).JumpTables.empty());
  // A second text entry may start at the table setup even if no
  // instruction directly branches there.
  EXPECT_TRUE(liftGuard(Code, false, 10, {0, 10, 11}, true, {}, {}, 13)
                  .JumpTables.empty());
  EXPECT_TRUE(Lift(Code, true, DataPatch{0, 0x92400d56}).JumpTables.empty());
  EXPECT_TRUE(Lift(Code, true, DataPatch{10, 0x2a0103e8}).JumpTables.empty());

  for (auto [Index, Word] :
       std::initializer_list<std::pair<unsigned, uint32_t>>{
           {0, 0x92400d56},  // the fourth slot is not present
           {0, 0x927f0556},  // bits 1 and 2, not a dense prefix
           {1, 0xb40000c2},  // CBZ skips every definition before BL
           {3, 0xd503201f},  // CLZ(0) is 64
           {6, 0x2a0303e0},  // the only invocation passes unknown W3
           {8, 0x94000002},  // a second invocation passes the first result
           {10, 0x2a0103e8}, // different live-in argument
           {23, 0},          // one arm would re-enter past MOV
       }) {
    auto Bad = Code;
    Bad[Index] = Word;
    EXPECT_TRUE(Lift(Bad).JumpTables.empty()) << Index;
  }

  // A setup instruction can reuse the index register after the load.
  auto LateCopy = Code;
  LateCopy.insert(LateCopy.begin() + 16, 0x2a0103e8); // MOV W8,W1
  LateCopy[12] += 4 << 10;                            // relocate the table
  for (unsigned I = 24; I < LateCopy.size(); ++I)
    LateCopy[I] += 4;
  const auto Late = liftGuard(LateCopy, false, 10, {0, 10}, true, {}, {}, 14);
  ASSERT_EQ(Late.JumpTables.size(), 1u);
  EXPECT_EQ(Late.DecodedInstructionCount, 14u);
  EXPECT_EQ(Late.JumpTables.front().Targets,
            (std::vector<va_t>{0x1048, 0x1050, 0x1058}));

  // A separate direct jump from an independent owner can skip the mask,
  // the nonzero test, or the MOV before the caller reaches its BL.
  for (unsigned Interior : {1u, 2u, 3u, 4u, 5u, 6u, 7u}) {
    auto Bypass = Code;
    const unsigned Foreign = static_cast<unsigned>(Bypass.size());
    Bypass.push_back(0x14000000 | ((Interior - Foreign) & 0x03ffffff));
    EXPECT_TRUE(liftGuard(Bypass, false, 10, {0, 10, Foreign}, true, {}, {}, 13)
                    .JumpTables.empty())
        << "foreign direct edge to " << Interior;
  }
  // The incoming edge to the actual caller entry must remain admissible.
  auto Normal = Code;
  const unsigned Foreign = static_cast<unsigned>(Normal.size());
  Normal.push_back(0x14000000 | ((0 - Foreign) & 0x03ffffff));
  EXPECT_EQ(liftGuard(Normal, false, 10, {0, 10, Foreign}, true, {}, {}, 13)
                .JumpTables.size(),
            1u);

  for (unsigned Interior : {11u, 13u, 14u, 16u}) {
    auto Bypass = Code;
    Bypass.push_back(0x94000000 | ((Interior - Bypass.size()) & 0x03ffffff));
    EXPECT_TRUE(Lift(Bypass).JumpTables.empty()) << Interior;
  }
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

TEST(AArch64GuardCoverage, PrivateGuardsMayStartWithBTI) {
  // Two local switch helpers, each beginning with BTI C; CMP; B.HI.
  // Only the last one borders decodable alternative storage.
  const std::vector<uint32_t> Code{
      0x92408156, 0x9ac822e8, 0xea0802c8, 0x54000140, 0xdac00108, 0xdac01113,
      0x2a1303e0, 0x94000007, 0x2a1303e0, 0x94000009, 0xf100827f, 0x91000668,
      0x54fffea3, 0xd65f03c0, 0xd503245f, 0x7100801f, 0x54000048, 0xd65f03c0,
      0xd503245f, 0x7100801f, 0x54000048, 0xd65f03c0, 0x528000e0, 0xd65f03c0};
  for (unsigned Entry : {14u, 18u}) {
    const auto Lift = [&](const auto &Body, bool Local = true) {
      return liftGuard(Body, false, Entry, {0, 14, 18}, Local, 22);
    };
    const auto Good = Lift(Code);
    EXPECT_TRUE(Good.hasCompleteLiftCoverage());
    EXPECT_EQ(Good.DecodedInstructionCount, 4u);
    EXPECT_GT(Lift(Code, false).DecodedInstructionCount, 4u);
    auto Bad = Code;
    Bad[0] = 0x92408556; // input range now includes bit 33
    EXPECT_GT(Lift(Bad).DecodedInstructionCount, 4u);
    for (unsigned Skip : {1u, 2u}) {
      Bad = Code;
      // A second caller can bypass BTI or the comparison itself.
      Bad.push_back(0x94000000 | ((Entry + Skip - Bad.size()) & 0x03ffffff));
      EXPECT_GT(Lift(Bad).DecodedInstructionCount, 4u);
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
  // A bounded raw Image ends at the final BL, before its type word.
  // Prove that call unreachable just as in the ELF; retain it if an
  // additional caller value is possible.
  const auto Bounded = [](const auto &Body) {
    return liftGuard(Body, false, 5, {0, 5, 23}, true, {}, {}, 17);
  };
  EXPECT_EQ(Bounded(Code).DecodedInstructionCount, 16u);
  auto Wider = Code;
  Wider[2] = 0x52800062;
  EXPECT_EQ(Bounded(Wider).DecodedInstructionCount, 17u);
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

TEST(AArch64GuardCoverage, ComparesAnEarlierFieldBeforeRecomputingIt) {
  const std::vector<uint32_t> Code{
      0x5318652a,             // ubfx w10, w9, #24, #2
      0x34000041,             // cbz w1, test
      0x2a0303e2,             // mov w2, w3
      0x7100055f,             // test: cmp w10, #1
      0x540001e8,             // b.hi default
      0xd358652a,             // ubfx x10, x9, #24, #2
      0x100001cb,             // adr x11, table
      0x1000008c,             // adr x12, base
      0x386a696b,             // ldrb w11, [x11, x10]
      0x8b0b098c,             // add x12, x12, x11, lsl #2
      0xd61f0180,             // br x12
      0x52800140, 0xd65f03c0, // base: mov w0, #10; ret
      0x52800160, 0xd65f03c0, // mov w0, #11; ret
      0x52800180, 0xd65f03c0, // mov w0, #12; ret
      0x528001a0, 0xd65f03c0, // mov w0, #13; ret
      0xd65f03c0,             // default: ret
      0x06040200,             // table: 0, 2, 4, 6
  };
  const auto Check = [&](const std::vector<uint32_t> &Words, size_t Cases) {
    const auto F = liftGuard(Words);
    EXPECT_TRUE(F.hasCompleteLiftCoverage());
    ASSERT_EQ(F.JumpTables.size(), 1u);
    const auto &Table = F.JumpTables.front();
    ASSERT_EQ(Table.Targets.size(), Cases);
    for (size_t I = 0; I < Cases; ++I)
      EXPECT_EQ(Table.Targets[I], 0x102c + 8 * I);
  };
  Check(Code, 2);

  const auto WithoutBound = [&](size_t At, uint32_t Word) {
    SCOPED_TRACE(At);
    SCOPED_TRACE(Word);
    auto Other = Code;
    Other[At] = Word;
    Check(Other, 4);
  };
  WithoutBound(2, 0x2a0003e9); // mov w9, w0 changes the source on one path
  WithoutBound(2, 0x2a0003ea); // mov w10, w0 changes the compared value
  WithoutBound(5, 0xd357612a); // shift by 23
  WithoutBound(5, 0xd358650a); // use x8 instead of x9
  WithoutBound(1, 0x34000081); // bypass the guard
  WithoutBound(1, 0x34000061); // bypass the compare

  auto WideField = Code;
  WideField[0] = 0x531f7d2a; // ubfx w10, w9, #31, #1
  WideField[5] = 0xd35f812a; // ubfx x10, x9, #31, #2 includes bit 32
  Check(WideField, 4);

  auto Other = Code;
  Other[0] = 0xd503201f; // nop
  Other[1] = 0xd503201f; // nop
  Other[2] = 0x53186528; // ubfx w8, w9, #24, #2
  Other[3] = 0x7100051f; // cmp w8, #1
  Check(Other, 2);

  auto Mask = Other;
  Mask[2] = 0x12000528; // and w8, w9, #3
  Mask[5] = 0x9240052a; // and x10, x9, #3
  Check(Mask, 2);
  Mask[5] = 0x9240056a; // and x10, x11, #3
  Check(Mask, 4);

  Other[1] = Other[2];
  Other[2] = Other[3];
  Other[3] = 0x54000208; // b.hi default
  Other[4] = 0x2a0903e8; // mov w8, w9
  Other[5] = 0xd358650a; // ubfx x10, x8, #24, #2
  Check(Other, 2);
  Other[4] = 0x2a0103e8; // mov w8, w1
  Check(Other, 4);
}

TEST(AArch64GuardCoverage, PrivateReloadSurvivesOnlyDisjointWriteArms) {
  // Spill a byte as X14 at SP+48. After BL the store uses either an
  // external pointer or SP+24. The dispatch compares W8 but indexes
  // with the complete X8 reloaded from the spill.
  const std::vector<uint32_t> Code = {
      0xf81b0ffe, 0x3940002e, 0xf9001bee, 0xaa1f03e0, 0x94000015, 0xb4000078,
      0xf9400048, 0x14000002, 0x910063e8, 0xd503201f, 0xb9000102, 0xf9401be8,
      0x71000d1f, 0x54000148, 0x1000018a, 0x1000008b, 0x38686949, 0x8b09096b,
      0xd61f0160, 0x14000004, 0x14000003, 0x14000002, 0x14000001, 0xf84507fe,
      0xd65f03c0, 0xd65f03c0, 0x03020100};
  const auto F = liftGuard(Code);
  ASSERT_EQ(F.JumpTables.size(), 1u);
  EXPECT_EQ(F.JumpTables.front().Targets,
            (std::vector<va_t>{0x104c, 0x1050, 0x1054, 0x1058}));
  const auto Reject = [&](unsigned At, uint32_t Word) {
    auto Bad = Code;
    Bad[At] = Word;
    EXPECT_TRUE(liftGuard(Bad).JumpTables.empty()) << At;
  };
  Reject(1, 0xf940002e); // Incoming X14 can be wide.
  Reject(3, 0x9100c3e0); // Pass SP+48 to BL.
  Reject(6, 0x9100c3e8); // Other arm names the spill.
  Reject(8, 0x9100d3e8); // Overwrite only its high word.
  Reject(9, 0x9100c3e8); // Change X8 after the join.
  EXPECT_TRUE(
      liftGuard(Code, false, 0, {}, true, {}, {}, {}, DataPatch{8, 0x9100c3e8})
          .JumpTables.empty());
}

TEST(AArch64GuardCoverage, PrivateReloadChecksEntireIndexedStore) {
  // X20 is selected from {0,3} or set through W20 to 4. It survives
  // BL, then STR X2,[X8,X9,LSL #3] writes within [SP+8,SP+48).
  // The reload at SP+48 must still have the high word clear.
  const std::vector<uint32_t> Code = {
      0xf81b0ffe, 0x3940002e, 0xf9001bee, 0xb4000098, 0xd280006c, 0x9a8c03f4,
      0x14000002, 0x52800094, 0xaa1f03e0, 0x94000012, 0xaa1403e9, 0x910023e8,
      0xf8297902, 0xf9401be8, 0x71000d1f, 0x54000148, 0x1000018a, 0x1000008b,
      0x38686949, 0x8b09096b, 0xd61f0160, 0x14000004, 0x14000003, 0x14000002,
      0x14000001, 0xf84507fe, 0xd65f03c0, 0xd65f03c0, 0x03020100};
  const auto F = liftGuard(Code);
  ASSERT_EQ(F.JumpTables.size(), 1u);
  EXPECT_EQ(F.JumpTables.front().Targets,
            (std::vector<va_t>{0x1054, 0x1058, 0x105c, 0x1060}));
  const auto Reject = [&](unsigned At, uint32_t Word) {
    auto Bad = Code;
    Bad[At] = Word;
    EXPECT_TRUE(liftGuard(Bad).JumpTables.empty()) << At;
  };
  Reject(4, 0xd28000ac);  // CSEL can choose 5.
  Reject(4, 0xd2e4000c);  // X12 = 1 << 61; scaling overflows.
  Reject(4, 0xaa0b03ec);  // One unbounded CSEL arm.
  Reject(7, 0x528000b4);  // Other predecessor sets W20 to 5.
  Reject(8, 0x9100c3e0);  // BL gets the address of the spill.
  Reject(10, 0x91000689); // ADD X9,X20,#1 after BL.
  Reject(11, 0x910033e8); // Last store straddles the spill.
  EXPECT_TRUE(
      liftGuard(Code, false, 0, {}, true, {}, {}, {}, DataPatch{7, 0x528000b4})
          .JumpTables.empty());
}

TEST(AArch64GuardCoverage, ConditionalCompareBoundsOnlyTheLowerOrSameEdge) {
  // CMP W9,0; CCMP W3,3,#2,NE. The alternate flags force HI. The LS
  // edge (taken or fallthrough) alone can use W3 to index four slots.
  auto Lift = [](uint32_t Compare, uint32_t Branch, uint32_t Fallthrough,
                 uint32_t Taken, std::optional<DataPatch> Patch = {}) {
    return liftGuard(
        {0x7100013f, Compare,    Branch,     Fallthrough, Taken,
         0x100001ca, 0x1000008b,             // ADR X10,table; ADR X11,first
         0x3869694c, 0x8b0c096b, 0xd61f0160, // LDRB; ADD LSL 2; BR
         0x52800020, 0xd65f03c0, 0x52800040, 0xd65f03c0,  0x52800060,
         0xd65f03c0, 0x52800080, 0xd65f03c0, 0xd65f03c0,  0x06040200},
        false, 0, {}, true, {}, {}, {}, Patch);
  };
  constexpr uint32_t CCMP = 0x7a431862, Copy = 0x2a0303e9;
  constexpr uint32_t HI = 0x54000208, LS = 0x54000049;
  for (bool Taken : {false, true}) {
    const auto F = Taken ? Lift(CCMP, LS, 0xd65f03c0, Copy)
                         : Lift(CCMP, HI, Copy, 0xd503201f);
    ASSERT_EQ(F.JumpTables.size(), 1u);
    EXPECT_EQ(F.JumpTables.front().Targets,
              (std::vector<va_t>{0x1028, 0x1030, 0x1038, 0x1040}));
    EXPECT_EQ(F.Blocks.front().Succs.size(), 2u);
  }
  for (uint32_t Other : {0x7a431860u, 0x7a431866u}) // C clear or Z set
    EXPECT_TRUE(Lift(Other, HI, Copy, 0xd503201f).JumpTables.empty());
  EXPECT_TRUE(Lift(CCMP, HI ^ 1u, Copy, 0xd503201f).JumpTables.empty());
  EXPECT_TRUE(Lift(CCMP, HI, 0x2a0203e9, 0xd503201f).JumpTables.empty());
  EXPECT_TRUE(Lift(CCMP, HI, Copy, 0xd503201f, DataPatch{1, CCMP ^ 2u})
                  .JumpTables.empty());
}

TEST(AArch64GuardCoverage, DenseFieldCanReachTheTableThroughItsLowLane) {
  auto Lift = [](uint32_t Between, uint32_t Copy,
                 std::optional<DataPatch> Patch = {}) {
    // Make the input older than the occurrence resolver's depth. The
    // local extraction is sufficient; its preimage need not be resolved.
    std::vector<uint32_t> Code(limits::kMaxJumpTableExpandedResolverDepth + 1,
                               0x91000508); // ADD X8,X8,1
    if (Patch)
      Patch->Site += Code.size();
    Code.insert(
        Code.end(),
        {0xd35e7d1c, Between,    Copy, // UBFX X28,X8,30,2; ...; MOV W9,W28
         0x100001b7, 0x1000000a,       // ADR X23,table; ADR X10,.
         0xb8a97aeb, 0x8b0b014a, 0xd61f0140, // LDRSW; ADD; BR
         0x52800020, 0xd65f03c0, 0x52800040, 0xd65f03c0, 0x52800060, 0xd65f03c0,
         0x52800080, 0xd65f03c0, 16,         24,         32,         40});
    return liftGuard(Code, false, 0, {}, true, {}, {}, {}, Patch);
  };
  constexpr uint32_t Store = 0xa903ffff, Copy = 0x2a1c03e9;
  constexpr uint32_t Clobber = 0x2a0303fc; // MOV W28,W3
  const auto F = Lift(Store, Copy);
  ASSERT_EQ(F.JumpTables.size(), 1u);
  constexpr va_t Start =
      0x1000 + 4 * (limits::kMaxJumpTableExpandedResolverDepth + 1);
  EXPECT_EQ(
      F.JumpTables.front().Targets,
      (std::vector<va_t>{Start + 32, Start + 40, Start + 48, Start + 56}));
  EXPECT_TRUE(Lift(Clobber, Copy).JumpTables.empty());
  EXPECT_TRUE(Lift(Store, 0x2a1b03e9).JumpTables.empty()); // W27
  EXPECT_TRUE(Lift(Store, Copy, DataPatch{1, Clobber}).JumpTables.empty());
}

TEST(AArch64GuardCoverage, AlternativesTrackTheCurrentMaskedSelector) {
  auto Table = [](unsigned Site, uint32_t Word) {
    const auto F = liftGuard(
        {0x34000060, 0x2a0203e5, 0xd65f03c0, // CBZ W0,3; MOV W5,W2; RET
         0x2a0203e5, 0xd35e7d1c, 0x2a0203e5, // MOV; UBFX X28,X8,30,2; MOV
         0x2a1c03e9, 0x2a0203e5,             // MOV W9,W28; MOV W5,W2
         0x100001b7, 0x1000000a,             // ADR X23,table; ADR X10,.
         0xb8a97aeb, 0x8b0b014a, 0xd61f0140, // LDRSW; ADD; BR
         0x52800020, 0xd65f03c0, 0x52800040, 0xd65f03c0, 0x52800060, 0xd65f03c0,
         0x52800080, 0xd65f03c0, 16,         24,         32,         40},
        false, 0, {}, true, {}, {}, {}, DataPatch{Site, Word});
    return F.JumpTables.empty() ? 0u : F.JumpTables.front().Targets.size();
  };
  constexpr uint32_t W28 = 0x2a0303fc, W9 = 0x2a0303e9;
  EXPECT_EQ(Table(1, W28), 4u);        // separate branch
  EXPECT_EQ(Table(3, W28), 4u);        // killed by UBFX
  EXPECT_EQ(Table(5, W9), 4u);         // killed by MOV
  EXPECT_EQ(Table(7, W28), 4u);        // already copied
  EXPECT_EQ(Table(7, 0x2a0303fb), 4u); // unrelated W27
  EXPECT_EQ(Table(4, 0xd503201f), 0u); // removes UBFX
  EXPECT_EQ(Table(5, W28), 0u);
  EXPECT_EQ(Table(6, W9), 0u);
  EXPECT_EQ(Table(7, W9), 0u);
}

TEST(AArch64GuardCoverage, MaskedSelectorAlternativesBeforeDirectEdge) {
  auto Table = [](unsigned Site, uint32_t Word) {
    const auto F = liftGuard(
        {0x2a0203e5, 0xd35e7d1c, 0x2a0203e5, // MOV; UBFX X28,X8,30,2; MOV
         0x14000002, 0x2a0203e5,             // B join; skipped MOV
         0x2a1c03e9, 0x2a0203e5,             // MOV W9,W28; MOV W5,W2
         0x100001b7, 0x1000000a,             // ADR X23,table; ADR X10,.
         0xb8a97aeb, 0x8b0b014a, 0xd61f0140, // LDRSW; ADD; BR
         0x52800020, 0xd65f03c0, 0x52800040, 0xd65f03c0, 0x52800060, 0xd65f03c0,
         0x52800080, 0xd65f03c0, 16,         24,         32,         40},
        false, 0, {}, true, {}, {}, {}, DataPatch{Site, Word});
    return F.JumpTables.empty() ? 0u : F.JumpTables.front().Targets.size();
  };
  constexpr uint32_t W28 = 0x2a0303fc, W9 = 0x2a0303e9;
  EXPECT_EQ(Table(0, W28), 4u);
  EXPECT_EQ(Table(2, W9), 4u);
  EXPECT_EQ(Table(4, W28), 4u); // skipped word between producer and copy
  EXPECT_EQ(Table(6, W28), 4u);
  EXPECT_EQ(Table(1, 0xd503201f), 0u);
  EXPECT_EQ(Table(2, W28), 0u);
  EXPECT_EQ(Table(5, W9), 0u);
  EXPECT_EQ(Table(6, W9), 0u);
}

} // namespace
