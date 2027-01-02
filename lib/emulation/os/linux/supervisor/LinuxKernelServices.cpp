//===- LinuxKernelServices.cpp - Bounded supervisor import gates ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A gate handles the helper's effects in stopped guest RAM. The checked CPU
/// executes the return or indirect jump, keeping guest control flow visible.

#include "LinuxKernelImage.h"
#include "LinuxKernelPrint.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringSwitch.h"

#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
// lib/list_debug.c checks only the immediate neighbours. The guest's inline
// list operation performs all stores, including any list_del poison values.
// Stop on inconsistent input before the caller would enter WARN/BUG handling.
llvm::Expected<uint64_t> validateList(ExecutionBackend &CPU,
                                      const IntegerABIInfo &Info,
                                      uint64_t &Bytes, bool Add, uint64_t Entry,
                                      uint64_t Prev, uint64_t Next) {
  const auto Width = Info.WordSize;
  auto Node = [&](uint64_t Address) {
    return Address && !(Address % Width) &&
           Address <= Info.wordMax() - 2 * Width;
  };
  if (!Node(Entry))
    return failure("kernel list requires a valid aligned entry");
  if (Add) {
    if (Entry == Prev || Entry == Next)
      return failure("kernel list insertion aliases a neighbour");
  } else {
    auto P = readKernelPointer(CPU, Entry + Width, Bytes, "list entry.prev");
    if (!P)
      return P.takeError();
    auto N = readKernelPointer(CPU, Entry, Bytes, "list entry.next");
    if (!N)
      return N.takeError();
    Prev = *P;
    Next = *N;
  }
  if (!Node(Prev) || !Node(Next))
    return failure("kernel list requires valid aligned neighbours");
  auto Check = [&](uint64_t Address, uint64_t Expected,
                   llvm::StringRef Field) -> llvm::Error {
    auto Word = readKernelPointer(CPU, Address, Bytes, Field);
    if (!Word)
      return Word.takeError();
    if (*Word != Expected)
      return failure("inconsistent kernel " + Field);
    return llvm::Error::success();
  };
  if (Add) {
    if (auto E = Check(Next + Width, Prev, "list next.prev"))
      return E;
    if (auto E = Check(Prev, Next, "list prev.next"))
      return E;
  } else {
    if (auto E = Check(Prev, Entry, "list prev.next"))
      return E;
    if (auto E = Check(Next + Width, Entry, "list next.prev"))
      return E;
  }
  return 1;
}
} // namespace

llvm::Error KernelServices::enter(ExecutionBackend &CPU, const IntegerABI &ABI,
                                  llvm::StringRef Name) {
  ++Calls[Name.str()];
  if (Name == "__rcu_read_lock" || Name == "__rcu_read_unlock") {
    if (!RCURead)
      return failure(Name + " requires rcu_read");
    return RCURead->update(*this, CPU, Name == "__rcu_read_lock");
  }
  if (Name == "pv_ops.cpu.cpuid")
    return CPUID.call(*this, CPU, ABI);
  const auto &Info = ABI.info();
  // Function tracing observes the call without changing the argument bank.
  // The x86 return thunk is reached by a tail branch with the result live.
  const bool I386 = Info.Architecture == GuestArchitecture::X86;
  if ((I386 || Info.Architecture == GuestArchitecture::X64) &&
      (Name == "__fentry__" || Name == "__x86_return_thunk" ||
       x86IndirectThunkRegister(Name, I386)))
    return llvm::Error::success();
  // Bluetooth forwards a va_list to printk with a fixed prefix. Its
  // wrappers return void, including on the i386 stack-only variadic ABI.
  if (Name == "bt_info" || Name == "bt_warn" || Name == "bt_err")
    return print(CPU, ABI, Name).takeError();
  // Fixed signatures use the i386 regparm bank. Variadic calls and
  // queue allocation use stack slots for the whole argument list.
  const bool TimeHelper =
      Name == "___ratelimit" || Name == "round_jiffies" ||
      Name == "round_jiffies_up" || Name == "round_jiffies_relative" ||
      Name == "round_jiffies_up_relative" || Name == "get_jiffies_64" ||
      Name.starts_with("ktime_get") || Name == "__ktime_get_real_seconds" ||
      Name == "ns_to_timespec64" || Name.starts_with("jiffies_to_") ||
      Name.ends_with("_to_jiffies") || Name == "nsecs_to_jiffies64" ||
      Name == "mktime64" || Name == "time64_to_tm" ||
      Name == "rtc_time64_to_tm" || Name == "rtc_tm_to_time64" ||
      Name == "rtc_valid_tm" || Name == "rtc_month_days" ||
      Name == "rtc_year_days";
  const bool Delay = !Delays.empty() &&
                     (Name == "msleep" || Name == "msleep_interruptible" ||
                      Name.starts_with("usleep_range") ||
                      Name.ends_with("delay") || KernelDelay::isTimeout(Name));
  const bool Probe = Name == "dev_err_probe" || Name == "dev_warn_probe";
  const bool DeviceLog = Name.starts_with("_dev_") || netDeviceLog(Name) ||
                         Name == "__dynamic_pr_debug" ||
                         Name == "__dynamic_dev_dbg";
  const bool USB = Name == "usb_control_msg" ||
                   Name == "usb_control_msg_send" ||
                   Name == "usb_control_msg_recv";
  const auto BufferOp = UserBuffer.operation(
      Name, Info.Architecture == GuestArchitecture::AArch64);
  const bool PropertyAccess =
      !Tree.Nodes.empty() &&
      (Name == "of_get_property" || Name.starts_with("of_property_") ||
       Name.starts_with("device_property_") ||
       Name.starts_with("fwnode_property_"));
  const bool RegulatorAccess = !Regulators.Transactions.empty() &&
                               (Name.starts_with("regulator_bulk_") ||
                                Name.starts_with("devm_regulator_bulk_"));
  const bool SupplyAccess =
      !Supplies.Transactions.empty() && !Name.contains("regulator_bulk_") &&
      (Name.starts_with("regulator_") || Name.starts_with("devm_regulator_"));
  const bool RuntimePMAccess =
      !RuntimePM.Transactions.empty() &&
      (Name.starts_with("__pm_runtime_") || Name.starts_with("pm_runtime_") ||
       Name.starts_with("usb_autopm_"));
  const bool ResetAccess =
      !Resets.Transactions.empty() &&
      (Name == "__reset_control_get" || Name == "__devm_reset_control_get" ||
       Name.starts_with("reset_control_"));
  const bool ClockAccess =
      !Clocks.Transactions.empty() &&
      (Name.starts_with("clk_") || Name.starts_with("devm_clk_"));
  const bool GPIOAccess = !GPIO.empty() && (Name.starts_with("gpiod_") ||
                                            Name.starts_with("devm_gpiod_") ||
                                            Name == "gpiochip_get_data");
  const bool CarrierAccess =
      !Carrier.Devices.empty() &&
      (Name == "netif_carrier_on" || Name == "netif_carrier_off" ||
       Name == "netif_carrier_event");
  const bool DeviceRefAccess = !DeviceRefs.Devices.empty() &&
                               (Name == "get_device" || Name == "put_device");
  const bool DMABufferAccess =
      !DMABuffers.Requests.empty() &&
      (Name == "dma_alloc_attrs" || Name == "dma_free_attrs");
  const bool DMAMaskAccess =
      !DMAMasks.Transactions.empty() && KernelDMAMasks::handles(Name);
  const bool PCIRegionAccess =
      !PCIRegions.empty() && KernelPCIRegions::handles(Name);
  const bool PCIDeviceAccess =
      !PCIDevice.Transactions.empty() && KernelPCIDevice::handles(Name);
  const bool PCIConfigAccess =
      !PCIConfig.empty() && (Name.starts_with("pci_read_config_") ||
                             Name.starts_with("pci_write_config_") ||
                             Name.starts_with("pci_bus_read_config_") ||
                             Name.starts_with("pci_bus_write_config_") ||
                             PCIConfigTransaction::isLookup(Name));
  const bool RegisterAccess = !Regmap.empty() && Name.starts_with("regmap_");
  const bool I2CAccess =
      !I2C.empty() && (Name == "i2c_transfer" || Name == "__i2c_transfer" ||
                       Name == "i2c_transfer_buffer_flags");
  const bool SMBusAccess = !SMBus.empty() && Name.starts_with("i2c_smbus_");
  const bool Number =
      Name.starts_with("kstrto") || Name == "_kstrtoul" || Name == "_kstrtol" ||
      Name == "memparse" || Name.starts_with("simple_strto") ||
      llvm::StringSwitch<bool>(Name)
          .Cases({"match_token", "match_strdup", "match_strlcpy", "match_int",
                  "match_octal", "match_hex", "match_uint", "match_u64"},
                 true)
          .Default(false);

  constexpr llvm::StringLiteral DebugFSPrefix = "debugfs_create_";
  const bool DebugFSValue =
      Name.starts_with(DebugFSPrefix) &&
      llvm::StringSwitch<bool>(Name.drop_front(DebugFSPrefix.size()))
          .Cases({"u8", "u16", "u32", "u64", "x8", "x16", "x32", "x64"}, true)
          .Cases({"size_t", "atomic_t", "str", "regset32", "u32_array", "bool",
                  "ulong", "file_size"},
                 true)
          .Default(false);
  const bool BitmapCall = bitmapHelper(Name);
  const bool BitmapHeap = KernelHeap::bitmapHelper(Name);
  const bool RWSem =
      llvm::StringSwitch<bool>(Name)
          .Cases({"down_read", "down_write", "down_read_trylock",
                  "down_write_trylock", "down_read_killable",
                  "down_read_interruptible", "down_write_killable", "up_read",
                  "up_write", "downgrade_write"},
                 true)
          .Default(false);

  const auto Virtual = KernelHeap::vmallocHelper(Name);
  const bool Ordered = Name == "kmalloc_order" || Name == "kmalloc_order_trace";
  const bool LargeNode =
      Name == "kmalloc_large_node" || Name == "__kmalloc_large_node_noprof";
  const bool Large = Ordered || LargeNode || Name == "kmalloc_large" ||
                     Name == "__kmalloc_large_noprof";
  const bool Spin = Name.starts_with("_raw_spin_") || isRWSpin(Name);
  const bool Completion = Name == "complete" || Name == "complete_all" ||
                          Name == "try_wait_for_completion" ||
                          Name == "completion_done" || isCompletionWait(Name);
  const bool SeqText = Name == "seq_printf" || Name == "seq_puts" ||
                       Name == "__seq_puts" || Name == "seq_putc";
  const bool DeviceIRQ =
      Name == "__dev_kfree_skb_irq" || Name == "dev_kfree_skb_irq_reason";
  const bool ReleasePacket = DeviceIRQ || isDevicePacketFreeAny(Name) ||
                             Name == "consume_skb" || Name == "kfree_skb" ||
                             Name == "kfree_skb_reason" ||
                             Name == "sk_skb_reason_drop";
  const bool Packet =
      ReleasePacket ||
      llvm::StringSwitch<bool>(Name)
          .Cases({"skb_put", "skb_push", "skb_pull", "skb_trim",
                  "skb_copy_bits", "__alloc_skb", "__netdev_alloc_skb"},
                 true)
          .Cases({"nla_put", "nla_put_64bit", "nla_put_nohdr", "nla_reserve",
                  "nla_reserve_64bit", "nla_reserve_nohdr"},
                 true)
          .Default(false);
  const bool Purge =
      Name == "skb_queue_purge" || Name == "skb_queue_purge_reason";
  const bool Enqueue = Name == "skb_queue_head" || Name == "skb_queue_tail";
  const bool Dequeue = Name == "skb_dequeue" || Name == "skb_dequeue_tail";
  const bool Queue =
      Name == "__init_waitqueue_head" || Name == "__init_swait_queue_head" ||
      Name == "__wake_up" || Name == "__wake_up_sync" ||
      Name == "__wake_up_sync_key" || Name == "add_wait_queue" ||
      Name == "add_wait_queue_exclusive" || Name == "add_wait_queue_priority" ||
      Name == "add_wait_queue_priority_exclusive" ||
      Name == "remove_wait_queue" || Name == "init_wait_entry" ||
      Name == "prepare_to_wait_event" || Name == "finish_wait" ||
      (Name == "schedule" && WaitEvent);
  if (I386 && !DebugFSValue && !Number && !BitmapCall && !BitmapHeap &&
      !Large && !USB && !RWSem && !Spin && !Completion && !Queue && !Packet &&
      !Enqueue && !Dequeue && !Purge && !SeqText &&
      !KernelURBs::handles(Name) && Name != "seq_write" &&
      Name != "skb_unlink" && !PropertyAccess && !RegulatorAccess &&
      !SupplyAccess && !RuntimePMAccess && !ResetAccess && !ClockAccess &&
      !GPIOAccess && !CarrierAccess && !DeviceRefAccess && !DMABufferAccess &&
      !DMAMaskAccess && !PCIRegionAccess && !PCIDeviceAccess &&
      !PCIConfigAccess && !RegisterAccess && !I2CAccess && !SMBusAccess &&
      BufferOp == KernelUserBuffer::Operation::None &&
      !llvm::StringSwitch<bool>(Name)
           .Cases({"memcpy",     "memmove",  "memset",          "__memcpy",
                   "__memmove",  "__memset", "strlen",          "strnlen",
                   "strcpy",     "strncpy",  "strscpy",         "sized_strscpy",
                   "strlcpy",    "strlcat",  "strnchr",         "strchr",
                   "memcmp",     "strcmp",   "strncmp",         "memchr",
                   "memchr_inv", "strrchr",  "check_signature", "bcmp"},
                  true)
           .Cases({"nla_memcpy", "nla_strscpy", "nla_strlcpy"}, true)
           .Cases({"rcu_barrier", "mmu_notifier_synchronize",
                   "vga_switcheroo_unregister_handler"},
                  true)
           .Cases({"_printk", "printk", "snprintf", "scnprintf", "sprintf",
                   "sscanf", "__request_module", "__symbol_get", "___drm_dbg",
                   "__drm_dev_dbg", "dev_printk_emit", "kasprintf",
                   "devm_kasprintf"},
                  true)
           .Cases(
               {"devm_kmalloc", "devm_kfree", "devm_kmemdup", "devm_kstrdup"},
               true)
           .Cases({"kvmemdup", "kvfree", "kvfree_sensitive"}, true)
           .Cases({"__kmalloc", "__kmalloc_noprof", "kmem_cache_alloc_trace",
                   "kmalloc_trace", "__kmalloc_cache_noprof",
                   "kmem_cache_alloc", "kfree", "kfree_sensitive", "kmemdup",
                   "kmemdup_noprof", "kmemdup_nul", "kstrdup", "kstrndup"},
                  true)
           .Cases({"__list_add_valid", "__list_del_entry_valid",
                   "__list_add_valid_or_report",
                   "__list_del_entry_valid_or_report"},
                  true)
           .Cases({"get_random_u8", "get_random_u16", "get_random_u32",
                   "get_random_u64", "get_random_bytes"},
                  true)
           .Cases({"__local_bh_enable_ip", "__local_bh_disable_ip"}, true)
           .Case("einj_cxl_is_initialized", true)
           .Cases({"acpi_get_table", "acpi_get_table_header",
                   "acpi_get_table_by_index", "acpi_put_table",
                   "acpi_resources_are_enforced",
                   "acpi_check_resource_conflict",
                   "acpi_video_get_backlight_type",
                   "__acpi_video_get_backlight_type", "cxl_bus_drain"},
                  true)
           .Cases({"wmi_has_guid", "acpi_dev_present",
                   "acpi_dev_get_first_match_dev",
                   "acpi_dev_get_next_match_dev"},
                  true)
           .Cases({"__mutex_init", "mutex_init_generic", "mutex_lock",
                   "mutex_unlock", "mutex_trylock", "mutex_is_locked",
                   "mutex_lock_interruptible", "mutex_lock_killable"},
                  true)
           .Cases({"__init_rwsem", "x86_match_cpu", "si_meminfo",
                   "acpi_walk_namespace", "kmem_cache_create",
                   "__kmem_cache_create", "kmem_cache_destroy",
                   "kmem_cache_alloc_noprof", "kmem_cache_free"},
                  true)
           .Cases({"__cond_resched",
                   "__SCT__might_resched",
                   "__SCT__cond_resched",
                   "usb_disabled",
                   "hv_is_hyperv_initialized",
                   "drm_firmware_drivers_only",
                   "video_firmware_drivers_only",
                   "pci_get_device",
                   "pci_get_class",
                   "pci_get_base_class",
                   "pci_get_subsys",
                   "pci_get_domain_bus_and_slot",
                   "pci_dev_get",
                   "pci_dev_put",
                   "release_firmware",
                   "sysfs_remove_link",
                   "security_locked_down",
                   "add_taint",
                   "test_taint",
                   "get_taint",
                   "ida_alloc_range",
                   "ida_free",
                   "ida_destroy",
                   "xa_destroy",
                   "idr_destroy",
                   "xa_find",
                   "xa_find_after"},
                  true)
           .Cases({"debugfs_initialized", "debugfs_lookup",
                   "debugfs_lookup_and_remove", "debugfs_remove",
                   "debugfs_create_dir", "debugfs_create_file",
                   "debugfs_create_file_full", "debugfs_create_file_short",
                   "debugfs_create_file_unsafe", "debugfs_create_blob"},
                  true)
           .Default(false) &&
      !TimeHelper && !Delay && !DeviceLog && !Probe && Virtual.empty() &&
      !KernelHeap::nodeHelper(Name) && !KernelHeap::resizeHelper(Name) &&
      Name != "dev_driver_string" && !KernelDMI::handles(Name) &&
      !KernelFirmware::isRequest(Name) && !KernelIOMappings::handles(Name) &&
      !KernelTimers::handles(Name) && !KernelDeferredWork::handles(Name) &&
      !KernelDrivers::supportsI386Helper(Name))
    return failure("unsupported i386 kernel helper: " + Name);
  auto Return = [&](llvm::Expected<uint64_t> Value) -> llvm::Error {
    if (!Value)
      return Value.takeError();
    return CPU.writeRegister(Info.Result, {*Value & Info.wordMax(), 0});
  };
  if (DriverPolicy) {
    // No callback submission, VGA client or switch handler is modeled.
    // Each observation is independent. Only a declared empty subsystem
    // permits the corresponding void teardown call to complete.
    if ((DriverPolicy->NoRCUCallbacks && Name == "rcu_barrier") ||
        (DriverPolicy->NoMMUNotifierCallbacks &&
         Name == "mmu_notifier_synchronize") ||
        (DriverPolicy->NoVGASwitcheroo &&
         Name == "vga_switcheroo_unregister_handler"))
      return llvm::Error::success();
    // kernel/sched/core.c selects __cond_resched or RET0 for these
    // PREEMPT_DYNAMIC calls. With no reschedule pending both return 0.
    if (DriverPolicy->NoReschedule &&
        (Name == "__cond_resched" ||
         ((I386 || Info.Architecture == GuestArchitecture::X64) &&
          (Name == "__SCT__might_resched" || Name == "__SCT__cond_resched"))))
      return Return(0);
    if (Name == "hv_is_hyperv_initialized" && DriverPolicy->HyperVInitialized)
      return Return(*DriverPolicy->HyperVInitialized);
    // ENFORCE_RESOURCES_NO returns before dereferencing the resource.
    // A false strictness query alone could also mean lax enforcement.
    if (DriverPolicy->ACPIResourceChecksOff &&
        (Name == "acpi_check_resource_conflict" ||
         Name == "acpi_resources_are_enforced"))
      return Return(0);
    if (Name == "acpi_resources_are_enforced" &&
        DriverPolicy->ACPIResourcesEnforced)
      return Return(*DriverPolicy->ACPIResourcesEnforced);
    if (Name == "usb_disabled" && DriverPolicy->USBDisabled)
      return Return(*DriverPolicy->USBDisabled);
    // Newer DRM wrappers inline the query and call the video helper.
    if ((Name == "drm_firmware_drivers_only" ||
         Name == "video_firmware_drivers_only") &&
        DriverPolicy->FirmwareDriversOnly)
      return Return(*DriverPolicy->FirmwareDriversOnly);
  }
  if (Name == "seq_write")
    return Return(appendSeqFile(*this, CPU, ABI, Name));
  // These helpers return void. In particular, do not publish a byte count.
  if (SeqText)
    return appendSeqFile(*this, CPU, ABI, Name).takeError();
  if (DeviceLog || Name == "___drm_dbg" || Name == "__drm_dev_dbg")
    return print(CPU, ABI, Name).takeError();
  if (Name == "sscanf")
    return Return(scanKernelInput(*this, CPU, ABI));
  if (Probe || Name == "dev_printk_emit" ||
      (Name == "__request_module" && !ModuleRequests.empty()) ||
      Name == "_printk" || Name == "printk" || Name == "snprintf" ||
      Name == "scnprintf" || Name == "sprintf" || Name == "kasprintf" ||
      Name == "devm_kasprintf" || Name == "sysfs_emit" ||
      Name == "sysfs_emit_at")
    return Return(print(CPU, ABI, Name));
  uint64_t Args[3];
  for (unsigned I = 0; I != 3; ++I) {
    auto V = CPU.readRegister(Info.Arguments[I]);
    if (!V)
      return V.takeError();
    Args[I] = (*V)[0];
  }
  if (Name == "dev_driver_string") {
    if (!DeviceNames)
      return failure("dev_driver_string requires device_name_layout");
    const auto Device = Args[0];
    if (!Device || Device % Info.WordSize)
      return failure("invalid dev_driver_string device");
    // Only observe fields Linux actually uses. In particular, a present
    // driver wins even if its name pointer is null.
    for (auto Offset :
         {DeviceNames->Driver, DeviceNames->Bus, DeviceNames->Class}) {
      if (Device > Info.wordMax() - Offset)
        return failure("dev_driver_string field overflows the guest address");
      auto Owner = readKernelPointer(CPU, Device + Offset, Transferred, Name);
      if (!Owner)
        return Owner.takeError();
      if (!*Owner)
        continue;
      if (*Owner % Info.WordSize)
        return failure("unaligned dev_driver_string owner");
      return Return(readKernelPointer(CPU, *Owner, Transferred, Name));
    }
    return Return(DeviceNameLayout::Empty);
  }
  if (DriverPolicy && DriverPolicy->BottomHalves &&
      (Name == "__local_bh_enable_ip" || Name == "__local_bh_disable_ip"))
    return DriverPolicy->BottomHalves->update(
        *this, CPU, Name == "__local_bh_enable_ip", uint32_t(Args[1]));

  if (KernelURBs::handles(Name))
    return URBs.enter(*this, CPU, ABI, Name, Args[0], uint32_t(Args[1]));
  if (Name.consume_front("logic_"))
    return Ports.logic(CPU, ABI, Name, Args[0], Args[1]);
  if (KernelIOMappings::handles(Name))
    return IOMappings.enter(CPU, ABI, Name, Args);
  if (Name == "x86_match_cpu") {
    if (!X86CPU)
      return failure("x86_match_cpu requires x86_cpu");
    return Return(X86CPU->match(CPU, Args[0], Transferred));
  }
  if (MemoryPages && Name == "si_meminfo")
    return MemoryPages->write(CPU, Args[0], Transferred);
  if (Name == "add_taint" || Name == "test_taint" || Name == "get_taint") {
    if (!DriverPolicy || !DriverPolicy->Taint)
      return failure(Name + " requires driver_policy.taint");
    auto &T = *DriverPolicy->Taint;
    if (Name == "get_taint")
      return Return(T.Mask);
    unsigned Flag = uint32_t(Args[0]);
    if (Flag >= KernelDriverPolicy::TaintPolicy::Count)
      return failure("unsupported taint flag");
    uint32_t Bit = 1u << Flag;
    if (Name == "test_taint")
      return Return(bool(T.Mask & Bit));
    if (uint32_t(Args[1]) != 0)
      return failure("add_taint requires LOCKDEP_STILL_OK");
    T.Mask |= Bit;
    if (T.Mask & T.PanicMask) {
      T.Panicked = true;
      return failure("guest panic_on_taint triggered");
    }
    return Return(0);
  }

  if (Name == "security_locked_down") {
    // LOCKDOWN_DEV_MEM is reason 2. This records only the precondition
    // checked by a guest driver and provides no physical-memory access.
    if (uint32_t(Args[0]) != 2 || !DriverPolicy ||
        !DriverPolicy->DeviceMemory.Status)
      return failure("security_locked_down requires an observed dev_mem check");
    auto &Check = DriverPolicy->DeviceMemory;
    ++Check.Checks;
    return Return(uint64_t(int64_t(*Check.Status)));
  }
  if (Name == "__symbol_get") {
    if (!DriverPolicy || DriverPolicy->MissingSymbols.empty())
      return failure("__symbol_get requires driver_policy.missing_symbols");
    auto Symbol = string(CPU, Args[0], 256);
    if (!Symbol)
      return Symbol.takeError();
    auto It = DriverPolicy->MissingSymbols.find(*Symbol);
    if (It == DriverPolicy->MissingSymbols.end())
      return failure("__symbol_get has no observation for this symbol");
    ++It->second;
    return Return(0);
  }

  if (Name == "sysfs_remove_link") {
    if (!DriverPolicy || DriverPolicy->SysfsLinks.empty())
      return failure("sysfs_remove_link requires driver_policy.sysfs_links");
    auto Link = string(CPU, Args[1], 256);
    if (!Link)
      return Link.takeError();
    for (auto &L : DriverPolicy->SysfsLinks)
      if (L.Address == Args[0] && L.Name == *Link) {
        ++L.Attempts;
        L.Present = false;
        return llvm::Error::success();
      }
    return failure("unknown sysfs link parent or name");
  }
  if (Name == "wmi_has_guid") {
    if (!DriverPolicy || !DriverPolicy->WMIGuids)
      return failure("wmi_has_guid requires driver_policy.wmi_guids");
    // guid_parse consumes the first 36 characters. Only valid canonical
    // forms can be present in this guest's case-insensitive inventory.
    auto ID = string(CPU, Args[0], 36);
    if (!ID)
      return ID.takeError();
    return Return(
        DriverPolicy->WMIGuids->contains(llvm::StringRef(*ID).lower()));
  }
  if (!Timers.empty() && KernelTimers::handles(Name) &&
      (!KernelDriverPolicy::deletesTimer(Name) || Timers.contains(Args[0])))
    return Return(
        Timers.call(*this, CPU, Name, Args[0], Args[1], uint32_t(Args[2])));
  if (DriverPolicy && !DriverPolicy->IdleTimers.empty() &&
      KernelDriverPolicy::deletesTimer(Name))
    return Return(DriverPolicy->deleteIdleTimer(CPU, Args[0], Transferred));
  if (Name == "acpi_video_get_backlight_type" ||
      Name == "__acpi_video_get_backlight_type") {
    if (!DriverPolicy || !DriverPolicy->ACPIBacklight)
      return failure(Name + " requires driver_policy.acpi_backlight");
    const auto &B = *DriverPolicy->ACPIBacklight;
    if (Name.starts_with("__")) {
      // A native=true call announces a new native backlight and changes
      // subsequent selections. Only queries of the observed state are valid.
      if (uint8_t(Args[0]))
        return failure("native backlight registration is unmodeled");
      if (Args[1]) {
        if (!B.AutoDetect)
          return failure("backlight query requires acpi_backlight.auto_detect");
        const uint8_t Flag = *B.AutoDetect;
        if (auto E = store(CPU, Args[1], llvm::ArrayRef<uint8_t>(&Flag, 1)))
          return E;
      }
    }
    return Return(B.Type);
  }
  if (DriverPolicy && DriverPolicy->NoACPITables) {
    if (Name == "acpi_put_table") {
      if (Args[0])
        return failure("non-null ACPI table with an empty table list");
      return llvm::Error::success();
    }
    const bool ByIndex = Name == "acpi_get_table_by_index";
    if (Name == "acpi_get_table" || Name == "acpi_get_table_header" ||
        ByIndex) {
      // ACPICA validates pointers before a lookup. With no tables it
      // never compares the signature. Only the pointer-returning APIs
      // clear the output, and an out-of-range index is a bad parameter.
      constexpr uint32_t NotFound = 5, BadParameter = 0x1001;
      const uint64_t Output = Args[ByIndex ? 1 : 2];
      if (!Output || (!ByIndex && !Args[0]))
        return Return(BadParameter);
      if (Name != "acpi_get_table_header") {
        const uint8_t Null[8]{};
        if (auto E =
                store(CPU, Output,
                      llvm::ArrayRef<uint8_t>(Null).take_front(Info.WordSize)))
          return E;
      }
      return Return(ByIndex ? BadParameter : NotFound);
    }
  }
  if (DriverPolicy && DriverPolicy->NoACPIDevices &&
      (Name == "acpi_dev_present" || Name == "acpi_dev_get_first_match_dev" ||
       Name == "acpi_dev_get_next_match_dev")) {
    const bool Next = Name == "acpi_dev_get_next_match_dev";
    if (Next && Args[0])
      return failure("non-null ACPI iterator with no ACPI devices");
    // drivers/acpi/utils.c copies the HID before walking the bus. Only
    // the device match callback would consult the UID or hardware revision.
    constexpr uint64_t ACPIIDLength = 16;
    auto HID = string(CPU, Args[Next ? 1 : 0], ACPIIDLength);
    if (!HID)
      return HID.takeError();
    return Return(0);
  }
  if (DriverPolicy && DriverPolicy->NoACPIDevices &&
      Name == "acpi_walk_namespace") {
    // Only a device walk rooted at ACPI_ROOT_OBJECT has a known result.
    // No namespace object matches. Neither callback nor the caller's
    // return slot is touched. ACPICA requires at least one callback.
    if (uint32_t(Args[0]) != 6 || Args[1] != Info.wordMax() ||
        !uint32_t(Args[2]))
      return failure(
          "expected an ACPI device walk from the root with positive depth");
    auto SP = CPU.readRegister(Info.StackPointer);
    if (!SP)
      return SP.takeError();
    bool Callback = false;
    for (unsigned I : {3u, 4u}) {
      auto Pointer = ABI.readArgument(CPU, (*SP)[0], I);
      if (!Pointer)
        return Pointer.takeError();
      if (!*Pointer)
        continue;
      auto Code = CPU.canAccess(*Pointer, 1, Execute);
      if (!Code)
        return Code.takeError();
      if (!*Code ||
          (CPU.architecture() == GuestArchitecture::AArch64 && *Pointer % 4))
        return failure("expected an executable ACPI walk callback");
      Callback = true;
    }
    if (!Callback)
      return failure("ACPI device walk requires a callback");
    return Return(0);
  }
  if (DriverPolicy && DriverPolicy->NoPCIDevices) {
    if (Name == "pci_get_domain_bus_and_slot")
      return Return(0);
    if (Name == "pci_dev_get" || Name == "pci_dev_put") {
      if (Args[0])
        return failure("non-null PCI reference with no PCI devices");
      // drivers/pci/pci-driver.c skips get_device and put_device on NULL.
      if (Name == "pci_dev_put")
        return llvm::Error::success();
      return Return(0);
    }
    const bool ByClass =
        Name == "pci_get_class" || Name == "pci_get_base_class";
    if (Name == "pci_get_device" || ByClass || Name == "pci_get_subsys") {
      // Each iterator drops its reference to 'from'. An empty inventory
      // cannot have supplied such a reference.
      uint64_t From = ByClass ? Args[1] : Args[2];
      if (Name == "pci_get_subsys") {
        auto SP = CPU.readRegister(Info.StackPointer);
        if (!SP)
          return SP.takeError();
        auto Arg = ABI.readArgument(CPU, (*SP)[0], 4);
        if (!Arg)
          return Arg.takeError();
        From = *Arg;
      }
      if (From)
        return failure("non-null PCI iterator with no PCI devices");
      return Return(0);
    }
  }
  const auto Width = llvm::StringSwitch<unsigned>(Name)
                         .Case("get_random_u8", 1)
                         .Case("get_random_u16", 2)
                         .Case("get_random_u32", 4)
                         .Case("get_random_u64", 8)
                         .Default(0);
  if (!RandomBytes.empty() && (Width || Name == "get_random_bytes")) {
    const uint64_t Count = Width ? Width : Args[1];
    if (Count > RandomBytes.size() - NextRandomByte)
      return failure("random_bytes_hex exhausted by " + Name);
    const auto Bytes = llvm::ArrayRef(RandomBytes).slice(NextRandomByte, Count);
    if (!Width) {
      if (auto E = store(CPU, Args[0], Bytes))
        return E;
    } else {
      uint64_t Value = 0;
      for (unsigned I = 0; I < Width; ++I)
        Value |= uint64_t(Bytes[I]) << (8 * I);
      // i386 returns a u64 in EDX:EAX. Return() writes the low word.
      if (I386 && Width == 8) {
        if (auto E = CPU.writeRegister(CPURegister::X86EDX, {Value >> 32, 0}))
          return E;
      }
      if (auto E = Return(Value))
        return E;
    }
    NextRandomByte += Count;
    return llvm::Error::success();
  }
  // With debugfs=off, start_creating() denies the operation before
  // looking up the name or inspecting the parent. File type admission
  // still precedes that check in __debugfs_create_file().
  if ((Name == "debugfs_remove" || Name == "class_destroy") &&
      (!Args[0] || Args[0] >= Info.wordMax() - 4094))
    return llvm::Error::success();
  if (DriverPolicy && DriverPolicy->DebugFSOff) {
    if (Name == "debugfs_initialized" || Name == "debugfs_lookup")
      return Return(0);
    if (Name == "debugfs_lookup_and_remove")
      return llvm::Error::success();
    if (Name == "debugfs_remove")
      return failure(
          "debugfs_remove cannot release a live entry with debugfs off");
    if (Name == "debugfs_create_dir")
      return Return(uint64_t(-1)); // ERR_PTR(-EPERM)
    // debugfs_create_blob masks its mode to regular-file permission bits.
    if (Name == "debugfs_create_blob")
      return Return(uint64_t(-1));
    if (DebugFSValue || Name == "debugfs_create_file" ||
        Name == "debugfs_create_file_full" ||
        Name == "debugfs_create_file_short" ||
        Name == "debugfs_create_file_unsafe") {
      const auto Type = Args[1] & 0170000;
      if (Type && Type != 0100000)
        return failure("debugfs file mode requires a regular file");
      if (DebugFSValue) {
        if ((Name == "debugfs_create_bool" || Name == "debugfs_create_ulong") &&
            DriverPolicy->DebugFSBoolULongDentry.value_or(false))
          return Return(uint64_t(-1));
        return llvm::Error::success();
      }
      return Return(uint64_t(-1));
    }
  }
  if (Name == "__list_add_valid" || Name == "__list_add_valid_or_report")
    return Return(
        validateList(CPU, Info, Transferred, true, Args[0], Args[1], Args[2]));
  if (Name == "__list_del_entry_valid" ||
      Name == "__list_del_entry_valid_or_report")
    return Return(validateList(CPU, Info, Transferred, false, Args[0], 0, 0));
  if (DMI && KernelDMI::handles(Name))
    return Return(DMI->call(*this, CPU, Name, Args[0], Args[1]));
  if (Name == "einj_cxl_is_initialized" && DriverPolicy &&
      DriverPolicy->CXLEinjOff)
    return Return(0);
  if (!DeferredWork.empty() && KernelDeferredWork::handles(Name))
    return Return(DeferredWork.call(*this, CPU, ABI, Name, Args));
  if (Name == "cxl_bus_drain") {
    if (!DriverPolicy || !DriverPolicy->CXLBusQueue)
      return failure("cxl_bus_drain requires driver_policy.cxl_bus_wq");
    // drivers/cxl/core/port.c drains the global bus workqueue. Preserve
    // the original import in the call counts and reuse the queue checks.
    Name = "drain_workqueue";
    Args[0] = *DriverPolicy->CXLBusQueue;
  }
  if (Name == "kmem_cache_destroy" && !Args[0])
    return llvm::Error::success();
  if (!Drivers.empty() || (DriverPolicy && !DriverPolicy->IdleQueues.empty() &&
                           KernelDrivers::waitsForQueue(Name))) {
    auto Handled = Drivers.handle(*this, CPU, ABI, Name, Args);
    if (!Handled)
      return Handled.takeError();
    if (*Handled)
      return llvm::Error::success();
  }
  // A module can release a still-null firmware pointer on its exit path
  // without ever having requested a firmware image.
  if (Name == "release_firmware")
    return Firmware.release(CPU, Args[0]);
  if (!Firmware.Requests.empty() && KernelFirmware::isRequest(Name))
    return Return(requestFirmware(CPU, ABI, Name, Args[0], Args[1], Args[2]));
  if (PropertyAccess)
    return Return(propertyCall(CPU, ABI, Name, Args[0], Args[1], Args[2]));
  if (Delay)
    return delayCall(CPU, Info, Name, Args[0], Args[1], Args[2]);
  if (Name == "__init_rwsem")
    return initRWSem(CPU, Info, Args[0]);
  if (RWSem)
    return rwsemCall(CPU, Info, Name, Args[0]);
  if (Name.starts_with("mutex_") || Name == "__mutex_init")
    return mutexCall(CPU, ABI, Name, Args[0]);
  if (ReleasePacket) {
    const bool Drop = Name == "sk_skb_reason_drop";
    if (Drop && Args[0])
      return failure("sk_skb_reason_drop requires a null socket");
    const uint64_t Address = Drop ? Args[1] : Args[0];
    if (!Address)
      return llvm::Error::success();
    if (!SKBAllocator)
      return failure(Name + " requires skb_allocator");
    std::optional<uint32_t> DeferredReason;
    if (DeviceIRQ) {
      DeferredReason = uint32_t(Args[1]);
    } else if (isDevicePacketFreeAny(Name)) {
      // Single process-context caller. The import prologue puts DAIF or
      // EFLAGS in Args[2]. DAIF.I masks IRQs, while IF enables them.
      const bool Masked = Info.Architecture == GuestArchitecture::AArch64
                              ? (Args[2] & 0x80) != 0
                              : (Args[2] & 0x200) == 0;
      if (Masked)
        DeferredReason = uint32_t(Args[1]);
    }
    return SKBAllocator->release(*this, CPU, Address, DeferredReason);
  }
  if (Packet) {
    auto Result = socketBufferCall(CPU, ABI, Name, Args);
    if (Name == "skb_trim")
      return Result.takeError();
    return Return(std::move(Result));
  }
  if (Enqueue || Purge)
    return socketQueueCall(CPU, Name, Args[0], Args[1]).takeError();
  if (Name == "skb_unlink")
    return socketQueueCall(CPU, Name, Args[1], Args[0]).takeError();
  if (Dequeue)
    return Return(socketQueueCall(CPU, Name, Args[0], 0));
  if (Completion) {
    auto &P = Firmware.Pending;
    if (P && !P->ready() && P->Completion == Args[0] &&
        isCompletionWait(Name)) {
      if (auto E = Firmware.publish(CPU, Firmware.Requests[P->Index]))
        return E;
      // Preserve the wait arguments across a two-argument guest callback.
      P->Wait = Name.str();
      P->Timeout = Args[1];
      return llvm::Error::success();
    }
    return completionCall(CPU, ABI, Name, Args[0], Args[1]);
  }
  if (Queue) {
    auto Result = waitQueueCall(CPU, Name, Args[0], Args[1], uint32_t(Args[2]));
    if (Name == "prepare_to_wait_event" ||
        Name == "add_wait_queue_priority_exclusive" ||
        (Name == "__wake_up" && WaitQueue && WaitQueue->WakeReturnsCount))
      return Return(std::move(Result));
    return Result.takeError();
  }
  if (Spin)
    return spinCall(CPU, ABI, Name, Args[0]);
  if (Name == "ida_alloc_range" || Name == "ida_free" ||
      Name == "ida_destroy" || Name == "xa_destroy" || Name == "idr_destroy") {
    auto Result =
        arrayCall(CPU, Args[0], Name, uint32_t(Args[1]), uint32_t(Args[2]));
    if (Name == "ida_alloc_range")
      return Return(std::move(Result));
    return Result.takeError();
  }
  if (Name == "xa_find" || Name == "xa_find_after") {
    auto SP = CPU.readRegister(Info.StackPointer);
    if (!SP)
      return SP.takeError();
    auto Filter = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Filter)
      return Filter.takeError();
    // xa_mark_t is a 32-bit argument. Accept the public three marks
    // and XA_PRESENT. The head must be null even for a restricted range.
    const uint32_t Mark = static_cast<uint32_t>(*Filter);
    if (Mark > 2 && Mark != 8)
      return failure("kernel XArray search requires mark 0..2 or XA_PRESENT");
    if (auto E = arrayCall(CPU, Args[0], Name).takeError())
      return E;
    if (!Args[1] || Args[1] % Info.WordSize ||
        Args[1] > Info.wordMax() - (Info.WordSize - 1))
      return failure("kernel XArray search requires a valid aligned index");
    // Both searches read *indexp but only replace it on a hit.
    auto Index = readKernelPointer(CPU, Args[1], Transferred, "XArray index");
    if (!Index)
      return Index.takeError();
    return Return(0);
  }
  if (BufferOp != KernelUserBuffer::Operation::None)
    return Return(bufferCall(CPU, ABI, BufferOp, Args));
  if (SupplyAccess)
    return supplyCall(CPU, ABI, Name, Args);
  if (RegulatorAccess)
    return regulatorCall(CPU, ABI, Name, Args);
  if (RuntimePMAccess)
    return runtimePMCall(CPU, ABI, Name, Args);
  if (ResetAccess)
    return resetCall(CPU, ABI, Name, Args);
  if (ClockAccess)
    return clockCall(CPU, ABI, Name, Args);
  if (CarrierAccess)
    return Return(carrierCall(CPU, Name, Args[0]));
  if (DeviceRefAccess)
    return Return(deviceRefCall(CPU, Name == "get_device", Args[0]));
  if (DMABufferAccess)
    return Return(dmaBufferCall(CPU, ABI, Name, Args));
  if (DMAMaskAccess)
    return Return(dmaMaskCall(CPU, Name, Args));
  if (PCIRegionAccess)
    return PCIRegions.enter(CPU, ABI, Name, Args);
  if (PCIDeviceAccess)
    return pciDeviceCall(CPU, ABI, Name, Args[0]);
  if (PCIConfigAccess)
    return Return(pciConfigCall(CPU, ABI, Name, Args));
  if (GPIOAccess)
    return gpioCall(CPU, ABI, Name, Args);
  if (RegisterAccess)
    return Return(regmapCall(CPU, ABI, Name, Args[0], Args[1], Args[2]));
  if (USB && !USBControl.empty())
    return Return(usbControlCall(CPU, ABI, Name, Args));
  if (I2CAccess)
    return Return(i2cCall(CPU, ABI, Name, Args));
  if (SMBusAccess)
    return Return(smbusCall(CPU, ABI, Name, Args[0], Args[1], Args[2]));
  if (TimeHelper)
    return timeCall(CPU, ABI, Name, Args);
  if (!Virtual.empty()) {
    if (Virtual == "vfree")
      return Heap.release(CPU, Args[0], 0, Transferred, {},
                          KernelHeap::Allocator::Virtual);
    if (!Heap.VmallocSize)
      return failure(Name + " requires heap.vmalloc_size");
    if (Virtual == "is_vmalloc_addr")
      return Return(Heap.isVmallocAddress(Args[0]));
    return Return(Heap.allocateVirtual(CPU, Virtual, Args, Transferred));
  }
  if (Large) {
    if (!KernelPageSize)
      return failure(Name + " requires kernel_page_size");
    if (!Args[0])
      return failure(Name + " requires a positive allocation size");
    // Linux get_order(size) counts the bits of (size-1) in page units.
    // Avoid shifting by an unchecked order or rounding SIZE_MAX upwards.
    if (Ordered &&
        uint32_t(Args[2]) != std::bit_width((Args[0] - 1) / *KernelPageSize))
      return failure("kernel allocation order does not match size");
    // The allocator already rounds a request to the next power of two.
    // A large allocation must occupy at least one entire guest page.
    if (LargeNode)
      return Return(Heap.allocateNode(CPU, ABI, Name, Args, Transferred,
                                      *KernelPageSize));
    return Return(Heap.allocate(CPU, Args[0], Args[1], Transferred, {},
                                KernelHeap::Allocator::Guest, *KernelPageSize));
  }
  if (BitmapHeap) {
    if (Name == "bitmap_free")
      return Heap.release(CPU, Args[0], 0, Transferred);
    return Return(Heap.allocateBitmap(CPU, Name, Args, Transferred));
  }
  if (KernelHeap::resizeHelper(Name))
    return Return(Heap.resize(CPU, ABI, Name, Args, Transferred));
  if (KernelHeap::nodeHelper(Name))
    return Return(Heap.allocateNode(CPU, ABI, Name, Args, Transferred));
  if (Name == "__kmalloc" || Name == "__kmalloc_noprof")
    return Return(Heap.allocate(CPU, Args[0], Args[1], Transferred));
  if (Name == "devm_kmalloc")
    return Return(Heap.allocate(CPU, Args[1], Args[2], Transferred, Args[0]));
  if (Name == "kmem_cache_alloc_trace" || Name == "kmalloc_trace" ||
      Name == "__kmalloc_cache_noprof" || Name == "kmem_cache_alloc") {
    std::optional<uint64_t> Size;
    if (Name != "kmem_cache_alloc")
      Size = Args[2];
    return Return(
        Heap.allocateFromCache(CPU, Args[0], Args[1], Size, Transferred));
  }
  if (Name == "kfree")
    return Heap.release(CPU, Args[0], 0, Transferred);
  if (Name == "kfree_sensitive")
    return Heap.release(CPU, Args[0], std::nullopt, Transferred);
  if (Name == "kvfree" || Name == "kvfree_sensitive")
    return Heap.release(
        CPU, Args[0], Name == "kvfree" ? 0 : Args[1], Transferred, {},
        Heap.isVmallocAddress(Args[0]) ? KernelHeap::Allocator::Virtual
                                       : KernelHeap::Allocator::Guest);
  if (Name == "devm_kfree")
    return Heap.release(CPU, Args[1], 0, Transferred, Args[0]);
  if (BitmapCall) {
    auto Result = bitmapCall(CPU, ABI, Name, Args[0], Args[1], Args[2]);
    if (Name == "__bitmap_set" || Name == "__bitmap_clear" ||
        Name == "__bitmap_or" || Name == "__bitmap_xor" ||
        Name == "__bitmap_complement" || Name == "__bitmap_replace")
      return Result.takeError();
    return Return(std::move(Result));
  }
  if (Number)
    return Return(numberCall(CPU, ABI, Name, Args[0], Args[1], Args[2]));
  // Keep the exported spelling in the report, including the architecture
  // aliases used by instrumented builds.
  if (Name == "__memcpy" || Name == "__memmove" || Name == "__memset")
    Name = Name.drop_front(2);
  const bool Managed = Name == "devm_kmemdup";
  const bool AppendNUL = Name == "kmemdup_nul";
  const bool Duplicate = Managed || AppendNUL || Name == "kmemdup" ||
                         Name == "kmemdup_noprof" || Name == "kvmemdup";
  if (Name != "memcpy" && Name != "memmove" && Name != "memset" && !Duplicate)
    return Return(stringCall(CPU, Name, Args[0], Args[1], Args[2]));
  auto [Dest, Source, Size] = Args;
  std::optional<uint64_t> Device;
  if (Duplicate) {
    uint32_t Flags = Args[2];
    if (Managed) {
      // devm_kmemdup has four fixed arguments. Its flags are on the
      // stack with i386 regparm(3) and in a register on LP64.
      auto SP = CPU.readRegister(Info.StackPointer);
      if (!SP)
        return SP.takeError();
      auto V = ABI.readArgument(CPU, (*SP)[0], 3);
      if (!V)
        return V.takeError();
      Flags = *V;
      Device = Args[0];
    } else {
      Source = Args[0];
      Size = Args[1];
    }
    if (AppendNUL && !Source)
      return Return(0);
    if (AppendNUL && Size == Info.wordMax())
      return failure("kernel kmemdup_nul size overflow");
    const uint64_t KVArgs[] = {Size, Flags, UINT32_MAX};
    auto Address =
        Name == "kvmemdup"
            ? Heap.allocateNode(CPU, ABI, "kvmalloc_node", KVArgs, Transferred)
            : Heap.allocate(CPU, Size + AppendNUL, Flags, Transferred, Device);
    if (!Address || !*Address)
      return Return(std::move(Address));
    Dest = *Address;
  }
  if (!Size && !AppendNUL)
    return CPU.writeRegister(Info.Result, {Dest, 0});
  auto Copy = [&]() -> llvm::Error {
    if (Size + AppendNUL >
        limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    if (Name == "memcpy" &&
        (Dest < Source ? Source - Dest : Dest - Source) < Size)
      return failure("overlapping memcpy arguments");
    std::vector<uint8_t> Bytes(Size + AppendNUL, uint8_t(Source));
    if (Name != "memset" && Size) {
      auto Readable = CPU.canAccess(Source, Size, Read);
      if (!Readable)
        return Readable.takeError();
      if (!*Readable)
        return failure("kernel helper source is not readable");
      if (auto E =
              CPU.read(Source, llvm::MutableArrayRef(Bytes).take_front(Size)))
        return E;
    }
    if (AppendNUL)
      Bytes.back() = 0;
    return store(CPU, Dest, Bytes);
  };
  if (auto E = Copy()) {
    if (!Duplicate)
      return E;
    // A rejected source or exhausted transfer budget must not strand
    // the speculative copy in either arena.
    const auto Owner = Heap.isVmallocAddress(Dest)
                           ? KernelHeap::Allocator::Virtual
                           : KernelHeap::Allocator::Guest;
    return llvm::joinErrors(
        std::move(E), Heap.release(CPU, Dest, 0, Transferred, Device, Owner));
  }
  return CPU.writeRegister(Info.Result, {Dest, 0});
}
} // namespace neverd::emulation::linux_supervisor
