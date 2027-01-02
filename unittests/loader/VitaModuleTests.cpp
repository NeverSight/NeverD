//===- VitaModuleTests.cpp - Reading PlayStation Vita modules -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading PlayStation Vita modules the tests lay out: what a module says in
/// each version of its records, each form its relocations are stored in,
/// modules that are signed, compressed, encrypted or damaged, the names of
/// the system's libraries, where the loader puts what the module imports,
/// which code it finds, and how identify, a load and the fast route read one.
//===----------------------------------------------------------------------===//

#include "VitaModuleFixture.h"
#include "gtest/gtest.h"

#include "neverd/fast/FastDecompile.h"
#include "neverd/loader/CodePointerSources.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/Vita/VitaLoader.h"
#include "neverd/loader/Vita/VitaModule.h"
#include "neverd/loader/Vita/VitaNames.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <tuple>
#include <utility>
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
  static constexpr uint32_t At = 0x81000100;
  constexpr uint32_t Near = 0x81000200, Far = 0x91234567;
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

/// Load \p File as the loader of modules does.
llvm::Expected<BinaryImage> load(const Bytes &File) {
  return VitaLoader().loadBuffer(
      {llvm::StringRef(reinterpret_cast<const char *>(File.data()),
                       File.size()),
       "eboot.bin"});
}

BinaryImage loaded(const Bytes &File) {
  llvm::Expected<BinaryImage> Img = load(File);
  if (Img)
    return std::move(*Img);
  ADD_FAILURE() << llvm::toString(Img.takeError());
  return {};
}

TEST(VitaModule, ReadsOrRefusesWhateverBytesItGets) {
  // A module changed at random places: whatever the reader makes of it, it
  // says so.
  TestModule Packed = program();
  Packed.Segments[1].Data.resize(0x200);
  Packed.StoredRelocations =
      words({0x10010201, 0x00011000, 0x00100212, 0x00000008, 0x00000106});
  put32(Packed.Segments[1].Data, 0x120, kNames);
  const Bytes Seeds[] = {Packed.file(), Packed.signedFile(),
                         Packed.signedFile(/*IsCompressed=*/true)};
  constexpr uint32_t Telling[] = {
      0,          1,          2,          3,          4,          12,
      16,         0x1C,       0x20,       0x24,       0x2C,       0x34,
      0x40,       0xFF,       0x100,      0xFFFF,     0x10000,    0x3FFFFFFF,
      0x40000000, 0x60000000, 0x7FFFFFFF, 0x80000000, 0x81000000, 0x81010000,
      0xFFFFFFFC, 0xFFFFFFFE, 0xFFFFFFFF};
  std::mt19937 Random(20261227);
  const auto Below = [&](size_t Bound) { return Random() % Bound; };
  size_t Read = 0, Refused = 0;
  for (unsigned Round = 0; Round < 6000; ++Round) {
    Bytes File = Seeds[Round % std::size(Seeds)];
    for (size_t Changes = 1 + Below(3); Changes; --Changes) {
      // Half of the changes are to the headers, on which all else rests.
      const size_t At = Below(2) ? Below(0x180) : Below(File.size());
      switch (Below(4)) {
      case 0:
        File[At] = static_cast<uint8_t>(Random());
        break;
      case 1:
        File[At] ^= static_cast<uint8_t>(1u << Below(8));
        break;
      case 2:
        put32(File, (At & ~size_t(3)) % (File.size() - 3),
              Telling[Below(std::size(Telling))]);
        break;
      default:
        put32(File, (At & ~size_t(3)) % (File.size() - 3),
              static_cast<uint32_t>(Below(File.size() + 8)));
        break;
      }
    }
    if (!Below(16))
      File.resize(Below(File.size()));
    llvm::Expected<vita::Module> M = vita::readVitaModule(File);
    if (!M) {
      EXPECT_FALSE(llvm::toString(M.takeError()).empty());
      ++Refused;
      continue;
    }
    // A segment without bytes may well take half a gibibyte: that is not
    // this test's to wait for.
    uint64_t InMemory = 0;
    for (const vita::Segment &S : M->File.Segments)
      InMemory += S.isLoaded() ? S.MemorySize : 0;
    if (InMemory > 0x1000000)
      continue;
    llvm::Expected<BinaryImage> Img = load(File);
    if (!Img) {
      EXPECT_FALSE(llvm::toString(Img.takeError()).empty());
      ++Refused;
      continue;
    }
    ++Read;
    for (const Segment &S : Img->Segments)
      ASSERT_EQ(S.Data.size(), S.Size);
  }
  // Both happen, or the changes are none to speak of.
  EXPECT_GT(Read, 1000u);
  EXPECT_GT(Refused, 1000u);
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

std::optional<InstructionMode> modeAt(const BinaryImage &Img, va_t Address) {
  const auto At = Img.ARMCodeModeEntries.find(Address);
  return At == Img.ARMCodeModeEntries.end() ? std::nullopt
                                            : std::optional(At->second);
}

/// The name and the address of each function that \p Img has a symbol for.
std::map<va_t, std::string> functionsOf(const BinaryImage &Img) {
  std::map<va_t, std::string> Out;
  for (const Symbol &S : Img.Symbols)
    if (S.IsFunc)
      Out.emplace(S.Addr, S.Name);
  return Out;
}

const Export *exportNamed(const BinaryImage &Img, llvm::StringRef Name) {
  for (const Export &E : Img.Exports)
    if (E.Name == Name)
      return &E;
  return nullptr;
}

/// Where \p Img has the symbol \p Name, or zero.
va_t placeOf(const BinaryImage &Img, llvm::StringRef Name) {
  for (const Symbol &S : Img.Symbols)
    if (S.Name == Name)
      return S.Addr;
  return 0;
}

uint32_t wordAt(const BinaryImage &Img, va_t Address) {
  const uint8_t *Bytes = Img.readVA(Address, 4);
  EXPECT_NE(Bytes, nullptr) << llvm::utohexstr(Address);
  return Bytes ? llvm::support::endian::read32le(Bytes) : 0;
}

void checkLoaded(const BinaryImage &Img) {
  EXPECT_EQ(Img.Format, BinaryFormat::Raw);
  EXPECT_EQ(Img.abiFormat(), BinaryFormat::ELF);
  EXPECT_EQ(Img.Arch, Arch::ARM);
  EXPECT_EQ(Img.Base, kText);
  EXPECT_EQ(Img.Entry, kText);
  EXPECT_EQ(Img.LoadDiagnostics.size(), 0u);
  // The stubs are the functions the module imports, and none of its own.
  ASSERT_EQ(Img.Imports.size(), 2u);
  EXPECT_EQ(Img.Imports[0].Module, "SceLibKernel");
  EXPECT_EQ(Img.Imports[0].Name, "sceClibPrintf");
  EXPECT_EQ(Img.Imports[1].Name, "SceLibKernel_0000ABBA");
  EXPECT_EQ(Img.findImportStubAt(kPrint), &Img.Imports[0]);
  EXPECT_EQ(Img.findImportStubAt(kReport), &Img.Imports[1]);
  const std::map<va_t, std::string> Functions = functionsOf(Img);
  EXPECT_EQ(Functions.count(kPrint), 0u);
  EXPECT_EQ(Functions.count(kReport), 0u);
  EXPECT_EQ(Functions.at(kText), "module_start");
  EXPECT_EQ(Functions.at(kStop), "module_stop");
  EXPECT_EQ(Functions.at(kScale), "sample_000000A5");
  // The records lie behind the code, in the segment that runs.
  EXPECT_TRUE(Img.isCodeAddress(kPrint));
  EXPECT_FALSE(Img.isCodeAddress(kIndex));
  EXPECT_FALSE(Img.isCodeAddress(program().recordAt()));
  // What it exports, and the mode of each function.
  ASSERT_NE(exportNamed(Img, "sample_000000B6"), nullptr);
  EXPECT_EQ(exportNamed(Img, "sample_000000B6")->Addr, kTotal);
  EXPECT_NE(exportNamed(Img, "module_info"), nullptr);
  EXPECT_EQ(modeAt(Img, kText), InstructionMode::Thumb);
  EXPECT_EQ(modeAt(Img, kStop), InstructionMode::Thumb);
  EXPECT_EQ(modeAt(Img, kNotify), InstructionMode::Thumb);
  EXPECT_EQ(modeAt(Img, kScale), InstructionMode::ARM);
  // The unwind index has every function, and the end of the code is none.
  EXPECT_NE(Img.ExceptionMetadata.findFunctionEntry(kNotify), nullptr);
  EXPECT_EQ(Img.ExceptionMetadata.findFunctionEntry(kMessage), nullptr);
  const ExceptionFunction *Scale =
      Img.ExceptionMetadata.findFunctionEntry(kScale);
  ASSERT_NE(Scale, nullptr);
  EXPECT_EQ(Scale->CodeRange.End, kMessage);
}

TEST(VitaLoader, NamesWhatTheModuleImportsAndExports) {
  checkLoaded(loaded(program().file()));
  checkLoaded(loaded(program().signedFile()));
  checkLoaded(loaded(program().signedFile(/*IsCompressed=*/true)));
  checkLoaded(loaded(lowered(program(), kText).file()));
}

/// The name, begin and end of a section.
using Part = std::tuple<std::string, va_t, va_t>;

/// The sections of the module itself. What it imports has places behind it.
std::vector<Part> partsOf(const BinaryImage &Img) {
  std::vector<Part> Out;
  for (const Section &S : Img.Sections)
    if (S.Name != "extern")
      Out.emplace_back(S.Name, S.VA, S.VA + S.Size);
  return Out;
}

// A module has no sections. A linker puts what runs first in the segment that
// runs, and the constants behind it: the strings, the index, and the module's
// records, with the stubs among them.
TEST(VitaLoader, TellsTheConstantsFromTheCode) {
  const std::pair<Bytes, bool> Files[] = {
      {program().file(), false},
      {program().signedFile(), false},
      {program().signedFile(/*IsCompressed=*/true), true}};
  for (const auto &[File, IsCompressed] : Files) {
    const BinaryImage Img = loaded(File);
    const Segment *Text = Img.getSegmentFor(kText);
    ASSERT_NE(Text, nullptr);
    EXPECT_EQ(partsOf(Img),
              (std::vector<Part>{{".text", kText, kMessage},
                                 {".rodata", kMessage, kPrint},
                                 {".text", kPrint, kIndex},
                                 {".rodata", kIndex, kText + Text->Size},
                                 {".data", kData, kData + 0x1C}}));
    EXPECT_FALSE(Img.isCodeAddress(kMessage));
    EXPECT_TRUE(relocatesItsAddresses(Img));
    for (const Section &S : Img.Sections) {
      if (S.Name == "extern")
        continue;
      // What is compressed has no place of its own in the file.
      ASSERT_EQ(S.FileOff == InvalidVA, IsCompressed) << S.Name;
      if (IsCompressed)
        continue;
      ASSERT_LE(S.FileOff + S.FileSz, File.size()) << S.Name;
      EXPECT_EQ(llvm::support::endian::read32le(File.data() + S.FileOff),
                wordAt(Img, S.VA))
          << S.Name;
    }
  }
}

TEST(VitaLoader, PlacesTheVariablesTheModuleImports) {
  const BinaryImage Img = loaded(program().file());
  const va_t Factor = placeOf(Img, "SceKernelStackChkGuard");
  // Behind the module, with the instructions that use it telling where.
  EXPECT_GE(Factor, kData + 12 + 0x10);
  const uint32_t Low = wordAt(Img, kScale), High = wordAt(Img, kScale + 4);
  const uint32_t Address = (Low & 0xFFF) | (Low >> 4 & 0xF000) |
                           (High & 0xFFF) << 16 | (High >> 4 & 0xF000) << 16;
  EXPECT_EQ(Address, Factor);
  EXPECT_EQ(Low & 0xFFF0F000, 0xE3001000u);

  // One of two libraries that name a variable alike says which it is of.
  TestModule Two = program();
  TestLibrary Other = Two.Imports[0];
  Other.Name = "SceLibKernel2";
  Other.Functions.clear();
  Other.Variables[0].Uses = {{kTotal, R_ARM_ABS32, 4}};
  Two.Imports.push_back(Other);
  const BinaryImage Both = loaded(Two.file());
  EXPECT_NE(placeOf(Both, "SceKernelStackChkGuard"), 0u);
  const va_t Second = placeOf(Both, "SceKernelStackChkGuard@SceLibKernel2");
  ASSERT_NE(Second, 0u);
  EXPECT_EQ(wordAt(Both, kTotal), Second + 4);
}

TEST(VitaLoader, AWordForAnImportHasItsAddress) {
  TestModule Test = program();
  Test.Imports[0].Functions[0].Uses = {{kTotal, R_ARM_ABS32, 0}};
  Test.Imports[0].ThreadLocals = {{0xC7, 0, {{kData + 12, R_ARM_ABS32, 0}}}};
  const BinaryImage Img = loaded(Test.file());
  EXPECT_EQ(wordAt(Img, kTotal), kPrint);
  // Only the system knows the place of another module's thread-local
  // variable: the word stays as it is, and the image says so.
  EXPECT_EQ(wordAt(Img, kData + 12), 0u);
  ASSERT_EQ(Img.LoadDiagnostics.size(), 1u);
  EXPECT_EQ(Img.LoadDiagnostics[0].Code, "vita.relocation");
}

TEST(VitaLoader, APointerToAnOddByteIsNoFunction) {
  const BinaryImage Img = loaded(program().file());
  // The data holds an odd address of a string, and one of a function.
  EXPECT_EQ(wordAt(Img, kData + 4) & 1, 1u);
  EXPECT_FALSE(modeAt(Img, (kNames + 5) & ~1u));
  // Without the unwind index the string would be Thumb code that runs on
  // into the stub behind it, which is ARM code. That is no reason to doubt
  // the other address.
  TestModule Bare = program();
  Bare.IndexBegin = Bare.IndexEnd = 0;
  const BinaryImage Without = loaded(Bare.file());
  EXPECT_FALSE(modeAt(Without, (kNames + 5) & ~1u));
  EXPECT_EQ(functionsOf(Without).count((kNames + 5) & ~1u), 0u);
  EXPECT_EQ(modeAt(Without, kNotify), InstructionMode::Thumb);
  EXPECT_EQ(functionsOf(Without).count(kNotify), 1u);
  EXPECT_EQ(modeAt(Without, kScale), InstructionMode::ARM);
}

// A module without an unwind index, whose routines only relocations name:
//
//   start:     push {r4, lr}; bl chosen; movw r0, callback;
//              movt r0, callback; blx stub; pop {r4, pc}
//   chosen:    cmp r0, #2; bhi 9f; adr r3, table;
//              ldr.w pc, [r3, r0, lsl #2]; table: .word 1f, 2f, 3f;
//              1: movs r0, #10; bx lr; 2: movs r0, #20; bx lr;
//              3: movs r0, #30; bx lr; 9: movs r0, #0; bx lr
//   callback:  adds r0, #2; bx lr
//   unreached: push {r4, lr}; bl deep; cmp r0, #0; beq 1f;
//              pop.w {r4, lr}; b.w saver; 1: b.w inner
//   deep:      movs r0, #7; bx lr
//   handler:   adds r0, #1; bx lr
//   saver:     push {r4, lr}; bl deep;
//   inner:     adds r0, #3; pop {r4, pc}
//   text:      "one\0two\0"
//   stub:      the stub of an import, in ARM code
constexpr uint32_t kChosen = kText + 0x14, kDispatch = kText + 0x1C,
                   kTable = kText + 0x20, kCallback = kText + 0x3C,
                   kUnreached = kText + 0x40, kDeep = kText + 0x56,
                   kHandler = kText + 0x5A, kSaver = kText + 0x5E,
                   kInner = kText + 0x64, kWords = kText + 0x68,
                   kStub = kText + 0x70;

TestModule routines() {
  TestModule M;
  M.Segments = {
      {kText, PF_R | PF_X,
       words({0xF000B510, 0xF240F807, 0xF2C8003D, 0xF0001000, 0xBD10E830,
              0xD80F2802, 0x0304F20F, 0xF020F853, 0x8100002D, 0x81000031,
              0x81000035, 0x4770200A, 0x47702014, 0x4770201E, 0x47702000,
              0x47703002, 0xF000B510, 0x2800F808, 0xE8BDD003, 0xF0004010,
              0xF000B806, 0x2007B807, 0x30014770, 0xB5104770, 0xFFF9F7FF,
              0xBD103003, 0x00656E6F, 0x006F7774, 0xE3E00000, 0xE12FFF1E,
              0xE3E00000, 0x00000000})},
      {kData, PF_R | PF_W, words({kHandler | kThumb, kWords})}};
  M.Relocations = {
      {kText + 0x02, R_ARM_THM_CALL, kChosen - 4},
      {kText + 0x06, R_ARM_THM_MOVW_ABS_NC, kCallback | kThumb},
      {kText + 0x0A, R_ARM_THM_MOVT_ABS, kCallback | kThumb},
      {kText + 0x0E, R_ARM_THM_CALL, kStub - 2},
      {kTable, R_ARM_ABS32, (kTable + 0x0C) | kThumb},
      {kTable + 4, R_ARM_ABS32, (kTable + 0x10) | kThumb},
      {kTable + 8, R_ARM_ABS32, (kTable + 0x14) | kThumb},
      {kText + 0x42, R_ARM_THM_CALL, kDeep - 4},
      {kText + 0x4E, R_ARM_THM_CALL, kSaver - 4},
      {kText + 0x52, R_ARM_THM_CALL, kInner - 4},
      {kText + 0x60, R_ARM_THM_CALL, kDeep - 4},
      {kData, R_ARM_ABS32, kHandler | kThumb},
      {kData + 4, R_ARM_ABS32, kWords},
  };
  M.Exports = {{"",
                0,
                {{kModuleStart, kText | kThumb}},
                {{kModuleInformation}},
                {},
                0x8000}};
  M.Imports = {{"SceLibKernel", 0xCAE9ACE6, {{0xFA26BC62, kStub}}}};
  M.Start = kText | kThumb;
  return M;
}

std::vector<va_t> startsOf(const BinaryImage &Img) {
  std::vector<va_t> Out;
  for (const auto &[Start, Name] : functionsOf(Img))
    Out.push_back(Start);
  return Out;
}

TEST(VitaLoader, RelocationsNameTheRoutinesOfAModule) {
  const vita::Module Read = read(routines().file());
  EXPECT_EQ(Read.ChangedPlaces, 0u);
  const BinaryImage Img = loaded(routines().file());
  EXPECT_EQ(Img.LoadDiagnostics.size(), 0u);
  // A call leads to a routine, and so does a jump to code that saves the
  // return address. An address names one, but for those a jump reads from its
  // table. Nothing names the code that is never reached: only the calls in it
  // are known.
  const std::vector<va_t> Routines = {kText, kChosen,  kCallback,
                                      kDeep, kHandler, kSaver};
  EXPECT_EQ(startsOf(Img), Routines);
  for (const va_t Start : Routines)
    EXPECT_EQ(modeAt(Img, Start), InstructionMode::Thumb)
        << llvm::utohexstr(Start);
  EXPECT_EQ(modeAt(Img, kInner), InstructionMode::Thumb);
  EXPECT_FALSE(modeAt(Img, kUnreached));
  EXPECT_FALSE(modeAt(Img, kWords));
  ASSERT_EQ(Img.JumpDispatchTableSources.size(), 3u);
  for (const auto &[Slot, Jumps] : Img.JumpDispatchTableSources) {
    EXPECT_TRUE(Slot >= kTable && Slot < kTable + 12) << llvm::utohexstr(Slot);
    EXPECT_EQ(std::vector<va_t>(Jumps.begin(), Jumps.end()),
              std::vector<va_t>{kDispatch});
  }
}

TEST(VitaLoader, OnlyConstantsEndTheCode) {
  const BinaryImage Img = loaded(routines().file());
  const Segment *Text = Img.getSegmentFor(kText);
  ASSERT_NE(Text, nullptr);
  const va_t End = kText + Text->Size;
  const std::vector<Part> Expected = {{".text", kText, kWords},
                                      {".rodata", kWords, kStub},
                                      {".text", kStub, kStub + 0x10},
                                      {".rodata", kStub + 0x10, End},
                                      {".data", kData, kData + 8}};
  EXPECT_EQ(partsOf(Img), Expected);

  // Where a program jumps to its labels by a table of their addresses, these
  // are even in Thumb code too, and nothing else shows that there is code.
  TestModule Jumps = routines();
  add32(Jumps.Segments[1].Data, 0);
  for (const uint32_t Label : {kInner, kInner + 2}) {
    Jumps.Relocations.push_back(
        {kData + Jumps.Segments[1].size(), R_ARM_ABS32, Label});
    add32(Jumps.Segments[1].Data, Label);
  }
  std::vector<Part> Labelled = Expected;
  Labelled.back() = {".data", kData, kData + 20};
  EXPECT_EQ(partsOf(loaded(Jumps.file())), Labelled);

  // The start of a thread's variables is no code, wherever it stands.
  TestModule Threads = routines();
  Threads.ThreadImage = kTable;
  Threads.ThreadImageBytes = 12;
  Threads.ThreadBytes = 16;
  std::vector<Part> Split = Expected;
  Split.front() = {".text", kText, kTable};
  Split.insert(std::next(Split.begin()), {{".rodata", kTable, kTable + 12},
                                          {".text", kTable + 12, kWords}});
  EXPECT_EQ(partsOf(loaded(Threads.file())), Split);
}

TEST(VitaLoader, OneMisleadingAddressCostsNoRoutine) {
  // The last letters of the string would run on into the stub, which is ARM
  // code: they are none.
  const std::vector<va_t> Expected = startsOf(loaded(routines().file()));
  for (const uint32_t Odd : {kWords + 1, kWords + 5}) {
    TestModule Test = routines();
    add32(Test.Segments[1].Data, Odd);
    Test.Relocations.push_back({kData + 8, R_ARM_ABS32, Odd});
    const BinaryImage Img = loaded(Test.file());
    EXPECT_EQ(startsOf(Img), Expected) << Odd;
    EXPECT_FALSE(modeAt(Img, Odd - 1));
    EXPECT_EQ(modeAt(Img, kCallback), InstructionMode::Thumb);
  }
}

TEST(VitaLoader, ARelocationItCannotApplyCostsOnlyItsFunction) {
  TestModule Test = program();
  Test.Relocations.push_back({kScale + 8, R_ARM_MOVT_ABS, kText});
  Test.Relocations.push_back({kText, R_ARM_THM_JUMP11, kText});
  const BinaryImage Img = loaded(Test.file());
  EXPECT_EQ(Img.UnappliedCodeRelocations.size(), 1u);
  EXPECT_EQ(Img.UnappliedCodeRelocations.count(kScale + 8), 1u);
  ASSERT_EQ(Img.LoadDiagnostics.size(), 2u);
  EXPECT_EQ(Img.LoadDiagnostics[0].Code, "vita.relocation_type");
  EXPECT_NE(Img.LoadDiagnostics[0].Message.find("over: 1 of type 102"),
            std::string::npos)
      << Img.LoadDiagnostics[0].Message;
  EXPECT_EQ(Img.LoadDiagnostics[1].Code, "vita.relocation");
  EXPECT_NE(Img.LoadDiagnostics[1].Message.find("0x81000038"),
            std::string::npos)
      << Img.LoadDiagnostics[1].Message;
}

/// The fast route's text of the functions that \p Img has a symbol for.
std::string fastText(const BinaryImage &Img) {
  const std::map<va_t, std::string> Named = functionsOf(Img);
  const std::vector<std::pair<va_t, std::string>> Functions(Named.begin(),
                                                            Named.end());
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  llvm::Error Failure = fast::fastDecompile(Img, Functions, Out);
  EXPECT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  return Text;
}

TEST(VitaLoader, TheFastRouteNamesTheImports) {
  const std::string Text = fastText(loaded(program().file()));
  EXPECT_NE(Text.find("sceClibPrintf(\"total %d\\n\", r0)"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("SceLibKernel_0000ABBA("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("left out:"), std::string::npos) << Text;
  // Their stubs are no functions of the module.
  EXPECT_EQ(Text.find("// sceClibPrintf at"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("// SceLibKernel_0000ABBA at"), std::string::npos)
      << Text;
}

TEST(VitaLoader, AThunkThatLeadsToAStubIsTheImport) {
  // What the linker writes for a jump that cannot change the instruction set:
  //
  //   thunk: bx pc; nop; b stub (in ARM code)
  constexpr uint32_t kThunk = kText + 0x80;
  TestModule Test = routines();
  ASSERT_EQ(Test.Segments[0].Data.size(), kThunk - kText);
  for (const uint32_t Word : {0x46C04778u, 0xEAFFFFF9u})
    add32(Test.Segments[0].Data, Word);
  // The call of the stub is one of the thunk, which is Thumb code.
  ASSERT_EQ(Test.Relocations[3].Address, kText + 0x0E);
  Test.Segments[0].Data[0x11] = 0xF8;
  Test.Relocations[3].Target = kThunk - 4;
  const BinaryImage Img = loaded(Test.file());
  const auto Stub = Img.ImportStubIndices.find(kStub);
  const auto Thunk = Img.ImportStubIndices.find(kThunk);
  ASSERT_NE(Stub, Img.ImportStubIndices.end());
  ASSERT_NE(Thunk, Img.ImportStubIndices.end());
  EXPECT_EQ(Thunk->second, Stub->second);
  EXPECT_NE(fastText(Img).find("sceClibPrintf("), std::string::npos)
      << fastText(Img);
}

TEST(VitaLoader, TheFastRouteReadsARelocatedJumpTable) {
  const std::string Text = fastText(loaded(routines().file()));
  EXPECT_NE(Text.find("switch (r0) {"), std::string::npos) << Text;
  for (const char *Case :
       {"case 0:\n        return 0xa;", "case 1:\n        return 0x14;",
        "case 2:\n        return 0x1e;"})
    EXPECT_NE(Text.find(Case), std::string::npos) << Case << "\n" << Text;
  EXPECT_EQ(Text.find("left out:"), std::string::npos) << Text;
}

TEST(VitaLoader, IdentifyNamesAModuleAndALoadPicksTheLoader) {
  const auto OnDisk = [](const Bytes &File, const auto &Then) {
    llvm::SmallString<128> Path;
    ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("vita", "bin", Path));
    {
      std::ofstream Out(Path.str().str(), std::ios::binary);
      Out.write(reinterpret_cast<const char *>(File.data()), File.size());
    }
    Then(Path.str().str());
    llvm::sys::fs::remove(Path);
  };
  for (const bool IsSigned : {false, true}) {
    SCOPED_TRACE(IsSigned ? "signed" : "plain");
    const Bytes File = IsSigned ? program().signedFile() : program().file();
    OnDisk(File, [&](const std::string &Path) {
      const std::vector<LoadCandidate> Rows = identifyFile(Path);
      ASSERT_FALSE(Rows.empty());
      EXPECT_EQ(Rows[0].Row, LoadRow::Vita);
      EXPECT_EQ(Rows[0].Description, IsSigned
                                         ? "PlayStation Vita module (SELF)"
                                         : "PlayStation Vita module (ELF)");
      EXPECT_TRUE(Rows[0].Loadable);
      EXPECT_EQ(Rows[0].TheArch, Arch::ARM);
      const auto Picked = Loader::create(Path);
      ASSERT_NE(dynamic_cast<VitaLoader *>(Picked.get()), nullptr);
      llvm::Expected<BinaryImage> Img = Picked->load(Path);
      ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
      EXPECT_EQ(Img->Entry, kText);
    });
    // Bytes in memory choose the same loader.
    const auto Buffer = llvm::MemoryBuffer::getMemBuffer(
        llvm::StringRef(reinterpret_cast<const char *>(File.data()),
                        File.size()),
        "eboot.bin", /*RequiresNullTerminator=*/false);
    llvm::Expected<BinaryImage> InMemory =
        loadBinaryBuffer(Buffer->getMemBufferRef(), {});
    ASSERT_TRUE(static_cast<bool>(InMemory))
        << llvm::toString(InMemory.takeError());
    EXPECT_EQ(InMemory->Imports.size(), 2u);
  }
  // An encrypted one is still named, with the reason.
  OnDisk(program().signedFile(false, /*IsEncrypted=*/true),
         [&](const std::string &Path) {
           const std::vector<LoadCandidate> Rows = identifyFile(Path);
           ASSERT_FALSE(Rows.empty());
           EXPECT_EQ(Rows[0].Row, LoadRow::Vita);
           EXPECT_FALSE(Rows[0].Loadable);
           EXPECT_EQ(Rows[0].Reason,
                     "This file cannot be read: it is encrypted, and only the "
                     "console has the key");
         });
}

} // namespace
