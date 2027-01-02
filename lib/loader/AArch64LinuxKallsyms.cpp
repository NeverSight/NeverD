//===- AArch64LinuxKallsyms.cpp - Embedded arm64 kernel symbols ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads the embedded symbol and token tables in a flat arm64 Linux Image.
///
//===----------------------------------------------------------------------===//

#include "AArch64LinuxKallsyms.h"

#include "AArch64LinuxEL1Vectors.h"
#include "LinuxKallsyms.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LinuxKernelNoReturn.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <utility>

namespace neverd::linux_arm64 {

// Check a contiguous table in-place. Do not inflate the image into a set
// of hundreds of thousands of pointer slots. Only the canonical forward
// stream is evidence: a bitmap without an anchor or a repeated slot is not.
static bool packedPointers(const BinaryImage &Image,
                           const AArch64LinuxKernelMetadata &Kernel, va_t First,
                           va_t End) {
  va_t Begin = 0, Limit = 0;
  for (const auto &[At, Label] : Kernel.LinkerAddresses) {
    if (Label.Name == "__pi_relr_start" || Label.Name == "__relr_start")
      Begin = At;
    if (Label.Name == "__pi_relr_end" || Label.Name == "__relr_end")
      Limit = At;
  }
  if (!Begin || Limit <= Begin || (Begin | Limit) % 8 ||
      Image.hasBytePatchIn(Begin, Limit - Begin))
    return false;
  const uint8_t *Data = Image.readVA(Begin, Limit - Begin);
  if (!Data)
    return false;
  va_t Cursor = 0;
  for (size_t I = 0; I < Limit - Begin; I += 8) {
    const uint64_t Word = readLE<uint64_t>(Data + I);
    const bool Bitmap = Word & 1;
    if (!Bitmap) {
      if (Word < Cursor || Word % 8)
        return false;
      Cursor = Word;
    }
    const unsigned Count = Bitmap ? 63 : 1;
    if (!Cursor || Cursor > InvalidVA - Count * 8)
      return false;
    const va_t Next = Cursor + Count * 8;
    if (First < End && First >= Cursor && First < Next) {
      const unsigned Skip = (First - Cursor) / 8;
      const unsigned Need = (std::min(End, Next) - First) / 8;
      const uint64_t Mask = ((uint64_t{1} << Need) - 1) << (Skip + 1);
      if (Bitmap && (Word & Mask) != Mask)
        return false;
      First += Need * 8;
    }
    Cursor = Next;
  }
  return First == End;
}

std::optional<va_t> pointerTableLinkBase(const BinaryImage &Image, va_t Table,
                                         uint64_t Bytes) {
  const auto *Kernel = Image.AArch64LinuxKernel.get();
  if (!Kernel || !Bytes || (Table | Bytes) % 8 || Table < Image.Base ||
      Bytes > constantDataBytes(*Kernel, Table) ||
      Image.hasBytePatchIn(Table, Bytes))
    return std::nullopt;
  if (Image.isELF()) {
    for (va_t Slot = Table; Slot < Table + Bytes; Slot += 8)
      if (!Image.DataPtrRelocSlots.count(Slot) ||
          Image.CodePtrRelocSlots.count(Slot))
        return std::nullopt;
    return Image.Base;
  }
  const va_t Base = Kernel->LinkedTextBase.value_or(0);
  if (!Base || Table + Bytes - Image.Base > InvalidVA - Base ||
      (Kernel->KallsymsRelativeBase &&
       Image.hasBytePatchIn(*Kernel->KallsymsRelativeBase, 8)))
    return std::nullopt;
  const va_t First = Base + (Table - Image.Base);
  if (!packedPointers(Image, *Kernel, First, First + Bytes))
    return std::nullopt;
  return Base;
}

std::optional<AArch64LinuxRoutineABI> cfiCallbackABI(llvm::StringRef Name) {
  using ABI = AArch64LinuxRoutineABI;
  // The CPU and task clock PMUs share the same callback types. Only add
  // reports a status; stop and del can leave hrtimer_cancel's int in W0.
  if (auto Method = Name; Method.consume_front("cpu_clock_event_") ||
                          Method.consume_front("task_clock_event_")) {
    if (const auto [Base, Hash] = Method.rsplit('.');
        !Base.empty() && Hash.size() == 32 &&
        llvm::all_of(Hash, llvm::isHexDigit))
      Method = Base;
    return llvm::StringSwitch<std::optional<ABI>>(Method)
        .Case("add", ABI::PerfClockEventAdd)
        .Cases({"del", "start", "stop"}, ABI::PerfClockEvent)
        .Default(std::nullopt);
  }
  // Local callbacks can have a dot- or dollar-separated ThinLTO hash.
  // Reject partial hashes and derived names, including the slot itself.
  static constexpr std::pair<llvm::StringLiteral, ABI> Local[] = {
      {"call_break_hook", ABI::BreakHookDispatch},
      {"drm_self_refresh_helper_entry_work", ABI::WorkCallback},
      {"efi_call_rts", ABI::EFIRuntimeWork},
      {"get_boottime_timespec", ABI::BootTimeTimespec},
      {"partition_irq_get_irqchip_state", ABI::IRQChipGetState},
      {"partition_irq_set_irqchip_state", ABI::IRQChipSetState},
      {"partition_irq_set_type", ABI::IRQChipWord},
      {"read_wb_reg", ABI::DebugRegisterRead},
      {"tcp_tasklet_func", ABI::TCPTasklet},
      {"write_wb_reg", ABI::DebugRegisterWrite}};
  for (const auto &[Base, Kind] : Local) {
    llvm::StringRef Suffix = Name;
    if (!Suffix.consume_front(Base))
      continue;
    if (Suffix.empty() || (Suffix.size() == 33 &&
                           (Suffix.front() == '.' || Suffix.front() == '$') &&
                           llvm::all_of(Suffix.drop_front(), llvm::isHexDigit)))
      return Kind;
    return std::nullopt;
  }
  return llvm::StringSwitch<std::optional<ABI>>(Name)
      .Cases({"printk", "_printk"}, ABI::Printk)
      .Case("panic", ABI::Panic)
      .Case("sk_free", ABI::SocketFree)
      .Case("__free_pages", ABI::FreePageOrder)
      .Cases({"__rcu_read_lock", "__rcu_read_unlock", "bpf_rcu_read_lock",
              "bpf_rcu_read_unlock"},
             ABI::VoidFunction)
      .Cases({"__ubsan_handle_cfi_check_fail",
              "__ubsan_handle_cfi_check_fail_abort"},
             ABI::CFIFailureHandler)
      .Default(std::nullopt);
}

// The cache and page interfaces are defined in arch/arm64/include/asm,
// with the cache wrappers in arch/arm64/mm/flush.c. The version-specific
// context switch and alternatives contracts are admitted by the loader.
// The CRC entries and software fallbacks use linux/crc32.h.
std::optional<AArch64LinuxRoutineABI> routineABI(llvm::StringRef Name) {
  // The head.S relocation loop runs before a C stack exists. X23 is the
  // slide; RELR can also consume and update X24 across repeated calls.
  // Do not confer that private ABI on the later __pi_relocate_kernel C code.
  if (Name == "__relocate_kernel")
    return AArch64LinuxRoutineABI::MachineContinuation;
  if (Name == "__pi___parse_cmdline")
    return AArch64LinuxRoutineABI::PIParseCommandLine;
  // These network interfaces are external definitions, not PI aliases,
  // CFI slots or specialized LTO clones. A listener needs this build's
  // BTF as well: its hash table argument can disappear.
  using ABI = AArch64LinuxRoutineABI;
  // drivers/dma/dmaengine.c: this local void(void) observer can outlive
  // the inlined dma_device_put. Bind only its own spelling and signature,
  // never a clone, PI alias or the gap to the following kallsyms label.
  if (Name == "dma_channel_rebalance")
    return ABI::NullaryVoidHook;
  // arch/arm64/kernel/fpsimd.c: LTO can replace the bitmap argument
  // with a global. Only the probe's own body establishes that variant.
  if (Name == "sve_probe_vqs")
    return ABI::SVEProbeVQs;
  // arch/arm64/kernel/fpsimd.c: the boot initializer, not a PI alias or a
  // derived entry, takes and returns nothing. X0 can be the copy destination.
  if (Name == "sve_init_vq_map")
    return ABI::NullaryVoidHook;
  // Only the original helpers have these fixed input bounds. In
  // particular, do not apply them to a clone or a PI alias.
  if (Name == "current_alloc_flags")
    return ABI::CurrentAllocFlags;
  if (Name == "static_key_count")
    return ABI::StaticKeyCount;
  if (Name == "__page_frag_cache_refill")
    return ABI::PageFragCacheRefill;
  // arch/arm64/kvm/arch_timer.c updates the run structure in place.
  if (Name == "kvm_timer_update_run")
    return ABI::KVMVCPUOperation;
  // External interfaces from linux/audit.h and linux/timekeeping.h.
  // Keep PI copies, clones and the bool-returning auxiliary clock distinct.
  if (Name == "__audit_syscall_entry")
    return ABI::AuditSyscallEntry;
  if (Name == "__audit_uring_exit")
    return ABI::AuditSyscallExit;
  if (Name.starts_with("ktime_get_"))
    return llvm::StringSwitch<std::optional<ABI>>(Name)
        .Cases({"ktime_get_ts64", "ktime_get_raw_ts64", "ktime_get_real_ts64",
                "ktime_get_coarse_ts64", "ktime_get_coarse_real_ts64",
                "ktime_get_real_ts64_mg", "ktime_get_coarse_real_ts64_mg"},
               ABI::TimekeepingRead)
        .Case("ktime_get_clock_ts64", ABI::TimekeepingClockRead)
        .Default(std::nullopt);
  if (Name.starts_with("nf_tproxy_"))
    return llvm::StringSwitch<std::optional<ABI>>(Name)
        .Case("nf_tproxy_handle_time_wait4", ABI::TProxyTimeWait4)
        .Case("nf_tproxy_handle_time_wait6", ABI::TProxyTimeWait6)
        .Case("nf_tproxy_get_sock_v4", ABI::TProxyGetSock4)
        .Case("nf_tproxy_get_sock_v6", ABI::TProxyGetSock6)
        .Default(std::nullopt);
  if (Name == "__inet_lookup_listener")
    return ABI::InetLookupListener;
  if (Name == "inet6_lookup_listener")
    return ABI::Inet6LookupListener;
  if (Name == "__inet_lookup_established")
    return ABI::InetLookupEstablished;
  if (Name == "__inet6_lookup_established")
    return ABI::Inet6LookupEstablished;
  Name.consume_front("__pi_");
  // Local linkage can append a 32-digit hash. Only recognize the exact
  // suffix so derived symbols such as CFI jump entries keep their own ABI.
  Name = unhashedName(Name, '$');
  if (auto Callback = cfiCallbackABI(Name))
    return Callback;
  // The separately linked hypervisor prefixes even the position-independent
  // aliases. Only the shared memory entry points keep the host ABI; do not
  // strip the nVHE namespace for arbitrary private helpers.
  if (auto Memory = Name; Memory.consume_front("__kvm_nvhe_")) {
    Memory.consume_front("__pi_");
    if (Memory == "clear_page")
      return ABI::ClearPage;
    if (Memory == "copy_page")
      return ABI::CopyPage;
    if (Memory == "__memset" || Memory == "memset")
      return ABI::MemorySet;
    if (Memory == "__memcpy" || Memory == "memcpy" || Memory == "__memmove" ||
        Memory == "memmove")
      return ABI::MemoryCopy;
  }
  // A local LTO definition can use a dot instead of a dollar separator.
  // Do not extend this rule to arbitrary clones or decorated jump slots.
  if (auto Fault = Name; Fault.consume_front("__kvm_nvhe_") ||
                         Fault.starts_with("kvm_hyp_handle_") ||
                         Fault.starts_with("fixup_guest_exit")) {
    Fault = unhashedName(Fault, '.');
    if (Fault == "fixup_guest_exit" || Fault == "kvm_hyp_handle_memory_fault" ||
        Fault == "kvm_hyp_handle_dabt_low")
      return ABI::KVMGuestFault;
    if (Fault == "host_stage2_unmap_dev_all")
      return ABI::IntFunction;
    if (Fault == "pkvm_iommu_host_dabt_handler")
      return ABI::KVMIOMMUHostDABT;
    if (Fault == "handle_host_mem_abort")
      return ABI::KVMHostAbort;
    if (Fault == "handle___kvm_vcpu_run")
      return ABI::KVMVCPUHandler;
  }
  // A private writer is only a candidate until its dispatch is checked.
  if (Name == "__gic_v3_set_lr" || Name == "__kvm_nvhe___gic_v3_set_lr")
    return ABI::KVMVGICv3SetLR;
  // kvm_hyp.h declares the same CPU-interface parameter in both builds.
  if (auto VGIC = Name; VGIC.consume_front("__kvm_nvhe___vgic_v3_") ||
                        VGIC.consume_front("__vgic_v3_")) {
    if (VGIC == "init_lrs")
      return ABI::VoidFunction;
    if (VGIC == "save_state" || VGIC == "restore_state" ||
        VGIC == "activate_traps" || VGIC == "deactivate_traps")
      return ABI::KVMVGICv3State;
  }
  // Only these hyp entries have the same contract in both
  // namespaces. Do not apply host ABI rules to arbitrary nVHE helpers.
  if (auto Hyp = Name;
      Hyp.consume_front("__kvm_nvhe_") &&
      (Hyp == "__kvm_vcpu_run" || Hyp == "__guest_enter" ||
       Hyp == "__guest_exit" || Hyp == "__guest_exit_panic" ||
       Hyp == "__debug_switch_to_guest" || Hyp == "__debug_switch_to_host" ||
       Hyp == "__fpsimd_save_state" || Hyp == "__fpsimd_restore_state" ||
       Hyp == "__sve_save_state" || Hyp == "__sve_restore_state"))
    Name = Hyp;
  // Clang also emits a dot-separated local name for the VHE worker.
  // A CFI jump slot is not the worker, even when its hash agrees.
  if (const auto [Base, Hash] = Name.rsplit('.');
      Base == "__kvm_vcpu_run_vhe" && Hash.size() == 32 &&
      llvm::all_of(Hash, llvm::isHexDigit))
    return ABI::KVMVCPURun;
  // Fixed-width KASAN callbacks take just the address. Only the N forms
  // take a byte count. Do not match the reporting hooks or arbitrary clones.
  if (auto Access = Name; Access.consume_front("__asan_load") ||
                          Access.consume_front("__asan_store")) {
    Access.consume_back("_noabort");
    if (Access == "N")
      return ABI::KASANRange;
    if (Access == "1" || Access == "2" || Access == "4" || Access == "8" ||
        Access == "16")
      return ABI::KASANAccess;
    return std::nullopt;
  }
  if (auto Fetch = Name; Fetch.consume_front("__ll_sc_atomic")) {
    const bool Wide = Fetch.consume_front("64");
    if (!Fetch.consume_front("_fetch_"))
      return std::nullopt;
    const auto [Op, Order] = Fetch.split('_');
    if ((Op == "add" || Op == "sub" || Op == "and" || Op == "andnot" ||
         Op == "or" || Op == "xor") &&
        (Fetch == Op || Order == "release" || Order == "acquire" ||
         Order == "relaxed"))
      return Wide ? ABI::AtomicFetch64 : ABI::AtomicFetch;
    return std::nullopt;
  }
  // ThinLTO adds a decimal module ID to promoted local definitions.
  // Do not bind arbitrary clones: their argument lists can differ.
  if (!Name.empty() && llvm::isDigit(Name.back())) {
    if (const auto [Base, Id] = Name.rsplit(".llvm.");
        (Base == "do_idle" || Base == "__schedule" ||
         Base == "flush_smp_call_function_queue" ||
         Base == "tick_nohz_irq_enter") &&
        !Id.empty() && llvm::all_of(Id, llvm::isDigit))
      Name = Base;
  }
  // Older Clang disambiguates identically named static trace helpers
  // with a decimal suffix when linking translation units.
  if (auto Id = Name; Id.consume_front("trace_cpu_idle_rcuidle.") &&
                      !Id.empty() && llvm::all_of(Id, llvm::isDigit))
    return ABI::TraceCPUIdle;
  if (auto Clone = Name; Clone.consume_front("cpu_idle_poll.isra.") &&
                         !Clone.empty() && llvm::all_of(Clone, llvm::isDigit))
    return ABI::CPUIdlePoll;
  // Nearly all embedded names miss. Index the fixed declarations once,
  // keeping the family and suffix rules above this exact lookup.
  static const llvm::StringMap<ABI> Fixed = {
      {"check_class_changing", ABI::CheckClassChanging},
      {"kill_fasync", ABI::KillFAsync},
      {"kill_fasync_rcu", ABI::KillFAsyncRCU},
      // file_operations::{unlocked,compat}_ioctl and their shared
      // dispatchers. Do not infer this prototype from an _ioctl suffix:
      // blkdev_ioctl on older kernels has a different four-argument ABI.
      {"__ext4_ioctl", ABI::FileIoctl},
      {"ext4_ioctl", ABI::FileIoctl},
      {"ext4_compat_ioctl", ABI::FileIoctl},
      {"vfs_ioctl", ABI::FileIoctl},
      {"compat_ptr_ioctl", ABI::FileIoctl},
      {"compat_blkdev_ioctl", ABI::FileIoctl},
      {"ppp_ioctl", ABI::FileIoctl},
      {"ppp_compat_ioctl", ABI::FileIoctl},
      {"sock_ioctl", ABI::FileIoctl},
      {"compat_sock_ioctl", ABI::FileIoctl},
      {"tty_ioctl", ABI::FileIoctl},
      {"tty_compat_ioctl", ABI::FileIoctl},
      {"crc32_le", ABI::CRC32},
      {"crc32_le_base", ABI::CRC32},
      {"crc32_be", ABI::CRC32},
      {"crc32_be_base", ABI::CRC32},
      {"__crc32c_le", ABI::CRC32},
      {"__crc32c_le_base", ABI::CRC32},
      {"__flush_dcache_area", ABI::AddressAndSize},
      {"__inval_dcache_area", ABI::AddressAndSize},
      {"sync_icache_aliases", ABI::AddressAndSize},
      {"__sync_icache_dcache", ABI::PageTableEntry},
      {"set_pte_at", ABI::PageTableInstall},
      {"set_pmd_at", ABI::PageTableInstall},
      {"set_pud_at", ABI::PageTableInstall},
      {"mte_sync_tags", ABI::PageTagSync},
      {"copy_to_user_page", ABI::CopyToUserPage},
      {"clear_page", ABI::ClearPage},
      // asm/mte.h: X0 advances through a page, it is not a return value.
      // These use allocation tags, not the ordinary page-copy body.
      {"mte_clear_page_tags", ABI::MTEPageClear},
      {"mte_zero_clear_page_tags", ABI::MTEPageClear},
      {"mte_copy_page_tags", ABI::MTEPageCopy},
      {"mte_save_page_tags", ABI::MTEPageStorage},
      {"mte_restore_page_tags", ABI::MTEPageStorage},
      {"__memcpy", ABI::MemoryCopy},
      {"__memmove", ABI::MemoryCopy},
      {"__memset", ABI::MemorySet},
      {"__arch_clear_user", ABI::ClearUser},
      {"__arch_copy_from_user", ABI::CopyUser},
      {"__arch_copy_to_user", ABI::CopyUser},
      {"__arch_copy_in_user", ABI::CopyUser},
      {"mte_copy_tags_from_user", ABI::CopyUser},
      {"mte_copy_tags_to_user", ABI::CopyUser},
      {"strncpy_from_user", ABI::CopyUserString},
      {"strncpy_from_user_nofault", ABI::CopyUserString},
      {"strnlen_user", ABI::UserStringLength},
      {"strnlen_user_nofault", ABI::UserStringLength},
      // The singular private helper can return a count on newer kernels.
      {"iomap_finish_ioends", ABI::IOMAPFinishIOEnds},
      {"drm_modeset_acquire_init", ABI::DRMModeSetInit},
      {"drm_gtf_mode_complex", ABI::DRMGTFModeComplex},
      {"drm_atomic_private_obj_init", ABI::DRMPrivateObjectInit},
      {"drm_modeset_drop_locks", ABI::DRMModeSetContext},
      {"drm_modeset_acquire_fini", ABI::DRMModeSetContext},
      {"__filemap_remove_folio", ABI::FilemapRemoveFolio},
      {"f2fs_handle_step_decompress", ABI::F2FSDecompressStep},
      {"find_virt_zone", ABI::FindVirtZone},
      {"sun6i_r_intc_shutdown", ABI::VoidFunction},
      {"gf128mul_4k_bbe", ABI::GF128TableMultiply},
      {"gf128mul_4k_lle", ABI::GF128TableMultiply},
      {"polyval_mul_non4k", ABI::PolyvalMultiply},
      {"ghash_do_update", ABI::GHashUpdate},
      {"fscrypt_get_test_dummy_key_identifier", ABI::DummyKeyIdentifier},
      {"copy_page", ABI::CopyPage},
      {"copy_highpage", ABI::CopyHighPage},
      {"copy_user_highpage", ABI::CopyUserHighPage},
      {"fpsimd_save_state", ABI::FPSIMDContext},
      {"fpsimd_load_state", ABI::FPSIMDContext},
      {"__fpsimd_save_state", ABI::FPSIMDContext},
      {"__fpsimd_restore_state", ABI::FPSIMDContext},
      {"__sve_save_state", ABI::SVEStatePair},
      {"__sve_restore_state", ABI::SVEStatePair},
      {"sve_load_from_fpsimd_state", ABI::SVELoadFromFPSIMD},
      {"sve_get_vl", ABI::UnsignedFunction},
      {"sme_get_vl", ABI::UnsignedFunction},
      {"sve_set_vq", ABI::SetVectorQuads},
      {"sme_set_vq", ABI::SetVectorQuads},
      {"sve_save_state", ABI::SVESaveFFR},
      {"sve_load_state", ABI::SVELoadFFR},
      {"sve_flush_live", ABI::SVEFlushFFR},
      {"sme_save_state", ABI::SMEStateZT},
      {"sme_load_state", ABI::SMEStateZT},
      {"cpu_switch_to", ABI::TaskContextSwitch},
      {"__cpu_suspend_enter", ABI::SuspendEnter},
      {"cpu_do_suspend", ABI::SuspendRegisters},
      {"cpu_do_resume", ABI::SuspendRegisters},
      {"ret_from_fork", ABI::TailBranchContinuation},
      {"__primary_switch", ABI::TailBranchContinuation},
      {"__primary_switched", ABI::TailBranchContinuation},
      {"__mmap_switched", ABI::TailBranchContinuation},
      {"secondary_entry", ABI::TailBranchContinuation},
      {"secondary_startup", ABI::TailBranchContinuation},
      {"cpu_resume", ABI::TailBranchContinuation},
      {"__efi_rt_asm_wrapper", ABI::EFIRuntimeWrapper},
      {"efi_reboot", ABI::EFIReboot},
      {"virt_efi_reset_system", ABI::EFIResetSystem},
      {"__efi_fpsimd_begin", ABI::NullaryVoidHook},
      {"__efi_fpsimd_end", ABI::NullaryVoidHook},
      {"efi_virtmap_load", ABI::NullaryVoidHook},
      {"efi_virtmap_unload", ABI::NullaryVoidHook},
      {"efi_call_virt_save_flags", ABI::EFISaveFlags},
      {"efi_call_virt_check_flags", ABI::EFICheckFlags},
      {"___ratelimit", ABI::RateLimit},
      {"cpuidle_reflect", ABI::CPUIdleReflect},
      {"do_sysinstr", ABI::SysInstrDispatch},
      {"irq_chip_set_type_parent", ABI::IRQChipWord},
      {"irq_chip_set_wake_parent", ABI::IRQChipWord},
      {"__irq_get_irqchip_state", ABI::IRQChipGetState},
      {"irq_chip_get_parent_state", ABI::IRQChipGetState},
      {"irq_chip_set_parent_state", ABI::IRQChipSetState},
      {"irq_get_irqchip_state", ABI::IRQGetState},
      {"irq_set_irqchip_state", ABI::IRQSetState},
      // kernel/time/timer.c: the hooks around the optional IRQ-work call
      // do not exchange values via X0. The mode and IRQ number use W0.
      {"update_process_times", ABI::TickUserMode},
      {"rcu_sched_clock_irq", ABI::TickUserMode},
      {"account_process_tick", ABI::AccountProcessTick},
      {"raise_softirq", ABI::RaiseSoftIRQ},
      {"__raise_softirq_irqoff", ABI::RaiseSoftIRQ},
      {"raise_ktimers_thread", ABI::RaiseSoftIRQ},
      {"tmigr_requires_handle_remote", ABI::TimerMigrationCheck},
      {"hrtimer_run_queues", ABI::NullaryVoidHook},
      {"run_local_timers", ABI::NullaryVoidHook},
      {"irq_work_tick", ABI::NullaryVoidHook},
      {"sched_tick", ABI::NullaryVoidHook},
      {"run_posix_cpu_timers", ABI::NullaryVoidHook},
      {"tick_irq_enter", ABI::NullaryVoidHook},
      {"irq_enter", ABI::NullaryVoidHook},
      {"tick_check_oneshot_broadcast_this_cpu", ABI::NullaryVoidHook},
      {"tick_nohz_irq_enter", ABI::NullaryVoidHook},
      {"syscore_resume", ABI::NullaryVoidHook},
      {"__delay", ABI::DelayCycles},
      {"pcpu_dump_alloc_info", ABI::PerCPUAllocationDump},
      {"__kvm_vcpu_run", ABI::KVMVCPURun},
      {"__kvm_vcpu_run_vhe", ABI::KVMVCPURun},
      {"__guest_enter", ABI::KVMGuestEntry},
      {"__kvm_at_s1e01", ABI::KVMAddressTranslation},
      {"__kvm_at_s1e2", ABI::KVMAddressTranslation},
      {"__hyp_handle_fpsimd", ABI::KVMLoadFPSIMD},
      {"kvm_skip_instr32", ABI::KVMSkipInstruction32},
      {"kvm_arch_vcpu_load", ABI::KVMArchVCPULoad},
      {"kvm_arch_init", ABI::KVMArchInit},
      {"kvm_init_vector_slots", ABI::KVMInitStatus},
      {"kvm_arm_init_sve", ABI::KVMInitStatus},
      {"kvm_set_ipa_limit", ABI::KVMInitStatus},
      {"finalize_hyp_mode", ABI::KVMInitStatus},
      {"mgmt_device_found", ABI::MgmtDeviceFound},
      {"kvm_vcpu_block", ABI::KVMVCPUBlock},
      {"kvm_vcpu_check_block", ABI::KVMVCPUCheckBlock},
      {"finish_rcuwait", ABI::FinishRCUWait},
      {"vcpu_load", ABI::KVMVCPUOperation},
      {"vcpu_put", ABI::KVMVCPUOperation},
      {"kvm_arch_vcpu_put", ABI::KVMVCPUOperation},
      {"kvm_arch_vcpu_blocking", ABI::KVMVCPUOperation},
      {"kvm_arch_vcpu_unblocking", ABI::KVMVCPUOperation},
      {"kvm_vgic_vmcr_sync", ABI::KVMVCPUOperation},
      {"vgic_v2_vmcr_sync", ABI::KVMVCPUOperation},
      {"vgic_v3_vmcr_sync", ABI::KVMVCPUOperation},
      {"kvm_vcpu_wfi", ABI::KVMVCPUOperation},
      {"kvm_vcpu_halt", ABI::KVMVCPUOperation},
      {"kvm_vcpu_load_sysregs_vhe", ABI::KVMVCPUOperation},
      {"kvm_vcpu_put_sysregs_vhe", ABI::KVMVCPUOperation},
      {"kvm_vgic_load", ABI::KVMVCPUOperation},
      {"vgic_v2_load", ABI::KVMVCPUOperation},
      {"vgic_v3_load", ABI::KVMVCPUOperation},
      {"kvm_timer_vcpu_load", ABI::KVMVCPUOperation},
      {"kvm_timer_vcpu_put", ABI::KVMVCPUOperation},
      {"kvm_timer_vcpu_load_gic", ABI::KVMTimerState},
      {"kvm_timer_vcpu_load_nogic", ABI::KVMVCPUOperation},
      {"kvm_timer_should_fire", ABI::KVMTimerShouldFire},
      {"kvm_timer_update_irq", ABI::KVMTimerUpdateIRQ},
      {"kvm_vgic_map_is_active", ABI::KVMVGICMapActive},
      {"__kvm_nvhe_trace_host_hcall", ABI::KVMTraceHostHCall},
      {"__kvm_nvhe_tracing_reserve_entry", ABI::KVMTraceReserveEntry},
      {"__kvm_nvhe_tracing_commit_entry", ABI::VoidFunction},
      {"__kvm_nvhe___hyp_enter", ABI::VoidFunction},
      {"__kvm_nvhe___hyp_exit", ABI::VoidFunction},
      {"__kvm_nvhe_kvm_host_psci_handler", ABI::KVMPSCIRelay},
      {"__kvm_nvhe_psci_0_2_handler", ABI::KVMPSCIHandler},
      {"__kvm_nvhe_psci_cpu_on", ABI::KVMPSCICPUOn},
      {"__kvm_nvhe_psci_call", ABI::KVMPSCICall},
      {"__kvm_nvhe_pkvm_clear_pvmfw_pages", ABI::VoidFunction},
      {"__kvm_nvhe_pkvm_poison_pvmfw_pages", ABI::VoidFunction},
      {"__kvm_nvhe_cpu_logical_map", ABI::LogicalCPUMap},
      {"__kvm_nvhe___hyp_per_cpu_offset", ABI::LogicalCPUMap},
      {"__pkvm_load_el2_module", ABI::KVMModuleLoad},
      {"pkvm_unmap_module_sections", ABI::KVMModuleUnmap},
      {"pkvm_el2_mod_alloc_mod_direct", ABI::KVMModuleAllocDirect},
      {"vmalloc_to_pfn", ABI::VmallocToPFN},
      {"gh_hypercall_msgq_send", ABI::GunyahMsgSend},
      {"gh_hypercall_msgq_recv", ABI::GunyahMsgRecv},
      {"gh_rm_call", ABI::GunyahRMCall},
      {"gunyah_hypercall_msgq_send", ABI::GunyahMsgSend},
      {"gunyah_hypercall_msgq_recv", ABI::GunyahMsgRecv},
      {"gunyah_rm_call", ABI::GunyahRMCall},
      // Backports add a blocking argument independently to the dispatch
      // and v4 paths. Neither the load ABI nor a release number proves it.
      {"kvm_vgic_put", ABI::KVMVGICPut},
      {"vgic_v2_put", ABI::KVMVGICPut},
      {"vgic_v3_put", ABI::KVMVGICPut},
      {"vgic_v4_put", ABI::KVMVGICv4Put},
      {"vgic_v4_load", ABI::KVMVGICv4Load},
      {"vgic_irq_set_phys_active", ABI::VGICSetPhysState},
      {"vgic_irq_set_phys_pending", ABI::VGICSetPhysState},
      {"vgic_get_phys_line_level", ABI::VGICGetPhysLineLevel},
      {"timer_save_state", ABI::KVMTimerState},
      {"timer_restore_state", ABI::KVMTimerState},
      {"its_make_vpe_resident", ABI::KVMVPEResident},
      {"its_make_vpe_non_resident", ABI::KVMVPENonResident},
      {"__debug_switch_to_guest", ABI::KVMDebugSwitch},
      {"__debug_switch_to_host", ABI::KVMDebugSwitch},
      {"get_timer_map", ABI::KVMTimerMap},
      {"create_hyp_mappings", ABI::KVMHypMappings},
      {"create_hyp_exec_mappings", ABI::KVMHypExecMappings},
      {"create_hyp_io_mappings", ABI::KVMHypIOMappings},
      {"__create_hyp_private_mapping", ABI::KVMHypPrivateMapping},
      // The Android host wrapper is void, unlike the nVHE implementation.
      {"pkvm_host_set_stage2_memattr", ABI::KVMHostStage2Memattr},
      {"__pkvm_host_donate_guest_sglist", ABI::KVMHostDonateGuestSGList},
      {"kvm_iommu_init_hyp", ABI::KVMIOMMUInitHyp},
      {"pkvm_pgtable_stage2_map", ABI::KVMStage2Map},
      {"__pkvm_pgtable_stage2_unmap", ABI::KVMStage2Unmap},
      {"__pkvm_pgtable_stage2_split", ABI::KVMStage2Split},
      {"pkvm_destroy_hyp_vm", ABI::KVMDestroyHypVM},
      {"__pkvm_destroy_hyp_vm", ABI::KVMDestroyHypVM},
      {"__kvm_nvhe_kvm_iommu_host_stage2_idmap", ABI::KVMIOMMUIdmap},
      {"__kvm_nvhe_kvm_iommu_host_stage2_idmap_complete",
       ABI::KVMIOMMUIdmapComplete},
      {"getrusage", ABI::GetResourceUsage},
      {"kfree", ABI::FreeAllocation},
      {"kvfree", ABI::FreeAllocation},
      {"alloc_pages_exact", ABI::AllocateExactPages},
      {"alloc_pages_exact_noprof", ABI::AllocateExactPages},
      {"free_pages_exact", ABI::FreeExactPages},
      {"free_unref_page", ABI::FreeUnrefPage},
      {"__free_pages_ok", ABI::FreePagesOK},
      {"__free_frozen_pages", ABI::FreePagesOK},
      {"__free_pages_core", ABI::FreePagesCore},
      // The architecture hooks take no arguments, even on builds that
      // implement them using SMCCC and keep X0 live across a patched call.
      {"kvm_arm_init_hyp_services", ABI::KVMGuestInitHook},
      {"pkvm_init_hyp_services", ABI::KVMGuestInitHook},
      {"kvm_arm_target_impl_cpu_init", ABI::KVMGuestInitHook},
      // These issue the public guest SMCCC calls, not host_hcall slots.
      // This identifies the protocol, not the enclosing C function type.
      {"ioremap_phys_range_hook", ABI::KVMGuestSMCCC},
      {"iounmap_phys_range_hook", ABI::KVMGuestSMCCC},
      {"kvm_init_hyp_services", ABI::KVMGuestSMCCC},
      {"kvm_init_ioremap_services", ABI::KVMGuestSMCCC},
      {"kvm_init_memshare_services", ABI::KVMGuestSMCCC},
      {"kvm_init_memrelinquish_services", ABI::KVMGuestSMCCC},
      {"kvm_page_relinquish", ABI::KVMGuestSMCCC},
      {"set_memory_encrypted", ABI::KVMGuestSMCCC},
      {"set_memory_decrypted", ABI::KVMGuestSMCCC},
      {"pkvm_page_relinquish", ABI::KVMGuestSMCCC},
      {"pkvm_device_pm_on", ABI::KVMGuestSMCCC},
      {"pkvm_device_pm_off", ABI::KVMGuestSMCCC},
      {"pviommu_set_dev_pasid", ABI::KVMGuestSMCCC},
      {"pviommu_remove_dev_pasid", ABI::KVMGuestSMCCC},
      {"pviommu_domain_alloc", ABI::KVMGuestSMCCC},
      {"pviommu_domain_alloc_paging", ABI::KVMGuestSMCCC},
      {"pviommu_domain_free", ABI::KVMGuestSMCCC},
      {"pviommu_map_pages", ABI::KVMGuestSMCCC},
      {"pviommu_unmap_pages", ABI::KVMGuestSMCCC},
      {"pviommu_probe", ABI::KVMGuestSMCCC},
      {"pviommu_release_device", ABI::KVMGuestSMCCC},
      {"kvm_hyp_init_protection", ABI::KVMHypInitProtection},
      {"cpu_hyp_reinit", ABI::KVMCPUReinit},
      {"cpu_idle_poll", ABI::CPUIdlePoll},
      {"cpuidle_select", ABI::CPUIdleSelect},
      {"trace_cpu_idle", ABI::TraceCPUIdle},
      {"trace_cpu_idle_rcuidle", ABI::TraceCPUIdle},
      {"hrtimer_cancel", ABI::HRTimerCancel},
      {"napi_disable", ABI::NAPIDisable},
      {"tick_cancel_sched_timer", ABI::TickCancelSchedTimer},
      {"__audit_syscall_exit", ABI::AuditSyscallExit},
      {"collect_signal", ABI::CollectSignal},
      {"add_sit_entry", ABI::AddSITEntry},
      {"arch_timer_check_ool_workaround", ABI::TimerCheckWorkaround},
      {"check_usemap_section_nr", ABI::CheckUsemapSection},
      {"pci_fixup_device", ABI::PCIFixupDevice},
      {"fixup_debug_start", ABI::PCIFixupDebugStart},
      {"fixup_debug_report", ABI::PCIFixupDebugReport},
      {"sparse_init_nid", ABI::SparseInitNode},
      {"sparse_init", ABI::VoidFunction},
      {"sparse_buffer_fini", ABI::VoidFunction},
      {"sparse_buffer_init", ABI::SparseBufferInit},
      {"sparse_buffer_free", ABI::SparseBufferFree},
      {"sparse_buffer_alloc", ABI::SparseBufferAlloc},
      {"set_smp_ipi_range", ABI::SetSMPIpiRange},
      {"irq_modify_status", ABI::IRQModifyStatus},
      {"invalidate_bh_lrus_cpu", ABI::OptionalCPU},
      {"ipi_setup", ABI::OptionalCPU},
      {"kernel_neon_begin", ABI::KernelNEON},
      {"kernel_neon_end", ABI::KernelNEON},
      {"log_read_mmio", ABI::LogReadMMIO},
      {"log_post_read_mmio", ABI::LogPostReadMMIO},
      {"log_write_mmio", ABI::LogWriteMMIO},
      {"log_post_write_mmio", ABI::LogPostWriteMMIO},
      // These Android hooks have a single void * payload. Their local
      // wrappers may pass NULL to the iterator without reading X0.
      {"__do_trace_android_vh_check_uninterruptible_tasks_dn",
       ABI::OptionalTracePointer},
      {"__do_trace_android_vh_early_resume_begin", ABI::OptionalTracePointer},
      {"__do_trace_android_vh_jiffies_update", ABI::OptionalTracePointer},
      {"__do_trace_android_vh_resume_begin", ABI::OptionalTracePointer},
      {"__do_trace_android_vh_resume_end", ABI::OptionalTracePointer},
      {"__do_trace_android_vh_tick_nohz_idle_stop_tick",
       ABI::OptionalTracePointer},
      {"__do_trace_android_vh_update_topology_flags_workfn",
       ABI::OptionalTracePointer},
      {"armpmu_free_irq", ABI::ArmPMUFreeIRQ},
      {"add_sibling_node_sorted", ABI::WakeIRQInsert},
      {"prandom_u32", ABI::UnsignedFunction},
      {"finish_task_switch", ABI::FinishTaskSwitch},
      {"rcu_note_context_switch", ABI::RCUNoteContextSwitch},
      {"rcu_note_context_switch.cfi", ABI::RCUNoteContextSwitch},
      {"rcu_qs", ABI::RCUQuiescentState},
      {"rcu_prepare_for_idle", ABI::RCUPrepareForIdle},
      {"synchronize_rcu", ABI::VoidFunction},
      {"synchronize_rcu_expedited", ABI::VoidFunction},
      {"random_init_early", ABI::RandomInitEarly},
      // An indirect clocksource read inside either clock does not
      // consume the previous timestamp. sched_clock_cpu takes a CPU.
      {"sched_clock", ABI::WordFunction},
      {"sched_clock_noinstr", ABI::WordFunction},
      {"sched_clock_suspend", ABI::IntFunction},
      {"mte_enable_kernel_store_only", ABI::IntFunction},
      {"cpu_enable_mte", ABI::EnableMTE},
      {"cpus_read_lock", ABI::VoidFunction},
      {"cpus_read_unlock", ABI::VoidFunction},
      {"cpus_write_lock", ABI::VoidFunction},
      {"cpus_write_unlock", ABI::VoidFunction},
      {"static_key_enable", ABI::StaticKeyUpdate},
      {"static_key_enable_cpuslocked", ABI::StaticKeyUpdate},
      {"static_key_disable", ABI::StaticKeyUpdate},
      {"static_key_disable_cpuslocked", ABI::StaticKeyUpdate},
      {"sched_clock_resume", ABI::VoidFunction},
      {"kasan_init_hw_tags_cpu", ABI::VoidFunction},
      {"mte_cpu_setup", ABI::VoidFunction},
      {"mte_enable_kernel_sync", ABI::VoidFunction},
      {"mte_enable_kernel_async", ABI::VoidFunction},
      {"mte_enable_kernel_asymm", ABI::VoidFunction},
      {"rcu_dynticks_eqs_enter", ABI::VoidFunction},
      {"rcu_dynticks_eqs_exit", ABI::VoidFunction},
      {"sched_ttwu_pending", ABI::PendingWakeups},
      {"ktime_get", ABI::KernelTime},
      {"walt_ktime_clock", ABI::WALTClock},
      {"wq_worker_waking_up", ABI::WorkerWakingUp},
      {"warn_slowpath_null", ABI::WarnSlowpathNull},
      {"fortify_panic", ABI::FortifyPanic},
      {"__fortify_panic", ABI::FortifyPanicSizes},
      {"tlb_remove_table", ABI::TLBRemoveTable},
      {"get_safe_page", ABI::GetSafePage},
      {"move_huge_pmd", ABI::MoveHugePMD},
      // Before list hardening the full check was out of line. Both
      // versions return bool; the save frame, not the suffix, establishes
      // which scratch registers survive the call.
      {"__list_add_valid", ABI::ListAddCheck},
      {"__list_del_entry_valid", ABI::ListDeleteCheck},
      {"__list_add_valid_or_report", ABI::ListAddCheck},
      {"__list_del_entry_valid_or_report", ABI::ListDeleteCheck},
      {"cpu_hyp_init_context", ABI::VoidFunction},
      {"cpu_hyp_init_features", ABI::VoidFunction},
      {"cpu_init_hyp_mode", ABI::VoidFunction},
      {"disable_trace_on_warning", ABI::VoidFunction},
      {"init_cpu_logical_map", ABI::VoidFunction},
      {"pkvm_hyp_init_ptrauth", ABI::VoidFunction},
      // The status of hyp_trace_init_events is ignored. None of these
      // helpers consumes it, including after the patched feature branch.
      // kvm_hyp_init_protection itself has both zero- and one-argument forms.
      {"init_psci_relay", ABI::BoolFunction},
      {"get_random_u64", ABI::WordFunction},
      {"hyp_panic", ABI::NoReturnVoidFunction},
      {"__kvm_nvhe_hyp_panic", ABI::NoReturnVoidFunction},
      {"do_task_dead", ABI::NoReturnVoidFunction},
      {"start_kernel", ABI::NoReturnVoidFunction},
      {"__stack_chk_fail", ABI::NoReturnVoidFunction},
      // include/linux/cpu.h declares the terminal CPU hotplug hook.
      {"arch_cpu_idle_dead", ABI::NoReturnVoidFunction},
      {"kvm_arm_timer_read_sysreg", ABI::KVMTimerReadSysreg},
      {"kvm_arm_timer_write_sysreg", ABI::KVMTimerWriteSysreg},
      {"work_pending", ABI::UserReturnWork},
      {"tramp_exit_native", ABI::ExceptionTrampoline},
      {"tramp_exit_compat", ABI::ExceptionTrampoline},
      {"init_kernel_el", ABI::BootModeInit},
      {"init_el1", ABI::BootModeInit},
      {"init_el2", ABI::BootModeInit},
      {"__arm_smccc_smc", ABI::SmcccQuirk},
      {"__arm_smccc_hvc", ABI::SmcccQuirk},
      {"__arm_smccc_sve_check", ABI::SmcccSVECheck},
      {"has_spectre_bhb_fw_mitigation", ABI::SpectreBHBHasFirmwareMitigation},
      {"__secondary_switched", ABI::MachineContinuation},
      {"__bad_stack", ABI::MachineContinuation},
      {"kretprobe_trampoline", ABI::MachineContinuation},
      {"ret_to_user", ABI::MachineContinuation},
      {"finish_ret_to_user", ABI::MachineContinuation},
      {"__guest_exit", ABI::MachineContinuation},
      {"__guest_exit_panic", ABI::MachineContinuation},
      {"el0_sync", ABI::MachineContinuation},
      {"el0_irq", ABI::MachineContinuation},
      {"el0_error", ABI::MachineContinuation},
      {"el0_sync_compat", ABI::MachineContinuation},
      {"el0_irq_compat", ABI::MachineContinuation},
      {"el0_error_compat", ABI::MachineContinuation},
      {"el0_irq_naked", ABI::MachineContinuation},
      {"el0_error_naked", ABI::MachineContinuation},
      {"el0_sync_invalid", ABI::MachineContinuation},
      {"el0_irq_invalid", ABI::MachineContinuation},
      {"el0_fiq_invalid", ABI::MachineContinuation},
      {"el0_error_invalid", ABI::MachineContinuation},
      {"el0_fiq_invalid_compat", ABI::MachineContinuation},
      {"el1_sync", ABI::MachineContinuation},
      {"el1_trap", ABI::MachineContinuation},
      {"el1_irq", ABI::MachineContinuation},
      {"el1_error", ABI::MachineContinuation},
      {"el1_sync_invalid", ABI::MachineContinuation},
      {"el1_irq_invalid", ABI::MachineContinuation},
      {"el1_fiq_invalid", ABI::MachineContinuation},
      {"el1_error_invalid", ABI::MachineContinuation},
      {"el2_sync", ABI::MachineContinuation},
      {"el2_error", ABI::MachineContinuation},
      {"__swpan_entry_el0", ABI::MachineContinuation},
      {"__swpan_entry_el1", ABI::MachineContinuation},
      {"__swpan_exit_el0", ABI::MachineContinuation},
      {"__swpan_exit_el1", ABI::MachineContinuation},
      {"mutate_to_vhe", ABI::MachineContinuation},
      {"enter_vhe", ABI::MachineContinuation},
      {"switch_to_vhe", ABI::MachineContinuation},
      {"sdei_handler_abort", ABI::VoidFunction},
      {"do_idle", ABI::VoidFunction},
      {"cpu_do_idle", ABI::VoidFunction},
      {"__cpu_suspend_exit", ABI::VoidFunction},
      {"rcu_irq_enter_irqson", ABI::VoidFunction},
      {"rcu_irq_exit_irqson", ABI::VoidFunction},
      {"schedule", ABI::VoidFunction},
      {"schedule_preempt_disabled", ABI::VoidFunction},
      {"scheduler_tick", ABI::VoidFunction},
      {"topology_scale_freq_tick", ABI::VoidFunction},
      {"perf_event_task_tick", ABI::VoidFunction},
      {"recalc_sigpending", ABI::VoidFunction},
      {"local_bh_enable", ABI::VoidFunction},
      {"task_work_run", ABI::VoidFunction},
      {"fpsimd_save", ABI::VoidFunction},
      {"fpsimd_restore_current_state", ABI::VoidFunction},
      {"fpsimd_save_user_state", ABI::VoidFunction},
      {"fpsimd_save_and_flush_cpu_state", ABI::VoidFunction},
      {"mem_cgroup_handle_over_high", ABI::VoidFunction},
      {"blkcg_maybe_throttle_current", ABI::VoidFunction},
      {"mte_suspend_enter", ABI::VoidFunction},
      {"kasan_report_async", ABI::VoidFunction},
      {"vgic_v2_init_lrs", ABI::VoidFunction},
      {"mlock_drain_local", ABI::VoidFunction},
      {"migrate_disable", ABI::VoidFunction},
      {"migrate_enable", ABI::VoidFunction},
      {"__migrate_disable", ABI::VoidFunction},
      {"__migrate_enable", ABI::VoidFunction},
      {"___migrate_enable", ABI::VoidFunction},
      {"rcu_idle_enter", ABI::VoidFunction},
      {"rcu_idle_exit", ABI::VoidFunction},
      {"kvm_arm_init_debug", ABI::VoidFunction},
      {"kvm_vgic_init_cpu_hardware", ABI::VoidFunction},
      {"preempt_schedule", ABI::VoidFunction},
      {"preempt_schedule_common", ABI::VoidFunction},
      {"preempt_schedule_notrace", ABI::VoidFunction},
      {"flush_smp_call_function_queue", ABI::FlushSMPCallQueue},
      {"__schedule", ABI::Schedule},
      {"ftrace_dump", ABI::FtraceDump},
      // asm-generic/bug.h declares a returning void logger, even where
      // printk returns int and panic never returns.
      {"__warn_printk", ABI::WarnPrintk},
      {"warn_slowpath_fmt", ABI::WarnSlowpathFormat},
      {"binder_debug", ABI::BinderDebug},
      {"_dev_emerg", ABI::DeviceLog},
      {"_dev_alert", ABI::DeviceLog},
      {"_dev_crit", ABI::DeviceLog},
      {"_dev_err", ABI::DeviceLog},
      {"_dev_warn", ABI::DeviceLog},
      {"_dev_notice", ABI::DeviceLog},
      {"_dev_info", ABI::DeviceLog},
      {"warn_slowpath_fmt_taint", ABI::WarnSlowpathFormatTaint},
      {"printk_nmi_enter", ABI::VoidFunction},
      {"printk_nmi_exit", ABI::VoidFunction},
      {"printk_nmi_direct_enter", ABI::VoidFunction},
      {"printk_nmi_direct_exit", ABI::VoidFunction},
      {"__printk_safe_enter", ABI::VoidFunction},
      {"__printk_safe_exit", ABI::VoidFunction},
      {"invoke_rcu_core_kthread", ABI::VoidFunction},
      // An early return can leave X0 untouched. Use the same unread-X0
      // body proof for these RCU helpers, not a forced empty prototype.
      {"rcu_eqs_enter", ABI::RCUEnterCommon},
      {"rcu_eqs_exit", ABI::RCUEnterCommon},
      {"rcu_eqs_enter_common", ABI::RCUEnterCommon},
      {"rcu_cleanup_after_idle", ABI::RCUEnterCommon},
      {"invoke_rcu_core", ABI::RCUEnterCommon},
      {"rcu_softirq_qs", ABI::RCUEnterCommon},
      // The private context transition may be called only from idle.
      // Its two source parameters are not necessarily physical arguments.
      {"ct_kernel_enter", ABI::ContextTrackingTransition},
      {"ct_kernel_exit", ABI::ContextTrackingTransition},
      {"ct_kernel_enter_state", ABI::ContextTrackingState},
      {"ct_kernel_exit_state", ABI::ContextTrackingState},
      {"ct_irq_enter", ABI::VoidFunction},
      {"ct_irq_exit", ABI::VoidFunction},
      {"ct_irq_enter_irqson", ABI::VoidFunction},
      {"ct_irq_exit_irqson", ABI::VoidFunction},
      {"ct_nmi_enter", ABI::VoidFunction},
      {"ct_nmi_exit", ABI::VoidFunction},
      {"lock_release", ABI::LockRelease},
      {"__init_rwsem", ABI::LockClassInit},
      {"__mutex_init", ABI::LockClassInit},
      {"__init_waitqueue_head", ABI::LockClassInit},
      {"__init_swait_queue_head", ABI::LockClassInit},
      {"freq_constraints_init", ABI::FrequencyConstraintsInit},
      {"dev_pm_qos_constraints_allocate", ABI::DeviceQoSAllocate},
      {"__key_link", ABI::KeyLink},
      {"ufshpb_destroy_lu", ABI::UFSHPBDestroyLU},
      {"_raw_spin_lock", ABI::RawSpinLock},
      {"_raw_spin_lock_irq", ABI::RawSpinLock},
      {"_raw_spin_lock_bh", ABI::RawSpinLock},
      {"_raw_spin_unlock", ABI::RawSpinLock},
      {"_raw_spin_unlock_irq", ABI::RawSpinLock},
      {"_raw_spin_unlock_bh", ABI::RawSpinLock},
      {"_raw_spin_lock_irqsave", ABI::RawSpinLockIRQSave},
      {"_raw_spin_unlock_irqrestore", ABI::RawSpinUnlockIRQRestore},
      {"rcu_nmi_enter", ABI::VoidFunction},
      {"rcu_nmi_exit", ABI::VoidFunction},
      {"rcu_irq_enter", ABI::VoidFunction},
      {"rcu_irq_exit", ABI::VoidFunction},
      {"rcu_irq_enter.cfi", ABI::VoidFunction},
      {"rcu_irq_exit.cfi", ABI::VoidFunction},
      {"rcu_idle_enter.cfi", ABI::VoidFunction},
      {"rcu_idle_exit.cfi", ABI::VoidFunction},
      {"irq_work_run", ABI::VoidFunction},
      {"irq_work_run.cfi", ABI::VoidFunction},
      {"arch_cpu_idle", ABI::VoidFunction},
      {"arch_cpu_idle.cfi", ABI::VoidFunction},
      {"trace_hardirqs_on", ABI::VoidFunction},
      {"trace_hardirqs_off", ABI::VoidFunction},
      {"quiet_vmstat", ABI::VoidFunction},
      {"quiet_vmstat.cfi", ABI::VoidFunction},
      {"__sanitizer_cov_trace_pc", ABI::VoidFunction},
      {"amu_scale_freq_tick", ABI::VoidFunction},
      {"update_freq_counters_refs", ABI::VoidFunction},
      {"arch_local_irq_enable", ABI::VoidFunction},
      {"arch_cpu_idle_enter", ABI::VoidFunction},
      {"arch_cpu_idle_exit", ABI::VoidFunction},
      {"ct_idle_enter", ABI::VoidFunction},
      {"ct_idle_exit", ABI::VoidFunction},
      {"cpuhp_report_idle_dead", ABI::VoidFunction},
      {"default_idle_call", ABI::VoidFunction},
      {"tick_nohz_idle_enter", ABI::VoidFunction},
      {"tick_nohz_idle_stop_tick", ABI::VoidFunction},
      {"tick_nohz_idle_restart_tick", ABI::VoidFunction},
      {"tick_nohz_idle_retain_tick", ABI::VoidFunction},
      {"tick_nohz_idle_exit", ABI::VoidFunction},
      {"flush_smp_call_function_from_idle", ABI::VoidFunction},
      {"rcu_nocb_flush_deferred_wakeup", ABI::VoidFunction},
      {"schedule_idle", ABI::VoidFunction},
      {"cpu_pm_enter", ABI::IntFunction},
      {"cpu_pm_exit", ABI::IntFunction},
      {"hyp_trace_init_events", ABI::IntFunction},
      {"init_hyp_mode", ABI::IntFunction},
      {"init_pkvm_host_sve_state", ABI::IntFunction},
      {"smccc_soc_init", ABI::IntFunction},
      {"tick_check_broadcast_expired", ABI::IntFunction},
      {"psci_0_2_get_version", ABI::UnsignedFunction},
      {"psci_cpu_suspend_enter", ABI::PSCICpuSuspendEnter},
      {"__get_free_pages", ABI::AllocatePages},
      {"get_free_pages_noprof", ABI::AllocatePages},
      {"get_zeroed_page", ABI::AllocateZeroedPage},
      {"get_zeroed_page_noprof", ABI::AllocateZeroedPage},
      {"gfp_zone", ABI::GFPZone},
      {"__alloc_pages_nodemask", ABI::NodePageAllocation},
      {"__alloc_pages", ABI::NodePageAllocation},
      {"__alloc_pages_noprof", ABI::NodePageAllocation},
      {"arm64_notify_segfault", ABI::NotifySegfault},
      {"do_notify_resume", ABI::NotifyResume},
      {"cpu_logical_map", ABI::LogicalCPUMap},
      {"read_sanitised_ftr_reg", ABI::FeatureRegister},
      {"spectre_bhb_loop_affected", ABI::SpectreBHBLoops},
      {"shmem_read_header", ABI::SCMIReadHeader},
      {"__cfi_check", ABI::CFICheck},
      {"__cfi_slowpath", ABI::CFISlowPath},
      {"__cfi_slowpath_diag", ABI::CFISlowPathDiagnostic},
      {"__cfi_check_fail", ABI::CFICheckFail},
      {"handle_cfi_failure", ABI::CFIFailureReport},
      {"uao_thread_switch", ABI::UserAccessOverride},
      {"spectre_v4_enable_mitigation", ABI::EnableSpectreV4},
      {"check_and_switch_context", ABI::SwitchMemoryContext},
      {"__apply_alternatives", ABI::ApplyAlternatives},
      {"__clean_dcache_area_poc", ABI::AddressAndSize},
      {"__clean_dcache_area_pop", ABI::AddressAndSize},
      {"__clean_dcache_area_pou", ABI::AddressAndSize},
      {"__dma_inv_area", ABI::AddressAndSize},
      {"__dma_clean_area", ABI::AddressAndSize},
      {"__dma_flush_area", ABI::AddressAndSize},
      {"__dma_map_area", ABI::DMAWithDirection},
      {"__dma_unmap_area", ABI::DMAWithDirection},
      // linux/interrupt.h. The routine can share its address with the
      // boundary of the softirq entry section even on a BTF-enabled link.
      {"__do_softirq", ABI::VoidFunction},
      {"__flush_icache_range", ABI::StartAndEnd},
      {"__flush_cache_user_range", ABI::RangeReturnsLong},
      {"caches_clean_inval_user_pou", ABI::RangeReturnsLong},
      {"invalidate_icache_range", ABI::RangeReturnsInt},
      {"dcache_clean_inval_poc", ABI::StartAndEnd},
      {"dcache_inval_poc", ABI::StartAndEnd},
      {"dcache_clean_poc", ABI::StartAndEnd},
      {"dcache_clean_pop", ABI::StartAndEnd},
      {"dcache_clean_pou", ABI::StartAndEnd}};
  const auto It = Fixed.find(Name);
  if (It != Fixed.end())
    return It->second;
  return std::nullopt;
}

std::optional<uint64_t> bootDataAddress(uint32_t Page, uint32_t Add,
                                        uint64_t PC, unsigned Reg) {
  if ((Page & aarch64::kADRP_FixedBits) != (aarch64::kADRP_Op | Reg) ||
      (Add & ~branch::A64AddImm12.mask()) != (0x91000000 | Reg << 5 | Reg))
    return std::nullopt;
  return *aarch64::decodePCRelativeAddress(Page, PC) +
         branch::A64AddImm12.extract(Add);
}

// Linux v4.9 arch/arm64/kernel/head.S loads two literal words before
// walking Elf64_Rela. Some vendor 4.4 builds inline this at __primary_switch.
// The offset is from KIMAGE_VADDR, not the first byte of the boot Image.
bool readLegacyBootRelocations(KernelSymbols &Symbols,
                               llvm::ArrayRef<uint8_t> Bytes, uint64_t PC,
                               uint64_t Length) {
  constexpr uint32_t Loop[] = {
      0x8b17016b, 0x8b0b0129, 0x8b0a012a, // add slide, offset, size
      0xeb0a013f, 0x54000102,             // cmp x9, x10; b.hs done
      0xa8c1b12b, 0xf85f812d,             // next record and explicit addend
      0x71100d9f, 0x54ffff61,             // cmp w12, #R_AARCH64_RELATIVE
      0x8b1701ad, 0xf837696d, 0x17fffff8, // apply slide and repeat
  };
  const auto Size = aarch64LinuxImageSize(Bytes);
  constexpr uint64_t Prefix = 5 * 4;
  if (!Size || Size < Bytes.size() || Bytes.size() < 64 || PC % 4 ||
      PC > Bytes.size() || Length > Bytes.size() - PC ||
      Length < Prefix + sizeof(Loop))
    return false;
  const auto Word = [&](size_t At) {
    return readLE<uint32_t>(&Bytes[PC + At]);
  };
  for (size_t I = 0; I < std::size(Loop); ++I)
    if (Word(Prefix + I * 4) != Loop[I])
      return false;

  // LDR W9, =__rela_offset; LDR W10, =__rela_size. Accept only adjacent
  // literals beyond the loop, even when another label precedes the pool.
  constexpr auto Mask = ~branch::A64LoadLiteralOffset.mask();
  if ((Word(0) & Mask) != 0x18000009 || (Word(4) & Mask) != 0x1800000a)
    return false;
  const auto Start = aarch64::decodeLiteralLoad(Word(0), PC);
  const auto Count = aarch64::decodeLiteralLoad(Word(4), PC + 4);
  if (!Start || !Count || Start->Address < PC + Prefix + sizeof(Loop) ||
      Start->Address > Bytes.size() - 8 || Count->Address != Start->Address + 4)
    return false;

  // MOVN X11, #hi, LSL #32; MOVK for the two lower halfwords.
  constexpr uint32_t Imm = 0xffff << 5;
  if ((Word(8) & ~Imm) != 0x92c0000b || (Word(12) & ~Imm) != 0xf2a0000b ||
      (Word(16) & ~Imm) != 0xf280000b)
    return false;
  const va_t Origin =
      0xffff000000000000ULL | (uint64_t((~Word(8) & Imm) >> 5) << 32) |
      (uint64_t((Word(12) & Imm) >> 5) << 16) | ((Word(16) & Imm) >> 5);
  const uint64_t Text = readLE<uint64_t>(&Bytes[8]);
  const uint64_t Offset = readLE<uint32_t>(&Bytes[Start->Address]);
  const uint64_t Span = readLE<uint32_t>(&Bytes[Count->Address]);
  if (Offset < Text || Text > InvalidVA - Origin ||
      Size > InvalidVA - (Origin + Text))
    return false;
  const auto Begin = Offset - Text;
  if (Begin < Start->Address + 8 || Begin % 8 || !Span || Span % 24 ||
      Begin > Bytes.size() || Span > Bytes.size() - Begin ||
      Begin + Span > InvalidVA - Symbols.ImageBase)
    return false;

  const va_t Link = Origin + Text;
  if (Symbols.LinkText) {
    if (Link != Symbols.LinkText)
      return false;
  } else {
    // With an on-disk zero kallsyms_relative_base, require the relocation
    // for that exact field to corroborate the materialized link address.
    if (!Symbols.RelativeBaseField || Symbols.RelativeBase ||
        *Symbols.RelativeBaseField > Bytes.size() - 8)
      return false;
    bool Found = false;
    for (auto At = Begin; At < Begin + Span; At += 24) {
      if (readLE<uint64_t>(&Bytes[At]) != Link + *Symbols.RelativeBaseField)
        continue;
      if (Found ||
          readLE<uint64_t>(&Bytes[At + 8]) != llvm::ELF::R_AARCH64_RELATIVE ||
          readLE<uint64_t>(&Bytes[At + 16]) != Link)
        return false;
      Found = true;
    }
    if (!Found)
      return false;
  }
  Symbols.RelaStart = Symbols.ImageBase + Begin;
  Symbols.RelaEnd = *Symbols.RelaStart + Span;
  return true;
}

namespace {

using namespace linux_kallsyms;

// The first symbol need not describe the Image header. With text-only
// kallsyms, the branch in the header names primary_entry (formerly stext).
// Its displacement establishes the distance to _stext independently of the
// linked or relocated address of the first symbol.
bool recoverTextOrigin(KernelSymbols &Symbols, llvm::ArrayRef<uint8_t> Bytes,
                       size_t StartText, size_t EndText,
                       std::optional<size_t> BootEntry,
                       std::optional<size_t> Banner) {
  const va_t Start = Symbols.linkedAddress(StartText);
  const va_t End = Symbols.linkedAddress(EndText);
  if (Start >= End || Start % 4096 || End - Start > Bytes.size())
    return false;
  if (BootEntry) {
    const va_t Linked = Symbols.linkedAddress(*BootEntry);
    const auto First = readLE<uint32_t>(Bytes.data());
    const unsigned At = branch::A64Branch.matches(First) ? 0 : 4;
    const auto Word = readLE<uint32_t>(Bytes.data() + At);
    if (!branch::A64Branch.matches(Word) || Linked < Start)
      return false;
    const auto Target = branch::a64BranchTarget(Word, At);
    if (!Target || *Target >= Bytes.size() || *Target <= Linked - Start)
      return false;
    const uint64_t Head = *Target - (Linked - Start);
    if (Head % 4096 || Head > Bytes.size() - (End - Start))
      return false;
    if (Start < Head) {
      // An unrelocated base of zero can denote _stext itself. Normalize
      // that coordinate system to file offsets without unsigned wrap.
      if (!Symbols.RelativeBaseField || Symbols.RelativeBase)
        return false;
      Symbols.RelativeBase = Head - Start;
    } else {
      Symbols.LinkText = Start - Head;
    }
    return true;
  }
  // Earlier Images can omit the boot entry even with data symbols. Only
  // a unique aligned match for the named version string fixes the origin.
  if (!Banner || Symbols.Addresses != KernelSymbols::Encoding::Absolute)
    return false;
  const va_t Linked = Symbols.linkedAddress(*Banner);
  const auto File = llvm::toStringRef(Bytes);
  constexpr llvm::StringLiteral Prefix = "Linux version ";
  std::optional<va_t> Origin;
  for (size_t Pos = File.find(Prefix); Pos != File.npos;
       Pos = File.find(Prefix, Pos + Prefix.size())) {
    if (Pos + Prefix.size() == File.size() ||
        !llvm::isDigit(File[Pos + Prefix.size()]) || Pos > Linked ||
        (Linked - Pos) % 4096 || Linked - Pos >= Start ||
        End - (Linked - Pos) > Bytes.size())
      continue;
    if (Origin)
      return false;
    Origin = Linked - Pos;
  }
  if (!Origin)
    return false;
  Symbols.LinkText = *Origin;
  return true;
}

// Some relocatable Images predate CONFIG_KALLSYMS_BASE_RELATIVE. Linkers
// left absolute kallsyms slots zero and emitted an ordered run of RELATIVE
// relocations, except for absolute linker constants already in the table.
// The first symbol aliases _text: r_offset - r_addend is the file offset
// of the table. Require one such run and check the boot branch independently.
bool readRelocatedAddresses(KernelSymbols &Symbols,
                            llvm::ArrayRef<uint8_t> Bytes, size_t Begin,
                            size_t Text, size_t BootEntry) {
  const uint64_t Size = aarch64LinuxImageSize(Bytes);
  if (Size < Bytes.size() || Symbols.linkedAddress(0))
    return false;
  constexpr size_t RelaSize = 24;
  constexpr auto Relative = llvm::ELF::R_AARCH64_RELATIVE;
  size_t At = 0;
  va_t Base = 0;
  for (size_t I = Begin + Symbols.Offsets.size(); I + RelaSize <= Bytes.size();
       I += 8) {
    if (readLE<uint64_t>(&Bytes[I + 8]) != Relative)
      continue;
    const auto Addend = readLE<uint64_t>(&Bytes[I + 16]);
    if (!Addend || Addend % 4096 || Addend > InvalidVA - Size ||
        readLE<uint64_t>(&Bytes[I]) != Addend + Begin)
      continue;
    if (At)
      return false;
    At = I;
    Base = Addend;
  }
  if (!At)
    return false;
  const size_t Count = Symbols.count();
  auto &Values = Symbols.RelocatedAddresses;
  Values.reserve(Count);
  for (size_t I = 0; I < Count; ++I) {
    va_t Value = readLE<uint64_t>(&Symbols.Offsets[I * 8]);
    if (!Value) {
      if (At + RelaSize > Bytes.size() ||
          readLE<uint64_t>(&Bytes[At]) != Base + Begin + I * 8 ||
          readLE<uint64_t>(&Bytes[At + 8]) != Relative)
        return false;
      Value = readLE<uint64_t>(&Bytes[At + 16]);
      At += RelaSize;
    }
    if (Value < Base || Value - Base > Size)
      return false;
    Values.push_back(Value);
  }
  const unsigned PC =
      branch::A64Branch.matches(readLE<uint32_t>(Bytes.data())) ? 0 : 4;
  const auto Word = readLE<uint32_t>(&Bytes[PC]);
  return Values[Text] == Base && branch::A64Branch.matches(Word) &&
         Values[BootEntry] - Base < Bytes.size() &&
         branch::a64BranchTarget(Word, PC) == Values[BootEntry] - Base;
}

// Before head.S started passing page directories to __enable_mmu, it
// either installed a pair prepared by __create_page_tables (x25/x26)
// or formed both page addresses locally. Only publish the two addresses,
// not synthetic page contents, when both TTBR writes agree.
void readBootPageTables(KernelSymbols &Symbols, llvm::ArrayRef<uint8_t> Bytes,
                        va_t Create, va_t Enable, uint64_t EnableSize) {
  if (EnableSize < 8 || llvm::any_of(
                            Symbols.LinkerAddresses,
                            [](const auto &S) {
                              return S.second == "_end" ||
                                     S.second == "idmap_pg_dir" ||
                                     S.second == "swapper_pg_dir";
                            }))
    return;
  const va_t Base = Symbols.ImageBase;
  const uint64_t Size = aarch64LinuxImageSize(Bytes);
  if (Size < branch::A64PageBytes || Size <= Bytes.size() ||
      Size > InvalidVA - Base)
    return;
  const auto word = [&](va_t At) {
    return readLE<uint32_t>(&Bytes[At - Base]);
  };
  for (va_t I = Enable; I <= Enable + EnableSize - 8; I += 4) {
    const unsigned Reg = word(I) & aarch64::kRdMask;
    if (word(I) != (0xd5182000 | Reg) ||
        word(I + 4) != (0xd5182020 | (Reg + 1)))
      continue;
    va_t Pair;
    if (Reg == 25 && Create != InvalidVA)
      Pair = Create;
    else if (Reg == 1 && I - Enable >= 8)
      Pair = I - 8;
    else if (Reg == 3 && I - Enable >= 16 && word(I - 8) == 0xaa0103e3 &&
             word(I - 4) == 0xaa0203e4)
      Pair = I - 16; // mov x3,x1; mov x4,x2
    else
      return;
    const unsigned First = Reg == 25 ? 25 : 1;
    if ((word(Pair) & aarch64::kADRP_FixedBits) !=
            (aarch64::kADRP_Op | First) ||
        (word(Pair + 4) & aarch64::kADRP_FixedBits) !=
            (aarch64::kADRP_Op | (First + 1)))
      return;
    const auto Idmap =
        *aarch64::decodePCRelativeAddress(word(Pair), Pair - Base);
    const auto Swapper =
        *aarch64::decodePCRelativeAddress(word(Pair + 4), Pair + 4 - Base);
    if (Idmap < Bytes.size() || Idmap >= Swapper ||
        Swapper > Size - branch::A64PageBytes ||
        (Symbols.BSSStop && Base + Idmap < *Symbols.BSSStop))
      return;
    Symbols.InferredBootTables = true;
    Symbols.LinkerAddresses.emplace_back(Base + Idmap, "idmap_pg_dir");
    Symbols.LinkerAddresses.emplace_back(Base + Swapper, "swapper_pg_dir");
    return;
  }
}

// The last initialized quadword in this linker layout is the status
// published by __enable_mmu. image_size includes virtual storage; it does
// not prove that the file is complete or that it has no appended bytes.
bool endsAtBootStatus(llvm::ArrayRef<uint8_t> Bytes, uint64_t Enable,
                      uint64_t Size) {
  const auto word = [&](uint64_t At) { return readLE<uint32_t>(&Bytes[At]); };
  for (uint64_t At = Enable; At + 24 <= Enable + Size; At += 4) {
    if (word(At) == 0xd2800002 &&      // mov x2,#0
        word(At + 12) == 0xf9000022 && // str x2,[x1]
        word(At + 16) == 0xd5033fbf && // dmb sy
        word(At + 20) == 0xd5087621)   // dc ivac,x1
      return bootDataAddress(word(At + 4), word(At + 8), At + 4, 1) ==
             Bytes.size() - sizeof(va_t);
  }
  return false;
}

// With CONFIG_KALLSYMS_ALL disabled, recover the two missing data boundaries
// only from a straight-line sequence of calls to the named map_kernel_segment.
// Its x1/x2 arguments must partition [_text, _end) without gaps or overlap.
std::optional<FlatRegions> readBootMappings(llvm::ArrayRef<uint8_t> Bytes,
                                            uint64_t Mapper, uint64_t Size,
                                            uint64_t Helper, uint64_t Rodata,
                                            uint64_t Init) {
  std::array<va_t, 32> Address;
  Address.fill(InvalidVA);
  std::array<uint64_t, 5> Ends;
  unsigned Count = 0;
  const uint64_t Extent = aarch64LinuxImageSize(Bytes);
  for (uint64_t At = Mapper; At + 4 <= Mapper + Size; At += 4) {
    const auto Word = readLE<uint32_t>(&Bytes[At]);
    const unsigned Rd = Word & aarch64::kRdMask;
    if (!Count && (isFunctionEntryMarkerWordAArch64(Word) ||
                   Word == 0xf800865e || // save LR on the shadow stack
                   (Word & 0xffc003e0) == 0xa90003e0 || // stp ..., [sp,#imm]
                   (Word & 0xffc003e0) == 0xf90003e0))  // str ..., [sp,#imm]
      continue;
    if (branch::A64BranchLink.matches(Word)) {
      if (branch::a64BranchTarget(Word, At) != Helper ||
          Address[1] != (Count ? Ends[Count - 1] : 0) ||
          Address[2] <= Address[1] || Address[2] > Extent ||
          Address[2] % branch::A64PageBytes)
        return std::nullopt;
      Ends[Count++] = Address[2];
      if (Count == Ends.size()) {
        if (Ends[0] != Rodata || Ends[1] != Init || Ends[4] != Extent)
          return std::nullopt;
        return FlatRegions{Rodata, Init, Ends[3], Ends[2]};
      }
      // A boundary can survive the call in a saved register, not in x0-x18.
      std::fill_n(Address.begin(), 19, InvalidVA);
      Address[30] = InvalidVA;
      continue;
    }
    if ((Word & aarch64::kADRP_Mask) == aarch64::kADRP_Op) {
      Address[Rd] = *aarch64::decodePCRelativeAddress(Word, At);
    } else if ((Word & 0xffe0ffe0) == 0xaa0003e0) { // mov Xd,Xm
      Address[Rd] = Address[(Word >> 16) & 31];
    } else if ((Word & 0xffc00000) == 0x91000000) { // add Xd,Xn,#imm
      // Only page-aligned arguments can be boundaries.
      Address[Rd] = branch::A64AddImm12.extract(Word) == 0
                        ? Address[(Word >> 5) & 31]
                        : InvalidVA;
    } else if ((Word & 0xffc00000) == 0x39400000 || // ldrb
               (Word & 0x7f800000) == 0x52800000 || // movz
               (Word & 0x7f800000) == 0x72800000 || // movk
               (Word & 0xffe0ffe0) == 0x2a0003e0 || // mov Wd,Wm
               (Word & 0xffe00c00) == 0x9a800000 || // csel
               (Word & 0xfffffc1f) == 0x7100001f) { // cmp Wn,#0
      Address[Rd] = InvalidVA;
    } else {
      return std::nullopt;
    }
    Address[31] = InvalidVA;
  }
  return std::nullopt;
}

// Keep symbol indexes until the address encoding and image origin are known.
struct ImageMarkers {
  std::optional<size_t> EndText, RodataStart, RodataEnd, BootEntry;
  std::optional<size_t> Init, EndInit, InitData, EndInitCode, EndInitData;
  std::optional<size_t> Data, Task, Stack, BootStatus, Mapper, Segment;
  bool Ambiguous = false;

  void record(llvm::StringRef Name, char Type, size_t Index) {
    if (!Name.starts_with('_') && !Name.starts_with("init_") &&
        !Name.starts_with("map_kernel"))
      return;
    // Linker assignments inherit the preceding section's type.
    auto *Slot = llvm::StringSwitch<std::optional<size_t> *>(Name)
                     .Case("_sinittext", &Init)
                     .Case("_einittext", &EndInit)
                     .Case("__inittext_end", &EndInitCode)
                     .Case("__initdata_begin", &InitData)
                     .Case("__initdata_end", &EndInitData)
                     .Case("_sdata", &Data)
                     .Case("__start_init_task", &Task)
                     .Case("init_thread_union", &Stack)
                     .Case("__early_cpu_boot_status", &BootStatus)
                     .Case("map_kernel", &Mapper)
                     .Case("map_kernel_segment", &Segment)
                     .Default(nullptr);
    if (!Slot)
      return;
    if ((Slot == &Mapper || Slot == &Segment) && Type != 't' && Type != 'T')
      return;
    set(*Slot, Index);
  }

  void set(std::optional<size_t> &Slot, size_t Index) {
    Ambiguous |= Slot.has_value();
    Slot = Index;
  }

  std::optional<FlatRegions>
  regions(llvm::ArrayRef<uint8_t> Bytes, uint64_t Boot, bool TextOnly,
          llvm::function_ref<uint64_t(std::optional<size_t>)> offset,
          uint64_t MapperSize) const {
    const uint64_t RO = offset(TextOnly ? EndText : RodataStart);
    const uint64_t End = offset(EndInit);
    const uint64_t Last = Bytes.size() - sizeof(va_t);
    if (Ambiguous || !RO || RO >= Boot || Boot >= End || End >= Last ||
        (RO | Boot) % branch::A64PageBytes || offset(Init) != Boot ||
        offset(BootEntry) != Boot || (EndText && offset(EndText) != RO))
      return std::nullopt;
    if (TextOnly) {
      const uint64_t Start = offset(Mapper), Helper = offset(Segment);
      if (!MapperSize || Start < Boot || Start >= End ||
          MapperSize > End - Start || Helper < Boot || Helper >= End ||
          Helper == Start)
        return std::nullopt;
      auto Mapped =
          readBootMappings(Bytes, Start, MapperSize, Helper, RO, Boot);
      if (!Mapped || *Mapped->InitData < End || Mapped->Data > Last)
        return std::nullopt;
      return Mapped;
    }

    // __start_init_task and init_thread_union alias the first writable
    // page. Older scripts map all init code and data together before it.
    const uint64_t RW = offset(Task);
    if (offset(RodataEnd) <= RO || offset(RodataEnd) > Boot || RW < End ||
        RW > Last || RW != offset(Stack) || RW % branch::A64PageBytes ||
        offset(BootStatus) != Last)
      return std::nullopt;
    if (!EndText && !Data && !InitData && !EndInitCode && !EndInitData)
      return FlatRegions{RO, Boot, RW, std::nullopt};
    const uint64_t Split = offset(InitData);
    if (offset(Data) != RW || offset(EndInitData) != RW || Split < End ||
        Split >= RW || Split % branch::A64PageBytes ||
        offset(EndInitCode) != Split)
      return std::nullopt;
    return FlatRegions{RO, Boot, RW, Split};
  }
};

using NameBuffer = char[KernelNameLength + sizeof(uint64_t)];

// A short token has a full word of readable storage. The file-backed
// dictionary precedes a checked 512-byte offset table and the owned
// dictionary pads short tokens. Advance by the true length so the next
// token overwrites any extra bytes.
llvm::StringRef expandPaddedName(llvm::ArrayRef<uint8_t> Encoded,
                                 NameBuffer &Buffer, const auto &Get) {
  size_t Size = 0;
  for (uint8_t Id : Encoded) {
    const auto Token = Get(Id);
    if (Token.size() > KernelNameLength - Size)
      return {};
    if (Token.size() <= sizeof(uint64_t))
      std::memcpy(Buffer + Size, Token.data(), sizeof(uint64_t));
    else
      std::memcpy(Buffer + Size, Token.data(), Token.size());
    Size += Token.size();
  }
  return Size > 1 ? llvm::StringRef(Buffer, Size) : llvm::StringRef();
}

// The first token includes the symbol type. It may hold the whole
// name, part of a prefix or just the type byte. Classify both possible
// positions once per dictionary, before visiting the symbol stream.
struct NameToken {
  bool First;
  bool TypeOnly;
  bool Second;
  bool LocalText;
  bool EndsInD;
};

std::array<NameToken, 256> classifyTokens(const Tokens &Dictionary, bool Flat) {
  static constexpr llvm::StringLiteral Prefixes[]{
      "_",
      "account_process_tick",
      "add_sibling_node_sorted",
      "add_sit_entry",
      "alloc_pages_exact",
      "alt_cb_patch_nops",
      "amu_scale_freq_tick",
      "arch_cpu_idle",
      "arch_local_irq_enable",
      "arch_timer_check_ool_workaround",
      "arm64_notify_",
      "arm64_serror_panic",
      "arm_smccc_1_2_",
      "armpmu_free_irq",
      "binder_debug",
      "blkcg_maybe_throttle_current",
      "bpf_rcu_read_",
      "caches_clean_inval_user_pou",
      "call_break_hook",
      "check_and_switch_context",
      "check_class_changing",
      "check_usemap_section_nr",
      "clear_page",
      "collect_signal",
      "compat_blkdev_ioctl",
      "compat_ptr_ioctl",
      "compat_sock_ioctl",
      "compat_sys_call_table",
      "copy_",
      "cpu_",
      "cpuhp_report_idle_dead",
      "cpuidle_reflect",
      "cpuidle_select",
      "cpus_read_",
      "cpus_write_",
      "crc32_",
      "create_hyp_",
      "current_alloc_flags",
      "ct_idle_",
      "ct_irq_",
      "ct_kernel_",
      "ct_nmi_",
      "d",
      "efi_call_",
      "efi_reboot",
      "efi_virtmap_",
      "el0_",
      "el0t_",
      "el1_",
      "el1h_",
      "el1t_",
      "el2_",
      "el2h_",
      "el2t_",
      "elx_sync",
      "enter_vhe",
      "ext4_compat_ioctl",
      "ext4_ioctl",
      "f2fs_handle_step_decompress",
      "finalize_hyp_mode",
      "find_virt_zone",
      "finish_rcuwait",
      "finish_ret_to_",
      "finish_task_switch",
      "fixup_debug_",
      "fixup_guest_exit",
      "flush_smp_call_function_",
      "fortify_panic",
      "fpsimd_",
      "free_pages_exact",
      "free_unref_page",
      "freq_constraints_init",
      "fscrypt_get_test_dummy_key_identifier",
      "ftrace_dump",
      "get_boottime_timespec",
      "get_free_pages",
      "get_random_u64",
      "get_safe_page",
      "get_timer_map",
      "get_zeroed_page",
      "getrusage",
      "gf128mul_4k_",
      "gfp_zone",
      "gh_hypercall_msgq_",
      "gh_rm_call",
      "ghash_do_update",
      "gunyah_hypercall_msgq_",
      "gunyah_rm_call",
      "handle_cfi_failure",
      "has_spectre_bhb_fw_mitigation",
      "hibernate_el2_vectors",
      "hrtimer_cancel",
      "hrtimer_run_queues",
      "hyp_panic",
      "hyp_trace_init_events",
      "idmap_",
      "inet6_lookup_listener",
      "init_",
      "invalidate_bh_lrus_cpu",
      "invalidate_icache_range",
      "invoke_rcu_core",
      "iomap_finish_ioends",
      "ioremap_phys_range_hook",
      "iounmap_phys_range_hook",
      "ipi_setup",
      "irq_chip_",
      "irq_enter",
      "irq_get_irqchip_state",
      "irq_modify_status",
      "irq_set_irqchip_state",
      "irq_work_run",
      "irq_work_tick",
      "its_make_vpe_",
      "kallsyms_names",
      "kasan_init_hw_tags_cpu",
      "kasan_report_async",
      "kernel_neon_",
      "kfree",
      "kill_fasync",
      "kimage_vaddr",
      "kimage_voffset",
      "kretprobe_trampoline",
      "kthread_exit",
      "ktime_get",
      "kunit_try_catch_throw",
      "kvfree",
      "kvm_arch_init",
      "kvm_arch_vcpu_",
      "kvm_arm_init_debug",
      "kvm_arm_init_hyp_services",
      "kvm_arm_init_sve",
      "kvm_arm_target_impl_cpu_init",
      "kvm_arm_timer_",
      "kvm_compute_final_ctr_el0",
      "kvm_hyp_handle_",
      "kvm_hyp_init_protection",
      "kvm_init_",
      "kvm_iommu_init_hyp",
      "kvm_page_relinquish",
      "kvm_patch_physvirt_offset",
      "kvm_set_ipa_limit",
      "kvm_skip_instr32",
      "kvm_timer_",
      "kvm_update_va_mask",
      "kvm_vcpu_",
      "kvm_vgic_",
      "linux_banner",
      "local_bh_enable",
      "local_cpu_stop",
      "lock_release",
      "make_task_dead",
      "mem_cgroup_handle_over_high",
      "memstart_addr",
      "mgmt_device_found",
      "migrate_",
      "mlock_drain_local",
      "move_huge_pmd",
      "mte_",
      "mutate_to_vhe",
      "napi_disable",
      "nf_tproxy_",
      "nmi_panic_self_stop",
      "panic",
      "partition_irq_",
      "pci_fixup_device",
      "pcpu_dump_alloc_info",
      "perf_event_task_tick",
      "pkvm_destroy_hyp_vm",
      "pkvm_device_pm_",
      "pkvm_el2_mod_alloc_mod_direct",
      "pkvm_host_set_stage2_memattr",
      "pkvm_hyp_init_ptrauth",
      "pkvm_init_hyp_services",
      "pkvm_page_relinquish",
      "pkvm_pgtable_stage2_map",
      "pkvm_unmap_module_sections",
      "poly1305_",
      "polyval_mul_non4k",
      "ppp_compat_ioctl",
      "ppp_ioctl",
      "prandom_u32",
      "preempt_schedule",
      "primary_entry",
      "printk",
      "psci_0_2_get_version",
      "psci_cpu_suspend_enter",
      "pviommu_",
      "quiet_vmstat",
      "raise_ktimers_thread",
      "raise_softirq",
      "random_init_early",
      "rcu_cleanup_after_idle",
      "rcu_dynticks_eqs_",
      "rcu_eqs_",
      "rcu_idle_",
      "rcu_irq_",
      "rcu_nmi_",
      "rcu_nocb_flush_deferred_wakeup",
      "rcu_note_context_switch",
      "rcu_prepare_for_idle",
      "rcu_qs",
      "rcu_sched_clock_irq",
      "rcu_softirq_qs",
      "read_sanitised_ftr_reg",
      "read_wb_reg",
      "recalc_sigpending",
      "report_cfi_failure",
      "reserved_pg_dir",
      "rest_init",
      "ret_",
      "run_local_timers",
      "run_posix_cpu_timers",
      "rust_begin_unwind",
      "rust_helper_BUG",
      "rust_panic",
      "sched_clock",
      "sched_tick",
      "sched_ttwu_pending",
      "schedule",
      "sdei_handler_abort",
      "secondary_",
      "set_memory_",
      "set_p",
      "set_smp_ipi_range",
      "shmem_read_header",
      "sk_free",
      "skb_",
      "smccc_soc_init",
      "sme_",
      "sock_ioctl",
      "sparse_",
      "spectre_",
      "start_kernel",
      "static_key_count",
      "static_key_disable",
      "static_key_enable",
      "stext",
      "strncpy_from_user",
      "strnlen_user",
      "sun6i_r_intc_shutdown",
      "sve_",
      "swapper_pg_dir",
      "switch_to_vhe",
      "swsusp_arch_suspend_exit",
      "sync_icache_aliases",
      "synchronize_rcu",
      "sys_call_table",
      "syscore_resume",
      "task_clock_event_",
      "task_work_run",
      "tcp_tasklet_func",
      "tick_cancel_sched_timer",
      "tick_check_broadcast_expired",
      "tick_check_oneshot_broadcast_this_cpu",
      "tick_irq_enter",
      "tick_nohz_idle_",
      "tick_nohz_irq_enter",
      "timer_restore_state",
      "timer_save_state",
      "tlb_remove_table",
      "tmigr_requires_handle_remote",
      "topology_scale_freq_tick",
      "trace_cpu_idle",
      "trace_hardirqs_",
      "tramp_exit",
      "tramp_pg_dir",
      "tramp_vectors",
      "tty_compat_ioctl",
      "tty_ioctl",
      "uao_thread_",
      "ufshpb_destroy_lu",
      "update_freq_counters_refs",
      "update_process_times",
      "usercopy_abort",
      "vcpu_load",
      "vcpu_put",
      "vectors",
      "vfs_ioctl",
      "vgic_",
      "virt_efi_reset_system",
      "vmalloc_to_pfn",
      "vpanic",
      "wait_linear_map_split_to_ptes",
      "walt_ktime_clock",
      "warn_slowpath_",
      "work_pending",
      "wq_worker_waking_up",
      "write_wb_reg"};
  const auto Possible = [&](llvm::StringRef Fragment) {
    const auto Matches = [&](llvm::StringRef Prefix) {
      return Fragment.starts_with(Prefix) || Prefix.starts_with(Fragment);
    };
    return (Flat && Matches("map_kernel")) || llvm::any_of(Prefixes, Matches);
  };
  std::array<NameToken, 256> Result;
  for (size_t I = 0; I < Result.size(); ++I) {
    const auto Token = Dictionary[I];
    const bool First = Token.empty() ||
                       (llvm::StringRef("TtWwRrDdBb").contains(Token.front()) &&
                        Possible(Token.drop_front()));
    Result[I] = {First, Token.size() == 1, Possible(Token),
                 Token.starts_with("t"), Token.ends_with("d")};
  }
  return Result;
}

// Resolve the name stream against every 256th-symbol marker and the symbol
// count. Address validation below establishes the boot header's origin.
std::optional<KernelSymbols> readNames(llvm::ArrayRef<uint8_t> Bytes,
                                       const Tokens &Dictionary, size_t CountAt,
                                       size_t Markers, va_t ImageBase,
                                       Layout Format, bool Extended,
                                       std::optional<size_t> TrailingOffsets) {
  const size_t Count = readLE<uint32_t>(&Bytes[CountAt]);
  if (Count > Bytes.size() / 4)
    return std::nullopt;
  KernelSymbols Symbols;
  Symbols.MarkerWidth = Format.MarkerWidth;
  Symbols.Markers = Bytes.slice(Markers, llvm::divideCeil(Count, MarkerStride) *
                                             Format.MarkerWidth);
  struct NamedRoutine {
    std::string Name;
    size_t Index;
    std::optional<AArch64LinuxRoutineABI> ABI;
  };
  std::optional<size_t> Text, AltStart, AltEnd, BugStart, BugEnd, Banner;
  std::optional<size_t> StartText, CreateTables, EnableMMU, NopCallback;
  std::optional<size_t> JumpStart, JumpEnd, KVMExStart, KVMExEnd;
  struct Marker {
    std::optional<size_t> Index;
    bool Ambiguous = false;

    void mark(size_t I) {
      Ambiguous |= Index.has_value();
      Index = I;
    }
    explicit operator bool() const { return Index && !Ambiguous; }
  };
  std::array<Marker, 2> SyscallTables;
  Marker CFICheck, PhysvirtCallback, MaskCallback, CtrCallback;
  struct RangeMarkers {
    Marker Begin, End;
  } BTF, CFI;
  std::optional<size_t> BSSStart, BSSStop, EData, ReadOnlyStart, ReadOnlyEnd;
  std::optional<size_t> SplitStart, SplitEnd, EntryTextEnd;
  std::optional<size_t> FrameStart, FrameEnd, ExStart, ExEnd, TrampEnd;
  bool FramePI = false, FrameEndPI = false;
  const auto FlatEntry = flatBootEntry(Bytes);
  ImageMarkers Image;
  std::optional<size_t> HypPhysvirtOffset, HypStart, HypEnd;
  std::optional<size_t> KimageVoffset, MemstartAddr, HypPerCPUBase;
  std::vector<std::pair<size_t, std::string>> LinkerAddresses;
  std::vector<NamedRoutine> Routines;
  std::vector<std::pair<size_t, std::string>> ColdParts;
  std::optional<size_t> KVMHostTable, RelaStart, RelaEnd, RelrStart, RelrEnd;
  std::optional<size_t> RelocateKernel, PrimarySwitch;
  bool RelrPI = false, RelrEndPI = false;
  std::optional<size_t> HoldingPenRelease;
  std::optional<size_t> KImageSlot, InitialStack;
  bool AmbiguousRela = false;
  auto recordRela = [&](std::optional<size_t> &Slot, size_t Index) {
    if (Slot)
      AmbiguousRela = true;
    Slot = Index;
  };
  std::vector<std::pair<size_t, std::string>> HostHandlers;
  size_t Position = CountAt + Format.Alignment;
  const size_t Names = Position;
  const auto Class = classifyTokens(Dictionary, FlatEntry.has_value());
  NameBuffer Buffer;
  const auto Get = [&](uint8_t Id) { return Dictionary[Id]; };
  for (size_t I = 0; I < Count; ++I) {
    if (Position >= Markers ||
        (I % MarkerStride == 0 &&
         Symbols.marker(I / MarkerStride) != Position - Names))
      return std::nullopt;
    const auto Encoded =
        nextEncodedName(Bytes.take_front(Markers), Position, Extended);
    if (Encoded.empty())
      return std::nullopt;
    const auto &Head = Class[Encoded.front()];
    // Machine split labels are local text. Test the compressed suffix
    // before expanding a name outside the ordinary routine allowlist.
    if (Head.LocalText && Class[Encoded.back()].EndsInD) {
      llvm::StringRef Suffix = ".cold";
      for (uint8_t Token : llvm::reverse(Encoded)) {
        auto Bytes = Dictionary[Token];
        if (!Suffix.consume_back(Bytes.take_back(Suffix.size())))
          break;
        if (Suffix.empty()) {
          if (auto Name = expandPaddedName(Encoded, Buffer, Get); !Name.empty())
            ColdParts.emplace_back(I, Name.drop_front().str());
          break;
        }
      }
    }
    if (!Head.First ||
        (Head.TypeOnly && Encoded.size() > 1 && !Class[Encoded[1]].Second))
      continue;
    const auto Name = expandPaddedName(Encoded, Buffer, Get);
    if (Name.empty())
      continue;
    const auto Symbol = Name.drop_front();
    const char Type = Name.front();
    // Local BSS contributes only the PI page-table labels.
    if (Type == 'b' && !Symbol.starts_with("__pi_init_"))
      continue;
    if (Type == 'T' || Type == 'R') {
      if (Symbol == "__start___kvm_ex_table")
        KVMExStart = KVMExStart ? Count : I;
      else if (Symbol == "__stop___kvm_ex_table")
        KVMExEnd = KVMExEnd ? Count : I;
    }
    if (Type == 'T' && Symbol == "__split_text_start")
      SplitStart = SplitStart ? Count : I;
    if (Type == 'T' && Symbol == "__split_text_end")
      SplitEnd = SplitEnd ? Count : I;
    if (Type == 'T' && Symbol == "__entry_text_end")
      EntryTextEnd = EntryTextEnd ? Count : I;
    // A linker assignment inherits the preceding output section's type.
    // The page directories follow either data or executable trampoline text.
    if ((llvm::StringRef("TDRB").contains(Type) && isLinkerAddress(Symbol)) ||
        (llvm::StringRef("trdb").contains(Type) &&
         Symbol.starts_with("__pi_") &&
         (isInitPageTable(Symbol) || Symbol == "__pi___eh_frame_start" ||
          Symbol == "__pi___eh_frame_end")) ||
        ((Type == 'T' || Type == 't') && isVectorTable(Symbol)))
      LinkerAddresses.emplace_back(I, Symbol.str());
    if (Type == 'T' && Symbol == "kimage_vaddr")
      KImageSlot = KImageSlot ? Count : I;
    if ((Type == 'D' || Type == 'd') && Symbol == "init_thread_union")
      InitialStack = InitialStack ? Count : I;
    if (Type == 'B' && Symbol == "__bss_stop")
      BSSStop = I;
    if (Type == 'B' && Symbol == "__bss_start")
      BSSStart = I;
    if (Symbol == "_etext")
      Image.set(Image.EndText, I);
    // EFI Images already describe their segments. Their PI code still
    // refers to the linker boundaries inside the writable section.
    if (FlatEntry || ((Symbol.starts_with("__init") || Symbol == "_sdata") &&
                      llvm::StringRef("TDRB").contains(Type)))
      Image.record(Symbol, Type, I);
    else if (Type == 'D' && Symbol == "init_thread_union" &&
             Format.Alignment == Wide.Alignment)
      Image.set(Image.Stack, I);
    else if (Type == 'T' && Symbol == "_sinittext")
      Image.set(Image.Init, I);
    else if (Type == 'T' && Symbol == "_einittext")
      Image.set(Image.EndInit, I);
    if (llvm::StringRef("TtWw").contains(Type)) {
      if (Symbol == "_text")
        Text = I;
      else if (Symbol == "_stext")
        StartText = I;
      else if (Symbol == "__entry_tramp_text_end")
        TrampEnd = TrampEnd ? Count : I;
      else if (Type == 'T' && Symbol == "__cfi_jt_start")
        CFI.Begin.mark(I);
      else if (Type == 'T' && Symbol == "__cfi_jt_end")
        CFI.End.mark(I);
      else if (Type == 'T' && Symbol == "__cfi_check")
        CFICheck.mark(I);
      else if (Symbol == "primary_entry" || Symbol == "stext")
        Image.set(Image.BootEntry, I);
      else if (Symbol == "__create_page_tables")
        CreateTables = I;
      else if (Symbol == "__enable_mmu")
        EnableMMU = I;
      else if (Symbol == "__relocate_kernel")
        recordRela(RelocateKernel, I);
      else if (Symbol == "__primary_switch")
        PrimarySwitch = PrimarySwitch ? Count : I;
      else if (Type == 'T' && Symbol == "alt_cb_patch_nops")
        NopCallback = I;
      else if (Type == 'T' && Symbol == "kvm_patch_physvirt_offset")
        PhysvirtCallback.mark(I);
      else if (Symbol == "report_cfi_failure")
        Symbols.HasCFIFailureHandler = true;
      else if (Type == 'T' && Symbol == "kvm_update_va_mask")
        MaskCallback.mark(I);
      else if (Type == 'T' && Symbol == "kvm_compute_final_ctr_el0")
        CtrCallback.mark(I);
      if (Symbol.starts_with("__kvm_nvhe_handle___") ||
          Symbol == "__kvm_nvhe___kvm_hyp_init")
        HostHandlers.emplace_back(I, Symbol.str());
      if (auto ABI = routineABI(Symbol)) {
        // A terminal kernel contract belongs to its public definition.
        // A private or weak homonym can be an ordinary returning routine.
        // Compiler runtime failures are terminal wherever they are defined.
        if (Type == 'T' || libc::isNoReturnWhereverDefined(Symbol) ||
            !aarch64LinuxNoReturnRoutine(*ABI))
          Routines.push_back({Symbol.str(), I, *ABI});
      } else if (Symbol.starts_with("poly1305_") &&
                 Type ==
                     ((Symbol == "poly1305_mult" || Symbol == "poly1305_splat")
                          ? 't'
                          : 'T'))
        Routines.push_back({Symbol.str(), I, std::nullopt});
      else if ((Type == 'T' &&
                (Symbol == "primary_entry" || smcccBankABI(Symbol) ||
                 isEL2VectorTable(Symbol) || isFirmwareEntryCandidate(Symbol) ||
                 Symbol == "secondary_holding_pen" || isKPTIEntry(Symbol) ||
                 Symbol == "__kvm_nvhe___host_exit" ||
                 Symbol == "__kvm_nvhe___hyp_do_panic" ||
                 Symbol == "dummy_tramp" ||
                 Symbol == "__hyp_idmap_text_start" ||
                 Symbol == "__kvm_nvhe___pkvm_init_switch_pgd" ||
                 Symbol == "__guest_exit_restore_elr_and_panic" ||
                 Symbol == "__kvm_nvhe___guest_exit_restore_elr_and_panic")) ||
               ((Type == 'T' || Type == 't') &&
                (isEL1VectorTable(Symbol) || Symbol == "tramp_exit" ||
                 Symbol == "ret_to_kernel" || el1HandlerSlot(Symbol))) ||
               (Type == 't' &&
                (Symbol == "__secondary_too_slow" ||
                 Symbol == "__no_granule_support" ||
                 isStubContinuation(Symbol) || isEL2InvalidVector(Symbol))) ||
               libc::isLinuxKernelNoReturnName(Symbol, Type == 'T') ||
               ((Symbol.starts_with("_R") || Symbol.starts_with("_ZN") ||
                 Symbol == "rust_begin_unwind" || Symbol == "rust_panic") &&
                libc::isNoReturnFunction(Symbol)))
        // Boot, hyp and SMCCC register contexts need byte and range evidence.
        // A flat Image has no ELF symbol table. Publish the exact spelling
        // so indexed and single-call lookups use the same contract.
        Routines.push_back({Symbol.str(), I, std::nullopt});
    } else if (Type == 'R' || Type == 'r' || Type == 'D' || Type == 'd') {
      if (Symbol == "__start___ex_table")
        ExStart = ExStart ? Count : I;
      else if (Symbol == "__stop___ex_table")
        ExEnd = ExEnd ? Count : I;
      else if (Symbol == "__eh_frame_start" ||
               Symbol == "__pi___eh_frame_start") {
        FrameStart = FrameStart ? Count : I;
        FramePI = Symbol.starts_with("__pi_");
      } else if (Symbol == "__eh_frame_end" ||
                 Symbol == "__pi___eh_frame_end") {
        FrameEnd = FrameEnd ? Count : I;
        FrameEndPI = Symbol.starts_with("__pi_");
      } else if (Symbol == "__alt_instructions")
        AltStart = I;
      else if (Symbol == "__alt_instructions_end")
        AltEnd = I;
      else if (Symbol == "__start___bug_table")
        BugStart = I;
      else if (Symbol == "__stop___bug_table")
        BugEnd = I;
      else if (Symbol == "__start___jump_table")
        JumpStart = I;
      else if (Symbol == "__stop___jump_table")
        JumpEnd = I;
      else if (Type == 'R' && Symbol == "__start_BTF")
        BTF.Begin.mark(I);
      else if (Type == 'R' && Symbol == "__stop_BTF")
        BTF.End.mark(I);
      else if ((Type == 'R' || Type == 'D') && Symbol == "sys_call_table")
        SyscallTables[0].mark(I);
      else if ((Type == 'R' || Type == 'D') &&
               Symbol == "compat_sys_call_table")
        SyscallTables[1].mark(I);
      else if (Symbol == "__start_ro_after_init")
        ReadOnlyStart = I;
      else if (Symbol == "__end_ro_after_init")
        ReadOnlyEnd = I;
      else if (Symbol == "__start_rodata")
        Image.set(Image.RodataStart, I);
      else if (Symbol == "__end_rodata")
        Image.set(Image.RodataEnd, I);
      else if (Type == 'D' && Symbol == "__kvm_nvhe_hyp_physvirt_offset")
        HypPhysvirtOffset = I;
      else if (Type == 'D' && Symbol == "kimage_voffset")
        KimageVoffset = KimageVoffset ? Count : I;
      else if (Type == 'D' && Symbol == "memstart_addr")
        MemstartAddr = MemstartAddr ? Count : I;
      else if (Type == 'D' && Symbol == "__kvm_nvhe_kvm_arm_hyp_percpu_base")
        HypPerCPUBase = HypPerCPUBase ? Count : I;
      else if (Type == 'D' && Symbol == "__hyp_rodata_start")
        HypStart = I;
      else if (Type == 'D' && Symbol == "__hyp_rodata_end")
        HypEnd = I;
      else if (Symbol == "__bss_start")
        BSSStart = I;
      else if (Symbol == "_edata")
        EData = I;
      else if (Symbol == "linux_banner")
        Banner = I;
      else if (Type == 'D' && Symbol == "secondary_holding_pen_release")
        HoldingPenRelease = HoldingPenRelease ? Count : I;
      else if (Symbol == "__kvm_nvhe_host_hcall")
        KVMHostTable = I;
      else if (Symbol == "__pi_rela_start" || Symbol == "__rela_start")
        recordRela(RelaStart, I);
      else if (Symbol == "__pi_rela_end" || Symbol == "__rela_end")
        recordRela(RelaEnd, I);
      else if (Symbol == "__pi_relr_start" || Symbol == "__relr_start") {
        RelrStart = RelrStart ? Count : I;
        RelrPI = Symbol.starts_with("__pi_");
      } else if (Symbol == "__pi_relr_end" || Symbol == "__relr_end") {
        RelrEnd = RelrEnd ? Count : I;
        RelrEndPI = Symbol.starts_with("__pi_");
      }
    }
  }
  if ((!Text && (!StartText || !Image.EndText)) ||
      llvm::alignTo(Position, Format.Alignment) != Markers ||
      !llvm::all_of(Bytes.slice(Position, Markers - Position),
                    [](uint8_t B) { return B == 0; }))
    return std::nullopt;

  using Encoding = KernelSymbols::Encoding;
  const size_t Alignment = Format.Alignment;
  const size_t OffsetBytes = llvm::alignTo(Count * 4, Alignment);
  const size_t Anchor = Text ? *Text : *StartText;
  const auto setAddresses = [&](Encoding Kind) {
    Symbols.Addresses = Kind;
    Symbols.RelativeBaseField.reset();
    Symbols.RelativeBase = 0;
    Symbols.LinkText = 0;
    if (Kind == Encoding::PCRelative) {
      // Each signed offset is relative to its own word. The following
      // name index is part of the compact format, with no base pointer.
      const auto Table = Bytes.drop_front(*TrailingOffsets);
      if (OffsetBytes > Table.size() ||
          !validNameIndex(Table.drop_front(OffsetBytes), Count))
        return false;
      Symbols.Offsets = Table.take_front(OffsetBytes);
      Symbols.RelativeBase = *TrailingOffsets;
    } else if (Kind == Encoding::Absolute) {
      const size_t Size = llvm::alignTo(Count * 8, Alignment);
      if (Size > CountAt)
        return false;
      Symbols.Offsets = Bytes.slice(CountAt - Size, Count * 8);
      if (Alignment == Wide.Alignment && Text && Image.BootEntry &&
          !Symbols.linkedAddress(*Text) &&
          !readRelocatedAddresses(Symbols, Bytes, CountAt - Size, *Text,
                                  *Image.BootEntry))
        return false;
    } else {
      size_t Begin;
      if (TrailingOffsets) {
        Begin = *TrailingOffsets;
        if (OffsetBytes > Bytes.size() - Begin ||
            Bytes.size() - Begin - OffsetBytes < 8)
          return false;
        Symbols.RelativeBaseField = Begin + OffsetBytes;
      } else {
        if (OffsetBytes > CountAt - Alignment)
          return false;
        Symbols.RelativeBaseField = CountAt - Alignment;
        Begin = *Symbols.RelativeBaseField - OffsetBytes;
      }
      Symbols.Offsets = Bytes.slice(Begin, Count * 4);
      Symbols.RelativeBase =
          readLE<uint64_t>(&Bytes[*Symbols.RelativeBaseField]);
      if (readLE<int32_t>(&Symbols.Offsets[Anchor * 4]) < 0)
        Symbols.Addresses = Encoding::AbsolutePerCPU;
    }
    const va_t Origin = Symbols.linkedAddress(Anchor);
    if (Origin % 4096 || (Text && Kind == Encoding::PCRelative && Origin))
      return false;
    if (Text)
      Symbols.LinkText = Origin;
    else if (!recoverTextOrigin(Symbols, Bytes, *StartText, *Image.EndText,
                                Image.BootEntry, Banner))
      return false;

    va_t Previous = 0;
    for (size_t I = 0; I < Count; ++I) {
      const va_t Linked = Symbols.linkedAddress(I);
      if (Linked < Previous ||
          (Kind == Encoding::PCRelative && !llvm::isUInt<32>(Linked)) ||
          (Symbols.RelativeBaseField && Linked < Symbols.RelativeBase &&
           !(Symbols.Addresses == Encoding::AbsolutePerCPU &&
             readLE<int32_t>(&Symbols.Offsets[I * 4]) >= 0)))
        return false;
      Previous = Linked;
    }
    // On a short absolute table, the entire candidate relative array
    // can fit in the zero padding before it. Only a real span proves
    // that layout. Standard writers can also put the table at the end.
    return (Kind != Encoding::Absolute && Alignment != Wide.Alignment) ||
           Previous > Symbols.LinkText;
  };
  if (Alignment == Compact.Alignment) {
    if (!setAddresses(Encoding::PCRelative))
      return std::nullopt;
  } else if (!setAddresses(Encoding::Relative) &&
             (TrailingOffsets || !setAddresses(Encoding::Absolute))) {
    return std::nullopt;
  }
  Symbols.Names = Bytes.slice(Names, Position - Names);
  Symbols.Tokens = Dictionary;
  Symbols.ImageBase = ImageBase;
  Symbols.ExtendedNameLengths = Extended;
  const auto imageOffset = [&](size_t I) -> std::optional<uint64_t> {
    const va_t Linked = Symbols.linkedAddress(I);
    if (Linked < Symbols.LinkText ||
        (Symbols.Addresses == Encoding::AbsolutePerCPU &&
         readLE<int32_t>(&Symbols.Offsets[I * 4]) >= 0))
      return std::nullopt;
    return Linked - Symbols.LinkText;
  };
  const auto address = [&](size_t I) -> std::optional<va_t> {
    const auto At = imageOffset(I);
    if (!At || *At > Bytes.size() || *At > InvalidVA - ImageBase)
      return std::nullopt;
    return ImageBase + *At;
  };
  if (ReadOnlyStart)
    Symbols.ReadOnlyStart = address(*ReadOnlyStart);
  if (ReadOnlyEnd)
    Symbols.ReadOnlyEnd = address(*ReadOnlyEnd);
  // The linker can align _edata and BSS beyond the file-backed bytes.
  const auto virtualAddress =
      [&](std::optional<size_t> Index) -> std::optional<va_t> {
    if (Index)
      if (const auto At = imageOffset(*Index);
          At && *At < InvalidVA - ImageBase)
        return ImageBase + *At;
    return std::nullopt;
  };
  for (auto &[Index, Name] : LinkerAddresses)
    if (const auto Address = virtualAddress(Index))
      Symbols.LinkerAddresses.emplace_back(*Address, std::move(Name));
  // In older EFI Images the initial thread union leads RW_DATA_SECTION.
  // Retain a unique boundary for execution when PE combines code and data.
  // https://github.com/torvalds/linux/blob/v3.18/include/asm-generic/vmlinux.lds.h
  if (!FlatEntry && !Image.Ambiguous && Image.Stack && Image.Init &&
      Image.EndInit && Image.BootEntry &&
      Symbols.Addresses == Encoding::Absolute &&
      llvm::toStringRef(Bytes).starts_with("MZ"))
    if (auto Stack = address(*Image.Stack))
      Symbols.LinkerAddresses.emplace_back(*Stack, "init_thread_union");
  Symbols.EData = virtualAddress(EData);
  Symbols.BSSStart = virtualAddress(BSSStart);
  Symbols.BSSStop = virtualAddress(BSSStop);
  if (AltStart)
    Symbols.Alternatives = address(*AltStart);
  if (AltEnd)
    Symbols.AlternativesEnd = address(*AltEnd);
  if (BugStart)
    Symbols.BugTable = address(*BugStart);
  if (BugEnd)
    Symbols.BugTableEnd = address(*BugEnd);
  if (KVMExStart && KVMExEnd && *KVMExStart < *KVMExEnd && *KVMExEnd < Count) {
    Symbols.KVMExStart = address(*KVMExStart);
    Symbols.KVMExEnd = address(*KVMExEnd);
  }
  const auto interval =
      [&](std::optional<size_t> First,
          std::optional<size_t> Last) -> std::pair<va_t, va_t> {
    if (!First || !Last || *First >= *Last || *Last >= Count)
      return {};
    auto Begin = address(*First), End = address(*Last);
    if (!Begin || !End || *Begin >= *End)
      return {};
    return {*Begin, *End};
  };
  const auto [Packed, End] = interval(RelrStart, RelrEnd);
  if (RelrPI == RelrEndPI && Packed && !((Packed | End) % 8)) {
    Symbols.LinkerAddresses.emplace_back(Packed, RelrPI ? "__pi_relr_start"
                                                        : "__relr_start");
    Symbols.LinkerAddresses.emplace_back(End, RelrPI ? "__pi_relr_end"
                                                     : "__relr_end");
  }
  Symbols.SplitText = interval(SplitStart, SplitEnd);
  // Unlike an inferred RW mapping, two coincident pairs of linker
  // assignments identify exact, externally addressable boundaries.
  if (!Image.Ambiguous) {
    const auto Data = interval(Image.InitData, Image.EndInitData);
    if (Data.first > ImageBase &&
        (Data.first | Data.second) % branch::A64PageBytes == 0 &&
        Data == interval(Image.EndInitCode, Image.Data))
      Symbols.InitData = Data;
  }
  Symbols.ExceptionTable = interval(ExStart, ExEnd);
  Symbols.FixupText = interval(TrampEnd, Image.EndText);
  if (FramePI == FrameEndPI)
    Symbols.EHFrame = interval(FrameStart, FrameEnd);
  if (JumpStart)
    Symbols.JumpTable = address(*JumpStart);
  if (JumpEnd)
    Symbols.JumpTableEnd = address(*JumpEnd);
  if (Banner)
    Symbols.VersionBanner = address(*Banner);
  Symbols.TextOnly = !Text && !Banner && !EData && !Image.RodataStart &&
                     !Image.RodataEnd && !BugStart && !BugEnd;
  if (Image.RodataStart && Image.RodataEnd) {
    Symbols.RodataStart = address(*Image.RodataStart);
    Symbols.RodataEnd = address(*Image.RodataEnd);
  } else if (!FlatEntry && Symbols.TextOnly && !Image.Ambiguous &&
             Image.EndText && Image.Init && Image.EndInit && Image.BootEntry) {
    // An EFI .text section also contains the RO/NX interval between
    // _etext and the beginning of init text. The boot header's branch,
    // checked by recoverTextOrigin, can enter *inside* that init section.
    auto RO = address(*Image.EndText), Init = address(*Image.Init);
    auto End = address(*Image.EndInit), Entry = address(*Image.BootEntry);
    if (RO && Init && End && Entry && *RO < *Init && *Init <= *Entry &&
        *Entry < *End && !((*RO | *Init) % branch::A64PageBytes)) {
      Symbols.RodataStart = RO;
      Symbols.RodataEnd = Init;
    }
  }
  const auto range = [&](const RangeMarkers &M) -> std::pair<va_t, va_t> {
    if (!M.Begin || !M.End)
      return {};
    const auto Begin = address(*M.Begin.Index), End = address(*M.End.Index);
    if (!Begin || !End || *Begin >= *End)
      return {};
    return {*Begin, *End};
  };
  Symbols.BTF = range(BTF);
  Symbols.HasBTFLabel = BTF.Begin.Index || BTF.End.Index;
  Symbols.CFIJumpTable = range(CFI);
  const auto bounds = [&](size_t I) -> std::pair<va_t, uint64_t> {
    const auto Begin = address(I);
    if (!Begin)
      return {InvalidVA, 0};
    size_t Next = I + 1;
    while (Next < Count &&
           Symbols.linkedAddress(Next) == Symbols.linkedAddress(I))
      ++Next;
    const auto End = Next < Count ? address(Next) : std::nullopt;
    return {*Begin, End && *End > *Begin ? *End - *Begin : 0};
  };
  if (HoldingPenRelease && *HoldingPenRelease < Count) {
    const auto [At, Size] = bounds(*HoldingPenRelease);
    if (Size >= 8)
      Symbols.HoldingPenRelease = At;
  }
  if (!AmbiguousRela && RelaStart && RelaEnd) {
    Symbols.RelaStart = address(*RelaStart);
    Symbols.RelaEnd = address(*RelaEnd);
  } else if (!AmbiguousRela && !RelaStart && !RelaEnd && RelocateKernel &&
             Symbols.TextOnly && Symbols.RelativeBaseField) {
    // Without KALLSYMS_ALL the two data labels are absent. In head.S
    // __relocate_kernel loads __rela_start and __rela_end into X9 and X10
    // immediately after the optional BTI. Never scan for a table by type.
    const auto [At, Length] = bounds(*RelocateKernel);
    if (Length >= 16) {
      auto PC = At - ImageBase;
      const auto Word = [&](uint64_t Offset) {
        return readLE<uint32_t>(Bytes.data() + PC + Offset);
      };
      if (Word(0) == aarch64::kBTI_C && Length >= 20)
        PC += 4;
      auto Begin = bootDataAddress(Word(0), Word(4), PC, 9);
      auto End = bootDataAddress(Word(8), Word(12), PC + 8, 10);
      if (Begin && End && *Begin % 8 == 0 && *Begin < *End &&
          *End <= Bytes.size() && *End <= InvalidVA - ImageBase &&
          (*End - *Begin) % 24 == 0) {
        Symbols.RelaStart = ImageBase + *Begin;
        Symbols.RelaEnd = ImageBase + *End;
      }
    }
  }
  if (!AmbiguousRela && !RelaStart && !RelaEnd && !Symbols.RelaStart &&
      !Symbols.TextOnly &&
      (RelocateKernel || (PrimarySwitch && *PrimarySwitch < Count))) {
    const auto [At, Length] =
        bounds(RelocateKernel ? *RelocateKernel : *PrimarySwitch);
    if (At >= ImageBase && At != InvalidVA &&
        readLegacyBootRelocations(Symbols, Bytes, At - ImageBase, Length) &&
        KImageSlot && *KImageSlot < Count) {
      // kimage_vaddr can coincide with __hyp_text_end. The public linker
      // map retains one label per address, so keep this evidence separately.
      auto Slot = address(*KImageSlot);
      if (Slot && *Slot % 8 == 0 && Bytes.size() - (*Slot - ImageBase) >= 8)
        Symbols.LegacyBoot =
            AArch64LinuxLegacyBoot{*Slot, InitialStack && *InitialStack < Count
                                              ? address(*InitialStack)
                                              : std::nullopt};
    }
  }
  for (size_t I = 0; I != SyscallTables.size(); ++I)
    if (SyscallTables[I])
      Symbols.SyscallTables[I] = bounds(*SyscallTables[I].Index);
  if (CFICheck)
    Symbols.CFICheck = bounds(*CFICheck.Index);
  if (NopCallback)
    Symbols.NopCallback = bounds(*NopCallback);
  if (PhysvirtCallback)
    Symbols.PhysvirtCallback = bounds(*PhysvirtCallback.Index);
  if (MaskCallback)
    Symbols.MaskCallback = bounds(*MaskCallback.Index);
  if (CtrCallback)
    Symbols.CtrCallback = bounds(*CtrCallback.Index);
  if (EnableMMU) {
    va_t Create = InvalidVA;
    if (CreateTables)
      if (const auto [At, Len] = bounds(*CreateTables); Len >= 8)
        Create = At;
    const auto [Enable, Size] = bounds(*EnableMMU);
    readBootPageTables(Symbols, Bytes, Create, Enable, Size);
    if (FlatEntry && Size &&
        endsAtBootStatus(Bytes, Enable - ImageBase, Size)) {
      const auto offset = [&](std::optional<size_t> Index) {
        return Index ? imageOffset(*Index).value_or(InvalidVA) : InvalidVA;
      };
      Symbols.Regions =
          Image.regions(Bytes, *FlatEntry, Symbols.TextOnly, offset,
                        Image.Mapper ? bounds(*Image.Mapper).second : 0);
    }
  }
  if (HypPerCPUBase && *HypPerCPUBase < Count && KimageVoffset &&
      *KimageVoffset < Count && MemstartAddr && *MemstartAddr < Count)
    Symbols.HypAlias = {bounds(*KimageVoffset), bounds(*MemstartAddr),
                        bounds(*HypPerCPUBase)};
  if (HypPhysvirtOffset) {
    if (const auto [Addr, Size] = bounds(*HypPhysvirtOffset); Size == 8)
      Symbols.HypPhysvirtOffset = Addr;
  } else if (HypStart && HypEnd) {
    // Older kallsyms excludes the whole __kvm_nvhe_ namespace. Only
    // adjacent, file-backed section bounds establish an anonymous range.
    const auto [Begin, Size] = bounds(*HypStart);
    if (Size && address(*HypEnd) == Begin + Size)
      Symbols.UnnamedHypROData = {Begin, Begin + Size};
  }
  if (KVMHostTable) {
    const auto [Addr, Size] = bounds(*KVMHostTable);
    if (Size)
      Symbols.KVMHostTable = Symbol{"__kvm_nvhe_host_hcall", Addr, Size};
    for (auto &[Index, Name] : HostHandlers)
      if (const auto [Entry, Size] = bounds(Index); Entry != InvalidVA)
        Symbols.KVMHostHandlers.push_back({std::move(Name), Entry, Size, true});
  }
  for (auto &[Index, Name] : ColdParts) {
    // The first .text.split label may share its address with both
    // adjoining linker limits. Any other alias could be a callable entry.
    size_t First = Index, After = Index + 1;
    if (Symbols.SplitText.first < Symbols.SplitText.second &&
        address(Index) == Symbols.SplitText.first) {
      while (First && (First - 1 == SplitStart || First - 1 == EntryTextEnd))
        --First;
      while (After == SplitStart || After == EntryTextEnd)
        ++After;
    }
    const auto PC = Symbols.linkedAddress(Index);
    if ((First && Symbols.linkedAddress(First - 1) == PC) ||
        (After < Count && Symbols.linkedAddress(After) == PC))
      continue;
    if (const auto [Entry, Size] = bounds(Index); Size && Entry != InvalidVA)
      Symbols.ColdParts.push_back({std::move(Name), Entry, Size});
  }
  Symbols.Routines.reserve(Routines.size());
  for (auto &Routine : Routines) {
    if (const auto [Entry, Size] = bounds(Routine.Index); Entry != InvalidVA) {
      // The fixed FPSIMD restore has the same binding requirement as the
      // versioned vector macros, but needs no optional-argument matching.
      if (Routine.ABI &&
          (hasVectorABIVariants(*Routine.ABI) ||
           *Routine.ABI == AArch64LinuxRoutineABI::SVELoadFromFPSIMD) &&
          !Symbols.soleTextLabel(Entry, Routine.Name, /*RequireGlobal=*/true))
        continue;
      Symbols.Routines.push_back(
          {std::move(Routine.Name), Entry, Size, Routine.ABI});
    }
  }
  return Symbols;
}

std::optional<KernelSymbols> readMarkers(llvm::ArrayRef<uint8_t> Bytes,
                                         size_t Limit, const Tokens &Dictionary,
                                         va_t ImageBase, size_t TokenIndexEnd,
                                         Layout Format,
                                         size_t SequenceBytes = 0) {
  const size_t Alignment = Format.Alignment;
  const size_t LegacyNameBytes = MarkerStride * 256 + 2 * Alignment - 1;
  for (auto [At, Start, BeforeGroup] :
       nameTables(Bytes, Limit, Format, SequenceBytes)) {
    const size_t Count = readLE<uint32_t>(&Bytes[At]);
    if (Alignment == Compact.Alignment) {
      if (auto Found = readNames(Bytes, Dictionary, At, Start, ImageBase,
                                 Format, /*Extended=*/true, TokenIndexEnd))
        return Found;
      continue;
    }
    if (SequenceBytes) {
      if (llvm::alignTo(3 * Count, Alignment) != SequenceBytes)
        continue;
    } else {
      const auto HasSpan = [Count](const KernelSymbols &Symbols) {
        return Symbols.linkedAddress(0) != Symbols.linkedAddress(Count - 1);
      };
      std::optional<KernelSymbols> Legacy;
      if (BeforeGroup - At <= LegacyNameBytes) {
        Legacy = readNames(Bytes, Dictionary, At, Start, ImageBase, Format,
                           /*Extended=*/false, std::nullopt);
        if (Legacy && (Count == 1 || HasSpan(*Legacy)))
          return Legacy;
      }
      if (Alignment == Wide.Alignment)
        continue;
      // Padding before a modern name stream may look like an entire
      // legacy table of aliases. Prefer a real span after the token index.
      if (auto Found =
              readNames(Bytes, Dictionary, At, Start, ImageBase, Format,
                        /*Extended=*/true, TokenIndexEnd);
          Found && (!Legacy || HasSpan(*Found)))
        return Found;
      if (Legacy)
        return Legacy;
    }
    if (auto Found = readNames(Bytes, Dictionary, At, Start, ImageBase, Format,
                               /*Extended=*/true, std::nullopt))
      return Found;
  }
  return std::nullopt;
}

// Some kallsyms writers place kallsyms_seqs_of_names between the markers
// and the token dictionary. Each address-order index occupies three bytes.
// A full marker group therefore ends on an eight-byte boundary, so the padded
// sequence size determines the exact number of markers.
std::optional<KernelSymbols> readIndexedNames(llvm::ArrayRef<uint8_t> Bytes,
                                              size_t TokenTable,
                                              const Tokens &Dictionary,
                                              va_t ImageBase,
                                              size_t TokenIndexEnd) {
  std::optional<KernelSymbols> Found;
  visitNameIndices(
      Bytes, TokenTable, Standard.Alignment, [&](size_t Sequence, size_t Size) {
        Found = readMarkers(Bytes, Sequence, Dictionary, ImageBase,
                            TokenIndexEnd, Standard, Size);
        if (!Found)
          return false;
        if (validPaddedIndex(Bytes.slice(Sequence, Size), Found->count()))
          return true;
        Found.reset();
        return false;
      });
  return Found;
}

} // namespace

size_t KernelSymbols::count() const {
  return Offsets.size() / (Addresses == Encoding::Absolute ? 8 : 4);
}

size_t KernelSymbols::marker(size_t Group) const {
  const auto *At = &Markers[Group * MarkerWidth];
  return MarkerWidth == 8 ? readLE<uint64_t>(At) : readLE<uint32_t>(At);
}

va_t KernelSymbols::linkedAddress(size_t Index) const {
  if (Addresses == Encoding::Absolute)
    return RelocatedAddresses.empty() ? readLE<uint64_t>(&Offsets[Index * 8])
                                      : RelocatedAddresses[Index];
  const uint32_t Word = readLE<uint32_t>(&Offsets[Index * 4]);
  if (Addresses == Encoding::PCRelative)
    return RelativeBase + Index * 4 + int32_t(Word);
  if (Addresses == Encoding::AbsolutePerCPU)
    return int32_t(Word) >= 0 ? Word : RelativeBase + ~Word;
  return RelativeBase + Word;
}

KernelTextNames::KernelTextNames(const KernelSymbols &Symbols)
    : LegacyBoot(Symbols.LegacyBoot), Extended(Symbols.ExtendedNameLengths) {
  static_assert(KernelNameLength < UINT16_MAX);
  for (size_t I = 0; I < Dictionary.size(); ++I) {
    // A longer token cannot belong to a valid name. Retain the first
    // excess byte so it still causes rejection.
    const auto Word = Symbols.Tokens[I].take_front(KernelNameLength + 1);
    Lengths[I] = static_cast<uint16_t>(Word.size());
    auto &T = Dictionary[I];
    if (Word.size() <= sizeof(T.Bytes)) {
      llvm::copy(Word, T.Bytes);
    } else {
      T.Offset = LongTokens.size();
      LongTokens.append(Word.begin(), Word.end());
    }
  }
}

auto KernelTextNames::tokenReader() const {
  return [this](uint8_t Id) {
    const auto &T = Dictionary[Id];
    const auto Size = Lengths[Id];
    const char *Data =
        Size <= sizeof(T.Bytes) ? T.Bytes : LongTokens.data() + T.Offset;
    return llvm::StringRef(Data, Size);
  };
}

void KernelTextNames::append(va_t Limit, va_t Bound,
                             llvm::ArrayRef<uint8_t> Group) {
  Encoded.insert(Encoded.end(), Group.begin(), Group.end());
  Ends.push_back({Limit, Bound, Encoded.size()});
}

// Section labels can share a group with a callable entry. They cannot name
// the routine themselves or certify that spelling in a literal signature.
static bool isTextBoundary(llvm::StringRef Name) {
  return isLinkerAddress(Name) || Name == "__irqentry_text_start" ||
         Name == "__exittext_begin" || Name == "__cfi_jt_start" ||
         Name == "__cfi_jt_end" || Name == "__split_text_start" ||
         Name == "__split_text_end" || Name == "__entry_text_end" ||
         Name == "efi_header_end";
}

void visitTextLabels(const AArch64LinuxKernelMetadata &Kernel,
                     llvm::function_ref<void(va_t, llvm::StringRef)> Visit) {
  if (Kernel.EmbeddedTextNames)
    Kernel.EmbeddedTextNames->visit(Kernel.EmbeddedTextStarts, Visit);
}

bool KernelTextNames::fits(size_t Index, va_t Address, uint64_t Length) const {
  return !boundedGroup(Index, Address, Length, /*Discovered=*/false).empty();
}

template <typename Predicate>
bool KernelTextNames::visitNames(size_t Index, Predicate Match) const {
  const size_t End = Ends[Index].End;
  const size_t Start = Index ? Ends[Index - 1].End : 0;
  size_t Pos = Start;
  const auto Bytes = llvm::ArrayRef(Encoded).take_front(End);
  NameBuffer Buffer;
  while (Pos < End) {
    const bool First = Pos == Start;
    const auto Name = expandPaddedName(nextEncodedName(Bytes, Pos, Extended),
                                       Buffer, tokenReader());
    if (Match(Name, First && Pos == End))
      return true;
  }
  return false;
}

void KernelTextNames::visit(
    llvm::ArrayRef<va_t> Starts,
    llvm::function_ref<void(va_t, llvm::StringRef)> Visit) const {
  for (auto [Index, Address] : llvm::enumerate(Starts))
    anyTextName(Index, [&](llvm::StringRef Spelling) {
      Visit(Address, Spelling.drop_front());
      return false;
    });
}

llvm::ArrayRef<uint8_t> KernelTextNames::boundedGroup(size_t Index,
                                                      va_t Address,
                                                      uint64_t Length,
                                                      bool Discovered) const {
  const auto [Limit, Bound, End] = Ends[Index];
  if (Bound != InvalidVA && (Bound <= Address || Length > Bound - Address))
    return {};
  // The following label rules out a crossing, not padding before it.
  // A final label without an upper bound cannot establish an interval.
  if (!Discovered && Length &&
      (Limit <= Address || Limit == InvalidVA || Length > Limit - Address))
    return {};
  const size_t Begin = Index ? Ends[Index - 1].End : 0;
  return llvm::ArrayRef(Encoded).slice(Begin, End - Begin);
}

std::string boundedTextLabel(const AArch64LinuxKernelMetadata &Kernel,
                             va_t Address, uint64_t Length, bool AllowLocal) {
  if (!Kernel.EmbeddedTextNames || !Length)
    return {};
  const auto &Starts = Kernel.EmbeddedTextStarts;
  const auto It = llvm::lower_bound(Starts, Address);
  if (It == Starts.end() || *It != Address)
    return {};
  return Kernel.EmbeddedTextNames->textLabel(It - Starts.begin(), Address,
                                             Length, AllowLocal);
}

std::string KernelTextNames::textLabel(size_t Index, va_t Address,
                                       uint64_t Length, bool AllowLocal) const {
  const auto Bytes = boundedGroup(Index, Address, Length, false);
  size_t Pos = 0;
  const auto Tokens = nextEncodedName(Bytes, Pos, Extended);
  NameBuffer Buffer;
  const auto Spelling = expandPaddedName(Tokens, Buffer, tokenReader());
  if (Pos != Bytes.size() || Spelling.empty() ||
      (Spelling.front() != 'T' && !(AllowLocal && Spelling.front() == 't')))
    return {};
  const auto Name = Spelling.drop_front();
  return isTextBoundary(Name) ? std::string() : Name.str();
}

bool KernelTextNames::supports(size_t Index, va_t Address, uint64_t Length,
                               llvm::StringRef Name, bool Discovered) const {
  if (boundedGroup(Index, Address, Length, Discovered).empty() ||
      isTextBoundary(Name))
    return false;
  return anyTextName(Index,
                     [&](llvm::StringRef S) { return S.drop_front() == Name; });
}

// Mapping symbols from the separately linked PI image can survive objcopy's
// prefixing, including both "$x" and "$x.N". A code marker is not a second
// routine. Do not relax the unique-local rule for aliases elsewhere.
bool KernelSymbols::piMappingPair(llvm::ArrayRef<uint8_t> Group) const {
  size_t Pos = 0;
  KernelName Mapping, Entry;
  if (!expandName(nextEncodedName(Group, Pos, ExtendedNameLengths), Tokens,
                  Mapping) ||
      Pos == Group.size() ||
      !expandName(nextEncodedName(Group, Pos, ExtendedNameLengths), Tokens,
                  Entry) ||
      Pos != Group.size() || !llvm::StringRef(Entry).starts_with("t__pi_"))
    return false;
  auto Label = llvm::StringRef(Mapping);
  return Label.consume_front("t__pi_$x") &&
         (Label.empty() || (Label.consume_front(".") && !Label.empty() &&
                            llvm::all_of(Label, llvm::isDigit)));
}

bool KernelSymbols::hasDataPrefix(llvm::ArrayRef<uint8_t> Group,
                                  llvm::StringRef Prefix,
                                  bool LocalOnly) const {
  size_t Pos = 0;
  while (Pos < Group.size()) {
    KernelName Name;
    if (!expandName(nextEncodedName(Group, Pos, ExtendedNameLengths), Tokens,
                    Name) ||
        (Name.front() != 'd' && (LocalOnly || Name.front() != 'D')))
      continue;
    auto Label = llvm::StringRef(Name).drop_front();
    // Objcopy also prefixes mapping symbols such as "$d" and "$d.1".
    if (Label.consume_front(Prefix) && !Label.empty() && Label.front() != '$')
      return true;
  }
  return false;
}

std::string KernelSymbols::entryName(llvm::ArrayRef<uint8_t> Group,
                                     bool PublicOnly) const {
  size_t Pos = 0;
  while (Pos < Group.size()) {
    KernelName Name;
    if (!expandName(nextEncodedName(Group, Pos, ExtendedNameLengths), Tokens,
                    Name) ||
        !llvm::StringRef(PublicOnly ? "TW" : "TtWw").contains(Name.front()))
      continue;
    const auto Label = llvm::StringRef(Name).drop_front();
    if (!isTextBoundary(Label) && !Label.starts_with("__typeid__") &&
        !Label.ends_with(".cold") && Label != "__pi_$x" &&
        !Label.contains("$x."))
      return Label.str();
  }
  return {};
}

bool KernelSymbols::soleTextLabel(va_t Address, llvm::StringRef Name,
                                  bool RequireGlobal) const {
  bool Found = false, Conflict = false;
  forEachAddress([&](va_t Begin, va_t, KernelAddressKind Kind,
                     llvm::ArrayRef<uint8_t> Group) {
    if (Begin != Address || (Kind != KernelAddressKind::Text &&
                             Kind != KernelAddressKind::LocalText))
      return;
    size_t Pos = 0;
    while (Pos < Group.size()) {
      KernelName Label;
      if (!expandName(nextEncodedName(Group, Pos, ExtendedNameLengths), Tokens,
                      Label) ||
          !llvm::StringRef("TtWw").contains(Label.front()))
        continue;
      const bool Binding = RequireGlobal
                               ? Label.front() == 'T'
                               : Label.front() == 'T' || Label.front() == 't';
      if (llvm::StringRef(Label).drop_front() == Name && Binding)
        Found = true;
      else
        Conflict = true;
    }
  });
  return Found && !Conflict;
}

static bool isTextName(llvm::StringRef Name) {
  return !Name.empty() && llvm::StringRef("TtWw").contains(Name.front());
}

bool KernelTextNames::anyTextName(
    size_t Index, llvm::function_ref<bool(llvm::StringRef)> Accept) const {
  return visitNames(Index, [&](llvm::StringRef Name, bool) {
    return isTextName(Name) && Accept(Name);
  });
}

bool KernelTextNames::anyName(
    size_t Index, llvm::function_ref<bool(llvm::StringRef, bool)> Match,
    bool RequireUniqueGlobal) const {
  return visitNames(Index, [&](llvm::StringRef Name, bool Sole) {
    return isTextName(Name) &&
           Match(Name.drop_front(),
                 Name.front() == 'T' && (!RequireUniqueGlobal || Sole));
  });
}

bool KernelTextNames::weakDefinition(size_t Index,
                                     llvm::StringRef Expected) const {
  return visitNames(Index, [&](llvm::StringRef Name, bool Sole) {
    return Sole && Name.consume_front("W") && Name == Expected;
  });
}

bool KernelTextNames::localDefinition(size_t Index,
                                      llvm::StringRef Expected) const {
  bool Plain = false, Hashed = false;
  const bool Bad = visitNames(Index, [&](llvm::StringRef Name, bool) {
    if (!Name.consume_front("t") || unhashedName(Name, '.') != Expected)
      return true;
    return std::exchange(Name == Expected ? Plain : Hashed, true);
  });
  return Plain && !Bad;
}

bool KernelTextNames::nvhePair(size_t Index, llvm::StringRef Host) const {
  bool Plain = false, Alias = false;
  const bool Bad = visitNames(Index, [&](llvm::StringRef Name, bool) {
    if (!Name.consume_front("T"))
      return true;
    if (Name == Host)
      return std::exchange(Plain, true);
    if (Name.consume_front("__kvm_nvhe_") && Name == Host)
      return std::exchange(Alias, true);
    return true;
  });
  return Plain && Alias && !Bad;
}

bool KernelTextNames::soleLocal(size_t Index, llvm::StringRef Expected) const {
  return visitNames(Index, [&](llvm::StringRef Name, bool Sole) {
    return Sole && Name.consume_front("t") && Name == Expected;
  });
}

bool KernelTextNames::repeatedLocal(size_t Index,
                                    llvm::StringRef Expected) const {
  unsigned Count = 0;
  const bool Other = visitNames(Index, [&](llvm::StringRef Name, bool) {
    return ++Count > 2 || !Name.consume_front("t") || Name != Expected;
  });
  return !Other && Count == 2;
}

bool KernelTextNames::labelledSlot(size_t Index, llvm::StringRef Slot) const {
  bool Found = false, Label = false;
  const bool Bad = visitNames(Index, [&](llvm::StringRef Name, bool) {
    if (!Name.consume_front("t"))
      return true;
    if (Name == Slot)
      return std::exchange(Found, true);
    return !Name.starts_with("__typeid__ZTSF") || std::exchange(Label, true);
  });
  return Found && Label && !Bad;
}

void KernelSymbols::forEachAddress(
    llvm::function_ref<void(va_t, va_t, KernelAddressKind,
                            llvm::ArrayRef<uint8_t>)>
        Visit) const {
  const size_t Count = count();
  size_t Pos = 0;
  for (size_t I = 0; I < Count;) {
    const va_t Start = linkedAddress(I);
    const size_t First = I, Group = Pos;
    KernelAddressKind Kind = KernelAddressKind::Other;
    do {
      for (uint8_t Token : nextEncodedName(Names, Pos, ExtendedNameLengths)) {
        const llvm::StringRef Bytes = Tokens[Token];
        if (Bytes.empty())
          continue;
        const char Type = Bytes.front();
        if (llvm::StringRef("TtWw").contains(Type))
          Kind = Type == 't' ? KernelAddressKind::LocalText
                             : KernelAddressKind::Text;
        else if (Kind == KernelAddressKind::Other &&
                 llvm::StringRef("BbDdRrVv").contains(Type))
          Kind = KernelAddressKind::Data;
        break;
      }
    } while (++I < Count && linkedAddress(I) == Start);
    if (Kind == KernelAddressKind::Other || Start < LinkText ||
        Start - LinkText >= InvalidVA - ImageBase)
      continue;
    const va_t Next = I < Count ? linkedAddress(I) : Start;
    const va_t End = Next - LinkText <= InvalidVA - ImageBase
                         ? ImageBase + (Next - LinkText)
                         : InvalidVA;
    // A shared address may also be a public entry or an alias.
    if (Kind == KernelAddressKind::LocalText && I != First + 1)
      Kind = KernelAddressKind::Text;
    Visit(ImageBase + (Start - LinkText), End, Kind,
          Names.slice(Group, Pos - Group));
  }
}

std::optional<Symbol>
KernelSymbols::textSymbolAtOrBefore(va_t Address, bool LocalLabel,
                                    llvm::StringRef Exact) const {
  if (Address < ImageBase || Address - ImageBase > InvalidVA - LinkText)
    return std::nullopt;
  const size_t Count = count();
  const va_t LinkAddress = LinkText + (Address - ImageBase);
  // Search by index so the time bound and integer type are independent of
  // a standard library's numeric iterator category and difference type.
  size_t Next = 0, End = Count;
  while (Next < End) {
    const size_t Middle = Next + (End - Next) / 2;
    if (linkedAddress(Middle) <= LinkAddress)
      Next = Middle + 1;
    else
      End = Middle;
  }
  if (!Next)
    return std::nullopt;
  size_t First = Next - 1;
  const va_t Begin = linkedAddress(First);
  if (Begin < LinkText || (!Exact.empty() && Begin != LinkAddress))
    return std::nullopt;
  while (First && linkedAddress(First - 1) == Begin)
    --First;
  if (LocalLabel && (Next - First != 1 || Begin != LinkAddress))
    return std::nullopt;
  const size_t Group = First / MarkerStride;
  size_t Pos = marker(Group);
  for (size_t I = Group * MarkerStride; I < Next; ++I) {
    const auto Encoded = nextEncodedName(Names, Pos, ExtendedNameLengths);
    if (I < First)
      continue;
    KernelName Name;
    if (expandName(Encoded, Tokens, Name) &&
        (LocalLabel ? Name.front() == 't'
                    : llvm::StringRef("TtWw").contains(Name.front())) &&
        (Exact.empty() || llvm::StringRef(Name).drop_front() == Exact)) {
      Symbol S;
      S.Name = llvm::StringRef(Name).drop_front().str();
      S.Addr = ImageBase + (Begin - LinkText);
      S.Size = Next < Count ? linkedAddress(Next) - Begin : 0;
      S.IsFunc = true;
      return S;
    }
  }
  return std::nullopt;
}

std::optional<KernelSymbols> readKallsyms(llvm::ArrayRef<uint8_t> Bytes,
                                          va_t ImageBase) {
  const llvm::StringRef File = llvm::toStringRef(Bytes);
  Tokens Dictionary;
  constexpr size_t IndexBytes = 256 * sizeof(uint16_t);
  if (Bytes.size() < IndexBytes)
    return std::nullopt;
  const size_t Last = Bytes.size() - IndexBytes;
  for (size_t I = 8; I <= Last; I += 4) {
    // Most of the image is not a token index. Check a group of aligned
    // offsets together, then visit hits and the final tail in file order.
    constexpr size_t Batch = limits::loader::kKernelTokenIndexBatch;
    static_assert(Batch > 0);
    constexpr size_t Skip = 4 * (Batch - 1);
    if ((I - 8) % (4 * Batch) == 0 && Last - I >= Skip) {
      bool Any = false;
      for (size_t K = 0; K < Batch; ++K)
        Any |= possibleTokenIndex(Bytes.data() + I + 4 * K);
      if (!Any) {
        I += Skip;
        continue;
      }
    }
    if (!possibleTokenIndex(Bytes.data() + I))
      continue;
    const auto Start = readTokens(File, I, Dictionary);
    if (!Start || *Start < 8)
      continue;
    if (I % Standard.Alignment == 0 && *Start % Standard.Alignment == 0) {
      if (auto Found = readMarkers(Bytes, *Start, Dictionary, ImageBase,
                                   I + IndexBytes, Standard))
        return Found;
      if (I % Wide.Alignment == 0)
        if (auto Found = readMarkers(Bytes, *Start, Dictionary, ImageBase,
                                     I + IndexBytes, Wide))
          return Found;
    }
    if (auto Found = readMarkers(Bytes, *Start, Dictionary, ImageBase,
                                 I + IndexBytes, Compact))
      return Found;
    // Only the indexed writer requires a backwards search for the
    // permutation. Try fixed-position marker tables first.
    if (I % Standard.Alignment == 0 && *Start % Standard.Alignment == 0)
      if (auto Found = readIndexedNames(Bytes, *Start, Dictionary, ImageBase,
                                        I + IndexBytes))
        return Found;
  }
  return std::nullopt;
}

} // namespace neverd::linux_arm64
