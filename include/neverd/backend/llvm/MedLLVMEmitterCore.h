//===- MedLLVMEmitterCore.h - MedIR to LLVM IR emitter --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Emitter that translates MedIR functions to LLVM IR modules.  Include
/// MedLLVMEmitter.h (the umbrella) rather than this header directly.
///
/// The MedLLVMEmitter class is large, so its member functions are implemented
/// across several translation units grouped by concern, in four directories of
/// lib/backend/llvm/:
///
///   emit/    MedLLVMEmitter.cpp (types, the memory-pointer primitive,
///            function declaration and module emit), MedLLVMFuncBody.cpp
///            (per-function body emission), MedLLVMOpEmitter.cpp (the MedOp
///            opcode-switch dispatch), MedLLVMFloatEmitter.cpp, MedLLVMCall.cpp
///            and MedLLVMReturn.cpp, MedLLVMIntrinsic.cpp (INTRINSIC dispatch
///            plus the inline-asm helper), MedLLVMSwitchIndex.cpp and
///            MedLLVMSwitch.cpp (jump-table index recovery and lowering).
///   resolve/ MedLLVMAddrResolve.cpp (shared SSA/base tracing),
///            MedLLVMCodePtrResolve.cpp (code-pointer tables and references),
///            MedLLVMFrameResolve.cpp, MedLLVMVarAccess.cpp (getVar/setVar).
///   data/    MedLLVMSegmentEmbed.cpp, MedLLVMWritableData.cpp,
///            MedLLVMSymbolizedPtr.cpp, MedLLVMSpillPredicate.cpp,
///            MedLLVMGlobalData.cpp (the constant-address entry point),
///            MedLLVMLiteralTable.cpp, MedLLVMIndexedGlobal.cpp, and the
///            MedLLVMConst{Class,Use,WalkedBase}.cpp classifiers.
///   eh/      MedLLVMExceptionMetadata.cpp and the MedLLVMNative*EH.cpp
///            native lowerings.
///
/// Architecture-specific intrinsic emitters and address recognizers (e.g. the
/// i386 PIC helpers in X86/MedLLVMX86GlobalData.cpp) live under X86/, AArch64/,
/// and ARM/.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_MEDLLVMEMITTERCORE_H
#define NEVERD_BACKEND_LLVM_MEDLLVMEMITTERCORE_H
#include "neverd/backend/llvm/MedLLVMEmitterState.h"
#include "neverd/ir/OperationLimits.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedDispatchSlots.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedMutableSource.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/DataSymbolBinding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/Hashing.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Error.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace neverd {

namespace index_constraint {
struct FunctionIndex;
} // namespace index_constraint
struct SyscallConvention;
class DebugContext;
struct MedDynamicStackLookups;
class MedLLVMEmitterTestPeer;
class MedLLVMProvenanceTestPeer;
class LLVMSourceMap;
class PreparedPortableX87Function;

namespace detail {
/// Hash of the emitter's composite cache keys: integers, enumerations,
/// pointers, and the tuples, pairs and arrays of them those keys are built
/// from. The caches are only ever looked up by key, so a hashed table keeps
/// what an ordered one would, without comparing whole keys on every probe.
struct ProvenanceKeyHash {
  static uint64_t mix(uint64_t Hash, uint64_t Value) {
    return Hash ^ (Value + 0x9e3779b97f4a7c15ULL + (Hash << 6) + (Hash >> 2));
  }
  static uint64_t finish(uint64_t Hash) {
    Hash ^= Hash >> 33;
    Hash *= 0xff51afd7ed558ccdULL;
    return Hash ^ (Hash >> 33);
  }
  template <typename T> uint64_t bits(const T &Value) const {
    if constexpr (std::is_enum_v<T> || std::is_integral_v<T>)
      return static_cast<uint64_t>(Value);
    else if constexpr (std::is_pointer_v<T>)
      return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(Value));
    else
      return (*this)(Value);
  }
  template <typename... Ts>
  size_t operator()(const std::tuple<Ts...> &Key) const {
    uint64_t Hash = 0;
    std::apply(
        [&](const auto &...Fields) { ((Hash = mix(Hash, bits(Fields))), ...); },
        Key);
    return finish(Hash);
  }
  template <typename A, typename B>
  size_t operator()(const std::pair<A, B> &Key) const {
    return finish(mix(mix(0, bits(Key.first)), bits(Key.second)));
  }
  template <typename T, size_t N>
  size_t operator()(const std::array<T, N> &Key) const {
    uint64_t Hash = 0;
    for (const T &Element : Key)
      Hash = mix(Hash, bits(Element));
    return finish(Hash);
  }
};
} // namespace detail

class MedLLVMEmitter {
public:
  void setSourceMap(LLVMSourceMap *Map) { SourceMap = Map; }
  /// Retain unrecovered machine values through source optimization. The
  /// opaque markers are for analysis output, not executable reconstruction.
  void setPreserveUnknownSourceValues(bool Enabled) {
    PreserveUnknownSourceValues = Enabled;
  }
  /// An inspection/source module may depend on the original loaded image.
  /// Its data stays external, including loader-relocated and runtime-written
  /// pointer cells. Standalone reconstruction keeps the default mirror mode.
  void setOriginalImageStorageForSource(bool Enabled) {
    OriginalImageStorageForSource = Enabled;
  }
  /// A single-function IR view declares its image mirrors without their
  /// initializers. It never supplies a definition for reconstruction.
  void setDeclarePointerMirrorsForInspection(bool Enabled) {
    DeclarePointerMirrorsForInspection = Enabled;
  }
  /// The native image loader relocates local label addresses in pointer slots.
  void setRelocatedDispatchLabels(bool Enabled) {
    RelocatedDispatchLabels = Enabled;
  }
  void setAnalystSourceProjection(bool Enabled) {
    AnalystSourceProjection = Enabled;
  }
  /// Reconstruct fixed Darwin AArch64 source entries from complete declared
  /// ABI hints. This changes entry transport only; arm64e image publication
  /// still requires its independent frame, pointer and loader contracts.
  void setReconstructAArch64SourceEntries(bool Enabled) {
    ReconstructAArch64SourceEntries = Enabled;
  }
  /// Display tentative control flow only in a private LLVM-to-C module.
  /// Native LLVM, patching and runtime reconstruction retain strict admission.
  void setAnalysisRecoveryForSource(bool Enabled) {
    AnalysisRecoveryForSource = Enabled;
  }
  using SourceTargetSignatures =
      std::map<std::string, std::pair<llvm::FunctionType *, unsigned>>;
  void setSourceTargetSignatures(const SourceTargetSignatures *Signatures) {
    AnalystTargets = Signatures;
  }
  /// Source-only declarations recovered by the shared call-ABI owner. They
  /// keep omitted direct callees' parameter types without emitting bodies.
  void setSourceCalleeDeclarations(llvm::ArrayRef<MedFunc> Declarations) {
    SourceCalleeDeclarations = Declarations;
  }
  /// Debug information to name the image's data by where the image's own
  /// symbols do not: publics a single function's load leaves unread.  Its
  /// lookups may run from every shard at once.
  void setDebugContext(const DebugContext *Context) { Dbg = Context; }
  /// The imports, by the stub or slot a call names each by, whose prototype
  /// a user declaration or header record layout specifies
  /// (PipelineResult::CallPrototypeArguments): a call to one
  /// passes what call-ABI recovery gave it, however many arguments the
  /// arity tables give a routine of the name.
  void setPrototypeArgumentCallees(const std::set<va_t> *Callees) {
    PrototypeArgumentCallees = Callees;
  }
  /// Emit \p Funcs into a fresh module in \p LCtx.
  ///
  /// For parallel (sharded) emission each worker owns its own LLVMContext,
  /// emitter and module, emits a *contiguous body range* of the shared function
  /// list, and the shard modules are later linked into one.  Two knobs support
  /// that:
  ///   - \p MergeableGlobals gives every synthesized global (embedded segments,
  ///     string / code-pointer tables) linkonce_odr linkage with a name that is
  ///     a pure function of its address, so identical globals emitted by two
  ///     shards collapse to one at link time.  Crucially this keeps a WRITABLE
  ///     .data/.bss segment a single shared mutable object across shards, so a
  ///     store in one function and a load in another still alias.
  ///   - \p BodyMask (when non-null, sized to \p Funcs) restricts which
  ///     functions get *bodies*: index i is emitted only if BodyMask[i] != 0.
  ///     ALL functions are still declared (so a body may reference a sibling
  ///     defined in another shard); functions the mask omits remain
  ///     declarations the linker resolves against their defining shard.  A
  ///     masked-off function may have no blocks and supply only an explicit
  ///     signature, for an external definition. No stub body is manufactured.
  ///     A null mask emits every body.
  /// \p Imports carries loader-native object symbol spellings.  The emitter
  /// converts them to target LLVM global names at its object/IR boundary.
  /// The defaults (MergeableGlobals=false, null mask) reproduce the original
  /// single-module behavior byte-for-byte.
  std::unique_ptr<llvm::Module>
  emit(const std::vector<MedFunc> &Funcs, llvm::LLVMContext &LCtx,
       const std::string &ModName = "neverd_module", Arch TheArch = Arch::X64,
       const std::vector<std::pair<va_t, std::string>> &Imports = {},
       const BinaryImage *Img = nullptr, BinaryFormat Fmt = BinaryFormat::ELF,
       bool MergeableGlobals = false,
       const std::vector<char> *BodyMask = nullptr);

  /// Emit only a privately prepared portable leaf with its exact alternate C
  /// ABI. Source image/debug settings on this emitter are not inherited.
  llvm::Expected<std::unique_ptr<llvm::Module>>
  emitPortableX87(const PreparedPortableX87Function &Prepared,
                  llvm::LLVMContext &Context, llvm::StringRef OutputTriple);

  uint64_t unhandledValueIntrinsicCount() const {
    return UnhandledValueIntrinsicCount;
  }

  /// A function whose body refused a stale code or data address, by its
  /// index in the last emit()'s functions, with the error it wrote: that
  /// emit() returned no module.  A body the module writes whose contract its
  /// LLVM cannot keep, as an original SP memory operation with an image, is
  /// named the same way before any module, and emit() throws the first one's
  /// reason.  The same functions emitted with these bodies masked off leave
  /// them declared only.
  struct RefusedBody {
    size_t Index = 0;
    std::string Reason;
  };
  const std::vector<RefusedBody> &refusedBodies() const {
    return RefusedBodies;
  }
  /// Whether the caller accounts for each body its BodyMask leaves out:
  /// another module of the same unit writes it, or the unit notes it left
  /// out.  Only then does emit() leave such a body's contract to that module
  /// or note; filtering alone hides no requirement.
  void setMaskedBodiesOwnedElsewhere(bool Owned) {
    MaskedBodiesOwnedElsewhere = Owned;
  }
  /// Whether every body the mask leaves out is left out of the whole unit,
  /// written by no module, as the bodies a serial unit's retry refused are.
  /// The program only declares such a function, so a label inside it is the
  /// function's address plus the offset (resolveDeclaredFunctionInterior).
  void setMaskedBodiesLeftOut(bool LeftOut) { MaskedBodiesLeftOut = LeftOut; }

  /// Shape observed at direct calls. The shortest and longest argument
  /// lists determine the fixed prefix. On i386 the caller may use only the
  /// low word of another caller's EDX:EAX result.
  struct DirectCallShape {
    size_t Minimum;
    size_t Maximum;
    bool IntegerPair = false;
    /// Borrowed from this unit's CallInfos, never from a shard's LLVM context.
    const SourceFunctionTypeHint *LinuxDeclaration = nullptr;
  };
  using DirectCalls = std::map<va_t, DirectCallShape>;

  /// What every shard of one unit would find alike in all of its bodies:
  /// that each passes the checks emit() makes of a body another module
  /// writes, and what the module prepasses read from every body.
  struct CheckedUnit {
    const std::vector<MedFunc> *Funcs = nullptr;
    const BinaryImage *Img = nullptr;
    Arch TheArch = Arch::Unknown;
    bool WritesMISA = false;
    bool PreserveDSPControl = false;
    std::shared_ptr<const std::set<uint64_t>> IdentityPreservingDataAddrs;
    std::shared_ptr<const DirectCalls> Calls;
  };
  /// Make, once for a unit whose shards' masks partition it, the checks each
  /// shard makes of the bodies it does not write.  Null when a body fails
  /// them (each shard then fails in its own checks) or when masked bodies
  /// are not owned elsewhere.  \p Funcs must not change before the shards
  /// emit.
  std::shared_ptr<const CheckedUnit>
  checkUnitForShards(const std::vector<MedFunc> &Funcs, Arch TheArch,
                     const BinaryImage *Image);
  /// A shard of the unit \p Unit describes leaves to it the bodies it does
  /// not write; emit() ignores it for any other unit.
  void setCheckedUnit(std::shared_ptr<const CheckedUnit> Unit) {
    CheckedUnitFacts = std::move(Unit);
  }

private:
  // Only the shard pipeline can take responsibility for verifying the
  // emitted module before the first pass, including on a retry.
  friend class Pipeline;
  enum class Verification { Emitter, ShardPipeline };
  std::unique_ptr<llvm::Module>
  emitImpl(const std::vector<MedFunc> &Funcs, llvm::LLVMContext &LCtx,
           const std::string &ModName, Arch TheArch,
           const std::vector<std::pair<va_t, std::string>> &Imports,
           const BinaryImage *Img, BinaryFormat Fmt, bool MergeableGlobals,
           const std::vector<char> *BodyMask, Verification Owner);

  llvm::ArrayRef<MedFunc> SourceCalleeDeclarations;
  const MedFunc *PortableBody = nullptr;
  const PreparedPortableX87Function *PortableInterface = nullptr;
  std::string PortableOutputTriple;
  llvm::Function *declarePortableX87Function(const MedFunc &Function);
  llvm::Value *emitPortableX87Intrinsic(const MedOp &Op,
                                        llvm::IRBuilder<> &Builder);
  bool AnalystSourceProjection = false;
  bool ReconstructAArch64SourceEntries = false;
  bool AnalysisRecoveryForSource = false;
  bool PreserveUnknownSourceValues = false;
  bool OriginalImageStorageForSource = false;
  bool RelocatedDispatchLabels = false;
  bool DeclarePointerMirrorsForInspection = false;
  bool usesOriginalImageStorage() const;
  bool isOriginalImagePageAddress(const MedVar &Value) const;
  bool isOriginalImagePageBase(uint64_t Page) const;

  std::pair<llvm::GlobalVariable *, uint64_t>
  originalImageStorage(uint64_t OwnerVA);
  const SourceTargetSignatures *AnalystTargets = nullptr;
  friend class MedLLVMEmitterTestPeer;
  friend class MedLLVMProvenanceTestPeer;

  struct AddressProvenanceWorkCounts {
    uint64_t EdgeClassifications = 0;
    uint64_t RecurrenceProofs = 0;
    uint64_t RecurrenceNodes = 0;
    uint64_t RecurrenceInitializerNodes = 0;
    uint64_t AliasNodes = 0;
    uint64_t StableOffsetProofs = 0;
    uint64_t StableOffsetNodes = 0;
    uint64_t ScalarReachNodes = 0;
    uint64_t ClosedScalarNodes = 0;
    uint64_t IndexedBaseProofs = 0;
    uint64_t IndexConstraintNodes = 0;
    uint64_t IndexedBaseNodes = 0;
    uint64_t FragmentReloadProofs = 0;
    uint64_t FrameSlotNodes = 0;
    uint64_t FrameSlotEvaluatedNodes = 0;
    uint64_t FrameSlotCacheHits = 0;
    uint64_t FrameSlotReplays = 0;
    uint64_t ProvenanceSummaries = 0;
  };

  struct FrameReloadSourceWorkCounts {
    uint64_t Queries = 0;
    uint64_t Builds = 0;
    uint64_t Hits = 0;
    uint64_t IndexBuilds = 0;
  };

  // Deterministic test observability for the recursive provenance proofs. The
  // counters never participate in an emission decision.
  mutable AddressProvenanceWorkCounts AddressProvenanceWork;
  mutable FrameReloadSourceWorkCounts FrameReloadSourceWork;
  // Test-only override for exercising fail-closed terminal-use exhaustion.
  // Production always uses the central finite limit.
  std::optional<uint64_t> TerminalUseEvidenceBudgetForTesting;
  std::optional<size_t> FrameProofBudgetForTesting;
  std::optional<size_t> LiteralAuditBudgetForTesting;

  /// Linkage for a synthesized data/table global: linkonce_odr in mergeable
  /// (sharded) mode so identical per-address globals from sibling shards merge;
  /// internal otherwise (the original standalone-module form).
  llvm::GlobalValue::LinkageTypes dataLinkage() const {
    return MergeableGlobals ? llvm::GlobalValue::LinkOnceODRLinkage
                            : llvm::GlobalValue::InternalLinkage;
  }
  /// A synthesized global emitted in mergeable (sharded) mode is defined in
  /// this same recompiled object, so mark it dso_local — codegen then addresses
  /// it PC-relative, exactly as the internal-linkage serial form did.  Without
  /// this a linkonce_odr global is not dso_local and, under the PIC relocation
  /// model, is loaded through a GOT slot the recompiled object carries no
  /// loader to populate (the round-trip harness reads it as unmapped memory).
  /// No-op in standalone mode (internal linkage is already local).
  void markSharedLocal(llvm::GlobalValue *GV) const {
    if (MergeableGlobals)
      GV->setDSOLocal(true);
  }
  /// True while emitting a shard whose globals must be link-mergeable.
  bool MergeableGlobals = false;
  uint64_t UnhandledValueIntrinsicCount = 0;
  /// Create (or return the existing) LLVM function declaration for \p Func with
  /// its recovered signature, but no body.  Emitting all declarations before
  /// any body lets a body reference a not-yet-emitted sibling — e.g. a
  /// function-pointer table whose `ptrtoint @func` entries name leaf functions
  /// the dispatcher (emitted first) would otherwise not yet see.
  llvm::Function *declareFunc(const MedFunc &Func);
  llvm::Function *emitFunc(const MedFunc &Func);
  void emitExceptionMetadata(const MedFunc &Func, llvm::Function &LLVMFunc);
  bool emitNativeSEH(const MedFunc &Func, llvm::Function &LLVMFunc,
                     const std::map<int, llvm::BasicBlock *> &OriginalBlockMap);
  /// Whether the unit's function at \p Entry, an ARM or AArch64 SEH callback,
  /// reads nothing of the parent the runtime restores for it: only its two
  /// arguments, its own stack and its return address.
  bool sehCallbackReadsOnlyArguments(va_t Entry);
  bool emitNativeX86RegistrationSEH(
      const MedFunc &Func, llvm::Function &LLVMFunc,
      const std::map<int, llvm::BasicBlock *> &OriginalBlockMap,
      const std::map<llvm::BasicBlock *, std::pair<int, int>> &PHICopyEdges);
  /// Printed C's view of an x86 `_except_handler3` or `_except_handler4`
  /// frame: each scope as WinEH pads, from the decompile view's frame facts
  /// (RegistrationDisplayFacts).
  bool emitSourceX86RegistrationSEH(
      const MedFunc &Func, llvm::Function &LLVMFunc,
      const std::map<int, llvm::BasicBlock *> &OriginalBlockMap,
      const std::map<llvm::BasicBlock *, std::pair<int, int>> &PHICopyEdges);
  bool emitNativeX86RegistrationCxx(
      const MedFunc &Func, llvm::Function &LLVMFunc,
      const std::map<int, llvm::BasicBlock *> &OriginalBlockMap,
      const std::map<llvm::BasicBlock *, std::pair<int, int>> &PHICopyEdges,
      std::function<llvm::Error()> &FinalFrameProof);
  llvm::Function *resolveX86RegistrationHandlerReference(va_t Address);
  void declareX86RegistrationJumpRuntimes(const MedFunc &Func);
  void declareX86RegistrationLocalUnwinds(const MedFunc &Func);
  llvm::Function *
  prepareX86RegistrationLocalUnwindCall(const MedOp &Op,
                                        llvm::IRBuilder<> &Builder,
                                        std::vector<llvm::Value *> &Arguments);
  llvm::Function *getX86RegistrationSEHRuntimeTarget(const MedOp &Op);
  llvm::Function *
  prepareX86RegistrationCookieCall(const MedOp &Op, int BlockId, int OpIdx,
                                   llvm::IRBuilder<> &Builder,
                                   std::vector<llvm::Value *> &Arguments);
  llvm::Function *
  prepareX86RegistrationSEHRuntimeCall(const MedOp &Op,
                                       llvm::IRBuilder<> &Builder,
                                       std::vector<llvm::Value *> &Arguments);
  bool
  emitNativeCxxEH(const MedFunc &Func, llvm::Function &LLVMFunc,
                  const std::map<int, llvm::BasicBlock *> &OriginalBlockMap);
  /// Printed C's view of a function with Microsoft C++ tables: each call in
  /// a state through neverd_eh_msvc_invoke and each throw's ThrowInfo stated
  /// again (MedLLVMSourceMsvcCxx.cpp). The unit is planned from MedIR before
  /// any body (planSourceMsvcCxx); a function and its funclets are lowered
  /// together or not at all (finalizeSourceMsvcCxx).
  void planSourceMsvcCxx(const std::vector<MedFunc> &Funcs,
                         const std::vector<char> *BodyMask);
  bool
  emitSourceMsvcCxx(const MedFunc &Func, llvm::Function &LLVMFunc,
                    const std::map<int, llvm::BasicBlock *> &OriginalBlockMap);
  void finalizeSourceMsvcCxx();
  /// Printed C's view of a Go function that defers, panics or recovers, as
  /// goSourceFlow decides it: the runtime's entries become the support
  /// library's Go routines, and a function that defers keeps an activation
  /// whose setjmp a recovery returns to (MedLLVMSourceGo.cpp).
  bool emitSourceGo(const MedFunc &Func, llvm::Function &LLVMFunc,
                    const std::map<int, llvm::BasicBlock *> &OriginalBlockMap);
  /// The C word holding the translated function that the static Go closure
  /// at \p Address names; null where \p Address is no such closure.
  llvm::Constant *sourceGoFuncValue(va_t Address);
  llvm::Function *sourceMsvcFunction(va_t Address);
  llvm::GlobalVariable *sourceMsvcThrowDescriptor(va_t ThrowInfo);
  llvm::GlobalVariable *sourceMsvcFunctionTable(const MedFunc &Func,
                                                llvm::Function &LLVMFunc,
                                                llvm::Constant *Jumps,
                                                size_t JumpCount);
  /// Lower a decoded Itanium LSDA to the landing-pad EH model: a personality,
  /// an `invoke` for every call the call-site table protects, and a
  /// `landingpad` carrying the clauses the action chain names.  Rust rides the
  /// same tables on every non-MSVC target, so this covers it too.
  bool emitNativeItaniumEH(
      const MedFunc &Func, llvm::Function &LLVMFunc,
      const std::map<int, llvm::BasicBlock *> &OriginalBlockMap);
  void emitOp(const MedOp &Op, llvm::IRBuilder<> &Builder, int BlockId,
              int OpIdx);
  /// CALL/INDIR_CALL and RETURN lowering, carved out of the emitOp opcode
  /// switch into MedLLVMCall.cpp and MedLLVMReturn.cpp to keep emitOp a
  /// readable dispatcher.
  void emitCallOp(const MedOp &Op, llvm::IRBuilder<> &Builder, int BlockId,
                  int OpIdx);
  void defineCallClobbers(const MedOp &Op, llvm::IRBuilder<> &Builder);
  void emitReturnOp(const MedOp &Op, llvm::IRBuilder<> &Builder, int BlockId);
  void markCxxContinuationReturn(const MedOp &Op, int BlockId,
                                 llvm::ReturnInst &Return);
  void initializeCxxContinuationPlans(const std::vector<MedFunc> &Funcs,
                                      const std::vector<char> *BodyMask);
  void finalizeCxxContinuationPlans();
  static bool sameCxxContinuationReturnValue(const MedVar &Left,
                                             const MedVar &Right);

  llvm::Value *toVec(llvm::Value *V, llvm::Type *VTy,
                     llvm::IRBuilder<> &Builder);
  llvm::Value *fromVec(llvm::Value *V, llvm::IRBuilder<> &Builder);
  llvm::Value *widenToI128(llvm::Value *V, llvm::IRBuilder<> &Builder);

  llvm::Value *emitIntrinsic(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitMIPSScalar(const MedOp &Op, Intrinsic Id,
                              llvm::IRBuilder<> &Builder);
  llvm::Value *emitX86AmxState(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitX86CompressExpand(const MedOp &Op, Intrinsic Id,
                                     llvm::IRBuilder<> &Builder);
  llvm::Value *emitX86FourSource(const MedOp &Op, llvm::IRBuilder<> &B);
  bool tryEmitX86NativeMemoryFunction(const MedFunc &Function);
  llvm::Value *emitX86APXAtomic(const MedOp &Op, Intrinsic Id,
                                llvm::IRBuilder<> &Builder);
  llvm::Value *emitX86RepState(const MedOp &Op, Intrinsic Id,
                               llvm::IRBuilder<> &Builder);
  llvm::Value *emitX64CallRCX(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitX86BoundedLeaf(const MedOp &Op, Intrinsic Id,
                                  llvm::IRBuilder<> &B);
  llvm::Value *emitX86Sgx(const MedOp &Op, Intrinsic Id,
                          llvm::IRBuilder<> &Builder);
  llvm::Value *emitX86SystemState(const MedOp &Op, Intrinsic Id,
                                  llvm::IRBuilder<> &Builder);
  llvm::Value *emitX86Hle(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitX86Virtualization(const MedOp &Op, Intrinsic Id,
                                     llvm::IRBuilder<> &Builder);
  llvm::Value *emitSEHRegisterIntrinsic(const MedOp &Op,
                                        llvm::IRBuilder<> &Builder);
  llvm::Value *emitFloatOp(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitAesIntrinsic(const MedOp &Op, Intrinsic IC,
                                llvm::IRBuilder<> &Builder);
  llvm::Value *emitShaIntrinsic(const MedOp &Op, Intrinsic IC,
                                llvm::IRBuilder<> &Builder);
  llvm::Value *emitGfniIntrinsic(const MedOp &Op, Intrinsic IC,
                                 llvm::IRBuilder<> &Builder);
  llvm::Value *emitVdbpsadbwIntrinsic(const MedOp &Op, Intrinsic IC,
                                      llvm::IRBuilder<> &Builder);
  llvm::Value *emitShuffleIntrinsic(const MedOp &Op, Intrinsic IC,
                                    llvm::IRBuilder<> &Builder);
  llvm::Value *emitPshufb(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitUnpackShuffle(const MedOp &Op, Intrinsic IC,
                                 llvm::IRBuilder<> &Builder);
  llvm::Value *emitImmShuffle(const MedOp &Op, Intrinsic IC,
                              llvm::IRBuilder<> &Builder);
  llvm::Value *emitMovDup(const MedOp &Op, Intrinsic IC,
                          llvm::IRBuilder<> &Builder);
  llvm::Value *emitPshufw(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitVBroadcast(const MedOp &Op, Intrinsic IC,
                              llvm::IRBuilder<> &Builder);
  llvm::Value *emitPermd(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitPackedShift(const MedOp &Op, Intrinsic IC,
                               llvm::IRBuilder<> &Builder);
  llvm::Value *emitMiscSimd(const MedOp &Op, Intrinsic IC,
                            llvm::IRBuilder<> &Builder);
  llvm::Value *emitPcmpStr(const MedOp &Op, Intrinsic IC,
                           llvm::IRBuilder<> &Builder);
  llvm::Value *emitMaskedMemOp(const MedOp &Op, Intrinsic IC,
                               llvm::IRBuilder<> &Builder);
  llvm::Value *emitBitManipSimd(const MedOp &Op, Intrinsic IC,
                                llvm::IRBuilder<> &Builder);
  llvm::Value *emitPmovmskb(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitPhminposuw(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitDpps(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitMpsadbw(const MedOp &Op, llvm::IRBuilder<> &Builder);

  bool emitSideeffectIntrinsic(const MedOp &Op, Intrinsic IC,
                               llvm::IRBuilder<> &Builder);

  // x86 side-effect dispatch and helpers
  bool emitX86RegistrationDivision(const MedBlock &Block, size_t &Index,
                                   llvm::IRBuilder<> &Builder);
  bool emitX86Sideeffect(const MedOp &Op, Intrinsic IC,
                         llvm::IRBuilder<> &Builder);
  bool emitX86DebugTrap(const MedOp &Op, Intrinsic IC,
                        llvm::IRBuilder<> &Builder);
  bool emitX86Fence(const MedOp &Op, Intrinsic IC, llvm::IRBuilder<> &Builder);
  bool emitX86CacheOp(const MedOp &Op, Intrinsic IC,
                      llvm::IRBuilder<> &Builder);
  bool emitX86Privileged(const MedOp &Op, Intrinsic IC,
                         llvm::IRBuilder<> &Builder);
  /// Operand-carrying privileged/system instructions whose operands are
  /// captured at lift time (descriptor-table loads/stores, INVLPG, XABORT).
  bool emitX86SystemAsm(const MedOp &Op, Intrinsic IC,
                        llvm::IRBuilder<> &Builder);
  /// Emit `Mn ($0)` inline asm with the captured address operand
  /// (Op.Inputs[1]) as a pointer, or bare `Mn` when no address was captured.
  void emitX86StateSnapshot(const MedOp &Op, Intrinsic IC,
                            llvm::IRBuilder<> &Builder);
  void emitX86MemPtrAsm(const char *Mn, const MedOp &Op,
                        llvm::IRBuilder<> &Builder);
  /// Ordered RDMSR/WRMSR and scalar port I/O through the shared native plan.
  llvm::Value *emitX86ScalarSystem(const MedOp &Op, Intrinsic IC,
                                   llvm::IRBuilder<> &Builder);
  /// MOV selector access, including retained ambient effects of dead reads.
  llvm::Value *emitX86SegmentMove(const MedOp &Op, Intrinsic IC,
                                  llvm::IRBuilder<> &Builder);
  /// SLDT/STR/SMSW with a register destination — store a system register into
  /// a GPR (value-producing).
  llvm::Value *emitX86DescriptorState(const MedOp &Op, Intrinsic IC,
                                      llvm::IRBuilder<> &Builder);

  // AArch64 side-effect dispatch and helpers
  bool emitAArch64Sideeffect(const MedOp &Op, Intrinsic IC,
                             llvm::IRBuilder<> &Builder);
  bool emitAArch64Barrier(const MedOp &Op, Intrinsic IC,
                          llvm::IRBuilder<> &Builder);
  bool emitAArch64Hint(const MedOp &Op, Intrinsic IC,
                       llvm::IRBuilder<> &Builder);
  bool emitAArch64Exception(const MedOp &Op, Intrinsic IC,
                            llvm::IRBuilder<> &Builder);

  // ARM side-effect dispatch and helpers
  bool emitARMSideeffect(const MedOp &Op, Intrinsic IC,
                         llvm::IRBuilder<> &Builder);
  bool emitARMBarrier(const MedOp &Op, Intrinsic IC,
                      llvm::IRBuilder<> &Builder);
  bool emitARMException(const MedOp &Op, Intrinsic IC,
                        llvm::IRBuilder<> &Builder);

  // x86 value-producing INTRINSIC
  llvm::Value *emitX86IntrinsicValue(const MedOp &Op, Intrinsic IC,
                                     llvm::IRBuilder<> &Builder);
  llvm::Value *emitRdtscValue(const MedOp &Op, Intrinsic IC,
                              llvm::IRBuilder<> &Builder);
  llvm::Value *emitCpuidValue(const MedOp &Op, llvm::IRBuilder<> &Builder);
  llvm::Value *emitXgetbvValue(const MedOp &Op, llvm::IRBuilder<> &Builder);
  /// The x87 control word the unit holds now, read with the owned FNSTCW
  /// contract that X87ReadControl lowers to.
  llvm::Value *emitX87ControlRead(llvm::IRBuilder<> &Builder);
  llvm::Value *emitRepString(const MedOp &Op, Intrinsic IC,
                             llvm::IRBuilder<> &Builder);

  // ARM value-producing INTRINSIC
  llvm::Value *emitARMIntrinsicValue(const MedOp &Op, Intrinsic IC,
                                     llvm::IRBuilder<> &Builder);

  // AArch64 value-producing INTRINSIC
  llvm::Value *emitAArch64IntrinsicValue(const MedOp &Op, Intrinsic IC,
                                         llvm::IRBuilder<> &Builder);
  /// A supervisor call given an operating system's register contract.
  llvm::Value *emitLinuxSyscall(const MedOp &Op,
                                const SyscallConvention &Convention,
                                llvm::IRBuilder<> &Builder);
  /// Return the address operand of an intrinsic whose backend owns complete
  /// relocation-aware memory resolution.  Function-wide fragment auditing
  /// uses this same role map so stored values remain escape sinks while the
  /// address is deferred to the specialized memory owner.
  std::optional<uint8_t> atomicIntrinsicAddressInput(const MedOp &Op) const;
  /// Shared memory owner for generic and AArch64 intrinsic atomics.  It tries
  /// exact/global and writable-run models before allowing a numeric fallback;
  /// an incomplete address fragment may never cross that fallback.
  llvm::Value *resolveAtomicMemoryPtr(
      const MedVar &AddressVar, uint16_t AccessBytes, llvm::Type *AccessTy,
      llvm::IRBuilder<> &Builder,
      NdMemoryAddressSpace AddressSpace = NdMemoryAddressSpace::Default);
  void emitVoidInlineAsm(const char *Mnemonic, const MedOp &Op,
                         llvm::IRBuilder<> &Builder);

  // x86-64 wide DIV/IDIV (MedLLVMX86ValueEmitter.cpp)
  llvm::Value *emitX86WideDivRem(llvm::IRBuilder<> &Builder,
                                 llvm::Value *Dividend, llvm::Value *Divisor,
                                 bool IsSigned, bool WantRem);

  llvm::Type *sizeToType(uint16_t Size);
  llvm::Type *mapNdtype(const TypeRef &Ty);
  llvm::Value *getIncomingParameter(const MedVar &V,
                                    llvm::IRBuilder<> &Builder);
  /// A pointer-sized value still supplied by a bound register argument.
  /// The entry copy may name the same register on both sides.
  bool isBoundEntryWord(const MedVar &V) const;
  /// Strip only full-width SSA copies when proving a returned choice.
  const MedVar *returnedWordSource(const MedVar &V) const;
  /// The complete SSA result of a call, with the width of a pointer.
  bool isPointerSizedCallResult(const MedVar &V, const MedOp *Def) const;
  /// An argument, a call result or a word loaded from caller or program
  /// storage.
  bool isRuntimeReturnWord(const MedVar &Source) const;
  struct ReturnedDataPhi {
    llvm::AllocaInst *Original = nullptr;
    llvm::AllocaInst *Slot = nullptr;
    std::map<int, llvm::Constant *> Addresses;
  };
  ReturnedDataPhi planReturnedDataPhi(const MedBlock &Block,
                                      const PhiNode &Phi);
  /// Whether \p V, the function's incoming register, holds nothing its
  /// caller chose: a register the convention leaves unspecified at entry
  /// (TargetRegInfo::isUnspecifiedAtEntry) of a function whose debug
  /// signature follows the platform's convention with a fixed list of
  /// parameters it types. Source output then takes it as any value, not as
  /// machine state it failed to recover.
  bool entryRegisterUnspecified(const MedVar &V) const;
  llvm::Value *getVar(const MedVar &V, llvm::IRBuilder<> &Builder);
  /// Whether no function, lifted block or symbol's literal among the code
  /// names the code address \p V, with its mode bit or without: getVar
  /// refuses it, and no reader finds code there either.
  bool namesNoCode(const MedVar &V);
  /// Refuse the body for the code address \p V, as getVar does.
  void refuseCodeAddress(const MedVar &V);
  /// Refuse the body if anything but its entry seed (\p EntrySeeds) uses
  /// the slot of a copy emitOp did not store.
  void settleDeferredCodeCopies(llvm::ArrayRef<llvm::StoreInst *> EntrySeeds);
  /// Materialize an x86 FS/GS offset as an integer expression.  Segment
  /// offsets occupy a distinct address domain: constants whose bit pattern
  /// happens to equal an image VA must not be rewritten to ptrtoint(@global)
  /// or ptrtoint(@function).  Rebuild the pure integer dependency chain with
  /// raw constants instead of reusing a potentially symbolized SSA value.
  /// An offset that cannot be rebuilt so refuses its body, not the unit.
  llvm::Value *getRawSegmentOffset(const MedVar &V, llvm::IRBuilder<> &Builder);
  /// Materialize an x86 REP MOVS/STOS count the same way: it is an integer,
  /// so its constants stay raw where their bits equal an image VA. Unlike an
  /// offset it may derive from a process pointer, as a pointer difference
  /// does, and then takes that pointer's runtime bits. An image address
  /// among the raw constants beside such a pointer would mix the original
  /// and the runtime coordinates, so that body is refused.
  llvm::Value *getRawRepeatCount(const MedVar &V, llvm::IRBuilder<> &Builder);
  enum class RawIntegerRole : uint8_t { SegmentOffset, RepeatCount };
  llvm::Value *getRawInteger(const MedVar &V, RawIntegerRole Role,
                             llvm::IRBuilder<> &Builder);
  /// Materialize a constant copied along a PHI edge. Ordinary and exceptional
  /// edges must share this policy: untagged legacy constants remain raw,
  /// while an occurrence carrying architectural address origin goes through
  /// getVar and retains its relocatable identity.
  llvm::Value *getPhiIncomingConstant(const MedVar &V, uint16_t OutputSize,
                                      llvm::IRBuilder<> &Builder);

  /// Use the same entry evidence when copying a constant on an edge and
  /// when proving the identity of the value at the join.
  MedVar phiEdgeIdentity(MedVar V, uint16_t OutputSize);

  /// Materialize one PHI-edge value using the same occurrence policy for
  /// ordinary and exceptional edges.  Exact code identities are rebuilt at
  /// the edge, while already relocation-aware dynamic relations keep their
  /// emitted SSA value.
  llvm::Value *getPhiIncomingValue(const MedVar &V, uint16_t OutputSize,
                                   llvm::IRBuilder<> &Builder);
  /// Return the exact primary data-address model getVar applies before
  /// materializing a constant: true means ptrtoint(@global), false means the
  /// original numeric VA unless trusted pointer intent requires emission to
  /// fail closed. Address resolvers use this same predicate so a
  /// forwarded/COPY arm is never classified merely by its SSA shape.
  bool getVarSymbolizesDataConstant(uint64_t Val, uint16_t Size) const;
  /// Return whether the concrete occurrence \p V is emitted through a data
  /// global. Unlike the legacy value classifier above, this preserves the
  /// architectural address-origin bit and the special direct-PHI constant
  /// path used by emitFunc. Only bit-preserving, same-width forwarders are
  /// followed; PHIs, selects, loads, arithmetic, and width changes remain the
  /// responsibility of their structural provenance walkers.
  bool
  dataOccurrenceSymbolizes(const MedVar &V,
                           bool DirectPhiConstantBypassesGetVar = false) const;
  /// Occurrence-aware counterpart of getVarMayRelocateConstant for audits
  /// that care about either a data or function symbol. Direct untagged PHI
  /// constants retain the raw edge-copy model; tagged constants and ordinary
  /// operation inputs follow the same data/code precedence as getVar.
  bool constantOccurrenceMayRelocate(
      const MedVar &V, bool DirectPhiConstantBypassesGetVar = false) const;
  struct ConstantProvenanceSummary {
    enum class ValueModel : uint8_t {
      Unknown,
      Scalar,
      AddressFragment,
      Address,
      Mixed,
    };
    ValueModel Model = ValueModel::Unknown;
    bool SawAddressFragment = false;

    bool hasExplicitProvenance() const { return Model != ValueModel::Unknown; }
  };
  /// Conservatively summarize explicit constant provenance through
  /// pointer/value-preserving SSA, merges, arithmetic, and proven frame
  /// reloads. Escape sinks use this before any value-global resolver. Scalar,
  /// fragment, and mixed values do not acquire pointer meaning from numeric
  /// coincidence; a complete Address relation may still need the consumer's
  /// data owner because PC/literal and GOT/GOTOFF leaves intentionally remain
  /// numeric until their final use. An incomplete page fragment must never
  /// escape as a frozen VA.
  ConstantProvenanceSummary summarizeConstantProvenance(const MedVar &V) const;
  ConstantProvenanceSummary
  summarizeConstantProvenanceUncached(const MedVar &V) const;
  /// Query the exact function-wide address-fragment taint closure built before
  /// body emission. This is the authoritative sink policy; unlike the richer
  /// provenance summary it has no recursion budget and therefore cannot lose
  /// an incomplete page/truncated-address relation (or invent one) on a deep
  /// forwarding chain.
  bool occurrenceHasAddressFragmentTaint(const MedVar &V) const;
  /// Prove one raw AArch64 page through complete, pointer-width forwarding
  /// components. Every component must reach an identical fragment seed.
  /// This proves the page bits only; a memory owner must complete the address.
  std::optional<uint64_t> uniformAddressFragment(const MedVar &V) const;
  /// A page-base fragment may be spilled only to a canonical, nonescaping
  /// synthetic-frame slot so a later address-forming use can complete it.
  /// Every other STORE of the fragment is a true value escape.
  bool addressFragmentCanStayInLocalFrameSlot(const MedVar &SlotAddr,
                                              uint16_t StoredSize) const;
  /// Every aliasing read must have exact reaching stores. A non-null
  /// OnlyRead also excludes other reads and escapes of interior bytes.
  bool frameSlotHasProvenReads(const MedVar &SlotAddr, uint16_t StoredSize,
                               const MedOp *OnlyRead) const;
  bool rejectEscapingAddressFragment(const MedVar &V,
                                     const char *SinkDescription) const;
  /// The non-recursive core of getVarSymbolizesDataConstant.  This excludes
  /// induction-string closure so the induction recognizer can ask how a
  /// constant would otherwise be emitted without recursively justifying
  /// itself.
  bool getVarDirectlySymbolizesDataConstant(uint64_t Val, uint16_t Size) const;
  /// Pointer intent before the materialization-route check.  This is kept
  /// separate so getVar can fail closed for a trusted mapped/anchored pointer
  /// whose required global cannot be built, while ignoring stray loader hints
  /// for unmapped or unreadable scalar values.
  bool getVarHasDirectDataSymbolizationIntent(uint64_t Val,
                                              uint16_t Size) const;
  /// True when getVar may replace the original numeric bit pattern with a
  /// relocatable data/function address.  Constant control folding must stop at
  /// such a leaf: comparisons on original image VAs are not invariant after
  /// the rebuilt object is linked at a different address.
  bool getVarMayRelocateConstant(uint64_t Val, uint16_t Size) const;
  /// Materialize one operand of a proven address relation without changing how
  /// another occurrence of the same numeric constant is classified.
  llvm::Value *materializeDataRelationConstant(uint64_t Val, uint16_t Size,
                                               llvm::IRBuilder<> &Builder,
                                               uint64_t OwnerVA = InvalidVA);
  void setVar(const MedVar &V, llvm::Value *Val, llvm::IRBuilder<> &Builder);

  /// Lower an INDIR_BR with a resolved jump table into an LLVM switch on the
  /// table index.  Returns false when no matching table is found so the
  /// caller can fall back to a plain branch.
  /// Emit the indirect jump of a value dispatch (JumpTable::ValueDispatch):
  /// a switch on the value it jumps to, with a case for the original address
  /// of each label and a trap for any other value.
  bool emitValueDispatch(const MedBlock &Blk, const MedOp &BrOp,
                         std::map<int, llvm::BasicBlock *> &BBMap,
                         llvm::IRBuilder<> &Builder);
  bool emitJumpTableSwitch(const MedBlock &Blk, const MedOp &BrOp,
                           std::map<int, llvm::BasicBlock *> &BBMap,
                           llvm::IRBuilder<> &Builder);
  bool emitAnalysisDispatch(const MedBlock &Block, const MedOp &Branch,
                            const std::map<int, llvm::BasicBlock *> &BBMap,
                            llvm::IRBuilder<> &Builder);

  /// Synthesize the byte-offset switch selector for a two-table dispatch
  /// (`base = cond ? A : B; jmp *base[idx]`, see JumpTable::TwoTableSelect):
  /// the merged table is indexed by the exact post-SSA SelectOffset plan
  /// exported from the resolver-certified Low occurrences.  No MedIR DAG or
  /// physical-register rescan is permitted here.
  llvm::Value *synthesizeTwoTableSelector(const JumpTable &JT, int BlockId,
                                          llvm::IRBuilder<> &Builder);

  /// The function, image and definition lookups the shared dispatch selector
  /// recovery (MedDispatchSlots.h) reads.
  MedDispatchContext dispatchContext() const;

  /// Trace an INDIR_BR target var back to the scaled index of its table load,
  /// forwarding through a stack spill of the target (a peeled first switch
  /// iteration stores the table-loaded target to a slot and reloads it before
  /// the indirect branch) so the genuine switch variable is recovered.
  std::optional<MedVar> findSwitchIndex(const MedBlock &Blk,
                                        const MedVar &Target) const;

  /// The frame-slot key (addrSlotKey form) that a dispatch block's INDIR_BR
  /// target is reloaded from, for the -O0 computed-goto shape `t = load [slot];
  /// br t`.  Empty if the target is not a frame reload.
  std::optional<std::pair<std::pair<int, int>, int64_t>>
  reloadSlotKeyOf(const MedBlock &Blk, const MedOp &BrOp) const;

  /// In predecessor goto-site block \p Pred, find its store to \p SlotKey and
  /// trace the stored (table-loaded) value back to its scaled index.
  std::optional<MedVar> tracePredSwitchIndex(
      const MedBlock &Pred,
      const std::pair<std::pair<int, int>, int64_t> &SlotKey) const;

  /// Shared core for constant-index computed-goto recovery: trace \p Val (a
  /// stored/branched table-loaded target) through \p defOf to its LOAD, fold
  /// the load address to a pure constant VA, and map it to a \p JT table entry
  /// (BaseAddr/EntrySize) — returning that entry's switch-case value as a
  /// constant index.  Returns nullopt when the address is not a pure constant
  /// inside \p JT's table (a variable-index load has a non-constant leaf and
  /// does not fold; a constant into a different table maps out of range), so it
  /// never produces a spurious index.
  std::optional<MedVar> constIndexFromTableLoad(
      const MedVar &Val,
      const std::function<const MedOp *(const MedVar &)> &defOf,
      const JumpTable &JT, bool RequireAuthenticatedLoad) const;

  /// A CONSTANT-index goto-site (`goto *tab[k]` with literal k) is folded by
  /// clang -O0 to a load from a constant table-slot address, leaving no scaled
  /// index for tracePredSwitchIndex to recover.  In predecessor \p Pred, find
  /// its store to \p SlotKey and resolve the constant index via
  /// constIndexFromTableLoad.  (The -O0 shared-dispatch shape, e.g. AArch64,
  /// where every goto-site funnels through one dispatch block.)
  std::optional<MedVar> tracePredConstDispatchIndex(
      const MedBlock &Pred,
      const std::pair<std::pair<int, int>, int64_t> &SlotKey,
      const JumpTable &JT) const;

  /// A single-site constant-index goto (`jmp *tab+k`): the table read is in (or
  /// dominates) the dispatch block and has no scaled index, so the
  /// variable-index tracers miss it.  Trace \p BrOp's target through a
  /// function-wide def map and resolve the constant index via
  /// constIndexFromTableLoad.  Covers the shape where each goto-site is its own
  /// indirect branch rather than funneling into a shared dispatch (e.g. 32-bit
  /// x86/ARM -O0).  Returns nullopt unless the target folds to a pure constant
  /// entry of \p JT.
  std::optional<MedVar>
  traceConstBranchIndex(const MedOp &BrOp, const JumpTable &JT,
                        bool RequireAuthenticatedLoad) const;

  /// The table base VA a predecessor goto-site's stored value is loaded from
  /// (the
  /// `&tab` in `tab[idx]`), restricted to a constant landing in a
  /// non-executable data segment.  Used to confirm every predecessor of a
  /// shared multi-site dispatch indexes the *same* table — clang -O0 funnels
  /// all `goto *p` in a function through ONE dispatch block, so two distinct
  /// tables (`goto *t1[i]` and `goto *t2[j]`) share it; a single switch on a
  /// merged index would then mis-route.  The data-segment filter excludes a
  /// PC-relative base's `.text` PC constant (ARM), which is per-site and not
  /// the table; such bases return nullopt and the caller treats them leniently
  /// (the common single-table threaded-dispatch shape keeps working).
  std::optional<uint64_t>
  predTableBaseVA(const MedBlock &Pred,
                  const std::pair<std::pair<int, int>, int64_t> &SlotKey) const;

  /// -O0 shared/decoupled computed-goto dispatch: the indirect branch block
  /// only reloads a spilled target (`t = load [slot]; br t`) while the scaled
  /// table load + index live in a *predecessor* goto-site block (`... load
  /// [base,idx,scale]; store [slot]; br dispatch`).  findSwitchIndex sees only
  /// the frame reload, so cross into the (single) predecessor: find its store
  /// to the same slot and trace the stored value back to its scaled index.
  /// Returns the index var (defined in the dominating predecessor, valid via
  /// getVar in the dispatch block).  Single-predecessor only; the
  /// multi-predecessor shared dispatch is handled by
  /// synthesizeSharedDispatchIndex.
  std::optional<MedVar> findSwitchIndexCrossBlock(const MedBlock &Blk,
                                                  const MedOp &BrOp) const;

  /// Multi-predecessor shared -O0 computed-goto dispatch: every goto-site
  /// stores its own index-selected target to a common slot, so no single index
  /// value dominates the dispatch.  Recover each predecessor's index, route
  /// them into a fresh common slot (a store per predecessor, deferred via
  /// PendingDispatch Stores), and return the dispatch-block load of that slot
  /// as the switch index.  Returns null when any predecessor's index cannot be
  /// recovered (the caller then leaves the branch unresolved/loud rather than
  /// mis-dispatching).
  llvm::Value *synthesizeSharedDispatchIndex(const MedBlock &Blk,
                                             const MedOp &BrOp,
                                             const JumpTable &JT,
                                             llvm::IRBuilder<> &Builder);

  llvm::Value *getMemoryPtr(llvm::Value *Addr, llvm::Type *ValType,
                            llvm::IRBuilder<> &Builder);

  /// True when \p Addr is a negative displacement within the lifted frame.
  bool isFrameRelativeDisplacement(uint64_t Addr, unsigned BitWidth) const;

  /// FrameBase + signed stack displacement; null if not applicable.
  llvm::Value *tryFrameRelativePtr(llvm::Value *Addr,
                                   llvm::IRBuilder<> &Builder);

  llvm::Constant *tryResolveGlobalData(uint64_t Addr,
                                       uint16_t DataSizeHint = 0);

  /// A finite direct memory access may use the relocation-free byte interval
  /// around it without materializing unrelated pointer slots in its segment.
  /// Address-valued and indexed uses still demand the complete mirror.
  llvm::Constant *tryResolveDirectDataBytes(uint64_t Addr, uint16_t Size,
                                            uint64_t OwnerVA = InvalidVA);
  /// Redirect earlier finite accesses when a complete mirror becomes needed.
  void rebindDirectDataBytes(llvm::Constant *Mirror, uint64_t Begin,
                             uint64_t End);
  /// The read-only copy of the string literal an image symbol spells at
  /// \p Addr (StringLiteralSymbols.h), every byte of it, or null.  MSVC puts
  /// literals among a kernel's code, where an address of one has no code
  /// identity to take.
  llvm::Constant *resolveSymbolStringLiteral(va_t Addr);
  /// Resolve a direct memory-address occurrence without discarding its
  /// relocation owner. COPY-folded exact occurrences use the owned route;
  /// legacy numeric constants retain the value-only fallback.
  llvm::Constant *tryResolveDirectGlobalDataAddress(const MedVar &Address,
                                                    uint16_t DataSizeHint = 0);
  /// A retained text label, possibly with a constant byte displacement.
  /// Uses the same symbol for address arithmetic and memory accesses.
  llvm::Constant *resolveLinkedAssemblyStorage(const MedVar &Address);
  /// Resolve a relocation-authenticated data address through the section/run
  /// that owns the relocation symbol. Target and owner differ for one-past
  /// pointers, and Target==0 may still name a mapped .bss in ET_REL input.
  /// WholeOwner forbids suffix/compact copies when an original instruction
  /// retains a displacement that must execute inside the same storage run.
  llvm::Constant *tryResolveOwnedGlobalData(uint64_t Addr, uint64_t OwnerVA,
                                            uint16_t DataSizeHint = 0,
                                            bool WholeOwner = false);
  /// \p Addr in the image's own PE headers, or one past them for the header
  /// owner, as `@__ImageBase + offset` (BinaryImage::imageBaseOffset).  The
  /// module declares the linker's symbol and never copies a header byte.
  /// Null for any other address or owner, and when another module identity
  /// holds the name, which refuses the emission.
  llvm::Constant *tryResolveImageHeaderData(uint64_t Addr,
                                            uint64_t OwnerVA = InvalidVA);

  /// True when tryResolveGlobalData has a concrete address-local route for
  /// \p Addr. Loader relocation evidence identifies pointer intent, but it does
  /// not override mapping permissions, missing bytes, or segment-embedding
  /// limits. Context-sensitive routes may impose a stronger canonical-global
  /// invariant and fail closed. Keep classification and materialization on
  /// this contract so a value predicted as relocatable never silently falls
  /// back to its stale VA.
  bool canResolveGlobalDataConstant(uint64_t Addr) const;

  /// Compute the exact read-only segment run embedRodataRun would materialize.
  /// Returns false when \p SegVA is not an eligible segment start or the run
  /// cannot be represented by one bounded global.
  bool rodataRunBounds(uint64_t SegVA, uint64_t &RunStart,
                       uint64_t &RunEnd) const;

  /// Compute the exact writable segment run embedWritableRun would
  /// materialize. Returns false for non-mutable or oversized segments.
  bool writableRunBounds(uint64_t SegVA, uint64_t &RunStart,
                         uint64_t &RunEnd) const;

  /// Embed the maximal contiguous run of read-only, non-executable data
  /// segments containing the segment at \p SegVA as one internal global,
  /// preserving the original relative layout (alignment gaps zero-filled).
  /// Merging adjacent rodata segments keeps PC-relative references that cross a
  /// section boundary valid in the recompiled object (e.g. a switch-to-string
  /// `.rodata` offset table pointing into `.rodata.str1.1`).  Returns {global,
  /// VA of its first byte}: the run's start, or below it when a section in
  /// the run needs more alignment than the start has, so every address keeps
  /// its residue.  {nullptr, 0} when SegVA is not an embeddable rodata
  /// segment or the run exceeds the embed cap (caller falls back to the
  /// single-segment path).  For a lone rodata segment the run is that segment,
  /// identical to the prior embed.
  std::pair<llvm::GlobalVariable *, uint64_t> embedRodataRun(uint64_t SegVA);

  /// Embed an EXECUTABLE segment's bytes (an ARM32 `.text`-embedded NEON
  /// constant pool, an x86/i386 PIC literal) as ONE read-only global so every
  /// constant load past the code resolves through a single GEP — the executable
  /// dual of embedRodataRun, replacing the per-constant O(N) overlapping copies
  /// each `vldr`/`adr` would otherwise spawn.  Cached per segment.  Returns
  /// {global, segment-start VA}, or {nullptr, 0} when the segment is empty or
  /// exceeds the embed cap.
  std::pair<llvm::GlobalVariable *, uint64_t>
  embedExecSegmentRun(const Segment *Seg);

  /// Embed the data an executable segment past the embed cap keeps beside
  /// its code, the run of sections around \p Addr that hold no instructions
  /// (dataSectionRunAt), as ONE read-only global: Mach-O's
  /// __TEXT holds __const, __cstring and Go's __gopclntab after __text, and
  /// every constant there would otherwise take its own copy of up to
  /// kMaxEmbeddedDataLen bytes. Cached per run. Returns {global, run-start
  /// VA}, or {nullptr, 0} where \p Addr lies in no such run, the run exceeds
  /// the embed cap or its bytes, or it holds a relocated pointer.
  std::pair<llvm::GlobalVariable *, uint64_t>
  embedExecDataRun(const Segment *Seg, uint64_t Addr);

  /// Materialize one immutable-data run using its canonical representation.
  /// Executable containers use the bounded executable-byte mirror,
  /// non-executable segments with loader-proven pointer slots use
  /// buildCodePtrSegmentGlobal, and only pointer-free immutable data uses
  /// embedRodataRun. Pointer-mirror failure never falls back to raw bytes.
  /// Returns {value, run-start VA}.
  std::pair<llvm::Constant *, uint64_t>
  materializeReadOnlyDataRun(const Segment *Seg);

  /// Recreate a WRITABLE data segment (.data / .bss) at \p SegVA as one
  /// cohesive mutable internal global, zero-filling holes and any zero-init
  /// (.bss) bytes. Cached per segment so every access into the segment — a
  /// direct constant load/store and a runtime-indexed load/store — resolves to
  /// the SAME global (the writable dual of embedRodataRun).  Returns {global,
  /// segment-start VA} or {nullptr, 0} when SegVA is not an embeddable writable
  /// segment.
  std::pair<llvm::GlobalVariable *, uint64_t> embedWritableRun(uint64_t SegVA);

  /// True when \p S is a genuine raw mutable-data segment (.data / .bss) the
  /// writable-data redirect owns.  Excludes RELRO (`.data.rel.ro`: writable in
  /// section flags but a relocated, read-only-after-reloc pointer table) and
  /// any segment carrying relocated pointer slots — those belong to the
  /// code/data- pointer-table machinery, not the raw-byte writable global path.
  bool isMutableDataSeg(const Segment *S) const;

  /// True when segment \p S carries any relocated code- or data-pointer slot
  /// (a `.data.rel.ro` pointer table or a string-pointer table).  Such a
  /// segment must be mirrored through buildCodePtrSegmentGlobal so every
  /// pointer entry is relocated to its recompiled target rather than emitted as
  /// a stale VA.
  bool segHasPtrRelocSlots(const Segment *S) const;
  bool isInCodePointerTableAddress(uint64_t VA) const;

  /// True when the loader recorded a relocated code- or data-pointer slot in
  /// segment \p S, import storage aside.  In code such a slot lies only inside
  /// a data object the image places among it (GNU ld's `__CTOR_LIST__` in
  /// `.text`), and only such a code segment mirrors as a pointer table.
  bool segHasLoaderPtrRelocSlots(const Segment *S) const;

  /// Preserved registration callees observe the original image. Any
  /// intersecting data run must keep that storage identity across all module
  /// functions.
  bool preservesRegistrationImageStorage(uint64_t Begin, uint64_t End) const;

  struct PointerRunStorageContract {
    bool OriginalStorage = false;
    bool OriginalCodeTargets = false;
  };
  PointerRunStorageContract pointerRunStorageContract(uint64_t Begin,
                                                      uint64_t End) const;
  bool pointerRunHasOriginalStorage(uint64_t RunStart) const;

  /// True when segment \p S is read-only after relocation — a true read-only
  /// segment (.rodata) or a `.data.rel.ro` (writable in section flags but a
  /// relocated, read-only-after-reloc pointer table).  A genuinely mutable
  /// `.data`/`.bss` is excluded.  These are the segments a code-pointer mirror
  /// run may span (see buildCodePtrSegmentGlobal / readOnlyAfterRelocRun).
  bool isReadOnlyAfterReloc(const Segment *S) const;

  /// True when \p VA has object-level data provenance rather than merely
  /// falling inside a coarse readable load segment.  Exact section metadata
  /// wins when present; this keeps low immediates inside ELF/Mach-O headers
  /// from masquerading as data addresses while preserving segment-only images.
  bool hasObjectDataProvenance(uint64_t VA) const;

  /// Whether \p Value, a constant or a copy of one, names no object of the
  /// image. A loader that relocates an ELF, PE or Mach-O
  /// image moves every address its code names without a relocation, so there
  /// a constant with no address provenance (a relocation or a PC-relative
  /// form gives one) is a number, though a PIE linked at zero maps its
  /// headers' read-only segment over small ones such as a field's offset or
  /// an allocation's size.
  bool constantNamesNoImageObject(const MedVar &Value) const;
  /// Whether constantNamesNoImageObject decides for this image: its loader
  /// relocates it, so only an occurrence with address provenance names one
  /// of its objects.
  bool imageNamesObjectsOnlyByProvenance() const;

  /// True when \p VA names a file-backed data byte with immutable runtime
  /// semantics and a concrete global-data materialization route.  This unifies
  /// ordinary rodata (including data sections inside an executable Mach-O
  /// segment) with read-only-after-relocation pointer tables such as
  /// `__DATA_CONST` / `.data.rel.ro`; resolver provenance and emission must use
  /// the same predicate or one resolver can reject an address the next one is
  /// responsible for materializing.
  bool isMaterializableReadOnlyDataAddress(uint64_t VA) const;
  /// Owner-aware form for relocation occurrences. The inclusive owner range
  /// admits one-past pointers without reclassifying them as the next section;
  /// a known owner never falls back to the numeric VA's section.
  bool isMaterializableReadOnlyDataAddress(uint64_t VA, uint64_t OwnerVA) const;

  /// Compute the contiguous run of read-only-after-relocation segments (.rodata
  /// + adjacent .data.rel.ro, separated only by a small alignment gap) that
  /// contains \p Seg, returning [RunStart, RunEnd).  When \p Seg is not read-
  /// only-after-reloc, or the run would exceed the embed cap, the run is just
  /// \p Seg.  This is the span buildCodePtrSegmentGlobal mirrors so a clang-
  /// folded base+offset access that crosses the segment boundary stays in
  /// bounds.
  void readOnlyAfterRelocRun(const Segment *Seg, uint64_t &RunStart,
                             uint64_t &RunEnd) const;

  /// True when \p VA falls inside a contiguous read-only-after-relocation run
  /// that carries relocated pointer slots — i.e. the run
  /// buildCodePtrSegmentGlobal mirrors.  Addresses in such a run are
  /// re-symbolized at their access through the mirror, so getVar must keep them
  /// as the raw original VA (exactly as a
  /// `.data.rel.ro` reloc target, never recorded in RelocDataAddrs, already is)
  /// rather than redirect a `.rodata` tail to a separate per-segment global — a
  /// split that breaks an i386 PIC stack table of node pointers accessed as
  /// `mirror + (node - runStart)`.
  bool addrInCodePtrMirrorRun(uint64_t VA) const;

  /// The complete pointer mirror owning this data address, if any. Mutable
  /// runs require every byte of the segment in the same canonical global;
  /// neither a per-object embedding nor an incomplete image qualifies.
  std::optional<uint64_t> completePointerMirrorRun(uint64_t VA) const;

  /// If \p AddrVar provably indexes a single writable data segment, return that
  /// segment's start VA; std::nullopt otherwise (no writable base, or the
  /// address mixes two distinct data segments).  VA zero is a valid section
  /// base in relocatable objects. Only constants in base position (an
  /// ADD/SUB/OR addend or the whole address) are considered; index sub-trees
  /// (MULT / AND / shift) are not descended, so a scale or mask that merely
  /// equals a .data VA is never mistaken for the base.
  ///
  /// When \p RequireRelocBase is set (the store/return VALUE context, as
  /// opposed to a load/store ADDRESS), a constant base must additionally be a
  /// recorded writable relocation target (Img->WritableRelocDataAddrs) to
  /// count.  On 32-bit targets a 4-byte data value is pointer-width, so an
  /// ordinary data immediate landing inside a wide low-VA run would otherwise
  /// be mistaken for a stored-pointer base; the relocation set is the ground
  /// truth for "address".
  std::optional<uint64_t>
  writableDataSegOf(const MedVar &AddrVar, bool RequireRelocBase = false) const;

  /// True when the stack slot identified by \p SlotAddr has its ADDRESS escape
  /// the current function — passed as a call argument or
  /// stored to memory — so a callee may overwrite the slot with an already-
  /// symbolized (recompiled) pointer.  A store-to-load forward of such a slot's
  /// in-function constant base would double-relocate it (the escaping output-
  /// pointer shape), so the spill base recovery skips it.
  bool stackSlotAddressEscapes(const MedVar &SlotAddr) const;

  /// True when some LOAD reads the same canonical constant frame slot that
  /// \p StoreAddr writes.  Such a fixed-offset reload is
  /// where the store-to-load forward re-symbolizes a spilled global base at the
  /// use (GEP(@run, val-segVA)), so the spill must keep the original VA.  Its
  /// absence means the slot is read only through a runtime index (a local
  /// pointer array `t[k]`, whose indexed load key never matches the constant
  /// store key) and is never re-symbolized — so a global-address store to it
  /// must itself be symbolized, else the loaded pointer is a stale absolute VA.
  bool frameSlotHasMatchingKeyLoad(const MedVar &StoreAddr) const;

  /// Collect the exact-width values that can reach a LOAD from one local,
  /// non-escaping frame slot.  A forward CFG fixed point requires every
  /// ordinary and exceptional predecessor path to encounter a full-width
  /// STORE to the exact same canonical frame slot before any possibly-aliasing
  /// frame write.  It rejects bypass/uninitialized paths, partial or
  /// overlapping writes, ambiguous frame addresses, and cycles without a
  /// proven definition.  The returned values are provenance candidates only;
  /// callers must still prove what each value represents.
  /// Runtime mode additionally admits an escaped, initialized slot. Its
  /// sources describe visible possible writes only: arbitrary callee writes
  /// remain live runtime values. Only an original-image displacement consumer
  /// may use this mode, never exact recovery, scalar bounds or call targets.
  enum class FrameReloadSourceMode { Exact, Runtime };
  bool collectFrameReloadSources(
      const MedOp &Load, std::vector<MedVar> &Sources,
      FrameReloadSourceMode Mode = FrameReloadSourceMode::Exact) const;

  bool collectFrameReloadSourcesUncached(const MedOp &Load,
                                         std::vector<MedVar> &Sources,
                                         FrameReloadSourceMode Mode) const;

  /// Prove a full-width STORE precedes this exact LOAD on every path.
  /// This proves initialization only; intervening writes still require a
  /// separate scalar-domain audit and never establish exact reload sources.
  bool frameReloadHasAllPathInitializer(const MedOp &Load) const;

  /// Prove that two frame-derived byte ranges cannot overlap for any runtime
  /// value admitted by their scalar address DAGs.  Both addresses are reduced
  /// to the entry SP/FP coordinate system; masked values and exactly guarded
  /// positive induction PHIs contribute bounded unsigned intervals.  Unknown,
  /// wrapping, unguarded, or differently rooted expressions fail closed.
  bool frameAccessesProvenDisjoint(const MedVar &A, uint16_t ASize,
                                   const MedVar &B, uint16_t BSize) const;

  /// Best-effort fold of \p V to the absolute integer/address it computes,
  /// following the address arithmetic the lifter emits for an i386 PIC global
  /// reference — a base register that itself resolves to 0 (the get_pc_thunk
  /// GOT base, modelled as `0xC + 0xFFFFFFF4` in the relocatable view) plus a
  /// GOTOFF constant — through COPY / INT_ZEXT / INT_SEXT / SUBBYTES@0 /
  /// INT_ADD / INT_SUB with width-aware masking so a 32-bit add wraps like the
  /// hardware. Returns nullopt when any leaf is not a foldable constant chain.
  /// Used to see through the SUBBYTES(ZEXT(...)) widening that wraps a spilled
  /// pointer value (traceSSAConst only follows COPY and so cannot).
  /// Depth-bounded.
  std::optional<uint64_t> traceValueVA(const MedVar &V, int Depth = 0) const;

  /// True when a value reloaded from the stack slot \p StoreAddr writes is used
  /// LOCALLY — consumed by any non-forwarding op (a memory LOAD/STORE address,
  /// or an arithmetic/compare operand) rather than merely being forwarded
  /// (COPY/widen) to the return register.  A read-only pointer used locally
  /// (dereferenced `*p`, walked `p++`, or differenced `p - base`) must keep its
  /// original VA so the deref / pointer-difference resolvers resolve it exactly
  /// once; only a slot whose reload PURELY escapes (e.g. a switch returning
  /// const string pointers) may have its read-only pointer symbolized at the
  /// store.
  bool frameSlotReloadUsedLocally(const MedVar &StoreAddr) const;
  struct FrameReturnCopy {
    const MedOp *Store = nullptr;
    const MedOp *Reload = nullptr;
  };
  FrameReturnCopy findFrameReturnCopy() const;

  /// The read-only image address whose rebuilt counterpart a store of
  /// \p Stored to \p StoreAddr writes in its place, or nothing where the store
  /// writes what getVar gives. Whoever follows a frame reload to its stores
  /// has the rebuilt address in that case and must not move it again.
  std::optional<uint64_t> rebuiltStoredAddress(const MedVar &StoreAddr,
                                               const MedVar &Stored) const;

  /// Drop the stack-slot address-predicate memo caches when \ref CurMedFunc
  /// changes, so each function starts with empty caches.
  void ensureAddrPredCache() const;

  /// Redirect a load/store address that lands in a writable data segment into
  /// the cohesive global from embedWritableRun, as GEP(@run, rawAddr -
  /// runStart) — getVar reproduces the original absolute address (a low
  /// writable base is not redirected), so any `or disjoint` low-bit assumption
  /// stays valid.
  /// \p IsValueOperand marks the call as resolving a stored/returned VALUE
  /// rather than a load/store ADDRESS; it requires a relocation-confirmed base
  /// (see writableDataSegOf) so a 32-bit data value is not mis-symbolized as a
  /// pointer.
  llvm::Value *tryResolveWritableData(const MedVar &AddrVar, uint16_t SizeHint,
                                      llvm::IRBuilder<> &Builder,
                                      bool IsValueOperand = false);

  /// True when \p AddrVar is (through COPY/ZEXT/SEXT) a reload of a
  /// non-escaping stack slot whose matching STORE value is itself a
  /// writable-global pointer the emitter already symbolizes — an induction
  /// pointer `q = &G[i]` spilled and reloaded at -O0.  getVar of such a reload
  /// is ALREADY the relocatable
  /// `@G + i` pointer, so tryResolveWritableData must use it directly instead
  /// of re-basing it against @G (which would reference the global twice, the
  /// #507 bug-A double-base shape applied to writable data).
  bool reloadsSymbolizedWritablePtr(const MedVar &AddrVar) const;

  /// i386-only: true when \p AddrVar is a walked stack-spilled pointer being
  /// dereferenced (`phi(slot_load, q+stride)`), needing GEP(@G,off) not
  /// inttoptr.
  bool i386WalkedPointerDeref(const MedVar &AddrVar) const;

  /// i386-only: true when the current function has at least one LOAD whose
  /// address is a walked stack-spilled pointer (`q++` search family).
  bool funcUsesI386WalkedPointerDeref() const;

  /// i386-only: true for the -O2 init-loop unroll store address
  /// (`ADD(RAX_peel_phi, {-12|-8|-4|0})` / bare `RAX_peel_phi`) where the PHI
  /// is the segment-offset induction base, not a walked stack-spilled `q`.
  bool i386PeeledInitStoreAddr(const MedVar &AddrVar, uint64_t SegVA) const;

  /// i386-only: `ADD(off, base_const)` where \p base_const lands inside the
  /// writable segment at \p SegVA.  Returns the runtime offset operand in
  /// \p OffVar and the matched base constant VA in \p BaseConstVA, so the
  /// caller can GEP `@G` by `off + (BaseConstVA - runStart)` — the in-segment
  /// field displacement (`&st.hist[i]` = `&st + 8 + i`) must NOT be dropped
  /// just because the base const is an interior address rather than the segment
  /// start.
  bool i386WritableSegBasePlusOff(const MedVar &AddrVar, uint64_t SegVA,
                                  MedVar &OffVar, uint64_t &BaseConstVA) const;

  /// True when \p AddrVar's MedIR expression carries a constant in the segment
  /// at \p SegVA that getVar already symbolizes to that segment's relocated
  /// global.  The global reference is hidden behind the virtual-register
  /// alloca/load in the emitted value, so this must be checked on the MedIR.
  /// Writable-data and code-pointer-segment resolvers use the result directly
  /// rather than re-basing it, which would apply the relocated base twice.
  bool addrHasSymbolizedSegConst(const MedVar &AddrVar, uint64_t SegVA) const;

  /// What getVar gives for an address: the original one, that of the rebuilt
  /// data, or one of the two by the path taken.
  enum class PointerAddressModel { Raw, Symbolized, Mixed };

  /// The model of \p AddrVar, an address in the segment at \p SegVA, from its
  /// MedIR expression: phis are lowered through edge copies and allocas, so
  /// the emitted value is only a load.
  PointerAddressModel pointerAddressModel(const MedVar &AddrVar,
                                          uint64_t SegVA) const;

  /// getVar's value of \p AddrVar as a pointer into \p Run, the rebuilt data
  /// from \p RunStart on, where it is or can be a rebuilt address already;
  /// where it can be both, the program tells them apart. Null where it is the
  /// original address, which the caller moves into \p Run.
  llvm::Value *trySymbolizedPointer(const MedVar &AddrVar, uint64_t SegVA,
                                    llvm::Constant *Run, uint64_t RunStart,
                                    llvm::IRBuilder<> &Builder);

  std::optional<uint64_t> traceSSAConst(const MedVar &V) const;

  /// i386 PIC reads data at a displacement from the GOT address a get-PC
  /// sequence computes: `(GOT + index) + disp`, `(GOT + disp) + index` or
  /// `GOT + disp`.  The GOT is a displacement base, never the data, so the
  /// data's base is GOT + disp.  Only a linked image whose GOT is known, and
  /// a GOT term that folds to it, match.
  struct I386GotRelativeAccess {
    uint64_t Base = 0;
    std::optional<MedVar> Index;
  };
  std::optional<I386GotRelativeAccess>
  matchI386GotRelative(const MedVar &Address) const;
  /// A read of read-only data at a displacement from the GOT: the data's
  /// global, indexed when the address adds one; null for anything else.
  llvm::Value *tryResolveI386GotRelativeReadOnlyPtr(const MedVar &AddrVar,
                                                    uint16_t SizeHint,
                                                    llvm::IRBuilder<> &Builder);

  /// Conservatively fold a side-effect-free integer SSA expression used as a
  /// control condition. Width changes, subpieces, arithmetic/bitwise ops,
  /// comparisons, boolean ops, and a SELECT with a proven condition are
  /// supported; PHIs, memory, calls, and any unrecognised operation stay
  /// unknown. This is control-feasibility evidence, never a value rewrite.
  using ControlValueBindings = std::vector<std::pair<MedVar, uint64_t>>;
  std::optional<uint64_t>
  traceControlConst(const MedVar &V,
                    const ControlValueBindings *Bindings = nullptr) const;
  /// Exact scalar equalities local to one ordinary conditional successor.
  ControlValueBindings frameEdgeEqualityFacts(
      const MedBlock &Block, int Successor,
      const std::map<int, const MedBlock *> &BlocksById) const;

  /// Conservative upper bound on whether getVar may replace a constant with a
  /// rebuilt pointer. This predicate is intentionally independent of PHI/CFG
  /// provenance so feasible-edge construction cannot recursively depend on
  /// the graph it is still building. False positives merely retain both CFG
  /// edges; false negatives would make control pruning unsound.
  bool controlConstantMayRelocate(const MedVar &V) const;

  enum class FeasibleEdgeCacheState { Empty, Building, Ready };

  /// Build the ordinary/exceptional CFG edges reachable from the function
  /// entry while pruning only COND_BR edges whose condition folds through
  /// traceControlConst. Unknown conditions retain both edges. The result is
  /// assembled privately and published only after the complete walk.
  void ensureFeasibleEdgeCache() const;

  /// Refine a conservative graph with a joint finite-scalar/executable-edge
  /// fixed point. Unknown entries and unsupported recurrences keep their edges.
  void refineFiniteControlEdges(const std::map<int, const MedBlock *> &Blocks,
                                const std::vector<int> &Roots,
                                std::set<std::pair<int, int>> &Edges,
                                std::set<int> &LiveBlocks) const;

  /// Drop every semantic memo whose result can transitively depend on PHI-edge
  /// feasibility. Both cache contents and per-function owners are reset.
  void invalidateFeasibleEdgeDependentCaches() const;

  /// Index PHI ownership and structural CFG edges for exact incoming-edge
  /// classification without rescanning every block for every proof query.
  void ensurePhiEdgeIndex() const;

  enum class PhiEdgeFeasibility { Infeasible, ProvenFeasible, Unknown };

  /// Classify a PHI incoming edge without converting malformed/missing CFG
  /// structure into positive reachability evidence. Provenance consumers treat
  /// Unknown as reachable uncertainty; recurrence proofs require
  /// ProvenFeasible.
  PhiEdgeFeasibility classifyPhiIncomingEdge(const PhiNode &Phi,
                                             int PredId) const;

  /// True unless the conservative feasible-edge graph proves this incoming
  /// edge dead. Malformed input remains reachable uncertainty so all-arms
  /// pointer proofs fail closed.
  bool phiIncomingEdgeFeasible(const PhiNode &Phi, int PredId) const;

  struct DataBaseIdentity {
    uint64_t VA = 0;
    uint16_t Width = 0;
    bool Symbolized = false;
    uint64_t OwnerVA = InvalidVA;

    bool operator==(const DataBaseIdentity &) const = default;
  };

  /// Recover the identity of a full-width immutable object-data base carried
  /// only through pointer-preserving forwarders. Direct PHI constants bypass
  /// getVar and therefore retain the raw address model; operation inputs use
  /// getVar's shared raw-versus-symbolized policy and exact object ownership.
  /// An authenticated immutable pointer slot can also establish an identity.
  /// PHIs, other loads, arithmetic, truncation, and numeric coincidences
  /// cannot.
  std::optional<DataBaseIdentity>
  pureReadOnlyBaseIdentity(const MedVar &V,
                           bool DirectPhiConstantBypassesGetVar) const;

  /// True when this particular proven-feasible PHI input carries an exact
  /// recurrence to the root output, through an overlapping wide/narrow
  /// register-alias sibling PHI, or through a feasible reset arm that purely
  /// re-materializes the one immutable base established by every outer-PHI
  /// initializer.
  bool phiIncomingIsRecurrent(const PhiNode &Phi, int PredId,
                              const MedVar &Arg) const;

  bool phiIncomingIsRecurrentImpl(const PhiNode &Phi, const MedVar &Arg) const;

  /// True when proven-feasible PHI edges form a cycle using only complete
  /// pointer-value forwarders. This is structural evidence, not authority to
  /// ignore an edge: semantic recurrence still requires compatible external
  /// initializers through phiIncomingIsRecurrent.
  bool phiHasPureForwardingCycle(const PhiNode &Phi) const;

  /// True when an incoming value's defining DAG reaches the PHI output or a
  /// mutually recurrent sibling PHI (for example, x86 wide/narrow register
  /// aliases). Such a loop-carried PHI belongs to the induction resolver and
  /// must not be treated as an ambiguous one-shot pointer selection.
  bool phiIsSelfRecurrent(const PhiNode &Phi) const;

  /// Prove that a value remains a numeric address offset in rebuilt IR.  Every
  /// feasible PHI/selection arm and arithmetic input must be scalar; a mapped
  /// data constant, relocatable constant, LOAD, unknown CFG arm, or optional
  /// forbidden recurrence makes the proof fail closed.
  bool constantIsStableAddressOffset(const MedVar &V) const;
  /// Exact post-SSA value whose LowIR definition was proven to implement the
  /// loader's scalar model-zero address base (currently i386 ELF GOTPC).
  bool valueIsAuthenticatedModelZero(const MedVar &V) const;
  /// Prove a scaled index at its guarded SSA definition. This does not publish
  /// a scalar model for the unconstrained input or for another load occurrence.
  bool valueIsGuardedScalarOffset(const MedVar &V) const;
  /// An expression of unchanged runtime words and numeric operands. This
  /// establishes neither an index bound nor a callable slot domain. An address
  /// consumer additionally needs a complete pointer mirror and one uniform
  /// symbolized address model before using it as an unbounded offset.
  bool valueIsOpaqueRuntimeOffset(const MedVar &V,
                                  bool AllowEscapedFrame = false) const;
  /// A runtime word read with no frame or relocatable image address dependency.
  /// A consumer must separately prove its bound or complete mirror ownership.
  bool isOpaqueRuntimeWordLoad(const MedOp &Op) const;
  /// Every indirect call of this exact SSA value is reached through a complete
  /// predecessor edge that excludes zero; no result is shared with other uses.
  bool valueHasNonNullIndirectCallGuards(const MedVar &V) const;
  bool valueIsStableAddressOffset(const MedVar &V,
                                  const MedVar *Forbidden = nullptr) const;

  /// One bounded attempt of the stable-offset proof with \p ProofNodeBudget
  /// graph expansions. \p Exhausted reports that the attempt ran out of
  /// expansions and the closed-graph proof could not decide the value either;
  /// only a \p FinalAttempt records a failure snapshot for such a result.
  bool valueIsStableAddressOffsetImpl(const MedVar &V, const MedVar *Forbidden,
                                      int ProofNodeBudget, bool FinalAttempt,
                                      bool &Exhausted) const;

  /// Return the sole input of an operation only when the emitted operation is
  /// guaranteed to preserve that input's complete unsigned pointer value.
  /// This deliberately rejects values truncated below the target pointer width,
  /// non-zero SUBBYTES, and sign extensions whose sign bit cannot be proved
  /// clear. A wider MedIR temporary narrowed back to the machine pointer width
  /// still preserves the complete target pointer payload.
  std::optional<MedVar> pointerPreservingInput(const MedOp &Op) const;

  /// Definition of the address arithmetic behind a memory address.  i386
  /// addresses memory through a pointer-width sum zero-extended into an i64
  /// temporary; that widening is skipped so callers see the sum itself.
  const MedOp *memoryAddressSumDef(const MedVar &Address) const;

  /// True when SELECT's emitted coercion and output store preserve each value
  /// arm at one complete width. A truncating/mixed-width SELECT cannot
  /// transport pointer provenance even though its control semantics are valid.
  bool selectPreservesPointerValues(const MedOp &Op) const;

  /// Recognize the exact complementary-mask OR used to lower a branchless
  /// pointer SELECT: OR(AND(value0, mask), AND(value1, NOT(mask))).  The mask
  /// must cover the complete value/AND/OR width and derive from a proven
  /// boolean; returns the condition and the true/false value arms.
  bool isMaskedSelectOr(const MedOp &Or, MedVar &Cond, MedVar &ArmT,
                        MedVar &ArmF) const;

  /// Record one sticky module-level refusal for an ambiguous data-pointer PHI.
  void failAmbiguousDataPointerPhi(const PhiNode &Phi) const;

  /// Fold an indexed-table base to a constant, additionally resolving
  /// `INT_ADD` of two constants and a `LOAD` from a read-only segment (an ARM
  /// literal-pool `ldr rN,[pc,#imm]` feeding `add rN,pc` to a `.rodata` table).
  /// When \p SawLoad is non-null it is set if a literal-pool LOAD was folded.
  /// \p OriginSize receives the width of a forwarded constant leaf, and
  /// \p SawArithmetic records any ADD fold so callers cannot mistake
  /// COPY(ADD(...)) for a pure materialization.
  std::optional<uint64_t>
  traceTableBaseConst(const MedVar &V, int Depth = 0, bool *SawLoad = nullptr,
                      uint16_t *OriginSize = nullptr,
                      bool *SawArithmetic = nullptr) const;

  struct DataAddressIdentity {
    uint64_t VA = 0;
    uint64_t OwnerVA = InvalidVA;

    bool operator<(const DataAddressIdentity &Other) const {
      return std::tie(VA, OwnerVA) < std::tie(Other.VA, Other.OwnerVA);
    }
  };

  /// Occurrence-level relocation roles reachable through one LOAD. Discovery
  /// of a pointer-table run is deliberately separate from this result: a run
  /// may interleave code, data, import, and scalar fields, while the LOAD
  /// address reaches only one record lane. Callable consumers keep
  /// RequirePointerWidth=true; a memory-representation owner may pass false to
  /// decide whether a narrow field actually touches relocation-owned slots.
  struct PointerTableLoadRoleSummary {
    const MedOp *Load = nullptr;
    std::set<uint64_t> Slots;
    uint64_t ValueAdjustment = 0;
    bool Recognized = false;
    bool Complete = false;
    bool SawCode = false;
    bool SawData = false;
    /// Import storage, or a word the loader starts at an external function.
    bool SawImport = false;
    bool SawRuntimeCallable = false;
    bool SawUnknown = false;
    bool SawConflict = false;
    /// The LOAD sits in a loop that walks [begin, end) of a table and the
    /// table is empty: it never runs.
    bool NeverLoaded = false;
    /// An unbounded runtime index can share a residue with unrelated fields
    /// in storage. An index bound or a loop counter requires the selected
    /// slots themselves to support the call.
    bool MayUseStorageBounds = false;

    bool isCallableOnly() const {
      return Complete && (SawCode || SawImport || SawRuntimeCallable) &&
             !SawData && !SawUnknown && !SawConflict;
    }
    bool isDataOnly() const {
      return Complete && SawData && !SawCode && !SawImport &&
             !SawRuntimeCallable && !SawUnknown && !SawConflict;
    }
  };

  /// Prove which relocation-slot roles a LOAD address can reach. Callable
  /// consumers require the default pointer width; memory-representation
  /// arbitration may inspect a narrower LOAD. Handles exact slots and bounded
  /// affine PHI recurrences. An unsupported or ambiguous address inside a
  /// known pointer-table run is returned as Recognized but incomplete so
  /// consumers fail closed instead of borrowing a neighbouring slot's role.
  PointerTableLoadRoleSummary
  classifyPointerTableLoadRoles(const MedVar &V,
                                bool RequirePointerWidth = true) const;

  /// Recover the possible data identities of a pointer-width LOAD from a
  /// loader-proven absolute data-pointer relocation table, including a
  /// width-preserving ADD/SUB by a proven numeric constant. Such a value is
  /// emitted from the relocation mirror and therefore remains an already
  /// symbolized pointer, not the raw table-slot bytes. Preserve each target's
  /// relocation-symbol owner: a one-past target may numerically equal the next
  /// section's start, and VA zero is distinct from an unproven null.
  bool recoverAbsoluteDataPointerLoadIdentities(
      const MedVar &V, std::set<DataAddressIdentity> &Targets) const;
  /// Value-only compatibility wrapper for callers that use this proof solely
  /// as a boolean/model guard and never rematerialize a recovered target.
  bool recoverAbsoluteDataPointerLoadTargets(const MedVar &V,
                                             std::set<uint64_t> &Targets) const;

  /// Resolve one read-only data base without discarding occurrence-local
  /// relocation ownership. Known owners never fall back to numeric lookup.
  llvm::Constant *tryResolveReadOnlyDataOccurrence(const MedVar &Occurrence,
                                                   uint64_t Address,
                                                   uint16_t SizeHint = 0);

  /// Recover `table_base + sext(load32(table_base + index))` when the loaded
  /// slots are loader-proven PC-relative data-pointer relocations.  Returns the
  /// possible target VAs and whether the table base is materialized by getVar
  /// as a relocatable global (otherwise the resulting pointer retains a raw
  /// VA).
  bool recoverRelativeDataPointerTargets(const MedVar &V,
                                         std::set<uint64_t> &Targets,
                                         bool &Symbolized) const;

  /// Resolve an ARM literal-pool value-table access `load[ (ldr[pc] + pc) +
  /// index*scale ]` into a GEP on the embedded read-only `.rodata` global.
  llvm::Value *tryResolveLiteralPoolTable(const MedVar &AddrVar,
                                          uint16_t SizeHint,
                                          llvm::IRBuilder<> &Builder);

  /// Resolve a `(cond ? A : B)[i]` literal-pool table access whose base is a
  /// SELECT of two distinct rodata globals — `INT_ADD(SELECT(baseA, baseB),
  /// idx)` — into `select(cond, &A[idx], &B[idx])` over the rebuilt globals.
  llvm::Value *tryResolveSelectBaseLitTable(const MedVar &AddrVar,
                                            uint16_t SizeHint,
                                            llvm::IRBuilder<> &Builder);

  /// Resolve a read-only table address whose complete pointer value is merged
  /// by a PHI, SELECT/masked SELECT, or an all-path-proven frame spill/reload.
  /// Every candidate table must live in one read-only segment (merged into one
  /// embedded global), so the access is anchored uniformly as
  /// `@run + (getVar(addr) - run_start)`.  This also covers a direct selection
  /// between adjacent table elements and a stack slot acting as an implicit
  /// PHI; unsafe scalar arms, incomplete reaching stores, and cross-run bases
  /// still fail closed.
  llvm::Value *tryResolveSelectMergeTable(const MedVar &AddrVar,
                                          uint16_t SizeHint, bool FailClosed,
                                          llvm::IRBuilder<> &Builder,
                                          bool *SawAmbiguous = nullptr);

  /// Resolve a *direct* (no runtime index) literal-pool data pointer — the ARM
  /// `ldr rN,[pc]; add rN,pc; ldr/vld [rN]` address-of a read-only constant
  /// (e.g. a `.rodata.cst16` aggregate initializer) — to the embedded global at
  /// that VA.  The address folds to a pure constant through a literal-pool
  /// LOAD, which the table/induction resolvers (they require a runtime index /
  /// PHI) and the bare-constant path (the VA is computed, never a constant
  /// operand) both miss, leaving the load to read a stale absolute VA.
  llvm::Value *tryResolveLiteralPoolBase(const MedVar &AddrVar,
                                         uint16_t SizeHint,
                                         llvm::IRBuilder<> &Builder);

  /// Resolve a rodata-walking induction pointer `p = PHI(base, p + stride)`
  /// whose entry \c base folds (through a literal-pool / rip-relative load) to
  /// a constant read-only address, into a GEP on the embedded `.rodata` global.
  /// Higher register pressure makes clang reach a hoisted constant array
  /// through such a pointer instead of `base + index`, which the table
  /// resolvers above (they require an INT_ADD/INT_SUB address) cannot redirect.
  llvm::Value *tryResolveInductionGlobalPtr(const MedVar &AddrVar,
                                            uint16_t SizeHint, bool FailClosed,
                                            llvm::IRBuilder<> &Builder);

  /// Resolve a computed immutable-data address through the shared resolver
  /// arbitration order.  The generic all-arms proof audits every reachable
  /// source first, explicitly deferring a pure recurrent PHI to the induction
  /// resolver; an ambiguous merge stops before any narrower indexed/literal
  /// recognizer can claim it.  This single entry point keeps LOAD and pointer-
  /// argument lowering from drifting into different ownership/fail-closed
  /// behavior.
  llvm::Value *tryResolveReadOnlyDataPtr(const MedVar &AddrVar,
                                         uint16_t SizeHint, bool FailClosed,
                                         llvm::IRBuilder<> &Builder);

  /// Resolve a load whose address indexes a `.data.rel.ro` function-pointer
  /// table (the callback-table / vtable / threaded-dispatch code-pointer array)
  /// into a GEP on a synthesized `[N x iptr]` global of `ptrtoint @func`
  /// references.  Without this the table keeps the original absolute function
  /// VAs, which point nowhere once the recompiled object is relinked, so the
  /// indirect call through it faults.  Null when \p AddrVar is not such a
  /// table.
  llvm::Value *tryResolveCodePtrTablePtr(const MedVar &AddrVar,
                                         llvm::IRBuilder<> &Builder,
                                         bool AllowImplicitZeroBase = false,
                                         const MedVar *LoadedValue = nullptr);

  /// Return the recovered jump table that exactly authenticates this LOAD and
  /// fully consumes its post-SSA value flow at the recovered INDIR_BR.  The
  /// proof binds Addr+OriginSeq+width, target storage, and every observable
  /// use; callers may therefore omit the raw target LOAD when its relocation
  /// slots were intentionally suppressed from the independent pointer mirror.
  /// A compact index LOAD qualifies only through the exact authenticated
  /// target LOAD, with no other observable consumer of either value.
  const JumpTable *recoveredJumpTableForLoad(const MedOp &Load) const;

  /// Return the recovered table that authenticates this exact LOAD address and
  /// storage role, without requiring the loaded value to be terminal-exclusive.
  /// This is sufficient to address the preserved relocation mirror; it is not
  /// permission to replace the LOAD with zero or suppress its slots.
  const JumpTable *authenticatedJumpTableForLoad(const MedOp &Load) const;
  const JumpTable *jumpTableForLoad(const MedOp &Load,
                                    bool RequireTerminalExclusive,
                                    uint64_t *SharedEvidence = nullptr) const;

  /// Collect, for \p Func, the operations that only form the address of a
  /// table LOAD recoveredJumpTableForLoad omits: the address's forwarding
  /// copies and extensions, back to the addition of the table's base.  Each
  /// one's value is used nowhere else, so emitOp skips it, and the base is
  /// never materialized: a table placed among the code of a segment too large
  /// to mirror has no global, and the switch dispatches on its selector.
  void collectSuppressedTableAddressOps(const MedFunc &Func);
  /// (block id, op index) of each operation collectSuppressedTableAddressOps
  /// found in the function being emitted.
  std::set<std::pair<int, int>> SuppressedTableAddressOps;

  /// Resolve a load/store whose address folds to a constant inside a segment
  /// holding relocated pointer slots — a *writable* function-pointer global
  /// (`static int (*fp)(int)=f; fp=cond?f:g;`) in plain .data, whose i386 PIC
  /// address `GOT_base + slot@GOTOFF` getVar folds to the slot VA but the
  /// lighter traceSSAConst does not (so the LOAD/STORE constant-address path
  /// misses it) and tryResolveWritableData rejects (a pointer-slot segment is
  /// not raw mutable data).  Mirrors the segment via buildCodePtrSegmentGlobal
  /// (writable, each slot relocated) and GEPs in by byte offset.  Null when the
  /// address does not fold into such a segment.
  llvm::Value *tryResolveCodePtrSegPtr(const MedVar &AddrVar,
                                       llvm::IRBuilder<> &Builder);

  /// When the table base is not a single liftable constant — a `cond ? A[i] :
  /// B[j]` pointer select lowers to a SELECT (or a branchless AND/OR mask) of
  /// two base constants, which collectIndexedGlobalBase cannot isolate — return
  /// the base VA of the SINGLE non-executable pointer-table segment that EVERY
  /// base-like constant reachable in \p AddrVar resolves into, so the whole
  /// address provably indexes that segment and can be redirected by its own
  /// value. Returns std::nullopt when the address has no such base, spans more
  /// than one such segment, or carries an incomplete constant-leaf model. By
  /// default an
  /// already-symbolized base is also excluded, preserving the conservative
  /// contract for callers that can only rebase a raw original VA. A caller may
  /// set \p IncludeSymbolizedEvidence only when it subsequently proves the
  /// complete address role and raw-versus-symbolized model before choosing
  /// direct use or rebasing. Walks the address arithmetic
  /// (ADD/SUB/AND/OR/XOR/shift/mul/SELECT/PHI + width casts) and stops at a
  /// LOAD (a loaded value is not a base materialization, except for a proven
  /// frame spill/reload whose source is followed explicitly).  An engaged
  /// result may legitimately contain zero: relocatable objects can place the
  /// first pointer-table run at VA 0, so absence must not share its value.
  std::optional<uint64_t>
  ptrTableUniqueSegment(const MedVar &AddrVar,
                        bool IncludeSymbolizedEvidence = false) const;

  /// True when constant value \p Val is used in the current function as a
  /// genuine integer that merely coincides with a rodata relocation-target VA —
  /// specifically a loop counter: a PHI incoming constant whose PHI output is
  /// never a memory-address operand (only decremented/compared).  Such a value
  /// (e.g. an i386 trip count 160 == `.rodata` chunk VA 0xA0) must not be
  /// redirected to a global by getVar.  A genuine rodata pointer materialized
  /// into a PHI (an induction base) has its PHI output used as an address, so
  /// it is NOT flagged and stays redirected.
  bool constValueUsedAsInteger(uint64_t Val) const;

  /// True when \p Val is exactly one byte past the end of an embeddable
  /// read-only rodata segment (`&tab[N]`, a loop bound), and no other mapped
  /// segment begins there.  Such a one-past-the-end pointer must be symbolized
  /// to the recompiled run's end like the table's interior pointers, or a
  /// `p < &tab[N]` comparison mixes a recompiled pointer with a stale original
  /// VA bound and fires at the wrong element.
  bool constIsRodataEndPointer(uint64_t Val) const;

  /// True when constant \p Val is the one-past-the-end address of a WRITABLE
  /// mutable (.data/.bss) segment whose body is already on the
  /// recompiled-pointer model (some taken-address in it is symbolized —
  /// hasSymbolizedWritableSibling) AND \p Val is used as a pointer (a walk
  /// bound `for (p = G; p < G + N; p++)`). The writable counterpart of
  /// constIsRodataEndPointer: a walked pointer's init and reset are symbolized
  /// to `@run`, so the loop bound `&G[N]` must be symbolized to the run's
  /// one-past-end GEP too, or the `p < &G[N]` comparison mixes a recompiled
  /// pointer with a stale original-VA bound and fires at the wrong element (the
  /// ptrcmp family).  Gated on the segment already being symbolized so a
  /// raw-rebased walk (whose base stays an original VA) keeps its bound raw —
  /// both models stay internally consistent.
  bool constIsWritableRunEndPointer(uint64_t Val) const;

  // LLVM's DenseMapInfo for signed 64-bit integers can drop the high
  // 32 bits. Keep the packed value unsigned so same-version temporaries
  // with different IDs do not all start probing the same bucket. The
  // kind remains separate and cannot equal either int sentinel.
  using SSAValueKey = std::pair<uint64_t, int>;
  static SSAValueKey ssaValueKey(const MedVar &V) {
    const uint64_t Id = static_cast<uint32_t>(V.Id);
    return {(Id << 32) | static_cast<uint32_t>(V.SSAVer),
            static_cast<int>(V.Kind)};
  }

  /// Lazily (re)build the per-function (Kind,Id,SSAVer)->defining-op and ->phi
  /// indexes when \ref CurMedFunc changes.  Lets the const-classification
  /// backward walks resolve a variable's definition in O(1) instead of scanning
  /// every op in the function (the scan made constUsedAsPointer O(ops^3) on a
  /// large NEON function, the armv48_biggather lift hot path).
  void ensureDefPhiIndex() const;

  /// O(1) definition / phi lookup for \p V (the first defining op/phi, matching
  /// the previous linear "return first match" scans).  Returns nullptr for a
  /// constant or an undefined variable.  Backed by \ref ensureDefPhiIndex.
  const MedOp *lookupDef(const MedVar &V) const;
  const PhiNode *lookupPhi(const MedVar &V) const;
  /// The address an i386 PIC expression folds to (foldI386PicAddress).
  /// Follow proven frame reloads in the original image view and reloads
  /// of the linked ELF GOT in the whole program.
  std::optional<uint64_t>
  foldAuthenticatedI386PicAddress(const MedVar &Address) const;
  /// The block of CurMedFunc holding \p Phi, or null.
  const MedBlock *lookupPhiBlock(const PhiNode *Phi) const;
  /// CurMedFunc's blocks by id, or null when two blocks share an id. Backed
  /// by \ref ensureDefPhiIndex.
  const std::map<int, const MedBlock *> *uniqueBlocksById() const;

  /// Recursive worker for \ref varIsFrameDerived.  Walks the operand DAG of
  /// \p V once (the \p Visited set collapses shared sub-expressions and breaks
  /// SSA back-edges), resolving each value's definition through the O(1)
  /// \ref lookupDef / \ref lookupPhi index rather than rescanning every op in
  /// the function.
  bool frameDerivedRec(const MedVar &V,
                       llvm::DenseSet<SSAValueKey> &Visited) const;

  /// Recursive worker for \ref varMayBeFrameAddress.  This intentionally
  /// includes both the stack pointer and a live-in frame pointer, unlike the
  /// SP-specific varIsFrameDerived predicate used by address lowering.
  bool frameAddressRec(const MedVar &V,
                       llvm::DenseSet<SSAValueKey> &Visited) const;

  /// Per-function memoization for the two const classifiers below.  Both are
  /// pure functions of (CurMedFunc, Val), but each call is O(ops^2) and getVar
  /// invokes them once per constant operand, so the same ConstVal is recomputed
  /// many times on a large function — even after the def/phi index above the
  /// two classifiers were ~60% of emit time on the armv48_biggather lift hot
  /// path. ensureConstClassCache drops both caches when CurMedFunc changes; the
  /// public constUsedAsPointer / constValueUsedAsInteger are thin
  /// lookup-or-compute wrappers around these *Impl bodies (which hold the
  /// unchanged analysis).
  void ensureConstClassCache() const;
  /// Resolve one occurrence-sensitive address operand through the shared
  /// pointer-preserving transports, retaining a complete target pointer at
  /// every step. Numeric membership in a mapped segment is insufficient: the
  /// leaf must carry architectural address origin or exact loader provenance.
  bool resolveMaterializableDataAddress(const MedVar &V, uint64_t &Value,
                                        uint64_t *OwnerVA = nullptr) const;
  /// Whether \p VA is a table the current function reads inside its own
  /// bytes: the slot table of a value dispatch (JumpTable::SlotTableInCode)
  /// or the storage of an x86 jump table there. Data, though executable bytes
  /// hold it.
  bool isSlotTableInCode(uint64_t VA) const;
  /// Whether the pointer-width cell at \p SlotVA is filled only by the
  /// program: no relocation, import binding or loader contract names it, no
  /// import table shares its section, and the image starts it empty.
  bool isProgramFilledPointerSlot(va_t SlotVA) const;
  /// The current function's tables isSlotTableInCode can name, found once
  /// per function: most functions keep none in their code.
  mutable const MedFunc *SlotTablesInCodeFunc = nullptr;
  mutable const JumpTable *SlotTablesInCodeData = nullptr;
  mutable size_t SlotTablesInCodeSize = 0;
  mutable std::vector<const JumpTable *> SlotTablesInCode;
  void buildConstUsedAsPointerIndex() const;
  bool constValueUsedAsIntegerImpl(uint64_t Val) const;

  /// True when constant \p Val is used as a genuine pointer in the current
  /// function: it (or a value derived from it through address arithmetic) is a
  /// LOAD/STORE address, or it is compared / added / subtracted against a value
  /// that is itself a pointer (the `p != end`, `end - begin` idioms).  A
  /// constant that only flows into value computations — a SIMD lane immediate
  /// assembled into a vector register, a shift/or chain stored as data — is NOT
  /// a pointer even when it collides with a rodata segment's one-past-end VA.
  bool constUsedAsPointer(uint64_t Val) const;

  /// True when getVar symbolizes the constant \p Val (a taken address `&G` the
  /// loader proved is a relocation target in a WRITABLE .data/.bss segment) to
  /// a relocatable `ptrtoint @G` even though its pointer use is data-flow-
  /// disconnected — clang vectorizes `tab[i]=&G` into `movq %rax,%xmm` +
  /// `pshufd` so &G enters a SIMD lane, is stored as part of an i128 vector,
  /// and reloaded elsewhere; constUsedAsPointer cannot see through that
  /// store/reload but the relocation is ground truth.  Shared by getVar (to
  /// symbolize) and addrHasSymbolizedSegConst (so a store/load address whose
  /// base getVar already symbolized is not re-based a second time).  Gated on
  /// >= pointer width and !constValueUsedAsInteger so a sub-word or non-pointer
  /// integer that merely equals a reloc-target VA stays an integer.
  bool symbolizesWritableRelocPtr(uint64_t Val, uint16_t Size) const;
  /// The writable relocation predicate before checking whether its owning
  /// mutable run fits the embedding contract.
  bool writableRelocPtrHasSymbolizationIntent(uint64_t Val,
                                              uint16_t Size) const;

  /// True when some OTHER constant in the same writable segment as \p Val is a
  /// proven writable relocation target that getVar already symbolizes to a
  /// recompiled `@G` pointer (it is used as a pointer and is not flagged as an
  /// integer).  A sibling global address being symbolized means the segment's
  /// taken-address values are on the recompiled-pointer model, so a peer value
  /// the loader equally proved is a `&G` must join it for consistency —
  /// otherwise a branchless pointer blend `cond ? &A : &B` symbolizes one arm
  /// (`&B`, a clean pointer) while the degenerate-PHI integer heuristic
  /// mis-flags the other (`&A`, whose low VA clang hoisted into an invariant
  /// self-PHI), leaving a mixed addressing model.  A genuinely WALKED base (`p
  /// = &G; *(p ± k)`, pdtwo) has no symbolized sibling — its accesses stay raw
  /// VA through the embedded-run rebase — so it is never pulled onto the
  /// pointer model here. Result cached per function (SymbolizedWritableSegsFor
  /// / -Segs).
  bool hasSymbolizedWritableSibling(uint64_t Val) const;

  /// True when \p Val is one arm of a pointer SELECT (`cond ? &A : &B`) whose
  /// OTHER arm is a constant in the SAME writable segment that getVar already
  /// symbolizes to a recompiled `@G` pointer (symbolizesWritableRelocPtr).  On
  /// AArch64 (and any PC-relative-only reference) the loader records just the
  /// reloc-target arm in WritableRelocDataAddrs — a sibling base reached purely
  /// through an ADRP+ADD is `Wreloc=0`, so the reloc gate alone leaves it a raw
  /// VA while the peer arm symbolizes, a mixed model.  Being the select peer of
  /// a proven recompiled pointer in the same global is itself strong proof \p
  /// Val is that segment's taken-address, so it joins the recompiled-pointer
  /// model. Gated (by the caller) on \p Val being used as a pointer and NOT a
  /// walked base, so a colliding integer or an induction base is never pulled
  /// in.
  bool mayBeWritableSelectPeerCycleFree(uint64_t Val) const;
  bool symbolizesSelectPeer(uint64_t Val) const;

  /// True when \p Val is the common base of a pointer DIFFERENCE — an INT_SUB
  /// whose two operands both derive (through address arithmetic) from the
  /// constant \p Val (`q - p` where `q = &G + i`, `p = &G + j`).  Such a base
  /// MUST keep its original VA: a difference cancels the base only when both
  /// pointers share one addressing model, so symbolizing the base to a
  /// recompiled
  /// `@G` here (while the walked pointers thread their original VA through the
  /// embedded-run rebase) corrupts the index the difference recovers.  This is
  /// the pdtwo/pdsearch/pdwalk family — a walked base the peer-consistency
  /// symbolization must not pull onto the recompiled-pointer model.
  bool valIsPointerDiffBase(uint64_t Val) const;

  /// True when \p Val is a base materialized into a self-advancing induction
  /// PHI
  /// (`p = PHI(&G + init, p ± stride)`, with an optional wrap-around SELECT
  /// reset to &G).  Such a walked base must keep its original VA so the
  /// embedded-run rebase stays consistent across every increment; symbolizing
  /// it to a recompiled `@G` at materialization mixes models with a sibling raw
  /// arm. Distinguishes a WALKED base (keep raw) from a loop-invariant CARRIED
  /// base a compiler hoists into a DEGENERATE self-PHI but re-forms as a fresh
  /// `cond ? &A : &B` pointer each iteration (symbolize).
  bool valIsAdvancingInductionBase(uint64_t Val) const;

  /// True when \p Val is the ORIGINAL VA of a read-only C-string that an
  /// induction pointer walks: a constant reachable from a dereferenced PHI's
  /// address arithmetic, in a non-writable / non-executable rodata segment (no
  /// relocated pointer slots) whose bytes form a C-string.  Such a walk on
  /// i386/ARM32 PIC materializes its base BOTH ways for one pointer — the reset
  /// arm via the GOTOFF/literal-pool relocation (getVar symbolizes it) and the
  /// advance arm via bare `base + k` arithmetic (getVar leaves it an integer) —
  /// so the PHI mixes a recompiled VA with an original VA and every addressing
  /// model corrupts one arm.  Flagging every such base lets getVar symbolize
  /// them UNIFORMLY to the one canonical rodata run global and the induction
  /// resolver emit a plain load through that consistent recompiled pointer.
  /// x86-64/AArch64 keep the base a bare origVA constant and never reach this.
  /// Cycle-free byte/segment predicate shared by induction discovery and
  /// conservative control-flow relocation classification.
  bool isCleanRodataStringAddress(uint64_t Val) const;

  /// Result cached per function (InductionBasesFor / InductionBaseVAs).
  bool isInductionRodataStringBase(uint64_t Val) const;

  /// If \p V is a PC-relative materialization of a function's address that the
  /// optimizer left computed rather than folded to a constant (the ARM
  /// `ldr rN,[pc]; add rN,pc,rN` literal-pool idiom), resolve it to
  /// `ptrtoint @func`.  This is the non-constant dual of the function-pointer
  /// symbolization in getVar (which handles the folded-constant `lea rip` /
  /// `adrp+add` forms): a literal-pool load keeps an INT_ADD with a LOAD
  /// operand that never folds, so the constant path never sees it.  Null when
  /// \p V does not fold (through a literal-pool load) to a known function
  /// entry.
  llvm::Value *tryResolveCodeRefValue(const MedVar &V,
                                      llvm::IRBuilder<> &Builder);

  /// True when \p Opcode emits every code-identity-bearing operand through
  /// tryResolveCodeIdentityOperand.  The code-value proof uses the same policy
  /// to distinguish relocation-aware arithmetic from an unsupported operation
  /// that would otherwise freeze an original function VA.
  bool operationUsesRelocatableCodeIdentity(NdOp Opcode) const;

  /// True when any recovered jump table in the emitted module owns \p Addr as
  /// table storage.  Pointer mirrors are module globals and may cover several
  /// functions' adjacent tables, so current-function metadata alone is not a
  /// complete ownership inventory.
  bool currentJumpTableOwnsStorageAddress(va_t Addr) const;

  /// True only when a recovered dispatch exclusively consumes the concrete
  /// code-pointer relocation slot at \p Addr.  Physical table storage can
  /// contain a filler/gap slot with another reachable consumer, so pointer
  /// mirrors and relocation roots must use this stricter permission rather
  /// than ownsStorageAddress().
  bool currentJumpTableSuppressesRelocationSlot(va_t Addr) const;

  /// Return true when \p V's pointer-preserving value graph contains an
  /// occurrence that names an emitted function or an exact lifted block on a
  /// target without a readable architectural-PC GPR. The broader final-sink
  /// role also includes layout-owned code so it remains an upper bound of the
  /// precise proof. Unlike that role, the narrow arithmetic role never treats
  /// an AArch32 PC seed used for switch arithmetic as a function identity.
  bool
  codeIdentityOccurrenceMayRelocate(const MedVar &V,
                                    bool IncludeLayoutCodeOwners = false) const;

  /// Materialize a function identity used as an integer/arithmetic operand.
  /// Null means the operand has no such occurrence and its normal owner should
  /// emit it.  Mixed or conflicting graphs fail closed through
  /// tryResolveCodeAddressValue rather than leaking one original VA.
  llvm::Value *tryResolveCodeIdentityOperand(const MedVar &V,
                                             llvm::IRBuilder<> &Builder);

  /// Materialize a code-bearing address occurrence at an observable value use
  /// (return, stored value, call argument, or indirect-call target).  Generic
  /// ADR/LEA values stay numeric in getVar because arithmetic and literal data
  /// may also live in executable sections; the use site supplies the missing
  /// role here.  Pointer-preserving forwarders and feasible PHI/SELECT arms
  /// must converge to one emitted function entry.  A mixed, conflicting, or
  /// otherwise unresolved value that contains an explicit code-address origin
  /// fails closed instead of leaking an original VA.  When \p RequireCodeRole
  /// is false, values with no explicit code origin are left to the existing
  /// data/scalar owner; when true, an explicit non-code occurrence is rejected
  /// while an ordinary dynamic/unknown function pointer may still fall back.
  llvm::Value *tryResolveCodeAddressValue(const MedVar &V, bool RequireCodeRole,
                                          llvm::IRBuilder<> &Builder);

  /// Resolve an exact address occurrence at an indirect-call use site.  A
  /// role-neutral ADR/LEA value is deliberately left numeric by generic
  /// getVar because it may be a switch/literal arithmetic base; the call site
  /// provides the missing code role and may safely bind a converged function
  /// entry without reintroducing eager BlockAddress materialization.
  llvm::Value *tryResolveIndirectCallTarget(const MedVar &V,
                                            llvm::IRBuilder<> &Builder);

  /// Resolve an address that is authenticated as a callable function entry.
  /// The mixed FuncNames map also contains data bind/IAT slots, so a matching
  /// declaration alone is not ownership proof. Lifted MedFunc entries and
  /// loader-proven executable import veneers are the only accepted owners.
  llvm::Function *resolveLiftedFunctionEntry(va_t Address) const;

  /// Stable, module-order-independent ownership predicate paired with
  /// resolveLiftedFunctionEntry. Unlike the materializer, this does not require
  /// an import declaration to have been created by an earlier CALL.
  bool hasAuthenticatedFunctionEntryVA(va_t Address) const;

  /// Resolve an original executable VA in an address-value context.  Callable
  /// entries become llvm::Function constants; relocation-proven labels inside
  /// an emitted function become llvm::BlockAddress constants.
  llvm::Constant *resolveLiftedCodeAddress(va_t Address);
  /// The module's symbol for the import named \p ImportName, a placeholder of
  /// unknown type until a call proves one.  An import veneer the loader
  /// registered stands for its import: the veneer is absent from MedIR, and a
  /// name another symbol of the module holds is refused as ambiguous.
  llvm::GlobalValue *importedSymbolIdentity(llvm::StringRef ImportName);
  llvm::Constant *resolveLiftedFunctionInterior(va_t Address);

  /// Resolve a relocation-proven executable VA that may not have a lifted
  /// body: an image function symbol at \p Address, or the exclusive end of
  /// one (`pdata` EndAddress).  Returns a function constant or a GEP past
  /// the last byte; null if the image has no such function identity.
  llvm::Constant *resolveImageFunctionAddress(va_t Address);
  bool verifyRelocatedImageFunctionEntry(va_t Address);
  /// \p Address inside a function this module only declares, as that
  /// function's address plus the offset; null otherwise.
  llvm::Constant *resolveDeclaredFunctionInterior(va_t Address);
  /// The function entry at \p Address: a lifted function, or a declaration
  /// of the image function symbol that starts there.
  llvm::Function *resolveImageFunctionEntry(va_t Address);
  /// Last eligible symbol at each entry/end, in original symbol order. Built
  /// lazily once per emission; declarations and pointer mirrors share it.
  std::pair<const Symbol *, const Symbol *>
  imageFunctionSymbolsAt(va_t Address);

  llvm::Function *materializeImageFunctionDeclaration(va_t Entry,
                                                      llvm::StringRef Name);
  /// Bind provisional image addresses to declarations from emitted calls.
  bool finalizeImageFunctionDeclarations();

  /// Build (and cache) a constant global mirroring the entire read-only data
  /// segment that contains \p SlotVA, with every code-pointer relocation slot
  /// emitted as a relocatable `ptrtoint @func` or
  /// `ptrtoint(blockaddress(...))` field and the surrounding bytes preserved as
  /// byte arrays in a packed struct.  This handles a compact pointer table, a
  /// strided struct-of-pointers array (a vtable), and the data fields beside
  /// the pointers uniformly, since any access GEPs into it by byte offset. Sets
  /// \p OutSegVA to the segment base.  Null when \p SlotVA is not applicable;
  /// an unresolved executable target also sets FatalCodePointerResolution so
  /// no caller may fall back to stale raw bytes.
  /// \p InCodeObjectAddr opts into mirroring just one DataInCode run (the
  /// run of consecutive relocated pointer slots containing that address) when
  /// the executable segment is too large to mirror whole; without it a large
  /// executable segment still refuses, and every other caller keeps the whole-
  /// segment behaviour.
  llvm::Constant *buildCodePtrSegmentGlobal(
      uint64_t SlotVA, uint64_t &OutSegVA,
      std::optional<uint64_t> InCodeObjectAddr = std::nullopt);

  /// If \p AddrVar is defined by `INT_ADD(const_base, index)` (or the symmetric
  /// form) where const_base lands in a resolvable read-only/data segment — i.e.
  /// a compiler lookup table reached via `lea table; mov (table,index)` —
  /// return a pointer GEP'd into the table global by the variable index.  Null
  /// otherwise.  Keeps such tables in the recompiled object instead of emitting
  /// a bare `inttoptr <small absolute>` that reads unmapped memory.
  ///
  /// Only used for LOADs: a genuine lookup table is read-only.  A base that is
  /// also a STORE target in this function is a read-write array (often a stack
  /// array the frame analysis modelled with an absolute address) and is left as
  /// an absolute access so its store/load pair stays consistent.
  llvm::Value *tryResolveIndexedGlobalPtr(const MedVar &AddrVar,
                                          uint16_t SizeHint, bool FailClosed,
                                          llvm::IRBuilder<> &Builder);

  /// Resolve a read of a genuinely read-only data table indexed by an
  /// unbounded runtime scalar (`table[obj->field]`): the base is a single
  /// read-only table but the index is a loaded field with no provable bound,
  /// so the offset proof fails even though the base is sound.  Redirect the
  /// whole access through the region's run mirror at the table's own offset
  /// plus the runtime index, as the pointer-table resolver does for a pointer
  /// table.  \p AuditedBase is the one base the caller's audit reached.
  /// Returns null (never fatal) for any other shape, so a true ambiguity
  /// still fails closed in the caller.
  llvm::Value *tryResolveRuntimeIndexedReadOnlyTable(
      const MedVar &AddrVar, uint16_t SizeHint, size_t AuditedBaseCount,
      uint64_t AuditedBase, llvm::IRBuilder<> &Builder);

  /// Split \p Sum, an additive table address position-independent code forms,
  /// into the table's base and its index terms: exactly one term loads the
  /// table's address from a cell the image never changes after relocation
  /// (a GOT entry), and every other term indexes the table.
  bool collectPointerCellIndexedBase(const MedOp &Sum, uint64_t &Base,
                                     std::vector<MedVar> &IdxTerms) const;

  /// Speculatively symbolize an integer call argument that may be a pointer,
  /// mirroring the LOAD/STORE address resolvers.
  /// A computed `&global[index]` passed to a function would otherwise stay a
  /// raw `inttoptr(baseVA + index)` — the original table VA — so the callee's
  /// load/store lands at a stale absolute address while the caller's own direct
  /// accesses of the same global are symbolized, and the two stop aliasing.
  /// Tries the writable-data resolver first (a pointer arg may be written
  /// through), then the read-only table/induction resolvers, then a constant
  /// `&global`.  Null when \p AddrVar is not a resolvable global address (a
  /// stack pointer, an opaque runtime pointer) — the caller then retains its
  /// ordinary ABI value.  When \p FailClosed is true, an expression that mixes
  /// proven table provenance with an unproved arm is a module-level error;
  /// callers must set it only for an ABI parameter known to be dereferenced,
  /// never for speculative integer-argument recognition.
  llvm::Value *tryResolvePointerArg(const MedVar &AddrVar, bool FailClosed,
                                    llvm::IRBuilder<> &Builder);

  /// Constant base of `INT_ADD(const_base, index)` defining \p AddrVar, if any.
  std::optional<uint64_t> indexedConstBase(const MedVar &AddrVar) const;

  /// Walk the INT_ADD tree of an address expression, separating the single
  /// global-data base constant from the runtime index addends.  Handles a base
  /// nested under multi-dimensional indexing (`base + row*stride + col`), which
  /// a one-level `INT_ADD(const,index)` match misses.  Returns false if two
  /// base constants appear (not a simple table access); otherwise sets \p
  /// HaveBase /
  /// \p Base and appends every non-base addend to \p IdxTerms. When
  /// \p FailClosed is true, a reachable PHI that mixes a raw mapped base with
  /// an unproved arm marks emission fatal; speculative code-pointer and
  /// literal-pool probes leave it false so a later all-arms resolver can own
  /// the decision. \p SawAmbiguousPhi, when supplied, is set independently of
  /// that diagnostic policy so a speculative caller can reject the candidate
  /// without making the whole module fatal.
  bool collectIndexedGlobalBase(const MedVar &V, uint64_t &Base, bool &HaveBase,
                                std::vector<MedVar> &IdxTerms, int Depth = 0,
                                bool FailClosed = false,
                                bool *SawAmbiguousPhi = nullptr) const;

  /// One recursive decomposition memoizes shared expression nodes, including
  /// negative results. Diagnostic policy is still owned by the outer wrapper.
  struct IndexedGlobalBaseContext;
  bool collectIndexedGlobalBaseImpl(const MedVar &V, uint64_t &Base,
                                    bool &HaveBase,
                                    std::vector<MedVar> &IdxTerms, int Depth,
                                    bool *SawAmbiguousPhi,
                                    const PhiNode **AmbiguousPhi,
                                    IndexedGlobalBaseContext &Context) const;
  bool collectIndexedGlobalBaseUncached(
      const MedVar &V, uint64_t &Base, bool &HaveBase,
      std::vector<MedVar> &IdxTerms, int Depth, bool *SawAmbiguousPhi,
      const PhiNode **AmbiguousPhi, IndexedGlobalBaseContext &Context) const;

  /// Return the unique occurrence-local data owner for p Value reachable in
  /// the address-forming portion of p V. Conflicting owners set p Conflict;
  /// a missing owner is distinct from a conflict and preserves legacy input.
  std::optional<uint64_t>
  uniqueDataAddressOwner(const MedVar &V, uint64_t Value, bool &Conflict) const;

  /// Literal-pool variant of collectIndexedGlobalBase: the base must fold
  /// through a literal-pool LOAD (the ARM `ldr rN,[pc]; add rN,pc` idiom), and
  /// likewise descends an INT_ADD tree so a base nested under multi-dimensional
  /// indexing is found.  Each non-base operand becomes one index term.
  bool collectLiteralPoolBase(const MedVar &V, uint64_t &Base, bool &HaveBase,
                              std::vector<MedVar> &IdxTerms,
                              int Depth = 0) const;

  /// True when \p V is (or COPY/INT_ADD/INT_SUB-derives from) the stack-pointer
  /// register.  A genuine table index is a data value, never a stack pointer,
  /// so a frame-derived "index" marks `INT_ADD(sp, k)` epilogue pointer
  /// arithmetic (e.g. `pop`'s `rsp += 8`) that must not be rewritten into a
  /// table GEP.
  bool varIsFrameDerived(const MedVar &V, int Depth = 0) const;

  /// True when \p V may derive from either physical frame register through
  /// the integer/copy/selection graph used for memory addresses.  This is a
  /// conservative alias predicate: exact slot comparisons still require
  /// canonicalFrameSlotKey, while an uncanonicalizable frame-derived write
  /// invalidates a reaching-store proof instead of being ignored.
  bool varMayBeFrameAddress(const MedVar &V) const;

  /// True when \p V derives from the entry stack pointer through the identity,
  /// width and adjustment ops the lifter threads SP through — COPY, SUBBYTES,
  /// INT_ZEXT/SEXT (the sub-register round-trips `mov`/`push` emit), the
  /// alignment INT_AND, and the INT_ADD/INT_SUB that move it.  Only the base
  /// operand is followed, so a data value never matches.  More permissive than
  /// varIsFrameDerived (which omits the width ops); used to recognise a dynamic
  /// stack allocation, where SP threads through those ops before the subtract.
  bool varIsStackPtrDerived(const MedVar &V, int Depth = 0) const;

  /// The current function's definitions, PHIs and frame reloads, as the
  /// shared dynamic-stack classification (MedDynamicStack.h) reads them.
  MedDynamicStackLookups dynamicStackLookups() const;

  /// True when \p V reaches \p Target through identity / width ops — the
  /// backward dual of varIsStackPtrDerived, proving a dynamic adjustment's
  /// result is what the function installs as its new stack pointer.
  bool varReaches(const MedVar &V, const MedVar &Target, int Depth = 0) const;

  /// Recognise `sp = sp - runtime` (a variable-length array / `alloca`) and
  /// emit a real dynamic LLVM alloca for it, returning the allocation base as
  /// an integer of the op's width, or null for an ordinary subtraction.  The
  /// variable region becomes its own allocation so its accesses stay in bounds
  /// instead of reading below the fixed-size frame alloca, which has no
  /// headroom for a runtime-sized region.
  llvm::Value *tryEmitDynamicStackAlloc(const MedOp &Op,
                                        llvm::IRBuilder<> &Builder);

  /// Resolve an address computed as `stack_pointer - vla_size` (the variable
  /// region's base) back to the dynamic alloca created for that size.  clang
  /// also addresses the region's first element from the *old* stack pointer
  /// (`old_sp + (-size)`, an INT_ADD of the negated size) instead of the new
  /// SP register; without this it would resolve to the fixed frame and miss the
  /// dynamic allocation.  Returns the cached allocation base, or null.
  llvm::Value *tryResolveDynVlaAddr(const MedOp &Op,
                                    llvm::IRBuilder<> &Builder);

  /// True when \p Op is a call to a stack-probe runtime routine — Darwin's
  /// `____chkstk_darwin`, invoked GOT-indirect (`ldr xN,[got]; blr xN`) with
  /// its allocation size passed in a fixed register (x9) the lifter does not
  /// model. Such a probe is pure: it only touches guard pages, and the dynamic
  /// stack allocation it guards is independently lowered to a real `alloca`
  /// (tryEmitDynamicStackAlloc).  Re-emitting the call with the recovered
  /// (wrong) argument registers makes the probe walk off the stack, so the
  /// emitter elides it. Resolves a loaded GOT slot only through the normalized
  /// exact import-storage identity; direct executable callees retain their
  /// separate import-stub identity.
  bool isStackProbeCall(const MedOp &Op) const;

  /// Canonical identity of a runtime size value, looking through the width and
  /// copy casts a size threads through, so the size used to allocate a VLA and
  /// the size negated to address it map to the same key.
  std::pair<int, int> sizeRootKey(const MedVar &V, int Depth = 0) const;

  /// Resolve an address operand to a `(base var, byte displacement)` key by
  /// threading the constant INT_ADD/INT_SUB offsets and width/copy casts down
  /// to the anchoring register.  Lets a reloaded value's load slot be matched
  /// against the store that filled it.  Returns the key, or null.
  /// \p ThroughRegs threads register definitions too (addrSlotKey normally
  /// anchors at the first register); used to recognise a slot address copied
  /// into a parameter register before a call (escape detection).
  std::optional<std::pair<std::pair<int, int>, int64_t>>
  addrSlotKey(const MedVar &V, int Depth = 0, bool ThroughRegs = false) const;

  /// Resolve a fixed frame address to the entry stack-pointer coordinate
  /// system.  Unlike addrSlotKey, this follows register definitions, so an
  /// FP-relative slot and an SP-relative write can be compared by byte range.
  /// Only exact affine COPY/width/constant-add chains are accepted; dynamic
  /// stack adjustments, ambiguous PHIs, and overflow fail closed.
  /// Entry-only queries additionally reject an independent live-in FP root.
  std::optional<med_llvm::SlotKey>
  canonicalFrameSlotKey(const MedVar &V, bool RequireEntryStackPointer = false,
                        const ControlValueBindings *Bindings = nullptr,
                        size_t *SharedProofBudget = nullptr) const;

  bool isEntryStackRealignmentRoot(const MedVar &V) const;

  /// True when \p V is reloaded from a stack slot that a stack-pointer-derived
  /// value was spilled to (`mov [slot],sp ; ... ; mov reg,[slot]`).  clang
  /// spills the pre-`alloca` SP to the frame and rederives the VLA base from
  /// the reload, so the reload must still count as stack-pointer-derived for
  /// the dynamic-VLA resolution to map it back to the allocation rather than
  /// raw frame math.
  bool varIsReloadedStackPtr(const MedVar &V, int Depth = 0) const;

  /// True when \p VA is the address of a real data symbol in a non-writable
  /// segment.  Object-file rodata table references go through a relocation to
  /// such a symbol, whereas frame-analysis-synthesized stack-array addresses
  /// are never real symbols — this distinguishes a genuine lookup table from a
  /// spilled read-write array whose absolute base happens to land in .rodata.
  bool isReadOnlyDataSymbol(uint64_t VA);

  // Cache of constant bases used as STORE targets in the current function (a
  // base written here is a read-write array, not a read-only lookup table).
  const MedFunc *StoredBasesFor = nullptr;
  std::set<uint64_t> StoredConstBases;

  // Cache of read-only data symbol addresses (see isReadOnlyDataSymbol).
  // Keyed on the current function (rebuilt when it changes) rather than the
  // image pointer: a session reuses one emitter and may reload binaries into
  // the same BinaryImage storage, so an image-pointer key would go stale.
  const MedFunc *RodataSymbolsFor = nullptr;
  std::set<uint64_t> RodataSymbolVAs;

  // Cache of rodata C-string base VAs walked by an induction pointer (see
  // isInductionRodataStringBase); keyed on the current function.
  mutable const MedFunc *InductionBasesFor = nullptr;
  mutable std::set<uint64_t> InductionBaseVAs;

  using AddressProvenanceVarKey =
      std::tuple<int, int, int, int, int, uint16_t, uint64_t, int, uint64_t>;
  mutable std::optional<
      std::tuple<const MedFunc *, Arch, BinaryFormat, uint64_t>>
      EntryStackRealignmentRootsFor;
  mutable std::set<AddressProvenanceVarKey> EntryStackRealignmentRoots;
  struct FrameReloadCacheKey {
    va_t Addr = InvalidVA;
    int OriginSeq = -1;
    uint16_t Width = 0;
    AddressProvenanceVarKey Address = {};
    AddressProvenanceVarKey Output = {};

    bool operator<(const FrameReloadCacheKey &Other) const {
      return std::tie(Addr, OriginSeq, Width, Address, Output) <
             std::tie(Other.Addr, Other.OriginSeq, Other.Width, Other.Address,
                      Other.Output);
    }
  };
  struct FrameReloadCacheEntry {
    bool Proven = false;
    std::vector<MedVar> Sources;
  };
  struct IndexedGlobalBaseProof {
    bool Proven = false;
    uint64_t Base = 0;
    bool HaveBase = false;
    std::vector<MedVar> IdxTerms;
    bool SawAmbiguousPhi = false;
    const PhiNode *AmbiguousPhi = nullptr;
  };

  struct IndexedGlobalBaseContext {
    using Key = std::tuple<AddressProvenanceVarKey, int, uint64_t, bool>;
    std::map<Key, IndexedGlobalBaseProof> Proofs;
  };

  /// Exact value identity used by the provenance caches. Constants include
  /// their payload, width, and occurrence-sensitive relocation provenance;
  /// register/parameter/stack values include their physical payload in
  /// addition to SSA identity.
  static AddressProvenanceVarKey addressProvenanceVarKey(const MedVar &V) {
    uint64_t Payload = 0;
    switch (V.Kind) {
    case MedVar::Const:
      Payload = V.ConstVal;
      break;
    case MedVar::Reg:
    case MedVar::Param:
      Payload = V.RegOff;
      break;
    case MedVar::Stack:
      Payload = static_cast<uint64_t>(V.StackOff);
      break;
    default:
      break;
    }
    return {static_cast<int>(V.Kind),
            static_cast<int>(V.TheArch),
            V.RenameTag,
            V.Id,
            V.SSAVer,
            V.Size,
            Payload,
            static_cast<int>(V.Provenance),
            V.AddressOwnerVA};
  }

  using FrameReloadOccurrenceKey =
      std::tuple<int, int, uint8_t, va_t, int, uint16_t,
                 AddressProvenanceVarKey,
                 std::array<AddressProvenanceVarKey, 6>>;
  struct FrameReloadOccurrenceLocator {
    size_t BlockIndex = 0;
    size_t OpIndex = 0;
  };
  struct FrameReloadSourceResult {
    bool Proven = false;
    std::vector<MedVar> Sources;
  };
  struct FrameReloadWrite {
    std::size_t Index = 0;
    MedVar Address;
    MedVar Value;
    uint16_t Size = 0;
    bool HasAddress = false;
    bool HasValue = false;
    bool IsStore = false;
  };
  struct FrameReloadBlock {
    bool EntryReachable = false;
    std::vector<int> Successors;
    std::set<int> StructuralPreds;
    std::vector<FrameReloadWrite> Writes;
    std::map<int, ControlValueBindings> EqualityFacts;
  };
  struct FrameReloadLoadSite {
    int BlockId = -1;
    std::size_t Index = 0;
  };
  struct FrameReloadAnalysis {
    bool Valid = false;
    int EntryBlockId = -1;
    std::map<int, FrameReloadBlock> Blocks;
    std::map<FrameReloadOccurrenceKey, FrameReloadLoadSite> Loads;
  };
  enum class FrameReloadCacheState { Empty, Building, Ready };

  static std::optional<FrameReloadOccurrenceKey>
  frameReloadOccurrenceKey(const MedOp &Load);
  void invalidateFrameReloadSourceCache() const;
  bool ensureFrameReloadOccurrenceIndex() const;
  void ensureFrameReloadAnalysis() const;

  // Stable, exact-occurrence memoization for all-path frame reload proofs.
  // The cache never retains MedOp pointers: a key records the complete load
  // occurrence and maps through a unique (block-index, op-index) locator in
  // the immutable current MedFunc. Positive and negative answers own copied
  // MedVar values. A miss is built transactionally; re-entry or feasible-CFG
  // invalidation rolls it back instead of publishing a provisional answer.
  mutable const MedFunc *FrameReloadSourceCacheFor = nullptr;
  mutable FrameReloadCacheState FrameReloadOccurrenceIndexState =
      FrameReloadCacheState::Empty;
  mutable std::unordered_map<FrameReloadOccurrenceKey,
                             FrameReloadOccurrenceLocator,
                             detail::ProvenanceKeyHash>
      FrameReloadOccurrenceIndex;
  mutable std::unordered_set<FrameReloadOccurrenceKey,
                             detail::ProvenanceKeyHash>
      AmbiguousFrameReloadOccurrences;
  // The frame-domain audit also needs atomics and intrinsic operands.
  // Keep the numeric sites alive across nested analyses that invalidate
  // the lookup tables while the current function remains immutable.
  using FrameDomainLocations = std::vector<FrameReloadOccurrenceLocator>;
  mutable std::shared_ptr<const FrameDomainLocations> FrameDomainSites;
  mutable FrameReloadCacheState FrameReloadSourceState =
      FrameReloadCacheState::Empty;
  mutable bool FrameReloadBuildSawReentrantQuery = false;
  mutable std::unordered_map<
      std::pair<FrameReloadOccurrenceKey, FrameReloadSourceMode>,
      FrameReloadSourceResult, detail::ProvenanceKeyHash>
      FrameReloadSourceCache;
  // Immutable per-function write/CFG facts reused by every occurrence proof.
  // Result cache identity remains the upstream stable occurrence key.
  mutable bool FrameReloadAnalysisBuilt = false;
  mutable FrameReloadAnalysis FrameReloadIndex;
  mutable uint64_t FrameReloadAnalysisBuilds = 0;
  mutable uint64_t FrameReloadSourceGeneration = 0;
  // Completed provenance summaries of the current function's values. Each
  // summary starts with its own budget, so it depends only on the value, the
  // published feasible edges and the frame-reload results; a new generation
  // of either starts this cache afresh.
  mutable const MedFunc *ConstantProvenanceSummariesFor = nullptr;
  mutable uint64_t ConstantProvenanceSummariesGeneration = 0;
  mutable std::unordered_map<AddressProvenanceVarKey, ConstantProvenanceSummary,
                             detail::ProvenanceKeyHash>
      ConstantProvenanceSummaries;

  // Exact, cycle-safe propagation of incomplete architectural address
  // fragments for the function currently being emitted. Observable sinks and
  // ABI return recovery share this cache so no opcode-specific path can fall
  // back to a bounded recursive approximation.
  mutable const MedFunc *AddressFragmentTaintFor = nullptr;
  mutable std::set<AddressProvenanceVarKey> AddressFragmentTaint;
  mutable const MedFunc *UniformAddressFragmentCacheFor = nullptr;
  mutable std::map<AddressProvenanceVarKey, std::optional<uint64_t>>
      UniformAddressFragmentCache;

  // Completed clean top-level indexed-base proofs for the current function.
  // The cached record contains only MedIR facts, never llvm::Value objects.
  mutable const MedFunc *IndexedGlobalBaseCacheFor = nullptr;
  mutable std::unordered_map<AddressProvenanceVarKey, IndexedGlobalBaseProof,
                             detail::ProvenanceKeyHash>
      IndexedGlobalBaseCache;

  mutable const MedFunc *PhiRecurrenceCacheFor = nullptr;
  mutable std::unordered_map<
      std::pair<const PhiNode *, AddressProvenanceVarKey>, bool,
      detail::ProvenanceKeyHash>
      PhiRecurrenceCache;
  mutable const MedFunc *SelfRecurrenceCacheFor = nullptr;
  mutable llvm::DenseMap<const PhiNode *, bool> SelfRecurrenceCache;

  mutable const MedFunc *StableOffsetCacheFor = nullptr;
  mutable std::unordered_map<
      std::tuple<AddressProvenanceVarKey, bool, AddressProvenanceVarKey>, bool,
      detail::ProvenanceKeyHash>
      StableOffsetCache;
  // Bound default-budget queries, keyed by their bindings in order.
  using BoundFrameSlotQuery =
      std::tuple<AddressProvenanceVarKey, bool,
                 std::vector<std::pair<AddressProvenanceVarKey, uint64_t>>>;
  /// Continue after the default-budget cache miss. Keep the walk's native
  /// stack storage out of the frequently reused closed-cache lookup.
  std::optional<med_llvm::SlotKey> resolveFrameSlotQuery(
      const MedVar &V, bool RequireEntryStackPointer,
      const ControlValueBindings *Bindings, size_t *SharedProofBudget,
      bool Cacheable,
      const std::pair<AddressProvenanceVarKey, bool> &QueryKey) const;
  // Hashes the frame-slot caches' keys. The caches are only probed, filled
  // and cleared, so their order cannot reach an answer.
  struct FrameSlotQueryHash {
    size_t operator()(const std::pair<AddressProvenanceVarKey, bool> &K) const {
      return llvm::hash_value(K);
    }
    size_t operator()(const BoundFrameSlotQuery &K) const {
      const auto &Bindings = std::get<2>(K);
      return llvm::hash_combine(
          std::get<0>(K), std::get<1>(K),
          llvm::hash_combine_range(Bindings.begin(), Bindings.end()));
    }
  };
  struct ClosedFrameSlotProof {
    std::optional<med_llvm::SlotKey> Slot;
    // The recursive walk precedes the top-level affine fallback. Nested
    // queries may replay only that walk's failure, with its original charge.
    size_t WalkNodes = 0;
    uint64_t WalkCacheHits = 0;
    bool WalkFailed = false;
    bool Complete = false;
  };
  // Default-budget top-level queries. Independent failed prefixes retain
  // their work charge; recursive path assumptions stay query-local.
  mutable const MedFunc *ClosedFrameSlotCacheFor = nullptr;
  mutable std::unordered_map<std::pair<AddressProvenanceVarKey, bool>,
                             ClosedFrameSlotProof, FrameSlotQueryHash>
      ClosedFrameSlotCache;
  // Unbound shared-budget queries. The budget only decides where a walk
  // stops: a walk that needs Nodes takes the same path under any budget that
  // covers them, and runs out, spending all of it, under any smaller one.
  // Complete walks record their answer, nodes and cache hits; a walk that ran
  // out records only that it needs more than its budget.
  struct SharedBudgetFrameSlotProof {
    std::optional<med_llvm::SlotKey> Slot;
    size_t Nodes = 0;
    uint64_t CacheHits = 0;
    bool Complete = false;
  };
  mutable const MedFunc *SharedBudgetFrameSlotCacheFor = nullptr;
  mutable std::unordered_map<std::pair<AddressProvenanceVarKey, bool>,
                             SharedBudgetFrameSlotProof, FrameSlotQueryHash>
      SharedBudgetFrameSlotCache;
  mutable const MedFunc *BoundFrameSlotCacheFor = nullptr;
  mutable std::unordered_map<BoundFrameSlotQuery, ClosedFrameSlotProof,
                             FrameSlotQueryHash>
      BoundFrameSlotCache;
  /// The slot key of each value an affine chain from a frame root reaches on
  /// every feasible path of the function being emitted (affineFrameKey).
  struct AffineFrameKey {
    med_llvm::SlotKey Key;
    /// The root is the entry stack pointer, rather than a live-in frame
    /// pointer or a runtime definition.
    bool EntryStackPointer = false;
  };
  struct AffineFrameKeyHash {
    size_t operator()(const AddressProvenanceVarKey &K) const {
      return llvm::hash_value(K);
    }
  };
  mutable const MedFunc *AffineFrameKeysFor = nullptr;
  mutable uint64_t AffineFrameKeysGeneration = 0;
  mutable std::unordered_map<AddressProvenanceVarKey, AffineFrameKey,
                             AffineFrameKeyHash>
      AffineFrameKeys;
  /// The slot key of \p V among the function's affine frame keys, solved
  /// once per function and feasible-edge generation by an optimistic fixed
  /// point, which closes every stack-pointer cycle at once; nullopt for a
  /// value no such chain reaches, and under \p RequireEntryStackPointer for
  /// one rooted elsewhere.  canonicalFrameSlotKey's walk closes a cycle only
  /// back to the value it resolves, so an inner loop's merge on an outer
  /// loop's back edge defeats it.
  std::optional<med_llvm::SlotKey>
  affineFrameKey(const MedVar &V, bool RequireEntryStackPointer) const;
  // A failed select/PHI table audit has no LLVM value to cache, but its
  // MedIR result is independent of the current IRBuilder.
  mutable const MedFunc *SelectMergeFailureCacheFor = nullptr;
  mutable std::set<std::tuple<AddressProvenanceVarKey, uint16_t, bool>>
      SelectMergeFailureCache;
  // Cache of writable-segment base VAs that contain at least one already-
  // symbolized writable-reloc pointer constant (see
  // hasSymbolizedWritableSibling); keyed on the current function.  Mutable so
  // the const symbolization helpers can fill it lazily.
  mutable const MedFunc *SymbolizedWritableSegsFor = nullptr;
  mutable std::set<uint64_t> SymbolizedWritableSegs;

  /// The aggregate a call returns in several registers, by the flat temporary
  /// modelCallStructReturn gives it ((Kind, Id, SSAVer)), with the bit offset
  /// each field starts at: a SUBBYTES of up to 16 bytes of that temporary
  /// assembles them from the fields that overlap them, so no packed integer
  /// wider than 128 bits reaches C, where AArch64 compilers spell none.
  /// Per function.
  struct AggregateCallResult {
    llvm::Value *Aggregate = nullptr;
    std::vector<unsigned> FieldBits;
  };
  std::map<std::tuple<unsigned, int, int>, AggregateCallResult>
      AggregateCallResults;

  // Built together on the first definition or PHI lookup in CurMedFunc.
  mutable const MedFunc *DefPhiIndexFor = nullptr;
  mutable llvm::DenseMap<SSAValueKey, const MedOp *> DefIndex;
  mutable llvm::DenseMap<SSAValueKey, const PhiNode *> PhiIndex;
  mutable llvm::DenseMap<const PhiNode *, const MedBlock *> PhiBlocks;
  mutable std::map<int, const MedBlock *> UniqueBlockIndex;
  mutable bool UniqueBlockIds = true;

  // Implicit call definitions share the immutable per-function def/phi
  // transaction. A value lookup retains MedVar's identity and first-record
  // behavior; provenance queries separately require a unique record/owner.
  struct IndexedCallClobber {
    const MedCallClobber *First = nullptr;
    bool Ambiguous = false;
  };
  mutable llvm::DenseMap<SSAValueKey, IndexedCallClobber> CallClobberIndex;
  mutable llvm::DenseMap<uint64_t, std::vector<const MedCallClobber *>>
      CallSiteClobberIndex;
  mutable llvm::DenseMap<uint64_t, const MedOp *> CallOperationIndex;
  mutable uint64_t CallClobberRecordsIndexed = 0;
  const MedCallClobber *lookupCallClobber(const MedVar &V,
                                          bool RequireUnique = false) const;
  llvm::ArrayRef<const MedCallClobber *>
  clobbersAtCall(uint32_t CallSiteId) const;
  const MedOp *lookupUniqueCallOperation(uint32_t CallSiteId) const;

  // Occurrence-level proof that a value graph contains an emitted function
  // identity. Integer emission asks this for many operands, so solve each
  // uncached dependency subgraph to a fixed point and memoize its stable
  // results per function. This is deliberately a structural upper bound over
  // all PHI arms: it does not call feasibility/recurrence analysis and
  // therefore cannot re-enter or depend on feasible-edge cache construction.
  mutable const MedFunc *CodeIdentityOccurrenceCacheFor = nullptr;
  /// The function emitFunc emits, whose view the index-constraint proofs
  /// may keep from one query to the next, and that view. Outside emitFunc
  /// each query builds its own.
  mutable const MedFunc *IndexConstraintScope = nullptr;
  mutable std::shared_ptr<index_constraint::FunctionIndex> IndexConstraintView;
  std::shared_ptr<index_constraint::FunctionIndex> *indexConstraintView() const;
  // Only exact lookups consume these answers. Include the occurrence's
  // full provenance and the layout role, even for cached negative results.
  mutable std::unordered_map<std::pair<AddressProvenanceVarKey, bool>, bool,
                             detail::ProvenanceKeyHash>
      CodeIdentityOccurrenceCache;

  // Conservative feasible CFG edges after pruning only statically proven
  // constant conditional branches. Used to ignore a dead PHI input without
  // teaching every address resolver its own reachability walk. FeasibleEdges
  // and FeasibleBlocks are visible to consumers only in Ready state.
  mutable const MedFunc *FeasibleEdgesFor = nullptr;
  mutable FeasibleEdgeCacheState FeasibleEdgeState =
      FeasibleEdgeCacheState::Empty;
  mutable bool FeasibleEdgeBuildSawReentrantQuery = false;
  // One-shot friend-test seam for forcing a query after an early edge has
  // already been pruned. Production never installs it; keeping the seam at
  // the transaction boundary lets Release tests verify whole-build rollback
  // and dependent-cache invalidation without recreating the former semantic
  // dependency cycle.
  mutable std::function<void()> FeasibleEdgeBuildTestHook;
  mutable std::set<std::pair<int, int>> FeasibleEdges;
  mutable std::set<int> FeasibleBlocks;
  // Strongly connected components of the published feasible CFG.  Scalar
  // provenance uses these to distinguish loop-carried PHI inputs from entry
  // initializers without repeating a whole-graph reachability walk per arm.
  mutable bool FeasibleControlComponentsReady = false;
  mutable std::map<int, int> FeasibleControlComponents;

  mutable const MedFunc *PhiEdgeIndexFor = nullptr;
  mutable std::map<const PhiNode *, int> PhiOwnerBlocks;
  mutable std::set<std::pair<int, int>> StructuralEdges;
  // Hashed: the provenance proofs ask it for every PHI arm they walk.
  mutable llvm::DenseMap<std::pair<const PhiNode *, int>, PhiEdgeFeasibility>
      PhiEdgeClassCache;

  // Per-function memoized results of varIsFrameDerived, dropped when CurMedFunc
  // changes.  The "traces back to the stack pointer" property of an SSA value
  // is a pure function of the value graph (independent of the path/depth it is
  // reached at), so a top-level query for a given (Kind,Id,SSAVer) is cached
  // and reused across the many per-operand queries the op emitter makes — the
  // emit hot path (frameDerivedRec dominated MedLLVMEmitter::emit on large
  // functions).
  mutable const MedFunc *FrameDerivedCacheFor = nullptr;
  mutable llvm::DenseMap<SSAValueKey, bool> FrameDerivedCache;
  mutable const MedFunc *FrameAddressCacheFor = nullptr;
  mutable llvm::DenseMap<SSAValueKey, bool> FrameAddressCache;
  mutable const MedFunc *FrameDependencyIndexFor = nullptr;
  mutable llvm::DenseMap<SSAValueKey, size_t> FrameDependencyComponents;
  bool mayCloseFrameRecurrence(const MedVar &Dependency,
                               const MedVar &Anchor) const;
  mutable const MedFunc *FrameReloadCacheFor = nullptr;
  mutable uint64_t FrameReloadCacheGeneration = 0;
  mutable std::map<FrameReloadCacheKey, FrameReloadCacheEntry> FrameReloadCache;
  mutable uint64_t FrameReloadProofBuilds = 0;
  mutable uint64_t FrameReloadProofHits = 0;

  // Per-function memoized results of the stack-slot address predicates, dropped
  // when CurMedFunc changes (see ensureAddrPredCache).  Each answer depends
  // only on the resolved addrSlotKey and the (immutable during emit) function
  // body, so it is computed once per distinct slot and reused across the many
  // per-operand queries the address resolvers make — these whole-function slot
  // scans were a top serial cost of emit() after the frame-derived /
  // return-type walks were fixed. Keyed by a canonical frame coordinate when
  // available (entry SP, or a distinct unproved live-in FP origin), with
  // addrSlotKey identity as a conservative fallback.
  mutable const MedFunc *AddrPredCacheFor = nullptr;
  mutable std::map<med_llvm::SlotKey, bool> SlotAddressEscapesCache;
  mutable std::map<med_llvm::SlotKey, bool> SlotMatchingKeyLoadCache;
  // The slot keys of every call argument and stored value of
  // AddrPredCacheFor, and the values of every default-space load indexed
  // by its slot key. Matching-key and local-use queries share this scan.
  mutable std::optional<std::set<med_llvm::SlotKey>> EscapingSlotKeys;
  mutable std::optional<std::map<med_llvm::SlotKey, std::vector<MedVar>>>
      LoadedSlotValues;
  mutable std::map<med_llvm::SlotKey, bool> SlotReloadUsedLocallyCache;
  // writableDataSegOf result per (Kind,Id,SSAVer,RequireRelocBase).  The
  // writable-base search descends the whole address DAG (and chases stack
  // spills), so it is memoized per non-constant address value; keyed with the
  // RequireRelocBase flag since the value/address contexts differ.
  mutable std::map<std::tuple<int, int, int, bool>, std::optional<uint64_t>>
      WritableDataSegCache;
  // ptrTableUniqueSegment result per
  // (Kind,Id,SSAVer,IncludeSymbolizedEvidence) — a pure per-address DAG walk
  // over the (immutable during emit) function body.
  mutable std::map<std::tuple<int64_t, int, bool>, std::optional<uint64_t>>
      PtrTableUniqueSegCache;
  // Occurrence-level relocation roles depend on exact PHI feasibility and are
  // invalidated with the other feasible-edge-dependent pointer-table proofs.
  mutable const MedFunc *PointerTableLoadRoleCacheFor = nullptr;
  mutable std::map<std::tuple<AddressProvenanceVarKey, bool>,
                   PointerTableLoadRoleSummary>
      PointerTableLoadRoleCache;

  // Per-function pointer-use index and integer-classification cache, dropped
  // when CurMedFunc changes (see ensureConstClassCache). The standard hash
  // containers admit EVERY 64-bit ConstVal as a key — a
  // DenseMap<uint64_t> reserves ~0 and ~0-1 as its empty/tombstone sentinels,
  // which a genuine pointer constant can legitimately equal.
  mutable const MedFunc *ConstClassCacheFor = nullptr;
  mutable std::optional<std::unordered_set<uint64_t>> ConstUsedAsPointerValues;
  mutable std::unordered_map<uint64_t, bool> ConstValueUsedAsIntegerCache;

  llvm::LLVMContext *Ctx = nullptr;
  llvm::Module *Mod = nullptr;
  const BinaryImage *Img = nullptr;
  /// Refresh the normalized exact import-storage view when a test peer or a
  /// fresh emission installs a different image.  Production emitters snapshot
  /// once; direct provenance tests still observe the same loader contract.
  void ensureImportStorageSnapshot() const;
  /// Per-emission normalized import pointer-storage identity.  Snapshotting the
  /// loader's canonical/native evidence once keeps every classifier and mirror
  /// consumer deterministic in serial and sharded emission.
  mutable const BinaryImage *ImportStorageSnapshotImage = nullptr;
  mutable std::map<va_t, ImportStorageSlot> EffectiveImportStorageSlots;
  mutable std::map<va_t, DataSymbolBinding> DataSymbolBindings;
  llvm::Constant *resolveDataSymbolAddress(const DataSymbolBinding &Binding);
  mutable std::set<va_t> ConflictingImportStorageSlots;
  /// Data words the loader starts at a function another module defines, by
  /// its name (collectExternalFunctionPointers), outside import storage.  A
  /// call through one calls the value the word holds then: it is callable
  /// storage, and a mirror starts it at the function, but it never names the
  /// call's routine, since the program may store another function there.
  mutable std::map<va_t, std::string> ExternalFunctionPointerSlots;
  std::vector<JumpTableStorageRange> ModuleJumpTableStorageRanges;
  std::set<va_t> ModuleSuppressibleJumpTableRelocationSlots;
  /// The labels the module's value dispatches reach (JumpTable::ValueDispatch).
  /// A relocated slot of the image that holds one mirrors it as the address it
  /// had there, a plain number: that is what the dispatch compares, and a
  /// label has no address a function of this module could take.
  std::set<va_t> ModuleValueDispatchLabels;
  Arch TargetArch = Arch::X64;
  BinaryFormat TargetFormat = BinaryFormat::Unknown;
  /// The C library whose declarations the program's calls follow.
  libc::LibCVariant TargetLibC = libc::LibCVariant::GNU;

  llvm::Function *CurFunc = nullptr;
  const MedFunc *CurMedFunc = nullptr;
  llvm::SmallPtrSet<const MedOp *, 8> AArch64ReturnProtectionOps;
  llvm::SmallPtrSet<const PhiNode *, 8> AArch64ReturnProtectionPhis;
  std::map<const MedOp *, MedVar> AArch64ReturnProtectionAddressReads;
  llvm::DenseMap<const MedOp *, const MedOp *> AArch64AuthenticatedCalls;
  llvm::SmallPtrSet<const MedOp *, 8> AArch64CallAuthentications;
  LLVMSourceMap *SourceMap = nullptr;
  const DebugContext *Dbg = nullptr;
  const std::set<va_t> *PrototypeArgumentCallees = nullptr;
  std::optional<MedVar> MutableReturnValue;
  std::map<const MedFunc *, MedMutableSourcePlan> MutableSourcePlans;
  std::map<std::pair<int, int>, llvm::AllocaInst *> VarAllocs;
  /// A COPY of a code address getVar refuses, which emitOp did not store:
  /// the address and the slot it leaves unwritten.
  struct DeferredCodeCopy {
    MedVar Address;
    llvm::AllocaInst *Slot = nullptr;
  };
  std::vector<DeferredCodeCopy> DeferredCodeCopies;

  // Validated mutable slots never escape. Within one append-only LLVM block,
  // forward their exact values and retain only the last private store. Entry
  // setup and deferred emission must not consult this cache.
  struct MutableBlockValue {
    llvm::Value *Value = nullptr;
    llvm::StoreInst *LastWrite = nullptr;
  };
  bool EmittingMutableBody = false;
  llvm::BasicBlock *MutableValueBlock = nullptr;
  std::map<std::pair<int, int>, MutableBlockValue> MutableBlockValues;
  bool prepareMutableBlockValues(llvm::IRBuilder<> &Builder);

  /// Deferred stores for a shared -O0 computed-goto dispatch recovered as a
  /// switch (see med_llvm::PendingDispatchStore).
  std::vector<med_llvm::PendingDispatchStore> PendingDispatchStores;
  std::map<std::string, llvm::Value *> ParamArgs;
  std::map<uint64_t, llvm::Value *> ParamRegoffMap;
  /// Source address of every call this function emitted, which is what lets an
  /// Itanium call-site range be matched to the calls it protects.  Cleared per
  /// function alongside the other per-function emitter state.
  std::map<const llvm::CallInst *, va_t> CallSiteAddrs;
  /// Exact surviving FS operation occurrences, consumed only after native
  /// registration lowering has matched the shared LowIR ownership proof.
  std::map<std::pair<va_t, int>, llvm::Instruction *> RegistrationChainIR;
  std::map<std::pair<va_t, int>, llvm::Instruction *> RegistrationIncomingIR;
  std::map<std::pair<va_t, int>, llvm::Instruction *> RegistrationMemoryIR;
  std::map<std::pair<va_t, uint64_t>, llvm::AllocaInst *> SEHRegisterSlots;
  /// LLVM symbol chosen for each lifted function body. Usually identical to
  /// MedFunc::Name; an address-backed native personality body uses its stable
  /// auto name so the canonical ABI name remains an external declaration.
  std::map<va_t, std::string> EmittedFuncNames;
  /// The C names of a PE image's imports (PEImportShadow.h): a local function
  /// whose symbol spells one is another function, which a call reaches by its
  /// own name.
  std::set<std::string> PEImportCNames;
  /// Borrowed from this emission's image. Repeated names at different
  /// addresses must not coalesce when a declaration precedes a direct call.
  std::optional<llvm::DenseMap<llvm::StringRef, va_t>> ELFLinkOwners;
  std::shared_ptr<const DirectCalls> UnitDirectCalls;
  std::map<va_t, std::string> FuncNames;
  /// Native spellings in the barrier-helper namespace, reserved before any
  /// body or deferred import declaration is emitted.
  std::set<std::string, std::less<>> MIPSBarrierReservedNames;
  // Ordinary LLVM blocks are created for every body-emitted MedFunc before
  // any body operation runs.  This makes blockaddress resolution independent
  // of function emission order while leaving BodyMask-omitted functions as
  // declarations.
  std::map<std::pair<va_t, int>, llvm::BasicBlock *> PreparedFuncBlocks;
  std::map<va_t, llvm::BasicBlock *> LiftedCodeBlocks;
  /// The blocks, by address, that a termination handler's local unwind
  /// resumes its parent at (MedFunc::SEHHandlerUnwindTargets of every
  /// function of the unit).
  std::set<va_t> SEHHandlerUnwindTargets;
  /// The code of each declared MedFunc by its entry, in address order: its
  /// body and the parts that lie apart from it, so an interior continuation
  /// IP (MSVC catch `lea rip, parent+k`) can GEP from that function before or
  /// after its body exists.  What lies between the parts -- other functions,
  /// a string literal MSVC put among them -- is no part of the function.
  std::map<va_t, std::vector<std::pair<va_t, va_t>>> EmittedFuncCodeRanges;
  /// Image VAs that a sibling SEH scope names as its filter/finally callback.
  /// Those functions are typed with the Win64 callback ABI so native lowering
  /// can authenticate them.
  std::map<va_t, SEHScopeKind> SEHCallbackKinds;
  /// A source VA must identify exactly one lifted block before it can become an
  /// LLVM blockaddress. Keep duplicate skeleton claims explicit instead of
  /// letting the first map insertion silently choose an owner.
  std::set<va_t> ConflictingLiftedCodeBlocks;
  struct CxxContinuationReturnBinding {
    int BlockId = -1;
    va_t ReturnAddr = InvalidVA;
    int ReturnSeq = -1;
    MedVar ReturnValue = {};
    va_t TargetVA = InvalidVA;
    llvm::ReturnInst *Return = nullptr;
    llvm::BasicBlock *TargetBlock = nullptr;
  };
  struct CxxContinuationFunctionPlan {
    va_t SourceVA = InvalidVA;
    llvm::Function *SourceFunction = nullptr;
    va_t CodeRangeBegin = InvalidVA;
    va_t CodeRangeEnd = InvalidVA;
    va_t NativeFuncInfoVA = InvalidVA;
    bool IsFH3RangeOwnerCandidate = false;
    bool HasFH3GroupIdentity = false;
    bool IsSeparated = false;
    bool IsCatchFunclet = false;
    bool BodyEmitted = false;
    bool PreconditionsComplete = false;
    /// Proves only an exact continuation RETURN binding.  Group-level native
    /// EH classification must still validate the complete FH3/decode/unwind/GS
    /// contract before using this as authorization for a mutation.
    bool Complete = false;
    std::vector<CxxContinuationReturnBinding> Bindings;
  };
  /// Emitter-private module plan retained across every function body.  A later
  /// separated-EH finalizer consumes only plans whose complete bit survived
  /// exact RETURN binding and cross-function target validation.
  std::vector<CxxContinuationFunctionPlan> CxxContinuationPlans;
  /// Every MedFunc entry participates in continuation target arbitration,
  /// including declarations, empty bodies, and BodyMask-omitted members.
  std::set<va_t> CxxContinuationFunctionEntries;
  std::optional<size_t> ActiveCxxContinuationPlan;
  std::vector<RefusedBody> RefusedBodies;
  bool MaskedBodiesOwnedElsewhere = false;
  bool MaskedBodiesLeftOut = false;
  /// Entries of the bodies this emission leaves out of the unit.
  std::set<va_t> LeftOutEntries;
  std::shared_ptr<const CheckedUnit> CheckedUnitFacts;
  /// Bodies emit() checked (test observability).
  size_t CheckedBodies = 0;
  /// emit()'s checks of \p Funcs' bodies: a body the module writes, or any
  /// body when masked bodies are not owned elsewhere, may be refused; a
  /// malformed operation in any body throws.  \p Unit, when given, made the
  /// checks of each body the module does not write.  Returns whether a body
  /// writes MISA and whether the module preserves DSP control.
  std::pair<bool, bool> checkBodies(const std::vector<MedFunc> &Funcs,
                                    Arch TheArch, const BinaryImage *Img_,
                                    const std::vector<char> *BodyMask,
                                    const CheckedUnit *Unit);
  // Sticky hard failure: a relocation-proven executable pointer must never
  // degrade to an embedded original VA.  emit() discards the module when set.
  bool FatalCodePointerResolution = false;
  /// Validate committed registration candidates after every body and call
  /// normalization has finished. A rejection suppresses the complete module.
  std::vector<std::function<llvm::Error()>> FinalRegistrationFrameProofs;
  // Sticky hard failure for any data-address contract violation: mixed or
  // incomplete provenance, an unmaterializable trusted pointer/relocation, or
  // a canonical run that cannot be represented. Mutable because some
  // address-decomposition helpers are logically const over MedIR while
  // recording an emission failure.
  mutable bool FatalDataPointerResolution = false;
  std::map<uint64_t, llvm::Constant *> GlobalDataCache;
  // Complete address occurrences are discovered before body emission so the
  // first use of a VA chooses an identity-preserving run global.  Without this
  // pre-registration, an earlier legacy use could create a mergeable compact
  // string and a later address-algebra use could create a second identity for
  // the same original VA.
  std::shared_ptr<const std::set<uint64_t>> IdentityPreservingDataAddrs =
      std::make_shared<const std::set<uint64_t>>();
  std::vector<ExceptionAddressRange> PreservedRegistrationImageStorageRanges;
  // One synthesized code-pointer mirror global per data segment base VA (see
  // buildCodePtrSegmentGlobal); reused across every access into that segment.
  std::map<uint64_t, llvm::Constant *> CodePtrTableGlobals;
  /// The runs [start, end) whose relocated slots passed the mirror's checks.
  std::set<std::pair<uint64_t, uint64_t>> VerifiedCodePtrRuns;
  struct ImageFunctionState;
  std::shared_ptr<ImageFunctionState> ImageFunctions;
  bool ImageFunctionSymbolsIndexed = false;
  std::unordered_map<va_t, const Symbol *> ImageFunctionEntrySymbols;
  std::unordered_map<va_t, const Symbol *> ImageFunctionEndSymbols;
  // Relocation-free intervals used only by finite direct loads/stores. They
  // never enter GlobalDataCache, whose address-valued uses need a whole run.
  struct DirectDataBytes {
    llvm::GlobalVariable *Global = nullptr;
    uint64_t Size = 0;
    // Unobserved leading bytes preserve the original address residue when a
    // demanded interval grows backwards past an already emitted atomic load.
    uint64_t Prefix = 0;
  };
  std::map<uint64_t, DirectDataBytes> DirectDataByteGlobals;
  // External data declarations used while an imported pointer slot has proven
  // symbolic identity but no call has yet proven function type.  A later
  // direct call or native exception lowering promotes the placeholder to its
  // recovered llvm::Function and rewrites every pointer-table initializer use.
  std::map<std::string, llvm::GlobalVariable *> ImportedSymbolPlaceholders;

  /// The placeholder data has for the import \p Name, or null.
  llvm::GlobalVariable *importPlaceholder(llvm::StringRef Name) const;

  /// Whether the exception lowering can declare the runtime routine \p Name
  /// with \p Type: nothing has the name, its exact declaration does, or an
  /// import's placeholder.
  bool canDeclareRuntimeRoutine(llvm::StringRef Name,
                                const llvm::FunctionType *Type) const;

  /// Declares it.  A placeholder becomes the function wherever data names it.
  llvm::FunctionCallee declareRuntimeRoutine(llvm::StringRef Name,
                                             llvm::FunctionType *Type);
  // One embedded global per read-only segment (keyed by segment base VA): all
  // constants in the segment GEP into the SAME global instead of each embedding
  // its own [Addr, segment_end] copy (which duplicated the rodata O(N) times
  // and blew the recompiled .rodata up to tens of KB).
  std::map<uint64_t, llvm::GlobalVariable *> SegmentDataGlobals;
  // One embedded global per data run of an executable segment past the embed
  // cap (embedExecDataRun), keyed by the run's start VA.
  std::map<uint64_t, llvm::GlobalVariable *> ExecDataRunGlobals;
  // The VA each rodata run's global starts at, when below the run's start.
  std::map<uint64_t, uint64_t> SegmentDataBases;
  // One mutable (non-const) embedded global per WRITABLE segment base VA (see
  // embedWritableRun): every direct and runtime-indexed access into the .data /
  // .bss segment GEPs into the SAME global so store/load pairs stay aliased.
  std::map<uint64_t, llvm::GlobalVariable *> WritableSegmentGlobals;
  std::map<uint64_t, uint16_t> DataSizeHints;
  // Addresses a size-0 (address-taken) access classified as a C-string.  A
  // later genuine multi-byte load of the same address is a table, not a string,
  // and must re-resolve as raw data instead of reusing the NUL-truncated
  // string.
  std::set<uint64_t> StringDataAddrs;
  int GlobalStrCounter = 0;

  llvm::AllocaInst *FrameAlloca = nullptr;
  llvm::Value *FrameBaseInt = nullptr;
  uint64_t FrameEntrySPOffset = 0;
  /// Shared landing-pad live-in slots.  MedIR models the Itanium ABI's
  /// exception object and selector as implicit values at exceptional roots;
  /// each emitted landingpad stores its pair here before the recovered handler
  /// body reads it.
  llvm::AllocaInst *EHExceptionAlloca = nullptr;
  /// Handler entry address -> the slot its native SEH catch pad stores the
  /// exception code in for the __except handler to read.
  std::map<uint64_t, llvm::AllocaInst *> SEHExceptionCodeSlots;
  /// Source views: the unit's functions by entry, for the SEH callbacks
  /// emitNativeSEH calls.  Valid only while emit() runs.
  std::map<va_t, const MedFunc *> SEHCallbackBodies;
  /// sehCallbackReadsOnlyArguments's answers by callback entry.
  std::map<va_t, bool> SEHCallbackReadsOnlyArguments;
  /// Source views: the C words sourceGoFuncValue made, by closure address.
  std::map<va_t, llvm::Constant *> SourceGoFuncValues;
  /// Source views: what emitSourceMsvcCxx makes of each function of the unit
  /// with Microsoft C++ tables (planSourceMsvcCxx).
  struct SourceMsvcCall {
    int32_t State = -1;
    std::vector<va_t> Continuations;
  };
  struct SourceMsvcPlan {
    /// Why the function keeps its readable form; empty when it is lowered.
    std::string Refusal;
    coff_loader::MsvcCxxPart Part;
    /// A catch block: whether it takes the establisher frame it passes on.
    bool FrameParameter = false;
    /// The parent: how far below its entry stack pointer the establisher
    /// frame lies.
    uint64_t EstablisherBytes = 0;
    /// Each call in a state, by its address.
    std::map<va_t, SourceMsvcCall> Calls;
    /// Each call of setjmp in another state than the floor, by its address,
    /// and that state (neverd_eh_msvc_setjmp).
    std::map<va_t, int32_t> Setjmps;
    /// A catch block: the continuations it returns, numbers its parent's
    /// switch compares rather than addresses the C reads.
    std::set<va_t> CatchReturns;
    va_t NativeFuncInfoVA = 0;
  };
  /// Makes \p Plan's calls of setjmp through neverd_eh_msvc_setjmp, and
  /// returns the table it notes them in.
  llvm::GlobalVariable *
  emitSourceMsvcSetjmps(llvm::Function &LLVMFunc, const SourceMsvcPlan &Plan,
                        const std::multimap<va_t, llvm::CallInst *> &CallsAt);
  bool isSourceMsvcContinuation(uint64_t Value) const;
  /// Whether every constant that reaches \p Value through copies and joins
  /// is a continuation the current catch funclet returns
  /// (isSourceMsvcContinuation): a number as they are.
  bool isSourceMsvcContinuationValue(const MedVar &Value) const;
  std::map<va_t, SourceMsvcPlan> SourceMsvcPlans;
  /// Each function's throws the C states again: call address to ThrowInfo.
  std::map<va_t, std::map<va_t, va_t>> SourceMsvcThrows;
  std::map<va_t, coff_loader::X64ThrowInfo> SourceMsvcThrowInfos;
  std::map<va_t, llvm::GlobalVariable *> SourceMsvcThrowDescriptors;
  /// The functions whose bodies the unit holds, by entry.
  std::map<va_t, const MedFunc *> SourceMsvcBodies;
  /// The FuncInfos a function's IR refused, with why.
  std::map<va_t, std::string> SourceMsvcPoisoned;
  llvm::AllocaInst *EHSelectorAlloca = nullptr;

  // Dynamic (VLA / alloca) allocation bases of the current function, keyed by
  // the canonical identity of their runtime size (sizeRootKey), so an address
  // re-derived as `stack_pointer - size` resolves to the same allocation.
  std::map<std::pair<int, int>, llvm::Value *> DynVlaBases;

  // Sub-register write propagation: when a wide register (e.g. RCX:8) is
  // written, also update narrower allocas at the same RegOff (e.g. ECX:4).
  // Maps RegOff → vector of (alloca_key, alloca_ptr, alloca_bit_width).
  std::map<uint64_t, std::vector<med_llvm::SubRegAllocInfo>> SubRegPropMap;
  void propagateToSubRegs(uint64_t RegOff, uint16_t WriteSize, llvm::Value *Val,
                          llvm::IRBuilder<> &Builder);

  llvm::Value *PendingIntrinsicOutputs[kIntrinsicOperationOutputs] = {};
  unsigned PendingIntrinsicCount = 0;
  /// Status sampled inside an FPREM/FPREM1 or BCD asm call. Only the
  /// immediately following synthetic X87ReadStatus in the same LLVM block may
  /// consume it.
  llvm::Value *PendingX87Status = nullptr;
  llvm::BasicBlock *PendingX87StatusBlock = nullptr;
};

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_MEDLLVMEMITTERCORE_H
