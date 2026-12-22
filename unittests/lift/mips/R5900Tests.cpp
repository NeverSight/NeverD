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

#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <string>
#include <vector>

using namespace neverd;

namespace {

// ELF32, little-endian: MIPS III with the R5900's machine and EABI64, as
// the console's GCC links its programs, or with o32 in 32-bit mode, as
// Clang builds for -march=r5900.
constexpr uint32_t kEABI64 = 0x20924001, kO32 = 0x20921101, kN32 = 0x20920021;

mips_test::ELFBytes file(uint32_t Flags, std::initializer_list<uint32_t> Code) {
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

Lifted lift(uint32_t Flags, std::initializer_list<uint32_t> Code) {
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

TEST(R5900Pipeline, AMultimediaInstructionNoSourceDefinesIsRefusedByName) {
  // pmaxw v0, a0, a1; jr ra; nop
  const auto L = lift(kEABI64, {0x708510c8, 0x03e00008, 0});
  ASSERT_EQ(L.Result.FunctionAudits.size(), 1u) << L.Result.Error;
  const auto &Unsupported =
      L.Result.FunctionAudits.front().UnsupportedInstructions;
  ASSERT_EQ(Unsupported.size(), 1u);
  EXPECT_EQ(Unsupported.front(), 0x10100u);
}

TEST(R5900Pipeline, O32CodeNeedsNoMarksOfTiming) {
  // mult a0, a1; mflo v0; jr ra; nop: the R5900 interlocks HI and LO.
  const auto L = lift(kO32, {0x00850018, 0x00001012, 0x03e00008, 0});
  ASSERT_TRUE(clean(L)) << L.Result.Error << L.Text;
  EXPECT_NE(L.Text.find(" * "), std::string::npos) << L.Text;
  EXPECT_EQ(L.Text.find("historical"), std::string::npos) << L.Text;
}

} // namespace
