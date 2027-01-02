//===- LinuxKernelDMAMasks.cpp - Driver DMA mask negotiation ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match observed dma_supported() results without mapping any DMA buffers.
/// The streaming mask is indirect. The coherent mask lives inside device.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
} // namespace

bool KernelDMAMasks::handles(llvm::StringRef Name) {
  return Name == "dma_set_mask" || Name == "dma_set_coherent_mask";
}

llvm::Expected<KernelDMAMasks> decodeDMAMasks(const j::Value &Input,
                                              bool I386) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("dma_masks requires an object");
  if (auto E = keys(*O, {"layout", "transactions"}))
    return std::move(E);
  const auto *L = O->getObject("layout");
  if (!L)
    return failure("dma_masks requires a device layout");
  if (auto E = keys(*L, {"dma_mask", "coherent_dma_mask", "address_bits",
                         "dma_skip_sync_bit", "dma_coherent_bit", "dma_ops"}))
    return std::move(E);
  auto Pointer = number(L->get("dma_mask"), "dma_mask");
  if (!Pointer)
    return Pointer.takeError();
  auto Coherent = number(L->get("coherent_dma_mask"), "coherent_dma_mask");
  if (!Coherent)
    return Coherent.takeError();
  auto Bits = number(L->get("address_bits"), "address_bits");
  if (!Bits)
    return Bits.takeError();
  const unsigned Word = I386 ? 4 : 8;
  if ((*Bits != 64 && (!I386 || *Bits != 32)) || *Pointer > 65536 - Word ||
      *Pointer % Word || *Coherent > 65528 || *Coherent % Word ||
      (*Pointer < *Coherent + 8 && *Coherent < *Pointer + Word))
    return failure("invalid or overlapping DMA mask fields");

  const auto *Rows = O->getArray("transactions");
  if (!Rows || Rows->empty() || Rows->size() > 4096)
    return failure("dma_masks requires 1 to 4096 transactions");
  KernelDMAMasks Result;
  Result.Pointer = uint32_t(*Pointer);
  Result.Coherent = uint32_t(*Coherent);
  Result.Narrow = *Bits == 32;
  uint64_t End = std::max(*Pointer + Word, *Coherent + 8);
  auto Overlaps = [&](uint64_t Start, unsigned Size) {
    return (Start < *Pointer + Word && *Pointer < Start + Size) ||
           (Start < *Coherent + 8 && *Coherent < Start + Size);
  };
  if (const auto *V = L->get("dma_ops")) {
    auto Ops = number(V, "dma_ops");
    if (!Ops)
      return Ops.takeError();
    if (*Ops > 65536 - Word || *Ops % Word || Overlaps(*Ops, Word))
      return failure("invalid DMA ops field");
    Result.Ops = uint32_t(*Ops);
    End = std::max(End, *Ops + Word);
  }
  auto Flag = [&](llvm::StringRef Key,
                  std::optional<uint32_t> &Bit) -> llvm::Error {
    if (const auto *V = L->get(Key)) {
      auto N = number(V, Key);
      if (!N)
        return N.takeError();
      const uint64_t Byte = *N / 8;
      if (Byte >= 65536 || Overlaps(Byte, 1) ||
          (Result.Ops && Byte >= *Result.Ops && Byte < *Result.Ops + Word))
        return failure("invalid DMA sync flag");
      Bit = uint32_t(*N);
      End = std::max(End, Byte + 1);
    }
    return llvm::Error::success();
  };
  if (auto E = Flag("dma_skip_sync_bit", Result.SkipSyncBit))
    return std::move(E);
  if (auto E = Flag("dma_coherent_bit", Result.CoherentBit))
    return std::move(E);
  if ((!Result.SkipSyncBit && (Result.CoherentBit || Result.Ops)) ||
      (Result.CoherentBit && Result.SkipSyncBit == Result.CoherentBit))
    return failure("inconsistent DMA sync layout");
  const uint64_t Limit = (I386 ? UINT32_MAX : UINT64_MAX) - 4095 - (End - 1);
  for (const auto &Item : *Rows) {
    const auto *Row = Item.getAsObject();
    if (!Row)
      return failure("DMA mask transaction requires an object");
    if (auto E = keys(*Row, {"op", "device", "mask", "supported"}))
      return std::move(E);
    auto Op = text(*Row, "op", 32);
    if (!Op)
      return Op.takeError();
    auto Mask = number(Row->get("mask"), "mask");
    if (!Mask)
      return Mask.takeError();
    auto Supported = Row->getBoolean("supported");
    uint64_t Device;
    if (auto E = positive(*Row, "device", Device, Limit))
      return std::move(E);
    if (!KernelDMAMasks::handles(*Op) || !Supported || Device % Word)
      return failure("invalid DMA mask transaction");
    Result.Transactions.push_back({std::move(*Op), Device, *Mask, *Supported});
  }
  return Result;
}

llvm::Expected<uint64_t>
KernelServices::dmaMaskCall(ExecutionBackend &CPU, llvm::StringRef Name,
                            llvm::ArrayRef<uint64_t> Args) {
  auto &State = DMAMasks;
  if (State.Next == State.Transactions.size())
    return failure("DMA mask transactions exhausted");
  const auto &T = State.Transactions[State.Next];
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  // i386 regparm(3) passes the u64 after the device in EDX and ECX.
  const uint64_t Mask = I386 ? uint32_t(Args[1]) | (Args[2] << 32) : Args[1];
  if (Name != T.Function || Args[0] != T.Device || Mask != T.Mask)
    return failure("DMA mask transaction mismatch");
  uint64_t Address = T.Device + State.Coherent;
  if (Name == "dma_set_mask") {
    auto Pointer = readKernelPointer(CPU, T.Device + State.Pointer, Transferred,
                                     "device.dma_mask");
    if (!Pointer)
      return Pointer.takeError();
    Address = *Pointer;
  }
  const bool Error = !Address || !T.Supported;
  if (!Error) {
    if (Address % (I386 ? 4 : 8) ||
        Address > (I386 ? UINT32_MAX : UINT64_MAX) - 4095 - 7)
      return failure("invalid DMA mask destination");
    uint8_t Bytes[8];
    llvm::support::endian::write64le(Bytes,
                                     State.Narrow ? uint32_t(Mask) : Mask);
    llvm::SmallVector<BackingPatch, 2> Updates;
    Updates.push_back({Address, Bytes});
    uint8_t Flags;
    // dma_setup_need_sync() runs only after a successful streaming set.
    // For direct DMA, dev_is_dma_coherent() defaults to true on architectures
    // without per-device coherency. Preserve the other bits of the byte.
    if (Name == "dma_set_mask" && State.SkipSyncBit) {
      if (State.Ops) {
        auto Ops = readKernelPointer(CPU, T.Device + *State.Ops, Transferred,
                                     "device.dma_ops");
        if (!Ops)
          return Ops.takeError();
        if (*Ops)
          return failure("DMA sync tracking requires direct DMA");
      }
      const uint64_t Skip = T.Device + *State.SkipSyncBit / 8;
      if (Skip >= Address && Skip - Address < 8)
        return failure("DMA mask overlaps sync flag");
      if (auto E = readKernelBytes(CPU, Skip, {&Flags, 1}, Transferred,
                                   "device.dma_skip_sync"))
        return std::move(E);
      bool Coherent = true;
      if (State.CoherentBit) {
        const uint64_t At = T.Device + *State.CoherentBit / 8;
        if (At >= Address && At - Address < 8)
          return failure("DMA mask overlaps coherency flag");
        uint8_t Source = Flags;
        if (At != Skip)
          if (auto E = readKernelBytes(CPU, At, {&Source, 1}, Transferred,
                                       "device.dma_coherent"))
            return std::move(E);
        Coherent = Source & (1u << (*State.CoherentBit % 8));
      }
      const uint8_t Bit = 1u << (*State.SkipSyncBit % 8);
      Flags = Coherent ? Flags | Bit : Flags & ~Bit;
      Updates.push_back({Skip, {&Flags, 1}});
    }
    if (auto E = storePatches(CPU, Updates))
      return std::move(E);
  }
  ++State.Next;
  State.Errors += Error;
  return Error ? uint64_t(0) - 5 : 0;
}
} // namespace neverd::emulation::linux_supervisor
