//===- AArch64LinuxKallsyms.cpp - Embedded arm64 kernel symbols ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads the base-relative symbol and token tables in a flat arm64 Linux Image.
///
//===----------------------------------------------------------------------===//

#include "AArch64LinuxKallsyms.h"

#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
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
      .Case("copy_page", ABI::CopyPage)
      .Case("copy_highpage", ABI::CopyHighPage)
      .Case("copy_user_highpage", ABI::CopyUserHighPage)
      .Cases({"fpsimd_save_state", "fpsimd_load_state"}, ABI::FPSIMDContext)
      .Case("cpu_switch_to", ABI::TaskContextSwitch)
      .Case("__cpu_suspend_enter", ABI::SuspendEnter)
      .Cases({"cpu_do_suspend", "cpu_do_resume"}, ABI::SuspendRegisters)
      .Cases({"ret_from_fork", "__primary_switch", "__primary_switched",
              "secondary_entry", "secondary_startup", "cpu_resume",
              "__bp_harden_hyp_vecs"},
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
      .Case("trace_cpu_idle", ABI::TraceCPUIdle)
      .Case("hrtimer_cancel", ABI::HRTimerCancel)
      .Case("finish_task_switch", ABI::FinishTaskSwitch)
      .Case("rcu_note_context_switch", ABI::RCUNoteContextSwitch)
      .Case("fortify_panic", ABI::FortifyPanic)
      .Case("__fortify_panic", ABI::FortifyPanicSizes)
      .Case("tlb_remove_table", ABI::TLBRemoveTable)
      .Case("get_safe_page", ABI::GetSafePage)
      .Case("move_huge_pmd", ABI::MoveHugePMD)
      .Case("__list_add_valid_or_report", ABI::ListAddCheck)
      .Case("__list_del_entry_valid_or_report", ABI::ListDeleteCheck)
      .Cases({"cpu_hyp_init_features", "cpu_init_hyp_mode"}, ABI::VoidFunction)
      .Case("do_task_dead", ABI::NoReturnVoidFunction)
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
              "abort_guest_exit_start",
              "abort_guest_exit_end",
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
      .Cases({"__cpu_suspend_exit", "__stack_chk_fail", "rcu_irq_enter_irqson",
              "rcu_irq_exit_irqson", "schedule", "task_work_run",
              "fpsimd_restore_current_state", "fpsimd_save_and_flush_cpu_state",
              "mem_cgroup_handle_over_high", "blkcg_maybe_throttle_current",
              "mte_suspend_enter", "rcu_idle_enter", "rcu_idle_exit",
              "kvm_arm_init_debug", "kvm_vgic_init_cpu_hardware",
              "preempt_schedule", "preempt_schedule_notrace"},
             ABI::VoidFunction)
      .Case("flush_smp_call_function_queue", ABI::FlushSMPCallQueue)
      .Cases({"arch_local_irq_enable", "arch_cpu_idle_enter",
              "arch_cpu_idle_exit", "cpuhp_report_idle_dead",
              "default_idle_call", "tick_nohz_idle_enter",
              "tick_nohz_idle_stop_tick", "tick_nohz_idle_restart_tick",
              "tick_nohz_idle_retain_tick", "tick_nohz_idle_exit",
              "flush_smp_call_function_from_idle",
              "rcu_nocb_flush_deferred_wakeup", "schedule_idle"},
             ABI::VoidFunction)
      .Cases({"cpu_pm_enter", "cpu_pm_exit", "smccc_soc_init"},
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

bool expandName(llvm::ArrayRef<uint8_t> Encoded, const Tokens &Dictionary,
                KernelName &Name) {
  for (uint8_t Token : Encoded) {
    if (Name.size() + Dictionary[Token].size() > KernelNameLength)
      return false;
    Name += Dictionary[Token];
  }
  return Name.size() > 1;
}

// scripts/kallsyms.c writes all 256 NUL-terminated tokens, aligns to a
// pointer, then writes the 256 u16 offsets. Check every string boundary.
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
  for (size_t End = Index; End > Index - 8 && File[End - 1] == 0; --End) {
    const size_t Separator = File.rfind('\0', End - 1);
    if (Separator == llvm::StringRef::npos || Separator + 1 < Last)
      continue;
    const size_t Start = Separator + 1 - Last;
    if (Start % 8)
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

// Resolve the name stream against every 256th-symbol marker and the symbol
// count. All addresses are interpreted only after locating the _text symbol.
std::optional<KernelSymbols> readNames(llvm::ArrayRef<uint8_t> Bytes,
                                       const Tokens &Dictionary, size_t CountAt,
                                       size_t Markers, va_t ImageBase,
                                       bool Extended,
                                       std::optional<size_t> TrailingOffsets) {
  const size_t Count = readLE<uint64_t>(&Bytes[CountAt]);
  if (CountAt < 8 || Count > Bytes.size() / 4)
    return std::nullopt;
  const size_t OffsetBytes = llvm::alignTo(Count * 4, 8);
  size_t Addresses, RelativeBaseAt;
  if (TrailingOffsets) {
    Addresses = *TrailingOffsets;
    if (OffsetBytes > Bytes.size() - Addresses ||
        Bytes.size() - Addresses - OffsetBytes < 8)
      return std::nullopt;
    RelativeBaseAt = Addresses + OffsetBytes;
  } else {
    if (OffsetBytes > CountAt - 8)
      return std::nullopt;
    RelativeBaseAt = CountAt - 8;
    Addresses = RelativeBaseAt - OffsetBytes;
  }
  const auto offset = [&](size_t I) {
    return readLE<uint32_t>(&Bytes[Addresses + I * 4]);
  };
  // The relative base is the lowest relative symbol. With ABSOLUTE_PERCPU
  // ordinary kernel offsets are complemented and per-CPU offsets are positive.
  struct NamedRoutine {
    std::string Name;
    size_t Index;
    AArch64LinuxRoutineABI ABI;
  };
  std::optional<size_t> Text, AltStart, AltEnd, BugStart, BugEnd, Banner;
  std::optional<size_t> JumpStart, JumpEnd;
  std::optional<size_t> BSSStart, BSSStop, EData, ReadOnlyStart, ReadOnlyEnd;
  std::optional<size_t> HypPhysvirtOffset, HypStart, HypEnd;
  std::vector<std::pair<size_t, std::string>> LinkerAddresses;
  std::vector<NamedRoutine> Routines;
  std::vector<std::pair<size_t, std::string>> ColdParts;
  std::optional<size_t> KVMHostTable, RelaStart, RelaEnd;
  std::vector<std::pair<size_t, std::string>> HostHandlers;
  size_t Position = CountAt + 8;
  const size_t Names = Position;
  for (size_t I = 0; I < Count; ++I) {
    if (Position >= Markers ||
        (I % MarkerStride == 0 &&
         readLE<uint32_t>(&Bytes[Markers + I / MarkerStride * 4]) !=
             Position - Names))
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
              !matches("cpuidle_select") && !matches("clear_page") &&
              !matches("check_and_switch_context") &&
              !matches("create_hyp_mappings"))
            continue;
          break;
        case 'a':
          if (!matches("arm64_notify_") && !matches("abort_guest_exit_") &&
              !matches("arch_cpu_idle_") && !matches("arch_local_irq_enable"))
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
          if (!matches("ret_") && !matches("rcu_irq_") &&
              !matches("rcu_idle_") &&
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
          if (!matches("kretprobe_trampoline") && !matches("kallsyms_names") &&
              !matches("kvm_skip_instr32") && !matches("kvm_vgic_") &&
              !matches("kvm_timer_vcpu_") && !matches("kvm_arm_init_debug") &&
              !matches("kvm_arm_timer_"))
            continue;
          break;
        case 'v':
          if (!matches("vgic_v3_") && !matches("vectors"))
            continue;
          break;
        case 'u':
          if (!matches("uao_thread_"))
            continue;
          break;
        case 'i':
          if (!matches("invalidate_icache_range") && !matches("init_") &&
              !matches("idmap_pg_dir"))
            continue;
          break;
        case 's':
          if (!matches("sync_icache_aliases") && !matches("spectre_") &&
              !matches("switch_to_vhe") && !matches("secondary_") &&
              !matches("shmem_read_header") && !matches("schedule") &&
              !matches("smccc_soc_init") && !matches("swapper_pg_dir"))
            continue;
          break;
        case 'm':
          if (!matches("mutate_to_vhe") && !matches("move_huge_pmd") &&
              !matches("mem_cgroup_handle_over_high") &&
              !matches("mte_suspend_enter"))
            continue;
          break;
        case 'p':
          if (!matches("psci_0_2_get_version") &&
              !matches("psci_cpu_suspend_enter") &&
              !matches("preempt_schedule"))
            continue;
          break;
        case 't':
          if (!matches("tramp_exit_") && !matches("tramp_pg_dir") &&
              !matches("task_work_run") && !matches("tick_nohz_idle_") &&
              !matches("trace_cpu_idle") && !matches("tlb_remove_table"))
            continue;
          break;
        case 'w':
          if (!matches("work_pending"))
            continue;
          break;
        case 'l':
          if (!matches("linux_banner"))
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
    // A linker assignment inherits the preceding output section's type.
    // The page directories follow either data or executable trampoline text.
    if ((llvm::StringRef("TDRB").contains(Type) && isLinkerAddress(Symbol)) ||
        (Type == 'T' && isVectorTable(Symbol)))
      LinkerAddresses.emplace_back(I, Symbol.str());
    if (Type == 'B' && Symbol == "__bss_stop")
      BSSStop = I;
    if (llvm::StringRef("TtWw").contains(Type)) {
      if (Symbol == "_text")
        Text = I;
      if (Symbol.starts_with("__kvm_nvhe_handle___") ||
          Symbol == "__kvm_nvhe___kvm_hyp_init")
        HostHandlers.emplace_back(I, Symbol.str());
      if (auto ABI = routineABI(Symbol))
        Routines.push_back({Symbol.str(), I, *ABI});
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
  if (!Text || llvm::alignTo(Position, 8) != Markers ||
      !llvm::all_of(Bytes.slice(Position, Markers - Position),
                    [](uint8_t B) { return B == 0; }))
    return std::nullopt;
  const uint32_t TextOffset = offset(*Text);
  const bool PerCPU = int32_t(TextOffset) < 0;
  const uint64_t RelativeBase = readLE<uint64_t>(&Bytes[RelativeBaseAt]);
  const uint64_t TextDelta = PerCPU ? ~TextOffset : TextOffset;
  if (TextDelta > InvalidVA - RelativeBase || (RelativeBase + TextDelta) % 4096)
    return std::nullopt;
  KernelSymbols Symbols;
  Symbols.Offsets = Bytes.slice(Addresses, Count * 4);
  Symbols.Names = Bytes.slice(Names, Position - Names);
  Symbols.Markers =
      Bytes.slice(Markers, llvm::divideCeil(Count, MarkerStride) * 4);
  Symbols.Tokens = Dictionary;
  Symbols.ImageBase = ImageBase;
  Symbols.RelativeBase = RelativeBase;
  Symbols.RelativeBaseField = RelativeBaseAt;
  Symbols.LinkText = RelativeBase + TextDelta;
  Symbols.AbsolutePerCPU = PerCPU;
  Symbols.ExtendedNameLengths = Extended;
  // Relative offsets are address ordered. An absolute-address table can have
  // the same compressed name layout, but its interleaved address halves do
  // not establish relative symbol offsets.
  va_t Previous = 0;
  for (size_t I = 0; I < Count; ++I) {
    const va_t Linked = Symbols.linkedAddress(I);
    if (Linked < Previous ||
        (Linked < RelativeBase && !(PerCPU && int32_t(offset(I)) >= 0)))
      return std::nullopt;
    Previous = Linked;
  }
  const auto imageOffset = [&](size_t I) -> std::optional<uint64_t> {
    const uint32_t Value = offset(I);
    if (PerCPU ? (int32_t(Value) >= 0 || Value > TextOffset)
               : Value < TextOffset)
      return std::nullopt;
    return PerCPU ? TextOffset - Value : Value - TextOffset;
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
  if (EData)
    Symbols.EData = address(*EData);
  // BSS boundaries are virtual addresses beyond the file-backed bytes.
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
  if (JumpStart)
    Symbols.JumpTable = address(*JumpStart);
  if (JumpEnd)
    Symbols.JumpTableEnd = address(*JumpEnd);
  if (Banner)
    Symbols.VersionBanner = address(*Banner);
  if (RelaStart)
    Symbols.RelaStart = address(*RelaStart);
  if (RelaEnd)
    Symbols.RelaEnd = address(*RelaEnd);
  const auto bounds = [&](size_t I) -> std::pair<va_t, uint64_t> {
    const auto Begin = address(I);
    if (!Begin)
      return {InvalidVA, 0};
    size_t Next = I + 1;
    while (Next < Count && offset(Next) == offset(I))
      ++Next;
    const auto End = Next < Count ? address(Next) : std::nullopt;
    return {*Begin, End && *End > *Begin ? *End - *Begin : 0};
  };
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
                                         size_t End, const Tokens &Dictionary,
                                         va_t ImageBase, size_t TokenIndexEnd,
                                         size_t SequenceBytes = 0) {
  if (End < 8)
    return std::nullopt;
  size_t Start = End - 4;
  unsigned Value = readLE<uint32_t>(&Bytes[Start]);
  const unsigned Last = Value;
  while (Value && Start >= 4) {
    Start -= 4;
    const unsigned Previous = readLE<uint32_t>(&Bytes[Start]);
    if (Previous >= Value)
      return std::nullopt;
    Value = Previous;
  }
  if (Value || Start % 8 || Start < Last + uint64_t(16))
    return std::nullopt;
  const size_t NumMarkers = (End - Start) / 4;
  const size_t MinCount = (NumMarkers - 1) * MarkerStride + 1;
  // The last marker points at the final group of at most 256 names, each
  // with a one- or two-byte length. Only this interval can contain the count.
  const size_t BeforeGroup = Start - Last;
  const size_t LegacyNameBytes = MarkerStride * 256 + 15;
  const size_t Min =
      BeforeGroup -
      std::min(BeforeGroup, MarkerStride * (KernelNameLength + 2) + 15);
  for (size_t At = llvm::alignDown(BeforeGroup - 8, 8); At >= 8 && At >= Min;
       At -= 8) {
    const uint64_t Count = readLE<uint64_t>(&Bytes[At]);
    if (Count < MinCount || Count - MinCount >= MarkerStride)
      continue;
    if (SequenceBytes) {
      if (llvm::alignTo(3 * Count, 8) != SequenceBytes)
        continue;
    } else {
      const auto HasSpan = [Count](const KernelSymbols &Symbols) {
        return Symbols.linkedAddress(0) != Symbols.linkedAddress(Count - 1);
      };
      std::optional<KernelSymbols> Legacy;
      if (BeforeGroup - At <= LegacyNameBytes) {
        Legacy = readNames(Bytes, Dictionary, At, Start, ImageBase,
                           /*Extended=*/false, std::nullopt);
        // Zero padding before a modern name stream can pass every ordered
        // offset check as a table of aliases. Prefer a real address span.
        if (Legacy && (Count == 1 || HasSpan(*Legacy)))
          return Legacy;
      }
      // Modern kernels write relative offsets and their base after the
      // token index, with the name count and stream first.
      if (auto Found = readNames(Bytes, Dictionary, At, Start, ImageBase,
                                 /*Extended=*/true, TokenIndexEnd);
          Found && (!Legacy || HasSpan(*Found)))
        return Found;
      if (Legacy)
        return Legacy;
    }
    if (auto Found = readNames(Bytes, Dictionary, At, Start, ImageBase,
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
    auto Found =
        readMarkers(Bytes, End, Dictionary, ImageBase, TokenIndexEnd, Size);
    if (!Found)
      continue;

    // This gap is evidence for a name index only if it contains a permutation.
    const size_t Count = Found->Offsets.size() / 4;
    const auto Padding = Bytes.slice(Sequence + 3 * Count, Size - 3 * Count);
    if (llvm::any_of(Padding, [](uint8_t B) { return B != 0; }))
      continue;
    llvm::BitVector Seen(Count);
    for (size_t At = Sequence; At < Sequence + 3 * Count; At += 3) {
      const unsigned Index = (unsigned(Bytes[At]) << 16) |
                             (unsigned(Bytes[At + 1]) << 8) | Bytes[At + 2];
      if (Index >= Count || Seen.test(Index))
        break;
      Seen.set(Index);
    }
    if (Seen.all())
      return Found;
  }
  return std::nullopt;
}

} // namespace

va_t KernelSymbols::linkedAddress(size_t Index) const {
  const uint32_t Encoded = readLE<uint32_t>(&Offsets[Index * 4]);
  if (AbsolutePerCPU && int32_t(Encoded) >= 0)
    return Encoded;
  return RelativeBase + (AbsolutePerCPU ? ~Encoded : Encoded);
}

void KernelSymbols::forEachAddress(
    llvm::function_ref<void(va_t, va_t, KernelAddressKind)> Visit) const {
  const size_t Count = Offsets.size() / 4;
  size_t Pos = 0;
  for (size_t I = 0; I < Count;) {
    const va_t Start = linkedAddress(I);
    KernelAddressKind Kind = KernelAddressKind::Other;
    do {
      for (uint8_t Token : nextEncodedName(Names, Pos, ExtendedNameLengths)) {
        const llvm::StringRef Bytes = Tokens[Token];
        if (Bytes.empty())
          continue;
        const char Type = Bytes.front();
        if (llvm::StringRef("TtWw").contains(Type))
          Kind = KernelAddressKind::Text;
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
    Visit(ImageBase + (Start - LinkText), End, Kind);
  }
}

std::optional<Symbol> KernelSymbols::textSymbolAtOrBefore(va_t Address) const {
  if (Address < ImageBase || Address - ImageBase > InvalidVA - LinkText)
    return std::nullopt;
  const size_t Count = Offsets.size() / 4;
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
  const size_t Group = First / MarkerStride;
  size_t Pos = readLE<uint32_t>(&Markers[Group * 4]);
  for (size_t I = Group * MarkerStride; I < Next; ++I) {
    const auto Encoded = nextEncodedName(Names, Pos, ExtendedNameLengths);
    if (I < First)
      continue;
    KernelName Name;
    if (expandName(Encoded, Tokens, Name) &&
        llvm::StringRef("TtWw").contains(Name.front())) {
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
  for (size_t I = 8; I + 512 <= Bytes.size(); I += 8) {
    if (readLE<uint16_t>(&Bytes[I]) || !readLE<uint16_t>(&Bytes[I + 2]))
      continue;
    const auto Start = readTokens(File, I, Dictionary);
    if (!Start || *Start < 8)
      continue;
    if (auto Found = readMarkers(Bytes, *Start, Dictionary, ImageBase, I + 512))
      return Found;
    // An odd number of u32 markers leaves four alignment bytes.
    if (readLE<uint32_t>(&Bytes[*Start - 4]) == 0)
      if (auto Found =
              readMarkers(Bytes, *Start - 4, Dictionary, ImageBase, I + 512))
        return Found;
    if (auto Found =
            readIndexedNames(Bytes, *Start, Dictionary, ImageBase, I + 512))
      return Found;
  }
  return std::nullopt;
}

} // namespace neverd::linux_arm64
