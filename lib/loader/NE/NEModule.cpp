//===- NEModule.cpp - The structure of a 16-bit NE module -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read an NE module's header, segment table and relocation records, entry
/// table, name tables, module references and resource directory.  Each
/// table's place and extent come from the header, and every read is checked
/// against the file.  The header and the tables every part refers to must
/// be whole; a segment, relocation or resource table the format does not
/// allow keeps a problem that says why.
//===----------------------------------------------------------------------===//

#include "neverd/loader/NE/NEModule.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <map>

namespace neverd::ne {
namespace {

// The DOS header's signature and the offset of its new header's offset.
constexpr uint16_t kDOSSignature = 0x5A4D; // "MZ"
constexpr unsigned kDOSHeaderBytes = 0x40;
constexpr unsigned kNewHeaderOffsetAt = 0x3C;
constexpr uint16_t kNESignature = 0x454E; // "NE"

// The NE header's fields, by their offsets from its start.
constexpr unsigned kHeaderBytes = 0x40;
constexpr unsigned kLinkerVersionAt = 0x02;
constexpr unsigned kLinkerRevisionAt = 0x03;
constexpr unsigned kEntryTableAt = 0x04;
constexpr unsigned kEntryTableBytesAt = 0x06;
constexpr unsigned kFlagsAt = 0x0C;
constexpr unsigned kAutoDataAt = 0x0E;
constexpr unsigned kHeapAt = 0x10;
constexpr unsigned kStackAt = 0x12;
constexpr unsigned kEntryPointAt = 0x14;
constexpr unsigned kInitialStackAt = 0x18;
constexpr unsigned kSegmentCountAt = 0x1C;
constexpr unsigned kModuleCountAt = 0x1E;
constexpr unsigned kNonResidentBytesAt = 0x20;
constexpr unsigned kSegmentTableAt = 0x22;
constexpr unsigned kResourceTableAt = 0x24;
constexpr unsigned kResidentNamesAt = 0x26;
constexpr unsigned kModuleTableAt = 0x28;
constexpr unsigned kImportedNamesAt = 0x2A;
constexpr unsigned kNonResidentNamesAt = 0x2C;
constexpr unsigned kAlignShiftAt = 0x32;
constexpr unsigned kTargetSystemAt = 0x36;
constexpr unsigned kOtherFlagsAt = 0x37;
constexpr unsigned kWindowsVersionAt = 0x3E;

// A zero shift count stands for 512-byte sectors.
constexpr uint16_t kDefaultAlignShift = 9;
// A shift that moves a sector number past any 32-bit file offset.
constexpr uint16_t kAlignShiftBits = 32;

constexpr unsigned kSegmentEntryBytes = 8;
constexpr unsigned kRelocationBytes = 8;
// A segment of up to 64 KiB: a zero length or allocation stands for it.
constexpr uint32_t kFullSegmentBytes = 0x10000;

// The entry table's bundle kinds besides a fixed segment's number.
constexpr uint8_t kUnusedBundle = 0x00;
constexpr uint8_t kConstantBundle = 0xFE;
constexpr uint8_t kMovableBundle = 0xFF;
constexpr unsigned kFixedEntryBytes = 3;
constexpr unsigned kMovableEntryBytes = 6;

// A relocation's flags and an internal target's movable segment.
constexpr uint8_t kTargetKindMask = 0x03;
constexpr uint8_t kAdditiveFlag = 0x04;
constexpr uint8_t kMovableTarget = 0xFF;
// The link that ends a chain of relocated locations (-1).
constexpr uint16_t kChainEnd = 0xFFFF;
// The bytes of a chain's link at each location.
constexpr unsigned kChainLinkBytes = 2;

// A resource type's or identifier's integer form.
constexpr uint16_t kIntegerResource = 0x8000;
constexpr unsigned kResourceTypeBytes = 8;
constexpr unsigned kResourceEntryBytes = 12;

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "NE module: " + Message);
}

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

/// Checked little-endian reads of the file.
class FileBytes {
public:
  explicit FileBytes(llvm::ArrayRef<uint8_t> Bytes) : Bytes(Bytes) {}

  uint64_t size() const { return Bytes.size(); }
  /// Whether the file holds \p Count bytes at \p At.
  bool holds(uint64_t At, uint64_t Count) const {
    return At <= Bytes.size() && Count <= Bytes.size() - At;
  }
  uint8_t byte(uint64_t At) const { return Bytes[At]; }
  uint16_t word(uint64_t At) const {
    return llvm::support::endian::read16le(Bytes.data() + At);
  }
  uint32_t dword(uint64_t At) const {
    return llvm::support::endian::read32le(Bytes.data() + At);
  }
  llvm::ArrayRef<uint8_t> slice(uint64_t At, uint64_t Count) const {
    return Bytes.slice(At, Count);
  }

private:
  llvm::ArrayRef<uint8_t> Bytes;
};

/// Where the file holds its whole NE header.
llvm::Expected<uint64_t> newHeader(const FileBytes &File) {
  if (!File.holds(0, kDOSHeaderBytes) || File.word(0) != kDOSSignature)
    return failure("the file has no DOS header");
  const uint64_t Header = File.dword(kNewHeaderOffsetAt);
  if (!File.holds(Header, kHeaderBytes))
    return failure("the new header at " + hex(Header) +
                   " lies past the file's end " + hex(File.size()));
  if (File.word(Header) != kNESignature)
    return failure("the new header at " + hex(Header) + " is not an NE one");
  return Header;
}

/// A table's extent in the file, which its reads stay within.
struct Extent {
  uint64_t Begin = 0;
  uint64_t End = 0;
};

/// The length-prefixed string at \p At, which \p Table holds whole.
llvm::Expected<std::string> countedString(const FileBytes &File,
                                          const Extent &Table, uint64_t At,
                                          const llvm::Twine &What) {
  if (At < Table.Begin || At >= Table.End)
    return failure(What + " at " + hex(At) + " lies outside its table [" +
                   hex(Table.Begin) + ", " + hex(Table.End) + ")");
  const uint8_t Length = File.byte(At);
  if (Length > Table.End - At - 1)
    return failure(What + " at " + hex(At) + " runs " +
                   llvm::Twine(unsigned(Length)) +
                   " bytes past its table's end " + hex(Table.End));
  const auto Text = File.slice(At + 1, Length);
  return std::string(Text.begin(), Text.end());
}

/// A name table: the module's name or description first, then each name
/// with the ordinal it names, to a zero length or the table's end.
struct NameTable {
  std::string First;
  std::vector<std::pair<std::string, uint16_t>> Names;
};

llvm::Expected<NameTable> readNames(const FileBytes &File, const Extent &Table,
                                    llvm::StringRef What) {
  NameTable Result;
  bool First = true;
  for (uint64_t At = Table.Begin; At < Table.End;) {
    const uint8_t Length = File.byte(At);
    if (!Length)
      break;
    auto Name = countedString(File, Table, At, What);
    if (!Name)
      return Name.takeError();
    At += 1 + Length;
    if (Table.End - At < 2)
      return failure(What + " '" + *Name + "' has no ordinal before " +
                     hex(Table.End));
    const uint16_t Ordinal = File.word(At);
    At += 2;
    if (First)
      Result.First = std::move(*Name);
    else
      Result.Names.emplace_back(std::move(*Name), Ordinal);
    First = false;
  }
  return Result;
}

class Parser {
public:
  explicit Parser(llvm::ArrayRef<uint8_t> Bytes) : File(Bytes) {}

  llvm::Expected<Module> parse();

private:
  llvm::Error readHeader();
  llvm::Error readSegments();
  llvm::Error readRelocations(unsigned Number, Segment &Seg);
  void readRelocation(uint64_t At, Relocation &Reloc);
  llvm::Error readChain(const Segment &Seg, Relocation &Reloc);
  llvm::Error readModuleReferences();
  llvm::Error readEntries();
  llvm::Error readEntryNames();
  llvm::Error readResources();
  void checkMovableTargets();

  /// The extent of the table at \p Offset from the header that the next
  /// table in the header's order closes, or the file's end.
  Extent tableAt(uint16_t Offset) const;

  FileBytes File;
  Module Result;
  uint64_t Header = 0;
  uint16_t SegmentCount = 0;
  uint16_t ModuleCount = 0;
  // The header's tables, by their offsets from it.
  uint16_t EntryTable = 0;
  uint16_t EntryTableBytes = 0;
  uint16_t SegmentTable = 0;
  uint16_t ResourceTable = 0;
  uint16_t ResidentNames = 0;
  uint16_t ModuleTable = 0;
  uint16_t ImportedNames = 0;
  uint32_t NonResidentNames = 0;
  uint16_t NonResidentBytes = 0;
  // What the module's relocations ask together (limits::loader).
  uint64_t RelocationRecords = 0;
  uint64_t ChainLocations = 0;
  // The locations of the chain being read, by their offsets in a segment.
  llvm::BitVector Seen = llvm::BitVector(kFullSegmentBytes);
};

Extent Parser::tableAt(uint16_t Offset) const {
  // The tables follow the header in this order; each ends where the next
  // that lies beyond it begins.
  uint64_t End = File.size();
  for (const uint16_t Next : {SegmentTable, ResourceTable, ResidentNames,
                              ModuleTable, ImportedNames, EntryTable})
    if (Next > Offset)
      End = std::min<uint64_t>(End, Header + Next);
  return {Header + Offset, std::max<uint64_t>(End, Header + Offset)};
}

llvm::Error Parser::readHeader() {
  auto At = newHeader(File);
  if (!At)
    return At.takeError();
  Header = *At;
  Result.HeaderOffset = static_cast<uint32_t>(Header);
  Result.LinkerVersion = File.byte(Header + kLinkerVersionAt);
  Result.LinkerRevision = File.byte(Header + kLinkerRevisionAt);
  EntryTable = File.word(Header + kEntryTableAt);
  EntryTableBytes = File.word(Header + kEntryTableBytesAt);
  Result.Flags = File.word(Header + kFlagsAt);
  Result.AutoDataSegment = File.word(Header + kAutoDataAt);
  Result.HeapBytes = File.word(Header + kHeapAt);
  Result.StackBytes = File.word(Header + kStackAt);
  Result.EntryOffset = File.word(Header + kEntryPointAt);
  Result.EntrySegment = File.word(Header + kEntryPointAt + 2);
  Result.StackOffset = File.word(Header + kInitialStackAt);
  Result.StackSegment = File.word(Header + kInitialStackAt + 2);
  SegmentCount = File.word(Header + kSegmentCountAt);
  ModuleCount = File.word(Header + kModuleCountAt);
  NonResidentBytes = File.word(Header + kNonResidentBytesAt);
  SegmentTable = File.word(Header + kSegmentTableAt);
  ResourceTable = File.word(Header + kResourceTableAt);
  ResidentNames = File.word(Header + kResidentNamesAt);
  ModuleTable = File.word(Header + kModuleTableAt);
  ImportedNames = File.word(Header + kImportedNamesAt);
  NonResidentNames = File.dword(Header + kNonResidentNamesAt);
  const uint16_t Shift = File.word(Header + kAlignShiftAt);
  Result.AlignShift = Shift ? Shift : kDefaultAlignShift;
  if (Result.AlignShift >= kAlignShiftBits)
    return failure("the alignment shift " + llvm::Twine(Result.AlignShift) +
                   " moves every sector past a 32-bit file offset");
  Result.System =
      static_cast<TargetSystem>(File.byte(Header + kTargetSystemAt));
  Result.OtherFlags = File.byte(Header + kOtherFlagsAt);
  Result.WindowsVersion = File.word(Header + kWindowsVersionAt);
  return llvm::Error::success();
}

llvm::Error Parser::readSegments() {
  const uint64_t Table = Header + SegmentTable;
  if (!File.holds(Table, uint64_t(SegmentCount) * kSegmentEntryBytes))
    return failure("the segment table's " + llvm::Twine(SegmentCount) +
                   " entries at " + hex(Table) + " run past the file's end");
  Result.Segments.resize(SegmentCount);
  for (unsigned I = 0; I < SegmentCount; ++I) {
    const uint64_t At = Table + uint64_t(I) * kSegmentEntryBytes;
    Segment &Seg = Result.Segments[I];
    const uint16_t Sector = File.word(At);
    const uint16_t Length = File.word(At + 2);
    Seg.Flags = File.word(At + 4);
    const uint16_t Allocation = File.word(At + 6);
    Seg.MinAlloc = Allocation ? Allocation : kFullSegmentBytes;
    if (!Sector) {
      if (Seg.Flags & segment_flags::Relocations)
        Seg.Problem = "it has relocations but no bytes in the file";
      continue;
    }
    const uint64_t Offset = uint64_t(Sector) << Result.AlignShift;
    const uint32_t Bytes = Length ? Length : kFullSegmentBytes;
    if (Offset > UINT32_MAX) {
      Seg.Problem = ("its bytes at " + llvm::Twine(hex(Offset)) +
                     " lie past any 32-bit file offset")
                        .str();
      continue;
    }
    // As the table states it, whether or not the file holds the bytes.
    Seg.FileOffset = static_cast<uint32_t>(Offset);
    Seg.FileBytes = Bytes;
    if (!File.holds(Offset, Bytes)) {
      Seg.Problem = ("its " + llvm::Twine(Bytes) + " bytes at " + hex(Offset) +
                     " lie past the file's end " + hex(File.size()))
                        .str();
      continue;
    }
    if (Seg.Flags & segment_flags::Relocations)
      if (auto Error = readRelocations(I + 1, Seg))
        return Error;
  }
  return llvm::Error::success();
}

llvm::Error Parser::readRelocations(unsigned Number, Segment &Seg) {
  // The records follow the segment's bytes: their count, then each.
  const uint64_t At = uint64_t(Seg.FileOffset) + Seg.FileBytes;
  if (!File.holds(At, 2)) {
    Seg.Problem = (llvm::Twine("its relocation count at ") + hex(At) +
                   " lies past the file's end")
                      .str();
    return llvm::Error::success();
  }
  const uint16_t Count = File.word(At);
  if (!File.holds(At + 2, uint64_t(Count) * kRelocationBytes)) {
    Seg.Problem = ("its " + llvm::Twine(Count) + " relocation records at " +
                   hex(At + 2) + " run past the file's end")
                      .str();
    return llvm::Error::success();
  }
  // Segments may share their bytes and records: the module's total bounds
  // what the reading asks.
  RelocationRecords += Count;
  if (RelocationRecords > limits::loader::kMaxNERelocationRecords)
    return failure("segment " + llvm::Twine(Number) +
                   " brings the module's "
                   "relocation records past " +
                   llvm::Twine(limits::loader::kMaxNERelocationRecords));
  Seg.Relocations.resize(Count);
  for (unsigned I = 0; I < Count; ++I) {
    Relocation &Reloc = Seg.Relocations[I];
    readRelocation(At + 2 + uint64_t(I) * kRelocationBytes, Reloc);
    if (auto Error = readChain(Seg, Reloc))
      return Error;
  }
  return llvm::Error::success();
}

void Parser::readRelocation(uint64_t At, Relocation &Reloc) {
  Reloc.Source = static_cast<SourceType>(File.byte(At));
  Reloc.Flags = File.byte(At + 1);
  Reloc.Target = static_cast<TargetKind>(Reloc.Flags & kTargetKindMask);
  Reloc.Additive = Reloc.Flags & kAdditiveFlag;
  Reloc.Locations.push_back(File.word(At + 2));
  const auto Problem = [&](const llvm::Twine &Why) {
    if (Reloc.Problem.empty())
      Reloc.Problem = Why.str();
  };
  if (sourceTypeName(Reloc.Source).empty())
    Problem("it writes a kind of value the format does not define, " +
            hex(unsigned(Reloc.Source)));
  if (Reloc.Flags & ~(kTargetKindMask | kAdditiveFlag))
    Problem("its flags " + hex(Reloc.Flags) +
            " set bits the format does not define");
  switch (Reloc.Target) {
  case TargetKind::Internal: {
    Reloc.Segment = File.byte(At + 4);
    const uint16_t Value = File.word(At + 6);
    if (Reloc.Segment == kMovableTarget) {
      Reloc.MovableEntry = Value;
      break;
    }
    Reloc.Offset = Value;
    if (!Reloc.Segment || Reloc.Segment > SegmentCount)
      Problem("it targets segment " + llvm::Twine(unsigned(Reloc.Segment)) +
              " of " + llvm::Twine(SegmentCount));
    break;
  }
  case TargetKind::ImportOrdinal:
  case TargetKind::ImportName: {
    Reloc.Module = File.word(At + 4);
    if (!Reloc.Module || Reloc.Module > ModuleCount)
      Problem("it imports from module " + llvm::Twine(Reloc.Module) + " of " +
              llvm::Twine(ModuleCount));
    if (Reloc.Target == TargetKind::ImportOrdinal) {
      Reloc.Ordinal = File.word(At + 6);
      break;
    }
    auto Name =
        countedString(File, tableAt(ImportedNames),
                      Header + ImportedNames + File.word(At + 6), "its name");
    if (Name)
      Reloc.Name = std::move(*Name);
    else
      Problem(llvm::toString(Name.takeError()));
    break;
  }
  case TargetKind::OSFixup:
    Reloc.FixupType = File.word(At + 4);
    break;
  }
}

llvm::Error Parser::readChain(const Segment &Seg, Relocation &Reloc) {
  // Every location the record patches lies in the segment's bytes, with
  // its link to the next where it is a chain's.
  const unsigned Width = std::max(sourceTypeBytes(Reloc.Source), 1u);
  const unsigned Read =
      Reloc.Additive ? Width : std::max(Width, kChainLinkBytes);
  const auto Fits = [&](uint16_t Location) {
    return uint32_t(Location) + Read <= Seg.FileBytes;
  };
  const auto Problem = [&](const llvm::Twine &Why) {
    if (Reloc.Problem.empty())
      Reloc.Problem = Why.str();
    return llvm::Error::success();
  };
  const auto Count = [&]() -> llvm::Error {
    if (++ChainLocations > limits::loader::kMaxNEChainLocations)
      return failure("the module's relocations patch more than " +
                     llvm::Twine(limits::loader::kMaxNEChainLocations) +
                     " locations");
    return llvm::Error::success();
  };
  const uint16_t First = Reloc.Locations.front();
  if (auto Error = Count())
    return Error;
  if (!Fits(First))
    return Problem("its location " + hex(First) + " leaves the segment's " +
                   llvm::Twine(Seg.FileBytes) + " bytes in the file");
  if (Reloc.Additive)
    return llvm::Error::success();
  if (Seg.Flags & segment_flags::Iterated)
    return Problem("its chain would link through an iterated segment's "
                   "bytes, which are not the segment's own");
  // A chain's targets lie in its segment and end with -1: a location seen
  // again would never end it.
  Seen.set(First);
  const llvm::scope_exit Forget([&] {
    for (const uint16_t Location : Reloc.Locations)
      Seen.reset(Location);
  });
  for (uint16_t Location = First;;) {
    const uint16_t Next = File.word(uint64_t(Seg.FileOffset) + Location);
    if (Next == kChainEnd)
      return llvm::Error::success();
    if (!Fits(Next))
      return Problem("its chain links " + hex(Next) + " from " + hex(Location) +
                     ", past the segment's " + llvm::Twine(Seg.FileBytes) +
                     " bytes in the file");
    if (Seen.test(Next))
      return Problem("its chain links " + hex(Next) + " from " + hex(Location) +
                     " a second time");
    if (auto Error = Count())
      return Error;
    Seen.set(Next);
    Reloc.Locations.push_back(Next);
    Location = Next;
  }
}

llvm::Error Parser::readModuleReferences() {
  const uint64_t Table = Header + ModuleTable;
  if (!File.holds(Table, uint64_t(ModuleCount) * 2))
    return failure("the module reference table's " + llvm::Twine(ModuleCount) +
                   " entries at " + hex(Table) + " run past the file's end");
  const Extent Names = tableAt(ImportedNames);
  for (unsigned I = 0; I < ModuleCount; ++I) {
    auto Name = countedString(File, Names,
                              Header + ImportedNames + File.word(Table + 2 * I),
                              "module reference " + llvm::Twine(I + 1));
    if (!Name)
      return Name.takeError();
    Result.ModuleReferences.push_back(std::move(*Name));
  }
  return llvm::Error::success();
}

llvm::Error Parser::readEntries() {
  const uint64_t Begin = Header + EntryTable;
  if (!File.holds(Begin, EntryTableBytes))
    return failure("the entry table's " + llvm::Twine(EntryTableBytes) +
                   " bytes at " + hex(Begin) + " run past the file's end");
  const uint64_t End = Begin + EntryTableBytes;
  uint32_t Ordinal = 1;
  for (uint64_t At = Begin; At < End;) {
    const uint8_t Count = File.byte(At);
    if (!Count)
      break;
    if (End - At < 2)
      return failure("the entry table's bundle at " + hex(At) +
                     " has no kind before " + hex(End));
    const uint8_t Kind = File.byte(At + 1);
    At += 2;
    if (Kind == kUnusedBundle) {
      Ordinal += Count;
      continue;
    }
    const unsigned Bytes =
        Kind == kMovableBundle ? kMovableEntryBytes : kFixedEntryBytes;
    if (uint64_t(Count) * Bytes > End - At)
      return failure("the entry table's bundle of " +
                     llvm::Twine(unsigned(Count)) + " entries at " +
                     hex(At - 2) + " runs past its end " + hex(End));
    for (unsigned I = 0; I < Count; ++I, ++Ordinal, At += Bytes) {
      if (Ordinal > UINT16_MAX)
        return failure("the entry table numbers more than " +
                       llvm::Twine(UINT16_MAX) + " ordinals");
      Entry E;
      E.Ordinal = static_cast<uint16_t>(Ordinal);
      E.Flags = File.byte(At);
      if (Kind == kMovableBundle) {
        // The INT 3Fh the format puts before the segment is the loader's
        // own, not the entry's.
        E.Segment = File.byte(At + 3);
        E.Offset = File.word(At + 4);
        E.Movable = true;
      } else {
        if (Kind != kConstantBundle)
          E.Segment = Kind;
        E.Offset = File.word(At + 1);
      }
      Result.Entries.push_back(std::move(E));
    }
  }
  return llvm::Error::success();
}

llvm::Error Parser::readEntryNames() {
  std::map<uint16_t, Entry *> ByOrdinal;
  for (Entry &E : Result.Entries)
    ByOrdinal[E.Ordinal] = &E;
  const auto Name = [&](NameTable &&Table, bool Resident) {
    for (auto &[Text, Ordinal] : Table.Names) {
      const auto Found = ByOrdinal.find(Ordinal);
      if (Found == ByOrdinal.end()) {
        Result.UnboundNames.push_back({std::move(Text), Ordinal, Resident});
        continue;
      }
      // The resident table's name stands where both name an ordinal.
      if (!Found->second->Name.empty() && Found->second->ResidentName)
        continue;
      Found->second->Name = std::move(Text);
      Found->second->ResidentName = Resident;
    }
  };
  auto Resident = readNames(File, tableAt(ResidentNames), "resident name");
  if (!Resident)
    return Resident.takeError();
  Result.Name = Resident->First;
  Name(std::move(*Resident), true);
  if (!NonResidentBytes)
    return llvm::Error::success();
  if (!File.holds(NonResidentNames, NonResidentBytes))
    return failure("the non-resident name table's " +
                   llvm::Twine(NonResidentBytes) + " bytes at " +
                   hex(NonResidentNames) + " run past the file's end");
  auto NonResident = readNames(
      File, {NonResidentNames, uint64_t(NonResidentNames) + NonResidentBytes},
      "non-resident name");
  if (!NonResident)
    return NonResident.takeError();
  Result.Description = NonResident->First;
  Name(std::move(*NonResident), false);
  return llvm::Error::success();
}

llvm::Error Parser::readResources() {
  // An OS/2 module's resources are its last segments, which the segment
  // table lists; only a Windows one has this directory.
  if (Result.System == TargetSystem::OS2 || ResourceTable == ResidentNames)
    return llvm::Error::success();
  const Extent Table = tableAt(ResourceTable);
  if (Table.End - Table.Begin < 2)
    return failure("the resource table at " + hex(Table.Begin) +
                   " has no alignment shift");
  const uint16_t Shift = File.word(Table.Begin);
  if (Shift >= kAlignShiftBits)
    return failure("the resource alignment shift " + llvm::Twine(Shift) +
                   " moves every resource past a 32-bit file offset");
  const auto Identified = [&](uint16_t Value, std::optional<uint16_t> &Id,
                              std::string &Name,
                              const llvm::Twine &What) -> llvm::Error {
    if (Value & kIntegerResource) {
      Id = Value & ~kIntegerResource;
      return llvm::Error::success();
    }
    auto Text = countedString(File, Table, Table.Begin + Value, What);
    if (!Text)
      return Text.takeError();
    Name = std::move(*Text);
    return llvm::Error::success();
  };
  for (uint64_t At = Table.Begin + 2;;) {
    if (Table.End - At < 2)
      return failure("the resource table at " + hex(Table.Begin) +
                     " ends before its last type");
    const uint16_t TypeValue = File.word(At);
    if (!TypeValue)
      return llvm::Error::success();
    if (Table.End - At < kResourceTypeBytes)
      return failure("the resource type at " + hex(At) +
                     " runs past its table's end " + hex(Table.End));
    const uint16_t Count = File.word(At + 2);
    At += kResourceTypeBytes;
    ResourceType Type;
    if (auto Error = Identified(TypeValue, Type.Id, Type.Name,
                                "the resource type name at " + hex(At)))
      return Error;
    if (uint64_t(Count) * kResourceEntryBytes > Table.End - At)
      return failure("the " + llvm::Twine(Count) + " resources at " + hex(At) +
                     " run past their table's end " + hex(Table.End));
    for (unsigned I = 0; I < Count; ++I, At += kResourceEntryBytes) {
      Resource Res;
      const uint64_t Offset = uint64_t(File.word(At)) << Shift;
      const uint64_t Length = uint64_t(File.word(At + 2)) << Shift;
      if (Offset > UINT32_MAX || Length > UINT32_MAX ||
          !File.holds(Offset, Length))
        return failure("the resource at " + hex(At) + " places " +
                       llvm::Twine(Length) + " bytes at " + hex(Offset) +
                       ", past the file's end " + hex(File.size()));
      Res.FileOffset = static_cast<uint32_t>(Offset);
      Res.FileBytes = static_cast<uint32_t>(Length);
      Res.Flags = File.word(At + 4);
      if (auto Error = Identified(File.word(At + 6), Res.Id, Res.Name,
                                  "the resource name at " + hex(At)))
        return Error;
      Type.Resources.push_back(std::move(Res));
    }
    Result.Resources.push_back(std::move(Type));
  }
}

void Parser::checkMovableTargets() {
  std::map<uint16_t, const Entry *> ByOrdinal;
  for (const Entry &E : Result.Entries)
    ByOrdinal[E.Ordinal] = &E;
  for (Segment &Seg : Result.Segments)
    for (Relocation &Reloc : Seg.Relocations)
      if (Reloc.MovableEntry && Reloc.Problem.empty()) {
        const auto Found = ByOrdinal.find(*Reloc.MovableEntry);
        if (Found == ByOrdinal.end() || !Found->second->Movable)
          Reloc.Problem =
              ("it targets ordinal " + llvm::Twine(*Reloc.MovableEntry) +
               ", which no movable entry has")
                  .str();
      }
}

llvm::Expected<Module> Parser::parse() {
  if (auto Error = readHeader())
    return std::move(Error);
  if (auto Error = readModuleReferences())
    return std::move(Error);
  if (auto Error = readEntries())
    return std::move(Error);
  if (auto Error = readSegments())
    return std::move(Error);
  if (auto Error = readEntryNames())
    return std::move(Error);
  // A resource directory the module's system may not lay out as Windows
  // does leaves the rest of the module readable.
  if (auto Error = readResources()) {
    Result.Resources.clear();
    Result.ResourceProblem = llvm::toString(std::move(Error));
  }
  checkMovableTargets();
  return std::move(Result);
}

} // namespace

llvm::StringRef targetSystemName(TargetSystem System) {
  switch (System) {
  case TargetSystem::Unknown:
    return "unknown";
  case TargetSystem::OS2:
    return "OS/2";
  case TargetSystem::Windows:
    return "Windows";
  case TargetSystem::EuropeanDOS4:
    return "European MS-DOS 4.x";
  case TargetSystem::Windows386:
    return "Windows 386";
  case TargetSystem::BOSS:
    return "Borland Operating System Services";
  }
  return "unknown";
}

llvm::StringRef sourceTypeName(SourceType Type) {
  switch (Type) {
  case SourceType::LowByte:
    return "low byte";
  case SourceType::Selector:
    return "selector";
  case SourceType::FarPointer:
    return "far pointer";
  case SourceType::Offset:
    return "offset";
  case SourceType::FarPointer48:
    return "48-bit far pointer";
  case SourceType::Offset32:
    return "32-bit offset";
  }
  return {};
}

llvm::StringRef resourceTypeName(uint16_t Id) {
  switch (Id) {
  case 1:
    return "cursor";
  case 2:
    return "bitmap";
  case 3:
    return "icon";
  case 4:
    return "menu";
  case 5:
    return "dialog";
  case 6:
    return "string table";
  case 7:
    return "font directory";
  case 8:
    return "font";
  case 9:
    return "accelerators";
  case 10:
    return "data";
  case 11:
    return "message table";
  case 12:
    return "cursor group";
  case 14:
    return "icon group";
  case 15:
    return "name table";
  case 16:
    return "version";
  case 17:
    return "dialog include";
  default:
    return {};
  }
}

unsigned sourceTypeBytes(SourceType Type) {
  switch (Type) {
  case SourceType::LowByte:
    return 1;
  case SourceType::Selector:
  case SourceType::Offset:
    return 2;
  case SourceType::FarPointer:
  case SourceType::Offset32:
    return 4;
  case SourceType::FarPointer48:
    return 6;
  }
  return 0;
}

bool hasNEHeader(llvm::ArrayRef<uint8_t> Bytes) {
  const FileBytes File(Bytes);
  if (!File.holds(0, kDOSHeaderBytes) || File.word(0) != kDOSSignature)
    return false;
  const uint32_t Header = File.dword(kNewHeaderOffsetAt);
  return File.holds(Header, 2) && File.word(Header) == kNESignature;
}

llvm::Expected<TargetSystem> readTargetSystem(llvm::ArrayRef<uint8_t> Bytes) {
  const FileBytes File(Bytes);
  auto Header = newHeader(File);
  if (!Header)
    return Header.takeError();
  return static_cast<TargetSystem>(File.byte(*Header + kTargetSystemAt));
}

llvm::Expected<Module> parseModule(llvm::ArrayRef<uint8_t> Bytes) {
  return Parser(Bytes).parse();
}

} // namespace neverd::ne
