//===- LinuxFiles.cpp - Typed Linux memory-file service dispatch ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"

namespace neverd::emulation::linux_model {
std::optional<uint64_t> LinuxFiles::unsupported(ProcessResult &Result,
                                                const char *Reason) {
  Result.Stop = ProcessStopReason::UnsupportedService;
  Result.Diagnostic = Reason;
  return std::nullopt;
}

std::optional<std::variant<LinuxFiles::DescriptorStatus, uint32_t>>
LinuxFiles::descriptorStatus(uint32_t FD, ProcessResult &Result) const {
  if (!Options) {
    unsupported(Result, FileInputsMissing);
    return std::nullopt;
  }
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return uint32_t(BadDescriptor);
  if (const auto *File = std::get_if<OpenFile>(I->second.get()))
    return DescriptorStatus{
        File->Flags & 3,
        File->Metadata ? std::optional<uint32_t>(File->Metadata->BlockSize)
                       : std::nullopt,
        false, bool(File->Flags & OpenAppend)};
  if (std::holds_alternative<OpenProcFile>(*I->second))
    return DescriptorStatus{0, uint32_t(ProcBlockSize)};
  if (std::holds_alternative<OpenDirectory>(*I->second))
    return DescriptorStatus{0, std::nullopt, true};
  if (const auto *Device = std::get_if<OpenDevice>(I->second.get()))
    return DescriptorStatus{(*Device)->Options->AccessMode, std::nullopt};
  if (const auto *P = std::get_if<OpenPipe>(I->second.get()))
    return DescriptorStatus{P->Flags & 3, uint32_t(Layout.PageSize)};
  if (std::holds_alternative<OpenSocket>(*I->second) ||
      std::holds_alternative<TimerCounter>(*I->second) ||
      std::holds_alternative<EventCounter>(*I->second))
    return DescriptorStatus{2, std::nullopt};
  if (const auto *S = std::get_if<Stream>(I->second.get()))
    return DescriptorStatus{*S == Stream::Input ? 0u : 1u, std::nullopt};
  unsupported(Result, "unmodeled descriptor access mode");
  return std::nullopt;
}

bool LinuxFiles::hasIODescriptor(uint32_t FD) const {
  return findIO(FD) != Descriptors.end();
}

std::optional<uint64_t> LinuxFiles::outputError(uint32_t FD) const {
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return uint64_t(0) - BadDescriptor;
  if (std::holds_alternative<ProcessDescriptor>(*I->second) ||
      std::holds_alternative<TimerCounter>(*I->second) ||
      std::holds_alternative<OpenEpoll>(*I->second))
    return uint64_t(0) - InvalidArgument;
  const auto *S = std::get_if<Stream>(I->second.get());
  if (S && (*S == Stream::Output || *S == Stream::Error))
    return std::nullopt;
  return uint64_t(0) - BadDescriptor;
}

uint32_t LinuxFiles::outputTarget(uint32_t FD) const {
  const auto &Description = *Descriptors.at(FD);
  return std::get<Stream>(Description) == Stream::Output ? StandardOutput
                                                         : StandardError;
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::handle(ServiceKind Kind, const ProcessServiceEvent &Event,
                   ProcessResult &Result, ThreadContext *Thread,
                   const std::optional<LinuxKernelOptions> &Kernel) {
  if (!Options)
    return unsupported(Result, FileInputsMissing);
  const auto &[A0, A1, A2, A3, A4, A5] = Event.Arguments;
  switch (Kind) {
  case ServiceKind::Getcwd:
    return getWorkingDirectory(A0, A1, Result);
  case ServiceKind::Chmod:
    return updateMetadataAt(AtCurrentDirectory, A0, uint32_t(A1), Result);
  case ServiceKind::Fchmod:
    return chmodDescriptor(A0, A1, Result);
  case ServiceKind::FchmodAt:
    return updateMetadataAt(A0, A1, uint32_t(A2), Result);
  case ServiceKind::FchmodAt2:
    return updateMetadataAt(A0, A1, uint32_t(A2), Result, A3);
  case ServiceKind::UtimensAt:
    return utimensAt(A0, A1, A2, A3, Result);
  case ServiceKind::Umask: {
    if (!Options->DirectoryCreation)
      return unsupported(Result, "umask requires directory_creation");
    const auto Previous = creationMask();
    CreationMask = uint32_t(A0) & FileRWXModeBits;
    return Previous;
  }
  case ServiceKind::Mkdir:
    return makeDirectory(AtCurrentDirectory, A0, A1, Result);
  case ServiceKind::MkdirAt:
    return makeDirectory(A0, A1, A2, Result);
  case ServiceKind::Access:
    return access(AtCurrentDirectory, A0, A1, Result);
  case ServiceKind::FaccessAt:
    return access(A0, A1, A2, Result);
  case ServiceKind::FaccessAt2:
    return access(A0, A1, A2, Result, A3);
  case ServiceKind::Open:
    return open(A0, A1, A2, Result);
  case ServiceKind::OpenAt:
    return open(A1, A2, A3, Result, A0);
  case ServiceKind::OpenAt2:
    return openAt2(A0, A1, A2, A3, Kernel, Result);
  case ServiceKind::Unlink:
    return unlinkPath(AtCurrentDirectory, A0, 0, Result);
  case ServiceKind::UnlinkAt:
    return unlinkPath(A0, A1, A2, Result);
  case ServiceKind::Rename:
    return renameFile(AtCurrentDirectory, A0, AtCurrentDirectory, A1, 0,
                      Result);
  case ServiceKind::RenameAt:
    return renameFile(A0, A1, A2, A3, 0, Result);
  case ServiceKind::RenameAt2:
    return renameFile(A0, A1, A2, A3, A4, Result);
  case ServiceKind::CopyFileRange:
  case ServiceKind::Sendfile:
    return transferFile(Kind, Event, Result);
  case ServiceKind::Truncate:
  case ServiceKind::Ftruncate:
    return truncateFile(Kind, A0, A1, Result);
  case ServiceKind::Fsync:
  case ServiceKind::Fdatasync:
  case ServiceKind::SyncFS:
  case ServiceKind::SyncFileRange:
    return syncFile(Kind, A0, A1, A2, A3, Result);
  case ServiceKind::MemFDCreate:
    return createMemFD(A0, A1, Kernel, Result);
  case ServiceKind::Fallocate:
    return fallocateFile(A0, A1, A2, A3, Result);
  case ServiceKind::Close:
    return close(A0, Result);
  case ServiceKind::CloseRange:
    return closeRange(A0, A1, A2, Result);
  case ServiceKind::Pipe:
  case ServiceKind::Pipe2:
    return openPipe(A0, Kind == ServiceKind::Pipe ? 0 : A1, Result);
  case ServiceKind::TimerFDCreate:
  case ServiceKind::TimerFDSetTime:
  case ServiceKind::TimerFDGetTime:
    return timerFD(Kind, Event, Result);
  case ServiceKind::EventFD:
  case ServiceKind::EventFD2:
    return std::optional<uint64_t>(
        openEventFD(A0, Kind == ServiceKind::EventFD2 ? A1 : 0));
  case ServiceKind::Dup:
  case ServiceKind::Dup2:
  case ServiceKind::Dup3:
    return duplicate(Kind, A0, A1, A2, Result);
  case ServiceKind::Read:
  case ServiceKind::ReadV:
    return readDescriptor(Kind, A0, A1, A2, Kernel, Result, Thread);
  case ServiceKind::Getdents64:
    return directoryEntries(A0, A1, A2, Result);
  case ServiceKind::Ioctl:
    return tracedIoctl(Event, Result);
  case ServiceKind::PRead:
  case ServiceKind::PWrite:
  case ServiceKind::PReadV:
  case ServiceKind::PWriteV:
  case ServiceKind::PReadV2:
  case ServiceKind::PWriteV2:
    return positionedIO(Kind, Event, Kernel, Result);
  case ServiceKind::Readlink:
    return readLink(AtCurrentDirectory, A0, A1, A2, Result);
  case ServiceKind::ReadlinkAt:
    return readLink(A0, A1, A2, A3, Result);
  case ServiceKind::Lseek:
    return seekDescriptor(A0, A1, A2, Result);
  case ServiceKind::Fstat:
    return statusDescriptor(A0, {A1}, Result);
  case ServiceKind::FstatAt:
    return statusAt(A0, A1, {A2}, A3, Result, Kernel);
  case ServiceKind::Stat:
  case ServiceKind::Lstat:
    return statusAt(AtCurrentDirectory, A0, {A1},
                    Kind == ServiceKind::Lstat ? AtSymlinkNoFollow : 0, Result);
  case ServiceKind::Statx:
    return statusAt(A0, A1, {A4, uint32_t(A3)}, A2, Result, Kernel);
  case ServiceKind::StatFS:
    return fileSystemStatus(A0, Result);
  case ServiceKind::FstatFS:
    return fileSystemStatusDescriptor(A0, Result);
  default:
    llvm_unreachable("not a Linux file service");
  }
}
} // namespace neverd::emulation::linux_model
