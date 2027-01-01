//===- PEHeaderMappingTests.cpp - PE header mapping tests ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// File ownership, initialization and immutable-read boundaries for PE headers.
//===----------------------------------------------------------------------===//

#include "PEHeaderFixture.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/COFF/PEHeaderMapping.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/object/PELayout.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/MathExtras.h"

#include <cstring>
#include <tuple>

namespace neverd {
namespace {
using namespace llvm::COFF;
using namespace llvm::object;

llvm::Expected<BinaryImage> load(const std::string &Bytes, bool Restricted) {
  COFFLoader Loader;
  if (Restricted)
    Loader.restrictFunctions({0x401000});
  return Loader.loadBuffer(llvm::MemoryBufferRef(Bytes, "header-fixture.exe"));
}

TEST(PEHeaderMapping, ExportNameIndexKeepsSparseOrdinalsAndAliasOrder) {
  for (const auto [Is64, Machine] :
       {std::pair{false, uint16_t(IMAGE_FILE_MACHINE_I386)},
        {true, uint16_t(IMAGE_FILE_MACHINE_AMD64)},
        {false, uint16_t(IMAGE_FILE_MACHINE_ARMNT)},
        {true, uint16_t(IMAGE_FILE_MACHINE_ARM64)}}) {
    SCOPED_TRACE(Machine);
    auto Bytes = test::peHeaderImage(Is64, Machine);
    constexpr uint32_t TableFile = 0x400, TableRVA = 0x2000;
    Bytes.resize(TableFile + 0x200, '\0');
    auto *Data = reinterpret_cast<uint8_t *>(Bytes.data());
    auto PE = locatePEHeaders(Data, Bytes.size());
    auto *Sections = reinterpret_cast<coff_section *>(PE.SectionTable);
    PE.FileHeader->NumberOfSections = 2;
    auto &Section = Sections[1];
    std::memcpy(Section.Name, ".rdata", 6);
    Section.VirtualAddress = TableRVA;
    Section.VirtualSize = 0x200;
    Section.PointerToRawData = TableFile;
    Section.SizeOfRawData = 0x200;
    Section.Characteristics =
        IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
    setPESizeOfImage(PE, 0x3000);
    setPEDataDirectory(PE, EXPORT_TABLE, TableRVA, 0x100);

    auto *Raw = Data + TableFile;
    auto &Table = *reinterpret_cast<export_directory_table_entry *>(Raw);
    Table.NameRVA = TableRVA + 0x70;
    Table.OrdinalBase = 29;
    Table.AddressTableEntries = 4;
    Table.NumberOfNamePointers = 3;
    Table.ExportAddressTableRVA = TableRVA + 0x30;
    Table.NamePointerRVA = TableRVA + 0x40;
    Table.OrdinalTableRVA = TableRVA + 0x50;
    for (unsigned I = 0; I != 4; ++I)
      writeLE<uint32_t>(Raw + 0x30 + I * 4, 0x1000);
    for (const auto [I, Slot, Name] :
         {std::tuple{0u, 2u, llvm::StringRef("alpha")},
          std::tuple{1u, 2u, llvm::StringRef("beta")},
          std::tuple{2u, 0u, llvm::StringRef("gamma")}}) {
      writeLE<uint32_t>(Raw + 0x40 + I * 4, TableRVA + 0x80 + I * 8);
      writeLE<uint16_t>(Raw + 0x50 + I * 2, Slot);
      std::memcpy(Raw + 0x80 + I * 8, Name.data(), Name.size());
    }
    std::memcpy(Raw + 0x70, "fixture.dll", 11);

    auto Image = load(Bytes, false);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_EQ(Image->Exports.size(), 4u);
    EXPECT_EQ(Image->Exports[0].Name, "gamma");
    EXPECT_EQ(Image->Exports[1].Name, "");
    EXPECT_EQ(Image->Exports[2].Name, "alpha");
    EXPECT_EQ(Image->Exports[3].Name, "");
    for (unsigned I = 0; I != 4; ++I) {
      EXPECT_EQ(Image->Exports[I].Ordinal, 29u + I);
      EXPECT_EQ(Image->Exports[I].Addr, getPEImageBase(PE) + 0x1000);
    }
  }
}

// The address bytes of a Thumb MOV32T are distributed over two instructions.
// Neither instruction contains a pointer slot. Only the MOVT contributes an
// address fragment, so a path entering at MOVT still reads the old low half.
TEST(PEHeaderMapping, ThumbBaseRelocationsNameTheHighHalfOfAnAddress) {
  enum Variant {
    Exact,
    NoFixup,
    OtherMachine,
    Unmapped,
    OtherRegister,
    BadOpcode,
    Odd,
    Truncated,
    Overlap
  };
  for (Variant V : {Exact, NoFixup, OtherMachine, Unmapped, OtherRegister,
                    BadOpcode, Odd, Truncated, Overlap}) {
    SCOPED_TRACE(V);
    auto Bytes = test::peHeaderImage(false, V == OtherMachine
                                                ? IMAGE_FILE_MACHINE_I386
                                                : IMAGE_FILE_MACHINE_ARMNT);
    Bytes.resize(0x600, '\0');
    auto *Data = reinterpret_cast<uint8_t *>(Bytes.data());
    auto PE = locatePEHeaders(Data, Bytes.size());
    PE.FileHeader->NumberOfSections = 2;
    auto *Sections = reinterpret_cast<coff_section *>(PE.SectionTable);
    Sections[0].VirtualSize = Sections[0].SizeOfRawData;
    auto &DataSection = Sections[1];
    std::memcpy(DataSection.Name, ".data", 5);
    DataSection.VirtualAddress = 0x3000;
    DataSection.VirtualSize = 0x200;
    DataSection.PointerToRawData = 0x400;
    DataSection.SizeOfRawData = 0x200;
    DataSection.Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA |
                                  IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;
    setPESizeOfImage(PE, 0x4000);

    // movw r2, #0x30c8; movt r2, #0x40; bx lr
    auto *Code = Data + Sections[0].PointerToRawData;
    writeLE<uint16_t>(Code, 0xf243);
    writeLE<uint16_t>(Code + 2, 0x02c8);
    writeLE<uint16_t>(Code + 4, V == BadOpcode ? 0xf240 : 0xf2c0);
    writeLE<uint16_t>(Code + 6, V == OtherRegister ? 0x0340
                                : V == Unmapped    ? 0x0250
                                                   : 0x0240);
    writeLE<uint16_t>(Code + 8, 0x4770);
    setPEDataDirectory(PE, BASE_RELOCATION_TABLE, 0x3100, 12);
    writeLE<uint32_t>(Data + 0x500, 0x1000);
    writeLE<uint32_t>(Data + 0x504, 12);
    const unsigned Offset = V == Odd ? 1 : V == Truncated ? 0x1fc : 0;
    writeLE<uint16_t>(
        Data + 0x508,
        V == NoFixup ? 0 : (IMAGE_REL_BASED_ARM_MOV32T << 12) | Offset);
    if (V == Overlap)
      writeLE<uint16_t>(Data + 0x50a, (IMAGE_REL_BASED_HIGHLOW << 12) | 4);

    for (bool Restricted : {false, true}) {
      SCOPED_TRACE(Restricted);
      auto Image = load(Bytes, Restricted);
      if (V == OtherRegister || V == BadOpcode || V == Odd || V == Truncated ||
          V == Overlap) {
        ASSERT_FALSE(bool(Image));
        const auto Error = llvm::toString(Image.takeError());
        const char *Reason = V == Truncated ? "file-backed"
                             : V == Overlap ? "overlapping"
                                            : "MOV32T";
        EXPECT_NE(Error.find(Reason), std::string::npos) << Error;
        continue;
      }
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const auto &Halves = Image->InstructionPageAddressFragments;
      if (V != Exact) {
        EXPECT_TRUE(Halves.empty());
        continue;
      }
      ASSERT_EQ(Halves.size(), 1u);
      const auto Half = Halves.find(0x401004);
      ASSERT_NE(Half, Halves.end());
      EXPECT_EQ(Half->second.TargetVA, 0x4030c8u);
      EXPECT_EQ(Half->second.TargetOwnerVA, 0x403000u);
      EXPECT_TRUE(Image->DataAddressRelocOperands.empty());
      EXPECT_TRUE(Image->CodeAddressRelocOperands.empty());
    }
  }
}

// Three HIGHLOW fields in the same executable section: code naming a literal,
// code naming the entry, and a CRT initializer slot naming that same entry.
TEST(PEHeaderMapping, LinkerGroupsClassifyMergedDataRelocations) {
  constexpr uint32_t PGUSignature = 0x50475500, LTCG = 0x4c544347;
  enum Variant {
    PGU,
    LinkTime,
    Overlap,
    CrossesSection,
    Truncated,
    Conflict,
    Unknown
  };
  for (Variant V :
       {PGU, LinkTime, Overlap, CrossesSection, Truncated, Conflict, Unknown}) {
    SCOPED_TRACE(V);
    auto Fixture = test::peImageBaseWalker(IMAGE_FILE_MACHINE_I386, false);
    auto *Data = reinterpret_cast<uint8_t *>(Fixture.Bytes.data());
    auto PE = locatePEHeaders(Data, Fixture.Bytes.size());
    auto *Sections = reinterpret_cast<coff_section *>(PE.SectionTable);
    Sections[1].VirtualSize = 0x200;
    const auto Text = Sections[0].PointerToRawData;
    const auto Reloc = Sections[1].PointerToRawData;
    const va_t Entry = Fixture.Entry, Literal = Entry + 0x28,
               Callback = Entry + 0x30;
    writeLE<uint32_t>(Data + Text + 3, Literal);
    writeLE<uint32_t>(Data + Text + 0x0c, Entry);
    writeLE<uint32_t>(Data + Text + 0x30, Entry);
    writeLE<uint16_t>(Data + Reloc + 12,
                      (IMAGE_REL_BASED_HIGHLOW << 12) | 0x30);
    constexpr size_t Table = 0x40, Payload = 0x80;
    auto &Record = *reinterpret_cast<debug_directory *>(Data + Reloc + Table);
    setPEDataDirectory(PE, DEBUG_DIRECTORY, Sections[1].VirtualAddress + Table,
                       sizeof(Record));
    Record.Type = IMAGE_DEBUG_TYPE_POGO;
    Record.AddressOfRawData = Sections[1].VirtualAddress + Payload;
    Record.PointerToRawData = Reloc + Payload;
    auto *Groups = Data + Reloc + Payload;
    writeLE<uint32_t>(Groups, V == Unknown    ? 0xffffffff
                              : V == LinkTime ? LTCG
                                              : PGUSignature);
    size_t At = sizeof(uint32_t);
    const auto Add = [&](uint32_t RVA, uint32_t Size, llvm::StringRef Name) {
      writeLE<uint32_t>(Groups + At, RVA);
      writeLE<uint32_t>(Groups + At + 4, Size);
      std::memcpy(Groups + At + 8, Name.data(), Name.size());
      At += 8 + llvm::alignTo(Name.size() + 1, 4);
    };
    // The table's order is independent of address order.
    Add(0x1030, 4, ".CRT$XCU");
    Add(0x1000, V == Overlap ? 0x30 : 0x20, ".text$mn");
    Add(0x1028, 8, ".rdata$zz");
    if (V == CrossesSection)
      Add(0x1038, 16, ".rdata$x");
    Record.SizeOfData = V == Truncated ? At - 1 : At;
    if (V == Conflict) {
      auto *Second =
          reinterpret_cast<debug_directory *>(Data + Reloc + Table) + 1;
      *Second = Record;
      Second->SizeOfData = sizeof(uint32_t);
      setPEDataDirectory(PE, DEBUG_DIRECTORY,
                         Sections[1].VirtualAddress + Table,
                         2 * sizeof(Record));
    }

    for (bool Restricted : {false, true}) {
      auto Image = load(Fixture.Bytes, Restricted);
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->CodeAddressRelocOperands.count(Entry + 0x0c));
      EXPECT_TRUE(Image->CodeRefTargets.count(Entry));
      const bool Valid = V == PGU || V == LinkTime;
      EXPECT_EQ(Image->CodeRefTargets.count(Literal), !Valid);
      EXPECT_EQ(Image->DataAddressRelocOperands.count(Entry + 3), Valid);
      EXPECT_EQ(Image->CodePtrRelocSlots.count(Callback), Valid);
      EXPECT_EQ(Image->CodeAddressRelocOperands.count(Callback), !Valid);
      EXPECT_EQ(llvm::any_of(Image->LoadDiagnostics,
                             [](const LoadDiagnostic &D) {
                               return D.Code == "pe.linker_data_groups";
                             }),
                !Valid && V != Unknown);
    }
  }
}

TEST(PEHeaderMapping, OriginalHeadersAreReadableInFullAndRestrictedImages) {
  for (const auto [Is64, Machine] :
       {std::pair{false, uint16_t(IMAGE_FILE_MACHINE_I386)},
        {true, uint16_t(IMAGE_FILE_MACHINE_AMD64)},
        {false, uint16_t(IMAGE_FILE_MACHINE_ARMNT)},
        {true, uint16_t(IMAGE_FILE_MACHINE_ARM64)}})
    for (bool Restricted : {false, true})
      for (bool LongStub : {false, true})
        for (bool ZeroVirtualSize : {false, true}) {
          SCOPED_TRACE(::testing::Message()
                       << Machine << ':' << Restricted << ':' << LongStub << ':'
                       << ZeroVirtualSize);
          auto Bytes = test::peHeaderImage(Is64, Machine, LongStub);
          auto Headers = locatePEHeaders(
              reinterpret_cast<uint8_t *>(Bytes.data()), Bytes.size());
          if (ZeroVirtualSize)
            reinterpret_cast<coff_section *>(Headers.SectionTable)
                ->VirtualSize = 0;
          const auto Size = getPESizeOfHeaders(Headers);
          const auto Base = getPEImageBase(Headers);
          auto Image = load(Bytes, Restricted);
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
          EXPECT_EQ(Image->Raw.empty(), Restricted);
          EXPECT_TRUE(coff_loader::hasCheckedPEHeaderMapping(
              *Image, Image->Sections.size() - 1));
          EXPECT_EQ(COFFLoader::hasExpectedPEMappingInventory(
                        *Image, Headers.NumSections),
                    !Restricted);
          const auto *Data = Image->readVA(Base, Size);
          ASSERT_NE(Data, nullptr);
          EXPECT_EQ(std::memcmp(Data, Bytes.data(), Size), 0);
          EXPECT_EQ(Image->readVA(Base + Size, 1), nullptr);
          const auto *Owner = Image->getSectionFor(Base);
          ASSERT_NE(Owner, nullptr);
          EXPECT_TRUE(Owner->IsImageHeader);
          EXPECT_FALSE(Image->Sections.front().IsImageHeader);
          EXPECT_TRUE(Owner->isReadable());
          EXPECT_FALSE(Owner->isWritable());
          EXPECT_FALSE(Owner->isExecutable());
          EXPECT_FALSE(Image->isCodeAddress(Base));
          const size_t BaseOffset = Headers.OptionalHeader -
                                    reinterpret_cast<uint8_t *>(Bytes.data()) +
                                    (Is64 ? offsetof(pe32plus_header, ImageBase)
                                          : offsetof(pe32_header, ImageBase));
          const unsigned Width = Is64 ? 8 : 4;
          for (const auto [Begin, End] :
               {std::pair<size_t, size_t>{0, BaseOffset},
                {BaseOffset + Width, Size}}) {
            const auto Read =
                readImmutableImageBytes(*Image, Base + Begin, End - Begin);
            ASSERT_TRUE(Read);
            EXPECT_EQ(*Read, std::vector<uint8_t>(Bytes.begin() + Begin,
                                                  Bytes.begin() + End));
          }
          EXPECT_FALSE(readImmutableImageBytes(*Image, Base, Size));
          EXPECT_FALSE(
              readImmutableImageBytes(*Image, Base + BaseOffset, Width));
          EXPECT_FALSE(readImmutableImagePointer(*Image, Base + BaseOffset));
          EXPECT_TRUE(Image->DataPtrRelocSlots.count(Base + BaseOffset));
          EXPECT_EQ(Image->DataPtrRelocTargetOwners.at(Base + BaseOffset),
                    Base);
          EXPECT_FALSE(readImmutableImageBytes(*Image, Base + Size - 1, 2));
          // Mapping a header never bypasses an overlapping runtime fixup.
          Image->BaseRelocations.push_back(
              {Base + 0x3c, IMAGE_REL_BASED_HIGHLOW});
          EXPECT_FALSE(readImmutableImageBytes(*Image, Base + 0x3c, 4));
        }
}

TEST(PEHeaderMapping, HeaderIdentityRequiresBothRegionsAndNativeCount) {
  for (bool Restricted : {false, true})
    for (unsigned Mutation = 0; Mutation != 20; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Restricted << ':' << Mutation);
      auto Image =
          load(test::peHeaderImage(true, IMAGE_FILE_MACHINE_AMD64), Restricted);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const size_t Count = Image->Sections.size() - 1;
      ASSERT_TRUE(coff_loader::hasCheckedPEHeaderMapping(*Image, Count));
      auto &Section = Image->Sections.back();
      auto &Segment = Image->Segments.back();
      switch (Mutation) {
      case 0:
        Section.Name += "changed";
        break;
      case 1:
        Segment.Name += "changed";
        break;
      case 2:
        ++Section.VA;
        break;
      case 3:
        ++Segment.VA;
        break;
      case 4:
        ++Section.FileOff;
        break;
      case 5:
        ++Segment.FileSz;
        break;
      case 6:
        Section.Flags = Section.Flags | SegmentFlags::Writable;
        break;
      case 7:
        Segment.Flags = Segment.Flags | SegmentFlags::Writable;
        break;
      case 8:
        Section.Type = IMAGE_SCN_CNT_INITIALIZED_DATA;
        break;
      case 9:
        ++Section.Alignment;
        break;
      case 10:
        Segment.Data[0x3c] ^= 1;
        break;
      case 11:
        Section.Data.assign(1, 0);
        break;
      case 12:
        if (Image->Raw.empty())
          Segment.Data[0] = 0;
        else
          Image->Raw[0] = 0;
        break;
      case 13:
        Image->LoadOnlyFunctionEntries.clear();
        Section.Data.clear();
        break;
      case 14:
        Image->Segments.pop_back();
        break;
      case 15:
        Image->Segments.push_back(Segment);
        Image->Sections.push_back(Section);
        break;
      case 16:
        Image->Format = BinaryFormat::ELF;
        break;
      case 17:
        ++Image->Base;
        break;
      case 18:
        if (Image->Raw.empty())
          Segment.Data[0x86] = 2;
        else
          Image->Raw[0x86] = 2;
        break;
      case 19:
        Segment.ReadOnlyAfterRelocations = true;
        break;
      }
      EXPECT_FALSE(coff_loader::hasCheckedPEHeaderMapping(*Image, Count));
    }
}

TEST(PEHeaderMapping, InventoryRejectsMissingDuplicateOrChangedHeaderIdentity) {
  for (const auto [Is64, Machine] :
       {std::pair{false, uint16_t(IMAGE_FILE_MACHINE_I386)},
        {true, uint16_t(IMAGE_FILE_MACHINE_AMD64)},
        {true, uint16_t(IMAGE_FILE_MACHINE_ARM64)}})
    for (unsigned Mutation = 0; Mutation != 24; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Machine << ':' << Mutation);
      auto Bytes = test::peHeaderImage(Is64, Machine);
      auto Image = load(Bytes, false);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const size_t Count = Image->Sections.size() - 1;
      ASSERT_TRUE(COFFLoader::hasExpectedPEMappingInventory(*Image, Count));
      EXPECT_FALSE(
          COFFLoader::hasExpectedPEMappingInventory(*Image, Count + 1));
      EXPECT_FALSE(COFFLoader::hasExpectedPEMappingInventory(*Image, 0));
      auto &Segment = Image->Segments.back();
      auto &Section = Image->Sections.back();
      switch (Mutation) {
      case 0:
        Image->Segments.pop_back();
        break;
      case 1:
        Image->Sections.pop_back();
        break;
      case 2:
        Image->Segments.pop_back();
        Image->Sections.pop_back();
        break;
      case 3:
        Image->Segments.push_back(Segment);
        Image->Sections.push_back(Section);
        break;
      case 4:
        Segment.Data.back() ^= 1;
        break;
      case 5:
        Section.Data.back() ^= 1;
        break;
      case 6:
        Segment.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
        break;
      case 7:
        Section.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
        break;
      case 8:
        Section.IsImageHeader = false;
        break;
      case 9:
        Image->Sections.front().IsImageHeader = true;
        break;
      case 10:
        std::swap(Image->Segments.front(), Segment);
        std::swap(Image->Sections.front(), Section);
        break;
      case 11:
        Segment.FileOff = 1;
        break;
      case 12:
        ++Section.VA;
        break;
      case 13:
        Section.Type = IMAGE_SCN_CNT_INITIALIZED_DATA;
        break;
      case 14:
        Segment.ReadOnlyAfterRelocations = true;
        break;
      case 15:
        Section.Alignment = 1;
        break;
      case 16:
        Image->Raw[sizeof(dos_header)] ^= 1;
        break;
      case 17:
        Section.SegmentName = "other";
        break;
      case 18:
        Segment.Name = ".data";
        break;
      case 19:
        --Section.FileSz;
        break;
      case 20:
        ++Segment.Size;
        break;
      case 21:
        Image->Raw.clear();
        break;
      case 22:
        Image->Format = BinaryFormat::ELF;
        break;
      case 23:
        Image->IsRelocatable = true;
        break;
      }
      EXPECT_FALSE(COFFLoader::hasExpectedPEMappingInventory(*Image, Count));
    }
}

TEST(PEHeaderMapping, AmbiguousOrMalformedHeadersPublishNoHeaderRegion) {
  for (bool Is64 : {false, true})
    for (bool Restricted : {false, true})
      for (unsigned Mutation = 0; Mutation != 19; ++Mutation) {
        SCOPED_TRACE(::testing::Message()
                     << Is64 << ':' << Restricted << ':' << Mutation);
        auto Bytes = test::peHeaderImage(Is64, Is64 ? IMAGE_FILE_MACHINE_AMD64
                                                    : IMAGE_FILE_MACHINE_I386);
        auto Headers = locatePEHeaders(
            reinterpret_cast<uint8_t *>(Bytes.data()), Bytes.size());
        auto *Section = reinterpret_cast<coff_section *>(Headers.SectionTable);
        const auto Set = [&](auto *PE) {
          switch (Mutation) {
          case 0:
            PE->SizeOfHeaders = 0;
            break;
          case 1:
            PE->SizeOfHeaders = 0x180; // Section table is outside the extent.
            break;
          case 2:
            PE->SizeOfHeaders = 0x600; // Missing file-backed bytes.
            break;
          case 3:
            PE->FileAlignment = 0;
            break;
          case 4:
            PE->FileAlignment = 768;
            break;
          case 5:
            PE->SectionAlignment = 512;
            break;
          case 6:
            PE->SizeOfHeaders = 0x201;
            break;
          case 7:
            Section->VirtualAddress = 0x200; // Separate bytes, shared page.
            Section->Characteristics = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;
            break;
          case 8:
            Section->VirtualAddress = 0;
            break;
          case 9:
            Section->PointerToRawData = 0x100;
            break;
          case 10:
            Section->SizeOfRawData = 0x400;
            break;
          case 11:
            PE->SizeOfImage = 0x1000;
            break;
          case 12:
            PE->SizeOfImage = 0x2001;
            break;
          case 13:
            if constexpr (sizeof(PE->ImageBase) == 8)
              PE->ImageBase = UINT64_MAX - 0xffff;
            else
              PE->ImageBase = UINT32_MAX - 0xffff;
            PE->SizeOfImage = 0x20000;
            break;
          case 14:
            Section->VirtualAddress = UINT32_MAX;
            break;
          case 15:
            Section->VirtualSize = UINT32_MAX;
            break;
          case 16:
            PE->ImageBase = 0x400001;
            break;
          case 17:
            PE->SectionAlignment = 0;
            break;
          case 18:
            PE->FileAlignment = 0x2000; // Larger than section alignment.
            break;
          }
        };
        if (Is64)
          Set(reinterpret_cast<pe32plus_header *>(Headers.OptionalHeader));
        else
          Set(reinterpret_cast<pe32_header *>(Headers.OptionalHeader));
        auto Image = load(Bytes, Restricted);
        if (!Image) {
          llvm::consumeError(Image.takeError());
          continue;
        }
        EXPECT_TRUE(llvm::none_of(Image->Segments, [](const auto &Segment) {
          return Segment.Name == "<PE headers>";
        }));
        EXPECT_TRUE(llvm::none_of(Image->Sections, [](const auto &Section) {
          return Section.Name == "<PE headers>";
        }));
        if (!Restricted)
          EXPECT_TRUE(COFFLoader::hasExpectedPEMappingInventory(
              *Image, Headers.NumSections));
        EXPECT_TRUE(llvm::any_of(Image->LoadDiagnostics, [](const auto &D) {
          return D.Code == "pe.headers_unmapped";
        }));
      }
}

TEST(PEHeaderMapping, LoaderWritesCannotSupplyImmutableHeaderBytes) {
  for (bool Is64 : {false, true})
    for (unsigned Mutation = 0; Mutation != 33; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Is64 << ':' << Mutation);
      auto Bytes = test::peHeaderImage(Is64, Is64 ? IMAGE_FILE_MACHINE_AMD64
                                                  : IMAGE_FILE_MACHINE_I386);
      // Discard the source fixture's unrelated canary before laying out tables.
      std::fill(Bytes.begin() + 0x210, Bytes.end(), 0);
      auto *Data = reinterpret_cast<uint8_t *>(Bytes.data());
      auto PE = locatePEHeaders(Data, Bytes.size());
      auto *Section = reinterpret_cast<coff_section *>(PE.SectionTable);
      Section->VirtualSize = 512;
      const auto Base = getPEImageBase(PE);
      const unsigned Width = Is64 ? 8 : 4;
      const auto Put32 = [&](size_t At, uint32_t Value) {
        writeLE<uint32_t>(Data + At, Value);
      };
      const auto PutPointer = [&](size_t At, uint64_t Value) {
        if (Is64)
          writeLE<uint64_t>(Data + At, Value);
        else
          Put32(At, Value);
      };
      // One ordinary import, an independent lookup array and its IAT.
      setPEDataDirectory(PE, IMPORT_TABLE, 0x1010, 40);
      setPEDataDirectory(PE, IAT, 0x10a0, 2 * Width);
      Put32(0x210, 0x1080);
      Put32(0x21c, 0x1060);
      Put32(0x220, 0x10a0);
      std::memcpy(Data + 0x260, "example.dll", 12);
      PutPointer(0x280, (uint64_t{1} << (Width * 8 - 1)) | 1);
      PutPointer(0x2a0, (uint64_t{1} << (Width * 8 - 1)) | 1);
      // Legacy load configuration may initialize its cookie, outside headers.
      const size_t ConfigSize =
          Is64 ? offsetof(coff_load_configuration64, GuardCFCheckFunction)
               : offsetof(coff_load_configuration32, GuardCFCheckFunction);
      const size_t Cookie =
          Is64 ? offsetof(coff_load_configuration64, SecurityCookie)
               : offsetof(coff_load_configuration32, SecurityCookie);
      const size_t Lock =
          Is64 ? offsetof(coff_load_configuration64, LockPrefixTable)
               : offsetof(coff_load_configuration32, LockPrefixTable);
      const size_t Edit = Is64 ? offsetof(coff_load_configuration64, EditList)
                               : offsetof(coff_load_configuration32, EditList);
      setPEDataDirectory(PE, LOAD_CONFIG_TABLE, 0x10c0, Is64 ? ConfigSize : 64);
      Put32(0x2c0, ConfigSize);
      PutPointer(0x2c0 + Cookie, Base + 0x11c0);
      setPEDataDirectory(PE, BASE_RELOCATION_TABLE, 0x1140, 16);
      Put32(0x340, 0x1000);
      Put32(0x344, 16);
      const uint16_t Kind =
          Is64 ? IMAGE_REL_BASED_DIR64 : IMAGE_REL_BASED_HIGHLOW;
      writeLE<uint16_t>(Data + 0x348, (Kind << 12) | 0x180);
      writeLE<uint16_t>(Data + 0x34a, (Kind << 12) | (0xc0 + Cookie));
      PutPointer(0x380, Base + 0x1188);
      switch (Mutation) {
      case 1:
        Put32(0x220, 0x40); // IAT writes to headers.
        break;
      case 2:
        Put32(0x210, 0x40); // Unsupported header-resident lookup metadata.
        break;
      case 3:
        setPEDataDirectory(PE, IMPORT_TABLE, 0x40, 40);
        break;
      case 4:
        Put32(0x220, 0);
        break;
      case 5:
        setPEDataDirectory(PE, IMPORT_TABLE, 0x1010, 20);
        break;
      case 6:
        Put32(0x210, 0x11f8);
        PutPointer(0x3f8, 1);
        Put32(0x3fc, 1); // No complete null lookup before section end.
        break;
      case 7:
        Put32(0x340, 0);
        writeLE<uint16_t>(Data + 0x348, (Kind << 12) | 0x20);
        break;
      case 8:
        PutPointer(0x2c0 + Cookie, Base + 0x3c);
        break;
      case 9:
        PutPointer(0x2c0 + Cookie, Base - 2);
        break;
      case 10:
        PutPointer(0x2c0 + Lock, Base + 0x11f0);
        break;
      case 11:
        PutPointer(0x2c0 + Edit, Base + 0x11f0);
        break;
      case 12:
        Put32(0x2c0, ConfigSize + 4);
        break;
      case 13:
        Put32(0x2c0, Cookie + 2);
        break;
      case 14:
      case 15:
      case 16:
      case 17: {
        const unsigned Directories[] = {TLS_TABLE, BOUND_IMPORT,
                                        DELAY_IMPORT_DESCRIPTOR,
                                        CLR_RUNTIME_HEADER};
        setPEDataDirectory(PE, Directories[Mutation - 14], 0x1180, 32);
        break;
      }
      case 18:
        setPEDataDirectory(PE, IAT, UINT32_MAX - 15, 32);
        break;
      case 19:
        writeLE<uint16_t>(Data + 0x348,
                          (IMAGE_REL_BASED_HIGHADJ << 12) | 0x180);
        break;
      case 20:
        PE.FileHeader->NumberOfSections = 2;
        Section[1] = Section[0]; // Ambiguous metadata owner.
        break;
      case 21:
        // Ordinary imports may use the IAT itself as their lookup array.
        Put32(0x210, 0);
        break;
      case 22:
        // ABSOLUTE relocation padding has no write footprint.
        writeLE<uint16_t>(Data + 0x348, 0x20);
        break;
      case 23:
        Put32(0x220, 0x1020); // IAT replaces a later descriptor.
        break;
      case 24:
        Put32(0x220, 0x1080 + Width); // IAT replaces a lookup terminator.
        break;
      case 25:
        writeLE<uint16_t>(Data + 0x348, (Kind << 12) | 0x20);
        break;
      case 26:
        writeLE<uint16_t>(Data + 0x348, (Kind << 12) | 0xc0);
        break;
      case 27:
        writeLE<uint16_t>(Data + 0x34a, 0); // Cookie would not move on rebase.
        break;
      case 28:
        writeLE<uint16_t>(Data + 0x34a, (Kind << 12) | (0xc0 + Cookie - 1));
        break;
      case 29:
        PutPointer(0x2c0 + Cookie, Base + 0x3000);
        break;
      case 30:
        PutPointer(0x2c0 + Cookie, 0);
        writeLE<uint16_t>(Data + 0x348, 0x20);
        writeLE<uint16_t>(Data + 0x34a, 0x24);
        Put32(0x340, 0);
        break;
      case 31:
        // An independent ordinary relocation may initialize the cookie value.
        writeLE<uint16_t>(Data + 0x348, (Kind << 12) | 0x1c0);
        break;
      case 32: {
        const size_t SEH =
            Is64 ? offsetof(coff_load_configuration64, SEHandlerTable)
                 : offsetof(coff_load_configuration32, SEHandlerTable);
        PutPointer(0x2c0 + SEH, Base + 0x11a0);
        writeLE<uint16_t>(Data + 0x348, (Kind << 12) | (0xc0 + SEH));
        break;
      }
      }
      const bool Expected =
          Mutation == 0 || Mutation == 21 || Mutation == 22 || Mutation >= 30;
      auto Image = load(Bytes, false);
      if (!Image) {
        const auto Error = llvm::toString(Image.takeError());
        EXPECT_FALSE(Expected) << Error;
        continue;
      }
      EXPECT_EQ(Image->readVA(Base, 2) != nullptr, Expected);
      EXPECT_EQ(bool(readImmutableImageBytes(*Image, Base, 2)), Expected);
    }
}

TEST(PEHeaderMapping, ExtendedPE32GuardSlotsHaveBoundedLoaderWrites) {
  using Config = coff_load_configuration32;
  constexpr unsigned ConfigRVA = 0x1020, RelocsRVA = 0x1140;
  constexpr unsigned Check = offsetof(Config, GuardCFCheckFunction);
  constexpr unsigned Cast = offsetof(Config, CastGuardOsDeterminedFailureMode);
  auto Original = test::peHeaderImage(false, IMAGE_FILE_MACHINE_I386);
  std::fill(Original.begin() + 0x210, Original.end(), 0);
  auto *Data = reinterpret_cast<uint8_t *>(Original.data());
  auto PE = locatePEHeaders(Data, Original.size());
  auto *Section = reinterpret_cast<coff_section *>(PE.SectionTable);
  Section->VirtualSize = 0x200;
  const uint32_t Base = getPEImageBase(PE);
  setPEDataDirectory(PE, LOAD_CONFIG_TABLE, ConfigRVA, 64);
  setPEDataDirectory(PE, BASE_RELOCATION_TABLE, RelocsRVA, 12);
  auto *ConfigBytes = Data + 0x220;
  writeLE<uint32_t>(ConfigBytes, sizeof(Config));
  writeLE<uint32_t>(ConfigBytes + Check, Base + 0x1180);
  writeLE<uint32_t>(ConfigBytes + Cast, Base + 0x11c0);
  writeLE<uint32_t>(ConfigBytes + offsetof(Config, GuardFlags),
                    uint32_t(GuardFlags::CF_INSTRUMENTED));
  writeLE<uint32_t>(Data + 0x340, 0x1000);
  writeLE<uint32_t>(Data + 0x344, 12);
  const auto Fixup = [](unsigned Offset) {
    return uint16_t((IMAGE_REL_BASED_HIGHLOW << 12) | (0x20 + Offset));
  };
  writeLE<uint16_t>(Data + 0x348, Fixup(Check));
  writeLE<uint16_t>(Data + 0x34a, Fixup(Cast));

  const auto HasHeaders = [&](const std::string &Bytes) {
    auto Image = load(Bytes, false);
    if (!Image) {
      llvm::consumeError(Image.takeError());
      return false;
    }
    return bool(readImmutableImageBytes(*Image, Base, 2));
  };
  EXPECT_TRUE(HasHeaders(Original));
  constexpr unsigned GuardMemcpy = Cast + sizeof(uint32_t);
  auto WithGuardMemcpy = Original;
  auto *Extended = reinterpret_cast<uint8_t *>(WithGuardMemcpy.data()) + 0x220;
  writeLE<uint32_t>(Extended, GuardMemcpy + sizeof(uint32_t));
  EXPECT_TRUE(HasHeaders(WithGuardMemcpy));
  writeLE<uint32_t>(Extended + GuardMemcpy, Base + 0x11d0);
  EXPECT_FALSE(HasHeaders(WithGuardMemcpy));
  const auto AfterWrite = [&](size_t Offset, auto Value) {
    auto Bytes = Original;
    writeLE(reinterpret_cast<uint8_t *>(Bytes.data()) + Offset, Value);
    return HasHeaders(Bytes);
  };
  for (unsigned Field : {Check, Cast}) {
    EXPECT_FALSE(AfterWrite(0x220 + Field, Base + 0x3c));
    EXPECT_FALSE(AfterWrite(Field == Check ? 0x348 : 0x34a, uint16_t{0}));
  }
  EXPECT_FALSE(AfterWrite(0x220 + Cast, Base + 0x1180));
  EXPECT_FALSE(AfterWrite(0x220 + offsetof(Config, DynamicValueRelocTable),
                          Base + 0x1190));
  EXPECT_FALSE(AfterWrite(0x220 + offsetof(Config, GuardFlags),
                          uint32_t(GuardFlags::CF_FUNCTION_TABLE_PRESENT)));
}

TEST(PEHeaderMapping, InitializationExhaustionDoesNotPublishPartialHeaders) {
  for (bool Is64 : {false, true}) {
    auto Bytes = test::peHeaderImage(Is64, Is64 ? IMAGE_FILE_MACHINE_AMD64
                                                : IMAGE_FILE_MACHINE_I386);
    constexpr uint32_t Extent = limits::kMaxPEHeaderInitializationWork;
    Bytes.resize(Extent + 512, 0);
    auto PE = locatePEHeaders(reinterpret_cast<uint8_t *>(Bytes.data()),
                              Bytes.size());
    const auto Set = [&](auto *Header) {
      Header->SizeOfHeaders = Extent;
      Header->SizeOfImage = Extent + 4096;
      Header->AddressOfEntryPoint = Extent;
    };
    if (Is64)
      Set(reinterpret_cast<pe32plus_header *>(PE.OptionalHeader));
    else
      Set(reinterpret_cast<pe32_header *>(PE.OptionalHeader));
    auto *Section = reinterpret_cast<coff_section *>(PE.SectionTable);
    Section->VirtualAddress = Extent;
    Section->PointerToRawData = Extent;
    auto Image = load(Bytes, false);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->readVA(getPEImageBase(PE), 2), nullptr);
    EXPECT_TRUE(llvm::any_of(Image->LoadDiagnostics, [](const auto &D) {
      return D.Code == "pe.headers_unmapped";
    }));
  }
}

} // namespace
} // namespace neverd
