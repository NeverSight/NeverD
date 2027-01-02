//===- LinuxKernelDMABuffers.cpp - Coherent driver allocations -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Give a driver a zeroed guest allocation and a separate observed bus
/// address. Only the guest pointer can be used for CPU accesses.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

#include <algorithm>
#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace limits::emulation;

uint64_t extent(uint64_t Size, uint32_t Page) {
  return std::bit_ceil(std::max<uint64_t>(Size, Page));
}
} // namespace

llvm::Expected<KernelDMABuffers>
KernelDMABuffers::decode(const llvm::json::Value &Input, bool I386,
                         uint32_t Page) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("dma_buffers requires an object");
  if (auto E = keys(*O, {"address_bits", "allocations"}))
    return std::move(E);
  auto Bits = number(O->get("address_bits"), "address_bits");
  if (!Bits)
    return Bits.takeError();
  if (*Bits != 64 && (!I386 || *Bits != 32))
    return failure("invalid dma_buffers address_bits");
  const auto *Rows = O->getArray("allocations");
  if (!Rows || Rows->empty() || Rows->size() > 4096)
    return failure("dma_buffers requires 1 to 4096 allocations");
  KernelDMABuffers Result;
  Result.Narrow = *Bits == 32;
  const uint64_t Limit = (I386 ? UINT32_MAX : UINT64_MAX) - 4095;
  for (const auto &Item : *Rows) {
    const auto *Row = Item.getAsObject();
    if (!Row)
      return failure("DMA allocation requires an object");
    if (auto E = keys(*Row, {"device", "size", "gfp", "handle"}))
      return std::move(E);
    Request R{};
    if (auto E = positive(*Row, "device", R.Device, Limit))
      return std::move(E);
    if (auto E = positive(*Row, "size", R.Size, kLinuxKernelMaxHeap))
      return std::move(E);
    auto GFP = number(Row->get("gfp"), "gfp");
    if (!GFP)
      return GFP.takeError();
    if (R.Device % (I386 ? 4 : 8) || *GFP > UINT32_MAX)
      return failure("invalid DMA device or gfp flags");
    R.GFP = *GFP;
    const auto *Value = Row->get("handle");
    if (!Value)
      return failure("DMA allocation requires a handle or explicit null");
    if (!Value->getAsNull()) {
      auto Handle = number(Value, "handle");
      if (!Handle)
        return Handle.takeError();
      const auto Block = extent(R.Size, Page);
      if (*Handle % Block || (Result.Narrow && *Handle > UINT32_MAX))
        return failure("invalid or unaligned DMA handle");
      R.Handle = *Handle;
    }
    Result.Requests.push_back(R);
  }
  return Result;
}

llvm::Expected<uint64_t>
KernelServices::dmaBufferCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                              llvm::StringRef Name,
                              llvm::ArrayRef<uint64_t> Args) {
  auto &State = DMABuffers;
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  auto Fourth = ABI.readArgument(CPU, (*SP)[0], 3);
  if (!Fourth)
    return Fourth.takeError();
  auto Fifth = ABI.readArgument(CPU, (*SP)[0], 4);
  if (!Fifth)
    return Fifth.takeError();
  constexpr auto Owner = KernelHeap::Allocator::DMA;
  if (Name == "dma_free_attrs") {
    // On i386 the 64-bit dma_addr_t occupies two stack words after
    // the three register arguments. The attributes follow that pair.
    uint64_t Handle = *Fourth;
    if (I386 && !State.Narrow) {
      Handle |= *Fifth << 32;
      Fifth = ABI.readArgument(CPU, (*SP)[0], 5);
      if (!Fifth)
        return Fifth.takeError();
    }
    auto It = State.Live.find(Args[2]);
    if (It == State.Live.end())
      return failure("DMA release requires a live coherent buffer");
    const auto &R = State.Requests[It->second];
    if (*Fifth || Args[0] != R.Device || Args[1] != R.Size ||
        Handle != R.Handle)
      return failure("DMA release does not match its allocation");
    if (auto E = Heap.release(CPU, Args[2], 0, Transferred, {}, Owner))
      return std::move(E);
    State.Live.erase(It);
    ++State.Freed;
    return 0;
  }
  if (State.Next == State.Requests.size())
    return failure("DMA allocations exhausted");
  const auto &R = State.Requests[State.Next];
  if (*Fifth || Args[0] != R.Device || Args[1] != R.Size ||
      uint32_t(*Fourth) != R.GFP)
    return failure("DMA allocation does not match observation");
  if (!R.Handle) {
    ++State.Next;
    ++State.Failures;
    return 0;
  }
  const uint64_t Block = extent(R.Size, *KernelPageSize);
  for (const auto &Entry : State.Live) {
    const auto &Other = State.Requests[Entry.second];
    if (R.Device == Other.Device &&
        (*R.Handle < *Other.Handle
             ? *Other.Handle - *R.Handle < Block
             : *R.Handle - *Other.Handle < extent(Other.Size, *KernelPageSize)))
      return failure("overlapping live DMA handles for a device");
  }
  const unsigned Width = State.Narrow ? 4 : 8;
  const uint64_t Slot = Args[2];
  if (!Slot || Slot % (I386 ? 4 : 8) ||
      Slot > (I386 ? UINT32_MAX : UINT64_MAX) - 4095 - (Width - 1))
    return failure("invalid DMA output pointer");
  if (Slot - HeapBase < Heap.Size) {
    auto It = Heap.Live.upper_bound(Slot);
    if (It == Heap.Live.begin())
      return failure("DMA output requires a live heap object");
    --It;
    if (Slot - It->first + Width > It->second.Requested)
      return failure("DMA output exceeds its heap object");
  }
  auto Writable = CPU.canAccess(Slot, Width, Write);
  if (!Writable)
    return Writable.takeError();
  if (!*Writable)
    return failure("DMA output pointer is not writable");
  if (Block + Width > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");

  // The device flags have been checked above. The private heap supplies
  // zeroed pages independently of hardware, IOMMU and allocation zones.
  constexpr uint32_t GFPZero = 0x100;
  auto Buffer =
      Heap.allocate(CPU, R.Size, GFPZero, Transferred, {}, Owner, Block);
  if (!Buffer)
    return Buffer.takeError();
  if (!*Buffer)
    return failure("heap cannot satisfy observed DMA allocation");
  uint8_t Bytes[8];
  llvm::support::endian::write64le(Bytes, *R.Handle);
  if (auto E = store(CPU, Slot, {Bytes, Width}))
    return llvm::joinErrors(
        std::move(E), Heap.release(CPU, *Buffer, 0, Transferred, {}, Owner));
  State.Live.emplace(*Buffer, State.Next++);
  return *Buffer;
}
} // namespace neverd::emulation::linux_supervisor
