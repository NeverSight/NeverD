//===- X86LinuxCall.cpp - Linked Linux assembly helpers ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind register-only machine calls before SSA. These routines are called
/// from inline assembly; neither their results nor their preserved registers
/// can be derived from the platform C convention.
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X86LinuxCall.h"

#include "../abi/MedABIPassDetail.h"
#include "../pass/MedEntryStackOffsets.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/decode/X86/X86LinuxHweight.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/X86/X86LinuxBug.h"
#include "neverd/ir/low/X86/X86LinuxRetpoline.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/X86/X86LinuxFormat.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/support/StringScan.h"
#include "neverd/types/BTFTypeImport.h"
#include "neverd/types/Limits.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>

namespace neverd {

std::optional<uint64_t> x86LinuxDispatchRegister(const BinaryImage &Image,
                                                 const MedOp &Call) {
  const auto Size = getDirectBranchLength(Image.Arch);
  const auto *Code = Image.readVA(Call.Addr, Size);
  if (!Code || Image.hasBytePatchIn(Call.Addr, Size))
    return {};
  const auto Branch = decodeDirectBranch(Image.Arch, Image.Mode, Code, Size,
                                         Call.Addr, {.Calls = true});
  if (!Branch || !Branch->target())
    return {};
  const auto Target = x86LinuxRetpolineRegister(Image, *Branch->target());
  return Target && *Target != x86reg::RSP ? Target : std::nullopt;
}

static X86LinuxCall::Stack i386StackTransfer(llvm::StringRef Name) {
  using Stack = X86LinuxCall::Stack;
  return llvm::StringSwitch<Stack>(Name)
      .Case("call_on_stack", Stack::Callback)
      .Case("__handle_irq", Stack::Interrupt)
      .Case("do_softirq_own_stack", Stack::SoftIRQ)
      .Default(Stack::None);
}

// These declarations pass a complete value in memory even though the
// argument register bank is not exhausted. Keep the physical layout in
// one place for both pre-SSA binding and source-signature validation.
static llvm::ArrayRef<FixedIntegerCallArguments::Parameter>
zstdMemoryParameters(llvm::StringRef Name) {
  using Kind = SourceABICarrierKind;
  // lib/zstd: ZSTD_customMem is a by-value aggregate of three
  // pointers (alloc, free, opaque), a SysV MEMORY argument.
  static constexpr FixedIntegerCallArguments::Parameter Descriptor[] = {
      {Kind::IntegerRegister, x86reg::RDI, 0, 8},
      {Kind::Stack, 0, 8, 8},
      {Kind::Stack, 0, 16, 8},
      {Kind::Stack, 0, 24, 8}};
  if (Name == "ZSTD_customFree" || Name == "ZSTD_customMalloc" ||
      Name == "ZSTD_customCalloc")
    return Descriptor;
  if (Name == "ZSTD_createDCtx_advanced" ||
      Name == "ZSTD_createDStream_advanced")
    return llvm::ArrayRef(Descriptor).drop_front();
  if (Name == "ZSTD_createDDict_advanced") {
    // dict, dictSize and the two 32-bit method / content enums.
    static constexpr FixedIntegerCallArguments::Parameter Dict[] = {
        Descriptor[0],
        {Kind::IntegerRegister, x86reg::RSI, 0, 8},
        {Kind::IntegerRegister, x86reg::RDX, 0, 4},
        {Kind::IntegerRegister, x86reg::RCX, 0, 4},
        Descriptor[1],
        Descriptor[2],
        Descriptor[3]};
    return Dict;
  }
  return {};
}

static bool bitmapSearch(llvm::StringRef Name) {
  return Name == "_find_next_zero_bit" || Name == "_find_next_bit";
}

static llvm::ArrayRef<FixedIntegerCallArguments::Parameter>
extendedVoidParameters(llvm::StringRef Name, Arch TheArch) {
  using Param = FixedIntegerCallArguments::Parameter;
  using Kind = SourceABICarrierKind;
  // drivers/xen/grant-table.c dispatches through a method table. The
  // domain is a u16, the frame an unsigned long. On i386 only readonly
  // is pushed; it does not replace the three register arguments.
  if (Name == "gnttab_grant_foreign_access_ref") {
    static constexpr Param Grant32[] = {
        {Kind::IntegerRegister, x86reg::RAX, 0, 4},
        {Kind::IntegerRegister, x86reg::RDX, 0, 2},
        {Kind::IntegerRegister, x86reg::RCX, 0, 4},
        {Kind::Stack, 0, 4, 4}};
    static constexpr Param Grant64[] = {
        {Kind::IntegerRegister, x86reg::RDI, 0, 4},
        {Kind::IntegerRegister, x86reg::RSI, 0, 2},
        {Kind::IntegerRegister, x86reg::RDX, 0, 8},
        {Kind::IntegerRegister, x86reg::RCX, 0, 4}};
    if (TheArch == Arch::X86)
      return Grant32;
    if (TheArch == Arch::X64)
      return Grant64;
  }
  // kernel/time/timer.c: the lockdep name and key follow the flags even
  // when the selected definition was built without lockdep and ignores them.
  const bool Timer =
      Name == "init_timer_key" || Name == "init_timer_on_stack_key";
  // The wait queue and sleeping lock initializers take (object, name,
  // class key). A build without lockdep may only read the first register.
  const bool LockClass = Name == "__mutex_init" || Name == "__init_rwsem" ||
                         Name == "__init_waitqueue_head" ||
                         Name == "__init_swait_queue_head";
  if (TheArch == Arch::X86) {
    // fs/seq_file.c: a u64 cannot use just ECX under regparm(3).
    // The optional width follows both halves on the stack.
    static constexpr Param StackedPair[] = {
        {Kind::IntegerRegister, x86reg::RAX, 0, 4},
        {Kind::IntegerRegister, x86reg::RDX, 0, 4},
        {Kind::Stack, 0, 4, 4},
        {Kind::Stack, 0, 8, 4},
        {Kind::Stack, 0, 12, 4},
        {Kind::Stack, 0, 16, 4}};
    if (Name == "seq_put_decimal_ull" || Name == "seq_put_decimal_ll")
      return llvm::ArrayRef(StackedPair).take_front(4);
    if (Name == "seq_put_decimal_ull_width" || Name == "seq_put_hex_ll")
      return llvm::ArrayRef(StackedPair).take_front(5);
    // kernel/power/hibernate.c: two ktime_t values, page count, message.
    // kernel/resource.c: device, parent, two wide resource_size_t values.
    // Only the first two physical words are in registers in either case.
    if (Name == "swsusp_show_speed" || Name == "__devm_release_region")
      return StackedPair;
    static constexpr Param Words[] = {
        {Kind::IntegerRegister, x86reg::RAX, 0, 4},
        {Kind::IntegerRegister, x86reg::RDX, 0, 4},
        {Kind::IntegerRegister, x86reg::RCX, 0, 4},
        {Kind::Stack, 0, 4, 4},
        {Kind::Stack, 0, 8, 4},
        {Kind::Stack, 0, 12, 4}};
    // drivers/acpi/osl.c passes the format in EAX and va_list in EDX.
    if (Name == "trace_seq_puts" || Name == "acpi_os_vprintf")
      return llvm::ArrayRef(Words).take_front(2);
    if (Timer || Name == "on_each_cpu_cond_mask")
      return llvm::ArrayRef(Words).take_front(5);
    // drivers/base/core.c passes level, device and a va_format pointer.
    // kernel/trace/trace_seq.c and fs/seq_file.c pass seq, fmt and a
    // va_list by value. Unlike their printf variants these use regparm.
    if (LockClass || Name == "__dev_printk" || Name == "trace_seq_vprintf" ||
        Name == "seq_vprintf" || Name == "trace_check_vprintf" ||
        Name == "bpf_verifier_vlog")
      return llvm::ArrayRef(Words).take_front(3);
    // kernel/panic.c: file, line, caller, taint, regs, args.
    if (Name == "__warn")
      return Words;
    if (Name == "irq_domain_associate_many" ||
        Name == "pcpu_memcg_post_alloc_hook")
      return llvm::ArrayRef(Words).take_front(4);
  } else if (TheArch == Arch::X64) {
    if (LockClass) {
      static constexpr Param Lock64[] = {
          {Kind::IntegerRegister, x86reg::RDI, 0, 8},
          {Kind::IntegerRegister, x86reg::RSI, 0, 8},
          {Kind::IntegerRegister, x86reg::RDX, 0, 8}};
      return Lock64;
    }
    if (Timer) {
      static constexpr Param Timer64[] = {
          {Kind::IntegerRegister, x86reg::RDI, 0, 8},
          {Kind::IntegerRegister, x86reg::RSI, 0, 8},
          {Kind::IntegerRegister, x86reg::RDX, 0, 4},
          {Kind::IntegerRegister, x86reg::RCX, 0, 8},
          {Kind::IntegerRegister, x86reg::R8, 0, 8}};
      return Timer64;
    }
    if (Name == "ZSTD_customFree")
      return zstdMemoryParameters(Name);
    if (Name == "on_each_cpu_cond_mask") {
      // kernel/smp.c: optional predicate, callback, info, wait, cpu mask.
      static constexpr Param OnEachCPU[] = {
          {Kind::IntegerRegister, x86reg::RDI, 0, 8},
          {Kind::IntegerRegister, x86reg::RSI, 0, 8},
          {Kind::IntegerRegister, x86reg::RDX, 0, 8},
          {Kind::IntegerRegister, x86reg::RCX, 0, 1},
          {Kind::IntegerRegister, x86reg::R8, 0, 8}};
      return OnEachCPU;
    }
  }
  return {};
}

static bool takesSecondInt(llvm::StringRef Name) {
  // IRQ vector, socket lock subclass and page order are int-sized
  // even on amd64. The latter two may be constant at every local call.
  return Name == "__common_interrupt" || Name == "lock_sock_nested" ||
         Name == "free_pages";
}

std::optional<unsigned> x86LinuxVoidParameters(llvm::StringRef Name,
                                               Arch TheArch) {
  if (const auto Args = extendedVoidParameters(Name, TheArch); !Args.empty())
    return Args.size();
  // DEFINE_IDTENTRY_IRQ itself takes regs and an unsigned long.
  if (Name == "common_interrupt" || takesSecondInt(Name))
    return 2;
  if (Name == "efi_call_virt_check_flags" || Name == "x86_pmu_stop")
    return 2;
  // drivers/cpufreq/cpufreq.c: the out-of-line part after the
  // suspended/absent checks still forwards the policy to ->stop().
  // Do not apply the prototype to argument-specialized clones.
  if (Name == "cpufreq_stop_governor")
    return 1;
  auto Part = Name;
  if (Part.consume_front("cpufreq_stop_governor.part.") && !Part.empty() &&
      Part.find_first_not_of("0123456789") == llvm::StringRef::npos)
    return 1;
  // arch/x86/xen/suspend.c: a pop into EAX may just discard the
  // wait word after on_each_cpu(). Neither hook returns that value.
  if (Name == "xen_arch_suspend" || Name == "xen_arch_resume")
    return 0;
  // These polling and I/O paths can exit on a test result or a void
  // delay. Neither carries an integer return, on either x86 ABI.
  if (Name == "amd_pmu_check_overflow" || Name == "hfi_disable" ||
      Name == "hibernation_debug_sleep" || Name == "native_io_delay" ||
      Name == "bio_integrity_init")
    return 0;
  if (Name == "amd_pmu_disable_event" || Name == "run_rebalance_domains" ||
      Name == "__bpf_spin_unlock_irqrestore" ||
      Name == "__native_queued_spin_unlock")
    return 1;
  // kernel/locking/spinlock.c: restore consumes the lock pointer and
  // saved unsigned long, even if the definition is not selected.
  if (Name == "pt_buffer_reset_offsets" || Name == "sock_diag_save_cookie" ||
      Name == "_raw_spin_unlock_irqrestore")
    return 2;
  if (TheArch == Arch::X86) {
    if (Name == "ce4100_reset" || Name == "cs5530a_warm_reset" ||
        Name == "neigh_invalidate")
      return 1;
    // arch/x86/kernel/irq_32.c: C regparm, not the raw interrupt frame.
    const auto Stack = i386StackTransfer(Name);
    if (Stack == X86LinuxCall::Stack::SoftIRQ)
      return 0;
    if (Stack != X86LinuxCall::Stack::None)
      return 2;
  }
  // asm/fpu/api.h, kernel/entry/common.c and asm/entry-common.h. A
  // call on a work-flag edge must not acquire the interrupted GPRs as
  // parameters or turn the last task pointer into a return value.
  if (Name == "preempt_schedule" || Name == "preempt_schedule_notrace" ||
      Name == "switch_fpu_return" || Name == "fpregs_assert_state_consistent" ||
      Name == "fpregs_mark_activate" || Name == "schedule" ||
      Name == "fire_user_return_notifiers" || Name == "__stack_chk_fail" ||
      Name == "migrate_disable" || Name == "migrate_enable" ||
      Name == "cpus_read_lock" || Name == "cpus_read_unlock" ||
      Name == "panic_on_rcu_stall" || Name == "kernel_fpu_end" ||
      Name == "irq_enter_rcu" || Name == "irq_exit_rcu" ||
      Name == "thaw_processes" || Name == "syscore_resume" ||
      Name == "mlock_page_drain_local" || Name == "gnttab_request_version" ||
      Name == "xen_enable_sysenter" || Name == "xen_enable_syscall")
    return 0;
  // kernel/cgroup/cpuset.c: this notifier owns its lock pair and does
  // not forward a register bank to the final cpus_read_unlock().
  if (Name == "rebuild_sched_domains")
    return 0;
  // arch/x86/lib/delay.c: dispatch through delay_fn is a void tail
  // transfer even if a scratch register reaches the return thunk.
  if (Name == "exit_to_user_mode_prepare" || Name == "__delay" ||
      Name == "__const_udelay" || Name == "__udelay" || Name == "__ndelay")
    return 1;
  return std::nullopt;
}

namespace {
using namespace x86reg;

llvm::StringRef helperName(const BinaryImage &Image, va_t Target) {
  const auto *S = Image.findSymbolAt(Target);
  if (!S || S->Origin != NameOrigin::Stated || S->IsBoundaryGuess ||
      S->IsSection || !Image.isCodeAddress(Target) ||
      Image.functionHasBytePatch(Target))
    return {};
  // putuser.S exports this inner label as STT_NOTYPE, not STT_FUNC.
  if (!S->IsFunc &&
      !llvm::StringRef(S->Name).starts_with("__put_user_nocheck_"))
    return {};
  return S->Name;
}

bool userWord(llvm::StringRef Name, llvm::StringRef Prefix) {
  if (!Name.consume_front(Prefix))
    return false;
  Name.consume_front("nocheck_");
  return Name == "1" || Name == "2" || Name == "4";
}

// A static-call site can be patched or point at a different implementation.
// Require the linked jump and the complete matching save/call/restore thunk.
bool isPreemptThunk(const BinaryImage &Image, va_t Address,
                    llvm::StringRef Name) {
  if (!Name.consume_front("__SCT__") ||
      (Name != "preempt_schedule" && Name != "preempt_schedule_notrace"))
    return false;
  const auto *Jump = Image.readVA(Address, 5);
  if (!Jump || !Image.isCodeRange(Address, 5))
    return false;
  const auto Branch = decodeDirectBranch(Image.Arch, Image.Mode, Jump, 5,
                                         Address, {.Jumps = true});
  if (!Branch || !Branch->target())
    return false;
  const auto Thunk = x86LinuxPreemptThunk(Image, *Branch->target());
  return Thunk && Thunk->Scheduler == Name;
}

constexpr uint32_t family(uint64_t Reg) { return 1u << (Reg / 8); }
constexpr uint32_t Volatile = family(RAX) | family(RCX) | family(RDX);

X86LinuxCall registers(std::initializer_list<uint64_t> Inputs,
                       std::optional<uint64_t> Output, uint32_t Writes) {
  X86LinuxCall Call;
  for (auto Reg : Inputs)
    Call.Arguments.Parameters.push_back(
        {SourceABICarrierKind::IntegerRegister, Reg, 0, 4});
  Call.Result = Output;
  Call.Preserved = Volatile & ~Writes;
  return Call;
}

uint16_t userStoreBytes(llvm::StringRef Name) {
  if (!Name.consume_front("__put_user_"))
    return 0;
  Name.consume_front("nocheck_");
  return Name == "1" || Name == "2" || Name == "4" || Name == "8"
             ? Name.front() - '0'
             : 0;
}

// arch/x86/lib/putuser.S: the address in CX becomes the status (also on
// the exception-table fixup). The accumulator and any high word survive.
// The exported nocheck entry is an inner label, often STT_NOTYPE.
std::optional<X86LinuxCall> userStore(const BinaryImage &Image,
                                      const Symbol &S) {
  const auto Bytes = userStoreBytes(S.Name);
  if (!Bytes)
    return {};
  const bool Inner = llvm::StringRef(S.Name).starts_with("__put_user_nocheck_");
  if ((!Inner && (!S.IsFunc || !S.Size)) ||
      !Image.isCodeRange(S.Addr, S.Size ? S.Size : 1) ||
      Image.functionHasBytePatch(S.Addr))
    return {};
  X86LinuxCall Call;
  Call.UserStore =
      Inner ? X86LinuxCall::Store::Unchecked : X86LinuxCall::Store::Checked;
  const uint16_t Word = Image.getPointerSize();
  auto &Args = Call.Arguments.Parameters;
  Args.reserve(Bytes > Word ? 3 : 2);
  Args.push_back(
      {SourceABICarrierKind::IntegerRegister, RAX, 0, std::min(Bytes, Word)});
  if (Bytes > Word)
    Args.push_back({SourceABICarrierKind::IntegerRegister, RDX, 0, Word});
  Args.push_back({SourceABICarrierKind::IntegerRegister, RCX, 0, Word});
  Call.Preserved = 0xffffu & ~(family(RCX) | (Inner ? 0 : family(RBX)));
  Call.Result = RCX;
  return Call;
}

// asm/arch_hweight.h and arch/x86/lib/hweight.S: the alternative to
// POPCNT has one accumulator result. RDX is restored even when it was
// scratch inside the helper. A later DL/EDX read is not a second result.
std::optional<X86LinuxCall> hweightCall(const BinaryImage &Image,
                                        const Symbol &S) {
  if (!S.Size && isI386LinuxHweight32(Image, S))
    return registers({RAX}, RAX, family(RAX));
  const bool Wide = S.Name == "__sw_hweight64";
  if ((!Wide && S.Name != "__sw_hweight32") || !S.IsFunc || !S.Size ||
      !Image.isCodeRange(S.Addr, S.Size))
    return std::nullopt;
  const bool X64 = Image.Arch == Arch::X64;
  const auto *Code = Image.readVA(S.Addr, S.Size);
  if (!Code)
    return std::nullopt;
  // hweight32 starts by copying EDI to EAX on amd64. The 64-bit
  // version saves RDI and RDX there, but only ECX on i386.
  const auto Saved = !Wide ? 0x52 : X64 ? 0x57 : 0x51;
  const unsigned Start = X64 && !Wide ? 2 : 0;
  const unsigned Count = X64 && Wide ? 2 : 1;
  const auto Return =
      Code[S.Size - 1] == 0xc3 ? 1u : getDirectBranchLength(Image.Arch);
  if (S.Size < Start + 2 * Count + Return ||
      (Start && (Code[0] != 0x89 || Code[1] != 0xf8)) || Code[Start] != Saved ||
      Code[S.Size - Return - 1] != Saved + 8 ||
      (Count == 2 && (Code[1] != 0x52 || Code[S.Size - Return - 2] != 0x5a)) ||
      !isX86LinuxPlainReturn(Image, S.Addr + S.Size - Return))
    return std::nullopt;
  if (!X64)
    return Wide ? registers({RAX, RDX}, RAX, family(RAX))
                : registers({RAX}, RAX, family(RAX));
  X86LinuxCall Call;
  Call.Result = RAX;
  Call.ResultBytes = Wide ? 8 : 4;
  Call.Preserved = 0xffffu & ~family(RAX);
  Call.Arguments.Parameters.push_back(
      {SourceABICarrierKind::IntegerRegister, RDI, 0, Call.ResultBytes});
  return Call;
}

X86LinuxCall fourRegparmWords() {
  auto Call = registers({RAX, RDX, RCX}, RAX, Volatile);
  Call.Arguments.Parameters.push_back({SourceABICarrierKind::Stack, 0, 4, 4});
  return Call;
}

X86LinuxCall fiveRegparmWords() {
  auto Call = fourRegparmWords();
  Call.Arguments.Parameters.push_back({SourceABICarrierKind::Stack, 0, 8, 4});
  return Call;
}

X86LinuxCall sixRegparmWords() {
  auto Call = fiveRegparmWords();
  Call.Arguments.Parameters.push_back({SourceABICarrierKind::Stack, 0, 12, 4});
  return Call;
}

bool rawPciAccess(llvm::StringRef Name) {
  return Name == "raw_pci_read" || Name == "raw_pci_write";
}

// arch/x86/pci/common.c: both ops tables forward domain, bus, devfn,
// register, length and value. The last word is a pointer only on read.
X86LinuxCall rawPciCall(Arch A, llvm::StringRef Name) {
  const bool X64 = A == Arch::X64;
  auto Call = X64 ? registers({RDI, RSI, RDX, RCX, R8, R9}, RAX, Volatile)
                  : sixRegparmWords();
  if (X64 && Name == "raw_pci_read")
    Call.Arguments.Parameters.back().Bytes = 8;
  Call.BindDefinition = true;
  return Call;
}

// kernel/notifier.c: head, unsigned long event and opaque data all
// occupy full machine words. The result is an int on both ABIs.
X86LinuxCall atomicNotifierCall(Arch A) {
  if (A == Arch::X86)
    return registers({RAX, RDX, RCX}, RAX, Volatile);
  X86LinuxCall Call;
  Call.Result = RAX;
  for (const auto Reg : {RDI, RSI, RDX})
    Call.Arguments.Parameters.push_back(
        {SourceABICarrierKind::IntegerRegister, Reg, 0, 8});
  return Call;
}

// arch/x86/kernel/acpi/boot.c: the device pointer and three dwords
// are passed unchanged to the registered implementation. The fourth
// argument is on the stack only in the regparm kernel.
X86LinuxCall registerGsiCall(Arch A) {
  if (A == Arch::X86)
    return fourRegparmWords();
  X86LinuxCall Call;
  Call.Result = RAX;
  for (const auto Reg : {RDI, RSI, RDX, RCX})
    Call.Arguments.Parameters.push_back(
        {SourceABICarrierKind::IntegerRegister, Reg, 0,
         static_cast<uint16_t>(Reg == RDI ? 8 : 4)});
  return Call;
}

// ACPICA tbdata.c, tbutils.c and tbxfload.c: acpi_status (void).
// In particular, no register left by a diagnostic in a loop is an input.
// An empty BTF prototype alone is not enough: assembly placeholders
// can have implicit inputs. These C interfaces declare a 32-bit result
// and no arguments on both regparm i386 and SysV AMD64. The grant-table
// setup, resume and initialization routines return int, unlike the void
// version negotiation that precedes setup in drivers/xen/grant-table.c.
// include/linux/suspend.h and arch/x86/power/power.h also declare the
// two assembly hibernation hooks as int(void), not register arguments
// inferred from the context that the suspend path saves.
bool nullaryWordResult(llvm::StringRef Name) {
  return Name == "acpi_tb_resize_root_table_list" ||
         Name == "acpi_tb_initialize_facs" ||
         Name == "acpi_tb_load_namespace" || Name == "get_next_ino" ||
         Name == "gnttab_max_grant_frames" || Name == "gnttab_setup" ||
         Name == "gnttab_resume" || Name == "gnttab_init" ||
         Name == "syscore_suspend" || Name == "swsusp_arch_suspend" ||
         Name == "restore_image";
}

// include/linux/tracepoint.h: static_call(tp_func_NAME)(__data, args).
// The iterator replaces __data when there are multiple listeners. Its
// ordinary live-ins therefore cannot prove the trampoline's first word.
struct TracePoint {
  const Symbol *Site = nullptr;
  const Symbol *Key = nullptr;
  const Symbol *Iterator = nullptr;
  const Symbol *Trampoline = nullptr;
  bool Ambiguous = false;
};

struct I386TracePoints {
  llvm::DenseMap<llvm::StringRef, TracePoint> Names;
  llvm::DenseMap<va_t, llvm::StringRef> IndirectThunks;
  va_t Probe = InvalidVA;

  void collect(const Symbol &S) {
    llvm::StringRef Name = S.Name;
    const Symbol *TracePoint::*Field;
    // Per-register labels inside the thunk array are STT_NOTYPE.
    if ((S.IsFunc || !S.Size) && Name.consume_front("__x86_indirect_thunk_")) {
      IndirectThunks.try_emplace(S.Addr, Name);
      return;
    }
    if (S.IsFunc && Name == "__fentry__") {
      Probe = S.Addr;
      return;
    }
    if (S.IsFunc && Name.consume_front("__SCT__tp_func_"))
      Field = &TracePoint::Trampoline;
    else if (S.IsFunc && Name.consume_front("__traceiter_"))
      Field = &TracePoint::Iterator;
    else if (!S.IsFunc && Name.consume_front("__SCK__tp_func_"))
      Field = &TracePoint::Key;
    else if (!S.IsFunc && Name.consume_front("__tracepoint_"))
      Field = &TracePoint::Site;
    else
      return;
    auto &T = Names[Name];
    T.Ambiguous |= T.*Field != nullptr;
    T.*Field = &S;
  }
};

// Reject a trampoline pointing at another implementation, including a
// patched site. Check all three static-call pointers in struct tracepoint,
// not just a same-named pair of functions.
bool linkedTracePoint(const BinaryImage &Image, const TracePoint &T) {
  if (T.Ambiguous || !T.Site || !T.Trampoline || !T.Iterator || !T.Key ||
      T.Site->Size != 36 || T.Key->Size < 4 || !T.Iterator->Size ||
      T.Iterator->Size > limits::kMaxCallSetupStackProofWork ||
      !Image.isCodeRange(T.Iterator->Addr, T.Iterator->Size) ||
      !Image.isDataAddress(T.Site->Addr) || !Image.isDataAddress(T.Key->Addr) ||
      Image.hasBytePatchIn(T.Iterator->Addr, T.Iterator->Size) ||
      Image.hasBytePatchIn(T.Site->Addr, T.Site->Size) ||
      Image.hasBytePatchIn(T.Key->Addr, 4))
    return false;
  using llvm::support::endian::read32le;
  const auto *Site = Image.readVA(T.Site->Addr, T.Site->Size);
  const auto *Key = Image.readVA(T.Key->Addr, 4);
  if (!Site || !Key || read32le(Site + 12) != T.Key->Addr ||
      read32le(Site + 16) != T.Trampoline->Addr ||
      read32le(Site + 20) != T.Iterator->Addr ||
      read32le(Key) != T.Iterator->Addr)
    return false;
  return x86LinuxStaticCallTarget(Image, *T.Trampoline) == T.Iterator->Addr;
}

// Prove the physical event words on the straight-line first dispatch.
// On i386 a wide event argument can leave ECX unused and consume two
// stack words; neither a C arity nor a contiguous regparm prefix suffices.
std::optional<X86LinuxCall> traceDispatch(const BinaryImage &Image,
                                          Decoder &Dec, const TracePoint &T,
                                          const I386TracePoints &Trace) {
  const auto Entry = T.Iterator->Addr;
  const auto Size = T.Iterator->Size;
  const auto *P = Image.readVA(Entry, Size);
  if (!P || Size < 3)
    return std::nullopt;
  size_t I = 0;
  if (P[0] == 0xe8) {
    if (Size < 8 ||
        uint32_t(Entry + 5 + llvm::support::endian::read32le(P + 1)) !=
            Trace.Probe)
      return std::nullopt;
    I = 5;
  }
  if (P[I] != 0x55 || P[I + 1] != 0x89 || P[I + 2] != 0xe5)
    return std::nullopt;
  I += 3;
  std::array<uint16_t, limits::kMaxCallArgs> Stack{};
  unsigned Slots = 0;
  uint16_t DX = 0, CX = 0;
  uint32_t Defined = 0;
  x86_reg Functions = X86_REG_INVALID, Callback = X86_REG_INVALID;
  bool Data = false;
  va_t Exit = 0;
  while (I < Size) {
    DecodedInsn Inst;
    if (!Dec.decodeOne(P + I, Size - I, Entry + I, Inst))
      return std::nullopt;
    I += Inst.Size;
    const auto &X = Inst.Raw->detail->x86;
    switch (Inst.Id) {
    case X86_INS_CALL: {
      if (!Data || !Callback || Exit < Entry + I || Exit >= Entry + Size ||
          (!DX && CX) || (!DX && !Slots) || X.op_count != 1)
        return std::nullopt;
      const auto &Target = X.operands[0];
      if (Target.type == X86_OP_IMM) {
        const auto Addr = uint32_t(Target.imm);
        const auto Reg = mapCapstoneReg(Callback);
        if (!Trace.IndirectThunks.lookup(Addr).equals_insensitive(
                getX86RegName(Reg.Offset, 4)) ||
            !Image.isCodeAddress(Addr) || Image.functionHasBytePatch(Addr))
          return std::nullopt;
      } else if (Target.type != X86_OP_REG || Target.reg != Callback)
        return std::nullopt;
      X86LinuxCall ABI = registers({RAX}, RAX, Volatile);
      auto &Params = ABI.Arguments.Parameters;
      if (DX)
        Params.push_back({SourceABICarrierKind::IntegerRegister, RDX, 0, DX});
      if (CX)
        Params.push_back({SourceABICarrierKind::IntegerRegister, RCX, 0, CX});
      if (Params.size() + Slots > limits::kMaxCallArgs)
        return std::nullopt;
      for (unsigned J = 0; J < Slots; ++J) {
        if (!Stack[J])
          return std::nullopt;
        Params.push_back(
            {SourceABICarrierKind::Stack, 0, 4 * (J + 1), Stack[J]});
      }
      return ABI;
    }
    case X86_INS_JE:
      if (!Functions || Exit || X.op_count != 1 ||
          X.operands[0].type != X86_OP_IMM)
        return std::nullopt;
      Exit = uint32_t(X.operands[0].imm);
      continue;
    case X86_INS_MOV:
    case X86_INS_MOVZX:
    case X86_INS_MOVSX:
    case X86_INS_PUSH:
    case X86_INS_ADD:
    case X86_INS_SUB:
    case X86_INS_LEA:
    case X86_INS_TEST:
    case X86_INS_NOP:
      break;
    default:
      return std::nullopt;
    }
    // The first dispatch must actually load funcs, func and data.
    // A direct call to a different helper is not the callback.
    const auto &Dst = X.operands[0];
    if (Dst.type == X86_OP_REG && (Dst.access & CS_AC_WRITE)) {
      if (Dst.reg == X86_REG_EAX)
        Data = false;
      if (Dst.reg == Callback)
        Callback = X86_REG_INVALID;
    }
    for (const auto &O : llvm::ArrayRef(X.operands, X.op_count)) {
      if (O.type != X86_OP_MEM)
        continue;
      const auto &M = O.mem;
      if (Inst.Id == X86_INS_MOV && Dst.type == X86_OP_REG && O.size == 4 &&
          M.segment == X86_REG_INVALID && M.index == X86_REG_INVALID) {
        if (!Exit && M.base == X86_REG_INVALID &&
            uint32_t(M.disp) == T.Site->Addr + 32)
          Functions = Dst.reg;
        if (Exit && M.base == Functions) {
          if (!M.disp)
            Callback = Dst.reg;
          if (M.disp == 4 && Dst.reg == X86_REG_EAX)
            Data = true;
        }
      }
      if (M.base != X86_REG_EBP || M.disp < 0)
        continue;
      if (M.index != X86_REG_INVALID || M.disp < 8 || M.disp % 4 ||
          M.disp / 4 - 2 >= limits::kMaxCallArgs || O.access != CS_AC_READ ||
          Inst.Id == X86_INS_LEA || O.size > 4)
        return std::nullopt;
      const unsigned Slot = M.disp / 4 - 2;
      Stack[Slot] = std::max<uint16_t>(Stack[Slot], O.size);
      Slots = std::max(Slots, Slot + 1);
    }
    cs_regs Read, Written;
    uint8_t NR, NW;
    if (cs_regs_access(Dec.getHandle(), Inst.Raw, Read, &NR, Written, &NW) !=
        CS_ERR_OK)
      return std::nullopt;
    for (auto R : llvm::ArrayRef(Read, NR)) {
      const auto Reg = mapCapstoneReg(static_cast<x86_reg>(R));
      if ((Reg.Offset == RDX || Reg.Offset == RCX) &&
          !(Defined & family(Reg.Offset))) {
        auto &Width = Reg.Offset == RDX ? DX : CX;
        Width = std::max(Width, Reg.Size);
      }
    }
    for (auto R : llvm::ArrayRef(Written, NW)) {
      const auto Reg = mapCapstoneReg(static_cast<x86_reg>(R));
      if (Reg.Offset == RBP)
        return std::nullopt;
      if (Reg.Offset == RDX || Reg.Offset == RCX)
        Defined |= family(Reg.Offset);
    }
  }
  return std::nullopt;
}

// arch/x86/include/asm/atomic64_32.h binds the same carriers for the
// original and alternative helpers. In particular the accumulator pair
// can be an input/output, an early-clobber result or just scratch.
std::optional<X86LinuxCall> atomic64Call(llvm::StringRef Name, bool &Pair) {
  const bool Legacy = Name.consume_back("_386");
  if (!Legacy && !Name.consume_back("_cx8"))
    return std::nullopt;
  if (Name == "set")
    return registers({RSI, RBX, RCX}, std::nullopt, family(RAX) | family(RDX));
  if (Name == "inc_not_zero")
    return registers({RSI}, RAX, Volatile);
  if (Name == "add_unless")
    return registers({RSI, RAX, RDX, RCX, RDI}, RAX, Volatile);
  if (Legacy && (Name == "inc" || Name == "dec"))
    return registers({RSI}, std::nullopt, Volatile);
  if (Legacy && (Name == "add" || Name == "sub"))
    return registers({RAX, RDX, RCX}, std::nullopt, Volatile);
  if (Name == "read" || Name == "xchg") {
    Pair = true;
    return Name == "read"
               ? registers({RCX}, RAX, family(RAX) | family(RDX))
               : registers({RSI, RBX, RCX}, RAX, family(RAX) | family(RDX));
  }
  if (Name == "add_return" || Name == "sub_return") {
    Pair = true;
    return registers({RAX, RDX, RCX}, RAX, Volatile);
  }
  if (Name == "inc_return" || Name == "dec_return" ||
      Name == "dec_if_positive") {
    Pair = true;
    return registers({RSI}, RAX, Volatile);
  }
  return std::nullopt;
}

// arch/x86/kernel/relocate_kernel_32.S: the local swap helper is
// STT_NOTYPE. It takes the page list and scratch page from the incoming
// stack, not the registers that still contain the pushed values.
bool i386PageSwap(const BinaryImage &Image, const Symbol &S) {
  if (S.Name != "swap_pages" || Image.Arch != Arch::X86 ||
      Image.IsRelocatable || S.IsSection || S.IsBoundaryGuess ||
      S.Origin != NameOrigin::Stated)
    return false;
  constexpr uint8_t Loads[] = {
      0x8b, 0x54, 0x24, 8, // mov edx, [esp+8]
      0x8b, 0x4c, 0x24, 4  // mov ecx, [esp+4]
  };
  if (S.Size < sizeof(Loads) || !Image.isCodeRange(S.Addr, S.Size) ||
      Image.hasBytePatchIn(S.Addr, S.Size))
    return false;
  const auto *Code = Image.readVA(S.Addr, sizeof(Loads));
  return Code && std::equal(std::begin(Loads), std::end(Loads), Code);
}

constexpr FixedIntegerCallArguments::Parameter TwoStackWords[] = {
    {SourceABICarrierKind::Stack, 0, 4, 4},
    {SourceABICarrierKind::Stack, 0, 8, 4}};

// A wrapper and the method it invokes have the same register arity, but
// the method may receive a different object in EAX.
struct ModuleQuery {
  bool Bus;
  bool Info;

  X86LinuxCall abi() const {
    return Info ? registers({RAX, RDX}, RAX, Volatile)
                : registers({RAX, RDX, RCX}, RAX, Volatile);
  }
};

std::optional<ModuleQuery> moduleQuery(llvm::StringRef Name) {
  if (Name == "sfp_get_module_info")
    return ModuleQuery{true, true};
  if (Name == "sfp_get_module_eeprom" ||
      Name == "sfp_get_module_eeprom_by_page")
    return ModuleQuery{true, false};
  if (Name == "ethtool_get_module_info_call")
    return ModuleQuery{false, true};
  if (Name == "ethtool_get_module_eeprom_call")
    return ModuleQuery{false, false};
  return std::nullopt;
}

std::optional<X86LinuxCall> i386LinuxAssemblyCall(const BinaryImage &Image,
                                                  const Symbol &S,
                                                  bool WidePhysical,
                                                  bool WidePte, bool &Pair) {
  const auto Target = S.Addr;
  const llvm::StringRef Name(S.Name);
  if (auto ABI = hweightCall(Image, S))
    return ABI;
  // arch/x86/lib/getuser.S: data:status in EDX:EAX.
  if (userWord(Name, "__get_user_"))
    return registers({RAX}, RAX, family(RAX) | family(RDX));
  if (auto Store = userStore(Image, S))
    return Store;
  auto Atomic = Name;
  if (Atomic.consume_front("atomic64_"))
    return atomic64Call(Atomic, Pair);
  // include/linux/printk.h: vprintk is asmlinkage, even though its
  // own signature is fixed. Both the format and va_list are pushed.
  const bool Print = Name == "vprintk" && S.IsFunc && S.Size &&
                     Image.isCodeRange(S.Addr, S.Size);
  if (Print || i386PageSwap(Image, S)) {
    X86LinuxCall Call;
    if (Print)
      Call.Result = RAX;
    Call.BindDefinition = true;
    Call.Arguments.Parameters.assign(std::begin(TwoStackWords),
                                     std::end(TwoStackWords));
    return Call;
  }
  if (S.IsFunc && S.Size && Image.isCodeRange(S.Addr, S.Size)) {
    // The forwarding method may not be in the caller's selection.
    if (const auto Query = moduleQuery(Name); Query && !Image.IsRelocatable)
      return Query->abi();
    // arch/x86/mm/pat/set_memory.c: PAE pgprot_t occupies EDX:EAX on
    // entry and return, start is in ECX, and four scalar words follow.
    if (WidePte && Name == "static_protections") {
      Pair = true;
      auto Call = sixRegparmWords();
      Call.Arguments.Parameters.push_back(
          {SourceABICarrierKind::Stack, 0, 16, 4});
      Call.BindDefinition = true;
      Call.I386FirstArgumentPair = true;
      return Call;
    }
    // lib/bitmap.c: start is forwarded in ECX on the first iteration;
    // the retry defines a new ECX. The three alignment/count words stay
    // on the stack regardless of which helper bodies are selected.
    if (Name == "bitmap_find_next_zero_area_off") {
      auto Call = sixRegparmWords();
      Call.BindDefinition = true;
      return Call;
    }
    // The netlink header builders forward portid and seq unchanged
    // in DX and CX. The three explicit pushes are the suffix, not the
    // entire signature. Bind the definition even when selected alone.
    if (!Image.IsRelocatable &&
        (Name == "genlmsg_put" || Name == "__nlmsg_put")) {
      auto Call = sixRegparmWords();
      Call.BindDefinition = true;
      return Call;
    }
    // ECX stays live even when forwarded without a local use. Stack
    // words: lenp/ppos for sysctl, length/flags for remote reads, or
    // nid/name after the GFP flags in drivers/base/devres.c.
    if (Name == "proc_dointvec" || Name == "proc_dointvec_minmax" ||
        Name == "__devres_alloc_node" ||
        (!Image.IsRelocatable && Name == "access_remote_vm")) {
      auto Call = fiveRegparmWords();
      Call.BindDefinition = true;
      return Call;
    }
    // The hook, work and timer implementations may only forward the
    // argument. Do not infer (void) from an empty or tail-calling body.
    if (Name == "security_locked_down" || Name == "timer_delete_sync" ||
        Name == "cancel_work_sync") {
      auto Call = registers({RAX}, RAX, Volatile);
      if (Name == "cancel_work_sync")
        Call.ResultBytes = 1;
      Call.BindDefinition = true;
      return Call;
    }
    // drivers/clk/clk-bulk.c can fold to return 0 without an OF node.
    if (Name == "clk_bulk_get_all") {
      auto Call = registers({RAX, RDX}, RAX, Volatile);
      Call.BindDefinition = true;
      return Call;
    }
    // SELinux passes (table, visit, context) even for a null context.
    if (Name == "hashtab_map") {
      auto Call = registers({RAX, RDX, RCX}, RAX, Volatile);
      Call.BindDefinition = true;
      return Call;
    }
    if (Name == "atomic_notifier_call_chain")
      return atomicNotifierCall(Image.Arch);
    // The trace formatter transforms the named format before va_list
    // forwarding. It is a fixed two-register call, not a printf family.
    if (Name == "trace_event_format")
      return registers({RAX, RDX}, RAX, Volatile);
    // lib/seq_buf.c takes the same fixed register list as the void
    // sequence helpers above, but returns an int overflow status.
    if (Name == "seq_buf_vprintf")
      return registers({RAX, RDX, RCX}, RAX, Volatile);
    if (bitmapSearch(Name))
      return registers({RAX, RDX, RCX}, RAX, Volatile);
    if (rawPciAccess(Name))
      return rawPciCall(Image.Arch, Name);
    // arch/x86/events/perf_event.h: both methods take one event. Only
    // update returns u64. The initial static-call trampoline can still
    // be null; validate its shape without binding a mutable destination.
    if (Name == "__SCT__x86_pmu_update" ||
        Name == "__SCT__x86_pmu_set_period") {
      constexpr uint8_t Null[] = {0xc3, 0xcc, 0x90, 0x90, 0x90};
      constexpr uint8_t Marker[] = {0x0f, 0xb9, 0xcc};
      if (S.Size != sizeof(Null) + sizeof(Marker))
        return std::nullopt;
      const auto *Code = Image.readVA(Target, S.Size);
      if (!Code ||
          !std::equal(std::begin(Marker), std::end(Marker),
                      Code + sizeof(Null)) ||
          (Code[0] != 0xe9 &&
           !std::equal(std::begin(Null), std::end(Null), Code)))
        return std::nullopt;
      Pair = Name == "__SCT__x86_pmu_update";
      auto Call = registers({RAX}, RAX, Volatile);
      Call.BindDefinition = Code[0] == 0xc3;
      Call.ResultBytes = Pair ? 8 : 4;
      return Call;
    }
    if (Name == "acpi_register_gsi")
      return registerGsiCall(Image.Arch);
    // arch/x86/pci/pcbios.c: the far call uses the packed devfn and
    // pin/IRQ. Its register exchange is internal to the three-word wrapper.
    if (Name == "pcibios_set_irq_routing") {
      auto Call = registers({RAX, RDX, RCX}, RAX, Volatile);
      Call.BindDefinition = true;
      return Call;
    }
    // The router callback takes router, device, pirq, irq. The unused
    // pirq still occupies ECX; irq cannot slide off the stack into ECX.
    if (Name == "pirq_bios_set") {
      auto Call = fourRegparmWords();
      Call.BindDefinition = true;
      return Call;
    }
    // The C entry points take a fault descriptor, or a pair of
    // pointers. A scratch ECX reaching the call is not a third input.
    const bool TwoPointerPredicate = Name == "icmp_build_probe" ||
                                     Name == "bpf_offload_prog_map_match" ||
                                     Name == "__bpf_offload_dev_match";
    if (Name == "wp_page_copy" || Name == "__sched_setaffinity" ||
        Name == "blk_rq_append_bio" || TwoPointerPredicate) {
      auto Call = Name == "wp_page_copy" ? registers({RAX}, RAX, Volatile)
                                         : registers({RAX, RDX}, RAX, Volatile);
      if (TwoPointerPredicate)
        Call.ResultBytes = 1;
      Call.BindDefinition = true;
      return Call;
    }
    // drivers/video/hdmi.c: frame, buffer and capacity. Computing the
    // length in BL does not insert an extra register before the size.
    if (Name == "hdmi_vendor_infoframe_pack" ||
        Name == "hdmi_vendor_infoframe_pack_only") {
      auto Call = registers({RAX, RDX, RCX}, RAX, Volatile);
      Call.BindDefinition = true;
      return Call;
    }
    // kernel/bpf/tnum.c: a tnum is two u64 fields. Under regparm(3)
    // the entire record goes to the stack. The printers forward the
    // buffer and its size in AX and DX; tnum_in compares two records.
    // tnum_subreg takes a hidden result pointer in AX. The callee
    // only loads the low word of each field, not a packed pair.
    if (Name == "tnum_in" || Name == "tnum_strn" || Name == "tnum_sbin" ||
        Name == "tnum_subreg") {
      const bool Predicate = Name == "tnum_in";
      auto Call = Predicate ? registers({}, RAX, Volatile)
                  : Name == "tnum_subreg"
                      ? registers({RAX}, RAX, Volatile)
                      : registers({RAX, RDX}, RAX, Volatile);
      Call.BindDefinition = true;
      // Keep EAX as the machine result. The predicate is consumed
      // through AL, but either return path can define the whole word.
      for (int I = 1; I <= (Predicate ? 8 : 4); ++I)
        Call.Arguments.Parameters.push_back(
            {SourceABICarrierKind::Stack, 0, I * 4, 4});
      return Call;
    }
    // drivers/pci/access.c: the third regparm input is an output pointer
    // for reads, but only the low byte/word/dword in ECX for writes.
    if (Name.starts_with("pci_")) {
      // Even the weak identity implementation takes and returns a device
      // in EAX. Its body need not write the register at all.
      if (Name == "pci_real_dma_dev") {
        auto Call = registers({RAX}, RAX, Volatile);
        Call.BindDefinition = true;
        return Call;
      }
      // pci_get_device takes two unsigned ints. A first call with
      // a small device ID cannot narrow subsequent IDs to one byte.
      if (Name == "pci_get_device") {
        auto Call = registers({RAX, RDX, RCX}, RAX, Volatile);
        Call.BindDefinition = true;
        return Call;
      }
      const unsigned Width =
          llvm::StringSwitch<unsigned>(Name)
              .Case("pci_write_config_byte", 1)
              .Case("pci_write_config_word", 2)
              .Cases({"pci_write_config_dword", "pci_read_config_byte",
                      "pci_read_config_word", "pci_read_config_dword"},
                     4)
              .Default(0);
      if (Width) {
        auto Call = registers({RAX, RDX, RCX}, RAX, Volatile);
        Call.Arguments.Parameters.back().Bytes = Width;
        return Call;
      }
    }
    // The weak platform hooks return resource_size_t, even when a
    // default implementation returns a small constant without reading
    // either argument. pci_cardbus_resource_alignment is unsigned long.
    if (WidePhysical && (Name == "pci_iov_resource_size" ||
                         Name == "pci_sriov_resource_alignment" ||
                         Name == "pcibios_iov_resource_alignment" ||
                         Name == "pcibios_window_alignment" ||
                         Name == "pcibios_default_alignment")) {
      Pair = true;
      if (Name == "pcibios_default_alignment")
        return registers({}, RAX, Volatile);
      auto Call = registers({RAX, RDX}, RAX, Volatile);
      Call.BindDefinition = Name.starts_with("pcibios_");
      return Call;
    }
    // drivers/thermal/thermal_helpers.c: the second word is the output
    // pointer forwarded unchanged to tz->ops->get_temp.
    if (Name == "__thermal_zone_get_temp")
      return registers({RAX, RDX}, RAX, Volatile);
    // kernel/time/ and drivers/rtc/lib.c return a scalar
    // ktime_t or time64_t in DX:AX. The high word can be the only word
    // read, or be forwarded immediately as part of the next argument.
    if (Name == "acpi_os_get_timer" || Name == "get_jiffies_64" ||
        Name == "ktime_get" || Name == "ktime_get_raw" ||
        Name == "ktime_get_seconds" || Name == "ktime_get_real_seconds" ||
        Name == "ntp_get_next_leap") {
      Pair = true;
      return registers({}, RAX, Volatile);
    }
    // netif_skb_features returns a 64-bit netdev_features_t, including
    // VLAN offload flags in both halves. __sock_gen_cookie returns u64.
    // resource_alignment returns a pair only for 64-bit resource_size_t.
    if (Name == "stable_page_flags" || Name == "__delayacct_blkio_ticks" ||
        Name == "__percpu_counter_sum" || Name == "rtc_tm_to_time64" ||
        Name == "ktime_get_with_offset" ||
        Name == "ktime_get_coarse_with_offset" || Name == "__sock_gen_cookie" ||
        Name == "netif_skb_features" ||
        (WidePhysical && Name == "resource_alignment")) {
      Pair = true;
      return registers({RAX}, RAX, Volatile);
    }
    // block/blk-throttle.c: the limiter returns u64 in EDX:EAX.
    // The caller forwards the entire rate and adds elapsed jiffies in
    // ECX to compute the u64 allowance.
    if (Name == "tg_bps_limit" || Name == "calculate_bytes_allowed") {
      Pair = true;
      return Name == "tg_bps_limit" ? registers({RAX, RDX}, RAX, Volatile)
                                    : registers({RAX, RDX, RCX}, RAX, Volatile);
    }
    // A tracing-map element and index, mm and address, or the reference
    // pointer and HPET selector all return a full u64 in EDX:EAX.
    if (Name == "tracing_map_read_sum" || Name == "tracing_map_read_var" ||
        Name == "tracing_map_read_var_once" ||
        Name == "perf_get_pgtable_size" || Name == "tsc_read_refs") {
      Pair = true;
      return registers({RAX, RDX}, RAX, Volatile);
    }
    // lib/vsprintf.c: unlike simple_strtoull the bounded parsers take
    // a length before endp, pushing the base onto the stack.
    if (Name == "simple_strntoull" || Name == "simple_strntoll") {
      Pair = true;
      return fourRegparmWords();
    }
    // kernel/dma/Kconfig selects a 64-bit dma_addr_t for PHYS_ADDR_T_64BIT.
    // Do not widen an i386 result on the basis of the helper name alone.
    if (Name == "dma_map_page_attrs") {
      Pair = WidePhysical;
      return sixRegparmWords();
    }
    // kernel/time/namespace.c: clockid, both halves of ktime_t, then
    // the offsets pointer. Only the returned duration is in DX:AX.
    if (Name == "do_timens_ktime_to_host") {
      Pair = true;
      return fourRegparmWords();
    }
    // fs/read_write.c: file and both halves of offset fill the registers.
    // whence and any loff_t bounds follow on the stack. A checked wrapper
    // returns either the full helper result or the full negative error.
    if (Name == "vfs_llseek" || Name == "no_seek_end_llseek" ||
        Name == "fixed_size_llseek" || Name == "no_seek_end_llseek_size" ||
        Name == "generic_file_llseek_size") {
      Pair = true;
      auto Call = Name == "vfs_llseek" || Name == "no_seek_end_llseek"
                      ? fourRegparmWords()
                      : sixRegparmWords();
      if (Name == "generic_file_llseek_size")
        for (int Offset : {16, 20})
          Call.Arguments.Parameters.push_back(
              {SourceABICarrierKind::Stack, 0, Offset, 4});
      Call.BindDefinition = true;
      return Call;
    }
    // net/core/secure_seq.c forwards SipHash's full 64-bit result.
    // Record the inputs too: a selected definition can have no callers
    // to establish demand for the high half.
    if (Name == "secure_ipv4_port_ephemeral" ||
        Name == "secure_ipv6_port_ephemeral") {
      Pair = true;
      auto Call = registers({RAX, RDX, RCX}, RAX, Volatile);
      Call.Arguments.Parameters.back().Bytes = 2;
      return Call;
    }
    if (Name == "__siphash_aligned" || Name == "__siphash_unaligned") {
      Pair = true;
      return registers({RAX, RDX, RCX}, RAX, Volatile);
    }
    // kernel/time/time.c: u64 conversions consume and produce EDX:EAX.
    // Do not conflate these with conversions returning unsigned long.
    if (Name == "jiffies_64_to_clock_t" || Name == "jiffies64_to_nsecs" ||
        Name == "jiffies64_to_msecs" || Name == "nsecs_to_jiffies64" ||
        Name == "nsec_to_clock_t") {
      Pair = true;
      return registers({RAX, RDX}, RAX, Volatile);
    }
    // kernel/trace/bpf_trace.c: map and both halves of flags fill
    // EAX:EDX:ECX. The metadata, its u64 size, the context, its u64
    // size and the copy callback follow in seven consecutive words.
    if (Name == "bpf_event_output") {
      Pair = true;
      auto Call = sixRegparmWords();
      for (int Offset = 16; Offset <= 28; Offset += 4)
        Call.Arguments.Parameters.push_back(
            {SourceABICarrierKind::Stack, 0, Offset, 4});
      Call.BindDefinition = true;
      return Call;
    }
    // A u64 cannot fit in the last regparm slot. The EAX/EDX prefix
    // can itself be a pair or two unrelated words. Whether the result
    // needs EDX is independent of that choice.
    struct StackedABI {
      int Words;
      bool FirstPair;
      bool ReturnsPair;
    };
    const auto Stack =
        llvm::StringSwitch<StackedABI>(Name)
            .Cases({"ktime_add_safe", "to_ratio", "div64_u64",
                    "__mptcp_expand_seq"},
                   {2, true, true})
            .Cases({"is_ISA_range", "memtype_free", "memtype_erase"},
                   {2, true, false})
            .Cases({"xxh64", "__blkg_prfill_u64", "passthru_features_check"},
                   {2, false, true})
            .Cases({"num_to_str", "__inet_hash_connect"}, {3, false, false})
            .Case("mtrr_type_lookup", {3, true, false})
            // The DMA limit is always u64. Only the result is dma_addr_t.
            .Case("iommu_dma_alloc_iova", {3, false, WidePhysical})
            .Cases({"calc_pmtimer_ref", "memtype_reserve"}, {4, true, false})
            // Three netdev_features_t masks; ECX cannot hold half a mask.
            .Case("netdev_increment_features", {4, true, true})
            // sk, u32, stacked u64, u32 and another stacked u64.
            .Case("bpf_kfunc_call_test1", {5, false, true})
            // BPF_CALL_5 receives five u64 registers. The first lives
            // in EDX:EAX even when the body uses only its pointer half.
            .Cases({"bpf_skb_event_output", "bpf_xdp_event_output",
                    "bpf_event_output_data"},
                   {8, true, true})
            .Default({});
    if (Stack.Words) {
      Pair = Stack.ReturnsPair;
      auto Call = registers({RAX, RDX}, RAX, Volatile);
      Call.BindDefinition = true;
      Call.I386FirstArgumentPair = Stack.FirstPair;
      for (int I = 1; I <= Stack.Words; ++I)
        Call.Arguments.Parameters.push_back(
            {SourceABICarrierKind::Stack, 0, I * 4, 4});
      return Call;
    }
    if (nullaryWordResult(Name))
      return registers({}, RAX, Volatile);
    // __alloc_pages takes nodemask on the stack, even when a non-NUMA
    // build ignores preferred_nid in ECX. ACPICA's walkers likewise take
    // three register arguments and a stacked flag or context.
    // mm/shmem.c: shmem_get_folio(inode, index, &folio, sgp). The stacked
    // mode must not displace the live index or the ECX output address.
    // The pushed word may also be a wake key, a match callback or the
    // ACPICA object type after the three debug-location operands.
    if (Name == "__wake_up" || Name == "bus_find_device" ||
        Name == "acpi_ut_create_internal_object_dbg" ||
        Name == "__alloc_pages" || Name == "acpi_ns_build_normalized_path" ||
        Name == "acpi_walk_resources" || Name == "shmem_get_folio") {
      auto Call = fourRegparmWords();
      Call.BindDefinition = true;
      return Call;
    }
    // The pathname wrapper receives no_trailing in DL and forwards it
    // as the fourth word of both path-builder calls. It is an argument
    // of the wrapper, not ambient machine state.
    if (Name == "acpi_ns_get_normalized_pathname") {
      auto Call = registers({RAX, RDX}, RAX, Volatile);
      Call.Arguments.Parameters.back().Bytes = 1;
      Call.BindDefinition = true;
      return Call;
    }
    // drivers/base/devres.c: dev, release, match, match_data.
    if (Name == "devres_release")
      return fourRegparmWords();
    // SETcc only defines the low byte. A subsequent MOV of its full
    // register into EAX does not make the old high bytes parameters.
    // net/ipv4/fib_trie.c: update_suffix returns the new u8 length
    // stored in the node. Neither the stride nor the index is a high word.
    if (Name == "update_suffix" || Name == "kprobe_disarmed" ||
        Name == "bpf_helper_changes_pkt_data" ||
        Name == "acpi_dev_ready_for_enumeration" ||
        Name == "tick_check_replacement" || Name == "pm_wakeup_pending" ||
        Name == "nh_dump_filtered") {
      auto Call = Name == "pm_wakeup_pending" ? registers({}, RAX, Volatile)
                  : Name == "tick_check_replacement"
                      ? registers({RAX, RDX}, RAX, Volatile)
                  : Name == "nh_dump_filtered"
                      ? registers({RAX, RDX, RCX}, RAX, Volatile)
                      : registers({RAX}, RAX, Volatile);
      // net/ipv4/nexthop.c: the address family is a u8 in CL.
      if (Name == "nh_dump_filtered")
        Call.Arguments.Parameters.back().Bytes = 1;
      Call.ResultBytes = 1;
      Call.BindDefinition = true;
      return Call;
    }
    // lib/vsprintf.c: a format cursor and a printf_spec pointer.
    if (Name == "format_decode") {
      auto Call = registers({RAX, RDX}, RAX, Volatile);
      Call.BindDefinition = true;
      return Call;
    }
    // Without evidence of a wide physical address, a resource may
    // fit in ECX. Do not apply the six-word layout to that kernel.
    if (Name == "__devm_release_region" && !WidePhysical)
      return std::nullopt;
    if (auto Count = x86LinuxVoidParameters(Name, Image.Arch)) {
      if (*Count > 2) {
        const auto Params = extendedVoidParameters(Name, Image.Arch);
        X86LinuxCall Call;
        Call.Arguments.Parameters.assign(Params.begin(), Params.end());
        return Call;
      }
      auto ABI = *Count == 2 ? registers({RAX, RDX}, std::nullopt, Volatile)
                 : *Count    ? registers({RAX}, std::nullopt, Volatile)
                             : registers({}, std::nullopt, Volatile);
      // A declaration alone never proves that this build changes stacks.
      ABI.Transfer = i386StackTransfer(Name);
      return ABI;
    }
  }
  // These PnP queries have prototypes (void). A partial AL definition
  // (the boolean result or a byte-wide port write in the body) does not
  // consume an EAX argument.
  if (S.Size &&
      (Name == "x86_pnpbios_disabled" || Name == "isapnp_isolate_rdp_select")) {
    auto Call = registers({}, RAX, Volatile);
    if (Name == "x86_pnpbios_disabled")
      Call.ResultBytes = 1;
    return Call;
  }
  if (isPreemptThunk(Image, Target, Name) ||
      isX86LinuxPreemptDefinition(Image, Target, Name))
    return registers({}, std::nullopt, 0);
  return std::nullopt;
}

bool i386LinuxPairResult(llvm::StringRef Name, bool WidePhysical) {
  if (Name == "memblock_phys_alloc_range" || Name == "__find_max_addr")
    return WidePhysical;
  // Const-propagating a fixed MSR number changes the inputs, not the
  // unsigned long long result. Do not match arbitrary dot suffixes.
  if (Name == "native_read_msr" || Name == "native_apic_icr_read")
    return true;
  if (Name.consume_front("native_read_msr.constprop."))
    return !Name.empty() &&
           Name.find_first_not_of("0123456789") == llvm::StringRef::npos;
  return userWord(Name, "__get_user_") ||
         llvm::StringSwitch<bool>(Name)
             .Cases({"memparse", "simple_strtoull", "simple_strtoll"}, true)
             .Cases({"prb_next_seq", "pvclock_clocksource_read"}, true)
             .Cases({"siphash_1u64", "siphash_2u64", "siphash_3u64",
                     "siphash_4u64", "siphash_1u32", "siphash_3u32"},
                    true)
             .Default(false);
}
// PV_CALLEE_SAVE_REGS_THUNK saves the caller-saved integer registers
// except AX, calls the native helper, then restores them in reverse.
// The unlock is void but AX is still scratch. In particular the caller
// can consume a previously saved flags word in DX after the call.
bool isCalleeSaveThunk(const BinaryImage &Image, const Symbol &S,
                       llvm::StringRef Native) {
  constexpr uint8_t Save[] = {0x51, 0x52, 0x56, 0x57, 0x41, 0x50,
                              0x41, 0x51, 0x41, 0x52, 0x41, 0x53};
  constexpr uint8_t Restore[] = {0x41, 0x5b, 0x41, 0x5a, 0x41, 0x59,
                                 0x41, 0x58, 0x5f, 0x5e, 0x5a, 0x59};
  constexpr uint8_t Save32[] = {0x55, 0x89, 0xe5, 0x51};
  constexpr uint8_t Restore32[] = {0x59, 0x5d};
  const bool I386 = Image.Arch == Arch::X86;
  const llvm::ArrayRef<uint8_t> Prefix =
      I386 ? llvm::ArrayRef(Save32) : llvm::ArrayRef(Save);
  const llvm::ArrayRef<uint8_t> Suffix =
      I386 ? llvm::ArrayRef(Restore32) : llvm::ArrayRef(Restore);
  const auto Size = Prefix.size() + 5 + Suffix.size();
  const auto *Code = Image.readVA(S.Addr, Size);
  if (S.Size <= Size || !Code || !Image.isCodeRange(S.Addr, Size) ||
      !std::equal(Prefix.begin(), Prefix.end(), Code) ||
      !std::equal(Suffix.begin(), Suffix.end(), Code + Prefix.size() + 5) ||
      !isX86LinuxPlainReturn(Image, S.Addr + Size))
    return false;
  const auto Call =
      decodeDirectBranch(Image.Arch, Image.Mode, Code + Prefix.size(), 5,
                         S.Addr + Prefix.size(), {.Calls = true});
  return Call && Call->target() && helperName(Image, *Call->target()) == Native;
}

using SelectedSymbols = llvm::DenseMap<va_t, const Symbol *>;

void discardConflictingAliases(const BinaryImage &Image, X86LinuxCalls &Calls,
                               SelectedSymbols &Selected) {
  // Match findSymbolAt's first non-section identity without rescanning a
  // vmlinux symbol table once for every candidate.
  for (const auto &S : Image.Symbols) {
    if (Selected.empty())
      break;
    if (S.IsSection)
      continue;
    const auto It = Selected.find(S.Addr);
    if (It == Selected.end())
      continue;
    // The start marker shares the first trampoline's address, not
    // its function identity. An actual competing definition still wins.
    if (!S.IsFunc && !S.Size && S.Name == "__static_call_text_start" &&
        llvm::StringRef(It->second->Name).starts_with("__SCT__tp_func_"))
      continue;
    if (It->second != &S) {
      Calls.Direct.erase(S.Addr);
      if (Calls.GetUser64 == S.Addr)
        Calls.GetUser64 = InvalidVA;
      if (Calls.GetUser64NoCheck == S.Addr)
        Calls.GetUser64NoCheck = InvalidVA;
      Calls.Pairs.erase(S.Addr);
    }
    Selected.erase(It);
  }
}

constexpr uint64_t XenRegisters[] = {RAX, RDI, RSI, RDX, R10, R8};

// include/xen/interface/xen.h and arch/x86/include/asm/xen/hypercall.h.
// Counts are amd64 payload words, not C arguments of the inline wrapper.
// sched_op has both a two-word and a three-word form (suspend); do not
// infer its arity from the selector alone.
unsigned xenPayloadWords(uint64_t Selector,
                         std::optional<uint64_t> Command = std::nullopt) {
  switch (Selector) {
  case 0:  // set_trap_table
  case 7:  // platform_op
  case 9:  // get_debugreg
  case 48: // x86 arch_0: mca
    return 1;
  case 2:  // set_gdt
  case 8:  // set_debugreg
  case 10: // update_descriptor
  case 12: // memory_op
  case 13: // multicall
  case 15: // set_timer_op
  case 17: // xen_version
  case 21: // vm_assist
  case 25: // set_segment_base
  case 30: // callback_op
  case 32: // event_channel_op
  case 33: // physdev_op
  case 34: // hvm_op
  case 40: // xenpmu_op
    return 2;
  case 14: // update_va_mapping
  case 18: // console_io
  case 20: // grant_table_op
  case 24: // vcpu_op
  case 41: // dm_op
    return 3;
  case 1:  // mmu_update
  case 26: // mmuext_op
    return 4;
  case 29: // sched_op: SCHEDOP_shutdown may carry the suspend MFN in DX.
    // include/xen/interface/sched.h. Unknown commands are not evidence
    // for the ordinary two-argument wrapper.
    return Command && (*Command <= 1 || (*Command >= 3 && *Command <= 7)) ? 2
                                                                          : 5;
  default:
    return 5;
  }
}

// asm/paravirt.h: halt, cache, CR2/CR3 and page stores are PVOP_VCALLs;
// the page-table word conversions are PVOP_*CALLEE1. Match the whole
// linked helper including its return, without assuming a pv_ops layout.
std::optional<X86LinuxCalls::Paravirt::Contract>
nativeParavirtCall(const BinaryImage &Image, const Symbol &S) {
  using ABI = X86LinuxCalls::Paravirt::Contract;
  const llvm::StringRef Name = S.Name;
  const bool PageWord = Name == "_paravirt_ident_64";
  const bool ReadCR2 = Name == "pv_native_read_cr2";
  if (!PageWord && !ReadCR2 && !Name.starts_with("native_") &&
      Name != "pv_native_write_cr2")
    return std::nullopt;
  const bool Halt = Name == "native_halt";
  const bool SafeHalt = S.Name == "native_safe_halt";
  const bool Cache = S.Name == "native_wbinvd";
  const bool CR2 = S.Name == "pv_native_write_cr2";
  const bool PageStore = Name == "native_set_pte" || Name == "native_set_pmd" ||
                         Name == "native_set_pud" || Name == "native_set_p4d" ||
                         Name == "native_set_pgd";
  if (!PageWord && !PageStore && !Halt && !SafeHalt && !Cache && !CR2 &&
      !ReadCR2 && S.Name != "native_write_cr3")
    return std::nullopt;
  if (!S.Size || !Image.isCodeRange(S.Addr, S.Size) ||
      Image.hasBytePatchIn(S.Addr, S.Size))
    return std::nullopt;
  const auto *Code = Image.readVA(S.Addr, S.Size);
  if (!Code)
    return std::nullopt;
  llvm::ArrayRef<uint8_t> Body(Code, S.Size);
  if (PageWord || PageStore) {
    // MOV RAX,RDI for PTE_IDENT, MOV [RDI],RSI for PVOP_VCALL2.
    // Neither initializer proves what a replacement will do.
    if (Body.size() < 3 || Body[0] != 0x48 || Body[1] != 0x89 ||
        Body[2] != (PageWord ? 0xf8 : 0x37))
      return std::nullopt;
    Body = Body.drop_front(3);
  } else if (ReadCR2) {
    // PVOP_ALT_CALLEE0(mmu.read_cr2) returns the fault address in AX.
    // A CR3 read has an ordinary clobber set, even with a similar body.
    if (Body.size() < 3 || Body[0] != 0x0f || Body[1] != 0x20 ||
        Body[2] != 0xd0)
      return std::nullopt;
    Body = Body.drop_front(3);
  } else if (Halt || SafeHalt) {
    // x86_idle_clear_cpu_buffers: the unpatched short jump crosses one
    // RIP-relative VERW. It changes neither the GPR inputs nor the result.
    if (Body.size() >= 9 && Body[0] == 0xeb && Body[1] == 7 &&
        Body[2] == 0x0f && Body[3] == 0x00 && Body[4] == 0x2d)
      Body = Body.drop_front(9);
    if (SafeHalt) {
      if (Body.empty() || Body.front() != 0xfb)
        return std::nullopt;
      Body = Body.drop_front();
    }
    if (Body.empty() || Body.front() != 0xf4)
      return std::nullopt;
    Body = Body.drop_front();
  } else if (Cache) {
    if (Body.size() < 2 || Body[0] != 0x0f || Body[1] != 0x09)
      return std::nullopt;
    Body = Body.drop_front(2);
  } else {
    if (Body.size() < 3 || Body[0] != 0x0f || Body[1] != 0x22 ||
        Body[2] != (CR2 ? 0xd7 : 0xdf))
      return std::nullopt;
    Body = Body.drop_front(3);
  }
  if (Body.empty() ||
      Body.size() !=
          (Body.front() == 0xc3 ? 1u : getDirectBranchLength(Image.Arch)) ||
      !isX86LinuxPlainReturn(Image, S.Addr + (S.Size - Body.size())))
    return std::nullopt;
  if (ReadCR2)
    return ABI::ReadCR2;
  if (PageWord)
    return ABI::PageWord;
  if (PageStore)
    return ABI::PageStore;
  return (Halt || SafeHalt || Cache) ? ABI::Void : ABI::VoidDI;
}

// A paravirt slot is mutable. Its initial contents alone do not prove a
// calling convention. Link the patch record, actual indirect instruction,
// exact slot of pv_ops and its initial native helper together.
struct ParavirtIndex {
  using ABI = X86LinuxCalls::Paravirt::Contract;
  bool Ambiguous = false;
  const Symbol *Table = nullptr;
  llvm::DenseMap<va_t, ABI> Helpers;

  void collect(const BinaryImage &Image, const Symbol &S) {
    if (!S.IsFunc) {
      if (S.Name == "pv_ops") {
        Ambiguous |= Table != nullptr;
        Table = &S;
      }
      return;
    }
    llvm::StringRef Native(S.Name);
    if (!Native.consume_front("__raw_callee_save_"))
      return;
    const bool Unlock = Native == "__native_queued_spin_unlock";
    if ((Unlock || Native == "__native_vcpu_is_preempted") &&
        !Image.functionHasBytePatch(S.Addr) &&
        isCalleeSaveThunk(Image, S, Native))
      Helpers.try_emplace(S.Addr,
                          Unlock ? ABI::SpinUnlock : ABI::VcpuPreempted);
  }

  // An out-of-line PVOP wrapper may consist solely of the typed slot
  // call and a plain return. A zero-extension of EDI is valid only when
  // the first parameter is itself a 32-bit value (checked at binding).
  static void indexWrapper(const BinaryImage &Image, X86LinuxCalls &Calls,
                           va_t PC, va_t Slot) {
    constexpr unsigned CallSize = 6;
    const va_t Return = PC + CallSize;
    if (!isX86LinuxPlainReturn(Image, Return))
      return;
    const auto *S = Image.findSymbolAt(PC);
    if (!S && PC >= 2) {
      const auto *Prefix = Image.readVA(PC - 2, 2);
      if (Prefix && Prefix[0] == 0x89 && Prefix[1] == 0xff)
        S = Image.findSymbolAt(PC - 2);
    }
    if (!S || !S->IsFunc || S->IsBoundaryGuess || S->IsSection ||
        S->Origin != NameOrigin::Stated || S->Name.empty() ||
        S->Size != Return - S->Addr +
                       (*Image.readVA(Return, 1) == 0xc3
                            ? 1u
                            : getDirectBranchLength(Image.Arch)) ||
        !Image.isCodeRange(S->Addr, S->Size))
      return;
    Calls.ParavirtWrappers.try_emplace(S->Addr, Slot);
  }

  void publish(const BinaryImage &Image, X86LinuxCalls &Calls) const {
    const auto *Section = Image.getSectionByName(".parainstructions");
    const bool I386 = Image.Arch == Arch::X86;
    const unsigned Word = I386 ? 4 : 8;
    const unsigned Record = 2 * Word;
    if (Ambiguous || !Section || !Section->Size || Section->Size % Record ||
        Section->Size != Section->FileSz ||
        Image.hasBytePatchIn(Section->VA, Section->Size))
      return;
    const auto *Bytes = Image.readVA(Section->VA, Section->Size);
    if (!Bytes)
      return;
    const bool Wrappers = !I386 && Calls.Callbacks && !Image.IsRelocatable;
    if (!Table || Table->Size < Word || (Helpers.empty() && !Wrappers))
      return;
    using namespace llvm::support;
    const auto ReadWord = [I386](const uint8_t *P) -> va_t {
      return I386 ? endian::read32le(P) : endian::read64le(P);
    };
    for (uint64_t I = 0; I < Section->Size; I += Record) {
      const auto *Site = Bytes + I;
      const va_t PC = ReadWord(Site);
      const uint64_t Offset = Site[Word] * Word;
      if (Site[Word + 1] != 6 || PC > UINT64_MAX - 6 ||
          Offset > Table->Size - Word || Table->Addr > UINT64_MAX - Offset)
        continue;
      const va_t Slot = Table->Addr + Offset;
      const auto *Value = Image.readVA(Slot, Word);
      if (!Value || Image.hasBytePatchIn(Slot, Word))
        continue;
      const auto It = Helpers.find(ReadWord(Value));
      if (It == Helpers.end() && !Wrappers)
        continue;
      // asm/paravirt_types.h: the 32-bit callee-save call may
      // clobber EAX and EDX. The wrapper must save ECX.
      constexpr uint16_t Ret32 = (1u << 0) | (1u << 2);
      if (I386 && endian::read16le(Site + 6) != Ret32)
        continue;
      const auto *Code = Image.readVA(PC, 6);
      if (!Code || Code[0] != 0xff || Code[1] != 0x15 ||
          (I386 ? endian::read32le(Code + 2)
                : PC + 6 + static_cast<int32_t>(endian::read32le(Code + 2))) !=
              Slot ||
          !Image.isCodeRange(PC, 6) || Image.hasBytePatchIn(PC, 6))
        continue;
      if (It == Helpers.end()) {
        indexWrapper(Image, Calls, PC, Slot);
        continue;
      }
      Calls.ParavirtSites.try_emplace(
          PC, X86LinuxCalls::Paravirt{Slot, It->first, It->second});
    }
  }
};

// arch/x86/entry/entry_64.S: PUSH_AND_CLEAR_REGS save_ret=1 swaps the
// CALL return address out of the way, saves the GPRs and tests the saved
// CS. Require the actual layout, not just the local assembly label.
bool savesExceptionFrame(const BinaryImage &Image, const Symbol &S) {
  constexpr uint8_t Save[] = {
      0x56, 0x48, 0x8b, 0x74, 0x24, 8,    0x48, 0x89, 0x7c, 0x24, 8,
      0x52, 0x51, 0x50, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,
      0x53, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x56,
      0x31, 0xf6, 0x31, 0xd2, 0x31, 0xc9, 0x45, 0x31, 0xc0, 0x45, 0x31,
      0xc9, 0x45, 0x31, 0xd2, 0x45, 0x31, 0xdb, 0x31, 0xdb, 0x31, 0xed,
      0x45, 0x31, 0xe4, 0x45, 0x31, 0xed, 0x45, 0x31, 0xf6, 0x45, 0x31,
      0xff, 0xf6, 0x84, 0x24, 0x90, 0,    0,    0,    3};
  if (S.Size <= sizeof(Save) || !Image.isCodeRange(S.Addr, S.Size) ||
      Image.hasBytePatchIn(S.Addr, S.Size))
    return false;
  const auto *Code = Image.readVA(S.Addr, sizeof(Save));
  return Code && std::equal(std::begin(Save), std::end(Save), Code);
}

// error_return tests CS and branches to the kernel or user restore path.
// Only the kernel POP_REGS path skips orig_ax after the final DI pop.
// Check the linked branch targets as well as this exact stack layout.
bool restoresExceptionFrame(const BinaryImage &Image, const Symbol &Return,
                            va_t Kernel, va_t User) {
  constexpr uint8_t Test[] = {0xf6, 0x84, 0x24, 17 * 8, 0, 0, 0, 3, 0x0f, 0x84};
  constexpr uint8_t Restore[] = {0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41,
                                 0x5c, 0x5d, 0x5b, 0x41, 0x5b, 0x41, 0x5a,
                                 0x41, 0x59, 0x41, 0x58, 0x58, 0x59, 0x5a,
                                 0x5e, 0x5f, 0x48, 0x83, 0xc4, 8};
  constexpr unsigned Next = sizeof(Test) + 4;
  constexpr unsigned Length = Next + 5;
  if (Return.Size < Length || !Image.isCodeRange(Return.Addr, Length) ||
      !Image.isCodeRange(Kernel, sizeof(Restore)) ||
      !Image.isCodeAddress(User) || Image.hasBytePatchIn(Return.Addr, Length) ||
      Image.hasBytePatchIn(Kernel, sizeof(Restore)) ||
      Image.functionHasBytePatch(User))
    return false;
  const auto *Code = Image.readVA(Return.Addr, Length);
  const auto *Pops = Image.readVA(Kernel, sizeof(Restore));
  if (!Code || !Pops || !std::equal(std::begin(Test), std::end(Test), Code) ||
      !std::equal(std::begin(Restore), std::end(Restore), Pops))
    return false;
  const auto Jump = decodeDirectBranch(Image.Arch, Image.Mode, Code + Next, 5,
                                       Return.Addr + Next, {.Jumps = true});
  const DirectBranch Taken{
      .Base = Return.Addr + Next,
      .Displacement = static_cast<int32_t>(
          llvm::support::endian::read32le(Code + sizeof(Test)))};
  return Jump && Jump->target() == User && Taken.target() == Kernel;
}

// Some vectors test the saved CS before error_entry. Prove both the
// user-mode jump and the entire intervening kernel path. This locates
// the save site only: both paths and all stack operations stay in LowIR.
static unsigned splitExceptionPrefix(const BinaryImage &Image, va_t PC,
                                     llvm::ArrayRef<uint8_t> Code,
                                     bool Sentinel, unsigned &Words) {
  constexpr uint8_t Test[] = {0xf6, 0x44, 0x24, 16, 3, 0x75};
  constexpr unsigned Next = sizeof(Test) + 1;
  if (Code.size() < Next ||
      !std::equal(std::begin(Test), std::end(Test), Code.begin()))
    return 0;
  const unsigned Length = Code[sizeof(Test)];
  if (Length > 127 || Length > Code.size() - Next)
    return 0;
  const auto Kernel = Code.slice(Next, Length);
  // INT3 duplicates orig_ax and all five hardware words. Each push
  // changes RSP, so the displacement must stay exactly five words.
  constexpr uint8_t Copy[] = {0xff, 0x74, 0x24, 5 * 8};
  if (Sentinel && Length == 6 * sizeof(Copy)) {
    for (unsigned I = 0; I < Length; I += sizeof(Copy))
      if (!std::equal(std::begin(Copy), std::end(Copy), Kernel.begin() + I))
        return 0;
    Words = 5;
    return Next + Length;
  }

  // #DB/#MC and #VC call paranoid_entry, pass pt_regs to their
  // kernel handler and jump to paranoid_exit. #VC first changes
  // stacks and moves the hardware error code into RSI.
  constexpr uint8_t PassFrame[] = {0x48, 0x89, 0xe7};
  constexpr uint8_t SwitchIST[] = {0x48, 0x89, 0xc4, 0x48, 0x8b, 0x74, 0x24,
                                   120,  0x48, 0xc7, 0x44, 0x24, 120,  0xff,
                                   0xff, 0xff, 0xff, 0x48, 0x89, 0xe7};
  constexpr unsigned FirstCall = 5 + sizeof(PassFrame);
  if (Length != FirstCall + (Sentinel ? 0 : 5 + sizeof(SwitchIST)) + 10 ||
      !std::equal(std::begin(PassFrame), std::end(PassFrame),
                  Kernel.begin() + 5) ||
      (!Sentinel && !std::equal(std::begin(SwitchIST), std::end(SwitchIST),
                                Kernel.begin() + FirstCall + 5)) ||
      Kernel[Length - 10] != 0xe8)
    return 0;
  const auto Transfer = [&](unsigned At, llvm::StringRef Name, bool Jump) {
    if (Kernel[At] != (Jump ? 0xe9 : 0xe8))
      return false;
    const auto B =
        decodeDirectBranch(Image.Arch, Image.Mode, Kernel.data() + At, 5,
                           PC + Next + At, {.Jumps = Jump, .Calls = !Jump});
    if (!B || !B->target())
      return false;
    const auto *S = Image.findSymbolAt(*B->target());
    return S && S->Name == Name && S->Origin == NameOrigin::Stated &&
           !S->IsBoundaryGuess && !S->IsSection &&
           Image.isCodeAddress(S->Addr) && !Image.functionHasBytePatch(S->Addr);
  };
  if (!Transfer(0, "paranoid_entry", false) ||
      !Transfer(Length - 5, "paranoid_exit", true) ||
      (!Sentinel && !Transfer(FirstCall, "vc_switch_off_ist", false)))
    return 0;
  return Next + Length;
}

// Verify both ends of idtentry_body. A vector starts with CLD and
// optionally supplies orig_ax; its handler consumes the returned pt_regs
// as the new SP. A Xen shim additionally pops RCX and R11 before jumping.
void indexExceptionFrames(const BinaryImage &Image, X86LinuxCalls &Calls,
                          va_t Save, llvm::ArrayRef<const Symbol *> Entries) {
  using Frame = X86LinuxCalls::ExceptionFrame;
  constexpr uint8_t Switch[] = {0x48, 0x89, 0xc4, 0x48, 0x89, 0xe7};
  constexpr unsigned Branch = 5;
  struct Shim {
    va_t Entry, Site, Target;
    bool Push;
  };
  llvm::SmallVector<Shim, 8> Shims;
  for (const auto *S : Entries) {
    if (S->Size < 8 || !Image.isCodeRange(S->Addr, S->Size) ||
        Image.hasBytePatchIn(S->Addr, S->Size))
      continue;
    const auto *Code = Image.readVA(S->Addr, S->Size);
    if (!Code)
      continue;
    // IRQ stubs push an immediate vector number in the orig_ax slot.
    // The opposite direction is a Xen shim restoring CX and R11.
    const bool Push = (S->Name == "irq_entries_start" ||
                       S->Name == "spurious_entries_start") &&
                      Code[0] == 0x6a && Code[7] == 0xcc;
    if (Push || (Code[0] == 0x59 && Code[1] == 0x41 && Code[2] == 0x5b)) {
      const unsigned Prefix = Push ? 2 : 3;
      auto Jump = decodeDirectBranch(Image.Arch, Image.Mode, Code + Prefix,
                                     Branch, S->Addr + Prefix, {.Jumps = true});
      if (Jump && Jump->target())
        Shims.push_back({S->Addr, S->Addr + Prefix, *Jump->target(), Push});
      continue;
    }
    unsigned I = 0;
    while (I < 3 && Code[I] == 0x90)
      ++I;
    if (Code[I++] != 0xfc)
      continue;
    const bool Sentinel = Code[I] == 0x6a && Code[I + 1] == 0xff;
    if (Sentinel)
      I += 2;
    unsigned Words = Sentinel ? 2 : 3;
    if (Code[I] != 0xe8)
      I += splitExceptionPrefix(Image, S->Addr + I, {Code + I, S->Size - I},
                                Sentinel, Words);
    if (S->Size < I + Branch + sizeof(Switch) ||
        !std::equal(std::begin(Switch), std::end(Switch), Code + I + Branch))
      continue;
    const auto Call = decodeDirectBranch(Image.Arch, Image.Mode, Code + I,
                                         Branch, S->Addr + I, {.Calls = true});
    if (Call && Call->target() == Save)
      Calls.ExceptionFrames.try_emplace(S->Addr,
                                        Frame{S->Addr + I, Save, Words, false});
  }
  for (auto [Addr, Site, Target, Push] : Shims) {
    auto It = Calls.ExceptionFrames.find(Target);
    if (It != Calls.ExceptionFrames.end() && !It->second.Tail &&
        (!Push || It->second.Words == 3))
      Calls.ExceptionFrames.try_emplace(
          Addr, Frame{Site, Target, It->second.Words, true});
  }
}

bool machineLogObject(const BinaryImage &Image, va_t Addr) {
  const auto *S = Image.findSymbolAt(Addr);
  return S && !S->IsFunc && !S->IsSection && !S->IsBoundaryGuess &&
         S->Origin == NameOrigin::Stated && S->Name == "g_mi" &&
         Image.isDataAddress(Addr);
}

// drivers/xen/mcelog.c:convert_log has a single input, &g_mi. Only accept a GCC
// specialization that actually reads the global and overwrites the first
// SysV argument before any use. A clone suffix alone does not change an ABI.
bool specializedMachineLog(const BinaryImage &Image, const Symbol &S) {
  llvm::StringRef Name = S.Name;
  if (!Name.consume_front("convert_log.constprop.") || Name.empty() ||
      Name.find_first_not_of("0123456789") != llvm::StringRef::npos ||
      !S.Size || S.Size > limits::ir::kSourceFrameAnalysisRemaining ||
      !Image.isCodeRange(S.Addr, S.Size) || Image.functionHasBytePatch(S.Addr))
    return false;
  const auto *Code = Image.readVA(S.Addr, S.Size);
  Decoder Dec;
  if (!Code || !Dec.init(Arch::X64))
    return false;
  bool ReadsLog = false;
  for (size_t I = 0; I < S.Size;) {
    DecodedInsn Inst;
    if (!Dec.decodeOne(Code + I, S.Size - I, S.Addr + I, Inst))
      return false;
    I += Inst.Size;
    const auto &X = Inst.Raw->detail->x86;
    if (Inst.Id == X86_INS_CALL && I == Inst.Size && X.op_count == 1 &&
        X.operands[0].type == X86_OP_IMM &&
        Image.statedFunctionNameAt(X.operands[0].imm) == "__fentry__")
      continue;
    switch (Inst.Id) {
    case X86_INS_MOV:
      if (X.op_count == 2 && X.operands[1].type == X86_OP_MEM) {
        const auto &M = X.operands[1].mem;
        if (M.base == X86_REG_RIP && M.index == X86_REG_INVALID &&
            M.segment == X86_REG_INVALID) {
          ReadsLog |= machineLogObject(Image, S.Addr + I + M.disp);
        }
      }
      break;
    case X86_INS_SUB:
    case X86_INS_XOR:
    case X86_INS_LEA:
    case X86_INS_PUSH:
    case X86_INS_NOP:
      break;
    default:
      return false;
    }
    cs_regs Read, Written;
    uint8_t NR, NW;
    if (cs_regs_access(Dec.getHandle(), Inst.Raw, Read, &NR, Written, &NW) !=
        CS_ERR_OK)
      return false;
    for (auto R : llvm::ArrayRef(Read, NR))
      if (mapCapstoneReg(static_cast<x86_reg>(R)).Offset == RDI)
        return false;
    for (auto R : llvm::ArrayRef(Written, NW))
      if (R == X86_REG_RDI || R == X86_REG_EDI)
        return ReadsLog;
  }
  return false;
}

void indexAmd64Calls(const BinaryImage &Image, X86LinuxCalls &Calls) {
  std::optional<va_t> ExceptionEntry;
  const Symbol *Return = nullptr, *Kernel = nullptr, *User = nullptr;
  bool AmbiguousReturn = false, AmbiguousPage = false, AmbiguousThunk = false;
  llvm::SmallVector<const Symbol *, 32> Entries;
  using ABI = X86LinuxCalls::Paravirt::Contract;
  ParavirtIndex PV;
  SelectedSymbols Selected;
  for (const auto &S : Image.Symbols) {
    if (S.IsSection || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated)
      continue;
    PV.collect(Image, S);
    if (!S.IsFunc && S.Name == "hv_hypercall_pg" && S.Size == 8 &&
        !Image.IsRelocatable && Image.isDataAddress(S.Addr) &&
        !Image.hasBytePatchIn(S.Addr, S.Size)) {
      AmbiguousPage |= Calls.HyperVPage && *Calls.HyperVPage != S.Addr;
      Calls.HyperVPage = S.Addr;
      continue;
    }
    if (auto Store = userStore(Image, S)) {
      if (Selected.try_emplace(S.Addr, &S).second)
        Calls.Direct.try_emplace(S.Addr, std::move(*Store));
      continue;
    }
    // getuser.S consumes the pointer in RAX and returns status in
    // RAX plus a zero-extended word in RDX. The caller can read DL, DX,
    // EDX or RDX without changing the callee's return convention.
    if (S.IsFunc &&
        (userWord(S.Name, "__get_user_") || S.Name == "__get_user_8" ||
         S.Name == "__get_user_nocheck_8")) {
      if (S.Size && Image.isCodeRange(S.Addr, S.Size) &&
          !Image.functionHasBytePatch(S.Addr) &&
          Selected.try_emplace(S.Addr, &S).second) {
        X86LinuxCall Call;
        Call.Arguments.Parameters.push_back(
            {SourceABICarrierKind::IntegerRegister, RAX, 0, 8});
        Call.Result = RAX;
        Call.ResultBytes = 8;
        Call.Preserved = 0xffffu & ~(family(RAX) | family(RDX));
        Calls.Direct.try_emplace(S.Addr, std::move(Call));
        Calls.Pairs.insert(S.Addr);
      }
      continue;
    }
    if (auto ABI = hweightCall(Image, S)) {
      if (!Image.functionHasBytePatch(S.Addr) &&
          Selected.try_emplace(S.Addr, &S).second)
        Calls.Direct.try_emplace(S.Addr, std::move(*ABI));
      continue;
    }
    if (S.IsFunc && specializedMachineLog(Image, S)) {
      if (Selected.try_emplace(S.Addr, &S).second) {
        auto Call = registers({}, RAX, Volatile);
        Call.BindDefinition = true;
        Calls.Direct.try_emplace(S.Addr, std::move(Call));
      }
      continue;
    }
    // lib/vsprintf.c: buf, end, address, packed printf_spec and fmt.
    // The format scanner can carry a byte in R9B around its loop. That
    // scratch byte is not a sixth parameter.
    if (S.IsFunc &&
        (S.Name == "ip4_addr_string_sa" || S.Name == "ip6_addr_string_sa") &&
        S.Size && Image.isCodeRange(S.Addr, S.Size) &&
        !Image.functionHasBytePatch(S.Addr)) {
      if (Selected.try_emplace(S.Addr, &S).second) {
        auto Call = registers({RDI, RSI, RDX, RCX, R8}, RAX, Volatile);
        for (auto &P : Call.Arguments.Parameters)
          P.Bytes = 8;
        Call.ResultBytes = 8;
        Call.BindDefinition = true;
        Calls.Direct.try_emplace(S.Addr, std::move(Call));
      }
      continue;
    }
    if (S.IsFunc && S.Name == "atomic_notifier_call_chain" && S.Size &&
        Image.isCodeRange(S.Addr, S.Size) &&
        !Image.functionHasBytePatch(S.Addr)) {
      if (Selected.try_emplace(S.Addr, &S).second)
        Calls.Direct.try_emplace(S.Addr, atomicNotifierCall(Image.Arch));
      continue;
    }
    if (S.IsFunc && rawPciAccess(S.Name) && S.Size &&
        Image.isCodeRange(S.Addr, S.Size) &&
        !Image.functionHasBytePatch(S.Addr)) {
      if (Selected.try_emplace(S.Addr, &S).second)
        Calls.Direct.try_emplace(S.Addr, rawPciCall(Image.Arch, S.Name));
      continue;
    }
    if (S.IsFunc &&
        (S.Name == "acpi_register_gsi" || nullaryWordResult(S.Name)) &&
        S.Size && Image.isCodeRange(S.Addr, S.Size) &&
        !Image.functionHasBytePatch(S.Addr)) {
      if (Selected.try_emplace(S.Addr, &S).second)
        Calls.Direct.try_emplace(S.Addr, S.Name == "acpi_register_gsi"
                                             ? registerGsiCall(Image.Arch)
                                             : registers({}, RAX, Volatile));
      continue;
    }
    const auto Remember = [&](const Symbol *&Slot) {
      AmbiguousReturn |= Slot && Slot->Addr != S.Addr;
      Slot = &S;
    };
    if (S.Name == "error_return")
      Remember(Return);
    else if (S.Name == "restore_regs_and_return_to_kernel")
      Remember(Kernel);
    else if (S.Name == "swapgs_restore_regs_and_return_to_usermode")
      Remember(User);
    // SYM_CODE_START_LOCAL emits a sized STT_NOTYPE, not STT_FUNC.
    if (S.Name == "error_entry" && savesExceptionFrame(Image, S)) {
      ExceptionEntry = ExceptionEntry ? InvalidVA : S.Addr;
      continue;
    }
    if (S.Name.starts_with("asm_") || S.Name.starts_with("xen_asm_") ||
        S.Name == "irq_entries_start" || S.Name == "spurious_entries_start")
      Entries.push_back(&S);
    if (S.IsFunc && S.Name == "__SCT__xen_hypercall" &&
        !x86LinuxXenTarget(Image, S).empty()) {
      Calls.XenTrampoline = S.Addr;
      continue;
    }
    if (S.IsFunc && S.Name == "__efi64_thunk" && !Image.IsRelocatable &&
        S.Size && Image.isCodeRange(S.Addr, S.Size) &&
        Image.BytePatchRanges.empty()) {
      AmbiguousThunk |= Calls.EfiThunk && *Calls.EfiThunk != S.Addr;
      Calls.EfiThunk = S.Addr;
      continue;
    }
    if (S.IsFunc && S.Name == "__efi_call" && !Image.IsRelocatable && S.Size &&
        Image.isCodeRange(S.Addr, S.Size) && Image.BytePatchRanges.empty()) {
      Calls.EfiCall = S.Addr;
      continue;
    }
    llvm::StringRef Clone = S.Name;
    if (S.IsFunc && Clone.consume_front("print_task.isra.") && !Clone.empty() &&
        Clone.find_first_not_of("0123456789") == llvm::StringRef::npos &&
        S.Size && Image.isCodeRange(S.Addr, S.Size) &&
        !Image.functionHasBytePatch(S.Addr)) {
      Calls.TaskPrinters.insert(S.Addr);
      continue;
    }
    const auto Count =
        S.IsFunc ? x86LinuxVoidParameters(S.Name, Image.Arch) : std::nullopt;
    const auto Memory =
        S.IsFunc && llvm::StringRef(S.Name).starts_with("ZSTD_")
            ? zstdMemoryParameters(S.Name)
            : llvm::ArrayRef<FixedIntegerCallArguments::Parameter>();
    if (S.IsFunc && (Count || !Memory.empty() ||
                     isX86LinuxPreemptDefinition(Image, S.Addr, S.Name) ||
                     isPreemptThunk(Image, S.Addr, S.Name))) {
      if (!S.Size || !Image.isCodeRange(S.Addr, S.Size) ||
          Image.functionHasBytePatch(S.Addr))
        continue;
      X86LinuxCall Call;
      if (!Memory.empty()) {
        Call.Arguments.Parameters.assign(Memory.begin(), Memory.end());
        if (!Count) {
          Call.Result = RAX;
          Call.ResultBytes = 8;
          Call.BindDefinition = true;
        }
      } else if (Count && *Count > 2) {
        const auto Params = extendedVoidParameters(S.Name, Image.Arch);
        Call.Arguments.Parameters.assign(Params.begin(), Params.end());
      } else if (Count) {
        if (*Count)
          Call.Arguments.Parameters.push_back(
              {SourceABICarrierKind::IntegerRegister, RDI, 0, 8});
        if (*Count == 2)
          Call.Arguments.Parameters.push_back(
              {SourceABICarrierKind::IntegerRegister, RSI, 0,
               uint16_t(takesSecondInt(S.Name) ? 4 : 8)});
      } else
        Call.Preserved = 0xffffu;
      if (Selected.try_emplace(S.Addr, &S).second)
        Calls.Direct.try_emplace(S.Addr, std::move(Call));
    } else if (S.IsFunc &&
               (S.Name == "native_save_fl" ||
                S.Name == "pv_native_irq_enable" ||
                S.Name == "pv_native_irq_disable") &&
               Image.isCodeAddress(S.Addr) &&
               !Image.functionHasBytePatch(S.Addr)) {
      const auto *Body = Image.readVA(S.Addr, 2);
      if (Body &&
          ((S.Name == "native_save_fl" && Body[0] == 0x9c && Body[1] == 0x58) ||
           (S.Name == "pv_native_irq_enable" && Body[0] == 0xfb) ||
           (S.Name == "pv_native_irq_disable" && Body[0] == 0xfa)))
        PV.Helpers.try_emplace(S.Addr, S.Name == "native_save_fl"
                                           ? ABI::Flags
                                           : ABI::CalleeSaveVoid);
    } else if (S.IsFunc) {
      if (auto Contract = nativeParavirtCall(Image, S))
        PV.Helpers.try_emplace(S.Addr, *Contract);
    }
  }
  if (AmbiguousPage)
    Calls.HyperVPage.reset();
  if (Calls.EfiThunk && Calls.EfiThunk == Calls.EfiCall) {
    Calls.EfiCall.reset();
    Calls.EfiThunk.reset();
  } else if (AmbiguousThunk)
    Calls.EfiThunk.reset();
  if (!AmbiguousReturn && Return && Kernel && User &&
      restoresExceptionFrame(Image, *Return, Kernel->Addr, User->Addr))
    Calls.ExceptionReturn = Return->Addr;
  if (ExceptionEntry && *ExceptionEntry != InvalidVA) {
    indexExceptionFrames(Image, Calls, *ExceptionEntry, Entries);
    if (!Calls.ExceptionFrames.empty())
      Calls.ExceptionSave = ExceptionEntry;
  }
  discardConflictingAliases(Image, Calls, Selected);
  PV.publish(Image, Calls);
}
// Without BTF, derive the i386 sched_class layout from the linked
// initializers. Only the signature is shared, never the call target.
struct I386Scheduler {
  static constexpr llvm::StringLiteral Classes[] = {"fair", "rt", "dl"};
  std::array<const Symbol *, 3> Tables{};
  llvm::DenseMap<va_t, llvm::StringRef> Methods;
  bool Ambiguous = false;

  void collect(const Symbol &S) {
    llvm::StringRef Name = S.Name;
    if (!S.IsFunc) {
      if (!Name.consume_back("_sched_class"))
        return;
      for (size_t I = 0; I < Tables.size(); ++I)
        if (Name == Classes[I]) {
          Ambiguous |= Tables[I] != nullptr;
          Tables[I] = &S;
        }
    } else if (Name.ends_with("_fair") || Name.ends_with("_rt") ||
               Name.ends_with("_dl")) {
      auto [It, New] = Methods.try_emplace(S.Addr, Name);
      if (!New && It->second != Name)
        It->second = {};
    }
  }

  void publish(const BinaryImage &Image, X86LinuxCalls &Calls) const {
    if (Ambiguous || Image.IsRelocatable || !Tables.front())
      return;
    const auto Size = Tables.front()->Size;
    if (!Size || Size % 4 || Size > UINT32_MAX)
      return;
    std::array<const uint8_t *, 3> Bytes{};
    for (auto [I, S] : llvm::enumerate(Tables)) {
      if (!S || S->Size != Size || !Image.isDataAddress(S->Addr) ||
          Image.hasBytePatchIn(S->Addr, Size))
        return;
      Bytes[I] = Image.readVA(S->Addr, Size);
      if (!Bytes[I])
        return;
    }
    for (uint32_t Off = 0; Off < Size; Off += 4) {
      llvm::StringRef Method;
      for (auto [I, Data] : llvm::enumerate(Bytes)) {
        const auto Address = llvm::support::endian::read32le(Data + Off);
        auto Name = Methods.lookup(Address);
        if (!Name.consume_back(Classes[I]) || !Name.consume_back("_") ||
            !Image.isCodeAddress(Address) ||
            Image.functionHasBytePatch(Address) || (I && Name != Method)) {
          Method = {};
          break;
        }
        Method = Name;
      }
      const unsigned Count =
          llvm::StringSwitch<unsigned>(Method)
              .Cases({"put_prev_task", "switched_from", "switched_to"}, 2)
              .Cases({"enqueue_task", "dequeue_task", "set_next_task",
                      "prio_changed"},
                     3)
              .Default(0);
      if (Count)
        Calls.SchedulerMethods.try_emplace(Off, Count);
    }
  }
};

// asm/apic.h: apic->icr_read() returns u64, not a single regparm word.
// Derive the field from the linked initializer, not a configuration-specific
// layout. The active table and callback remain two mutable loads.
void indexApic(const BinaryImage &Image, const Symbol &Root,
               const Symbol &Table, const Symbol *Read, X86LinuxCalls &Calls) {
  using llvm::support::endian::read32le;
  if (Root.Size != 4 || !Table.Size || Table.Size % 4 ||
      Table.Size > UINT32_MAX || !Image.isDataAddress(Root.Addr) ||
      !Image.isDataAddress(Table.Addr) || Image.hasBytePatchIn(Root.Addr, 4) ||
      Image.hasBytePatchIn(Table.Addr, Table.Size) ||
      Image.findSymbolAt(Root.Addr) != &Root ||
      Image.findSymbolAt(Table.Addr) != &Table)
    return;
  const auto *Pointer = Image.readVA(Root.Addr, 4);
  const auto *Data = Image.readVA(Table.Addr, Table.Size);
  if (!Pointer || !Data || read32le(Pointer) != Table.Addr)
    return;
  std::optional<uint32_t> Offset;
  bool Duplicate = false;
  for (uint32_t I = 0; I < Table.Size; I += 4) {
    const auto Target = read32le(Data + I);
    if (!Target || !Image.isCodeAddress(Target))
      continue;
    if (Read && Target == Read->Addr) {
      Duplicate |= Offset.has_value();
      Offset = I;
      continue;
    }
    const auto *Method = Image.findSymbolAt(Target);
    if (!Method || Method->Addr != Target || !Method->IsFunc ||
        Method->Origin != NameOrigin::Stated || Method->IsBoundaryGuess ||
        !Method->Size || !Image.isCodeRange(Target, Method->Size) ||
        Image.functionHasBytePatch(Target))
      continue;
    // probe_32.c: eoi_write and write can point to the very same
    // implementation. Each occurrence has the same two-word input.
    if (Method->Name == "native_apic_mem_write" ||
        Method->Name == "native_apic_icr_write")
      Calls.ApicMethods.try_emplace(
          I, registers({RAX, RDX}, std::nullopt, Volatile));
    else if (Method->Name == "native_apic_mem_read")
      Calls.ApicMethods.try_emplace(I, registers({RAX}, RAX, Volatile));
  }
  if (!Calls.ApicMethods.empty())
    Calls.ApicPointer = Root.Addr;
  if (Read && Offset && !Duplicate && Calls.Pairs.contains(Read->Addr)) {
    Calls.WideMember = X86LinuxCalls::Member{Root.Addr, Table.Addr, *Offset};
    Calls.WideSlots.try_emplace(Table.Addr + *Offset);
  }
}

// Walk just the consecutive def-use chain. In particular, don't look through
// stores, joins, partial writes or an intervening call.
bool loadsMember(const LowBlock &Block, size_t Index,
                 const X86LinuxCalls::Member &M, size_t &Work) {
  NdVar V = Block.Ops[Index].Inputs[0];
  unsigned Loads = 0;
  bool Added = false;
  while (Index && Work && !V.isConst()) {
    --Work;
    const auto &Op = Block.Ops[--Index];
    if (Op.Output != V || !Op.NumInputs)
      return false;
    const auto &In = Op.Inputs[0];
    switch (Op.Opcode) {
    case NdOp::COPY:
      if (V.Size != In.Size)
        return false;
      break;
    case NdOp::INT_ZEXT:
      if (V.Size != 8 || In.Size != 4)
        return false;
      break;
    case NdOp::INT_ADD:
      if (Loads != 1 || Added || V.Size != 4 || In.Size != 4 ||
          Op.NumInputs != 2 || !Op.Inputs[1].isConst() ||
          Op.Inputs[1].Offset != M.Offset)
        return false;
      Added = true;
      break;
    case NdOp::LOAD:
      if (V.Size != 4 || In.Size != 8 || Loads == 2)
        return false;
      ++Loads;
      break;
    default:
      return false;
    }
    V = In;
  }
  return Loads == 2 && (Added || !M.Offset) && V.isConst() &&
         V.Offset == M.Pointer;
}
} // namespace

// A linked static-call trampoline is a transfer, not an ordinary SysV
// implementation. Check the named target as well as the trampoline tag.
llvm::StringRef x86LinuxXenTarget(const BinaryImage &Image, const Symbol &S) {
  if (Image.Arch != Arch::X64 || S.Name != "__SCT__xen_hypercall" ||
      Image.functionHasBytePatch(S.Addr))
    return {};
  const auto Target = x86LinuxStaticCallTarget(Image, S);
  if (!Target)
    return {};
  const auto Name = helperName(Image, *Target);
  if (Name == "xen_hypercall_hvm" || Name == "xen_hypercall_pv" ||
      Name == "xen_hypercall_amd" || Name == "xen_hypercall_intel")
    return Name;
  return {};
}

bool i386LinuxECXArgument(const BinaryImage *Image, const MedOp &Op,
                          size_t Count) {
  if (!Image || Image->Arch != Arch::X86 || Count != 1 ||
      !Op.IntegerCallSignature || Op.SourceCallHint ||
      Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
    return false;
  const auto &Params = Op.IntegerCallSignature->Parameters;
  return Params.size() == 1 &&
         Params.front().Kind == SourceABICarrierKind::IntegerRegister &&
         Params.front().Register == x86reg::RCX && Params.front().Bytes == 4 &&
         isLinuxKernelTypeImage(*Image);
}

std::optional<uint8_t> i386LinuxWordRegparm(const BinaryImage *Image,
                                            const MedOp &Op, size_t Count,
                                            const MedCallInfo *Info) {
  if (!Image || Image->Arch != Arch::X86 || Op.SourceCallHint ||
      !Op.NumInputs ||
      (Op.Opcode != NdOp::INDIR_CALL && !Op.Inputs[0].isConst()))
    return std::nullopt;
  if (!Op.IntegerCallSignature) {
    // An unselected local callee may have no prototype. Retain the
    // EAX/EDX prefix only when the outgoing stack run is proved and
    // forwards whole incoming stack words. A freshly set ECX, an unknown
    // slot or a private convention must not inherit the wrapper's prefix.
    if (!Info || Op.Opcode != NdOp::CALL || Info->IsIndirect ||
        !Info->ArgumentsInCalleeRegisterOrder || Info->ArgumentsFromPrototype ||
        Info->SourceCalleeType || Info->SourceCallHint ||
        Info->VarArgFixedCount >= 0 || Info->IndirectResultArgument ||
        Info->IntegerRegisterArgCount != 2 ||
        Info->FloatingRegisterArgCount != 0 ||
        Info->StackArgumentSlotBytes != 4 || Count < 4 ||
        Count != Info->Args.size() ||
        Count != Info->StackArgumentOffsets.size() + 2 ||
        !Image->LoadsAtLinkAddress || !Image->X86LinuxSites ||
        !Image->isELF() || !Image->isCodeAddress(Info->TargetAddr))
      return std::nullopt;
    for (auto [I, Offset] : llvm::enumerate(Info->StackArgumentOffsets)) {
      const auto &Word = Info->Args[I + 2];
      if (Offset != static_cast<int64_t>(I * 4) || Word.Kind != MedVar::Param ||
          Word.RegOff != kNoParamReg || Word.Size != 4)
        return std::nullopt;
    }
    return 2;
  }
  if (!Op.CalleeStackArgs || Op.CalleeRegisterArgs >= 3)
    return std::nullopt;
  const auto &Params = Op.IntegerCallSignature->Parameters;
  using Kind = SourceABICarrierKind;
  if (Params.size() != Count || Params.empty() ||
      Params.back().Kind != Kind::Stack)
    return std::nullopt;
  // A stacked pair or record that does not fit leaves the remaining
  // registers unused. Flattening it to C words must not fill that hole.
  constexpr uint64_t Regs[] = {x86reg::RAX, x86reg::RDX};
  uint8_t Prefix = 0;
  int64_t Next = 4;
  for (const auto &P : Params) {
    if (P.Bytes != 4)
      return std::nullopt;
    if (P.Kind == Kind::Stack && P.StackOffset == Next)
      Next += 4;
    else if (Next == 4 && P.Kind == Kind::IntegerRegister &&
             Prefix < std::size(Regs) && P.Register == Regs[Prefix])
      ++Prefix;
    else
      return std::nullopt;
  }
  if (!Image->isELF() || !isLinuxKernelTypeImage(*Image))
    return std::nullopt;
  return Prefix;
}

std::optional<FixedIntegerCallArguments>
x86LinuxRestoreTransfer(const BinaryImage &Image, const LowFunc &Func,
                        const LowBlock &Block, size_t Index, size_t &Work) {
  using namespace x86reg;
  // hibernate_asm_{32,64}.S: restore_image(void) tail-jumps into a copy
  // of core_restore_code. This isn't a call with a SysV or regparm prefix.
  // The kernel labels the i386 stub SYM_CODE, not necessarily STT_FUNC.
  const auto *Owner = Image.findSymbolAt(Func.Entry);
  if (!Owner || Owner->Origin != NameOrigin::Stated || Owner->IsSection ||
      Owner->IsBoundaryGuess || Owner->Name != "restore_image" ||
      Image.IsRelocatable || !Image.isCodeAddress(Func.Entry) ||
      Block.StartAddr != Func.Entry || !Block.Preds.empty() ||
      !Block.ExceptionalPreds.empty() || Block.EndAddr <= Block.StartAddr ||
      Image.hasBytePatchIn(Func.Entry, Block.EndAddr - Block.StartAddr))
    return std::nullopt;
  const uint16_t Word = Image.getPointerSize();
  const auto &Jump = Block.Ops[Index];
  const auto Target = Word == 8 ? RCX : RAX;
  if (Jump.NumInputs != 1 || Jump.Inputs[0] != NdVar::reg(Target, Word))
    return std::nullopt;
  LoadedCallSlotProof Proof;
  Proof.WorkRemaining = &Work;
  const auto Loaded = [&](uint64_t Reg, llvm::StringRef Name) {
    const auto Slot =
        loadedCallSlot(Func, Block, Index, NdVar::reg(Reg, Word), &Proof);
    if (!Slot || !Image.isDataAddress(*Slot))
      return false;
    const auto *S = Image.findSymbolAt(*Slot);
    return S && !S->IsSection && !S->IsFunc && !S->IsBoundaryGuess &&
           S->Origin == NameOrigin::Stated && S->Name == Name &&
           S->Size == Word;
  };
  if (!Loaded(Target, "relocated_restore_code"))
    return std::nullopt;
  FixedIntegerCallArguments Args;
  const auto Input = [&](uint64_t Reg, llvm::StringRef Name) {
    if (!Loaded(Reg, Name))
      return false;
    Args.Parameters.push_back(
        {SourceABICarrierKind::IntegerRegister, Reg, 0, Word});
    return true;
  };
  // Use the same role order on both architectures. On i386 the relocated
  // code reads temp_pgt and restore_pblist itself.
  if (!Input(Word == 8 ? R8 : RBX, "restore_jump_address") ||
      !Input(Word == 8 ? R9 : RBP, "restore_cr3") ||
      !Input(Word == 8 ? RBX : RCX, "mmu_cr4_features") ||
      (Word == 8 && (!Input(RAX, "temp_pgt") || !Input(RDX, "restore_pblist"))))
    return std::nullopt;
  return Args;
}

bool isX86LinuxNullaryHelper(const BinaryImage &Image, va_t Target,
                             bool ReturnsWord) {
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !Image.isELF() ||
      !isLinuxKernelTypeImage(Image))
    return false;
  const auto Name = helperName(Image, Target);
  return ReturnsWord ? nullaryWordResult(Name)
                     : x86LinuxVoidParameters(Name, Image.Arch) == 0;
}

// The unpatched x86-64 static_cpu_has site branches out of line to
// testb $mask,disp32(%rip); jne resume; jmp absent. Neither arm changes
// RSP. Require both destinations, including the site's own continuation.
static std::optional<va_t> featureTestExit(const BinaryImage &Image,
                                           va_t Target, va_t Resume) {
  constexpr unsigned Length = 7 + 6 + 5;
  const Section *Aux = Image.getSectionByName(".altinstr_aux");
  if (!Aux || !Aux->isExecutable() || !Aux->contains(Target) ||
      Aux->Size - (Target - Aux->VA) < Length ||
      !Image.isCodeRange(Target, Length) ||
      Image.hasBytePatchIn(Target, Length))
    return std::nullopt;
  const auto *P = Image.readVA(Target, Length);
  if (!P || P[0] != 0xf6 || P[1] != 0x05 || P[7] != 0x0f || P[8] != 0x85 ||
      Target + 13 +
              static_cast<int32_t>(llvm::support::endian::read32le(P + 9)) !=
          Resume)
    return std::nullopt;
  const auto Exit = decodeDirectBranch(Image.Arch, Image.Mode, P + 13, 5,
                                       Target + 13, {.Jumps = true});
  return Exit ? Exit->target() : std::nullopt;
}

namespace {
// Optional, use-specific companion to the cold frame depth proof. A
// register is inherited only if *every* predecessor path reaches a
// matching definition before the parent's entry. A backedge supplies
// neither an initializer nor another implicit entry.
struct ColdDefinitions {
  struct Node {
    llvm::SmallVector<va_t, 2> Preds;
    uint32_t Written = 0;
    std::optional<uint32_t> Selector;
    std::optional<int64_t> FrameAddress;
  };
  llvm::DenseMap<va_t, Node> Nodes;
  va_t Parent = InvalidVA, Current = InvalidVA;
  uint64_t NumberReg, AddressReg;

  ColdDefinitions(uint64_t Number, uint64_t Address)
      : NumberReg(Number), AddressReg(Address) {}

  bool observe(Decoder &Dec, const DecodedInsn &I,
               std::optional<int64_t> Depth) {
    auto &N = Nodes[Current];
    cs_regs Read, Written;
    uint8_t NR, NW;
    if (cs_regs_access(Dec.getHandle(), I.Raw, Read, &NR, Written, &NW) !=
        CS_ERR_OK)
      return false;
    for (auto Reg : llvm::ArrayRef(Written, NW)) {
      const auto Offset = mapCapstoneReg(static_cast<x86_reg>(Reg)).Offset;
      if (Offset == NumberReg || Offset == AddressReg)
        N.Written |= family(Offset);
    }
    const auto &X = I.Raw->detail->x86;
    const auto &Dst = X.operands[0], &Src = X.operands[1];
    if (X.op_count != 2 || Dst.type != X86_OP_REG)
      return true;
    const auto Reg = mapCapstoneReg(Dst.reg).Offset;
    if (Reg == NumberReg && I.Id == X86_INS_MOV && Dst.size == 4 &&
        Src.type == X86_OP_IMM)
      N.Selector = uint32_t(Src.imm);
    if (Reg == AddressReg && Depth && I.Id == X86_INS_LEA && Dst.size == 8 &&
        Src.type == X86_OP_MEM && Src.mem.base == X86_REG_RSP &&
        !Src.mem.segment && !Src.mem.index && Src.mem.disp >= 0 &&
        Src.mem.disp < *Depth)
      N.FrameAddress = Src.mem.disp - *Depth;
    return true;
  }

  template <typename T>
  std::optional<T> incoming(va_t Entry, uint64_t Reg,
                            std::optional<T> Node::*Field) const {
    llvm::SmallVector<va_t, 16> Pending{Entry};
    llvm::SmallDenseSet<va_t, 16> Seen;
    std::optional<T> Result;
    while (!Pending.empty()) {
      const auto PC = Pending.pop_back_val();
      if (!Seen.insert(PC).second)
        continue;
      const auto It = Nodes.find(PC);
      if (It == Nodes.end())
        return {};
      const auto &N = It->second;
      if (N.Written & family(Reg)) {
        const auto &Value = N.*Field;
        if (!Value || (Result && Result != Value))
          return {};
        Result = Value;
      } else {
        if (PC == Parent || N.Preds.empty())
          return {};
        Pending.append(N.Preds);
      }
    }
    return Result;
  }
};
} // namespace

// A selected .cold continuation inherits its parent's frame. On i386 we
// need EBP - ESP to separate a spill from pushed arguments. On amd64,
// which may omit the frame pointer, we need the depth below the parent's
// return PC to prove that the first word belongs to the frame instead.
static std::optional<int64_t> walkColdFrame(const BinaryImage &Image,
                                            const MedFunc &Func,
                                            const X86LinuxCalls *Calls,
                                            ColdDefinitions *Flow) {
  const bool Wide = Image.Arch == Arch::X64;
  if (!Wide && Image.Arch != Arch::X86)
    return std::nullopt;
  const auto *Owner = x86LinuxColdPart(Image, Func.Entry);
  if (!Owner)
    return std::nullopt;
  const auto &Part = *Owner;
  if (Part.ParentSize > limits::ir::kSourceFrameAnalysisRemaining ||
      Part.Size > limits::ir::kSourceFrameAnalysisRemaining - Part.ParentSize)
    return std::nullopt;
  const auto *Bytes = Image.readVA(Part.Parent, Part.ParentSize);
  const auto *Cold = Image.readVA(Func.Entry, Part.Size);
  Decoder Dec;
  if (!Bytes || !Cold || !Dec.init(Image.Arch))
    return std::nullopt;

  // Only linked, caller-cleaned kernel C calls preserve the frame.
  // Use one fact per reachable instruction, not a path enumeration.
  using Depth = std::optional<int64_t>;
  llvm::SmallDenseMap<va_t, Depth, 32> Seen;
  llvm::SmallVector<va_t, 8> Work;
  auto Reach = [&](va_t PC, Depth D) {
    if (PC - Part.Parent >= Part.ParentSize && PC - Func.Entry >= Part.Size)
      return false;
    if (Flow && Flow->Current != InvalidVA)
      Flow->Nodes[PC].Preds.push_back(Flow->Current);
    auto [It, Fresh] = Seen.try_emplace(PC, D);
    if (Fresh && PC != Func.Entry)
      Work.push_back(PC);
    return It->second == D;
  };
  if (Flow)
    Flow->Parent = Part.Parent;
  Reach(Part.Parent, Wide ? Depth(0) : std::nullopt);
  while (!Work.empty()) {
    const auto PC = Work.pop_back_val();
    // A different exit can target the interior of the same partition and
    // rejoin hot code. Account for that path too, not just linear bytes.
    const bool Hot = PC - Part.Parent < Part.ParentSize;
    const auto At = PC - (Hot ? Part.Parent : Func.Entry);
    const auto Left = (Hot ? Part.ParentSize : Part.Size) - At;
    Depth D = Seen.find(PC)->second;
    DecodedInsn I;
    if (!Dec.decodeOne((Hot ? Bytes : Cold) + At, Left, PC, I))
      return std::nullopt;
    if (Flow) {
      Flow->Current = PC;
      if (!Flow->observe(Dec, I, D))
        return std::nullopt;
    }
    const auto &X = I.Raw->detail->x86;
    const auto &A = X.operands[0], &B = X.operands[1];
    if (I.Id == X86_INS_RET)
      continue;
    if (I.Id == X86_INS_UD2 && I.Size == 2 &&
        x86LinuxBugAt(Image, PC, Image.X86LinuxSites->FatalBugs))
      continue;
    auto FallThrough = [&] { return I.Size != Left && Reach(PC + I.Size, D); };
    // A hot jump label can acquire either edge at runtime. Both must
    // reach their joins with the same depth, regardless of the linked bytes.
    if (I.Id == X86_INS_NOP || I.Id == X86_INS_JMP) {
      const auto &Labels = Image.X86LinuxSites->Jumps;
      const auto L = llvm::lower_bound(
          Labels, PC, [](const auto &J, va_t Addr) { return J.Site < Addr; });
      if (L != Labels.end() && L->Site == PC) {
        if (I.Size != L->Size ||
            Image.hasBytePatchIn(L->Record, 8 + Image.getPointerSize()) ||
            !Reach(L->Target, D) || !FallThrough())
          return std::nullopt;
        continue;
      }
    }
    // Keep mutable slots indirect. A verified PVOP or the exact BTF
    // prototype of a RIP-relative table member proves the stack ABI;
    // the initial pointer stored in the slot does not.
    if (Wide && I.Id == X86_INS_CALL && Calls && X.op_count == 1 &&
        A.type == X86_OP_MEM) {
      if (A.mem.base != X86_REG_RIP || A.mem.index != X86_REG_INVALID ||
          A.mem.segment != X86_REG_INVALID ||
          (!Calls->ParavirtSites.contains(PC) &&
           !Calls->slotCallback(Image, PC + I.Size + A.mem.disp)) ||
          !FallThrough())
        return std::nullopt;
      continue;
    }
    if (I.Id == X86_INS_CALL ||
        cs_insn_group(Dec.getHandle(), I.Raw, CS_GRP_JUMP)) {
      if (X.op_count != 1 || A.type != X86_OP_IMM)
        return std::nullopt;
      const va_t Target = Wide ? va_t(A.imm) : uint32_t(A.imm);
      if (I.Id == X86_INS_CALL) {
        // A recursive C call starts a fresh frame. A call into either
        // range's interior or to the selected continuation is not one.
        if (Target - Func.Entry < Part.Size ||
            (Target - Part.Parent < Part.ParentSize &&
             !(Wide && Target == Part.Parent)) ||
            !Image.isCodeAddress(Target))
          return std::nullopt;
        // An ordinary call at the end of the range has an unknown
        // successor. Only a verified terminal call can end that path.
        if (Image.userNoReturnAt(Target).value_or(true) &&
            (helperName(Image, Target) == "__stack_chk_fail" ||
             (I.Size == Left && !Image.functionHasBytePatch(Target) &&
              libc::isNoReturnTarget(Image, Target))))
          continue;
      } else {
        if (!Reach(Target, D)) {
          // A sibling transfer cannot rejoin the owner. Require a
          // restored RSP and an exact external function entry. A failed
          // depth join inside either partition always rejects the proof.
          if (!Wide || I.Id != X86_INS_JMP ||
              Target - Part.Parent < Part.ParentSize ||
              Target - Func.Entry < Part.Size)
            return std::nullopt;
          if (isX86LinuxPlainReturn(Image, PC))
            continue;
          if (auto Other = featureTestExit(Image, Target, PC + I.Size)) {
            if (!Reach(*Other, D) || !FallThrough())
              return std::nullopt;
            continue;
          }
          const auto *Sibling = Image.findSymbolAt(Target);
          if (D != 0 || Image.X86LinuxSites->ColdParts.contains(Target) ||
              !Sibling || !Sibling->IsFunc || !Sibling->Size ||
              helperName(Image, Target).empty())
            return std::nullopt;
        }
        if (I.Id == X86_INS_JMP)
          continue;
      }
    } else if (!Wide && I.Id == X86_INS_MOV && X.op_count == 2 &&
               A.type == X86_OP_REG && A.reg == X86_REG_EBP &&
               B.type == X86_OP_REG && B.reg == X86_REG_ESP)
      D = 0;
    else if (I.Id == X86_INS_PUSH && X.op_count == 1 &&
             A.size == Image.getPointerSize()) {
      if (D)
        *D += A.size;
    } else if (I.Id == X86_INS_POP && X.op_count == 1 && A.type == X86_OP_REG &&
               A.size == Image.getPointerSize() &&
               A.reg != (Wide ? X86_REG_RSP : X86_REG_ESP) &&
               (Wide || A.reg != X86_REG_EBP)) {
      if (D)
        *D -= A.size;
    } else if ((I.Id == X86_INS_ADD || I.Id == X86_INS_SUB) &&
               X.op_count == 2 && A.type == X86_OP_REG &&
               A.reg == (Wide ? X86_REG_RSP : X86_REG_ESP) &&
               B.type == X86_OP_IMM) {
      if (D)
        *D += I.Id == X86_INS_SUB ? B.imm : -B.imm;
    } else {
      cs_regs Read, Written;
      uint8_t NR, NW;
      if (cs_regs_access(Dec.getHandle(), I.Raw, Read, &NR, Written, &NW) !=
          CS_ERR_OK)
        return std::nullopt;
      for (auto R : llvm::ArrayRef(Written, NW)) {
        const auto Reg = mapCapstoneReg(static_cast<x86_reg>(R));
        if ((!Wide && Reg.Offset == RBP) || Reg.Offset == RSP)
          D.reset();
      }
    }
    if ((D && (*D < 0 || *D > limits::ir::kSourceFrameAnalysisMaxFrame)) ||
        !FallThrough())
      return std::nullopt;
  }
  return Seen.lookup(Func.Entry);
}

std::optional<int64_t> x86LinuxColdFrame(const BinaryImage &Image,
                                         const MedFunc &Func,
                                         const X86LinuxCalls *Calls) {
  return walkColdFrame(Image, Func, Calls, nullptr);
}

bool isX86LinuxBoundUserStore(const MedFunc &Func, Arch TheArch) {
  using namespace x86reg;
  if (!Func.ExactRegisterParameters || Func.SourceTypeHint ||
      (TheArch != Arch::X86 && TheArch != Arch::X64))
    return false;
  // Only a selected machine contract can install this exact argument
  // order. A symbol spelling alone must not change the ABI of a function.
  const auto Bytes = userStoreBytes(Func.Name);
  if (!Bytes)
    return false;
  const auto &Regs = Func.IntegerArgumentRegisters;
  if (TheArch == Arch::X86 && Bytes == 8)
    return Regs.size() == 3 && Regs[0] == RAX && Regs[1] == RDX &&
           Regs[2] == RCX;
  return Regs.size() == 2 && Regs[0] == RAX && Regs[1] == RCX;
}

bool isX86LinuxBoundVoidHelper(const BinaryImage &Image, const MedOp &Op) {
  // CI.TargetName may be a selection-local placeholder. Use the original
  // linked definition that provided the operand contract before SSA.
  if (Op.Opcode != NdOp::CALL || !Op.IntegerCallSignature || Op.Output.Size ||
      Op.SourceCallHint || !Op.NumInputs || !Op.Inputs[0].isConst())
    return false;
  const auto &Params = Op.IntegerCallSignature->Parameters;
  const auto Target = Op.Inputs[0].ConstVal;
  if (Op.NumInputs == 1)
    return Params.empty() &&
           isX86LinuxNullaryHelper(Image, Target, /*ReturnsWord=*/false);
  if (Op.NumInputs != 1 + Params.size() ||
      (Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !Image.isELF() ||
      !isLinuxKernelTypeImage(Image))
    return false;
  if (Image.Arch == Arch::X86 &&
      llvm::ArrayRef(Params) == llvm::ArrayRef(TwoStackWords)) {
    const auto *S = Image.findSymbolAt(Target);
    return S && i386PageSwap(Image, *S);
  }
  const auto Name = helperName(Image, Target);
  if (Params.size() > 2)
    return extendedVoidParameters(Name, Image.Arch) == llvm::ArrayRef(Params);
  if (x86LinuxVoidParameters(Name, Image.Arch) != Params.size() ||
      (Op.IsTailCall && i386StackTransfer(Name) != X86LinuxCall::Stack::None))
    return false;
  const auto Word = Image.getPointerSize();
  const bool Wide = Image.Arch == Arch::X64;
  if (Params[0].Kind != SourceABICarrierKind::IntegerRegister ||
      Params[0].Register != (Wide ? RDI : RAX) || Params[0].Bytes != Word)
    return false;
  return Params.size() == 1 ||
         (Params[1].Kind == SourceABICarrierKind::IntegerRegister &&
          Params[1].Register == (Wide ? RSI : RDX) &&
          Params[1].Bytes == (takesSecondInt(Name) ? 4 : Word));
}

llvm::ArrayRef<uint64_t>
X86LinuxCalls::Paravirt::argumentRegisters(Arch A) const {
  static constexpr uint64_t I386[] = {x86reg::RAX};
  if (A == Arch::X86)
    return I386;
  static constexpr uint64_t Words[] = {x86reg::RDI, x86reg::RSI};
  if (ABI == Contract::PageStore)
    return Words;
  if (ABI == Contract::PageWord || ABI == Contract::VcpuPreempted ||
      ABI == Contract::SpinUnlock || ABI == Contract::VoidDI)
    return llvm::ArrayRef(Words).take_front(1);
  return {};
}

TypeRef x86LinuxVoidType(const FixedIntegerCallArguments &Signature) {
  std::vector<TypeRef> Params;
  Params.reserve(Signature.Parameters.size());
  for (const auto &P : Signature.Parameters)
    Params.push_back(NdType::makeInt(P.Bytes, false));
  return NdType::makeFunc(NdType::makeVoid(), std::move(Params));
}

namespace {
using VoidCallbackSites =
    llvm::DenseMap<std::pair<va_t, int>, FixedIntegerCallArguments>;

void collectVoidCallbacks(const BinaryImage &Image, const X86LinuxCalls &Calls,
                          const LowFunc &Low, VoidCallbackSites &Sites) {
  size_t Work = limits::ir::kConstantRegisterCallOperations;
  size_t SlotWork = Work;
  X86LinuxCalls::UnchangedGPRs Unchanged;
  for (const auto &Block : Low.Blocks) {
    std::optional<std::map<size_t, MedCallTarget>> Targets;
    for (auto [I, Call] : llvm::enumerate(Block.Ops)) {
      if (!Work)
        return;
      if (Call.NumInputs != 1)
        continue;
      auto Target = Call.Inputs[0];
      if (Call.Opcode == NdOp::CALL && Target.isConst()) {
        auto Reg = x86LinuxRetpolineRegister(Image, Target.Offset);
        if (!Reg || *Reg == x86reg::RSP)
          continue;
        Target = NdVar::reg(*Reg, Image.getPointerSize());
      } else if (Call.Opcode != NdOp::INDIR_CALL)
        continue;
      auto ABI = Calls.callback(Image, Low, Block, I, Target, Work, Unchanged);
      if (!ABI && SlotWork && Call.Opcode == NdOp::INDIR_CALL &&
          !Target.isConst()) {
        // Recheck the LOAD, not the slot initializer. Share one reaching
        // value proof across the block, with its own work budget.
        if (!Targets)
          Targets =
              resolveLowBlockCallTargets(Block, Image.Arch, &SlotWork, &Image);
        if (auto It = Targets->find(I);
            It != Targets->end() && It->second.ThroughSlot)
          ABI = Calls.slotCallback(Image, It->second.Address);
      }
      if (ABI && !ABI->Result)
        Sites.try_emplace(std::make_pair(Call.Addr, Call.Seq),
                          std::move(ABI->Arguments));
    }
  }
}
bool irqFlowHandler(llvm::StringRef Name) {
  return Name == "handle_fasteoi_irq" || Name == "handle_level_irq" ||
         Name == "handle_edge_irq" || Name == "handle_percpu_irq" ||
         Name == "handle_edge_eoi_irq" || Name == "handle_fasteoi_ack_irq" ||
         Name == "handle_fasteoi_mask_irq";
}

// The first argument may become a constant only after the last callee
// probe. Bind the pointer at its use: the same bits in an unrelated integer
// argument must not move with the image.
bool lockHelper(llvm::StringRef Name) {
  return Name == "_raw_spin_lock" || Name == "_raw_spin_unlock" ||
         Name == "_raw_spin_lock_irq" || Name == "_raw_spin_unlock_irq" ||
         Name == "_raw_spin_trylock" || Name == "down_read" ||
         Name == "up_read" || Name == "down_write" || Name == "up_write" ||
         Name == "mutex_lock" || Name == "mutex_unlock" ||
         Name == "mutex_trylock" || Name == "mutex_lock_interruptible" ||
         Name == "mutex_lock_killable";
}

// Propagation preserves a join even when each incoming lock is the same.
// Fold only this argument, and only when all ordinary edges agree. Retain
// other users of the register and the original PHI.
const MedVar *lockConstant(const MedBlock &B, const MedVar &Arg) {
  if (Arg.isConst())
    return &Arg;
  if (!B.ExceptionalPreds.empty() || B.Preds.empty())
    return nullptr;
  for (const auto &Phi : B.Phis) {
    if (Phi.Output != Arg || Phi.Output.Size != Arg.Size ||
        Phi.ExceptionalEntry || Phi.Args.size() != B.Preds.size())
      continue;
    const auto &First = Phi.Args.front().second;
    if (!First.isConst() || First.Size != Arg.Size)
      return nullptr;
    llvm::SmallDenseSet<int, 4> Seen;
    for (const auto &[Id, V] : Phi.Args)
      if (V != First || !Seen.insert(Id).second)
        return nullptr;
    for (int Id : B.Preds)
      if (!Seen.erase(Id))
        return nullptr;
    return &First;
  }
  return nullptr;
}

// The input elided from convert_log is still passed to Xen via the
// guest handle. Verify the xen_mc_fetch field and its actual hypercall
// argument before relocating the store, not every occurrence of the word.
void bindMachineLogHandle(const BinaryImage &Image, MedFunc &F) {
  if (F.Name != "mc_queue_handle" || Image.Arch != Arch::X64 || F.SkippedSSA ||
      F.Blocks.empty() || !Image.LoadsAtLinkAddress || Image.IsRelocatable ||
      Image.functionHasBytePatch(F.Entry) ||
      Image.statedFunctionNameAt(F.Entry) != F.Name)
    return;
  auto &Ops = F.Blocks.front().Ops;
  for (size_t I = 2; I < Ops.size(); ++I) {
    const auto &Command = Ops[I - 2];
    const auto &Field = Ops[I - 1];
    auto &Store = Ops[I];
    if (Command.Dead || Field.Dead || Store.Dead ||
        Command.Opcode != NdOp::STORE || !Command.Inputs[1].isConst() ||
        Command.Inputs[1].Size != 4 || Command.Inputs[1].ConstVal != 1 ||
        Field.Opcode != NdOp::INT_ADD || Field.Inputs[0] != Command.Inputs[0] ||
        !Field.Inputs[1].isConst() || Field.Inputs[1].ConstVal != 24 ||
        Store.Opcode != NdOp::STORE || Store.Inputs[0] != Field.Output)
      continue;
    auto &Handle = Store.Inputs[1];
    if (!Handle.isConst() || Handle.Size != 8 ||
        Handle.Provenance != ConstantAddressProvenance::Unknown ||
        !machineLogObject(Image, Handle.ConstVal))
      continue;
    // XEN_MC_fetch (1): data at +24 in the 64-bit xen_mc. The
    // __HYPERVISOR_mca (48) call must consume the very same record.
    for (const auto &B : F.Blocks)
      for (const auto &Call : B.Ops)
        if (!Call.Dead && Call.Opcode == NdOp::CALL && Call.NumInputs == 3 &&
            Call.Inputs[2] == Command.Inputs[0] && Call.Inputs[1].isConst() &&
            Call.Inputs[1].ConstVal == 48 && Call.Inputs[0].isConst() &&
            Image.statedFunctionNameAt(Call.Inputs[0].ConstVal) ==
                "__SCT__xen_hypercall") {
          Handle.Provenance = ConstantAddressProvenance::DataAddress;
          return;
        }
    return;
  }
}

// i386 materializes a load from ESP + offset for the last stack word.
// Follow that exact slot back through each push. Mark the stored value,
// preserving the load and all stack effects at every optimization level.
MedVar *pushedLastWord(MedBlock &B, const MedOp &Call, unsigned Words) {
  auto Before =
      llvm::MutableArrayRef<MedOp>(B.Ops).take_front(&Call - B.Ops.data());
  auto Prev = [&]() -> MedOp * {
    while (!Before.empty()) {
      auto &Op = Before.back();
      Before = Before.drop_back();
      if (!Op.Dead)
        return &Op;
    }
    return nullptr;
  };
  auto Plain = [](const MedOp *Op, NdOp Code) {
    return Op && Op->Opcode == Code &&
           Op->MemoryOrdering == NdMemoryOrdering::None &&
           Op->MemoryAddressSpace == NdMemoryAddressSpace::Default;
  };
  const auto *Read = Prev();
  // CALL can also store its return PC below ESP after the argument
  // reload. Start the memory proof at the actual SSA read, not at the
  // last instruction of the call. Keep the return slot store intact.
  if (Plain(Read, NdOp::STORE) && Read->Addr == Call.Addr) {
    const auto *Slot = Prev();
    if (!Slot || Slot->Addr != Call.Addr || Slot->Opcode != NdOp::INT_SUB ||
        Slot->Output != Read->Inputs[0] || Slot->Output.Kind != MedVar::Temp ||
        !Slot->Inputs[1].isConst() || Slot->Inputs[1].ConstVal != 4 ||
        Slot->Inputs[0].Kind != MedVar::Reg ||
        Slot->Inputs[0].RegOff != x86reg::RSP)
      return nullptr;
    Read = Prev();
  }
  const auto *Address = Prev();
  if (!Read || !Address || Read->Addr != Call.Addr ||
      !Plain(Read, NdOp::LOAD) ||
      Read->Output != Call.Inputs[Call.NumInputs - 1] ||
      Read->Inputs[0] != Address->Output || Address->Opcode != NdOp::INT_ADD ||
      !Address->Inputs[1].isConst() ||
      Address->Inputs[1].ConstVal != 4 * (Words - 1))
    return nullptr;
  auto SP = Address->Inputs[0];
  // Loads of other arguments can be interleaved with register setup.
  // Do not cross a store, call, ordered access, or an unrelated SP write.
  auto PrevStackOp = [&]() -> MedOp * {
    while (auto *Op = Prev()) {
      if (Op->Opcode != NdOp::COPY && Op->Opcode != NdOp::INT_ADD &&
          Op->Opcode != NdOp::INT_ZEXT && Op->Opcode != NdOp::SUBBYTES &&
          !Plain(Op, NdOp::LOAD))
        return Op;
      if (Op->Output.Kind != MedVar::Temp &&
          (Op->Output.Kind != MedVar::Reg || Op->Output.RegOff == x86reg::RSP))
        return Op;
    }
    return nullptr;
  };
  for (;;) {
    auto *Store = PrevStackOp();
    if (SP.Kind != MedVar::Reg || SP.RegOff != x86reg::RSP || SP.Size != 4 ||
        !Plain(Store, NdOp::STORE) || Store->Inputs[0] != SP ||
        Store->Inputs[1].Size != 4)
      return nullptr;
    if (--Words == 0)
      return &Store->Inputs[1];
    const auto *Push = PrevStackOp();
    if (!Push || Push->Opcode != NdOp::INT_SUB || Push->Output != SP ||
        !Push->Inputs[1].isConst() || Push->Inputs[1].ConstVal != 4)
      return nullptr;
    SP = Push->Inputs[0];
  }
}

// Only the last slot is a copy function. A numeric context size or
// another argument with the same bits is not a code address.
void bindEventCopy(const BinaryImage &Image, MedBlock &Block, MedOp &Op) {
  if (Image.Arch != Arch::X86 || Op.IsTailCall || Op.SourceCallHint ||
      Image.IsRelocatable || !Image.LoadsAtLinkAddress ||
      !Op.Inputs[0].isConst() ||
      helperName(Image, Op.Inputs[0].ConstVal) != "bpf_event_output")
    return;
  auto *V = pushedLastWord(Block, Op, 7);
  if (V && V->isConst() && V->ConstVal &&
      V->Provenance == ConstantAddressProvenance::Unknown &&
      Image.hasAuthenticatedFunctionEntryAt(V->ConstVal))
    V->Provenance = ConstantAddressProvenance::CodeAddress;
}

// Only for an operand whose pointer role was established by its caller.
// Require a stated object, not an arbitrary number within a data segment.
void bindObjectAddress(const BinaryImage &Image, MedVar &V) {
  if (!V.isConst() || V.Size != Image.getPointerSize() ||
      V.Provenance != ConstantAddressProvenance::Unknown ||
      !Image.isDataAddress(V.ConstVal))
    return;
  const auto *S = Image.findSymbolAt(V.ConstVal);
  if (S && S->Size && !S->IsFunc && !S->IsSection && !S->IsBoundaryGuess &&
      S->Origin == NameOrigin::Stated)
    V.Provenance = ConstantAddressProvenance::DataAddress;
}

// Both helpers take two words. trace_seq_puts takes a constant string
// in the second slot. In mm/vmalloc.c vm_area_register_early takes the
// address of a static vm_struct first; its alignment is a scalar even if
// the bits coincide with another image object.
void bindPairOperands(const BinaryImage &Image, MedOp &Op,
                      MedCallInfo *CI = nullptr) {
  if (!Op.Inputs[0].isConst() || Op.SourceCallHint ||
      !Image.LoadsAtLinkAddress || Image.IsRelocatable)
    return;
  auto &Area = Op.Inputs[1];
  if (Area.isConst() && Area.Size == Image.getPointerSize() &&
      Area.Provenance == ConstantAddressProvenance::Unknown &&
      (!CI || CI->Args[0] == Area) &&
      helperName(Image, Op.Inputs[0].ConstVal) == "vm_area_register_early") {
    bindObjectAddress(Image, Area);
    if (CI)
      CI->Args[0] = Area;
    return;
  }
  auto &Text = Op.Inputs[2];
  if (Image.Arch != Arch::X86 || !Text.isConst() || Text.Size != 4 ||
      Text.Provenance != ConstantAddressProvenance::Unknown || Op.Output.Size ||
      (CI && CI->Args[1] != Text) ||
      helperName(Image, Op.Inputs[0].ConstVal) != "trace_seq_puts" ||
      !Image.isDataAddress(Text.ConstVal))
    return;
  Text.Provenance = ConstantAddressProvenance::DataAddress;
  if (CI)
    CI->Args[1] = Text;
}

// tick-broadcast.c returns either a linked object address or (for a
// dynamically allocated cpumask) a loaded pointer. Only the former is a
// relocation. Bind the return before LLVM propagates it to selected callers.
void bindBroadcastObject(const BinaryImage &Image, MedFunc &F) {
  if (Image.Arch != Arch::X86 ||
      !llvm::StringRef(F.Name).starts_with("tick_get_broadcast_") ||
      !Image.LoadsAtLinkAddress || Image.IsRelocatable ||
      !F.CompleteLiftCoverage || F.SourceTypeHint || !F.Params.empty() ||
      helperName(Image, F.Entry) != F.Name)
    return;
  const auto Object =
      llvm::StringSwitch<llvm::StringRef>(F.Name)
          .Case("tick_get_broadcast_device", "tick_broadcast_device")
          .Case("tick_get_broadcast_mask", "tick_broadcast_mask")
          .Case("tick_get_broadcast_oneshot_mask",
                "tick_broadcast_oneshot_mask")
          .Default({});
  if (Object.empty())
    return;
  for (auto &B : F.Blocks)
    for (auto &Op : B.Ops) {
      if (Op.Dead || Op.Opcode != NdOp::RETURN || Op.NumInputs != 1)
        continue;
      auto &V = Op.Inputs[0];
      if (!V.isConst() || V.Size != 4 ||
          V.Provenance != ConstantAddressProvenance::Unknown ||
          !Image.isDataAddress(V.ConstVal))
        continue;
      const auto *S = Image.findSymbolAt(V.ConstVal);
      if (S && S->Name == Object && S->Size && !S->IsFunc && !S->IsSection &&
          !S->IsBoundaryGuess && S->Origin == NameOrigin::Stated)
        V.Provenance = ConstantAddressProvenance::DataAddress;
    }
}

// Device resources, bus searches and SELinux map walks take a callback
// in different positions. Never turn a size, flag or context into code
// just because its bits coincide with an entry point.
void bindCallbackOperands(const BinaryImage &Image, MedBlock &Block, MedOp &Op,
                          MedCallInfo *CI = nullptr) {
  if (!Op.IntegerCallSignature || !Op.Output.Size || Op.NumInputs < 4 ||
      Op.NumInputs > 6 || Op.SourceCallHint || !Op.Inputs[0].isConst() ||
      Image.IsRelocatable || !Image.LoadsAtLinkAddress ||
      (CI && CI->Args.size() + 1 != Op.NumInputs))
    return;
  const auto Callee = helperName(Image, Op.Inputs[0].ConstVal);
  unsigned I;
  if (Op.NumInputs == 6 && Callee == "__devres_alloc_node")
    I = 1;
  else if (Op.NumInputs == 5 && Callee == "bus_find_device")
    I = 4;
  else if (Op.NumInputs == 4 && Callee == "hashtab_map")
    I = 2;
  else
    return;
  auto &Callback = Op.Inputs[I];
  if (Callback.isConst() && Callback.Size == Image.getPointerSize() &&
      Callback.Provenance == ConstantAddressProvenance::Unknown &&
      (!CI || CI->Args[I - 1] == Callback) &&
      Image.hasAuthenticatedFunctionEntryAt(Callback.ConstVal)) {
    Callback.Provenance = ConstantAddressProvenance::CodeAddress;
    if (CI)
      CI->Args[I - 1] = Callback;
  }
  if (Op.NumInputs != 6)
    return;
  // Size, GFP flags and node are numeric even when their bits name
  // the same image object as another operand. Mark the occurrence,
  // not the producer: the very same value can also feed the push.
  for (unsigned J = 2; J != 5; ++J) {
    auto &V = Op.Inputs[J];
    if (!V.isConst() || V.Provenance != ConstantAddressProvenance::Unknown ||
        V.AddressOwnerVA != InvalidVA || (CI && CI->Args[J - 1] != V))
      continue;
    V.Provenance = ConstantAddressProvenance::Scalar;
    if (CI)
      CI->Args[J - 1] = V;
  }
  // The final name may still be a reload through ESP + 4. Relocate
  // the value in the actual push, not the stack address or node ID.
  auto *Name = &Op.Inputs[5];
  if (CI && CI->Args.back() != *Name)
    return;
  if (!Name->isConst() && Image.Arch == Arch::X86 && !Op.IsTailCall)
    Name = pushedLastWord(Block, Op, 2);
  if (Name && Name->isConst() && Name->Size == Image.getPointerSize() &&
      Name->Provenance == ConstantAddressProvenance::Unknown &&
      Image.isDataAddress(Name->ConstVal) &&
      isX86LinuxLogData(Image, Name->ConstVal, 1)) {
    Name->Provenance = ConstantAddressProvenance::DataAddress;
    if (CI && Name == &Op.Inputs[5])
      CI->Args.back() = *Name;
  }
}

// Only the first two arguments of this SMP call are callbacks. A
// machine word in the data slot is not evidence for a code relocation.
void bindSmpOperands(const BinaryImage &Image, MedBlock &Block, MedOp &Op,
                     MedCallInfo *CI = nullptr) {
  if (!Op.IntegerCallSignature || Op.Output.Size || Op.NumInputs != 6 ||
      !Op.Inputs[0].isConst() || (CI && CI->Args.size() != 5) ||
      helperName(Image, Op.Inputs[0].ConstVal) != "on_each_cpu_cond_mask")
    return;
  for (unsigned I : {1u, 2u}) {
    auto &V = Op.Inputs[I];
    if (!V.isConst() || !V.ConstVal || V.Size != Image.getPointerSize() ||
        (V.Provenance != ConstantAddressProvenance::Unknown &&
         V.Provenance != ConstantAddressProvenance::Scalar) ||
        (CI && CI->Args[I - 1] != V) ||
        !Image.hasAuthenticatedFunctionEntryAt(V.ConstVal))
      continue;
    V.Provenance = ConstantAddressProvenance::CodeAddress;
    if (CI)
      CI->Args[I - 1] = V;
  }
  if (Image.Arch != Arch::X86 || Op.IsTailCall || Image.IsRelocatable ||
      !Image.LoadsAtLinkAddress || (CI && CI->Args.back() != Op.Inputs[5]))
    return;
  auto *V = pushedLastWord(Block, Op, 2);
  if (V)
    bindObjectAddress(Image, *V);
}

// VMCOREINFO_SYMBOL serializes the address of a text label as an
// unsigned long. The format is not proof on its own: require both
// immutable strings and a stated symbol, including co-located aliases.
// Only a text value in this one record needs a symbol table lookup.
bool vmcoreTextLabel(const BinaryImage &Image, const MedOp &Op) {
  if (Op.NumInputs != 4 || !Op.Inputs[1].isConst() || !Op.Inputs[2].isConst())
    return false;
  auto Literal = [&](va_t Addr, llvm::StringRef Text) {
    const auto *Bytes = Image.readVA(Addr, Text.size() + 1);
    return Bytes && !Bytes[Text.size()] &&
           llvm::StringRef(reinterpret_cast<const char *>(Bytes),
                           Text.size()) == Text &&
           isX86LinuxLogData(Image, Addr, Text.size() + 1);
  };
  if (!Literal(Op.Inputs[1].ConstVal, "SYMBOL(%s)=%lx\n") ||
      Image.statedFunctionNameAt(Op.Inputs[0].ConstVal) !=
          "vmcoreinfo_append_str")
    return false;
  return llvm::any_of(Image.Symbols, [&](const Symbol &S) {
    return S.Addr == Op.Inputs[3].ConstVal && !S.IsSection &&
           !S.IsBoundaryGuess && !S.IsFunc && S.Origin == NameOrigin::Stated &&
           !S.Name.empty() && Literal(Op.Inputs[2].ConstVal, S.Name);
  });
}

// Keep an ordinary numeric word equal to the text base numeric, even if
// another occurrence in this translation unit needs the relocated address.
void bindTextWords(const BinaryImage &Image, MedOp &Op,
                   MedCallInfo *CI = nullptr) {
  if (!Op.ExactArguments || Op.NumInputs < 3 || !Op.Inputs[0].isConst() ||
      (CI && CI->Args.size() + 1 < Op.NumInputs))
    return;
  const auto *Log = x86LinuxLogger(&Image, Op.Inputs[0].ConstVal);
  if (!Log || Op.NumInputs <= Log->FixedCount ||
      // cdecl's pointer mask covers only the unnamed stack words.
      (Image.Arch == Arch::X64 &&
       !(Op.ExactPointerInputs & (uint64_t{1} << Log->formatIndex()))) ||
      !Op.Inputs[1 + Log->formatIndex()].isConst())
    return;
  for (unsigned I = 1 + Log->FixedCount; I < Op.NumInputs && I <= 64; ++I) {
    auto &V = Op.Inputs[I];
    if (!V.isConst() || !V.ConstVal || V.Size != Image.getPointerSize() ||
        V.Provenance != ConstantAddressProvenance::Unknown ||
        (Op.ExactPointerInputs & (uint64_t{1} << (I - 1))) ||
        (CI && CI->Args[I - 1] != V) || !Image.isCodeAddress(V.ConstVal))
      continue;
    if (I == 3 && Log->FixedCount == 1 && vmcoreTextLabel(Image, Op)) {
      V.Provenance = ConstantAddressProvenance::DataAddress;
      V.AddressOwnerVA = V.ConstVal;
    } else {
      V.Provenance = ConstantAddressProvenance::Scalar;
    }
    if (CI)
      CI->Args[I - 1] = V;
  }
}

// The symbol list is unsorted. Classify each helper once and match
// object uses in one pass, including aliases behind a zero-sized label.
struct ObjectBindings {
  enum class Kind { Other, Sleeping, Spin, ObjectHead, Bitmap };
  llvm::SmallDenseMap<va_t, Kind, 8> Helpers;
  struct Use {
    MedFunc *Owner;
    const MedVar *Value;
    MedVar *Arg;
    MedVar *Input;
    Kind Role;
  };
  llvm::SmallVector<Use, 8> Uses;

  Kind classify(const BinaryImage &Image, va_t Target) {
    auto [It, Inserted] = Helpers.try_emplace(Target, Kind::Other);
    if (Inserted) {
      const auto Name = helperName(Image, Target);
      if (Name == "atomic_notifier_call_chain" ||
          (Image.Arch == Arch::X86 && Name == "seq_buf_vprintf"))
        It->second = Kind::ObjectHead;
      else if (Image.Arch == Arch::X86 && bitmapSearch(Name))
        It->second = Kind::Bitmap;
      else if (lockHelper(Name))
        It->second =
            Name.starts_with("_raw_spin_") ? Kind::Spin : Kind::Sleeping;
    }
    return It->second;
  }

  // Only the object in slot zero is proven here. An event number, bit
  // count or format argument needs its own evidence.
  void collectHead(const BinaryImage &Image, MedFunc &F, MedOp &Op,
                   MedCallInfo *CI = nullptr) {
    if (!Op.IntegerCallSignature || Op.NumInputs != 4 ||
        !Op.Inputs[0].isConst() || Op.SourceCallHint || Image.IsRelocatable ||
        !Image.LoadsAtLinkAddress)
      return;
    auto &Head = Op.Inputs[1];
    if (!Head.isConst() || Head.Size != Image.getPointerSize() ||
        (Head.Provenance != ConstantAddressProvenance::Unknown &&
         Head.Provenance != ConstantAddressProvenance::Scalar) ||
        (CI && (CI->Args.size() != 3 || CI->Args.front() != Head)) ||
        !Image.isDataAddress(Head.ConstVal))
      return;
    const auto Role = classify(Image, Op.Inputs[0].ConstVal);
    if (Role == Kind::Bitmap) {
      bindObjectAddress(Image, Head);
      if (CI)
        CI->Args.front() = Head;
    } else if (Role == Kind::ObjectHead && !Image.functionHasBytePatch(F.Entry))
      Uses.push_back(
          {&F, &Head, &Head, CI ? &CI->Args.front() : nullptr, Role});
  }

  void collectLock(const BinaryImage &Image, MedFunc &F, const MedBlock &B,
                   va_t Target, MedVar &Arg, MedVar *Input = nullptr) {
    const auto *V = lockConstant(B, Arg);
    if (!V || V->Provenance != ConstantAddressProvenance::Unknown ||
        !Image.isDataAddress(V->ConstVal) ||
        isLinkedPerCpuOffset(Image, V->ConstVal) ||
        Image.functionHasBytePatch(F.Entry))
      return;
    const auto Role = classify(Image, Target);
    if (Role == Kind::Spin || Role == Kind::Sleeping)
      Uses.push_back({&F, V, &Arg, Input, Role});
  }

  void bind(const BinaryImage &Image) {
    if (Uses.empty())
      return;
    // Index the small set of uses, not all objects in vmlinux. A lock can
    // be a member (e.g. seqlock_t.lock). Its first word must fit inside
    // a stated object; a zero-size lockdep alias is not an extent.
    constexpr auto Word = sizeof(uint32_t);
    llvm::sort(Uses, [](const Use &L, const Use &R) {
      return L.Value->ConstVal < R.Value->ConstVal;
    });
    const va_t First = Uses.front().Value->ConstVal;
    const va_t Last = Uses.back().Value->ConstVal;
    llvm::SmallDenseMap<MedFunc *, llvm::SmallDenseSet<va_t, 2>, 2> Counters;
    size_t Pending = Uses.size();
    for (const auto &S : Image.Symbols) {
      if (S.Addr > Last || S.Size < Word || S.IsFunc || S.IsSection ||
          S.IsBoundaryGuess || S.Origin != NameOrigin::Stated ||
          (S.Addr < First && First - S.Addr > S.Size - Word))
        continue;
      auto It = llvm::lower_bound(Uses, S.Addr, [](const Use &U, va_t Addr) {
        return U.Value->ConstVal < Addr;
      });
      if (It->Value->ConstVal - S.Addr > S.Size - Word)
        continue;
      const auto *Section = Image.getSectionFor(S.Addr);
      if (Section && S.Size > Section->Size - (S.Addr - Section->VA))
        continue;
      for (; It != Uses.end() && It->Value->ConstVal - S.Addr <= S.Size - Word;
           ++It) {
        if (!It->Arg || (!Section && It->Value->ConstVal != S.Addr))
          continue;
        if (It->Role == Kind::ObjectHead &&
            (It->Value->ConstVal != S.Addr ||
             S.Size < 2 * Image.getPointerSize()))
          continue;
        if (It->Value != It->Arg)
          *It->Arg = *It->Value;
        It->Arg->Provenance = ConstantAddressProvenance::DataAddress;
        if (It->Input)
          *It->Input = *It->Arg;
        if (It->Role == Kind::Spin && S.Size == 2 * Word &&
            It->Value->ConstVal - S.Addr == Word)
          Counters[It->Owner].insert(S.Addr);
        It->Arg = nullptr;
        --Pending;
      }
      if (!Pending)
        break;
    }
    // The sequence word before an embedded spinlock can change while a
    // reader walks an unrelated object. Preserve each real read, including
    // the retry check. Do not invent a reload or an atomic ordering.
    for (auto &[F, Addresses] : Counters)
      for (auto &B : F->Blocks)
        for (auto &Op : B.Ops)
          if (Op.Opcode == NdOp::LOAD && !Op.Dead && Op.Output.Size == Word &&
              Op.MemoryOrdering == NdMemoryOrdering::None &&
              Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
              Op.Inputs[0].isConst() &&
              Addresses.contains(Op.Inputs[0].ConstVal))
            Op.SourceObserved = true;
  }
};
} // namespace

bool X86LinuxCalls::i386MemberCaller(llvm::StringRef Owner) {
  return Owner == "rt_mutex_setprio" || Owner == "padata_do_parallel" ||
         Owner == "d_walk" || Owner == "__sock_recv_timestamp" ||
         irqFlowHandler(Owner);
}

void bindX86LinuxDirectOperands(const BinaryImage &Image,
                                llvm::MutableArrayRef<MedFunc> Functions) {
  if (!Image.LoadsAtLinkAddress || Image.IsRelocatable)
    return;
  ObjectBindings Objects;
  for (auto &F : Functions) {
    bindMachineLogHandle(Image, F);
    bindBroadcastObject(Image, F);
    for (auto &B : F.Blocks)
      for (auto &Op : B.Ops) {
        if (Op.Dead || Op.Opcode != NdOp::CALL)
          continue;
        if (Op.ExactArguments)
          bindTextWords(Image, Op);
        else if (Op.IntegerCallSignature && Op.NumInputs == 11)
          bindEventCopy(Image, B, Op);
        else if (Op.IntegerCallSignature && Op.NumInputs == 6)
          bindSmpOperands(Image, B, Op);
        else if (Op.IntegerCallSignature && Op.NumInputs == 4)
          Objects.collectHead(Image, F, Op);
        else if (Op.IntegerCallSignature && Op.NumInputs == 3)
          bindPairOperands(Image, Op);
        if (!Op.ExactArguments && Op.IntegerCallSignature && Op.Output.Size)
          bindCallbackOperands(Image, B, Op);
        if (Op.NumInputs == 2 && !Op.SourceCallHint &&
            !Op.ScalarCallSignature && Op.Inputs[0].isConst() &&
            Op.Inputs[1].Size == Image.getPointerSize() &&
            (Op.Inputs[1].isConst() || !F.SkippedSSA))
          Objects.collectLock(Image, F, B, Op.Inputs[0].ConstVal, Op.Inputs[1]);
      }
  }
  Objects.bind(Image);
}

void bindX86LinuxCallContracts(const BinaryImage &Image,
                               llvm::ArrayRef<LowFunc> LowFunctions,
                               llvm::MutableArrayRef<MedFunc> Functions) {
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !Image.isELF() ||
      !isLinuxKernelTypeImage(Image))
    return;
  // A bound integer argument list alone says nothing about the result.
  // Use the actual declaration or patch site, never just a dead output.
  // Only an indirect candidate needs the module-wide slot index.
  std::shared_ptr<const X86LinuxCalls> Slots;
  llvm::DenseMap<va_t, const LowFunc *> Bodies;
  // Index by physical word count. Two i386 double words and two
  // scalar arguments need six slots, as does the warning helper.
  std::array<TypeRef, 7> Signatures;
  TypeRef VectorHandler, GrantReference;
  ObjectBindings Objects;
  for (MedFunc &F : Functions) {
    bindMachineLogHandle(Image, F);
    bindBroadcastObject(Image, F);
    std::optional<MedBlockIdIndex> Blocks;
    std::optional<VoidCallbackSites> Callbacks;
    for (MedCallInfo &CI : F.CallInfos) {
      const bool Lock =
          !CI.IsIndirect && !CI.SourceCallHint && CI.Args.size() == 1 &&
          CI.Args.front().Size == Image.getPointerSize() &&
          Image.LoadsAtLinkAddress && !Image.IsRelocatable &&
          (lockHelper(CI.TargetName) ||
           llvm::StringRef(CI.TargetName).starts_with(kAutoFuncPrefix));
      const bool BindResult = CI.ArgumentsFromPrototype && !CI.SourceCallHint &&
                              !CI.SourceCalleeType && CI.VarArgFixedCount < 0;
      const bool Log = !CI.IsIndirect && CI.VarArgFixedCount >= 0 &&
                       !CI.SourceCallHint && !Image.IsRelocatable;
      if (!Lock && !BindResult && !Log)
        continue;
      if (!Blocks)
        Blocks.emplace(F);
      const auto *B = Blocks->first(CI.BlockId);
      if (!B || CI.OpIdx < 0 || size_t(CI.OpIdx) >= B->Ops.size())
        continue;
      auto &Block = F.Blocks[B - F.Blocks.data()];
      MedOp &Op = Block.Ops[CI.OpIdx];
      if (Log)
        bindTextWords(Image, Op, &CI);
      // A signature-owned input and the recovered argument must agree.
      if (Lock && (CI.Args.front().isConst() || !F.SkippedSSA) &&
          (!Op.IntegerCallSignature ||
           (Op.NumInputs == 2 && Op.Inputs[1] == CI.Args.front())))
        Objects.collectLock(Image, F, *B, CI.TargetAddr, CI.Args.front(),
                            Op.IntegerCallSignature ? &Op.Inputs[1] : nullptr);
      if (!BindResult)
        continue;
      if (!CI.IsIndirect && CI.Args.size() == 10 && Op.IntegerCallSignature &&
          Op.NumInputs == 11 && CI.Args.back() == Op.Inputs[10])
        bindEventCopy(Image, Block, Op);
      if (!CI.IsIndirect && Op.Output.Size)
        bindCallbackOperands(Image, Block, Op, &CI);
      if (!CI.IsIndirect && CI.Args.size() == 3)
        Objects.collectHead(Image, F, Op, &CI);
      if (!CI.IsIndirect && CI.Args.size() == 2 && Op.IntegerCallSignature &&
          Op.NumInputs == 3)
        bindPairOperands(Image, Op, &CI);
      if (Op.Output.Size || !Op.IntegerCallSignature ||
          (CI.IsIndirect && Op.IsTailCall && Image.Arch != Arch::X64) ||
          !Op.NumInputs)
        continue;
      const bool TraceTrigger = Image.Arch == Arch::X86 &&
                                CI.Args.size() == 4 &&
                                F.Name == "event_triggers_post_call";
      const bool Member = Image.Arch == Arch::X86 && CI.IsIndirect &&
                          X86LinuxCalls::i386MemberCaller(F.Name);
      const bool Single = Image.Arch == Arch::X86 && CI.IsIndirect &&
                          CI.Args.size() == 1 && !Member;
      if (CI.IsIndirect && !Op.Inputs[0].isConst() &&
          (Image.Arch == Arch::X64 || CI.Args.size() == 2 || TraceTrigger ||
           Member || Single)) {
        // The argument signature deliberately carries no result evidence.
        // Recheck the original occurrence, not the renamed SSA target.
        if (!Slots)
          Slots = x86LinuxCalls(Image);
        if ((!TraceTrigger && !Member && !Single && !Slots->Callbacks &&
             Slots->ApicMethods.empty()) ||
            Op.OriginSeq < 0 || CI.Args.size() + 1 != Op.NumInputs)
          continue;
        if (!Callbacks) {
          Callbacks.emplace();
          if (Bodies.empty())
            for (const auto &Low : LowFunctions)
              Bodies.try_emplace(Low.Entry, &Low);
          if (const auto *Low = Bodies.lookup(F.Entry))
            collectVoidCallbacks(Image, *Slots, *Low, *Callbacks);
        }
        auto It = Callbacks->find({Op.Addr, Op.OriginSeq});
        if (It != Callbacks->end() && It->second == *Op.IntegerCallSignature)
          CI.SourceCalleeType = x86LinuxVoidType(It->second);
        // The in-place sibling of a stack transfer has a separate proof.
        if (!Single || CI.SourceCalleeType)
          continue;
      }
      if (CI.IsIndirect && Op.Inputs[0].isConst()) {
        if (!Slots)
          Slots = x86LinuxCalls(Image);
        if (auto ABI = Slots->slotCallback(Image, Op.Inputs[0].ConstVal);
            ABI && !ABI->Result && CI.Args.size() + 1 == Op.NumInputs &&
            ABI->Arguments == *Op.IntegerCallSignature) {
          CI.SourceCalleeType = x86LinuxVoidType(ABI->Arguments);
          continue;
        }
      }
      if (CI.Args.size() >= Signatures.size())
        continue;
      if (CI.IsIndirect && Image.Arch == Arch::X86 && !Op.Inputs[0].isConst()) {
        // Only the in-place sibling of a proved stack transfer has
        // the descriptor bound to EAX and no machine result. Constant
        // storage operands are checked against paravirt sites below.
        const auto &Params = Op.IntegerCallSignature->Parameters;
        if (Params.size() != 1 || CI.Args.size() != 1 ||
            Params.front().Kind != SourceABICarrierKind::IntegerRegister ||
            Params.front().Register != RAX || Params.front().Bytes != 4 ||
            !llvm::any_of(F.Blocks, [](const MedBlock &Block) {
              return llvm::any_of(Block.Ops, [](const MedOp &Transfer) {
                return Transfer.Opcode == NdOp::INTRINSIC &&
                       Transfer.NumInputs == 6 &&
                       Transfer.Inputs[0].isConst() &&
                       Transfer.Inputs[0].ConstVal ==
                           unsigned(Intrinsic::X86LinuxStackCall);
              });
            }))
          continue;
      } else if (CI.IsIndirect) {
        if (!Op.Inputs[0].isConst())
          continue;
        if (!Slots)
          Slots = x86LinuxCalls(Image);
        const auto It = Slots->ParavirtSites.find(Op.Addr);
        if (It == Slots->ParavirtSites.end() ||
            It->second.Slot != Op.Inputs[0].ConstVal ||
            !It->second.returnsVoid() ||
            CI.Args.size() != It->second.argumentRegisters(Image.Arch).size())
          continue;
      } else {
        if (Op.NumInputs != CI.Args.size() + 1)
          continue;
        if (!isX86LinuxBoundVoidHelper(Image, Op)) {
          if (Image.Arch != Arch::X64 || Op.SourceCallHint ||
              !Op.Inputs[0].isConst() || !Image.hasSection(".parainstructions"))
            continue;
          if (!Slots)
            Slots = x86LinuxCalls(Image);
          auto ABI = Slots->paravirtWrapper(Image, Op.Inputs[0].ConstVal);
          if (ABI && !ABI->Result && ABI->Arguments == *Op.IntegerCallSignature)
            CI.SourceCalleeType = x86LinuxVoidType(ABI->Arguments);
          continue;
        }
      }
      if (!CI.IsIndirect && CI.Args.size() == 5)
        bindSmpOperands(Image, Block, Op, &CI);
      // Same arity does not imply the same widths. Keep the vector and
      // domain-ID signatures out of the ordinary machine-word cache.
      const auto &Params = Op.IntegerCallSignature->Parameters;
      const bool Vector =
          Params.size() == 2 && Image.Arch == Arch::X64 && Params[1].Bytes == 4;
      const bool Grant = Params.size() == 4 && Params[1].Bytes == 2;
      TypeRef &Signature = Vector  ? VectorHandler
                           : Grant ? GrantReference
                                   : Signatures[CI.Args.size()];
      if (!Signature)
        Signature = x86LinuxVoidType(*Op.IntegerCallSignature);
      CI.SourceCalleeType = Signature;
    }
  }
  Objects.bind(Image);
}

// Resolve names once for all the callback sites in the module. Most
// projections never need the extra index (e.g. the call-effect solve).
struct X86LinuxCalls::CallbackIndex {
  std::once_flag Once;
  std::shared_ptr<const types::BTFIntegerCallIndex> Types;
  llvm::DenseMap<va_t, llvm::StringRef> Names;
  struct Table {
    llvm::StringRef Record;
    const Symbol *Object;
  };
  llvm::SmallVector<Table, 6> Tables;

  // arch/x86/kernel/{x86_init,paravirt}.c. Older BTF producers omit the VAR
  // records for these objects. Bind only the published object/struct pairs;
  // never infer a type from a name suffix or the initial contents of a slot.
  void indexTable(const BinaryImage &Image, const Symbol &S) {
    const auto Record = llvm::StringSwitch<llvm::StringRef>(S.Name)
                            // Typed paravirt callbacks only. Callee-save
                            // wrappers hold void *, not function pointers.
                            .Case("pv_ops", "paravirt_patch_template")
                            .Case("efi", "efi")
                            .Case("x86_init", "x86_init_ops")
                            .Case("x86_cpuinit", "x86_cpuinit_ops")
                            .Case("x86_platform", "x86_platform_ops")
                            .Case("x86_apic_ops", "x86_apic_ops")
                            .Default({});
    if (Record.empty())
      return;
    for (auto &T : Tables)
      if (T.Record == Record) {
        T.Object = nullptr;
        return;
      }
    const bool Mapped = !S.IsFunc && S.Size && S.Size <= UINT32_MAX &&
                        Image.isDataAddress(S.Addr) &&
                        Image.readVA(S.Addr, S.Size);
    Tables.push_back({Record, Mapped ? &S : nullptr});
  }

  llvm::StringRef lookup(const BinaryImage &Image, va_t Address) {
    std::call_once(Once, [&] { initialize(Image); });
    return Names.lookup(Address);
  }

  void initialize(const BinaryImage &Image) {
    // PipelineLowIR diagnoses invalid kernel type metadata. A failed
    // optional lookup here cannot grant a carrier or a return type.
    auto Bytes = linuxKernelTypeBytes(Image);
    if (!Bytes) {
      llvm::consumeError(Bytes.takeError());
      return;
    }
    auto Indexed = types::indexBTFIntegerCalls(*Bytes, 8);
    if (!Indexed) {
      llvm::consumeError(Indexed.takeError());
      return;
    }
    Types = std::move(*Indexed);
    llvm::DenseMap<llvm::StringRef, va_t> Owners;
    for (const auto &S : Image.Symbols) {
      if (S.IsBoundaryGuess || S.Origin != NameOrigin::Stated || S.Name.empty())
        continue;
      if (!Image.IsRelocatable && !S.IsSection &&
          (llvm::StringRef(S.Name).starts_with("x86_") || S.Name == "pv_ops" ||
           S.Name == "efi"))
        indexTable(Image, S);
      if (!S.IsFunc)
        continue;
      auto [Owner, New] = Owners.try_emplace(S.Name, S.Addr);
      if (!New && Owner->second != S.Addr)
        Owner->second = InvalidVA;
      auto [It, Added] = Names.try_emplace(S.Addr, S.Name);
      if (!Added && It->second != S.Name)
        It->second = {};
    }
    for (auto &[Addr, Name] : Names)
      if (!Name.empty() && Owners.lookup(Name) != Addr)
        Name = {};
  }
};

namespace {
// A path of complete machine pointers, from the dispatch register back
// to a caller parameter. Loads are kept in reverse order until all
// reaching definitions agree. A partial write cannot define a pointer.
struct CallbackPath {
  NdVar Value;
  llvm::SmallVector<uint32_t, 4> Offsets;
  // Distinguish a definition from a mutable slot even when the loaded
  // pointer happens to equal an address of code in the linked image.
  bool Definition = false;
  // Value is the index register until a byte extension or a local
  // bounds mask proves the lookup. Only then does it name the table.
  va_t PointerTable = InvalidVA;
  // Only the terminal load may be relative to a later embedded base.
  uint32_t BeforeBase = 0;
  bool SavedTable = false;
  bool needsReceiver() const { return BeforeBase || SavedTable; }
  bool operator==(const CallbackPath &) const = default;
};

// A receiver reloaded from a local slot need not be a caller parameter.
// For a guarded dispatch, prove that the call forwards the exact receiver
// from which it loaded the compared function. The comparison alone, or
// the displacement alone, cannot determine an indirect call's type.
struct MemberAddress {
  NdVar Base;
  uint32_t Offset;
};

std::optional<MemberAddress> memberAddress(llvm::ArrayRef<LowOp> Ops,
                                           unsigned Word = 8) {
  const auto &Op = Ops.back();
  const auto Memory = lowMemoryOperands(Op);
  if (!Memory.Complete ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Memory.Address->isTemp() || Memory.Address->Size != 8 || Ops.size() < 2)
    return std::nullopt;
  auto Address = *Memory.Address;
  Ops = Ops.drop_back();
  // Only i386 lifts a word-sized effective address through a wider
  // address temporary. Do not treat an arbitrary extension as a load.
  if (Word == 4) {
    const auto &Extend = Ops.back();
    if (Extend.Addr != Op.Addr || Extend.Opcode != NdOp::INT_ZEXT ||
        Extend.Output != Address || Extend.NumInputs != 1 ||
        !Extend.Inputs[0].isTemp() || Extend.Inputs[0].Size != Word ||
        Ops.size() < 2)
      return std::nullopt;
    Address = Extend.Inputs[0];
    Ops = Ops.drop_back();
  }
  uint32_t Offset = 0;
  const auto &Add = Ops.back();
  if (Add.Opcode == NdOp::INT_ADD && Add.Addr == Op.Addr &&
      Add.Output == Address && Add.NumInputs == 2 && Add.Inputs[1].isConst() &&
      Add.Inputs[1].Offset <= INT32_MAX) {
    Offset = static_cast<uint32_t>(Add.Inputs[1].Offset);
    Address = Add.Inputs[0];
    Ops = Ops.drop_back();
  }
  if (Ops.empty())
    return std::nullopt;
  const auto &Copy = Ops.back();
  if (Copy.Addr != Op.Addr || Copy.Opcode != NdOp::COPY ||
      Copy.Output != Address || Copy.NumInputs != 1 ||
      !Copy.Inputs[0].isReg() || Copy.Inputs[0].Size != Word)
    return std::nullopt;
  return MemberAddress{Copy.Inputs[0], Offset};
}

// kernel/cpu.c selects a union arm. Trace data left in EDX and other
// volatile registers is not passed to the method. The adjacent static
// key identifies the arm even if tracing is off. The trace iterator's
// 'fun' parameter supplies the actual type, not the iterator's arity.
std::optional<types::BTFIntegerCallback>
hotplugCallback(const BinaryImage &Image, X86LinuxCalls::CallbackIndex &Index,
                const LowFunc &Func, const LowBlock &Block, size_t End,
                const NdVar &Target, unsigned RegisterCount, size_t &Work) {
  if (Image.IsRelocatable || (End != 2 && End != 3) || Target.Offset == RSP ||
      Target.Offset > R15 || Target.Offset % 8 ||
      !Block.ExceptionalPreds.empty() || !Target.isReg() || Target.Size != 8 ||
      !getTargetRegInfo(Image.Arch)
           .isCallPreserved(Target.Offset, Target.Size, Image.abiFormat()) ||
      Index.lookup(Image, Func.Entry) != Func.Name)
    return std::nullopt;
  const bool Multi = End == 3;
  const auto Copies = [&](size_t I, NdVar Dest) {
    const auto &Op = Block.Ops[I];
    return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Op.Output == Dest &&
           Op.Inputs[0].isReg() && Op.Inputs[0].Size == Dest.Size;
  };
  const auto &Extend = Block.Ops[End - 1];
  if (!Copies(End - 2, NdVar::reg(RDI, 4)) || Extend.Opcode != NdOp::INT_ZEXT ||
      Extend.NumInputs != 1 || Extend.Output != NdVar::reg(RDI, 8) ||
      Extend.Inputs[0] != NdVar::reg(RDI, 4) ||
      (Multi && !Copies(0, NdVar::reg(RSI, 8))))
    return std::nullopt;

  for (int ID : Block.Preds) {
    if (!Work || unsigned(ID) >= Func.Blocks.size())
      return std::nullopt;
    --Work;
    const auto &Pred = Func.Blocks[ID];
    if (Pred.EndAddr != Block.StartAddr || Pred.Ops.size() < 3)
      continue;
    const auto &Key = Pred.Ops[Pred.Ops.size() - 3];
    if (Key.Opcode != NdOp::INTRINSIC || Key.NumInputs != 4 ||
        !Key.Inputs[0].isConst() ||
        Key.Inputs[0].Offset != unsigned(Intrinsic::X86LinuxJumpLabel) ||
        !Key.Inputs[1].isConst() || Key.Addr != Pred.Ops.back().Addr ||
        Pred.Ops.back().Opcode != NdOp::COND_BR)
      return std::nullopt;
    // struct tracepoint starts with the name pointer and the static key.
    const auto Address = Key.Inputs[1].Offset & ~va_t(3);
    const unsigned Word = Image.getPointerSize();
    const auto *Site =
        Address >= Word ? Image.findSymbolAt(Address - Word) : nullptr;
    if (!Site || Site->IsFunc || Site->IsSection || Site->IsBoundaryGuess ||
        Site->Origin != NameOrigin::Stated || Site->Size < 2 * Word ||
        Site->Name != (Multi ? "__tracepoint_cpuhp_multi_enter"
                             : "__tracepoint_cpuhp_enter"))
      return std::nullopt;
    auto ABI = types::btfIntegerCallback(*Index.Types,
                                         Multi ? "__traceiter_cpuhp_multi_enter"
                                               : "__traceiter_cpuhp_enter",
                                         /*Parameter=*/4, {}, RegisterCount);
    if (ABI && ABI->ResultBytes == 4 && ABI->Widths.size() == 1u + Multi &&
        ABI->Widths[0] == 4 && (!Multi || ABI->Widths[1] == Word))
      return ABI;
    return std::nullopt;
  }
  return std::nullopt;
}

// Some Linux interfaces obtain the receiver from private data, a container
// or an iterator, not from the enclosing function's parameters. Identify
// that local type at its use: a linked implementation, a named BTF method,
// and the exact object forwarded in the receiver register must all agree.
struct LocalMethod {
  llvm::StringRef Record, Member;
  unsigned Loads = 2;
  uint64_t Receiver = RDI;
  llvm::StringRef Alternate = {};
};

LocalMethod localMethod(llvm::StringRef Owner) {
  return llvm::StringSwitch<LocalMethod>(Owner)
      // pipe_buf_release(pipe, buf) loads buf->ops before clearing it.
      .Case("iov_iter_advance", {"pipe_buffer", "release", 2, RSI})
      // put_prev_task(rq, prev) dispatches via prev->sched_class.
      .Case("rt_mutex_setprio", {"task_struct", "put_prev_task", 2, RSI})
      .Case("s_start", {"trace_iterator", "open", 2, RDI, "close"})
      .Case("vchan_complete", {"dmaengine_desc_callback", "callback_result", 0})
      .Case("alloc_fs_context", {"fs_context", "init_fs_context"})
      .Case("perf_event_mmap", {"vm_area_struct", "name"})
      .Case("regmap_irq_sync_unlock",
            {"regmap_irq_chip_data", "get_irq_reg", 1})
      .Case("sk_getsockopt", {"socket", "getname"})
      .Case("ip_rcv_core", {"sk_buff", "destructor", 1})
      .Case("xfrm_confirm_neigh", {"dst_entry", "confirm_neigh"})
      .Case("__tcp_transmit_skb", {"tcp_sock", "md5_lookup"})
      .Case("power_allocator_throttle",
            {"thermal_cooling_device", "get_requested_power"})
      .Case("jit_subprogs", {"bpf_map", "map_poke_untrack"})
      .Case("ud_putcs", {"fb_info", "fb_imageblit"})
      .Case("trace_event_eval_update", {"trace_event_call", "get_fields"})
      .Default({});
}

std::optional<types::BTFIntegerCallback>
localReceiverMethod(const BinaryImage &Image,
                    X86LinuxCalls::CallbackIndex &Index, const LowFunc &Func,
                    const LowBlock &Block, size_t End, NdVar Target,
                    unsigned RegisterCount, size_t &Work) {
  const auto Method = localMethod(Func.Name);
  if (Method.Record.empty() || Image.IsRelocatable || !Target.isReg() ||
      Target.Size != 8 || Target.Offset > R15 || Target.Offset % 8 ||
      Target.Offset == RSP || Target.Offset == Method.Receiver ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Func)))
    return std::nullopt;

  // A zero-depth method is an inline callback descriptor, not an
  // object pointer. Check the result/fallback selection at the call.
  if (!Method.Loads) {
    if (!End)
      return std::nullopt;
    const auto &Result = Block.Ops[End - 1];
    if (Result.Opcode != NdOp::SELECT || Result.Output != NdVar::reg(RSI, 8) ||
        Result.NumInputs != 3 || !Result.Inputs[1].isReg() ||
        Result.Inputs[2] != Result.Output)
      return std::nullopt;
  }
  // Several file-local seq_operations use the name s_start. The trace
  // iterator has its own typed reset helper. Do not transfer this
  // contract to another seq_file just because the owner name matches.
  if (Func.Name == "s_start") {
    if (helperName(Image, Func.Entry) != Func.Name)
      return std::nullopt;
    bool Reset = false;
    for (const auto &B : Func.Blocks) {
      for (const auto &Op : B.Ops) {
        if (!Work)
          return std::nullopt;
        --Work;
        if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
            Op.Inputs[0].isConst() &&
            Index.lookup(Image, Op.Inputs[0].Offset) == "tracing_iter_reset") {
          Reset = true;
          break;
        }
      }
      if (Reset)
        break;
    }
    if (!Reset)
      return std::nullopt;
  } else if (Index.lookup(Image, Func.Entry) != Func.Name)
    return std::nullopt;

  auto Receiver = NdVar::reg(Method.Receiver, 8);
  llvm::SmallVector<uint32_t, 2> Offsets;
  std::optional<uint32_t> SavedReceiver;
  auto *B = &Block;
  for (;;) {
    if (!B->ExceptionalPreds.empty())
      return std::nullopt;
    while (End) {
      if (!Work)
        return std::nullopt;
      --Work;
      const auto &Op = B->Ops[--End];
      if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::CALL ||
          Op.Opcode == NdOp::INDIR_CALL)
        return std::nullopt;
      if (SavedReceiver && Op.Opcode != NdOp::LOAD &&
          opcodeSupportsMemoryAddressSpace(Op.Opcode)) {
        if (Method.Loads || Op.Opcode != NdOp::STORE)
          return std::nullopt;
        const auto Store =
            memberAddress(llvm::ArrayRef(B->Ops).take_front(End + 1));
        if (!Store || Store->Base != NdVar::reg(RSP, 8) || *SavedReceiver < 8 ||
            (Store->Offset < *SavedReceiver + 8 &&
             Store->Offset + lowMemoryOperands(Op).AccessSize >
                 *SavedReceiver - 8))
          return std::nullopt;
      }
      const auto &Out = Op.Output;
      if (!Out.isReg() || !Out.Size || Out.Offset > R15 + 7)
        continue;
      const auto Reg = Out.Offset / 8 * 8;
      if (Reg == RSP && SavedReceiver)
        return std::nullopt;
      if (Reg != Target.Offset && (SavedReceiver || Reg != Receiver.Offset))
        continue;
      // A partial update of either the dispatch pointer or the object
      // invalidates the identity.
      if (Out.Offset != Reg || Out.Size != 8 || Op.Opcode != NdOp::COPY ||
          Op.NumInputs != 1 || Op.Inputs[0].Size != 8)
        return std::nullopt;
      if (Op.Inputs[0].isReg()) {
        if (Op.Inputs[0].Offset == RSP || Op.Inputs[0].Offset > R15 ||
            Op.Inputs[0].Offset % 8)
          return std::nullopt;
        (Reg == Target.Offset ? Target : Receiver) = Op.Inputs[0];
      } else {
        if (!End)
          return std::nullopt;
        const auto &Load = B->Ops[End - 1];
        if (Load.Opcode != NdOp::LOAD || Load.Output != Op.Inputs[0] ||
            Load.Addr != Op.Addr)
          return std::nullopt;
        auto At = memberAddress(llvm::ArrayRef(B->Ops).take_front(End));
        if (!At)
          return std::nullopt;
        if (Reg != Target.Offset) {
          if (At->Base.Offset != RSP)
            return std::nullopt;
          SavedReceiver = At->Offset;
          continue;
        }
        if (At->Base.Offset == RSP) {
          // dmaengine_desc_get_callback captures callback, callback_result
          // and callback_param in consecutive words. Match the result
          // slot relative to the saved argument. The selected fallback
          // result address in a scratch GPR is not a third parameter.
          if (!Method.Loads && SavedReceiver &&
              At->Offset + 8 == *SavedReceiver && Offsets.empty())
            return types::btfNamedCallback(*Index.Types, Method.Record, {8},
                                           Method.Member, RegisterCount);
          if (!Method.Loads)
            return std::nullopt;
          // Both uses can reload the same local pointer. No store,
          // call or change of SP may separate the reads.
          if (!SavedReceiver || *SavedReceiver != At->Offset ||
              Offsets.size() != Method.Loads)
            return std::nullopt;
          SavedReceiver.reset();
          Target = Receiver;
        } else {
          if (Offsets.size() == Method.Loads)
            return std::nullopt;
          Target = At->Base;
          Offsets.push_back(At->Offset);
        }
      }
      if (!SavedReceiver && Target == Receiver) {
        if (Offsets.size() != Method.Loads)
          return std::nullopt;
        std::reverse(Offsets.begin(), Offsets.end());
        auto ABI = types::btfNamedCallback(*Index.Types, Method.Record, Offsets,
                                           Method.Member, RegisterCount);
        if (ABI || Method.Alternate.empty())
          return ABI;
        return types::btfNamedCallback(*Index.Types, Method.Record, Offsets,
                                       Method.Alternate, RegisterCount);
      }
    }
    // Never select one reaching definition from a join.
    if (B->StartAddr == Func.Entry || B->Preds.size() != 1 || !Work ||
        unsigned(B->Preds.front()) >= Func.Blocks.size())
      return std::nullopt;
    --Work;
    B = &Func.Blocks[B->Preds.front()];
    End = B->Ops.size();
  }
}

// JE specialized or JNE indirect. Only the inequality edge of this
// exact comparison can dispatch through the unmodified register.
bool guardsDispatch(llvm::ArrayRef<LowOp> Ops, size_t I, va_t Next,
                    va_t Fallthrough) {
  const auto &Sub = Ops[I];
  const auto &Branch = Ops.back();
  if (Ops.size() - I < 4 || Branch.Opcode != NdOp::COND_BR ||
      Branch.NumInputs != 2 || !Branch.Inputs[0].isConst() ||
      Branch.Inputs[0].Offset == Fallthrough ||
      (Branch.Inputs[0].Offset != Next && Fallthrough != Next))
    return false;
  const auto Predicate = Next == Fallthrough ? NdOp::COPY : NdOp::BOOL_NOT;
  const auto &Test = Ops[I + 1];
  const auto &Flag = Ops[Ops.size() - 2];
  return Test.Addr == Sub.Addr && Test.Opcode == NdOp::INT_EQUAL &&
         Test.Output == NdVar::reg(ZF, 1) && Test.NumInputs == 2 &&
         Test.Inputs[0] == Sub.Output && Test.Inputs[1].isConst() &&
         !Test.Inputs[1].Offset && Flag.Opcode == Predicate &&
         Flag.Addr == Branch.Addr && Flag.Output == Branch.Inputs[1] &&
         Flag.NumInputs == 1 && Flag.Inputs[0] == Test.Output &&
         llvm::all_of(Ops.slice(I + 2, Ops.size() - I - 4),
                      [&](const LowOp &Op) {
                        return Op.Addr == Sub.Addr && Op.Output != Test.Output;
                      });
}

// include/net/dst.h uses INDIRECT_CALL_INET. Both the linked direct
// implementation and the named method in this kernel's dst_entry must
// establish the same prototype. A field displacement alone is not a type.
llvm::StringRef dstMethod(llvm::StringRef Guard) {
  if (Guard == "ip_output" || Guard == "ip6_output")
    return "output";
  if (Guard == "ip6_input" || Guard == "ip_local_deliver")
    return "input";
  return {};
}

// An address-taken continuation on a disjoint path cannot supply values to
// this block. A second entry anywhere inside the block can bypass its guard.
bool hasIndependentEntry(const LowFunc &Func, const LowBlock &Block) {
  const auto Enters = [&](const auto &Roots) {
    auto It = Roots.lower_bound(Block.StartAddr);
    if (It != Roots.end() && *It == Func.Entry)
      ++It;
    return It != Roots.end() && *It < Block.EndAddr;
  };
  return Block.EndAddr <= Block.StartAddr || Enters(Func.ModuleAnalysisRoots) ||
         Enters(Func.OrdinaryModuleAnalysisRoots);
}

std::optional<types::BTFIntegerCallback>
guardedCallback(const BinaryImage &Image, X86LinuxCalls::CallbackIndex &Index,
                const LowFunc &Func, const LowBlock &Block, size_t End,
                NdVar Target, llvm::ArrayRef<uint64_t> Registers,
                size_t &Work) {
  if (!Work || !Target.isReg() || Target.Size != 8 || Target.Offset == RSP ||
      Target.Offset > R15 || Target.Offset % 8 || Block.Preds.size() != 1 ||
      !Image.isCodeAddress(Func.Entry))
    return std::nullopt;
  const CallRegisterBodyView Body(Func);
  if (!Body.Complete || Body.UnsafeIndirectBranches ||
      (Body.HasIndependentRoots && Image.IsRelocatable))
    return std::nullopt;
  // Walk a single chain of dominating predecessors. Track only full
  // register copies from a base plus displacement. Spill stores below
  // the receiver can coexist with it, but cannot supply its value.
  std::optional<uint32_t> Slot, Member;
  unsigned Receiver = 0;
  uint64_t StoreEnd = 0;
  uint32_t Written = 0, Setup = 0;
  va_t Next = InvalidVA;
  llvm::StringRef Guard;
  // A bare indirect call and a tail epilogue can both share the
  // arguments prepared before the guard. Neither proves a stack reload.
  const bool Bare = !End;
  bool RestoredSP = false;
  const auto SP = NdVar::reg(RSP, 8);
  auto *B = &Block;
  for (;;) {
    if (!B->ExceptionalPreds.empty() ||
        (Body.HasIndependentRoots && hasIndependentEntry(Func, *B)))
      return std::nullopt;
    const auto Ops = llvm::ArrayRef(B->Ops).take_front(End);
    while (End) {
      if (!Work)
        return std::nullopt;
      --Work;
      const auto &Op = Ops[--End];
      if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::CALL ||
          Op.Opcode == NdOp::INDIR_CALL)
        return std::nullopt;
      if (Op.Opcode == NdOp::STORE) {
        const auto At = memberAddress(Ops.take_front(End + 1));
        if (!At || At->Base != SP)
          return std::nullopt;
        StoreEnd = std::max<uint64_t>(
            StoreEnd, At->Offset + lowMemoryOperands(Op).AccessSize);
      } else if (Op.Opcode != NdOp::LOAD &&
                 opcodeSupportsMemoryAddressSpace(Op.Opcode))
        return std::nullopt;
      if (Next != InvalidVA && (!Slot || Guard.empty()) &&
          Op.Opcode == NdOp::INT_SUB && Op.NumInputs == 2 &&
          Op.Inputs[0] == Target && Op.Inputs[1].isConst() &&
          guardsDispatch(Ops, End, Next, B->EndAddr)) {
        const auto Addr = Op.Inputs[1].Offset;
        const auto Name = Index.lookup(Image, Addr);
        if (Name.empty() || helperName(Image, Addr) != Name ||
            (!Slot &&
             (dstMethod(Name).empty() ||
              (!Guard.empty() && dstMethod(Guard) != dstMethod(Name)))))
          return std::nullopt;
        Guard = Name;
      }
      const auto &Out = Op.Output;
      if (!Out.isReg() || Out.Offset > R15 + 7)
        continue;
      const auto Reg = Out.Offset / 8 * 8;
      if (Reg == RSP) {
        if (Slot)
          return std::nullopt;
        RestoredSP = true;
        continue;
      }
      const auto Mask = 1u << (Reg / 8);
      const bool First = !(Written & Mask);
      Written |= Mask;
      if (First && B == &Block && Reg == Out.Offset && Out.Size == 8)
        Setup |= Mask;
      const bool Dispatch = Reg == Target.Offset;
      if (!Dispatch && (!First || Slot || B != &Block || RestoredSP))
        continue;
      if (!End || Out.Size != 8 || Op.Opcode != NdOp::COPY ||
          Op.NumInputs != 1 || Ops[End - 1].Opcode != NdOp::LOAD ||
          Ops[End - 1].Output.Size != 8 || Ops[End - 1].Addr != Op.Addr ||
          Ops[End - 1].Output != Op.Inputs[0]) {
        if (Dispatch)
          return std::nullopt;
        continue;
      }
      const auto At = memberAddress(Ops.take_front(End));
      if (!Dispatch) {
        if (At && At->Base == SP) {
          auto It = llvm::find(Registers, Reg);
          if (It != Registers.end()) {
            Receiver = It - Registers.begin();
            Slot = At->Offset;
          }
        }
        continue;
      }
      if (!At || Guard.empty())
        return std::nullopt;
      if (!Slot) {
        if (At->Base == SP || Image.IsRelocatable)
          return std::nullopt;
        auto Direct = types::btfDefinitionCallback(*Index.Types, Guard, {},
                                                   Registers.size());
        auto Method =
            types::btfNamedCallback(*Index.Types, "dst_entry", At->Offset,
                                    dstMethod(Guard), Registers.size());
        if (Direct && Method && Direct->ResultBytes == Method->ResultBytes &&
            Direct->Widths == Method->Widths)
          return Method;
        return std::nullopt;
      }
      if (!Member) {
        Member = At->Offset;
        Target = At->Base;
        continue;
      }
      if (At->Base != SP || At->Offset != *Slot || StoreEnd > *Slot)
        return std::nullopt;
      auto ABI = types::btfGuardedSelfCallback(*Index.Types, Guard, Receiver,
                                               *Member, Registers.size());
      if (!ABI)
        return std::nullopt;
      for (auto R : Registers.take_front(ABI->Widths.size()))
        if (!(Setup & (1u << (R / 8))))
          return std::nullopt;
      return ABI;
    }
    if ((!Slot && !Bare && !RestoredSP) || !Work ||
        B->StartAddr == Func.Entry || B->Preds.size() != 1 ||
        unsigned(B->Preds.front()) >= Func.Blocks.size())
      return std::nullopt;
    --Work;
    Next = B->StartAddr;
    B = &Func.Blocks[B->Preds.front()];
    End = B->Ops.size();
  }
}

// STORE [rsp],rdi; CALL observer; LOAD ..., [rsp]. The observer takes
// just that record pointer, not a stack argument. The immediately adjacent
// operations exclude changes of SP and intervening (even partial) stores.
// Continue proving the original pointer, including every incoming CFG edge.
bool reloadsReceiver(const BinaryImage &Image,
                     X86LinuxCalls::CallbackIndex &Index,
                     llvm::ArrayRef<LowOp> Ops) {
  const auto &Store = Ops[1];
  const auto &Call = Ops[2];
  if (Store.Opcode != NdOp::STORE || Store.NumInputs != 2 ||
      Store.Inputs[1] != NdVar::reg(RDI, 8) || Call.Opcode != NdOp::CALL ||
      Call.NumInputs != 1 || !Call.Inputs[0].isConst())
    return false;
  const auto SP = NdVar::reg(RSP, 8);
  auto Saved = memberAddress(Ops.take_front(2));
  const auto Reload = memberAddress(Ops.take_back(2));
  if (!Saved || Saved->Base != SP || Saved->Offset || !Reload ||
      Reload->Base != SP || Reload->Offset)
    return false;
  const auto Address = Call.Inputs[0].Offset;
  const auto Name = Index.lookup(Image, Address);
  return !Name.empty() && helperName(Image, Address) == Name &&
         types::btfHasRecordReceiver(*Index.Types, Name, /*RegisterCount=*/1);
}

// A callback captured in a local may be restored after entering an
// RCU read section. The no-argument observer has no outgoing stack
// operands. Follow the saved pointer at its store, never reload its
// source field. Reject a changed SP, any alias or any other call.
bool reloadsLocalMethod(const BinaryImage &Image, const LowBlock &B,
                        size_t &End, NdVar &V, size_t &Work) {
  const auto SP = NdVar::reg(RSP, 8);
  const auto Reload = memberAddress(llvm::ArrayRef(B.Ops).take_front(End + 1));
  if (!Reload || Reload->Base != SP || Reload->Offset % 8)
    return false;
  bool Entered = false;
  for (size_t I = End; I && Work;) {
    --Work;
    const auto &Op = B.Ops[--I];
    if (Op.Output.isReg() && Op.Output.Offset / 8 == RSP / 8)
      return false;
    if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
        Op.Inputs[0].isConst() &&
        helperName(Image, Op.Inputs[0].Offset) == "__rcu_read_lock" &&
        !Entered) {
      Entered = true;
      continue;
    }
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Opcode == NdOp::INTRINSIC)
      return false;
    if (Op.Opcode == NdOp::LOAD || !opcodeSupportsMemoryAddressSpace(Op.Opcode))
      continue;
    if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2)
      return false;
    const auto Slot = memberAddress(llvm::ArrayRef(B.Ops).take_front(I + 1));
    if (!Slot || Slot->Base != SP)
      return false;
    const auto &Value = Op.Inputs[1];
    if (Slot->Offset >= Reload->Offset + 8 ||
        Slot->Offset + Value.Size <= Reload->Offset)
      continue;
    if (!Entered || Slot->Offset != Reload->Offset || Value.Size != 8 ||
        !Value.isReg() || Value.Offset > R15 || Value.Offset % 8 || Value == SP)
      return false;
    End = I;
    V = Value;
    return true;
  }
  return false;
}

// array_index_nospec(index, count): the carry from the unsigned comparison
// becomes a full-width mask. The checked value and the final SIB index must
// be the same zero-extended word. A nearby comparison alone proves nothing.
bool masksTableIndex(const BinaryImage &Image, const LowBlock &B, size_t End,
                     const NdVar &Index, uint64_t Count, size_t &Work) {
  const va_t Limit = B.Ops[End].Addr;
  for (unsigned N = 0; N != 4; ++N) {
    if (!End)
      return false;
    const auto PC = B.Ops[End - 1].Addr;
    do {
      if (!Work)
        return false;
      --Work;
      --End;
    } while (End && B.Ops[End - 1].Addr == PC);
  }
  const auto Start = B.Ops[End].Addr;
  if (Start >= Limit || Image.hasBytePatchIn(Start, Limit - Start))
    return false;
  const auto *Code = Image.readVA(Start, Limit - Start);
  Decoder Dec;
  if (!Code || !Dec.init(Arch::X64))
    return false;
  uint64_t Mask = RSP;
  va_t PC = Start;
  for (unsigned Kind : {X86_INS_MOV, X86_INS_CMP, X86_INS_SBB, X86_INS_AND}) {
    DecodedInsn Inst;
    if (PC >= Limit ||
        !Dec.decodeOne(Code + (PC - Start), Limit - PC, PC, Inst) ||
        Inst.Id != Kind)
      return false;
    PC += Inst.Size;
    const auto &X = Inst.Raw->detail->x86;
    if (X.op_count != 2 || X.operands[0].type != X86_OP_REG)
      return false;
    const auto &Dst = X.operands[0], &Src = X.operands[1];
    const auto Reg = mapCapstoneReg(Dst.reg).Offset;
    if (Kind == X86_INS_MOV) {
      if (Reg > R15 || Reg == Index.Offset || Reg == RSP)
        return false;
      Mask = Reg;
    }
    const bool Final = Kind == X86_INS_AND;
    const unsigned Width = Kind == X86_INS_MOV || Final ? 4 : 8;
    if (Dst.size != Width || Reg != (Final ? Index.Offset : Mask))
      return false;
    if (Kind == X86_INS_CMP) {
      if (Src.type != X86_OP_IMM || uint64_t(Src.imm) != Count)
        return false;
    } else if (Src.type != X86_OP_REG || Src.size != Width ||
               mapCapstoneReg(Src.reg).Offset !=
                   (Kind == X86_INS_MOV ? Index.Offset : Mask))
      return false;
  }
  return PC == Limit;
}

// A bounded index selects a mutable pointer, not an address constant
// or a fixed element. Recognize the full SIB load before following its
// index through predecessors. No part of the table is read for a target.
bool tracePointerTable(const BinaryImage &Image, const LowBlock &B, size_t I,
                       CallbackPath &Path, size_t &Work) {
  if (I < 3 || Work < 3 || Path.Offsets.empty())
    return false;
  const auto &Scale = B.Ops[I - 3], &Copy = B.Ops[I - 2], &Add = B.Ops[I - 1],
             &Load = B.Ops[I];
  if (Scale.Addr != Load.Addr || Copy.Addr != Load.Addr ||
      Add.Addr != Load.Addr || Scale.Opcode != NdOp::INT_MULT ||
      Scale.NumInputs != 2 || !Scale.Inputs[0].isReg() ||
      Scale.Inputs[0].Size != 8 || Scale.Inputs[1] != NdVar::scalar(8, 8) ||
      !Scale.Output.isTemp() || Scale.Output.Size != 8 ||
      Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
      Copy.Inputs[0] != Scale.Output || !Copy.Output.isTemp() ||
      Copy.Output.Size != 8 || Add.Opcode != NdOp::INT_ADD ||
      Add.NumInputs != 2 || Add.Inputs[0] != Copy.Output ||
      !Add.Inputs[1].isConst() || Add.Inputs[1].Size != 8 ||
      Add.Output != Copy.Output || Load.Inputs[0] != Add.Output)
    return false;
  Work -= 3;
  const auto *S = Image.findSymbolAt(Add.Inputs[1].Offset);
  if (S && S->Name == "bpf_map_types" && S->Size && S->Size % 8 == 0 &&
      Image.LoadsAtLinkAddress && Image.readVA(S->Addr, S->Size) &&
      !Image.hasBytePatchIn(S->Addr, S->Size) &&
      masksTableIndex(Image, B, I - 3, Scale.Inputs[0], S->Size / 8, Work)) {
    Path.PointerTable = S->Addr;
    Path.Value = NdVar::cst(S->Addr, 8);
    return true;
  }
  if (!S || (S->Name != "inet_offloads" && S->Name != "inet6_offloads") ||
      S->Size != 256 * 8 || Image.hasBytePatchIn(S->Addr, S->Size))
    return false;
  Path.PointerTable = S->Addr;
  Path.Value = Scale.Inputs[0];
  return true;
}

// movzx r32, byte also defines its r64 view. A narrow write alone,
// a sign extension or a wider source cannot bound this table index.
bool extendsByte(const LowBlock &B, size_t I) {
  const auto &Op = B.Ops[I];
  if (Op.Opcode != NdOp::INT_ZEXT || Op.NumInputs != 1)
    return false;
  if (Op.Inputs[0].Size == 1)
    return true;
  if (I < 2 || Op.Inputs[0] != NdVar::reg(Op.Output.Offset, 4))
    return false;
  const auto &Ext = B.Ops[I - 2], &Copy = B.Ops[I - 1];
  return Ext.Addr == Op.Addr && Copy.Addr == Op.Addr &&
         Ext.Opcode == NdOp::INT_ZEXT && Ext.NumInputs == 1 &&
         Ext.Inputs[0].Size == 1 && Ext.Output.isTemp() &&
         Ext.Output.Size == 4 && Copy.Opcode == NdOp::COPY &&
         Copy.NumInputs == 1 && Copy.Inputs[0] == Ext.Output &&
         Copy.Output == Op.Inputs[0];
}

bool registerOnlyObserver(const BinaryImage &Image,
                          X86LinuxCalls::CallbackIndex &Index,
                          const LowOp &Op) {
  if (Op.NumInputs != 1 || !Op.Inputs[0].isConst())
    return false;
  const auto Target = Op.Inputs[0].Offset;
  auto Name = helperName(Image, Target);
  if (Name.empty() || Name != Index.lookup(Image, Target))
    return false;
  // A scalar-only register call has no outgoing stack operands.
  const auto Layout =
      getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.abiFormat());
  if (types::btfDefinitionCallback(*Index.Types, Name, {},
                                   Layout.Registers.size()))
    return true;
  // rtnetlink.c's four-scalar helper also occurs as an untyped
  // constant-propagated clone with the capability folded away.
  return Name.consume_front("rtnl_link_get_net_capable.constprop.") &&
         !Name.empty() &&
         Name.find_first_not_of("0123456789") == llvm::StringRef::npos;
}

// Recover the saved table, not a fresh read of its (possibly mutable)
// source field. The sole definition must dominate the reload in a fixed,
// private frame. Inspect only predecessors of this use: the compiler can
// reuse the same slot later. Charge both the edges and the operations.
std::optional<size_t> savedTable(const BinaryImage &Image,
                                 X86LinuxCalls::CallbackIndex &Index,
                                 const LowFunc &Func, const LowBlock &Block,
                                 size_t End, uint32_t Slot, size_t &Work) {
  const auto SP = NdVar::reg(RSP, 8);
  const auto &Entry = Func.Blocks.front();
  if (!Slot || Slot % 8 || Entry.StartAddr != Func.Entry ||
      !Entry.Preds.empty() || Index.lookup(Image, Func.Entry).empty())
    return std::nullopt;
  llvm::SmallVector<const LowBlock *, 8> Pending{&Block};
  llvm::SmallDenseSet<int, 8> Seen;
  std::optional<size_t> Saved;
  bool Allocated = false;
  while (!Pending.empty()) {
    const auto *B = Pending.pop_back_val();
    if (!B->ExceptionalPreds.empty() || hasIndependentEntry(Func, *B))
      return std::nullopt;
    // A backedge to the reload must check the whole block on revisit.
    const auto Ops = llvm::ArrayRef(B->Ops);
    for (size_t I = End; I;) {
      if (!Work)
        return std::nullopt;
      --Work;
      const auto &Op = Ops[--I];
      if (Op.Output.isReg() && Op.Output.Offset / 8 == RSP / 8) {
        if (B != &Entry || !Saved || Op.Output != SP ||
            Op.Opcode != NdOp::INT_SUB || Op.NumInputs != 2 ||
            Op.Inputs[0] != SP || !Op.Inputs[1].isConst() ||
            Op.Inputs[1].Offset < Slot + 8 || Op.Inputs[1].Offset > INT32_MAX)
          return std::nullopt;
        Allocated = true;
        break;
      }
      if (Op.Opcode == NdOp::CALL) {
        if (!registerOnlyObserver(Image, Index, Op))
          return std::nullopt;
        continue;
      }
      if (Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC)
        return std::nullopt;
      // A copy of SP must address a direct memory operand or form the
      // address of a disjoint object above the saved word. In particular
      // do not let an observer receive a pointer into the spill itself.
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Op.Inputs[0] == SP) {
        if (!Op.Output.isTemp() || I + 1 >= Ops.size())
          return std::nullopt;
        const auto &Next = Ops[I + 1];
        if (Next.Addr != Op.Addr)
          return std::nullopt;
        if (Next.Opcode == NdOp::INT_ADD && Next.NumInputs == 2 &&
            Next.Inputs[1].isConst() && Next.Inputs[1].Offset >= Slot + 8 &&
            Next.Inputs[1].Offset <= INT32_MAX)
          continue;
        const auto J = I + 1 + (Next.Opcode == NdOp::INT_ADD);
        if (J >= Ops.size() || Ops[J].Addr != Op.Addr ||
            (Ops[J].Opcode != NdOp::STORE && Ops[J].Opcode != NdOp::LOAD) ||
            !memberAddress(Ops.take_front(J + 1)))
          return std::nullopt;
      }
      if (Op.Opcode == NdOp::LOAD ||
          !opcodeSupportsMemoryAddressSpace(Op.Opcode))
        continue;
      const auto At = memberAddress(Ops.take_front(I + 1));
      if (!At)
        return std::nullopt;
      // The receiver can be reference-counted across a helper call.
      // No address of this private slot escaped through any predecessor.
      if (Op.Opcode == NdOp::ATOMIC_ADD && At->Base != SP)
        continue;
      if (Op.Opcode != NdOp::STORE || At->Base != SP || Op.NumInputs != 2 ||
          Op.Inputs[1] == SP)
        return std::nullopt;
      const auto &V = Op.Inputs[1];
      if (At->Offset >= Slot + 8 || At->Offset + V.Size <= Slot)
        continue;
      if (B != &Entry || Saved || At->Offset != Slot || V.Size != 8 ||
          !V.isReg() || V.Offset > R15 || V.Offset % 8)
        return std::nullopt;
      Saved = I;
    }
    if (B != &Entry && B->Preds.empty())
      return std::nullopt;
    for (int ID : B->Preds) {
      if (!Work || unsigned(ID) >= Func.Blocks.size() ||
          Func.Blocks[ID].Id != ID)
        return std::nullopt;
      --Work;
      if (Seen.insert(ID).second)
        Pending.push_back(&Func.Blocks[ID]);
    }
    if (!Pending.empty())
      End = Pending.back()->Ops.size();
  }
  return Allocated ? Saved : std::nullopt;
}

// Additional paths available only for linked amd64 BTF methods. A saved
// table restarts the register walk immediately before its unique store.
struct TypedMethodTrace {
  std::optional<size_t> EntryStore;
};

bool traceBlock(const BinaryImage &Image, const X86LinuxCalls &Calls,
                const LowFunc &Func, const LowBlock &B, size_t End,
                CallbackPath &Path, size_t &Work, bool GlobalRoot = false,
                X86LinuxCalls::UnchangedGPRs *Unchanged = nullptr,
                TypedMethodTrace *Method = nullptr) {
  const auto &TRI = getTargetRegInfo(Image.Arch);
  auto &V = Path.Value;
  auto &Offsets = Path.Offsets;
  // Large dispatchers repeatedly cross the same prefix. Cache only
  // complete passes without a definition, never a result, path or type.
  // Keep charging the predecessor edges on every visit.
  bool Whole = Unchanged && End == B.Ops.size() && V.isReg() && V.Size == 8 &&
               V.Offset <= R15 && V.Offset % 8 == 0;
  if (Whole && (Unchanged->lookup(&B) & family(V.Offset)))
    return true;
  va_t Use = End < B.Ops.size() ? B.Ops[End].Addr : InvalidVA;
  while (End && Work) {
    --Work;
    const bool Address = TRI.PointerSize == 4 && V.isTemp() && V.Size == 8;
    if ((!Address && V.Size != TRI.PointerSize) || (!V.isReg() && !V.isTemp()))
      return false;
    const LowOp &Op = B.Ops[--End];
    if (V.isTemp() && Use != InvalidVA && Op.Addr != Use)
      return false;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      if (Op.Addr == Func.Entry && Op.Opcode == NdOp::CALL &&
          Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
          isX86LinuxPlainReturn(Image, Op.Inputs[0].Offset))
        continue;
      if (!V.isReg())
        return false;
      // A direct SysV call can define the receiver in RAX. This ends
      // the path: never trace a caller-saved value through that call.
      if (GlobalRoot && Calls.Callbacks && Path.PointerTable == InvalidVA &&
          !Offsets.empty() && V == NdVar::reg(RAX, 8) && Op.Output == V &&
          Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
          Op.Inputs[0].isConst() && Op.Inputs[0].Size == 8) {
        V = Op.Inputs[0];
        Path.Definition = true;
        return true;
      }
      if (!TRI.isCallPreserved(V.Offset, V.Size, Image.abiFormat())) {
        // A verified PVOP_*CALLEE slot also preserves the temporary
        // GPR holding the table pointer. AX is not such a carrier.
        if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs != 1 ||
            !Op.Inputs[0].isConst() || V.Offset == x86reg::RAX ||
            V.Offset > x86reg::R15 || V.Offset % 8)
          return false;
        auto Site = Calls.ParavirtSites.find(Op.Addr);
        if (Site == Calls.ParavirtSites.end() ||
            Site->second.Slot != Op.Inputs[0].Offset ||
            !Site->second.calleeSave())
          return false;
      }
    }
    if (Op.Opcode == NdOp::INTRINSIC) {
      // A static key observes patch state but changes only its explicit
      // predicate. Follow both edges; an implicit register write still
      // invalidates the incoming pointer proof.
      if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
          Op.Inputs[0].Offset >= static_cast<uint64_t>(Intrinsic::_Count))
        return false;
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
      // A resumed WARN restores GPRs. A locked bit/logic update writes
      // memory and flags, not a pointer register. We are following the
      // register value only; a LOAD is always observed at its original site.
      // The overlap check below also covers CF and explicit temporaries.
      // REP completion can write the indices, count and accumulator.
      // The other GPRs survive, even when a memset sits between loading
      // a callback and calling it. Never carry a memory value across REP.
      const bool AcrossRep =
          V.isReg() && V.Offset != RAX && V.Offset != RCX && V.Offset != RSI &&
          V.Offset != RDI && isX86RepStateIntrinsic(Id) &&
          x86RepShapeIsValid(Id, x86RepLowShape(Op, Image.Arch));
      // A contended spin loop may rejoin the dispatch path. PAUSE
      // changes neither the receiver nor the loaded method. Keep the
      // hint and visit every predecessor (including the retry edge).
      const bool SpinHint =
          Id == Intrinsic::Pause && Op.NumInputs == 1 && !Op.Output.Size;
      if (!AcrossRep && !SpinHint && Id != Intrinsic::X86LinuxWarn &&
          !intrinsicWritesOnlyItsOutput(Id) && !onlyChecksForAFault(Id)) {
        const auto Kind = x86SystemStateContract(Id).Kind;
        if ((Kind != X86SystemStateKind::LockedLogic &&
             Kind != X86SystemStateKind::LockedBit) ||
            !x86SystemStateShapeIsValid(Id,
                                        x86SystemStateLowShape(Op, Image.Arch)))
          return false;
      }
    }
    const auto &Out = Op.Output;
    if (!Out.Size || Out.Space != V.Space ||
        (Out.Offset <= V.Offset ? V.Offset - Out.Offset >= Out.Size
                                : Out.Offset - V.Offset >= V.Size))
      continue;
    Whole = false;
    if (Out != V || !Op.NumInputs)
      return false;
    if (Path.PointerTable != InvalidVA) {
      if (!extendsByte(B, End))
        return false;
      V = NdVar::cst(Path.PointerTable, 8);
      return true;
    }
    if (Address) {
      // LowIR extends i386 effective addresses, not the loaded pointer.
      if (Op.Opcode != NdOp::INT_ZEXT || Op.NumInputs != 1 ||
          Op.Inputs[0].Size != TRI.PointerSize)
        return false;
    } else if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
               Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
               Offsets.size() < limits::types::kBTFMaxDepth) {
      // A linked i386 absolute address has a single literal copy.
      // A RIP-relative address also adds the instruction displacement.
      const size_t Back = TRI.PointerSize == 4 ? 1 : 2;
      if (GlobalRoot && End >= Back && B.Ops[End - Back].Addr == Op.Addr &&
          B.Ops[End - Back].Opcode == NdOp::COPY &&
          B.Ops[End - Back].NumInputs == 1 &&
          B.Ops[End - Back].Inputs[0].isConst()) {
        // Stop at the global pointer slot, not its mutable contents.
        LoadedCallSlotProof Proof;
        Proof.WorkRemaining = &Work;
        auto Slot = loadedCallSlot(Func, B, End + 1, V, &Proof);
        if (!Slot)
          return false;
        V = NdVar::cst(*Slot, 8);
        return true;
      }
      if (Calls.Callbacks && End >= 4 && Work >= 4 &&
          reloadsReceiver(Image, *Calls.Callbacks,
                          llvm::ArrayRef(B.Ops).slice(End - 4, 5))) {
        End -= 4;
        Work -= 4;
        V = NdVar::reg(RDI, 8);
        continue;
      }
      if (GlobalRoot && Calls.Callbacks && Offsets.empty() &&
          reloadsLocalMethod(Image, B, End, V, Work))
        continue;
      if (Method && Offsets.size() == 1 && !Path.BeforeBase) {
        const auto From =
            memberAddress(llvm::ArrayRef(B.Ops).take_front(End + 1));
        if (From && From->Base == NdVar::reg(RSP, 8)) {
          const auto At = savedTable(Image, *Calls.Callbacks, Func, B, End,
                                     From->Offset, Work);
          if (!At)
            return false;
          Method->EntryStore = *At;
          Path.SavedTable = true;
          V = Func.Blocks.front().Ops[*At].Inputs[1];
          return true;
        }
      }
      if (GlobalRoot && Calls.Callbacks && TRI.PointerSize == 8 &&
          tracePointerTable(Image, B, End, Path, Work)) {
        if (V.isConst())
          return true;
        End -= 3;
        continue;
      }
      Offsets.push_back(0);
    } else if (Method && Op.Opcode == NdOp::INT_ADD && Offsets.size() == 1 &&
               !Offsets.front() && !Path.BeforeBase && Op.NumInputs == 2 &&
               Op.Inputs[1].isConst() && Op.Inputs[1].Size == 8 &&
               Op.Inputs[1].Offset >= static_cast<uint64_t>(INT32_MIN)) {
      Path.BeforeBase = static_cast<uint32_t>(0 - Op.Inputs[1].Offset);
    } else if (Op.Opcode == NdOp::INT_ADD && !Offsets.empty() &&
               (!Path.BeforeBase || Offsets.size() > 1) && !Offsets.back() &&
               Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
               (Op.Inputs[1].Offset <= UINT32_MAX ||
                (TRI.PointerSize == 4 && Op.Inputs[1].Size == 4 &&
                 Op.Inputs[1].Offset >= static_cast<uint64_t>(INT32_MIN))))
      // An i386 displacement may be sign extended in LowIR. Preserve
      // its full pointer-width bit pattern, not a truncated amd64 offset.
      Offsets.back() = static_cast<uint32_t>(Op.Inputs[1].Offset);
    else if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1)
      return false;
    V = Op.Inputs[0];
    if (GlobalRoot && Calls.Callbacks && V.isConst() && V.Size == 8 &&
        Op.Opcode == NdOp::COPY && Out.isReg() &&
        (Offsets.empty() ||
         (Image.isDataAddress(V.Offset) && !Image.isCodeAddress(V.Offset)))) {
      Path.Definition = true;
      return true;
    }
    Use = Op.Addr;
  }
  if (End || !V.isReg() || V.Size != TRI.PointerSize ||
      !B.ExceptionalPreds.empty())
    return false;
  if (Whole)
    (*Unchanged)[&B] |= family(V.Offset);
  return true;
}

// Linux _THIS_IP_ can materialize the address of the very next instruction.
// Keep the code-address root (including its relocation). For the receiver
// walk only, recognize a PC saved for __local_bh_enable_ip, not a second
// source of register values. A real label, another reference, another
// consumer of the slot or any exceptional predecessor defeats the proof.
bool observedFallthroughIP(const BinaryImage &Image, const LowFunc &Func,
                           const LowBlock &B, size_t &Work) {
  if (B.Preds.size() != 1 || !B.ExceptionalPreds.empty() || B.Ops.size() < 3 ||
      unsigned(B.Preds.front()) >= Func.Blocks.size() ||
      !Func.OrdinaryModuleAnalysisRoots.count(B.StartAddr) ||
      Image.findSymbolAt(B.StartAddr))
    return false;
  const auto &P = Func.Blocks[B.Preds.front()];
  if (P.EndAddr != B.StartAddr || P.Ops.empty() || P.Succs.size() != 1 ||
      P.Succs.front() != B.Id || B.EndAddr <= B.StartAddr)
    return false;
  for (const auto *Roots :
       {&Func.ModuleAnalysisRoots, &Func.OrdinaryModuleAnalysisRoots}) {
    const auto It = Roots->upper_bound(B.StartAddr);
    if (It != Roots->end() && *It < B.EndAddr)
      return false;
  }
  const auto &Capture = P.Ops.back();
  bool Proven = false;
  for (const auto &Ref : Func.RelocatedInstructionAddressOccurrences) {
    if (!Work)
      return false;
    --Work;
    if (Ref.TargetVA != B.StartAddr)
      continue;
    if (Proven ||
        Ref.Authority !=
            RelocatedInstructionAddressProofKind::X86PCRelativeCodeAddress ||
        !Ref.DefinesOutput || Ref.InstructionAddr != Capture.Addr ||
        Ref.OpSeq != Capture.Seq || Ref.OutputWitness != Capture.Output)
      return false;
    Proven = true;
  }
  const auto &Save = B.Ops[2];
  if (!Proven || !Capture.Output.isReg() || Capture.Output.Size != 8 ||
      Save.Addr != B.StartAddr || Save.Opcode != NdOp::STORE ||
      Save.NumInputs != 2 || Save.Inputs[1] != Capture.Output)
    return false;
  const auto At = memberAddress(llvm::ArrayRef(B.Ops).take_front(3));
  if (!At || At->Base != NdVar::reg(RSP, 8) || !At->Offset || At->Offset % 8)
    return false;
  bool Observed = false;
  for (const auto &Block : Func.Blocks) {
    const auto Ops = llvm::ArrayRef(Block.Ops);
    if (Ops.size() >= Work)
      return false;
    Work -= Ops.size() + 1;
    for (const auto &[I, Op] : llvm::enumerate(Ops)) {
      if (&Op == &Save || !opcodeSupportsMemoryAddressSpace(Op.Opcode))
        continue;
      const auto Other = memberAddress(Ops.take_front(I + 1));
      if (!Other || Other->Base != At->Base ||
          Other->Offset >= At->Offset + 8 ||
          Other->Offset + lowMemoryOperands(Op).AccessSize <= At->Offset)
        continue;
      if (Op.Opcode != NdOp::LOAD || Other->Offset != At->Offset ||
          Op.Output.Size != 8 || Ops.size() - I < 5)
        return false;
      const auto &Arg = Ops[I + 1], &Count = Ops[I + 2], &Extend = Ops[I + 3],
                 &Call = Ops[I + 4];
      if (Arg.Opcode != NdOp::COPY || Arg.Addr != Op.Addr ||
          Arg.Output != NdVar::reg(RDI, 8) || Arg.Inputs[0] != Op.Output ||
          Count.Opcode != NdOp::COPY || Count.Output != NdVar::reg(RSI, 4) ||
          !Count.Inputs[0].isConst() || Extend.Opcode != NdOp::INT_ZEXT ||
          Extend.Output != NdVar::reg(RSI, 8) ||
          Extend.Inputs[0] != Count.Output || Call.Opcode != NdOp::CALL ||
          Call.NumInputs != 1 || !Call.Inputs[0].isConst() ||
          helperName(Image, Call.Inputs[0].Offset) != "__local_bh_enable_ip")
        return false;
      Observed = true;
    }
  }
  return Observed;
}

bool visitCallbackRoots(const BinaryImage &Image, const X86LinuxCalls &Calls,
                        const LowFunc &Func, const LowBlock &Block,
                        size_t Index, const NdVar &Target, size_t &Work,
                        bool GlobalRoot,
                        llvm::function_ref<bool(const CallbackPath &)> Accept,
                        X86LinuxCalls::UnchangedGPRs *Unchanged = nullptr,
                        bool TypedMethods = false) {
  const CallRegisterBodyView Body(Func);
  if (!Work || !Body.Complete || Body.UnsafeIndirectBranches ||
      (Body.HasIndependentRoots && (!GlobalRoot || !Calls.Callbacks)) ||
      !Image.isCodeAddress(Func.Entry))
    return false;
  CallbackPath Current{Target, {}};
  using Carrier = std::pair<int, uint64_t>;
  llvm::SmallDenseMap<Carrier, CallbackPath, 4> Exits;
  llvm::SmallVector<Carrier, 8> Pending;
  bool Found = false;
  const LowBlock *B = &Block;
  for (;;) {
    // An address-taken continuation in a disjoint successor (e.g.
    // an IP observer) cannot reach this use. Check every actual path,
    // including cached blocks, before accepting an ordinary fallthrough.
    if (Body.HasIndependentRoots && hasIndependentEntry(Func, *B) &&
        (!TypedMethods || !observedFallthroughIP(Image, Func, *B, Work)))
      return false;
    TypedMethodTrace Method;
    if (!traceBlock(Image, Calls, Func, *B, Index, Current, Work, GlobalRoot,
                    Unchanged, TypedMethods ? &Method : nullptr))
      return false;
    if (Method.EntryStore) {
      B = &Func.Blocks.front();
      if (!traceBlock(Image, Calls, Func, *B, *Method.EntryStore, Current,
                      Work))
        return false;
    }
    if (Current.Value.isConst() || B->StartAddr == Func.Entry) {
      if (Current.PointerTable != InvalidVA && !Current.Value.isConst())
        return false;
      if (!Accept(Current))
        return false;
      Found = true;
    } else if (B->Preds.empty())
      return false;
    // Different arms can use different copies of one pointer at the
    // same predecessor. Prove each carrier back to the common entry
    // path. Reusing a carrier with conflicting offsets still fails.
    if (!Current.Value.isConst())
      for (int ID : B->Preds) {
        if (!Work || unsigned(ID) >= Func.Blocks.size() ||
            Func.Blocks[ID].Id != ID)
          return false;
        --Work;
        const Carrier Key{ID, Current.Value.Offset};
        auto [It, First] = Exits.try_emplace(Key, Current);
        if (First)
          Pending.push_back(Key);
        else if (It->second != Current)
          return false;
      }
    if (Pending.empty())
      return Found;
    const auto Pred = Pending.pop_back_val();
    Current = Exits.find(Pred)->second;
    B = &Func.Blocks[Pred.first];
    Index = B->Ops.size();
  }
}

std::optional<CallbackPath>
parameterPath(const BinaryImage &Image, const X86LinuxCalls &Calls,
              const LowFunc &Func, const LowBlock &Block, size_t Index,
              const NdVar &Target, size_t &Work, bool GlobalRoot = false) {
  std::optional<CallbackPath> Entry;
  const auto SameRoot = [&](const CallbackPath &Path) {
    if (!Entry)
      Entry = Path;
    return *Entry == Path;
  };
  if (!visitCallbackRoots(Image, Calls, Func, Block, Index, Target, Work,
                          GlobalRoot, SameRoot))
    return std::nullopt;
  return Entry;
}

// The nested loops in mm/pagewalk.c can spill walk->ops. Its entry
// and hole methods forward walk (parameter 3) as argument 4. Require
// one member load and prove the forwarded context on all paths. Resolve
// the member through the walker's BTF type, not through a stack offset.
std::optional<types::BTFIntegerCallback>
pageWalkMethod(const BinaryImage &Image, const X86LinuxCalls &Calls,
               X86LinuxCalls::CallbackIndex &Index, const LowFunc &Func,
               const LowBlock &Block, size_t End, const NdVar &Target,
               unsigned RegisterCount, size_t &Work,
               X86LinuxCalls::UnchangedGPRs &Unchanged) {
  if (Image.IsRelocatable || !Target.isReg() || Target.Size != 8 ||
      Index.lookup(Image, Func.Entry) != Func.Name ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Func)))
    return std::nullopt;
  const size_t Call = End;
  CallbackPath Member{Target, {}};
  const auto *B = &Block;
  while (Work && traceBlock(Image, Calls, Func, *B, End, Member, Work)) {
    if (!Member.Offsets.empty()) {
      if (Member.Offsets.size() != 1 || Member.Value.Offset == RSP)
        return std::nullopt;
      const auto Context = [](const CallbackPath &Path) {
        return Path.Value == NdVar::reg(RDX, 8) && Path.Offsets.empty();
      };
      if (!visitCallbackRoots(Image, Calls, Func, Block, Call,
                              NdVar::reg(RCX, 8), Work, false, Context,
                              &Unchanged))
        return std::nullopt;
      auto ABI =
          types::btfIntegerCallback(*Index.Types, Func.Name, 2,
                                    {0, Member.Offsets.front()}, RegisterCount);
      if (ABI && ABI->ResultBytes == 4 && ABI->Widths.size() == 4 &&
          ABI->Widths.back() == 8)
        return ABI;
      return std::nullopt;
    }
    if (B->StartAddr == Func.Entry || B->Preds.size() != 1 ||
        unsigned(B->Preds.front()) >= Func.Blocks.size() || !Work)
      return std::nullopt;
    --Work;
    B = &Func.Blocks[B->Preds.front()];
    End = B->Ops.size();
  }
  return std::nullopt;
}

// A compiler clone may have no BTF declaration. Require a second use
// of the exact same incoming pointer as a typed receiver, not a guess
// from the clone's spelling or from a common method displacement.
std::optional<types::BTFIntegerCallback>
forwardedCallback(const BinaryImage &Image, const X86LinuxCalls &Calls,
                  llvm::StringRef Name, const LowFunc &Func,
                  const LowBlock &Block, size_t End, const CallbackPath &Path,
                  unsigned RegisterCount, size_t &Work) {
  const auto Receiver = NdVar::reg(RDI, 8);
  if (Path.Offsets.empty() || Path.Value != Receiver)
    return std::nullopt;
  const auto Arg =
      parameterPath(Image, Calls, Func, Block, End, Receiver, Work);
  if (!Arg || Arg->Value != Receiver || !Arg->Offsets.empty())
    return std::nullopt;
  auto &Index = *Calls.Callbacks;
  llvm::StringRef Peer;
  for (const auto &B : Func.Blocks) {
    for (auto [I, Op] : llvm::enumerate(B.Ops)) {
      if (!Work)
        return std::nullopt;
      --Work;
      if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
          !Op.Inputs[0].isConst())
        continue;
      const auto Address = Op.Inputs[0].Offset;
      const auto Callee = Index.lookup(Image, Address);
      if (Callee.empty() || Callee == Peer || Callee == Name ||
          !types::btfHasRecordReceiver(*Index.Types, Callee, RegisterCount) ||
          helperName(Image, Address) != Callee)
        continue;
      const auto Other =
          parameterPath(Image, Calls, Func, B, I, Receiver, Work);
      if (!Other || *Other != *Arg)
        continue;
      if (!Peer.empty())
        return std::nullopt;
      Peer = Callee;
    }
  }
  if (Peer.empty())
    return std::nullopt;
  return types::btfForwardedCallback(*Index.Types, Name, Peer, Path.Offsets,
                                     RegisterCount);
}

// The named object supplies the root type, never a constant replacement
// for its contents. Older kernels lack BTF VARs: for a registered driver
// pointer use the registrar's typed argument, in its own subsystem only.
std::optional<types::BTFIntegerCallback>
driverCallback(const BinaryImage &Image,
               const types::BTFIntegerCallIndex &Types, llvm::StringRef Caller,
               const CallbackPath &Path, unsigned RegisterCount) {
  const auto *S = Image.findSymbolAt(Path.Value.Offset);
  if (!S || S->IsFunc || S->IsSection || S->IsBoundaryGuess ||
      S->Origin != NameOrigin::Stated || !Image.isDataAddress(S->Addr) ||
      Path.Offsets.empty())
    return std::nullopt;
  if (Path.Definition) {
    // MOV $class,reg; ...; call *member(reg) takes the address of
    // the table itself, not the contents of a mutable pointer slot.
    // Every reaching class must independently prove the same ABI.
    if (!S->Size || S->Size > UINT32_MAX || !Image.readVA(S->Addr, S->Size) ||
        Image.hasBytePatchIn(S->Addr, S->Size))
      return std::nullopt;
    const auto Record =
        llvm::StringSwitch<llvm::StringRef>(S->Name)
            .Cases({"fair_sched_class", "rt_sched_class", "dl_sched_class",
                    "idle_sched_class", "stop_sched_class"},
                   "sched_class")
            .Case("event_hist_trigger_named_ops", "event_trigger_ops")
            .Default({});
    if (Record.empty())
      return std::nullopt;
    return types::btfRecordCallback(Types, Record, S->Size, Path.Offsets,
                                    RegisterCount);
  }
  if (S->Name == "intel_private" && Caller.starts_with("intel_") &&
      S->Size <= UINT32_MAX) {
    // intel-gtt.c: the first member of the embedded private state
    // points to the driver. Require both the object size and every hop.
    llvm::SmallVector<uint32_t, 4> Offsets{0};
    Offsets.append(Path.Offsets);
    return types::btfRecordCallback(Types, "_intel_private", S->Size, Offsets,
                                    RegisterCount);
  }
  if (Path.PointerTable != InvalidVA && S->Name == "bpf_map_types") {
    if (Caller != "map_create" || Path.Offsets.size() != 1)
      return std::nullopt;
    return types::btfNamedCallback(Types, "bpf_map_ops", Path.Offsets,
                                   "map_alloc_check", RegisterCount);
  }
  if (Path.PointerTable != InvalidVA)
    return types::btfIntegerCallback(
        Types,
        S->Name == "inet_offloads" ? "inet_add_offload" : "inet6_add_offload",
        0, Path.Offsets, RegisterCount);
  if (S->Size != Image.getPointerSize())
    return std::nullopt;
  if (S->Name == "cpufreq_driver" && Caller.starts_with("cpufreq_"))
    return types::btfIntegerCallback(Types, "cpufreq_register_driver", 0,
                                     Path.Offsets, RegisterCount);
  if (S->Name == "controller" && Caller.starts_with("cpci_hp_"))
    return types::btfIntegerCallback(Types, "cpci_hp_register_controller", 0,
                                     Path.Offsets, RegisterCount);
  return std::nullopt;
}

std::optional<X86LinuxCall>
callbackABI(const std::optional<types::BTFIntegerCallback> &Signature,
            llvm::ArrayRef<uint64_t> Registers) {
  if (!Signature)
    return std::nullopt;
  X86LinuxCall Call;
  // Fixed scalar-only SysV callbacks can extend beyond the register
  // bank. The return PC occupies the first word at callee entry.
  auto &Args = Call.Arguments.Parameters;
  Args.reserve(Signature->Widths.size());
  int64_t Offset = 8;
  for (auto [I, Width] : llvm::enumerate(Signature->Widths)) {
    if (I < Registers.size())
      Args.push_back(
          {SourceABICarrierKind::IntegerRegister, Registers[I], 0, Width});
    else {
      Args.push_back({SourceABICarrierKind::Stack, 0, Offset, Width});
      Offset += 8;
    }
  }
  if (Signature->ResultBytes) {
    Call.Result = x86reg::RAX;
    Call.ResultBytes = Signature->ResultBytes;
  }
  return Call;
}
} // namespace

std::optional<X86LinuxCall>
X86LinuxCalls::efiRuntimeCall(const BinaryImage &Image, const LowFunc &Func,
                              const LowBlock &Block, size_t Index,
                              size_t &Work) const {
  const bool Mixed = Block.Ops[Index].Inputs[0].Offset == EfiThunk;
  const auto Bind = [Mixed](unsigned Words) {
    // efi_stub_64.S reshuffles the SysV arguments to the firmware ABI.
    // Its unconditional shadow-space copies do not extend a short service.
    X86LinuxCall Call;
    constexpr uint64_t Inputs[] = {RDI, RSI, RDX, RCX, R8, R9};
    const uint16_t Width = Mixed ? 4 : 8;
    for (auto Reg : llvm::ArrayRef(Inputs).take_front(1 + Words))
      Call.Arguments.Parameters.push_back(
          {SourceABICarrierKind::IntegerRegister, Reg, 0, Width});
    if (Mixed) {
      // efi64_thunk appends one pointer to the caller's padding array.
      // The three unconditional stack reads in efi_thunk_64.S are not
      // three additional arguments. The pad itself is a native pointer.
      if (1 + Words < std::size(Inputs))
        Call.Arguments.Parameters.push_back(
            {SourceABICarrierKind::IntegerRegister, Inputs[1 + Words], 0, 8});
      else
        Call.Arguments.Parameters.push_back(
            {SourceABICarrierKind::Stack, 0, 8, 8});
    }
    Call.Result = RAX;
    Call.ResultBytes = 8;
    return Call;
  };
  // drivers/acpi/prmt.c calls a PRM handler, not an entry in efi.runtime.
  // Its arguments are the parameter buffer and context. Require both
  // pointer loads from the same handler and the stack context setup.
  if (!Mixed && Func.Name == "acpi_platformrt_space_handler" &&
      helperName(Image, Func.Entry) == Func.Name) {
    auto Ops = llvm::ArrayRef(Block.Ops).take_front(Index);
    const auto SP = NdVar::reg(RSP, 8);
    std::optional<MemberAddress> Handler, Buffer;
    bool Context = false;
    while (!Ops.empty() && Work) {
      --Work;
      const auto &Op = Ops.back();
      Ops = Ops.drop_back();
      if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 || !Op.Output.isReg() ||
          Op.Output.Size != 8)
        return std::nullopt;
      if (Op.Output == NdVar::reg(RDX, 8) && !Context && Op.Inputs[0] == SP)
        Context = true;
      else if (Op.Output == NdVar::reg(RDI, 8) ||
               Op.Output == NdVar::reg(RSI, 8)) {
        auto &Field = Op.Output.Offset == RDI ? Handler : Buffer;
        if (Field || Ops.size() < 3 || Work < 3 ||
            Ops.back().Opcode != NdOp::LOAD || Ops.back().Addr != Op.Addr ||
            Ops.back().Output != Op.Inputs[0])
          return std::nullopt;
        Field = memberAddress(Ops);
        if (!Field || !Field->Offset ||
            !getTargetRegInfo(Image.Arch)
                 .isCallPreserved(Field->Base.Offset, 8, Image.abiFormat()))
          return std::nullopt;
        Ops = Ops.drop_back(3);
        Work -= 3;
      } else if (Op.Inputs[0] != NdVar::reg(RAX, 8) ||
                 !getTargetRegInfo(Image.Arch)
                      .isCallPreserved(Op.Output.Offset, 8,
                                       Image.abiFormat()) ||
                 (Handler && Handler->Base == Op.Output) ||
                 (Buffer && Buffer->Base == Op.Output))
        return std::nullopt;
      if (Handler && Buffer && Context) {
        if (Handler->Base == Buffer->Base && Handler->Offset == 16 &&
            Buffer->Offset == 32)
          return Bind(2);
        return std::nullopt;
      }
    }
    return std::nullopt;
  }
  CallbackPath Service{NdVar::reg(RDI, 8), {}};
  if (Mixed) {
    // The table base is a native pointer, but mixed_mode.func is u32.
    // Peel just that final field load. A partial register write, a call
    // or an implicit clobber cannot establish the service selector.
    while (Index && Work) {
      --Work;
      const auto &Op = Block.Ops[--Index];
      if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::CALL ||
          Op.Opcode == NdOp::INDIR_CALL)
        return std::nullopt;
      if (!Op.Output.isReg() || Op.Output.Offset < RDI ||
          Op.Output.Offset >= RDI + 8)
        continue;
      if (Index < 4 || Work < 4 || Op.Opcode != NdOp::INT_ZEXT ||
          Op.Output != Service.Value || Op.NumInputs != 1 ||
          Op.Inputs[0] != NdVar::reg(RDI, 4))
        return std::nullopt;
      const auto &Copy = Block.Ops[Index - 1];
      const auto &Load = Block.Ops[Index - 2];
      if (Copy.Addr != Op.Addr || Copy.Opcode != NdOp::COPY ||
          Copy.Output != Op.Inputs[0] || Copy.NumInputs != 1 ||
          Load.Addr != Op.Addr || Load.Opcode != NdOp::LOAD ||
          Load.Output != Copy.Inputs[0] || Load.Output.Size != 4)
        return std::nullopt;
      const auto Field =
          memberAddress(llvm::ArrayRef(Block.Ops).take_front(Index - 1));
      if (!Field || !Field->Offset)
        return std::nullopt;
      Service = {Field->Base, {Field->Offset}};
      Index -= 4;
      Work -= 4;
      break;
    }
    if (Service.Offsets.empty())
      return std::nullopt;
  }
  if (!traceBlock(Image, *this, Func, Block, Index, Service, Work,
                  /*GlobalRoot=*/true) ||
      !Service.Value.isConst() || Service.Offsets.size() != 1)
    return std::nullopt;
  const auto *Root = Image.findSymbolAt(Service.Value.Offset);
  if (!Root || Root->IsFunc || Root->IsSection || Root->IsBoundaryGuess ||
      Root->Origin != NameOrigin::Stated || Root->Name != "efi" ||
      Root->Size < 8 || !Image.isDataAddress(Root->Addr))
    return std::nullopt;
  // include/linux/efi.h: efi.runtime is the first pointer. The native
  // runtime services table has a 24-byte EFI_TABLE_HEADER followed by
  // pointers in ABI order. convert_pointer is untyped in Linux.
  constexpr unsigned Header = 24;
  constexpr uint8_t Payload[] = {2, 1, 3, 2, 4, 0, 5, 3, 5, 1, 4, 3, 4, 4};
  const unsigned Offset = Service.Offsets.front();
  const unsigned Stride = Mixed ? 4 : 8;
  if (Offset < Header || Offset % Stride)
    return std::nullopt;
  const unsigned Slot = (Offset - Header) / Stride;
  // Only services with a word-for-word mixed-mode wrapper in efi_64.c.
  // Do not infer the packing of other firmware calls from the native ABI.
  if (Mixed && Slot != 4 && Slot != 6 && Slot != 7 && Slot != 8 && Slot != 10 &&
      Slot != 13)
    return std::nullopt;
  if (Slot >= std::size(Payload) || !Payload[Slot])
    return std::nullopt;
  return Bind(Payload[Slot]);
}

// asm/mshyperv.h: the GPA and fast16 wrappers end with MOV to R8
// followed by CALL_NOSPEC. The fast8 wrapper has no third input. Do
// not infer this layout merely from an indirect call using R8.
std::optional<X86LinuxCall>
X86LinuxCalls::hyperVPageCall(const BinaryImage &Image, const LowFunc &Func,
                              const LowBlock &Block, size_t Index,
                              const NdVar &Target, std::optional<va_t> Slot,
                              size_t &Work) const {
  if (!HyperVPage || !Index || !Target.isReg() || Target.Offset == R8 ||
      Image.functionHasBytePatch(Func.Entry))
    return std::nullopt;
  const auto &Move = Block.Ops[Index - 1];
  if (Move.Opcode != NdOp::COPY || Move.Output != NdVar::reg(R8, 8) ||
      Move.NumInputs != 1 || !Move.Inputs[0].isReg() ||
      Move.Inputs[0].Size != 8)
    return std::nullopt;
  // A null check can separate the original load and the transfer.
  // Keep the loaded pointer as the target, not its initial contents.
  if (!Slot) {
    const auto Path = parameterPath(Image, *this, Func, Block, Index, Target,
                                    Work, /*GlobalRoot=*/true);
    if (Path && Path->Value.isConst() && Path->Offsets.empty())
      Slot = Path->Value.Offset;
  }
  if (Slot != HyperVPage)
    return std::nullopt;
  X86LinuxCall Call;
  Call.Result = RAX;
  Call.ResultBytes = 8;
  // The wrapper clobbers AX, CX, DX and R8-R11, not DI or SI.
  Call.Preserved = family(RDI) | family(RSI);
  for (const auto Reg : {RCX, RDX, R8})
    Call.Arguments.Parameters.push_back(
        {SourceABICarrierKind::IntegerRegister, Reg, 0, 8});
  return Call;
}

std::optional<X86LinuxCall>
X86LinuxCalls::slotCallback(const BinaryImage &Image, va_t Slot) const {
  if (Fib6FlushSlot != InvalidVA && Slot == Fib6FlushSlot)
    return registers({RAX}, std::nullopt, Volatile);
  if (!Callbacks || Slot % 8)
    return std::nullopt;
  std::call_once(Callbacks->Once, [&] { Callbacks->initialize(Image); });
  const CallbackIndex::Table *Match = nullptr;
  for (const auto &Table : Callbacks->Tables) {
    const auto *S = Table.Object;
    if (!S || Slot < S->Addr || Slot - S->Addr >= S->Size)
      continue;
    if (Match)
      return std::nullopt;
    Match = &Table;
  }
  if (!Match)
    return std::nullopt;
  const auto &S = *Match->Object;
  const auto Layout =
      getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.abiFormat());
  return callbackABI(types::btfRecordCallback(*Callbacks->Types, Match->Record,
                                              S.Size, Slot - S.Addr,
                                              Layout.Registers.size()),
                     Layout.Registers);
}

std::optional<X86LinuxCall>
X86LinuxCalls::paravirtWrapper(const BinaryImage &Image, va_t Entry) const {
  const auto It = ParavirtWrappers.find(Entry);
  if (It == ParavirtWrappers.end())
    return std::nullopt;
  auto ABI = slotCallback(Image, It->second);
  if (!ABI)
    return std::nullopt;
  // A constprop clone may not have kept the original ABI. Require an
  // exact forwarding body and agreement between the definition and
  // the mutable slot. Local copies of a header helper can share a name.
  auto Name = helperName(Image, Entry);
  auto [Parent, Suffix] = Name.rsplit(".constprop.");
  if (!Suffix.empty() &&
      Suffix.find_first_not_of("0123456789") == llvm::StringRef::npos)
    Name = Parent;
  const auto Decl =
      types::btfDefinitionCallback(*Callbacks->Types, Name, {},
                                   getTargetRegInfo(Image.Arch)
                                       .integerArgumentLayout(Image.abiFormat())
                                       .Registers.size());
  const auto &Args = ABI->Arguments.Parameters;
  if (!Decl || Decl->Widths.size() != Args.size() || Args.empty() ||
      Decl->ResultBytes != (ABI->Result ? ABI->ResultBytes : 0) ||
      (*Image.readVA(Entry, 1) == 0x89 && Args.front().Bytes != 4))
    return std::nullopt;
  for (auto [Width, Arg] : llvm::zip(Decl->Widths, Args))
    if (Arg.Kind != SourceABICarrierKind::IntegerRegister || Arg.Bytes != Width)
      return std::nullopt;
  ABI->BindDefinition = true;
  return ABI;
}

// net/socket.c: get_timestamp forwards the device returned by the NAPI
// lookup to dev->netdev_ops->ndo_get_tstamp(dev, hwtstamps, cycles).
// The method can be spilled across its null test. Prove both loads and
// the private slot without assuming offsets in either kernel structure.
static bool i386TimestampMethod(const BinaryImage &Image,
                                const X86LinuxCalls &Calls, const LowFunc &Func,
                                const LowBlock &Block, size_t Index,
                                const NdVar &Target, size_t &Work) {
  auto Predecessor = [&](const LowBlock &B) -> const LowBlock * {
    if (B.Preds.size() != 1 || !B.ExceptionalPreds.empty() ||
        B.StartAddr == Func.Entry ||
        unsigned(B.Preds.front()) >= Func.Blocks.size())
      return nullptr;
    return &Func.Blocks[B.Preds.front()];
  };
  const auto *Guard = Predecessor(Block);
  const auto *Lookup = Guard ? Predecessor(*Guard) : nullptr;
  if (!Lookup || Guard->Succs.size() != 2 || Lookup->Succs.size() != 2 ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Func)))
    return false;
  CallbackPath Reload{Target, {}};
  if (!traceBlock(Image, Calls, Func, Block, Index, Reload, Work) ||
      Reload.Value != NdVar::reg(RBP, 4) || Reload.Offsets.size() != 1 ||
      Reload.Offsets.front() <= INT32_MAX || Reload.Offsets.front() % 4)
    return false;
  // The receiver must still be in EAX. Calls or intervening writes
  // cannot be crossed when proving the spill. Check the actual last
  // writes of the timestamp pointer and the one-bit cycles selector.
  bool Pointer = false, Cycles = false, Stored = false;
  for (const auto *B : {&Block, Guard, Lookup}) {
    size_t I = B == &Block ? Index : B->Ops.size();
    while (I && Work) {
      --Work;
      const auto &Op = B->Ops[--I];
      if (Op.Opcode == NdOp::CALL)
        return B == Lookup && Stored && Pointer && Cycles &&
               Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
               helperName(Image, Op.Inputs[0].Offset) == "dev_get_by_napi_id";
      if (Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC)
        return false;
      if (Op.Opcode == NdOp::STORE && !Stored) {
        if (B != Guard || Op.NumInputs != 2 || Op.Inputs[1].Size != 4 ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        CallbackPath Slot{Op.Inputs[0], {0}}, Method{Op.Inputs[1], {}};
        if (!traceBlock(Image, Calls, Func, *B, I, Slot, Work) ||
            Slot != Reload ||
            !traceBlock(Image, Calls, Func, *B, I, Method, Work) ||
            Method.Value != NdVar::reg(RAX, 4) || Method.Offsets.size() != 2)
          return false;
        Stored = true;
      }
      const auto &Out = Op.Output;
      if (!Out.isReg())
        continue;
      const auto Reg = Out.Offset / 8 * 8;
      if (Reg == RAX || Reg == RBP)
        return false;
      if (B != &Block)
        continue;
      if (!Cycles && Reg == RCX) {
        if (Out != NdVar::reg(RCX, 4) || Op.Opcode != NdOp::INT_RIGHT ||
            Op.NumInputs != 2 || !Op.Inputs[1].isConst() ||
            Op.Inputs[1].Offset != 31)
          return false;
        Cycles = true;
      }
      if (!Pointer && Reg == RDX) {
        if (Out != NdVar::reg(RDX, 4) || Op.Opcode != NdOp::COPY ||
            Op.NumInputs != 1 || !Op.Inputs[0].isTemp() || !I ||
            B->Ops[I - 1].Addr != Op.Addr ||
            B->Ops[I - 1].Output != Op.Inputs[0] ||
            B->Ops[I - 1].Opcode != NdOp::SUBBYTES)
          return false;
        Pointer = true;
      }
    }
  }
  return false;
}

static std::optional<X86LinuxCall>
i386SchedulerCallback(const BinaryImage &Image, const X86LinuxCalls &Calls,
                      const LowFunc &Func, const LowBlock &Block, size_t Index,
                      const NdVar &Target, size_t &Work) {
  // balance_callback::func is not a scheduling-class method.
  // The list node has two words: next is captured then cleared,
  // and func receives only the runqueue in EAX.
  if (Target == NdVar::reg(RDX, 4) && Index >= 2) {
    const auto &Runqueue = Block.Ops[Index - 1];
    const auto &Clear = Block.Ops[Index - 2];
    if (Runqueue.Opcode != NdOp::COPY || Runqueue.NumInputs != 1 ||
        Runqueue.Output != NdVar::reg(RAX, 4) || !Runqueue.Inputs[0].isReg() ||
        Runqueue.Inputs[0] == Target || Clear.Opcode != NdOp::STORE ||
        Clear.NumInputs != 2 ||
        Clear.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Clear.Inputs[1] != NdVar::cst(0, 4))
      return std::nullopt;
    CallbackPath Method{Target, {}}, Node{Clear.Inputs[0], {}};
    if (!traceBlock(Image, Calls, Func, Block, Index - 2, Method, Work) ||
        Method.Offsets.size() != 1 || Method.Offsets.front() != 4 ||
        !traceBlock(Image, Calls, Func, Block, Index - 2, Node, Work) ||
        !Node.Offsets.empty() || Node.Value != Method.Value)
      return std::nullopt;
    CallbackPath Next{Node.Value, {}};
    if (traceBlock(Image, Calls, Func, Block, Index - 2, Next, Work) &&
        Next.Value == Node.Value && Next.Offsets.size() == 1 &&
        !Next.Offsets.front())
      return registers({RAX}, std::nullopt, Volatile);
    return std::nullopt;
  }
  // The class callbacks take the runqueue and task even when
  // switched_from was loaded before a null check. The flags in
  // ECX can remain live across a spill.
  if (Target.Offset == RDX || Calls.SchedulerMethods.empty())
    return std::nullopt;
  uint32_t Prepared = 0;
  for (size_t I = Index;
       I && Work && Prepared != (family(RAX) | family(RDX));) {
    --Work;
    const auto &Op = Block.Ops[--I];
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Opcode == NdOp::INTRINSIC)
      return std::nullopt;
    if (!Op.Output.isReg() || Op.Output.Offset >= RDX + 4)
      continue;
    const auto Reg = Op.Output.Offset / 8 * 8;
    if ((Reg != RAX && Reg != RDX) || (Prepared & family(Reg)))
      continue;
    if (Op.Output != NdVar::reg(Reg, 4) || Op.Opcode != NdOp::COPY ||
        Op.NumInputs != 1 || Op.Inputs[0].isConst())
      return std::nullopt;
    Prepared |= family(Reg);
  }
  if (Prepared != (family(RAX) | family(RDX)))
    return std::nullopt;
  CallbackPath Member{Target, {}};
  const auto *B = &Block;
  while (Work && traceBlock(Image, Calls, Func, *B, Index, Member, Work)) {
    if (!Member.Offsets.empty()) {
      if (Member.Offsets.size() == 1 &&
          (Member.Value.Offset == RSP || Member.Value.Offset == RBP))
        break;
      const auto Count = Calls.SchedulerMethods.lookup(Member.Offsets.front());
      if (Count == 2)
        return registers({RAX, RDX}, std::nullopt, Volatile);
      if (Count == 3 && Target.Offset != RCX)
        return registers({RAX, RDX, RCX}, std::nullopt, Volatile);
      break;
    }
    if (!Work || B->Preds.size() != 1 || B->StartAddr == Func.Entry ||
        unsigned(B->Preds.front()) >= Func.Blocks.size())
      break;
    --Work;
    B = &Func.Blocks[B->Preds.front()];
    Index = B->Ops.size();
  }
  return std::nullopt;
}

// Fixed callbacks in linked regparm kernels can have a live prefix word
// from a predecessor (the level of a namespace walk or the port of a
// connection). A scan of the pushes alone sees only the cdecl-looking
// tail, and may even include a spill directly above it. These interfaces
// supply the contract; verify a non-argument dispatch register, setup of
// the prefix and the whole pushed tail before binding it in LowToMed.
static std::optional<X86LinuxCall>
i386StackCallback(const BinaryImage &Image, const LowFunc &Func,
                  const LowBlock &Block, size_t Index, const NdVar &Target,
                  size_t &Work) {
  enum class Kind { None, Walk, Connect, Nvmem, Header, Trigger, Console };
  const auto Contract = llvm::StringSwitch<Kind>(Func.Name)
                            .Case("acpi_ns_walk_namespace", Kind::Walk)
                            .Case("__inet_hash_connect", Kind::Connect)
                            .Cases({"nvmem_access_with_keepouts",
                                    "__nvmem_reg_read", "__nvmem_reg_write"},
                                   Kind::Nvmem)
                            .Case("neigh_connected_output", Kind::Header)
                            .Case("event_triggers_post_call", Kind::Trigger)
                            .Case("do_update_region", Kind::Console)
                            .Default(Kind::None);
  if (Contract == Kind::None || !Target.isReg() || Target.Size != 4 ||
      (Target.Offset != RBX && Target.Offset != RSI && Target.Offset != RDI) ||
      Image.IsRelocatable || helperName(Image, Func.Entry) != Func.Name)
    return std::nullopt;
  const auto SP = NdVar::reg(RSP, 4);
  const unsigned MaxWords = Contract == Kind::Header    ? 3
                            : Contract == Kind::Console ? 2
                                                        : 1;
  unsigned Pushed = 0;
  uint32_t Prepared = 0;
  while (Index && Work) {
    --Work;
    const auto &Op = Block.Ops[--Index];
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Opcode == NdOp::INTRINSIC || Op.Output == SP)
      break;
    if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 && Op.Inputs[0] == SP) {
      if (!Index || !Work || Op.Inputs[1].Size != 4 || Pushed == MaxWords)
        return std::nullopt;
      --Work;
      const auto &Sub = Block.Ops[--Index];
      if (Sub.Opcode != NdOp::INT_SUB || Sub.Addr != Op.Addr ||
          Sub.NumInputs != 2 || Sub.Output != SP || Sub.Inputs[0] != SP ||
          !Sub.Inputs[1].isConst() || Sub.Inputs[1].Offset != 4 ||
          (Contract == Kind::Trigger &&
           (!Op.Inputs[1].isConst() || Op.Inputs[1].Offset)))
        return std::nullopt;
      ++Pushed;
    }
    if (Op.Opcode == NdOp::COPY && Op.Output.isReg() && Op.Output.Size == 4 &&
        (Op.Output.Offset == RAX || Op.Output.Offset == RDX ||
         Op.Output.Offset == RCX)) {
      if (Contract == Kind::Trigger && !(Prepared & family(Op.Output.Offset)) &&
          Op.Output.Offset != RAX &&
          (!Op.Inputs[0].isConst() || Op.Inputs[0].Offset))
        return std::nullopt;
      Prepared |= family(Op.Output.Offset);
    }
  }
  // drivers/tty/vt/vt.c: con_getxy returns the new start and pushes
  // the last coordinate pointer. con_putcs passes two coordinates on
  // the stack, keeps the string in EDX and has no result. A spill at
  // the bottom of the fixed frame is not another push.
  const bool PutChars = Contract == Kind::Console && Pushed == 2;
  const unsigned Words = Contract == Kind::Console && !PutChars ? 1 : MaxWords;
  // The ACPI level and header device may already be live in EDX;
  // check_established can inherit the port in ECX. Only the trigger
  // takes a live EAX and requires two explicitly cleared registers.
  uint32_t Required = family(RAX) | family(RDX) | family(RCX);
  if (Contract == Kind::Walk || Contract == Kind::Header || PutChars)
    Required &= ~family(RDX);
  else if (Contract == Kind::Connect)
    Required &= ~family(RCX);
  else if (Contract == Kind::Trigger)
    Required &= ~family(RAX);
  if ((!Work && Index) || Pushed != Words || (Prepared & Required) != Required)
    return std::nullopt;
  if (Contract == Kind::Header)
    return sixRegparmWords();
  auto ABI = fourRegparmWords();
  if (PutChars) {
    ABI.Arguments.Parameters.push_back({SourceABICarrierKind::Stack, 0, 8, 4});
    ABI.Result.reset();
  }
  if (Contract == Kind::Trigger) {
    if (Prepared & family(RAX))
      return std::nullopt;
    ABI.Result.reset();
  }
  return ABI;
}

// lib/decompress_* passes error(char *) as the first stack argument.
// Its address is often spilled in the prologue and reloaded after the
// input loop. Only bind the callback type: keep the load and the actual
// message operand. A different stack word may be fill or flush.
static bool reloadsErrorCallback(const LowFunc &F, const LowBlock &B,
                                 size_t Index, const NdVar &Target,
                                 size_t &Work) {
  if (!lowBlocksShowEveryEntry(CallRegisterBodyView(F)) || Index < 4 ||
      !Target.isReg() || Target.Size != 8 || Target.Offset == RDI)
    return false;
  auto Ops = llvm::ArrayRef(B.Ops).take_front(Index);
  // Scheduling may place the message on either side of the reload,
  // with an unrelated status update in between. Follow the last write
  // to each carrier, stopping at calls or any partial overwrite.
  bool Message = false;
  std::optional<MemberAddress> Slot;
  while (!Ops.empty() && (!Message || !Slot)) {
    if (!Work)
      return false;
    --Work;
    const auto &Op = Ops.back();
    Ops = Ops.drop_back();
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      return false;
    if (!Op.Output.isReg())
      continue;
    if (!Message && Op.Output.Offset / 8 == RDI / 8) {
      if (Op.Opcode != NdOp::COPY || Op.Output != NdVar::reg(RDI, 8) ||
          !Op.Inputs[0].isConst())
        return false;
      Message = true;
    }
    if (!Slot && Op.Output.Offset / 8 == Target.Offset / 8) {
      if (Op.Opcode != NdOp::COPY || Op.Output != Target || Ops.empty())
        return false;
      const auto &Read = Ops.back();
      if (Read.Opcode != NdOp::LOAD || Read.Output.Size != 8 ||
          Op.Inputs[0] != Read.Output || Op.Addr != Read.Addr)
        return false;
      Slot = memberAddress(Ops);
      if (!Slot)
        return false;
    }
  }
  const auto SP = NdVar::reg(RSP, 8);
  if (!Message || !Slot || Slot->Base != SP || Slot->Offset % 8 ||
      !Slot->Offset)
    return false;
  const auto &Entry = F.Blocks.front();
  if (!Entry.Preds.empty() || Entry.StartAddr != F.Entry)
    return false;

  // Prove the source at the store, counting pushes as well as SUB.
  uint64_t Depth = 0;
  std::optional<NdVar> Incoming;
  std::optional<size_t> Spill;
  const auto Prefix = llvm::ArrayRef(Entry.Ops);
  for (size_t I = 0; I < Prefix.size(); ++I) {
    const auto &Op = Prefix[I];
    if (!Work)
      return false;
    --Work;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      return false;
    if (Op.Output == SP) {
      if (Incoming || Op.Opcode != NdOp::INT_SUB || Op.Inputs[0] != SP ||
          !Op.Inputs[1].isConst() || Op.Inputs[1].Offset > INT32_MAX)
        return false;
      Depth += Op.Inputs[1].Offset;
    } else if (Op.Opcode == NdOp::LOAD && Op.Output.Size == 8 &&
               I + 1 < Prefix.size()) {
      const auto At = memberAddress(Prefix.take_front(I + 1));
      const auto &Next = Prefix[I + 1];
      if (At && At->Base == SP && At->Offset == Depth + 8 &&
          Next.Addr == Op.Addr && Next.Opcode == NdOp::COPY &&
          Next.Inputs[0] == Op.Output && Next.Output.isReg() &&
          Next.Output.Size == 8) {
        if (Incoming || !Work || Next.Output == SP)
          return false;
        Incoming = Next.Output;
        ++I; // Consume exactly this load's register copy.
        --Work;
        continue;
      }
    }
    if (Incoming && Op.Output.isReg() &&
        Op.Output.Offset / 8 == Incoming->Offset / 8)
      return false;
    if (Incoming && Op.Opcode == NdOp::STORE && Op.Inputs[1] == *Incoming) {
      const auto At = memberAddress(Prefix.take_front(I + 1));
      if (At && At->Base == SP && At->Offset == Slot->Offset &&
          Slot->Offset + 8 <= Depth) {
        Spill = I;
        break;
      }
    }
  }
  if (!Spill)
    return false;
  // No frame change or overlapping store may reach this reload. Inspect
  // predecessors, not unrelated cleanup paths which pop the frame.
  llvm::SmallVector<const LowBlock *, 8> Pending{&B};
  llvm::SmallDenseSet<int, 8> Seen;
  bool Reached = false;
  size_t End = Index;
  while (!Pending.empty()) {
    auto *Block = Pending.pop_back_val();
    if (!Block->ExceptionalPreds.empty() || hasIndependentEntry(F, *Block))
      return false;
    const auto Before = llvm::ArrayRef(Block->Ops).take_front(End);
    for (size_t I = Before.size(); I;) {
      if (!Work)
        return false;
      --Work;
      const auto &Op = Before[--I];
      if (Block == &Entry && I == *Spill) {
        Reached = true;
        break;
      }
      if (Op.Output.isReg() && Op.Output.Offset / 8 == RSP / 8)
        return false;
      if (Op.Opcode != NdOp::STORE)
        continue;
      auto At = memberAddress(Before.take_front(I + 1));
      if (Op.Inputs[0] == SP)
        At = MemberAddress{SP, 0};
      if (At && At->Base == SP && At->Offset < Slot->Offset + 8 &&
          At->Offset + Op.Inputs[1].Size > Slot->Offset)
        return false;
    }
    if (Block != &Entry && Block->Preds.empty())
      return false;
    for (int Pred : Block->Preds) {
      if (!Work || unsigned(Pred) >= F.Blocks.size())
        return false;
      --Work;
      if (Seen.insert(Pred).second)
        Pending.push_back(&F.Blocks[Pred]);
    }
    if (!Pending.empty())
      End = Pending.back()->Ops.size();
  }
  return Reached;
}

std::optional<X86LinuxCall> X86LinuxCalls::callback(
    const BinaryImage &Image, const LowFunc &Func, const LowBlock &Block,
    size_t Index, const NdVar &Target, size_t &Work, UnchangedGPRs &Unchanged,
    llvm::function_ref<bool(va_t)> MayBindSlot) const {
  if (rawPciAccess(Func.Name)) {
    const auto It = Direct.find(Func.Entry);
    if (It == Direct.end() || helperName(Image, Func.Entry) != Func.Name ||
        Image.IsRelocatable)
      return std::nullopt;
    // A single indirect transfer can join the standard and extended
    // tables. Prove the selected member on every incoming path; neither
    // the wrapper name nor one recognized predecessor is sufficient.
    const auto Word = Image.getPointerSize();
    const auto Member = Func.Name == "raw_pci_read" ? 0u : Word;
    const auto Matches = [&](const CallbackPath &Path) {
      if (!Path.Value.isConst() || Path.Definition ||
          Path.Offsets.size() != 1 || Path.Offsets.front() != Member)
        return false;
      const auto *S = Image.findSymbolAt(Path.Value.Offset);
      return S && !S->IsFunc && !S->IsSection && !S->IsBoundaryGuess &&
             S->Origin == NameOrigin::Stated && S->Size == Word &&
             (S->Name == "raw_pci_ops" || S->Name == "raw_pci_ext_ops") &&
             Image.isDataAddress(S->Addr);
    };
    if (visitCallbackRoots(Image, *this, Func, Block, Index, Target, Work,
                           /*GlobalRoot=*/true, Matches))
      return It->second;
    return std::nullopt;
  }
  if (Image.Arch == Arch::X86) {
    // Follow the two mutable loads, not the contents of the table.
    // Restrict the scan to the current block and a possible dispatch
    // carrier; EAX supplies the register number, not the target.
    if (!ApicMethods.empty() && Target.isReg() && Target.Offset != RAX) {
      CallbackPath Path{Target, {}};
      if (traceBlock(Image, *this, Func, Block, Index, Path, Work, true) &&
          Path.Value.isConst() && Path.Value.Offset == ApicPointer &&
          Path.Offsets.size() == 1) {
        const auto It = ApicMethods.find(Path.Offsets.front());
        if (It != ApicMethods.end() &&
            (It->second.Result || Target.Offset != RDX))
          return It->second;
      }
    }
    if (auto ABI = i386StackCallback(Image, Func, Block, Index, Target, Work))
      return ABI;
    // A null check commonly splits the global load and its retpoline.
    // Require every reaching value of the target register to be the
    // slot load, not a dereference through the pointed-to object.
    if (Fib6FlushSlot != InvalidVA && Target.isReg() && Target.Offset != RAX &&
        Target.Size == 4 && !Image.functionHasBytePatch(Func.Entry) &&
        (!MayBindSlot || MayBindSlot(Fib6FlushSlot))) {
      const auto IsFlush = [&](const CallbackPath &Path) {
        return !Path.Definition && Path.Offsets.empty() &&
               Path.Value.isConst() && Path.Value.Offset == Fib6FlushSlot;
      };
      if (visitCallbackRoots(Image, *this, Func, Block, Index, Target, Work,
                             /*GlobalRoot=*/true, IsFlush, &Unchanged))
        return slotCallback(Image, Fib6FlushSlot);
    }
    if (Func.Name == "rt_mutex_setprio" && !Image.IsRelocatable &&
        Target.isReg() && Target.Offset != RAX &&
        helperName(Image, Func.Entry) == Func.Name &&
        lowBlocksShowEveryEntry(CallRegisterBodyView(Func)))
      return i386SchedulerCallback(Image, *this, Func, Block, Index, Target,
                                   Work);
    // fs/dcache.c: both calls to enter(data, dentry) reload the saved
    // visitor and context from distinct frame slots after taking d_lock.
    // EDX is prepared separately for the parent and for its children.
    if (Func.Name == "d_walk" && !Image.IsRelocatable && Target.isReg() &&
        Target.Size == 4 && Target.Offset != RAX && Target.Offset != RDX &&
        helperName(Image, Func.Entry) == Func.Name &&
        lowBlocksShowEveryEntry(CallRegisterBodyView(Func))) {
      const auto FrameLoad = [&](NdVar V) -> std::optional<uint32_t> {
        CallbackPath Path{V, {}};
        if (!traceBlock(Image, *this, Func, Block, Index, Path, Work) ||
            Path.Value != NdVar::reg(RBP, 4) || Path.Offsets.size() != 1 ||
            Path.Offsets.front() <= INT32_MAX || Path.Offsets.front() % 4)
          return std::nullopt;
        return Path.Offsets.front();
      };
      const auto Visitor = FrameLoad(Target);
      const auto Context = FrameLoad(NdVar::reg(RAX, 4));
      if (!Visitor || !Context || *Visitor == *Context)
        return std::nullopt;
      uint32_t Prepared = 0;
      while (Index && Work) {
        --Work;
        const auto &Op = Block.Ops[--Index];
        if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
            Op.Inputs[0].isConst() &&
            helperName(Image, Op.Inputs[0].Offset) == "_raw_spin_lock" &&
            Prepared == (family(RAX) | family(RDX) | family(Target.Offset)))
          return registers({RAX, RDX}, RAX, Volatile);
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::STORE)
          break;
        if (!Op.Output.isReg())
          continue;
        if (Op.Opcode != NdOp::COPY || Op.Output.Size != 4 ||
            (Op.Output.Offset != RAX && Op.Output.Offset != RDX &&
             Op.Output.Offset != Target.Offset))
          break;
        Prepared |= family(Op.Output.Offset);
      }
      return std::nullopt;
    }
    // On an empty work list padata_do_parallel calls priv->parallel(priv).
    // Match the live EAX base of the method load, not the frame slot
    // from which priv may have been restored after dropping the lock.
    if (Func.Name == "padata_do_parallel" && !Image.IsRelocatable && Index &&
        Target.Size == 4 && helperName(Image, Func.Entry) == Func.Name &&
        lowBlocksShowEveryEntry(CallRegisterBodyView(Func))) {
      auto Ops = llvm::ArrayRef(Block.Ops).take_front(Index);
      auto Method = Target;
      va_t Site = Block.Ops[Index].Addr;
      // A register dispatch (including a retpoline) has one final
      // register write. A memory call consumes the load directly.
      if (Target.isReg()) {
        const auto &Copy = Ops.back();
        if (Target.Offset == RAX || Copy.Opcode != NdOp::COPY ||
            Copy.Output != Target || Copy.NumInputs != 1)
          return std::nullopt;
        Site = Copy.Addr;
        Method = Copy.Inputs[0];
        Ops = Ops.drop_back();
      }
      if (Ops.empty() || !Method.isTemp() || Method.Size != 4 ||
          Ops.back().Opcode != NdOp::LOAD || Ops.back().Output != Method ||
          Ops.back().Addr != Site)
        return std::nullopt;
      const auto Field = memberAddress(Ops, 4);
      if (Field && Field->Base == NdVar::reg(RAX, 4) && Field->Offset &&
          Field->Offset % 4 == 0)
        return registers({RAX}, std::nullopt, Volatile);
      return std::nullopt;
    }
    // kernel/irq/chip.c: the flow handlers call the chip's mask,
    // ack, unmask and EOI methods with &desc->irq_data. The chip
    // may have been captured before locking, or reloaded afterwards.
    // Prove both loads from the incoming descriptor on every path;
    // consume the actual prepared word (including a spill reload).
    if (!Image.IsRelocatable && Target.isReg() && Target.Offset != RAX &&
        irqFlowHandler(Func.Name) &&
        helperName(Image, Func.Entry) == Func.Name) {
      const auto Member =
          parameterPath(Image, *this, Func, Block, Index, Target, Work);
      if (!Member || Member->Value != NdVar::reg(RAX, 4) ||
          Member->Offsets.size() != 2)
        return std::nullopt;
      while (Index && Work) {
        --Work;
        const auto &Op = Block.Ops[--Index];
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::INTRINSIC)
          break;
        if (Op.Output.isReg() && Op.Output.Offset < RAX + 4) {
          if (Op.Output == Member->Value && Op.Opcode == NdOp::COPY &&
              Op.NumInputs == 1 && Op.Inputs[0].Size == 4 &&
              !Op.Inputs[0].isConst() && Op.Inputs[0] != Target)
            return registers({RAX}, std::nullopt, Volatile);
          break;
        }
      }
      return std::nullopt;
    }
    // SFP and ethtool module queries pass the descriptor in EDX;
    // EEPROM reads also forward a buffer or extack in ECX. The receiver
    // depends on the selected table. Neither member offset is stable.
    if (const auto Query = moduleQuery(Func.Name);
        Query && !Image.IsRelocatable && Target.isReg() &&
        Target.Offset != RAX && Target.Offset != RDX &&
        helperName(Image, Func.Entry) == Func.Name) {
      if (!Query->Info && Target.Offset == RCX)
        return std::nullopt;
      const auto Member =
          parameterPath(Image, *this, Func, Block, Index, Target, Work);
      if (!Member || Member->Value != NdVar::reg(RAX, 4))
        return std::nullopt;
      const auto Receiver =
          parameterPath(Image, *this, Func, Block, Index, Member->Value, Work);
      if (!Receiver || Receiver->Value != Member->Value)
        return std::nullopt;
      // bus->socket_ops receives bus->sfp; dev->ethtool_ops receives dev.
      // The PHY path must use the very device field that led to its driver.
      if (Query->Bus) {
        if (Member->Offsets.size() != 2 || Receiver->Offsets.size() != 1 ||
            Receiver->Offsets.front() == Member->Offsets.back())
          return std::nullopt;
      } else if (Member->Offsets.size() == 3) {
        if (Receiver->Offsets.size() != 1 ||
            Receiver->Offsets.front() != Member->Offsets.back())
          return std::nullopt;
      } else if (Member->Offsets.size() != 2 || !Receiver->Offsets.empty())
        return std::nullopt;
      const auto Forwarded = [&](uint64_t R) {
        const auto Arg = NdVar::reg(R, 4);
        const auto Path =
            parameterPath(Image, *this, Func, Block, Index, Arg, Work);
        return Path && Path->Value == Arg && Path->Offsets.empty();
      };
      if (!Forwarded(RDX) || (!Query->Info && !Forwarded(RCX)))
        return std::nullopt;
      return Query->abi();
    }
    // The method of the enclosing rng_alg precedes its embedded base.
    // Require the same incoming receiver at the call and at the root
    // of both loads. The second argument can be replaced on one path;
    // consume its reaching value rather than forwarding the entry EDX.
    if (Func.Name == "crypto_rng_reset" && !Image.IsRelocatable &&
        Target.isReg() && Target.Offset != RAX && Target.Offset != RDX &&
        Target.Offset != RCX && helperName(Image, Func.Entry) == Func.Name) {
      const auto Member =
          parameterPath(Image, *this, Func, Block, Index, Target, Work);
      if (!Member || Member->Value != NdVar::reg(RAX, 4) ||
          Member->Offsets.size() != 2 || Member->Offsets.front() <= INT32_MAX ||
          Member->Offsets.back() > INT32_MAX)
        return std::nullopt;
      const auto Receiver = parameterPath(Image, *this, Func, Block, Index,
                                          NdVar::reg(RAX, 4), Work);
      if (!Receiver || Receiver->Value != Member->Value ||
          !Receiver->Offsets.empty())
        return std::nullopt;
      return registers({RAX, RDX, RCX}, RAX, Volatile);
    }
    if (Func.Name == "__sock_recv_timestamp" && !Image.IsRelocatable &&
        Target.isReg() && Target.Size == 4 && Target.Offset != RAX &&
        Target.Offset != RDX && Target.Offset != RCX &&
        helperName(Image, Func.Entry) == Func.Name &&
        i386TimestampMethod(Image, *this, Func, Block, Index, Target, Work)) {
      auto Call = registers({RAX, RDX, RCX}, RAX, Volatile);
      Call.ResultBytes = 8; // ktime_t in EDX:EAX
      return Call;
    }
    // net/core/netpoll.c: dev->netdev_ops->ndo_start_xmit(skb, dev).
    // The table layout varies by build. Require the two loads to be
    // rooted at the incoming device and both arguments to reach the
    // dispatch unchanged, including the software VLAN path.
    if (Func.Name == "netpoll_start_xmit" && !Image.IsRelocatable &&
        Target.isReg() && Target.Offset != RAX && Target.Offset != RDX &&
        helperName(Image, Func.Entry) == Func.Name) {
      const auto Member =
          parameterPath(Image, *this, Func, Block, Index, Target, Work);
      if (!Member || Member->Value != NdVar::reg(RDX, 4) ||
          Member->Offsets.size() != 2)
        return std::nullopt;
      for (const auto Reg : {RAX, RDX}) {
        const auto Arg = NdVar::reg(Reg, 4);
        const auto Path =
            parameterPath(Image, *this, Func, Block, Index, Arg, Work);
        if (!Path || Path->Value != Arg || !Path->Offsets.empty())
          return std::nullopt;
      }
      return registers({RAX, RDX}, RAX, Volatile);
    }
    // vfs_llseek's only dispatch forwards its own arguments and loff_t
    // result. Require file->f_op->llseek and the same file in EAX.
    // Neither embedded offset is a stable property of the kernel build.
    if (Func.Name == "vfs_llseek" && Pairs.contains(Func.Entry) &&
        Direct.contains(Func.Entry) &&
        helperName(Image, Func.Entry) == Func.Name) {
      auto Member =
          parameterPath(Image, *this, Func, Block, Index, Target, Work);
      if (!Member || Member->Value != NdVar::reg(RAX, 4) ||
          Member->Offsets.size() != 2)
        return std::nullopt;
      auto File = parameterPath(Image, *this, Func, Block, Index,
                                NdVar::reg(RAX, 4), Work);
      if (!File || File->Value != Member->Value || !File->Offsets.empty())
        return std::nullopt;
      auto Call = fourRegparmWords();
      Call.ResultBytes = 8;
      return Call;
    }
    // kernel/params.c: ops->set/get(buf, param). The wrapper takes a
    // module_attribute, not the enclosing param_attribute. Its embedded
    // parameter offset depends on the build; prove it from both paths.
    const bool Store = Func.Name == "param_attr_store";
    if ((!Store && Func.Name != "param_attr_show") ||
        helperName(Image, Func.Entry) != Func.Name || !Target.isReg() ||
        Target.Offset == RAX || Target.Offset == RDX)
      return std::nullopt;
    auto Member = parameterPath(Image, *this, Func, Block, Index, Target, Work);
    if (!Member || Member->Value != NdVar::reg(RAX, 4) ||
        Member->Offsets.size() != 3 ||
        Member->Offsets[0] != (Store ? 4u : 8u) || Member->Offsets[1] != 8 ||
        !Member->Offsets[2])
      return std::nullopt;
    auto Param = parameterPath(Image, *this, Func, Block, Index,
                               NdVar::reg(RDX, 4), Work);
    if (!Param || Param->Value != Member->Value || Param->Offsets.size() != 1 ||
        Param->Offsets[0] != Member->Offsets[2])
      return std::nullopt;
    return registers({RAX, RDX}, RAX, Volatile);
  }
  if (!Callbacks)
    return std::nullopt;
  const auto Layout =
      getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.abiFormat());
  if (Image.Arch == Arch::X64 && !Image.IsRelocatable &&
      Func.Name == "unlzma" &&
      Callbacks->lookup(Image, Func.Entry) == Func.Name &&
      reloadsErrorCallback(Func, Block, Index, Target, Work)) {
    const auto Error = types::btfIntegerCallback(
        *Callbacks->Types, Func.Name, Layout.Registers.size(), {},
        limits::ir::kMaxSourceABIParameters);
    if (Error && !Error->ResultBytes && Error->Widths.size() == 1 &&
        Error->Widths.front() == 8)
      return callbackABI(Error, Layout.Registers);
  }
  // Packet taps come from a list rather than an incoming parameter.
  // dev_add_pack supplies the record type. Only the delivery method
  // receives that same object as its third argument; id_match does not.
  // An earlier R8 copied into RCX is not a fifth formal.
  if (llvm::StringRef(Func.Name).starts_with("dev_queue_xmit_nit")) {
    const auto *Part = x86LinuxColdPart(Image, Func.Entry);
    const auto Owner = Part ? Part->Parent : Func.Entry;
    CallbackPath Member{Target, {}}, Receiver{NdVar::reg(RDX, 8), {}};
    if (Callbacks->lookup(Image, Owner) == "dev_queue_xmit_nit" &&
        traceBlock(Image, *this, Func, Block, Index, Member, Work) &&
        Member.Offsets.size() == 1 &&
        traceBlock(Image, *this, Func, Block, Index, Receiver, Work) &&
        Receiver.Offsets.empty() && Member.Value == Receiver.Value) {
      const auto Method =
          types::btfIntegerCallback(*Callbacks->Types, "dev_add_pack", 0,
                                    Member.Offsets, Layout.Registers.size());
      if (Method && Method->ResultBytes == 4 && Method->Widths.size() == 4 &&
          llvm::all_of(Method->Widths, [](uint16_t W) { return W == 8; }))
        return callbackABI(Method, Layout.Registers);
    }
  }
  // A supplied method and an operations-table fallback can join at a
  // single indirect call. Compare their physical signatures only after
  // resolving each path independently. No receiver type flows from one
  // arm to another. A clone still requires one unambiguous receiver.
  std::optional<CallbackPath> First;
  std::optional<types::BTFIntegerCallback> Signature;
  llvm::StringRef Name;
  const auto Resolve = [&](const CallbackPath &Path)
      -> std::optional<types::BTFIntegerCallback> {
    if (Path.needsReceiver()) {
      // include/crypto/hash.h: an ahash request stores &transform->base.
      // Prove the enclosing table from this image and independently trace
      // the forwarded request. Do not reinterpret a negative displacement
      // as a large unsigned field offset.
      auto Reg = llvm::find(Layout.Registers, Path.Value.Offset);
      if (!Path.Value.isReg() || Reg == Layout.Registers.end() ||
          Path.Offsets.size() != 2)
        return std::nullopt;
      const auto Parameter = Reg - Layout.Registers.begin();
      const auto Method =
          Path.BeforeBase
              ? types::btfContainerCallback(
                    *Callbacks->Types, Name, Parameter, "ahash_request", "tfm",
                    "crypto_ahash", Path.Offsets.front(), Path.BeforeBase,
                    Layout.Registers.size())
              : types::btfIntegerCallback(*Callbacks->Types, Name, Parameter,
                                          Path.Offsets,
                                          limits::ir::kMaxSourceABIParameters);
      // Do not promote a saved context to a self method. A walker may
      // forward its context elsewhere (or not at all); its independent
      // contract below must still check the exact argument on every path.
      if (!Method || Method->Widths.empty() || Method->Widths.front() != 8 ||
          !visitCallbackRoots(
              Image, *this, Func, Block, Index, NdVar::reg(RDI, 8), Work, false,
              [&](const CallbackPath &Arg) {
                return Arg.Value == Path.Value && Arg.Offsets.empty();
              },
              &Unchanged))
        return std::nullopt;
      return Method;
    }
    if (Path.Definition && Image.isCodeAddress(Path.Value.Offset)) {
      const auto TargetName = Callbacks->lookup(Image, Path.Value.Offset);
      if (TargetName.empty())
        return std::nullopt;
      return types::btfDefinitionCallback(*Callbacks->Types, TargetName,
                                          Path.Offsets,
                                          limits::ir::kMaxSourceABIParameters);
    }
    if (Path.Value.isConst())
      return driverCallback(Image, *Callbacks->Types, Name, Path,
                            Layout.Registers.size());
    auto Reg = llvm::find(Layout.Registers, Path.Value.Offset);
    if (Reg == Layout.Registers.end())
      return std::nullopt;
    // The parameter root is a physical register. Its method's fixed
    // arguments need not all be in registers.
    return types::btfIntegerCallback(
        *Callbacks->Types, Name, Reg - Layout.Registers.begin(), Path.Offsets,
        limits::ir::kMaxSourceABIParameters);
  };
  const auto Accept = [&](CallbackPath Path) {
    std::reverse(Path.Offsets.begin(), Path.Offsets.end());
    if (!First) {
      Name = Callbacks->lookup(Image, Func.Entry);
      if (Name.empty())
        return false;
      Signature = Resolve(Path);
      First = std::move(Path);
      return true;
    }
    if (*First == Path)
      return true;
    if (!Signature)
      return false;
    auto Other = Resolve(Path);
    return Other && Signature->ResultBytes == Other->ResultBytes &&
           Signature->Widths == Other->Widths;
  };
  if (!visitCallbackRoots(Image, *this, Func, Block, Index, Target, Work,
                          !Image.IsRelocatable, Accept, &Unchanged,
                          /*TypedMethods=*/!Image.IsRelocatable))
    Signature.reset();
  else if (!Signature && !First->needsReceiver() && First->Value.isConst() &&
           !First->Definition && First->Offsets.empty()) {
    // A NULL check can split a table load from its call. Without a
    // signature Accept permits only identical roots on all paths.
    // Apply the same slot policy as for a block-local load.
    const auto Slot = First->Value.Offset;
    if (!MayBindSlot || MayBindSlot(Slot))
      return slotCallback(Image, Slot);
    return std::nullopt;
  } else if (!Signature && !First->needsReceiver() && !First->Value.isConst())
    Signature = forwardedCallback(Image, *this, Name, Func, Block, Index,
                                  *First, Layout.Registers.size(), Work);
  // A complete path to an untyped input is not a call contract. The
  // dispatch guard can independently prove the method in this case.
  if (!Signature && Work)
    Signature = guardedCallback(Image, *Callbacks, Func, Block, Index, Target,
                                Layout.Registers, Work);
  if (!Signature && Work && Func.Name == "walk_pgd_range")
    Signature =
        pageWalkMethod(Image, *this, *Callbacks, Func, Block, Index, Target,
                       Layout.Registers.size(), Work, Unchanged);
  if (!Signature && Work && Func.Name == "cpuhp_invoke_callback")
    Signature = hotplugCallback(Image, *Callbacks, Func, Block, Index, Target,
                                Layout.Registers.size(), Work);
  if (!Signature && Work) {
    // A conditional move can select a default implementation instead
    // of branching to a second call. The method path and the linked
    // definition must agree; neither arm gives the other's prototype.
    const auto *Select = Index ? &Block.Ops[Index - 1] : nullptr;
    if (Select && Select->Opcode == NdOp::SELECT && Select->Output == Target &&
        Select->NumInputs == 3 && Select->Inputs[2] == Target &&
        Select->Inputs[1].isReg() && Select->Inputs[1].Size == 8) {
      const auto Method =
          localReceiverMethod(Image, *Callbacks, Func, Block, Index - 1, Target,
                              Layout.Registers.size(), Work);
      if (!Method)
        return std::nullopt;
      const auto Default = parameterPath(Image, *this, Func, Block, Index - 1,
                                         Select->Inputs[1], Work,
                                         /*GlobalRoot=*/true);
      if (!Default || !Default->Definition || !Default->Offsets.empty())
        return std::nullopt;
      Signature = Resolve(*Default);
      if (!Signature || Method->ResultBytes != Signature->ResultBytes ||
          Method->Widths != Signature->Widths)
        return std::nullopt;
    } else
      Signature = localReceiverMethod(Image, *Callbacks, Func, Block, Index,
                                      Target, Layout.Registers.size(), Work);
  }
  return callbackABI(Signature, Layout.Registers);
}

std::shared_ptr<const X86LinuxCalls> x86LinuxCalls(const BinaryImage &Image) {
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !Image.isELF() ||
      !isLinuxKernelTypeImage(Image))
    return {};
  auto Calls = std::make_shared<X86LinuxCalls>();
  if (Image.Arch == Arch::X64) {
    if (Image.BytePatchRanges.empty() && Image.hasSection(".BTF"))
      Calls->Callbacks = std::make_shared<X86LinuxCalls::CallbackIndex>();
    indexAmd64Calls(Image, *Calls);
    return Calls;
  }
  // linux/initrd.h declares phys_initrd_start as phys_addr_t. Its
  // linked storage distinguishes 64-bit physical addresses on i386.
  // The linked pteval_t mask independently proves the size of pgprot_t.
  // An untouched early exit in static_protections returns both input words
  // only on PAE, even when no caller was selected to consume EDX.
  bool WidePhysical = false, WidePte = false;
  for (const auto &S : Image.Symbols) {
    if (S.Size != 8 || S.IsFunc || S.IsSection ||
        S.Origin != NameOrigin::Stated)
      continue;
    WidePhysical |= S.Name == "phys_initrd_start";
    WidePte |= S.Name == "__supported_pte_mask" && !S.IsBoundaryGuess;
    if (WidePhysical && WidePte)
      break;
  }
  I386Scheduler Scheduler;
  I386TracePoints Trace;
  ParavirtIndex PV;
  const Symbol *Apic = nullptr, *Default = nullptr, *Read = nullptr;
  const Symbol *Platform = nullptr;
  bool SawFlushSlot = false;
  va_t Range = InvalidVA;
  SelectedSymbols Selected;
  for (const auto &S : Image.Symbols) {
    if (S.IsSection || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated)
      continue;
    Scheduler.collect(S);
    Trace.collect(S);
    PV.collect(Image, S);
    if (!S.IsFunc && S.Name != "swap_pages" &&
        !llvm::StringRef(S.Name).starts_with("__put_user_nocheck_") &&
        !isX86LinuxPreemptDefinition(Image, S.Addr, S.Name)) {
      if (S.Name == "apic")
        Apic = &S;
      else if (S.Name == "apic_default")
        Default = &S;
      else if (S.Name == "x86_platform")
        Platform = &S;
      else if (S.Name == "__fib6_flush_trees") {
        // net/ipv6/addrconf_core.c: void (*)(struct net *). The slot
        // can be null at link time; neither its contents nor its callers'
        // names are part of the contract.
        const bool Valid = !SawFlushSlot && S.Size == 4 && !(S.Addr % 4) &&
                           Image.LoadsAtLinkAddress && !Image.IsRelocatable &&
                           Image.isDataAddress(S.Addr) &&
                           !Image.hasBytePatchIn(S.Addr, 4);
        Calls->Fib6FlushSlot = Valid ? S.Addr : InvalidVA;
        SawFlushSlot = true;
      }
      // asm/mshyperv.h: control, input and output addresses are pairs.
      // clocksource.read is the first field and takes the source itself.
      if (S.Size == 4 && S.Name == "hv_hypercall_pg" &&
          !Image.hasBytePatchIn(S.Addr, 4))
        Calls->WideSlots.try_emplace(
            S.Addr,
            registers({RAX, RDX, RCX, RBX, RSI, RDI}, RAX, Volatile).Arguments);
      else if (S.Name == "clocksource_acpi_pm" && S.Size > 4 &&
               !Image.hasBytePatchIn(S.Addr, 4)) {
        if (const auto *Field = Image.readVA(S.Addr, 4)) {
          const auto Name =
              helperName(Image, llvm::support::endian::read32le(Field));
          if (Name == "acpi_pm_read" || Name == "acpi_pm_read_slow")
            Calls->WideSlots.try_emplace(
                S.Addr, registers({RAX}, RAX, Volatile).Arguments);
        }
      }
      continue;
    }
    if (S.Name == "native_apic_icr_read")
      Read = &S;
    else if (S.Name == "is_ISA_range")
      Range = S.Addr;
    // Unlike a C long long result, this load also returns a separate
    // status. The checked and unchecked helpers have distinct fault paths.
    if (S.IsFunc &&
        (S.Name == "__get_user_8" || S.Name == "__get_user_nocheck_8")) {
      if (S.Size && Image.isCodeRange(S.Addr, S.Size) &&
          !Image.functionHasBytePatch(S.Addr) &&
          Selected.try_emplace(S.Addr, &S).second) {
        auto &Target = S.Name == "__get_user_8" ? Calls->GetUser64
                                                : Calls->GetUser64NoCheck;
        Target = S.Addr;
      }
      continue;
    }
    bool Pair = i386LinuxPairResult(S.Name, WidePhysical);
    auto ABI = i386LinuxAssemblyCall(Image, S, WidePhysical, WidePte, Pair);
    if ((!ABI && !Pair) || !Image.isCodeAddress(S.Addr) ||
        Image.functionHasBytePatch(S.Addr) ||
        !Selected.try_emplace(S.Addr, &S).second)
      continue;
    if (ABI)
      Calls->Direct.try_emplace(S.Addr, std::move(*ABI));
    if (Pair)
      Calls->Pairs.insert(S.Addr);
  }
  Scheduler.publish(Image, *Calls);
  if (!Trace.Names.empty()) {
    if (Trace.Probe != InvalidVA && !isX86LinuxPlainReturn(Image, Trace.Probe))
      Trace.Probe = InvalidVA;
    Decoder Dec;
    if (Dec.init(Arch::X86))
      for (const auto &Item : Trace.Names) {
        const auto &T = Item.second;
        if (!linkedTracePoint(Image, T))
          continue;
        if (auto ABI = traceDispatch(Image, Dec, T, Trace))
          if (Selected.try_emplace(T.Trampoline->Addr, T.Trampoline).second)
            Calls->Direct.try_emplace(T.Trampoline->Addr, std::move(*ABI));
      }
  }
  discardConflictingAliases(Image, *Calls, Selected);
  PV.publish(Image, *Calls);
  if (Apic && Default && !Image.IsRelocatable)
    indexApic(Image, *Apic, *Default, Read, *Calls);
  // arch/x86/kernel/x86_init.c initializes this method to is_ISA_range.
  // Derive the slot from the image, not the configured record layout.
  if (Platform && Range != InvalidVA && Calls->Direct.contains(Range) &&
      !Image.IsRelocatable && Platform->Size && Platform->Size % 4 == 0 &&
      Platform->Size <= UINT32_MAX && Image.isDataAddress(Platform->Addr) &&
      !Image.hasBytePatchIn(Platform->Addr, Platform->Size) &&
      Image.findSymbolAt(Platform->Addr) == Platform)
    if (const auto *Data = Image.readVA(Platform->Addr, Platform->Size))
      for (uint32_t I = 0; I < Platform->Size; I += 4) {
        if (llvm::support::endian::read32le(Data + I) != Range)
          continue;
        if (Calls->PatRange) {
          Calls->PatRange.reset();
          break;
        }
        Calls->PatRange =
            X86LinuxCalls::PlatformMethod{Platform->Addr + I, Range};
      }
  return Calls;
}

const FixedIntegerCallArguments *
X86LinuxCalls::forwardedSlotArguments(const BinaryImage &Image, va_t Wrapper,
                                      va_t Slot) const {
  // The initial target establishes the calling convention. Never turn
  // a dispatch through the writable platform table into a direct call.
  if (PatRange && Slot == PatRange->Slot)
    return &Direct.find(PatRange->Initializer)->second.Arguments;
  const auto It = Direct.find(Wrapper);
  if (It == Direct.end() || helperName(Image, Wrapper) != "acpi_register_gsi")
    return nullptr;
  const auto *S = Image.findSymbolAt(Slot);
  if (!S || S->IsFunc || S->IsSection || S->IsBoundaryGuess ||
      S->Origin != NameOrigin::Stated || S->Name != "__acpi_register_gsi" ||
      S->Size != Image.getPointerSize() || Image.hasBytePatchIn(Slot, S->Size))
    return nullptr;
  return &It->second.Arguments;
}

// A cold diagnostic can re-enter the same hypercall loop. Its selector
// and the address of its payload were set up once in the parent, not by
// the C logger. Use the store's actual SSA address, not a second frame.
static std::optional<uint32_t>
inheritedXenSelector(const BinaryImage &Image, const X86LinuxCalls &Calls,
                     MedFunc &Func, const MedBlock &Block, MedOp &Call,
                     MedDefSiteIndex &Defs) {
  if (!x86LinuxColdPart(Image, Func.Entry) || Func.SourceTypeHint ||
      !Image.BytePatchRanges.empty())
    return {};
  const auto D = Defs.find(Call.Inputs[1]);
  if (!D.Op || D.Ambiguous || D.Op->Opcode != NdOp::INT_ZEXT ||
      D.Op->Inputs[0].Size != 4)
    return {};
  const auto &Number = D.Op->Inputs[0], &Address = Call.Inputs[3];
  const auto Preserved = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.SSAVer == 0 &&
           getTargetRegInfo(Arch::X64).isCallPreserved(V.RegOff, 8,
                                                       Image.abiFormat());
  };
  if (!Preserved(Number) || !Preserved(Address) || Address.Size != 8 ||
      Number.RegOff == Address.RegOff)
    return {};
  ColdDefinitions Flow(Number.RegOff, Address.RegOff);
  const auto Depth = walkColdFrame(Image, Func, &Calls, &Flow);
  if (!Depth)
    return {};
  const auto Selector = Flow.incoming(Func.Entry, Number.RegOff,
                                      &ColdDefinitions::Node::Selector);
  const auto Pointer = Flow.incoming(Func.Entry, Address.RegOff,
                                     &ColdDefinitions::Node::FrameAddress);
  if (!Selector || !Pointer || *Pointer < -*Depth ||
      xenPayloadWords(*Selector) != 2)
    return {};
  for (const auto &Op : Block.Ops) {
    if (&Op == &Call)
      break;
    if (Op.Dead || Op.Opcode != NdOp::STORE)
      continue;
    const auto Site = Defs.find(Op.Inputs[0]);
    const auto *Add = Site.Op;
    if (!Add || Site.Ambiguous || Add->Opcode != NdOp::INT_ADD ||
        Add->Inputs[0].Kind != MedVar::Reg || Add->Inputs[0].RegOff != RSP ||
        Add->Inputs[0].SSAVer || !Add->Inputs[1].isConst() ||
        Add->Inputs[1].ConstVal != uint64_t(*Depth + *Pointer))
      continue;
    Call.Inputs[1] = MedVar::makeConst(*Selector, 8);
    Call.Inputs[3] = Op.Inputs[0];
    return Selector;
  }
  return {};
}

void X86LinuxCalls::refineXenArguments(MedFunc &Func,
                                       const BinaryImage *Image) const {
  // Only revisit the conservative six-register binding of our verified
  // trampoline. Keep the full clobber set even for a shorter operation.
  // Propagation intentionally preserves register views at calls. Follow
  // the actual SSA definition, not a previous write to the same register.
  // A clobber, join, load or partial register merge is not a constant.
  MedDefSiteIndex Defs(Func);
  const auto Number = [&](MedVar V) -> std::optional<uint64_t> {
    if (V.Size != 8)
      return {};
    llvm::SmallPtrSet<const MedOp *, 4> Seen;
    unsigned Width = 8;
    while (!V.isConst()) {
      const auto Def = Defs.find(V);
      const auto *Op = Def.Op;
      if (Def.Ambiguous || !Op || Op->Dead || Op->Output.Size != V.Size ||
          !Seen.insert(Op).second)
        return {};
      const auto &Input = Op->Inputs[0];
      if (!((Op->Opcode == NdOp::COPY && Input.Size == V.Size) ||
            (Op->Opcode == NdOp::INT_ZEXT && Input.Size < V.Size) ||
            (Op->Opcode == NdOp::SUBBYTES && Op->Inputs[1].isConst() &&
             !Op->Inputs[1].ConstVal && Input.Size > V.Size)) ||
          (Input.Size != 4 && Input.Size != 8))
        return {};
      V = Input;
      Width = std::min<unsigned>(Width, V.Size);
    }
    if (isAddressProvenance(V.Provenance))
      return {};
    return Width == 4 ? uint32_t(V.ConstVal) : V.ConstVal;
  };
  for (auto &Block : Func.Blocks)
    for (auto &Op : Block.Ops) {
      if (Op.Opcode != NdOp::CALL || Op.IsTailCall ||
          Op.NumInputs != 1 + std::size(XenRegisters) ||
          !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != XenTrampoline ||
          !Op.IntegerCallSignature || Op.SourceCallHint ||
          Op.CalleeRegisterArgs != int(std::size(XenRegisters)))
        continue;
      auto Selector = Number(Op.Inputs[1]);
      if (!Selector && Image)
        Selector = inheritedXenSelector(*Image, *this, Func, Block, Op, Defs);
      if (!Selector)
        continue;
      const auto Command =
          *Selector == 29 ? Number(Op.Inputs[2]) : std::nullopt;
      const auto Count = 1 + xenPayloadWords(*Selector, Command);
      const auto &Params = Op.IntegerCallSignature->Parameters;
      if (Count == std::size(XenRegisters) ||
          Params.size() != std::size(XenRegisters) ||
          !llvm::all_of(llvm::enumerate(Params), [](const auto &Item) {
            return Item.value() == FixedIntegerCallArguments::Parameter{
                                       SourceABICarrierKind::IntegerRegister,
                                       XenRegisters[Item.index()], 0, 8};
          }))
        continue;
      auto Args = std::make_shared<FixedIntegerCallArguments>();
      Args->Parameters.assign(Params.begin(), Params.begin() + Count);
      Op.IntegerCallSignature = std::move(Args);
      Op.CalleeRegisterArgs = Count;
      Op.NumInputs = Count + 1;
    }
}

const X86LinuxCalls::ExceptionFrame *
X86LinuxCalls::exceptionTransfer(va_t Entry, const MedOp &Op) const {
  if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
    return nullptr;
  auto It = ExceptionFrames.find(Entry);
  if (It == ExceptionFrames.end())
    return nullptr;
  // With both entries selected the shim ends in a tail call. Otherwise
  // its jump can be internal to the CFG. In that case bind the original
  // call in the verified vector, not the jump or an unrelated successor.
  if (It->second.Tail && !Op.IsTailCall) {
    It = ExceptionFrames.find(It->second.Target);
    if (It == ExceptionFrames.end())
      return nullptr;
  }
  const auto &Frame = It->second;
  return Frame.Site == Op.Addr && Frame.Target == Op.Inputs[0].ConstVal &&
                 Frame.Tail == Op.IsTailCall
             ? &Frame
             : nullptr;
}

std::optional<X86LinuxCall>
X86LinuxCalls::siteCall(const MedFunc &Caller, const MedBlock &Block,
                        const MedOp &Call, std::optional<uint64_t> XenSelector,
                        bool Source) const {
  const auto Target = Call.Inputs[0].ConstVal;
  X86LinuxCall ABI;
  const auto Add = [&](std::initializer_list<uint64_t> Regs) {
    for (auto Reg : Regs)
      ABI.Arguments.Parameters.push_back(
          {SourceABICarrierKind::IntegerRegister, Reg, 0, 8});
  };
  if (Source && Call.IsTailCall && Target == ExceptionReturn) {
    // The handler may have changed pt_regs. Read the current frame at
    // the tail transfer, never the pre-handler register values. It has
    // 15 GPRs, orig_ax and the five hardware return words, with no PC
    // pushed by the jump.
    constexpr unsigned Words = 15 + 1 + 5;
    ABI.Arguments.Parameters.reserve(Words);
    for (unsigned I = 0; I < Words; ++I)
      ABI.Arguments.Parameters.push_back(
          {SourceABICarrierKind::Stack, 0, int64_t(I) * 8, 8});
    return ABI;
  }
  if (Source && !ExceptionFrames.empty()) {
    if (const auto *Frame = exceptionTransfer(Caller.Entry, Call)) {
      // error_entry observes orig_ax, IP, CS after its own return PC.
      // A tail jump has no PC and forwards just the interrupted words.
      Add({RDI, RSI, RDX, RCX, R8, R9});
      const unsigned Count = Frame->Tail ? Frame->Words : 3;
      for (unsigned I = 0; I < Count; ++I)
        ABI.Arguments.Parameters.push_back(
            {SourceABICarrierKind::Stack, 0, int64_t(I + !Frame->Tail) * 8, 8});
      if (!Frame->Tail) {
        ABI.Result = RAX;
        ABI.ResultBytes = 8;
      }
      return ABI;
    }
  }
  if (Call.IsTailCall)
    return std::nullopt;
  if (Target == XenTrampoline) {
    // asm/xen/hypercall.h: AX selects the operation, R10 (not CX)
    // carries argument four. A dynamic or unrecognized selection keeps
    // all five payload words. Never infer arity from populated registers.
    const unsigned Words = XenSelector ? 1 + xenPayloadWords(*XenSelector)
                                       : std::size(XenRegisters);
    ABI.Arguments.Parameters.reserve(Words);
    for (unsigned I = 0; I < Words; ++I)
      Add({XenRegisters[I]});
    // Only the five payload carriers and AX are clobbered, even for
    // short operations. R9 is not an argument and the PV wrapper saves
    // CX and R11 around SYSCALL.
    ABI.Preserved = family(RCX) | family(R9) | family(R11);
    ABI.Result = RAX;
    ABI.ResultBytes = 8;
    return ABI;
  }
  if (Caller.Name != "print_cpu" || !TaskPrinters.contains(Target))
    return std::nullopt;
  // kernel/sched/debug.c: print_task(m, rq, p). IPA-SRA can pass
  // rq->curr in place of rq. A clone name by itself does not establish
  // its arity. Require the three explicit carriers before the call.
  uint32_t Defined = 0;
  for (const auto &Op : llvm::reverse(Block.Ops)) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Output.Kind != MedVar::Reg || !Op.Output.Size)
      continue;
    const auto Reg = Op.Output.RegOff;
    if (Reg == RCX || Reg == R8 || Reg == R9)
      break;
    if (Reg != RDI && Reg != RSI && Reg != RDX)
      continue;
    if (Op.Output.Size != 8)
      break;
    Defined |= family(Reg);
    if (Defined == (family(RDI) | family(RSI) | family(RDX))) {
      Add({RDI, RSI, RDX});
      return ABI;
    }
  }
  return std::nullopt;
}

const FixedIntegerCallArguments *
X86LinuxCalls::wideSlotCall(const BinaryImage &Image, const LowFunc &Func,
                            const LowBlock &Block, size_t Index,
                            std::optional<va_t> Slot, size_t &Work) const {
  if (WideSlots.empty())
    return nullptr;
  if (!Slot && WideMember && loadsMember(Block, Index, *WideMember, Work))
    Slot = WideMember->Table + WideMember->Offset;
  if (!Slot && Block.Preds.size() == 1 && Block.ExceptionalPreds.empty() &&
      Block.StartAddr != Func.Entry &&
      !Func.ModuleAnalysisRoots.count(Block.StartAddr) &&
      Index < limits::kMaxCallSetupStackProofWork &&
      Work >= Func.Blocks.size()) {
    // The page pointer can be null-checked in the immediate dominator
    // before a reload from a local. Reuse the ordinary slot and alias proof
    // on that single incoming edge. Do not fold the mutable pointer itself.
    Work -= Func.Blocks.size();
    const auto P = llvm::find_if(Func.Blocks, [&](const LowBlock &B) {
      return B.Id == Block.Preds.front();
    });
    if (P != Func.Blocks.end() && P->Id != Block.Id &&
        P->Ops.size() < limits::kMaxCallSetupStackProofWork - Index &&
        llvm::is_contained(P->Succs, Block.Id) &&
        llvm::any_of(P->Ops, [&](const LowOp &Op) {
          return Op.NumInputs && Op.Inputs[0].isConst() &&
                 WideSlots.contains(Op.Inputs[0].Offset);
        })) {
      LowBlock Path;
      Path.Ops.assign(P->Ops.begin(), P->Ops.end());
      Path.Ops.insert(Path.Ops.end(), Block.Ops.begin(),
                      Block.Ops.begin() + Index + 1);
      const auto Targets =
          resolveLowBlockCallTargets(Path, Arch::X86, &Work, &Image);
      if (auto T = Targets.find(Path.Ops.size() - 1);
          T != Targets.end() && T->second.ThroughSlot)
        Slot = T->second.Address;
    }
  }
  if (!Slot)
    return nullptr;
  auto It = WideSlots.find(*Slot);
  return It == WideSlots.end() ? nullptr : &It->second;
}

namespace {
bool immediate(const MedVar &V, uint64_t Value) {
  return V.isConst() && V.ConstVal == Value &&
         !isAddressProvenance(V.Provenance);
}

// arch/x86/pci/pcbios.c uses a six-byte far pointer in a padded structure.
// ECX is the result, not the input of a read. Preserve EDX (the saved IRQ
// flags) across a read, and both SI/DI in all four contracts.
uint8_t pciInputs(const BinaryImage &Image, llvm::StringRef Caller,
                  const MedOp &Op) {
  if (!Op.Inputs[1].isConst())
    return 0;
  const va_t Address = Op.Inputs[1].ConstVal;
  const auto *Slot = Image.findSymbolAt(Address);
  if (!Slot || Slot->IsFunc || Slot->IsBoundaryGuess ||
      Slot->Origin != NameOrigin::Stated || Slot->Size < 6 ||
      Image.hasBytePatchIn(Address, 6))
    return 0;
  const auto &AX = Op.Inputs[2], &BX = Op.Inputs[3];
  if (Slot->Name == "bios32_indirect" && immediate(AX, 0x49435024) &&
      immediate(BX, 0)) // BIOS32 lookup of "$PCI"
    return 0x33;
  if (Slot->Name != "pci_indirect")
    return 0;
  if (immediate(AX, 0xb101))
    return 0x31; // PCI BIOS present
  if (immediate(AX, 0xb10e) && immediate(BX, 0))
    return 0x33; // routing options
  if (Caller == "pci_bios_read" && Op.Inputs[6].isConst() &&
      Op.Inputs[6].ConstVal == Address)
    return 0x3b;
  return 0;
}

// kvm_para.h: the number is in AX, at most four inputs in BX/CX/DX/SI,
// the result in AX. In particular R10 can carry a live loop index across
// the call. Forward the original SSA values, not unrelated asm outputs.
bool forwardHighPair(MedBlock &B, size_t Index) {
  auto &Call = B.Ops[Index];
  if (!Index)
    return false;
  const auto &Pair = B.Ops[Index - 1];
  if (Pair.Opcode != NdOp::CONCAT || Pair.NumInputs != 2 ||
      Pair.Addr != Call.Addr || !(Pair.Output == Call.Inputs[7]) ||
      Pair.Inputs[0].Size != 8 || Pair.Inputs[1].Size != 8)
    return false;
  for (size_t I = Index + 1; I < B.Ops.size() && B.Ops[I].Addr == Call.Addr;
       ++I) {
    auto &Op = B.Ops[I];
    if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
        !(Op.Inputs[0] == Call.Output) || Op.Output.Size != 8 ||
        !Op.Inputs[1].isConst())
      continue;
    const auto Offset = Op.Inputs[1].ConstVal;
    if (Offset == 48 || Offset == 56) {
      Op.Opcode = NdOp::COPY;
      Op.NumInputs = 1;
      Op.Inputs[0] = Pair.Inputs[Offset == 48 ? 1 : 0];
    }
  }
  return true;
}
} // namespace

void bindX86LinuxExchanges(const BinaryImage &Image, MedFunc &Func) {
  for (auto &B : Func.Blocks)
    for (size_t I = 0; I < B.Ops.size(); ++I) {
      auto &Op = B.Ops[I];
      if (Op.Dead || Op.Opcode != NdOp::INTRINSIC ||
          !hasValidMedIntrinsicId(Op))
        continue;
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
      if (!x86RegisterExchange(Id) ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      const auto Shape = x86SystemStateMedShape(Op, Image.Arch);
      if (Shape.ExchangeMask || !x86SystemStateShapeIsValid(Id, Shape))
        continue;
      const auto Caller = helperName(Image, Func.Entry);
      if (Caller.empty())
        continue;
      const bool Far = Id == Intrinsic::X86FarCall32;
      uint8_t Mask = 0;
      if (Far)
        Mask = pciInputs(Image, Caller, Op);
      else if (immediate(Op.Inputs[1], 0x564d5868) &&
               immediate(Op.Inputs[2], UINT32_MAX) &&
               immediate(Op.Inputs[3], 10) && immediate(Op.Inputs[4], 0))
        Mask = 0x0f; // VMware GETVERSION
      else if (Caller == "kvm_smp_send_call_func_ipi" &&
               immediate(Op.Inputs[1], 11) &&
               (Image.Arch == Arch::X86 || forwardHighPair(B, I)))
        Mask = 0x03; // KVM_HC_SCHED_YIELD
      else if (Image.Arch == Arch::X64 &&
               ((Caller == "__send_ipi_mask" && immediate(Op.Inputs[1], 10)) ||
                (Caller == "kvm_init_platform" &&
                 Id == Intrinsic::X86GuestVmmcall)) &&
               forwardHighPair(B, I))
        Mask = 0x3f;
      if (!Mask)
        continue;
      const unsigned Start = Far ? 2 : 1;
      unsigned Next = Start;
      for (unsigned R = 0; R < 6; ++R)
        if (Mask & (1u << R))
          Op.Inputs[Next++] = Op.Inputs[Start + R];
      Op.Inputs[Next++] = MedVar::makeConst(Mask, 1);
      Op.NumInputs = Next;
    }
}

namespace {
struct GuardRead {
  MedOp *Load;
  const MedVar *Pointer;
  uint64_t Displacement;
  const MedVar *Compared = nullptr;
};

// Follow the branch predicate back to its own load, not merely to the
// nearest read in the block. Flag copies and shifts may be different on
// the two paths. Do not look through another memory operation or call.
std::optional<GuardRead> guardRead(MedBlock &B) {
  if (B.Succs.size() != 2 || B.Ops.empty())
    return std::nullopt;
  const auto &Term = B.Ops.back();
  if (Term.Opcode != NdOp::COND_BR || Term.NumInputs != 2)
    return std::nullopt;
  const MedVar *Need = &Term.Inputs[1];
  const MedVar *Other = nullptr;
  for (size_t I = B.Ops.size() - 1; I-- > 0;) {
    MedOp &Op = B.Ops[I];
    if (Op.Dead)
      continue;
    if (Other && Op.Output == *Other)
      std::swap(Need, Other);
    switch (Op.Opcode) {
    case NdOp::INT_SUB:
      // A parallel flags calculation for the very same compare.
      if (!Other || Op.NumInputs != 2 || Op.Inputs[0] != *Need ||
          Op.Inputs[1] != *Other)
        return std::nullopt;
      continue;
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_NOT:
    case NdOp::INT_RIGHT:
    case NdOp::SUBBYTES:
    case NdOp::INT_AND:
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
      if (Op.Output != *Need)
        continue;
      if (!Op.NumInputs)
        return std::nullopt;
      if (Other) {
        // Follow a full word through the zero extension and low
        // subregister reads of an x86-64 general register.
        const bool LowPart = Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
                             Op.Inputs[1].isConst() && !Op.Inputs[1].ConstVal;
        if (Op.Inputs[0].Size < Other->Size ||
            (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT &&
             !LowPart))
          return std::nullopt;
      } else if (Op.NumInputs == 2 && !Op.Inputs[1].isConst()) {
        if ((Op.Opcode != NdOp::INT_EQUAL && Op.Opcode != NdOp::INT_NOTEQUAL) ||
            Op.Inputs[0].Size != Op.Inputs[1].Size)
          return std::nullopt;
        Other = &Op.Inputs[1];
      }
      Need = &Op.Inputs[0];
      break;
    case NdOp::LOAD: {
      if (Op.Output != *Need || Op.NumInputs != 1 ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return std::nullopt;
      const MedVar *Pointer = &Op.Inputs[0];
      // Each i386 address has its own zero extension to the IR width.
      if (I && B.Ops[I - 1].Opcode == NdOp::INT_ZEXT &&
          B.Ops[I - 1].Output == *Pointer && B.Ops[I - 1].NumInputs == 1)
        Pointer = &B.Ops[--I].Inputs[0];
      // A RIP-relative absolute target can still be behind a COPY.
      if (I && B.Ops[I - 1].Opcode == NdOp::COPY &&
          B.Ops[I - 1].Output == *Pointer && B.Ops[I - 1].NumInputs == 1 &&
          B.Ops[I - 1].Inputs[0].isConst())
        Pointer = &B.Ops[--I].Inputs[0];
      if (Other && Other->Size != Op.Output.Size)
        return std::nullopt;
      if (Pointer->isConst() || Other)
        return GuardRead{&Op, Pointer, 0, Other};
      // A field address can be computed afresh for each load. Compare
      // the same-width SSA base and displacement, not the address temps.
      uint64_t Displacement = 0;
      if (I) {
        const MedOp &Add = B.Ops[I - 1];
        if (Add.Opcode == NdOp::INT_ADD && Add.NumInputs == 2 &&
            Add.Output == *Pointer && Add.Inputs[1].isConst() &&
            Add.Inputs[0].Size == Pointer->Size) {
          Pointer = &Add.Inputs[0];
          Displacement = Add.Inputs[1].ConstVal;
        }
      }
      if (Pointer->Kind != MedVar::Reg && Pointer->Kind != MedVar::Temp &&
          Pointer->Kind != MedVar::Param)
        return std::nullopt;
      return GuardRead{&Op, Pointer, Displacement};
    }
    default:
      return std::nullopt;
    }
  }
  return std::nullopt;
}

// x86 may give the same address a fresh temporary at each instruction.
// Peel the instruction's own address calculation only. Keep the actual
// base SSA version, the displacement and the address arithmetic width.
struct MemoryOperand {
  const MedVar *Base;
  const MedVar *Offset = nullptr;
  bool operator==(const MemoryOperand &Other) const {
    return Base->Size == Other.Base->Size && *Base == *Other.Base &&
           ((!Offset && !Other.Offset) ||
            (Offset && Other.Offset && *Offset == *Other.Offset));
  }
};

MemoryOperand memoryOperand(const MedBlock &B, size_t I,
                            bool FieldStore = false) {
  const auto &Op = B.Ops[I];
  const MedVar *Address = &Op.Inputs[0];
  const MedVar *Offset = nullptr;
  while (I && Address->Kind == MedVar::Temp) {
    const auto &Def = B.Ops[--I];
    if (Def.Addr != Op.Addr)
      break;
    if (Def.Dead || Def.Output != *Address)
      continue;
    if (Def.Opcode == NdOp::INT_ADD) {
      if (!Offset && Def.Inputs[1].isConst()) {
        Offset = &Def.Inputs[1];
        Address = &Def.Inputs[0];
        if (FieldStore)
          continue;
      } else if (FieldStore && !Def.Inputs[1].isConst()) {
        // Publication needs the SIB base, with or without a displacement.
        // Peel just this instruction's index, never an earlier ADD. Keep
        // the index in the normal address-equality path.
        Address = &Def.Inputs[0];
      }
      break;
    }
    if (Def.Opcode != NdOp::COPY && Def.Opcode != NdOp::INT_ZEXT)
      break;
    Address = &Def.Inputs[0];
  }
  return {Address, Offset};
}

// Kernel name fields publish a pointer, not a copy of the text. Only bind
// the stored word itself, never the address arithmetic or another use of
// the same integer. A writable suffix of .rodata is not string storage.
void bindStoredText(const BinaryImage &Image, MedVar &V) {
  if (!V.isConst() || V.Size != Image.getPointerSize() ||
      V.Provenance != ConstantAddressProvenance::Unknown ||
      V.AddressOwnerVA != InvalidVA || !Image.isDataAddress(V.ConstVal))
    return;
  const auto *Sec = Image.getSectionFor(V.ConstVal);
  const auto *Seg = Image.getSegmentFor(V.ConstVal);
  if (!Sec || Sec->Name != ".rodata" || !Seg || Seg->isWritable() ||
      V.ConstVal - Seg->VA >= Seg->Data.size())
    return;
  const auto Tail = llvm::ArrayRef(Seg->Data)
                        .drop_front(V.ConstVal - Seg->VA)
                        .take_front(limits::kMaxStringScanLen);
  auto Text = strings::scanAt(Tail, {});
  if (Text && strings::encodingUnitBytes(Text->Kind) == 1 &&
      Text->Bytes < Tail.size() && !Tail[Text->Bytes] &&
      isX86LinuxLogData(Image, V.ConstVal, Text->Bytes + 1))
    V.Provenance = ConstantAddressProvenance::DataAddress;
}

// A field address can travel through a saved register or a loop PHI.
// It is enough that one path publishes the write; this does not prove
// the identity of a stored pointer on the other paths. Follow only
// full-word copies and constant displacements. Build the graph once on
// demand, and visit each edge at most once, including cycles.
using PublishedBases = llvm::SmallDenseSet<MedValueKey, 8, MedValueKeyInfo>;

bool incomingBase(const MedFunc &Func, const MedVar &V) {
  if (V.Kind == MedVar::Param)
    return V.RegOff == kNoParamReg;
  return V.Kind == MedVar::Reg && isEntryLiveInValue(Func, V, V.RegOff) &&
         llvm::any_of(Func.Params, [&](const MedVar &P) {
           return P.RegOff == V.RegOff && P.Size == V.Size;
         });
}

void collectPublishedBases(const MedFunc &Func, unsigned Word,
                           PublishedBases &Bases) {
  MedValueMap<llvm::SmallVector<MedValueKey, 2>> Uses;
  llvm::SmallVector<MedValueKey, 16> Work;
  auto Mark = [&](MedValueKey K) {
    if (Bases.insert(K).second)
      Work.push_back(K);
  };
  auto Forward = [&](const MedVar &From, const MedVar &To) {
    if (From.isConst() || From.Size != Word)
      return;
    if (incomingBase(Func, From))
      Mark(medValueKey(To));
    else
      Uses[medValueKey(From)].push_back(medValueKey(To));
  };
  for (const auto &B : Func.Blocks) {
    for (const auto &Phi : B.Phis)
      if (Phi.Output.Size == Word && !Phi.ExceptionalEntry)
        for (const auto &Arg : Phi.Args)
          Forward(Arg.second, Phi.Output);
    for (const auto &[I, Op] : llvm::enumerate(B.Ops)) {
      if (Op.Dead || Op.Output.Size != Word)
        continue;
      // A pointer obtained from a call or loaded from a slot is not
      // the address of the slot. Only the subsequent store is observed.
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          (Op.Opcode == NdOp::LOAD && !Op.ReturnAddressRead &&
           Op.MemoryAddressSpace == NdMemoryAddressSpace::Default))
        Mark(medValueKey(Op.Output));
      else if (Word == 4 && I && Op.Opcode == NdOp::SUBBYTES &&
               Op.Inputs[1].isConst() && !Op.Inputs[1].ConstVal) {
        // i386 LEA: effective addresses take a round trip through i64.
        const auto &Ext = B.Ops[I - 1];
        if (Ext.Opcode == NdOp::INT_ZEXT && Ext.Output == Op.Inputs[0] &&
            Ext.Addr == Op.Addr)
          Forward(Ext.Inputs[0], Op.Output);
      } else if (Op.Opcode == NdOp::COPY ||
                 ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
                  Op.Inputs[1].isConst() &&
                  Op.Inputs[1].Provenance == ConstantAddressProvenance::Scalar))
        Forward(Op.Inputs[0], Op.Output);
    }
  }
  while (!Work.empty()) {
    auto It = Uses.find(Work.pop_back_val());
    if (It != Uses.end())
      for (auto K : It->second)
        Mark(K);
  }
}

// Writes through a caller's pointer are externally visible at their actual
// width. In particular a preceding zero test doesn't make a zero store
// redundant, and adjacent fields aren't a single wider transfer. Keep the
// store, not every read of the field. Frame spills and call setup do not
// acquire a publication contract.
void preserveFieldStore(const BinaryImage &Image, const MedFunc &Func,
                        MedBlock &B, size_t I,
                        std::optional<PublishedBases> &Bases) {
  auto &Op = B.Ops[I];
  if (!Image.LoadsAtLinkAddress || !Image.X86LinuxSites ||
      Op.Addr == InvalidVA || Op.PrologueSave ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None)
    return;
  const auto Size = Op.Inputs[1].Size;
  if (Size != 1 && Size != 2 && Size != 4 && Size != 8)
    return;
  const auto Address = memoryOperand(B, I, /*FieldStore=*/true);
  const auto &Base = *Address.Base;
  if (Base.isConst()) {
    if (!Address.Offset && isExactAddressProvenance(Base.Provenance) &&
        Image.isDataAddress(Base.ConstVal))
      if (const auto *Seg = Image.getSegmentFor(Base.ConstVal);
          Seg && Seg->isWritable() &&
          Size <= Seg->Size - (Base.ConstVal - Seg->VA))
        Op.SourceObserved = true;
    return;
  }
  if (Base.Size != Image.getPointerSize() ||
      (Base.Kind == MedVar::Reg &&
       getTargetRegInfo(Image.Arch).isFrameReg(Base.RegOff)))
    return;
  if (incomingBase(Func, Base)) {
    Op.SourceObserved = true;
    if (Base.Kind == MedVar::Reg)
      bindStoredText(Image, Op.Inputs[1]);
    return;
  }
  if (!Bases)
    collectPublishedBases(Func, Base.Size, Bases.emplace());
  if (Bases->contains(medValueKey(Base)))
    Op.SourceObserved = true;
}

struct UpdateSource {
  MedOp *Read;
  const MedVar *Incoming;
};

// Walk the stored low bytes only as far as the preceding effect. Return an
// incoming value only if its entire local def-use chain was transparent.
UpdateSource updateSource(MedBlock &B, size_t I, const MedVar *Value,
                          const MedBlock &StoreBlock, size_t StoreIndex,
                          bool &Masked) {
  const auto Width = StoreBlock.Ops[StoreIndex].Inputs[1].Size;
  while (I) {
    auto &Op = B.Ops[--I];
    if (Op.Dead)
      continue;
    if (Op.Opcode == NdOp::LOAD) {
      // x86's single memory operand can be lowered with separate address
      // temporaries for the two halves of one instruction. Across instructions
      // require the exact same address, not just equal displacements.
      if (Op.NumInputs == 1 && Op.Output == *Value && Op.Output.Size == Width &&
          !Op.ReturnAddressRead &&
          Op.MemoryOrdering == NdMemoryOrdering::None &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          (Op.Addr == StoreBlock.Ops[StoreIndex].Addr ||
           memoryOperand(B, I) == memoryOperand(StoreBlock, StoreIndex)))
        return {&Op, nullptr};
      return {};
    }
    if (medReadsInputsWhole(Op))
      return {};
    if (Op.Output != *Value)
      continue;
    switch (Op.Opcode) {
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
      Masked = true;
      break;
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
      break;
    case NdOp::SUBBYTES:
      if (!Op.Inputs[1].isConst() || Op.Inputs[1].ConstVal)
        return {};
      break;
    default:
      return {};
    }
    Value = &Op.Inputs[0];
    if (Value->isConst() || Value->Size < Width)
      return {};
  }
  return {nullptr, Value};
}

// Recompiling an ordinary C mask update can shrink a dword read/write to
// a byte at a different address. Preserve both accesses, not an atomic RMW.
void preserveBitUpdate(MedBlock &B, size_t I,
                       llvm::function_ref<MedBlock *(int)> Block) {
  auto &Store = B.Ops[I];
  if (Store.Addr == InvalidVA || Store.PrologueSave ||
      Store.MemoryOrdering != NdMemoryOrdering::None ||
      Store.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return;
  const auto &Value = Store.Inputs[1];
  const auto Width = Value.Size;
  if (Value.isConst() || (Width != 2 && Width != 4 && Width != 8))
    return;
  bool Masked = false;
  auto Source = updateSource(B, I, &Value, B, I, Masked);
  if (Source.Read) {
    if (Masked)
      Source.Read->SourceObserved = Store.SourceObserved = true;
    return;
  }
  if (!Source.Incoming || B.Phis.empty() || !B.ExceptionalPreds.empty())
    return;
  // Some paths write the unchanged word and others set a bit, all with
  // one shared store. Prove every PHI arm before marking any load. Only
  // visit a predecessor tail if it feeds this join exclusively.
  auto Phi = llvm::find_if(
      B.Phis, [&](const PhiNode &P) { return P.Output == *Source.Incoming; });
  if (Phi == B.Phis.end() || Phi->ExceptionalEntry ||
      Phi->Args.size() != B.Preds.size())
    return;
  llvm::SmallVector<MedOp *, 4> Reads;
  for (const auto &[Id, Arg] : Phi->Args) {
    auto *Pred = Block(Id);
    if (Arg.isConst() || !Pred || Pred == &B || Pred->Succs.size() != 1 ||
        Pred->Succs.front() != B.Id || !Pred->ExceptionalSuccs.empty())
      return;
    size_t End = Pred->Ops.size();
    if (End && Pred->Ops.back().Opcode == NdOp::BRANCH)
      --End;
    auto Arm = updateSource(*Pred, End, &Arg, B, I, Masked);
    if (!Arm.Read)
      return;
    Reads.push_back(Arm.Read);
  }
  if (Masked && !Reads.empty()) {
    for (auto *Read : Reads)
      Read->SourceObserved = true;
    Store.SourceObserved = true;
  }
}

// Some drivers complete a posted write by reading a different device
// register before dropping the lock. The call kills the scratch register,
// not the access. Walk only to the preceding store or effect in this block.
MedOp *readbackBeforeCall(MedBlock &B, size_t I, const TargetRegInfo &TRI) {
  const auto &Call = B.Ops[I];
  MedOp *Read = nullptr;
  while (I) {
    auto &Op = B.Ops[--I];
    if (Op.Dead)
      continue;
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.PrologueSave || Op.ReturnAddressRead)
      return nullptr;
    if (Op.Opcode == NdOp::STORE)
      return Read && Op.NumInputs == 2 && Op.Inputs[1].Size == Read->Output.Size
                 ? Read
                 : nullptr;
    if (Op.Opcode != NdOp::LOAD) {
      if (medReadsInputsWhole(Op))
        return nullptr;
      continue;
    }
    if (Read) {
      // The device base may itself be reloaded after the store.
      if (Op.Output.Size != TRI.PointerSize)
        return nullptr;
      continue;
    }
    const auto &Copy = B.Ops[I + 1];
    if (Copy.Dead || Copy.Opcode != NdOp::COPY || Copy.Addr != Op.Addr ||
        Copy.NumInputs != 1 || Copy.Inputs[0] != Op.Output ||
        Copy.Output.Kind != MedVar::Reg || Copy.Output.Size != Op.Output.Size ||
        !callClobbersRegister(Call, Copy.Output.RegOff, Copy.Output.Size, TRI,
                              BinaryFormat::ELF))
      return nullptr;
    Read = &Op;
  }
  return nullptr;
}

// Only the actual predicate of the branch can protect a table record.
// In particular the unused flag computations from CMP do not count.
static MedOp *branchCompare(MedBlock &B) {
  if (B.Ops.empty() || B.Succs.size() != 2 || !B.ExceptionalSuccs.empty())
    return nullptr;
  const auto &Branch = B.Ops.back();
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2)
    return nullptr;
  const auto *Value = &Branch.Inputs[1];
  for (auto &Op : llvm::reverse(B.Ops)) {
    if (Op.Dead || Op.Output != *Value)
      continue;
    if (Op.Opcode == NdOp::BOOL_NOT && Op.NumInputs == 1) {
      Value = &Op.Inputs[0];
      continue;
    }
    return Op.NumInputs == 2 && Op.Output.Size == 1 &&
                   Op.Inputs[0].Size == Op.Inputs[1].Size
               ? &Op
               : nullptr;
  }
  return nullptr;
}

// Restoring a switch or inferring bounds from earlier tests can make a
// linked WARN disappear in the optimizer. Retain the *last comparison*,
// not a constant branch decision, a second read, or a manufactured edge.
void preserveWarnCompare(MedBlock &B, MedBlock &Pred) {
  auto *Cmp = branchCompare(B);
  if (!Cmp)
    return;
  const auto &Left = Cmp->Inputs[0];
  const auto &Right = Cmp->Inputs[1];
  const auto Rechecked = [&] {
    const auto *First = branchCompare(Pred);
    return First &&
           (First->Opcode == NdOp::INT_EQUAL ||
            First->Opcode == NdOp::INT_NOTEQUAL ||
            First->Opcode == NdOp::INT_LESS ||
            First->Opcode == NdOp::INT_LESSEQUAL) &&
           (First->Inputs[0] == Left || First->Inputs[1] == Left);
  };
  const auto DerivedFrom = [&](const MedVar &V, NdOp Kind) {
    const auto *Need = &V;
    for (const auto &Op : llvm::reverse(B.Ops)) {
      if (Op.Dead || Op.Output != *Need)
        continue;
      if (Op.Opcode == Kind)
        return true;
      if (Op.Opcode != NdOp::INT_ZEXT && Op.Opcode != NdOp::SUBBYTES &&
          !(Op.Opcode == NdOp::INT_AND && Op.Inputs[0] == Op.Inputs[1]))
        return false;
      Need = &Op.Inputs[0];
    }
    return false;
  };
  switch (Cmp->Opcode) {
  case NdOp::INT_EQUAL:
    // Narrow dispatch defaults and the all-ones queue sentinel.
    if (!Right.isConst() ||
        !((Left.Size == 1 && Rechecked()) ||
          (Left.Size == 2 && uint16_t(Right.ConstVal) == UINT16_MAX)))
      return;
    break;
  case NdOp::INT_LESS:
    // A second range bound or a length reconstructed by a shift.
    if (Left.Size != 4 || Right.isConst() ||
        (!Rechecked() && !DerivedFrom(Right, NdOp::INT_ASHR)))
      return;
    break;
  case NdOp::INT_SLESS:
    // Signed range check on the result of a conditional move.
    if (Left.Size != 4 || !Right.isConst() || Right.ConstVal ||
        !DerivedFrom(Left, NdOp::SELECT))
      return;
    break;
  default:
    return;
  }
  const auto Predicate = Cmp->Opcode;
  Cmp->Opcode = NdOp::INTRINSIC;
  Cmp->Inputs = {MedVar::makeConst(unsigned(Intrinsic::X86LinuxWarnCompare), 2),
                 Left, Right, MedVar::makeConst(unsigned(Predicate), 1)};
  Cmp->NumInputs = Cmp->Inputs.size();
}
} // namespace

bool publishesX86LinuxFrame(const BinaryImage &Image, const MedFunc &Func,
                            const MedOp &Store) {
  if (!Store.SourceObserved || !Image.X86LinuxSites || Func.SkippedSSA ||
      Func.Blocks.empty() || Store.Opcode != NdOp::STORE ||
      Store.NumInputs != 2)
    return false;
  // Copy propagation has replaced BP by the SP version it was set from.
  // Neither an address computed from BP nor SP at a similar depth suffices.
  const auto &Value = Store.Inputs[1];
  const unsigned Word = Image.getPointerSize();
  if (Value.Kind != MedVar::Reg || Value.RegOff != x86reg::RSP ||
      Value.Size != Word || Value.SSAVer <= 0)
    return false;

  // The decoded store itself must publish BP. In MOV r/m,reg the source
  // is ModRM.reg; REX.W must be set and REX.R clear (not R13).
  const bool Wide = Word == 8;
  const auto *P = Image.readVA(Store.Addr, Wide ? 3 : 2);
  if (!P || (Wide && (P[0] & 0xfc) != 0x48))
    return false;
  const auto *Mov = P + (Wide ? 1 : 0);
  if (Mov[0] != 0x89 || (Mov[1] & 0x38) != 0x28 || (Mov[1] & 0xc0) == 0xc0)
    return false;

  // Match the very same SSA value at the entry push of the incoming BP.
  // The compiler can schedule argument moves between the push and mov bp,sp.
  const auto &Ops = Func.Blocks.front().Ops;
  const auto Adjust = llvm::find_if(
      Ops, [](const MedOp &Op) { return !Op.Dead && Op.Opcode != NdOp::COPY; });
  if (Adjust == Ops.end() || Adjust->Opcode != NdOp::INT_SUB ||
      Adjust->Output != Value || !Adjust->Inputs[1].isConst() ||
      Adjust->Inputs[1].ConstVal != Word ||
      !isEntryLiveInValue(Func, Adjust->Inputs[0], x86reg::RSP))
    return false;
  const auto *Push = Image.readVA(Adjust->Addr, 1);
  return Push && *Push == 0x55;
}

void preserveX86LinuxObservations(MedFunc &Func, const BinaryImage &Image) {
  const Arch TheArch = Image.Arch;
  if (Func.SkippedSSA)
    return;
  llvm::DenseMap<int, MedBlock *> Sparse;
  auto block = [&](int Id) -> MedBlock * {
    if (static_cast<size_t>(Id) < Func.Blocks.size() &&
        Func.Blocks[Id].Id == Id)
      return &Func.Blocks[Id];
    if (Sparse.empty())
      for (auto &B : Func.Blocks)
        Sparse.try_emplace(B.Id, &B);
    return Sparse.lookup(Id);
  };
  // Direct-only x64 HighC need not run module-wide argument recovery.
  // Decide read observability here, after SSA and the local call bindings
  // common to both source routes. Only candidates need a demand graph.
  std::optional<PublishedBases> Bases;
  llvm::SmallVector<MedOp *, 2> Readbacks;
  size_t Count = 0;
  for (auto &B : Func.Blocks) {
    Count += B.Ops.size() + B.Phis.size();
    const bool CheckReadbacks = !Func.CallClobbers.empty() &&
                                B.ExceptionalPreds.empty() &&
                                B.ExceptionalSuccs.empty();
    for (size_t I = 0; I < B.Ops.size(); ++I) {
      auto &Op = B.Ops[I];
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::STORE) {
        preserveFieldStore(Image, Func, B, I, Bases);
        preserveBitUpdate(B, I, block);
      }
      if (!CheckReadbacks || Op.Opcode != NdOp::CALL || Op.Output.Size ||
          !Op.IntegerCallSignature)
        continue;
      if (auto *Read = readbackBeforeCall(B, I, getTargetRegInfo(TheArch)))
        Readbacks.push_back(Read);
    }
  }
  if (!Readbacks.empty()) {
    MedByteDemand Demand(getTargetRegInfo(TheArch), false);
    Demand.settle(Func, Count);
    for (auto *Read : Readbacks)
      if (!Demand.bytesRead(Read->Output))
        Read->SourceObserved = true;
  }

  // A volatile bit test may be checked again by BUG_ON or WARN_ON.
  // Keeping only the SSA value of the first test makes a reachable
  // assertion look contradictory. Preserve the two existing accesses;
  // do not manufacture a reload or change unrelated kernel loads.
  for (const auto &Exit : Func.Blocks) {
    const auto Site =
        llvm::find_if(Exit.Ops, [](const MedOp &Op) { return !Op.Dead; });
    if (Site == Exit.Ops.end() || Site->Opcode != NdOp::INTRINSIC ||
        !Site->NumInputs || !Site->Inputs[0].isConst())
      continue;
    const auto Kind = Site->Inputs[0].ConstVal;
    // A lockless reader need not call a lock helper at all. Require a
    // PAUSE backedge and a distinct retry edge comparing the same global
    // word with the exact SSA value tested by the polling loop.
    if (Kind == unsigned(Intrinsic::Pause) && Exit.Preds.size() == 1 &&
        Exit.Succs.size() == 1 && Exit.Preds.front() == Exit.Succs.front()) {
      auto *Header = block(Exit.Preds.front());
      if (!Header || !Header->ExceptionalPreds.empty())
        continue;
      auto Start = guardRead(*Header);
      if (!Start || Start->Compared || !Start->Pointer->isConst() ||
          Start->Load->Output.Size != sizeof(uint32_t))
        continue;
      for (int Id : Header->Preds) {
        auto *P = block(Id);
        if (!P || P == &Exit || P == Header)
          continue;
        auto Retry = guardRead(*P);
        if (Retry && Retry->Compared &&
            Retry->Compared->Size == Start->Load->Output.Size &&
            *Retry->Compared == Start->Load->Output &&
            *Retry->Pointer == *Start->Pointer) {
          Start->Load->SourceObserved = true;
          Retry->Load->SourceObserved = true;
        }
      }
      continue;
    }
    if (Kind != unsigned(Intrinsic::Ud2) &&
        Kind != unsigned(Intrinsic::X86LinuxWarn))
      continue;
    for (int Id : Exit.Preds) {
      auto *B = block(Id);
      if (!B || B->Preds.size() != 1 || !B->ExceptionalPreds.empty() ||
          B->isFunctionEntry(Func.Entry))
        continue;
      auto Second = guardRead(*B);
      if (!Second || Second->Pointer->isConst())
        continue;
      if (Second->Compared) {
        // A published self-link may be checked by WARN_ON(*link != link).
        // Forwarding the prior store would erase the fault and continuation.
        if (Kind == unsigned(Intrinsic::X86LinuxWarn) &&
            Second->Pointer->Size == Second->Compared->Size &&
            *Second->Compared == *Second->Pointer &&
            Second->Load->Output.Size == getTargetRegInfo(TheArch).PointerSize)
          Second->Load->SourceObserved = true;
        continue;
      }
      auto *P = block(B->Preds.front());
      if (!P || P == B)
        continue;
      auto First = guardRead(*P);
      if (!First || First->Compared ||
          First->Load->Addr == Second->Load->Addr ||
          First->Load->Output.Size != Second->Load->Output.Size ||
          First->Pointer->Size != Second->Pointer->Size ||
          First->Displacement != Second->Displacement ||
          *First->Pointer != *Second->Pointer)
        continue;
      First->Load->SourceObserved = true;
      Second->Load->SourceObserved = true;
    }
    if (Kind == unsigned(Intrinsic::X86LinuxWarn) && Exit.Preds.size() == 1) {
      auto *B = block(Exit.Preds.front());
      if (B && B->Preds.size() == 1 && B->ExceptionalPreds.empty())
        if (auto *Prev = block(B->Preds.front()))
          preserveWarnCompare(*B, *Prev);
    }
  }
}

// savesegment() defines a 16-bit selector. GCC may spill a 32-bit view of
// that scratch GPR and reload it across the mixed-mode call. Project only
// the dead padding of that spill, never the architectural MOV or the call.
bool X86LinuxCalls::foldEfiSelectorSpill(MedFunc &Func) const {
  if (Func.SkippedSSA || Func.AnalystStackFrame || !EfiThunk)
    return false;
  const auto Segment = [](const MedOp &Op, Intrinsic Id) {
    return Op.Opcode == NdOp::INTRINSIC && hasValidMedIntrinsicId(Op) &&
           Op.Inputs[0].ConstVal == unsigned(Id) && Op.NumInputs >= 2 &&
           Op.Inputs[1].isConst();
  };
  MedOp *Merge = nullptr, *Save = nullptr, *Reload = nullptr;
  MedEntryStackOffsets Offsets(Func, Arch::X64, BinaryFormat::ELF);
  std::optional<int64_t> Slot;
  size_t Count = 0;
  for (auto &B : Func.Blocks) {
    if (!B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty())
      return false;
    Count += B.Ops.size() + B.Phis.size();
    const MedOp *Read = nullptr;
    bool Called = false, Restored = false;
    for (size_t I = 0; I < B.Ops.size(); ++I) {
      auto &Op = B.Ops[I];
      if (Op.Dead)
        continue;
      if (Segment(Op, Intrinsic::ReadSegment)) {
        if (!Save && (Op.Inputs[1].ConstVal == 0 || Op.Inputs[1].ConstVal == 3))
          Read = &Op;
      } else if (Read && !Save && Op.Opcode == NdOp::STORE && I >= 2 &&
                 Op.NumInputs == 2 && Op.Inputs[1].Size == 4) {
        auto &M = B.Ops[I - 1];
        if (M.Opcode != NdOp::CONCAT || M.NumInputs != 2 ||
            M.Output.Kind != MedVar::Temp || M.Output != Op.Inputs[1] ||
            M.Inputs[1].Size != 2 || M.Inputs[1] != Read->Output)
          continue;
        // Do not alter a known high half, even when only the selector
        // is needed. Require an actual caller-clobbered register slice.
        const auto &Hi = B.Ops[I - 2];
        if (Hi.Opcode != NdOp::SUBBYTES || Hi.NumInputs != 2 ||
            Hi.Output != M.Inputs[0] || !immediate(Hi.Inputs[1], 2) ||
            Hi.Inputs[0].Kind != MedVar::Reg || Hi.Inputs[0].Size != 4 ||
            !llvm::any_of(Func.CallClobbers, [&](const MedCallClobber &C) {
              return C.Value == Hi.Inputs[0] && !C.PreservedPrefixSize;
            }))
          continue;
        Slot = Offsets.query(Op.Inputs[0]);
        if (!Slot || !isSourcePrivateFrameAccess(Func, Arch::X64,
                                                 BinaryFormat::ELF, *Slot, 4))
          return false;
        Merge = &M;
        Save = &Op;
      } else if (Read && Save && !Restored &&
                 (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
        if (Called || Op.Opcode != NdOp::CALL || !Op.NumInputs ||
            !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != EfiThunk ||
            !Op.IntegerCallSignature)
          return false;
        Called = true;
      } else if (Called && !Reload && Op.Opcode == NdOp::LOAD &&
                 Op.Output.Size == 4 && Offsets.query(Op.Inputs[0]) == Slot) {
        Reload = &Op;
      } else if (Called && Reload && Segment(Op, Intrinsic::WriteSegment) &&
                 Op.Inputs[1].ConstVal == Read->Inputs[1].ConstVal)
        Restored = true;
    }
    if (Read && Save && !Restored)
      return false;
  }
  if (!Reload)
    return false;

  // The save must be the only consumer of this merge. Reject overlapping
  // memory operations, address-taken copies and wider reload consumers.
  auto Escapes = [&](const MedVar &V) {
    if (V == Merge->Output)
      return true;
    if (V.isConst() || V.Size != 8)
      return false;
    const auto At = Offsets.query(V);
    return At && *At >= *Slot && *At < *Slot + 4;
  };
  for (const auto &Call : Func.CallInfos)
    if (llvm::any_of(Call.Args, Escapes))
      return false;
  for (const auto &B : Func.Blocks) {
    for (const auto &Phi : B.Phis)
      for (const auto &Arg : Phi.Args)
        if (Escapes(Arg.second))
          return false;
    for (const auto &Op : B.Ops) {
      const bool Memory = Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE;
      if (Memory) {
        if (&Op == Save || &Op == Reload) {
          if (Op.MemoryOrdering != NdMemoryOrdering::None ||
              Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
            return false;
          continue;
        }
        const auto At = Offsets.query(Op.Inputs[0]);
        const auto Bytes =
            Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
        if (At && *At < *Slot + 4 && *At > *Slot - Bytes)
          return false;
      }
      for (unsigned J = Memory; J < Op.NumInputs; ++J)
        if (Escapes(Op.Inputs[J]))
          return false;
    }
  }
  MedByteDemand Demand(getTargetRegInfo(Arch::X64), false);
  Demand.settle(Func, Count);
  if (Demand.bytesRead(Reload->Output) != medBytesOf(Merge->Inputs[1]))
    return false;
  Merge->Opcode = NdOp::INT_ZEXT;
  Merge->Inputs[0] = Merge->Inputs[1];
  Merge->NumInputs = 1;
  return true;
}

void foldX86LinuxUnreadMerges(MedFunc &Func, Arch TheArch) {
  if (Func.SkippedSSA || Func.FPReturnViaX87 || Func.ExplicitX87ReturnValue ||
      Func.ReturnsVectorRegister || !Func.MultiReturn.empty())
    return;
  llvm::SmallVector<MedOp *, 8> Merges;
  size_t Count = 0;
  for (auto &B : Func.Blocks) {
    if (!B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty())
      return;
    Count += B.Ops.size() + B.Phis.size();
    for (size_t I = 0; I < B.Ops.size(); ++I) {
      auto &Op = B.Ops[I];
      if (Op.Dead || Op.NumInputs != 2 || Op.Output.Kind != MedVar::Temp ||
          (Op.Output.Size != 4 && Op.Output.Size != 8) ||
          medReadsInputsWhole(Op))
        continue;
      // The high slice of a CONCAT can be defined well before the first
      // full-width read. Its position, not adjacency, proves which bytes
      // it contributes. Do not move or drop its defining operation.
      if (Op.Opcode == NdOp::CONCAT &&
          (Op.Inputs[1].Size == 1 || Op.Inputs[1].Size == 2) &&
          Op.Inputs[0].Size + Op.Inputs[1].Size == Op.Output.Size) {
        Merges.push_back(&Op);
        continue;
      }
      // SETcc is lifted as (word & ~255) | zext(condition).
      if (!I || Op.Opcode != NdOp::INT_OR ||
          Op.Inputs[1].Size != Op.Output.Size)
        continue;
      const auto &Hi = B.Ops[I - 1];
      const uint64_t Mask = Op.Output.Size == 8 ? ~uint64_t(255) : 0xffffff00;
      if (Hi.Opcode == NdOp::INT_AND && Hi.NumInputs == 2 &&
          Hi.Output.Kind == MedVar::Temp && Hi.Output.Size == Op.Output.Size &&
          Hi.Output == Op.Inputs[0] && immediate(Hi.Inputs[1], Mask))
        Merges.push_back(&Op);
    }
  }
  if (Merges.empty())
    return;
  MedByteDemand Demand(getTargetRegInfo(TheArch), false);
  Demand.settle(Func, Count);
  for (MedOp *Op : Merges) {
    const auto LowBytes = Op->Opcode == NdOp::CONCAT ? Op->Inputs[1].Size : 1;
    if (Demand.bytesRead(Op->Output) >> LowBytes)
      continue;
    Op->Opcode = Op->Opcode == NdOp::CONCAT ? NdOp::INT_ZEXT : NdOp::COPY;
    Op->Inputs[0] = Op->Inputs[1];
    Op->NumInputs = 1;
  }
}

} // namespace neverd
