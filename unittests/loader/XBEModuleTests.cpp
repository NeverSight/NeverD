//===- XBEModuleTests.cpp - Reading original Xbox executables -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading XBE images the tests lay out: the header, sections, certificate
/// and kernel table under each kind of console's key, images no key reads
/// or whose tables the file does not hold, and how identify and a load map
/// and bind one.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/fast/FastDecompile.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/XBE/XBELoader.h"
#include "neverd/loader/XBE/XBEModule.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::xbe;

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes &B, size_t At, uint32_t Value) {
  for (unsigned I = 0; I < 4; ++I)
    B[At + I] = static_cast<uint8_t>(Value >> (8 * I));
}

// The keys of each kind of console, entry first.
struct Keys {
  uint32_t Entry, Table;
};
constexpr Keys kRetail{0xA8FC57AB, 0x5B6D40B6};
constexpr Keys kDebug{0x94859D4B, 0xEFB1F152};
constexpr Keys kChihiro{0x40B5C16E, 0x2290059D};
constexpr Keys kBeta{0xE682F45B, 0x46437DCD};

constexpr uint32_t kBase = 0x10000;
constexpr uint32_t kText = 0x11000, kRData = 0x12000;

// push ebp; mov ebp, esp; push 0x2a; call [0x12000]; mov esp, ebp;
// pop ebp; ret
const uint8_t kCode[] = {0x55, 0x8B, 0xEC, 0x6A, 0x2A, 0xFF, 0x15, 0x00,
                         0x20, 0x01, 0x00, 0x8B, 0xE5, 0x5D, 0xC3};

/// An image of two sections: code at 0x11000, and at 0x12000 a kernel table
/// that names ordinals 49 and 1.
Bytes image(Keys K = kRetail, uint32_t Entry = kText, uint32_t Table = kRData) {
  Bytes B(0x1030, 0);
  B[0] = 'X', B[1] = 'B', B[2] = 'E', B[3] = 'H';
  put32(B, 0x104, kBase);
  put32(B, 0x108, 0x1000); // headers
  put32(B, 0x10C, 0x3000); // image
  put32(B, 0x110, 0x178);  // image header
  put32(B, 0x118, kBase + 0x200);
  put32(B, 0x11C, 2);
  put32(B, 0x120, kBase + 0x300);
  put32(B, 0x128, Entry ^ K.Entry);
  put32(B, 0x158, Table ^ K.Table);
  // The certificate: its size, the title's identifier and its name.
  put32(B, 0x200, 0x1D0);
  put32(B, 0x208, 0x4E440001);
  const std::u16string Title = u"Test Title";
  for (size_t I = 0; I < Title.size(); ++I) {
    B[0x20C + 2 * I] = static_cast<uint8_t>(Title[I]);
    B[0x20C + 2 * I + 1] = static_cast<uint8_t>(Title[I] >> 8);
  }
  // The sections and their names.
  const auto Section = [&](size_t At, uint32_t Flags, uint32_t VA,
                           uint32_t VSize, uint32_t Raw, uint32_t RawSize,
                           uint32_t Name) {
    put32(B, At + 0x00, Flags);
    put32(B, At + 0x04, VA);
    put32(B, At + 0x08, VSize);
    put32(B, At + 0x0C, Raw);
    put32(B, At + 0x10, RawSize);
    put32(B, At + 0x14, Name);
  };
  Section(0x300, section_flags::Executable | section_flags::Preload, kText,
          0x1000, 0x1000, sizeof kCode, kBase + 0x400);
  Section(0x338, section_flags::Preload, kRData, 0x100, 0x1020, 0x10,
          kBase + 0x408);
  const char Names[] = ".text\0\0\0.rdata";
  std::copy(std::begin(Names), std::end(Names), B.begin() + 0x400);
  std::copy(std::begin(kCode), std::end(kCode), B.begin() + 0x1000);
  put32(B, 0x1020, 0x80000031);
  put32(B, 0x1024, 0x80000001);
  return B;
}

std::string failureOf(const Bytes &B) {
  llvm::Expected<Module> M = readXBE(B);
  if (M)
    return {};
  return llvm::toString(M.takeError());
}

TEST(XBEModule, ReadsTheHeaderSectionsCertificateAndKernelTable) {
  const Bytes B = image();
  ASSERT_TRUE(hasXBEHeader(B));
  llvm::Expected<Module> M = readXBE(B);
  ASSERT_TRUE(static_cast<bool>(M)) << llvm::toString(M.takeError());
  EXPECT_EQ(M->Base, kBase);
  EXPECT_EQ(M->HeadersSize, 0x1000u);
  EXPECT_EQ(M->Entry, kText);
  EXPECT_EQ(M->Keys, KeySet::Retail);
  EXPECT_EQ(M->TitleID, 0x4E440001u);
  EXPECT_EQ(M->TitleName, "Test Title");
  ASSERT_EQ(M->Sections.size(), 2u);
  EXPECT_EQ(M->Sections[0].Name, ".text");
  EXPECT_EQ(M->Sections[0].VirtualAddress, kText);
  EXPECT_EQ(M->Sections[0].RawSize, sizeof kCode);
  EXPECT_EQ(M->Sections[1].Name, ".rdata");
  EXPECT_EQ(M->KernelTable, kRData);
  ASSERT_EQ(M->KernelImports.size(), 2u);
  EXPECT_EQ(M->KernelImports[0].Slot, kRData);
  EXPECT_EQ(M->KernelImports[0].Ordinal, 49);
  EXPECT_EQ(M->KernelImports[1].Slot, kRData + 4);
  EXPECT_EQ(M->KernelImports[1].Ordinal, 1);
}

TEST(XBEModule, FindsTheKeyOfEachKindOfConsole) {
  for (const auto &[K, Set] :
       {std::pair{kRetail, KeySet::Retail}, std::pair{kDebug, KeySet::Debug},
        std::pair{kChihiro, KeySet::Chihiro}, std::pair{kBeta, KeySet::Beta}}) {
    llvm::Expected<Module> M = readXBE(image(K));
    ASSERT_TRUE(static_cast<bool>(M)) << llvm::toString(M.takeError());
    EXPECT_EQ(M->Keys, Set) << keySetName(Set).str();
    EXPECT_EQ(M->Entry, kText);
    EXPECT_EQ(M->KernelTable, kRData);
  }
}

TEST(XBEModule, RefusesAnImageNoKeyReads) {
  // An entry in the table's section, which is not code.
  EXPECT_NE(failureOf(image(kRetail, kRData)).find("under no key"),
            std::string::npos);
  // A table that is no table of ordinals: the code's first words.
  EXPECT_NE(failureOf(image(kRetail, kText, kText)).find("under no key"),
            std::string::npos);
  // A table the section's bytes end before its zero, though the file goes
  // on to one.
  Bytes Unended = image();
  put32(Unended, 0x1028, 0x80000002);
  put32(Unended, 0x102C, 0x80000003);
  Unended.resize(0x1040, 0);
  put32(Unended, 0x1030, 0x80000004);
  EXPECT_NE(failureOf(Unended).find("under no key"), std::string::npos);
  // An entry that names no ordinal.
  Bytes Named = image();
  put32(Named, 0x1024, 0x00000001);
  EXPECT_NE(failureOf(Named).find("under no key"), std::string::npos);
  // An ordinal past sixteen bits.
  Bytes Wide = image();
  put32(Wide, 0x1024, 0x80010000);
  EXPECT_NE(failureOf(Wide).find("under no key"), std::string::npos);
}

TEST(XBEModule, RefusesTablesTheFileDoesNotHold) {
  Bytes Short = image();
  Short.resize(0x177);
  EXPECT_NE(failureOf(Short).find("fewer than a header's"), std::string::npos);
  Bytes Past = image();
  put32(Past, 0x310, 0x40);
  EXPECT_NE(failureOf(Past).find("past the end of the file"),
            std::string::npos);
  Bytes Overlap = image();
  put32(Overlap, 0x33C, kText + 0x800);
  EXPECT_NE(failureOf(Overlap).find("lie over those mapped before them"),
            std::string::npos);
  Bytes Table = image();
  put32(Table, 0x120, kBase + 0xFF0);
  EXPECT_NE(failureOf(Table).find("the section table at 0x10FF0"),
            std::string::npos);
  Bytes Name = image();
  put32(Name, 0x314, kBase + 0x2000);
  EXPECT_NE(failureOf(Name).find("name at 0x12000 lies outside the headers"),
            std::string::npos);
  Bytes Certificate = image();
  put32(Certificate, 0x118, kBase + 0xFC0);
  EXPECT_NE(failureOf(Certificate).find("the certificate at 0x10FC0"),
            std::string::npos);
  EXPECT_FALSE(hasXBEHeader(Bytes{'X', 'B', 'E'}));
}

TEST(XBELoader, MapsTheImageAndBindsTheKernelTable) {
  const Bytes B = image(kDebug);
  const auto Buffer = llvm::MemoryBuffer::getMemBuffer(
      llvm::StringRef(reinterpret_cast<const char *>(B.data()), B.size()),
      "game.xbe", /*RequiresNullTerminator=*/false);
  XBELoader L;
  llvm::Expected<BinaryImage> Img = L.loadBuffer(Buffer->getMemBufferRef());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::X86);
  EXPECT_EQ(Img->Bits, Bitness::Bits32);
  EXPECT_EQ(Img->Format, BinaryFormat::Raw);
  EXPECT_EQ(Img->abiFormat(), BinaryFormat::COFF);
  EXPECT_EQ(Img->Base, kBase);
  EXPECT_EQ(Img->Entry, kText);
  // The headers, then each section where it says, filled with zeros past
  // what the file holds.
  ASSERT_EQ(Img->Segments.size(), 3u);
  EXPECT_EQ(Img->Segments[0].VA, kBase);
  EXPECT_FALSE(Img->Segments[0].isExecutable());
  EXPECT_EQ(Img->Segments[1].Name, ".text");
  EXPECT_TRUE(Img->Segments[1].isExecutable());
  EXPECT_FALSE(Img->Segments[1].isWritable());
  EXPECT_EQ(Img->Segments[1].Data.size(), 0x1000u);
  EXPECT_EQ(Img->Segments[1].Data[0], 0x55);
  EXPECT_EQ(Img->Segments[2].Name, ".rdata");
  EXPECT_FALSE(Img->Segments[2].isExecutable());
  ASSERT_EQ(Img->Imports.size(), 2u);
  EXPECT_EQ(Img->Imports[0].Module, kKernelModule);
  EXPECT_EQ(Img->Imports[0].Ordinal, 49);
  EXPECT_EQ(Img->Imports[0].Name, "ord_49");
  EXPECT_EQ(Img->Imports[0].IATAddr, kRData);
  EXPECT_EQ(Img->Imports[1].IATAddr, kRData + 4);
  const Symbol *Start = Img->findSymbolAt(kText);
  ASSERT_NE(Start, nullptr);
  EXPECT_EQ(Start->Name, "start");
  // An image no key reads does not load.
  const Bytes Bad = image(kRetail, kRData);
  const auto BadBuffer = llvm::MemoryBuffer::getMemBuffer(
      llvm::StringRef(reinterpret_cast<const char *>(Bad.data()), Bad.size()),
      "bad.xbe", /*RequiresNullTerminator=*/false);
  llvm::Expected<BinaryImage> Refused =
      L.loadBuffer(BadBuffer->getMemBufferRef());
  ASSERT_FALSE(static_cast<bool>(Refused));
  EXPECT_NE(llvm::toString(Refused.takeError()).find("under no key"),
            std::string::npos);
}

TEST(XBELoader, TheFastRouteCallsTheKernelRoutineBySlot) {
  const Bytes B = image();
  const auto Buffer = llvm::MemoryBuffer::getMemBuffer(
      llvm::StringRef(reinterpret_cast<const char *>(B.data()), B.size()),
      "game.xbe", /*RequiresNullTerminator=*/false);
  XBELoader L;
  llvm::Expected<BinaryImage> Img = L.loadBuffer(Buffer->getMemBufferRef());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::Error Failure = fast::fastDecompile(*Img, {{kText, "start"}}, OS);
  ASSERT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  // The call through the table's first slot is a call of the routine its
  // ordinal names, passed the word pushed for it; how many bytes of it the
  // routine takes off the stack nothing says.
  EXPECT_NE(Text.find("ord_49(0x2a); // stack cleanup unknown"),
            std::string::npos)
      << Text;
}

TEST(XBELoader, IdentifyNamesTheTitleAndALoadPicksTheLoader) {
  const Bytes B = image();
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("xbe-image", "xbe", Path));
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
  EXPECT_EQ(Rows[0].Row, LoadRow::XBE);
  EXPECT_EQ(Rows[0].Description,
            "Original Xbox executable of Test Title (XBE)");
  EXPECT_TRUE(Rows[0].Loadable);
  EXPECT_EQ(Rows[0].TheArch, Arch::X86);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Entry, kText);
  EXPECT_EQ(Img->Imports.size(), 2u);
}

} // namespace
