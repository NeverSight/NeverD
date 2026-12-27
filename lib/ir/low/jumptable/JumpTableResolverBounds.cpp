//===- JumpTableResolverBounds.cpp - Entry-count bounds -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Entry-count bounds for jump tables that carry no comparison range guard:
/// relocation-run counting (absolute code-pointer and PC-relative-to-code
/// runs, capped at the next table anchor), index-mask bounds, modulo bounds
/// recovered from a magic-division remainder, and normalization pull-back of a
/// raw bound.  Comparison-guard bounds live in JumpTableResolverGuards.cpp.
///
/// Part of the CFGBuilder jump-table resolver; see JumpTableResolver.cpp for
/// top-level strategy dispatch and JumpTableResolverDetail.h for shared
/// backward-slicing helpers.
///
//===----------------------------------------------------------------------===//

#include "JumpTableResolverDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {

static std::optional<uint64_t> integerWidthMask(uint16_t Size) {
  if (Size == 0 || Size > sizeof(uint64_t))
    return std::nullopt;
  if (Size == sizeof(uint64_t))
    return ~uint64_t{0};
  return (uint64_t{1} << (Size * 8)) - 1;
}

static constexpr bool moduloDomainFitsSignedWidth(uint32_t Bound,
                                                  uint16_t Size) {
  if (Bound == 0 || Size == 0 || Size > sizeof(uint64_t))
    return false;
  const unsigned Bits = Size * 8;
  return uint64_t(Bound - 1) < (uint64_t{1} << (Bits - 1));
}

// A 140-way domain is non-negative in a 16-bit signed view, but values
// 128..139 become negative when a one-byte producer is sign-extended.  Keep
// this width-sensitive boundary compile-time visible: conditional signed
// remainder closure must check producer widths, not only the consumer width.
static_assert(!moduloDomainFitsSignedWidth(140, 1));
static_assert(moduloDomainFitsSignedWidth(140, 2));

bool detail::isConstantOnlyScalarMask(const LowOp &Op) {
  if (Op.Opcode != NdOp::INT_AND || Op.NumInputs < 2)
    return false;
  return Op.Inputs[0].isConst() && Op.Inputs[1].isConst() &&
         !isAddressProvenance(Op.Inputs[0].Provenance) &&
         !isAddressProvenance(Op.Inputs[1].Provenance) &&
         Op.Inputs[0].AddressOwnerVA == InvalidVA &&
         Op.Inputs[1].AddressOwnerVA == InvalidVA;
}

void detail::canonicalizeFixedPointExplorationTargets(
    std::vector<va_t> &Targets) {
  std::sort(Targets.begin(), Targets.end());
  Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
}

class ModuloEvidenceBudget {
public:
  constexpr explicit ModuloEvidenceBudget(size_t Limit,
                                          size_t *LocalAggregate = nullptr,
                                          size_t *OuterAggregate = nullptr)
      : Remaining(Limit), LocalAggregate(LocalAggregate),
        OuterAggregate(OuterAggregate) {}

  constexpr bool consume(size_t Amount = 1) {
    if (Amount > Remaining || (LocalAggregate && Amount > *LocalAggregate) ||
        (OuterAggregate && Amount > *OuterAggregate)) {
      Exhausted = true;
      // A failed shared charge is candidate-wide evidence exhaustion.  Zero
      // the shared balance so the resolver's central transactional guard can
      // distinguish it from an ordinary local modulo-prefix truncation.
      if (LocalAggregate && Amount > *LocalAggregate)
        *LocalAggregate = 0;
      if (OuterAggregate && Amount > *OuterAggregate)
        *OuterAggregate = 0;
      return false;
    }
    Remaining -= Amount;
    if (LocalAggregate)
      *LocalAggregate -= Amount;
    if (OuterAggregate)
      *OuterAggregate -= Amount;
    return true;
  }

  constexpr size_t remaining() const {
    size_t Available = Remaining;
    if (LocalAggregate)
      Available = std::min(Available, *LocalAggregate);
    if (OuterAggregate)
      Available = std::min(Available, *OuterAggregate);
    return Available;
  }
  constexpr bool canConsume(size_t Amount = 1) {
    if (Amount <= Remaining && (!LocalAggregate || Amount <= *LocalAggregate) &&
        (!OuterAggregate || Amount <= *OuterAggregate))
      return true;
    Exhausted = true;
    if (LocalAggregate && Amount > *LocalAggregate)
      *LocalAggregate = 0;
    if (OuterAggregate && Amount > *OuterAggregate)
      *OuterAggregate = 0;
    return false;
  }
  constexpr bool exhausted() const { return Exhausted; }

private:
  size_t Remaining;
  size_t *LocalAggregate = nullptr;
  size_t *OuterAggregate = nullptr;
  bool Exhausted = false;
};

static_assert([] {
  ModuloEvidenceBudget Budget(2);
  return Budget.consume() && Budget.consume() && !Budget.consume() &&
         Budget.remaining() == 0 && Budget.exhausted();
}());

static size_t orderedEvidenceLookupWork(size_t Count) {
  size_t Work = 1;
  for (size_t N = Count; N > 1; N = N / 2 + N % 2)
    ++Work;
  return Work;
}

static_assert(
    ::neverd::limits::ir::kJumpTableResolverBoundsModuloProposalWork <=
    limits::kMaxJumpTableEvidenceWork);
static_assert(::neverd::limits::ir::
                  kJumpTableResolverBoundsModuloStructuralRetentionWork <=
              limits::kMaxJumpTableEvidenceWork);
static_assert(::neverd::limits::ir::kJumpTableResolverBoundsModuloDirectWork <=
              limits::kMaxJumpTableEvidenceWork);
static_assert(::neverd::limits::ir::kJumpTableResolverBoundsModuloReplayWork <=
              limits::kMaxJumpTableEvidenceWork);

static_assert(
    ::neverd::limits::ir::kJumpTableResolverBoundsMaxRetainedModuloProposalOps *
        2 <=
    ::neverd::limits::ir::kJumpTableResolverBoundsModuloProposalWork);

static constexpr std::optional<size_t>
moduloDomainEvidenceWork(uint32_t Bound, size_t ProducerCount,
                         size_t OccurrenceCount,
                         bool RequireProducerReachability) {
  if (Bound == 0 || OccurrenceCount == 0)
    return std::nullopt;
  const size_t Max = std::numeric_limits<size_t>::max();
  if (size_t(Bound) > (Max - ProducerCount) / 2)
    return std::nullopt;
  const size_t DomainAlternatives = ProducerCount + size_t(Bound) * 2;
  // Prepay both the public query representation and the resolver's mirrored
  // allowed-value/result storage.  This prevents a small query-count budget
  // from authorizing an unbounded alternatives allocation.
  if (DomainAlternatives > (Max - 3) / 2)
    return std::nullopt;
  // Each public query retains its query record plus result and per-query
  // completion bits.  Alternatives are mirrored once inside the resolver.
  size_t PerOccurrence = size_t{3} + DomainAlternatives * 2;
  if (RequireProducerReachability) {
    if (ProducerCount > (Max - 3) / 2)
      return std::nullopt;
    const size_t DependencyWork = size_t{3} + ProducerCount * 2;
    if (PerOccurrence > Max - DependencyWork)
      return std::nullopt;
    PerOccurrence += DependencyWork;
  }
  if (OccurrenceCount > Max / PerOccurrence)
    return std::nullopt;
  return OccurrenceCount * PerOccurrence;
}

constexpr std::optional<size_t> Modulo140ReplayWork =
    moduloDomainEvidenceWork(140, 1, 1, true);
static_assert(Modulo140ReplayWork && *Modulo140ReplayWork == 570);
static_assert(
    Modulo140ReplayWork &&
    *Modulo140ReplayWork + 140 + 2 <=
        ::neverd::limits::ir::kJumpTableResolverBoundsModuloReplayWork);
constexpr std::optional<size_t> Modulo2048BootstrapWork =
    moduloDomainEvidenceWork(2048, 1, 1, false);
static_assert(Modulo2048BootstrapWork &&
              *Modulo2048BootstrapWork > limits::kMaxJumpTableEvidenceWork);

std::optional<uint64_t> effectiveIntegerAndMask(uint64_t EncodedMask,
                                                uint16_t MaskSize,
                                                uint16_t DynamicSize,
                                                uint16_t OutputSize) {
  const std::optional<uint64_t> ConstantWidthMask = integerWidthMask(MaskSize);
  const std::optional<uint64_t> OutputWidthMask = integerWidthMask(OutputSize);
  const std::optional<uint64_t> DynamicWidthMask =
      integerWidthMask(DynamicSize);
  if (!ConstantWidthMask || !OutputWidthMask || !DynamicWidthMask)
    return std::nullopt;
  uint64_t Mask = (EncodedMask & *ConstantWidthMask) & *OutputWidthMask;
  if (DynamicSize < OutputSize)
    Mask &= *DynamicWidthMask;
  return Mask;
}

/// Count the run of consecutive absolute code-pointer relocation slots starting
/// at TableAddr, stepping by EntrySize.  The loader records such slots in
/// Img.CodePtrRelocSlots.  ScanComplete distinguishes a run ending at the
/// global limit from one that continues past it.
uint32_t countCodePtrRelocRun(const BinaryImage &Img, va_t TableAddr,
                              uint64_t EntryStride, bool *ScanComplete) {
  if (ScanComplete)
    *ScanComplete = true;
  if (EntryStride == 0 || Img.CodePtrRelocSlots.empty())
    return 0;
  uint32_t Run = 0;
  va_t VA = TableAddr;
  bool HasNextVA = true;
  while (Run < limits::kMaxJumpTableEntries) {
    if (!Img.CodePtrRelocSlots.count(VA))
      break;
    ++Run;
    if (EntryStride > InvalidVA - VA) {
      HasNextVA = false;
      break;
    }
    VA += EntryStride;
  }
  if (ScanComplete && Run == limits::kMaxJumpTableEntries && HasNextVA &&
      Img.CodePtrRelocSlots.count(VA))
    *ScanComplete = false;
  return Run;
}

static bool authenticatedSourceAnchorSpanMatches(
    const AuthenticatedSourceAnchorExemption &Exemption, va_t BaseAddr,
    uint64_t EntryStride, uint32_t Run) {
  if (EntryStride == 0 || Run == 0 || Exemption.CandidateBaseVA != BaseAddr ||
      Exemption.TargetVA == InvalidVA || Exemption.TargetOwnerVA == InvalidVA ||
      Exemption.EffectiveSourceVA == InvalidVA ||
      Exemption.SourceByteCount == 0 ||
      // An occurrence naming B that is adjusted to read A is not B's storage
      // consumer.  Suppressing B in that case would merge adjacent A/B runs.
      Exemption.TargetVA != Exemption.EffectiveSourceVA ||
      Exemption.EffectiveSourceVA < BaseAddr ||
      uint64_t(Run) > (InvalidVA - BaseAddr) / EntryStride ||
      Exemption.SourceByteCount > InvalidVA - Exemption.EffectiveSourceVA)
    return false;

  const va_t RunEnd = BaseAddr + uint64_t(Run) * EntryStride;
  const va_t SourceEnd =
      Exemption.EffectiveSourceVA + Exemption.SourceByteCount;
  return Exemption.EffectiveSourceVA < RunEnd && SourceEnd <= RunEnd;
}

bool authenticatedSourceAnchorExemptionMatches(
    const AuthenticatedSourceAnchorExemption &Exemption, va_t BaseAddr,
    uint64_t EntryStride, uint32_t Run, va_t FieldVA,
    const RelocatedAddressField &Field) {
  return Exemption.FieldVA == FieldVA && FieldVA != InvalidVA &&
         !Field.PCRelativeFromInstructionEnd &&
         Field.TargetVA == Exemption.TargetVA &&
         Field.TargetOwnerVA == Exemption.TargetOwnerVA &&
         authenticatedSourceAnchorSpanMatches(Exemption, BaseAddr, EntryStride,
                                              Run);
}

bool authenticatedSourceAnchorExemptionMatches(
    const AuthenticatedSourceAnchorExemption &Exemption, va_t BaseAddr,
    uint64_t EntryStride, uint32_t Run,
    const RelocatedInstructionAddressOccurrence &Occurrence) {
  if (Exemption.FieldVA != InvalidVA ||
      Occurrence.Authority != RelocatedInstructionAddressProofKind::
                                  AArch64RelocationFreeDataDereference ||
      Occurrence.FieldVA != InvalidVA ||
      Occurrence.TargetVA != Exemption.TargetVA ||
      Occurrence.TargetOwnerVA != Exemption.TargetOwnerVA ||
      Occurrence.Width == 0 ||
      Occurrence.Provenance != ConstantAddressProvenance::DataAddress ||
      !Occurrence.DefinesOutput || Occurrence.OutputMayDepend ||
      Occurrence.InstructionAddr == InvalidVA || Occurrence.OpSeq < 0 ||
      Occurrence.OutputOpcode == NdOp::NOP ||
      (!Occurrence.OutputWitness.isReg() &&
       !Occurrence.OutputWitness.isTemp()) ||
      Occurrence.OutputWitness.Size != Occurrence.Width ||
      Occurrence.SeedInstructionAddr == InvalidVA || Occurrence.SeedOpSeq < 0 ||
      Occurrence.SeedOpcode != NdOp::COPY ||
      !Occurrence.SeedInputWitness.isConst() ||
      Occurrence.SeedInputWitness.Provenance !=
          ConstantAddressProvenance::AddressFragment ||
      (!Occurrence.SeedOutputWitness.isReg() &&
       !Occurrence.SeedOutputWitness.isTemp()) ||
      Occurrence.ArithmeticProof.empty() ||
      Occurrence.DereferenceInstructionAddr == InvalidVA ||
      Occurrence.DereferenceOpSeq < 0 ||
      (Occurrence.DereferenceOpcode != NdOp::LOAD &&
       Occurrence.DereferenceOpcode != NdOp::STORE &&
       Occurrence.DereferenceOpcode != NdOp::INTRINSIC) ||
      Occurrence.DereferenceAccessSize == 0)
    return false;
  const RelocatedInstructionAddressArithmeticStep &Final =
      Occurrence.ArithmeticProof.back();
  if (Final.InstructionAddr != Occurrence.InstructionAddr ||
      Final.OpSeq != Occurrence.OpSeq ||
      Final.Opcode != Occurrence.OutputOpcode ||
      Final.OutputWitness != Occurrence.OutputWitness ||
      Occurrence.DereferenceAddressWitness.Size != Occurrence.Width)
    return false;
  return authenticatedSourceAnchorSpanMatches(Exemption, BaseAddr, EntryStride,
                                              Run);
}

bool canBoundCodePtrRun(va_t Target, va_t BaseAddr, uint64_t EntryStride,
                        uint32_t Run) {
  if (!EntryStride || !Run || Target <= BaseAddr)
    return false;
  const uint64_t Delta = Target - BaseAddr;
  return Delta / EntryStride < Run ||
         (Delta / EntryStride == Run && Delta % EntryStride == 0);
}

uint32_t boundCodePtrRunByNextAnchor(
    const BinaryImage &Img, va_t BaseAddr, uint64_t EntryStride, uint32_t Run,
    const std::set<va_t> &DecodedAnchors,
    const std::map<va_t, AuthenticatedSourceAnchorExemption>
        &AuthenticatedSources) {
  if (EntryStride == 0 || Run == 0)
    return Run;

  std::set<va_t> Anchors = Img.RelCodeTableAnchors;
  Anchors.insert(DecodedAnchors.begin(), DecodedAnchors.end());
  for (const auto &[FieldVA, Field] : Img.DataAddressRelocOperands) {
    if (Field.PCRelativeFromInstructionEnd ||
        !canBoundCodePtrRun(Field.TargetVA, BaseAddr, EntryStride, Run))
      continue;
    const auto Authenticated = AuthenticatedSources.find(FieldVA);
    const bool IsAuthenticated =
        Authenticated != AuthenticatedSources.end() &&
        authenticatedSourceAnchorExemptionMatches(
            Authenticated->second, BaseAddr, EntryStride, Run, FieldVA, Field);
    if (!IsAuthenticated && !Field.PCRelativeFromInstructionEnd &&
        Img.hasExecutableCodeOwnerAt(FieldVA) && Field.TargetVA != InvalidVA)
      Anchors.insert(Field.TargetVA);
  }

  // Only an anchor among the run's own slots can end it.  One past them names
  // another object, aligned however its owner is: MSVC places an i386 jump
  // table at whatever offset its function's code ends.
  for (auto It = Anchors.upper_bound(BaseAddr); It != Anchors.end(); ++It) {
    const va_t NextAnchor = *It;
    const uint64_t Delta = NextAnchor - BaseAddr;
    if (Delta / EntryStride >= Run)
      break;
    if (!Img.CodePtrRelocSlots.count(NextAnchor))
      continue;
    if (Delta % EntryStride != 0)
      return 0;
    return static_cast<uint32_t>(Delta / EntryStride);
  }
  return Run;
}

bool codePtrRelocRunHasExactBoundary(const BinaryImage &Img, va_t BaseAddr,
                                     uint64_t EntryStride, uint32_t Run,
                                     const std::set<va_t> &DecodedAnchors) {
  if (EntryStride == 0 || Run == 0 ||
      uint64_t(Run) > (InvalidVA - BaseAddr) / EntryStride)
    return false;
  const va_t End = BaseAddr + uint64_t(Run) * EntryStride;
  if (const std::optional<va_t> OwnerEnd = Img.mappedObjectOwnerEnd(BaseAddr);
      OwnerEnd && *OwnerEnd == End)
    return true;
  if (Img.RelCodeTableAnchors.count(End))
    return true;
  if (DecodedAnchors.count(End))
    return true;
  for (const auto &[FieldVA, Field] : Img.DataAddressRelocOperands)
    if (!Field.PCRelativeFromInstructionEnd && Field.TargetVA == End &&
        Img.hasExecutableCodeOwnerAt(FieldVA))
      return true;
  return false;
}

/// Count the run of consecutive PC-relative-to-code relocation slots starting
/// at the table base — the entries of a PIC `switch` jump table.
/// ScanComplete distinguishes a run ending at the global limit from one that
/// continues past it.
uint32_t countRelCodeRelocRun(const BinaryImage &Img, va_t TableAddr,
                              uint64_t EntryStride, bool *ScanComplete) {
  if (ScanComplete)
    *ScanComplete = true;
  if (EntryStride == 0 || Img.RelCodeRelocSlots.empty())
    return 0;
  uint32_t Run = 0;
  va_t VA = TableAddr;
  bool HasNextVA = true;
  while (Run < limits::kMaxJumpTableEntries) {
    if (!Img.RelCodeRelocSlots.count(VA))
      break;
    ++Run;
    if (EntryStride > InvalidVA - VA) {
      HasNextVA = false;
      break;
    }
    VA += EntryStride;
  }
  if (ScanComplete && Run == limits::kMaxJumpTableEntries && HasNextVA &&
      Img.RelCodeRelocSlots.count(VA))
    *ScanComplete = false;
  return Run;
}

/// Truncate a RelCodeReloc entry run so it stops at the next PIC jump-table
/// base anchor.  Two unguarded PIC tables laid out back-to-back in rodata share
/// one continuous RelCodeReloc entry run, so a raw run count from the first
/// table's base over-reads past its end into the second — recovering bogus
/// successor edges (each an entry of the second table decoded relative to the
/// first base) that misroute the first dispatch (§15.2 adjacent-unguarded-pic-
/// table).  The next table's own base anchor — a rodata VA a `lea`/`adrp+add`/
/// GOTOFF materializes AND itself a RelCodeReloc entry position (so a plain
/// string/constant `lea` never truncates a real table) — is this table's exact
/// end.  Returns the run capped to the distance to that anchor.
uint32_t boundRelRunByNextAnchor(const BinaryImage &Img, va_t BaseAddr,
                                 uint64_t EntryStride, uint32_t Run,
                                 const std::set<va_t> &DecodedAnchors) {
  if (EntryStride == 0 || Run == 0)
    return Run;
  va_t NextAnchor = 0;
  std::set<va_t> Anchors = Img.RelCodeTableAnchors;
  Anchors.insert(DecodedAnchors.begin(), DecodedAnchors.end());
  for (auto It = Anchors.upper_bound(BaseAddr); It != Anchors.end(); ++It)
    if (Img.RelCodeRelocSlots.count(*It)) {
      NextAnchor = *It;
      break;
    }
  if (NextAnchor <= BaseAddr)
    return Run;
  const uint64_t Delta = NextAnchor - BaseAddr;
  if (Delta % EntryStride != 0)
    return 0;
  const uint64_t Slots = Delta / EntryStride;
  if (Slots > std::numeric_limits<uint32_t>::max())
    return 0;
  uint32_t Cap = static_cast<uint32_t>(Slots);
  return std::min(Run, Cap);
}

//===----------------------------------------------------------------------===//
// evalLinearMultiple — read the integer multiplier of a single base value
//===----------------------------------------------------------------------===//

/// Decompose `V` into `base * Coef`, where Coef is built from the shift /
/// small-constant-multiply / add / subtract terms of one conceptual base.
/// Recovers the modulus N out of the `quotient * N` back-multiply clang emits
/// for `x % N` (rendered as shift/add/sub trees, e.g. q*7=(q<<3)-q,
/// q*9=(q<<3)+q, q*10=(q<<3)+(q<<1), or a direct `q*N` where N may live in a
/// register).  Any op that is not a multiplier-tree node (the magic
/// `(x*recip)>>s` quotient, a load, a param) terminates a branch as the base
/// with coefficient 1; the caller gates on a multiply being present and on the
/// recovered N matching the table's real entry count so this leniency cannot
/// misread an ordinary table.
class BoundedLinearMultipleEvaluator {
public:
  BoundedLinearMultipleEvaluator(const std::vector<LowOp> &Ops,
                                 ModuloEvidenceBudget &Budget)
      : Ops(Ops), Budget(Budget) {}

  bool evaluate(int FromIdx, NdVar Value, int64_t &Coefficient) {
    return evaluateImpl(FromIdx, Value, 0, Coefficient);
  }

  std::optional<int64_t> constant(int FromIdx, NdVar Value) {
    return constantImpl(FromIdx, Value, 0);
  }

  bool exhausted() const { return Exhausted; }

private:
  using Key = std::tuple<int, uint8_t, uint64_t, uint16_t>;
  enum class MemoState : uint8_t { Active, Failed, Done };
  struct MemoEntry {
    MemoState State = MemoState::Active;
    int64_t Value = 0;
  };

  static Key key(int FromIdx, const NdVar &Value) {
    return {FromIdx, static_cast<uint8_t>(Value.Space), Value.Offset,
            Value.Size};
  }

  bool consume(size_t Amount = 1) {
    if (Budget.consume(Amount))
      return true;
    Exhausted = true;
    return false;
  }

  std::optional<int> reachingDef(int FromIdx, const NdVar &Value) {
    for (int I = FromIdx; I >= 0; --I) {
      if (!consume())
        return std::nullopt;
      const NdVar &Output = Ops[I].Output;
      if (Output.Space == Value.Space && Output.Offset == Value.Offset)
        return I;
    }
    return std::nullopt;
  }

  static bool checkedCoefficient(llvm::APInt Value, int64_t &Out) {
    if (!Value.isSignedIntN(64))
      return false;
    Out = Value.trunc(64).getSExtValue();
    return true;
  }

  static llvm::APInt wideSigned(int64_t Value) {
    return llvm::APInt(64, static_cast<uint64_t>(Value),
                       /*isSigned=*/false, /*implicitTrunc=*/true)
        .sext(128);
  }

  std::optional<int64_t> constantImpl(int FromIdx, NdVar Value, int Depth) {
    if (!consume() || Depth > limits::kMaxQuasiCopyDepth)
      return std::nullopt;
    if (Value.isConst()) {
      if (Value.Offset >
          static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        return std::nullopt;
      return static_cast<int64_t>(Value.Offset);
    }
    if (!Value.isReg() && !Value.isTemp())
      return std::nullopt;

    const Key K = key(FromIdx, Value);
    auto [It, Inserted] = ConstantMemo.try_emplace(K);
    if (!Inserted) {
      if (It->second.State == MemoState::Done)
        return It->second.Value;
      return std::nullopt;
    }
    const std::optional<int> Definition = reachingDef(FromIdx, Value);
    if (!Definition) {
      It->second.State = MemoState::Failed;
      return std::nullopt;
    }
    const LowOp &Op = Ops[*Definition];
    // x86 materializes even an immediate shift count as `imm & (width-1)`.
    // Fold only a fully proved constant AND so dynamic masked shifts remain
    // outside the exact multiplier recipe.
    if (Op.Opcode == NdOp::INT_AND) {
      if (Op.NumInputs < 2 || Op.Output.Size == 0 ||
          Op.Output.Size > sizeof(uint64_t)) {
        It->second.State = MemoState::Failed;
        return std::nullopt;
      }
      const std::optional<int64_t> Left =
          constantImpl(*Definition - 1, Op.Inputs[0], Depth + 1);
      const std::optional<int64_t> Right =
          constantImpl(*Definition - 1, Op.Inputs[1], Depth + 1);
      const std::optional<uint64_t> Mask = integerWidthMask(Op.Output.Size);
      if (!Left || !Right || !Mask) {
        It->second.State = MemoState::Failed;
        return std::nullopt;
      }
      const uint64_t Result =
          (static_cast<uint64_t>(*Left) & static_cast<uint64_t>(*Right)) &
          *Mask;
      if (Result > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        It->second.State = MemoState::Failed;
        return std::nullopt;
      }
      It->second.State = MemoState::Done;
      It->second.Value = static_cast<int64_t>(Result);
      return It->second.Value;
    }
    if ((Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT &&
         Op.Opcode != NdOp::INT_SEXT) ||
        Op.NumInputs < 1) {
      It->second.State = MemoState::Failed;
      return std::nullopt;
    }
    const std::optional<int64_t> Result =
        constantImpl(*Definition - 1, Op.Inputs[0], Depth + 1);
    if (!Result) {
      It->second.State = MemoState::Failed;
      return std::nullopt;
    }
    It->second.State = MemoState::Done;
    It->second.Value = *Result;
    return Result;
  }

  bool evaluateImpl(int FromIdx, NdVar Value, int Depth, int64_t &Coefficient) {
    if (!consume() || Depth > limits::kMaxModuloDecompDepth ||
        (!Value.isReg() && !Value.isTemp()))
      return false;

    const Key K = key(FromIdx, Value);
    auto [It, Inserted] = LinearMemo.try_emplace(K);
    if (!Inserted) {
      if (It->second.State != MemoState::Done)
        return false;
      Coefficient = It->second.Value;
      return true;
    }
    auto fail = [&]() {
      It->second.State = MemoState::Failed;
      return false;
    };
    auto finish = [&](int64_t Result) {
      It->second.State = MemoState::Done;
      It->second.Value = Result;
      Coefficient = Result;
      return true;
    };

    const std::optional<int> Definition = reachingDef(FromIdx, Value);
    if (!Definition) {
      if (Exhausted)
        return fail();
      return finish(1); // No definition in the slice: the base itself.
    }
    const int D = *Definition;
    const LowOp &Op = Ops[D];
    auto isVar = [](const NdVar &X) { return X.isReg() || X.isTemp(); };
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      if (Op.NumInputs >= 1 && isVar(Op.Inputs[0])) {
        int64_t Inner = 0;
        return evaluateImpl(D - 1, Op.Inputs[0], Depth + 1, Inner)
                   ? finish(Inner)
                   : fail();
      }
      return finish(1); // COPY of a constant: a materialised base.
    case NdOp::SUBBYTES:
      if (Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
          Op.Inputs[1].Offset == 0 && isVar(Op.Inputs[0])) {
        int64_t Inner = 0;
        return evaluateImpl(D - 1, Op.Inputs[0], Depth + 1, Inner)
                   ? finish(Inner)
                   : fail();
      }
      return fail();
    case NdOp::INT_LEFT:
      if (Op.NumInputs >= 2 && isVar(Op.Inputs[0])) {
        const std::optional<int64_t> Shift =
            constantImpl(D - 1, Op.Inputs[1], 0);
        if (!Shift || *Shift < 0 || *Shift >= 32)
          return fail();
        int64_t Inner = 0;
        int64_t Result = 0;
        if (!evaluateImpl(D - 1, Op.Inputs[0], Depth + 1, Inner) ||
            !checkedCoefficient(wideSigned(Inner).shl(*Shift), Result))
          return fail();
        return finish(Result);
      }
      return fail();
    case NdOp::INT_MULT: {
      for (int ConstantSide = 0;
           ConstantSide < Op.NumInputs && ConstantSide < 2; ++ConstantSide) {
        const int BaseSide = 1 - ConstantSide;
        if (BaseSide >= Op.NumInputs || !isVar(Op.Inputs[BaseSide]))
          continue;
        const std::optional<int64_t> Constant =
            constantImpl(D - 1, Op.Inputs[ConstantSide], 0);
        if (!Constant) {
          if (Exhausted)
            return fail();
          continue;
        }
        int64_t Base = 0;
        int64_t Result = 0;
        if (!evaluateImpl(D - 1, Op.Inputs[BaseSide], Depth + 1, Base) ||
            !checkedCoefficient(wideSigned(Base) * wideSigned(*Constant),
                                Result))
          return fail();
        return finish(Result);
      }
      return finish(1); // q*recip: the quotient-producing base.
    }
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      if (Op.NumInputs >= 2 && isVar(Op.Inputs[0]) && isVar(Op.Inputs[1])) {
        int64_t Left = 0;
        int64_t Right = 0;
        int64_t Result = 0;
        if (!evaluateImpl(D - 1, Op.Inputs[0], Depth + 1, Left) ||
            !evaluateImpl(D - 1, Op.Inputs[1], Depth + 1, Right))
          return fail();
        const llvm::APInt Combined = Op.Opcode == NdOp::INT_ADD
                                         ? wideSigned(Left) + wideSigned(Right)
                                         : wideSigned(Left) - wideSigned(Right);
        if (!checkedCoefficient(Combined, Result))
          return fail();
        return finish(Result);
      }
      return fail();
    default:
      return finish(1); // A non-multiplier op is the conceptual base.
    }
  }

  const std::vector<LowOp> &Ops;
  ModuloEvidenceBudget &Budget;
  bool Exhausted = false;
  std::map<Key, MemoEntry> LinearMemo;
  std::map<Key, MemoEntry> ConstantMemo;
};

//===----------------------------------------------------------------------===//
// inferBoundsFromModulo — bound a `switch(x % N)` table from its remainder
//===----------------------------------------------------------------------===//

/// A power-of-two modulo switch (`switch(x % 2^k)` / `switch(x & (2^k-1))`)
/// lowers the index to `and $(2^k-1)` with no `cmp` range guard.  When such a
/// table sits adjacent to another in rodata the two form one continuous
/// relocation run, so the run-length count over-reads the first table into the
/// second — fabricating bogus successor edges (and, with x87 residents, an
/// unbalanced stack the TOP propagation cannot reconcile).  The mask is a hard
/// upper bound on the index: it confines it to [0, M].  A following `-c` (clang
/// emits `dec` when a peeled iteration proved the low cases dead) lowers the
/// top index to M-c, so the table holds at most (M + Offset) + 1 entries.
/// Returns that bound, or 0 when the index does not reduce to a clean low-bit
/// mask.
uint32_t CFGBuilder::inferBoundsFromMaskWithAbsoluteProof(
    const InsnRecord &Rec, const JumpTableInfo &Info, bool AllowNonContiguous,
    bool *IncompleteIndexDomain, bool *UsedNonContiguous,
    std::vector<uint32_t> *FeasibleCoordinates,
    std::vector<JumpTableMaskKnownOneWitness> *KnownOneWitnesses,
    bool RequireProducerReachability,
    const std::vector<va_t> *CandidateTargetsOverride,
    const std::set<va_t> *ReachableInstructions, bool AllowFixedPointBootstrap,
    bool AllowRawDenseShortcut, size_t *AggregateEvidenceBudget,
    bool *SemanticIndexDomainAmbiguous,
    const JumpTableExactConsumerGroup *ExactConsumerGroup,
    const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides,
    const JumpTableStorageRange *CertifiedSiblingRuntimeStorage,
    std::optional<va_t> *ExactFiniteRelativeSingletonTarget,
    bool *ExactFiniteRelativeClosureUnknown,
    bool RetainProvisionalRelativeEdges,
    bool AllowInlineZeroCapacityBoundedReplay,
    uint32_t InlineRelativeReadableCapacity,
    const JumpTableStorageRange *OwnPublishedRuntimeStorage,
    std::optional<ExactFiniteAbsoluteSingletonProof> *AbsoluteSingletonProof)
    const {
  if (IncompleteIndexDomain)
    *IncompleteIndexDomain = false;
  if (SemanticIndexDomainAmbiguous)
    *SemanticIndexDomainAmbiguous = false;
  if (UsedNonContiguous)
    *UsedNonContiguous = false;
  if (FeasibleCoordinates)
    FeasibleCoordinates->clear();
  if (KnownOneWitnesses)
    KnownOneWitnesses->clear();
  if (ExactFiniteRelativeSingletonTarget)
    ExactFiniteRelativeSingletonTarget->reset();
  if (ExactFiniteRelativeClosureUnknown)
    *ExactFiniteRelativeClosureUnknown = false;
  if (AbsoluteSingletonProof)
    AbsoluteSingletonProof->reset();
  // A stable self replay proves the domain over this dispatch's own published
  // targets, so it never enters the candidate-local fixed point below.  A
  // state machine whose next state is computed in its case bodies is proved
  // only by that fixed point, and its replay fails while another machine it
  // borrows an edge from is still provisional.  Keep a restricted replay that
  // succeeds.  When it fails, replay the table the way any published table is
  // replayed: from the entry, never reading its own targets (the published
  // fallback below refuses rather than certify them), its published runtime
  // range or retained provisional edges.  That attempt spends a copy of the
  // account, and unless it proves the domain it also restores this branch's
  // exploration request, its only other effect, so the caller handles the
  // restricted failure exactly as before.
  if (AllowFixedPointBootstrap && RequireProducerReachability &&
      CandidateTargetsOverride && ReachableInstructions &&
      AggregateEvidenceBudget) {
    const uint32_t Restricted = inferBoundsFromMaskWithAbsoluteProof(
        Rec, Info, AllowNonContiguous, IncompleteIndexDomain, UsedNonContiguous,
        FeasibleCoordinates, KnownOneWitnesses, RequireProducerReachability,
        CandidateTargetsOverride, ReachableInstructions,
        /*AllowFixedPointBootstrap=*/false, AllowRawDenseShortcut,
        AggregateEvidenceBudget, SemanticIndexDomainAmbiguous,
        ExactConsumerGroup, CertifiedEdgeOverrides,
        CertifiedSiblingRuntimeStorage, ExactFiniteRelativeSingletonTarget,
        ExactFiniteRelativeClosureUnknown, RetainProvisionalRelativeEdges,
        AllowInlineZeroCapacityBoundedReplay, InlineRelativeReadableCapacity,
        OwnPublishedRuntimeStorage, AbsoluteSingletonProof);
    if (Restricted != 0 && !(IncompleteIndexDomain && *IncompleteIndexDomain) &&
        !(SemanticIndexDomainAmbiguous && *SemanticIndexDomainAmbiguous))
      return Restricted;
    size_t EntryBudget = *AggregateEvidenceBudget;
    const auto Explored = CandidateFixedPointExplorationTargets.find(Rec.Addr);
    const size_t SnapshotWork =
        Explored == CandidateFixedPointExplorationTargets.end()
            ? 1
            : Explored->second.Targets.size() + 1;
    if (SnapshotWork > EntryBudget)
      return Restricted;
    EntryBudget -= SnapshotWork;
    std::optional<CandidateFixedPointExploration> SavedExploration;
    if (Explored != CandidateFixedPointExplorationTargets.end())
      SavedExploration = Explored->second;
    const size_t SavedExplorationPeak =
        MaxCandidateFixedPointExplorationTargetCountForTesting;
    bool EntryIncomplete = false;
    bool EntryAmbiguous = false;
    bool EntryNonContiguous = false;
    std::vector<uint32_t> EntryCoordinates;
    std::vector<JumpTableMaskKnownOneWitness> EntryWitnesses;
    std::optional<va_t> EntrySingleton;
    bool EntryClosureUnknown = false;
    std::optional<ExactFiniteAbsoluteSingletonProof> EntryAbsoluteSingleton;
    const uint32_t Entry = inferBoundsFromMaskWithAbsoluteProof(
        Rec, Info, AllowNonContiguous, &EntryIncomplete, &EntryNonContiguous,
        FeasibleCoordinates ? &EntryCoordinates : nullptr,
        KnownOneWitnesses ? &EntryWitnesses : nullptr,
        RequireProducerReachability, /*CandidateTargetsOverride=*/nullptr,
        /*ReachableInstructions=*/nullptr, /*AllowFixedPointBootstrap=*/true,
        AllowRawDenseShortcut, &EntryBudget, &EntryAmbiguous,
        ExactConsumerGroup, CertifiedEdgeOverrides,
        CertifiedSiblingRuntimeStorage,
        ExactFiniteRelativeSingletonTarget ? &EntrySingleton : nullptr,
        ExactFiniteRelativeClosureUnknown ? &EntryClosureUnknown : nullptr,
        /*RetainProvisionalRelativeEdges=*/false,
        AllowInlineZeroCapacityBoundedReplay, InlineRelativeReadableCapacity,
        /*OwnPublishedRuntimeStorage=*/nullptr,
        AbsoluteSingletonProof ? &EntryAbsoluteSingleton : nullptr);
    if (Entry == 0 || EntryIncomplete || EntryAmbiguous) {
      if (SavedExploration)
        CandidateFixedPointExplorationTargets.insert_or_assign(
            Rec.Addr, std::move(*SavedExploration));
      else
        CandidateFixedPointExplorationTargets.erase(Rec.Addr);
      MaxCandidateFixedPointExplorationTargetCountForTesting =
          SavedExplorationPeak;
      return Restricted;
    }
    *AggregateEvidenceBudget = EntryBudget;
    if (IncompleteIndexDomain)
      *IncompleteIndexDomain = false;
    if (SemanticIndexDomainAmbiguous)
      *SemanticIndexDomainAmbiguous = false;
    if (UsedNonContiguous)
      *UsedNonContiguous = EntryNonContiguous;
    if (FeasibleCoordinates)
      *FeasibleCoordinates = std::move(EntryCoordinates);
    if (KnownOneWitnesses)
      *KnownOneWitnesses = std::move(EntryWitnesses);
    if (ExactFiniteRelativeSingletonTarget)
      *ExactFiniteRelativeSingletonTarget = EntrySingleton;
    if (ExactFiniteRelativeClosureUnknown)
      *ExactFiniteRelativeClosureUnknown = EntryClosureUnknown;
    if (AbsoluteSingletonProof)
      *AbsoluteSingletonProof = EntryAbsoluteSingleton;
    return Entry;
  }
  size_t LocalWorkBudget = limits::kMaxJumpTableMaskCoreEvidenceWork;
  size_t OwnedEvidenceBudget =
      std::min<size_t>(limits::kMaxJumpTableMaskFixedPointEvidenceWork,
                       MaskFixedPointEvidenceBudgetForTesting.value_or(
                           limits::kMaxJumpTableMaskFixedPointEvidenceWork));
  size_t *EvidenceBudget =
      AggregateEvidenceBudget ? AggregateEvidenceBudget : &OwnedEvidenceBudget;
  auto consumeBudget = [&](size_t &Budget, size_t Amount) {
    if (Amount > Budget) {
      Budget = 0;
      if (IncompleteIndexDomain)
        *IncompleteIndexDomain = true;
      return false;
    }
    Budget -= Amount;
    return true;
  };
  auto consumeBudgetProducts =
      [&](std::initializer_list<std::pair<size_t, size_t>> Products) {
        const size_t Max = std::numeric_limits<size_t>::max();
        size_t Total = 0;
        for (const auto &[Count, Cost] : Products) {
          if (Count != 0 && Cost > Max / Count)
            return consumeBudget(*EvidenceBudget, Max);
          const size_t Product = Count * Cost;
          if (Product > Max - Total)
            return consumeBudget(*EvidenceBudget, Max);
          Total += Product;
        }
        return consumeBudget(*EvidenceBudget, Total);
      };
  auto consumeBudgetFactorProduct = [&](std::initializer_list<size_t> Factors) {
    const size_t Max = std::numeric_limits<size_t>::max();
    size_t Product = 1;
    for (size_t Factor : Factors) {
      if (Factor != 0 && Product > Max / Factor)
        return consumeBudget(*EvidenceBudget, Max);
      Product *= Factor;
    }
    return consumeBudget(*EvidenceBudget, Product);
  };
  // Mirror the canonical JumpTableInfo traversal charge before a fixed-point
  // snapshot copies any attacker-shaped dynamic field.  Each retained element
  // and its later destruction are paid before the copy is constructed.
  auto consumeInfoCopy = [&](const JumpTableInfo &Candidate) {
    if (!consumeBudgetProducts(
            {{Candidate.AuthenticatedMaskCoordinates.size(), 2},
             {Candidate.AuthenticatedMaskKnownOneWitnesses.size(), 2},
             {Candidate.StorageRanges.size(), 2},
             {Candidate.SuppressibleRelocationSlots.size(), 2},
             {Candidate.IndexValueAlternatives.size(), 2},
             {Candidate.TargetLoads.size(), 2},
             {Candidate.AuthenticatedFrameStorage.Initializers.size(), 2},
             {Candidate.AuthenticatedStorageConsumers.size(), 2},
             {Candidate.LoadRoles.size(), 2},
             {Candidate.EntryIndices.size(), 2},
             {Candidate.RuntimeCaseLabels.size(), 2},
             {Candidate.RuntimeSlotIndices.size(), 2},
             {Candidate.ExplicitTargets.size(), 2}}))
      return false;
    for (const JumpTableFrameInitializerChunk &Initializer :
         Candidate.AuthenticatedFrameStorage.Initializers)
      if (!consumeBudgetProducts({{Initializer.StaticSources.size(), 2}}))
        return false;
    for (const JumpTableLoadRole &Role : Candidate.LoadRoles) {
      if (!consumeBudgetProducts({{Role.AllowedBases.size(), 2},
                                  {Role.Indices.size(), 2},
                                  {Role.FrameStorage.Initializers.size(), 2}}))
        return false;
      for (const JumpTableFrameInitializerChunk &Initializer :
           Role.FrameStorage.Initializers)
        if (!consumeBudgetProducts({{Initializer.StaticSources.size(), 2}}))
          return false;
    }
    return consumeBudget(*EvidenceBudget, 1);
  };
  auto consumeWork = [&](size_t Amount) {
    // The ordinary proposal search keeps its historic per-core ceiling, but
    // every retained item/query also consumes the invocation-wide account.
    // A recursive core therefore cannot refresh either the graph allowance or
    // a second unmetered fallback after the candidate-local fixed point.
    if (Amount > LocalWorkBudget) {
      LocalWorkBudget = 0;
      if (IncompleteIndexDomain)
        *IncompleteIndexDomain = true;
      return false;
    }
    if (!consumeBudget(*EvidenceBudget, Amount)) {
      LocalWorkBudget = 0;
      return false;
    }
    LocalWorkBudget -= Amount;
    return true;
  };
  auto consumeWorkProducts =
      [&](std::initializer_list<std::pair<size_t, size_t>> Products) {
        // Query construction frequently retains a cross-product (for example,
        // one alternatives vector per index occurrence).  Compute that charge
        // before reserving or copying any attacker-shaped vectors.  Overflow is
        // evidence exhaustion, not permission to continue with a wrapped cost.
        const size_t Max = std::numeric_limits<size_t>::max();
        size_t Total = 0;
        for (const auto &[Count, Cost] : Products) {
          if (Count != 0 && Cost > Max / Count)
            return consumeWork(Max);
          const size_t Product = Count * Cost;
          if (Product > Max - Total)
            return consumeWork(Max);
          Total += Product;
        }
        return consumeWork(Total);
      };
  auto failGraphIncomplete = [&]() -> uint32_t {
    if (IncompleteIndexDomain)
      *IncompleteIndexDomain = true;
    return 0;
  };
  const bool HasFallbackIndexOccurrence =
      Info.IndexValueAlternatives.empty() && Info.IndexValueAtUse.Size != 0 &&
      Info.IndexUseAddr != InvalidVA && Info.IndexUseSeq >= 0;
  const size_t IndexOccurrenceCount =
      Info.IndexValueAlternatives.empty()
          ? (HasFallbackIndexOccurrence ? size_t{1} : size_t{0})
          : Info.IndexValueAlternatives.size();
  // Retain and validate the exact occurrence batch under both the per-core and
  // invocation-wide accounts.  The synthesized fallback is part of the same
  // prospective batch and cannot bypass either ceiling.
  if (!consumeWorkProducts(
          {{IndexOccurrenceCount, 1}, {IndexOccurrenceCount, 1}}))
    return 0;
  std::vector<JumpTableValueOccurrence> IndexOccurrences =
      Info.IndexValueAlternatives;
  if (HasFallbackIndexOccurrence)
    IndexOccurrences.push_back({Info.IndexValueAtUse, Info.IndexUseAddr,
                                Info.IndexUseSeq, Info.IndexValueDefinedAtUse});
  if (IndexOccurrences.empty())
    return 0;
  // Index occurrences describe values consumed by the table-address
  // expression.  A producer occurrence would require resolving immediately
  // after the defining op, while JumpTableValueQuery candidates are resolved
  // immediately before their use.  Current table strategies record index
  // inputs, so reject any incomplete producer-shaped metadata rather than
  // silently changing that contract here.
  if (std::any_of(IndexOccurrences.begin(), IndexOccurrences.end(),
                  [](const JumpTableValueOccurrence &Occurrence) {
                    return Occurrence.DefinedAtPoint ||
                           Occurrence.Value.Size == 0 ||
                           Occurrence.Addr == InvalidVA || Occurrence.Seq < 0;
                  }))
    return 0;

  constexpr uint32_t kMaskDomainResolverDepthLimit =
      limits::kMaxJumpTableLargeExpressionRoleResolverDepth;
  ResolverQueryScope QueryScope(*this);
  auto matchForTargets =
      [&](const std::vector<JumpTableValueQuery> &Queries,
          const std::vector<va_t> *Targets, size_t *SharedBudget,
          bool *AnalysisComplete = nullptr,
          std::vector<bool> *QueryAnalysisComplete = nullptr) {
        return tableValuesMatchAtUses(
            Queries, AnalysisComplete, QueryAnalysisComplete, Rec.Addr, Targets,
            SharedBudget, limits::kMaxJumpTableMaskMatchEvidenceWork,
            /*CandidateBranchesSharingTargets=*/nullptr,
            /*QueryUnsignedFeasibleMasks=*/nullptr,
            kMaskDomainResolverDepthLimit, CertifiedEdgeOverrides,
            /*UseGroupContext=*/true, &QueryScope);
      };
  auto matchAtUses = [&](const std::vector<JumpTableValueQuery> &Queries,
                         bool *AnalysisComplete = nullptr,
                         std::vector<bool> *QueryAnalysisComplete = nullptr) {
    return matchForTargets(Queries, CandidateTargetsOverride, EvidenceBudget,
                           AnalysisComplete, QueryAnalysisComplete);
  };

  auto exactFiniteCoordinatesForTargets =
      [&](uint32_t CandidateCapacity, const std::vector<va_t> *Targets,
          const std::vector<JumpTableValueOccurrence> &Occurrences,
          const std::vector<va_t> *OccurrenceBranches,
          const std::set<va_t> *SharedTargetBranches,
          size_t MinimumPresentBranches, bool *AnalysisIncomplete,
          const CFGBuilder *QueryGraph)
      -> std::optional<std::vector<uint32_t>> {
    if (AnalysisIncomplete)
      *AnalysisIncomplete = false;
    // A long physical run may still use only a small exact selector
    // domain. The query must prove this ceiling before enumerating it;
    // a feasible value outside the ceiling rejects the entire proof.
    const uint32_t QueryCapacity = std::min(
        CandidateCapacity,
        ::neverd::limits::ir::
            kJumpTableResolverBoundsCFGBuilderInferBoundsFromMaskWithAbsoluteProofExactFiniteCoordinatesForTargetsQueryCapacityMinArgument2);
    if (OccurrenceBranches &&
        OccurrenceBranches->size() != Occurrences.size()) {
      if (IncompleteIndexDomain)
        *IncompleteIndexDomain = true;
      return std::nullopt;
    }
    // Each consumer owns one presence query and one complete finite-set
    // query.  The latter symbolizes the resolver DAG once, proves the
    // upper bound, then enumerates every coordinate in that same solver
    // context; it does not rebuild graph/value evidence N times.
    constexpr size_t QueriesPerOccurrence = 2;
    if (Occurrences.size() >
        std::numeric_limits<size_t>::max() / QueriesPerOccurrence) {
      consumeBudget(*EvidenceBudget, std::numeric_limits<size_t>::max());
      return std::nullopt;
    }
    const size_t QueryCount = Occurrences.size() * QueriesPerOccurrence;
    // Each retained query owns its outer vector element plus the fixed
    // construction/destruction lifetime of its four embedded vectors.
    // The concrete output vectors are charged inside
    // tableValuesMatchAtUses; the caller separately prepays every scan
    // and its own finite-domain containers below.
    constexpr size_t QueryOuterStorageAndLifetimeWork = 3;
    constexpr size_t EmbeddedVectorFixedLifetimeWork = 2;
    constexpr size_t EmbeddedVectorCount = 4;
    constexpr size_t QueryConstructionWork = 1;
    constexpr size_t WorkPerQuery =
        QueryOuterStorageAndLifetimeWork +
        EmbeddedVectorCount * EmbeddedVectorFixedLifetimeWork +
        QueryConstructionWork;
    if (!consumeBudgetProducts({{QueryCount, WorkPerQuery}}) ||
        !consumeBudget(*EvidenceBudget, 2))
      return std::nullopt;
    std::vector<JumpTableValueQuery> Queries;
    Queries.reserve(QueryCount);
    for (const JumpTableValueOccurrence &Index : Occurrences) {
      JumpTableValueQuery Present;
      Present.Candidate = Index.Value;
      Present.UseAddr = Index.Addr;
      Present.UseSeq = Index.Seq;
      Present.Relation = JumpTableValueRelation::ResolvableValue;
      Queries.push_back(std::move(Present));

      JumpTableValueQuery Feasible;
      Feasible.Candidate = Index.Value;
      Feasible.UseAddr = Index.Addr;
      Feasible.UseSeq = Index.Seq;
      Feasible.Relation = JumpTableValueRelation::UnsignedFeasibleSet;
      Feasible.UnsignedUpperBound = QueryCapacity;
      Queries.push_back(std::move(Feasible));
    }
    std::vector<bool> QueryComplete;
    std::vector<JumpTableFeasibleSet> FeasibleMasks;
    const std::vector<bool> Matches = QueryGraph->tableValuesMatchAtUses(
        Queries, nullptr, &QueryComplete, Rec.Addr, Targets, EvidenceBudget,
        /*LocalMatchEvidenceLimit=*/0, SharedTargetBranches, &FeasibleMasks,
        kMaskDomainResolverDepthLimit, CertifiedEdgeOverrides,
        /*UseGroupContext=*/true, &QueryScope);
    if (!consumeBudgetProducts({{QueryCount, 2}}))
      return std::nullopt;
    if (Matches.size() != Queries.size() ||
        QueryComplete.size() != Queries.size() ||
        FeasibleMasks.size() != Queries.size() ||
        std::any_of(QueryComplete.begin(), QueryComplete.end(),
                    [](bool Complete) { return !Complete; })) {
      // A missing occurrence is a completed false match above.  A query
      // explicitly marked incomplete means solver/depth/local evidence
      // ran out and must remain fail-closed for both the initial seed and
      // every required replay.
      if (AnalysisIncomplete)
        *AnalysisIncomplete = true;
      return std::nullopt;
    }
    if (!consumeBudgetProducts(
            {{QueryCapacity, 3},
             {Occurrences.size(), 2},
             {Occurrences.size(),
              orderedEvidenceLookupWork(Occurrences.size()) + 4}}) ||
        !consumeBudgetFactorProduct({Occurrences.size(), QueryCapacity}) ||
        !consumeBudget(*EvidenceBudget, 4))
      return std::nullopt;
    std::vector<bool> Seen(QueryCapacity, false);
    std::set<va_t> PresentBranches;
    for (size_t Occurrence = 0; Occurrence < Occurrences.size(); ++Occurrence) {
      const size_t Begin = Occurrence * QueriesPerOccurrence;
      if (!Matches[Begin])
        continue;
      PresentBranches.insert(
          OccurrenceBranches ? (*OccurrenceBranches)[Occurrence] : Rec.Addr);
      if (!Matches[Begin + 1] || FeasibleMasks[Begin + 1].none())
        return std::nullopt;
      for (uint32_t Coordinate = 0; Coordinate < QueryCapacity; ++Coordinate) {
        if (!FeasibleMasks[Begin + 1].test(Coordinate))
          continue;
        Seen[Coordinate] = true;
      }
    }
    if (PresentBranches.size() < MinimumPresentBranches)
      return std::vector<uint32_t>{};
    if (!consumeBudgetProducts({{QueryCapacity, 4}}) ||
        !consumeBudget(*EvidenceBudget, 2))
      return std::nullopt;
    std::vector<uint32_t> Coordinates;
    Coordinates.reserve(QueryCapacity);
    for (uint32_t Coordinate = 0; Coordinate < QueryCapacity; ++Coordinate)
      if (Seen[Coordinate])
        Coordinates.push_back(Coordinate);
    return Coordinates;
  };

  // A shared computed-goto dispatch may start from one literal selector and
  // acquire additional masked selectors only after that literal edge opens a
  // case block.  Proving against the final provisional edge set in one pass is
  // circular: an otherwise unreachable case could donate the mask that makes
  // its own edge appear valid.  Compute the least candidate-local fixed point
  // instead.  Vector-reduction selectors can carry the same deep expression
  // through the direct, raw-dense, reachability, and final dependency batches;
  // every batch therefore shares the large-expression resolver-depth ceiling
  // above while continuing to debit this invocation's unchanged evidence
  // accounts.  Each iteration resolves values in a graph containing only the
  // coordinates authorized by earlier iterations, then rebuilds reachability
  // before admitting another domain.  The bounded physical run supplies the
  // coordinate-to-target map only; it never supplies selector authority.
  bool FixedPointGateIncomplete = false;
  std::optional<uint64_t> FixedPointAddressScale;
  const uint32_t ReadableCapacity = Info.PhysicalCapacity != 0
                                        ? Info.PhysicalCapacity
                                        : InlineRelativeReadableCapacity;
  if (AllowFixedPointBootstrap && !CandidateTargetsOverride &&
      !ReachableInstructions && CurrentImg && ReadableCapacity >= 2 &&
      ReadableCapacity <= limits::kMaxJumpTableEntries && [&] {
        const uint64_t PhysicalStride =
            Info.EntryStride != 0 ? Info.EntryStride : Info.EntrySize;
        std::optional<uint64_t> AddressScale;
        for (const JumpTableLoadRole &Role : Info.LoadRoles) {
          if (!consumeWorkProducts({{1, 1}, {Role.AllowedBases.size(), 1}})) {
            FixedPointGateIncomplete = true;
            return false;
          }
          if (Role.IsLiteralCoordinate)
            continue;
          if (Role.LoadWidth != Info.EntrySize || Role.AddressScale == 0 ||
              std::find(Role.AllowedBases.begin(), Role.AllowedBases.end(),
                        Info.BaseAddr) == Role.AllowedBases.end())
            continue;
          if (AddressScale && *AddressScale != Role.AddressScale)
            return false;
          AddressScale = Role.AddressScale;
        }
        // The fixed-point target vector is indexed by physical slot.  Most
        // selectors name that slot directly; a pre-scaled selector instead
        // names its byte offset and is mapped through the independently
        // authenticated address scale below.
        const bool DirectCoordinates = AddressScale && PhysicalStride != 0 &&
                                       *AddressScale == PhysicalStride;
        const bool PreScaledCoordinates =
            AddressScale && PhysicalStride != 0 && Info.PreScaledIndex &&
            *AddressScale == 1 && Info.Stride == PhysicalStride;
        if (DirectCoordinates || PreScaledCoordinates)
          FixedPointAddressScale = AddressScale;
        return FixedPointAddressScale.has_value();
      }()) {
    // One top-level candidate owns one aggregate allowance.  All seed
    // queries, graph snapshots, iterations, recursive core proofs, and precise
    // replay below share this same balance.  A resolver stage may examine
    // several unrelated candidate branches; letting an earlier candidate
    // consume a stage-global balance would make later proofs depend on map
    // iteration order rather than their own evidence.
    // The bounded physical read needs only scalar layout fields.  Copying the
    // full candidate here would retain and later destroy every dynamic proof
    // vector before any fixed-point evidence charge.
    JumpTableInfo Physical;
    Physical.ExchangeMode = Info.ExchangeMode;
    Physical.KeepsState = Info.KeepsState;
    Physical.BaseAddr = Info.BaseAddr;
    Physical.HasBaseAddr = Info.HasBaseAddr;
    Physical.EntrySize = Info.EntrySize;
    Physical.EntryStride = Info.EntryStride;
    Physical.IsRelative = Info.IsRelative;
    Physical.IsSigned = Info.IsSigned;
    Physical.TargetBase = Info.TargetBase;
    Physical.HasTargetBase = Info.HasTargetBase;
    Physical.EntryScale = Info.EntryScale;
    // A relocation-backed absolute run can contain unused callback slots
    // before a sparse local dispatch domain. Read its physical identities
    // first; the already-budgeted ownership checks below gate every target
    // admitted to graph growth. Composite and multi-consumer group proofs
    // keep their complete local-target inventory contract.
    const bool DeferPhysicalTargetOwnership =
        Info.RelocAbsolute && !Info.IsRelative && !Info.PreScaledIndex &&
        !Info.TwoTableSelect && !Info.TwoLevelIndex &&
        (!ExactConsumerGroup || ExactConsumerGroup->BranchAddrs.size() == 1) &&
        IndexOccurrences.size() == 1;
    // ReadableCapacity is a readable/storage ceiling, not necessarily the
    // exact table length: owner, encoding or publication checks may terminate
    // the candidate earlier. Find the largest completely decodable prefix
    // without ever treating that prefix as selector authority. Exact
    // bounded reads are monotone, and the logarithmic search prepays every
    // decoded target/slot/result against the candidate's aggregate balance.
    std::vector<va_t> PhysicalTargets;
    std::vector<uint32_t> PhysicalSlots;
    uint32_t Lower = limits::kMinJumpTableEntries;
    uint32_t Upper = ReadableCapacity;
    size_t SearchPasses = 0;
    for (uint32_t Width = Upper - Lower + 1; Width != 0; Width >>= 1)
      ++SearchPasses;
    const size_t KnownEntryLookup =
        orderedEvidenceLookupWork(knownFunctionEntryCount());
    const size_t RuntimeEntryLookup =
        orderedEvidenceLookupWork(CurrentImg->RuntimeFunctionAddrs.size());
    const size_t VerifiedEntryLookup =
        orderedEvidenceLookupWork(CurrentImg->VerifiedFunctionEntries.size());
    const size_t ImportStubLookup =
        orderedEvidenceLookupWork(CurrentImg->ImportStubIndices.size());
    const auto FragmentWork =
        explicitFunctionFragmentLookupWork(*CurrentImg, ExecutableCodeOwners);
    if (!FragmentWork) {
      consumeBudget(*EvidenceBudget, std::numeric_limits<size_t>::max());
      return 0;
    }
    if (SearchPasses != 0 &&
        Upper > std::numeric_limits<size_t>::max() / SearchPasses) {
      consumeBudget(*EvidenceBudget, std::numeric_limits<size_t>::max());
      return 0;
    }
    const size_t TargetReadUpperBound = size_t(Upper) * SearchPasses;
    if (!consumeBudgetProducts({{TargetReadUpperBound, 16}}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, CurrentImg->Symbols.size(), 4}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, CurrentImg->Segments.size(), 16}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, CurrentImg->Sections.size(), 8}) ||
        !consumeBudgetFactorProduct({TargetReadUpperBound, *FragmentWork}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, CurrentImg->ImportStubRanges.size(), 3}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, CurrentImg->Imports.size(), 2}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, CurrentImg->KnownCodeRanges.size(), 2}) ||
        !consumeBudgetFactorProduct({TargetReadUpperBound,
                                     CurrentImg->Imports.size(),
                                     CurrentImg->Segments.size(), 4}) ||
        !consumeBudgetFactorProduct({TargetReadUpperBound,
                                     CurrentImg->Imports.size(),
                                     CurrentImg->Sections.size(), 4}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, RuntimeEntryLookup, 2}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, VerifiedEntryLookup, 2}) ||
        !consumeBudgetFactorProduct(
            {TargetReadUpperBound, ImportStubLookup, 2}) ||
        !consumeBudgetFactorProduct({TargetReadUpperBound, KnownEntryLookup}))
      return 0;
    while (Lower <= Upper) {
      const uint32_t Count = Lower + (Upper - Lower) / 2;
      Physical.MaxEntries = Count;
      std::vector<uint32_t> Slots;
      std::vector<va_t> Targets = readTableEntries(
          *CurrentImg, Physical, &Slots,
          DeferPhysicalTargetOwnership
              ? JumpTableTargetReadPolicy::PhysicalBranchIdentity
              : JumpTableTargetReadPolicy::SwitchPublication);
      if (Targets.size() == Count) {
        PhysicalTargets = std::move(Targets);
        PhysicalSlots = std::move(Slots);
        Lower = Count + 1;
      } else {
        if (Count == 0)
          break;
        Upper = Count - 1;
      }
    }
    if (PhysicalTargets.size() >= limits::kMinJumpTableEntries) {
      const uint32_t CandidateCapacity =
          static_cast<uint32_t>(PhysicalTargets.size());
      std::vector<bool> LocallyOwnedTargets;
      bool AllPhysicalTargetsOwned = true;
      if (DeferPhysicalTargetOwnership) {
        if (!consumeBudgetProducts({{CandidateCapacity, 2}}))
          return 0;
        LocallyOwnedTargets.reserve(CandidateCapacity);
        // PhysicalBranchIdentity omitted the publication checks that were
        // prepaid for every bounded read above. Perform each one once here
        // and retain its result without letting excluded slots cut the run.
        for (va_t Target : PhysicalTargets) {
          const bool Owned =
              isValidTarget(*CurrentImg, Target, CurrentFuncEntry);
          LocallyOwnedTargets.push_back(Owned);
          AllPhysicalTargetsOwned &= Owned;
        }
      }
      if (PhysicalSlots.empty()) {
        // Direct sized-vector construction owns its buffer, element lifetime
        // and eventual destruction; the subsequent initialization loop is a
        // separate full traversal.  Reserve both before resize mutates state.
        if (!consumeBudgetProducts({{PhysicalTargets.size(), 4}}) ||
            !consumeBudget(*EvidenceBudget, 2))
          return 0;
        PhysicalSlots.resize(PhysicalTargets.size());
        for (uint32_t I = 0; I < PhysicalSlots.size(); ++I)
          PhysicalSlots[I] = I;
      }
      if (!consumeBudget(*EvidenceBudget, PhysicalSlots.size()))
        return 0;
      bool ExactDenseSlots = PhysicalSlots.size() == PhysicalTargets.size();
      for (uint32_t I = 0; ExactDenseSlots && I < PhysicalSlots.size(); ++I)
        ExactDenseSlots = PhysicalSlots[I] == I;
      if (ExactDenseSlots) {
        if (!consumeInfoCopy(Info))
          return 0;
        JumpTableInfo FixedPointInfo = Info;
        FixedPointInfo.PhysicalCapacity = CandidateCapacity;
        const uint64_t PhysicalStride =
            Info.EntryStride != 0 ? Info.EntryStride : Info.EntrySize;
        auto coordinateForSlot = [&](uint32_t Slot) -> std::optional<uint32_t> {
          if (!Info.PreScaledIndex || !FixedPointAddressScale ||
              *FixedPointAddressScale == 0 || PhysicalStride == 0 ||
              (Slot != 0 &&
               PhysicalStride > std::numeric_limits<uint64_t>::max() / Slot))
            return std::nullopt;
          const uint64_t ByteOffset = uint64_t(Slot) * PhysicalStride;
          if (ByteOffset % *FixedPointAddressScale != 0)
            return std::nullopt;
          const uint64_t Coordinate = ByteOffset / *FixedPointAddressScale;
          // The published bound is one past the largest coordinate, so the
          // largest uint32_t value cannot be represented even though the
          // coordinate itself fits.
          if (Coordinate >= std::numeric_limits<uint32_t>::max())
            return std::nullopt;
          return static_cast<uint32_t>(Coordinate);
        };
        auto slotForCoordinate =
            [&](uint32_t Coordinate) -> std::optional<uint32_t> {
          if (!Info.PreScaledIndex || !FixedPointAddressScale ||
              *FixedPointAddressScale == 0 || PhysicalStride == 0 ||
              (Coordinate != 0 &&
               *FixedPointAddressScale >
                   std::numeric_limits<uint64_t>::max() / Coordinate))
            return std::nullopt;
          const uint64_t ByteOffset =
              uint64_t(Coordinate) * *FixedPointAddressScale;
          if (ByteOffset % PhysicalStride != 0)
            return std::nullopt;
          const uint64_t Slot = ByteOffset / PhysicalStride;
          if (Slot >= PhysicalTargets.size() ||
              Slot > std::numeric_limits<uint32_t>::max())
            return std::nullopt;
          return static_cast<uint32_t>(Slot);
        };
        // Guard/modulo proofs may already have authenticated a tighter domain
        // than the mask.  Apply that independent ceiling before graph growth,
        // not only after mask recovery: decoding an excluded adjacent slot can
        // create a false block boundary that poisons a sibling's reaching-def
        // proof.  This limits only speculative exploration; the original mask
        // coordinates remain intact for final witness revalidation.
        uint64_t GraphGrowthCoordinateLimit = 0;
        auto intersectIndependentBound = [&](uint32_t Bound) {
          if (Bound == 0)
            return true;
          uint64_t CoordinateLimit = Bound;
          if (Info.PreScaledIndex && Info.Stride > 1) {
            if (CoordinateLimit >
                std::numeric_limits<uint64_t>::max() / Info.Stride)
              return false;
            CoordinateLimit *= Info.Stride;
          }
          if (GraphGrowthCoordinateLimit == 0 ||
              CoordinateLimit < GraphGrowthCoordinateLimit)
            GraphGrowthCoordinateLimit = CoordinateLimit;
          return true;
        };
        if (Info.IndexDomainAuthenticated &&
            (!intersectIndependentBound(Info.AuthenticatedGuardBound) ||
             !intersectIndependentBound(Info.AuthenticatedModuloBound)))
          return 0;
        auto isGraphGrowthCoordinate = [&](uint32_t Coordinate) {
          return GraphGrowthCoordinateLimit == 0 ||
                 Coordinate < GraphGrowthCoordinateLimit;
        };
        auto intersectGraphGrowthCoordinates =
            [&](std::set<uint32_t> &Coordinates) {
              if (GraphGrowthCoordinateLimit == 0 || Coordinates.empty())
                return true;
              // The ordered endpoint proves that no filtering traversal is
              // needed in the common case.  If a suffix is rejected, prepay
              // the lower_bound search and worst-case suffix destruction.
              if (!consumeBudget(*EvidenceBudget, 1))
                return false;
              if (*Coordinates.rbegin() < GraphGrowthCoordinateLimit)
                return true;
              if (!consumeBudgetProducts(
                      {{1, orderedEvidenceLookupWork(Coordinates.size())},
                       {Coordinates.size(), 1}}))
                return false;
              const uint32_t FirstRejected =
                  GraphGrowthCoordinateLimit >
                          std::numeric_limits<uint32_t>::max()
                      ? std::numeric_limits<uint32_t>::max()
                      : static_cast<uint32_t>(GraphGrowthCoordinateLimit);
              Coordinates.erase(Coordinates.lower_bound(FirstRejected),
                                Coordinates.end());
              return true;
            };
        auto targetsFor = [&](const std::set<uint32_t> &Coordinates)
            -> std::optional<std::vector<va_t>> {
          // ExactDenseSlots proved that physical slot I belongs to target I.
          // Runtime coordinates may still be byte offsets (pre-scaled tables),
          // so map each coordinate through the authenticated address scale
          // instead of treating it as a physical slot number.  Pay source
          // traversal, retained results, and future cleanup first.
          const size_t WorkPerCoordinate =
              (Info.PreScaledIndex ? 4 : 3) +
              (DeferPhysicalTargetOwnership ? 1 : 0);
          if (!consumeBudgetProducts({{Coordinates.size(), WorkPerCoordinate}}))
            return std::nullopt;
          std::vector<va_t> Targets;
          Targets.reserve(Coordinates.size());
          for (uint32_t Coordinate : Coordinates) {
            if (!Info.PreScaledIndex) {
              if (Coordinate >= PhysicalTargets.size() ||
                  (DeferPhysicalTargetOwnership &&
                   !LocallyOwnedTargets[Coordinate]))
                return std::nullopt;
              Targets.push_back(PhysicalTargets[Coordinate]);
              continue;
            }
            const std::optional<uint32_t> Slot = slotForCoordinate(Coordinate);
            if (!Slot)
              return std::nullopt;
            Targets.push_back(PhysicalTargets[*Slot]);
          }
          return Targets;
        };
        auto hasCompleteDenseRuntimeCoordinates =
            [&](const std::set<uint32_t> &Coordinates) {
              // std::set is unique and ordered: capacity elements bounded by
              // these endpoints are exactly the dense interval, without an
              // additional attacker-sized traversal.
              return !Info.PreScaledIndex &&
                     Coordinates.size() == CandidateCapacity &&
                     !Coordinates.empty() && *Coordinates.begin() == 0 &&
                     *Coordinates.rbegin() == CandidateCapacity - 1;
            };
        auto queueGraphGrowth =
            [&](const std::vector<va_t> &Targets,
                bool CompleteDenseRuntimeCoordinates) -> std::optional<bool> {
          if (!consumeBudgetProducts(
                  {{Targets.size(),
                    orderedEvidenceLookupWork(ExploredAddrs.size())},
                   {Targets.size(),
                    orderedEvidenceLookupWork(ExploredAddrs.size())},
                   {Targets.size(),
                    orderedEvidenceLookupWork(BlockStarts.size())},
                   {Targets.size(),
                    orderedEvidenceLookupWork(BlockStarts.size())},
                   {Targets.size(), orderedEvidenceLookupWork(Insns.size())},
                   {Targets.size(), 2}}))
            return std::nullopt;
          const bool UndecodedAttempt =
              std::any_of(Targets.begin(), Targets.end(), [&](va_t Target) {
                return ExploredAddrs.count(Target) &&
                       BlockStarts.count(Target) && !Insns.count(Target);
              });
          if (UndecodedAttempt) {
            if (IncompleteIndexDomain)
              *IncompleteIndexDomain = true;
            return std::nullopt;
          }
          const bool NeedsGraphGrowth =
              std::any_of(Targets.begin(), Targets.end(), [&](va_t Target) {
                return !ExploredAddrs.count(Target) ||
                       !BlockStarts.count(Target);
              });
          const bool RetainForProvisionalRelativeProof =
              CandidateProposalStageActive && Rec.JumpTableTargets.empty() &&
              RetainProvisionalRelativeEdges;
          if (!NeedsGraphGrowth && !RetainForProvisionalRelativeProof)
            return false;
          if (!consumeBudgetProducts(
                  {{1, orderedEvidenceLookupWork(
                           CandidateFixedPointExplorationTargets.size())}}))
            return std::nullopt;
          auto Existing = CandidateFixedPointExplorationTargets.find(Rec.Addr);
          if (Existing == CandidateFixedPointExplorationTargets.end() &&
              !consumeBudgetProducts(
                  {{1, orderedEvidenceLookupWork(
                           CandidateFixedPointExplorationTargets.size())}}))
            return std::nullopt;
          const size_t ExistingTargets =
              Existing == CandidateFixedPointExplorationTargets.end()
                  ? 0
                  : Existing->second.Targets.size();
          if (Targets.size() >
              std::numeric_limits<size_t>::max() - ExistingTargets)
            return std::nullopt;
          const size_t RequiredTargets = ExistingTargets + Targets.size();
          if (!consumeBudgetProducts(
                  {{Existing == CandidateFixedPointExplorationTargets.end() ? 1
                                                                            : 0,
                    5},
                   {RequiredTargets,
                    orderedEvidenceLookupWork(RequiredTargets) + 5},
                   {1, 2}}))
            return std::nullopt;
          std::vector<va_t> CombinedTargets;
          CombinedTargets.reserve(RequiredTargets);
          if (Existing != CandidateFixedPointExplorationTargets.end())
            CombinedTargets.insert(CombinedTargets.end(),
                                   Existing->second.Targets.begin(),
                                   Existing->second.Targets.end());
          CombinedTargets.insert(CombinedTargets.end(), Targets.begin(),
                                 Targets.end());
          // These are CFG edges, not coordinate slots.  Keep one canonical
          // edge per destination so repeated fixed-point replays cannot grow
          // 1 -> 2 or 4 -> 8 -> 16 copies of the same proposal.  Numeric sort
          // makes the retained certificate independent of discovery order;
          // the full comparison/sort/unique and buffer lifetime were prepaid
          // above before this vector was allocated.
          detail::canonicalizeFixedPointExplorationTargets(CombinedTargets);
          MaxCandidateFixedPointExplorationTargetCountForTesting =
              std::max(MaxCandidateFixedPointExplorationTargetCountForTesting,
                       CombinedTargets.size());
          if (Existing == CandidateFixedPointExplorationTargets.end())
            CandidateFixedPointExplorationTargets.emplace(
                Rec.Addr, CandidateFixedPointExploration{
                              std::move(CombinedTargets), NeedsGraphGrowth,
                              CompleteDenseRuntimeCoordinates,
                              Physical.boundedExchangeMode()});
          else {
            Existing->second.Targets = std::move(CombinedTargets);
            Existing->second.RequiresGraphGrowth |= NeedsGraphGrowth;
            Existing->second.CompleteDenseRuntimeCoordinates |=
                CompleteDenseRuntimeCoordinates;
          }
          return NeedsGraphGrowth;
        };
        // An exact finite seed may expose two or more real case destinations
        // before the candidate graph is closed.  If this same consumer's
        // exact selector use is locally dominated by an unconditional dense
        // AND mask, that mask is an independent hard upper bound: it is safe
        // to over-approximate the already-proven subset to [0, M] without
        // borrowing a sibling selector or treating physical capacity as
        // runtime authority.  Keep this proof deliberately block-local and
        // syntax-small.  The full occurrence resolver remains authoritative
        // for every other shape.
        bool DirectDenseMaskProofIncomplete = false;
        auto currentOccurrenceDenseMaskBound =
            [&]() -> std::optional<uint32_t> {
          const TargetRegInfo &TRI =
              getTargetRegInfo(CurrentImg ? CurrentImg->Arch : Arch::Unknown);
          auto sameVar = [](const NdVar &A, const NdVar &B) {
            return A.Space == B.Space && A.Offset == B.Offset &&
                   A.Size == B.Size;
          };
          struct RegisterLane {
            uint64_t Container = 0;
            uint16_t ContainerSize = 0;
            uint16_t ByteOffset = 0;
            uint16_t Size = 0;
          };
          auto registerLane =
              [&](const NdVar &Value) -> std::optional<RegisterLane> {
            if (!Value.isReg() || Value.Size == 0)
              return std::nullopt;
            const auto [WideOffset, WideSize] =
                TRI.findWideReg(Value.Offset, Value.Size);
            int ByteOffset = 0;
            if (WideOffset != Value.Offset || WideSize != Value.Size) {
              ByteOffset = TRI.subRegByteOffset(Value.Offset, Value.Size,
                                                WideOffset, WideSize);
              if (ByteOffset < 0 ||
                  static_cast<unsigned>(ByteOffset) + Value.Size > WideSize)
                return std::nullopt;
            }
            return RegisterLane{WideOffset, WideSize,
                                static_cast<uint16_t>(ByteOffset), Value.Size};
          };
          auto overlaps = [&](const NdVar &A, const NdVar &B) {
            if (A.Space != B.Space || A.Size == 0 || B.Size == 0)
              return false;
            if (A.isReg()) {
              const std::optional<RegisterLane> Left = registerLane(A);
              const std::optional<RegisterLane> Right = registerLane(B);
              if (!Left || !Right || Left->Container != Right->Container ||
                  Left->ContainerSize != Right->ContainerSize)
                return false;
              return Left->ByteOffset < Right->ByteOffset + Right->Size &&
                     Right->ByteOffset < Left->ByteOffset + Left->Size;
            }
            if (A.Offset > InvalidVA - A.Size || B.Offset > InvalidVA - B.Size)
              return true;
            return A.Offset < B.Offset + B.Size && B.Offset < A.Offset + A.Size;
          };
          auto consumeProofWork = [&](size_t Amount = 1) {
            // This is a local value slice, so charge both the per-core ceiling
            // and the invocation-wide candidate account.  The latter alone is
            // intentionally much larger for physical reads and graph replay.
            if (consumeWork(Amount))
              return true;
            DirectDenseMaskProofIncomplete = true;
            return false;
          };
          auto proofBlockStart = [&](va_t UseAddr) -> std::optional<va_t> {
            if (!consumeProofWork(
                    orderedEvidenceLookupWork(BlockStarts.size())))
              return std::nullopt;
            va_t Start = CurrentFuncEntry;
            if (auto It = BlockStarts.upper_bound(UseAddr);
                It != BlockStarts.begin()) {
              --It;
              Start = std::max(Start, *It);
            }
            if (ActiveJumpTableProofRoots) {
              const auto &ProofRoots = *ActiveJumpTableProofRoots;
              if (!consumeProofWork(
                      orderedEvidenceLookupWork(ProofRoots.size())))
                return std::nullopt;
              if (auto It = ProofRoots.upper_bound(UseAddr);
                  It != ProofRoots.begin()) {
                --It;
                Start = std::max(Start, *It);
              }
            }
            return Start;
          };
          struct LocalDefinition {
            const LowOp *Op = nullptr;
            const InsnRecord *Insn = nullptr;
          };
          auto localDefinition =
              [&](va_t FromAddr, int FromSeq, const NdVar &Value,
                  va_t BlockStart) -> std::optional<LocalDefinition> {
            if (!consumeProofWork(orderedEvidenceLookupWork(Insns.size())))
              return std::nullopt;
            auto It = Insns.upper_bound(FromAddr);
            while (It != Insns.begin()) {
              --It;
              if (!consumeProofWork())
                return std::nullopt;
              if (It->first < BlockStart)
                break;
              const auto &Ops = It->second.Ops;
              if (!consumeProofWork(Ops.size()))
                return std::nullopt;
              for (auto OpIt = Ops.rbegin(); OpIt != Ops.rend(); ++OpIt) {
                const LowOp &Op = *OpIt;
                if (Op.Addr > FromAddr ||
                    (Op.Addr == FromAddr && Op.Seq >= FromSeq))
                  continue;
                if ((Op.Opcode == NdOp::CALL ||
                     Op.Opcode == NdOp::INDIR_CALL) &&
                    Value.isReg())
                  return std::nullopt;
                if (!overlaps(Op.Output, Value))
                  continue;
                const bool PreservesQueriedLowLane =
                    Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs >= 1 &&
                    sameVar(Op.Inputs[0], Value) &&
                    Op.Output.Space == Value.Space &&
                    Op.Output.Offset == Value.Offset &&
                    Op.Output.Size > Value.Size;
                if (It->second.IsInstructionGuard ||
                    (!sameVar(Op.Output, Value) && !PreservesQueriedLowLane))
                  return std::nullopt;
                return LocalDefinition{&Op, &It->second};
              }
              if (It->first == BlockStart)
                break;
            }
            return std::nullopt;
          };

          std::optional<uint32_t> SharedBound;
          for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
            if (Index.DefinedAtPoint || Index.Addr == InvalidVA ||
                Index.Seq < 0 ||
                (!Index.Value.isReg() && !Index.Value.isTemp()))
              return std::nullopt;
            if (!consumeProofWork(orderedEvidenceLookupWork(Insns.size())))
              return std::nullopt;
            const auto UseIt = Insns.find(Index.Addr);
            if (UseIt == Insns.end() || UseIt->second.IsInstructionGuard)
              return std::nullopt;
            if (!consumeProofWork(UseIt->second.Ops.size()))
              return std::nullopt;
            const LowOp *UseOp = nullptr;
            for (const LowOp &Op : UseIt->second.Ops) {
              if (Op.Seq != Index.Seq)
                continue;
              const bool ExactInput = std::any_of(
                  Op.Inputs, Op.Inputs + Op.NumInputs, [&](const NdVar &Input) {
                    return sameVar(Input, Index.Value);
                  });
              if (!ExactInput || UseOp)
                return std::nullopt;
              UseOp = &Op;
            }
            if (!UseOp)
              return std::nullopt;
            const std::optional<va_t> BlockStart = proofBlockStart(Index.Addr);
            if (!BlockStart)
              return std::nullopt;

            NdVar Value = Index.Value;
            va_t FromAddr = UseOp->Addr;
            int FromSeq = UseOp->Seq;
            std::optional<uint32_t> OccurrenceBound;
            for (unsigned Depth = 0; Depth <= limits::kMaxQuasiCopyDepth;
                 ++Depth) {
              const std::optional<LocalDefinition> Definition =
                  localDefinition(FromAddr, FromSeq, Value, *BlockStart);
              if (!Definition)
                break;
              const LowOp &Producer = *Definition->Op;
              if (Producer.Opcode == NdOp::INT_AND && Producer.NumInputs >= 2 &&
                  sameVar(Producer.Output, Value)) {
                if (!consumeProofWork(Definition->Insn->Ops.size()))
                  return std::nullopt;
                const bool ConditionalMerge = std::any_of(
                    Definition->Insn->Ops.begin(), Definition->Insn->Ops.end(),
                    [&](const LowOp &Merge) {
                      if (Merge.Opcode != NdOp::SELECT || Merge.NumInputs < 3)
                        return false;
                      return std::any_of(Merge.Inputs + 1,
                                         Merge.Inputs +
                                             std::min<int>(Merge.NumInputs, 3),
                                         [&](const NdVar &Arm) {
                                           return sameVar(Arm, Producer.Output);
                                         });
                    });
                if (ConditionalMerge)
                  return std::nullopt;
                const bool LeftConstant = Producer.Inputs[0].isConst();
                const bool RightConstant = Producer.Inputs[1].isConst();
                if (LeftConstant == RightConstant)
                  return std::nullopt;
                const NdVar &MaskOperand =
                    Producer.Inputs[LeftConstant ? 0 : 1];
                const NdVar &DynamicOperand =
                    Producer.Inputs[LeftConstant ? 1 : 0];
                if (isAddressProvenance(MaskOperand.Provenance) ||
                    MaskOperand.AddressOwnerVA != InvalidVA)
                  return std::nullopt;
                const std::optional<uint64_t> EffectiveMask =
                    effectiveIntegerAndMask(
                        MaskOperand.Offset, MaskOperand.Size,
                        DynamicOperand.Size, Producer.Output.Size);
                if (!EffectiveMask || *EffectiveMask == 0 ||
                    *EffectiveMask == std::numeric_limits<uint64_t>::max() ||
                    (*EffectiveMask & (*EffectiveMask + 1)) != 0)
                  return std::nullopt;
                const uint64_t WideBound = *EffectiveMask + 1;
                if (WideBound < limits::kMinJumpTableEntries ||
                    WideBound > CandidateCapacity ||
                    WideBound > limits::kMaxJumpTableEntries)
                  return std::nullopt;
                OccurrenceBound = static_cast<uint32_t>(WideBound);
                break;
              }
              if (Producer.NumInputs < 1 ||
                  (Producer.Opcode != NdOp::COPY &&
                   Producer.Opcode != NdOp::INT_ZEXT) ||
                  (!Producer.Inputs[0].isReg() &&
                   !Producer.Inputs[0].isTemp()) ||
                  (Producer.Opcode == NdOp::COPY &&
                   Producer.Inputs[0].Size != Producer.Output.Size) ||
                  (Producer.Opcode == NdOp::INT_ZEXT &&
                   Producer.Inputs[0].Size >= Producer.Output.Size))
                return std::nullopt;
              Value = Producer.Inputs[0];
              FromAddr = Producer.Addr;
              FromSeq = Producer.Seq;
            }
            if (!OccurrenceBound)
              return std::nullopt;
            if (SharedBound && *SharedBound != *OccurrenceBound)
              return std::nullopt;
            SharedBound = OccurrenceBound;
          }
          return SharedBound;
        };
        const std::vector<va_t> NoTargets;
        const std::set<va_t> &Roots = ActiveJumpTableProofRoots
                                          ? *ActiveJumpTableProofRoots
                                          : PersistentCFGRoots;
        std::set<uint32_t> Authorized;
        std::set<va_t> ExactFiniteGroupBranches;
        bool ExactFiniteSeedIncomplete = false;
        bool AllowRelativeSingletonPublication = false;
        if (ExactFiniteRelativeSingletonTarget) {
          if (!consumeBudgetProducts(
                  {{Info.LoadRoles.size(), 3},
                   {Info.LoadRoles.empty()
                        ? 0
                        : Info.LoadRoles.front().AllowedBases.size(),
                    1},
                   {Info.LoadRoles.empty()
                        ? 0
                        : Info.LoadRoles.front().Indices.size(),
                    2}}))
            return 0;
          const uint64_t PhysicalStride =
              Info.EntryStride != 0 ? Info.EntryStride : Info.EntrySize;
          const bool AllowCertifiedSiblingRuntimeSingleton =
              CertifiedSiblingRuntimeStorage &&
              CertifiedSiblingRuntimeStorage->BaseAddr == Info.BaseAddr &&
              CertifiedSiblingRuntimeStorage->EntrySize == Info.EntrySize &&
              CertifiedSiblingRuntimeStorage->EntryStride == PhysicalStride &&
              CertifiedSiblingRuntimeStorage->PhysicalSlotCount ==
                  CandidateCapacity;
          AllowRelativeSingletonPublication =
              CandidateProposalStageActive && Info.IsRelative &&
              !Info.RelocAbsolute && !Info.PreScaledIndex &&
              !Info.TwoTableSelect && !Info.TwoLevelIndex && Info.HasBaseAddr &&
              Info.EntrySize != 0 && PhysicalStride >= Info.EntrySize &&
              (Info.ExactBoundedRelativeRelocationSlots == CandidateCapacity ||
               AllowCertifiedSiblingRuntimeSingleton) &&
              Info.LoadRoles.size() == 1 && IndexOccurrences.size() == 1 &&
              Info.LoadRoles.front().LoadWidth == Info.EntrySize &&
              Info.LoadRoles.front().AddressScale == PhysicalStride &&
              Info.LoadRoles.front().Indices.size() == 1 &&
              Info.LoadRoles.front().Indices.front() ==
                  IndexOccurrences.front() &&
              std::find(Info.LoadRoles.front().AllowedBases.begin(),
                        Info.LoadRoles.front().AllowedBases.end(),
                        Info.BaseAddr) !=
                  Info.LoadRoles.front().AllowedBases.end();
        }
        const bool HasExactGroupInventory =
            ExactConsumerGroup &&
            ExactConsumerGroup->IndexOccurrences.size() ==
                ExactConsumerGroup->BranchAddrs.size() &&
            !ExactConsumerGroup->IndexOccurrences.empty();
        if (ExactConsumerGroup && ExactConsumerGroup->IndexOccurrences.size() !=
                                      ExactConsumerGroup->BranchAddrs.size()) {
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          return 0;
        }
        // A complete consumer inventory can legitimately contain fewer
        // distinct branches than the exact-group authority threshold.  Such a
        // group is simply ineligible for the exact seed below; it must not
        // poison the ordinary literal/mask fixed point as incomplete evidence.
        if (HasExactGroupInventory &&
            ExactConsumerGroup->MinimumPresentBranches == 0) {
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          return 0;
        }
        if (HasExactGroupInventory) {
          const size_t GroupCount = ExactConsumerGroup->BranchAddrs.size();
          if (!consumeBudgetProducts(
                  {{GroupCount, orderedEvidenceLookupWork(GroupCount) + 4}}) ||
              !consumeBudget(*EvidenceBudget, 2))
            return 0;
          for (va_t BranchAddr : ExactConsumerGroup->BranchAddrs)
            ExactFiniteGroupBranches.insert(BranchAddr);
        }
        std::vector<JumpTableValueQuery> SeedQueries;
        const size_t Capacity = CandidateCapacity;
        if (IndexOccurrences.size() >
            std::numeric_limits<size_t>::max() / Capacity) {
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          return 0;
        }
        const size_t SeedQueryCount = Capacity * IndexOccurrences.size();
        constexpr size_t SeedWorkPerQuery = 7;
        if (SeedQueryCount > *EvidenceBudget / SeedWorkPerQuery) {
          *EvidenceBudget = 0;
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          return 0;
        }
        if (!consumeBudget(*EvidenceBudget, SeedQueryCount * SeedWorkPerQuery))
          return 0;
        // A pre-scaled layout performs one checked slot-to-coordinate mapping
        // while constructing the seed batch and one more while consuming its
        // result.  Direct-coordinate layouts retain the old constant-time path.
        if (Info.PreScaledIndex &&
            !consumeBudgetProducts({{CandidateCapacity, 2}}))
          return 0;
        SeedQueries.reserve(SeedQueryCount);
        for (uint32_t Slot = 0; Slot < CandidateCapacity; ++Slot) {
          uint32_t Coordinate = Slot;
          if (Info.PreScaledIndex) {
            const std::optional<uint32_t> MappedCoordinate =
                coordinateForSlot(Slot);
            if (!MappedCoordinate)
              return 0;
            Coordinate = *MappedCoordinate;
          }
          for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
            JumpTableValueQuery Query;
            Query.Candidate = Index.Value;
            Query.UseAddr = Index.Addr;
            Query.UseSeq = Index.Seq;
            Query.Alternatives = {{NdVar::cst(Coordinate, Index.Value.Size),
                                   InvalidVA, -1, false},
                                  {NdVar::scalar(Coordinate, Index.Value.Size),
                                   InvalidVA, -1, false}};
            Query.AllowZeroExtension = true;
            SeedQueries.push_back(std::move(Query));
          }
        }
        std::vector<bool> SeedComplete;
        const std::vector<bool> SeedMatches = matchForTargets(
            SeedQueries, &NoTargets, EvidenceBudget, nullptr, &SeedComplete);
        bool SeedAnalysisIncomplete =
            SeedMatches.size() != SeedQueries.size() ||
            SeedComplete.size() != SeedQueries.size();
        for (uint32_t Slot = 0;
             !SeedAnalysisIncomplete && Slot < CandidateCapacity; ++Slot) {
          const size_t Begin = size_t(Slot) * IndexOccurrences.size();
          const size_t End = Begin + IndexOccurrences.size();
          if (!std::all_of(SeedComplete.begin() + Begin,
                           SeedComplete.begin() + End,
                           [](bool Complete) { return Complete; })) {
            SeedAnalysisIncomplete = true;
            break;
          }
          if (std::all_of(SeedMatches.begin() + Begin,
                          SeedMatches.begin() + End,
                          [](bool Match) { return Match; })) {
            uint32_t Coordinate = Slot;
            if (Info.PreScaledIndex) {
              const std::optional<uint32_t> MappedCoordinate =
                  coordinateForSlot(Slot);
              if (!MappedCoordinate)
                return 0;
              Coordinate = *MappedCoordinate;
            }
            if (!consumeBudgetProducts(
                    {{1, orderedEvidenceLookupWork(Authorized.size()) + 3}}))
              return 0;
            Authorized.insert(Coordinate);
            break;
          }
        }
        const std::vector<JumpTableValueOccurrence>
            *ExactFiniteReplayOccurrences = nullptr;
        const std::vector<va_t> *ExactFiniteReplayOccurrenceBranches = nullptr;
        const std::set<va_t> *ExactFiniteReplaySharedTargetBranches = nullptr;
        size_t ExactFiniteReplayMinimumPresentBranches = 0;
        auto seedExactFiniteDomain =
            [&](const std::vector<JumpTableValueOccurrence> &Occurrences,
                const std::vector<va_t> *OccurrenceBranches,
                const std::set<va_t> *SharedTargetBranches,
                size_t MinimumPresentBranches) {
              const std::optional<std::vector<uint32_t>> ExactCoordinates =
                  [&] {
                    bool AnalysisIncomplete = false;
                    std::optional<std::vector<uint32_t>> Coordinates =
                        exactFiniteCoordinatesForTargets(
                            CandidateCapacity, &NoTargets, Occurrences,
                            OccurrenceBranches, SharedTargetBranches,
                            MinimumPresentBranches, &AnalysisIncomplete, this);
                    ExactFiniteSeedIncomplete |= AnalysisIncomplete;
                    return Coordinates;
                  }();
              if (!ExactCoordinates || ExactCoordinates->empty())
                return true;
              if (!consumeBudgetProducts(
                      {{ExactCoordinates->size(),
                        orderedEvidenceLookupWork(Authorized.size() +
                                                  ExactCoordinates->size()) +
                            4}}))
                return false;
              for (uint32_t Coordinate : *ExactCoordinates)
                Authorized.insert(Coordinate);
              ExactFiniteReplayOccurrences = &Occurrences;
              ExactFiniteReplayOccurrenceBranches = OccurrenceBranches;
              ExactFiniteReplaySharedTargetBranches = SharedTargetBranches;
              ExactFiniteReplayMinimumPresentBranches = MinimumPresentBranches;
              return true;
            };
        if (!Info.PreScaledIndex &&
            Authorized.size() < limits::kMinJumpTableEntries &&
            Info.RelocAbsolute && HasExactGroupInventory &&
            ExactFiniteGroupBranches.size() >=
                ExactConsumerGroup->MinimumPresentBranches &&
            !seedExactFiniteDomain(ExactConsumerGroup->IndexOccurrences,
                                   &ExactConsumerGroup->BranchAddrs,
                                   &ExactFiniteGroupBranches,
                                   ExactConsumerGroup->MinimumPresentBranches))
          return 0;
        // A single absolute-table consumer may also have an exact finite
        // selector without an AND/modulo producer (for example CSET/CMOV
        // followed by OR). The physical run is only a read ceiling: the same
        // point-sensitive query must prove the entire domain, and publication
        // still requires replay after every admitted destination is decoded.
        if (!Info.PreScaledIndex &&
            Authorized.size() < limits::kMinJumpTableEntries &&
            !ExactFiniteReplayOccurrences &&
            ((Info.IsRelative && !Info.RelocAbsolute) ||
             (Info.RelocAbsolute && !Info.IsRelative))) {
          if (!seedExactFiniteDomain(IndexOccurrences,
                                     /*OccurrenceBranches=*/nullptr,
                                     /*SharedTargetBranches=*/nullptr,
                                     /*MinimumPresentBranches=*/1))
            return 0;
          // A concrete relative-table selector can authorize the first edge.
          // Ordinarily, fewer than kMinJumpTableEntries coordinates remain a
          // bootstrap seed and the enclosing mask/intersection proof must
          // close a real table domain.  One exact finite selector occurrence
          // is different only when the caller has already authenticated an
          // independent physical object or an immutable sibling's complete
          // runtime range, plus local-target ownership and the exact
          // LOAD/address/target role: replay that singleton after its
          // destination is decoded so the entry edge can be published without
          // treating the rest of the physical object as selector authority.
          // An absolute consumer's exact singleton still authorizes decoding
          // its one owned destination. Keep that finite replay as a discovery
          // seed even when it cannot publish a table: discarding it here can
          // leave a real case absent from the next immutable proof graph.
          // The closed-domain and minimum-cardinality gates below still own
          // publication; this grants no singleton or physical-storage fact.
          if (Authorized.size() < limits::kMinJumpTableEntries &&
              !Info.RelocAbsolute && !AllowRelativeSingletonPublication &&
              !ExactFiniteRelativeClosureUnknown &&
              !Info.IndexDomainAuthenticated) {
            // Initial discovery must not promote one relative selector value
            // into a cyclic table without independent singleton authority.
            // Final revalidation is different: it receives an already
            // authenticated domain and must rerun this exact finite-set solver
            // before comparing every recovered coordinate with that domain.
            // Keeping the solver enabled here grants no coordinate by itself;
            // the replay below still has to close monotonically and the caller
            // performs the authoritative equality check.
            ExactFiniteReplayOccurrences = nullptr;
            ExactFiniteReplayOccurrenceBranches = nullptr;
            ExactFiniteReplaySharedTargetBranches = nullptr;
            ExactFiniteReplayMinimumPresentBranches = 0;
          }
        }
        // A selector may already be bounded before the first indirect edge
        // (for example `arg & 7`).  Run the ordinary proof once in the empty-
        // edge graph so that dynamic, but independently authenticated, entry
        // domains can seed the same monotone iteration.  A non-empty exact
        // finite seed is extended only for loader-normalized absolute groups.
        // A complete single-consumer finite proof owns its exact coordinates;
        // a second, weaker mask search must neither widen that set nor reject
        // it because the selector contains an unrecognized mask transform.
        // If replay finds a recurrent subset, the ordinary cyclic proof below
        // still takes over and must establish its complete domain.
        if (Authorized.empty() ||
            (Authorized.size() < CandidateCapacity && Info.RelocAbsolute &&
             !Info.IsRelative &&
             ExactFiniteReplayOccurrences != &IndexOccurrences)) {
          bool EntryReachabilityComplete = false;
          const std::set<va_t> EntryReachable = candidateReachableInstructions(
              Rec, NoTargets, Roots, Info.StorageRanges, EvidenceBudget,
              &EntryReachabilityComplete, CertifiedEdgeOverrides);
          if (!EntryReachabilityComplete)
            return failGraphIncomplete();
          bool EntryIncomplete = false;
          bool EntrySemanticAmbiguous = false;
          bool EntryNonContiguous = false;
          std::vector<uint32_t> EntryCoordinates;
          std::vector<JumpTableMaskKnownOneWitness> EntryKnownOneWitnesses;
          const uint32_t EntryBound = inferBoundsFromMask(
              Rec, FixedPointInfo, AllowNonContiguous, &EntryIncomplete,
              &EntryNonContiguous, &EntryCoordinates, &EntryKnownOneWitnesses,
              /*RequireProducerReachability=*/true, &NoTargets, &EntryReachable,
              /*AllowFixedPointBootstrap=*/false,
              /*AllowRawDenseShortcut=*/true, EvidenceBudget,
              &EntrySemanticAmbiguous,
              /*ExactConsumerGroup=*/nullptr, CertifiedEdgeOverrides,
              CertifiedSiblingRuntimeStorage,
              /*ExactFiniteRelativeSingletonTarget=*/nullptr,
              /*ExactFiniteRelativeClosureUnknown=*/nullptr,
              RetainProvisionalRelativeEdges);
          if (EntrySemanticAmbiguous) {
            if (SemanticIndexDomainAmbiguous)
              *SemanticIndexDomainAmbiguous = true;
            return 0;
          }
          const size_t EntryCoordinateWork = Info.PreScaledIndex ? 2 : 1;
          if (!consumeBudgetProducts(
                  {{EntryCoordinates.size(), EntryCoordinateWork}}))
            return 0;
          const bool CompleteEntryDomain =
              EntryBound != 0 && !EntryIncomplete &&
              !EntryCoordinates.empty() &&
              std::all_of(EntryCoordinates.begin(), EntryCoordinates.end(),
                          [&](uint32_t Coordinate) {
                            if (!Info.PreScaledIndex)
                              return Coordinate < CandidateCapacity;
                            return slotForCoordinate(Coordinate).has_value();
                          });
          // A completed translated/intersection proof over a non-prefix
          // coordinate set is independent of the raw dense finite-set
          // bootstrap and may supersede an incomplete auxiliary query.  A
          // prefix-shaped mask remains part of that bootstrap contract: local
          // finite-set exhaustion must still preserve the branch fail-closed.
          if (CompleteEntryDomain &&
              (!ExactFiniteSeedIncomplete || EntryNonContiguous)) {
            // Empty-edge reachability proves an independent seed, not closure:
            // an admitted case can flow back to this dispatch after widening
            // the selector.  Replay the complete entry domain in the same
            // candidate-local least fixed point used for literal seeds.
            if (EntryCoordinates.size() >
                std::numeric_limits<size_t>::max() - Authorized.size()) {
              consumeBudget(*EvidenceBudget,
                            std::numeric_limits<size_t>::max());
              return 0;
            }
            const size_t AuthorizedUpperBound =
                Authorized.size() + EntryCoordinates.size();
            if (!consumeBudgetProducts(
                    {{EntryCoordinates.size(),
                      orderedEvidenceLookupWork(AuthorizedUpperBound) + 4}}))
              return 0;
            for (uint32_t Coordinate : EntryCoordinates)
              Authorized.insert(Coordinate);
            if (KnownOneWitnesses)
              *KnownOneWitnesses = std::move(EntryKnownOneWitnesses);
          }
        }
        // Exact-finite symbolization is an auxiliary bootstrap.  An incomplete
        // attempt remains fail-closed only when neither a literal seed nor the
        // complete empty-edge mask proof supplied independent authority.  Once
        // either ordinary seed exists, its candidate-local replay is the sole
        // domain proof and the unused auxiliary attempt cannot poison it.
        bool PairedInventoryIncomplete = false;
        auto hasTwoSameObjectIndirectConsumers = [&] {
          // Most absolute tables have just one relocation-backed consumer.
          // Pay for a cheap complete occurrence inventory first; only an
          // object with at least two possible consumers needs the bounded
          // branch search below.  A poisoned second GOTOFF kind still counts
          // here and must be rejected by the full proof, not sent to the
          // ordinary single-consumer replay.
          if (!consumeBudgetProducts(
                  {{RelocatedInstructionAddressOccurrences.size(), 8}})) {
            PairedInventoryIncomplete = true;
            return false;
          }
          size_t SameObjectOccurrences = 0;
          for (const auto &Occurrence : RelocatedInstructionAddressOccurrences)
            if (Occurrence.TargetVA == Info.BaseAddr && Occurrence.Width == 4 &&
                Occurrence.Provenance ==
                    ConstantAddressProvenance::DataAddress &&
                !Occurrence.PCRelativeFromInstructionEnd &&
                !Occurrence.OutputMayDepend && Occurrence.InputIndex >= 0)
              ++SameObjectOccurrences;
          if (SameObjectOccurrences < 2)
            return false;
          if (!CurrentFuncRange) {
            PairedInventoryIncomplete = true;
            return false;
          }
          size_t PerOccurrenceWork =
              64 + orderedEvidenceLookupWork(Insns.size()) +
              orderedEvidenceLookupWork(BlockStarts.size()) +
              orderedEvidenceLookupWork(PublishedBlockStarts.size());
          if (!detail::addLinearComparisonWork(PerOccurrenceWork, Insns.size(),
                                               16)) {
            PairedInventoryIncomplete = true;
            return false;
          }
          std::set<va_t> Branches;
          for (const auto &Occurrence :
               RelocatedInstructionAddressOccurrences) {
            if (Occurrence.TargetVA != Info.BaseAddr || Occurrence.Width != 4 ||
                Occurrence.Provenance !=
                    ConstantAddressProvenance::DataAddress ||
                Occurrence.PCRelativeFromInstructionEnd ||
                Occurrence.OutputMayDepend || Occurrence.InputIndex < 0)
              continue;
            if (!consumeBudgetProducts({{1, PerOccurrenceWork}})) {
              PairedInventoryIncomplete = true;
              return false;
            }
            const auto Source = Insns.find(Occurrence.InstructionAddr);
            if (Source == Insns.end() || Source->second.Size == 0 ||
                Source->second.IsInstructionGuard ||
                Source->second.Size > InvalidVA - Source->first ||
                Occurrence.FieldVA < Source->first ||
                Occurrence.FieldVA >= Source->first + Source->second.Size)
              continue;
            va_t BlockEnd = CurrentFuncRange->second;
            if (!PublishedBlockStarts.empty()) {
              const auto Next = std::upper_bound(PublishedBlockStarts.begin(),
                                                 PublishedBlockStarts.end(),
                                                 Occurrence.InstructionAddr);
              if (Next != PublishedBlockStarts.end())
                BlockEnd = std::min(BlockEnd, *Next);
            } else {
              const auto Next =
                  BlockStarts.upper_bound(Occurrence.InstructionAddr);
              if (Next != BlockStarts.end())
                BlockEnd = std::min(BlockEnd, *Next);
            }
            for (auto It = Insns.upper_bound(Occurrence.InstructionAddr);
                 It != Insns.end() && It->first < BlockEnd; ++It) {
              const InsnRecord &Candidate = It->second;
              if (!Candidate.IsBranch && !Candidate.IsRet)
                continue;
              if (Candidate.IsBranch && Candidate.IsIndirect &&
                  !Candidate.IsCall && !Candidate.IsRet && !Candidate.IsCond)
                Branches.insert(Candidate.Addr);
              break;
            }
            if (Branches.size() >= 2)
              return true;
          }
          return false;
        };
        if (AllPhysicalTargetsOwned && CandidateProposalStageActive &&
            CurrentImg && CurrentImg->Arch == Arch::X86 &&
            CurrentImg->isELF() && CurrentImg->getPointerSize() == 4 &&
            Info.RelocAbsolute && !Info.IsRelative && !Info.PreScaledIndex &&
            !Info.TwoTableSelect && !Info.TwoLevelIndex &&
            Info.PhysicalCapacity == CandidateCapacity &&
            CandidateCapacity <= 64 && IndexOccurrences.size() == 1 &&
            Authorized.size() < CandidateCapacity &&
            hasTwoSameObjectIndirectConsumers()) {
          const bool PreviousIncomplete =
              IncompleteIndexDomain && *IncompleteIndexDomain;
          if (ExactFiniteSeedIncomplete && IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          // The two exact GOTOFF consumers may form a cycle before either
          // branch owns a published edge.  Prove both source roles and both
          // finite selectors on one private all-physical successor graph,
          // then replay their separate finite sets on the frozen owner graph.
          std::map<va_t, std::vector<uint32_t>> JointDomains;
          FiniteJumpTableRoundCertificate *RoundCertificate =
              GuardedGroupProofContext && finiteGOTOFFGroupClaimed()
                  ? GuardedGroupProofContext->FiniteRoundCertificate
                  : nullptr;
          const size_t GroupMembers =
              RoundCertificate ? GuardedGroupIdentity->MemberCount : 0;
          if (RoundCertificate &&
              (GroupMembers < 4 || GroupMembers > 8 || GroupMembers % 2 != 0))
            return 0;
          if (RoundCertificate && RoundCertificate->JointProof) {
            bool ReuseIncomplete = false;
            if (!EvidenceBudget ||
                !finiteJumpTableJointProofMatches(
                    *RoundCertificate->JointProof, Rec, Info, PhysicalTargets,
                    *EvidenceBudget, ReuseIncomplete)) {
              // A single changed member invalidates the whole joint result.
              RoundCertificate->JointProof.reset();
              if (ReuseIncomplete && IncompleteIndexDomain)
                *IncompleteIndexDomain = true;
              return 0;
            }
            JointDomains = RoundCertificate->JointProof->Domains;
          } else {
            CFGBuilder Scratch;
            bool ScratchIncomplete = false;
            if (!prepareCandidateFiniteProofScratch(Scratch, PhysicalTargets,
                                                    EvidenceBudget,
                                                    &ScratchIncomplete)) {
              if (ScratchIncomplete && IncompleteIndexDomain)
                *IncompleteIndexDomain = true;
              return 0;
            }
            FiniteJumpTableJointProof JointProof;
            bool JointIncomplete = false;
            const bool JointProven = proveCandidateFiniteAbsoluteSiblings(
                Scratch, Rec, Info, PhysicalTargets, JointProof, EvidenceBudget,
                &JointIncomplete);
            if (!JointProven) {
              if (JointIncomplete && IncompleteIndexDomain)
                *IncompleteIndexDomain = true;
              return 0;
            }
            if (RoundCertificate) {
              if (JointProof.Domains.size() != GroupMembers ||
                  GuardedGroupProofContext->Edges.size() != GroupMembers ||
                  RoundCertificate->PhysicalTargets.size() != GroupMembers ||
                  !consumeBudgetProducts(
                      {{GroupMembers, 64 * 32},
                       {GuardedGroupProofContext->Roots.size(), 8}}) ||
                  JointProof.PhysicalTargets !=
                      RoundCertificate->PhysicalTargets)
                return 0;
              bool ReuseIncomplete = false;
              if (!finiteJumpTableJointProofMatches(
                      JointProof, Rec, Info, PhysicalTargets, *EvidenceBudget,
                      ReuseIncomplete)) {
                if (ReuseIncomplete && IncompleteIndexDomain)
                  *IncompleteIndexDomain = true;
                return 0;
              }
              RoundCertificate->JointProof =
                  std::make_shared<FiniteJumpTableJointProof>(
                      std::move(JointProof));
              JointDomains = RoundCertificate->JointProof->Domains;
            } else {
              JointDomains = std::move(JointProof.Domains);
            }
          }
          const auto CurrentDomain = JointDomains.find(Rec.Addr);
          if (CurrentDomain == JointDomains.end() ||
              CurrentDomain->second.empty() ||
              !consumeBudgetProducts(
                  {{CurrentDomain->second.size(),
                    orderedEvidenceLookupWork(CurrentDomain->second.size() +
                                              Authorized.size()) +
                        5}}))
            return 0;
          std::set<uint32_t> JointCoordinates(CurrentDomain->second.begin(),
                                              CurrentDomain->second.end());
          if (JointCoordinates.size() != CurrentDomain->second.size() ||
              !std::includes(JointCoordinates.begin(), JointCoordinates.end(),
                             Authorized.begin(), Authorized.end()) ||
              !intersectGraphGrowthCoordinates(JointCoordinates) ||
              JointCoordinates.size() != CurrentDomain->second.size())
            return 0;
          const std::optional<std::vector<va_t>> JointTargets =
              targetsFor(JointCoordinates);
          if (!JointTargets)
            return 0;
          if (FeasibleCoordinates &&
              !consumeBudgetProducts({{JointCoordinates.size(), 3}}))
            return 0;
          const std::optional<bool> Growth = queueGraphGrowth(
              *JointTargets,
              hasCompleteDenseRuntimeCoordinates(JointCoordinates));
          if (!Growth || *Growth)
            return 0;
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = PreviousIncomplete;
          if (AbsoluteSingletonProof && JointCoordinates.size() == 1 &&
              JointTargets->size() == 1) {
            const uint64_t PhysicalStride =
                Info.EntryStride != 0 ? Info.EntryStride : Info.EntrySize;
            *AbsoluteSingletonProof = ExactFiniteAbsoluteSingletonProof{
                *JointCoordinates.begin(), JointTargets->front(),
                JumpTableStorageRange{Info.BaseAddr, Info.EntrySize,
                                      PhysicalStride, CandidateCapacity}};
          }
          if (KnownOneWitnesses)
            KnownOneWitnesses->clear();
          if (UsedNonContiguous)
            *UsedNonContiguous =
                JointCoordinates.size() != *JointCoordinates.rbegin() + 1;
          if (FeasibleCoordinates)
            FeasibleCoordinates->assign(JointCoordinates.begin(),
                                        JointCoordinates.end());
          return *JointCoordinates.rbegin() + 1;
        }
        if (PairedInventoryIncomplete) {
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          return 0;
        }
        if (Authorized.empty() && ExactFiniteSeedIncomplete) {
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          return 0;
        }
        if (!intersectGraphGrowthCoordinates(Authorized))
          return 0;
        if (!Authorized.empty()) {
          for (uint32_t Iteration = 0; Iteration <= CandidateCapacity;
               ++Iteration) {
            std::optional<std::vector<va_t>> AuthorizedTargetsOr =
                targetsFor(Authorized);
            if (!AuthorizedTargetsOr)
              return 0;
            const std::vector<va_t> &AuthorizedTargets = *AuthorizedTargetsOr;

            if (ExactFiniteReplayOccurrences) {
              // The exact empty-edge seed authorizes these destinations, but
              // their instructions may not have been decoded yet.  Request
              // graph growth before asking the value resolver to replay the
              // selector through those destinations; an absent destination
              // would otherwise make that replay incomplete before it could
              // queue the already-proven edge.  Publication still requires a
              // replay on the resulting immutable graph snapshot.
              const std::optional<bool> InitialGrowth = queueGraphGrowth(
                  AuthorizedTargets,
                  hasCompleteDenseRuntimeCoordinates(Authorized));
              if (!InitialGrowth || *InitialGrowth)
                return 0;
              bool ExactReplayIncomplete = false;
              const std::optional<std::vector<uint32_t>> ExactCoordinates =
                  exactFiniteCoordinatesForTargets(
                      CandidateCapacity, &AuthorizedTargets,
                      *ExactFiniteReplayOccurrences,
                      ExactFiniteReplayOccurrenceBranches,
                      ExactFiniteReplaySharedTargetBranches,
                      ExactFiniteReplayMinimumPresentBranches,
                      &ExactReplayIncomplete, this);
              if (!ExactCoordinates || ExactCoordinates->empty()) {
                // A partial relative-table graph can contain a back edge to
                // this dispatch before its remaining case bodies are decoded.
                // In that graph a finite-set query may be incomplete even
                // though the full physical successor over-approximation has
                // an inductive bounded domain.  Decode and query that larger
                // graph privately: physical slots locate code, but grant no
                // selector authority and must never become provisional edges.
                const bool MayTryFullPhysicalInduction =
                    ExactReplayIncomplete && Iteration == 0 && CurrentImg &&
                    CurrentImg->Arch == Arch::X64 &&
                    CandidateProposalStageActive && Info.IsRelative &&
                    !Info.RelocAbsolute && !Info.PreScaledIndex &&
                    !Info.TwoTableSelect && !Info.TwoLevelIndex &&
                    Info.ExactBoundedRelativeRelocationSlots ==
                        CandidateCapacity &&
                    ExactFiniteReplayOccurrences == &IndexOccurrences;
                if (MayTryFullPhysicalInduction) {
                  const bool PreviousIncomplete =
                      IncompleteIndexDomain && *IncompleteIndexDomain;
                  // The ordinary exact replay was incomplete. Keep that
                  // status on every unsuccessful fallback; only a complete
                  // finite substitute proof may discharge it.
                  if (IncompleteIndexDomain)
                    *IncompleteIndexDomain = true;
                  CFGBuilder Scratch;
                  bool ScratchIncomplete = false;
                  const bool ScratchReady = prepareCandidateFiniteProofScratch(
                      Scratch, PhysicalTargets, EvidenceBudget,
                      &ScratchIncomplete);
                  if (!ScratchReady) {
                    if (ScratchIncomplete && IncompleteIndexDomain)
                      *IncompleteIndexDomain = true;
                    return 0;
                  }
                  bool FullReachabilityComplete = false;
                  bool FullControlFlowClosed = false;
                  const std::set<va_t> FullReachable =
                      Scratch.candidateReachableInstructions(
                          Rec, PhysicalTargets, Roots, Info.StorageRanges,
                          EvidenceBudget, &FullReachabilityComplete,
                          CertifiedEdgeOverrides, &FullControlFlowClosed);
                  if (!FullReachabilityComplete) {
                    if (IncompleteIndexDomain)
                      *IncompleteIndexDomain = true;
                    return 0;
                  }
                  if (!FullControlFlowClosed ||
                      !FullReachable.count(CurrentFuncEntry) ||
                      !FullReachable.count(Rec.Addr))
                    return 0;
                  bool FullAnalysisIncomplete = false;
                  const std::optional<std::vector<uint32_t>> FullCoordinates =
                      exactFiniteCoordinatesForTargets(
                          CandidateCapacity, &PhysicalTargets,
                          *ExactFiniteReplayOccurrences,
                          ExactFiniteReplayOccurrenceBranches,
                          ExactFiniteReplaySharedTargetBranches,
                          ExactFiniteReplayMinimumPresentBranches,
                          &FullAnalysisIncomplete, &Scratch);
                  if (!FullCoordinates || FullCoordinates->empty()) {
                    if (FullAnalysisIncomplete && IncompleteIndexDomain)
                      *IncompleteIndexDomain = true;
                    return 0;
                  }
                  if (!consumeBudgetProducts(
                          {{FullCoordinates->size(),
                            orderedEvidenceLookupWork(FullCoordinates->size()) +
                                4},
                           {Authorized.size(), orderedEvidenceLookupWork(
                                                   FullCoordinates->size())}}))
                    return 0;
                  std::set<uint32_t> InductiveCoordinates(
                      FullCoordinates->begin(), FullCoordinates->end());
                  if (InductiveCoordinates.size() != FullCoordinates->size() ||
                      !std::includes(InductiveCoordinates.begin(),
                                     InductiveCoordinates.end(),
                                     Authorized.begin(), Authorized.end()))
                    return 0;
                  if (!intersectGraphGrowthCoordinates(InductiveCoordinates) ||
                      InductiveCoordinates.size() != FullCoordinates->size())
                    return 0;
                  const std::optional<std::vector<va_t>> InductiveTargets =
                      targetsFor(InductiveCoordinates);
                  if (!InductiveTargets)
                    return 0;
                  const std::optional<bool> Growth = queueGraphGrowth(
                      *InductiveTargets,
                      hasCompleteDenseRuntimeCoordinates(InductiveCoordinates));
                  if (!Growth || *Growth)
                    return 0;
                  if (IncompleteIndexDomain)
                    *IncompleteIndexDomain = PreviousIncomplete;
                  Authorized = std::move(InductiveCoordinates);
                  continue;
                }
                if (ExactReplayIncomplete && IncompleteIndexDomain)
                  *IncompleteIndexDomain = true;
                return 0;
              }
              if (!consumeBudgetProducts(
                      {{Authorized.size(), 5},
                       {ExactCoordinates->size(),
                        orderedEvidenceLookupWork(Authorized.size() +
                                                  ExactCoordinates->size()) +
                            4}}))
                return 0;
              std::set<uint32_t> Next = Authorized;
              for (uint32_t Coordinate : *ExactCoordinates) {
                if (Coordinate >= CandidateCapacity)
                  return 0;
                Next.insert(Coordinate);
              }
              if (!intersectGraphGrowthCoordinates(Next))
                return 0;
              if (Next == Authorized) {
                // The current authorized targets were queued before replay.
                // An exact finite subset is complete only for a one-shot
                // dispatch.  If any admitted case reaches this branch again,
                // retire the auxiliary subset and let the ordinary mask/
                // intersection fixed point prove the cyclic domain.  An
                // unmodeled exit is not evidence exhaustion: a relative
                // proposal may carry the authenticated edge into the next
                // immutable graph, but no partial switch may be published.
                if (Authorized.size() < CandidateCapacity) {
                  const size_t RootLookup =
                      orderedEvidenceLookupWork(AuthorizedTargets.size());
                  if (!consumeBudgetProducts(
                          {{AuthorizedTargets.size(), RootLookup + 4}}))
                    return 0;
                  const std::set<va_t> PartialRoots(AuthorizedTargets.begin(),
                                                    AuthorizedTargets.end());
                  bool PartialReachabilityComplete = false;
                  bool PartialControlFlowClosed = false;
                  const std::set<va_t> FromPartialTargets =
                      candidateReachableInstructions(
                          Rec, NoTargets, PartialRoots, Info.StorageRanges,
                          EvidenceBudget, &PartialReachabilityComplete,
                          CertifiedEdgeOverrides, &PartialControlFlowClosed);
                  if (!PartialReachabilityComplete)
                    return failGraphIncomplete();
                  if (!consumeBudgetProducts(
                          {{1, orderedEvidenceLookupWork(
                                   FromPartialTargets.size())}}))
                    return 0;
                  if (FromPartialTargets.count(Rec.Addr)) {
                    ExactFiniteReplayOccurrences = nullptr;
                    ExactFiniteReplayOccurrenceBranches = nullptr;
                    ExactFiniteReplaySharedTargetBranches = nullptr;
                    ExactFiniteReplayMinimumPresentBranches = 0;
                    continue;
                  }
                  if (!PartialControlFlowClosed) {
                    if (ExactFiniteReplayOccurrences == &IndexOccurrences &&
                        Authorized.size() >= limits::kMinJumpTableEntries &&
                        !Info.PreScaledIndex) {
                      const std::optional<uint32_t> DirectBound =
                          currentOccurrenceDenseMaskBound();
                      if (DirectDenseMaskProofIncomplete)
                        return failGraphIncomplete();
                      if (DirectBound) {
                        if (!consumeBudgetProducts({{Authorized.size(), 1}}))
                          return 0;
                        const bool AuthorizedWithinBound =
                            std::all_of(Authorized.begin(), Authorized.end(),
                                        [&](uint32_t Coordinate) {
                                          return Coordinate < *DirectBound;
                                        });
                        if (AuthorizedWithinBound) {
                          if (!consumeBudgetProducts(
                                  {{*DirectBound,
                                    orderedEvidenceLookupWork(*DirectBound) +
                                        4}}))
                            return 0;
                          std::set<uint32_t> DenseCoordinates;
                          for (uint32_t Coordinate = 0;
                               Coordinate < *DirectBound; ++Coordinate)
                            DenseCoordinates.insert(Coordinate);
                          if (!intersectGraphGrowthCoordinates(
                                  DenseCoordinates))
                            return 0;
                          if (DenseCoordinates.size() >=
                              limits::kMinJumpTableEntries) {
                            if (!consumeBudgetProducts(
                                    {{Authorized.size(),
                                      orderedEvidenceLookupWork(
                                          DenseCoordinates.size())}}))
                              return 0;
                            const bool SeedStillAuthorized = std::all_of(
                                Authorized.begin(), Authorized.end(),
                                [&](uint32_t Coordinate) {
                                  return DenseCoordinates.count(Coordinate);
                                });
                            if (SeedStillAuthorized) {
                              const uint32_t PublishedBound =
                                  *DenseCoordinates.rbegin() + 1;
                              const std::optional<std::vector<va_t>>
                                  DenseTargets = targetsFor(DenseCoordinates);
                              if (!DenseTargets)
                                return 0;
                              // queueGraphGrowth may retain proposal state.
                              // Prepay the only remaining output allocation
                              // before that transactional mutation boundary.
                              if (FeasibleCoordinates &&
                                  !consumeBudgetProducts(
                                      {{DenseCoordinates.size(), 3}}))
                                return 0;
                              const std::optional<bool> Growth =
                                  queueGraphGrowth(
                                      *DenseTargets,
                                      hasCompleteDenseRuntimeCoordinates(
                                          DenseCoordinates));
                              if (!Growth || *Growth)
                                return 0;
                              if (UsedNonContiguous)
                                *UsedNonContiguous = false;
                              if (FeasibleCoordinates)
                                FeasibleCoordinates->assign(
                                    DenseCoordinates.begin(),
                                    DenseCoordinates.end());
                              return PublishedBound;
                            }
                          }
                        }
                      }
                    }
                    if (ExactFiniteRelativeClosureUnknown)
                      *ExactFiniteRelativeClosureUnknown = true;
                    return 0;
                  }
                }
                const uint32_t Bound = *Authorized.rbegin() + 1;
                if (Authorized.size() < limits::kMinJumpTableEntries) {
                  if (!AllowRelativeSingletonPublication ||
                      Authorized.size() != 1 || AuthorizedTargets.size() != 1)
                    return 0;
                  if (FeasibleCoordinates &&
                      !consumeBudgetProducts({{Authorized.size(), 3}}))
                    return 0;
                  if (UsedNonContiguous)
                    *UsedNonContiguous = Authorized.size() != Bound;
                  if (FeasibleCoordinates)
                    FeasibleCoordinates->assign(Authorized.begin(),
                                                Authorized.end());
                  *ExactFiniteRelativeSingletonTarget =
                      AuthorizedTargets.front();
                  return Bound;
                }
                if (FeasibleCoordinates &&
                    !consumeBudgetProducts({{Authorized.size(), 3}}))
                  return 0;
                if (UsedNonContiguous)
                  *UsedNonContiguous = Authorized.size() != Bound;
                if (FeasibleCoordinates)
                  FeasibleCoordinates->assign(Authorized.begin(),
                                              Authorized.end());
                return Bound;
              }
              std::optional<std::vector<va_t>> NextTargets = targetsFor(Next);
              if (!NextTargets)
                return 0;
              const std::optional<bool> Growth = queueGraphGrowth(
                  *NextTargets, hasCompleteDenseRuntimeCoordinates(Next));
              if (!Growth)
                return 0;
              if (*Growth)
                return 0;
              Authorized = std::move(Next);
              continue;
            }

            bool ReachabilityComplete = false;
            const std::set<va_t> Reachable = candidateReachableInstructions(
                Rec, AuthorizedTargets, Roots, Info.StorageRanges,
                EvidenceBudget, &ReachabilityComplete, CertifiedEdgeOverrides);
            if (!ReachabilityComplete)
              return failGraphIncomplete();
            if (!consumeBudgetProducts(
                    {{1, orderedEvidenceLookupWork(Reachable.size())}}))
              return 0;
            if (!Reachable.count(CurrentFuncEntry))
              return 0;

            bool CoreIncomplete = false;
            bool CoreSemanticAmbiguous = false;
            bool CoreNonContiguous = false;
            std::vector<uint32_t> CoreCoordinates;
            std::vector<JumpTableMaskKnownOneWitness> CoreKnownOneWitnesses;
            const uint32_t CoreBound = inferBoundsFromMask(
                Rec, FixedPointInfo, AllowNonContiguous, &CoreIncomplete,
                &CoreNonContiguous, &CoreCoordinates, &CoreKnownOneWitnesses,
                /*RequireProducerReachability=*/!AuthorizedTargets.empty(),
                &AuthorizedTargets, &Reachable,
                /*AllowFixedPointBootstrap=*/false,
                /*AllowRawDenseShortcut=*/true, EvidenceBudget,
                &CoreSemanticAmbiguous,
                /*ExactConsumerGroup=*/nullptr, CertifiedEdgeOverrides,
                CertifiedSiblingRuntimeStorage,
                /*ExactFiniteRelativeSingletonTarget=*/nullptr,
                /*ExactFiniteRelativeClosureUnknown=*/nullptr,
                RetainProvisionalRelativeEdges);
            if (CoreSemanticAmbiguous) {
              if (SemanticIndexDomainAmbiguous)
                *SemanticIndexDomainAmbiguous = true;
              return 0;
            }
            if (CoreIncomplete) {
              if (IncompleteIndexDomain)
                *IncompleteIndexDomain = true;
              return 0;
            }

            const size_t CoreCoordinateWork = Info.PreScaledIndex ? 2 : 1;
            if (!consumeBudgetProducts(
                    {{CoreCoordinates.size(), CoreCoordinateWork}}))
              return 0;
            const bool ValidCoreCoordinates =
                CoreBound != 0 && !CoreCoordinates.empty() &&
                std::all_of(CoreCoordinates.begin(), CoreCoordinates.end(),
                            [&](uint32_t Coordinate) {
                              if (!Info.PreScaledIndex)
                                return Coordinate < CandidateCapacity;
                              return slotForCoordinate(Coordinate).has_value();
                            });
            const size_t CoreInsertCount =
                ValidCoreCoordinates ? CoreCoordinates.size() : 0;
            if (CoreInsertCount >
                std::numeric_limits<size_t>::max() - Authorized.size()) {
              consumeBudget(*EvidenceBudget,
                            std::numeric_limits<size_t>::max());
              return 0;
            }
            const size_t NextUpperBound = Authorized.size() + CoreInsertCount;
            // Copy traversal, destination nodes and cleanup, equality scans,
            // per-coordinate validation, ordered closure lookups, and every
            // possible insertion are all paid before constructing Next.
            if (!consumeBudgetProducts(
                    {{Authorized.size(), 5},
                     {CoreBound != 0 && !CoreCoordinates.empty()
                          ? CoreCoordinates.size()
                          : 0,
                      orderedEvidenceLookupWork(Authorized.size()) + 1},
                     {CoreInsertCount,
                      orderedEvidenceLookupWork(NextUpperBound) + 4}}))
              return 0;
            std::set<uint32_t> Next = Authorized;
            if (ValidCoreCoordinates)
              for (uint32_t Coordinate : CoreCoordinates)
                Next.insert(Coordinate);
            if (!intersectGraphGrowthCoordinates(Next))
              return 0;

            const bool CoreClosed =
                CoreBound != 0 && !CoreCoordinates.empty() &&
                std::all_of(CoreCoordinates.begin(), CoreCoordinates.end(),
                            [&](uint32_t Coordinate) {
                              return !isGraphGrowthCoordinate(Coordinate) ||
                                     Authorized.count(Coordinate);
                            });
            if (Next == Authorized) {
              // The seed edge is exact but its destination may not have been
              // decoded when this immutable resolver graph was built.  Queue
              // only the already-authorized targets for recursive descent;
              // do not publish a partial table or admit any additional
              // coordinate until a later graph proves the closed domain.
              const std::optional<bool> Growth = queueGraphGrowth(
                  AuthorizedTargets,
                  hasCompleteDenseRuntimeCoordinates(Authorized));
              if (!Growth)
                return 0;
              const bool NeedsGraphGrowth = *Growth;
              if (!NeedsGraphGrowth &&
                  Authorized.size() >= limits::kMinJumpTableEntries &&
                  CoreClosed) {
                const uint32_t Bound = *Authorized.rbegin() + 1;
                if (FeasibleCoordinates &&
                    !consumeBudgetProducts({{Authorized.size(), 3}}))
                  return 0;
                if (UsedNonContiguous)
                  *UsedNonContiguous = Authorized.size() != Bound;
                if (FeasibleCoordinates)
                  FeasibleCoordinates->assign(Authorized.begin(),
                                              Authorized.end());
                if (KnownOneWitnesses && !CoreKnownOneWitnesses.empty())
                  *KnownOneWitnesses = std::move(CoreKnownOneWitnesses);
                return Bound;
              }
              // This is a normal graph-growth request, not incomplete proof
              // evidence.  Marking the candidate incomplete here makes the
              // enclosing proposal stage roll back the just-recorded
              // exploration target, so a literal seed can never open the
              // case that supplies the next selector domain.  The immutable
              // current graph still publishes no table; the outer stage
              // decodes only these already-authorized targets and retries.
              // If every authorized destination is already a block start,
              // another retry cannot change this graph; record that as an
              // incomplete domain so the unresolved table-shaped branch is
              // preserved fail-closed instead of becoming a tail call.
              if (!NeedsGraphGrowth && IncompleteIndexDomain)
                *IncompleteIndexDomain = true;
              return 0;
            }
            std::optional<std::vector<va_t>> NextTargets = targetsFor(Next);
            if (!NextTargets)
              return 0;
            const std::optional<bool> Growth = queueGraphGrowth(
                *NextTargets, hasCompleteDenseRuntimeCoordinates(Next));
            if (!Growth)
              return 0;
            if (*Growth)
              return 0;
            Authorized = std::move(Next);
          }
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          return 0;
        }
        // A revalidation graph carrying provisional edges must not fall back
        // to proving itself when neither constants nor the empty-edge graph
        // supplied an initial domain.
        if (!Rec.JumpTableTargets.empty()) {
          if (IncompleteIndexDomain)
            *IncompleteIndexDomain = true;
          return 0;
        }
      }
    }
  }
  if (FixedPointGateIncomplete)
    return 0;

  // Layout-specific fixed-point mapping is unnecessary when the runtime
  // domain is already provable without any candidate edge.  Revalidate every
  // provisional graph once with an empty target vector before the strict
  // fallback below.  An authenticated edge-only template may enter this path
  // before Rec publishes successors: its empty-graph selector proof supplies
  // only the capacity used by the bounded replay, whose exact targets are then
  // queued transactionally.  This preserves independently bounded pre-scaled,
  // compact, large, and otherwise non-1:1 layouts while preventing current
  // successors from making a case-local mask reachable.
  if (AllowFixedPointBootstrap && !CandidateTargetsOverride &&
      !ReachableInstructions &&
      (!Rec.JumpTableTargets.empty() || RetainProvisionalRelativeEdges ||
       CertifiedEdgeOverrides != nullptr ||
       AllowInlineZeroCapacityBoundedReplay)) {
    const std::vector<va_t> NoTargets;
    const std::set<va_t> &Roots = ActiveJumpTableProofRoots
                                      ? *ActiveJumpTableProofRoots
                                      : PersistentCFGRoots;
    bool EntryReachabilityComplete = false;
    const std::set<va_t> EntryReachable = candidateReachableInstructions(
        Rec, NoTargets, Roots, Info.StorageRanges, EvidenceBudget,
        &EntryReachabilityComplete, CertifiedEdgeOverrides);
    if (!EntryReachabilityComplete)
      return failGraphIncomplete();
    if (!consumeBudgetProducts(
            {{1, orderedEvidenceLookupWork(EntryReachable.size())}}))
      return 0;
    if (EntryReachable.count(CurrentFuncEntry)) {
      bool EntryIncomplete = false;
      bool EntrySemanticAmbiguous = false;
      bool EntryNonContiguous = false;
      std::vector<uint32_t> EntryCoordinates;
      std::vector<JumpTableMaskKnownOneWitness> EntryKnownOneWitnesses;
      const uint32_t EntryBound = inferBoundsFromMask(
          Rec, Info, AllowNonContiguous, &EntryIncomplete, &EntryNonContiguous,
          &EntryCoordinates, &EntryKnownOneWitnesses,
          /*RequireProducerReachability=*/true, &NoTargets, &EntryReachable,
          /*AllowFixedPointBootstrap=*/false,
          /*AllowRawDenseShortcut=*/true, EvidenceBudget,
          &EntrySemanticAmbiguous,
          /*ExactConsumerGroup=*/nullptr, CertifiedEdgeOverrides,
          CertifiedSiblingRuntimeStorage,
          /*ExactFiniteRelativeSingletonTarget=*/nullptr,
          /*ExactFiniteRelativeClosureUnknown=*/nullptr,
          RetainProvisionalRelativeEdges);
      if (EntrySemanticAmbiguous) {
        if (SemanticIndexDomainAmbiguous)
          *SemanticIndexDomainAmbiguous = true;
        return 0;
      }
      if (EntryBound != 0 && !EntryIncomplete && !EntryCoordinates.empty()) {
        // An inline relative table may carry no relocation-derived physical
        // capacity even though the empty-edge graph independently proves a
        // finite selector envelope.  Use that envelope only as the upper
        // limit for a validated table read, then enter the existing
        // candidate-local least fixed point.  This does not authorize every
        // coordinate below EntryBound: readTableEntries validates the mapping,
        // while EntryCoordinates remain the sole initial runtime authority.
        if (Info.PhysicalCapacity == 0) {
          if (!consumeInfoCopy(Info))
            return 0;
          JumpTableInfo BoundedInfo = Info;
          // EntryBound is the empty-edge selector envelope, often the mask
          // width. It is a read ceiling, not permission to decode slots an
          // authenticated guard already excludes. Those slots can be
          // executable and still name this dispatch; queuing them as edges
          // abandons the guarded table.
          uint32_t ReplayCapacity = EntryBound;
          if (Info.AuthenticatedGuardBound >= limits::kMinJumpTableEntries &&
              Info.AuthenticatedGuardBound < ReplayCapacity)
            ReplayCapacity = Info.AuthenticatedGuardBound;
          BoundedInfo.PhysicalCapacity = ReplayCapacity;
          bool ReplayIncomplete = false;
          bool ReplaySemanticAmbiguous = false;
          bool ReplayNonContiguous = false;
          std::vector<uint32_t> ReplayCoordinates;
          std::vector<JumpTableMaskKnownOneWitness> ReplayKnownOneWitnesses;
          const uint32_t ReplayBound = inferBoundsFromMask(
              Rec, BoundedInfo, AllowNonContiguous, &ReplayIncomplete,
              &ReplayNonContiguous, &ReplayCoordinates,
              &ReplayKnownOneWitnesses,
              /*RequireProducerReachability=*/false,
              /*CandidateTargetsOverride=*/nullptr,
              /*ReachableInstructions=*/nullptr,
              /*AllowFixedPointBootstrap=*/true,
              /*AllowRawDenseShortcut=*/true, EvidenceBudget,
              &ReplaySemanticAmbiguous, ExactConsumerGroup,
              CertifiedEdgeOverrides, CertifiedSiblingRuntimeStorage,
              ExactFiniteRelativeSingletonTarget,
              ExactFiniteRelativeClosureUnknown,
              RetainProvisionalRelativeEdges);
          if (ReplaySemanticAmbiguous) {
            if (SemanticIndexDomainAmbiguous)
              *SemanticIndexDomainAmbiguous = true;
            return 0;
          }
          if (ReplayIncomplete)
            return failGraphIncomplete();
          if (ReplayBound != 0 && !ReplayCoordinates.empty()) {
            if (UsedNonContiguous)
              *UsedNonContiguous = ReplayNonContiguous;
            if (FeasibleCoordinates)
              *FeasibleCoordinates = std::move(ReplayCoordinates);
            if (KnownOneWitnesses)
              *KnownOneWitnesses = std::move(ReplayKnownOneWitnesses);
            return ReplayBound;
          }
        }
        // Layouts that cannot use the coordinate-to-target fixed point above
        // may retain an empty-edge certificate only when every provisional
        // destination is one-shot: no ordinary path from a candidate target
        // can return to this exact dispatch and mutate the selector.  Charge
        // the second graph snapshot to the same aggregate allowance.
        const size_t CandidateRootCount = Rec.JumpTableTargets.size();
        if (!consumeBudgetProducts(
                {{CandidateRootCount,
                  orderedEvidenceLookupWork(CandidateRootCount) + 4}}))
          return 0;
        const std::set<va_t> CandidateRoots(Rec.JumpTableTargets.begin(),
                                            Rec.JumpTableTargets.end());
        bool CandidateReachabilityComplete = false;
        const std::set<va_t> FromCandidateTargets =
            candidateReachableInstructions(Rec, NoTargets, CandidateRoots,
                                           Info.StorageRanges, EvidenceBudget,
                                           &CandidateReachabilityComplete,
                                           CertifiedEdgeOverrides);
        if (!CandidateReachabilityComplete)
          return failGraphIncomplete();
        if (!consumeBudgetProducts(
                {{CandidateRoots.size(),
                  orderedEvidenceLookupWork(FromCandidateTargets.size()) + 1},
                 {1, orderedEvidenceLookupWork(FromCandidateTargets.size())}}))
          return 0;
        const bool AllCandidateRootsDecoded = std::all_of(
            CandidateRoots.begin(), CandidateRoots.end(),
            [&](va_t Target) { return FromCandidateTargets.count(Target); });
        if (AllCandidateRootsDecoded && !FromCandidateTargets.count(Rec.Addr)) {
          if (UsedNonContiguous)
            *UsedNonContiguous = EntryNonContiguous;
          if (FeasibleCoordinates)
            *FeasibleCoordinates = std::move(EntryCoordinates);
          if (KnownOneWitnesses)
            *KnownOneWitnesses = std::move(EntryKnownOneWitnesses);
          return EntryBound;
        }
      }
    }
  }

  // A graph that already carries provisional targets must be revalidated only
  // through the candidate-local least fixed point above.  If its physical
  // layout cannot enter that proof, retaining the current edges in an ordinary
  // resolver query would let the proposal certify its own producers.
  if (AllowFixedPointBootstrap && !CandidateTargetsOverride &&
      !ReachableInstructions && !Rec.JumpTableTargets.empty()) {
    if (IncompleteIndexDomain)
      *IncompleteIndexDomain = true;
    return 0;
  }

  const bool ProposeByteZeroExtensions =
      Info.AuthenticatedGuardBound == 0 && Info.AuthenticatedModuloBound == 0;
  auto isByteZeroExtension = [](const LowOp &Op) {
    return Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs >= 1 &&
           Op.Inputs[0].Size == 1 && !Op.Inputs[0].isConst() &&
           Op.Output.Size > 1;
  };
  // Masks are proposed from the code between the entry and the dispatch, and
  // elsewhere only by writes to the index register itself: a loop that
  // fetches and masks its next opcode at the end of a handler writes the
  // register the dispatch reads and jumps back.  A proposal is no evidence;
  // the occurrence queries below decide which producers reach the index.
  const TargetRegInfo &IndexTRI = getTargetRegInfo(CurrentImg->Arch);
  std::optional<std::pair<uint64_t, uint16_t>> IndexContainer;
  if (Info.IndexValueAtUse.isReg())
    IndexContainer = IndexTRI.findWideReg(Info.IndexValueAtUse.Offset,
                                          Info.IndexValueAtUse.Size);
  auto proposesMasks = [&](va_t Addr,
                           const InsnRecord &Insn) -> std::optional<bool> {
    if (Addr >= CurrentFuncEntry && Addr <= Rec.Addr)
      return true;
    if (!IndexContainer)
      return false;
    if (!consumeWork(Insn.Ops.size()))
      return std::nullopt;
    return std::any_of(Insn.Ops.begin(), Insn.Ops.end(), [&](const LowOp &Op) {
      return (Op.Opcode == NdOp::INT_AND ||
              (ProposeByteZeroExtensions && isByteZeroExtension(Op))) &&
             Op.Output.isReg() &&
             IndexTRI.findWideReg(Op.Output.Offset, Op.Output.Size) ==
                 *IndexContainer;
    });
  };
  if (!consumeWork(orderedEvidenceLookupWork(Insns.size())))
    return failGraphIncomplete();
  size_t RetainedOpCount = 0;
  for (auto It = Insns.begin(); It != Insns.end(); ++It) {
    if (!consumeWork(1))
      return failGraphIncomplete();
    const std::optional<bool> Proposes = proposesMasks(It->first, It->second);
    if (!Proposes)
      return failGraphIncomplete();
    if (!*Proposes)
      continue;
    if (ReachableInstructions &&
        !consumeWork(orderedEvidenceLookupWork(ReachableInstructions->size())))
      return failGraphIncomplete();
    if (!ReachableInstructions || ReachableInstructions->count(It->first)) {
      if (It->second.Ops.size() >
          std::numeric_limits<size_t>::max() - RetainedOpCount)
        return failGraphIncomplete();
      RetainedOpCount += It->second.Ops.size();
    }
  }
  // Traverse the immutable instruction range a second time only after the
  // complete retained LowIR vector, its single allocation, and future cleanup
  // have been paid.  reserve() prevents hidden capacity-transition copies.
  if (!consumeWorkProducts({{RetainedOpCount, 3}, {1, 2}}) ||
      !consumeWork(orderedEvidenceLookupWork(Insns.size())))
    return failGraphIncomplete();
  std::vector<LowOp> Ops;
  Ops.reserve(RetainedOpCount);
  for (auto It = Insns.begin(); It != Insns.end(); ++It) {
    if (!consumeWork(1))
      return failGraphIncomplete();
    const std::optional<bool> Proposes = proposesMasks(It->first, It->second);
    if (!Proposes)
      return failGraphIncomplete();
    if (!*Proposes)
      continue;
    if (ReachableInstructions &&
        !consumeWork(orderedEvidenceLookupWork(ReachableInstructions->size())))
      return failGraphIncomplete();
    if (!ReachableInstructions || ReachableInstructions->count(It->first))
      Ops.insert(Ops.end(), It->second.Ops.begin(), It->second.Ops.end());
  }

  struct MaskCandidate {
    JumpTableValueOccurrence Output;
    NdVar DynamicInput;
    uint32_t Bound = 0;
    uint32_t Mask = 0;
    std::vector<uint32_t> Coordinates;
    bool CompleteDomain = false;
    bool NonContiguous = false;
    // A zero extension's mask is its input width: it has no constant to prove.
    std::optional<JumpTableValueQuery> ConstantProof;
  };
  std::vector<MaskCandidate> Candidates;
  std::vector<JumpTableValueOccurrence> RelevantMaskRoots;
  auto FailIncomplete = [&]() -> uint32_t {
    if (IncompleteIndexDomain)
      *IncompleteIndexDomain = true;
    return 0;
  };
  auto ensureAppendCapacity = [&](auto &Values) {
    if (Values.size() < Values.capacity())
      return true;
    const size_t Max = std::numeric_limits<size_t>::max();
    if (Values.size() == Max)
      return consumeWork(Max);
    const size_t Required = Values.size() + 1;
    const size_t Doubled =
        Values.capacity() == 0
            ? size_t{1}
            : (Values.capacity() > Max / 2 ? Max : Values.capacity() * 2);
    const size_t NewCapacity = std::max(Required, Doubled);
    // Pay new storage construction and eventual cleanup plus every retained
    // element moved during the capacity transition before reserve allocates.
    if (NewCapacity == Max ||
        !consumeWorkProducts({{NewCapacity, 2}, {Values.size(), 1}}))
      return false;
    Values.reserve(NewCapacity);
    return true;
  };

  enum class ConstantLookupKind : uint8_t { NoProof, Value, Exhausted };
  struct ConstantLookupResult {
    ConstantLookupKind Kind = ConstantLookupKind::NoProof;
    int64_t Value = 0;
  };
  std::function<ConstantLookupResult(int, NdVar, int)> constValueOf =
      [&](int FromIdx, NdVar V, int Depth) -> ConstantLookupResult {
    if (V.isConst()) {
      // Constants are proposal syntax only.  Reject an unsigned high-bit
      // pattern that cannot be represented as the signed transform addend.
      if (V.Offset > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        return {};
      return {ConstantLookupKind::Value, static_cast<int64_t>(V.Offset)};
    }
    if ((!V.isReg() && !V.isTemp()) || Depth > limits::kMaxQuasiCopyDepth)
      return {};
    int Definition = -1;
    for (int I = FromIdx; I >= 0; --I) {
      if (!consumeWork(1))
        return {ConstantLookupKind::Exhausted, 0};
      const NdVar &Output = Ops[I].Output;
      if (Output.Space == V.Space && Output.Offset == V.Offset) {
        Definition = I;
        break;
      }
    }
    if (Definition < 0)
      return {};
    const LowOp &Op = Ops[Definition];
    if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
         Op.Opcode == NdOp::INT_SEXT) &&
        Op.NumInputs >= 1)
      return constValueOf(Definition - 1, Op.Inputs[0], Depth + 1);
    return {};
  };

  auto conditionalMergeOutput =
      [](const LowOp &Producer,
         const InsnRecord &Insn) -> std::optional<JumpTableValueOccurrence> {
    for (const LowOp &Merge : Insn.Ops) {
      if (Merge.Opcode != NdOp::SELECT || Merge.NumInputs < 3 ||
          Merge.Output.Size == 0)
        continue;
      for (int Arm = 1; Arm < std::min<int>(Merge.NumInputs, 3); ++Arm)
        if (Merge.Inputs[Arm].Space == Producer.Output.Space &&
            Merge.Inputs[Arm].Offset == Producer.Output.Offset &&
            Merge.Inputs[Arm].Size == Producer.Output.Size)
          return JumpTableValueOccurrence{Merge.Output, Merge.Addr, Merge.Seq,
                                          /*DefinedAtPoint=*/true};
    }
    return std::nullopt;
  };

  // A lexical COPY trace is used only to propose the encoded mask value.  It
  // is not evidence: the batch query below re-resolves the operand at the AND
  // use through the complete CFG, exact lane, canonical frame epoch, and call/
  // atomic/unknown-alias barriers.  A sibling or stale lifetime therefore
  // merely proposes a value whose occurrence proof fails.
  for (int I = 0; I < static_cast<int>(Ops.size()); ++I) {
    if (!consumeWork(1))
      return FailIncomplete();
    const LowOp &Op = Ops[I];
    // A zero extension from a byte bounds its output as `& 0xff` does.  Only
    // an index that is exactly such an output proves its domain this way;
    // functions zero-extend byte loads and flags everywhere, so these are no
    // evidence that some other index depends on a mask.  They are proposed
    // only when no guard or modulo proof bounds the index: such a domain is
    // never wider than a byte's, and the proposals cost a proof each.
    if (isByteZeroExtension(Op)) {
      if (!ProposeByteZeroExtensions)
        continue;
      if (!consumeWork(orderedEvidenceLookupWork(Insns.size())))
        return FailIncomplete();
      const auto InsnIt = Insns.find(Op.Addr);
      if (InsnIt == Insns.end())
        continue;
      constexpr uint32_t ByteMask = 0xff;
      std::vector<uint32_t> Coordinates;
      if (!consumeWork(ByteMask + 1))
        return FailIncomplete();
      for (uint32_t Value = 0; Value <= ByteMask; ++Value) {
        if (!ensureAppendCapacity(Coordinates) || !consumeWork(1))
          return FailIncomplete();
        Coordinates.push_back(Value);
      }
      if (!consumeWork(InsnIt->second.Ops.size()))
        return FailIncomplete();
      const bool IncompleteProducer =
          InsnIt->second.IsInstructionGuard ||
          conditionalMergeOutput(Op, InsnIt->second).has_value();
      if (!ensureAppendCapacity(Candidates) || !consumeWork(1))
        return FailIncomplete();
      Candidates.push_back({{Op.Output, Op.Addr, Op.Seq,
                             /*DefinedAtPoint=*/true},
                            Op.Inputs[0],
                            ByteMask + 1,
                            ByteMask,
                            std::move(Coordinates),
                            !IncompleteProducer,
                            /*NonContiguous=*/false,
                            /*ConstantProof=*/std::nullopt});
      continue;
    }
    if (Op.Opcode != NdOp::INT_AND || Op.NumInputs < 2 || Op.Output.Size == 0)
      continue;
    if (detail::isConstantOnlyScalarMask(Op))
      continue;
    if (!ensureAppendCapacity(RelevantMaskRoots) || !consumeWork(1))
      return FailIncomplete();
    RelevantMaskRoots.push_back(
        {Op.Output, Op.Addr, Op.Seq, /*DefinedAtPoint=*/true});
    if (!consumeWork(orderedEvidenceLookupWork(Insns.size())))
      return FailIncomplete();
    const auto InsnIt = Insns.find(Op.Addr);
    if (InsnIt == Insns.end())
      continue;
    for (int ConstantSide = 0; ConstantSide < 2; ++ConstantSide) {
      if (!consumeWork(1))
        return FailIncomplete();
      const NdVar &MaskOperand = Op.Inputs[ConstantSide];
      const NdVar &DynamicOperand = Op.Inputs[1 - ConstantSide];
      const ConstantLookupResult Proposed = constValueOf(I - 1, MaskOperand, 0);
      if (Proposed.Kind == ConstantLookupKind::Exhausted)
        return FailIncomplete();
      const std::optional<uint64_t> ConstantWidthMask =
          integerWidthMask(MaskOperand.Size);
      if (Proposed.Kind != ConstantLookupKind::Value || !ConstantWidthMask)
        continue;
      // INT_AND coerces both inputs to the output width.  The encoded constant
      // is zero-extended/truncated to that width, and a narrower dynamic input
      // cannot make the newly introduced high bits nonzero.  Deriving the
      // domain from the constant operand's own width would over-count an i8
      // output masked by i16(0x1ff), while ignoring the dynamic width would
      // over-count zext(i8) & i16(0x1ff).
      const std::optional<uint64_t> EffectiveMask = effectiveIntegerAndMask(
          static_cast<uint64_t>(Proposed.Value), MaskOperand.Size,
          DynamicOperand.Size, Op.Output.Size);
      if (!EffectiveMask)
        continue;
      uint64_t Mask = *EffectiveMask;
      if (Mask == 0)
        continue;
      const bool NonContiguous = (Mask & (Mask + 1)) != 0;
      if (NonContiguous && !AllowNonContiguous)
        continue;
      // For an arbitrary bit mask M, every result lies in the exact physical
      // coordinate interval [0,M].  Filling M's zero bits to the next low-bit
      // mask over-counts a trailing slot (`x & 0x1e` has max 30, not 31) and
      // previously relied on min(relocation-run, mask-bound) to hide it.
      // Preserve M itself; gaps inside [0,M] are handled as dense filler slots.
      const bool DomainRepresentable =
          Mask != std::numeric_limits<uint64_t>::max() &&
          Mask + 1 >= limits::kMinJumpTableEntries &&
          Mask + 1 <= limits::kMaxJumpTableEntries;
      std::vector<uint32_t> Coordinates;
      if (DomainRepresentable) {
        // The dense coordinate walk is retained evidence, not a free
        // by-product of one mask proposal.  Charge before any allocation.
        if (!consumeWork(static_cast<size_t>(Mask) + 1))
          return FailIncomplete();
        for (uint32_t Value = 0; Value <= static_cast<uint32_t>(Mask); ++Value)
          if ((Value & ~static_cast<uint32_t>(Mask)) == 0) {
            if (!ensureAppendCapacity(Coordinates) || !consumeWork(1))
              return FailIncomplete();
            Coordinates.push_back(Value);
          }
      }

      JumpTableValueQuery ConstantProof;
      ConstantProof.Candidate = MaskOperand;
      ConstantProof.UseAddr = Op.Addr;
      ConstantProof.UseSeq = Op.Seq;
      // A literal transported through a register COPY remains an unclassified
      // constant, while arithmetic occurrences are classified as scalar.
      // Match both integer forms without admitting address-owned constants.
      if (!ensureAppendCapacity(ConstantProof.Alternatives) || !consumeWork(1))
        return FailIncomplete();
      ConstantProof.Alternatives.push_back(
          {NdVar::cst(static_cast<uint64_t>(Proposed.Value) &
                          *ConstantWidthMask,
                      MaskOperand.Size),
           InvalidVA, -1, false});
      if (!ensureAppendCapacity(ConstantProof.Alternatives) || !consumeWork(1))
        return FailIncomplete();
      ConstantProof.Alternatives.push_back(
          {NdVar::scalar(static_cast<uint64_t>(Proposed.Value) &
                             *ConstantWidthMask,
                         MaskOperand.Size),
           InvalidVA, -1, false});
      JumpTableValueOccurrence BoundedOutput{Op.Output, Op.Addr, Op.Seq,
                                             /*DefinedAtPoint=*/true};
      // Register-predicated ARM operations are represented as an explicit
      // SELECT inside one InsnRecord and do not necessarily set
      // IsInstructionGuard.  Either form leaves an unmasked feasible arm and
      // is therefore an incomplete domain until a separate path proof shows
      // the predicate is always true at the table load.
      if (!consumeWork(InsnIt->second.Ops.size()))
        return FailIncomplete();
      const std::optional<JumpTableValueOccurrence> ConditionalOutput =
          conditionalMergeOutput(Op, InsnIt->second);
      const bool IncompleteProducer = InsnIt->second.IsInstructionGuard ||
                                      ConditionalOutput.has_value() ||
                                      !DomainRepresentable;
      if (!ensureAppendCapacity(Candidates) || !consumeWork(1))
        return FailIncomplete();
      Candidates.push_back(
          {BoundedOutput, DynamicOperand,
           DomainRepresentable ? static_cast<uint32_t>(Mask + 1) : 0u,
           static_cast<uint32_t>(Mask), std::move(Coordinates),
           !IncompleteProducer, NonContiguous, std::move(ConstantProof)});
    }
  }
  if (Candidates.empty() && RelevantMaskRoots.empty())
    return 0;

  std::vector<JumpTableValueQuery> ConstantQueries;
  // Each retained constant-proof query owns unclassified and scalar forms.
  if (!consumeWorkProducts({{Candidates.size(), 3}, {Candidates.size(), 1}}))
    return FailIncomplete();
  ConstantQueries.reserve(Candidates.size());
  for (const MaskCandidate &Candidate : Candidates)
    if (Candidate.ConstantProof)
      ConstantQueries.push_back(*Candidate.ConstantProof);
  std::vector<bool> ConstantMatches;
  if (!ConstantQueries.empty()) {
    bool ConstantAnalysisComplete = false;
    ConstantMatches = matchAtUses(ConstantQueries, &ConstantAnalysisComplete);
    if (!ConstantAnalysisComplete ||
        ConstantMatches.size() != ConstantQueries.size())
      return FailIncomplete();
  }
  std::vector<bool> ConstantsMatch;
  ConstantsMatch.reserve(Candidates.size());
  for (size_t I = 0, Next = 0; I < Candidates.size(); ++I)
    ConstantsMatch.push_back(!Candidates[I].ConstantProof ||
                             ConstantMatches[Next++]);

  // A negative translation after a mask is safe only when every feasible mask
  // coordinate is at least the translation magnitude.  Clang commonly proves
  // that lower bound by setting a bit before the mask (`(x | 1) & 7; --x`).
  // Recover those known-one bits occurrence-locally: lexical ORs merely propose
  // outputs/constants, while the two batched queries below prove both the OR
  // constant at its own use and that every reaching arm of the AND's dynamic
  // input is one of the exact OR outputs carrying the same required bits.
  struct KnownOneProducer {
    JumpTableValueOccurrence Output;
    NdVar ConstantOperand;
    uint64_t KnownOneBits = 0;
    JumpTableValueQuery ConstantProof;
  };
  std::vector<KnownOneProducer> KnownOneProducers;
  for (int I = 0; I < static_cast<int>(Ops.size()); ++I) {
    if (!consumeWork(1))
      return FailIncomplete();
    const LowOp &Op = Ops[I];
    if (Op.Opcode != NdOp::INT_OR || Op.NumInputs < 2 || Op.Output.Size == 0)
      continue;
    const std::optional<uint64_t> OutputMask = integerWidthMask(Op.Output.Size);
    if (!OutputMask)
      continue;
    for (int ConstantSide = 0; ConstantSide < 2; ++ConstantSide) {
      const NdVar &ConstantOperand = Op.Inputs[ConstantSide];
      const ConstantLookupResult Proposed =
          constValueOf(I - 1, ConstantOperand, 0);
      if (Proposed.Kind == ConstantLookupKind::Exhausted)
        return FailIncomplete();
      if (Proposed.Kind != ConstantLookupKind::Value)
        continue;
      const uint64_t KnownOneBits =
          static_cast<uint64_t>(Proposed.Value) & *OutputMask;
      if (KnownOneBits == 0)
        continue;
      if (!consumeWorkProducts({{1, 4}}))
        return FailIncomplete();
      JumpTableValueQuery ConstantProof;
      ConstantProof.Candidate = ConstantOperand;
      ConstantProof.UseAddr = Op.Addr;
      ConstantProof.UseSeq = Op.Seq;
      ConstantProof.Alternatives.push_back(
          {NdVar::scalar(KnownOneBits, ConstantOperand.Size), InvalidVA, -1,
           false});
      if (!ensureAppendCapacity(KnownOneProducers))
        return FailIncomplete();
      KnownOneProducers.push_back(
          {{Op.Output, Op.Addr, Op.Seq, /*DefinedAtPoint=*/true},
           ConstantOperand,
           KnownOneBits,
           std::move(ConstantProof)});
      break;
    }
  }

  std::vector<bool> KnownOneConstantsMatch;
  if (!KnownOneProducers.empty()) {
    if (!consumeWorkProducts({{KnownOneProducers.size(), 2}}))
      return FailIncomplete();
    std::vector<JumpTableValueQuery> Queries;
    Queries.reserve(KnownOneProducers.size());
    for (KnownOneProducer &Producer : KnownOneProducers)
      Queries.push_back(std::move(Producer.ConstantProof));
    bool AnalysisComplete = false;
    KnownOneConstantsMatch = matchAtUses(Queries, &AnalysisComplete);
    if (!AnalysisComplete ||
        KnownOneConstantsMatch.size() != KnownOneProducers.size())
      return FailIncomplete();
  }

  struct KnownOneGroup {
    size_t CandidateIndex = 0;
    uint32_t RequiredBits = 0;
    std::vector<JumpTableValueOccurrence> Producers;
    std::vector<size_t> ProducerIndices;
  };
  std::vector<KnownOneGroup> KnownOneGroups;
  for (size_t CandidateIndex = 0; CandidateIndex < Candidates.size();
       ++CandidateIndex) {
    MaskCandidate &Candidate = Candidates[CandidateIndex];
    if (!Candidate.CompleteDomain)
      continue;
    for (size_t ProducerIndex = 0; ProducerIndex < KnownOneProducers.size();
         ++ProducerIndex) {
      if (!consumeWork(1))
        return FailIncomplete();
      const KnownOneProducer &Producer = KnownOneProducers[ProducerIndex];
      if (!KnownOneConstantsMatch[ProducerIndex] ||
          Producer.Output.Value.Size != Candidate.DynamicInput.Size)
        continue;
      const uint32_t RequiredBits =
          static_cast<uint32_t>(Producer.KnownOneBits) & Candidate.Mask;
      if (RequiredBits == 0)
        continue;
      if (!consumeWork(KnownOneGroups.size()))
        return FailIncomplete();
      auto Group =
          std::find_if(KnownOneGroups.begin(), KnownOneGroups.end(),
                       [&](const KnownOneGroup &Known) {
                         return Known.CandidateIndex == CandidateIndex &&
                                Known.RequiredBits == RequiredBits;
                       });
      if (Group == KnownOneGroups.end()) {
        if (!consumeWorkProducts({{1, 3}}))
          return FailIncomplete();
        if (!ensureAppendCapacity(KnownOneGroups))
          return FailIncomplete();
        KnownOneGroup NewGroup;
        NewGroup.CandidateIndex = CandidateIndex;
        NewGroup.RequiredBits = RequiredBits;
        if (!ensureAppendCapacity(NewGroup.Producers) ||
            !ensureAppendCapacity(NewGroup.ProducerIndices))
          return FailIncomplete();
        NewGroup.Producers.push_back(Producer.Output);
        NewGroup.ProducerIndices.push_back(ProducerIndex);
        KnownOneGroups.push_back(std::move(NewGroup));
      } else {
        if (!consumeWorkProducts({{1, 2}}))
          return FailIncomplete();
        if (!ensureAppendCapacity(Group->Producers) ||
            !ensureAppendCapacity(Group->ProducerIndices))
          return FailIncomplete();
        Group->Producers.push_back(Producer.Output);
        Group->ProducerIndices.push_back(ProducerIndex);
      }
    }
  }

  if (!consumeWork(Candidates.size()))
    return FailIncomplete();
  std::vector<std::vector<size_t>> MatchedKnownOneProducers(Candidates.size());
  if (!KnownOneGroups.empty()) {
    if (!consumeWorkProducts(
            {{KnownOneGroups.size(), 1}, {Candidates.size(), 1}}))
      return FailIncomplete();
    std::vector<JumpTableValueQuery> Queries;
    Queries.reserve(KnownOneGroups.size());
    for (KnownOneGroup &Group : KnownOneGroups) {
      JumpTableValueQuery Query;
      const MaskCandidate &Candidate = Candidates[Group.CandidateIndex];
      Query.Candidate = Candidate.DynamicInput;
      Query.UseAddr = Candidate.Output.Addr;
      Query.UseSeq = Candidate.Output.Seq;
      Query.Alternatives = std::move(Group.Producers);
      Queries.push_back(std::move(Query));
    }
    bool AnalysisComplete = false;
    const std::vector<bool> Matches = matchAtUses(Queries, &AnalysisComplete);
    if (!AnalysisComplete || Matches.size() != KnownOneGroups.size())
      return FailIncomplete();
    if (!consumeWork(Matches.size()))
      return FailIncomplete();
    size_t SingletonCount = 0;
    for (size_t I = 0; I < Matches.size(); ++I) {
      if (!Matches[I])
        continue;
      if (Queries[I].Alternatives.size() >
          std::numeric_limits<size_t>::max() - SingletonCount)
        return FailIncomplete();
      SingletonCount += Queries[I].Alternatives.size();
    }
    // A union proof says every arm is one member of the group, but attaching
    // every member makes the final certificate depend on unrelated/provisional
    // siblings.  Admit known-one refinement only when one exact OR occurrence
    // alone covers every reaching arm.  This is deliberately conservative for
    // true multi-producer PHIs and keeps the certificate proof-minimal.
    if (!consumeWorkProducts({{SingletonCount, 3}, {Matches.size(), 1}}))
      return FailIncomplete();
    struct SingletonKnownOneProof {
      size_t GroupIndex = 0;
      size_t ProducerSlot = 0;
    };
    std::vector<SingletonKnownOneProof> SingletonProofs;
    std::vector<JumpTableValueQuery> SingletonQueries;
    SingletonProofs.reserve(SingletonCount);
    SingletonQueries.reserve(SingletonCount);
    for (size_t I = 0; I < Matches.size(); ++I) {
      if (!Matches[I])
        continue;
      const MaskCandidate &Candidate =
          Candidates[KnownOneGroups[I].CandidateIndex];
      for (size_t ProducerSlot = 0;
           ProducerSlot < Queries[I].Alternatives.size(); ++ProducerSlot) {
        JumpTableValueQuery Query;
        Query.Candidate = Candidate.DynamicInput;
        Query.UseAddr = Candidate.Output.Addr;
        Query.UseSeq = Candidate.Output.Seq;
        Query.Alternatives.push_back(Queries[I].Alternatives[ProducerSlot]);
        SingletonProofs.push_back({I, ProducerSlot});
        SingletonQueries.push_back(std::move(Query));
      }
    }
    bool SingletonAnalysisComplete = SingletonQueries.empty();
    const std::vector<bool> SingletonMatches =
        SingletonQueries.empty()
            ? std::vector<bool>{}
            : matchAtUses(SingletonQueries, &SingletonAnalysisComplete);
    if (!SingletonAnalysisComplete ||
        SingletonMatches.size() != SingletonProofs.size())
      return FailIncomplete();
    if (!consumeWork(SingletonMatches.size()))
      return FailIncomplete();
    std::vector<uint32_t> RequiredBitsByCandidate(Candidates.size(), 0);
    std::vector<bool> SelectedGroup(KnownOneGroups.size(), false);
    for (size_t I = 0; I < SingletonMatches.size(); ++I) {
      if (!SingletonMatches[I])
        continue;
      const SingletonKnownOneProof &Proof = SingletonProofs[I];
      if (SelectedGroup[Proof.GroupIndex])
        continue;
      SelectedGroup[Proof.GroupIndex] = true;
      const KnownOneGroup &Group = KnownOneGroups[Proof.GroupIndex];
      const size_t CandidateIndex = Group.CandidateIndex;
      RequiredBitsByCandidate[CandidateIndex] |= Group.RequiredBits;
      auto &Matched = MatchedKnownOneProducers[CandidateIndex];
      if (!ensureAppendCapacity(Matched) || !consumeWork(1))
        return FailIncomplete();
      Matched.push_back(Group.ProducerIndices[Proof.ProducerSlot]);
    }
    for (size_t I = 0; I < Candidates.size(); ++I) {
      MaskCandidate &Candidate = Candidates[I];
      const uint32_t RequiredBits = RequiredBitsByCandidate[I];
      if (RequiredBits == 0)
        continue;
      if (!consumeWorkProducts({{Candidate.Coordinates.size(), 2}}))
        return FailIncomplete();
      std::vector<uint32_t> RefinedCoordinates;
      RefinedCoordinates.reserve(Candidate.Coordinates.size());
      for (uint32_t Coordinate : Candidate.Coordinates)
        if ((Coordinate & RequiredBits) == RequiredBits)
          RefinedCoordinates.push_back(Coordinate);
      if (RefinedCoordinates.size() < limits::kMinJumpTableEntries) {
        Candidate.CompleteDomain = false;
        Candidate.Bound = 0;
        Candidate.Coordinates.clear();
        continue;
      }
      Candidate.Coordinates = std::move(RefinedCoordinates);
      Candidate.Bound = Candidate.Coordinates.back() + 1;
      Candidate.NonContiguous |=
          Candidate.Coordinates.size() != Candidate.Bound;
    }
  }

  // Keep lower-bound witnesses attached to the exact producer occurrence whose
  // domain they refined.  A dead sibling OR must not contaminate an unrelated
  // selected domain merely because both happened to match during the batched
  // scan.  Translation/intersection closure below propagates this lineage only
  // along exact proven producer edges, and the caller receives the lineage of
  // the domain that actually wins.
  struct MaskWitnessLineage {
    JumpTableValueOccurrence Output;
    std::vector<JumpTableMaskKnownOneWitness> Witnesses;
  };
  std::vector<MaskWitnessLineage> MaskWitnessLineages;
  bool WitnessLineageComplete = true;
  auto sameOccurrence = [](const JumpTableValueOccurrence &A,
                           const JumpTableValueOccurrence &B) {
    return A == B;
  };
  auto findWitnessLineage =
      [&](const JumpTableValueOccurrence &Output) -> MaskWitnessLineage * {
    if (!consumeWork(MaskWitnessLineages.size())) {
      WitnessLineageComplete = false;
      return nullptr;
    }
    auto It =
        std::find_if(MaskWitnessLineages.begin(), MaskWitnessLineages.end(),
                     [&](const MaskWitnessLineage &Lineage) {
                       return sameOccurrence(Lineage.Output, Output);
                     });
    return It == MaskWitnessLineages.end() ? nullptr : &*It;
  };
  auto appendUniqueWitness = [&](auto &Values,
                                 const JumpTableMaskKnownOneWitness &Witness) {
    if (!consumeWork(Values.size()))
      return false;
    if (std::find(Values.begin(), Values.end(), Witness) != Values.end())
      return true;
    if (!ensureAppendCapacity(Values) || !consumeWork(1))
      return false;
    Values.push_back(Witness);
    return true;
  };
  auto appendLineage = [&](const JumpTableValueOccurrence &Output,
                           const auto &Witnesses) {
    MaskWitnessLineage *Lineage = findWitnessLineage(Output);
    if (!WitnessLineageComplete)
      return false;
    if (!Lineage) {
      if (!ensureAppendCapacity(MaskWitnessLineages) || !consumeWork(1))
        return false;
      MaskWitnessLineages.push_back({Output, {}});
      Lineage = &MaskWitnessLineages.back();
    }
    for (const JumpTableMaskKnownOneWitness &Witness : Witnesses)
      if (!appendUniqueWitness(Lineage->Witnesses, Witness))
        return false;
    return true;
  };
  auto collectLineages = [&](const auto &Producers,
                             std::vector<JumpTableMaskKnownOneWitness> &Out) {
    for (const JumpTableValueOccurrence &Producer : Producers) {
      MaskWitnessLineage *Lineage = findWitnessLineage(Producer);
      if (!WitnessLineageComplete)
        return false;
      if (!Lineage)
        continue;
      for (const JumpTableMaskKnownOneWitness &Witness : Lineage->Witnesses)
        if (!appendUniqueWitness(Out, Witness))
          return false;
    }
    return true;
  };
  auto collectOneLineage = [&](const JumpTableValueOccurrence &Producer,
                               std::vector<JumpTableMaskKnownOneWitness> &Out) {
    MaskWitnessLineage *Lineage = findWitnessLineage(Producer);
    if (!WitnessLineageComplete)
      return false;
    if (!Lineage)
      return true;
    for (const JumpTableMaskKnownOneWitness &Witness : Lineage->Witnesses)
      if (!appendUniqueWitness(Out, Witness))
        return false;
    return true;
  };
  auto publishLineages = [&](const auto &Producers) {
    if (!KnownOneWitnesses)
      return true;
    std::vector<JumpTableMaskKnownOneWitness> Selected;
    if (!collectLineages(Producers, Selected))
      return false;
    *KnownOneWitnesses = std::move(Selected);
    return true;
  };
  for (size_t CandidateIndex = 0; CandidateIndex < Candidates.size();
       ++CandidateIndex) {
    const MaskCandidate &Candidate = Candidates[CandidateIndex];
    if (!Candidate.CompleteDomain ||
        MatchedKnownOneProducers[CandidateIndex].empty())
      continue;
    std::vector<JumpTableMaskKnownOneWitness> Witnesses;
    for (size_t ProducerIndex : MatchedKnownOneProducers[CandidateIndex]) {
      const KnownOneProducer &Producer = KnownOneProducers[ProducerIndex];
      if (!appendUniqueWitness(Witnesses, {Producer.Output, Candidate.Output,
                                           Producer.ConstantOperand,
                                           Producer.KnownOneBits}))
        return FailIncomplete();
    }
    if (!appendLineage(Candidate.Output, Witnesses))
      return FailIncomplete();
  }

  // Group authenticated mask producers by the physical bound they prove.
  // Every feasible index occurrence must resolve to a producer in the same
  // group; predecessor arms that prove different domains do not silently take
  // min/max here because that would require separate path-domain reasoning.
  struct BoundEvidence {
    std::list<JumpTableValueOccurrence> Producers;
    std::set<uint32_t> Coordinates;
    bool UsesNonContiguous = false;
  };
  std::map<uint32_t, BoundEvidence> EvidenceByBound;
  auto appendBoundEvidence =
      [&](uint32_t Bound, const JumpTableValueOccurrence *Producer,
          const std::vector<uint32_t> &Coordinates,
          bool UsesNonContiguous) -> std::optional<bool> {
    if (!consumeWork(orderedEvidenceLookupWork(EvidenceByBound.size())))
      return std::nullopt;
    auto It = EvidenceByBound.lower_bound(Bound);
    const bool NewBound = It == EvidenceByBound.end() || It->first != Bound;
    // A hinted map insertion retains one scalar key, the mapped aggregate and
    // its node.  Each list/set insertion separately owns its retained value,
    // node and future cleanup before allocation.
    if (NewBound) {
      if (!consumeWork(5))
        return std::nullopt;
      It = EvidenceByBound.emplace_hint(It, Bound, BoundEvidence{});
    }
    BoundEvidence &Evidence = It->second;
    const size_t Before = Evidence.Coordinates.size();
    if (Producer) {
      if (!consumeWork(3))
        return std::nullopt;
      Evidence.Producers.push_back(*Producer);
    }
    for (uint32_t Coordinate : Coordinates) {
      if (!consumeWorkProducts(
              {{1, 1},
               {1, orderedEvidenceLookupWork(Evidence.Coordinates.size())}}))
        return std::nullopt;
      auto CoordinateIt = Evidence.Coordinates.lower_bound(Coordinate);
      if (CoordinateIt != Evidence.Coordinates.end() &&
          *CoordinateIt == Coordinate)
        continue;
      if (!consumeWork(3))
        return std::nullopt;
      Evidence.Coordinates.emplace_hint(CoordinateIt, Coordinate);
    }
    if (!consumeWork(1))
      return std::nullopt;
    Evidence.UsesNonContiguous |= UsesNonContiguous;
    return Evidence.Coordinates.size() != Before;
  };
  for (size_t I = 0; I < Candidates.size(); ++I) {
    if (!consumeWork(1))
      return FailIncomplete();
    if (ConstantsMatch[I]) {
      if (Candidates[I].CompleteDomain) {
        if (!appendBoundEvidence(Candidates[I].Bound, &Candidates[I].Output,
                                 Candidates[I].Coordinates,
                                 Candidates[I].NonContiguous))
          return FailIncomplete();
      }
    }
  }
  // Most selectors consume one root mask directly (possibly through a
  // width-preserving copy/extension).  Prove that exact occurrence before
  // exploring translated-domain proposals.  Besides being the strongest
  // certificate, this keeps unrelated arithmetic in large case bodies from
  // exhausting the bounded proposal search.  This shortcut is valid only when
  // the mask's dynamic input does not itself depend on another mask occurrence:
  // nested masks must first pass through the domain-intersection closure below.
  // An upstream mask can only narrow the coordinates this mask proves.  When
  // the dependence search cannot finish, as for a selector computed from
  // arrays the case bodies rewrite each iteration, every coordinate stays
  // feasible; they are read only when each one names a slot of this table's own
  // anchor-bounded relocation run, so no coordinate reaches past the table.
  bool DirectIndexAnalysisIncomplete = false;
  auto directIndexBound = [&]() -> std::optional<uint32_t> {
    if (IndexOccurrences.empty())
      return std::nullopt;
    for (const auto &[Bound, Evidence] : EvidenceByBound) {
      if (!consumeWork(1)) {
        DirectIndexAnalysisIncomplete = true;
        return std::nullopt;
      }
      const auto &Producers = Evidence.Producers;
      const std::set<uint32_t> &Coordinates = Evidence.Coordinates;
      // Prepay the producer scan, retained query records, and the full
      // occurrence x producer alternatives product before Queries allocates.
      if (!consumeWorkProducts({{Producers.size(), 1},
                                {IndexOccurrences.size(), 1},
                                {IndexOccurrences.size(), Producers.size()}})) {
        DirectIndexAnalysisIncomplete = true;
        return std::nullopt;
      }
      const uint32_t MaxCoordinate = Coordinates.empty()
                                         ? std::numeric_limits<uint32_t>::max()
                                         : *Coordinates.rbegin();
      const bool AllowsSignExtension =
          !Producers.empty() &&
          std::all_of(Producers.begin(), Producers.end(),
                      [&](const JumpTableValueOccurrence &Producer) {
                        if (Producer.Value.Size == 0 ||
                            Producer.Value.Size > sizeof(uint64_t))
                          return false;
                        const unsigned Bits = Producer.Value.Size * 8;
                        const uint64_t SignBit = uint64_t{1} << (Bits - 1);
                        return MaxCoordinate < SignBit;
                      });
      std::vector<JumpTableValueQuery> Queries;
      Queries.reserve(IndexOccurrences.size());
      for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
        JumpTableValueQuery Query;
        Query.Candidate = Index.Value;
        Query.UseAddr = Index.Addr;
        Query.UseSeq = Index.Seq;
        Query.Alternatives.assign(Producers.begin(), Producers.end());
        Query.AllowZeroExtension = true;
        Query.AllowSignExtension = AllowsSignExtension;
        Query.UseDefinedAlternativesAsOccurrenceRoots = true;
        Queries.push_back(std::move(Query));
      }
      bool AnalysisComplete = false;
      const std::vector<bool> Matches = matchAtUses(Queries, &AnalysisComplete);
      if (!AnalysisComplete || Matches.size() != Queries.size()) {
        DirectIndexAnalysisIncomplete = true;
        return std::nullopt;
      }
      if (std::all_of(Matches.begin(), Matches.end(),
                      [](bool Match) { return Match; })) {
        std::vector<JumpTableValueQuery> UpstreamMaskQueries;
        for (size_t CandidateIndex = 0; CandidateIndex < Candidates.size();
             ++CandidateIndex) {
          if (!consumeWork(1)) {
            DirectIndexAnalysisIncomplete = true;
            return std::nullopt;
          }
          const MaskCandidate &Candidate = Candidates[CandidateIndex];
          if (!ConstantsMatch[CandidateIndex] || !Candidate.CompleteDomain ||
              Candidate.Bound != Bound)
            continue;
          // This query owns a copy of every relevant root.  Charge it before
          // constructing the alternatives vector, not after the batch exists.
          if (!consumeWorkProducts({{1, 1}, {RelevantMaskRoots.size(), 1}})) {
            DirectIndexAnalysisIncomplete = true;
            return std::nullopt;
          }
          JumpTableValueQuery Query;
          Query.Candidate = Candidate.DynamicInput;
          Query.UseAddr = Candidate.Output.Addr;
          Query.UseSeq = Candidate.Output.Seq;
          Query.Alternatives = RelevantMaskRoots;
          Query.AllowZeroExtension = true;
          Query.Relation = JumpTableValueRelation::MayDepend;
          Query.UseDefinedAlternativesAsOccurrenceRoots = true;
          UpstreamMaskQueries.push_back(std::move(Query));
        }
        bool UpstreamMaskAnalysisComplete = false;
        const std::vector<bool> DependsOnUpstreamMask =
            matchAtUses(UpstreamMaskQueries, &UpstreamMaskAnalysisComplete);
        if (std::any_of(DependsOnUpstreamMask.begin(),
                        DependsOnUpstreamMask.end(),
                        [](bool Depends) { return Depends; }))
          continue;
        if ((!UpstreamMaskAnalysisComplete ||
             DependsOnUpstreamMask.size() != UpstreamMaskQueries.size()) &&
            MaxCoordinate >= Info.ExactBoundedRelativeRelocationSlots) {
          DirectIndexAnalysisIncomplete = true;
          return std::nullopt;
        }
        if (FeasibleCoordinates && !consumeWork(Coordinates.size())) {
          DirectIndexAnalysisIncomplete = true;
          return std::nullopt;
        }
        if (UsedNonContiguous)
          *UsedNonContiguous = Evidence.UsesNonContiguous;
        if (FeasibleCoordinates)
          FeasibleCoordinates->assign(Coordinates.begin(), Coordinates.end());
        if (!publishLineages(Producers)) {
          DirectIndexAnalysisIncomplete = true;
          return std::nullopt;
        }
        return Bound;
      }
    }
    return std::nullopt;
  };
  if (const std::optional<uint32_t> DirectBound = directIndexBound())
    return *DirectBound;
  if (DirectIndexAnalysisIncomplete) {
    return FailIncomplete();
  }

  // A cyclic computed-goto merges an entry constant with several case-local
  // masks of the same dense domain.  Once provisional successors expose all
  // case bodies, multiplying every unrelated lexical AND by every known bound
  // can exhaust the evidence budget before the existing dense-domain replay.
  // Inside the candidate-local fixed point, probe the capacity-shaped dense
  // group before the general cross-product closure.  Every selector occurrence
  // must still be one exact producer or concrete coordinate and final replay
  // must observe multiple reaching producers.  The target override guarantees
  // that every producer considered here was made reachable by an earlier
  // authorized coordinate; provisional edges therefore cannot prove
  // themselves.  A reaching capacity-shaped producer whose dynamic input
  // depends on another mask stays in the ordinary intersection/translation
  // closure below instead of widening that stronger domain to the outer mask.
  if (AllowRawDenseShortcut && CandidateTargetsOverride &&
      ReachableInstructions) {
    struct RawDenseMaskBatch {
      uint32_t Bound = 0;
      size_t ExactBegin = 0;
      size_t ExactEnd = 0;
      bool AllowsSignExtension = false;
      std::vector<uint32_t> Coordinates;
      std::vector<JumpTableValueOccurrence> Producers;
    };
    std::vector<RawDenseMaskBatch> RawDenseBatches;
    std::vector<JumpTableValueQuery> RawDenseExactQueries;
    for (const auto &[Bound, Evidence] : EvidenceByBound) {
      if (!consumeWork(1))
        return FailIncomplete();
      const auto &Producers = Evidence.Producers;
      // Capacity only schedules the one dense proposal whose successful domain
      // proof could close this table; it is never accepted as domain evidence.
      if (Info.PhysicalCapacity == 0 || Bound != Info.PhysicalCapacity)
        continue;
      const std::set<uint32_t> &CoordinateSet = Evidence.Coordinates;
      // Scan and retain both dense-domain components, plus the batch record,
      // before the density/width checks or batch vectors allocate.
      if (!consumeWorkProducts(
              {{CoordinateSet.size(), 2}, {Producers.size(), 2}, {1, 1}}))
        return FailIncomplete();
      bool IsDenseZeroBased = !Evidence.UsesNonContiguous && Bound != 0 &&
                              CoordinateSet.size() == Bound;
      uint32_t Expected = 0;
      for (uint32_t Coordinate : CoordinateSet)
        IsDenseZeroBased &= Coordinate == Expected++;
      if (!IsDenseZeroBased || Producers.empty())
        continue;

      const size_t Max = std::numeric_limits<size_t>::max();
      if (CoordinateSet.size() > (Max - Producers.size()) / 2)
        return FailIncomplete();
      const size_t AlternativeCount =
          Producers.size() + CoordinateSet.size() * 2;
      if (AlternativeCount > (Max - 3) / 2)
        return FailIncomplete();
      const size_t WorkPerQuery = size_t{3} + AlternativeCount * 2;
      if (IndexOccurrences.size() > Max / WorkPerQuery)
        return FailIncomplete();
      const size_t BatchWork = IndexOccurrences.size() * WorkPerQuery;
      // Prepay the retained query/alternative batch before any vectors grow.
      if (!consumeWork(BatchWork))
        return FailIncomplete();

      const uint32_t MaxCoordinate = *CoordinateSet.rbegin();
      const bool AllowsSignExtension =
          std::all_of(Producers.begin(), Producers.end(),
                      [&](const JumpTableValueOccurrence &Producer) {
                        if (Producer.Value.Size == 0 ||
                            Producer.Value.Size > sizeof(uint64_t))
                          return false;
                        const unsigned Bits = Producer.Value.Size * 8;
                        return MaxCoordinate < (uint64_t{1} << (Bits - 1));
                      });
      RawDenseMaskBatch Batch;
      Batch.Bound = Bound;
      Batch.AllowsSignExtension = AllowsSignExtension;
      Batch.Coordinates.assign(CoordinateSet.begin(), CoordinateSet.end());
      Batch.Producers.assign(Producers.begin(), Producers.end());
      Batch.ExactBegin = RawDenseExactQueries.size();
      for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
        JumpTableValueQuery Exact;
        Exact.Candidate = Index.Value;
        Exact.UseAddr = Index.Addr;
        Exact.UseSeq = Index.Seq;
        Exact.Alternatives.assign(Producers.begin(), Producers.end());
        for (uint32_t Coordinate : Batch.Coordinates) {
          Exact.Alternatives.push_back(
              {NdVar::cst(Coordinate, Index.Value.Size), InvalidVA, -1, false});
          Exact.Alternatives.push_back(
              {NdVar::scalar(Coordinate, Index.Value.Size), InvalidVA, -1,
               false});
        }
        Exact.AllowZeroExtension = true;
        Exact.AllowSignExtension = AllowsSignExtension;
        RawDenseExactQueries.push_back(std::move(Exact));
      }
      Batch.ExactEnd = RawDenseExactQueries.size();
      RawDenseBatches.push_back(std::move(Batch));
    }

    if (!RawDenseExactQueries.empty()) {
      bool ExactAnalysisComplete = false;
      const std::vector<bool> ExactMatches =
          matchAtUses(RawDenseExactQueries, &ExactAnalysisComplete);
      if (!ExactAnalysisComplete ||
          ExactMatches.size() != RawDenseExactQueries.size()) {
        return FailIncomplete();
      }

      for (const RawDenseMaskBatch &Batch : RawDenseBatches) {
        if (!std::all_of(ExactMatches.begin() + Batch.ExactBegin,
                         ExactMatches.begin() + Batch.ExactEnd,
                         [](bool Match) { return Match; }))
          continue;

        if (IndexOccurrences.size() >
            std::numeric_limits<size_t>::max() / Batch.Producers.size())
          return FailIncomplete();
        const size_t ReachQueryCount =
            IndexOccurrences.size() * Batch.Producers.size();
        if (ReachQueryCount > std::numeric_limits<size_t>::max() / 5 ||
            !consumeWork(ReachQueryCount * 5))
          return FailIncomplete();
        std::vector<JumpTableValueQuery> ReachQueries;
        ReachQueries.reserve(ReachQueryCount);
        for (const JumpTableValueOccurrence &Index : IndexOccurrences)
          for (const JumpTableValueOccurrence &Producer : Batch.Producers) {
            JumpTableValueQuery Reach;
            Reach.Candidate = Index.Value;
            Reach.UseAddr = Index.Addr;
            Reach.UseSeq = Index.Seq;
            Reach.Alternatives = {Producer};
            Reach.AllowZeroExtension = true;
            Reach.AllowSignExtension = Batch.AllowsSignExtension;
            Reach.Relation = JumpTableValueRelation::MayDepend;
            ReachQueries.push_back(std::move(Reach));
          }
        bool ReachAnalysisComplete = false;
        const std::vector<bool> ReachMatches =
            matchAtUses(ReachQueries, &ReachAnalysisComplete);
        if (!ReachAnalysisComplete ||
            ReachMatches.size() != ReachQueries.size())
          return FailIncomplete();
        // ReachQueryCount prepays the query/result batch; the per-producer
        // reachability accumulator is a separate retained container.
        if (!consumeWork(Batch.Producers.size()))
          return FailIncomplete();
        std::vector<bool> ProducerReaches(Batch.Producers.size(), false);
        size_t ReachResult = 0;
        for (size_t Index = 0; Index < IndexOccurrences.size(); ++Index)
          for (size_t Producer = 0; Producer < Batch.Producers.size();
               ++Producer, ++ReachResult)
            ProducerReaches[Producer] =
                ProducerReaches[Producer] || ReachMatches[ReachResult];
        const bool SawProducer =
            std::any_of(ProducerReaches.begin(), ProducerReaches.end(),
                        [](bool Reaches) { return Reaches; });
        // Exact-domain replay alone could match only the literal seed.  At
        // least one authenticated producer must actually reach the selector
        // in this candidate-local graph before it may widen the fixed point.
        // One producer is sufficient: the already-authorized coordinate that
        // exposed it is the non-circular predecessor (the common
        // literal-zero + one masked loop-back lowering).
        if (!SawProducer)
          continue;
        const size_t ReachingProducerCount =
            std::count(ProducerReaches.begin(), ProducerReaches.end(), true);

        if (!consumeWorkProducts({{Batch.Producers.size(), 1},
                                  {ReachingProducerCount, Candidates.size()}}))
          return FailIncomplete();
        std::vector<size_t> UpstreamCandidateIndices;
        for (size_t ProducerIndex = 0; ProducerIndex < Batch.Producers.size();
             ++ProducerIndex) {
          if (!ProducerReaches[ProducerIndex])
            continue;
          const JumpTableValueOccurrence &Producer =
              Batch.Producers[ProducerIndex];
          bool FoundCandidate = false;
          for (size_t CandidateIndex = 0; CandidateIndex < Candidates.size();
               ++CandidateIndex) {
            const MaskCandidate &Candidate = Candidates[CandidateIndex];
            if (!ConstantsMatch[CandidateIndex] || !Candidate.CompleteDomain ||
                Candidate.Bound != Batch.Bound ||
                Candidate.Output.Value.Space != Producer.Value.Space ||
                Candidate.Output.Value.Offset != Producer.Value.Offset ||
                Candidate.Output.Value.Size != Producer.Value.Size ||
                Candidate.Output.Addr != Producer.Addr ||
                Candidate.Output.Seq != Producer.Seq)
              continue;
            if (!consumeWork(1))
              return FailIncomplete();
            UpstreamCandidateIndices.push_back(CandidateIndex);
            FoundCandidate = true;
          }
          if (!FoundCandidate)
            return FailIncomplete();
        }
        const size_t UpstreamQueryCount = UpstreamCandidateIndices.size();
        if (!consumeWorkProducts(
                {{UpstreamQueryCount, 1},
                 {UpstreamQueryCount, RelevantMaskRoots.size()}}))
          return FailIncomplete();
        std::vector<JumpTableValueQuery> UpstreamQueries;
        UpstreamQueries.reserve(UpstreamQueryCount);
        for (size_t CandidateIndex : UpstreamCandidateIndices) {
          const MaskCandidate &Candidate = Candidates[CandidateIndex];
          JumpTableValueQuery Upstream;
          Upstream.Candidate = Candidate.DynamicInput;
          Upstream.UseAddr = Candidate.Output.Addr;
          Upstream.UseSeq = Candidate.Output.Seq;
          Upstream.Alternatives = RelevantMaskRoots;
          Upstream.AllowZeroExtension = true;
          Upstream.Relation = JumpTableValueRelation::MayDepend;
          Upstream.UseDefinedAlternativesAsOccurrenceRoots = true;
          UpstreamQueries.push_back(std::move(Upstream));
        }
        if (!UpstreamQueries.empty()) {
          bool UpstreamAnalysisComplete = false;
          const std::vector<bool> DependsOnUpstreamMask =
              matchAtUses(UpstreamQueries, &UpstreamAnalysisComplete);
          if (!UpstreamAnalysisComplete ||
              DependsOnUpstreamMask.size() != UpstreamQueries.size())
            return FailIncomplete();
          if (std::any_of(DependsOnUpstreamMask.begin(),
                          DependsOnUpstreamMask.end(),
                          [](bool Depends) { return Depends; })) {
            bool PreciseIncomplete = false;
            bool PreciseSemanticAmbiguous = false;
            bool PreciseNonContiguous = false;
            std::vector<uint32_t> PreciseCoordinates;
            std::vector<JumpTableMaskKnownOneWitness> PreciseKnownOneWitnesses;
            const uint32_t PreciseBound = inferBoundsFromMask(
                Rec, Info, AllowNonContiguous, &PreciseIncomplete,
                &PreciseNonContiguous, &PreciseCoordinates,
                &PreciseKnownOneWitnesses, RequireProducerReachability,
                CandidateTargetsOverride, ReachableInstructions,
                /*AllowFixedPointBootstrap=*/false,
                /*AllowRawDenseShortcut=*/false, EvidenceBudget,
                &PreciseSemanticAmbiguous,
                /*ExactConsumerGroup=*/nullptr, CertifiedEdgeOverrides,
                CertifiedSiblingRuntimeStorage,
                /*ExactFiniteRelativeSingletonTarget=*/nullptr,
                /*ExactFiniteRelativeClosureUnknown=*/nullptr,
                RetainProvisionalRelativeEdges);
            if (PreciseSemanticAmbiguous) {
              if (SemanticIndexDomainAmbiguous)
                *SemanticIndexDomainAmbiguous = true;
              return 0;
            }
            if (PreciseIncomplete)
              return FailIncomplete();
            // A raw capacity-shaped mask is only a scheduling shortcut.  Once
            // its dynamic input is known to depend on another mask occurrence,
            // the precise intersection/translation closure is the sole domain
            // authority.  Failure to prove that stronger domain must reject
            // this raw batch rather than widen it back to Batch.Bound.
            if (PreciseBound == 0 || PreciseCoordinates.empty())
              continue;
            if (UsedNonContiguous)
              *UsedNonContiguous = PreciseNonContiguous;
            if (FeasibleCoordinates)
              *FeasibleCoordinates = std::move(PreciseCoordinates);
            if (KnownOneWitnesses)
              *KnownOneWitnesses = std::move(PreciseKnownOneWitnesses);
            return PreciseBound;
          }
        }

        if (FeasibleCoordinates && !consumeWork(Batch.Coordinates.size()))
          return FailIncomplete();
        if (UsedNonContiguous)
          *UsedNonContiguous = false;
        if (FeasibleCoordinates)
          *FeasibleCoordinates = Batch.Coordinates;
        if (!publishLineages(Batch.Producers))
          return FailIncomplete();
        return Batch.Bound;
      }
    }
  }

  // Preserve the established `(x & M) +/- C` lowering, but make both edges of
  // the transform occurrence-local.  The lexical trace merely proposes C;
  // one batch proves the constant at the arithmetic use and proves the other
  // operand comes from an authenticated mask producer.  Constants follow the
  // emitter's Coerce contract: their source-width bit pattern is zero-extended
  // or truncated to the arithmetic output width before two's-complement
  // interpretation (so i8(0xf0) in a 32-bit ADD is +240, not -16).
  struct OffsetCandidate {
    JumpTableValueOccurrence Output;
    uint32_t Bound = 0;
    std::vector<uint32_t> Coordinates;
    bool UsesNonContiguous = false;
    JumpTableValueQuery ConstantProof;
    JumpTableValueQuery InputProof;
    std::vector<JumpTableMaskKnownOneWitness> KnownOneWitnesses;
  };
  auto coercedSignedConstant =
      [&](uint64_t Raw, uint16_t SourceSize,
          uint16_t OutputSize) -> std::optional<int64_t> {
    const std::optional<uint64_t> SourceMask = integerWidthMask(SourceSize);
    const std::optional<uint64_t> OutputMask = integerWidthMask(OutputSize);
    if (!SourceMask || !OutputMask)
      return std::nullopt;
    uint64_t Bits = (Raw & *SourceMask) & *OutputMask;
    if (OutputSize < sizeof(uint64_t)) {
      const uint64_t Sign = uint64_t{1} << (OutputSize * 8 - 1);
      if (Bits & Sign)
        Bits |= ~*OutputMask;
    }
    return static_cast<int64_t>(Bits);
  };

  // Compute the transitive closure of safe constant translations.  This is a
  // finite occurrence graph: every successful step adds one exact LowOp output
  // to one bound group, and the shared work budget caps hostile cross-products.
  // Anything derived from an authenticated mask but not admitted by this
  // closure is handled by the may-depend check below, so an unknown operand,
  // arithmetic overflow, or a second/third transform can never disappear into
  // the relocation-run fallback as if no mask had existed.
  size_t SafeProducerCount = 0;
  if (!consumeWork(EvidenceByBound.size()))
    return FailIncomplete();
  for (const auto &[Bound, Evidence] : EvidenceByBound) {
    (void)Bound;
    if (Evidence.Producers.size() >
        std::numeric_limits<size_t>::max() - SafeProducerCount)
      return FailIncomplete();
    SafeProducerCount += Evidence.Producers.size();
  }
  constexpr size_t SafeOutputKeyWork = 6;
  const size_t InitialSafeOutputLookup =
      orderedEvidenceLookupWork(SafeProducerCount);
  // Prepay the producer source walk and the worst-case ordered lookup, six
  // retained key fields, set node, and future cleanup for every unique output
  // before constructing the closure's persistent identity set.
  if (!consumeWorkProducts(
          {{SafeProducerCount, 1},
           {SafeProducerCount, SafeOutputKeyWork * InitialSafeOutputLookup +
                                   SafeOutputKeyWork * 2 + 2}}))
    return FailIncomplete();
  if (!consumeWork(EvidenceByBound.size()))
    return FailIncomplete();
  std::set<std::tuple<uint32_t, uint8_t, uint64_t, uint16_t, va_t, int>>
      KnownSafeOutputs;
  for (const auto &[Bound, Evidence] : EvidenceByBound)
    for (const JumpTableValueOccurrence &Producer : Evidence.Producers)
      KnownSafeOutputs.emplace(Bound,
                               static_cast<uint8_t>(Producer.Value.Space),
                               Producer.Value.Offset, Producer.Value.Size,
                               Producer.Addr, Producer.Seq);

  for (;;) {
    bool Added = false;

    // AND intersects bit domains.  An outer mask that consumes an already
    // authenticated inner-mask result is bounded by the tighter of the two.
    // Prove the dynamic input at this exact AND occurrence before carrying the
    // intersection to its output.  Otherwise `x & 1; x & 7` would match the
    // outer producer and publish eight slots instead of the complete two-slot
    // domain.
    struct AndIntersectionCandidate {
      JumpTableValueOccurrence Output;
      uint32_t Bound = 0;
      std::vector<uint32_t> Coordinates;
      bool UsesNonContiguous = false;
      JumpTableValueQuery InputProof;
      std::vector<JumpTableMaskKnownOneWitness> KnownOneWitnesses;
    };
    std::vector<AndIntersectionCandidate> AndCandidates;
    for (size_t CandidateIndex = 0; CandidateIndex < Candidates.size();
         ++CandidateIndex) {
      const MaskCandidate &Candidate = Candidates[CandidateIndex];
      if (!ConstantsMatch[CandidateIndex] || !Candidate.CompleteDomain)
        continue;
      for (const auto &[InputBound, InputEvidence] : EvidenceByBound) {
        if (!consumeWork(1))
          return FailIncomplete();
        const auto &Producers = InputEvidence.Producers;
        const std::set<uint32_t> &InputCoordinates = InputEvidence.Coordinates;
        // The transformed coordinate walk can retain at most one element per
        // input coordinate.  AND is not monotone, so sorting that vector adds
        // ceil(log2 N) comparison levels plus the final unique scan.  Pay the
        // full bounded sort/walk/retention cost and producer copy first.
        const size_t SortLevels =
            InputCoordinates.size() > 1
                ? llvm::Log2_64_Ceil(
                      static_cast<uint64_t>(InputCoordinates.size()))
                : 0;
        if (!consumeWorkProducts({{InputCoordinates.size(), SortLevels + 3},
                                  {Producers.size(), 1},
                                  {1, 1}}))
          return FailIncomplete();
        std::vector<uint32_t> OutputCoordinates;
        OutputCoordinates.reserve(InputCoordinates.size());
        for (uint32_t Value : InputCoordinates)
          OutputCoordinates.push_back(Value & Candidate.Mask);
        std::sort(OutputCoordinates.begin(), OutputCoordinates.end());
        OutputCoordinates.erase(
            std::unique(OutputCoordinates.begin(), OutputCoordinates.end()),
            OutputCoordinates.end());
        if (OutputCoordinates.empty())
          continue;
        const uint32_t OutputBound = OutputCoordinates.back() + 1;
        if (!consumeWorkProducts(
                {{SafeOutputKeyWork,
                  orderedEvidenceLookupWork(KnownSafeOutputs.size())}}))
          return FailIncomplete();
        if (KnownSafeOutputs.count(
                {OutputBound,
                 static_cast<uint8_t>(Candidate.Output.Value.Space),
                 Candidate.Output.Value.Offset, Candidate.Output.Value.Size,
                 Candidate.Output.Addr, Candidate.Output.Seq}))
          continue;
        JumpTableValueQuery InputProof;
        InputProof.Candidate = Candidate.DynamicInput;
        InputProof.UseAddr = Candidate.Output.Addr;
        InputProof.UseSeq = Candidate.Output.Seq;
        InputProof.Alternatives.assign(Producers.begin(), Producers.end());
        InputProof.AllowZeroExtension = true;
        const bool UsesNonContiguous =
            Candidate.NonContiguous ||
            OutputCoordinates.size() != OutputBound ||
            InputEvidence.UsesNonContiguous;
        std::vector<JumpTableMaskKnownOneWitness> KnownOneLineage;
        if (!collectLineages(Producers, KnownOneLineage) ||
            !collectOneLineage(Candidate.Output, KnownOneLineage))
          return FailIncomplete();
        AndCandidates.push_back({Candidate.Output, OutputBound,
                                 std::move(OutputCoordinates),
                                 UsesNonContiguous, std::move(InputProof),
                                 std::move(KnownOneLineage)});
      }
    }
    if (!AndCandidates.empty()) {
      std::vector<JumpTableValueQuery> AndQueries;
      if (!consumeWork(AndCandidates.size()))
        return FailIncomplete();
      AndQueries.reserve(AndCandidates.size());
      for (AndIntersectionCandidate &Candidate : AndCandidates)
        AndQueries.push_back(std::move(Candidate.InputProof));
      bool AndAnalysisComplete = false;
      const std::vector<bool> AndMatches =
          matchAtUses(AndQueries, &AndAnalysisComplete);
      if (!AndAnalysisComplete || AndMatches.size() != AndQueries.size())
        return FailIncomplete();
      for (size_t I = 0; I < AndCandidates.size(); ++I) {
        if (!AndMatches[I])
          continue;
        const AndIntersectionCandidate &Candidate = AndCandidates[I];
        if (!consumeWorkProducts(
                {{SafeOutputKeyWork,
                  orderedEvidenceLookupWork(KnownSafeOutputs.size())},
                 {SafeOutputKeyWork, 2},
                 {1, 2}}))
          return FailIncomplete();
        const bool NewOutput =
            KnownSafeOutputs
                .emplace(Candidate.Bound,
                         static_cast<uint8_t>(Candidate.Output.Value.Space),
                         Candidate.Output.Value.Offset,
                         Candidate.Output.Value.Size, Candidate.Output.Addr,
                         Candidate.Output.Seq)
                .second;
        const std::optional<bool> DomainChanged = appendBoundEvidence(
            Candidate.Bound, NewOutput ? &Candidate.Output : nullptr,
            Candidate.Coordinates, Candidate.UsesNonContiguous);
        if (!DomainChanged)
          return FailIncomplete();
        if (NewOutput) {
          if (!appendLineage(Candidate.Output, Candidate.KnownOneWitnesses))
            return FailIncomplete();
        }
        Added |= NewOutput || *DomainChanged;
      }
    }

    std::vector<OffsetCandidate> OffsetCandidates;
    for (int I = 0; I < static_cast<int>(Ops.size()); ++I) {
      if (!consumeWork(1))
        return FailIncomplete();
      const LowOp &Op = Ops[I];
      if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
          Op.NumInputs < 2 || Op.Output.Size == 0)
        continue;
      if (!consumeWork(orderedEvidenceLookupWork(Insns.size())))
        return FailIncomplete();
      const auto InsnIt = Insns.find(Op.Addr);
      if (InsnIt == Insns.end() || InsnIt->second.IsInstructionGuard)
        continue;
      if (!consumeWork(InsnIt->second.Ops.size()))
        return FailIncomplete();
      if (conditionalMergeOutput(Op, InsnIt->second))
        continue;

      int ConstantSide = -1;
      ConstantLookupResult Proposed;
      if (Op.Opcode == NdOp::INT_ADD) {
        Proposed = constValueOf(I - 1, Op.Inputs[1], 0);
        if (Proposed.Kind == ConstantLookupKind::Exhausted)
          return FailIncomplete();
        if (Proposed.Kind == ConstantLookupKind::Value) {
          ConstantSide = 1;
        } else {
          Proposed = constValueOf(I - 1, Op.Inputs[0], 0);
          if (Proposed.Kind == ConstantLookupKind::Exhausted)
            return FailIncomplete();
          if (Proposed.Kind == ConstantLookupKind::Value)
            ConstantSide = 0;
        }
      } else {
        // Only `dynamic - constant` preserves one contiguous translated
        // domain.  A constant-minus-dynamic expression remains visible to the
        // may-depend proof and therefore fails closed below.
        Proposed = constValueOf(I - 1, Op.Inputs[1], 0);
        if (Proposed.Kind == ConstantLookupKind::Exhausted)
          return FailIncomplete();
        if (Proposed.Kind == ConstantLookupKind::Value)
          ConstantSide = 1;
      }
      if (ConstantSide < 0)
        continue;
      const int DynamicSide = 1 - ConstantSide;
      const NdVar &ConstantOperand = Op.Inputs[ConstantSide];
      const std::optional<uint64_t> ConstantMask =
          integerWidthMask(ConstantOperand.Size);
      if (!ConstantMask)
        continue;
      std::optional<int64_t> Delta =
          coercedSignedConstant(static_cast<uint64_t>(Proposed.Value),
                                ConstantOperand.Size, Op.Output.Size);
      if (!Delta)
        continue;
      if (Op.Opcode == NdOp::INT_SUB) {
        if (*Delta == std::numeric_limits<int64_t>::min())
          continue;
        *Delta = -*Delta;
      }

      for (const auto &[InputBound, InputEvidence] : EvidenceByBound) {
        if (!consumeWork(1))
          return FailIncomplete();
        const auto &Producers = InputEvidence.Producers;
        const std::optional<uint64_t> OutputMask =
            integerWidthMask(Op.Output.Size);
        if (!OutputMask)
          continue;
        const std::set<uint32_t> &InputCoordinates = InputEvidence.Coordinates;
        // Prepay the coordinate walk and its worst-case retained output, the
        // copied producer alternatives, the scalar proof alternative, and the
        // retained candidate before allocating any of them.
        if (!consumeWorkProducts(
                {{InputCoordinates.size(), 2}, {Producers.size(), 1}, {1, 2}}))
          return FailIncomplete();
        std::vector<uint32_t> OutputCoordinates;
        OutputCoordinates.reserve(InputCoordinates.size());
        bool DomainComplete = true;
        for (uint32_t Value : InputCoordinates) {
          uint64_t Result = 0;
          if (*Delta < 0) {
            const uint64_t Magnitude = static_cast<uint64_t>(-(*Delta + 1)) + 1;
            if (Value < Magnitude) {
              DomainComplete = false;
              break;
            }
            Result = Value - Magnitude;
          } else {
            const uint64_t Magnitude = static_cast<uint64_t>(*Delta);
            if (Magnitude > *OutputMask - Value) {
              DomainComplete = false;
              break;
            }
            Result = Value + Magnitude;
          }
          if (Result >= limits::kMaxJumpTableEntries) {
            DomainComplete = false;
            break;
          }
          OutputCoordinates.push_back(static_cast<uint32_t>(Result));
        }
        if (!DomainComplete ||
            OutputCoordinates.size() < limits::kMinJumpTableEntries)
          continue;
        // InputCoordinates is an ordered unique set and adding one fixed,
        // non-negative delta is strictly monotone after the overflow checks.
        const uint32_t OutputBound = OutputCoordinates.back() + 1;
        if (!consumeWorkProducts(
                {{SafeOutputKeyWork,
                  orderedEvidenceLookupWork(KnownSafeOutputs.size())}}))
          return FailIncomplete();
        if (KnownSafeOutputs.count(
                {OutputBound, static_cast<uint8_t>(Op.Output.Space),
                 Op.Output.Offset, Op.Output.Size, Op.Addr, Op.Seq}))
          continue;

        JumpTableValueQuery ConstantProof;
        ConstantProof.Candidate = ConstantOperand;
        ConstantProof.UseAddr = Op.Addr;
        ConstantProof.UseSeq = Op.Seq;
        ConstantProof.Alternatives.push_back(
            {NdVar::scalar(static_cast<uint64_t>(Proposed.Value) &
                               *ConstantMask,
                           ConstantOperand.Size),
             InvalidVA, -1, false});
        JumpTableValueQuery InputProof;
        InputProof.Candidate = Op.Inputs[DynamicSide];
        InputProof.UseAddr = Op.Addr;
        InputProof.UseSeq = Op.Seq;
        InputProof.Alternatives.assign(Producers.begin(), Producers.end());
        InputProof.AllowZeroExtension = true;
        std::vector<JumpTableMaskKnownOneWitness> KnownOneLineage;
        if (!collectLineages(Producers, KnownOneLineage))
          return FailIncomplete();
        OffsetCandidates.push_back(
            {{Op.Output, Op.Addr, Op.Seq, /*DefinedAtPoint=*/true},
             OutputBound,
             std::move(OutputCoordinates),
             InputEvidence.UsesNonContiguous,
             std::move(ConstantProof),
             std::move(InputProof),
             std::move(KnownOneLineage)});
      }
    }

    if (!OffsetCandidates.empty()) {
      std::vector<JumpTableValueQuery> OffsetQueries;
      if (!consumeWorkProducts({{OffsetCandidates.size(), 2}}))
        return FailIncomplete();
      if (OffsetCandidates.size() > std::numeric_limits<size_t>::max() / 2)
        return FailIncomplete();
      OffsetQueries.reserve(OffsetCandidates.size() * 2);
      for (OffsetCandidate &Candidate : OffsetCandidates) {
        OffsetQueries.push_back(std::move(Candidate.ConstantProof));
        OffsetQueries.push_back(std::move(Candidate.InputProof));
      }
      bool OffsetAnalysisComplete = false;
      const std::vector<bool> OffsetMatches =
          matchAtUses(OffsetQueries, &OffsetAnalysisComplete);
      if (!OffsetAnalysisComplete ||
          OffsetMatches.size() != OffsetQueries.size())
        return FailIncomplete();
      for (size_t I = 0; I < OffsetCandidates.size(); ++I)
        if (OffsetMatches[I * 2] && OffsetMatches[I * 2 + 1]) {
          const OffsetCandidate &Candidate = OffsetCandidates[I];
          if (!consumeWorkProducts(
                  {{SafeOutputKeyWork,
                    orderedEvidenceLookupWork(KnownSafeOutputs.size())},
                   {SafeOutputKeyWork, 2},
                   {1, 2}}))
            return FailIncomplete();
          const bool NewOutput =
              KnownSafeOutputs
                  .emplace(Candidate.Bound,
                           static_cast<uint8_t>(Candidate.Output.Value.Space),
                           Candidate.Output.Value.Offset,
                           Candidate.Output.Value.Size, Candidate.Output.Addr,
                           Candidate.Output.Seq)
                  .second;
          const std::optional<bool> DomainChanged = appendBoundEvidence(
              Candidate.Bound, NewOutput ? &Candidate.Output : nullptr,
              Candidate.Coordinates, Candidate.UsesNonContiguous);
          if (!DomainChanged)
            return FailIncomplete();
          if (NewOutput) {
            if (!appendLineage(Candidate.Output, Candidate.KnownOneWitnesses))
              return FailIncomplete();
          }
          Added |= NewOutput || *DomainChanged;
        }
    }

    // `(masked >> S)` is the table index when S is a constant logical shift
    // and the image of the proved coordinates is exactly 0..N-1.  The mask
    // coordinates stay on the pre-shift value; recording S as NormShift would
    // label the switch with the source bits.  An arithmetic shift is a
    // different operation.  A shift that leaves a hole is not this dense
    // domain and remains an unmodelled dependency below.  A shift of a value
    // that no mask, extract, or earlier shift has narrowed is the same index
    // when the remaining bits are themselves exactly 0..2^(width-S)-1 inside
    // the table limits.  That certificate does not bound the source register.
    struct ShiftCandidate {
      JumpTableValueOccurrence Output;
      uint32_t Bound = 0;
      std::vector<uint32_t> Coordinates;
      JumpTableValueQuery ConstantProof;
      JumpTableValueQuery InputProof;
      // The output's image is the full unshifted width.  No mask producer is
      // required, and a proved narrower producer must not reach this flag.
      bool FullWidth = false;
    };
    std::vector<ShiftCandidate> ShiftCandidates;
    for (int I = 0; I < static_cast<int>(Ops.size()); ++I) {
      if (!consumeWork(1))
        return FailIncomplete();
      const LowOp &Op = Ops[I];
      if (Op.Opcode != NdOp::INT_RIGHT || Op.NumInputs < 2 ||
          Op.Output.Size == 0 || Op.Inputs[0].isConst())
        continue;
      if (!consumeWork(orderedEvidenceLookupWork(Insns.size())))
        return FailIncomplete();
      const auto InsnIt = Insns.find(Op.Addr);
      if (InsnIt == Insns.end() || InsnIt->second.IsInstructionGuard)
        continue;
      if (!consumeWork(InsnIt->second.Ops.size()))
        return FailIncomplete();
      if (conditionalMergeOutput(Op, InsnIt->second))
        continue;
      const ConstantLookupResult Proposed =
          constValueOf(I - 1, Op.Inputs[1], 0);
      if (Proposed.Kind == ConstantLookupKind::Exhausted)
        return FailIncomplete();
      if (Proposed.Kind != ConstantLookupKind::Value)
        continue;
      const std::optional<uint64_t> ConstantMask =
          integerWidthMask(Op.Inputs[1].Size);
      const std::optional<uint64_t> OutputMask =
          integerWidthMask(Op.Output.Size);
      if (!ConstantMask || !OutputMask || Op.Output.Size == 0 ||
          Op.Output.Size > sizeof(uint64_t))
        continue;
      const uint64_t Shift =
          static_cast<uint64_t>(Proposed.Value) & *ConstantMask;
      const unsigned OutputBits = unsigned(Op.Output.Size) * 8u;
      if (Shift == 0 || Shift >= OutputBits || Shift >= 64)
        continue;

      for (const auto &[InputBound, InputEvidence] : EvidenceByBound) {
        (void)InputBound;
        if (!consumeWork(1))
          return FailIncomplete();
        const auto &Producers = InputEvidence.Producers;
        const std::set<uint32_t> &InputCoordinates = InputEvidence.Coordinates;
        if (!consumeWorkProducts(
                {{InputCoordinates.size(), 2}, {Producers.size(), 1}, {1, 3}}))
          return FailIncomplete();
        std::vector<uint32_t> OutputCoordinates;
        OutputCoordinates.reserve(InputCoordinates.size());
        bool DomainComplete = true;
        for (uint32_t Value : InputCoordinates) {
          const uint64_t Shifted = uint64_t(Value) >> Shift;
          if (Shifted > std::numeric_limits<uint32_t>::max()) {
            DomainComplete = false;
            break;
          }
          const auto Result = static_cast<uint32_t>(Shifted);
          if (!OutputCoordinates.empty() && OutputCoordinates.back() == Result)
            continue;
          OutputCoordinates.push_back(Result);
        }
        bool Dense = DomainComplete &&
                     OutputCoordinates.size() >= limits::kMinJumpTableEntries &&
                     OutputCoordinates.size() <= limits::kMaxJumpTableEntries;
        for (size_t N = 0; Dense && N < OutputCoordinates.size(); ++N)
          Dense = OutputCoordinates[N] == static_cast<uint32_t>(N);
        if (!Dense)
          continue;
        const uint32_t OutputBound =
            static_cast<uint32_t>(OutputCoordinates.size());
        if (!consumeWorkProducts(
                {{SafeOutputKeyWork,
                  orderedEvidenceLookupWork(KnownSafeOutputs.size())}}))
          return FailIncomplete();
        if (KnownSafeOutputs.count(
                {OutputBound, static_cast<uint8_t>(Op.Output.Space),
                 Op.Output.Offset, Op.Output.Size, Op.Addr, Op.Seq}))
          continue;

        JumpTableValueQuery ConstantProof;
        ConstantProof.Candidate = Op.Inputs[1];
        ConstantProof.UseAddr = Op.Addr;
        ConstantProof.UseSeq = Op.Seq;
        const uint64_t ShiftEncoding = Shift & *ConstantMask;
        ConstantProof.Alternatives.push_back(
            {NdVar::cst(ShiftEncoding, Op.Inputs[1].Size), InvalidVA, -1,
             false});
        ConstantProof.Alternatives.push_back(
            {NdVar::scalar(ShiftEncoding, Op.Inputs[1].Size), InvalidVA, -1,
             false});
        JumpTableValueQuery InputProof;
        InputProof.Candidate = Op.Inputs[0];
        InputProof.UseAddr = Op.Addr;
        InputProof.UseSeq = Op.Seq;
        InputProof.Alternatives.assign(Producers.begin(), Producers.end());
        InputProof.AllowZeroExtension = true;
        ShiftCandidates.push_back(
            {{Op.Output, Op.Addr, Op.Seq, /*DefinedAtPoint=*/true},
             OutputBound,
             std::move(OutputCoordinates),
             std::move(ConstantProof),
             std::move(InputProof)});
      }

      // The operand width is only a precondition.  A wider register whose
      // remainder exceeds the table limit never walks its definition, so a
      // mask shift of a few low bits keeps the budget it already spent.
      const unsigned InputBits = unsigned(Op.Inputs[0].Size) * 8u;
      if (Op.Inputs[0].Size == 0 || Op.Inputs[0].Size > sizeof(uint64_t) ||
          Shift >= InputBits || Shift >= 64)
        continue;
      const unsigned InputRemaining = InputBits - static_cast<unsigned>(Shift);
      if (InputRemaining >= 32 ||
          (uint32_t{1} << InputRemaining) < limits::kMinJumpTableEntries ||
          (uint32_t{1} << InputRemaining) > limits::kMaxJumpTableEntries)
        continue;
      uint16_t Width = Op.Inputs[0].Size;
      NdVar Value = Op.Inputs[0];
      int From = I - 1;
      bool Decided = false;
      bool Narrowed = false;
      for (int Step = 0; Step < limits::kMaxSliceDepth; ++Step) {
        if (!consumeWork(1))
          return FailIncomplete();
        const int Def = reachingDefIdx(Ops, From, Value);
        if (Def < 0) {
          Decided = true;
          break;
        }
        const LowOp &Producer = Ops[Def];
        if (Producer.Opcode == NdOp::COPY && Producer.NumInputs >= 1 &&
            Producer.Inputs[0].Size != 0 &&
            Producer.Inputs[0].Size == Producer.Output.Size) {
          Value = Producer.Inputs[0];
          From = Def - 1;
          continue;
        }
        if (Producer.Opcode == NdOp::INT_ZEXT && Producer.NumInputs >= 1 &&
            Producer.Inputs[0].Size != 0 &&
            Producer.Inputs[0].Size < Producer.Output.Size) {
          Width = Producer.Inputs[0].Size;
          Value = Producer.Inputs[0];
          From = Def - 1;
          continue;
        }
        if (Producer.Opcode == NdOp::LOAD || Producer.Opcode == NdOp::CALL ||
            Producer.Opcode == NdOp::INDIR_CALL) {
          if (Producer.Output.Size != 0 && Producer.Output.Size < Width)
            Width = Producer.Output.Size;
          Decided = true;
          break;
        }
        Narrowed = true;
        break;
      }
      if (!Decided || Narrowed || Width == 0 || Width > sizeof(uint64_t))
        continue;
      const unsigned Bits = unsigned(Width) * 8u;
      const unsigned OutBits = unsigned(Op.Output.Size) * 8u;
      if (Shift >= Bits || Bits - static_cast<unsigned>(Shift) > OutBits)
        continue;
      const unsigned Remaining = Bits - static_cast<unsigned>(Shift);
      if (Remaining >= 32)
        continue;
      const uint32_t Count = uint32_t{1} << Remaining;
      if (Count < limits::kMinJumpTableEntries ||
          Count > limits::kMaxJumpTableEntries)
        continue;
      if (!consumeWorkProducts(
              {{SafeOutputKeyWork,
                orderedEvidenceLookupWork(KnownSafeOutputs.size())}}))
        return FailIncomplete();
      if (KnownSafeOutputs.count({Count, static_cast<uint8_t>(Op.Output.Space),
                                  Op.Output.Offset, Op.Output.Size, Op.Addr,
                                  Op.Seq}))
        continue;
      if (!consumeWork(Count))
        return FailIncomplete();
      std::vector<uint32_t> FullCoordinates;
      FullCoordinates.reserve(Count);
      for (uint32_t Coordinate = 0; Coordinate < Count; ++Coordinate)
        FullCoordinates.push_back(Coordinate);
      JumpTableValueQuery FullConstantProof;
      FullConstantProof.Candidate = Op.Inputs[1];
      FullConstantProof.UseAddr = Op.Addr;
      FullConstantProof.UseSeq = Op.Seq;
      const uint64_t FullShiftEncoding = Shift & *ConstantMask;
      FullConstantProof.Alternatives.push_back(
          {NdVar::cst(FullShiftEncoding, Op.Inputs[1].Size), InvalidVA, -1,
           false});
      FullConstantProof.Alternatives.push_back(
          {NdVar::scalar(FullShiftEncoding, Op.Inputs[1].Size), InvalidVA, -1,
           false});
      ShiftCandidates.push_back(
          {{Op.Output, Op.Addr, Op.Seq, /*DefinedAtPoint=*/true},
           Count,
           std::move(FullCoordinates),
           std::move(FullConstantProof),
           JumpTableValueQuery{},
           /*FullWidth=*/true});
    }

    if (!ShiftCandidates.empty()) {
      std::vector<JumpTableValueQuery> ShiftQueries;
      if (!consumeWorkProducts({{ShiftCandidates.size(), 2}}))
        return FailIncomplete();
      if (ShiftCandidates.size() > std::numeric_limits<size_t>::max() / 2)
        return FailIncomplete();
      ShiftQueries.reserve(ShiftCandidates.size() * 2);
      for (ShiftCandidate &Candidate : ShiftCandidates) {
        ShiftQueries.push_back(std::move(Candidate.ConstantProof));
        ShiftQueries.push_back(std::move(Candidate.InputProof));
      }
      bool ShiftAnalysisComplete = false;
      const std::vector<bool> ShiftMatches =
          matchAtUses(ShiftQueries, &ShiftAnalysisComplete);
      if (!ShiftAnalysisComplete || ShiftMatches.size() != ShiftQueries.size())
        return FailIncomplete();
      for (size_t I = 0; I < ShiftCandidates.size(); ++I) {
        // A full-width shift has no mask producer.  Its constant count is the
        // certificate; an empty input query stays false and is not required.
        if (!ShiftMatches[I * 2] ||
            (!ShiftCandidates[I].FullWidth && !ShiftMatches[I * 2 + 1]))
          continue;
        const ShiftCandidate &Candidate = ShiftCandidates[I];
        if (!consumeWorkProducts(
                {{SafeOutputKeyWork,
                  orderedEvidenceLookupWork(KnownSafeOutputs.size())},
                 {SafeOutputKeyWork, 2},
                 {1, 2}}))
          return FailIncomplete();
        const bool NewOutput =
            KnownSafeOutputs
                .emplace(Candidate.Bound,
                         static_cast<uint8_t>(Candidate.Output.Value.Space),
                         Candidate.Output.Value.Offset,
                         Candidate.Output.Value.Size, Candidate.Output.Addr,
                         Candidate.Output.Seq)
                .second;
        const std::optional<bool> DomainChanged = appendBoundEvidence(
            Candidate.Bound, NewOutput ? &Candidate.Output : nullptr,
            Candidate.Coordinates, /*UsesNonContiguous=*/false);
        if (!DomainChanged)
          return FailIncomplete();
        Added |= NewOutput || *DomainChanged;
      }
    }
    if (!Added)
      break;
  }

  std::vector<JumpTableValueQuery> IndexQueries;
  struct BoundBatch {
    uint32_t Bound = 0;
    const BoundEvidence *Evidence = nullptr;
    size_t Begin = 0;
    size_t End = 0;
    bool UsesNonContiguous = false;
    bool AllowsSignExtension = false;
    std::vector<uint32_t> Coordinates;
  };
  std::vector<BoundBatch> Batches;
  for (const auto &[Bound, Evidence] : EvidenceByBound) {
    const auto &Producers = Evidence.Producers;
    const std::set<uint32_t> &Coordinates = Evidence.Coordinates;
    // Retain one query and one full producer-alternatives copy per index, plus
    // the batch's coordinate copy.  The producer width scan is independent
    // loop work.  All of it is charged before IndexQueries or Batches grows.
    if (!consumeWorkProducts({{Producers.size(), 1},
                              {IndexOccurrences.size(), 1},
                              {IndexOccurrences.size(), Producers.size()},
                              {1, 1},
                              {Coordinates.size(), 1}}))
      return FailIncomplete();
    const size_t Begin = IndexQueries.size();
    const uint32_t MaxCoordinate = Coordinates.empty()
                                       ? std::numeric_limits<uint32_t>::max()
                                       : *Coordinates.rbegin();
    const bool AllowsSignExtension =
        !Producers.empty() &&
        std::all_of(Producers.begin(), Producers.end(),
                    [&](const JumpTableValueOccurrence &Producer) {
                      if (Producer.Value.Size == 0 ||
                          Producer.Value.Size > sizeof(uint64_t))
                        return false;
                      const unsigned Bits = Producer.Value.Size * 8;
                      const uint64_t SignBit = uint64_t{1} << (Bits - 1);
                      return MaxCoordinate < SignBit;
                    });
    for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
      JumpTableValueQuery Query;
      Query.Candidate = Index.Value;
      Query.UseAddr = Index.Addr;
      Query.UseSeq = Index.Seq;
      Query.Alternatives.assign(Producers.begin(), Producers.end());
      Query.AllowZeroExtension = true;
      Query.AllowSignExtension = AllowsSignExtension;
      IndexQueries.push_back(std::move(Query));
    }
    Batches.push_back({Bound,
                       &Evidence,
                       Begin,
                       IndexQueries.size(),
                       Evidence.UsesNonContiguous,
                       AllowsSignExtension,
                       {Coordinates.begin(), Coordinates.end()}});
  }
  bool IndexAnalysisComplete = false;
  const std::vector<bool> Matches =
      matchAtUses(IndexQueries, &IndexAnalysisComplete);
  if (!IndexQueries.empty() && !IndexAnalysisComplete)
    return FailIncomplete();
  if (Matches.size() != IndexQueries.size())
    return FailIncomplete();
  for (const BoundBatch &Batch : Batches)
    if (std::all_of(Matches.begin() + Batch.Begin, Matches.begin() + Batch.End,
                    [](bool Match) { return Match; })) {
      if (FeasibleCoordinates && !consumeWork(Batch.Coordinates.size()))
        return FailIncomplete();
      if (UsedNonContiguous)
        *UsedNonContiguous = Batch.UsesNonContiguous;
      if (FeasibleCoordinates)
        *FeasibleCoordinates = Batch.Coordinates;
      if (!Batch.Evidence || !publishLineages(Batch.Evidence->Producers))
        return FailIncomplete();
      return Batch.Bound;
    }

  // A shared dispatch can have an initial constant selector and masked loop
  // backedges.  The merged value is then not equal to the mask producer on
  // every predecessor even though its complete domain is still [0, Bound).
  // Admit that shape only for an exact dense zero-based coordinate set.  Every
  // actual selector occurrence must equal either a producer in this exact
  // authenticated mask group or one of the group's constant coordinates.
  // This admits a constant entry arm during provisional target discovery but
  // does not reduce the proof to a numeric range: an unrelated mask elsewhere
  // in the function (for example a case-body variable shift) cannot donate its
  // bound merely because the real selector happens to fit below it.  Final
  // replay additionally requires at least one producer-dependent reaching
  // value, so a constants-only dispatch cannot borrow an unreachable lexical
  // mask.  Sparse masks and translated domains keep their stronger occurrence
  // relation; physical table capacity is never a domain certificate.
  struct DenseBoundBatch {
    const BoundBatch *Batch = nullptr;
    size_t Begin = 0;
    size_t End = 0;
  };
  std::vector<JumpTableValueQuery> DenseBoundQueries;
  std::vector<DenseBoundBatch> DenseBoundBatches;
  for (const BoundBatch &Batch : Batches) {
    // Dense fallback may fill a missing proof, tighten an authenticated one,
    // or replay the same certificate.  It must never widen a complete guard or
    // modulo domain: incidental masks in division/flag arithmetic can prove a
    // looser numeric upper bound without defining the selector coordinates.
    const bool HasIndependentDomain =
        Info.AuthenticatedGuardBound != 0 || Info.AuthenticatedModuloBound != 0;
    if (HasIndependentDomain && Info.MaxEntries != 0 &&
        Batch.Bound > Info.MaxEntries)
      continue;
    bool IsDenseZeroBased = !Batch.UsesNonContiguous && Batch.Bound != 0 &&
                            Batch.Coordinates.size() == Batch.Bound;
    for (size_t I = 0; IsDenseZeroBased && I < Batch.Coordinates.size(); ++I)
      IsDenseZeroBased = Batch.Coordinates[I] == I;
    if (!IsDenseZeroBased)
      continue;
    if (!Batch.Evidence)
      return FailIncomplete();
    const size_t ProducerCount = Batch.Evidence->Producers.size();
    if (Batch.Coordinates.size() >
        (std::numeric_limits<size_t>::max() - ProducerCount - 1) / 2)
      return FailIncomplete();
    size_t WorkPerOccurrence =
        size_t{1} + ProducerCount + Batch.Coordinates.size() * 2;
    if (RequireProducerReachability) {
      if (WorkPerOccurrence >
          std::numeric_limits<size_t>::max() - ProducerCount - 1)
        return FailIncomplete();
      WorkPerOccurrence += ProducerCount + 1;
    }
    if (WorkPerOccurrence == 0 ||
        IndexOccurrences.size() >
            std::numeric_limits<size_t>::max() / WorkPerOccurrence ||
        !consumeWork(IndexOccurrences.size() * WorkPerOccurrence))
      return FailIncomplete();
    const size_t Begin = DenseBoundQueries.size();
    for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
      JumpTableValueQuery ExactDomainQuery;
      ExactDomainQuery.Candidate = Index.Value;
      ExactDomainQuery.UseAddr = Index.Addr;
      ExactDomainQuery.UseSeq = Index.Seq;
      ExactDomainQuery.Alternatives.assign(Batch.Evidence->Producers.begin(),
                                           Batch.Evidence->Producers.end());
      for (uint32_t Coordinate : Batch.Coordinates) {
        // LowIR emitted before occurrence-role classification can still carry
        // Unknown provenance for an integer immediate, while propagated
        // arithmetic carries Scalar.  They are the same selector bit-pattern,
        // but neither is interchangeable with an address-provenance constant.
        ExactDomainQuery.Alternatives.push_back(
            {NdVar::cst(Coordinate, Index.Value.Size), InvalidVA, -1,
             /*DefinedAtPoint=*/false});
        ExactDomainQuery.Alternatives.push_back(
            {NdVar::scalar(Coordinate, Index.Value.Size), InvalidVA, -1,
             /*DefinedAtPoint=*/false});
      }
      ExactDomainQuery.AllowZeroExtension = true;
      ExactDomainQuery.AllowSignExtension = Batch.AllowsSignExtension;
      DenseBoundQueries.push_back(std::move(ExactDomainQuery));

      if (RequireProducerReachability) {
        JumpTableValueQuery DependencyQuery;
        DependencyQuery.Candidate = Index.Value;
        DependencyQuery.UseAddr = Index.Addr;
        DependencyQuery.UseSeq = Index.Seq;
        DependencyQuery.Alternatives.assign(Batch.Evidence->Producers.begin(),
                                            Batch.Evidence->Producers.end());
        DependencyQuery.AllowZeroExtension = true;
        DependencyQuery.AllowSignExtension = Batch.AllowsSignExtension;
        DependencyQuery.Relation = JumpTableValueRelation::MayDepend;
        DenseBoundQueries.push_back(std::move(DependencyQuery));
      }
    }
    DenseBoundBatches.push_back({&Batch, Begin, DenseBoundQueries.size()});
  }
  if (!DenseBoundQueries.empty()) {
    bool DenseBoundAnalysisComplete = false;
    const std::vector<bool> DenseBoundMatches =
        matchAtUses(DenseBoundQueries, &DenseBoundAnalysisComplete);
    if (!DenseBoundAnalysisComplete ||
        DenseBoundMatches.size() != DenseBoundQueries.size())
      return FailIncomplete();
    for (const DenseBoundBatch &Proof : DenseBoundBatches) {
      const size_t QueryStride = RequireProducerReachability ? 2 : 1;
      bool Proven = true;
      bool SawProducer = false;
      for (size_t I = Proof.Begin; Proven && I < Proof.End; I += QueryStride) {
        Proven = DenseBoundMatches[I];
        if (RequireProducerReachability)
          SawProducer |= DenseBoundMatches[I + 1];
      }
      Proven &= !RequireProducerReachability || SawProducer;
      if (Proven) {
        if (FeasibleCoordinates &&
            !consumeWork(Proof.Batch->Coordinates.size()))
          return FailIncomplete();
        if (UsedNonContiguous)
          *UsedNonContiguous = false;
        if (FeasibleCoordinates)
          *FeasibleCoordinates = Proof.Batch->Coordinates;
        if (!Proof.Batch->Evidence ||
            !publishLineages(Proof.Batch->Evidence->Producers))
          return FailIncomplete();
        return Proof.Batch->Bound;
      }
    }
  }

  // No complete producer expression matched the actual table index.  Before
  // allowing relocation/object bounds to take over, ask the CFG resolver
  // whether the real index may nevertheless depend on any authenticated mask
  // occurrence.  This catches every unmodelled transform uniformly: variable
  // operands, predicated SELECTs, width wrap, INT64_MIN negation, and arbitrary
  // multi-op chains.  A proven dependency without a complete transform-domain
  // certificate is an incomplete index domain, never "no mask evidence".
  if (!RelevantMaskRoots.empty()) {
    // Every dependency query owns the complete root set.  Pay the retained
    // occurrence x root product before reserve/construction.
    if (!consumeWorkProducts(
            {{IndexOccurrences.size(), 1},
             {IndexOccurrences.size(), RelevantMaskRoots.size()}}))
      return FailIncomplete();
    std::vector<JumpTableValueQuery> DependencyQueries;
    DependencyQueries.reserve(IndexOccurrences.size());
    for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
      JumpTableValueQuery Query{Index.Value,
                                Index.Addr,
                                Index.Seq,
                                RelevantMaskRoots,
                                /*AllowZeroExtension=*/true,
                                /*AllowSignExtension=*/false};
      Query.Relation = JumpTableValueRelation::MayDepend;
      Query.UseDefinedAlternativesAsOccurrenceRoots = true;
      DependencyQueries.push_back(std::move(Query));
    }
    bool DependencyAnalysisComplete = false;
    const std::vector<bool> Depends =
        matchAtUses(DependencyQueries, &DependencyAnalysisComplete);
    if (!DependencyAnalysisComplete ||
        Depends.size() != DependencyQueries.size())
      return FailIncomplete();
    if (std::any_of(Depends.begin(), Depends.end(),
                    [](bool Match) { return Match; })) {
      // A published dense relative domain can come from an exact finite-value
      // proof rather than one mask expression. Recheck the same exact
      // occurrences in the complete current graph when mask patterns cannot
      // prove the domain. The validated prior certificate supplies only a query
      // ceiling: every feasible coordinate must be proved again, including all
      // current backedges. An open transfer cannot establish this inductive
      // proof by omitting an unknown reentry into the selector or its LOAD.
      if (OwnPublishedRuntimeStorage && RequireProducerReachability &&
          CandidateTargetsOverride && ReachableInstructions &&
          !Info.PreScaledIndex && !Info.TwoTableSelect && !Info.TwoLevelIndex &&
          IndexOccurrences.size() == 1) {
        const std::set<va_t> &Roots = ActiveJumpTableProofRoots
                                          ? *ActiveJumpTableProofRoots
                                          : PersistentCFGRoots;
        bool ReplayComplete = false;
        bool ReplayClosed = false;
        const std::set<va_t> ReplayReachable = candidateReachableInstructions(
            Rec, *CandidateTargetsOverride, Roots, Info.StorageRanges,
            EvidenceBudget, &ReplayComplete, CertifiedEdgeOverrides,
            &ReplayClosed);
        if (!ReplayComplete)
          return failGraphIncomplete();
        if (!consumeBudgetProducts(
                {{2, orderedEvidenceLookupWork(ReplayReachable.size())}}))
          return 0;
        if (ReplayClosed && ReplayReachable.count(CurrentFuncEntry) &&
            ReplayReachable.count(Rec.Addr)) {
          bool ReplayIncomplete = false;
          std::optional<std::vector<uint32_t>> Coordinates =
              exactFiniteCoordinatesForTargets(
                  OwnPublishedRuntimeStorage->PhysicalSlotCount,
                  CandidateTargetsOverride, IndexOccurrences,
                  /*OccurrenceBranches=*/nullptr,
                  /*SharedTargetBranches=*/nullptr,
                  /*MinimumPresentBranches=*/1, &ReplayIncomplete, this);
          if (ReplayIncomplete)
            return failGraphIncomplete();
          if (Coordinates && !Coordinates->empty()) {
            const uint32_t Bound = Coordinates->back() + 1;
            if (UsedNonContiguous)
              *UsedNonContiguous = Coordinates->size() != Bound;
            if (FeasibleCoordinates)
              *FeasibleCoordinates = std::move(*Coordinates);
            return Bound;
          }
        }
      }
      // The graph query completed and proved that the selector depends on an
      // authenticated mask, but no exact transform-domain theorem matched.
      // This is a semantic rejection, not resource/graph incompleteness: a
      // separately authenticated all-callable physical object may still be a
      // valid tail callback, while local/unknown targets remain opaque.
      if (SemanticIndexDomainAmbiguous)
        *SemanticIndexDomainAmbiguous = true;
      return 0;
    }
  }
  return 0;
}

uint32_t CFGBuilder::inferBoundsFromMask(
    const InsnRecord &Rec, const JumpTableInfo &Info, bool AllowNonContiguous,
    bool *IncompleteIndexDomain, bool *UsedNonContiguous,
    std::vector<uint32_t> *FeasibleCoordinates,
    std::vector<JumpTableMaskKnownOneWitness> *KnownOneWitnesses,
    bool RequireProducerReachability,
    const std::vector<va_t> *CandidateTargetsOverride,
    const std::set<va_t> *ReachableInstructions, bool AllowFixedPointBootstrap,
    bool AllowRawDenseShortcut, size_t *AggregateEvidenceBudget,
    bool *SemanticIndexDomainAmbiguous,
    const JumpTableExactConsumerGroup *ExactConsumerGroup,
    const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides,
    const JumpTableStorageRange *CertifiedSiblingRuntimeStorage,
    std::optional<va_t> *ExactFiniteRelativeSingletonTarget,
    bool *ExactFiniteRelativeClosureUnknown,
    bool RetainProvisionalRelativeEdges,
    bool AllowInlineZeroCapacityBoundedReplay,
    uint32_t InlineRelativeReadableCapacity,
    const JumpTableStorageRange *OwnPublishedRuntimeStorage) const {
  return inferBoundsFromMaskWithAbsoluteProof(
      Rec, Info, AllowNonContiguous, IncompleteIndexDomain, UsedNonContiguous,
      FeasibleCoordinates, KnownOneWitnesses, RequireProducerReachability,
      CandidateTargetsOverride, ReachableInstructions, AllowFixedPointBootstrap,
      AllowRawDenseShortcut, AggregateEvidenceBudget,
      SemanticIndexDomainAmbiguous, ExactConsumerGroup, CertifiedEdgeOverrides,
      CertifiedSiblingRuntimeStorage, ExactFiniteRelativeSingletonTarget,
      ExactFiniteRelativeClosureUnknown, RetainProvisionalRelativeEdges,
      AllowInlineZeroCapacityBoundedReplay, InlineRelativeReadableCapacity,
      OwnPublishedRuntimeStorage,
      /*AbsoluteSingletonProof=*/nullptr);
}

/// A modulo switch (`switch(x % N)`, N not a power of two) carries no `cmp`
/// range guard — the remainder is already in [0, N) — so the entry count must
/// come from the modulus N itself.  clang computes `x % N` as
/// `idx = x - (x / N) * N` with a magic-reciprocal division for the quotient
/// and a shift/add/sub tree for the `* N` back-multiply.  This recovers N by
/// decomposing that back-multiply, which bounds tables that carry no entry
/// relocations (AArch64 byte/halfword compact tables, ARM32 inline `.text` word
/// tables) and so cannot use the relocation-run count (#403).  Returns true and
/// sets Info.MaxEntries when a magic-division remainder yields a sane modulus.
bool CFGBuilder::inferBoundsFromModulo(
    const BinaryImage &Img, const InsnRecord &Rec, JumpTableInfo &Info,
    size_t *AggregateEvidenceBudget, bool *EvidenceIncomplete,
    bool RequireProducerReachability,
    const std::vector<va_t> *CandidateTargetsOverride,
    const std::set<va_t> *ReachableInstructions, bool AllowFixedPointBootstrap,
    std::vector<JumpTableValueOccurrence> *AuthenticatedProducers,
    uint32_t RequiredProducerBound,
    const std::vector<JumpTableValueOccurrence> *RequiredProducers,
    bool RestrictProducerDiscovery,
    const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides,
    bool RetainProvisionalRelativeEdges) {
  if (EvidenceIncomplete)
    *EvidenceIncomplete = false;
  if (AuthenticatedProducers)
    AuthenticatedProducers->clear();
  if (!Info.HasBaseAddr || Info.EntrySize == 0)
    return false;
  // The exact occurrence of a pre-scaled selector is a byte coordinate.  An
  // unsigned upper bound alone does not prove slot alignment; those tables are
  // authorized only by the exact mask-coordinate path, which checks both the
  // physical byte limit and coord % EntryStride == 0.
  if (Info.PreScaledIndex)
    return false;

  // A local computed-goto can be circular even though every individual fact is
  // exact: the entry selector is a literal coordinate, its destination computes
  // `x % N`, and only that newly exposed remainder authorizes the other table
  // coordinates.  Neither the physical relocation run nor a graph containing
  // every physical target may break that cycle.  The former is capacity rather
  // than a runtime domain, while the latter lets an unreachable case donate the
  // producer that makes its own edge reachable.  Compute the least
  // candidate-local fixed point instead.  Every round resolves values in a
  // graph containing only coordinates authorized by an earlier round; targets
  // are published only after the complete domain is stable under replay.
  size_t OwnedAggregateEvidenceBudget =
      limits::kMaxJumpTableMaskFixedPointEvidenceWork;
  if (!AggregateEvidenceBudget)
    AggregateEvidenceBudget = &OwnedAggregateEvidenceBudget;
  auto consumeFixedPointEvidence = [&](size_t Amount = 1) {
    if (Amount > *AggregateEvidenceBudget) {
      *AggregateEvidenceBudget = 0;
      if (EvidenceIncomplete)
        *EvidenceIncomplete = true;
      return false;
    }
    *AggregateEvidenceBudget -= Amount;
    return true;
  };
  auto consumeFixedPointProducts =
      [&](std::initializer_list<std::pair<size_t, size_t>> Products) {
        const size_t Max = std::numeric_limits<size_t>::max();
        size_t Total = 0;
        for (const auto &[Count, Cost] : Products) {
          if (Count != 0 && Cost > Max / Count)
            return consumeFixedPointEvidence(Max);
          const size_t Product = Count * Cost;
          if (Product > Max - Total)
            return consumeFixedPointEvidence(Max);
          Total += Product;
        }
        return consumeFixedPointEvidence(Total);
      };
  auto consumeFixedPointFactorProduct =
      [&](std::initializer_list<size_t> Factors) {
        const size_t Max = std::numeric_limits<size_t>::max();
        size_t Product = 1;
        for (size_t Factor : Factors) {
          if (Factor != 0 && Product > Max / Factor)
            return consumeFixedPointEvidence(Max);
          Product *= Factor;
        }
        return consumeFixedPointEvidence(Product);
      };
  // Mirror the canonical JumpTableInfo traversal charge before any local
  // copy.  Each dynamic element is retained by the copy and later destroyed;
  // nested initializer/role vectors are charged before they are inspected.
  auto consumeFixedPointInfoCopy = [&](const JumpTableInfo &Candidate) {
    if (!consumeFixedPointProducts(
            {{Candidate.AuthenticatedMaskCoordinates.size(), 2},
             {Candidate.AuthenticatedMaskKnownOneWitnesses.size(), 2},
             {Candidate.StorageRanges.size(), 2},
             {Candidate.SuppressibleRelocationSlots.size(), 2},
             {Candidate.IndexValueAlternatives.size(), 2},
             {Candidate.TargetLoads.size(), 2},
             {Candidate.AuthenticatedFrameStorage.Initializers.size(), 2},
             {Candidate.AuthenticatedStorageConsumers.size(), 2},
             {Candidate.LoadRoles.size(), 2},
             {Candidate.EntryIndices.size(), 2},
             {Candidate.RuntimeCaseLabels.size(), 2},
             {Candidate.RuntimeSlotIndices.size(), 2},
             {Candidate.ExplicitTargets.size(), 2}}))
      return false;
    for (const JumpTableFrameInitializerChunk &Initializer :
         Candidate.AuthenticatedFrameStorage.Initializers)
      if (!consumeFixedPointProducts({{Initializer.StaticSources.size(), 2}}))
        return false;
    for (const JumpTableLoadRole &Role : Candidate.LoadRoles) {
      if (!consumeFixedPointProducts(
              {{Role.AllowedBases.size(), 2},
               {Role.Indices.size(), 2},
               {Role.FrameStorage.Initializers.size(), 2}}))
        return false;
      for (const JumpTableFrameInitializerChunk &Initializer :
           Role.FrameStorage.Initializers)
        if (!consumeFixedPointProducts({{Initializer.StaticSources.size(), 2}}))
          return false;
    }
    return consumeFixedPointEvidence();
  };

  const bool TopLevelFixedPointAttempt = AllowFixedPointBootstrap &&
                                         !CandidateTargetsOverride &&
                                         !ReachableInstructions;
  if (TopLevelFixedPointAttempt && CurrentImg &&
      Info.PhysicalCapacity >= limits::kMinJumpTableEntries &&
      Info.PhysicalCapacity <= limits::kMaxJumpTableEntries) {
    const uint64_t PhysicalStride =
        Info.EntryStride != 0 ? Info.EntryStride : Info.EntrySize;
    std::optional<uint64_t> AddressScale;
    bool FixedPointEligible = PhysicalStride != 0;
    for (const JumpTableLoadRole &Role : Info.LoadRoles) {
      if (!consumeFixedPointProducts({{1, 1}, {Role.AllowedBases.size(), 1}}))
        return false;
      if (Role.IsLiteralCoordinate)
        continue;
      if (Role.LoadWidth != Info.EntrySize || Role.AddressScale == 0 ||
          std::find(Role.AllowedBases.begin(), Role.AllowedBases.end(),
                    Info.BaseAddr) == Role.AllowedBases.end())
        continue;
      if (AddressScale && *AddressScale != Role.AddressScale) {
        FixedPointEligible = false;
        break;
      }
      AddressScale = Role.AddressScale;
    }
    FixedPointEligible &= AddressScale && *AddressScale == PhysicalStride;
    if (FixedPointEligible) {
      // Do not copy the complete candidate before its attacker-shaped vectors
      // have been charged.  The bounded physical read needs only this scalar
      // layout projection; its runtime-domain vectors intentionally stay
      // empty.
      JumpTableInfo Physical;
      Physical.ExchangeMode = Info.ExchangeMode;
      Physical.KeepsState = Info.KeepsState;
      Physical.BaseAddr = Info.BaseAddr;
      Physical.HasBaseAddr = Info.HasBaseAddr;
      Physical.EntrySize = Info.EntrySize;
      Physical.EntryStride = Info.EntryStride;
      Physical.IsRelative = Info.IsRelative;
      Physical.IsSigned = Info.IsSigned;
      Physical.TargetBase = Info.TargetBase;
      Physical.HasTargetBase = Info.HasTargetBase;
      Physical.EntryScale = Info.EntryScale;
      std::vector<va_t> PhysicalTargets;
      std::vector<uint32_t> PhysicalSlots;
      uint32_t Lower = limits::kMinJumpTableEntries;
      uint32_t Upper = Info.PhysicalCapacity;
      // The bounded read below performs a logarithmic search over physical
      // prefixes.  Prepay a safe upper bound for every slot that any search
      // path can inspect, including the format-native executable-owner
      // inventories traversed by isValidTarget.  Extending the fixed-point
      // gate beyond 64 entries must not turn those attacker-shaped scans into
      // unmetered work.
      size_t SearchPasses = 0;
      for (uint32_t Width = Upper - Lower + 1; Width != 0; Width >>= 1)
        ++SearchPasses;
      const size_t KnownEntryLookup =
          orderedEvidenceLookupWork(knownFunctionEntryCount());
      const size_t RuntimeEntryLookup =
          orderedEvidenceLookupWork(CurrentImg->RuntimeFunctionAddrs.size());
      const size_t VerifiedEntryLookup =
          orderedEvidenceLookupWork(CurrentImg->VerifiedFunctionEntries.size());
      const size_t ImportStubLookup =
          orderedEvidenceLookupWork(CurrentImg->ImportStubIndices.size());
      const auto FragmentWork =
          explicitFunctionFragmentLookupWork(*CurrentImg, ExecutableCodeOwners);
      if (!FragmentWork) {
        consumeFixedPointEvidence(std::numeric_limits<size_t>::max());
        return false;
      }
      if (SearchPasses != 0 &&
          Upper > std::numeric_limits<size_t>::max() / SearchPasses) {
        consumeFixedPointEvidence(std::numeric_limits<size_t>::max());
        return false;
      }
      const size_t TargetReadUpperBound = size_t(Upper) * SearchPasses;
      if (!consumeFixedPointProducts({{TargetReadUpperBound, 16}}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, CurrentImg->Symbols.size(), 4}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, CurrentImg->Segments.size(), 16}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, CurrentImg->Sections.size(), 8}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, *FragmentWork}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, CurrentImg->ImportStubRanges.size(), 3}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, CurrentImg->Imports.size(), 2}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, CurrentImg->KnownCodeRanges.size(), 2}) ||
          !consumeFixedPointFactorProduct({TargetReadUpperBound,
                                           CurrentImg->Imports.size(),
                                           CurrentImg->Segments.size(), 4}) ||
          !consumeFixedPointFactorProduct({TargetReadUpperBound,
                                           CurrentImg->Imports.size(),
                                           CurrentImg->Sections.size(), 4}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, RuntimeEntryLookup, 2}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, VerifiedEntryLookup, 2}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, ImportStubLookup, 2}) ||
          !consumeFixedPointFactorProduct(
              {TargetReadUpperBound, KnownEntryLookup}))
        return false;
      while (Lower <= Upper) {
        const uint32_t Count = Lower + (Upper - Lower) / 2;
        Physical.MaxEntries = Count;
        std::vector<uint32_t> Slots;
        std::vector<va_t> Targets =
            readTableEntries(*CurrentImg, Physical, &Slots);
        if (Targets.size() == Count) {
          PhysicalTargets = std::move(Targets);
          PhysicalSlots = std::move(Slots);
          Lower = Count + 1;
        } else {
          if (Count == 0)
            break;
          Upper = Count - 1;
        }
      }

      if (PhysicalTargets.size() >= limits::kMinJumpTableEntries) {
        const uint32_t CandidateCapacity =
            static_cast<uint32_t>(PhysicalTargets.size());
        if (!consumeFixedPointEvidence(PhysicalSlots.size()))
          return false;
        bool ExactDenseSlots = PhysicalSlots.size() == PhysicalTargets.size();
        for (uint32_t I = 0; ExactDenseSlots && I < PhysicalSlots.size(); ++I)
          ExactDenseSlots = PhysicalSlots[I] == I;
        if (ExactDenseSlots) {
          std::optional<JumpTableValueOccurrence> OwnedSeedOccurrence;
          llvm::ArrayRef<JumpTableValueOccurrence> SeedOccurrences =
              Info.IndexValueAlternatives;
          if (SeedOccurrences.empty() && Info.IndexValueAtUse.Size != 0 &&
              Info.IndexUseAddr != InvalidVA && Info.IndexUseSeq >= 0) {
            if (!consumeFixedPointEvidence())
              return false;
            OwnedSeedOccurrence.emplace(JumpTableValueOccurrence{
                Info.IndexValueAtUse, Info.IndexUseAddr, Info.IndexUseSeq,
                Info.IndexValueDefinedAtUse});
            SeedOccurrences = llvm::ArrayRef<JumpTableValueOccurrence>(
                &*OwnedSeedOccurrence, 1);
          }
          if (!consumeFixedPointEvidence(SeedOccurrences.size()))
            return false;
          const bool ValidSeedOccurrences =
              !SeedOccurrences.empty() &&
              std::none_of(SeedOccurrences.begin(), SeedOccurrences.end(),
                           [](const JumpTableValueOccurrence &Occurrence) {
                             return Occurrence.DefinedAtPoint ||
                                    Occurrence.Value.Size == 0 ||
                                    Occurrence.Addr == InvalidVA ||
                                    Occurrence.Seq < 0;
                           });
          if (ValidSeedOccurrences) {
            auto targetsFor = [&](const std::set<uint32_t> &Coordinates)
                -> std::optional<std::vector<va_t>> {
              // Pay the physical scan, every ordered coordinate lookup, and
              // the retained result elements plus their eventual destruction
              // before allocating the result vector.
              if (!consumeFixedPointProducts(
                      {{PhysicalTargets.size(), 1},
                       {PhysicalTargets.size(),
                        orderedEvidenceLookupWork(Coordinates.size())},
                       {Coordinates.size(), 2}}))
                return std::nullopt;
              std::vector<va_t> Targets;
              Targets.reserve(Coordinates.size());
              for (size_t I = 0; I < PhysicalTargets.size(); ++I)
                if (Coordinates.count(PhysicalSlots[I]))
                  Targets.push_back(PhysicalTargets[I]);
              return Targets;
            };
            auto hasCompleteDenseRuntimeCoordinates =
                [&](const std::set<uint32_t> &Coordinates) {
                  // std::set is unique and ordered: capacity elements bounded
                  // by these endpoints are exactly the dense interval,
                  // without an additional attacker-sized traversal.
                  return !Info.PreScaledIndex &&
                         Coordinates.size() == CandidateCapacity &&
                         !Coordinates.empty() && *Coordinates.begin() == 0 &&
                         *Coordinates.rbegin() == CandidateCapacity - 1;
                };
            auto queueGraphGrowth = [&](const std::vector<va_t> &Targets,
                                        bool CompleteDenseRuntimeCoordinates)
                -> std::optional<bool> {
              if (!consumeFixedPointProducts(
                      {{Targets.size(),
                        orderedEvidenceLookupWork(ExploredAddrs.size())},
                       {Targets.size(),
                        orderedEvidenceLookupWork(ExploredAddrs.size())},
                       {Targets.size(),
                        orderedEvidenceLookupWork(BlockStarts.size())},
                       {Targets.size(),
                        orderedEvidenceLookupWork(BlockStarts.size())},
                       {Targets.size(),
                        orderedEvidenceLookupWork(Insns.size())},
                       {Targets.size(), 2}}))
                return std::nullopt;
              const bool UndecodedAttempt =
                  std::any_of(Targets.begin(), Targets.end(), [&](va_t Target) {
                    return ExploredAddrs.count(Target) &&
                           BlockStarts.count(Target) && !Insns.count(Target);
                  });
              if (UndecodedAttempt) {
                if (EvidenceIncomplete)
                  *EvidenceIncomplete = true;
                return std::nullopt;
              }
              const bool NeedsGraphGrowth =
                  std::any_of(Targets.begin(), Targets.end(), [&](va_t Target) {
                    return !ExploredAddrs.count(Target) ||
                           !BlockStarts.count(Target);
                  });
              const bool RetainForProvisionalRelativeProof =
                  CandidateProposalStageActive &&
                  Rec.JumpTableTargets.empty() &&
                  RetainProvisionalRelativeEdges;
              if (!NeedsGraphGrowth && !RetainForProvisionalRelativeProof)
                return false;
              if (!consumeFixedPointProducts(
                      {{1, orderedEvidenceLookupWork(
                               CandidateFixedPointExplorationTargets.size())}}))
                return std::nullopt;
              auto Existing =
                  CandidateFixedPointExplorationTargets.find(Rec.Addr);
              if (Existing == CandidateFixedPointExplorationTargets.end() &&
                  !consumeFixedPointProducts(
                      {{1, orderedEvidenceLookupWork(
                               CandidateFixedPointExplorationTargets.size())}}))
                return std::nullopt;
              const size_t ExistingTargets =
                  Existing == CandidateFixedPointExplorationTargets.end()
                      ? 0
                      : Existing->second.Targets.size();
              if (Targets.size() >
                  std::numeric_limits<size_t>::max() - ExistingTargets)
                return std::nullopt;
              const size_t RequiredTargets = ExistingTargets + Targets.size();
              if (!consumeFixedPointProducts(
                      {{Existing == CandidateFixedPointExplorationTargets.end()
                            ? 1
                            : 0,
                        5},
                       {RequiredTargets,
                        orderedEvidenceLookupWork(RequiredTargets) + 5},
                       {1, 2}}))
                return std::nullopt;
              std::vector<va_t> CombinedTargets;
              CombinedTargets.reserve(RequiredTargets);
              if (Existing != CandidateFixedPointExplorationTargets.end())
                CombinedTargets.insert(CombinedTargets.end(),
                                       Existing->second.Targets.begin(),
                                       Existing->second.Targets.end());
              CombinedTargets.insert(CombinedTargets.end(), Targets.begin(),
                                     Targets.end());
              // These are graph edges, not physical table coordinates.  A
              // switch may send several coordinates to the same block, and a
              // stable replay may rediscover an existing edge batch.
              detail::canonicalizeFixedPointExplorationTargets(CombinedTargets);
              MaxCandidateFixedPointExplorationTargetCountForTesting = std::max(
                  MaxCandidateFixedPointExplorationTargetCountForTesting,
                  CombinedTargets.size());
              if (Existing == CandidateFixedPointExplorationTargets.end())
                CandidateFixedPointExplorationTargets.emplace(
                    Rec.Addr, CandidateFixedPointExploration{
                                  std::move(CombinedTargets), NeedsGraphGrowth,
                                  CompleteDenseRuntimeCoordinates,
                                  Physical.boundedExchangeMode()});
              else {
                Existing->second.Targets = std::move(CombinedTargets);
                Existing->second.RequiresGraphGrowth |= NeedsGraphGrowth;
                Existing->second.CompleteDenseRuntimeCoordinates |=
                    CompleteDenseRuntimeCoordinates;
              }
              return NeedsGraphGrowth;
            };

            const std::vector<va_t> NoTargets;
            const std::set<va_t> &Roots = ActiveJumpTableProofRoots
                                              ? *ActiveJumpTableProofRoots
                                              : PersistentCFGRoots;
            std::set<uint32_t> Authorized;
            const size_t Capacity = CandidateCapacity;
            // Literal-coordinate discovery is intentionally small: it issues
            // one query per physical slot and occurrence.  A large table may
            // enter this fixed point only through the exact empty-edge modulo
            // theorem below, which authorizes [0, N) without treating physical
            // capacity (or any physical slot) as a runtime selector domain.
            const bool AllowLiteralSeedBootstrap = CandidateCapacity <= 64;
            if (AllowLiteralSeedBootstrap) {
              if (SeedOccurrences.size() >
                  std::numeric_limits<size_t>::max() / Capacity)
                return false;
              const size_t SeedQueryCount = Capacity * SeedOccurrences.size();
              constexpr size_t SeedWorkPerQuery = 7;
              if (SeedQueryCount >
                      std::numeric_limits<size_t>::max() / SeedWorkPerQuery ||
                  !consumeFixedPointEvidence(SeedQueryCount * SeedWorkPerQuery))
                return false;
              std::vector<JumpTableValueQuery> SeedQueries;
              SeedQueries.reserve(SeedQueryCount);
              for (uint32_t Coordinate = 0; Coordinate < CandidateCapacity;
                   ++Coordinate)
                for (const JumpTableValueOccurrence &Index : SeedOccurrences) {
                  JumpTableValueQuery Query;
                  Query.Candidate = Index.Value;
                  Query.UseAddr = Index.Addr;
                  Query.UseSeq = Index.Seq;
                  Query.Alternatives = {
                      {NdVar::cst(Coordinate, Index.Value.Size), InvalidVA, -1,
                       false},
                      {NdVar::scalar(Coordinate, Index.Value.Size), InvalidVA,
                       -1, false}};
                  Query.AllowZeroExtension = true;
                  SeedQueries.push_back(std::move(Query));
                }
              std::vector<bool> SeedComplete;
              const std::vector<bool> SeedMatches = tableValuesMatchAtUses(
                  SeedQueries, nullptr, &SeedComplete, Rec.Addr, &NoTargets,
                  AggregateEvidenceBudget,
                  /*LocalMatchEvidenceLimit=*/0,
                  /*CandidateBranchesSharingTargets=*/nullptr,
                  /*QueryUnsignedFeasibleMasks=*/nullptr,
                  /*ResolverDepthLimit=*/0, CertifiedEdgeOverrides);
              if (SeedMatches.size() != SeedQueries.size() ||
                  SeedComplete.size() != SeedQueries.size() ||
                  std::any_of(SeedComplete.begin(), SeedComplete.end(),
                              [](bool Complete) { return !Complete; })) {
                if (EvidenceIncomplete)
                  *EvidenceIncomplete = true;
                return false;
              }
              for (uint32_t Coordinate = 0; Coordinate < CandidateCapacity;
                   ++Coordinate) {
                const size_t Begin =
                    size_t(Coordinate) * SeedOccurrences.size();
                const size_t End = Begin + SeedOccurrences.size();
                if (std::all_of(SeedMatches.begin() + Begin,
                                SeedMatches.begin() + End,
                                [](bool Match) { return Match; })) {
                  if (!consumeFixedPointProducts(
                          {{1,
                            orderedEvidenceLookupWork(Authorized.size()) + 3}}))
                    return false;
                  Authorized.insert(Coordinate);
                  break;
                }
              }
            }
            bool EntryReachabilityComplete = false;
            const std::set<va_t> EntryReachable =
                candidateReachableInstructions(
                    Rec, NoTargets, Roots, Info.StorageRanges,
                    AggregateEvidenceBudget, &EntryReachabilityComplete,
                    CertifiedEdgeOverrides);
            if (!EntryReachabilityComplete) {
              if (EvidenceIncomplete)
                *EvidenceIncomplete = true;
              return false;
            }
            if (!consumeFixedPointInfoCopy(Info))
              return false;
            JumpTableInfo EntryInfo = Info;
            EntryInfo.PhysicalCapacity = CandidateCapacity;
            EntryInfo.MaxEntries = 0;
            EntryInfo.IndexDomainAuthenticated = false;
            EntryInfo.AuthenticatedModuloBound = 0;
            bool EntryIncomplete = false;
            std::vector<JumpTableValueOccurrence> RetainedProducers;
            const bool EntryModulo = inferBoundsFromModulo(
                Img, Rec, EntryInfo, AggregateEvidenceBudget, &EntryIncomplete,
                /*RequireProducerReachability=*/true, &NoTargets,
                &EntryReachable, /*AllowFixedPointBootstrap=*/false,
                &RetainedProducers,
                /*RequiredProducerBound=*/0,
                /*RequiredProducers=*/nullptr,
                /*RestrictProducerDiscovery=*/false, CertifiedEdgeOverrides);
            if (EntryIncomplete) {
              if (EvidenceIncomplete)
                *EvidenceIncomplete = true;
              return false;
            }
            if (EntryModulo && EntryInfo.MaxEntries <= CandidateCapacity) {
              if (EntryInfo.MaxEntries >
                  std::numeric_limits<size_t>::max() - Authorized.size()) {
                consumeFixedPointEvidence(std::numeric_limits<size_t>::max());
                return false;
              }
              const size_t AuthorizedUpperBound =
                  Authorized.size() + EntryInfo.MaxEntries;
              const size_t InsertWork =
                  orderedEvidenceLookupWork(AuthorizedUpperBound) + 3;
              if (!consumeFixedPointProducts(
                      {{EntryInfo.MaxEntries, InsertWork}}))
                return false;
              for (uint32_t Coordinate = 0; Coordinate < EntryInfo.MaxEntries;
                   ++Coordinate)
                Authorized.insert(Coordinate);
            }

            // Some exact modulo theorems are replayable only by rediscovering
            // their full expression in each immutable graph (for example an
            // add-after-scaled-difference producer).  Require a retained
            // occurrence only when the theorem exported one; otherwise let
            // the next graph rerun bounded discovery instead of manufacturing
            // a nonzero required bound with a null witness set.
            uint32_t RetainedProducerBound =
                EntryModulo && !RetainedProducers.empty() ? EntryInfo.MaxEntries
                                                          : 0;
            if (!EntryModulo)
              RetainedProducers.clear();

            // The entry selector may be independently confined to the complete
            // physical coordinate domain without being an unsigned-modulo
            // producer itself.  Clang -O0, for example, lowers a known-zero
            // signed `% N` before the first computed-goto edge, then writes
            // exact unsigned `% N` values in the newly reachable cases.  An
            // empty-edge unsigned-upper-bound proof may authorize those
            // coordinates for graph exploration, but it does not publish the
            // table: every case is decoded and the full selector/producer proof
            // is replayed below before closure.
            if (Authorized.empty() && CandidateCapacity <= 64) {
              if (!consumeFixedPointProducts({{SeedOccurrences.size(), 5}}))
                return false;
              std::vector<JumpTableValueQuery> BoundQueries;
              BoundQueries.reserve(SeedOccurrences.size());
              for (const JumpTableValueOccurrence &Index : SeedOccurrences) {
                JumpTableValueQuery Query;
                Query.Candidate = Index.Value;
                Query.UseAddr = Index.Addr;
                Query.UseSeq = Index.Seq;
                Query.Relation = JumpTableValueRelation::UnsignedFeasibleSet;
                Query.UnsignedUpperBound = CandidateCapacity;
                BoundQueries.push_back(std::move(Query));
              }
              std::vector<bool> BoundComplete;
              std::vector<JumpTableFeasibleSet> BoundFeasibleMasks;
              const std::vector<bool> BoundMatches = tableValuesMatchAtUses(
                  BoundQueries, nullptr, &BoundComplete, Rec.Addr, &NoTargets,
                  AggregateEvidenceBudget,
                  /*LocalMatchEvidenceLimit=*/0,
                  /*CandidateBranchesSharingTargets=*/nullptr,
                  &BoundFeasibleMasks,
                  limits::kMaxJumpTableLargeExpressionRoleResolverDepth,
                  CertifiedEdgeOverrides);
              if (BoundMatches.size() != BoundQueries.size() ||
                  BoundComplete.size() != BoundQueries.size() ||
                  BoundFeasibleMasks.size() != BoundQueries.size() ||
                  std::any_of(BoundComplete.begin(), BoundComplete.end(),
                              [](bool Complete) { return !Complete; })) {
                if (EvidenceIncomplete)
                  *EvidenceIncomplete = true;
                return false;
              }
              if (std::all_of(BoundMatches.begin(), BoundMatches.end(),
                              [](bool Match) { return Match; })) {
                if (!consumeFixedPointProducts(
                        {{BoundFeasibleMasks.size(), 2}}))
                  return false;
                uint64_t FeasibleMask = 0;
                for (const JumpTableFeasibleSet &Set : BoundFeasibleMasks) {
                  const std::optional<uint64_t> Mask = Set.lowWord();
                  if (!Mask || *Mask == 0 ||
                      (CandidateCapacity < 64 &&
                       (*Mask >> CandidateCapacity) != 0))
                    return false;
                  FeasibleMask |= *Mask;
                }
                const size_t InsertWork =
                    orderedEvidenceLookupWork(CandidateCapacity) + 3;
                if (!consumeFixedPointProducts(
                        {{CandidateCapacity, InsertWork}}))
                  return false;
                for (uint32_t Coordinate = 0; Coordinate < CandidateCapacity;
                     ++Coordinate)
                  if ((FeasibleMask & (uint64_t{1} << Coordinate)) != 0)
                    Authorized.insert(Coordinate);
              }
            }

            if (Authorized.empty())
              return false;
            for (uint32_t Iteration = 0; Iteration <= CandidateCapacity;
                 ++Iteration) {
              std::optional<std::vector<va_t>> AuthorizedTargetsOr =
                  targetsFor(Authorized);
              if (!AuthorizedTargetsOr)
                return false;
              const std::vector<va_t> &AuthorizedTargets = *AuthorizedTargetsOr;
              bool ReachabilityComplete = false;
              const std::set<va_t> Reachable = candidateReachableInstructions(
                  Rec, AuthorizedTargets, Roots, Info.StorageRanges,
                  AggregateEvidenceBudget, &ReachabilityComplete,
                  CertifiedEdgeOverrides);
              if (!ReachabilityComplete) {
                if (EvidenceIncomplete)
                  *EvidenceIncomplete = true;
                return false;
              }
              if (!consumeFixedPointProducts(
                      {{1, orderedEvidenceLookupWork(Reachable.size())}}))
                return false;
              if (!Reachable.count(CurrentFuncEntry))
                return false;

              if (!consumeFixedPointInfoCopy(Info))
                return false;
              JumpTableInfo CoreInfo = Info;
              CoreInfo.PhysicalCapacity = CandidateCapacity;
              CoreInfo.MaxEntries = 0;
              CoreInfo.IndexDomainAuthenticated = false;
              CoreInfo.AuthenticatedModuloBound = 0;
              bool CoreIncomplete = false;
              std::vector<JumpTableValueOccurrence> CoreProducers;
              const bool CoreModulo = inferBoundsFromModulo(
                  Img, Rec, CoreInfo, AggregateEvidenceBudget, &CoreIncomplete,
                  /*RequireProducerReachability=*/true, &AuthorizedTargets,
                  &Reachable, /*AllowFixedPointBootstrap=*/false,
                  &CoreProducers, RetainedProducerBound,
                  RetainedProducers.empty() ? nullptr : &RetainedProducers,
                  /*RestrictProducerDiscovery=*/!RetainedProducers.empty(),
                  CertifiedEdgeOverrides);
              if (CoreIncomplete) {
                if (EvidenceIncomplete)
                  *EvidenceIncomplete = true;
                return false;
              }

              uint32_t CoreInsertCount = 0;
              if (CoreModulo && CoreInfo.MaxEntries != 0 &&
                  CoreInfo.MaxEntries <= CandidateCapacity)
                CoreInsertCount = CoreInfo.MaxEntries;
              if (CoreInsertCount >
                  std::numeric_limits<size_t>::max() - Authorized.size()) {
                consumeFixedPointEvidence(std::numeric_limits<size_t>::max());
                return false;
              }
              const size_t NextUpperBound = Authorized.size() + CoreInsertCount;
              // Copy traversal, destination nodes and their cleanup, plus the
              // CoreClosed and equality scans, are all paid before Next is
              // constructed.  Every possible insert separately prepays its
              // ordered lookup, node construction, and future destruction.
              if (!consumeFixedPointProducts(
                      {{Authorized.size(), 5},
                       {CoreInsertCount,
                        orderedEvidenceLookupWork(NextUpperBound) + 3}}))
                return false;
              std::set<uint32_t> Next = Authorized;
              if (CoreInsertCount != 0) {
                RetainedProducerBound =
                    CoreProducers.empty() ? 0 : CoreInfo.MaxEntries;
                RetainedProducers = std::move(CoreProducers);
                for (uint32_t Coordinate = 0; Coordinate < CoreInsertCount;
                     ++Coordinate)
                  Next.insert(Coordinate);
              }

              const bool CoreClosed =
                  CoreModulo && CoreInfo.MaxEntries == Authorized.size() &&
                  std::all_of(Authorized.begin(), Authorized.end(),
                              [&](uint32_t Coordinate) {
                                return Coordinate < CoreInfo.MaxEntries;
                              });
              if (Next == Authorized) {
                const std::optional<bool> Growth = queueGraphGrowth(
                    AuthorizedTargets,
                    hasCompleteDenseRuntimeCoordinates(Authorized));
                if (!Growth)
                  return false;
                if (*Growth) {
                  // CoreInfo was proved against the current immutable graph.
                  // A closed numeric domain is not a closed CFG until every
                  // authorized case body has been decoded into this snapshot;
                  // replay after the bounded rebuild before publishing.
                  return false;
                }
                if (CoreClosed &&
                    Authorized.size() >= limits::kMinJumpTableEntries) {
                  Info = std::move(CoreInfo);
                  return true;
                }
                // Every authorized target is already present in this immutable
                // graph and the exact proof reached a stable semantic reject.
                // This candidate is locally invalid, not globally incomplete;
                // poisoning the enclosing stage would roll back unrelated
                // candidates and retry the same closed graph.
                return false;
              }

              std::optional<std::vector<va_t>> NextTargets = targetsFor(Next);
              if (!NextTargets)
                return false;
              const std::optional<bool> Growth = queueGraphGrowth(
                  *NextTargets, hasCompleteDenseRuntimeCoordinates(Next));
              if (!Growth)
                return false;
              if (*Growth)
                return false;
              Authorized = std::move(Next);
            }
            if (EvidenceIncomplete)
              *EvidenceIncomplete = true;
            return false;
          }
        }
      }
    }
  }

  // Layouts outside the bounded coordinate-to-target gate above cannot run
  // the incremental LFP, but a previously published table still must not feed
  // its own case-local producer back into revalidation.  First authenticate
  // exact producer occurrences with the candidate edge removed.  Then replay
  // only those occurrences in the complete old-target graph: each recipe is
  // re-resolved at the same point, and the selector MustEqual/MayDepend closure
  // below sees every late case.  This admits an entry `% N` followed by common
  // case backedges (including large O0 tables), while a case-local bootstrap
  // has no empty-graph producer and a late out-of-domain write fails replay.
  if (TopLevelFixedPointAttempt && !Rec.JumpTableTargets.empty()) {
    const std::vector<va_t> NoTargets;
    const std::set<va_t> &Roots = ActiveJumpTableProofRoots
                                      ? *ActiveJumpTableProofRoots
                                      : PersistentCFGRoots;
    bool EntryReachabilityComplete = false;
    const std::set<va_t> EntryReachable = candidateReachableInstructions(
        Rec, NoTargets, Roots, Info.StorageRanges, AggregateEvidenceBudget,
        &EntryReachabilityComplete, CertifiedEdgeOverrides);
    if (!EntryReachabilityComplete) {
      if (EvidenceIncomplete)
        *EvidenceIncomplete = true;
      return false;
    }
    if (!consumeFixedPointInfoCopy(Info))
      return false;
    JumpTableInfo EntryInfo = Info;
    EntryInfo.MaxEntries = 0;
    EntryInfo.IndexDomainAuthenticated = false;
    EntryInfo.AuthenticatedModuloBound = 0;
    bool EntryIncomplete = false;
    std::vector<JumpTableValueOccurrence> EntryProducers;
    const bool EntryModulo = inferBoundsFromModulo(
        Img, Rec, EntryInfo, AggregateEvidenceBudget, &EntryIncomplete,
        /*RequireProducerReachability=*/true, &NoTargets, &EntryReachable,
        /*AllowFixedPointBootstrap=*/false, &EntryProducers,
        /*RequiredProducerBound=*/0,
        /*RequiredProducers=*/nullptr,
        /*RestrictProducerDiscovery=*/false, CertifiedEdgeOverrides);
    if (EntryIncomplete) {
      if (EvidenceIncomplete)
        *EvidenceIncomplete = true;
      return false;
    }
    if (!EntryModulo || EntryInfo.MaxEntries == 0)
      return false;

    bool FullReachabilityComplete = false;
    const std::set<va_t> FullReachable = candidateReachableInstructions(
        Rec, Rec.JumpTableTargets, Roots, Info.StorageRanges,
        AggregateEvidenceBudget, &FullReachabilityComplete,
        CertifiedEdgeOverrides);
    if (!FullReachabilityComplete) {
      if (EvidenceIncomplete)
        *EvidenceIncomplete = true;
      return false;
    }
    if (!consumeFixedPointProducts(
            {{Rec.JumpTableTargets.size(), 1},
             {Rec.JumpTableTargets.size(),
              orderedEvidenceLookupWork(FullReachable.size())},
             {Rec.JumpTableTargets.size(),
              orderedEvidenceLookupWork(Insns.size())},
             {Rec.JumpTableTargets.size(),
              orderedEvidenceLookupWork(BlockStarts.size())}}))
      return false;
    const bool FullTargetsDecoded =
        std::all_of(Rec.JumpTableTargets.begin(), Rec.JumpTableTargets.end(),
                    [&](va_t Target) {
                      return FullReachable.count(Target) &&
                             Insns.count(Target) && BlockStarts.count(Target);
                    });
    if (!FullTargetsDecoded) {
      if (EvidenceIncomplete)
        *EvidenceIncomplete = true;
      return false;
    }
    if (!consumeFixedPointInfoCopy(Info))
      return false;
    JumpTableInfo FullInfo = Info;
    FullInfo.MaxEntries = 0;
    FullInfo.IndexDomainAuthenticated = false;
    FullInfo.AuthenticatedModuloBound = 0;
    bool FullIncomplete = false;
    const bool HasReplayableEntryProducer = !EntryProducers.empty();
    const bool FullModulo = inferBoundsFromModulo(
        Img, Rec, FullInfo, AggregateEvidenceBudget, &FullIncomplete,
        /*RequireProducerReachability=*/true, &Rec.JumpTableTargets,
        &FullReachable, /*AllowFixedPointBootstrap=*/false,
        /*AuthenticatedProducers=*/nullptr,
        HasReplayableEntryProducer ? EntryInfo.MaxEntries : 0,
        HasReplayableEntryProducer ? &EntryProducers : nullptr,
        /*RestrictProducerDiscovery=*/HasReplayableEntryProducer,
        CertifiedEdgeOverrides);
    if (FullIncomplete) {
      if (EvidenceIncomplete)
        *EvidenceIncomplete = true;
      return false;
    }
    if (!FullModulo || FullInfo.MaxEntries != EntryInfo.MaxEntries)
      return false;
    Info = std::move(FullInfo);
    return true;
  }

  if (!CandidateTargetsOverride && !Rec.JumpTableTargets.empty())
    CandidateTargetsOverride = &Rec.JumpTableTargets;
  RequireProducerReachability |=
      CandidateTargetsOverride && !CandidateTargetsOverride->empty();
  std::optional<std::set<va_t>> OwnedReachableInstructions;
  if (!ReachableInstructions && CandidateTargetsOverride) {
    const std::set<va_t> &Roots = ActiveJumpTableProofRoots
                                      ? *ActiveJumpTableProofRoots
                                      : PersistentCFGRoots;
    bool ReachabilityComplete = false;
    OwnedReachableInstructions = candidateReachableInstructions(
        Rec, *CandidateTargetsOverride, Roots, Info.StorageRanges,
        AggregateEvidenceBudget, &ReachabilityComplete, CertifiedEdgeOverrides);
    if (!ReachabilityComplete) {
      if (EvidenceIncomplete)
        *EvidenceIncomplete = true;
      return false;
    }
    ReachableInstructions = &*OwnedReachableInstructions;
  }

  if ((RequiredProducerBound == 0) != (RequiredProducers == nullptr) ||
      (RequiredProducers &&
       (RequiredProducerBound < limits::kMinJumpTableEntries ||
        RequiredProducerBound > limits::kMaxJumpTableEntries ||
        RequiredProducers->empty() ||
        RequiredProducers->size() >
            ::neverd::limits::ir::
                kJumpTableResolverBoundsMaxRetainedModuloProposalOps ||
        (Info.PhysicalCapacity != 0 &&
         RequiredProducerBound > Info.PhysicalCapacity) ||
        std::any_of(RequiredProducers->begin(), RequiredProducers->end(),
                    [](const JumpTableValueOccurrence &Occurrence) {
                      return !Occurrence.DefinedAtPoint ||
                             Occurrence.Value.Size == 0 ||
                             (!Occurrence.Value.isReg() &&
                              !Occurrence.Value.isTemp()) ||
                             Occurrence.Addr == InvalidVA || Occurrence.Seq < 0;
                    }))))
    return false;
  if (RestrictProducerDiscovery && !RequiredProducers)
    return false;

  // Retained occurrences are monotone proposals, never cached proof.  Replay
  // every one against this immutable target graph before proposal discovery
  // can spend its bounded lexical accounts.  A late edge into the middle of a
  // reciprocal recipe therefore changes the current expression and rejects
  // the occurrence; a direct URem is likewise checked at the same output.
  std::vector<JumpTableValueOccurrence> RevalidatedRequiredProducers;
  if (RequiredProducers) {
    for (size_t I = 0; I < RequiredProducers->size(); ++I) {
      if (!consumeFixedPointEvidence(I))
        return false;
      if (std::find(RequiredProducers->begin(), RequiredProducers->begin() + I,
                    (*RequiredProducers)[I]) != RequiredProducers->begin() + I)
        return false;
    }
    if (!consumeFixedPointProducts({{RequiredProducers->size(), 5}}))
      return false;
    std::vector<JumpTableValueQuery> RequiredQueries;
    RequiredQueries.reserve(RequiredProducers->size());
    for (const JumpTableValueOccurrence &Producer : *RequiredProducers) {
      JumpTableValueQuery Query;
      Query.Candidate = Producer.Value;
      Query.UseAddr = Producer.Addr;
      Query.UseSeq = Producer.Seq;
      Query.Relation = JumpTableValueRelation::ExactUnsignedModuloRecipe;
      Query.UnsignedUpperBound = RequiredProducerBound;
      RequiredQueries.push_back(std::move(Query));
    }
    std::vector<bool> RequiredComplete;
    const std::vector<bool> RequiredResults = tableValuesMatchAtUses(
        RequiredQueries, nullptr, &RequiredComplete,
        CandidateTargetsOverride ? Rec.Addr : InvalidVA,
        CandidateTargetsOverride, AggregateEvidenceBudget,
        /*LocalMatchEvidenceLimit=*/0,
        /*CandidateBranchesSharingTargets=*/nullptr,
        /*QueryUnsignedFeasibleMasks=*/nullptr,
        /*ResolverDepthLimit=*/0, CertifiedEdgeOverrides);
    if (RequiredResults.size() != RequiredQueries.size() ||
        RequiredComplete.size() != RequiredQueries.size() ||
        std::any_of(RequiredComplete.begin(), RequiredComplete.end(),
                    [](bool Complete) { return !Complete; })) {
      if (EvidenceIncomplete)
        *EvidenceIncomplete = true;
      return false;
    }
    if (std::any_of(RequiredResults.begin(), RequiredResults.end(),
                    [](bool Match) { return !Match; }))
      return false;
    RevalidatedRequiredProducers = *RequiredProducers;
  }

  // Each phase retains its historic local cap, but all four debit the same
  // candidate-wide account.  Replaying modulo evidence across candidates or
  // final-root stages therefore cannot refresh four unmetered 4096-unit pools.
  // The local account holds every cap in full: proposal discovery on a table
  // with many cases must not spend the replay that decides the table.
  size_t LocalAggregateEvidenceBudget =
      ::neverd::limits::ir::kJumpTableResolverBoundsModuloProposalWork +
      ::neverd::limits::ir::
          kJumpTableResolverBoundsModuloStructuralRetentionWork +
      ::neverd::limits::ir::kJumpTableResolverBoundsModuloDirectWork +
      ::neverd::limits::ir::kJumpTableResolverBoundsModuloReplayWork;
  ModuloEvidenceBudget ProposalBudget(
      ::neverd::limits::ir::kJumpTableResolverBoundsModuloProposalWork,
      &LocalAggregateEvidenceBudget, AggregateEvidenceBudget);
  ModuloEvidenceBudget StructuralBudget(
      ::neverd::limits::ir::
          kJumpTableResolverBoundsModuloStructuralRetentionWork,
      &LocalAggregateEvidenceBudget, AggregateEvidenceBudget);
  ModuloEvidenceBudget DirectBudget(
      ::neverd::limits::ir::kJumpTableResolverBoundsModuloDirectWork,
      &LocalAggregateEvidenceBudget, AggregateEvidenceBudget);
  ModuloEvidenceBudget ReplayBudget(
      ::neverd::limits::ir::kJumpTableResolverBoundsModuloReplayWork,
      &LocalAggregateEvidenceBudget, AggregateEvidenceBudget);
  bool Succeeded = false;
  bool ExplicitlyIncomplete = false;
  struct ModuloIncompleteOnExit {
    bool *Output = nullptr;
    const bool &Succeeded;
    const bool &ExplicitlyIncomplete;
    const ModuloEvidenceBudget &Proposal;
    const ModuloEvidenceBudget &Structural;
    const ModuloEvidenceBudget &Direct;
    const ModuloEvidenceBudget &Replay;

    ~ModuloIncompleteOnExit() {
      if (Output && !Succeeded &&
          (ExplicitlyIncomplete || Direct.exhausted() || Replay.exhausted()))
        *Output = true;
    }
  } IncompleteOnExit{EvidenceIncomplete, Succeeded,        ExplicitlyIncomplete,
                     ProposalBudget,     StructuralBudget, DirectBudget,
                     ReplayBudget};
  auto consumeProducts =
      [](ModuloEvidenceBudget &Budget,
         std::initializer_list<std::pair<size_t, size_t>> Products) {
        const size_t Max = std::numeric_limits<size_t>::max();
        size_t Total = 0;
        for (const auto &[Count, Cost] : Products) {
          if (Count != 0 && Cost > Max / Count)
            return Budget.consume(Max);
          const size_t Product = Count * Cost;
          if (Product > Max - Total)
            return Budget.consume(Max);
          Total += Product;
        }
        return Budget.consume(Total);
      };
  if (!consumeProducts(ProposalBudget,
                       {{Info.IndexValueAlternatives.size(), 2}})) {
    ExplicitlyIncomplete = true;
    return false;
  }
  std::vector<JumpTableValueOccurrence> IndexOccurrences =
      Info.IndexValueAlternatives;
  if (IndexOccurrences.empty() && Info.IndexValueAtUse.Size != 0 &&
      Info.IndexUseAddr != InvalidVA && Info.IndexUseSeq >= 0) {
    if (!ProposalBudget.consume(2)) {
      ExplicitlyIncomplete = true;
      return false;
    }
    IndexOccurrences.push_back({Info.IndexValueAtUse, Info.IndexUseAddr,
                                Info.IndexUseSeq, Info.IndexValueDefinedAtUse});
  }
  if (IndexOccurrences.empty())
    return false;
  if (!ProposalBudget.consume(IndexOccurrences.size())) {
    ExplicitlyIncomplete = true;
    return false;
  }
  if (std::any_of(IndexOccurrences.begin(), IndexOccurrences.end(),
                  [](const JumpTableValueOccurrence &Occurrence) {
                    return Occurrence.DefinedAtPoint ||
                           Occurrence.Value.Size == 0 ||
                           (!Occurrence.Value.isReg() &&
                            !Occurrence.Value.isTemp()) ||
                           Occurrence.Addr == InvalidVA || Occurrence.Seq < 0;
                  }))
    return false;
  if (IndexOccurrences.size() > std::numeric_limits<size_t>::max() / 2) {
    ExplicitlyIncomplete = true;
    return false;
  }
  if (!ProposalBudget.canConsume(IndexOccurrences.size() * 2)) {
    ExplicitlyIncomplete = true;
    return false;
  }
  // Prepay each two-field desired-point key's source traversal, ordered
  // comparisons, retained key construction and future destruction, and set
  // node.  Populating these while the bounded instruction prefix is copied
  // avoids rescanning up to 512 LowOps for every bound.  Unique/ambiguous
  // locations are charged at their actual insertion site below.
  constexpr size_t ProofPointKeyWork = 2;
  if (!consumeProducts(ProposalBudget,
                       {{IndexOccurrences.size(),
                         ProofPointKeyWork * orderedEvidenceLookupWork(
                                                 IndexOccurrences.size()) +
                             ProofPointKeyWork * 2 + 2}})) {
    ExplicitlyIncomplete = true;
    return false;
  }
  std::set<detail::JumpTableProofPoint> IndexOccurrencePoints;
  for (const JumpTableValueOccurrence &Occurrence : IndexOccurrences)
    IndexOccurrencePoints.emplace(Occurrence.Addr, Occurrence.Seq);
  std::map<detail::JumpTableProofPoint, detail::JumpTableProofLocation>
      UniqueIndexPoints;
  std::set<detail::JumpTableProofPoint> AmbiguousIndexPoints;

  auto sameVar = [](const NdVar &A, const NdVar &B) {
    return A.Space == B.Space && A.Offset == B.Offset && A.Size == B.Size;
  };

  // The syntax trace below proposes modulus candidates only.  It has no
  // authority to publish a range: every producer is authenticated separately,
  // then one shared CFG/lane-aware resolver session confines every feasible
  // actual selector arm to an exact producer or literal coordinate.  A lexical
  // sibling multiply, unrelated quotient root, or x-y*N can therefore add only
  // a failed proposal; none can bound the dispatch.
  const va_t ProofEnd =
      CurrentFuncRange && CurrentFuncRange->first == CurrentFuncEntry
          ? CurrentFuncRange->second
          : InvalidVA;
  auto inProofEnvelope = [&](va_t Addr) {
    return Addr >= CurrentFuncEntry &&
           (ProofEnd == InvalidVA || Addr < ProofEnd);
  };
  // Candidate discovery is intentionally an under-approximation.  Retain an
  // instruction-atomic prefix only while both the fixed op ceiling and the
  // proposal account can prepay every appended LowOp.  A producer outside the
  // prefix is simply absent from Alternatives; the final MustEqual/MayDepend
  // replay still examines the complete CFG, so any omitted producer that can
  // reach the selector makes the proof fail rather than donating a domain.
  std::vector<LowOp> Ops;
  struct RetainedInstructionSpan {
    size_t End = 0;
    bool IsInstructionGuard = false;
  };
  std::vector<RetainedInstructionSpan> RetainedInstructionSpans;
  va_t RetainedInstructionThrough = InvalidVA;
  auto retainInstruction = [&](const InsnRecord &Instruction) {
    // Charge the instruction record even when it carries no LowOps.  Otherwise
    // an attacker can place an unbounded run of zero-op decoded records in
    // front of the bounded retained prefix without debiting the shared stage.
    if (!ProposalBudget.consume()) {
      return false;
    }
    const size_t InstructionOps = Instruction.Ops.size();
    if (InstructionOps >
        ::neverd::limits::ir::
                kJumpTableResolverBoundsMaxRetainedModuloProposalOps -
            std::min(
                Ops.size(),
                ::neverd::limits::ir::
                    kJumpTableResolverBoundsMaxRetainedModuloProposalOps)) {
      return false;
    }
    // Retain one compact instruction span beside the flattened LowOps.  This
    // makes the later sequential proposal scan guard-aware without performing
    // one ordered Insns lookup per LowOp.  The two units per retained object
    // prepay construction/copy and future destruction; span transitions are
    // charged when the scan crosses them.
    if (!consumeProducts(
            ProposalBudget,
            {{InstructionOps, 3}, {InstructionOps != 0 ? size_t{1} : 0, 2}})) {
      return false;
    }
    const size_t Begin = Ops.size();
    Ops.insert(Ops.end(), Instruction.Ops.begin(), Instruction.Ops.end());
    if (InstructionOps != 0)
      RetainedInstructionSpans.push_back(
          {Ops.size(), Instruction.IsInstructionGuard});
    for (size_t J = 0; J < InstructionOps; ++J) {
      const LowOp &Op = Ops[Begin + J];
      const detail::JumpTableProofPoint Point{Op.Addr, Op.Seq};
      if (!consumeProducts(
              ProposalBudget,
              {{2, orderedEvidenceLookupWork(IndexOccurrencePoints.size())}}) ||
          !IndexOccurrencePoints.count(Point))
        continue;
      if (!consumeProducts(
              ProposalBudget,
              {{2, orderedEvidenceLookupWork(UniqueIndexPoints.size())},
               {4, orderedEvidenceLookupWork(AmbiguousIndexPoints.size())},
               {1, 9}}))
        break;
      detail::recordUniqueJumpTableProofPoint(
          UniqueIndexPoints, AmbiguousIndexPoints, Point,
          {/*Block=*/-1, static_cast<int>(Begin + J)});
    }
    if (ProposalBudget.exhausted())
      return false;
    RetainedInstructionThrough = Instruction.Addr;
    return true;
  };
  if (!RestrictProducerDiscovery && ReachableInstructions) {
    if (!ProposalBudget.consume(ReachableInstructions->size()))
      return false;
    for (va_t Addr : *ReachableInstructions) {
      if (!inProofEnvelope(Addr))
        continue;
      if (!ProposalBudget.consume(orderedEvidenceLookupWork(Insns.size()))) {
        break;
      }
      const auto It = Insns.find(Addr);
      if (It != Insns.end()) {
        if (!retainInstruction(It->second))
          break;
        // Once every exact selector-use point is present, later reachable
        // instructions need not be copied into the flat lexical proposal
        // prefix.  The target-graph scan below visits every newly reachable
        // INT_SUB/INT_REM occurrence directly; stopping here keeps that exact
        // structural pass and final replay from being starved by a duplicate
        // copy/scan of all case bodies.
        if (UniqueIndexPoints.size() + AmbiguousIndexPoints.size() ==
            IndexOccurrencePoints.size())
          break;
      }
    }
  } else if (!RestrictProducerDiscovery) {
    if (!ProposalBudget.consume(orderedEvidenceLookupWork(Insns.size())))
      return false;
    for (auto It = Insns.lower_bound(CurrentFuncEntry);
         It != Insns.end() && inProofEnvelope(It->first); ++It)
      if (!retainInstruction(It->second))
        break;
  }
  if (Ops.empty() && !RestrictProducerDiscovery)
    return false;

  // A candidate-local replay with provisional targets must reach at least one
  // exact remainder producer.  Literal coordinates seed exploration, but can
  // never stand in for the runtime producer that closes the modulo domain.
  BoundedLinearMultipleEvaluator LinearEvaluator(Ops, ProposalBudget);
  auto overlaps = [](const NdVar &A, const NdVar &B) {
    if (A.Space != B.Space || A.Size == 0 || B.Size == 0)
      return false;
    if (A.Offset > InvalidVA - A.Size || B.Offset > InvalidVA - B.Size)
      return true;
    return A.Offset < B.Offset + B.Size && B.Offset < A.Offset + A.Size;
  };
  auto proofBlockStart =
      [&](va_t UseAddr, ModuloEvidenceBudget &Budget) -> std::optional<va_t> {
    if (!Budget.consume(orderedEvidenceLookupWork(BlockStarts.size())))
      return std::nullopt;
    va_t Start = CurrentFuncEntry;
    if (auto It = BlockStarts.upper_bound(UseAddr); It != BlockStarts.begin()) {
      --It;
      Start = std::max(Start, *It);
    }
    if (ActiveJumpTableProofRoots) {
      const auto &Roots = *ActiveJumpTableProofRoots;
      if (!Budget.consume(orderedEvidenceLookupWork(Roots.size())))
        return std::nullopt;
      if (auto It = Roots.upper_bound(UseAddr); It != Roots.begin()) {
        --It;
        Start = std::max(Start, *It);
      }
    }
    return Start;
  };
  auto localDef = [&](int From, const NdVar &Value, va_t BlockStart,
                      ModuloEvidenceBudget &Budget) -> std::optional<int> {
    for (int I = From; I >= 0; --I) {
      if (!Budget.consume())
        return std::nullopt;
      const LowOp &Op = Ops[I];
      if (Op.Addr < BlockStart)
        break;
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          Value.isReg())
        return std::nullopt;
      if (!overlaps(Op.Output, Value))
        continue;
      if (!Budget.consume(orderedEvidenceLookupWork(Insns.size())))
        return std::nullopt;
      const auto RecIt = Insns.find(Op.Addr);
      const bool PreservesQueriedLowLane =
          Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs >= 1 &&
          sameVar(Op.Inputs[0], Value) && Op.Output.Space == Value.Space &&
          Op.Output.Offset == Value.Offset && Op.Output.Size > Value.Size;
      if (RecIt == Insns.end() || RecIt->second.IsInstructionGuard ||
          (!sameVar(Op.Output, Value) && !PreservesQueriedLowLane))
        return std::nullopt;
      return I;
    }
    return std::nullopt;
  };
  std::function<std::optional<uint64_t>(int, NdVar, va_t, unsigned,
                                        ModuloEvidenceBudget &)>
      localConstant =
          [&](int From, NdVar Value, va_t BlockStart, unsigned Depth,
              ModuloEvidenceBudget &Budget) -> std::optional<uint64_t> {
    if (!Budget.consume())
      return std::nullopt;
    if (Depth > limits::kMaxQuasiCopyDepth || Value.Size == 0 ||
        Value.Size > sizeof(uint64_t))
      return std::nullopt;
    const std::optional<uint64_t> Mask = integerWidthMask(Value.Size);
    if (!Mask)
      return std::nullopt;
    if (Value.isConst())
      return Value.Offset & *Mask;
    if (!Value.isReg() && !Value.isTemp())
      return std::nullopt;
    const std::optional<int> D = localDef(From, Value, BlockStart, Budget);
    if (!D)
      return std::nullopt;
    const LowOp &Op = Ops[*D];
    if (Op.NumInputs < 1)
      return std::nullopt;
    auto Input = [&](unsigned I) {
      return localConstant(*D - 1, Op.Inputs[I], BlockStart, Depth + 1, Budget);
    };
    if (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) {
      const auto Constant = Input(0);
      return Constant ? std::optional<uint64_t>(*Constant & *Mask)
                      : std::nullopt;
    }
    if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3) {
      const auto Condition = Input(0);
      if (!Condition)
        return std::nullopt;
      const auto Constant = Input(*Condition ? 1 : 2);
      return Constant ? std::optional<uint64_t>(*Constant & *Mask)
                      : std::nullopt;
    }
    if (Op.NumInputs != 2 || !Budget.consume(12))
      return std::nullopt;
    const std::array<std::optional<uint64_t>, 2> Inputs = {Input(0), Input(1)};
    const std::array<uint16_t, 2> Sizes = {Op.Inputs[0].Size,
                                           Op.Inputs[1].Size};
    return evaluateJumpTableGuardPartialPrimitive(Op.Opcode, Value.Size, Inputs,
                                                  Sizes);
  };
  auto provesDirectUnsignedRemainder = [&](size_t IndexOccurrence,
                                           uint32_t Bound) {
    if (IndexOccurrence >= IndexOccurrences.size())
      return false;
    const JumpTableValueOccurrence &Index = IndexOccurrences[IndexOccurrence];
    if (!DirectBudget.consume(
            1 + ProofPointKeyWork *
                    orderedEvidenceLookupWork(UniqueIndexPoints.size())))
      return false;
    const auto Use = UniqueIndexPoints.find({Index.Addr, Index.Seq});
    if (Use == UniqueIndexPoints.end() || Use->second.second < 0 ||
        Use->second.second >= static_cast<int>(Ops.size()))
      return false;
    const int UsePoint = Use->second.second;
    const LowOp &UseOp = Ops[UsePoint];
    if (!std::any_of(
            UseOp.Inputs, UseOp.Inputs + UseOp.NumInputs,
            [&](const NdVar &Input) { return sameVar(Input, Index.Value); }))
      return false;
    const std::optional<va_t> BlockStart =
        proofBlockStart(Index.Addr, DirectBudget);
    if (!BlockStart)
      return false;
    NdVar Value = Index.Value;
    int From = UsePoint - 1;
    for (unsigned Depth = 0; Depth <= limits::kMaxQuasiCopyDepth; ++Depth) {
      const std::optional<int> D =
          localDef(From, Value, *BlockStart, DirectBudget);
      if (!D)
        return false;
      const LowOp &Op = Ops[*D];
      if (Op.Opcode == NdOp::INT_REM && Op.NumInputs >= 2 &&
          Op.Output.Size != 0 && Op.Output.Size <= sizeof(uint64_t)) {
        const std::optional<uint64_t> Divisor =
            localConstant(*D - 1, Op.Inputs[1], *BlockStart, 0, DirectBudget);
        return Divisor && *Divisor == Bound && *Divisor != 0;
      }
      if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
          Op.Inputs[1].isConst() && Op.Inputs[1].Offset == 0 &&
          Op.Output.Size && Op.Output.Size <= sizeof(uint64_t) &&
          Op.Inputs[0].Size > Op.Output.Size &&
          (Op.Output.Size == sizeof(uint64_t) ||
           uint64_t(Bound) <= (uint64_t{1} << (Op.Output.Size * 8)))) {
        Value = Op.Inputs[0];
        From = *D - 1;
        continue;
      }
      if (Op.NumInputs < 1 ||
          (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT) ||
          (!Op.Inputs[0].isReg() && !Op.Inputs[0].isTemp()) ||
          (Op.Opcode == NdOp::COPY && Op.Inputs[0].Size != Op.Output.Size) ||
          (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0].Size >= Op.Output.Size))
        return false;
      Value = Op.Inputs[0];
      From = *D - 1;
    }
    return false;
  };
  struct ModuloProducerCandidate {
    JumpTableValueOccurrence Occurrence;
    int DefinitionIndex = -1;
  };
  std::map<uint32_t, std::list<ModuloProducerCandidate>> ProducerCandidates;
  auto recordCandidateProducer = [&](uint64_t Bound, const LowOp &Producer,
                                     int DefinitionIndex,
                                     ModuloEvidenceBudget &Budget) {
    if (Bound < limits::kMinJumpTableEntries ||
        Bound > limits::kMaxJumpTableEntries || DefinitionIndex < -1 ||
        DefinitionIndex >= static_cast<int>(Ops.size()) ||
        Producer.Output.Size == 0 ||
        (!Producer.Output.isReg() && !Producer.Output.isTemp()))
      return;
    // Capacity cannot authenticate a runtime domain, but it can reject an
    // impossible dense modulo proposal: x % N reaches every coordinate in
    // [0,N), so a table with fewer than N authenticated physical slots cannot
    // implement it.  Filter that proposal before exact-recipe symbolization;
    // otherwise an unrelated large modulus or shared arithmetic DAG can spend
    // the complete structural account ahead of the feasible producer.
    if (Info.PhysicalCapacity != 0 && Bound > Info.PhysicalCapacity)
      return;
    const uint32_t NarrowBound = static_cast<uint32_t>(Bound);
    if (!Budget.consume(orderedEvidenceLookupWork(ProducerCandidates.size())))
      return;
    auto KnownIt = ProducerCandidates.find(NarrowBound);
    if (KnownIt == ProducerCandidates.end()) {
      // try_emplace performs a second ordered lookup.  Prepay it together
      // with the scalar key, mapped-list and map-node lifetimes before any
      // persistent allocation.
      if (!consumeProducts(Budget, {{1, orderedEvidenceLookupWork(
                                            ProducerCandidates.size() + 1)},
                                    {1, 5}}))
        return;
      KnownIt = ProducerCandidates.try_emplace(NarrowBound).first;
    }
    auto &Known = KnownIt->second;
    JumpTableValueOccurrence Occurrence{Producer.Output, Producer.Addr,
                                        Producer.Seq,
                                        /*DefinedAtPoint=*/true};
    if (!Budget.consume(Known.size()))
      return;
    if (std::any_of(Known.begin(), Known.end(),
                    [&](const ModuloProducerCandidate &Candidate) {
                      return Candidate.Occurrence == Occurrence;
                    }))
      return;
    // A list node avoids hidden vector reallocation: construction and future
    // cleanup are both prepaid before retaining the candidate.  Discovery
    // fails closed rather than accumulating an attacker-sized proposal list.
    if (!Budget.consume(3))
      return;
    Known.push_back({Occurrence, DefinitionIndex});
  };

  // A relocation run is physical capacity, never a runtime-domain proof.  It
  // is nevertheless a useful bounded proposal when the exact selector use has
  // a nearest same-lane definition in its CFG block.  In particular LLVM's
  // `% 7` recipe finishes in the instruction immediately before the indexed
  // load, whereas the load instruction itself defines only the scaled address
  // temporary.  The full CFG ExactUnsignedModuloRecipe relation below must
  // authenticate that exact producer, and final MustEqual/MayDepend replay
  // must still connect every feasible selector arm to it; capacity alone can
  // therefore add only a failed proposal, never authorize a domain.
  if (Info.PhysicalCapacity >= limits::kMinJumpTableEntries &&
      Info.PhysicalCapacity <= limits::kMaxJumpTableEntries) {
    for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
      if (!ProposalBudget.consume(
              1 + ProofPointKeyWork *
                      orderedEvidenceLookupWork(UniqueIndexPoints.size())))
        break;
      const auto Use = UniqueIndexPoints.find({Index.Addr, Index.Seq});
      if (Use == UniqueIndexPoints.end() || Use->second.second < 0 ||
          Use->second.second >= static_cast<int>(Ops.size()))
        continue;
      const int UsePoint = Use->second.second;
      const LowOp &UseOp = Ops[UsePoint];
      if (!std::any_of(
              UseOp.Inputs, UseOp.Inputs + UseOp.NumInputs,
              [&](const NdVar &Input) { return sameVar(Input, Index.Value); }))
        continue;
      const std::optional<va_t> BlockStart =
          proofBlockStart(Index.Addr, ProposalBudget);
      if (!BlockStart)
        break;
      const std::optional<int> Definition =
          localDef(UsePoint - 1, Index.Value, *BlockStart, ProposalBudget);
      if (Definition)
        recordCandidateProducer(Info.PhysicalCapacity, Ops[*Definition],
                                *Definition, ProposalBudget);
      if (ProposalBudget.exhausted())
        break;
    }

    // The fixed lexical prefix above is a sound under-approximation, but a
    // computed-goto can place one exact remainder producer in each newly
    // authorized case.  Once a candidate-local graph is available, scan only
    // its reachable instructions and retain bounded INT_SUB or direct INT_REM
    // output occurrences as additional capacity proposals.  We keep no full
    // LowOp copy: the shared point-sensitive resolver authenticates every
    // retained occurrence as an exact reciprocal recipe or URem(X, N), and the
    // final MustEqual/MayDepend batch still rejects any omitted feasible
    // producer.
    // Thus physical capacity chooses N to test; it never proves x < N.
    if (ReachableInstructions && !RestrictProducerDiscovery) {
      if (ProposalBudget.consume(ReachableInstructions->size())) {
        for (va_t Addr : *ReachableInstructions) {
          if (!inProofEnvelope(Addr))
            continue;
          if (RetainedInstructionThrough != InvalidVA &&
              Addr <= RetainedInstructionThrough)
            continue;
          if (!ProposalBudget.consume(orderedEvidenceLookupWork(Insns.size()) +
                                      1)) {
            break;
          }
          const auto It = Insns.find(Addr);
          if (It == Insns.end() || It->second.IsInstructionGuard)
            continue;
          if (!ProposalBudget.consume(It->second.Ops.size())) {
            break;
          }
          for (const LowOp &Op : It->second.Ops) {
            if ((Op.Opcode != NdOp::INT_SUB && Op.Opcode != NdOp::INT_REM) ||
                Op.NumInputs < 2)
              continue;
            recordCandidateProducer(Info.PhysicalCapacity, Op,
                                    /*DefinitionIndex=*/-1, ProposalBudget);
            if (ProposalBudget.exhausted()) {
              break;
            }
          }
          if (ProposalBudget.exhausted())
            break;
        }
      }
    }
  }

  auto hasAddAdjustedNumerator = [&](int From, NdVar Value, va_t BlockStart) {
    for (unsigned Depth = 0; Depth <= limits::kMaxQuasiCopyDepth; ++Depth) {
      const std::optional<int> Definition =
          localDef(From, Value, BlockStart, ProposalBudget);
      if (!Definition)
        return false;
      const LowOp &Def = Ops[*Definition];
      if (Def.Opcode == NdOp::INT_ADD && Def.NumInputs >= 2)
        return (Def.Inputs[0].isReg() || Def.Inputs[0].isTemp()) &&
               (Def.Inputs[1].isReg() || Def.Inputs[1].isTemp());
      if (Def.NumInputs < 1 ||
          (Def.Opcode != NdOp::COPY && Def.Opcode != NdOp::INT_ZEXT) ||
          (!Def.Inputs[0].isReg() && !Def.Inputs[0].isTemp()))
        return false;
      Value = Def.Inputs[0];
      From = *Definition - 1;
    }
    return false;
  };

  // Candidate discovery scans only the prepaid prefix.  A shared local
  // computed-goto commonly stores each case's remainder to a frame cell, so
  // several producer occurrences may be retained even though none is a
  // lexical definition of the final table-index use.  These are proposals
  // only: the batched proof below still requires every feasible selector arm
  // to equal an exact authenticated producer (or literal coordinate).
  size_t RetainedSpanIndex = 0;
  for (int I = 0; I < static_cast<int>(Ops.size()); ++I) {
    if (!ProposalBudget.canConsume() || !ProposalBudget.consume())
      break;
    while (RetainedSpanIndex < RetainedInstructionSpans.size() &&
           size_t(I) >= RetainedInstructionSpans[RetainedSpanIndex].End) {
      if (!ProposalBudget.consume())
        break;
      ++RetainedSpanIndex;
    }
    if (ProposalBudget.exhausted() ||
        RetainedSpanIndex >= RetainedInstructionSpans.size())
      break;
    const LowOp &Op = Ops[I];
    if (RetainedInstructionSpans[RetainedSpanIndex].IsInstructionGuard)
      continue;
    if (Op.Opcode == NdOp::INT_REM && Op.NumInputs >= 2) {
      const std::optional<int64_t> Divisor =
          LinearEvaluator.constant(I - 1, Op.Inputs[1]);
      if (LinearEvaluator.exhausted())
        break;
      if (Divisor && *Divisor >= limits::kMinJumpTableEntries &&
          *Divisor <= limits::kMaxJumpTableEntries) {
        recordCandidateProducer(static_cast<uint64_t>(*Divisor), Op, I,
                                ProposalBudget);
        // A double-width remainder can feed the architectural result through
        // a low-lane extraction. Retain that exact output occurrence too:
        // final graph replay must compare the selector with its own lane,
        // rather than treating an arbitrary truncation as value equality.
        // These remain proposals until the shared modulo theorem proves them.
        for (size_t J = size_t(I) + 1;
             J < RetainedInstructionSpans[RetainedSpanIndex].End; ++J) {
          if (!ProposalBudget.consume())
            break;
          const LowOp &Slice = Ops[J];
          if (Slice.Opcode == NdOp::SUBBYTES && Slice.NumInputs == 2 &&
              sameVar(Slice.Inputs[0], Op.Output) &&
              Slice.Inputs[1].isConst() && Slice.Inputs[1].Offset == 0 &&
              Slice.Output.Size && Slice.Output.Size < Op.Output.Size &&
              Slice.Output.Size <= sizeof(uint64_t) &&
              (Slice.Output.Size == sizeof(uint64_t) ||
               uint64_t(*Divisor) <= (uint64_t{1} << (Slice.Output.Size * 8))))
            recordCandidateProducer(static_cast<uint64_t>(*Divisor), Slice,
                                    static_cast<int>(J), ProposalBudget);
          if (overlaps(Slice.Output, Op.Output))
            break;
        }
      }
      if (ProposalBudget.exhausted())
        break;
      continue;
    }
    if (Op.Opcode != NdOp::INT_SUB || Op.NumInputs < 2)
      continue;
    // In an exact remainder identity the quotient product is the right-hand
    // side of `x - q*N`.  Reversed subtraction and ADD are proposals for no
    // valid theorem, so do not spend proof work decomposing both operands of
    // every unrelated arithmetic instruction in the function.
    const NdVar &Candidate = Op.Inputs[1];
    if (!Candidate.isReg() && !Candidate.isTemp())
      continue;
    int64_t Coefficient = 0;
    if (!LinearEvaluator.evaluate(I - 1, Candidate, Coefficient)) {
      if (LinearEvaluator.exhausted())
        break;
      continue;
    }
    if (Coefficient == std::numeric_limits<int64_t>::min())
      continue;
    const uint64_t Magnitude = Coefficient < 0
                                   ? uint64_t(-(Coefficient + 1)) + 1
                                   : uint64_t(Coefficient);
    // LLVM may spell q*(2^k-1) as `(x+q) - (q<<k)`.  The right-hand side then
    // proposes 2^k even though the divisor is 2^k-1.  Admit the latter only
    // behind the bounded syntactic `add` filter; it remains a proposal until
    // ExactUnsignedModuloRecipe proves that the add and shift share the same
    // quotient/dividend expression.
    if (llvm::isPowerOf2_64(Magnitude) && Magnitude > 2) {
      const std::optional<va_t> BlockStart =
          proofBlockStart(Op.Addr, ProposalBudget);
      if (!BlockStart)
        break;
      if (hasAddAdjustedNumerator(I - 1, Op.Inputs[0], *BlockStart))
        recordCandidateProducer(Magnitude - 1, Op, I, ProposalBudget);
    }
    recordCandidateProducer(Magnitude, Op, I, ProposalBudget);
    // A masked reciprocal can retain part of N in the quotient, so the
    // visible back-multiply coefficient need not equal the divisor. Include
    // capacity for this filtered prefix producer as a proposal; the exact
    // recipe and full-CFG selector replay still have to authenticate it.
    recordCandidateProducer(Info.PhysicalCapacity, Op, I, ProposalBudget);
    if (ProposalBudget.exhausted())
      break;
  }
  auto exactLocalDef = [&](int From, NdVar Value,
                           va_t BlockStart) -> std::optional<int> {
    for (unsigned Depth = 0; Depth <= limits::kMaxQuasiCopyDepth; ++Depth) {
      const std::optional<int> D =
          localDef(From, Value, BlockStart, StructuralBudget);
      if (!D)
        return std::nullopt;
      const LowOp &Op = Ops[*D];
      // Architectural division guards select a safe denominator/result.
      // Follow only a predicate proven constant at this exact occurrence;
      // an unknown or rewritten guard cannot authenticate a remainder.
      if (sameVar(Op.Output, Value) && Op.Opcode == NdOp::SELECT &&
          Op.NumInputs == 3) {
        const auto Condition = localConstant(*D - 1, Op.Inputs[0], BlockStart,
                                             0, StructuralBudget);
        if (!Condition)
          return std::nullopt;
        const auto &Chosen = Op.Inputs[*Condition ? 1 : 2];
        if (Chosen.Size != Value.Size)
          return std::nullopt;
        Value = Chosen;
        From = *D - 1;
        continue;
      }
      if (sameVar(Op.Output, Value))
        return D;
      // AArch64 emits a full X-register zero-extension after every W-register
      // definition.  It writes the enclosing lane but preserves the exact W
      // value being traced, so keep looking for that lane's real definition.
      if (Op.Opcode != NdOp::INT_ZEXT || Op.NumInputs < 1 ||
          !sameVar(Op.Inputs[0], Value) || Op.Output.Space != Value.Space ||
          Op.Output.Offset != Value.Offset || Op.Output.Size <= Value.Size)
        return std::nullopt;
      From = *D - 1;
    }
    return std::nullopt;
  };
  struct ExactDivisionRemainderShape {
    bool IsUnsigned = false;
    bool ExactRelationReplayable = false;
    JumpTableValueOccurrence NumeratorUse;
  };
  auto exactDivisionRemainderShape =
      [&](int DefinitionIndex,
          uint32_t Bound) -> std::optional<ExactDivisionRemainderShape> {
    if (DefinitionIndex < 0 ||
        DefinitionIndex >= static_cast<int>(Ops.size()) || Bound == 0)
      return std::nullopt;
    const LowOp &Remainder = Ops[DefinitionIndex];
    if (!StructuralBudget.consume(orderedEvidenceLookupWork(Insns.size())))
      return std::nullopt;
    const auto RemainderRec = Insns.find(Remainder.Addr);
    if (RemainderRec == Insns.end() ||
        RemainderRec->second.IsInstructionGuard || Remainder.Output.Size == 0 ||
        Remainder.Output.Size > sizeof(uint64_t))
      return std::nullopt;
    const std::optional<va_t> BlockStart =
        proofBlockStart(Remainder.Addr, StructuralBudget);
    if (!BlockStart)
      return std::nullopt;

    // INT_REM is NeverD's unsigned remainder opcode.  Authenticate the
    // divisor at this exact occurrence; a same-number definition in a
    // sibling block is not a certificate for this producer.
    if (Remainder.Opcode == NdOp::INT_REM && Remainder.NumInputs >= 2) {
      const std::optional<uint64_t> Divisor =
          localConstant(DefinitionIndex - 1, Remainder.Inputs[1], *BlockStart,
                        0, StructuralBudget);
      if (Divisor && *Divisor == Bound)
        return ExactDivisionRemainderShape{/*IsUnsigned=*/true,
                                           /*ExactRelationReplayable=*/true,
                                           {}};
      return std::nullopt;
    }

    // Recognize only the exact division/remainder identity
    //
    //   remainder = x - (x / N) * N
    //
    // in one CFG block.  The unsigned form is a range certificate.  The
    // signed form is retained only as a conditional normalization shape;
    // it receives no authority unless the separate CFG proof below shows
    // its numerator is already in [0,N).  Merely finding coefficient N is
    // insufficient: x-N*y, reversed subtraction, or two independent
    // quotient roots do not establish the domain [0,N).
    if (Remainder.Opcode != NdOp::INT_SUB || Remainder.NumInputs < 2)
      return std::nullopt;
    const NdVar &NumeratorAtSubtract = Remainder.Inputs[0];
    const NdVar &ProductValue = Remainder.Inputs[1];
    if ((!NumeratorAtSubtract.isReg() && !NumeratorAtSubtract.isTemp()) ||
        (!ProductValue.isReg() && !ProductValue.isTemp()) ||
        Remainder.Output.Size != NumeratorAtSubtract.Size ||
        Remainder.Output.Size != ProductValue.Size)
      return std::nullopt;

    const std::optional<int> ProductDef =
        exactLocalDef(DefinitionIndex - 1, ProductValue, *BlockStart);
    if (!ProductDef)
      return std::nullopt;
    const LowOp &Product = Ops[*ProductDef];
    if (Product.Opcode != NdOp::INT_MULT || Product.NumInputs < 2 ||
        Product.Output.Size != Remainder.Output.Size)
      return std::nullopt;

    int QuotientSide = -1;
    for (int ConstantSide = 0; ConstantSide < 2; ++ConstantSide) {
      const std::optional<uint64_t> Multiplier =
          localConstant(*ProductDef - 1, Product.Inputs[ConstantSide],
                        *BlockStart, 0, StructuralBudget);
      const int OtherSide = 1 - ConstantSide;
      if (!Multiplier || *Multiplier != Bound ||
          (!Product.Inputs[OtherSide].isReg() &&
           !Product.Inputs[OtherSide].isTemp()))
        continue;
      if (QuotientSide >= 0)
        return std::nullopt;
      QuotientSide = OtherSide;
    }
    if (QuotientSide < 0)
      return std::nullopt;
    const NdVar &QuotientValue = Product.Inputs[QuotientSide];
    if (QuotientValue.Size != Remainder.Output.Size)
      return std::nullopt;

    const std::optional<int> QuotientDef =
        exactLocalDef(*ProductDef - 1, QuotientValue, *BlockStart);
    if (!QuotientDef)
      return std::nullopt;
    const LowOp &Division = Ops[*QuotientDef];
    if ((Division.Opcode != NdOp::INT_DIV &&
         Division.Opcode != NdOp::INT_SDIV) ||
        Division.NumInputs < 2 ||
        Division.Output.Size != Remainder.Output.Size ||
        !sameVar(Division.Inputs[0], NumeratorAtSubtract) ||
        overlaps(Division.Output, NumeratorAtSubtract))
      return std::nullopt;
    const std::optional<uint64_t> Divisor = localConstant(
        *QuotientDef - 1, Division.Inputs[1], *BlockStart, 0, StructuralBudget);
    if (!Divisor || *Divisor != Bound)
      return std::nullopt;

    // Physical-register equality is meaningful only while the original
    // numerator is live.  Any intervening whole/partial write, guard, or
    // call breaks the exact x-at-both-occurrences identity.
    for (int I = *QuotientDef + 1; I < DefinitionIndex; ++I) {
      if (!StructuralBudget.consume())
        return std::nullopt;
      const LowOp &Between = Ops[I];
      if (((Between.Opcode == NdOp::CALL ||
            Between.Opcode == NdOp::INDIR_CALL) &&
           NumeratorAtSubtract.isReg()) ||
          overlaps(Between.Output, NumeratorAtSubtract))
        return std::nullopt;
    }
    const bool IsUnsigned = Division.Opcode == NdOp::INT_DIV;
    return ExactDivisionRemainderShape{IsUnsigned,
                                       /*ExactRelationReplayable=*/IsUnsigned,
                                       {Division.Inputs[0], Division.Addr,
                                        Division.Seq,
                                        /*DefinedAtPoint=*/false}};
  };

  // Authenticate proposals only through exact modulo structure.  Do not fall
  // back to one independent ULT solver per syntactic candidate: besides being
  // quadratic in the function size, that would let a generic range fact stand
  // in for the required occurrence-level remainder identity.
  struct ConditionalSignedProducer {
    uint32_t Bound = 0;
    JumpTableValueOccurrence Producer;
    JumpTableValueOccurrence NumeratorUse;
  };
  struct StructuralModuloProducer {
    uint32_t Bound = 0;
    JumpTableValueOccurrence Producer;
  };
  std::vector<ConditionalSignedProducer> ConditionalSignedProducers;
  std::vector<StructuralModuloProducer> StructuralModuloProducers;
  std::vector<JumpTableValueQuery> StructuralModuloQueries;
  using ProvenProducerList = std::list<JumpTableValueOccurrence>;
  using ProvenProducerMap = std::map<uint32_t, ProvenProducerList>;
  ProvenProducerMap ProvenProducers;
  ProvenProducerMap ReplayableExactProducers;
  auto appendUniqueProducer = [&](ProvenProducerMap &ByBound, uint32_t Bound,
                                  const JumpTableValueOccurrence &Producer) {
    if (!StructuralBudget.consume(orderedEvidenceLookupWork(ByBound.size())))
      return false;
    auto It = ByBound.find(Bound);
    if (It == ByBound.end()) {
      // try_emplace performs another ordered lookup.  Prepay that lookup,
      // the scalar key's retained construction/future destruction, the map
      // node and its mapped-list lifetime before allocating either object.
      if (!consumeProducts(
              StructuralBudget,
              {{1, orderedEvidenceLookupWork(ByBound.size() + 1)}, {1, 5}}))
        return false;
      It = ByBound.try_emplace(Bound).first;
    }
    ProvenProducerList &Known = It->second;
    if (!StructuralBudget.consume(Known.size()))
      return false;
    if (std::find(Known.begin(), Known.end(), Producer) != Known.end())
      return true;
    if (!StructuralBudget.consume(3))
      return false;
    Known.push_back(Producer);
    return true;
  };
  // The exact current-graph replay above prepaid and revalidated these
  // occurrences before attacker-shaped proposal discovery could exhaust its
  // local account.  Retain them through the same budgeted map/list path as
  // later discoveries so two map copies cannot escape the structural account.
  if (RequiredProducers) {
    for (const JumpTableValueOccurrence &Producer :
         RevalidatedRequiredProducers) {
      if (!StructuralBudget.consume() ||
          !appendUniqueProducer(ProvenProducers, RequiredProducerBound,
                                Producer) ||
          !appendUniqueProducer(ReplayableExactProducers, RequiredProducerBound,
                                Producer)) {
        ExplicitlyIncomplete = true;
        return false;
      }
    }
  }
  if (RestrictProducerDiscovery)
    ProducerCandidates.clear();
  auto appendProvenProducer = [&](uint32_t Bound,
                                  const JumpTableValueOccurrence &Producer) {
    return appendUniqueProducer(ProvenProducers, Bound, Producer);
  };
  auto appendReplayableExactProducer =
      [&](uint32_t Bound, const JumpTableValueOccurrence &Producer) {
        return appendUniqueProducer(ReplayableExactProducers, Bound, Producer);
      };
  // This account bounds an under-approximate authenticated-producer prefix.
  // If it fills, omitted producers are absent from the allowed set; final
  // full-CFG MustEqual/MayDepend replay then rejects any selector path that
  // needs one, so prefix exhaustion cannot manufacture a domain.
  bool StructuralRetentionFull = false;
  auto retainExactModuloQuery = [&](uint32_t Bound,
                                    const JumpTableValueOccurrence &Producer) {
    // Prepay metadata, public query, result slot, and eventual
    // authenticated alternative.  The relation carries no alternatives
    // and shares one structural-symbolization budget for the whole batch.
    if (!StructuralBudget.canConsume(4) || !StructuralBudget.consume(4))
      return false;
    JumpTableValueQuery Query;
    Query.Candidate = Producer.Value;
    Query.UseAddr = Producer.Addr;
    Query.UseSeq = Producer.Seq;
    Query.Relation = JumpTableValueRelation::ExactUnsignedModuloRecipe;
    Query.UnsignedUpperBound = Bound;
    StructuralModuloProducers.push_back({Bound, Producer});
    StructuralModuloQueries.push_back(std::move(Query));
    return true;
  };
  for (auto CandidateIt = ProducerCandidates.begin();
       CandidateIt != ProducerCandidates.end(); ++CandidateIt) {
    const auto &[Bound, Producers] = *CandidateIt;
    if (!StructuralBudget.consume()) {
      StructuralRetentionFull = true;
      break;
    }
    for (const ModuloProducerCandidate &Candidate : Producers) {
      if (!StructuralBudget.consume()) {
        StructuralRetentionFull = true;
        break;
      }
      const JumpTableValueOccurrence &Producer = Candidate.Occurrence;
      const std::optional<ExactDivisionRemainderShape> Shape =
          exactDivisionRemainderShape(Candidate.DefinitionIndex, Bound);
      if (Shape) {
        if (!StructuralBudget.canConsume() || !StructuralBudget.consume()) {
          StructuralRetentionFull = true;
          break;
        }
        if (Shape->IsUnsigned) {
          if (Shape->ExactRelationReplayable) {
            if (!retainExactModuloQuery(Bound, Producer)) {
              StructuralRetentionFull = true;
              break;
            }
          } else if (!appendProvenProducer(Bound, Producer)) {
            StructuralRetentionFull = true;
            break;
          }
        } else {
          if (!StructuralBudget.consume()) {
            StructuralRetentionFull = true;
            break;
          }
          ConditionalSignedProducers.push_back(
              {Bound, Producer, Shape->NumeratorUse});
        }
      } else {
        // clang normally lowers constant unsigned division to a reciprocal
        // multiply/shift recipe rather than INT_DIV; an O0 target can retain
        // URem directly.  Ask the shared point-sensitive resolver to
        // authenticate either exact structure at this output occurrence.
        if (!retainExactModuloQuery(Bound, Producer)) {
          StructuralRetentionFull = true;
          break;
        }
      }
      if (StructuralBudget.exhausted()) {
        StructuralRetentionFull = true;
        break;
      }
    }
    if (StructuralRetentionFull)
      break;
  }
  bool StructuralAnalysisComplete = StructuralModuloQueries.empty();
  if (!StructuralModuloQueries.empty()) {
    StructuralAnalysisComplete = false;
    const std::vector<bool> StructuralResults = tableValuesMatchAtUses(
        StructuralModuloQueries, &StructuralAnalysisComplete, nullptr,
        CandidateTargetsOverride ? Rec.Addr : InvalidVA,
        CandidateTargetsOverride, AggregateEvidenceBudget);
    // This is the resolver's shared expression-symbolization budget for the
    // already retained exact queries, distinct from StructuralRetentionFull's
    // sound producer-prefix under-approximation above.  If expression analysis
    // of that retained batch is incomplete, reject the whole batch so success
    // cannot depend on attacker-controlled candidate order.
    if (!StructuralAnalysisComplete ||
        StructuralResults.size() != StructuralModuloProducers.size()) {
      ExplicitlyIncomplete = true;
      return false;
    }
    for (size_t I = 0; I < StructuralModuloProducers.size(); ++I) {
      if (!StructuralResults[I])
        continue;
      if (!appendProvenProducer(StructuralModuloProducers[I].Bound,
                                StructuralModuloProducers[I].Producer) ||
          !appendReplayableExactProducer(
              StructuralModuloProducers[I].Bound,
              StructuralModuloProducers[I].Producer)) {
        StructuralRetentionFull = true;
        break;
      }
    }
  }

  // A signed `x % N` is not a range certificate: negative x produces a
  // negative remainder.  It may nevertheless sit at a shared dispatch whose
  // frame PHI is initialized by a literal coordinate and updated exclusively
  // by the unsigned producers above.  Admit that signed normalization only
  // after proving its exact numerator occurrence equals an already-bounded
  // producer or a coordinate in [0,N).  This is an inductive closure over the
  // real CFG, not permission derived from signed division itself.
  struct ConditionalSignedProof {
    ConditionalSignedProducer Producer;
  };
  std::vector<ConditionalSignedProof> ConditionalSignedProofs;
  std::vector<JumpTableValueQuery> ConditionalSignedQueries;
  for (const ConditionalSignedProducer &Conditional :
       ConditionalSignedProducers) {
    if (!StructuralBudget.consume(
            orderedEvidenceLookupWork(ProvenProducers.size()) + 1)) {
      StructuralRetentionFull = true;
      break;
    }
    const auto Known = ProvenProducers.find(Conditional.Bound);
    const size_t ProducerCount =
        Known == ProvenProducers.end() ? 0 : Known->second.size();
    const std::optional<size_t> ThisWork = moduloDomainEvidenceWork(
        Conditional.Bound, ProducerCount, /*OccurrenceCount=*/1,
        /*RequireProducerReachability=*/false);
    if (!ThisWork || *ThisWork == std::numeric_limits<size_t>::max() ||
        !StructuralBudget.canConsume(*ThisWork + 1))
      continue;
    if (!StructuralBudget.consume(*ThisWork + 1))
      continue;

    JumpTableValueQuery Query;
    Query.Candidate = Conditional.NumeratorUse.Value;
    Query.UseAddr = Conditional.NumeratorUse.Addr;
    Query.UseSeq = Conditional.NumeratorUse.Seq;
    Query.Alternatives.reserve(ProducerCount + size_t(Conditional.Bound) * 2);
    if (Known != ProvenProducers.end())
      Query.Alternatives.assign(Known->second.begin(), Known->second.end());
    for (uint32_t Coordinate = 0; Coordinate < Conditional.Bound;
         ++Coordinate) {
      Query.Alternatives.push_back(
          {NdVar::cst(Coordinate, Conditional.NumeratorUse.Value.Size),
           InvalidVA, -1, /*DefinedAtPoint=*/false});
      Query.Alternatives.push_back(
          {NdVar::scalar(Coordinate, Conditional.NumeratorUse.Value.Size),
           InvalidVA, -1, /*DefinedAtPoint=*/false});
    }
    Query.AllowZeroExtension = true;
    Query.AllowSignExtension =
        moduloDomainFitsSignedWidth(Conditional.Bound,
                                    Conditional.NumeratorUse.Value.Size) &&
        (Known == ProvenProducers.end() ||
         std::all_of(Known->second.begin(), Known->second.end(),
                     [&](const JumpTableValueOccurrence &Producer) {
                       return moduloDomainFitsSignedWidth(Conditional.Bound,
                                                          Producer.Value.Size);
                     }));
    ConditionalSignedProofs.push_back({Conditional});
    ConditionalSignedQueries.push_back(std::move(Query));
  }
  bool ConditionalSignedAnalysisComplete = false;
  const std::vector<bool> ConditionalSignedResults = tableValuesMatchAtUses(
      ConditionalSignedQueries, &ConditionalSignedAnalysisComplete, nullptr,
      CandidateTargetsOverride ? Rec.Addr : InvalidVA, CandidateTargetsOverride,
      AggregateEvidenceBudget);
  if (!ConditionalSignedQueries.empty() &&
      (!ConditionalSignedAnalysisComplete ||
       ConditionalSignedResults.size() != ConditionalSignedProofs.size()))
    ExplicitlyIncomplete = true;
  if (ConditionalSignedAnalysisComplete &&
      ConditionalSignedResults.size() == ConditionalSignedProofs.size())
    for (size_t I = 0; I < ConditionalSignedProofs.size(); ++I)
      if (ConditionalSignedResults[I]) {
        if (!appendProvenProducer(ConditionalSignedProofs[I].Producer.Bound,
                                  ConditionalSignedProofs[I].Producer.Producer))
          continue;
      }
  ProvenProducerMap CandidateProducers = std::move(ProvenProducers);
  auto exportAuthenticatedProducers = [&](uint32_t Bound) {
    if (!AuthenticatedProducers)
      return true;
    if (!ReplayBudget.consume(
            orderedEvidenceLookupWork(ReplayableExactProducers.size())))
      return false;
    const auto It = ReplayableExactProducers.find(Bound);
    if (It == ReplayableExactProducers.end())
      return true;
    if (!consumeProducts(ReplayBudget, {{It->second.size(), 2}}))
      return false;
    AuthenticatedProducers->assign(It->second.begin(), It->second.end());
    return true;
  };

  struct PreparedModuloBound {
    uint32_t Bound = 0;
  };
  std::vector<PreparedModuloBound> PreparedBounds;
  for (const auto &[Bound, Producers] : CandidateProducers) {
    if (!ReplayBudget.consume())
      break;
    if (Producers.empty() ||
        (Info.PhysicalCapacity != 0 && Bound > Info.PhysicalCapacity))
      continue;

    // Process bounds in ascending order.  First prepay only the bounded table
    // read plus one scalar candidate record; an exact local INT_REM fast path
    // does not allocate the much larger replay-alternative vectors.
    constexpr size_t PreparedRecord = 1;
    if (size_t(Bound) > std::numeric_limits<size_t>::max() - PreparedRecord ||
        !ReplayBudget.canConsume(size_t(Bound) + PreparedRecord) ||
        !ReplayBudget.consume(size_t(Bound) + PreparedRecord))
      continue;

    // Avoid copying attacker-sized occurrence/role vectors merely to ask the
    // table reader whether this one scalar bound is physically decodable.
    JumpTableInfo Probe;
    Probe.setBaseAddr(Info.BaseAddr);
    Probe.EntrySize = Info.EntrySize;
    Probe.EntryStride = Info.EntryStride;
    Probe.MaxEntries = Bound;
    Probe.IsRelative = Info.IsRelative;
    Probe.IsSigned = Info.IsSigned;
    Probe.EntryScale = Info.EntryScale;
    if (Info.HasTargetBase)
      Probe.setTargetBase(Info.TargetBase);
    if (readTableEntries(Img, Probe).size() != Bound)
      continue;

    bool DirectProof = true;
    for (size_t I = 0; I < IndexOccurrences.size(); ++I)
      if (!provesDirectUnsignedRemainder(I, Bound)) {
        DirectProof = false;
        break;
      }
    if (!DirectProof) {
      // Direct tracing is only a fast path.  Its independent account may run
      // out on a shared selector without consuming the reserved query work.
      const std::optional<size_t> QueryWork = moduloDomainEvidenceWork(
          Bound, Producers.size(), IndexOccurrences.size(),
          RequireProducerReachability);
      // One additional unit prepays the DomainBatch record.  QueryWork
      // already covers public queries, mirrored alternatives, and results.
      if (!QueryWork || *QueryWork == std::numeric_limits<size_t>::max() ||
          !ReplayBudget.canConsume(*QueryWork + 1) ||
          !ReplayBudget.consume(*QueryWork + 1))
        continue;
      PreparedBounds.push_back({Bound});
      continue;
    }
    Info.MaxEntries = Bound;
    Info.IndexDomainAuthenticated = true;
    Info.AuthenticatedModuloBound = Bound;
    Info.NormBase = 0;
    Info.NormShift = 0;
    Info.Stride = 1;
    if (!exportAuthenticatedProducers(Bound))
      return false;
    Succeeded = true;
    return true;
  }
  if (PreparedBounds.empty())
    return false;

  struct DomainBatch {
    uint32_t Bound = 0;
    size_t Begin = 0;
    size_t End = 0;
  };
  std::vector<JumpTableValueQuery> Queries;
  std::vector<DomainBatch> DomainBatches;
  for (const PreparedModuloBound &Prepared : PreparedBounds) {
    const uint32_t Bound = Prepared.Bound;
    if (!ReplayBudget.consume(
            orderedEvidenceLookupWork(CandidateProducers.size()) + 1))
      break;
    const auto Producers = CandidateProducers.find(Bound);
    if (Producers == CandidateProducers.end() || Producers->second.empty())
      continue;
    const size_t ProducerCount = Producers->second.size();
    const size_t Begin = Queries.size();
    for (const JumpTableValueOccurrence &Index : IndexOccurrences) {
      JumpTableValueQuery DomainQuery;
      DomainQuery.Candidate = Index.Value;
      DomainQuery.UseAddr = Index.Addr;
      DomainQuery.UseSeq = Index.Seq;
      DomainQuery.Alternatives.reserve(ProducerCount + size_t(Bound) * 2);
      DomainQuery.Alternatives.assign(Producers->second.begin(),
                                      Producers->second.end());
      for (uint32_t Coordinate = 0; Coordinate < Bound; ++Coordinate) {
        DomainQuery.Alternatives.push_back(
            {NdVar::cst(Coordinate, Index.Value.Size), InvalidVA, -1,
             /*DefinedAtPoint=*/false});
        DomainQuery.Alternatives.push_back(
            {NdVar::scalar(Coordinate, Index.Value.Size), InvalidVA, -1,
             /*DefinedAtPoint=*/false});
      }
      DomainQuery.AllowZeroExtension = true;
      DomainQuery.AllowSignExtension =
          moduloDomainFitsSignedWidth(Bound, Index.Value.Size) &&
          std::all_of(Producers->second.begin(), Producers->second.end(),
                      [&](const JumpTableValueOccurrence &Producer) {
                        return moduloDomainFitsSignedWidth(Bound,
                                                           Producer.Value.Size);
                      });
      Queries.push_back(std::move(DomainQuery));

      if (RequireProducerReachability) {
        JumpTableValueQuery DependencyQuery;
        DependencyQuery.Candidate = Index.Value;
        DependencyQuery.UseAddr = Index.Addr;
        DependencyQuery.UseSeq = Index.Seq;
        DependencyQuery.Alternatives.reserve(ProducerCount);
        DependencyQuery.Alternatives.assign(Producers->second.begin(),
                                            Producers->second.end());
        DependencyQuery.AllowZeroExtension = true;
        DependencyQuery.AllowSignExtension =
            moduloDomainFitsSignedWidth(Bound, Index.Value.Size) &&
            std::all_of(Producers->second.begin(), Producers->second.end(),
                        [&](const JumpTableValueOccurrence &Producer) {
                          return moduloDomainFitsSignedWidth(
                              Bound, Producer.Value.Size);
                        });
        DependencyQuery.Relation = JumpTableValueRelation::MayDepend;
        Queries.push_back(std::move(DependencyQuery));
      }
    }
    DomainBatches.push_back({Bound, Begin, Queries.size()});
  }
  if (Queries.empty())
    return false;

  std::vector<bool> QueryAnalysisComplete;
  const std::vector<bool> Results =
      tableValuesMatchAtUses(Queries, nullptr, &QueryAnalysisComplete,
                             CandidateTargetsOverride ? Rec.Addr : InvalidVA,
                             CandidateTargetsOverride, AggregateEvidenceBudget);
  if (Results.size() != Queries.size() ||
      QueryAnalysisComplete.size() != Queries.size()) {
    ExplicitlyIncomplete = true;
    return false;
  }
  if (!ReplayBudget.consume(QueryAnalysisComplete.size()))
    return false;
  const bool SawIncompleteQuery =
      std::any_of(QueryAnalysisComplete.begin(), QueryAnalysisComplete.end(),
                  [](bool Complete) { return !Complete; });
  for (const DomainBatch &Batch : DomainBatches) {
    const size_t QueryStride = RequireProducerReachability ? 2 : 1;
    bool Proven = true;
    bool SawProducer = false;
    for (size_t I = Batch.Begin; Proven && I < Batch.End; I += QueryStride) {
      Proven = QueryAnalysisComplete[I] && Results[I];
      if (RequireProducerReachability) {
        Proven &= QueryAnalysisComplete[I + 1];
        SawProducer |= Results[I + 1];
      }
    }
    if (!Proven || (RequireProducerReachability && !SawProducer))
      continue;
    Info.MaxEntries = Batch.Bound;
    Info.IndexDomainAuthenticated = true;
    Info.AuthenticatedModuloBound = Batch.Bound;
    Info.NormBase = 0;
    Info.NormShift = 0;
    Info.Stride = 1;
    if (!exportAuthenticatedProducers(Batch.Bound))
      return false;
    Succeeded = true;
    return true;
  }
  ExplicitlyIncomplete |= SawIncompleteQuery;
  return false;
}

//===----------------------------------------------------------------------===//
// inferBoundsFromBitTestClamp — computed-goto `bt pc,mask ? K : pg[pc]`
//===----------------------------------------------------------------------===//

bool CFGBuilder::inferBoundsFromBitTestClamp(const BinaryImage &Img,
                                             const InsnRecord &Rec,
                                             JumpTableInfo &Info) {
  if (!CurrentImg || !Info.RelocAbsolute || Info.IsRelative ||
      !Info.HasBaseAddr || Info.EntrySize == 0 ||
      Info.PhysicalCapacity < limits::kMinJumpTableEntries ||
      Info.PhysicalCapacity > limits::kMaxJumpTableEntries ||
      Info.IndexUseAddr == InvalidVA || Info.IndexUseSeq < 0 ||
      Info.IndexValueAtUse.Size == 0)
    return false;

  va_t BlkStart = CurrentFuncEntry;
  auto BIt = BlockStarts.upper_bound(Rec.Addr);
  if (BIt != BlockStarts.begin()) {
    --BIt;
    BlkStart = *BIt;
  }
  std::vector<LowOp> Ops;
  for (auto It = Insns.lower_bound(BlkStart);
       It != Insns.end() && It->first <= Rec.Addr; ++It)
    for (const LowOp &Op : It->second.Ops)
      Ops.push_back(Op);
  if (Ops.empty())
    return false;

  auto same = [](const NdVar &A, const NdVar &B) {
    return A.Space == B.Space && A.Offset == B.Offset && A.Size == B.Size;
  };
  auto peelCopyZext = [&](NdVar Value, int From) -> std::pair<NdVar, int> {
    for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
      const int Def = reachingDefIdx(Ops, From, Value);
      if (Def < 0)
        return {Value, From};
      const LowOp &Op = Ops[Def];
      if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) &&
          Op.NumInputs >= 1 &&
          (Op.Inputs[0].isReg() || Op.Inputs[0].isTemp())) {
        Value = Op.Inputs[0];
        From = Def - 1;
        continue;
      }
      return {Value, Def};
    }
    return {Value, From};
  };

  NdVar Index = Info.IndexValueAtUse;
  int From = static_cast<int>(Ops.size()) - 1;
  int UseIdx = -1;
  for (int I = static_cast<int>(Ops.size()) - 1; I >= 0; --I)
    if (Ops[I].Addr == Info.IndexUseAddr && Ops[I].Seq == Info.IndexUseSeq) {
      UseIdx = I;
      break;
    }
  if (UseIdx < 0) {
    return false;
  }
  From = UseIdx - 1;
  const int BlendDef = peelCopyZext(Index, From).second;
  if (BlendDef < 0 || BlendDef >= static_cast<int>(Ops.size()))
    return false;
  const LowOp &Blend = Ops[BlendDef];
  if ((Blend.Opcode != NdOp::INT_OR || Blend.NumInputs < 2) &&
      (Blend.Opcode != NdOp::SELECT || Blend.NumInputs < 3)) {
    return false;
  }

  auto asConst = [&](NdVar V, int Before) -> std::optional<uint64_t> {
    auto [P, D] = peelCopyZext(V, Before);
    if (P.isConst())
      return P.Offset;
    if (D >= 0 && Ops[D].Opcode == NdOp::COPY && Ops[D].NumInputs >= 1 &&
        Ops[D].Inputs[0].isConst())
      return Ops[D].Inputs[0].Offset;
    if (P.isReg())
      return foldRegConstant(Img, Rec, P.Offset, Blend.Addr, {},
                             /*RequireMappedValue=*/false);
    return std::nullopt;
  };
  auto asLocalConst = [&](NdVar V, int Before) -> std::optional<uint64_t> {
    auto [P, D] = peelCopyZext(V, Before);
    if (P.isConst())
      return P.Offset;
    if (D >= 0 && Ops[D].Opcode == NdOp::COPY && Ops[D].NumInputs >= 1 &&
        Ops[D].Inputs[0].isConst())
      return Ops[D].Inputs[0].Offset;
    return std::nullopt;
  };
  auto asPatternConst = [&](NdVar V, int Before) {
    return Img.Arch == Arch::ARM ? asLocalConst(V, Before) : asConst(V, Before);
  };

  int ConstArm = -1;
  uint64_t K = 0;
  NdVar ConstantInput;
  const LowOp *ConstantUse = nullptr;
  NdVar ByteValue;
  int ByteFrom = -1;
  NdVar Condition;
  int ConditionFrom = -1;
  bool ConstantWhenPredicateTrue = true;
  if (Blend.Opcode == NdOp::SELECT) {
    for (int Arm = 1; Arm < 3; ++Arm) {
      const std::optional<uint64_t> Candidate =
          asPatternConst(Blend.Inputs[Arm], BlendDef - 1);
      if (!Candidate || asPatternConst(Blend.Inputs[3 - Arm], BlendDef - 1))
        continue;
      K = *Candidate;
      ConstantInput = Blend.Inputs[Arm];
      ConstantUse = &Blend;
      ByteValue = Blend.Inputs[3 - Arm];
      ByteFrom = BlendDef - 1;
      Condition = Blend.Inputs[0];
      ConditionFrom = BlendDef - 1;
      ConstantWhenPredicateTrue = Arm == 1;
      ConstArm = Arm;
      break;
    }
  } else {
    for (int Positive = 0; Positive < 2; ++Positive) {
      const int Neg = 1 - Positive;
      const int PosAnd =
          reachingDefIdx(Ops, BlendDef - 1, Blend.Inputs[Positive]);
      const int NegAnd = reachingDefIdx(Ops, BlendDef - 1, Blend.Inputs[Neg]);
      if (PosAnd < 0 || NegAnd < 0 || Ops[PosAnd].Opcode != NdOp::INT_AND ||
          Ops[NegAnd].Opcode != NdOp::INT_AND || Ops[PosAnd].NumInputs < 2 ||
          Ops[NegAnd].NumInputs < 2)
        continue;
      for (int MaskSide = 0; MaskSide < 2; ++MaskSide) {
        const int Neg2 =
            reachingDefIdx(Ops, PosAnd - 1, Ops[PosAnd].Inputs[MaskSide]);
        if (Neg2 < 0 || Ops[Neg2].Opcode != NdOp::INT_NEG2 ||
            Ops[Neg2].NumInputs < 1)
          continue;
        int NotSide = -1;
        for (int Side = 0; Side < 2; ++Side) {
          const int Not =
              reachingDefIdx(Ops, NegAnd - 1, Ops[NegAnd].Inputs[Side]);
          if (Not >= 0 && Ops[Not].Opcode == NdOp::INT_NOT &&
              Ops[Not].NumInputs >= 1 &&
              same(Ops[Not].Inputs[0], Ops[PosAnd].Inputs[MaskSide])) {
            NotSide = Side;
            break;
          }
        }
        if (NotSide < 0)
          continue;
        const NdVar PosData = Ops[PosAnd].Inputs[1 - MaskSide];
        const NdVar NegData = Ops[NegAnd].Inputs[1 - NotSide];
        const std::optional<uint64_t> PosK = asConst(PosData, PosAnd - 1);
        const std::optional<uint64_t> NegK = asConst(NegData, NegAnd - 1);
        if (PosK && !NegK) {
          K = *PosK;
          ConstantInput = PosData;
          ConstantUse = &Ops[PosAnd];
          ByteValue = NegData;
          ByteFrom = NegAnd - 1;
          Condition = Ops[Neg2].Inputs[0];
          ConditionFrom = Neg2 - 1;
          ConstArm = Positive;
          break;
        }
        if (NegK && !PosK) {
          K = *NegK;
          ConstantInput = NegData;
          ConstantUse = &Ops[NegAnd];
          ByteValue = PosData;
          ByteFrom = PosAnd - 1;
          Condition = Ops[Neg2].Inputs[0];
          ConditionFrom = Neg2 - 1;
          ConstArm = Neg;
          ConstantWhenPredicateTrue = false;
          break;
        }
      }
      if (ConstArm >= 0)
        break;
    }
  }
  if (ConstArm < 0 || K + 1 != Info.PhysicalCapacity)
    return false;

  const int ByteDef = peelCopyZext(ByteValue, ByteFrom).second;
  if (ByteDef < 0 || Ops[ByteDef].Output.Size != 1)
    return false;
  const LowOp &ByteLoad = Ops[ByteDef];
  if (ByteLoad.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto NativeLoad = originalAArch64TableLoad(ByteLoad);
  if (NativeLoad) {
    // LDRB keeps the base and the unscaled X index in the original
    // instruction. A narrowed index would not prove the same bit test.
    if (Img.Arch != Arch::AArch64 || NativeLoad->accessBytes() != 1 ||
        !NativeLoad->usesFullWidthIndex())
      return false;
  } else if (ByteLoad.Opcode != NdOp::LOAD || !ByteLoad.NumInputs) {
    return false;
  }
  const NdVar &LoadAddr =
      NativeLoad ? ByteLoad.Inputs[kAddressMemoryBaseOperand + 1]
                 : ByteLoad.Inputs[ByteLoad.NumInputs >= 2 ? 1 : 0];
  const va_t FoldAt = ByteLoad.Addr;
  std::optional<uint64_t> ProgBase;
  NdVar ProgBaseInput;
  const LowOp *ProgBaseUse = nullptr;
  NdVar ByteIndex;
  int ByteIndexFrom = -1;
  auto tryFold = [&](NdVar V, int Before) -> std::optional<uint64_t> {
    auto [P, D] = peelCopyZext(V, Before);
    if (P.isConst() && Img.dataObjectSizeAt(P.Offset) > 0)
      return P.Offset;
    if (P.isReg()) {
      auto Folded = foldRegConstant(Img, Rec, P.Offset, FoldAt, {},
                                    /*RequireMappedValue=*/true);
      if (Folded && Img.dataObjectSizeAt(*Folded) > 0)
        return Folded;
    }
    return std::nullopt;
  };
  ProgBase = tryFold(LoadAddr, ByteDef - 1);
  if (ProgBase) {
    ProgBaseInput = LoadAddr;
    ProgBaseUse = &ByteLoad;
    if (NativeLoad) {
      ByteIndex = ByteLoad.Inputs[kAddressMemoryIndexOperand + 1];
      ByteIndexFrom = ByteDef - 1;
    }
  } else if (!NativeLoad) {
    // Address operands are commonly carried through a COPY (AArch64) or
    // widened after the target-width address arithmetic (i386).  Inspect the
    // actual address producer before looking for its base and index; the
    // point-sensitive checks below still validate the value at the LOAD.
    const int AddrDef = peelCopyZext(LoadAddr, ByteDef - 1).second;
    if (AddrDef >= 0 && Ops[AddrDef].Opcode == NdOp::INT_ADD &&
        Ops[AddrDef].NumInputs >= 2) {
      const auto Left = tryFold(Ops[AddrDef].Inputs[0], AddrDef - 1);
      const auto Right = tryFold(Ops[AddrDef].Inputs[1], AddrDef - 1);
      if (Left && !Right) {
        ProgBase = Left;
        ProgBaseInput = Ops[AddrDef].Inputs[0];
        ProgBaseUse = &Ops[AddrDef];
        ByteIndex = Ops[AddrDef].Inputs[1];
        ByteIndexFrom = AddrDef - 1;
      } else if (Right && !Left) {
        ProgBase = Right;
        ProgBaseInput = Ops[AddrDef].Inputs[1];
        ProgBaseUse = &Ops[AddrDef];
        ByteIndex = Ops[AddrDef].Inputs[0];
        ByteIndexFrom = AddrDef - 1;
      }
    }
  }
  if (!ProgBase || !Img.getSegmentFor(*ProgBase))
    return false;
  const uint64_t ProgSize = Img.dataObjectSizeAt(*ProgBase);
  if (ProgSize < 2 || ProgSize > 64)
    return false;
  if (NativeLoad &&
      (!NativeLoad->controlIndependentAddressRange(*ProgBase, ProgSize - 1) ||
       !exactImmutableDataSpanOwner(Img, *ProgBase, ProgSize)))
    return false;

  bool PredicateNegated = false;
  for (int Depth = 0; Depth < limits::kMaxQuasiCopyDepth; ++Depth) {
    const int Def = peelCopyZext(Condition, ConditionFrom).second;
    if (Def < 0 || Ops[Def].Opcode != NdOp::BOOL_NOT || Ops[Def].NumInputs < 1)
      break;
    Condition = Ops[Def].Inputs[0];
    ConditionFrom = Def - 1;
    PredicateNegated = !PredicateNegated;
  }
  const int CondDef = peelCopyZext(Condition, ConditionFrom).second;
  if (CondDef < 0)
    return false;
  const LowOp *Compare = &Ops[CondDef];
  if (Compare->Opcode != NdOp::INT_NOTEQUAL &&
      Compare->Opcode != NdOp::INT_EQUAL) {
    return false;
  }
  if (Compare->NumInputs < 2)
    return false;
  int ZeroSide =
      Compare->Inputs[0].isConst() && Compare->Inputs[0].Offset == 0
          ? 0
          : (Compare->Inputs[1].isConst() && Compare->Inputs[1].Offset == 0
                 ? 1
                 : -1);
  if (ZeroSide < 0)
    return false;
  const int And1 =
      reachingDefIdx(Ops, CondDef - 1, Compare->Inputs[1 - ZeroSide]);
  if (And1 < 0 || Ops[And1].Opcode != NdOp::INT_AND || Ops[And1].NumInputs < 2)
    return false;
  std::optional<uint64_t> Mask;
  NdVar MaskInput;
  const LowOp *MaskUse = nullptr;
  NdVar OneInput;
  const LowOp *OneUse = nullptr;
  NdVar IndexMaskInput;
  const LowOp *IndexMaskUse = nullptr;
  std::optional<uint64_t> IndexMaskValue;
  NdVar PcValue;
  int PcFrom = -1;
  uint64_t MaskBits = 0;
  for (int Side = 0; Side < 2 && !Mask; ++Side) {
    const NdVar &Candidate = Ops[And1].Inputs[Side];
    const NdVar &Other = Ops[And1].Inputs[1 - Side];
    const int Shift = reachingDefIdx(Ops, And1 - 1, Candidate);
    if (Shift < 0 || Ops[Shift].NumInputs < 2)
      continue;
    if (Ops[Shift].Opcode == NdOp::INT_LEFT) {
      const auto One = asConst(Ops[Shift].Inputs[0], Shift - 1);
      if (!One || *One != 1)
        continue;
      Mask = asConst(Other, And1 - 1);
      MaskInput = Other;
      MaskUse = &Ops[And1];
      OneInput = Ops[Shift].Inputs[0];
      OneUse = &Ops[Shift];
      MaskBits = Other.Size * 8ull;
      PcValue = Ops[Shift].Inputs[1];
      PcFrom = Shift - 1;
    } else if (Ops[Shift].Opcode == NdOp::INT_RIGHT) {
      const auto One = asConst(Other, And1 - 1);
      if (!One || *One != 1)
        continue;
      Mask = asConst(Ops[Shift].Inputs[0], Shift - 1);
      MaskInput = Ops[Shift].Inputs[0];
      MaskUse = &Ops[Shift];
      OneInput = Other;
      OneUse = &Ops[And1];
      MaskBits = Ops[Shift].Inputs[0].Size * 8ull;
      PcValue = Ops[Shift].Inputs[1];
      PcFrom = Shift - 1;
    }
  }
  if (!Mask || *Mask == 0 || PcValue.Size == 0)
    return false;
  if (MaskBits == 0 || MaskBits > 64)
    return false;
  NdVar PcIndex;
  const LowOp *PcIndexUse = nullptr;
  NdVar LoadIndex;
  const LowOp *LoadIndexUse = nullptr;
  bool NeedIndexEqualityProof = false;
  if (Blend.Opcode == NdOp::SELECT || Img.Arch == Arch::ARM ||
      Img.Arch == Arch::X86 || Img.Arch == Arch::AArch64) {
    // The bit test and byte load must use the same index. A mask may strip
    // bits only when it preserves every offset inside the sized data object.
    if (ByteIndexFrom < 0)
      return false;
    const int PcDef = peelCopyZext(PcValue, PcFrom).second;
    uint64_t RequiredMask = 1;
    while (RequiredMask < ProgSize)
      RequiredMask <<= 1;
    --RequiredMask;
    if (PcDef >= 0 && Ops[PcDef].Opcode == NdOp::INT_AND &&
        Ops[PcDef].NumInputs >= 2) {
      for (int Side = 0; Side < 2; ++Side) {
        const auto IndexMask =
            asPatternConst(Ops[PcDef].Inputs[Side], PcDef - 1);
        if (!IndexMask || ((*IndexMask & RequiredMask) != RequiredMask))
          continue;
        IndexMaskInput = Ops[PcDef].Inputs[Side];
        IndexMaskUse = &Ops[PcDef];
        IndexMaskValue = *IndexMask;
        PcValue = Ops[PcDef].Inputs[1 - Side];
        PcFrom = PcDef - 1;
        break;
      }
    }
    PcIndex = peelCopyZext(PcValue, PcFrom).first;
    LoadIndex = peelCopyZext(ByteIndex, ByteIndexFrom).first;
    if (!PcIndex.isReg() && !PcIndex.isTemp())
      return false;
    const int PcIndexDef = reachingDefIdx(Ops, PcFrom, PcIndex);
    const int LoadIndexDef = reachingDefIdx(Ops, ByteIndexFrom, LoadIndex);
    if (!same(PcIndex, LoadIndex) || PcIndexDef != LoadIndexDef) {
      // A compiler may copy the byte-program index before the load, then use
      // its original register for the bit test. Compare the exact values at
      // both uses; lexical register identity is only a fast-path certificate.
      if (PcFrom + 1 < 0 || PcFrom + 1 >= static_cast<int>(Ops.size()) ||
          ByteIndexFrom + 1 < 0 ||
          ByteIndexFrom + 1 >= static_cast<int>(Ops.size()))
        return false;
      // Query the actual operands, not their peeled aliases: the peel may
      // cross a zero extension and leave a narrower value that was never
      // itself an operand of either use.
      PcIndex = PcValue;
      LoadIndex = ByteIndex;
      PcIndexUse = &Ops[PcFrom + 1];
      LoadIndexUse = &Ops[ByteIndexFrom + 1];
      NeedIndexEqualityProof = true;
    }
  }
  const bool PredicateTrueWhenBitSet =
      (Compare->Opcode == NdOp::INT_NOTEQUAL) != PredicateNegated;
  const bool ConstantWhenBitSet =
      ConstantWhenPredicateTrue == PredicateTrueWhenBitSet;
  for (uint64_t Pc = 0; Pc < ProgSize; ++Pc) {
    const uint8_t *Bytes = Img.readVA(*ProgBase + Pc, 1);
    if (!Bytes)
      return false;
    const uint64_t Op = Bytes[0];
    const bool BitSet = Pc < MaskBits && ((*Mask >> Pc) & 1ull) != 0;
    const uint64_t Effective = BitSet == ConstantWhenBitSet ? K : Op;
    if (Effective >= Info.PhysicalCapacity) {
      return false;
    }
  }
  if (Img.Arch == Arch::ARM || Img.Arch == Arch::X86 || Img.Arch == Arch::X64 ||
      Img.Arch == Arch::AArch64) {
    if (!ConstantUse || !ProgBaseUse || !MaskUse || !OneUse)
      return false;
    std::vector<JumpTableValueQuery> Queries;
    auto requireValueAt = [&](NdVar Value, const LowOp &Use, uint64_t Expected,
                              bool IsDataAddress) {
      JumpTableValueQuery Query;
      Query.Candidate = Value;
      Query.UseAddr = Use.Addr;
      Query.UseSeq = Use.Seq;
      Query.Alternatives.push_back(
          {NdVar::cst(Expected, Value.Size), InvalidVA, -1, false});
      Query.Alternatives.push_back(
          {NdVar::scalar(Expected, Value.Size), InvalidVA, -1, false});
      if (IsDataAddress)
        Query.Alternatives.push_back(
            {NdVar::dataAddress(Expected, Value.Size, Expected), InvalidVA, -1,
             false});
      Query.FoldScalarConstantOps = true;
      Queries.push_back(std::move(Query));
    };
    requireValueAt(ConstantInput, *ConstantUse, K, false);
    requireValueAt(ProgBaseInput, *ProgBaseUse, *ProgBase, true);
    requireValueAt(MaskInput, *MaskUse, *Mask, false);
    requireValueAt(OneInput, *OneUse, 1, false);
    if (IndexMaskValue) {
      if (!IndexMaskUse)
        return false;
      requireValueAt(IndexMaskInput, *IndexMaskUse, *IndexMaskValue, false);
    }
    if (NeedIndexEqualityProof) {
      JumpTableValueQuery SameIndex;
      SameIndex.Candidate = PcIndex;
      SameIndex.UseAddr = PcIndexUse->Addr;
      SameIndex.UseSeq = PcIndexUse->Seq;
      SameIndex.AllowZeroExtension = true;
      SameIndex.Alternatives.push_back(
          {LoadIndex, LoadIndexUse->Addr, LoadIndexUse->Seq, false});
      Queries.push_back(std::move(SameIndex));
    }
    // Reading a sized byte program is safe only when the runtime index is
    // confined to that exact object, not merely when its bit-test sibling
    // uses the same register. A guard on the dispatch path may establish it,
    // and an index advanced around a loop has nothing else to bound it.
    if (ByteIndexFrom + 1 >= static_cast<int>(Ops.size()))
      return false;
    const LowOp &ByteIndexUse = Ops[ByteIndexFrom + 1];
    JumpTableValueQuery IndexBound;
    IndexBound.Candidate = ByteIndex;
    IndexBound.UseAddr = ByteIndexUse.Addr;
    IndexBound.UseSeq = ByteIndexUse.Seq;
    IndexBound.Relation = JumpTableValueRelation::UnsignedFeasibleSet;
    IndexBound.UnsignedUpperBound = ProgSize;
    Queries.push_back(std::move(IndexBound));
    bool Complete = false;
    const std::vector<bool> Matches =
        tableValuesMatchAtUses(Queries, &Complete);
    if (!Complete || Matches.size() != Queries.size() ||
        !std::all_of(Matches.begin(), Matches.end(),
                     [](bool Match) { return Match; }))
      return false;
  }

  Info.MaxEntries = Info.PhysicalCapacity;
  Info.IndexDomainAuthenticated = true;
  Info.AuthenticatedGuardBound = Info.PhysicalCapacity;
  Info.NormBase = 0;
  Info.NormShift = 0;
  Info.Stride = 1;
  return true;
}

} // namespace neverd
