//===- VitaModuleTests.cpp - Reading PlayStation Vita modules -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading PlayStation Vita modules the tests lay out: what a module says in
/// each version of its records, each form its relocations are stored in,
/// modules that are signed, compressed, encrypted or damaged, and the names of
/// the system's libraries.
//===----------------------------------------------------------------------===//

#include "VitaModuleFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/Vita/VitaModule.h"
#include "neverd/loader/Vita/VitaNames.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <vector>

using namespace neverd;
using namespace neverd::vita_test;
using namespace llvm::ELF;

namespace {

/// Where the ELF file has a field of the header of segment \p Index.
constexpr size_t segmentFieldAt(unsigned Index, unsigned Field) {
  return sizeof(Elf32_Ehdr) + Index * sizeof(Elf32_Phdr) + Field * 4;
}

vita::Module read(const Bytes &File) {
  llvm::Expected<vita::Module> M = vita::readVitaModule(File);
  if (M)
    return std::move(*M);
  ADD_FAILURE() << llvm::toString(M.takeError());
  return {};
}

std::string failureOf(const Bytes &File) {
  llvm::Expected<vita::Module> M = vita::readVitaModule(File);
  if (M)
    return {};
  return llvm::toString(M.takeError());
}

/// Why the module that \p Change makes of the test's does not read.
std::string failureWith(const std::function<void(TestModule &)> &Change) {
  TestModule M = program();
  Change(M);
  return failureOf(M.file());
}

using Stored = std::tuple<uint32_t, uint8_t, uint32_t>;

/// The relocations of \p M from \p First on: the place, the type and the
/// target of each.
std::vector<Stored> storedBy(const vita::Module &M, size_t First = 0) {
  std::vector<Stored> Out;
  for (const vita::Relocation &R : llvm::drop_begin(M.Relocations, First)) {
    EXPECT_TRUE(R.IsApplied) << llvm::utohexstr(R.Address);
    Out.emplace_back(R.Address, R.Type, R.Target);
  }
  return Out;
}

uint32_t wordAt(const vita::Module &M, uint32_t Address) {
  for (const vita::Segment &S : M.File.Segments)
    if (S.isLoaded() && Address >= S.Address &&
        Address - S.Address + 4 <= S.Data.size())
      return llvm::support::endian::read32le(S.Data.data() + Address -
                                             S.Address);
  ADD_FAILURE() << "nothing at " << llvm::utohexstr(Address);
  return 0;
}

/// \p M as a linker lays it out for addresses that are \p Down lower.
TestModule lowered(TestModule M, uint32_t Down) {
  const auto Each = [&](std::vector<TestLibrary> &Libraries) {
    for (TestLibrary &L : Libraries)
      for (auto *Kind : {&L.Functions, &L.Variables, &L.ThreadLocals})
        for (TestSymbol &S : *Kind) {
          if (S.Address)
            S.Address -= Down;
          for (TestUse &U : S.Uses)
            U.Address -= Down;
        }
  };
  for (TestSegment &S : M.Segments)
    S.Address -= Down;
  for (TestRelocation &R : M.Relocations) {
    R.Address -= Down;
    R.Target -= Down;
  }
  Each(M.Exports);
  Each(M.Imports);
  *M.Start -= Down;
  *M.Stop -= Down;
  M.IndexBegin -= Down;
  M.IndexEnd -= Down;
  return M;
}

TEST(VitaModule, ReadsWhatTheModuleSays) {
  const TestModule Test = program();
  const Bytes File = Test.file();
  const vita::Module M = read(File);
  EXPECT_FALSE(M.File.Signed);
  EXPECT_EQ(M.File.Type, vita::RelocatableModule);
  EXPECT_TRUE(M.isWhereStated());
  ASSERT_EQ(M.File.Segments.size(), 3u);
  EXPECT_TRUE(M.File.Segments[0].isExecutable());
  EXPECT_FALSE(M.File.Segments[0].isWritable());
  EXPECT_TRUE(M.File.Segments[1].isWritable());
  EXPECT_FALSE(M.File.Segments[2].isLoaded());

  EXPECT_EQ(M.Info.Name, "sample");
  EXPECT_EQ(M.Info.MajorVersion, 1);
  EXPECT_EQ(M.Info.MinorVersion, 2);
  EXPECT_EQ(M.Info.Fingerprint, 0x0BADF00Du);
  EXPECT_EQ(M.Info.Start, kText | kThumb);
  EXPECT_EQ(M.Info.Stop, kStop | kThumb);
  EXPECT_EQ(M.Info.UnwindIndex.Begin, kIndex);
  EXPECT_EQ(M.Info.UnwindIndex.End, kIndexEnd);

  ASSERT_EQ(M.Exports.size(), 2u);
  EXPECT_EQ(M.Exports[0].Name, "");
  EXPECT_EQ(M.Exports[0].Attributes, 0x8000);
  ASSERT_EQ(M.Exports[0].Symbols.size(), 3u);
  EXPECT_EQ(M.Exports[0].Symbols[1].NID, kModuleStop);
  EXPECT_EQ(M.Exports[0].Symbols[1].Address, kStop | kThumb);
  EXPECT_EQ(M.Exports[0].Symbols[2].Kind, vita::SymbolKind::Variable);
  EXPECT_EQ(M.Exports[0].Symbols[2].Address, Test.recordAt());
  EXPECT_EQ(M.Exports[1].Name, "sample");
  EXPECT_EQ(M.Exports[1].NID, 0x1234ABCDu);
  ASSERT_EQ(M.Exports[1].Symbols.size(), 2u);
  EXPECT_EQ(M.Exports[1].Symbols[0].Address, kScale);
  EXPECT_EQ(M.Exports[1].Symbols[1].Address, kTotal);

  ASSERT_EQ(M.Imports.size(), 1u);
  EXPECT_EQ(M.Imports[0].Name, "SceLibKernel");
  EXPECT_EQ(M.Imports[0].NID, 0xCAE9ACE6u);
  ASSERT_EQ(M.Imports[0].Symbols.size(), 3u);
  EXPECT_EQ(M.Imports[0].Symbols[0].Address, kPrint);
  EXPECT_EQ(M.Imports[0].Symbols[1].Address, kReport);
  const vita::LibrarySymbol &Factor = M.Imports[0].Symbols[2];
  EXPECT_EQ(Factor.Kind, vita::SymbolKind::Variable);
  EXPECT_EQ(Factor.NID, 0x4458BCF3u);
  EXPECT_EQ(Factor.Address, 0u);
  ASSERT_EQ(Factor.Uses.size(), 2u);
  EXPECT_EQ(Factor.Uses[0].Address, kScale);
  EXPECT_EQ(Factor.Uses[0].Type, R_ARM_MOVW_ABS_NC);
  EXPECT_EQ(Factor.Uses[1].Address, kScale + 4);
  EXPECT_EQ(Factor.Uses[1].Type, R_ARM_MOVT_ABS);

  // The program's relocations are the first, and give what the linker did.
  const std::vector<Stored> Places = storedBy(M);
  ASSERT_GT(Places.size(), Test.Relocations.size());
  for (size_t I = 0; I < Test.Relocations.size(); ++I) {
    const TestRelocation &R = Test.Relocations[I];
    EXPECT_EQ(Places[I], Stored(R.Address, R.Type, R.Target)) << I;
  }
  EXPECT_EQ(M.ChangedPlaces, 0u);

  // The records take what is behind the program, and nothing of it.
  ASSERT_FALSE(M.Records.empty());
  EXPECT_EQ(M.Records.front().Begin, kIndexEnd);
  EXPECT_EQ(M.Records.back().End, kText + M.File.Segments[0].MemorySize);

  // The system writes over relocated words, over the stubs and where the
  // module uses the variable.
  const auto Fields = vita::relocatedFieldsInFile(M);
  const auto Replaces = [&](uint32_t Address, uint64_t Size) {
    const uint64_t At = Address < kData
                            ? M.File.Segments[0].FileOffset + Address - kText
                            : M.File.Segments[1].FileOffset + Address - kData;
    return llvm::is_contained(Fields, std::pair(At, Size));
  };
  EXPECT_TRUE(llvm::is_sorted(Fields));
  EXPECT_TRUE(Replaces(kText + 4, 4));
  for (const uint32_t At : {0, 4, 8})
    EXPECT_TRUE(Replaces(kPrint + At, 4));
  EXPECT_FALSE(Replaces(kPrint + 12, 4));
  EXPECT_TRUE(Replaces(kScale, 4));
  EXPECT_TRUE(Replaces(kData, 4));
  EXPECT_FALSE(Replaces(kTotal, 4));
}

TEST(VitaModule, KnowsAModuleByItsHeaderAlone) {
  const Bytes File = program().file();
  const Bytes Header(File.begin(), File.begin() + sizeof(Elf32_Ehdr));
  EXPECT_TRUE(vita::hasVitaHeader(Header));
  EXPECT_FALSE(vita::hasVitaHeader({}));
  EXPECT_FALSE(vita::hasVitaHeader(
      llvm::ArrayRef<uint8_t>(Header).take_front(sizeof(Elf32_Ehdr) - 1)));
  const auto With = [&](size_t At, uint16_t Value) {
    Bytes B = Header;
    put16(B, At, Value);
    return vita::hasVitaHeader(B);
  };
  constexpr size_t kType = 16, kMachine = 18;
  for (const uint16_t Type : {0xFE00, 0xFE04, 0xFE0C, 0xFE18, 0xFFA5})
    EXPECT_TRUE(With(kType, Type)) << Type;
  // Ordinary ARM files, and files of other systems.
  for (const uint16_t Type : {0, 1, 2, 3, 0xFE01, 0xFE02, 0xFE10})
    EXPECT_FALSE(With(kType, Type)) << Type;
  EXPECT_FALSE(With(kMachine, EM_PPC));
  Bytes Other = Header;
  Other[EI_CLASS] = ELFCLASS64;
  EXPECT_FALSE(vita::hasVitaHeader(Other));
  Other = Header;
  Other[EI_DATA] = ELFDATA2MSB;
  EXPECT_FALSE(vita::hasVitaHeader(Other));

  const Bytes Signed = program().signedFile();
  EXPECT_TRUE(vita::hasVitaHeader(Signed));
  // The other kinds of a signed file, and the PlayStation 3's.
  Bytes Package = Signed;
  put16(Package, 10, 3);
  EXPECT_FALSE(vita::hasVitaHeader(Package));
  Bytes Big = Signed;
  std::reverse(Big.begin() + 4, Big.begin() + 8);
  EXPECT_FALSE(vita::hasVitaHeader(Big));
}

TEST(VitaModule, ReadsEveryVersionOfTheRecords) {
  for (const uint8_t Version : {0, 1, 2, 3, 6})
    for (const uint8_t ExportBytes : {0x1C, 0x20})
      for (const uint8_t ImportBytes : {0x24, 0x2C, 0x34}) {
        SCOPED_TRACE(std::to_string(Version) + ", " +
                     std::to_string(ExportBytes) + ", " +
                     std::to_string(ImportBytes));
        TestModule Test = program();
        Test.Version = Version;
        Test.ExportBytes = ExportBytes;
        Test.ImportBytes = ImportBytes;
        Test.ThreadImage = kTotal;
        Test.ThreadImageBytes = 4;
        Test.ThreadBytes = 12;
        const vita::Module M = read(Test.file());
        EXPECT_EQ(M.Info.Format, Version);
        // Without a field for it, what the module exports says it.
        EXPECT_EQ(M.Info.Start, kText | kThumb);
        EXPECT_EQ(M.Info.Stop.has_value(), Version != 0);
        EXPECT_EQ(M.Info.UnwindIndex.Begin, Version >= 2 ? kIndex : 0);
        EXPECT_EQ(M.Info.ThreadLocalSize, Version >= 3 ? 12u : 0u);
        EXPECT_EQ(M.Info.ThreadLocalImage.Begin, Version >= 3 ? kTotal : 0);
        ASSERT_EQ(M.Exports.size(), 2u);
        EXPECT_EQ(M.Exports[1].Name, "sample");
        EXPECT_EQ(M.Exports[1].NID.has_value(), ExportBytes == 0x20);
        ASSERT_EQ(M.Exports[1].Symbols.size(), 2u);
        EXPECT_EQ(M.Exports[1].Symbols[1].NID, 0xB6u);
        ASSERT_EQ(M.Imports.size(), 1u);
        EXPECT_EQ(M.Imports[0].Name, "SceLibKernel");
        EXPECT_EQ(M.Imports[0].NID.has_value(), ImportBytes != 0x2C);
        ASSERT_EQ(M.Imports[0].Symbols.size(), 3u);
        EXPECT_EQ(M.Imports[0].Symbols[1].Address, kReport);
        EXPECT_EQ(M.Imports[0].Symbols[2].Uses.size(), 2u);
      }
}

TEST(VitaModule, ReadsWhereItUsesAnImport) {
  TestModule Test = program();
  std::vector<TestSymbol> &Functions = Test.Imports[0].Functions;
  // A function's own uses have their list behind its stub.
  Functions[1].Uses = {{kData + 8, R_ARM_ABS32, -4}};
  Test.Imports[0].Variables[0].Uses.push_back(
      {kData + 12, R_ARM_ABS32, 0x12345, /*Form=*/2});
  const vita::Module M = read(Test.file());
  ASSERT_EQ(M.Imports[0].Symbols.size(), 3u);
  EXPECT_TRUE(M.Imports[0].Symbols[0].Uses.empty());
  ASSERT_EQ(M.Imports[0].Symbols[1].Uses.size(), 1u);
  EXPECT_EQ(M.Imports[0].Symbols[1].Uses[0].Address, kData + 8);
  EXPECT_EQ(M.Imports[0].Symbols[1].Uses[0].Addend, -4);
  ASSERT_EQ(M.Imports[0].Symbols[2].Uses.size(), 3u);
  EXPECT_EQ(M.Imports[0].Symbols[2].Uses[2].Address, kData + 12);
  EXPECT_EQ(M.Imports[0].Symbols[2].Uses[2].Addend, 0x12345);
}

TEST(VitaModule, ReadsEveryFormOfRelocations) {
  TestModule Test = program();
  Bytes &Data = Test.Segments[1].Data;
  Data.resize(0x1200);
  const auto Place = [&](uint32_t Offset, uint32_t Value) {
    put32(Data, Offset, Value);
    return kData + Offset;
  };
  constexpr uint32_t kLow = 0xE3000000, kHigh = 0xE3400000,
                     kThumbLow = 0x0000F240, kThumbHigh = 0x0000F2C0;
  std::vector<Stored> Expected;
  const auto Halves = [&](uint32_t Low, uint32_t High, uint32_t Target) {
    Expected.emplace_back(Place(Low, kLow), R_ARM_MOVW_ABS_NC, Target);
    Expected.emplace_back(Place(High, kHigh), R_ARM_MOVT_ABS, Target);
  };
  // A place that states its segment, and one so far behind it.
  Expected.emplace_back(Place(0x1104, 0), R_ARM_ABS32, kMessage);
  Expected.emplace_back(Place(0x1114, 0), R_ARM_ABS32, kTotal);
  // A pair of instructions, two more of the same address, and one of
  // another in Thumb code.
  Halves(0x1120, 0x1124, kTotal);
  Halves(0x1130, 0x1138, kTotal);
  Halves(0x1140, 0x1144, kTotal);
  Halves(0x1150, 0x1154, kTotal);
  Expected.emplace_back(Place(0x1160, kThumbLow), R_ARM_THM_MOVW_ABS_NC,
                        kMessage);
  Expected.emplace_back(Place(0x1164, kThumbHigh), R_ARM_THM_MOVT_ABS,
                        kMessage);
  // Words that hold their address already, at steps of one size.
  for (const uint32_t Offset :
       {0x1170, 0x1174, 0x117C, 0x1180, 0x118C, 0x1190, 0x1194}) {
    const uint32_t Target = Offset % 8 ? kNames : kTotal;
    Expected.emplace_back(Place(Offset, Target), R_ARM_ABS32, Target);
  }
  const size_t Before = read(Test.file()).Relocations.size();
  Test.StoredRelocations = words({
      0x10410201,
      0x00011001, // 1: data + 0x1104, text + 0x44
      0x00100212,
      0x00000008, // 2: 0x10 on, data + 8
      0x20001813,
      0x00000008, // 3: 0x0C on, and 4 behind it
      0x40000104, // 4: 0x10 on, and 8 behind it
      0x20408105, // 5: 0x08 on, and 4 behind it; twice
      0x20002103,
      0x00000044, // 3: 0x10 on, and 4 behind it, in Thumb code
      0x00000106, // 6: 0x10 on
      0x00001017, // 7: a word on, then two
      0x00000318, // 8: a word on, then three
      0x00000059, // 9: a word on, twice
  });
  const vita::Module M = read(Test.file());
  EXPECT_EQ(storedBy(M, Before), Expected);
  EXPECT_EQ(wordAt(M, kData + 0x1104), kMessage);
  EXPECT_EQ(wordAt(M, kData + 0x1114), kTotal);
  EXPECT_EQ(wordAt(M, kData + 0x1138), 0xE3480101u);
  EXPECT_EQ(wordAt(M, kData + 0x1164), 0x1000F2C8u);
  EXPECT_EQ(wordAt(M, kData + 0x1194), kNames);

  // An entry that counts from another cannot be the first, and a pair that
  // is repeated has to be there.
  const auto Refused = [&](std::initializer_list<uint32_t> Entries) {
    Test.StoredRelocations = words(Entries);
    return failureOf(Test.file());
  };
  EXPECT_NE(Refused({0x40000104}).find("repeat a pair that is none"),
            std::string::npos);
  EXPECT_NE(Refused({0x0000000A}).find("unknown format 10"), std::string::npos);
  EXPECT_NE(Refused({0x10410201}).find("end within an entry"),
            std::string::npos);
  EXPECT_NE(
      Refused({0x10410201, 0x00011001, 0x00000006}).find("name a place twice"),
      std::string::npos);
  EXPECT_NE(Refused({0x10440201, 0x00011001}).find("are for segment 4"),
            std::string::npos);
  EXPECT_NE(Refused({0xFFF10201, 0x000113FF}).find("is outside segment 1"),
            std::string::npos);
}

TEST(VitaModule, StoresWhatEachKindOfRelocationAsksFor) {
  constexpr uint32_t At = 0x81000100, Near = 0x81000200, Far = 0x91234567;
  const auto Stored = [](uint8_t Type, uint32_t Held, uint32_t Target,
                         uint32_t Address = At) {
    return vita::relocate(Type, Held, Target, Address);
  };
  EXPECT_EQ(Stored(R_ARM_ABS32, 7, Far), Far);
  EXPECT_EQ(Stored(R_ARM_TARGET1, 7, Far), Far);
  EXPECT_EQ(Stored(R_ARM_REL32, 7, Near), 0x100u);
  EXPECT_EQ(Stored(R_ARM_TARGET2, 7, At - 4), 0xFFFFFFFCu);
  // The highest bit belongs to what holds the distance.
  EXPECT_EQ(Stored(R_ARM_PREL31, 0x80000000, At - 4), 0xFFFFFFFCu);
  EXPECT_EQ(Stored(R_ARM_PREL31, 0, At - 4), 0x7FFFFFFCu);
  // bl, blx and b, in ARM code: a jump in words, and to Thumb code between,
  // whose address has its lowest bit set.
  EXPECT_EQ(Stored(R_ARM_CALL, 0xEB000000, Near), 0xEB000040u);
  EXPECT_EQ(Stored(R_ARM_CALL, 0xFA000000, Near + 2), 0xFB000040u);
  EXPECT_EQ(Stored(R_ARM_CALL, 0xFA000000, Near | kThumb), 0xFA000040u);
  EXPECT_FALSE(Stored(R_ARM_CALL, 0xEB000000, Near | kThumb));
  EXPECT_EQ(Stored(R_ARM_JUMP24, 0x1A000000, At - 8), 0x1AFFFFFEu);
  EXPECT_FALSE(Stored(R_ARM_CALL, 0xEB000000, Near + 2));
  EXPECT_FALSE(Stored(R_ARM_CALL, 0xEB000000, Far));
  EXPECT_FALSE(Stored(R_ARM_CALL, 0xE3A00000, Near));
  // movw and movt.
  EXPECT_EQ(Stored(R_ARM_MOVW_ABS_NC, 0xE3002000, Far), 0xE3042567u);
  EXPECT_EQ(Stored(R_ARM_MOVT_ABS, 0xE3402000, Far), 0xE3492123u);
  EXPECT_FALSE(Stored(R_ARM_MOVT_ABS, 0xE3002000, Far));
  EXPECT_EQ(Stored(R_ARM_THM_MOVW_ABS_NC, 0x0300F240, Far), 0x5367F244u);
  EXPECT_EQ(Stored(R_ARM_THM_MOVT_ABS, 0x0300F2C0, Far), 0x1323F2C9u);
  EXPECT_FALSE(Stored(R_ARM_THM_MOVW_ABS_NC, 0xBF00BF00, Far));
  // bl, blx and b.w in Thumb code: the first and the last stay there.
  EXPECT_EQ(Stored(R_ARM_THM_CALL, 0xF800F000, Near), 0xF880F000u);
  EXPECT_EQ(Stored(R_ARM_THM_CALL, 0xF800F000, Near | kThumb), 0xF880F000u);
  EXPECT_EQ(Stored(R_ARM_THM_CALL, 0xF800F000, At - 4), 0xFFFEF7FFu);
  EXPECT_EQ(Stored(R_ARM_THM_CALL, 0xE800F000, Near + 2), 0xE880F000u);
  EXPECT_FALSE(Stored(R_ARM_THM_CALL, 0xE800F000, Near | kThumb));
  EXPECT_EQ(Stored(R_ARM_THM_CALL, 0xB800F000, Near | kThumb), 0xB880F000u);
  EXPECT_FALSE(Stored(R_ARM_THM_CALL, 0xF800F000, Far));
  EXPECT_FALSE(Stored(R_ARM_THM_CALL, 0x47704770, Near));
  // The system has no other.
  for (const unsigned Type : {R_ARM_ABS16, R_ARM_GOT_BREL, R_ARM_THM_JUMP24})
    EXPECT_FALSE(Stored(static_cast<uint8_t>(Type), 0xF800F000, Near)) << Type;
}

TEST(VitaModule, ARelocationItCannotApplyLeavesTheWord) {
  TestModule Test = program();
  // A branch where the instruction is none.
  Test.Relocations.push_back({kText + 0x1A, R_ARM_CALL, kText});
  // Two that ask for nothing, and what the system has no relocation for: it
  // passes over an entry the public tools write for each short branch, with
  // nothing else in it.
  Test.Relocations.push_back({kText + 0x1A, R_ARM_NONE, kText});
  Test.Relocations.push_back({kText + 0x40, R_ARM_V4BX, kText});
  Test.Relocations.push_back({kText, R_ARM_THM_JUMP11, kText});
  Test.Relocations.push_back({kText, R_ARM_THM_JUMP11, kText});
  Test.Relocations.push_back({kTotal, R_ARM_TLS_LE32, kText});
  const vita::Module M = read(Test.file());
  std::vector<uint32_t> Left;
  for (const vita::Relocation &R : M.Relocations)
    if (!R.IsApplied)
      Left.push_back(R.Address);
  EXPECT_EQ(Left, std::vector<uint32_t>{kText + 0x1A});
  EXPECT_EQ(M.UnknownTypes, (std::map<uint8_t, size_t>{{R_ARM_THM_JUMP11, 2},
                                                       {R_ARM_TLS_LE32, 1}}));
  EXPECT_EQ(wordAt(M, kTotal), 5u);
}

TEST(VitaModule, MovesAModuleThatStatesNoAddresses) {
  // The same module, linked for address zero and up: the system finds room
  // for it, and the public tools' choice of where is the reader's.
  const vita::Module There = read(program().file());
  const vita::Module Moved = read(lowered(program(), kText).file());
  EXPECT_FALSE(Moved.isWhereStated());
  EXPECT_GT(Moved.ChangedPlaces, 0u);
  EXPECT_EQ(Moved.Info.Start, There.Info.Start);
  EXPECT_EQ(Moved.Imports[0].Symbols[0].Address, kPrint);
  EXPECT_EQ(Moved.Imports[0].Symbols[2].Uses[1].Address, kScale + 4);
  EXPECT_EQ(storedBy(Moved), storedBy(There));
  for (size_t I = 0; I < 2; ++I) {
    EXPECT_EQ(Moved.File.Segments[I].Address, There.File.Segments[I].Address);
    EXPECT_EQ(Moved.File.Segments[I].Data, There.File.Segments[I].Data) << I;
  }

  // A program for fixed addresses is never moved, and can do without
  // relocations.
  TestModule Fixed = program();
  Fixed.Type = 0xFE00;
  EXPECT_EQ(read(Fixed.file()).Info.Name, "sample");
  Fixed = lowered(program(), kText);
  Fixed.Type = 0xFE00;
  EXPECT_NE(failureOf(Fixed.file())
                .find("its segments cannot be at the addresses it states"),
            std::string::npos);
}

TEST(VitaModule, ReadsASignedFileAsWhatItHolds) {
  const TestModule Test = program();
  const vita::Module Plain = read(Test.file());
  for (const bool IsCompressed : {false, true}) {
    SCOPED_TRACE(IsCompressed ? "compressed" : "stored");
    const Bytes File = Test.signedFile(IsCompressed);
    const vita::Module M = read(File);
    ASSERT_TRUE(M.File.Signed);
    EXPECT_EQ(M.File.Signed->Authority, 0x2F00000000000001u);
    EXPECT_EQ(M.File.Signed->ProgramType, 8u);
    EXPECT_EQ(M.File.Signed->ProgramVersion, 0x0001000000000000u);
    EXPECT_EQ(storedBy(M), storedBy(Plain));
    for (size_t I = 0; I < 2; ++I) {
      EXPECT_EQ(M.File.Segments[I].IsCompressed, IsCompressed);
      EXPECT_EQ(M.File.Segments[I].Data, Plain.File.Segments[I].Data);
      llvm::Expected<std::vector<uint8_t>> Expanded =
          vita::readVitaSegment(File, M.File, I);
      ASSERT_TRUE(static_cast<bool>(Expanded))
          << llvm::toString(Expanded.takeError());
      EXPECT_EQ(Expanded->size(), M.File.Segments[I].InitialSize);
    }
    // No byte of the file is one of a compressed segment.
    EXPECT_EQ(vita::relocatedFieldsInFile(M).empty(), IsCompressed);
  }
}

TEST(VitaModule, RefusesAStreamThatIsNotTheSizeItStates) {
  const Bytes File = program().signedFile(/*IsCompressed=*/true);
  // The size of the first segment, as its program header has it.
  constexpr size_t kInitialSize = 0xE0 + 16, kMemorySize = 0xE0 + 20;
  const uint32_t Size =
      llvm::support::endian::read32le(File.data() + kInitialSize);
  for (const uint32_t Other : {Size - 1, Size + 1}) {
    Bytes Wrong = File;
    put32(Wrong, kInitialSize, Other);
    put32(Wrong, kMemorySize, Size + 1);
    EXPECT_NE(failureOf(Wrong).find("segment 0 does not expand to its"),
              std::string::npos);
  }
  // A byte of the first block: the checksum behind it is of the others.
  Bytes Damaged = File;
  Damaged[0x1000 + 40] ^= 1;
  EXPECT_NE(failureOf(Damaged).find("segment 0 does not expand to its"),
            std::string::npos);
}

TEST(VitaModule, TakesNoMoreMemoryThanTheConsoleHas) {
  Bytes File = program().file();
  put32(File, segmentFieldAt(1, 5), 0x7FFF0000);
  EXPECT_NE(failureOf(File).find("more than the console has"),
            std::string::npos);
  // Nor does a stream that would expand to more.
  File = program().signedFile(/*IsCompressed=*/true);
  put32(File, 0xE0 + 2 * sizeof(Elf32_Phdr) + 16, 0xF0000000);
  EXPECT_NE(failureOf(File).find("bytes a module may hold"), std::string::npos);
}

TEST(VitaModule, SaysWhyItCannotReadOne) {
  const auto Why = [](const Bytes &File) {
    llvm::Expected<vita::Headers> Read = vita::readVitaHeaders(File);
    if (!Read)
      return llvm::toString(Read.takeError());
    const std::optional<std::string> Reason = vita::unreadableReason(*Read);
    // A read of the whole module says the same.
    EXPECT_EQ(failureOf(File),
              Reason ? "PlayStation Vita module: " + *Reason : std::string());
    return Reason.value_or("");
  };
  EXPECT_EQ(Why(program().file()), "");
  EXPECT_NE(Why(program().signedFile(false, /*IsEncrypted=*/true))
                .find("is encrypted, and only the console has the key"),
            std::string::npos);
  TestModule Other = program();
  Other.Machine = 0xF00D;
  EXPECT_NE(Why(Other.file()).find("security processor"), std::string::npos);
  Other = program();
  Other.Type = 0xFE0C;
  EXPECT_NE(Why(Other.file()).find("no program and no library"),
            std::string::npos);
  Other.Type = 0xFFA5;
  EXPECT_NE(Why(Other.file()).find("the console's first tools"),
            std::string::npos);
}

TEST(VitaModule, RefusesWhatDoesNotFitTogether) {
  const Bytes File = program().file();
  const auto Refuses = [](const Bytes &Bad, llvm::StringRef Why) {
    const std::string Said = failureOf(Bad);
    EXPECT_NE(llvm::StringRef(Said).find(Why), llvm::StringRef::npos)
        << (Said.empty() ? "read" : Said);
  };
  const auto With = [&](size_t At, uint32_t Value) {
    Bytes B = File;
    put32(B, At, Value);
    return B;
  };
  const uint32_t Record = program().recordAt();
  const size_t RecordAt = 0x1000 + Record - kText;
  // The headers.
  Refuses(With(segmentFieldAt(0, 5), 4), "segment 0 has more bytes than");
  Refuses(With(segmentFieldAt(1, 1), 0x7FFFFFF0), "segment 1 runs past");
  Refuses(With(segmentFieldAt(0, 0), PT_NOTE), "the relocations in segment 2");
  Bytes Short(File.begin(), File.begin() + 0x60);
  Refuses(Short, "segments are not in the file");
  // The record on the module.
  Refuses(With(24, 0x7FFFFFFF), "no place of the record on it");
  Refuses(With(24, 0), "is of no known version");
  Refuses(With(RecordAt + 0x24, 0x3FFFFFFC), "its exports would be from");
  Refuses(With(RecordAt + 0x44, 0x3FFFFFFC),
          "would start or stop where it has no code");
  Refuses(With(RecordAt + 0x3C, 0x100), "its thread-local variables");
  // Those on the libraries.
  Refuses(With(RecordAt + 0x5C, 0x21), "a library to export is of no known");
  EXPECT_NE(failureWith([](TestModule &M) {
              M.Imports[0].Functions[0].Address = kData + 0x1000;
            }).find("the stub of function 0xFA26BC62 of SceLibKernel would be"),
            std::string::npos);
  EXPECT_NE(failureWith([](TestModule &M) {
              M.Imports[0].Variables[0].Uses[0].Form = 3;
            }).find("has an entry of no known form"),
            std::string::npos);
  EXPECT_NE(failureWith([](TestModule &M) {
              M.Imports[0].Variables[0].Uses[0].Address = 0x1000;
            }).find("which the module does not have"),
            std::string::npos);
}

TEST(VitaNames, FindsASymbolByItsLibraryAndNumber) {
  const auto Name = [](llvm::StringRef Library, std::optional<uint32_t> NID,
                       uint32_t Symbol,
                       vita::SymbolKind Kind = vita::SymbolKind::Function) {
    vita::Library Of;
    Of.Name = Library.str();
    Of.NID = NID;
    return vita::publishedName(Of, {Symbol, Kind, 0, {}});
  };
  constexpr auto Variable = vita::SymbolKind::Variable;
  EXPECT_EQ(Name("SceLibKernel", 0xCAE9ACE6, 0xFA26BC62), "sceClibPrintf");
  EXPECT_EQ(Name("SceLibKernel", 0xCAE9ACE6, 0x4458BCF3, Variable),
            "SceKernelStackChkGuard");
  // A function and a variable are different, and so are two libraries.
  EXPECT_EQ(Name("SceLibKernel", 0xCAE9ACE6, 0x4458BCF3), "");
  EXPECT_EQ(Name("SceLibc", 0xBE43BB07, 0xFA26BC62), "");
  EXPECT_EQ(Name("SceLibc", 0xBE43BB07, 0x7205BFDB), "memcpy");
  // Without a number, or with one of another version of the system, the
  // library's name tells which it is.
  EXPECT_EQ(Name("SceLibKernel", std::nullopt, 0xFA26BC62), "sceClibPrintf");
  EXPECT_EQ(Name("SceLibKernel", 0x00000001, 0xFA26BC62), "sceClibPrintf");
  EXPECT_EQ(Name("SceOther", 0x00000001, 0xFA26BC62), "");
  // The numbers of the system's own exports have names of their own.
  EXPECT_EQ(Name("", std::nullopt, kModuleStart), "module_start");
  EXPECT_EQ(Name("", std::nullopt, kModuleInformation, Variable),
            "module_info");
  EXPECT_EQ(Name("", std::nullopt, kModuleInformation), "");
  // Two published names of one number are none.
  EXPECT_EQ(Name("SceLsdb", 0x6BC25E17, 0x1F569CFC), "");
  vita::Library Of;
  Of.Name = "SceLibKernel";
  EXPECT_EQ(vita::symbolName(Of, {0xABBA, vita::SymbolKind::Function, 0, {}}),
            "SceLibKernel_0000ABBA");
}

} // namespace
