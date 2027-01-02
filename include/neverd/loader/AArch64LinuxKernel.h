//===- AArch64LinuxKernel.h - arm64 Linux Image metadata -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Describes the verified arm64 Linux patch sites and cache routine contracts.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXKERNEL_H
#define NEVERD_LOADER_AARCH64LINUXKERNEL_H

#include "neverd/Common.h"
#include "neverd/types/BTFTypeImport.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringRef.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

struct BinaryImage;
namespace linux_arm64 {
struct KernelTextNames;
} // namespace linux_arm64

/// A callback record keeps the CPU capability in the lower 15 bits.
inline constexpr uint16_t kAArch64LinuxAlternativeCallback = 1u << 15;
/// ALTERNATIVE_CB(..., ARM64_ALWAYS_SYSTEM, callback).
inline constexpr uint16_t kAArch64LinuxAlwaysCallback =
    kAArch64LinuxAlternativeCallback | 1;

constexpr bool isAArch64LinuxAlternativeCapability(uint64_t Value) {
  return Value < kAArch64LinuxAlternativeCallback;
}

/// The op0:op1:CRn:CRm:op2 field of MRS Xt, TPIDR_EL1.
inline constexpr uint16_t kAArch64LinuxPerCPUField = 0xc684;

/// Legacy callbacks encode ARM64_NCAPS, proven from the enclosing table.
constexpr bool isAArch64LinuxHypVACapability(uint64_t Value) {
  return Value == kAArch64LinuxAlwaysCallback ||
         (Value > 1 && isAArch64LinuxAlternativeCapability(Value));
}

struct AArch64LinuxAlternative {
  va_t Site;
  va_t Replacement;
  va_t DirectTarget = InvalidVA;
  size_t CodeOffset = 0;
  uint16_t Capability;
  uint8_t Size;
  bool BranchWhenApplied = false;
  bool ReplacementNops = false;
  /// Neither arm contains a control transfer, including internal branches.
  bool StraightLine = false;
  /// The original first instruction falls through and the replacement
  /// has no control transfer. It rejoins immediately after the patch.
  bool LinearReplacement = false;

  va_t continuation() const { return Site + Size; }
  bool containsReplacement(va_t Address) const {
    return Address - Replacement < Size;
  }
};

struct AArch64LinuxAlternativeTransfer {
  va_t Site;
  va_t Instruction;
  va_t Target;
  bool IsCall;
};

struct AArch64LinuxJumpLabel {
  va_t Site;
  va_t Target;
  va_t KeyAndFlags;
  va_t Record;
  bool InitiallyTaken;
};

/// Both displacements in an arm64 exception entry are relative to their
/// own field. Keep the record address for invalidation after byte edits.
struct AArch64LinuxExceptionSite {
  enum Kind { Legacy, Typed, KVM };
  va_t PC, Fixup, Record;
  Kind Format;
  uint16_t Type = 0, Data = 0;

  unsigned size() const { return Format == Typed ? 12 : 8; }
  bool isKVMTranslation(const BinaryImage &Image) const;
};

/// Source contracts of named arm64 Linux routines.
enum class AArch64LinuxRoutineABI {
  AddressAndSize,
  StartAndEnd,
  DMAWithDirection,
  CRC32,
  RangeReturnsInt,
  RangeReturnsLong,
  ClearUser,
  CopyUser,
  PageTableEntry,
  PageTableInstall,
  PageTagSync,
  CopyToUserPage,
  ClearPage,
  CopyPage,
  CopyHighPage,
  CopyUserHighPage,
  SwitchMemoryContext,
  ApplyAlternatives,
  FPSIMDContext,
  TaskContextSwitch,
  SuspendEnter,
  SuspendRegisters,
  TailBranchContinuation,
  MachineContinuation,
  UserReturnWork,
  ExceptionTrampoline,
  BootModeInit,
  BootModeInitFlags,
  BootModeInitMMU,
  KVMHostExit,
  KVMHostEnter,
  KVMHostAbort,
  KVMIOMMUHostDABT,
  KVMGuestFault,
  KVMAddressTranslation,
  SmcccQuirk,
  KVMGuestEntry,
  KVMLoadFPSIMD,
  KVMSkipInstruction32,
  EFIRuntimeWrapper,
  VoidFunction,
  IntFunction,
  UnsignedFunction,
  AllocatePages,
  NotifySegfault,
  NotifyResume,
  LogicalCPUMap,
  FeatureRegister,
  SpectreBHBLoops,
  SCMIReadHeader,
  CFISlowPath,
  CFISlowPathDiagnostic,
  UserAccessOverride,
  EnableSpectreV4,
  PSCICpuSuspendEnter,
  KVMVCPUOperation,
  KVMTimerMap,
  KVMHypMappings,
  KVMTimerReadSysreg,
  KVMTimerWriteSysreg,
  KVMCPUReinit,
  CPUIdlePoll,
  TraceCPUIdle,
  SmcccSVECheck,
  SpectreBHBHasFirmwareMitigation,
  NoReturnVoidFunction,
  HRTimerCancel,
  RCUNoteContextSwitch,
  FortifyPanic,
  FinishTaskSwitch,
  FlushSMPCallQueue,
  CPUIdleSelect,
  FortifyPanicSizes,
  TLBRemoveTable,
  GetSafePage,
  MoveHugePMD,
  ListAddCheck,
  ListDeleteCheck,
  MemoryCopy,
  MemorySet,
  SwitchMemoryContextCPU,
  CPUIdleSelectLegacy,
  Schedule,
  SchedulePreempt,
  ScheduleSignedMode,
  FlushSMPCallQueuePrivate,
  WarnSlowpathFormat,
  WarnSlowpathFormatTaint,
  Printk,
  Panic,
  RCUEnterCommon,
  LockRelease,
  RawSpinLock,
  RawSpinLockIRQSave,
  RawSpinUnlockIRQRestore,
  RCUContextSwitchCPU,
  FinishTaskSwitchWithRQ,
  KASANAccess,
  KASANRange,
  PendingWakeups,
  RCUPrepareForIdle,
  KernelTime,
  WALTClock,
  WorkerWakingUp,
  WarnSlowpathNull,
  AtomicFetch,
  AtomicFetch64,
  SyscallWrapper,
  StringWrite,
  BoundedStringWrite,
  MemorySet16,
  MemorySet32,
  MemorySet64,
  // Candidates only. The source declaration needs the full physical bank.
  SVEContext,
  SVEGuestWithFFR,
  WarnPrintk,
  FileIoctl,
  CheckClassChanging,
  KillFAsync,
  KillFAsyncRCU,
  MTEPageClear,
  MTEPageCopy,
  MTEPageStorage,
  SmcccRegisterPair,
  ExceptionFrame,
  ExceptionVectors,
  SDEICompleteResume,
  KVMHostPanic,
  KVMForwardSMC,
  RCUQuiescentState,
  GFPZone,
  NodePageAllocation,
  EFIEnterKernel,
  EFIEnterKernelMMU,
  RandomInitEarly,
  EFIPrimaryOffset,
  AllocateZeroedPage,
  FtraceDump,
  BoolFunction,
  WordFunction,
  KVMHypInitProtection,
  CFICheckFail,
  CFIFailureHandler,
  CFIFailureReport,
  KVMDebugSwitch,
  KVMVCPURun,
  KVMVCPUHandler,
  KVMVGICv3State,
  DelayCycles,
  PerCPUAllocationDump,
  KVMVGICPut,
  KVMVGICv4Put,
  KVMVGICv4Load,
  KVMTimerState,
  KVMVPEResident,
  KVMVPENonResident,
  KVMArchVCPULoad,
  KVMVCPUBlock,
  KVMVGICv3SetLR,
  KVMVCPUCheckBlock,
  FinishRCUWait,
  KVMInit,
  KVMSwitchParams,
  KVMSwitchPGD,
  ContextTrackingTransition,
  ContextTrackingState,
  KPTIRemap,
  KPTIRemapWithPTE,
  KVMHostStage2Memattr,
  CopyUserString,
  UserStringLength,
  IOMAPFinishIOEnds,
  BootTimeTimespec,
  TCPTasklet,
  TCPTaskletData,
  SocketFree,
  WorkCallback,
  DRMModeSetInit,
  DRMModeSetContext,
  FilemapRemoveFolio,
  F2FSDecompressStep,
  FindVirtZone,
  GF128TableMultiply,
  PolyvalMultiply,
  GHashUpdate,
  DummyKeyIdentifier,
  DummyKeyIdentifierStatus,
  PIParseCommandLine,
  KVMGuestSMCCC,
  FreeUnrefPage,
  FreePageOrder,
  FreePagesOK,
  FreePagesCore,
  KVMIOMMUIdmap,
  KVMIOMMUIdmapStatus,
  KVMIOMMUIdmapComplete,
  BinderDebug,
  CFICheck,
  NAPIDisable,
  TickCancelSchedTimer,
  PerfClockEvent,
  PerfClockEventAdd,
  EnableMTE,
  StaticKeyUpdate,
  AuditSyscallExit,
  CollectSignal,
  AddSITEntry,
  TimerCheckWorkaround,
  CheckUsemapSection,
  SetSMPIpiRange,
  OptionalCPU,
  KernelNEON,
  ArmPMUFreeIRQ,
  ArmPMUFreeIRQWithBank,
  DRMGTFModeComplex,
  KVMArchInit,
  KVMInitStatus,
  IRQModifyStatus,
  MgmtDeviceFound,
  MgmtDeviceFoundWithInstant,
  DeviceLog,
  KeyLink,
  WakeIRQInsert,
  KVMHypExecMappings,
  KVMHypIOMappings,
  KVMHypPrivateMapping,
  LockClassInit,
  FrequencyConstraintsInit,
  DeviceQoSAllocate,
  OptionalTracePointer,
  SparseInitNode,
  SparseBufferInit,
  SparseBufferFree,
  SparseBufferAlloc,
  GetResourceUsage,
  FreeAllocation,
  UFSHPBDestroyLU,
  PCIFixupDevice,
  PCIFixupDebugStart,
  PCIFixupDebugReport,
  DebugRegisterRead,
  DebugRegisterWrite,
  EFIRuntimeWork,
  NullaryVoidHook,
  EFISaveFlags,
  EFICheckFlags,
  EFIReboot,
  EFIResetSystem,
  CPUIdleReflect,
  TickUserMode,
  AccountProcessTick,
  RaiseSoftIRQ,
  TimerMigrationCheck,
  RateLimit,
  BreakHookDispatch,
  SysInstrDispatch,
  IRQChipWord,
  IRQChipGetState,
  IRQChipSetState,
  IRQGetState,
  IRQSetState,
  TProxyTimeWait4,
  TProxyTimeWait6,
  TProxyGetSock4,
  TProxyGetSock6,
  InetLookupListener,
  Inet6LookupListener,
  InetLookupEstablished,
  Inet6LookupEstablished,
  VGICSetPhysState,
  VGICGetPhysLineLevel,
  AllocateExactPages,
  FreeExactPages,
  DRMPrivateObjectInit,
  KVMDestroyHypVM,
  KVMGuestInitHook,
  KVMHostDonateGuestSGList,
  KVMIOMMUInitHyp,
  KVMStage2Map,
  KVMStage2Unmap,
  KVMStage2Split,
  SVELoadFromFPSIMD,
  SetVectorQuads,
  SVEStatePair,
  SVESaveFFR,
  SVELoadFFR,
  SVELoadQuads,
  SVEFlushFFR,
  SMEStateZT,
  Poly1305Init,
  Poly1305Blocks,
  Poly1305Emit,
  Poly1305BlocksNeon,
  KVMTimerShouldFire,
  KVMTimerUpdateIRQ,
  KVMVGICMapActive,
  KVMTraceHostHCall,
  KVMTraceHostHCallID,
  KVMTraceReserveEntry,
  KVMPSCIRelay,
  KVMPSCIRelayID,
  KVMPSCIHandler,
  KVMPSCICPUOn,
  KVMPSCICall,
  KVMModuleLoad,
  KVMModuleLoadToken,
  KVMModuleUnmap,
  GunyahMsgSend,
  GunyahMsgRecv,
  GunyahRMCall,
  KVMModuleUnmapFixed,
  KVMModuleAllocDirect,
  VmallocToPFN,
  LogReadMMIO,
  LogPostReadMMIO,
  LogWriteMMIO,
  LogPostWriteMMIO,
  AuditSyscallEntry,
  TimekeepingRead,
  TimekeepingClockRead,
  SVEProbeVQs,
  CurrentAllocFlags,
  StaticKeyCount,
  PageFragCacheRefill,
  // Complete KVM transfers use a pointer to FFR and the FPSR/FPCR pair.
  SVEHypStatePair,
  SVEHypSaveFFR,
  SVEHypRestoreFFR
};

constexpr bool aarch64LinuxMMIOTrace(AArch64LinuxRoutineABI ABI) {
  using Kind = AArch64LinuxRoutineABI;
  return ABI == Kind::LogReadMMIO || ABI == Kind::LogPostReadMMIO ||
         ABI == Kind::LogWriteMMIO || ABI == Kind::LogPostWriteMMIO;
}

constexpr bool aarch64LinuxTProxy(AArch64LinuxRoutineABI ABI) {
  using Kind = AArch64LinuxRoutineABI;
  return ABI == Kind::TProxyTimeWait4 || ABI == Kind::TProxyTimeWait6 ||
         ABI == Kind::TProxyGetSock4 || ABI == Kind::TProxyGetSock6;
}

constexpr bool aarch64LinuxInetListener(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::InetLookupListener ||
         ABI == AArch64LinuxRoutineABI::Inet6LookupListener;
}

constexpr bool aarch64LinuxInetLookup(AArch64LinuxRoutineABI ABI) {
  return aarch64LinuxInetListener(ABI) ||
         ABI == AArch64LinuxRoutineABI::InetLookupEstablished ||
         ABI == AArch64LinuxRoutineABI::Inet6LookupEstablished;
}

constexpr bool aarch64LinuxESRDispatch(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::BreakHookDispatch ||
         ABI == AArch64LinuxRoutineABI::SysInstrDispatch;
}

constexpr bool aarch64LinuxIRQDispatch(AArch64LinuxRoutineABI ABI) {
  using Kind = AArch64LinuxRoutineABI;
  return ABI == Kind::IRQChipWord || ABI == Kind::IRQChipGetState ||
         ABI == Kind::IRQChipSetState || ABI == Kind::IRQGetState ||
         ABI == Kind::IRQSetState;
}

/// Routines whose indirect call has a checked, source-level signature.
constexpr bool aarch64LinuxGuardedCallback(AArch64LinuxRoutineABI ABI) {
  return aarch64LinuxESRDispatch(ABI) || aarch64LinuxIRQDispatch(ABI) ||
         ABI == AArch64LinuxRoutineABI::PSCICpuSuspendEnter ||
         ABI == AArch64LinuxRoutineABI::ArmPMUFreeIRQ ||
         ABI == AArch64LinuxRoutineABI::PCIFixupDevice ||
         ABI == AArch64LinuxRoutineABI::CPUIdleReflect ||
         ABI == AArch64LinuxRoutineABI::EFIReboot ||
         ABI == AArch64LinuxRoutineABI::CheckClassChanging;
}

// The ABI role identifies a possible declaration. A unique definition
// in this image must settle it, even when only its caller was selected.
constexpr bool aarch64LinuxNeedsBTF(AArch64LinuxRoutineABI ABI) {
  return aarch64LinuxInetLookup(ABI) || aarch64LinuxMMIOTrace(ABI) ||
         ABI == AArch64LinuxRoutineABI::KVMGuestSMCCC ||
         ABI == AArch64LinuxRoutineABI::KVMIOMMUInitHyp ||
         ABI == AArch64LinuxRoutineABI::KVMStage2Map ||
         ABI == AArch64LinuxRoutineABI::KVMStage2Unmap ||
         ABI == AArch64LinuxRoutineABI::KVMStage2Split ||
         ABI == AArch64LinuxRoutineABI::KVMHostDonateGuestSGList;
}

constexpr bool aarch64LinuxVariableInputs(AArch64LinuxRoutineABI ABI) {
  using Kind = AArch64LinuxRoutineABI;
  return ABI == Kind::RCUEnterCommon || ABI == Kind::KernelNEON ||
         ABI == Kind::OptionalTracePointer || ABI == Kind::OptionalCPU ||
         ABI == Kind::ArmPMUFreeIRQ || ABI == Kind::KVMTraceHostHCall ||
         ABI == Kind::KVMPSCIRelay || ABI == Kind::KVMModuleLoad;
}

/// A role identifies a candidate, not the arguments retained by this build.
constexpr bool aarch64LinuxVariableVCPUCall(AArch64LinuxRoutineABI ABI) {
  using Role = AArch64LinuxRoutineABI;
  return ABI == Role::KVMVGICPut || ABI == Role::KVMVGICv4Put ||
         ABI == Role::KVMVCPUBlock;
}

/// This image must settle the retained arguments before using a declaration.
/// Fast source cannot assume the unspecialized parameter list.
constexpr bool aarch64LinuxNeedsBody(AArch64LinuxRoutineABI ABI) {
  using Kind = AArch64LinuxRoutineABI;
  return aarch64LinuxVariableInputs(ABI) || ABI == Kind::PageTableInstall ||
         ABI == Kind::ContextTrackingTransition || ABI == Kind::LockRelease ||
         ABI == Kind::KeyLink || ABI == Kind::UFSHPBDestroyLU ||
         ABI == Kind::WakeIRQInsert || aarch64LinuxNeedsBTF(ABI) ||
         aarch64LinuxVariableVCPUCall(ABI) ||
         ABI == Kind::KVMHypInitProtection || ABI == Kind::KVMModuleUnmap ||
         ABI == Kind::KVMVGICv3SetLR || ABI == Kind::SVEProbeVQs ||
         ABI == Kind::NodePageAllocation;
}

/// Number of named parameters through the format pointer, or zero if
/// this routine has no such contract.
constexpr unsigned aarch64LinuxFormatPrefix(AArch64LinuxRoutineABI ABI) {
  switch (ABI) {
  case AArch64LinuxRoutineABI::WarnPrintk:
  case AArch64LinuxRoutineABI::Printk:
  case AArch64LinuxRoutineABI::Panic:
    return 1;
  case AArch64LinuxRoutineABI::BinderDebug:
  case AArch64LinuxRoutineABI::DeviceLog:
    return 2;
  case AArch64LinuxRoutineABI::WarnSlowpathFormat:
    return 3;
  case AArch64LinuxRoutineABI::WarnSlowpathFormatTaint:
    return 4;
  default:
    return 0;
  }
}

constexpr bool aarch64LinuxSVEContext(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::SVEContext ||
         ABI == AArch64LinuxRoutineABI::SVEGuestWithFFR;
}

// Android has both generations of the vector-state macros in 5.15.
// These byte-matched candidates need their optional arguments checked
// against the bounded symbol and kernel release.
constexpr bool hasVectorABIVariants(AArch64LinuxRoutineABI ABI) {
  using Kind = AArch64LinuxRoutineABI;
  return ABI == Kind::SVEFlushFFR || ABI == Kind::SVESaveFFR ||
         ABI == Kind::SVELoadFFR || ABI == Kind::SVEStatePair ||
         ABI == Kind::SMEStateZT;
}

constexpr bool aarch64LinuxMemoryRoutine(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::ClearPage ||
         ABI == AArch64LinuxRoutineABI::CopyPage ||
         ABI == AArch64LinuxRoutineABI::MemoryCopy ||
         ABI == AArch64LinuxRoutineABI::MemorySet;
}

constexpr bool aarch64LinuxBootModeRoutine(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::BootModeInit ||
         ABI == AArch64LinuxRoutineABI::BootModeInitFlags ||
         ABI == AArch64LinuxRoutineABI::BootModeInitMMU;
}

/// A direct call to this ABI has no normal return edge.
constexpr bool aarch64LinuxNoReturnRoutine(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::NoReturnVoidFunction ||
         ABI == AArch64LinuxRoutineABI::EFIEnterKernel ||
         ABI == AArch64LinuxRoutineABI::EFIEnterKernelMMU ||
         ABI == AArch64LinuxRoutineABI::KVMHostPanic ||
         ABI == AArch64LinuxRoutineABI::Panic ||
         ABI == AArch64LinuxRoutineABI::FortifyPanic ||
         ABI == AArch64LinuxRoutineABI::FortifyPanicSizes;
}

/// Firmware or a change of exception level can resume a saved caller
/// even though the ordinary control-flow graph does not reach a RET.
constexpr bool aarch64LinuxResumesCaller(AArch64LinuxRoutineABI ABI) {
  // The ERET in __guest_enter enters the guest, not the C caller. The
  // host's saved link is restored by the separately entered exit path.
  return aarch64LinuxBootModeRoutine(ABI) ||
         ABI == AArch64LinuxRoutineABI::KVMGuestEntry ||
         ABI == AArch64LinuxRoutineABI::SDEICompleteResume;
}

constexpr bool aarch64LinuxHasPhysicalEntry(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::TailBranchContinuation ||
         ABI == AArch64LinuxRoutineABI::MachineContinuation ||
         ABI == AArch64LinuxRoutineABI::Poly1305BlocksNeon ||
         ABI == AArch64LinuxRoutineABI::KVMSwitchParams ||
         ABI == AArch64LinuxRoutineABI::KVMSwitchPGD ||
         ABI == AArch64LinuxRoutineABI::UserReturnWork ||
         ABI == AArch64LinuxRoutineABI::ExceptionTrampoline ||
         ABI == AArch64LinuxRoutineABI::ExceptionFrame ||
         ABI == AArch64LinuxRoutineABI::ExceptionVectors ||
         aarch64LinuxResumesCaller(ABI) ||
         ABI == AArch64LinuxRoutineABI::KVMHostExit ||
         ABI == AArch64LinuxRoutineABI::KVMHostEnter ||
         ABI == AArch64LinuxRoutineABI::KVMHostPanic ||
         ABI == AArch64LinuxRoutineABI::KVMForwardSMC ||
         ABI == AArch64LinuxRoutineABI::SmcccQuirk ||
         ABI == AArch64LinuxRoutineABI::SmcccRegisterPair ||
         ABI == AArch64LinuxRoutineABI::EFIEnterKernelMMU ||
         ABI == AArch64LinuxRoutineABI::EFIRuntimeWrapper;
}

struct AArch64LinuxPhysicalPatch {
  va_t Site;
  va_t Replacement;
  uint16_t Capability;
  uint8_t Size;
  bool Callback;
};

/// Storage used by kvm_ksym_ref(). Values are linked addresses and byte
/// extents, not the boot-time contents of the two translation words.
struct AArch64LinuxHypAlias {
  std::pair<va_t, uint64_t> KimageVoffset{};
  std::pair<va_t, uint64_t> MemstartAddr{};
  std::pair<va_t, uint64_t> PerCPUBase{};
};

/// Analysis addresses in an older arm64 Image with a verified literal
/// relocation loop. These labels may alias unrelated linker boundaries.
struct AArch64LinuxLegacyBoot {
  va_t ImageBaseSlot;
  std::optional<va_t> InitialStack;
};

struct AArch64LinuxKernelMetadata {
  va_t TableStart = 0;
  uint64_t TableSize = 0;
  /// Disjoint source spans, including opaque callbacks and rejected records.
  /// These only disqualify fixed-instruction proofs, never supply CFG edges.
  std::vector<std::pair<va_t, va_t>> AlternativeSites;
  bool mayPatchInstructions(const BinaryImage &Image, va_t Begin,
                            va_t End) const;
  /// All nonempty patches here are MRS TPIDR_EL1 -> TPIDR_EL2 with the
  /// same destination. This proves register effects, not equal values.
  /// Only consult the physical records after a positive patch lookup.
  bool onlyPerCPUOffsetPatches(const BinaryImage &Image, va_t Begin,
                               va_t End) const;
  /// Address and extent of alt_cb_patch_nops. Its code is not replacement
  /// storage; edits anywhere in the helper invalidate its selectors.
  std::pair<va_t, uint64_t> NopCallback{};
  /// The callback materializes a 64-bit translation offset in the MOVZ
  /// destination. Its sorted sites are data producers, not CFG selectors.
  std::pair<va_t, uint64_t> PhysvirtCallback{};
  std::vector<va_t> PhysvirtOffsetSites;
  bool isPhysvirtOffsetSite(const BinaryImage &Image, va_t Site) const;
  std::pair<va_t, uint64_t> HypVAUpdateCallback{};
  /// (site, original capability), sorted and disjoint.
  std::vector<std::pair<va_t, uint16_t>> HypVAUpdateSites;
  std::optional<uint16_t> hypVAUpdateCapability(const BinaryImage &Image,
                                                va_t Site) const;
  /// A single read in either configuration, with the same GPR and
  /// width. Change only the memory ordering or the per-CPU register.
  struct LoadAlternative {
    enum class Form : uint8_t { Acquire, RCpc, PerCPU };
    va_t Replacement;
    uint16_t Capability;
    uint8_t Bytes;
    Form Kind;
  };
  llvm::DenseMap<va_t, LoadAlternative> LoadAlternatives;
  const LoadAlternative *loadAlternative(const BinaryImage &Image,
                                         va_t Site) const;
  bool Android12 = false;
  bool Android13HostSetup = false;
  /// Sorted by patch site. Includes modeled changes to fallthrough effects
  /// as well as records containing a control transfer in either arm.
  std::vector<AArch64LinuxAlternative> Alternatives;
  /// Sorted by patch site. Each NOP or B can be installed by its static key.
  std::vector<AArch64LinuxJumpLabel> JumpLabels;
  /// Unique faulting PCs, including accesses made by out-of-line handlers.
  std::vector<AArch64LinuxExceptionSite> ExceptionSites;
  /// Legacy linker bounds for out-of-line .fixup instructions.
  std::pair<va_t, va_t> FixupText{};
  llvm::ArrayRef<AArch64LinuxExceptionSite> exceptionSitesIn(va_t Begin,
                                                             va_t End) const;
  /// Assembly routines whose exceptional PCs and destinations are owned.
  /// A separate .fixup fragment never enlarges the main symbol.
  struct ExceptionBody {
    va_t End;
    va_t Fragment = 0, FragmentEnd = 0;
  };
  std::map<va_t, ExceptionBody> ExceptionBodies;
  /// Replacement instructions encoded for their runtime PCs in the Image.
  std::vector<uint8_t> ReplacementCode;
  /// Replacement transfers to addresses outside the selected byte range.
  std::vector<AArch64LinuxAlternativeTransfer> ReplacementTransfers;
  /// Sorted disjoint file locations used to store replacement instructions.
  std::vector<std::pair<va_t, va_t>> ReplacementRanges;

  bool isReplacementStorage(va_t Address) const;
  /// Ordinary edges from stored replacement ends rejoin the runtime stream.
  llvm::DenseMap<va_t, va_t> ReplacementContinuations;

  llvm::ArrayRef<AArch64LinuxAlternativeTransfer>
  replacementTransfersAt(va_t Site) const;

  llvm::ArrayRef<uint8_t>
  replacementBytes(const AArch64LinuxAlternative &Alt) const {
    return llvm::ArrayRef(ReplacementCode).slice(Alt.CodeOffset, Alt.Size);
  }
  /// Kernel-declared source ABIs, keyed by entry.
  std::map<va_t, AArch64LinuxRoutineABI> RoutineABIs;
  /// Complete instruction extents proved byte-for-byte by a cross-body
  /// kernel template, including the effects of every patch in the body.
  llvm::DenseMap<va_t, uint64_t> ProvedFunctionExtents;
  /// The idmap returns to its supplied continuation, not LR. Only this
  /// proved invocation has an independently checked non-returning target.
  struct PGDTransfer {
    va_t Caller, Site, Switch, Finalise, HostEnter;
  };
  std::optional<PGDTransfer> InitTransfer;
  bool transfersToHost(const BinaryImage &Image, va_t Caller, va_t Site) const;
  /// Bounds of the verified libstub code, starting at the PE entry. Its
  /// private callees need not have symbols in a flat Image.
  std::pair<va_t, va_t> EFIStubGap{};
  /// BLR site and possible callback entry, ordered by site then entry.
  /// Different callers can supply different targets to one indirect call.
  std::vector<std::pair<va_t, va_t>> EFICallbacks;
  /// VBAR selects a 2 KiB page of sixteen 128-byte execution slots.
  static constexpr unsigned VectorStride = 128;
  static constexpr unsigned VectorAlignment = 16 * VectorStride;
  static constexpr unsigned UserVectorOffset = VectorAlignment / 2;
  /// EL0 slots have separate cleanup entries in vectors. In each KPTI
  /// trampoline page only the EL0 half has instructions.
  va_t EL1Vectors = InvalidVA, TrampVectors = InvalidVA;
  /// Validated array bounds, independent of shorter slot aliases and FDEs.
  std::map<va_t, va_t> VectorEnds;
  bool isExceptionVectorTable(va_t Entry) const {
    return VectorEnds.contains(Entry);
  }
  std::optional<va_t> vectorEnd(const BinaryImage &Image, va_t Entry) const;

  /// Complete scalar declarations from BTF, a checked Clang CFI group or
  /// a versioned module export. In entry order, independent of image storage.
  std::vector<std::pair<va_t, types::BTFScalarDefinition>> ScalarDefinitions;
  /// Local Clang CFI entries paired with the address carrying the
  /// declaration. Sorted by local entry. The two addresses remain distinct.
  std::vector<std::pair<va_t, va_t>> ScalarForwarders;
  /// Number of scalar arguments on a unique static void FUNC with a
  /// closed body. Entry order. Only a cross-check for an unobserved
  /// return, never a declaration or evidence for argument recovery.
  std::vector<std::pair<va_t, uint8_t>> LocalVoidCandidates;
  /// Source parameters proved unused by disabled lockdep or a checked
  /// callback body. Keep their positions in the source declaration.
  llvm::DenseMap<va_t, uint8_t> UnusedArgumentRegisters;
  /// Widths of x0..x7 at a verified tracepoint callback instruction.
  /// Zero leaves a register unconstrained. This is site-specific evidence.
  llvm::DenseMap<va_t, std::array<uint8_t, 8>> TraceArguments;
  /// Additional caller-saved X registers proved to survive a kernel helper.
  std::vector<std::pair<va_t, uint32_t>> PreservedGPRs;
  /// Separate code fragments which branch back into their owner's frame.
  struct ColdContinuation {
    va_t End;
    va_t Owner;
    uint64_t OwnerSize;
  };
  std::map<va_t, ColdContinuation> ColdContinuations;
  /// Machine-split ranges that rejoin an exception-bearing parent frame.
  /// Unlike linear cold continuations, they have no standalone entry ABI.
  std::map<va_t, ColdContinuation> SplitContinuations;
  bool ownsSplitContinuation(va_t Entry, va_t Target) const;

  /// Envelopes of validated guest exits. ExceptionSites holds the
  /// individual records, including the addresses needed for invalidation.
  struct GuestExitWindow {
    va_t Entry, Start, End;
    // Set only after a matching save, panic and restore sequence proves
    // the enclosing assembly object, independently of the ISB pair.
    va_t Owner = InvalidVA, Panic = InvalidVA, Restore = InvalidVA;
  };
  std::vector<GuestExitWindow> GuestExitWindows;
  /// Only physical assembly bodies need disconnected fixup roots. C
  /// accesses already lift the resumed control flow and register effects.
  struct AssemblyExceptions {
    llvm::ArrayRef<AArch64LinuxExceptionSite> Main, Fragment;
    const GuestExitWindow *Guest = nullptr;
  };
  AssemblyExceptions assemblyExceptions(const BinaryImage &Image,
                                        va_t Entry) const;

  /// Input prefix (including x0) for each named nVHE dispatch table slot.
  struct KVMHostCall {
    va_t Handler = InvalidVA;
    uint8_t Inputs = 0;
  };
  va_t KVMHostCallTable = 0;
  std::pair<va_t, uint64_t> KVMHostCallRelocations{};
  std::vector<KVMHostCall> KVMHostCalls;
  /// A relay may forward a dynamic selector. Guest SMCCC services and
  /// the private host table share an ID range.
  /// Return zero if this caller and conduit do not establish a contract.
  unsigned smcccCallInputCount(const BinaryImage &Image, va_t Caller,
                               std::optional<uint64_t> Selector,
                               bool IsHVC) const;

  /// Address-ordered bounds from embedded kallsyms. Text starts supplement
  /// an actual call target without promoting internal labels to functions.
  std::vector<std::pair<va_t, uint64_t>> EmbeddedData;
  std::vector<va_t> EmbeddedTextStarts;
  /// Sorted starts independently corroborated by a function definition,
  /// an entry instruction or a validated CFI slot. They do not claim the
  /// gap to the next symbol as executable instructions.
  std::vector<va_t> EmbeddedFunctionStarts;
  /// Interior prologue markers in closed local switch bodies. Suppress
  /// only guesses based on these words, never a label or a call target.
  std::vector<va_t> EmbeddedSwitchMarkers;
  /// One bit per text start: only a single local text symbol, no aliases.
  /// Local linkage alone does not rule out an indirect reference.
  std::vector<bool> LocalTextStarts;
  /// Compressed spellings of the admitted starts. A text label alone
  /// does not establish a function or authorize an automatic name.
  std::shared_ptr<const linux_arm64::KernelTextNames> EmbeddedTextNames;
  /// A literal body cannot extend into a replacement or beyond a proved
  /// range. Only a new entry also needs to fit before the next label.
  bool supportsTextLabel(va_t Address, llvm::StringRef Name,
                         uint64_t Length = 0, bool Discovered = false) const;
  /// Check an exact termination contract, including global linkage where
  /// required for an embedded text name.
  bool isNoReturnTextLabel(va_t Address, llvm::StringRef Name) const;
  /// The only embedded label at this address is a strong global T.
  bool hasSingleGlobalTextLabel(va_t Address) const;
  std::optional<va_t> LinkedTextBase;
  /// Kernel linker reservations and section boundaries establish addresses
  /// without establishing the presence of file-backed bytes.
  struct LinkerAddress {
    std::string Name;
    uint64_t Addend = 0;
  };
  std::map<va_t, LinkerAddress> LinkerAddresses;
  /// Adjacent export/version tables can share boundary addresses. Keep the
  /// names independently for on-demand reading of a flat kernel's exports.
  std::map<std::string, va_t> ExportBoundaries;
  /// One-past the boot allocation confirmed by _end or boot page tables.
  va_t BootEnd = 0;
  /// Half-open interval populated at boot before becoming read-only.
  std::pair<va_t, va_t> ReadOnlyAfterInit{};
  /// Constant data bounded by linker symbols or the kernel mapping.
  std::pair<va_t, va_t> ReadOnlyData{};
  /// Optional type-table bytes whose labels survived but whose packed
  /// container did not. They are not authenticated embedded data.
  std::pair<va_t, va_t> UnauthenticatedBTF{};
  /// The kallsyms address base may be relocated at boot.
  std::optional<va_t> KallsymsRelativeBase;
  /// The nVHE s64 translation offset is initialized outside that interval.
  std::optional<va_t> HypPhysvirtOffset;
  AArch64LinuxHypAlias HypAlias;
  /// Some kallsyms tables omit every nVHE symbol inside .hyp.rodata,
  /// where the linker mixes boot writes with constants.
  std::pair<va_t, va_t> UnnamedHypROData{};
  /// Non-warning BRK sites established by the image's Linux bug table.
  std::vector<va_t> FatalBugSites;
  /// Exactly one validated, resumable WARN record. An unknown BRK or
  /// conflicting records permit a continuation but prove no handler ABI.
  std::vector<va_t> WarningSites;
  va_t BugTableStart = 0;
  uint64_t BugTableSize = 0;
  /// File-backed boot RELA table in analysis coordinates, before any
  /// guest-specific processing. The second element is a byte count.
  std::pair<va_t, uint64_t> BootRelocations{};
  std::optional<std::pair<va_t, uint64_t>> embeddedDataAt(va_t Address) const;
  /// A direct logging call's complete read-only format at this argument
  /// position. Empty when the string or its storage is unproved.
  llvm::StringRef formatString(const BinaryImage &Image, va_t Target,
                               unsigned Argument, va_t Addr) const;
  std::optional<AArch64LinuxLegacyBoot> legacyBoot() const;
  bool hasEmbeddedTextStart(va_t Address) const;
  bool hasEmbeddedFunctionStart(va_t Address) const;
  bool isFatalBugAt(va_t Address, const BinaryImage &Image) const;
  bool isWarningAt(va_t Address, const BinaryImage &Image) const;
};

inline constexpr uint16_t kAArch64LinuxBugBreakCode = 0x800;
inline constexpr uint32_t kAArch64LinuxBugWord =
    0xd4200000 | (uint32_t(kAArch64LinuxBugBreakCode) << 5);

/// The boot header's effective image size, or zero for an absent size or
/// an unrecognized header.
uint64_t aarch64LinuxImageSize(llvm::ArrayRef<uint8_t> Header);

bool isAArch64LinuxKernelImage(const BinaryImage &Image);

/// Linux boot-mode initialization returns through ERET to the link supplied
/// by BL. The caller receives the mode in w0 and any flags in x0[63:32].
bool aarch64LinuxExceptionReturnToCaller(const BinaryImage &Image, va_t Entry);

/// Read linked ELF alternatives or the embedded symbols in a flat Linux Image.
/// ImageBytes starts at the boot header for raw and EFI Image inputs.
void readAArch64LinuxKernelMetadata(BinaryImage &Image,
                                    llvm::ArrayRef<uint8_t> ImageBytes = {});

/// Read every original patch record intersecting a physical source body. The
/// CFG index only needs alternatives which change control flow. Exact assembly
/// also needs the records which update data or system registers.
std::optional<std::vector<AArch64LinuxPhysicalPatch>>
aarch64LinuxPhysicalPatches(const BinaryImage &Image, va_t Begin, va_t End);

} // namespace neverd

#endif // NEVERD_LOADER_AARCH64LINUXKERNEL_H
