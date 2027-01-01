//===- GameBoyAdvanceInspector.cpp - Cartridge fields and save IDs -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Show the same linear ROM that the raw loader can open. Save library IDs
/// are evidence in the program area, independent of the cartridge header.
///
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"
#include "GameBoyAdvance.h"

#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>

using namespace llvm;
namespace neverd::object {
namespace {

struct SaveLibrary {
  StringLiteral Prefix;
  StringLiteral Type;
};

constexpr SaveLibrary Libraries[] = {
#define NEVERD_GBA_SAVE_LIBRARY(Prefix, Type) {Prefix, Type},
#include "neverd/loader/Raw/RawFingerprints.def"
};

// Scan the ROM once, at the word alignment required by the library IDs.
// Most words can be ruled out from their first byte.
constexpr auto LibraryStarts = [] {
  std::array<uint8_t, UINT8_MAX + 1> Starts{};
  for (const auto &Library : Libraries)
    ++Starts[static_cast<uint8_t>(Library.Prefix.data()[0])];
  return Starts;
}();

// A word can start a library ID only if it shares every bit common
// to the prefixes. Compare bytes 1..4 so a uniform fill cannot
// satisfy the filter. Byte 0 is tested separately on a hit.
// Both sides use native byte order. Keep the full version check.
static_assert([] {
  for (const auto &Library : Libraries)
    if (Library.Prefix.size() <= sizeof(uint32_t))
      return false;
  return true;
}());
constexpr auto PrefixBits = [] {
  uint32_t All = UINT32_MAX;
  uint32_t Any = 0;
  for (const auto &Library : Libraries) {
    std::array<char, sizeof(uint32_t)> Start{};
    for (size_t I = 0; I < Start.size(); ++I)
      Start[I] = Library.Prefix.data()[I + 1];
    const auto Word = std::bit_cast<uint32_t>(Start);
    All &= Word;
    Any |= Word;
  }
  return std::pair{All | ~Any, All};
}();

using SaveBlock = std::array<uint32_t, gba::kSaveScanBlockWords>;
static_assert(gba::kSaveScanPollBytes % sizeof(SaveBlock) == 0);

bool mightContainID(const char *Data) {
  SaveBlock Words;
  std::memcpy(Words.data(), Data, sizeof(Words));
  unsigned Found = 0;
  for (const auto Word : Words)
    Found |= (Word & PrefixBits.first) == PrefixBits.second;
  return Found != 0;
}

Field segment(Report &Out, const gba::Region &Region, uint64_t FileOffset,
              bool Writable) {
  const auto VA = (Writable ? gba::kEWRAMBase : gba::kBase) + Region.Offset;
  const char *Access =
      Writable
          ? (Region.Executable ? "Read, write and execute" : "Read and write")
          : (Region.Executable ? "Read and execute" : "Read only");
  Field Row{"gba.segment." + Region.Name.str(), Region.Name.str(), hex(VA),
            Access};
  Out.storage(Row, FileOffset + Region.Offset, Region.Size);
  Out.target(Row, Coordinate::VA, VA, Region.Size);
  return Row;
}

} // namespace

void reportGameBoyAdvanceMapping(Report &Out, uint64_t FileOffset,
                                 const RawMapping &Mapping) {
  const bool RAM = Mapping.Header == RawHeader::GameBoyAdvanceMultiboot;
  Out.Summary["mapping_kind"] = RAM ? "gba-multiboot" : "gba-rom";
  Out.tables({{"segments", RAM ? "Multiboot Mapping" : "ROM Mapping"}});
  if (!Out.wants("segments"))
    return;
  const auto Add = [&](const gba::Region &Region) {
    auto Row = segment(Out, Region, FileOffset, RAM);
    Row.Evidence["writable"] = RAM;
    Row.Evidence["executable"] = Region.Executable;
    Out.add(std::move(Row));
  };
  if (RAM) {
    for (const auto &Region :
         gba::multibootRegions(Mapping.Size, Mapping.CodeOffset))
      Add(Region);
  } else {
    for (const auto &Region : gba::regions(Mapping.Size))
      Add(Region);
  }
}

/// Retain only the first complete ID for each prefix. A second copy of
/// an SDK string contributes no more evidence for the backing device.
bool GameBoyAdvanceInspector::scanLibraries(const Report &Out) {
  std::array<bool, std::size(Libraries)> Seen{};
  StringRef Inferred;
  auto Remaining = LibraryStarts;
  const auto Check = [&](size_t At, uint8_t &Count) {
    const StringRef Tail = File.drop_front(At);
    for (auto [Index, Library] : llvm::enumerate(Libraries)) {
      if (Seen[Index] || !Tail.starts_with(Library.Prefix))
        continue;
      const size_t Size = Library.Prefix.size() + gba::kLibraryVersionBytes;
      if (Tail.size() < Size || (Tail.size() > Size && Tail[Size] != '\0'))
        continue;
      const auto Version = Tail.slice(Library.Prefix.size(), Size);
      if (Version != "nnn" && !llvm::all_of(Version, llvm::isDigit))
        continue;
      Seen[Index] = true;
      --Count;
      if (Inferred.empty())
        Inferred = Library.Type;
      else if (Inferred != Library.Type)
        Inferred = "conflicting";
      Markers.push_back({Index, At, Size});
      break;
    }
  };
  for (size_t At = gba::kHeaderBytes; At < File.size();) {
    if ((At - gba::kHeaderBytes) % gba::kSaveScanPollBytes == 0 &&
        Out.stopped())
      return false;
    const size_t Left = File.size() - At;
    // Filter on bytes 1..4, so the final block needs one more byte
    // than its length. Check the tail directly, including any ID
    // that ends exactly at EOF.
    if (Left <= sizeof(SaveBlock) || mightContainID(File.data() + At + 1)) {
      const size_t Size = std::min(Left, sizeof(SaveBlock));
      for (size_t I = 0; I < Size; I += sizeof(uint32_t)) {
        auto &Count = Remaining[static_cast<uint8_t>(File[At + I])];
        if (Count)
          Check(At + I, Count);
      }
    }
    At += sizeof(SaveBlock);
  }
  SaveType = Inferred.empty() ? StringRef("unknown") : Inferred;
  return true;
}

std::optional<json::Object> GameBoyAdvanceInspector::inspect(Report &Out) {
  const auto Target = gba::resetTarget(arrayRefFromStringRef(File));
  if (!Target)
    return std::nullopt;
  const auto Text = [&](unsigned Begin, unsigned End) {
    return File.slice(Begin, End).rtrim(StringRef("\0 ", 2));
  };
  const auto Title = Text(gba::kTitle, gba::kGameCode);
  const auto Game = Text(gba::kGameCode, gba::kMakerCode);
  const auto Maker = Text(gba::kMakerCode, gba::kFixed);
  Out.Summary["format"] = "gba";
  Out.Summary["profile"] = "cartridge";
  Out.Summary["architecture"] = "arm";
  Out.Summary["file_kind"] = "image";
  Out.Summary["base_va"] = hex(gba::kBase);
  Out.Summary["entry_va"] = hex(gba::kBase);
  Out.Summary["reset_target_va"] = hex(*Target);
  // The report outlives the memory buffer and must own all file strings.
  Out.Summary["title"] = Title.str();
  Out.Summary["game_code"] = Game.str();
  Out.Summary["maker_code"] = Maker.str();
  Out.Summary["version"] = static_cast<uint8_t>(File[gba::kVersion]);
  Out.tables({{"headers", "Cartridge Header"},
              {"segments", "ROM Mapping"},
              {"save_libraries", "Save Library Evidence"}});
  if (SaveType.empty() && !scanLibraries(Out))
    return failure("cancelled", "Object inspection cancelled");
  Out.Summary["save_type"] = SaveType;
  if (Out.wants("save_libraries")) {
    for (const auto &[Index, At, Size] : Markers) {
      const auto &Library = Libraries[Index];
      Field Row{"gba.save." + Library.Prefix.str(), "Library ID",
                File.substr(At, Size).str(),
                "Aligned save library marker in the cartridge"};
      Row.Evidence["save_type"] = Library.Type;
      Out.storage(Row, At, Size);
      Out.target(Row, Coordinate::VA, gba::kBase + At, Size);
      Out.add(std::move(Row));
    }
  }
  constexpr auto ResetSize = branch::ArmInstructionBytes;
  if (Out.wants("headers")) {
    Field Entry{"gba.reset", "Reset branch", hex(*Target),
                "Destination of the first ARM instruction"};
    Out.storage(Entry, 0, ResetSize);
    Out.target(Entry, Coordinate::VA, *Target, ResetSize);
    Out.add(std::move(Entry));
    const auto Add = [&](StringRef ID, StringRef Name, StringRef Value,
                         unsigned Begin, unsigned End) {
      Field Row{"gba.header." + ID.str(), Name.str(), Value.str(),
                "Cartridge header field"};
      Out.storage(Row, Begin, End - Begin);
      Out.add(std::move(Row));
    };
    Add("title", "Title", Title, gba::kTitle, gba::kGameCode);
    Add("game", "Game code", Game, gba::kGameCode, gba::kMakerCode);
    Add("maker", "Maker code", Maker, gba::kMakerCode, gba::kFixed);
    const auto Byte = [&](StringRef ID, StringRef Name, unsigned At) {
      Add(ID, Name, hex(static_cast<uint8_t>(File[At])), At, At + 1);
    };
    Byte("fixed", "Fixed value", gba::kFixed);
    Byte("unit", "Main unit code", gba::kUnitCode);
    Byte("device", "Device type", gba::kDeviceType);
    Byte("version", "Software version", gba::kVersion);
    Byte("complement", "Complement check", gba::kComplement);
  }
  if (Out.wants("segments"))
    for (const auto &Region : gba::regions(File.size()))
      Out.add(segment(Out, Region, 0, false));
  return Out.finish();
}

} // namespace neverd::object
