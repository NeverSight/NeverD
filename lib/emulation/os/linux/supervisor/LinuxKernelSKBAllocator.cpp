//===- LinuxKernelSKBAllocator.cpp - Guest packet allocation ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelQueue.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
namespace j = llvm::json;
using namespace limits::emulation;
using namespace llvm::support::endian;
constexpr auto LinearOwner = KernelHeap::Allocator::SocketBuffer;
constexpr auto PageHeadOwner = KernelHeap::Allocator::SocketBufferPageHead;
constexpr uint8_t HeadFrag = 1 << 5;

struct Field {
  llvm::StringRef Name;
  uint32_t KernelSKBAllocator::*Value;
};
constexpr Field Fields[] = {
    {"sk", &KernelSKBAllocator::Socket},
    {"_skb_refdst", &KernelSKBAllocator::RefDst},
    {"destructor", &KernelSKBAllocator::Destructor},
    {"cloned", &KernelSKBAllocator::Cloned},
    {"transport_header", &KernelSKBAllocator::Transport},
    {"mac_header", &KernelSKBAllocator::Mac},
    {"truesize", &KernelSKBAllocator::TrueSize},
    {"users", &KernelSKBAllocator::Users},
    {"shared_size", &KernelSKBAllocator::SharedSize},
    {"dataref", &KernelSKBAllocator::DataRef}};

bool ordered(const KernelSKBAllocator &A, const KernelSocketBufferLayout &L,
             unsigned Word) {
  uint64_t End = 2 * Word; // The first words are next and prev.
  auto Next = [&](uint32_t At, unsigned Width) {
    if (At < End || At % Width)
      return false;
    End = uint64_t(At) + Width;
    return true;
  };
  return (!A.Device || Next(*A.Device, Word)) && Next(A.Socket, Word) &&
         (!A.Control ||
          (Next(*A.Control, 4) && uint64_t(*A.Control) + 48 <= A.RefDst)) &&
         Next(A.RefDst, Word) && Next(A.Destructor, Word) &&
         (!A.Conntrack || Next(*A.Conntrack, Word)) && Next(L.Length, 4) &&
         Next(L.DataLength, 4) && Next(A.Cloned, 1) &&
         (!A.Extensions || Next(*A.Extensions, 1)) && Next(A.Transport, 2) &&
         Next(A.Mac, 2) && Next(L.Tail, 4) && Next(L.End, 4) &&
         Next(L.Head, Word) && Next(L.Data, Word) && Next(A.TrueSize, 4) &&
         Next(A.Users, 4) && End <= L.Size && A.SharedSize % Word == 0 &&
         A.DataRef % 4 == 0 && A.DataRef >= Word &&
         uint64_t(A.DataRef) + 4 <= A.SharedSize;
}
} // namespace

llvm::Expected<KernelSKBAllocator>
KernelSKBAllocator::decode(const j::Value &Input,
                           const KernelSocketBufferLayout &L, unsigned Word) {
  using namespace execution_json;
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("skb_allocator requires an object");
  if (auto E = keys(*O, {"alignment", "layout", "capacities", "netdev"}))
    return std::move(E);
  KernelSKBAllocator A;
  auto Alignment = number(O->get("alignment"), "skb_allocator.alignment");
  if (!Alignment)
    return Alignment.takeError();
  if (*Alignment < Word || *Alignment > PageSize ||
      !std::has_single_bit(*Alignment))
    return failure("invalid skb_allocator alignment");
  A.Alignment = *Alignment;
  const auto *Layout = O->getObject("layout");
  if (!Layout)
    return failure("skb_allocator requires a layout");
  for (const auto &F : Fields) {
    auto V = number(Layout->get(F.Name), F.Name);
    if (!V)
      return V.takeError();
    if (*V > UINT32_MAX)
      return failure("invalid skb_allocator field: " + F.Name);
    A.*F.Value = *V;
  }
  for (auto [Name, Slot] :
       {std::pair{"dev", &A.Device}, std::pair{"cb", &A.Control},
        std::pair{"_nfct", &A.Conntrack},
        std::pair{"active_extensions", &A.Extensions}}) {
    if (const auto *Value = Layout->get(Name)) {
      auto Offset = number(Value, Name);
      if (!Offset)
        return Offset.takeError();
      if (*Offset >= L.Size)
        return failure("invalid optional skb_allocator field");
      *Slot = *Offset;
    }
  }
  if (Layout->size() != std::size(Fields) + A.Device.has_value() +
                            A.Control.has_value() + A.Conntrack.has_value() +
                            A.Extensions.has_value() ||
      !ordered(A, L, Word))
    return failure("invalid skb_allocator layout");

  const auto Overhead = llvm::alignTo(L.Size, A.Alignment) +
                        llvm::alignTo(A.SharedSize, A.Alignment);
  auto Requests = [&](const j::Object &Options, bool Receive) -> llvm::Error {
    const auto *Rows = Options.getArray("capacities");
    if (!Rows || Rows->empty() ||
        Rows->size() > kLinuxKernelMaxAllocations - A.Capacities.size())
      return failure("skb_allocator requires bounded capacities");
    auto &Table = Receive ? A.NetdevCapacities : A.Capacities;
    for (const auto &Entry : *Rows) {
      const auto *R = Entry.getAsObject();
      if (!R || R->size() != (Receive ? 3u : 2u))
        return failure("invalid skb_allocator capacity entry");
      auto Size = number(R->get("size"), "size");
      if (!Size)
        return Size.takeError();
      auto Capacity = number(R->get("capacity"), "capacity");
      if (!Capacity)
        return Capacity.takeError();
      const auto PageHead = R->getBoolean("head_frag");
      if (Receive && !PageHead)
        return failure("netdev capacity requires boolean head_frag");
      const uint32_t Pad = Receive ? A.NetdevPad : 0;
      if (*Size > UINT32_MAX - Pad || *Capacity % A.Alignment ||
          *Capacity < *Size + Pad || Overhead > UINT32_MAX ||
          *Capacity > UINT32_MAX - Overhead ||
          !Table
               .emplace(*Size, HeadStorage{uint32_t(*Capacity),
                                           PageHead.value_or(false)})
               .second)
        return failure("invalid or duplicate skb_allocator capacity");
    }
    return llvm::Error::success();
  };
  if (O->get("capacities") || !O->get("netdev"))
    if (auto E = Requests(*O, false))
      return std::move(E);
  if (const auto *V = O->get("netdev")) {
    const auto *N = V->getAsObject();
    if (!N || N->size() != 2 || !A.Device || *A.Device != 2 * Word)
      return failure(
          "skb_allocator.netdev requires padding, capacities and layout.dev");
    auto Pad = number(N->get("padding"), "padding");
    if (!Pad)
      return Pad.takeError();
    if (*Pad < 32 || *Pad > PageSize || !std::has_single_bit(*Pad))
      return failure("invalid skb_allocator.netdev padding");
    A.NetdevPad = *Pad;
    if (auto E = Requests(*N, true))
      return std::move(E);
  }
  return A;
}

j::Object KernelSKBAllocator::report() const {
  j::Object Layout;
  for (const auto &F : Fields)
    Layout[F.Name] = this->*F.Value;
  if (Conntrack)
    Layout["_nfct"] = *Conntrack;
  if (Extensions)
    Layout["active_extensions"] = *Extensions;
  if (Device)
    Layout["dev"] = *Device;
  if (Control)
    Layout["cb"] = *Control;
  auto Requests = [](const auto &Table, bool Receive) {
    j::Array Rows;
    for (const auto &[Size, Storage] : Table) {
      j::Object Row{{"size", Size}, {"capacity", Storage.Capacity}};
      if (Receive)
        Row["head_frag"] = Storage.PageHead;
      Rows.push_back(std::move(Row));
    }
    return Rows;
  };
  j::Object Options{{"alignment", Alignment}, {"layout", std::move(Layout)}};
  if (!Capacities.empty())
    Options["capacities"] = Requests(Capacities, false);
  if (NetdevPad)
    Options["netdev"] =
        j::Object{{"padding", NetdevPad},
                  {"capacities", Requests(NetdevCapacities, true)}};
  if (PendingCount)
    Options["tx_completion"] =
        j::Object{{"head", "0x" + llvm::utohexstr(PendingHead)},
                  {"pending", PendingCount}};
  return Options;
}

llvm::Expected<uint64_t>
KernelSKBAllocator::allocate(KernelServices &S, ExecutionBackend &CPU,
                             uint32_t Size, uint32_t Flags,
                             std::optional<uint64_t> NetDevice) const {
  const auto &Table = NetDevice ? NetdevCapacities : Capacities;
  const auto Request = Table.find(Size);
  if (Request == Table.end())
    return failure(
        NetDevice ? "missing __netdev_alloc_skb capacity for requested size"
                  : "missing __alloc_skb capacity for requested size");
  const uint32_t Pad = NetDevice ? NetdevPad : 0;
  const auto Owner = Request->second.PageHead ? PageHeadOwner : LinearOwner;
  const auto &L = *S.SocketBuffer;
  const uint64_t Capacity = Request->second.Capacity;
  const uint64_t HeadOffset = llvm::alignTo(L.Size, Alignment);
  const uint64_t Bytes =
      HeadOffset + Capacity + llvm::alignTo(SharedSize, Alignment);

  // A single workload-owned allocation keeps the header and head together.
  // Reserve the initialization writes before committing the heap allocation.
  const uint64_t Metadata = uint64_t(L.Size) + SharedSize;
  if (Metadata > kLinuxKernelMaxServiceBytes - S.Transferred)
    return failure("kernel memory helper budget exhausted");
  uint64_t Charged = S.Transferred + Metadata;
  auto Allocation = S.Heap.allocate(CPU, Bytes, Flags, Charged, {}, Owner);
  if (!Allocation)
    return Allocation.takeError();
  if (!*Allocation)
    return 0;
  S.Transferred = Charged - Metadata;
  const auto Address = *Allocation, Head = Address + HeadOffset;
  std::vector<uint8_t> Header(L.Size), Shared(SharedSize);
  const bool Small = CPU.architecture() == GuestArchitecture::X86;
  if (Small) {
    write32le(Header.data() + L.Head, Head);
    write32le(Header.data() + L.Data, Head + Pad);
    write32le(Header.data() + L.Tail, Head + Pad);
    if (NetDevice)
      write32le(Header.data() + *Device, *NetDevice);
    write32le(Header.data() + L.End, Head + Capacity);
  } else {
    write64le(Header.data() + L.Head, Head);
    write64le(Header.data() + L.Data, Head + Pad);
    write32le(Header.data() + L.Tail, Pad);
    if (NetDevice)
      write64le(Header.data() + *Device, *NetDevice);
    write32le(Header.data() + L.End, Capacity);
  }
  if (Request->second.PageHead)
    Header[Cloned] = HeadFrag;
  write16le(Header.data() + Transport, UINT16_MAX);
  write16le(Header.data() + Mac, UINT16_MAX);
  write32le(Header.data() + TrueSize, Bytes);
  write32le(Header.data() + Users, 1);
  write32le(Shared.data() + DataRef, 1);
  if (auto E =
          S.storePatches(CPU, {{Address, Header}, {Head + Capacity, Shared}}))
    return llvm::joinErrors(
        std::move(E),
        S.Heap.release(CPU, Address, 0, S.Transferred, {}, Owner));
  return Address;
}

namespace {
struct ExclusivePacket {
  KernelHeap::Allocation *Allocation;
  uint64_t Next, Prev;
  std::vector<uint8_t> Header;
};

llvm::Expected<ExclusivePacket> readExclusive(const KernelSKBAllocator &A,
                                              KernelServices &S,
                                              ExecutionBackend &CPU,
                                              uint64_t Address, bool Detached) {
  const auto It = S.Heap.Live.find(Address);
  if (It == S.Heap.Live.end() || It->second.Device ||
      (It->second.Source != LinearOwner && It->second.Source != PageHeadOwner))
    return failure(
        "socket buffer release requires a live __alloc_skb allocation");
  const auto &L = *S.SocketBuffer;
  const auto Owner = It->second.Source;
  const auto Bytes = It->second.Requested;
  const uint64_t HeadOffset = llvm::alignTo(L.Size, A.Alignment);
  const uint64_t Capacity =
      Bytes - HeadOffset - llvm::alignTo(A.SharedSize, A.Alignment);
  const uint64_t Head = Address + HeadOffset;
  std::vector<uint8_t> Header(L.Size), Shared(A.SharedSize);
  if (auto E = readKernelBytes(CPU, Address, Header, S.Transferred, "sk_buff"))
    return E;
  const bool Small = CPU.architecture() == GuestArchitecture::X86;
  auto Word = [&](uint32_t At) { return read32le(Header.data() + At); };
  auto Pointer = [&](uint32_t At) {
    return Small ? uint64_t(Word(At)) : read64le(Header.data() + At);
  };
  const uint64_t Next = Pointer(0), Prev = Pointer(Small ? 4 : 8);
  if (Detached && (Next || Prev))
    return failure("cannot release a linked sk_buff");
  if (Word(A.Users) != 1 ||
      Header[A.Cloned] != (Owner == PageHeadOwner ? HeadFrag : 0) ||
      Pointer(A.Socket) || Pointer(A.Destructor) || Pointer(A.RefDst) ||
      (A.Conntrack && Pointer(*A.Conntrack)) ||
      (A.Extensions && Header[*A.Extensions]))
    return failure("socket buffer release requires an exclusive sk_buff "
                   "without external references");
  const uint64_t Base = Small ? 0 : Head;
  const uint64_t Tail = Base + Word(L.Tail), Data = Pointer(L.Data);
  if (Word(A.TrueSize) != Bytes || Word(L.DataLength) ||
      Pointer(L.Head) != Head || Base + Word(L.End) != Head + Capacity ||
      Tail > Head + Capacity || Data < Head || Data > Tail ||
      Tail - Data != Word(L.Length))
    return failure(
        "socket buffer release requires the original linear storage");
  if (auto E = readKernelBytes(CPU, Head + Capacity, Shared, S.Transferred,
                               "skb_shared_info"))
    return E;
  const auto References = read32le(Shared.data() + A.DataRef);
  write32le(Shared.data() + A.DataRef, 0);
  if (References != 1 || std::any_of(Shared.begin(), Shared.end(),
                                     [](uint8_t V) { return V != 0; }))
    return failure(
        "socket buffer release requires pristine private skb_shared_info");
  return ExclusivePacket{&It->second, Next, Prev, std::move(Header)};
}
} // namespace

llvm::Error
KernelSKBAllocator::release(KernelServices &S, ExecutionBackend &CPU,
                            uint64_t Address,
                            std::optional<uint32_t> DeferredReason) {
  auto Packet = readExclusive(*this, S, CPU, Address, true);
  if (!Packet)
    return Packet.takeError();
  if (DeferredReason) {
    if (!Control)
      return failure(
          "deferred packet release requires skb_allocator.layout.cb");
    // dev_kfree_skb_irq_reason() transfers the final reference to the
    // per-CPU completion queue. Keep ownership in the heap so the guest
    // cannot reuse a pending packet, even if it rewrites its header.
    const bool Small = CPU.architecture() == GuestArchitecture::X86;
    auto &Header = Packet->Header;
    write32le(Header.data() + Users, 0);
    write32le(Header.data() + *Control, *DeferredReason);
    if (Small)
      write32le(Header.data(), uint32_t(PendingHead));
    else
      write64le(Header.data(), PendingHead);
    if (auto E = S.store(CPU, Address, Header))
      return E;
    Packet->Allocation->Source = KernelHeap::Allocator::PendingSocketBuffer;
    PendingHead = Address;
    ++PendingCount;
    return llvm::Error::success();
  }
  return S.Heap.release(CPU, Address, 0, S.Transferred, {},
                        Packet->Allocation->Source);
}

llvm::Error KernelSKBAllocator::purge(KernelServices &S, ExecutionBackend &CPU,
                                      uint64_t Head, uint64_t First,
                                      uint64_t Last, uint32_t Length) const {
  if (Length > S.Heap.Live.size())
    return failure("skb queue length exceeds live allocations");
  const unsigned Width = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  const uint64_t HeadEnd = Head + 2 * Width + 8;
  std::vector<QueueMemory::Field> Writes{{Head, Head, Width},
                                         {Head + Width, Head, Width},
                                         {Head + 2 * Width, 0, 4}};
  std::vector<std::pair<uint64_t, KernelHeap::Allocator>> Packets;
  // Check the complete chain and ownership before detaching the first node.
  // Following backlinks from the sentinel also rules out repeated nodes.
  uint64_t At = First, Prior = Head;
  for (uint32_t I = 0; I != Length; ++I) {
    if (At == Head || (At == Last) != (I + 1 == Length))
      return failure("inconsistent skb purge chain length");
    auto Packet = readExclusive(*this, S, CPU, At, false);
    if (!Packet)
      return Packet.takeError();
    if (Packet->Prev != Prior)
      return failure("inconsistent skb purge backlink");
    if (At < HeadEnd && Head < At + Packet->Allocation->Block)
      return failure("skb queue head overlaps a packet allocation");
    Packets.emplace_back(At, Packet->Allocation->Source);
    Writes.push_back({At, 0, Width});
    Writes.push_back({At + Width, 0, Width});
    Prior = At;
    At = Packet->Next;
  }
  if (At != Head)
    return failure("inconsistent skb purge sentinel");
  if (auto E = QueueMemory{CPU, S}.update(Writes))
    return E;
  for (auto [Address, Owner] : Packets)
    if (auto E = S.Heap.release(CPU, Address, 0, S.Transferred, {}, Owner))
      return E;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
