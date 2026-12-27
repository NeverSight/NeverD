//===- RPXModuleFixture.h - A Wii U module the tests lay out ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A small Wii U program: it calls a function of its own, one of another
/// module through the linker's stub and one straight, reads a variable of
/// another module, and exports a function, a variable and a thread-local
/// one. Its code is a compressed section, the rest is as it is in memory.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LOADER_RPXMODULEFIXTURE_H
#define NEVERD_UNITTESTS_LOADER_RPXMODULEFIXTURE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/CRC.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::rpx_test {

using Bytes = std::vector<uint8_t>;

inline constexpr uint32_t kText = 0x02000000, kTwice = kText + 0x30,
                          kStub = kText + 0x38, kAsks = kText + 0x48,
                          kConstants = 0x10000000, kData = 0x10000100,
                          kZeros = 0x10000200, kFunctionImports = 0xC0000100,
                          kVariableImports = 0xC0000200;

inline void add32(Bytes &B, uint32_t Value) {
  for (unsigned Shift = 32; Shift; Shift -= 8)
    B.push_back(static_cast<uint8_t>(Value >> (Shift - 8)));
}

inline void put32(Bytes &B, size_t At, uint32_t Value) {
  for (unsigned I = 0; I < 4; ++I)
    B[At + I] = static_cast<uint8_t>(Value >> (24 - 8 * I));
}

inline Bytes words(llvm::ArrayRef<uint32_t> Values) {
  Bytes B;
  for (const uint32_t Value : Values)
    add32(B, Value);
  return B;
}

inline void addText(Bytes &B, const std::string &Text) {
  B.insert(B.end(), Text.begin(), Text.end());
  B.push_back(0);
}

struct TestRelocation {
  uint32_t Address = 0;
  uint8_t Type = 0;
  uint32_t Symbol = 0;
  int32_t Addend = 0;
};

struct TestSection {
  std::string Name;
  uint32_t Type = 0;
  uint32_t Flags = 0;
  uint32_t Address = 0;
  Bytes Data = {};
  uint32_t Link = 0;
  uint32_t Info = 0;
  /// The size of a section without bytes.
  uint32_t ZeroFill = 0;
  /// The records of a section of relocations, behind its bytes.
  std::vector<TestRelocation> Relocations = {};
  /// What the file holds of it where that is not what its flags say.
  std::optional<Bytes> Stored = std::nullopt;
};

struct TestSymbol {
  std::string Name;
  uint32_t Value = 0;
  uint32_t Size = 0;
  uint8_t Info = 0;
  uint16_t Section = 0;
};

/// The flag of a section whose bytes in the file are compressed.
inline constexpr uint32_t kCompressed = 0x08000000;

/// The sections of the module, by their place in its table. The last two
/// stay last in any module.
enum : unsigned {
  None,
  Text,
  TextRelocations,
  Constants,
  Data,
  DataRelocations,
  Zeros,
  FunctionExports,
  VariableExports,
  FunctionImports,
  VariableImports,
  SymbolTable,
  SymbolNames,
  SectionNames,
  Checksums,
  Information,
  SectionCount
};

/// Its symbols, by their place in that table.
enum : unsigned {
  NoSymbol,
  Start,
  Twice,
  Report,
  Finish,
  Counter,
  Maybe,
  Table,
};

struct TestModule {
  std::vector<TestSection> Sections;
  std::vector<TestSymbol> Symbols;
  std::vector<TestRelocation> OfText, OfData;
  uint32_t Entry = kText;
  /// Bit 1 marks a program.
  uint32_t Flags = 2;
  uint32_t SmallDataBase = 0;
  uint32_t SmallData2Base = 0;

  /// Add \p Section before the last two, and return its place.
  uint16_t add(TestSection Section) {
    const size_t At = Sections.size() - 2;
    Sections.insert(Sections.begin() + At, std::move(Section));
    return static_cast<uint16_t>(At);
  }

  /// Add \p Symbol, and return its place.
  uint32_t add(TestSymbol Symbol) {
    Symbols.push_back(std::move(Symbol));
    return static_cast<uint32_t>(Symbols.size() - 1);
  }

  /// The module's file.
  Bytes file() const;
};

/// \p Data as a zlib stream of one stored block behind its size.
inline Bytes compressed(const Bytes &Data) {
  Bytes B;
  add32(B, static_cast<uint32_t>(Data.size()));
  B.insert(B.end(), {0x78, 0x01, 0x01, static_cast<uint8_t>(Data.size()),
                     static_cast<uint8_t>(Data.size() >> 8),
                     static_cast<uint8_t>(~Data.size()),
                     static_cast<uint8_t>(~Data.size() >> 8)});
  B.insert(B.end(), Data.begin(), Data.end());
  uint32_t Low = 1, High = 0;
  for (const uint8_t Byte : Data) {
    Low = (Low + Byte) % 65521;
    High = (High + Low) % 65521;
  }
  add32(B, High << 16 | Low);
  return B;
}

inline TestModule program() {
  using namespace llvm::ELF;
  constexpr uint32_t Report_ = kFunctionImports + 0x18,
                     Finish_ = kFunctionImports + 0x20,
                     Counter_ = kVariableImports + 0x18;
  TestModule M;
  M.Sections.resize(SectionCount);
  M.Sections[Text] = {
      ".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR | kCompressed, kText,
      words({
          // start: stwu r1, -16(r1); mflr r0; stw r0, 20(r1); bl twice;
          // bl report_stub; lis r9, counter@ha; lwz r3, counter@l(r9);
          // bl finish; lwz r0, 20(r1); mtlr r0; addi r1, r1, 16; blr
          0x9421FFF0,
          0x7C0802A6,
          0x90010014,
          0x48000025,
          0x48000029,
          0x3D20C000,
          0x80690218,
          0x4A000105,
          0x80010014,
          0x7C0803A6,
          0x38210010,
          0x4E800020,
          // twice: slwi r3, r3, 1; blr
          0x5463083C,
          0x4E800020,
          // report_stub: lis r12, report@ha; addi r12, r12, report@l;
          // mtctr r12; bctr
          0x3D80C000,
          0x398C0118,
          0x7D8903A6,
          0x4E800420,
          // asks: lis r9, maybe@ha; addi r9, r9, maybe@l; cmpwi r9, 0;
          // beqlr; b maybe
          0x3D200000,
          0x39290000,
          0x2C090000,
          0x4D820020,
          0x49FFFFA8,
      })};
  M.OfText = {
      {kText + 0x0C, R_PPC_REL24, Twice},
      {kText + 0x10, R_PPC_REL24, Start, 0x38},
      {kText + 0x16, R_PPC_ADDR16_HA, Counter},
      {kText + 0x1A, R_PPC_ADDR16_LO, Counter},
      {kText + 0x1C, R_PPC_REL24, Finish},
      {kStub + 0x02, R_PPC_ADDR16_HA, Report},
      {kStub + 0x06, R_PPC_ADDR16_LO, Report},
      {kAsks + 0x02, R_PPC_ADDR16_HA, Maybe},
      {kAsks + 0x06, R_PPC_ADDR16_LO, Maybe},
      {kAsks + 0x10, R_PPC_REL24, Maybe},
  };
  M.Sections[TextRelocations] = {".rela.text", SHT_RELA,    0,   0,
                                 {},           SymbolTable, Text};
  Bytes Greeting;
  addText(Greeting, "Hello from a module");
  // Every data section is marked writable, as the tools for modules do.
  M.Sections[Constants] = {".rodata", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE,
                           kConstants, Greeting};
  M.Sections[Data] = {".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, kData,
                      words({kTwice, Finish_, Counter_ + 4, 7})};
  M.OfData = {{kData, R_PPC_ADDR32, Twice},
              {kData + 4, R_PPC_ADDR32, Finish},
              {kData + 8, R_PPC_ADDR32, Counter, 4}};
  M.Sections[DataRelocations] = {".rela.data", SHT_RELA,    0,   0,
                                 {},           SymbolTable, Data};
  M.Sections[Zeros] = {".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, kZeros, {}, 0,
                       0,      0x40};
  // A count, a signature, then an address and the offset of a name each.
  Bytes Functions = words({1, 0, kTwice, 16});
  addText(Functions, "twice");
  M.Sections[FunctionExports] = {".fexports", 0x80000001,
                                 SHF_ALLOC | SHF_EXECINSTR, 0xC0000020,
                                 Functions};
  Bytes Variables = words({2, 0, kData, 24, 8, 0x80000000u | 30});
  addText(Variables, "table");
  addText(Variables, "slot");
  M.Sections[VariableExports] = {".dexports", 0x80000001, SHF_ALLOC, 0xC0000060,
                                 Variables};
  // Two words and the library's name; its symbols have their places behind.
  const auto Library = [](const char *Name) {
    Bytes B = words({1, 0x12345678});
    addText(B, Name);
    B.resize(0x28);
    return B;
  };
  M.Sections[FunctionImports] = {".fimport_coreinit", 0x80000002,
                                 SHF_ALLOC | SHF_EXECINSTR, kFunctionImports,
                                 Library("coreinit")};
  M.Sections[VariableImports] = {".dimport_gx2", 0x80000002, SHF_ALLOC,
                                 kVariableImports, Library("gx2")};
  const auto Kind = [](unsigned Binding, unsigned Type) {
    return static_cast<uint8_t>(Binding << 4 | Type);
  };
  M.Symbols = {
      {},
      {"start", kText, 0x30, Kind(STB_GLOBAL, STT_FUNC), Text},
      {"twice", kTwice, 8, Kind(STB_GLOBAL, STT_FUNC), Text},
      {"report", Report_, 0, Kind(STB_GLOBAL, STT_FUNC), FunctionImports},
      {"finish", Finish_, 0, Kind(STB_GLOBAL, STT_FUNC), FunctionImports},
      {"counter", Counter_, 0, Kind(STB_GLOBAL, STT_OBJECT), VariableImports},
      {"maybe", 0, 0, Kind(STB_WEAK, STT_NOTYPE), SHN_UNDEF},
      {"table", kData, 16, Kind(STB_GLOBAL, STT_OBJECT), Data},
  };
  M.Sections[SymbolTable] = {".symtab", SHT_SYMTAB,  SHF_ALLOC, 0xC0000300,
                             {},        SymbolNames, 1};
  M.Sections[SymbolNames] = {".strtab", SHT_STRTAB, SHF_ALLOC, 0xC0000400};
  M.Sections[SectionNames] = {".shstrtab", SHT_STRTAB, SHF_ALLOC, 0xC0000500};
  M.Sections[Checksums] = {"", 0x80000003};
  M.Sections[Information] = {"", 0x80000004};
  return M;
}

inline Bytes TestModule::file() const {
  using namespace llvm::ELF;
  std::vector<TestSection> S = Sections;
  TestSection &Sums = S[S.size() - 2], &Last = S[S.size() - 1];
  S[TextRelocations].Relocations = OfText;
  S[DataRelocations].Relocations = OfData;
  for (TestSection &Each : S)
    for (const TestRelocation &R : Each.Relocations) {
      add32(Each.Data, R.Address);
      add32(Each.Data, R.Symbol << 8 | R.Type);
      add32(Each.Data, static_cast<uint32_t>(R.Addend));
    }
  S[SymbolNames].Data = {0};
  for (const TestSymbol &Symbol : Symbols) {
    Bytes &Table = S[SymbolTable].Data;
    add32(Table, Symbol.Name.empty()
                     ? 0
                     : static_cast<uint32_t>(S[SymbolNames].Data.size()));
    add32(Table, Symbol.Value);
    add32(Table, Symbol.Size);
    add32(Table, uint32_t(Symbol.Info) << 24 | Symbol.Section);
    if (!Symbol.Name.empty())
      addText(S[SymbolNames].Data, Symbol.Name);
  }
  Bytes Info(0x60, 0);
  put32(Info, 0x00, 0xCAFE0402);
  put32(Info, 0x04, 0x60);
  put32(Info, 0x0C, 0x240);
  put32(Info, 0x24, SmallDataBase);
  put32(Info, 0x28, SmallData2Base);
  put32(Info, 0x2C, 0x10000);
  put32(Info, 0x34, Flags);
  put32(Info, 0x38, 0x8000);
  put32(Info, 0x40, 0x5078);
  put32(Info, 0x50, 0x51BA);
  put32(Info, 0x54, 0x01);
  Last.Data = Info;
  S[SectionNames].Data = {0};
  std::vector<uint32_t> Names;
  for (const TestSection &Each : S) {
    Names.push_back(Each.Name.empty()
                        ? 0
                        : static_cast<uint32_t>(S[SectionNames].Data.size()));
    if (!Each.Name.empty())
      addText(S[SectionNames].Data, Each.Name);
  }
  Bytes Table;
  for (const TestSection &Each : S)
    add32(Table,
          &Each == &Sums || Each.Data.empty() ? 0 : llvm::crc32(Each.Data));
  Sums.Data = Table;

  constexpr uint32_t kSectionTable = 0x40, kRecord = 40;
  Bytes File(kSectionTable + S.size() * kRecord, 0);
  const uint8_t Ident[] = {0x7F,        'E', 'L',  'F', ELFCLASS32,
                           ELFDATA2MSB, 1,   0xCA, 0xFE};
  std::copy(std::begin(Ident), std::end(Ident), File.begin());
  put32(File, 0x10, 0xFE01u << 16 | EM_PPC);
  put32(File, 0x14, 1);
  put32(File, 0x18, Entry);
  put32(File, 0x20, kSectionTable);
  put32(File, 0x28, 52u << 16);
  put32(File, 0x2C, kRecord);
  put32(File, 0x30, static_cast<uint32_t>(S.size()) << 16 | SectionNames);
  for (size_t I = 0; I < S.size(); ++I) {
    const Bytes Stored = S[I].Stored                ? *S[I].Stored
                         : S[I].Flags & kCompressed ? compressed(S[I].Data)
                                                    : S[I].Data;
    const uint32_t Fields[] = {
        Names[I],
        S[I].Type,
        S[I].Flags,
        S[I].Address,
        Stored.empty() ? 0 : static_cast<uint32_t>(File.size()),
        S[I].ZeroFill ? S[I].ZeroFill : static_cast<uint32_t>(Stored.size()),
        S[I].Link,
        S[I].Info,
        4,
        0};
    for (size_t F = 0; F < std::size(Fields); ++F)
      put32(File, kSectionTable + I * kRecord + F * 4, Fields[F]);
    File.insert(File.end(), Stored.begin(), Stored.end());
  }
  return File;
}

/// The program with a section of code farther behind the first than a
/// branch reaches: a function that calls `twice` and goes on to `finish`,
/// which `start` calls instead of `twice`.
inline constexpr uint32_t kFar = kText + 0x2800000;
inline TestModule farProgram() {
  using namespace llvm::ELF;
  TestModule M = program();
  // far: stwu r1, -16(r1); mflr r0; stw r0, 20(r1); bl twice;
  // lwz r0, 20(r1); mtlr r0; addi r1, r1, 16; b finish
  const uint16_t Far = M.add(
      TestSection{".text.far", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, kFar,
                  words({0x9421FFF0, 0x7C0802A6, 0x90010014, 0x48000001,
                         0x80010014, 0x7C0803A6, 0x38210010, 0x48000000})});
  M.add(TestSection{
      ".rela.text.far",
      SHT_RELA,
      0,
      0,
      {},
      SymbolTable,
      Far,
      0,
      {{kFar + 0x0C, R_PPC_REL24, Twice}, {kFar + 0x1C, R_PPC_REL24, Finish}}});
  M.OfText[0].Symbol = M.add(TestSymbol{"far", kFar, 0x20, 0x12, Far});
  put32(M.Sections[Text].Data, 0x0C, 0x48000001);
  return M;
}

} // namespace neverd::rpx_test

#endif // NEVERD_UNITTESTS_LOADER_RPXMODULEFIXTURE_H
