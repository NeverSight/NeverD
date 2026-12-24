//===- XboxDiscInspector.cpp - Object Inspector report of Xbox discs ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The files of an original Xbox disc's XDVDFS volume for the Object
/// Inspector: each entry of the tree by its path, with its size, its first
/// sector and where its bytes lie in the image; and the bytes of one file
/// for extraction.
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/XBE/XboxDisc.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <string>

using namespace llvm;

namespace neverd::object {
namespace {

Error failed(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

// A path as the tree compares it: parted by '/' from the root, without
// case.
std::string pathKey(StringRef Path) {
  std::string Key;
  for (char C : Path)
    Key.push_back(C == '\\' ? '/' : toLower(C));
  if (Key.empty() || Key.front() != '/')
    Key.insert(Key.begin(), '/');
  return Key;
}

} // namespace

Error inspectXboxDisc(StringRef File, Report &Out) {
  const ArrayRef<uint8_t> Bytes = arrayRefFromStringRef(File);
  Expected<xbe::DiscListing> Tree =
      xbe::listXboxDisc(Bytes, limits::loader::kMaxDiscEntries);
  if (!Tree)
    return Tree.takeError();
  Out.Summary["format"] = "xbox-disc";
  Out.Summary["profile"] = "xdvdfs";
  Out.Summary["file_kind"] = "container";
  Out.Summary["volume_offset"] = hex(Tree->VolumeOffset);
  Out.tables({{"files", "Files"}});
  if (!Out.wants("files"))
    return Error::success();
  for (const std::string &Problem : Tree->Problems)
    Out.diagnostic("disc.entries_unlisted", Problem);
  uint64_t Index = 0;
  for (const xbe::DiscListing::Item &Item : Tree->Items) {
    if (Out.stopped())
      return Error::success();
    const xbe::DiscFile &E = Item.File;
    Field Row{"disc.file." + std::to_string(Index), Item.Path,
              E.Directory ? std::string() : hex(E.Size),
              std::string(E.Directory ? "Directory" : "File") + ", sector " +
                  std::to_string(E.Sector)};
    Row.Evidence = json::Object{
        {"index", Index++},
        {"sector", E.Sector},
        {"size", E.Size},
        {"data_offset", Tree->VolumeOffset + uint64_t(E.Sector) * 2048}};
    if (E.Directory) {
      Row.Status = "directory";
    } else if (Expected<ArrayRef<uint8_t>> Data =
                   xbe::xboxDiscFile(Bytes, Tree->VolumeOffset, E)) {
      Row.Encoding = Out.fileSpan(Data->data(), Data->size());
      Row.Evidence["extract_member"] = Item.Path;
    } else {
      Row.Evidence["extract_refused"] = toString(Data.takeError());
    }
    Out.add(std::move(Row));
  }
  return Error::success();
}

Expected<StringRef> extractXboxDiscFile(StringRef File,
                                        const json::Value &Member) {
  const ArrayRef<uint8_t> Bytes = arrayRefFromStringRef(File);
  Expected<xbe::DiscListing> Tree =
      xbe::listXboxDisc(Bytes, limits::loader::kMaxDiscEntries);
  if (!Tree)
    return Tree.takeError();
  const xbe::DiscListing::Item *Chosen = nullptr;
  if (const std::optional<int64_t> Index = Member.getAsInteger()) {
    if (*Index < 0 || uint64_t(*Index) >= Tree->Items.size())
      return failed("The files table lists no entry " + Twine(*Index));
    Chosen = &Tree->Items[*Index];
  } else if (const std::optional<StringRef> Path = Member.getAsString()) {
    const std::string Want = pathKey(*Path);
    const auto Found = find_if(Tree->Items, [&](const auto &Item) {
      return pathKey(Item.Path) == Want;
    });
    if (Found == Tree->Items.end())
      return failed("The disc holds no " + *Path);
    Chosen = &*Found;
  } else {
    return failed("Choose a disc image's file by its path or its index in "
                  "the files table");
  }
  Expected<ArrayRef<uint8_t>> Data =
      xbe::xboxDiscFile(Bytes, Tree->VolumeOffset, Chosen->File);
  if (!Data)
    return Data.takeError();
  return toStringRef(*Data);
}

} // namespace neverd::object
