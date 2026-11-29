//===- X64PagedExecution.h - Faultable generated steps ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Execute generated scalar and admitted legacy SSE steps, segment loads and
/// returns over explicit paged RAM.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_ANALYSIS_ARCH_X86_64_X64PAGEDEXECUTION_H
#define NEVERD_ANALYSIS_ARCH_X86_64_X64PAGEDEXECUTION_H

#include "neverd/analysis/arch/x86_64/X64PagedEntryInputs.h"
#include "neverd/analysis/arch/x86_64/X64PagedEventDelivery.h"
#include "neverd/analysis/arch/x86_64/X64PagedPortIO.h"
#include "neverd/analysis/arch/x86_64/X64PagedSource.h"
#include "neverd/ir/X86/X86DebugRules.h"
#include "neverd/ir/X86/X86UndefinedOpcodeRules.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace neverd::analysis {

using X64PagedBody = uint64_t (*)(void *State, void *Exchange);

namespace detail {
struct X64PagedInstructionContinuation;
}
/// Retain across execution-context reconstruction with the same exported body,
/// CPU/debug state and repaired RAM. This is separate from event continuation.
using X64PagedInstructionContinuation =
    std::shared_ptr<const detail::X64PagedInstructionContinuation>;

/// Elementwise repeated memory strings with destination-first CMPS reads.
/// Addr32 LODS entry has distinct
/// observed RCX-high behavior on the qualified hybrid core types, including
/// zero counts and first-element faults. Neither
/// policy is inferred from the host running the generated source.
enum class X64PagedRepeatProfile : uint8_t {
  ClearLodsCountHigh,
  PreserveLodsCountHigh,
};

/// MOVUPS/MOVDQU #AC behavior is processor dependent. The embedding supplies
/// the target's behavior, independently of the scalar #AC/#PF priority.
enum class X64PagedSseAlignment : uint8_t {
  NoCheck,
  Qword,
  FullOperand,
};

struct X64PagedExecutionOptions {
  /// Required when CPL3 alignment checking is active. Absence refuses the
  /// entry before fetch or RAM effects instead of inferring a host CPU policy.
  std::optional<X64PagedAlignmentPriority> AlignmentPriority;
  /// Required before executing IRET's return-frame accesses. Includes its
  /// descriptor-tail fault code. Authentication and fetch still precede this
  /// instruction-specific runtime binding.
  std::optional<X64PagedIretAccessOrder> IretAccessOrder;
  /// Required before RETF accesses its frame. Includes the target processor's
  /// compatibility-IP order and descriptor-tail canonical-address fault code.
  std::optional<X64PagedFarReturnProfile> FarReturnProfile;
  /// Required before LSS/LFS/LGS reads either pointer field or descriptor.
  std::optional<X64PagedFarPointerProfile> FarPointerProfile;
  /// Required before selector MOV/PUSH/POP effects. MOV SS also requires the
  /// generated scheduler's persistent interruptibility cells.
  std::optional<X64PagedSegmentMoveProfile> SegmentMoveProfile;
  /// Each completed string element consumes one attempt; zero count consumes
  /// one completion attempt. Earlier elements survive later faults/stops.
  std::optional<X64PagedRepeatProfile> RepeatProfile;
  /// Required for Watchpoints with repeated memory strings, including zero
  /// count. A default-constructed binding selects one element per debug group.
  /// Host budget/backing stops retain accumulated causes; accepted ordinary
  /// events discard them. The decision never performs guest effects.
  std::optional<X86RepeatDebugBinding> RepeatDebug;
  /// Required even for a zero-count port string. No host ports are accessed.
  std::optional<X64PagedPortIOBinding> PortIO;
  /// Required only for MOVUPS/MOVDQU memory operands with CPL3/AM/AC active.
  /// Register forms and supervisor operands do not require this binding.
  std::optional<X64PagedSseAlignment> SseAlignment;
  /// Required for original-byte UD0. The target CPU selects whether an
  /// inaccessible ModR/M address faults before #UD; no data operand is read.
  std::optional<X86UD0FetchProfile> UD0Fetch;
  X64PagedDebugState *Debug = nullptr;
  X86InstructionDebugProfile DebugProfile =
      X86InstructionDebugProfile::InstructionStep;
  std::optional<X86GeneralDetectFrame> GeneralDetectFrame;
  translate::X86EventDeliveryOptions EventDelivery;
  /// Retained across instruction/event stops and their secondary faults.
  X86DescriptorCanonicalityProfile EventDescriptorCanonicality =
      kX64PagedEventDescriptorCanonicality;
  /// Target checks enabled instruction breakpoints before prefix fetch, then
  /// delivers #GP(0) after 15 authenticated prefix/escape bytes. Independent
  /// of how the CPU fetches a UD0 whose opcode fits.
  bool PrefixLengthFaultAfter15Bytes = false;
  X64PagedEntryInputs *EntryInputs = nullptr;
};

/// A committed near CALL/RET, captured before its post-instruction event.
/// The final execution status and live PC/SP may already name a debug handler
/// or an incomplete event entry. Neither can stand in for this receipt.
struct X64PagedTransfer {
  uint64_t Exit = 0, Instruction = 0, PC = 0, SP = 0, RAX = 0;
};

struct X64PagedExecutionResult {
  uint64_t Exit = uint64_t(X64ContinuationExitV1::InvalidState);
  bool InstructionAttempted = false;
  /// A completed instruction remains complete if its subsequent #DB entry
  /// fails. Software INT requires successful entry; intermediate REP is false.
  bool InstructionCompleted = false;
  /// Effective address of a completed original PREFETCHW, including zero.
  std::optional<uint64_t> PrefetchAddress;
  /// Issued at an authenticated MOV-to-CR8 commit, even for same-value writes.
  bool CR8Written = false;
  /// This call continued a previously fetched instruction. Attempted reports
  /// only a new charge; completion/fault can occur without another charge.
  bool InstructionResumed = false;
  /// Successful instruction effects for a persistent mixed-mode scheduler.
  /// Event acceptance supersedes these shadows before handler execution.
  bool StartsSSShadow = false;
  bool StartsSTIShadow = false;
  std::optional<X64PagedTransfer> Transfer;
  /// One irreversible device transfer, also retained on an INS guest fault.
  bool DeviceTransferCompleted = false;
  /// Bytes committed by this INS element, including a prefix on a later #PF.
  uint8_t PortInputBytesWritten = 0;
  std::optional<translate::X86MemoryException> Exception;
  std::optional<translate::GuestMemoryFault> BackingFault;
  std::optional<X64PagedEventResult> Delivery;
  /// Retained at a post-instruction event-owner refusal, before a delivery
  /// continuation exists. The full mode owner preserves the paid instruction.
  std::optional<X64ContinuationEventV1> RequestedEvent;
};

/// One confined CPU and owned ordinary RAM, without external writes while a
/// step executes. Prepared stores are committed only after the complete
/// instruction succeeds. IRET/RETF retain ordered descriptor writes, and IRET
/// also retains NMI unblocking on failure. LSS/LFS/LGS stage both destinations
/// until their pointer reads, descriptor checks and accessed writes succeed.
/// Selector MOV/PUSH/POP share those checks and stage stack updates too.
/// Backing stops retain completed accesses and authenticated source bindings;
/// read-only prefixes remain unpaid until completion or an architectural fault.
/// Memory string repeats commit one element and its restart state per step.
/// Unfinished comparisons retain entry flags. Port transfers use a separate
/// synchronous device binding; gather/XSAVE still need progress bindings.
/// Generated bodies/validators and original bytes belong to the
/// same source export; passing unrelated or arbitrary function pointers
/// violates this ABI.
class X64PagedExecution final {
public:
  explicit X64PagedExecution(translate::X86PagedMemory &Memory,
                             const X64PagedExecutionOptions &Options = {},
                             X64PagedInstructionContinuation Continuation = {})
      : Memory(Memory), Options(Options), PendingInstruction(Continuation) {}

  /// Shared admission before producer polling or instruction fetch. Neither
  /// the generated validator nor this check touches guest RAM.
  llvm::Expected<bool> validate(X64ContinuationStateV6 &State, uint64_t Address,
                                X64PagedBody Validate,
                                unsigned PagingAddressBits,
                                bool InstructionDebug = false,
                                bool BranchDebug = false);

  llvm::Expected<X64PagedExecutionResult>
  deliver(X64ContinuationStateV6 &State, const X64ContinuationEventV1 &Event,
          uint32_t MXCSRMask);

  /// Resume lastResult().Delivery->Continuation after a work-budget stop or
  /// after repairing backing.
  /// The instruction/cause and any external producer acceptance stay consumed.
  llvm::Expected<X64PagedExecutionResult>
  resume(X64ContinuationStateV6 &State, X64PagedEventContinuation Continuation,
         uint32_t MXCSRMask);

  llvm::Expected<X64PagedExecutionResult>
  execute(X64ContinuationStateV6 &State, uint64_t Address,
          llvm::ArrayRef<uint8_t> Bytes, X64PagedBody Body,
          X64PagedBody Validate, uint32_t MXCSRMask, unsigned PagingAddressBits,
          std::optional<bool> DebugSSBlocked = std::nullopt,
          bool BranchDebug = false);

  X64PagedInstructionContinuation continuation() const {
    return PendingInstruction;
  }
  /// Pending/attempt-consumed bits, independent of lastResult and admission
  /// refusals. Only a consumed pending attempt may bypass a zero budget.
  uint64_t pendingProgress() const;

  const X64PagedExecutionResult &lastResult() const { return Last; }
  const std::string &lastError() const { return Error; }
  /// C bridge retains diagnostic ownership in the supplied execution context.
  void recordError(llvm::Error Failure);
  /// Reject a bridge argument before starting an operation. Unlike a failure
  /// after effects, this must not expose the preceding operation's progress.
  void recordEntryError(llvm::Error Failure);

private:
  llvm::Expected<X64PagedExecutionResult>
  executeTransition(X64ContinuationStateV6 &State,
                    const detail::X64PagedInstructionContinuation &Binding);
  llvm::Error
  deliverEvent(X64ContinuationStateV6 &State,
               const X64ContinuationEventV1 &Event, uint32_t MXCSRMask,
               const X64PagedEventContinuation *Continuation = nullptr);
  llvm::Error deliverDebug(X64ContinuationStateV6 &State, bool SingleStep,
                           uint32_t MXCSRMask, uint8_t Breakpoints = 0,
                           bool InstructionFault = false, bool Icebp = false);
  translate::X86PagedMemory &Memory;
  X64PagedExecutionOptions Options;
  X64PagedInstructionContinuation PendingInstruction;
  X64PagedExecutionResult Last;
  std::string Error;
};

/// Source-only bridge. This is not part of NeverD's stable SDK C ABI.
extern "C" uint64_t neverd_x64_paged_access_v1(void *Exchange, uint64_t Address,
                                               uint64_t Bytes, uint64_t Flags);
extern "C" uint64_t neverd_x64_paged_debug_access_v1(void *Exchange,
                                                     uint64_t Address,
                                                     uint64_t Bytes,
                                                     uint64_t Flags);
extern "C" uint64_t
neverd_x64_paged_step_v1(uint8_t *Context, uint8_t *State, uint64_t Address,
                         const uint8_t *Bytes, uint64_t Size, X64PagedBody Body,
                         X64PagedBody Validate, uint64_t MXCSRMask,
                         uint64_t PagingAddressBits);
extern "C" uint64_t
neverd_x64_paged_validate_v1(uint8_t *Context, uint8_t *State, uint64_t Address,
                             X64PagedBody Validate, uint64_t PagingAddressBits);
/// Debug exports use distinct bridges so an older runtime cannot silently
/// omit a trap. The scheduler supplies its current MOV-SS shadow on each step.
extern "C" uint64_t neverd_x64_paged_debug_step_v1(
    uint8_t *Context, uint8_t *State, uint64_t Address, const uint8_t *Bytes,
    uint64_t Size, X64PagedBody Body, X64PagedBody Validate, uint64_t MXCSRMask,
    uint64_t PagingAddressBits, uint64_t SSBlocked);
extern "C" uint64_t
neverd_x64_paged_debug_validate_v1(uint8_t *Context, uint8_t *State,
                                   uint64_t Address, X64PagedBody Validate,
                                   uint64_t PagingAddressBits);
/// V2 bodies publish actual conditional outcomes. V1 rejects active BTF before
/// validation, fetch or producer polling; its existing ABI remains available.
extern "C" uint64_t neverd_x64_paged_debug_step_v2(
    uint8_t *Context, uint8_t *State, uint64_t Address, const uint8_t *Bytes,
    uint64_t Size, X64PagedBody Body, X64PagedBody Validate, uint64_t MXCSRMask,
    uint64_t PagingAddressBits, uint64_t SSBlocked);
/// Extended operands and exits require the entry runtime at link time.
extern "C" decltype(neverd_x64_paged_step_v1) neverd_x64_paged_entry_step_v1;
extern "C" decltype(neverd_x64_paged_debug_step_v2)
    neverd_x64_paged_entry_debug_step_v1;
extern "C" uint64_t
neverd_x64_paged_debug_validate_v2(uint8_t *Context, uint8_t *State,
                                   uint64_t Address, X64PagedBody Validate,
                                   uint64_t PagingAddressBits);
extern "C" uint64_t neverd_x64_paged_event_v1(uint8_t *Context, uint8_t *State,
                                              const uint8_t *Event,
                                              uint64_t MXCSRMask);
extern "C" uint64_t neverd_x64_paged_progress_v1(uint8_t *Context);
/// Distinct symbol requires a runtime that retains return progress. No state
/// or RAM is touched. Generated dispatch checks this before budget or polling.
extern "C" uint64_t neverd_x64_paged_pending_v1(uint8_t *Context);
/// Return the completed near transfer's original Call/Return exit, or zero
/// without writing outputs when the last operation has no such receipt.
/// Non-null outputs borrow disjoint caller storage. A subsequent operation,
/// including event delivery/resume or entry refusal, replaces the receipt.
/// The distinct symbol prevents older runtimes from silently omitting it.
extern "C" uint64_t neverd_x64_paged_transfer_v1(uint8_t *Context,
                                                 uint64_t *Instruction,
                                                 uint64_t *PC, uint64_t *SP,
                                                 uint64_t *RAX);

} // namespace neverd::analysis
#endif // NEVERD_ANALYSIS_ARCH_X86_64_X64PAGEDEXECUTION_H
