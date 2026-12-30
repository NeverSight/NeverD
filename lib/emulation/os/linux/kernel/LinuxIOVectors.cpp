//===- LinuxIOVectors.cpp - Shared Linux vector import ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read and write share metadata ordering, range checks and aggregate caps.
#include "LinuxIOVectors.h"

#include "LinuxKernelAvailability.h"

#include <algorithm>

namespace neverd::emulation::linux_model {
namespace {
bool userRange(const MemoryLayout &Layout, uint64_t Address, uint64_t Size) {
  return Address < Layout.UserLimit && Size <= Layout.UserLimit - Address;
}
template <typename Range>
llvm::Expected<int64_t>
importVectors(ExecutionBackend &CPU, uint64_t Address, uint32_t Entries,
              const MemoryLayout &Layout,
              const std::optional<LinuxKernelOptions> &Kernel,
              llvm::SmallVectorImpl<Range> &Buffers) {
  if (Entries > MaxIOVectors)
    return -int64_t(InvalidArgument);
  if (!Entries)
    return 0;
  if (!userRange(Layout, Address, Entries * IOVectorSize))
    return -int64_t(BadAddress);

  IOVectorImportKind Import = IOVectorImportKind::SingleBuffer;
  if (Kernel && Kernel->GKI) {
    const auto *Selected = gkiRules(*Kernel->GKI);
    if (!Selected)
      return failure(KernelOptions);
    Import = Selected->IOVectorImport;
  }
  // The older copy_from_user path consumes the complete descriptor array
  // before testing any length. Later inaccessible metadata therefore precedes
  // an earlier negative length. No payload is inspected by this preflight.
  if (Import == IOVectorImportKind::CopyAll) {
    auto Access =
        CPU.canAccess(Address, Entries * IOVectorSize, Read | UserAccessible);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      return -int64_t(BadAddress);
  }
  // The newer importer reads and validates each entry in sequence. Both
  // policies finish metadata validation before any payload or output effect.
  Buffers.reserve(Entries);
  for (uint32_t I = 0; I < Entries; ++I) {
    const uint64_t Slot = Address + I * IOVectorSize;
    auto Access = CPU.canAccess(Slot, IOVectorSize, Read | UserAccessible);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      return -int64_t(BadAddress);
    auto Size = CPU.readInteger(Slot + IOVectorLengthOffset, PointerSize64);
    if (!Size)
      return Size.takeError();
    auto Base = CPU.readInteger(Slot, PointerSize64);
    if (!Base)
      return Base.takeError();
    if (*Size > MaxSignedIOSize)
      return -int64_t(InvalidArgument);
    Buffers.push_back({*Base, *Size});
  }

  const uint64_t Maximum = Layout.maxReadWriteCount();
  uint64_t Total = 0;
  for (auto &Buffer : Buffers) {
    // Only the newer single-buffer path caps before access_ok. Older imports
    // and multi-vector imports check every original extent, even after the
    // cumulative cap is exhausted. Payload mappings are not probed here.
    if (Import == IOVectorImportKind::SingleBuffer && Entries == 1)
      Buffer.Size = std::min(Buffer.Size, Maximum);
    if (!userRange(Layout, Buffer.guestAddress(), Buffer.Size))
      return -int64_t(BadAddress);
    Buffer.Size = std::min(Buffer.Size, Maximum - Total);
    Total += Buffer.Size;
  }
  return Total;
}
} // namespace

llvm::Expected<int64_t>
importGuestBuffers(ExecutionBackend &CPU, uint64_t Address, uint32_t Count,
                   const MemoryLayout &Layout,
                   const std::optional<LinuxKernelOptions> &Kernel,
                   GuestBuffers &Buffers) {
  auto Total =
      importVectors(CPU, Address, Count, Layout, Kernel, Buffers.Ranges);
  if (Total && *Total >= 0) {
    Buffers.Size = *Total;
    Buffers.Vectored = true;
  }
  return Total;
}

llvm::Expected<int64_t>
importWriteBuffers(ExecutionBackend &CPU, uint64_t Address, uint32_t Count,
                   const MemoryLayout &Layout,
                   const std::optional<LinuxKernelOptions> &Kernel,
                   llvm::SmallVectorImpl<WriteBuffer> &Buffers) {
  return importVectors(CPU, Address, Count, Layout, Kernel, Buffers);
}

llvm::Expected<bool> GuestBuffers::accessible(ExecutionBackend &CPU,
                                              uint64_t Count,
                                              unsigned Access) const {
  assert(Count <= Size);
  for (const auto &R : Ranges) {
    if (!Count)
      break;
    const auto N = std::min(Count, R.Size);
    if (!N)
      continue;
    auto A = CPU.canAccess(R.Address, N, Access | UserAccessible);
    if (!A || !*A)
      return A;
    Count -= N;
  }
  return Count == 0;
}

llvm::Error GuestBuffers::scatter(ExecutionBackend &CPU,
                                  llvm::ArrayRef<uint8_t> Bytes) const {
  assert(Bytes.size() <= Size);
  for (const auto &R : Ranges) {
    if (Bytes.empty())
      break;
    const auto Part = Bytes.take_front(R.Size);
    if (!Part.empty())
      if (auto E = CPU.write(R.Address, Part))
        return E;
    Bytes = Bytes.drop_front(Part.size());
  }
  return llvm::Error::success();
}

llvm::Error GuestBuffers::gather(ExecutionBackend &CPU,
                                 llvm::MutableArrayRef<uint8_t> Bytes) const {
  assert(Bytes.size() <= Size);
  for (const auto &R : Ranges) {
    if (Bytes.empty())
      break;
    auto Part = Bytes.take_front(R.Size);
    if (!Part.empty())
      if (auto E = CPU.read(R.Address, Part))
        return E;
    Bytes = Bytes.drop_front(Part.size());
  }
  return llvm::Error::success();
}

llvm::Expected<size_t> ReadCursor::store(ExecutionBackend &CPU,
                                         const MemoryLayout &Layout,
                                         llvm::ArrayRef<uint8_t> Bytes) {
  const auto Length = Bytes.size();
  while (!Bytes.empty()) {
    assert(!Ranges.empty() && "read exceeds imported capacity");
    if (Offset == Ranges.front().Size) {
      Offset = 0;
      Ranges = Ranges.drop_front();
      continue;
    }
    const auto At = Ranges.front().Address + Offset;
    const auto N =
        std::min<uint64_t>({Bytes.size(), Ranges.front().Size - Offset,
                            Layout.PageSize - At % Layout.PageSize});
    auto A = CPU.canAccess(At, N, Write | UserAccessible);
    if (!A)
      return A.takeError();
    if (!*A)
      break;
    if (auto E = CPU.write(At, Bytes.take_front(N)))
      return std::move(E);
    Offset += N;
    Bytes = Bytes.drop_front(N);
  }
  return Length - Bytes.size();
}

void materializeWriteBuffers(llvm::ArrayRef<llvm::StringRef> Bytes,
                             const MemoryLayout &Layout,
                             llvm::SmallVectorImpl<WriteBuffer> &Buffers) {
  uint64_t Remaining = Layout.maxReadWriteCount();
  for (auto Text : Bytes) {
    Text = Text.take_front(Remaining);
    Buffers.push_back({Text, Text.size()});
    Remaining -= Text.size();
  }
}
} // namespace neverd::emulation::linux_model
