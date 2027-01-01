//===- LinuxFileMutation.cpp - Guest file names and object lifetime
//--------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Explicit rename and unlink policies share stable regular-file identities.
///
//===----------------------------------------------------------------------===//

#include "LinuxFiles.h"
#include "LinuxTime.h"

#include "llvm/ADT/StringRef.h"

#include <map>
#include <string>
#include <utility>

namespace neverd::emulation::linux_model {
const std::string *LinuxFiles::fileIdentity(const std::string &Name) const {
  if (FileNames) {
    auto I = FileNames->find(Name);
    return I == FileNames->end() ? nullptr : &I->second;
  }
  auto I = Options->Files.find(Name);
  return I == Options->Files.end() ? nullptr : &I->first;
}

std::optional<std::string>
LinuxFiles::fileName(const std::string &Identity) const {
  if (!FileNames)
    return Options->Files.contains(Identity) ? std::optional(Identity)
                                             : std::nullopt;
  for (const auto &[Name, Object] : *FileNames)
    if (Object == Identity)
      return Name;
  return std::nullopt;
}

bool LinuxFiles::hasFileDescendant(const std::string &Prefix) const {
  const auto Has = [&](const auto &Files) {
    auto Next = Files.lower_bound(Prefix);
    return Next != Files.end() &&
           llvm::StringRef(Next->first).starts_with(Prefix);
  };
  return FileNames ? Has(*FileNames) : Has(Options->Files);
}

void LinuxFiles::forEachFilePath(
    const std::function<void(const std::string &)> &Visit) const {
  if (FileNames) {
    for (const auto &[Name, Object] : *FileNames)
      Visit(Name);
  } else {
    for (const auto &[Name, Bytes] : Options->Files)
      Visit(Name);
  }
}

bool LinuxFiles::hasDirectoryCursor(llvm::StringRef Parent) const {
  for (const auto &[FD, Description] : Descriptors)
    if (const auto *D = std::get_if<OpenDirectory>(Description.get());
        D && D->Offset && D->Path == Parent)
      return true;
  return false;
}

// The caller has checked that this object has one link and tracked
// metadata. Keep its key, bytes and write reservation for open descriptions.
void LinuxFiles::retireFileName(const std::string &Key, std::string Name,
                                LinuxTimespec Now) {
  auto &Object = mutableFile(Key);
  Object.Metadata->LinkCount = 0;
  Object.Metadata->ChangeTime = Now;
  Object.UnlinkedPath = std::move(Name);
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::unlinkPath(uint32_t DirectoryFD, uint64_t Address, uint32_t Flags,
                       ProcessResult &Result) {
  if (Flags)
    return unsupported(Result, "Linux unlinkat flags are unmodeled");
  auto Imported = readPath(Address);
  if (!Imported)
    return Imported.takeError();
  if (const auto *Error = std::get_if<uint32_t>(&*Imported))
    return std::optional<uint64_t>(uint64_t(0) - *Error);
  auto [Path, Error] =
      walkPath(std::get<std::string>(*Imported), DirectoryFD, Result);
  if (!Path)
    return Error;
  Path->Name = procPath(Path->Name);
  // Resolve the live namespace, including directories created by the guest.
  // An initial catalogue miss alone never licenses a fabricated ENOENT.
  switch (lookupPath(Path->Name, Path->RequiresDirectory)) {
  case PathKind::Missing:
    return std::optional<uint64_t>(uint64_t(0) - NoEntry);
  case PathKind::NotDirectory:
    return std::optional<uint64_t>(uint64_t(0) - NotDirectory);
  case PathKind::File:
    break;
  default:
    return unsupported(
        Result,
        "Linux unlink of an existing or unresolved object is unmodeled");
  }
  if (!Options->FileUnlinks)
    return unsupported(Result,
                       "Linux file unlink requires an explicit provider");
  const size_t Slash = Path->Name.rfind('/');
  const std::string Parent = Slash ? Path->Name.substr(0, Slash) : "/";
  if (!Options->FileUnlinks->Parents.contains(Parent))
    return unsupported(Result, "Linux file unlink parent is not granted");
  const std::string Key = *fileIdentity(Path->Name);
  const auto *File = fileMetadata(Key);
  const auto *Directory = directoryMetadata(Parent);
  if (!tracksFileMetadata(Key) || !File || !Directory || File->LinkCount != 1 ||
      File->Device != Directory->Device ||
      File->BlockSize != Directory->BlockSize ||
      Directory->Size < 3 * TmpfsDirectoryEntryBytes)
    return unsupported(Result, "Linux file unlink requires coherent tracked "
                               "single-link file and directory metadata");
  if ((metadataPermissions(*Directory) & 3) != 3 ||
      ((Directory->Mode & 01000) && Directory->UID != UserID &&
       File->UID != UserID))
    return unsupported(Result,
                       "Linux file unlink permission case is unmodeled");
  if (hasDirectoryCursor(Parent))
    return unsupported(Result, "Linux file unlink with an advanced parent "
                               "directory cursor is unmodeled");
  if (Options->DynamicProc)
    for (const auto &Mapping : Options->DynamicProc->Mappings)
      if (Mapping.Path == Path->Name || Mapping.Path == Key)
        return unsupported(
            Result, "Linux file unlink of a captured mapping is unmodeled");
  if (FileUnlinkCount >= Options->FileUnlinks->Limit)
    return unsupported(Result, "Linux file unlink reservation exhausted");
  if (!Clock)
    return unsupported(Result, "Linux file unlink requires a realtime clock");
  auto Now = Clock->read(ClockRealtime, Result);
  if (!Now)
    return std::optional<uint64_t>();

  // All refusal paths precede publication. Retire the name, retaining the
  // initial object key and its reservation. Persistent parent directories
  // survive removal of their last child, including their ancestor paths.
  std::map<std::string, std::string> Names;
  if (FileNames)
    Names = *FileNames;
  else
    for (const auto &[Name, Bytes] : Options->Files)
      Names.emplace(Name, Name);
  Names.erase(Path->Name);
  auto UpdatedDirectory = *Directory;
  UpdatedDirectory.Size -= TmpfsDirectoryEntryBytes;
  UpdatedDirectory.ModificationTime = UpdatedDirectory.ChangeTime = *Now;
  retireFileName(Key, std::move(Path->Name), *Now);
  DirectoryMetadata.insert_or_assign(Parent, UpdatedDirectory);
  FileNames = std::move(Names);
  ++FileUnlinkCount;
  return std::optional<uint64_t>(0);
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::renameFile(uint32_t OldDirectoryFD, uint64_t OldAddress,
                       uint32_t NewDirectoryFD, uint64_t NewAddress,
                       uint32_t Flags, ProcessResult &Result) {
  if (!Options->FileRenames)
    return unsupported(Result,
                       "Linux file rename requires an explicit provider");
  const bool Exchange = Flags & RenameExchange;
  if ((Flags & ~(RenameNoReplace | RenameExchange | RenameWhiteout)) ||
      (Exchange && Flags != RenameExchange))
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  if (Flags & RenameWhiteout)
    return unsupported(Result, "Linux rename whiteouts are unmodeled");
  auto OldImported = readPath(OldAddress);
  if (!OldImported)
    return OldImported.takeError();
  auto NewImported = readPath(NewAddress);
  if (!NewImported)
    return NewImported.takeError();
  // As with filename_parentat, check the old parent before the new one.
  const auto *OldText = std::get_if<std::string>(&*OldImported);
  const auto *NewText = std::get_if<std::string>(&*NewImported);
  if (!OldText || !NewText)
    return unsupported(Result, "Linux file rename pathname case is unmodeled");
  auto [Old, OldError] = walkPath(*OldText, OldDirectoryFD, Result);
  if (!Old)
    return OldError;
  auto [New, NewError] = walkPath(*NewText, NewDirectoryFD, Result);
  if (!New)
    return NewError;
  if (Old->RequiresDirectory || New->RequiresDirectory)
    return unsupported(Result, "Linux file rename pathname case is unmodeled");
  const auto ParentOf = [](const std::string &Name) {
    const auto Slash = Name.rfind('/');
    return Slash ? Name.substr(0, Slash) : std::string("/");
  };
  const std::string Parent = ParentOf(Old->Name);
  if (Parent != ParentOf(New->Name) ||
      !Options->FileRenames->Parents.contains(Parent))
    return unsupported(Result,
                       "Linux file rename requires the same granted directory");
  const auto Source = lookupPath(Old->Name);
  if (Source == PathKind::Missing && Options->FileRenames->ReplaceExisting)
    return std::optional<uint64_t>(uint64_t(0) - NoEntry);
  if (Source != PathKind::File)
    return unsupported(Result, "Linux file rename requires a regular source "
                               "in the same granted directory");
  const auto Target = lookupPath(New->Name);
  if (Target != PathKind::Missing && Target != PathKind::File)
    return unsupported(Result, "Linux file rename target is unmodeled");
  const bool Exists = Target == PathKind::File;
  if (Exists && (Flags & RenameNoReplace))
    return std::optional<uint64_t>(uint64_t(0) - AlreadyExists);
  if (!Exists && Exchange)
    return std::optional<uint64_t>(uint64_t(0) - NoEntry);
  if (Exists && !Options->FileRenames->ReplaceExisting)
    return unsupported(Result, "Linux file rename requires an absent name "
                               "unless replacement is enabled");
  const std::string Key = *fileIdentity(Old->Name);
  const auto *Other = Exists ? fileIdentity(New->Name) : nullptr;
  const auto *Directory = directoryMetadata(Parent);
  const auto Tracked = [&](const std::string &Identity) {
    const auto *M = fileMetadata(Identity);
    return tracksFileMetadata(Identity) && M && M->LinkCount == 1 &&
           M->Device == Directory->Device &&
           M->BlockSize == Directory->BlockSize;
  };
  if (!Directory || !Tracked(Key) || (Other && !Tracked(*Other)))
    return unsupported(Result, "Linux file rename requires coherent tracked "
                               "file and directory metadata");
  if (Other && Old->Name == New->Name)
    return std::optional<uint64_t>(0);
  if (Other &&
      (*Other == Key || Directory->Size < 4 * TmpfsDirectoryEntryBytes))
    return unsupported(Result, "Linux file rename requires distinct entries");
  if ((metadataPermissions(*Directory) & 3) != 3 ||
      ((Directory->Mode & 01000) && Directory->UID != UserID &&
       (fileMetadata(Key)->UID != UserID ||
        (Other && fileMetadata(*Other)->UID != UserID))))
    return unsupported(Result,
                       "Linux file rename permission case is unmodeled");
  if (hasDirectoryCursor(Parent))
    return unsupported(Result, "Linux file rename with an advanced parent "
                               "directory cursor is unmodeled");
  if (Options->DynamicProc)
    for (const auto &M : Options->DynamicProc->Mappings)
      if (M.Path == Old->Name || M.Path == Key || M.Path == New->Name ||
          (Other && M.Path == *Other))
        return unsupported(
            Result,
            "Linux file rename of captured mapping identities is unmodeled");
  if (FileRenameCount >= Options->FileRenames->Limit)
    return unsupported(Result, "Linux file rename reservation exhausted");
  if (!Clock)
    return unsupported(Result, "Linux file rename requires a realtime clock");
  auto Now = Clock->read(ClockRealtime, Result);
  if (!Now)
    return std::optional<uint64_t>();

  // Stage the complete binding map before publishing a move. File contents,
  // open cursors and write reservations remain attached to the original key.
  std::map<std::string, std::string> Names;
  if (FileNames)
    Names = *FileNames;
  else
    for (const auto &[Name, Bytes] : Options->Files)
      Names.emplace(Name, Name);
  if (Exchange)
    Names.at(Old->Name) = *Other;
  else
    Names.erase(Old->Name);
  Names.insert_or_assign(New->Name, Key);
  auto UpdatedDirectory = *Directory;
  UpdatedDirectory.ModificationTime = UpdatedDirectory.ChangeTime = *Now;
  if (Exchange) {
    mutableFile(*Other).Metadata->ChangeTime = *Now;
  } else if (Other) {
    // shmem_rename removes one directory entry when the target existed.
    retireFileName(*Other, std::move(New->Name), *Now);
    UpdatedDirectory.Size -= TmpfsDirectoryEntryBytes;
  }
  mutableFile(Key).Metadata->ChangeTime = *Now;
  DirectoryMetadata.insert_or_assign(Parent, UpdatedDirectory);
  FileNames = std::move(Names);
  ++FileRenameCount;
  return std::optional<uint64_t>(0);
}

} // namespace neverd::emulation::linux_model
