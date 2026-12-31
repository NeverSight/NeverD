//===- MedIR.h - Medium-level IR definitions ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Defines the medium-level IR: MedVar (SSA variables), MedOp (SSA
/// operations), MedBlock (basic blocks with phi nodes), and MedFunc
/// (function-level container with calling convention and type info).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDIR_H
#define NEVERD_IR_MED_MEDIR_H

#include "neverd/Common.h"
#include "neverd/ir/CallRegisterContract.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/FrameRegion.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/SourceCallTypeHint.h"
#include "neverd/ir/SourceFrameBytes.h"
#include "neverd/ir/SourceImageBytes.h"
#include "neverd/ir/SourceTypeHint.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/low/SourceClassGetterCall.h"
#include "neverd/ir/low/SourceRegisterCopy.h"

#include "llvm/ADT/SmallVector.h"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace neverd {

struct X86RegistrationCxxPhysicalFrame;
class X86RegistrationSEH4PhysicalFrame;

/// Sentinel RegOff for a stack-passed parameter (Kind==Param with no backing
/// register).  The emitter must not enter such a param into its register->arg
/// map; a stack parameter is wired to the body purely by its display name.
constexpr uint64_t kNoParamReg = ~0ULL;

struct MedVar {
  enum VarKind : uint8_t {
    Reg,
    Stack,
    Temp,
    Param,
    RetVal,
    Flag,
    Const,
    EHException,
    EHSelector,
    /// The exception code a Windows __except handler is entered with.  Each
    /// handler entry has its own value: SSAVer numbers the entries from 1 in
    /// address order and ConstVal holds the entry's address.
    SEHExceptionCode,
    /// A value the machine leaves unspecified, such as a volatile register
    /// when the unwinder enters an exception handler. It lowers to an
    /// explicit unknown rather than any variable's value.
    Unspecified
  };
  /// The id of every SEHExceptionCode value.  Value maps key a variable by
  /// id and version, so it must differ from the -1 of other synthetic values.
  static constexpr int SEHExceptionCodeId = -2;
  /// The id of every Unspecified value, distinct from the ids above.
  static constexpr int UnspecifiedId = -3;
  VarKind Kind = Temp;
  Arch TheArch = Arch::Unknown;
  int16_t RenameTag = -1;
  int Id = 0;
  int SSAVer = 0;
  uint16_t Size = 0;
  /// Occurrence-sensitive provenance copied from LowIR.  It is meaningful for
  /// Kind==Const and remains separate from the numeric value so scalar,
  /// incomplete-page, and complete-address occurrences cannot share a model.
  ConstantAddressProvenance Provenance = ConstantAddressProvenance::Unknown;
  uint64_t AddressOwnerVA = InvalidVA;

  union {
    int64_t StackOff = 0;
    uint64_t RegOff;
    uint64_t ConstVal;
  };

  bool operator==(const MedVar &O) const {
    if (Kind != O.Kind)
      return false;
    if (Kind == Const)
      return ConstVal == O.ConstVal && Size == O.Size &&
             Provenance == O.Provenance && AddressOwnerVA == O.AddressOwnerVA;
    return Id == O.Id && SSAVer == O.SSAVer;
  }
  bool operator!=(const MedVar &O) const { return !(*this == O); }

  bool isConst() const { return Kind == Const; }

  static MedVar makeUnspecified(uint16_t Sz, Arch A) {
    MedVar V;
    V.Kind = Unspecified;
    V.TheArch = A;
    V.Id = UnspecifiedId;
    V.Size = Sz;
    return V;
  }

  static MedVar makeConst(uint64_t Val, uint16_t Sz,
                          ConstantAddressProvenance AddressProvenance =
                              ConstantAddressProvenance::Unknown,
                          uint64_t AddressOwner = InvalidVA) {
    MedVar V;
    V.Kind = Const;
    V.Id = -1;
    V.Size = Sz;
    V.ConstVal = Val;
    V.Provenance = AddressProvenance;
    V.AddressOwnerVA = AddressOwner;
    return V;
  }

  std::string display() const;
};

/// Selector identity resolved after Low-to-Med SSA and propagation.  Backends
/// consume this plan instead of rediscovering a value from physical register
/// numbers or by rescanning a mutable MedIR DAG.
struct MedSwitchSelectorPlan {
  enum class Kind : uint8_t { Direct, SelectOffset, EdgeMerged };

  Kind PlanKind = Kind::Direct;
  /// Direct selector, or byte-coordinate index for SelectOffset.
  MedVar Selector = {};
  /// Canonical table-selection condition for SelectOffset.
  MedVar Condition = {};
  uint64_t TrueOffset = 0;
  uint64_t FalseOffset = 0;
  uint16_t ResultSize = 0;
  /// One exact selector per direct predecessor of the shared dispatch block.
  /// Backends may materialize this edge merge without rediscovering values
  /// from physical register numbers or target-spill address heuristics.
  std::vector<std::pair<int, MedVar>> EdgeSelectors;
};

/// Post-SSA binding of a relocation-authenticated scalar address model.
/// Backends compare the complete MedVar identity; a rewritten, deleted, or
/// lane-changed defining operation therefore cannot inherit the certificate.
struct MedScalarAddressModel {
  RelocatedInstructionScalarModelOccurrence::ModelKind Model =
      RelocatedInstructionScalarModelOccurrence::ModelKind::I386ELFGOTBaseZero;
  MedVar Value = {};
};

/// Post-SSA binding of a CFG-authenticated i386 `call $+5; pop reg` result.
/// The value is a raw architectural PC used in PIC arithmetic, not permission
/// to reinterpret another numerically equal value as an address.
struct MedI386GetPcModel {
  /// Exact surviving architectural COPY output.  This is the only operation
  /// the emitter may replace with the authenticated raw PC.
  MedVar Output = {};
  /// Exact COPY input carrying the POP LOAD result.  Med copy propagation may
  /// route later PIC arithmetic through this SSA value instead of Output.
  MedVar Value = {};
  uint32_t PCValue = 0;
};

/// Post-rewrite binding of one LowIR Windows C++ continuation RETURN.  The
/// source pair survives for auditing, while BlockId and ReturnValue name the
/// exact final MedIR occurrence after CFG simplification, SSA, and propagation.
struct MedCxxContinuationExitEvidence {
  va_t ReturnAddr = InvalidVA;
  int ReturnSeq = -1;
  int BlockId = -1;
  MedVar ReturnValue = {};
  std::vector<va_t> Targets;
  bool Complete = false;

  std::optional<va_t> uniqueTarget() const {
    if (!Complete || Targets.size() != 1)
      return std::nullopt;
    return Targets.front();
  }
};

struct PhiNode {
  MedVar Output;
  std::vector<std::pair<int, MedVar>> Args;
  /// The value the PHI takes when its block is entered by the exception
  /// dispatcher rather than from a predecessor: an SEH handler block that is
  /// also an ordinary join receives the exception code this way.
  std::optional<MedVar> ExceptionalEntry;
};

/// One ABI register of a small aggregate return, in aggregate-field order.
/// SysV x86-64 uses RAX/RDX or XMM0/XMM1; AArch64 uses X0/X1 or an HFA in
/// V0..V3. The field width is the scalar payload, not its enclosing vector.
struct MedReturnReg {
  uint64_t RegOff = 0;
  uint16_t Size = 0;
  bool IsFP = false;
};

/// A result a Go stack-ABI function leaves in its caller's frame: \ref Size
/// bytes, \ref Offset bytes past the first word of its arguments.
struct MedGoStackResult {
  uint32_t Offset = 0;
  uint16_t Size = 0;

  bool operator==(const MedGoStackResult &) const = default;
};

struct MedOp {
  enum class RegistrationRootKind : uint8_t {
    None,
    EstablishedFramePointer,
    CallbackStackPointer,
    RestoredStackPointer,
    /// Runtime establisher and restored ESP of a separately aligned frame.
    /// Their non-affine coordinates come from the checked LowIR contract.
    RealignedFramePointer,
    RealignedRestoredStackPointer,
    /// Runtime EBP below source EBP in a checked fixed C++ frame.
    DisplacedFramePointer,
    /// ESP restored into a suspended catch invocation by a nested catchret.
    RestoredCallbackStackPointer,
    /// Runtime EBP where the decompile view read the function's prologue to put
    /// it: RegistrationStackOffset is its distance from the entry stack
    /// pointer.
    DisplayFramePointer,
  };
  NdOp Opcode = NdOp::NOP;
  NdMemoryOrdering MemoryOrdering = NdMemoryOrdering::None;
  NdMemoryAddressSpace MemoryAddressSpace = NdMemoryAddressSpace::Default;
  MedVar Output = {};
  /// Values defined by a multi-result intrinsic besides its primary Output.
  /// LowIR writes these through following COPY/sub-register operations; keep
  /// the definition on the intrinsic so SSA does not invent a live-in value
  /// when those transport operations are later propagated away.
  std::vector<MedVar> IntrinsicOutputs;
  // Unary and binary operations keep their inputs inline. Larger operations
  // and source-bound calls grow through addInput, retaining every operand.
  static constexpr unsigned InlineInputs = 2;
  using InputStorage = llvm::SmallVector<MedVar, InlineInputs>;
  InputStorage Inputs = InputStorage(InlineInputs);
  uint8_t NumInputs = 0;
  va_t Addr = 0;
  /// Sequence number of the original LowOp.  Synthetic MedOps keep -1, so a
  /// public Low occurrence can be rebound only to its exact surviving op after
  /// all SSA/fixup/propagation passes have completed.
  int OriginSeq = -1;
  /// An implicit runtime entry definition proved by SSA's x86 registration
  /// frame owner. Keep it as a definition: substituting its ordinary incoming
  /// register would lose the callback's distinct ABI context.
  RegistrationRootKind RegistrationRoot = RegistrationRootKind::None;
  /// For a proven C++ continuation, ESP is this signed offset from the
  /// established source EBP or the proved suspended callback entry ESP.
  /// Other registration root kinds keep zero.
  int32_t RegistrationStackOffset = 0;
  uint32_t CallSiteId = 0;
  std::shared_ptr<const SourceCallTypeHint> SourceCallHint;
  /// RETURN's final input is the separately published Swift error value.
  /// Only source-call lowering may establish this transport before SSA.
  bool HasSourceErrorResult = false;
  bool Dead = false;
  /// Source views only: this STORE saves a callee-saved register's entry
  /// value into prologue storage, or a scalar into scratch bytes
  /// proved unobserved before overwrite/return (markSourceStackAccesses), or
  /// a scratch register's undefined incoming value into frame bytes nothing
  /// reads as that value (markUndefinedScratchStores).
  /// Source emitters leave it out. Binary lifting and patching never set it.
  bool PrologueSave = false;
  /// Source views only: this LOAD reads the return address the call pushed,
  /// in a function that never overwrites it (markReturnAddressReads).
  bool ReturnAddressRead = false;
  /// This access counts as such, beyond the value it moves: a LOAD that
  /// re-observes a machine word on a guarded path, a LOAD whose value nobody
  /// reads but which may fault where the program notices, and the STORE of a
  /// touch, which writes back what it read (MedProbingLoads.h), or both
  /// halves of a bit update that could shrink to a byte. Keep every
  /// occurrence without adding an atomic ordering or alignment.
  bool SourceObserved = false;
  /// Source views only: a neutral atomic transaction whose unread old value
  /// permits addressing the compiled function's real CALL return slot.
  /// The complete access lies within that slot, at this byte offset. The
  /// transaction stays observable; this never authorizes its removal.
  std::optional<uint16_t> SourceReturnSlotOffset;
  bool PreservesCallerSaved = false;
  /// Which registers this call keeps where that is not the platform
  /// convention's (CallRegisterContract, decided by callRegisterContractOf).
  CallRegisterContract RegisterContract = CallRegisterContract::Platform;
  /// Register families changed by a direct call to an i386 finally body
  /// with no proved value on normal return. Source projection only.
  uint8_t FinallyClobberedGPRs = 0;
  /// GPR families (see CallRegisterEffects.h) the direct callee provably
  /// never writes, so SSA keeps their pre-call values across this call.
  uint32_t CallPreservedGPRs = 0;
  /// Win64 register arguments the direct callee reads (RCX, RDX, R8, R9 in
  /// order), published as Inputs[1..N]; -1 when the callee is unsummarized.
  int8_t CalleeRegisterArgs = -1;
  /// Fixed scalar prefix of a checked header variadic call, or -1.
  /// Its explicit register operands and recovered stack tail remain open.
  int8_t CalleeVariadicFrom = -1;
  /// Fixed register prefix of a summarized variadic call with independent
  /// vector arguments. This is an ABI summary, not a checked header type.
  int8_t CalleeVariadicRegisterFrom = -1;
  /// The vector argument registers the summarized callee reads, published
  /// after the register arguments as Inputs[1 + CalleeRegisterArgs..]; -1
  /// when the convention publishes none.
  int8_t CalleeVectorArgs = -1;
  /// First operand carrying a checked callee's incoming x87 argument, or
  /// zero when there is none. Internal consumers append it after ordinary
  /// arguments; CRT stack calls use only their explicit x87 arguments.
  uint8_t X87ArgumentInput = 0;
  /// Number of x87 arguments beginning at X87ArgumentInput for a native CRT
  /// import, or zero for the internal integer-returning consumer contract.
  uint8_t X87ImportArguments = 0;
  /// Physical slots whose retained payload the checked consumer may change:
  /// its argument and its temporary stack space. Other ST values survive.
  uint8_t X87ClobberedSlots = 0;
  /// The vector register count the call's own setup loads for a variadic
  /// callee (CallArgumentConvention::VariadicVectorCountRegister), -1 where
  /// it loads no constant one, or NoVectorCount where some way into a direct
  /// call leaves in that register a value no compiler knew that no test on
  /// the way pins (LowByteConstantsAtCalls::holdsRunTimeValue): no count, so
  /// a callee of fixed arity.
  int8_t VariadicVectorCount = -1;
  static constexpr int8_t NoVectorCount = -2;
  /// Where a positional convention passes a floating argument in its slot's
  /// vector register instead: bit K for register argument K, Inputs[1 + K].
  uint8_t CalleeVectorSlots = 0;
  /// The inputs after the target are every argument the call passes, in the
  /// source's order (a FormattedCall). Bit K of ExactFloatInputs marks
  /// Inputs[1 + K] as the bits of a floating one.
  bool ExactArguments = false;
  uint64_t ExactFloatInputs = 0;
  /// For exact or source-bound arguments, bit K marks Inputs[1 + K] as
  /// a pointer. The index is a physical input, not a logical parameter.
  uint64_t ExactPointerInputs = 0;
  /// The bytes of each of those whole vector registers the callee reads:
  /// four bits per argument, or per slot, in four-byte units (1 float, 2
  /// double, 4 all).
  uint32_t CalleeVectorArgWidths = 0;
  /// The proven scalar FP result width. A complete header signature also
  /// binds the explicit FP inputs. Zero means no scalar result contract.
  uint16_t CalleeFloatReturnBytes = 0;
  /// The established aggregate return contract for this packed temporary.
  /// Keep it after dead field extracts disappear, independently of whether
  /// the callee's definition belongs to the current selection. Populated by
  /// register-return modeling; never inferred from a C emitter's live uses.
  std::shared_ptr<const std::vector<MedReturnReg>> RegisterReturnFields;
  /// Complete mixed header operands, bound in source order before SSA.
  std::shared_ptr<const FloatingCallArguments> ScalarCallSignature;
  /// Complete fixed integer/pointer operands bound before SSA, including
  /// exact-width loads of the outgoing stack arguments at the call site.
  std::shared_ptr<const FixedIntegerCallArguments> IntegerCallSignature;
  /// The bytes the callee reads of input \p Input, a vector argument, or 0.
  uint16_t vectorArgumentWidth(unsigned Input) const {
    if (ScalarCallSignature && Input > 0 &&
        Input <= ScalarCallSignature->Scalars.size()) {
      const auto &Parameter = ScalarCallSignature->Scalars[Input - 1];
      return Parameter.Kind == SourceABICarrierKind::FloatingRegister
                 ? Parameter.Bytes
                 : 0;
    }
    if (CalleeVectorSlots) {
      const unsigned Slot = Input - 1;
      if (Input == 0 || Slot >= 8 || !((CalleeVectorSlots >> Slot) & 1))
        return 0;
      return static_cast<uint16_t>(
          ((CalleeVectorArgWidths >> (4 * Slot)) & 0xF) * 4);
    }
    if (CalleeVectorArgs <= 0 || CalleeRegisterArgs < 0 ||
        Input < 1u + CalleeRegisterArgs ||
        Input >= 1u + CalleeRegisterArgs + CalleeVectorArgs)
      return 0;
    const unsigned K = Input - 1 - CalleeRegisterArgs;
    return static_cast<uint16_t>(((CalleeVectorArgWidths >> (4 * K)) & 0xF) *
                                 4);
  }
  /// Positional arguments implied by the incoming stack slots that same
  /// summarized callee reads (0 when it reads none); -1 when unbounded.
  int8_t CalleeStackArgs = -1;
  /// The source instruction is a proven no-return call or AArch64 BRK.
  /// Consumers use this control provenance even when the name or immediate
  /// alone cannot establish the effect.
  bool DoesNotReturn = false;

  /// This CALL/INDIR_CALL or its paired RETURN comes from an independently
  /// classified native tail transfer. It does not write the native link word.
  /// Preserve the LowIR control provenance; a call followed by a return alone
  /// is not sufficient evidence.
  bool IsTailCall = false;

  /// Bit K marks an integer register updated for this indirect call, with a
  /// value available in every position through K on every incoming path.
  /// This guides the search for a reaching definition, never a callee bound.
  uint8_t IndirectArgumentUpdates = 0;

  /// The first integer slot after the prefix left clobbered on some
  /// path to an untyped indirect call. Zero if no such suffix is proven.
  uint8_t IndirectArgumentGap = 0;

  /// Local setup of the four shared Win64 slots, in the same four-byte
  /// units as CalleeVectorArgWidths. This only selects a carrier. It
  /// establishes neither an argument count nor a callee signature.
  uint16_t IndirectVectorSetup = 0;

  uint16_t indirectVectorBytes(unsigned Slot) const {
    if (Slot >= sizeof(IndirectVectorSetup) * 2)
      return 0;
    return ((IndirectVectorSetup >> (4 * Slot)) & 0xF) * sizeof(float);
  }

  void addInput(MedVar V) {
    if (NumInputs < 65) {
      if (NumInputs == Inputs.size())
        Inputs.push_back(V);
      else
        Inputs[NumInputs] = V;
      ++NumInputs;
    }
  }
};

enum class CallingConv : uint8_t {
  SysV_AMD64,
  Win64,
  CDECL,
  ARM_AAPCS,
  Unknown,
  MIPS_O32,
  MIPS_N64,
  MIPS_N32,
  /// EABI with 64-bit registers, as the R5900's code is built.
  MIPS_EABI64,
};

enum class MedBlockRole : uint8_t {
  Machine,
  /// Shares the guard's extent and executes only when its guard permits it.
  PredicatedEffect,
  /// Runs once before the machine loop header at the function's entry address.
  EntryPreheader,
  /// A guest branch to the entry address re-enters this machine block.
  EntryLoopHeader,
  /// Where the exception runtime resumes the function for a termination
  /// handler's own local unwind (splitSEHHandlerResumes): nothing else enters
  /// it, it holds no instruction, and its one successor is the block the
  /// unwind names.  What it defines is what the runtime leaves.
  HandlerResume,
};

struct MedBlock {
  int Id = -1;
  MedBlockRole Role = MedBlockRole::Machine;
  /// Original half-open machine-code extent.  This survives lifting so
  /// address-based metadata (notably Windows EH regions) never has to infer a
  /// block boundary from an instruction name or from a possibly empty Op list.
  va_t StartAddr = 0;
  va_t EndAddr = 0;
  std::vector<PhiNode> Phis;
  std::vector<MedOp> Ops;
  std::vector<int> Succs;
  std::vector<int> Preds;
  std::vector<ExceptionalEdge> ExceptionalSuccs;
  std::vector<ExceptionalEdge> ExceptionalPreds;

  bool isFunctionEntry(va_t Address) const {
    return Role == MedBlockRole::EntryPreheader ||
           (Role == MedBlockRole::Machine && StartAddr == Address);
  }
  /// Whether the exception runtime enters the block, so that registers no
  /// instruction set hold what it leaves in them.
  bool isRuntimeEntry() const {
    return Role == MedBlockRole::HandlerResume || !ExceptionalPreds.empty();
  }
};

struct MedTypedParam {
  std::string Name;
  TypeRef Type;
};

/// Declaration-quality evidence about whether a function returns a semantic
/// value.  This is deliberately independent of MedFunc::ReturnType: the type
/// pass must choose a backend type even when it only sees a stale ABI return
/// register, so that heuristic type is not proof that a source-level value is
/// returned.  Only an authenticated declaration or an explicit semantic model
/// may publish a concrete return contract; absence of either stays Unknown.
enum class MedReturnValueEvidence : uint8_t {
  Unknown,
  ReturnsNoValue,
  /// A semantic value exists, but its ABI carrier class is not authenticated.
  /// This can justify only potential ownership flow.
  ReturnsValue,
  ReturnsPointer,
  ReturnsInteger,
  ReturnsFloatingPoint,
  ReturnsAggregate,
};

/// An SSA value implicitly defined by a particular call because its physical
/// register is caller-saved.
struct MedCallClobber {
  MedVar Value;
  uint32_t CallSiteId = 0;
  /// Pre-call value supplying the preserved low prefix.  Empty when the whole
  /// register view is caller-saved.
  MedVar PreservedInput = {};
  uint16_t PreservedPrefixSize = 0;
};

/// A callee-input observation proof bound to one original direct call.
/// Rewriting its target or occurrence invalidates this source-only evidence.
struct MedCallUnreadRegisters {
  va_t Target = InvalidVA;
  va_t Instruction = InvalidVA;
  int OriginSeq = -1;
  uint32_t Families = 0;
};

/// A source LOAD, by its original occurrence, that may read the return
/// address a physical CALL pushed into bytes the C frame does not model
/// (validateSourceCallReturnReads). Whether the function observes its value
/// is decided once call arguments and returns are settled.
struct MedCallReturnRead {
  va_t Load = InvalidVA;
  int OriginSeq = -1;
  std::string Diagnostic;
};

/// Caller-observed AArch64 direct-call return fields that include implicit
/// clobbers.  Whole-program recovery validates these against the callee before
/// materializing a multi-register return.
struct MedStructReturnCandidate {
  uint32_t CallSiteId = 0;
  std::vector<MedVar> Fields;
  /// At least one field was proposed to complete an observed register prefix.
  /// An untouched register is then caller residue, not a returned argument:
  /// the callee must explicitly define every field on every return path.
  bool HasUnobservedFields = false;
};

struct MedTypedLocal {
  std::string Name;
  TypeRef Type;
  int64_t StackOff = 0;
};

struct MedCallInfo {
  int BlockId = -1;
  int OpIdx = -1;
  va_t TargetAddr = 0;
  std::string TargetName;
  std::vector<MedVar> Args;
  std::shared_ptr<const SourceCallTypeHint> SourceCallHint;
  /// An omitted callee's complete, unchanged scalar C projection. This keeps
  /// low FP lanes and the explicit trailing result-buffer parameter when the
  /// body is absent. It is not an authenticated native source ABI.
  TypeRef SourceCalleeType;
  bool IsIndirect = false;
  /// Number of named arguments before a variadic tail. The target convention
  /// decides whether unnamed values continue in registers or use the stack;
  /// this count alone establishes neither their types nor their total arity.
  /// -1 means no recovered variadic prefix.
  int VarArgFixedCount = -1;
  /// Args passes the register arguments in the callee's own register order
  /// (MedFunc::IntegerArgumentRegisters), not the convention's.
  bool ArgumentsInCalleeRegisterOrder = false;
  /// A fixed external declaration bounded Args during ABI recovery. Source
  /// lowering must retain that list, including an empty one, rather than
  /// append scratch registers or rescan it as an unknown indirect call.
  /// This describes argument recovery, not the callee's memory effects.
  bool ArgumentsFromPrototype = false;
  /// The callee's own body, a declaration or a protocol says how many words
  /// this call passes on the stack: each stack argument in Args is one.
  /// Elsewhere they are what the caller stored where a callee would look for
  /// arguments, and such a word may be a local's.
  bool StackArgumentsCounted = false;
  /// Low bytes read per argument, e.g. a floating scalar in a vector
  /// register (MedFunc::FPParamScalarBytes) or a promoted int in an
  /// AAPCS64 variadic slot. Zero or no entry means the whole argument.
  std::vector<uint16_t> ArgReadBytes;
  /// Counts of the independent integer and floating register runs in Args;
  /// remaining arguments are stack-passed. -1 means no bank proof, including
  /// positional calls whose register bank varies between arguments.
  int IntegerRegisterArgCount = -1;
  int FloatingRegisterArgCount = -1;
  /// Where each stack-passed value after those register runs was stored: its
  /// byte offset from the first stack argument, in Args order, with the ABI's
  /// stack slot size. A value narrower than its slot leaves the rest of the
  /// slot as padding (`mov [rsp], r11d` passes an int in an eight-byte slot).
  /// Empty when a value's place is not known.
  std::vector<int64_t> StackArgumentOffsets;
  /// The position where call-ABI recovery ended an indirect call's register
  /// arguments because the register there only holds the call's target
  /// (`ldr r0, [r0, #24]; blx r0`); no other layer extends them past it.
  /// -1 when recovery ended them elsewhere.
  int TargetRegisterArgIdx = -1;
  /// The position where call-ABI recovery ended a call's register arguments
  /// because the register there holds, on every way into the call, only
  /// what earlier calls left in it (gawk's `(*vp->assign)()` after a join of
  /// two calls, with RDX loaded for a store); no other layer extends them
  /// past it.  -1 when recovery ended them elsewhere.
  int LeftoverRegisterArgIdx = -1;
  /// Where call-ABI recovery filled the integer argument registers of a
  /// System V variadic routine that saves its vector registers
  /// (MedFunc::takesVectorArgumentRegisters) past those its caller set: the
  /// index in Args of the first one it filled with zero, -1 where it filled
  /// none.  The routine takes each of those registers as a parameter, so a
  /// call of it by its parameters passes them in turn; a C call of its `...`
  /// passes each later argument in a register of that argument's type, and
  /// none of these.
  int ZeroFilledIntegerArg = -1;
  uint16_t StackArgumentSlotBytes = 0;
  /// The last argument is the storage the call hands its callee for a result
  /// returned in memory, in the indirect result location register (AArch64
  /// X8), which a translated callee takes as its last parameter
  /// (detectIndirectResultParam): a native callee takes it in that register.
  bool IndirectResultArgument = false;
  /// The caller uses its stack address in an argument register. ABI
  /// recovery has separated the registers which write outgoing words from
  /// a receiver pointing at initialized locals. Keep that choice of Args
  /// even when the pointed-to function has no declaration.
  bool StackAddressSetup = false;
};

/// A same-frame Windows local unwind (`_local_unwind(EstablisherFrame, T)`)
/// that LowToMed replaced by its effect: a call of each termination handler
/// the unwind runs, with the abnormal-termination flag set and this frame's
/// EstablisherFrame, innermost first, then a jump to T.  The calls keep the
/// runtime call's instruction address, so HighIR can find them and run a
/// handler through its filled `__finally` clause instead (SEHFinallyBodies.h).
struct MedSEHLocalUnwindExit {
  struct Handler {
    /// The termination handler's entry.
    va_t Entry = InvalidVA;
    /// The scope it terminates, as an index of the SEH scope table.
    uint32_t ScopeIndex = 0;
    bool operator==(const Handler &) const = default;
  };
  /// The address of the runtime call this exit replaces, and its LowIR
  /// operation sequence.
  va_t CallAddr = InvalidVA;
  int CallSeq = -1;
  /// Where the unwind resumes, in this function.
  va_t Target = InvalidVA;
  /// The frame the call passed, relative to the entry stack pointer.
  int64_t TargetFrame = 0;
  /// Nothing else enters Target: no other code of the function, no handler
  /// or funclet nested in it and no relocation names it, and every certified
  /// call to it is an exit.  It is then no independent root: proofs over the
  /// decoded CFG enter it from these exits (LowSEHLocalUnwindExitSource).
  bool OwnsTarget = false;
  /// The handlers the unwind calls, innermost first.
  std::vector<Handler> Handlers;
  bool operator==(const MedSEHLocalUnwindExit &) const = default;
};

/// A parent's value of one callee-saved register throughout the protected
/// ranges a termination handler ends, in a form no later pass renames or
/// removes: a fixed offset from the entry stack pointer, the register an
/// incoming argument arrives in, or a constant.
struct SEHFuncletRegisterValue {
  enum class Kind : uint8_t {
    EntryStackOffset,
    EntryArgument,
    /// What a callee-saved register held when the function was entered, which
    /// C can only print as the unknown register it is.
    EntryRegister,
    Constant
  };
  Kind ValueKind = Kind::Constant;
  /// EntryStackOffset: bytes from the entry stack pointer. EntryArgument:
  /// byte displacement from that input (a nested ARM source handler may
  /// inherit a register the outer callback computes from its frame input).
  int64_t Offset = 0;
  /// EntryArgument, EntryRegister: the register's offset.
  uint64_t RegOff = 0;
  /// Constant: the register's bits, and the address they name if any.
  uint64_t Value = 0;
  ConstantAddressProvenance Provenance = ConstantAddressProvenance::Unknown;
  uint64_t AddressOwnerVA = InvalidVA;
  bool operator==(const SEHFuncletRegisterValue &) const = default;
};

struct MedFunc {
  /// Physical Q/P/FFR restore with an architectural register-file result.
  std::shared_ptr<const std::string> AArch64SVEContextRestore;
  /// Display observations of the original machine bytes; never rewrite facts.
  std::vector<SourceFrameBytes> FrameBytes;
  SourceImageByteObservations ImageBytes;
  bool AnalystStackFrame = false;
  bool AnalysisOnly = false;
  /// Distance below incoming SP to the parent base used by Microsoft C++
  /// callbacks (R7 on Thumb, X19 on guarded ARM64). The source view must
  /// prove the frame and any cookie helper pair before setting it.
  uint32_t ArmCxxLocalBytes = 0;
  va_t Entry = 0;
  uint64_t OriginalSize = 0;
  std::string Name;
  std::string DebugName;
  std::string SourceFile;
  uint32_t SourceLine = 0;
  std::vector<MedBlock> Blocks;
  std::vector<MedVar> Params;
  std::vector<MedVar> Locals;
  /// Exact SSA values implicitly defined by CALL/INDIR_CALL for caller-saved
  /// registers not represented by the call's explicit return value.
  std::vector<MedCallClobber> CallClobbers;
  /// Original call-site id -> checked unobserved incoming GPR families.
  std::map<uint32_t, MedCallUnreadRegisters> CallUnreadRegisters;
  /// Source loads of CALL return slots awaiting the settled observation proof
  /// (validateObservedCallReturnReads).
  std::vector<MedCallReturnRead> CallReturnReads;
  std::vector<MedStructReturnCandidate> StructReturnCandidates;
  SourceRegisterCopies RegisterCopyProjections;
  SourceClassGetterCalls ClassGetterCallFacts;
  CallingConv CC = CallingConv::Unknown;
  /// Source x86 return cleanup, retained independently of inferred signatures.
  int CalleePopBytes = 0;
  /// Source and preserved callees have a checked caller-cleanup stack contract.
  bool RegistrationCallerCleanupABIComplete = false;
  /// Checked C++ parent return cleanup and preserved call/frame closure.
  /// Runtime catch returns are excluded from this physical entry contract.
  std::optional<uint16_t> RegistrationCxxEntryPopBytes;
  /// Checked SEH parent return cleanup, separate from filter/finally returns.
  /// A nonzero count additionally requires an exact stdcall entry projection.
  std::optional<uint16_t> RegistrationSEHEntryPopBytes;
  /// Bytes reserved below and above the synthetic entry stack pointer.
  int64_t FrameSize = 0;
  int64_t FrameHeadroom = 0;
  /// Which of them hold objects, for a source view, which needs no others
  /// (settleFrameRegions).
  FrameRegions ObjectRegions;

  TypeRef ReturnType;
  /// The MIPS scalar entry declaration supplies the integer return width and
  /// signedness. An inferred ReturnType cannot select ABI extension attributes.
  bool HasDeclaredMIPSIntegerResult = false;

  /// Source projection only; never an authenticated semantic return contract.
  std::optional<SourceFunctionTypeHint> SourceTypeHint;
  /// Static scans must check the loader bindings before using this return.
  bool UsesStaticAllocatorBinding = false;
  bool PreservesStaticAllocationBindings = false;
  /// Internal bookkeeping: Param operands already use source declaration
  /// indices, rather than generic ABI register / pointer-sized stack slots.
  bool SourceParametersBound = false;
  /// The register parameters are exactly the ones a contract proves (a Go
  /// function's stack-growth spills, LowToMedConverter::GoArgumentSpillReads):
  /// call recovery promotes no register the function passes on beyond them,
  /// and forwarder propagation raises no arity of it.
  bool ExactRegisterParameters = false;
  /// The function only hands the arguments it is entered with on to a
  /// routine one of them names, as the call-register solve decided for the
  /// whole image (argumentForwarders): its callers pass what they set for
  /// that routine, so its one call passes its parameters through
  /// (forwardsIndirectly).
  bool ForwardsArguments = false;
  /// Number of register words before a proven i386 Linux stack suffix
  /// that starts early because a complete pair or record did not fit.
  std::optional<uint8_t> I386Regparm;
  /// Win64 positional slots whose whole incoming integer register the LowIR
  /// summary reads. A later stack store alone cannot add a word that this
  /// function's callers had no reason to pass.
  uint8_t Win64EntryWordReads = 0;
  /// The most integer argument registers the function takes, in its order,
  /// where its metadata bounds them (goRegisterArgumentBound), or -1: no
  /// register past them is a parameter, read, passed on or raised.
  int MaxRegisterArguments = -1;
  /// Every argument arrives on the stack, from the word after the return
  /// address, and no register carries one: Go code before Go's internal ABI
  /// (goTakesStackArguments).  integerArgumentLayoutOf gives its layout.
  bool StackArgumentsOnly = false;
  /// This source projection passes or receives Go stack result storage.
  /// Register argument recovery must restore those explicit buffer calls.
  bool GoStackResultBuffer = false;
  /// The results a Go stack-ABI function stores in its caller's frame, in
  /// the order of the result registers of Go's internal ABI, which each of
  /// its returns hands them back in (materializeGoStackResults): the stack
  /// ABI returns nothing in a register, so C takes them as the function's
  /// value, or its record where there are several.
  std::vector<MedGoStackResult> GoStackResults;
  /// The function begins with Go's stack check (goStackGrowth): it runs on a
  /// goroutine's stack, where Go code calls nothing but Go code.  Code of
  /// another language runs on the system stack, which assembly that has no
  /// such check switches to.
  bool ChecksGoStack = false;
  /// The function keeps every register for the code it interrupts, as an
  /// AVR interrupt handler does: a save of any register is a save.
  bool PreservesAllRegisters = false;

  /// Trusted return-value evidence for consumers that need declaration
  /// semantics rather than a code-generation type.  Debug providers remain
  /// queryable separately, so ordinary lifting leaves this Unknown.
  MedReturnValueEvidence ReturnValueEvidence = MedReturnValueEvidence::Unknown;

  /// A small struct returned by value across multiple registers (x86-64 SysV
  /// eightbytes / AArch64 HFA): when non-empty the function returns an LLVM
  /// aggregate built from these registers (in this order) so the backend's ABI
  /// lowering places each field in the correct return register.  Empty for the
  /// ordinary single-register / sret return paths.  Populated in the pipeline
  /// from the caller-side struct-return remodel (modelCallStructReturn).
  std::vector<MedReturnReg> MultiReturn;
  /// The second field of a two-field MultiReturn whose first is an integer
  /// is read by no caller where a return leaves its register as the function
  /// was entered, where no parameter arrives, or as a call left it
  /// (proveUnsetRecordFieldsUnread): those returns may give it any value, and
  /// both routes give it zero (unreadUnsetValuesOf).
  bool UnsetRecordFieldsUnread = false;
  /// Each RETURN explicitly uses the machine words of an independently placed
  /// MIPS record in MultiReturn order. Its natural C object is rebuilt later.
  bool ExplicitMIPSRecordResult = false;

  /// The function returns the whole vector its FP return register holds (a
  /// `__m128`, a NEON vector, x86-64's `{float, float}` packed in one
  /// register), typed Float(16): its bits, not a scalar float.
  bool ReturnsVectorRegister = false;
  /// Callers read the integer result of calls to this function and none its
  /// floating-point return register (settleFloatReturnsByCallers), or its
  /// declaration's result is an integer register's (...ByDeclarations): a
  /// floating value its body holds at a return is no result.
  bool CallersReadIntegerResult = false;
  /// Callers of this image certainly read what calls to this function leave
  /// in the floating-point return register, and none the integer result
  /// (settleFloatReturnsByCallers): a scalar the body leaves there at every
  /// return is the result, though a load or a move puts it there.
  bool CallersReadFloatResult = false;
  /// Some return of this function holds in the floating-point return
  /// register what a callee that returns no float left there
  /// (bindFloatCallResults): the function returns none either, whatever
  /// another of its returns holds.
  bool ReturnHoldsNoFloat = false;
  /// The width of the scalar float the function's declaration gives as its
  /// result (settleFloatReturnsByDeclarations), or 0: the floating-point
  /// return register holds the result, whatever the integer one does.
  uint16_t DeclaredFloatReturnBytes = 0;

  std::vector<MedTypedParam> TypedParams;
  /// The width (4 or 8 bytes) of the scalar each floating-point argument
  /// register parameter carries in its low lane, by register offset, when
  /// the function reads no other byte of it: a float or double, no vector.
  std::map<uint64_t, uint16_t> FPParamScalarBytes;
  std::vector<MedTypedLocal> TypedLocals;
  std::vector<MedCallInfo> CallInfos;

  /// The floating-point return value leaves through the x87 top-of-stack (st0),
  /// the i386 cdecl convention for an external function: it is declared with a
  /// scalar FP return type so LLVM lowers it to st0 (instead of the XMM0 vector
  /// return used by clang's internal convention for static functions).
  bool FPReturnViaX87 = false;
  /// LowIR explicitly bound every RETURN to the proven logical x87 top.
  /// The operand remains the result after SSA propagation changes its carrier
  /// to a temporary or constant; this is independent of heuristic typing.
  bool ExplicitX87ReturnValue = false;
  /// The final parameter is the checked incoming logical ST0 consumed by
  /// every returning path. Its complete binary80 payload is transported.
  bool ConsumesX87Argument = false;
  /// LowFunc::ReturnsNoX87Value: an x87 value its body holds is no result.
  bool ReturnsNoX87Value = false;
  /// Bytes of the result every return path defines when that is fewer than
  /// the return register holds (a `bool` left in AL over an undefined RAX);
  /// 0 otherwise.  The bytes above belong to no result.
  uint16_t DefinedReturnBytes = 0;

  /// No reachable path returns to the caller. This is
  /// derived from architectural traps, no-return callees or fully lifted
  /// closed cycles, never from a name or an unexplained missing return.
  bool DoesNotReturn = false;

  /// The function returns no value a caller could rely on
  /// (settleReturnContracts), so C shows it as void.  Code generation keeps
  /// the return register.
  bool ReturnsNoValue = false;

  /// How execution reaches Entry, which fixes the alignment of the stack
  /// pointer there (functionEntryKind).
  StackEntryKind EntryKind = StackEntryKind::Call;

  /// A variadic function (`f(fixed..., ...)`): its prologue spills the argument
  /// registers to a register save area and `va_arg` walks that area then the
  /// caller's overflow (incoming-stack) area.  The register save area
  /// round-trips through ordinary register parameters (store-to-load
  /// forwarding), but the overflow reads land above the synthetic alloca frame;
  /// the emitter therefore reserves headroom above frame_end and spills the
  /// recovered overflow stack parameters into it so the unchanged va_arg walk
  /// reads the correct values.
  bool IsVariadic = false;

  /// Byte offset above the entry stack pointer (frame_end) where the variadic
  /// overflow area starts — the first incoming stack argument the va_arg walk
  /// reads (8 on x86-64 past the return address, 0 on AArch64/ARM).
  int64_t VariadicOverflowBase = 0;

  /// The position of the first integer argument register a variadic
  /// function's register save area spills (AAPCS64, AAPCS32): the registers
  /// before it carry its named parameters, the rest only what each caller
  /// passes.  -1 where unknown.
  int VariadicFirstRegister = -1;

  /// The position of the first vector argument register a variadic
  /// function's register save area spills (System V x86-64, from va_start's
  /// fp_offset): from it on, the vector registers carry the floating
  /// arguments each caller passes, every one promoted to double.  -1 where
  /// the convention saves none.
  int VariadicFirstVectorRegister = -1;

  /// A proved integer-only SysV register save area is supplied by native
  /// va_start / va_end, not six fixed arguments and a simulated overflow.
  bool NativeIntegerVaList = false;

  /// System V x86-64 va_start, where the prologue initializes one va_list:
  /// the va_list's and the register save area's displacements from the entry
  /// stack pointer, and how many integer argument registers carry named
  /// parameters (gp_offset / 8). A moving overflow cursor can leave the
  /// register save area and count known without VaListDisplacement. Only
  /// the full geometry can prove a forwarder that C prints with `...`.
  /// Call recovery and the LLVM route keep taking the
  /// saved registers as parameters (VariadicFirstRegister stays unset).
  std::optional<int64_t> VaListDisplacement;
  std::optional<int64_t> VaRegisterSaveArea;
  int VaNamedIntegerRegisters = -1;
  /// System V x86-64: how many general-purpose registers carry named
  /// parameters, as the gp_offset va_start stores counts them (gp_offset is
  /// 8 x that count), where the function stores that constant into a
  /// va_list's gp_offset field, whether or not the rest of the va_list is
  /// proved (VaNamedIntegerRegisters); -1 otherwise.  Call recovery reads it
  /// as AAPCS's VariadicFirstRegister (callRegisterArity): past those
  /// registers a call passes what its caller sets, and the function still
  /// takes every saved register as a parameter.
  int VaStartNamedGPRs = -1;
  /// The calls that pass that va_list's address, by call site: true where
  /// they pass the va_list, false where they may pass another object in its
  /// slot, such as a buffer the compiler placed there after va_end
  /// (markVaListCalls).
  std::map<va_t, bool> VaListCalls;

  /// Whether this variadic function's register save area holds the vector
  /// argument registers (System V x86-64): it then takes every integer and
  /// vector argument register as a parameter, in that order, before the
  /// overflow its callers pass on the stack.
  bool takesVectorArgumentRegisters() const {
    return IsVariadic && VariadicFirstVectorRegister >= 0;
  }

  /// The registers this function takes its integer register arguments in,
  /// in argument order, where they are not its convention's
  /// (TargetRegInfo::integerArgumentLayout): a local i386 function GCC
  /// compiled takes them in EAX, EDX, ECX.  Empty otherwise.
  std::vector<uint64_t> IntegerArgumentRegisters;

  /// Number of NAMED stack parameters that precede the variadic overflow area
  /// (the fixed prefix passed on the stack rather than in registers).  Nonzero
  /// only for a Darwin AArch64 variadic function with more than 8 named integer
  /// arguments, where args 9.. are stack-passed *fixed* args before the varargs
  /// (overflow base > 0).  finalizeVariadicCallees adds this to the register
  /// parameter count to size the fixed prefix; zero elsewhere (every named arg
  /// is register-passed, overflow base 0).
  int VariadicFixedStackArgs = 0;

  /// Number of overflow stack parameters spilled into the headroom (the
  /// trailing stack parameters of a variadic function), set once all call sites
  /// are known.
  int VariadicOverflowCount = 0;

  /// Incoming stack-argument home slots the function also WRITES (a parameter
  /// updated in place, e.g. in a loop): the loads/stores stay as memory
  /// accesses through [frame_end + offset], so the emitter reserves headroom
  /// there and spills the corresponding parameter into each at entry.  Without
  /// the spill a read of the uninitialised home slot would diverge; folding the
  /// read to the incoming parameter value instead (the read-only case) would
  /// drop the update. Each entry is (param_index, byte offset above frame_end).
  std::vector<std::pair<int, int64_t>> MutableStackParamHomes;

  /// The parent of a linked x86 Linux cold continuation saved its stack
  /// protector at this displacement from the inherited SP or FP. Neither
  /// the argument ordinal nor the guard comparison proves the save.
  struct GuardHome {
    int32_t Offset;
    bool FramePointer;
  };
  std::optional<GuardHome> InheritedGuard;

  /// Windows x64: the bytes from the stack pointer the function is entered
  /// with that hold a machine frame, and what a stub pushed below it, where a
  /// call would leave a return address and home slots
  /// (x64EntryMachineFrameBytes).  Zero for a function that is called.
  uint32_t EntryMachineFrameBytes = 0;
  /// Source views only: the words of that frame, or of the stack a jump
  /// entered the function on, that it reads in place or lets other code
  /// reach, by their offset from the entry's stack pointer.  The emitter
  /// stores the word the stack holds into the function's own frame at entry,
  /// as it does a parameter into its MutableStackParamHomes
  /// (markSourceStackAccesses).
  std::vector<int64_t> EntryFrameWords;
  /// Those words as runs without a gap: the offset of each and its bytes.  A
  /// run longer than the processor pushes holds what a stub or a context
  /// restore laid out there, and is copied whole.
  std::vector<std::pair<int64_t, uint64_t>>
  entryFrameRuns(unsigned WordBytes) const {
    std::vector<std::pair<int64_t, uint64_t>> Runs;
    for (const int64_t Word : EntryFrameWords)
      if (!Runs.empty() &&
          Runs.back().first + int64_t(Runs.back().second) == Word)
        Runs.back().second += WordBytes;
      else
        Runs.emplace_back(Word, WordBytes);
    return Runs;
  }

  /// Resolved jump tables (carried from LowFunc) so the LLVM emitter can
  /// lower an INDIR_BR into a switch on the table index.
  std::vector<JumpTable> JumpTables;
  /// Exact Med SSA selector plans keyed by native branch address and current
  /// Med block. Cloned blocks can share a machine address but never an SSA
  /// selector occurrence merely because those addresses compare equal.
  std::map<std::pair<va_t, int>, MedSwitchSelectorPlan> SwitchSelectorPlans;
  std::vector<MedScalarAddressModel> ScalarAddressModels;
  std::vector<MedI386GetPcModel> I386GetPcModels;
  /// Published machine entry/exception/address-taken/continuation roots.
  /// An ordinary edge becoming infeasible never removes another entry role.
  std::set<va_t> ModuleAnalysisRoots;
  /// Exact continuation exits rebound after all MedIR rewrites.  Binding is a
  /// transaction: any missing, duplicate, or ABI-width-invalid RETURN leaves
  /// this vector empty and the completion flag false.
  std::vector<MedCxxContinuationExitEvidence> CxxContinuationExits;
  std::vector<LowCxxContinuationEntryEvidence> CxxContinuationEntries;
  bool CxxContinuationExitAnalysisComplete = false;
  /// LowIR fail-closed identity for mutable/uncertain indirect branches.  Kept
  /// separately from JumpTables so HighIR never turns a rejected table back
  /// into an indirect call merely because the CFG has no static successors.
  std::set<va_t> UnsafeIndirectBranchAddresses;
  /// The LowIR function lifted every instruction it reaches and kept every
  /// path inside the image (LowFunc::hasCompleteLiftCoverage).
  bool CompleteLiftCoverage = false;
  /// Where a path left the image: addresses the LowIR function reached and
  /// found no code the image maps at (LowFunc::TruncatedPathAddresses).  The
  /// function is lifted all the same.  An edge to such an address has no
  /// block, and each backend ends that path in a trap instead of inventing
  /// where it goes.
  std::set<va_t> TruncatedPathAddresses;
  std::optional<ExceptionFunction> ExceptionMetadata;
  /// Source analysis retained unknown machine entries instead of asserting a
  /// common SEH invocation frame. This function cannot be lowered to LLVM.
  bool HasUnresolvedSEHFrame = false;
  /// Windows x64 termination handlers (out-of-line `__finally` callbacks) and
  /// filter callbacks of this function by entry: how far below the entry SP
  /// the EstablisherFrame they receive lies (proveLowSEHTerminationFrame). A
  /// callback whose frame LowIR did not certify is absent.
  std::map<va_t, uint64_t> SEHTerminationFrameBytes;
  /// Windows x64: where this function's prologue saves its argument registers
  /// for its termination handlers and filter callbacks, which read them back
  /// through their EstablisherFrame though nothing in the function does:
  /// entry-SP displacement to the argument and how much of it the slot holds.
  /// The function writes no other value there (collectLowSEHHomedArguments).
  std::map<int64_t, SEHHomedArgument> SEHHomedArguments;
  /// ARM and AArch64 termination handlers and filter callbacks read the
  /// parent's callee-saved registers, which the unwinder, or for a filter the
  /// C-specific handler, restores to their values where the exception struck.
  /// By callback entry and register offset: a full-width callee-saved
  /// register's value throughout every protected range the callback ends or
  /// filters, where no protected operation writes it and the ranges agree
  /// (buildSsa). A register absent here has no such value.
  std::map<va_t, std::map<uint64_t, SEHFuncletRegisterValue>>
      SEHFuncletRegisters;
  /// The addresses in this function its termination handlers local-unwind to:
  /// a `goto` in the `__finally` that holds such a handler lands on one.
  std::set<va_t> SEHHandlerUnwindTargets;
  /// Of those, by address: the handlers whose local unwind names it.
  std::map<va_t, std::set<va_t>> SEHUnwindingHandlers;
  /// What the return register holds where such an unwind resumes this
  /// function, when the runtime fixes it.
  std::optional<uint64_t> SEHResumeReturnValue;
  /// Of those, by termination handler entry: the one target a handler that
  /// leaves by its local unwind on every way out resumes this function at.
  std::map<va_t, va_t> SEHHandlerResumes;
  /// Whether code of the function reaches \p Block, and not only the runtime
  /// that resumes the function there (MedBlockRole::HandlerResume).
  bool hasOwnPredecessor(const MedBlock &Block) const {
    for (int Id : Block.Preds)
      if (Id < 0 || static_cast<size_t>(Id) >= Blocks.size() ||
          Blocks[Id].Role != MedBlockRole::HandlerResume)
        return true;
    return false;
  }
  /// The certified same-frame local unwinds this function makes, each
  /// already replaced by its handler calls and jump, by call address.
  std::vector<MedSEHLocalUnwindExit> SEHLocalUnwindExits;
  std::optional<RegistrationStateAnalysis> RegistrationStates;
  /// Independent replay of expanded shared helpers. The source states above
  /// retain their original call occurrences and prologue receipt.
  std::shared_ptr<const X86RegistrationCxxPhysicalFrame>
      RegistrationPhysicalFrame;
  std::shared_ptr<const X86RegistrationSEH4PhysicalFrame>
      RegistrationSEH4PhysicalFrame;

  bool hasTypeInfo() const { return ReturnType != nullptr; }

  const MedCallInfo *findCall(int BlockId, int OpIdx) const {
    for (const auto &CI : CallInfos)
      if (CI.BlockId == BlockId && CI.OpIdx == OpIdx)
        return &CI;
    return nullptr;
  }
  /// LowToMed kept the unoptimized, non-SSA form (the function exceeded the
  /// SSA size limit): a register variable has no unique definition.
  bool SkippedSSA = false;
};

} // namespace neverd

#endif // NEVERD_IR_MED_MEDIR_H
