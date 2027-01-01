//===- ELFFunctionListingTests.cpp - ELF function listing tests -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../loader/IDADatabaseWriter.h"
#include "NeverDLiftFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA256.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace neverd;

// The first alias of an address names its function, so aliases keep their
// symbol table order however many other functions the image has.
TEST(ImageFunctionSymbols, ListAliasesInSymbolTableOrder) {
  constexpr va_t AliasVA = 0x800;
  constexpr int Aliases = 24;
  for (int Others : {0, 40, 400}) {
    BinaryImage Img;
    for (int Index = 0; Index < Others; ++Index)
      Img.Symbols.push_back(Symbol::makeFunc(0x10000 - Index * 0x10));
    for (int Index = 0; Index < Aliases; ++Index) {
      Symbol Alias = Symbol::makeFunc(AliasVA);
      Alias.Name = "alias_" + std::to_string(Index);
      Img.Symbols.insert(Img.Symbols.begin() + Img.Symbols.size() / 2,
                         std::move(Alias));
    }
    std::vector<std::string> Order;
    for (const Symbol *Sym : Img.getFunctionSymbols())
      if (Sym->Addr == AliasVA)
        Order.push_back(Sym->Name);
    std::vector<std::string> Expected;
    for (const Symbol &Sym : Img.Symbols)
      if (Sym.Addr == AliasVA)
        Expected.push_back(Sym.Name);
    EXPECT_EQ(Order, Expected) << Others << " other functions";
  }
}

constexpr uint64_t ImageBase = 0x400000;
constexpr uint32_t TextOff = 0x100;
constexpr uint32_t DataOff = 0x180;
constexpr uint32_t StringOff = 0x200;
constexpr uint32_t SymbolOff = 0x300;
constexpr uint32_t DynamicSymbolOff = 0x500;
constexpr uint32_t SectionNameOff = 0x700;
constexpr uint32_t SectionOff = 0x800;

// Real ELF layouts, including locals-first .symtab ordering, without invoking
// a cross compiler or executing the sample. The dynamic table repeats defined
// functions, an IFUNC resolver and data, and also contains an undefined import.
template <typename ELFT>
std::vector<uint8_t> makeELFFunctionFixture(bool DynamicFirst,
                                            bool DynamicSizeIsZero,
                                            bool ExerciseIdentity) {
  using namespace llvm::ELF;
  using Ehdr = typename ELFT::Ehdr;
  using Phdr = typename ELFT::Phdr;
  using Shdr = typename ELFT::Shdr;
  using Sym = typename ELFT::Sym;
  std::vector<uint8_t> Bytes(SectionOff + 7 * sizeof(Shdr), 0);
  auto Put = [&](size_t Offset, const auto &Record) {
    std::memcpy(Bytes.data() + Offset, &Record, sizeof(Record));
  };

  Ehdr Header{};
  std::memcpy(Header.e_ident, ElfMagic, 4);
  Header.e_ident[EI_CLASS] = ELFT::Is64Bits ? ELFCLASS64 : ELFCLASS32;
  Header.e_ident[EI_DATA] = ELFDATA2LSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_DYN;
  Header.e_machine = ELFT::Is64Bits ? EM_X86_64 : EM_386;
  Header.e_version = EV_CURRENT;
  Header.e_phoff = sizeof(Ehdr);
  Header.e_shoff = SectionOff;
  Header.e_ehsize = sizeof(Ehdr);
  Header.e_phentsize = sizeof(Phdr);
  Header.e_phnum = 1;
  Header.e_shentsize = sizeof(Shdr);
  Header.e_shnum = 7;
  Header.e_shstrndx = 6;
  Put(0, Header);

  Phdr Load{};
  Load.p_type = PT_LOAD;
  Load.p_flags = PF_R | PF_X;
  Load.p_vaddr = ImageBase;
  Load.p_paddr = ImageBase;
  Load.p_filesz = Bytes.size();
  Load.p_memsz = Bytes.size();
  Load.p_align = 0x1000;
  Put(sizeof(Ehdr), Load);
  std::fill_n(Bytes.begin() + TextOff, 0x40, 0xc3); // x86 ret

  std::string Strings(1, '\0');
  auto SetSymbol = [&](Sym &Symbol, llvm::StringRef Name, uint8_t Binding,
                       uint8_t Type, uint16_t Section, uint32_t Offset,
                       uint32_t Size) {
    Symbol.st_name = Strings.size();
    Strings.append(Name.data(), Name.size());
    Strings.push_back('\0');
    Symbol.setBindingAndType(Binding, Type);
    Symbol.st_shndx = Section;
    Symbol.st_value = ImageBase + Offset;
    Symbol.st_size = Size;
  };
  std::array<Sym, 11> Symbols{};
  SetSymbol(Symbols[1], "local", STB_LOCAL, STT_FUNC, 1, TextOff + 0x10, 4);
  SetSymbol(Symbols[2], "local", STB_LOCAL, STT_FUNC, 1, TextOff + 0x18, 4);
  // A local assembler equate has no storage, even when its number falls
  // inside an allocated data object (e.g. a zero-based per-CPU template).
  SetSymbol(Symbols[3], "equate", STB_LOCAL, STT_NOTYPE, SHN_ABS, DataOff + 5,
            0);
  SetSymbol(Symbols[4], "primary", ExerciseIdentity ? STB_LOCAL : STB_GLOBAL,
            STT_FUNC, 1, TextOff, 4);
  SetSymbol(Symbols[5], "alias", STB_WEAK, STT_FUNC, 1, TextOff, 4);
  SetSymbol(Symbols[6], "resolver", STB_GLOBAL, STT_GNU_IFUNC, 1, TextOff + 8,
            4);
  SetSymbol(Symbols[7], "object", STB_GLOBAL, STT_OBJECT, 2, DataOff, 8);
  // Even a nonzero address cannot turn an undefined symbol into a definition.
  SetSymbol(Symbols[8], "imported", STB_GLOBAL, STT_FUNC, SHN_UNDEF, TextOff,
            0);
  SetSymbol(Symbols[9], "label", STB_GLOBAL, STT_NOTYPE, 1, TextOff + 0x20, 0);
  SetSymbol(Symbols[10], "code_data", STB_GLOBAL, STT_OBJECT, 1, TextOff + 0x28,
            4);
  if (ExerciseIdentity) {
    // Distinct raw types may share a name and address. Keep OBJECT and NOTYPE
    // separate too: both become non-functions in the normalized symbol model.
    // The function is local here and global in .dynsym, with locals first.
    SetSymbol(Symbols[9], "primary", STB_GLOBAL, STT_NOTYPE, 1, TextOff, 0);
    SetSymbol(Symbols[10], "primary", STB_GLOBAL, STT_OBJECT, 1, TextOff, 4);
  }
  std::array<Sym, 5> DynamicSymbols{};
  SetSymbol(DynamicSymbols[1], "primary", STB_GLOBAL, STT_FUNC, 1, TextOff,
            DynamicSizeIsZero ? 0 : 4);
  SetSymbol(DynamicSymbols[2], "resolver", STB_GLOBAL, STT_GNU_IFUNC, 1,
            TextOff + 8, DynamicSizeIsZero ? 0 : 4);
  SetSymbol(DynamicSymbols[3], "object", STB_GLOBAL, STT_OBJECT, 2, DataOff, 8);
  SetSymbol(DynamicSymbols[4], "imported", STB_GLOBAL, STT_FUNC, SHN_UNDEF,
            TextOff, 0);
  Put(SymbolOff, Symbols);
  Put(DynamicSymbolOff, DynamicSymbols);
  std::memcpy(Bytes.data() + StringOff, Strings.data(), Strings.size());

  std::array<Shdr, 7> Sections{};
  std::string SectionNames(1, '\0');
  auto SetSection = [&](uint32_t Index, llvm::StringRef Name, uint32_t Type,
                        uint64_t Flags, uint64_t Address, uint32_t Offset,
                        uint64_t Size, uint32_t Alignment) {
    Shdr &Section = Sections[Index];
    Section.sh_name = SectionNames.size();
    SectionNames.append(Name.data(), Name.size());
    SectionNames.push_back('\0');
    Section.sh_type = Type;
    Section.sh_flags = Flags;
    Section.sh_addr = Address;
    Section.sh_offset = Offset;
    Section.sh_size = Size;
    Section.sh_addralign = Alignment;
  };
  SetSection(1, ".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR,
             ImageBase + TextOff, TextOff, 0x40, 16);
  SetSection(2, ".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE,
             ImageBase + DataOff, DataOff, 8, 8);
  SetSection(3, ".strtab", SHT_STRTAB, 0, 0, StringOff, Strings.size(), 1);
  SetSection(4, ".symtab", SHT_SYMTAB, 0, 0, SymbolOff, sizeof(Symbols),
             alignof(Sym));
  SetSection(5, ".dynsym", SHT_DYNSYM, 0, 0, DynamicSymbolOff,
             sizeof(DynamicSymbols), alignof(Sym));
  for (uint32_t Index : {4u, 5u}) {
    Sections[Index].sh_link = 3;
    Sections[Index].sh_info = Index == 4 ? 4 : 1;
    Sections[Index].sh_entsize = sizeof(Sym);
  }
  if (ExerciseIdentity)
    Sections[4].sh_info = 5;
  SetSection(6, ".shstrtab", SHT_STRTAB, 0, 0, SectionNameOff, 0, 1);
  Sections[6].sh_size = SectionNames.size();
  if (DynamicFirst)
    std::swap(Sections[4], Sections[5]);
  Put(SectionOff, Sections);
  std::memcpy(Bytes.data() + SectionNameOff, SectionNames.data(),
              SectionNames.size());
  return Bytes;
}

/// The body of the definition of \p Name in \p Text, from the end of the
/// line that opens it to its closing brace. A declaration, which ends in a
/// semicolon, is not it.
std::string definitionBody(const std::string &Text, llvm::StringRef Name) {
  const std::string Key = " " + Name.str() + "(";
  for (size_t At = Text.find(Key); At != std::string::npos;
       At = Text.find(Key, At + 1)) {
    const size_t LineEnd = Text.find('\n', At);
    if (LineEnd == std::string::npos)
      return {};
    if (!llvm::StringRef(Text).slice(At, LineEnd).ends_with("{"))
      continue;
    const size_t End = Text.find("\n}\n", LineEnd);
    return End == std::string::npos ? std::string()
                                    : Text.substr(LineEnd, End - LineEnd);
  }
  return {};
}

class ELFFunctionListingTest : public NeverDLiftTest {
protected:
  llvm::Expected<BinaryImage> loadFixture(bool Is64, bool DynamicFirst,
                                          bool DynamicSizeIsZero = false,
                                          bool ExerciseIdentity = false) {
    const auto Bytes =
        Is64 ? makeELFFunctionFixture<llvm::object::ELF64LE>(
                   DynamicFirst, DynamicSizeIsZero, ExerciseIdentity)
             : makeELFFunctionFixture<llvm::object::ELF32LE>(
                   DynamicFirst, DynamicSizeIsZero, ExerciseIdentity);
    const fs::path Path = tmpFile("function-listing.elf");
    std::ofstream Output(Path, std::ios::binary);
    Output.write(reinterpret_cast<const char *>(Bytes.data()),
                 static_cast<std::streamsize>(Bytes.size()));
    Output.close();
    EXPECT_TRUE(Output.good());
    return ELFLoader().load(Path);
  }
};

/// The function fixture with one more section: a relocation of \p Type
/// against the dynamic symbol \p Symbol ("imported", an undefined function,
/// unless told otherwise) at the data word, in the PLT's relocation section
/// or, with \p OutsidePLT, in the one of the other dynamic relocations.
template <typename ELFT>
std::vector<uint8_t>
makePLTRelocationFixture(uint16_t Machine, uint32_t Type, bool WithAddend,
                         bool OutsidePLT = false, uint32_t Symbol = 4) {
  using namespace llvm::ELF;
  using Ehdr = typename ELFT::Ehdr;
  using Phdr = typename ELFT::Phdr;
  using Shdr = typename ELFT::Shdr;
  using Rel = typename ELFT::Rel;
  using Rela = typename ELFT::Rela;
  auto Bytes = makeELFFunctionFixture<ELFT>(false, false, false);
  Bytes.resize(SectionOff + 8 * sizeof(Shdr));
  auto Put = [&](size_t Offset, const auto &Record) {
    std::memcpy(Bytes.data() + Offset, &Record, sizeof(Record));
  };
  Ehdr Header;
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  Header.e_machine = Machine;
  Header.e_shnum = 8;
  Put(0, Header);
  Phdr Load;
  std::memcpy(&Load, Bytes.data() + sizeof(Ehdr), sizeof(Load));
  Load.p_filesz = Bytes.size();
  Load.p_memsz = Bytes.size();
  Put(sizeof(Ehdr), Load);
  Shdr Names;
  std::memcpy(&Names, Bytes.data() + SectionOff + 6 * sizeof(Shdr),
              sizeof(Names));
  Shdr Section{};
  Section.sh_name = Names.sh_size;
  const std::string Name = std::string(WithAddend ? ".rela" : ".rel") +
                           (OutsidePLT ? ".dyn" : ".plt");
  std::memcpy(Bytes.data() + SectionNameOff + Names.sh_size, Name.c_str(),
              Name.size() + 1);
  Names.sh_size += Name.size() + 1;
  Put(SectionOff + 6 * sizeof(Shdr), Names);
  Section.sh_type = WithAddend ? SHT_RELA : SHT_REL;
  Section.sh_flags = SHF_ALLOC;
  Section.sh_offset = 0x600;
  Section.sh_addr = ImageBase + Section.sh_offset;
  Section.sh_size = WithAddend ? sizeof(Rela) : sizeof(Rel);
  Section.sh_entsize = Section.sh_size;
  Section.sh_link = 5;
  Section.sh_info = 2;
  Section.sh_addralign = ELFT::Is64Bits ? 8 : 4;
  Put(SectionOff + 7 * sizeof(Shdr), Section);
  Rela Record{};
  Record.r_offset = ImageBase + DataOff;
  Record.setSymbolAndType(Symbol, Type, false);
  if (WithAddend)
    Put(Section.sh_offset, Record);
  else {
    Rel WithoutAddend{};
    WithoutAddend.r_offset = Record.r_offset;
    WithoutAddend.r_info = Record.r_info;
    Put(Section.sh_offset, WithoutAddend);
  }
  return Bytes;
}

TEST_F(ELFFunctionListingTest, PLTImportsRequireSymbolAddressRelocations) {
  using namespace llvm::ELF;
  struct Target {
    uint16_t Machine;
    uint32_t JumpSlot;
    uint32_t TLSDescriptor;
    uint32_t IRelative;
    bool Is64;
  };
  for (const auto &T :
       {Target{EM_386, R_386_JUMP_SLOT, R_386_TLS_DESC, R_386_IRELATIVE, false},
        Target{EM_X86_64, R_X86_64_JUMP_SLOT, R_X86_64_TLSDESC,
               R_X86_64_IRELATIVE, true},
        Target{EM_ARM, R_ARM_JUMP_SLOT, R_ARM_TLS_DESC, R_ARM_IRELATIVE, false},
        Target{EM_AARCH64, R_AARCH64_JUMP_SLOT, R_AARCH64_TLSDESC,
               R_AARCH64_IRELATIVE, true}})
    for (bool WithAddend : {false, true})
      for (uint32_t Type : {T.JumpSlot, T.TLSDescriptor, T.IRelative, 0u}) {
        SCOPED_TRACE(testing::Message()
                     << T.Machine << ':' << Type << ':' << WithAddend);
        const auto Bytes =
            T.Is64 ? makePLTRelocationFixture<llvm::object::ELF64LE>(
                         T.Machine, Type, WithAddend)
                   : makePLTRelocationFixture<llvm::object::ELF32LE>(
                         T.Machine, Type, WithAddend);
        const fs::path Path = tmpFile("plt-relocation.elf");
        std::ofstream Output(Path, std::ios::binary);
        Output.write(reinterpret_cast<const char *>(Bytes.data()),
                     Bytes.size());
        Output.close();
        auto Loaded = ELFLoader().load(Path);
        ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
        const auto *Import = Loaded->findImportAt(ImageBase + DataOff);
        if (Type == T.JumpSlot) {
          ASSERT_NE(Import, nullptr);
          EXPECT_EQ(Import->Name, "imported");
        } else {
          EXPECT_EQ(Import, nullptr);
          EXPECT_FALSE(Loaded->ImportStorageSlots.count(ImageBase + DataOff));
        }
        EXPECT_EQ(Loaded->hasRuntimeCallablePointerSlotAt(ImageBase + DataOff),
                  Type == T.TLSDescriptor);
      }
}

// A GLOB_DAT relocation binds a GOT slot outside the PLT's, as code built
// without a PLT calls through and a stub of .plt.got jumps through. The
// function it names that the image leaves undefined is an import, as one a
// JUMP_SLOT binds is; the image's own function and its own object are none.
TEST_F(ELFFunctionListingTest, FunctionsBoundOutsideThePLTAreImports) {
  using namespace llvm::ELF;
  struct Target {
    uint16_t Machine;
    uint32_t GlobDat;
    bool Is64;
  };
  // The fixture's dynamic symbols: 4 "imported", 1 "primary", 3 "object".
  constexpr uint32_t Imported = 4, Own = 1, Object = 3;
  for (const auto &T : {Target{EM_386, R_386_GLOB_DAT, false},
                        Target{EM_X86_64, R_X86_64_GLOB_DAT, true},
                        Target{EM_ARM, R_ARM_GLOB_DAT, false},
                        Target{EM_AARCH64, R_AARCH64_GLOB_DAT, true}})
    for (bool WithAddend : {false, true})
      for (uint32_t Symbol : {Imported, Own, Object}) {
        SCOPED_TRACE(testing::Message()
                     << T.Machine << ':' << Symbol << ':' << WithAddend);
        const auto Bytes =
            T.Is64 ? makePLTRelocationFixture<llvm::object::ELF64LE>(
                         T.Machine, T.GlobDat, WithAddend, /*OutsidePLT=*/true,
                         Symbol)
                   : makePLTRelocationFixture<llvm::object::ELF32LE>(
                         T.Machine, T.GlobDat, WithAddend, /*OutsidePLT=*/true,
                         Symbol);
        const fs::path Path = tmpFile("bound-function.elf");
        std::ofstream Output(Path, std::ios::binary);
        Output.write(reinterpret_cast<const char *>(Bytes.data()),
                     Bytes.size());
        Output.close();
        auto Loaded = ELFLoader().load(Path);
        ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
        const auto *Import = Loaded->findImportAt(ImageBase + DataOff);
        if (Symbol != Imported) {
          EXPECT_EQ(Import, nullptr);
          continue;
        }
        ASSERT_NE(Import, nullptr);
        EXPECT_EQ(Import->Name, "imported");
        EXPECT_EQ(Import->IATAddr, ImageBase + DataOff);
        // Once: the slot has one import however the passes meet it.
        EXPECT_EQ(llvm::count_if(
                      Loaded->Imports,
                      [](const auto &Each) { return Each.Name == "imported"; }),
                  1);
      }
}

// A GNU-linked PowerPC image binds its GOT slots with GLOB_DAT. The loader
// writes into the slot the address of a symbol the image defines, as the
// dynamic linker does, and the slot of one it leaves undefined binds the
// symbol for a read. Before, the relocation had no symbol-value policy: the
// slot kept its file bytes, and the image's bindings could not be collected.
TEST_F(ELFFunctionListingTest, PowerPCGlobDatSlotsHoldTheirSymbols) {
  using namespace llvm::ELF;
  // The fixture's dynamic symbols: 4 "imported", 1 "primary", 3 "object".
  constexpr uint32_t Imported = 4, Own = 1, Object = 3;
  for (bool Is64 : {false, true})
    for (uint32_t Symbol : {Imported, Own, Object}) {
      SCOPED_TRACE(testing::Message() << Is64 << ':' << Symbol);
      auto Bytes = Is64 ? makePLTRelocationFixture<llvm::object::ELF64LE>(
                              EM_PPC64, R_PPC64_GLOB_DAT, /*WithAddend=*/true,
                              /*OutsidePLT=*/true, Symbol)
                        : makePLTRelocationFixture<llvm::object::ELF32LE>(
                              EM_PPC, R_PPC_GLOB_DAT, /*WithAddend=*/true,
                              /*OutsidePLT=*/true, Symbol);
      if (Is64) {
        // The header says which PowerPC64 ABI the image is of: ELFv2.
        constexpr uint32_t ELFv2 = 2;
        Elf64_Ehdr Header;
        std::memcpy(&Header, Bytes.data(), sizeof(Header));
        Header.e_flags = ELFv2;
        std::memcpy(Bytes.data(), &Header, sizeof(Header));
      }
      const fs::path Path = tmpFile("powerpc-bound.elf");
      std::ofstream Output(Path, std::ios::binary);
      Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
      Output.close();
      auto Loaded = ELFLoader().load(Path);
      ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
      const va_t Slot = ImageBase + DataOff;
      const auto Bindings = collectDataSymbolBindings(*Loaded);
      if (Symbol == Imported) {
        ASSERT_EQ(Bindings.count(Slot), 1u);
        EXPECT_EQ(Bindings.at(Slot).Name, "imported");
        EXPECT_TRUE(Bindings.at(Slot).Function);
        // The import rule was measured on no PowerPC image.
        EXPECT_EQ(Loaded->findImportAt(Slot), nullptr);
        continue;
      }
      const uint8_t *Word = Loaded->readVA(Slot, Is64 ? 8 : 4);
      ASSERT_NE(Word, nullptr);
      EXPECT_EQ(readPtr(Word, Is64, /*LittleEndian=*/true),
                ImageBase + (Symbol == Own ? TextOff : DataOff));
    }
}

TEST_F(ELFFunctionListingTest,
       MergesRepeatedDefinitionsAndKeepsAliasesInBothLayoutsAndTableOrders) {
  for (bool Is64 : {false, true}) {
    for (bool DynamicFirst : {false, true}) {
      for (bool DynamicSizeIsZero : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << "ELF" << (Is64 ? 64 : 32)
                     << " dynamic first=" << DynamicFirst
                     << " dynamic size zero=" << DynamicSizeIsZero);
        auto ImageOrErr = loadFixture(Is64, DynamicFirst, DynamicSizeIsZero);
        ASSERT_TRUE(static_cast<bool>(ImageOrErr))
            << llvm::toString(ImageOrErr.takeError());
        const auto Functions = ImageOrErr->getFunctionSymbols();
        ASSERT_EQ(Functions.size(), 5u);
        std::vector<std::pair<std::string, va_t>> Actual;
        for (const Symbol *Function : Functions) {
          EXPECT_EQ(Function->Size, 4u);
          Actual.emplace_back(Function->Name, Function->Addr);
        }
        std::sort(Actual.begin(), Actual.end());
        const std::vector<std::pair<std::string, va_t>> Expected = {
            {"alias", ImageBase + TextOff},
            {"local", ImageBase + TextOff + 0x10},
            {"local", ImageBase + TextOff + 0x18},
            {"primary", ImageBase + TextOff},
            {"resolver", ImageBase + TextOff + 8}};
        EXPECT_EQ(Actual, Expected);
      }
    }
  }
}

TEST_F(
    ELFFunctionListingTest,
    KeepsIFuncClassificationWithoutUndefinedOrDataFunctionsOrDuplicateExports) {
  for (bool Is64 : {false, true}) {
    for (bool DynamicFirst : {false, true}) {
      SCOPED_TRACE(::testing::Message() << "ELF" << (Is64 ? 64 : 32)
                                        << " dynamic first=" << DynamicFirst);
      auto ImageOrErr = loadFixture(Is64, DynamicFirst);
      ASSERT_TRUE(static_cast<bool>(ImageOrErr))
          << llvm::toString(ImageOrErr.takeError());
      EXPECT_EQ(ImageOrErr->Symbols.size(), 8u);
      for (const Symbol &Symbol : ImageOrErr->Symbols) {
        EXPECT_NE(Symbol.Name, "imported");
        EXPECT_NE(Symbol.Name, "equate");
        if (Symbol.Name == "object" || Symbol.Name == "code_data" ||
            Symbol.Name == "label")
          EXPECT_FALSE(Symbol.IsFunc) << Symbol.Name;
      }
      EXPECT_TRUE(ImageOrErr->isRuntimeFunctionAt(ImageBase + TextOff + 8));
      std::vector<std::pair<std::string, va_t>> Actual;
      for (const Export &Export : ImageOrErr->Exports)
        Actual.emplace_back(Export.Name, Export.Addr);
      std::sort(Actual.begin(), Actual.end());
      const std::vector<std::pair<std::string, va_t>> Expected = {
          {"alias", ImageBase + TextOff},
          {"primary", ImageBase + TextOff},
          {"resolver", ImageBase + TextOff + 8}};
      EXPECT_EQ(Actual, Expected);
    }
  }
}

TEST_F(ELFFunctionListingTest,
       KeepsDifferentTypesAndExportsRepeatedLocalGlobalDefinitions) {
  for (bool Is64 : {false, true}) {
    for (bool DynamicFirst : {false, true}) {
      SCOPED_TRACE(::testing::Message() << "ELF" << (Is64 ? 64 : 32)
                                        << " dynamic first=" << DynamicFirst);
      auto ImageOrErr = loadFixture(Is64, DynamicFirst,
                                    /*DynamicSizeIsZero=*/false,
                                    /*ExerciseIdentity=*/true);
      ASSERT_TRUE(static_cast<bool>(ImageOrErr))
          << llvm::toString(ImageOrErr.takeError());
      size_t FunctionCount = 0;
      size_t DataCount = 0;
      for (const Symbol &Symbol : ImageOrErr->Symbols) {
        if (Symbol.Name != "primary" || Symbol.Addr != ImageBase + TextOff)
          continue;
        if (Symbol.IsFunc)
          ++FunctionCount;
        else
          ++DataCount;
      }
      EXPECT_EQ(FunctionCount, 1u);
      EXPECT_EQ(DataCount, 2u);
      EXPECT_EQ(std::count_if(ImageOrErr->Exports.begin(),
                              ImageOrErr->Exports.end(),
                              [](const Export &Export) {
                                return Export.Name == "primary" &&
                                       Export.Addr == ImageBase + TextOff;
                              }),
                1);
    }
  }
}

/// The count a `neverd xrefs` report ends with, or none.
std::optional<unsigned> referencesFound(const std::string &Report) {
  const size_t At = Report.rfind(" references found");
  if (At == std::string::npos)
    return std::nullopt;
  size_t Start = At;
  while (Start && std::isdigit(static_cast<unsigned char>(Report[Start - 1])))
    --Start;
  if (Start == At)
    return std::nullopt;
  return static_cast<unsigned>(std::stoul(Report.substr(Start, At - Start)));
}

TEST_F(ELFFunctionListingTest, AnInteriorEntryIsDecompiledWithAWarning) {
  // An address inside a function's extent that no function starts at is
  // decompiled as asked, its bytes decoded from the middle: a warning names
  // the function it lies in.
  const fs::path Source = tmpFile("interior.c");
  std::ofstream(Source) << "int helper(int x) { return x * 3 + 7; }\n";
  const fs::path Library = tmpFile("interior.so");
  const RunResult Built =
      exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                     "-fuse-ld=lld",
#endif
                     "-O1", "-fPIC", "-shared", "-nostdlib", Source.string(),
                     "-o", Library.string()});
  if (!Built.ok())
    GTEST_SKIP() << "clang cannot link an x86-64 ELF shared object here: "
                 << Built.err;
  auto Image = ELFLoader().load(Library);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const Symbol *Helper = Image->findSymbol("helper");
  ASSERT_NE(Helper, nullptr);
  ASSERT_GT(Helper->Size, 1u);
  const fs::path C = tmpFile("interior-out.c");
  const RunResult Interior = exec(
      ndBin(), {"decompile", "--func=0x" + llvm::utohexstr(Helper->Addr + 1),
                "-o", C.string(), Library.string()});
  EXPECT_TRUE(Interior.errContains("lies inside helper")) << Interior.err;
  const RunResult AtEntry = exec(ndBin(), {"decompile", "--func=helper", "-o",
                                           C.string(), Library.string()});
  ASSERT_TRUE(AtEntry.ok()) << AtEntry.err;
  EXPECT_FALSE(AtEntry.errContains("lies inside")) << AtEntry.err;
}

// `funcs` lists the functions the decompile commands read: those discovery
// finds, and not only the ones the image names.  A stripped program names
// nothing but where it starts; the routine its entry calls has no name.
TEST_F(ELFFunctionListingTest, FuncsListsWhatDiscoveryFindsInAStrippedImage) {
  const fs::path Source = tmpFile("stripped-callee.s");
  std::ofstream(Source) << R"(.intel_syntax noprefix
.text
helper:
  lea eax, [rdi + rdi*2]
  ret
.globl entry
.type entry,@function
entry:
  call helper
  add eax, 1
  ret
.size entry, .-entry
)";
  const fs::path Program = tmpFile("stripped-callee");
  const RunResult Built =
      exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                     "-fuse-ld=lld",
#endif
                     "-nostdlib", "-static", "-Wl,--strip-all", "-Wl,-e,entry",
                     Source.string(), "-o", Program.string()});
  if (!Built.ok())
    GTEST_SKIP() << "clang cannot link an x86-64 ELF program here: "
                 << Built.err;
  auto Image = ELFLoader().load(Program);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_NE(Image->Entry, 0u);
  ASSERT_TRUE(llvm::none_of(Image->Symbols, [&](const Symbol &Sym) {
    return Sym.IsFunc && Sym.Addr == Image->Entry - 4;
  }));
  // The three-byte `lea` and the `ret` before the entry.
  const std::string Helper = "0x" + llvm::utohexstr(Image->Entry - 4);

  const auto Lists = [&](const std::string &Text) {
    auto Parsed = llvm::json::parse(Text);
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      return false;
    }
    const llvm::json::Array *Functions = Parsed->getAsArray();
    return Functions &&
           llvm::any_of(*Functions, [&](const llvm::json::Value &V) {
             const llvm::json::Object *Function = V.getAsObject();
             return Function &&
                    Function->getString("addr").value_or("").equals_insensitive(
                        Helper);
           });
  };
  const RunResult Listed = exec(ndBin(), {"funcs", "--json", Program.string()});
  ASSERT_TRUE(Listed.ok()) << Listed.err;
  EXPECT_TRUE(Lists(Listed.out)) << Listed.out;
  // `export --format=funcs` lists the same functions.
  const fs::path Listing = tmpFile("stripped-callee.json");
  const RunResult Exported =
      exec(ndBin(), {"export", "--format=funcs", "-o", Listing.string(),
                     Program.string()});
  ASSERT_TRUE(Exported.ok()) << Exported.err;
  std::ifstream In(Listing, std::ios::binary);
  const std::string Text((std::istreambuf_iterator<char>(In)),
                         std::istreambuf_iterator<char>());
  EXPECT_TRUE(Lists(Text)) << Text;
}

TEST_F(ELFFunctionListingTest, TheFastRouteReadsAnAddressTheUserNames) {
  // The fast route reads listed entries.  An address the user names with
  // `--func` is one all the same, as it is for `decompile`: the listing says
  // whose bytes it reads and starts there, and the function around it still
  // reads whole.
  const fs::path Source = tmpFile("fast-named-entry.s");
  std::ofstream(Source) << R"(.intel_syntax noprefix
.text
.globl helper
.type helper,@function
helper:
  lea eax, [rdi + rdi*2]
  add eax, 7
  ret
.size helper, .-helper
)";
  const fs::path Library = tmpFile("fast-named-entry.so");
  const RunResult Built =
      exec("clang",
           {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
            "-fuse-ld=lld",
#endif
            "-shared", "-nostdlib", Source.string(), "-o", Library.string()});
  if (!Built.ok())
    GTEST_SKIP() << "clang cannot link an x86-64 ELF shared object here: "
                 << Built.err;
  auto Image = ELFLoader().load(Library);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const Symbol *Helper = Image->findSymbol("helper");
  ASSERT_NE(Helper, nullptr);
  // The `add` after the three-byte `lea`.
  const va_t Inside = Helper->Addr + 3;
  const auto Read = [](const fs::path &Path) {
    std::ifstream In(Path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(In)),
                       std::istreambuf_iterator<char>());
  };
  const fs::path Pseudo = tmpFile("fast-named-entry.c");
  const RunResult Named =
      exec(ndBin(), {"fast-decompile", "--func=0x" + llvm::utohexstr(Inside),
                     "-o", Pseudo.string(), Library.string()});
  ASSERT_TRUE(Named.ok()) << Named.err;
  EXPECT_TRUE(Named.errContains("lies inside helper")) << Named.err;
  const std::string FromInside = Read(Pseudo);
  EXPECT_NE(FromInside.find("sub_" + llvm::utohexstr(Inside) + "()"),
            std::string::npos)
      << FromInside;
  EXPECT_NE(FromInside.find("rax + 7"), std::string::npos) << FromInside;
  EXPECT_EQ(FromInside.find("rdi"), std::string::npos) << FromInside;

  const RunResult Whole =
      exec(ndBin(), {"fast-decompile", "--func=helper", "-o", Pseudo.string(),
                     Library.string()});
  ASSERT_TRUE(Whole.ok()) << Whole.err;
  EXPECT_FALSE(Whole.errContains("lies inside")) << Whole.err;
  const std::string FromEntry = Read(Pseudo);
  // The sum is taken of 32 bits, which are all it reads of its parameter.
  EXPECT_NE(FromEntry.find("helper(uint32_t rdi)"), std::string::npos)
      << FromEntry;
  EXPECT_NE(FromEntry.find("rdi + rdi * 2"), std::string::npos) << FromEntry;

  // The file header's bytes are no code, and naming them makes them none.
  const RunResult Outside =
      exec(ndBin(), {"fast-decompile", "--func=0x10", "-o", Pseudo.string(),
                     Library.string()});
  EXPECT_FALSE(Outside.ok());
  EXPECT_TRUE(Outside.errContains("is not in executable code")) << Outside.err;
}

TEST_F(ELFFunctionListingTest, TheCensusDecompilesTheFunctionsDiscoveryKeeps) {
  // `mov eax,7; ret`, padding, and a prologue byte before a byte that does
  // not decode: the loader guesses a function after the padding, which
  // discovery refutes. The census reads the list discovery reconciles, as
  // the workbench and fast-decompile do.
  using namespace llvm::ELF;
  using ELFT = llvm::object::ELF64LE;
  constexpr uint64_t Code = 0x100;
  const uint8_t Body[] = {0xb8, 7, 0, 0, 0, 0xc3, 0xcc, 0x55, 0x06};
  std::vector<uint8_t> Bytes(Code + sizeof(Body), 0);
  std::copy(std::begin(Body), std::end(Body), Bytes.begin() + Code);
  ELFT::Ehdr Header{};
  std::memcpy(Header.e_ident, ElfMagic, 4);
  Header.e_ident[EI_CLASS] = ELFCLASS64;
  Header.e_ident[EI_DATA] = ELFDATA2LSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_EXEC;
  Header.e_machine = EM_X86_64;
  Header.e_version = EV_CURRENT;
  Header.e_entry = ImageBase + Code;
  Header.e_phoff = sizeof(ELFT::Ehdr);
  Header.e_ehsize = sizeof(ELFT::Ehdr);
  Header.e_phentsize = sizeof(ELFT::Phdr);
  Header.e_phnum = 1;
  Header.e_shentsize = sizeof(ELFT::Shdr);
  ELFT::Phdr Load{};
  Load.p_type = PT_LOAD;
  Load.p_flags = PF_R | PF_X;
  Load.p_vaddr = ImageBase;
  Load.p_paddr = ImageBase;
  Load.p_filesz = Bytes.size();
  Load.p_memsz = Bytes.size();
  Load.p_align = 0x1000;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::memcpy(Bytes.data() + sizeof(Header), &Load, sizeof(Load));
  const fs::path Path = tmpFile("census.elf");
  std::ofstream Output(Path, std::ios::binary);
  Output.write(reinterpret_cast<const char *>(Bytes.data()),
               static_cast<std::streamsize>(Bytes.size()));
  Output.close();
  ASSERT_TRUE(Output.good());
  const RunResult Census =
      exec(ndBin(), {"decompile", "--check-all", Path.string()});
  EXPECT_TRUE(Census.ok()) << Census.err;
  EXPECT_TRUE(Census.errContains("CENSUS summary denominator=1 "))
      << Census.err;
  EXPECT_TRUE(Census.errContains("CENSUS result ok")) << Census.err;
}

TEST_F(ELFFunctionListingTest, AnEntryInDataSaysItHoldsNoCode) {
  // An address of the image's data that a function is asked for at holds
  // no instruction: the failure names the section and says so.
  const fs::path Source = tmpFile("dataentry.c");
  std::ofstream(Source) << "const char table[32] = \"abcdefgh\";\n"
                           "int helper(int x) { return table[x & 7]; }\n";
  const fs::path Library = tmpFile("dataentry.so");
  const RunResult Built =
      exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                     "-fuse-ld=lld",
#endif
                     "-O1", "-fPIC", "-shared", "-nostdlib", Source.string(),
                     "-o", Library.string()});
  if (!Built.ok())
    GTEST_SKIP() << "clang cannot link an x86-64 ELF shared object here: "
                 << Built.err;
  auto Image = ELFLoader().load(Library);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const Symbol *Table = Image->findSymbol("table");
  ASSERT_NE(Table, nullptr);
  const Section *Holder = Image->getSectionFor(Table->Addr);
  ASSERT_NE(Holder, nullptr);
  ASSERT_FALSE(Holder->isExecutable());
  const fs::path C = tmpFile("dataentry-out.c");
  const RunResult InData =
      exec(ndBin(), {"decompile", "--func=0x" + llvm::utohexstr(Table->Addr),
                     "-o", C.string(), Library.string()});
  EXPECT_FALSE(InData.ok());
  EXPECT_TRUE(InData.errContains("lies in " + Holder->Name +
                                 ", which the image does not execute"))
      << InData.err;
  const RunResult AtEntry = exec(ndBin(), {"decompile", "--func=helper", "-o",
                                           C.string(), Library.string()});
  ASSERT_TRUE(AtEntry.ok()) << AtEntry.err;
  EXPECT_FALSE(AtEntry.errContains("does not execute")) << AtEntry.err;
}

TEST_F(ELFFunctionListingTest, ARetOffTheReturnAddressJumpsToTheWordItPops) {
  // A 16-bit LEAVE pops two bytes. After a 32-bit push of %ebp it leaves
  // the RET two bytes below the return address, so the RET goes to the
  // word made of the saved frame pointer's high half and the return
  // address's low half. The function keeps its body, and C jumps to that
  // word in assembly where the RET is. A frame pushed with 16 bits too is
  // balanced and returns.
  const fs::path Source = tmpFile("leave16.s");
  {
    std::ofstream Out(Source);
    Out << ".text\n"
           ".globl unbalanced\n"
           ".type unbalanced,@function\n"
           "unbalanced:\n"
           "  pushl %ebp\n"
           "  movl %esp, %ebp\n"
           "  movl 8(%ebp), %eax\n"
           "  addl $5, %eax\n"
           "  movl 12(%ebp), %ecx\n"
           "  movl %eax, (%ecx)\n"
           "  .byte 0x66, 0xc9\n"
           "  retl\n"
           ".size unbalanced, .-unbalanced\n"
           ".globl balanced\n"
           ".type balanced,@function\n"
           "balanced:\n"
           "  pushw %bp\n"
           "  movl %esp, %ebp\n"
           "  movl 6(%esp), %eax\n"
           "  addl $5, %eax\n"
           "  .byte 0x66, 0xc9\n"
           "  retl\n"
           ".size balanced, .-balanced\n"
           ".globl caller\n"
           ".type caller,@function\n"
           "caller:\n"
           "  pushl 4(%esp)\n"
           "  pushl $3\n"
           "  call unbalanced\n"
           "  addl $8, %esp\n"
           "  pushl $4\n"
           "  call balanced\n"
           "  addl $4, %esp\n"
           "  retl\n"
           ".size caller, .-caller\n";
  }
  const fs::path Object = tmpFile("leave16.o");
  const fs::path Library = tmpFile("leave16.so");
  const RunResult Assembled =
      exec("clang", {"--target=i386-linux-gnu", "-c", Source.string(), "-o",
                     Object.string()});
  if (!Assembled.ok())
    GTEST_SKIP() << "clang cannot assemble i386 here: " << Assembled.err;
  const RunResult Linked =
      exec("ld.lld", {"-shared", "-Bsymbolic", "-m", "elf_i386", "-o",
                      Library.string(), Object.string()});
  if (!Linked.ok())
    GTEST_SKIP() << "ld.lld cannot link i386 here: " << Linked.err;
  const std::string Jump = "__asm__ volatile(\"jmp {*%0|%0}\"";
  const std::string Note =
      "pops its target 2 bytes below the caller's return address */";
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C = tmpFile(LLVM ? "leave16-llvm.c" : "leave16.c");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     Library.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const RunResult Decompiled = exec(ndBin(), Args);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    EXPECT_EQ(Text.find("neverd.not-decompiled"), std::string::npos) << Text;
    const std::string Unbalanced = definitionBody(Text, "unbalanced");
    ASSERT_FALSE(Unbalanced.empty()) << Text;
    // The store before the RET, then the jump with what the RET does.
    const size_t Store = Unbalanced.find(" = ");
    const size_t At = Unbalanced.find(Jump);
    ASSERT_NE(At, std::string::npos) << Unbalanced;
    EXPECT_LT(Store, At) << Unbalanced;
    EXPECT_NE(Unbalanced.find(Note), std::string::npos) << Unbalanced;
    // The word is the saved frame pointer's high half and the return
    // address's low half, both named, with nothing left unknown.
    EXPECT_NE(Unbalanced.find("__builtin_return_address(0)"), std::string::npos)
        << Unbalanced;
    EXPECT_NE(Unbalanced.find("__builtin_frame_address(1)"), std::string::npos)
        << Unbalanced;
    EXPECT_EQ(Unbalanced.find("__builtin_trap"), std::string::npos)
        << Unbalanced;
    EXPECT_NE(Unbalanced.find("__builtin_unreachable();", At),
              std::string::npos)
        << Unbalanced;
    // The balanced frame returns, and the caller goes on to call it.
    const std::string Balanced = definitionBody(Text, "balanced");
    EXPECT_NE(Balanced.find("return"), std::string::npos) << Text;
    EXPECT_EQ(Balanced.find(Jump), std::string::npos) << Text;
    const std::string Caller = definitionBody(Text, "caller");
    const size_t First = Caller.find("unbalanced(");
    ASSERT_NE(First, std::string::npos) << Text;
    EXPECT_NE(Caller.find("balanced(4)", First), std::string::npos) << Text;
  }
  // The function alone, where a refusal would fail the run.
  const fs::path Alone = tmpFile("leave16-alone.c");
  const RunResult Viewed =
      exec(ndBin(), {"decompile", "--func=unbalanced", "-o", Alone.string(),
                     Library.string()});
  ASSERT_TRUE(Viewed.ok()) << Viewed.err;
  std::ifstream Input(Alone);
  const std::string Text((std::istreambuf_iterator<char>(Input)), {});
  EXPECT_NE(Text.find(Jump), std::string::npos) << Text;
}

TEST_F(ELFFunctionListingTest, AnUndefinedNameTheObjectDefinesIsItsDefinition) {
  // dmd states `_Dmain` both ways in one object: defined (weak) where its
  // code is, and undefined where `main` takes its address. A linker merges
  // the two by name. The undefined one got an extern of its own, which the
  // LLVM route declared as data of the function's name, and failed.
  const fs::path Source = tmpFile("twice-named.s");
  std::ofstream(Source) << R"(.intel_syntax noprefix
.text
.weak _Dmain
.type _Dmain,@function
_Dmain:
  mov eax, 7
  ret
.size _Dmain, .-_Dmain
.globl caller
.type caller,@function
caller:
  lea rax, [rip + _Xmain]
  ret
.size caller, .-caller
)";
  const fs::path Object = tmpFile("twice-named.o");
  const auto Built = exec("clang", {"--target=x86_64-linux-gnu", "-c", "-o",
                                    Object.string(), Source.string()});
  ASSERT_EQ(Built.exitCode, 0) << Built.err;
  // Give the undefined symbol the defined one's name, as dmd writes it.
  std::string Bytes;
  {
    std::ifstream Input(Object, std::ios::binary);
    Bytes.assign((std::istreambuf_iterator<char>(Input)), {});
  }
  const std::string Undefined("_Xmain\0", 7);
  const size_t At = Bytes.find(Undefined);
  ASSERT_NE(At, std::string::npos);
  ASSERT_EQ(Bytes.find(Undefined, At + 1), std::string::npos);
  Bytes[At + 1] = 'D';
  std::ofstream(Object, std::ios::binary | std::ios::trunc) << Bytes;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C = tmpFile(LLVM ? "twice-named-llvm.c" : "twice-named.c");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     Object.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    const std::string Body = definitionBody(Text, "caller");
    ASSERT_FALSE(Body.empty()) << Text;
    // The address `caller` takes is the function's own.
    EXPECT_NE(Body.find("_Dmain"), std::string::npos) << Body;
  }
}

TEST_F(ELFFunctionListingTest, ACarrySaveSumReadsAsTheSumItIs) {
  // (x ^ y) + 2 * (x & y) is x + y on both routes by default, also where the
  // AND is a register doubled in place (add r8, r8) or one two identities
  // share: (x & y) + (x | y) and (x ^ y) + (x & y) * 2 are both x + y.
  const fs::path Source = tmpFile("carries.s");
  std::ofstream(Source) << R"(.intel_syntax noprefix
.text
.globl carries32
.type carries32,@function
carries32:
  mov edx, edi
  xor edx, esi
  mov r8d, edi
  and r8d, esi
  shl r8d, 1
  lea eax, [rdx + r8]
  ret
.size carries32, .-carries32
.globl carries64
.type carries64,@function
carries64:
  mov rdx, rdi
  xor rdx, rsi
  mov r8, rdi
  and r8, rsi
  add r8, r8
  add rdx, r8
  mov rax, rdx
  ret
.size carries64, .-carries64
.globl shared_and
.type shared_and,@function
shared_and:
  mov rax, rdi
  and rax, rsi
  mov rcx, rdi
  xor rcx, rsi
  lea rdx, [rcx + rax*2]
  mov rcx, rdi
  or rcx, rsi
  add rax, rcx
  imul rax, rdx
  ret
.size shared_and, .-shared_and
)";
  const fs::path Library = tmpFile("carries.so");
  const auto Built = exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                                    "-fuse-ld=lld",
#endif
                                    "-fPIC", "-shared", "-nostdlib", "-o",
                                    Library.string(), Source.string()});
  ASSERT_EQ(Built.exitCode, 0) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C = tmpFile(LLVM ? "carries-llvm.c" : "carries.c.out");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     Library.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    for (const char *Name : {"carries32", "carries64", "shared_and"}) {
      SCOPED_TRACE(Name);
      const std::string Body = definitionBody(Text, Name);
      ASSERT_FALSE(Body.empty()) << Text;
      // Only sums and a product of them remain: no word of the pair.
      EXPECT_EQ(Body.find_first_of("^&|"), std::string::npos) << Body;
      EXPECT_NE(Body.find('+'), std::string::npos) << Body;
    }
  }
}

TEST_F(ELFFunctionListingTest,
       ScalarSSEReadsAsCWhereTheEnvironmentIsLeftAlone) {
  // A function that neither reads nor sets the floating environment computes
  // as C does in whatever environment it runs in: its SSE instructions are
  // C's operations, with no MXCSR load or store of their own. x86's minimum
  // is its choice, a truncation keeps x86's indefinite integer, a number the
  // image keeps is a literal, and the flags a comparison leaves are the
  // comparison. A function that stores MXCSR, or calls fetestexcept, sees
  // its operations' flags in their order: it keeps the exact helpers, on
  // FAST's route too.
  const fs::path Source = tmpFile("plain-sse.s");
  std::ofstream(Source) << R"(.intel_syntax noprefix
.text
.globl fmadd
.type fmadd,@function
fmadd:
  mulsd xmm0, xmm1
  addsd xmm0, xmm2
  ret
.size fmadd, .-fmadd
.globl less
.type less,@function
less:
  xor eax, eax
  ucomisd xmm1, xmm0
  seta al
  ret
.size less, .-less
.globl lesser
.type lesser,@function
lesser:
  minsd xmm0, xmm1
  ret
.size lesser, .-lesser
.globl truncated
.type truncated,@function
truncated:
  cvttsd2si rax, xmm0
  ret
.size truncated, .-truncated
.globl third
.type third,@function
third:
  cvtsi2sd xmm0, rdi
  divsd xmm0, qword ptr [rip + three]
  ret
.size third, .-third
.globl stored
.type stored,@function
stored:
  stmxcsr dword ptr [rsp - 4]
  mulsd xmm0, xmm1
  ret
.size stored, .-stored
.globl tested
.type tested,@function
tested:
  sub rsp, 24
  mulsd xmm0, xmm1
  movsd qword ptr [rsp], xmm0
  mov edi, 61
  call fetestexcept@PLT
  movsd xmm0, qword ptr [rsp]
  add rsp, 24
  ret
.size tested, .-tested
.globl evened
.type evened,@function
evened:
  roundsd xmm0, xmm0, 8
  ret
.size evened, .-evened
.globl root_plus
.type root_plus,@function
root_plus:
  sqrtss xmm0, xmm0
  addss xmm0, xmm1
  ret
.size root_plus, .-root_plus
.section .rodata
.p2align 3
three:
  .double 3.0
)";
  const fs::path Library = tmpFile("plain-sse.so");
  const auto Built = exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                                    "-fuse-ld=lld",
#endif
                                    "-fPIC", "-shared", "-nostdlib", "-o",
                                    Library.string(), Source.string()});
  ASSERT_EQ(Built.exitCode, 0) << Built.err;
  const auto Read = [&](const fs::path &Path) {
    std::ifstream Input(Path);
    return std::string((std::istreambuf_iterator<char>(Input)), {});
  };
  const auto Lower = [](std::string Text) {
    for (char &C : Text)
      C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
    return Text;
  };
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C = tmpFile(LLVM ? "plain-sse-llvm.c" : "plain-sse.c.out");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     Library.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
    const std::string Text = Read(C);
    for (const char *Name : {"fmadd", "less", "lesser", "truncated", "third",
                             "evened", "root_plus"}) {
      SCOPED_TRACE(Name);
      const std::string Body = definitionBody(Text, Name);
      ASSERT_FALSE(Body.empty()) << Text;
      EXPECT_EQ(Lower(Body).find("mxcsr"), std::string::npos) << Body;
    }
    for (const char *Name : {"stored", "tested"}) {
      SCOPED_TRACE(Name);
      const std::string Body = definitionBody(Text, Name);
      ASSERT_FALSE(Body.empty()) << Text;
      EXPECT_NE(Lower(Body).find("mxcsr"), std::string::npos) << Body;
    }
    if (LLVM)
      continue;
    const std::pair<const char *, const char *> Expected[] = {
        {"fmadd", "return arg0 * arg1 + arg2;"},
        {"less", "arg0 < arg1"},
        {"lesser", "return (arg0 < arg1 ? arg0 : arg1);"},
        {"truncated", "neverd_fp_to_i64_f64(arg0)"},
        {"third", "return (double)arg0 / 3.0;"},
        {"evened", "neverd_roundeven_f64(arg0)"},
        {"root_plus", "return __builtin_sqrtf(arg0) + arg1;"}};
    for (const auto &[Name, Line] : Expected)
      EXPECT_NE(definitionBody(Text, Name).find(Line), std::string::npos)
          << Name << "\n"
          << definitionBody(Text, Name);
  }
  const fs::path Pseudo = tmpFile("plain-sse.fast.c");
  const auto Fast = exec(
      ndBin(), {"fast-decompile", "-o", Pseudo.string(), Library.string()});
  ASSERT_EQ(Fast.exitCode, 0) << Fast.err;
  const std::string Text = Read(Pseudo);
  const auto FastBody = [&](llvm::StringRef Name) {
    // The heading starts a line with the type the function returns; a
    // call of the function in a statement is indented.
    const std::string Called = " " + Name.str() + "(";
    size_t At = Text.find(Called);
    while (At != std::string::npos && Text[Text.rfind('\n', At) + 1] == ' ')
      At = Text.find(Called, At + 1);
    const size_t End = At == std::string::npos ? At : Text.find("\n}\n", At);
    return End == std::string::npos ? std::string() : Text.substr(At, End - At);
  };
  EXPECT_NE(FastBody("fmadd").find("return xmm0_0 * xmm1_0 + xmm2_0;"),
            std::string::npos)
      << FastBody("fmadd");
  EXPECT_NE(FastBody("tested").find("__neverd_x86_fp_mul_state("),
            std::string::npos)
      << FastBody("tested");
}

TEST_F(ELFFunctionListingTest, ScalarCompareMasksReadAsCComparisons) {
  // CMPSD, CMPSS and their VEX forms set an element's bits where their
  // predicate holds. Where the function leaves the floating environment
  // alone, the mask is the comparison: a predicate's operands may be
  // swapped (VEX GT_OQ is `b < a`) or the test negated (NLT is `!(a < b)`),
  // and a mask read whole is all ones or zero. A function that stores MXCSR
  // keeps the exact helper.
  const fs::path Source = tmpFile("compare-masks.s");
  std::ofstream(Source) << R"(.intel_syntax noprefix
.text
.globl equal
.type equal,@function
equal:
  cmpeqsd xmm0, xmm1
  movq rax, xmm0
  and eax, 1
  ret
.size equal, .-equal
.globl not_less
.type not_less,@function
not_less:
  cmpnltss xmm0, xmm1
  movd eax, xmm0
  and eax, 1
  ret
.size not_less, .-not_less
.globl at_most
.type at_most,@function
at_most:
  movsd qword ptr [rsp - 16], xmm1
  cmplesd xmm0, qword ptr [rsp - 16]
  movq rax, xmm0
  and eax, 1
  ret
.size at_most, .-at_most
.globl greater
.type greater,@function
greater:
  vcmpsd xmm2, xmm0, xmm1, 30
  vmovq rax, xmm2
  and eax, 1
  ret
.size greater, .-greater
.globl mask
.type mask,@function
mask:
  cmpeqsd xmm0, xmm1
  movq rax, xmm0
  ret
.size mask, .-mask
.globl kept
.type kept,@function
kept:
  stmxcsr dword ptr [rsp - 4]
  cmpltsd xmm0, xmm1
  movq rax, xmm0
  and eax, 1
  ret
.size kept, .-kept
)";
  const fs::path Library = tmpFile("compare-masks.so");
  const auto Built = exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                                    "-fuse-ld=lld",
#endif
                                    "-fPIC", "-shared", "-nostdlib", "-o",
                                    Library.string(), Source.string()});
  ASSERT_EQ(Built.exitCode, 0) << Built.err;
  const auto Read = [&](const fs::path &Path) {
    std::ifstream Input(Path);
    return std::string((std::istreambuf_iterator<char>(Input)), {});
  };
  const auto Lower = [](std::string Text) {
    for (char &C : Text)
      C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
    return Text;
  };
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C =
        tmpFile(LLVM ? "compare-masks-llvm.c" : "compare-masks.c.out");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     Library.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
    const std::string Text = Read(C);
    for (const char *Name :
         {"equal", "not_less", "at_most", "greater", "mask"}) {
      SCOPED_TRACE(Name);
      const std::string Body = definitionBody(Text, Name);
      ASSERT_FALSE(Body.empty()) << Text;
      EXPECT_EQ(Lower(Body).find("mxcsr"), std::string::npos) << Body;
    }
    const std::string Kept = definitionBody(Text, "kept");
    ASSERT_FALSE(Kept.empty()) << Text;
    EXPECT_NE(Lower(Kept).find("mxcsr"), std::string::npos) << Kept;
    if (LLVM)
      continue;
    const std::pair<const char *, const char *> Expected[] = {
        {"equal", "return (uint8_t)(arg0 == arg1);"},
        {"not_less", "!(arg0 < arg1)"},
        {"at_most", "arg0 <= "},
        {"greater", "return (uint8_t)(arg1 < arg0);"},
        {"mask", "return (arg0 == arg1 ? (int64_t)(-1) : (int64_t)0);"}};
    for (const auto &[Name, Line] : Expected)
      EXPECT_NE(definitionBody(Text, Name).find(Line), std::string::npos)
          << Name << "\n"
          << definitionBody(Text, Name);
  }
  const fs::path Pseudo = tmpFile("compare-masks.fast.c");
  const auto Fast = exec(
      ndBin(), {"fast-decompile", "-o", Pseudo.string(), Library.string()});
  ASSERT_EQ(Fast.exitCode, 0) << Fast.err;
  const std::string Text = Read(Pseudo);
  const auto FastBody = [&](llvm::StringRef Name) {
    // The heading starts a line with the type the function returns; a
    // call of the function in a statement is indented.
    const std::string Called = " " + Name.str() + "(";
    size_t At = Text.find(Called);
    while (At != std::string::npos && Text[Text.rfind('\n', At) + 1] == ' ')
      At = Text.find(Called, At + 1);
    const size_t End = At == std::string::npos ? At : Text.find("\n}\n", At);
    return End == std::string::npos ? std::string() : Text.substr(At, End - At);
  };
  EXPECT_NE(FastBody("equal").find("return xmm0_0 == xmm1_0;"),
            std::string::npos)
      << FastBody("equal");
  EXPECT_NE(FastBody("greater").find("return xmm1_0 < xmm0_0;"),
            std::string::npos)
      << FastBody("greater");
  EXPECT_NE(FastBody("kept").find("__neverd_x86_read_mxcsr("),
            std::string::npos)
      << FastBody("kept");
}

TEST_F(ELFFunctionListingTest, AnIDADatabaseNamesWhatNothingElseNames) {
  // `--ida-database` reads the function names of an IDA 9 database of this
  // very file, as --map reads a MAP's: they fill what the image and its
  // debug information leave unnamed (the stripped, hidden `inc`), and a name
  // the image states (the exported `twice`) outranks them. A database of
  // another input fails the load.
  const fs::path Source = tmpFile("ida-names.c");
  std::ofstream(Source)
      << "__attribute__((visibility(\"hidden\"), noinline)) int inc(int x) {"
         " return x + 1; }\n"
         "int twice(int x) { return inc(x) * 2; }\n"
         "__attribute__((used)) static int mapped_data = 7;\n";
  const auto Build = [&](const fs::path &Output, bool Strip) {
    std::vector<std::string> Args = {"--target=x86_64-linux-gnu",
                                     "-O1",
                                     "-fPIC",
                                     "-shared",
                                     "-nostdlib",
                                     "-o",
                                     Output.string(),
                                     Source.string()};
    if (Strip)
      Args.insert(Args.begin() + 4, "-Wl,--strip-all");
#if defined(__APPLE__)
    Args.push_back("-fuse-ld=lld");
#endif
    return exec("clang", Args);
  };
  const fs::path Named = tmpFile("ida-names-symbols.so");
  const fs::path Library = tmpFile("ida-names.so");
  ASSERT_EQ(Build(Named, false).exitCode, 0);
  ASSERT_EQ(Build(Library, true).exitCode, 0);
  // Stripping leaves the code where it was: the copy with symbols says where.
  const auto Symbol = [&](const char *Name) -> uint64_t {
    auto Object = llvm::object::ObjectFile::createObjectFile(Named.string());
    if (!Object) {
      llvm::consumeError(Object.takeError());
      return 0;
    }
    for (const auto &Sym : Object->getBinary()->symbols())
      if (auto SymName = Sym.getName(); SymName && *SymName == Name)
        if (auto Address = Sym.getAddress())
          return *Address;
    return 0;
  };
  const uint64_t Inc = Symbol("inc"), Twice = Symbol("twice");
  const uint64_t Data = Symbol("mapped_data");
  ASSERT_TRUE(Inc && Twice && Data);
  std::ifstream Input(Library, std::ios::binary);
  const std::string Bytes((std::istreambuf_iterator<char>(Input)), {});
  const auto Digest = llvm::SHA256::hash(llvm::arrayRefFromStringRef(Bytes));
  const auto Write = [&](const fs::path &Path, const std::string &Hash,
                         bool OnlyData = false) {
    ida_test::Records Contents{
        {ida_test::key(Inc, 'N'), "plus_one"},
        {ida_test::key(Twice, 'N'), "double_it"},
        ida_test::functionRange(Inc, 4),
        ida_test::functionRange(Twice, 4),
        {"N$ funcs", ida_test::le64(ida_test::FunctionsNode)},
        {"NRoot Node", ida_test::le64(ida_test::RootNode)},
        {ida_test::key(ida_test::RootNode, 'S', 0x545), Hash}};
    if (OnlyData) {
      Contents.erase(ida_test::key(Inc, 'N'));
      Contents.erase(ida_test::key(Twice, 'N'));
      Contents.erase(ida_test::functionRange(Inc, 4).first);
      Contents.erase(ida_test::functionRange(Twice, 4).first);
    }
    Contents.emplace(ida_test::key(Data, 'N'), "not_a_function");
    Contents.insert(ida_test::functionRange(Data, 4));
    std::ofstream(Path, std::ios::binary)
        << ida_test::database(Contents, /*Split=*/true)->getBuffer().str();
  };
  const fs::path Database = tmpFile("ida-names.i64");
  Write(Database, std::string(Digest.begin(), Digest.end()));
  const auto Read = [](const fs::path &Path) {
    std::ifstream In(Path);
    return std::string((std::istreambuf_iterator<char>(In)), {});
  };

  const fs::path C = tmpFile("ida-names.c.out");
  const auto Decompiled =
      exec(ndBin(), {"decompile", "--ida-database", Database.string(), "-o",
                     C.string(), Library.string()});
  ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
  EXPECT_NE(Decompiled.out.find("Debug: ida (ida-names.i64)"),
            std::string::npos)
      << Decompiled.out;
  const std::string Text = Read(C);
  EXPECT_FALSE(definitionBody(Text, "plus_one").empty()) << Text;
  EXPECT_NE(definitionBody(Text, "twice").find("plus_one("), std::string::npos)
      << Text;
  EXPECT_TRUE(definitionBody(Text, "double_it").empty()) << Text;

  const fs::path Plain = tmpFile("ida-names-plain.c.out");
  const auto Again =
      exec(ndBin(), {"decompile", "-o", Plain.string(), Library.string()});
  ASSERT_EQ(Again.exitCode, 0) << Again.err;
  EXPECT_EQ(Read(Plain).find("plus_one"), std::string::npos) << Read(Plain);

  EXPECT_EQ(Text.find("not_a_function"), std::string::npos) << Text;
  const fs::path DataOnly = tmpFile("ida-data-only.i64");
  Write(DataOnly, std::string(Digest.begin(), Digest.end()), /*OnlyData=*/true);
  const auto NoCode = exec(
      ndBin(), {"decompile", "--ida-database", DataOnly.string(), "-o",
                tmpFile("ida-data-only.c.out").string(), Library.string()});
  EXPECT_NE(NoCode.exitCode, 0);
  EXPECT_NE(NoCode.err.find("no function names where the image maps code"),
            std::string::npos)
      << NoCode.err;

  const fs::path Other = tmpFile("ida-other.i64");
  Write(Other, std::string(32, '\x5A'));
  const auto Refused =
      exec(ndBin(), {"decompile", "--ida-database", Other.string(), "-o",
                     tmpFile("ida-other.c.out").string(), Library.string()});
  EXPECT_NE(Refused.exitCode, 0);
  EXPECT_NE(Refused.err.find("describes another input"), std::string::npos)
      << Refused.err;
}

TEST_F(ELFFunctionListingTest, AnIndexedAccessTakesItsIndexAsAnInteger) {
  // `movzx eax, byte [rdi+rsi]` adds its index register to its base
  // register: the base is the pointer, and the index the integer it is, not
  // a second pointer.
  const fs::path Source = tmpFile("indexed.c");
  std::ofstream(Source) << R"(
char pick(const char *xs, long i) { return xs[i]; }
int pick_checked(const char *xs, unsigned long n, unsigned long i) {
  if (i >= n)
    return -1;
  return xs[i];
}
)";
  const fs::path Library = tmpFile("indexed.so");
  const auto Built = exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                                    "-fuse-ld=lld",
#endif
                                    "-O2", "-fPIC", "-shared", "-nostdlib",
                                    "-o", Library.string(), Source.string()});
  ASSERT_EQ(Built.exitCode, 0) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C = tmpFile(LLVM ? "indexed-llvm.c" : "indexed.c.out");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     Library.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    // The line that opens a definition.
    const auto Signature = [&](llvm::StringRef Name) -> std::string {
      const std::string Key = " " + Name.str() + "(";
      for (size_t At = Text.find(Key); At != std::string::npos;
           At = Text.find(Key, At + 1)) {
        const size_t Begin = Text.rfind('\n', At) + 1;
        const std::string Line =
            Text.substr(Begin, Text.find('\n', At) - Begin);
        if (llvm::StringRef(Line).ends_with("{"))
          return Line;
      }
      return {};
    };
    const std::string PickLine = Signature("pick");
    const std::string CheckedLine = Signature("pick_checked");
    ASSERT_FALSE(PickLine.empty()) << Text;
    ASSERT_FALSE(CheckedLine.empty()) << Text;
    EXPECT_NE(PickLine.find("void* arg0"), std::string::npos) << PickLine;
    EXPECT_EQ(PickLine.find("void* arg1"), std::string::npos) << PickLine;
    EXPECT_NE(CheckedLine.find("void* arg0"), std::string::npos) << CheckedLine;
    EXPECT_EQ(CheckedLine.find("void* arg2"), std::string::npos) << CheckedLine;
  }
}

TEST_F(ELFFunctionListingTest, ATableReadTakesItsIndexAsAnInteger) {
  // `movzx eax, byte [rdi+rax]` with the table's address in RAX reads an
  // object the code holds the address of: the incoming word is the offset
  // into it, not a pointer.
  const fs::path Source = tmpFile("table.c");
  std::ofstream(Source) << R"(
static const unsigned char weights[64] = {3, 1, 4, 1, 5, 9, 2, 6};
static unsigned long totals[64];
unsigned char weight(unsigned long i) { return weights[i]; }
unsigned long add_total(unsigned long i, unsigned long n) {
  return totals[i] += n;
}
)";
  const fs::path Library = tmpFile("table.so");
  const auto Built = exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                                    "-fuse-ld=lld",
#endif
                                    "-O2", "-fPIC", "-shared", "-nostdlib",
                                    "-o", Library.string(), Source.string()});
  ASSERT_EQ(Built.exitCode, 0) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C = tmpFile(LLVM ? "table-llvm.c" : "table.c.out");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     Library.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    // The line that opens a definition.
    const auto Signature = [&](llvm::StringRef Name) -> std::string {
      const std::string Key = " " + Name.str() + "(";
      for (size_t At = Text.find(Key); At != std::string::npos;
           At = Text.find(Key, At + 1)) {
        const size_t Begin = Text.rfind('\n', At) + 1;
        const std::string Line =
            Text.substr(Begin, Text.find('\n', At) - Begin);
        if (llvm::StringRef(Line).ends_with("{"))
          return Line;
      }
      return {};
    };
    const std::string WeightLine = Signature("weight");
    const std::string TotalLine = Signature("add_total");
    ASSERT_FALSE(WeightLine.empty()) << Text;
    ASSERT_FALSE(TotalLine.empty()) << Text;
    EXPECT_EQ(WeightLine.find("void*"), std::string::npos) << WeightLine;
    EXPECT_EQ(TotalLine.find("void*"), std::string::npos) << TotalLine;
  }
}

TEST_F(ELFFunctionListingTest, AGoStringNoteEndsWhereItsLengthSays) {
  // Go keeps its strings back to back with no terminator and passes each as
  // its address and its length: the note beside a string argument reads that
  // string, not the strings the image keeps after it.
#if defined(_WIN32)
  GTEST_SKIP() << "the Go fixture builds through a POSIX environment";
#else
  std::string Go;
  if (const char *FromEnv = std::getenv("NEVERD_TEST_GO"))
    Go = FromEnv;
  else if (auto Found = llvm::sys::findProgramByName("go"))
    Go = *Found;
  if (Go.empty() || !llvm::sys::fs::can_execute(Go))
    GTEST_SKIP() << "no Go toolchain";
  const fs::path Dir = tmpFile("gostrings");
  fs::create_directories(Dir);
  std::ofstream(Dir / "go.mod") << "module gostrings\n\ngo 1.21\n";
  std::ofstream(Dir / "main.go") << R"(package main

import "os"

//go:noinline
func show(s string) int { return len(s) * 2 }

func main() { os.Exit(show("bound") + show("dangling")) }
)";
  const fs::path Program = Dir / "gostrings";
  const auto Built =
      exec("env", {"GOCACHE=" + (Dir / "cache").string(),
                   "GOPATH=" + (Dir / "path").string(), "GOFLAGS=-mod=mod",
                   "GOTOOLCHAIN=local", "CGO_ENABLED=0", "GOOS=linux",
                   "GOARCH=amd64", Go, "build", "-C", Dir.string(), "-trimpath",
                   "-o", Program.string(), "."});
  ASSERT_EQ(Built.exitCode, 0) << Built.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C = tmpFile(LLVM ? "gostrings-llvm.c" : "gostrings.c");
    std::vector<std::string> Args = {"decompile", "--func=main.main", "-o",
                                     C.string(), Program.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    // Each note is its string alone, beside the address the length follows.
    for (const char *Word : {"bound", "dangling"})
      EXPECT_NE(Text.find(std::string("/* \"") + Word + "\" */, "),
                std::string::npos)
          << Word << "\n"
          << Text;
  }
#endif
}

TEST_F(ELFFunctionListingTest, AnAlignmentPopBeforeReturnHandsBackNothing) {
  // `push %rax` aligns the stack for a call, and `pop %rax` takes the slot
  // back before `ret`: the register then holds what the function was
  // entered with, which no path wrote, so the function returns no value
  // rather than the undefined register it was entered with. A result a call
  // leaves there, which a slot keeps for the return, stays the result.
  const std::string Source = ".text\n"
                             ".globl helper\n"
                             ".type helper,@function\n"
                             "helper:\n"
                             "  movl %edi, gsink(%rip)\n"
                             "  ret\n"
                             ".size helper, .-helper\n"
                             ".globl aligned\n"
                             ".type aligned,@function\n"
                             "aligned:\n"
                             "  pushq %rax\n"
                             "  call helper\n"
                             "  popq %rax\n"
                             "  ret\n"
                             ".size aligned, .-aligned\n"
                             ".globl value\n"
                             ".type value,@function\n"
                             "value:\n"
                             "  leaq 7(%rdi), %rax\n"
                             "  ret\n"
                             ".size value, .-value\n"
                             ".globl forwarded\n"
                             ".type forwarded,@function\n"
                             "forwarded:\n"
                             "  pushq %rbp\n"
                             "  movq %rsp, %rbp\n"
                             "  subq $16, %rsp\n"
                             "  call value\n"
                             "  movq %rax, -8(%rbp)\n"
                             "  movq -8(%rbp), %rax\n"
                             "  addq $16, %rsp\n"
                             "  popq %rbp\n"
                             "  ret\n"
                             ".size forwarded, .-forwarded\n"
                             ".globl caller\n"
                             ".type caller,@function\n"
                             "caller:\n"
                             "  pushq %rbx\n"
                             "  movl $5, %edi\n"
                             "  call aligned\n"
                             "  movl $6, %edi\n"
                             "  call forwarded\n"
                             "  movl %eax, gsink(%rip)\n"
                             "  popq %rbx\n"
                             "  ret\n"
                             ".size caller, .-caller\n"
                             ".bss\n"
                             ".globl gsink\n"
                             "gsink: .long 0\n";
  const fs::path Assembly = tmpFile("alignpop.s");
  std::ofstream(Assembly) << Source;
  const fs::path Object = tmpFile("alignpop.o");
  const fs::path Program = tmpFile("alignpop");
  const RunResult Assembled =
      exec("clang", {"--target=x86_64-linux-gnu", "-c", Assembly.string(), "-o",
                     Object.string()});
  if (!Assembled.ok())
    GTEST_SKIP() << "clang cannot assemble x86 here: " << Assembled.err;
  const RunResult Linked = exec("ld.lld", {"-static", "-e", "caller", "-o",
                                           Program.string(), Object.string()});
  if (!Linked.ok())
    GTEST_SKIP() << "ld.lld cannot link x86 here: " << Linked.err;
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const fs::path C = tmpFile(LLVM ? "alignpop-llvm.c" : "alignpop.c");
    std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                     Program.string()};
    if (LLVM)
      Args.insert(Args.begin() + 1, "--llvm");
    const RunResult Decompiled = exec(ndBin(), Args);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    EXPECT_NE(Text.find("void aligned("), std::string::npos) << Text;
    const std::string Body = definitionBody(Text, "aligned");
    ASSERT_FALSE(Body.empty()) << Text;
    EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
    EXPECT_NE(Text.find(" forwarded("), std::string::npos) << Text;
    EXPECT_EQ(Text.find("void forwarded("), std::string::npos) << Text;
  }
}

TEST_F(ELFFunctionListingTest, ARetOfAPushedLabelIsTheJumpItMakes) {
  // `push label; ret` goes to the label: within the function, its code
  // after the RET is the function's; at another function's entry, where
  // the RET leaves the caller's return address on top, it is a tail call.
  // A return address the function pops and pushes back stays a return.
  for (const bool Is64 : {false, true}) {
    SCOPED_TRACE(Is64);
    const std::string Word = Is64 ? "q" : "l";
    const std::string Argument =
        Is64 ? "  movl %edi, %eax\n" : "  movl 4(%esp), %eax\n";
    const std::string Source = ".text\n"
                               ".globl pushed_label\n"
                               ".type pushed_label,@function\n"
                               "pushed_label:\n" +
                               Argument + "  push" + Word +
                               " $1f\n"
                               "  ret\n"
                               "1:\n"
                               "  addl $2, %eax\n"
                               "  ret\n"
                               ".size pushed_label, .-pushed_label\n"
                               ".globl pushed_entry\n"
                               ".type pushed_entry,@function\n"
                               "pushed_entry:\n"
                               "  push" +
                               Word +
                               " $helper\n"
                               "  ret\n"
                               ".size pushed_entry, .-pushed_entry\n"
                               ".globl moved_return\n"
                               ".type moved_return,@function\n"
                               "moved_return:\n"
                               "  pop" +
                               Word + (Is64 ? " %rcx\n" : " %ecx\n") + "  sub" +
                               Word + (Is64 ? " $32, %rsp\n" : " $16, %esp\n") +
                               "  push" + Word +
                               (Is64 ? " %rcx\n" : " %ecx\n") +
                               "  movl $3, %eax\n"
                               "  ret\n"
                               ".size moved_return, .-moved_return\n"
                               ".globl helper\n"
                               ".type helper,@function\n"
                               "helper:\n" +
                               Argument +
                               "  addl $7, %eax\n"
                               "  ret\n"
                               ".size helper, .-helper\n"
                               ".globl caller\n"
                               ".type caller,@function\n"
                               "caller:\n"
                               "  call pushed_label\n"
                               "  call pushed_entry\n"
                               "  call moved_return\n"
                               "  ret\n"
                               ".size caller, .-caller\n";
    const fs::path Assembly = tmpFile(Is64 ? "pushed64.s" : "pushed32.s");
    std::ofstream(Assembly) << Source;
    const fs::path Object = tmpFile(Is64 ? "pushed64.o" : "pushed32.o");
    const fs::path Program = tmpFile(Is64 ? "pushed64" : "pushed32");
    const RunResult Assembled =
        exec("clang",
             {Is64 ? "--target=x86_64-linux-gnu" : "--target=i386-linux-gnu",
              "-c", Assembly.string(), "-o", Object.string()});
    if (!Assembled.ok())
      GTEST_SKIP() << "clang cannot assemble x86 here: " << Assembled.err;
    std::vector<std::string> Link = {
        "-static", "-e", "caller", "-o", Program.string(), Object.string()};
    if (!Is64)
      Link.insert(Link.begin(), {"-m", "elf_i386"});
    const RunResult Linked = exec("ld.lld", Link);
    if (!Linked.ok())
      GTEST_SKIP() << "ld.lld cannot link x86 here: " << Linked.err;
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const fs::path C = tmpFile(LLVM ? "pushed-llvm.c" : "pushed.c");
      std::vector<std::string> Args = {"decompile", "-o", C.string(),
                                       Program.string()};
      if (LLVM)
        Args.insert(Args.begin() + 1, "--llvm");
      const RunResult Decompiled = exec(ndBin(), Args);
      ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
      std::ifstream Input(C);
      const std::string Text((std::istreambuf_iterator<char>(Input)), {});
      const std::string Label = definitionBody(Text, "pushed_label");
      EXPECT_NE(Label.find("+ 2"), std::string::npos) << Text;
      const std::string Entry = definitionBody(Text, "pushed_entry");
      EXPECT_NE(Entry.find("helper("), std::string::npos) << Text;
      const std::string Moved = definitionBody(Text, "moved_return");
      EXPECT_NE(Moved.find("return 3"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("jmp {*%0|%0}"), std::string::npos) << Text;
    }
  }
}

TEST_F(ELFFunctionListingTest, CrossReferencesTakeAFunctionOrImportName) {
  // `xrefs --addr` reads its target as `disasm --func` does: a function's
  // name, then an import's, where its PLT entry takes the calls, then a
  // hexadecimal address.
  const fs::path Source = tmpFile("xrefs_names.c");
  {
    std::ofstream Out(Source);
    // Hidden, so the call reaches the function itself rather than a PLT
    // entry that semantic interposition would put between them.
    Out << "int puts(const char *);\n"
           "__attribute__((noinline, visibility(\"hidden\"))) int\n"
           "helper(int x) { return x * 3; }\n"
           "int caller(int y) { return helper(y) + puts(\"hi\"); }\n";
  }
  const fs::path Library = tmpFile("xrefs_names.so");
  const RunResult Built =
      exec("clang", {"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                     "-fuse-ld=lld",
#endif
                     "-O1", "-fPIC", "-shared", "-nostdlib", Source.string(),
                     "-o", Library.string()});
  if (!Built.ok())
    GTEST_SKIP() << "clang cannot link an x86-64 ELF shared object here: "
                 << Built.err;
  std::string HelperReport;
  for (const char *Name : {"helper", "puts"}) {
    SCOPED_TRACE(Name);
    const RunResult Xrefs =
        exec(ndBin(), {"xrefs", "--addr", Name, Library.string()});
    ASSERT_TRUE(Xrefs.ok()) << Xrefs.err;
    const std::optional<unsigned> Found = referencesFound(Xrefs.out);
    ASSERT_TRUE(Found) << Xrefs.out;
    EXPECT_GE(*Found, 1u) << Xrefs.out;
    if (std::string_view(Name) == "helper")
      HelperReport = Xrefs.out;
  }
  // Text that starts with 0x is the address it spells.
  const size_t To = HelperReport.find("XRefs to ");
  ASSERT_NE(To, std::string::npos) << HelperReport;
  const size_t Colon = HelperReport.find(':', To);
  ASSERT_NE(Colon, std::string::npos) << HelperReport;
  const std::string Address = HelperReport.substr(To + 9, Colon - To - 9);
  const RunResult ByAddress =
      exec(ndBin(), {"xrefs", "--addr", Address, Library.string()});
  ASSERT_TRUE(ByAddress.ok()) << ByAddress.err;
  const size_t ByAddressTo = ByAddress.out.find("XRefs to ");
  ASSERT_NE(ByAddressTo, std::string::npos) << ByAddress.out;
  EXPECT_EQ(ByAddress.out.substr(ByAddressTo), HelperReport.substr(To));
  const RunResult Missing =
      exec(ndBin(), {"xrefs", "--addr", "no_such_symbol", Library.string()});
  EXPECT_FALSE(Missing.ok());
  EXPECT_TRUE(Missing.errContains("no_such_symbol")) << Missing.err;
}

} // namespace
