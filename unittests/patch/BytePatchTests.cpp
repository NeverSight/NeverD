//===- BytePatchTests.cpp - Interactive patch contracts -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// File replay, rejection atomicity, instruction encoding and PC tests.
//===----------------------------------------------------------------------===//

#include "../loader/RPXModuleFixture.h"
#include "../loader/VitaModuleFixture.h"
#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/NativeOperands.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/object/PEChecksum.h"
#include "neverd/patch/Limits.h"
#include "neverd/patch/PatchActions.h"
#include "neverd/patch/PatchIO.h"
#include "neverd/sigs/SignatureDB.h"
#include "neverd/support/BinaryLoading.h"
#include "neverd/support/FilePath.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <sstream>
#include <utility>

using namespace neverd;
using namespace neverd::patch;

namespace {
class BytePatch : public testing::Test {
protected:
  std::filesystem::path Directory, Path;
  BinaryImage Img;
  PatchOverlay Overlay;
  std::optional<InputFile> Input;
  std::vector<uint8_t> Original;
  void SetUp() override {
    llvm::SmallString<128> Name;
    ASSERT_FALSE(
        llvm::sys::fs::createUniqueDirectory("neverd-byte-patch", Name));
    Directory = std::filesystem::u8path(Name.str().str());
    Path = Directory / "input.bin";
    reset({0x75, 0x04, 0xb8, 0x30, 0, 0, 0, 0xc3});
  }
  void TearDown() override {
    std::error_code EC;
    std::filesystem::remove_all(Directory, EC);
  }
  void reset(std::vector<uint8_t> Bytes, Arch A = Arch::X64,
             InstructionMode Mode = InstructionMode::Default) {
    Original = Bytes;
    {
      std::ofstream Out(Path, std::ios::binary);
      Out.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
    }
    Img = {};
    Overlay = {};
    Img.Arch = A;
    Img.Mode = Mode;
    Img.Format = BinaryFormat::Raw;
    Segment S;
    S.VA = 0x1000;
    S.Size = Bytes.size() + 16;
    S.FileSz = Bytes.size();
    S.Data = Bytes;
    S.Data.resize(S.Size);
    S.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Img.Segments.push_back(S);
    Section Section;
    Section.VA = S.VA;
    Section.Size = S.Size;
    Section.FileSz = S.FileSz;
    Section.Data = S.Data;
    Section.Flags = S.Flags;
    Img.Sections.push_back(Section);
    auto Opened = InputFile::open(Path, Img);
    ASSERT_TRUE(bool(Opened)) << llvm::toString(Opened.takeError());
    Input = std::move(*Opened);
  }
  PatchRequest action(PatchKind Kind) {
    PatchRequest R;
    R.Address = 0x1000;
    R.Kind = Kind;
    return R;
  }
  std::string compactRows() const {
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    Stream.SetBuffered();
    writePatchRows(Stream, Overlay);
    Stream.flush();
    return Text;
  }
  std::string compactRanges() const {
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    Stream.SetBuffered();
    writePatchRanges(Stream, Overlay);
    Stream.flush();
    return Text;
  }
  std::string sidecarRows() const {
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    Stream.SetBuffered();
    writePatchSidecarRows(Stream, Overlay);
    Stream.flush();
    return Text;
  }
};

TEST_F(BytePatch, SignatureNamesStayStableButDerivedNoReturnIsWithdrawn) {
  auto Sym = Symbol::makeFunc(0x1000, Original.size());
  Sym.Name = "abort";
  Sym.Origin = NameOrigin::Stated;
  Img.Symbols.push_back(Sym);
  sigs::SignatureDB DB;
  ASSERT_FALSE(DB.loadPatternText("7504B830000000C3 00 0000 0008 :0000 abort\n",
                                  "test"));
  DB.apply(Img, {0x1000});
  ASSERT_EQ(DB.buildNameMap().at(0x1000), "abort");
  EXPECT_TRUE(libc::isNoReturnTarget(Img, 0x1000));
  ASSERT_FALSE(
      Overlay.apply(Img, *Input, 0x1000, {0x90, 0x90}, PatchKind::Nop));
  DB.apply(Img, {0x1000});
  EXPECT_EQ(DB.buildNameMap().at(0x1000), "abort");
  EXPECT_FALSE(libc::isNoReturnTarget(Img, 0x1000));
  auto Restored = Overlay.revert(Img, 0x1000, 2);
  ASSERT_TRUE(bool(Restored)) << llvm::toString(Restored.takeError());
  EXPECT_TRUE(libc::isNoReturnTarget(Img, 0x1000));
}
TEST_F(BytePatch, OverlappingEditsRestoreFileOriginalAndAllImageCopies) {
  ASSERT_FALSE(
      Overlay.apply(Img, *Input, 0x1000, {0x90, 0x90}, PatchKind::Nop));
  ASSERT_FALSE(
      Overlay.apply(Img, *Input, 0x1001, {0xeb, 0x90}, PatchKind::Bytes));
  EXPECT_EQ(Img.Sections[0].Data, Img.Segments[0].Data);
  EXPECT_EQ(Overlay.originalByte(0x1001), 0x04);
  auto N = Overlay.revert(Img, 0x1000, 3);
  ASSERT_TRUE(bool(N)) << llvm::toString(N.takeError());
  EXPECT_EQ(*N, 3u);
  EXPECT_TRUE(Overlay.empty());
  EXPECT_TRUE(std::equal(Original.begin(), Original.end(),
                         Img.Segments[0].Data.begin()));
}

TEST_F(BytePatch, AnalysisSnapshotOwnsSignatureEvidenceWithoutPatternStorage) {
  auto Sym = Symbol::makeFunc(0x1000, Original.size());
  Sym.Name = "abort";
  Sym.Origin = NameOrigin::Stated;
  Img.Symbols.push_back(Sym);
  sigs::SignatureDB DB;
  ASSERT_FALSE(DB.loadPatternText("7504B830000000C3 00 0000 0008 :0000 abort\n",
                                  "snapshot"));
  DB.apply(Img, {0x1000});
  const auto Names = DB.buildNameMap();
  ASSERT_EQ(Names.at(0x1000), "abort");
  auto Snapshot = DB.snapshotForAnalysis();
  DB.clear();
  EXPECT_TRUE(DB.buildNameMap().empty());
  EXPECT_EQ(Snapshot.buildNameMap(), Names);
  ASSERT_EQ(Snapshot.matches().size(), 1u);
  EXPECT_EQ(Snapshot.matches().front().Name, "abort");
  EXPECT_EQ(Snapshot.moduleCount(), 0u);
  EXPECT_EQ(Snapshot.fileCount(), 0u);
}
TEST_F(BytePatch, RejectsRelocationsZeroFillAndAliasesAtomically) {
  Img.CodePtrRelocSlots.insert(0x1000);
  auto E = Overlay.apply(Img, *Input, 0x1004, {0x90}, PatchKind::Bytes);
  EXPECT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
  Img.CodePtrRelocSlots.clear();
  E = Overlay.apply(Img, *Input, 0x1008, {0x90}, PatchKind::Bytes);
  EXPECT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
  Img.Segments.push_back(Img.Segments[0]);
  Img.Segments.back().VA = 0x2000;
  E = Overlay.apply(Img, *Input, 0x1000, {0x90}, PatchKind::Bytes);
  EXPECT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
  EXPECT_TRUE(Overlay.empty());
}
TEST_F(BytePatch, SaysWhichMemoryTheFileHasNoBytesOf) {
  // A section the file holds compressed is in memory whole, and none of its
  // bytes is one of the file's.
  Img.Segments[0].Name = ".text";
  Img.Segments[0].FileOff = InvalidVA;
  for (const va_t Address : {va_t(0x1000), va_t(0x1004)}) {
    const std::string Refusal = llvm::toString(
        Overlay.apply(Img, *Input, Address, {0x90}, PatchKind::Bytes));
    EXPECT_NE(Refusal.find("has no file bytes: .text holds 0 bytes"),
              std::string::npos)
        << Refusal;
  }
  EXPECT_TRUE(Overlay.empty());
  Img.Segments[0].FileOff = 0;
  EXPECT_FALSE(
      bool(Overlay.apply(Img, *Input, 0x1004, {0x90}, PatchKind::Bytes)));
  EXPECT_FALSE(Overlay.empty());
}

TEST_F(BytePatch, RefusesTheFieldsTheSystemWritesInAModule) {
  // The console writes the distances of a Wii U module's branches and the
  // halves of its addresses as it loads the module, over any patch. The
  // image lists none of them; the file does, for each section it holds as it
  // is in memory.
  using namespace rpx_test;
  TestModule Program = program();
  Program.Sections[Text].Flags &= ~kCompressed;
  // Its value is a number the console gives the module.
  Program.OfData.push_back({kData + 12, llvm::ELF::R_PPC_DTPMOD32, Table});
  reset(Program.file());
  auto Loaded = loadBinary(Path);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  Img = std::move(*Loaded);
  EXPECT_TRUE(Img.Relocations.empty());
  auto Opened = InputFile::open(Path, Img);
  ASSERT_TRUE(bool(Opened)) << llvm::toString(Opened.takeError());
  Input = std::move(*Opened);

  const struct {
    va_t Address;
    uint64_t Size, Field;
  } Refused[] = {
      // bl twice, whole, its first and its last byte, and with its neighbors.
      {kText + 0x0C, 4, kText + 0x0C},
      {kText + 0x0C, 1, kText + 0x0C},
      {kText + 0x0F, 1, kText + 0x0C},
      {kText + 0x08, 5, kText + 0x0C},
      {kText + 0x08, 8, kText + 0x0C},
      // The low half of lis r9, counter@ha.
      {kText + 0x14, 4, kText + 0x16},
      {kText + 0x17, 1, kText + 0x16},
      {kData + 14, 1, kData + 12},
  };
  for (const auto &[Address, Size, Field] : Refused) {
    SCOPED_TRACE(testing::Message() << std::hex << Address << "+" << Size);
    const std::string Refusal = llvm::toString(
        Overlay.apply(Img, *Input, Address, std::vector<uint8_t>(Size, 0x60),
                      PatchKind::Bytes));
    EXPECT_NE(Refusal.find("a relocation at 0x" +
                           llvm::utohexstr(Field, /*LowerCase=*/true) +
                           " reaches into the patch"),
              std::string::npos)
        << Refusal;
  }
  EXPECT_TRUE(Overlay.empty());

  // What lies between them is the module's own: stw r0, 20(r1) becomes a nop,
  // and lis r9 loads another register.
  ASSERT_FALSE(bool(Overlay.apply(Img, *Input, kText + 0x08, {0x60, 0, 0, 0},
                                  PatchKind::Bytes)));
  ASSERT_FALSE(bool(Overlay.apply(Img, *Input, kText + 0x14, {0x3D, 0x40},
                                  PatchKind::Bytes)));
  const auto Patched = Directory / "patched.rpx";
  ASSERT_FALSE(bool(exportPatches(Img, *Input, Overlay, Patched)));
  auto Again = loadBinary(Patched);
  ASSERT_TRUE(bool(Again)) << llvm::toString(Again.takeError());
  const uint8_t *Code = Again->readVA(kText + 0x08, 0x10);
  ASSERT_NE(Code, nullptr);
  EXPECT_EQ(llvm::support::endian::read32be(Code), 0x60000000u);
  EXPECT_EQ(llvm::support::endian::read32be(Code + 4), 0x48000025u);
  EXPECT_EQ(llvm::support::endian::read16be(Code + 12), 0x3D40u);
  // The export leaves the file's checksums as they were.
  EXPECT_TRUE(llvm::any_of(Again->LoadDiagnostics, [](const auto &D) {
    return D.Code == "rpx.checksum" &&
           D.Message.find(".text") != std::string::npos;
  }));
}

TEST_F(BytePatch, RefusesWhatTheSystemWritesInAVitaModule) {
  // The console relocates a module as it loads it, and replaces the stub of
  // each imported function with a jump to the function.
  using namespace vita_test;
  const TestModule Program = program();
  const struct {
    va_t Address;
    uint64_t Size, Field;
  } Refused[] = {
      // movw r0, message, its first byte and its last; blx print, with what
      // stands in front of it.
      {kText + 0x04, 1, kText + 0x04},
      {kText + 0x07, 1, kText + 0x04},
      {kText + 0x0C, 4, kText + 0x0E},
      // movt r1 of the address of an imported variable.
      {kText + 0x34, 4, kText + 0x34},
      // Each instruction of a stub.
      {kPrint, 4, kPrint},
      {kPrint + 4, 4, kPrint + 4},
      {kPrint + 0x0B, 1, kPrint + 8},
      {kData + 4, 4, kData + 4},
  };
  // The same places in the ELF file and in a signed one, which has the
  // segments at other offsets.
  for (const bool IsSigned : {false, true}) {
    reset(IsSigned ? Program.signedFile() : Program.file());
    auto Loaded = loadBinary(Path);
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    Img = std::move(*Loaded);
    auto Opened = InputFile::open(Path, Img);
    ASSERT_TRUE(bool(Opened)) << llvm::toString(Opened.takeError());
    Input = std::move(*Opened);
    for (const auto &[Address, Size, Field] : Refused) {
      SCOPED_TRACE(testing::Message() << std::hex << Address << "+" << Size);
      const std::string Refusal = llvm::toString(
          Overlay.apply(Img, *Input, Address, std::vector<uint8_t>(Size, 0),
                        PatchKind::Bytes));
      EXPECT_NE(Refusal.find("relocation at 0x" +
                             llvm::utohexstr(Field, /*LowerCase=*/true) +
                             " reaches into the patch"),
                std::string::npos)
          << Refusal;
    }
    EXPECT_TRUE(Overlay.empty());

    // What lies between them is the module's own: mov r1, r4 becomes a nop,
    // and the number of the last word another one.
    ASSERT_FALSE(bool(Overlay.apply(Img, *Input, kText + 0x0C, {0x00, 0xBF},
                                    PatchKind::Bytes)));
    ASSERT_FALSE(bool(
        Overlay.apply(Img, *Input, kTotal, {7, 0, 0, 0}, PatchKind::Bytes)));
    const auto Patched =
        Directory / (IsSigned ? "patched.self" : "patched.elf");
    ASSERT_FALSE(bool(exportPatches(Img, *Input, Overlay, Patched)));
    auto Again = loadBinary(Patched);
    ASSERT_TRUE(bool(Again)) << llvm::toString(Again.takeError());
    EXPECT_EQ(Again->Entry, Img.Entry);
    const uint8_t *Code = Again->readVA(kText + 0x0C, 2);
    ASSERT_NE(Code, nullptr);
    EXPECT_EQ(llvm::support::endian::read16le(Code), 0xBF00u);
    const uint8_t *Total = Again->readVA(kTotal, 4);
    ASSERT_NE(Total, nullptr);
    EXPECT_EQ(llvm::support::endian::read32le(Total), 7u);
  }

  // A compressed segment has no bytes in the file that a patch could change.
  reset(Program.signedFile(/*IsCompressed=*/true));
  auto Packed = loadBinary(Path);
  ASSERT_TRUE(bool(Packed)) << llvm::toString(Packed.takeError());
  Img = std::move(*Packed);
  auto Opened = InputFile::open(Path, Img);
  ASSERT_TRUE(bool(Opened)) << llvm::toString(Opened.takeError());
  const std::string Refusal = llvm::toString(Overlay.apply(
      Img, *Opened, kText + 0x0C, {0x00, 0xBF}, PatchKind::Bytes));
  EXPECT_NE(Refusal.find("has no file bytes"), std::string::npos) << Refusal;
}

TEST_F(BytePatch, AssemblyCoversWholeInstructionsOnlyWithExplicitConsent) {
  auto R = action(PatchKind::Assemble);
  R.Text = "mov eax, 1";
  auto Refused = planPatch(Img, *Input, Overlay, R);
  ASSERT_FALSE(bool(Refused));
  llvm::consumeError(Refused.takeError());
  R.AllowOverlap = true;
  R.FillNops = false;
  Refused = planPatch(Img, *Input, Overlay, R);
  ASSERT_FALSE(bool(Refused));
  llvm::consumeError(Refused.takeError());
  R.FillNops = true;
  auto Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  EXPECT_EQ(Plan->After, (std::vector<uint8_t>{0xb8, 1, 0, 0, 0, 0x90, 0x90}));
  EXPECT_EQ(Plan->Covers.size(), 2u);
  EXPECT_EQ(Plan->Before.size(), 7u);
  R.Text = "ret";
  Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  EXPECT_EQ(Plan->After, (std::vector<uint8_t>{0xc3, 0x90}));
}
TEST(PatchAssembler, ExplicitFrameSymbolsDoNotGuessUnresolvedVariables) {
  AssemblyRequest R;
  R.Address = 0x1000;
  R.Text = "mov eax, [rsp+var_20]";
  auto Bad = assemble(Arch::X64, R);
  ASSERT_FALSE(bool(Bad));
  llvm::consumeError(Bad.takeError());
  R.Symbols.emplace("var_20", -32);
  auto Bytes = assemble(Arch::X64, R);
  ASSERT_TRUE(bool(Bytes)) << llvm::toString(Bytes.takeError());
  EXPECT_EQ(*Bytes, (std::vector<uint8_t>{0x8b, 0x44, 0x24, 0xe0}));
}
TEST_F(BytePatch, ReplayValidationDoesNotLosePreviousEdits) {
  ASSERT_FALSE(
      Overlay.apply(Img, *Input, 0x1000, {0x90, 0x90}, PatchKind::Nop));
  std::string JSON;
  llvm::raw_string_ostream OS(JSON);
  llvm::json::OStream Output(OS);
  writePatchRows(Output, Overlay);
  auto Rows = parsePatchRows(JSON);
  ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
  (*Rows)[0].Original[0] ^= 1;
  auto E = Overlay.replace(Img, *Input, std::move(*Rows));
  EXPECT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
  EXPECT_EQ(Img.Segments[0].Data[0], 0x90);
  EXPECT_EQ(Overlay.bytes(), 2u);
}
TEST_F(BytePatch, SerializedRowsKeepProtocolAndSidecarBytes) {
  const auto Serialize = [&](unsigned Indent) {
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    llvm::json::OStream Output(Stream, Indent);
    writePatchRows(Output, Overlay);
    return Text;
  };
  EXPECT_EQ(Serialize(0), "[]");
  EXPECT_EQ(Serialize(2), "[]");
  EXPECT_EQ(compactRows(), "[]");
  EXPECT_EQ(compactRanges(), "[]");
  EXPECT_EQ(sidecarRows(), "[]");
  ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1004, {0xff}, PatchKind::Bytes));
  ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1000, {0x90}, PatchKind::Nop));
  const std::string Compact =
      R"([{"addr":"0x0","current":"90","file_off":"0x0","kind":"nop","original":"75","size":1,"va":"0x1000"},{"addr":"0x4","current":"ff","file_off":"0x4","kind":"bytes","original":"00","size":1,"va":"0x1004"}])";
  const std::string Sidecar = R"([
  {
    "addr": "0x0",
    "current": "90",
    "file_off": "0x0",
    "kind": "nop",
    "original": "75",
    "size": 1,
    "va": "0x1000"
  },
  {
    "addr": "0x4",
    "current": "ff",
    "file_off": "0x4",
    "kind": "bytes",
    "original": "00",
    "size": 1,
    "va": "0x1004"
  }
])";
  EXPECT_EQ(Serialize(0), Compact);
  EXPECT_EQ(compactRows(), Compact);
  EXPECT_EQ(Serialize(2), Sidecar);
  EXPECT_EQ(sidecarRows(), Sidecar);
  auto Parsed = parsePatchRows(Sidecar);
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  EXPECT_TRUE(std::equal(Parsed->begin(), Parsed->end(), Overlay.rows().begin(),
                         Overlay.rows().end(),
                         [](const PatchRow &Row, const auto &Entry) {
                           return Row == Entry.second;
                         }));
}
TEST_F(BytePatch, SerializedHexKeepsEveryByteAcrossLargeAndSmallRows) {
  std::vector<uint8_t> Initial(512, 0xcc), Current(256);
  for (size_t I = 0; I < Current.size(); ++I) {
    Current[I] = static_cast<uint8_t>(I);
    Initial[I] = static_cast<uint8_t>(I ^ 0xff);
  }
  reset(std::move(Initial));
  ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1000, Current, PatchKind::Bytes));
  ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1100, {0x90}, PatchKind::Nop));
  ASSERT_EQ(Overlay.rows().size(), 2u);
  for (unsigned Indent : {0u, 2u, 4u}) {
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    llvm::json::OStream Output(Stream, Indent);
    writePatchRows(Output, Overlay);
    auto Rows = parsePatchRows(Text);
    ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
    ASSERT_EQ(Rows->size(), 2u);
    EXPECT_EQ((*Rows)[0].Current, Current);
    EXPECT_EQ((*Rows)[0].Original,
              (std::vector<uint8_t>(Original.begin(), Original.begin() + 256)));
    EXPECT_EQ((*Rows)[1].Current, (std::vector<uint8_t>{0x90}));
    EXPECT_EQ((*Rows)[1].Original, (std::vector<uint8_t>{0xcc}));
    EXPECT_EQ((*Rows)[1].Address, 0x1100u);
    EXPECT_EQ((*Rows)[1].FileOffset, 256u);
    EXPECT_EQ((*Rows)[1].Kind, PatchKind::Nop);
  }
}

TEST_F(BytePatch, SerializedAddressesKeepEveryHexadecimalDigit) {
  std::vector<uint64_t> Bases{0, 0xffff800012340000,
                              std::numeric_limits<uint64_t>::max() - 65536};
  for (unsigned Bits = 4; Bits <= 60; Bits += 4) {
    const uint64_t Boundary = uint64_t{1} << Bits;
    Bases.insert(Bases.end(), {Boundary - 1, Boundary, Boundary + 1});
  }
  const auto Hex = [](uint64_t Value) {
    std::ostringstream Stream;
    Stream << "0x" << std::hex << Value;
    return Stream.str();
  };
  for (uint64_t Base : Bases) {
    SCOPED_TRACE(Hex(Base));
    reset(std::vector<uint8_t>(8192, 0xcc));
    Img.Segments[0].VA = Base;
    Img.Sections[0].VA = Base;
    auto Opened = InputFile::open(Path, Img);
    ASSERT_TRUE(bool(Opened)) << llvm::toString(Opened.takeError());
    Input = std::move(*Opened);
    std::vector<PatchRow> Expected;
    for (uint64_t Offset : {0u, 15u, 16u, 255u, 256u, 4095u, 4096u}) {
      PatchRow Row;
      Row.Address = Base + Offset;
      Row.FileOffset = Offset;
      Row.Original = {0xcc};
      Row.Current = {0x90};
      Row.Kind = Expected.size() % 2 ? PatchKind::Nop : PatchKind::Bytes;
      Expected.push_back(std::move(Row));
    }
    ASSERT_FALSE(Overlay.replace(Img, *Input, Expected));
    llvm::json::Array ExpectedRanges;
    for (const auto &Row : Expected)
      ExpectedRanges.emplace_back(llvm::json::Object{
          {"address", Hex(Row.Address)}, {"size", Row.size()}});
    EXPECT_EQ(compactRanges(),
              llvm::formatv("{0}", llvm::json::Value(std::move(ExpectedRanges)))
                  .str());
    for (unsigned Indent : {0u, 2u, 4u}) {
      SCOPED_TRACE(Indent);
      std::string Text;
      llvm::raw_string_ostream Stream(Text);
      llvm::json::OStream Output(Stream, Indent);
      writePatchRows(Output, Overlay);
      if (Indent == 0)
        EXPECT_EQ(compactRows(), Text);
      if (Indent == 2)
        EXPECT_EQ(sidecarRows(), Text);
      auto Parsed = llvm::json::parse(Text);
      ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
      const auto *Array = Parsed->getAsArray();
      ASSERT_NE(Array, nullptr);
      ASSERT_EQ(Array->size(), Expected.size());
      for (size_t I = 0; I < Expected.size(); ++I) {
        const auto *Object = (*Array)[I].getAsObject();
        ASSERT_NE(Object, nullptr);
        EXPECT_EQ(Object->getString("addr"), Hex(Expected[I].FileOffset));
        EXPECT_EQ(Object->getString("file_off"), Hex(Expected[I].FileOffset));
        EXPECT_EQ(Object->getString("va"), Hex(Expected[I].Address));
      }
      auto Rows = parsePatchRows(Text);
      ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
      EXPECT_EQ(*Rows, Expected);
    }
  }
}

TEST_F(BytePatch, SerializedRowsKeepIndependentSchemaAndNestedFormatting) {
  const uint64_t Sizes[] = {1, 9, 10, 99, 100, 255, 256, 999, 1000, 65536};
  const std::pair<PatchKind, const char *> Kinds[] = {
#define NEVERD_PATCH_KIND(Id, Spelling) {PatchKind::Id, Spelling},
#include "neverd/patch/PatchKinds.def"
  };
  size_t Extent = 0;
  for (uint64_t Size : Sizes)
    Extent += Size + 1;
  const uint64_t Base = std::numeric_limits<uint64_t>::max() - Extent - 16;
  std::vector<uint8_t> Initial(Extent, 0xcc);
  std::vector<PatchRow> Expected;
  uint64_t Offset = 0;
  for (size_t I = 0; I < std::size(Sizes); ++I) {
    PatchRow Row;
    Row.FileOffset = Offset;
    Row.Address = Base + Offset;
    Row.Kind = Kinds[I % std::size(Kinds)].first;
    for (uint64_t J = 0; J < Sizes[I]; ++J) {
      const auto OriginalByte = static_cast<uint8_t>(J);
      Initial[Offset + J] = OriginalByte;
      Row.Original.push_back(OriginalByte);
      Row.Current.push_back(OriginalByte ^ 0xff);
    }
    Expected.push_back(std::move(Row));
    Offset += Sizes[I] + 1;
  }
  reset(std::move(Initial));
  Img.Segments[0].VA = Base;
  Img.Sections[0].VA = Base;
  auto Opened = InputFile::open(Path, Img);
  ASSERT_TRUE(bool(Opened)) << llvm::toString(Opened.takeError());
  Input = std::move(*Opened);
  ASSERT_FALSE(Overlay.replace(Img, *Input, Expected));
  ASSERT_EQ(Overlay.rows().size(), Expected.size());

  const auto Hex = [](uint64_t Value) {
    std::ostringstream Stream;
    Stream << "0x" << std::hex << Value;
    return Stream.str();
  };
  const auto Bytes = [](llvm::ArrayRef<uint8_t> Data) {
    std::ostringstream Stream;
    Stream << std::hex << std::setfill('0');
    for (uint8_t Byte : Data)
      Stream << std::setw(2) << static_cast<unsigned>(Byte);
    return Stream.str();
  };
  llvm::json::Array ExpectedJSON, ExpectedRanges;
  for (size_t I = 0; I < Expected.size(); ++I) {
    const auto &Row = Expected[I];
    ExpectedJSON.emplace_back(
        llvm::json::Object{{"addr", Hex(Row.FileOffset)},
                           {"current", Bytes(Row.Current)},
                           {"file_off", Hex(Row.FileOffset)},
                           {"kind", Kinds[I % std::size(Kinds)].second},
                           {"original", Bytes(Row.Original)},
                           {"size", Sizes[I]},
                           {"va", Hex(Row.Address)}});
    ExpectedRanges.emplace_back(
        llvm::json::Object{{"address", Hex(Row.Address)}, {"size", Sizes[I]}});
  }
  const llvm::json::Value ExpectedValue(std::move(ExpectedJSON));
  const auto Compact = compactRows();
  EXPECT_EQ(Compact, llvm::formatv("{0}", ExpectedValue).str());
  const auto Sidecar = llvm::formatv("{0:2}", ExpectedValue).str();
  EXPECT_EQ(sidecarRows(), Sidecar);
  // Exercise the raw-value wrapper and owner newline used by SDK saves.
  std::string Saved;
  {
    llvm::raw_string_ostream Stream(Saved);
    llvm::json::OStream Output(Stream, 2);
    Output.rawValue(
        [&](llvm::raw_ostream &Raw) { writePatchSidecarRows(Raw, Overlay); });
    Stream << '\n';
  }
  EXPECT_EQ(Saved, Sidecar + '\n');
  EXPECT_EQ(
      compactRanges(),
      llvm::formatv("{0}", llvm::json::Value(std::move(ExpectedRanges))).str());
  auto Parsed = parsePatchRows(Compact);
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  EXPECT_EQ(*Parsed, Expected);
  for (unsigned Indent : {0u, 2u, 4u}) {
    SCOPED_TRACE(Indent);
    const auto Nested = [&](bool UseRows) {
      std::string Text;
      llvm::raw_string_ostream Stream(Text);
      llvm::json::OStream Output(Stream, Indent);
      Output.object([&] {
        Output.attribute("before", true);
        Output.attributeBegin("rows");
        if (UseRows)
          writePatchRows(Output, Overlay);
        else
          Output.value(ExpectedValue);
        Output.attributeEnd();
        Output.attribute("after", "tail");
      });
      return Text;
    };
    EXPECT_EQ(Nested(true), Nested(false));
  }
}

TEST_F(BytePatch, ExportIsExclusiveAndReplaysImmutableInput) {
  ASSERT_FALSE(
      Overlay.apply(Img, *Input, 0x1000, {0xeb}, PatchKind::BranchAlways));
  const auto Output = Directory / "output.bin";
  ASSERT_FALSE(exportPatches(Img, *Input, Overlay, Output));
  std::ifstream Stream(Output, std::ios::binary);
  std::vector<uint8_t> Bytes((std::istreambuf_iterator<char>(Stream)), {});
  auto Expected = Original;
  Expected[0] = 0xeb;
  EXPECT_EQ(Bytes, Expected);
  Stream.close();
  auto E = exportPatches(Img, *Input, Overlay, Output);
  EXPECT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
  std::ifstream Unchanged(Output, std::ios::binary);
  EXPECT_EQ(
      std::vector<uint8_t>((std::istreambuf_iterator<char>(Unchanged)), {}),
      Expected);
  std::ifstream Source(Path, std::ios::binary);
  EXPECT_EQ(std::vector<uint8_t>((std::istreambuf_iterator<char>(Source)), {}),
            Original);
  // Successful and refused exports both consume their temporary files.
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(Directory),
                          std::filesystem::directory_iterator()),
            2);
}
TEST_F(BytePatch, ExportCannotReplaceItsInputOrAnExistingDirectory) {
  ASSERT_FALSE(
      Overlay.apply(Img, *Input, 0x1000, {0xeb}, PatchKind::BranchAlways));
  for (const auto &Output : {Path, Directory}) {
    auto Error = exportPatches(Img, *Input, Overlay, Output);
    ASSERT_TRUE(bool(Error));
    llvm::consumeError(std::move(Error));
    std::ifstream Source(Path, std::ios::binary);
    EXPECT_EQ(
        std::vector<uint8_t>((std::istreambuf_iterator<char>(Source)), {}),
        Original);
  }
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(Directory),
                          std::filesystem::directory_iterator()),
            1);
}
TEST_F(BytePatch, BranchActionsPreserveTargets) {
  auto P = planPatch(Img, *Input, Overlay, action(PatchKind::BranchAlways));
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_EQ(P->After, (std::vector<uint8_t>{0xeb, 0x04}));
  P = planPatch(Img, *Input, Overlay, action(PatchKind::BranchInvert));
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_EQ(P->After, (std::vector<uint8_t>{0x74, 0x04}));
  reset({0x0f, 0x85, 0xfa, 0xff, 0xff, 0xff});
  P = planPatch(Img, *Input, Overlay, action(PatchKind::BranchAlways));
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_EQ(P->After,
            (std::vector<uint8_t>{0xe9, 0xfb, 0xff, 0xff, 0xff, 0x90}));
}
TEST_F(BytePatch, ARMAndAArch64NOPAndBranches) {
  reset({0x40, 0, 0, 0x54}, Arch::AArch64);
  auto P = planPatch(Img, *Input, Overlay, action(PatchKind::BranchAlways));
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_EQ(P->After, (std::vector<uint8_t>{2, 0, 0, 0x14}));
  reset({0, 0, 0, 0x1a}, Arch::ARM, InstructionMode::ARM);
  P = planPatch(Img, *Input, Overlay, action(PatchKind::BranchAlways));
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_EQ(P->After, (std::vector<uint8_t>{0, 0, 0, 0xea}));
  reset({2, 0xd1}, Arch::ARM, InstructionMode::Thumb);
  P = planPatch(Img, *Input, Overlay, action(PatchKind::Nop));
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_EQ(P->After, (std::vector<uint8_t>{0, 0xbf}));
}
TEST_F(BytePatch, ARMInterworkingCallValueUsesAnUnconditionalMove) {
  reset({0x00, 0x00, 0x00, 0xfa}, Arch::ARM, InstructionMode::ARM);
  auto R = action(PatchKind::SkipCallValue);
  R.Value = 42;
  auto Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  EXPECT_EQ(Plan->After, (std::vector<uint8_t>{0x2a, 0x00, 0xa0, 0xe3}));
}

TEST_F(BytePatch, ThumbSkipValueAndITPredicationBoundary) {
  reset({0x00, 0xf0, 0x00, 0xf8}, Arch::ARM, InstructionMode::Thumb);
  auto R = action(PatchKind::SkipCallValue);
  R.Value = 42;
  auto Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  EXPECT_EQ(Plan->After, (std::vector<uint8_t>{0x40, 0xf2, 0x2a, 0x00}));
  reset({0x08, 0xbf, 0x00, 0xf0, 0x00, 0xf8, 0x00, 0xbf}, Arch::ARM,
        InstructionMode::Thumb);
  R.Address = 0x1002;
  Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_FALSE(bool(Plan));
  llvm::consumeError(Plan.takeError());
}

TEST_F(BytePatch, ThumbEditsCannotChangePredicationOutsideTheirRange) {
  // NOP; IT EQ; MOVS r0, #0. Removing only IT would make the untouched MOV
  // unconditional, even though the reviewed bytes do not include it.
  reset({0x00, 0xbf, 0x08, 0xbf, 0x00, 0x20}, Arch::ARM,
        InstructionMode::Thumb);
  auto R = action(PatchKind::FillNops);
  R.Size = 4;
  auto Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_FALSE(bool(Plan));
  llvm::consumeError(Plan.takeError());
  R.Size = 6;
  Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  EXPECT_EQ(Plan->After,
            (std::vector<uint8_t>{0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf}));
  R = action(PatchKind::Nop);
  R.Address = 0x1002;
  Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_FALSE(bool(Plan));
  llvm::consumeError(Plan.takeError());
  R = action(PatchKind::Assemble);
  R.Text = "it eq";
  Plan = planPatch(Img, *Input, Overlay, R);
  ASSERT_FALSE(bool(Plan));
  llvm::consumeError(Plan.takeError());
  EXPECT_TRUE(Overlay.empty());
  EXPECT_TRUE(std::equal(Original.begin(), Original.end(),
                         Img.Segments[0].Data.begin()));
}

TEST_F(BytePatch, OverlapAndPartialRevertReplayMatchesAByteOracle) {
  std::vector<uint8_t> Bytes(128);
  for (size_t I = 0; I < Bytes.size(); ++I)
    Bytes[I] = uint8_t(I);
  reset(Bytes);
  auto Expected = Original;
  std::vector<PatchKind> ExpectedKinds(Bytes.size(), PatchKind::Bytes);
  uint32_t State = 0x831b0ad5;
  const auto Next = [&] {
    State ^= State << 13;
    State ^= State >> 17;
    State ^= State << 5;
    return State;
  };
  for (unsigned Step = 0; Step < 200; ++Step) {
    SCOPED_TRACE(Step);
    const auto First = Next() % Bytes.size();
    const auto Size = 1 + Next() % (Bytes.size() - First);
    if (Step % 3) {
      std::vector<uint8_t> Change(Size);
      for (auto &Byte : Change)
        Byte = uint8_t(Next());
      ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1000 + First, Change,
                                 Step % 2 ? PatchKind::Bytes : PatchKind::Nop));
      std::copy(Change.begin(), Change.end(), Expected.begin() + First);
      std::fill_n(ExpectedKinds.begin() + First, Size,
                  Step % 2 ? PatchKind::Bytes : PatchKind::Nop);
    } else {
      const bool Changed =
          !std::equal(Expected.begin() + First, Expected.begin() + First + Size,
                      Original.begin() + First);
      auto Restored = Overlay.revert(Img, 0x1000 + First, Size);
      ASSERT_EQ(bool(Restored), Changed);
      if (!Restored)
        llvm::consumeError(Restored.takeError());
      std::copy_n(Original.begin() + First, Size, Expected.begin() + First);
    }
    EXPECT_TRUE(std::equal(Expected.begin(), Expected.end(),
                           Img.Segments[0].Data.begin()));
    EXPECT_EQ(Img.Sections[0].Data, Img.Segments[0].Data);
    // An independent byte/tag oracle checks canonical boundaries before
    // replay can normalize a mistakenly split or merged row.
    auto Row = Overlay.rows().begin();
    for (size_t I = 0; I < Expected.size();) {
      if (Expected[I] == Original[I]) {
        ++I;
        continue;
      }
      size_t End = I + 1;
      while (End < Expected.size() && Expected[End] != Original[End] &&
             ExpectedKinds[End] == ExpectedKinds[I])
        ++End;
      ASSERT_NE(Row, Overlay.rows().end());
      EXPECT_EQ(Row->second.FileOffset, I);
      EXPECT_EQ(Row->second.Address, 0x1000 + I);
      EXPECT_EQ(Row->second.size(), End - I);
      EXPECT_EQ(Row->second.Kind, ExpectedKinds[I]);
      ++Row;
      I = End;
    }
    EXPECT_EQ(Row, Overlay.rows().end());
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    llvm::json::OStream Output(Stream);
    writePatchRows(Output, Overlay);
    auto Rows = parsePatchRows(Text);
    ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
    Overlay.clear(Img);
    ASSERT_FALSE(Overlay.replace(Img, *Input, std::move(*Rows)));
    EXPECT_TRUE(std::equal(Expected.begin(), Expected.end(),
                           Img.Segments[0].Data.begin()));
  }
}

TEST_F(BytePatch, ImmutableInputViewsRetainBoundsAndSnapshotOwnership) {
  reset(std::vector<uint8_t>(16384, 0xcc));
  auto Retained = *Input;
  auto View = Retained.view(1, 3);
  ASSERT_TRUE(bool(View)) << llvm::toString(View.takeError());
  EXPECT_EQ(*View, llvm::ArrayRef<uint8_t>(Original).slice(1, 3));
  {
    std::ofstream Changed(Path, std::ios::binary | std::ios::trunc);
    Changed << "different bytes";
  }
  Input.reset();
  EXPECT_EQ(*View, llvm::ArrayRef<uint8_t>(Original).slice(1, 3));
  auto Owned = Retained.read(1, 3);
  ASSERT_TRUE(bool(Owned)) << llvm::toString(Owned.takeError());
  (*Owned)[0] ^= 0xff;
  EXPECT_EQ((*View)[0], Original[1]);
  auto Empty = Retained.view(Original.size(), 0);
  ASSERT_TRUE(bool(Empty)) << llvm::toString(Empty.takeError());
  EXPECT_TRUE(Empty->empty());
  auto EmptyCopy = Retained.read(Original.size(), 0);
  ASSERT_TRUE(bool(EmptyCopy)) << llvm::toString(EmptyCopy.takeError());
  EXPECT_TRUE(EmptyCopy->empty());
  for (auto [Offset, Size] : {std::pair<uint64_t, uint64_t>{Original.size(), 1},
                              {Original.size() + 1, 0},
                              {1, UINT64_MAX},
                              {UINT64_MAX, 1}}) {
    SCOPED_TRACE(Offset);
    auto Bad = Retained.view(Offset, Size);
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
    auto BadCopy = Retained.read(Offset, Size);
    ASSERT_FALSE(bool(BadCopy));
    llvm::consumeError(BadCopy.takeError());
  }
}

TEST_F(BytePatch, FragmentedReplayMatchesIndependentByteAndKindOracles) {
  reset(std::vector<uint8_t>(128, 0xcc));
  uint32_t State = 0x639c03ae;
  const auto Next = [&] {
    State ^= State << 13;
    State ^= State >> 17;
    State ^= State << 5;
    return State;
  };
  for (unsigned Step = 0; Step < 64; ++Step) {
    SCOPED_TRACE(Step);
    auto Expected = Original;
    std::vector<PatchKind> Kinds(Original.size(), PatchKind::Bytes);
    std::vector<PatchRow> Rows;
    for (size_t First = 0; First < Original.size();) {
      const size_t Size =
          std::min<size_t>(1 + Next() % 9, Original.size() - First);
      const auto Kind = Next() % 3 ? PatchKind::Bytes : PatchKind::Nop;
      PatchRow Row{
          First, 0x1000 + First, std::vector<uint8_t>(Size, 0xcc), {}, Kind};
      for (size_t I = 0; I < Size; ++I) {
        const auto Byte = uint8_t(Next() % 4 ? 0x90 : 0xcc);
        Row.Current.push_back(Byte);
        Expected[First + I] = Byte;
        Kinds[First + I] = Kind;
      }
      Rows.push_back(std::move(Row));
      First += Size;
    }
    // Persisted input may split one canonical run, include unchanged bytes,
    // arrive out of order or alternate kinds at adjacent byte boundaries.
    for (size_t I = Rows.size(); I > 1; --I)
      std::swap(Rows[I - 1], Rows[Next() % I]);
    ASSERT_FALSE(Overlay.replace(Img, *Input, std::move(Rows)));
    EXPECT_TRUE(std::equal(Expected.begin(), Expected.end(),
                           Img.Segments[0].Data.begin()));
    EXPECT_EQ(Img.Sections[0].Data, Img.Segments[0].Data);
    auto Row = Overlay.rows().begin();
    uint64_t Changed = 0;
    for (size_t First = 0; First < Expected.size();) {
      if (Expected[First] == Original[First]) {
        ++First;
        continue;
      }
      size_t End = First + 1;
      while (End < Expected.size() && Expected[End] != Original[End] &&
             Kinds[End] == Kinds[First])
        ++End;
      ASSERT_NE(Row, Overlay.rows().end());
      EXPECT_EQ(Row->second.FileOffset, First);
      EXPECT_EQ(Row->second.Address, 0x1000 + First);
      EXPECT_EQ(Row->second.Kind, Kinds[First]);
      EXPECT_EQ(Row->second.Original,
                (std::vector<uint8_t>(Original.begin() + First,
                                      Original.begin() + End)));
      EXPECT_EQ(Row->second.Current,
                (std::vector<uint8_t>(Expected.begin() + First,
                                      Expected.begin() + End)));
      Changed += End - First;
      ++Row;
      First = End;
    }
    EXPECT_EQ(Row, Overlay.rows().end());
    EXPECT_EQ(Overlay.bytes(), Changed);
    Overlay.clear(Img);
    EXPECT_TRUE(std::equal(Original.begin(), Original.end(),
                           Img.Segments[0].Data.begin()));
  }
}

TEST_F(BytePatch, CanonicalReplayKeepsAdjacentSegmentsSeparate) {
  reset(std::vector<uint8_t>(32, 0xcc));
  auto &First = Img.Segments[0];
  First.Size = First.FileSz = 16;
  First.Data.resize(16);
  Segment Second = First;
  Second.VA = 0x1010;
  Second.FileOff = 16;
  Img.Segments.push_back(Second);
  Img.Sections[0].Size = Img.Sections[0].FileSz = 32;
  Img.Sections[0].Data.resize(32);
  std::vector<PatchRow> Rows;
  for (uint64_t Offset : {16, 0})
    Rows.push_back({Offset, 0x1000 + Offset, std::vector<uint8_t>(16, 0xcc),
                    std::vector<uint8_t>(16, 0x90), PatchKind::Bytes});
  ASSERT_FALSE(Overlay.replace(Img, *Input, std::move(Rows)));
  ASSERT_EQ(Overlay.rows().size(), 2u);
  EXPECT_EQ(Overlay.rows().at(0).size(), 16u);
  EXPECT_EQ(Overlay.rows().at(16).size(), 16u);
  EXPECT_EQ(Img.Sections[0].Data, (std::vector<uint8_t>(32, 0x90)));
  auto Reverted = Overlay.revert(Img, 0x100f, 2);
  ASSERT_TRUE(bool(Reverted)) << llvm::toString(Reverted.takeError());
  EXPECT_EQ(*Reverted, 2u);
  EXPECT_EQ(Img.Segments[0].Data.back(), 0xcc);
  EXPECT_EQ(Img.Segments[1].Data.front(), 0xcc);
  EXPECT_EQ(Overlay.rows().at(0).size(), 15u);
  EXPECT_EQ(Overlay.rows().at(17).size(), 15u);
  Overlay.clear(Img);
  EXPECT_EQ(Img.Sections[0].Data, Original);
}

TEST_F(BytePatch, ReplayIndexesKeepNonmonotonicVirtualAddresses) {
  reset(std::vector<uint8_t>(48, 0xcc));
  Img.Segments.clear();
  Img.Sections.clear();
  constexpr va_t High = 0xffff800000002000ULL;
  const std::pair<uint64_t, va_t> Mapping[] = {
      {0, High}, {16, 0x1000}, {32, 0x9000}};
  std::vector<PatchRow> Rows;
  auto Expected = Original;
  for (const auto &[Offset, Address] : Mapping) {
    Segment Segment;
    Segment.VA = Address;
    Segment.FileOff = Offset;
    Segment.Size = Segment.FileSz = 16;
    Segment.Data.assign(16, 0xcc);
    Segment.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Img.Segments.push_back(Segment);
    Section Section;
    Section.VA = Address;
    Section.FileOff = Offset;
    Section.Size = Section.FileSz = 16;
    Section.Data = Segment.Data;
    Section.Flags = Segment.Flags;
    Img.Sections.push_back(Section);
    const auto Byte = uint8_t(0x90 + Offset / 16);
    Rows.push_back({Offset, Address, std::vector<uint8_t>(16, 0xcc),
                    std::vector<uint8_t>(16, Byte), PatchKind::Bytes});
    std::fill(Expected.begin() + Offset, Expected.begin() + Offset + 16, Byte);
  }
  std::reverse(Rows.begin(), Rows.end());
  ASSERT_FALSE(Overlay.replace(Img, *Input, std::move(Rows)));
  ASSERT_EQ(Overlay.rows().size(), 3u);
  EXPECT_EQ(compactRanges(), R"([{"address":"0xffff800000002000","size":16},)"
                             R"({"address":"0x1000","size":16},)"
                             R"({"address":"0x9000","size":16}])");
  for (const auto &[Offset, Address] : Mapping) {
    SCOPED_TRACE(Offset);
    const auto Found = Overlay.rowsIn(Address + 4, 2);
    ASSERT_EQ(Found.size(), 1u);
    EXPECT_EQ(Found.front(), &Overlay.rows().at(Offset));
    EXPECT_EQ(Found.front()->Address, Address);
    EXPECT_EQ(Overlay.originalByte(Address + 4), 0xcc);
    EXPECT_EQ(Img.Segments[Offset / 16].Data,
              (std::vector<uint8_t>(Expected.begin() + Offset,
                                    Expected.begin() + Offset + 16)));
    EXPECT_EQ(Img.Sections[Offset / 16].Data, Img.Segments[Offset / 16].Data);
  }
  const auto All = Overlay.rowsIn(0, UINT64_MAX);
  ASSERT_EQ(All.size(), 3u);
  EXPECT_EQ(All[0]->FileOffset, 16u);
  EXPECT_EQ(All[1]->FileOffset, 32u);
  EXPECT_EQ(All[2]->FileOffset, 0u);
  auto Reverted = Overlay.revert(Img, 0x1004, 3);
  ASSERT_TRUE(bool(Reverted)) << llvm::toString(Reverted.takeError());
  EXPECT_EQ(*Reverted, 3u);
  EXPECT_FALSE(Overlay.changes(0x1004, 3));
  EXPECT_EQ(Overlay.rows().at(16).size(), 4u);
  EXPECT_EQ(Overlay.rows().at(23).size(), 9u);
  EXPECT_EQ(compactRanges(), R"([{"address":"0xffff800000002000","size":16},)"
                             R"({"address":"0x1000","size":4},)"
                             R"({"address":"0x1007","size":9},)"
                             R"({"address":"0x9000","size":16}])");
  std::fill(Expected.begin() + 20, Expected.begin() + 23, 0xcc);
  const auto Output = Directory / "reversed-addresses.bin";
  ASSERT_FALSE(exportPatches(Img, *Input, Overlay, Output));
  std::ifstream Exported(Output, std::ios::binary);
  EXPECT_EQ(
      std::vector<uint8_t>((std::istreambuf_iterator<char>(Exported)), {}),
      Expected);
  std::ifstream Source(Path, std::ios::binary);
  EXPECT_EQ(std::vector<uint8_t>((std::istreambuf_iterator<char>(Source)), {}),
            Original);
  Overlay.clear(Img);
  EXPECT_TRUE(Overlay.empty());
  for (const auto &Segment : Img.Segments)
    EXPECT_EQ(Segment.Data, (std::vector<uint8_t>(16, 0xcc)));
  for (const auto &Section : Img.Sections)
    EXPECT_EQ(Section.Data, (std::vector<uint8_t>(16, 0xcc)));
}

TEST_F(BytePatch, LateInvalidReplayPreservesEveryLiveImageCopy) {
  reset(std::vector<uint8_t>(16, 0xcc));
  ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1001, {0x91}, PatchKind::Bytes));
  const auto BeforeRows = Overlay.rows();
  const auto BeforeSegment = Img.Segments[0].Data;
  const auto BeforeSections = Img.Sections[0].Data;
  const auto BeforeOriginal = Img.BytePatchOriginal;
  for (unsigned Failure = 0; Failure < 4; ++Failure) {
    SCOPED_TRACE(Failure);
    std::vector<PatchRow> Rows{
        {0, 0x1000, {0xcc, 0xcc}, {0x90, 0x90}, PatchKind::Nop},
        {8, 0x1008, {0xcc}, {0x91}, PatchKind::Bytes}};
    switch (Failure) {
    case 0:
      Rows.back().Original[0] = 0xcd;
      break;
    case 1:
      Rows.back().FileOffset = 1;
      Rows.back().Address = 0x1001;
      break;
    case 2:
      Rows.back().Current.clear();
      break;
    case 3:
      Rows.back().Address = 0x1009;
      break;
    }
    auto Error = Overlay.replace(Img, *Input, std::move(Rows));
    ASSERT_TRUE(bool(Error));
    llvm::consumeError(std::move(Error));
    EXPECT_EQ(Overlay.rows(), BeforeRows);
    EXPECT_EQ(Overlay.bytes(), 1u);
    EXPECT_EQ(Img.Segments[0].Data, BeforeSegment);
    EXPECT_EQ(Img.Sections[0].Data, BeforeSections);
    EXPECT_EQ(Img.BytePatchOriginal, BeforeOriginal);
  }
}

TEST_F(BytePatch, DuplicateReplayOffsetsPreserveLiveStateInEveryInputOrder) {
  reset(std::vector<uint8_t>(128, 0xcc));
  ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1001, {0x91}, PatchKind::Bytes));
  const auto BeforeRows = Overlay.rows();
  const auto BeforeSegment = Img.Segments[0].Data;
  const auto BeforeSections = Img.Sections[0].Data;
  const auto BeforeOriginal = Img.BytePatchOriginal;
  std::vector<PatchRow> InputRows;
  for (uint64_t I = 0; I < 32; ++I)
    InputRows.push_back(
        {I * 2, 0x1000 + I * 2, {0xcc}, {0x90}, PatchKind::Bytes});
  InputRows.back() = InputRows[InputRows.size() - 2];
  for (unsigned Order = 0; Order < 3; ++Order) {
    SCOPED_TRACE(Order);
    auto Rows = InputRows;
    if (Order == 1)
      std::reverse(Rows.begin(), Rows.end());
    else if (Order == 2)
      std::rotate(Rows.begin(), Rows.begin() + 11, Rows.end());
    auto Error = Overlay.replace(Img, *Input, std::move(Rows));
    ASSERT_TRUE(bool(Error));
    EXPECT_EQ(llvm::toString(std::move(Error)),
              "patch rows overlap (row at 0x103c)");
    EXPECT_EQ(Overlay.rows(), BeforeRows);
    EXPECT_EQ(Overlay.bytes(), 1u);
    EXPECT_EQ(Img.Segments[0].Data, BeforeSegment);
    EXPECT_EQ(Img.Sections[0].Data, BeforeSections);
    EXPECT_EQ(Img.BytePatchOriginal, BeforeOriginal);
  }
}

TEST_F(BytePatch, MixedKindRowLimitKeepsLocalEditsCanonical) {
  constexpr auto Count = ::neverd::limits::patch::kMaxPatchRows;
  reset(std::vector<uint8_t>(Count, 0xcc));
  std::vector<PatchRow> Rows;
  Rows.reserve(Count);
  for (size_t I = 0; I < Count; ++I)
    Rows.push_back({I,
                    0x1000 + I,
                    {0xcc},
                    {uint8_t(I % 2 ? 0x90 : 0x91)},
                    I % 2 ? PatchKind::Nop : PatchKind::Bytes});
  ASSERT_FALSE(Overlay.replace(Img, *Input, std::move(Rows)));
  ASSERT_EQ(Overlay.rows().size(), Count);
  // Both outside edges and an interior edit join only matching neighbours.
  ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1000, {0x90}, PatchKind::Nop));
  ASSERT_FALSE(
      Overlay.apply(Img, *Input, 0x1000 + Count - 1, {0x91}, PatchKind::Bytes));
  ASSERT_FALSE(
      Overlay.apply(Img, *Input, 0x1000 + Count / 2, {0x90}, PatchKind::Nop));
  EXPECT_EQ(Overlay.rows().size(), Count - 4);
  EXPECT_EQ(Overlay.rows().at(0).size(), 2u);
  EXPECT_EQ(Overlay.rows().at(Count / 2 - 1).size(), 3u);
  EXPECT_EQ(Overlay.rows().at(Count - 2).size(), 2u);
  for (size_t I = 0; I < Count; ++I) {
    const uint8_t Expected = I == 0 || I == Count / 2 ? 0x90
                             : I == Count - 1         ? 0x91
                             : I % 2                  ? 0x90
                                                      : 0x91;
    ASSERT_EQ(Img.Segments[0].Data[I], Expected) << I;
    ASSERT_EQ(Overlay.originalByte(0x1000 + I), 0xcc) << I;
  }
  EXPECT_EQ(Img.Sections[0].Data, Img.Segments[0].Data);
  Overlay.clear(Img);
  EXPECT_TRUE(std::equal(Original.begin(), Original.end(),
                         Img.Segments[0].Data.begin()));
}

TEST_F(BytePatch, SignedPEExportRequiresConsentAndRecomputesChecksum) {
  std::vector<uint8_t> File(0x408);
  const auto W16 = [&](size_t At, uint16_t V) {
    llvm::support::endian::write16le(File.data() + At, V);
  };
  const auto W32 = [&](size_t At, uint32_t V) {
    llvm::support::endian::write32le(File.data() + At, V);
  };
  File[0] = 'M';
  File[1] = 'Z';
  W32(0x3c, 0x80);
  File[0x80] = 'P';
  File[0x81] = 'E';
  W16(0x84, 0x8664);
  W16(0x86, 1);
  W16(0x94, 240);
  W16(0x96, 2);
  constexpr size_t Opt = 0x98;
  W16(Opt, 0x20b);
  W32(Opt + 16, 0x1000);
  llvm::support::endian::write64le(File.data() + Opt + 24, 0x140000000);
  W32(Opt + 32, 0x1000);
  W32(Opt + 36, 0x200);
  W32(Opt + 56, 0x2000);
  W32(Opt + 60, 0x200);
  W32(Opt + 64, 1);
  W16(Opt + 68, 3);
  W32(Opt + 108, 16);
  constexpr size_t Certificate = Opt + 112 + 4 * 8;
  W32(Certificate, 0x400);
  W32(Certificate + 4, 8);
  constexpr size_t Sec = Opt + 240;
  std::copy_n(".text", 5, File.begin() + Sec);
  W32(Sec + 8, 0x200);
  W32(Sec + 12, 0x1000);
  W32(Sec + 16, 0x200);
  W32(Sec + 20, 0x200);
  W32(Sec + 36, 0x60000020);
  File[0x200] = 0xc3;
  W32(0x400, 8);
  W16(0x404, 0x200);
  W16(0x406, 2);
  reset(File);
  Img.Format = BinaryFormat::COFF;
  auto PEInput = InputFile::open(Path, Img);
  ASSERT_TRUE(bool(PEInput)) << llvm::toString(PEInput.takeError());
  Input = std::move(*PEInput);
  auto HeaderPatch = Overlay.apply(Img, *Input, 0x1000, {0}, PatchKind::Bytes);
  ASSERT_TRUE(bool(HeaderPatch));
  llvm::consumeError(std::move(HeaderPatch));
  auto &S = Img.Segments[0];
  S.VA = 0x140001000;
  S.FileOff = 0x200;
  S.FileSz = S.Size = 0x200;
  S.Data.assign(File.begin() + 0x200, File.begin() + 0x400);
  Img.Sections.clear();
  ASSERT_FALSE(Overlay.apply(Img, *Input, S.VA, {0x90}, PatchKind::Nop));
  auto E = exportPatches(Img, *Input, Overlay, Directory / "signed.exe", false);
  ASSERT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
  EXPECT_FALSE(std::filesystem::exists(Directory / "signed.exe"));
  ASSERT_FALSE(
      exportPatches(Img, *Input, Overlay, Directory / "unsigned.exe", true));
  std::ifstream Stream(Directory / "unsigned.exe", std::ios::binary);
  std::vector<uint8_t> Output(std::istreambuf_iterator<char>(Stream), {});
  ASSERT_EQ(Output.size(), File.size());
  EXPECT_EQ(Output[0x200], 0x90);
  EXPECT_EQ(llvm::support::endian::read64le(Output.data() + Certificate), 0u);
  const auto Sum = computePEChecksum(Output, Opt + 64);
  ASSERT_TRUE(Sum.has_value());
  EXPECT_EQ(llvm::support::endian::read32le(Output.data() + Opt + 64), *Sum);
}

TEST_F(BytePatch, MachOSignatureRequiresExplicitUnsignedExport) {
  std::vector<uint8_t> File(0x130);
  const auto W32 = [&](size_t At, uint32_t V) {
    llvm::support::endian::write32le(File.data() + At, V);
  };
  const auto W64 = [&](size_t At, uint64_t V) {
    llvm::support::endian::write64le(File.data() + At, V);
  };
  W32(0, 0xfeedfacf);
  W32(4, 0x01000007);
  W32(8, 3);
  W32(12, 2);
  W32(16, 2);
  W32(20, 88);
  W32(32, 0x19);
  W32(36, 72);
  std::copy_n("__TEXT", 6, File.begin() + 40);
  W64(56, 0x1000);
  W64(64, 0x1000);
  W64(72, 0);
  W64(80, 0x130);
  W32(88, 5);
  W32(92, 5);
  W32(104, 0x1d);
  W32(108, 16);
  W32(112, 0x120);
  W32(116, 16);
  File[0x100] = 0xc3;
  reset(File);
  Img.Format = BinaryFormat::MachO;
  auto Opened = InputFile::open(Path, Img);
  ASSERT_TRUE(bool(Opened)) << llvm::toString(Opened.takeError());
  Input = std::move(*Opened);
  auto E = Overlay.apply(Img, *Input, 0x1000, {0}, PatchKind::Bytes);
  ASSERT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
  ASSERT_FALSE(Overlay.apply(Img, *Input, 0x1100, {0x90}, PatchKind::Nop));
  E = exportPatches(Img, *Input, Overlay, Directory / "signed.macho");
  ASSERT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
  EXPECT_FALSE(std::filesystem::exists(Directory / "signed.macho"));
  ASSERT_FALSE(
      exportPatches(Img, *Input, Overlay, Directory / "unsigned.macho", true));
  std::ifstream Stream(Directory / "unsigned.macho", std::ios::binary);
  std::vector<uint8_t> Output(std::istreambuf_iterator<char>(Stream), {});
  ASSERT_EQ(Output.size(), File.size());
  EXPECT_EQ(Output[0x100], 0x90);
  EXPECT_EQ(llvm::support::endian::read32le(Output.data() + 16), 1u);
  EXPECT_EQ(llvm::support::endian::read32le(Output.data() + 20), 72u);
}

TEST_F(BytePatch, ImmediateSignExtensionAndControlTargetsAreNotGuessed) {
  reset({0x48, 0x83, 0xc0, 0xff});
  auto R = action(PatchKind::Constant);
  R.Value = 0xff;
  auto P = planPatch(Img, *Input, Overlay, R);
  ASSERT_FALSE(bool(P));
  llvm::consumeError(P.takeError());
  R.Value = 7;
  P = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_EQ(P->After.back(), 7);
  reset({0xeb, 0});
  P = planPatch(Img, *Input, Overlay, R);
  ASSERT_FALSE(bool(P));
  llvm::consumeError(P.takeError());
}

TEST_F(BytePatch, PreviewLimitsNeverLimitValidationOrHideTruncation) {
  const auto Limit = limits::patch::kMaxPreviewInstructions;
  reset(std::vector<uint8_t>(Limit + 2, 0x90));
  auto R = action(PatchKind::FillNops);
  R.Size = Limit;
  auto P = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_FALSE(P->CoversTruncated);
  EXPECT_FALSE(P->DecodedTruncated);
  R.Size = Original.size();
  P = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  EXPECT_EQ(P->Covers.size(), Limit);
  EXPECT_EQ(P->Decoded.size(), Limit);
  EXPECT_TRUE(P->CoversTruncated);
  EXPECT_TRUE(P->DecodedTruncated);
  EXPECT_EQ(P->Before, Original);
  EXPECT_EQ(P->After, Original);
  EXPECT_EQ(P->json().getBoolean("decoded_truncated"), true);
  EXPECT_FALSE(P->Warnings.empty());
  // A raw edit may contain data, but an invalid tail beyond the display limit
  // still has to be reported instead of being mistaken for validated code.
  R.Kind = PatchKind::Bytes;
  R.Bytes = Original;
  R.Bytes.back() = 0x0f;
  P = planPatch(Img, *Input, Overlay, R);
  ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
  ASSERT_FALSE(P->Warnings.empty());
  EXPECT_TRUE(P->Warnings.front().getAsString()->contains("do not form"));
  EXPECT_TRUE(Overlay.empty());
}

TEST(PatchAssembler, ARMTargetsDecodeAtRequestedPC) {
  for (const auto Mode : {InstructionMode::ARM, InstructionMode::Thumb})
    for (const auto *Mnemonic : {"b", "bl", "beq"})
      for (uint64_t Target : {0x1010u, 0xff0u}) {
        AssemblyRequest R;
        R.Address = 0x1000;
        R.Mode = Mode;
        R.Text = std::string(Mnemonic) + " " + std::to_string(Target);
        auto Bytes = assemble(Arch::ARM, R);
        ASSERT_TRUE(bool(Bytes))
            << R.Text << ": " << llvm::toString(Bytes.takeError());
        Decoder Dec;
        ASSERT_TRUE(Dec.init(Arch::ARM, Mode));
        DecodedInsn I{};
        ASSERT_TRUE(Dec.decodeOne(Bytes->data(), Bytes->size(), R.Address, I));
        const auto Operands = describeNativeOperands(Dec, I, Arch::ARM, false);
        ASSERT_EQ(Operands.Immediates.size(), 1u);
        EXPECT_EQ(Operands.Immediates.front().Value, Target) << R.Text;
      }
}
TEST(PatchAssembler, DialectsMasmConstantsAndModes) {
  struct Case {
    Arch A;
    InstructionMode Mode;
    bool ATT;
    const char *Text;
    std::vector<uint8_t> Expected;
  };
  for (const Case &C :
       {Case{Arch::X64,
             InstructionMode::Default,
             false,
             "xor eax, eax",
             {0x31, 0xc0}},
        Case{Arch::X64,
             InstructionMode::Default,
             true,
             "xorl %eax, %eax",
             {0x31, 0xc0}},
        Case{Arch::X64, InstructionMode::Default, false, "retn", {0xc3}},
        Case{Arch::X64,
             InstructionMode::Default,
             false,
             "mov al, 30h",
             {0xb0, 0x30}},
        Case{Arch::X64,
             InstructionMode::Default,
             false,
             "mov al, 0x30",
             {0xb0, 0x30}},
        Case{Arch::AArch64,
             InstructionMode::Default,
             false,
             "nop",
             {0x1f, 0x20, 3, 0xd5}},
        Case{Arch::ARM, InstructionMode::Thumb, false, "nop", {0, 0xbf}}}) {
    AssemblyRequest R;
    R.Address = 0x1000;
    R.Mode = C.Mode;
    R.ATT = C.ATT;
    R.Text = C.Text;
    auto Bytes = assemble(C.A, R);
    ASSERT_TRUE(bool(Bytes))
        << C.Text << ": " << llvm::toString(Bytes.takeError());
    EXPECT_EQ(*Bytes, C.Expected) << C.Text;
  }
}
TEST(PatchAssembler, PCRelativeTargetsAndUnresolvedSymbols) {
  AssemblyRequest R;
  R.Address = 0x1000;
  R.Text = "call 0x1010";
  auto Bytes = assemble(Arch::X64, R);
  ASSERT_TRUE(bool(Bytes)) << llvm::toString(Bytes.takeError());
  EXPECT_EQ(*Bytes, (std::vector<uint8_t>{0xe8, 0x0b, 0, 0, 0}));
  R.Text = "b 0x1010";
  Bytes = assemble(Arch::AArch64, R);
  ASSERT_TRUE(bool(Bytes)) << llvm::toString(Bytes.takeError());
  EXPECT_EQ(*Bytes, (std::vector<uint8_t>{4, 0, 0, 0x14}));
  R.Text = "call missing_symbol";
  Bytes = assemble(Arch::X64, R);
  EXPECT_FALSE(bool(Bytes));
  llvm::consumeError(Bytes.takeError());
  R.Text = "jmp short 0x1010";
  Bytes = assemble(Arch::X64, R);
  EXPECT_FALSE(bool(Bytes));
  llvm::consumeError(Bytes.takeError());
  R.Text = "nop; ret";
  Bytes = assemble(Arch::X64, R);
  EXPECT_FALSE(bool(Bytes));
  llvm::consumeError(Bytes.takeError());
}
} // namespace
