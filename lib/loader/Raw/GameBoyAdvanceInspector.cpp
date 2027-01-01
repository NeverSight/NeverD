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

#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <array>
#include <cstddef>
#include <cstdint>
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
  std::array<bool, UINT8_MAX + 1> Starts{};
  for (const auto &Library : Libraries)
    Starts[static_cast<uint8_t>(Library.Prefix.data()[0])] = true;
  return Starts;
}();

/// Retain only the first complete ID for each prefix. A second copy of
/// an SDK string contributes no more evidence for the backing device.
void inspectSaveLibraries(StringRef File, Report &Out) {
  std::array<bool, std::size(Libraries)> Seen{};
  StringRef Inferred;
  for (size_t At = gba::kHeaderBytes; At < File.size();
       At += sizeof(uint32_t)) {
    if ((At - gba::kHeaderBytes) % gba::kSaveScanPollBytes == 0 &&
        Out.stopped())
      return;
    if (!LibraryStarts[static_cast<uint8_t>(File[At])])
      continue;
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
      if (Inferred.empty())
        Inferred = Library.Type;
      else if (Inferred != Library.Type)
        Inferred = "conflicting";
      if (Out.wants("save_libraries")) {
        Field Row{"gba.save." + Library.Prefix.str(), "Library ID",
                  Tail.take_front(Size).str(),
                  "Aligned save library marker in the cartridge"};
        Row.Evidence["save_type"] = Library.Type;
        Out.storage(Row, At, Size);
        Out.target(Row, Coordinate::VA, gba::kBase + At, Size);
        Out.add(std::move(Row));
      }
      break;
    }
  }
  Out.Summary["save_type"] = Inferred.empty() ? StringRef("unknown") : Inferred;
}

} // namespace

bool inspectGameBoyAdvance(StringRef File, Report &Out) {
  const auto Target = gba::resetTarget(arrayRefFromStringRef(File));
  if (!Target)
    return false;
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
  inspectSaveLibraries(File, Out);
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
  if (Out.wants("segments")) {
    for (const auto &Region : gba::regions(File.size())) {
      const auto VA = gba::kBase + Region.Offset;
      Field Row{"gba.segment." + Region.Name.str(), Region.Name.str(), hex(VA),
                Region.Executable ? "Read and execute" : "Read only"};
      Out.storage(Row, Region.Offset, Region.Size);
      Out.target(Row, Coordinate::VA, VA, Region.Size);
      Out.add(std::move(Row));
    }
  }
  return true;
}

} // namespace neverd::object
