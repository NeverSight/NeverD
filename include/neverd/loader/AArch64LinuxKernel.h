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

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringRef.h"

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

constexpr bool isAArch64LinuxAlternativeCapability(uint64_t Value) {
  return Value < kAArch64LinuxAlternativeCallback;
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

/// Source contracts of named arm64 Linux routines.
enum class AArch64LinuxRoutineABI {
  AddressAndSize,
  StartAndEnd,
  DMAWithDirection,
  CRC32,
  RangeReturnsInt,
  RangeReturnsLong,
  PageTableEntry,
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
  AtomicFetch64
};

constexpr bool aarch64LinuxMemoryRoutine(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::ClearPage ||
         ABI == AArch64LinuxRoutineABI::CopyPage ||
         ABI == AArch64LinuxRoutineABI::MemoryCopy ||
         ABI == AArch64LinuxRoutineABI::MemorySet;
}

constexpr bool aarch64LinuxHasPhysicalEntry(AArch64LinuxRoutineABI ABI) {
  return ABI == AArch64LinuxRoutineABI::TailBranchContinuation ||
         ABI == AArch64LinuxRoutineABI::MachineContinuation ||
         ABI == AArch64LinuxRoutineABI::UserReturnWork ||
         ABI == AArch64LinuxRoutineABI::ExceptionTrampoline ||
         ABI == AArch64LinuxRoutineABI::BootModeInit ||
         ABI == AArch64LinuxRoutineABI::SmcccQuirk ||
         ABI == AArch64LinuxRoutineABI::KVMGuestEntry ||
         ABI == AArch64LinuxRoutineABI::EFIRuntimeWrapper;
}

struct AArch64LinuxPhysicalPatch {
  va_t Site;
  va_t Replacement;
  uint16_t Capability;
  uint8_t Size;
  bool Callback;
};

struct AArch64LinuxKernelMetadata {
  va_t TableStart = 0;
  uint64_t TableSize = 0;
  /// Address and extent of alt_cb_patch_nops. Its code is not replacement
  /// storage; edits anywhere in the helper invalidate its selectors.
  std::pair<va_t, uint64_t> NopCallback{};
  bool Android12 = false;
  bool Android13HostSetup = false;
  /// Sorted by patch site. Records contain a control transfer in either arm.
  std::vector<AArch64LinuxAlternative> Alternatives;
  /// Sorted by patch site. Each NOP or B can be installed by its static key.
  std::vector<AArch64LinuxJumpLabel> JumpLabels;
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
  /// Additional caller-saved X registers proved to survive a kernel helper.
  std::vector<std::pair<va_t, uint32_t>> PreservedGPRs;
  /// Separate code fragments which branch back into their owner's frame.
  struct ColdContinuation {
    va_t End;
    va_t Owner;
    uint64_t OwnerSize;
  };
  std::map<va_t, ColdContinuation> ColdContinuations;

  /// A pair of PC-relative __kvm_ex_table records inside a guest exit.
  /// Keep both record addresses for invalidation on edits to the image.
  struct GuestExitWindow {
    va_t Start, Fixup, End;
    va_t StartRecord, EndRecord;
  };
  std::vector<GuestExitWindow> GuestExitWindows;

  /// Input prefix (including x0) for each named nVHE dispatch table slot.
  struct KVMHostCall {
    va_t Handler = InvalidVA;
    uint8_t Inputs = 0;
  };
  va_t KVMHostCallTable = 0;
  std::pair<va_t, uint64_t> KVMHostCallRelocations{};
  std::vector<KVMHostCall> KVMHostCalls;
  unsigned kvmHostCallInputCount(const BinaryImage &Image,
                                 uint64_t FunctionId) const;

  /// Address-ordered bounds from embedded kallsyms. Text starts supplement
  /// an actual call target without promoting internal labels to functions.
  std::vector<std::pair<va_t, uint64_t>> EmbeddedData;
  std::vector<va_t> EmbeddedTextStarts;
  /// One bit per text start: only a single local text symbol, no aliases.
  /// Local linkage alone does not rule out an indirect reference.
  std::vector<bool> LocalTextStarts;
  /// Compressed spellings of the admitted starts. Text labels are not
  /// function symbols and do not authorize automatic names.
  std::shared_ptr<const linux_arm64::KernelTextNames> EmbeddedTextNames;
  /// Check an exact text spelling at Address. A nonzero Length must
  /// also fit before the next symbol; this does not prove a function end.
  bool supportsTextLabel(va_t Address, llvm::StringRef Name,
                         uint64_t Length = 0) const;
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
  /// Linker-delimited constant data in a flat Image or mixed EFI mapping.
  std::pair<va_t, va_t> ReadOnlyData{};
  /// The kallsyms address base may be relocated at boot.
  std::optional<va_t> KallsymsRelativeBase;
  /// The nVHE s64 translation offset is initialized outside that interval.
  std::optional<va_t> HypPhysvirtOffset;
  /// Some kallsyms tables omit every nVHE symbol inside .hyp.rodata,
  /// where the linker mixes boot writes with constants.
  std::pair<va_t, va_t> UnnamedHypROData{};
  /// Non-warning BRK sites established by the image's Linux bug table.
  std::vector<va_t> FatalBugSites;
  va_t BugTableStart = 0;
  uint64_t BugTableSize = 0;
  /// File-backed boot RELA table in analysis coordinates, before any
  /// guest-specific processing. The second element is a byte count.
  std::pair<va_t, uint64_t> BootRelocations{};
  std::optional<std::pair<va_t, uint64_t>> embeddedDataAt(va_t Address) const;
  bool hasEmbeddedTextStart(va_t Address) const;
  bool isFatalBugAt(va_t Address, const BinaryImage &Image) const;
};

inline constexpr uint16_t kAArch64LinuxBugBreakCode = 0x800;

/// The boot header's effective image size, or zero for an absent size or
/// an unrecognized header.
uint64_t aarch64LinuxImageSize(llvm::ArrayRef<uint8_t> Header);

bool isAArch64LinuxKernelImage(const BinaryImage &Image);

/// Linux boot-mode initialization returns through ERET to the link supplied
/// by BL. Its w0 result is available at the original caller's continuation.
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
