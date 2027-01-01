//===- LinuxFileTransfer.cpp - Regular file range transfers --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep the two Linux offset contracts separate from the shared file write.
/// Both descriptions and any explicit offsets belong to the guest.
#include "LinuxFiles.h"
#include "LinuxIOVectors.h"
#include "LinuxUserMemory.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_model {
namespace {
using Reply = std::optional<uint64_t>;

llvm::Expected<bool> readOffset(ExecutionBackend &CPU,
                                const MemoryLayout &Layout, uint64_t Address,
                                uint64_t &Position) {
  uint8_t Bytes[8];
  if (Address > Layout.UserLimit || sizeof(Bytes) > Layout.UserLimit - Address)
    return false;
  auto Readable = CPU.canAccess(Address, sizeof(Bytes), Read | UserAccessible);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return false;
  if (auto E = CPU.read(Address, Bytes))
    return std::move(E);
  Position = llvm::support::endian::read64le(Bytes);
  return true;
}
} // namespace

llvm::Expected<Reply> LinuxFiles::transferFile(ServiceKind Kind,
                                               const ProcessServiceEvent &Event,
                                               ProcessResult &Result) {
  const bool Send = Kind == ServiceKind::Sendfile;
  const auto &[A0, A1, A2, A3, A4, A5] = Event.Arguments;
  const auto Source = Descriptors.find(uint32_t(Send ? A1 : A0));
  const auto Destination = Descriptors.find(uint32_t(Send ? A0 : A2));
  const uint64_t InPtr = Send ? A2 : A1, OutPtr = Send ? 0 : A3;
  const uint64_t Count = Send ? A3 : A4;

  // copy_file_range looks up both descriptors before reading either pointer.
  // sendfile fetches its optional offset even for a bad descriptor.
  if (!Send &&
      (Source == Descriptors.end() || Destination == Descriptors.end()))
    return Reply(uint64_t(0) - BadDescriptor);
  auto *In = Source == Descriptors.end()
                 ? nullptr
                 : std::get_if<OpenFile>(Source->second.get());
  auto *Out = Destination == Descriptors.end()
                  ? nullptr
                  : std::get_if<OpenFile>(Destination->second.get());
  uint64_t From = In ? In->Offset : 0, To = Out ? Out->Offset : 0;
  for (auto [Address, Position] :
       {std::pair{InPtr, &From}, std::pair{OutPtr, &To}}) {
    if (!Address)
      continue;
    auto Read = readOffset(CPU, Layout, Address, *Position);
    if (!Read)
      return Read.takeError();
    if (!*Read)
      return Reply(uint64_t(0) - BadAddress);
  }

  auto Transfer = [&]() -> llvm::Expected<Reply> {
    if (Send) {
      if (Source == Descriptors.end() || (In && (In->Flags & 3) == 1))
        return Reply(uint64_t(0) - BadDescriptor);
      if (In && (From > MaxSignedIOSize || Count > MaxSignedIOSize - From))
        return Reply(uint64_t(0) - InvalidArgument);
      if (Destination == Descriptors.end() || (Out && !(Out->Flags & 3)))
        return Reply(uint64_t(0) - BadDescriptor);
      if (!In || !Out)
        return unsupported(Result, "sendfile requires two regular files");
      if ((Out->Flags & OpenAppend) ||
          std::min(Count, Layout.maxReadWriteCount()) > MaxSignedIOSize - To)
        return Reply(uint64_t(0) - InvalidArgument);
    } else {
      if (uint32_t(A5))
        return Reply(uint64_t(0) - InvalidArgument);
      if (std::holds_alternative<OpenDirectory>(*Source->second) ||
          std::holds_alternative<OpenDirectory>(*Destination->second))
        return Reply(uint64_t(0) - IsDirectory);
      if (std::holds_alternative<OpenPipe>(*Source->second) ||
          std::holds_alternative<OpenPipe>(*Destination->second))
        return Reply(uint64_t(0) - InvalidArgument);
      if (!In || !Out)
        return unsupported(Result,
                           "copy_file_range requires two regular files");
      if ((In->Flags & 3) == 1 || !(Out->Flags & 3) ||
          (Out->Flags & OpenAppend))
        return Reply(uint64_t(0) - BadDescriptor);
      if (In->Metadata && Out->Metadata &&
          In->Metadata->Device != Out->Metadata->Device)
        return Reply(uint64_t(0) - CrossDevice);
      if (Count > UINT64_MAX - std::max(From, To))
        return Reply(uint64_t(0) - ValueOverflow);
      if (From > MaxSignedIOSize || To > MaxSignedIOSize)
        return Reply(uint64_t(0) - InvalidArgument);
      if (To == MaxSignedIOSize)
        return Reply(uint64_t(0) - FileTooLarge);
    }

    const auto Bytes = fileBytes(*In);
    if (!Count || From >= Bytes.size())
      return Reply(0);
    const auto Size =
        std::min({Count, Bytes.size() - From, MaxSignedIOSize - To,
                  Layout.maxReadWriteCount()});
    const bool Same = In->Path == Out->Path;
    if (Same && From < To + Size && To < From + Size) {
      if (Send)
        return unsupported(Result, "overlapping sendfile ranges");
      return Reply(uint64_t(0) - InvalidArgument);
    }

    // A same-inode append may reallocate the storage under the input span.
    // Preserve those bytes before using the ordinary reservation, page and
    // metadata checks. Only publish new offsets after a positive transfer.
    llvm::StringRef Data(reinterpret_cast<const char *>(Bytes.data() + From),
                         Size);
    std::string Snapshot;
    if (Same) {
      Snapshot = Data.str();
      Data = Snapshot;
    }
    auto Target = *Out;
    Target.Offset = To;
    return writeFile(Target, WriteBuffer{Data, Size}, Result);
  };

  auto Transferred = Transfer();
  if (!Transferred || !*Transferred)
    return Transferred;
  uint64_t Value = **Transferred;
  const bool Copied = Value && Value <= MaxSignedIOSize;
  if (Copied) {
    From += Value;
    To += Value;
  }
  // Linux updates the second offset even if writing the first one fails.
  // A late EFAULT leaves the bytes and any successful cursor changes in place.
  auto Publish = [&](OpenFile *File, uint64_t Address,
                     uint64_t Position) -> llvm::Expected<bool> {
    if (!Address) {
      File->Offset = Position;
      return true;
    }
    uint8_t Bytes[8];
    llvm::support::endian::write64le(Bytes, Position);
    auto Stored = writeUserMemory(CPU, Layout, Address, Bytes);
    if (!Stored)
      return Stored.takeError();
    if (*Stored == UserWriteResult::MixedAccess) {
      unsupported(Result, "partial file offset store");
      return false;
    }
    if (*Stored == UserWriteResult::BadAddress)
      Value = uint64_t(0) - BadAddress;
    return true;
  };
  // sendfile writes back an explicit offset even on EOF or a syscall error.
  if (Copied || (Send && InPtr)) {
    auto Done = Publish(In, InPtr, From);
    if (!Done)
      return Done.takeError();
    if (!*Done)
      return Reply();
  }
  if (Copied) {
    auto Done = Publish(Out, OutPtr, To);
    if (!Done)
      return Done.takeError();
    if (!*Done)
      return Reply();
  }
  return Reply(Value);
}
} // namespace neverd::emulation::linux_model
