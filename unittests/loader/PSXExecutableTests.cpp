//===- PSXExecutableTests.cpp - Reading PlayStation executables -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading PS-X EXEs the tests lay out: the header, executables whose
/// program the file does not hold or whose entry lies outside it, and how
/// identify, a load and the fast route read one.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/fast/FastDecompile.h"
#include "neverd/loader/ELF/MIPSImageMetadata.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/PSX/PSXExecutable.h"
#include "neverd/loader/PSX/PSXLoader.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::psx;

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes &B, size_t At, uint32_t Value) {
  for (unsigned I = 0; I < 4; ++I)
    B[At + I] = static_cast<uint8_t>(Value >> (8 * I));
}

constexpr uint32_t kProgram = 0x80010000, kHelper = 0x80010020;

// start:  addiu sp, sp, -24; sw ra, 20(sp); jal helper;
//         addiu a0, zero, 42 (in the delay slot); lw ra, 20(sp);
//         addiu sp, sp, 24; jr ra; nop
// helper: jr ra; addiu v0, a0, 1 (in the delay slot)
const uint32_t kCode[] = {0x27BDFFE8, 0xAFBF0014, 0x0C004008, 0x2404002A,
                          0x8FBF0014, 0x27BD0018, 0x03E00008, 0x00000000,
                          0x03E00008, 0x24820001};

Bytes executable() {
  Bytes B(kProgramOffset + 0x800, 0);
  std::memcpy(B.data(), "PS-X EXE", 8);
  put32(B, 0x10, kProgram);
  put32(B, 0x14, 0x80018000);
  put32(B, 0x18, kProgram);
  put32(B, 0x1C, 0x800);
  put32(B, 0x28, 0x80010800);
  put32(B, 0x2C, 0x400);
  put32(B, 0x30, 0x801FFFF0);
  const char Marker[] = "Sony Computer Entertainment Inc. for Test area";
  std::memcpy(B.data() + 0x4C, Marker, sizeof Marker - 1);
  for (size_t I = 0; I < std::size(kCode); ++I)
    put32(B, kProgramOffset + 4 * I, kCode[I]);
  return B;
}

std::string failureOf(const Bytes &B) {
  llvm::Expected<Executable> E = readPSX(B);
  if (E)
    return {};
  return llvm::toString(E.takeError());
}

llvm::Expected<BinaryImage> load(const Bytes &B) {
  const auto Buffer = llvm::MemoryBuffer::getMemBuffer(
      llvm::StringRef(reinterpret_cast<const char *>(B.data()), B.size()),
      "game.exe", /*RequiresNullTerminator=*/false);
  PSXLoader L;
  return L.loadBuffer(Buffer->getMemBufferRef());
}

TEST(PSXExecutable, ReadsTheHeader) {
  const Bytes B = executable();
  ASSERT_TRUE(hasPSXHeader(B));
  llvm::Expected<Executable> E = readPSX(B);
  ASSERT_TRUE(static_cast<bool>(E)) << llvm::toString(E.takeError());
  EXPECT_EQ(E->Entry, kProgram);
  EXPECT_EQ(E->GlobalPointer, 0x80018000u);
  EXPECT_EQ(E->ProgramAddress, kProgram);
  EXPECT_EQ(E->ProgramSize, 0x800u);
  EXPECT_EQ(E->ZeroFillAddress, 0x80010800u);
  EXPECT_EQ(E->ZeroFillSize, 0x400u);
  EXPECT_EQ(E->StackBase, 0x801FFFF0u);
  EXPECT_EQ(E->StackOffset, 0u);
  EXPECT_EQ(E->Marker, "Sony Computer Entertainment Inc. for Test area");
}

TEST(PSXExecutable, RefusesWhatTheFileDoesNotHold) {
  Bytes Short = executable();
  Short.resize(0x7FF);
  EXPECT_NE(failureOf(Short).find("fewer than the header's 2048"),
            std::string::npos);
  Bytes Past = executable();
  put32(Past, 0x1C, 0x1000);
  EXPECT_NE(failureOf(Past).find("run past the end of the file"),
            std::string::npos);
  Bytes Empty = executable();
  put32(Empty, 0x1C, 0);
  EXPECT_NE(failureOf(Empty).find("names no program bytes"), std::string::npos);
  Bytes Outside = executable();
  put32(Outside, 0x10, kProgram + 0x800);
  EXPECT_NE(failureOf(Outside).find("the entry 0x80010800 is no instruction"),
            std::string::npos);
  Bytes Unaligned = executable();
  put32(Unaligned, 0x10, kProgram + 2);
  EXPECT_NE(failureOf(Unaligned).find("is no instruction"), std::string::npos);
  Bytes Over = executable();
  put32(Over, 0x28, kProgram + 0x7FC);
  EXPECT_NE(failureOf(Over).find("lies over the program"), std::string::npos);
  Bytes Wrapped = executable();
  put32(Wrapped, 0x18, 0xFFFFFC00);
  put32(Wrapped, 0x10, 0xFFFFFC00);
  EXPECT_NE(failureOf(Wrapped).find("ends past the address space"),
            std::string::npos);
  EXPECT_FALSE(hasPSXHeader(Bytes{'P', 'S', '-', 'X'}));
}

TEST(PSXLoader, MapsTheProgramAndTheZeroFill) {
  llvm::Expected<BinaryImage> Img = load(executable());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::MIPS32EL);
  EXPECT_EQ(Img->Bits, Bitness::Bits32);
  EXPECT_EQ(Img->Format, BinaryFormat::Raw);
  EXPECT_EQ(Img->abiFormat(), BinaryFormat::ELF);
  EXPECT_EQ(Img->Entry, kProgram);
  ASSERT_TRUE(Img->MIPS.has_value());
  EXPECT_EQ(Img->MIPS->ABI, MIPSABI::O32);
  EXPECT_EQ(Img->MIPS->HistoricalISA, 1);
  EXPECT_EQ(Img->MIPS->ISARevision, 0);
  ASSERT_TRUE(Img->MIPS->EntryGP.has_value());
  EXPECT_EQ(*Img->MIPS->EntryGP, 0x80018000u);
  ASSERT_EQ(Img->Segments.size(), 2u);
  EXPECT_EQ(Img->Segments[0].VA, kProgram);
  EXPECT_TRUE(Img->Segments[0].isExecutable());
  EXPECT_TRUE(Img->Segments[0].isWritable());
  EXPECT_EQ(Img->Segments[0].Data.size(), 0x800u);
  EXPECT_EQ(Img->Segments[1].VA, 0x80010800u);
  EXPECT_FALSE(Img->Segments[1].isExecutable());
  EXPECT_EQ(Img->Segments[1].Data.size(), 0x400u);
  const Symbol *Start = Img->findSymbolAt(kProgram);
  ASSERT_NE(Start, nullptr);
  EXPECT_EQ(Start->Name, "start");
}

/// The fast text of the two functions of the program in \p File.
std::string fastText(const Bytes &File) {
  llvm::Expected<BinaryImage> Img = load(File);
  if (!Img) {
    ADD_FAILURE() << llvm::toString(Img.takeError());
    return {};
  }
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::Error Failure =
      fast::fastDecompile(*Img, {{kProgram, "start"}, {kHelper, "helper"}}, OS);
  if (Failure)
    ADD_FAILURE() << llvm::toString(std::move(Failure));
  return Text;
}

// The call made in the delay slot's wake passes the argument the slot set,
// and its result is returned. The code waits for its loads, so its text says
// nothing of the processor's timing.
TEST(PSXLoader, TheFastRouteReadsTheProgram) {
  const std::string Text = fastText(executable());
  EXPECT_NE(Text.find("    return helper(0x2a);\n"), std::string::npos) << Text;
  EXPECT_NE(Text.find("    return a0 + 1;\n"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__neverd"), std::string::npos) << Text;
}

// The processor has no value for the instruction right behind a load. A
// function that uses it there is left out alone.
TEST(PSXLoader, AFunctionThatIsAheadOfItsLoadIsLeftOut) {
  Bytes File = executable();
  // start: ...; lw ra, 20(sp); jr ra
  put32(File, kProgramOffset + 0x14, 0x03E00008);
  put32(File, kProgramOffset + 0x18, 0x27BD0018);
  const std::string Text = fastText(File);
  EXPECT_NE(Text.find("start at 0x80010000 is left out: the instruction at "
                      "0x80010014 uses a register before the processor has "
                      "delivered it"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("    return a0 + 1;\n"), std::string::npos) << Text;
}

TEST(PSXLoader, IdentifyNamesTheRegionAndALoadPicksTheLoader) {
  const Bytes B = executable();
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("psx-exe", "exe", Path));
  {
    std::ofstream Out(Path.str().str(), std::ios::binary);
    Out.write(reinterpret_cast<const char *>(B.data()), B.size());
  }
  const std::vector<LoadCandidate> Rows = identifyFile(Path.str().str());
  const auto Picked = Loader::create(Path.str().str());
  llvm::Expected<BinaryImage> Img =
      Picked ? Picked->load(Path.str().str())
             : llvm::Expected<BinaryImage>(llvm::createStringError(
                   llvm::inconvertibleErrorCode(), "no loader"));
  llvm::sys::fs::remove(Path);
  ASSERT_FALSE(Rows.empty());
  EXPECT_EQ(Rows[0].Row, LoadRow::PSX);
  EXPECT_EQ(Rows[0].Description,
            "PlayStation executable (PS-X EXE): Sony Computer Entertainment "
            "Inc. for Test area");
  EXPECT_TRUE(Rows[0].Loadable);
  EXPECT_EQ(Rows[0].TheArch, Arch::MIPS32EL);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Entry, kProgram);
}

} // namespace
