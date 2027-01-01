//===- Limits.h - Component limits and defaults -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resource ceilings, work budgets and defaults owned by this component.
/// Binary layouts and instruction/ABI constants remain with their models.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_LIMITS_H
#define NEVERD_PIPELINE_LIMITS_H

#include "neverd/analysis/Limits.h"

#include <cstddef>
#include <cstdint>

namespace neverd {

// include/neverd/pipeline/BytecodeRecovery.h
inline constexpr uint64_t BytecodeRecoveryInputLimit = 64 * 1024 * 1024;

} // namespace neverd

namespace neverd::limits::pipeline {

/// Bounded explicit protected-mode C dispatch selection and emitted source.
inline constexpr size_t kX86LegacySourceRequestBytes = 4u << 20;
inline constexpr size_t kX86LegacySourceBytes = 128u << 20;
inline constexpr size_t kX86LegacySourceInstructions = 65536;

// lib/pipeline/BytecodeSourceEvidence.cpp
inline constexpr size_t kBytecodeSourceEvidenceBindBytecodeSourceEvidenceWork =
    100000;

// lib/pipeline/NativeSourceHints.cpp
inline constexpr size_t kNativeSourceHintsNativeOutputFrameEffectsBudget =
    262144;
inline constexpr size_t
    kNativeSourceHintsValidateSwiftValueConstructorBindingsBudget = 262144;
inline constexpr size_t
    kNativeSourceHintsValidateSwiftOpaqueValueBindingsBudget = 262144;
inline constexpr size_t
    kNativeSourceHintsValidateSwiftConsumedInputBindingsBudget = 262144;
inline constexpr size_t
    kNativeSourceHintsValidateNativeSwiftReceiverBindingsBudget = 100000;
inline constexpr size_t
    kNativeSourceHintsValidateObjCByValueCopyBindingsBudget = 100000;
inline constexpr size_t
    kNativeSourceHintsValidateSwiftWitnessFrameBindingsBudget = 262144;
inline constexpr size_t kNativeSourceHintsCurrentNativeSwiftErrorCalleeBudget =
    262144;
inline constexpr size_t
    kNativeSourceHintsValidateNativeSwiftErrorBindingsBudget = 262144;
inline constexpr size_t
    kNativeSourceHintsObservedNativeFourDoubleReturnsBudget = 262144;
inline constexpr size_t kNativeSourceHintsObservedNativeFourWordReturnsBudget =
    262144;
inline constexpr size_t kNativeSourceHintsRefineNativeFourWordReturnHintBudget =
    262144;
inline constexpr size_t kNativeSourceHintsByteBudget = 100000;

// lib/pipeline/NativeSourceIntegerPrefixReturn.h
inline constexpr size_t
    kNativeSourceIntegerPrefixReturnHasNativeSourceIntegerPrefixReturnBudget =
        100000;

// lib/pipeline/PipelineCallAbi.cpp
/// The callees next in a restricted run's signature read
/// (omittedDirectCalleeSignatures) that are lifted and converted together on
/// the pipeline workers before the read takes them in queue order. Each holds
/// a whole conversion until its turn; the breadth-first levels of a selection
/// rarely exceed this, so it bounds that memory without serializing them.
inline constexpr size_t kPipelineCallAbiCalleeReadAhead = 64;
/// Optional descendants read after every direct target of a restricted
/// selection. Each body is converted, probed and recovered with the run;
/// bounding this expansion prevents a small selection walking a whole image.
/// The selected functions' own direct targets are required work and do not
/// consume this allowance or the aggregate descendant-operation allowance.
inline constexpr size_t kPipelineCallAbiMaxTransitiveCalleeReads = 32;
/// Whether a replica's callee prefill goes on to solve the signatures of the
/// bodies it read image-wide (stepGlobalCalleeSignatures), which runs then
/// install instead of probing and recovering those callees again around
/// their own selection.  On the 300-function ntoskrnl 19041.6456 sample the
/// callees a run reads at 32 reads end with the summaries and recoveries an
/// unbounded read gives them, which is what the solve gives a callee it
/// read every callee of.
inline constexpr bool kPipelineCallAbiGlobalSignatures = true;
/// Bodies one step of that solve probes or recovers at least, on the
/// pipeline's workers: about as long as a decompile of a median function.
inline constexpr size_t kPipelineCallAbiGlobalSignatureStepBodies = 256;
/// Rounds of forwarder propagation the solve takes at most; past them it
/// gives no body a signature and runs read every callee themselves.
inline constexpr size_t kPipelineCallAbiGlobalSignatureMaxRounds = 64;
/// Fewest such callees worth a worker batch. Each is a whole function's lift
/// and MedIR conversion, so two already outweigh starting the workers.
inline constexpr size_t kPipelineCallAbiMinParallelCalleeReads = 2;
/// Fewest bodies, the run's own and kept ones without a probe their run's
/// summaries hold, that the forwarder fixed point probes together on the
/// workers before it starts (propagateForwardedCallArities).  Each probe
/// recovers a copy of one body; a few cost less than starting the workers and
/// copying their summaries, as a revisit's or a small selection's usually
/// are.
inline constexpr size_t kPipelineCallAbiMinSpeculativeProbes = 8;

// lib/pipeline/PipelineCallAbiDetail.h
inline constexpr size_t kPipelineCallAbiDetailMaxProbes = 16;
inline constexpr size_t kPipelineCallAbiDetailMaxConversions = 4;
/// The omitted-callee memo's bodies take up to an eighth of the host's
/// physical memory (OmittedCalleeMemo::maxBytes), between these bounds.  The
/// share and ceiling let a large host's replica read ahead every callee of an
/// image the size of ntoskrnl, with the source stack preparation of the ones
/// a run may follow: 5.3 GB for its 19,484 callees, under the three-quarter
/// mark of an eighth of 64 GiB.
inline constexpr size_t kPipelineCallAbiDetailMaxBytes = size_t{2048} << 20;
inline constexpr uint64_t kPipelineCallAbiDetailMaxBytesCeiling = uint64_t{8192}
                                                                  << 20;
inline constexpr uint64_t kPipelineCallAbiDetailMemoryShare = 8;

// lib/pipeline/PipelineFormattedCalls.cpp
/// The distinct constants a register may hold where paths join, as the scan
/// follows them into a block, and the rounds it joins a function's blocks
/// for before it gives up: a cross-jumped call's format comes from a few
/// paths.
inline constexpr size_t kPipelineFormattedCallsMaxJoinedFormatConstants = 4;
inline constexpr size_t kPipelineFormattedCallsMaxFormatJoinRounds = 8;
inline constexpr uint32_t kPipelineFormattedCallsMaxUnits = 65536;
/// The operations of a block up to a call several paths share that each path
/// may take a copy of, and the paths that may: a compiler merges the few
/// instructions that set the last arguments up.
inline constexpr size_t kPipelineFormattedCallsMaxSharedOps = 256;
inline constexpr size_t kPipelineFormattedCallsMaxSharedPaths = 16;
/// Bound optional caller observations per source projection: executable
/// bytes searched for direct branches, distinct omitted or selected frames,
/// and their combined encoded size. Exhaustion supplies no observations.
inline constexpr size_t kSourceCallerScanBytes = 8u << 20;
inline constexpr size_t kSourceCallerFrames = 16;
inline constexpr size_t kSourceCallerFrameBytes = 128u << 10;

// lib/pipeline/PipelineHighIR.cpp
/// Optional library expression matching, independent of statement navigation.
inline constexpr size_t kPipelineHighIRMaxExpressionObservations = 100000;
inline constexpr size_t kPipelineHighIRSourceWorkBudget = 250000;

// lib/pipeline/PipelineIncomingStack.cpp
inline constexpr size_t kIncomingStackLeafOperations = 256;
inline constexpr size_t kIncomingStackLeafCallees = 32;

// lib/pipeline/PipelineSourceInline.cpp
// Source call arguments can contain a short chain of ABI carrier casts.
inline constexpr unsigned kSourceInlineOperandDepth = 16;
// An interactive source view can include the root and its EH continuations.
inline constexpr size_t kSourceInlineRoots = 8;
// Recover only a small set of complete support bodies on this lazy path.
inline constexpr size_t kSourceInlineCallees = 4;
// Exclude large helpers before expansion; cap aggregate duplicated IR too.
inline constexpr size_t kSourceInlineBodyOperations = 1024;
inline constexpr size_t kSourceInlineExpansionOperations = 16384;

// lib/pipeline/PipelineLibraryRecognition.cpp
inline constexpr size_t kPipelineLibraryRecognitionConflictWork = 250000;
inline constexpr size_t
    kPipelineLibraryRecognitionPipelineRecognizeLibrariesWork = 250000;

// lib/pipeline/PipelineLowIR.cpp
// A selected kernel function can share a linked image with hundreds of
// thousands of unrelated data relocations. Bound their lazy target/slot
// index to 16 MiB; per-query owner and evidence limits remain independent.
inline constexpr size_t kPipelineLowIRMaxDataPointerIndexEntries = 1u << 20;
// Keep finite exact alternatives for slot-precise LOAD/STORE decisions.
// Larger joins widen to the durable owner-summary lattice above.
inline constexpr size_t kPipelineLowIRMaxExactAddressAlternatives = 16;
// Frame offsets widen the same way; without a bound a frame-walking loop
// adds one offset per fixpoint round.
inline constexpr size_t kPipelineLowIRMaxFrameOffsetAlternatives = 64;
// The module address solve joins each block's previous input once one block's
// input has lost a fact this often, which makes a non-monotone solve ascend
// and end.  Of 162,998 functions in the EH corpus and the performance inputs,
// 215 reach this bound in arbitration's solve; every other one loses a fact at
// most 22 times at a block there, and at most twice in the EH continuation
// solves.
inline constexpr size_t kPipelineLowIRAddressRetreatsBeforeJoin = 128;
// The module address solve may visit blocks this many times per operation it
// reads where that exceeds its fixed allowance; transfers and frame dataflow
// keep sixteen times the visits.  Run on every image of the EH corpus and the
// performance inputs, even where arbitration has nothing to decide, the
// inventories need at most 0.73 visits per operation (a Go arm64 runtime),
// and only three Go arm64 arbitrations need more than the fixed allowance.
inline constexpr size_t kPipelineLowIRAddressVisitsPerOp = 2;
// The inventories the EH continuations need may record one address use for
// this many operations of the module where that exceeds their fixed budget.
inline constexpr size_t kPipelineLowIROpsPerAddressUse = 16;
inline constexpr size_t kPipelineLowIRMaxOutgoingStackCells = 64;
inline constexpr size_t kPipelineLowIRMaxBytes = size_t(256) << 20;
// Table/stack proofs can dominate bodies only a few KiB long, so medium
// batches can also use independent decoders; tiny batches stay serial.
inline constexpr uint64_t kPipelineLowIRMinParallelBytes = 4096;
// Decode cost tracks a function's instruction count, which is unknown before
// the recursive-descent build runs.  Candidates are address-sorted, so the
// byte gap to the next entry is a cheap upper-bound proxy for a function's
// size; scheduling the largest gaps first keeps one giant function from
// being claimed last and serializing the tail.  The gap is clamped so an
// outsized cross-segment gap (data between the last function and the segment
// end) does not distort the ordering — it is only a scheduling hint and never
// affects the decoded result.
inline constexpr uint64_t kPipelineLowIRMaxDecodeWeight = 1ull << 20;

/// Additional signature conversions for direct tail result proofs per
/// settlement. Already retained bodies require no extra lift.
inline constexpr size_t kOmittedTailResultReads = 32;

// lib/pipeline/PipelineReturnContracts.cpp
// Each function's answer reads its callees' and its callers'.  The callers
// taken to return no value only shrink from round to round; the bound stops
// a degenerate image, which gets the answers no assumption supports.
inline constexpr unsigned kPipelineReturnContractsMaxRounds = 8;
inline constexpr unsigned kPipelineReturnContractsClassifyMaxDepth = 32;
/// Blocks walked back from one return, and on from one write of the return
/// register, for an instruction that computes the result for a return alone.
/// Past it the function shows no such instruction.
inline constexpr unsigned kReturnComputationWalkBlocks = 256;
/// SSA count definitions and PHI inputs inspected for one variable-shift arm.
inline constexpr unsigned kPipelineReturnShiftCountWork = 128;

// lib/pipeline/StateSourceBank.cpp
inline constexpr unsigned kStateSourceBankBankOffsetsBudget = 128;

// lib/pipeline/StateSourceRecovery.cpp
inline constexpr unsigned kStateSourceRecoveryResultWriteIsDeadBudget = 4096;
inline constexpr unsigned kStateSourceRecoveryPointerCandidateLoadBudget = 4096;
inline constexpr unsigned kStateSourceRecoveryPointerCandidateMatchesBudget =
    4096;
inline constexpr unsigned kStateSourceRecoveryFinishStateSourceRecoveryBudget =
    4096;

// lib/pipeline/BytecodeRecovery.cpp
inline constexpr int kBytecodeRecoveryIdentifierNameSizeLimit = 128;
inline constexpr int kBytecodeRecoveryRecoverBytecodeRangesSizeLimit = 100000;
inline constexpr uint64_t kBytecodeRecoveryRemainingOperations = 10000000;
inline constexpr uint32_t kBytecodeRecoveryRemainingInstructions = 1000000;
inline constexpr int kBytecodeRecoveryRecoverBytecodeBindingsSizeLimit = 65536;

// lib/pipeline/BytecodeSourceEvidence.cpp
inline constexpr int
    kBytecodeSourceEvidenceBindBytecodeSourceEvidenceNameSizeLimit = 512;
inline constexpr int
    kBytecodeSourceEvidenceBindBytecodeSourceEvidenceSymbolSizeLimit = 512;
inline constexpr int
    kBytecodeSourceEvidenceBindBytecodeSourceEvidenceModuleSizeLimit = 512;
inline constexpr int
    kBytecodeSourceEvidenceBindBytecodeSourceEvidenceSSizeLimit = 512;
inline constexpr int
    kBytecodeSourceEvidenceBindBytecodeSourceEvidenceArgsSizeLimit = 64;
inline constexpr int
    kBytecodeSourceEvidenceBindBytecodeSourceEvidenceASizeLimit = 1024;
inline constexpr int
    kBytecodeSourceEvidenceBindBytecodeSourceEvidenceTextSizeLimit = 4096;

// lib/pipeline/BytecodeStateSourceContract.cpp
inline constexpr int
    kBytecodeStateSourceContractReadBytecodeStateSourceContractGatewaysSizeLimit =
        256;
inline constexpr int
    kBytecodeStateSourceContractReadBytecodeStateSourceContractHexSizeLimit =
        131072;
inline constexpr int
    kBytecodeStateSourceContractReadBytecodeStateSourceContractOGetArrayWritesSizeLimit =
        128;
inline constexpr int
    kBytecodeStateSourceContractReadBytecodeStateSourceContractOGetArrayImportsSizeLimit =
        4096;
inline constexpr int
    kBytecodeStateSourceContractReadBytecodeStateSourceContractExclusionsSizeLimit =
        64;

// lib/pipeline/NativeSourceFloatingReturn.h
inline constexpr size_t kNativeSourceFloatingReturnRemaining = 262144;
inline constexpr int kNativeSourceFloatingReturnGraphFunctionBlocksSizeLimit =
    4096;
inline constexpr int kNativeSourceFloatingReturnGraphBOpsSizeLimit = 65536;
inline constexpr int kNativeSourceFloatingReturnNeedNodesSizeLimit = 4096;

// lib/pipeline/NativeSourceHints.cpp
inline constexpr int kNativeSourceHintsNativeEntryRegistersLowBlocksSizeLimit =
    16384;
inline constexpr size_t kNativeSourceHintsNativeEntryRegistersRemaining =
    262144;
inline constexpr int
    kNativeSourceHintsHasNativeSourceStateContractLowBlocksSizeLimit = 16384;
inline constexpr size_t
    kNativeSourceHintsHasNativeSourceStateContractRemaining = 262144;
inline constexpr int kNativeSourceHintsDefinedReturnPathsCountLimit = 16384;
inline constexpr size_t kNativeSourceHintsDefinedReturnPathsRemaining = 262144;
inline constexpr size_t kNativeSourceHintsNativeRecordReturnRemaining = 262144;
inline constexpr size_t kNativeSourceHintsCompleteIntegerLeafReturnRemaining =
    262144;
inline constexpr size_t
    kNativeSourceHintsCompilerRTPlatformVersionContractRemaining = 262144;
inline constexpr int
    kNativeSourceHintsObservedNativePairReturnsFunctionBlocksSizeLimit = 16384;
inline constexpr size_t kNativeSourceHintsObservedNativePairReturnsRemaining =
    262144;
inline constexpr int
    kNativeSourceHintsObservedNativeFourDoubleReturnsFunctionBlocksSizeLimit =
        16384;
inline constexpr int
    kNativeSourceHintsObservedNativeFourWordReturnsFunctionBlocksSizeLimit =
        16384;
inline constexpr int
    kNativeSourceHintsInferNativeSourceTypeHintMedParamsSizeLimit = 64;
inline constexpr int
    kNativeSourceHintsRefineNativeSourceTypeHintOriginalParametersSizeLimit =
        64;
inline constexpr int kNativeSourceHintsRefineNativeSourceTypeHintDepthLimit =
    128;
inline constexpr size_t kNativeSourceHintsRefineNativeSourceTypeHintRemaining =
    65536;
inline constexpr int
    kNativeSourceHintsRefineNativeSourceTypeHintScanScanDepthLimit = 128;

// lib/pipeline/NativeSourceIntegerPrefixReturn.h
inline constexpr int
    kNativeSourceIntegerPrefixReturnHasNativeSourceIntegerPrefixReturnPendingSizeLimit =
        100000;
inline constexpr int
    kNativeSourceIntegerPrefixReturnHasNativeSourceIntegerPrefixReturnDefinedDepthLimit =
        128;

// lib/pipeline/Pipeline.cpp
inline constexpr int kPipelineRecordLineSizeLimit = 192;
inline constexpr int kPipelineNativePipelineTraceCountLimit = 32;

// lib/pipeline/PipelineLibraryRecognition.cpp
inline constexpr int
    kPipelineLibraryRecognitionReturnedEntryRegisterCountLimit = 4096;
inline constexpr int
    kPipelineLibraryRecognitionReturnedEntryRegisterDepthLimit = 64;
inline constexpr int
    kPipelineLibraryRecognitionPipelineRecognizeLibrariesCallsSizeLimit = 128;

// lib/pipeline/PipelineLowIR.cpp
// Optional i386 register-effect proofs for repeated omitted calls. Keep
// both the number of probes and each physical code range bounded.
inline constexpr size_t kI386RepeatedLeafTargets = 32;
inline constexpr size_t kI386RepeatedLeafBytes = 256;
inline constexpr int kPipelineLowIRComputeCallRegisterEffectsBatchSizeSelected =
    32;
inline constexpr int kPipelineLowIRComputeCallRegisterEffectsBatchSizeDefault =
    8;

// lib/pipeline/PipelineOptimize.cpp
inline constexpr int kPipelineOptimizePrivateFrameDisplacementWorkLimit =
    frame_access::kMaxFrameAddressSteps;
inline constexpr int kPipelineOptimizeReturnDependsOnProvenLoadSeenSizeLimit =
    frame_access::kMaxReturnVisited;
inline constexpr int kPipelineOptimizeReturnDependsOnProvenLoadWorkSizeLimit =
    frame_access::kMaxReturnWork;

// lib/pipeline/PipelineSEHRuntimeMemory.cpp
inline constexpr int
    kPipelineSEHRuntimeMemoryCollectLowSEHRuntimeMemoryWritableImageRangesSizeLimit =
        256;

// lib/pipeline/PipelineStructReturn.cpp
inline constexpr int kPipelineStructReturnsWholeVectorIsWideVecDepthLimit = 8;
/// Operations a search from a forwarder's RETURN back to the call it forwards
/// may pass, its only-predecessor blocks included.
inline constexpr int kStructReturnForwarderScanOps = 64;
/// Forwarders a record return of a routine no unit holds is proven through:
/// a routine returning what a call returned, whose callee may do so too.
inline constexpr int kStructReturnForwarderDepth = 4;

// lib/pipeline/PipelineWideIntReturn.cpp
inline constexpr int kPipelineWideIntReturnResolveCallTargetVADepthLimit = 8;

// lib/pipeline/StateSourceBank.cpp
inline constexpr int kStateSourceBankBankOffsetsResultBankSizeLimit = 32;
inline constexpr int kStateSourceBankEligibleFSizeLimit = 1024;
inline constexpr int kStateSourceBankEligibleFGetInstructionCountLimit = 16384;
inline constexpr int kStateSourceBankForwardTransferWorkLimit = 1048576;
inline constexpr int kStateSourceBankForwardTransferValuesSizeLimit = 512;
inline constexpr int kStateSourceBankRefineBankAccessesBytesLimit = 4096;
inline constexpr int kStateSourceBankRefineBankAccessesMSizeLimit = 4096;
inline constexpr int kStateSourceBankRefineBankAccessesWorkLimit = 65536;

// lib/pipeline/StateSourceRecovery.cpp
inline constexpr int kStateSourceRecoveryIdentifierNameSizeLimit = 128;
inline constexpr int kStateSourceRecoveryNormalReturnConstantDepthLimit = 64;
inline constexpr int kStateSourceRecoveryResultWriteIsDeadCheckDepthLimit = 128;
inline constexpr int kStateSourceRecoveryAdvisoryAddressDepthLimit = 64;
inline constexpr int kStateSourceRecoverySelectorCandidateDepthLimit = 64;
inline constexpr int kStateSourceRecoveryExposeBankLoadSlicesSizeLimit = 4096;
inline constexpr int kStateSourceRecoveryLocalizeBankBytesLimit = 4096;
inline constexpr int kStateSourceRecoveryLocalizeBankFGetInstructionCountLimit =
    16384;
inline constexpr int kStateSourceRecoveryLocalizeBankCallsSizeLimit = 256;
inline constexpr int
    kStateSourceRecoveryLocalizeBankUint64TBytes2CallsSizeReturnsSize1Limit =
        262144;
inline constexpr int kStateSourceRecoveryLocalizeBankWorkLimit = 65536;
inline constexpr int
    kStateSourceRecoveryPrepareStateSourceRecoveryCStateBytesLimit = 65536;
inline constexpr int
    kStateSourceRecoveryPrepareStateSourceRecoveryCGatewaysSizeLimit = 256;
inline constexpr int
    kStateSourceRecoveryPrepareStateSourceRecoveryImageBytesSizeLimit = 65536;
inline constexpr int
    kStateSourceRecoveryPrepareStateSourceRecoveryGImportsSizeLimit = 4096;
inline constexpr int
    kStateSourceRecoveryPrepareStateSourceRecoveryGExcludedArgumentsSizeLimit =
        64;
inline constexpr int
    kStateSourceRecoveryPrepareStateSourceRecoveryGWritesSizeLimit = 128;
inline constexpr int
    kStateSourceRecoveryFinishStateSourceRecoveryCandidateEncodedSizeLimit =
        512;

// lib/pipeline/evidence/ConstantStores.cpp
inline constexpr int
    kConstantStoresProjectNativeConstantStoresImageSymbolsSizeLimit = 65536;
inline constexpr int
    kConstantStoresProjectNativeConstantStoresCResultInstructionsLimit = 32;
inline constexpr int kConstantStoresProjectNativeConstantStoresOpsSizeLimit =
    32;

// lib/pipeline/StateSourceRecovery.cpp
inline constexpr int kStateSourceRecoveryFinishStateSourceRecoveryRoundLimit =
    3;

// lib/pipeline/evidence/ConstantStores.cpp
inline constexpr int kConstantStoresProjectNativeConstantStoresPCStartLimit =
    256;

// lib/pipeline/evidence/ConstantStores.cpp
inline constexpr int kMaxNativeConstantStoreSteps = 1000000;

// lib/pipeline/evidence/ConstantStores.cpp
inline constexpr int kMaxNativeConstantStoreEntryDistance = 65536;

// lib/pipeline/BytecodeStateSourceContract.cpp
inline constexpr int kMaxBytecodeSourceStateOffset = 65536;

// lib/pipeline/evidence/ConstantStores.cpp
inline constexpr int kMaxConstantStoreDisplacement = 4096;

// lib/pipeline/PipelineStructReturn.cpp: the rounds that prove the integer
// pairs of a single-register convention's routines, each remodeling the
// calls the last proved.
inline constexpr int kSingleRegisterPairRoundLimit = 8;

// lib/pipeline/PipelineStructReturn.cpp: the rounds that prove the records
// arm64 routines return from what their callers read, each remodeling the
// calls the last proved (recoverStructReturnFromBody).
inline constexpr int kStructReturnFromBodyRoundLimit = 8;

// lib/pipeline/WasmAnalysis.cpp
/// Separate ceilings for validated instructions and locals per query,
/// control state per summary, and per-site replay including call bindings.
inline constexpr size_t kWasmFlowWork = 256u << 10;
/// Keep the address history in a single evidence row bounded.
inline constexpr unsigned kWasmOriginSteps = 16;

// lib/pipeline/WasmRecovery.cpp
/// Through a forwarding wrapper and its accessor when projecting fields.
inline constexpr unsigned kWasmFieldCallDepth = 2;
/// The most bytes of a WebAssembly module's linear memory data that the C
/// writer's image maps, run by run in address order; later runs are left
/// unmapped.
inline constexpr uint64_t kMaxWasmMappedDataBytes = uint64_t(64) << 20;
/// The most slots of a WebAssembly table the C writer's image maps; a larger
/// table has no value in the C.
inline constexpr uint64_t kMaxWasmMappedTableElements = uint64_t(1) << 20;

} // namespace neverd::limits::pipeline

#endif // NEVERD_PIPELINE_LIMITS_H
