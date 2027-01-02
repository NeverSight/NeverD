//===- DebugInfoDiscoveryTests.cpp - Debug symbol precedence -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Pins the order in which NeverD believes competing sources of a function
/// name, and the search that decides which debug file an image is analyzed
/// with.
///
//===----------------------------------------------------------------------===//

#include "../../lib/debug/DWARFReaderPool.h"
#include "../loader/LinuxBootFixture.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/debug/CompressedSections.h"
#include "neverd/debug/DWARFLoader.h"
#include "neverd/debug/DebugInfoDiscovery.h"
#include "neverd/debug/Limits.h"
#include "neverd/debug/MapDebugContextBase.h"
#include "neverd/debug/MapFile.h"
#include "neverd/ir/DeclaredType.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/MachO/DyldSharedCache.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/support/AppleCompression.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BinaryLoading.h"
#include "neverd/support/Parallel.h"
#include "neverd/support/StackSizeMain.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/DebugInfo/DWARF/DWARFContext.h"
#include "llvm/DebugInfo/DWARF/DWARFUnit.h"
#include "llvm/Object/ELF.h"
#include "llvm/Object/ELFTypes.h"
#include "llvm/ObjectYAML/yaml2obj.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

using namespace neverd;

TEST(DebugInfoDiscovery, SymbolStoreKeyUsesUniqueCodeViewIdentity) {
  BinaryImage Img;
  Img.Format = BinaryFormat::COFF;
  Img.DynInfo.PDBPath = "C:\\build\\Private\\NTKERNEL.PDB";
  Img.DynInfo.CodeViewPDBIdentityState = PDBIdentityState::Unique;
  PDBBuildIdentity Identity;
  Identity.Guid = {0x78, 0x56, 0x34, 0x12, 0xbc, 0x9a, 0xf0, 0xde,
                   0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0};
  Identity.Age = 0x2a;
  Img.DynInfo.CodeViewPDBIdentity = Identity;
  auto Request = pdbSymbolRequest(Img);
  ASSERT_TRUE(Request);
  EXPECT_EQ(Request->FileName, "ntkernel.pdb");
  EXPECT_EQ(Request->Key, "123456789ABCDEF0123456789ABCDEF02a");
  Identity.Kind = PDBIdentityKind::NB10;
  Identity.Signature = 0x1234abcd;
  Img.DynInfo.CodeViewPDBIdentity = Identity;
  Request = pdbSymbolRequest(Img);
  ASSERT_TRUE(Request);
  EXPECT_EQ(Request->Key, "1234ABCD2a");
  Img.Format = BinaryFormat::ELF;
  EXPECT_FALSE(pdbSymbolRequest(Img));
}

TEST(DebugInfoDiscovery, MissingAmbiguousOrUnsafePdbCannotRequestSymbols) {
  BinaryImage Img;
  Img.Format = BinaryFormat::COFF;
  Img.DynInfo.PDBPath = "kernel.pdb";
  EXPECT_FALSE(pdbSymbolRequest(Img));
  PDBBuildIdentity Identity;
  Identity.Guid[0] = 1;
  Identity.Age = 1;
  Img.DynInfo.CodeViewPDBIdentity = Identity;
  Img.DynInfo.CodeViewPDBIdentityState = PDBIdentityState::Ambiguous;
  EXPECT_FALSE(pdbSymbolRequest(Img));
  Img.DynInfo.CodeViewPDBIdentityState = PDBIdentityState::Unique;
  for (const auto *Path : {"", ".pdb", "kernel.dll", "bad:stream.pdb",
                           "bad?query.pdb", "bad\nname.pdb"}) {
    Img.DynInfo.PDBPath = Path;
    EXPECT_FALSE(pdbSymbolRequest(Img)) << Path;
  }
  Img.DynInfo.PDBPath = "kernel.pdb";
  Img.DynInfo.CodeViewPDBIdentity->Age = 0;
  EXPECT_FALSE(pdbSymbolRequest(Img));
}

namespace {

/// A DebugContext holding exactly the functions a test hands it, so the
/// precedence rules can be exercised without a real DWARF/PDB/MAP file.
class FakeDebugContext : public DebugContext {
public:
  explicit FakeDebugContext(std::vector<FunctionSym> Funcs,
                            std::vector<DataObjectSym> Objects = {},
                            bool AuthenticatedObjects = false)
      : Functions(std::move(Funcs)), Objects(std::move(Objects)),
        AuthenticatedObjects(AuthenticatedObjects) {}

  std::optional<FunctionSym> resolveFunction(va_t Addr) const override {
    for (const FunctionSym &FS : Functions)
      if (FS.Addr == Addr)
        return FS;
    return std::nullopt;
  }
  std::optional<VariableSym> resolveVariable(va_t, int64_t) const override {
    return std::nullopt;
  }
  std::optional<TypeSym> resolveType(uint64_t) const override {
    return std::nullopt;
  }
  std::optional<SourceLoc> sourceLocation(va_t) const override {
    return std::nullopt;
  }
  std::vector<FunctionSym> allFunctions() const override { return Functions; }
  std::vector<DataObjectSym> allDataObjects() const override { return Objects; }
  bool hasAuthenticatedObjectExtents() const override {
    return AuthenticatedObjects;
  }
  bool hasInfo() const override {
    return !Functions.empty() || !Objects.empty();
  }

private:
  std::vector<FunctionSym> Functions;
  std::vector<DataObjectSym> Objects;
  bool AuthenticatedObjects = false;
};

FunctionSym makeDebugFunc(va_t Addr, llvm::StringRef Name, uint64_t Size = 0) {
  FunctionSym FS;
  FS.Addr = Addr;
  FS.Name = Name.str();
  FS.Size = Size;
  return FS;
}

Symbol makeNamedFunc(va_t Addr, llvm::StringRef Name, uint64_t Size = 0) {
  Symbol S;
  S.Addr = Addr;
  S.Name = Name.str();
  S.Size = Size;
  S.IsFunc = true;
  return S;
}

const Symbol *findFunc(const BinaryImage &Img, va_t Addr) {
  for (const Symbol &S : Img.Symbols)
    if (S.IsFunc && S.Addr == Addr)
      return &S;
  return nullptr;
}

/// A scratch directory that removes itself, so a discovery test can lay out
/// the companion files an image is expected to be found next to.
class ScratchDir {
public:
  ScratchDir() {
    llvm::SmallString<128> Path;
    llvm::sys::fs::createUniqueDirectory("neverd-debug-discovery", Path);
    Root = std::filesystem::path(Path.str().str());
  }
  ~ScratchDir() {
    std::error_code EC;
    std::filesystem::remove_all(Root, EC);
  }

  std::filesystem::path write(llvm::StringRef Name, llvm::StringRef Content) {
    std::filesystem::path P = Root / Name.str();
    std::ofstream OS(P);
    OS << Content.str();
    return P;
  }

  std::filesystem::path writeBytes(llvm::StringRef Name,
                                   llvm::ArrayRef<uint8_t> Bytes) {
    std::filesystem::path P = Root / Name.str();
    std::ofstream OS(P, std::ios::binary);
    OS.write(reinterpret_cast<const char *>(Bytes.data()),
             static_cast<std::streamsize>(Bytes.size()));
    return P;
  }

  std::filesystem::path path(llvm::StringRef Name) const {
    return Root / Name.str();
  }

private:
  std::filesystem::path Root;
};

/// A link.exe /MAP naming two functions in a PE whose image base is
/// 0x140000000.
constexpr llvm::StringLiteral kMSVCMap =
    " probe\n"
    "\n"
    " Preferred load address is 0000000140000000\n"
    "\n"
    " Start         Length     Name                   Class\n"
    " 0001:00000000 00001000H .text                   CODE\n"
    " 0002:00000000 00001000H .data                   DATA\n"
    "\n"
    "  Address         Publics by Value        Rva+Base       Lib:Object\n"
    "\n"
    " 0001:00001000       parse_header            0000140001000 f   probe.obj\n"
    " 0001:00001040       emit_record             0000140001040 f   probe.obj\n"
    " 0002:00000000       ProbeSink               0000140002000     probe.obj\n"
    "\n"
    " entry point at        0001:00001000\n";

/// An lld-link /lldmap whose object file sits in a dot-prefixed build
/// directory, with one symbol in code and one in read-only data.
constexpr llvm::StringLiteral kCOFFLLDMap =
    "Address  Size     Align Out     In      Symbol\n"
    "00001000 00000080  4096 .text\n"
    "00001000 00000080    16         .build/probe.obj:(.text)\n"
    "00001000 00000000     0                 parse_header\n"
    "00001040 00000000     0                 emit_record\n"
    "00002000 00000200  4096 .rdata\n"
    "00002000 00000008     1         .build/probe.obj:(.rdata)\n"
    "00002000 00000000     0                 lookup_table\n";

constexpr llvm::StringLiteral kELFLLDMap =
    "VMA LMA Size Align Out In Symbol\n"
    "00001000 00001000 00000080 16 .text\n"
    "00001000 00001000 00000080 16 .build/probe.o:(.text)\n"
    "00001000 00001000 00000020 1 parse_header\n"
    "00001040 00001040 00000020 1 emit_record\n"
    "00002000 00002000 00000200 16 .rodata\n"
    "00002000 00002000 00000008 1 .build/probe.o:(.rodata)\n"
    "00002000 00002000 00000008 1 lookup_table\n";

BinaryImage makePEImage() {
  BinaryImage Img;
  Img.Format = BinaryFormat::COFF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Base = 0x140000000;
  return Img;
}

std::filesystem::path safetyFixture(llvm::StringRef Name) {
  return std::filesystem::path(__FILE__).parent_path().parent_path() /
         "safety" / "fixtures" / "binaries" / Name.str();
}

/// The separate-debug-file fixtures beside this test.
std::filesystem::path companionFixture(llvm::StringRef Name) {
  return std::filesystem::path(__FILE__).parent_path() / "fixtures" /
         Name.str();
}

std::vector<uint8_t> makeELFObjectExtentFixture() {
  using ELFT = llvm::object::ELF64LE;
  using Elf_Ehdr = ELFT::Ehdr;
  using Elf_Shdr = ELFT::Shdr;
  using Elf_Sym = ELFT::Sym;
  using namespace llvm::ELF;

  std::string SectionNames(1, '\0');
  const auto appendName = [](std::string &Table, llvm::StringRef Name) {
    const uint32_t Offset = static_cast<uint32_t>(Table.size());
    Table.append(Name.data(), Name.size());
    Table.push_back('\0');
    return Offset;
  };
  const uint32_t DataName = appendName(SectionNames, ".data");
  const uint32_t StrtabName = appendName(SectionNames, ".strtab");
  const uint32_t SymtabName = appendName(SectionNames, ".symtab");
  const uint32_t ShstrtabName = appendName(SectionNames, ".shstrtab");

  std::string SymbolNames(1, '\0');
  const uint32_t ObjectName = appendName(SymbolNames, "object");
  const uint32_t NotypeName = appendName(SymbolNames, "notype");
  const uint32_t ZeroName = appendName(SymbolNames, "zero");
  const uint32_t OutsideName = appendName(SymbolNames, "outside");

  constexpr size_t SectionCount = 5;
  constexpr size_t SymbolCount = 5;
  constexpr size_t DataSection = 1;
  constexpr size_t StringTableSection = 2;
  constexpr size_t SymbolTableSection = 3;
  constexpr size_t SectionNameTableSection = 4;
  constexpr size_t DataSize = 16;

  const size_t DataOffset = llvm::alignTo(sizeof(Elf_Ehdr), 8);
  const size_t StringTableOffset = DataOffset + DataSize;
  const size_t SymbolTableOffset =
      llvm::alignTo(StringTableOffset + SymbolNames.size(), alignof(Elf_Sym));
  const size_t SectionNameTableOffset =
      SymbolTableOffset + SymbolCount * sizeof(Elf_Sym);
  const size_t SectionTableOffset = llvm::alignTo(
      SectionNameTableOffset + SectionNames.size(), alignof(Elf_Shdr));
  std::vector<uint8_t> Bytes(
      SectionTableOffset + SectionCount * sizeof(Elf_Shdr), 0);

  Elf_Ehdr Header{};
  std::memcpy(Header.e_ident, ElfMagic, sizeof(ElfMagic) - 1);
  Header.e_ident[EI_CLASS] = ELFCLASS64;
  Header.e_ident[EI_DATA] = ELFDATA2LSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_REL;
  Header.e_machine = EM_X86_64;
  Header.e_version = EV_CURRENT;
  Header.e_ehsize = sizeof(Elf_Ehdr);
  Header.e_shoff = SectionTableOffset;
  Header.e_shentsize = sizeof(Elf_Shdr);
  Header.e_shnum = SectionCount;
  Header.e_shstrndx = SectionNameTableSection;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::memcpy(Bytes.data() + StringTableOffset, SymbolNames.data(),
              SymbolNames.size());
  std::memcpy(Bytes.data() + SectionNameTableOffset, SectionNames.data(),
              SectionNames.size());

  std::array<Elf_Sym, SymbolCount> Symbols{};
  Symbols[1].st_name = ObjectName;
  Symbols[1].setBindingAndType(STB_GLOBAL, STT_OBJECT);
  Symbols[1].st_shndx = DataSection;
  Symbols[1].st_size = 8;
  Symbols[2].st_name = NotypeName;
  Symbols[2].setBindingAndType(STB_GLOBAL, STT_NOTYPE);
  Symbols[2].st_shndx = DataSection;
  Symbols[2].st_value = 8;
  Symbols[2].st_size = 4;
  Symbols[3].st_name = ZeroName;
  Symbols[3].setBindingAndType(STB_GLOBAL, STT_OBJECT);
  Symbols[3].st_shndx = DataSection;
  Symbols[3].st_value = 8;
  Symbols[4].st_name = OutsideName;
  Symbols[4].setBindingAndType(STB_GLOBAL, STT_OBJECT);
  Symbols[4].st_shndx = DataSection;
  Symbols[4].st_value = 12;
  Symbols[4].st_size = 8;
  std::memcpy(Bytes.data() + SymbolTableOffset, Symbols.data(),
              sizeof(Symbols));

  std::array<Elf_Shdr, SectionCount> Sections{};
  Sections[DataSection].sh_name = DataName;
  Sections[DataSection].sh_type = SHT_PROGBITS;
  Sections[DataSection].sh_flags = SHF_ALLOC | SHF_WRITE;
  Sections[DataSection].sh_offset = DataOffset;
  Sections[DataSection].sh_size = DataSize;
  Sections[DataSection].sh_addralign = 8;
  Sections[StringTableSection].sh_name = StrtabName;
  Sections[StringTableSection].sh_type = SHT_STRTAB;
  Sections[StringTableSection].sh_offset = StringTableOffset;
  Sections[StringTableSection].sh_size = SymbolNames.size();
  Sections[StringTableSection].sh_addralign = 1;
  Sections[SymbolTableSection].sh_name = SymtabName;
  Sections[SymbolTableSection].sh_type = SHT_SYMTAB;
  Sections[SymbolTableSection].sh_offset = SymbolTableOffset;
  Sections[SymbolTableSection].sh_size = sizeof(Symbols);
  Sections[SymbolTableSection].sh_link = StringTableSection;
  Sections[SymbolTableSection].sh_info = 1;
  Sections[SymbolTableSection].sh_addralign = alignof(Elf_Sym);
  Sections[SymbolTableSection].sh_entsize = sizeof(Elf_Sym);
  Sections[SectionNameTableSection].sh_name = ShstrtabName;
  Sections[SectionNameTableSection].sh_type = SHT_STRTAB;
  Sections[SectionNameTableSection].sh_offset = SectionNameTableOffset;
  Sections[SectionNameTableSection].sh_size = SectionNames.size();
  Sections[SectionNameTableSection].sh_addralign = 1;
  std::memcpy(Bytes.data() + SectionTableOffset, Sections.data(),
              sizeof(Sections));
  return Bytes;
}

enum class DWARFReturnFixtureKind {
  PointerSizeAbsent,
  PointerSizeExplicit,
  PointerSizeZero,
  PointerSizeMalformed,
  PointerSizeOverflow,
  PointerSizeDuplicate,
  PointerTrailingTruncatedAttribute,
  DuplicateType,
  DuplicateSpecification,
  DuplicateAbstractOrigin,
  DuplicateBaseEncoding,
  DuplicateWrapperType,
  RecordReference,
  RecordRvalueReference,
};

void appendULEB(std::vector<uint8_t> &Bytes, uint64_t Value) {
  do {
    uint8_t Byte = static_cast<uint8_t>(Value & 0x7f);
    Value >>= 7;
    if (Value != 0)
      Byte |= 0x80;
    Bytes.push_back(Byte);
  } while (Value != 0);
}

void appendU16LE(std::vector<uint8_t> &Bytes, uint16_t Value) {
  Bytes.push_back(static_cast<uint8_t>(Value));
  Bytes.push_back(static_cast<uint8_t>(Value >> 8));
}

void appendU32LE(std::vector<uint8_t> &Bytes, uint32_t Value) {
  for (unsigned Shift = 0; Shift != 32; Shift += 8)
    Bytes.push_back(static_cast<uint8_t>(Value >> Shift));
}

void appendU64LE(std::vector<uint8_t> &Bytes, uint64_t Value) {
  for (unsigned Shift = 0; Shift != 64; Shift += 8)
    Bytes.push_back(static_cast<uint8_t>(Value >> Shift));
}

void patchU32LE(std::vector<uint8_t> &Bytes, size_t Offset, uint32_t Value) {
  ASSERT_LE(Offset + sizeof(Value), Bytes.size());
  for (unsigned Shift = 0; Shift != 32; Shift += 8)
    Bytes[Offset + Shift / 8] = static_cast<uint8_t>(Value >> Shift);
}

void appendAttributeSpec(std::vector<uint8_t> &Abbrev,
                         llvm::dwarf::Attribute Attribute,
                         llvm::dwarf::Form Form) {
  appendULEB(Abbrev, Attribute);
  appendULEB(Abbrev, Form);
}

std::vector<uint8_t> makeELFWithDWARF(const std::vector<uint8_t> &Abbrev,
                                      const std::vector<uint8_t> &Info);

std::vector<uint8_t> makeELFDWARFComplexFixture(llvm::StringRef Name,
                                                unsigned Bytes, bool CFamily) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev, Info;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[Attr, Form] : Attributes)
          appendAttributeSpec(Abbrev, Attr, Form);
        appendULEB(Abbrev, 0);
        appendULEB(Abbrev, 0);
      };
  declare(1, DW_TAG_compile_unit, true, {{DW_AT_language, DW_FORM_data2}});
  declare(2, DW_TAG_base_type, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_byte_size, DW_FORM_data1},
           {DW_AT_encoding, DW_FORM_data1}});
  declare(3, DW_TAG_subprogram, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_low_pc, DW_FORM_addr},
           {DW_AT_high_pc, DW_FORM_data4},
           {DW_AT_type, DW_FORM_ref4}});
  appendULEB(Abbrev, 0);
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(8);
  appendULEB(Info, 1);
  appendU16LE(Info, CFamily ? DW_LANG_C99 : DW_LANG_Rust);
  const auto Base = static_cast<uint32_t>(Info.size());
  appendULEB(Info, 2);
  Info.insert(Info.end(), Name.begin(), Name.end());
  Info.push_back(0);
  Info.push_back(Bytes);
  Info.push_back(DW_ATE_complex_float);
  appendULEB(Info, 3);
  constexpr llvm::StringLiteral Function = "complex_result";
  Info.insert(Info.end(), Function.begin(), Function.end());
  Info.push_back(0);
  appendU64LE(Info, 0x1000);
  appendU32LE(Info, 0x10);
  appendU32LE(Info, Base);
  Info.push_back(0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));
  return makeELFWithDWARF(Abbrev, Info);
}

/// A function returning a callback with a scalar argument. The callback's
/// signature has no object size; only its containing pointer has one.
std::vector<uint8_t> makeELFDWARFCallbackFixture(
    unsigned PointerBytes, bool Variadic = false, bool MissingParameter = false,
    std::optional<uint8_t> Convention = {}, bool Vector = false) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[Attr, Form] : Attributes)
          appendAttributeSpec(Abbrev, Attr, Form);
        appendULEB(Abbrev, 0);
        appendULEB(Abbrev, 0);
      };
  declare(1, DW_TAG_compile_unit, true, {});
  declare(2, DW_TAG_base_type, false,
          {{DW_AT_byte_size, DW_FORM_data1}, {DW_AT_encoding, DW_FORM_data1}});
  if (Convention)
    declare(3, DW_TAG_subroutine_type, true,
            {{DW_AT_type, DW_FORM_ref4},
             {DW_AT_calling_convention, DW_FORM_data1}});
  else
    declare(3, DW_TAG_subroutine_type, true, {{DW_AT_type, DW_FORM_ref4}});
  if (MissingParameter)
    declare(4, DW_TAG_formal_parameter, false, {});
  else
    declare(4, DW_TAG_formal_parameter, false, {{DW_AT_type, DW_FORM_ref4}});
  declare(5, DW_TAG_pointer_type, false,
          {{DW_AT_byte_size, DW_FORM_data1}, {DW_AT_type, DW_FORM_ref4}});
  declare(6, DW_TAG_subprogram, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_low_pc, DW_FORM_addr},
           {DW_AT_high_pc, DW_FORM_data4},
           {DW_AT_type, DW_FORM_ref4}});
  declare(7, DW_TAG_unspecified_parameters, false, {});
  declare(
      8, DW_TAG_array_type, true,
      {{DW_AT_type, DW_FORM_ref4}, {DW_AT_GNU_vector, DW_FORM_flag_present}});
  declare(9, DW_TAG_subrange_type, false, {{DW_AT_count, DW_FORM_data1}});
  appendULEB(Abbrev, 0);

  std::vector<uint8_t> Info;
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(8);
  appendULEB(Info, 1);
  const auto here = [&] { return static_cast<uint32_t>(Info.size()); };
  const uint32_t Integer = here();
  appendULEB(Info, 2);
  Info.push_back(4);
  Info.push_back(DW_ATE_signed);
  const uint32_t Floating = here();
  appendULEB(Info, 2);
  Info.push_back(4);
  Info.push_back(DW_ATE_float);
  const uint32_t VectorType = here();
  appendULEB(Info, 8);
  appendU32LE(Info, Floating);
  appendULEB(Info, 9);
  Info.push_back(4);
  Info.push_back(0);
  const uint32_t Signature = here();
  appendULEB(Info, 3);
  appendU32LE(Info, Vector ? VectorType : Integer);
  if (Convention)
    Info.push_back(*Convention);
  appendULEB(Info, 4);
  if (!MissingParameter)
    appendU32LE(Info, Vector ? VectorType : Floating);
  if (Variadic)
    appendULEB(Info, 7);
  Info.push_back(0);
  const uint32_t Pointer = here();
  appendULEB(Info, 5);
  Info.push_back(PointerBytes);
  appendU32LE(Info, Signature);
  appendULEB(Info, 6);
  constexpr llvm::StringLiteral Name = "get_callback";
  Info.insert(Info.end(), Name.begin(), Name.end());
  Info.push_back(0);
  appendU64LE(Info, 0x1000);
  appendU32LE(Info, 0x10);
  appendU32LE(Info, Pointer);
  Info.push_back(0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));
  return makeELFWithDWARF(Abbrev, Info);
}

/// A function returning a callback whose return and first parameter are
/// vectors of two eight-byte lanes the source declares long long, by GCC's
/// name for the signed one and Clang's for the unsigned one, and whose second
/// parameter is a long.
std::vector<uint8_t> makeELFDWARFLongLongFixture() {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[Attr, Form] : Attributes)
          appendAttributeSpec(Abbrev, Attr, Form);
        appendULEB(Abbrev, 0);
        appendULEB(Abbrev, 0);
      };
  declare(1, DW_TAG_compile_unit, true, {});
  declare(2, DW_TAG_base_type, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_byte_size, DW_FORM_data1},
           {DW_AT_encoding, DW_FORM_data1}});
  declare(3, DW_TAG_subroutine_type, true, {{DW_AT_type, DW_FORM_ref4}});
  declare(4, DW_TAG_formal_parameter, false, {{DW_AT_type, DW_FORM_ref4}});
  declare(5, DW_TAG_pointer_type, false,
          {{DW_AT_byte_size, DW_FORM_data1}, {DW_AT_type, DW_FORM_ref4}});
  declare(6, DW_TAG_subprogram, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_low_pc, DW_FORM_addr},
           {DW_AT_high_pc, DW_FORM_data4},
           {DW_AT_type, DW_FORM_ref4}});
  declare(
      7, DW_TAG_array_type, true,
      {{DW_AT_type, DW_FORM_ref4}, {DW_AT_GNU_vector, DW_FORM_flag_present}});
  declare(8, DW_TAG_subrange_type, false, {{DW_AT_count, DW_FORM_data1}});
  appendULEB(Abbrev, 0);

  std::vector<uint8_t> Info;
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(8);
  appendULEB(Info, 1);
  const auto here = [&] { return static_cast<uint32_t>(Info.size()); };
  const auto base = [&](llvm::StringRef Name, uint8_t Encoding) {
    const uint32_t Offset = here();
    appendULEB(Info, 2);
    Info.insert(Info.end(), Name.begin(), Name.end());
    Info.push_back(0);
    Info.push_back(8);
    Info.push_back(Encoding);
    return Offset;
  };
  const uint32_t Signed = base("long long int", DW_ATE_signed);
  const uint32_t Unsigned = base("unsigned long long", DW_ATE_unsigned);
  const uint32_t Long = base("long int", DW_ATE_signed);
  const auto vector = [&](uint32_t Lane) {
    const uint32_t Offset = here();
    appendULEB(Info, 7);
    appendU32LE(Info, Lane);
    appendULEB(Info, 8);
    Info.push_back(2);
    Info.push_back(0);
    return Offset;
  };
  const uint32_t SignedVector = vector(Signed);
  const uint32_t UnsignedVector = vector(Unsigned);
  const uint32_t Signature = here();
  appendULEB(Info, 3);
  appendU32LE(Info, UnsignedVector);
  appendULEB(Info, 4);
  appendU32LE(Info, SignedVector);
  appendULEB(Info, 4);
  appendU32LE(Info, Long);
  Info.push_back(0);
  const uint32_t Pointer = here();
  appendULEB(Info, 5);
  Info.push_back(8);
  appendU32LE(Info, Signature);
  appendULEB(Info, 6);
  constexpr llvm::StringLiteral Name = "get_callback";
  Info.insert(Info.end(), Name.begin(), Name.end());
  Info.push_back(0);
  appendU64LE(Info, 0x1000);
  appendU32LE(Info, 0x10);
  appendU32LE(Info, Pointer);
  Info.push_back(0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));
  return makeELFWithDWARF(Abbrev, Info);
}

std::vector<uint8_t> makeELFDWARFReturnFixture(DWARFReturnFixtureKind Kind,
                                               unsigned CompileUnits = 1) {
  using namespace llvm::dwarf;

  const bool DuplicateType = Kind == DWARFReturnFixtureKind::DuplicateType;
  const bool DuplicateSpecification =
      Kind == DWARFReturnFixtureKind::DuplicateSpecification;
  const bool DuplicateOrigin =
      Kind == DWARFReturnFixtureKind::DuplicateAbstractOrigin;
  const bool UsesDeclaration = DuplicateSpecification || DuplicateOrigin;
  const bool BaseType = Kind == DWARFReturnFixtureKind::DuplicateBaseEncoding;
  const bool WrapperType = Kind == DWARFReturnFixtureKind::DuplicateWrapperType;
  const bool RecordReference =
      Kind == DWARFReturnFixtureKind::RecordReference ||
      Kind == DWARFReturnFixtureKind::RecordRvalueReference;

  std::vector<uint8_t> Abbrev;
  appendULEB(Abbrev, 1);
  appendULEB(Abbrev, DW_TAG_compile_unit);
  Abbrev.push_back(DW_CHILDREN_yes);
  appendULEB(Abbrev, 0);
  appendULEB(Abbrev, 0);

  appendULEB(Abbrev, 2);
  appendULEB(Abbrev, DW_TAG_subprogram);
  Abbrev.push_back(DW_CHILDREN_no);
  appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
  appendAttributeSpec(Abbrev, DW_AT_low_pc, DW_FORM_addr);
  appendAttributeSpec(Abbrev, DW_AT_high_pc, DW_FORM_data4);
  if (DuplicateSpecification) {
    appendAttributeSpec(Abbrev, DW_AT_specification, DW_FORM_ref4);
    appendAttributeSpec(Abbrev, DW_AT_specification, DW_FORM_ref4);
  } else if (DuplicateOrigin) {
    appendAttributeSpec(Abbrev, DW_AT_abstract_origin, DW_FORM_ref4);
    appendAttributeSpec(Abbrev, DW_AT_abstract_origin, DW_FORM_ref4);
  } else {
    appendAttributeSpec(Abbrev, DW_AT_type, DW_FORM_ref4);
    if (DuplicateType)
      appendAttributeSpec(Abbrev, DW_AT_type, DW_FORM_ref4);
  }
  appendULEB(Abbrev, 0);
  appendULEB(Abbrev, 0);

  appendULEB(Abbrev, 3);
  appendULEB(Abbrev, Kind == DWARFReturnFixtureKind::RecordReference
                         ? DW_TAG_reference_type
                     : Kind == DWARFReturnFixtureKind::RecordRvalueReference
                         ? DW_TAG_rvalue_reference_type
                     : BaseType    ? DW_TAG_base_type
                     : WrapperType ? DW_TAG_typedef
                                   : DW_TAG_pointer_type);
  Abbrev.push_back(DW_CHILDREN_no);
  if (RecordReference) {
    appendAttributeSpec(Abbrev, DW_AT_type, DW_FORM_ref4);
  } else if (BaseType) {
    appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_data1);
    appendAttributeSpec(Abbrev, DW_AT_encoding, DW_FORM_data1);
    appendAttributeSpec(Abbrev, DW_AT_encoding, DW_FORM_data1);
  } else if (WrapperType) {
    appendAttributeSpec(Abbrev, DW_AT_type, DW_FORM_ref4);
    appendAttributeSpec(Abbrev, DW_AT_type, DW_FORM_ref4);
  } else {
    switch (Kind) {
    case DWARFReturnFixtureKind::PointerSizeExplicit:
    case DWARFReturnFixtureKind::PointerSizeZero:
    case DWARFReturnFixtureKind::PointerSizeDuplicate:
      appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_data1);
      if (Kind == DWARFReturnFixtureKind::PointerSizeDuplicate)
        appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_data1);
      break;
    case DWARFReturnFixtureKind::PointerSizeMalformed:
      appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_string);
      break;
    case DWARFReturnFixtureKind::PointerSizeOverflow:
      appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_data4);
      break;
    case DWARFReturnFixtureKind::PointerTrailingTruncatedAttribute:
      appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_data1);
      appendAttributeSpec(Abbrev, DW_AT_decl_line, DW_FORM_data8);
      break;
    default:
      break;
    }
  }
  appendULEB(Abbrev, 0);
  appendULEB(Abbrev, 0);

  if (UsesDeclaration) {
    appendULEB(Abbrev, 4);
    appendULEB(Abbrev, DW_TAG_subprogram);
    Abbrev.push_back(DW_CHILDREN_no);
    appendAttributeSpec(Abbrev, DW_AT_type, DW_FORM_ref4);
    appendULEB(Abbrev, 0);
    appendULEB(Abbrev, 0);
  }
  if (WrapperType) {
    appendULEB(Abbrev, 5);
    appendULEB(Abbrev, DW_TAG_pointer_type);
    Abbrev.push_back(DW_CHILDREN_no);
    appendULEB(Abbrev, 0);
    appendULEB(Abbrev, 0);
  }
  if (RecordReference) {
    appendULEB(Abbrev, 6);
    appendULEB(Abbrev, DW_TAG_namespace);
    Abbrev.push_back(DW_CHILDREN_yes);
    appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
    appendULEB(Abbrev, 0);
    appendULEB(Abbrev, 0);
    appendULEB(Abbrev, 7);
    appendULEB(Abbrev, DW_TAG_class_type);
    Abbrev.push_back(DW_CHILDREN_no);
    appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
    appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_data1);
    appendULEB(Abbrev, 0);
    appendULEB(Abbrev, 0);
  }
  appendULEB(Abbrev, 0);

  std::vector<uint8_t> Info;
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(8);
  appendULEB(Info, 1);

  appendULEB(Info, 2);
  constexpr llvm::StringLiteral FunctionName = "return_probe";
  Info.insert(Info.end(), FunctionName.begin(), FunctionName.end());
  Info.push_back(0);
  appendU64LE(Info, 0x1000);
  appendU32LE(Info, 0x10);
  std::vector<size_t> FunctionReferenceOffsets;
  FunctionReferenceOffsets.push_back(Info.size());
  appendU32LE(Info, 0);
  if (DuplicateType || UsesDeclaration) {
    FunctionReferenceOffsets.push_back(Info.size());
    appendU32LE(Info, 0);
  }

  const uint32_t ReturnTypeOffset = static_cast<uint32_t>(Info.size());
  appendULEB(Info, 3);
  std::vector<size_t> WrapperReferenceOffsets;
  if (RecordReference) {
    const size_t ReferenceOffset = Info.size();
    appendU32LE(Info, 0);
    appendULEB(Info, 6);
    constexpr llvm::StringLiteral Namespace = "Demo";
    Info.insert(Info.end(), Namespace.begin(), Namespace.end());
    Info.push_back(0);
    patchU32LE(Info, ReferenceOffset, static_cast<uint32_t>(Info.size()));
    appendULEB(Info, 7);
    constexpr llvm::StringLiteral Record = "Widget<int>";
    Info.insert(Info.end(), Record.begin(), Record.end());
    Info.push_back(0);
    Info.push_back(16);
    Info.push_back(0);
  } else if (BaseType) {
    Info.push_back(4);
    Info.push_back(DW_ATE_unsigned);
    Info.push_back(DW_ATE_unsigned);
  } else if (WrapperType) {
    WrapperReferenceOffsets.push_back(Info.size());
    appendU32LE(Info, 0);
    WrapperReferenceOffsets.push_back(Info.size());
    appendU32LE(Info, 0);
  } else {
    switch (Kind) {
    case DWARFReturnFixtureKind::PointerSizeExplicit:
      Info.push_back(8);
      break;
    case DWARFReturnFixtureKind::PointerSizeZero:
      Info.push_back(0);
      break;
    case DWARFReturnFixtureKind::PointerSizeMalformed:
      Info.insert(Info.end(), {'b', 'a', 'd', 0});
      break;
    case DWARFReturnFixtureKind::PointerSizeOverflow:
      appendU32LE(Info, 0x10000);
      break;
    case DWARFReturnFixtureKind::PointerSizeDuplicate:
      Info.push_back(8);
      Info.push_back(8);
      break;
    case DWARFReturnFixtureKind::PointerTrailingTruncatedAttribute:
      // Keep the requested byte size readable while leaving the following
      // fixed-width form structurally truncated at the end of the CU.
      Info.push_back(8);
      break;
    default:
      break;
    }
  }

  uint32_t WrappedPointerOffset = 0;
  if (WrapperType) {
    WrappedPointerOffset = static_cast<uint32_t>(Info.size());
    appendULEB(Info, 5);
  }

  uint32_t DeclarationOffset = 0;
  size_t DeclarationTypeOffset = 0;
  if (UsesDeclaration) {
    DeclarationOffset = static_cast<uint32_t>(Info.size());
    appendULEB(Info, 4);
    DeclarationTypeOffset = Info.size();
    appendU32LE(Info, 0);
  }
  Info.push_back(0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));
  for (const size_t Offset : FunctionReferenceOffsets)
    patchU32LE(Info, Offset,
               UsesDeclaration ? DeclarationOffset : ReturnTypeOffset);
  if (UsesDeclaration)
    patchU32LE(Info, DeclarationTypeOffset, ReturnTypeOffset);
  for (const size_t Offset : WrapperReferenceOffsets)
    patchU32LE(Info, Offset, WrappedPointerOffset);

  const auto Unit = Info;
  for (unsigned I = 1; I < CompileUnits; ++I)
    Info.insert(Info.end(), Unit.begin(), Unit.end());

  std::vector<uint8_t> Bytes = makeELFWithDWARF(Abbrev, Info);
  if (CompileUnits > 1)
    Bytes.resize(std::max<size_t>(Bytes.size(), 256 * 1024), 0);
  return Bytes;
}

template <typename ELFT>
std::vector<uint8_t>
makeELFWithDWARFFor(const std::vector<uint8_t> &Abbrev,
                    const std::vector<uint8_t> &Info, uint16_t Machine,
                    const std::vector<uint8_t> &Line = {},
                    const std::vector<uint8_t> &Ranges = {}) {
  using Elf_Ehdr = typename ELFT::Ehdr;
  using Elf_Shdr = typename ELFT::Shdr;
  using namespace llvm::ELF;

  std::string SectionNames(1, '\0');
  const auto appendName = [](std::string &Table, llvm::StringRef Name) {
    const uint32_t Offset = static_cast<uint32_t>(Table.size());
    Table.append(Name.data(), Name.size());
    Table.push_back('\0');
    return Offset;
  };
  const uint32_t TextName = appendName(SectionNames, ".text");
  const uint32_t AbbrevName = appendName(SectionNames, ".debug_abbrev");
  const uint32_t InfoName = appendName(SectionNames, ".debug_info");
  const uint32_t LineName =
      Line.empty() ? 0 : appendName(SectionNames, ".debug_line");
  const uint32_t RangesName =
      Ranges.empty() ? 0 : appendName(SectionNames, ".debug_ranges");
  const uint32_t ShstrtabName = appendName(SectionNames, ".shstrtab");

  // A line table and range lists, where a fixture has them, are the sections
  // after the info, in that order.
  constexpr size_t TextSection = 1;
  constexpr size_t AbbrevSection = 2;
  constexpr size_t InfoSection = 3;
  constexpr size_t LineSection = 4;
  const size_t RangesSection = LineSection + (Line.empty() ? 0 : 1);
  const size_t SectionCount = RangesSection + (Ranges.empty() ? 0 : 1) + 1;
  const size_t SectionNameTableSection = SectionCount - 1;
  constexpr size_t TextSize = 16;
  const size_t TextOffset = llvm::alignTo(sizeof(Elf_Ehdr), 16);
  const size_t AbbrevOffset = TextOffset + TextSize;
  const size_t InfoOffset = AbbrevOffset + Abbrev.size();
  const size_t LineOffset = InfoOffset + Info.size();
  const size_t RangesOffset = LineOffset + Line.size();
  const size_t SectionNameTableOffset = RangesOffset + Ranges.size();
  const size_t SectionTableOffset = llvm::alignTo(
      SectionNameTableOffset + SectionNames.size(), alignof(Elf_Shdr));
  std::vector<uint8_t> Bytes(
      SectionTableOffset + SectionCount * sizeof(Elf_Shdr), 0);

  Elf_Ehdr Header{};
  std::memcpy(Header.e_ident, ElfMagic, sizeof(ElfMagic) - 1);
  Header.e_ident[EI_CLASS] = ELFT::Is64Bits ? ELFCLASS64 : ELFCLASS32;
  Header.e_ident[EI_DATA] =
      ELFT::Endianness == llvm::endianness::little ? ELFDATA2LSB : ELFDATA2MSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_EXEC;
  Header.e_machine = Machine;
  Header.e_version = EV_CURRENT;
  Header.e_entry = 0x1000;
  Header.e_ehsize = sizeof(Elf_Ehdr);
  Header.e_shoff = SectionTableOffset;
  Header.e_shentsize = sizeof(Elf_Shdr);
  Header.e_shnum = SectionCount;
  Header.e_shstrndx = SectionNameTableSection;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::memcpy(Bytes.data() + AbbrevOffset, Abbrev.data(), Abbrev.size());
  std::memcpy(Bytes.data() + InfoOffset, Info.data(), Info.size());
  if (!Line.empty())
    std::memcpy(Bytes.data() + LineOffset, Line.data(), Line.size());
  if (!Ranges.empty())
    std::memcpy(Bytes.data() + RangesOffset, Ranges.data(), Ranges.size());
  std::memcpy(Bytes.data() + SectionNameTableOffset, SectionNames.data(),
              SectionNames.size());

  std::vector<Elf_Shdr> Sections(SectionCount);
  Sections[TextSection].sh_name = TextName;
  Sections[TextSection].sh_type = SHT_PROGBITS;
  Sections[TextSection].sh_flags = SHF_ALLOC | SHF_EXECINSTR;
  Sections[TextSection].sh_addr = 0x1000;
  Sections[TextSection].sh_offset = TextOffset;
  Sections[TextSection].sh_size = TextSize;
  Sections[TextSection].sh_addralign = 16;
  Sections[AbbrevSection].sh_name = AbbrevName;
  Sections[AbbrevSection].sh_type = SHT_PROGBITS;
  Sections[AbbrevSection].sh_offset = AbbrevOffset;
  Sections[AbbrevSection].sh_size = Abbrev.size();
  Sections[AbbrevSection].sh_addralign = 1;
  Sections[InfoSection].sh_name = InfoName;
  Sections[InfoSection].sh_type = SHT_PROGBITS;
  Sections[InfoSection].sh_offset = InfoOffset;
  Sections[InfoSection].sh_size = Info.size();
  Sections[InfoSection].sh_addralign = 1;
  if (!Line.empty()) {
    Sections[LineSection].sh_name = LineName;
    Sections[LineSection].sh_type = SHT_PROGBITS;
    Sections[LineSection].sh_offset = LineOffset;
    Sections[LineSection].sh_size = Line.size();
    Sections[LineSection].sh_addralign = 1;
  }
  if (!Ranges.empty()) {
    Sections[RangesSection].sh_name = RangesName;
    Sections[RangesSection].sh_type = SHT_PROGBITS;
    Sections[RangesSection].sh_offset = RangesOffset;
    Sections[RangesSection].sh_size = Ranges.size();
    Sections[RangesSection].sh_addralign = 1;
  }
  Sections[SectionNameTableSection].sh_name = ShstrtabName;
  Sections[SectionNameTableSection].sh_type = SHT_STRTAB;
  Sections[SectionNameTableSection].sh_offset = SectionNameTableOffset;
  Sections[SectionNameTableSection].sh_size = SectionNames.size();
  Sections[SectionNameTableSection].sh_addralign = 1;
  std::memcpy(Bytes.data() + SectionTableOffset, Sections.data(),
              Sections.size() * sizeof(Elf_Shdr));
  return Bytes;
}

std::vector<uint8_t> makeELFWithDWARF(const std::vector<uint8_t> &Abbrev,
                                      const std::vector<uint8_t> &Info) {
  return makeELFWithDWARFFor<llvm::object::ELF64LE>(Abbrev, Info,
                                                    llvm::ELF::EM_X86_64);
}

enum class RecordValueFixture {
  Pointer,
  Double,
  NestedDouble,
  ArrayDouble,
  NestedUnion,
  MixedUnion,
  MixedUnionNoAlignment,
  MissingType,
  MissingOffset,
  MissingEncoding,
  MissingArrayBound,
  Packed,
  WrongPointerWidth,
  OversizedRecord,
  OversizedScalar,
  RecursiveValue,
  DuplicateSize,
  DuplicateOffset
};

std::vector<uint8_t> makeMIPSDWARFRecordValue(unsigned PointerBytes,
                                              bool Little,
                                              RecordValueFixture Kind) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev, Info;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[Attr, Form] : Attributes)
          appendAttributeSpec(Abbrev, Attr, Form);
        Abbrev.insert(Abbrev.end(), {0, 0});
      };
  declare(1, DW_TAG_compile_unit, true, {{DW_AT_language, DW_FORM_data2}});
  declare(2, DW_TAG_base_type, false,
          {{DW_AT_byte_size, DW_FORM_data4}, {DW_AT_encoding, DW_FORM_data1}});
  declare(3, DW_TAG_pointer_type, false, {{DW_AT_byte_size, DW_FORM_data1}});
  declare(4, DW_TAG_structure_type, true, {{DW_AT_byte_size, DW_FORM_data4}});
  declare(5, DW_TAG_member, false,
          {{DW_AT_type, DW_FORM_ref4},
           {DW_AT_data_member_location, DW_FORM_data1}});
  declare(6, DW_TAG_array_type, true, {{DW_AT_type, DW_FORM_ref4}});
  declare(7, DW_TAG_subrange_type, false, {{DW_AT_count, DW_FORM_data1}});
  declare(8, DW_TAG_union_type, true, {{DW_AT_byte_size, DW_FORM_data4}});
  declare(9, DW_TAG_subprogram, true,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_low_pc, DW_FORM_addr},
           {DW_AT_high_pc, DW_FORM_data4},
           {DW_AT_type, DW_FORM_ref4}});
  declare(10, DW_TAG_formal_parameter, false, {{DW_AT_type, DW_FORM_ref4}});
  declare(11, DW_TAG_member, false,
          {{DW_AT_data_member_location, DW_FORM_data1}});
  declare(12, DW_TAG_member, false, {{DW_AT_type, DW_FORM_ref4}});
  declare(13, DW_TAG_base_type, false, {{DW_AT_byte_size, DW_FORM_data4}});
  declare(14, DW_TAG_structure_type, true,
          {{DW_AT_byte_size, DW_FORM_data4}, {DW_AT_byte_size, DW_FORM_data4}});
  declare(15, DW_TAG_member, false,
          {{DW_AT_type, DW_FORM_ref4},
           {DW_AT_data_member_location, DW_FORM_data1},
           {DW_AT_data_member_location, DW_FORM_data1}});
  declare(16, DW_TAG_union_type, true,
          {{DW_AT_byte_size, DW_FORM_data4},
           {DW_AT_alignment, DW_FORM_data1},
           {DW_AT_name, DW_FORM_string}});
  declare(17, DW_TAG_member, false,
          {{DW_AT_type, DW_FORM_ref4}, {DW_AT_name, DW_FORM_string}});
  declare(18, DW_TAG_union_type, true,
          {{DW_AT_byte_size, DW_FORM_data4}, {DW_AT_name, DW_FORM_string}});
  Abbrev.push_back(0);
  const auto word = [&](uint64_t Value, unsigned Bytes) {
    for (unsigned I = 0; I < Bytes; ++I)
      Info.push_back(Value >> (8 * (Little ? I : Bytes - 1 - I)));
  };
  const auto member = [&](uint32_t Type, uint8_t Offset) {
    Info.push_back(5);
    word(Type, 4);
    Info.push_back(Offset);
  };
  word(0, 4);
  word(4, 2);
  word(0, 4);
  Info.push_back(PointerBytes);
  Info.push_back(1);
  word(DW_LANG_C99, 2);
  const auto Byte = static_cast<uint32_t>(Info.size());
  Info.push_back(2);
  word(1, 4);
  Info.push_back(DW_ATE_unsigned_char);
  const auto Double = static_cast<uint32_t>(Info.size());
  Info.push_back(Kind == RecordValueFixture::MissingEncoding ? 13 : 2);
  word(Kind == RecordValueFixture::OversizedScalar ? 0x10008 : 8, 4);
  if (Kind != RecordValueFixture::MissingEncoding)
    Info.push_back(DW_ATE_float);
  const auto Pointer = static_cast<uint32_t>(Info.size());
  Info.push_back(3);
  const unsigned DeclaredPointer = Kind == RecordValueFixture::WrongPointerWidth
                                       ? 12 - PointerBytes
                                       : PointerBytes;
  Info.push_back(DeclaredPointer);
  const auto Nested = static_cast<uint32_t>(Info.size());
  Info.push_back(Kind == RecordValueFixture::NestedUnion ? 8 : 4);
  word(8, 4);
  member(Double, 0);
  Info.push_back(0);
  const auto Array = static_cast<uint32_t>(Info.size());
  Info.push_back(6);
  word(Double, 4);
  if (Kind != RecordValueFixture::MissingArrayBound)
    Info.insert(Info.end(), {7, 1});
  Info.push_back(0);
  const auto Integer = static_cast<uint32_t>(Info.size());
  Info.push_back(2);
  word(8, 4);
  Info.push_back(DW_ATE_unsigned);
  const auto Record = static_cast<uint32_t>(Info.size());
  const bool Mixed = Kind == RecordValueFixture::MixedUnion ||
                     Kind == RecordValueFixture::MixedUnionNoAlignment;
  Info.push_back(Kind == RecordValueFixture::MixedUnion              ? 16
                 : Kind == RecordValueFixture::MixedUnionNoAlignment ? 18
                 : Kind == RecordValueFixture::DuplicateSize         ? 14
                                                                     : 4);
  const bool Pointers = Kind == RecordValueFixture::Pointer ||
                        Kind == RecordValueFixture::WrongPointerWidth;
  word(Pointers                                      ? 2 * DeclaredPointer
       : Kind == RecordValueFixture::Packed          ? 9
       : Kind == RecordValueFixture::OversizedRecord ? 0x10008
                                                     : 8,
       4);
  if (Kind == RecordValueFixture::DuplicateSize)
    word(8, 4);
  if (Mixed) {
    if (Kind == RecordValueFixture::MixedUnion)
      Info.push_back(8);
    Info.insert(Info.end(), {'U', 0, 17});
    word(Double, 4);
    Info.insert(Info.end(), {'d', 0, 17});
    word(Integer, 4);
    Info.insert(Info.end(), {'i', 0});
  } else if (Pointers) {
    member(Pointer, 0);
    member(Byte, DeclaredPointer);
  } else if (Kind == RecordValueFixture::MissingType) {
    Info.insert(Info.end(), {11, 0});
  } else if (Kind == RecordValueFixture::MissingOffset) {
    Info.push_back(12);
    word(Double, 4);
  } else if (Kind == RecordValueFixture::Packed) {
    member(Byte, 0);
    member(Double, 1);
  } else if (Kind == RecordValueFixture::DuplicateOffset) {
    Info.push_back(15);
    word(Double, 4);
    Info.insert(Info.end(), {0, 0});
  } else {
    member(Kind == RecordValueFixture::NestedDouble ||
                   Kind == RecordValueFixture::NestedUnion
               ? Nested
           : Kind == RecordValueFixture::ArrayDouble ||
                   Kind == RecordValueFixture::MissingArrayBound
               ? Array
           : Kind == RecordValueFixture::RecursiveValue ? Record
                                                        : Double,
           0);
  }
  Info.push_back(0);
  Info.push_back(9);
  constexpr llvm::StringLiteral Name = "record_value";
  Info.insert(Info.end(), Name.begin(), Name.end());
  Info.push_back(0);
  word(0x1000, PointerBytes);
  word(16, 4);
  word(Record, 4);
  Info.push_back(10);
  word(Record, 4);
  Info.insert(Info.end(), {0, 0});
  llvm::support::endian::write32(Info.data(), Info.size() - 4,
                                 Little ? llvm::endianness::little
                                        : llvm::endianness::big);
  if (PointerBytes == 4)
    return Little
               ? makeELFWithDWARFFor<llvm::object::ELF32LE>(Abbrev, Info,
                                                            llvm::ELF::EM_MIPS)
               : makeELFWithDWARFFor<llvm::object::ELF32BE>(Abbrev, Info,
                                                            llvm::ELF::EM_MIPS);
  return Little ? makeELFWithDWARFFor<llvm::object::ELF64LE>(Abbrev, Info,
                                                             llvm::ELF::EM_MIPS)
                : makeELFWithDWARFFor<llvm::object::ELF64BE>(
                      Abbrev, Info, llvm::ELF::EM_MIPS);
}

std::string originLocalName(unsigned Unit) {
  return std::string(1, static_cast<char>('a' + Unit % 26)) + "ount";
}

int64_t originLocalOffset(unsigned Unit) {
  return -64 + 8 * static_cast<int64_t>(Unit % 8);
}

/// An array of elements of ElementBytes, a base type up to eight and a record
/// beyond, with a dimension of each of Extents, or a plain one without any.
struct StatedArray {
  uint32_t ElementBytes = 4;
  std::vector<std::optional<uint32_t>> Extents;
  bool LiesApart = false;
};

/// A variable of each of \p Arrays, the first one at 0x2000 and the others 16
/// bytes apart, in a unit of \p Language, which is C unless stated.
std::vector<uint8_t>
makeELFDWARFArraysFixture(const std::vector<StatedArray> &Arrays,
                          uint16_t Language = llvm::dwarf::DW_LANG_C99) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev, Info;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[Attr, Form] : Attributes)
          appendAttributeSpec(Abbrev, Attr, Form);
        appendULEB(Abbrev, 0);
        appendULEB(Abbrev, 0);
      };
  declare(1, DW_TAG_compile_unit, true, {{DW_AT_language, DW_FORM_data2}});
  declare(2, DW_TAG_base_type, false,
          {{DW_AT_byte_size, DW_FORM_data1}, {DW_AT_encoding, DW_FORM_data1}});
  declare(3, DW_TAG_structure_type, false, {{DW_AT_byte_size, DW_FORM_data4}});
  declare(4, DW_TAG_array_type, true, {{DW_AT_type, DW_FORM_ref4}});
  declare(5, DW_TAG_array_type, true,
          {{DW_AT_type, DW_FORM_ref4}, {DW_AT_byte_stride, DW_FORM_data1}});
  declare(6, DW_TAG_subrange_type, false, {{DW_AT_count, DW_FORM_data4}});
  declare(7, DW_TAG_subrange_type, false, {{DW_AT_upper_bound, DW_FORM_data4}});
  declare(8, DW_TAG_subrange_type, false, {});
  declare(9, DW_TAG_variable, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_type, DW_FORM_ref4},
           {DW_AT_location, DW_FORM_exprloc}});
  appendULEB(Abbrev, 0);
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(8);
  appendULEB(Info, 1);
  appendU16LE(Info, Language);
  uint32_t Place = 0x2000;
  for (const StatedArray &Array : Arrays) {
    auto Type = static_cast<uint32_t>(Info.size());
    if (Array.ElementBytes > 8) {
      appendULEB(Info, 3);
      appendU32LE(Info, Array.ElementBytes);
    } else {
      appendULEB(Info, 2);
      Info.push_back(static_cast<uint8_t>(Array.ElementBytes));
      Info.push_back(DW_ATE_signed);
    }
    if (!Array.Extents.empty()) {
      const uint32_t Element = Type;
      Type = static_cast<uint32_t>(Info.size());
      appendULEB(Info, Array.LiesApart ? 5 : 4);
      appendU32LE(Info, Element);
      if (Array.LiesApart)
        Info.push_back(static_cast<uint8_t>(2 * Array.ElementBytes));
      // GCC states a last index, Clang a count.
      bool Counts = true;
      for (const std::optional<uint32_t> &Extent : Array.Extents) {
        appendULEB(Info, !Extent ? 8 : Counts ? 6 : 7);
        if (Extent)
          appendU32LE(Info, Counts ? *Extent : *Extent - 1);
        Counts = !Counts;
      }
      Info.push_back(0);
    }
    appendULEB(Info, 9);
    Info.push_back('v');
    Info.push_back(0);
    appendU32LE(Info, Type);
    appendULEB(Info, 9);
    Info.push_back(DW_OP_addr);
    appendU64LE(Info, Place);
    Place += 0x10;
  }
  Info.push_back(0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));
  return makeELFWithDWARF(Abbrev, Info);
}

/// The DIEs of an inlined function kept out of line, as compilers emit them:
/// its copy at 0x1000 names its parameter and local only by
/// DW_AT_abstract_origin.  `table` is defined at 0x2000 through
/// DW_AT_specification of its declaration.  Only the declarations hold types.
/// Of several \p Units, unit I holds the copy entered at 0x1000 + 16 * I,
/// whose local originLocalName(I) lies at originLocalOffset(I).  Each unit
/// ends with \p Padding empty bytes and, with \p TypeUnits, is followed by one
/// that DWARF 5 describes a type in.
std::vector<uint8_t> makeELFDWARFOriginFixture(
    std::optional<bool> ConflictingGlobals = {}, unsigned RegisterLocal = 0,
    unsigned ParameterType = 0, uint8_t PointerBytes = 8, unsigned Units = 1,
    size_t Padding = 0, bool TypeUnits = false) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[TheAttribute, TheForm] : Attributes)
          appendAttributeSpec(Abbrev, TheAttribute, TheForm);
        appendULEB(Abbrev, 0);
        appendULEB(Abbrev, 0);
      };
  declare(1, DW_TAG_compile_unit, true, {});
  declare(2, DW_TAG_base_type, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_byte_size, DW_FORM_data1},
           {DW_AT_encoding, DW_FORM_data1}});
  declare(3, DW_TAG_structure_type, false,
          {{DW_AT_name, DW_FORM_string}, {DW_AT_byte_size, DW_FORM_data1}});
  declare(4, DW_TAG_pointer_type, false,
          {{DW_AT_byte_size, DW_FORM_data1}, {DW_AT_type, DW_FORM_ref4}});
  declare(5, DW_TAG_subprogram, true,
          {{DW_AT_name, DW_FORM_string}, {DW_AT_inline, DW_FORM_data1}});
  if (ParameterType == 1)
    declare(6, DW_TAG_formal_parameter, false, {{DW_AT_name, DW_FORM_string}});
  else
    declare(6, DW_TAG_formal_parameter, false,
            {{DW_AT_name, DW_FORM_string}, {DW_AT_type, DW_FORM_ref4}});
  declare(7, DW_TAG_variable, false,
          {{DW_AT_name, DW_FORM_string}, {DW_AT_type, DW_FORM_ref4}});
  declare(8, DW_TAG_subprogram, true,
          {{DW_AT_abstract_origin, DW_FORM_ref4},
           {DW_AT_low_pc, DW_FORM_addr},
           {DW_AT_high_pc, DW_FORM_data4},
           {DW_AT_frame_base, DW_FORM_exprloc}});
  declare(9, DW_TAG_formal_parameter, false,
          {{DW_AT_abstract_origin, DW_FORM_ref4},
           {DW_AT_location, DW_FORM_exprloc}});
  declare(10, DW_TAG_variable, false,
          {{DW_AT_abstract_origin, DW_FORM_ref4},
           {DW_AT_location, DW_FORM_exprloc}});
  declare(11, DW_TAG_variable, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_type, DW_FORM_ref4},
           {DW_AT_declaration, DW_FORM_flag_present}});
  declare(
      12, DW_TAG_variable, false,
      {{DW_AT_specification, DW_FORM_ref4}, {DW_AT_location, DW_FORM_exprloc}});
  declare(13, DW_TAG_lexical_block, true,
          {{DW_AT_low_pc, DW_FORM_addr}, {DW_AT_high_pc, DW_FORM_data4}});
  declare(14, DW_TAG_type_unit, false, {});
  if (ConflictingGlobals)
    declare(15, DW_TAG_variable, false,
            {{DW_AT_name, DW_FORM_string},
             {DW_AT_linkage_name, DW_FORM_string},
             {DW_AT_type, DW_FORM_ref4},
             {DW_AT_artificial, DW_FORM_flag_present},
             {DW_AT_declaration, DW_FORM_flag_present}});
  appendULEB(Abbrev, 0);

  std::vector<uint8_t> Info;
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(8);
  appendULEB(Info, 1);
  const auto here = [&] { return static_cast<uint32_t>(Info.size()); };
  const auto name = [&](llvm::StringRef Name) {
    Info.insert(Info.end(), Name.begin(), Name.end());
    Info.push_back(0);
  };
  const auto expression = [&](std::initializer_list<uint8_t> Bytes) {
    appendULEB(Info, Bytes.size());
    Info.insert(Info.end(), Bytes);
  };

  const uint32_t Long = here();
  appendULEB(Info, 2);
  name("long");
  Info.push_back(8);
  Info.push_back(DW_ATE_signed);
  const uint32_t Pair = here();
  appendULEB(Info, 3);
  name("Pair");
  Info.push_back(16);
  const uint32_t PairPointer = here();
  appendULEB(Info, 4);
  Info.push_back(PointerBytes);
  appendU32LE(Info, Pair);

  const uint32_t Abstract = here();
  appendULEB(Info, 5);
  name("second_of");
  Info.push_back(DW_INL_inlined);
  const uint32_t AbstractParameter = here();
  appendULEB(Info, 6);
  name("p");
  if (ParameterType != 1)
    appendU32LE(Info, ParameterType == 2 ? 0xffffffffu : PairPointer);
  const uint32_t AbstractLocal = here();
  appendULEB(Info, 7);
  const size_t LocalNameAt = Info.size();
  name("count");
  appendU32LE(Info, Long);
  const uint32_t AbstractRegisterLocal = here();
  appendULEB(Info, 7);
  name("child");
  appendU32LE(Info, PairPointer);
  Info.push_back(0);

  appendULEB(Info, 8);
  appendU32LE(Info, Abstract);
  const size_t EntryAt = Info.size();
  appendU64LE(Info, 0x1000);
  appendU32LE(Info, 0x10);
  expression({DW_OP_call_frame_cfa});
  appendULEB(Info, 9);
  appendU32LE(Info, AbstractParameter);
  expression({DW_OP_reg5});
  appendULEB(Info, 10);
  appendU32LE(Info, AbstractLocal);
  expression({DW_OP_fbreg, 0x68}); // SLEB128 -24
  const size_t LocalOffsetAt = Info.size() - 1;
  size_t ScopeAt = 0;
  if (RegisterLocal) {
    appendULEB(Info, 13);
    ScopeAt = Info.size();
    appendU64LE(Info, 0x1004);
    appendU32LE(Info, 4);
    appendULEB(Info, 10);
    appendU32LE(Info, AbstractRegisterLocal);
    if (RegisterLocal == 3)
      expression({DW_OP_reg13, DW_OP_piece, 8});
    else
      expression({DW_OP_regx, 13});
    if (RegisterLocal == 2 || RegisterLocal == 4) {
      appendULEB(Info, 10);
      appendU32LE(Info,
                  RegisterLocal == 2 ? AbstractLocal : AbstractRegisterLocal);
      expression({DW_OP_reg13});
    }
    Info.push_back(0);
  }
  Info.push_back(0);

  const uint32_t Declaration = here();
  appendULEB(Info, 11);
  name("table");
  appendU32LE(Info, Pair);
  appendULEB(Info, 12);
  appendU32LE(Info, Declaration);
  expression({DW_OP_addr, 0x00, 0x20, 0, 0, 0, 0, 0, 0});
  if (ConflictingGlobals) {
    for (unsigned I = 0; I < 2; ++I) {
      const uint32_t GlobalDeclaration = here();
      appendULEB(Info, 11);
      name(I ? "Alias" : "Root");
      appendU32LE(Info, I && *ConflictingGlobals ? Long : PairPointer);
      appendULEB(Info, 12);
      appendU32LE(Info, GlobalDeclaration);
      expression({DW_OP_addr, 0x10, 0x20, 0, 0, 0, 0, 0, 0});
    }
    // The location is on the definition, but the type, linker name and
    // artificial flag are all on its declaration.
    const auto Artificial = [&](llvm::StringRef Linkage, uint32_t Type,
                                uint8_t Offset) {
      const uint32_t Decl = here();
      appendULEB(Info, 15);
      name("generated");
      name(Linkage);
      appendU32LE(Info, Type);
      appendULEB(Info, 12);
      appendU32LE(Info, Decl);
      expression({DW_OP_addr, Offset, 0x20, 0, 0, 0, 0, 0, 0});
    };
    Artificial("_ZTV4Pair", PairPointer, 0x20);
    Artificial("__ZTT4Pair", PairPointer, 0x40);
    Artificial("_ZL4root", PairPointer, 0x60);
    Artificial("_ZTV5Other", Pair, 0x80);
  }
  Info.push_back(0);
  Info.insert(Info.end(), Padding, 0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));
  std::vector<uint8_t> All;
  for (unsigned I = 0; I < Units; ++I) {
    if (Units > 1) {
      patchU32LE(Info, EntryAt, 0x1000 + 16 * I);
      if (ScopeAt)
        patchU32LE(Info, ScopeAt, 0x1004 + 16 * I);
      Info[LocalNameAt] = static_cast<uint8_t>(originLocalName(I)[0]);
      // One SLEB128 byte holds -64 to -8.
      Info[LocalOffsetAt] = static_cast<uint8_t>(originLocalOffset(I)) & 0x7f;
    }
    All.insert(All.end(), Info.begin(), Info.end());
    if (!TypeUnits)
      continue;
    // The header, whose type offset names the unit's only DIE after it.
    constexpr uint32_t HeaderBytes = 24;
    appendU32LE(All, HeaderBytes + 1 - 4);
    appendU16LE(All, 5);
    All.push_back(DW_UT_type);
    All.push_back(8);
    appendU32LE(All, 0);
    appendU64LE(All, I + 1);
    appendU32LE(All, HeaderBytes);
    appendULEB(All, 14);
  }
  return makeELFWithDWARF(Abbrev, All);
}

AuthenticatedReturnValueState
loadDWARFReturnFixture(DWARFReturnFixtureKind Kind) {
  ScratchDir Dir;
  const std::vector<uint8_t> Bytes = makeELFDWARFReturnFixture(Kind);
  const std::filesystem::path Binary =
      Dir.writeBytes("return-contract.elf", Bytes);
  std::unique_ptr<DWARFDebugContext> Context = DWARFDebugContext::load(
      Binary, BinaryFormat::ELF, DWARFLoadTrust::InImage, Bytes);
  EXPECT_NE(Context, nullptr);
  if (!Context)
    return {};
  EXPECT_TRUE(Context->hasAuthenticatedFunctionSignatures());
  const std::vector<FunctionSym> Functions = Context->allFunctions();
  const auto Probe = std::find_if(Functions.begin(), Functions.end(),
                                  [](const FunctionSym &Function) {
                                    return Function.Name == "return_probe";
                                  });
  EXPECT_NE(Probe, Functions.end());
  return Probe == Functions.end()
             ? AuthenticatedReturnValueState{}
             : Context->resolveAuthenticatedReturnValueState(Probe->Addr);
}

/// A Go unit's functions as Go's DWARF describes them: no DW_AT_type, each
/// result a formal parameter marked DW_AT_variable_parameter, an assembly
/// routine declared in its .s file with neither, and generated code in
/// "<autogenerated>".  \p RegisterABI records "regabi" in the producer.
std::vector<uint8_t> makeELFDWARFGoFixture(bool RegisterABI) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[Attr, Form] : Attributes)
          appendAttributeSpec(Abbrev, Attr, Form);
        appendULEB(Abbrev, 0);
        appendULEB(Abbrev, 0);
      };
  declare(1, DW_TAG_compile_unit, true,
          {{DW_AT_language, DW_FORM_data2},
           {DW_AT_producer, DW_FORM_string},
           {DW_AT_stmt_list, DW_FORM_sec_offset}});
  declare(2, DW_TAG_base_type, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_byte_size, DW_FORM_data1},
           {DW_AT_encoding, DW_FORM_data1}});
  declare(3, DW_TAG_structure_type, false,
          {{DW_AT_name, DW_FORM_string}, {DW_AT_byte_size, DW_FORM_data1}});
  declare(4, DW_TAG_subprogram, true,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_low_pc, DW_FORM_addr},
           {DW_AT_high_pc, DW_FORM_data4},
           {DW_AT_decl_file, DW_FORM_data1}});
  declare(5, DW_TAG_formal_parameter, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_variable_parameter, DW_FORM_flag},
           {DW_AT_type, DW_FORM_ref4},
           {DW_AT_location, DW_FORM_exprloc}});
  declare(6, DW_TAG_formal_parameter, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_variable_parameter, DW_FORM_flag},
           {DW_AT_type, DW_FORM_ref4}});
  declare(7, DW_TAG_array_type, true,
          {{DW_AT_byte_size, DW_FORM_data1}, {DW_AT_type, DW_FORM_ref4}});
  declare(8, DW_TAG_subrange_type, false, {{DW_AT_count, DW_FORM_data1}});
  declare(9, DW_TAG_pointer_type, false, {{DW_AT_type, DW_FORM_ref4}});
  appendULEB(Abbrev, 0);

  std::vector<uint8_t> Info;
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(8);
  const auto here = [&] { return static_cast<uint32_t>(Info.size()); };
  const auto text = [&](llvm::StringRef Text) {
    Info.insert(Info.end(), Text.begin(), Text.end());
    Info.push_back(0);
  };
  appendULEB(Info, 1);
  appendU16LE(Info, DW_LANG_Go);
  text(RegisterABI ? "Go cmd/compile go1.26.5; regabi"
                   : "Go cmd/compile go1.15.15");
  appendU32LE(Info, 0);
  const uint32_t Int = here();
  appendULEB(Info, 2);
  text("int");
  Info.push_back(8);
  Info.push_back(DW_ATE_signed);
  const uint32_t Pointer = here();
  appendULEB(Info, 9);
  appendU32LE(Info, Int);
  const uint32_t String = here();
  appendULEB(Info, 3);
  text("string");
  Info.push_back(16);
  const uint32_t Float = here();
  appendULEB(Info, 2);
  text("float64");
  Info.push_back(8);
  Info.push_back(DW_ATE_float);
  const auto array = [&](uint32_t Element) {
    const uint32_t Offset = here();
    appendULEB(Info, 7);
    Info.push_back(184);
    appendU32LE(Info, Element);
    appendULEB(Info, 8);
    Info.push_back(23);
    Info.push_back(0);
    return Offset;
  };
  const uint32_t IntegerArray = array(Int), FloatArray = array(Float);
  // File 1 is Go source, 2 assembly, and 3 what the compiler generates.
  uint64_t Next = 0x1000;
  const auto function = [&](llvm::StringRef Name, uint8_t File) {
    appendULEB(Info, 4);
    text(Name);
    appendU64LE(Info, Next);
    appendU32LE(Info, 2);
    Info.push_back(File);
    Next += 2;
  };
  const auto input = [&](llvm::StringRef Name,
                         std::initializer_list<uint8_t> Location,
                         uint32_t Type = 0) {
    appendULEB(Info, 5);
    text(Name);
    Info.push_back(0);
    appendU32LE(Info, Type ? Type : Int);
    appendULEB(Info, Location.size());
    Info.insert(Info.end(), Location);
  };
  const auto result = [&](llvm::StringRef Name, uint32_t Type) {
    appendULEB(Info, 6);
    text(Name);
    Info.push_back(1);
    appendU32LE(Info, Type);
  };
  function("main.one", 1);
  input("x", {DW_OP_reg0});
  result("~r0", Int);
  Info.push_back(0);
  function("main.none", 1);
  input("x", {DW_OP_reg0});
  Info.push_back(0);
  function("main.text", 1);
  result("~r0", String);
  Info.push_back(0);
  function("main.two", 1);
  result("~r0", Int);
  result("~r1", Int);
  Info.push_back(0);
  // Go lists the results of a function that defers twice.
  function("main.twice", 1);
  result("~r0", Int);
  result("~r0", Int);
  result("~r1", Pointer);
  result("~r1", Pointer);
  Info.push_back(0);
  function("main.clash", 1);
  result("~r0", Int);
  result("~r0", Pointer);
  Info.push_back(0);
  const auto mixed = [&](llvm::StringRef Name, unsigned Words, uint32_t Stack) {
    function(Name, 1);
    input("a", {DW_OP_reg0});
    input("b", {DW_OP_reg3}, Pointer);
    for (unsigned I = 0; I < Words; ++I)
      result("~r" + std::to_string(I), Int);
    result("~r" + std::to_string(Words), Stack);
    Info.push_back(0);
  };
  mixed("main.onlyStack", 0, IntegerArray);
  mixed("main.mixedOne", 1, IntegerArray);
  mixed("main.mixedTwo", 2, IntegerArray);
  mixed("main.floatAggregate", 2, FloatArray);
  function("runtime.asm", 2);
  Info.push_back(0);
  function("type:.eq.main.T", 3);
  input("p", {DW_OP_reg0});
  result("~r0", Int);
  Info.push_back(0);
  function("main.wrapped", 3);
  input("x", {DW_OP_fbreg, 8});
  result("~r0", Int);
  Info.push_back(0);
  Info.push_back(0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));

  // A version 4 line table that names the three files.
  std::vector<uint8_t> Line;
  appendU32LE(Line, 0);
  appendU16LE(Line, 4);
  const size_t HeaderLength = Line.size();
  appendU32LE(Line, 0);
  Line.insert(Line.end(), {1, 1, 1, 0xfb, 14, 13});
  Line.insert(Line.end(), {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1});
  Line.push_back(0);
  for (const llvm::StringRef File :
       {"main.go", "asm_amd64.s", "<autogenerated>"}) {
    Line.insert(Line.end(), File.begin(), File.end());
    Line.insert(Line.end(), {0, 0, 0, 0});
  }
  Line.push_back(0);
  patchU32LE(Line, HeaderLength,
             static_cast<uint32_t>(Line.size() - HeaderLength - 4));
  patchU32LE(Line, 0, static_cast<uint32_t>(Line.size() - 4));
  return makeELFWithDWARFFor<llvm::object::ELF64LE>(Abbrev, Info,
                                                    llvm::ELF::EM_X86_64, Line);
}

struct GoDWARFFunctions {
  std::unique_ptr<DWARFDebugContext> Context;
  std::map<std::string, FunctionSym> ByName;
};

GoDWARFFunctions loadGoDWARFFixture(bool RegisterABI) {
  ScratchDir Dir;
  const std::vector<uint8_t> Bytes = makeELFDWARFGoFixture(RegisterABI);
  const std::filesystem::path Binary = Dir.writeBytes("go.elf", Bytes);
  GoDWARFFunctions Loaded;
  Loaded.Context = DWARFDebugContext::load(Binary, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
  if (Loaded.Context)
    for (const FunctionSym &Function : Loaded.Context->allFunctions())
      Loaded.ByName.emplace(Function.Name, Function);
  return Loaded;
}

//===----------------------------------------------------------------------===//
// isSynthesizedFuncName recognizes spelling; Symbol::Origin owns precedence.
//===----------------------------------------------------------------------===//

TEST(NameOriginTest, PlaceholdersAreSynthesized) {
  EXPECT_TRUE(isSynthesizedFuncName(""));
  EXPECT_TRUE(isSynthesizedFuncName("sub_140001000"));
  EXPECT_TRUE(isSynthesizedFuncName("sub_1A2B"));
  EXPECT_TRUE(isSynthesizedFuncName("func_a9059cbb"));
}

TEST(NameOriginTest, RealNamesAreNotSynthesized) {
  EXPECT_FALSE(isSynthesizedFuncName("main"));
  EXPECT_FALSE(isSynthesizedFuncName("_ZN3foo3barEv"));
  EXPECT_FALSE(isSynthesizedFuncName("?bar@foo@@QEAAXXZ"));
}

// Similar spellings remain ordinary names. Exact placeholder spellings still
// require the producer's origin before a signature may replace them.
TEST(NameOriginTest, PlaceholderLookalikesKeepTheirName) {
  EXPECT_FALSE(isSynthesizedFuncName("sub_total"));
  EXPECT_FALSE(isSynthesizedFuncName("sub_"));
  EXPECT_FALSE(isSynthesizedFuncName("func_ptr"));
  EXPECT_FALSE(isSynthesizedFuncName("sub_1000_thunk"));
  EXPECT_FALSE(isSynthesizedFuncName("subtract"));
}

//===----------------------------------------------------------------------===//
// applyDebugSymbols — debug info is level with the image, above a placeholder
//===----------------------------------------------------------------------===//

TEST(ApplyDebugSymbolsTest, ReplacesPlaceholderAndFillsSize) {
  BinaryImage Img;
  Img.Symbols.push_back(Symbol::makeFunc(0x1000));

  FakeDebugContext Dbg({makeDebugFunc(0x1000, "parse_header", 64)});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 1u);

  const Symbol *S = findFunc(Img, 0x1000);
  ASSERT_NE(S, nullptr);
  EXPECT_EQ(S->Name, "parse_header");
  EXPECT_EQ(S->Size, 64u);
}

TEST(ApplyDebugSymbolsTest, RefreshesPreviouslyUnnamedWindowsPersonality) {
  for (unsigned Mode = 0; Mode < 7; ++Mode) {
    SCOPED_TRACE(Mode);
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = 0x140000000;
    Segment Text;
    Text.VA = Img.Base + 0x1000;
    Text.Size = Text.FileSz = 0x200;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0xC3);
    Img.Segments.push_back(std::move(Text));
    Segment Data;
    Data.VA = Img.Base + 0x3000;
    Data.Size = Data.FileSz = 4;
    Data.Flags = SegmentFlags::Readable;
    Data.Data.resize(4);
    // A missing alignment payload is still malformed after naming its handler.
    writeLE<uint32_t>(Data.Data.data(), Mode == 3   ? 0x24
                                        : Mode == 6 ? 0
                                                    : 0x20);
    Img.Segments.push_back(std::move(Data));
    ExceptionFunction F;
    F.CodeRange = {Img.Base + 0x1000, Img.Base + 0x1080};
    F.Encoding = ExceptionEncoding::X64UnwindV1;
    F.PersonalityVA = Img.Base + 0x1100;
    F.HandlerDataVA = Img.Base + 0x3000;
    if (Mode == 1) {
      F.ParseStatus = ExceptionParseStatus::Malformed;
      F.Diagnostics.push_back("retained unwind fault");
    }
    if (Mode == 2) {
      Img.ExceptionMetadata.ParseStatus = ExceptionParseStatus::Malformed;
      Img.ExceptionMetadata.Diagnostics.push_back("retained directory fault");
    }
    Img.ExceptionMetadata.Functions.push_back(std::move(F));
    Img.Symbols.push_back(Symbol::makeFunc(Img.Base + 0x1100));
    BinaryImage NamedFirst = Img;
    coff_loader::resolveExceptionHandlers(Img);
    ASSERT_EQ(Img.ExceptionMetadata.Functions.front().Personality,
              ExceptionPersonality::Unknown);
    ASSERT_TRUE(Img.ExceptionMetadata.Functions.front().LanguageTablesResolved);
    if (Mode == 5)
      Img.ExceptionMetadata.Functions.front().DecodeProvenance.reset();
    const std::string Handler = Mode == 4   ? "custom_handler"
                                : Mode == 6 ? "__C_specific_handler"
                                            : "__GSHandlerCheck";
    FakeDebugContext Dbg({makeDebugFunc(Img.Base + 0x1100, Handler, 1)});
    EXPECT_EQ(applyDebugSymbols(Img, Dbg), 1u);
    const auto &After = Img.ExceptionMetadata.Functions.front();
    EXPECT_EQ(After.Personality, Mode == 4 ? ExceptionPersonality::Unknown
                                 : Mode == 6
                                     ? ExceptionPersonality::CSpecificHandler
                                     : ExceptionPersonality::GSHandlerCheck);
    EXPECT_EQ(After.ParseStatus,
              Mode == 1 || Mode == 3   ? ExceptionParseStatus::Malformed
              : Mode == 4 || Mode == 5 ? ExceptionParseStatus::Partial
                                       : ExceptionParseStatus::Complete);
    EXPECT_EQ(bool(After.GSCookie), Mode != 4 && Mode != 6);
    EXPECT_EQ(bool(After.SEH), Mode == 6);
    if (After.GSCookie && Mode != 3)
      EXPECT_EQ(After.GSCookie->CookieOffset, 0x20);
    EXPECT_EQ(Img.ExceptionMetadata.ParseStatus,
              Mode == 2 ? ExceptionParseStatus::Malformed : After.ParseStatus);
    EXPECT_EQ(std::count(After.Diagnostics.begin(), After.Diagnostics.end(),
                         "retained unwind fault"),
              Mode == 1 ? 1 : 0);
    EXPECT_EQ(std::count(Img.ExceptionMetadata.Diagnostics.begin(),
                         Img.ExceptionMetadata.Diagnostics.end(),
                         "retained directory fault"),
              Mode == 2 ? 1 : 0);
    EXPECT_EQ(std::count(After.Diagnostics.begin(), After.Diagnostics.end(),
                         "unknown Windows language personality"),
              Mode == 4 || Mode == 5 ? 1 : 0);
    const auto Diagnostics = After.Diagnostics;
    EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
    coff_loader::resolveExceptionHandlers(Img);
    EXPECT_EQ(Img.ExceptionMetadata.Functions.front().Diagnostics, Diagnostics);
    if (Mode != 5) {
      applyDebugSymbols(NamedFirst, Dbg);
      coff_loader::resolveExceptionHandlers(NamedFirst);
      const auto &Early = NamedFirst.ExceptionMetadata.Functions.front();
      EXPECT_EQ(Early.Personality, After.Personality);
      EXPECT_EQ(Early.ParseStatus, After.ParseStatus);
      EXPECT_EQ(Early.Diagnostics, After.Diagnostics);
      EXPECT_EQ(NamedFirst.ExceptionMetadata.ParseStatus,
                Img.ExceptionMetadata.ParseStatus);
    }
  }
}

TEST(ApplyDebugSymbolsTest, ImageNameOutranksDebugName) {
  BinaryImage Img;
  Img.Symbols.push_back(makeNamedFunc(0x1000, "shipped_name", 32));

  FakeDebugContext Dbg({makeDebugFunc(0x1000, "stale_name", 64)});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);

  const Symbol *S = findFunc(Img, 0x1000);
  ASSERT_NE(S, nullptr);
  EXPECT_EQ(S->Name, "shipped_name");
  EXPECT_EQ(S->Size, 32u);
}

// Debug info gives code several functions share the name of one of them. That
// name ranks with an analysis: it replaces a placeholder, and nothing that
// the image or an earlier analysis said.
TEST(ApplyDebugSymbolsTest, SharedCodeNameRanksWithAnAnalysis) {
  FunctionSym Shared = makeDebugFunc(0x1000, "one_of_several", 64);
  Shared.Origin = NameOrigin::Analysis;
  const auto Named = [&](NameOrigin Origin, std::string Name) {
    BinaryImage Img;
    Symbol Existing = Symbol::makeFunc(0x1000);
    if (!Name.empty())
      Existing.Name = std::move(Name);
    Existing.Origin = Origin;
    Img.Symbols.push_back(std::move(Existing));
    applyDebugSymbols(Img, FakeDebugContext({Shared}));
    EXPECT_EQ(Img.Symbols.size(), 1u);
    return Img.Symbols.front();
  };
  const Symbol Placeholder = Named(NameOrigin::Synthesized, "");
  EXPECT_EQ(Placeholder.Name, "one_of_several");
  EXPECT_EQ(Placeholder.Origin, NameOrigin::Analysis);
  EXPECT_EQ(Named(NameOrigin::Analysis, "recognized").Name, "recognized");
  EXPECT_EQ(Named(NameOrigin::Stated, "shipped_name").Name, "shipped_name");

  // An address the image does not describe gains the name with its rank, and
  // a name debug info states for the address alone replaces it later.
  BinaryImage Img;
  EXPECT_EQ(applyDebugSymbols(Img, FakeDebugContext({Shared})), 1u);
  ASSERT_EQ(Img.Symbols.size(), 1u);
  EXPECT_EQ(Img.Symbols.front().Origin, NameOrigin::Analysis);
  EXPECT_TRUE(Img.statedFunctionNameAt(0x1000).empty());
  EXPECT_EQ(applyDebugSymbols(
                Img, FakeDebugContext({makeDebugFunc(0x1000, "alone", 64)})),
            1u);
  EXPECT_EQ(Img.Symbols.front().Name, "alone");
  EXPECT_EQ(Img.Symbols.front().Origin, NameOrigin::Stated);
}

TEST(ApplyDebugSymbolsTest, StatedHexPlaceholderNameRemainsAuthoritative) {
  BinaryImage Img;
  Img.Symbols.push_back(makeNamedFunc(0x1000, "sub_1000", 32));
  FakeDebugContext Dbg({makeDebugFunc(0x1000, "stale_name", 64)});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_EQ(Img.Symbols.front().Name, "sub_1000");
  EXPECT_EQ(Img.Symbols.front().Origin, NameOrigin::Stated);
}

TEST(ApplyDebugSymbolsTest, AddsFunctionsTheImageDoesNotDescribe) {
  BinaryImage Img;
  Img.Symbols.push_back(makeNamedFunc(0x1000, "main", 16));

  FakeDebugContext Dbg({makeDebugFunc(0x2000, "static_helper", 48)});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 1u);

  const Symbol *S = findFunc(Img, 0x2000);
  ASSERT_NE(S, nullptr);
  EXPECT_EQ(S->Name, "static_helper");
  EXPECT_EQ(S->Size, 48u);
  EXPECT_TRUE(S->IsFunc);
}

// Discovery passes mint a placeholder for code the symbol table also names, so
// an address can carry two entries.  The stated one is what decides.
TEST(ApplyDebugSymbolsTest, StatedEntryDecidesWhenAnAddressCarriesBoth) {
  BinaryImage Img;
  Img.Symbols.push_back(Symbol::makeFunc(0x1000));
  Img.Symbols.push_back(makeNamedFunc(0x1000, "shipped_name", 32));

  FakeDebugContext Dbg({makeDebugFunc(0x1000, "stale_name", 64)});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);

  for (const Symbol &S : Img.Symbols)
    EXPECT_NE(S.Name, "stale_name");
}

TEST(ApplyDebugSymbolsTest, IgnoresUnusableDebugEntries) {
  BinaryImage Img;
  FakeDebugContext Dbg(
      {makeDebugFunc(0x1000, ""), makeDebugFunc(0, "at_zero")});

  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_TRUE(Img.Symbols.empty());
}

TEST(ApplyDebugSymbolsTest, PublishesNamesOnlyDataObjectsWithoutExtents) {
  BinaryImage Img;
  FakeDebugContext Dbg({}, {{"__security_cookie", 0x1400050E0, 0, false}},
                       false);
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_TRUE(Img.ExactDataObjects.empty());
  ASSERT_EQ(Img.Symbols.size(), 1u);
  EXPECT_EQ(Img.Symbols[0].Name, "__security_cookie");
  EXPECT_EQ(Img.Symbols[0].Addr, 0x1400050E0u);
  EXPECT_FALSE(Img.Symbols[0].IsFunc);
}

// The loader guesses a function after padding wherever the next bytes read
// as a prologue; MSVC keeps string literals in .text, and `push rdi` is a
// wide string's first letter.  A data object the debug information names
// there refutes the guess, but not code metadata.
TEST(ApplyDebugSymbolsTest, DataRefutesAFunctionGuessedAfterPadding) {
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::COFF;
  for (const va_t Addr : {0x1600u, 0x1800u}) {
    Segment Code;
    Code.VA = Addr;
    Code.Size = Code.FileSz = 0x10;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Code.Data.assign(Code.Size, 0xc3);
    Img.Segments.push_back(std::move(Code));
  }
  for (const va_t Addr : {0x1400u, 0x1500u, 0x1600u, 0x1700u, 0x1800u}) {
    Symbol Guess = Symbol::makeFunc(Addr);
    Guess.IsBoundaryGuess = true;
    Img.Symbols.push_back(Guess);
  }
  Img.KnownCodeRanges.push_back({0x1600, 0x1610});
  Img.KnownCodeRanges.push_back({0x1700, 0x1710}); // No executable storage.
  Img.KnownCodeRanges.push_back(
      {0x1800, 0x1810}); // A continuation, not an entry.
  Img.ContinuationCodeStarts.insert(0x1800);
  FakeDebugContext Dbg(
      {}, {{"??_C@_1BE@BDEKEKBI@?$AAW?$AAI?$AAN", 0x1400, 0, false},
           {"table_or_code", 0x1600, 0, false},
           {"unmapped_object", 0x1700, 0, false},
           {"continuation_object", 0x1800, 0, false}});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_EQ(findFunc(Img, 0x1400), nullptr);
  EXPECT_NE(findFunc(Img, 0x1500), nullptr);
  EXPECT_NE(findFunc(Img, 0x1600), nullptr);
  EXPECT_EQ(findFunc(Img, 0x1700), nullptr);
  EXPECT_EQ(findFunc(Img, 0x1800), nullptr);
}

// A range that begins inside an earlier range is an interior chunk, not
// another entry. A later disjoint range is. Many disjoint ranges take one
// pass: each start is compared with the furthest end already seen.
TEST(ApplyDebugSymbolsTest, InteriorRangeDoesNotConfirmAGuess) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Segment Code;
  Code.VA = 0x1000;
  Code.Size = Code.FileSz = 0x17000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data.assign(Code.Size, 0xc3);
  Img.Segments.push_back(std::move(Code));
  Img.KnownCodeRanges.push_back({0x1000, 0x5000});
  Img.KnownCodeRanges.push_back({0x2000, 0x2010});
  Img.KnownCodeRanges.push_back({0x6000, 0x6010});
  for (unsigned I = 0; I < 4000; ++I) {
    const va_t Addr = 0x8000 + static_cast<va_t>(I) * 0x10;
    Img.KnownCodeRanges.push_back({Addr, Addr + 0x8});
  }
  std::sort(Img.KnownCodeRanges.begin(), Img.KnownCodeRanges.end());
  const va_t Tail = 0x8000 + 3999u * 0x10;
  for (const va_t Addr :
       {va_t{0x1000}, va_t{0x2000}, va_t{0x6000}, va_t{0x7000}, Tail}) {
    Symbol Guess = Symbol::makeFunc(Addr);
    Guess.IsBoundaryGuess = true;
    Img.Symbols.push_back(Guess);
  }
  FakeDebugContext Dbg({}, {{"outer", 0x1000, 0, false},
                            {"inner", 0x2000, 0, false},
                            {"later", 0x6000, 0, false},
                            {"plain", 0x7000, 0, false},
                            {"tail", Tail, 0, false}});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_NE(findFunc(Img, 0x1000), nullptr);
  EXPECT_EQ(findFunc(Img, 0x2000), nullptr);
  EXPECT_NE(findFunc(Img, 0x6000), nullptr);
  EXPECT_EQ(findFunc(Img, 0x7000), nullptr);
  EXPECT_NE(findFunc(Img, Tail), nullptr);
}

// A pointer .data holds to such a literal points to data: the guess the
// literal refutes claims no pointer to it as one to code.
TEST(ApplyDebugSymbolsTest, PointerToALiteralWhereAGuessWasPointsToData) {
  BinaryImage Img;
  Img.Format = BinaryFormat::COFF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  const SegmentFlags Code = SegmentFlags::Readable | SegmentFlags::Executable;
  const SegmentFlags Writable = SegmentFlags::Readable | SegmentFlags::Writable;
  for (const auto &[VA, Name, Flags] :
       {std::tuple{va_t{0x1000}, "PAGE", Code},
        std::tuple{va_t{0x3000}, ".data", Writable}}) {
    Segment Seg;
    Seg.VA = VA;
    Seg.Size = Seg.FileSz = 0x100;
    Seg.Flags = Flags;
    Seg.Data.assign(0x100, 0);
    Img.Segments.push_back(Seg);
    Section Sec;
    Sec.Name = Name;
    Sec.VA = VA;
    Sec.Size = Sec.FileSz = 0x100;
    Sec.Flags = Flags;
    Sec.Data.assign(0x100, 0);
    Img.Sections.push_back(std::move(Sec));
  }
  Symbol Guess = Symbol::makeFunc(0x1040);
  Guess.IsBoundaryGuess = true;
  Img.Symbols.push_back(Guess);
  const uint64_t Literal = 0x1040;
  std::memcpy(Img.Segments[1].Data.data(), &Literal, sizeof(Literal));
  recordAbsolutePointerRelocations(Img, {{0x3000, Literal, InvalidVA}});
  ASSERT_TRUE(Img.CodePtrRelocSlots.count(0x3000));

  FakeDebugContext Dbg(
      {}, {{"??_C@_1BE@BDEKEKBI@?$AAW?$AAI?$AAN", Literal, 0, false}});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_EQ(findFunc(Img, Literal), nullptr);
  EXPECT_FALSE(Img.CodePtrRelocSlots.count(0x3000));
  EXPECT_TRUE(Img.DataPtrRelocSlots.count(0x3000));
}

// A kernel also keeps tables of pointers to its literals among its code.  The
// loader reads a run of them as data holding pointers to code; the literal
// the debug information names leaves no such slot, so the function detector
// takes no pointer to code from the table (ntoskrnl's `L"Select"`).
TEST(ApplyDebugSymbolsTest, PointerTableAmongCodeToALiteralPointsToData) {
  BinaryImage Img;
  Img.Format = BinaryFormat::COFF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  const SegmentFlags Code = SegmentFlags::Readable | SegmentFlags::Executable;
  Segment Seg;
  Seg.VA = 0x1000;
  Seg.Size = Seg.FileSz = 0x100;
  Seg.Flags = Code;
  Seg.Data.assign(0x100, 0);
  Section Sec;
  Sec.Name = "PAGE";
  Sec.VA = 0x1000;
  Sec.Size = Sec.FileSz = 0x100;
  Sec.Flags = Code;
  Sec.Data.assign(0x100, 0);
  Img.Sections.push_back(std::move(Sec));
  // The table at 0x1080 points to the literal and to bytes nothing names.
  const std::vector<AbsolutePointerRelocation> Table = {
      {0x1080, 0x1040, InvalidVA}, {0x1088, 0x1060, InvalidVA}};
  for (const AbsolutePointerRelocation &Pointer : Table) {
    const uint64_t Value = Pointer.TargetVA;
    std::memcpy(Seg.Data.data() + (Pointer.SlotVA - Seg.VA), &Value,
                sizeof(Value));
  }
  Img.Segments.push_back(std::move(Seg));
  recordAbsolutePointerRelocations(Img, Table);
  coff_loader::recordRelocatedPointerRunsInCode(Img);
  ASSERT_EQ(Img.CodePtrRelocSlots, (std::set<va_t>{0x1080, 0x1088}));

  FakeDebugContext Dbg(
      {}, {{"??_C@_1O@PMDCHDHI@?$AAS?$AAe?$AAl?$AAe?$AAc?$AAt?$AA?$AA@", 0x1040,
            0, false}});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_EQ(Img.CodePtrRelocSlots, (std::set<va_t>{0x1088}));
  EXPECT_EQ(Img.DataPtrRelocSlots, (std::set<va_t>{0x1080}));
  EXPECT_FALSE(Img.DataAddressRelocOperands.count(0x1080));
}

// A kernel keeps tables among its code, where the debug information names
// them as data and its PDB marks assembly labels the same way.  An address
// the image's code metadata covers, or where that code ends (a routine's end
// label), stays code, a literal names no object, and data outside the code
// needs no record.
TEST(ApplyDebugSymbolsTest, DataAmongCodeIsWhereNoCodeIs) {
  BinaryImage Img;
  Img.Format = BinaryFormat::COFF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  for (const auto &[VA, Flags] :
       {std::pair{va_t{0x1000},
                  SegmentFlags::Readable | SegmentFlags::Executable},
        std::pair{va_t{0x3000},
                  SegmentFlags::Readable | SegmentFlags::Writable}}) {
    Segment Seg;
    Seg.VA = VA;
    Seg.Size = Seg.FileSz = 0x100;
    Seg.Flags = Flags;
    Seg.Data.assign(0x100, 0);
    Img.Segments.push_back(std::move(Seg));
  }
  Img.KnownCodeRanges.push_back({0x1000, 0x1020});
  FakeDebugContext Dbg({}, {{"KiServiceLabel", 0x1010, 0, false},
                            {"KiServiceEnd", 0x1020, 0, false},
                            {"NlsRegKeyName", 0x1040, 0, false},
                            {"??_C@_15OHIPBLFN@?$AAS?$AAA@", 0x1060, 0, false},
                            {"NlsSectionLock", 0x3000, 0, false}});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_EQ(Img.DataInCode, std::set<va_t>{0x1040});
}

TEST(ApplyDebugSymbolsTest, PublishesOnlyAuthenticatedTypedObjectExtents) {
  const std::vector<DataObjectSym> Objects = {
      {"array", 0x2000, 8, true},
      {"record", 0x2010, 16, false},
  };

  BinaryImage AuthenticatedImage;
  FakeDebugContext Authenticated({}, Objects, true);
  EXPECT_EQ(applyDebugSymbols(AuthenticatedImage, Authenticated), 0u);
  ASSERT_EQ(AuthenticatedImage.ExactDataObjects.size(), 2u);
  EXPECT_EQ(AuthenticatedImage.ExactDataObjects[0].Precision,
            ExactDataObjectPrecision::TypedBuffer);
  EXPECT_EQ(AuthenticatedImage.ExactDataObjects[1].Precision,
            ExactDataObjectPrecision::TypedNonBuffer);

  BinaryImage UntrustedImage;
  FakeDebugContext Untrusted({}, Objects, false);
  EXPECT_EQ(applyDebugSymbols(UntrustedImage, Untrusted), 0u);
  EXPECT_TRUE(UntrustedImage.ExactDataObjects.empty());
}

TEST(ApplyDebugSymbolsTest, OneObjectListSuppliesBothExtentsAndNames) {
  struct CountingContext final : FakeDebugContext {
    using FakeDebugContext::FakeDebugContext;
    mutable unsigned Reads = 0;
    std::vector<DataObjectSym> allDataObjects() const override {
      ++Reads;
      return FakeDebugContext::allDataObjects();
    }
  } Dbg({},
        {{"", 0x2040, 16, true},
         {"sample_count", 0x2010, 4},
         {"other_count", 0x2010, 4},
         {"sample_base", 0x2000}},
        true);
  BinaryImage Img;
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_EQ(Dbg.Reads, 1u);
  ASSERT_EQ(Img.ExactDataObjects.size(), 3u);
  EXPECT_EQ(Img.ExactDataObjects[0].Base, 0x2040u);
  EXPECT_EQ(Img.ExactDataObjects[0].Precision,
            ExactDataObjectPrecision::TypedBuffer);
  EXPECT_EQ(Img.ExactDataObjects[1].Base, 0x2010u);
  EXPECT_EQ(Img.ExactDataObjects[2].Base, 0x2010u);
  ASSERT_EQ(Img.Symbols.size(), 2u);
  EXPECT_EQ(Img.Symbols[0].Name, "sample_count");
  EXPECT_EQ(Img.Symbols[0].Size, 4u);
  EXPECT_EQ(Img.Symbols[1].Name, "sample_base");
  EXPECT_EQ(Img.Symbols[1].Size, 0u);
}

TEST(ApplyDebugSymbolsTest,
     SeparateCodeAndDataKeepTheirFirstNamesAtHighAddresses) {
  BinaryImage Img;
  const va_t End = InvalidVA - 1;
  Img.Symbols.push_back(Symbol::makeFunc(End));
  Img.Symbols.push_back(makeNamedFunc(End, "finish_row"));
  FakeDebugContext Dbg({makeDebugFunc(End, "other_end"),
                        makeDebugFunc(0x1220, "read_row"),
                        makeDebugFunc(0x1220, "other_row")},
                       {{"row_limit", End}, {"row_alias", End}});
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 1u);
  ASSERT_EQ(Img.Symbols.size(), 4u);
  EXPECT_EQ(Img.Symbols[0].Origin, NameOrigin::Synthesized);
  EXPECT_EQ(Img.Symbols[1].Name, "finish_row");
  EXPECT_FALSE(Img.Symbols[2].IsFunc);
  EXPECT_EQ(Img.Symbols[2].Name, "row_limit");
  EXPECT_TRUE(Img.Symbols[3].IsFunc);
  EXPECT_EQ(Img.Symbols[3].Name, "read_row");
}

TEST(ApplyDebugSymbolsTest, RejectsMalformedAuthenticatedObjectExtents) {
  FakeDebugContext Dbg({},
                       {{"missing", InvalidVA, 8, true},
                        {"zero", 0x2000, 0, true},
                        {"overflow", InvalidVA - 3, 8, true}},
                       true);
  BinaryImage Img;
  EXPECT_EQ(applyDebugSymbols(Img, Dbg), 0u);
  EXPECT_TRUE(Img.ExactDataObjects.empty());
}

//===----------------------------------------------------------------------===//
// loadDebugInfo — which file an image is analyzed with
//===----------------------------------------------------------------------===//

TEST(LoadDebugInfoTest, FindsMapBesideTheBinary) {
  ScratchDir Dir;
  Dir.write("probe.map", kMSVCMap);

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img);

  ASSERT_TRUE(static_cast<bool>(R));
  EXPECT_EQ(R.Kind, DebugInfoKind::Map);
  EXPECT_EQ(R.Path.filename().string(), "probe.map");

  auto Funcs = R.Context->allFunctions();
  ASSERT_EQ(Funcs.size(), 2u);
  EXPECT_EQ(Funcs[0].Name, "parse_header");
  EXPECT_EQ(Funcs[0].Addr, Img.Base + 0x1000);
  EXPECT_EQ(Funcs[1].Name, "emit_record");
  EXPECT_EQ(Funcs[1].Addr, Img.Base + 0x1040);
}

TEST(LoadDebugInfoTest, MapPointLookupsDoNotCopyThePublics) {
  struct TestMap final : MapDebugContextBase {
    void add(va_t At, const char *Name) {
      auto &Object = DataObjects[At];
      Object.Addr = At;
      Object.Name = Name;
    }
    void finish() { Loaded = true; }
    std::vector<DataObjectSym> allDataObjects() const override {
      ADD_FAILURE() << "A point lookup enumerated all data symbols";
      return {};
    }
  } Map;
  Map.add(16, "nd_fixture_01");
  Map.add(32, "");
  EXPECT_FALSE(Map.resolveDataObject(16));
  EXPECT_FALSE(Map.dataSymbolsAround(0).second);
  Map.finish();
  ASSERT_TRUE(Map.resolveDataObject(16));
  EXPECT_EQ(Map.resolveDataObject(16)->Name, "nd_fixture_01");
  EXPECT_FALSE(Map.resolveDataObject(17));
  EXPECT_FALSE(Map.resolveDataObject(32));
  EXPECT_FALSE(Map.dataSymbolsAround(0).first);
  EXPECT_EQ(Map.dataSymbolsAround(0).second, 16u);
  EXPECT_EQ(Map.dataSymbolsAround(16).first, 16u);
  EXPECT_EQ(Map.dataSymbolsAround(17).second, 32u);
  EXPECT_EQ(Map.dataSymbolsAround(32).first, 32u);
  EXPECT_FALSE(Map.dataSymbolsAround(UINT64_MAX).second);
}

TEST(LoadDebugInfoTest, MSVCMapPublishesDataPublicsWithoutExtents) {
  ScratchDir Dir;
  Dir.write("probe.map", kMSVCMap);

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img);
  ASSERT_TRUE(static_cast<bool>(R));
  ASSERT_NE(R.Context, nullptr);

  const std::vector<DataObjectSym> Objects = R.Context->allDataObjects();
  ASSERT_EQ(Objects.size(), 1u);
  EXPECT_EQ(Objects[0].Name, "ProbeSink");
  EXPECT_EQ(Objects[0].Addr, Img.Base + 0x2000);
  EXPECT_EQ(Objects[0].Size, 0u);
  EXPECT_FALSE(Objects[0].IsBuffer);
  EXPECT_FALSE(R.Context->hasAuthenticatedObjectExtents());
}

TEST(LoadDebugInfoTest, FindsMapNamedAfterTheWholeFileName) {
  ScratchDir Dir;
  Dir.write("probe.exe.map", kMSVCMap);

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img);

  ASSERT_TRUE(static_cast<bool>(R));
  EXPECT_EQ(R.Path.filename().string(), "probe.exe.map");
}

TEST(LoadDebugInfoTest, ReportsNothingWhenNoCompanionFileExists) {
  ScratchDir Dir;

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img);

  EXPECT_FALSE(static_cast<bool>(R));
  EXPECT_EQ(R.Kind, DebugInfoKind::None);
  // An absent companion file is an ordinary outcome, not a failure.
  EXPECT_TRUE(R.Error.empty());
}

TEST(LoadDebugInfoTest, CachedImagesDoNotSearchContainerCompanions) {
  ScratchDir Dir;
  Dir.write("cache", "dyld_v1  arm64e");
  Dir.write("cache.map", kMSVCMap);
  BinaryImage Img = makePEImage();
  Img.Format = BinaryFormat::MachO;
  Img.Arch = Arch::AArch64;
  Img.MachOSharedCache = std::make_shared<macho_loader::DyldSharedCache>();
  Img.MachOSharedCacheImagePath = "/usr/lib/A.dylib";
  testing::internal::CaptureStderr();
  DebugInfoResult R = loadDebugInfo(Dir.path("cache"), Img);
  const auto Diagnostics = testing::internal::GetCapturedStderr();
  EXPECT_TRUE(Diagnostics.empty()) << Diagnostics;
  EXPECT_FALSE(static_cast<bool>(R));
  EXPECT_EQ(R.Kind, DebugInfoKind::None);
  EXPECT_TRUE(R.Error.empty());

  DebugInfoRequest Req;
  Req.DWARFPath = Dir.path("selected.dwarf");
  R = loadDebugInfo(Dir.path("cache"), Img, Req);
  EXPECT_NE(R.Error.find("DWARF file not found"), std::string::npos);
}

TEST(LoadDebugInfoTest, DisabledSearchDoesNotAnnounceSymbolLoading) {
  ScratchDir Dir;
  const auto Path = Dir.path("probe.exe");
  BinaryImage Img;
  DebugInfoRequest Req;
  Req.Enabled = false;
  bool Announced = false;
  LoadProgress Progress;
  Progress.User = &Announced;
  Progress.Callback = [](void *User, const char *Phase, unsigned long long,
                         unsigned long long, const char *) {
    if (llvm::StringRef(Phase) == "debug")
      *static_cast<bool *>(User) = true;
  };
  const auto Empty = loadDebugInfo(Path, Img, Req, Progress);
  EXPECT_FALSE(Empty);
  EXPECT_TRUE(Empty.Error.empty());
  EXPECT_FALSE(Announced);

  Progress.Stop = [](void *) { return 1; };
  EXPECT_THROW(loadDebugInfo(Path, Img, Req, Progress), LoadCancelled);
  Progress.Stop = nullptr;

  // A named database is independent of companion discovery.
  Req.IDADatabasePath = Dir.path("missing.i64");
  const auto Missing = loadDebugInfo(Path, Img, Req, Progress);
  EXPECT_FALSE(Missing.Error.empty());
  EXPECT_TRUE(Announced);
}

TEST(LoadDebugInfoTest, DisabledSearchIgnoresAnAvailableMap) {
  ScratchDir Dir;
  Dir.write("probe.map", kMSVCMap);

  DebugInfoRequest Req;
  Req.Enabled = false;

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img, Req);

  EXPECT_FALSE(static_cast<bool>(R));
  EXPECT_EQ(R.Kind, DebugInfoKind::None);
}

TEST(LoadDebugInfoTest, ExplicitMapIsUsedOverTheOneBesideTheBinary) {
  ScratchDir Dir;
  Dir.write("probe.map", " Address         Publics by Value\n");
  std::filesystem::path Chosen = Dir.write("elsewhere.map", kMSVCMap);

  DebugInfoRequest Req;
  Req.MapPath = Chosen;

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img, Req);

  ASSERT_TRUE(static_cast<bool>(R));
  EXPECT_EQ(R.Path.filename().string(), "elsewhere.map");
}

// Someone who names a file wants to hear that it was the wrong one, rather
// than get a silent fallback to whatever happened to be lying around.
TEST(LoadDebugInfoTest, MissingExplicitMapIsAnErrorNotAFallback) {
  ScratchDir Dir;
  Dir.write("probe.map", kMSVCMap);

  DebugInfoRequest Req;
  Req.MapPath = Dir.path("absent.map");

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img, Req);

  EXPECT_FALSE(static_cast<bool>(R));
  EXPECT_FALSE(R.Error.empty());
}

TEST(LoadDebugInfoTest, ExplicitMapWithoutFunctionsIsAnError) {
  ScratchDir Dir;
  std::filesystem::path Empty = Dir.write("empty.map", "nothing here\n");

  DebugInfoRequest Req;
  Req.MapPath = Empty;

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img, Req);

  EXPECT_FALSE(static_cast<bool>(R));
  EXPECT_FALSE(R.Error.empty());
}

// lld-link states each input chunk as `<object>:(<section>)`, and that object
// path is free to start with a dot.  Mistaking it for the enclosing output
// section files every symbol under it as non-code, which loses the whole map
// while still looking like a successful parse.
TEST(LoadDebugInfoTest, LLDMapKeepsSymbolsUnderADotPrefixedObjectPath) {
  ScratchDir Dir;

  DebugInfoRequest Req;
  Req.MapPath = Dir.write("probe.exe.map", kCOFFLLDMap);

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img, Req);

  ASSERT_TRUE(static_cast<bool>(R));
  EXPECT_EQ(R.Kind, DebugInfoKind::Map);

  // The data symbol stays out, so tracking the output section still works.
  std::vector<FunctionSym> Funcs = R.Context->allFunctions();
  ASSERT_EQ(Funcs.size(), 2u);
  EXPECT_EQ(Funcs[0].Name, "parse_header");
  EXPECT_EQ(Funcs[1].Name, "emit_record");
}

TEST(LoadDebugInfoTest, ELFMapKeepsSymbolsUnderADotPrefixedObjectPath) {
  ScratchDir Dir;

  DebugInfoRequest Req;
  Req.MapPath = Dir.write("probe.elf.map", kELFLLDMap);

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.elf"), Img, Req);

  ASSERT_TRUE(static_cast<bool>(R));
  EXPECT_EQ(R.Kind, DebugInfoKind::Map);
  std::vector<FunctionSym> Funcs = R.Context->allFunctions();
  ASSERT_EQ(Funcs.size(), 2u);
  EXPECT_EQ(Funcs[0].Name, "parse_header");
  EXPECT_EQ(Funcs[1].Name, "emit_record");
}

TEST(LoadDebugInfoTest, ELFMapPreservesCompleteDemangledSymbolNames) {
  const llvm::StringRef Maps[] = {
      "     VMA      LMA     Size Align Out     In      Symbol\n"
      "    1000     1000       a0     1 .text\n"
      "    1000     1000       a0     1         .build with "
      "spaces/probe.o:(.text)\n"
      "    1000     1000       10     1                 demo::mix(int, long)\n"
      "    1020     1020       11     1                 operator new(unsigned "
      "long)\n"
      "    1040     1040       12     1                 "
      "demo::Box::operator=(demo::Box const&)\n"
      "    1060     1060       13     1                 (anonymous "
      "namespace)::work(int, long)\n"
      "    1080     1080       14     1                 demo::(anonymous "
      "namespace)::work(int, long)\n"
      "    3000     3000       20     1 .rodata\n"
      "    3000     3000       20     1         probe.o:(.rodata)\n"
      "    3000     3000        8     1                 demo::table\n",
      "             VMA              LMA     Size Align Out     In      "
      "Symbol\n"
      "            1000             1000 100000080     1 .text\n"
      "            1000             1000 100000080     1         .build with "
      "spaces/probe.o:(.text)\n"
      "            1000             1000       10     1                 "
      "demo::mix(int, long)\n"
      "            1020             1020       11     1                 "
      "operator new(unsigned long)\n"
      "            1040             1040       12     1                 "
      "demo::Box::operator=(demo::Box const&)\n"
      "            1060             1060       13     1                 "
      "(anonymous namespace)::work(int, long)\n"
      "            1080             1080       14     1                 "
      "demo::(anonymous namespace)::work(int, long)\n"
      "       200000000        200000000       20     1 .rodata\n"
      "       200000000        200000000       20     1         "
      "probe.o:(.rodata)\n"
      "       200000000        200000000        8     1                 "
      "demo::table\n"};
  const llvm::StringRef Names[] = {
      "demo::mix(int, long)", "operator new(unsigned long)",
      "demo::Box::operator=(demo::Box const&)",
      "(anonymous namespace)::work(int, long)",
      "demo::(anonymous namespace)::work(int, long)"};
  for (unsigned Layout = 0; Layout < 2; ++Layout) {
    SCOPED_TRACE(Layout);
    ScratchDir Dir;
    DebugInfoRequest Req;
    Req.MapPath = Dir.write("names.elf.map", Maps[Layout]);
    BinaryImage Img;
    Img.Format = BinaryFormat::ELF;
    Img.Arch = Layout == 0 ? Arch::X86 : Arch::X64;
    Img.Bits = Layout == 0 ? Bitness::Bits32 : Bitness::Bits64;
    DebugInfoResult R = loadDebugInfo(Dir.path("names.elf"), Img, Req);
    ASSERT_TRUE(static_cast<bool>(R));
    EXPECT_EQ(R.Kind, DebugInfoKind::Map);
    std::vector<FunctionSym> Funcs = R.Context->allFunctions();
    ASSERT_EQ(Funcs.size(), 5u);
    for (unsigned I = 0; I < 5; ++I) {
      EXPECT_EQ(Funcs[I].Name, Names[I].str());
      EXPECT_EQ(Funcs[I].Addr, 0x1000u + I * 0x20u);
      EXPECT_EQ(Funcs[I].Size, 0x10u + I);
    }
  }
}

TEST(LoadDebugInfoTest, ELFMapDistinguishesSymbolsFromScriptAndInputRows) {
  constexpr llvm::StringLiteral Map =
      "             VMA              LMA     Size Align Out     In      "
      "Symbol\n"
      "            1000             1000       32    16 .text\n"
      "            1000             1000       10    16         .build with "
      "spaces/first.o:(.text)\n"
      "            1000             1000       10     1                 "
      "demo::Box::operator=(demo::Box const&)\n"
      "            1010             1010        0     1         inner=.\n"
      "            1010             1010        0     1         . = ALIGN(16)\n"
      "            1010             1010        1     1         BYTE(0)\n"
      "            1020             1020       12    16         "
      "second.o:(.text)\n"
      "            1020             1020       12     1                 "
      "demo::mix(int, long)\n"
      "            1032             1032        0     1 alias=.\n"
      "            1032             1032        e     1 . = ALIGN(16)\n"
      "            2000             2000       20    16 my_data\n"
      "            2000             2000       20     1         "
      "probe.o:(my_data)\n"
      "            2000             2000        8     1                 "
      "data_symbol\n";
  ScratchDir Dir;
  DebugInfoRequest Req;
  Req.MapPath = Dir.write("rows.elf.map", Map);
  BinaryImage Img;
  Img.Format = BinaryFormat::ELF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  DebugInfoResult R = loadDebugInfo(Dir.path("rows.elf"), Img, Req);
  ASSERT_TRUE(static_cast<bool>(R));
  EXPECT_EQ(R.Kind, DebugInfoKind::Map);
  std::vector<FunctionSym> Funcs = R.Context->allFunctions();
  ASSERT_EQ(Funcs.size(), 2u);
  EXPECT_EQ(Funcs[0].Name, "demo::Box::operator=(demo::Box const&)");
  EXPECT_EQ(Funcs[0].Addr, 0x1000u);
  EXPECT_EQ(Funcs[0].Size, 0x10u);
  EXPECT_EQ(Funcs[1].Name, "demo::mix(int, long)");
  EXPECT_EQ(Funcs[1].Addr, 0x1020u);
  EXPECT_EQ(Funcs[1].Size, 0x12u);
}

TEST(LoadDebugInfoTest, MissingExplicitPDBIsAnError) {
  ScratchDir Dir;

  DebugInfoRequest Req;
  Req.PDBPath = Dir.path("absent.pdb");

  BinaryImage Img = makePEImage();
  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img, Req);

  EXPECT_FALSE(static_cast<bool>(R));
  EXPECT_FALSE(R.Error.empty());
}

// EVM and SBF carry their own metadata formats; none of DWARF, PDB, or a
// linker MAP describes either, so discovery does not go looking.
TEST(LoadDebugInfoTest, SkipsFormatsWithNoNativeDebugFile) {
  ScratchDir Dir;
  Dir.write("probe.map", kMSVCMap);

  BinaryImage Img = makePEImage();
  Img.Arch = Arch::EVM;

  DebugInfoResult R = loadDebugInfo(Dir.path("probe.exe"), Img);
  EXPECT_FALSE(static_cast<bool>(R));
}

TEST(LoadDebugInfoTest, AuthenticatesInImageDWARFAgainstLoadedSnapshot) {
  const std::filesystem::path Binary = safetyFixture("safety_cases_elf_x64");
  std::unique_ptr<Loader> Loader = Loader::create(BinaryFormat::ELF);
  ASSERT_NE(Loader, nullptr);
  llvm::Expected<BinaryImage> ImgOr = Loader->load(Binary);
  ASSERT_TRUE(static_cast<bool>(ImgOr)) << llvm::toString(ImgOr.takeError());

  DebugInfoResult R = loadDebugInfo(Binary, *ImgOr);
  ASSERT_TRUE(static_cast<bool>(R)) << R.Error;
  ASSERT_NE(R.Context, nullptr);
  EXPECT_EQ(R.Kind, DebugInfoKind::DWARF);
  EXPECT_TRUE(R.Context->hasAuthenticatedFunctionSignatures());
  EXPECT_TRUE(R.Context->hasAuthenticatedObjectExtents());
  const std::vector<FunctionSym> Functions = R.Context->allFunctions();
  const auto functionNamed = [&](llvm::StringRef Name) {
    return std::find_if(
        Functions.begin(), Functions.end(),
        [&](const FunctionSym &Function) { return Function.Name == Name; });
  };
  const auto Leaks = functionNamed("leaks_memory");
  const auto Main = functionNamed("main");
  ASSERT_NE(Leaks, Functions.end());
  ASSERT_NE(Main, Functions.end());
  EXPECT_EQ(R.Context->resolveAuthenticatedReturnValueState(Leaks->Addr).Kind,
            AuthenticatedReturnKind::NoValue);
  const AuthenticatedReturnValueState MainReturn =
      R.Context->resolveAuthenticatedReturnValueState(Main->Addr);
  EXPECT_EQ(MainReturn.Kind, AuthenticatedReturnKind::Integer);
  EXPECT_EQ(MainReturn.Size, 4u);
}

TEST(DWARFReturnContractIntegration,
     RepeatedTypeAndProvenanceAttributesFailClosed) {
  for (const DWARFReturnFixtureKind Kind :
       {DWARFReturnFixtureKind::DuplicateType,
        DWARFReturnFixtureKind::DuplicateSpecification,
        DWARFReturnFixtureKind::DuplicateAbstractOrigin}) {
    SCOPED_TRACE(static_cast<unsigned>(Kind));
    EXPECT_EQ(loadDWARFReturnFixture(Kind).Kind,
              AuthenticatedReturnKind::Unknown);
  }
}

TEST(DWARFReturnContractIntegration,
     PointerByteSizeDistinguishesAbsentFromInvalid) {
  const AuthenticatedReturnValueState Absent =
      loadDWARFReturnFixture(DWARFReturnFixtureKind::PointerSizeAbsent);
  EXPECT_EQ(Absent.Kind, AuthenticatedReturnKind::Pointer);
  EXPECT_EQ(Absent.Size, 8u);

  const AuthenticatedReturnValueState Explicit =
      loadDWARFReturnFixture(DWARFReturnFixtureKind::PointerSizeExplicit);
  EXPECT_EQ(Explicit.Kind, AuthenticatedReturnKind::Pointer);
  EXPECT_EQ(Explicit.Size, 8u);

  for (const DWARFReturnFixtureKind Kind :
       {DWARFReturnFixtureKind::PointerSizeZero,
        DWARFReturnFixtureKind::PointerSizeMalformed,
        DWARFReturnFixtureKind::PointerSizeOverflow,
        DWARFReturnFixtureKind::PointerSizeDuplicate}) {
    SCOPED_TRACE(static_cast<unsigned>(Kind));
    EXPECT_EQ(loadDWARFReturnFixture(Kind).Kind,
              AuthenticatedReturnKind::Unknown);
  }
}

TEST(DWARFReturnContractIntegration, RepeatedEncodingAndWrapperTypeFailClosed) {
  for (const DWARFReturnFixtureKind Kind :
       {DWARFReturnFixtureKind::DuplicateBaseEncoding,
        DWARFReturnFixtureKind::DuplicateWrapperType}) {
    SCOPED_TRACE(static_cast<unsigned>(Kind));
    EXPECT_EQ(loadDWARFReturnFixture(Kind).Kind,
              AuthenticatedReturnKind::Unknown);
  }
}

TEST(DWARFReturnContractIntegration,
     ReadableAttributeCannotAuthenticateATruncatedDIE) {
  EXPECT_EQ(loadDWARFReturnFixture(
                DWARFReturnFixtureKind::PointerTrailingTruncatedAttribute)
                .Kind,
            AuthenticatedReturnKind::Unknown);
}

// Go's DWARF gives a function no DW_AT_type and lists its results among its
// parameters.  Read as C's, every Go function returned nothing, and each
// call's result went unread.
TEST(DWARFGoSignatures, ARegisterABIResultIsTheReturnValue) {
  const GoDWARFFunctions Go = loadGoDWARFFixture(/*RegisterABI=*/true);
  ASSERT_NE(Go.Context, nullptr);
  EXPECT_TRUE(Go.Context->hasAuthenticatedFunctionSignatures());
  const auto State = [&](llvm::StringRef Name) {
    return Go.Context->resolveAuthenticatedReturnValueState(
        Go.ByName.at(Name.str()).Addr);
  };
  // One word comes back in the register C returns it in.
  for (const llvm::StringRef Name : {"main.one", "type:.eq.main.T"}) {
    SCOPED_TRACE(Name.str());
    const FunctionSym &Function = Go.ByName.at(Name.str());
    ASSERT_TRUE(Function.ReturnType);
    EXPECT_EQ(Function.ReturnType->Kind, NdTypeKind::Int);
    EXPECT_EQ(Function.ReturnType->Size, 8u);
    EXPECT_EQ(State(Name).Kind, AuthenticatedReturnKind::Integer);
    EXPECT_EQ(State(Name).Size, 8u);
    // The result is no parameter.
    EXPECT_EQ(Function.Params.size(), 1u);
  }
  const FunctionSym &None = Go.ByName.at("main.none");
  ASSERT_TRUE(None.ReturnType);
  EXPECT_EQ(None.ReturnType->Kind, NdTypeKind::Void);
  EXPECT_EQ(State("main.none").Kind, AuthenticatedReturnKind::NoValue);
  // Nothing is said of a result of two words or of two results, which Go
  // returns a word to a register; of an assembly routine, whose DWARF lists
  // no signature; or of a generated ABI0 wrapper, which returns on the stack.
  for (const llvm::StringRef Name :
       {"main.text", "main.two", "runtime.asm", "main.wrapped"}) {
    SCOPED_TRACE(Name.str());
    EXPECT_FALSE(Go.ByName.at(Name.str()).ReturnType);
    EXPECT_EQ(State(Name).Kind, AuthenticatedReturnKind::Unknown);
  }
  EXPECT_TRUE(Go.ByName.at("main.text").Params.empty());
  EXPECT_TRUE(Go.ByName.at("main.two").Params.empty());
}

// Go's register ABI is the compiler's: a routine of an assembly file, whose
// DWARF lists none of its parameters, and an ABI0 wrapper the compiler
// generates for assembly to call, whose inputs are on the stack, keep their
// own conventions, as all of a unit built with the stack ABI does.  Placed
// by Go's registers, the C entry `main` the runtime's assembly defines lost
// argc and argv, which arrive where C passes them.
TEST(DWARFGoSignatures, OnlyCompiledGoCodeTakesGoRegisters) {
  const GoDWARFFunctions Go = loadGoDWARFFixture(/*RegisterABI=*/true);
  ASSERT_NE(Go.Context, nullptr);
  for (const char *Name : {"main.one", "main.none", "type:.eq.main.T"})
    EXPECT_EQ(Go.ByName.at(Name).CallConv, DebugCallConv::GoRegisterABI)
        << Name;
  for (const char *Name : {"runtime.asm", "main.wrapped"})
    EXPECT_NE(Go.ByName.at(Name).CallConv, DebugCallConv::GoRegisterABI)
        << Name;
  const GoDWARFFunctions ABI0 = loadGoDWARFFixture(/*RegisterABI=*/false);
  ASSERT_NE(ABI0.Context, nullptr);
  EXPECT_NE(ABI0.ByName.at("main.one").CallConv, DebugCallConv::GoRegisterABI);
}

TEST(DWARFGoSignatures, AResultListedTwiceIsOneResult) {
  // A deferring function's DWARF lists each result again for the copy its
  // deferred calls may change: Go returns it once, in its register.
  const GoDWARFFunctions Go = loadGoDWARFFixture(/*RegisterABI=*/true);
  ASSERT_NE(Go.Context, nullptr);
  const auto Results = [&](const char *Name) {
    return Go.Context->resolveGoRegisterResults(Go.ByName.at(Name).Addr);
  };
  const auto Two = Results("main.two");
  ASSERT_TRUE(Two);
  EXPECT_EQ(Two->Integer, (std::vector<uint16_t>{8, 8}));
  const auto Twice = Results("main.twice");
  ASSERT_TRUE(Twice);
  EXPECT_EQ(Twice->Integer, (std::vector<uint16_t>{8, 8}));
  EXPECT_TRUE(Twice->Floating.empty());
  // A repeat of another type says nothing certain of the results, and
  // neither does a record of 16 bytes whose members the DWARF leaves out.
  EXPECT_FALSE(Results("main.clash"));
  EXPECT_FALSE(Results("main.text"));
}

TEST(DWARFGoSignatures, EqualInputAndFrameSizesHaveDistinctResultRegisters) {
  const GoDWARFFunctions Go = loadGoDWARFFixture(/*RegisterABI=*/true);
  ASSERT_NE(Go.Context, nullptr);
  for (const auto &[Name, Results] :
       {std::pair{"main.onlyStack", 0u}, std::pair{"main.mixedOne", 1u},
        std::pair{"main.mixedTwo", 2u}}) {
    SCOPED_TRACE(Name);
    const va_t Entry = Go.ByName.at(Name).Addr;
    const auto Layout = Go.Context->resolveGoMixedResultLayout(Entry);
    ASSERT_TRUE(Layout);
    EXPECT_EQ(Layout->RegisterInputs, (std::vector<uint16_t>{8, 8}));
    EXPECT_EQ(Layout->PointerInputs, (std::vector<bool>{false, true}));
    EXPECT_EQ(Layout->RegisterResults, (std::vector<uint16_t>(Results, 8)));
    EXPECT_EQ(Layout->StackResultOffset, 0u);
    EXPECT_EQ(Layout->StackResultBytes, 184u);
    EXPECT_EQ(Layout->ArgumentFrameBytes, 200u);
    EXPECT_FALSE(Go.Context->resolveGoMixedResultLayout(Entry + 1));
  }
  EXPECT_FALSE(Go.Context->resolveGoMixedResultLayout(
      Go.ByName.at("main.floatAggregate").Addr));
  const GoDWARFFunctions ABI0 = loadGoDWARFFixture(/*RegisterABI=*/false);
  ASSERT_NE(ABI0.Context, nullptr);
  EXPECT_FALSE(ABI0.Context->resolveGoMixedResultLayout(
      ABI0.ByName.at("main.mixedOne").Addr));
}

TEST(DWARFGoSignatures, AStackABIFunctionReturnsNoRegisterValue) {
  const GoDWARFFunctions Go = loadGoDWARFFixture(/*RegisterABI=*/false);
  ASSERT_NE(Go.Context, nullptr);
  // Before the register ABI, Go returned every result on the stack.
  for (const llvm::StringRef Name : {"main.one", "main.text", "runtime.asm"}) {
    SCOPED_TRACE(Name.str());
    const FunctionSym &Function = Go.ByName.at(Name.str());
    ASSERT_TRUE(Function.ReturnType);
    EXPECT_EQ(Function.ReturnType->Kind, NdTypeKind::Void);
    EXPECT_EQ(
        Go.Context->resolveAuthenticatedReturnValueState(Function.Addr).Kind,
        AuthenticatedReturnKind::NoValue);
  }
  EXPECT_EQ(Go.ByName.at("main.one").Params.size(), 1u);
  EXPECT_TRUE(Go.ByName.at("main.text").Params.empty());
}

TEST(LoadDebugInfoTest,
     CheckedInNoUUIDDSYMDoesNotAuthenticateSemanticCapabilities) {
  // This reproducible fixture is intentionally linked with -no_uuid.  Its
  // adjacent dSYM still supplies useful names and lines, but cannot prove that
  // its types or object extents belong to the exact loaded image.
  const auto Binary = companionFixture("companion-no-uuid.dylib");
  std::unique_ptr<Loader> Loader = Loader::create(BinaryFormat::MachO);
  ASSERT_NE(Loader, nullptr);
  llvm::Expected<BinaryImage> ImgOr = Loader->load(Binary);
  ASSERT_TRUE(static_cast<bool>(ImgOr)) << llvm::toString(ImgOr.takeError());
  EXPECT_TRUE(ImgOr->DynInfo.UUID.empty());

  DebugInfoResult R = loadDebugInfo(Binary, *ImgOr);
  ASSERT_TRUE(static_cast<bool>(R)) << R.Error;
  ASSERT_NE(R.Context, nullptr);
  EXPECT_EQ(R.Kind, DebugInfoKind::DWARF);
  EXPECT_TRUE(R.Context->hasInfo());
  EXPECT_FALSE(R.Context->hasAuthenticatedFunctionSignatures());
  EXPECT_FALSE(R.Context->hasAuthenticatedObjectExtents());
  const std::vector<FunctionSym> Functions = R.Context->allFunctions();
  const auto Named = std::find_if(Functions.begin(), Functions.end(),
                                  [](const FunctionSym &Function) {
                                    return Function.Name == "named_by_dwarf";
                                  });
  ASSERT_NE(Named, Functions.end());
  EXPECT_EQ(R.Context->resolveAuthenticatedReturnValueState(Named->Addr).Kind,
            AuthenticatedReturnKind::Unknown);
}

TEST(LoadDebugInfoTest, FileReplacementCannotAuthenticateStaleImageSnapshot) {
  const std::filesystem::path Original = safetyFixture("safety_cases_elf_x64");
  const std::filesystem::path Replacement =
      safetyFixture("safety_cases_elf_arm64");
  ScratchDir Dir;
  const std::filesystem::path Probe = Dir.path("probe");
  ASSERT_TRUE(std::filesystem::copy_file(Original, Probe));

  std::unique_ptr<Loader> Loader = Loader::create(BinaryFormat::ELF);
  ASSERT_NE(Loader, nullptr);
  llvm::Expected<BinaryImage> ImgOr = Loader->load(Probe);
  ASSERT_TRUE(static_cast<bool>(ImgOr)) << llvm::toString(ImgOr.takeError());

  ASSERT_TRUE(std::filesystem::copy_file(
      Replacement, Probe, std::filesystem::copy_options::overwrite_existing));
  DebugInfoResult R = loadDebugInfo(Probe, *ImgOr);
  ASSERT_TRUE(static_cast<bool>(R)) << R.Error;
  ASSERT_NE(R.Context, nullptr);
  EXPECT_EQ(R.Kind, DebugInfoKind::DWARF);
  EXPECT_FALSE(R.Context->hasAuthenticatedFunctionSignatures());
  EXPECT_FALSE(R.Context->hasAuthenticatedObjectExtents());
  const std::vector<FunctionSym> Functions = R.Context->allFunctions();
  ASSERT_FALSE(Functions.empty());
  EXPECT_EQ(
      R.Context->resolveAuthenticatedReturnValueState(Functions.front().Addr)
          .Kind,
      AuthenticatedReturnKind::Unknown);
}

TEST(ELFObjectExtentProducer,
     PublishesOnlySizedObjectsWhollyInsideAllocatedSectionsAsStorage) {
  ScratchDir Dir;
  const std::filesystem::path Binary =
      Dir.writeBytes("objects.o", makeELFObjectExtentFixture());
  std::unique_ptr<Loader> Loader = Loader::create(BinaryFormat::ELF);
  ASSERT_NE(Loader, nullptr);
  llvm::Expected<BinaryImage> ImgOr = Loader->load(Binary);
  ASSERT_TRUE(static_cast<bool>(ImgOr)) << llvm::toString(ImgOr.takeError());

  ASSERT_EQ(ImgOr->ExactDataObjects.size(), 1u);
  const ExactDataObjectExtent &Extent = ImgOr->ExactDataObjects.front();
  EXPECT_EQ(Extent.Base, 0u);
  EXPECT_EQ(Extent.Size, 8u);
  EXPECT_EQ(Extent.Evidence, ExactDataObjectEvidence::ELFObjectSymbol);
  EXPECT_EQ(Extent.Precision, ExactDataObjectPrecision::Storage);
}

TEST(LoadDebugInfoTest, ExplicitDwarfCompanionKeepsCompanionTrust) {
  ScratchDir Dir;
  DebugInfoRequest Req;
  Req.DWARFPath = Dir.writeBytes(
      "provided.debug",
      makeELFDWARFReturnFixture(DWARFReturnFixtureKind::PointerSizeExplicit));
  const auto Binary = Dir.writeBytes("main.elf", makeELFObjectExtentFixture());
  auto Img = loadBinary(Binary);
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  auto Result = loadDebugInfo(Binary, *Img, Req);
  ASSERT_TRUE(static_cast<bool>(Result)) << Result.Error;
  EXPECT_EQ(Result.Kind, DebugInfoKind::DWARF);
  EXPECT_EQ(Result.Path, Req.DWARFPath);
  EXPECT_FALSE(Result.Context->hasAuthenticatedFunctionSignatures());
  EXPECT_FALSE(Result.Context->hasAuthenticatedObjectExtents());
  EXPECT_FALSE(Result.Context->allFunctions().empty());
}

TEST(LoadDebugInfoTest, MissingExplicitDwarfDoesNotFallBackToAValidMap) {
  ScratchDir Dir;
  DebugInfoRequest Req;
  Req.DWARFPath = Dir.path("missing.debug");
  Dir.write("probe.map", kELFLLDMap);
  BinaryImage Img;
  Img.Format = BinaryFormat::ELF;
  auto Result = loadDebugInfo(Dir.path("probe.elf"), Img, Req);
  EXPECT_FALSE(static_cast<bool>(Result));
  EXPECT_NE(Result.Error.find("DWARF file not found"), std::string::npos);
}

TEST(DebugInfoKindNameTest, NamesEveryKind) {
  EXPECT_STREQ(debugInfoKindName(DebugInfoKind::None), "none");
  EXPECT_STREQ(debugInfoKindName(DebugInfoKind::DWARF), "dwarf");
  EXPECT_STREQ(debugInfoKindName(DebugInfoKind::PDB), "pdb");
  EXPECT_STREQ(debugInfoKindName(DebugInfoKind::Map), "map");
}

/// Two functions in parts, as GCC's hot/cold partitioning emits them. The
/// DW_AT_ranges of `relay` list the part it is entered at first, though the
/// linker placed its cold part lower; the DW_AT_entry_pc of `entered` states
/// its entry, in its second part.
std::vector<uint8_t> makeELFDWARFSplitFunctionFixture() {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev, Info, Ranges;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[Attr, Form] : Attributes)
          appendAttributeSpec(Abbrev, Attr, Form);
        Abbrev.insert(Abbrev.end(), {0, 0});
      };
  declare(1, DW_TAG_compile_unit, true,
          {{DW_AT_language, DW_FORM_data2}, {DW_AT_low_pc, DW_FORM_addr}});
  declare(2, DW_TAG_subprogram, false,
          {{DW_AT_name, DW_FORM_string}, {DW_AT_ranges, DW_FORM_sec_offset}});
  declare(3, DW_TAG_subprogram, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_ranges, DW_FORM_sec_offset},
           {DW_AT_entry_pc, DW_FORM_addr}});
  Abbrev.push_back(0);
  const auto name = [&](llvm::StringRef Name) {
    Info.insert(Info.end(), Name.begin(), Name.end());
    Info.push_back(0);
  };
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(8);
  appendULEB(Info, 1);
  appendU16LE(Info, DW_LANG_C99);
  appendU64LE(Info, 0);
  appendULEB(Info, 2);
  name("relay");
  appendU32LE(Info, 0);
  appendULEB(Info, 3);
  name("entered");
  appendU32LE(Info, 48);
  appendU64LE(Info, 0x100e);
  Info.push_back(0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));
  for (const uint64_t Bound : {0x1008, 0x100c, 0x1000, 0x1004, 0, 0, 0x1004,
                               0x1008, 0x100c, 0x1010, 0, 0})
    appendU64LE(Ranges, Bound);
  return makeELFWithDWARFFor<llvm::object::ELF64LE>(
      Abbrev, Info, llvm::ELF::EM_X86_64, {}, Ranges);
}

// Each function is entered where its DWARF says, and spans the part it is
// entered at; an address of another part is in the function and begins
// none, so it takes no name of its own.
TEST(DWARFFunctionEntries, AFunctionInPartsIsEnteredWhereItsDWARFSays) {
  ScratchDir Dir;
  const std::vector<uint8_t> Bytes = makeELFDWARFSplitFunctionFixture();
  const std::filesystem::path Binary = Dir.writeBytes("split.elf", Bytes);
  const std::unique_ptr<DWARFDebugContext> Context = DWARFDebugContext::load(
      Binary, BinaryFormat::ELF, DWARFLoadTrust::InImage, Bytes);
  ASSERT_NE(Context, nullptr);
  std::map<std::string, std::pair<va_t, uint64_t>> Entries;
  for (const FunctionSym &Function : Context->allFunctions())
    Entries[Function.Name] = {Function.Addr, Function.Size};
  EXPECT_EQ(Entries["relay"], std::make_pair(va_t(0x1008), uint64_t(4)));
  EXPECT_EQ(Entries["entered"], std::make_pair(va_t(0x100e), uint64_t(2)));
  const std::optional<FunctionSym> Cold = Context->resolveFunction(0x1000);
  ASSERT_TRUE(Cold.has_value());
  EXPECT_EQ(Cold->Addr, va_t(0x1008));
  EXPECT_EQ(Context->functionName(0x1000), std::nullopt);
  EXPECT_EQ(Context->functionName(0x1008), std::optional<std::string>("relay"));
}

TEST(DWARFSubprogramExtentRegistry,
     OverlapAcrossCompileUnitsIsStickyAndOrderIndependent) {
  using dwarf_loader_detail::SubprogramExtentRegistry;
  using dwarf_loader_detail::SubprogramRange;
  const std::array<SubprogramRange, 1> First = {{{0x1000, 0x1020}}};
  const std::array<SubprogramRange, 1> Second = {{{0x1010, 0x1030}}};
  for (const bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    SubprogramExtentRegistry Registry;
    if (Reverse) {
      Registry.insert(0x1010, Second);
      Registry.insert(0x1000, First);
    } else {
      Registry.insert(0x1000, First);
      Registry.insert(0x1010, Second);
    }
    EXPECT_TRUE(Registry.isAmbiguous(0x1000));
    EXPECT_TRUE(Registry.isAmbiguous(0x1010));
  }
}

TEST(DWARFSubprogramExtentRegistry, SameEntryDifferentExtentsIsAmbiguous) {
  using dwarf_loader_detail::SubprogramExtentRegistry;
  using dwarf_loader_detail::SubprogramRange;
  const std::array<SubprogramRange, 1> Short = {{{0x1000, 0x1010}}};
  const std::array<SubprogramRange, 1> Long = {{{0x1000, 0x1040}}};
  SubprogramExtentRegistry Registry;
  Registry.insert(0x1000, Short);
  Registry.insert(0x1000, Long);
  EXPECT_TRUE(Registry.isAmbiguous(0x1000));
}

TEST(DWARFSubprogramExtentRegistry, DuplicateSameExtentIsStickyAmbiguous) {
  using dwarf_loader_detail::SubprogramExtentRegistry;
  using dwarf_loader_detail::SubprogramRange;
  const std::array<SubprogramRange, 1> Range = {{{0x1000, 0x1010}}};
  SubprogramExtentRegistry Registry;
  Registry.insert(0x1000, Range);
  Registry.insert(0x1000, Range);
  EXPECT_TRUE(Registry.isAmbiguous(0x1000));
}

TEST(DWARFSubprogramExtentRegistry, SweepMatchesOverlapPolicyAfterMerging) {
  using dwarf_loader_detail::SubprogramExtentRegistry;
  using Range = dwarf_loader_detail::SubprogramRange;
  struct Die {
    va_t Entry;
    std::vector<Range> Ranges;
  };
  std::mt19937 Random(42);
  std::vector<Die> Dies;
  SubprogramExtentRegistry Registry, Other;
  for (unsigned I = 0; I < 256; ++I) {
    Die D{Random() % 1024, {}};
    for (unsigned J = 0, N = Random() % 4; J < N; ++J) {
      va_t Begin = Random() % 4096;
      D.Ranges.emplace_back(Begin, Begin + Random() % 32);
    }
    (I < 128 ? Registry : Other).insert(D.Entry, D.Ranges);
    Dies.push_back(D);
  }
  Registry.append(std::move(Other));
  Registry.finalize();
  for (const Die &D : Dies) {
    bool Expected = false;
    // All DIEs at an entry share its ambiguity. Compare the external policy,
    // not the interval index's component algorithm.
    for (const Die &Owner : Dies) {
      if (Owner.Entry != D.Entry)
        continue;
      Expected |= Owner.Ranges.empty();
      for (const Range &R : Owner.Ranges)
        Expected |= R.first >= R.second;
      for (const Die &Candidate : Dies) {
        if (&Owner == &Candidate)
          continue;
        Expected |= Owner.Entry == Candidate.Entry;
        for (const Range &A : Owner.Ranges)
          for (const Range &B : Candidate.Ranges)
            Expected |= A.first < B.second && B.first < A.second;
      }
    }
    EXPECT_EQ(Registry.isAmbiguous(D.Entry), Expected) << D.Entry;
  }
  const std::array<Range, 1> Fresh = {{{0x100000, 0x100010}}};
  Registry.insert(0x100000, Fresh);
  EXPECT_FALSE(Registry.isAmbiguous(0x100000));
  Registry.insert(0x100000, Fresh);
  EXPECT_TRUE(Registry.isAmbiguous(0x100000));
}

TEST(DWARFSourceTypes, ComplexResultsKeepIdentityWithoutGuessingExtendedTypes) {
  ScratchDir Dir;
  for (const bool CFamily : {false, true})
    for (const auto &[Name, Size, Component] :
         {std::tuple{"complex float", 8u, 4u},
          std::tuple{"complex double", 16u, 8u},
          std::tuple{"complex long double", 16u, 0u},
          std::tuple{"complex long double", 32u, 0u}}) {
      SCOPED_TRACE(Name);
      SCOPED_TRACE(CFamily);
      const auto Bytes = makeELFDWARFComplexFixture(Name, Size, CFamily);
      auto Context = DWARFDebugContext::load(
          Dir.writeBytes("complex.elf", Bytes), BinaryFormat::ELF,
          DWARFLoadTrust::InImage, Bytes);
      ASSERT_TRUE(Context);
      const auto Function = Context->resolveFunction(0x1000);
      ASSERT_TRUE(Function && Function->ReturnType);
      EXPECT_EQ(Function->ReturnType->Size, Size);
      EXPECT_EQ(sourceComplexComponentBytes(Function->ReturnType),
                CFamily ? Component : 0u);
      if (CFamily && Component)
        EXPECT_TRUE(equalSourceTypes(Function->ReturnType,
                                     NdType::makeComplex(Component)));
      else
        EXPECT_FALSE(
            equalSourceTypes(Function->ReturnType, Function->ReturnType));
    }
}

TEST(DWARFSourceTypes, AnArrayHasEveryDimensionAndNoCutSize) {
  // The bytes of each type from the outside in. One of more than a type can
  // state is of unknown size, not of what remains of it in 16 bits.
  struct {
    StatedArray Array;
    const char *Shape;
    uint64_t Bytes;
  } const Cases[] = {
      {{4, {}}, "4", 4},
      {{4, {7}}, "28: 7 of 4", 28},
      {{4, {3, 4}}, "48: 3 of 16: 4 of 4", 48},
      {{2, {2, 3, 4}}, "48: 2 of 24: 3 of 8: 4 of 2", 48},
      {{4, {20000, 4}}, "0: 20000 of 16: 4 of 4", 320000},
      {{1, {65535}}, "65535: 65535 of 1", 65535},
      {{1, {70000}}, "0: 70000 of 1", 70000},
      {{70000, {}}, "0", 70000},
      {{70000, {3, 2}}, "0: 3 of 0: 2 of 0", 420000},
      // One that states no extent has no known place to end.
      {{4, {std::nullopt}}, nullptr, 0},
      {{4, {std::nullopt, 4}}, nullptr, 0},
      {{4, {4, std::nullopt}}, nullptr, 0},
      // Nor does one whose elements lie apart.
      {{4, {4}, /*LiesApart=*/true}, nullptr, 0},
      // The product of these is no number of 64 bits.
      {{70000, {UINT32_MAX, UINT32_MAX, UINT32_MAX}}, nullptr, 0},
  };
  std::vector<StatedArray> Arrays;
  for (const auto &Case : Cases)
    Arrays.push_back(Case.Array);
  const std::vector<uint8_t> Bytes = makeELFDWARFArraysFixture(Arrays);
  ScratchDir Dir;
  const auto Context = DWARFDebugContext::load(
      Dir.writeBytes("arrays.elf", Bytes), BinaryFormat::ELF,
      DWARFLoadTrust::InImage, Bytes);
  ASSERT_TRUE(Context);
  std::map<va_t, DataObjectSym> Objects;
  for (DataObjectSym &Object : Context->allDataObjects())
    Objects[Object.Addr] = Object;
  const auto Shape = [](TypeRef Type) {
    std::string Text = std::to_string(Type->Size);
    for (; Type->Kind == NdTypeKind::Array; Type = Type->ElemType)
      Text += ": " + std::to_string(Type->ArrayCount) + " of " +
              std::to_string(Type->ElemType->Size);
    return Text;
  };
  va_t Place = 0x2000;
  for (const auto &Case : Cases) {
    SCOPED_TRACE(Place);
    const auto Object = Objects.find(Place);
    Place += 0x10;
    ASSERT_EQ(Object != Objects.end(), Case.Shape != nullptr);
    if (!Case.Shape)
      continue;
    ASSERT_TRUE(Object->second.Type);
    EXPECT_EQ(Shape(Object->second.Type), Case.Shape);
    EXPECT_EQ(Object->second.Size, Case.Bytes);
  }
}

TEST(DWARFSourceTypes, AnArrayBeginsAtTheFirstIndexOfItsLanguage) {
  // The inner dimension states its last index alone, 3. C and Rust count to it
  // from zero, Ada and Fortran from one.
  using namespace llvm::dwarf;
  const std::pair<uint16_t, uint32_t> Cases[] = {{DW_LANG_C99, 4},
                                                 {DW_LANG_Rust, 4},
                                                 {DW_LANG_Ada95, 3},
                                                 {DW_LANG_Fortran90, 3}};
  for (const auto &[Language, Elements] : Cases) {
    SCOPED_TRACE(Language);
    const std::vector<uint8_t> Bytes =
        makeELFDWARFArraysFixture({StatedArray{4, {3, 4}}}, Language);
    ScratchDir Dir;
    const auto Context = DWARFDebugContext::load(
        Dir.writeBytes("arrays.elf", Bytes), BinaryFormat::ELF,
        DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context);
    const auto Object = Context->resolveDataObject(0x2000);
    ASSERT_TRUE(Object && Object->Type && Object->Type->ElemType);
    EXPECT_EQ(Object->Type->ElemType->ArrayCount, Elements);
    EXPECT_EQ(Object->Size, 3u * Elements * 4u);
  }
}

TEST(DWARFSourceTypes, ReferencesPreserveQualifiedRecordIdentity) {
  ScratchDir Dir;
  for (auto Kind : {DWARFReturnFixtureKind::RecordReference,
                    DWARFReturnFixtureKind::RecordRvalueReference}) {
    const auto Bytes = makeELFDWARFReturnFixture(Kind);
    const auto Path = Dir.writeBytes("reference.elf", Bytes);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context);
    auto Function = Context->resolveFunction(0x1000);
    ASSERT_TRUE(Function && Function->ReturnType);
    EXPECT_EQ(Function->ReturnType->Kind, NdTypeKind::Ptr);
    const auto &Record = Function->ReturnType->Pointee;
    ASSERT_TRUE(Record);
    EXPECT_EQ(Record->Kind, NdTypeKind::Struct);
    EXPECT_EQ(Record->SourceName, "Demo::Widget<int>");
    EXPECT_EQ(Record->Size, 16);
  }
}

TEST(DWARFSourceTypes, NaturalRecordGraphsKeepRootKindsAndTargetPointerWidth) {
  ScratchDir Dir;
  for (unsigned PointerBytes : {4, 8})
    for (bool Little : {false, true})
      for (auto Kind : {RecordValueFixture::Pointer, RecordValueFixture::Double,
                        RecordValueFixture::NestedDouble,
                        RecordValueFixture::ArrayDouble}) {
        SCOPED_TRACE(::testing::Message()
                     << PointerBytes << ':' << Little << ':' << unsigned(Kind));
        const auto Bytes = makeMIPSDWARFRecordValue(PointerBytes, Little, Kind);
        const auto Context = DWARFDebugContext::load(
            Dir.writeBytes("record.elf", Bytes), BinaryFormat::ELF,
            DWARFLoadTrust::InImage, Bytes);
        ASSERT_TRUE(Context);
        const auto Function = Context->resolveFunction(0x1000);
        ASSERT_TRUE(Function && Function->ReturnType);
        ASSERT_EQ(Function->Params.size(), 1u);
        const auto &Result = Function->ReturnType;
        ASSERT_FALSE(Result->Fields.empty());
        EXPECT_EQ(Result->Passing, NdRecordPassing::ByValue);
        const auto ExpectedKind =
            Kind == RecordValueFixture::Pointer        ? NdTypeKind::Ptr
            : Kind == RecordValueFixture::Double       ? NdTypeKind::Float
            : Kind == RecordValueFixture::NestedDouble ? NdTypeKind::Struct
                                                       : NdTypeKind::Array;
        EXPECT_EQ(Result->Fields[0]->Kind, ExpectedKind);
        if (Kind == RecordValueFixture::Pointer) {
          EXPECT_EQ(Result->Fields[0]->Size, PointerBytes);
          EXPECT_EQ(Result->FieldOffsets[1], PointerBytes);
        }
        const Arch A = PointerBytes == 4
                           ? (Little ? Arch::MIPS64N32EL : Arch::MIPS64N32)
                           : (Little ? Arch::MIPS64EL : Arch::MIPS64);
        const auto Placement = mips::placeRecordCall(
            A, BinaryFormat::ELF, Result, {Function->Params[0].second});
        ASSERT_TRUE(Placement);
        EXPECT_EQ(Placement->Arguments.Parameters[0][0].Location.Kind,
                  Kind == RecordValueFixture::Double
                      ? SourceABICarrierKind::FloatingRegister
                      : SourceABICarrierKind::IntegerRegister);
      }
}

TEST(DWARFSourceTypes, MixedUnionRequiresDeclaredAlignmentForValueCalls) {
  ScratchDir Dir;
  for (unsigned Width : {4, 8})
    for (bool Little : {false, true})
      for (auto Kind : {RecordValueFixture::MixedUnion,
                        RecordValueFixture::MixedUnionNoAlignment}) {
        SCOPED_TRACE(::testing::Message() << Width << Little << unsigned(Kind));
        const auto Bytes = makeMIPSDWARFRecordValue(Width, Little, Kind);
        const auto Context = DWARFDebugContext::load(
            Dir.writeBytes("union.elf", Bytes), BinaryFormat::ELF,
            DWARFLoadTrust::InImage, Bytes);
        ASSERT_TRUE(Context);
        const auto Function = Context->resolveFunction(0x1000);
        ASSERT_TRUE(Function && Function->ReturnType);
        ASSERT_EQ(Function->Params.size(), 1u);
        const auto &R = Function->ReturnType;
        const auto &P = Function->Params.front().second;
        ASSERT_TRUE(P);
        EXPECT_TRUE(R->IsUnion);
        EXPECT_TRUE(P->IsUnion);
        if (Kind == RecordValueFixture::MixedUnionNoAlignment) {
          EXPECT_TRUE(R->Fields.empty());
          EXPECT_TRUE(P->Fields.empty());
          continue;
        }
        ASSERT_EQ(R->Fields.size(), 1u);
        ASSERT_EQ(P->Fields.size(), 1u);
        EXPECT_EQ(R->Fields.front()->Kind, NdTypeKind::Int);
        EXPECT_EQ(R->Fields.front()->Size, 8);
        ASSERT_EQ(P->FieldDisplayTypes.size(), 2u);
        ASSERT_EQ(R->FieldDisplayTypes.size(), 2u);
        EXPECT_NE(R->FieldDisplayTypes[0].get(), P->FieldDisplayTypes[0].get());
        EXPECT_NE(R->FieldDisplayTypes[1].get(), P->FieldDisplayTypes[1].get());
      }
}

TEST(DWARFSourceTypes, RepeatedRecordDIEKeepsMutableSignatureTypesIndependent) {
  ScratchDir Dir;
  for (unsigned PointerBytes : {4, 8}) {
    for (bool Little : {false, true}) {
      SCOPED_TRACE(::testing::Message() << PointerBytes << ':' << Little);
      const auto Bytes = makeMIPSDWARFRecordValue(
          PointerBytes, Little, RecordValueFixture::ArrayDouble);
      const auto Context = DWARFDebugContext::load(
          Dir.writeBytes("shared.elf", Bytes), BinaryFormat::ELF,
          DWARFLoadTrust::InImage, Bytes);
      ASSERT_TRUE(Context);
      const auto Function = Context->resolveFunction(0x1000);
      ASSERT_TRUE(Function && Function->ReturnType);
      ASSERT_EQ(Function->Params.size(), 1u);
      const auto &Result = Function->ReturnType;
      const auto &Param = Function->Params.front().second;
      ASSERT_TRUE(Param);
      ASSERT_EQ(Result->Fields.size(), 1u);
      ASSERT_EQ(Param->Fields.size(), 1u);
      ASSERT_TRUE(Result->Fields.front()->ElemType);
      ASSERT_TRUE(Param->Fields.front()->ElemType);
      ASSERT_EQ(Param->Fields.front()->ElemType->Kind, NdTypeKind::Float);
      Param->Fields.front()->ElemType->SourceName = "parameter_element";
      EXPECT_TRUE(Result->Fields.front()->ElemType->SourceName.empty());
      ASSERT_EQ(Result->ScalarLeaves.size(), 1u);
      ASSERT_EQ(Param->ScalarLeaves.size(), 1u);
      EXPECT_TRUE(Param->ScalarLeaves.front().Floating);
      EXPECT_EQ(Param->ScalarLeaves.front().Size, Result->Size);
    }
  }
}

TEST(DWARFSourceTypes, PartialOrOverlappingRecordsCannotBecomeCompleteValues) {
  ScratchDir Dir;
  for (unsigned PointerBytes : {4, 8})
    for (bool Little : {false, true})
      for (auto Kind :
           {RecordValueFixture::NestedUnion, RecordValueFixture::MissingType,
            RecordValueFixture::MissingOffset,
            RecordValueFixture::MissingEncoding, RecordValueFixture::Packed,
            RecordValueFixture::MissingArrayBound,
            RecordValueFixture::WrongPointerWidth,
            RecordValueFixture::OversizedRecord,
            RecordValueFixture::OversizedScalar,
            RecordValueFixture::RecursiveValue,
            RecordValueFixture::DuplicateSize,
            RecordValueFixture::DuplicateOffset}) {
        SCOPED_TRACE(::testing::Message()
                     << PointerBytes << ':' << Little << ':' << unsigned(Kind));
        const auto Bytes = makeMIPSDWARFRecordValue(PointerBytes, Little, Kind);
        const auto Context = DWARFDebugContext::load(
            Dir.writeBytes("incomplete.elf", Bytes), BinaryFormat::ELF,
            DWARFLoadTrust::InImage, Bytes);
        ASSERT_TRUE(Context);
        const auto Function = Context->resolveFunction(0x1000);
        ASSERT_TRUE(Function && Function->ReturnType);
        EXPECT_TRUE(Function->ReturnType->Fields.empty());
        ASSERT_EQ(Function->Params.size(), 1u);
        ASSERT_TRUE(Function->Params[0].second);
        EXPECT_TRUE(Function->Params[0].second->Fields.empty());
      }
}

TEST(DWARFSourceTypes, CallbackSignaturesUseTheSharedFunctionTypeContract) {
  ScratchDir Dir;
  for (unsigned PointerBytes : {4, 8}) {
    SCOPED_TRACE(PointerBytes);
    const auto Bytes = makeELFDWARFCallbackFixture(PointerBytes);
    const auto Path = Dir.writeBytes("callback.elf", Bytes);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context);
    const auto Function = Context->resolveFunction(0x1000);
    ASSERT_TRUE(Function && Function->ReturnType);
    const TypeRef &Pointer = Function->ReturnType;
    ASSERT_EQ(Pointer->Kind, NdTypeKind::Ptr);
    EXPECT_EQ(Pointer->Size, PointerBytes);
    ASSERT_TRUE(Pointer->Pointee);
    EXPECT_EQ(Pointer->Pointee->Kind, NdTypeKind::Func);
    EXPECT_EQ(Pointer->Pointee->Size, 0);
    EXPECT_TRUE(equalSourceTypes(
        Pointer->Pointee,
        NdType::makeFunc(NdType::makeInt(4), {NdType::makeFloat(4)})));
  }
}

TEST(DWARFSourceTypes, CallbackEllipsisAndMissingParametersAreNotGuessed) {
  ScratchDir Dir;
  for (bool MissingParameter : {false, true}) {
    const auto Bytes = makeELFDWARFCallbackFixture(8, true, MissingParameter);
    const auto Path = Dir.writeBytes("callback.elf", Bytes);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context);
    const auto Function = Context->resolveFunction(0x1000);
    ASSERT_TRUE(Function && Function->ReturnType);
    const TypeRef &Callback = Function->ReturnType->Pointee;
    ASSERT_TRUE(Callback);
    EXPECT_TRUE(Callback->FunctionVariadic);
    ASSERT_EQ(Callback->ParamTypes.size(), 1u);
    EXPECT_EQ(bool(Callback->ParamTypes.front()), !MissingParameter);
    // A declaration of a variadic callback does not certify a fixed call ABI.
    EXPECT_FALSE(equalSourceTypes(Callback, Callback));
  }
}

TEST(DWARFSourceTypes, CallbackVectorsAreValuesRatherThanArrays) {
  ScratchDir Dir;
  const auto Bytes = makeELFDWARFCallbackFixture(8, false, false, {}, true);
  auto Context = DWARFDebugContext::load(Dir.writeBytes("vector.elf", Bytes),
                                         BinaryFormat::ELF,
                                         DWARFLoadTrust::InImage, Bytes);
  ASSERT_TRUE(Context);
  const auto Function = Context->resolveFunction(0x1000);
  ASSERT_TRUE(Function && Function->ReturnType &&
              Function->ReturnType->Pointee);
  const auto Callback = Function->ReturnType->Pointee;
  ASSERT_TRUE(Callback->RetType);
  ASSERT_EQ(Callback->ParamTypes.size(), 1u);
  for (const auto &Vector : {Callback->RetType, Callback->ParamTypes.front()}) {
    ASSERT_TRUE(Vector);
    EXPECT_EQ(Vector->Kind, NdTypeKind::Vector);
    EXPECT_EQ(Vector->Size, 16);
    EXPECT_EQ(Vector->ArrayCount, 4u);
    ASSERT_TRUE(Vector->ElemType);
    EXPECT_EQ(Vector->ElemType->Kind, NdTypeKind::Float);
    EXPECT_EQ(Vector->ElemType->Size, 4);
    EXPECT_FALSE(equalSourceTypes(Vector, Vector));
  }
}

// int64_t is long on LP64, so a lane the source declares long long keeps
// its spelling: a vector of int64_t is another type than the source's.
// long, four bytes on LLP64, keeps the fixed width.
TEST(DWARFSourceTypes, LongLongLanesKeepTheirSpelling) {
  ScratchDir Dir;
  const auto Bytes = makeELFDWARFLongLongFixture();
  auto Context = DWARFDebugContext::load(Dir.writeBytes("longlong.elf", Bytes),
                                         BinaryFormat::ELF,
                                         DWARFLoadTrust::InImage, Bytes);
  ASSERT_TRUE(Context);
  const auto Function = Context->resolveFunction(0x1000);
  ASSERT_TRUE(Function && Function->ReturnType &&
              Function->ReturnType->Pointee);
  const auto Callback = Function->ReturnType->Pointee;
  ASSERT_TRUE(Callback->RetType);
  ASSERT_EQ(Callback->ParamTypes.size(), 2u);
  const auto lane = [](const TypeRef &Vector) -> TypeRef {
    return Vector && Vector->Kind == NdTypeKind::Vector ? Vector->ElemType
                                                        : nullptr;
  };
  const TypeRef Unsigned = lane(Callback->RetType);
  const TypeRef Signed = lane(Callback->ParamTypes[0]);
  ASSERT_TRUE(Unsigned && Signed);
  EXPECT_EQ(Unsigned->Kind, NdTypeKind::Int);
  EXPECT_FALSE(Unsigned->IsSigned);
  EXPECT_EQ(Unsigned->SourceName, "unsigned long long");
  EXPECT_EQ(Signed->Kind, NdTypeKind::Int);
  EXPECT_TRUE(Signed->IsSigned);
  EXPECT_EQ(Signed->SourceName, "long long");
  const TypeRef Long = Callback->ParamTypes[1];
  ASSERT_TRUE(Long);
  EXPECT_EQ(Long->Kind, NdTypeKind::Int);
  EXPECT_EQ(Long->Size, 8);
  EXPECT_EQ(Long->SourceName, "");
}

TEST(DWARFSourceTypes, CallbackConventionsAreExplicitOrUnsupported) {
  using CC = types::CallingConvention;
  using namespace llvm::dwarf;
  ScratchDir Dir;
  for (const auto &[Code, Expected] :
       std::vector<std::pair<uint8_t, std::optional<CC>>>{
           {DW_CC_normal, CC::Unspecified},
           {DW_CC_LLVM_Win64, CC::Win64},
           {DW_CC_LLVM_X86_64SysV, CC::SysV},
           {DW_CC_LLVM_vectorcall, CC::Vectorcall},
           {DW_CC_nocall, std::nullopt}}) {
    SCOPED_TRACE(Code);
    const auto Bytes = makeELFDWARFCallbackFixture(8, false, false, Code);
    const auto Path = Dir.writeBytes("callback.elf", Bytes);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context);
    const auto Function = Context->resolveFunction(0x1000);
    ASSERT_TRUE(Function && Function->ReturnType);
    const TypeRef &Callback = Function->ReturnType->Pointee;
    ASSERT_TRUE(Callback);
    EXPECT_EQ(Callback->FunctionConvention, Expected);
  }
}

// Compilers name the parameters and locals of an inlined function's
// out-of-line copy only by DW_AT_abstract_origin, and a variable defined
// apart from its declaration only by DW_AT_specification: their types are
// the declarations', not a guessed int.
TEST(DWARFSourceTypes, WholeUnitReadersKeepOwnedFactsAndLocalQueries) {
  ScratchDir Dir;
  const auto Bytes = makeELFDWARFOriginFixture();
  const auto Path = Dir.writeBytes("whole-reader.elf", Bytes);
  auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                         DWARFLoadTrust::InImage, Bytes);
  ASSERT_TRUE(Context && Context->hasInfo());
  ASSERT_TRUE(Context->resolveVariable(0x1000, -24));
  std::vector<std::string> First;
  for (int Read = 0; Read < 3; ++Read) {
    std::vector<std::string> Names;
    auto Error = Context->withDWARFContext([&](llvm::DWARFContext &Reader) {
      for (const auto &Unit : Reader.info_section_units())
        for (const auto &Entry : Unit->dies())
          if (const char *Name =
                  llvm::DWARFDie(Unit.get(), &Entry).getShortName())
            Names.emplace_back(Name);
      return Read == 1 ? llvm::createStringError("reader refusal")
                       : llvm::Error::success();
    });
    if (Read == 1)
      EXPECT_EQ(llvm::toString(std::move(Error)), "reader refusal");
    else
      ASSERT_FALSE(Error) << llvm::toString(std::move(Error));
    if (Read == 0) {
      ASSERT_FALSE(Names.empty());
      First = Names;
    } else {
      EXPECT_EQ(Names, First);
    }
    const auto Local = Context->resolveVariable(0x1000, -24);
    ASSERT_TRUE(Local && Local->Type);
    EXPECT_EQ(Local->Name, "count");
    EXPECT_EQ(Local->Type->Size, 8);
    const auto Function = Context->resolveFunction(0x1000);
    ASSERT_TRUE(Function);
    EXPECT_EQ(Function->Name, "second_of");
  }
}

TEST(DWARFSourceTypes, RegisterLocalsRequireWholeValuesAndExactScope) {
  for (unsigned Kind : {1u, 2u, 3u}) {
    SCOPED_TRACE(Kind);
    ScratchDir Dir;
    const auto Bytes = makeELFDWARFOriginFixture({}, Kind);
    const auto Path = Dir.writeBytes("register-local.elf", Bytes);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context && Context->hasInfo());
    using Status = VariableExtentLookupStatus;
    const auto Before =
        Context->resolveRegisterVariableAt(0x1000, 0x1003, x86reg::R13);
    EXPECT_EQ(Before.Status, Status::NotFound);
    for (va_t PC : {0x1004, 0x1007}) {
      auto Local = Context->resolveRegisterVariableAt(0x1000, PC, x86reg::R13);
      EXPECT_EQ(Local.Status, Kind == 1   ? Status::Unique
                              : Kind == 2 ? Status::Ambiguous
                                          : Status::NotFound);
      if (Local.Status == Status::Unique) {
        EXPECT_EQ(Local.Variable.Name, "child");
        ASSERT_TRUE(Local.Variable.Type && Local.Variable.Type->Pointee);
        EXPECT_EQ(Local.Variable.Type->Pointee->SourceName, "Pair");
      }
    }
    EXPECT_EQ(
        Context->resolveRegisterVariableAt(0x1000, 0x1008, x86reg::R13).Status,
        Status::NotFound);
    EXPECT_EQ(
        Context->resolveRegisterVariableAt(0x1000, 0x1005, x86reg::R12).Status,
        Status::NotFound);
  }
}

// Two DIEs may give one register the same declaration, and each is converted
// for itself: what decides is the type they declare, on every target.
TEST(DWARFSourceTypes, ARegisterDeclaredTwiceAlikeHoldsOneVariable) {
  for (uint8_t PointerBytes : {uint8_t(8), uint8_t(4)}) {
    SCOPED_TRACE(int(PointerBytes));
    ScratchDir Dir;
    const auto Bytes = makeELFDWARFOriginFixture({}, 4, 0, PointerBytes);
    const auto Path = Dir.writeBytes("declared-twice.elf", Bytes);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context && Context->hasInfo());
    const auto Local =
        Context->resolveRegisterVariableAt(0x1000, 0x1004, x86reg::R13);
    ASSERT_EQ(Local.Status, VariableExtentLookupStatus::Unique);
    EXPECT_EQ(Local.Variable.Name, "child");
    ASSERT_TRUE(Local.Variable.Type);
    EXPECT_EQ(Local.Variable.Type->Size, PointerBytes);
  }
}

// A run asks for the locals of many functions at once, each worker for those
// of the function it is at. The answers may depend neither on what the others
// ask nor on how many readers the queries share.
TEST(DWARFSourceTypes, EveryThreadReadsEachFunctionsOwnLocals) {
  constexpr unsigned Units = 48;
  const unsigned Saved = workerThreadOverride().load();
  llvm::scope_exit Restore([&] { setWorkerThreadCount(Saved); });
  ScratchDir Dir;
  const auto Bytes = makeELFDWARFOriginFixture({}, 1, 0, 4, Units);
  const auto Path = Dir.writeBytes("many-units.elf", Bytes);
  const auto entry = [](unsigned Unit) { return va_t(0x1000 + 16 * Unit); };
  // With one worker the threads below take turns with a single reader.
  for (unsigned Workers : {1u, 4u}) {
    SCOPED_TRACE(Workers);
    setWorkerThreadCount(Workers);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context && Context->hasInfo());
    const auto child = [&](unsigned Unit) {
      return Context->resolveRegisterVariableAt(entry(Unit), entry(Unit) + 4,
                                                x86reg::R13);
    };
    std::vector<TypeRef> First;
    for (unsigned Unit = 0; Unit < Units; ++Unit) {
      const auto Child = child(Unit);
      ASSERT_EQ(Child.Status, VariableExtentLookupStatus::Unique);
      First.push_back(Child.Variable.Type);
    }
    std::atomic<unsigned> NextThread{0}, Wrong{0};
    auto Ask = [&] {
      const unsigned Thread = NextThread.fetch_add(1);
      for (unsigned Step = 0; Step < 4 * Units; ++Step) {
        const unsigned Unit = (Step * (2 * Thread + 1) + Thread) % Units;
        const auto Local =
            Context->resolveVariable(entry(Unit), originLocalOffset(Unit));
        const auto Child = child(Unit);
        if (!Local || Local->Name != originLocalName(Unit) ||
            Child.Status != VariableExtentLookupStatus::Unique ||
            !sameDeclaredType(Child.Variable.Type, First[Unit]))
          ++Wrong;
      }
    };
    runPipelineWorkers(8, Ask);
    EXPECT_EQ(Wrong.load(), 0u);
  }
}

llvm::MemoryBufferRef objectBuffer(const std::vector<uint8_t> &Bytes) {
  return {llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                          Bytes.size()),
          "units"};
}

/// The DIE of each unit's out-of-line copy in an origin fixture.
std::vector<uint64_t> originFunctionDIEs(llvm::MemoryBufferRef Object) {
  std::vector<uint64_t> Offsets;
  const auto Read =
      llvm::cantFail(llvm::object::ObjectFile::createObjectFile(Object));
  const auto Context = llvm::DWARFContext::create(*Read);
  for (const auto &Unit : Context->info_section_units())
    for (const auto &Entry : Unit->dies()) {
      const llvm::DWARFDie Die(Unit.get(), &Entry);
      if (Die.getTag() == llvm::dwarf::DW_TAG_subprogram &&
          Die.find(llvm::dwarf::DW_AT_low_pc))
        Offsets.push_back(Die.getOffset());
    }
  return Offsets;
}

bool isOriginFunction(llvm::DWARFDie Die, unsigned Unit) {
  return Die.isValid() &&
         llvm::dwarf::toAddress(Die.find(llvm::dwarf::DW_AT_low_pc)) ==
             std::optional<uint64_t>(0x1000 + 16 * Unit);
}

TEST(DWARFReaderPool, NoTwoReadsShareAReader) {
  constexpr unsigned Units = 12, Workers = 4;
  const unsigned Saved = workerThreadOverride().load();
  llvm::scope_exit Restore([&] { setWorkerThreadCount(Saved); });
  setWorkerThreadCount(Workers);
  const auto Bytes = makeELFDWARFOriginFixture({}, 0, 0, 8, Units);
  const std::vector<uint64_t> Functions =
      originFunctionDIEs(objectBuffer(Bytes));
  ASSERT_EQ(Functions.size(), Units);
  // A unit that may take all the memory the readers have leaves room for one.
  for (uint64_t LargestUnit :
       {uint64_t(0), limits::debug::kDWARFReadersUnitBytes, UINT64_MAX}) {
    SCOPED_TRACE(LargestUnit);
    DWARFReaderPool Pool(objectBuffer(Bytes), LargestUnit);
    const unsigned Most = LargestUnit ? 1 : Workers;
    std::atomic<unsigned> NextThread{0}, Reading{0}, Wrong{0};
    std::mutex InUseMutex;
    std::set<const llvm::DWARFContext *> InUse;
    auto Read = [&] {
      const unsigned Thread = NextThread.fetch_add(1);
      for (unsigned Step = 0; Step < 8 * Units; ++Step) {
        const unsigned Unit = (Step * (2 * Thread + 1) + Thread) % Units;
        Pool.withDIE(Functions[Unit], [&](llvm::DWARFDie Die) {
          if (Reading.fetch_add(1) >= Most || !isOriginFunction(Die, Unit)) {
            ++Wrong;
          } else {
            const auto *Context = &Die.getDwarfUnit()->getContext();
            {
              std::lock_guard<std::mutex> Guard(InUseMutex);
              if (!InUse.insert(Context).second)
                ++Wrong;
            }
            std::this_thread::yield();
            std::lock_guard<std::mutex> Guard(InUseMutex);
            InUse.erase(Context);
          }
          Reading.fetch_sub(1);
        });
      }
    };
    runPipelineWorkers(8, Read);
    EXPECT_EQ(Wrong.load(), 0u);
    bool Asked = false;
    Pool.withDIE(Bytes.size() * 2, [&](llvm::DWARFDie Die) {
      Asked = true;
      EXPECT_FALSE(Die.isValid());
    });
    EXPECT_TRUE(Asked);
  }
}

TEST(DWARFReaderPool, AReaderKeepsNoMoreUnitsThanItsShare) {
  const unsigned Saved = workerThreadOverride().load();
  llvm::scope_exit Restore([&] { setWorkerThreadCount(Saved); });
  setWorkerThreadCount(1);
  for (bool Large : {false, true}) {
    SCOPED_TRACE(Large);
    const auto Bytes = makeELFDWARFOriginFixture(
        {}, 0, 0, 8, 3, Large ? limits::debug::kDWARFReaderUnitBytes / 2 : 0);
    const std::vector<uint64_t> Functions =
        originFunctionDIEs(objectBuffer(Bytes));
    ASSERT_EQ(Functions.size(), 3u);
    DWARFReaderPool Pool(objectBuffer(Bytes), 1);
    // A reader that starts over makes its new context before the old one goes.
    const llvm::DWARFContext *Last = nullptr;
    std::vector<bool> StartedOver;
    for (unsigned Unit : {0, 1, 1, 2, 0})
      Pool.withDIE(Functions[Unit], [&](llvm::DWARFDie Die) {
        ASSERT_TRUE(isOriginFunction(Die, Unit));
        const auto *Context = &Die.getDwarfUnit()->getContext();
        StartedOver.push_back(Last && Context != Last);
        Last = Context;
      });
    EXPECT_EQ(StartedOver,
              (std::vector<bool>{false, Large, false, Large, Large}));
  }
}

TEST(DWARFSourceTypes, MissingFunctionParameterTypesRemainUnknown) {
  ScratchDir Dir;
  for (unsigned Kind : {0u, 1u, 2u}) {
    SCOPED_TRACE(Kind);
    const auto Bytes = makeELFDWARFOriginFixture({}, 0, Kind);
    const auto Path = Dir.writeBytes("parameter.elf", Bytes);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context && Context->hasAuthenticatedFunctionSignatures());
    const auto Function = Context->resolveFunction(0x1000);
    ASSERT_TRUE(Function);
    ASSERT_EQ(Function->Params.size(), 1u);
    EXPECT_EQ(Function->Params.front().first, "p");
    EXPECT_EQ(bool(Function->Params.front().second), Kind == 0);
    // A missing parameter does not change the independently declared void
    // result, but it cannot become an invented four-byte integer argument.
    EXPECT_EQ(Context->resolveAuthenticatedReturnValueState(0x1000).Kind,
              AuthenticatedReturnKind::NoValue);
  }
}

TEST(DWARFSourceTypes, OriginsAndSpecificationsDeclareTheTypes) {
  ScratchDir Dir;
  const auto Bytes = makeELFDWARFOriginFixture();
  const auto Path = Dir.writeBytes("origin.elf", Bytes);
  auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                         DWARFLoadTrust::InImage, Bytes);
  ASSERT_TRUE(Context && Context->hasInfo());

  // Each declaration below is checked on its own, so a loader that misses
  // one reference reports every place that depends on it.
  const auto Function = Context->resolveFunction(0x1000);
  ASSERT_TRUE(Function);
  EXPECT_EQ(Function->Name, "second_of");
  ASSERT_EQ(Function->Params.size(), 1U);
  EXPECT_EQ(Function->Params[0].first, "p");
  const TypeRef &Parameter = Function->Params[0].second;
  ASSERT_TRUE(Parameter);
  EXPECT_EQ(Parameter->Kind, NdTypeKind::Ptr);
  EXPECT_TRUE(Parameter->Pointee &&
              Parameter->Pointee->Kind == NdTypeKind::Struct &&
              Parameter->Pointee->SourceName == "Pair");

  const auto Records = Context->resolveAuthenticatedRecordParameters(0x1000);
  EXPECT_EQ(Records.size(), 1U);
  if (Records.size() == 1) {
    EXPECT_EQ(Records[0].Register,
              getTargetRegInfo(Arch::X64).IntParamRegs.front());
    EXPECT_EQ(Records[0].QualifiedType, "Pair");
    EXPECT_EQ(Records[0].ObjectBytes, 16U);
  }

  const auto Local = Context->resolveVariable(0x1000, -24);
  EXPECT_TRUE(Local && Local->Name == "count" && Local->Type &&
              Local->Type->Size == 8);
  const auto LocalAgain = Context->resolveVariable(0x1000, -24);
  EXPECT_TRUE(LocalAgain && LocalAgain->Name == "count" && LocalAgain->Type &&
              LocalAgain->Type->Size == 8);

  const auto Objects = Context->allDataObjects();
  const auto Table = std::find_if(
      Objects.begin(), Objects.end(),
      [](const DataObjectSym &Object) { return Object.Addr == 0x2000; });
  EXPECT_TRUE(Table != Objects.end() && Table->Name == "table" &&
              Table->Size == 16);
  // The indexed lookup answers what a walk of every object does: the first
  // named object at an address, and the symbols around one.
  const auto NamedAt = [&](va_t Addr) -> std::optional<DataObjectSym> {
    for (const DataObjectSym &Object : Objects)
      if (Object.Addr == Addr && !Object.Name.empty())
        return Object;
    return std::nullopt;
  };
  const auto Around = [&](va_t Addr) {
    std::optional<va_t> Before;
    std::optional<va_t> After;
    for (const DataObjectSym &Object : Objects) {
      if (Object.Addr <= Addr && (!Before || Object.Addr > *Before))
        Before = Object.Addr;
      else if (Object.Addr > Addr && (!After || Object.Addr < *After))
        After = Object.Addr;
    }
    return std::pair{Before, After};
  };
  const auto Resolved = Context->resolveDataObject(0x2000);
  const auto Expected = NamedAt(0x2000);
  ASSERT_TRUE(Resolved && Expected);
  EXPECT_EQ(Resolved->Name, Expected->Name);
  EXPECT_EQ(Resolved->Addr, Expected->Addr);
  EXPECT_EQ(Resolved->Size, Expected->Size);
  EXPECT_EQ(Resolved->IsBuffer, Expected->IsBuffer);
  ASSERT_TRUE(Resolved->Type);
  EXPECT_EQ(Resolved->Type->SourceName, "Pair");
  EXPECT_EQ(Resolved->Type->Size, 16u);
  EXPECT_FALSE(Context->resolveDataObject(0x1).has_value());
  EXPECT_FALSE(NamedAt(0x1).has_value());
  EXPECT_EQ(Context->dataSymbolsAround(0x2000), Around(0x2000));
  EXPECT_EQ(Context->dataSymbolsAround(0x1fff), Around(0x1fff));
}

TEST(DWARFSourceTypes, AnArtificialPointerDoesNotSizeAVirtualTable) {
  ScratchDir Dir;
  const auto Bytes = makeELFDWARFOriginFixture(false);
  const auto Path = Dir.writeBytes("tables.elf", Bytes);
  auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                         DWARFLoadTrust::InImage, Bytes);
  ASSERT_TRUE(Context);
  EXPECT_FALSE(Context->resolveDataObject(0x2020));
  EXPECT_FALSE(Context->resolveDataObject(0x2040));
  const auto Pointer = Context->resolveDataObject(0x2060);
  const auto Table = Context->resolveDataObject(0x2080);
  ASSERT_TRUE(Pointer && Table);
  EXPECT_EQ(Pointer->Size, 8);
  EXPECT_EQ(Table->Size, 16);
}

TEST(DWARFSourceTypes, GlobalDeclarationsAtOneAddressMustAgree) {
  for (const auto &[Conflict, PointerBytes] :
       {std::pair{false, uint8_t(8)}, std::pair{true, uint8_t(8)},
        std::pair{false, uint8_t(4)}, std::pair{true, uint8_t(4)}}) {
    SCOPED_TRACE(Conflict);
    SCOPED_TRACE(int(PointerBytes));
    ScratchDir Dir;
    const auto Bytes = makeELFDWARFOriginFixture(Conflict, 0, 0, PointerBytes);
    const auto Path = Dir.writeBytes("globals.elf", Bytes);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context);
    const auto Global = Context->resolveDataObject(0x2010);
    ASSERT_TRUE(Global);
    ASSERT_EQ(bool(Global->Type), !Conflict);
    if (!Conflict) {
      ASSERT_EQ(Global->Type->Kind, NdTypeKind::Ptr);
      ASSERT_TRUE(Global->Type->Pointee);
      EXPECT_EQ(Global->Type->Pointee->SourceName, "Pair");
      EXPECT_EQ(Global->Type->Size, PointerBytes);
    }
    EXPECT_FALSE(Context->resolveDataObject(0x2011));
  }
}

TEST(DWARFParallelLoad, DuplicateDIEsAcrossWorkersCannotAuthenticateAType) {
  ScratchDir Dir;
  auto Bytes = makeELFDWARFReturnFixture(
      DWARFReturnFixtureKind::PointerSizeExplicit, 16);
  const auto Path = Dir.writeBytes("parallel.elf", Bytes);
  const unsigned Saved = workerThreadOverride().load();
  llvm::scope_exit Restore([&] { setWorkerThreadCount(Saved); });
  std::vector<FunctionSym> Serial;
  for (unsigned Threads : {1, 4}) {
    setWorkerThreadCount(Threads);
    auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                           DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context && Context->hasInfo());
    auto Functions = Context->allFunctions();
    ASSERT_EQ(Functions.size(), 16U);
    if (Threads == 1)
      Serial = Functions;
    for (size_t I = 0; I < Functions.size(); ++I) {
      EXPECT_EQ(Functions[I].Addr, Serial[I].Addr);
      EXPECT_EQ(Functions[I].Name, Serial[I].Name);
      EXPECT_EQ(Functions[I].Size, Serial[I].Size);
      EXPECT_EQ(
          Context->resolveAuthenticatedReturnValueState(Functions[I].Addr).Kind,
          AuthenticatedReturnKind::Unknown);
    }
  }
}

// The units of a large file are read through one reader after another, and the
// type units that DWARF 5 keeps among them are none of its compile units.
TEST(DWARFParallelLoad, ReadersInTurnReadEveryUnitOnce) {
  constexpr unsigned Units = 48;
  const unsigned Saved = workerThreadOverride().load();
  llvm::scope_exit Restore([&] { setWorkerThreadCount(Saved); });
  // A reader is through with its share after a few units, or after one.
  for (const auto &[TypeUnits, Padding] :
       {std::pair{false, limits::debug::kDWARFLoadWindowBytes / 4},
        std::pair{true, limits::debug::kDWARFLoadWindowBytes / 4},
        std::pair{false, limits::debug::kDWARFLoadBatchBytes / 4},
        std::pair{true, limits::debug::kDWARFLoadBatchBytes / 4}}) {
    SCOPED_TRACE(TypeUnits);
    SCOPED_TRACE(Padding);
    ScratchDir Dir;
    const auto Bytes =
        makeELFDWARFOriginFixture({}, 0, 0, 8, Units, Padding, TypeUnits);
    const auto Path = Dir.writeBytes("large.elf", Bytes);
    for (const unsigned Workers : {1u, 4u}) {
      SCOPED_TRACE(Workers);
      setWorkerThreadCount(Workers);
      const auto Context = DWARFDebugContext::load(
          Path, BinaryFormat::ELF, DWARFLoadTrust::InImage, Bytes);
      ASSERT_TRUE(Context && Context->hasInfo());
      const auto Functions = Context->allFunctions();
      ASSERT_EQ(Functions.size(), Units);
      EXPECT_EQ(Context->allDataObjects().size(), Units);
      for (unsigned I = 0; I < Units; ++I) {
        EXPECT_EQ(Functions[I].Addr, 0x1000u + 16 * I);
        EXPECT_EQ(Functions[I].Params.size(), 1u);
        const auto Local =
            Context->resolveVariable(Functions[I].Addr, originLocalOffset(I));
        EXPECT_TRUE(Local && Local->Name == originLocalName(I));
      }
    }
  }
}

/// An object of \p Units units, each with the function entered at
/// 0x1000 + 16 * I, which returns the `long` the unit describes.  Unit
/// \p Naming describes none: \p Reference finds its result's type in the first
/// unit, or by the signature of the type unit that then follows them all.
/// Each unit ends with \p Padding empty bytes.
std::vector<uint8_t> makeELFDWARFNamingFixture(unsigned Units, unsigned Naming,
                                               llvm::dwarf::Form Reference,
                                               size_t Padding) {
  using namespace llvm::dwarf;
  constexpr uint64_t Signature = 0x1122334455667788;
  std::vector<uint8_t> Abbrev, Info;
  // The entries of the units, with the form of a result's type in each table.
  const auto declare = [&](Form Type) {
    const auto Table = static_cast<uint32_t>(Abbrev.size());
    for (const auto &[Code, TheTag] :
         {std::pair{1, DW_TAG_compile_unit}, std::pair{2, DW_TAG_type_unit}}) {
      appendULEB(Abbrev, Code);
      appendULEB(Abbrev, TheTag);
      Abbrev.insert(Abbrev.end(), {DW_CHILDREN_yes, 0, 0});
    }
    appendULEB(Abbrev, 3);
    appendULEB(Abbrev, DW_TAG_base_type);
    Abbrev.push_back(DW_CHILDREN_no);
    appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
    appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_data1);
    appendAttributeSpec(Abbrev, DW_AT_encoding, DW_FORM_data1);
    Abbrev.insert(Abbrev.end(), {0, 0});
    appendULEB(Abbrev, 4);
    appendULEB(Abbrev, DW_TAG_subprogram);
    Abbrev.push_back(DW_CHILDREN_no);
    appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
    appendAttributeSpec(Abbrev, DW_AT_low_pc, DW_FORM_addr);
    appendAttributeSpec(Abbrev, DW_AT_high_pc, DW_FORM_data4);
    appendAttributeSpec(Abbrev, DW_AT_type, Type);
    Abbrev.insert(Abbrev.end(), {0, 0, 0});
    return Table;
  };
  const uint32_t Own = declare(DW_FORM_ref4), Others = declare(Reference);
  uint32_t Begin = 0;
  const auto open = [&](uint8_t Kind, uint32_t Table) {
    Begin = static_cast<uint32_t>(Info.size());
    appendU32LE(Info, 0);
    appendU16LE(Info, 5);
    Info.insert(Info.end(), {Kind, 8});
    appendU32LE(Info, Table);
  };
  const auto close = [&] {
    Info.push_back(0);
    Info.insert(Info.end(), Padding, 0);
    patchU32LE(Info, Begin, static_cast<uint32_t>(Info.size() - Begin - 4));
  };
  const auto describeLong = [&] {
    const auto At = static_cast<uint32_t>(Info.size());
    appendULEB(Info, 3);
    Info.insert(Info.end(), {'l', 'o', 'n', 'g', 0, 8, DW_ATE_signed});
    return At;
  };
  uint32_t FirstLong = 0;
  for (unsigned I = 0; I < Units; ++I) {
    const bool Names = I == Naming;
    open(DW_UT_compile, Names ? Others : Own);
    appendULEB(Info, 1);
    const uint32_t Long = Names ? FirstLong : describeLong();
    if (I == 0)
      FirstLong = Long;
    appendULEB(Info, 4);
    Info.insert(Info.end(), {'f', 0});
    appendU64LE(Info, 0x1000 + 16 * I);
    appendU32LE(Info, 16);
    if (Names && Reference == DW_FORM_ref_sig8)
      appendU64LE(Info, Signature);
    else
      appendU32LE(Info, Names ? Long : Long - Begin);
    close();
  }
  if (Reference == DW_FORM_ref_sig8) {
    open(DW_UT_type, Own);
    appendU64LE(Info, Signature);
    const size_t TypeAt = Info.size();
    appendU32LE(Info, 0);
    appendULEB(Info, 2);
    patchU32LE(Info, TypeAt, describeLong() - Begin);
    close();
  }
  return makeELFWithDWARF(Abbrev, Info);
}

// What a unit is described by may be an entry of another unit, which is not
// among those read beside it.
TEST(DWARFParallelLoad, AUnitFindsTheEntriesOfOthersThatItNames) {
  constexpr unsigned Units = 12, Naming = 7;
  const unsigned Saved = workerThreadOverride().load();
  llvm::scope_exit Restore([&] { setWorkerThreadCount(Saved); });
  for (const auto Reference :
       {llvm::dwarf::DW_FORM_ref_addr, llvm::dwarf::DW_FORM_ref_sig8}) {
    SCOPED_TRACE(llvm::dwarf::FormEncodingString(Reference).str());
    ScratchDir Dir;
    const auto Bytes = makeELFDWARFNamingFixture(
        Units, Naming, Reference, limits::debug::kDWARFLoadWindowBytes / 2);
    const auto Path = Dir.writeBytes("naming.elf", Bytes);
    for (const unsigned Workers : {1u, 4u}) {
      SCOPED_TRACE(Workers);
      setWorkerThreadCount(Workers);
      const auto Context = DWARFDebugContext::load(
          Path, BinaryFormat::ELF, DWARFLoadTrust::InImage, Bytes);
      ASSERT_TRUE(Context && Context->hasInfo());
      const auto Functions = Context->allFunctions();
      ASSERT_EQ(Functions.size(), Units);
      for (unsigned I = 0; I < Units; ++I) {
        SCOPED_TRACE(I);
        EXPECT_EQ(Functions[I].Addr, 0x1000u + 16 * I);
        ASSERT_TRUE(Functions[I].ReturnType);
        EXPECT_EQ(Functions[I].ReturnType->Kind, NdTypeKind::Int);
        EXPECT_EQ(Functions[I].ReturnType->Size, 8u);
      }
    }
  }
}

/// The unit GNU as makes of a source file with the one routine `f2d`, of eight
/// bytes from the label \p Label.  Its type is the one that DW_AT_type
/// \p Reference finds in the unit, else the unit's unspecified type, which
/// \p TypeName names if it is not empty.
std::pair<std::vector<uint8_t>, std::vector<uint8_t>>
makeAssemblyUnit(uint32_t Label, llvm::StringRef TypeName = {},
                 std::optional<uint32_t> Reference = std::nullopt) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev, Info;
  appendULEB(Abbrev, 1);
  appendULEB(Abbrev, DW_TAG_compile_unit);
  Abbrev.push_back(DW_CHILDREN_yes);
  Abbrev.insert(Abbrev.end(), {0, 0});
  appendULEB(Abbrev, 2);
  appendULEB(Abbrev, DW_TAG_subprogram);
  Abbrev.push_back(DW_CHILDREN_no);
  appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
  appendAttributeSpec(Abbrev, DW_AT_type, DW_FORM_ref4);
  appendAttributeSpec(Abbrev, DW_AT_low_pc, DW_FORM_addr);
  appendAttributeSpec(Abbrev, DW_AT_high_pc, DW_FORM_data4);
  Abbrev.insert(Abbrev.end(), {0, 0});
  appendULEB(Abbrev, 3);
  appendULEB(Abbrev, DW_TAG_unspecified_type);
  Abbrev.push_back(DW_CHILDREN_no);
  if (!TypeName.empty())
    appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
  Abbrev.insert(Abbrev.end(), {0, 0, 0});
  appendU32LE(Info, 0);
  appendU16LE(Info, 4);
  appendU32LE(Info, 0);
  Info.push_back(4);
  appendULEB(Info, 1);
  appendULEB(Info, 2);
  Info.insert(Info.end(), {'f', '2', 'd', 0});
  const size_t TypeAt = Info.size();
  appendU32LE(Info, 0);
  appendU32LE(Info, Label);
  appendU32LE(Info, 8);
  patchU32LE(Info, TypeAt,
             Reference.value_or(static_cast<uint32_t>(Info.size())));
  appendULEB(Info, 3);
  if (!TypeName.empty()) {
    Info.insert(Info.end(), TypeName.begin(), TypeName.end());
    Info.push_back(0);
  }
  Info.push_back(0);
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));
  return {std::move(Abbrev), std::move(Info)};
}

// GNU as gives a Thumb routine's label for its DW_AT_low_pc, bit 0 set.  The
// code is at the even address, where the symbol table and the calls have it.
TEST(DWARFLoad, AThumbRoutineStartsAtItsEvenAddress) {
  const auto [Abbrev, Info] = makeAssemblyUnit(0x1001);
  // On a machine whose labels tell nothing the address is what it says.
  for (const auto &[Machine, Entry] :
       {std::pair{uint16_t(llvm::ELF::EM_ARM), va_t(0x1000)},
        std::pair{uint16_t(llvm::ELF::EM_386), va_t(0x1001)}}) {
    SCOPED_TRACE(Machine);
    ScratchDir Dir;
    const auto Bytes =
        makeELFWithDWARFFor<llvm::object::ELF32LE>(Abbrev, Info, Machine);
    const auto Context = DWARFDebugContext::load(
        Dir.writeBytes("routine.elf", Bytes), BinaryFormat::ELF,
        DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context && Context->hasInfo());
    const auto Functions = Context->allFunctions();
    ASSERT_EQ(Functions.size(), 1u);
    EXPECT_EQ(Functions[0].Name, "f2d");
    EXPECT_EQ(Functions[0].Addr, Entry);
    EXPECT_EQ(Functions[0].Size, 8u);
    EXPECT_TRUE(Context->resolveFunction(Entry + 6));
  }
}

// GNU as gives its routines a type without a name, which states nothing: the
// return stays open to what else declares the routine's name.  A type with a
// name and a reference that leads nowhere are the unit's own word.
TEST(DWARFLoad, AnAssemblersRoutineStatesNoReturn) {
  struct Case {
    llvm::StringRef TypeName;
    std::optional<uint32_t> Reference;
    bool Stated;
  };
  for (const Case &C : {Case{"", std::nullopt, false},
                        Case{"decltype(nullptr)", std::nullopt, true},
                        Case{"", 0x7fffffffu, true}}) {
    SCOPED_TRACE(C.TypeName.str());
    const auto [Abbrev, Info] =
        makeAssemblyUnit(0x1000, C.TypeName, C.Reference);
    ScratchDir Dir;
    const auto Bytes = makeELFWithDWARFFor<llvm::object::ELF32LE>(
        Abbrev, Info, uint16_t(llvm::ELF::EM_ARM));
    const auto Context = DWARFDebugContext::load(
        Dir.writeBytes("routine.elf", Bytes), BinaryFormat::ELF,
        DWARFLoadTrust::InImage, Bytes);
    ASSERT_TRUE(Context && Context->hasInfo());
    const auto Functions = Context->allFunctions();
    ASSERT_EQ(Functions.size(), 1u);
    EXPECT_EQ(Functions[0].ReturnType != nullptr, C.Stated);
    EXPECT_TRUE(Functions[0].Params.empty());
  }
}

/// A function a compiler made of
/// `int show(int item, int unused, int text, int mode)`.
struct ShowCopy {
  std::string Symbol = "show";
  /// The declared parameters its DIE lists, by position and in its order.
  std::vector<unsigned> Formals = {0, 1, 2, 3};
  /// Its own DW_AT_calling_convention.
  uint8_t Convention = llvm::dwarf::DW_CC_normal;
};

/// An image of \p Copies, each in a unit of its own that holds the declared
/// function too, as its abstract instance with \p DeclaredConvention.  Copy I
/// is entered at 0x1000 + 16 * I, or in \p Relocatable objects at the start
/// of the section `.text.I`, and is I + 1 bytes long.  Each unit is in
/// \p Language and ends with \p Padding empty bytes.
std::vector<uint8_t> makeELFDWARFCopiesFixture(
    const std::vector<ShowCopy> &Copies,
    uint8_t DeclaredConvention = llvm::dwarf::DW_CC_normal,
    bool Relocatable = false, size_t Padding = 0,
    uint16_t Language = llvm::dwarf::DW_LANG_C99) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev, Info;
  const auto declare =
      [&](unsigned Code, Tag TheTag, bool Children,
          std::initializer_list<std::pair<Attribute, Form>> Attributes) {
        appendULEB(Abbrev, Code);
        appendULEB(Abbrev, TheTag);
        Abbrev.push_back(Children ? DW_CHILDREN_yes : DW_CHILDREN_no);
        for (const auto &[Attr, Form] : Attributes)
          appendAttributeSpec(Abbrev, Attr, Form);
        Abbrev.insert(Abbrev.end(), {0, 0});
      };
  declare(1, DW_TAG_compile_unit, true, {{DW_AT_language, DW_FORM_data2}});
  declare(2, DW_TAG_base_type, false,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_byte_size, DW_FORM_data1},
           {DW_AT_encoding, DW_FORM_data1}});
  declare(3, DW_TAG_subprogram, true,
          {{DW_AT_name, DW_FORM_string},
           {DW_AT_type, DW_FORM_ref4},
           {DW_AT_calling_convention, DW_FORM_data1},
           {DW_AT_inline, DW_FORM_data1}});
  declare(4, DW_TAG_formal_parameter, false,
          {{DW_AT_name, DW_FORM_string}, {DW_AT_type, DW_FORM_ref4}});
  declare(5, DW_TAG_subprogram, true,
          {{DW_AT_abstract_origin, DW_FORM_ref4},
           {DW_AT_low_pc, DW_FORM_addr},
           {DW_AT_high_pc, DW_FORM_data4}});
  declare(6, DW_TAG_subprogram, true,
          {{DW_AT_abstract_origin, DW_FORM_ref4},
           {DW_AT_low_pc, DW_FORM_addr},
           {DW_AT_high_pc, DW_FORM_data4},
           {DW_AT_calling_convention, DW_FORM_data1}});
  declare(7, DW_TAG_formal_parameter, false,
          {{DW_AT_abstract_origin, DW_FORM_ref4}});
  Abbrev.push_back(0);

  std::string Text, Relocations, Symbols;
  for (size_t I = 0; I < Copies.size(); ++I) {
    const ShowCopy &Copy = Copies[I];
    const size_t Unit = Info.size();
    const auto here = [&] { return static_cast<uint32_t>(Info.size() - Unit); };
    const auto name = [&](llvm::StringRef Name) {
      Info.insert(Info.end(), Name.begin(), Name.end());
      Info.push_back(0);
    };
    appendU32LE(Info, 0);
    appendU16LE(Info, 4);
    appendU32LE(Info, 0);
    Info.push_back(8);
    appendULEB(Info, 1);
    appendU16LE(Info, Language);
    const uint32_t Int = here();
    appendULEB(Info, 2);
    name("int");
    Info.push_back(4);
    Info.push_back(DW_ATE_signed);
    const uint32_t Declared = here();
    appendULEB(Info, 3);
    name("show");
    appendU32LE(Info, Int);
    Info.push_back(DeclaredConvention);
    Info.push_back(DW_INL_inlined);
    std::vector<uint32_t> Parameters;
    for (const char *Name : {"item", "unused", "text", "mode"}) {
      Parameters.push_back(here());
      appendULEB(Info, 4);
      name(Name);
      appendU32LE(Info, Int);
    }
    Info.push_back(0);
    const bool Marked = Copy.Convention != DW_CC_normal;
    appendULEB(Info, Marked ? 6 : 5);
    appendU32LE(Info, Declared);
    const std::string Section =
        Relocatable ? ".text." + std::to_string(I) : ".text";
    const uint64_t Entry = Relocatable ? 0 : 0x1000 + 16 * I;
    Relocations += llvm::formatv("      - {{ Offset: {0}, Symbol: {1}, "
                                 "Type: R_X86_64_64 }\n",
                                 Info.size(), Section)
                       .str();
    appendU64LE(Info, Entry);
    appendU32LE(Info, static_cast<uint32_t>(I + 1));
    if (Marked)
      Info.push_back(Copy.Convention);
    for (const unsigned Formal : Copy.Formals) {
      appendULEB(Info, 7);
      appendU32LE(Info, Parameters[Formal]);
    }
    Info.push_back(0);
    Info.push_back(0);
    Info.insert(Info.end(), Padding, 0);
    patchU32LE(Info, Unit, static_cast<uint32_t>(Info.size() - Unit - 4));
    if (Relocatable || I == 0)
      Text +=
          llvm::formatv("  - {{ Name: {0}, Type: SHT_PROGBITS, Flags: [ "
                        "SHF_ALLOC, SHF_EXECINSTR ], Address: {1}, "
                        "Size: {2} }\n",
                        Section, Entry, 16 * (Relocatable ? 1 : Copies.size()))
              .str();
    if (Relocatable)
      Symbols += llvm::formatv("  - {{ Name: {0}, Type: STT_SECTION, "
                               "Section: {0} }\n",
                               Section)
                     .str();
    // yaml2obj drops the suffix that tells equal names apart.
    Symbols += llvm::formatv("  - {{ Name: '{0} ({1})', Type: STT_FUNC, "
                             "Section: {2}, Value: {3}, Size: {4} }\n",
                             Copy.Symbol, I, Section, Entry, I + 1)
                   .str();
  }
  std::string YAML =
      llvm::formatv("--- !ELF\nFileHeader: {{ Class: ELFCLASS64, Data: "
                    "ELFDATA2LSB, Type: {0}, Machine: EM_X86_64 }\n"
                    "Sections:\n{1}",
                    Relocatable ? "ET_REL" : "ET_EXEC", Text)
          .str();
  for (const auto &[Name, Content] :
       {std::pair{".debug_abbrev", &Abbrev}, std::pair{".debug_info", &Info}})
    YAML += llvm::formatv("  - {{ Name: {0}, Type: SHT_PROGBITS, Content: "
                          "\"{1}\" }\n",
                          Name, llvm::toHex(*Content))
                .str();
  if (Relocatable)
    YAML += "  - Name: .rela.debug_info\n    Type: SHT_RELA\n"
            "    Info: .debug_info\n    Relocations:\n" +
            Relocations;
  YAML += "Symbols:\n" + Symbols;
  llvm::SmallVector<char, 0> Storage;
  std::string Diagnostic;
  EXPECT_TRUE(llvm::yaml::yaml2ObjectFile(
      Storage, YAML, [&](const llvm::Twine &T) { Diagnostic = T.str(); }))
      << Diagnostic;
  return {Storage.begin(), Storage.end()};
}

/// The functions of makeELFDWARFCopiesFixture's image \p Bytes, copy I at I.
std::vector<FunctionSym> loadCopies(const std::vector<uint8_t> &Bytes) {
  ScratchDir Dir;
  const auto Path = Dir.writeBytes("copies.elf", Bytes);
  const auto Context = DWARFDebugContext::load(Path, BinaryFormat::ELF,
                                               DWARFLoadTrust::InImage, Bytes);
  EXPECT_TRUE(Context && Context->hasInfo());
  std::vector<FunctionSym> Functions;
  if (Context)
    Functions = Context->allFunctions();
  llvm::sort(Functions, [](const FunctionSym &A, const FunctionSym &B) {
    return A.Size < B.Size;
  });
  return Functions;
}

// The position of an argument names a declared parameter only where the code
// takes the parameters the function declares.  What its result and parameters
// are called and typed stays known either way.
TEST(DWARFChangedCopies, TheSymbolSaysThatACopyTakesOtherParameters) {
  const std::vector<std::pair<std::string, bool>> Cases = {
      {"show", true},
      {"show.isra.0", false},
      {"show.constprop.0", false},
      {"show.part.0", false},
      {"show.constprop.0.isra.0", false},
      {"show.localalias", true},
      {"show.lto_priv.0", true}};
  std::vector<ShowCopy> Copies;
  for (const auto &[Symbol, InOrder] : Cases)
    Copies.push_back({Symbol});
  const auto Functions = loadCopies(makeELFDWARFCopiesFixture(Copies));
  ASSERT_EQ(Functions.size(), Cases.size());
  for (size_t I = 0; I < Cases.size(); ++I) {
    SCOPED_TRACE(Cases[I].first);
    EXPECT_EQ(Functions[I].takesParamsInOrder(), Cases[I].second);
    EXPECT_EQ(Functions[I].Name, "show");
    ASSERT_EQ(Functions[I].Params.size(), 4u);
    EXPECT_EQ(Functions[I].Params[2].first, "text");
    ASSERT_TRUE(Functions[I].ReturnType);
    EXPECT_EQ(Functions[I].ReturnType->Size, 4u);
  }
}

TEST(DWARFChangedCopies, AListThatIsNotTheDeclaredOneSaysSoWithoutASymbol) {
  const std::vector<std::pair<std::vector<unsigned>, bool>> Cases = {
      {{0, 1, 2, 3}, true},
      // A constructor lists the VTT parameter only where it takes one.
      {{0, 2, 3}, true},
      {{}, true},
      // What the code still takes, ahead of what GCC dropped.
      {{0, 2, 3, 1}, false},
      {{1, 0, 2, 3}, false},
      // A parameter taken apart.
      {{0, 1, 2, 3, 3}, false},
      {{0, 0, 1, 2, 3}, false}};
  std::vector<ShowCopy> Copies;
  for (const auto &[Formals, InOrder] : Cases)
    Copies.push_back({"show", Formals});
  const auto Functions = loadCopies(makeELFDWARFCopiesFixture(Copies));
  ASSERT_EQ(Functions.size(), Cases.size());
  for (size_t I = 0; I < Cases.size(); ++I) {
    SCOPED_TRACE(I);
    EXPECT_EQ(Functions[I].takesParamsInOrder(), Cases[I].second);
    EXPECT_EQ(Functions[I].Params.size(), Cases[I].first.size());
  }
}

TEST(DWARFChangedCopies, AConventionOfItsOwnSaysSo) {
  using namespace llvm::dwarf;
  ShowCopy Marked;
  Marked.Convention = DW_CC_nocall;
  // LLVM marks the abstract instance where the function was inlined too.
  for (const uint8_t Declared : {DW_CC_normal, DW_CC_nocall}) {
    SCOPED_TRACE(int(Declared));
    const auto Functions =
        loadCopies(makeELFDWARFCopiesFixture({{}, Marked}, Declared));
    ASSERT_EQ(Functions.size(), 2u);
    EXPECT_EQ(Functions[0].takesParamsInOrder(), Declared == DW_CC_normal);
    EXPECT_FALSE(Functions[1].takesParamsInOrder());
  }
}

// A language this LLVM has no name for says nothing about conventions, and
// what the DIEs say of the functions is read all the same.
TEST(DWARFChangedCopies, AnUnknownLanguageHasNoKnownConvention) {
  for (const uint16_t Language :
       {uint16_t(llvm::dwarf::DW_LANG_C99), uint16_t(0x7ffe)}) {
    SCOPED_TRACE(Language);
    const auto Functions = loadCopies(makeELFDWARFCopiesFixture(
        {{}}, llvm::dwarf::DW_CC_normal, false, 0, Language));
    ASSERT_EQ(Functions.size(), 1u);
    EXPECT_EQ(Functions[0].PlatformConvention,
              Language == llvm::dwarf::DW_LANG_C99);
    EXPECT_EQ(Functions[0].Name, "show");
    EXPECT_EQ(Functions[0].Params.size(), 4u);
  }
}

// The workers that read the units read no symbols of their own.
TEST(DWARFChangedCopies, EveryWorkerKnowsTheCopies) {
  std::vector<ShowCopy> Copies(16);
  for (size_t I = 0; I < Copies.size(); I += 3)
    Copies[I].Symbol = "show.isra." + std::to_string(I);
  const auto Bytes = makeELFDWARFCopiesFixture(
      Copies, llvm::dwarf::DW_CC_normal, /*Relocatable=*/false,
      /*Padding=*/32 * 1024);
  const unsigned Saved = workerThreadOverride().load();
  llvm::scope_exit Restore([&] { setWorkerThreadCount(Saved); });
  for (const unsigned Threads : {1u, 4u}) {
    SCOPED_TRACE(Threads);
    setWorkerThreadCount(Threads);
    const auto Functions = loadCopies(Bytes);
    ASSERT_EQ(Functions.size(), Copies.size());
    for (size_t I = 0; I < Copies.size(); ++I)
      EXPECT_EQ(Functions[I].takesParamsInOrder(), I % 3 != 0) << I;
  }
}

// Every section of an object file starts at zero.
TEST(DWARFChangedCopies, ACopyIsKnownByItsSectionInAnObjectFile) {
  const auto Functions = loadCopies(makeELFDWARFCopiesFixture(
      {{"show.isra.0"}, {"show"}, {"show.part.0"}}, llvm::dwarf::DW_CC_normal,
      /*Relocatable=*/true));
  ASSERT_EQ(Functions.size(), 3u);
  EXPECT_FALSE(Functions[0].takesParamsInOrder());
  EXPECT_TRUE(Functions[1].takesParamsInOrder());
  EXPECT_FALSE(Functions[2].takesParamsInOrder());
}

TEST(DWARFSubprogramExtentRegistry, DisjointSubprogramsRemainUnique) {
  using dwarf_loader_detail::SubprogramExtentRegistry;
  using dwarf_loader_detail::SubprogramRange;
  const std::array<SubprogramRange, 1> First = {{{0x1000, 0x1010}}};
  const std::array<SubprogramRange, 1> Second = {{{0x1020, 0x1030}}};
  SubprogramExtentRegistry Registry;
  Registry.insert(0x1000, First);
  Registry.insert(0x1020, Second);
  EXPECT_FALSE(Registry.isAmbiguous(0x1000));
  EXPECT_FALSE(Registry.isAmbiguous(0x1020));
}

TEST(DWARFReturnTypeProvenancePolicy,
     InheritedVoidConflictsWithConcreteValueInEitherOrder) {
  using Status = dwarf_loader_detail::ReturnTypeProvenanceStatus;
  using dwarf_loader_detail::mergeReturnTypeProvenance;
  EXPECT_EQ(mergeReturnTypeProvenance(Status::Value, Status::NoValue),
            Status::Malformed);
  EXPECT_EQ(mergeReturnTypeProvenance(Status::NoValue, Status::Value),
            Status::Malformed);
  EXPECT_EQ(mergeReturnTypeProvenance(Status::Value, Status::Value,
                                      /*SameConcreteType=*/false),
            Status::Malformed);
}

TEST(DWARFReturnTypeProvenancePolicy,
     UnspecifiedIsIdentityButMalformedIsSticky) {
  using Status = dwarf_loader_detail::ReturnTypeProvenanceStatus;
  using dwarf_loader_detail::mergeReturnTypeProvenance;
  EXPECT_EQ(mergeReturnTypeProvenance(Status::Unspecified, Status::Value),
            Status::Value);
  EXPECT_EQ(mergeReturnTypeProvenance(Status::NoValue, Status::Unspecified),
            Status::NoValue);
  EXPECT_EQ(mergeReturnTypeProvenance(Status::Malformed, Status::Value),
            Status::Malformed);
}

TEST(DWARFLocationExpressionPolicy,
     UnsupportedAndTrailingOperationsAreMalformed) {
  using dwarf_loader_detail::decodeLocationExpressionShape;
  using dwarf_loader_detail::LocationExpressionBase;

  const std::array<uint64_t, 0> NoOperands = {};
  EXPECT_EQ(decodeLocationExpressionShape(llvm::dwarf::DW_OP_deref, NoOperands,
                                          true, false, 7, 6)
                .Base,
            LocationExpressionBase::Malformed);

  const std::array<uint64_t, 1> Offset = {static_cast<uint64_t>(-16)};
  EXPECT_EQ(decodeLocationExpressionShape(llvm::dwarf::DW_OP_breg7, Offset,
                                          false, false, 7, 6)
                .Base,
            LocationExpressionBase::Malformed);
  EXPECT_EQ(decodeLocationExpressionShape(llvm::dwarf::DW_OP_breg5, Offset,
                                          true, false, 7, 6)
                .Base,
            LocationExpressionBase::Malformed);
}

TEST(DWARFLocationExpressionPolicy,
     OnlyCompleteRegisterValuesRetainTheirRegister) {
  using dwarf_loader_detail::decodeLocationExpressionShape;
  using dwarf_loader_detail::LocationExpressionBase;

  const std::array<uint64_t, 0> NoOperands = {};
  EXPECT_EQ(decodeLocationExpressionShape(llvm::dwarf::DW_OP_reg5, NoOperands,
                                          true, false, 7, 6)
                .Base,
            LocationExpressionBase::Register);
  EXPECT_EQ(decodeLocationExpressionShape(llvm::dwarf::DW_OP_reg5, NoOperands,
                                          true, false, 7, 6)
                .Offset,
            5);
  const std::array<uint64_t, 1> Register = {20};
  const auto Extended = decodeLocationExpressionShape(
      llvm::dwarf::DW_OP_regx, Register, true, false, 7, 6);
  EXPECT_EQ(Extended.Base, LocationExpressionBase::Register);
  EXPECT_EQ(Extended.Offset, 20);
  EXPECT_EQ(decodeLocationExpressionShape(llvm::dwarf::DW_OP_reg5, NoOperands,
                                          false, false, 7, 6)
                .Base,
            LocationExpressionBase::Malformed);
  EXPECT_EQ(decodeLocationExpressionShape(llvm::dwarf::DW_OP_reg5, NoOperands,
                                          true, true, 7, 6)
                .Base,
            LocationExpressionBase::Malformed);
}

/// An x86-64 ELF image as the loader leaves it for debug discovery.
BinaryImage makeELFImage(std::vector<uint8_t> Bytes) {
  BinaryImage Img;
  Img.Format = BinaryFormat::ELF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Raw = std::move(Bytes);
  return Img;
}

TEST(DebugInfoDiscovery, FindsDWARFInTheInputBeforeASplitFile) {
  ScratchDir Dir;
  const auto Bytes =
      makeELFDWARFReturnFixture(DWARFReturnFixtureKind::PointerSizeAbsent);
  const auto Image = Dir.writeBytes("image", Bytes);
  Dir.writeBytes("image.debug", Bytes);
  const auto Found = findDWARF(Image, BinaryFormat::ELF);
  ASSERT_TRUE(Found);
  EXPECT_EQ(Found->Location, DWARFLocation::Input);
  EXPECT_EQ(Found->Path, Image);
  EXPECT_STREQ(dwarfLocationName(Found->Location), "input");
}

TEST(DebugInfoDiscovery, LinuxELFChecksBothWrapperAndPayloadBeforeUsingDWARF) {
  ScratchDir Dir;
  const auto Bytes =
      makeELFDWARFReturnFixture(DWARFReturnFixtureKind::PointerSizeAbsent);
  auto Wrapped = linux_test::bzImage(llvm::toStringRef(Bytes));
  const auto Path =
      Dir.writeBytes("vmlinuz", llvm::arrayRefFromStringRef(Wrapped));
  const auto Inner =
      LinuxBootLoader::elfPayload(llvm::arrayRefFromStringRef(Wrapped));
  ASSERT_EQ(Inner, Bytes);
  const auto Source = findDWARF(Path, BinaryFormat::ELF, Inner);
  ASSERT_TRUE(Source);
  EXPECT_EQ(Source->Path, Path);
  EXPECT_EQ(Source->Location, DWARFLocation::Input);
  DebugInfoResult Result;
  {
    auto Image = LinuxBootLoader().load(Path);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_TRUE(Image->LinuxContainer);
    Result = loadDebugInfo(Path, *Image);
    ASSERT_TRUE(bool(Result)) << Result.Error;
    EXPECT_EQ(Result.Kind, DebugInfoKind::DWARF);
    EXPECT_TRUE(Result.Context->hasAuthenticatedFunctionSignatures());
    // Mutating the loader snapshot must not authorize different inner bytes.
    Image->Raw.back() ^= 1;
    EXPECT_FALSE(loadDebugInfo(Path, *Image));
    Image->Raw.back() ^= 1;
    // A changed setup stub still has a byte-identical ELF payload.
    Wrapped[0] ^= 1;
    Dir.writeBytes("vmlinuz", llvm::arrayRefFromStringRef(Wrapped));
    EXPECT_FALSE(loadDebugInfo(Path, *Image));
  }
  EXPECT_FALSE(Result.Context->allFunctions().empty());
}

TEST(DebugInfoDiscovery, FindsDWARFInASplitFileBesideAStrippedImage) {
  ScratchDir Dir;
  const auto Image = Dir.writeBytes("image", makeELFObjectExtentFixture());
  const auto Companion = Dir.writeBytes(
      "image.debug",
      makeELFDWARFReturnFixture(DWARFReturnFixtureKind::PointerSizeAbsent));
  const auto Found = findDWARF(Image, BinaryFormat::ELF);
  ASSERT_TRUE(Found);
  EXPECT_EQ(Found->Location, DWARFLocation::Beside);
  EXPECT_EQ(Found->Path, Companion);
  EXPECT_STREQ(dwarfLocationName(Found->Location), "beside");
}

TEST(DebugInfoDiscovery, FindsNoDWARFWithoutSectionsCompanionOrFormat) {
  ScratchDir Dir;
  const auto Image = Dir.writeBytes("image", makeELFObjectExtentFixture());
  // A companion without compile units holds no DWARF either.
  Dir.writeBytes("image.debug", makeELFObjectExtentFixture());
  EXPECT_FALSE(findDWARF(Image, BinaryFormat::ELF));
  // A PE carries its debug information in a PDB, which findDWARF never
  // reports, whatever the file holds.
  const auto PE = Dir.writeBytes(
      "probe.exe",
      makeELFDWARFReturnFixture(DWARFReturnFixtureKind::PointerSizeAbsent));
  EXPECT_FALSE(findDWARF(PE, BinaryFormat::COFF));
  EXPECT_FALSE(findDWARF(Dir.path("missing"), BinaryFormat::ELF));
}

TEST(DebugInfoDiscovery, DeclinedDWARFLeavesTheImageWithoutIt) {
  ScratchDir Dir;
  const auto Bytes =
      makeELFDWARFReturnFixture(DWARFReturnFixtureKind::PointerSizeAbsent);
  const auto Image = Dir.writeBytes("image", Bytes);
  const BinaryImage Img = makeELFImage(Bytes);

  const DebugInfoResult Read = loadDebugInfo(Image, Img);
  EXPECT_EQ(Read.Kind, DebugInfoKind::DWARF);
  EXPECT_TRUE(Read);

  DebugInfoRequest Declined;
  Declined.SearchDWARF = false;
  const DebugInfoResult Skipped = loadDebugInfo(Image, Img, Declined);
  EXPECT_EQ(Skipped.Kind, DebugInfoKind::None);
  EXPECT_FALSE(Skipped);
  EXPECT_TRUE(Skipped.Error.empty());
}

TEST(DebugInfoDiscovery, ImagesThatDescribeThemselvesReadNoDebugInfo) {
  EXPECT_TRUE(searchesDebugInfo(Arch::X64));
  EXPECT_TRUE(searchesDebugInfo(Arch::AArch64));
  EXPECT_FALSE(searchesDebugInfo(Arch::EVM));
  EXPECT_FALSE(searchesDebugInfo(Arch::SBF));
}

//===----------------------------------------------------------------------===//
// Linker MAPs held against their images, and the rank of their names
//===----------------------------------------------------------------------===//

/// The layout of a safety fixture image, as a MAP is held against it.
MapImageLayout fixtureLayout(llvm::StringRef Name) {
  auto Buffer = llvm::MemoryBuffer::getFile(safetyFixture(Name).string());
  if (!Buffer) {
    ADD_FAILURE() << "cannot read " << Name.str();
    return {};
  }
  auto Layout = readMapImageLayout((*Buffer)->getMemBufferRef());
  if (!Layout) {
    ADD_FAILURE() << llvm::toString(Layout.takeError());
    return {};
  }
  return std::move(*Layout);
}

std::string fixtureText(llvm::StringRef Name) {
  std::ifstream Input(safetyFixture(Name), std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(Input), {});
}

std::vector<uint8_t> fixtureBytes(const std::filesystem::path &Path) {
  std::ifstream Input(Path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(Input), {});
}

/// Sets an environment variable for the life of the object.
class ScopedEnvironment {
public:
  ScopedEnvironment(const char *Name, const std::string &Value) : Name(Name) {
    if (const char *Old = std::getenv(Name))
      Previous = Old;
    set(Value.c_str());
  }
  ~ScopedEnvironment() { set(Previous ? Previous->c_str() : nullptr); }

private:
  void set(const char *Value) {
#ifdef _WIN32
    _putenv_s(Name, Value ? Value : "");
#else
    if (Value)
      ::setenv(Name, Value, 1);
    else
      ::unsetenv(Name);
#endif
  }

  const char *Name;
  std::optional<std::string> Previous;
};

TEST(MapFileTest, LinkerMapsHoldAgainstTheImagesTheyWereWrittenFor) {
  const std::pair<llvm::StringRef, llvm::StringRef> Pairs[] = {
      {"safety_cases_elf_x64", "safety_cases_elf_x64.map"},
      {"safety_cases_elf_arm64", "safety_cases_elf_arm64.map"},
      {"safety_cases_macho_x64", "safety_cases_macho_x64.map"},
      {"safety_cases_macho_arm64", "safety_cases_macho_arm64.map"},
      {"safety_cases_pe_x64.exe", "safety_cases_pe_x64.exe.map"},
      {"safety_cases_pe_arm64.exe", "safety_cases_pe_arm64.exe.map"}};
  for (const auto &[Image, Map] : Pairs) {
    SCOPED_TRACE(Map.str());
    const MapRead Read = readMapFile(safetyFixture(Map), fixtureLayout(Image));
    ASSERT_TRUE(Read.Context);
    EXPECT_EQ(Read.Check.Match, MapMatch::Consistent);
    EXPECT_EQ(Read.Check.Reason, MapMismatch::None);
    EXPECT_GT(Read.Check.Functions, 0u);
    EXPECT_EQ(Read.Check.Outside, 0u);
  }
}

TEST(MapFileTest, AMapThatPlacesASectionElsewhereDescribesAnotherBuild) {
  ScratchDir Dir;
  std::string Text = fixtureText("safety_cases_elf_x64.map");
  // The same link with .text one byte longer.
  const std::string Row = "1a70             1a70      351    16 .text";
  const size_t At = Text.find(Row);
  ASSERT_NE(At, std::string::npos);
  Text.replace(At, Row.size(), "1a70             1a70      352    16 .text");
  const MapRead Read = readMapFile(Dir.write("other.map", Text),
                                   fixtureLayout("safety_cases_elf_x64"));
  ASSERT_TRUE(Read.Context);
  EXPECT_EQ(Read.Check.Match, MapMatch::Mismatch);
  EXPECT_EQ(Read.Check.Reason, MapMismatch::Section);
  EXPECT_EQ(Read.Check.MapPlaced.Name, ".text");
  EXPECT_EQ(Read.Check.MapPlaced.Size, 0x352u);
  EXPECT_EQ(Read.Check.ImagePlaced.Size, 0x351u);
  EXPECT_EQ(describeMapMismatch(Read.Check),
            "it places .text at 0x1A70 (0x352 bytes), the image has .text at "
            "0x1A70 (0x351 bytes)");
}

// GNU ld lists a PE section at the size it takes in the file, rounded up to
// the file alignment, where lld lists its virtual size.
TEST(MapFileTest, AGNUMapSizesAPESectionAsTheFileHoldsIt) {
  MapImageLayout Layout;
  Layout.Format = BinaryFormat::COFF;
  Layout.Base = 0x140000000;
  Layout.Sections.push_back(
      {{}, ".text", 0x140001000, 0x1890, /*FileSize=*/0x1a00, true});
  Layout.Sections.push_back(
      {{}, ".bss", 0x140007000, 0x180, /*FileSize=*/0, false});
  const auto map = [](llvm::StringRef TextSize) {
    return "Linker script and memory map\n\n"
           ".text           0x0000000140001000     " +
           TextSize.str() +
           "\n"
           " .text          0x0000000140001480       0xc0 demo.o\n"
           "                0x0000000140001480                main\n"
           ".bss            0x0000000140007000      0x180\n";
  };
  ScratchDir Dir;
  for (llvm::StringRef Size : {"0x1a00", "0x1890"}) {
    SCOPED_TRACE(Size.str());
    const MapRead Read = readMapFile(Dir.write("demo.map", map(Size)), Layout);
    ASSERT_TRUE(Read.Context);
    EXPECT_EQ(Read.Facts.Dialect, MapDialect::GNU);
    EXPECT_EQ(Read.Check.Match, MapMatch::Consistent);
  }
  const MapRead Other =
      readMapFile(Dir.write("other.map", map("0x1c00")), Layout);
  EXPECT_EQ(Other.Check.Match, MapMatch::Mismatch);
  EXPECT_EQ(Other.Check.Reason, MapMismatch::Section);
}

TEST(MapFileTest, ALinkExeMapIsVerifiedByTheBuildStampItRecords) {
  const auto map = [](llvm::StringRef Stamp) {
    return " safety_cases_pe_x64\n\n Timestamp is " + Stamp.str() +
           " (Thu Oct 16 00:00:00 2026)\n\n"
           " Preferred load address is 0000000140000000\n\n"
           " Start         Length     Name                   Class\n"
           " 0001:00000000 000003d6H .text                   CODE\n\n"
           "  Address         Publics by Value              Rva+Base"
           "       Lib:Object\n\n"
           " 0001:00000250       main                       0000000140001250 "
           "f   safety_cases_pe_x64.obj\n";
  };
  ScratchDir Dir;
  const MapImageLayout Layout = fixtureLayout("safety_cases_pe_x64.exe");
  ASSERT_TRUE(Layout.Stamp);
  EXPECT_EQ(*Layout.Stamp, 0xb2a0cc38u);

  const MapRead Same =
      readMapFile(Dir.write("same.map", map("b2a0cc38")), Layout);
  ASSERT_TRUE(Same.Context);
  EXPECT_EQ(Same.Check.Match, MapMatch::Verified);
  ASSERT_TRUE(Same.Facts.Stamp);
  EXPECT_EQ(Same.Context->allFunctions().front().Addr, 0x140001250u);

  const MapRead Other =
      readMapFile(Dir.write("other.map", map("b2a0cc39")), Layout);
  EXPECT_EQ(Other.Check.Match, MapMatch::Mismatch);
  EXPECT_EQ(Other.Check.Reason, MapMismatch::Stamp);
  EXPECT_EQ(Other.Check.MapStamp, 0xb2a0cc39u);
  EXPECT_EQ(Other.Check.ImageStamp, 0xb2a0cc38u);
  EXPECT_EQ(describeMapMismatch(Other.Check),
            "it records the build stamp b2a0cc39, the image b2a0cc38");
}

// link.exe also lists the names MSVC gives places inside a function, such as
// the end of a catch block's prologue. A function cut in two there loses what
// its prologue kept.
TEST(MapFileTest, ALinkExeMapNamesNoFunctionWhereACompilerNamedAPlace) {
  ScratchDir Dir;
  const MapRead Read = readMapFile(
      Dir.write(
          "places.map",
          " safety_cases_pe_x64\n\n Timestamp is b2a0cc38"
          " (Thu Oct 16 00:00:00 2026)\n\n"
          " Preferred load address is 0000000140000000\n\n"
          " Start         Length     Name                   Class\n"
          " 0001:00000000 000003d6H .text                   CODE\n\n"
          "  Address         Publics by Value              Rva+Base"
          "       Lib:Object\n\n"
          " 0001:00000250       main                       0000000140001250 "
          "f   a.obj\n"
          " 0001:00000264       $LN5                       0000000140001264 "
          "    a.obj\n"
          " 0001:00000268       $ehgcr_0_5                 0000000140001268 "
          "    a.obj\n"
          " 0001:000002b0       ?catch$0@?0??work@@YAHH@Z@4HA "
          "00000001400012b0     a.obj\n"
          " 0001:000002bd       __catch$?work@@YAHH@Z$0    00000001400012bd "
          "    a.obj\n"
          " 0001:000002e0       $LNkFeedback               00000001400012e0 "
          "    a.obj\n"),
      fixtureLayout("safety_cases_pe_x64.exe"));
  ASSERT_TRUE(Read.Context);
  std::vector<std::pair<std::string, va_t>> Names;
  for (const FunctionSym &F : Read.Context->allFunctions())
    Names.emplace_back(F.Name, F.Addr);
  EXPECT_EQ(Names, (std::vector<std::pair<std::string, va_t>>{
                       {"main", 0x140001250},
                       {"?catch$0@?0??work@@YAHH@Z@4HA", 0x1400012b0},
                       {"$LNkFeedback", 0x1400012e0}}));
  EXPECT_FALSE(Read.Context->resolveDataObject(0x1400012bd));
}

// IDA's "Create MAP file" writes segment:offset publics without link.exe's
// Rva+Base column, numbers a PE's segments as the PE numbers its sections
// and states the address itself for an ELF image, and lists the names it made
// up from addresses beside the program's.
TEST(MapFileTest, IDAMapsPlaceTheirNamesWhereTheImageHasThem) {
  ScratchDir Dir;
  const MapRead PE = readMapFile(
      Dir.write("pe.map",
                " Start         Length     Name                   Class\n"
                " 0002:0000000000000000 000000000000003D6H .text"
                "                  CODE\n"
                " 0003:0000000000000000 000000000000002C0H .rdata"
                "                 DATA\n\n"
                "  Address         Publics by Value\n\n"
                " 00000001:0000000000000000       sub_140001000\n"
                " 00000001:0000000000000034       algn_140001034\n"
                " 00000001:0000000000000250       start\n"
                " 00000001:00000000000002B0       interproc_budget_entry\n"
                " 00000002:0000000000000000       VarName\n\n"
                "Program entry point at 0001:0000000000000250\n"),
      fixtureLayout("safety_cases_pe_x64.exe"));
  ASSERT_TRUE(PE.Context);
  const std::vector<FunctionSym> Functions = PE.Context->allFunctions();
  ASSERT_EQ(Functions.size(), 2u);
  EXPECT_EQ(Functions[0].Name, "start");
  EXPECT_EQ(Functions[0].Addr, 0x140001250u);
  EXPECT_EQ(Functions[1].Name, "interproc_budget_entry");
  EXPECT_EQ(Functions[1].Addr, 0x1400012b0u);
  const std::vector<DataObjectSym> Data = PE.Context->allDataObjects();
  ASSERT_EQ(Data.size(), 1u);
  EXPECT_EQ(Data[0].Name, "VarName");
  EXPECT_EQ(Data[0].Addr, 0x140002000u);
  EXPECT_EQ(PE.Check.Outside, 0u);

  const MapRead ELF = readMapFile(
      Dir.write("elf.map",
                " Start         Length     Name                   Class\n"
                " 0008:0000000000000000 00000000000000351H .text"
                "                  CODE\n\n"
                "  Address         Publics by Value\n\n"
                " 00000008:0000000000001A70       tainted_stack_overflow\n"
                " 00000008:0000000000001CE0       main\n"),
      fixtureLayout("safety_cases_elf_x64"));
  ASSERT_TRUE(ELF.Context);
  const std::vector<FunctionSym> ELFFunctions = ELF.Context->allFunctions();
  ASSERT_EQ(ELFFunctions.size(), 2u);
  EXPECT_EQ(ELFFunctions[0].Addr, 0x1a70u);
  EXPECT_EQ(ELFFunctions[1].Name, "main");
  EXPECT_EQ(ELFFunctions[1].Addr, 0x1ce0u);
}

/// A PE with its PDB, and a MAP named \p MapName beside it that calls main
/// otherwise, in \p Dir.
std::filesystem::path layOutPEWithPDBAndMap(ScratchDir &Dir,
                                            llvm::StringRef MapName) {
  const auto Image =
      Dir.writeBytes("safety_cases_pe_x64.exe",
                     fixtureBytes(safetyFixture("safety_cases_pe_x64.exe")));
  Dir.writeBytes("safety_cases_pe_x64.pdb",
                 fixtureBytes(safetyFixture("safety_cases_pe_x64.pdb")));
  std::string Map = fixtureText("safety_cases_pe_x64.exe.map");
  const std::string Main = "                 main";
  const size_t At = Map.find(Main);
  EXPECT_NE(At, std::string::npos);
  if (At != std::string::npos)
    Map.replace(At, Main.size(), "                 map_says_main");
  Dir.write(MapName, Map);
  return Image;
}

TEST(LoadDebugInfoTest, TheMapBesideAnImageItsPDBDescribesStaysUnread) {
  ScratchDir Dir;
  const auto Path = layOutPEWithPDBAndMap(Dir, "safety_cases_pe_x64.exe.map");
  auto Img = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());

  DebugInfoResult Found = loadDebugInfo(Path, *Img);
  ASSERT_TRUE(static_cast<bool>(Found)) << Found.Error;
  EXPECT_EQ(Found.Kind, DebugInfoKind::PDB);
  EXPECT_EQ(Found.Supplement, nullptr);
  ASSERT_EQ(Found.Files.size(), 1u);

  // Declined, the PDB leaves the MAP to name the image; declined too, the
  // MAP leaves it unnamed.
  DebugInfoRequest NoPDB;
  NoPDB.SearchPDB = false;
  const DebugInfoResult MapOnly = loadDebugInfo(Path, *Img, NoPDB);
  EXPECT_EQ(MapOnly.Kind, DebugInfoKind::Map);
  ASSERT_EQ(MapOnly.Files.size(), 1u);
  EXPECT_EQ(MapOnly.Files[0].Dialect, MapDialect::LLDCOFF);
  EXPECT_EQ(MapOnly.Files[0].Check.Match, MapMatch::Consistent);
  NoPDB.SearchMap = false;
  EXPECT_FALSE(loadDebugInfo(Path, *Img, NoPDB));
}

TEST(LoadDebugInfoTest, ANamedMapFillsOnlyWhatThePDBLeavesUnnamed) {
  ScratchDir Dir;
  const auto Path = layOutPEWithPDBAndMap(Dir, "named.map");
  auto Img = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());

  DebugInfoRequest Req;
  Req.MapPath = Dir.path("named.map");
  DebugInfoResult Found = loadDebugInfo(Path, *Img, Req);
  ASSERT_TRUE(static_cast<bool>(Found)) << Found.Error;
  EXPECT_EQ(Found.Kind, DebugInfoKind::PDB);
  ASSERT_NE(Found.Supplement, nullptr);
  ASSERT_EQ(Found.Files.size(), 2u);
  EXPECT_EQ(Found.Files[0].Kind, DebugInfoKind::PDB);
  EXPECT_EQ(Found.Files[1].Kind, DebugInfoKind::Map);

  applyDebugInfo(*Img, Found);
  const Symbol *Main = findFunc(*Img, 0x140001250);
  ASSERT_NE(Main, nullptr);
  EXPECT_EQ(Main->Name, "main");
  EXPECT_GT(Found.Files[0].Applied, 0u);
}

TEST(LoadDebugInfoTest, AMapOfAnotherBuildIsPassedOverOrRefused) {
  ScratchDir Dir;
  const auto Image =
      Dir.writeBytes("safety_cases_elf_x64",
                     fixtureBytes(safetyFixture("safety_cases_elf_x64")));
  std::string Text = fixtureText("safety_cases_elf_x64.map");
  const std::string Row = "1a70             1a70      351    16 .text";
  const size_t At = Text.find(Row);
  ASSERT_NE(At, std::string::npos);
  Text.replace(At, Row.size(), "1a70             1a70      352    16 .text");
  Dir.write("safety_cases_elf_x64.map", Text);
  auto Img = loadBinary(Image);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());

  // Beside the binary it is passed over.
  DebugInfoRequest NoDWARF;
  NoDWARF.SearchDWARF = false;
  const DebugInfoResult Beside = loadDebugInfo(Image, *Img, NoDWARF);
  EXPECT_FALSE(Beside);
  EXPECT_TRUE(Beside.Error.empty());

  // Named, it is refused, unless the request takes it unchecked.
  DebugInfoRequest Named = NoDWARF;
  Named.MapPath = Dir.path("safety_cases_elf_x64.map");
  const DebugInfoResult Refused = loadDebugInfo(Image, *Img, Named);
  EXPECT_FALSE(Refused);
  EXPECT_NE(Refused.Error.find("describes another build: it places .text"),
            std::string::npos)
      << Refused.Error;
  Named.UncheckedMap = true;
  const DebugInfoResult Taken = loadDebugInfo(Image, *Img, Named);
  ASSERT_TRUE(static_cast<bool>(Taken)) << Taken.Error;
  EXPECT_EQ(Taken.Kind, DebugInfoKind::Map);
  EXPECT_EQ(Taken.Files[0].Check.Match, MapMatch::Mismatch);
}

//===----------------------------------------------------------------------===//
// Separate DWARF files, as GDB finds them and as a user names them
//===----------------------------------------------------------------------===//

TEST(DebugInfoDiscovery, FindsTheCompanionADebugDirectoryKeepsByBuildID) {
  ScratchDir Dir;
  const auto Image = Dir.writeBytes(
      "companion.so", fixtureBytes(companionFixture("companion.so")));
  const auto Store = Dir.path("debug");
  const auto Kept = Store / ".build-id" / "76" /
                    "8168543f774654eb07639c4447a657c2bc40ae.debug";
  std::filesystem::create_directories(Kept.parent_path());
  std::filesystem::copy_file(companionFixture("companion.so.debug"), Kept);
  ScopedEnvironment Directories("NEVERD_DEBUG_FILE_DIRECTORY", Store.string());

  const auto Found = findDWARF(Image, BinaryFormat::ELF);
  ASSERT_TRUE(Found);
  EXPECT_EQ(Found->Location, DWARFLocation::BuildID);
  EXPECT_EQ(Found->Path, Kept);
  EXPECT_STREQ(dwarfLocationName(Found->Location), "build-id");

  auto Img = loadBinary(Image);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  const DebugInfoResult Read = loadDebugInfo(Image, *Img);
  ASSERT_TRUE(static_cast<bool>(Read)) << Read.Error;
  EXPECT_EQ(Read.Kind, DebugInfoKind::DWARF);
  EXPECT_EQ(Read.Path, Kept);
  EXPECT_FALSE(Read.Context->hasAuthenticatedObjectExtents());

  // The bytes the image was read from say which companion is its own, whatever
  // has become of the file since.
  ASSERT_TRUE(std::filesystem::remove(Image));
  const DebugInfoResult Later = loadDebugInfo(Image, *Img);
  ASSERT_TRUE(static_cast<bool>(Later)) << Later.Error;
  EXPECT_EQ(Later.Path, Kept);
}

TEST(DebugInfoDiscovery, FindsTheCompanionTheDebugLinkNamesByItsCRC) {
  ScratchDir Dir;
  ScopedEnvironment Directories("NEVERD_DEBUG_FILE_DIRECTORY",
                                Dir.path("none").string());
  const auto Image = Dir.writeBytes(
      "image.so", fixtureBytes(companionFixture("companion-nobuildid.so")));
  // The link names companion.debug, not a name the image's own suggests.
  const auto Linked = Dir.writeBytes(
      "companion.debug", fixtureBytes(companionFixture("companion.debug")));
  const auto Found = findDWARF(Image, BinaryFormat::ELF);
  ASSERT_TRUE(Found);
  EXPECT_EQ(Found->Location, DWARFLocation::DebugLink);
  EXPECT_EQ(Found->Path, Linked);

  // A file of that name with other contents is another build's.
  std::vector<uint8_t> Other =
      fixtureBytes(companionFixture("companion.debug"));
  Other.back() ^= 0xff;
  Dir.writeBytes("companion.debug", Other);
  EXPECT_FALSE(findDWARF(Image, BinaryFormat::ELF));
}

// Distribution debug packages ship their DWARF compressed; the reader sees
// the sections expanded whether or not the LLVM it uses has a decompressor.
TEST(LoadDebugInfoTest, CompressedDWARFSectionsReadExpanded) {
  ScratchDir Dir;
  ScopedEnvironment Directories("NEVERD_DEBUG_FILE_DIRECTORY",
                                Dir.path("none").string());
  const std::vector<uint8_t> Compressed =
      fixtureBytes(companionFixture("companion-zlib.debug"));
  const auto Expanded = expandCompressedSections(llvm::toStringRef(Compressed));
  ASSERT_TRUE(Expanded);
  EXPECT_GT(Expanded->bytes().size(), Compressed.size());
  const std::vector<uint8_t> Plain =
      fixtureBytes(companionFixture("companion.so.debug"));
  EXPECT_FALSE(expandCompressedSections(llvm::toStringRef(Plain)));
  EXPECT_TRUE(hasDWARFUnits(companionFixture("companion-zlib.debug")));

  const auto Image = Dir.writeBytes(
      "image.so", fixtureBytes(companionFixture("companion.so")));
  auto Img = loadBinary(Image);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  DebugInfoRequest Req;
  Req.DWARFPath = companionFixture("companion-zlib.debug");
  const DebugInfoResult Read = loadDebugInfo(Image, *Img, Req);
  ASSERT_TRUE(static_cast<bool>(Read)) << Read.Error;
  const std::vector<FunctionSym> Functions = Read.Context->allFunctions();
  EXPECT_TRUE(
      std::any_of(Functions.begin(), Functions.end(), [](const FunctionSym &F) {
        return F.Name == "also_named_by_dwarf";
      }));
}

/// The ELF file \p File with its section \p Name compressed as zlib leaves
/// bytes it cannot shorten, in one stored block.
std::vector<uint8_t> withStoredSection(std::vector<uint8_t> File,
                                       llvm::StringRef Name) {
  using ELF = llvm::object::ELF64LE;
  const auto Read = llvm::cantFail(
      llvm::object::ELFFile<ELF>::create(llvm::toStringRef(File)));
  const auto Sections = llvm::cantFail(Read.sections());
  for (size_t Index = 0; Index < Sections.size(); ++Index) {
    ELF::Shdr Header = Sections[Index];
    if (llvm::cantFail(Read.getSectionName(Header)) != Name)
      continue;
    const std::vector<uint8_t> Plain =
        llvm::cantFail(Read.getSectionContents(Header)).vec();
    const size_t HeaderAt =
        Read.getHeader().e_shoff + Index * sizeof(ELF::Shdr);
    File.resize(llvm::alignTo(File.size(), alignof(uint64_t)));
    ELF::Chdr Compression{};
    Compression.ch_type = llvm::ELF::ELFCOMPRESS_ZLIB;
    Compression.ch_size = Plain.size();
    Compression.ch_addralign = 1;
    Header.sh_offset = File.size();
    Header.sh_flags = Header.sh_flags | llvm::ELF::SHF_COMPRESSED;
    const auto *At = reinterpret_cast<const uint8_t *>(&Compression);
    File.insert(File.end(), At, At + sizeof(Compression));
    File.insert(File.end(), {0x78, 0x01, 0x01});
    appendU16LE(File, static_cast<uint16_t>(Plain.size()));
    appendU16LE(File, static_cast<uint16_t>(~Plain.size()));
    File.insert(File.end(), Plain.begin(), Plain.end());
    const uint32_t Sum = compression::adler32(Plain);
    for (const int Shift : {24, 16, 8, 0})
      File.push_back(static_cast<uint8_t>(Sum >> Shift));
    Header.sh_size = File.size() - Header.sh_offset;
    std::memcpy(File.data() + HeaderAt, &Header, sizeof(Header));
    return File;
  }
  ADD_FAILURE() << "no section " << Name.str();
  return File;
}

// Loading reads no line table, so a compressed one stays so until a source
// line is asked for.  One that is broken costs the lines and nothing else.
TEST(LoadDebugInfoTest, CompressedLineTablesAreExpandedWhenALineIsRead) {
  const std::vector<uint8_t> Plain =
      fixtureBytes(companionFixture("companion.so.debug"));
  const std::vector<uint8_t> Stored = withStoredSection(Plain, ".debug_line");
  std::vector<uint8_t> Broken = Stored;
  Broken.back() ^= 1;
  ScratchDir Dir;
  const auto read = [&](llvm::StringRef Name,
                        const std::vector<uint8_t> &Bytes) {
    return DWARFDebugContext::load(Dir.writeBytes(Name.str(), Bytes),
                                   BinaryFormat::ELF, DWARFLoadTrust::InImage,
                                   Bytes);
  };
  const auto FromPlain = read("plain.debug", Plain);
  const auto FromStored = read("stored.debug", Stored);
  const auto FromBroken = read("broken.debug", Broken);
  const auto Functions = FromPlain->allFunctions();
  ASSERT_FALSE(Functions.empty());
  EXPECT_EQ(FromStored->allFunctions().size(), Functions.size());
  EXPECT_EQ(FromBroken->allFunctions().size(), Functions.size());
  for (const FunctionSym &Function : Functions) {
    const auto Line = FromPlain->sourceLocation(Function.Addr);
    ASSERT_TRUE(Line);
    const auto Same = FromStored->sourceLocation(Function.Addr);
    ASSERT_TRUE(Same);
    EXPECT_EQ(Same->File, Line->File);
    EXPECT_EQ(Same->Line, Line->Line);
    EXPECT_FALSE(FromBroken->sourceLocation(Function.Addr));
  }
}

/// An object of the function `f` at [0x1000, 0x1010), whose local `count` a
/// list of locations puts 24 bytes below the caller's frame: one of DWARF 4's
/// .debug_loc, or of the .debug_loclists that \p Version 5 has.
std::vector<uint8_t> makeELFDWARFLocationsFixture(unsigned Version) {
  using namespace llvm::dwarf;
  std::vector<uint8_t> Abbrev, Info, Lists;
  appendULEB(Abbrev, 1);
  appendULEB(Abbrev, DW_TAG_compile_unit);
  Abbrev.push_back(DW_CHILDREN_yes);
  appendAttributeSpec(Abbrev, DW_AT_low_pc, DW_FORM_addr);
  if (Version == 5)
    appendAttributeSpec(Abbrev, DW_AT_loclists_base, DW_FORM_sec_offset);
  Abbrev.insert(Abbrev.end(), {0, 0});
  appendULEB(Abbrev, 2);
  appendULEB(Abbrev, DW_TAG_subprogram);
  Abbrev.push_back(DW_CHILDREN_yes);
  appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
  appendAttributeSpec(Abbrev, DW_AT_low_pc, DW_FORM_addr);
  appendAttributeSpec(Abbrev, DW_AT_high_pc, DW_FORM_data4);
  appendAttributeSpec(Abbrev, DW_AT_frame_base, DW_FORM_exprloc);
  Abbrev.insert(Abbrev.end(), {0, 0});
  appendULEB(Abbrev, 3);
  appendULEB(Abbrev, DW_TAG_variable);
  Abbrev.push_back(DW_CHILDREN_no);
  appendAttributeSpec(Abbrev, DW_AT_name, DW_FORM_string);
  appendAttributeSpec(Abbrev, DW_AT_type, DW_FORM_ref4);
  appendAttributeSpec(Abbrev, DW_AT_location,
                      Version == 5 ? DW_FORM_loclistx : DW_FORM_sec_offset);
  Abbrev.insert(Abbrev.end(), {0, 0});
  appendULEB(Abbrev, 4);
  appendULEB(Abbrev, DW_TAG_base_type);
  Abbrev.push_back(DW_CHILDREN_no);
  appendAttributeSpec(Abbrev, DW_AT_byte_size, DW_FORM_data1);
  appendAttributeSpec(Abbrev, DW_AT_encoding, DW_FORM_data1);
  Abbrev.insert(Abbrev.end(), {0, 0, 0});

  constexpr uint8_t Below[] = {DW_OP_fbreg, 0x68}; // SLEB128 -24
  if (Version == 5) {
    appendU32LE(Lists, 0);
    appendU16LE(Lists, 5);
    Lists.insert(Lists.end(), {8, 0});
    appendU32LE(Lists, 1);
    appendU32LE(Lists, 4); // the first list, after its own offset
    Lists.push_back(DW_LLE_start_length);
    appendU64LE(Lists, 0x1000);
    Lists.insert(Lists.end(), {16, sizeof(Below)});
    Lists.insert(Lists.end(), std::begin(Below), std::end(Below));
    Lists.push_back(DW_LLE_end_of_list);
    patchU32LE(Lists, 0, static_cast<uint32_t>(Lists.size() - 4));
  } else {
    appendU64LE(Lists, 0); // from the unit's own address
    appendU64LE(Lists, 16);
    appendU16LE(Lists, sizeof(Below));
    Lists.insert(Lists.end(), std::begin(Below), std::end(Below));
    Lists.insert(Lists.end(), 16, 0);
  }

  appendU32LE(Info, 0);
  appendU16LE(Info, static_cast<uint16_t>(Version));
  if (Version == 5)
    Info.insert(Info.end(), {DW_UT_compile, 8});
  appendU32LE(Info, 0);
  if (Version != 5)
    Info.push_back(8);
  appendULEB(Info, 1);
  appendU64LE(Info, 0x1000);
  if (Version == 5)
    appendU32LE(Info, 12); // the offsets follow the lists' header
  const auto Long = static_cast<uint32_t>(Info.size());
  appendULEB(Info, 4);
  Info.insert(Info.end(), {8, DW_ATE_signed});
  appendULEB(Info, 2);
  Info.insert(Info.end(), {'f', 0});
  appendU64LE(Info, 0x1000);
  appendU32LE(Info, 16);
  Info.insert(Info.end(), {1, DW_OP_call_frame_cfa});
  appendULEB(Info, 3);
  Info.insert(Info.end(), {'c', 'o', 'u', 'n', 't', 0});
  appendU32LE(Info, Long);
  if (Version == 5)
    appendULEB(Info, 0);
  else
    appendU32LE(Info, 0);
  Info.insert(Info.end(), {0, 0});
  patchU32LE(Info, 0, static_cast<uint32_t>(Info.size() - 4));

  const std::string YAML =
      llvm::formatv(
          "--- !ELF\nFileHeader: {{ Class: ELFCLASS64, Data: ELFDATA2LSB, "
          "Type: ET_EXEC, Machine: EM_X86_64 }\nSections:\n"
          "  - {{ Name: .text, Type: SHT_PROGBITS, Flags: [ SHF_ALLOC, "
          "SHF_EXECINSTR ], Address: 0x1000, Size: 16 }\n"
          "  - {{ Name: .debug_abbrev, Type: SHT_PROGBITS, Content: \"{0}\" }\n"
          "  - {{ Name: .debug_info, Type: SHT_PROGBITS, Content: \"{1}\" }\n"
          "  - {{ Name: {2}, Type: SHT_PROGBITS, Content: \"{3}\" }\n",
          llvm::toHex(Abbrev), llvm::toHex(Info),
          Version == 5 ? ".debug_loclists" : ".debug_loc", llvm::toHex(Lists))
          .str();
  llvm::SmallVector<char, 0> Storage;
  std::string Diagnostic;
  EXPECT_TRUE(llvm::yaml::yaml2ObjectFile(
      Storage, YAML, [&](const llvm::Twine &T) { Diagnostic = T.str(); }))
      << Diagnostic;
  return {Storage.begin(), Storage.end()};
}

// Nor are lists of locations expanded before an attribute that refers to one
// is read.  Broken ones cost the locations and nothing else.
TEST(LoadDebugInfoTest, CompressedLocationListsAreExpandedWhenOneIsRead) {
  for (const unsigned Version : {4u, 5u}) {
    SCOPED_TRACE(Version);
    const std::vector<uint8_t> Plain = makeELFDWARFLocationsFixture(Version);
    const std::vector<uint8_t> Stored = withStoredSection(
        Plain, Version == 5 ? ".debug_loclists" : ".debug_loc");
    std::vector<uint8_t> Broken = Stored;
    Broken.back() ^= 1;
    ScratchDir Dir;
    using File = std::tuple<const char *, const std::vector<uint8_t> *, bool>;
    for (const auto &[Name, Bytes, Located] :
         {File{"plain.debug", &Plain, true},
          File{"stored.debug", &Stored, true},
          File{"broken.debug", &Broken, false}}) {
      SCOPED_TRACE(Name);
      const auto Context = DWARFDebugContext::load(
          Dir.writeBytes(Name, *Bytes), BinaryFormat::ELF,
          DWARFLoadTrust::InImage, *Bytes);
      ASSERT_TRUE(Context && Context->hasInfo());
      const auto Functions = Context->allFunctions();
      ASSERT_EQ(Functions.size(), 1u);
      EXPECT_EQ(Functions[0].Name, "f");
      const auto Local = Context->resolveVariableAt(0x1000, 0x1004, -24);
      EXPECT_EQ(Local.Status, Located ? VariableExtentLookupStatus::Unique
                                      : VariableExtentLookupStatus::NotFound);
      EXPECT_EQ(Local.Variable.Name, Located ? "count" : "");
    }
  }
}

// Where a function's registers stand is read for the variables that count from
// them, unless no one will ask for those.
TEST(LoadDebugInfoTest, FrameRegistersAreReadWhereVariablesMayBeAskedFor) {
  const std::vector<uint8_t> Bytes = makeELFDWARFLocationsFixture(4);
  ScratchDir Dir;
  const auto Path = Dir.writeBytes("frame.elf", Bytes);
  BinaryImage Img;
  Img.Format = BinaryFormat::ELF;
  Img.Arch = Arch::X64;
  Img.Raw = Bytes;
  // The frame of `f` begins 16 bytes above the stack pointer it is entered
  // with, not the 8 of a call, which is the answer without a description.
  DwarfCIE CIE;
  CFIInstruction Rule;
  Rule.Kind = CFIOpKind::DefCFA;
  Rule.Register = 7;
  Rule.Offset = 16;
  CIE.InitialInstructions = {Rule};
  Img.ExceptionMetadata.CIEs = {CIE};
  ExceptionFunction Function;
  Function.CodeRange = {0x1000, 0x1010};
  Function.Kind = RuntimeFunctionKind::Primary;
  Function.Dwarf.emplace();
  Function.Dwarf->InitialLocation = 0x1000;
  Function.Dwarf->AddressRange = 16;
  Img.ExceptionMetadata.Functions = {Function};
  Img.ExceptionMetadata.rebuildIndex();
  for (const bool Asked : {true, false}) {
    SCOPED_TRACE(Asked);
    DebugInfoRequest Request;
    Request.FrameVariables = Asked;
    const DebugInfoResult Debug = loadDebugInfo(Path, Img, Request);
    ASSERT_TRUE(Debug) << Debug.Error;
    const auto Local =
        Debug.Context->resolveFrameVariable(0x1000, Asked ? -8 : -16);
    ASSERT_TRUE(Local);
    EXPECT_EQ(Local->Name, "count");
  }
}

TEST(LoadDebugInfoTest, CompressedDWARFExpansionBoundsAlignmentPadding) {
  std::vector<uint8_t> Compressed =
      fixtureBytes(companionFixture("companion-zlib.debug"));
  using ELF = llvm::object::ELF64LE;
  auto File = llvm::object::ELFFile<ELF>::create(llvm::toStringRef(Compressed));
  ASSERT_TRUE(static_cast<bool>(File)) << llvm::toString(File.takeError());
  auto Sections = File->sections();
  ASSERT_TRUE(static_cast<bool>(Sections))
      << llvm::toString(Sections.takeError());
  for (const auto &Section : *Sections) {
    if (!(Section.sh_flags & llvm::ELF::SHF_COMPRESSED))
      continue;
    const uint64_t Offset = Section.sh_offset;
    ASSERT_LE(Offset, Compressed.size());
    ASSERT_LE(sizeof(ELF::Chdr), Compressed.size() - Offset);
    ELF::Chdr Header;
    std::memcpy(&Header, Compressed.data() + Offset, sizeof(Header));
    Header.ch_addralign = 2 * limits::kMaxExpandedDebugSections;
    std::memcpy(Compressed.data() + Offset, &Header, sizeof(Header));
    EXPECT_FALSE(expandCompressedSections(llvm::toStringRef(Compressed)));
    return;
  }
  FAIL() << "fixture has no compressed section";
}

TEST(LoadDebugInfoTest, ANamedDWARFFileMustBeOfTheImagesBuildAndMachine) {
  ScratchDir Dir;
  ScopedEnvironment Directories("NEVERD_DEBUG_FILE_DIRECTORY",
                                Dir.path("none").string());
  const auto Image = Dir.writeBytes(
      "image.so", fixtureBytes(companionFixture("companion.so")));
  auto Img = loadBinary(Image);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  // Stripped and alone, the image has no DWARF to find.
  EXPECT_FALSE(loadDebugInfo(Image, *Img));

  DebugInfoRequest Req;
  Req.DWARFPath = companionFixture("companion.so.debug");
  const DebugInfoResult Read = loadDebugInfo(Image, *Img, Req);
  ASSERT_TRUE(static_cast<bool>(Read)) << Read.Error;
  EXPECT_EQ(Read.Kind, DebugInfoKind::DWARF);
  const std::vector<FunctionSym> Functions = Read.Context->allFunctions();
  EXPECT_TRUE(
      std::any_of(Functions.begin(), Functions.end(), [](const FunctionSym &F) {
        return F.Name == "named_by_dwarf";
      }));

  // Another build's: the companion's build ID with one byte changed.
  std::vector<uint8_t> Other =
      fixtureBytes(companionFixture("companion.so.debug"));
  const std::array<uint8_t, 4> BuildIDStart = {0x76, 0x81, 0x68, 0x54};
  auto At = std::search(Other.begin(), Other.end(), BuildIDStart.begin(),
                        BuildIDStart.end());
  ASSERT_NE(At, Other.end());
  *At ^= 0xff;
  Req.DWARFPath = Dir.writeBytes("other.debug", Other);
  const DebugInfoResult OtherBuild = loadDebugInfo(Image, *Img, Req);
  EXPECT_FALSE(OtherBuild);
  EXPECT_NE(OtherBuild.Error.find("another build"), std::string::npos)
      << OtherBuild.Error;

  // Another machine's.
  Req.DWARFPath = safetyFixture("safety_cases_elf_arm64");
  const DebugInfoResult OtherMachine = loadDebugInfo(Image, *Img, Req);
  EXPECT_FALSE(OtherMachine);
  EXPECT_NE(OtherMachine.Error.find("describes no x86_64 image"),
            std::string::npos)
      << OtherMachine.Error;

  // And a PE has no DWARF to name.
  Req.DWARFPath = companionFixture("companion.so.debug");
  BinaryImage PE = makePEImage();
  const DebugInfoResult NotELF = loadDebugInfo(Dir.path("probe.exe"), PE, Req);
  EXPECT_FALSE(NotELF);
  EXPECT_FALSE(NotELF.Error.empty());
}

} // anonymous namespace
