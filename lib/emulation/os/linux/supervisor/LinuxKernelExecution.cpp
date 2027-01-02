//===- LinuxKernelExecution.cpp - Checked Linux supervisor calls ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The module catalogue owns the immutable input. The shared execution run
/// owns every CPU entry, budget, pause, nested call and guest memory transfer.

#include "../../../runtime/BackendRegistry.h"
#include "../../../runtime/ExecutionJSONParsing.h"
#include "../LinuxTicks.h"
#include "../kernel/LinuxKernel.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelImports.h"
#include "LinuxKernelParameters.h"
#include "LinuxKernelThread.h"
#include "LinuxKernelWarnings.h"
#include "LinuxModuleDependencies.h"

#include "neverd/emulation/ExecutionReport.h"
#include "neverd/emulation/ExecutionRunFactory.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"

#include <algorithm>
#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
namespace j = llvm::json;
using namespace execution_json;
using Action = EnvironmentActionKind;

// One unallocated page on either side of each private region.
constexpr uint64_t ShadowBase = ReturnPC + 2 * PageSize;
constexpr uint64_t CallShadowBase = ShadowBase + 2 * PageSize;
constexpr uint64_t ContextBase = CallShadowBase + 2 * PageSize;
constexpr uint64_t ArmPerCPUBase =
    ContextBase + limits::emulation::kLinuxKernelMaxTaskBytes + PageSize;
constexpr std::pair<llvm::StringRef, KernelMutexLayout> MutexLayouts[] = {
    {"ilp32-osq", KernelMutexLayout::ILP32OSQ},
    {"lp64-osq", KernelMutexLayout::LP64OSQ},
    {"lp64-osq-clear-oem", KernelMutexLayout::LP64OSQClearOEM}};
constexpr std::pair<llvm::StringRef, KernelRWSemLayout> RWSemLayouts[] = {
    {"list-osq", KernelRWSemLayout::ListOSQ},
    {"list-osq-clear-android", KernelRWSemLayout::ListOSQClearAndroid}};

using linux_model::BoolPrefixes;
constexpr std::pair<llvm::StringRef, BoolPrefixes> BooleanModes[] = {
    {"basic", BoolPrefixes::YesNo},
    {"true-false", BoolPrefixes::TrueFalse},
    {"enable-disable", BoolPrefixes::EnableDisable}};

constexpr struct {
  llvm::StringLiteral Key;
  std::optional<uint64_t> KernelTime::*Value;
} TimeFields[] = {{"monotonic_ns", &KernelTime::MonotonicNS},
                  {"realtime_ns", &KernelTime::RealtimeNS},
                  {"boottime_ns", &KernelTime::BoottimeNS},
                  {"tai_ns", &KernelTime::TAINs},
                  {"raw_ns", &KernelTime::RawNS},
                  {"jiffies", &KernelTime::Jiffies},
                  {"tick_hz", &KernelTime::TickHz}};

constexpr struct {
  llvm::StringLiteral Key;
  std::optional<bool> KernelHeap::NodeABI::*Value;
} HeapArguments[] = {
    {"slab_buckets", &KernelHeap::NodeABI::SlabBuckets},
    {"kvmalloc_align_arg", &KernelHeap::NodeABI::KVMallocAlign},
    {"krealloc_zero_tail", &KernelHeap::NodeABI::KreallocZeroTail},
    {"kvmalloc_requires_gfp_kernel",
     &KernelHeap::NodeABI::KVMallocRequiresGFPKernel}};

llvm::Expected<IntegerABI> kernelABI(GuestArchitecture ISA) {
  return IntegerABI::get(ISA == GuestArchitecture::X86
                             ? IntegerCallingConvention::LinuxKernelI386
                         : ISA == GuestArchitecture::X64
                             ? IntegerCallingConvention::LinuxKernelAMD64
                             : IntegerCallingConvention::AAPCS64);
}

struct Configuration {
  ExecutionConfiguration CPU;
  std::string ID, KernelID, Symbol;
  std::vector<std::string> Dependencies;
  // Indices in link order. Unselected providers remain mapped only.
  std::vector<size_t> Lifecycle;
  bool ResolveDependencies = false;
  bool ShareImports = false;
  std::optional<uint64_t> Entry;
  std::optional<uint32_t> KernelPageSize;
  std::optional<KernelMemoryPages> MemoryPages;
  linux_model::BitmapABI Bitmap;
  std::optional<KernelX86CPU> X86CPU;
  KernelTime Time;
  KernelDeviceTree Tree;
  KernelFirmware Firmware;
  KernelIOMappings IOMappings;
  KernelPortIO Ports;
  KernelCPUID CPUID;
  KernelModuleRequests ModuleRequests;
  KernelParameters Parameters;
  KernelDrivers Drivers;
  KernelDeferredWork DeferredWork;
  KernelTimers Timers;
  std::optional<KernelWarnings> Warnings;
  std::optional<KernelDriverPolicy> DriverPolicy;
  std::optional<KernelDMI> DMI;
  std::vector<uint8_t> UserPages;
  std::vector<uint8_t> RandomBytes;
  std::vector<KernelDelay> Delays;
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
  std::vector<GPIOTransaction> GPIO;
  std::vector<RegmapTransaction> Regmap;
  std::vector<I2CTransaction> I2C;
  std::vector<SMBusTransaction> SMBus;
  std::vector<USBControlTransaction> USBControl;
  std::optional<uint64_t> MutexOwner;
  std::optional<KernelMutexLayout> MutexLayout;
  std::optional<KernelRWSemLayout> RWSemLayout;
  std::optional<bool> ClearRWSemReader;
  std::optional<KernelSocketBufferLayout> SocketBuffer;
  std::optional<KernelSKBAllocator> SKBAllocator;
  unsigned URBSize = 0;
  bool QSpinlocks = false;
  bool QRWLocks = false;
  std::optional<RateLimitABI> RateLimit;
  std::optional<DeviceNameLayout> DeviceNames;
  unsigned XArrayMarkShift = 0;
  std::optional<linux_model::WaitQueueABI> WaitQueue;
  std::optional<KernelWaitEvent> WaitEvent;
  std::optional<KernelTaskState> ScheduleTask;
  std::optional<KernelRCURead> RCURead;
  KernelImports Imports;
  LinkedHeapImports LinkedHeap;
  std::optional<KernelThread> Thread;
  std::shared_ptr<uint64_t> EL0;
  std::vector<uint64_t> Arguments;
  std::optional<IntegerABI> CDeclEntry;
  bool ReturnU64 = false;
  uint64_t Memory = limits::emulation::kLinuxKernelDefaultRAM;
  uint64_t HeapSize = 0, VmallocSize = 0;
  uint8_t HeapFill = 0;
  KernelHeap::NodeABI HeapNode;
  std::map<uint64_t, uint64_t> Caches;
  bool Cleanup = false;
  bool ShadowCallStack = false;
  std::vector<uint8_t> CurrentTask, PerCPU;
  std::optional<uint64_t> PerCPUOffset;
  const linux_model::GKIContract *GKI = nullptr;
  std::optional<BoolPrefixes> Kstrtobool;
  std::optional<bool> StackMatchNumber;

  uint64_t privateBytes() const {
    return ReservedBytes + Imports.MappedBytes + Tree.Data.size() +
           (DMI ? DMI->bytes().size() : 0) + Firmware.Reserved +
           IOMappings.reserved() + Drivers.reservedBytes() + HeapSize +
           VmallocSize + CurrentTask.size() + PerCPU.size() + UserPages.size() +
           (Caches.empty() ? 0 : PageSize) + (Time.Jiffies ? PageSize : 0) +
           Timers.reservedBytes() + DeferredWork.reservedBytes() +
           (DeviceNames ? PageSize : 0) + (ShadowCallStack ? 2 * PageSize : 0) +
           (Thread ? Thread->reserved(ShadowCallStack) : 0);
  }
  KernelProviders initialProviders() const {
    KernelProviders Providers;
    Providers.QSpinlocks = QSpinlocks;
    Providers.QRWLocks = QRWLocks;
    if (!Caches.empty() && KernelID.empty())
      Providers.Exports.try_emplace(
          "kmalloc_caches", ExportTarget{CacheTableBase, std::nullopt, false});
    if (Time.Jiffies)
      for (auto Name : {"jiffies", "jiffies_64"})
        Providers.Exports.try_emplace(
            Name, ExportTarget{JiffiesBase, std::nullopt, false});
    return Providers;
  }
};

llvm::Error decodeCaches(const j::Value &Input, Configuration &C,
                         unsigned WordSize) {
  auto *Slots = Input.getAsArray();
  if (!Slots || Slots->empty() || Slots->size() > PageSize / WordSize)
    return failure(WordSize == 4
                       ? "kmalloc_caches requires 1 to 1024 i386 slots"
                       : "kmalloc_caches requires 1 to 512 LP64 slots");
  for (const auto &Slot : *Slots) {
    auto *Fields = Slot.getAsObject();
    if (!Fields || Fields->size() != 2 || !Fields->get("size") ||
        !Fields->get("offset"))
      return failure("each kmalloc_caches slot requires offset and size");
    auto Offset = number(Fields->get("offset"), "offset");
    if (!Offset)
      return Offset.takeError();
    uint64_t Bytes = 0;
    if (auto E = positive(*Fields, "size", Bytes,
                          limits::emulation::kLinuxKernelMaxHeap))
      return E;
    if (*Offset >= PageSize || *Offset % WordSize ||
        !C.Caches.emplace(*Offset, Bytes).second)
      return failure(
          "kmalloc_caches needs distinct, aligned offsets in one page");
  }
  return llvm::Error::success();
}

llvm::Error decodeContext(const j::Object &O, Configuration &C, bool Arm) {
  if (!Arm && (O.get("shadow_call_stack") || O.get("current_task")))
    return failure("current_task and shadow_call_stack require arm64");
  if (O.get("per_cpu") && O.get("per_cpu_offset"))
    return failure("choose per_cpu or per_cpu_offset");
  if (const auto *Value = O.get("per_cpu_offset")) {
    if (!Arm)
      return failure("per_cpu_offset requires arm64");
    auto Offset = number(Value, "per_cpu_offset");
    if (!Offset)
      return Offset.takeError();
    C.PerCPUOffset = *Offset;
  }
  if (auto E = boolean(O, "shadow_call_stack", C.ShadowCallStack))
    return E;
  if (const auto *Task = O.get("current_task"))
    if (auto E = decodeKernelPages(*Task, "current_task",
                                   limits::emulation::kLinuxKernelMaxTaskBytes,
                                   C.CurrentTask))
      return E;
  if (const auto *PC = O.get("per_cpu"))
    return decodeKernelPages(*PC, "per_cpu",
                             limits::emulation::kLinuxKernelMaxPerCPUBytes,
                             C.PerCPU);
  return llvm::Error::success();
}

llvm::Expected<Configuration> decode(llvm::StringRef JSON,
                                     modules::ModuleSet &Sources) {
  auto Value = parse(JSON);
  if (!Value)
    return Value.takeError();
  auto *O = Value->getAsObject();
  if (!O || O->getString("kind") != "linux-kernel")
    return failure("expected a linux-kernel environment");
  if (auto E = keys(*O, {"kind",
                         "cpu",
                         "module_id",
                         "kernel_id",
                         "dependency_ids",
                         "resolve_dependencies",
                         "dependency_lifecycle",
                         "memory_limit",
                         "symbol",
                         "entry",
                         "entry_abi",
                         "arguments",
                         "return_u64",
                         "cleanup",
                         "monotonic_ns",
                         "realtime_ns",
                         "boottime_ns",
                         "tai_ns",
                         "raw_ns",
                         "jiffies",
                         "tick_hz",
                         "regulators",
                         "regulator_bulk",
                         "runtime_pm",
                         "reset_controls",
                         "clocks",
                         "dma_buffers",
                         "dma_masks",
                         "pci_regions",
                         "pci_device",
                         "pci_config",
                         "gpio",
                         "regmap",
                         "i2c",
                         "smbus",
                         "usb_control",
                         "user_buffer",
                         "random_bytes_hex",
                         "delays",
                         "msleep_extra_tick",
                         "device_tree",
                         "firmware",
                         "io_mappings",
                         "port_io",
                         "x86_cpuid",
                         "module_requests",
                         "module_parameters",
                         "module_timers",
                         "kernel_warnings",
                         "driver_registrations",
                         "kernel_thread",
                         "deferred_work",
                         "driver_policy",
                         "dmi",
                         "mutex_owner",
                         "mutex_layout",
                         "ratelimit_layout",
                         "netif_carrier",
                         "device_refs",
                         "device_name_layout",
                         "spinlock_layout",
                         "rwlock_layout",
                         "xarray_mark_shift",
                         "waitqueue_abi",
                         "wait_event",
                         "schedule_task",
                         "rcu_read",
                         "sk_buff_layout",
                         "skb_allocator",
                         "usb_urb_size",
                         "import_kinds",
                         "import_data",
                         "share_imports",
                         "heap",
                         "per_cpu",
                         "per_cpu_offset",
                         "current_task",
                         "kernel_page_size",
                         "memory_pages",
                         "bitmap_abi",
                         "x86_cpu",
                         "rwsem_layout",
                         "rwsem_reader_release",
                         "shadow_call_stack",
                         "gki",
                         "match_number",
                         "kstrtobool"}))
    return std::move(E);
  Configuration C;
  auto ID = text(*O, "module_id", execution_limit::NameBytes);
  if (!ID)
    return ID.takeError();
  C.ID = std::move(*ID);
  if (O->get("gki")) {
    auto Name = O->getString("gki");
    const auto *Contract = Name ? linux_model::gkiContract(*Name) : nullptr;
    if (!Contract)
      return failure("unknown gki for kernel helpers");
    C.GKI = Contract;
    C.Kstrtobool = Contract->Kstrtobool;
    C.Bitmap = Contract->Bitmap;
    C.StackMatchNumber = Contract->StackMatchNumber;
  }
  if (const auto *V = O->get("bitmap_abi")) {
    if (C.GKI)
      return failure("choose gki or bitmap_abi");
    auto *A = V->getAsObject();
    if (!A || A->empty())
      return failure("bitmap_abi requires next_bit_args or clamp_nth");
    if (auto E = keys(*A, {"next_bit_args", "clamp_nth"}))
      return std::move(E);
    if (A->get("next_bit_args")) {
      auto N = A->getInteger("next_bit_args");
      if (N != 3 && N != 6)
        return failure("bitmap_abi.next_bit_args requires 3 or 6");
      C.Bitmap.NextBitArgs = unsigned(*N);
    }
    if (A->get("clamp_nth")) {
      C.Bitmap.ClampNth = A->getBoolean("clamp_nth");
      if (!C.Bitmap.ClampNth)
        return failure("bitmap_abi.clamp_nth requires a boolean");
    }
  }
  if (O->get("match_number")) {
    if (C.GKI)
      return failure("choose gki or match_number");
    auto Mode = O->getString("match_number");
    if (!Mode || (*Mode != "stack" && *Mode != "heap"))
      return failure("match_number requires stack or heap");
    C.StackMatchNumber = *Mode == "stack";
  }
  if (O->get("kstrtobool")) {
    if (C.Kstrtobool)
      return failure("choose gki or kstrtobool");
    auto Name = O->getString("kstrtobool");
    for (auto [Label, Mode] : BooleanModes)
      if (Name == Label)
        C.Kstrtobool = Mode;
    if (!C.Kstrtobool)
      return failure("unknown kstrtobool prefix set");
  }
  if (O->get("kernel_id")) {
    auto Kernel = text(*O, "kernel_id", execution_limit::NameBytes);
    if (!Kernel)
      return Kernel.takeError();
    if (*Kernel == C.ID)
      return failure("kernel_id and module_id must be different");
    C.KernelID = std::move(*Kernel);
  }
  if (auto E = boolean(*O, "resolve_dependencies", C.ResolveDependencies))
    return std::move(E);
  if (auto E = boolean(*O, "share_imports", C.ShareImports))
    return std::move(E);
  if (O->get("dependency_ids")) {
    if (C.ResolveDependencies)
      return failure("choose dependency_ids or resolve_dependencies");
    const auto *A = O->getArray("dependency_ids");
    if (!A || A->size() > limits::emulation::kLinuxKernelMaxDependencies)
      return failure("dependency_ids must be a bounded array");
    for (const auto &Dep : *A) {
      const auto Name = Dep.getAsString();
      if (!Name || Name->empty() || Name->size() > execution_limit::NameBytes ||
          Name->contains(char(0)) || *Name == C.ID || *Name == C.KernelID ||
          llvm::is_contained(C.Dependencies, *Name))
        return failure("dependency_ids require distinct module IDs");
      C.Dependencies.push_back(Name->str());
    }
  }
  auto Symbol = text(*O, "symbol", 512, false);
  if (!Symbol)
    return Symbol.takeError();
  C.Symbol = std::move(*Symbol);
  if (auto E = positive(*O, "memory_limit", C.Memory,
                        limits::emulation::kLinuxKernelMaxRAM))
    return std::move(E);
  if (C.Memory % PageSize || C.Memory <= ReservedBytes)
    return failure("memory_limit must fit private stacks and whole pages");
  if (const auto *V = O->get("dmi")) {
    auto Inventory = KernelDMI::decode(*V);
    if (!Inventory)
      return Inventory.takeError();
    C.DMI = std::move(*Inventory);
  }
  if (const auto *V = O->get("driver_policy")) {
    auto P = KernelDriverPolicy::decode(*V);
    if (!P)
      return P.takeError();
    if (C.GKI && P->DebugFSOff) {
      if (P->DebugFSBoolULongDentry)
        return failure("choose gki or driver_policy.debugfs_bool_ulong_dentry");
      P->DebugFSBoolULongDentry = C.GKI->DebugFSBoolULongDentry;
    }
    C.DriverPolicy = *P;
  }
  if (const auto *V = O->get("deferred_work")) {
    auto Items = KernelDeferredWork::decode(*V);
    if (!Items)
      return Items.takeError();
    C.DeferredWork = std::move(*Items);
  }
  if (const auto *Records = O->get("driver_registrations")) {
    auto Drivers = KernelDrivers::decode(*Records);
    if (!Drivers)
      return Drivers.takeError();
    C.Drivers = std::move(*Drivers);
  }
  const j::Value *CacheSlots = nullptr, *HeapLinks = nullptr;
  if (O->get("heap")) {
    auto *H = O->getObject("heap");
    if (!H || !H->get("size") || !H->get("fill"))
      return failure("heap requires size and fill");
    if (auto E =
            keys(*H, {"size", "fill", "vmalloc_size", "kmalloc_caches",
                      "linked_imports", "slab_buckets", "kvmalloc_align_arg",
                      "kvmalloc_requires_gfp_kernel", "krealloc_zero_tail"}))
      return std::move(E);
    if (auto E = positive(*H, "size", C.HeapSize,
                          limits::emulation::kLinuxKernelMaxHeap))
      return std::move(E);
    if (C.HeapSize < PageSize || !std::has_single_bit(C.HeapSize) ||
        C.HeapSize >= C.Memory - ReservedBytes)
      return failure("heap size must fit memory_limit and be a power of two in "
                     "whole pages");
    if (H->get("vmalloc_size")) {
      if (auto E = positive(*H, "vmalloc_size", C.VmallocSize,
                            limits::emulation::kLinuxKernelMaxHeap))
        return std::move(E);
      if (C.VmallocSize % PageSize ||
          C.VmallocSize + C.HeapSize > limits::emulation::kLinuxKernelMaxHeap)
        return failure("heap.vmalloc_size must use whole pages and fit the "
                       "combined heap limit");
    }
    auto Fill = number(H->get("fill"), "fill");
    if (!Fill)
      return Fill.takeError();
    if (*Fill > 255)
      return failure("heap fill must be a byte");
    C.HeapFill = *Fill;
    for (auto [Key, Field] : HeapArguments) {
      if (const auto *V = H->get(Key)) {
        auto B = V->getAsBoolean();
        if (!B)
          return failure("heap." + Key + " requires a boolean");
        C.HeapNode.*Field = *B;
      }
    }
    if (C.HeapNode.KreallocZeroTail && C.GKI)
      return failure("choose gki or heap.krealloc_zero_tail");
    if (C.HeapNode.KVMallocRequiresGFPKernel && (!C.VmallocSize || C.GKI))
      return failure("heap.kvmalloc_requires_gfp_kernel requires "
                     "heap.vmalloc_size without gki");
    if (C.VmallocSize && C.GKI)
      C.HeapNode.KVMallocRequiresGFPKernel = C.GKI->KVMallocRequiresGFPKernel;
    CacheSlots = H->get("kmalloc_caches");
    HeapLinks = H->get("linked_imports");
    if (HeapLinks && C.KernelID.empty())
      return failure("heap.linked_imports requires kernel_id");
  }
  if (auto E = boolean(*O, "cleanup", C.Cleanup))
    return std::move(E);
  if (auto *V = O->get("entry")) {
    auto N = number(V, "entry");
    if (!N)
      return N.takeError();
    C.Entry = *N;
  }
  for (auto [Key, Field] : TimeFields) {
    if (auto *V = O->get(Key)) {
      auto N = number(V, Key);
      if (!N)
        return N.takeError();
      if (Field == &KernelTime::TickHz) {
        if (!linux_model::validTickHz(*N))
          return failure("tick_hz must be between 12 and 12287");
      } else if (Field != &KernelTime::Jiffies && *N > INT64_MAX)
        return failure(Key + " exceeds signed ktime");
      C.Time.*Field = *N;
    }
  }
  if (O->get("random_bytes_hex")) {
    const auto H = O->getString("random_bytes_hex");
    constexpr size_t MaxRandomBytes = 64 * 1024;
    if (!H || H->empty() || H->size() % 2 || H->size() / 2 > MaxRandomBytes ||
        !llvm::all_of(*H, llvm::isHexDigit))
      return failure("random_bytes_hex requires 1..65536 bytes of hex data");
    const auto Bytes = llvm::fromHex(*H);
    C.RandomBytes.assign(Bytes.begin(), Bytes.end());
  }
  if (C.Entry && !C.Symbol.empty())
    return failure("choose one of symbol and entry");
  if (auto E = boolean(*O, "return_u64", C.ReturnU64))
    return std::move(E);
  if (C.ReturnU64 &&
      ((!C.Entry && C.Symbol.empty()) || C.Symbol == "init_module"))
    return failure("return_u64 requires an explicit non-init call target");
  llvm::SmallVector<std::pair<uint64_t, bool>, 8> Arguments;
  if (O->get("arguments")) {
    const auto *A = O->getArray("arguments");
    if (!A || A->size() > execution_limit::Arguments ||
        (!C.Entry && C.Symbol.empty()))
      return failure("arguments require a bounded array and a call target");
    for (const auto &Arg : *A) {
      const auto *Wide = Arg.getAsObject();
      if (Wide)
        if (auto E = keys(*Wide, {"u64"}))
          return std::move(E);
      auto N = number(Wide ? Wide->get("u64") : &Arg, "argument");
      if (!N)
        return N.takeError();
      Arguments.emplace_back(*N, Wide != nullptr);
    }
  }
  if (C.Cleanup && (C.Symbol != "init_module" || !Arguments.empty()))
    return failure("cleanup requires init_module without arguments");
  if (O->get("cpu") && !O->getObject("cpu"))
    return failure("cpu must be an object");
  auto Source = Sources.prepare(C.ID);
  if (!Source)
    return Source.takeError();
  const auto &Image = (*Source)->image();
  const bool I386 = Image.Arch == Arch::X86;
  const bool X64 = Image.Arch == Arch::X64;
  if (!I386 && !X64 && Image.Arch != Arch::AArch64)
    return failure("execution requires x86, x86-64 or arm64");
  const auto ISA = I386  ? GuestArchitecture::X86
                   : X64 ? GuestArchitecture::X64
                         : GuestArchitecture::AArch64;
  const auto EntryABI = O->getString("entry_abi");
  if (O->get("entry_abi") &&
      (!I386 || (!C.Entry && C.Symbol.empty()) || C.Symbol == "init_module" ||
       (EntryABI != "linux_kernel_i386" &&
        EntryABI != "linux_kernel_i386_cdecl")))
    return failure("entry_abi requires an explicit non-init i386 target and "
                   "linux_kernel_i386 or linux_kernel_i386_cdecl");
  auto ABI =
      EntryABI == "linux_kernel_i386_cdecl"
          ? IntegerABI::get(IntegerCallingConvention::LinuxKernelI386CDecl)
          : kernelABI(ISA);
  if (!ABI)
    return ABI.takeError();
  if (EntryABI == "linux_kernel_i386_cdecl")
    C.CDeclEntry = *ABI;
  if (const auto *Records = O->get("delays")) {
    if (C.GKI && O->get("msleep_extra_tick"))
      return failure("choose gki or msleep_extra_tick");
    bool ExtraSleepTick = C.GKI && C.GKI->ExtraSleepTick;
    if (auto E = boolean(*O, "msleep_extra_tick", ExtraSleepTick))
      return std::move(E);
    auto Delays =
        decodeDelays(*Records, C.Time, ExtraSleepTick, ABI->info().wordMax());
    if (!Delays)
      return Delays.takeError();
    C.Delays = std::move(*Delays);
  } else if (O->get("msleep_extra_tick"))
    return failure("msleep_extra_tick requires delays");
  for (auto [Value, Wide] : Arguments) {
    if (Wide) {
      auto Words = ABI->u64Words(C.Arguments.size(), Value);
      C.Arguments.insert(C.Arguments.end(), Words.begin(), Words.end());
    } else {
      C.Arguments.push_back(Value);
    }
  }
  if (C.Arguments.size() > execution_limit::Arguments)
    return failure("expanded kernel call exceeds the argument word limit");
  if (I386) {
    if (auto E = keys(*O, {"kind",
                           "cpu",
                           "module_id",
                           "kernel_id",
                           "dependency_ids",
                           "resolve_dependencies",
                           "dependency_lifecycle",
                           "memory_limit",
                           "symbol",
                           "entry",
                           "entry_abi",
                           "arguments",
                           "return_u64",
                           "cleanup",
                           "tick_hz",
                           "jiffies",
                           "monotonic_ns",
                           "realtime_ns",
                           "boottime_ns",
                           "tai_ns",
                           "raw_ns",
                           "delays",
                           "msleep_extra_tick",
                           "kernel_page_size",
                           "memory_pages",
                           "bitmap_abi",
                           "x86_cpu",
                           "rwsem_layout",
                           "rwsem_reader_release",
                           "mutex_layout",
                           "mutex_owner",
                           "heap",
                           "import_kinds",
                           "import_data",
                           "share_imports",
                           "per_cpu",
                           "user_buffer",
                           "kstrtobool",
                           "match_number",
                           "random_bytes_hex",
                           "dmi",
                           "firmware",
                           "io_mappings",
                           "port_io",
                           "device_tree",
                           "regulators",
                           "regulator_bulk",
                           "runtime_pm",
                           "reset_controls",
                           "clocks",
                           "dma_buffers",
                           "dma_masks",
                           "pci_regions",
                           "pci_device",
                           "pci_config",
                           "gpio",
                           "regmap",
                           "i2c",
                           "smbus",
                           "usb_control",
                           "usb_urb_size",
                           "x86_cpuid",
                           "sk_buff_layout",
                           "skb_allocator",
                           "ratelimit_layout",
                           "netif_carrier",
                           "device_refs",
                           "device_name_layout",
                           "spinlock_layout",
                           "rwlock_layout",
                           "waitqueue_abi",
                           "wait_event",
                           "schedule_task",
                           "rcu_read",
                           "xarray_mark_shift",
                           "driver_registrations",
                           "kernel_thread",
                           "deferred_work",
                           "module_requests",
                           "module_parameters",
                           "module_timers",
                           "kernel_warnings",
                           "driver_policy"}))
      return std::move(E);
    if (C.DriverPolicy && C.DriverPolicy->DRMDebug.value_or(0) > UINT32_MAX)
      return failure("driver_policy.drm_debug exceeds i386 unsigned long");
    if (C.Entry.value_or(0) > UINT32_MAX ||
        llvm::any_of(C.Arguments, [](uint64_t V) { return V > UINT32_MAX; }))
      return failure("i386 entry and arguments must fit in 32 bits");
  }
  if (C.DriverPolicy)
    for (uint64_t Q : C.DriverPolicy->IdleQueues)
      if (Q % 8 || Q >= (I386 ? uint64_t(UINT32_MAX) : UINT64_MAX) - 4094 ||
          (Q >= CacheHandleBase && Q - CacheHandleBase < PageSize))
        return failure("invalid idle workqueue handle");
  if (const auto *Records = O->get("device_tree")) {
    auto Tree = decodeDeviceTree(*Records, I386);
    if (!Tree)
      return Tree.takeError();
    C.Tree = std::move(*Tree);
    C.Tree.EmptyOFStringIsMalformed = C.GKI && C.GKI->EmptyOFStringIsMalformed;
  }
  if (const auto *Records = O->get("regulators")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("regulators requires a module without kernel_id");
    auto Plan = decodeSupplies(*Records, I386);
    if (!Plan)
      return Plan.takeError();
    C.Supplies = std::move(*Plan);
  }
  if (const auto *Records = O->get("regulator_bulk")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("regulator_bulk requires a module without kernel_id");
    auto Plan = decodeRegulators(*Records, I386);
    if (!Plan)
      return Plan.takeError();
    C.Regulators = std::move(*Plan);
  }
  if (const auto *Records = O->get("runtime_pm")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("runtime_pm requires a module without kernel_id");
    auto Plan = decodeRuntimePM(*Records, I386);
    if (!Plan)
      return Plan.takeError();
    if (!C.Time.MonotonicNS &&
        llvm::any_of(Plan->Transactions,
                     [](const auto &T) { return T.Parent != 0; }))
      return failure("USB runtime PM requires monotonic_ns");
    C.RuntimePM = std::move(*Plan);
  }
  if (const auto *Records = O->get("reset_controls")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("reset_controls requires a module without kernel_id");
    auto Resets = decodeResets(*Records, I386);
    if (!Resets)
      return Resets.takeError();
    C.Resets = std::move(*Resets);
  }
  if (const auto *Records = O->get("clocks")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("clocks requires a module without kernel_id");
    auto Clocks = decodeClocks(*Records, I386);
    if (!Clocks)
      return Clocks.takeError();
    C.Clocks = std::move(*Clocks);
  }
  if (const auto *Records = O->get("dma_masks")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("dma_masks requires a module without kernel_id");
    auto Masks = decodeDMAMasks(*Records, I386);
    if (!Masks)
      return Masks.takeError();
    C.DMAMasks = std::move(*Masks);
  }
  if (const auto *Records = O->get("pci_regions")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("pci_regions requires a module without kernel_id");
    auto Regions = KernelPCIRegions::decode(*Records, I386);
    if (!Regions)
      return Regions.takeError();
    C.PCIRegions = std::move(*Regions);
  }
  if (const auto *Records = O->get("pci_device")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("pci_device requires a module without kernel_id");
    auto Device = decodePCIDevice(*Records, I386);
    if (!Device)
      return Device.takeError();
    C.PCIDevice = std::move(*Device);
  }
  if (const auto *Records = O->get("pci_config")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("pci_config requires a module without kernel_id");
    auto Transactions = decodePCIConfig(*Records, I386);
    if (!Transactions)
      return Transactions.takeError();
    C.PCIConfig = std::move(*Transactions);
  }
  if (const auto *Records = O->get("gpio")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("gpio requires a module without kernel_id");
    auto Transactions = decodeGPIO(*Records, I386);
    if (!Transactions)
      return Transactions.takeError();
    C.GPIO = std::move(*Transactions);
  }
  if (const auto *Records = O->get("regmap")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("regmap requires a module without kernel_id");
    auto Transactions = decodeRegmap(*Records, I386);
    if (!Transactions)
      return Transactions.takeError();
    C.Regmap = std::move(*Transactions);
  }
  if (const auto *Records = O->get("i2c")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("i2c requires a module without kernel_id");
    auto Transactions = decodeI2C(*Records, I386);
    if (!Transactions)
      return Transactions.takeError();
    C.I2C = std::move(*Transactions);
  }
  if (const auto *Records = O->get("smbus")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("smbus requires a module without kernel_id");
    auto Transactions = decodeSMBus(*Records, I386);
    if (!Transactions)
      return Transactions.takeError();
    C.SMBus = std::move(*Transactions);
  }
  if (const auto *Records = O->get("usb_control")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("usb_control requires a module without kernel_id");
    auto Transactions = decodeUSBControl(*Records, I386);
    if (!Transactions)
      return Transactions.takeError();
    C.USBControl = std::move(*Transactions);
  }
  if (const auto *Records = O->get("firmware")) {
    auto Requests = decodeFirmware(*Records, I386);
    if (!Requests)
      return Requests.takeError();
    C.Firmware = std::move(*Requests);
  }
  if (const auto *V = O->get("module_timers")) {
    if (!C.Time.Jiffies || !C.Delays.empty())
      return failure("module_timers requires fixed jiffies and no delays");
    auto Timers = KernelTimers::decode(*V, I386);
    if (!Timers)
      return Timers.takeError();
    C.Timers = std::move(*Timers);
  }

  if (const auto *V = O->get("module_parameters")) {
    auto Inputs = KernelParameters::decode(*V, I386);
    if (!Inputs)
      return Inputs.takeError();
    C.Parameters = std::move(*Inputs);
  }

  if (const auto *V = O->get("module_requests")) {
    auto Requests = KernelModuleRequests::decode(*V, I386);
    if (!Requests)
      return Requests.takeError();
    C.ModuleRequests = std::move(*Requests);
  }
  // Cache offsets index a guest pointer table. Decode them after the
  // module has selected the word size, even when cpu is omitted.
  if (CacheSlots)
    if (auto E = decodeCaches(*CacheSlots, C, I386 ? 4 : 8))
      return std::move(E);
  if (!C.Caches.empty() && !HeapLinks &&
      (!Image.IsRelocatable || !C.KernelID.empty()))
    return failure("kmalloc_caches requires a module without kernel_id");
  if (C.Time.Jiffies && (!Image.IsRelocatable || !C.KernelID.empty()))
    return failure("jiffies requires a module without kernel_id");
  if (!C.Tree.Nodes.empty() && (!Image.IsRelocatable || !C.KernelID.empty()))
    return failure("device_tree requires a module without kernel_id");
  if (!C.Firmware.Requests.empty() &&
      (!Image.IsRelocatable || !C.KernelID.empty()))
    return failure("firmware requires a module without kernel_id");
  if (const auto *Pages = O->get("user_buffer")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("user_buffer requires a module without kernel_id");
    if (auto E = decodeKernelPages(
            *Pages, "user_buffer",
            limits::emulation::kLinuxKernelMaxServiceBytes, C.UserPages))
      return std::move(E);
  }
  if (!C.RandomBytes.empty() && (!Image.IsRelocatable || !C.KernelID.empty()))
    return failure("random_bytes_hex requires a module without kernel_id");
  if (!C.Delays.empty() && (!Image.IsRelocatable || !C.KernelID.empty()))
    return failure("delays requires a module without kernel_id");
  if (!C.Drivers.empty() && !Image.IsRelocatable)
    return failure("driver_registrations requires a module");
  if (!Image.IsRelocatable || !C.KernelID.empty()) {
    for (auto Key :
         {"import_kinds", "import_data", "share_imports", "deferred_work",
          "driver_policy", "dmi", "module_requests", "module_parameters",
          "memory_pages", "bitmap_abi", "x86_cpu", "x86_cpuid", "rwsem_layout",
          "rwlock_layout", "kernel_thread", "usb_urb_size", "rcu_read"})
      if (O->get(Key))
        return failure(llvm::Twine(Key) +
                       " requires a module without kernel_id");
  }
  if (C.StackMatchNumber && !C.GKI && !Image.IsRelocatable)
    return failure("match_number selects imported helpers for a kernel module");
  if (C.Kstrtobool && !Image.IsRelocatable)
    return failure(
        "gki and kstrtobool select imported helpers for a kernel module");
  if ((Image.IsRelocatable && C.Entry) || (!Image.IsRelocatable && C.Cleanup))
    return failure("use a symbol for modules and cleanup only for modules");
  if (!C.KernelID.empty()) {
    auto Linked = Sources.prepare(C.KernelID);
    if (!Linked)
      return Linked.takeError();
    if (!Image.IsRelocatable || (*Linked)->image().IsRelocatable ||
        (*Linked)->image().Arch != Image.Arch)
      return failure("kernel_id requires a linked kernel and a matching module "
                     "architecture");
  }
  auto Prepare =
      [&](llvm::StringRef Dep) -> llvm::Expected<const BinaryImage *> {
    if (Dep == C.ID || Dep == C.KernelID)
      return failure("dependency conflicts with module_id or kernel_id: " +
                     Dep);
    auto Input = Sources.prepare(Dep);
    if (!Input)
      return Input.takeError();
    if (!Image.IsRelocatable || !(*Input)->image().IsRelocatable ||
        (*Input)->image().Arch != Image.Arch)
      return failure("dependency_ids require modules of the same architecture");
    return &(*Input)->image();
  };
  if (C.ResolveDependencies) {
    auto Primary = linuxModuleInfo(Image);
    if (!Image.IsRelocatable || !Primary)
      return failure("resolve_dependencies requires a Linux module");
    auto Ordered = moduleDependencyOrder(
        *Primary, [&](llvm::StringRef Dep) -> llvm::Expected<LinuxModuleInfo> {
          auto Input = Prepare(Dep);
          if (!Input)
            return Input.takeError();
          auto Info = linuxModuleInfo(**Input);
          if (!Info)
            return failure("dependency is not a Linux module: " + Dep);
          return *Info;
        });
    if (!Ordered)
      return Ordered.takeError();
    C.Dependencies = std::move(*Ordered);
  } else {
    for (const auto &Dep : C.Dependencies)
      if (auto Input = Prepare(Dep); !Input)
        return Input.takeError();
  }
  if (HeapLinks)
    if (auto E = C.LinkedHeap.decode(*HeapLinks, C.ID, C.Dependencies,
                                     !C.Caches.empty()))
      return E;
  if (O->get("dependency_lifecycle")) {
    const auto *List = O->getArray("dependency_lifecycle");
    if (!C.Cleanup || !List || List->empty() ||
        List->size() > C.Dependencies.size())
      return failure("dependency_lifecycle requires init_module, cleanup and "
                     "selected dependencies");
    size_t Next = 0;
    for (const auto &ID : *List) {
      auto Name = ID.getAsString();
      while (Name && Next < C.Dependencies.size() &&
             C.Dependencies[Next] != *Name)
        ++Next;
      if (!Name || Next == C.Dependencies.size())
        return failure("dependency_lifecycle must be a distinct subset in "
                       "dependency order");
      C.Lifecycle.push_back(Next++);
    }
  }

  if (auto E = decodeContext(*O, C, Image.Arch == Arch::AArch64))
    return std::move(E);
  if (auto E = decodeKernelImports(*O, C.Imports, C.PerCPU.size(), I386))
    return E;
  if (!C.KernelID.empty() && !C.Drivers.empty())
    if (auto E = C.Drivers.declareLinkedBuses(**Source, C.Imports))
      return E;
  if (C.ShareImports &&
      (C.Dependencies.empty() || C.Imports.Declarations.empty()))
    return failure(
        "share_imports requires module dependencies and import declarations");
  if (const auto *V = O->get("netif_carrier")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("netif_carrier requires a standalone module");
    auto Carrier = KernelCarrier::decode(*V, I386);
    if (!Carrier)
      return Carrier.takeError();
    C.Carrier = std::move(*Carrier);
  }
  if (const auto *V = O->get("device_refs")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("device_refs requires a standalone module");
    auto Refs = KernelDeviceRefs::decode(*V, I386);
    if (!Refs)
      return Refs.takeError();
    C.DeviceRefs = std::move(*Refs);
  }
  if (const auto *V = O->get("device_name_layout")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("device_name_layout requires a standalone module");
    const auto *Fields = V->getAsObject();
    if (!Fields || Fields->size() != 3)
      return failure("device_name_layout requires driver, bus and class");
    auto Offset = [&](llvm::StringRef Key) -> llvm::Expected<uint32_t> {
      auto N = number(Fields->get(Key), Key);
      if (!N)
        return N.takeError();
      if (*N > UINT32_MAX || *N % (I386 ? 4 : 8))
        return failure("invalid device_name_layout offset");
      return uint32_t(*N);
    };
    auto Driver = Offset("driver");
    if (!Driver)
      return Driver.takeError();
    auto Bus = Offset("bus");
    if (!Bus)
      return Bus.takeError();
    auto Class = Offset("class");
    if (!Class)
      return Class.takeError();
    if (*Driver == *Class || *Driver == *Bus || *Bus == *Class)
      return failure("overlapping device_name_layout pointers");
    C.DeviceNames = DeviceNameLayout{*Driver, *Bus, *Class};
  }
  if (const auto *Layout = O->get("ratelimit_layout")) {
    if (!C.Time.Jiffies)
      return failure("ratelimit_layout requires jiffies");
    auto *Fields = Layout->getAsObject();
    if (!Fields || Fields->size() != 3)
      return failure(
          "ratelimit_layout requires lock_size, counter and flags_first");
    uint64_t Size = 0;
    if (auto E =
            positive(*Fields, "lock_size", Size, RateLimitABI::MaxLockSize))
      return E;
    const auto Counter = Fields->getString("counter");
    const auto First = Fields->getBoolean("flags_first");
    if (Size % 4 || !First ||
        (Counter != "printed" && Counter != "remaining") ||
        (Counter == "remaining" && !*First))
      return failure("unsupported ratelimit_layout");
    C.RateLimit = RateLimitABI{unsigned(Size), *First, Counter == "remaining"};
  }
  if (const auto *Layout = O->get("spinlock_layout")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("spinlock_layout requires a module without kernel_id");
    if (Layout->getAsString() != "qspinlock")
      return failure("spinlock_layout requires qspinlock");
    C.QSpinlocks = true;
    if (C.GKI)
      C.WaitQueue = C.GKI->WaitQueue;
  }
  if (const auto *Layout = O->get("rwlock_layout")) {
    if (Layout->getAsString() != "qrwlock")
      return failure("rwlock_layout requires qrwlock");
    C.QRWLocks = true;
  }
  if (C.Firmware.UsesWait && !C.QSpinlocks)
    return failure("firmware on_wait requires spinlock_layout");
  if (C.DriverPolicy && C.DriverPolicy->ExpireCompletionTimeouts &&
      !C.QSpinlocks)
    return failure("completion_timeouts requires spinlock_layout");
  if (const auto *V = O->get("xarray_mark_shift")) {
    if (!C.QSpinlocks)
      return failure("xarray_mark_shift requires spinlock_layout");
    auto Shift = number(V, "xarray_mark_shift");
    if (!Shift)
      return Shift.takeError();
    // xa_flags has five low control bits and three high mark bits.
    if (*Shift < 5 || *Shift > 29)
      return failure("invalid xarray_mark_shift");
    C.XArrayMarkShift = static_cast<unsigned>(*Shift);
  }
  if (const auto *ABI = O->get("waitqueue_abi")) {
    if (!C.QSpinlocks)
      return failure("waitqueue_abi requires spinlock_layout");
    if (C.GKI)
      return failure("choose gki or waitqueue_abi");
    const auto *A = ABI->getAsObject();
    if (!A || A->size() != 3 || !A->get("priority_flag") ||
        !A->getBoolean("wake_returns_count") ||
        !A->getBoolean("separate_exclusive"))
      return failure("waitqueue_abi requires priority_flag, wake_returns_count "
                     "and separate_exclusive");
    auto Flag = number(A->get("priority_flag"), "waitqueue_abi.priority_flag");
    if (!Flag)
      return Flag.takeError();
    const bool Count = *A->getBoolean("wake_returns_count");
    const bool Separate = *A->getBoolean("separate_exclusive");
    if (*Flag != 0 && *Flag != 0x10 && *Flag != 0x20)
      return failure("waitqueue_abi.priority_flag requires 0, 16 or 32");
    if (Separate && (*Flag != 0x10 || !Count))
      return failure("waitqueue_abi.separate_exclusive requires priority_flag "
                     "16 and wake_returns_count");
    C.WaitQueue = linux_model::WaitQueueABI{unsigned(*Flag), Count, Separate};
  }
  if (const auto *V = O->get("usb_urb_size")) {
    auto Size = number(V, "usb_urb_size");
    if (!Size)
      return Size.takeError();
    if (I386 ? *Size != 124 && *Size != 132
             : *Size != 184 && *Size != 192 && *Size != 216 && *Size != 224)
      return failure(I386 ? "unsupported i386 usb_urb_size"
                          : "unsupported LP64 usb_urb_size");
    if (!C.HeapSize)
      return failure("usb_urb_size requires heap");
    C.URBSize = *Size;
  }
  if (const auto *Layout = O->get("sk_buff_layout")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("sk_buff_layout requires a module without kernel_id");
    auto Fields = KernelSocketBufferLayout::decode(*Layout, I386 ? 4 : 8);
    if (!Fields)
      return Fields.takeError();
    C.SocketBuffer = *Fields;
  }
  if (const auto *V = O->get("skb_allocator")) {
    if (!C.HeapSize || !C.SocketBuffer)
      return failure("skb_allocator requires heap and sk_buff_layout");
    auto Allocator =
        KernelSKBAllocator::decode(*V, *C.SocketBuffer, I386 ? 4 : 8);
    if (!Allocator)
      return Allocator.takeError();
    C.SKBAllocator = std::move(*Allocator);
  }
  if (const auto *Layout = O->get("rwsem_layout")) {
    for (auto [Label, Mode] : RWSemLayouts)
      if (Layout->getAsString() == Label)
        C.RWSemLayout = Mode;
    if (!C.RWSemLayout)
      return failure(
          "rwsem_layout requires list-osq or list-osq-clear-android");
    if (I386 && *C.RWSemLayout != KernelRWSemLayout::ListOSQ)
      return failure("i386 requires list-osq for rwsem_layout");
  }
  if (const auto *Layout = O->get("mutex_layout")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("mutex_layout requires a module without kernel_id");
    for (auto [Label, Mode] : MutexLayouts)
      if (Layout->getAsString() == Label)
        C.MutexLayout = Mode;
    if (!C.MutexLayout ||
        (*C.MutexLayout == KernelMutexLayout::ILP32OSQ) != I386)
      return failure(
          I386 ? "i386 mutex_layout requires ilp32-osq"
               : "mutex_layout requires lp64-osq or lp64-osq-clear-oem");
  }
  if (const auto *Owner = O->get("mutex_owner")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("mutex_owner requires a module without kernel_id");
    if (Owner->getAsString() == "current_task") {
      if (C.CurrentTask.empty())
        return failure("mutex_owner current_task requires a task block");
      C.MutexOwner = ContextBase;
    } else {
      auto N = number(Owner, "mutex_owner");
      if (!N)
        return N.takeError();
      if (!*N || *N % 8 || (I386 && *N > UINT32_MAX) ||
          (!C.CurrentTask.empty() && *N != ContextBase))
        return failure("mutex_owner requires an aligned, nonzero task "
                       "identity consistent with current_task");
      C.MutexOwner = *N;
    }
  }
  if (const auto *V = O->get("wait_event")) {
    if (!Image.IsRelocatable || !C.KernelID.empty() || !C.QSpinlocks ||
        O->get("kernel_thread"))
      return failure("wait_event requires a standalone module with qspinlock "
                     "and a single caller");
    auto Event =
        KernelWaitEvent::decode(*V, ISA, ContextBase, C.CurrentTask.size());
    if (!Event)
      return Event.takeError();
    if (C.MutexOwner && Event->Task != *C.MutexOwner)
      return failure("wait_event task conflicts with mutex_owner");
    C.WaitEvent = std::move(*Event);
  }
  const bool HasTimeout = llvm::any_of(C.Delays, [](const KernelDelay &D) {
    return D.Function == "schedule_timeout";
  });
  if (const auto *V = O->get("schedule_task")) {
    if (!HasTimeout || C.WaitEvent || O->get("kernel_thread"))
      return failure("schedule_task requires a single caller of "
                     "schedule_timeout without wait_event");
    const auto *Task = V->getAsObject();
    if (!Task)
      return failure("schedule_task requires an object");
    if (auto E = keys(*Task, {"task", "state_offset", "state_size"}))
      return std::move(E);
    auto &State = C.ScheduleTask.emplace();
    if (auto E = State.decodeTask(*Task, ISA, ContextBase, C.CurrentTask.size(),
                                  "schedule_task"))
      return std::move(E);
    if (C.MutexOwner && State.Task != *C.MutexOwner)
      return failure("schedule_task task conflicts with mutex_owner");
  } else if (HasTimeout && !C.WaitEvent)
    return failure("schedule_timeout requires schedule_task or wait_event");
  if (const auto *V = O->get("rcu_read")) {
    if (O->get("kernel_thread"))
      return failure("rcu_read requires a single caller");
    auto &Reader = C.RCURead.emplace();
    if (auto E = Reader.decode(*V, ISA, ContextBase, C.CurrentTask.size()))
      return std::move(E);
    if ((C.MutexOwner && Reader.Task != *C.MutexOwner) ||
        (C.ScheduleTask && !Reader.agreesWith(*C.ScheduleTask)) ||
        (C.WaitEvent && !Reader.agreesWith(*C.WaitEvent)))
      return failure("rcu_read conflicts with the caller task or state field");
  }
  if (C.WaitEvent && !HasTimeout &&
      llvm::any_of(C.WaitEvent->Plan, [](const auto &Step) {
        return Step.OnSchedule == KernelWaitEvent::Resume::Timeout;
      }))
    return failure("wait_event timeout requires schedule_timeout observations");
  if (const auto *Policy = O->get("rwsem_reader_release")) {
    if (!C.RWSemLayout || !C.MutexOwner)
      return failure(
          "rwsem_reader_release requires rwsem_layout and mutex_owner");
    auto Mode = Policy->getAsString();
    if (Mode != "retain" && Mode != "clear")
      return failure("rwsem_reader_release requires retain or clear");
    C.ClearRWSemReader = Mode == "clear";
  }
  if (!C.PerCPU.empty() && (!Image.IsRelocatable || !C.KernelID.empty()))
    return failure("per_cpu requires a module without kernel_id");
  if (auto *V = O->get("kernel_page_size")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("kernel_page_size requires a module without kernel_id");
    auto N = number(V, "kernel_page_size");
    if (!N)
      return N.takeError();
    if (!linux_model::validPageSize(*N, ISA))
      return failure("invalid kernel_page_size for this architecture");
    C.KernelPageSize = *N;
  } else if (I386 || X64) {
    C.KernelPageSize = PageSize;
  }
  if (const auto *V = O->get("kernel_warnings")) {
    if (!Image.IsRelocatable || !C.KernelID.empty() || !C.DriverPolicy ||
        !C.DriverPolicy->Taint)
      return failure("kernel_warnings requires a module without kernel_id and "
                     "driver_policy.taint");
    auto W = KernelWarnings::decode(*V, ISA);
    if (!W)
      return W.takeError();
    C.Warnings = std::move(*W);
  }

  if (const auto *V = O->get("kernel_thread")) {
    auto Thread = KernelThread::decode(*V, C.Imports, ISA, ContextBase,
                                       C.CurrentTask.size());
    if (!Thread)
      return Thread.takeError();
    if (Thread->needsWakeQueue() && !C.WaitQueue)
      return failure("kernel_thread wake_queue requires waitqueue_abi or GKI "
                     "with qspinlock");
    C.Thread = std::move(*Thread);
  }
  if (const auto *V = O->get("x86_cpuid")) {
    if (!I386 && !X64)
      return failure("x86_cpuid requires x86-64 or i386");
    auto CPUID = KernelCPUID::decode(*V, C.Imports, I386);
    if (!CPUID)
      return CPUID.takeError();
    C.CPUID = std::move(*CPUID);
  }
  if (const auto *V = O->get("port_io")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("port_io requires a module without kernel_id");
    auto Ports = KernelPortIO::decode(*V);
    if (!Ports)
      return Ports.takeError();
    C.Ports = std::move(*Ports);
  }
  if (const auto *V = O->get("dma_buffers")) {
    if (!Image.IsRelocatable || !C.KernelID.empty() || !C.HeapSize)
      return failure("dma_buffers requires a standalone module and heap");
    if (!C.KernelPageSize)
      return failure("dma_buffers requires kernel_page_size on arm64");
    auto Buffers = KernelDMABuffers::decode(*V, I386, *C.KernelPageSize);
    if (!Buffers)
      return Buffers.takeError();
    if (!C.DMAMasks.Transactions.empty() &&
        C.DMAMasks.Narrow != Buffers->Narrow)
      return failure("dma_buffers and dma_masks disagree on address_bits");
    C.DMABuffers = std::move(*Buffers);
  }
  if (const auto *V = O->get("io_mappings")) {
    if (!Image.IsRelocatable || !C.KernelID.empty())
      return failure("io_mappings requires a module without kernel_id");
    if (!C.KernelPageSize)
      return failure("io_mappings requires kernel_page_size on arm64");
    auto Mappings = KernelIOMappings::decode(*V, ISA, *C.KernelPageSize);
    if (!Mappings)
      return Mappings.takeError();
    C.IOMappings = std::move(*Mappings);
  }
  if (C.privateBytes() >= C.Memory)
    return failure("private kernel mappings exhaust memory_limit");
  if (const auto *V = O->get("x86_cpu")) {
    if (!X64 && !I386)
      return failure("x86_cpu requires x86-64 or i386");
    auto CPU = KernelX86CPU::decode(*V);
    if (!CPU)
      return CPU.takeError();
    C.X86CPU = std::move(*CPU);
  }
  if (const auto *V = O->get("memory_pages")) {
    if (!C.KernelPageSize)
      return failure("memory_pages requires kernel_page_size on arm64");
    auto Pages = KernelMemoryPages::decode(*V, I386, *C.KernelPageSize);
    if (!Pages)
      return Pages.takeError();
    C.MemoryPages = *Pages;
  }
  const auto Contract = I386  ? ExecutionContract::Software
                        : X64 ? ExecutionContract::CheckedX64
                              : ExecutionContract::CheckedAArch64;
  j::Object CPU;
  if (auto *Input = O->getObject("cpu"))
    CPU = *Input;
  if (!CPU.get("architecture"))
    CPU["architecture"] = guestArchitectureName(ISA);
  if (!CPU.get("contract"))
    CPU["contract"] = executionContractName(Contract);
  auto Config = executionConfigurationFromJSON(
      llvm::formatv("{0}", j::Value(std::move(CPU))).str());
  if (!Config)
    return Config.takeError();
  if (Config->Contract != Contract || Config->Architecture != ISA ||
      Config->PageSize.value_or(PageSize) != PageSize)
    return failure(
        I386
            ? "i386 requires a flat x86 software CPU with 4 KiB pages"
            : "a matching checked supervisor CPU with 4 KiB pages is required");
  C.CPU = *Config;
  return C;
}

std::string hex(uint64_t N) { return "0x" + llvm::utohexstr(N); }

struct Observation {
  std::string ID, Digest, Name;
  llvm::StringRef GKI;
  std::string KernelID, KernelDigest;
  uint64_t Base = 0, Size = 0;
  uint64_t TaskSize = 0;
  uint64_t CacheAddress = CacheTableBase;
  bool ShadowCallStack = false;
  std::optional<uint64_t> Entry, Result, Cleanup;
  bool CDeclEntry = false;
  bool Cleaned = false, ResolvedDependencies = false;
  std::shared_ptr<const KernelLayout> Layout, Provider;
  struct Dependency {
    std::string ID, Digest;
    std::shared_ptr<const KernelLayout> Layout;
    uint64_t Init = 0, Exit = 0;
    std::optional<int32_t> Status = std::nullopt;
    unsigned InitOrder = 0, ExitOrder = 0;
  };
  std::vector<Dependency> Dependencies;
  std::optional<size_t> FailedDependency;
  std::map<std::string, KernelImport> SharedImports;
  KernelServices Services;
  std::optional<KernelWarnings> Warnings;
  j::Array ParameterReport;
  std::optional<KernelThread> Thread;
  std::optional<ImageRange> StandalonePerCPU;
  std::optional<uint64_t> InitialPerCPUOffset;

  const std::optional<ImageRange> &perCPU() const {
    if (StandalonePerCPU)
      return StandalonePerCPU;
    return (Provider ? Provider : Layout)->PerCPU;
  }

  const KernelGate *gate(uint64_t PC) const {
    if (PC == KernelCPUID::ReturnGate && Services.CPUID.paravirtual()) {
      static const KernelGate Query{"pv_ops.cpu.cpuid", {1}};
      return &Query;
    }
    auto Find = [PC](const KernelLayout &L) -> const KernelGate * {
      auto I = L.Imports.find(PC);
      return I == L.Imports.end() ? nullptr : &I->second;
    };
    if (auto *Gate = Find(*Layout))
      return Gate;
    for (const auto &D : Dependencies)
      if (auto *Gate = Find(*D.Layout))
        return Gate;
    return nullptr;
  }

  llvm::Error
  reportImports(j::Object &O,
                const std::map<std::string, KernelImport> &Declarations) const {
    if (!Declarations.empty()) {
      j::Object Imports;
      for (const auto &[Symbol, Entry] : Declarations) {
        j::Object Details{{"address", hex(Entry.Address)}};
        if (Entry.Kind == ImportKind::PerCPU) {
          Details["kind"] = "per_cpu";
          Details["per_cpu_offset"] = hex(Entry.Address);
          if (!StandalonePerCPU)
            return failure("missing per_cpu import storage");
          Details["address"] = hex(StandalonePerCPU->Guest + Entry.Address);
          Details["size"] = hex(Entry.Size);
          Details["writable"] = true;
        } else if (Entry.Kind == ImportKind::Data) {
          Details["kind"] = "data";
          Details["size"] = hex(Entry.Size);
          if (Entry.I386PageOffset) {
            Details["i386_page_offset"] = hex(Entry.I386PageOffset);
            Details["physical_address"] =
                hex(Entry.Address - Entry.I386PageOffset);
          }
          if (Entry.Writable)
            Details["writable"] = true;
        } else if (Entry.Kind == ImportKind::BusFunction)
          Details["kind"] = "bus_function";
        else if (Entry.Kind == ImportKind::HeapFunction)
          Details["kind"] = "heap_function";
        else if (Entry.Kind == ImportKind::HeapCaches)
          Details["kind"] = "heap_caches";
        else
          Details["kind"] =
              Entry.Kind == ImportKind::Function ? "function" : "opaque";
        Imports[Symbol] = std::move(Details);
      }
      O["declared_imports"] = std::move(Imports);
    }
    return llvm::Error::success();
  }

  llvm::Expected<std::string> report() const {
    j::Object O{
        {"module_id", ID},
        {"image_sha256", Digest},
        {"base", hex(Base)},
        {"size", hex(Size)},
        {"relocatable", Layout->Relocatable},
        {"relocations", hex(Layout->Relocations)},
        {"import_count", hex(Layout->Imports.size() + Layout->BoundSymbols)},
        {"helper_bytes", hex(Services.Transferred)}};
    if (Provider) {
      O["kernel_id"] = KernelID;
      O["kernel_sha256"] = KernelDigest;
      O["kernel_exports"] = hex(Provider->Exports.size());
    } else if (!Layout->Relocatable)
      O["kernel_exports"] = hex(Layout->Exports.size());
    if (auto Size = Services.KernelPageSize)
      O["kernel_page_size"] = hex(*Size);
    if (Services.MemoryPages)
      O["memory_pages"] = Services.MemoryPages->report();
    if (Services.X86CPU)
      O["x86_cpu"] = Services.X86CPU->report();
    if (Services.Bitmap.NextBitArgs || Services.Bitmap.ClampNth) {
      j::Object B;
      if (Services.Bitmap.NextBitArgs)
        B["next_bit_args"] = Services.Bitmap.NextBitArgs;
      if (Services.Bitmap.ClampNth)
        B["clamp_nth"] = *Services.Bitmap.ClampNth;
      O["bitmap_abi"] = std::move(B);
    }
    if (const auto &PC = perCPU()) {
      O["per_cpu_base"] = hex(PC->Guest);
      O["per_cpu_size"] = hex(PC->Size);
      if (StandalonePerCPU)
        O["per_cpu_source"] = "declared";
    }
    if (InitialPerCPUOffset)
      O["initial_per_cpu_offset"] = hex(*InitialPerCPUOffset);
    if (Layout->AnalysisBase)
      O["analysis_base"] = hex(*Layout->AnalysisBase);
    if (TaskSize) {
      O["current_task_base"] = hex(ContextBase);
      O["current_task_size"] = hex(TaskSize);
    }
    if (ShadowCallStack) {
      O["shadow_stack_base"] = hex(ShadowBase);
      O["invocation_shadow_stack_base"] = hex(CallShadowBase);
      O["shadow_stack_size"] = hex(PageSize);
    }
    if (Provider || !Dependencies.empty() || !Services.Heap.Caches.empty() ||
        Services.Time.Jiffies) {
      O["bound_symbols"] = hex(Layout->BoundSymbols);
      O["checked_versions"] = hex(Layout->CheckedVersions);
    }
    if (ResolvedDependencies)
      O["dependency_source"] = "modinfo";
    if (ResolvedDependencies || !Dependencies.empty()) {
      j::Array A;
      for (const auto &D : Dependencies) {
        j::Object Item{{"module_id", D.ID},
                       {"image_sha256", D.Digest},
                       {"exports", hex(D.Layout->Exports.size())},
                       {"relocations", hex(D.Layout->Relocations)},
                       {"bound_symbols", hex(D.Layout->BoundSymbols)},
                       {"checked_versions", hex(D.Layout->CheckedVersions)}};
        if (Provider)
          if (auto E = reportImports(Item, D.Layout->DeclaredImports))
            return std::move(E);
        if (D.Init) {
          Item["init_entry"] = hex(D.Init);
          Item["cleanup_entry"] = hex(D.Exit);
          Item["cleanup_returned"] = D.ExitOrder != 0;
          if (D.InitOrder)
            Item["init_order"] = D.InitOrder;
          if (D.Status)
            Item["init_status"] = *D.Status;
          if (D.ExitOrder)
            Item["cleanup_order"] = D.ExitOrder;
        }
        A.emplace_back(std::move(Item));
      }
      if (FailedDependency)
        O["failed_dependency"] = Dependencies[*FailedDependency].ID;
      O["dependencies"] = std::move(A);
    }
    if (Entry)
      O["entry"] = hex(*Entry);
    if (CDeclEntry)
      O["entry_abi"] = "linux_kernel_i386_cdecl";
    if (!Name.empty())
      O["symbol"] = Name;
    if (Result) {
      O["return_value"] = hex(*Result);
      if (Layout->Relocatable && Name == "init_module")
        O["init_status"] = int64_t(int32_t(*Result));
    }
    if (Cleanup) {
      O["cleanup_entry"] = hex(*Cleanup);
      O["cleanup_returned"] = Cleaned;
    }
    for (auto [Key, Field] : TimeFields)
      if (auto Value = Services.Time.*Field)
        O[Key] = hex(*Value);
    if (const auto &Tree = Services.Tree; !Tree.Nodes.empty())
      O["device_tree"] = j::Object{{"nodes", hex(Tree.Nodes.size())},
                                   {"handles", hex(Tree.Handles.size())},
                                   {"properties", hex(Tree.Properties)},
                                   {"bytes", hex(Tree.Bytes)},
                                   {"mapped_bytes", hex(Tree.Data.size())}};
    if (const auto &F = Services.Firmware; !F.Requests.empty()) {
      j::Object Info{{"requests", hex(F.Requests.size())},
                     {"consumed", hex(F.Next)},
                     {"active", hex(F.Active)},
                     {"released", hex(F.Released)},
                     {"reserved_bytes", hex(F.Reserved)}};
      if (F.Buffered) {
        Info["buffer_requests"] = hex(F.Buffered);
        Info["copied_bytes"] = hex(F.Copied);
      }
      if (F.AsyncRequests) {
        Info["async_requests"] = hex(F.AsyncRequests);
        Info["pending"] = F.Pending.has_value();
        Info["callbacks"] = hex(F.Callbacks);
        Info["missing"] = hex(F.Missing);
        Info["rejected"] = hex(F.Rejected);
      }
      O["firmware"] = std::move(Info);
    }
    if (!Services.IOMappings.empty())
      O["io_mappings"] = Services.IOMappings.report();
    if (!Services.CPUID.empty())
      O["x86_cpuid"] = Services.CPUID.report();
    if (!Services.Ports.empty())
      O["port_io"] = Services.Ports.report();
    if (Services.URBs.Size)
      O["usb_urbs"] = Services.URBs.report();
    if (Thread)
      O["kernel_thread"] = Thread->report();
    if (!Services.DeferredWork.empty())
      O["deferred_work"] = Services.DeferredWork.report();
    if (!Services.Timers.empty())
      O["module_timers"] = Services.Timers.report();
    if (Warnings)
      O["kernel_warnings"] = Warnings->report();
    if (!Services.Drivers.empty())
      O["driver_registrations"] = Services.Drivers.report();
    if (Services.DriverPolicy)
      O["driver_policy"] = Services.DriverPolicy->report();
    if (Services.DMI)
      O["dmi"] = Services.DMI->report();
    if (!ParameterReport.empty())
      O["module_parameters"] = j::Array(ParameterReport);

    if (!Services.ModuleRequests.empty())
      O["module_requests"] = Services.ModuleRequests.report();
    if (const auto &B = Services.UserBuffer; B.Size)
      O["user_buffer"] = j::Object{{"base", hex(KernelUserBuffer::Base)},
                                   {"size", hex(B.Size)},
                                   {"to_user", hex(B.ToUser)},
                                   {"from_user", hex(B.FromUser)},
                                   {"zero_filled", hex(B.ZeroFilled)},
                                   {"faults", hex(B.Faults)}};
    if (!Services.RandomBytes.empty())
      O["random_bytes"] = j::Object{{"size", hex(Services.RandomBytes.size())},
                                    {"consumed", hex(Services.NextRandomByte)}};
    if (!Services.Delays.empty())
      O["delays"] = j::Object{{"transactions", hex(Services.Delays.size())},
                              {"consumed", hex(Services.NextDelay)}};
    if (Services.Time.Jiffies)
      O["jiffies_address"] = hex(JiffiesBase);
    if (!GKI.empty())
      O["gki"] = GKI;
    else if (Services.Kstrtobool)
      for (auto [Label, Mode] : BooleanModes)
        if (Mode == *Services.Kstrtobool)
          O["kstrtobool"] = Label;
    if (GKI.empty() && Services.StackMatchNumber)
      O["match_number"] = *Services.StackMatchNumber ? "stack" : "heap";
    if (!Services.Supplies.Transactions.empty()) {
      const auto &S = Services.Supplies;
      O["regulators"] = j::Object{{"transactions", hex(S.Transactions.size())},
                                  {"consumed", hex(S.Next)},
                                  {"live", hex(S.Current.Live)},
                                  {"enabled", hex(S.Current.Enabled)}};
    }
    if (!Services.Regulators.Transactions.empty()) {
      const auto &R = Services.Regulators;
      const auto *Last = R.Next ? &R.Transactions[R.Next - 1] : nullptr;
      O["regulator_bulk"] =
          j::Object{{"transactions", hex(R.Transactions.size())},
                    {"consumed", hex(R.Next)},
                    {"live", hex(Last ? Last->Live : 0)},
                    {"enabled", hex(Last ? Last->Enabled : 0)}};
    }
    if (!Services.RuntimePM.Transactions.empty()) {
      const auto &P = Services.RuntimePM;
      O["runtime_pm"] = j::Object{{"transactions", hex(P.Transactions.size())},
                                  {"consumed", hex(P.Next)}};
    }
    if (!Services.Resets.Transactions.empty()) {
      const auto &R = Services.Resets;
      O["reset_controls"] =
          j::Object{{"transactions", hex(R.Transactions.size())},
                    {"consumed", hex(R.Next)},
                    {"live", hex(R.Current.Live)},
                    {"acquired", hex(R.Current.Acquired)},
                    {"deassert_count", hex(R.Current.DeassertCount)},
                    {"triggered_count", hex(R.Current.TriggeredCount)}};
    }
    if (!Services.Clocks.Transactions.empty()) {
      const auto &C = Services.Clocks;
      O["clocks"] = j::Object{{"transactions", hex(C.Transactions.size())},
                              {"consumed", hex(C.Next)},
                              {"live", hex(C.Current.Live)},
                              {"prepared", hex(C.Current.Prepared)},
                              {"enabled", hex(C.Current.Enabled)}};
    }
    if (const auto &N = Services.Carrier; !N.Devices.empty())
      O["netif_carrier"] = j::Object{{"up", hex(N.Up)},
                                     {"down", hex(N.Down)},
                                     {"unchanged", hex(N.Unchanged)},
                                     {"events", hex(N.Events)}};
    if (const auto &R = Services.DeviceRefs; !R.Devices.empty())
      O["device_refs"] = j::Object{{"gets", hex(R.Gets)},
                                   {"puts", hex(R.Puts)},
                                   {"null_calls", hex(R.NullCalls)}};
    if (const auto &B = Services.DMABuffers; !B.Requests.empty())
      O["dma_buffers"] = j::Object{{"allocations", hex(B.Requests.size())},
                                   {"consumed", hex(B.Next)},
                                   {"failed", hex(B.Failures)},
                                   {"freed", hex(B.Freed)},
                                   {"live", hex(B.Live.size())}};
    if (!Services.DMAMasks.Transactions.empty())
      O["dma_masks"] = j::Object{
          {"transactions", hex(Services.DMAMasks.Transactions.size())},
          {"consumed", hex(Services.DMAMasks.Next)},
          {"errors", hex(Services.DMAMasks.Errors)}};
    if (!Services.PCIRegions.empty())
      O["pci_regions"] = Services.PCIRegions.report();
    if (!Services.PCIDevice.Transactions.empty())
      O["pci_device"] = j::Object{
          {"transactions", hex(Services.PCIDevice.Transactions.size())},
          {"consumed", hex(Services.PCIDevice.Next)},
          {"errors", hex(Services.PCIDevice.Errors)}};
    if (!Services.PCIConfig.empty())
      O["pci_config"] =
          j::Object{{"transactions", hex(Services.PCIConfig.size())},
                    {"consumed", hex(Services.NextPCIConfig)},
                    {"reads", hex(Services.PCIReads)},
                    {"writes", hex(Services.NextPCIConfig - Services.PCIReads -
                                   Services.PCILookups)},
                    {"lookups", hex(Services.PCILookups)},
                    {"errors", hex(Services.PCIErrors)}};
    if (!Services.GPIO.empty())
      O["gpio"] = j::Object{{"transactions", hex(Services.GPIO.size())},
                            {"consumed", hex(Services.NextGPIO)},
                            {"live", hex(Services.LiveGPIO)}};
    if (!Services.Regmap.empty())
      O["regmap"] = j::Object{{"transactions", hex(Services.Regmap.size())},
                              {"consumed", hex(Services.NextRegisterAccess)}};
    if (!Services.I2C.empty())
      O["i2c"] = j::Object{{"transactions", hex(Services.I2C.size())},
                           {"consumed", hex(Services.NextI2CAccess)}};
    if (!Services.SMBus.empty())
      O["smbus"] = j::Object{{"transactions", hex(Services.SMBus.size())},
                             {"consumed", hex(Services.NextSMBusAccess)}};
    if (!Services.USBControl.empty())
      O["usb_control"] =
          j::Object{{"transactions", hex(Services.USBControl.size())},
                    {"consumed", hex(Services.NextUSBControl)}};
    if (Services.MutexOwner)
      O["mutex_owner"] = hex(*Services.MutexOwner);
    if (const auto &L = Services.DeviceNames)
      O["device_name_layout"] = j::Object{
          {"driver", L->Driver}, {"bus", L->Bus}, {"class", L->Class}};
    if (const auto &L = Services.RateLimit)
      O["ratelimit_layout"] =
          j::Object{{"lock_size", L->LockSize},
                    {"flags_first", L->FlagsFirst},
                    {"counter", L->Remaining ? "remaining" : "printed"}};
    if (Services.QSpinlocks)
      O["spinlock_layout"] = "qspinlock";
    if (Services.QRWLocks)
      O["rwlock_layout"] = "qrwlock";
    if (Services.XArrayMarkShift)
      O["xarray_mark_shift"] = Services.XArrayMarkShift;
    if (const auto &ABI = Services.WaitQueue)
      O["waitqueue_abi"] =
          j::Object{{"priority_flag", ABI->PriorityFlag},
                    {"wake_returns_count", ABI->WakeReturnsCount},
                    {"separate_exclusive", ABI->SeparateExclusive}};
    if (Services.WaitEvent)
      O["wait_event"] = Services.WaitEvent->report();
    if (const auto &R = Services.RCURead)
      O["rcu_read"] = j::Object{{"task", hex(R->Task)},
                                {"nesting_offset", R->Nesting},
                                {"special_offset", R->Special}};
    if (Services.SocketBuffer)
      O["sk_buff_layout"] = Services.SocketBuffer->report();
    if (Services.SKBAllocator)
      O["skb_allocator"] = Services.SKBAllocator->report();
    if (Services.RWSemLayout)
      for (auto [Label, Mode] : RWSemLayouts)
        if (*Services.RWSemLayout == Mode)
          O["rwsem_layout"] = Label;
    if (Services.ClearRWSemReader)
      O["rwsem_reader_release"] =
          *Services.ClearRWSemReader ? "clear" : "retain";
    if (Services.MutexLayout)
      for (auto [Label, Mode] : MutexLayouts)
        if (*Services.MutexLayout == Mode)
          O["mutex_layout"] = Label;
    if (!SharedImports.empty())
      O["share_imports"] = true;
    const auto &Declarations =
        SharedImports.empty() ? Layout->DeclaredImports : SharedImports;
    if (auto E = reportImports(O, Declarations))
      return std::move(E);
    if (const auto &H = Services.Heap; H.Size) {
      O["heap"] = j::Object{{"base", hex(HeapBase)},
                            {"size", hex(H.Size)},
                            {"fill", hex(H.Fill)},
                            {"live", hex(H.Live.size())},
                            {"allocated_bytes", hex(H.InUse)},
                            {"peak_bytes", hex(H.Peak)},
                            {"allocations", hex(H.Allocations)},
                            {"frees", hex(H.Frees)},
                            {"failed", hex(H.Failed)}};
      for (auto [Key, Field] : HeapArguments)
        if (auto Present = H.Node.*Field)
          (*O.getObject("heap"))[Key] = *Present;
      if (H.VmallocSize) {
        auto *Fields = O.getObject("heap");
        (*Fields)["vmalloc_base"] = hex(H.vmallocBase());
        (*Fields)["vmalloc_size"] = hex(H.VmallocSize);
      }
      if (H.Managed) {
        auto *Fields = O.getObject("heap");
        (*Fields)["managed_allocations"] = hex(H.Managed);
        (*Fields)["managed_live"] = hex(H.ManagedLive);
      }
      if (!H.Caches.empty()) {
        auto *Fields = O.getObject("heap");
        (*Fields)["kmalloc_caches_base"] = hex(CacheAddress);
        (*Fields)["kmalloc_cache_count"] = hex(H.Caches.size());
      }
    }
    if (!Services.DeferredProbes.empty()) {
      j::Array Items;
      for (const auto &P : Services.DeferredProbes) {
        j::Object Row{{"device", hex(P.Device)}};
        if (j::isUTF8(P.Reason))
          Row["reason"] = P.Reason;
        else
          Row["reason_hex"] = llvm::toHex(P.Reason, true);
        Items.push_back(std::move(Row));
      }
      O["deferred_probes"] = std::move(Items);
    }
    if (!Services.Log.empty()) {
      j::Array Records;
      for (const auto &R : Services.Log) {
        j::Object Row{{"newline", R.Newline}, {"continuation", R.Continuation}};
        if (R.Level)
          Row["level"] = *R.Level;
        if (R.Device)
          Row["device"] = hex(*R.Device);
        if (R.NetDevice)
          Row["net_device"] = hex(*R.NetDevice);
        if (R.DebugDescriptor)
          Row["debug_descriptor"] = hex(*R.DebugDescriptor);
        if (R.DRMCategory)
          Row["drm_category"] = *R.DRMCategory;
        if (j::isUTF8(R.Text))
          Row["text"] = R.Text;
        else
          Row["text_hex"] = llvm::toHex(R.Text, true);
        Records.push_back(std::move(Row));
      }
      O["printk"] = std::move(Records);
    }
    j::Object Calls;
    for (const auto &[Name, Count] : Services.Calls)
      Calls[Name] = hex(Count);
    O["kernel_calls"] = std::move(Calls);
    return llvm::formatv("{0}", j::Value(std::move(O))).str();
  }
};

class Environment final : public ExecutionEnvironment {
public:
  Environment(Configuration Config, IntegerABI ABI,
              std::shared_ptr<Observation> State)
      : Config(std::move(Config)), ABI(ABI), State(std::move(State)) {}
  std::string name() const override { return "linux-kernel"; }
  std::vector<std::string> stageNames() const override {
    std::vector<std::string> Names{"loaded"};
    if (!Config.Lifecycle.empty())
      Names.push_back("dependencies_ready");
    if (Config.Entry || !Config.Symbol.empty())
      Names.push_back("returned");
    if (Config.Cleanup)
      Names.push_back("cleaned");
    if (!Config.Lifecycle.empty())
      Names.push_back("dependencies_cleaned");
    return Names;
  }
  llvm::Expected<ModuleMappingPlan>
  buildModule(const ModuleBinding &B, const modules::ModuleImage &M) override {
    if (B.ID != Config.ID || B.ModuleID != Config.ID ||
        !Config.KernelID.empty() || !Config.Dependencies.empty())
      return failure("only the configured kernel image can be mapped");
    auto Providers = Config.initialProviders();
    Providers.Declarations = Config.Imports.Declarations;
    return mapKernelImage(M.image(), Config.Memory - Config.privateBytes(),
                          Providers.empty() ? nullptr : &Providers);
  }
  bool executable(uint64_t Address, uint64_t Size) const {
    return State->Layout->executable(Address, Size) ||
           (State->Provider && State->Provider->executable(Address, Size)) ||
           llvm::any_of(State->Dependencies, [&](const auto &D) {
             return D.Layout->executable(Address, Size);
           });
  }
  bool canEnter(uint64_t Address) const {
    const bool Arm = Config.CPU.Architecture == GuestArchitecture::AArch64;
    return Address && (!Arm || !(Address & 3)) &&
           executable(Address, Arm ? 4 : 1);
  }
  llvm::Error initialize(ExecutionSession &Session,
                         ModuleBindings &Modules) override {
    auto &CPU = Session.cpu();
    auto Space = CPU.addressSpace();
    auto Binding = [&](const std::string &ID) {
      return ModuleBinding{ID, ID, ID, "linux-kernel", Space, {}, {}};
    };
    std::vector<ModuleBinding> Batch;
    if (!Config.KernelID.empty())
      Batch.push_back(Binding(Config.KernelID));
    for (const auto &ID : Config.Dependencies)
      Batch.push_back(Binding(ID));
    Batch.push_back(Binding(Config.ID));

    // The transaction builds in binding order. Nothing is published until
    // the entire group passes version, relocation and address-space checks.
    uint64_t Available = Config.Memory - Config.privateBytes();
    auto Providers = Config.initialProviders();
    std::map<std::string, KernelImport> Shared;
    if (Config.ShareImports)
      Config.Imports.shareWith(Providers);
    auto Build = [&](const ModuleBinding &B, const modules::ModuleImage &M)
        -> llvm::Expected<ModuleMappingPlan> {
      // A linked heap selection belongs to exactly one image. Do not
      // propagate its private gates to later dependencies or the caller.
      if (!Config.ShareImports) {
        if (B.ID == Config.ID)
          Providers.Declarations = Config.Imports.Declarations;
        else
          Providers.Declarations.clear();
        auto I = Config.LinkedHeap.Modules.find(B.ID);
        if (I != Config.LinkedHeap.Modules.end())
          for (const auto &D : I->second) {
            auto Entry = D.second;
            if (Entry.Kind == ImportKind::HeapCaches)
              Entry.Address = State->CacheAddress;
            Providers.Declarations.try_emplace(D.getKey(), Entry);
          }
      }
      auto Plan = mapKernelImage(M.image(), Available,
                                 Providers.empty() ? nullptr : &Providers);
      if (!Plan)
        return Plan.takeError();
      if (Config.ShareImports) {
        const auto &Layout =
            static_cast<const KernelLayout &>(*Plan->RuntimeData);
        Shared.insert(Layout.DeclaredImports.begin(),
                      Layout.DeclaredImports.end());
        if (B.ID == Config.ID)
          if (auto E = Providers.checkDeclarations(Shared))
            return std::move(E);
      }
      if (B.ID == Config.KernelID)
        if (auto E = Config.LinkedHeap.checkProvider(
                static_cast<const KernelLayout &>(*Plan->RuntimeData)))
          return std::move(E);
      if (B.ID != Config.ID)
        if (auto E = Providers.append(M.image().Arch, *Plan))
          return std::move(E);
      if (B.ID == Config.KernelID && !Config.Caches.empty() &&
          M.image().Arch == Arch::AArch64) {
        // A high linked Image can be well outside ADRP range of the low
        // standalone table. Put the read-only page before the first module,
        // with the usual guard page on either side.
        if (Providers.NextModule > UINT64_MAX - 2 * PageSize)
          return failure("no address space for linked kmalloc_caches");
        State->CacheAddress = Providers.NextModule;
        Providers.NextModule += 2 * PageSize;
      }
      Available -= Plan->Image.MappedBytes;
      return Plan;
    };
    if (auto E = Modules.materialize(Batch, Build))
      return E;
    State->SharedImports = std::move(Shared);
    State->ResolvedDependencies = Config.ResolveDependencies;
    if (!Config.KernelID.empty()) {
      const auto Kernel = Modules.find(Config.KernelID);
      State->KernelID = Config.KernelID;
      State->KernelDigest = Kernel->Source->imageDigest();
      State->Provider =
          std::static_pointer_cast<const KernelLayout>(Kernel->RuntimeData);
    }
    for (const auto &ID : Config.Dependencies) {
      const auto Dep = Modules.find(ID);
      State->Dependencies.push_back(
          {ID, Dep->Source->imageDigest(),
           std::static_pointer_cast<const KernelLayout>(Dep->RuntimeData)});
    }
    for (size_t I : Config.Lifecycle) {
      auto &D = State->Dependencies[I];
      const auto Dep = Modules.find(D.ID);
      auto Find = [&](llvm::StringRef Name) -> llvm::Expected<uint64_t> {
        auto S = Dep->Source->lookupSymbol(Name);
        if (!S)
          return S.takeError();
        if (!*S || (**S).Kind != modules::SymbolKind::Function)
          return failure("missing dependency function: " + D.ID + "/" + Name);
        auto V = D.Layout->resolveSymbol(Name, *S);
        if (!V)
          return V.takeError();
        if (!*V || !**V || !D.Layout->executable(**V))
          return failure("invalid dependency function: " + D.ID + "/" + Name);
        return **V;
      };
      auto Init = Find("init_module");
      if (!Init)
        return Init.takeError();
      auto Exit = Find("cleanup_module");
      if (!Exit)
        return Exit.takeError();
      D.Init = *Init;
      D.Exit = *Exit;
    }
    const auto Instance = Modules.find(Config.ID);
    State->ID = Config.ID;
    State->Digest = Instance->Source->imageDigest();
    State->Base = Instance->Base;
    State->Size = Instance->Size;
    State->Layout =
        std::static_pointer_cast<const KernelLayout>(Instance->RuntimeData);
    State->Services.Time = Config.Time;
    State->Services.KernelPageSize = Config.KernelPageSize;
    State->Services.MemoryPages = Config.MemoryPages;
    State->Services.X86CPU = std::move(Config.X86CPU);
    if (!Config.KernelPageSize)
      State->Services.KernelPageSize =
          (State->Provider ? State->Provider : State->Layout)->KernelPageSize;
    State->Services.Supplies = std::move(Config.Supplies);
    State->Services.Regulators = std::move(Config.Regulators);
    State->Services.RuntimePM = std::move(Config.RuntimePM);
    State->Services.Resets = std::move(Config.Resets);
    State->Services.Clocks = std::move(Config.Clocks);
    State->Services.Carrier = std::move(Config.Carrier);
    State->Services.DeviceRefs = std::move(Config.DeviceRefs);
    State->Services.DMABuffers = std::move(Config.DMABuffers);
    State->Services.DMAMasks = std::move(Config.DMAMasks);
    State->Services.PCIRegions = std::move(Config.PCIRegions);
    State->Services.PCIDevice = std::move(Config.PCIDevice);
    State->Services.PCIConfig = std::move(Config.PCIConfig);
    State->Services.GPIO = std::move(Config.GPIO);
    State->Services.Regmap = std::move(Config.Regmap);
    State->Services.I2C = std::move(Config.I2C);
    State->Services.SMBus = std::move(Config.SMBus);
    State->Services.USBControl = std::move(Config.USBControl);
    State->Services.MutexOwner = Config.MutexOwner;
    State->Services.MutexLayout = Config.MutexLayout;
    State->Services.RWSemLayout = Config.RWSemLayout;
    State->Services.ClearRWSemReader = Config.ClearRWSemReader;
    State->Services.RateLimit = Config.RateLimit;
    State->Services.DeviceNames = Config.DeviceNames;
    State->Services.QSpinlocks = Config.QSpinlocks;
    State->Services.QRWLocks = Config.QRWLocks;
    State->Services.XArrayMarkShift = Config.XArrayMarkShift;
    State->Services.WaitQueue = Config.WaitQueue;
    if (Config.RCURead) {
      State->Services.RCURead = Config.RCURead;
      State->Services.RCURead->Current = Config.EL0;
    }
    if (Config.ScheduleTask) {
      State->Services.ScheduleTask = Config.ScheduleTask;
      State->Services.ScheduleTask->Current = Config.EL0;
    }
    if (Config.WaitEvent) {
      State->Services.WaitEvent = Config.WaitEvent;
      auto &Event = *State->Services.WaitEvent;
      Event.Current = Config.EL0;
      for (const auto &[PC, Gate] : State->Layout->Imports)
        if (Gate.Name == "autoremove_wake_function") {
          auto Address = PC;
          if (Event.Wake && Event.Wake != Address)
            return failure(
                "wait_event wake_function conflicts with module import");
          Event.Wake = Address;
        }
      if (!Event.Wake)
        return failure("wait_event requires wake_function or an "
                       "autoremove_wake_function import");
    }
    State->Services.SocketBuffer = Config.SocketBuffer;
    State->Services.SKBAllocator = Config.SKBAllocator;
    State->Services.URBs.Size = Config.URBSize;
    State->Services.RandomBytes = std::move(Config.RandomBytes);
    State->Services.Delays = std::move(Config.Delays);
    State->Services.Tree = std::move(Config.Tree);
    if (auto E = Config.Firmware.bind(*Instance->Source, *State->Layout,
                                      ABI.info().WordSize))
      return E;
    State->Services.Firmware = std::move(Config.Firmware);
    State->Services.IOMappings = std::move(Config.IOMappings);
    State->Services.Ports = std::move(Config.Ports);
    State->Services.CPUID = std::move(Config.CPUID);
    // Checked x64 rejects port instructions by default. Software i386
    // needs admission checks even without a configured device.
    if (CPU.architecture() == GuestArchitecture::X86 ||
        (CPU.architecture() == GuestArchitecture::X64 &&
         (!State->Services.Ports.empty() || !State->Services.CPUID.empty())))
      X86 = &CPU;
    State->Services.DriverPolicy = Config.DriverPolicy;
    if (auto &P = State->Services.DriverPolicy; P && P->BottomHalves) {
      auto &B = *P->BottomHalves;
      if (Config.CPU.Architecture == GuestArchitecture::AArch64) {
        if (B.PerCPUOffset || !B.Offset || !Config.EL0 ||
            Config.CurrentTask.size() < B.Offset + 8)
          return failure(
              "arm64 softirqs requires current_task and preempt_count_offset");
        B.CurrentTask = Config.EL0;
        B.Counter = ContextBase + B.Offset;
      } else {
        const auto &Imports = State->Layout->DeclaredImports;
        auto Count = Imports.find("__preempt_count");
        if (B.PerCPUOffset) {
          // Some modules call out-of-line lock helpers without ever
          // referencing __preempt_count themselves.
          const auto At = *B.PerCPUOffset;
          if (At >= Config.PerCPU.size() || Config.PerCPU.size() - At < 4 ||
              Count != Imports.end())
            return failure("invalid explicit softirqs.per_cpu_offset");
          for (const auto &[Name, Slot] : Imports)
            if (Slot.Kind == ImportKind::PerCPU && Slot.Address < At + 4 &&
                At < Slot.Address + Slot.Size)
              return failure("softirq counter overlaps " + Name);
          B.Counter = ContextBase + At;
        } else {
          if (B.Offset || Count == Imports.end() ||
              Count->second.Kind != ImportKind::PerCPU ||
              Count->second.Size != 4 || Count->second.Address % 4)
            return failure(
                "x86 softirqs requires a four-byte per-CPU __preempt_count");
          // Relocations use an FS offset on i386 and a GS offset on x86-64.
          B.Counter = ContextBase + Count->second.Address;
        }
      }
    }

    auto Inputs = Config.Parameters.apply(*Instance->Source, *State->Layout,
                                          State->Services, CPU);
    if (!Inputs)
      return Inputs.takeError();
    State->ParameterReport = std::move(*Inputs);

    State->Services.ModuleRequests = std::move(Config.ModuleRequests);
    if (auto &P = State->Services.DriverPolicy)
      for (auto &L : P->SysfsLinks) {
        const auto &Imports = State->Layout->DeclaredImports;
        auto I = Imports.find(L.Parent);
        if (I == Imports.end() || I->second.Kind != ImportKind::Opaque)
          return failure("sysfs_links parent requires an opaque module import");
        L.Address = I->second.Address;
      }
    State->Services.DMI = std::move(Config.DMI);
    KernelDriverModules DriverModules{{*Instance->Source, *State->Layout}, {}};
    if (!Config.Drivers.empty() || !Config.DeferredWork.empty())
      for (size_t I : Config.Lifecycle) {
        const auto &D = State->Dependencies[I];
        DriverModules.Managed.emplace(
            D.ID, KernelDriverModules::Source{*Modules.find(D.ID)->Source,
                                              *D.Layout});
      }
    if (!Config.Drivers.empty()) {
      if (auto E =
              Config.Drivers.bind(DriverModules, Config.DriverPolicy,
                                  State->Services.IOMappings.addressBits()))
        return E;
      State->Services.Drivers = std::move(Config.Drivers);
    }
    if (Config.Thread) {
      if (auto E = Config.Thread->bind(*Instance->Source, *State->Layout))
        return E;
      State->Thread = std::move(Config.Thread);
    }
    if (!Config.DeferredWork.empty()) {
      if (auto E =
              Config.DeferredWork.bind(DriverModules, State->Services.Drivers))
        return E;
      State->Services.DeferredWork = std::move(Config.DeferredWork);
    }
    if (auto &P = State->Services.DriverPolicy; P && !P->IdleTimers.empty())
      if (auto E =
              P->bindTimers(*Instance->Source, *State->Layout, State->Services))
        return E;
    if (Config.Warnings) {
      if (auto E = Config.Warnings->bind(*Instance->Source, *State->Layout,
                                         State->Services, CPU))
        return E;
      State->Warnings = std::move(Config.Warnings);
    }

    if (!Config.Timers.empty()) {
      if (auto E = Config.Timers.bind(DriverModules, State->Services, CPU))
        return E;
      State->Services.Timers = std::move(Config.Timers);
    }
    if (Config.GKI) {
      State->GKI = Config.GKI->Label;
      State->Services.MemscanByte = Config.GKI->MemscanByte;
      State->Services.WaitForCompletionState =
          Config.GKI->WaitForCompletionState;
    }
    State->Services.Kstrtobool = Config.Kstrtobool;
    State->Services.StackMatchNumber = Config.StackMatchNumber;
    State->Services.Bitmap = Config.Bitmap;
    State->Name = Config.Symbol;
    auto Function = [&](llvm::StringRef Name) -> llvm::Expected<uint64_t> {
      auto S = Instance->Source->lookupSymbol(Name);
      if (!S)
        return S.takeError();
      if (*S && (**S).Kind != modules::SymbolKind::Function)
        return failure("missing kernel function: " + Name);
      auto V = State->Layout->resolveSymbol(Name, *S);
      if (!V)
        return V.takeError();
      if (!*V)
        return failure("missing kernel function: " + Name);
      if (!canEnter(**V))
        return failure("non-executable kernel symbol: " + Name);
      return **V;
    };
    State->Entry = Config.Entry;
    State->CDeclEntry = Config.CDeclEntry.has_value();
    if (auto Original = State->Layout->AnalysisBase;
        Config.Entry && Original && !canEnter(*Config.Entry) &&
        *Config.Entry >= *Original && *Config.Entry - *Original < State->Size)
      State->Entry = State->Base + (*Config.Entry - *Original);
    if (!Config.Symbol.empty()) {
      auto Address = Function(Config.Symbol);
      if (!Address)
        return Address.takeError();
      State->Entry = *Address;
    }
    if (State->Entry && !canEnter(*State->Entry))
      return failure("entry is outside executable kernel storage");
    if (Config.Cleanup) {
      auto Address = Function("cleanup_module");
      if (!Address)
        return Address.takeError();
      State->Cleanup = *Address;
    }
    std::vector<uint8_t> Stack(StackBytes), Gate(PageSize);
    for (uint64_t Address :
         {ReturnPC, CallReturnPC, CallbackReturnPC, KernelThread::Return}) {
      auto *Code = Gate.data() + (Address - ReturnPC);
      if (Config.CPU.Architecture != GuestArchitecture::AArch64)
        *Code = 0xc3;
      else
        llvm::support::endian::write32le(Code, 0xd65f03c0);
    }
    if (State->Services.CPUID.paravirtual())
      Gate[KernelCPUID::ReturnGate - ReturnPC] = 0xc3;
    std::vector<InitializedMapping> Private = {
        {StackBase, Read | Write, Stack},
        {CallStackBase, Read | Write, Stack},
        {ReturnPC, Read | Execute, Gate}};
    if (auto &T = State->Thread; T && T->reserved(Config.ShadowCallStack)) {
      Private.push_back({KernelThread::Stack, Read | Write, Stack});
      if (Config.ShadowCallStack)
        Private.push_back(
            {KernelThread::Shadow, Read | Write,
             llvm::ArrayRef<uint8_t>(Stack).take_front(PageSize)});
      if (!T->task().empty())
        Private.push_back({KernelThread::Handle, Read | Write, T->task()});
    }
    if (!Config.CurrentTask.empty()) {
      State->TaskSize = Config.CurrentTask.size();
      Private.push_back({ContextBase, Read | Write, Config.CurrentTask});
    }
    if (!Config.PerCPU.empty()) {
      const auto Base = Config.CPU.Architecture == GuestArchitecture::AArch64
                            ? ArmPerCPUBase
                            : ContextBase;
      State->StandalonePerCPU = ImageRange{0, Base, Config.PerCPU.size(), 0};
      Private.push_back({Base, Read | Write, Config.PerCPU});
    }
    if (Config.ShadowCallStack) {
      State->ShadowCallStack = true;
      auto ZeroPage = llvm::ArrayRef<uint8_t>(Stack).take_front(PageSize);
      Private.push_back({ShadowBase, Read | Write, ZeroPage});
      Private.push_back({CallShadowBase, Read | Write, ZeroPage});
      if (auto E = CPU.setReg(AArch64Register::X18, ShadowBase))
        return E;
    }
    for (const auto &[Symbol, Data] : Config.Imports.Pages) {
      const auto &Entry = Config.Imports.Declarations.find(Symbol)->second;
      const unsigned Access = Entry.Writable ? Read | Write : Read;
      Private.push_back({Entry.Address, Access, Data});
    }
    if (const auto &Tree = State->Services.Tree; !Tree.Data.empty())
      Private.push_back({KernelDeviceTree::Base, Read, Tree.Data});
    if (const auto &DMI = State->Services.DMI; DMI && !DMI->bytes().empty())
      Private.push_back({KernelDMI::Base, Read, DMI->bytes()});
    std::vector<uint8_t> EmptyName;
    if (Config.DeviceNames) {
      EmptyName.resize(PageSize);
      Private.push_back({DeviceNameLayout::Empty, Read, EmptyName});
    }
    std::vector<uint8_t> Ticks;
    if (Config.Time.Jiffies) {
      Ticks.resize(PageSize);
      llvm::support::endian::write64le(Ticks.data(), *Config.Time.Jiffies);
      Private.push_back({JiffiesBase, Read, Ticks});
    }
    auto Containers = State->Services.DeferredWork.containers(
        CPU.architecture() == GuestArchitecture::X86 ? 4 : 8);
    if (!Containers)
      return Containers.takeError();
    if (!Containers->empty())
      Private.push_back(
          {KernelDeferredWork::ContainerBase, Read | Write, *Containers});
    std::vector<uint8_t> TimerHeads;
    if (!State->Services.Timers.empty()) {
      TimerHeads.resize(State->Services.Timers.reservedBytes());
      Private.push_back({TimerBucketBase, Read | Write, TimerHeads});
    }
    std::vector<uint8_t> CacheTable;
    if (!Config.Caches.empty()) {
      State->Services.Heap.Caches = Config.Caches;
      CacheTable.resize(PageSize);
      static_assert(CacheHandleBase + PageSize - 1 <= UINT32_MAX);
      for (const auto &Cache : Config.Caches) {
        const auto Offset = Cache.first;
        auto *Slot = CacheTable.data() + Offset;
        if (ABI.info().WordSize == 4)
          llvm::support::endian::write32le(Slot,
                                           uint32_t(CacheHandleBase + Offset));
        else
          llvm::support::endian::write64le(Slot, CacheHandleBase + Offset);
      }
      Private.push_back({State->CacheAddress, Read, CacheTable});
    }
    if (!Config.UserPages.empty()) {
      State->Services.UserBuffer.Size = Config.UserPages.size();
      Private.push_back(
          {KernelUserBuffer::Base, Read | Write, Config.UserPages});
    }
    std::vector<uint8_t> Virtual;
    if (Config.VmallocSize) {
      auto Page = State->Services.KernelPageSize;
      if (!Page || Config.VmallocSize % *Page)
        return failure("heap.vmalloc_size requires whole guest pages with a "
                       "known kernel_page_size");
      auto &Heap = State->Services.Heap;
      Heap.VmallocSize = Config.VmallocSize;
      Heap.VmallocPage = *Page;
      Virtual.assign(Heap.VmallocSize, Config.HeapFill);
      Private.push_back({Heap.vmallocBase(), Read | Write, Virtual});
    }
    std::vector<uint8_t> Arena(Config.HeapSize, Config.HeapFill);
    if (!Arena.empty()) {
      auto &Heap = State->Services.Heap;
      Heap.Size = Config.HeapSize;
      Heap.Fill = Config.HeapFill;
      Heap.Node = Config.HeapNode;
      Heap.Free[Heap.Size].insert(HeapBase);
      Private.push_back({HeapBase, Read | Write, Arena});
    }
    auto Transaction = Space->prepareMappings(Private);
    if (!Transaction)
      return Transaction.takeError();
    if (auto E = (*Transaction)->commit())
      return E;
    Transaction->reset();
    if (Config.CPU.Architecture == GuestArchitecture::AArch64) {
      // A linked symbol already addresses the first CPU. Standalone
      // imports hold offsets from the start of the declared block.
      State->InitialPerCPUOffset = State->StandalonePerCPU
                                       ? State->StandalonePerCPU->Guest
                                       : Config.PerCPUOffset.value_or(0);
      if (auto E = CPU.setReg(AArch64Register::TPIDR_EL1,
                              *State->InitialPerCPUOffset))
        return E;
    } else if (const auto &PC = State->perCPU()) {
      const auto Base = Config.CPU.Architecture == GuestArchitecture::X86
                            ? CPURegister::X86FSBase
                            : CPURegister::X64GSBase;
      if (auto E = CPU.writeRegister(Base, {PC->Guest, 0}))
        return E;
    }
    return CPU.writeRegister(ABI.info().StackPointer,
                             {StackBase + StackBytes, 0});
  }

  SessionModelHooks modelHooks() override {
    SessionModelHooks Hooks;
    Hooks.BeforeInstruction = [this](uint64_t Address, uint32_t Size) {
      if (X86)
        PendingX86.reset();
      if (Gate)
        return Gate->admits(Address, Size) ? InstructionAdmission::Execute
                                           : InstructionAdmission::Stop;
      if (State->Warnings)
        if (auto Trap = State->Warnings->pendingInstruction())
          return *Trap == Address ? InstructionAdmission::Emulate
                                  : InstructionAdmission::Stop;

      if (!executable(Address, Size))
        return InstructionAdmission::Stop;
      if (X86) {
        auto I = KernelX86Instruction::inspect(*X86, Address, Size);
        if (!I) {
          X86Failure = llvm::toString(I.takeError());
          return InstructionAdmission::Stop;
        }
        if (*I) {
          PendingX86 = **I;
          return InstructionAdmission::Emulate;
        }
      }
      return InstructionAdmission::Execute;
    };
    return Hooks;
  }
  bool observeInstruction(ExecutionBackend &, uint64_t Address,
                          uint32_t Size) override {
    // A boundary can be visited again after a quantum expires. Release
    // the gate only on admission of its final RET or indirect jump.
    if (Gate && Address + Size == Gate->End)
      Gate.reset();
    return false;
  }

  llvm::Expected<EnvironmentAction> next(ExecutionSession &S,
                                         ModuleBindings &) override {
    if (Invoking)
      return EnvironmentAction{Action::RunCPU, PC, "invocation", {}};
    const bool Managed = !Config.Lifecycle.empty();
    if (Phase == Loaded) {
      Phase = Managed ? LoadDependencies : State->Entry ? Start : Finished;
      return EnvironmentAction{Action::StageBoundary, 0, "loaded", {}};
    }
    if (Phase == LoadDependencies &&
        ActiveDependencies == Config.Lifecycle.size()) {
      Phase = Start;
      return EnvironmentAction{
          Action::StageBoundary, 0, "dependencies_ready", {}};
    }
    if (Phase == Returned) {
      const auto Status = int32_t(*State->Result);
      // As in do_init_module(), a positive status from a managed module
      // does not free its dependencies until its exit function returns.
      Phase = Managed ? (Status < 0 ? UnloadDependencies : Cleanup)
                      : (State->Cleanup && Status == 0 ? Cleanup : Finished);
      return EnvironmentAction{Action::StageBoundary, 0, "returned", {}};
    }
    if (Phase == Cleaned) {
      Phase = Managed ? UnloadDependencies : Finished;
      return EnvironmentAction{Action::StageBoundary, 0, "cleaned", {}};
    }
    if (Phase == UnloadDependencies && !ActiveDependencies) {
      Phase = Finished;
      return EnvironmentAction{
          Action::StageBoundary, 0, "dependencies_cleaned", {}};
    }
    if (Phase == Finished) {
      if (State->FailedDependency) {
        const auto &D = State->Dependencies[*State->FailedDependency];
        return failure("dependency init_module failed: " + D.ID + " (" +
                       llvm::Twine(*D.Status) + ")");
      }
      return EnvironmentAction{Action::Completed, 0, "finished", {}};
    }
    if (Phase == Start || Phase == Cleanup || Phase == LoadDependencies ||
        Phase == UnloadDependencies) {
      // A stack-only entry may still call ordinary regparm(3) helpers.
      const auto &CallABI =
          Phase == Start && Config.CDeclEntry ? *Config.CDeclEntry : ABI;
      auto Frame =
          CallABI.prepareCall(S.cpu(), StackBase, StackBytes, ReturnPC,
                              Phase == Start ? llvm::ArrayRef(Config.Arguments)
                                             : llvm::ArrayRef<uint64_t>());
      if (!Frame)
        return Frame.takeError();
      ReturnSP = Frame->ReturnStackPointer;
      if (Phase == LoadDependencies) {
        auto &D = State->Dependencies[Config.Lifecycle[ActiveDependencies]];
        D.InitOrder = ActiveDependencies + 1;
        PC = D.Init;
        Phase = StartingDependency;
      } else if (Phase == UnloadDependencies) {
        PC = State->Dependencies[Config.Lifecycle[ActiveDependencies - 1]].Exit;
        Phase = CleaningDependency;
      } else {
        PC = Phase == Cleanup ? *State->Cleanup : *State->Entry;
        Phase = Phase == Cleanup ? Cleaning : Running;
      }
    }
    return EnvironmentAction{Action::RunCPU,
                             PC,
                             Phase == StartingDependency ? "dependency_init"
                             : Phase == CleaningDependency
                                 ? "dependency_cleanup"
                             : Phase == Running ? "executing"
                                                : "cleanup",
                             {}};
  }

  llvm::Error afterCPUExit(ExecutionSession &S,
                           const SessionExit &Exit) override {
    if (Exit.Kind == SessionExitKind::InvocationReturn) {
      if (Callback || (State->Thread && State->Thread->active()))
        return failure("kernel callback bypassed its return boundary");
      return checkShadowStack(S.cpu(), CallShadowBase);
    }
    auto &CPU = S.cpu();
    auto Next = CPU.readRegister(programCounterRegister(CPU.architecture()));
    if (!Next)
      return Next.takeError();
    PC = (*Next)[0];
    if (Exit.Kind != SessionExitKind::ModelBoundary)
      return llvm::Error::success();
    if (!X86Failure.empty())
      return failure(X86Failure);
    if (!Gate && State->Warnings && State->Warnings->pendingInstruction())
      return State->Warnings->complete(CPU, State->Services, *State->Layout,
                                       PC);

    if (PendingX86) {
      // Only a charged ModelBoundary can publish the transfer. The same
      // instruction can be observed again after a watch or a quantum.
      auto I = *PendingX86;
      PendingX86.reset();
      if (I.Operation == KernelX86Instruction::Kind::CPUID)
        return State->Services.CPUID.execute(CPU, I, PC);
      return State->Services.Ports.execute(CPU, I, PC);
    }
    if (State->Thread && State->Thread->active() && !Callback && !Gate &&
        PC == KernelThread::Return) {
      if (auto E = checkShadowStack(CPU, KernelThread::Shadow))
        return E;
      return dispatchThread(CPU, KernelThread::Complete);
    }
    if (Callback && !Gate && PC == CallbackReturnPC)
      return finishCallback(CPU);
    if (!Gate)
      if (const auto *Entry = State->gate(PC)) {
        Gate.emplace(ActiveGate{Entry, PC, PC + Entry->Code.Size});
        if (Entry->Code.ServiceOffset)
          return llvm::Error::success();
      }
    if (Gate) {
      if (Gate->Serviced || PC != Gate->boundary())
        return failure("control left kernel import at " + hex(PC));
      auto &T = State->Thread;
      const auto &Name = Gate->Entry->Name;
      if (State->Warnings && State->Warnings->handles(Name)) {
        ++State->Services.Calls[Name];
        if (auto E = State->Warnings->enter(CPU, ABI, State->Services,
                                            *State->Layout, Gate->Start))
          return E;
        Gate->Serviced = true;
        return llvm::Error::success();
      }

      if (T && KernelThread::handles(Name)) {
        if (Invoking || (Callback && (T->active() || !inHotplugCallback())))
          return failure("nested kernel_thread operation");
        ++State->Services.Calls[Name];
        auto Action = T->enter(CPU, ABI, State->Services, Name);
        if (!Action)
          return Action.takeError();
        Gate->Serviced = true;
        if (*Action != KernelThread::Continue)
          return dispatchThread(CPU, *Action);
        return llvm::Error::success();
      }
      // __wake_up can replace argument zero with its result on arm64 or i386.
      std::optional<uint64_t> Wake;
      if (T && T->waitingForWake() && Name == "__wake_up") {
        auto Queue = CPU.readRegister(ABI.info().Arguments[0]);
        if (!Queue)
          return Queue.takeError();
        Wake = (*Queue)[0];
      }
      if ((Callback || ParentCallback) && Name == "request_firmware_nowait")
        return failure("nested firmware callback submission");
      if (auto E = State->Services.enter(CPU, ABI, Name))
        return E;
      Gate->Serviced = true;
      if (Wake && T->wake(*Wake)) {
        if (Invoking || (Callback && !inHotplugCallback()))
          return failure("nested kernel_thread wake");
        return dispatchThread(CPU, KernelThread::Start);
      }
      return dispatchCallback(CPU);
    }
    if (Callback || Invoking || (State->Thread && State->Thread->active()) ||
        PC != ReturnPC)
      return failure("control left kernel code at " + hex(PC));
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    if ((*SP)[0] != ReturnSP)
      return failure("kernel call returned with an unbalanced stack");
    if (auto E = checkShadowStack(CPU, ShadowBase))
      return E;
    if (Phase == CleaningDependency) {
      auto &D = State->Dependencies[Config.Lifecycle[--ActiveDependencies]];
      D.ExitOrder = ++ReleasedDependencies;
      Phase = UnloadDependencies;
    } else if (Phase == Cleaning) {
      State->Cleaned = true;
      Phase = Cleaned;
    } else {
      auto V =
          ABI.readResult(CPU, Phase != StartingDependency && Config.ReturnU64);
      if (!V)
        return V.takeError();
      if (Phase == StartingDependency) {
        size_t Index = Config.Lifecycle[ActiveDependencies];
        auto &D = State->Dependencies[Index];
        D.Status = int32_t(*V);
        if (*D.Status < 0) {
          State->FailedDependency = Index;
          Phase = UnloadDependencies;
        } else {
          ++ActiveDependencies;
          Phase = LoadDependencies;
        }
      } else {
        State->Result = *V;
        Phase = Returned;
      }
    }
    return llvm::Error::success();
  }

  llvm::Expected<GuestInvocationPlan>
  planInvocation(ExecutionSession &, ModuleBindings &,
                 const GuestInvocationRequest &Request, uint64_t Entry,
                 llvm::StringRef Stage) override {
    const auto Expected = Config.CPU.Architecture == GuestArchitecture::X86
                              ? IntegerCallingConvention::LinuxKernelI386
                          : Config.CPU.Architecture == GuestArchitecture::X64
                              ? IntegerCallingConvention::SysVAMD64
                              : IntegerCallingConvention::AAPCS64;
    const bool CDecl =
        Config.CPU.Architecture == GuestArchitecture::X86 &&
        Request.ABI == IntegerCallingConvention::LinuxKernelI386CDecl;
    if ((Stage != "loaded" && Stage != "dependencies_ready" &&
         Stage != "returned") ||
        Invoking || (!CDecl && Request.ABI != Expected) || !canEnter(Entry))
      return failure(
          "invocation requires a loaded kernel function and matching ABI");
    return GuestInvocationPlan{CallStackBase, StackBytes, CallReturnPC};
  }
  llvm::Error beginInvocation(ExecutionSession &S,
                              const GuestInvocationFrame &F) override {
    if (Config.ShadowCallStack)
      if (auto E = S.cpu().setReg(AArch64Register::X18, CallShadowBase))
        return E;
    Invoking = true;
    PC = F.Entry;
    return llvm::Error::success();
  }
  llvm::Error finishInvocation(ExecutionSession &,
                               const GuestInvocationResult &) override {
    Invoking = false;
    return llvm::Error::success();
  }

private:
  llvm::Error checkShadowStack(ExecutionBackend &CPU, uint64_t Base) const {
    if (!Config.ShadowCallStack)
      return llvm::Error::success();
    auto Pointer = CPU.reg(AArch64Register::X18);
    if (!Pointer)
      return Pointer.takeError();
    if (*Pointer != Base)
      return failure("kernel call returned with an unbalanced shadow stack");
    return llvm::Error::success();
  }

  Configuration Config;
  IntegerABI ABI;
  std::shared_ptr<Observation> State;
  size_t ActiveDependencies = 0;
  unsigned ReleasedDependencies = 0;
  enum {
    Loaded,
    LoadDependencies,
    StartingDependency,
    Start,
    Running,
    Returned,
    Cleanup,
    Cleaning,
    Cleaned,
    UnloadDependencies,
    CleaningDependency,
    Finished
  } Phase = Loaded;
  bool Invoking = false;
  uint64_t PC = 0, ReturnSP = 0;
  ExecutionBackend *X86 = nullptr;
  std::optional<KernelX86Instruction> PendingX86;
  std::string X86Failure;
  using ActiveGate = KernelActiveGate;
  std::optional<ActiveGate> Gate;

  llvm::Error dispatchThread(ExecutionBackend &CPU, KernelThread::Action What) {
    // A CPU startup callback may wake its worker. The worker yields back
    // into that callback and a later teardown callback may stop it. Keep
    // the two callback frames distinct even when their stack tops match.
    if (What != KernelThread::Complete && State->Thread->active()) {
      if (ParentCallback)
        return failure("nested kernel_thread switch");
      ParentCallback.swap(Callback);
    } else if (ParentCallback) {
      if (Callback)
        return failure("worker suspended inside callback");
      ParentCallback.swap(Callback);
    }
    return State->Thread->dispatch(CPU, ABI, State->Services, What, PC, Gate,
                                   Config.EL0.get(), Config.ShadowCallStack);
  }

  // A synchronous module callback runs in this session, on the caller's
  // stack, with the same instruction, event and time budgets. Suspend the
  // serviced gate so the callback may itself reach ordinary helper gates.
  struct CallbackFrame {
    ActiveGate Caller;
    uint64_t SP, ReturnSP, Link, Shadow;
  };
  std::optional<CallbackFrame> Callback, ParentCallback;

  bool inHotplugCallback() const {
    using Call = KernelDrivers::DriverCall;
    const auto &Pending = State->Services.Drivers.pendingCall();
    return Pending && (Pending->Action == Call::CPUStartup ||
                       Pending->Action == Call::CPUTeardown);
  }

  llvm::Error dispatchCallback(ExecutionBackend &CPU) {
    auto &Services = State->Services;
    const auto &DMI = Services.DMI;
    const auto &Call = Services.Drivers.pendingCall();
    const auto &Work = Services.Firmware.Pending;
    const bool Deliver = Work && Work->ready();
    if (Callback || ParentCallback) {
      // Ordinary helper calls may run inside the one suspended gate.
      if ((Call && DMI && DMI->pending()) ||
          (Deliver && (Call || (DMI && DMI->pending()))))
        return failure("nested kernel callback");
      return llvm::Error::success();
    }
    if (Deliver)
      return beginCallback(CPU, Work->Entry, {Work->Address, Work->Context});
    if (Call)
      return beginCallback(CPU, Call->Entry, {Call->Argument});
    if (DMI && DMI->pending())
      return beginCallback(CPU, DMI->pending()->Entry,
                           {DMI->pending()->Object});
    return llvm::Error::success();
  }

  llvm::Error beginCallback(ExecutionBackend &CPU, uint64_t Entry,
                            llvm::ArrayRef<uint64_t> Arguments) {
    if (!canEnter(Entry))
      return failure("non-executable kernel callback");
    const auto &Info = ABI.info();
    auto SP = CPU.readRegister(Info.StackPointer);
    if (!SP)
      return SP.takeError();
    uint64_t Base = Invoking ? CallStackBase
                    : State->Thread && State->Thread->active()
                        ? KernelThread::Stack
                        : StackBase;
    uint64_t Top = (*SP)[0];
    if (Top <= Base || Top > Base + StackBytes)
      return failure("kernel callback outside caller stack");
    uint64_t Link = 0, Shadow = 0;
    if (Info.Link != CPURegister::Invalid) {
      auto LR = CPU.readRegister(Info.Link);
      if (!LR)
        return LR.takeError();
      Link = (*LR)[0];
    }
    if (Config.ShadowCallStack) {
      auto X18 = CPU.reg(AArch64Register::X18);
      if (!X18)
        return X18.takeError();
      Shadow = *X18;
    }
    auto Frame =
        ABI.prepareCall(CPU, Base, Top - Base, CallbackReturnPC, Arguments);
    if (!Frame)
      return Frame.takeError();
    Callback.emplace(
        CallbackFrame{*Gate, Top, Frame->ReturnStackPointer, Link, Shadow});
    Gate.reset();
    PC = Entry;
    return llvm::Error::success();
  }

  llvm::Error finishCallback(ExecutionBackend &CPU) {
    const auto &Info = ABI.info();
    auto SP = CPU.readRegister(Info.StackPointer);
    if (!SP)
      return SP.takeError();
    if ((*SP)[0] != Callback->ReturnSP)
      return failure("kernel callback returned with an unbalanced stack");
    if (auto E = checkShadowStack(CPU, Callback->Shadow))
      return E;
    if (Info.Link != CPURegister::Invalid)
      if (auto E = CPU.writeRegister(Info.Link, {Callback->Link, 0}))
        return E;
    if (auto E = CPU.writeRegister(Info.StackPointer, {Callback->SP, 0}))
      return E;
    auto &Services = State->Services;
    auto &F = Services.Firmware;
    if (F.Pending && F.Pending->ready()) {
      // The continuation returns void. Resume the saved wait or restore
      // the successful submission result at the original import gate.
      auto Work = std::move(*F.Pending);
      F.Pending.reset();
      ++F.Callbacks;
      F.Missing += Work.Address == 0;
      if (Work.Completion) {
        if (auto E = Services.completionCall(CPU, ABI, Work.Wait,
                                             Work.Completion, Work.Timeout))
          return E;
      } else if (auto E = CPU.writeRegister(Info.Result, {0, 0}))
        return E;
    } else if (Services.DMI && Services.DMI->pending()) {
      auto Value = CPU.readRegister(Info.Result);
      if (!Value)
        return Value.takeError();
      auto Count = Services.DMI->resume(Services, CPU, uint32_t((*Value)[0]));
      if (!Count)
        return Count.takeError();
      if (auto E = CPU.writeRegister(Info.Result, {*Count, 0}))
        return E;
    } else if (auto E = Services.Drivers.finishCall(Services, CPU, ABI))
      return E;
    Gate = Callback->Caller;
    PC = Gate->boundary();
    Callback.reset();
    return dispatchCallback(CPU);
  }
};
} // namespace
} // namespace neverd::emulation::linux_supervisor

namespace neverd::emulation {
llvm::Expected<ExecutionRunFactoryResult>
createLinuxKernelExecution(ExecutionCreationInput Input,
                           std::shared_ptr<modules::ModuleSet> Sources) {
  using namespace linux_supervisor;
  if (!Sources || Input.EnvironmentKind != "linux-kernel" ||
      !Input.Options.Bindings.empty() || !Input.Bindings.empty())
    return failure("use module_id with optional kernel_id and dependency_ids "
                   "without extra bindings");
  auto Config = decode(Input.EnvironmentJSON, *Sources);
  if (!Config)
    return Config.takeError();
  auto ABI = kernelABI(Config->CPU.Architecture);
  if (!ABI)
    return ABI.takeError();
  auto Physical = PhysicalMemory::create(Config->Memory);
  if (!Physical)
    return Physical.takeError();
  auto Space = AddressSpace::create(*Physical, Config->Memory);
  if (!Space)
    return Space.takeError();
  if (!Config->CurrentTask.empty())
    Config->EL0 = std::make_shared<uint64_t>(ContextBase);
  auto CPU = createExecutionBackend(Config->CPU, *Space, Config->EL0);
  if (!CPU)
    return CPU.takeError();
  auto State = std::make_shared<Observation>();
  const auto TransferLimit = Input.Options.MemoryTransferLimit;
  auto Run = ExecutionRun::create(
      std::move(CPU->CPU), std::move(Sources),
      std::make_unique<Environment>(std::move(*Config), *ABI, State),
      std::move(Input.Options));
  if (!Run)
    return Run.takeError();
  ExecutionSpaceResolver Resolve = [S = *Space](llvm::StringRef Name)
      -> llvm::Expected<std::shared_ptr<AddressSpace>> {
    if (!Name.empty() && Name != "kernel")
      return failure("unknown address space");
    return S;
  };
  ExecutionSpaceIdentifier Identify =
      [S = *Space](const auto &Candidate) -> llvm::Expected<std::string> {
    if (Candidate != S)
      return failure("foreign address space");
    return std::string("kernel");
  };
  return ExecutionRunFactoryResult{std::move(*Run), std::move(Resolve),
                                   std::move(Identify), TransferLimit,
                                   [State] { return State->report(); }};
}
} // namespace neverd::emulation
