//===- MachOARM64RelocationTests.cpp - Mach-O ARM64 relocations ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/MachO/MachOArm64e.h"
#include "neverd/loader/MachO/MachOLoader.h"
#include "neverd/loader/MachO/MachOLoaderUtils.h"
#include "neverd/loader/MachO/MachOMetadataPointer.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/BinaryFormat/MachO.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace neverd;
using namespace llvm::MachO;

constexpr uint64_t SectionVA = 0x100000000ULL;

struct RawRelocation {
  uint32_t Offset = 0;
  uint32_t SymbolNumber = 0;
  bool IsPCRel = false;
  uint32_t Length = 2;
  bool IsExternal = true;
  uint32_t Type = 0;
};

struct SymbolSpec {
  uint64_t Address = 0;
  uint8_t Type = static_cast<uint8_t>(N_SECT) | static_cast<uint8_t>(N_EXT);
  uint8_t Section = 1;
  uint16_t Description = 0;
};

template <typename T>
void writeObject(std::vector<uint8_t> &Bytes, size_t Offset, const T &Value) {
  ASSERT_LE(Offset + sizeof(T), Bytes.size());
  std::memcpy(Bytes.data() + Offset, &Value, sizeof(T));
}

size_t alignTo(size_t Value, size_t Alignment) {
  return (Value + Alignment - 1) & ~(Alignment - 1);
}

uint32_t relocationWord(const RawRelocation &Reloc) {
  return (Reloc.SymbolNumber & 0x00ffffffu) | (uint32_t(Reloc.IsPCRel) << 24) |
         ((Reloc.Length & 3u) << 25) | (uint32_t(Reloc.IsExternal) << 27) |
         ((Reloc.Type & 0xfu) << 28);
}

std::vector<uint8_t>
makeObjectWithSymbols(uint32_t CPUType, llvm::ArrayRef<uint8_t> SectionData,
                      llvm::ArrayRef<RawRelocation> Relocations,
                      llvm::ArrayRef<SymbolSpec> Symbols,
                      std::optional<uint32_t> CPUSubtype = std::nullopt) {
  constexpr size_t HeaderSize = sizeof(mach_header_64);
  constexpr size_t SegmentCommandSize =
      sizeof(segment_command_64) + sizeof(section_64);
  constexpr size_t CommandsSize = SegmentCommandSize + sizeof(symtab_command);
  const size_t DataOffset = alignTo(HeaderSize + CommandsSize, 8);
  const size_t RelocationOffset = alignTo(DataOffset + SectionData.size(), 8);
  const size_t SymbolOffset =
      RelocationOffset + Relocations.size() * sizeof(relocation_info);

  std::string StringTable(1, '\0');
  std::vector<uint32_t> NameOffsets;
  for (size_t I = 0; I < Symbols.size(); ++I) {
    NameOffsets.push_back(static_cast<uint32_t>(StringTable.size()));
    StringTable += "_target" + std::to_string(I);
    StringTable.push_back('\0');
  }
  const size_t StringOffset = SymbolOffset + Symbols.size() * sizeof(nlist_64);
  std::vector<uint8_t> Bytes(StringOffset + StringTable.size());

  mach_header_64 Header{};
  Header.magic = MH_MAGIC_64;
  Header.cputype = CPUType;
  Header.cpusubtype =
      CPUSubtype.value_or(CPUType == CPU_TYPE_ARM64
                              ? static_cast<uint32_t>(CPU_SUBTYPE_ARM64_ALL)
                              : static_cast<uint32_t>(CPU_SUBTYPE_X86_64_ALL));
  Header.filetype = MH_OBJECT;
  Header.ncmds = 2;
  Header.sizeofcmds = CommandsSize;
  writeObject(Bytes, 0, Header);

  segment_command_64 Segment{};
  Segment.cmd = LC_SEGMENT_64;
  Segment.cmdsize = SegmentCommandSize;
  Segment.vmaddr = SectionVA;
  Segment.vmsize = SectionData.size();
  Segment.fileoff = DataOffset;
  Segment.filesize = SectionData.size();
  Segment.maxprot = VM_PROT_READ | VM_PROT_EXECUTE;
  Segment.initprot = Segment.maxprot;
  Segment.nsects = 1;
  writeObject(Bytes, HeaderSize, Segment);

  section_64 Section{};
  std::memcpy(Section.sectname, "__text", 6);
  std::memcpy(Section.segname, "__TEXT", 6);
  Section.addr = SectionVA;
  Section.size = SectionData.size();
  Section.offset = DataOffset;
  Section.align = 2;
  Section.reloff = RelocationOffset;
  Section.nreloc = Relocations.size();
  Section.flags = static_cast<uint32_t>(S_REGULAR) |
                  static_cast<uint32_t>(S_ATTR_PURE_INSTRUCTIONS) |
                  static_cast<uint32_t>(S_ATTR_SOME_INSTRUCTIONS);
  writeObject(Bytes, HeaderSize + sizeof(segment_command_64), Section);

  symtab_command Symtab{};
  Symtab.cmd = LC_SYMTAB;
  Symtab.cmdsize = sizeof(symtab_command);
  Symtab.symoff = SymbolOffset;
  Symtab.nsyms = Symbols.size();
  Symtab.stroff = StringOffset;
  Symtab.strsize = StringTable.size();
  writeObject(Bytes, HeaderSize + SegmentCommandSize, Symtab);

  std::copy(SectionData.begin(), SectionData.end(), Bytes.begin() + DataOffset);
  for (size_t I = 0; I < Relocations.size(); ++I) {
    const size_t Offset = RelocationOffset + I * sizeof(relocation_info);
    neverd::writeLE<uint32_t>(Bytes.data() + Offset, Relocations[I].Offset);
    neverd::writeLE<uint32_t>(Bytes.data() + Offset + 4,
                              relocationWord(Relocations[I]));
  }
  for (size_t I = 0; I < Symbols.size(); ++I) {
    nlist_64 Symbol{};
    Symbol.n_strx = NameOffsets[I];
    Symbol.n_type = Symbols[I].Type;
    Symbol.n_sect = Symbols[I].Section;
    Symbol.n_desc = Symbols[I].Description;
    Symbol.n_value = Symbols[I].Address;
    writeObject(Bytes, SymbolOffset + I * sizeof(nlist_64), Symbol);
  }
  std::copy(StringTable.begin(), StringTable.end(),
            Bytes.begin() + StringOffset);
  return Bytes;
}

std::vector<uint8_t> makeObject(uint32_t CPUType,
                                llvm::ArrayRef<uint8_t> SectionData,
                                llvm::ArrayRef<RawRelocation> Relocations,
                                llvm::ArrayRef<uint64_t> SymbolAddresses) {
  std::vector<SymbolSpec> Symbols;
  Symbols.reserve(SymbolAddresses.size());
  for (uint64_t Address : SymbolAddresses)
    Symbols.push_back(SymbolSpec{Address});
  return makeObjectWithSymbols(CPUType, SectionData, Relocations, Symbols);
}

std::unique_ptr<llvm::object::MachOObjectFile>
parseObject(const std::vector<uint8_t> &Bytes) {
  llvm::StringRef Data(reinterpret_cast<const char *>(Bytes.data()),
                       Bytes.size());
  auto ObjOrErr = llvm::object::ObjectFile::createMachOObjectFile(
      llvm::MemoryBufferRef(Data, "MachO relocation test"));
  if (!ObjOrErr) {
    ADD_FAILURE() << llvm::toString(ObjOrErr.takeError());
    return nullptr;
  }
  return std::move(*ObjOrErr);
}

BinaryImage makeImage(Arch TargetArch, llvm::ArrayRef<uint8_t> Data) {
  BinaryImage Image;
  Image.Arch = TargetArch;
  Image.Format = BinaryFormat::MachO;
  Image.Bits = Bitness::Bits64;

  Segment Seg;
  Seg.Name = "__TEXT";
  Seg.VA = SectionVA;
  Seg.Size = Data.size();
  Seg.FileSz = Seg.Size;
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data.assign(Data.begin(), Data.end());
  Image.Segments.push_back(std::move(Seg));

  Section Sec;
  Sec.Name = "__text";
  Sec.SegmentName = "__TEXT";
  Sec.VA = SectionVA;
  Sec.Size = Data.size();
  Sec.FileSz = Sec.Size;
  Sec.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Sec.Type = static_cast<uint32_t>(S_REGULAR) |
             static_cast<uint32_t>(S_ATTR_PURE_INSTRUCTIONS) |
             static_cast<uint32_t>(S_ATTR_SOME_INSTRUCTIONS);
  Sec.Data.assign(Data.begin(), Data.end());
  Image.Sections.push_back(std::move(Sec));
  return Image;
}

std::vector<uint8_t>
applyRelocations(Arch TargetArch, uint32_t CPUType,
                 llvm::ArrayRef<uint8_t> SectionData,
                 llvm::ArrayRef<RawRelocation> Relocations,
                 llvm::ArrayRef<uint64_t> SymbolAddresses) {
  auto Bytes = makeObject(CPUType, SectionData, Relocations, SymbolAddresses);
  auto Obj = parseObject(Bytes);
  if (!Obj)
    return {};
  BinaryImage Image = makeImage(TargetArch, SectionData);
  if (llvm::Error Err =
          neverd::macho_loader::applyObjectRelocations(*Obj, Image)) {
    ADD_FAILURE() << llvm::toString(std::move(Err));
    return {};
  }
  return Image.Segments.front().Data;
}

bool relocationApplicationFails(Arch TargetArch, uint32_t CPUType,
                                llvm::ArrayRef<uint8_t> SectionData,
                                llvm::ArrayRef<RawRelocation> Relocations,
                                llvm::ArrayRef<uint64_t> SymbolAddresses) {
  auto Bytes = makeObject(CPUType, SectionData, Relocations, SymbolAddresses);
  auto Obj = parseObject(Bytes);
  if (!Obj)
    return true;
  BinaryImage Image = makeImage(TargetArch, SectionData);
  llvm::Error Err = neverd::macho_loader::applyObjectRelocations(*Obj, Image);
  if (!Err)
    return false;
  llvm::consumeError(std::move(Err));
  return true;
}

std::optional<BinaryImage>
relocatedImage(Arch TargetArch, uint32_t CPUType,
               llvm::ArrayRef<uint8_t> SectionData,
               llvm::ArrayRef<RawRelocation> Relocations,
               llvm::ArrayRef<SymbolSpec> Symbols) {
  auto Bytes =
      makeObjectWithSymbols(CPUType, SectionData, Relocations, Symbols);
  auto Obj = parseObject(Bytes);
  if (!Obj)
    return std::nullopt;
  BinaryImage Image = makeImage(TargetArch, SectionData);
  if (llvm::Error Err =
          neverd::macho_loader::applyObjectRelocations(*Obj, Image)) {
    ADD_FAILURE() << llvm::toString(std::move(Err));
    return std::nullopt;
  }
  return Image;
}

std::vector<uint8_t>
applyRelocationsWithSymbols(Arch TargetArch, uint32_t CPUType,
                            llvm::ArrayRef<uint8_t> SectionData,
                            llvm::ArrayRef<RawRelocation> Relocations,
                            llvm::ArrayRef<SymbolSpec> Symbols) {
  auto Image =
      relocatedImage(TargetArch, CPUType, SectionData, Relocations, Symbols);
  if (!Image)
    return {};
  return Image->Segments.front().Data;
}

uint32_t readInstruction(llvm::ArrayRef<uint8_t> Data, size_t Offset = 0) {
  EXPECT_LE(Offset + sizeof(uint32_t), Data.size());
  return neverd::readLE<uint32_t>(Data.data() + Offset);
}

void writeInstruction(std::vector<uint8_t> &Data, size_t Offset,
                      uint32_t Instruction) {
  ASSERT_LE(Offset + sizeof(uint32_t), Data.size());
  neverd::writeLE<uint32_t>(Data.data() + Offset, Instruction);
}

RawRelocation addendRelocation(uint32_t Offset, int32_t Addend) {
  return {Offset, static_cast<uint32_t>(Addend) & 0x00ffffffu,
          false,  2,
          false,  ARM64_RELOC_ADDEND};
}

RawRelocation arm64InstructionRelocation(uint32_t Offset, uint32_t Type) {
  const bool IsPCRel =
      Type == ARM64_RELOC_BRANCH26 || Type == ARM64_RELOC_PAGE21;
  return {Offset, 0, IsPCRel, 2, true, Type};
}

TEST(MachOARM64Relocation, AddendPairsWithBranch26) {
  std::vector<uint8_t> Data(0x3000);
  writeInstruction(Data, 0x40, 0x94000000u);
  const uint64_t Target = SectionVA + 0x180;
  const std::vector<RawRelocation> Relocations = {
      addendRelocation(0x40, 12),
      arm64InstructionRelocation(0x40, ARM64_RELOC_BRANCH26)};

  auto Patched = applyRelocations(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                  Relocations, {Target});
  ASSERT_FALSE(Patched.empty());
  const uint32_t Encoded =
      static_cast<uint32_t>((Target + 12 - (SectionVA + 0x40)) >> 2) &
      0x03ffffffu;
  EXPECT_EQ(readInstruction(Patched, 0x40), 0x94000000u | Encoded);
}

TEST(MachOARM64Relocation, AddendPairsWithPage21) {
  std::vector<uint8_t> Data(0x6000);
  writeInstruction(Data, 0x100, 0x90000008u);
  const uint64_t Target = SectionVA + 0x2100;
  const std::vector<RawRelocation> Relocations = {
      addendRelocation(0x100, 0x1000),
      arm64InstructionRelocation(0x100, ARM64_RELOC_PAGE21)};

  auto Patched = applyRelocations(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                  Relocations, {Target});
  ASSERT_FALSE(Patched.empty());
  const uint64_t PageDelta =
      ((Target + 0x1000) & ~0xfffULL) - ((SectionVA + 0x100) & ~0xfffULL);
  const uint32_t Expected = 0x90000008u | (((PageDelta >> 12) & 3u) << 29) |
                            (((PageDelta >> 14) & 0x7ffffu) << 5);
  EXPECT_EQ(readInstruction(Patched, 0x100), Expected);
}

TEST(MachOARM64Relocation, AddendPairsWithPageOff12) {
  std::vector<uint8_t> Data(0x3000);
  writeInstruction(Data, 0x80, 0x91000021u);
  const uint64_t Target = SectionVA + 0x120;
  const std::vector<RawRelocation> Relocations = {
      addendRelocation(0x80, 0x28),
      arm64InstructionRelocation(0x80, ARM64_RELOC_PAGEOFF12)};

  auto Patched = applyRelocations(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                  Relocations, {Target});
  ASSERT_FALSE(Patched.empty());
  EXPECT_EQ(readInstruction(Patched, 0x80), 0x91000021u | (0x148u << 10));
}

TEST(MachOARM64Relocation,
     AddressMaterializationDoesNotAuthenticateCodeOwnerOnePast) {
  for (const bool OnePast : {false, true}) {
    SCOPED_TRACE(OnePast ? "one-past" : "interior");
    std::vector<uint8_t> Data(0x200);
    writeInstruction(Data, 0x20, 0x91000000u);
    const uint64_t Target = SectionVA + (OnePast ? Data.size() : 0x100);
    const std::vector<RawRelocation> Relocations = {
        arm64InstructionRelocation(0x20, ARM64_RELOC_PAGEOFF12)};
    auto Bytes = makeObject(CPU_TYPE_ARM64, Data, Relocations, {Target});
    auto Obj = parseObject(Bytes);
    ASSERT_NE(Obj, nullptr);
    BinaryImage Image = makeImage(Arch::AArch64, Data);
    if (llvm::Error Err =
            neverd::macho_loader::applyObjectRelocations(*Obj, Image)) {
      ADD_FAILURE() << llvm::toString(std::move(Err));
      continue;
    }
    EXPECT_EQ(Image.CodeRefTargets.count(Target), OnePast ? 0u : 1u);
  }
}

struct PageOffCase {
  uint32_t Instruction;
};

class MachOARM64PageOffRelocation
    : public ::testing::TestWithParam<PageOffCase> {};

TEST_P(MachOARM64PageOffRelocation, RejectsNonzeroEmbeddedImmediate) {
  const PageOffCase Case = GetParam();
  std::vector<uint8_t> Data(0x3000);
  const uint32_t EmbeddedImmediate = 3;
  writeInstruction(Data, 0x20, Case.Instruction | (EmbeddedImmediate << 10));
  const uint64_t Target = SectionVA + 0x120;
  const std::vector<RawRelocation> Relocations = {
      arm64InstructionRelocation(0x20, ARM64_RELOC_PAGEOFF12)};

  EXPECT_TRUE(relocationApplicationFails(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                         Relocations, {Target}));
}

INSTANTIATE_TEST_SUITE_P(AccessSizes, MachOARM64PageOffRelocation,
                         ::testing::Values(PageOffCase{0x39400000u},
                                           PageOffCase{0x79400000u},
                                           PageOffCase{0xb9400000u},
                                           PageOffCase{0xf9400000u},
                                           PageOffCase{0x3dc00000u}));

TEST(MachOARM64Relocation, OrphanAddendDoesNotModifyInstruction) {
  std::vector<uint8_t> Data(0x3000);
  writeInstruction(Data, 0x20, 0x94000009u);
  const std::vector<RawRelocation> Relocations = {addendRelocation(0x20, 7)};

  EXPECT_TRUE(relocationApplicationFails(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                         Relocations, {}));
}

TEST(MachOARM64Relocation, DuplicateAddendsPoisonTheirTarget) {
  std::vector<uint8_t> Data(0x3000);
  writeInstruction(Data, 0x20, 0x90000000u);
  const std::vector<RawRelocation> Relocations = {
      addendRelocation(0x20, 4), addendRelocation(0x20, 8),
      arm64InstructionRelocation(0x20, ARM64_RELOC_PAGE21)};

  EXPECT_TRUE(relocationApplicationFails(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                         Relocations, {SectionVA + 0x2000}));
}

TEST(MachOARM64Relocation, AddendAtDifferentOffsetPoisonsItsTarget) {
  std::vector<uint8_t> Data(0x3000);
  writeInstruction(Data, 0x24, 0x14000000u);
  const std::vector<RawRelocation> Relocations = {
      addendRelocation(0x20, 4),
      arm64InstructionRelocation(0x24, ARM64_RELOC_BRANCH26)};

  EXPECT_TRUE(relocationApplicationFails(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                         Relocations, {SectionVA + 0x100}));
}

TEST(MachOARM64Relocation, ExplicitAddendRejectsNonzeroPageOffImmediate) {
  std::vector<uint8_t> Data(0x3000);
  writeInstruction(Data, 0x20, 0xf9400000u | (3u << 10));
  const std::vector<RawRelocation> Relocations = {
      addendRelocation(0x20, 8),
      arm64InstructionRelocation(0x20, ARM64_RELOC_PAGEOFF12)};
  EXPECT_TRUE(relocationApplicationFails(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                         Relocations, {SectionVA + 0x120}));
}

TEST(MachOARM64Relocation, InvalidInstructionMetadataFailsClosed) {
  std::vector<uint8_t> Data(0x3000);
  writeInstruction(Data, 0x20, 0x90000000u);
  RawRelocation Reloc = arm64InstructionRelocation(0x20, ARM64_RELOC_PAGE21);
  Reloc.IsPCRel = false;
  EXPECT_TRUE(relocationApplicationFails(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                         {Reloc}, {SectionVA + 0x1000}));
}

TEST(MachOARM64Relocation, UndefinedExternalReachesItsExternAddress) {
  // An undefined external has the address the loader gives it past the
  // object's sections, in writable storage another module defines; its adrp
  // takes that page, not page zero.
  std::vector<uint8_t> Data(0x3000);
  writeInstruction(Data, 0x20, 0x90000008u);
  const std::vector<SymbolSpec> Symbols = {SymbolSpec{
      0, static_cast<uint8_t>(N_UNDF) | static_cast<uint8_t>(N_EXT), 0}};
  auto Image = relocatedImage(
      Arch::AArch64, CPU_TYPE_ARM64, Data,
      {arm64InstructionRelocation(0x20, ARM64_RELOC_PAGE21)}, Symbols);
  ASSERT_TRUE(Image);
  const Symbol *Extern = Image->findSymbol("_target0");
  ASSERT_NE(Extern, nullptr);
  EXPECT_GE(Extern->Addr, SectionVA + Data.size());
  const Segment *Storage = Image->getSegmentFor(Extern->Addr);
  ASSERT_NE(Storage, nullptr);
  EXPECT_TRUE(Storage->isWritable());
  const uint64_t PageDelta = (Extern->Addr & ~uint64_t{0xfff}) -
                             ((SectionVA + 0x20) & ~uint64_t{0xfff});
  const uint32_t ImmLo = static_cast<uint32_t>(PageDelta >> 12) & 0x3u;
  const uint32_t ImmHi = static_cast<uint32_t>(PageDelta >> 14) & 0x7ffffu;
  EXPECT_EQ(readInstruction(Image->Segments.front().Data, 0x20),
            0x90000008u | (ImmLo << 29) | (ImmHi << 5));
}

TEST(MachORelocation, LocalUnsignedCompletesSubtractorPair) {
  for (auto [TargetArch, CPUType, SubtractorType, UnsignedType] :
       {std::tuple{Arch::AArch64, uint32_t(CPU_TYPE_ARM64),
                   uint32_t(ARM64_RELOC_SUBTRACTOR),
                   uint32_t(ARM64_RELOC_UNSIGNED)},
        std::tuple{Arch::X64, uint32_t(CPU_TYPE_X86_64),
                   uint32_t(X86_64_RELOC_SUBTRACTOR),
                   uint32_t(X86_64_RELOC_UNSIGNED)}}) {
    SCOPED_TRACE(TargetArch == Arch::AArch64 ? "arm64" : "x86_64");
    std::vector<uint8_t> Data(0x3000);
    constexpr uint32_t Offset = 0x80;
    constexpr uint64_t Subtrahend = SectionVA + 0x200;
    const uint64_t Minuend = SectionVA + Offset + 2;
    writeObject(Data, Offset, Minuend);
    const std::vector<RawRelocation> Relocations = {
        {Offset, 0, false, 3, true, SubtractorType},
        {Offset, 1, false, 3, false, UnsignedType}};
    const std::vector<SymbolSpec> Symbols = {{Subtrahend}};

    auto Patched = applyRelocationsWithSymbols(TargetArch, CPUType, Data,
                                               Relocations, Symbols);
    ASSERT_FALSE(Patched.empty());
    const int64_t Expected =
        static_cast<int64_t>(Minuend) - static_cast<int64_t>(Subtrahend);
    EXPECT_EQ(neverd::readLE<uint64_t>(Patched.data() + Offset),
              static_cast<uint64_t>(Expected));
  }
}

TEST(MachORelocation, LocalUnsignedAlreadyIncludesTheSectionAddress) {
  std::vector<uint8_t> Data(0x100);
  constexpr uint32_t Offset = 0x20;
  constexpr uint64_t Target = SectionVA + 0x48;
  writeObject(Data, Offset, Target);
  for (auto [A, CPU, Type] :
       {std::tuple{Arch::X64, uint32_t(CPU_TYPE_X86_64),
                   uint32_t(X86_64_RELOC_UNSIGNED)},
        std::tuple{Arch::AArch64, uint32_t(CPU_TYPE_ARM64),
                   uint32_t(ARM64_RELOC_UNSIGNED)}}) {
    SCOPED_TRACE(CPU);
    const RawRelocation Reloc{Offset, 1, false, 3, false, Type};
    const auto Patched = applyRelocations(A, CPU, Data, {Reloc}, {});
    ASSERT_FALSE(Patched.empty());
    EXPECT_EQ(neverd::readLE<uint64_t>(Patched.data() + Offset), Target);
  }
}

TEST(MachOX64Relocation, PCRelativeUsesEndOfFieldAddendAndTailSize) {
  struct Case {
    uint32_t Type;
    uint64_t Tail;
  };
  for (Case C : {Case{X86_64_RELOC_SIGNED, 0}, Case{X86_64_RELOC_BRANCH, 0},
                 Case{X86_64_RELOC_SIGNED_1, 1}, Case{X86_64_RELOC_SIGNED_2, 2},
                 Case{X86_64_RELOC_SIGNED_4, 4}}) {
    SCOPED_TRACE(C.Type);
    std::vector<uint8_t> Data(0x3000);
    constexpr uint32_t Offset = 0x40;
    constexpr int32_t Addend = 8;
    // The assembler has already biased the field by the trailing bytes.
    writeObject(Data, Offset, Addend - static_cast<int32_t>(C.Tail));
    constexpr uint64_t Target = SectionVA + 0x180;
    const RawRelocation Reloc{Offset, 0, true, 2, true, C.Type};

    auto Patched =
        applyRelocations(Arch::X64, CPU_TYPE_X86_64, Data, {Reloc}, {Target});
    ASSERT_FALSE(Patched.empty());
    const int64_t Expected =
        static_cast<int64_t>(Target + Addend) -
        static_cast<int64_t>(SectionVA + Offset + 4 + C.Tail);
    EXPECT_EQ(neverd::readLE<int32_t>(Patched.data() + Offset), Expected);
  }
}

#define MACHO_OBJECT_BINDING_VALUE(Type, Name, Value)                          \
  constexpr Type Name{Value};
#include "MachOObjectBindingFixtures.def"

struct BindingFields {
  uint64_t Auth, Plain, GOT;
  uint32_t Call, Definition;
};

constexpr RawRelocation pointerRelocation(uint32_t Offset, uint32_t Type) {
  return {.Offset = Offset,
          .Length = macho_loader::arm64e::kObjectPointerLength,
          .Type = Type};
}

constexpr auto AuthReloc = pointerRelocation(offsetof(BindingFields, Auth),
                                             ARM64_RELOC_AUTHENTICATED_POINTER);
constexpr auto PlainReloc =
    pointerRelocation(offsetof(BindingFields, Plain), ARM64_RELOC_UNSIGNED);
constexpr auto GOTReloc =
    pointerRelocation(offsetof(BindingFields, GOT), ARM64_RELOC_POINTER_TO_GOT);
constexpr RawRelocation CallReloc{.Offset = offsetof(BindingFields, Call),
                                  .IsPCRel = true,
                                  .Type = ARM64_RELOC_BRANCH26};
constexpr uint8_t UndefinedExternal = uint8_t(N_UNDF) | uint8_t(N_EXT);

llvm::Expected<BinaryImage>
loadArm64eBindings(llvm::ArrayRef<RawRelocation> Relocations,
                   const SymbolSpec &Symbol) {
  std::vector<uint8_t> Data(sizeof(BindingFields));
  writeLE<uint64_t>(Data.data() + AuthReloc.Offset, AuthWord);
  writeLE<uint32_t>(Data.data() + CallReloc.Offset, BranchAndLink);
  auto Bytes = makeObjectWithSymbols(CPU_TYPE_ARM64, Data, Relocations,
                                     {Symbol}, CPU_SUBTYPE_ARM64E);
  llvm::StringRef Contents(reinterpret_cast<const char *>(Bytes.data()),
                           Bytes.size());
  return MachOLoader().loadBuffer(llvm::MemoryBufferRef(Contents, {}));
}

TEST(MachOARM64Relocation, WeakAuthenticatedImportRetainsUnresolvedRecipe) {
  for (bool WithGOT : {false, true}) {
    SCOPED_TRACE(WithGOT);
    std::vector<RawRelocation> Relocations{AuthReloc};
    if (WithGOT)
      Relocations.push_back(GOTReloc);
    auto Image = loadArm64eBindings(
        Relocations, {0, UndefinedExternal, NO_SECT, N_WEAK_REF});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_EQ(Image->MachOAuthenticatedPointers.size(), 1u);
    const auto &Auth = Image->MachOAuthenticatedPointers.at(SectionVA);
    EXPECT_TRUE(Auth.WeakImport);
    EXPECT_EQ(Auth.Symbol, TargetName);
    EXPECT_EQ(Auth.Target, InvalidVA);
    EXPECT_FALSE(Auth.LibraryOrdinal);
    EXPECT_TRUE(Auth.Module.empty());
    EXPECT_EQ(Auth.Addend, AuthAddend);
    EXPECT_EQ(Auth.Key, AuthKeyDA);
    EXPECT_EQ(Auth.Diversity, AuthDiversity);
    EXPECT_TRUE(Auth.AddressDiversity);
    EXPECT_EQ(Auth.EncodedValue, AuthWord);
    const auto *Bytes = Image->readVA(SectionVA, sizeof(AuthWord));
    ASSERT_NE(Bytes, nullptr);
    EXPECT_EQ(readLE<uint64_t>(Bytes), AuthWord);
    EXPECT_FALSE(macho_loader::readMetadataPointerTarget(*Image, SectionVA));
    EXPECT_FALSE(Image->CodePtrRelocSlots.count(SectionVA));
    EXPECT_FALSE(Image->DataPtrRelocSlots.count(SectionVA));
  }
}

TEST(MachOARM64Relocation, DirectPointersAndGOTUseDistinctTargets) {
  constexpr va_t Target = SectionVA + offsetof(BindingFields, Definition);
  for (uint16_t Description : {uint16_t(0), uint16_t(N_WEAK_DEF)}) {
    SCOPED_TRACE(Description);
    SymbolSpec Symbol{Target};
    Symbol.Description = Description;
    auto Image = loadArm64eBindings(
        {GOTReloc, AuthReloc, PlainReloc, CallReloc}, Symbol);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_EQ(Image->MachOAuthenticatedPointers.size(), 1u);
    const auto &Auth = Image->MachOAuthenticatedPointers.at(SectionVA);
    EXPECT_FALSE(Auth.WeakImport);
    EXPECT_EQ(Auth.Target, Target + AuthAddend);
    EXPECT_EQ(macho_loader::readMetadataPointerTarget(*Image, SectionVA),
              Target + AuthAddend);
    const auto *Fields = Image->readVA(SectionVA, sizeof(BindingFields));
    ASSERT_NE(Fields, nullptr);
    EXPECT_EQ(readLE<uint64_t>(Fields + PlainReloc.Offset), Target);
    constexpr uint32_t CallWords =
        (Target - (SectionVA + CallReloc.Offset)) / sizeof(uint32_t);
    EXPECT_EQ(readLE<uint32_t>(Fields + CallReloc.Offset),
              BranchAndLink | CallWords);
    const va_t Cell = readLE<uint64_t>(Fields + GOTReloc.Offset);
    EXPECT_NE(Cell, Target);
    const auto *Contents = Image->readVA(Cell, sizeof(Target));
    ASSERT_NE(Contents, nullptr);
    EXPECT_EQ(readLE<uint64_t>(Contents), Target);
  }
}

TEST(MachOARM64Relocation, ReferenceToWeakDefinitionRemainsAStrongImport) {
  // Darwin uses the N_WEAK_DEF bit as N_REF_TO_WEAK on undefined symbols.
  auto Image = loadArm64eBindings({AuthReloc},
                                  {0, UndefinedExternal, NO_SECT, N_WEAK_DEF});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->MachOAuthenticatedPointers.size(), 1u);
  const auto &Auth = Image->MachOAuthenticatedPointers.at(SectionVA);
  const auto *Extern = Image->findSymbol(TargetName);
  ASSERT_NE(Extern, nullptr);
  EXPECT_FALSE(Auth.WeakImport);
  EXPECT_EQ(Auth.Target, Extern->Addr + AuthAddend);
}

TEST(MachOX64Relocation, DirectPointerAndGOTDisplacementUseDistinctTargets) {
  constexpr va_t Target = SectionVA + offsetof(BindingFields, Definition);
  constexpr uint32_t GOTOffset = offsetof(BindingFields, GOT);
  const RawRelocation Direct = pointerRelocation(0, X86_64_RELOC_UNSIGNED);
  const RawRelocation GOT{
      .Offset = GOTOffset, .IsPCRel = true, .Type = X86_64_RELOC_GOT};
  std::vector<uint8_t> Data(sizeof(BindingFields));
  auto Image = relocatedImage(Arch::X64, CPU_TYPE_X86_64, Data, {Direct, GOT},
                              {{Target}});
  ASSERT_TRUE(Image);
  const auto &Bytes = Image->Segments.front().Data;
  EXPECT_EQ(readLE<uint64_t>(Bytes.data()), Target);
  const int32_t Displacement = readLE<int32_t>(Bytes.data() + GOTOffset);
  const va_t Cell = SectionVA + GOTOffset + sizeof(Displacement) + Displacement;
  EXPECT_NE(Cell, Target);
  const auto *Contents = Image->readVA(Cell, sizeof(Target));
  ASSERT_NE(Contents, nullptr);
  EXPECT_EQ(readLE<uint64_t>(Contents), Target);
}
} // namespace

TEST(MachOARM64Relocation, AuthenticatedPointerKeepsSigningRecipe) {
  for (unsigned Key = 0; Key < 4; ++Key)
    for (bool AddressDiversity : {false, true}) {
      std::vector<uint8_t> Data(16);
      const uint64_t Raw = (uint64_t(1) << 63) | (uint64_t(Key) << 49) |
                           (uint64_t(AddressDiversity) << 48) |
                           (uint64_t(0x1234) << 32) | uint32_t(-4);
      writeLE<uint64_t>(Data.data(), Raw);
      const RawRelocation R{0, 0,    false,
                            3, true, ARM64_RELOC_AUTHENTICATED_POINTER};
      auto Bytes = makeObject(CPU_TYPE_ARM64, Data, {R}, {SectionVA + 8});
      auto Obj = parseObject(Bytes);
      ASSERT_TRUE(Obj);
      auto Image = makeImage(Arch::AArch64, Data);
      auto Error = macho_loader::applyObjectRelocations(*Obj, Image);
      ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
      ASSERT_EQ(Image.MachOAuthenticatedPointers.size(), 1);
      const auto &Auth = Image.MachOAuthenticatedPointers.at(SectionVA);
      EXPECT_EQ(Auth.Target, SectionVA + 4);
      EXPECT_EQ(Auth.EncodedValue, Raw);
      EXPECT_EQ(macho_loader::readMetadataPointerTarget(Image, SectionVA),
                SectionVA + 4);
      EXPECT_EQ(Auth.Addend, -4);
      EXPECT_EQ(Auth.Symbol, "_target0");
      EXPECT_EQ(Auth.Key, Key);
      EXPECT_EQ(Auth.Diversity, 0x1234);
      EXPECT_EQ(Auth.AddressDiversity, AddressDiversity);
      EXPECT_EQ(readLE<uint64_t>(Image.Segments[0].Data.data()), Raw);
      EXPECT_TRUE(Image.CodePtrRelocSlots.empty());
      EXPECT_TRUE(Image.DataPtrRelocSlots.empty());
    }
}

TEST(MachOARM64Relocation, AuthenticatedPointerRejectsReservedBitsAndWidth) {
  for (uint64_t Raw : {uint64_t(0), uint64_t(3) << 62,
                       (uint64_t(1) << 63) | (uint64_t(1) << 51)}) {
    std::vector<uint8_t> Data(16);
    writeLE<uint64_t>(Data.data(), Raw);
    EXPECT_TRUE(relocationApplicationFails(
        Arch::AArch64, CPU_TYPE_ARM64, Data,
        {{0, 0, false, 3, true, ARM64_RELOC_AUTHENTICATED_POINTER}},
        {SectionVA + 8}));
  }
  std::vector<uint8_t> Data(16);
  writeLE<uint64_t>(Data.data(), uint64_t(1) << 63);
  for (const RawRelocation R :
       {RawRelocation{0, 0, false, 2, true, ARM64_RELOC_AUTHENTICATED_POINTER},
        RawRelocation{0, 0, true, 3, true, ARM64_RELOC_AUTHENTICATED_POINTER},
        RawRelocation{0, 1, false, 3, false,
                      ARM64_RELOC_AUTHENTICATED_POINTER}})
    EXPECT_TRUE(relocationApplicationFails(Arch::AArch64, CPU_TYPE_ARM64, Data,
                                           {R}, {SectionVA + 8}));
}
