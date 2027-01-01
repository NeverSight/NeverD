//===- LinuxFcntl.cpp - Descriptor and open-description flags -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxKernelAvailability.h"

#include <type_traits>

namespace neverd::emulation::linux_model {
namespace {
enum : uint32_t {
  DupFD = 0,
  GetFD = 1,
  SetFD = 2,
  GetFL = 3,
  SetFL = 4,
  DupFDQuery = 1027,
  CreatedQuery = 1028,
  DupFDCloseOnExec = 1030,
  GetPipeSize = 1032,
  AddSeals = 1033,
  GetSeals = 1034,
  DescriptorCloseOnExec = 1,
  OpenAsync = 020000,
  OpenNoAtime = 01000000,
  MutableStatus = OpenAppend | OpenNonBlock
};
} // namespace

uint32_t LinuxFiles::inodeStatusFlags(uint32_t Flags) const {
  if (Flags & OpenPathOnly)
    return Flags & ~OpenCloseOnExec;
  Flags &= ~(OpenCreate | OpenExclusive | OpenNoCTTY | OpenTruncate |
             OpenCloseOnExec);
  return Flags |
         (CPU.architecture() == GuestArchitecture::X64 ? OpenLargeFileX64
                                                       : OpenLargeFileARM64);
}

std::optional<uint64_t>
LinuxFiles::fcntl(uint32_t FD, uint32_t Command, uint32_t Argument,
                  const std::optional<LinuxKernelOptions> &Kernel,
                  ProcessResult &Result) {
  if (!Options)
    return unsupported(Result, FileInputsMissing);
  auto I = Descriptors.find(FD);
  if (I == Descriptors.end())
    return uint64_t(0) - BadDescriptor;
  switch (Command) {
  case DupFD:
  case DupFDCloseOnExec: {
    if (Argument >= Options->DescriptorLimit)
      return uint64_t(0) - InvalidArgument;
    const auto New = nextDescriptor(Argument);
    if (New == Options->DescriptorLimit)
      return uint64_t(0) - TooManyFiles;
    return duplicate(ServiceKind::Dup3, FD, New,
                     Command == DupFDCloseOnExec ? OpenCloseOnExec : 0, Result);
  }
  case AddSeals:
  case GetSeals: {
    if (std::holds_alternative<OpenPath>(*I->second))
      return uint64_t(0) - BadDescriptor;
    const auto *F = std::get_if<OpenFile>(I->second.get());
    auto File = F ? MutableFiles.find(F->Path) : MutableFiles.end();
    if (File == MutableFiles.end() || !File->second.Seals)
      return unsupported(Result, "seal operations require a memfd");
    auto &Seals = *File->second.Seals;
    if (Command == GetSeals)
      return Seals;
    if (Argument & ~(SealSeal | SealShrink | SealGrow | SealWrite |
                     SealFutureWrite | SealExec))
      return uint64_t(0) - InvalidArgument;
    if (Argument & SealExec) {
      const auto *Rules =
          Kernel && Kernel->GKI ? gkiRules(*Kernel->GKI) : nullptr;
      if (!Rules)
        return unsupported(Result,
                           "F_SEAL_EXEC requires a selected GKI kernel");
      if (!Rules->MemFDExec)
        return uint64_t(0) - InvalidArgument;
      if (File->second.Metadata->Mode & 0111)
        Argument |= SealShrink | SealGrow | SealWrite | SealFutureWrite;
    }
    if (Seals & SealSeal)
      return uint64_t(0) - PermissionDenied;
    Seals |= Argument;
    return 0;
  }
  case CreatedQuery:
  case DupFDQuery: {
    const auto *Rules =
        Kernel && Kernel->GKI ? gkiRules(*Kernel->GKI) : nullptr;
    if (!Rules)
      return unsupported(Result,
                         Command == CreatedQuery
                             ? "F_CREATED_QUERY requires a selected GKI kernel"
                             : "F_DUPFD_QUERY requires a selected GKI kernel");
    if (!Rules->DescriptorQueries)
      return uint64_t(0) - (std::holds_alternative<OpenPath>(*I->second)
                                ? BadDescriptor
                                : InvalidArgument);
    if (Command == CreatedQuery) {
      if (std::holds_alternative<Stream>(*I->second))
        return unsupported(Result,
                           "F_CREATED_QUERY requires observed open history");
      const auto *File = std::get_if<OpenFile>(I->second.get());
      return File && File->Created;
    }
    const auto Other = Descriptors.find(Argument);
    if (Other == Descriptors.end())
      return uint64_t(0) - BadDescriptor;
    return I->second == Other->second;
  }
  case GetFD:
    return CloseOnExec.contains(FD) ? DescriptorCloseOnExec : 0;
  case GetPipeSize:
    if (std::holds_alternative<OpenPipe>(*I->second))
      return Layout.pipeCapacity();
    if (std::holds_alternative<Stream>(*I->second))
      return unsupported(Result,
                         "stream pipe capacity requires an observation");
    return uint64_t(0) - BadDescriptor;
  case SetFD:
    opened(FD, Argument & DescriptorCloseOnExec ? OpenCloseOnExec : 0);
    return 0;
  case GetFL:
    if (const auto *P = std::get_if<OpenPath>(I->second.get()))
      return inodeStatusFlags(P->Flags);
    break;
  case SetFL:
    if (std::holds_alternative<OpenPath>(*I->second))
      return uint64_t(0) - BadDescriptor;
    break;
  default:
    return unsupported(Result, "unmodeled fcntl command");
  }

  // Socket type and EFD_SEMAPHORE are private to their respective owners.
  // Compose the public flags without exposing or overwriting private bits.
  return std::visit(
      [&](auto &Description) -> std::optional<uint64_t> {
        using T = std::decay_t<decltype(Description)>;
        if constexpr (std::is_same_v<T, Stream>) {
          return unsupported(Result,
                             "stream file status flags require an observation");
        } else {
          constexpr bool Inode = std::is_same_v<T, OpenFile> ||
                                 std::is_same_v<T, OpenDevice> ||
                                 std::is_same_v<T, OpenDirectory> ||
                                 std::is_same_v<T, OpenProcFile>;
          auto &Flags = [&]() -> uint32_t & {
            if constexpr (std::is_same_v<T, OpenDevice>)
              return Description->OpenFlags;
            else
              return Description.Flags;
          }();
          if (Command == GetFL) {
            if constexpr (std::is_same_v<T, OpenPipe>)
              return Flags;
            if constexpr (Inode)
              return inodeStatusFlags(Flags);
            const uint32_t Extra =
                std::is_same_v<T, ProcessDescriptor> ? PidFDThread : 0;
            return 2u | (Flags & (MutableStatus | Extra));
          }
          if (Argument & (OpenNoAtime | OpenAsync))
            return unsupported(Result,
                               "fcntl owner and signal flags are unmodeled");
          const uint32_t Direct = directFlag();
          if constexpr (std::is_same_v<T, OpenPipe>) {
            Flags = (Flags & 3u) | (Argument & (MutableStatus | Direct));
            return 0;
          }
          if (Argument & Direct) {
            if constexpr (std::is_same_v<T, OpenFile> ||
                          std::is_same_v<T, OpenDevice>)
              return unsupported(Result, "fcntl direct I/O requires device or "
                                         "filesystem capabilities");
            return uint64_t(0) - InvalidArgument;
          }
          if constexpr (std::is_same_v<T, OpenDevice>) {
            if (!Description->Options->Binder &&
                ((Flags ^ Argument) & OpenNonBlock))
              return unsupported(Result, "unmodeled device nonblocking mode");
          }
          Flags = (Flags & ~MutableStatus) | (Argument & MutableStatus);
          return 0;
        }
      },
      *I->second);
}
} // namespace neverd::emulation::linux_model
