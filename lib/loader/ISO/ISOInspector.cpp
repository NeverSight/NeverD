//===- ISOInspector.cpp - Object Inspector report of ISO 9660 images ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The files of an ISO 9660 volume, as a PlayStation disc or any other
/// holds them, for the Object Inspector: each entry of the tree by its path,
/// with its size, its first sector, where its data starts in the image and
/// what its record says it holds; and the bytes of one file for extraction.
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"

#include "neverd/loader/ISO/ISO9660.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/PSX/PSXDisc.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/ErrorHandling.h"

#include <string>
#include <vector>

using namespace llvm;

namespace neverd::object {
namespace {

StringRef profileOf(iso9660::Layout L) {
  switch (L) {
  case iso9660::Layout::Cooked:
    return "iso9660";
  case iso9660::Layout::RawMode1:
    return "raw-mode1";
  case iso9660::Layout::RawMode2:
    return "raw-mode2";
  }
  llvm_unreachable("an unknown sector layout");
}

// What the entry's record says it holds.
std::string kindOf(const iso9660::Entry &E) {
  if (E.Directory)
    return "Directory";
  const uint16_t Attributes = E.XAAttributes.value_or(0);
  if (Attributes & iso9660::xa::Audio)
    return "CD-DA audio track";
  if (E.MoreExtents)
    return "File whose data goes on in the next record";
  if (E.Continued)
    return "Later part of a file an earlier record begins";
  const bool Interleaved =
      E.Interleaved || (Attributes & iso9660::xa::Interleaved);
  if (Attributes & iso9660::xa::Form2)
    return Interleaved ? "Interleaved CD-ROM XA Form 2 file (audio or video)"
                       : "CD-ROM XA Form 2 file (audio or video)";
  return Interleaved ? "Interleaved file" : "File";
}

Error failed(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

} // namespace

Error inspectISO9660(StringRef File, Report &Out) {
  const ArrayRef<uint8_t> Bytes = arrayRefFromStringRef(File);
  Expected<iso9660::Disc> Disc = iso9660::Disc::open(Bytes);
  if (!Disc)
    return Disc.takeError();
  const bool PlayStation = Disc->system() == "PLAYSTATION";
  Out.Summary["format"] = PlayStation ? "psx-disc" : "iso9660";
  Out.Summary["profile"] = profileOf(Disc->layout());
  Out.Summary["file_kind"] = "container";
  Out.Summary["system"] = Disc->system().str();
  Out.Summary["volume"] = Disc->volume().str();
  if (PlayStation) {
    if (Expected<psx::DiscBoot> Boot = psx::findDiscBoot(Bytes)) {
      Out.Summary["boot"] = Boot->Path;
      Out.Summary["console"] =
          Boot->Console == 2 ? "playstation2" : "playstation";
    } else {
      Out.diagnostic("disc.boot_unresolved", toString(Boot.takeError()));
    }
  }
  Out.tables({{"files", "Files"}});
  if (!Out.wants("files"))
    return Error::success();
  const iso9660::Listing Tree = Disc->walk(limits::loader::kMaxDiscEntries);
  for (const std::string &Problem : Tree.Problems)
    Out.diagnostic("disc.entries_unlisted", Problem);
  uint64_t Index = 0;
  for (const iso9660::Listing::Item &Item : Tree.Items) {
    if (Out.stopped())
      return Error::success();
    const iso9660::Entry &E = Item.File;
    Field Row{"disc.file." + std::to_string(Index), Item.Path,
              E.Directory ? std::string() : hex(E.Size),
              kindOf(E) + ", sector " + std::to_string(E.Extent)};
    Row.Evidence = json::Object{{"index", Index++},
                                {"sector", E.Extent},
                                {"size", E.Size},
                                {"data_offset", Disc->dataOffset(E.Extent)}};
    if (E.XAAttributes)
      Row.Evidence["xa_attributes"] = hex(*E.XAAttributes);
    if (E.Directory) {
      Row.Status = "directory";
    } else if (Error Why = Disc->readable(E)) {
      // A stream of CD-ROM XA sectors is kept as their bodies.
      consumeError(std::move(Why));
      if (Error Sectors = Disc->sectorsReadable(E)) {
        Row.Evidence["extract_refused"] = toString(std::move(Sectors));
      } else {
        Row.Evidence["extract_member"] = Item.Path;
        Row.Evidence["extract_format"] = "sector bodies of 2336 bytes";
      }
    } else {
      Row.Evidence["extract_member"] = Item.Path;
    }
    if (std::optional<ArrayRef<uint8_t>> Data = Disc->span(E);
        Data && !E.Directory)
      Row.Encoding = Out.fileSpan(Data->data(), Data->size());
    Out.add(std::move(Row));
  }
  return Error::success();
}

Expected<StringRef> extractISO9660File(StringRef File,
                                       const json::Value &Member,
                                       std::vector<uint8_t> &Copy) {
  const ArrayRef<uint8_t> Bytes = arrayRefFromStringRef(File);
  Expected<iso9660::Disc> Disc = iso9660::Disc::open(Bytes);
  if (!Disc)
    return Disc.takeError();
  iso9660::Entry Chosen;
  if (const std::optional<int64_t> Index = Member.getAsInteger()) {
    // The entry the files table lists at that index.
    const iso9660::Listing Tree = Disc->walk(limits::loader::kMaxDiscEntries);
    if (*Index < 0 || uint64_t(*Index) >= Tree.Items.size())
      return failed("The files table lists no entry " + Twine(*Index));
    Chosen = Tree.Items[*Index].File;
  } else if (const std::optional<StringRef> Path = Member.getAsString()) {
    Expected<iso9660::Entry> Found = Disc->find(*Path);
    if (!Found)
      return Found.takeError();
    Chosen = std::move(*Found);
  } else {
    return failed("Choose a disc image's file by its path or its index in "
                  "the files table");
  }
  if (Error Why = Disc->readable(Chosen)) {
    // A stream of CD-ROM XA sectors is kept as their bodies.
    consumeError(std::move(Why));
    Expected<std::vector<uint8_t>> Sectors =
        Disc->readSectors(Chosen, limits::loader::kMaxDiscFileBytes);
    if (!Sectors)
      return Sectors.takeError();
    Copy = std::move(*Sectors);
    return toStringRef(Copy);
  }
  if (std::optional<ArrayRef<uint8_t>> Data = Disc->span(Chosen))
    return toStringRef(*Data);
  Expected<std::vector<uint8_t>> Read =
      Disc->read(Chosen, limits::loader::kMaxDiscFileBytes);
  if (!Read)
    return Read.takeError();
  Copy = std::move(*Read);
  return toStringRef(Copy);
}

} // namespace neverd::object
