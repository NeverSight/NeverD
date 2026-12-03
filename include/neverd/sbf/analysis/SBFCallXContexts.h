//===- SBFCallXContexts.h - Conditional indirect call evidence --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recover CALLX targets under proven direct-caller argument and scratch facts.
/// Evidence is conditional on the recorded caller, never a closed global target
/// set or permission to remove dynamic dispatch.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_ANALYSIS_SBFCALLXCONTEXTS_H
#define NEVERD_SBF_ANALYSIS_SBFCALLXCONTEXTS_H

#include "neverd/sbf/SBFIR.h"
#include "neverd/sbf/analysis/SBFDataflow.h"

#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::sbf {

enum class CallXContextResult : uint8_t {
  ProvenTarget,
  UnknownTarget,
  InvalidTarget,
  LegacyRuntimeMayMutateArguments,
  ProvenTargetSet,
};

enum class CallXMissingFactKind : uint8_t {
  None,
  IncomingRegister,
  ScratchWord,
  ScratchLoadWidth,
  RuntimeMemory,
  UnmappedLoad,
  RegisterWrite,
  SymbolicTarget,
  BlockEntry,
  FunctionReturn,
  MultipleTargetValues,
};

struct CallXMissingFact {
  CallXMissingFactKind Kind = CallXMissingFactKind::None;
  std::optional<size_t> Slot;
  std::optional<va_t> Address;
  MemoryCoordinate Coordinate = MemoryCoordinate::Absolute;
  std::optional<unsigned> InputRegister;
};

enum class CallXInputGeneralization : uint8_t {
  None,
  UnknownEntry,
  UnknownCaller,
  SpecializationLimit,
  ResourceBudget,
  EquivalentGenericInputs,
  EquivalentSpecializedInputs,
  ReplacedRecursiveContext,
  EquivalentSpecializedResults,
  CoveringSpecializedInputs,
};

enum class CallXInputExpressionKind : uint8_t {
  InputRegister,
  Constant,
  Instruction,
  /// A complete bounded union of entry-input expression alternatives.
  InputAlternatives,
};

/// Report-local entry-input expressions. Instruction nodes refer to the
/// program's normalized transfer, not a second set of opcode semantics.
/// Equivalent unary transfers share one representative instruction slot;
/// that slot describes the transfer, not a dynamically executed path.
struct CallXInputExpression {
  CallXInputExpressionKind Kind = CallXInputExpressionKind::InputRegister;
  unsigned Register = 0;
  int64_t Offset = 0;
  RegisterValue Constant;
  std::optional<size_t> Input;
  size_t InstructionSlot = 0;
  /// Optional conservative writes preceding this read, relative to the
  /// expression's entry. Evaluate the load only after invalidating them.
  std::optional<size_t> MemoryGuard;
  std::vector<size_t> Alternatives;
  /// Upper bound on the steps in one instantiated proof.
  size_t Depth = 1;
};

/// Values consumed and produced while instantiating one caller's expression.
/// Frame-relative values retain their analysis coordinate tags.
struct CallXInputExpressionValue {
  size_t Expression = 0;
  ProvenValueSet Inputs;
  ProvenValueSet Values;
};

struct CallXContextEvidence {
  size_t CallerSlot = 0;
  size_t CalleeEntrySlot = 0;
  size_t CallXSlot = 0;
  CallXContextResult Result = CallXContextResult::UnknownTarget;
  std::optional<va_t> TargetAddress;
  std::optional<size_t> TargetSlot;
  bool TargetIsContinuation = false;
  CallXMissingFact Missing;
  ProvenValueSet TargetValueAlternatives;
  size_t SummaryID = 0;
  std::optional<size_t> CallerSummaryID;
  bool IsRootContext = false;
  bool BeyondEntryBlock = false;
  bool EntryPrefixOnly = false;
  bool ReturnedWordTarget = false;
  /// Proven by replaying this caller's known CFG path to its first call;
  /// the generic callee's return and memory effects remain unchanged.
  bool CallerSeededFirstCall = false;
  bool GeneralizedInputs = false;
  CallXInputGeneralization InputGeneralization = CallXInputGeneralization::None;
  std::optional<size_t> InputExpression;
  std::vector<CallXInputExpressionValue> InputExpressionValues;
};

enum class CallXSummaryBarrier : uint8_t {
  None,
  RecursiveCall,
  CallDepth,
  UnknownTarget,
  UnsupportedRawEntry,
  SummaryBudget,
  NonReturningCall,
};

/// Correspondence between two completed results, not permission to reuse the
/// replacement summary for a new input. Captures remain in summary scope; the
/// old caller has already bound OriginalCapture to its own object identity.
struct CallXCompletedResultBinding {
  int64_t FrameOffset = 0;
  size_t SummaryCapture = 0;
  size_t OriginalCapture = 0;
};

struct CallXSummaryEdge {
  size_t CallerSummaryID = 0;
  size_t CallerSlot = 0;
  std::optional<va_t> CallXTargetAddress;
  std::optional<size_t> CalleeSummaryID;
  std::optional<size_t> CalleeEntrySlot;
  CallXSummaryBarrier Barrier = CallXSummaryBarrier::None;
  bool LegacyRuntime = false;
  bool PreservedOlderFrames = false;
  bool AppliedMemoryEffects = false;
  size_t AppliedStoredValues = 0;
  size_t InstantiatedTaggedOutputCases = 0;
  bool InstantiatedReturnInputExpression = false;
  std::optional<size_t> InstantiatedCopySlot;
  uint64_t InstantiatedCopyBytes = 0;
  size_t InstantiatedMemoryPathInstructions = 0;
  size_t InstantiatedMemoryPathStores = 0;
  bool GeneralizedInputs = false;
  CallXInputGeneralization InputGeneralization = CallXInputGeneralization::None;
  std::optional<CallXCompletedResultBinding> CompletedResultBinding;
  // A completed edge kept its original opaque memory transfer while moving
  // its equal scalar result and fully covered target proofs to a sibling.
  // The sibling's additional memory facts do not apply to this old call.
  bool CompletedOpaqueMemory = false;
};

enum class CallXMemoryWriteBase : uint8_t {
  InputRegister,
  FramePointer,
  Absolute,
  UnsignedRange
};

struct CallXMemoryWrite {
  CallXMemoryWriteBase Base = CallXMemoryWriteBase::InputRegister;
  unsigned Register = 0;
  va_t Address = 0;
  int64_t Offset = 0;
  uint64_t Size = 0;
};

/// Input-memory facts a deferred load must discard before reading. This is
/// a may-write footprint, never a claim that formal pointers cannot alias.
struct CallXInputMemoryGuard {
  bool WritesCalleeFrames = false;
  bool WritesUnknownMemory = false;
  std::vector<CallXMemoryWrite> Writes;
};

struct CallXFunctionSummary {
  size_t ID = 0;
  size_t EntrySlot = 0;
  uint16_t InputRegisterMask = 0;
  bool ReadsInputMemory = true;
  uint16_t ReuseInputRegisterMask = 0;
  bool ReuseReadsInputMemory = true;
  RegisterState Inputs{};
  std::vector<std::pair<unsigned, ProvenValueSet>> InputAlternatives;
  RegisterValue ReturnValue;
  ProvenValueSet ReturnAlternatives;
  /// Generic return carrier, relative to this summary's entry memory/inputs.
  std::optional<size_t> ReturnValueExpression;
  std::optional<std::pair<unsigned, int64_t>> ReturnInputExpression;
  /// Complete finite affine entry-input/constant origins, when non-singleton.
  /// These are inline expressions, not frame coordinates or DAG references.
  std::vector<CallXInputExpression> ReturnInputAlternatives;
  bool MayReturn = false;
  bool IsRoot = false;
  bool GeneralizedInputs = false;
  // Caller-visible effects after a matched return. Temporary stores whose
  // exact original bytes are restored need not clobber the caller snapshot.
  bool PreservesCallerMemory = false;
  bool WritesOnlyOwnAndChildFrames = false;
  bool MayWriteUnknownMemory = true;
  bool MayWriteCalleeFrames = false;
  std::vector<CallXMemoryWrite> MemoryWrites;
  size_t MinimumDepth = 0;
  size_t InputScratchWords = 0;
  size_t InputNarrowScalarCells = 0;
  size_t OutputScratchWords = 0;
  size_t OutputNarrowScalarCells = 0;
  size_t OutputParameterizedWords = 0;
  size_t OutputNarrowParameterizedFields = 0;
  size_t OutputFieldValueExpressions = 0;
  size_t OutputMemoryCopies = 0;
  size_t OutputTaggedCases = 0;
};

struct CallXContextReport {
  /// Every result in this report additionally requires the explicit validated
  /// contiguous input contract at the loader entry. This never applies to an
  /// ordinary call to that address and never makes input memory immutable.
  bool AssumesValidContiguousInput = false;
  bool AssumesZeroHeapWord = false;
  /// The selected host runtime honors catalogued Never-returning syscalls.
  /// Ordinary reports allow a user-supplied host callback to return instead.
  bool AssumesNeverReturningSyscalls = false;
  std::vector<size_t> UnresolvedCallXSlots;
  size_t EntryPrefixCallXCount = 0;
  ScratchFlowPrecision PrefixScratchPrecision = ScratchFlowPrecision::Exact;
  std::vector<CallXContextEvidence> Contexts;
  std::vector<CallXFunctionSummary> Summaries;
  std::vector<CallXSummaryEdge> SummaryEdges;
  size_t InstructionVisits = 0;
  size_t CheckedReplayInstructionVisits = 0;
  size_t DeferredCheckedReplays = 0;
  size_t SummaryCacheHits = 0;
  uint64_t PeakRetainedBytes = 0;
  bool SpecializationBudgetExhausted = false;
  size_t ProjectedRegisters = 0;
  size_t ProjectedScratchSnapshots = 0;
  size_t InputDependencyVisits = 0;
  size_t SummaryCacheEvictions = 0;
  size_t GeneralizedPublishedSummaries = 0;
  size_t UnblockedRecursionRetries = 0;
  size_t EquivalentGenericReuses = 0;
  size_t EquivalentSpecializedReuses = 0;
  size_t CoveringSpecializedReuses = 0;
  size_t SkippedNonCallXRootSpecializations = 0;
  size_t SkippedConstantBranchSuccessors = 0;
  size_t CanonicalizedFrameInputs = 0;
  std::vector<UnsignedValueRange> CapturedAddresses;
  std::vector<CallXInputExpression> InputExpressions;
  std::vector<CallXInputMemoryGuard> InputMemoryGuards;
  size_t InstantiatedTargetInputExpressions = 0;
  size_t InstantiatedStoredValueInputExpressions = 0;
  size_t InstantiatedReturnInputExpressions = 0;
  size_t ReturnReachabilityVisits = 0;
};

struct CallXContextOptions {
  /// Condition the query on an entry buffer accepted by
  /// validateSerializedInput for Program.RuntimeAccountABI. The query has no
  /// runtime bytes to validate: callers must check each concrete input before
  /// applying its conditional evidence. Default analysis accepts arbitrary
  /// input bytes and makes no such assumption.
  bool AssumeValidContiguousInput = false;
  /// Condition only the initial word at kHeapStart on validateZeroHeapWord.
  /// Allocator behavior and subsequent values follow ordinary guest transfers.
  bool AssumeZeroHeapWord = false;
  /// Condition the query on the selected host runtime never returning from
  /// catalogued syscalls whose audited return kind is Never. A custom host
  /// callback may violate this contract; default analysis permits that.
  bool AssumeNeverReturningSyscalls = false;
};

/// Analyze complete recognized function CFGs with context-keyed summaries.
/// Pre-call parameters and typed memory enter the callee; converged returns
/// provide r0 and memory, while the canonical ABI clobbers r1-r5 and restores
/// r6-r10. Loops meet all paths. Recursive/unknown calls havoc their effects;
/// unknown indirect entries and other callers remain open.
/// Specialization exhaustion reuses completed generic summaries and records
/// precision loss. Generic-analysis/output exhaustion fails the whole query;
/// no provisional target or unfinished summary is published.
llvm::Expected<CallXContextReport>
recoverCallXContexts(const SBFProgram &Program,
                     const CallXContextOptions &Options = {});

llvm::json::Object callXContextReportJSON(const SBFProgram &Program,
                                          const CallXContextReport &Report);

} // namespace neverd::sbf

#endif // NEVERD_SBF_ANALYSIS_SBFCALLXCONTEXTS_H
