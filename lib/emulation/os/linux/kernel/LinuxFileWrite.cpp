//===- LinuxFileWrite.cpp - Bounded workload-owned mutable files --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Mutable contents are inode state; cursors and append/access flags belong to
/// shared open descriptions. Captured stat observations are invalidated by IO.
#include "LinuxFiles.h"
#include "LinuxIOVectors.h"
#include "LinuxKernelAvailability.h"
#include "LinuxTime.h"

#include <algorithm>
#include <cassert>

namespace neverd::emulation::linux_model {
std::optional<uint64_t>
LinuxFiles::fileWriteLimit(const std::string &Identity) const {
  if (auto I = CreatedFileLimits.find(Identity); I != CreatedFileLimits.end())
    return I->second;
  if (auto I = Options->WriteLimits.find(Identity);
      I != Options->WriteLimits.end())
    return I->second;
  return std::nullopt;
}

bool LinuxFiles::tracksFileMetadata(const std::string &Identity) const {
  return CreatedFileLimits.contains(Identity) ||
         Options->TrackWriteMetadata.contains(Identity);
}

LinuxFiles::MutableFile &LinuxFiles::mutableFile(const std::string &Path) {
  auto [I, Inserted] = MutableFiles.try_emplace(Path);
  auto &F = I->second;
  if (Inserted) {
    F.Bytes = Options->Files.at(Path);
    if (Options->TrackWriteMetadata.contains(Path)) {
      F.Metadata = Options->Metadata.at(Path);
      for (uint64_t Page = 0; Page * MemoryFilePageSize < F.Bytes.size();
           ++Page)
        F.DataPages.insert(Page);
    }
  }
  return F;
}
const LinuxFileMetadata *
LinuxFiles::fileMetadata(const std::string &Path) const {
  if (auto I = MutableFiles.find(Path); I != MutableFiles.end()) {
    if (I->second.Metadata)
      return &*I->second.Metadata;
    if (I->second.Changed)
      return nullptr;
  }
  auto I = Options->Metadata.find(Path);
  return I == Options->Metadata.end() ? nullptr : &I->second;
}
bool LinuxFiles::touchWrite(MutableFile &File, ProcessResult &Result) {
  if (!File.Metadata)
    return true;
  if (!Clock) {
    unsupported(Result,
                "file metadata update requires a virtual realtime clock");
    return false;
  }
  auto Now = Clock->read(ClockRealtime, Result);
  if (!Now)
    return false;
  File.Metadata->ModificationTime = *Now;
  File.Metadata->ChangeTime = *Now;
  return true;
}

void LinuxFiles::MutableFile::refreshAllocation() {
  assert(Metadata && "allocation tracking requires file metadata");
  Metadata->Size = Bytes.size();
  Metadata->Blocks =
      (DataPages.size() + ReservedPages.size()) * (PageSize / 512);
}

// File length belongs to the inode. Leave every open description's cursor
// unchanged, even if it now points past EOF. New, unallocated pages are holes.
bool LinuxFiles::resizeFile(MutableFile &File, uint64_t Length,
                            ProcessResult &Result) {
  if (!touchWrite(File, Result))
    return false;
  // Growth retains reservations beyond EOF. Even an equal-size truncate
  // drops complete pages beyond the requested length on tmpfs.
  if (File.Metadata && Length <= File.Bytes.size()) {
    const auto First = (Length + File.PageSize - 1) / File.PageSize;
    for (auto *Pages : {&File.DataPages, &File.ReservedPages})
      Pages->erase(Pages->lower_bound(First), Pages->end());
  }
  File.Bytes.resize(Length, 0);
  File.Changed = true;
  if (File.Metadata)
    File.refreshAllocation();
  return true;
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::truncateFile(ServiceKind Kind, uint64_t Target, uint64_t Length,
                         ProcessResult &Result) {
  using Reply = std::optional<uint64_t>;
  if (Length > MaxSignedIOSize)
    return Reply(uint64_t(0) - InvalidArgument);

  const std::string *Identity = nullptr;
  if (Kind == ServiceKind::Ftruncate) {
    auto I = findIO(uint32_t(Target));
    if (I == Descriptors.end())
      return Reply(uint64_t(0) - BadDescriptor);
    if (const auto *S = std::get_if<Stream>(I->second.get())) {
      if (*S == Stream::Input || streamMetadata(*S))
        return Reply(uint64_t(0) - InvalidArgument);
      return unsupported(Result, "ftruncate requires a modeled file type");
    }
    const auto *F = std::get_if<OpenFile>(I->second.get());
    if (!F || !(F->Flags & 3))
      return Reply(uint64_t(0) - InvalidArgument);
    Identity = &F->Path;
  } else {
    auto Imported = readPath(Target);
    if (!Imported)
      return Imported.takeError();
    if (const auto *Error = std::get_if<uint32_t>(&*Imported))
      return Reply(uint64_t(0) - *Error);
    auto [Path, Error] =
        walkPath(std::get<std::string>(*Imported), AtCurrentDirectory, Result);
    if (!Path)
      return Error;
    Path->Name = procPath(Path->Name);
    switch (lookupPath(Path->Name, Path->RequiresDirectory)) {
    case PathKind::Missing:
      return Reply(uint64_t(0) - NoEntry);
    case PathKind::NotDirectory:
      return Reply(uint64_t(0) - NotDirectory);
    case PathKind::Directory:
      return Reply(uint64_t(0) - IsDirectory);
    case PathKind::Device:
      return Reply(uint64_t(0) - InvalidArgument);
    case PathKind::SymbolicLink:
    case PathKind::LinkTraversal:
      return unsupported(Result, FileLinkTraversal);
    case PathKind::ProcFile:
    case PathKind::UnmodeledProc:
      return unsupported(Result, "proc truncation is unmodeled");
    case PathKind::File:
      break;
    }
    Identity = fileIdentity(Path->Name);
    assert(Identity && "resolved regular file lost its identity");
    if (CreatedFileLimits.contains(*Identity) &&
        !(metadataPermissions(*fileMetadata(*Identity)) & 2))
      return Reply(uint64_t(0) - AccessDenied);
  }

  const auto Limit = fileWriteLimit(*Identity);
  if (!Limit)
    return unsupported(Result,
                       "memory-file write requires an explicit reservation");
  if (auto I = MutableFiles.find(*Identity);
      I != MutableFiles.end() && I->second.Seals) {
    const auto &File = I->second;
    if ((Length < File.Bytes.size() && (*File.Seals & SealShrink)) ||
        (Length > File.Bytes.size() && (*File.Seals & SealGrow)))
      return Reply(uint64_t(0) - PermissionDenied);
  }
  if (Length > *Limit)
    return unsupported(Result,
                       "memory-file truncation exceeds explicit reservation");
  if (!resizeFile(mutableFile(*Identity), Length, Result))
    return Reply();
  return Reply(0);
}

// Only tracked, bounded tmpfs files have the page and timestamp state
// needed for preallocation and hole punching. The shared cursor is untouched.
std::optional<uint64_t> LinuxFiles::fallocateFile(uint32_t FD, uint32_t Mode,
                                                  uint64_t Offset,
                                                  uint64_t Length,
                                                  ProcessResult &Result) {
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return uint64_t(0) - BadDescriptor;
  if (!Length || Offset > MaxSignedIOSize || Length > MaxSignedIOSize)
    return uint64_t(0) - InvalidArgument;

  // vfs_fallocate checks incompatible modes before the descriptor access mode.
  const uint32_t Operation = Mode & ~uint32_t(FallocateKeepSize);
  const bool KeepSize = Mode & FallocateKeepSize;
  switch (Operation) {
  case 0:
  case FallocateUnshareRange:
  case FallocateZeroRange:
    break;
  case FallocatePunchHole:
    if (!KeepSize)
      return uint64_t(0) - OperationNotSupported;
    break;
  case FallocateInsertRange:
  case FallocateCollapseRange:
    if (KeepSize)
      return uint64_t(0) - OperationNotSupported;
    break;
  default:
    return uint64_t(0) - OperationNotSupported;
  }
  if (auto *Pipe = std::get_if<OpenPipe>(I->second.get()))
    return uint64_t(0) - (Pipe->reader() ? BadDescriptor : IllegalSeek);
  if (std::holds_alternative<OpenDirectory>(*I->second) ||
      std::holds_alternative<OpenProcFile>(*I->second))
    return uint64_t(0) - BadDescriptor;
  const auto *F = std::get_if<OpenFile>(I->second.get());
  if (!F)
    return unsupported(Result, "fallocate requires a modeled file type");
  if (!(F->Flags & 3))
    return uint64_t(0) - BadDescriptor;
  if (Length > MaxSignedIOSize - Offset)
    return uint64_t(0) - FileTooLarge;
  const uint64_t End = Offset + Length;
  const auto Limit = fileWriteLimit(F->Path);
  if (!Limit || !tracksFileMetadata(F->Path))
    return unsupported(Result, "fallocate requires a tracked memory file");
  if (Operation != 0 && Operation != FallocatePunchHole)
    return uint64_t(0) - OperationNotSupported;
  auto &File = mutableFile(F->Path);
  if (File.Seals) {
    if (Operation == FallocatePunchHole
            ? (*File.Seals & (SealWrite | SealFutureWrite)) != 0
            : ((*File.Seals & SealGrow) && End > File.Bytes.size()))
      return uint64_t(0) - PermissionDenied;
  }
  if (!Operation && End > *Limit)
    return unsupported(Result, "fallocate exceeds explicit reservation");
  if (!touchWrite(File, Result))
    return std::nullopt;
  File.Changed = true;
  const uint64_t PageSize = File.PageSize;
  if (Operation == FallocatePunchHole) {
    // The ends of partially covered pages keep their allocation. Remove
    // complete pages even if they were reserved past the current EOF.
    const uint64_t Size = File.Bytes.size();
    if (Offset < Size)
      std::fill(File.Bytes.begin() + Offset,
                File.Bytes.begin() + std::min(End, Size), 0);
    const uint64_t First = (Offset + PageSize - 1) / PageSize,
                   Last = End / PageSize;
    if (First < Last)
      for (auto *Pages : {&File.DataPages, &File.ReservedPages})
        Pages->erase(Pages->lower_bound(First), Pages->lower_bound(Last));
  } else {
    if (!KeepSize && End > File.Bytes.size())
      File.Bytes.resize(End, 0);
    for (uint64_t Page = Offset / PageSize; Page <= (End - 1) / PageSize;
         ++Page) {
      // shmem_get_folio_gfp initializes an existing unwritten page on
      // a second allocation, even when the overlap is only one byte.
      if (File.ReservedPages.erase(Page))
        File.DataPages.insert(Page);
      else if (!File.DataPages.contains(Page))
        File.ReservedPages.insert(Page);
    }
  }
  File.refreshAllocation();
  return 0;
}

void LinuxFiles::allocateWrittenPages(MutableFile &File, uint64_t Begin,
                                      uint64_t Size) {
  if (!File.Metadata || !Size)
    return;
  for (uint64_t Page = Begin / File.PageSize;
       Page <= (Begin + Size - 1) / File.PageSize; ++Page) {
    File.ReservedPages.erase(Page);
    File.DataPages.insert(Page);
  }
  File.refreshAllocation();
}
bool LinuxFiles::handlesWrite(uint32_t FD) const {
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return false;
  const auto &D = *I->second;
  return std::holds_alternative<OpenFile>(D) ||
         std::holds_alternative<OpenDevice>(D) ||
         std::holds_alternative<OpenSocket>(D) ||
         std::holds_alternative<OpenPipe>(D) ||
         std::holds_alternative<EventCounter>(D);
}
llvm::ArrayRef<uint8_t> LinuxFiles::fileBytes(const OpenFile &File) const {
  auto I = MutableFiles.find(File.Path);
  return I == MutableFiles.end() ? File.Bytes
                                 : llvm::ArrayRef<uint8_t>(I->second.Bytes);
}
llvm::Expected<std::optional<uint64_t>> LinuxFiles::writeDescriptor(
    ServiceKind Kind, const ProcessServiceEvent &Event,
    const std::optional<LinuxKernelOptions> &Kernel, ProcessResult &Result,
    ThreadContext *Thread,
    std::optional<llvm::ArrayRef<llvm::StringRef>> Materialized) {
  using Reply = std::optional<uint64_t>;
  if (!Options)
    return unsupported(Result, FileInputsMissing);
  const uint32_t FD = Event.Arguments[0];
  const uint64_t Address = Event.Arguments[1], Size = Event.Arguments[2];
  auto I = findIO(FD);
  if (I == Descriptors.end())
    return Reply(uint64_t(0) - BadDescriptor);
  if (auto *Socket = std::get_if<OpenSocket>(I->second.get())) {
    if (Materialized)
      return unsupported(Result, "model-owned socket writes are unmodeled");
    if (Kind == ServiceKind::WriteV) {
      GuestBuffers Input;
      auto Total =
          importGuestBuffers(CPU, Address, Size, Layout, Kernel, Input);
      if (!Total)
        return Total.takeError();
      if (*Total <= 0)
        return Reply(*Total);
      return transferSocket(*Socket, true, Input, Result);
    }
    if (!Layout.containsUserRange(Address, Size))
      return Reply(uint64_t(0) - BadAddress);
    return transferSocket(*Socket, true,
                          {Address, std::min(Size, Layout.maxReadWriteCount())},
                          Result);
  }
  auto *F = std::get_if<OpenFile>(I->second.get());
  const auto *Pipe = std::get_if<OpenPipe>(I->second.get());
  if (!F && !Pipe && !std::holds_alternative<EventCounter>(*I->second))
    return unsupported(Result, DeviceOperation);
  const bool ReadOnly = (F && !(F->Flags & 3)) || (Pipe && Pipe->reader());
  const auto *Rules = Kernel && Kernel->GKI ? gkiRules(*Kernel->GKI) : nullptr;
  if (ReadOnly &&
      (Kind == ServiceKind::Write || (Rules && Rules->IOVectorModeFirst)))
    return Reply(uint64_t(0) - BadDescriptor);
  if (Kind == ServiceKind::Write) {
    if (Address > Layout.UserLimit || Size > Layout.UserLimit - Address)
      return Reply(uint64_t(0) - BadAddress);
    const WriteBuffer Buffer{Address, Size};
    if (Pipe)
      return writePipe(I->second, Buffer, Result, Thread);
    if (!F)
      return writeEventFD(I->second, Buffer, Kernel, Result, Thread);
    return writeFile(*F, Buffer, Result);
  }
  assert(Kind == ServiceKind::WriteV);
  llvm::SmallVector<WriteBuffer> Buffers;
  if (Materialized) {
    materializeWriteBuffers(*Materialized, Layout, Buffers);
  } else {
    auto Total =
        importWriteBuffers(CPU, Address, Size, Layout, Kernel, Buffers);
    if (!Total)
      return Total.takeError();
    if (*Total < 0)
      return Reply(*Total);
  }
  if (ReadOnly)
    return Reply(uint64_t(0) - BadDescriptor);
  if (Pipe)
    return writePipe(I->second, Buffers, Result, Thread);
  if (!F) {
    if (llvm::all_of(Buffers, [](const auto &B) { return !B.Size; }))
      return Reply(0);
    return writeEventFD(I->second, Buffers, Kernel, Result, Thread);
  }
  return writeFile(*F, Buffers, Result);
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::writeFile(OpenFile &F, llvm::ArrayRef<WriteBuffer> Buffers,
                      ProcessResult &Result) {
  using Reply = std::optional<uint64_t>;
  uint64_t Size = 0;
  for (const auto &Buffer : Buffers)
    Size += Buffer.Size;
  // The VFS validates the original cursor and count before the file operation
  // chooses EOF for an append. A small EOF must not hide signed overflow.
  if (Size > MaxSignedIOSize - F.Offset)
    return Reply(uint64_t(0) - InvalidArgument);
  auto &Object = MutableFiles.at(F.Path);
  uint64_t Position = (F.Flags & OpenAppend) ? Object.Bytes.size() : F.Offset;
  Size = std::min(Size, Layout.maxReadWriteCount());
  bool Denied = false;
  if (Size && Object.Seals) {
    const auto Seals = *Object.Seals;
    Denied = Seals & (SealWrite | SealFutureWrite);
    if (!Denied && (Seals & SealGrow) &&
        Position + Size > Object.Bytes.size()) {
      // shmem_write_begin checks each destination page. A short final page
      // extending beyond EOF fails as a unit, even across iovec boundaries.
      const uint64_t End =
          Object.Bytes.size() / Object.PageSize * Object.PageSize;
      if (Position >= End)
        Denied = true;
      else
        Size = End - Position;
    }
  }
  const auto Limit = *fileWriteLimit(F.Path);
  if (Size && !Denied && (Position > Limit || Size > Limit - Position))
    return unsupported(Result,
                       "memory-file write exceeds explicit reservation");
  // The selected noatime memory-file provider performs its timestamp update
  // before copying data. shmem checks seals in write_begin, after
  // file_update_time, even when no page can be written.
  if (Size && !touchWrite(Object, Result))
    return Reply();
  if (Denied)
    return Reply(uint64_t(0) - PermissionDenied);
  uint64_t Done = 0;
  for (const auto &Buffer : Buffers) {
    uint64_t Copied = 0;
    const uint64_t Length = std::min(Buffer.Size, Size - Done);
    while (Copied < Length) {
      uint64_t Count = Length - Copied;
      std::vector<uint8_t> Storage;
      llvm::ArrayRef<uint8_t> Bytes;
      if (auto *Text = std::get_if<llvm::StringRef>(&Buffer.Source)) {
        Bytes = llvm::ArrayRef<uint8_t>(Text->bytes_begin() + Copied, Count);
      } else {
        const auto At = std::get<uint64_t>(Buffer.Source) + Copied;
        Count = std::min(Count, Layout.PageSize - At % Layout.PageSize);
        auto Accessible = CPU.canAccess(At, Count, Read | UserAccessible);
        if (!Accessible)
          return Accessible.takeError();
        if (!*Accessible)
          return Done ? Reply(Done) : Reply(uint64_t(0) - BadAddress);
        Storage.resize(Count);
        if (auto E = CPU.read(At, Storage))
          return std::move(E);
        Bytes = Storage;
      }
      if (Position + Count > Object.Bytes.size())
        Object.Bytes.resize(Position + Count, 0);
      std::copy(Bytes.begin(), Bytes.end(), Object.Bytes.begin() + Position);
      Object.Changed = true;
      allocateWrittenPages(Object, Position, Count);
      Copied += Count;
      Done += Count;
      Position += Count;
      F.Offset = Position;
    }
  }
  return Reply(Done);
}
} // namespace neverd::emulation::linux_model
