//===- LowToMed.h - LowIR to MedIR conversion ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares LowToMedConverter which transforms a LowFunc into a MedFunc
/// by performing stack analysis, SSA construction, flag elimination,
/// dead code elimination, copy/constant propagation, and calling
/// convention detection.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_LOWTOMED_H
#define NEVERD_IR_MED_LOWTOMED_H

#include "neverd/Limits.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CallArgumentSetup.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/FormattedCall.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/ObjC/ObjCBlockCallHints.h"

#include "llvm/Support/Error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace libc {
class StackProbeIndex;
} // namespace libc
class LowSEHRuntimeMemory;
class ELFIndexedData;
class ExecutableCodeOwnerIndex;

struct BinaryImage;
struct MIPSReturnFrameFacts;
struct X64HandlerArguments;
struct X86LinuxCall;
struct X86LinuxCalls;

/// Selection-local facts from unique Linux definitions and checked bodies.
/// Observing an access does not, by itself, bind a call or its return type.
struct AArch64BTFEvidence {
  using LoadSites =
      std::set<std::pair<va_t, int>>; // LowOp address and sequence
  std::set<va_t> CallTargets;
  std::set<va_t> WideRecordResults;
  std::map<va_t, LoadSites> ObservedLoads;
};

class LowToMedConverter {
public:
  MedFunc convert(const LowFunc &Low, Arch TheArch,
                  BinaryFormat Fmt = BinaryFormat::ELF);
  /// Source-only definition contract at this exact entry, authenticated by
  /// the caller. Ordinary machine conversion uses the three-argument form.
  MedFunc convert(const LowFunc &Low, Arch TheArch, BinaryFormat Fmt,
                  const FixedIntegerCallArguments *BoundEntry);
  /// Selection-local Linux callbacks proved at their physical occurrences.
  /// The source projection retains the register target and call clobbers.
  using LinuxCallbackSites = std::map<SourceCallOccurrenceKey, X86LinuxCall>;
  /// Report an unsupported semantic contract to the pipeline without
  /// publishing a partial body. MIPS return proofs may need a second pass.
  llvm::Expected<MedFunc>
  tryConvert(const LowFunc &Low, Arch TheArch, BinaryFormat Fmt,
             const FixedIntegerCallArguments *BoundEntry,
             const LinuxCallbackSites *Callbacks = nullptr);
  /// Inspect a callee omitted from the unit. The temporary body is used
  /// only to infer its signature and must never be emitted.
  MedFunc convertCallSignature(const LowFunc &Low, Arch TheArch,
                               BinaryFormat Fmt);

  /// Provide the fully loaded image while converting pipeline-owned LowIR.
  /// Constant propagation uses this immutable layout evidence to avoid
  /// freezing arithmetic between addresses that will be rebuilt as distinct
  /// symbols. Optional for standalone IR clients; null preserves the generic
  /// image-independent folding policy. Both indexes are borrowed for
  /// conversion and must describe the same unchanged image.
  void setBinaryImage(const BinaryImage *I,
                      const ELFIndexedData *IndexedData = nullptr,
                      const ExecutableCodeOwnerIndex *CodeOwners = nullptr) {
    // What the converter read from another image does not describe this one.
    if (I != Image) {
      RuntimeRoutineCalls.reset();
      ArmDivModCalls.reset();
      LinuxCalls.reset();
      CodePointerTargets.reset();
    }
    Image = I;
    SharedELFIndexedData = IndexedData;
    SharedCodeOwners = CodeOwners;
  }

  void setX86LinuxCalls(std::shared_ptr<const X86LinuxCalls> Calls) {
    LinuxCalls = std::move(Calls);
  }

  /// Register DCE with an explicit architecture. Used by tests that build
  /// MedIR directly; the pipeline path sets TargetArch in convert().
  void runRegisterDce(MedFunc &Func, Arch TheArch) {
    TargetArch = TheArch;
    runDce(Func);
  }

  /// Source rendering only. The pipeline must keep this disabled for patching
  /// and lifting: these declarations are not authenticated semantic evidence.
  void setSourceCallHintsEnabled(bool Enabled) {
    SourceCallHintsEnabled = Enabled;
  }
  /// Permit explicit call bindings without discovering runtime source ABIs.
  void setSourceCallRuntimeHintsEnabled(bool Enabled) {
    SourceCallRuntimeHintsEnabled = Enabled;
  }
  void setSourceCallSiteHints(
      const std::map<SourceCallOccurrenceKey, SourceCallTypeHint> *Hints) {
    SourceCallSiteHints = Hints;
  }
  /// Source rendering only. Entry contracts describe the function currently
  /// being converted and must remain independent from call-only overrides for
  /// compiler thunks whose public source ABI differs from their machine body.
  void
  setSourceEntryTypeHints(const std::map<va_t, SourceFunctionTypeHint> *Hints) {
    SourceEntryTypeHints = Hints;
  }
  void setMIPSRecordResult(llvm::ArrayRef<MedReturnReg> Pieces) {
    MIPSRecordResult = Pieces;
  }
  /// The pipeline owns one slot per original MIPS function.
  void setMIPSReturnFrameFacts(MIPSReturnFrameFacts *Facts) {
    MIPSFrames = Facts;
  }
  void setSourceCalleeTypeHints(
      const std::map<va_t, SourceFunctionTypeHint> *Hints) {
    SourceCalleeTypeHints = Hints;
  }
  void
  setSourceCalleeFunctions(const std::map<va_t, const LowFunc *> *Functions) {
    SourceCalleeFunctions = Functions;
  }
  /// Source calls proved to define the entire register via W0 or EAX.
  void setZeroExtendedWordResults(const std::set<va_t> *Targets) {
    ZeroExtendedWordResults = Targets;
  }
  void setAArch64BTFEvidence(const AArch64BTFEvidence *Evidence) {
    AArch64BTF = Evidence;
  }
  /// Whether the run reads all the calls of those functions together after
  /// conversion, to settle in which register banks each returns its result
  /// (recoverMixedRecordsFromCallers).  A call of one is then given only what
  /// its own function does with the results.  Any other call keeps the integer
  /// its function's RETURN names beside a float, as the machine returns them,
  /// since nothing says later which of the two the callee sets.
  void setSettlesCalleeRecords(bool Enabled) { SettlesCalleeRecords = Enabled; }
  /// Current decoded bodies used by an SEH frame receipt. Source signatures
  /// cannot substitute for this semantic dependency check.
  void setSEHRuntimeMemory(const LowSEHRuntimeMemory *Memory) {
    SEHRuntimeMemory = Memory;
  }
  void setSEHFrameCallees(const std::map<va_t, const LowFunc *> *Functions) {
    SEHFrameCallees = Functions;
  }
  /// Retain runtime SP values in source analysis when fixed entry-relative
  /// coordinates cannot be proved. Disabled for lifting and native rewriting.
  void setSEHSourceProjectionEnabled(bool Enabled) {
    SEHFrameUse = Enabled ? LowSEHFrameUse::SourceProjection
                          : LowSEHFrameUse::InvocationIdentity;
  }
  /// Machine analysis retains invocation identity while following checked
  /// dispatch targets. Native reconstruction keeps InvocationIdentity.
  void setSEHFrameUse(LowSEHFrameUse Use) { SEHFrameUse = Use; }
  /// Resolve unobserved integer return carriers before inferring source
  /// arguments.
  void setSourceReturnProjectionEnabled(bool Enabled) {
    SourceReturnProjectionEnabled = Enabled;
  }
  /// The C this conversion feeds states Go's defer, panic and recover
  /// through the support library's routines (neverd_go.h), as source C
  /// does: a compiler wrapper's hand-off of a panic's recover() to the
  /// function it calls is then the library's (neverd_go_wrap), and the
  /// wrapper's prologue, which moves the runtime's own record, is none of
  /// the C (elideGoWrapperPanicHandOff). Patching and lifting keep it.
  void setGoSupportLowering(bool Enabled) { GoSupportLowering = Enabled; }
  /// State each constant division and remainder the machine computes by a
  /// reciprocal as that division (recoverConstantDivisions), for either C
  /// route's source view.  Lifting, patching and analysis keep the
  /// machine's arithmetic.
  void setConstantDivisionRecovery(bool Enabled) {
    ConstantDivisionRecovery = Enabled;
  }
  /// Read the scalar SSE instructions of a function that leaves the
  /// floating environment alone as C's operations (readX86FloatingAsC), for
  /// either C route's source view.  Lifting, patching and analysis keep each
  /// instruction's MXCSR effect.
  void setPlainX86Floating(bool Enabled) { PlainX86Floating = Enabled; }
  void setObjCBlockCaptureCallFields(
      const std::map<va_t, ObjCBlockCaptureCallFields> *Fields) {
    ObjCBlockCaptureFields = Fields;
  }
  void setObjCBlockParameterReceivers(
      const std::map<va_t, std::map<unsigned, ObjCReceiverTypeHint>> *Roots) {
    ObjCBlockParameterReceivers = Roots;
  }
  void setObjCBlockCaptureReceivers(
      const std::map<va_t, std::map<uint64_t, ObjCReceiverTypeHint>> *Roots) {
    ObjCBlockCaptureReceivers = Roots;
  }

  /// Provide the per-callee callee-cleanup pop map (entry VA -> x86 `ret imm`
  /// bytes).  When set, a direct CALL to such a callee gets a post-call stack-
  /// pointer increment so the caller's later stack accesses use the corrected
  /// SP (the callee popped its hidden sret pointer).  Optional; null = no-op.
  void setCalleePopMap(const std::map<va_t, int> *M) { CalleePopMap = M; }
  /// Direct-callee GPR write summaries (PipelineResult::CallMayWriteGPRs).
  void setCallMayWriteGPRs(const std::map<va_t, uint32_t> *M) {
    CallMayWriteGPRs = M;
  }
  void setCallExitConstants(const std::map<va_t, GPRExitConstants> *M) {
    CallExitConstants = M;
  }
  /// Direct-callee entry-read summaries (PipelineResult::CallEntryReadGPRs).
  void setCallEntryReadGPRs(const std::map<va_t, GPRReadWidths> *M) {
    CallEntryReadGPRs = M;
  }
  void setCallUnreadGPRs(const std::map<va_t, GPRFamilyMask> *M) {
    CallUnreadGPRs = M;
  }
  /// The routine whose summary gives a call through each function-pointer
  /// variable its arguments (PipelineResult::CallArgumentSources).
  void setCallArgumentSources(const std::map<va_t, va_t> *M) {
    CallArgumentSources = M;
  }
  /// Direct-callee incoming stack reads (PipelineResult::CallEntryStackArgs).
  void setCallEntryStackArgs(const std::map<va_t, int> *M) {
    CallEntryStackArgs = M;
  }
  /// The callees whose stack reads count every slot
  /// (PipelineResult::CallEntryStackSlots).
  void setCallEntryStackSlots(const std::set<va_t> *S) {
    CallEntryStackSlots = S;
  }
  /// The integer arguments prototyped imports take where call setup gives
  /// calls their arguments (PipelineResult::CallEntryArgumentCounts).
  void setCallEntryArgumentCounts(const std::map<va_t, int> *M) {
    CallEntryArgumentCounts = M;
  }
  void setCallEntryIntegerArguments(
      const std::map<va_t, FixedIntegerCallArguments> *M) {
    CallEntryIntegerArguments = M;
  }
  void setCallEntryFloatingArguments(
      const std::map<va_t, FloatingCallArguments> *M) {
    CallEntryFloatingArguments = M;
  }
  /// Occurrence-specific declared virtual signatures. These bind operands
  /// before SSA, while preserving the original indirect dispatch target.
  void setCallSiteIntegerArguments(
      const std::map<SourceCallOccurrenceKey, FixedIntegerCallArguments> *M) {
    CallSiteIntegerArguments = M;
  }
  void setCallSiteFloatingArguments(
      const std::map<SourceCallOccurrenceKey, FloatingCallArguments> *M) {
    CallSiteFloatingArguments = M;
  }
  void setCallSiteVariadicArguments(
      const std::map<SourceCallOccurrenceKey, std::vector<uint16_t>> *M) {
    CallSiteVariadicArguments = M;
  }
  void setCallEntryVariadicArguments(
      const std::map<va_t, std::vector<uint16_t>> *M) {
    CallEntryVariadicArguments = M;
  }
  /// Imports whose supported user prototypes already own the argument
  /// summaries (PipelineResult::CallUserPrototypes). Automatic Darwin SDK
  /// bindings must leave those summaries intact; explicit call-site contracts
  /// retain their authority.
  void setUserPrototypeCallees(const std::set<va_t> *S) {
    UserPrototypeCallees = S;
  }
  /// Indirect-call dispatchers (PipelineResult::CallDispatchThunks).
  void setCallDispatchThunks(const std::set<va_t> *S) {
    CallDispatchThunks = S;
  }
  /// The functions that hand their arguments on
  /// (PipelineResult::CallArgumentForwarders): a converted function among
  /// them has MedFunc::ForwardsArguments set.
  void setCallArgumentForwarders(const std::set<va_t> *S) {
    CallArgumentForwarders = S;
  }
  /// Collects in \p Keys every key the call summaries above (write, entry
  /// read, stack argument, stack slot and argument count) are read under.
  void setCallSummaryKeysRead(std::set<va_t> *Keys) {
    CallSummaryKeysRead = Keys;
  }
  /// Variadic direct callees (PipelineResult::CallVariadicFrom).
  /// Calls whose constant format names every argument they pass
  /// (PipelineResult::FormattedCalls).
  void setFormattedCalls(const std::map<va_t, FormattedCall> *M) {
    FormattedCalls = M;
  }
  /// The formatted calls of the one function converted next, read before
  /// those: the calls its own copy of a shared block makes
  /// (projectSharedFormattedCalls).
  void setOwnFormattedCalls(const std::map<va_t, FormattedCall> *M) {
    OwnFormattedCalls = M;
  }
  void setCallVariadicFrom(const std::map<va_t, int> *M) {
    CallVariadicFrom = M;
  }
  /// What the handlers of Win64 functions do with their stack arguments
  /// (PipelineResult::HandlerArguments).
  void setHandlerArguments(const std::map<va_t, X64HandlerArguments> *M) {
    HandlerArguments = M;
  }

  /// Provide the set of GOT/pointer-slot VAs that hold a stack-probe import
  /// (`____chkstk_darwin`), derived by the loader from the binary's import
  /// pointer tables.  Apple clang guards a frame larger than one page with a
  /// GOT-indirect probe call in the prologue, BEFORE the incoming argument
  /// registers are spilled.  The probe preserves every register except x16/x17,
  /// but the lifter models the `blr` as an ordinary call returning in x0; when
  /// the frame size is a compile-time constant (so no argument is read before
  /// the probe, unlike a VLA) that spurious x0 definition kills the live-in
  /// argument register in SSA liveness and the function loses its parameters.
  /// When set, the converter clears such a probe call's modeled output before
  /// SSA construction so liveness is preserved (the emitter still elides the
  /// call by its target).  Mach-O only (the slot table is empty otherwise);
  /// optional, null = no-op.
  void setStackProbeSlots(const std::set<va_t> *S) { StackProbeSlots = S; }

  void setStaticAllocationBindings(const std::set<va_t> &Alloc,
                                   const std::set<va_t> &Release) {
    StaticAllocatorSlots = &Alloc;
    StaticReleaseSlots = &Release;
  }
  /// The addresses that name a runtime routine one intrinsic models
  /// (runtimeRoutineCallsOf), read once for every converter of a run.
  /// Without them a converter reads its own from its image.
  void setRuntimeRoutineCalls(const std::map<va_t, Intrinsic> *Calls) {
    SharedRuntimeRoutineCalls = Calls;
  }
  /// The code addresses the image's relocated code pointers hold
  /// (codePointerTargetsOf), read once for every converter of a run.
  /// Without them a converter reads its own from its image.
  void setCodePointerTargets(const std::vector<va_t> *Targets) {
    SharedCodePointerTargets = Targets;
  }
  /// The image's stack-probe helpers (libc::StackProbeIndex), read once for
  /// every converter of a run.  Without them a converter asks the image
  /// about each call (libc::stackProbeEffect).
  void setStackProbeIndex(const libc::StackProbeIndex *Index) {
    StackProbes = Index;
  }

  /// Provide the set of direct-call targets proven to return a 64-bit integer
  /// in the register pair (i386 EDX:EAX, ARM32 R1:R0).  When set, a direct CALL
  /// to such a callee is modeled as defining the pair BEFORE SSA construction,
  /// so buildSsa places the loop-carried high-half PHI that a post-SSA patch
  /// cannot (an i64 accumulator threaded `acc = f(acc, ...)` through the call).
  /// The set is only known after a first whole-program return-type inference
  /// pass, so the pipeline re-converts the affected callers with it set.
  /// Optional; null = no-op (the heuristic post-SSA modelCallWideIntReturn
  /// still runs).
  void setI64Callees(const std::set<va_t> *S) { I64Callees = S; }

  /// Provide the set of INDIRECT call-site addresses (INDIR_CALL) proven to
  /// return a register-pair i64 whose result is threaded as a loop accumulator.
  /// An indirect call has no constant target to look up in setI64Callees, so
  /// the pipeline identifies the threaded site post-SSA (its low result is
  /// carried on a back-edge while an address-taken i64 callee is the plausible
  /// target) and re-converts the caller with the site addresses set, so the
  /// same pre-SSA register-pair modeling runs and buildSsa places the high-half
  /// loop PHI. Optional; null = no-op.
  void setI64IndirectSites(const std::set<va_t> *S) { I64IndirectSites = S; }

  /// Registration frame facts that an earlier conversion of the same LowFunc
  /// against the same image proved
  /// (MedFunc::RegistrationCallerCleanupABIComplete and
  /// RegistrationCxxEntryPopBytes / RegistrationSEHEntryPopBytes).
  /// They depend on nothing else, so a
  /// re-conversion of Entry reuses them instead of proving them again.
  /// Optional; unset = prove them.
  struct RegistrationFrameFacts {
    va_t Entry = 0;
    bool CallerCleanupABIComplete = false;
    std::optional<uint16_t> CxxEntryPopBytes;
    std::optional<uint16_t> SEHEntryPopBytes;
  };
  void setRegistrationFrameFacts(const RegistrationFrameFacts &Facts) {
    KnownRegistrationFrameFacts = Facts;
  }

  struct StackSlot {
    int64_t Offset;
    uint16_t Size;
    int VarId;
  };

private:
  /// Most-recent write to a (RegOff, Size) register slot, tracked while the
  /// table-driven sub-register fixup walks a block.  Shared with the
  /// architecture-specific fixup helpers (LowToMedX86.cpp / LowToMedARM.cpp).
  struct RegWriteInfo {
    int Id = -1;
    uint16_t Size = 0;
    uint64_t RegOff = 0;
    size_t Ord = 0;
  };
  using RegWriteMap = std::map<std::pair<uint64_t, uint16_t>, RegWriteInfo>;

  void analyzeStack(const LowFunc &Low,
                    const std::map<const LowOp *, uint32_t> &CallPops);
  const SourceFunctionTypeHint *bindSourceCalls(MedFunc &Func,
                                                const LowFunc &Low,
                                                BinaryFormat Fmt,
                                                bool &BoundMIPSRecordCall);
  MedVar ndVarToMedVar(const NdVar &VN);
  void fixupSubRegisters(MedFunc &Func);
  /// Keep the architectural data registers of checked ordinary SEH callbacks
  /// on explicit state edges before SSA applies the ordinary calling ABI.
  void modelSEHFinallyRegisters(MedFunc &Func);
  /// Replace each certified same-frame Windows local unwind by the
  /// termination-handler calls it makes and a jump to its target, before SSA
  /// (MedFunc::SEHLocalUnwindExits).
  void modelSEHLocalUnwindExits(MedFunc &Func, const LowFunc &Low);

  // --- Architecture-specific sub-register fixups (LLVM target-dispatch) ---
  // Each helper guards on TargetArch internally and is a no-op on other
  // targets.  The architecture-generic framework in fixupSubRegisters()
  // invokes them from LowToMedSubReg.cpp.

  /// x86/x86-64: merge a more-recent narrow partial write (AL/AH/AX/...) into a
  /// subsequent wider read of the parent register (LowToMedX86.cpp, Phase B2).
  void fixupPartialWritesX86(MedFunc &Func);
  /// The ordered incoming words a linked i386 kernel source projection
  /// can pass on even before a call names its register arguments.
  llvm::ArrayRef<uint64_t> i386LinuxRegparmRegisters() const;
  /// Replace one byte region of an x86 register value without assuming the
  /// containing register fits in a uint64_t.  SUBBYTES keeps the unaffected
  /// prefix/suffix and CONCAT rebuilds the full value, so this is equally valid
  /// for GPR, XMM/YMM, and future wider register slots.
  MedVar spliceX86Subregister(const MedVar &Wide, const MedVar &Narrow,
                              uint16_t ByteOffset, va_t Addr,
                              std::vector<MedOp> &Ops);
  /// x86/x86-64 and AVR: where a partial write that keeps the register's
  /// other bytes (AL/AX, legacy XMM, half an AVR pair) may reach a wider read
  /// in another block or in the next round of a loop, out of Phase B2's
  /// reach, or one no operand shows, let it define the whole register too, so
  /// buildSsa carries it there (LowToMedX86CrossBlock.cpp, Phase B2x).
  /// Returns the view each such definition was made of, by the temporary with
  /// the whole register's value.
  std::map<int, MedVar> mergePartialWritesCrossBlockX86(MedFunc &Func);
  /// ARM ELF: the `PC + R_ARM_REL32` literal values CFGBuilder proved at their
  /// ADD outputs, keyed by instruction and op sequence, and the outputs whose
  /// proof is ambiguous (LowToMedARM.cpp).  Empty for other images.
  struct RelativeLiteralOutputs {
    std::map<std::pair<va_t, int>,
             const RelocatedInstructionAddressOccurrence *>
        Exact;
    std::set<std::pair<va_t, int>> Ambiguous;
  };
  RelativeLiteralOutputs armRelativeLiteralOutputs(const LowFunc &Low,
                                                   Arch TheArch,
                                                   BinaryFormat Fmt) const;
  /// ARM: what each load of a literal pool reads that nothing relocates, in a
  /// linked image that relocates its addresses, keyed by instruction and op
  /// sequence (LowToMedARM.cpp).  Empty for other images.
  std::map<std::pair<va_t, int>, uint64_t> armPoolNumbers(const LowFunc &Low,
                                                          Arch TheArch) const;
  /// x86-64: the zero extensions that complete a relocated 32-bit address,
  /// keyed by instruction and op sequence of the extension.  `mov r32, imm32`
  /// sets the low register to the field and zero-extends it into the full
  /// register; where the field's occurrence names a target that is its zero
  /// extension (R_X86_64_32), the full register holds that whole address
  /// (LowToMedX86.cpp).  Empty for other targets.
  std::map<std::pair<va_t, int>, const RelocatedInstructionAddressOccurrence *>
  x86ZeroExtendedAddressOutputs(const LowFunc &Low, Arch TheArch) const;
  /// Preserve device accesses before liveness and simplify fixed ARM7
  /// transfers.
  void resolveARM7Memory(MedFunc &Func);

  /// ARM/AArch64: reconstruct a full-width NEON Q read from its two more-recent
  /// 8-byte D halves within a block (LowToMedARM.cpp, Phase B3).
  void mergeWideVectorReadsARM(MedFunc &Func);
  /// ARM/AArch64: synthesize a Q = CONCAT(D_high, D_low) write after the last
  /// half write so cross-block wide reads observe the D values (Phase C2).
  void synthesizeWideVectorWritesARM(MedFunc &Func);
  /// ARM: redirect a `SUBBYTES(Q, off)` whose bytes fall entirely within a more
  /// recently written D/S sub-register to read that narrower register directly.
  /// Called from the generic Phase B loop; returns true when it rewrites the
  /// op.
  bool redirectWideSubpieceToNarrowARM(MedBlock &MB, size_t OI,
                                       const RegWriteMap &Writes);

  /// The AVR's call ABI enters a function with r1 zero: define it so at the
  /// entry, but in an interrupt handler, which the ABI does not enter.
  void defineAVREntryZero(MedFunc &Func);
  /// An AVR function that writes its result's high byte by itself returns
  /// the pair its bytes make: read it whole at each return.
  void composeAVRResult(MedFunc &Func);
  void mergeLoopCarriedVectorReads(MedFunc &Func);
  /// x86-64: a call returns scalar/vector floating point in XMM0, a
  /// caller-saved vector register the lifter did not model the call as defining
  /// (it modeled only the integer return register).  Where the result is
  /// consumed via the FP return register, redefine the call to write it at a
  /// fresh SSA version and rewire the consuming reads (straight-line and
  /// loop-carried PHI arguments). Runs before copy propagation so the read is
  /// not folded to the pre-call argument value.  No-op when the FP return
  /// register is not a vector register (ARM/AArch64 model the FP return in the
  /// integer return register).
  void modelCallFPReturn(MedFunc &Func);
  void modelCallX87Return(MedFunc &Func);
  /// 32-bit targets: model a direct CALL to a known i64-returning callee (in
  /// I64Callees) as producing the EDX:EAX / R1:R0 pair, BEFORE buildSsa, so SSA
  /// construction creates the loop-carried high-half PHI for a threaded i64
  /// accumulator.  No-op unless setI64Callees provided a non-empty set.
  void modelKnownWideCallReturns(MedFunc &Func,
                                 llvm::ArrayRef<va_t> LinuxWideSites);
  /// x86-64 / AArch64: a direct call returns a small struct by value across
  /// multiple registers (SysV eightbytes RAX/RDX/XMM0/XMM1, or AArch64 X0/X1 /
  /// HFA V0..V3) — the lifter modeled the call as defining only the integer
  /// return register, so the caller's reads of the other field registers
  /// resolve to stale pre-call values.  Where the caller consumes >=2 return
  /// registers straight-line / loop-carried (>=1 of them FP on x86-64),
  /// redefine the call to produce a flat wide-integer temp and SUBBYTES each
  /// field out into its return register (mirrors modelCallWideIntReturn,
  /// generalized to the cross-register-file aggregate).  The callee is re-typed
  /// to return the LLVM aggregate by the pipeline (which reads back this
  /// remodeling).  Runs before modelCallFPReturn so it claims the FP return
  /// register of a struct call.
  void modelCallStructReturn(MedFunc &Func);
  /// x86-64 Go code under the internal register ABI: an indirect call whose
  /// caller reads a result register past RAX (RBX, RCX, RDI, RSI, R8-R11)
  /// returns every result up to it.  The call produces the packed results,
  /// and each register the call left is defined from its field.  Runs before
  /// modelCallStructReturn, whose platform registers Go's are not.
  void modelGoCallResults(MedFunc &Func);
  void eliminateFlags(MedFunc &Func);
  /// Clear the modeled output of a GOT-indirect `____chkstk_darwin` stack-probe
  /// call (one whose loaded slot VA is in StackProbeSlots) so SSA liveness does
  /// not treat the probe as defining/killing the live-in argument registers.
  /// Runs before buildSsa; no-op when StackProbeSlots is null/empty.  See
  /// setStackProbeSlots.
  void neutralizeStackProbeCalls(MedFunc &Func);
  /// Removes the calls ARM64EC code makes of its call checkers
  /// (BinaryImage::HybridCallCheckers), which keep the registers that pass
  /// arguments and give back in x11 what to call: the call of x11 after one
  /// is the destination's.  Runs before buildSsa.
  void removeHybridCallCheckerCalls(MedFunc &Func);
  /// Refuses a function of ARM64EC code that calls a variadic function the
  /// C library catalog declares: ARM64EC passes such a call's arguments in
  /// four registers and on the stack through x4, which NeverD does not read.
  void refuseHybridVariadicCalls(const MedFunc &Func);
  /// Rewrite each direct call to a runtime routine whose whole contract an
  /// intrinsic models (RuntimeRoutineIntrinsics.def), `bl __aeabi_read_tp`,
  /// into that intrinsic: it takes no argument and clobbers no register but
  /// its result.  Runs before buildSsa.
  void liftRuntimeRoutineCalls(MedFunc &Func);
  /// Define both result registers of a direct ARM divmod call before SSA.
  /// The 32-bit helpers return quotient and remainder in R0 and R1. The
  /// 64-bit helpers return the quotient in R1:R0 and leave the remainder
  /// in R3:R2. The remainder is the dividend minus the quotient times the
  /// divisor. Keeping the call preserves the runtime's zero-divisor handling.
  void modelArmDivModCalls(MedFunc &Func);
  /// Record which GPRs a direct call's callee never writes.
  void bindScalarCall(MedBlock &Block, MedOp &MOp, const LowOp &LOp,
                      const FloatingCallArguments &Signature, bool TailCall);
  void bindIntegerCall(MedBlock &Block, MedOp &MOp, const LowOp &LOp,
                       const FixedIntegerCallArguments &Signature,
                       bool TailCall, bool RetainWordSetup = false);
  /// Bind the register arguments of a call to a variadic routine that names
  /// parameters of the widths \p Named: these, and what the call sets behind.
  void bindVariadicCall(MedOp &MOp, llvm::ArrayRef<uint16_t> Named);
  void applyCallRegisterEffect(MedBlock &Block, MedOp &MOp, const LowOp &LOp,
                               bool TailCall, va_t Caller = InvalidVA,
                               uint8_t LeftByCall = 0);
  /// The fixed parameters of the variadic C library routine the import a
  /// call at \p Key reaches is, where no prototype counts what it reads
  /// (`open(path, flags, ...)`: 2); 0 for any other callee.
  unsigned variadicImportFixedCount(va_t Key) const;
  /// Bind the arguments of a formatted call as its inputs, adding to \p MB
  /// the extraction of each floating one; false for any other operation.
  bool bindFormattedCall(MedBlock &MB, MedOp &MOp, const LowOp &LOp);
  MedVar loadCallStackArgument(MedBlock &Block, const LowOp &Call,
                               int64_t EntryOffset, uint16_t Bytes,
                               bool TailCall);
  /// The import slot the register an INDIR_CALL being converted goes
  /// through was loaded from, else 0.
  va_t RegisterCallSlot = 0;
  /// The routine whose summary gives the INDIR_CALL being converted its
  /// arguments, by the function-pointer variable it goes through, else 0.
  va_t CallArgumentsFrom = 0;
  /// The program may store another routine in that variable, so the call
  /// passes the first one's arguments at least, and what its caller sets
  /// (VariableCallSetup).
  bool MayCallAnotherRoutine = false;
  /// That of the call being converted, for one through such a variable.  For a
  /// dispatcher's only Vectors count: the positions that pass a number.
  CallArgumentSetup VariableCallSetup;
  void buildSsa(MedFunc &Func, const LowFunc &Low);
  void runDce(MedFunc &Func);
  // Capture the SSA immediately around this pass, before later folds or DCE.
  friend struct MedPropagationTestAccess;
  void propagate(MedFunc &Func);
  void resolveSwitchSelectorPlans(MedFunc &Func);
  void projectOriginalAddressSelectors(MedFunc &Func);
  void projectMIPSRelocatedImmediates(MedFunc &Func);
  void resolveScalarAddressModels(
      MedFunc &Func,
      const std::vector<RelocatedInstructionScalarModelOccurrence> &Models);
  void
  resolveI386GetPcModels(MedFunc &Func,
                         const std::vector<I386GetPcOccurrence> &Occurrences);
  void resolveCxxContinuationExits(MedFunc &Func, const LowFunc &Low,
                                   uint16_t PointerSize);
  void detectCc(MedFunc &Func, Arch TheArch, BinaryFormat Fmt,
                const FixedIntegerCallArguments *BoundEntry,
                const X86LinuxCall *LinuxEntry, bool ForCallSignature);
  void simplifyCfg(MedFunc &Func);
  /// Split an ARM instruction-local predicate guard from the effects it
  /// controls before SSA construction.  The skip and effect edges then receive
  /// ordinary phi placement, so an untaken load/store/control neither performs
  /// the effect nor exposes an uninitialized post-instruction register value.
  void materializePredicatedEffects(MedFunc &Func, const LowFunc &Low);

  /// Registers and temporaries share these identities, before SSA and after
  /// it: a pass that adds a temporary takes the next one.
  int allocVarId() { return NextVarId++; }

  int NextVarId = 0;
  uint32_t NextCallSiteId = 1;
  Arch TargetArch = Arch::Unknown;
  /// Set by convert(). Win64 COFF preserves RSI/RDI; SysV does not.
  BinaryFormat TargetFormat = BinaryFormat::Unknown;
  /// Where the function being converted spills its register arguments when
  /// its stack grows, as an offset from the stack pointer at entry
  /// (goMorestackSpills): the spill area, which holds none of its stack
  /// arguments.  Unset for any other function.
  std::optional<int64_t> GoArgumentSpillBegin;
  /// The register arguments a Go function's stack-growth path spills, as the
  /// entry reads detectCc takes for its parameters (goMorestackSpills).
  std::optional<GPRReadWidths> GoArgumentSpillReads;
  /// The floating arguments among them: each register and the bytes of the
  /// scalar the path spills from it, four or eight.  detectCc takes exactly
  /// these as the function's floating parameters.
  std::vector<std::pair<uint64_t, uint16_t>> GoArgumentSpillFloats;
  /// The complete operands of the Go routine being converted, which detectCc
  /// takes as its parameters, in their order: a storing write barrier's
  /// (goWriteBarrierArguments) or those a stub passes on as a stack-ABI
  /// routine's arguments (goRegisterStubArguments).  Unset for any other
  /// function.
  std::optional<FixedIntegerCallArguments> GoFixedArguments;

  const BinaryImage *Image = nullptr;
  std::shared_ptr<const X86LinuxCalls> LinuxCalls;
  const ELFIndexedData *SharedELFIndexedData = nullptr;
  const ExecutableCodeOwnerIndex *SharedCodeOwners = nullptr;
  bool SourceCallHintsEnabled = false;
  bool SourceCallRuntimeHintsEnabled = true;
  const std::map<SourceCallOccurrenceKey, SourceCallTypeHint>
      *SourceCallSiteHints = nullptr;
  LowSEHFrameUse SEHFrameUse = LowSEHFrameUse::InvocationIdentity;
  bool SourceReturnProjectionEnabled = false;
  bool GoSupportLowering = false;
  bool SettlesCalleeRecords = false;
  llvm::ArrayRef<MedReturnReg> MIPSRecordResult;
  MIPSReturnFrameFacts *MIPSFrames = nullptr;
  const std::map<va_t, SourceFunctionTypeHint> *SourceEntryTypeHints = nullptr;
  const std::map<va_t, SourceFunctionTypeHint> *SourceCalleeTypeHints = nullptr;
  const std::map<va_t, const LowFunc *> *SourceCalleeFunctions = nullptr;
  const std::set<va_t> *ZeroExtendedWordResults = nullptr;
  const AArch64BTFEvidence *AArch64BTF = nullptr;
  const std::map<va_t, const LowFunc *> *SEHFrameCallees = nullptr;
  /// A proof over the decoded frame that refuses the local unwinds modeled as
  /// jumps leaves them runtime calls: the conversion runs again without them.
  bool SEHLocalUnwindExitsEnabled = true;
  bool ModeledSEHLocalUnwindExits = false;
  struct ConversionInputs {
    const FixedIntegerCallArguments *Entry = nullptr;
    const LinuxCallbackSites *Callbacks = nullptr;
    bool ForCallSignature = false;
  };
  llvm::Expected<MedFunc>
  convertWithUnwindFallback(const LowFunc &SourceLow, Arch TheArch,
                            BinaryFormat Fmt, const ConversionInputs &Bindings);
  llvm::Expected<MedFunc> convertFunction(const LowFunc &SourceLow,
                                          Arch TheArch, BinaryFormat Fmt,
                                          const ConversionInputs &Bindings);
  const LowSEHRuntimeMemory *SEHRuntimeMemory = nullptr;
  const std::map<va_t, ObjCBlockCaptureCallFields> *ObjCBlockCaptureFields =
      nullptr;
  const std::map<va_t, std::map<unsigned, ObjCReceiverTypeHint>>
      *ObjCBlockParameterReceivers = nullptr;
  const std::map<va_t, std::map<uint64_t, ObjCReceiverTypeHint>>
      *ObjCBlockCaptureReceivers = nullptr;

  std::vector<StackSlot> StackSlots;
  /// How far a slot of this function's frame may lie from its entry stack
  /// pointer: limits::kMaxFrameSize, or as far as the stack pointer itself
  /// moves by a constant of at least that plus limits::kMaxFrameSize
  /// (analyzeStack).
  int64_t FrameBound = limits::kMaxFrameSize;

  std::map<std::pair<uint64_t, uint16_t>, int> RegVarMap;
  /// LowIR temporary offsets are reused by each instruction.  Width is part of
  /// an NdVar's identity, so two reused slots with different widths must enter
  /// distinct MedIR SSA lanes just like register views do.
  std::map<std::pair<uint64_t, uint16_t>, int> TempVarMap;

  /// Per-callee callee-cleanup pop (entry VA -> bytes); see setCalleePopMap.
  const std::map<va_t, int> *CalleePopMap = nullptr;
  const std::map<va_t, uint32_t> *CallMayWriteGPRs = nullptr;
  const std::map<va_t, GPRExitConstants> *CallExitConstants = nullptr;
  const std::map<va_t, GPRReadWidths> *CallEntryReadGPRs = nullptr;
  const std::map<va_t, GPRFamilyMask> *CallUnreadGPRs = nullptr;
  const std::map<va_t, va_t> *CallArgumentSources = nullptr;
  const std::map<va_t, int> *CallEntryStackArgs = nullptr;
  const std::set<va_t> *CallEntryStackSlots = nullptr;
  const std::map<va_t, int> *CallEntryArgumentCounts = nullptr;
  const std::map<va_t, FixedIntegerCallArguments> *CallEntryIntegerArguments =
      nullptr;
  const std::map<va_t, FloatingCallArguments> *CallEntryFloatingArguments =
      nullptr;
  const std::map<SourceCallOccurrenceKey, FixedIntegerCallArguments>
      *CallSiteIntegerArguments = nullptr;
  const std::map<SourceCallOccurrenceKey, FloatingCallArguments>
      *CallSiteFloatingArguments = nullptr;
  const std::map<SourceCallOccurrenceKey, std::vector<uint16_t>>
      *CallSiteVariadicArguments = nullptr;
  const std::set<va_t> *UserPrototypeCallees = nullptr;
  const std::set<va_t> *CallDispatchThunks = nullptr;
  const std::set<va_t> *CallArgumentForwarders = nullptr;
  std::set<va_t> *CallSummaryKeysRead = nullptr;
  const std::map<va_t, int> *CallVariadicFrom = nullptr;
  const std::map<va_t, X64HandlerArguments> *HandlerArguments = nullptr;
  const std::map<va_t, std::vector<uint16_t>> *CallEntryVariadicArguments =
      nullptr;
  const std::map<va_t, FormattedCall> *FormattedCalls = nullptr;
  const std::map<va_t, FormattedCall> *OwnFormattedCalls = nullptr;
  /// Argument registers a CallSetupBytes tracks.
  static constexpr size_t kTrackedArgSlots = 8;
  /// How many low bytes of each of the calling convention's integer argument
  /// registers the function sets on every path to a call, after any earlier
  /// call: 0 for none, 1 where some path only writes DL.
  using CallSetupBytes = std::array<uint8_t, kTrackedArgSlots>;
  /// Those of the dispatcher or variadic call being converted.
  CallSetupBytes DispatchCallSetup{};

  /// GOT/pointer-slot VAs holding a stack-probe import; see setStackProbeSlots.
  /// Null/empty until the pipeline (which has the loaded import tables)
  /// provides it.  Mach-O only.
  const std::set<va_t> *StackProbeSlots = nullptr;
  const std::set<va_t> *StaticAllocatorSlots = nullptr;
  const std::set<va_t> *StaticReleaseSlots = nullptr;
  /// The image's stack-probe helpers (setStackProbeIndex), or null.
  const libc::StackProbeIndex *StackProbes = nullptr;

  /// The addresses that name a runtime routine one intrinsic models (its
  /// imports' stubs and slots, and its symbols), with that intrinsic: those
  /// the run gave (setRuntimeRoutineCalls), else built from Image on first
  /// use.  See liftRuntimeRoutineCalls.
  const std::map<va_t, Intrinsic> *SharedRuntimeRoutineCalls = nullptr;
  std::optional<std::map<va_t, Intrinsic>> RuntimeRoutineCalls;
  /// Direct divmod call targets, from import stubs, slots and function
  /// symbols. A true value denotes a helper with 64-bit operands.
  std::optional<std::map<va_t, bool>> ArmDivModCalls;

  /// The code addresses the image's relocated code pointers hold: those the
  /// run gave (setCodePointerTargets), else built from Image on first use.
  /// See simplifyCfg.
  const std::vector<va_t> *SharedCodePointerTargets = nullptr;
  std::optional<std::vector<va_t>> CodePointerTargets;

  /// Direct-call targets proven to return i64 in the register pair; see
  /// setI64Callees.  Null until the pipeline re-converts an i64-accumulator
  /// caller with whole-program return-type knowledge.
  const std::set<va_t> *I64Callees = nullptr;

  /// Indirect (INDIR_CALL) call-site addresses to model as register-pair i64
  /// returns; see setI64IndirectSites.  Null unless the pipeline re-converts a
  /// caller whose function-pointer call threads an i64 accumulator.
  const std::set<va_t> *I64IndirectSites = nullptr;

  /// See setRegistrationFrameFacts.
  std::optional<RegistrationFrameFacts> KnownRegistrationFrameFacts;
  /// See setConstantDivisionRecovery.
  bool ConstantDivisionRecovery = false;
  /// See setPlainX86Floating.
  bool PlainX86Floating = false;
};

/// Model a 32-bit target's 64-bit integer call return (i386 EDX:EAX, ARM32
/// R1:R0): rewrite a call whose result is consumed as i64 into one that
/// produces a 64-bit temp split into the low/high return registers, so the high
/// half is not dropped.  \p ForceI64Callees lists direct-call targets proven
/// (by callee return-type inference) to return i64; those are remodeled even
/// when the local straight-line/loop-carried heuristic cannot observe the high
/// half because it is consumed as the next call's argument (recovered only
/// later in the ABI pass).  Pass nullptr for the heuristic-only run during
/// low->med conversion.  \p RegisterArguments tells that i386 functions take
/// arguments in EAX, EDX and ECX, as those of a kernel do.
void modelCallWideIntReturn(MedFunc &Func, Arch TheArch,
                            const std::set<va_t> *ForceI64Callees = nullptr);
void modelCallWideIntReturn(MedFunc &Func, Arch TheArch,
                            const std::set<va_t> *ForceI64Callees,
                            const LowFunc *SourceLow,
                            bool RegisterArguments = false);

/// Calls of \p Func, lifted as \p Low, that hand back no register pair that
/// anything takes. A loop merges whatever is left in both registers at its
/// head, so that merge alone cannot prove a pair at these sites. \p TakesHigh
/// tells whether a call takes the high word as an argument, if that is known.
std::set<va_t> callsWithoutPairResult(
    Arch TheArch, const LowFunc &Low, const MedFunc &Func,
    llvm::function_ref<std::optional<bool>(const LowOp &)> TakesHigh = nullptr);

/// Take each bit of a status image (an x86 PUSHF, an ARM MRS of APSR) whose
/// modelled flag no instruction defined since its root was entered, or since
/// an unmodelled effect left it, from the machine word the instruction read.
/// Runs on SSA MedIR.
void foldMachineFlagsIntoStatusImages(MedFunc &Func, int &NextVarId);

/// Verify MedFunc structural invariants.  Returns true if OK in every build
/// mode so pipeline completeness reports cannot silently skip malformed IR.
bool verifyMedFunc(const MedFunc &Func, const char *PassName);

/// Run the same verifier only in debug builds.  Intermediate conversion passes
/// use this inexpensive release-mode wrapper; the pipeline invokes
/// verifyMedFunc() once on the final MedIR in every build mode.
inline bool debugVerifyMedFunc(const MedFunc &Func, const char *PassName) {
#ifdef NDEBUG
  (void)Func;
  (void)PassName;
  return true;
#else
  return verifyMedFunc(Func, PassName);
#endif
}

/// The addresses that name a runtime routine one intrinsic models in \p Img
/// for \p TargetArch, with that intrinsic: the stubs and slots of its
/// imports, then its function symbols, as a static image defines the routine
/// itself at any address (an object's first function starts at 0).
std::map<va_t, Intrinsic> runtimeRoutineCallsOf(const BinaryImage &Img,
                                                Arch TargetArch);

/// The code addresses the relocated code pointers of \p Img hold, as
/// normalizeCodeAddress gives them, sorted and unique.
std::vector<va_t> codePointerTargetsOf(const BinaryImage &Img);

} // namespace neverd

#endif // NEVERD_IR_MED_LOWTOMED_H
