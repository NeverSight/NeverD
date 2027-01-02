//===- LinuxFilePaths.cpp - Canonical guest pathname operations ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxUserMemory.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

namespace neverd::emulation::linux_model {
llvm::Expected<std::optional<uint64_t>>
LinuxFiles::getWorkingDirectory(uint64_t Address, uint64_t Size,
                                ProcessResult &Result) {
  if (!Options->WorkingDirectory)
    return unsupported(Result, "Linux working directory is not supplied");
  const auto &Path = *Options->WorkingDirectory;
  // Linux returns the terminating NUL in the count; capacity is checked
  // before the user copy. The declared cwd is linked and reachable.
  if (Size < Path.size() + 1)
    return std::optional<uint64_t>(uint64_t(0) - RangeError);
  std::vector<uint8_t> Bytes(Path.begin(), Path.end());
  Bytes.push_back(0);
  auto Stored = writeUserMemory(CPU, Layout, Address, Bytes);
  if (!Stored)
    return Stored.takeError();
  switch (*Stored) {
  case UserWriteResult::Stored:
    return std::optional<uint64_t>(Bytes.size());
  case UserWriteResult::BadAddress:
    return std::optional<uint64_t>(uint64_t(0) - BadAddress);
  case UserWriteResult::MixedAccess:
    return unsupported(Result,
                       "partial Linux getcwd output fault is unmodeled");
  }
  llvm_unreachable("unknown Linux user-copy outcome");
}

bool isCanonicalFilePath(llvm::StringRef Path) {
  if (!Path.consume_front("/") || Path.empty() || Path.contains('\0'))
    return false;
  llvm::SmallVector<llvm::StringRef> Components;
  Path.split(Components, '/');
  return llvm::all_of(Components, [](llvm::StringRef Part) {
    return !Part.empty() && Part != "." && Part != ".." &&
           Part.size() <= FileNameLimit;
  });
}

llvm::Expected<LinuxFiles::Pathname>
LinuxFiles::readPath(uint64_t Address, bool AllowEmpty, uint64_t Limit) {
  // Import only through the first NUL, including at a readable page's last
  // byte. No host pathname conversion or filesystem lookup occurs.
  std::string Path;
  for (uint64_t I = 0; I < Limit; ++I) {
    if (Address >= Layout.UserLimit || I >= Layout.UserLimit - Address)
      return uint32_t(BadAddress);
    auto Access = CPU.canAccess(Address + I, 1, Read | UserAccessible);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      return uint32_t(BadAddress);
    auto Byte = CPU.readInteger(Address + I, 1);
    if (!Byte)
      return Byte.takeError();
    if (!*Byte)
      break;
    Path.push_back(*Byte);
  }
  if (Path.size() == Limit)
    return uint32_t(NameTooLong);
  if (Path.empty() && !AllowEmpty)
    return uint32_t(NoEntry);
  return Path;
}

std::optional<LinuxFiles::ParsedPath>
LinuxFiles::parsePath(llvm::StringRef Path) {
  if (!Path.starts_with('/'))
    return std::nullopt;
  const bool RequiresDirectory = Path.ends_with('/');
  // Interior current-directory components retain the same parent walk.
  // Preserve the terminal directory requirement; final dot, parent walks and
  // link traversal keep their explicit boundaries. In particular, dropping a
  // final dot would incorrectly permit creation of its preceding component.
  llvm::SmallVector<llvm::StringRef> Components;
  Path.split(Components, '/', -1, false);
  if (!Components.empty() && Components.back() == ".")
    return std::nullopt;
  std::string Name;
  Name.reserve(Path.size());
  for (llvm::StringRef Part : Components) {
    if (Part == ".")
      continue;
    Name.push_back('/');
    Name.append(Part.data(), Part.size());
  }
  if (Name.empty())
    return ParsedPath{"/", true};
  if (!isCanonicalFilePath(Name))
    return std::nullopt;
  return ParsedPath{std::move(Name), RequiresDirectory};
}

LinuxFiles::PathWalk LinuxFiles::walkPath(llvm::StringRef Name,
                                          uint32_t DirectoryFD,
                                          ProcessResult &Result) const {
  // The common absolute case needs no directory-FD lookup. Keep the fast
  // catalogue path for it, including the search checks on observed parents.
  if (Name.starts_with('/')) {
    if (auto Path = parsePath(Name)) {
      if (Path->Name != "/" &&
          (!DirectoryMetadata.empty() || Options->DirectoryCreation)) {
        for (size_t Slash = 0; Slash != std::string::npos;
             Slash = Path->Name.find('/', Slash + 1)) {
          const auto Prefix = Slash ? Path->Name.substr(0, Slash) : "/";
          if (const auto *M = directoryMetadata(Prefix);
              M && !(metadataPermissions(*M) & 1))
            return {{}, uint64_t(0) - AccessDenied};
        }
      }
      return {std::move(Path), {}};
    }
  }

  std::string Current = "/";
  if (!Name.starts_with('/')) {
    if (DirectoryFD == AtCurrentDirectory) {
      if (!Options->WorkingDirectory)
        return {{}, unsupported(Result, FilePathForm)};
      Current = *Options->WorkingDirectory;
    } else {
      auto I = Descriptors.find(DirectoryFD);
      if (I == Descriptors.end())
        return {{}, uint64_t(0) - BadDescriptor};
      if (const auto *D = std::get_if<OpenDirectory>(I->second.get()))
        Current = D->Path;
      else if (const auto *P = std::get_if<OpenPath>(I->second.get());
               P && P->Kind == PathKind::Directory)
        Current = P->Path;
      else
        return {{}, uint64_t(0) - NotDirectory};
    }
  }

  // Check each directory before consuming the next component. Cancelling
  // ".." lexically would hide ENOENT, ENOTDIR or EACCES. Starting at a live
  // directory description or cwd must not revisit its own ancestors.
  llvm::SmallVector<llvm::StringRef> Components;
  Name.split(Components, '/', -1, false);
  for (llvm::StringRef Part : Components) {
    Current = procPath(Current);
    switch (lookupPath(Current, true)) {
    case PathKind::Directory:
      break;
    case PathKind::Missing:
      return {{}, uint64_t(0) - NoEntry};
    case PathKind::File:
    case PathKind::Device:
    case PathKind::ProcFile:
    case PathKind::NotDirectory:
      return {{}, uint64_t(0) - NotDirectory};
    case PathKind::SymbolicLink:
    case PathKind::LinkTraversal:
      return {{}, unsupported(Result, FileLinkTraversal)};
    case PathKind::UnmodeledProc:
      return {{}, unsupported(Result, "proc entry has no modeled semantics")};
    }
    if (const auto *M = directoryMetadata(Current);
        M && !(metadataPermissions(*M) & 1))
      return {{}, uint64_t(0) - AccessDenied};
    if (Part.size() > FileNameLimit)
      return {{}, unsupported(Result, FilePathForm)};
    if (Part == ".")
      continue;
    if (Part == "..") {
      const size_t Slash = Current.rfind('/');
      Current.resize(Slash ? Slash : 1);
      continue;
    }
    if (Current != "/")
      Current.push_back('/');
    Current.append(Part.data(), Part.size());
  }
  const bool Directory = Name.ends_with('/') ||
                         (!Components.empty() && (Components.back() == "." ||
                                                  Components.back() == ".."));
  return {ParsedPath{std::move(Current), Directory}, {}};
}

LinuxFiles::PathKind LinuxFiles::lookupPath(const std::string &Path,
                                            bool RequiresDirectory) const {
  if (Path == "/" || DirectoryMetadata.contains(Path) ||
      llvm::is_contained(Options->Directories, Path))
    return PathKind::Directory;
  if (auto Kind = procKind(Path, RequiresDirectory))
    return *Kind;
  if (Options->DynamicProcFDs) {
    if (Path == "/proc" || Path == "/proc/self/fd")
      return PathKind::Directory;
    if (Path == "/proc/self")
      return RequiresDirectory ? PathKind::LinkTraversal
                               : PathKind::SymbolicLink;
    if (llvm::StringRef(Path).starts_with("/proc/self/fd/")) {
      auto FD = procDescriptor(Path);
      if (FD && Descriptors.contains(*FD))
        return RequiresDirectory ? PathKind::LinkTraversal
                                 : PathKind::SymbolicLink;
      return PathKind::Missing;
    }
  }
  if (fileIdentity(Path))
    return RequiresDirectory ? PathKind::NotDirectory : PathKind::File;
  if (Options->Devices.contains(Path))
    return RequiresDirectory ? PathKind::NotDirectory : PathKind::Device;
  if (Options->SymbolicLinks.contains(Path))
    return RequiresDirectory ? PathKind::LinkTraversal : PathKind::SymbolicLink;
  // Catalogue prefixes denote directories; a link component requires an
  // unmodeled traversal, while a regular file component is ENOTDIR.
  const std::string Prefix = Path + '/';
  if (hasFileDescendant(Prefix))
    return PathKind::Directory;
  auto Link = Options->SymbolicLinks.lower_bound(Prefix);
  if (Link != Options->SymbolicLinks.end() &&
      llvm::StringRef(Link->first).starts_with(Prefix))
    return PathKind::Directory;
  for (const auto &Directory : Options->Directories)
    if (llvm::StringRef(Directory).starts_with(Prefix))
      return PathKind::Directory;
  auto Device = Options->Devices.lower_bound(Prefix);
  if (Device != Options->Devices.end() &&
      llvm::StringRef(Device->first).starts_with(Prefix))
    return PathKind::Directory;
  for (size_t I = Path.find('/', 1); I != std::string::npos;
       I = Path.find('/', I + 1)) {
    const auto Parent = Path.substr(0, I);
    if (fileIdentity(Parent) || Options->Devices.contains(Parent))
      return PathKind::NotDirectory;
    if (Options->SymbolicLinks.contains(Parent))
      return PathKind::LinkTraversal;
  }
  return PathKind::Missing;
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::access(uint32_t DirectoryFD, uint64_t Address, uint32_t Mode,
                   ProcessResult &Result, uint32_t Flags) {
  // Linux validates the int mode before importing the pathname.
  constexpr uint32_t AtEffectiveAccess = 0x200;
  if ((Mode & ~uint32_t(FileAccessMask)) ||
      (Flags & ~(AtEffectiveAccess | AtSymlinkNoFollow | AtEmptyPath)))
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  auto Imported = readPath(Address, Flags & AtEmptyPath);
  if (!Imported)
    return Imported.takeError();
  if (const auto *Error = std::get_if<uint32_t>(&*Imported))
    return std::optional<uint64_t>(uint64_t(0) - *Error);
  const auto &Name = std::get<std::string>(*Imported);
  // Only tracked tmpfs objects have a permission model. A stat snapshot
  // alone is insufficient. Real and effective IDs coincide in this profile.
  auto Check = [&](const LinuxFileMetadata *M) -> std::optional<uint64_t> {
    if (!Mode)
      return 0;
    if (!M)
      return unsupported(Result, FileAccessMode);
    return (metadataPermissions(*M) & Mode) == Mode
               ? 0
               : uint64_t(0) - AccessDenied;
  };
  auto File = [&](const std::string &Identity) {
    return Check(tracksFileMetadata(Identity) ? fileMetadata(Identity)
                                              : nullptr);
  };
  if (Name.empty()) {
    if (DirectoryFD == AtCurrentDirectory) {
      if (!Options->WorkingDirectory)
        return unsupported(Result, FileCurrentDirectory);
      return Check(directoryMetadata(*Options->WorkingDirectory));
    }
    auto I = Descriptors.find(DirectoryFD);
    if (I == Descriptors.end())
      return std::optional<uint64_t>(uint64_t(0) - BadDescriptor);
    if (const auto *F = std::get_if<OpenFile>(I->second.get()))
      return File(F->Path);
    if (const auto *D = std::get_if<OpenDirectory>(I->second.get()))
      return Check(directoryMetadata(D->Path));
    if (const auto *P = std::get_if<OpenPath>(I->second.get())) {
      if (P->Kind == PathKind::File)
        return File(P->Path);
      if (P->Kind == PathKind::Directory)
        return Check(directoryMetadata(P->Path));
    }
    return Check(nullptr);
  }
  auto [Path, Error] = walkPath(Name, DirectoryFD, Result);
  if (!Path)
    return Error;
  switch (lookupPath(Path->Name, Path->RequiresDirectory)) {
  case PathKind::SymbolicLink:
  case PathKind::LinkTraversal:
    return unsupported(Result, FileLinkTraversal);
  case PathKind::UnmodeledProc:
    return unsupported(Result, "proc entry has no modeled semantics");
  case PathKind::Missing:
    return std::optional<uint64_t>(uint64_t(0) - NoEntry);
  case PathKind::NotDirectory:
    return std::optional<uint64_t>(uint64_t(0) - NotDirectory);
  case PathKind::File:
    return File(*fileIdentity(Path->Name));
  case PathKind::Directory:
    return Check(directoryMetadata(Path->Name));
  case PathKind::ProcFile:
  case PathKind::Device:
    return Check(nullptr);
  }
  llvm_unreachable("unknown Linux catalogue entry kind");
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::open(uint64_t Address, uint32_t Flags, uint32_t Mode,
                 ProcessResult &Result, uint32_t DirectoryFD,
                 std::optional<uint32_t> Resolve) {
  const bool ARM64 = CPU.architecture() == GuestArchitecture::AArch64;
  const uint32_t LargeFile = ARM64 ? OpenLargeFileARM64 : OpenLargeFileX64;
  const uint32_t Directory = ARM64 ? OpenDirectoryARM64 : OpenDirectoryX64;
  const uint32_t Direct = ARM64 ? OpenDirectARM64 : OpenDirectX64;
  const uint32_t NoFollow = ARM64 ? OpenNoFollowARM64 : OpenNoFollowX64;
  // build_open_how() masks legacy open/openat flags before validation.
  const bool PathOnly = Flags & OpenPathOnly;
  if (PathOnly) {
    Flags &= OpenPathOnly | Directory | NoFollow | OpenCloseOnExec;
  } else {
    if ((Flags & Directory) && (Flags & OpenCreate))
      return unsupported(
          Result, "O_CREAT with O_DIRECTORY is kernel-version dependent");
    const uint32_t AccessMask =
        3 | OpenCreate | OpenExclusive | OpenTruncate | OpenAppend;
    // Linux adds O_DSYNC even when a raw open supplies only __O_SYNC.
    // Keep both bits on the open description for F_GETFL and fdinfo.
    if (Flags & OpenFullSyncBit)
      Flags |= OpenDataSync;
    if ((Flags & ~(OpenCloseOnExec | OpenNonBlock | OpenDataSync |
                   OpenFullSyncBit | LargeFile | Directory | NoFollow |
                   OpenNoCTTY | Direct | AccessMask)) ||
        (Flags & 3) == 3)
      return unsupported(Result, FileOpenFlags);
  }
  auto Imported = readPath(Address);
  if (!Imported)
    return Imported.takeError();
  if (const auto *Error = std::get_if<uint32_t>(&*Imported))
    return std::optional<uint64_t>(uint64_t(0) - *Error);
  // openat2 imports the entire pathname before reserving a descriptor.
  if (Resolve && nextDescriptor() == Options->DescriptorLimit)
    return std::optional<uint64_t>(uint64_t(0) - TooManyFiles);
  const auto &Name = std::get<std::string>(*Imported);
  auto [Path, Error] =
      Resolve ? walkOpenAt2(Name, DirectoryFD, Flags, *Resolve, Result)
              : walkPath(Name, DirectoryFD, Result);
  if (!Path)
    return Error;
  // The openat2 walk already expanded proc aliases when following them.
  // Preserve a final O_NOFOLLOW link for a subsequent empty-path readlinkat.
  if (!Resolve)
    Path->Name = procPath(Path->Name);
  uint32_t FD = nextDescriptor();
  if (FD == Options->DescriptorLimit)
    return std::optional<uint64_t>(uint64_t(0) - TooManyFiles);
  const auto Kind =
      lookupPath(Path->Name, Path->RequiresDirectory || (Flags & Directory));
  auto KeepPath = [&] {
    const auto &Identity =
        Kind == PathKind::File ? *fileIdentity(Path->Name) : Path->Name;
    Descriptors.emplace(
        FD, std::make_shared<Descriptor>(OpenPath{Kind, Identity, Flags}));
    opened(FD, Flags);
    return std::optional<uint64_t>(FD);
  };
  if ((Flags & (OpenCreate | OpenExclusive)) == (OpenCreate | OpenExclusive) &&
      Kind != PathKind::Missing && Kind != PathKind::NotDirectory &&
      Kind != PathKind::LinkTraversal && Kind != PathKind::UnmodeledProc)
    return std::optional<uint64_t>(uint64_t(0) - AlreadyExists);
  switch (Kind) {
  case PathKind::SymbolicLink:
    if (Flags & NoFollow) {
      if (!PathOnly)
        return std::optional<uint64_t>(uint64_t(0) - TooManySymbolicLinks);
      if (Options->SymbolicLinks.contains(Path->Name) ||
          (Resolve &&
           (Path->Name == "/proc/self" || Path->Name == "/proc/thread-self")))
        return KeepPath();
    }
    return unsupported(Result, FileLinkTraversal);
  case PathKind::LinkTraversal:
    // O_DIRECTORY tests the link itself only when no final slash or
    // additional component forces a directory walk.
    if ((Flags & NoFollow) && (Flags & Directory) && !Path->RequiresDirectory &&
        lookupPath(Path->Name, false) == PathKind::SymbolicLink)
      return std::optional<uint64_t>(uint64_t(0) - NotDirectory);
    return unsupported(Result, FileLinkTraversal);
  case PathKind::UnmodeledProc:
    return unsupported(Result, "proc entry has no modeled semantics");
  case PathKind::Missing:
    if (Flags & OpenCreate) {
      if (Path->RequiresDirectory)
        return unsupported(Result,
                           "file creation with a trailing slash is unmodeled");
      if (Flags & Direct)
        return unsupported(Result, FileDirectIO);
      return createFile(Path->Name, Flags, Mode, FD, Result);
    }
    return std::optional<uint64_t>(uint64_t(0) - NoEntry);
  case PathKind::NotDirectory:
    return std::optional<uint64_t>(uint64_t(0) - NotDirectory);
  case PathKind::Directory:
    if (PathOnly)
      return KeepPath();
    if ((Flags & 3) || (Flags & (OpenCreate | OpenTruncate)))
      return std::optional<uint64_t>(uint64_t(0) - IsDirectory);
    if (Flags & Direct)
      return unsupported(Result, FileDirectIO);
    if (const auto *M = directoryMetadata(Path->Name);
        M && !(metadataPermissions(*M) & 4))
      return std::optional<uint64_t>(uint64_t(0) - AccessDenied);
    Descriptors.emplace(
        FD, std::make_shared<Descriptor>(OpenDirectory{Path->Name, 0, Flags}));
    opened(FD, Flags);
    return std::optional<uint64_t>(FD);
  case PathKind::Device: {
    if (PathOnly)
      return KeepPath();
    if (Flags & (OpenCreate | OpenExclusive | OpenTruncate | OpenAppend))
      return unsupported(Result, DeviceOpenMode);
    if (Flags & Direct)
      return unsupported(Result, FileDirectIO);
    const auto &Device = Options->Devices.at(Path->Name);
    if ((Flags & OpenDataSync) || ((Flags & OpenNonBlock) && !Device.Binder))
      return unsupported(Result, FileOpenFlags);
    if ((Flags & 3) != Device.AccessMode)
      return unsupported(Result, DeviceOpenMode);
    if (Device.OpenErrno)
      return std::optional<uint64_t>(uint64_t(0) - Device.OpenErrno);
    std::erase_if(DeviceDescriptions,
                  [](const auto &D) { return D.expired(); });
    auto Description = std::make_shared<LinuxDeviceState>(&Device);
    Description->OpenFlags = Flags;
    if (Device.KGSL &&
        (Device.KGSL->SynchronousA3xx || Device.KGSL->MemoryObjects)) {
      for (const auto &Weak : DeviceDescriptions)
        if (auto Open = Weak.lock())
          if (Open->Options == &Device)
            Description->GPU = Open->GPU;
      if (!Description->GPU)
        Description->GPU = std::make_shared<KGSLProcess>();
    }
    DeviceDescriptions.push_back(Description);
    Descriptors.emplace(FD,
                        std::make_shared<Descriptor>(std::move(Description)));
    opened(FD, Flags);
    return std::optional<uint64_t>(FD);
  }
  case PathKind::ProcFile:
    if (PathOnly)
      return KeepPath();
    if (Flags & (OpenNonBlock | OpenDataSync))
      return unsupported(Result, FileOpenFlags);
    if ((Flags & 3) || (Flags & (OpenTruncate | OpenAppend | Direct)))
      return unsupported(Result, "proc write and direct IO are unmodeled");
    Descriptors.emplace(FD, std::make_shared<Descriptor>(
                                OpenProcFile{Path->Name, 0, 0, Flags}));
    opened(FD, Flags);
    return std::optional<uint64_t>(FD);
  case PathKind::File:
    if (PathOnly)
      return KeepPath();
    break;
  }
  // The kernel resolves the pathname before checking an opened file's direct
  // I/O support. A missing path or non-directory component is already known;
  // this catalogue does not infer a backing filesystem's direct-I/O policy.
  if (Flags & Direct)
    return unsupported(Result, FileDirectIO);
  const auto *Identity = fileIdentity(Path->Name);
  assert(Identity && "resolved regular file lost its identity");
  if (enforceFileMode(*Identity)) {
    const uint32_t Required = ((Flags & 3) == 1 ? 0 : 4) |
                              ((Flags & 3) || (Flags & OpenTruncate) ? 2 : 0);
    if ((metadataPermissions(*fileMetadata(*Identity)) & Required) != Required)
      return std::optional<uint64_t>(uint64_t(0) - AccessDenied);
  }
  if ((Flags & 3) || (Flags & OpenTruncate)) {
    if (!fileWriteLimit(*Identity))
      return unsupported(Result,
                         "memory-file write requires an explicit reservation");
    auto &Object = mutableFile(*Identity);
    if ((Flags & OpenTruncate) && !resizeFile(Object, 0, Result))
      return std::optional<uint64_t>();
  }
  llvm::ArrayRef<uint8_t> Bytes;
  const LinuxFileMetadata *Metadata = nullptr;
  if (CreatedFileLimits.contains(*Identity))
    Metadata = fileMetadata(*Identity);
  else {
    Bytes = Options->Files.at(*Identity);
    if (auto I = Options->Metadata.find(*Identity);
        I != Options->Metadata.end())
      Metadata = &I->second;
  }
  Descriptors.emplace(FD, std::make_shared<Descriptor>(
                              OpenFile{Bytes, Metadata, 0, *Identity, Flags}));
  opened(FD, Flags);
  return std::optional<uint64_t>(FD);
}

} // namespace neverd::emulation::linux_model
