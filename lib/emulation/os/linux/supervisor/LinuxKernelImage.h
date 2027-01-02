//===- LinuxKernelImage.h - Supervisor image layout -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELIMAGE_H
#define NEVERD_EMULATION_LINUXKERNELIMAGE_H

#include "../LinuxGKI.h"
#include "LinuxKernelDMI.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelTimers.h"

#include "neverd/emulation/IntegerABI.h"
#include "neverd/emulation/Limits.h"
#include "neverd/emulation/ModuleBinding.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LinuxKernelExports.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/Support/JSON.h"

#include <array>
#include <memory>
#include <set>

namespace llvm::json {
class Value;
}

namespace neverd::emulation::linux_supervisor {
constexpr uint64_t PageSize = 4096;
constexpr uint64_t LowModuleBase = 0x40000000;
constexpr uint64_t Arm64GuestBase = LowModuleBase;
constexpr uint64_t StackBytes = limits::emulation::kLinuxKernelStackBytes;
constexpr uint64_t StackBase = 0x70000000;
constexpr uint64_t HeapBase = 0x60000000;
// Within signed PC32 range of standalone x86 modules and ADRP range of
// arm64 modules. Handles are opaque and deliberately have no mapped bytes.
constexpr uint64_t CacheTableBase = 0x30000000;
constexpr uint64_t CacheHandleBase = CacheTableBase + 2 * PageSize;
constexpr uint64_t JiffiesBase = CacheHandleBase + 2 * PageSize;
constexpr uint64_t TimerBucketBase = JiffiesBase + 2 * PageSize;
// One unmapped page per opaque external object. The module area and
// private helpers have disjoint ranges, also at the largest import count.
constexpr uint64_t OpaqueBase = 0x32000000;
static_assert(OpaqueBase +
                  limits::emulation::kLinuxKernelMaxImports * PageSize <=
              Arm64GuestBase);
constexpr uint64_t CallStackBase = StackBase + StackBytes + PageSize;
constexpr uint64_t ReturnPC = CallStackBase + StackBytes + PageSize;
constexpr uint64_t CallReturnPC = ReturnPC + 16;
constexpr uint64_t CallbackReturnPC = ReturnPC + 32;
constexpr uint64_t ReservedBytes = 2 * StackBytes + PageSize;
constexpr uint64_t GateStride = 16;

struct ImageRange {
  uint64_t Original, Guest, Size, CodeSize;
};

struct ExportTarget {
  uint64_t Address;
  std::optional<uint32_t> Version;
  bool Code;
};

// Bus and heap declarations are internal to the corresponding linked
// module options. They cannot be selected through import_kinds/import_data.
enum class ImportKind {
  Function,
  Opaque,
  Data,
  PerCPU,
  BusFunction,
  HeapFunction,
  HeapCaches
};
struct KernelImport {
  ImportKind Kind;
  // PerCPU relocations use an offset from the guest's FS, GS or TPIDR_EL1 base.
  uint64_t Address = 0;
  uint64_t Size = 0;
  bool Writable = false;
  // Only explicitly selected i386 data pages use a direct-map address.
  uint32_t I386PageOffset = 0;
};

/// Earlier supplied images and explicit standalone module observations.
struct KernelProviders {
  llvm::StringMap<ExportTarget> Exports;
  llvm::StringMap<KernelImport> Declarations;
  bool QSpinlocks = false;
  bool QRWLocks = false;
  // In shared mode, check for unused names once after the primary link.
  bool ShareImports = false;
  llvm::Error
  checkDeclarations(const std::map<std::string, KernelImport> &Used) const;
  bool empty() const {
    return Exports.empty() && Declarations.empty() && !QSpinlocks && !QRWLocks;
  }
  uint64_t NextModule = 0;
  llvm::Error append(Arch ISA, const ModuleMappingPlan &Plan);
};

/// Machine-order register for a standalone __x86_indirect_thunk_<reg>.
/// The gate executes the register jump on the checked guest CPU.
std::optional<uint8_t> x86IndirectThunkRegister(llvm::StringRef Name,
                                                bool I386);

/// The service runs before the instruction at ServiceOffset. Both values
/// are byte counts in immutable, guest-executed import text.
struct KernelGateCode {
  unsigned Size;
  unsigned ServiceOffset = 0;
};
struct KernelGate {
  std::string Name;
  KernelGateCode Code;
};

bool isCompletionWait(llvm::StringRef Name);
inline bool isRWSpin(llvm::StringRef Name) {
  return Name.starts_with("_raw_read_") || Name.starts_with("_raw_write_");
}
inline bool isDevicePacketFreeAny(llvm::StringRef Name) {
  return Name == "__dev_kfree_skb_any" || Name == "dev_kfree_skb_any_reason";
}
std::optional<KernelGateCode> emitIRQGate(Arch ISA, llvm::StringRef Name,
                                          uint8_t *Gate);

/// Owned by the published instance. Only original file-backed code may start
/// a call. A module may have a different translation for every allocated
/// section.
struct KernelLayout final : ModuleRuntimeData {
  bool Relocatable = false;
  std::optional<uint64_t> AnalysisBase;
  std::optional<uint32_t> KernelPageSize;
  std::optional<ImageRange> PerCPU;
  std::vector<ImageRange> Ranges;
  /// Sorted arm64 literal slots can share an executable page with code.
  std::vector<uint64_t> BootPointers;
  std::map<uint64_t, KernelGate> Imports;
  std::map<std::string, KernelImport> DeclaredImports;
  llvm::StringMap<ExportTarget> Exports;
  uint64_t Relocations = 0;
  uint64_t BoundSymbols = 0, CheckedVersions = 0;
  const void *typeID() const override {
    static const char Kind = 0;
    return &Kind;
  }
  bool executable(uint64_t Address, uint64_t Size = 1) const;
  const ImageRange *range(uint64_t Address) const;
  void recordExports(Arch ISA, llvm::ArrayRef<LinuxKernelExport> Entries,
                     ModuleMappingPlan &Plan);
  llvm::Expected<std::optional<uint64_t>>
  resolveSymbol(llvm::StringRef,
                const std::optional<modules::ModuleSymbol> &) const override;
};

/// The CPU seen by x86_match_cpu. Neither CPUID on the host nor the
/// release string determines the layout of kernel match tables.
struct KernelX86CPU {
  enum class IDLayout { Legacy, Flags, Typed, Platform };
  IDLayout Format = IDLayout::Legacy;
  unsigned Vendor = 0, Family = 0, Model = 0, Stepping = 0;
  unsigned Type = 0, PlatformID = 0;
  bool Hybrid = false;
  std::set<unsigned> Features;
  bool typed() const {
    return Format == IDLayout::Typed || Format == IDLayout::Platform;
  }
  static llvm::Expected<KernelX86CPU> decode(const llvm::json::Value &Input);
  llvm::json::Object report() const;
  llvm::Expected<uint64_t> match(ExecutionBackend &CPU, uint64_t Address,
                                 uint64_t &Transferred) const;
};

/// An explicit si_meminfo observation in guest pages. It does not change
/// the allocation arena or report the host's RAM.
struct KernelMemoryPages {
  LinuxSystemInfo Info;
  static llvm::Expected<KernelMemoryPages>
  decode(const llvm::json::Value &Input, bool I386, uint32_t PageBytes);
  llvm::json::Object report() const;
  llvm::Error write(ExecutionBackend &CPU, uint64_t Address,
                    uint64_t &Transferred) const;
};

/// A deterministic workload-owned allocator. The caller supplies the size
/// and initial contents of ordinary allocations. No host pointers escape.
struct KernelHeap {
  // CONFIG_SLAB_BUCKETS inserts an argument after size. Newer kvmalloc
  // also takes an alignment. Neither change renames the import.
  struct NodeABI {
    std::optional<bool> SlabBuckets, KVMallocAlign, KVMallocRequiresGFPKernel;
    std::optional<bool> KreallocZeroTail;
  } Node;
  uint64_t Size = 0;
  uint64_t VmallocSize = 0;
  uint32_t VmallocPage = 0;
  uint8_t Fill = 0;
  uint64_t InUse = 0, Peak = 0, Allocations = 0, Frees = 0, Failed = 0;
  enum class Allocator {
    Guest,
    Virtual,
    TTY,
    USB,
    DeviceClass,
    Slab,
    URB,
    IRQDomain,
    BucketTable,
    NetworkNamespace,
    NetDevice,
    SocketBuffer,
    SocketBufferPageHead,
    PendingSocketBuffer,
    DMA
  };
  struct Allocation {
    // Buddy extent, valid request, and kmalloc object size. A declared
    // cache can expose e.g. 96 bytes in a 128-byte allocator block.
    uint64_t Block, Requested, Capacity;
    Allocator Source;
    std::optional<uint64_t> Device;
  };
  uint64_t Managed = 0, ManagedLive = 0;
  std::map<uint64_t, Allocation> Live;
  std::map<uint64_t, std::set<uint64_t>> Free;
  /// Byte offsets of guest pointers in kmalloc_caches to object sizes.
  std::map<uint64_t, uint64_t> Caches;
  llvm::Expected<uint64_t>
  allocateNode(ExecutionBackend &CPU, const IntegerABI &ABI,
               llvm::StringRef Name, const uint64_t (&Args)[3],
               uint64_t &Transferred, uint64_t Minimum = 0);
  llvm::Expected<uint64_t> allocateFromCache(ExecutionBackend &CPU,
                                             uint64_t Handle, uint32_t Flags,
                                             std::optional<uint64_t> Count,
                                             uint64_t &Transferred);
  /// The virtual arena occupies the high end of the private heap range.
  uint64_t vmallocBase() const {
    return HeapBase + limits::emulation::kLinuxKernelMaxHeap - VmallocSize;
  }
  bool isVmallocAddress(uint64_t Address) const {
    return Address - vmallocBase() < VmallocSize;
  }
  static bool resizeHelper(llvm::StringRef Name);
  llvm::Expected<uint64_t> resize(ExecutionBackend &CPU, const IntegerABI &ABI,
                                  llvm::StringRef Name,
                                  const uint64_t (&Args)[3],
                                  uint64_t &Transferred);
  static bool bitmapHelper(llvm::StringRef Name);
  llvm::Expected<uint64_t> allocateBitmap(ExecutionBackend &CPU,
                                          llvm::StringRef Name,
                                          const uint64_t (&Args)[3],
                                          uint64_t &Transferred);
  static bool nodeHelper(llvm::StringRef Name);
  static llvm::StringRef vmallocHelper(llvm::StringRef Name);
  llvm::Expected<uint64_t> allocateVirtualBlock(ExecutionBackend &CPU,
                                                uint64_t Count, bool Zero,
                                                uint64_t Alignment,
                                                uint64_t &Transferred);
  llvm::Expected<uint64_t> allocateVirtual(ExecutionBackend &CPU,
                                           llvm::StringRef Helper,
                                           const uint64_t (&Args)[3],
                                           uint64_t &Transferred);
  /// Minimum controls the physical block, Count the valid request length.
  llvm::Expected<uint64_t> allocate(ExecutionBackend &CPU, uint64_t Count,
                                    uint32_t Flags, uint64_t &Transferred,
                                    std::optional<uint64_t> Device = {},
                                    Allocator Source = Allocator::Guest,
                                    uint64_t Minimum = 0);
  /// ZeroBytes is a prefix of the request. Only kfree_sensitive clears the
  /// entire allocator block, represented by std::nullopt.
  llvm::Error release(ExecutionBackend &CPU, uint64_t Address,
                      std::optional<uint64_t> ZeroBytes, uint64_t &Transferred,
                      std::optional<uint64_t> Device = {},
                      Allocator Source = Allocator::Guest);
};

// dev_driver_string() follows at most one of the three pointers. The
// selected device_driver, bus_type or class starts with its name pointer.
struct DeviceNameLayout {
  uint32_t Driver, Bus, Class;
  static constexpr uint64_t Empty = CacheTableBase - 2 * PageSize;
};

struct RateLimitABI {
  static constexpr unsigned MaxLockSize = 256;
  unsigned LockSize;
  bool FlagsFirst;
  bool Remaining;
};

/// Clock observations. An initial jiffies offset and clock offsets
/// cannot be recovered from the tick frequency.
struct KernelTime {
  std::optional<uint64_t> Jiffies, TickHz;
  std::optional<uint64_t> MonotonicNS, RealtimeNS, BoottimeNS, TAINs, RawNS;
  uint64_t minimumSleepTicks(uint32_t Msecs, uint64_t WordMax) const;
  llvm::Expected<uint64_t> sleepMilliseconds(uint64_t Ticks,
                                             uint64_t WordMax) const;
};

/// One closed Open Firmware property set per node. A device, its fwnode
/// and its device_node are distinct typed guest identities.
struct KernelDeviceTree {
  static constexpr uint64_t Base = 0x31000000;
  enum class Handle { Device, FirmwareNode, OFNode };
  struct Property {
    size_t Offset, Length;
  };
  std::map<std::pair<Handle, uint64_t>, size_t> Handles;
  std::vector<llvm::StringMap<Property>> Nodes;
  std::vector<uint8_t> Data;
  uint64_t Properties = 0, Bytes = 0;
  bool EmptyOFStringIsMalformed = false;
};
llvm::Expected<KernelDeviceTree>
decodeDeviceTree(const llvm::json::Value &Input, bool I386);

/// Ordered __request_module calls in a standalone module. Borrow the kernel
/// format grammar, never run a host loader or infer module availability.
class KernelModuleRequests {
  struct Request {
    std::string Name;
    bool Wait;
    int32_t Result;
  };
  std::vector<Request> Items;
  size_t Next = 0;

public:
  static llvm::Expected<KernelModuleRequests> decode(const llvm::json::Value &V,
                                                     bool I386);
  bool empty() const { return Items.empty(); }
  llvm::Expected<uint64_t> consume(uint8_t Wait, llvm::StringRef Name);
  llvm::json::Object report() const;
};

/// Read-only snapshots of page-aligned guest I/O memory. Each successful
/// mapping owns private backing until the matching iounmap.
class KernelIOMappings {
public:
  static constexpr uint64_t Base = 0x3c000000;
  static bool handles(llvm::StringRef Name);
  static llvm::Expected<KernelIOMappings> decode(const llvm::json::Value &Input,
                                                 GuestArchitecture ISA,
                                                 uint32_t Granule);
  bool empty() const { return Requests.empty(); }
  bool contains(uint64_t Address) const;
  unsigned addressBits() const { return empty() ? 0 : AddressBits; }
  uint64_t reserved() const { return Reserved; }
  llvm::Error enter(ExecutionBackend &CPU, const IntegerABI &ABI,
                    llvm::StringRef Name, const uint64_t (&Args)[3]);
  llvm::json::Object report() const;

private:
  struct PCIBar {
    uint64_t Device, Bar, Start, Length, MaxLength, Offset = 0;
  };
  struct Request {
    std::string Function;
    uint64_t Physical, Size, Page, Offset;
    std::optional<PCIBar> PCI;
    std::optional<uint64_t> Protection;
    std::vector<uint8_t> Storage;
    bool Active = false;
    uint64_t address() const { return Storage.empty() ? 0 : Page + Offset; }
  };
  static llvm::Error decodePCI(Request &R, const llvm::json::Object &Row,
                               uint64_t Limit, bool I386);
  std::vector<Request> Requests;
  uint64_t Reserved = 0, Next = 0, Released = 0;
  unsigned AddressBits = 64;
};

/// Ordered firmware requests. Successful image loads own separate
/// read-only mappings until the module releases their descriptor.
struct KernelFirmware {
  static constexpr uint64_t Base = 0x38000000;
  struct Async {
    std::string Callback, CompletionSymbol;
    uint64_t Entry = 0, Completion = 0;
    std::optional<uint64_t> Context;
    uint32_t GFP = 0;
    bool UEvent = false;
  };
  struct Delivery {
    size_t Index;
    uint64_t Entry, Address, Context, Completion;
    std::string Wait;
    uint64_t Timeout = 0;

    bool ready() const { return !Completion || !Wait.empty(); }
  };
  struct Request {
    std::string Function, Name;
    uint64_t Device = 0, Error = 0, Address = 0;
    uint64_t Capacity = 0, Offset = 0;
    std::vector<uint8_t> Storage, Payload;
    std::optional<Async> Work;
    bool Active = false;
  };
  std::vector<Request> Requests;
  uint64_t Reserved = 0, Next = 0, Active = 0, Released = 0;
  uint64_t Buffered = 0, Copied = 0;
  uint64_t AsyncRequests = 0, Module = 0, Callbacks = 0, Missing = 0,
           Rejected = 0;
  bool UsesWait = false;
  std::optional<Delivery> Pending;
  llvm::Error bind(const modules::ModuleImage &Image,
                   const KernelLayout &Layout, unsigned Width);
  llvm::Error publish(ExecutionBackend &CPU, Request &R);
  static bool isRequest(llvm::StringRef Name);
  llvm::Error release(ExecutionBackend &CPU, uint64_t Address);
};
llvm::Expected<KernelFirmware> decodeFirmware(const llvm::json::Value &Input,
                                              bool I386);

/// An observed delay at the module ABI boundary. Only a matching call
/// commits the validated clock samples and guest jiffies word.
struct KernelDelay {
  std::string Function;
  uint64_t First = 0, Second = 0;
  uint32_t State = 0;
  KernelTime After;
  /// Guest return value in ticks for schedule_timeout*, milliseconds for
  /// msleep_interruptible.
  std::optional<uint64_t> Remaining;
  static bool isTimeout(llvm::StringRef Name);
};
llvm::Expected<std::vector<KernelDelay>>
decodeDelays(const llvm::json::Value &Input, const KernelTime &Initial,
             bool ExtraSleepTick, uint64_t WordMax);

/// Single regulator consumers, including handles supplied by the caller
/// and enable references owned by managed convenience functions.
struct KernelSupplies {
  struct Counts {
    size_t Live = 0, Enabled = 0;
  } Current;
  struct Transaction {
    std::string Function, Supply;
    uint64_t Handle = 0;
    std::array<uint32_t, 2> Parameters{};
    unsigned Count = 0;
    std::optional<uint64_t> Result;
    Counts After;
  };
  std::vector<Transaction> Transactions;
  size_t Next = 0;
};
llvm::Expected<KernelSupplies> decodeSupplies(const llvm::json::Value &Input,
                                              bool I386);

/// Ordered Linux regulator_bulk_data calls. Offsets and stride are
/// selected from the exact guest layout, including the optional load field.
struct KernelRegulators {
  struct Supply {
    std::string Name;
    uint64_t Consumer = 0;
    uint32_t Load = 0;
  };
  struct Group {
    uint64_t Address = 0;
    std::vector<Supply> Supplies;
  };
  struct Transaction {
    std::string Function;
    size_t Index = 0;
    uint64_t Device = 0;
    uint32_t Error = 0;
    std::vector<uint32_t> Errors;
    size_t Live = 0, Enabled = 0;
  };
  unsigned Stride = 0, Consumer = 0, Load = 0, Status = 0;
  std::vector<Group> Groups;
  std::vector<Transaction> Transactions;
  size_t Next = 0;
};
llvm::Expected<KernelRegulators>
decodeRegulators(const llvm::json::Value &Input, bool I386);

/// A runtime PM operation reads the current device fields at the time of
/// the call. Inline get_noresume / put_noidle update the same guest counter.
struct KernelRuntimePM {
  struct Layout {
    uint32_t Usage = 0, Depth = 0, Status = 0, Error = 0;
    std::optional<uint32_t> Last, Delay;
    uint32_t InterfaceDev = 0, DeviceParent = 0, LastBusy = 0;
  } Fields;
  struct Transaction {
    std::string Function;
    uint64_t Device = 0, Parent = 0;
    std::optional<uint32_t> Argument, ExpectedUsage;
    uint32_t Error = 0;
    bool Boolean = false, Defer = false, Latch = false;
  };
  std::vector<Transaction> Transactions;
  size_t Next = 0;
};
llvm::Expected<KernelRuntimePM> decodeRuntimePM(const llvm::json::Value &Input,
                                                bool I386);

/// Single reset lines. Only consume a transition after matching the
/// actual helper call, including the getter ABI and connection string.
struct KernelResets {
  struct Counts {
    size_t Live = 0, Acquired = 0, DeassertCount = 0, TriggeredCount = 0;
  } Current;
  struct Transaction {
    std::string Function;
    std::optional<std::string> Connection;
    uint64_t Handle = 0;
    uint32_t Index = 0, Flags = 0;
    bool Get = false;
    std::optional<uint64_t> Result;
    Counts After;
  };
  std::vector<Transaction> Transactions;
  size_t Next = 0;
  bool FlagsABI = false;
};
llvm::Expected<KernelResets> decodeResets(const llvm::json::Value &Input,
                                          bool I386);

/// Clock calls carry validated argument words and the reference counts
/// that become visible only after a successful replay of each call.
struct KernelClocks {
  struct Counts {
    size_t Live = 0, Prepared = 0, Enabled = 0;
  } Current;
  struct Transaction {
    std::string Function;
    std::optional<std::string> Connection;
    std::array<uint64_t, 3> Arguments{};
    unsigned Count = 1;
    std::optional<uint64_t> Result;
    Counts After;
  };
  std::vector<Transaction> Transactions;
  size_t Next = 0;
};
llvm::Expected<KernelClocks> decodeClocks(const llvm::json::Value &Input,
                                          bool I386);

/// Guest net_device objects that have not entered the linkwatch subsystem.
struct KernelCarrier {
  uint32_t State = 0, Registration = 0;
  std::set<uint64_t> Devices;
  uint64_t Up = 0, Down = 0, Unchanged = 0, Events = 0;
  static llvm::Expected<KernelCarrier> decode(const llvm::json::Value &Input,
                                              bool I386);
};

/// Initialized device objects whose final release belongs to the caller.
struct KernelDeviceRefs {
  uint32_t Offset = 0;
  std::set<uint64_t> Devices;
  uint64_t Gets = 0, Puts = 0, NullCalls = 0;
  static llvm::Expected<KernelDeviceRefs> decode(const llvm::json::Value &Input,
                                                 bool I386);
};

/// Coherent allocations backed only by the guest heap. The device address
/// comes from the observation and never acts as a host or guest pointer.
struct KernelDMABuffers {
  struct Request {
    uint64_t Device, Size, GFP;
    std::optional<uint64_t> Handle;
  };
  static llvm::Expected<KernelDMABuffers> decode(const llvm::json::Value &Input,
                                                 bool I386, uint32_t Page);
  std::vector<Request> Requests;
  std::map<uint64_t, size_t> Live;
  size_t Next = 0, Failures = 0, Freed = 0;
  bool Narrow = false;
};

/// Observed driver negotiation. No DMA mappings or transfers are implied.
struct KernelDMAMasks {
  struct Transaction {
    std::string Function;
    uint64_t Device, Mask;
    bool Supported;
  };
  static bool handles(llvm::StringRef Name);
  uint32_t Pointer = 0, Coherent = 0;
  bool Narrow = false;
  std::optional<uint32_t> SkipSyncBit, CoherentBit, Ops;
  std::vector<Transaction> Transactions;
  size_t Next = 0, Errors = 0;
};
llvm::Expected<KernelDMAMasks> decodeDMAMasks(const llvm::json::Value &Input,
                                              bool I386);

/// Reservations of the six standard BARs on declared guest PCI devices.
class KernelPCIRegions {
public:
  static bool handles(llvm::StringRef Name);
  static llvm::Expected<KernelPCIRegions> decode(const llvm::json::Value &Input,
                                                 bool I386);
  bool empty() const { return Devices.empty(); }
  llvm::Error enter(ExecutionBackend &CPU, const IntegerABI &ABI,
                    llvm::StringRef Name, llvm::ArrayRef<uint64_t> Args);
  llvm::json::Object report() const;

private:
  struct Device {
    uint8_t Memory = 0, IO = 0, Busy = 0, Owned = 0, Exclusive = 0;
  };
  std::map<uint64_t, Device> Devices;
  uint64_t Requests = 0, Releases = 0, Conflicts = 0;
};

/// Driver-visible pci_dev state, independent of host PCI resources.
struct KernelPCIDevice {
  struct Transaction {
    std::string Function;
    uint64_t Device = 0;
    uint32_t Error = 0;
    std::optional<uint32_t> ExpectedCount;
  };
  static bool handles(llvm::StringRef Name);
  uint32_t EnableCount = 0, MasterBit = 0;
  std::vector<Transaction> Transactions;
  size_t Next = 0, Errors = 0;
};
llvm::Expected<KernelPCIDevice> decodePCIDevice(const llvm::json::Value &Input,
                                                bool I386);

/// One observed device or bus access, including the PCI BIOS result.
struct PCIConfigTransaction {
  static bool isLookup(llvm::StringRef Name);
  std::string Function;
  uint64_t Target = 0;
  std::optional<uint8_t> DevFn;
  std::optional<uint16_t> Capability;
  // Configuration byte offset, or the predecessor for a capability search.
  uint16_t Offset = 0;
  uint8_t Width = 0, Status = 0;
  bool IsWrite = false;
  std::optional<uint32_t> Value;
};
llvm::Expected<std::vector<PCIConfigTransaction>>
decodePCIConfig(const llvm::json::Value &Input, bool I386);

/// One GPIO consumer call. Descriptor values are opaque guest identities,
/// scoped to the acquisition and release operations in this stream.
struct GPIOTransaction {
  enum class Kind { Get, Put, Read, Write, Input, Output, IRQ, ChipData };
  Kind Operation = Kind::Get;
  std::string Function, Connection;
  uint64_t Device = 0, Descriptor = 0;
  uint64_t Chip = 0, Data = 0;
  uint32_t Index = 0, Flags = 0, Value = 0, Error = 0;
  bool ReturnsStatus = false;
};
llvm::Expected<std::vector<GPIOTransaction>>
decodeGPIO(const llvm::json::Value &Input, bool I386);

/// One observed access to a driver-owned register map. Map identifies
/// the opaque guest pointer, never an address to access on the host.
struct RegmapTransaction {
  std::string Function;
  uint64_t Map = 0;
  uint32_t Register = 0, Value = 0, Mask = 0, Error = 0;
  bool Force = false, Changed = false;
  uint32_t Width = 1;
  std::vector<uint8_t> Bytes;
};
llvm::Expected<std::vector<RegmapTransaction>>
decodeRegmap(const llvm::json::Value &Input, bool I386);

/// Only this window represents user memory for the module's uaccess
/// helpers. File offsets remain kernel loff_t values on every ABI.
struct KernelUserBuffer {
  static constexpr uint64_t Base = 0x68000000;
  uint64_t Size = 0;
  uint64_t ToUser = 0, FromUser = 0, ZeroFilled = 0, Faults = 0;
  enum class Operation {
    None,
    Read,
    Write,
    MemoryRead,
    CopyTo,
    CopyFrom,
    RawCopyFrom
  };
  Operation operation(llvm::StringRef Name, bool Arm64) const;
  uint64_t prefix(uint64_t Address, uint64_t Count) const;
  bool overlaps(uint64_t Address, uint64_t Count) const;
};
static_assert(HeapBase + limits::emulation::kLinuxKernelMaxHeap <
              KernelUserBuffer::Base);
static_assert(KernelUserBuffer::Base +
                  limits::emulation::kLinuxKernelMaxServiceBytes <
              StackBase);

/// An observation at i2c_transfer, __i2c_transfer or the single-buffer
/// client wrapper. The handle is compared without following it.
struct I2CTransaction {
  struct Message {
    uint16_t Address = 0, Flags = 0, Length = 0;
    std::vector<uint8_t> Bytes;
    bool input() const { return Flags & 0x0001; }
    bool receiveLength() const { return Flags & 0x0400; }
  };
  std::string Function;
  uint64_t Handle = 0;
  std::vector<Message> Messages;
  uint16_t Completed = 0, Error = 0;
};
llvm::Expected<std::vector<I2CTransaction>>
decodeI2C(const llvm::json::Value &Input, bool I386);

/// One transaction at the Linux i2c_smbus_* API boundary. Client is an
/// opaque guest i2c_client pointer. Word values already use CPU byte order.
struct SMBusTransaction {
  enum class Protocol { Byte, ByteData, WordData, Block, I2CBlock };
  Protocol Kind = Protocol::Byte;
  std::string Function;
  uint64_t Client = 0;
  bool IsRead = false;
  uint8_t Command = 0, Length = 0;
  uint16_t Value = 0, Error = 0;
  std::vector<uint8_t> Bytes;
};
llvm::Expected<std::vector<SMBusTransaction>>
decodeSMBus(const llvm::json::Value &Input, bool I386);

/// An ordered observation at the synchronous Linux USB control API.
/// The device is a guest pointer. The supervisor never follows it.
struct USBControlTransaction {
  std::string Function;
  uint64_t Device = 0;
  uint32_t PipeOrEndpoint = 0, Timeout = 0, MemFlags = 0;
  uint16_t Value = 0, Index = 0, Length = 0, Error = 0, Transferred = 0;
  uint8_t Request = 0, RequestType = 0;
  std::vector<uint8_t> Bytes;
  bool input() const { return RequestType & 0x80; }
};
llvm::Expected<std::vector<USBControlTransaction>>
decodeUSBControl(const llvm::json::Value &Input, bool I386);

/// Explicit initializer writes for a non-RT, non-debug LP64 mutex.
/// The presence of vendor fields alone does not imply they are cleared.
enum class KernelMutexLayout { ILP32OSQ, LP64OSQ, LP64OSQClearOEM };

/// Non-RT rw_semaphore with an optimistic spin queue and wait_list.
/// The initializer may clear three additional Android words on LP64.
enum class KernelRWSemLayout { ListOSQ, ListOSQClearAndroid };

/// Byte offsets from the selected kernel's struct sk_buff. A kernel
/// release alone cannot determine them, even for the same architecture.
struct KernelSocketBufferLayout {
  uint32_t Size, Length, DataLength, Tail, End, Head, Data;
  static llvm::Expected<KernelSocketBufferLayout>
  decode(const llvm::json::Value &Input, unsigned WordSize);
  llvm::json::Object report() const;
};

/// Only decoded, admitted supervisor inputs can cross a model boundary.
/// Inspecting the instruction leaves its state unchanged until it is charged.
struct KernelX86Instruction {
  enum class Kind { CPUID, In, Out };
  Kind Operation;
  uint32_t Size;
  unsigned Bytes;
  std::optional<uint8_t> Immediate;
  static llvm::Expected<std::optional<KernelX86Instruction>>
  inspect(ExecutionBackend &CPU, uint64_t PC, uint32_t Size);
  llvm::Error advance(ExecutionBackend &CPU, uint64_t &PC) const;
};

struct KernelServices;

/// A module's linear, exclusively owned socket buffers. The caller supplies
/// the usable head capacity for each request, independently of BTF offsets.
struct KernelSKBAllocator {
  uint32_t Alignment = 0, SharedSize = 0, DataRef = 0;
  uint32_t Socket = 0, RefDst = 0, Destructor = 0, Cloned = 0;
  uint32_t Transport = 0, Mac = 0, TrueSize = 0, Users = 0;
  std::optional<uint32_t> Conntrack, Extensions, Device, Control;
  // Private NET_TX completion list. No softirqs run during a guest call.
  uint64_t PendingHead = 0;
  uint32_t PendingCount = 0;
  struct HeadStorage {
    uint32_t Capacity;
    bool PageHead;
  };
  uint32_t NetdevPad = 0;
  std::map<uint32_t, HeadStorage> Capacities, NetdevCapacities;
  static llvm::Expected<KernelSKBAllocator>
  decode(const llvm::json::Value &Input, const KernelSocketBufferLayout &Layout,
         unsigned WordSize);
  llvm::json::Object report() const;
  llvm::Expected<uint64_t>
  allocate(KernelServices &S, ExecutionBackend &CPU, uint32_t Size,
           uint32_t Flags, std::optional<uint64_t> NetDevice = {}) const;
  llvm::Error release(KernelServices &S, ExecutionBackend &CPU,
                      uint64_t Address, std::optional<uint32_t> DeferredReason);
  llvm::Error purge(KernelServices &S, ExecutionBackend &CPU, uint64_t Head,
                    uint64_t First, uint64_t Last, uint32_t Length) const;
};
class KernelCPUID {
public:
  static constexpr uint64_t ReturnGate = ReturnPC + 48;
  static llvm::Expected<KernelCPUID> decode(const llvm::json::Value &Input,
                                            KernelImports &Imports, bool I386);
  bool empty() const { return Queries.empty(); }
  bool paravirtual() const { return Slot.has_value(); }
  llvm::json::Object report() const;
  llvm::Error execute(ExecutionBackend &CPU, const KernelX86Instruction &I,
                      uint64_t &PC);
  llvm::Error call(KernelServices &Services, ExecutionBackend &CPU,
                   const IntegerABI &ABI);

private:
  struct Query {
    bool PV;
    uint32_t Leaf, Subleaf, A, B, C, D;
  };
  llvm::Expected<Query> match(bool PV, uint32_t Leaf, uint32_t Subleaf) const;
  std::vector<Query> Queries;
  size_t Next = 0;
  std::optional<uint64_t> Slot;
};

/// Ordered guest port transactions. The same records serve x86 IN/OUT
/// instructions and the arm64 logic_pio helper ABI.
class KernelPortIO {
public:
  static llvm::Expected<KernelPortIO> decode(const llvm::json::Value &Input);
  bool empty() const { return Transactions.empty(); }
  llvm::json::Object report() const;

  llvm::Error logic(ExecutionBackend &CPU, const IntegerABI &ABI,
                    llvm::StringRef Name, uint64_t First, uint64_t Second);

  llvm::Error execute(ExecutionBackend &CPU, const KernelX86Instruction &I,
                      uint64_t &PC);

private:
  struct Transaction {
    bool Input;
    unsigned Bytes;
    uint16_t Port;
    uint32_t Value;
  };
  llvm::Expected<uint32_t> match(bool Input, unsigned Bytes, uint64_t Port,
                                 uint64_t Value) const;
  std::vector<Transaction> Transactions;
  size_t Next = 0;
};

/// Requests allocated by the guest and still idle, with no USB device.
struct KernelURBs {
  unsigned Size = 0;
  static bool handles(llvm::StringRef Name);
  llvm::Error enter(KernelServices &Services, ExecutionBackend &CPU,
                    const IntegerABI &ABI, llvm::StringRef Name, uint64_t First,
                    uint32_t Flags);
  llvm::json::Object report() const;

private:
  std::map<uint64_t, uint32_t> Live;
  uint64_t Allocated = 0, Freed = 0, Failed = 0;
};

/// One module caller, backed by guest memory or arm64's current_task.
struct KernelTaskContext {
  uint64_t Task = 0;
  std::shared_ptr<uint64_t> Current;
  llvm::Error decodeAddress(const llvm::json::Object &, GuestArchitecture,
                            uint64_t TaskBase, uint64_t TaskBytes,
                            llvm::StringRef Label);
};

/// The state member of one caller's task_struct. Older kernels use a
/// signed long state, newer kernels an unsigned int __state.
struct KernelTaskState : KernelTaskContext {
  uint64_t Offset = 0;
  unsigned StateSize = 4;
  static bool isSleepState(uint64_t State);
  llvm::Error decodeTask(const llvm::json::Object &, GuestArchitecture,
                         uint64_t TaskBase, uint64_t TaskBytes,
                         llvm::StringRef Label);
  llvm::Error checkState(ExecutionBackend &, KernelServices &,
                         uint32_t Expected, llvm::StringRef Label) const;
};

/// PREEMPT_RCU in a single task with no pending grace-period work.
struct KernelRCURead : KernelTaskContext {
  uint64_t Nesting = 0, Special = 0;
  llvm::Error decode(const llvm::json::Value &, GuestArchitecture,
                     uint64_t TaskBase, uint64_t TaskBytes);
  bool agreesWith(const KernelTaskState &) const;
  llvm::Error update(KernelServices &, ExecutionBackend &, bool Enter) const;
};

/// Observations for one caller's prepare_to_wait_event loop. No callback or
/// scheduler is run. The original guest pointers are retained in the entry.
struct KernelWaitEvent : KernelTaskState {
  enum class Resume { None, Event, Signal, Timeout };
  enum class Step { Prepare, Finish, Schedule };
  struct Observation {
    uint32_t State;
    bool Interrupted;
    Resume OnSchedule;
  };
  uint64_t Wake = 0;
  uint64_t ActiveHead = 0, ActiveEntry = 0;
  uint32_t ActiveState = 0;
  uint64_t Initializations = 0, Finishes = 0, Interruptions = 0;
  uint64_t EventWakes = 0, SignalWakes = 0, TimeoutWakes = 0;
  size_t Next = 0;
  std::vector<Observation> Plan;

  static llvm::Expected<KernelWaitEvent> decode(const llvm::json::Value &V,
                                                GuestArchitecture ISA,
                                                uint64_t TaskBase,
                                                uint64_t TaskBytes);
  llvm::json::Object report() const;
  llvm::Error initialize(ExecutionBackend &, KernelServices &, uint64_t Entry,
                         uint32_t Flags);
  llvm::Expected<uint64_t> transition(ExecutionBackend &, KernelServices &,
                                      uint64_t Head, uint64_t Entry,
                                      uint32_t State, Step Call, bool Member,
                                      uint64_t Before, uint64_t After,
                                      uint64_t Last,
                                      const KernelDelay *Timeout);
};

/// Imported helpers are bounded by this workload's guest memory and budget.
struct KernelServices {
  KernelTime Time;
  KernelDeviceTree Tree;
  KernelFirmware Firmware;
  KernelIOMappings IOMappings;
  KernelPortIO Ports;
  KernelCPUID CPUID;
  KernelURBs URBs;
  KernelModuleRequests ModuleRequests;
  KernelDrivers Drivers;
  KernelDeferredWork DeferredWork;
  KernelTimers Timers;
  std::optional<KernelDriverPolicy> DriverPolicy;
  std::optional<KernelDMI> DMI;
  KernelUserBuffer UserBuffer;
  /// Explicit byte stream shared by scalar and buffer random helpers.
  std::vector<uint8_t> RandomBytes;
  size_t NextRandomByte = 0;
  std::vector<KernelDelay> Delays;
  size_t NextDelay = 0;
  /// Kernel ABI granule for helpers such as sysfs_emit. The checked
  /// execution backend still validates memory in its own mapping units.
  std::optional<uint32_t> KernelPageSize;
  KernelSupplies Supplies;
  KernelRegulators Regulators;
  KernelRuntimePM RuntimePM;
  KernelResets Resets;
  KernelClocks Clocks;
  KernelCarrier Carrier;
  KernelDeviceRefs DeviceRefs;
  KernelDMABuffers DMABuffers;
  KernelDMAMasks DMAMasks;
  KernelPCIRegions PCIRegions;
  KernelPCIDevice PCIDevice;
  std::vector<PCIConfigTransaction> PCIConfig;
  size_t NextPCIConfig = 0, PCIReads = 0, PCIErrors = 0, PCILookups = 0;
  std::vector<GPIOTransaction> GPIO;
  size_t NextGPIO = 0, LiveGPIO = 0;
  std::vector<RegmapTransaction> Regmap;
  size_t NextRegisterAccess = 0;
  std::vector<I2CTransaction> I2C;
  size_t NextI2CAccess = 0;
  std::vector<SMBusTransaction> SMBus;
  size_t NextSMBusAccess = 0;
  std::vector<USBControlTransaction> USBControl;
  size_t NextUSBControl = 0;
  /// Single caller identity shared by explicitly selected non-RT locks.
  std::optional<uint64_t> MutexOwner;
  std::optional<KernelMutexLayout> MutexLayout;
  std::optional<KernelRWSemLayout> RWSemLayout;
  std::optional<bool> ClearRWSemReader;
  std::optional<KernelSocketBufferLayout> SocketBuffer;
  std::optional<KernelSKBAllocator> SKBAllocator;
  bool QSpinlocks = false;
  bool QRWLocks = false;
  std::optional<RateLimitABI> RateLimit;
  std::optional<DeviceNameLayout> DeviceNames;
  unsigned XArrayMarkShift = 0;
  std::optional<linux_model::WaitQueueABI> WaitQueue;
  std::optional<KernelWaitEvent> WaitEvent;
  std::optional<KernelTaskState> ScheduleTask;
  std::optional<KernelRCURead> RCURead;
  bool WaitForCompletionState = true;
  std::optional<linux_model::BoolPrefixes> Kstrtobool;
  std::optional<bool> StackMatchNumber;
  std::optional<bool> MemscanByte;
  std::map<std::string, uint64_t> Calls;
  uint64_t Transferred = 0;
  KernelHeap Heap;
  std::optional<KernelMemoryPages> MemoryPages;
  linux_model::BitmapABI Bitmap;
  std::optional<KernelX86CPU> X86CPU;
  struct LogRecord {
    std::string Text;
    std::optional<unsigned> Level;
    std::optional<unsigned> DRMCategory;
    std::optional<uint64_t> Device, NetDevice, DebugDescriptor;
    bool Newline = false, Continuation = false;
  };
  std::vector<LogRecord> Log;
  struct ProbeDeferral {
    uint64_t Device;
    std::string Reason;
  };
  std::vector<ProbeDeferral> DeferredProbes;
  llvm::Error enter(ExecutionBackend &CPU, const IntegerABI &ABI,
                    llvm::StringRef Name);
  llvm::Error timeCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                       llvm::StringRef Name, const uint64_t (&Args)[3]);
  llvm::Expected<uint64_t> propertyCall(ExecutionBackend &CPU,
                                        const IntegerABI &ABI,
                                        llvm::StringRef Name, uint64_t Handle,
                                        uint64_t Key, uint64_t Third);
  llvm::Expected<uint64_t> submitFirmware(ExecutionBackend &CPU,
                                          const IntegerABI &ABI,
                                          KernelFirmware::Request &R,
                                          uint64_t Module, uint64_t UEvent,
                                          uint64_t Name);
  llvm::Expected<uint64_t> requestFirmware(ExecutionBackend &CPU,
                                           const IntegerABI &ABI,
                                           llvm::StringRef Function,
                                           uint64_t Output, uint64_t Name,
                                           uint64_t Device);
  llvm::Error delayCall(ExecutionBackend &CPU, const IntegerABIInfo &Info,
                        llvm::StringRef Name, uint64_t First, uint64_t Second,
                        uint32_t State);
  llvm::Error initRWSem(ExecutionBackend &CPU, const IntegerABIInfo &Info,
                        uint64_t Address);
  llvm::Error rwsemCall(ExecutionBackend &CPU, const IntegerABIInfo &Info,
                        llvm::StringRef Name, uint64_t Address);
  llvm::Error mutexCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                        llvm::StringRef Name, uint64_t Address);
  llvm::Error spinCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                       llvm::StringRef Name, uint64_t Address);
  llvm::Expected<uint64_t> arrayCall(ExecutionBackend &CPU, uint64_t Address,
                                     llvm::StringRef Name, uint32_t Min = 0,
                                     uint32_t Max = 0);
  llvm::Error completionCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                             llvm::StringRef Name, uint64_t Address,
                             uint64_t Timeout);
  llvm::Expected<uint64_t> socketBufferCall(ExecutionBackend &CPU,
                                            const IntegerABI &ABI,
                                            llvm::StringRef Name,
                                            llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<uint64_t> socketQueueCall(ExecutionBackend &CPU,
                                           llvm::StringRef Name, uint64_t Head,
                                           uint64_t Packet);
  llvm::Expected<uint64_t> waitQueueCall(ExecutionBackend &CPU,
                                         llvm::StringRef Name, uint64_t Head,
                                         uint64_t Entry, uint32_t State,
                                         const KernelDelay *Timeout = nullptr);
  llvm::Error regulatorCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                            llvm::StringRef Name,
                            llvm::ArrayRef<uint64_t> Args);
  llvm::Error supplyCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                         llvm::StringRef Name, llvm::ArrayRef<uint64_t> Args);
  llvm::Error runtimePMCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                            llvm::StringRef Name,
                            llvm::ArrayRef<uint64_t> Args);
  llvm::Error resetCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                        llvm::StringRef Name, llvm::ArrayRef<uint64_t> Args);
  llvm::Error clockCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                        llvm::StringRef Name, llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<uint64_t> carrierCall(ExecutionBackend &CPU,
                                       llvm::StringRef Name, uint64_t Device);
  llvm::Expected<uint64_t> deviceRefCall(ExecutionBackend &CPU, bool Get,
                                         uint64_t Device);
  llvm::Expected<uint64_t> dmaBufferCall(ExecutionBackend &CPU,
                                         const IntegerABI &ABI,
                                         llvm::StringRef Name,
                                         llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<uint64_t> dmaMaskCall(ExecutionBackend &CPU,
                                       llvm::StringRef Name,
                                       llvm::ArrayRef<uint64_t> Args);
  llvm::Error pciDeviceCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                            llvm::StringRef Name, uint64_t Device);
  llvm::Expected<uint64_t> pciConfigCall(ExecutionBackend &CPU,
                                         const IntegerABI &ABI,
                                         llvm::StringRef Name,
                                         llvm::ArrayRef<uint64_t> Args);
  llvm::Error gpioCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                       llvm::StringRef Name, llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<uint64_t> regmapCall(ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name, uint64_t Map,
                                      uint32_t Register, uint64_t Value);
  llvm::Expected<uint64_t> smbusCall(ExecutionBackend &CPU,
                                     const IntegerABI &ABI,
                                     llvm::StringRef Name, uint64_t Client,
                                     uint8_t Second, uint64_t Third);
  llvm::Expected<uint64_t> bufferCall(ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      KernelUserBuffer::Operation Op,
                                      llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<uint64_t> i2cCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                                   llvm::StringRef Name,
                                   llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<uint64_t> usbControlCall(ExecutionBackend &CPU,
                                          const IntegerABI &ABI,
                                          llvm::StringRef Name,
                                          llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<bool> matchesInput(ExecutionBackend &CPU, uint64_t Address,
                                    llvm::ArrayRef<uint8_t> Expected,
                                    llvm::StringRef Kind);
  llvm::Expected<std::string> string(ExecutionBackend &CPU, uint64_t Address,
                                     uint64_t Count);
  llvm::Expected<uint64_t> duplicateText(ExecutionBackend &CPU,
                                         std::string Text, uint32_t Flags,
                                         std::optional<uint64_t> Device);
  llvm::Expected<uint64_t> stringCall(ExecutionBackend &CPU,
                                      llvm::StringRef Name, uint64_t A,
                                      uint64_t B, uint64_t C);
  static bool bitmapHelper(llvm::StringRef Name);
  static bool netDeviceLog(llvm::StringRef Name);
  llvm::Expected<uint64_t> bitmapCall(ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name, uint64_t A,
                                      uint64_t B, uint64_t C);
  llvm::Expected<uint64_t> numberCall(ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name, uint64_t A,
                                      uint64_t B, uint64_t C);
  llvm::Expected<uint64_t> print(ExecutionBackend &CPU, const IntegerABI &ABI,
                                 llvm::StringRef Name);
  struct WordOutput {
    uint64_t Address;
    uint32_t Value;
  };
  llvm::Error storePatches(ExecutionBackend &CPU,
                           llvm::ArrayRef<BackingPatch> Patches);
  llvm::Error storeWords(ExecutionBackend &CPU,
                         llvm::ArrayRef<WordOutput> Outputs);
  llvm::Error store(ExecutionBackend &CPU, uint64_t Address,
                    llvm::ArrayRef<uint8_t> Bytes);
};

llvm::Expected<ModuleMappingPlan>
mapKernelImage(const BinaryImage &Image, uint64_t Available,
               const KernelProviders *Provider = nullptr);
llvm::Expected<ModuleMappingPlan>
linkKernelModule(const BinaryImage &Image, uint64_t Available,
                 const KernelProviders *Provider = nullptr);
llvm::Expected<uint64_t> checkModuleVersions(const BinaryImage &Image,
                                             const KernelProviders &Provider);

/// Apply one fully resolved ELF64 RELA entry to its original guest field.
llvm::Expected<unsigned> relocationWidth(Arch ISA, uint32_t Type);
llvm::Error relocate(Arch ISA, uint32_t Type,
                     llvm::MutableArrayRef<uint8_t> Field, uint64_t Place,
                     uint64_t Symbol, int64_t Addend);
inline llvm::Error failure(const llvm::Twine &Text) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "linux-kernel: " + Text);
}
} // namespace neverd::emulation::linux_supervisor
#endif
