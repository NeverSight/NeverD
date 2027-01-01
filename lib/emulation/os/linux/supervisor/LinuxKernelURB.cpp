//===- LinuxKernelURB.cpp - Idle USB requests
//------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Allocation, initialization and reference counting before any submission.
/// Only the header is initialized by usb_init_urb. The flexible array follows
/// the guest allocator's fill policy. No USB core or hardware is involved.

#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace llvm::support::endian;
using Source = KernelHeap::Allocator;
constexpr unsigned DescriptorBytes = 16;

std::vector<uint8_t> idleHeader(unsigned Size, uint64_t Address, unsigned Refs,
                                unsigned W) {
  std::vector<uint8_t> Header(Size);
  write32le(Header.data(), Refs);
  // kref, unlinked, hcpriv, use_count and reject precede the two
  // list heads. Each empty list points both links at its own first byte.
  for (unsigned Member : {16 + W, 16 + 3 * W}) {
    for (unsigned Offset : {Member, Member + W}) {
      if (W == 4)
        write32le(Header.data() + Offset, uint32_t(Address + Member));
      else
        write64le(Header.data() + Offset, Address + Member);
    }
  }
  return Header;
}
} // namespace

bool KernelURBs::handles(llvm::StringRef Name) {
  return Name == "usb_alloc_urb" || Name == "usb_init_urb" ||
         Name == "usb_get_urb" || Name == "usb_free_urb";
}

llvm::Error KernelURBs::enter(KernelServices &Services, ExecutionBackend &CPU,
                              const IntegerABI &ABI, llvm::StringRef Name,
                              uint64_t First, uint32_t Flags) {
  auto Result = [&](uint64_t Value) {
    return CPU.writeRegister(ABI.info().Result, {Value, 0});
  };
  if (!Size)
    return failure("USB request requires usb_urb_size");
  auto &Heap = Services.Heap;
  if (Name == "usb_alloc_urb") {
    int32_t Packets = int32_t(First);
    if (Packets < 0)
      return failure("negative USB isochronous packet count");
    uint64_t Bytes = Size + uint64_t(Packets) * DescriptorBytes;
    // Reserve the header write before allocating. The allocator independently
    // charges the complete buddy block, including the descriptor array.
    if (Size >
        limits::emulation::kLinuxKernelMaxServiceBytes - Services.Transferred)
      return failure("kernel memory helper budget exhausted");
    uint64_t Used = Services.Transferred + Size;
    auto P = Heap.allocate(CPU, Bytes, Flags, Used, {}, Source::URB);
    if (!P)
      return P.takeError();
    if (!*P) {
      ++Failed;
      return Result(0);
    }
    auto Header = idleHeader(Size, *P, 1, ABI.info().WordSize);
    if (auto E = CPU.write(*P, Header))
      return E;
    Services.Transferred = Used;
    Live.emplace(*P, 1);
    ++Allocated;
    return Result(*P);
  }

  const bool Get = Name == "usb_get_urb";
  if (!First)
    return Get ? Result(0) : llvm::Error::success();
  auto It = Live.find(First);
  if (It == Live.end())
    return failure("USB request requires a live usb_alloc_urb result");
  uint32_t &Count = It->second;
  auto Header = idleHeader(Size, First, Count, ABI.info().WordSize);
  auto Idle = Services.matchesInput(CPU, First, Header, "USB request");
  if (!Idle)
    return Idle.takeError();
  if (!*Idle)
    return failure("USB request is not idle or its reference count changed");
  if (Name == "usb_init_urb") {
    if (Count != 1)
      return failure("usb_init_urb requires sole ownership");
    return Services.store(CPU, First, Header);
  }
  if (!Get && Count == 1) {
    if (auto E =
            Heap.release(CPU, First, 0, Services.Transferred, {}, Source::URB))
      return E;
    Live.erase(It);
    ++Freed;
    return llvm::Error::success();
  }
  if (Get && Count == INT32_MAX)
    return failure("USB request reference count exhausted");
  const auto Updated = Get ? Count + 1 : Count - 1;
  uint8_t Word[4];
  write32le(Word, Updated);
  if (auto E = Services.store(CPU, First, Word))
    return E;
  Count = Updated;
  return Get ? Result(First) : llvm::Error::success();
}

llvm::json::Object KernelURBs::report() const {
  auto Hex = [](uint64_t X) { return "0x" + llvm::utohexstr(X); };
  uint64_t References = 0;
  for (const auto &E : Live)
    References += E.second;
  return llvm::json::Object{{"size", Size},
                            {"allocations", Hex(Allocated)},
                            {"frees", Hex(Freed)},
                            {"failed", Hex(Failed)},
                            {"live", Hex(Live.size())},
                            {"references", Hex(References)}};
}
} // namespace neverd::emulation::linux_supervisor
