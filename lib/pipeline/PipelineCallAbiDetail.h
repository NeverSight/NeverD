//===- PipelineCallAbiDetail.h - Module call-ABI recovery -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Private declaration of the whole-module call-ABI recovery that the
/// patch/lift and HighIR pipeline drivers share.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_PIPELINECALLABIDETAIL_H
#define NEVERD_LIB_PIPELINE_PIPELINECALLABIDETAIL_H

#include "PipelineSourceStackAccesses.h"

#include "neverd/Common.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/support/SharedValue.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
class DebugContext;
struct MedValueReads;

struct BinaryImage;
struct CalleeEntryRegisters;
struct AnalysisCacheWarmup;
struct DeferredPairTail;
struct OmittedCalleeBodies;
struct PipelineResult;
struct CallArgumentConvention;
struct LowFunc;
struct Symbol;

/// Register summaries do not necessarily bound the stack arguments. Read
/// callee signatures for either source of call arguments, identically in
/// selected-function recovery and cache warmup.
bool needsCallSignatureRecovery(const CallArgumentConvention *Convention);
/// Visit complete signature conversions of direct tail targets, without
/// adding roots or reading their callees.
void visitOmittedReturnBodies(const BinaryImage &Img,
                              const PipelineResult &Result,
                              std::set<va_t> Targets,
                              llvm::function_ref<void(const MedFunc &)> Visit);

/// PrivateBL is only for direct BL targets from a verified arm64 Linux
/// register-transfer candidate, not tail jumps or ordinary call summaries.
enum class OmittedCalleeOrigin { KnownEntry, PrivateBL };

/// Visit complete bounded lifts of omitted callees before source conversion.
void visitOmittedCallSignatureBodies(
    const BinaryImage &Img, const PipelineResult &Result,
    llvm::ArrayRef<va_t> Entries,
    llvm::function_ref<void(const LowFunc &)> Visit,
    OmittedCalleeOrigin Origin = OmittedCalleeOrigin::KnownEntry);

/// Observe native n32/n64 direct targets in the same way for frame
/// qualification and call recovery, including omitted original bodies.
std::map<va_t, CalleeEntryRegisters> mipsEntryRegisterReads(
    const BinaryImage &Image, const PipelineResult &Result,
    std::set<va_t> Entries, const DebugContext *Debug,
    llvm::function_ref<bool(const LowFunc &)> Accept = nullptr);

/// The imports an omitted MIPS body can call, without adding these
/// declarations to the caller's selected functions.
struct MIPSImportBindings {
  std::map<va_t, FloatingCallArguments> Signatures;
  std::set<va_t> UserPrototypes;
};

MIPSImportBindings omittedMIPSImports(const BinaryImage &Image,
                                      const PipelineResult &Result,
                                      const DebugContext *Debug);
/// Scalar call contracts from the image-wide inventory, including functions
/// with no calls in the selection. A run without that inventory uses its own.
const std::map<va_t, FixedIntegerCallArguments> &
imageIntegerCallArguments(const PipelineResult &Result);
namespace detail {
class AbsoluteRelocationRootIndex;
} // namespace detail
namespace libc {
class NoReturnTargetIndex;
} // namespace libc
// 融合双方的前向声明：上游需要 GlobalCalleeSolve 与 RelocationSymbolIndex，
// 补丁新增的 InternalNoReturnIndex 同样被本文件引用（noReturnCallees 接口）。

struct GlobalCalleeSolve;
class RelocationSymbolIndex;
class InternalNoReturnIndex;

/// Both the selected functions and their omitted callees read these maps
/// from the same unchanged image. Build each at its first use, before the
/// workers that borrow it start. No selection or call summary enters either.
class ImageCallIndexes {
public:
  explicit ImageCallIndexes(const BinaryImage &Img);
  bool readFrom(const BinaryImage &Img) const;
  const std::map<va_t, std::string> &functionNames() const;
  const std::map<va_t, PointerVariableCallee> &pointerCallees() const;

private:
  const BinaryImage &Image;
  const Symbol *SymbolData;
  size_t SymbolCount;
  const Export *ExportData;
  size_t ExportCount;
  mutable std::optional<std::map<va_t, std::string>> FunctionNames;
  mutable std::optional<std::map<va_t, PointerVariableCallee>> PointerCallees;
};

/// What reading the signature bodies of omitted callees read of each callee
/// (recoverModuleCallAbi): how its lift's blocks count against the bound on
/// the operations read, and the typed body its conversion gives.  The lift
/// follows from the image; the conversion also from the call summaries it
/// read, so a restricted run takes it as read where those summaries read the
/// same under the keys the conversion read them under.
struct OmittedCalleeMemo {
  explicit OmittedCalleeMemo(size_t Limit = SIZE_MAX) : Limit(Limit) {}

  /// The call summaries of a run under one key.
  struct SummaryRead {
    va_t Key = 0;
    std::optional<uint32_t> MayWrite;
    std::optional<GPRExitConstants> ExitConstants;
    std::optional<GPRReadWidths> EntryReads;
    std::optional<GPRFamilyMask> Unread;
    std::optional<int> StackArgs;
    bool StackSlot = false;
    std::optional<int> ArgumentCount;
    std::optional<FloatingCallArguments> FloatingArguments;
    std::optional<FixedIntegerCallArguments> IntegerArguments;
    std::optional<std::vector<uint16_t>> VariadicArguments;
    std::optional<int> VariadicFrom;
    bool operator==(const SummaryRead &) const = default;
  };
  /// What \p Result holds under \p Key, its entry reads only where
  /// \p EntryReads.
  static SummaryRead readAt(const PipelineResult &Result, va_t Key,
                            bool EntryReads = true);
  /// Every callee summary, user prototype and name a run of the module
  /// recovery holds under one key, as a forwarder probe reads them
  /// (propagateForwardedCallArities).
  struct ProbeRead {
    va_t Key = 0;
    std::optional<std::string> Name;
    std::optional<int> RegArity;
    std::optional<int> TotalArity;
    std::optional<int> FPArity;
    std::optional<uint16_t> FPReturnSize;
    std::optional<std::vector<uint64_t>> FPRegs;
    std::optional<std::map<uint64_t, uint16_t>> FPScalarBytes;
    std::optional<bool> HasSret;
    std::optional<bool> IsVariadic;
    std::optional<bool> ConsumesVaList;
    std::optional<std::vector<uint64_t>> IntRegs;
    bool VectorArguments = false;
    bool PrototypeArguments = false;
    bool operator==(const ProbeRead &) const = default;
  };
  /// What a forwarder probe of a body gives its callers: the recovered
  /// parameters as they count them, and the summaries the recovery leaves
  /// at the body's entry.
  struct ProbeSignature {
    int RegisterArity = 0;
    int MaxArgumentIndex = -1;
    int RecoveryTotalArity = 0;
    uint16_t FPReturnSize = 0;
    bool IsVariadic = false;
    bool HasSret = false;
    std::vector<uint64_t> FPRegs;
    std::map<uint64_t, uint16_t> FPScalarBytes;
    std::vector<uint64_t> IntegerArgumentRegisters;
    std::optional<int> EntryRegArity;
    std::optional<int> EntryTotalArity;
    std::optional<bool> EntryIsVariadic;
    /// The body's register parameters are proven
    /// (MedFunc::ExactRegisterParameters): forwarding raises none.
    bool ExactRegisterParameters = false;
    /// The most integer registers the body takes, or -1
    /// (MedFunc::MaxRegisterArguments): forwarding raises none past them.
    int MaxRegisterArguments = -1;
  };
  /// A forwarder probe of a conversion's body: what it read under each key
  /// it read (recoverCallAbi's SummaryKeysRead), the body's entry first,
  /// and what it gave.  A probe that would read the same gives the same.
  struct Probe {
    std::vector<ProbeRead> Reads;
    ProbeSignature Gives;
    /// What the probe counts against the memo's bound.
    size_t Bytes = 0;
  };
  /// The second regparm pass of a run's recovery (recoverModuleCallAbi) over
  /// the body a Recovery's first pass gave: what it read under each key it
  /// read, the body's entry first, the summaries it left at the entry, and
  /// what bounds the run's calls to the body.  A pass that would read the
  /// same gives the same.
  struct SecondPass {
    std::vector<ProbeRead> Reads;
    std::optional<int> EntryRegArity;
    std::optional<int> EntryTotalArity;
    std::optional<bool> EntryIsVariadic;
    size_t Parameters = 0;
    bool IsVariadic = false;
    bool SourceParametersBound = false;
    /// What the pass counts against the memo's bound.
    size_t Bytes = 0;
  };
  /// What recovery changed of the signature the conversion of a body has:
  /// nothing, only its result's type, or its parameters.
  enum class SignatureChange : uint8_t { None, Result, Parameters };
  /// A run's recovery (recoverModuleCallAbi) of a conversion's body as an
  /// omitted callee: what it read under each key it read, the body's entry
  /// first, the summaries it left at the entry, what bounds the run's calls
  /// to the body where no second pass follows, and on i386 the arities and
  /// register order the second regparm pass reads of the body and the
  /// second passes over the body it gave.  A recovery that would read the
  /// same gives the same.
  struct Recovery {
    std::vector<ProbeRead> Reads;
    std::optional<int> EntryRegArity;
    std::optional<int> EntryTotalArity;
    std::optional<bool> EntryIsVariadic;
    size_t Parameters = 0;
    bool IsVariadic = false;
    bool SourceParametersBound = false;
    /// Whether recovery retained every carrier and type of the conversion's
    /// signature.  A warm selection must not publish a declaration a cold one
    /// rejected.
    SignatureChange Changed = SignatureChange::Parameters;
    int RegisterArity = 0;
    int TotalArity = 0;
    std::vector<uint64_t> IntegerArgumentRegisters;
    /// The second passes under different summaries, the one used last
    /// first; at most MaxProbes.
    std::vector<SecondPass> Seconds;
    /// What the passes count against the memo's bound.
    size_t Bytes = 0;
  };
  /// What a body's own parameters say of the calls to it before recovery
  /// finds the ones it forwards (recoverModuleCallAbi): a fact of the body
  /// and the image.
  struct CalleeSummary {
    std::vector<uint64_t> IntegerArgumentRegisters;
    int RegArity = 0;
    int TotalArity = 0;
    bool HasSret = false;
    bool IsVariadic = false;
    bool VectorArguments = false;
    bool ConsumesVaList = false;
    int FPArity = 0;
    std::vector<uint64_t> FPRegs;
    std::map<uint64_t, uint16_t> FPScalarBytes;
    uint16_t FPReturnSize = 0;
  };
  /// What the image-wide solve of the memo's bodies
  /// (stepGlobalCalleeSignatures) gives one of them: the summaries forwarder
  /// propagation leaves at its entry over every kept body, and its omitted
  /// recovery under them.
  struct GlobalSignature {
    int RegArity = 0;
    int TotalArity = 0;
    bool IsVariadic = false;
    bool HasSret = false;
    std::optional<std::vector<uint64_t>> IntRegs;
    int FPArity = 0;
    std::vector<uint64_t> FPRegs;
    std::map<uint64_t, uint16_t> FPScalarBytes;
    uint16_t FPReturnSize = 0;
    /// What the omitted recovery gives the calls to the body.
    size_t Parameters = 0;
    bool RecoveredVariadic = false;
    bool SourceParametersBound = false;
    SignatureChange Changed = SignatureChange::Parameters;
    /// The summaries the omitted recovery leaves at the body's entry.
    std::optional<int> EntryRegArity;
    std::optional<int> EntryTotalArity;
    std::optional<bool> EntryIsVariadic;
  };
  /// A conversion of a callee's lift.
  struct Conversion {
    /// The typed body, or null where the conversion fails or the body is too
    /// large to be a signature.
    std::shared_ptr<const MedFunc> Body;
    /// The call summaries the conversion read, under each key it read them
    /// under and the callee's own entry.
    std::vector<SummaryRead> Reads;
    /// Whether the entry-read summaries shape it: where a convention binds
    /// arguments or parameters from them, or Go's register ABI reads them.
    /// AArch64's publishes them for record proofs alone.
    bool EntryReads = true;
    /// An arm64 kernel source conversion may bind a verified SMCCC
    /// service. Its live-ins are not a machine call contract.
    bool KernelServiceInputs = false;
    /// What Body, Probes and Recoveries count against the memo's bound.
    size_t Bytes = 0;
    /// The forwarder probes of Body under different summaries, the one used
    /// last first; at most MaxProbes.
    std::vector<Probe> Probes;
    /// The recoveries of Body under different summaries, the one used last
    /// first; at most MaxProbes.
    std::vector<Recovery> Recoveries;
    /// What Body says of the calls to it, and the callees it calls: their
    /// entries in the order a run reads them, and the targets of its direct
    /// calls, one for each call.  Read where the memo keeps the body.
    std::optional<CalleeSummary> Summary;
    std::vector<va_t> CalleesRead;
    std::vector<va_t> DirectCallTargets;
    /// The callees whose bodies its source parameter reads take
    /// (sourcePrefixCallees), and what source stack preparation reads of it
    /// on an x64 COFF image (sourceStackScanOf).
    std::vector<va_t> SourcePrefixCallees;
    std::optional<SourceStackScan> SourceStack;
    /// Complete read-only leaf inputs proved from this conversion's original
    /// LowIR, as entry-SP offset and observed byte width. These inputs do not
    /// alter Body's machine calling convention.
    std::vector<std::pair<int64_t, uint16_t>> SourceStackInputs;
    /// Original blocks of a complete Win64 spill or stack-parameter
    /// candidate, retained under the same image and conversion identity as
    /// Body.
    std::shared_ptr<const std::vector<LowBlock>> SourceOriginalBlocks;
    /// Body as source preparation marks a candidate's stack accesses
    /// (prepareRecoveredSourceStackAccesses), with the stores it found
    /// overwritten; kept where a run first prepared it.  It reads only Body
    /// and the image, so every later run's preparation is the same.
    struct PreparedSource {
      MedFunc Body;
      std::set<const MedOp *> OverwrittenSpills;
      /// The readers of Body's values its source parameter reads consult
      /// (valueReadsOf), or null where it has none.
      std::shared_ptr<const MedValueReads> ValueReads;
    };
    std::shared_ptr<const PreparedSource> Prepared;
    /// What the image-wide solve gives the body, or null; it holds while
    /// the memo's Globals stamp does.
    std::shared_ptr<const GlobalSignature> Global;
    /// Whether \p Result's summaries read as they did for the conversion.
    bool readsHold(const PipelineResult &Result,
                   bool UseKernelServices = false) const;
  };
  /// The probes kept of each conversion's body.  The selections around a
  /// forwarder hold different summaries of its callees, and a callee many
  /// functions read is probed under many: with four kept, the second
  /// decompile of 300 ntoskrnl functions recovered 2265 callees again.
  static constexpr size_t MaxProbes =
      ::neverd::limits::pipeline::kPipelineCallAbiDetailMaxProbes;
  /// The conversions kept of each callee.  The selections around a callee
  /// call different sets of the imports it calls, whose summaries its
  /// conversion reads.
  static constexpr size_t MaxConversions =
      ::neverd::limits::pipeline::kPipelineCallAbiDetailMaxConversions;
  struct Callee {
    /// Bounded instruction preflight, valid for the memo's immutable image.
    std::optional<bool> IncomingStackCandidate;
    /// Whether the callee was lifted: BlockOps is then known.
    bool Lifted = false;
    /// The operations of each block of the lift, when the lift is complete
    /// and has no unsafe indirect branch; none otherwise.
    std::optional<std::vector<size_t>> BlockOps;
    /// The conversions read under different summaries, the one used last
    /// first; at most MaxConversions.
    std::vector<Conversion> Conversions;
    /// When the memo last handed the callee out (find).
    uint64_t LastUsed = 0;
    /// The conversion \p Result's summaries hold for, now the one used last;
    /// null where none does.
    const Conversion *conversionFor(const PipelineResult &Result,
                                    bool UseKernelServices = false);
  };
  /// The bodies the memo holds at most, counted by their blocks, operations
  /// and external operands (keep): bodies of a large image's every callee hold
  /// most of its MedIR.  A session's decompiles read the same callees again,
  /// so the memo holds what they read rather than evicting it for each one's
  /// new callees: 600 decompiles of 300 ntoskrnl functions read 3980 callees,
  /// 1.3 GB, which a cap of 512 MB evicted from the 48th on.  A replica's
  /// read-ahead fills three quarters of it, the more the larger it is: a
  /// share of the host's physical memory, between
  /// kPipelineCallAbiDetailMaxBytes and kPipelineCallAbiDetailMaxBytesCeiling.
  /// A session can opt into a smaller cache without changing other sessions.
  size_t maxBytes() const;
  /// Read of \p Img with \p Result's function-pointer variables; starts
  /// again when this was read of another image or with other variables.
  /// A selected kernel run can share its immutable code owner index.
  void adopt(const BinaryImage &Img, const PipelineResult &Result,
             std::shared_ptr<const ExecutableCodeOwnerIndex> Owners = {});
  /// A selection may create its inventory before or after this memo.
  /// Only the adopted image keeps a strong reference on the memo's behalf.
  std::weak_ptr<const ImageCallIndexes> InventoryCalls;
  std::shared_ptr<const ImageCallIndexes>
  callIndexes(const BinaryImage &Img) const;
  /// The conversion whose body \p Body is, where the memo holds it.
  Conversion *conversionOf(const MedFunc &Body);
  /// Keeps \p Kept as \p Holder's probe used last, where its probe used
  /// longest ago makes room past MaxProbes.
  void keepProbe(Conversion &Holder, Probe Kept);
  /// Keeps \p Kept as \p Holder's recovery used last, where its recovery
  /// used longest ago makes room past MaxProbes.
  Recovery &keepRecovery(Conversion &Holder, Recovery Kept);
  /// Keeps \p Kept as the second pass \p Into, one of \p Holder's
  /// recoveries, used last, where its pass used longest ago makes room past
  /// MaxProbes.
  void keepSecondPass(Conversion &Holder, Recovery &Into, SecondPass Kept);
  /// The reading of the callee at \p Entry, now the one used last.
  Callee *find(va_t Entry);
  /// Keeps \p Converted as \p Holder's conversion used last, where its
  /// conversion used longest ago makes room past MaxConversions.  Past
  /// maxBytes(), the bodies of the callees used longest ago go, \p Holder's
  /// aside, down to three quarters of it.
  const Conversion &keep(Callee &Holder, Conversion Converted);
  /// Keeps \p Kept as \p Holder's prepared source body, counted against
  /// maxBytes() until the conversion goes; the next keep makes room.
  void keepPrepared(Conversion &Holder,
                    std::shared_ptr<const Conversion::PreparedSource> Kept);
  /// Keeps \p Kept as what the image-wide solve gives \p Holder's body,
  /// counted against maxBytes() as keepPrepared counts.
  void keepGlobal(Conversion &Holder,
                  std::shared_ptr<const GlobalSignature> Kept);
  /// What the kept bodies count against maxBytes().
  size_t bytes() const { return Bytes; }
  /// The entries callee lifts know: the image's function symbols that are
  /// not boundary guesses and the run's known entries, read when the memo
  /// adopts the image.
  const std::set<va_t> &functionEntries() const { return FunctionEntries; }
  /// The function-pointer variables of the image the memo adopted
  /// (collectPointerVariableCallees), read when it adopts the image.
  const std::map<va_t, PointerVariableCallee> &pointerCallees() const {
    return Calls->pointerCallees();
  }
  /// The code owners of the image the memo adopted, indexed for the lifts of
  /// the callees read of it, where they first need them.  Like the analysis
  /// cache's, the index serves until the memo adopts another image or the
  /// cache is reset.
  const ExecutableCodeOwnerIndex &codeOwners();
  const ExecutableCodeOwnerIndex *existingCodeOwners() const {
    return CodeOwners.get();
  }
  /// The name of the function at each address an export or a symbol of the
  /// image the memo adopted names (imageFunctionNames), which the callee
  /// lifts take: getFunctionNameAt scans every export and symbol for each.
  /// Kept like codeOwners, and read again where the exports changed.
  const std::map<va_t, std::string> &functionNames();
  /// The absolute relocations of the image the memo adopted, indexed by
  /// target for the lifts of the callees read of it, kept like codeOwners.
  const detail::AbsoluteRelocationRootIndex &absoluteRelocationRoots();
  /// The same exact no-return names used by every supplemental signature
  /// lift of this image. Declarations remain owned by the ordinary pipeline.
  const libc::NoReturnTargetIndex &noReturnTargets();
  /// The addresses that name a runtime routine one intrinsic models in the
  /// image the memo adopted (runtimeRoutineCallsOf), read for the
  /// conversions of the callees read of it where they first need them, and
  /// kept until the memo adopts another image or the cache is reset.
  const std::map<va_t, Intrinsic> &runtimeRoutineCalls();
  /// The code addresses the relocated code pointers of the image the memo
  /// adopted hold (codePointerTargetsOf), kept like runtimeRoutineCalls.
  const std::vector<va_t> &codePointerTargets();
  /// The routines of the image the memo adopted that never return, by name
  /// and by proof, for the lifts of the callees read of it: a call to one
  /// ends the path it is on, as in a run's own lifts. Kept like codeOwners.
  // 注：noReturnTargets() 已在上方声明，此处仅补充 fork 的 prover 接口。
  const InternalNoReturnIndex &noReturnCallees();

  std::map<va_t, Callee> Callees;

  /// How many times adopt() started the memo again.
  uint64_t Adoptions = 0;
  /// What the kept bodies' Global signatures were solved under: the
  /// adoption they read and the prototypes that declare callees.  A run
  /// whose summaries declare others reads none of them.
  struct GlobalStamp {
    uint64_t Adoption = 0;
    SharedValue<std::set<va_t>> PrototypeArguments;
  };
  std::optional<GlobalStamp> Globals;
  /// The image-wide solve in progress, or null.
  std::shared_ptr<GlobalCalleeSolve> Solve;

private:
  const BinaryImage *Image = nullptr;
  const Symbol *SymbolData = nullptr;
  size_t SymbolCount = 0;
  // 融合：CallArgumentSources 沿用上游 SharedValue 包装（跨 run 共享、
  // 写时复制的调用摘要来源表）；KnownEntries 为补丁新增的已知函数入口
  // 集合，保留 fork 的 shared_ptr 形式以匹配其 bool 判空与 -> 访问用法。
  SharedValue<std::map<va_t, va_t>> CallArgumentSources;
  std::shared_ptr<const std::set<va_t>> KnownEntries;
  std::set<va_t> FunctionEntries;
  std::shared_ptr<const ImageCallIndexes> Calls;
  std::shared_ptr<const ExecutableCodeOwnerIndex> CodeOwners;
  std::shared_ptr<const detail::AbsoluteRelocationRootIndex>
      AbsoluteRelocationRoots;
  std::shared_ptr<const libc::NoReturnTargetIndex> NoReturnTargets;
  std::optional<std::map<va_t, Intrinsic>> RuntimeRoutineCalls;
  std::optional<std::vector<va_t>> CodePointerTargets;
  // 注：NoReturnTargets 成员已在上方声明；此处仅保留 fork 的 prover 成员。
  std::shared_ptr<const InternalNoReturnIndex> NoReturnCallees;
  size_t Limit;
  size_t Bytes = 0;
  uint64_t Clock = 0;
};

/// Carry the complete input facts read by call-signature recovery into a new
/// projection. Derived bodies and memo ownership remain the caller's choice.
void copyCallSignatureFacts(const PipelineResult &Source,
                            PipelineResult &Destination);

/// \p Source as source stack preparation reads a body it follows
/// (prepareRecoveredSourceStackAccesses): a copy with its stack accesses
/// marked, the spills found overwritten, and the readers of its values.  A
/// run's own complete body, with \p KeepPrologueSaves, keeps the prologue
/// saves its earlier phase proved.  An omitted callee's preparation reads
/// only its kept body and the image; the memo keeps it with the conversion.
std::shared_ptr<OmittedCalleeMemo::Conversion::PreparedSource>
prepareSourceStackBody(const MedFunc &Source, const BinaryImage &Image,
                       bool KeepPrologueSaves);

/// Refine source-only integer carriers whose complete uses forward pointers
/// to admitted imported declarations. Shared by HighC and LLVM-to-C; native
/// lifting and patching retain their independent machine type contracts.
void refineSourcePointerParameters(const BinaryImage &Image,
                                   PipelineResult &Result,
                                   const DebugContext *Debug);

/// Recover every call's arguments in \p Result, and the parameters each
/// forwarder passes straight through, from the setup its caller writes
/// before the call (recoverCallAbi).  Each callee's recovered signature
/// bounds its calls: its integer register and total argument counts, its
/// floating-point argument registers, its scalar floating-point return
/// width, its hidden indirect-result pointer, and whether it is variadic or
/// consumes a va_list.  A forwarder's signature grows from its callee's to a
/// fixed point first, so the order of the functions does not matter.  Reads
/// the types the functions have already been given (inferMedTypes).  Where
/// \p SourceParameterReads holds, a callee known to return one of its
/// arguments, as \p Dbg may state, gives its callers that argument's value.
void recoverModuleCallAbi(const BinaryImage &Img, PipelineResult &Result,
                          const std::map<va_t, std::string> &AllFuncNames,
                          bool SourceDeclarations = false,
                          bool SourceParameterReads = false,
                          const DebugContext *Dbg = nullptr,
                          llvm::ArrayRef<DeferredPairTail> PairTails = {});

/// The bodies of the callees a run of some functions leaves out, read for
/// their signatures as recoverModuleCallAbi reads them
/// (PipelineResult::OmittedCallees), which keeps them for it: a pass before
/// recovery that needs a callee's own facts reads the same bodies.  Those of
/// \p Floating are read too (OmittedCalleeBodies::FloatResults).
const OmittedCalleeBodies &
omittedCalleeBodies(const BinaryImage &Img, PipelineResult &Result,
                    bool SourceDeclarations, bool SourceParameterReads,
                    llvm::ArrayRef<va_t> Floating = {});

/// Confirm caller-observed return shapes in omitted local callees. Uses the
/// signature reader's complete lifts, conversion memo and work bounds; support
/// bodies never become output functions. Candidates with no proof are removed.
/// A target outside \p FirstWordObserved had only second-word readers, so an
/// argument register its body never writes supplies no field.
void confirmOmittedStructReturns(
    const BinaryImage &Image, const PipelineResult &Result,
    std::map<va_t, std::vector<MedReturnReg>> &Candidates,
    const std::set<va_t> &FirstWordObserved);

/// Read the signature bodies of \p Functions into
/// \p Summaries.CalleeSignatureMemo as a restricted run under \p Summaries'
/// call summaries reads them as omitted callees (recoverModuleCallAbi):
/// every lift, and the conversions of the bodies a signature can keep.
/// Stops, full, where the memo holds three quarters of its bound.
AnalysisCacheWarmup warmOmittedCallees(const BinaryImage &Img,
                                       const PipelineResult &Summaries,
                                       llvm::ArrayRef<va_t> Functions);

/// warmOmittedCallees, reading the next callees of \p Functions together on
/// the pipeline's workers as a run's signature read does (readAhead), and
/// converting every lift as that read does.
AnalysisCacheWarmup prefillOmittedCallees(const BinaryImage &Img,
                                          const PipelineResult &Summaries,
                                          llvm::ArrayRef<va_t> Functions);

/// The summaries a run's signature bodies give their callers, by entry, as
/// recoverModuleCallAbi gathers them before the forwarder probes.
struct CalleeSummaryMaps {
  std::map<va_t, int> RegArity;
  std::map<va_t, int> TotalArity;
  std::map<va_t, int> FPArity;
  std::map<va_t, std::vector<uint64_t>> FPRegs;
  std::map<va_t, std::map<uint64_t, uint16_t>> FPScalarBytes;
  std::map<va_t, uint16_t> FPReturnSize;
  std::map<va_t, bool> HasSret;
  std::map<va_t, bool> IsVariadic;
  std::set<va_t> VectorArguments;
  std::map<va_t, bool> ConsumesVaList;
  // The integer argument registers of each function that takes them in its
  // own order (MedFunc::IntegerArgumentRegisters).
  std::map<va_t, std::vector<uint64_t>> IntRegs;

  /// Notes what the body at \p Entry gives its callers.
  void note(va_t Entry, const OmittedCalleeMemo::CalleeSummary &Summary) {
    if (!Summary.IntegerArgumentRegisters.empty())
      IntRegs[Entry] = Summary.IntegerArgumentRegisters;
    ConsumesVaList[Entry] = Summary.ConsumesVaList;
    RegArity[Entry] = Summary.RegArity;
    TotalArity[Entry] = Summary.TotalArity;
    HasSret[Entry] = Summary.HasSret;
    IsVariadic[Entry] = Summary.IsVariadic;
    if (Summary.VectorArguments)
      VectorArguments.insert(Entry);
    FPArity[Entry] = Summary.FPArity;
    FPRegs[Entry] = Summary.FPRegs;
    FPScalarBytes[Entry] = Summary.FPScalarBytes;
    FPReturnSize[Entry] = Summary.FPReturnSize;
  }
};

/// Mark direct constant operands whose linked C parameter is a pointer.
/// A null Maps selects the already-bound SysV operands without CallInfos.
void bindKernelPointerArguments(const BinaryImage &Img, PipelineResult &Result,
                                const CalleeSummaryMaps *Maps);

/// A forwarder probe of \p Body as forwarder propagation probes a body
/// (propagateForwardedCallArities) under \p Shared's summaries, whose
/// register arities, total arities and variadic marks it reads from
/// \p RegArity, \p TotalArity and \p IsVariadic instead: the probe's
/// recovery writes those three at the body's entry.
OmittedCalleeMemo::ProbeSignature probeCalleeSignature(
    const MedFunc &Body, const BinaryImage &Img,
    const std::map<va_t, std::string> &Names, const CalleeSummaryMaps &Shared,
    std::map<va_t, int> &RegArity, std::map<va_t, int> &TotalArity,
    std::map<va_t, bool> &IsVariadic,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const std::set<va_t> &PrototypeArguments,
    const RelocationSymbolIndex &Relocations);

/// What forwarder propagation makes of \p Probe, a probe of the body at
/// \p Entry: the summaries the probe's recovery left at the entry, then
/// those the fixed point raises there.  Whether any grew.
bool applyCalleeProbe(va_t Entry,
                      const OmittedCalleeMemo::ProbeSignature &Probe,
                      CalleeSummaryMaps &Maps);

/// The omitted recovery of a copy of \p Body as recoverModuleCallAbi
/// recovers an omitted body under \p Shared's summaries, with the three it
/// writes at the entry in \p RegArity, \p TotalArity and \p IsVariadic:
/// what bounds and declares the calls to it, and those summaries it leaves,
/// into \p Into.
void recoverOmittedCallee(
    const MedFunc &Body, const BinaryImage &Img,
    const std::map<va_t, std::string> &Names, const CalleeSummaryMaps &Shared,
    std::map<va_t, int> &RegArity, std::map<va_t, int> &TotalArity,
    std::map<va_t, bool> &IsVariadic,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const std::set<va_t> &PrototypeArguments,
    const RelocationSymbolIndex &Relocations,
    OmittedCalleeMemo::GlobalSignature &Into);

/// Whether the image-wide solve of \p Summaries.CalleeSignatureMemo's kept
/// bodies (stepGlobalCalleeSignatures) applies to \p Img: an x64 COFF image
/// with a memo, while limits::pipeline::kPipelineCallAbiGlobalSignatures
/// holds.
bool solvesGlobalCalleeSignatures(const BinaryImage &Img,
                                  const PipelineResult &Summaries);

/// One step of the image-wide solve of \p Summaries.CalleeSignatureMemo's
/// kept bodies (PipelineCallAbiGlobal.cpp), probing or recovering at most
/// about \p Bodies of them; starts it where none is in progress.  Once it
/// is complete it gives each body it could probe and recover its Global
/// signature and stamps the memo.  True once complete; false while it has
/// more steps.  A memo another adoption started again, or summaries that
/// declare other callees, start it again.
bool stepGlobalCalleeSignatures(const BinaryImage &Img,
                                const PipelineResult &Summaries,
                                const std::map<va_t, std::string> &Names,
                                size_t Bodies);

/// Installs in \p Maps what the image-wide solve gives each of \p Omitted,
/// a run's omitted bodies whose memo conversions \p Holders are, where it
/// gives one and \p Result reads the summaries it was solved under.  Entries
/// in \p Skip keep the run's own summaries.  The signatures installed, by
/// body, or null.
std::vector<std::shared_ptr<const OmittedCalleeMemo::GlobalSignature>>
installGlobalCalleeSignatures(
    const OmittedCalleeMemo &Memo, const PipelineResult &Result,
    llvm::ArrayRef<std::shared_ptr<const MedFunc>> Omitted,
    llvm::ArrayRef<OmittedCalleeMemo::Conversion *> Holders,
    const std::set<va_t> &Skip, CalleeSummaryMaps &Maps);

/// Give each call in \p Result exactly its callee's parameters, as the LLVM
/// emitter does when it truncates a call to its callee's declaration: once
/// every signature is final, a register the caller set for something else,
/// still live at the call, is no argument of a callee that takes fewer.  (The
/// recovery keeps such a register while a forwarder's parameters may still
/// grow, and the LLVM route's escape checks see it there.)  A variadic callee
/// takes what its caller passes, parameters bound to a source declaration
/// need not count ABI positions, and an import's veneer, lifted like a
/// function, takes the import's arguments.
void matchCallsToCalleeSignatures(const BinaryImage &Img,
                                  PipelineResult &Result);

} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_PIPELINECALLABIDETAIL_H
