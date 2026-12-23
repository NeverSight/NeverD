//===- R5900Tests.cpp - The PlayStation 2's R5900 -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// R5900 files the tests lay out, for EABI with 64-bit registers as the
/// console's tools build them and for o32 as Clang does: what the loader
/// admits, which words the decoder reads, and how the default route lifts
/// the Emotion Engine's multiply, its 128-bit loads and stores and EABI's
/// arguments, encoded as GNU binutils assembles them.
//===----------------------------------------------------------------------===//

#include "MIPSFixtures.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

// ELF32, little-endian: MIPS III with the R5900's machine and EABI64, as
// the console's GCC links its programs, or with o32 in 32-bit mode, as
// Clang builds for -march=r5900.
constexpr uint32_t kEABI64 = 0x20924001, kO32 = 0x20921101, kN32 = 0x20920021;

mips_test::ELFBytes file(uint32_t Flags, llvm::ArrayRef<uint32_t> Code) {
  mips_test::ELFBytes File(Arch::MIPS32EL);
  File.put(36, Flags, 4);
  size_t At = 0x100;
  for (uint32_t Word : Code) {
    File.put(At, Word, 4);
    At += 4;
  }
  return File;
}

struct Lifted {
  PipelineResult Result;
  std::string Text;
};

Lifted lift(uint32_t Flags, llvm::ArrayRef<uint32_t> Code) {
  auto File = file(Flags, Code);
  Lifted Out;
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  if (!Image) {
    Out.Text = llvm::toString(Image.takeError());
    return Out;
  }
  auto Symbol = Symbol::makeFunc(Image->Entry, 4 * Code.size());
  Symbol.Name = "f";
  Image->Symbols.push_back(std::move(Symbol));
  PipelineOptions Options;
  Options.OnlyFunctionEntries = {Image->Entry};
  Options.EmitDumpOutput = false;
  llvm::LLVMContext Context;
  Out.Result = Pipeline().run(*Image, Context, Options);
  if (Out.Result.Success && Out.Result.HighFuncs.size() == 1) {
    CEmitterOptions Emit;
    Emit.TheArch = Image->Arch;
    Emit.Format = BinaryFormat::ELF;
    Emit.Image = &*Image;
    llvm::raw_string_ostream Stream(Out.Text);
    HighCEmitter().emit(Out.Result.HighFuncs, Stream, Emit);
  }
  return Out;
}

bool clean(const Lifted &L) {
  return L.Result.Success && L.Result.FunctionAudits.size() == 1 &&
         L.Result.FunctionAudits.front().UnsupportedInstructions.empty();
}

TEST(R5900Loader, AdmitsEABI64AndO32FilesAndRefusesOthers) {
  for (const uint32_t Flags : {kEABI64, kO32, kN32}) {
    auto File = file(Flags, {0x03e00008, 0});
    std::vector<LoadCandidate> Rows;
    ELFLoader::identify(File.buffer(), Rows);
    ASSERT_EQ(Rows.size(), 1u);
    ASSERT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_TRUE(Image->MIPS);
    EXPECT_TRUE(Image->MIPS->R5900);
    EXPECT_EQ(Image->MIPS->HistoricalISA, 3u);
    EXPECT_EQ(Image->getPointerSize(), 4u);
    if (Flags == kO32 || Flags == kN32) {
      EXPECT_EQ(Image->Arch,
                Flags == kO32 ? Arch::MIPS64O32EL : Arch::MIPS64N32EL);
      continue;
    }
    EXPECT_EQ(Image->Arch, Arch::MIPS64EABIEL);
    EXPECT_EQ(Rows[0].TheArch, Arch::MIPS64EABIEL);
    EXPECT_EQ(Image->MIPS->ABI, MIPSABI::EABI64);
    // EABI passes eight integer arguments in a0-a3 and t0-t3, the rest in
    // words of eight bytes from the stack pointer, with no home area.
    const auto &TRI = getTargetRegInfo(Arch::MIPS64EABIEL);
    const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
    ASSERT_EQ(Layout.Registers.size(), 8u);
    EXPECT_EQ(Layout.Registers.back(), mipsreg::r(11));
    EXPECT_EQ(Layout.SlotBytes, 8u);
    EXPECT_EQ(Layout.EntryStackBase, 0);
    EXPECT_STREQ(TRI.GetRegName(mipsreg::r(11), 8), "t3");
    EXPECT_STREQ(TRI.GetRegName(mipsreg::upper(4), 8), "a0_upper");
    EXPECT_STREQ(TRI.GetRegName(mipsreg::LO1, 8), "lo1");
    EXPECT_EQ(
        guaranteedEntryStackAlignment(Arch::MIPS64EABIEL, BinaryFormat::ELF),
        8u);
  }
  // GNU tools add an ABI record that names the R5900's instructions as an
  // extension of MIPS III with 64-bit GPRs, a single-precision hard-float
  // ABI and 64-bit CPR1; without the machine in the header it is refused.
  for (const uint32_t Flags : {kEABI64, 0x20004001u}) {
    auto File = file(Flags, {0x03e00008, 0});
    File.abiFlags();
    File.Bytes[0xe2] = 3;
    File.Bytes[0xe3] = 0;
    File.Bytes[0xe4] = 2;
    File.Bytes[0xe5] = 2;
    File.Bytes[0xe7] = 2;
    File.put(0xe8, 6, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    EXPECT_EQ(bool(Image), Flags == kEABI64) << std::hex << Flags;
    if (!Image)
      llvm::consumeError(Image.takeError());
  }
  // A later MIPS IV file, or one that names EABI and n32 at once, names no
  // R5900 this reads.
  for (const uint32_t Flags : {0x30924001u, 0x20924021u}) {
    auto File = file(Flags, {0x03e00008, 0});
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    EXPECT_FALSE(bool(Image));
    llvm::consumeError(Image.takeError());
  }
  mips_test::ELFBytes Big(Arch::MIPS32);
  Big.put(36, kEABI64, 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(Big.buffer());
  EXPECT_FALSE(bool(Image));
  llvm::consumeError(Image.takeError());
}

TEST(R5900Decode, ReadsItsOwnWordsAndNotThoseItLacks) {
  auto File = file(kEABI64, {0x03e00008, 0});
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Decoder D;
  ASSERT_TRUE(D.init(*Image));
  const auto Decode = [&](uint32_t Word) {
    uint8_t Bytes[4] = {uint8_t(Word), uint8_t(Word >> 8), uint8_t(Word >> 16),
                        uint8_t(Word >> 24)};
    DecodedInsn Out;
    const int Size = D.decodeOne(Bytes, 4, 0x10100, Out);
    return std::make_pair(Size, std::string(Size > 0 ? Out.Raw->mnemonic : ""));
  };
  // mult a0,a1,a2; lq a0,16(a1); sq a0,0(a1); madd a0,a1,a2; mult1;
  // paddw; and MIPS IV's movn.
  EXPECT_EQ(Decode(0x00a62018).second, "mult");
  EXPECT_EQ(Decode(0x78a40010).second, "lq");
  EXPECT_EQ(Decode(0x7ca40000).second, "sq");
  EXPECT_EQ(Decode(0x70a62000).second, "madd");
  EXPECT_EQ(Decode(0x70a62018).second, "mult1");
  EXPECT_EQ(Decode(0x70a62008).second, "paddw");
  EXPECT_GT(Decode(0x00a6200b).first, 0); // movn a0,a1,a2
  // dmult, ll, sc, ldc1 and add.d: the R5900 has none of them.
  for (const uint32_t Word :
       {0x00a6001cu, 0xc0a40000u, 0xe0a40000u, 0xd4a40000u, 0x46222000u})
    EXPECT_EQ(Decode(Word).first, 0) << std::hex << Word;
}

// Every word of the Emotion Engine binutils assembles has a name: its own
// instructions, its breakpoint and performance counter registers, the
// moves, loads and stores of the vector unit's registers and its macro
// instructions, whose destination mask joins the mnemonic, and the
// coprocessor instructions it shares with MIPS III. A word that sets a
// field its form leaves clear has none.
TEST(R5900Decode, NamesEveryEmotionEngineAndVectorUnitWord) {
  auto File = file(kEABI64, {0x03e00008, 0});
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Decoder D;
  ASSERT_TRUE(D.init(*Image));
  const auto Text = [&](uint32_t Word) {
    uint8_t Bytes[4] = {uint8_t(Word), uint8_t(Word >> 8), uint8_t(Word >> 16),
                        uint8_t(Word >> 24)};
    DecodedInsn Out;
    if (D.decodeOne(Bytes, 4, 0x10100, Out) != 4)
      return std::string();
    std::string Line = Out.Raw->mnemonic;
    if (Out.Raw->op_str[0])
      Line += std::string(" ") + Out.Raw->op_str;
    return Line;
  };
  const std::pair<uint32_t, const char *> Named[] = {
      {0x4be31068, "vadd.xyzw $vf1, $vf2, $vf3"},
      {0x4b831040, "vaddx.xy $vf1, $vf2, $vf3x"},
      {0x4a20291c, "vmulq.w $vf4, $vf5, $Q"},
      {0x4bc0323f, "vmaddai.xyz $ACC, $vf6, $I"},
      {0x4bc20afe, "vopmula.xyz $ACC, $vf1, $vf2"},
      {0x4bc208ee, "vopmsub.xyz $vf3, $vf1, $vf2"},
      {0x4bc209ff, "vclipw.xyz $vf1, $vf2w"},
      {0x4ac111fd, "vabs.yz $vf1, $vf2"},
      {0x4a031070, "viadd $vi1, $vi2, $vi3"},
      {0x4a011772, "viaddi $vi1, $vi2, -3"},
      {0x4a000838, "vcallms 0x100"},
      {0x4a00d839, "vcallmsr $vi27"},
      {0x4a0002ff, "vnop"},
      {0x4a0003bf, "vwaitq"},
      {0x4a820bbc, "vdiv $Q, $vf1x, $vf2y"},
      {0x4b2203bd, "vsqrt $Q, $vf2z"},
      {0x4a620bbe, "vrsqrt $Q, $vf1w, $vf2x"},
      {0x4a2323fc, "vmtir $vi3, $vf4y"},
      {0x4b8113fd, "vmfir.xy $vf1, $vi2"},
      {0x4a4113fe, "vilwr.z $vi1, ($vi2)"},
      {0x4b0113ff, "viswr.x $vi1, ($vi2)"},
      {0x4be1137c, "vlqi.xyzw $vf1, ($vi2++)"},
      {0x4be20b7d, "vsqi.xyzw $vf1, ($vi2++)"},
      {0x4b01137e, "vlqd.x $vf1, (--$vi2)"},
      {0x4a220b7f, "vsqd.w $vf1, (--$vi2)"},
      {0x4b01043c, "vrnext.x $vf1, $R"},
      {0x4ac1043d, "vrget.yz $vf1, $R"},
      {0x4a000c3e, "vrinit $R, $vf1x"},
      {0x4a60143f, "vrxor $R, $vf2w"},
      {0x4be1113d, "vitof4.xyzw $vf1, $vf2"},
      {0x4be1117f, "vftoi15.xyzw $vf1, $vf2"},
      {0x4be1133c, "vmove.xyzw $vf1, $vf2"},
      {0x4be1133d, "vmr32.xyzw $vf1, $vf2"},
      {0x4be20abe, "vmula.xyzw $ACC, $vf1, $vf2"},
      {0x4be112bc, "vadda.xyzw $ACC, $vf2, $vf1"},
      {0x48220800, "qmfc2 $v0, $vf1"},
      {0x48220801, "qmfc2.i $v0, $vf1"},
      {0x48a20800, "qmtc2 $v0, $vf1"},
      {0x48421800, "cfc2 $v0, $vi3"},
      {0x48c2e001, "ctc2.i $v0, $vi28"},
      {0xd8810010, "lqc2 $vf1, 16($a0)"},
      {0xfbbffff0, "sqc2 $vf31, -16($sp)"},
      {0x4002c000, "mfbpc $v0"},
      {0x4084c007, "mtdvbm $a0"},
      {0x4002c803, "mfpc $v0, 1"},
      {0x4084c800, "mtps $a0, 0"},
      {0x0000040f, "sync.p"},
      {0x00001028, "mfsa $v0"},
      {0x04980003, "mtsab $a0, 3"},
      {0x42000038, "ei"},
      {0x49010001, "bc2t 0x10108"},
      {0x41000001, "bc0f 0x10108"}};
  for (const auto &[Word, Line] : Named)
    EXPECT_EQ(Text(Word), Line) << std::hex << Word;
  // mfc0 v0, Count; cache 7, 0(a0); tlbwi; eret; sync.
  const std::pair<uint32_t, const char *> Shared[] = {{0x40024800, "mfc0"},
                                                      {0xbc870000, "cache"},
                                                      {0x42000002, "tlbwi"},
                                                      {0x42000018, "eret"},
                                                      {0x0000000f, "sync"}};
  for (const auto &[Word, Mnemonic] : Shared)
    EXPECT_EQ(Text(Word).substr(0, std::strlen(Mnemonic)), Mnemonic)
        << std::hex << Word;
  // vmulq with ft set, vnop with fs set, a move with bit 1 set, COP2's
  // unused rs 3 and dmfc0, which the R5900 lacks.
  for (const uint32_t Word :
       {0x4a21291cu, 0x4a0012ffu, 0x48220802u, 0x48600000u, 0x40224800u})
    EXPECT_EQ(Text(Word), "") << std::hex << Word;
}

TEST(R5900Pipeline, AMultiplyThatNamesItsDestinationWritesIt) {
  // mult v0, a0, a1; jr ra; nop
  const auto L = lift(kEABI64, {0x00851018, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  EXPECT_NE(L.Text.find(" * "), std::string::npos) << L.Text;
  EXPECT_NE(L.Text.find("return "), std::string::npos) << L.Text;
}

TEST(R5900Pipeline, EABITakesItsEighthArgumentInT3) {
  // addu v0, a0, t3; jr ra; nop
  const auto L = lift(kEABI64, {0x008b1021, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  ASSERT_EQ(L.Result.MedFuncs.size(), 1u);
  const auto &Params = L.Result.MedFuncs.front().Params;
  ASSERT_EQ(Params.size(), 8u);
  EXPECT_EQ(Params.back().RegOff, mipsreg::r(11));
}

TEST(R5900Pipeline, AQuadwordCopyMovesBothHalvesFromAnAlignedAddress) {
  // lq t0, 16(a0); sq t0, 0(a1); jr ra; nop
  const auto L = lift(kEABI64, {0x78880010, 0x7ca80000, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  // Both halves come from (a0 + 16) & -16 and go to a1 & -16.
  EXPECT_NE(L.Text.find("0x10 & -16)"), std::string::npos) << L.Text;
  EXPECT_NE(L.Text.find("(arg1 & -16)"), std::string::npos) << L.Text;
  EXPECT_NE(L.Text.find(") + 8)"), std::string::npos) << L.Text;
}

TEST(R5900Pipeline, MultimediaLanesAreComputedFromBothHalves) {
  // pcpyld v0, a0, a1: v0's high half takes a0's low half and its low half
  // a1's; paddw v1, v0, a2 adds each word; sq v1, 0(a3); jr ra; nop
  const auto L =
      lift(kEABI64, {0x70851389, 0x70461808, 0x7ce30000, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  EXPECT_NE(L.Text.find("arg3 & -16"), std::string::npos) << L.Text;
  // pextlw v0, a0, a1 interleaves the low words, rt's first.
  const auto P = lift(kEABI64, {0x70851488, 0x7ce20000, 0x03e00008, 0});
  ASSERT_TRUE(clean(P)) << P.Result.Error << P.Text;
}

// The multimedia instructions whose lanes the PCSX2 interpreter defines:
// saturating additions and subtractions, maxima and minima, magnitudes,
// shifts, interleavings and exchanges, and the moves of the 128-bit HI and
// LO, each between two pcpyld and an sq.
TEST(R5900Pipeline, TheInterpretersMultimediaLanesAreLifted) {
  // paddsw, psubub, pmaxh, pabsh, pinth, pexcw, psraw 17, psravw,
  // pextub, and pmthi v0 then pmfhi t1
  for (const uint32_t Word :
       {0x70434c08u, 0x70434e68u, 0x704349c8u, 0x70034968u, 0x70434a89u,
        0x70034fa9u, 0x70034c7fu, 0x704348e9u, 0x70434ea8u}) {
    SCOPED_TRACE(std::to_string(Word));
    // pcpyld v0, a0, a1; pcpyld v1, a2, a3; Word; sq t1, 0(t0); jr ra; nop
    const auto L = lift(
        kEABI64, {0x70851389, 0x70c71b89, Word, 0x7d090000, 0x03e00008, 0});
    ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  }
  const auto M = lift(
      kEABI64, {0x70851389, 0x70400229, 0x70004a09, 0x7d090000, 0x03e00008, 0});
  ASSERT_TRUE(clean(M)) << M.Result.Error << M.Text;
}

TEST(R5900Pipeline, AMultimediaInstructionNoSourceDefinesIsRefusedByName) {
  // pmaddw v0, a0, a1, whose high words the PCSX2 interpreter derives from
  // a multiply error it emulates rather than a definition; jr ra; nop
  const auto L = lift(kEABI64, {0x70851009, 0x03e00008, 0});
  ASSERT_EQ(L.Result.FunctionAudits.size(), 1u) << L.Result.Error;
  const auto &Unsupported =
      L.Result.FunctionAudits.front().UnsupportedInstructions;
  ASSERT_EQ(Unsupported.size(), 1u);
  EXPECT_EQ(Unsupported.front(), 0x10100u);
}

// The shift-amount register and QFSRV, the formats of HI and LO, the
// colour packs and the lane multiplies and divides the PCSX2 interpreter
// defines, after two pcpyld.
TEST(R5900Pipeline, TheShiftAmountAndTheLaneMultipliesAreLifted) {
  // mtsab zero, 5; qfsrv t1, v0, v1; sq t1, 0(t0)
  // pmthi v0; pmtlo v1; pmfhl.slw t1; sq t1, 0(t0)
  // pext5 t1, v1; sq; padsbh t1, v0, v1; sq; phmadh t1, v0, v1; sq
  // pmultuw t1, v0, v1; sq; pdivbw v0, v1; pmfhi t1; sq
  const std::vector<std::vector<uint32_t>> Bodies = {
      {0x04180005, 0x70434ee8, 0x7d090000},
      {0x70400229, 0x70600269, 0x700048b0, 0x7d090000},
      {0x70034f88, 0x7d090000},
      {0x70434928, 0x7d090000},
      {0x70434c49, 0x7d090000},
      {0x70434b29, 0x7d090000},
      {0x70430749, 0x70004a09, 0x7d090000}};
  for (const auto &Body : Bodies) {
    SCOPED_TRACE(std::to_string(Body.front()));
    std::vector<uint32_t> Words = {0x70851389, 0x70c71b89};
    Words.insert(Words.end(), Body.begin(), Body.end());
    Words.insert(Words.end(), {0x03e00008, 0});
    const auto L = lift(kEABI64, Words);
    ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  }
}

// The instructions the lifter does not model are refused by name, not
// lifted as something else: the interrupt enable, FCSR, the vector unit
// and the breakpoint registers.
TEST(R5900Pipeline, ItsOtherInstructionsAreRefusedByName) {
  // ei; di; cfc1 v0, $31; sqrt.s with its operand in fs, as GNU as writes
  // it; vadd.xyzw; qmfc2 v0, $vf1; lqc2 $vf1, 16(a0); mfbpc v0
  for (const uint32_t Word :
       {0x42000038u, 0x42000039u, 0x4442f800u, 0x46006004u, 0x4be31068u,
        0x48220800u, 0xd8810010u, 0x4002c000u}) {
    SCOPED_TRACE(std::to_string(Word));
    const auto L = lift(kEABI64, {Word, 0x03e00008, 0});
    ASSERT_EQ(L.Result.FunctionAudits.size(), 1u) << L.Result.Error;
    EXPECT_EQ(L.Result.FunctionAudits.front().UnsupportedInstructions,
              std::vector<va_t>{0x10100});
  }
}

// SYNC.P waits for the instructions before it as a SYNC does. A
// prefetch is lifted as MIPS IV's, whose source the C writer refuses as
// it refuses every prefetch's. A branch on coprocessor 0's or 2's
// condition carries its delay slot along and is refused by name, not
// read as a branch on a register.
TEST(R5900Pipeline, PipelineSyncIsLiftedAndPrefetchAsMIPSIVs) {
  // sync.p; jr ra; nop
  const auto L = lift(kEABI64, {0x0000040f, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  // pref 0, 0(a0); jr ra; nop
  EXPECT_THROW(lift(kEABI64, {0xcc800000, 0x03e00008, 0}), std::runtime_error);
  // bc2f, bc2t, bc0f or bc0t over addiu v0, a0, 1; nop; jr ra; move v0, a1
  for (const uint32_t Branch :
       {0x49000002u, 0x49010002u, 0x41000002u, 0x41010002u}) {
    SCOPED_TRACE(std::to_string(Branch));
    const auto B =
        lift(kEABI64, {Branch, 0, 0x24820001, 0x03e00008, 0x00a01025});
    ASSERT_EQ(B.Result.FunctionAudits.size(), 1u) << B.Result.Error;
    EXPECT_EQ(B.Result.FunctionAudits.front().UnsupportedInstructions,
              std::vector<va_t>{0x10100});
  }
}

// The floating-point unit's arithmetic is not IEEE 754's: each instruction
// is a native operation that C output runs on the processor's own unit,
// written out word by word.
TEST(R5900Pipeline, FloatingArithmeticRunsOnTheProcessorsOwnUnit) {
  // lwc1 $f0, 0(a0); lwc1 $f1, 0(a1); add.s $f2, $f0, $f1; swc1 $f2, 0(a2);
  // jr ra; nop
  const auto L = lift(
      kEABI64, {0xc4800000, 0xc4a10000, 0x46010080, 0xe4c20000, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  EXPECT_NE(L.Text.find("neverd_r5900_add_s("), std::string::npos) << L.Text;
  // add.s $f0, $f2, $f4 as the helper runs it.
  EXPECT_NE(L.Text.find(".word 1174671360"), std::string::npos) << L.Text;
  EXPECT_EQ(L.Text.find(" + "), std::string::npos) << L.Text;
}

// MULA.S writes the accumulator, which MADD.S reads: the helper puts the
// accumulator in place with SUBA.S of zero and reads it back with MSUB.S of
// zeros, both exact.
TEST(R5900Pipeline, TheAccumulatorCarriesAMultiplyIntoAMultiplyAdd) {
  // mula.s $f12, $f13; madd.s $f0, $f14, $f15; swc1 $f0, 0(a0); jr ra; nop
  const auto L =
      lift(kEABI64, {0x460d601a, 0x460f701c, 0xe4800000, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  EXPECT_NE(L.Text.find("neverd_r5900_mula_s("), std::string::npos) << L.Text;
  EXPECT_NE(L.Text.find("neverd_r5900_madd_s("), std::string::npos) << L.Text;
  // suba.s $f6, $f8 and msub.s $f0, $f8, $f8.
  EXPECT_NE(L.Text.find(".word 1174941721"), std::string::npos) << L.Text;
  EXPECT_NE(L.Text.find(".word 1174945821"), std::string::npos) << L.Text;
}

// A comparison writes the unit's one condition, which BC1T tests.
TEST(R5900Pipeline, AComparisonSetsTheConditionABranchTests) {
  // c.lt.s $f12, $f13; bc1t 1f; li v0, 0; jr ra; nop; 1: jr ra; li v0, 1
  const auto L = lift(kEABI64, {0x460d6034, 0x45010003, 0x24020000, 0x03e00008,
                                0, 0x03e00008, 0x24020001});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  EXPECT_NE(L.Text.find("neverd_r5900_c_lt_s("), std::string::npos) << L.Text;
  EXPECT_NE(L.Text.find("fcsr >> 23"), std::string::npos) << L.Text;
}

// Moves, ABS.S, NEG.S and MOV.S change bits the processor's manual names,
// which C writes as they are.
TEST(R5900Pipeline, FloatingMovesKeepTheirBits) {
  // abs.s $f0, $f12; mfc1 v0, $f0; jr ra; nop
  const auto L = lift(kEABI64, {0x46006005, 0x44020000, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  EXPECT_EQ(L.Text.find("neverd_r5900"), std::string::npos) << L.Text;
  EXPECT_NE(L.Text.find("& 0x7FFFFFFF"), std::string::npos) << L.Text;
}

TEST(R5900Pipeline, O32CodeNeedsNoMarksOfTiming) {
  // mult a0, a1; mflo v0; jr ra; nop: the R5900 interlocks HI and LO.
  const auto L = lift(kO32, {0x00850018, 0x00001012, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  EXPECT_NE(L.Text.find(" * "), std::string::npos) << L.Text;
  EXPECT_EQ(L.Text.find("historical"), std::string::npos) << L.Text;
}

} // namespace
