//===- LinuxRoutineSignature.cpp - arm64 kernel source ABI ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared ABI placement for normal and fast arm64 kernel source views.
//===----------------------------------------------------------------------===//

#include "neverd/ir/AArch64/LinuxRoutineSignature.h"

#include "neverd/ir/SourceCallABI.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"

#include <string>
#include <utility>

namespace neverd {

std::optional<SourceFunctionTypeHint>
linuxKernelScalarSignature(const BinaryImage &Image, va_t Entry) {
  if (!Image.AArch64LinuxKernel || !Image.BytePatchRanges.empty())
    return std::nullopt;
  const auto &Forwarders = Image.AArch64LinuxKernel->ScalarForwarders;
  const auto Alias = llvm::lower_bound(
      Forwarders, Entry, [](const auto &F, va_t At) { return F.first < At; });
  if (Alias != Forwarders.end() && Alias->first == Entry)
    Entry = Alias->second;
  const auto &Defs = Image.AArch64LinuxKernel->ScalarDefinitions;
  const auto It = llvm::lower_bound(
      Defs, Entry, [](const auto &D, va_t At) { return D.first < At; });
  if (It == Defs.end() || It->first != Entry)
    return std::nullopt;
  const auto Scalar = [](types::BTFScalar S) {
    if (!S.Bytes)
      return NdType::makeVoid();
    if (S.Pointer)
      return NdType::makePtr(NdType::makeVoid());
    return NdType::makeInt(S.Bytes, S.Signed);
  };
  SourceCallTypeHint Call;
  Call.Signature.ReturnType = Scalar(It->second.Result);
  for (const auto &Arg : It->second.Parameters)
    Call.Signature.Parameters.push_back({Arg.Name, Scalar(Arg.Type)});
  std::string Error;
  if (!assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error))
    return std::nullopt;
  return std::move(Call.Signature);
}

bool linuxKernelSignatureIsCurrent(const BinaryImage &Image, va_t Entry,
                                   AArch64LinuxRoutineABI ABI) {
  if (ABI == AArch64LinuxRoutineABI::SyscallWrapper)
    return Image.BytePatchRanges.empty();
  return !Image.functionHasBytePatch(Entry);
}

std::optional<SourceFunctionTypeHint>
linuxKernelRoutineSignature(AArch64LinuxRoutineABI ABI) {
  if (aarch64LinuxSVEContext(ABI) ||
      ABI == AArch64LinuxRoutineABI::CPUIdlePoll ||
      ABI == AArch64LinuxRoutineABI::LockRelease ||
      ABI == AArch64LinuxRoutineABI::RCUEnterCommon)
    return std::nullopt;
  SourceCallTypeHint Call;
  auto &Hint = Call.Signature;
  const auto Word = NdType::makeInt(8, false);
  const auto U32 = NdType::makeInt(4, false);
  if (ABI == AArch64LinuxRoutineABI::CRC32) {
    Hint.ReturnType = U32;
    Hint.Parameters = {{"crc", U32},
                       {"buf", NdType::makePtr(NdType::makeInt(1, false))},
                       {"len", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::PageTableEntry) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"pte", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::KASANAccess ||
             ABI == AArch64LinuxRoutineABI::KASANRange) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"addr", Word}};
    if (ABI == AArch64LinuxRoutineABI::KASANRange)
      Hint.Parameters.push_back({"size", Word});
  } else if (ABI == AArch64LinuxRoutineABI::RawSpinLock ||
             ABI == AArch64LinuxRoutineABI::RawSpinLockIRQSave ||
             ABI == AArch64LinuxRoutineABI::RawSpinUnlockIRQRestore) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::RawSpinLockIRQSave
                          ? Word
                          : NdType::makeVoid();
    Hint.Parameters = {
        {"lock", NdType::makePtr(NdType::makeNamedRecord("raw_spinlock"))}};
    if (ABI == AArch64LinuxRoutineABI::RawSpinUnlockIRQRestore)
      Hint.Parameters.push_back({"flags", Word});
  } else if (ABI == AArch64LinuxRoutineABI::PendingWakeups) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"arg", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::WarnSlowpathNull) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"file", NdType::makePtr(NdType::makeInt(1, true))},
                       {"line", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::WorkerWakingUp) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"task", NdType::makePtr(NdType::makeNamedRecord("task_struct"))},
        {"cpu", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::WALTClock) {
    Hint.ReturnType = Word;
  } else if (ABI == AArch64LinuxRoutineABI::KernelTime) {
    Hint.ReturnType = NdType::makeInt(8, true);
  } else if (ABI == AArch64LinuxRoutineABI::AtomicFetch ||
             ABI == AArch64LinuxRoutineABI::AtomicFetch64) {
    Hint.ReturnType = NdType::makeInt(
        ABI == AArch64LinuxRoutineABI::AtomicFetch64 ? 8 : 4, true);
    Hint.Parameters = {{"value", Hint.ReturnType}, {"ptr", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::MemoryCopy ||
             ABI == AArch64LinuxRoutineABI::StringWrite ||
             ABI == AArch64LinuxRoutineABI::BoundedStringWrite) {
    Hint.ReturnType = NdType::makePtr();
    Hint.Parameters = {{"dest", NdType::makePtr()}, {"src", NdType::makePtr()}};
    if (ABI != AArch64LinuxRoutineABI::StringWrite)
      Hint.Parameters.push_back({"count", Word});
  } else if (ABI == AArch64LinuxRoutineABI::MemorySet ||
             ABI == AArch64LinuxRoutineABI::MemorySet16 ||
             ABI == AArch64LinuxRoutineABI::MemorySet32 ||
             ABI == AArch64LinuxRoutineABI::MemorySet64) {
    const auto Value =
        ABI == AArch64LinuxRoutineABI::MemorySet16   ? NdType::makeInt(2, false)
        : ABI == AArch64LinuxRoutineABI::MemorySet32 ? U32
        : ABI == AArch64LinuxRoutineABI::MemorySet64 ? Word
                                                     : NdType::makeInt(4, true);
    Hint.ReturnType = NdType::makePtr();
    Hint.Parameters = {
        {"dest", NdType::makePtr()}, {"value", Value}, {"count", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::ClearPage) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"to", NdType::makePtr()}};
  } else if (ABI == AArch64LinuxRoutineABI::CopyPage ||
             ABI == AArch64LinuxRoutineABI::CopyHighPage ||
             ABI == AArch64LinuxRoutineABI::CopyUserHighPage) {
    Hint.ReturnType = NdType::makeVoid();
    const auto Page = ABI == AArch64LinuxRoutineABI::CopyPage
                          ? NdType::makePtr()
                          : NdType::makePtr(NdType::makeNamedRecord("page"));
    Hint.Parameters = {{"to", Page}, {"from", Page}};
    if (ABI == AArch64LinuxRoutineABI::CopyUserHighPage) {
      Hint.Parameters.push_back({"vaddr", Word});
      Hint.Parameters.push_back(
          {"vma", NdType::makePtr(NdType::makeNamedRecord("vm_area_struct"))});
    }
  } else if (ABI == AArch64LinuxRoutineABI::SwitchMemoryContext ||
             ABI == AArch64LinuxRoutineABI::SwitchMemoryContextCPU) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"mm", NdType::makePtr(NdType::makeNamedRecord("mm_struct"))}};
    if (ABI == AArch64LinuxRoutineABI::SwitchMemoryContextCPU)
      Hint.Parameters.push_back({"cpu", U32});
  } else if (ABI == AArch64LinuxRoutineABI::ApplyAlternatives) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"region", NdType::makePtr()},
                       {"is_module", NdType::makeInt(1, false)},
                       {"feature_mask", NdType::makePtr(Word)}};
  } else if (ABI == AArch64LinuxRoutineABI::TaskContextSwitch) {
    const auto Task = NdType::makePtr(NdType::makeNamedRecord("task_struct"));
    Hint.ReturnType = Task;
    Hint.Parameters = {{"prev", Task}, {"next", Task}};
  } else if (ABI == AArch64LinuxRoutineABI::SuspendEnter) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"state", NdType::makePtr(NdType::makeNamedRecord(
                                     "sleep_stack_data"))}};
  } else if (ABI == AArch64LinuxRoutineABI::BootModeInit) {
    Hint.ReturnType = U32;
  } else if (ABI == AArch64LinuxRoutineABI::FinishTaskSwitch ||
             ABI == AArch64LinuxRoutineABI::FinishTaskSwitchWithRQ) {
    const auto RQ = NdType::makePtr(NdType::makeNamedRecord("rq"));
    Hint.ReturnType = RQ;
    if (ABI == AArch64LinuxRoutineABI::FinishTaskSwitchWithRQ) {
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters.push_back({"rq", RQ});
    }
    Hint.Parameters.push_back(
        {"prev", NdType::makePtr(NdType::makeNamedRecord("task_struct"))});
  } else if (ABI == AArch64LinuxRoutineABI::CPUIdleSelect ||
             ABI == AArch64LinuxRoutineABI::CPUIdleSelectLegacy) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {
        {"drv", NdType::makePtr(NdType::makeNamedRecord("cpuidle_driver"))},
        {"dev", NdType::makePtr(NdType::makeNamedRecord("cpuidle_device"))}};
    // From 4.17 the governor can update the caller's stop_tick byte via x2.
    if (ABI == AArch64LinuxRoutineABI::CPUIdleSelect)
      Hint.Parameters.push_back(
          {"stop_tick", NdType::makePtr(NdType::makeInt(1, false))});
  } else if (ABI == AArch64LinuxRoutineABI::HRTimerCancel) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {
        {"timer", NdType::makePtr(NdType::makeNamedRecord("hrtimer"))}};
  } else if (ABI == AArch64LinuxRoutineABI::RCUNoteContextSwitch ||
             ABI == AArch64LinuxRoutineABI::SchedulePreempt) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"preempt", NdType::makeInt(1, false)}};
  } else if (ABI == AArch64LinuxRoutineABI::Schedule ||
             ABI == AArch64LinuxRoutineABI::ScheduleSignedMode) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"sched_mode", ABI == AArch64LinuxRoutineABI::Schedule
                                          ? U32
                                          : NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::RCUContextSwitchCPU) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"cpu", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::FlushSMPCallQueuePrivate) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"warn_cpu_offline", NdType::makeInt(1, false)}};
  } else if (aarch64LinuxFormatPrefix(ABI)) {
    // The format determines each call's variable tail, not the entry.
    return std::nullopt;
  } else if (ABI == AArch64LinuxRoutineABI::TLBRemoveTable) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"tlb", NdType::makePtr(NdType::makeNamedRecord("mmu_gather"))},
        {"table", NdType::makePtr(NdType::makeVoid())}};
  } else if (ABI == AArch64LinuxRoutineABI::GetSafePage) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"gfp_mask", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::MoveHugePMD) {
    const auto PMD = NdType::makePtr(NdType::makeVoid());
    Hint.ReturnType = NdType::makeInt(1, false);
    Hint.Parameters = {
        {"vma", NdType::makePtr(NdType::makeNamedRecord("vm_area_struct"))},
        {"old_addr", Word},
        {"new_addr", Word},
        {"old_pmd", PMD},
        {"new_pmd", PMD}};
  } else if (ABI == AArch64LinuxRoutineABI::ListAddCheck ||
             ABI == AArch64LinuxRoutineABI::ListDeleteCheck) {
    const auto Node = NdType::makePtr(NdType::makeNamedRecord("list_head"));
    Hint.ReturnType = NdType::makeInt(1, false);
    Hint.Parameters = {{"entry", Node}};
    if (ABI == AArch64LinuxRoutineABI::ListAddCheck) {
      Hint.Parameters.push_back({"prev", Node});
      Hint.Parameters.push_back({"next", Node});
    }
  } else if (ABI == AArch64LinuxRoutineABI::FortifyPanicSizes) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"reason", NdType::makeInt(1, false)}, {"avail", Word}, {"size", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::FortifyPanic) {
    auto Character = NdType::makeInt(1, false);
    Character->SourceName = "char";
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"name", NdType::makePtr(Character)}};
  } else if (ABI == AArch64LinuxRoutineABI::TraceCPUIdle) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"state", U32}, {"cpu_id", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::IntFunction ||
             ABI == AArch64LinuxRoutineABI::UnsignedFunction) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::IntFunction
                          ? NdType::makeInt(4, true)
                          : U32;
  } else if (ABI == AArch64LinuxRoutineABI::AllocatePages) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"gfp_mask", U32}, {"order", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::PSCICpuSuspendEnter) {
    Hint.ReturnType = NdType::makeInt(4, true);
    Hint.Parameters = {{"state", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMHypMappings) {
    Hint.ReturnType = NdType::makeInt(4, true);
    const auto Pointer = NdType::makePtr();
    Hint.Parameters = {{"from", Pointer}, {"to", Pointer}, {"prot", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::KVMTimerReadSysreg ||
             ABI == AArch64LinuxRoutineABI::KVMTimerWriteSysreg) {
    const auto VCPU = NdType::makePtr(NdType::makeNamedRecord("kvm_vcpu"));
    Hint.Parameters = {{"vcpu", VCPU}, {"tmr", U32}, {"treg", U32}};
    if (ABI == AArch64LinuxRoutineABI::KVMTimerWriteSysreg) {
      Hint.ReturnType = NdType::makeVoid();
      Hint.Parameters.push_back({"val", Word});
    } else {
      Hint.ReturnType = Word;
    }
  } else if (ABI == AArch64LinuxRoutineABI::SmcccQuirk) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"a0", Word},
        {"a1", Word},
        {"a2", Word},
        {"a3", Word},
        {"a4", Word},
        {"a5", Word},
        {"a6", Word},
        {"a7", Word},
        {"res", NdType::makePtr(NdType::makeNamedRecord("arm_smccc_res"))},
        {"quirk", NdType::makePtr(NdType::makeNamedRecord("arm_smccc_quirk"))}};
  } else if (ABI == AArch64LinuxRoutineABI::NotifySegfault) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"addr", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::SyscallWrapper) {
    // Even zero-argument system calls receive the saved register frame.
    Hint.ReturnType = NdType::makeInt(8, true);
    Hint.Parameters = {
        {"regs", NdType::makePtr(NdType::makeNamedRecord("pt_regs"))}};
  } else if (ABI == AArch64LinuxRoutineABI::NotifyResume) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {
        {"regs", NdType::makePtr(NdType::makeNamedRecord("pt_regs"))},
        {"thread_flags", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::LogicalCPUMap) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"cpu", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::FeatureRegister) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"id", U32}};
  } else if (ABI == AArch64LinuxRoutineABI::SpectreBHBLoops) {
    Hint.ReturnType = NdType::makeInt(1, false);
    Hint.Parameters = {{"scope", NdType::makeInt(4, true)}};
  } else if (ABI == AArch64LinuxRoutineABI::SpectreBHBHasFirmwareMitigation) {
    Hint.ReturnType = NdType::makeInt(1, false);
  } else if (ABI == AArch64LinuxRoutineABI::SmcccSVECheck) {
    Hint.ReturnType = Word;
    Hint.Parameters = {{"function_id", Word}};
  } else if (ABI == AArch64LinuxRoutineABI::SCMIReadHeader) {
    Hint.ReturnType = U32;
    Hint.Parameters = {
        {"shmem", NdType::makePtr(NdType::makeNamedRecord("scmi_shared_mem"))}};
  } else if (ABI == AArch64LinuxRoutineABI::CFISlowPath ||
             ABI == AArch64LinuxRoutineABI::CFISlowPathDiagnostic) {
    Hint.ReturnType = NdType::makeVoid();
    Hint.Parameters = {{"type_id", Word}, {"target", NdType::makePtr()}};
    if (ABI == AArch64LinuxRoutineABI::CFISlowPathDiagnostic)
      Hint.Parameters.push_back({"diag", NdType::makePtr()});
  } else if (ABI == AArch64LinuxRoutineABI::KVMGuestEntry ||
             ABI == AArch64LinuxRoutineABI::KVMLoadFPSIMD ||
             ABI == AArch64LinuxRoutineABI::KVMSkipInstruction32 ||
             ABI == AArch64LinuxRoutineABI::KVMVCPUOperation ||
             ABI == AArch64LinuxRoutineABI::KVMTimerMap) {
    Hint.ReturnType = ABI == AArch64LinuxRoutineABI::KVMGuestEntry ? Word
                      : ABI == AArch64LinuxRoutineABI::KVMLoadFPSIMD
                          ? NdType::makeInt(1, false)
                          : NdType::makeVoid();
    Hint.Parameters = {
        {"vcpu", NdType::makePtr(NdType::makeNamedRecord("kvm_vcpu"))}};
    if (ABI == AArch64LinuxRoutineABI::KVMTimerMap)
      Hint.Parameters.push_back(
          {"map", NdType::makePtr(NdType::makeNamedRecord("timer_map"))});
  } else if (ABI == AArch64LinuxRoutineABI::EFIRuntimeWrapper) {
    // Its physical entry takes the EFI argument registers, including the
    // variadic suffix. Keep ordinary variadic call analysis for that suffix.
    return std::nullopt;
  } else if (ABI == AArch64LinuxRoutineABI::TailBranchContinuation ||
             ABI == AArch64LinuxRoutineABI::MachineContinuation ||
             ABI == AArch64LinuxRoutineABI::UserReturnWork ||
             ABI == AArch64LinuxRoutineABI::ExceptionTrampoline ||
             ABI == AArch64LinuxRoutineABI::KVMCPUReinit ||
             ABI == AArch64LinuxRoutineABI::NoReturnVoidFunction ||
             ABI == AArch64LinuxRoutineABI::FlushSMPCallQueue ||
             ABI == AArch64LinuxRoutineABI::VoidFunction) {
    Hint.ReturnType = NdType::makeVoid();
  } else if (ABI == AArch64LinuxRoutineABI::FPSIMDContext ||
             ABI == AArch64LinuxRoutineABI::SuspendRegisters ||
             ABI == AArch64LinuxRoutineABI::UserAccessOverride ||
             ABI == AArch64LinuxRoutineABI::EnableSpectreV4) {
    Hint.ReturnType = NdType::makeVoid();
    const char *Record =
        ABI == AArch64LinuxRoutineABI::FPSIMDContext      ? "user_fpsimd_state"
        : ABI == AArch64LinuxRoutineABI::SuspendRegisters ? "cpu_suspend_ctx"
        : ABI == AArch64LinuxRoutineABI::UserAccessOverride
            ? "task_struct"
            : "arm64_cpu_capabilities";
    Hint.Parameters = {
        {"state", NdType::makePtr(NdType::makeNamedRecord(Record))}};
  } else if (ABI == AArch64LinuxRoutineABI::CopyToUserPage) {
    Hint.ReturnType = NdType::makeVoid();
    const auto ByteAddress = NdType::makePtr(NdType::makeVoid());
    Hint.Parameters = {
        {"vma", NdType::makePtr(NdType::makeNamedRecord("vm_area_struct"))},
        {"page", NdType::makePtr(NdType::makeNamedRecord("page"))},
        {"uaddr", Word},
        {"dst", ByteAddress},
        {"src", ByteAddress},
        {"len", Word}};
  } else {
    const bool Signed32 = ABI == AArch64LinuxRoutineABI::RangeReturnsInt;
    const bool Signed64 = ABI == AArch64LinuxRoutineABI::RangeReturnsLong;
    Hint.ReturnType = Signed32 || Signed64
                          ? NdType::makeInt(Signed32 ? 4 : 8, true)
                          : NdType::makeVoid();
    const bool Range =
        Signed32 || Signed64 || ABI == AArch64LinuxRoutineABI::StartAndEnd;
    Hint.Parameters = {{Range ? "start" : "addr",
                        Range ? Word : NdType::makePtr(NdType::makeVoid())},
                       {Range ? "end" : "size", Word}};
    if (ABI == AArch64LinuxRoutineABI::DMAWithDirection)
      Hint.Parameters.push_back({"direction", U32});
  }
  std::string Error;
  if (!assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error))
    return std::nullopt;
  return std::move(Hint);
}

} // namespace neverd
