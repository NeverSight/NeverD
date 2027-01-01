//===- COFFFunctionListingTests.cpp - PE function ownership ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/COFF/COFFException.h"
#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/ExceptionWindowsEH.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SHA256.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace neverd;

constexpr uint32_t TextRVA = 0x1000;
constexpr uint32_t TextOffset = 0x200;
constexpr uint32_t PDataOffset = 0x400;
constexpr uint32_t XDataOffset = 0x600;
constexpr uint32_t SymbolOffset = 0x800;
constexpr std::array<Arch, 3> Architectures = {Arch::X64, Arch::ARM,
                                               Arch::AArch64};

uint64_t imageBase(Arch A) { return A == Arch::ARM ? 0x400000 : 0x140000000; }
uint32_t functionSize(Arch A) {
  return A == Arch::X64 ? 11 : A == Arch::ARM ? 4 : 12;
}
uint16_t machine(Arch A) {
  return A == Arch::X64   ? llvm::COFF::IMAGE_FILE_MACHINE_AMD64
         : A == Arch::ARM ? llvm::COFF::IMAGE_FILE_MACHINE_ARMNT
                          : llvm::COFF::IMAGE_FILE_MACHINE_ARM64;
}

void put16(std::vector<uint8_t> &Bytes, size_t Offset, uint16_t Value) {
  llvm::support::endian::write16le(Bytes.data() + Offset, Value);
}
void put32(std::vector<uint8_t> &Bytes, size_t Offset, uint32_t Value) {
  llvm::support::endian::write32le(Bytes.data() + Offset, Value);
}
void put64(std::vector<uint8_t> &Bytes, size_t Offset, uint64_t Value) {
  llvm::support::endian::write64le(Bytes.data() + Offset, Value);
}
void putName(std::vector<uint8_t> &Bytes, size_t Offset, llvm::StringRef Name) {
  std::memcpy(Bytes.data() + Offset, Name.data(), Name.size());
}
void putCode(std::vector<uint8_t> &Bytes, size_t Offset, Arch A) {
  if (A == Arch::X64) {
    // push rbp; mov rbp,rsp; mov eax,42; pop rbp; ret.
    constexpr uint8_t Code[] = {0x55, 0x48, 0x89, 0xe5, 0xb8, 0x2a,
                                0,    0,    0,    0x5d, 0xc3};
    std::memcpy(Bytes.data() + Offset, Code, sizeof(Code));
  } else if (A == Arch::ARM) {
    // push {r4,lr}; pop {r4,pc}.
    put16(Bytes, Offset, 0xb510);
    put16(Bytes, Offset + 2, 0xbd10);
  } else {
    // sub sp,sp,#16; add sp,sp,#16; ret.
    put32(Bytes, Offset, 0xd10043ff);
    put32(Bytes, Offset + 4, 0x910043ff);
    put32(Bytes, Offset + 8, 0xd65f03c0);
  }
}

// A genuine function-definition auxiliary record follows foo. LLVM must skip
// those 18 bytes as a record, rather than interpreting them as another symbol.
void appendSymbols(std::vector<uint8_t> &Bytes, uint32_t Offset, Arch A,
                   bool Alias) {
  const size_t Records = Alias ? 3 : 2;
  Bytes.resize(Offset + Records * 18 + 4, 0);
  auto Write = [&](size_t Record, llvm::StringRef Name, bool Auxiliary) {
    const size_t At = Offset + Record * 18;
    putName(Bytes, At, Name);
    put32(Bytes, At + 8, A == Arch::ARM ? 1 : 0);
    put16(Bytes, At + 12, 1);    // .text section, one-based.
    put16(Bytes, At + 14, 0x20); // Function derived type.
    Bytes[At + 16] = llvm::COFF::IMAGE_SYM_CLASS_EXTERNAL;
    Bytes[At + 17] = Auxiliary ? 1 : 0;
  };
  Write(0, "foo", true);
  put32(Bytes, Offset + 18 + 4, functionSize(A)); // Aux TotalSize.
  if (Alias)
    Write(2, "alias", false);
  put32(Bytes, Offset + Records * 18, 4); // Empty COFF string table.
}

// A complete tiny PE32/PE32+ image with one bounded function, standard section
// alignment, typed COFF definitions, and matching x64 or ARM packed unwind.
std::vector<uint8_t> makePE(Arch A, bool Symbols, bool Alias, bool Unwind,
                            bool Exports = false) {
  const bool Is32 = A == Arch::ARM;
  const uint32_t Optional = 0x98;
  const uint16_t OptionalSize = Is32 ? 224 : 240;
  const uint32_t Directories = Optional + (Is32 ? 96 : 112);
  const uint32_t Sections = Optional + OptionalSize;
  std::vector<uint8_t> Bytes(SymbolOffset, 0);
  putName(Bytes, 0, "MZ");
  put32(Bytes, 0x3c, 0x80);
  putName(Bytes, 0x80, llvm::StringRef("PE\0\0", 4));
  put16(Bytes, 0x84, machine(A));
  put16(Bytes, 0x86, 3);
  put32(Bytes, 0x8c, Symbols ? SymbolOffset : 0);
  put32(Bytes, 0x90, Symbols ? (Alias ? 3 : 2) : 0);
  put16(Bytes, 0x94, OptionalSize);
  put16(Bytes, 0x96, Is32 ? 0x102 : 0x22);
  put16(Bytes, Optional, Is32 ? 0x10b : 0x20b);
  put32(Bytes, Optional + 4, 0x200);
  put32(Bytes, Optional + 8, 0x400);
  put32(Bytes, Optional + 16, TextRVA | (Is32 ? 1 : 0));
  put32(Bytes, Optional + 20, TextRVA);
  if (Is32) {
    put32(Bytes, Optional + 24, 0x2000);
    put32(Bytes, Optional + 28, static_cast<uint32_t>(imageBase(A)));
    put32(Bytes, Optional + 72, 0x100000);
    put32(Bytes, Optional + 76, 0x1000);
    put32(Bytes, Optional + 80, 0x100000);
    put32(Bytes, Optional + 84, 0x1000);
    put32(Bytes, Optional + 92, 16);
  } else {
    put64(Bytes, Optional + 24, imageBase(A));
    put64(Bytes, Optional + 72, 0x100000);
    put64(Bytes, Optional + 80, 0x1000);
    put64(Bytes, Optional + 88, 0x100000);
    put64(Bytes, Optional + 96, 0x1000);
    put32(Bytes, Optional + 108, 16);
  }
  put32(Bytes, Optional + 32, 0x1000);
  put32(Bytes, Optional + 36, 0x200);
  put16(Bytes, Optional + 40, 6);
  put16(Bytes, Optional + 48, 6);
  put32(Bytes, Optional + 56, 0x4000);
  put32(Bytes, Optional + 60, 0x200);
  put16(Bytes, Optional + 68, 3); // Console subsystem.
  const uint32_t PDataSize = A == Arch::X64 ? 12 : 8;
  if (Unwind) {
    put32(Bytes, Directories + 3 * 8, 0x2000);
    put32(Bytes, Directories + 3 * 8 + 4, PDataSize);
  }
  auto Section = [&](unsigned I, llvm::StringRef Name, uint32_t RVA,
                     uint32_t Size, uint32_t FileOffset, uint32_t Flags) {
    const size_t At = Sections + I * 40;
    putName(Bytes, At, Name);
    put32(Bytes, At + 8, Size);
    put32(Bytes, At + 12, RVA);
    put32(Bytes, At + 16, 0x200);
    put32(Bytes, At + 20, FileOffset);
    put32(Bytes, At + 36, Flags);
  };
  Section(0, ".text", TextRVA, functionSize(A), TextOffset, 0x60000020);
  Section(1, ".pdata", 0x2000, PDataSize, PDataOffset, 0x40000040);
  Section(2, ".xdata", 0x3000, Exports ? 0x100 : 8, XDataOffset, 0x40000040);
  putCode(Bytes, TextOffset, A);
  put32(Bytes, PDataOffset, TextRVA);
  if (A == Arch::X64) {
    put32(Bytes, PDataOffset + 4, TextRVA + functionSize(A));
    put32(Bytes, PDataOffset + 8, 0x3000);
    constexpr uint8_t Codes[] = {1, 4, 2, 5, 4, 3, 1, 0x50};
    std::memcpy(Bytes.data() + XDataOffset, Codes, sizeof(Codes));
  } else {
    const uint32_t Packed = A == Arch::ARM ? 1 | (2 << 2) | (1 << 20)
                                           : 1 | functionSize(A) | (1 << 23);
    put32(Bytes, PDataOffset + 4, Packed);
  }
  if (Exports) {
    put32(Bytes, Directories, 0x3020);
    put32(Bytes, Directories + 4, 0x80);
    const size_t Table = XDataOffset + 0x20;
    put32(Bytes, Table + 12, 0x3060); // Image name.
    put32(Bytes, Table + 16, 1);      // Ordinal base.
    put32(Bytes, Table + 20, 2);      // EAT entries, two legitimate aliases.
    put32(Bytes, Table + 24, 2);
    put32(Bytes, Table + 28, 0x3048);
    put32(Bytes, Table + 32, 0x3050);
    put32(Bytes, Table + 36, 0x3058);
    put32(Bytes, XDataOffset + 0x48, TextRVA | (Is32 ? 1 : 0));
    put32(Bytes, XDataOffset + 0x4c, TextRVA | (Is32 ? 1 : 0));
    put32(Bytes, XDataOffset + 0x50, 0x3070); // Names sorted: alias, foo.
    put32(Bytes, XDataOffset + 0x54, 0x3078);
    put16(Bytes, XDataOffset + 0x58, 1);
    put16(Bytes, XDataOffset + 0x5a, 0);
    putName(Bytes, XDataOffset + 0x60, "fixture.exe");
    putName(Bytes, XDataOffset + 0x70, "alias");
    putName(Bytes, XDataOffset + 0x78, "foo");
  }
  if (Symbols)
    appendSymbols(Bytes, SymbolOffset, A, Alias);
  return Bytes;
}

std::vector<uint8_t> makeObject() {
  std::vector<uint8_t> Bytes(0x60, 0);
  put16(Bytes, 0, llvm::COFF::IMAGE_FILE_MACHINE_AMD64);
  put16(Bytes, 2, 1);
  put32(Bytes, 8, 0x60);
  put32(Bytes, 12, 3); // foo + its auxiliary record + alias.
  putName(Bytes, 20, ".text");
  put32(Bytes, 20 + 16, functionSize(Arch::X64));
  put32(Bytes, 20 + 20, 0x40);
  put32(Bytes, 20 + 36, 0x60500020); // Code, RX, 16-byte alignment.
  putCode(Bytes, 0x40, Arch::X64);
  appendSymbols(Bytes, 0x60, Arch::X64, true);
  return Bytes;
}

std::vector<std::string> functionNames(const BinaryImage &Img) {
  std::vector<std::string> Names;
  for (const Symbol *S : Img.getFunctionSymbols())
    Names.push_back(S->Name);
  std::sort(Names.begin(), Names.end());
  return Names;
}

class COFFFunctionListingTest : public NeverDLiftTest {
protected:
  fs::path writeFixture(const std::vector<uint8_t> &Bytes) {
    const fs::path Path = tmpFile("function-listing.bin");
    std::ofstream Output(Path, std::ios::binary);
    Output.write(reinterpret_cast<const char *>(Bytes.data()),
                 static_cast<std::streamsize>(Bytes.size()));
    EXPECT_TRUE(Output.good());
    return Path;
  }
};

TEST_F(COFFFunctionListingTest,
       TypedDefinitionsOwnUnwindEntriesForEveryPEArch) {
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    COFFLoader Loader;
    auto Image = Loader.load(writeFixture(makePE(A, true, false, true)));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(functionNames(*Image), (std::vector<std::string>{"foo"}));
    ASSERT_EQ(Image->getFunctionSymbols().size(), 1u);
    EXPECT_EQ(Image->getFunctionSymbols()[0]->Addr, imageBase(A) + TextRVA);
    EXPECT_EQ(Image->getFunctionSymbols()[0]->Size, functionSize(A));
    ASSERT_EQ(Image->ExceptionMetadata.Functions.size(), 1u);
    EXPECT_EQ(Image->ExceptionMetadata.Functions[0].ParseStatus,
              ExceptionParseStatus::Complete);
  }
}

TEST_F(COFFFunctionListingTest,
       SameAddressTypedAndExportAliasesRemainDistinct) {
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    COFFLoader Loader;
    auto Image = Loader.load(writeFixture(makePE(A, true, true, true, true)));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(functionNames(*Image),
              (std::vector<std::string>{"alias", "foo"}));
    ASSERT_EQ(Image->Exports.size(), 2u);
    std::vector<std::string> ExportNames;
    for (const Symbol *S : Image->getFunctionSymbols()) {
      EXPECT_EQ(S->Addr, imageBase(A) + TextRVA);
      EXPECT_EQ(S->Size, functionSize(A));
    }
    for (const Export &E : Image->Exports) {
      EXPECT_EQ(E.Addr, imageBase(A) + TextRVA);
      ExportNames.push_back(E.Name);
    }
    std::sort(ExportNames.begin(), ExportNames.end());
    EXPECT_EQ(ExportNames, (std::vector<std::string>{"alias", "foo"}));
  }
}

TEST_F(COFFFunctionListingTest, UnnamedUnwindEntriesStillProduceFunctions) {
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    COFFLoader Loader;
    auto Image = Loader.load(writeFixture(makePE(A, false, false, true)));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    const auto Functions = Image->getFunctionSymbols();
    ASSERT_EQ(Functions.size(), 1u);
    EXPECT_EQ(Functions[0]->Name,
              Symbol::makeFunc(imageBase(A) + TextRVA).Name);
    EXPECT_EQ(Functions[0]->Size, functionSize(A));
  }
}

std::vector<uint8_t> makeTwoFunctionX64PE() {
  auto Bytes = makePE(Arch::X64, false, false, true);
  constexpr uint32_t SecondRVA = TextRVA + 11;
  constexpr uint8_t SecondCode[] = {0x55, 0x48, 0x89, 0xe5, 0xb8, 0x2b,
                                    0,    0,    0,    0x5d, 0xc3};
  std::memcpy(Bytes.data() + TextOffset + 11, SecondCode, sizeof(SecondCode));
  put32(Bytes, PDataOffset + 12, SecondRVA);
  put32(Bytes, PDataOffset + 16, SecondRVA + 11);
  put32(Bytes, PDataOffset + 20, 0x3008);
  constexpr uint8_t Codes[] = {1, 4, 2, 5, 4, 3, 1, 0x50};
  std::memcpy(Bytes.data() + XDataOffset + 8, Codes, sizeof(Codes));
  const uint32_t Optional = 0x98;
  const uint32_t Directories = Optional + 112;
  const uint32_t Sections = Optional + 240;
  put32(Bytes, Directories + 3 * 8 + 4, 24);
  put32(Bytes, Sections + 8, 22);
  put32(Bytes, Sections + 40 + 8, 24);
  put32(Bytes, Sections + 80 + 8, 16);
  return Bytes;
}

TEST_F(COFFFunctionListingTest, LocalUnwindFaultsDoNotPoisonDirectoryCoverage) {
  for (Arch A : Architectures)
    for (bool BrokenDirectory : {false, true}) {
      SCOPED_TRACE(testing::Message() << unsigned(A) << ':' << BrokenDirectory);
      auto Bytes = makePE(A, false, false, true);
      const size_t Directories = 0x98 + (A == Arch::ARM ? 96 : 112);
      if (A == Arch::X64)
        Bytes[XDataOffset] = 7; // unsupported native unwind version
      else if (A == Arch::ARM)
        // A chained frame must save LR, but C=1 and L=0 here.
        put32(Bytes, PDataOffset + 4,
              1u | (functionSize(A) / 2 << 2) | (1u << 21));
      else
        // Ten integer saves exceed the declared sixteen-byte frame.
        put32(Bytes, PDataOffset + 4,
              1u | functionSize(A) | (10u << 16) | (1u << 23));
      if (BrokenDirectory)
        put32(Bytes, Directories + 3 * 8 + 4, A == Arch::X64 ? 13 : 9);
      auto Image = loadBinary(writeFixture(Bytes));
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const auto &Info = Image->ExceptionMetadata;
      ASSERT_TRUE(Info.StructuralDecode);
      EXPECT_EQ(Info.StructuralDecode->ParseStatus,
                BrokenDirectory ? ExceptionParseStatus::Malformed
                                : ExceptionParseStatus::Complete);
      EXPECT_EQ(Info.StructuralDecode->Diagnostics.empty(), !BrokenDirectory);
      ASSERT_FALSE(Info.Functions.empty());
      EXPECT_NE(Info.Functions.front().ParseStatus,
                ExceptionParseStatus::Complete);
      EXPECT_NE(Info.ParseStatus, ExceptionParseStatus::Complete);
    }
}

TEST_F(COFFFunctionListingTest, ARMUnwindFaultOwnershipRequiresAKnownRange) {
  for (Arch A : {Arch::ARM, Arch::AArch64})
    for (bool UnknownHeader : {false, true}) {
      SCOPED_TRACE(testing::Message() << unsigned(A) << ':' << UnknownHeader);
      auto Bytes = makePE(A, false, false, true);
      const size_t Sections = 0x98 + (A == Arch::ARM ? 224 : 240);
      put32(Bytes, PDataOffset + 4, 0x3000); // unpacked xdata
      // One code word is declared, but only the header is mapped.
      put32(Bytes, Sections + 2 * 40 + 8, 4);
      put32(Bytes, Sections + 2 * 40 + 16, 4);
      put32(Bytes, XDataOffset,
            functionSize(A) / (A == Arch::ARM ? 2 : 4) |
                (1u << (A == Arch::ARM ? 28 : 27)) |
                (UnknownHeader ? 3u << 18 : 0));
      auto Image = loadBinary(writeFixture(Bytes));
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const auto &Info = Image->ExceptionMetadata;
      ASSERT_TRUE(Info.StructuralDecode);
      EXPECT_EQ(Info.StructuralDecode->ParseStatus,
                UnknownHeader ? ExceptionParseStatus::Malformed
                              : ExceptionParseStatus::Complete);
      EXPECT_EQ(Info.Functions.empty(), UnknownHeader);
      if (!UnknownHeader) {
        ASSERT_EQ(Info.Functions.size(), 1u);
        EXPECT_EQ(Info.Functions.front().CodeRange.Begin,
                  imageBase(A) + TextRVA);
        EXPECT_EQ(Info.Functions.front().ParseStatus,
                  ExceptionParseStatus::Malformed);
      }
      EXPECT_EQ(Info.ParseStatus, ExceptionParseStatus::Malformed);
    }
}

TEST_F(COFFFunctionListingTest, SharedARM64UnwindBytesKeepEachScopeStart) {
  constexpr Arch A = Arch::AArch64;
  constexpr size_t Directories = 0x98 + 112;
  constexpr size_t Sections = 0x98 + 240;
  constexpr uint32_t BodyWords = 8;
  constexpr uint32_t BodyBytes = 4 * BodyWords;
  constexpr uint32_t Codes = 0xe3e3e401; // alloc_s #16, end, nop, nop.
  auto Bytes = makePE(A, false, false, true);
  put32(Bytes, Directories + 3 * 8 + 4, 16);
  put32(Bytes, Sections + 8, 2 * BodyBytes);
  put32(Bytes, Sections + 40 + 8, 16);
  put32(Bytes, Sections + 2 * 40 + 8, 24);
  putCode(Bytes, TextOffset + BodyBytes, A);

  put32(Bytes, PDataOffset + 4, 0x3000);
  put32(Bytes, PDataOffset + 8, TextRVA + BodyBytes);
  put32(Bytes, PDataOffset + 12, 0x3010);
  put32(Bytes, XDataOffset, BodyWords | (2u << 22) | (1u << 27));
  put32(Bytes, XDataOffset + 4, 4);              // code index 0.
  put32(Bytes, XDataOffset + 8, 6 | (1u << 22)); // code index 1.
  put32(Bytes, XDataOffset + 12, Codes);
  // The same bytes cannot make a scope past the end valid.
  put32(Bytes, XDataOffset + 16,
        BodyWords | (1u << 21) | (4u << 22) | (1u << 27));
  put32(Bytes, XDataOffset + 20, Codes);

  auto Image = loadBinary(writeFixture(Bytes));
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  const auto &Frames = Image->ExceptionMetadata.Functions;
  ASSERT_EQ(Frames.size(), 2u);
  const auto &First = Frames[0];
  const auto &Second = Frames[1];
  EXPECT_EQ(First.ParseStatus, ExceptionParseStatus::Complete);
  ASSERT_EQ(First.Epilogs.size(), 2u);
  for (const auto &Epilog : First.Epilogs)
    ASSERT_FALSE(Epilog.Operations.empty());
  EXPECT_EQ(First.Epilogs[0].FirstOperationOffset, 0u);
  EXPECT_EQ(First.Epilogs[0].Operations.front().Kind,
            UnwindOperationKind::AllocateStack);
  EXPECT_EQ(First.Epilogs[0].Operations.front().StackOffset, 16u);
  EXPECT_EQ(First.Epilogs[1].FirstOperationOffset, 1u);
  EXPECT_EQ(First.Epilogs[1].Operations.front().Kind, UnwindOperationKind::End);
  EXPECT_EQ(Second.UnwindInfoRVA, 0x3010u);
  EXPECT_EQ(Second.ParseStatus, ExceptionParseStatus::Partial);
  ASSERT_EQ(Second.Epilogs.size(), 1u);
  EXPECT_TRUE(Second.Epilogs.front().Operations.empty());
  EXPECT_FALSE(Second.Diagnostics.empty());
}

TEST_F(COFFFunctionListingTest,
       LoadOnlyFunctionEntriesSkipsUnrelatedPdataBodies) {
  const auto Bytes = makeTwoFunctionX64PE();
  const fs::path Path = writeFixture(Bytes);
  const va_t First = imageBase(Arch::X64) + TextRVA;
  const va_t Second = First + 11;

  auto All = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(All)) << llvm::toString(All.takeError());
  ASSERT_GE(All->ExceptionMetadata.Functions.size(), 2u);
  EXPECT_TRUE(All->COFFPDataRecords.empty());

  BinaryLoadOptions Opts;
  Opts.OnlyFunctionEntries.insert(First);
  auto One = loadBinary(Path, Opts);
  ASSERT_TRUE(static_cast<bool>(One)) << llvm::toString(One.takeError());
  EXPECT_EQ(One->ExceptionMetadata.Functions.size(), 1u);
  ASSERT_TRUE(One->ExceptionMetadata.findFunction(First) != nullptr);
  EXPECT_EQ(One->ExceptionMetadata.findFunction(First)->CodeRange.Begin, First);
  EXPECT_EQ(One->ExceptionMetadata.findFunction(Second), nullptr);
  EXPECT_GE(One->KnownCodeRanges.size(), 2u);
  EXPECT_LE(One->KnownCodeRanges.size(), 3u)
      << "--func must not copy every pdata range into KnownCodeRanges";
  EXPECT_TRUE(One->hasKnownFunctionEntryAt(Second))
      << "compact pdata index must still name the unmaterialized neighbor";
  EXPECT_FALSE(One->COFFPDataRecords.empty());
  EXPECT_TRUE(One->BaseRelocations.empty())
      << "--func PE load must not walk the image-wide .reloc directory";
  EXPECT_TRUE(One->Raw.empty())
      << "--func PE load must not memcpy the whole image into BinaryImage.Raw";
  EXPECT_FALSE(All->Raw.empty());
  ASSERT_TRUE(One->InputFileSHA256.has_value());
  EXPECT_EQ(One->InputFileSHA256, All->InputFileSHA256);
  EXPECT_EQ(*One->InputFileSHA256, llvm::SHA256::hash(Bytes));
  // Evidence belongs to the consumed buffer, even if the locator later names
  // a different file. Reporting must not reopen that path to obtain a digest.
  {
    std::ofstream Replaced(Path, std::ios::binary | std::ios::trunc);
    Replaced << "a different file at the same path";
    ASSERT_TRUE(Replaced.good());
  }
  EXPECT_EQ(*One->InputFileSHA256, llvm::SHA256::hash(Bytes));

  ASSERT_TRUE(coff_loader::ensureX64RuntimeFunction(*One, Second));
  ASSERT_NE(One->ExceptionMetadata.findFunction(Second), nullptr);
  EXPECT_EQ(One->ExceptionMetadata.findFunction(Second)->CodeRange.Begin,
            Second);
}

TEST_F(COFFFunctionListingTest,
       LoadOnlyFunctionEntriesMaterializesUnwindActionBodies) {
  const auto Bytes = makeTwoFunctionX64PE();
  const fs::path Path = writeFixture(Bytes);
  const va_t First = imageBase(Arch::X64) + TextRVA;
  const va_t Second = First + 11;

  BinaryLoadOptions Opts;
  Opts.OnlyFunctionEntries.insert(First);
  auto One = loadBinary(Path, Opts);
  ASSERT_TRUE(static_cast<bool>(One)) << llvm::toString(One.takeError());
  ASSERT_EQ(One->ExceptionMetadata.Functions.size(), 1u);
  One->ExceptionMetadata.Functions.front().Cxx.emplace();
  CxxUnwindAction Action;
  Action.ActionVA = Second;
  One->ExceptionMetadata.Functions.front().Cxx->UnwindMap.push_back(Action);
  One->ExceptionMetadata.Functions.front().LanguageTablesResolved = true;
  coff_loader::ensureExceptionHandlers(*One, {First});
  ASSERT_NE(One->ExceptionMetadata.findFunction(Second), nullptr)
      << "--func must materialize C++ unwind ActionVA pdata, not only catch "
         "handlers";
  EXPECT_EQ(One->ExceptionMetadata.findFunction(Second)->CodeRange.Begin,
            Second);
}

TEST_F(COFFFunctionListingTest, UnnamedPdataAcceptsWin64RegisterHome) {
  auto Bytes = makePE(Arch::X64, false, false, true);
  // MSVC homes a 32-bit Win64 arg0 as `mov [rsp+8], ecx` (0x89), which is
  // not a strict REX/push prologue byte.
  Bytes[TextOffset] = 0x89;
  COFFLoader Loader;
  auto Image = Loader.load(writeFixture(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto Functions = Image->getFunctionSymbols();
  ASSERT_EQ(Functions.size(), 1u);
  EXPECT_EQ(Functions[0]->Addr, imageBase(Arch::X64) + TextRVA);
  EXPECT_EQ(Functions[0]->Size, functionSize(Arch::X64));
}

TEST_F(COFFFunctionListingTest, UnnamedARMPdataNeedsNoListedPrologueWord) {
  // As on x64, a primary RUNTIME_FUNCTION names a function by itself. MSVC's
  // ARM64 `save_reg_x` prologue and a Thumb-2 leaf that starts with
  // arithmetic are not in the prologue-word lists that padding scans use.
  for (Arch A : {Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    auto Bytes = makePE(A, false, false, true);
    if (A == Arch::AArch64)
      put32(Bytes, TextOffset, 0xf81f0ff3); // str x19, [sp, #-16]!
    else
      put16(Bytes, TextOffset, 0x2000); // movs r0, #0
    COFFLoader Loader;
    auto Image = Loader.load(writeFixture(Bytes));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    const auto Functions = Image->getFunctionSymbols();
    ASSERT_EQ(Functions.size(), 1u);
    EXPECT_EQ(Functions[0]->Addr, imageBase(A) + TextRVA);
    EXPECT_EQ(Functions[0]->Size, functionSize(A));
  }
}

TEST_F(COFFFunctionListingTest, OrdinaryObjectAuxRecordsDoNotBecomeAliases) {
  COFFLoader Loader;
  auto Image = Loader.load(writeFixture(makeObject()));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(Image->IsRelocatable);
  EXPECT_EQ(functionNames(*Image), (std::vector<std::string>{"alias", "foo"}));
  EXPECT_EQ(Image->Symbols.size(), 2u);
  for (const Symbol *S : Image->getFunctionSymbols())
    EXPECT_EQ(S->Addr, 0x1000u);
}

TEST_F(COFFFunctionListingTest, UnwindOnlyFillsMissingTypedSizes) {
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    COFFLoader Loader;
    auto Image = Loader.load(writeFixture(makePE(A, true, true, false)));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    ASSERT_EQ(Image->Symbols.size(), 2u);
    Image->Symbols[0].Size = 1;
    const auto Bytes = makePE(A, true, true, true);
    auto Object = llvm::object::COFFObjectFile::create(llvm::MemoryBufferRef(
        llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                        Bytes.size()),
        "fixture"));
    ASSERT_TRUE(static_cast<bool>(Object))
        << llvm::toString(Object.takeError());
    coff_loader::parseExceptions(**Object, *Image, imageBase(A));
    ASSERT_EQ(Image->Symbols.size(), 2u);
    EXPECT_EQ(Image->Symbols[0].Size, 1u);
    EXPECT_EQ(Image->Symbols[1].Size, functionSize(A));

    // The same address being present as data must not be promoted or resized.
    Image->Symbols[0].IsFunc = false;
    Image->Symbols[0].Size = 0;
    Image->Symbols.resize(1);
    Image->ExceptionMetadata = {};
    Image->KnownCodeRanges.clear();
    coff_loader::parseExceptions(**Object, *Image, imageBase(A));
    ASSERT_EQ(Image->Symbols.size(), 2u);
    EXPECT_FALSE(Image->Symbols[0].IsFunc);
    EXPECT_EQ(Image->Symbols[0].Size, 0u);
    EXPECT_EQ(Image->Symbols[1].Name,
              Symbol::makeFunc(imageBase(A) + TextRVA).Name);
    EXPECT_TRUE(Image->Symbols[1].IsFunc);
    EXPECT_EQ(Image->Symbols[1].Size, functionSize(A));
  }
}

TEST_F(COFFFunctionListingTest, ExistingSymbolsStillRequireDiscoveryGates) {
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    for (bool Executable : {false, true}) {
      SCOPED_TRACE(Executable);
      COFFLoader Loader;
      auto Image = Loader.load(writeFixture(makePE(A, true, false, false)));
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      ASSERT_EQ(Image->Symbols.size(), 1u);
      ASSERT_EQ(Image->Symbols[0].Size, 0u);
      auto &Text = Image->Segments[0];
      if (!Executable)
        Text.Flags = SegmentFlags::Readable;
      else if (A == Arch::X64)
        Text.Data[0] = 0x90; // NOP is not the required prologue.
      else if (A == Arch::ARM)
        put16(Text.Data, 0, 0xbf00);
      else
        put32(Text.Data, 0, 0x91000000); // add x0,x0,#0, not a prologue.
      const auto Bytes = makePE(A, true, false, true);
      auto Object = llvm::object::COFFObjectFile::create(llvm::MemoryBufferRef(
          llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                          Bytes.size()),
          "fixture"));
      ASSERT_TRUE(static_cast<bool>(Object))
          << llvm::toString(Object.takeError());
      coff_loader::parseExceptions(**Object, *Image, imageBase(A));
      ASSERT_EQ(Image->Symbols.size(), 1u);
      EXPECT_EQ(Image->Symbols[0].Size, 0u);
    }
  }
}

TEST_F(COFFFunctionListingTest, PackedFragmentsDoNotResizeNamedDefinitions) {
  for (Arch A : {Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    auto Bytes = makePE(A, true, false, true);
    const auto Packed =
        llvm::support::endian::read32le(Bytes.data() + PDataOffset + 4);
    put32(Bytes, PDataOffset + 4, (Packed & ~3u) | 2u);
    COFFLoader Loader;
    auto Image = Loader.load(writeFixture(Bytes));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    ASSERT_EQ(Image->Symbols.size(), 1u);
    EXPECT_EQ(Image->Symbols[0].Size, 0u);
    ASSERT_EQ(Image->ExceptionMetadata.Functions.size(), 1u);
    EXPECT_EQ(Image->ExceptionMetadata.Functions[0].Kind,
              RuntimeFunctionKind::Fragment);
  }
}

TEST_F(COFFFunctionListingTest,
       SectionDefinitionsDoNotSuppressUnwindDiscovery) {
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    auto Bytes = makePE(A, true, false, true);
    std::fill_n(Bytes.begin() + SymbolOffset, 8, 0);
    putName(Bytes, SymbolOffset, ".text");
    put32(Bytes, SymbolOffset + 8, 0);
    put16(Bytes, SymbolOffset + 14, 0);
    Bytes[SymbolOffset + 16] = llvm::COFF::IMAGE_SYM_CLASS_STATIC;
    // Replace the function aux with the standard section-definition record.
    std::fill_n(Bytes.begin() + SymbolOffset + 18, 18, 0);
    put32(Bytes, SymbolOffset + 18, functionSize(A));
    COFFLoader Loader;
    auto Image = Loader.load(writeFixture(Bytes));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    // A section's own symbol bounds the section but names nothing, and the
    // unwind record still finds the function it starts.
    ASSERT_EQ(Image->Symbols.size(), 2u);
    EXPECT_EQ(Image->Symbols[0].Name, ".text");
    EXPECT_TRUE(Image->Symbols[0].IsSection);
    EXPECT_FALSE(Image->Symbols[0].IsFunc);
    EXPECT_EQ(Image->Symbols[0].Size, 0u);
    EXPECT_NE(Image->getFunctionNameAt(Image->Symbols[0].Addr), ".text");
    const auto Functions = Image->getFunctionSymbols();
    ASSERT_EQ(Functions.size(), 1u);
    EXPECT_EQ(Functions[0]->Name,
              Symbol::makeFunc(imageBase(A) + TextRVA).Name);
    EXPECT_EQ(Functions[0]->Size, functionSize(A));
  }
}

TEST_F(COFFFunctionListingTest, DeclarationsStateTheirDefinitionsConvention) {
  // A definition's calling convention, whether a PDB or the Microsoft C++
  // name states it, is its declarations' too: C takes no convention that a
  // function's first declaration left out.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the i386 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("conventions.cpp");
  std::ofstream(Source) << R"(
struct Box {
  int count;
  __declspec(dllexport) __declspec(noinline) long add(int item, long long flags);
};
long Box::add(int item, long long flags) {
  count += item;
  return (long)(item + flags);
}
__declspec(dllexport) __declspec(noinline) int __stdcall weigh(int a, short b,
                                                               char c) {
  return a * 3 + b - c;
}
__declspec(dllexport) __declspec(noinline) int __fastcall clampi(int v, int lo,
                                                                 int hi) {
  return v < lo ? lo : v > hi ? hi : v;
}
extern "C" __declspec(dllexport) long drive(Box *box, int n) {
  return box->add(n, n * 3LL) + weigh(n, (short)(n + 1), (char)(n + 2)) +
         clampi(n, -5, 5);
}
)";
  for (bool Debug : {false, true}) {
    SCOPED_TRACE(Debug ? "PDB" : "decorated names");
    const std::string Stem = Debug ? "conventions-pdb" : "conventions";
    const fs::path Object = tmpFile(Stem + ".obj");
    const fs::path DLL = tmpFile(Stem + ".dll");
    const fs::path C = tmpFile(Stem + ".c");
    std::vector<std::string> Compile{"--target=i686-pc-windows-msvc",
                                     "-O1",
                                     "-c",
                                     Source.string(),
                                     "-o",
                                     Object.string()};
    if (Debug)
      Compile.insert(Compile.begin() + 1, {"-g", "-gcodeview"});
    const auto Compiled = exec(NEVERD_TEST_CLANG, Compile);
    ASSERT_TRUE(Compiled.ok()) << Compiled.err;
    std::vector<std::string> Link{"/dll",
                                  "/noentry",
                                  "/nodefaultlib",
                                  "/machine:x86",
                                  "/out:" + DLL.string(),
                                  Object.string()};
    if (Debug)
      Link.push_back("/debug");
    const auto Linked = exec("lld-link", Link);
    ASSERT_TRUE(Linked.ok()) << Linked.err;
    const auto Decompiled =
        exec(ndBin(), {"decompile", "-o", C.string(), DLL.string()});
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    EXPECT_NE(Text.find("__attribute__((stdcall)) int32_t weigh("),
              std::string::npos)
        << Text;
    const auto Checked =
        exec(NEVERD_TEST_CLANG, {"--target=i686-pc-windows-msvc",
                                 "-fsyntax-only", "-w", "-x", "c", C.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Text;
  }
}

TEST_F(COFFFunctionListingTest, ADecoratedNameDeclaresTheClassesItStates) {
  // Without debug information a Microsoft C++ name still states its
  // classes: their pointers point to those records, which the unit declares
  // incomplete, rather than to void.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the x64 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("decorated-classes.cpp");
  std::ofstream(Source) << R"(
struct _ITEM { int a; long long b; };
struct PROCESS {
  int count;
  __declspec(dllexport) long AddItem(_ITEM *item, unsigned long long flags);
  __declspec(dllexport) static PROCESS *GetCurrent(int which);
};
long PROCESS::AddItem(_ITEM *item, unsigned long long flags) {
  count += item->a;
  return (long)(item->b + flags);
}
PROCESS *PROCESS::GetCurrent(int which) {
  static PROCESS p[4];
  return &p[which & 3];
}
)";
  const fs::path Object = tmpFile("decorated-classes.obj"),
                 DLL = tmpFile("decorated-classes.dll");
  const auto Compiled =
      exec(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-O1", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err;
  const auto Linked =
      exec("lld-link", {"/dll", "/noentry", "/nodefaultlib", "/machine:x64",
                        "/out:" + DLL.string(), Object.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C =
        tmpFile(LLVM ? "decorated-classes-llvm.c" : "decorated-classes.c");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     DLL.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    EXPECT_NE(Text.find("typedef struct PROCESS PROCESS;"), std::string::npos)
        << Text;
    EXPECT_NE(Text.find("PROCESS* PROCESS_GetCurrent("), std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("void* this"), std::string::npos) << Text;
    const auto Checked =
        exec(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc",
                                 "-fsyntax-only", "-w", "-x", "c", C.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Text;
  }
}

TEST_F(COFFFunctionListingTest, ADecoratedImportKeepsEveryCallDeclarable) {
  // remote(int, long long, short), imported by its Microsoft C++ name. With
  // a PDB the image keeps the import thunk, whose forwarding call passes
  // none of its own arguments: the routine is declared as without the name,
  // which every call the unit writes then fits.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the x64 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("decorated-import.cpp");
  std::ofstream(Source) << R"(
__declspec(dllimport) int remote(int a, long long b, short c);
extern "C" __declspec(dllexport) long long drive(int n, long long m) {
  return remote(n, m, (short)n) + m;
}
)";
  const fs::path Def = tmpFile("remote.def"), Lib = tmpFile("remote.lib"),
                 Object = tmpFile("decorated-import.obj"),
                 DLL = tmpFile("decorated-import.dll"),
                 C = tmpFile("decorated-import.c");
  std::ofstream(Def) << "LIBRARY remote.dll\nEXPORTS\n?remote@@YAHH_JF@Z\n";
  const auto Imported =
      exec("lld-link", {"/lib", "/machine:x64", "/def:" + Def.string(),
                        "/out:" + Lib.string()});
  ASSERT_TRUE(Imported.ok()) << Imported.err;
  const auto Compiled = exec(
      NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-g", "-gcodeview",
                          "-O1", "-c", Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err;
  const auto Linked =
      exec("lld-link",
           {"/dll", "/noentry", "/nodefaultlib", "/machine:x64", "/debug",
            "/out:" + DLL.string(), Object.string(), Lib.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  const auto Decompiled =
      exec(ndBin(), {"decompile", "-o", C.string(), DLL.string()});
  ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
  std::ifstream Input(C);
  const std::string Text((std::istreambuf_iterator<char>(Input)), {});
  ASSERT_NE(Text.find("__imp__remote__YAHH_JF_Z("), std::string::npos) << Text;
  const auto Checked =
      exec(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc",
                               "-fsyntax-only", "-w", "-x", "c", C.string()});
  EXPECT_TRUE(Checked.ok()) << Checked.err << Text;
}

TEST_F(COFFFunctionListingTest, AConstructorRunsWhereItBuildsPartOfAnObject) {
  // A constructor returns its object, so what it leaves behind prints as the
  // object: an element, `&Table[64]`, or a member, `&O->First`. A name that
  // prints as a part of an object needs no statement of its own; the call
  // that built it does.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the x64 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("part-constructors.cpp");
  std::ofstream(Source) << R"(
struct Entry {
  int Id, Size;
  Entry(int Id, int Size);
};
struct Owner {
  long long Count;
  Entry First;
};
inline void *operator new(unsigned long long, void *Where) { return Where; }
extern "C" __declspec(noinline) int next(int V) {
  static volatile int Last;
  return Last += V;
}
__declspec(noinline) Entry::Entry(int Id, int Size)
    : Id(next(Id)), Size(Size) {}
int Table[64];
extern "C" __declspec(dllexport) void fillTable() {
  new (&Table[16]) Entry(3, 4);
  Table[0] = 1;
}
extern "C" __declspec(dllexport) void openOwner(Owner *O) {
  new (&O->First) Entry(5, 6);
  O->Count = 7;
}
)";
  const fs::path Object = tmpFile("part-constructors.obj"),
                 DLL = tmpFile("part-constructors.dll"),
                 C = tmpFile("part-constructors.c");
  const auto Compiled = exec(
      NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-g", "-gcodeview",
                          "-O1", "-c", Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err;
  const auto Linked =
      exec("lld-link", {"/dll", "/noentry", "/nodefaultlib", "/machine:x64",
                        "/debug", "/out:" + DLL.string(), Object.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  const auto Decompiled =
      exec(ndBin(), {"decompile", "-o", C.string(), DLL.string()});
  ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
  std::ifstream Input(C);
  const std::string Text((std::istreambuf_iterator<char>(Input)), {});
  EXPECT_NE(Text.find(", 3, 4);"), std::string::npos) << Text;
  EXPECT_NE(Text.find(", 5, 6);"), std::string::npos) << Text;
  const auto Checked =
      exec(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc",
                               "-fsyntax-only", "-w", "-x", "c", C.string()});
  EXPECT_TRUE(Checked.ok()) << Checked.err << Text;
}

TEST_F(COFFFunctionListingTest, AFixedAddressNeedsNoAlignmentCheck) {
  // An aligned instruction faults on an unaligned address, which the C checks
  // for.  A linked image fixes its objects' addresses up to whole pages, so
  // an operand at one is aligned or faults every time; where the linker still
  // places the section, the check stays.  A call that only decides about such
  // a check runs all the same.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the x64 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("fixed-alignment.c");
  std::ofstream(Source) << R"(
#define LOAD(At) __asm__ volatile("movdqa %0, %%xmm1" : : "m"(At) : "xmm1")
_Alignas(16) const int Table[8] = {1, 2, 3, 4, 5, 6, 7, 8};
__declspec(noinline) int next(int V) {
  static volatile int Last;
  return Last += V;
}
__declspec(dllexport) void aligned(void) { LOAD(Table[4]); }
__declspec(dllexport) void decided(int V) {
  if (next(V))
    LOAD(Table);
}
__declspec(dllexport) void faults(void) { LOAD(Table[1]); }
__declspec(dllexport) void given(const int *At) { LOAD(*At); }
)";
  const fs::path Object = tmpFile("fixed-alignment.obj"),
                 DLL = tmpFile("fixed-alignment.dll");
  const auto Compiled = exec(
      NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-g", "-gcodeview",
                          "-O2", "-c", Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err;
  const auto Linked =
      exec("lld-link", {"/dll", "/noentry", "/nodefaultlib", "/machine:x64",
                        "/debug", "/out:" + DLL.string(), Object.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  const auto body = [&](const fs::path &Input, const std::string &Function) {
    const auto One =
        exec(ndBin(), {"decompile", "--func", Function, Input.string()});
    EXPECT_TRUE(One.ok()) << One.err;
    const size_t At = One.out.find(" " + Function + "(");
    EXPECT_NE(At, std::string::npos) << One.out;
    return At == std::string::npos ? One.out : One.out.substr(At);
  };
  const std::string Check = "__builtin_trap()";
  EXPECT_EQ(body(DLL, "aligned").find(Check), std::string::npos);
  EXPECT_NE(body(DLL, "faults").find(Check), std::string::npos);
  EXPECT_NE(body(DLL, "given").find(Check), std::string::npos);
  EXPECT_NE(body(Object, "decided").find(Check), std::string::npos);
  const std::string Decided = body(DLL, "decided");
  EXPECT_EQ(Decided.find(Check), std::string::npos) << Decided;
  EXPECT_NE(Decided.find("next("), std::string::npos) << Decided;
}

TEST_F(COFFFunctionListingTest, APDBClassPointerReturnIsAPointer) {
  // CodeView gives a function that returns a class through a hidden pointer
  // the class itself as its return type, with the returns-UDT option. A
  // function the PDB says returns a pointer to a class returns that pointer,
  // and takes no hidden result: its definition, declaration and calls agree.
  // A member's hidden pointer follows its object, and an inlined
  // constructor's argument is none of the member's parameters.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the x64 PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("class-returns.cpp");
  std::ofstream(Source) << R"(
struct Name {
  char *text;
  Name(const char *s);
  Name(const Name &o);
  ~Name();
};
struct Box {
  int count;
  __declspec(dllexport) __declspec(noinline) static Box *current(int which);
  __declspec(dllexport) __declspec(noinline) Box *self();
  __declspec(dllexport) __declspec(noinline) Name label() const;
  __declspec(dllexport) __declspec(noinline) Name tag(int k) const;
};
__declspec(dllexport) __declspec(noinline) Name makeName(int which);
Name::Name(const char *s) : text((char *)s) {}
Name::Name(const Name &o) : text(o.text) {}
Name::~Name() { text = 0; }
Box *Box::current(int which) { static Box b[4]; return &b[which & 3]; }
Box *Box::self() { ++count; return this; }
Name Box::label() const { return Name(count ? "busy" : "idle"); }
Name Box::tag(int k) const { return Name(k > count ? "over" : "under"); }
Name makeName(int which) { return Name(which ? "one" : "zero"); }
extern "C" __declspec(dllexport) int drive(int n) {
  Box *b = Box::current(n)->self();
  Name a = b->label();
  Name c = makeName(n);
  Name t = b->tag(n);
  return (int)(long long)a.text + (int)(long long)c.text +
         (int)(long long)t.text;
}
)";
  const fs::path Object = tmpFile("class-returns.obj"),
                 DLL = tmpFile("class-returns.dll");
  const auto Compiled = exec(
      NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc", "-g", "-gcodeview",
                          "-O1", "-c", Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err;
  const auto Linked =
      exec("lld-link", {"/dll", "/noentry", "/nodefaultlib", "/machine:x64",
                        "/debug", "/out:" + DLL.string(), Object.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C =
        tmpFile(LLVM ? "class-returns-llvm.c" : "class-returns.c");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     DLL.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    // The getters take what their source does.
    const size_t Current = Text.find("Box* Box_current(");
    ASSERT_NE(Current, std::string::npos) << Text;
    EXPECT_EQ(Text.find("Box* Box_current(Box* result"), std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("Box* Box_self(Box* this, Box* result"),
              std::string::npos)
        << Text;
    // The class returned by value still arrives through the hidden pointer.
    EXPECT_NE(Text.find("Name* result"), std::string::npos) << Text;
    EXPECT_NE(Text.find("Name* Box_label(Box* this, Name* result) {"),
              std::string::npos)
        << Text;
    EXPECT_NE(Text.find("Name* Box_tag(Box* this, Name* result, "),
              std::string::npos)
        << Text;
    // The inlined constructor's argument is the constructor's alone.
    EXPECT_EQ(Text.find("Box_label(Box* this, char* s"), std::string::npos)
        << Text;
    const auto Checked =
        exec(NEVERD_TEST_CLANG, {"--target=x86_64-pc-windows-msvc",
                                 "-fsyntax-only", "-w", "-x", "c", C.string()});
    EXPECT_TRUE(Checked.ok()) << Checked.err << Text;
  }
}


TEST_F(COFFFunctionListingTest, FuncsBoundLeafFunctionsWithoutPdata) {
  // Leaf functions without a .pdata RUNTIME_FUNCTION have no stated size.
  // The listing bounds them by the next function, as the workbench does.
  const fs::path Path = fs::path(__FILE__).parent_path() /
                        "../../Inputs/source-patch/native-processes/"
                        "x64-original.exe";
  ASSERT_TRUE(fs::exists(Path)) << Path.string();
  const RunResult Result = exec(ndBin(), {"funcs", "--json", Path.string()});
  ASSERT_EQ(Result.exitCode, 0) << Result.err;
  auto Parsed = llvm::json::parse(Result.out);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Result.out;
  const llvm::json::Array *Functions = Parsed->getAsArray();
  ASSERT_NE(Functions, nullptr) << Result.out;
  std::map<std::string, int64_t> Sizes;
  for (const llvm::json::Value &Value : *Functions)
    if (const llvm::json::Object *Function = Value.getAsObject())
      Sizes[Function->getString("name").value_or("").str()] =
          Function->getInteger("size").value_or(-1);
  ASSERT_TRUE(Sizes.count("sub_140001290"));
  EXPECT_EQ(Sizes["sub_140001290"], 0x10);
  ASSERT_TRUE(Sizes.count("sub_1400012A0"));
  EXPECT_EQ(Sizes["sub_1400012A0"], 0x10);
  for (const auto &[Name, Size] : Sizes)
    EXPECT_NE(Size, 0) << Name;
}

} // namespace
