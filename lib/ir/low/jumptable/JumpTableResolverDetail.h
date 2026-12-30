//===- JumpTableResolverDetail.h - Shared backward-slicing helpers -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal data-flow slicing utilities shared between the jump-table
/// resolver's translation units.  The architecture-generic framework is split
/// by responsibility across strategy dispatch (JumpTableResolver.cpp),
/// backward slicing (JumpTableResolverSlice.cpp), table-base constant folding
/// (JumpTableResolverFold.cpp), index normalization
/// (JumpTableResolverNorm.cpp), guard-free entry-count bounds
/// (JumpTableResolverBounds.cpp), and entry decoding with target validation
/// (JumpTableResolverTargets.cpp).  The guard/bounds analysis spans
/// JumpTableResolverGuards.cpp, JumpTableResolverGuardRange.cpp,
/// JumpTableResolverGuardAlias.cpp, and JumpTableResolverGuardCFG.cpp;
/// emulation fallbacks live in JumpTableResolverEmu.cpp; the table
/// source/stack/shape detectors in JumpTableResolverSource.cpp,
/// JumpTableResolverStack.cpp, JumpTableResolverShapes.cpp, and
/// JumpTableResolverTwoLevel.cpp; and the ARM-family target detectors in
/// JumpTableResolverARM.cpp.
///
/// This header is an implementation detail of the low/ library's jump-table
/// resolver and should NOT be included by code outside
/// lib/ir/low/jumptable/.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_JUMPTABLE_JUMPTABLERESOLVERDETAIL_H
#define NEVERD_IR_LOW_JUMPTABLE_JUMPTABLERESOLVERDETAIL_H

#include "../LowScalarSymbolic.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

/// This identifies an encoded read, not an unchecked effective address.
/// Address-role adoption separately proves its base, complete native-width
/// selector bound and CPA2 control independence.
inline std::optional<AArch64AddressMemoryInstruction>
originalAArch64TableLoad(const LowOp &Operation) {
  if (!lowAArch64AddressLoadShapeIsValid(Operation))
    return std::nullopt;
  const auto Instruction = aarch64AddressMemoryInstruction(
      Operation.Inputs[kAddressMemoryWordOperand + 1].Offset);
  return Instruction->stackBase() || Instruction->isVector() ||
                 !Instruction->hasRegisterIndex()
             ? std::nullopt
             : Instruction;
}

struct BinaryImage;
struct RelocatedAddressField;
struct TargetRegInfo;

/// True only when one exact LOAD occurrence eligible to provide a jump-table
/// target belongs to the ordinary process-image address space.  Segment
/// offsets may numerically collide with image VAs but can never authenticate
/// image jump-table storage.
bool jumpTableTargetLoadUsesDefaultAddressSpace(llvm::ArrayRef<LowOp> Ops,
                                                va_t Address, int Sequence,
                                                const NdVar &Output);

/// Interpret a scalar frame displacement after coercion to the LowIR arithmetic
/// width; unsupported widths and address-provenance constants are rejected.
std::optional<int64_t> stackSignedDelta(const NdVar &Value,
                                        uint16_t ArithmeticSize);

/// Checked signed frame-offset arithmetic used by stack-table proofs.  A
/// failure is evidence incompleteness, never a wrapping offset.
std::optional<int64_t> stackCheckedOffset(int64_t Base, int64_t Delta,
                                          bool Subtract = false);

/// Apply a signed frame delta to a guest virtual address without host signed
/// casts or modular wraparound.
std::optional<va_t> checkedVAOffset(va_t Base, int64_t Delta);

/// Return the unique immutable object-data owner of the complete byte span
/// [Start, Start + Size), or nullopt when the span is empty, wraps, crosses an
/// exact section/segment owner, reaches executable or runtime-writable bytes,
/// or does not match \p ExpectedOwner.  Unlike
/// BinaryImage::relocatedTargetBelongsToOwner, this is a memory-access proof:
/// a data owner's legal one-past address is deliberately not dereferenceable.
std::optional<va_t> exactImmutableDataSpanOwner(const BinaryImage &Img,
                                                va_t Start, uint64_t Size,
                                                va_t ExpectedOwner = InvalidVA);

/// Registers that survive a call under \p Img's target ABI.  Shared by
/// constant-folding and path-emulation fallbacks.  Defined in
/// JumpTableResolverFold.cpp.
std::vector<uint64_t> callPreservedRegs(const BinaryImage &Img);

namespace detail {
class ResolverExactDefinitions;

/// True only for an integer mask whose two operands are unowned scalar
/// constants.  Such lifter-generated shift-count masks cannot authenticate a
/// jump-table selector domain; address-provenance constants remain relevant.
bool isConstantOnlyScalarMask(const LowOp &Op);

/// Canonicalize provisional CFG destinations after appending a newly proved
/// batch.  Fixed-point replay may rediscover the same edges; proposal identity
/// must depend on the edge set, not on discovery history.
void canonicalizeFixedPointExplorationTargets(std::vector<va_t> &Targets);

/// Immutable proof-context portion of a target-role certificate.  An absent
/// active-root override is semantically distinct from a present empty set:
/// the former falls back to persistent CFG roots, while the latter explicitly
/// authorizes no roots.  Consumer-audit mode also changes the proof graph and
/// therefore participates in exact cache identity even when the effective
/// root addresses happen to match.
struct TargetRoleProofContextKey {
  bool ProofContextComplete = false;
  bool HasActiveProofRoots = false;
  bool ConsumerAuditMode = false;
  std::vector<va_t> ProofRoots;

  bool operator==(const TargetRoleProofContextKey &Other) const = default;
};

inline bool targetRoleProofContextMatches(const TargetRoleProofContextKey &Key,
                                          bool ProofContextComplete,
                                          bool HasActiveProofRoots,
                                          bool ConsumerAuditMode,
                                          const std::set<va_t> &ProofRoots) {
  return Key.ProofContextComplete == ProofContextComplete &&
         Key.HasActiveProofRoots == HasActiveProofRoots &&
         Key.ConsumerAuditMode == ConsumerAuditMode &&
         Key.ProofRoots.size() == ProofRoots.size() &&
         std::equal(Key.ProofRoots.begin(), Key.ProofRoots.end(),
                    ProofRoots.begin());
}

/// The address operand of a LowIR LOAD: its second input when the first
/// names the address space.
inline const NdVar &loadAddressOperand(const LowOp &Load) {
  return Load.NumInputs >= 2 ? Load.Inputs[1] : Load.Inputs[0];
}

/// Whether \p Op may write memory: a store, an atomic, a call, an intrinsic
/// or an ordered access.  Two loads of one address with none of these between
/// them read one value.
inline bool mayWriteMemory(const LowOp &Op) {
  return Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::ATOMIC_XCHG ||
         Op.Opcode == NdOp::ATOMIC_ADD || Op.Opcode == NdOp::ATOMIC_CMPXCHG ||
         Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
         Op.Opcode == NdOp::INTRINSIC ||
         Op.MemoryOrdering != NdMemoryOrdering::None;
}

/// The full guest register and constant displacement a LOAD's address
/// carries inside its own instruction: the register itself, or a temp built
/// from it by same-width copies and constant adds.  \p Value is the address
/// operand of the load at \p Before in \p Ops, whose instruction is at
/// \p InsnAddr.  Two loads whose addresses carry the same register and
/// displacement, with no write of that register between them, read the same
/// address even when the register's own value (a loop cursor) has no closed
/// form.  \p Consume is charged once per step and once per operation read.
template <typename ConsumeT>
std::optional<std::pair<NdVar, uint64_t>>
loadAddressCarrier(const std::vector<LowOp> &Ops, int Before, va_t InsnAddr,
                   NdVar Value, unsigned PointerSize, ConsumeT &&Consume) {
  uint64_t Displacement = 0;
  for (unsigned N = 0; N < limits::kMaxQuasiCopyDepth; ++N) {
    if (!Consume())
      return std::nullopt;
    if (Value.isReg())
      return Value.Size == PointerSize
                 ? std::optional(std::pair{Value, Displacement})
                 : std::nullopt;
    if (!Value.isTemp())
      return std::nullopt;
    int Writer = -1;
    for (int K = Before - 1; K >= 0 && Ops[K].Addr == InsnAddr; --K) {
      if (!Consume())
        return std::nullopt;
      if (Ops[K].Output.Space == Value.Space &&
          Ops[K].Output.Offset == Value.Offset) {
        Writer = K;
        break;
      }
    }
    if (Writer < 0)
      return std::nullopt;
    const LowOp &Transport = Ops[Writer];
    if (Transport.Opcode == NdOp::COPY && Transport.NumInputs == 1 &&
        Transport.Output.Size == Value.Size &&
        Transport.Inputs[0].Size == Value.Size) {
      Value = Transport.Inputs[0];
    } else if (Transport.Opcode == NdOp::INT_ADD && Transport.NumInputs == 2 &&
               Transport.Output.Size == Value.Size &&
               Value.Size == PointerSize &&
               Transport.Inputs[0].isConst() != Transport.Inputs[1].isConst()) {
      const bool ConstantFirst = Transport.Inputs[0].isConst();
      Displacement += Transport.Inputs[ConstantFirst ? 0 : 1].Offset;
      Value = Transport.Inputs[ConstantFirst ? 1 : 0];
    } else {
      return std::nullopt;
    }
    Before = Writer;
  }
  return std::nullopt;
}

} // namespace detail

//===----------------------------------------------------------------------===//
// Backward data-flow slicing
//===----------------------------------------------------------------------===//

/// Reaching-definition index of \p V searching backward from \p FromIdx, or -1.
int reachingDefIdx(const std::vector<LowOp> &Ops, int FromIdx, const NdVar &V);

/// The linked n32 address is a word in a wider GPR. Match only an exact
/// low-word extraction by this instruction, including one in a delay slot.
inline bool isMIPSLowWord(const LowOp &Op) {
  return Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
         Op.Output.isTemp() && Op.Output.Size == sizeof(uint32_t) &&
         Op.Inputs[0].Size == sizeof(uint64_t) && Op.Inputs[1].isConst() &&
         !Op.Inputs[1].Offset;
}

inline int mipsWordSource(const std::vector<LowOp> &Ops, int At,
                          const NdVar &V) {
  if (!V.isTemp())
    return -1;
  const int D = reachingDefIdx(Ops, At - 1, V);
  return D >= 0 && Ops[D].Output == V && Ops[D].Addr == Ops[At].Addr &&
                 isMIPSLowWord(Ops[D])
             ? D
             : -1;
}

/// Load supplying the relative offset of a MIPS register jump, or -1.
int mipsGPRelativeLoad(const std::vector<LowOp> &Ops, Arch Target,
                       unsigned PointerSize, unsigned Alignment);

/// Find the definition of a LOAD address through copies and widening of a
/// complete guest pointer into the internal VA container. Narrow offsets and
/// signed extensions do not preserve that coordinate.
int jumpTableAddressDef(const std::vector<LowOp> &Ops, int FromIdx,
                        const NdVar &Address, uint16_t PointerSize);
/// The same definition, read through \p Definitions, an exact-definition index
/// over these \p Ops: every answer is the scan's, without rescanning the
/// prefix for each LOAD of a large function.
int jumpTableAddressDef(const std::vector<LowOp> &Ops, int FromIdx,
                        const NdVar &Address, uint16_t PointerSize,
                        detail::ResolverExactDefinitions &Definitions);

/// Trace a nd-var backward through COPY chains to a plain register (InvalidVA
/// if it does not resolve to one).
uint64_t traceToRegister(const std::vector<LowOp> &Ops, int FromIdx, NdVar V);

/// Trace a register back through reaching value-preserving definitions (COPY,
/// ZEXT/SEXT, low-half SUBBYTES) to its ultimate source register.
uint64_t traceRegSource(const std::vector<LowOp> &Ops, int FromIdx,
                        uint64_t RegOff);

/// A 64-bit machine without an extending shift computes `zext(X) << K` for a
/// 32-bit X as `(X << 32) >> (32 - K)`.  Whether \p Op is the first shift.
bool raisesLowHalf(const LowOp &Op);

/// Adjacent shift and mask of a MIPS DEXT of the low word.
bool extractsLowWord(const LowOp &Shift, const LowOp &Mask);
/// K where \p Op has the form of the second shift.  Whether its operand is
/// `X << 32` is for the caller to prove.
std::optional<uint32_t> raisedHalfScale(const LowOp &Op);
/// The index of the first shift where \p Ops[Second] is the second one of a
/// pair, or -1.
int raisedHalfSource(const std::vector<LowOp> &Ops, int Second);

/// If a nd-var is a scaled index (traced through COPY/ZEXT/SEXT to an
/// INT_MULT(reg, const>1), an INT_LEFT(reg, const) or the pair of shifts
/// above), return the source index register; otherwise InvalidVA.
uint64_t scaledIndexReg(const std::vector<LowOp> &Ops, int FromIdx, NdVar V,
                        NdVar *IndexValue = nullptr,
                        va_t *IndexUseAddr = nullptr,
                        int *IndexUseSeq = nullptr);

/// Follow a quasi-copy chain (COPY, power-of-two INT_AND, INT_OR of upper bits,
/// ZEXT/SEXT, low-half SUBBYTES/CONCAT) backward to the earliest register in
/// the chain, or \p RegOff if none is found.  Defined in
/// JumpTableResolverGuards.cpp.
uint64_t quasiCopySource(const std::vector<LowOp> &Ops, int StartIdx,
                         uint64_t RegOff);

//===----------------------------------------------------------------------===//
// Bound and reloc-run helpers
//===----------------------------------------------------------------------===//

/// Scan \p Ops for the tightest range-guard bound on the index register (or any
/// index when \p IndexReg is InvalidVA), never below \p Current.  Defined in
/// JumpTableResolverGuards.cpp.
uint32_t findBestBound(const std::vector<LowOp> &Ops, uint32_t Current,
                       uint64_t IndexReg = InvalidVA);

/// True when the guard \p Op constrains the table index register, so that
/// unrelated masks are not mistaken for the table bound.  Defined in
/// JumpTableResolverGuards.cpp.
bool guardConstrainsIndex(const std::vector<LowOp> &RecOps, const LowOp &Op,
                          uint64_t IndexReg);

/// Read a constant operand, seeing through a -O0 const-into-temp/reg
/// materialization (`COPY t,#k; cmp x,t`).  Defined in
/// JumpTableResolverGuards.cpp.
bool resolveConstThroughCopy(const std::vector<LowOp> &Ops, int Before,
                             const NdVar &V, uint64_t &Out);

/// Count consecutive code-pointer relocation slots from \p TableAddr -- the
/// bounded entry count of an absolute-pointer jump table.  \p ScanComplete is
/// false only when another slot exists beyond the global scan limit.  Defined
/// in JumpTableResolverBounds.cpp.
uint32_t countCodePtrRelocRun(const BinaryImage &Img, va_t TableAddr,
                              uint64_t EntryStride,
                              bool *ScanComplete = nullptr);

/// One candidate-local exemption for an address materialization that directly
/// names immutable bytes copied into a stack-resident jump table.  Keeping the
/// field, target, owner, effective source span, and candidate base together
/// prevents an adjusted pointer to a neighbouring table from erasing that
/// table's independent boundary anchor.
struct AuthenticatedSourceAnchorExemption {
  va_t CandidateBaseVA = InvalidVA;
  va_t FieldVA = InvalidVA;
  va_t TargetVA = InvalidVA;
  va_t TargetOwnerVA = InvalidVA;
  va_t EffectiveSourceVA = InvalidVA;
  uint64_t SourceByteCount = 0;

  bool
  operator==(const AuthenticatedSourceAnchorExemption &Other) const = default;
};

/// Validate an exemption against the exact loader field and the current raw
/// relocation run.  In particular, TargetVA must directly equal the effective
/// source address; deriving source A from an occurrence that names adjacent B
/// does not make B a consumer of A's table.
bool authenticatedSourceAnchorExemptionMatches(
    const AuthenticatedSourceAnchorExemption &Exemption, va_t BaseAddr,
    uint64_t EntryStride, uint32_t Run, va_t FieldVA,
    const RelocatedAddressField &Field);

/// Validate an exemption backed by one exact relocation-free address
/// occurrence.  Unlike the loader-field overload, this form deliberately has
/// no FieldVA: its authority is the complete AArch64 materialization and
/// immediate immutable dereference certificate carried by \p Occurrence.
bool authenticatedSourceAnchorExemptionMatches(
    const AuthenticatedSourceAnchorExemption &Exemption, va_t BaseAddr,
    uint64_t EntryStride, uint32_t Run,
    const RelocatedInstructionAddressOccurrence &Occurrence);

/// Whether a target can numerically bound this relocation run, including its
/// exact end and misaligned interior anchors. This filters owner-query work;
/// it grants no storage ownership or index-domain authority.
bool canBoundCodePtrRun(va_t Target, va_t BaseAddr, uint64_t EntryStride,
                        uint32_t Run);

/// Truncate an absolute code-pointer relocation run at the next independently
/// materialized table-base anchor.  This prevents two adjacent absolute tables
/// from being conflated into one physical owner.
uint32_t boundCodePtrRunByNextAnchor(
    const BinaryImage &Img, va_t BaseAddr, uint64_t EntryStride, uint32_t Run,
    const std::set<va_t> &DecodedAnchors,
    const std::map<va_t, AuthenticatedSourceAnchorExemption>
        &AuthenticatedSources = {});

/// True when the end of an absolute relocation run is independently bounded
/// by the mapped storage owner or another materialized table-base anchor.
bool codePtrRelocRunHasExactBoundary(const BinaryImage &Img, va_t BaseAddr,
                                     uint64_t EntryStride, uint32_t Run,
                                     const std::set<va_t> &DecodedAnchors);

/// Count consecutive PC-relative-to-code relocation slots from \p TableAddr --
/// the bounded entry count of a PIC `switch` jump table.  \p ScanComplete is
/// false only when another slot exists beyond the global scan limit.  Defined
/// in JumpTableResolverBounds.cpp.
uint32_t countRelCodeRelocRun(const BinaryImage &Img, va_t TableAddr,
                              uint64_t EntryStride,
                              bool *ScanComplete = nullptr);

/// Truncate a RelCodeReloc entry \p Run so it stops at the next PIC jump-table
/// base anchor after \p BaseAddr.  Defined in JumpTableResolverBounds.cpp.
uint32_t boundRelRunByNextAnchor(const BinaryImage &Img, va_t BaseAddr,
                                 uint64_t EntryStride, uint32_t Run,
                                 const std::set<va_t> &DecodedAnchors);

/// Apply LowIR's integer-coercion contract to an INT_AND mask: both operands
/// are zero-extended/truncated to OutputSize before the operation, and a
/// narrower dynamic operand cannot set newly introduced high bits.  Returns
/// the effective set-bit mask, or nullopt for an unsupported width.
std::optional<uint64_t> effectiveIntegerAndMask(uint64_t EncodedMask,
                                                uint16_t MaskSize,
                                                uint16_t DynamicSize,
                                                uint16_t OutputSize);

/// Apply the resolver's case-label affine mapping in the 64-bit modular guest
/// domain.  This is the bit-pattern form of
/// `(EntryIndex * Stride << NormShift) + NormBase`; nullopt rejects an
/// unrepresentable shift instead of invoking host signed-shift overflow.
std::optional<uint64_t> recoverCaseLabelBitPattern(uint64_t EntryIndex,
                                                   uint32_t Stride,
                                                   uint32_t NormShift,
                                                   int64_t NormBase);

/// Evaluate one primitive used by the precise jump-table guard proof.  Inputs
/// carry their original LowIR widths because comparisons and arithmetic follow
/// the emitter's integer-coercion contract rather than the host uint64_t
/// width.  Exposed only through this internal header so semantic differential
/// tests can keep the resolver evaluator aligned with production emission.
std::optional<uint64_t>
evaluateJumpTableGuardPrimitive(NdOp Opcode, uint16_t OutputSize,
                                llvm::ArrayRef<uint64_t> Inputs,
                                llvm::ArrayRef<uint16_t> InputSizes);

/// Fold a guard with possibly unknown operands. Boolean operators consume
/// nonzero truth, so a known false AND / true OR fixes the result even when
/// the other operand is unknown. No unknown value acquires a numeric identity.
std::optional<uint64_t> evaluateJumpTableGuardPartialPrimitive(
    NdOp Opcode, uint16_t OutputSize,
    llvm::ArrayRef<std::optional<uint64_t>> Inputs,
    llvm::ArrayRef<uint16_t> InputSizes);

/// True when one relative-target transform operates in the complete guest
/// pointer domain.  A mere widening event is not enough: scale and anchor
/// operations must consume and produce pointer-width values, and the anchor
/// operand itself must be pointer-width as well.
bool relativeTargetTransformUsesPointerWidth(NdOp Opcode,
                                             uint16_t DynamicInputSize,
                                             uint16_t OtherInputSize,
                                             uint16_t OutputSize,
                                             uint16_t PointerSize);

/// Resolve an address nd-var to a stack/frame slot key (frame register plus a
/// constant byte offset); false for any non-frame or scaled-index address.
/// Defined in JumpTableResolverSlice.cpp.
bool frameSlotKey(const std::vector<LowOp> &Ops, int FromIdx, NdVar AddrV,
                  const TargetRegInfo &TRI, uint64_t &BaseReg, int64_t &Off);

//===----------------------------------------------------------------------===//
// Table entry decoding
//===----------------------------------------------------------------------===//

/// A value at the operation that reads it.
struct ValueUse {
  NdVar Value;
  va_t Addr = InvalidVA;
  int Seq = -1;
};

/// Where the indirect jump of \p Ops goes, at the operation that reads it.
/// `jalr` and `bctr` clear low bits no instruction address has, and every
/// published target is aligned to \p InsnAlignment, so the word they clear
/// names the same place.
std::optional<ValueUse> jumpAddressUse(llvm::ArrayRef<LowOp> Ops,
                                       uint16_t PointerSize,
                                       uint32_t InsnAlignment);

/// Decode a single table entry into a target address.  When HasTargetBase is
/// set, the target is `TargetBase + entry * Scale`; otherwise relative tables
/// use `BaseAddr + entry` and absolute tables store the target.  Arithmetic is
/// performed modulo AddressBytes so 32-bit wrapped tables match execution.
/// Defined in JumpTableResolverTargets.cpp.
std::optional<va_t> decodeTableEntry(const uint8_t *P, uint16_t EntrySize,
                                     bool IsRelative, bool IsSigned,
                                     va_t BaseAddr, bool HasTargetBase = false,
                                     va_t TargetBase = 0, uint32_t Scale = 1,
                                     uint16_t AddressBytes = 8,
                                     bool LittleEndian = true);

/// Canonicalize a serialized absolute code pointer for the image's uniform
/// instruction mode.  ARM bit 0 is a mode tag, not part of the decode VA;
/// mixed ARM/Thumb targets are rejected until CFG identity is keyed by
/// (address, mode).  Relative and compact table entries must not use this.
std::optional<va_t> canonicalizeAbsoluteTableCodeTarget(const BinaryImage &Img,
                                                        va_t RawTarget);

} // namespace neverd

#endif // NEVERD_IR_LOW_JUMPTABLE_JUMPTABLERESOLVERDETAIL_H
