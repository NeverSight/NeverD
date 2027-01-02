//===- Pipeline.h - Decompilation pipeline ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares the Pipeline class that orchestrates the full decompilation
/// flow: decode -> LowIR -> MedIR -> HighIR (or LLVM IR for patch/lift
/// modes).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_PIPELINE_H
#define NEVERD_PIPELINE_PIPELINE_H

#include "neverd/analysis/InterpreterSpecialization.h"
#include "neverd/analysis/arch/x86_64/InterpreterMachineSourceABI.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/evm/EVMIR.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceMap.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/FormattedCall.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/X86/X64HandlerArguments.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ObjC/ObjCBlockCallHints.h"
#include "neverd/pass/Limits.h"
#include "neverd/pass/ir/simplify/SymSimplifyPass.h"
#include "neverd/pipeline/SourceViewOptions.h"
#include "neverd/sbf/SBFIR.h"
#include "neverd/solver/SymSynthVerifier.h"
#include "neverd/support/SharedValue.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Passes/OptimizationLevel.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace llvm {
class raw_ostream;
}

namespace neverd {

class PipelineTestPeer;

class Decoder;
class LLVMSourceMap;
class X87CallGraphCache;

/// What Pipeline::warmAnalysisCache left in a session's analysis cache.
struct AnalysisCacheWarmup {
  /// The functions whose bodies the cache holds for later runs.
  size_t Prepared = 0;
  /// The cache refused a body it could hold only by evicting one.
  bool Full = false;
};

struct OmittedCalleeMemo;
struct ImageImportCounts;
struct LowSEHWritableImageRanges;
namespace libc {
class StackProbeIndex;
} // namespace libc

/// Optional facts for consecutive restricted x64, i386, AArch64 and ARM
/// analyses of an unchanged image. Owns the indexes borrowed by bounded
/// machine-graph/body caches and, once Pipeline::prepareCallSummaries solves
/// them, the image's call-register summaries; not output IR. The
/// image and debug context must outlive the cache; reset it before changing
/// either, including symbols, exception metadata, bytes or analysis policy.
/// Function selection may vary. Pipeline checks the exact function-entry and
/// verified-entry inventories. It keeps the facts of the symbol inventory,
/// which every symbol start and warming share, apart from those of a selection
/// that adds its own entry, so passing through such a selection leaves them in
/// place.  It reads that inventory from the image's symbols once for the cache.
/// Additive CodeRefTargets publication is allowed, as for the raw graph cache.
/// Import-address names are image facts too. A run overlays the names of the
/// functions it lifts, and their debug and thunk names, and removes that
/// overlay before it returns. forgetDeclarations does not drop them.
/// Use from one pipeline invocation at a time; its internal workers join before
/// run() returns. Other architectures and whole-image runs stay local.
class PipelineAnalysisCache {
public:
  PipelineAnalysisCache() = default;
  PipelineAnalysisCache(const PipelineAnalysisCache &) = delete;
  PipelineAnalysisCache &operator=(const PipelineAnalysisCache &) = delete;
  /// An optional lower ceiling for each retained body/graph cache. This
  /// survives image resets and never limits the work of a selected function.
  void setRetentionLimit(size_t Bytes) {
    reset();
    RetentionLimit = Bytes ? Bytes : SIZE_MAX;
  }
  void reset() {
    Facts.reset();
    SelectionFacts.reset();
    Inventory.reset();
    CalleeSignatures.reset();
    ImportCounts.reset();
  }
  /// Drops what reads the program's declarations, which change without the
  /// image or its debug information changing.
  void forgetDeclarations() { ImportCounts.reset(); }
  /// Drops what reads the prototypes the debug context binds to functions'
  /// names, which a declaration hides or gives back while the context stays:
  /// the image's call summaries, whose solve reads the prototypes of the
  /// routines the image exports, and the import counts.  What the facts hold
  /// of bodies, names and the image stays: callee effects, no-return proofs
  /// and call graphs read no prototype, nor does the callee memo take a body
  /// whose reads changed.
  void forgetPrototypes();

private:
  friend class Pipeline;
  friend class PipelineTestPeer;
  struct Impl;
  struct SymbolInventory;
  size_t RetentionLimit = SIZE_MAX;
  std::shared_ptr<OmittedCalleeMemo> calleeSignatures();
  std::shared_ptr<Impl> Facts;
  /// The latest selection whose entries the symbol inventory lacks.
  std::shared_ptr<Impl> SelectionFacts;
  std::shared_ptr<const SymbolInventory> Inventory;
  /// The callees' signature bodies of restricted runs on any architecture
  /// (PipelineResult::CalleeSignatureMemo).
  std::shared_ptr<OmittedCalleeMemo> CalleeSignatures;
  /// The prototype counts and stack-slot identities of every image import
  /// (PipelineResult::OmittedCalleeArgumentCounts/OmittedCalleeStackArgs).
  std::shared_ptr<const ImageImportCounts> ImportCounts;
};

struct PipelineOptions {
  /// Read-only library presentation rules. These never supply a source ABI,
  /// rewrite a body, or authorize a runtime model. The snapshot must outlive
  /// run(); nullptr retains the existing analysis without annotations.
  const std::map<std::string, sigs::LibraryFeaturePack> *LibraryFeatures =
      nullptr;
  /// Experimental source recovery of one interpreter entry. Requires exactly
  /// one OnlyFunctionEntries element; never authorizes binary patching.
  std::optional<analysis::SpecializationOptions> InterpreterSpecialization;
  /// Source storage only. Extended layouts require explicit machine recovery.
  analysis::InterpreterMachineSourceABIKind InterpreterMachineABI =
      analysis::InterpreterMachineSourceABIKind::ScalarV1;
  bool DumpLow = false;
  bool DumpMed = false;
  bool DumpHigh = false;
  bool DumpLlvm = false;
  bool EmitDumpOutput = true;
  bool NoOpt = false;
  /// Source views keep each x86 floating instruction's MXCSR effect in every
  /// function, as lifting and patching do. By default a function that leaves
  /// the floating environment alone reads as C's operations
  /// (readX86FloatingAsC), which keep its numbers but not the status flags
  /// its caller may read, a NaN's sign and payload, or an operation nothing
  /// reads. Recompiled C that must reproduce those asks for this.
  bool ExactFloatingEnvironment = false;
  /// Optional HighIR expression rewriting; machine/ABI recovery is unaffected.
  bool SymbolicHighC = false;
  /// Whole-program LLVM-to-C source runs the symbolic optimizer, as
  /// SourceViewOptions::Symbolic does for one function.  Binary lifting and
  /// patching never do.
  bool SymbolicLLVMSource = false;
  /// Native source views may postpone HighIR projection after shared ABI and
  /// return recovery. Patch/lift, VM routes and DumpHigh retain eager behavior.
  bool DeferHighIR = false;
  /// A native view of the control-flow graphs alone may postpone everything
  /// after LowIR as well (resumeMedIR), under the same restrictions.
  bool DeferMedIR = false;
  /// Prepare and verify the same machine ABI MedIR consumed by the LLVM
  /// backend, then stop before any HighIR or LLVM emission. Native analysis
  /// only; incompatible with source, patch/lift and interpreter output modes.
  bool MedAnalysisOnly = false;
  bool PatchMode = false;
  bool LiftMode = false;
  /// A native lift may return the fully prepared machine MedIR without
  /// emitting its LLVM module. Lift admission and ABI recovery still apply.
  bool EmitLiftedLLVM = true;
  /// Versioned allocation and release imports accepted by the static scan.
  /// Source emission and native rewriting do not consume this model.
  std::set<va_t> StaticAllocatorSlots;
  std::set<va_t> StaticReleaseSlots;
  /// Retain native emission observations through LLVM replacement/deletion.
  /// This sidecar does not enable source-only transformations or infer origins
  /// for optimizer-created values.
  bool RetainLLVMSourceObservations = false;
  /// LLVM-to-C uses the LLVM route without authorizing source-only rewrites
  /// for binary lifting or patching.
  bool SourceProjection = false;
  size_t MaxFunctions = 0;
  /// When non-empty, only these entries are lifted to Low/Med/High IR.
  /// Detection still reads image metadata; this bounds work for single-function
  /// CLI export on large PEs. Callers that later need a different subset must
  /// run a new pipeline.
  std::set<va_t> OnlyFunctionEntries;
  /// Selected functions a machine-faithful lift keeps in their analysis
  /// view, as printed C reads one whose native SEH scope lowering did not
  /// take (unloweredNativeSEHSelections).
  std::set<va_t> AnalysisViewEntries;
  /// A run restricted to OnlyFunctionEntries fails with the first of them
  /// MedIR refuses, as a view of that function should. A unit written of
  /// them as the whole program is written (neverd_decompile_functions)
  /// instead leaves each refused one out and names it in its audit, as a
  /// whole-image run does.
  bool OmitRefusedFunctions = false;
  /// A unit that names each function it leaves out (a whole LLVM C unit,
  /// lifted IR text) declares a function only when the LLVM emitter refuses
  /// its body, and emits the others, recording why in the function's audit
  /// (LLVMDiagnostic). Patching, whose output names nothing it leaves out,
  /// fails at such a body instead.
  bool OmitRefusedLLVMBodies = false;
  /// The user's function edits: an address made the entry of a function
  /// (true) or no longer one (false).  Whole-program detection follows them;
  /// a restricted run lifts its OnlyFunctionEntries.
  std::map<va_t, bool> FunctionEdits;
  /// Function entries the caller already found in the image beyond its
  /// symbols, as a session's function discovery lists them. The callees a
  /// run omits are read at them for their call contracts, and the lifts of
  /// those bodies stop at one another; no run's own boundaries change.
  std::shared_ptr<const std::set<va_t>> KnownFunctionEntries;
  /// Explicit declarations for source rendering, including LLVM-to-C. Machine
  /// lifting, patching and analysis never consume them as ABI evidence.
  std::map<va_t, SourceFunctionTypeHint> SourceTypeHints;
  /// Exact semantic declarations used only when binding calls to a callee.
  /// This is distinct from SourceTypeHints: compiler-generated thunks may
  /// have a public call contract whose machine body contains incidental live
  /// registers that are not source parameters.
  std::map<va_t, SourceFunctionTypeHint> SourceCalleeTypeHints;
  std::map<va_t, std::map<SourceCallOccurrenceKey, SourceCallTypeHint>>
      SourceCallSiteHints;
  std::map<va_t, SourceStackFrame> SourceStackFrames;
  /// Source-only descriptor and ownership proofs for captured block calls.
  std::map<va_t, ObjCBlockCaptureCallFields> ObjCBlockCaptureFields;
  /// Source-only receiver roots from authenticated invoke/descriptor pairs.
  std::map<va_t, std::map<unsigned, ObjCReceiverTypeHint>>
      ObjCBlockParameterReceivers;
  /// Exact method receiver identities stored in proven block captures.
  std::map<va_t, std::map<uint64_t, ObjCReceiverTypeHint>>
      ObjCBlockCaptureReceivers;
  std::string OutputFile;
  evm::Hardfork EVMFork = evm::Hardfork::Latest;
  bool EVMStrict = true;
  /// Auto-detection preserves the selected chain profile's activation range;
  /// a concrete override explicitly selects the pinned upstream toolchain's
  /// offline version range.
  sbf::Version SBFVersion = sbf::Version::Auto;
  bool SBFStrict = true;
  /// The runtime a recovered Solana program is described against. It is
  /// separate from SBFVersion because the version comes from the file and this
  /// does not: no chain is named anywhere in a program.
  sbf::RuntimeProfile SBFProfile;
  const sbf::AnchorIdl *SBFIdl = nullptr;
  /// Unit-test-only override for the module jump-table evidence budget.  The
  /// production default remains the compiled safety limit; unlike the former
  /// environment variable, ordinary process state cannot silently alter lift
  /// semantics.
  std::optional<size_t> JumpTableEvidenceBudgetForTesting;
  /// Unit-test-only override for the bounded dataflow and fixed-point work
  /// used to recover Windows catch-funclet continuation roots.  Production
  /// callers always use the compiled safety limit.
  std::optional<size_t> EHContinuationEvidenceBudgetForTesting;
  /// Unit-test-only: when set, a run adds the number of functions its module
  /// jump-table and continuation rebuilds lift again.  Production callers
  /// leave it null; it never changes what a run lifts.
  size_t *RebuiltFunctionsForTesting = nullptr;
  /// Unit-test-only: when set, a run adds the number of x87 call graph builds
  /// its first batch made, each a lift of a function the batch also builds or
  /// a callee outside it.  Production callers leave it null; it never changes
  /// what a run lifts.
  size_t *X87GraphBuildsForTesting = nullptr;
  /// Borrowed for this run only. See PipelineAnalysisCache's lifetime and
  /// invalidation contract; nullptr preserves independent analysis.
  PipelineAnalysisCache *AnalysisCache = nullptr;

  /// Display recovery may use tentative control-flow and stack relationships.
  /// Binary output and specialization always request independent evidence.
  bool allowsAnalysisRecovery() const {
    return !PatchMode && (!LiftMode || SourceProjection) && !DumpLlvm &&
           !MedAnalysisOnly && !InterpreterSpecialization.has_value();
  }

  /// Machine analysis and rewriting exclude presentation-only source hints.
  bool usesMachineMedIR() const {
    return PatchMode || LiftMode || MedAnalysisOnly;
  }

  bool emitsMachineLLVM() const {
    return PatchMode || (LiftMode && EmitLiftedLLVM);
  }

  /// A requested LLVM source view can bind explicit declarations without
  /// enabling runtime discovery or authorizing machine-code rewriting.
  bool usesSourceDeclarations() const {
    return !usesMachineMedIR() ||
           (LiftMode && SourceProjection && !PatchMode && !MedAnalysisOnly);
  }
};

enum class PipelineFunctionDisposition {
  Candidate,
  SkippedImportStub,
  SkippedRuntimeScaffold,
  SkippedLimit,
  RejectedLowIR,
  RejectedIncomplete,
  RemovedJumpTableTarget,
  AbsorbedFunctionChunk,
  /// Legacy audit value, no longer emitted: missing unwind metadata does not
  /// disprove a function entry. Retained for consumers of earlier audits.
  RejectedUnwindlessNonLeaf,
  MedIRFailed,
  Accepted,
};

inline const char *
pipelineFunctionDispositionName(PipelineFunctionDisposition Value) {
  switch (Value) {
  case PipelineFunctionDisposition::Candidate:
    return "candidate";
  case PipelineFunctionDisposition::SkippedImportStub:
    return "skipped-import-stub";
  case PipelineFunctionDisposition::SkippedRuntimeScaffold:
    return "skipped-runtime-scaffold";
  case PipelineFunctionDisposition::SkippedLimit:
    return "skipped-limit";
  case PipelineFunctionDisposition::RejectedLowIR:
    return "rejected-low-ir";
  case PipelineFunctionDisposition::RejectedIncomplete:
    return "rejected-incomplete";
  case PipelineFunctionDisposition::RemovedJumpTableTarget:
    return "removed-jump-table-target";
  case PipelineFunctionDisposition::AbsorbedFunctionChunk:
    return "absorbed-function-chunk";
  case PipelineFunctionDisposition::RejectedUnwindlessNonLeaf:
    return "rejected-unwindless-non-leaf";
  case PipelineFunctionDisposition::MedIRFailed:
    return "med-ir-failed";
  case PipelineFunctionDisposition::Accepted:
    return "accepted";
  }
  return "unknown";
}

struct PipelineFunctionAudit {
  va_t Entry = 0;
  std::string Name;
  PipelineFunctionDisposition Disposition =
      PipelineFunctionDisposition::Candidate;
  uint64_t DecodedInstructions = 0;
  uint64_t LiftedInstructions = 0;
  std::vector<va_t> DecodeFailures;
  std::vector<va_t> UnsupportedInstructions;
  /// Returns or tail transfers with unproved physical return-address
  /// ownership; see LowFunc::UnprovenReturnAddresses.
  std::vector<va_t> UnprovenReturns;
  std::vector<va_t> TruncatedPaths;
  /// Final CFG instruction starts and unsupported original-instruction sites,
  /// collected for DeferMedIR and incomplete display bodies. The listing
  /// can resume at these sites; they grant neither LowIR admission nor
  /// executable instruction semantics. A state-source consumer must
  /// independently relift the selected bytes.
  std::vector<va_t> NativeInstructionAddresses;
  bool HasLowIR = false;
  bool HasMedIR = false;
  bool MedIRVerified = false;
  bool HasLLVMDefinition = false;
  /// Why MedIR refused the function (MedIRFailed); empty otherwise.
  std::string Diagnostic;
  /// Why the LLVM module declares the function only: its body refused a
  /// stale code or data address, and the others were emitted without it.
  /// Empty otherwise.
  std::string LLVMDiagnostic;
};

/// Signature bodies of the direct callees a set of functions leaves out.
struct OmittedCalleeBodies {
  /// The entries of the functions they were lifted around, in order.
  std::vector<va_t> Functions;
  std::vector<std::shared_ptr<const MedFunc>> Bodies;
  /// Include direct callees whose arity is known but whose source types are
  /// not.
  bool IncludesSourceDeclarations = false;
  /// Include bounded callees needed to distinguish an observed low register
  /// prefix from obsolete full-width spill inputs in source projections.
  bool IncludesSourceParameterReads = false;
  /// Original blocks for source input-use/destruction proofs. Shared with
  /// bounded conversions; optimized MedIR cannot certify physical exit state.
  std::map<va_t, std::shared_ptr<const std::vector<LowBlock>>>
      SourceOriginalBlocks;
  /// The callees read also because a call of these functions passes them a
  /// float or goes on with one they leave (bindFloatCallResults), each with
  /// the bytes of the scalar float it returns by its body and those calls, 0
  /// where it returns none.
  std::map<va_t, uint16_t> FloatResults;
  /// Direct borrowers admitted by the native call summary but absent from
  /// the function inventory. Only the frame use proof may read these bodies;
  /// they supply no signatures, declarations or further callees.
  std::vector<std::shared_ptr<const MedFunc>> FrameBorrowers;
};

struct PipelineResult {
  /// Non-owning identity of the image from which this result was produced. The
  /// image must outlive any safety analysis that consumes this result. Safety
  /// entry points use the identity to prevent mixing IR with a different
  /// image's segment, symbol, and object metadata.
  const BinaryImage *SourceImage = nullptr;
  std::vector<LowFunc> LowFuncs;
  /// Recovery evidence is separate from ordinary native lift provenance.
  std::optional<analysis::SpecializationResult> InterpreterRecovery;
  /// Explicit recovery wrapper ABI, independent of original source hints.
  std::optional<SourceFunctionTypeHint> InterpreterMachineSourceABI;
  /// Direct-callee GPR write summaries (see CallRegisterEffects.h), keyed by
  /// callee entry.  Absent entries keep the ABI clobber set.
  SharedValue<std::map<va_t, uint32_t>> CallMayWriteGPRs;
  /// Original-body GPR writes, without ABI-only or save/restore preservation.
  /// Used only for scalar image-byte observations; not a call signature.
  SharedValue<std::map<va_t, uint32_t>> CallBodyMayWriteGPRs;
  /// Scalar register words proved equal at every ordinary callee return.
  SharedValue<std::map<va_t, GPRExitConstants>> CallExitConstants;
  /// Validated register-only leaves, shared with the bounded callee cache.
  SharedValue<std::map<va_t, std::shared_ptr<const std::vector<LowOp>>>>
      CallRegisterLeaves;
  /// Positional evidence for source views that omit the wrapper body.
  SharedValue<std::map<va_t, Win64ArgumentTransfer>> CallArgumentTransfers;
  /// Bytes of each GPR family a lifted callee reads before writing (its
  /// register arguments, including pass-throughs), keyed by callee entry.
  SharedValue<std::map<va_t, GPRReadWidths>> CallEntryReadGPRs;
  /// Incoming GPR values proved unobserved independently of argument inference.
  SharedValue<std::map<va_t, GPRFamilyMask>> CallUnreadGPRs;
  /// The stack arguments a declaration gives a callee that no code reads
  /// (unreadStackWords), keyed by callee entry; no row where there is none.
  SharedValue<std::map<va_t, StackWordMask>> CallUnreadStackWords;
  /// The instructions that store an argument register to its home slot where
  /// nothing reads it there (LocalRegisterEffect::UnreadHomeSpills).
  SharedValue<std::set<va_t>> UnreadHomeSpills;
  /// For each function-pointer variable a call may go through, by address,
  /// the key of the routine whose summary gives that call its arguments: the
  /// routine the variable starts at (collectPointerVariableCallees), or the
  /// variable itself for another module's routine, whose prototype fixes the
  /// summary kept under the variable's address. Shared across runs that read
  /// the same image inputs; nothing mutates the map after it is built.
  SharedValue<std::map<va_t, va_t>> CallArgumentSources;

  const std::map<va_t, va_t> &callArgumentSources() const {
    // SharedValue::get() 对空实例返回静态空 map，语义与 fork 版本的
    // Empty 保护一致：读取方无需判空即可安全访问。
    return CallArgumentSources.get();
  }
  /// The bodies recoverModuleCallAbi lifted for the direct callees these
  /// functions leave out, as lifted: another recovery over the same functions
  /// (the native LLVM route of a session) reuses them instead of lifting them
  /// again, which costs as much as the rest of recovery.
  std::shared_ptr<const OmittedCalleeBodies> OmittedCallees;
  /// The words of arguments each Go stack-ABI callee the run leaves out
  /// takes before its results (materializeGoStackResults).  Its own recovery
  /// took a result's word for a parameter where it reads the result back or
  /// passes its target's whole record on in a jump; call recovery passes it
  /// no word past these (recoverCallAbi's StackArgumentCallees).
  std::map<va_t, int> GoStackArgumentWords;
  /// Fixed machine-word declarations whose parameter carriers did not change
  /// during omitted-callee recovery. Source LLVM uses these types for direct
  /// calls; they supply neither bodies nor a source/native ABI proof.
  std::vector<MedFunc> OmittedCalleeDeclarations;
  /// What reading those bodies read of each callee, shared by the restricted
  /// runs of the image (PipelineAnalysisCache): one selection's callees are
  /// mostly another's.
  std::shared_ptr<OmittedCalleeMemo> CalleeSignatureMemo;
  /// The entries omitted callees are read at beside the image's function
  /// symbols (PipelineOptions::KnownFunctionEntries).
  std::shared_ptr<const std::set<va_t>> KnownFunctionEntries;
  /// The selected functions lifted as the machine-faithful attempt their
  /// native SEH scope lowering asks for (analysisRegistrationSelection).
  std::set<va_t> NativeSEHSelections;
  /// Bytes of the scalar float each prototyped import returns in the vector
  /// return register, keyed by the stub or slot a call names it by.
  SharedValue<std::map<va_t, uint16_t>> CallFloatReturns;
  /// The calls in LowFuncs whose constant format names every argument they
  /// read, keyed by the call instruction's address.
  std::map<va_t, FormattedCall> FormattedCalls;
  /// The formatted calls in LowFuncs that paths with different formats
  /// share, by function entry.  Source views give each path its own
  /// (projectSharedFormattedCalls).
  std::map<va_t, std::vector<SharedFormattedCall>> SharedFormattedCalls;
  /// Positional arguments implied by the incoming stack slots a lifted callee
  /// reads, including through tail calls (0 when none), keyed by callee
  /// entry. Absent entries leave the stack arguments to the call-site scan.
  SharedValue<std::map<va_t, int>> CallEntryStackArgs;
  /// Where the run took an image's summaries (Pipeline::prepareCallSummaries),
  /// the callees in CallEntryStackArgs at an import (BinaryImage::findImportAt)
  /// whose count is not negative, listed once for the image in ascending
  /// order; null otherwise.
  std::shared_ptr<const std::vector<va_t>> CallEntryStackArgImports;
  /// The writable ranges of the image that MedIR's SEH runtime catalog
  /// reads (collectLowSEHRuntimeMemory), kept with the image's analysis
  /// inputs and set by buildLowIR.
  std::shared_ptr<const LowSEHWritableImageRanges> SEHWritableImageRanges;
  /// The image's stack-probe helpers, kept with its analysis inputs and set
  /// by buildLowIR, which MedIR's converters ask about each call.
  std::shared_ptr<const libc::StackProbeIndex> StackProbeIndex;
  /// The callees in CallEntryStackArgs whose count a typed prototype gives
  /// slot by slot where every argument is on the stack (i386): a call to one
  /// passes those slots and no register.
  std::set<va_t> CallEntryStackSlots;
  /// The bytes each import of CallEntryStackSlots pops as it returns, by the
  /// stub or slot a call names it by: a stdcall routine's arguments.
  std::map<va_t, int> CallEntryStackPops;
  /// Proven counts where the caller's setup supplies the actual operands.
  /// Windows on ARM64 counts integer registers by import stub or slot.
  /// On linked i386 Linux, entry locations can prove the total word count
  /// (regparm prefix and stack suffix) even for an omitted direct callee.
  std::map<va_t, int> CallEntryArgumentCounts;
  /// Complete fixed scalar FP import signatures, with no integer or stack
  /// parameters. Their register uses must reach SSA before call setup scans.
  SharedValue<std::map<va_t, FloatingCallArguments>> CallEntryFloatingArguments;
  /// Complete fixed scalar integer operands with exact stack locations.
  SharedValue<std::map<va_t, FixedIntegerCallArguments>>
      CallEntryIntegerArguments;
  std::shared_ptr<const std::map<va_t, FixedIntegerCallArguments>>
      OmittedCalleeIntegerArguments;
  /// Fixed scalar widths of header variadic imports; the tail stays open.
  SharedValue<std::map<va_t, std::vector<uint16_t>>> CallEntryVariadicArguments;
  std::shared_ptr<const std::map<va_t, std::vector<uint16_t>>>
      OmittedCalleeVariadicArguments;
  /// The same signatures for imports reached only by omitted callees.
  std::shared_ptr<const std::map<va_t, FloatingCallArguments>>
      OmittedCalleeFloatingArguments;
  /// CallEntryArgumentCounts for every import of the image, which the
  /// conversions of omitted callees read: their own calls reach imports the
  /// selected functions need not call.  Null where the convention counts
  /// none.
  std::shared_ptr<const std::map<va_t, int>> OmittedCalleeArgumentCounts;
  /// Image-wide import stack counts and exact-slot identities read by omitted
  /// i386 callees, independently of the imports the current selection calls.
  std::shared_ptr<const std::map<va_t, int>> OmittedCalleeStackArgs;
  std::shared_ptr<const std::set<va_t>> OmittedCalleeStackSlots;
  /// Routines whose argument summary includes a declaration: imports by
  /// their stubs and slots, documented WDK entries, and typed exports.
  /// Machine positions override arity tables that count source parameters.
  /// A recovered body alone cannot truncate this declared summary; exported
  /// bodies can still contribute additional reads to their entry summary.
  SharedValue<std::set<va_t>> CallPrototypeArguments;
  /// Explicit user declarations among CallPrototypeArguments. Source-call
  /// binding uses this identity to override automatic Darwin SDK contracts;
  /// a header record layout alone does not override those contracts.
  SharedValue<std::set<va_t>> CallUserPrototypes;
  /// Entries of indirect-call dispatchers (`_guard_dispatch_icall`): a call to
  /// one passes the argument registers its caller set.
  SharedValue<std::set<va_t>> CallDispatchThunks;
  /// Entries of the functions that only hand the arguments they are entered
  /// with on to a routine one of them names (argumentForwarders): call
  /// recovery passes such a function's parameters through its call.
  SharedValue<std::set<va_t>> CallArgumentForwarders;
  /// First integer register saved for variadic arguments, keyed by callee
  /// entry. Win64 uses the home slots and System V a register save area.
  SharedValue<std::map<va_t, int>> CallVariadicFrom;
  /// What the exception handlers of Win64 functions do with the stack
  /// arguments of their function, keyed by its entry (x64HandlerArguments).
  /// A function with handlers and no entry here has one nothing follows.
  SharedValue<std::map<va_t, X64HandlerArguments>> HandlerArguments;
  std::vector<MedFunc> MedFuncs;
  std::vector<HighFunc> HighFuncs;
  /// The run lifted every function the image's detection found, bound by no
  /// OnlyFunctionEntries or MaxFunctions: what each function's calls do with
  /// a result is known (proveUnsetRecordFieldsUnread).
  bool CallersComplete = false;
  /// Shared source MedIR is ready; HighIR projection has not been requested.
  bool HighIRDeferred = false;
  /// Native function selection and CFG pruning finished. A later source
  /// failure leaves these graphs available without admitting partial MedIR.
  bool LowIRReady = false;
  /// LowIR is ready; MedIR and everything after it have not been requested.
  bool MedIRDeferred = false;
  /// A graph-only view keeps the exact inputs for the call summaries MedIR
  /// will consume. The callable owns those inputs, not the optional run cache;
  /// the image and debug context must remain unchanged until resumption.
  std::function<void(PipelineResult &, PipelineAnalysisCache *)>
      PendingCallEffects;
  std::vector<sigs::LibraryRecognition> LibraryRecognitions;
  /// Includes analyzed functions with no match, for cheap identity queries.
  std::map<va_t, std::vector<size_t>> LibraryRecognitionsByFunction;
  std::set<va_t> LibraryRecognitionBudgetExhausted;
  HighSourceMap HighSources;
  std::shared_ptr<LLVMSourceMap> LLVMSources;
  std::unique_ptr<llvm::Module> LlvmModule;
  std::unique_ptr<evm::EVMProgram> EVM;
  std::unique_ptr<sbf::SBFProgram> SBF;
  std::vector<PipelineFunctionAudit> FunctionAudits;
  uint64_t MedIRVerifierFailures = 0;
  uint64_t BackendUnhandledValueIntrinsics = 0;
  bool LLVMVerifierFailed = false;
  std::vector<std::string> LLVMDefinitionNames;
  std::string Error;
  bool Success = false;
};

/// The NativeSEHSelections of \p Result whose native SEH scope lowering did
/// not take: all of them when the run failed. The machine-faithful attempt
/// served that lowering alone, so printed C reads such a function in its
/// analysis view (PipelineOptions::AnalysisViewEntries).
std::set<va_t> unloweredNativeSEHSelections(const PipelineResult &Result);

/// Why observable function optimization stopped.  Values are stable for the
/// public result adapters built on this contract.
enum class OptimizationStopReason : uint8_t {
  Stable = 0,
  CycleDetected = 1,
  BudgetExhausted = 2,
  VerificationFailed = 3,
  InputInvalid = 4,
};
static_assert(
    static_cast<uint8_t>(OptimizationStopReason::Stable) == 0 &&
    static_cast<uint8_t>(OptimizationStopReason::CycleDetected) == 1 &&
    static_cast<uint8_t>(OptimizationStopReason::BudgetExhausted) == 2 &&
    static_cast<uint8_t>(OptimizationStopReason::VerificationFailed) == 3 &&
    static_cast<uint8_t>(OptimizationStopReason::InputInvalid) == 4);

const char *optimizationStopReasonName(OptimizationStopReason Stop);

/// Observable work and stop state for one optimized function.
struct FunctionOptimizationResult {
  bool Changed = false;
  uint64_t SemanticRewrites = 0;
  uint64_t SearchWork = 0;
  solver::ProofStats ProofWork;
  unsigned Rounds = 0;
  OptimizationStopReason Stop = OptimizationStopReason::Stable;
};

/// Module aggregate.  Counters are saturating sums, Rounds is the maximum
/// reached by any definition, and Stop uses the documented severity order.
struct OptimizationResult : FunctionOptimizationResult {
  uint64_t FunctionsVisited = 0;
  /// The verifier or exception-contract refusal that stopped this transaction.
  /// A failed candidate leaves the original module unchanged.
  std::string Diagnostic;
};

/// Stable stop name followed by the available rejection detail.
std::string optimizationStopMessage(const OptimizationResult &Result);

class Pipeline {
public:
  PipelineResult run(const BinaryImage &Img, llvm::LLVMContext &Ctx,
                     const PipelineOptions &Opts = {},
                     DebugContext *Dbg = nullptr);

  /// Re-render already prepared MedIR. Does not repeat machine or ABI analysis.
  /// Inputs are the completed HighIR route's LowFuncs, MedFuncs and library
  /// recognitions; callers may copy those into a private result for a variant.
  void rebuildHighIR(const BinaryImage &Img, const PipelineOptions &Opts,
                     PipelineResult &Result, DebugContext *Dbg = nullptr);
  /// Regenerate a private source variant from the original machine operations.
  /// Explicit call contracts never enter the original result or patch/lift.
  PipelineResult rebuildSourceCalls(const BinaryImage &Img,
                                    const PipelineOptions &Opts,
                                    const PipelineResult &Original,
                                    DebugContext *Dbg = nullptr);

  /// Build into Opts.AnalysisCache the bodies that selected-function runs on
  /// \p Img would build on demand for \p Functions, so that those runs read
  /// them instead; the runs' results are unchanged.  Nothing the cache holds
  /// is evicted.  None when the cache does not apply: not an x86-64 image, no
  /// cache, or a cache that the session's runs keep for other entries.
  std::optional<AnalysisCacheWarmup>
  warmAnalysisCache(const BinaryImage &Img, const PipelineOptions &Opts,
                    DebugContext *Dbg, llvm::ArrayRef<va_t> Functions);

  /// Solve the call-register summaries of every function of \p Img once, as
  /// a whole-image run solves them, and keep them in Opts.AnalysisCache.
  /// Later selected-function runs of the image's symbol starts read these
  /// instead of solving their own complete dependency closure. Neither path
  /// truncates the call graph by depth or function count. Whether the cache
  /// holds them: none for an image that is not x86-64 or without a cache.
  /// \p Solved, where given, says whether this call solved them rather than
  /// finding them kept.
  bool prepareCallSummaries(const BinaryImage &Img, const PipelineOptions &Opts,
                            DebugContext *Dbg, bool *Solved = nullptr);

  /// Whether \p Opts' analysis cache holds the image's call summaries as read
  /// through \p Dbg (prepareCallSummaries).
  bool holdsCallSummaries(const BinaryImage &Img, const PipelineOptions &Opts,
                          const DebugContext *Dbg);

  /// Read the signature bodies of the functions \p Img's functions call,
  /// those more of them call first, into Opts.AnalysisCache's omitted-callee
  /// memo, as runs of the image's symbol starts read them once the cache
  /// holds the image's call summaries (prepareCallSummaries): from the
  /// \p First'th in that order, at most \p Count.  The output of every run
  /// stays as it was; runs find the bodies read.  Stops, full, where the
  /// memo holds three quarters of its bound.  Past the order (\p First at
  /// its end or beyond), each call takes a step of the image-wide solve of
  /// the bodies read (limits::pipeline::kPipelineCallAbiGlobalSignatures),
  /// whose signatures runs install instead of probing and recovering those
  /// callees again.  \p Next is where a later call continues, or nullopt
  /// once the order or the memo, and the solve, are done.  Nullopt where the
  /// cache holds no summaries.
  std::optional<AnalysisCacheWarmup>
  prefillCalleeSignatures(const BinaryImage &Img, const PipelineOptions &Opts,
                          DebugContext *Dbg, size_t First, size_t Count,
                          std::optional<size_t> &Next);

  /// Complete deferred HighIR from this image's prepared source MedIR. This
  /// preserves LowIR, MedIR and LLVM module identities and contains failures
  /// through the same completion boundary as eager HighIR conversion.
  bool resumeHighIR(const BinaryImage &Img, const PipelineOptions &Opts,
                    PipelineResult &Result, DebugContext *Dbg = nullptr);
  /// Continue a run that deferred MedIR from its LowIR, as the run would
  /// have: MedIR and the shared source analysis, then HighIR unless \p Opts
  /// defers it.  \p Opts are the run's own, apart from the deferrals.
  /// The original image and debug context must remain alive and unchanged.
  bool resumeMedIR(const BinaryImage &Img, const PipelineOptions &Opts,
                   PipelineResult &Result, DebugContext *Dbg = nullptr);

  /// Run the HelloWorldPass on a module.  Wraps PassBuilder/AnalysisManager
  /// setup so callers avoid instantiating LLVM PassManager templates (which
  /// would create duplicate weak_def symbols when the caller lives in a
  /// different image than libneverd).
  static void runHelloWorldPass(llvm::Module &Mod);

  /// Run the instruction-substitution pass on a module, replacing
  /// integer add/sub/and/or/xor with equivalent instruction sequences for
  /// \p Rounds rounds.  Returns the number of operators substituted.  Like
  /// runHelloWorldPass, this keeps PassManager instantiation inside libneverd.
  static unsigned runInstSubstitutionPass(
      llvm::Module &Mod,
      unsigned Rounds =
          ::neverd::limits::pass::kDefaultInstructionSubstitutionRounds);

  /// Run the constant-encryption pass on a module, replacing integer constant
  /// operands of binary operators / comparisons with run-time-decrypted values.
  /// Returns the number of constant operands encrypted.  Like the others, this
  /// keeps PassManager instantiation inside libneverd.
  static unsigned runConstantEncryptionPass(llvm::Module &Mod);

  /// Run the opaque-predicate pass on a module, guarding basic blocks behind an
  /// always-true predicate the backend cannot fold.  Returns the number of
  /// predicates inserted.  Like the others, keeps PassManager instantiation
  /// inside libneverd.
  static unsigned runOpaquePredicatePass(llvm::Module &Mod);

  /// Run the control-flow flattening pass on a module, rebuilding each
  /// function's CFG as a dispatcher loop.  Returns the number of basic blocks
  /// moved into a dispatcher.  Like the others, keeps PassManager
  /// instantiation inside libneverd.
  static unsigned runControlFlowFlatteningPass(llvm::Module &Mod);

  /// Run the bogus-control-flow pass on a module, growing a dead,
  /// opaque-guarded fake control-flow sub-graph around each basic block.
  /// Returns the number of basic blocks given a bogus sub-graph.  Like the
  /// others, keeps PassManager instantiation inside libneverd.
  static unsigned runBogusControlFlowPass(llvm::Module &Mod);

  /// Run the indirect-branch pass on a module, rewriting two-way conditional
  /// branches into table-driven `indirectbr`.  Returns the number of branches
  /// converted.  Like the others, keeps PassManager instantiation inside
  /// libneverd.
  static unsigned runIndirectBranchPass(llvm::Module &Mod);

  /// Run the indirect-call pass on a module, rewriting direct calls to defined
  /// functions into position-independent indirect calls through an opaque
  /// function pointer.  Returns the number of calls converted.  Like the
  /// others, keeps PassManager instantiation inside libneverd.
  static unsigned runIndirectCallPass(llvm::Module &Mod);

  /// Run the mixed-boolean-arithmetic pass on a module, injecting a
  /// provably-zero MBA term into every integer add/sub/mul/and/or/xor result.
  /// Returns the number of operators wrapped.  Like the others, keeps
  /// PassManager instantiation inside libneverd.
  static unsigned runMBAPass(llvm::Module &Mod);

  /// Run the indirect global-variable pass on a module, rewriting direct
  /// references to defined globals into position-independent indirect addresses
  /// through an opaque pointer.  Returns the number of references made
  /// indirect. Like the others, keeps PassManager instantiation inside
  /// libneverd.
  static unsigned runIndirectGlobalPass(llvm::Module &Mod);

  /// Run the value-laundering pass on a module, routing integer (scalar /
  /// integer-vector) instruction results through a volatile stack slot and
  /// redirecting their uses to the reloaded value.  Returns the number of
  /// values laundered.  Like the others, keeps PassManager instantiation inside
  /// libneverd.
  static unsigned runValueLaunderingPass(llvm::Module &Mod);

  /// Run the constant-pooling pass on a module, moving integer constant
  /// operands of binary operators / comparisons into a pass-created read-only
  /// global pool fetched at run time through an opaque index.  Returns the
  /// number of constant operands pooled.  Like the others, keeps PassManager
  /// instantiation inside libneverd.
  static unsigned runConstantPoolingPass(llvm::Module &Mod);

  /// Run the bit-masking pass on a module, replacing integer (scalar /
  /// integer-vector) results with the bitwise identity `(x & m) | (x & ~m)`
  /// where the two masks come from independent volatile slots.  Returns the
  /// number of values masked.  Like the others, keeps PassManager instantiation
  /// inside libneverd.
  static unsigned runBitMaskingPass(llvm::Module &Mod);

  /// Selects which L1 obfuscation passes runObfuscationPasses applies,
  /// mirroring the per-session toggles the patch entry points read.
  struct ObfuscationConfig {
    bool InstSubstitution = false;
    unsigned InstSubstitutionRounds = 1;
    bool ConstantEncryption = false;
    bool OpaquePredicate = false;
    bool BogusControlFlow = false;
    bool ControlFlowFlattening = false;
    bool IndirectBranch = false;
    bool IndirectCall = false;
    bool MBA = false;
    bool IndirectGlobal = false;
    bool ValueLaunder = false;
    bool ConstantPooling = false;
    bool BitMasking = false;
  };

  /// Per-pass substitution/insertion counts returned by runObfuscationPasses
  /// (each stays 0 when its toggle is off or the pass finds nothing to do).
  struct ObfuscationCounts {
    unsigned Substitution = 0;
    unsigned ConstEnc = 0;
    unsigned OpaquePred = 0;
    unsigned Bogus = 0;
    unsigned Flatten = 0;
    unsigned IndirectBranch = 0;
    unsigned IndirectCall = 0;
    unsigned MBA = 0;
    unsigned IndirectGlobal = 0;
    unsigned ValueLaunder = 0;
    unsigned ConstPool = 0;
    unsigned BitMask = 0;

    unsigned total() const {
      return Substitution + ConstEnc + OpaquePred + Bogus + Flatten +
             IndirectBranch + IndirectCall + MBA + IndirectGlobal +
             ValueLaunder + ConstPool + BitMask;
    }
  };

  /// Apply the enabled obfuscation passes to \p Mod in the canonical order the
  /// patch entry points use: substitution -> constant encryption -> opaque
  /// predicates -> bogus control flow -> control-flow flattening -> indirect
  /// branches -> indirect calls -> MBA -> indirect globals -> value laundering
  /// -> constant pooling -> bit masking.  This is the single source of truth
  /// for that order; the patch C API and the equivalence tests both go through
  /// it so they can never drift apart.  Passes whose toggle is false are
  /// skipped.
  static ObfuscationCounts runObfuscationPasses(llvm::Module &Mod,
                                                const ObfuscationConfig &Cfg);

  /// How much value rewriting the lift path's optimizer is allowed to do.
  ///
  /// Only lift reads this.  The conservative patch order runs no value-changing
  /// transform at any strength, so which one a caller names cannot affect a
  /// patch.
  enum class OptStrength {
    /// Promotion, SROA, the semantic simplifier's joint fixed point with
    /// InstCombine, and one SimplifyCFG: the smallest order that recovers
    /// obfuscated arithmetic.  Kept nameable so a caller that needs the
    /// optimizer's footprint on the emitted IR held to that minimum -- and the
    /// tests that pin what the deeper order adds -- can still ask for it.
    Thin,
    /// The selected LLVM default module pipeline, with the semantic fixed point
    /// injected at its early-simplification and late-scalar extension points.
    /// This is the default because interprocedural and global optimization can
    /// remove redundancy that no function-only pass order can observe.
    Deep,
    /// One bounded, source-oriented scalar pass sequence.
    Source,
  };

  /// Controls one transactional module-optimization request.  Deep mode uses
  /// LLVMLevel exactly and injects Semantic at the pipeline's early and late
  /// scalar extension points.  Conservative mode ignores both fields.
  struct OptimizationOptions {
    /// Optional sidecar to rebind transactionally with a committed clone.
    LLVMSourceMap *SourceMap = nullptr;
    bool Conservative = false;
    OptStrength Strength = OptStrength::Deep;
    llvm::OptimizationLevel LLVMLevel = llvm::OptimizationLevel::O2;
    SymSimplifyOptions Semantic;
    bool EnableSemantic = true;
    /// Dispatcher recovery is independent of optional expression rewriting.
    /// Conservative patch requests run neither transformation.
    bool EnableControlFlowRecovery = true;
    uint32_t SourcePasses = SourceViewOptions::BasicPasses;
    /// Keep every function's body its own: an LLVM profile runs no inliner
    /// over the module.  Source views set it.
    bool KeepFunctionBoundaries = false;
    /// Fold the exact word identities of a pair HighC folds, such as
    /// (x ^ y) + 2 * (x & y) = x + y, wherever InstCombine runs
    /// (WordIdentityPass).  Source views set it; lifting and patching keep
    /// the words they were given.
    bool SourceWordIdentities = false;
    /// Per SemanticFixedPointPass invocation.  Deep has independent early and
    /// late invocations, so each receives this complete budget.  Zero means
    /// unlimited and still stops on a stable state or exact cycle.
    unsigned MaxRounds = 0;
    /// Optional synchronous policy check after LLVM and exception-contract
    /// verification.  The callable is not owned and must outlive this request.
    llvm::function_ref<bool(const llvm::Module &)> PostTransformVerifier;
    /// The definitions whose verified bodies stay out of every
    /// value-changing pass (optnone), so their exception contracts are not
    /// validated again (optimizeOrPromoteModule). Not owned.
    llvm::function_ref<bool(const llvm::Function &)> KeptBody;
  };

  /// Apply the optimization pass order lift uses on every emitted module.  This
  /// is the counterpart to runObfuscationPasses and public for the same reason:
  /// it is the single source of truth for that order, so anything that needs to
  /// reason about what the optimizer does -- above all the tests that pin the
  /// semantic simplifier's joint fixed point with InstCombine -- goes through
  /// it rather than assembling a pass list of its own that could drift.
  ///
  /// \p Conservative selects the patch pipeline's order, which stops after
  /// promotion and SROA and runs no value-changing transform, so a module it
  /// touches keeps the decompiled program's semantics byte for byte.
  ///
  /// \p Strength selects among the lift orders and is ignored when
  /// \p Conservative is set.  It defaults to the deeper one so that lift and
  /// decompile get it without naming it, which is also what keeps a patch
  /// unaffected: the patch entry point passes Conservative and never reaches
  /// the value rewriters this selects between.
  static void optimizeModule(llvm::Module &Mod, bool Conservative = false,
                             OptStrength Strength = OptStrength::Deep);

  /// Apply Options to a same-context clone and commit only after LLVM's
  /// verifier and the optional caller verifier accept the result.  Invalid
  /// input and rejected output leave Mod byte-for-byte unchanged.  An exactly
  /// unchanged candidate is not committed and preserves caller-held IR handles.
  /// A changed successful candidate replaces the module contents, so callers
  /// must reacquire IR handles.
  static OptimizationResult optimizeModule(llvm::Module &Mod,
                                           const OptimizationOptions &Options);

  /// Optimize a lifted module for C output. If a verified module has an
  /// incomplete native exception contract, promote only the emitter's
  /// temporary allocas. Invalid LLVM IR and a failed fallback remain
  /// unchanged. Both C routes use this policy.
  static OptimizationResult
  optimizeOrPromoteModule(llvm::Module &Mod, LLVMSourceMap *Sources = nullptr,
                          const SourceViewOptions &View = {});

  /// Promote the emitter's temporary allocas to SSA registers. This
  /// canonicalization runs under NoOpt without value-changing passes. Native
  /// address-taken frame allocas stay in memory. Requires verified input IR;
  /// callers verify the result before publication.
  static void promoteScaffoldingAllocas(llvm::Module &Mod);

  /// Typed counterpart to the compatibility overload above.  MaxRounds has the
  /// same per-semantic-invocation meaning as OptimizationOptions::MaxRounds.
  static OptimizationResult optimizeModule(llvm::Module &Mod, bool Conservative,
                                           OptStrength Strength,
                                           unsigned MaxRounds);

  /// Serialize the canonical textual IR dumps without writing to global
  /// stdout. High-level APIs use these overloads to return one stable dump
  /// across executable/shared-library boundaries.
  static void dumpLowIR(const std::vector<LowFunc> &Funcs,
                        llvm::raw_ostream &OS);
  static void dumpMedIR(const std::vector<MedFunc> &Funcs,
                        llvm::raw_ostream &OS);
  static void dumpHighIR(const std::vector<HighFunc> &Funcs,
                         llvm::raw_ostream &OS);

private:
  friend class PipelineTestPeer;

  struct LLVMEmissionResult;

  /// The x87 call graph cache the runs of \p Cache's symbol inventory share,
  /// or null before a run kept its facts.
  static std::shared_ptr<X87CallGraphCache>
  x87CallGraphsForTesting(const PipelineAnalysisCache &Cache);

  /// Interior basic-block addresses are module-local LLVM blockaddress
  /// constants and cannot be split from their owner into another emission
  /// shard.  Function-entry-only pointer tables remain shard-safe.
  static bool requiresSerialLLVMEmission(const std::vector<MedFunc> &Funcs,
                                         const BinaryImage &Img);
  /// Detect function entries, merge debug symbols, and filter import stubs.
  static std::vector<std::pair<va_t, std::string>>
  detectFunctions(const BinaryImage &Img, Decoder &Dec,
                  const PipelineOptions &Opts, DebugContext *Dbg,
                  PipelineResult &Result);

  /// Phase 1: decode + build LowIR for all candidates in parallel.
  void buildLowIR(const BinaryImage &Img,
                  const std::vector<std::pair<va_t, std::string>> &Candidates,
                  const PipelineOptions &Opts, DebugContext *Dbg,
                  PipelineResult &Result);

  /// Finish the call summaries a graph-only run left for MedIR. Candidate
  /// cleanup also calls this before changing the bodies those summaries read.
  static void completeCallEffects(const PipelineOptions &Opts,
                                  PipelineResult &Result);

  /// Phase 2: convert LowIR -> MedIR in parallel.
  void buildMedIR(const BinaryImage &Img, const PipelineOptions &Opts,
                  PipelineResult &Result, DebugContext *Dbg);

  void recognizeLibraries(const BinaryImage &Img, const PipelineOptions &Opts,
                          PipelineResult &Result, DebugContext *Dbg);

  /// Machine ABI MedIR preparation, followed by LLVM emission unless analysis
  /// alone was requested. Does not build HighIR.
  bool runPatchLiftMode(const BinaryImage &Img, llvm::LLVMContext &Ctx,
                        const PipelineOptions &Opts, PipelineResult &Result,
                        const DebugContext *Dbg);

  /// Emit + verify + optimize the MedIR functions in parallel and return the
  /// combined module in \p Ctx.  The functions are split into shards; each
  /// shard is emitted (with link-mergeable globals), verified and optimized in
  /// its own LLVMContext on one of \p NumThreads workers, then the shard
  /// modules are serialized to bitcode and linked into one module in \p Ctx.
  /// Emission and optimization run concurrently on independent shards. Worker
  /// count changes scheduling only: the fixed work-budget partition preserves
  /// each function's module-level optimization context. Every function is
  /// defined in exactly one shard and per-address globals (crucially the
  /// writable .data/.bss segment globals) merge to one shared object at link
  /// time. A failed result owns a diagnostic and no module, so callers never
  /// mistake an incomplete module for a complete lift. LLVMVerifierFailed
  /// distinguishes invalid shard IR or a transactional optimizer rejection.
  ///
  /// The shard count is derived from the total MedIR work rather than pinned to
  /// \p NumThreads: peak memory is (in-flight shards) x (slice size), so
  /// slicing finely keeps a large binary's unoptimized IR from all being
  /// resident at once. C++ exception contributions sharing native FuncInfo,
  /// SEH parents and callbacks, and interior-code owners and consumers form
  /// indivisible scheduling units. A group may exceed the soft slice budget:
  /// splitting it would lose module-local identities or the atomic EH contract.
  static LLVMEmissionResult emitLLVMSharded(
      const std::vector<MedFunc> &Funcs, llvm::LLVMContext &Ctx, Arch TheArch,
      const std::vector<std::pair<va_t, std::string>> &Imports,
      const BinaryImage &Img, BinaryFormat Fmt, bool NoOpt, unsigned NumThreads,
      bool RecordSources = false,
      llvm::ArrayRef<sigs::LibraryRecognition> Recognitions = {},
      const DebugContext *Dbg = nullptr, const SourceViewOptions &View = {},
      const std::set<va_t> *PrototypeArgumentCallees = nullptr,
      bool PreserveUnknownSourceValues = false,
      llvm::ArrayRef<MedFunc> SourceCalleeDeclarations = {},
      bool OmitRefusedBodies = false, bool AnalysisRecoveryForSource = false);

  /// Execute the common shard lifecycle. The emitter creates each module in
  /// its worker's context and keeps no live observers. A failed check after
  /// in-place optimization can request one fresh emission of that shard.
  /// Only a complete linked module is returned in the caller's context.
  /// All workers finish before diagnostics or output are
  /// published. With \p OmitRefusedBodies, a body of \p Funcs whose resolved
  /// call the linked module cannot reconcile is declared only and listed in
  /// LeftOut instead of failing the unit.
  static LLVMEmissionResult runLLVMShardPipeline(
      const std::vector<MedFunc> &Funcs, llvm::LLVMContext &Ctx,
      unsigned NumShards, unsigned NumThreads, bool NoOpt,
      llvm::function_ref<LLVMEmissionResult(unsigned, llvm::LLVMContext &)>
          Emit,
      const SourceViewOptions &View = {}, bool OmitRefusedBodies = false);

  /// Shared source call/return recovery before either HighIR or LLVM emission.
  /// \p Cache keeps the image's import-address names when this run shares one.
  void prepareSourceMedIR(const BinaryImage &Img, PipelineResult &Result,
                          DebugContext *Dbg, PipelineAnalysisCache *Cache);
  /// prepareSourceMedIR for a run that defers HighIR, which then succeeds;
  /// a failure is the run's error. \p FailsRun names a run that a refused
  /// function fails rather than omitting it (OmitRefusedFunctions).
  void prepareDeferredSource(const BinaryImage &Img, PipelineResult &Result,
                             DebugContext *Dbg, PipelineAnalysisCache *Cache,
                             bool FailsRun);
  /// The import-address names of \p Img kept with \p Cache's image inputs, or
  /// null when \p Cache is null or those inputs are not built yet. Additions
  /// a run makes belong to that run and must not remain on the kept map.
  /// \p CallAddresses, when given, receives the addresses they name as the
  /// image gives them (importCallAddresses), kept with them, or null.
  std::map<va_t, std::string> *
  importAddressNames(const BinaryImage &Img, PipelineAnalysisCache *Cache,
                     const std::set<va_t> **CallAddresses = nullptr);
  /// importCallAddresses(\p Img): those \p Cache keeps with the names, or
  /// read into \p Own.  Every run that propagates internal no-return reads
  /// them, and the names they come from copy every import's name.
  const std::set<va_t> &importCallAddressesOf(const BinaryImage &Img,
                                              PipelineAnalysisCache *Cache,
                                              std::set<va_t> &Own);

  /// Phase 3: convert MedIR -> HighIR in parallel.
  void buildHighIR(const BinaryImage &Img, const PipelineOptions &Opts,
                   PipelineResult &Result, DebugContext *Dbg = nullptr);

  static void
  mergeDebugSymbols(std::vector<std::pair<va_t, std::string>> &FuncEntries,
                    DebugContext &Dbg);
  static void detectThunkStubs(const std::vector<LowFunc> &LowFuncs,
                               std::map<va_t, std::string> &AllFuncNames);
  static std::map<va_t, std::string>
  buildFuncNameMap(const BinaryImage &Img, const PipelineResult &Result);
  static void dumpLowIR(const std::vector<LowFunc> &Funcs);
  static void dumpMedIR(const std::vector<MedFunc> &Funcs);
  static void dumpHighIR(const std::vector<HighFunc> &Funcs);
};

} // namespace neverd

#endif // NEVERD_PIPELINE_PIPELINE_H
