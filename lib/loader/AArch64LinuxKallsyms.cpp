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

#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LinuxKernelNoReturn.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <iterator>

namespace neverd::linux_arm64 {

// The cache and page interfaces are defined in arch/arm64/include/asm,
// with the cache wrappers in arch/arm64/mm/flush.c. The version-specific
// context switch and alternatives contracts are admitted by the loader.
// The CRC entries and software fallbacks use linux/crc32.h.
std::optional<AArch64LinuxRoutineABI> routineABI(llvm::StringRef Name) {
  Name.consume_front("__pi_");
  // Local linkage can append a 32-digit hash. Only recognize the exact
  // suffix so derived symbols such as CFI jump entries keep their own ABI.
  if (const auto [Base, Hash] = Name.rsplit('$');
      !Base.empty() && Hash.size() == 32 &&
      llvm::all_of(Hash, llvm::isHexDigit))
    Name = Base;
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
  if (const auto [Base, Id] = Name.rsplit(".llvm.");
      (Base == "do_idle" || Base == "__schedule" ||
       Base == "flush_smp_call_function_queue") &&
      !Id.empty() && llvm::all_of(Id, llvm::isDigit))
    Name = Base;
  // Older Clang disambiguates identically named static trace helpers
  // with a decimal suffix when linking translation units.
  if (auto Id = Name; Id.consume_front("trace_cpu_idle_rcuidle.") &&
                      !Id.empty() && llvm::all_of(Id, llvm::isDigit))
    return ABI::TraceCPUIdle;
  if (auto Clone = Name; Clone.consume_front("cpu_idle_poll.isra.") &&
                         !Clone.empty() && llvm::all_of(Clone, llvm::isDigit))
    return ABI::CPUIdlePoll;
  return llvm::StringSwitch<std::optional<ABI>>(Name)
      .Cases({"crc32_le", "crc32_le_base", "__crc32c_le", "__crc32c_le_base"},
             ABI::CRC32)
      .Cases(
          {"__flush_dcache_area", "__inval_dcache_area", "sync_icache_aliases"},
          ABI::AddressAndSize)
      .Case("__sync_icache_dcache", ABI::PageTableEntry)
      .Case("copy_to_user_page", ABI::CopyToUserPage)
      .Case("clear_page", ABI::ClearPage)
      .Cases({"__memcpy", "__memmove"}, ABI::MemoryCopy)
      .Case("__memset", ABI::MemorySet)
      .Case("copy_page", ABI::CopyPage)
      .Case("copy_highpage", ABI::CopyHighPage)
      .Case("copy_user_highpage", ABI::CopyUserHighPage)
      .Cases({"fpsimd_save_state", "fpsimd_load_state", "__fpsimd_save_state",
              "__fpsimd_restore_state"},
             ABI::FPSIMDContext)
      .Case("cpu_switch_to", ABI::TaskContextSwitch)
      .Case("__cpu_suspend_enter", ABI::SuspendEnter)
      .Cases({"cpu_do_suspend", "cpu_do_resume"}, ABI::SuspendRegisters)
      .Cases({"ret_from_fork", "__primary_switch", "__primary_switched",
              "__mmap_switched", "secondary_entry", "secondary_startup",
              "cpu_resume", "__bp_harden_hyp_vecs"},
             ABI::TailBranchContinuation)
      .Case("__efi_rt_asm_wrapper", ABI::EFIRuntimeWrapper)
      .Case("__guest_enter", ABI::KVMGuestEntry)
      .Case("__hyp_handle_fpsimd", ABI::KVMLoadFPSIMD)
      .Case("kvm_skip_instr32", ABI::KVMSkipInstruction32)
      .Cases({"kvm_vgic_load", "kvm_vgic_put", "vgic_v3_load", "vgic_v3_put",
              "kvm_timer_vcpu_load", "kvm_timer_vcpu_put"},
             ABI::KVMVCPUOperation)
      .Case("get_timer_map", ABI::KVMTimerMap)
      .Case("create_hyp_mappings", ABI::KVMHypMappings)
      .Case("cpu_hyp_reinit", ABI::KVMCPUReinit)
      .Case("cpu_idle_poll", ABI::CPUIdlePoll)
      .Case("cpuidle_select", ABI::CPUIdleSelect)
      .Cases({"trace_cpu_idle", "trace_cpu_idle_rcuidle"}, ABI::TraceCPUIdle)
      .Case("hrtimer_cancel", ABI::HRTimerCancel)
      .Case("finish_task_switch", ABI::FinishTaskSwitch)
      .Cases({"rcu_note_context_switch", "rcu_note_context_switch.cfi"},
             ABI::RCUNoteContextSwitch)
      .Case("rcu_prepare_for_idle", ABI::RCUPrepareForIdle)
      .Case("sched_ttwu_pending", ABI::PendingWakeups)
      .Case("ktime_get", ABI::KernelTime)
      .Case("walt_ktime_clock", ABI::WALTClock)
      .Case("wq_worker_waking_up", ABI::WorkerWakingUp)
      .Case("warn_slowpath_null", ABI::WarnSlowpathNull)
      .Case("fortify_panic", ABI::FortifyPanic)
      .Case("__fortify_panic", ABI::FortifyPanicSizes)
      .Case("tlb_remove_table", ABI::TLBRemoveTable)
      .Case("get_safe_page", ABI::GetSafePage)
      .Case("move_huge_pmd", ABI::MoveHugePMD)
      .Case("__list_add_valid_or_report", ABI::ListAddCheck)
      .Case("__list_del_entry_valid_or_report", ABI::ListDeleteCheck)
      .Cases({"cpu_hyp_init_features", "cpu_init_hyp_mode"}, ABI::VoidFunction)
      .Cases({"do_task_dead", "start_kernel"}, ABI::NoReturnVoidFunction)
      // include/linux/cpu.h declares the terminal CPU hotplug hook.
      .Case("arch_cpu_idle_dead", ABI::NoReturnVoidFunction)
      .Case("kvm_arm_timer_read_sysreg", ABI::KVMTimerReadSysreg)
      .Case("kvm_arm_timer_write_sysreg", ABI::KVMTimerWriteSysreg)
      .Case("work_pending", ABI::UserReturnWork)
      .Cases({"tramp_exit_native", "tramp_exit_compat"},
             ABI::ExceptionTrampoline)
      .Cases({"init_kernel_el", "init_el1", "init_el2"}, ABI::BootModeInit)
      .Cases({"__arm_smccc_smc", "__arm_smccc_hvc"}, ABI::SmcccQuirk)
      .Case("__arm_smccc_sve_check", ABI::SmcccSVECheck)
      .Case("has_spectre_bhb_fw_mitigation",
            ABI::SpectreBHBHasFirmwareMitigation)
      .Cases({"__secondary_switched",
              "__bad_stack",
              "kretprobe_trampoline",
              "ret_to_user",
              "finish_ret_to_user",
              "__guest_exit",
              "__guest_exit_panic",
              "el0_sync",
              "el0_irq",
              "el0_error",
              "el0_sync_compat",
              "el0_irq_compat",
              "el0_error_compat",
              "el0_irq_naked",
              "el0_error_naked",
              "el0_sync_invalid",
              "el0_irq_invalid",
              "el0_fiq_invalid",
              "el0_error_invalid",
              "el0_fiq_invalid_compat",
              "el1_sync",
              "el1_trap",
              "el1_irq",
              "el1_error",
              "el1_sync_invalid",
              "el1_irq_invalid",
              "el1_fiq_invalid",
              "el1_error_invalid",
              "el2_sync",
              "el2_error",
              "__swpan_entry_el0",
              "__swpan_entry_el1",
              "__swpan_exit_el0",
              "__swpan_exit_el1",
              "mutate_to_vhe",
              "enter_vhe",
              "switch_to_vhe"},
             ABI::MachineContinuation)
      .Cases({"do_idle", "__cpu_suspend_exit", "__stack_chk_fail",
              "rcu_irq_enter_irqson", "rcu_irq_exit_irqson", "schedule",
              "task_work_run", "fpsimd_restore_current_state",
              "fpsimd_save_user_state", "fpsimd_save_and_flush_cpu_state",
              "mem_cgroup_handle_over_high", "blkcg_maybe_throttle_current",
              "mte_suspend_enter", "rcu_idle_enter", "rcu_idle_exit",
              "kvm_arm_init_debug", "kvm_vgic_init_cpu_hardware",
              "preempt_schedule", "preempt_schedule_notrace"},
             ABI::VoidFunction)
      .Case("flush_smp_call_function_queue", ABI::FlushSMPCallQueue)
      .Case("__schedule", ABI::Schedule)
      .Case("warn_slowpath_fmt", ABI::WarnSlowpathFormat)
      .Case("warn_slowpath_fmt_taint", ABI::WarnSlowpathFormatTaint)
      .Cases({"printk", "_printk"}, ABI::Printk)
      .Case("panic", ABI::Panic)
      .Case("rcu_eqs_enter_common", ABI::RCUEnterCommon)
      .Case("lock_release", ABI::LockRelease)
      .Cases({"_raw_spin_lock", "_raw_spin_lock_irq", "_raw_spin_lock_bh",
              "_raw_spin_unlock", "_raw_spin_unlock_irq",
              "_raw_spin_unlock_bh"},
             ABI::RawSpinLock)
      .Case("_raw_spin_lock_irqsave", ABI::RawSpinLockIRQSave)
      .Case("_raw_spin_unlock_irqrestore", ABI::RawSpinUnlockIRQRestore)
      .Cases({"rcu_irq_enter", "rcu_irq_exit", "rcu_irq_enter.cfi",
              "rcu_irq_exit.cfi", "rcu_idle_enter.cfi", "rcu_idle_exit.cfi",
              "irq_work_run", "irq_work_run.cfi", "arch_cpu_idle",
              "arch_cpu_idle.cfi", "trace_hardirqs_on", "trace_hardirqs_off",
              "quiet_vmstat", "quiet_vmstat.cfi", "__sanitizer_cov_trace_pc"},
             ABI::VoidFunction)
      .Cases({"arch_local_irq_enable", "arch_cpu_idle_enter",
              "arch_cpu_idle_exit", "ct_idle_enter", "ct_idle_exit",
              "cpuhp_report_idle_dead", "default_idle_call",
              "tick_nohz_idle_enter", "tick_nohz_idle_stop_tick",
              "tick_nohz_idle_restart_tick", "tick_nohz_idle_retain_tick",
              "tick_nohz_idle_exit", "flush_smp_call_function_from_idle",
              "rcu_nocb_flush_deferred_wakeup", "schedule_idle"},
             ABI::VoidFunction)
      .Cases({"cpu_pm_enter", "cpu_pm_exit", "smccc_soc_init",
              "tick_check_broadcast_expired"},
             ABI::IntFunction)
      .Case("psci_0_2_get_version", ABI::UnsignedFunction)
      .Case("psci_cpu_suspend_enter", ABI::PSCICpuSuspendEnter)
      .Case("__get_free_pages", ABI::AllocatePages)
      .Case("arm64_notify_segfault", ABI::NotifySegfault)
      .Case("do_notify_resume", ABI::NotifyResume)
      .Case("cpu_logical_map", ABI::LogicalCPUMap)
      .Case("read_sanitised_ftr_reg", ABI::FeatureRegister)
      .Case("spectre_bhb_loop_affected", ABI::SpectreBHBLoops)
      .Case("shmem_read_header", ABI::SCMIReadHeader)
      .Case("__cfi_slowpath", ABI::CFISlowPath)
      .Case("__cfi_slowpath_diag", ABI::CFISlowPathDiagnostic)
      .Case("uao_thread_switch", ABI::UserAccessOverride)
      .Case("spectre_v4_enable_mitigation", ABI::EnableSpectreV4)
      .Case("check_and_switch_context", ABI::SwitchMemoryContext)
      .Case("__apply_alternatives", ABI::ApplyAlternatives)
      .Cases({"__clean_dcache_area_poc", "__clean_dcache_area_pop",
              "__clean_dcache_area_pou"},
             ABI::AddressAndSize)
      .Cases({"__dma_inv_area", "__dma_clean_area", "__dma_flush_area"},
             ABI::AddressAndSize)
      .Cases({"__dma_map_area", "__dma_unmap_area"}, ABI::DMAWithDirection)
      .Case("__flush_icache_range", ABI::StartAndEnd)
      .Case("__flush_cache_user_range", ABI::RangeReturnsLong)
      .Case("invalidate_icache_range", ABI::RangeReturnsInt)
      .Cases({"dcache_clean_inval_poc", "dcache_inval_poc", "dcache_clean_poc",
              "dcache_clean_pop", "dcache_clean_pou"},
             ABI::StartAndEnd)
      .Default(std::nullopt);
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

using Tokens = std::array<llvm::StringRef, 256>;
constexpr size_t MarkerStride = 256;
// KSYM_NAME_LEN in the extended kallsyms layout. The name stream
// prefixes the symbol type in place of the output buffer's trailing NUL.
constexpr size_t KernelNameLength = 512;
using KernelName = llvm::SmallString<128>;

llvm::ArrayRef<uint8_t> nextEncodedName(llvm::ArrayRef<uint8_t> Bytes,
                                        size_t &Position, bool Extended) {
  if (Position >= Bytes.size())
    return {};
  unsigned Length = Bytes[Position++];
  if (Extended && (Length & 0x80)) {
    if (Position == Bytes.size() || !Bytes[Position] || Bytes[Position] & 0x80)
      return {};
    Length = (Length & 0x7f) | (unsigned(Bytes[Position++]) << 7);
  }
  if (!Length || Length > Bytes.size() - Position)
    return {};
  const auto Encoded = Bytes.slice(Position, Length);
  Position += Length;
  return Encoded;
}

bool expandName(llvm::ArrayRef<uint8_t> Encoded, const auto &Dictionary,
                KernelName &Name) {
  for (uint8_t Token : Encoded) {
    if (Name.size() + Dictionary[Token].size() > KernelNameLength)
      return false;
    Name += Dictionary[Token];
  }
  return Name.size() > 1;
}

// On arm64 the original assembler directive .align 8 aligned each label
// to 256 bytes. Later writers use .balign 8 and then .balign 4.
struct Layout {
  unsigned Alignment;
  unsigned MarkerWidth;
};
constexpr Layout Wide{256, 8}, Standard{8, 4}, Compact{4, 4};

// scripts/kallsyms.c emits 256 NUL-terminated tokens followed by an aligned
// array of u16 offsets. Check every string boundary.
std::optional<size_t> readTokens(llvm::StringRef File, size_t Index,
                                 Tokens &Dictionary) {
  const auto *Offsets = reinterpret_cast<const uint8_t *>(File.data() + Index);
  const uint16_t Last = readLE<uint16_t>(Offsets + 510);
  if (Last < 255 || Last >= Index || readLE<uint16_t>(Offsets) != 0)
    return std::nullopt;
  uint16_t Prev = 0;
  for (unsigned I = 1; I < 256; ++I) {
    const uint16_t Next = readLE<uint16_t>(Offsets + 2 * I);
    if (Next <= Prev)
      return std::nullopt;
    Prev = Next;
  }
  const size_t Alignment =
      Index % Wide.Alignment ? Standard.Alignment : Wide.Alignment;
  for (size_t End = Index; End > Index - Alignment && File[End - 1] == 0;
       --End) {
    const size_t Separator = File.rfind('\0', End - 1);
    if (Separator == llvm::StringRef::npos || Separator + 1 < Last)
      continue;
    const size_t Start = Separator + 1 - Last;
    if (Start % Compact.Alignment)
      continue;
    size_t Offset = 0;
    bool Matches = true;
    for (unsigned I = 0; I < 256; ++I) {
      if (Offset != readLE<uint16_t>(Offsets + 2 * I)) {
        Matches = false;
        break;
      }
      const size_t Zero = File.find('\0', Start + Offset);
      if (Zero >= End) {
        Matches = false;
        break;
      }
      Dictionary[I] = File.slice(Start + Offset, Zero);
      Offset = Zero + 1 - Start;
    }
    if (Matches && Start + Offset == End)
      return Start;
  }
  return std::nullopt;
}

// kallsyms_seqs_of_names is a permutation of 24-bit big-endian indices.
bool validNameIndex(llvm::ArrayRef<uint8_t> Bytes, size_t Count) {
  if (Count > (1U << 24) || Count > Bytes.size() / 3)
    return false;
  llvm::BitVector Seen(Count);
  for (size_t At = 0; At < 3 * Count; At += 3) {
    const unsigned Index = (unsigned(Bytes[At]) << 16) |
                           (unsigned(Bytes[At + 1]) << 8) | Bytes[At + 2];
    if (Index >= Count || Seen.test(Index))
      return false;
    Seen.set(Index);
  }
  return true;
}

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
  std::optional<size_t> BSSStart, BSSStop, EData, ReadOnlyStart, ReadOnlyEnd;
  const auto FlatEntry = flatBootEntry(Bytes);
  ImageMarkers Image;
  std::optional<size_t> HypPhysvirtOffset, HypStart, HypEnd;
  std::vector<std::pair<size_t, std::string>> LinkerAddresses;
  std::vector<NamedRoutine> Routines;
  std::vector<std::pair<size_t, std::string>> ColdParts;
  std::optional<size_t> KVMHostTable, RelaStart, RelaEnd;
  std::vector<std::pair<size_t, std::string>> HostHandlers;
  size_t Position = CountAt + Format.Alignment;
  const size_t Names = Position;
  for (size_t I = 0; I < Count; ++I) {
    if (Position >= Markers ||
        (I % MarkerStride == 0 &&
         Symbols.marker(I / MarkerStride) != Position - Names))
      return std::nullopt;
    const auto Encoded =
        nextEncodedName(Bytes.take_front(Markers), Position, Extended);
    if (Encoded.empty())
      return std::nullopt;
    // Most symbols can be excluded from their first token or two. The
    // remaining names are the only ones whose expansion we need to inspect.
    const llvm::StringRef First = Dictionary[Encoded.front()];
    if (!First.empty()) {
      if (!llvm::StringRef("TtWwRrDdB").contains(First.front()))
        continue;
      const llvm::StringRef Prefix = First.size() == 1 && Encoded.size() > 1
                                         ? Dictionary[Encoded[1]]
                                         : First.drop_front();
      const auto matches = [&](llvm::StringRef Start) {
        return Prefix.starts_with(Start) || Start.starts_with(Prefix);
      };
      // Machine split labels are local text. Test the compressed suffix
      // before expanding a name outside the ordinary routine allowlist.
      if (First.front() == 't' && Dictionary[Encoded.back()].ends_with("d")) {
        llvm::StringRef Suffix = ".cold";
        for (uint8_t Token : llvm::reverse(Encoded)) {
          auto Bytes = Dictionary[Token];
          if (!Suffix.consume_back(Bytes.take_back(Suffix.size())))
            break;
          if (Suffix.empty()) {
            KernelName Name;
            if (expandName(Encoded, Dictionary, Name))
              ColdParts.emplace_back(I,
                                     llvm::StringRef(Name).drop_front().str());
            break;
          }
        }
      }
      if (!Prefix.empty()) {
        switch (Prefix.front()) {
        case '_':
        case 'd':
          break;
        case 'c':
          if (!matches("crc32_") && !matches("copy_") && !matches("cpu_") &&
              !matches("cpuhp_report_idle_dead") &&
              !matches("cpuidle_select") && !matches("ct_idle_") &&
              !matches("clear_page") && !matches("check_and_switch_context") &&
              !matches("create_hyp_mappings"))
            continue;
          break;
        case 'a':
          if (!matches("alt_cb_patch_nops") && !matches("arm64_notify_") &&
              !matches("arm64_serror_panic") && !matches("arch_cpu_idle") &&
              !matches("arch_local_irq_enable"))
            continue;
          break;
        case 'b':
          if (!matches("blkcg_maybe_throttle_current"))
            continue;
          break;
        case 'f':
          if (!matches("fpsimd_") && !matches("finish_ret_to_") &&
              !matches("finish_task_switch") &&
              !matches("flush_smp_call_function_") && !matches("fortify_panic"))
            continue;
          break;
        case 'r':
          if (!matches("rust_begin_unwind") && !matches("rust_panic") &&
              !matches("rust_helper_BUG") && !matches("ret_") &&
              !matches("rcu_irq_") && !matches("rcu_idle_") &&
              !matches("rcu_prepare_for_idle") &&
              !matches("rcu_eqs_enter_common") &&
              !matches("rcu_nocb_flush_deferred_wakeup") &&
              !matches("rcu_note_context_switch") &&
              !matches("read_sanitised_ftr_reg") && !matches("reserved_pg_dir"))
            continue;
          break;
        case 'e':
          if (!matches("el0_") && !matches("el1_") && !matches("el2_") &&
              !matches("enter_vhe"))
            continue;
          break;
        case 'g':
          if (!matches("get_timer_map") && !matches("get_safe_page"))
            continue;
          break;
        case 'h':
          if (!matches("has_spectre_bhb_fw_mitigation") &&
              !matches("hrtimer_cancel"))
            continue;
          break;
        case 'k':
          if (!matches("kthread_exit") && !matches("kretprobe_trampoline") &&
              !matches("kunit_try_catch_throw") && !matches("kallsyms_names") &&
              !matches("ktime_get") && !matches("kvm_skip_instr32") &&
              !matches("kvm_vgic_") && !matches("kvm_timer_vcpu_") &&
              !matches("kvm_arm_init_debug") && !matches("kvm_arm_timer_"))
            continue;
          break;
        case 'v':
          if (!matches("vgic_v3_") && !matches("vectors") && !matches("vpanic"))
            continue;
          break;
        case 'u':
          if (!matches("uao_thread_") && !matches("usercopy_abort"))
            continue;
          break;
        case 'i':
          if (!matches("invalidate_icache_range") && !matches("init_") &&
              !matches("idmap_pg_dir") && !matches("irq_work_run"))
            continue;
          break;
        case 's':
          if (!matches("sync_icache_aliases") && !matches("spectre_") &&
              !matches("skb_") && !matches("switch_to_vhe") &&
              !matches("secondary_") && !matches("shmem_read_header") &&
              !matches("schedule") && !matches("sched_ttwu_pending") &&
              !matches("smccc_soc_init") && !matches("swapper_pg_dir") &&
              !matches("stext") && !matches("start_kernel"))
            continue;
          break;
        case 'm':
          if (!matches("make_task_dead") && !matches("mutate_to_vhe") &&
              !matches("move_huge_pmd") &&
              !matches("mem_cgroup_handle_over_high") &&
              !matches("mte_suspend_enter") &&
              !(FlatEntry && matches("map_kernel")))
            continue;
          break;
        case 'q':
          if (!matches("quiet_vmstat"))
            continue;
          break;
        case 'p':
          if (!matches("psci_0_2_get_version") &&
              !matches("psci_cpu_suspend_enter") &&
              !matches("preempt_schedule") && !matches("primary_entry") &&
              !matches("printk") && !matches("panic"))
            continue;
          break;
        case 't':
          if (!matches("tramp_exit_") && !matches("tramp_pg_dir") &&
              !matches("task_work_run") && !matches("tick_nohz_idle_") &&
              !matches("tick_check_broadcast_expired") &&
              !matches("trace_cpu_idle") && !matches("tlb_remove_table") &&
              !matches("trace_hardirqs_"))
            continue;
          break;
        case 'w':
          if (!matches("work_pending") && !matches("warn_slowpath_") &&
              !matches("walt_ktime_clock") && !matches("wq_worker_waking_up"))
            continue;
          break;
        case 'n':
          if (!matches("nmi_panic_self_stop"))
            continue;
          break;
        case 'l':
          if (!matches("linux_banner") && !matches("lock_release") &&
              !matches("local_cpu_stop"))
            continue;
          break;
        default:
          continue;
        }
      }
    }
    KernelName Name;
    if (!expandName(Encoded, Dictionary, Name))
      continue;
    const llvm::StringRef Symbol = llvm::StringRef(Name).drop_front();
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
    if (llvm::StringRef("TtWw").contains(Type)) {
      if (Symbol == "_text")
        Text = I;
      else if (Symbol == "_stext")
        StartText = I;
      else if (Symbol == "primary_entry" || Symbol == "stext")
        Image.set(Image.BootEntry, I);
      else if (Symbol == "__create_page_tables")
        CreateTables = I;
      else if (Symbol == "__enable_mmu")
        EnableMMU = I;
      else if (Type == 'T' && Symbol == "alt_cb_patch_nops")
        NopCallback = I;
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
      else if (Symbol == "__pi_rela_start")
        RelaStart = I;
      else if (Symbol == "__pi_rela_end")
        RelaEnd = I;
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
  }
  if (RelaStart)
    Symbols.RelaStart = address(*RelaStart);
  if (RelaEnd)
    Symbols.RelaEnd = address(*RelaEnd);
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
  if (NopCallback)
    Symbols.NopCallback = bounds(*NopCallback);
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
  const size_t Alignment = Format.Alignment, Width = Format.MarkerWidth;
  if (Limit < Alignment || Limit % Alignment)
    return std::nullopt;
  const auto marker = [&](size_t At) -> uint64_t {
    return Width == 8 ? readLE<uint64_t>(&Bytes[At])
                      : readLE<uint32_t>(&Bytes[At]);
  };
  // Skip at most one alignment gap. The first marker itself is zero.
  size_t End = Limit;
  while (End > Limit - Alignment + Width && !marker(End - Width))
    End -= Width;
  size_t Start = End - Width;
  uint64_t Value = marker(Start);
  const uint64_t Last = Value;
  while (Value && Start >= Width) {
    Start -= Width;
    const auto Previous = marker(Start);
    if (Previous >= Value)
      return std::nullopt;
    Value = Previous;
  }
  if (Value || Start % Alignment || Last > Start ||
      Start - Last < 2 * Alignment)
    return std::nullopt;
  const size_t NumMarkers = (End - Start) / Width;
  const size_t MinCount = (NumMarkers - 1) * MarkerStride + 1;
  // The last marker points at the final group of at most 256 names, each
  // with a one- or two-byte length. Only this interval can contain the count.
  const size_t BeforeGroup = Start - Last;
  const size_t Padding = 2 * Alignment - 1;
  const size_t LegacyNameBytes = MarkerStride * 256 + Padding;
  const size_t Min =
      BeforeGroup -
      std::min(BeforeGroup, MarkerStride * (KernelNameLength + 2) + Padding);
  for (size_t At = llvm::alignDown(BeforeGroup - Alignment, Alignment);
       At >= Alignment && At >= Min; At -= Alignment) {
    const size_t Count = readLE<uint32_t>(&Bytes[At]);
    if (Count < MinCount || Count - MinCount >= MarkerStride ||
        !llvm::all_of(
            Bytes.slice(At + 4, Alignment - 4), [](uint8_t B) { return !B; }))
      continue;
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
  // Each symbol also needs a u32 offset and at least two encoded name bytes.
  const size_t MaxCount = std::min<size_t>(TokenTable / 9, 1U << 24);
  const size_t MaxBytes = llvm::alignTo(MaxCount * 3, 8);
  for (size_t Size = 8; Size <= MaxBytes; Size += 8) {
    const size_t Sequence = TokenTable - Size;
    const size_t NumMarkers = llvm::divideCeil(Size, 3 * MarkerStride);
    const size_t MarkerBytes = llvm::alignTo(NumMarkers * 4, 8);
    if (Sequence < MarkerBytes)
      break;
    const size_t Markers = Sequence - MarkerBytes;
    const size_t End = Markers + NumMarkers * 4;
    if (readLE<uint32_t>(&Bytes[Markers]) ||
        (NumMarkers > 1 && !readLE<uint32_t>(&Bytes[Markers + 4])) ||
        (End != Sequence && readLE<uint32_t>(&Bytes[End])))
      continue;
    auto Found = readMarkers(Bytes, Sequence, Dictionary, ImageBase,
                             TokenIndexEnd, Standard, Size);
    if (!Found)
      continue;

    // This gap is evidence for a name index only if it contains a permutation.
    const size_t Count = Found->count();
    const auto Padding = Bytes.slice(Sequence + 3 * Count, Size - 3 * Count);
    if (llvm::any_of(Padding, [](uint8_t B) { return B != 0; }))
      continue;
    if (validNameIndex(Bytes.slice(Sequence, Size), Count))
      return Found;
  }
  return std::nullopt;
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
  for (size_t I = 0; I < Dictionary.size(); ++I)
    Dictionary[I] = Symbols.Tokens[I].str();
}

void KernelTextNames::append(va_t Limit, llvm::ArrayRef<uint8_t> Group) {
  Encoded.insert(Encoded.end(), Group.begin(), Group.end());
  Ends.push_back({Limit, Encoded.size()});
}

bool KernelTextNames::supports(size_t Index, va_t Address, uint64_t Length,
                               llvm::StringRef Name) const {
  const auto [Limit, End] = Ends[Index];
  // The following label rules out a crossing, not padding before it.
  // A final label without an upper bound cannot establish an interval.
  if (Length &&
      (Limit <= Address || Limit == InvalidVA || Length > Limit - Address))
    return false;
  size_t Pos = Index ? Ends[Index - 1].End : 0;
  const auto Bytes = llvm::ArrayRef(Encoded).take_front(End);
  while (Pos < End) {
    const auto EncodedName = nextEncodedName(Bytes, Pos, Extended);
    KernelName Spelling;
    if (expandName(EncodedName, Dictionary, Spelling) &&
        llvm::StringRef("TtWw").contains(Spelling.front()) &&
        llvm::StringRef(Spelling).drop_front() == Name)
      return true;
  }
  return false;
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
KernelSymbols::textSymbolAtOrBefore(va_t Address, bool LocalLabel) const {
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
  if (Begin < LinkText)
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
                    : llvm::StringRef("TtWw").contains(Name.front()))) {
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
  for (size_t I = 8; I + 512 <= Bytes.size(); I += 4) {
    const auto First = readLE<uint32_t>(&Bytes[I]);
    if ((First & 0xffff) || !First || (First >> 16) > KernelNameLength + 1)
      continue;
    const auto Start = readTokens(File, I, Dictionary);
    if (!Start || *Start < 8)
      continue;
    if (I % Standard.Alignment == 0 && *Start % Standard.Alignment == 0) {
      if (auto Found = readMarkers(Bytes, *Start, Dictionary, ImageBase,
                                   I + 512, Standard))
        return Found;
      if (I % Wide.Alignment == 0)
        if (auto Found = readMarkers(Bytes, *Start, Dictionary, ImageBase,
                                     I + 512, Wide))
          return Found;
    }
    if (auto Found =
            readMarkers(Bytes, *Start, Dictionary, ImageBase, I + 512, Compact))
      return Found;
    // Only the indexed writer requires a backwards search for the
    // permutation. Try fixed-position marker tables first.
    if (I % Standard.Alignment == 0 && *Start % Standard.Alignment == 0)
      if (auto Found =
              readIndexedNames(Bytes, *Start, Dictionary, ImageBase, I + 512))
        return Found;
  }
  return std::nullopt;
}

} // namespace neverd::linux_arm64
