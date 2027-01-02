//===- LinuxFileIO.cpp - Descriptor ownership and byte transfers ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxIOVectors.h"
#include "LinuxKernelAvailability.h"
#include "LinuxUserMemory.h"

#include <algorithm>

namespace neverd::emulation::linux_model {
std::optional<uint64_t> LinuxFiles::syncFile(ServiceKind Kind, uint32_t FD,
                                             uint64_t Offset, uint64_t Bytes,
                                             uint32_t Flags,
                                             ProcessResult &Result) const {
  const auto I = findIO(FD);
  if (I == Descriptors.end())
    return uint64_t(0) - BadDescriptor;
  const auto &D = *I->second;
  // ksys_sync_file_range() gets the file before checking flags and
  // signed loff_t endpoints. A zero count extends through EOF.
  if (Kind == ServiceKind::SyncFileRange &&
      ((Flags & ~SyncRangeMask) || Offset > INT64_MAX ||
       Bytes > INT64_MAX - Offset))
    return uint64_t(0) - InvalidArgument;
  if (std::holds_alternative<Stream>(D) ||
      std::holds_alternative<OpenDevice>(D) ||
      std::holds_alternative<ProcessDescriptor>(D))
    return unsupported(Result, "unmodeled Linux descriptor synchronization");

  // Successful writes are already visible in the process-owned snapshots.
  // There is no separate writeback queue or host filesystem to flush.
  if (Kind == ServiceKind::SyncFS || std::holds_alternative<OpenFile>(D))
    return 0;
  const auto *Dir = std::get_if<OpenDirectory>(&D);
  if (Kind == ServiceKind::SyncFileRange)
    return Dir || std::holds_alternative<OpenProcFile>(D)
               ? 0
               : uint64_t(0) - IllegalSeek;
  if (Dir && !procKind(Dir->Path, true))
    return 0;
  return uint64_t(0) - InvalidArgument;
}

std::optional<uint64_t> LinuxFiles::duplicate(ServiceKind Kind, uint32_t Old,
                                              uint32_t New, uint32_t Flags,
                                              ProcessResult &Result) {
  if (Kind == ServiceKind::Dup3 && (Old == New || (Flags & ~OpenCloseOnExec)))
    return uint64_t(0) - InvalidArgument;
  auto I = Descriptors.find(Old);
  if (I == Descriptors.end())
    return uint64_t(0) - BadDescriptor;
  if (Kind == ServiceKind::Dup) {
    New = nextDescriptor();
    if (New == Options->DescriptorLimit)
      return uint64_t(0) - TooManyFiles;
  } else if (New >= Options->DescriptorLimit)
    return uint64_t(0) - BadDescriptor;
  auto Target = Descriptors.find(New);
  if (Target != Descriptors.end() && Target->second != I->second &&
      !canRelease(Target->second))
    return unsupported(
        Result, "Device descriptor replacement cannot retire pending work");
  // Save before replacement, including Old == New. No observer can see an
  // intermediate close/reallocation or a different open-description identity.
  if (Old == New)
    return New;
  auto Description = I->second;
  Descriptors.insert_or_assign(New, std::move(Description));
  opened(New, Kind == ServiceKind::Dup3 ? Flags : 0);
  return New;
}

uint32_t LinuxFiles::nextDescriptor(uint32_t Minimum) const {
  uint32_t FD = Minimum;
  while (FD < Options->DescriptorLimit && Descriptors.contains(FD))
    ++FD;
  return FD;
}
llvm::Expected<std::optional<uint64_t>>
LinuxFiles::close(uint32_t FD, ProcessResult &Result) {
  auto I = Descriptors.find(FD);
  if (I == Descriptors.end())
    return std::optional<uint64_t>(uint64_t(0) - BadDescriptor);
  if (!canRelease(I->second))
    return unsupported(Result, "Device last close cannot retire pending work");
  Descriptors.erase(I);
  CloseOnExec.erase(FD);
  return std::optional<uint64_t>(0);
}

std::optional<uint64_t> LinuxFiles::closeRange(uint32_t First, uint32_t Last,
                                               uint32_t Flags,
                                               ProcessResult &Result) {
  constexpr uint32_t Unshare = 2, MarkOnExec = 4;
  if (First > Last || (Flags & ~(Unshare | MarkOnExec)))
    return uint64_t(0) - InvalidArgument;
  if ((Flags & Unshare) && procTasks().size() > 1)
    return unsupported(
        Result,
        "close_range cannot unshare a live thread group's descriptor table");

  // Iterate the open descriptors only. Last is inclusive and can be UINT_MAX.
  const auto Begin = Descriptors.lower_bound(First);
  const auto End = Descriptors.upper_bound(Last);
  if (Flags & MarkOnExec) {
    for (auto I = Begin; I != End; ++I)
      CloseOnExec.insert(I->first);
    return 0;
  }

  // A pending device may have several aliases in this range. Check the
  // final reference before retiring any number, without retaining it here.
  std::map<const Descriptor *, long> Retiring;
  for (auto I = Begin; I != End; ++I) {
    const auto &Owner = I->second;
    if (std::holds_alternative<OpenDevice>(*Owner) &&
        !canRelease(Owner, ++Retiring[Owner.get()]))
      return unsupported(Result,
                         "Device last close cannot retire pending work");
  }
  Descriptors.erase(Begin, End);
  CloseOnExec.erase(CloseOnExec.lower_bound(First),
                    CloseOnExec.upper_bound(Last));
  return 0;
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::readDescriptor(ServiceKind Kind, uint32_t FD, uint64_t Address,
                           uint64_t Size,
                           const std::optional<LinuxKernelOptions> &Kernel,
                           ProcessResult &Result, ThreadContext *Thread) {
  using Reply = std::optional<uint64_t>;
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return Reply(uint64_t(0) - BadDescriptor);
  auto &D = *I->second;
  const auto *Rules = Kernel && Kernel->GKI ? gkiRules(*Kernel->GKI) : nullptr;
  const auto *Pipe = std::get_if<OpenPipe>(&D);
  const auto *Standard = std::get_if<Stream>(&D);
  auto *File = std::get_if<OpenFile>(&D);
  const bool Vector = Kind == ServiceKind::ReadV;
  uint64_t ModeError = 0;
  if ((Pipe && !Pipe->reader()) || (Standard && *Standard != Stream::Input) ||
      (File && (File->Flags & 3) == 1))
    ModeError = BadDescriptor;
  else if (std::holds_alternative<ProcessDescriptor>(D) ||
           std::holds_alternative<OpenEpoll>(D))
    ModeError = InvalidArgument;
  // In older VFS implementations do_iter_read checks f_mode after the
  // import. Later releases check it in vfs_readv before touching the array.
  if (ModeError && (!Vector || (Rules && Rules->IOVectorModeFirst)))
    return Reply(uint64_t(0) - ModeError);
  GuestBuffers Output;
  if (Vector) {
    auto Total = importGuestBuffers(CPU, Address, Size, Layout, Kernel, Output);
    if (!Total)
      return Total.takeError();
    if (*Total < 0)
      return Reply(*Total);
    if (ModeError)
      return Reply(uint64_t(0) - ModeError);
    if (!*Total)
      return Reply(0);
  } else {
    Output = GuestBuffers(Address, Size);
  }
  if (std::holds_alternative<OpenDevice>(D))
    return unsupported(Result, DeviceOperation);
  if (std::holds_alternative<OpenDirectory>(D))
    return Reply(uint64_t(0) - IsDirectory);
  if (Standard && !Options->StandardInput)
    return unsupported(Result, FileInputStream);
  if (!Vector && !Layout.containsUserRange(Address, Size))
    return Reply(uint64_t(0) - BadAddress);
  if (Pipe)
    return readPipe(I->second, std::move(Output), Result, Thread);
  if (std::holds_alternative<EventCounter>(D) ||
      std::holds_alternative<TimerCounter>(D))
    return readCounter(I->second, std::move(Output),
                       !Rules || Rules->TimerFDReadIter, Result, Thread);
  if (std::holds_alternative<OpenSocket>(D)) {
    // sock_read_iter never dequeues on a zero-length read. A zero-size
    // recvfrom can still consume a UDP datagram.
    if (!Output.Size)
      return Reply(0);
    Output.Size = std::min(Output.Size, Layout.maxReadWriteCount());
    return receiveSocket(I->second, std::move(Output), Result, Thread);
  }
  if (auto *P = std::get_if<OpenProcFile>(&D))
    return readProc(*P, Output, Result);
  if (Standard)
    return readInput(Output, Result);
  assert(File);
  auto Value = read(*File, Output);
  if (!Value)
    return Value.takeError();
  return Reply(*Value);
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::seekDescriptor(uint32_t FD, uint64_t Offset, uint32_t Whence,
                           ProcessResult &Result) {
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return std::optional<uint64_t>(uint64_t(0) - BadDescriptor);
  if (Whence > SeekHole)
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  if (std::holds_alternative<EventCounter>(*I->second) ||
      std::holds_alternative<TimerCounter>(*I->second))
    return std::optional<uint64_t>(0); // noop_llseek
  if (std::holds_alternative<ProcessDescriptor>(*I->second) ||
      std::holds_alternative<OpenEpoll>(*I->second) ||
      std::holds_alternative<OpenPipe>(*I->second) ||
      std::holds_alternative<OpenSocket>(*I->second))
    return std::optional<uint64_t>(uint64_t(0) - IllegalSeek);
  if (std::holds_alternative<OpenDevice>(*I->second))
    return unsupported(Result, DeviceOperation);
  if (auto *D = std::get_if<OpenDirectory>(I->second.get())) {
    if (Whence > SeekCurrent)
      return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
    const uint64_t Position = (Whence == SeekCurrent ? D->Offset : 0) + Offset;
    if (Position > MaxSignedIOSize)
      return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
    if (liveProcFDs() && llvm::StringRef(D->Path).starts_with("/proc/") &&
        (llvm::StringRef(D->Path).ends_with("/fd") ||
         llvm::StringRef(D->Path).ends_with("/fdinfo")) &&
        Position > UINT32_MAX)
      return unsupported(Result,
                         "proc FD cookie exceeds the supported index extent");
    if (D->Offset != Position)
      D->NextTask.clear();
    D->Offset = Position;
    return std::optional<uint64_t>(Position);
  }
  if (auto *P = std::get_if<OpenProcFile>(I->second.get()))
    return seekProc(*P, Offset, Whence, Result);
  auto *File = std::get_if<OpenFile>(I->second.get());
  if (!File) {
    // Declared input is a pipe; like the output streams it has no cursor.
    if (std::get<Stream>(*I->second) == Stream::Input &&
        !Options->StandardInput)
      return unsupported(Result, FileInputStream);
    return std::optional<uint64_t>(uint64_t(0) - IllegalSeek);
  }
  if (Whence > SeekEnd && !tracksFileMetadata(File->Path))
    return unsupported(Result, FileSeekMode);
  return std::optional<uint64_t>(seek(*File, Offset, Whence));
}

llvm::Expected<uint64_t> LinuxFiles::read(OpenFile &File,
                                          const GuestBuffers &Output) {
  // Check the signed extent before clamping to EOF. Vector import has already
  // applied MAX_RW_COUNT to the full request.
  if (Output.Size > MaxSignedIOSize - File.Offset)
    return uint64_t(0) - InvalidArgument;
  const auto Bytes = fileBytes(File);
  const auto Start = std::min<uint64_t>(File.Offset, Bytes.size());
  const auto Size = std::min({Output.Size, uint64_t(Bytes.size() - Start),
                              Layout.maxReadWriteCount()});
  ReadCursor Cursor(Output);
  auto Copied = Cursor.store(CPU, Layout, Bytes.slice(Start, Size));
  if (!Copied)
    return Copied.takeError();
  File.Offset += *Copied;
  return Size && !*Copied ? uint64_t(0) - BadAddress : *Copied;
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::readInput(const GuestBuffers &Output, ProcessResult &Result) {
  // vfs_read checks the original extent; pipe_read then returns zero for an
  // empty request and otherwise at most what the pipe holds, which is end of
  // file once the declared bytes are consumed. A buffer that is accessible
  // only in part is counted per pipe buffer, whose layout the declared input
  // does not fix, so that copy stops instead of choosing a prefix.
  const llvm::ArrayRef<uint8_t> Input = *Options->StandardInput;
  const auto Size =
      std::min({Output.Size, uint64_t(Input.size()) - InputConsumed,
                Layout.pipeCapacity(), Layout.maxReadWriteCount()});
  if (Output.Vectored) {
    auto Ready = Output.accessible(CPU, Size, Write);
    if (!Ready)
      return Ready.takeError();
    if (!*Ready) {
      // The first fault is unambiguous even when the declared byte stream
      // does not specify how it was split into pipe buffers. Skip empty
      // entries using the same traversal as a successful transfer.
      auto First = Output.accessible(CPU, 1, Write);
      if (!First)
        return First.takeError();
      if (!*First)
        return std::optional<uint64_t>(uint64_t(0) - BadAddress);
      return unsupported(Result, FileInputPartialOutput);
    }
    if (auto E = Output.scatter(CPU, Input.slice(InputConsumed, Size)))
      return std::move(E);
    InputConsumed += Size;
    return std::optional<uint64_t>(Size);
  }
  const auto Address = Output.Ranges.front().Address;
  auto Stored =
      writeUserMemory(CPU, Layout, Address, Input.slice(InputConsumed, Size));
  if (!Stored)
    return Stored.takeError();
  switch (*Stored) {
  case UserWriteResult::Stored:
    InputConsumed += Size;
    return std::optional<uint64_t>(Size);
  case UserWriteResult::BadAddress:
    return std::optional<uint64_t>(uint64_t(0) - BadAddress);
  case UserWriteResult::MixedAccess:
    return unsupported(Result, FileInputPartialOutput);
  }
  llvm_unreachable("unknown Linux user-copy outcome");
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::positionedIO(ServiceKind Kind, const ProcessServiceEvent &Event,
                         const std::optional<LinuxKernelOptions> &Kernel,
                         ProcessResult &Result) {
  using Reply = std::optional<uint64_t>;
  const auto &A = Event.Arguments;
  const uint32_t FD = A[0];
  const uint64_t Address = A[1], Size = A[2], Offset = A[3];
  const bool V2 = Kind == ServiceKind::PReadV2 || Kind == ServiceKind::PWriteV2;
  const uint32_t Flags = V2 ? uint32_t(A[5]) : 0;
  const bool Shared = V2 && Offset == UINT64_MAX;
  const bool Store = Kind == ServiceKind::PWrite ||
                     Kind == ServiceKind::PWriteV ||
                     Kind == ServiceKind::PWriteV2;
  const bool Vector =
      V2 || Kind == ServiceKind::PReadV || Kind == ServiceKind::PWriteV;
  // Regular memory files publish completed writes immediately. Per-call
  // RWF_DSYNC and RWF_SYNC have no pending writeback or persistent flag.
  if (Flags & ~(RWDataSync | RWSync | RWAppend | RWNoAppend))
    return unsupported(Result, "unmodeled Linux vector I/O flags");
  // Reject a negative offset before looking up the descriptor, and a
  // nonseekable provider before touching any guest iovec.
  if (!Shared && Offset > MaxSignedIOSize)
    return Reply(uint64_t(0) - InvalidArgument);
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return Reply(uint64_t(0) - BadDescriptor);
  auto &D = *I->second;
  if (std::holds_alternative<OpenDevice>(D) ||
      std::holds_alternative<OpenProcFile>(D))
    return unsupported(Result, DeviceOperation);
  auto *File = std::get_if<OpenFile>(&D);
  if (!File && (Shared || (Flags && std::holds_alternative<OpenDirectory>(D))))
    return unsupported(Result, "Linux vector I/O flags require a regular file");
  if (!File && !std::holds_alternative<OpenDirectory>(D))
    return Reply(uint64_t(0) - IllegalSeek);

  const bool Denied =
      Store ? !File || !(File->Flags & 3) : File && (File->Flags & 3) == 1;
  const auto *Rules = Kernel && Kernel->GKI ? gkiRules(*Kernel->GKI) : nullptr;
  if (Denied && (!Vector || (Rules && Rules->IOVectorModeFirst)))
    return Reply(uint64_t(0) - BadDescriptor);
  GuestBuffers Reads;
  llvm::SmallVector<WriteBuffer, 1> Writes;
  if (Vector) {
    auto Total =
        Store ? importWriteBuffers(CPU, Address, Size, Layout, Kernel, Writes)
              : importGuestBuffers(CPU, Address, Size, Layout, Kernel, Reads);
    if (!Total)
      return Total.takeError();
    if (*Total < 0)
      return Reply(*Total);
    if (Denied)
      return Reply(uint64_t(0) - BadDescriptor);
    if (!*Total)
      return Reply(0);
    // vfs_{read,write}v validates the original range before
    // kiocb_set_rw_flags. An empty iterator never reaches either check.
    if (Flags) {
      if (uint64_t(*Total) > MaxSignedIOSize - (Shared ? File->Offset : Offset))
        return Reply(uint64_t(0) - InvalidArgument);
      if (Flags & RWNoAppend) {
        if (!Rules)
          return unsupported(Result,
                             "RWF_NOAPPEND requires a selected GKI kernel");
        if (!Rules->NoAppend)
          return Reply(uint64_t(0) - OperationNotSupported);
        if (Flags & RWAppend)
          return Reply(uint64_t(0) - InvalidArgument);
      }
    }
  } else {
    if (!Layout.containsUserRange(Address, Size))
      return Reply(uint64_t(0) - BadAddress);
    if (Store)
      Writes.push_back({Address, Size});
    else
      Reads = GuestBuffers(Address, Size);
  }
  if (!File)
    return Reply(uint64_t(0) - IsDirectory);
  // RWF_APPEND and RWF_NOAPPEND apply to the current write only. Keep
  // the open description's flags intact across dup and short transfers.
  OpenFile At = *File;
  if (!Shared)
    At.Offset = Offset;
  if (Store) {
    if (Flags & RWAppend)
      At.Flags |= OpenAppend;
    if (Flags & RWNoAppend)
      At.Flags &= ~OpenAppend;
    auto Written = writeFile(At, Writes, Result);
    if (Shared && Written && *Written && **Written <= MaxSignedIOSize)
      File->Offset = At.Offset;
    return Written;
  }
  auto Value = read(Shared ? *File : At, Reads);
  if (!Value)
    return Value.takeError();
  return Reply(*Value);
}

std::variant<LinuxFiles::MappedFile, uint64_t, std::monostate>
LinuxFiles::mappingFile(uint32_t FD, ProcessResult &Result) const {
  // Like every other file service, a file mapping needs declared inputs.
  if (!Options) {
    unsupported(Result, FileInputsMissing);
    return std::monostate{};
  }
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return uint64_t(0) - BadDescriptor;
  if (const auto *File = std::get_if<OpenFile>(I->second.get())) {
    // A writable memory file shows its later writes through every page a
    // private mapping has not yet copied, which is unmodeled.
    if (MutableFiles.contains(File->Path) ||
        Options->WriteLimits.contains(File->Path) ||
        CreatedFileLimits.contains(File->Path)) {
      unsupported(Result, FileMappingKind);
      return std::monostate{};
    }
    if ((File->Flags & 3) == 1)
      return MappedFile{{}, uint64_t(0) - AccessDenied, LargestFileOffset};
    return MappedFile{fileBytes(*File), std::nullopt, LargestFileOffset};
  }
  // A socket's mapping belongs to its protocol, which may accept it.
  if (std::holds_alternative<OpenDevice>(*I->second) ||
      std::holds_alternative<OpenProcFile>(*I->second) ||
      std::holds_alternative<OpenSocket>(*I->second)) {
    unsupported(Result, FileMappingKind);
    return std::monostate{};
  }
  if (const auto *P = std::get_if<OpenPipe>(I->second.get()))
    return MappedFile{{},
                      uint64_t(0) - (P->reader() ? NoDevice : AccessDenied)};
  if (const auto *S = std::get_if<Stream>(I->second.get())) {
    // Only a declared pipe has a known kind. Its write ends are not
    // readable, and pipes have no mmap operation.
    if (!streamMetadata(*S)) {
      unsupported(Result, FileMappingKind);
      return std::monostate{};
    }
    return MappedFile{
        {}, uint64_t(0) - (*S == Stream::Input ? NoDevice : AccessDenied)};
  }
  // Directories, epoll and process descriptors are readable and have no mmap
  // operation.
  return MappedFile{{}, uint64_t(0) - NoDevice};
}

const LinuxFileMetadata *LinuxFiles::streamMetadata(Stream S) const {
  const uint32_t FD = S == Stream::Input    ? 0
                      : S == Stream::Output ? uint32_t(StandardOutput)
                                            : uint32_t(StandardError);
  auto M = Options->StreamMetadata.find(FD);
  return M == Options->StreamMetadata.end() ? nullptr : &M->second;
}

uint64_t LinuxFiles::seek(OpenFile &File, uint64_t Offset, uint32_t Whence) {
  uint64_t Base;
  switch (Whence) {
  case SeekSet:
    Base = 0;
    break;
  case SeekCurrent:
    Base = File.Offset;
    break;
  case SeekEnd:
    Base = fileBytes(File).size();
    break;
  case SeekData:
  case SeekHole: {
    // Like shmem_file_llseek, reject negative starts and EOF for both
    // operations. Only a successful search updates the open description.
    const uint64_t Size = fileBytes(File).size();
    if (Offset >= Size)
      return uint64_t(0) - NoDeviceOrAddress;
    auto I = MutableFiles.find(File.Path);
    // The initial tracked snapshot is dense. Avoid materializing a writable
    // copy just to query its allocation.
    if (I == MutableFiles.end()) {
      File.Offset = Whence == SeekData ? Offset : Size;
      return File.Offset;
    }
    const auto &Pages = I->second.DataPages;
    const uint64_t PageSize = I->second.PageSize;
    uint64_t Page = Offset / PageSize;
    auto Next = Pages.lower_bound(Page);
    if (Whence == SeekData) {
      // Repeated KEEP_SIZE allocations can initialize pages past EOF.
      if (Next == Pages.end() || *Next * PageSize >= Size)
        return uint64_t(0) - NoDeviceOrAddress;
      File.Offset = std::max(Offset, *Next * PageSize);
    } else {
      while (Next != Pages.end() && *Next == Page) {
        ++Next;
        ++Page;
      }
      File.Offset = std::min(Size, std::max(Offset, Page * PageSize));
    }
    return File.Offset;
  }
  default:
    llvm_unreachable("seek mode must be admitted by the service owner");
  }
  // Unsigned arithmetic preserves the syscall's signed offset bits without
  // invoking host signed overflow. Every admitted cursor is <= INT64_MAX.
  const uint64_t Position = Base + Offset;
  if (Position > MaxSignedIOSize ||
      (Offset <= MaxSignedIOSize && Position < Base))
    return uint64_t(0) - InvalidArgument;
  File.Offset = Position;
  return Position;
}

} // namespace neverd::emulation::linux_model
