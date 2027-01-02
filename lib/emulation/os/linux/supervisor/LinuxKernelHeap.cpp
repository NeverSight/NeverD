//===- LinuxKernelHeap.cpp - Private allocation and memory observations --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Allocation success is governed by this workload's arena. Size classes,
/// placement and reuse are deterministic observations of the model. There
/// is no page reclaim, DMA zone or physical device behind them.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "../LinuxSysinfo.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace limits::emulation;
constexpr uint64_t ZeroSizePtr = 16;
constexpr uint32_t GFPZero = 0x100, GFPNoFail = 0x8000;
constexpr uint32_t GFPThisNode = 0x200000;
constexpr uint32_t GFPZones = 0x7; // DMA, HIGHMEM, DMA32

llvm::Error initialize(ExecutionBackend &CPU, uint64_t Address, uint64_t Bytes,
                       uint8_t Fill, uint64_t &Transferred) {
  if (Bytes > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel heap initialization budget exhausted");
  auto Allowed = CPU.canAccess(Address, Bytes, Write);
  if (!Allowed)
    return Allowed.takeError();
  if (!*Allowed)
    return failure("kernel heap storage is not writable");
  if (auto E = CPU.write(Address, std::vector<uint8_t>(Bytes, Fill)))
    return E;
  Transferred += Bytes;
  return llvm::Error::success();
}

constexpr struct {
  const char *Name;
  uint64_t LinuxSystemInfo::*Member;
} PageCounts[] = {{"totalram", &LinuxSystemInfo::TotalRAM},
                  {"freeram", &LinuxSystemInfo::FreeRAM},
                  {"sharedram", &LinuxSystemInfo::SharedRAM},
                  {"bufferram", &LinuxSystemInfo::BufferRAM},
                  {"totalhigh", &LinuxSystemInfo::TotalHigh},
                  {"freehigh", &LinuxSystemInfo::FreeHigh}};

template <unsigned Width>
llvm::Error writeMemoryInfo(ExecutionBackend &CPU, uint64_t Address,
                            uint64_t &Transferred,
                            const LinuxSystemInfo &Info) {
  const linux_model::SysinfoMemory<Width> Fields(Info);
  const auto Cost = Fields.RAM.size() + Fields.High.size();
  if (Cost > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  const auto Max = Width == 4 ? uint64_t(UINT32_MAX) : UINT64_MAX;
  if (Address > Max - (Fields.HighOffset + Fields.High.size() - 1))
    return failure("si_meminfo address overflow");
  auto Check = [&](unsigned Offset, size_t Size) -> llvm::Error {
    auto Allowed = CPU.canAccess(Address + Offset, Size, Write);
    if (!Allowed)
      return Allowed.takeError();
    if (!*Allowed)
      return failure("si_meminfo destination is not writable");
    return llvm::Error::success();
  };
  // A fault in the final fields must not partially update the first four.
  if (auto E = Check(Fields.RAMOffset, Fields.RAM.size()))
    return E;
  if (auto E = Check(Fields.HighOffset, Fields.High.size()))
    return E;
  if (auto E = CPU.write(Address + Fields.RAMOffset, Fields.RAM))
    return E;
  Transferred += Fields.RAM.size();
  if (auto E = CPU.write(Address + Fields.HighOffset, Fields.High))
    return E;
  Transferred += Fields.High.size();
  return llvm::Error::success();
}
} // namespace

llvm::Expected<KernelMemoryPages>
KernelMemoryPages::decode(const llvm::json::Value &Input, bool I386,
                          uint32_t PageBytes) {
  const auto *O = Input.getAsObject();
  if (!O || O->size() != std::size(PageCounts))
    return failure("memory_pages requires six RAM page counts");
  KernelMemoryPages Pages;
  auto &Info = Pages.Info;
  for (const auto &[Name, Member] : PageCounts) {
    auto N = execution_json::number(O->get(Name), Name);
    if (!N)
      return N.takeError();
    if (I386 && *N > UINT32_MAX)
      return failure("memory_pages count exceeds i386 unsigned long");
    Info.*Member = *N;
  }
  if (!linux_model::validRAMCounts(Info) || Info.SharedRAM > Info.TotalRAM ||
      Info.BufferRAM > Info.TotalRAM)
    return failure("inconsistent memory_pages counts");
  Info.MemUnit = PageBytes;
  return Pages;
}

llvm::json::Object KernelMemoryPages::report() const {
  llvm::json::Object O;
  for (const auto &[Name, Member] : PageCounts)
    O[Name] = "0x" + llvm::utohexstr(Info.*Member);
  return O;
}

llvm::Error KernelMemoryPages::write(ExecutionBackend &CPU, uint64_t Address,
                                     uint64_t &Transferred) const {
  if (CPU.architecture() == GuestArchitecture::X86)
    return writeMemoryInfo<4>(CPU, Address, Transferred, Info);
  return writeMemoryInfo<8>(CPU, Address, Transferred, Info);
}

bool KernelHeap::bitmapHelper(llvm::StringRef Name) {
  return Name == "bitmap_alloc" || Name == "bitmap_zalloc" ||
         Name == "bitmap_alloc_node" || Name == "bitmap_zalloc_node" ||
         Name == "bitmap_free";
}

llvm::Expected<uint64_t> KernelHeap::allocateBitmap(ExecutionBackend &CPU,
                                                    llvm::StringRef Name,
                                                    const uint64_t (&Args)[3],
                                                    uint64_t &Transferred) {
  auto Flags = uint32_t(Args[1]);
  if (Name.ends_with("_node") &&
      (uint32_t(Args[2]) != UINT32_MAX || (Flags & GFPThisNode)))
    return failure("kernel bitmap allocation requires NUMA_NO_NODE without "
                   "__GFP_THISNODE");
  if (Name.starts_with("bitmap_zalloc"))
    Flags |= GFPZero;
  // BITS_TO_LONGS rounds an unsigned int in guest unsigned long arithmetic.
  // On i386 the addition can wrap before the division.
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const unsigned Width = I386 ? 4 : 8;
  const auto Bits = uint32_t(Args[0]);
  const uint64_t Rounded = I386 ? uint32_t(Bits + 31) : uint64_t(Bits) + 63;
  return allocate(CPU, Rounded / (8 * Width) * Width, Flags, Transferred);
}

bool KernelHeap::nodeHelper(llvm::StringRef Name) {
  return Name == "__kmalloc_node" || Name == "__kmalloc_node_noprof" ||
         Name == "kvmalloc_node" || Name == "kvmalloc_node_noprof" ||
         Name == "__kvmalloc_node_noprof";
}

llvm::StringRef KernelHeap::vmallocHelper(llvm::StringRef Name) {
  if (Name == "vfree" || Name == "is_vmalloc_addr")
    return Name;
  Name.consume_back("_noprof");
  if (Name == "vmalloc" || Name == "vzalloc" || Name == "__vmalloc" ||
      Name == "vmalloc_node" || Name == "vzalloc_node" ||
      Name == "vmalloc_array" || Name == "__vmalloc_array" ||
      Name == "vcalloc" || Name == "__vcalloc")
    return Name;
  return {};
}

llvm::Expected<uint64_t> KernelHeap::allocateVirtual(ExecutionBackend &CPU,
                                                     llvm::StringRef Helper,
                                                     const uint64_t (&Args)[3],
                                                     uint64_t &Transferred) {
  const bool FlagsArgument = Helper.consume_front("__");
  const bool Array = Helper == "vmalloc_array" || Helper == "vcalloc";
  if (Helper.consume_back("_node") && uint32_t(Args[1]) != UINT32_MAX)
    return failure("virtual kernel heap requires NUMA_NO_NODE");
  const uint32_t Flags = FlagsArgument ? Args[Array ? 2 : 1] : 0;
  if (Flags & (GFPZones | GFPNoFail | GFPThisNode))
    return failure(
        "unsupported virtual allocation zone, node or no-fail policy");
  const bool Zero =
      Helper == "vzalloc" || Helper == "vcalloc" || (Flags & GFPZero);
  const uint64_t Width = Array ? Args[1] : 1;
  // Check the product before multiplying, including a guest size_t overflow.
  if (!Args[0] || !Width || Args[0] > VmallocSize / Width) {
    ++Failed;
    return 0;
  }
  return allocateVirtualBlock(CPU, Args[0] * Width, Zero, VmallocPage,
                              Transferred);
}

llvm::Expected<uint64_t>
KernelHeap::allocateVirtualBlock(ExecutionBackend &CPU, uint64_t Count,
                                 bool Zero, uint64_t Alignment,
                                 uint64_t &Transferred) {
  if (Live.size() >= kLinuxKernelMaxAllocations)
    return failure("kernel allocation tracking limit exhausted");
  const uint64_t Block = llvm::alignTo(Count, VmallocPage);
  // First fit in address order. Slab blocks live below this disjoint range.
  uint64_t Address = llvm::alignTo(vmallocBase(), Alignment);
  for (auto I = Live.lower_bound(vmallocBase()); I != Live.end(); ++I) {
    if (Address + Block <= I->first)
      break;
    Address = llvm::alignTo(I->first + I->second.Block, Alignment);
  }
  if (Address + Block > vmallocBase() + VmallocSize) {
    ++Failed;
    return 0;
  }
  if (auto E = initialize(CPU, Address, Block, Zero ? 0 : Fill, Transferred))
    return std::move(E);
  Live.emplace(Address,
               Allocation{Block, Count, Block, Allocator::Virtual, {}});
  InUse += Block;
  Peak = std::max(Peak, InUse);
  ++Allocations;
  return Address;
}

llvm::Expected<uint64_t>
KernelHeap::allocateNode(ExecutionBackend &CPU, const IntegerABI &ABI,
                         llvm::StringRef Name, const uint64_t (&Args)[3],
                         uint64_t &Transferred, uint64_t Minimum) {
  const bool KV = Name == "__kvmalloc_node_noprof";
  const bool Variable = KV || Name == "__kmalloc_node_noprof";
  if (Variable && !Node.SlabBuckets)
    return failure(Name + " requires heap.slab_buckets");
  if (KV && !Node.KVMallocAlign)
    return failure(Name + " requires heap.kvmalloc_align_arg");

  const bool Bucket = Variable && *Node.SlabBuckets;
  const bool Aligned = KV && *Node.KVMallocAlign;
  if (Bucket && Args[1])
    return failure("non-null kernel allocation buckets are unmodeled");
  const auto Count = Args[0];
  const uint64_t Alignment = Aligned ? Args[1 + Bucket] : 1;
  if (Aligned) {
    // The arena already satisfies any power-of-two alignment up to
    // the request size, with a minimum allocation unit of 16 bytes.
    if (!std::has_single_bit(Alignment) ||
        Alignment > std::max<uint64_t>(Count, 16))
      return failure("unsupported kvmalloc alignment");
  }

  // The node may be the fourth or fifth argument. On i386 these are
  // stack words, even though the first three arrive in EAX, EDX and ECX.
  const unsigned FlagsIndex = 1 + Bucket + Aligned;
  uint64_t Words[5] = {Args[0], Args[1], Args[2]};
  if (FlagsIndex > 1) {
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    for (unsigned I = 3; I <= FlagsIndex + 1; ++I) {
      auto Word = ABI.readArgument(CPU, (*SP)[0], I);
      if (!Word)
        return Word.takeError();
      Words[I] = *Word;
    }
  }
  const uint32_t Flags = Words[FlagsIndex];
  if (uint32_t(Words[FlagsIndex + 1]) != UINT32_MAX || (Flags & GFPThisNode))
    return failure("kernel heap requires NUMA_NO_NODE without __GFP_THISNODE");
  // Only a failed multi-page kvmalloc can fall back. Count the guest
  // request once, regardless of which arena supplies its storage.
  constexpr uint32_t DirectReclaim = 0x400, GFPKernel = 0xcc0;
  if ((KV || Name == "kvmalloc_node" || Name == "kvmalloc_node_noprof") &&
      Count > VmallocPage && Count <= VmallocSize && (Flags & DirectReclaim) &&
      !(Flags & (GFPZones | GFPNoFail)) &&
      Free.lower_bound(Count) == Free.end()) {
    const bool KernelFlags = (Flags & GFPKernel) == GFPKernel;
    if (!KernelFlags && !Node.KVMallocRequiresGFPKernel)
      return failure(
          "kvmalloc fallback needs gki or heap.kvmalloc_requires_gfp_kernel");
    if (KernelFlags || !*Node.KVMallocRequiresGFPKernel)
      return allocateVirtualBlock(CPU, Count, Flags & GFPZero,
                                  std::max<uint64_t>(VmallocPage, Alignment),
                                  Transferred);
  }
  return allocate(CPU, Count, Flags, Transferred, {}, Allocator::Guest,
                  Minimum);
}

llvm::Expected<uint64_t>
KernelHeap::allocateFromCache(ExecutionBackend &CPU, uint64_t Handle,
                              uint32_t Flags, std::optional<uint64_t> Count,
                              uint64_t &Transferred) {
  auto Cache = Caches.find(Handle - CacheHandleBase);
  if (Cache == Caches.end())
    return failure("allocation needs a declared kmalloc_caches slot");
  if (Count && (!*Count || *Count > Cache->second))
    return failure("allocation size does not fit the declared kmalloc cache");
  auto P = allocate(CPU, Count.value_or(Cache->second), Flags, Transferred, {},
                    Allocator::Guest, Cache->second);
  if (P && *P)
    Live.at(*P).Capacity = Cache->second;
  return P;
}

llvm::Expected<uint64_t>
KernelHeap::allocate(ExecutionBackend &CPU, uint64_t Count, uint32_t Flags,
                     uint64_t &Transferred, std::optional<uint64_t> Device,
                     Allocator Source, uint64_t Minimum) {
  if (Device) {
    const uint64_t Max =
        CPU.architecture() == GuestArchitecture::X86 ? UINT32_MAX : UINT64_MAX;
    if (!*Device || *Device > Max - 4095)
      return failure("managed allocation needs a valid guest device identity");
  }
  if (!Count)
    return ZeroSizePtr;
  if (!Size)
    return failure("kernel allocation requires an explicit heap");
  if (Flags & (GFPZones | GFPNoFail))
    return failure("kernel allocation requires a zone or no-fail policy");
  if (Live.size() >= kLinuxKernelMaxAllocations)
    return failure("kernel allocation tracking limit exhausted");
  const uint64_t Needed = std::max({uint64_t(16), Minimum, Count});
  auto I = Free.lower_bound(Needed);
  if (I == Free.end()) {
    ++Failed;
    return 0;
  }
  const auto Address = *I->second.begin();
  const auto Requested = std::bit_ceil(Needed);
  if (auto E = initialize(CPU, Address, Requested, Flags & GFPZero ? 0 : Fill,
                          Transferred))
    return std::move(E);
  auto Block = I->first;
  I->second.erase(I->second.begin());
  if (I->second.empty())
    Free.erase(I);
  while (Block > Requested) {
    Block /= 2;
    Free[Block].insert(Address + Block);
  }
  Live.emplace(Address, Allocation{Block, Count, Block, Source, Device});
  if (Device) {
    ++Managed;
    ++ManagedLive;
  }
  InUse += Block;
  Peak = std::max(Peak, InUse);
  ++Allocations;
  return Address;
}

bool KernelHeap::resizeHelper(llvm::StringRef Name) {
  return Name == "ksize" || Name == "krealloc" || Name == "krealloc_noprof" ||
         Name == "krealloc_node_align_noprof";
}

llvm::Expected<uint64_t> KernelHeap::resize(ExecutionBackend &CPU,
                                            const IntegerABI &ABI,
                                            llvm::StringRef Name,
                                            const uint64_t (&Args)[3],
                                            uint64_t &Transferred) {
  const auto Address = Args[0], Count = Args[1];
  Allocation *Old = nullptr;
  if (Address > ZeroSizePtr) {
    auto I = Live.find(Address);
    if (I == Live.end() || I->second.Source != Allocator::Guest ||
        I->second.Device)
      return failure(Name + " requires a live ordinary kernel allocation");
    Old = &I->second;
  }
  if (Name == "ksize")
    return Old ? Old->Capacity : 0;

  if (!Count) {
    if (auto E = release(CPU, Address, 0, Transferred))
      return std::move(E);
    return ZeroSizePtr;
  }
  uint32_t Flags = Args[2];
  if (Name == "krealloc_node_align_noprof") {
    // With regparm(3) the flags and node both arrive on the stack.
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto GFP = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!GFP)
      return GFP.takeError();
    auto NodeID = ABI.readArgument(CPU, (*SP)[0], 4);
    if (!NodeID)
      return NodeID.takeError();
    Flags = *GFP;
    if (uint32_t(*NodeID) != UINT32_MAX)
      return failure("krealloc requires NUMA_NO_NODE");
    // Matching allocateNode, only accept alignments the arena always honors.
    if (!std::has_single_bit(Args[2]) ||
        Args[2] > std::max<uint64_t>(16, Count))
      return failure("unsupported krealloc alignment");
  }
  if (Flags & (GFPZones | GFPNoFail | GFPThisNode))
    return failure("unsupported krealloc zone, no-fail or node policy");
  if (!Old)
    return allocate(CPU, Count, Flags, Transferred);

  const uint64_t Capacity = Old->Capacity;
  if (Count <= Capacity) {
    // Use the ordinary non-debug slab contract. A zeroed resize clears
    // the unused tail, not previously written bytes inside the new extent.
    if ((Flags & GFPZero) && Count < Capacity &&
        Node.KreallocZeroTail.value_or(true))
      if (auto E = initialize(CPU, Address + Count, Capacity - Count, 0,
                              Transferred))
        return std::move(E);
    Old->Requested = Count;
    return Address;
  }

  // A failed request must leave the original live and byte-for-byte intact.
  // Establish space before rounding an untrusted size or charging the copy.
  if (Free.lower_bound(Count) == Free.end()) {
    ++Failed;
    return 0;
  }
  const auto Block = std::bit_ceil(std::max<uint64_t>(Count, 16));
  if (Block + 2 * Capacity > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("krealloc transfer budget exhausted");
  auto Allowed = CPU.canAccess(Address, Capacity, Read);
  if (!Allowed)
    return Allowed.takeError();
  if (!*Allowed)
    return failure("krealloc source is not readable");
  std::vector<uint8_t> Bytes(Capacity);
  if (auto E = CPU.read(Address, Bytes))
    return std::move(E);
  Transferred += Capacity;
  auto Dest = allocate(CPU, Count, Flags, Transferred);
  if (!Dest || !*Dest)
    return Dest;
  if (auto E = CPU.write(*Dest, Bytes))
    return llvm::joinErrors(std::move(E), release(CPU, *Dest, 0, Transferred));
  Transferred += Capacity;
  if (auto E = release(CPU, Address, 0, Transferred))
    return std::move(E);
  return *Dest;
}

llvm::Error KernelHeap::release(ExecutionBackend &CPU, uint64_t Address,
                                std::optional<uint64_t> ZeroBytes,
                                uint64_t &Transferred,
                                std::optional<uint64_t> Device,
                                Allocator Source) {
  if (!Address || (Source != Allocator::Virtual && Address <= ZeroSizePtr))
    return llvm::Error::success();
  auto I = Live.find(Address);
  if (I == Live.end())
    return failure(Source == Allocator::Virtual
                       ? "vfree requires a live virtual allocation"
                       : "kfree requires a live kernel allocation");
  if (Device != I->second.Device || Source != I->second.Source)
    return failure("kernel allocation must be released by its original device "
                   "or allocator");
  auto Block = I->second.Block;
  if (ZeroBytes && *ZeroBytes > I->second.Requested)
    return failure("kvfree_sensitive length exceeds the live allocation");
  if (auto Count = ZeroBytes.value_or(Block))
    if (auto E = initialize(CPU, Address, Count, 0, Transferred))
      return E;
  InUse -= Block;
  if (Device)
    --ManagedLive;
  Live.erase(I);
  ++Frees;
  if (Source == Allocator::Virtual)
    return llvm::Error::success();
  while (Block != Size) {
    auto Level = Free.find(Block);
    const uint64_t Buddy = HeapBase + ((Address - HeapBase) ^ Block);
    if (Level == Free.end() || !Level->second.erase(Buddy))
      break;
    if (Level->second.empty())
      Free.erase(Level);
    Address = std::min(Address, Buddy);
    Block *= 2;
  }
  Free[Block].insert(Address);
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
