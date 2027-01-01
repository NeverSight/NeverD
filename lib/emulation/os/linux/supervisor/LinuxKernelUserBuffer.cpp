//===- LinuxKernelUserBuffer.cpp - Guest file and uaccess helpers --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// File operations use the libfs.c position and short-copy rules. A single
/// explicit guest mapping defines the accessible user range. Never redirect
/// user pointers to the host, the guest heap, or other kernel mappings.

#include "LinuxKernelImage.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
using namespace limits::emulation;

KernelUserBuffer::Operation KernelUserBuffer::operation(llvm::StringRef Name,
                                                        bool Arm64) const {
  if (Name == "memory_read_from_buffer")
    return Operation::MemoryRead;
  if (!Size)
    return Operation::None;
  if (Name == "simple_read_from_buffer")
    return Operation::Read;
  if (Name == "simple_write_to_buffer")
    return Operation::Write;
  if (Name == "_copy_to_user" || Name == "copy_to_user" ||
      Name == "__copy_to_user" || (Arm64 && Name == "__arch_copy_to_user"))
    return Operation::CopyTo;
  if (Name == "_copy_from_user" || Name == "copy_from_user")
    return Operation::CopyFrom;
  if (Name == "__copy_from_user" || (Arm64 && Name == "__arch_copy_from_user"))
    return Operation::RawCopyFrom;
  return Operation::None;
}

uint64_t KernelUserBuffer::prefix(uint64_t Address, uint64_t Count) const {
  if (Address < Base || Address - Base >= Size)
    return 0;
  return std::min(Count, Size - (Address - Base));
}

bool KernelUserBuffer::overlaps(uint64_t Address, uint64_t Count) const {
  return Size && Count &&
         (Address < Base ? Base - Address < Count : Address - Base < Size);
}

llvm::Expected<uint64_t>
KernelServices::bufferCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                           KernelUserBuffer::Operation Op,
                           llvm::ArrayRef<uint64_t> Args) {
  using Operation = KernelUserBuffer::Operation;
  const bool Memory = Op == Operation::MemoryRead;
  const bool File = Memory || Op == Operation::Read || Op == Operation::Write;
  const bool ToUser = Op == Operation::Read || Op == Operation::CopyTo;
  const bool Pad = Op == Operation::Write || Op == Operation::CopyFrom;
  const auto Max = ABI.info().wordMax();
  auto ReadBytes = [&](uint64_t Address,
                       llvm::MutableArrayRef<uint8_t> Bytes) -> llvm::Error {
    if (Bytes.size() > kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    auto Readable = CPU.canAccess(Address, Bytes.size(), Read);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return failure("kernel buffer source is not readable");
    return CPU.read(Address, Bytes);
  };
  uint64_t To = Args[0], From = Args[1], Count = Args[2];
  uint64_t Position = 0;
  uint8_t Offset[8];
  if (File) {
    // The third argument points to a signed 64-bit loff_t even on i386.
    if (UserBuffer.overlaps(Args[2], sizeof(Offset)))
      return failure("kernel file position overlaps user_buffer");
    if (auto E = ReadBytes(Args[2], Offset))
      return std::move(E);
    Transferred += sizeof(Offset);
    Position = llvm::support::endian::read64le(Offset);
    if (Position > INT64_MAX)
      return uint64_t(-22); // -EINVAL
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Source = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Source)
      return Source.takeError();
    auto Last = ABI.readArgument(CPU, (*SP)[0], 4);
    if (!Last)
      return Last.takeError();
    From = *Source;
    const uint64_t Available = Op == Operation::Write ? Args[1] : *Last;
    Count = Op == Operation::Write ? *Last : Args[1];
    if (Position >= Available || (!Memory && !Count))
      return 0;
    Count = std::min(Count, Available - Position);
    auto &Start = Op == Operation::Write ? To : From;
    if (Position > Max - Start)
      return failure("kernel buffer offset wraps the guest address");
    Start += Position;
  }

  if (Count > kLinuxKernelMaxServiceBytes)
    return failure("kernel buffer transfer is too large");
  const uint64_t Copied =
      Memory ? Count : UserBuffer.prefix(ToUser ? To : From, Count);
  // Only copy_from_user and its out-of-line implementation zero the
  // unfilled tail. Raw copies leave the uncopied bytes unchanged.
  const uint64_t Written = Pad ? Count : Copied;
  if (Written > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  if ((!ToUser && UserBuffer.overlaps(To, Written)) ||
      ((Memory || ToUser) && UserBuffer.overlaps(From, Copied)))
    return failure("kernel buffer overlaps user_buffer");
  if (Memory && (To < From ? From - To : To - From) < Count)
    return failure("overlapping memory_read_from_buffer ranges");
  if (File && Copied > INT64_MAX - Position)
    return failure("kernel file position overflow");

  std::vector<uint8_t> Bytes(Written, 0);
  if (Copied)
    if (auto E = ReadBytes(
            From, llvm::MutableArrayRef<uint8_t>(Bytes).take_front(Copied)))
      return std::move(E);
  llvm::SmallVector<BackingPatch, 2> Updates;
  if (Written)
    Updates.push_back({To, Bytes});
  if (File && (Copied || Memory)) {
    llvm::support::endian::write64le(Offset, Position + Copied);
    Updates.push_back({Args[2], Offset});
  }
  if (auto E = storePatches(CPU, Updates))
    return std::move(E);
  if (!Memory) {
    (ToUser ? UserBuffer.ToUser : UserBuffer.FromUser) += Copied;
    UserBuffer.ZeroFilled += Written - Copied;
    UserBuffer.Faults += Copied != Count;
  }
  // Low-level copies return the residual byte count. File helpers report
  // progress, or -EFAULT when none of the requested bytes could be copied.
  if (!File)
    return Count - Copied;
  return Count && !Copied ? uint64_t(-14) : Copied;
}
} // namespace neverd::emulation::linux_supervisor
