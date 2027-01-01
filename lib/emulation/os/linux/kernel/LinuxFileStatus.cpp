//===- LinuxFileStatus.cpp - Explicit guest file status observations ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxKernelAvailability.h"
#include "LinuxUserMemory.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_model {
namespace {
// include/uapi/linux/stat.h. Both LP64 guests use this layout. The model
// has exactly the basic attributes. Keep the other fields and padding zero.
constexpr unsigned StatxBytes = 256;
constexpr uint32_t BasicStats = 0x7ff, ReservedMask = 0x80000000;
void encodeStatx(uint8_t *Out, const LinuxFileMetadata &M) {
  using namespace llvm::support::endian;
  write32le(Out, BasicStats);
  write32le(Out + 4, M.BlockSize);
  write32le(Out + 16, M.LinkCount);
  write32le(Out + 20, M.UID);
  write32le(Out + 24, M.GID);
  write16le(Out + 28, M.Mode);
  write64le(Out + 32, M.Inode);
  write64le(Out + 40, M.Size);
  write64le(Out + 48, M.Blocks);
  auto PutTime = [&](unsigned Offset, const LinuxTimespec &T) {
    write64le(Out + Offset, uint64_t(T.Seconds));
    write32le(Out + Offset + 8, T.Nanoseconds);
  };
  PutTime(64, M.AccessTime);
  PutTime(96, M.ChangeTime);
  PutTime(112, M.ModificationTime);
  // new_decode_dev() splits the minor number around the 12-bit major.
  write32le(Out + 136, (M.Device >> 8) & 0xfff);
  write32le(Out + 140, (M.Device & 0xff) | ((M.Device >> 12) & 0xfff00));
}
} // namespace

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::statusDescriptor(uint32_t FD, StatusOutput Output,
                             ProcessResult &Result) {
  auto I = Descriptors.find(FD);
  if (I == Descriptors.end())
    return std::optional<uint64_t>(uint64_t(0) - BadDescriptor);
  const auto *Path = std::get_if<OpenPath>(I->second.get());
  const auto *D = std::get_if<OpenDirectory>(I->second.get());
  if (D || (Path && Path->Kind == PathKind::Directory)) {
    const auto *M = directoryMetadata(D ? D->Path : Path->Path);
    return M ? status(*M, Output, Result)
             : llvm::Expected<std::optional<uint64_t>>(
                   unsupported(Result, FileStatusDirectory));
  }
  if (const auto *S = std::get_if<Stream>(I->second.get())) {
    const auto *M = streamMetadata(*S);
    return M ? status(*M, Output, Result)
             : llvm::Expected<std::optional<uint64_t>>(
                   unsupported(Result, FileStatusMissing));
  }
  const auto *File = std::get_if<OpenFile>(I->second.get());
  if (Path && Path->Kind != PathKind::File)
    return unsupported(Result, FileStatusMissing);
  if (!Path && (!File || !File->Metadata))
    return unsupported(Result, FileStatusMissing);
  const auto *Metadata = fileMetadata(Path ? Path->Path : File->Path);
  if (Path && !Metadata && !Options->Metadata.contains(Path->Path))
    return unsupported(Result, FileStatusMissing);
  if (!Metadata)
    return unsupported(Result,
                       "file mutation invalidated captured stat metadata");
  return status(*Metadata, Output, Result);
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::statusAt(uint32_t Directory, uint64_t PathAddress,
                     StatusOutput Output, uint32_t Flags, ProcessResult &Result,
                     const std::optional<LinuxKernelOptions> &Kernel) {
  constexpr uint32_t CommonFlags =
      AtSymlinkNoFollow | AtNoAutomount | AtEmptyPath;
  // Validate flags before touching the output. AT_STATX_DONT_SYNC can
  // use the captured state. Forced synchronization requires a live provider.
  if (Flags & ~(CommonFlags | AtStatSyncMask))
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  const auto Sync = Flags & AtStatSyncMask;
  if (Output.StatxMask &&
      ((*Output.StatxMask & ReservedMask) || Sync == AtStatSyncMask))
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  if (Sync && (!Output.StatxMask || Sync != 0x4000))
    return unsupported(Result, FileStatusFlags);
  if (!PathAddress && (Flags & AtEmptyPath)) {
    const auto *Rules =
        Kernel && Kernel->GKI ? gkiRules(*Kernel->GKI) : nullptr;
    if (!Rules)
      return unsupported(Result, FileStatusNullPath);
    // In 6.12 vfs_fstatat checks the original flags. The statx entry
    // masks out automount and synchronization hints before the same test.
    const uint32_t Lookup =
        Output.StatxMask ? Flags & ~(AtNoAutomount | AtStatSyncMask) : Flags;
    if (Rules->NullStatus == StatusNullPath::Fault ||
        (Rules->NullStatus == StatusNullPath::EmptyFD &&
         (Lookup != AtEmptyPath || int32_t(Directory) < 0)))
      return std::optional<uint64_t>(uint64_t(0) - BadAddress);
    if (int32_t(Directory) < 0)
      return unsupported(Result, FileStatusNullPath);
    return statusDescriptor(Directory, Output, Result);
  }
  auto Imported = readPath(PathAddress, Flags & AtEmptyPath);
  if (!Imported)
    return Imported.takeError();
  if (const auto *Error = std::get_if<uint32_t>(&*Imported))
    return std::optional<uint64_t>(uint64_t(0) - *Error);
  const auto &Name = std::get<std::string>(*Imported);
  if (Name.empty()) {
    if (Directory != AtCurrentDirectory)
      return statusDescriptor(Directory, Output, Result);
    if (!Options->WorkingDirectory)
      return unsupported(Result, FileCurrentDirectory);
    if (const auto *M = directoryMetadata(*Options->WorkingDirectory))
      return status(*M, Output, Result);
    return unsupported(Result, FileStatusDirectory);
  }
  auto [Path, Error] = walkPath(Name, Directory, Result);
  if (!Path)
    return Error;
  // A link target alone does not establish traversal or link metadata.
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
  case PathKind::Directory:
    if (auto *M = directoryMetadata(Path->Name))
      return status(*M, Output, Result);
    return unsupported(Result, FileStatusDirectory);
  case PathKind::Device:
    return unsupported(Result, FileStatusMissing);
  case PathKind::ProcFile:
  case PathKind::File:
    break;
  }
  const auto *Object = fileIdentity(Path->Name);
  const auto &Identity = Object ? *Object : Path->Name;
  auto Metadata = Options->Metadata.find(Identity);
  if (Metadata == Options->Metadata.end() &&
      !CreatedFileLimits.contains(Identity))
    return unsupported(Result, FileStatusMissing);
  const auto *Current = fileMetadata(Identity);
  if (!Current)
    return unsupported(Result,
                       "file mutation invalidated captured stat metadata");
  return status(*Current, Output, Result);
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::status(const LinuxFileMetadata &Metadata, StatusOutput Output,
                   ProcessResult &Result) {
  const bool X64 = CPU.architecture() == GuestArchitecture::X64;
  const auto Size = Output.StatxMask
                        ? StatxBytes
                        : (X64 ? FileStatusSizeX64 : FileStatusSizeARM64);
  llvm::SmallVector<uint8_t, StatxBytes> Bytes(Size, 0);
  if (Output.StatxMask) {
    encodeStatx(Bytes.data(), Metadata);
  } else {
    auto Put = [&](unsigned Offset, unsigned Width, uint64_t Value) {
      if (Width == 4)
        llvm::support::endian::write32le(Bytes.data() + Offset, Value);
      else
        llvm::support::endian::write64le(Bytes.data() + Offset, Value);
    };
#define NEVERD_LINUX_FILE_STATUS(Member, ARMOffset, ARMWidth, X64Offset,       \
                                 X64Width)                                     \
  Put(X64 ? X64Offset : ARMOffset, X64 ? X64Width : ARMWidth,                  \
      static_cast<uint64_t>(Metadata.Member));
#include "LinuxFileStatus.def"
#undef NEVERD_LINUX_FILE_STATUS
  }
  auto Stored = writeUserMemory(CPU, Layout, Output.Address, Bytes);
  if (!Stored)
    return Stored.takeError();
  switch (*Stored) {
  case UserWriteResult::Stored:
    return std::optional<uint64_t>(0);
  case UserWriteResult::BadAddress:
    return std::optional<uint64_t>(uint64_t(0) - BadAddress);
  case UserWriteResult::MixedAccess:
    return unsupported(Result, FileStatusPartialOutput);
  }
  llvm_unreachable("unknown Linux user-copy outcome");
}

} // namespace neverd::emulation::linux_model
