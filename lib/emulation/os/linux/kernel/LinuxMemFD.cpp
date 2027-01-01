//===- LinuxMemFD.cpp - Anonymous shmem file descriptions ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxKernelAvailability.h"
#include "LinuxTime.h"

namespace neverd::emulation::linux_model {
llvm::Expected<std::optional<uint64_t>>
LinuxFiles::createMemFD(uint64_t Address, uint32_t Flags,
                        const std::optional<LinuxKernelOptions> &Kernel,
                        ProcessResult &Result) {
  using Reply = std::optional<uint64_t>;
  constexpr uint32_t Cloexec = 1, AllowSealing = 2, HugeTLB = 4, NoExecSeal = 8,
                     Exec = 16;
  if (!Options->MemFD)
    return unsupported(Result, "memfd_create requires linux_files.memfd");
  if (Flags & HugeTLB)
    return unsupported(Result, "hugetlb memfds are unmodeled");
  if ((Flags & ~(Cloexec | AllowSealing | NoExecSeal | Exec)) ||
      ((Flags & Exec) && (Flags & NoExecSeal)))
    return Reply(uint64_t(0) - InvalidArgument);
  if (Flags & (NoExecSeal | Exec)) {
    const auto *Rules =
        Kernel && Kernel->GKI ? gkiRules(*Kernel->GKI) : nullptr;
    if (!Rules)
      return unsupported(Result,
                         "memfd exec flags require a selected GKI kernel");
    if (!Rules->MemFDExec)
      return Reply(uint64_t(0) - InvalidArgument);
  }

  // The stored dentry starts with "memfd:". The user's name may be empty
  // or contain slashes. It has no effect on the catalogue namespace.
  constexpr llvm::StringLiteral Prefix = "memfd:";
  auto Name = readPath(Address, true, FileNameLimit - Prefix.size() + 1);
  if (!Name)
    return Name.takeError();
  if (const auto *Error = std::get_if<uint32_t>(&*Name))
    return Reply(uint64_t(0) -
                 (*Error == NameTooLong ? InvalidArgument : *Error));

  const auto FD = nextDescriptor();
  if (FD == Options->DescriptorLimit)
    return Reply(uint64_t(0) - TooManyFiles);
  const auto &Policy = *Options->MemFD;
  if (MemFDCreated >= Policy.Count)
    return unsupported(Result, "memfd object reservation exhausted");
  if (!Clock)
    return unsupported(Result, "memfd_create requires a realtime clock");
  auto Now = Clock->read(ClockRealtime, Result);
  if (!Now)
    return Reply();
  const std::string Key =
      std::string(1, '\0') + std::to_string(CreatedFileLimits.size());
  auto Number = inode(Key);
  if (!Number)
    return Number.takeError();

  LinuxFileMetadata M;
  M.Device = Policy.Device;
  M.Inode = *Number;
  M.Mode = FileRegularMode | ((Flags & NoExecSeal) ? 0666 : 0777);
  M.UID = UserID;
  M.GID = GroupID;
  M.BlockSize = Layout.PageSize;
  M.AccessTime = M.ModificationTime = M.ChangeTime = *Now;
  MutableFile Object;
  Object.Metadata = M;
  Object.PageSize = Layout.PageSize;
  Object.UnlinkedPath = "/" + Prefix.str() + std::get<std::string>(*Name);
  Object.Seals = (Flags & NoExecSeal)     ? SealExec
                 : (Flags & AllowSealing) ? 0
                                          : SealSeal;
  MutableFiles.emplace(Key, std::move(Object));
  CreatedFileLimits.emplace(Key, Policy.WriteLimit);
  ++MemFDCreated;
  Descriptors.emplace(FD, std::make_shared<Descriptor>(
                              OpenFile{{}, fileMetadata(Key), 0, Key, 2}));
  opened(FD, Flags & Cloexec ? OpenCloseOnExec : 0);
  return Reply(FD);
}
} // namespace neverd::emulation::linux_model
