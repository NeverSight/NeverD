//===- LinuxKernelSKBAllocator.cpp - Linear guest socket buffer owners
//-----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
namespace j = llvm::json;
using namespace limits::emulation;
using namespace llvm::support::endian;
constexpr auto Owner = KernelHeap::Allocator::SocketBuffer;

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
  return Next(A.Socket, Word) && Next(A.RefDst, Word) &&
         Next(A.Destructor, Word) &&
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
  if (auto E = keys(*O, {"alignment", "layout", "capacities"}))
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
  for (auto [Name, Slot] : {std::pair{"_nfct", &A.Conntrack},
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
  if (Layout->size() != std::size(Fields) + A.Conntrack.has_value() +
                            A.Extensions.has_value() ||
      !ordered(A, L, Word))
    return failure("invalid skb_allocator layout");

  const auto *Requests = O->getArray("capacities");
  if (!Requests || Requests->empty() ||
      Requests->size() > kLinuxKernelMaxAllocations)
    return failure("skb_allocator requires bounded capacities");
  const auto Overhead = llvm::alignTo(L.Size, A.Alignment) +
                        llvm::alignTo(A.SharedSize, A.Alignment);
  for (const auto &Entry : *Requests) {
    const auto *R = Entry.getAsObject();
    if (!R || R->size() != 2)
      return failure("expected size and capacity in skb_allocator");
    auto Size = number(R->get("size"), "size");
    if (!Size)
      return Size.takeError();
    auto Capacity = number(R->get("capacity"), "capacity");
    if (!Capacity)
      return Capacity.takeError();
    if (*Capacity % A.Alignment || *Capacity < *Size || Overhead > UINT32_MAX ||
        *Capacity > UINT32_MAX - Overhead ||
        !A.Capacities.emplace(*Size, *Capacity).second)
      return failure("invalid or duplicate skb_allocator capacity");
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
  j::Array Requests;
  for (const auto &[Size, Capacity] : Capacities)
    Requests.push_back(j::Object{{"size", Size}, {"capacity", Capacity}});
  return j::Object{{"alignment", Alignment},
                   {"layout", std::move(Layout)},
                   {"capacities", std::move(Requests)}};
}

llvm::Expected<uint64_t> KernelSKBAllocator::allocate(KernelServices &S,
                                                      ExecutionBackend &CPU,
                                                      uint32_t Size,
                                                      uint32_t Flags) const {
  const auto Request = Capacities.find(Size);
  if (Request == Capacities.end())
    return failure("missing __alloc_skb capacity for requested size");
  const auto &L = *S.SocketBuffer;
  const uint64_t Capacity = Request->second;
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
    write32le(Header.data() + L.Data, Head);
    write32le(Header.data() + L.Tail, Head);
    write32le(Header.data() + L.End, Head + Capacity);
  } else {
    write64le(Header.data() + L.Head, Head);
    write64le(Header.data() + L.Data, Head);
    write32le(Header.data() + L.End, Capacity);
  }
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

llvm::Error KernelSKBAllocator::release(KernelServices &S,
                                        ExecutionBackend &CPU,
                                        uint64_t Address) const {
  const auto It = S.Heap.Live.find(Address);
  if (It == S.Heap.Live.end() || It->second.Source != Owner)
    return failure(
        "socket buffer release requires a live __alloc_skb allocation");
  const auto &L = *S.SocketBuffer;
  const auto Bytes = It->second.Requested;
  const uint64_t HeadOffset = llvm::alignTo(L.Size, Alignment);
  const uint64_t Capacity =
      Bytes - HeadOffset - llvm::alignTo(SharedSize, Alignment);
  const uint64_t Head = Address + HeadOffset;
  std::vector<uint8_t> Header(L.Size), Shared(SharedSize);
  if (auto E = readKernelBytes(CPU, Address, Header, S.Transferred, "sk_buff"))
    return E;
  const bool Small = CPU.architecture() == GuestArchitecture::X86;
  auto Word = [&](uint32_t At) { return read32le(Header.data() + At); };
  auto Pointer = [&](uint32_t At) {
    return Small ? uint64_t(Word(At)) : read64le(Header.data() + At);
  };
  if (Pointer(0) || Pointer(Small ? 4 : 8))
    return failure("cannot release a linked sk_buff");
  if (Word(Users) != 1 || Header[Cloned] || Pointer(Socket) ||
      Pointer(Destructor) || Pointer(RefDst) ||
      (Conntrack && Pointer(*Conntrack)) || (Extensions && Header[*Extensions]))
    return failure("socket buffer release requires an exclusive sk_buff "
                   "without external references");
  const uint64_t Base = Small ? 0 : Head;
  const uint64_t Tail = Base + Word(L.Tail), Data = Pointer(L.Data);
  if (Word(TrueSize) != Bytes || Word(L.DataLength) ||
      Pointer(L.Head) != Head || Base + Word(L.End) != Head + Capacity ||
      Tail > Head + Capacity || Data < Head || Data > Tail ||
      Tail - Data != Word(L.Length))
    return failure(
        "socket buffer release requires the original linear storage");
  if (auto E = readKernelBytes(CPU, Head + Capacity, Shared, S.Transferred,
                               "skb_shared_info"))
    return E;
  const auto References = read32le(Shared.data() + DataRef);
  write32le(Shared.data() + DataRef, 0);
  if (References != 1 || std::any_of(Shared.begin(), Shared.end(),
                                     [](uint8_t V) { return V != 0; }))
    return failure(
        "socket buffer release requires pristine private skb_shared_info");
  return S.Heap.release(CPU, Address, 0, S.Transferred, {}, Owner);
}
} // namespace neverd::emulation::linux_supervisor
