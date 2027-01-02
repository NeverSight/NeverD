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
#include "llvm/Support/Endian.h"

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

bool LinuxFiles::enforceFileMode(const std::string &Identity) const {
  if (CreatedFileLimits.contains(Identity))
    return true;
  // Metadata captured with an input file does not by itself grant or
  // restrict access. After chmod, new accesses observe the guest's mode.
  auto I = MutableFiles.find(Identity);
  return I != MutableFiles.end() && I->second.ModeSet;
}

std::optional<uint64_t> LinuxFiles::changeMode(const std::string &Key,
                                               bool Directory, uint32_t Mode,
                                               ProcessResult &Result) {
  const auto *Previous = Directory ? directoryMetadata(Key) : fileMetadata(Key);
  if (!Previous || (!Directory && !tracksFileMetadata(Key)))
    return unsupported(Result, "chmod requires tracked tmpfs metadata");
  if (Previous->UID != UserID)
    return uint64_t(0) - PermissionDenied;

  Mode &= FilePermissionMask;
  if ((Mode & 02000) && !metadataGroup(Previous->GID))
    Mode &= ~02000u;
  if (!Directory) {
    auto I = MutableFiles.find(Key);
    if (I != MutableFiles.end() && (I->second.Seals.value_or(0) & SealExec) &&
        ((Mode ^ Previous->Mode) & 0111))
      return uint64_t(0) - PermissionDenied;
    // Tracked regular files have no set-ID writeback or capability model.
    if (Mode & 06000)
      return unsupported(Result, "set-ID regular file modes are unmodeled");
  }
  if (!Clock)
    return unsupported(Result, "chmod requires a realtime clock");
  auto Now = Clock->read(ClockRealtime, Result);
  if (!Now)
    return std::nullopt;
  auto Updated = *Previous;
  Updated.Mode = (Updated.Mode & ~uint32_t(FilePermissionMask)) | Mode;
  Updated.ChangeTime = *Now;
  if (Directory)
    DirectoryMetadata.insert_or_assign(Key, Updated);
  else {
    auto &Object = mutableFile(Key);
    Object.Metadata = Updated;
    Object.ModeSet = true;
  }
  return 0;
}

namespace {
constexpr int64_t UTimeNow = (1LL << 30) - 1;
constexpr int64_t UTimeOmit = UTimeNow - 1;
} // namespace

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::utimensAt(uint32_t Directory, uint64_t Address,
                      uint64_t TimesAddress, uint32_t Flags,
                      ProcessResult &Result) {
  FileTimes Times{{{0, UTimeNow}, {0, UTimeNow}}};
  if (TimesAddress) {
    uint8_t Bytes[32];
    if (TimesAddress > Layout.UserLimit ||
        sizeof(Bytes) > Layout.UserLimit - TimesAddress)
      return std::optional<uint64_t>(uint64_t(0) - BadAddress);
    auto Readable =
        CPU.canAccess(TimesAddress, sizeof(Bytes), Read | UserAccessible);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return std::optional<uint64_t>(uint64_t(0) - BadAddress);
    if (auto E = CPU.read(TimesAddress, Bytes))
      return std::move(E);
    for (unsigned I = 0; I < 2; ++I) {
      Times[I].Seconds =
          int64_t(llvm::support::endian::read64le(Bytes + 16 * I));
      Times[I].Nanoseconds =
          int64_t(llvm::support::endian::read64le(Bytes + 16 * I + 8));
    }
    // Linux short-circuits before validating flags, descriptor or path.
    if (Times[0].Nanoseconds == UTimeOmit && Times[1].Nanoseconds == UTimeOmit)
      return std::optional<uint64_t>(0);
  }
  if (!Address && Directory != AtCurrentDirectory) {
    if (Flags)
      return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
    return updateDescriptor(Directory, Times, Result, ChmodTarget::Descriptor);
  }
  return updateMetadataAt(Directory, Address, Times, Result, Flags);
}

std::optional<uint64_t> LinuxFiles::updateMetadata(const std::string &Key,
                                                   bool Directory,
                                                   const MetadataUpdate &Update,
                                                   ProcessResult &Result) {
  if (const auto *Mode = std::get_if<uint32_t>(&Update))
    return changeMode(Key, Directory, *Mode, Result);
  const auto &Times = std::get<FileTimes>(Update);
  for (const auto &T : Times)
    if (T.Nanoseconds != UTimeNow && T.Nanoseconds != UTimeOmit &&
        (T.Nanoseconds < 0 || T.Nanoseconds >= 1000000000))
      return uint64_t(0) - InvalidArgument;
  const auto *Previous = Directory ? directoryMetadata(Key) : fileMetadata(Key);
  if (!Previous || (!Directory && !tracksFileMetadata(Key)))
    return unsupported(Result, "utimensat requires tracked tmpfs metadata");
  if (Previous->UID != UserID) {
    if (Times[0].Nanoseconds != UTimeNow || Times[1].Nanoseconds != UTimeNow)
      return uint64_t(0) - PermissionDenied;
    if (!(metadataPermissions(*Previous) & 2))
      return uint64_t(0) - AccessDenied;
  }
  if (!Clock)
    return unsupported(Result, "utimensat requires a realtime clock");
  auto Now = Clock->read(ClockRealtime, Result);
  if (!Now)
    return std::nullopt;
  // timestamp_truncate() clears subseconds at both tmpfs limits.
  auto Truncate = [](LinuxTimespec T) {
    if (T.Seconds == INT64_MIN || T.Seconds == INT64_MAX)
      T.Nanoseconds = 0;
    return T;
  };
  auto Updated = *Previous;
  auto Apply = [&](LinuxTimespec &Field, const LinuxTimespec &Input) {
    if (Input.Nanoseconds != UTimeOmit)
      Field = Truncate(Input.Nanoseconds == UTimeNow ? *Now : Input);
  };
  Apply(Updated.AccessTime, Times[0]);
  Apply(Updated.ModificationTime, Times[1]);
  Updated.ChangeTime = Truncate(*Now);
  if (Directory)
    DirectoryMetadata.insert_or_assign(Key, Updated);
  else
    mutableFile(Key).Metadata = Updated;
  return 0;
}

std::optional<uint64_t> LinuxFiles::chmodDescriptor(uint32_t FD, uint32_t Mode,
                                                    ProcessResult &Result,
                                                    ChmodTarget Target) {
  return updateDescriptor(FD, Mode, Result, Target);
}

std::optional<uint64_t>
LinuxFiles::updateDescriptor(uint32_t FD, const MetadataUpdate &Update,
                             ProcessResult &Result, ChmodTarget Target) {
  auto I = Descriptors.find(FD);
  if (I == Descriptors.end())
    return uint64_t(0) - BadDescriptor;
  if (const auto *Path = std::get_if<OpenPath>(I->second.get())) {
    if (Target == ChmodTarget::Descriptor)
      return uint64_t(0) - BadDescriptor;
    if (Target == ChmodTarget::ProcLink && !liveProcFDs())
      return unsupported(Result,
                         "Bionic O_PATH fchmod requires live proc FD links");
    if (Path->Kind == PathKind::SymbolicLink) {
      if (std::holds_alternative<FileTimes>(Update))
        return unsupported(Result, FileLinkTraversal);
      return uint64_t(0) - OperationNotSupported;
    }
    if (Path->Kind == PathKind::File || Path->Kind == PathKind::Directory)
      return updateMetadata(Path->Path, Path->Kind == PathKind::Directory,
                            Update, Result);
  }
  if (const auto *F = std::get_if<OpenFile>(I->second.get()))
    return updateMetadata(F->Path, false, Update, Result);
  if (const auto *D = std::get_if<OpenDirectory>(I->second.get()))
    return updateMetadata(D->Path, true, Update, Result);
  if (std::holds_alternative<FileTimes>(Update))
    return unsupported(Result,
                       "utimensat requires a tracked file or directory");
  return unsupported(Result, "fchmod requires a tracked file or directory");
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::updateMetadataAt(uint32_t Directory, uint64_t Address,
                             const MetadataUpdate &Update,
                             ProcessResult &Result, uint32_t Flags) {
  if (Flags & ~uint32_t(AtSymlinkNoFollow | AtEmptyPath))
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  auto Imported = readPath(Address, Flags & AtEmptyPath);
  if (!Imported)
    return Imported.takeError();
  if (const auto *Error = std::get_if<uint32_t>(&*Imported))
    return std::optional<uint64_t>(uint64_t(0) - *Error);
  const auto &Name = std::get<std::string>(*Imported);
  if (Name.empty()) {
    if (Directory != AtCurrentDirectory)
      return updateDescriptor(Directory, Update, Result,
                              ChmodTarget::EmptyPath);
    if (!Options->WorkingDirectory)
      return unsupported(Result, FileCurrentDirectory);
    return updateMetadata(*Options->WorkingDirectory, true, Update, Result);
  }
  auto [Path, Error] = walkPath(Name, Directory, Result);
  if (!Path)
    return Error;
  Path->Name = procPath(Path->Name);
  switch (lookupPath(Path->Name, Path->RequiresDirectory)) {
  case PathKind::Missing:
    return std::optional<uint64_t>(uint64_t(0) - NoEntry);
  case PathKind::NotDirectory:
    return std::optional<uint64_t>(uint64_t(0) - NotDirectory);
  case PathKind::SymbolicLink:
    if ((Flags & AtSymlinkNoFollow) && std::holds_alternative<uint32_t>(Update))
      return std::optional<uint64_t>(uint64_t(0) - OperationNotSupported);
    [[fallthrough]];
  case PathKind::LinkTraversal:
    return unsupported(Result, FileLinkTraversal);
  case PathKind::ProcFile:
  case PathKind::UnmodeledProc:
  case PathKind::Device:
    if (std::holds_alternative<FileTimes>(Update))
      return unsupported(Result,
                         "utimensat requires a tracked file or directory");
    return unsupported(Result, "chmod requires a tracked file or directory");
  case PathKind::File:
    return updateMetadata(*fileIdentity(Path->Name), false, Update, Result);
  case PathKind::Directory:
    return updateMetadata(Path->Name, true, Update, Result);
  }
  llvm_unreachable("unknown Linux catalogue entry kind");
}

} // namespace neverd::emulation::linux_model
