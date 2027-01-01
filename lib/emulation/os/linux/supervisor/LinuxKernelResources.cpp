//===- LinuxKernelResources.cpp - Driver queues and block majors ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay named resources in the same order as driver registrations. Queue
/// handles identify opaque, unmapped objects. Major numbers belong only to
/// this execution. The guest is responsible for cancellation and unwind.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelPrint.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

// Limit names to the untruncated common subset. Older workqueues have
// WQ_NAME_LEN 24. block/genhd.c stores the name in a 16-byte array.
constexpr size_t MaxQueueName = 23;
constexpr size_t MaxBlockName = 15;
constexpr unsigned MajorLimit = 512;
constexpr unsigned MajorBuckets = 255;

// SLAB_HWCACHE_ALIGN changed bit positions when the flag definitions
// switched to an enum. The guest heap already rounds each allocation up
// to an aligned power-of-two block. Reclaim and placement are unobserved.
constexpr uint32_t LegacyCacheAlign = 0x2000;
constexpr uint32_t LegacyTemporarySpread = 0x120000;
constexpr uint32_t CacheAlign = 0x10;

bool validCacheFlags(uint64_t Flags, bool Legacy) {
  if (!Flags)
    return true;
  return Legacy ? Flags == LegacyCacheAlign || Flags == LegacyTemporarySpread
                : Flags == CacheAlign;
}

} // namespace

llvm::Expected<std::string>
KernelDrivers::queueName(KernelServices &Services, ExecutionBackend &CPU,
                         const IntegerABI &ABI, llvm::StringRef Name,
                         const Workqueue &Queue) const {
  // alloc_workqueue(fmt, flags, max_active, ...) formats only its tail.
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  KernelVarArgs Words(CPU, ABI, (*SP)[0]);
  auto Format = Words();
  if (!Format)
    return Format.takeError();
  auto GivenFlags = Words();
  if (!GivenFlags)
    return GivenFlags.takeError();
  auto GivenMax = Words();
  if (!GivenMax)
    return GivenMax.takeError();
  if (uint32_t(*GivenFlags) != Queue.Flags ||
      uint32_t(*GivenMax) != Queue.MaxActive)
    return registrationError(
        Name, "workqueue flags, max_active or order mismatch (flags=" +
                  llvm::Twine(uint32_t(*GivenFlags)) +
                  ", max_active=" + llvm::Twine(int32_t(*GivenMax)) + ")");
  return renderFormat(Services, CPU, *Format, Words);
}

llvm::Error KernelDrivers::checkHandle(uint64_t Handle,
                                       llvm::StringRef Kind) const {
  if (Handle % 8 || Handle >= uint64_t(-4095))
    return failure("invalid " + Kind + " handle");
  if (Handle)
    for (const auto &Other : Records) {
      if (Other.usesHandle(Handle))
        return failure("duplicate " + Kind + " handle");
      if (const auto *D = std::get_if<Directory>(&Other.Resource);
          D && D->Parent == Handle)
        return failure("driver resource aliases a directory parent");
      if (const auto *C = std::get_if<DeviceClass>(&Other.Resource))
        if (C->Release == Handle || C->Private == Handle ||
            C->DeviceKObj == Handle)
          return failure("driver resource aliases a class handle");
    }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::checkUnmapped(ExecutionBackend &CPU, uint64_t Handle,
                                         llvm::StringRef Kind) {
  if (Handle)
    for (auto Access : {Read, Write, Execute}) {
      auto Mapped = CPU.canAccess(Handle, 1, Access);
      if (!Mapped)
        return Mapped.takeError();
      if (*Mapped)
        return failure(Kind + " handle aliases guest memory");
    }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::decodeResource(const j::Object &O) {
  Record R;
  if (O.get("kmem_cache")) {
    if (auto E = keys(O, {"kmem_cache", "object_size", "alignment", "cache",
                          "flags", "args_size"}))
      return E;
    auto Name = text(O, "kmem_cache", MaxNameBytes);
    if (!Name)
      return Name.takeError();
    auto Size = number(O.get("object_size"), "object_size");
    if (!Size)
      return Size.takeError();
    auto Alignment = number(O.get("alignment"), "alignment");
    if (!Alignment)
      return Alignment.takeError();
    auto Handle = number(O.get("cache"), "cache");
    if (!Handle)
      return Handle.takeError();
    if (!*Size || *Size > UINT32_MAX || *Alignment > UINT32_MAX ||
        (*Alignment &&
         (!std::has_single_bit(*Alignment) ||
          *Alignment > std::bit_ceil(std::max<uint64_t>(16, *Size)))))
      return failure("invalid kmem_cache object_size or alignment");
    uint32_t Flags = 0;
    if (auto *V = O.get("flags")) {
      auto Value = number(V, "flags");
      if (!Value)
        return Value.takeError();
      if (!validCacheFlags(*Value, true) && !validCacheFlags(*Value, false))
        return failure("unsupported kmem_cache flags");
      Flags = uint32_t(*Value);
    }
    std::optional<uint32_t> ArgsSize;
    if (auto *V = O.get("args_size")) {
      auto Length = number(V, "args_size");
      if (!Length)
        return Length.takeError();
      const bool Supported =
          *Length == 32 || *Length == 40 || (!*Length && !*Alignment);
      if (!Supported || !validCacheFlags(Flags, false))
        return failure("unsupported kmem_cache_args size, alignment or flags");
      ArgsSize = uint32_t(*Length);
    }
    if (*Handle >= CacheHandleBase && *Handle - CacheHandleBase < PageSize)
      return failure("kmem_cache handle aliases kmalloc_caches");
    if (auto E = checkHandle(*Handle, "kmem_cache"))
      return E;
    R.Symbol = std::move(*Name);
    R.Resource = SlabCache{
        *Handle, uint32_t(*Size), uint32_t(*Alignment), Flags, ArgsSize, 0, 0,
        {}};
  } else if (O.get("workqueue")) {
    if (auto E = keys(O, {"workqueue", "flags", "max_active", "queue"}))
      return E;
    auto Name = text(O, "workqueue", MaxQueueName);
    if (!Name)
      return Name.takeError();
    auto Flags = number(O.get("flags"), "flags");
    if (!Flags)
      return Flags.takeError();
    auto Max = number(O.get("max_active"), "max_active");
    if (!Max)
      return Max.takeError();
    auto Queue = number(O.get("queue"), "queue");
    if (!Queue)
      return Queue.takeError();
    if (*Flags > UINT32_MAX || *Max > INT32_MAX)
      return failure("invalid workqueue flags or max_active");
    if (auto E = checkHandle(*Queue, "workqueue"))
      return E;
    R.Symbol = std::move(*Name);
    R.Resource = Workqueue{*Queue, static_cast<uint32_t>(*Flags),
                           static_cast<uint32_t>(*Max)};
  } else {
    if (auto E = keys(O, {"block", "major", "assigned_major", "errno"}))
      return E;
    auto Name = text(O, "block", MaxBlockName);
    if (!Name)
      return Name.takeError();
    auto Major = number(O.get("major"), "major");
    if (!Major)
      return Major.takeError();
    auto Error = number(O.get("errno"), "errno");
    if (!Error)
      return Error.takeError();
    if (*Major >= MajorLimit || *Error > 4095)
      return failure("invalid block device major or errno");
    uint32_t Assigned = 0;
    if (!*Major && !*Error) {
      auto N = number(O.get("assigned_major"), "assigned_major");
      if (!N)
        return N.takeError();
      if (!*N || *N >= MajorBuckets)
        return failure("invalid dynamic block device major");
      Assigned = static_cast<uint32_t>(*N);
    } else if (O.get("assigned_major"))
      return failure(
          "assigned_major requires a successful dynamic registration");
    R.Error = static_cast<unsigned>(*Error);
    R.Symbol = std::move(*Name);
    R.Resource = BlockDevice{static_cast<uint32_t>(*Major), Assigned};
  }
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::Record::reportResource(j::Object &O) const {
  if (auto *T = std::get_if<TraceInstance>(&Resource)) {
    O["trace_array"] = Symbol;
    T->report(O);
    return;
  }

  if (auto *D = std::get_if<NetDevice>(&Resource)) {
    O["net_device"] = Symbol;
    O["size"] = Size;
    if (Address)
      O["address"] = "0x" + llvm::utohexstr(Address);
    D->report(O);
    return;
  }

  if (auto *P = std::get_if<PerNet>(&Resource)) {
    O[P->Subsystem ? "pernet_subsys" : "pernet_device"] = Symbol;
    O["address"] = "0x" + llvm::utohexstr(Address);
    O["size"] = Size;
    O["errno"] = Error;
    P->report(O);
    return;
  }

  if (auto *T = std::get_if<EmptyHashTable>(&Resource)) {
    O["rhashtable"] = Symbol;
    O["address"] = "0x" + llvm::utohexstr(Address);
    O["size"] = Size;
    T->report(O);
    return;
  }

  if (auto *Cache = std::get_if<SlabCache>(&Resource)) {
    O["kmem_cache"] = Symbol;
    O["object_size"] = Cache->Size;
    O["alignment"] = Cache->Alignment;
    if (Cache->Flags)
      O["flags"] = "0x" + llvm::utohexstr(Cache->Flags);
    if (Cache->ArgsSize)
      O["args_size"] = *Cache->ArgsSize;
    O["cache"] = "0x" + llvm::utohexstr(Cache->Handle);
    O["allocations"] = "0x" + llvm::utohexstr(Cache->Allocations);
    O["frees"] = "0x" + llvm::utohexstr(Cache->Frees);
    O["live"] = "0x" + llvm::utohexstr(Cache->Live.size());
  } else if (auto *A = std::get_if<IORegion>(&Resource)) {
    O["io_region"] = Symbol;
    O["start"] = A->Start;
    O["length"] = A->Length;
    O["region"] = "0x" + llvm::utohexstr(A->Handle);
    O["flags"] = "0x" + llvm::utohexstr(A->Flags);
    O["address_bits"] = A->Bits;
  } else if (auto *D = std::get_if<Directory>(&Resource)) {
    O[Kind] = Symbol;
    O[D->File ? "file" : "directory"] = "0x" + llvm::utohexstr(D->Handle);
    if (const auto &F = D->File) {
      O["mode"] = F->Mode;
      O["show"] = F->Show;
      O["show_address"] = "0x" + llvm::utohexstr(F->Address);
      O["data"] = "0x" + llvm::utohexstr(F->Data);
    }
    O["parent"] = "0x" + llvm::utohexstr(D->Parent);
    if (Kind == "kobject_create_and_add") {
      O["references"] = "0x" + llvm::utohexstr(D->References);
      O["detached"] = D->Detached;
    }
  } else if (auto *A = std::get_if<IRQAction>(&Resource)) {
    O["irq_action"] = Symbol;
    O["errno"] = Error;
    A->report(O);
  } else if (auto *I = std::get_if<IRQController>(&Resource)) {
    auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
    O[Kind] = Symbol;
    O["node"] = Hex(I->isDomain() ? I->Node : I->Handle);
    if (I->isDomain()) {
      O["domain"] = Hex(I->Handle);
      O["size"] = I->Count;
      O["host_size"] = I->HostSize;
      O["address"] = Hex(Address);
      if (I->Host)
        O["host_data"] = Hex(I->Host);
      for (auto [N, M] : llvm::enumerate(I->Methods)) {
        std::string K = IRQController::Names[N];
        O[K] = M.Symbol;
        O[K + "_address"] = Hex(M.Address);
      }
    }
  } else if (auto *Q = std::get_if<Workqueue>(&Resource)) {
    O["workqueue"] = Symbol;
    O["flags"] = "0x" + llvm::utohexstr(Q->Flags);
    O["max_active"] = Q->MaxActive;
    O["queue"] = "0x" + llvm::utohexstr(Q->Handle);
  } else if (std::holds_alternative<PlatformDevice>(Resource) ||
             std::holds_alternative<PlatformGroup>(Resource)) {
    reportPlatform(O);
  } else if (auto *H = std::get_if<HotplugState>(&Resource)) {
    O["cpuhp"] = Symbol;
    O["errno"] = Error;
    H->report(O);
  } else if (std::holds_alternative<TTYAllocation>(Resource) ||
             std::holds_alternative<TTYRegistration>(Resource)) {
    reportTTY(O);
  } else if (std::holds_alternative<CharacterDevice>(Resource) ||
             std::holds_alternative<DeviceClass>(Resource) ||
             std::holds_alternative<ClassDevice>(Resource)) {
    reportCharacter(O);
  } else if (usbResource()) {
    reportUSB(O);
  } else {
    const auto &B = std::get<BlockDevice>(Resource);
    O["block"] = Symbol;
    O["major"] = B.Requested;
    O["errno"] = Error;
    if (B.Assigned)
      O["assigned_major"] = B.Assigned;
  }
}

bool KernelDrivers::queueAvailable(uint64_t Queue) const {
  for (size_t I = 0; I != Records.size(); ++I)
    if (Records[I].handle() == Queue)
      return std::holds_alternative<Workqueue>(Records[I].Resource) &&
             I < Next && Records[I].active();
  return true;
}

llvm::Expected<bool> KernelDrivers::handleCache(KernelServices &Services,
                                                ExecutionBackend &CPU,
                                                const IntegerABI &ABI,
                                                llvm::StringRef Name,
                                                llvm::ArrayRef<uint64_t> Args) {
  const bool WithArgs = Name == "__kmem_cache_create_args";
  if (Name == "kmem_cache_create" || Name == "__kmem_cache_create" ||
      WithArgs) {
    if (Next == Records.size())
      return registrationError(Name,
                               "driver registration observations exhausted");
    auto &R = Records[Next];
    auto *Cache = std::get_if<SlabCache>(&R.Resource);
    if (!Cache || Cache->Size != uint32_t(Args[1]) ||
        (!WithArgs && Cache->Alignment != uint32_t(Args[2])))
      return registrationError(
          Name, "kmem_cache size, alignment or order mismatch (object_size=" +
                    llvm::Twine(uint32_t(Args[1])) + ")");
    if (WithArgs != Cache->ArgsSize.has_value())
      return registrationError(Name, "kmem_cache_args declaration mismatch");
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Flags = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Flags)
      return Flags.takeError();
    const bool Legacy = Name == "kmem_cache_create";
    if (uint32_t(*Flags) != Cache->Flags ||
        !validCacheFlags(Cache->Flags, Legacy))
      return registrationError(Name, "kmem_cache flags mismatch");
    if (!WithArgs) {
      auto Constructor = ABI.readArgument(CPU, (*SP)[0], 4);
      if (!Constructor)
        return Constructor.takeError();
      if (*Constructor)
        return registrationError(Name, "kmem_cache requires no constructor");
    } else if (!*Cache->ArgsSize) {
      if (Args[2])
        return registrationError(Name, "expected null kmem_cache_args");
    } else {
      if (!Args[2] || Args[2] % 8)
        return registrationError(Name, "expected aligned kmem_cache_args");
      // Only the leading u32 align is configurable. Require all optional
      // fields, including the constructor and any sheaf capacity, to be zero.
      uint8_t Expected[40] = {};
      llvm::support::endian::write32le(Expected, Cache->Alignment);
      auto Matches = Services.matchesInput(
          CPU, Args[2], {Expected, *Cache->ArgsSize}, "kmem_cache_args");
      if (!Matches)
        return Matches.takeError();
      if (!*Matches)
        return registrationError(Name, "kmem_cache_args mismatch");
    }
    auto Actual = Services.string(CPU, Args[0], MaxNameBytes + 1);
    if (!Actual)
      return Actual.takeError();
    if (*Actual != R.Symbol)
      return registrationError(Name, "kmem_cache name mismatch");
    if (auto E = checkUnmapped(CPU, Cache->Handle, "kmem_cache"))
      return std::move(E);
    if (auto E = CPU.writeRegister(ABI.info().Result, {Cache->Handle, 0}))
      return std::move(E);
    ++Next;
    return true;
  }
  const bool Allocate =
      Name == "kmem_cache_alloc" || Name == "kmem_cache_alloc_noprof";
  if (!Allocate && Name != "kmem_cache_free" && Name != "kmem_cache_destroy")
    return false;
  for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
    auto *Cache = std::get_if<SlabCache>(&R.Resource);
    if (!Cache || !R.active() || Args[0] != Cache->Handle)
      continue;
    if (Allocate) {
      auto Address = Services.Heap.allocate(CPU, Cache->Size, uint32_t(Args[1]),
                                            Services.Transferred, {},
                                            KernelHeap::Allocator::Slab);
      if (!Address)
        return Address.takeError();
      if (*Address) {
        Cache->Live.insert(*Address);
        ++Cache->Allocations;
      }
      if (auto E = CPU.writeRegister(ABI.info().Result, {*Address, 0}))
        return std::move(E);
    } else if (Name == "kmem_cache_free") {
      if (!Cache->Live.contains(Args[1]))
        return failure("kmem_cache_free requires an object of this cache");
      if (auto E = Services.Heap.release(CPU, Args[1], 0, Services.Transferred,
                                         {}, KernelHeap::Allocator::Slab))
        return std::move(E);
      Cache->Live.erase(Args[1]);
      ++Cache->Frees;
    } else {
      if (!Cache->Live.empty())
        return failure(
            "kmem_cache_destroy cannot release a cache with live objects");
      R.Released = ++Releases;
    }
    return true;
  }
  // kmalloc_caches use the separate, read-only pointer table.
  if (Allocate && Name == "kmem_cache_alloc")
    return false;
  return failure("no matching active cache for " + Name);
}

llvm::Expected<bool>
KernelDrivers::handleResource(KernelServices &Services, ExecutionBackend &CPU,
                              const IntegerABI &ABI, llvm::StringRef Name,
                              llvm::ArrayRef<uint64_t> Args) {
  if (Name == "alloc_netdev_mqs" || Name == "dev_alloc_name" ||
      Name == "register_netdevice" || Name == "register_netdev" ||
      Name == "unregister_netdev" || Name == "free_netdev" ||
      Name == "rtnl_lock" || Name == "rtnl_unlock")
    return netDeviceCall(Services, CPU, ABI, Name, Args);

  if (Name == "register_pernet_device" || Name == "unregister_pernet_device" ||
      Name == "register_pernet_subsys" || Name == "unregister_pernet_subsys")
    return handlePerNet(Services, CPU, ABI, Name, Args[0]);

  if (traceHelper(Name))
    return handleTrace(Services, CPU, ABI, Name, Args);

  if (irqActionHelper(Name))
    return handleIRQAction(Services, CPU, ABI, Name, Args);
  if (irqDomainHelper(Name))
    return handleIRQ(Services, CPU, ABI, Name, Args);
  if (Name == "rhashtable_init" || Name == "rhashtable_destroy")
    return handleHashTable(Services, CPU, ABI, Name, Args);

  if (ioRegionHelper(Name))
    return handleIORegion(Services, CPU, ABI, Name, Args);
  if (directoryHelper(Name))
    return handleDirectory(Services, CPU, ABI, Name, Args);
  if (platformHelper(Name))
    return handlePlatform(Services, CPU, ABI, Name, Args);
  if (Name.starts_with("kmem_cache_") || Name == "__kmem_cache_create" ||
      Name == "__kmem_cache_create_args")
    return handleCache(Services, CPU, ABI, Name, Args);
  if (Name == "device_create" || Name == "device_destroy")
    return handleClassDevice(Services, CPU, ABI, Name, Args);
  if (Name == "class_create" || Name == "__class_create" ||
      Name == "class_destroy")
    return handleClass(Services, CPU, ABI, Name, Args);
  if (Name == "__register_chrdev" || Name == "__unregister_chrdev" ||
      Name == "alloc_chrdev_region" || Name == "register_chrdev_region" ||
      Name == "unregister_chrdev_region")
    return handleCharacter(Services, CPU, ABI, Name, Args);
  if (Name == "__tty_alloc_driver" || Name == "tty_register_driver" ||
      Name == "tty_unregister_driver" || Name == "tty_driver_kref_put" ||
      Name == "tty_termios_encode_baud_rate")
    return handleTTY(Services, CPU, ABI, Name, Args);
  const auto Major = static_cast<uint32_t>(Args[0]);
  if (Name == "__cpuhp_setup_state" || Name == "__cpuhp_remove_state")
    return handleHotplug(Services, CPU, ABI, Name, Args);
  const bool Flush = waitsForQueue(Name);
  if (Flush && Services.DriverPolicy &&
      Services.DriverPolicy->IdleQueues.contains(Args[0])) {
    if (auto E = checkUnmapped(CPU, Args[0], "idle workqueue"))
      return std::move(E);
    if (Services.DeferredWork.pendingOn(Args[0]))
      return failure(Name + " cannot drain pending work");
    return true;
  }
  if (Flush || Name == "destroy_workqueue" || Name == "unregister_blkdev") {
    for (size_t I = 0; I != Next; ++I) {
      auto &R = Records[I];
      if (!R.active())
        continue;
      if (Flush || Name == "destroy_workqueue") {
        auto *Q = std::get_if<Workqueue>(&R.Resource);
        if (!Q || Args[0] != Q->Handle)
          continue;
        // A pending item would require running guest code on a worker.
        // A flush or drain observes an empty queue without releasing it.
        if (Services.DeferredWork.pendingOn(Q->Handle))
          return failure(Name + " cannot drain pending work");
        if (Flush)
          return true;
      } else {
        auto *B = std::get_if<BlockDevice>(&R.Resource);
        if (!B || Major != B->majorNumber())
          continue;
        auto DeviceName = Services.string(CPU, Args[1], MaxBlockName + 1);
        if (!DeviceName)
          return DeviceName.takeError();
        if (*DeviceName != R.Symbol)
          return failure("unregister_blkdev name mismatch");
      }
      R.Released = ++Releases;
      return true;
    }
    return failure("no matching active resource for " + Name);
  }
  const bool Allocate =
      Name == "alloc_workqueue" || Name == "alloc_workqueue_noprof";
  if (!Allocate && Name != "__register_blkdev")
    return false;
  if (Next == Records.size())
    return registrationError(Name,
                             "driver registration observations exhausted");
  auto &R = Records[Next];
  uint64_t Result = 0;
  if (Allocate) {
    auto *Q = std::get_if<Workqueue>(&R.Resource);
    if (!Q)
      return registrationError(Name,
                               "workqueue flags, max_active or order mismatch");
    auto Actual = queueName(Services, CPU, ABI, Name, *Q);
    if (!Actual)
      return Actual.takeError();
    if (*Actual != R.Symbol)
      return registrationError(Name, "workqueue name mismatch");
    if (auto E = checkUnmapped(CPU, Q->Handle, "workqueue"))
      return std::move(E);
    Result = Q->Handle;
  } else {
    auto *B = std::get_if<BlockDevice>(&R.Resource);
    if (!B || Major != B->Requested || Args[2])
      return registrationError(Name,
                               "block device major, probe or order mismatch");
    auto Actual = Services.string(CPU, Args[1], MaxBlockName + 1);
    if (!Actual)
      return Actual.takeError();
    if (*Actual != R.Symbol)
      return registrationError(Name, "block device name mismatch");
    if (!R.Error) {
      // Dynamic majors come from empty hash buckets. A fixed major can
      // share a bucket with a different number.
      for (const auto &P : llvm::ArrayRef(Records).take_front(Next)) {
        auto *Previous = std::get_if<BlockDevice>(&P.Resource);
        if (!Previous || !P.active())
          continue;
        const auto N = Previous->majorNumber();
        if (N == B->majorNumber() ||
            (B->Assigned && N % MajorBuckets == B->Assigned))
          return failure("block device major already in use");
      }
    }
    Result = R.Error ? uint64_t(0) - R.Error : B->Assigned;
  }
  if (auto E = CPU.writeRegister(ABI.info().Result,
                                 {Result & ABI.info().wordMax(), 0}))
    return std::move(E);
  ++Next;
  return true;
}
} // namespace neverd::emulation::linux_supervisor
