//===- NEModuleTests.cpp - Reading 16-bit NE modules ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading NE modules the tests lay out: every table of a library, the
/// chains of relocated locations, malformed modules and how the native
/// loader directs users to segmented module recovery.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/NE/NEModule.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::ne;

namespace {

using Bytes = std::vector<uint8_t>;

void put16(Bytes &B, size_t At, uint16_t Value) {
  B[At] = static_cast<uint8_t>(Value);
  B[At + 1] = static_cast<uint8_t>(Value >> 8);
}

void put32(Bytes &B, size_t At, uint32_t Value) {
  put16(B, At, static_cast<uint16_t>(Value));
  put16(B, At + 2, static_cast<uint16_t>(Value >> 16));
}

void add8(Bytes &B, uint8_t Value) { B.push_back(Value); }

void add16(Bytes &B, uint16_t Value) {
  B.push_back(static_cast<uint8_t>(Value));
  B.push_back(static_cast<uint8_t>(Value >> 8));
}

void addCounted(Bytes &B, llvm::StringRef Text) {
  B.push_back(static_cast<uint8_t>(Text.size()));
  B.insert(B.end(), Text.begin(), Text.end());
}

/// Pads \p B to the next multiple of \p Bytes.
void align(Bytes &B, size_t Bytes) {
  B.resize((B.size() + Bytes - 1) / Bytes * Bytes);
}

/// A Windows library of three segments, and where its parts are.  Segment 1
/// is code with five relocations: a chain of two far pointers to
/// KERNEL.@91, an offset of 2:0004 added to its bytes, the selector of
/// movable entry 4, a far pointer to USER.MESSAGEBOX, and a floating-point
/// fixup.  Segment 2 is movable data; segment 3 has no bytes in the file.
/// Its entries: 1 in segment 1, 2 and 3 unused, 4 movable in segment 2, and
/// 5 a constant.  Its resources: a dialog named ABOUT, and a resource 7 of a
/// type named CUSTOM.
struct Sample {
  Bytes File;
  size_t Header = 0x40;
  size_t SegmentTable = 0;
  size_t ResidentNames = 0;
  size_t EntryTable = 0;
  size_t Segment1 = 0;
  size_t Relocations = 0;
  size_t Segment2 = 0;
};

constexpr unsigned kAlignShift = 4;
constexpr unsigned kResourceShift = 4;

Sample sample() {
  Sample S;
  Bytes &F = S.File;
  F.assign(0x40, 0);
  F[0] = 'M';
  F[1] = 'Z';
  put32(F, 0x3C, static_cast<uint32_t>(S.Header));
  F.resize(S.Header + 0x40, 0);
  const auto Relative = [&] { return static_cast<uint16_t>(F.size() - 0x40); };

  const uint16_t SegmentTable = Relative();
  S.SegmentTable = F.size();
  F.resize(F.size() + 3 * 8, 0);

  // The resource table: its shift, a dialog by an integer type, a type by
  // name, then their names.
  const uint16_t ResourceTable = Relative();
  const size_t ResourceBegin = F.size();
  add16(F, kResourceShift);
  add16(F, 0x8005);
  add16(F, 1);
  add16(F, 0);
  add16(F, 0);
  const size_t Dialog = F.size();
  F.resize(F.size() + 12, 0);
  const size_t CustomType = F.size();
  add16(F, 0);
  add16(F, 1);
  add16(F, 0);
  add16(F, 0);
  const size_t Custom = F.size();
  F.resize(F.size() + 12, 0);
  add16(F, 0);
  const uint16_t AboutName = static_cast<uint16_t>(F.size() - ResourceBegin);
  addCounted(F, "ABOUT");
  const uint16_t CustomName = static_cast<uint16_t>(F.size() - ResourceBegin);
  addCounted(F, "CUSTOM");
  add8(F, 0);
  put16(F, CustomType, CustomName);

  const uint16_t ResidentNames = Relative();
  S.ResidentNames = F.size();
  addCounted(F, "SAMPLE");
  add16(F, 0);
  addCounted(F, "FIRSTPROC");
  add16(F, 1);
  addCounted(F, "CONSTANT");
  add16(F, 5);
  add8(F, 0);

  const uint16_t ModuleTable = Relative();
  add16(F, 1);
  add16(F, 8);

  const uint16_t ImportedNames = Relative();
  add8(F, 0);
  addCounted(F, "KERNEL");
  addCounted(F, "USER");
  addCounted(F, "MESSAGEBOX");

  const uint16_t EntryTable = Relative();
  S.EntryTable = F.size();
  // Entry 1 in segment 1, exported, with five parameter words.
  add8(F, 1);
  add8(F, 1);
  add8(F, 0x29);
  add16(F, 0x0008);
  // Ordinals 2 and 3 unused.
  add8(F, 2);
  add8(F, 0);
  // Entry 4, movable in segment 2, exported, using the shared data.
  add8(F, 1);
  add8(F, 0xFF);
  add8(F, 0x03);
  add16(F, 0x3FCD);
  add8(F, 2);
  add16(F, 0x0004);
  // Entry 5, a constant.
  add8(F, 1);
  add8(F, 0xFE);
  add8(F, 0x01);
  add16(F, 0x1234);
  add8(F, 0);
  const uint16_t EntryBytes = static_cast<uint16_t>(F.size() - S.EntryTable);

  const uint32_t NonResident = static_cast<uint32_t>(F.size());
  addCounted(F, "Sample library");
  add16(F, 0);
  addCounted(F, "MOVEDPROC");
  add16(F, 4);
  add8(F, 0);
  const uint16_t NonResidentBytes =
      static_cast<uint16_t>(F.size() - NonResident);

  // Segment 1's bytes: the links of its chains, and an addend.
  align(F, 1u << kAlignShift);
  S.Segment1 = F.size();
  F.resize(F.size() + 0x40, 0);
  put16(F, S.Segment1 + 0x10, 0x0020);
  put16(F, S.Segment1 + 0x20, 0xFFFF);
  put16(F, S.Segment1 + 0x30, 0x0002);
  put16(F, S.Segment1 + 0x34, 0xFFFF);
  put16(F, S.Segment1 + 0x38, 0xFFFF);
  S.Relocations = F.size();
  add16(F, 5);
  const auto Record = [&](uint8_t Source, uint8_t Flags, uint16_t At,
                          uint16_t First, uint16_t Second) {
    add8(F, Source);
    add8(F, Flags);
    add16(F, At);
    add16(F, First);
    add16(F, Second);
  };
  Record(3, 1, 0x0010, 1, 91);
  Record(5, 0x04, 0x0030, 2, 0x0004);
  Record(2, 0, 0x0034, 0xFF, 4);
  Record(3, 2, 0x0038, 2, 13);
  Record(5, 0x07, 0x003C, 1, 0);

  align(F, 1u << kAlignShift);
  S.Segment2 = F.size();
  F.resize(F.size() + 0x10, 0x5A);

  align(F, 1u << kResourceShift);
  const size_t DialogData = F.size();
  F.resize(F.size() + 0x20, 0);
  const size_t CustomData = F.size();
  F.resize(F.size() + 0x10, 0);
  put16(F, Dialog, static_cast<uint16_t>(DialogData >> kResourceShift));
  put16(F, Dialog + 2, 0x20 >> kResourceShift);
  put16(F, Dialog + 4, 0x1030);
  put16(F, Dialog + 6, AboutName);
  put16(F, Custom, static_cast<uint16_t>(CustomData >> kResourceShift));
  put16(F, Custom + 2, 0x10 >> kResourceShift);
  put16(F, Custom + 4, 0x0C10);
  put16(F, Custom + 6, 0x8007);

  // The segment table.
  const auto SegmentEntry = [&](unsigned Index, size_t Data, uint16_t Length,
                                uint16_t Flags, uint16_t Allocation) {
    const size_t At = S.SegmentTable + Index * 8;
    put16(F, At, static_cast<uint16_t>(Data >> kAlignShift));
    put16(F, At + 2, Length);
    put16(F, At + 4, Flags);
    put16(F, At + 6, Allocation);
  };
  SegmentEntry(0, S.Segment1, 0x40, 0x0140, 0x40);
  SegmentEntry(1, S.Segment2, 0x10, 0x0011, 0x20);
  SegmentEntry(2, 0, 0, 0x0001, 0x0100);

  // The header.
  const size_t H = S.Header;
  F[H] = 'N';
  F[H + 1] = 'E';
  F[H + 2] = 5;
  F[H + 3] = 10;
  put16(F, H + 0x04, EntryTable);
  put16(F, H + 0x06, EntryBytes);
  put16(F, H + 0x0C, module_flags::Library | module_flags::SingleData);
  put16(F, H + 0x0E, 2);
  put16(F, H + 0x10, 0x0400);
  put32(F, H + 0x14, (1u << 16) | 0x0000);
  put16(F, H + 0x1C, 3);
  put16(F, H + 0x1E, 2);
  put16(F, H + 0x20, NonResidentBytes);
  put16(F, H + 0x22, SegmentTable);
  put16(F, H + 0x24, ResourceTable);
  put16(F, H + 0x26, ResidentNames);
  put16(F, H + 0x28, ModuleTable);
  put16(F, H + 0x2A, ImportedNames);
  put32(F, H + 0x2C, NonResident);
  put16(F, H + 0x30, 1);
  put16(F, H + 0x32, kAlignShift);
  F[H + 0x36] = static_cast<uint8_t>(TargetSystem::Windows);
  put16(F, H + 0x3E, 0x030A);
  return S;
}

std::string failureOf(const Bytes &File) {
  auto Module = parseModule(File);
  if (Module)
    return "the module was read";
  return llvm::toString(Module.takeError());
}

TEST(NEModule, ReadsEveryTableOfALibrary) {
  const Sample S = sample();
  ASSERT_TRUE(hasNEHeader(S.File));
  auto Read = parseModule(S.File);
  ASSERT_TRUE(bool(Read)) << llvm::toString(Read.takeError());
  const Module &M = *Read;
  EXPECT_EQ(M.LinkerVersion, 5);
  EXPECT_EQ(M.LinkerRevision, 10);
  EXPECT_TRUE(M.isLibrary());
  EXPECT_EQ(M.System, TargetSystem::Windows);
  EXPECT_EQ(M.WindowsVersion, 0x030A);
  EXPECT_EQ(M.AutoDataSegment, 2);
  EXPECT_EQ(M.HeapBytes, 0x0400);
  EXPECT_EQ(M.EntrySegment, 1);
  EXPECT_EQ(M.EntryOffset, 0);
  EXPECT_EQ(M.AlignShift, kAlignShift);
  EXPECT_EQ(M.HeaderOffset, S.Header);
  EXPECT_EQ(M.Name, "SAMPLE");
  EXPECT_EQ(M.Description, "Sample library");
  EXPECT_EQ(M.ModuleReferences, (std::vector<std::string>{"KERNEL", "USER"}));

  ASSERT_EQ(M.Segments.size(), 3u);
  EXPECT_EQ(M.Segments[0].FileOffset, S.Segment1);
  EXPECT_EQ(M.Segments[0].FileBytes, 0x40u);
  EXPECT_FALSE(M.Segments[0].isData());
  EXPECT_EQ(M.Segments[1].FileOffset, S.Segment2);
  EXPECT_TRUE(M.Segments[1].isData());
  EXPECT_EQ(M.Segments[1].MinAlloc, 0x20u);
  // No bytes in the file: the loader zero-fills its allocation.
  EXPECT_EQ(M.Segments[2].FileOffset, 0u);
  EXPECT_EQ(M.Segments[2].FileBytes, 0u);
  EXPECT_EQ(M.Segments[2].MinAlloc, 0x100u);

  const std::vector<Relocation> &R = M.Segments[0].Relocations;
  ASSERT_EQ(R.size(), 5u);
  EXPECT_EQ(R[0].Source, SourceType::FarPointer);
  EXPECT_EQ(R[0].Target, TargetKind::ImportOrdinal);
  EXPECT_FALSE(R[0].Additive);
  EXPECT_EQ(R[0].Module, 1);
  EXPECT_EQ(R[0].Ordinal, 91);
  // The chain: the record's location, then the one its bytes link.
  EXPECT_EQ(R[0].Locations, (std::vector<uint16_t>{0x0010, 0x0020}));
  EXPECT_EQ(R[1].Source, SourceType::Offset);
  EXPECT_EQ(R[1].Target, TargetKind::Internal);
  EXPECT_TRUE(R[1].Additive);
  EXPECT_EQ(R[1].Segment, 2);
  EXPECT_EQ(R[1].Offset, 0x0004);
  EXPECT_FALSE(R[1].MovableEntry);
  EXPECT_EQ(R[1].Locations, (std::vector<uint16_t>{0x0030}));
  EXPECT_EQ(R[2].Source, SourceType::Selector);
  ASSERT_TRUE(R[2].MovableEntry);
  EXPECT_EQ(*R[2].MovableEntry, 4);
  EXPECT_EQ(R[3].Target, TargetKind::ImportName);
  EXPECT_EQ(R[3].Module, 2);
  EXPECT_EQ(R[3].Name, "MESSAGEBOX");
  EXPECT_EQ(R[4].Target, TargetKind::OSFixup);
  EXPECT_EQ(R[4].FixupType, 1);
  EXPECT_TRUE(R[4].Additive);

  ASSERT_EQ(M.Entries.size(), 3u);
  EXPECT_EQ(M.Entries[0].Ordinal, 1);
  EXPECT_EQ(M.Entries[0].Segment, std::optional<uint8_t>(1));
  EXPECT_EQ(M.Entries[0].Offset, 0x0008);
  EXPECT_EQ(M.Entries[0].Flags, 0x29);
  EXPECT_FALSE(M.Entries[0].Movable);
  EXPECT_EQ(M.Entries[0].Name, "FIRSTPROC");
  EXPECT_TRUE(M.Entries[0].ResidentName);
  EXPECT_EQ(M.Entries[1].Ordinal, 4);
  EXPECT_TRUE(M.Entries[1].Movable);
  EXPECT_EQ(M.Entries[1].Segment, std::optional<uint8_t>(2));
  EXPECT_EQ(M.Entries[1].Offset, 0x0004);
  EXPECT_EQ(M.Entries[1].Flags,
            entry_flags::Exported | entry_flags::SingleData);
  EXPECT_EQ(M.Entries[1].Name, "MOVEDPROC");
  EXPECT_FALSE(M.Entries[1].ResidentName);
  EXPECT_EQ(M.Entries[2].Ordinal, 5);
  EXPECT_FALSE(M.Entries[2].Segment);
  EXPECT_EQ(M.Entries[2].Offset, 0x1234);
  EXPECT_EQ(M.Entries[2].Name, "CONSTANT");

  ASSERT_EQ(M.Resources.size(), 2u);
  EXPECT_EQ(M.Resources[0].Id, std::optional<uint16_t>(5));
  EXPECT_EQ(resourceTypeName(*M.Resources[0].Id), "dialog");
  ASSERT_EQ(M.Resources[0].Resources.size(), 1u);
  EXPECT_EQ(M.Resources[0].Resources[0].Name, "ABOUT");
  EXPECT_EQ(M.Resources[0].Resources[0].FileBytes, 0x20u);
  EXPECT_EQ(M.Resources[0].Resources[0].Flags, 0x1030);
  EXPECT_EQ(M.Resources[1].Name, "CUSTOM");
  ASSERT_EQ(M.Resources[1].Resources.size(), 1u);
  EXPECT_EQ(M.Resources[1].Resources[0].Id, std::optional<uint16_t>(7));
}

TEST(NEModule, MalformedModulesFailWithWhereAndWhy) {
  const Sample S = sample();
  const auto Expect = [](const Bytes &File, llvm::StringRef Text) {
    const std::string Failure = failureOf(File);
    EXPECT_NE(Failure.find(Text.str()), std::string::npos)
        << "expected '" << Text.str() << "' in: " << Failure;
  };
  {
    Bytes F = S.File;
    F.resize(S.Header + 0x20);
    Expect(F, "the new header at 0x40 lies past the file's end");
  }
  {
    Bytes F = S.File;
    F[S.Header] = 'P';
    Expect(F, "is not an NE one");
  }
  {
    // The segment table's three entries past the file's end.
    Bytes F = S.File;
    put16(F, S.Header + 0x22, static_cast<uint16_t>(F.size() - S.Header - 8));
    Expect(F, "the segment table's 3 entries at");
  }
  {
    Bytes F = S.File;
    F[S.EntryTable] = 200;
    Expect(F, "the entry table's bundle of 200 entries at");
  }
  {
    // The imported names table shrinks to its first byte: KERNEL, at 1,
    // lies outside it.
    Bytes F = S.File;
    put16(F, S.Header + 0x2A,
          static_cast<uint16_t>(S.EntryTable - S.Header - 1));
    Expect(F, "module reference 1 at");
  }
}

TEST(NEModule, PartsTheFormatDoesNotAllowKeepAProblem) {
  const Sample S = sample();
  const auto Read = [](const Bytes &File) {
    auto Parsed = parseModule(File);
    EXPECT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
    return Parsed ? std::move(*Parsed) : Module();
  };
  const auto Has = [](const std::string &Problem, llvm::StringRef Text) {
    EXPECT_NE(Problem.find(Text.str()), std::string::npos)
        << "expected '" << Text.str() << "' in: '" << Problem << "'";
  };
  {
    // Segment 2's bytes past the file's end: the rest of the module reads.
    Bytes F = S.File;
    F.resize(S.Segment2 + 4);
    const Module M = Read(F);
    ASSERT_EQ(M.Segments.size(), 3u);
    Has(M.Segments[1].Problem, "its 16 bytes at");
    EXPECT_TRUE(M.Segments[0].Problem.empty());
    EXPECT_EQ(M.Segments[0].Relocations.size(), 5u);
    EXPECT_EQ(M.Entries.size(), 3u);
  }
  {
    // The second location links the first again: the chain read so far.
    Bytes F = S.File;
    put16(F, S.Segment1 + 0x20, 0x0010);
    const Relocation R = Read(F).Segments[0].Relocations[0];
    Has(R.Problem, "its chain links 0x10 from 0x20 a second time");
    EXPECT_EQ(R.Locations, (std::vector<uint16_t>{0x0010, 0x0020}));
  }
  {
    // A far pointer at 0x3E would leave the segment's 64 bytes.
    Bytes F = S.File;
    put16(F, S.Segment1 + 0x20, 0x003E);
    Has(Read(F).Segments[0].Relocations[0].Problem,
        "its chain links 0x3E from 0x20, past the segment's 64 bytes");
  }
  {
    Bytes F = S.File;
    put16(F, S.Relocations + 2 + 4, 3);
    Has(Read(F).Segments[0].Relocations[0].Problem,
        "it imports from module 3 of 2");
  }
  {
    Bytes F = S.File;
    F[S.Relocations + 2 + 8 + 4] = 7;
    Has(Read(F).Segments[0].Relocations[1].Problem,
        "it targets segment 7 of 3");
  }
  {
    // The selector of entry 1, which is in a fixed segment.
    Bytes F = S.File;
    put16(F, S.Relocations + 2 + 16 + 6, 1);
    Has(Read(F).Segments[0].Relocations[2].Problem,
        "it targets ordinal 1, which no movable entry has");
  }
  {
    // A type byte of 4, and a flags byte with bit 3, neither of which the
    // format defines: the record keeps them.
    Bytes F = S.File;
    F[S.Relocations + 2] = 4;
    F[S.Relocations + 2 + 8 + 1] |= 0x08;
    const Module M = Read(F);
    const Relocation &First = M.Segments[0].Relocations[0];
    EXPECT_EQ(static_cast<unsigned>(First.Source), 4u);
    EXPECT_TRUE(sourceTypeName(First.Source).empty());
    Has(First.Problem, "a kind of value the format does not define, 0x4");
    const Relocation &Second = M.Segments[0].Relocations[1];
    EXPECT_EQ(Second.Flags, 0x0C);
    EXPECT_TRUE(Second.Additive);
    Has(Second.Problem, "its flags 0xC set bits the format does not define");
  }
  {
    // FIRSTPROC names ordinal 2, which is unused; entry 1 loses its name.
    Bytes F = S.File;
    put16(F, S.ResidentNames + 7 + 2 + 10, 2);
    const Module M = Read(F);
    ASSERT_EQ(M.UnboundNames.size(), 1u);
    EXPECT_EQ(M.UnboundNames[0].Name, "FIRSTPROC");
    EXPECT_EQ(M.UnboundNames[0].Ordinal, 2);
    EXPECT_TRUE(M.UnboundNames[0].Resident);
    EXPECT_TRUE(M.Entries[0].Name.empty());
  }
  {
    // An entry point past segment 1's bytes, and a movable entry without
    // the loader's INT 3Fh, are as the file states them.
    Bytes F = S.File;
    put16(F, S.Header + 0x14, 0x0040);
    F[S.EntryTable + 5 + 2 + 3] = 0x90;
    const Module M = Read(F);
    EXPECT_EQ(M.EntryOffset, 0x0040);
    EXPECT_EQ(M.Entries[1].Offset, 0x0004);
  }
}

/// A module of \p Count code segments that share one sector of 16 bytes and
/// its \p Records additive offsets.
Bytes sharedSegments(unsigned Count, unsigned Records) {
  Bytes F(0x40, 0);
  F[0] = 'M';
  F[1] = 'Z';
  put32(F, 0x3C, 0x40);
  F.resize(0x80, 0);
  F[0x40] = 'N';
  F[0x41] = 'E';
  const uint16_t SegmentTable = 0x40;
  F.resize(0x80 + Count * 8, 0);
  const uint16_t Names = static_cast<uint16_t>(F.size() - 0x40);
  addCounted(F, "SHARED");
  add16(F, 0);
  add8(F, 0);
  const uint16_t Entries = static_cast<uint16_t>(F.size() - 0x40);
  add8(F, 0);
  align(F, 16);
  const size_t Data = F.size();
  F.resize(F.size() + 16, 0);
  add16(F, static_cast<uint16_t>(Records));
  for (unsigned I = 0; I < Records; ++I) {
    add8(F, 5);
    add8(F, 0x04);
    add16(F, 0);
    add8(F, 1);
    add8(F, 0);
    add16(F, 0);
  }
  for (unsigned I = 0; I < Count; ++I) {
    put16(F, 0x80 + I * 8, static_cast<uint16_t>(Data >> 4));
    put16(F, 0x80 + I * 8 + 2, 16);
    put16(F, 0x80 + I * 8 + 4, 0x0100);
    put16(F, 0x80 + I * 8 + 6, 16);
  }
  put16(F, 0x40 + 0x04, Entries);
  put16(F, 0x40 + 0x06, 1);
  put16(F, 0x40 + 0x1C, static_cast<uint16_t>(Count));
  put16(F, 0x40 + 0x22, SegmentTable);
  put16(F, 0x40 + 0x24, Names);
  put16(F, 0x40 + 0x26, Names);
  put16(F, 0x40 + 0x28, Entries);
  put16(F, 0x40 + 0x2A, Entries);
  put16(F, 0x40 + 0x32, 4);
  return F;
}

TEST(NEModule, ModuleWideLimitsBoundWhatSharedSegmentsAsk) {
  // Each segment's table holds at most 64 Ki records, but segments may share
  // one table: enough of them ask past the module's limit.
  constexpr unsigned Records = 0xFFFF;
  const unsigned Within =
      neverd::limits::loader::kMaxNERelocationRecords / Records;
  auto Read = parseModule(sharedSegments(Within, Records));
  ASSERT_TRUE(bool(Read)) << llvm::toString(Read.takeError());
  EXPECT_EQ(Read->Segments.back().Relocations.size(), Records);
  const std::string Failure = failureOf(sharedSegments(Within + 1, Records));
  EXPECT_NE(Failure.find("relocation records past " +
                         std::to_string(
                             neverd::limits::loader::kMaxNERelocationRecords)),
            std::string::npos)
      << Failure;
}

TEST(NEModule, ModuleWideLimitsBoundTheLocationsChainsPatch) {
  // One 64 KiB segment whose bytes chain every second location, and
  // records that each patch the whole chain.
  constexpr unsigned Chain = 0x8000;
  const unsigned Within = neverd::limits::loader::kMaxNEChainLocations / Chain;
  const auto Module = [&](unsigned Records) {
    Bytes F(0x40, 0);
    F[0] = 'M';
    F[1] = 'Z';
    put32(F, 0x3C, 0x40);
    F.resize(0x88, 0);
    F[0x40] = 'N';
    F[0x41] = 'E';
    const uint16_t Names = static_cast<uint16_t>(F.size() - 0x40);
    addCounted(F, "CHAIN");
    add16(F, 0);
    add8(F, 0);
    const uint16_t Entries = static_cast<uint16_t>(F.size() - 0x40);
    add8(F, 0);
    align(F, 16);
    const size_t Data = F.size();
    F.resize(F.size() + 0x10000, 0);
    for (unsigned I = 0; I + 1 < Chain; ++I)
      put16(F, Data + 2 * I, static_cast<uint16_t>(2 * I + 2));
    put16(F, Data + 2 * (Chain - 1), 0xFFFF);
    add16(F, static_cast<uint16_t>(Records));
    for (unsigned I = 0; I < Records; ++I) {
      add8(F, 2);
      add8(F, 0);
      add16(F, 0);
      add8(F, 1);
      add8(F, 0);
      add16(F, 0);
    }
    put16(F, 0x80, static_cast<uint16_t>(Data >> 4));
    put16(F, 0x82, 0);
    put16(F, 0x84, 0x0100);
    put16(F, 0x86, 0);
    put16(F, 0x40 + 0x04, Entries);
    put16(F, 0x40 + 0x06, 1);
    put16(F, 0x40 + 0x1C, 1);
    put16(F, 0x40 + 0x22, 0x40);
    put16(F, 0x40 + 0x24, Names);
    put16(F, 0x40 + 0x26, Names);
    put16(F, 0x40 + 0x28, Entries);
    put16(F, 0x40 + 0x2A, Entries);
    put16(F, 0x40 + 0x32, 4);
    return F;
  };
  auto Read = parseModule(Module(Within));
  ASSERT_TRUE(bool(Read)) << llvm::toString(Read.takeError());
  EXPECT_EQ(Read->Segments[0].Relocations.back().Locations.size(), Chain);
  EXPECT_TRUE(Read->Segments[0].Relocations.back().Problem.empty());
  const std::string Failure = failureOf(Module(Within + 1));
  EXPECT_NE(Failure.find(
                "patch more than " +
                std::to_string(neverd::limits::loader::kMaxNEChainLocations)),
            std::string::npos)
      << Failure;
}

TEST(NEModule, AnAutomaticDataSegmentPastTheTableNamesNone) {
  // A library of a single data segment that has none: its linker numbers
  // the automatic data segment one past the segment table.
  Sample S = sample();
  put16(S.File, S.Header + 0x0E, 4);
  auto Read = parseModule(S.File);
  ASSERT_TRUE(bool(Read)) << llvm::toString(Read.takeError());
  EXPECT_EQ(Read->AutoDataSegment, 4);
  EXPECT_EQ(Read->Segments.size(), 3u);
}

TEST(NEModule, OnlyAnNEHeaderNamesTheFormat) {
  const Sample S = sample();
  EXPECT_TRUE(hasNEHeader(S.File));
  Bytes PE = S.File;
  PE[S.Header] = 'P';
  PE[S.Header + 1] = 'E';
  EXPECT_FALSE(hasNEHeader(PE));
  Bytes DOS = S.File;
  put32(DOS, 0x3C, static_cast<uint32_t>(DOS.size()));
  EXPECT_FALSE(hasNEHeader(DOS));
  EXPECT_FALSE(hasNEHeader(Bytes(S.File.begin(), S.File.begin() + 0x30)));
}

TEST(NEModule, IdentifyAndLoadDirectUsersToSegmentedRecovery) {
  const Sample S = sample();
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("ne-module", "dll", Path));
  {
    std::ofstream Out(Path.str().str(), std::ios::binary);
    Out.write(reinterpret_cast<const char *>(S.File.data()), S.File.size());
  }
  const std::vector<LoadCandidate> Rows = identifyFile(Path.str().str());
  const auto Loader = Loader::create(Path.str().str());
  const std::string Refusal = Loader::describeRefusal(Path.str().str());
  llvm::sys::fs::remove(Path);
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(Rows[0].Row, LoadRow::NE);
  EXPECT_EQ(Rows[0].Description, "Segmented executable for Windows (NE)");
  EXPECT_FALSE(Rows[0].Loadable);
  EXPECT_NE(Rows[0].Reason.find("native loader cannot load a segmented image"),
            std::string::npos)
      << Rows[0].Reason;
  // The bytes of 16-bit code would read as another mode's.
  EXPECT_EQ(Rows[1].Row, LoadRow::Binary);
  EXPECT_FALSE(Rows[1].ISA);
  EXPECT_FALSE(Loader);
  EXPECT_NE(Refusal.find("a segmented (NE) module"), std::string::npos)
      << Refusal;
  EXPECT_NE(Refusal.find("neverd ne --c"), std::string::npos) << Refusal;

  // Identifying a file reads its header alone: a module whose body asks
  // past the loader's limits is still identifiable as a segmented image.
  const Bytes Large = sharedSegments(
      neverd::limits::loader::kMaxNERelocationRecords / 0xFFFF + 1, 0xFFFF);
  EXPECT_NE(failureOf(Large).find("relocation records past"),
            std::string::npos);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("ne-large", "exe", Path));
  {
    std::ofstream Out(Path.str().str(), std::ios::binary);
    Out.write(reinterpret_cast<const char *>(Large.data()), Large.size());
  }
  const std::vector<LoadCandidate> LargeRows = identifyFile(Path.str().str());
  llvm::sys::fs::remove(Path);
  ASSERT_FALSE(LargeRows.empty());
  EXPECT_EQ(LargeRows[0].Row, LoadRow::NE);
  EXPECT_NE(
      LargeRows[0].Reason.find("native loader cannot load a segmented image"),
      std::string::npos)
      << LargeRows[0].Reason;
}

} // namespace
