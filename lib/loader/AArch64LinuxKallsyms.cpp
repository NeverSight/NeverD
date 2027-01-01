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

#include "LinuxKallsyms.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LinuxKernelNoReturn.h"
#include "neverd/loader/Limits.h"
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

// The cache and page interfaces are defined in arch/arm64/include/asm,
// with the cache wrappers in arch/arm64/mm/flush.c. The version-specific
// context switch and alternatives contracts are admitted by the loader.
// The CRC entries and software fallbacks use linux/crc32.h.
std::optional<AArch64LinuxRoutineABI> routineABI(llvm::StringRef Name) {
  Name.consume_front("__pi_");
  // Local linkage can append a 32-digit hash. Only recognize the exact
  // suffix so derived symbols such as CFI jump entries keep their own ABI.
  Name = unhashedName(Name, '$');
  using ABI = AArch64LinuxRoutineABI;
  // Only these hyp assembly entries have the same contract in both
  // namespaces. Do not apply host ABI rules to arbitrary nVHE helpers.
  if (auto Hyp = Name;
      Hyp.consume_front("__kvm_nvhe_") &&
      (Hyp == "__guest_enter" || Hyp == "__guest_exit" ||
       Hyp == "__guest_exit_panic" || Hyp == "__fpsimd_save_state" ||
       Hyp == "__fpsimd_restore_state"))
    Name = Hyp;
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
         Base == "flush_smp_call_function_queue") &&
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
      {"__apply_alternatives", ABI::ApplyAlternatives},
      {"__arm_smccc_hvc", ABI::SmcccQuirk},
      {"__arm_smccc_smc", ABI::SmcccQuirk},
      {"__arm_smccc_sve_check", ABI::SmcccSVECheck},
      {"__bad_stack", ABI::MachineContinuation},
      {"__bp_harden_hyp_vecs", ABI::TailBranchContinuation},
      {"__cfi_slowpath", ABI::CFISlowPath},
      {"__cfi_slowpath_diag", ABI::CFISlowPathDiagnostic},
      {"__clean_dcache_area_poc", ABI::AddressAndSize},
      {"__clean_dcache_area_pop", ABI::AddressAndSize},
      {"__clean_dcache_area_pou", ABI::AddressAndSize},
      {"__cpu_suspend_enter", ABI::SuspendEnter},
      {"__cpu_suspend_exit", ABI::VoidFunction},
      {"__crc32c_le", ABI::CRC32},
      {"__crc32c_le_base", ABI::CRC32},
      {"__dma_clean_area", ABI::AddressAndSize},
      {"__dma_flush_area", ABI::AddressAndSize},
      {"__dma_inv_area", ABI::AddressAndSize},
      {"__dma_map_area", ABI::DMAWithDirection},
      {"__dma_unmap_area", ABI::DMAWithDirection},
      // linux/interrupt.h. The routine can share its address with the
      // boundary of the softirq entry section even on a BTF-enabled link.
      {"__do_softirq", ABI::VoidFunction},
      {"__efi_rt_asm_wrapper", ABI::EFIRuntimeWrapper},
      {"__flush_cache_user_range", ABI::RangeReturnsLong},
      {"__flush_dcache_area", ABI::AddressAndSize},
      {"__flush_icache_range", ABI::StartAndEnd},
      {"__fortify_panic", ABI::FortifyPanicSizes},
      {"__get_free_pages", ABI::AllocatePages},
      {"__fpsimd_restore_state", ABI::FPSIMDContext},
      {"__fpsimd_save_state", ABI::FPSIMDContext},
      {"__guest_enter", ABI::KVMGuestEntry},
      {"__guest_exit", ABI::MachineContinuation},
      {"__guest_exit_panic", ABI::MachineContinuation},
      {"__hyp_handle_fpsimd", ABI::KVMLoadFPSIMD},
      {"__inval_dcache_area", ABI::AddressAndSize},
      {"__list_add_valid_or_report", ABI::ListAddCheck},
      {"__list_del_entry_valid_or_report", ABI::ListDeleteCheck},
      {"__memcpy", ABI::MemoryCopy},
      {"__memmove", ABI::MemoryCopy},
      {"__memset", ABI::MemorySet},
      {"__mmap_switched", ABI::TailBranchContinuation},
      {"__primary_switch", ABI::TailBranchContinuation},
      {"__primary_switched", ABI::TailBranchContinuation},
      {"__sanitizer_cov_trace_pc", ABI::VoidFunction},
      {"__schedule", ABI::Schedule},
      {"__secondary_switched", ABI::MachineContinuation},
      {"__stack_chk_fail", ABI::VoidFunction},
      {"__swpan_entry_el0", ABI::MachineContinuation},
      {"__swpan_entry_el1", ABI::MachineContinuation},
      {"__swpan_exit_el0", ABI::MachineContinuation},
      {"__swpan_exit_el1", ABI::MachineContinuation},
      {"__sync_icache_dcache", ABI::PageTableEntry},
      // asm-generic/bug.h declares a returning void logger, even where
      // printk returns int and panic never returns.
      {"__warn_printk", ABI::WarnPrintk},
      {"_printk", ABI::Printk},
      {"_raw_spin_lock", ABI::RawSpinLock},
      {"_raw_spin_lock_bh", ABI::RawSpinLock},
      {"_raw_spin_lock_irq", ABI::RawSpinLock},
      {"_raw_spin_lock_irqsave", ABI::RawSpinLockIRQSave},
      {"_raw_spin_unlock", ABI::RawSpinLock},
      {"_raw_spin_unlock_bh", ABI::RawSpinLock},
      {"_raw_spin_unlock_irq", ABI::RawSpinLock},
      {"_raw_spin_unlock_irqrestore", ABI::RawSpinUnlockIRQRestore},
      {"arch_cpu_idle", ABI::VoidFunction},
      {"arch_cpu_idle.cfi", ABI::VoidFunction},
      // include/linux/cpu.h declares the terminal CPU hotplug hook.
      {"arch_cpu_idle_dead", ABI::NoReturnVoidFunction},
      {"arch_cpu_idle_enter", ABI::VoidFunction},
      {"arch_cpu_idle_exit", ABI::VoidFunction},
      {"arch_local_irq_enable", ABI::VoidFunction},
      {"arm64_notify_segfault", ABI::NotifySegfault},
      {"blkcg_maybe_throttle_current", ABI::VoidFunction},
      {"check_and_switch_context", ABI::SwitchMemoryContext},
      {"clear_page", ABI::ClearPage},
      {"copy_highpage", ABI::CopyHighPage},
      {"copy_page", ABI::CopyPage},
      {"copy_to_user_page", ABI::CopyToUserPage},
      {"copy_user_highpage", ABI::CopyUserHighPage},
      {"cpu_do_resume", ABI::SuspendRegisters},
      {"cpu_do_suspend", ABI::SuspendRegisters},
      {"cpu_hyp_init_features", ABI::VoidFunction},
      {"cpu_hyp_reinit", ABI::KVMCPUReinit},
      {"cpu_idle_poll", ABI::CPUIdlePoll},
      {"cpu_init_hyp_mode", ABI::VoidFunction},
      {"cpu_logical_map", ABI::LogicalCPUMap},
      {"cpu_pm_enter", ABI::IntFunction},
      {"cpu_pm_exit", ABI::IntFunction},
      {"cpu_resume", ABI::TailBranchContinuation},
      {"cpu_switch_to", ABI::TaskContextSwitch},
      {"cpuhp_report_idle_dead", ABI::VoidFunction},
      {"cpuidle_select", ABI::CPUIdleSelect},
      {"crc32_le", ABI::CRC32},
      {"crc32_le_base", ABI::CRC32},
      {"create_hyp_mappings", ABI::KVMHypMappings},
      {"ct_idle_enter", ABI::VoidFunction},
      {"ct_idle_exit", ABI::VoidFunction},
      {"dcache_clean_inval_poc", ABI::StartAndEnd},
      {"dcache_clean_poc", ABI::StartAndEnd},
      {"dcache_clean_pop", ABI::StartAndEnd},
      {"dcache_clean_pou", ABI::StartAndEnd},
      {"dcache_inval_poc", ABI::StartAndEnd},
      {"default_idle_call", ABI::VoidFunction},
      {"do_idle", ABI::VoidFunction},
      {"do_notify_resume", ABI::NotifyResume},
      {"do_task_dead", ABI::NoReturnVoidFunction},
      {"el0_error", ABI::MachineContinuation},
      {"el0_error_compat", ABI::MachineContinuation},
      {"el0_error_invalid", ABI::MachineContinuation},
      {"el0_error_naked", ABI::MachineContinuation},
      {"el0_fiq_invalid", ABI::MachineContinuation},
      {"el0_fiq_invalid_compat", ABI::MachineContinuation},
      {"el0_irq", ABI::MachineContinuation},
      {"el0_irq_compat", ABI::MachineContinuation},
      {"el0_irq_invalid", ABI::MachineContinuation},
      {"el0_irq_naked", ABI::MachineContinuation},
      {"el0_sync", ABI::MachineContinuation},
      {"el0_sync_compat", ABI::MachineContinuation},
      {"el0_sync_invalid", ABI::MachineContinuation},
      {"el1_error", ABI::MachineContinuation},
      {"el1_error_invalid", ABI::MachineContinuation},
      {"el1_fiq_invalid", ABI::MachineContinuation},
      {"el1_irq", ABI::MachineContinuation},
      {"el1_irq_invalid", ABI::MachineContinuation},
      {"el1_sync", ABI::MachineContinuation},
      {"el1_sync_invalid", ABI::MachineContinuation},
      {"el1_trap", ABI::MachineContinuation},
      {"el2_error", ABI::MachineContinuation},
      {"el2_sync", ABI::MachineContinuation},
      {"enter_vhe", ABI::MachineContinuation},
      {"finish_ret_to_user", ABI::MachineContinuation},
      {"finish_task_switch", ABI::FinishTaskSwitch},
      {"flush_smp_call_function_from_idle", ABI::VoidFunction},
      {"flush_smp_call_function_queue", ABI::FlushSMPCallQueue},
      {"fortify_panic", ABI::FortifyPanic},
      {"fpsimd_load_state", ABI::FPSIMDContext},
      {"fpsimd_restore_current_state", ABI::VoidFunction},
      {"fpsimd_save_and_flush_cpu_state", ABI::VoidFunction},
      {"fpsimd_save_state", ABI::FPSIMDContext},
      {"fpsimd_save_user_state", ABI::VoidFunction},
      {"get_safe_page", ABI::GetSafePage},
      {"get_timer_map", ABI::KVMTimerMap},
      {"has_spectre_bhb_fw_mitigation", ABI::SpectreBHBHasFirmwareMitigation},
      {"hrtimer_cancel", ABI::HRTimerCancel},
      {"init_el1", ABI::BootModeInit},
      {"init_el2", ABI::BootModeInit},
      {"init_kernel_el", ABI::BootModeInit},
      {"invalidate_icache_range", ABI::RangeReturnsInt},
      {"irq_work_run", ABI::VoidFunction},
      {"irq_work_run.cfi", ABI::VoidFunction},
      {"kretprobe_trampoline", ABI::MachineContinuation},
      {"ktime_get", ABI::KernelTime},
      {"kvm_arm_init_debug", ABI::VoidFunction},
      {"kvm_arm_timer_read_sysreg", ABI::KVMTimerReadSysreg},
      {"kvm_arm_timer_write_sysreg", ABI::KVMTimerWriteSysreg},
      {"kvm_skip_instr32", ABI::KVMSkipInstruction32},
      {"kvm_timer_vcpu_load", ABI::KVMVCPUOperation},
      {"kvm_timer_vcpu_put", ABI::KVMVCPUOperation},
      {"kvm_vgic_init_cpu_hardware", ABI::VoidFunction},
      {"kvm_vgic_load", ABI::KVMVCPUOperation},
      {"kvm_vgic_put", ABI::KVMVCPUOperation},
      {"lock_release", ABI::LockRelease},
      {"mem_cgroup_handle_over_high", ABI::VoidFunction},
      {"move_huge_pmd", ABI::MoveHugePMD},
      {"mte_suspend_enter", ABI::VoidFunction},
      {"mutate_to_vhe", ABI::MachineContinuation},
      {"panic", ABI::Panic},
      {"preempt_schedule", ABI::VoidFunction},
      {"preempt_schedule_notrace", ABI::VoidFunction},
      {"printk", ABI::Printk},
      {"psci_0_2_get_version", ABI::UnsignedFunction},
      {"psci_cpu_suspend_enter", ABI::PSCICpuSuspendEnter},
      {"quiet_vmstat", ABI::VoidFunction},
      {"quiet_vmstat.cfi", ABI::VoidFunction},
      {"rcu_eqs_enter_common", ABI::RCUEnterCommon},
      {"rcu_idle_enter", ABI::VoidFunction},
      {"rcu_idle_enter.cfi", ABI::VoidFunction},
      {"rcu_idle_exit", ABI::VoidFunction},
      {"rcu_idle_exit.cfi", ABI::VoidFunction},
      {"rcu_irq_enter", ABI::VoidFunction},
      {"rcu_irq_enter.cfi", ABI::VoidFunction},
      {"rcu_irq_enter_irqson", ABI::VoidFunction},
      {"rcu_irq_exit", ABI::VoidFunction},
      {"rcu_irq_exit.cfi", ABI::VoidFunction},
      {"rcu_irq_exit_irqson", ABI::VoidFunction},
      {"rcu_nocb_flush_deferred_wakeup", ABI::VoidFunction},
      {"rcu_note_context_switch", ABI::RCUNoteContextSwitch},
      {"rcu_note_context_switch.cfi", ABI::RCUNoteContextSwitch},
      {"rcu_prepare_for_idle", ABI::RCUPrepareForIdle},
      {"read_sanitised_ftr_reg", ABI::FeatureRegister},
      {"ret_from_fork", ABI::TailBranchContinuation},
      {"ret_to_user", ABI::MachineContinuation},
      {"sched_ttwu_pending", ABI::PendingWakeups},
      {"schedule", ABI::VoidFunction},
      {"schedule_idle", ABI::VoidFunction},
      {"secondary_entry", ABI::TailBranchContinuation},
      {"secondary_startup", ABI::TailBranchContinuation},
      {"shmem_read_header", ABI::SCMIReadHeader},
      {"smccc_soc_init", ABI::IntFunction},
      {"spectre_bhb_loop_affected", ABI::SpectreBHBLoops},
      {"spectre_v4_enable_mitigation", ABI::EnableSpectreV4},
      {"start_kernel", ABI::NoReturnVoidFunction},
      {"switch_to_vhe", ABI::MachineContinuation},
      {"sync_icache_aliases", ABI::AddressAndSize},
      {"task_work_run", ABI::VoidFunction},
      {"tick_check_broadcast_expired", ABI::IntFunction},
      {"tick_nohz_idle_enter", ABI::VoidFunction},
      {"tick_nohz_idle_exit", ABI::VoidFunction},
      {"tick_nohz_idle_restart_tick", ABI::VoidFunction},
      {"tick_nohz_idle_retain_tick", ABI::VoidFunction},
      {"tick_nohz_idle_stop_tick", ABI::VoidFunction},
      {"tlb_remove_table", ABI::TLBRemoveTable},
      {"trace_cpu_idle", ABI::TraceCPUIdle},
      {"trace_cpu_idle_rcuidle", ABI::TraceCPUIdle},
      {"trace_hardirqs_off", ABI::VoidFunction},
      {"trace_hardirqs_on", ABI::VoidFunction},
      {"tramp_exit_compat", ABI::ExceptionTrampoline},
      {"tramp_exit_native", ABI::ExceptionTrampoline},
      {"uao_thread_switch", ABI::UserAccessOverride},
      {"vgic_v3_load", ABI::KVMVCPUOperation},
      {"vgic_v3_put", ABI::KVMVCPUOperation},
      {"walt_ktime_clock", ABI::WALTClock},
      {"warn_slowpath_fmt", ABI::WarnSlowpathFormat},
      {"warn_slowpath_fmt_taint", ABI::WarnSlowpathFormatTaint},
      {"warn_slowpath_null", ABI::WarnSlowpathNull},
      {"work_pending", ABI::UserReturnWork},
      {"wq_worker_waking_up", ABI::WorkerWakingUp}};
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
      "alt_cb_patch_nops",
      "arch_cpu_idle",
      "arch_local_irq_enable",
      "arm64_notify_",
      "arm64_serror_panic",
      "blkcg_maybe_throttle_current",
      "check_and_switch_context",
      "clear_page",
      "compat_sys_call_table",
      "copy_",
      "cpu_",
      "cpuhp_report_idle_dead",
      "cpuidle_select",
      "crc32_",
      "create_hyp_mappings",
      "ct_idle_",
      "d",
      "el0_",
      "el1_",
      "el2_",
      "enter_vhe",
      "finish_ret_to_",
      "finish_task_switch",
      "flush_smp_call_function_",
      "fortify_panic",
      "fpsimd_",
      "get_safe_page",
      "get_timer_map",
      "has_spectre_bhb_fw_mitigation",
      "hrtimer_cancel",
      "idmap_pg_dir",
      "init_",
      "invalidate_icache_range",
      "irq_work_run",
      "kallsyms_names",
      "kretprobe_trampoline",
      "kthread_exit",
      "ktime_get",
      "kunit_try_catch_throw",
      "kvm_arm_init_debug",
      "kvm_arm_timer_",
      "kvm_compute_final_ctr_el0",
      "kvm_skip_instr32",
      "kvm_timer_vcpu_",
      "kvm_update_va_mask",
      "kvm_vgic_",
      "linux_banner",
      "local_cpu_stop",
      "lock_release",
      "make_task_dead",
      "mem_cgroup_handle_over_high",
      "move_huge_pmd",
      "mte_suspend_enter",
      "mutate_to_vhe",
      "nmi_panic_self_stop",
      "panic",
      "preempt_schedule",
      "primary_entry",
      "printk",
      "psci_0_2_get_version",
      "psci_cpu_suspend_enter",
      "quiet_vmstat",
      "rcu_eqs_enter_common",
      "rcu_idle_",
      "rcu_irq_",
      "rcu_nocb_flush_deferred_wakeup",
      "rcu_note_context_switch",
      "rcu_prepare_for_idle",
      "read_sanitised_ftr_reg",
      "reserved_pg_dir",
      "rest_init",
      "ret_",
      "rust_begin_unwind",
      "rust_helper_BUG",
      "rust_panic",
      "sched_ttwu_pending",
      "schedule",
      "secondary_",
      "shmem_read_header",
      "skb_",
      "smccc_soc_init",
      "spectre_",
      "start_kernel",
      "stext",
      "swapper_pg_dir",
      "switch_to_vhe",
      "sync_icache_aliases",
      "sys_call_table",
      "task_work_run",
      "tick_check_broadcast_expired",
      "tick_nohz_idle_",
      "tlb_remove_table",
      "trace_cpu_idle",
      "trace_hardirqs_",
      "tramp_exit_",
      "tramp_pg_dir",
      "uao_thread_",
      "usercopy_abort",
      "vectors",
      "vgic_v3_",
      "vpanic",
      "walt_ktime_clock",
      "warn_slowpath_",
      "work_pending",
      "wq_worker_waking_up"};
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
                       (llvm::StringRef("TtWwRrDdB").contains(Token.front()) &&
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
  Marker CFICheck, MaskCallback, CtrCallback;
  struct RangeMarkers {
    Marker Begin, End;
  } BTF, CFI;
  std::optional<size_t> BSSStart, BSSStop, EData, ReadOnlyStart, ReadOnlyEnd;
  const auto FlatEntry = flatBootEntry(Bytes);
  ImageMarkers Image;
  std::optional<size_t> HypPhysvirtOffset, HypStart, HypEnd;
  std::vector<std::pair<size_t, std::string>> LinkerAddresses;
  std::vector<NamedRoutine> Routines;
  std::vector<std::pair<size_t, std::string>> ColdParts;
  std::optional<size_t> KVMHostTable, RelaStart, RelaEnd, RelocateKernel;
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
    if (Type == 'T' || Type == 'R') {
      if (Symbol == "__start___kvm_ex_table")
        KVMExStart = I;
      else if (Symbol == "__stop___kvm_ex_table")
        KVMExEnd = I;
    }
    // A linker assignment inherits the preceding output section's type.
    // The page directories follow either data or executable trampoline text.
    if ((llvm::StringRef("TDRB").contains(Type) && isLinkerAddress(Symbol)) ||
        (Type == 'T' && isVectorTable(Symbol)))
      LinkerAddresses.emplace_back(I, Symbol.str());
    if (Type == 'B' && Symbol == "__bss_stop")
      BSSStop = I;
    if (Type == 'B' && Symbol == "__bss_start")
      BSSStart = I;
    if (Symbol == "_etext")
      Image.set(Image.EndText, I);
    if (FlatEntry)
      Image.record(Symbol, Type, I);
    else if (Type == 'T' && Symbol == "_sinittext")
      Image.set(Image.Init, I);
    else if (Type == 'T' && Symbol == "_einittext")
      Image.set(Image.EndInit, I);
    if (llvm::StringRef("TtWw").contains(Type)) {
      if (Symbol == "_text")
        Text = I;
      else if (Symbol == "_stext")
        StartText = I;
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
      else if (Type == 'T' && Symbol == "alt_cb_patch_nops")
        NopCallback = I;
      else if (Type == 'T' && Symbol == "kvm_update_va_mask")
        MaskCallback.mark(I);
      else if (Type == 'T' && Symbol == "kvm_compute_final_ctr_el0")
        CtrCallback.mark(I);
      if (Symbol.starts_with("__kvm_nvhe_handle___") ||
          Symbol == "__kvm_nvhe___kvm_hyp_init")
        HostHandlers.emplace_back(I, Symbol.str());
      if (auto ABI = routineABI(Symbol))
        Routines.push_back({Symbol.str(), I, *ABI});
      else if (libc::isLinuxKernelNoReturnName(Symbol, Type == 'T') ||
               ((Symbol.starts_with("_R") || Symbol.starts_with("_ZN") ||
                 Symbol == "rust_begin_unwind" || Symbol == "rust_panic") &&
                libc::isNoReturnFunction(Symbol)))
        // A flat Image has no ELF symbol table. Publish the exact spelling
        // so indexed and single-call lookups use the same contract.
        Routines.push_back({Symbol.str(), I, std::nullopt});
    } else if (Type == 'R' || Type == 'r' || Type == 'D' || Type == 'd') {
      if (Symbol == "__alt_instructions")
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
      else if (Symbol == "__kvm_nvhe_host_hcall")
        KVMHostTable = I;
      else if (Symbol == "__pi_rela_start" || Symbol == "__rela_start")
        recordRela(RelaStart, I);
      else if (Symbol == "__pi_rela_end" || Symbol == "__rela_end")
        recordRela(RelaEnd, I);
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
  if (KVMExStart && KVMExEnd) {
    Symbols.KVMExStart = address(*KVMExStart);
    Symbols.KVMExEnd = address(*KVMExEnd);
  }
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
  for (size_t I = 0; I != SyscallTables.size(); ++I)
    if (SyscallTables[I])
      Symbols.SyscallTables[I] = bounds(*SyscallTables[I].Index);
  if (CFICheck)
    Symbols.CFICheck = bounds(*CFICheck.Index);
  if (NopCallback)
    Symbols.NopCallback = bounds(*NopCallback);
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
  for (auto &[Index, Name] : ColdParts)
    if (const auto [Entry, Size] = bounds(Index); Size && Entry != InvalidVA)
      Symbols.ColdParts.push_back({std::move(Name), Entry, Size});
  Symbols.Routines.reserve(Routines.size());
  for (auto &Routine : Routines) {
    if (const auto [Entry, Size] = bounds(Routine.Index); Entry != InvalidVA)
      Symbols.Routines.push_back(
          {std::move(Routine.Name), Entry, Size, Routine.ABI});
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
    : Extended(Symbols.ExtendedNameLengths) {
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

void KernelTextNames::append(va_t Limit, llvm::ArrayRef<uint8_t> Group) {
  Encoded.insert(Encoded.end(), Group.begin(), Group.end());
  Ends.push_back({Limit, Encoded.size()});
}

bool KernelTextNames::fits(size_t Index, va_t Address, uint64_t Length) const {
  const va_t Limit = limit(Index);
  // The following label rules out a crossing, not padding before it.
  // A final label without an upper bound cannot establish an interval.
  return !Length ||
         (Limit > Address && Limit != InvalidVA && Length <= Limit - Address);
}

bool KernelTextNames::supports(size_t Index, va_t Address, uint64_t Length,
                               llvm::StringRef Name) const {
  return fits(Index, Address, Length) &&
         anyTextName(Index,
                     [&](llvm::StringRef S) { return S.drop_front() == Name; });
}

template <typename Predicate>
bool KernelTextNames::visitNames(size_t Index, Predicate Match) const {
  const size_t End = Ends[Index].End;
  const size_t Start = Index ? Ends[Index - 1].End : 0;
  size_t Pos = Start;
  const auto Bytes = llvm::ArrayRef(Encoded).take_front(End);
  NameBuffer Buffer;
  const auto Get = [&](uint8_t Id) {
    const auto &T = Dictionary[Id];
    const auto Size = Lengths[Id];
    const char *Data =
        Size <= sizeof(T.Bytes) ? T.Bytes : LongTokens.data() + T.Offset;
    return llvm::StringRef(Data, Size);
  };
  while (Pos < End) {
    const bool First = Pos == Start;
    const auto Name =
        expandPaddedName(nextEncodedName(Bytes, Pos, Extended), Buffer, Get);
    if (Match(Name, First && Pos == End))
      return true;
  }
  return false;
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

bool KernelTextNames::soleLocal(size_t Index, llvm::StringRef Expected) const {
  return visitNames(Index, [&](llvm::StringRef Name, bool Sole) {
    return Sole && Name.consume_front("t") && Name == Expected;
  });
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
