//===- FastSPUTests.cpp - Fast SPU source recovery ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The four independent word operations share a single scalar ABI result.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/fast/FastBytecode.h"
#include "neverd/fast/FastPrototype.h"
#include "neverd/lift/SPU/SPURegisters.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

BinaryImage spuImage(llvm::ArrayRef<uint8_t> Code) {
  BinaryImage Image;
  Image.Arch = Arch::SPU;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  return Image;
}

BinaryImage spuWords(llvm::ArrayRef<uint32_t> Insns) {
  std::vector<uint8_t> Code(Insns.size() * sizeof(uint32_t));
  for (size_t I = 0; I < Insns.size(); ++I)
    llvm::support::endian::write32be(Code.data() + I * sizeof(uint32_t),
                                     Insns[I]);
  return spuImage(Code);
}

TEST(FastSPU, ScalarRoutinesUseOnlyPreferredWords) {
  // a $3,$3,$4; bi $0
  // brz $3,.+12; ai $3,$4,-7; bi $0; il $3,42; bi $0
  const uint8_t Code[] = {0x18, 0x01, 0x01, 0x83, 0x35, 0x00, 0x00,
                          0x00, 0x20, 0x00, 0x01, 0x83, 0x1c, 0xfe,
                          0x42, 0x03, 0x35, 0x00, 0x00, 0x00, 0x40,
                          0x80, 0x15, 0x03, 0x35, 0x00, 0x00, 0x00};
  const auto Image = spuImage(Code);
  const auto Refusal = fast::fastDecompileRefusal(Image);
  ASSERT_FALSE(Refusal) << *Refusal;
  fast::FastDecompileStats Stats;
  const std::string Out =
      fasttest::decompile(Image, {{0, "sum"}, {8, "choose"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 7u) << Out;
  const std::string Sum = fasttest::functionText(Out, "sum");
  const std::string Choose = fasttest::functionText(Out, "choose");
  EXPECT_NE(Sum.find("return r3 + r4;"), std::string::npos) << Out;
  EXPECT_NE(Choose.find("return 0x2a;"), std::string::npos) << Out;
  EXPECT_NE(Choose.find("return r4 - 7;"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("__builtin_trap"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Out)) << Out;
}

TEST(FastSPU, ShiftsMakeTheOrderOfWordArithmeticExplicit) {
  const auto Image = spuWords({
      0x1cfe4183, 0x0f608183, 0x35000000, // ai $3,$3,-7; shli $3,$3,2; bi $0
      0x1c004183, 0x0f3f4183, 0x35000000  // ai $3,$3,1; rotmi $3,$3,-3; bi $0
  });
  fast::FastDecompileStats Stats;
  const auto Text =
      fasttest::decompile(Image, {{0, "scale"}, {12, "shrink"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Text;
  EXPECT_NE(Text.find("(r3 - 7) << 2"), std::string::npos) << Text;
  EXPECT_NE(Text.find("(r3 + 1) >> 3"), std::string::npos) << Text;
}

TEST(FastSPU, ChannelEffectsKeepTheirOrderAndWidth) {
  // rdch $3,$ch29; wrch $ch28,$3; rchcnt $3,$ch24; bi $0
  const auto Image = spuWords({0x01a00e83, 0x21a00e03, 0x01e00c03, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "transfer"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Read = Out.find("neverd_spu_rdch(");
  const auto Write = Out.find("neverd_spu_wrch(");
  const auto Count = Out.find("neverd_spu_rchcnt(");
  EXPECT_LT(Read, Write) << Out;
  EXPECT_LT(Write, Count) << Out;
  EXPECT_NE(Count, std::string::npos) << Out;
  EXPECT_NE(Out.find("uint128_t"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("neverd_spu_rdch(", Read + 1), std::string::npos) << Out;
}

TEST(FastSPU, StatusAccessSurvivesEvenIfOnlyOneWordIsReturned) {
  // fscrwr $5,$3; fscrrd $3; bi $0
  const auto Image = spuWords({0x77400185, 0x73000003, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "status"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_LT(Out.find("neverd_spu_fscrwr("), Out.find("neverd_spu_fscrrd("))
      << Out;
  EXPECT_NE(Out.find("neverd_spu_fscrrd("), std::string::npos) << Out;
  EXPECT_NE(Out.find("status(unsigned __int128 r3_in)"), std::string::npos)
      << Out;
}

TEST(FastSPU, DiscardingAFusedResultStillReadsTheOldDestination) {
  // dfma $3,$4,$5; il $3,42; bi $0
  const auto Image = spuWords({0x6b814203, 0x40801503, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "discard"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("unsigned __int128 r3_in"), std::string::npos) << Out;
  EXPECT_NE(Out.find("unsigned __int128 r4_in"), std::string::npos) << Out;
  EXPECT_NE(Out.find("unsigned __int128 r5_in"), std::string::npos) << Out;
  const auto Call = Out.find("neverd_spu_dfma(");
  ASSERT_NE(Call, std::string::npos) << Out;
  EXPECT_LT(Call, Out.find("return ")) << Out;
  EXPECT_EQ(Out.find("neverd_spu_dfma(", Call + 1), std::string::npos) << Out;
}

TEST(FastSPU, ControlEffectsKeepDistinctSynchronizationsAndRegisterNumbers) {
  // mfspr $3,$sp5; sync; syncc; dsync; mtspr $sp5,$3; bi $0
  const auto Image = spuWords(
      {0x01800283, 0x00400000, 0x00500000, 0x00600000, 0x21800283, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "transfer"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Read = Out.find("neverd_spu_mfspr(5)");
  const auto Sync = Out.find("neverd_spu_sync()");
  const auto WithChannels = Out.find("neverd_spu_syncc()");
  const auto Data = Out.find("neverd_spu_dsync()");
  const auto Write = Out.find("neverd_spu_mtspr(5, ");
  EXPECT_LT(Read, Sync) << Out;
  EXPECT_LT(Sync, WithChannels) << Out;
  EXPECT_LT(WithChannels, Data) << Out;
  EXPECT_LT(Data, Write) << Out;
  EXPECT_NE(Write, std::string::npos) << Out;
}

TEST(FastSPU, ControlEffectsStopBeforeAnUnreachableInstruction) {
  for (uint32_t Word : {0x00000102u, 0x28014203u}) {
    // The second word is illegal and must never enter this function.
    const auto Image = spuWords({Word, 0x01a04000u, 0x35000000});
    fast::FastDecompileStats Stats;
    const std::string Out =
        fasttest::decompile(Image, {{0, "stopped"}}, &Stats);
    ASSERT_EQ(Stats.LeftOut, 0u) << Out;
    EXPECT_EQ(Stats.Instructions, 1u) << Out;
    EXPECT_NE(Out.find(Word == 0x00000102u ? "neverd_spu_stop(0x102)"
                                           : "neverd_spu_stopd()"),
              std::string::npos)
        << Out;
    EXPECT_EQ(Out.find("return "), std::string::npos) << Out;
  }
}

TEST(FastSPU, AConditionalHaltDoesNotEndItsSuccessfulPath) {
  // heq $3,$3,$4; ai $3,$3,9; bi $0
  const auto Image = spuWords({0x7b010183, 0x1c024183, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "check"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 3u) << Out;
  EXPECT_NE(Out.find("check(uint32_t r3, uint32_t r4)"), std::string::npos)
      << Out;
  const auto Return = Out.find("return ");
  ASSERT_NE(Return, std::string::npos) << Out;
  EXPECT_LT(Out.find("neverd_spu_halt_if("), Return) << Out;
}

TEST(FastSPU, AnUnspecifiedChannelWidthKeepsTheWholeRegister) {
  // wrch $ch126,$3; stop 0x102; invalid encoding
  const auto Image = spuWords({0x21a03f03, 0x00000102, 0x01a04000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "finish"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 2u) << Out;
  EXPECT_NE(Out.find("finish(unsigned __int128 r3_in)"), std::string::npos)
      << Out;
  const auto End = Out.find("neverd_spu_stop(0x102)");
  ASSERT_NE(End, std::string::npos) << Out;
  EXPECT_LT(Out.find("neverd_spu_wrch("), End) << Out;
  EXPECT_EQ(Out.find("return "), std::string::npos) << Out;
}

TEST(FastSPU, BothOutboundMailboxesTakeOnlyThePreferredWord) {
  // wrch $ch28,$3 or wrch $ch30,$3; stop 0x102
  for (uint32_t Word : {0x21a00e03u, 0x21a00f03u}) {
    SCOPED_TRACE(Word);
    const auto Image = spuWords({Word, 0x00000102});
    fast::FastDecompileStats Stats;
    const auto Out = fasttest::decompile(Image, {{0, "finish"}}, &Stats);
    ASSERT_EQ(Stats.LeftOut, 0u) << Out;
    EXPECT_NE(Out.find("finish(uint32_t r3)"), std::string::npos) << Out;
    EXPECT_NE(Out.find("neverd_spu_wrch("), std::string::npos) << Out;
  }
}

TEST(FastSPU, ReturnCarryIsAnUnsignedWordComparison) {
  // cg $3,$3,$4; bi $0
  const uint8_t Code[] = {0x18, 0x41, 0x01, 0x83, 0x35, 0, 0, 0};
  const auto Image = spuImage(Code);
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "carry"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Out.find("__int_carry"), std::string::npos) << Out;
  EXPECT_NE(Out.find(" < "), std::string::npos) << Out;
}

TEST(FastSPU, UsesTheLastScalarArgumentAtItsABIPosition) {
  // a $3,$3,$74; bi $0
  const auto Image = spuWords({0x18128183, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "wide"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Wide = fasttest::functionText(Out, "wide");
  ASSERT_NE(Wide.find("uint32_t r74)"), std::string::npos) << Out;
  const auto Header = Wide.substr(0, Wide.find(')'));
  EXPECT_EQ(std::count(Header.begin(), Header.end(), ','), 71) << Out;
  EXPECT_NE(Wide.find("return r3 + r74;"), std::string::npos) << Out;
  EXPECT_EQ(Wide.find("__spu_entry_word"), std::string::npos) << Out;
}

TEST(FastSPU, PackedInputSuppliesAllFourWordsInOrder) {
  // orx $3,$3; bi $0
  const auto Image = spuWords({0x3e000183, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "reduce"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Reduce = fasttest::functionText(Out, "reduce");
  EXPECT_NE(Reduce.find("reduce(unsigned __int128 r3_in)"), std::string::npos)
      << Out;
  for (const char *Part :
       {"r3 = (uint32_t)(r3_in >> 96)", "r3_1 = (uint32_t)(r3_in >> 64)",
        "r3_2 = (uint32_t)(r3_in >> 32)", "r3_3 = (uint32_t)r3_in"})
    EXPECT_NE(Reduce.find(Part), std::string::npos) << Out;
  EXPECT_EQ(Reduce.find("__spu_entry_word"), std::string::npos) << Out;
}

TEST(FastSPU, ScalarAndPackedInputsKeepTheirPositions) {
  // orx $5,$4; a $3,$3,$5; bi $0
  const auto Image = spuWords({0x3e000205, 0x18014183, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "both"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("both(uint32_t r3, unsigned __int128 r4_in)"),
            std::string::npos)
      << Out;
  EXPECT_EQ(Out.find("r3_in"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("__spu_entry_word"), std::string::npos) << Out;
}

TEST(FastSPU, BranchesReadWordsFromTheSameIncomingRegister) {
  // brz $3,other; rotqbyi $3,$4,4; bi $0; other: rotqbyi $3,$4,8; bi $0
  const auto Image =
      spuWords({0x20000183, 0x3f810203, 0x35000000, 0x3f820203, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "pick"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("pick(uint32_t r3, unsigned __int128 r4_in)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Out.find("(uint32_t)(r4_in >> 64)"), std::string::npos) << Out;
  EXPECT_NE(Out.find("(uint32_t)(r4_in >> 32)"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("__spu_entry_word"), std::string::npos) << Out;
}

TEST(FastSPU, ABranchToAnotherFunctionKeepsTheScalarContract) {
  // brz $3,other; rotqbyi $3,$4,4; bi $0; other: il $3,42; bi $0
  const auto Image =
      spuWords({0x20000183, 0x3f810203, 0x35000000, 0x40801503, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out =
      fasttest::decompile(Image, {{0, "pick"}, {12, "other"}}, &Stats);
  EXPECT_TRUE(fasttest::functionText(Out, "pick").empty()) << Out;
  EXPECT_FALSE(fasttest::functionText(Out, "other").empty()) << Out;
  EXPECT_EQ(Out.find("unsigned __int128"), std::string::npos) << Out;
}

TEST(FastSPU, AConditionalReturnAndAnOpenTransferHaveDifferentInputs) {
  // biz $4,$0; rotqbyi $3,$3,4; bi $0
  const auto Closed = spuWords({0x25000004, 0x3f810183, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Text = fasttest::decompile(Closed, {{0, "guarded"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Text;
  EXPECT_NE(Text.find("guarded(unsigned __int128 r3_in, uint32_t r4)"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("(uint32_t)(r3_in >> 96)"), std::string::npos) << Text;
  EXPECT_NE(Text.find("(uint32_t)(r3_in >> 64)"), std::string::npos) << Text;

  // Reversing the operands jumps to r4. Its callee's inputs are unknown.
  const auto Open = spuWords({0x25000200, 0x3f810183, 0x35000000});
  fast::FastDecompileStats Skipped;
  const auto Partial = fasttest::decompile(Open, {{0, "guarded"}}, &Skipped);
  EXPECT_EQ(Skipped.LeftOut, 1u) << Partial;
  EXPECT_TRUE(fasttest::functionText(Partial, "guarded").empty()) << Partial;
}

TEST(FastSPU, AStatedScalarDoesNotBecomeAVector) {
  const auto Image = spuWords({0x3e000183, 0x35000000});
  fast::StatedFunction Signature;
  Signature.Returns = fast::StatedFunction::Result::Integer;
  Signature.ResultBytes = spu::kWordBytes;
  fast::StatedArgument Arg;
  Arg.At = spu::word(spu::kFirstArgument);
  Arg.Bytes = spu::kWordBytes;
  Signature.Arguments.push_back(Arg);
  fast::StatedFunctions Stated;
  Stated.add(0, Signature);

  std::string Text;
  llvm::raw_string_ostream OS(Text);
  fast::FastDecompileStats Stats;
  llvm::Error Error =
      fast::fastDecompile(Image, {{0, "one"}}, OS, &Stats, nullptr, &Stated);
  ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
  EXPECT_EQ(Stats.LeftOut, 1u) << Text;
  EXPECT_EQ(Text.find("unsigned __int128"), std::string::npos) << Text;
}

TEST(FastSPU, AWordRotationReadsTheSecondIncomingWord) {
  // rotqbyi $3,$3,4; bi $0
  const auto Image = spuWords({0x3f810183, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "next"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("next(unsigned __int128 r3_in)"), std::string::npos)
      << Out;
  EXPECT_NE(Out.find("r3_1 = (uint32_t)(r3_in >> 64)"), std::string::npos)
      << Out;
  EXPECT_EQ(Out.find("__spu_entry_word"), std::string::npos) << Out;
}

TEST(FastSPU, AWordInsertionDoesNotConsumeTheRestOfTheSourceRegister) {
  // il $5,0; cwd $6,0($4); shufb $3,$3,$5,$6; bi $0
  const auto Image = spuWords({0x40800005, 0x3ec00206, 0xb0614186, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "inserted"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("inserted(uint32_t r3, uint32_t r4)"), std::string::npos)
      << Out;
  EXPECT_EQ(Out.find("r3_in"), std::string::npos) << Out;
  EXPECT_EQ(Stats.Instructions, 4u);
}

TEST(FastSPU, AReplacedInsertionMaskRetainsTheFullShuffle) {
  // ori $6,$3,0 overwrites the word mask before the shuffle.
  const auto Image = spuWords({0x3ec00206, 0x04000186, 0xb0614186, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "bytes"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("unsigned __int128 r3_in"), std::string::npos) << Out;
  EXPECT_NE(Out.find("unsigned __int128 r5_in"), std::string::npos) << Out;
}

TEST(FastSPU, AJumpIntoTheShuffleCanBypassItsControl) {
  // brz $8,join; cwd $6,0($4); join: shufb $3,$3,$5,$6
  const auto Direct =
      spuWords({0x40800005, 0x20000108, 0x3ec00206, 0xb0614186, 0x35000000});
  // brnz $8,setup; ila $9,20; bi $9; setup: cwd; shufb
  const auto Indirect =
      spuWords({0x40800005, 0x21000188, 0x42000a09, 0x35000480, 0x3ec00206,
                0xb0614186, 0x35000000});
  // The direct edge can take the incoming control word instead of the
  // insertion mask. The general shuffle needs all four words of r3.
  fast::FastDecompileStats Stats;
  const auto Text = fasttest::decompile(Direct, {{0, "joined"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Text;
  EXPECT_NE(Text.find("joined(unsigned __int128 r3_in"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("uint32_t r6,"), std::string::npos) << Text;
  EXPECT_NE(Text.find("(uint8_t)r6"), std::string::npos) << Text;
  EXPECT_NE(Text.find("if (r8 != 0)"), std::string::npos) << Text;

  fast::FastDecompileStats Open;
  const auto Partial = fasttest::decompile(Indirect, {{0, "joined"}}, &Open);
  EXPECT_EQ(Open.LeftOut, 1u) << Partial;
  EXPECT_TRUE(fasttest::functionText(Partial, "joined").empty()) << Partial;
}

TEST(FastSPU, LastArgumentRegisterCanBeALocal) {
  // a $74,$3,$4; ai $3,$74,1; bi $0
  const uint8_t Code[] = {0x18, 0x01, 0x01, 0xca, 0x1c, 0x00,
                          0x65, 0x03, 0x35, 0,    0,    0};
  const auto Image = spuImage(Code);
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "local"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("r3 + r4"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("r74"), std::string::npos) << Out;
}

TEST(FastSPU, EventBranchCanReachACodeWordInTheLocalStore) {
  // ila $4,19; bislede $5,$4; or $3,$5,$5; bi $0
  // at 16: ai $3,$5,9; bi $0
  const auto Image = spuWords(
      {0x42000984, 0x35640205, 0x08214283, 0x35000000, 0x1c024283, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "choose"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 6u) << Out;
  EXPECT_NE(Out.find("neverd_spu_external_event("), std::string::npos) << Out;
  EXPECT_NE(Out.find("neverd_spu_set_interrupts(1)"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("runtime target"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("jumps there"), std::string::npos) << Out;
}

TEST(FastSPU, ALocalStoreOffsetNeedsCodeAtTheDestination) {
  // ila $4,16; bi $4. No mapping at 16.
  const auto Image = spuWords({0x42000804, 0x35000200});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "outside"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 1u) << Out;
  EXPECT_EQ(Out.find("jumps there"), std::string::npos) << Out;
}

TEST(FastSPU, LocalStoreBranchCannotTargetZeroFill) {
  // ila $4,8; bi $4. Only the first byte of the word at 8 is in the file.
  auto Image = spuWords({0x42000404, 0x35000200, 0});
  Image.Segments.front().FileSz = 9;
  Image.Sections.front().FileSz = 9;
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "short_file"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 1u) << Out;
  EXPECT_EQ(Out.find("neverd_spu_stop("), std::string::npos) << Out;
}

TEST(FastSPU, InterruptEventUsesTheTargetFromBeforeTheLink) {
  for (uint32_t Word : {0x35600183u, 0x35640183u, 0x35680183u}) {
    SCOPED_TRACE(Word);
    // bisled $3,$3; bi $0. An open target is a runtime jump. The
    // other path returns the newly written link.
    const auto Image = spuWords({Word, 0x35000000});
    fast::FastDecompileStats Stats;
    const auto Out = fasttest::decompile(Image, {{0, "resume"}}, &Stats);
    ASSERT_EQ(Stats.LeftOut, 0u) << Out;
    const auto Test = Out.find("neverd_spu_external_event()");
    const auto Branch = Out.find("goto *branch_target;");
    ASSERT_NE(Branch, std::string::npos) << Out;
    EXPECT_LT(Test, Branch) << Out;
    const auto Capture = Out.find("branch_target = r3 & 0x3fffc");
    ASSERT_LT(Capture, Branch) << Out;
    EXPECT_LT(Out.find("r3 = ", Capture), Branch) << Out;
    EXPECT_NE(Out.find("return "), std::string::npos) << Out;
    const auto Change = Out.find("neverd_spu_set_interrupts(");
    if (Word == 0x35600183)
      EXPECT_EQ(Change, std::string::npos) << Out;
    else {
      EXPECT_LT(Test, Change) << Out;
      EXPECT_LT(Change, Branch) << Out;
    }
  }
}

TEST(FastSPU, InterruptReturnRequiresNoCallerSignature) {
  // iretd $6; invalid word
  const auto Image = spuWords({0x35480300, 0x01a04000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "resume"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 1u) << Out;
  EXPECT_NE(Out.find("neverd_spu_iret(2)"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("return (*"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("r6"), std::string::npos) << Out;
}

TEST(FastSPU, InterruptStateChangesOnTheTakenPathOnly) {
  // bize $3,$0; ai $3,$4,9; bid $0
  const auto Image = spuWords({0x25040003, 0x1c024203, 0x35080000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "choose"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 3u) << Out;
  const auto Guard = Out.find("if (");
  const auto First = Out.find("neverd_spu_set_interrupts(");
  ASSERT_NE(First, std::string::npos) << Out;
  const auto Second = Out.find("neverd_spu_set_interrupts(", First + 1);
  EXPECT_NE(Second, std::string::npos) << Out;
  EXPECT_LT(Guard, First) << Out;
  EXPECT_NE(Out.find("r4 + 9"), std::string::npos) << Out;
}

TEST(FastSPU, ConditionalLinkReturnKeepsItsFallthrough) {
  // biz $3,$0; ai $3,$4,9; bi $0
  const uint8_t Code[] = {0x25, 0, 0, 3, 0x1c, 0x02, 0x42, 0x03, 0x35, 0, 0, 0};
  const auto Image = spuImage(Code);
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "early"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 3u) << Out;
  EXPECT_NE(Out.find("uint32_t early(uint32_t r3, uint32_t r4)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Out.find("r4 + 9"), std::string::npos) << Out;
  EXPECT_NE(Out.find("return r3;"), std::string::npos) << Out;
}

TEST(FastSPU, PrivateSpillRestoresTheWordBeforeTheClobber) {
  // ai $1,$1,-48; stqd $3,32($1); il $3,0; lqd $3,32($1); ai $1,$1,48; bi $0
  const auto Image = spuWords(
      {0x1cf40081, 0x24008083, 0x40800003, 0x34008083, 0x1c0c0081, 0x35000000});
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "spill"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 6u) << Out;
  EXPECT_NE(Out.find("return r3;"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("r3_1"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Out)) << Out;
}

BinaryImage callFromSPUFrame(uint32_t First) {
  // The caller saves its incoming link and back chain, allocates 32
  // bytes, calls address zero, adds one and restores the old link.
  return spuWords({First, 0x35000000, 0x24004080, 0x24ff8081, 0x1cf80081,
                   0x337ffd80, 0x1c004183, 0x3400c080, 0x1c080081, 0x35000000});
}

TEST(FastSPU, LocalCallsDistinguishUnknownArgumentsFromStatedCounts) {
  const std::vector<std::pair<va_t, std::string>> Names = {{0, "callee"},
                                                           {8, "caller"}};
  for (bool Tail : {false, true}) {
    SCOPED_TRACE(Tail);
    const auto Image =
        Tail ? spuWords({0x18010183, 0x35000000, 0x1c00c183, 0x327ffe80})
             : callFromSPUFrame(0x18010183);
    auto Read = [&](const fast::StatedFunctions *Stated) {
      fast::FastViewReader Reader(Image, Names, Stated);
      fast::FastDecompileOutput Output;
      llvm::cantFail(Reader.readLocal(8, Output));
      return Output.Functions.front().Text;
    };
    const auto Unknown = Read(nullptr);
    EXPECT_NE(Unknown.find(Tail ? "callee(r3 + 3 /* argument count unknown */)"
                                : "callee(/* argument count unknown */)"),
              std::string::npos)
        << Unknown;
    fast::StatedFunctions Stated;
    fast::StatedFunction Signature;
    Signature.Returns = fast::StatedFunction::Result::Integer;
    Signature.ResultBytes = spu::kWordBytes;
    Stated.add(0, Signature);
    const auto Empty = Read(&Stated);
    EXPECT_NE(Empty.find("callee()"), std::string::npos) << Empty;
    for (unsigned I = 0; I < 2; ++I) {
      fast::StatedArgument Arg;
      Arg.At = spu::word(spu::kFirstArgument + I);
      Arg.Bytes = spu::kWordBytes;
      Signature.Arguments.push_back(Arg);
    }
    Stated.add(0, Signature);
    const auto Known = Read(&Stated);
    EXPECT_NE(Known.find(Tail ? "callee(r3 + 3, r4)" : "callee(r3, r4)"),
              std::string::npos)
        << Known;
  }
}

TEST(FastSPU, ARegisterSaveAreaDoesNotDeclareEverySlotAsAnArgument) {
  // Save r4 and r5 below the entry SP, publish the address and exchange
  // mailbox words. A tail caller sets only r3 and r4.
  const auto Image = spuWords({0x24ff8084, 0x24ffc085, 0x1cf80082, 0x21a00e02,
                               0x00600000, 0x21a00f03, 0x01a00e83, 0x35000000,
                               0x40800883, 0x40800484, 0x327ffb00});
  for (bool Called : {false, true}) {
    SCOPED_TRACE(Called);
    std::vector<std::pair<va_t, std::string>> Entries = {{0, "publish"}};
    if (Called)
      Entries.emplace_back(32, "send");
    fast::FastDecompileStats Stats;
    const auto Out = fasttest::decompile(Image, Entries, &Stats);
    ASSERT_EQ(Stats.LeftOut, 0u) << Out;
    const auto Save = fasttest::functionText(Out, "publish");
    EXPECT_NE(Save.find("Prototype unknown"), std::string::npos) << Out;
    EXPECT_EQ(Save.find("_in)"), std::string::npos) << Out;
    for (unsigned R : {4u, 5u})
      for (unsigned L = 0; L < spu::kWordsPerRegister; ++L)
        EXPECT_NE(Save.find("__spu_entry_word(" + std::to_string(R) + ", " +
                            std::to_string(L) + ")"),
                  std::string::npos)
            << Out;
    EXPECT_NE(Save.find("__spu_entry_word(1, 0)"), std::string::npos) << Out;
    EXPECT_NE(Save.find("__spu_local_store("), std::string::npos) << Out;
    EXPECT_EQ(Save.find("local_20"), std::string::npos) << Out;
    EXPECT_EQ(Save.find("&stack_0"), std::string::npos) << Out;
    auto First = Save.find("*(uint128_t *)");
    ASSERT_NE(First, std::string::npos) << Out;
    auto Second = Save.find("*(uint128_t *)", First + 1);
    ASSERT_NE(Second, std::string::npos) << Out;
    auto Address = Save.find("neverd_spu_wrch(");
    auto Sync = Save.find("neverd_spu_dsync()");
    auto Signal = Save.find("neverd_spu_wrch(", Address + 1);
    EXPECT_LT(Second, Address) << Out;
    EXPECT_LT(Address, Sync) << Out;
    EXPECT_LT(Sync, Signal) << Out;
    EXPECT_LT(Signal, Save.find("neverd_spu_rdch(")) << Out;
    if (Called) {
      const auto Send = fasttest::functionText(Out, "send");
      EXPECT_NE(Send.find("argument count unknown"), std::string::npos) << Out;
      EXPECT_EQ(Send.find("__spu_entry_word(5,"), std::string::npos) << Out;
    }
  }
}

TEST(FastSPU, ARegisterSaveDoesNotCloseAnUnknownSuccessor) {
  // stqd $4,-16($1); bi $7
  const auto Image = spuWords({0x24ffc084, 0x35000380});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "open"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 1u) << Out;
  EXPECT_TRUE(fasttest::functionText(Out, "open").empty()) << Out;
}

TEST(FastSPU, ACallerKeepsTheScalarContract) {
  for (uint32_t First : {0x3e000183u, 0x18128183u}) {
    const auto Image = callFromSPUFrame(First);
    fast::FastDecompileStats Stats;
    const std::string Out =
        fasttest::decompile(Image, {{0, "wide"}, {8, "caller"}}, &Stats);
    EXPECT_TRUE(fasttest::functionText(Out, "wide").empty()) << Out;
    EXPECT_NE(Out.find("wide at 0x0 is left out"), std::string::npos) << Out;
    EXPECT_EQ(Out.find("unsigned __int128"), std::string::npos) << Out;
  }
}

TEST(FastSPU, PrivateLinkAndBackChainDoNotBecomeFreeVariables) {
  const auto Image = callFromSPUFrame(0x18010183); // a $3,$3,$4
  fast::FastDecompileStats Stats;
  const std::string Out =
      fasttest::decompile(Image, {{0, "add"}, {8, "caller"}}, &Stats);
  const auto Caller = fasttest::functionText(Out, "caller");
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 10u) << Out;
  EXPECT_NE(Caller.find("return add(r3, r4) + 1;"), std::string::npos) << Out;
  EXPECT_EQ(Caller.find("r0_1"), std::string::npos) << Out;
  EXPECT_EQ(Caller.find("r1_1"), std::string::npos) << Out;
  EXPECT_EQ(Caller.find("__neverd_spu_enter_frame("), std::string::npos) << Out;
  EXPECT_EQ(Caller.find("__neverd_spu_leave_frame("), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Caller)) << Out;
}

TEST(FastSPU, DoesNotHideAFrameThatCanBeReadByTheCallee) {
  const auto Image = callFromSPUFrame(0x34000083); // lqd $3,0($1)
  fast::FastDecompileStats Stats;
  const std::string Out =
      fasttest::decompile(Image, {{0, "observe"}, {8, "caller"}}, &Stats);
  // The physical stores must remain in the pseudocode, with the
  // incoming link and other stack words bound explicitly.
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Caller = fasttest::functionText(Out, "caller");
  EXPECT_NE(Caller.find("r0_1 = __spu_entry_word(0, 1);"), std::string::npos)
      << Out;
  EXPECT_NE(Caller.find("r1_3 = __spu_entry_word(1, 3);"), std::string::npos)
      << Out;
  const auto Link = Caller.find("__neverd_spu_stq(");
  ASSERT_NE(Link, std::string::npos) << Out;
  const auto Chain = Caller.find("__neverd_spu_stq(", Link + 1);
  const auto Enter = Caller.find("__neverd_spu_enter_frame(0x18,");
  const auto Call = Caller.find("observe(");
  const auto Leave = Caller.find("__neverd_spu_leave_frame()");
  const auto Restore = Caller.find("__neverd_spu_lq(");
  EXPECT_LT(Chain, Enter) << Out;
  EXPECT_LT(Enter, Call) << Out;
  EXPECT_LT(Call, Leave) << Out;
  EXPECT_LT(Leave, Restore) << Out;
  EXPECT_NE(Restore, std::string::npos) << Out;
  EXPECT_EQ(Caller.find("__spu_local_store("), std::string::npos) << Out;
}

TEST(FastSPU, ALinkReadIsObservableEvenWithoutMemoryAccesses) {
  for (uint32_t First : {0x08200003u, 0x3e000003u}) {
    // or $3,$0,$0 or orx $3,$0
    const auto Image = callFromSPUFrame(First);
    fast::FastDecompileStats Stats;
    const auto Out =
        fasttest::decompile(Image, {{0, "link_value"}, {8, "caller"}}, &Stats);
    ASSERT_EQ(Stats.LeftOut, 0u) << Out;
    const auto Caller = fasttest::functionText(Out, "caller");
    const auto Call = Caller.find("link_value(");
    const auto Leave = Caller.find("__neverd_spu_leave_frame()");
    EXPECT_LT(Caller.find("__neverd_spu_enter_frame(0x18,"), Call) << Out;
    EXPECT_LT(Call, Leave) << Out;
    EXPECT_NE(Leave, std::string::npos) << Out;
  }
}

TEST(FastSPU, AHeaderStoreAndReadMayReferToDifferentSlots) {
  // stqd $3,0($1); lqd $5,16($1); orx $3,$5; bi $0
  const auto Image = spuWords({0x24000083, 0x34004085, 0x3e000283, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "caller_slots"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Store = Out.find("__neverd_spu_stq(");
  const auto Load = Out.find("__neverd_spu_lq(");
  EXPECT_LT(Store, Load) << Out;
  EXPECT_NE(Load, std::string::npos) << Out;
  EXPECT_NE(Out.find("unsigned __int128 r3_in"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("__spu_local_store("), std::string::npos) << Out;
}

TEST(FastSPU, DeviceOffsetsStayNumericWhenTheirValuesNameImageObjects) {
  // lqa $5,0x16b50; stqa $5,0x16b60; ila $3,0x16b50; bi $0
  // brsl $0,stopper; bi $0; stop 0x102
  const uint8_t Code[] = {0x30, 0xad, 0x6a, 0x05, 0x20, 0xad, 0x6c,
                          0x05, 0x42, 0xb5, 0xa8, 0x03, 0x35, 0x00,
                          0x00, 0x00, 0x33, 0x00, 0x01, 0x00, 0x35,
                          0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02};
  const uint8_t Data[32]{};
  auto Image = spuImage(Code);
  Image.LoadsAtLinkAddress = true;
  Image.Base = Image.Entry = 0x16540;
  Image.Segments.front().VA = Image.Sections.front().VA = Image.Entry;
  fasttest::mapBytes(Image, ".data", 0x16b50,
                     SegmentFlags::Readable | SegmentFlags::Writable, Data,
                     Data + sizeof(Data));
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image,
                                       {{0x16540, "mapped_offset"},
                                        {0x16550, "marked_link"},
                                        {0x16554, "neighbor"},
                                        {0x16558, "stopper"}},
                                       &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("__neverd_spu_lq(0x16b50)"), std::string::npos) << Out;
  EXPECT_NE(Out.find("__neverd_spu_stq(0x16b60,"), std::string::npos) << Out;
  EXPECT_NE(Out.find("return &g_16b50;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("__neverd_spu_enter_frame(0x16554,"), std::string::npos)
      << Out;
}

TEST(FastSPU, IndirectCallbacksUseADevicePCAndPreparedArgumentWords) {
  // il $3,59; bisl $0,$4. All four words of r3 are written.
  const auto Image =
      spuWords({0x24004080, 0x24ff8081, 0x1cf80081, 0x40801d83, 0x35200200,
                0x1c01c183, 0x3400c080, 0x1c080081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "apply_const"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Enter = Out.find("__neverd_spu_enter_frame(0x14,");
  const auto Dispatch = Out.find("__neverd_spu_call_indirect(r4 & 0x3fffc)");
  ASSERT_NE(Dispatch, std::string::npos) << Out;
  for (const auto *Word : {"(0xc, 0x3b)", "(0xd, 0x3b)", "(0xe, 0x3b)",
                           "(0xf, 0x3b)", "(0x10, r4)"}) {
    const auto At = Out.find(std::string("__neverd_spu_call_word") + Word);
    EXPECT_LT(Enter, At) << Out;
    EXPECT_LT(At, Dispatch) << Out;
  }
  EXPECT_LT(Dispatch, Out.find("__neverd_spu_leave_frame()")) << Out;
  EXPECT_EQ(Out.find("(*("), std::string::npos) << Out;
  EXPECT_EQ(Out.find("argument count unknown"), std::string::npos) << Out;
}

TEST(FastSPU, EventCallbacksForwardTheUnchangedPreferredInput) {
  // bisled $0,$4 forwards r3 unchanged when the event is pending.
  const auto Image = spuWords({0x24004080, 0x24ff8081, 0x1cf80081, 0x35600200,
                               0x1c01c183, 0x3400c080, 0x1c080081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "apply_event"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Event = Out.find("__neverd_spu_external_event()");
  const auto Enter = Out.find("__neverd_spu_enter_frame(0x10,");
  const auto Dispatch = Out.find("__neverd_spu_call_indirect(r4 & 0x3fffc)");
  ASSERT_NE(Dispatch, std::string::npos) << Out;
  EXPECT_LT(Event, Enter) << Out;
  const auto Input = Out.find("__neverd_spu_call_word(0xc, r3)");
  EXPECT_LT(Enter, Input) << Out;
  EXPECT_LT(Input, Dispatch) << Out;
  EXPECT_EQ(Out.find("__neverd_spu_call_word(0xd,"), std::string::npos) << Out;
}

TEST(FastSPU, LoopCallbackReadsItsFirstArgumentFromTheEntryFileOnce) {
  // The back edge writes all four words of r3 only after the first call.
  const auto Image =
      spuWords({0x24004080, 0x24ffc0d0, 0x24ff4081, 0x1cf40081, 0x40800150,
                0x30805005, 0x35200280, 0x40801283, 0x1cffe850, 0x217ffe50,
                0x40800003, 0x34010080, 0x340080d0, 0x1c0c0081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "loop_device"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("loop_device()"), std::string::npos) << Out;
  const auto Input = Out.find("__neverd_spu_entry_register(3)");
  const auto Slot = Out.find("__neverd_spu_call_word(0xc, r3)");
  EXPECT_LT(Input, Slot) << Out;
  EXPECT_EQ(Input, Out.rfind("__neverd_spu_entry_register(3)")) << Out;
  const auto Dispatch = Out.find("__neverd_spu_call_indirect(");
  ASSERT_NE(Dispatch, std::string::npos) << Out;
  EXPECT_LT(Slot, Dispatch) << Out;
  EXPECT_LT(Dispatch, Out.find("r3 = 0x25;")) << Out;
}

TEST(FastSPU, ConsecutiveCallbacksForwardOnlyTheScalarReturn) {
  // Two loaded targets. No instruction writes r3 between the calls.
  const auto Image = spuWords({0x24004080, 0x24ff8081, 0x1cf80081, 0x30805005,
                               0x35200280, 0x30805205, 0x35200280, 0x1c01c183,
                               0x3400c080, 0x1c080081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "chain"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto First = Out.find("__neverd_spu_call_indirect(");
  const auto Second = Out.rfind("__neverd_spu_call_indirect(");
  const auto Result = Out.find("__neverd_spu_call_word(0xc, ");
  EXPECT_LT(First, Result) << Out;
  EXPECT_LT(Result, Second) << Out;
  EXPECT_EQ(Out.find("__neverd_spu_call_word(0xd, "), std::string::npos) << Out;
}

TEST(FastSPU, CallbackCopyReadsOnlyObservableEntryLanes) {
  // or $0,$4,$4; bisl $0,$0 consumes just the preferred input.
  const auto Target =
      spuWords({0x24004080, 0x24ff8081, 0x1cf80081, 0x08210200, 0x35200000,
                0x1c01c183, 0x3400c080, 0x1c080081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Link = fasttest::decompile(Target, {{0, "apply_link"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Link;
  EXPECT_NE(Link.find("__neverd_spu_call_indirect(r4 & 0x3fffc)"),
            std::string::npos)
      << Link;
  EXPECT_EQ(Link.find("__neverd_spu_entry_register(4)"), std::string::npos)
      << Link;

  // ori $3,$4,0; lqa $5,0x380; bisl $0,$5 forwards the other lanes too.
  const auto Copy =
      spuWords({0x24004080, 0x24ff8081, 0x1cf80081, 0x04000203, 0x30807005,
                0x35200280, 0x1c01c183, 0x3400c080, 0x1c080081, 0x35000000});
  const auto Args = fasttest::decompile(Copy, {{0, "apply_copy"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Args;
  const auto Input = Args.find("__neverd_spu_entry_register(4)");
  const auto Slot = Args.find("__neverd_spu_call_word(0xc, r4)");
  EXPECT_LT(Input, Slot) << Args;
  EXPECT_LT(Slot, Args.find("__neverd_spu_call_indirect(")) << Args;
  EXPECT_NE(Args.find("__neverd_spu_call_word(0xf, "), std::string::npos)
      << Args;
}

TEST(FastSPU, AGuardedCallUsesTheLinkOfTheWholeInstruction) {
  // Save link and stack, adjust all four words, then bisled $0,$4
  // or bisled $0,$0. The event check and the call share one PC.
  for (uint32_t Branch : {0x35600200u, 0x35600000u}) {
    const auto Image =
        spuWords({0x24004080, 0x24ff8081, 0x1cf80081, Branch, 0x1c01c183,
                  0x3400c080, 0x1c080081, 0x35000000});
    fast::FastDecompileStats Stats;
    const auto Out = fasttest::decompile(Image, {{0, "on_event"}}, &Stats);
    ASSERT_EQ(Stats.LeftOut, 0u) << Out;
    const auto Event = Out.find("__neverd_spu_external_event()");
    const auto Enter = Out.find("__neverd_spu_enter_frame(0x10,");
    const auto Leave = Out.find("__neverd_spu_leave_frame()");
    EXPECT_LT(Event, Enter) << Out;
    EXPECT_LT(Enter, Leave) << Out;
    EXPECT_NE(Leave, std::string::npos) << Out;
  }
}

TEST(FastSPU, QuadwordsUseLocalOffsetsIncludingZero) {
  // lqa $5,0; stqa $5,-32; orx $3,$5; bi $0
  // stqd $4,16($3); lqd $5,-48($3); orx $3,$5; bi $0
  const auto Image = spuWords({0x30800005, 0x20fffc05, 0x3e000283, 0x35000000,
                               0x24004184, 0x34ff4185, 0x3e000283, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out =
      fasttest::decompile(Image, {{0, "absolute"}, {16, "indexed"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  for (auto Name : {"absolute", "indexed"}) {
    const auto Text = fasttest::functionText(Out, Name);
    EXPECT_NE(Text.find("__neverd_spu_lq("), std::string::npos) << Text;
    EXPECT_NE(Text.find("__neverd_spu_stq("), std::string::npos) << Text;
    EXPECT_EQ(Text.find("*(uint128_t *)"), std::string::npos) << Text;
  }
}

TEST(FastSPU, LocalOffsetsAndStackSlotsUseOneDevice) {
  const auto Image = spuWords(
      {// stqd $3,32($1); lqx $5,$1,$4
       0x1cf40081, 0x24008083, 0x38810085, 0x3e000283, 0x1c0c0081, 0x35000000,
       // stqx $3,$1,$4; lqd $5,32($1)
       0x1cf40081, 0x28810083, 0x34008085, 0x3e000283, 0x1c0c0081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(
      Image, {{0, "mixed_read"}, {24, "mixed_write"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  for (auto Name : {"mixed_read", "mixed_write"}) {
    const auto Text = fasttest::functionText(Out, Name);
    auto Write = Text.find("__neverd_spu_stq(");
    auto Read = Text.find("__neverd_spu_lq(");
    EXPECT_NE(Read, std::string::npos) << Text;
    EXPECT_LT(Write, Read) << Text;
    EXPECT_NE(Text.find("__spu_entry_word(1, 0)"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("(uint32_t)local_"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("*(uint128_t *)"), std::string::npos) << Text;
  }
}

TEST(FastSPU, LocalStoreReadKeepsThePhysicalRegisterSaveArea) {
  // stqd $4,-32($1); stqd $5,-16($1); lqa $6,0; orx $3,$6; bi $0
  const auto Image =
      spuWords({0x24ff8084, 0x24ffc085, 0x30800006, 0x3e000303, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "publish"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  const auto Save = fasttest::functionText(Out, "publish");
  EXPECT_NE(Save.find("Prototype unknown"), std::string::npos) << Out;
  EXPECT_EQ(Save.find("_in)"), std::string::npos) << Out;
  EXPECT_NE(Save.find("__spu_entry_word(5, 3)"), std::string::npos) << Out;
  auto A = Save.find("__neverd_spu_stq(");
  ASSERT_NE(A, std::string::npos) << Out;
  auto B = Save.find("__neverd_spu_stq(", A + 1);
  auto C = Save.find("__neverd_spu_lq(0)");
  EXPECT_NE(C, std::string::npos) << Out;
  EXPECT_LT(B, C) << Out;
}

TEST(FastSPU, AHeaderReadIsNotAHostDereference) {
  // lqd $5,16($1); orx $3,$5; bi $0
  const auto Image = spuWords({0x34004085, 0x3e000283, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "read_header"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("__spu_entry_word(1, 0)"), std::string::npos) << Out;
  EXPECT_NE(Out.find("__neverd_spu_lq("), std::string::npos) << Out;
  EXPECT_EQ(Out.find("*(uint128_t *)"), std::string::npos) << Out;
}

TEST(FastSPU, TwoLiveSavesHaveIndependentValues) {
  // Save r3 and r4 to different offsets in one frame. Reload in the
  // other order after overwriting both source registers.
  const auto Image =
      spuWords({0x1cf00081, 0x24008083, 0x2400c084, 0x40800003, 0x40800004,
                0x34008085, 0x3400c083, 0x1800c283, 0x1c100081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "pair"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("return r3 + r4;"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Out)) << Out;
}

TEST(FastSPU, ACallCannotOverwriteTheSavedArgumentOrTheLink) {
  const auto Image = spuWords({0x18010183, 0x35000000, 0x24004080, 0x24ff4081,
                               0x1cf40081, 0x24008083, 0x337ffd00, 0x34008085,
                               0x18014183, 0x34010080, 0x1c0c0081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out =
      fasttest::decompile(Image, {{0, "sum"}, {8, "caller"}}, &Stats);
  const auto Caller = fasttest::functionText(Out, "caller");
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Caller.find("sum(r3, r4)"), std::string::npos) << Out;
  EXPECT_NE(Caller.find("+ r3"), std::string::npos) << Out;
  EXPECT_EQ(Caller.find("r0_"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Caller)) << Out;
}

TEST(FastSPU, AStackClobberOrIndirectContinuationIsNotAnIndependentLeaf) {
  for (uint32_t Word : {0x40800001u, 0x40800000u}) { // il $1,0 or il $0,0
    const auto Image = callFromSPUFrame(Word);
    fast::FastDecompileStats Stats;
    const auto Out =
        fasttest::decompile(Image, {{0, "change"}, {8, "caller"}}, &Stats);
    if (!Stats.LeftOut) {
      const auto Caller = fasttest::functionText(Out, "caller");
      EXPECT_NE(Caller.find("__neverd_spu_stq("), std::string::npos) << Out;
      EXPECT_NE(Caller.find("__neverd_spu_enter_frame(0x18,"),
                std::string::npos)
          << Out;
      EXPECT_NE(Caller.find("__spu_entry_word(0, 0)"), std::string::npos)
          << Out;
    }
  }
}

TEST(FastSPU, AMultiBlockFrameStillHasAllPhysicalInputWords) {
  // A branch prevents forwarding the two saves, but cannot erase the
  // code that follows them, including on the path that skips the add.
  const auto Image = spuWords({0x24004080, 0x24ff8081, 0x1cf80081, 0x20000103,
                               0x1c004183, 0x3400c080, 0x1c080081, 0x35000000});
  fast::FastDecompileStats Stats;
  const auto Out = fasttest::decompile(Image, {{0, "guarded"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 8u) << Out;
  EXPECT_NE(Out.find("r0_3 = __spu_entry_word(0, 3);"), std::string::npos)
      << Out;
  EXPECT_NE(Out.find("r1_1 = __spu_entry_word(1, 1);"), std::string::npos)
      << Out;
  EXPECT_NE(Out.find("*(uint128_t *)"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("r3 = __spu_entry_word"), std::string::npos) << Out;
}

TEST(FastSPU, ARegisterSaveRequiresAnUnchangedStackAndNegativeOffset) {
  // Adjust r1 before a negative displacement, or store directly into
  // the back chain of the caller. Neither identifies an entry save.
  for (bool Adjust : {false, true}) {
    const auto Image = Adjust ? spuWords({0x1cf44081, 0x24ffc084, 0x35000000})
                              : spuWords({0x24000084, 0x35000000});
    fast::FastDecompileStats Stats;
    const auto Out = fasttest::decompile(Image, {{0, "other"}}, &Stats);
    EXPECT_EQ(Stats.LeftOut, 1u) << Out;
  }
}

TEST(FastSPU, UnalignedOrCallerOwnedSlotsCannotJustBeForwarded) {
  for (uint32_t Word : {0x1cf44081u, 0x1cfc0081u}) { // ai $1,$1,-47 or -16
    const auto Image = spuWords(
        {Word, 0x24008083, 0x40800003, 0x34008083, 0x1c0c0081, 0x35000000});
    fast::FastDecompileStats Stats;
    const std::string Out = fasttest::decompile(Image, {{0, "other"}}, &Stats);
    EXPECT_NE(Stats.LeftOut, 0u) << Out;
    EXPECT_EQ(Out.find("return r3;"), std::string::npos) << Out;
  }
}

} // namespace
