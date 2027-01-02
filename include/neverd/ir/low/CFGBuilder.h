//===- CFGBuilder.h - Control-flow graph construction -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares CFGBuilder for single-function CFG construction via recursive
/// descent disassembly.  See FuncDetector.h for entry-point discovery.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_CFGBUILDER_H
#define NEVERD_IR_LOW_CFGBUILDER_H

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/CircleRange.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/MachineOutlinedRoutine.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseSet.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

class RegistrationCallCalleeIndex;

namespace libc {
class NoReturnTargetIndex;
class StackProbeIndex;
} // namespace libc

/// Decides whether an internal function never returns, for a direct call the
/// name list does not settle (InternalNoReturn.h implements the proof).
class NoReturnCalleeProver {
public:
  virtual ~NoReturnCalleeProver() = default;
  /// True when the function at \p Target is proved never to return, asked
  /// by a CFG build that itself runs \p Depth proofs deep.
  virtual bool neverReturns(va_t Target, unsigned Depth) const = 0;
  /// True when a check that does not lift the function at \p Target finds
  /// nothing in it that returns, so a call to it that no padding follows is
  /// still worth a proof.
  virtual bool mayNeverReturn(va_t Target) const {
    (void)Target;
    return false;
  }
};

/// Whether the function at \p Target never returns, so that a tail call into
/// it ends its path: what the user states, else the name list (\p Names may
/// be null), else \p Prover's proof at \p Depth where its screen finds the
/// function worth one.  A direct call applies the same order
/// (CFGBuilder::isNoReturnCall), with the padding a compiler leaves after a
/// call it knew never returns as a further reason to try the proof.
bool calleeNeverReturns(const BinaryImage &Img, va_t Target,
                        const libc::NoReturnTargetIndex *Names,
                        const NoReturnCalleeProver *Prover, unsigned Depth);

namespace detail {
struct ResolverGraphCacheTestAccess;
class ResolverPrefixCache;
struct RegistrationFrameQueryTestAccess;
struct X87CallGraphCacheTestAccess;
struct NoReturnProofTestAccess;
struct AnalysisRecoveryTestAccess;
using JumpTableProofPoint = std::pair<va_t, int>;
using JumpTableProofLocation = std::pair<int, int>;
using I386GOTOFFAmbiguityReplayKey = std::tuple<va_t, va_t, int, int, va_t>;
/// Stage-local root-cache identity.  Consumer audits exclude the current
/// branch's own frozen proposal, so sibling candidates sharing every other
/// dimension must still receive distinct root sets.
using I386GOTOFFProposalRootCacheKey = std::tuple<va_t, va_t, uint32_t, bool>;

constexpr I386GOTOFFProposalRootCacheKey
makeI386GOTOFFProposalRootCacheKey(va_t CandidateAddr, va_t TableBase,
                                   uint32_t ProofRank, bool ConsumerAudit) {
  return std::make_tuple(CandidateAddr, TableBase, ProofRank, ConsumerAudit);
}

/// A provisional relative edge is immutable evidence only for a distinct
/// consumer at a strictly higher least-fixed-point dependency rank.  Equal or
/// higher-rank proposals would make the proof circular rather than closing a
/// previously established CFG fact.
constexpr bool canBorrowProvisionalRelativeEdge(va_t CandidateAddr,
                                                uint32_t CandidateProofRank,
                                                va_t ProposalAddr,
                                                uint32_t ProposalProofRank) {
  return CandidateAddr != ProposalAddr &&
         ProposalProofRank < CandidateProofRank;
}

struct ProvisionalRelativeRuntimeCertificateShape {
  va_t BranchAddr = InvalidVA;
  JumpTableStorageRange Storage;
  va_t TargetAnchor = InvalidVA;
  uint32_t EntryScale = 0;
  bool IsSigned = false;
};

enum class ProvisionalRelativeRuntimeCertificateMatch : uint8_t {
  NotApplicable,
  Malformed,
  Match,
};

/// A borrowed runtime certificate is immutable-graph evidence from another
/// producer.  Only an actual match creates the dependency, and every such
/// dependency must survive into complete-CFG replay metadata.
constexpr bool provisionalRelativeRuntimeCertificateRequiresCompleteCFGReplay(
    ProvisionalRelativeRuntimeCertificateMatch Match) {
  return Match == ProvisionalRelativeRuntimeCertificateMatch::Match;
}

/// Conservative fixed-work charges for provisional relative proposal and
/// runtime-certificate comparisons.  Variable target-vector passes and
/// ordered-container lookups are charged separately at their call sites.
inline constexpr size_t kProvisionalRelativeProposalFixedComparisonWork = 19;
inline constexpr size_t kStableRelativeRuntimeCertificateFixedWork = 17;
inline constexpr size_t kSiblingRelativeRuntimeCertificateFixedWork = 37;
inline constexpr size_t kSiblingRelativeRuntimeCertificateTargetPasses = 2;
inline constexpr size_t kStrongJumpTableLoadRoleComparisonWork = 9;
inline constexpr size_t kStrongJumpTableProposalFixedComparisonWork = 9;
inline constexpr size_t kPriorOccurrenceCertificateFixedComparisonWork = 13;
inline constexpr size_t kTargetRoleCertificateFixedComparisonWork = 19;
inline constexpr size_t kDefaultAddressSpaceLoadFixedComparisonWork = 3;

constexpr bool addLinearComparisonWork(size_t &Total, size_t Count,
                                       size_t PerElement) {
  const size_t Max = std::numeric_limits<size_t>::max();
  if (Count != 0 && PerElement > Max / Count)
    return false;
  const size_t Product = Count * PerElement;
  if (Product > Max - Total)
    return false;
  Total += Product;
  return true;
}

constexpr std::optional<size_t>
strongJumpTableLoadRoleVectorComparisonWork(size_t LeftCount,
                                            size_t RightCount) {
  size_t Work = 1; // vector size
  if (!addLinearComparisonWork(Work, std::max(LeftCount, RightCount),
                               kStrongJumpTableLoadRoleComparisonWork))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
strongJumpTableLoadRoleScanComparisonWork(size_t Count) {
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, Count,
                               kStrongJumpTableLoadRoleComparisonWork))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t> strongJumpTableProposalComparisonWork(
    size_t LeftStorageCount, size_t RightStorageCount, size_t LeftRoleCount,
    size_t RightRoleCount, size_t LeftRelocationCount,
    size_t RightRelocationCount) {
  size_t Work = kStrongJumpTableProposalFixedComparisonWork;
  if (!addLinearComparisonWork(Work,
                               std::max(LeftStorageCount, RightStorageCount),
                               /*PerElement=*/4) ||
      !addLinearComparisonWork(Work, std::max(LeftRoleCount, RightRoleCount),
                               kStrongJumpTableLoadRoleComparisonWork) ||
      !addLinearComparisonWork(
          Work, std::max(LeftRelocationCount, RightRelocationCount),
          /*PerElement=*/1))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t> provisionalRelativeProposalComparisonWork(
    size_t LeftRoleCount, size_t RightRoleCount, size_t LeftTargetCount,
    size_t RightTargetCount) {
  size_t Work = kProvisionalRelativeProposalFixedComparisonWork;
  if (!addLinearComparisonWork(Work, std::max(LeftRoleCount, RightRoleCount),
                               kStrongJumpTableLoadRoleComparisonWork) ||
      !addLinearComparisonWork(Work,
                               std::max(LeftTargetCount, RightTargetCount),
                               /*PerElement=*/1))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
priorOccurrenceCertificateComparisonWork(size_t StorageCount,
                                         size_t RoleCount) {
  size_t Work = kPriorOccurrenceCertificateFixedComparisonWork;
  if (!addLinearComparisonWork(Work, StorageCount, /*PerElement=*/7) ||
      !addLinearComparisonWork(Work, RoleCount,
                               kStrongJumpTableLoadRoleComparisonWork))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
siblingStorageIdentityComparisonWork(size_t LeftStorageCount,
                                     size_t RightStorageCount) {
  size_t Work = 8;
  if (!addLinearComparisonWork(Work,
                               std::max(LeftStorageCount, RightStorageCount),
                               /*PerElement=*/4))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
disjointStorageRangeComparisonWork(size_t LeftStorageCount,
                                   size_t RightStorageCount) {
  const size_t Max = std::numeric_limits<size_t>::max();
  if (LeftStorageCount != 0 && RightStorageCount > Max / LeftStorageCount)
    return std::nullopt;
  size_t Work = 3;
  if (!addLinearComparisonWork(Work, LeftStorageCount * RightStorageCount,
                               /*PerElement=*/14))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
preciseGuardKeyComparisonWork(size_t LeftAlternativeCount,
                              size_t RightAlternativeCount,
                              size_t LeftRootCount, size_t RightRootCount) {
  size_t Work = 15;
  if (!addLinearComparisonWork(
          Work, std::max(LeftAlternativeCount, RightAlternativeCount),
          /*PerElement=*/8) ||
      !addLinearComparisonWork(Work, std::max(LeftRootCount, RightRootCount),
                               /*PerElement=*/1))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t> proofRootSetComparisonWork(size_t LeftCount,
                                                           size_t RightCount) {
  size_t Work = 1; // set size
  if (!addLinearComparisonWork(Work, std::max(LeftCount, RightCount),
                               /*PerElement=*/1))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
indexExtensionComparisonWork(size_t OccurrenceCount) {
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, OccurrenceCount, /*PerElement=*/2))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
decoupledRelayTargetLoadComparisonWork(size_t TargetLoadCount) {
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, TargetLoadCount, /*PerElement=*/2))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
storageOwnershipComparisonWork(size_t StorageRangeCount) {
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, StorageRangeCount, /*PerElement=*/10))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
authenticatedStorageConsumerComparisonWork(size_t ConsumerCount) {
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, ConsumerCount, /*PerElement=*/8))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
storageEndComparisonWork(size_t StorageRangeCount) {
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, StorageRangeCount, /*PerElement=*/9))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
defaultAddressSpaceLoadComparisonWork(size_t OperationCount) {
  size_t Work = kDefaultAddressSpaceLoadFixedComparisonWork;
  if (!addLinearComparisonWork(Work, OperationCount, /*PerElement=*/8))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
orderedProposalMapMergeComparisonWork(size_t LeftCount, size_t RightCount) {
  const size_t Max = std::numeric_limits<size_t>::max();
  if (RightCount > Max - LeftCount)
    return std::nullopt;
  size_t Work = 1; // map size
  if (!addLinearComparisonWork(Work, LeftCount + RightCount,
                               /*PerElement=*/3))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
physicalCodePointerSlotScanWork(size_t StorageRangeCount,
                                size_t PhysicalSlotCount,
                                size_t RelocationLookupWork) {
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, StorageRangeCount, /*PerElement=*/4) ||
      RelocationLookupWork > std::numeric_limits<size_t>::max() - 2 ||
      !addLinearComparisonWork(Work, PhysicalSlotCount,
                               RelocationLookupWork + 2))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
staticSourceRelocationComparisonWork(size_t InitializerCount,
                                     size_t StaticSourceCount) {
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, InitializerCount, /*PerElement=*/8) ||
      !addLinearComparisonWork(Work, StaticSourceCount, /*PerElement=*/7))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t> staticSourceLowOccurrenceComparisonWork(
    size_t InitializerCount, size_t StaticSourceCount, size_t InputCount) {
  const size_t Max = std::numeric_limits<size_t>::max();
  if (InputCount > (Max - 13) / 5)
    return std::nullopt;
  const size_t InitializerWork = std::max<size_t>(18, 13 + 5 * InputCount);
  const size_t SourceWork = std::max<size_t>(17, 12 + 5 * InputCount);
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, InitializerCount, InitializerWork) ||
      !addLinearComparisonWork(Work, StaticSourceCount, SourceWork))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
relocationAllowlistRefinementWork(size_t AllowlistCount,
                                  size_t DirectReadLookupWork) {
  const size_t Max = std::numeric_limits<size_t>::max();
  if (DirectReadLookupWork > (Max - 3) / 2)
    return std::nullopt;
  size_t Work = 1; // final vector-size equality
  if (!addLinearComparisonWork(Work, AllowlistCount,
                               3 + 2 * DirectReadLookupWork))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t> scalarVectorComparisonWork(size_t LeftCount,
                                                           size_t RightCount) {
  size_t Work = 1; // vector size
  if (!addLinearComparisonWork(Work, std::max(LeftCount, RightCount),
                               /*PerElement=*/1))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
denseSlotIndexComparisonWork(size_t SlotCount, size_t FixedWork = 1) {
  size_t Work = FixedWork;
  if (!addLinearComparisonWork(Work, SlotCount, /*PerElement=*/1))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
maskDomainComparisonWork(size_t LeftCoordinateCount,
                         size_t RightCoordinateCount, size_t LeftWitnessCount,
                         size_t RightWitnessCount) {
  size_t Work = 2; // both vector sizes
  if (!addLinearComparisonWork(
          Work, std::max(LeftCoordinateCount, RightCoordinateCount),
          /*PerElement=*/1) ||
      !addLinearComparisonWork(Work,
                               std::max(LeftWitnessCount, RightWitnessCount),
                               /*PerElement=*/22))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
maskSuppressionSlotMaterializationWork(size_t RuntimeSlotCount,
                                       size_t RelocationLookupWork,
                                       size_t ProtectedLookupWork) {
  const size_t Max = std::numeric_limits<size_t>::max();
  if (RelocationLookupWork > Max - 4 ||
      ProtectedLookupWork > Max - (4 + RelocationLookupWork))
    return std::nullopt;
  size_t Work = 1; // destination-vector lifetime
  if (!addLinearComparisonWork(Work, RuntimeSlotCount,
                               4 + RelocationLookupWork + ProtectedLookupWork))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t> denseSuppressionSlotMaterializationWork(
    size_t RuntimeSlotCount, size_t SegmentCount, size_t SectionCount,
    size_t RelocationLookupWork, size_t ProtectedLookupWork) {
  const size_t Max = std::numeric_limits<size_t>::max();
  size_t PerSlot = 20;
  if (!addLinearComparisonWork(PerSlot, SegmentCount, /*PerElement=*/6) ||
      !addLinearComparisonWork(PerSlot, SectionCount, /*PerElement=*/8) ||
      RelocationLookupWork > Max - PerSlot ||
      ProtectedLookupWork > Max - (PerSlot + RelocationLookupWork))
    return std::nullopt;
  PerSlot += RelocationLookupWork + ProtectedLookupWork;
  size_t Work = 2; // both destination-vector lifetimes
  if (!addLinearComparisonWork(Work, RuntimeSlotCount, PerSlot))
    return std::nullopt;
  return Work;
}

constexpr std::optional<size_t>
protectedRelocationFilterWork(size_t SlotCount, size_t ProtectedLookupWork) {
  if (ProtectedLookupWork == std::numeric_limits<size_t>::max())
    return std::nullopt;
  size_t Work = 0;
  if (!addLinearComparisonWork(Work, SlotCount, ProtectedLookupWork + 1))
    return std::nullopt;
  return Work;
}

constexpr size_t orderedContainerLookupWork(size_t Count) {
  size_t Work = 1;
  for (size_t N = Count; N > 1; N = N / 2 + N % 2)
    ++Work;
  return Work;
}

constexpr std::optional<size_t> jumpTableProofRootConstructionWork(
    size_t PersistentRootCount, size_t PriorProposalCount,
    size_t StorageRangeCount, size_t ExplicitTargetCount,
    size_t SuppressibleSlotCount, size_t ProtectedSlotCount,
    size_t SegmentCount, size_t CodePointerRelocationCount,
    size_t RelocationTargetCount, size_t RelocationSourceCount,
    size_t DurableRootCount) {
  const size_t Max = std::numeric_limits<size_t>::max();
  if (SuppressibleSlotCount > Max - ExplicitTargetCount)
    return std::nullopt;
  const size_t CandidateTargetCount =
      ExplicitTargetCount + SuppressibleSlotCount;
  const size_t RootLookup = orderedContainerLookupWork(PersistentRootCount);
  const size_t CandidateTargetLookup =
      orderedContainerLookupWork(CandidateTargetCount);
  const size_t SuppressibleLookup =
      orderedContainerLookupWork(SuppressibleSlotCount);
  const size_t CodePointerLookup =
      orderedContainerLookupWork(CodePointerRelocationCount);
  const size_t DurableRootLookup = orderedContainerLookupWork(DurableRootCount);

  size_t Work = 24; // fixed wrapper/helper early-exit and shape checks
  if (!addLinearComparisonWork(Work, PriorProposalCount,
                               /*PerElement=*/4) ||
      RootLookup > Max - 2 ||
      !addLinearComparisonWork(Work, PersistentRootCount, RootLookup + 2) ||
      !addLinearComparisonWork(Work, StorageRangeCount, /*PerElement=*/2) ||
      CandidateTargetLookup > Max - 2 ||
      !addLinearComparisonWork(Work, ExplicitTargetCount,
                               CandidateTargetLookup + 2) ||
      SuppressibleLookup > Max - 2 ||
      !addLinearComparisonWork(Work, SuppressibleSlotCount,
                               SuppressibleLookup + 2) ||
      SuppressibleLookup == Max ||
      !addLinearComparisonWork(Work, ProtectedSlotCount,
                               SuppressibleLookup + 1))
    return std::nullopt;

  // Each allowed slot replays relocation membership, whole-slot ownership,
  // loader read inventory, normalization, and ordered target insertion.
  size_t PerSlot = 8;
  if (CodePointerLookup > Max - PerSlot)
    return std::nullopt;
  PerSlot += CodePointerLookup;
  if (!addLinearComparisonWork(PerSlot, SegmentCount, /*PerElement=*/2) ||
      PerSlot > Max - 3)
    return std::nullopt;
  PerSlot += 3;
  if (!addLinearComparisonWork(PerSlot, StorageRangeCount,
                               /*PerElement=*/6) ||
      CandidateTargetLookup > Max - 2 ||
      CandidateTargetLookup + 2 > Max - PerSlot)
    return std::nullopt;
  PerSlot += CandidateTargetLookup + 2;
  if (!addLinearComparisonWork(Work, SuppressibleSlotCount, PerSlot))
    return std::nullopt;

  size_t PerTarget = 4;
  if (DurableRootLookup > Max - PerTarget)
    return std::nullopt;
  PerTarget += DurableRootLookup;
  if (CandidateTargetLookup > Max - PerTarget)
    return std::nullopt;
  PerTarget += CandidateTargetLookup;
  if (RootLookup > Max - PerTarget)
    return std::nullopt;
  PerTarget += RootLookup;
  if (!addLinearComparisonWork(Work, RelocationTargetCount, PerTarget))
    return std::nullopt;

  size_t PerSource = 1;
  if (SuppressibleLookup > Max - PerSource)
    return std::nullopt;
  PerSource += SuppressibleLookup;
  if (!addLinearComparisonWork(PerSource, StorageRangeCount,
                               /*PerElement=*/6) ||
      !addLinearComparisonWork(Work, RelocationSourceCount, PerSource))
    return std::nullopt;
  return Work;
}

constexpr bool comparisonWorkFitsBudget(std::optional<size_t> Work,
                                        size_t Budget) {
  return Work && *Work <= Budget;
}

inline bool isCompleteRelativeRuntimeCertificatePayload(
    const JumpTableStorageRange &RuntimeRange, llvm::ArrayRef<va_t> Targets) {
  return RuntimeRange.EntrySize != 0 &&
         RuntimeRange.EntryStride >= RuntimeRange.EntrySize &&
         RuntimeRange.PhysicalSlotCount >= limits::kMinJumpTableEntries &&
         RuntimeRange.PhysicalSlotCount <= limits::kMaxJumpTableEntries &&
         RuntimeRange.PhysicalSlotCount == Targets.size() &&
         RuntimeRange.storageEnd().has_value();
}

inline bool isDenseRelativeRuntimeCertificatePayload(
    const JumpTableStorageRange &RuntimeRange,
    llvm::ArrayRef<uint32_t> RuntimeSlotIndices, llvm::ArrayRef<va_t> Targets) {
  if (!isCompleteRelativeRuntimeCertificatePayload(RuntimeRange, Targets) ||
      RuntimeSlotIndices.size() != Targets.size())
    return false;
  for (size_t I = 0; I < RuntimeSlotIndices.size(); ++I)
    if (RuntimeSlotIndices[I] != I)
      return false;
  return true;
}

/// Classify a prior complete-runtime certificate for one distinct sibling.
/// Storage.PhysicalSlotCount is intentionally excluded from the shape: edge-
/// only templates carry no physical capacity, and the exact runtime range is
/// checked independently below.
inline ProvisionalRelativeRuntimeCertificateMatch
matchProvisionalRelativeRuntimeCertificate(
    const ProvisionalRelativeRuntimeCertificateShape &Candidate,
    const ProvisionalRelativeRuntimeCertificateShape &Proposal,
    const JumpTableStorageRange *RuntimeRange, llvm::ArrayRef<va_t> Targets) {
  if (Candidate.BranchAddr == Proposal.BranchAddr || !RuntimeRange)
    return ProvisionalRelativeRuntimeCertificateMatch::NotApplicable;
  if (Candidate.Storage.BaseAddr != Proposal.Storage.BaseAddr ||
      Candidate.Storage.EntrySize != Proposal.Storage.EntrySize ||
      Candidate.Storage.EntryStride != Proposal.Storage.EntryStride ||
      Candidate.TargetAnchor != Proposal.TargetAnchor ||
      Candidate.EntryScale != Proposal.EntryScale ||
      Candidate.IsSigned != Proposal.IsSigned)
    return ProvisionalRelativeRuntimeCertificateMatch::NotApplicable;
  if (RuntimeRange->BaseAddr != Candidate.Storage.BaseAddr ||
      RuntimeRange->EntrySize != Candidate.Storage.EntrySize ||
      RuntimeRange->EntryStride != Candidate.Storage.EntryStride ||
      !isCompleteRelativeRuntimeCertificatePayload(*RuntimeRange, Targets))
    return ProvisionalRelativeRuntimeCertificateMatch::Malformed;
  return ProvisionalRelativeRuntimeCertificateMatch::Match;
}

inline bool sameProvisionalRelativeRuntimeCertificatePayload(
    const JumpTableStorageRange &LeftRange, llvm::ArrayRef<va_t> LeftTargets,
    const JumpTableStorageRange &RightRange,
    llvm::ArrayRef<va_t> RightTargets) {
  return LeftRange == RightRange && LeftTargets.size() == RightTargets.size() &&
         std::equal(LeftTargets.begin(), LeftTargets.end(),
                    RightTargets.begin());
}

/// A complete-range proposal is durable only while its producer has already
/// published the exact same ordinary CFG edges.  It remains separate from
/// physical ownership, strong-role arbitration, and relocation suppression.
inline bool isStableProvisionalRelativeRuntimeCertificate(
    const JumpTableStorageRange *RuntimeRange,
    llvm::ArrayRef<va_t> CertifiedTargets,
    llvm::ArrayRef<va_t> PublishedTargets) {
  return RuntimeRange && !PublishedTargets.empty() &&
         isCompleteRelativeRuntimeCertificatePayload(*RuntimeRange,
                                                     CertifiedTargets) &&
         CertifiedTargets.size() == PublishedTargets.size() &&
         std::equal(CertifiedTargets.begin(), CertifiedTargets.end(),
                    PublishedTargets.begin());
}

/// Record one exact LowIR occurrence point.  A second operation carrying the
/// same (address, sequence) key permanently makes the point ambiguous; callers
/// must not let map insertion order choose which operation an exact proof sees.
bool recordUniqueJumpTableProofPoint(
    std::map<JumpTableProofPoint, JumpTableProofLocation> &UniquePoints,
    std::set<JumpTableProofPoint> &AmbiguousPoints, JumpTableProofPoint Point,
    JumpTableProofLocation Location);

/// Retire exact stable-graph query identities, or every pending identity for a
/// branch whose final stable graph published a validated jump table.  The
/// caller owns budget preflight for all ordered lookups and erases; keeping
/// this operation shared with focused tests prevents provisional publication
/// from accidentally retiring persistent ambiguity evidence.
void retireReplayedI386GOTPCAmbiguities(
    std::set<I386GOTOFFAmbiguityReplayKey> &Pending,
    const std::set<I386GOTOFFAmbiguityReplayKey> &Replayed,
    const std::set<va_t> *SafelyPublishedBranches = nullptr);

using SuppressionOwnerReachabilityQuery =
    std::function<std::set<va_t>(const std::set<va_t> &)>;

/// Revoke table-root suppression authority until every remaining owner is
/// reachable in the graph produced with that exact authority set.  The
/// sequence is decreasing; an adversarial chain that exceeds MaxRounds loses
/// all authority and receives one final empty-owner query so callers publish a
/// fail-closed graph rather than stale suppression.
std::set<va_t> refineRelocationRootSuppressionOwners(
    std::set<va_t> Owners, const SuppressionOwnerReachabilityQuery &Query,
    size_t MaxRounds = ::neverd::limits::ir::kCFGBuilderMaxRounds);

/// Merge every cached source slot for the requested roots.  The cache is
/// sorted by (root, slot); equal roots deliberately retain all slots so one
/// owned table entry cannot hide an independent relocation with the same
/// numeric S+A coordinate.
void mergeRelativeRelocationRootSources(
    const std::vector<std::pair<va_t, va_t>> &SortedSources,
    const std::set<va_t> &Roots, std::map<va_t, std::set<va_t>> &RootSources);

/// Absolute relocation bytes and checked runtime pointer roles for one
/// unchanged image operation. All aliases remain distinct; current-function
/// ownership is checked by each CFG build.
class AbsoluteRelocationRootIndex {
public:
  explicit AbsoluteRelocationRootIndex(const BinaryImage &Image);
  bool ownsImage(const BinaryImage &Other) const { return Image == &Other; }

  /// Merge sources strictly between Begin and End. A different image returns
  /// false without changing RootSources, so the caller can scan live input.
  bool collectSources(const BinaryImage &Image, va_t Begin, va_t End,
                      std::map<va_t, std::set<va_t>> &RootSources) const;

  /// As above, excluding exact loader-checked runtime-only source fields.
  /// Independent aliases to the same target retain their ordinary role.
  bool
  collectOrdinarySources(const BinaryImage &Image, va_t Begin, va_t End,
                         std::map<va_t, std::set<va_t>> &RootSources) const;

private:
  bool collectSources(const BinaryImage &Image, va_t Begin, va_t End,
                      std::map<va_t, std::set<va_t>> &RootSources,
                      bool OrdinaryOnly) const;

  const BinaryImage *Image;
  std::vector<std::pair<va_t, va_t>> Sources;
  struct RuntimeRoleCache;
  std::shared_ptr<RuntimeRoleCache> RuntimeRoles;
};
} // namespace detail

class X87CallEffectIndex;
class X87CallGraphCache;
struct CallRegisterBody;
/// Share bounded immutable x87 graph facts during one unchanged-image
/// operation, including explicit projection exclusions of complete CFGs.
/// Replace the cache when image bytes/metadata or borrowed analysis indexes
/// change.
/// Registered callback owners (including a target index's name resolver) must
/// not directly or indirectly wait for x87 graph construction in any cache on
/// another thread during a CFG build. Waiting requires each nonnull callback
/// owner to match its exact registered identity. Unregistered callbacks retain
/// independent, nonwaiting construction. Synchronous nested graph construction
/// never waits on another cache.
std::shared_ptr<X87CallGraphCache> createX87CallGraphCache();
std::shared_ptr<X87CallGraphCache> createX87CallGraphCache(
    const NoReturnCalleeProver *NonReentrantProver,
    const libc::NoReturnTargetIndex *NonReentrantTargets = nullptr);
/// Additionally retain up to 32 MiB of machine bodies and function metadata.
/// This is opt-in: ordinary x87 users keep the compact graph-only cache.
std::shared_ptr<X87CallGraphCache>
createX87CallGraphCache(const NoReturnCalleeProver *NonReentrantProver,
                        const libc::NoReturnTargetIndex *NonReentrantTargets,
                        bool RetainCallRegisterBodies);
/// The least recently used graphs and bodies leave the cache beyond these
/// bounds; the defaults are the bounds of the caches above.
struct X87CallGraphCacheLimits {
  /// Graphs, and separately bodies, retained.
  size_t Entries = 128;
  size_t GraphBytes = 8 * 1024 * 1024;
  size_t BodyBytes = 32 * 1024 * 1024;
};
/// ImmutableEntries names an entry inventory whose owner never changes it
/// while the cache lives.  A request that borrows that inventory matches a
/// context frozen from it by identity, without comparing every entry.
/// DeclaredFloatingImports is an owned immutable snapshot of ordinary i386
/// header return widths. It adds no callbacks or borrowed lifetime to proofs.
std::shared_ptr<X87CallGraphCache> createX87CallGraphCache(
    const NoReturnCalleeProver *NonReentrantProver,
    const libc::NoReturnTargetIndex *NonReentrantTargets,
    bool RetainCallRegisterBodies, const X87CallGraphCacheLimits &Limits,
    const std::set<va_t> *ImmutableEntries = nullptr,
    std::map<std::string, uint16_t> DeclaredFloatingImports = {});

class CFGBuilder {
  friend class X87CallEffectIndex;
  friend class X87CallGraphCache;
  friend class InternalNoReturnIndex;

public:
  /// Opt in to bounded PE32 display recovery. Results carry AnalysisOnly;
  /// integer-frame proofs and default builders never consume these guesses.
  void setAnalysisRecoveryEnabled(bool Enabled) {
    AnalysisRecoveryEnabled = Enabled;
  }
  /// Build CFG for a single function starting at EntryAddr.
  LowFunc build(const BinaryImage &Img, Decoder &Dec, va_t EntryAddr,
                const std::string &FuncName = "");
  /// Build a callee CFG for a proof about the integer frame, such as a PE32
  /// registration ABI proof. The x87 stack keeps its decoded form, so the
  /// build starts no floating call-effect proofs. Never emit the result as
  /// the function's body.
  LowFunc buildIntegerFrameProof(const BinaryImage &Img, Decoder &Dec,
                                 va_t EntryAddr, const std::string &FuncName);

  /// Build only the evidence needed to recover an omitted callee's signature.
  /// Win64 wrappers without local x87 use need no context transport for this
  /// read. Local state consumers and other ABIs keep ordinary normalization.
  /// Never emit this signature-only projection as a function definition.
  LowFunc buildCallSignatureProof(const BinaryImage &Img, Decoder &Dec,
                                  va_t EntryAddr, const std::string &FuncName);

  /// Reuse only the inputs to an ordinary x64 call-register summary, under
  /// these exact immutable-image indexes and default CFG proof limits.
  /// No-return decisions are replayed at depth zero and every skipped x87
  /// normalization must be proved to make no change. Null requests the usual
  /// independent build. This cannot supply a normalized/output LowFunc.
  /// What warmCallGraphs left in its cache.
  struct CallGraphWarmup {
    /// The functions whose bodies the cache holds for later builds.
    size_t Retained = 0;
    /// The cache refused a graph or body it could hold only by evicting one.
    bool Full = false;
  };
  /// Builds into \p Cache the raw graphs and bodies of \p Functions that the
  /// call proofs of a build configured with these indexes would build on
  /// demand, with at most \p MaxThreads builders at once, and without
  /// evicting anything the cache holds.  It also keeps whether a retained
  /// body's call to each of them refuses that body, as cachedCallRegisterBody
  /// asks.  Later builds read them instead; their results are unchanged.
  static CallGraphWarmup warmCallGraphs(
      const std::shared_ptr<X87CallGraphCache> &Cache, const BinaryImage &Img,
      llvm::ArrayRef<va_t> Functions, const std::set<va_t> *Entries,
      const libc::NoReturnTargetIndex *NoReturnTargets,
      const NoReturnCalleeProver *NoReturnCallees,
      const detail::AbsoluteRelocationRootIndex *RelocationRoots,
      const ExecutableCodeOwnerIndex *CodeOwners, unsigned MaxThreads);
  static std::shared_ptr<const CallRegisterBody> cachedCallRegisterBody(
      const std::shared_ptr<X87CallGraphCache> &Cache, const BinaryImage &Img,
      va_t Entry, const std::set<va_t> *Entries,
      const libc::NoReturnTargetIndex *NoReturnTargets,
      const NoReturnCalleeProver *NoReturnCallees,
      const detail::AbsoluteRelocationRootIndex *RelocationRoots,
      const ExecutableCodeOwnerIndex *CodeOwners);

  /// Reconstruct a complete default x64 CFG from retained machine facts after
  /// the same no-return and normalization checks as cachedCallRegisterBody.
  /// All CFG metadata is preserved; exception records are copied from the
  /// unchanged image, which must outlive the cache. The result is independently
  /// owned. A miss requires the ordinary build. This is only for initial,
  /// default-policy construction: protected tables, continuation roots, test
  /// budgets and other nondefault settings still require their own build.
  static std::optional<LowFunc> cachedDefaultFunction(
      const std::shared_ptr<X87CallGraphCache> &Cache, const BinaryImage &Img,
      va_t Entry, const std::string &Name, const std::set<va_t> *Entries,
      const libc::NoReturnTargetIndex *NoReturnTargets,
      const NoReturnCalleeProver *NoReturnCallees,
      const detail::AbsoluteRelocationRootIndex *RelocationRoots,
      const ExecutableCodeOwnerIndex *CodeOwners);

  /// A build without the x87 stack fixup (buildDeferringX87).
  struct DeferredX87Build {
    LowFunc Func;
    /// Whether Func holds no x87 or MMX operation and no instruction that
    /// moves TOP (recordSkippedFpuFixup).  Unlike a retained body, it may be
    /// an incomplete lift: it was built at the ordinary build's depth, and
    /// the fixup reads nothing of a lift's completeness.
    bool FixupFree = false;
    /// The functions Func calls, each of which the fixup would ask about.
    std::set<va_t> Calls;
  };
  /// Builds \p Entry without the x87 stack fixup, configured as the x87
  /// call graph of a callee is built (X87CallEffectIndex::graph) but at the
  /// no-return depth of the ordinary build, and publishes into \p Cache the
  /// graph of the result for the ordinary builds that ask about \p Entry as
  /// a callee.  That graph is their own one level deeper while the prover
  /// answers each question the build asked as it did.  Such a build asks no
  /// call graph about its own callees, so the functions of a batch built so
  /// first do not lift one another while they run.  On x64 alone, where the
  /// fixup is the only part of a build SkipX87StackFixup changes, and with a
  /// cache that keeps no call-register bodies, which callee graph builds
  /// would supply; nullopt otherwise.  As for cachedDefaultFunction, the result
  /// stands in for an ordinary build of initial, default-policy construction
  /// only, and only where deferredBuildStandsIn says so.
  static std::optional<DeferredX87Build>
  buildDeferringX87(const std::shared_ptr<X87CallGraphCache> &Cache,
                    const BinaryImage &Img, Decoder &Dec, va_t Entry,
                    const std::string &Name, const std::set<va_t> *Entries,
                    const libc::NoReturnTargetIndex *NoReturnTargets,
                    const NoReturnCalleeProver *NoReturnCallees,
                    const detail::AbsoluteRelocationRootIndex *RelocationRoots,
                    const ExecutableCodeOwnerIndex *CodeOwners);
  /// Whether \p Build is the ordinary build of its function, because the
  /// fixup would change nothing in it: the checks cachedDefaultFunction makes
  /// of a retained body, whose depth is the ordinary build's here already.
  /// The call graphs these checks read are the ones the batch's deferred
  /// builds published.
  static bool deferredBuildStandsIn(
      const std::shared_ptr<X87CallGraphCache> &Cache, const BinaryImage &Img,
      const DeferredX87Build &Build, const std::set<va_t> *Entries,
      const libc::NoReturnTargetIndex *NoReturnTargets,
      const NoReturnCalleeProver *NoReturnCallees,
      const detail::AbsoluteRelocationRootIndex *RelocationRoots,
      const ExecutableCodeOwnerIndex *CodeOwners);
  /// Unit-test-only: the call graph builds \p Cache admitted, the ones it led
  /// and the ones it did not lead alike; each lifted its function.
  static size_t
  x87CallGraphBuildsForTesting(const std::shared_ptr<X87CallGraphCache> &Cache);

  size_t relativeRelocationRootSourceCacheBuildCountForTesting() const {
    return RelativeRelocationRootSourceCacheBuildCountForTesting;
  }
  size_t relativeRelocationRootSourceCacheLookupCountForTesting() const {
    return RelativeRelocationRootSourceCacheLookupCountForTesting;
  }
  size_t relativeRelocationRootSourceCountForTesting(va_t Root) const {
    return static_cast<size_t>(
        std::count_if(RelativeRelocationRootSourceCache.begin(),
                      RelativeRelocationRootSourceCache.end(),
                      [&](const std::pair<va_t, va_t> &Source) {
                        return Source.first == Root;
                      }));
  }
  const std::map<va_t, std::set<va_t>> &
  relocationCFGRootSourcesForTesting() const {
    return RelocationCFGRootSources;
  }

  /// Provide the set of known function entry addresses so that
  /// sanity checking can reject targets that overlap other functions.
  void setKnownFuncEntries(const std::set<va_t> *Entries) {
    KnownFuncEntries = Entries;
  }
  /// True when the borrowed set or image pdata/KnownCodeRanges names Addr as
  /// a separately callable function start.
  bool isKnownFunctionEntry(va_t Addr) const;
  /// Next non-exceptional function start after After.  InvalidVA if none.
  va_t nextKnownFunctionEntry(va_t After) const;
  /// Conservative inventory size for jump-table work prepaid against entry
  /// lookups.  Uses image metadata when the borrowed set is a `--func` shard.
  size_t knownFunctionEntryCount() const;
  /// Share immutable import/symbol lookup across builds of one unchanged
  /// image. The index must outlive all builds; null retains the live lookup.
  void setNoReturnTargetIndex(const libc::NoReturnTargetIndex *Index) {
    NoReturnTargets = Index;
  }
  /// Share the image's stack-probe helpers in the same way.
  void setStackProbeIndex(const libc::StackProbeIndex *Index) {
    StackProbes = Index;
  }
  /// Share bounded registration callee proofs during nested CFG construction
  /// for one unchanged image. In-progress callees provide no stack fact. The
  /// index must outlive the builds; a different image uses a fresh owned index.
  void setRegistrationCalleeIndex(RegistrationCallCalleeIndex *Index) {
    BorrowedRegistrationCallees = Index;
  }
  /// Ask \p Prover about a direct call to an internal function that the name
  /// list does not know, when padding follows the call or the prover's cheap
  /// check finds nothing in the callee that returns.  \p Depth is how many
  /// proofs deep this build runs.  The prover must outlive the builds; null
  /// leaves the name list alone.
  void setNoReturnCalleeProver(const NoReturnCalleeProver *Prover,
                               unsigned Depth = 0) {
    NoReturnCallees = Prover;
    NoReturnCalleeDepth = Depth;
  }
  /// Borrow an index through all builds of one unchanged image. Pointer-byte,
  /// relocation, segment, bitness or mode changes require a fresh index. The
  /// index must outlive the builds; null or a different image uses live input.
  void setAbsoluteRelocationRootIndex(
      const detail::AbsoluteRelocationRootIndex *Index) {
    AbsoluteRelocationRoots = Index;
  }
  /// Borrow code ownership metadata for one unchanged image operation. The
  /// index must outlive initial and rebuilt CFG construction; null uses live
  /// metadata.
  void setExecutableCodeOwnerIndex(const ExecutableCodeOwnerIndex *Index) {
    ExecutableCodeOwners = Index;
  }
  /// Reuse x87 machine graphs and deterministic projection exclusions across
  /// builders of one immutable image.
  /// Proof traversal and its budgets remain private to each builder. Borrowed
  /// index identities and complete entry/protection inventories bind each
  /// graph.
  void setX87CallGraphCache(std::shared_ptr<X87CallGraphCache> Cache) {
    SharedX87CallGraphs = std::move(Cache);
  }
  /// Allow independent x87 call proofs to use this many worker threads.
  /// The caller must reserve this quota outside any parallel CFG batch and
  /// provide thread-safe, registered no-return indexes. Defaults to serial.
  void setX87CallProofThreads(unsigned Threads) {
    X87CallProofThreads = Threads;
  }
  /// Provide exception-metadata-proven continuation addresses owned by the
  /// function passed to build().  These are intentionally owner-scoped rather
  /// than image-global: build() revalidates each address against an exact
  /// function range, executable storage, alignment, known entries, and the
  /// instruction boundaries already decoded from the ordinary entry walk.
  /// The pointed-to set must outlive build().
  void setCrossFunctionContinuationRoots(const std::set<va_t> *Roots) {
    CrossFunctionContinuationRoots = Roots;
  }
  /// Override the fixed i386 GOTPC model-completion work budget in focused
  /// tests.  Production callers leave this unset and use the global ceiling;
  /// exhaustion publishes no partial scalar-model batch.
  void setI386GOTModelEvidenceBudgetForTesting(std::optional<size_t> Limit) {
    I386GOTModelEvidenceBudgetForTesting = Limit;
  }
  /// Override the per-candidate work budget for i386 GOTOFF root refinement.
  /// Production callers leave this unset; each resolver candidate gets one
  /// bounded allowance whose actual use also debits the transactional stage
  /// account, so sibling branches cannot starve one another or multiply work.
  void
  setI386GOTOFFProposalEvidenceBudgetForTesting(std::optional<size_t> Limit) {
    I386GOTOFFProposalEvidenceBudgetForTesting = Limit;
  }
  /// Override the function-scoped account used to reserve persistent
  /// incomplete-branch markers and their prerequisite shape lookups.
  /// Production callers leave this unset; exhaustion is function-level
  /// fail-closed without allocating after the account reaches zero.
  void setIncompleteBranchMarkerEvidenceBudgetForTesting(
      std::optional<size_t> Limit) {
    IncompleteBranchMarkerEvidenceBudgetForTesting = Limit;
  }
  /// Override the per-resolver-stage stack-materialized jump-table evidence
  /// budget in focused tests.  Production callers leave this unset; every
  /// candidate in one immutable resolver graph shares the global ceiling.
  void setStackTableEvidenceBudgetForTesting(std::optional<size_t> Limit) {
    StackTableEvidenceBudgetForTesting = Limit;
  }
  /// Override jump-table evidence in focused tests.  The supplied value caps
  /// both one candidate-local account and its enclosing transactional stage;
  /// production leaves this unset so candidates retain the bounded four-way
  /// stage headroom defined in Limits.h.
  void setMaskFixedPointEvidenceBudgetForTesting(std::optional<size_t> Limit) {
    MaskFixedPointEvidenceBudgetForTesting = Limit;
  }
  /// Clamp the shared stage allowance exactly when a recursively discovered
  /// candidate first enters mutation tracking.  This models earlier candidates
  /// consuming the stage tail without shrinking the parent proof that discovers
  /// the nested branch.
  void setNestedMutationTrackingStageAllowanceForTesting(
      std::optional<size_t> Limit) {
    NestedMutationTrackingStageAllowanceForTesting = Limit;
  }
  /// Override only the local symbolic allowance for one exact finite-domain
  /// query.  The enclosing candidate/stage account remains unchanged so tests
  /// can distinguish local proof incompleteness from aggregate exhaustion.
  void setFiniteSetSymbolEvidenceBudgetForTesting(std::optional<size_t> Limit) {
    FiniteSetSymbolEvidenceBudgetForTesting = Limit;
  }
  /// Override only the structural match allowance of each precise-guard
  /// query session, so a test can run out the session over every controlling
  /// condition while the compare's own queries still fit.
  void setGuardQueryMatchEvidenceBudgetForTesting(std::optional<size_t> Limit) {
    GuardQueryMatchEvidenceBudgetForTesting = Limit;
  }
  /// Exhaust every proposal stage right after the candidate at \p Addr
  /// resolves, so the candidates after it never run in a stage.
  void
  setExhaustProposalStageAfterCandidateForTesting(std::optional<va_t> Addr) {
    ExhaustProposalStageAfterCandidateForTesting = Addr;
  }
  /// Force the first recursively discovered (not stage-inventoried) jump-table
  /// probe to exhaust its candidate account.  This generic transaction hook
  /// verifies that nested resource failure aborts and rolls back its stage.
  void setExhaustUntrackedJumpTableCandidateForTesting(bool Enable) {
    ExhaustUntrackedJumpTableCandidateForTesting = Enable;
  }
  bool untrackedJumpTableCandidateRollbackObservedForTesting() const {
    return UntrackedJumpTableCandidateRollbackObservedForTesting;
  }
  bool untrackedJumpTableCandidateProvisionalStateObservedForTesting() const {
    return UntrackedJumpTableCandidateProvisionalStateObservedForTesting;
  }
  bool untrackedJumpTableCandidateStateClearedOnRollbackForTesting() const {
    return UntrackedJumpTableCandidateStateClearedOnRollbackForTesting;
  }
  bool nestedMutationTrackingEvidenceExhaustedForTesting() const {
    return NestedMutationTrackingEvidenceExhaustedForTesting;
  }
  va_t nestedMutationTrackingEvidenceExhaustedAddrForTesting() const {
    return NestedMutationTrackingEvidenceExhaustedAddrForTesting;
  }
  bool constBaseLocalShapeClaimedForTesting() const {
    return ConstBaseLocalShapeClaimedForTesting;
  }
  bool constBasePostShapeAnalysisIncompleteForTesting() const {
    return ConstBasePostShapeAnalysisIncompleteForTesting;
  }
  va_t constBaseFirstLocalShapeClaimedAddrForTesting() const {
    return ConstBaseFirstLocalShapeClaimedAddrForTesting;
  }
  va_t constBaseSecondLocalShapeClaimedAddrForTesting() const {
    return ConstBaseSecondLocalShapeClaimedAddrForTesting;
  }
  bool constBaseLocalShapeClaimedAddrOverflowForTesting() const {
    return ConstBaseLocalShapeClaimedAddrOverflowForTesting;
  }
  /// Expose only whether a failed candidate-local proof left provisional
  /// exploration state behind.  Budget exhaustion must be transactional:
  /// focused tests use this after build() to ensure an incomplete proof cannot
  /// schedule a case target for a later resolver stage.
  bool hasMaskFixedPointExplorationTargetsForTesting() const {
    return !CandidateFixedPointExplorationTargets.empty();
  }
  size_t maxCandidateFixedPointExplorationTargetCountForTesting() const {
    return MaxCandidateFixedPointExplorationTargetCountForTesting;
  }
  /// Stable publication and every rollback/ bounded-exit path must retire both
  /// immutable-stage relative-edge universes.  Expose only their emptiness so
  /// tests can lock that transaction invariant without observing certificates.
  bool hasProvisionalRelativeEdgesForTesting() const {
    return !PriorProvisionalRelativeEdges.empty() ||
           !NextProvisionalRelativeEdges.empty();
  }
  /// Report only whether this build ever recorded a fully revalidated runtime
  /// storage certificate.  Transaction tests use this witness to prove a later
  /// rollback retired real durable evidence rather than an empty proposal map.
  bool recordedCompleteRuntimeStorageCertificateForTesting() const {
    return RecordedCompleteRuntimeStorageCertificateForTesting;
  }
  /// Expose only the final complete-CFG dependency bit for one published table.
  /// Focused tests use this to ensure borrowed immutable-graph certificates are
  /// not lost between proof discovery and persistent JumpTableInfo state.
  std::optional<bool>
  resolvedJumpTableRequiresCompleteCFGProofForTesting(va_t BranchAddr) const {
    const auto It = ResolvedTableInfo.find(BranchAddr);
    if (It == ResolvedTableInfo.end())
      return std::nullopt;
    return It->second.RequiresCompleteCFGProof;
  }
  /// Report only whether stable replay could not retire a previously complete
  /// i386 GOTPC ambiguity proof.  Focused graph-growth tests use this to
  /// distinguish an explicit negative replay from a slice that never reached
  /// the exact proof seam; no proof contents are exposed.
  bool hasPendingI386GOTPCAmbiguityForTesting() const {
    return !PendingAmbiguousI386GOTPCKeys.empty();
  }
  bool i386GOTOFFGraphQueryIssuedForTesting() const {
    return I386GOTOFFGraphQueryIssuedForTesting;
  }
  bool i386GOTOFFGraphQueryBudgetExhaustedForTesting() const {
    return I386GOTOFFGraphQueryBudgetExhaustedForTesting;
  }
  size_t i386GOTOFFTombstoneLookupCountForTesting() const {
    return I386GOTOFFTombstoneLookupCountForTesting;
  }
  /// Focused transaction boundary hooks.  They expose no proposal contents:
  /// tests only distinguish a commit-tail budget failure from an earlier proof
  /// failure and verify rollback did not mutate the persistent quarantine set.
  bool proposalStageCommitTailEvidenceExhaustedForTesting() const {
    return ProposalStageCommitTailEvidenceExhaustedForTesting;
  }
  bool commitTailRollbackRetainedPendingI386AmbiguityForTesting() const {
    return CommitTailRollbackRetainedPendingI386AmbiguityForTesting;
  }
  /// Force one stable stage carrying pending i386 ambiguity evidence to fail
  /// immediately before the atomic proposal commit.  This is a generic
  /// transaction-boundary hook: it is independent of branch addresses and
  /// fixture shapes, and exists only to verify rollback preserves fail-closed
  /// carry without poisoning sibling candidates.
  void setExhaustStableI386AmbiguityCommitTailForTesting(bool Enable) {
    ExhaustStableI386AmbiguityCommitTailForTesting = Enable;
  }
  /// Force one proposal stage carrying a definitive quarantine loss to exhaust
  /// immediately before the final persistent commit.  This generic hook lets
  /// tests observe rollback directly instead of assuming that
  /// first-success-minus-one always lands at the same accounting boundary.
  void setExhaustProposalStageCommitTailForTesting(bool Enable) {
    ExhaustProposalStageCommitTailForTesting = Enable;
  }
  bool proposalStageForcedCommitTailRollbackPreservedStateForTesting() const {
    return ProposalStageForcedCommitTailRollbackPreservedStateForTesting;
  }
  bool proposalStageRollbackMutatedQuarantineForTesting() const {
    return ProposalStageRollbackMutatedQuarantineForTesting;
  }
  bool hasQuarantinedJumpTableProposalsForTesting() const {
    return !QuarantinedJumpTableProposals.empty();
  }
  struct JumpTableGroupLifecycleStateForTesting {
    // Passive observations of an already executed proof. No resolver reads
    // these fields to grant authority or select a recovery path.
    struct ProofObservation {
      const char *Stage = "not-entered";
      va_t Branch = InvalidVA;
      size_t MemberCount = 0;
      size_t TargetLoads = 0;
      size_t LoadRoles = 0;
      size_t IndexAlternatives = 0;
      uint16_t IndexSize = 0;
      int IndexUseSeq = -1;
      bool IndexDefinedAtUse = false;
      bool GuardAnalysisIncomplete = false;
      bool GuardDomainRejected = false;
      uint32_t MaskBound = 0;
      bool MaskQueryIssued = false;
      bool MaskQueryComplete = false;
      bool MaskQueryMatched = false;
      size_t OwnerSlotCount = 0;
      size_t PermittedSlotCount = 0;
      size_t OwnerBaseCount = 0;
      size_t UsedBaseCount = 0;
    } LastProof;
    size_t PublishedMemberCount = 0;
    bool CommitTailInjected = false;
    bool CommitTailRollbackClearedAllMembers = false;
    bool OwnerRevocationInjected = false;
    size_t OwnerCountBeforeRevocation = 0;
    bool OwnerRevocationClearedAllMembers = false;
  };
  void setExhaustPublishedJumpTableGroupCommitTailForTesting(bool Enable) {
    ExhaustPublishedJumpTableGroupCommitTailForTesting = Enable;
  }
  void setRevokePublishedJumpTableGroupOwnerForTesting(bool Enable) {
    RevokePublishedJumpTableGroupOwnerForTesting = Enable;
  }
  const JumpTableGroupLifecycleStateForTesting &
  jumpTableGroupLifecycleStateForTesting() const {
    return JumpTableGroupLifecycleForTesting;
  }

  struct ProposalCleanupEvidenceStateForTesting {
    bool OldStateReserved = false;
    bool OldStateExhausted = false;
    bool NewTargetsReserved = false;
    bool NewTargetsExhausted = false;
    bool NewInfoReserved = false;
    bool NewInfoExhausted = false;
    bool MutationObservedBeforeReservation = false;
  };
  const ProposalCleanupEvidenceStateForTesting &
  proposalCleanupEvidenceStateForTesting() const {
    return ProposalCleanupEvidenceForTesting;
  }
  /// Inject one generic, one-shot failure at the old-state cleanup reservation
  /// in focused transaction tests.  This is not fixture/address based;
  /// production callers leave it disabled.
  void setProposalOldStateCleanupEvidenceExhaustionForTesting(bool Enabled) {
    ProposalOldStateCleanupEvidenceExhaustionForTesting = Enabled;
  }

  /// Freeze module-wide relocation consumers discovered after the first
  /// per-function LowIR pass.  A protected slot may still be physical table
  /// storage, but it must remain an independent CFG root and LLVM mirror
  /// field.  The pointed-to set must outlive build().
  void setProtectedJumpTableRelocationSlots(const std::set<va_t> *Slots) {
    ProtectedJumpTableRelocationSlots = Slots;
  }

  /// Seed guest branches that an earlier build of this same function proved to
  /// be jump tables.  A fresh module-arbitration rebuild may lose every current
  /// target before it can republish the table.  The builder copies this input
  /// and consumes it on the next build only; callers need not retain the set,
  /// and a reused builder cannot leak history into a later function.  build()
  /// accepts only addresses that still name a current non-call indirect branch.
  void setPreviouslyPublishedJumpTableBranches(const std::set<va_t> *Branches) {
    PendingPreviouslyPublishedJumpTableBranches =
        Branches ? *Branches : std::set<va_t>{};
  }

  /// Reject table metadata whose runtime storage is written by another
  /// function.  The module LowIR pass discovers these writes only after every
  /// provisional function has been built, then freezes the affected indirect
  /// branch addresses while rebuilding their owners.  A stale static switch
  /// is not a safe substitute for mutable table contents.
  void setUnsafeJumpTableBranches(const std::set<va_t> *Branches) {
    UnsafeJumpTableBranches = Branches;
  }

  /// Module evidence exhaustion restores every relocation root, which can
  /// expose a table-shaped branch whose final role proof then fails before a
  /// JumpTable record exists.  In that fail-closed rebuild, keep only branches
  /// whose resolver actually claimed a table shape as INDIR_BR; unrelated
  /// function-pointer tail calls retain their ordinary INDIR_CALL lowering.
  void setPreservePotentialJumpTableBranches(bool Preserve) {
    PreservePotentialJumpTableBranches = Preserve;
  }

  /// Fresh proof against the supplied final LowIR graph, including x87
  /// normalization. Only a unique instruction-local absolute dispatch is
  /// supported. The encoded source must reach its sole LOAD without exposing
  /// the address elsewhere. Imports, replay and retirement share WorkRemaining;
  /// no published LOAD tuple or stale resolver cache grants this permission.
  static std::optional<JumpTableStorageRange> proveInstructionLocalTableSource(
      const BinaryImage &Img, const LowFunc &Function,
      const RelocatedInstructionAddressOccurrence &Source,
      size_t &WorkRemaining);

private:
  friend struct detail::ResolverGraphCacheTestAccess;
  friend struct detail::RegistrationFrameQueryTestAccess;
  friend struct detail::X87CallGraphCacheTestAccess;
  friend struct detail::NoReturnProofTestAccess;
  friend struct detail::AnalysisRecoveryTestAccess;
  /// Graph hits, graphs and retained bytes of the shared x87 call graph
  /// cache, and the calls a kept contract answered.
  std::array<size_t, 4> x87CallGraphCacheStatsForTesting() const;
  std::array<size_t, 5> x87CallGraphFlightStatsForTesting() const;
  bool waitForX87CallGraphWaitersForTesting(size_t Count) const;
  std::array<size_t, 2> callRegisterBodyCacheStatsForTesting() const;
  std::optional<int> x87CallEffectForTesting(const BinaryImage &Image,
                                             va_t Entry, size_t &Remaining,
                                             unsigned Depth = 0);
  struct ResolverGraphCache;
  // One immutable, size-bounded graph. The incomplete type keeps proof-graph
  // implementation and arena ownership inside the resolver translation unit.
  mutable std::shared_ptr<const ResolverGraphCache> CachedResolverGraph;
  // The same for unmetered queries. Their graphs and batches record no work
  // charge, so no metered query reads them.
  mutable std::shared_ptr<const ResolverGraphCache>
      CachedUnmeteredResolverGraph;
  // The two-table scan's flattened function prefix and definition index.
  // Its queries revalidate the copy by content; build() releases it.
  mutable std::shared_ptr<detail::ResolverPrefixCache> TwoTablePrefix;
  // The image's R_ARM_REL32 relocations as (field address, position in
  // Relocations), sorted, which the resolver's relocated-literal reads look
  // up.  Built on the first read, and again once the image or its relocation
  // list is another.
  struct ARMRel32Index {
    const BinaryImage *Image = nullptr;
    const RelocationEntry *Data = nullptr;
    size_t Size = 0;
    std::vector<std::pair<va_t, size_t>> Fields;
  };
  mutable ARMRel32Index ARMRel32Relocations;
  const std::vector<std::pair<va_t, size_t>> &armRel32Relocations() const;
  std::array<size_t, 3>
  resolverValueQueryCacheStatsForTesting(bool Unmetered = false) const;

  struct ResolverQueryState;
  // Local to a read-only resolver invocation. The owner, instruction map,
  // block starts and storage owners must remain unchanged until destruction.
  // Roots and effective edge overrides are still compared by value per query.
  // Never retain this scope across proposal publication, rollback or decoding.
  struct ResolverQueryScope {
    const CFGBuilder &Owner;
    std::shared_ptr<const ResolverQueryState> State;
    explicit ResolverQueryScope(const CFGBuilder &Owner) : Owner(Owner) {}
    ResolverQueryScope(const ResolverQueryScope &) = delete;
    ResolverQueryScope &operator=(const ResolverQueryScope &) = delete;
  };

  struct InsnRecord {
    va_t Addr;
    uint16_t Size;
    InstructionMode Mode = InstructionMode::Default;
    std::vector<LowOp> Ops;
    std::optional<LowDelaySlot> DelaySlot;
    bool IsBranch = false;
    bool IsCond = false;
    bool IsCall = false;
    bool IsRet = false;
    bool IsIndirect = false;
    /// The instruction itself dispatches through a table, even when its
    /// targets could not be recovered.
    bool IsTableBranch = false;
    bool IsOpaqueTerminator = false;
    bool IsResumableTerminator = false;
    bool HasDeferredResume = false;
    bool IsInstructionGuard = false;
    /// A direct CALL to a known no-return libc function
    /// (longjmp/abort/exit/...). An unconditional call terminates control flow;
    /// a predicated call retains its false-path fall-through.
    bool IsNoReturnCall = false;
    va_t BranchTarget = InvalidVA;
    std::optional<uint64_t> Immediate;
    LowInstructionTargetMode TargetMode = LowInstructionTargetMode::Preserve;
    std::vector<va_t> JumpTableTargets;

    /// Original operand of a scalar branch. A finite cover retains INDIR_BR
    /// and JumpTableTargets without granting any table-storage ownership.
    /// Keep it for revalidation when new paths split the producer's block.
    std::optional<NdVar> ScalarBranchInput;
    bool RejectedScalarBranch = false;
    /// All-path finite scalar target set, independent of memory-table proofs.
    bool ComputedScalarTargets = false;
    bool RejectedComputedTargets = false;
    /// JumpTableTargets are the labels of this function whose addresses the
    /// image holds, which the jump reaches by comparing its target with each
    /// (dispatchUnprovedBranchesByValue).  No proof bounds the target: any
    /// other value traps.
    bool ValueDispatch = false;

    /// x87 stack-top (TOP) at this instruction's entry/exit in lift (worklist)
    /// order, and whether it absolute-resets TOP (FNINIT/FNCLEX). fixupFpuStack
    /// uses these to re-base ST(i) references into control-flow order.
    int FpuTopIn = 0;
    int FpuTopOut = 0;
    bool FpuReset = false;

    /// A predicated call normally skips to its own fallthrough. A Linux
    /// alternative can instead skip the call to execute a replacement.
    /// That guard is a CFG edge; the call's immediate is still a callee.
    bool hasBranchSuccessor() const {
      return IsBranch && (!IsCall || (IsInstructionGuard && IsCond &&
                                      BranchTarget != InvalidVA &&
                                      BranchTarget != Addr + Size));
    }

    bool operator==(const InsnRecord &Other) const = default;
  };

  bool usesAnalysisRecovery() const;
  std::optional<uint32_t> analysisCallStackPop(va_t Target) const;
  std::optional<int64_t> analysisCallStackDelta(const LowOp &Call) const;
  void recoverAnalysisTables(const BinaryImage &Img, Decoder &Dec,
                             LowFunc &Func);
  bool AnalysisRecoveryEnabled = false;
  mutable bool AnalysisRecoveryUsed = false;
  mutable size_t AnalysisStackWork = 0;
  mutable std::map<va_t, std::optional<uint32_t>> AnalysisCallPops;
  std::map<va_t, JumpTable> AnalysisTables;

  void explore(const BinaryImage &Img, Decoder &Dec, va_t Addr,
               std::optional<InstructionMode> IncomingMode = {});
  std::optional<InstructionMode> branchMode(const InsnRecord &Source) const;
  /// Complete an AArch64 ADRP occurrence whose unmodified page-base register
  /// is subsequently dereferenced at offset zero.  The proof is instruction-
  /// local and use-driven: numeric equality with a symbol or relocation at the
  /// page start is never sufficient, and a register adjusted by a nonzero
  /// PAGEOFF remains an AddressFragment for the ordinary address fold.
  void completeExactAArch64PageBases(const BinaryImage &Img);
  void completeExactARMRelativeLiteralAddresses(const BinaryImage &Img);
  void completeExactI386GOTBaseModels(const BinaryImage &Img);
  void splitBlocks();
  void linkSuccessors(LowFunc &Func, const std::map<va_t, int> &AddrToBlock);
  void linkExceptionalSuccessors(LowFunc &Func);
  /// The call the range of \p Scope ends with, where the runtime does not
  /// guard it: x64 looks a frame below a call up by its return address, and
  /// this one returns at or past the end.  Clang through version 20 ends a
  /// range one byte past the return address of its last call, where the next
  /// call may already stand.  (A call that returns to a range's begin is
  /// guarded by it for the same reason; no edge shows that.)
  std::optional<va_t> unguardedLastCall(const SEHScopeRecord &Scope) const;
  /// Take from \p Func the `__except` blocks its scope table names for guarded
  /// code the function does not hold, as behind a `return`.
  void dropUnenteredSEHHandlers(LowFunc &Func);
  void classifyInsn(InsnRecord &Rec);
  /// A CALL to its next instruction may target a known no-return entry rather
  /// than form a get-PC pair. Preserve the decoded call and its ABI boundary.
  void restoreAdjacentNoReturnCall(InsnRecord &Rec, va_t DecodedCallTarget);
  /// Replace an AArch64 explicit-register RET with a direct branch when its
  /// target has a dominating constant definition in the decoded prefix.
  bool resolveConstantIndirectBranch(const BinaryImage &Img, uint32_t InsnId,
                                     InsnRecord &Rec);
  using ScalarImageFacts =
      std::map<std::pair<va_t, uint16_t>, std::optional<uint64_t>>;
  /// Close constant and finite scalar branches on the completed CFG.
  /// Every new path revalidates earlier proofs before the graph is published.
  bool recoverScalarConstantBranches(const BinaryImage &Img, Decoder &Dec,
                                     LowFunc &Func, size_t &RemainingWork,
                                     ScalarImageFacts &ImageScalars);
  /// Resolve an immutable relocation-proven scalar label pointer that reaches
  /// an indirect branch through a unique frame spill/reload relay.  Unlike a
  /// jump table, the exact slot has one fixed target, so the safe model is a
  /// direct intra-function branch.
  bool resolveRelocatedInteriorBranch(const BinaryImage &Img, InsnRecord &Rec);
  bool recoverComputedScalarBranches(const BinaryImage &Img, Decoder &Dec,
                                     LowFunc &Func, size_t &RemainingWork);
  LowInstructionBoundary makeInstructionBoundary(const InsnRecord &Rec,
                                                 uint64_t FirstOp) const;

  /// Fold executed PACM prefixes into their consumers, retaining mixed edges.
  void resolveAArch64PAuthPrefixes(LowFunc &Func);
  void resolveX86BoundedLeaves(LowFunc &Func);
  size_t RemainingX86BoundedLeafWork = 0;

  /// Re-base x87 ST(i) register references so each block's TOP matches its CFG
  /// predecessor's exit TOP rather than the worklist lift order.  The lifter
  /// names ST(i) as physical slot (TOP+i)&7 while advancing TOP in lift order;
  /// when a branch leaves a value on the stack and an arm net-changes the
  /// depth, the other arm is lifted with the wrong TOP.  A no-op (per-block
  /// offset 0) for straight-line / stack-balanced code, so only the mistracked
  /// cases move. Root seeds consume the final CFG's exact relocation ownership
  /// so table-only labels cannot become independent x87 entries again.
  void fixupFpuStack(LowFunc &Func,
                     const std::set<va_t> &SuppressedRelocationRoots);
  bool hasLocalFpuStackUse() const;
  /// Prove termination without computing unused floating return values.
  /// Local x87 state consumers retain the ordinary normalized CFG build.
  /// Only the internal no-return index may consume this reduced projection.
  bool buildNoReturnProof(const BinaryImage &Img, Decoder &Dec, va_t Entry,
                          const std::string &Name);
  bool SkipX87StackFixup = false;
  /// Standalone x86 callee graph used only for its x87 projection. Unlike
  /// other raw builds, this one never publishes the integer frame.
  bool X87ProjectionOnly = false;
  // Only Pipeline knows that one extra boundary separates these two
  // immutable entry sets. The symbol facts outlive all builders in the run.
  friend class Pipeline;
  const X87CallGraphCache *X87SymbolGraphs = nullptr;
  va_t ExtraX87Entry = InvalidVA;
  // A conservative record of entry lookups across all passes of one PE32
  // graph. A bit covers a 4 KiB page, wrapping every 64 pages. Collisions
  // only force a rebuild. A successor search covers the whole interval.
  struct EntryReads {
    uint64_t Pages = 0;
    static constexpr va_t page(va_t Address) { return Address >> 12; }
    static constexpr uint64_t bit(va_t Address) {
      return uint64_t{1} << (page(Address) % 64);
    }
    void include(va_t Begin, va_t End) {
      const va_t Span = page(End) - page(Begin);
      Pages |= Span >= 63 ? UINT64_MAX
                          : std::rotl((uint64_t{2} << Span) - 1,
                                      static_cast<int>(page(Begin) % 64));
    }
  };
  EntryReads *X87EntryReads = nullptr;
  bool SkipCalleeRegisterProofs = false;
  /// Facts live for one build of the unchanged image. Nested proof builders
  /// cannot assume facts about the CFG currently being constructed.
  mutable std::map<va_t, std::optional<uint32_t>> CalleePreservedGPRs;
  std::optional<uint32_t>
  provedCalleePreservedGPRs(const LowOp &Call,
                            const std::function<bool(size_t)> &Consume) const;
  // Optional evidence across *all* raw-build normalization stages, including
  // speculative CFGs and own-interior-call retries. It never escapes a build.
  struct CallRegisterBodyWitness {
    static constexpr size_t MaxDependencies =
        ::neverd::limits::ir::kCFGBuilderMaxDependencies;
    bool Complete = true;
    std::set<va_t> Calls;
    std::vector<std::pair<va_t, bool>> NoReturnAnswers;
    // build() copies this unchanged image record into its LowFunc. Retained
    // bodies borrow the original instead of duplicating unbounded language
    // metadata; image mutation must retire the enclosing cache.
    const ExceptionFunction *Exception = nullptr;
  };
  CallRegisterBodyWitness *CollectCallRegisterBody = nullptr;
  void recordSkippedFpuFixup(const LowFunc &Func);
  unsigned X87CallProofThreads = 1;
  std::shared_ptr<X87CallEffectIndex> X87CallEffects;
  std::shared_ptr<X87CallGraphCache> SharedX87CallGraphs;

  /// Whether \p Target is the entry of a *different* known function — i.e. an
  /// unconditional direct branch to it is a tail call, not intra-function flow.
  bool isTailCallTarget(va_t Target, bool IncludeBoundaryGuesses = true) const;

  /// Whether the call in \p Rec never returns: it ends its function's own
  /// code range, it targets a known no-return libc function
  /// (longjmp/abort/exit/...), or it targets an internal function proved
  /// never to return.  The target is resolved through the image's imports
  /// (Mach-O __stubs / ELF PLT stub VA == the call target) and symbols
  /// (statically linked).  A true result makes explore() stop: the bytes after
  /// the call belong to the next function at -O2, not this one.
  bool isNoReturnCall(const InsnRecord &Rec) const;
  /// True when padding follows the call \p Rec, as a compiler leaves after a
  /// call it knows never returns: an x86 `int3`, alignment no-ops up to
  /// another function, or another function's entry.
  bool callIsFollowedByPadding(const InsnRecord &Rec) const;
  /// True when \p Next ends the declared function range containing \p Address
  /// and no fragment of the same function follows. Coarse frame spans do not
  /// declare that boundary. Shared by instruction-extent checks, calls, and
  /// resumable traps.
  bool codeRangeEndsAt(va_t Address, va_t Next) const;
  /// Whether a trap can resume in owned code, or a bounded look through
  /// unowned trap/NOP padding finds code before the next function. Invalid
  /// owned continuations retain their decode/coverage failure.
  bool codeFollowsTrap(const Decoder &Dec, va_t Next, va_t *Table = nullptr);
  bool DeferTrapTables = false;
  /// Only tentative PE breakpoints need a candidate storage address.
  std::map<va_t, va_t> DeferredTrapTables;

  /// Rewrite an unconditional-branch instruction record into an explicit
  /// CALL + RETURN pair (tail call to another function).
  void rewriteAsTailCall(InsnRecord &Rec);
  /// A direct x86 call to a label strictly inside this function's own
  /// primary unwind range, which no function entry claims, is lifted as what
  /// the instruction does: push the return address and jump.
  void rewriteOwnInteriorCall(const BinaryImage &Img, InsnRecord &Rec,
                              va_t Next);
  /// Replays a checked near RET as its physical pop and the unique internal
  /// continuation. The final graph must prove the same invocation again.
  void rewriteOwnInteriorReturn(const BinaryImage &Img, InsnRecord &Rec);
  /// A full-width replacement of the pushed PC can be a tail transfer when
  /// its pop restores the enclosing ABI stack and the parent PC is intact.
  void rewriteOwnInteriorTailReturn(const BinaryImage &Img, InsnRecord &Rec);
  /// A direct i386 call to a get-PC thunk, a function whose body is `mov r32,
  /// [esp]; ret`, is lifted as what it does: copy the return address into
  /// that register (CFGBuilderX86GetPc.cpp).
  void rewriteGetPcThunkCall(const BinaryImage &Img, InsnRecord &Rec,
                             va_t Next);
  /// A direct SPARC call to GCC's get-PC helper, whose body is `retl; add
  /// %o7, %reg, %reg`, is lifted as that addition after the call's delay
  /// slot (CFGBuilderSPARCGetPc.cpp).
  void rewriteSPARCGetPcThunkCall(const BinaryImage &Img, InsnRecord &Rec);
  /// An Xtensa L32R of a literal that no relocation writes and nothing can
  /// change, in an image that runs where it was linked, is lifted as the
  /// constant the literal holds (CFGBuilderXtensaLiterals.cpp).
  void foldXtensaLiteralRead(const BinaryImage &Img, InsnRecord &Rec);
  /// An ARM load of a literal into which a relocation puts an address is
  /// lifted as that address (CFGBuilderARMLiterals.cpp).
  void foldARMAddressLiterals(const BinaryImage &Img, InsnRecord &Rec);
  /// Two AVR instructions in one block that are one operation on register
  /// pairs become one 16-bit operation (CFGBuilderAVRPairs.cpp).
  void fuseAVRPairs(const BinaryImage &Img, const Decoder &Dec, LowFunc &Func);
  /// A direct call into one of the Go routines that run in their caller's
  /// place, Duff's device and the register argument transfers, is lifted as
  /// that routine's body from the entry to its return (goInlinedRoutineBody):
  /// its callers expect the call to change only the registers the body writes.
  void rewriteGoInlinedRoutineCall(const BinaryImage &Img, InsnRecord &Rec,
                                   va_t Next);
  friend class InternalNoReturnIndex;
  void
  setMachineOutlinedRoutines(const BinaryImage &Img,
                             std::vector<std::pair<va_t, uint64_t>> Routines);
  /// A direct call of a routine LLVM's machine outliner synthesized is
  /// lifted as the call's own link write and the routine's body
  /// (machineOutlinedRoutineBody), then the call the routine ends in, if it
  /// ends in one: the routine runs in its caller's place, reading and writing
  /// the caller's registers, flags and stack slots, as the sequence the
  /// outliner moved did.
  void rewriteMachineOutlinedCall(const BinaryImage &Img, InsnRecord &Rec,
                                  va_t Next);
  /// The jump of an i386 PIC PLT entry the loader pairs with its import,
  /// `jmp *disp(%ebx)` by the GOT address its callers hold in EBX, is lifted
  /// as the jump through that import's slot (CFGBuilderX86PLT.cpp).
  void rewriteI386PLTJump(const BinaryImage &Img, InsnRecord &Rec);
  /// An x64 call or tail jump through the load configuration's Control Flow
  /// Guard dispatch slot is lifted as the transfer through RAX the
  /// dispatcher makes (CFGBuilderX86GuardDispatch.cpp).
  void rewriteGuardDispatchTransfer(const BinaryImage &Img, InsnRecord &Rec);
  /// An x86 call through a slot that always holds one of the image's own
  /// functions (BinaryImage::ConstantCodeSlots) is lifted as the direct call
  /// of that function (CFGBuilderX86ConstantSlots.cpp).
  void rewriteConstantCodeSlotCall(const BinaryImage &Img, InsnRecord &Rec);
  /// A near RET whose slot holds a code address its own block stored there,
  /// as `push label; ret` leaves, goes to that address: it is lifted as the
  /// jump it makes (CFGBuilderX86PushedReturn.cpp).
  void rewriteX86PushedReturn(const BinaryImage &Img, InsnRecord &Rec);
  struct X86PushedReturn {
    va_t Target = InvalidVA;
    /// The bytes the RET releases: its slot and its immediate.
    uint16_t Released = 0;
    /// Target starts another function, and the RET leaves the stack pointer
    /// on the caller's return address: the jump is a tail call of it.
    bool TailCall = false;
    bool operator==(const X86PushedReturn &) const = default;
  };
  /// The near RETs of \p Func whose slot holds a code address that an
  /// operation of the RET's block stored, with nothing between them that
  /// may write the slot, keyed by the RET's address.
  std::map<va_t, X86PushedReturn>
  classifyX86PushedReturns(const BinaryImage &Img, const LowFunc &Func) const;
  struct OwnInteriorReturn {
    va_t Target;
    va_t CallSite;
    va_t Continuation;
    bool operator==(const OwnInteriorReturn &) const = default;
  };
  struct OwnInteriorCallVerdict {
    /// Targets a return pops the call's own return address for.
    std::set<va_t> Subroutines;
    /// Normal exits of a single-site invocation with a separate nonlocal exit.
    std::map<va_t, OwnInteriorReturn> Returns;
    std::set<va_t> TailReturns;
    /// The first return no proof covers, or the target whose returns
    /// disagree.
    std::optional<va_t> Unproven;
  };
  /// Prove a closed group of internal near calls preserves each invocation's
  /// PC, including recursive groups whose inline stack offsets cannot join.
  std::set<va_t> proveClosedOwnSubroutines(const BinaryImage &Img) const;
  /// Tracks the stack pointer from each target's pushed return-address slot
  /// and classifies how the returns reached from it treat that slot.
  OwnInteriorCallVerdict classifyOwnInteriorCalls(const BinaryImage &Img,
                                                  const LowFunc &Func) const;
  LowFunc buildOnce(const BinaryImage &Img, Decoder &Dec, va_t EntryAddr,
                    const std::string &FuncName);

  /// Rewrite an unconditional indirect branch (`bx reg` / `br reg` / `jmp *reg`
  /// through a function pointer, not a jump table) into an INDIR_CALL + RETURN
  /// pair — an indirect tail call. Unclassified INDIR_BR operations remain
  /// indirect branches and fail clearly if their destination cannot be emitted.
  void rewriteAsIndirectTailCall(InsnRecord &Rec);

  /// After jump-table resolution, convert eligible unconditional unresolved
  /// branches into indirect tail calls. AArch64 additionally requires the
  /// incoming SP/link words restored on all paths; incomplete frame evidence
  /// retains the branch. Rebuild blocks only when a conversion was accepted.
  void convertIndirectTailCalls(LowFunc &Func);
  /// Give each indirect jump that kept its branch identity without a proved
  /// target the address-taken labels of this function as successors, to be
  /// selected by the value it jumps to.  Such a jump trapped on every value;
  /// it now traps on every value that is none of those labels.  The labels a
  /// jump got from the table it reads (recoverOwnLabelTableBranches) are
  /// checked the same way.
  void dispatchUnprovedBranchesByValue(const BinaryImage &Img, LowFunc &Func);
  /// Give an indirect jump left without a proved target, whose destination
  /// is read from a read-only table of this function's own code, the code
  /// the table's leading slots name as successors selected by the value it
  /// jumps to.  Nothing bounds the jump's index, so no index domain is
  /// claimed: the jump still traps on every value that is none of them.
  /// Returns whether a jump gained successors.
  bool recoverOwnLabelTableBranches(const BinaryImage &Img, Decoder &Dec,
                                    LowFunc &Func);
  /// Whether every relocation-free `lea` of \p Target this function decoded
  /// hands it, straight on, to a jump through a table of offsets from
  /// \p Target to code (`movslq (%rcx,%rax,4), %rdx; add %rcx, %rdx; jmp
  /// *%rdx`), and to nothing that could take it for code. Such a table in
  /// the code itself is data: decoding it as a root is wrong.
  bool codeRefOnlyBasesOwnTables(const BinaryImage &Img, va_t Target) const;

  /// Whether the bytes at \p Target, which a relocation-free `lea` of this
  /// function takes the address of, could start code: a straight-line decode
  /// from there meets no byte that decodes as no instruction before a
  /// function terminator, or before limits::kMaxCodeRefDecodeProbeInstructions
  /// ends the decode. Hand-written assembly keeps constant tables in its code
  /// section after the routine that reads them; such an address is data.
  bool codeRefDecodesAsCode(const BinaryImage &Img, va_t Target) const;

  /// Make the block beginning at Func.Entry block 0 and remap every CFG edge
  /// through the same stable permutation.  Block byte ranges are still built
  /// in address order; only their public vector/ID order is normalized.
  void normalizeEntryBlock(LowFunc &Func);

  /// Find jump tables reachable from persistent roots before relocation
  /// suppression. Borrows Func.Blocks as scratch and leaves it empty.
  std::set<va_t> provisionalTableOwners(LowFunc &Func);

  /// (Re)build Func.Blocks from the current Insns/BlockStarts, then link
  /// successors and extract jump tables.  Shared by the initial build, the
  /// multi-stage re-resolution, and the indirect-tail-call conversion.
  void rebuildBlocks(LowFunc &Func);

  /// Decode the exact parent continuations returned by PE32 C++ catches and
  /// replay their runtime state/stack transfers on the expanded graph.
  void closeRegistrationCxxContinuations(const BinaryImage &Img, Decoder &Dec,
                                         LowFunc &Func);
  /// In the analysis view, which defers a direct MSVC C++ frame's native
  /// proofs, root the continuations its catches return in EAX and record the
  /// stack the runtime resumes each on (AnalysisCxxContinuations).
  void closeAnalysisCxxContinuations(const BinaryImage &Img, Decoder &Dec,
                                     LowFunc &Func);
  void prepareRelativeRelocationRootSourceCache();
  void extractJumpTables(LowFunc &Func);
  std::vector<va_t> resolveJumpTable(const BinaryImage &Img,
                                     const InsnRecord &Rec,
                                     size_t *AggregateProofBudget = nullptr);

  /// Establish the half-open interval that this CFG builder may claim for
  /// address-taken interior blocks.  A merely containing unwind range is not
  /// ownership proof for a separately callable entry.
  void establishCurrentFuncRange(const BinaryImage &Img,
                                 const ExceptionFunction *Exception);
  bool isCurrentExceptionalEntry(va_t Address) const {
    return CurrentExceptionalEntries.count(Address) != 0;
  }
  /// True when a call that returns to \p Next unwinds into one of the current
  /// function's landing pads and its call-site range goes on past \p Next.
  /// The unwinder finds the range from the return address less one.
  bool unwindsIntoCurrentLandingPadBefore(va_t Next) const;
  void splitLandingPadRestore(va_t Return);
  bool isCurrentOwnedFragment(va_t Address) const;
  bool isCurrentOwnedCode(va_t Address) const;
  /// An instruction starting in sized ownership must fit wholly inside it.
  /// Reached cold code without ownership metadata remains independently
  /// decodable; absence of a range is not a bound.
  bool instructionFitsCurrentOwnership(va_t Address, uint64_t Size) const;
  /// Charge both exploration and continuation peeks in disposable proofs.
  /// Ordinary CFG construction has no candidate-proof allowance to consume.
  bool chargeCandidateDecodeAttempt(const BinaryImage &Img);
  /// True when \p Address is Win64 code no unwind record covers and the
  /// current function is a frameless leaf: a cold part of that function.
  /// A function with a frame needs a chained record over every part of it,
  /// so its parts never lack one.  Callers still reject known entries.
  bool isFramelessLeafColdPart(const BinaryImage &Img, va_t Address) const;
  /// Decode relocation-proven and same-function-discovered address-taken
  /// blocks as disconnected CFG roots, without splitting decoded instructions.
  void exploreAddressTakenRoots(const BinaryImage &Img, Decoder &Dec);
  /// The labels of this function whose addresses relocation-proven pointers
  /// outside the code hold: what an indirect jump of it can name.  They are
  /// roots of the function already, entered with its frame.
  std::set<va_t> addressTakenLabels(const BinaryImage &Img) const;
  /// The state an ARM function's \p Label runs in, where the image does not
  /// say and the pointers to it do not either: the function's own, unless ARM
  /// code of another function may stand there.  Nothing for a machine with one
  /// state, and where it stays unknown.
  std::optional<InstructionMode> armLabelMode(const BinaryImage &Img,
                                              va_t Label) const;
  /// The numbers \p Jump goes to \p Label with: its address, and on ARM the
  /// state in bit 0 where the jump reads it.
  std::vector<va_t> valuesNaming(const InsnRecord &Jump, va_t Label) const;
  const detail::AbsoluteRelocationRootIndex &
  absoluteRelocationRootIndex(const BinaryImage &Img);
  bool isOwnedInteriorTarget(const BinaryImage &Img, va_t Target) const;

  //===--------------------------------------------------------------------===//
  // JumpTableInfo — shared metadata extracted during resolution and reused
  // by extractJumpTables to populate LowFunc::JumpTables.
  //===--------------------------------------------------------------------===//

  struct JumpTableValueOccurrence {
    NdVar Value = {};
    va_t Addr = InvalidVA;
    int Seq = -1;
    bool DefinedAtPoint = false;

    bool operator==(const JumpTableValueOccurrence &Other) const = default;
  };

  /// Immutable occurrence inventory captured by the direct absolute-table
  /// detector before address-role reachability pruning.  Consumers in label
  /// blocks may be absent from the bootstrap graph and become reachable only
  /// after an earlier table edge is decoded; the candidate-local fixed point
  /// must replay that original inventory without rescanning the function.
  struct JumpTableExactConsumerGroup {
    std::vector<JumpTableValueOccurrence> IndexOccurrences;
    /// Instruction-local indirect branch owning the corresponding index
    /// occurrence.  Parallel to IndexOccurrences; duplicates are retained so
    /// the proof can require distinct present branches rather than merely two
    /// value occurrences from one branch.
    std::vector<va_t> BranchAddrs;
    /// Direct instruction-local consumer groups require two distinct branches
    /// before they may seed an absolute-table fixed point.  A separately
    /// authenticated load/spill relay into one shared indirect branch may use
    /// one present branch because its target and address roles have already
    /// been proved across every feasible path.
    size_t MinimumPresentBranches = 2;
  };

  /// Exact proof that a bit-setting operation constrains the dynamic input of
  /// one authenticated mask occurrence.  This permits a following negative
  /// translation only when every feasible mask coordinate remains
  /// non-negative.  The OR output, mask output, and constant operand are all
  /// occurrence-local and are replayed after final proof roots are known.
  struct JumpTableMaskKnownOneWitness {
    JumpTableValueOccurrence OrOutput;
    JumpTableValueOccurrence MaskOutput;
    NdVar ConstantOperand = {};
    uint64_t KnownOneBits = 0;

    bool operator==(const JumpTableMaskKnownOneWitness &Other) const = default;
  };

  /// The feasible coordinates of one finite-set query: member I is the
  /// unsigned value I.  Capacity is the widest envelope any finite-set
  /// relation may prove, in whole words; fixed storage keeps the value-batch
  /// cache's byte accounting exact.  There is no conversion to an integer, so
  /// no caller can keep only the low word.
  class JumpTableFeasibleSet {
  public:
    static constexpr uint32_t Capacity =
        (limits::kMaxJumpTableJoinedDomainValues + 63) / 64 * 64;

    /// The set of the members below 64 that \p Word holds.
    static JumpTableFeasibleSet fromLowWord(uint64_t Word) {
      JumpTableFeasibleSet Set;
      Set.Words[0] = Word;
      return Set;
    }

    bool test(uint64_t Value) const {
      return Value < Capacity && ((Words[Value / 64] >> (Value % 64)) & 1);
    }
    /// \p Value must be below Capacity.
    void set(uint64_t Value) {
      assert(Value < Capacity && "feasible coordinate outside the set");
      if (Value < Capacity)
        Words[Value / 64] |= uint64_t{1} << (Value % 64);
    }
    /// Add every value below \p Count.
    void setPrefix(uint64_t Count) {
      Count = std::min<uint64_t>(Count, Capacity);
      for (uint64_t &Word : Words) {
        const uint64_t Bits = std::min<uint64_t>(Count, 64);
        Word |= Bits == 64 ? ~uint64_t{0} : (uint64_t{1} << Bits) - 1;
        Count -= Bits;
      }
    }
    bool none() const {
      return std::all_of(Words.begin(), Words.end(),
                         [](uint64_t Word) { return Word == 0; });
    }
    /// One past the largest member, or zero when the set is empty.
    uint32_t bitWidth() const {
      for (size_t I = Words.size(); I-- > 0;)
        if (Words[I])
          return static_cast<uint32_t>(I * 64 + std::bit_width(Words[I]));
      return 0;
    }
    /// The members as one word, or nothing when one of them is 64 or more.
    std::optional<uint64_t> lowWord() const {
      if (std::any_of(Words.begin() + 1, Words.end(),
                      [](uint64_t Word) { return Word != 0; }))
        return std::nullopt;
      return Words[0];
    }
    /// True when the members are exactly the values below bitWidth().
    bool isDensePrefix() const {
      uint32_t Members = 0;
      for (uint64_t Word : Words)
        Members += static_cast<uint32_t>(std::popcount(Word));
      return Members == bitWidth();
    }

    bool operator==(const JumpTableFeasibleSet &Other) const = default;

  private:
    std::array<uint64_t, Capacity / 64> Words{};
  };

  enum class JumpTableValueRelation : uint8_t {
    /// Every feasible reaching value must equal one authenticated alternative.
    MustEqual,
    /// At least one feasible reaching value contains an authenticated
    /// producer.  This is used for fail-closed domain-taint checks: a
    /// condition-executed mask/offset is not a finite-domain proof, but any
    /// path from that definition to the real table index makes byte/relocation
    /// run fallbacks unsafe.
    MayDepend,
    /// Every feasible bit-pattern of the exact value at this use is strictly
    /// below UnsignedUpperBound.  This is a complete bit-vector proof over the
    /// resolver's CFG/lane-aware expression, not a sampled range or a table
    /// storage-capacity inference.  UnsignedUpperBound also carries the exact
    /// divisor for ExactUnsignedModuloRecipe queries and the exclusive finite
    /// envelope for UnsignedFeasibleSet queries.
    UnsignedLessThan,
    /// The exact candidate occurrence is present in the current resolver
    /// graph and resolves to a value.  A completed false result distinguishes
    /// an unreachable sibling consumer from a reachable but out-of-domain
    /// value when constructing a candidate-local finite-domain fixed point.
    ResolvableValue,
    /// Discover one pointer-width address at the exact use, then prove it
    /// against every feasible reaching value with the ordinary MustEqual
    /// matcher. Scalars and address fragments cannot propose an address.
    ConstantAddress,
    /// Every feasible value is below UnsignedUpperBound (at most
    /// limits::kMaxJumpTableFeasibleSetValues), and the exact feasible
    /// coordinates are returned in the query's JumpTableFeasibleSet result.
    /// One resolver DAG and symbolic context own the whole enumeration;
    /// coordinates are never inferred from physical storage capacity.
    UnsignedFeasibleSet,
    /// The candidate is the exact output occurrence of an unsigned remainder
    /// producer.  Resolve immediately after that definition and require the
    /// complete LLVM constant-division recipe for UnsignedUpperBound as the
    /// divisor.  This structural relation never falls back to a generic range
    /// solver: one wrong reciprocal, shift, dividend, or back-multiply fails.
    ExactUnsignedModuloRecipe,
    /// Candidate and its single alternative are exact frame-address operand
    /// uses.  Canonicalize both through CFG-aware SP/FP epochs and require
    /// equality after their explicit signed byte addends.
    SameCanonicalFrameAddress,
    /// Resolve one exact frame-memory slot immediately before Candidate's use.
    /// Every all-path first overlapping definition must be one of the exact
    /// authenticated STORE/memcpy writers carried by the query; calls,
    /// atomics, unknown aliases, partial writes, or an uninitialized arm fail.
    AuthenticatedFrameMemory,
    /// Resolve one exact frame-memory slot and require its value to equal one
    /// of Alternatives.  This is used to bind i386 outgoing stack arguments to
    /// the current CALL epoch rather than a lexical historical STORE.
    FrameMemoryMatches,
    /// Prove a finite set for an actual CFG predecessor join, retaining
    /// compound edge predicates on each incoming value. This guard fallback
    /// does not replace ordinary mask/group domain ownership or treat a
    /// logical predicate union as a control-flow join. Its envelope may reach
    /// limits::kMaxJumpTableJoinedDomainValues.
    JoinedUnsignedFeasibleSet,
    /// Bound all reaching scalar states, including loops and immutable table
    /// reads. The result mask is a conservative finite envelope, not a claim
    /// that every member is feasible. Unknown inputs stay unknown; exhausting
    /// the fixed point grants no domain. Provisional group edges cannot seed
    /// it.
    ReadonlyUnsignedEnvelope,
    /// Prove an unsigned upper bound using unsigned and compound path
    /// predicates. This grants neither a finite mask nor predecessor-join
    /// ownership. The caller separately authenticates memory and addresses.
    GuardedUnsignedLessThan,
    /// Discover one plain number of any width at the exact use, then prove it
    /// against every feasible reaching value. An address or a part of one is
    /// no number: its bits change when the program is linked again.
    ConstantNumber,
  };

  /// What the edges of a resolved jump say of the index it dispatched on:
  /// control reaches a target only where the index is the number of an entry
  /// that names the target.
  struct JumpTableEdgeFact {
    va_t Branch = InvalidVA;
    JumpTableValueOccurrence Index;
    /// Every target with the number of an entry that names it, in order.
    std::vector<std::pair<va_t, uint32_t>> Entries;

    bool operator==(const JumpTableEdgeFact &Other) const = default;
  };

  struct JumpTableValueQuery {
    NdVar Candidate = {};
    va_t UseAddr = InvalidVA;
    int UseSeq = -1;
    std::vector<JumpTableValueOccurrence> Alternatives;
    bool AllowZeroExtension = false;
    bool AllowSignExtension = false;
    /// The query's DefinedAtPoint alternatives are exact producer
    /// occurrences.  Compare those definitions as occurrence-local SSA roots
    /// without re-resolving their inputs.  Callers must separately
    /// authenticate the relation that grants each producer.
    /// A contained architectural register lane names the complete writer as
    /// its root, while comparisons retain the lane's exact offset and width.
    bool UseDefinedAlternativesAsOccurrenceRoots = false;
    /// The candidate is an exact i386 GOT-base use (an object's GOT-base
    /// model, or the GOT address a linked image records) whose reaching value
    /// may be reloaded from a caller-frame spill.  Calls, and stores through
    /// an address no current-frame address flows into, are transparent to
    /// that reload only after the value resolver proves that no current-frame
    /// address reaches a STORE, call argument, return, or side-effecting
    /// intrinsic in any block of the candidate graph that can reach the
    /// query's use (a block that cannot never runs before it).  This is
    /// deliberately query-local: ordinary frame-memory queries retain the
    /// opaque call and unknown-store barriers.
    bool AllowPrivateFrameMemoryAcrossCalls = false;
    JumpTableValueRelation Relation = JumpTableValueRelation::MustEqual;
    /// Range queries' exclusive upper bound, or
    /// ExactUnsignedModuloRecipe's exact divisor.
    uint64_t UnsignedUpperBound = 0;
    /// Do not apply the role-neutral architectural-address owner wildcard.
    /// Scalar-model certificates use this to require the exact raw-PC owner
    /// carried by their authenticated producer occurrence.
    bool RequireExactAddressOwner = false;
    /// Signed byte adjustments applied only by SameCanonicalFrameAddress.
    /// The candidate and its single alternative are both exact address-use
    /// occurrences; the shared point-sensitive frame resolver canonicalizes
    /// them to the incoming SP epoch before these addends are compared.
    int64_t FrameByteAddend = 0;
    int64_t AlternativeFrameByteAddend = 0;
    va_t FrameAddressUseAddr = InvalidVA;
    int FrameAddressUseSeq = -1;
    uint16_t FrameMemorySize = 0;
    std::vector<uint16_t> AlternativeFrameValueOffsets;
    std::vector<JumpTableValueOccurrence> AuthenticatedFrameStoreWriters;
    std::vector<JumpTableValueOccurrence> AuthenticatedFrameMemcpyWriters;
    /// Fold pure, exactly sized scalar AND/OR/SHL nodes while proving a
    /// constant at this use. Other relations retain producer identity.
    bool FoldScalarConstantOps = false;
    /// Other jumps, ordered by address, whose edges constrain the values of a
    /// JoinedUnsignedFeasibleSet query like a check does.
    std::vector<JumpTableEdgeFact> TableEdges;

    bool operator==(const JumpTableValueQuery &) const = default;
  };

  struct JumpTableFrameAddressUse {
    /// Exact operand use of a frame-derived address.  Frame addresses are not
    /// value definitions: the resolver must inspect the state immediately
    /// before the named LowIR operation.
    JumpTableValueOccurrence Use;
    int64_t ByteAddend = 0;

    bool operator==(const JumpTableFrameAddressUse &Other) const = default;
  };

  struct JumpTableFrameInitializerChunk {
    struct StaticSourcePiece {
      JumpTableValueOccurrence Value;
      JumpTableValueOccurrence Address;
      /// Exact loader-authenticated operation occurrence that materialized
      /// StaticAddress.  This is intentionally distinct from Address, which is
      /// the later LOAD address use: relocation-suppression may exempt only
      /// this candidate-specific producer, never every numeric occurrence of
      /// the same address.
      JumpTableValueOccurrence StaticAddressProducer;
      va_t StaticAddressFieldVA = InvalidVA;
      /// Exact target named by StaticAddressProducer.  A later LOAD may use an
      /// authenticated constant byte offset within the same owner, so this is
      /// intentionally distinct from the piece's effective StaticAddress.
      va_t StaticAddressProducerTargetVA = InvalidVA;
      va_t StaticAddress = InvalidVA;
      uint16_t ByteCount = 0;
      ConstantAddressProvenance StaticAddressProvenance =
          ConstantAddressProvenance::Unknown;
      va_t StaticAddressOwnerVA = InvalidVA;

      bool operator==(const StaticSourcePiece &Other) const = default;
    };

    /// Exact STORE or memcpy CALL that defines this positional chunk.
    JumpTableValueOccurrence Writer;
    JumpTableFrameAddressUse Destination;
    /// Exact stored-value use for STORE chunks.  memcpy chunks instead carry
    /// SourceAddress and Length at the authenticated CALL/ABI use point.
    JumpTableValueOccurrence StoredValue;
    JumpTableValueOccurrence SourceAddress;
    JumpTableValueOccurrence Length;
    JumpTableValueOccurrence LengthProducer;
    uint64_t ByteCount = 0;
    va_t StaticSourceAddress = InvalidVA;
    ConstantAddressProvenance StaticSourceProvenance =
        ConstantAddressProvenance::Unknown;
    va_t StaticSourceOwnerVA = InvalidVA;
    JumpTableValueOccurrence StaticSourceProducer;
    va_t StaticSourceFieldVA = InvalidVA;
    va_t StaticSourceProducerTargetVA = InvalidVA;
    bool IsMemcpy = false;
    /// Exact static LOAD outputs on which StoredValue depends.  These bind the
    /// positional source trace to occurrence-level value flow before any
    /// relocation consumer exemption is published.
    std::vector<StaticSourcePiece> StaticSources;

    bool
    operator==(const JumpTableFrameInitializerChunk &Other) const = default;
  };

  /// Occurrence-level bridge between a runtime stack-table LOAD and the
  /// STORE/memcpy destination that received its immutable initializer.  The
  /// runtime base remains distinct from the static BaseAddr used to decode
  /// entries.  Publication requires the shared CFG-aware frame resolver to
  /// prove every destination and the runtime base name the same incoming-SP
  /// epoch and byte coordinate.
  struct JumpTableFrameStorageRole {
    JumpTableFrameAddressUse RuntimeBase;
    JumpTableValueOccurrence CompleteAddress;
    std::vector<JumpTableFrameInitializerChunk> Initializers;

    bool operator==(const JumpTableFrameStorageRole &Other) const = default;
  };

  /// Exact two-add address form `runtime_base + index*scale + displacement`.
  /// ExpectedRuntimeBase is candidate evidence only; publication separately
  /// proves the base value at RuntimeBaseUse, the dynamic index, the scalar
  /// displacement, the complete-address definition, and the final LOAD use.
  struct JumpTableDisplacedAddressRole {
    JumpTableValueOccurrence RuntimeBaseUse;
    JumpTableValueOccurrence CompleteAddress;
    va_t ExpectedRuntimeBase = InvalidVA;
    int64_t ByteAddend = 0;

    bool operator==(const JumpTableDisplacedAddressRole &Other) const = default;
  };

  /// Occurrence-level certificate for one physical LOAD in a recovered table
  /// shape.  Composite tables carry one role per layer/run (for example the
  /// outer byte-index LOAD and inner address LOAD of a two-level dispatch).
  /// AddressScale is the byte multiplier in the actual LOAD address; an
  /// already pre-scaled byte offset therefore uses 1, independently of the
  /// table's entry width/physical stride.
  struct JumpTableLoadRole {
    JumpTableValueOccurrence Load;
    uint16_t LoadWidth = 0;
    std::vector<va_t> AllowedBases;
    JumpTableFrameStorageRole FrameStorage;
    JumpTableDisplacedAddressRole DisplacedAddress;
    std::vector<JumpTableValueOccurrence> Indices;
    /// Exact dynamic operand of the final table-address ADD.  For a scaled
    /// table this is the MULT/LEFT output; for a pre-scaled table it is the
    /// byte offset itself.  Composite selector consumers need this byte
    /// coordinate, not the logical slot index recorded in Indices.  An AArch64
    /// original indexed load has no address ADD: under a selected base this
    /// names the load's own raw index operand, a slot coordinate.
    JumpTableValueOccurrence AddressIndex;
    uint64_t AddressScale = 0;
    /// This LOAD uses a compile-time coordinate rather than a runtime table
    /// selector.  Its address role is still authenticated, but it must not
    /// participate in the common dynamic address-scale inference.
    bool IsLiteralCoordinate = false;
    uint32_t LiteralCoordinate = 0;
    bool AllowZeroExtension = false;
    bool AllowSignExtension = false;

    /// Exact runtime table-base SELECT, when present.  Keeping its condition
    /// and true/false arm mapping prevents a lexical sibling SELECT from
    /// reversing the two-table selector polarity in the emitter.
    bool HasBaseSelect = false;
    bool HasBaseMaskBlend = false;
    JumpTableValueOccurrence SelectedBase;
    JumpTableValueOccurrence SelectCondition;
    va_t TrueBase = 0;
    va_t FalseBase = 0;

    /// Exact `(A & M) | (B & ~M)` base merge.  The recorded input-side
    /// mapping keeps the positive-mask and negated-mask arms tied to their
    /// concrete table owners instead of treating {A,B} as an unordered set.
    JumpTableValueOccurrence PositiveBlendArm;
    JumpTableValueOccurrence NegativeBlendArm;
    JumpTableValueOccurrence PositiveMask;
    JumpTableValueOccurrence NegativeMask;
    uint8_t PositiveBlendInputSide = 0;
    uint8_t PositiveBaseInputSide = 0;
    uint8_t NegativeBaseInputSide = 0;

    bool operator==(const JumpTableLoadRole &Other) const = default;
  };

  struct JumpTableInfo {
    /// The state an ARM jump through the table runs in.  A bounded table can
    /// pass it to recursive descent only when every computed pointer selects
    /// that state.
    InstructionMode ExchangeMode = InstructionMode::Default;
    /// The jump keeps its state whatever bit 0 of the address says, as
    /// `mov pc, rN` does in Thumb code.
    bool KeepsState = false;
    std::optional<InstructionMode> boundedExchangeMode() const {
      if (ExchangeMode == InstructionMode::Default ||
          (!MaxEntries && RuntimeSlotIndices.empty()))
        return std::nullopt;
      return ExchangeMode;
    }
    va_t BaseAddr = 0;
    bool HasBaseAddr = false;
    void setBaseAddr(va_t Address) {
      BaseAddr = Address;
      HasBaseAddr = true;
    }
    uint16_t EntrySize = 0;
    /// Physical byte distance between adjacent entries.  Zero means packed
    /// entries and therefore uses EntrySize.
    uint64_t EntryStride = 0;
    uint32_t MaxEntries = 0;
    /// Number of physical slots authenticated by relocation/object storage.
    /// This is capacity only: it never proves that the runtime selector is in
    /// range.  MaxEntries is published only after an independent exact index
    /// domain (guard, mask, modulo, or composite recipe) is established.
    uint32_t PhysicalCapacity = 0;
    /// Exact anchor-bounded run of relative-code relocations at BaseAddr.
    /// This authenticates physical storage identity only; it never supplies a
    /// selector domain.  Proposal fixed-point code may use it to identify
    /// immutable sibling-edge certificates, while publication must still
    /// replay the complete target/address/domain proof on the final CFG.
    uint32_t ExactBoundedRelativeRelocationSlots = 0;
    bool IndexDomainAuthenticated = false;
    /// Exact proof witnesses retained so a provisional relocation-root
    /// suppression can be revalidated after final runtime slots shrink the
    /// candidate's ownership.  Capacity is never a substitute for any of
    /// these witnesses.
    uint32_t AuthenticatedGuardBound = 0;
    uint32_t AuthenticatedModuloBound = 0;
    /// Universal [0,N) envelope from an exact equal-width AND producer.
    /// Joint proofs may use this without asserting that every coordinate is
    /// reachable. It is independent of physical capacity and is replayed at
    /// the exact selector use after every proof-root refinement.
    uint32_t AuthenticatedDenseMaskBound = 0;
    std::vector<uint32_t> AuthenticatedMaskCoordinates;
    std::vector<JumpTableMaskKnownOneWitness>
        AuthenticatedMaskKnownOneWitnesses;
    /// Exact physical storage runs owned by this recovery.  Strategies with a
    /// single dispatch table may leave this empty and let extraction derive
    /// one range from BaseAddr/MaxEntries/EntryIndices.  Composite strategies
    /// must populate every disjoint run explicitly.
    std::vector<JumpTableStorageRange> StorageRanges;
    /// Exact whole-object identity of a relocation-backed table.  Runtime
    /// StorageRanges remain selector-domain-specific, so sparse and full
    /// dispatches over the same object can differ without losing this
    /// immutable physical identity.  Identity alone never authorizes
    /// relocation-root suppression; the final reachable-consumer audit does.
    std::optional<JumpTableStorageRange> ExactPhysicalStorageRange;
    /// Exact code-pointer relocation slots consumed exclusively by this
    /// dispatch.  Unlike StorageRanges, this is an occurrence-level permission
    /// to suppress an otherwise independent relocation root/mirror field.
    std::vector<va_t> SuppressibleRelocationSlots;
    bool IsRelative = false;
    bool IsSigned = false;

    /// Set when the entries are absolute code pointers identified by a run of
    /// loader-applied relocations (computed goto / threaded dispatch).  The run
    /// length gives the exact MaxEntries, so the comparison-guard bound search
    /// (which such a table lacks) is skipped.
    bool RelocAbsolute = false;

    /// Legacy layout marker retained for composite strategies whose runtime
    /// domain is independently authenticated.  A relocation run by itself is
    /// recorded only in PhysicalCapacity and must never set this flag.
    bool RelocBounded = false;

    /// Separate-anchor relative-table form.  This covers compact AArch64
    /// tables (`ldrb`/`ldrh` plus an ADR anchor) and PE tables of unsigned RVAs
    /// added to the exact image base.  Entries are read from BaseAddr but each
    /// target is `TargetBase + entry * EntryScale` rather than
    /// `BaseAddr + entry`.  HasTargetBase distinguishes this form from an
    /// ordinary table even when a relocatable image maps the anchor at the
    /// valid address zero.
    va_t TargetBase = 0;
    bool HasTargetBase = false;
    /// Linked x64 PE switch whose 32-bit unsigned entries are RVAs relative to
    /// the exact image base.  Kept distinct from generic compact relative
    /// tables so storage and relocation checks cannot infer this encoding from
    /// width alone.
    bool IsPEImageRelativeRVA = false;
    void setTargetBase(va_t Address) {
      TargetBase = Address;
      HasTargetBase = true;
    }
    uint32_t EntryScale = 1;

    /// Normalization parameters: table_index = (switch_var - NormBase) >>
    /// NormShift.
    int64_t NormBase = 0;
    uint32_t NormShift = 0;

    /// Stride of the switch variable deduced from AND masks or known-zero
    /// low bits.
    uint32_t Stride = 1;

    /// Set for a pre-scaled computed goto (the index register already holds the
    /// byte offset `entry * EntrySize`).  Propagated to JumpTable so the
    /// emitter dispatches on the resolver index register instead of the
    /// backward scan.
    bool PreScaledIndex = false;

    /// The recovered dispatch joins both runtime-indexed and literal-slot
    /// table loads in one spill/reload branch.  Its selector therefore cannot
    /// be represented by only the dynamic IndexValueAlternatives; extraction
    /// leaves selector references empty so the backend authenticates every
    /// predecessor and synthesizes the complete edge-merged index.
    bool UseSharedDispatchSelector = false;

    /// Runtime-selected table base: the dispatch loads from `(cond ? A :
    /// B)[idx]` with two adjacent code-pointer tables merged into one at
    /// BaseAddr; the emitter synthesizes the merged selector.  See JumpTable
    /// for details.
    bool TwoTableSelect = false;

    /// A composite detector recognized a distinguishing two-table/two-level
    /// dataflow shape.  If its occurrence, domain, or mutation certificate
    /// fails, generic single-table strategies must not recover only one arm or
    /// the inner table.
    bool CompositeShapeClaimed = false;

    /// Two-level (index-byte) table dispatch: a compact byte/halfword *index*
    /// table maps the switch variable to a small entry index, which then
    /// indexes the real address table — `target = jmptab[idxtab[switchvar]]`
    /// (the classic MSVC sparse-switch lowering).  The composed per-case
    /// targets are precomputed into ExplicitTargets (indexed by the switch
    /// variable, positions 0..N), and BaseAddr/EntrySize describe the *address*
    /// table (jmptab).  The emitter dispatches on IndexReg (the real switch
    /// variable that indexes idxtab), not on the intermediate table index.
    bool TwoLevelIndex = false;
    /// The index run (idxtab) of a two-level dispatch, set with TwoLevelIndex.
    /// Proof-state comparison need not compare it: the outer load role's base
    /// and width and the ExplicitTargets count determine it.
    std::optional<JumpTableStorageRange> TwoLevelIndexRange;
    /// Distance between the two merged tables in the selector's coordinate:
    /// entries(lo) * EntrySize for a byte offset, entries(lo) for a slot index.
    uint32_t TwoTableOffset = 0;
    /// Whether the higher table is selected by the positive (M / SELECT-true)
    /// arm.
    bool TwoTableHiPositive = false;

    /// Set when a stack-materialised computed-goto table is overwritten after
    /// its constant initializer copy with non-positional values (a runtime
    /// table permutation), so the static targets no longer match the runtime
    /// mapping. Propagated to JumpTable::MutatedUnsafe; the emitter traps
    /// rather than dispatching on a stale index->target map.  See JumpTable for
    /// details.
    bool MutatedUnsafe = false;

    /// Register holding the table index, when known from the load address.
    /// Used to confine guard-bound analysis to the switch variable so that
    /// unrelated masks (e.g. parity-flag `and x,1`) are not mistaken for the
    /// table bound.
    uint64_t IndexReg = InvalidVA;

    /// Exact register/temp view consumed by the table-address index expression,
    /// together with that operand's LowIR use point.  Offset-only register
    /// names are not value identities: W1 and X1 have different views, AH is a
    /// distinct lane, and one physical register can have several lifetimes in
    /// the same block.  Keeping the exact NdVar also retains explicit
    /// zero/sign-extension and subpiece semantics in the reaching-value proof.
    NdVar IndexValueAtUse = {};
    va_t IndexUseAddr = InvalidVA;
    int IndexUseSeq = -1;
    /// Internal comparison mode used by occurrence-level target provenance:
    /// IndexValueAtUse denotes the output defined by the operation at the
    /// point, so resolution begins immediately after it.  Normal table-index
    /// evidence denotes an input and leaves this false.
    bool IndexValueDefinedAtUse = false;
    /// Optional set form used by the shared target-origin proof.  A value at a
    /// CFG join is accepted only when every merge arm resolves to one of these
    /// authenticated occurrences.
    std::vector<JumpTableValueOccurrence> IndexValueAlternatives;

    /// Exact table LOAD point.  This is distinct from IndexUseAddr: a compiler
    /// may materialize the scaled address, clobber the source register, and
    /// only then issue the LOAD.  Guard control/dominance is checked against
    /// the memory access, while value identity is checked at IndexUseAddr.
    va_t TableLoadAddr = InvalidVA;
    int TableLoadSeq = -1;

    /// Exact LOAD occurrence whose value participates in the actual indirect
    /// branch target.  This differs from TableLoadAddr for a two-level table:
    /// the outer index-table LOAD is where the guard applies, while the inner
    /// address-table LOAD produces the target.  Every publishing strategy must
    /// fill this occurrence and pass the shared branch-target dependency proof.
    std::vector<JumpTableValueOccurrence> TargetLoads;

    /// Strategy-local bridge between static target-decoding storage and the
    /// exact runtime frame mirror.  BaseAddr remains the static initializer VA;
    /// this role authorizes the different LOAD base only after point-sensitive
    /// frame-root/epoch equality, index, displacement, and LOAD-use proofs.
    JumpTableFrameStorageRole AuthenticatedFrameStorage;

    /// Non-frame counterpart for a displaced indexed LOAD.  BaseAddr remains
    /// the final physical table owner; this role preserves the exact inner
    /// runtime-base use and outer displacement needed to prove that address.
    JumpTableDisplacedAddressRole AuthenticatedDisplacedAddress;

    /// Exact reads of BaseAddr's static storage that were proven to initialize
    /// an authenticated runtime mirror.  Relocation-suppression arbitration
    /// excludes only these use occurrences; another LOAD/CALL/escape of the
    /// same object still vetoes suppression and preserves its code roots.
    std::vector<JumpTableValueOccurrence> AuthenticatedStorageConsumers;

    /// Exact address roles for every table LOAD that participates in the
    /// recovered shape.  TargetLoads proves value-flow into INDIR_BR;
    /// LoadRoles independently proves that those occurrences (and any outer
    /// index LOAD) read the declared physical table at the declared index.
    std::vector<JumpTableLoadRole> LoadRoles;

    /// The actual table slot index of each kept target, in Targets order.  A
    /// bounded table may skip don't-care slots whose entry points outside the
    /// function (a peeled switch clang proved unreachable points its dead cases
    /// past the function), so the kept targets are *not* always at consecutive
    /// indices — recoverCaseLabels must use these real indices for case values
    /// rather than the compacted Targets position.
    std::vector<uint32_t> EntryIndices;

    /// Exact runtime selector coordinates and their corresponding physical
    /// table slots.  A mask such as `x & 0x1e` has coordinates/slots
    /// {0,2,...,30}; an already pre-scaled `x & 0x38` has coordinates
    /// {0,8,...,56} but packed physical slots {0,1,...,7}.  Keeping the two
    /// domains separate avoids treating a coordinate cover as an entry count.
    /// Both vectors are ordered, unique, and have identical sizes.
    std::vector<uint32_t> RuntimeCaseLabels;
    std::vector<uint32_t> RuntimeSlotIndices;

    /// The complete, ordered target set of a table whose entries do not lie in
    /// one contiguous run and therefore cannot be reconstructed by a single
    /// base+offset read (a runtime-selected `cond ? A : B` dispatch over two
    /// *non-adjacent* code-pointer tables: positions [0,N) are the lower
    /// table's targets, [N,2N) the higher table's).  When non-empty,
    /// resolveJumpTable uses it verbatim and skips the contiguous-read /
    /// guard / emulation machinery, all of which assume a single base.
    std::vector<va_t> ExplicitTargets;

    /// Precise modular-arithmetic value range for the switch variable.
    /// When non-empty, MaxEntries is derived from this range.
    CircleRange GuardRange;

    /// This recovery consumed a whole-CFG reaching-value / dominance proof.
    /// Such a result is provisional while newly discovered table targets can
    /// still add predecessors or backedges.  multiStageResolve revalidates it
    /// after every CFG extension until the target sets reach a fixed point.
    bool RequiresCompleteCFGProof = false;

    /// At least one conditional branch controls the table LOAD in the complete
    /// resolver CFG.  If none of those branches can be tied to the exact index
    /// value, an unbounded read may not substitute for the missing proof.
    bool HasControllingGuard = false;

    /// The precise guard proof did not complete because its CFG, value query,
    /// solver, or bounded work allowance was incomplete.  This is distinct
    /// from a completed semantic rejection and always preserves the original
    /// indirect branch fail-closed.
    bool IncompleteGuardDomain = false;

    /// The complete guard expression was tied to the exact selector, but its
    /// bit-domain is not a dense zero-based prefix (for example a periodic
    /// alias or an admitted signed-negative half-domain).  Physical storage
    /// cannot authenticate a switch from this fact; an independently exact
    /// all-callable object may nevertheless remain an ordinary tail callback.
    bool SemanticGuardDomainAmbiguous = false;

    bool operator==(const JumpTableInfo &Other) const = default;
  };

  static std::optional<JumpTableStorageRange>
  implicitJumpTableStorageRange(const JumpTableInfo &Info, size_t TargetCount);

  /// Scratch-only assumptions for bounded joint finite table proofs.
  /// They are never published as prior role/storage certificates. EmptyEdges
  /// removes every group edge for a hypothesis-free seed query.
  struct FiniteJumpTableSourceSnapshot;
  struct FiniteJumpTableJointProof {
    // Coordinate membership is a numerical theorem, not input known bits or
    // a negative dependency/origin certificate.
    std::map<va_t, std::vector<uint32_t>> Domains;
    std::map<va_t, std::vector<va_t>> PhysicalTargets;
    std::map<va_t, std::vector<va_t>> HypothesisEdges;
    std::map<va_t, std::vector<va_t>> RestrictedEdges;
    std::set<va_t> Roots;
    std::map<va_t, JumpTableValueOccurrence> Indices;
    std::map<va_t, JumpTableLoadRole> LoadRoles;
    std::map<va_t, JumpTableValueOccurrence> TargetUses;
    std::shared_ptr<const FiniteJumpTableSourceSnapshot> Source;
  };
  struct FiniteJumpTableRoundCertificate {
    // A complete all-consumer certificate belongs to exactly one immutable
    // group round. The next round uses a different edge/role hypothesis and
    // starts with an empty certificate.
    std::map<va_t, std::vector<uint32_t>> Domains;
    std::map<va_t, std::vector<va_t>> PhysicalTargets;
    std::map<va_t, std::vector<va_t>> HypothesisEdges;
    std::set<va_t> Roots;
    /// Exact use points for hypothesis-free absolute selector seeds.
    std::map<va_t, JumpTableValueOccurrence> Indices;
    /// Complete i386 joint numerical result; committed only after all members
    /// replay on the restricted owner graph. Never reused across source input
    /// changes, even when roots and physical target vectors are identical.
    std::shared_ptr<const FiniteJumpTableJointProof> JointProof;
  };
  struct GuardedJumpTableGroupProofContext {
    std::set<va_t> Roots;
    std::map<va_t, std::vector<va_t>> Edges;
    std::map<va_t, std::vector<va_t>> EmptyEdges;
    /// Borrowed only for the consumer audit's exact sibling LOAD exemption.
    /// Every member reads the same complete preceding phase; the owning map
    /// outlives all scratch builders and is replaced only between phases.
    /// No selector, target, root, or ownership proof may borrow these results.
    const std::map<va_t, JumpTableInfo> *ConsumerRoleInfos = nullptr;
    /// Borrowed from the enclosing round; never retained by a proposal.
    FiniteJumpTableRoundCertificate *FiniteRoundCertificate = nullptr;

    bool
    operator==(const GuardedJumpTableGroupProofContext &Other) const = default;
  };
  enum class GuardedJumpTableGroupKind : uint8_t {
    DenseGuard,
    FiniteAdjacentGOTOFF,
    FiniteAbsolute,
  };
  struct GuardedJumpTableGroupKey {
    va_t OwnerBegin = InvalidVA;
    va_t OwnerEnd = InvalidVA;
    std::array<va_t, 8> Members{};
    size_t MemberCount = 0;
    GuardedJumpTableGroupKind Kind = GuardedJumpTableGroupKind::DenseGuard;
    bool operator==(const GuardedJumpTableGroupKey &) const = default;
  };
  struct GuardedJumpTableGroupState {
    GuardedJumpTableGroupKey Key;
    std::map<va_t, JumpTableInfo> Infos;
    std::map<va_t, std::vector<va_t>> Targets;
    bool Published = false;

    bool operator==(const GuardedJumpTableGroupState &Other) const = default;
  };
  std::optional<GuardedJumpTableGroupProofContext> GuardedGroupProofContext;
  std::optional<GuardedJumpTableGroupKey> GuardedGroupIdentity;
  std::optional<GuardedJumpTableGroupState> GuardedGroupState;
  bool GuardedGroupRejected = false;
  bool ExhaustPublishedJumpTableGroupCommitTailForTesting = false;
  bool RevokePublishedJumpTableGroupOwnerForTesting = false;
  JumpTableGroupLifecycleStateForTesting JumpTableGroupLifecycleForTesting;

  std::optional<bool> compareJumpTableInfo(const JumpTableInfo &Left,
                                           const JumpTableInfo &Right,
                                           size_t &Remaining) const;
  bool prepayJumpTableInfoCopy(const JumpTableInfo &Info, size_t Copies);
  bool copyGuardedGroupProofSnapshot(
      CFGBuilder &Scratch, const GuardedJumpTableGroupProofContext &Context);
  std::shared_ptr<const FiniteJumpTableSourceSnapshot>
  freezeFiniteJumpTableSource(size_t &Remaining, bool &Incomplete) const;
  bool finiteJumpTableJointProofMatches(
      const FiniteJumpTableJointProof &Proof, const InsnRecord &Rec,
      const JumpTableInfo &Info, const std::vector<va_t> &PhysicalTargets,
      size_t &Remaining, bool &Incomplete) const;
  /// Decode authenticated physical case targets into a private, budgeted CFG
  /// snapshot for a finite-domain induction query.  The snapshot may describe
  /// hypothetical control flow only through the caller's query overrides;
  /// this method never publishes a table edge or a proposal in the owner.
  bool prepareCandidateFiniteProofScratch(
      CFGBuilder &Scratch, const std::vector<va_t> &PhysicalTargets,
      size_t *EvidenceBudget, bool *AnalysisIncomplete) const;
  /// Prove exact i386 GOTOFF consumers over one private physical successor
  /// over-approximation, including both pairs when two tables are adjacent.
  /// Return each branch's separate finite runtime coordinates only after
  /// replaying every pair on the frozen owner graph.
  bool proveCandidateFiniteAbsoluteSiblings(
      CFGBuilder &Scratch, const InsnRecord &Current, const JumpTableInfo &Info,
      const std::vector<va_t> &PhysicalTargets,
      FiniteJumpTableJointProof &Proof, size_t *EvidenceBudget,
      bool *AnalysisIncomplete) const;
  uint32_t proveGroupDenseMaskBound(const InsnRecord &Rec,
                                    const JumpTableInfo &Info,
                                    size_t *AggregateEvidenceBudget,
                                    bool &Incomplete);
  bool recoverGuardedJumpTableGroup(const BinaryImage &Img, LowFunc &Func,
                                    llvm::ArrayRef<va_t> Candidates,
                                    bool &MadeProgress,
                                    bool &MetadataRefreshed);
  bool recoverFiniteAbsoluteJumpTableGroup(const BinaryImage &Img,
                                           LowFunc &Func,
                                           llvm::ArrayRef<va_t> Candidates,
                                           bool &MadeProgress,
                                           bool &MetadataRefreshed);
  std::optional<std::vector<uint32_t>> replayFiniteAbsoluteGroupDomain(
      const InsnRecord &Rec, const JumpTableInfo &Info, size_t *EvidenceBudget,
      bool &Incomplete) const;
  bool guardedGroupContains(va_t Branch) const;
  bool finiteGOTOFFGroupClaimed() const;
  bool finiteAbsoluteGroupClaimed() const;
  bool guardedGroupIsComplete() const;
  bool guardedGroupHasNoLiveMembers() const;
  void closeGuardedGroupOwners(std::set<va_t> &Owners) const;
  void withdrawGuardedJumpTableGroup(bool Reject);
  void markGuardedJumpTableGroupIncomplete(llvm::ArrayRef<va_t> Members = {});

  bool sliceBackForTableBase(const InsnRecord &Rec, JumpTableInfo &Info);
  bool inferBoundsFromGuard(const InsnRecord &Rec, JumpTableInfo &Info);
  bool inferBoundsFromCFGGuards(const InsnRecord &Rec, JumpTableInfo &Info);
  void collectPredBlocks(va_t TargetBlockStart, const std::set<va_t> &Visited,
                         std::vector<va_t> &Out) const;
  bool tryRelativeTable(const BinaryImage &Img, const InsnRecord &Rec,
                        JumpTableInfo &Info);
  bool tryCrossInstrRelativeTable(const BinaryImage &Img, const InsnRecord &Rec,
                                  JumpTableInfo &Info,
                                  size_t *CandidateEvidenceBudget) const;
  // Detect a constant-base absolute code-pointer table (`jmp *tab(,idx,W)`, the
  // non-PIC computed-goto / dense-switch shape) whose table load is decoupled
  // from the indirect branch by an -O0 spill/reload relay — the loaded target
  // is stored to a frame slot and the branch reloads it, so the table load and
  // the branch live in different instructions.  The table base is the constant
  // operand of the load-address `base + idx*W` sum; because it is a folded
  // constant (not a register), analyzeTableLoadAddr rejects it and
  // sliceBackForTableBase (which sees only the branch's own instruction) never
  // reaches it, so the dispatch would otherwise degrade to an indirect tail
  // call.  Recovery is gated on a run of absolute code-pointer relocations at
  // the base — the verifiable label-table signature no ordinary pointer load or
  // function-pointer tail call shares.  Only the table base, entry width, and
  // index register are recovered here; guard and normalization analysis is left
  // to the shared downstream flow, so a guarded switch keeps its (possibly
  // signed/offset) case labels while an unguarded computed goto is bounded by
  // the reloc run.  Handles both a single decoupled goto site (single-
  // predecessor relay) and a shared multi-site dispatch where several goto-site
  // predecessors read one common table.  RequireCurrentBranchLoad retains
  // lexical definitions through Rec but considers only the exact pointer LOAD
  // that feeds Rec's branch in the same basic block, so an earlier materialized
  // base is available without borrowing a sibling's table model.
  // RequireExactGroupAnchor makes enrichment of an already recovered candidate
  // a no-op unless that exact local or predecessor relay exists.
  bool tryConstBaseAbsoluteTable(
      const BinaryImage &Img, const InsnRecord &Rec, JumpTableInfo &Info,
      JumpTableExactConsumerGroup *ExactConsumerGroup, bool *ShapeClaimed,
      size_t *EvidenceBudget, bool *AnalysisComplete,
      bool ScanExactGroup = true, bool RequireCurrentBranchLoad = false,
      bool RequireExactGroupAnchor = false) const;
  /// When the table index register is a reload of a stack-spilled value
  /// (`str rX,[sp,#k]; ... ldr rIdx,[sp,#k]`, the -O0 shape where the guarded
  /// switch variable is spilled before the dispatch block), trace it back to
  /// the register stored to the same slot so guard/mask bound analysis keyed on
  /// the index register connects to the `cmp`/`and` on the original variable.
  /// Returns IndexReg unchanged when no unique frame-slot spill feeds it.
  uint64_t forwardIndexThroughStackSpill(const std::vector<LowOp> &BlockOps,
                                         int LoadIdx, uint64_t IndexReg,
                                         va_t BlkStart) const;
  /// A computed-goto whose label table is a *local* (non-`static`) array is
  /// materialised on the stack at -O0: clang copies the read-only initializer
  /// run (which carries the absolute code-pointer relocations) into a frame
  /// slot, then dispatches `ldr xT,[sp+slot, idx, scale]`.  The table-base
  /// register thus folds to a stack address (no segment), so the normal
  /// reloc-run resolution in tryCrossInstrRelativeTable cannot anchor on it.
  /// Given the resolved (frame) base register at the table load, trace the slot
  /// back to the STORE that initialised it from a constant `__const`/`.rodata`
  /// source and return that source VA — the real table base whose code-pointer
  /// reloc run bounds and decodes the targets.  Returns InvalidVA when the base
  /// is not a frame slot or no constant-source init store feeds it.
  /// \p MutatedOut (when non-null) is set true if the recovered stack table is
  /// overwritten after its constant initializer with non-positional values (a
  /// runtime permutation), making the static targets unsound for index
  /// dispatch.
  /// \p TableDisp is the constant load displacement that, added to the frame
  /// slot the base register resolves to, gives the table base offset.  It is 0
  /// on AArch64 (the offset is folded into the base register via `add
  /// xB,sp,#k`) and the load displacement on x86-64/i386 -O0 (`mov
  /// (%rbp,%idx,8),-0x30`, where analyzeTableLoadAddr reports base=rbp and
  /// Disp=-0x30).
  va_t resolveStackMaterializedTableSource(
      const BinaryImage &Img, const InsnRecord &Rec,
      const std::vector<LowOp> &Ops, int LoadIdx, uint64_t BaseReg,
      uint16_t LoadWidth, int64_t TableDisp, bool *MutatedOut = nullptr,
      std::vector<JumpTableFrameInitializerChunk> *InitializersOut = nullptr,
      std::vector<JumpTableValueOccurrence> *StorageConsumersOut =
          nullptr) const;
  bool tryCompactTable(const BinaryImage &Img, const InsnRecord &Rec,
                       JumpTableInfo &Info,
                       size_t *CandidateEvidenceBudget) const;
  bool analyzeTableLoadAddr(
      const std::vector<LowOp> &Ops, int FromIdx, const NdVar &AddrV,
      uint64_t &BaseReg, uint64_t &IndexReg, bool &HasScaledIndex,
      uint64_t &Disp, NdVar *IndexValue = nullptr, va_t *IndexUseAddr = nullptr,
      int *IndexUseSeq = nullptr,
      JumpTableValueOccurrence *AddressOccurrence = nullptr,
      JumpTableFrameAddressUse *FrameRuntimeBase = nullptr) const;
  /// Bind one i386 ELF GOTOFF constant input to its unique decoded operand,
  /// relocation field, owner, and LowIR occurrence.  A numerically equal
  /// scalar or generic R_386_32 field is not interchangeable with this proof.
  bool isExactI386GOTOFFInput(const LowOp &Add, int ConstantSide) const;
  /// Whether the jump \p Rec computes its target, within its own block, from
  /// a word that a LOAD reads through an exact R_386_GOTOFF field out of
  /// code-pointer slots holding labels inside the current function.  Such a
  /// jump is a dispatch among those labels and no function-pointer tail call,
  /// whether or not the GOT base its LOAD and its target add is ever proved.
  /// The answer is where those slots start; it names no targets and proves no
  /// base.
  std::optional<va_t>
  jumpReadsOwnLabelsThroughI386GOTOFF(const InsnRecord &Rec) const;
  /// Prove that the selected input of \p Use must reach an authenticated
  /// I386ELFGOTBaseZero scalar-model output on every CFG path.  The table base
  /// participates in the candidate-local proof-root/cache identity.
  bool exactI386ModelZeroReaches(const LowOp &Use, int BaseSide,
                                 va_t TableBase) const;
  // Detect a size-optimized computed goto whose entry-size scale is folded into
  // the index (`shr idx,3; and idx,0x38; jmp *(table,idx)` — scale 1, the index
  // is already a byte offset).  Such a load carries no INT_MULT/INT_LEFT for
  // analyzeTableLoadAddr to anchor on, so it is matched here, gated on a run of
  // absolute code-pointer relocations at the folded base — the verifiable
  // signature of a label table that no plain pointer load or tail call shares.
  bool detectUnscaledRelocTableLoad(
      const BinaryImage &Img, const InsnRecord &Rec, uint64_t &BaseReg,
      uint64_t &IndexReg, uint16_t &LoadWidth, uint64_t &Disp, va_t &TableAddr,
      NdVar *LoadOutput = nullptr, va_t *LoadAddr = nullptr,
      int *LoadSeq = nullptr, NdVar *IndexValue = nullptr,
      va_t *IndexUseAddr = nullptr, int *IndexUseSeq = nullptr,
      size_t *CandidateEvidenceBudget = nullptr,
      bool *AnalysisComplete = nullptr,
      ResolverQueryScope *ReadOnlyScope = nullptr) const;
  // Detect a runtime-selected table base (`base = cond ? A : B; jmp
  // *base[idx]`), where A and B are two adjacent code-pointer tables (clang
  // lowers a computed goto whose label table is chosen at runtime, e.g. `tbl =
  // c ? A : B`).  Folds both table addresses out of the
  // CMOV/CSEL/conditional-MOV select (a clean SELECT or an `(A&M)|(B&~M)` mask
  // blend), verifies their relocation runs are adjacent, and merges them into
  // one table at min(A,B).  The emitter rebuilds the runtime base select as a
  // single switch over the merged byte-offset index.
  bool tryTwoTableSelect(const BinaryImage &Img, const InsnRecord &Rec,
                         JumpTableInfo &Info, size_t *CandidateEvidenceBudget,
                         bool *AnalysisComplete) const;
  // Detect a two-level "index-byte" table (the classic MSVC sparse-switch
  // lowering): a compact byte/halfword index table maps the switch variable to
  // a small entry index, which then indexes the real address table
  // (`target = jmptab[idxtab[switchvar]]`).  Both loads are chained through the
  // dispatch, the address table (jmptab) carries a code-pointer relocation run,
  // and the index table (idxtab) holds byte/halfword entries all bounded by the
  // jmptab run length.  Composes the per-case target for each switch value into
  // Info.ExplicitTargets and dispatches on the real switch variable.
  bool tryTwoLevelIndexTable(const BinaryImage &Img, const InsnRecord &Rec,
                             JumpTableInfo &Info,
                             size_t *CandidateEvidenceBudget) const;
  // Decompose an index-table load address (`idxtab + switchvar[*scale]`) into
  // the folded constant table base, the index register, and the index scale
  // (1 for a byte index table, the entry width for a halfword one).  Tolerates
  // an unscaled index, which analyzeTableLoadAddr rejects.  Used by
  // tryTwoLevelIndexTable.
  bool decomposeIndexTableLoadAddr(
      const BinaryImage &Img, const InsnRecord &Rec,
      const std::vector<LowOp> &Ops, int LoadIdx, uint16_t EntryWidth,
      va_t &TableAddr, uint64_t &IndexReg, uint32_t &Scale,
      NdVar *IndexValue = nullptr, va_t *IndexUseAddr = nullptr,
      int *IndexUseSeq = nullptr, std::function<bool(size_t)> ConsumeWork = {},
      JumpTableDisplacedAddressRole *Displaced = nullptr,
      size_t *CandidateEvidenceBudget = nullptr,
      bool *BaseAnalysisComplete = nullptr,
      ResolverQueryScope *ReadOnlyScope = nullptr) const;
  /// Fold a register to a loader-mapped address.  Callers may explicitly admit
  /// an unmapped scalar candidate, while the narrower COFF exception admits
  /// only the exact PE image base.  Both exceptions still require
  /// point-sensitive address authentication before publication.
  std::optional<uint64_t>
  foldRegConstant(const BinaryImage &Img, const InsnRecord &Rec, uint64_t Reg,
                  va_t CutoffAddr = InvalidVA,
                  std::function<bool(size_t)> ConsumeWork = {},
                  bool RequireMappedValue = true,
                  bool AllowUnmappedCOFFImageBase = false) const;
  /// Prefer the exact CFG address, retaining legacy folding only after a
  /// completed query supplies none. Legacy results remain candidates for the
  /// ordinary final address-role proof, never a substitute for that proof.
  std::optional<va_t>
  foldTableAddressAtUse(const BinaryImage &Img, const InsnRecord &Rec,
                        const JumpTableValueOccurrence &Use, uint64_t LegacyReg,
                        va_t LegacyCutoff, size_t *CandidateEvidenceBudget,
                        bool &AnalysisComplete,
                        bool AllowUnmappedCOFFImageBase = false,
                        ResolverQueryScope *ReadOnlyScope = nullptr) const;
  bool tryARMTableBranch(const BinaryImage &Img, const InsnRecord &Rec,
                         JumpTableInfo &Info, size_t *CandidateEvidenceBudget,
                         bool InlinePCOnly = false) const;
  bool tryDualPathRecovery(const InsnRecord &Rec, JumpTableInfo &Info);
  bool inferBoundsFromUnrolledGuard(const InsnRecord &Rec, JumpTableInfo &Info);
  /// Recover the entry count by propagating a range guard's implied value
  /// range backward, through the index's own normalization arithmetic, onto
  /// the table index register.  This is the last-resort guard strategy: it
  /// fires only when the direct comparison matchers found no bound, and it
  /// handles guards written against a shift/multiply/mask/offset-normalized
  /// form of the index (`t = idx>>k; cmp t,N`) that a value-preserving
  /// copy-chain match cannot reach.  Since the index register is by
  /// construction the value that scales the table address, the size of the
  /// range that lands on it is the exact number of entries.
  bool inferBoundsFromRangePullback(const InsnRecord &Rec, JumpTableInfo &Info);
  /// Recover the entry count from a range guard that constrains a *different*
  /// reload of the switch variable than the one feeding the table index.  At
  /// -O0 the switch variable is spilled and reloaded twice — once into the
  /// register the `cmp` guards (`ldr rG,[sp,#k]; cmp rG,N`) and again into the
  /// register that scales the table (`ldr rIdx,[sp,#k]; ldr t,[tab,rIdx,4]`).
  /// No value-preserving copy chain links rG to rIdx, so the register-identity
  /// matchers (findBestBound / refineRangeFromGuards / range-pullback) never
  /// see that the guard bounds the index.  But both registers are loaded from
  /// the same location, so — provided nothing writes that location between the
  /// two loads — they hold the same value and the guard bounds the index.  This
  /// is the last-resort guard strategy: it runs only after every register-keyed
  /// matcher failed, so it can only add a bound.  Soundness rests on exact
  /// value equivalence (identical load address + no intervening aliasing store)
  /// and a check that the comparison actually reaches a conditional branch.
  bool inferBoundsFromLoadAliasGuard(const InsnRecord &Rec,
                                     JumpTableInfo &Info);
  /// Bound a computed-goto index of the form
  /// `idx = bt(pc, mask) ? K : pg[pc]` when the bit-test is a compile-time
  /// specialization of `if (pg[pc] > K) idx = K`.  Verified against the
  /// concrete program bytes and mask; sets MaxEntries = K+1.
  bool inferBoundsFromBitTestClamp(const BinaryImage &Img,
                                   const InsnRecord &Rec, JumpTableInfo &Info);
  bool inferBoundsFromModulo(
      const BinaryImage &Img, const InsnRecord &Rec, JumpTableInfo &Info,
      size_t *AggregateEvidenceBudget, bool *EvidenceIncomplete = nullptr,
      bool RequireProducerReachability = false,
      const std::vector<va_t> *CandidateTargetsOverride = nullptr,
      const std::set<va_t> *ReachableInstructions = nullptr,
      bool AllowFixedPointBootstrap = true,
      std::vector<JumpTableValueOccurrence> *AuthenticatedProducers = nullptr,
      uint32_t RequiredProducerBound = 0,
      const std::vector<JumpTableValueOccurrence> *RequiredProducers = nullptr,
      bool RestrictProducerDiscovery = false,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides = nullptr,
      bool RetainProvisionalRelativeEdges = false);
  /// Recover the entry count from an AND mask that confines the table index.
  /// By default only a clean contiguous low-bit mask (`2^k - 1`) is accepted,
  /// since it exactly bounds the index to [0, 2^k).  With \p AllowNonContiguous
  /// set, an arbitrary mask supplies its exact raw-coordinate span [0,M], which
  /// bounds a `switch(x & M)` table whose M is not `2^k - 1` (the table is then
  /// dense over the raw index with filler in the gaps).  When that form
  /// supplies the returned proof, \p UsedNonContiguous is set so consumers do
  /// not mistake its zero-bit gaps for a case-label stride.  A provisional
  /// pass may bootstrap a cyclic dispatch from a dense constant selector arm;
  /// replay after provisional table edges exist sets
  /// \p RequireProducerReachability so at least one feasible reaching value
  /// must contain the authenticated mask occurrence.  A non-null
  /// \p CertifiedSiblingRuntimeStorage may replace only the exact physical-
  /// boundary qualification for the singleton gate.  It never grants storage
  /// ownership, strong-role arbitration, or relocation-root suppression.  A
  /// non-null
  /// \p ExactFiniteRelativeSingletonTarget additionally authorizes returning a
  /// one-shot relative dispatch's exact finite singleton target, but only
  /// after its destination graph is closed and proves it cannot return to the
  /// same branch.  ExactFiniteRelativeClosureUnknown distinguishes a
  /// sound bootstrap edge whose destination graph is not yet closed from an
  /// exhausted or disproved domain; callers may retain that edge only in the
  /// next immutable proposal universe and must not publish a partial domain.
  /// A complete published runtime range can be replayed only with its exact
  /// prior target vector and a closed current CFG; its physical size is not
  /// itself a selector-domain proof.
  uint32_t inferBoundsFromMask(
      const InsnRecord &Rec, const JumpTableInfo &Info,
      bool AllowNonContiguous = false, bool *IncompleteIndexDomain = nullptr,
      bool *UsedNonContiguous = nullptr,
      std::vector<uint32_t> *FeasibleCoordinates = nullptr,
      std::vector<JumpTableMaskKnownOneWitness> *KnownOneWitnesses = nullptr,
      bool RequireProducerReachability = false,
      const std::vector<va_t> *CandidateTargetsOverride = nullptr,
      const std::set<va_t> *ReachableInstructions = nullptr,
      bool AllowFixedPointBootstrap = true, bool AllowRawDenseShortcut = true,
      size_t *AggregateEvidenceBudget = nullptr,
      bool *SemanticIndexDomainAmbiguous = nullptr,
      const JumpTableExactConsumerGroup *ExactConsumerGroup = nullptr,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides = nullptr,
      const JumpTableStorageRange *CertifiedSiblingRuntimeStorage = nullptr,
      std::optional<va_t> *ExactFiniteRelativeSingletonTarget = nullptr,
      bool *ExactFiniteRelativeClosureUnknown = nullptr,
      bool RetainProvisionalRelativeEdges = false,
      bool AllowInlineZeroCapacityBoundedReplay = false,
      // A mapped inline ceiling is exclusively a finite-domain search bound.
      // It does not authenticate table storage or indirect-branch identity.
      uint32_t InlineRelativeReadableCapacity = 0,
      const JumpTableStorageRange *OwnPublishedRuntimeStorage = nullptr) const;
  struct ExactFiniteAbsoluteSingletonProof {
    uint32_t Coordinate = 0;
    va_t Target = InvalidVA;
    JumpTableStorageRange PhysicalStorage;
  };
  /// The absolute singleton output is minted only by the paired, closed-world
  /// finite proof. Keep the ordinary signature for other resolver callers.
  uint32_t inferBoundsFromMaskWithAbsoluteProof(
      const InsnRecord &Rec, const JumpTableInfo &Info, bool AllowNonContiguous,
      bool *IncompleteIndexDomain, bool *UsedNonContiguous,
      std::vector<uint32_t> *FeasibleCoordinates,
      std::vector<JumpTableMaskKnownOneWitness> *KnownOneWitnesses,
      bool RequireProducerReachability,
      const std::vector<va_t> *CandidateTargetsOverride,
      const std::set<va_t> *ReachableInstructions,
      bool AllowFixedPointBootstrap, bool AllowRawDenseShortcut,
      size_t *AggregateEvidenceBudget, bool *SemanticIndexDomainAmbiguous,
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
      const;
  void detectNormalization(const InsnRecord &Rec, JumpTableInfo &Info);
  void detectStride(const InsnRecord &Rec, JumpTableInfo &Info);
  bool recoverCaseLabels(JumpTable &JT, const JumpTableInfo &Info) const;
  enum class JumpTableTargetReadPolicy {
    SwitchPublication,
    PhysicalBranchIdentity,
  };
  std::vector<va_t>
  readTableEntries(const BinaryImage &Img, const JumpTableInfo &Info,
                   std::vector<uint32_t> *KeptIndices = nullptr,
                   JumpTableTargetReadPolicy Policy =
                       JumpTableTargetReadPolicy::SwitchPublication) const;
  /// Emulate the dispatch arithmetic to recover targets, sidestepping static
  /// entry-layout classification.  When \p SelfBounding is true the scan is
  /// treated as unbounded (no comparison-guard / relocation-run bound): it
  /// stops on the first invalid target or a run of identical targets, and the
  /// result is accepted only if it holds at least kMinJumpTableEntries distinct
  /// targets — so an index-independent indirect tail call is not mismodeled as
  /// a switch.  With \p SelfBounding false (the default) it behaves as the
  /// original bounded fallback, iterating the known MaxEntries range.
  std::vector<va_t> tryEmulatedResolution(const BinaryImage &Img,
                                          const InsnRecord &Rec,
                                          const JumpTableInfo &Info,
                                          bool SelfBounding = false);
  /// Rebuild the target list by executing the *actual* dispatch arithmetic for
  /// each index in [0, Count), rather than reconstructing it from a classified
  /// entry layout (relative/absolute, signedness, scale, target-base).  The
  /// resolved index register is injected fresh immediately before its first use
  /// in the address computation — so the base materialisation that precedes it
  /// (a `lea`/`adr`/GOTOFF) is still folded naturally, while the injected value
  /// overrides whatever the code's own normalization produced — and the ops
  /// from that point through the INDIR_BR are emulated to yield the target.
  /// Because it reads the same table bytes and applies the same transform the
  /// CPU would, its result is ground truth for the recovered table.
  ///
  /// \p Grounded is set true only when every one of the \p Count indices
  /// executed a table LOAD at the resolved slot (BaseAddr + i*EntrySize) and
  /// produced a valid in-function target — i.e. the emulation provably read the
  /// same table the static decode did, so its (possibly different) targets can
  /// be trusted over a misclassified static decode.  When \p Grounded is false
  /// the returned targets must not be adopted.
  std::vector<va_t> emulateGroundedTargets(const BinaryImage &Img,
                                           const InsnRecord &Rec,
                                           const JumpTableInfo &Info,
                                           uint32_t Count, bool &Grounded);
  std::vector<LowOp> collectPathOps(va_t BranchBlockStart,
                                    va_t BranchInsnAddr) const;
  uint64_t findCommonSwitchVar(va_t BranchBlockStart,
                               uint64_t BranchIndReg) const;
  uint32_t traceCompoundGuard(const std::vector<LowOp> &Ops) const;
  CircleRange extractGuardRange(const std::vector<LowOp> &Ops, const LowOp &Op,
                                int VarSize) const;
  bool refineRangeFromGuards(const InsnRecord &Rec, JumpTableInfo &Info);
  /// Derive a dense zero-based table bound only from CFG- and lane-proven
  /// conditional branches.  The condition expression itself must have one
  /// unambiguous reaching definition, its index leaf must denote the exact
  /// table-index value at the comparison use, and the table-reaching branch
  /// polarity is evaluated explicitly.  Sequential guards intersect; no
  /// address-ordered comparison or same-location shortcut participates.  The
  /// required candidate-local budget is shared by initial proof and final
  /// revalidation; no graph, alias, or value query may restart a private
  /// aggregate allowance.
  bool inferBoundsFromPreciseGuards(
      const InsnRecord &Rec, JumpTableInfo &Info,
      size_t *CandidateEvidenceBudget,
      bool UseDefinedAlternativesAsRoots = false,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides = nullptr,
      bool AllowSparseDomain = false) const;
  bool guardUsesInclusiveCompare(const InsnRecord &Rec,
                                 const JumpTableInfo &Info,
                                 uint64_t Bound) const;
  /// Prove that Candidate at its exact LowIR use point denotes the same value
  /// as the table index.  Every CFG predecessor must agree; sibling-only or
  /// path-ambiguous definitions fail closed.  The optional extension matches
  /// are semantic (not width-erasing aliases): they accept only an explicit
  /// ZEXT/SEXT from Candidate to the exact index value.
  bool tableIndexMatchesValueAtUse(const NdVar &Candidate, va_t UseAddr,
                                   int UseSeq, const JumpTableInfo &Info,
                                   bool AllowZeroExtension = false,
                                   bool AllowSignExtension = false) const;
  /// Prove a linked x64 PE image-base address at this exact operand use.
  /// False is a completed mismatch (or another format); nullopt is incomplete
  /// and must not grant a cheaper fallback or a fresh evidence allowance.
  /// The loader proposes the expected address; the shared CFG value resolver
  /// owns every reaching definition and its provenance. No proof survives a
  /// changed graph merely because the expected numeric address is unchanged.
  std::optional<bool>
  queryPEImageBaseAtUse(const BinaryImage &Img,
                        const JumpTableValueOccurrence &Use,
                        size_t *CandidateEvidenceBudget,
                        ResolverQueryScope *ReadOnlyScope = nullptr) const;
  /// Discover and prove an address through the shared reaching-value graph.
  /// A complete empty result grants no address; incomplete work must stop the
  /// candidate rather than fall back to an unmetered lexical guess.
  std::optional<va_t> queryConstantAddressAtUse(
      const BinaryImage &Img, const JumpTableValueOccurrence &Use,
      size_t *CandidateEvidenceBudget, bool &AnalysisComplete,
      ResolverQueryScope *ReadOnlyScope = nullptr) const;
  /// Build an isolated block prefix whose incoming values are unconstrained.
  std::unique_ptr<CFGBuilder>
  localTableLoadProof(va_t LastAddr, const JumpTableValueOccurrence &Load,
                      size_t *AggregateEvidenceBudget) const;
  /// Prove that every reaching AArch64 index definition clears its upper lane.
  bool aarch64IndexIsZeroExtendedAtUse(const NdVar &Index, va_t UseAddr,
                                       int UseSeq,
                                       size_t *AggregateEvidenceBudget,
                                       bool &AnalysisComplete) const;
  /// Certify one original indexed load without guessing access-EL controls.
  /// Both operands are proved at its exact occurrence, and every possible
  /// accessed byte must have the same address for every CPA2 control choice.
  /// A full-width index reloaded in the load block is not walked back through
  /// calls. The address formula already names one address for every 32-bit
  /// index, and the guard owns the lane. A call or store that receives the
  /// reloaded cell keeps the value query. An unproved indirect edge does not
  /// restart the incoming stack pointer; a block it alone enters is still
  /// checked against the preserved frame at the reload. Returning true does
  /// not set a selector bound.
  /// The base is the role's one table, or the role's SELECT between two
  /// tables: each input of that SELECT is then proved to be its own table,
  /// and Capacity counts the slots of one table.
  bool aarch64OriginalTableLoadMatches(
      const LowOp &Load, const JumpTableLoadRole &Role, uint32_t Capacity,
      size_t *AggregateEvidenceBudget, bool &AnalysisComplete,
      ResolverQueryScope *ReadOnlyScope = nullptr,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides = nullptr,
      bool UseGroupContext = true) const;
  /// What the edges of every resolved jump but \p Except say of its index.  A
  /// table whose entry numbers are not the values of one index says nothing.
  /// The result is empty where \p Budget runs out.
  std::optional<std::vector<JumpTableEdgeFact>>
  resolvedTableEdges(va_t Except, size_t &Budget) const;
  /// UseGroupContext=false only for final joint-domain replay on one frozen
  /// owner graph with every member's exact certified edge set.
  std::vector<bool> tableValuesMatchAtUses(
      const std::vector<JumpTableValueQuery> &Queries,
      bool *AnalysisComplete = nullptr,
      std::vector<bool> *QueryAnalysisComplete = nullptr,
      va_t CandidateBranchOverride = InvalidVA,
      const std::vector<va_t> *CandidateTargetsOverride = nullptr,
      size_t *GraphWorkBudget = nullptr, size_t LocalMatchEvidenceLimit = 0,
      const std::set<va_t> *CandidateBranchesSharingTargets = nullptr,
      std::vector<JumpTableFeasibleSet> *QueryUnsignedFeasibleMasks = nullptr,
      uint32_t ResolverDepthLimit = 0,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides = nullptr,
      bool UseGroupContext = true, ResolverQueryScope *ReadOnlyScope = nullptr,
      std::vector<std::optional<uint64_t>> *QueryConstants = nullptr) const;
  /// Prove that the actual INDIR_BR input is derived from the strategy's exact
  /// TargetLoad occurrence on every feasible path.  Mere address co-occurrence
  /// in static scans or emulation is not sufficient.
  bool branchTargetDependsOnTableLoad(
      const InsnRecord &Rec, const JumpTableInfo &Info,
      size_t *AggregateEvidenceBudget, bool *AnalysisComplete,
      bool UseDefinedAlternativesAsRoots = false,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides = nullptr,
      bool UseGroupContext = true) const;
  /// Prove that every authenticated target LOAD reads the declared table role
  /// at that exact occurrence: base + certified-index * physical stride.
  /// Output-to-branch dependence alone is insufficient when a sibling or
  /// ambiguous predecessor can supply a different LOAD address.
  bool tableLoadAddressesMatchRole(
      JumpTableInfo &Info, size_t *AggregateEvidenceBudget,
      bool *AnalysisComplete, bool UseDefinedAlternativesAsRoots = false,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides = nullptr,
      bool *DomainInputsChanged = nullptr, bool UseGroupContext = true) const;
  /// Build the root set used while proving one candidate table.  A
  /// relocation-discovered interior label is not an independent entry when
  /// every relocation that names it is a physical slot owned by this exact
  /// candidate; durable entry/exception roots and labels with any outside
  /// relocation source remain roots and therefore fail ambiguous proofs
  /// closed.
  std::set<va_t> jumpTableProofRoots(
      const JumpTableInfo &Info,
      const std::set<va_t> *DecodedTableAnchors = nullptr) const;
  /// Return the candidate-local reachable instruction set.  When requested,
  /// ClosedWorldControlFlow is true only if every reachable exit is modeled.
  /// Calls, opaque/resumable terminators, external successors, unresolved
  /// transfers, and a required fallthrough with no successor make it false.
  /// UseGroupContext=false replays all exact member edges on the frozen owner.
  /// RequireCompleteFiniteMembers additionally requires every supplied root
  /// to be a real modeled block entry and every reachable indirect branch to
  /// belong to the explicit all-consumer edge map. Raw target vectors grant
  /// no completeness authority in this mode. Nonempty conditional code-root
  /// input needs separate admission and is refused by this narrow owner.
  std::set<va_t> candidateReachableInstructions(
      const InsnRecord &Candidate, const std::vector<va_t> &CandidateTargets,
      const std::set<va_t> &Roots,
      const std::vector<JumpTableStorageRange> &CandidateStorage,
      size_t *GraphWorkBudget = nullptr, bool *AnalysisComplete = nullptr,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides = nullptr,
      bool *ClosedWorldControlFlow = nullptr, bool UseGroupContext = true,
      bool RequireCompleteFiniteMembers = false) const;
  /// Prove that the conditional branch at BranchAddr actually gates the table
  /// LOAD: it dominates the LOAD and only one of its outgoing CFG edges can
  /// reach the access.  A comparison in a sibling/case-body block is not a
  /// dispatch guard even when it happens to consume the same register.
  bool branchControlsTableLoad(va_t BranchAddr, const JumpTableInfo &Info,
                               size_t *GraphWorkBudget = nullptr) const;
  /// Return the boolean value of a COND_BR condition on the unique edge that
  /// reaches the table LOAD.  nullopt means the branch does not dominate/gate
  /// the access or its successor polarity cannot be proved.  A supplied graph
  /// budget is consumed by snapshot construction, reachability, and ownership
  /// checks; exhaustion leaves AnalysisComplete false.
  std::vector<std::optional<bool>> tableLoadConditionValues(
      llvm::ArrayRef<va_t> BranchAddrs, const JumpTableInfo &Info,
      bool *AnalysisComplete = nullptr, size_t *GraphWorkBudget = nullptr,
      const std::map<va_t, std::vector<va_t>> *CertifiedEdgeOverrides =
          nullptr) const;
  std::optional<bool>
  tableLoadConditionValue(va_t BranchAddr, const JumpTableInfo &Info,
                          size_t *GraphWorkBudget = nullptr) const;
  /// \p AllowDecodedContinuation keeps an out-of-range target when this
  /// function already decoded that instruction. Another function's entry
  /// still fails. Publication of a bounded switch passes true; a slot that
  /// only names the next function does not.
  bool isValidTarget(const BinaryImage &Img, va_t Target, va_t FuncEntry,
                     bool AllowDecodedContinuation = false) const;
  bool sanityCheckTargets(const BinaryImage &Img,
                          std::vector<va_t> &Targets) const;
  /// Work that reading one table entry and one check of its target may take:
  /// every list of the image they ask, through the index of code owners where
  /// it belongs to this image. No value means that the work has no bound.
  std::optional<size_t> targetCheckWork(const BinaryImage &Img) const;

  /// Architecture-aware instruction alignment.  Returns the minimum
  /// alignment in bytes for the current target (e.g. 4 for AArch64).
  uint32_t getInsnAlignment() const;

  bool hasStageTestingInjections() const;

  /// Multi-stage re-resolution: retry unresolved INDIR_BR after
  /// initial CFG construction provided more block coverage.
  void multiStageResolve(const BinaryImage &Img, Decoder &Dec, LowFunc &Func);

  /// Return whether a currently reachable published table owns Address.
  /// Budgeted candidate-graph callers pass their shared evidence balance; an
  /// exhausted scan returns std::nullopt so graph construction fails closed
  /// instead of treating an unexamined table as "not owned".
  std::optional<bool> resolvedJumpTableOwnsStorageAddress(
      va_t Address, const std::set<va_t> *ReachableInsnFilter = nullptr,
      size_t *EvidenceBudget = nullptr) const;

  /// Cached JumpTableInfo per INDIR_BR address, filled during resolution
  /// and consumed by extractJumpTables to avoid duplicate analysis.
  std::map<va_t, JumpTableInfo> ResolvedTableInfo;

  struct StrongJumpTableLoadRole {
    JumpTableValueOccurrence Load;
    uint16_t LoadWidth = 0;

    bool operator==(const StrongJumpTableLoadRole &Other) const = default;
  };
  struct StrongJumpTableRoleProposal {
    std::vector<JumpTableStorageRange> StorageRanges;
    /// Exact whole-object identity for a relocation-backed table.  This is
    /// separate from StorageRanges: two dispatches may use different runtime
    /// subsets of the same physical table while still authenticating one
    /// another's exact target LOAD occurrence during consumer arbitration.
    std::optional<JumpTableStorageRange> ExactPhysicalStorageRange;
    std::vector<StrongJumpTableLoadRole> LoadRoles;
    /// Exact relocation slots that the candidate proved were consumed only by
    /// this table.  A later, higher-rank proposal may suppress their synthetic
    /// CFG roots while replaying its own reaching-value proof.
    std::vector<va_t> SuppressibleRelocationSlots;
    /// Least-fixed-point dependency level.  Rank zero is independently
    /// provable; a candidate may borrow root suppression only from lower ranks.
    uint32_t ProofRank = 0;

    bool operator==(const StrongJumpTableRoleProposal &Other) const = default;
  };
  struct ProvisionalRelativeEdgeProposal {
    enum class Kind : uint8_t { Relative, RelocatedAbsolute };
    Kind EdgeKind = Kind::Relative;
    JumpTableStorageRange Storage;
    /// True only when Storage names a complete, independently bounded local
    /// object.  Edge-only inline-table certificates leave this false and may
    /// never be promoted into strong ownership arbitration.
    bool AuthenticatesPhysicalStorage = false;
    /// The preceding immutable stage proved every direct runtime coordinate
    /// in Storage, independently of target-vector cardinality (several slots
    /// may legitimately share one destination).  This is a one-shot CFG
    /// replay token only; it grants no selector domain or storage authority.
    bool CompleteDenseRuntimeCoordinates = false;
    /// A sparse table that successfully consumed its one-shot complete-
    /// coordinate token may retain its exact ordinary published edge vector
    /// for final candidate-local replay.  This is never an edge overlay and is
    /// invisible to sibling runtime certificates.
    bool StablePublishedTargetReplay = false;
    /// Exact dense runtime slots independently proven by this dispatch after
    /// its final domain, target, address and CFG replay.  This certificate may
    /// close a distinct sibling's exact singleton in the next immutable LFP
    /// stage.  It is never strong/physical ownership and grants neither
    /// relocation-root suppression nor storage outside this runtime range.
    std::optional<JumpTableStorageRange> CompleteRuntimeStorageRange;
    va_t TargetAnchor = InvalidVA;
    uint32_t EntryScale = 0;
    bool IsSigned = false;
    std::vector<StrongJumpTableLoadRole> LoadRoles;
    std::vector<va_t> Targets;
    uint32_t ProofRank = 0;

    bool
    operator==(const ProvisionalRelativeEdgeProposal &Other) const = default;
  };
  enum class StrongJumpTableProposalOutcome : uint8_t {
    DefinitiveLocalProofLoss,
    /// A complete immutable self-edge replay reached a semantic rejection.
    /// The commit consumes that one-shot token monotonically; resource
    /// exhaustion uses EvidenceIncomplete instead and rolls the stage back.
    SelfReplayDefinitiveLocalProofLoss,
    /// A distinct raw sibling may publish a complete runtime certificate later
    /// in the same frozen candidate batch.  The current strong role is still
    /// withdrawn, but quarantine must wait for the next immutable universe.
    AwaitingSiblingRuntimeCertificate,
    SemanticOpaque,
    EvidenceIncomplete,
    StrongProposed,
  };

  /// Immutable occurrence/storage certificates proposed by strong,
  /// candidate-local table proofs in the preceding multi-stage round.  Exact
  /// LOAD roles may classify same-storage consumers; exact relocation slots
  /// may suppress synthetic roots only across a strictly lower proof rank.
  /// Selector/domain/target metadata remains entirely candidate-local.  A
  /// separate next-round map prevents branch iteration order from changing
  /// the certificate universe visible to arbitration.
  std::map<va_t, StrongJumpTableRoleProposal> PriorStrongJumpTableProposals;
  std::map<va_t, StrongJumpTableRoleProposal> NextStrongJumpTableProposals;
  /// Immutable, lower-rank CFG edges used only by reaching-definition proofs
  /// while a table closes its proposal fixed point. Unlike strong
  /// role proposals, these edges grant no storage ownership, relocation-root
  /// suppression, selector domain, or publication authority.
  std::map<va_t, ProvisionalRelativeEdgeProposal> PriorProvisionalRelativeEdges;
  std::map<va_t, ProvisionalRelativeEdgeProposal> NextProvisionalRelativeEdges;
  std::map<va_t, StrongJumpTableProposalOutcome>
      StrongJumpTableProposalOutcomes;
  /// Complete mutation inventory for the active transactional stage.  It is
  /// seeded from the immutable candidate batch and extended, with shared-
  /// budget prepayment, before any recursively discovered resolver invocation
  /// can erase or publish persistent candidate state.
  std::set<va_t> CandidateProposalStageMutationAddrs;
  /// Once a previously proposed candidate loses its independent local proof,
  /// it cannot bootstrap itself back into the role universe in this build.
  /// Evidence exhaustion is not a proof loss and therefore never enters this
  /// set; the whole stage is retried transactionally instead.
  std::set<va_t> QuarantinedJumpTableProposals;
  /// Strong proposals are more specific than an arbitrary indirect callback.
  /// If one never reaches a validated target set, preserve it as an opaque,
  /// unsafe INDIR_BR instead of rewriting it as an indirect tail call.
  std::set<va_t> EverStrongJumpTableProposalBranches;
  bool CandidateProposalStageActive = false;
  /// True only while multiStageResolve invokes a candidate from its immutable
  /// stage-start inventory.  Recursive exploration may discover and probe a
  /// new indirect branch in the same stage; that probe shares the stage budget
  /// but does not own a preallocated proposal-outcome node yet.
  bool CandidateProposalOutcomeTracked = false;
  size_t CandidateProposalStageEvidenceRemaining = 0;
  bool CandidateProposalStageEvidenceIncomplete = false;
  /// Bookkeeping for persistent incomplete-branch markers is independent of
  /// the user-overridable candidate proof allowance.  An explicit zero proof
  /// budget must still be able to record the exact branch whose proof stopped;
  /// exhausting this separate bounded account conservatively preserves every
  /// remaining indirect jump in the function.
  mutable size_t IncompleteBranchMarkerEvidenceRemaining = 0;
  std::optional<size_t> IncompleteBranchMarkerEvidenceBudgetForTesting;
  mutable bool IncompleteBranchMarkerEvidenceIncomplete = false;
  mutable size_t I386GOTOFFTombstoneLookupCountForTesting = 0;
  bool ProposalStageCommitTailEvidenceExhaustedForTesting = false;
  bool CommitTailRollbackRetainedPendingI386AmbiguityForTesting = false;
  bool ExhaustStableI386AmbiguityCommitTailForTesting = false;
  bool ExhaustedStableI386AmbiguityCommitTailForTesting = false;
  bool ExhaustProposalStageCommitTailForTesting = false;
  bool ExhaustedProposalStageCommitTailForTesting = false;
  bool ProposalStageForcedCommitTailRollbackPreservedStateForTesting = false;
  bool ProposalStageRollbackMutatedQuarantineForTesting = false;
  bool ExhaustUntrackedJumpTableCandidateForTesting = false;
  std::optional<va_t> ExhaustProposalStageAfterCandidateForTesting;
  bool UntrackedJumpTableCandidateExhaustedThisStageForTesting = false;
  bool UntrackedJumpTableCandidateRollbackObservedForTesting = false;
  va_t ForcedUntrackedJumpTableCandidateAddrForTesting = InvalidVA;
  bool UntrackedJumpTableCandidateProvisionalStateObservedForTesting = false;
  bool UntrackedJumpTableCandidateStateClearedOnRollbackForTesting = false;
  bool RecordedCompleteRuntimeStorageCertificateForTesting = false;
  bool NestedMutationTrackingEvidenceExhaustedForTesting = false;
  va_t NestedMutationTrackingEvidenceExhaustedAddrForTesting = InvalidVA;
  bool ConstBaseLocalShapeClaimedForTesting = false;
  bool ConstBasePostShapeAnalysisIncompleteForTesting = false;
  va_t ConstBaseFirstLocalShapeClaimedAddrForTesting = InvalidVA;
  va_t ConstBaseSecondLocalShapeClaimedAddrForTesting = InvalidVA;
  bool ConstBaseLocalShapeClaimedAddrOverflowForTesting = false;
  ProposalCleanupEvidenceStateForTesting ProposalCleanupEvidenceForTesting;
  bool ProposalOldStateCleanupEvidenceExhaustionForTesting = false;

  /// Whole-function predecessor/lane proofs are only conclusive after the
  /// initial recursive-descent worklist has decoded every direct CFG arm.
  /// A proof requested during that discovery pass defers the indirect branch
  /// to multiStageResolve instead of publishing a result from a partial CFG.
  bool JumpTableProofContextComplete = false;
  mutable bool RequestedCompleteJumpTableProof = false;

  /// Entry points that remain legitimate disconnected CFG roots even when a
  /// provisional jump-table target is later removed.  This includes the
  /// function entry, relocation-proven labels, and exception handlers/landing
  /// pads.  Relocation-free code references are conditional roots tracked by
  /// DiscoveredCodeRefSources: they survive only while a reachable instruction
  /// still takes their address.
  std::set<va_t> PersistentCFGRoots;
  /// Positive role inventory for roots entered with ordinary machine state.
  /// Kept independently from exception roots because one address may have
  /// both roles; deriving this by subtracting handler addresses would lose the
  /// ordinary identity in that case.
  std::set<va_t> OrdinaryCFGRoots;
  /// Roots whose reachability is independent of code-pointer table storage:
  /// the function entry and exception/runtime entries.  These may never be
  /// suppressed by a candidate table proof.
  std::set<va_t> DurableCFGRoots;
  /// Relocation-proven interior roots and every concrete code-pointer slot
  /// that names them.  Keeping the sources, rather than just target numbers,
  /// lets a candidate suppress a computed-goto case root only when it owns all
  /// evidence for that root.
  std::map<va_t, std::set<va_t>> RelocationCFGRootSources;
  /// Candidate-specific roots shared by all occurrence/lane proof queries in
  /// one resolveJumpTable invocation.
  mutable std::optional<std::set<va_t>> ActiveJumpTableProofRoots;
  /// Candidate identity and least-fixed-point rank for occurrence-level root
  /// replay.  resolveJumpTable scopes both fields transactionally.
  va_t ActiveJumpTableCandidateAddr = InvalidVA;
  uint32_t ActiveJumpTableCandidateProofRank = 0;
  /// Highest dependency rank the current proof may borrow from.  A one-shot
  /// replay publishes at ProofRank+1 while keeping this ceiling at the prior
  /// rank, so same-rank siblings never become accidental lower-rank evidence.
  uint32_t ActiveJumpTableCandidateDependencyRank = 0;
  /// Local core replay borrows only lower ranks.  Once that core is complete,
  /// the transactional consumer audit may hide synthetic roots from every
  /// other frozen proposal; a lost proposal forces another resolver round.
  bool ActiveJumpTableConsumerAudit = false;
  /// Instruction starts in the most recently rebuilt public CFG.  Resolver
  /// metadata for decoded-but-pruned provisional cases remains cached for
  /// revalidation, but it must not arbitrate table storage or conditional code
  /// roots until its branch is reachable again.
  std::set<va_t> PublishedReachableInsns;
  /// Block starts in that same effective CFG.  Raw BlockStarts intentionally
  /// retains decoded provisional/interior roots for later revalidation; path
  /// queries must use this filtered boundary inventory so a retired speculative
  /// root cannot split a real producer from its consumer.
  std::vector<va_t> PublishedBlockStarts;

  std::map<va_t, InsnRecord> Insns;
  std::set<va_t> BlockStarts;
  /// Set only on a fresh finite-proof scratch builder.  Recursive descent
  /// still follows ordinary direct edges, but indirect table resolution is
  /// disabled and every new decode consumes the caller's proof allowance.
  bool CandidateFiniteProofDecodeOnly = false;
  size_t *CandidateFiniteProofDecodeBudget = nullptr;
  size_t CandidateFiniteProofDecodeAttempts = 0;
  bool CandidateFiniteProofDecodeIncomplete = false;
  /// Private i386 model queries may see the full physical successor set as
  /// an inductive hypothesis.  No proposal or published edge is created.
  std::map<va_t, std::vector<va_t>> CandidateFiniteProofModelEdges;
  // Per-instruction membership set probed once for every decoded instruction
  // and every branch target in explore(); a cache-friendly open-addressing set
  // (no per-node allocation, no red-black tree walk) is materially faster here
  // than std::set and needs no ordered access.  Real code VAs never hit the two
  // reserved DenseMap sentinels (~0 / ~0-1).
  llvm::DenseSet<va_t> ExploredAddrs;
  llvm::DenseSet<va_t> CallTargets;
  /// Each inlined Go routine entry's body in GoInlinedRoutineBodiesImage,
  /// lifted once (rewriteGoInlinedRoutineCall).
  std::map<va_t, std::optional<std::vector<LowOp>>> GoInlinedRoutineBodies;
  const BinaryImage *GoInlinedRoutineBodiesImage = nullptr;
  /// The machine-outlined routines of MachineOutlinedRoutinesImage by entry,
  /// with the size their symbol states, and each one's body once lifted
  /// (rewriteMachineOutlinedCall).
  std::vector<std::pair<va_t, uint64_t>> MachineOutlinedRoutines;
  std::map<va_t, std::optional<MachineOutlinedBody>> MachineOutlinedBodies;
  const BinaryImage *MachineOutlinedRoutinesImage = nullptr;
  const void *MachineOutlinedRoutinesData = nullptr;
  size_t MachineOutlinedRoutinesCount = 0;
  /// Calls into this function's own body lifted as a push and a jump (see
  /// rewriteOwnInteriorCall), by target.
  std::map<va_t, std::set<va_t>> OwnInteriorCallSites;
  /// Targets proven to be subroutines, whose calls stay calls.
  std::set<va_t> KeptOwnInteriorCallTargets;
  std::map<va_t, OwnInteriorReturn> OwnInteriorReturns;
  std::set<va_t> OwnInteriorTailReturns;
  /// RETs classifyX86PushedReturns proved, which rewriteX86PushedReturn
  /// lifts as the jumps they make.
  std::map<va_t, X86PushedReturn> X86PushedReturns;
  /// Executable addresses taken via a relocation-free PC-relative `lea` while
  /// exploring this function (same-section function pointers); copied into the
  /// LowFunc so the pipeline merges them into the image's CodeRefTargets (a
  /// sorted std::set), so this set's own iteration order does not affect
  /// output.
  llvm::DenseSet<va_t> DiscoveredCodeRefs;
  std::map<va_t, std::set<va_t>> DiscoveredCodeRefSources;
  /// Append-only during exploration and resolver retries. Order and deduplicate
  /// starts once at publication, then filter through the final CFG so
  /// provisional jump-table cases cannot inflate public coverage.
  std::vector<va_t> DecodedInstructionAddresses;
  std::vector<va_t> LiftedInstructionAddresses;
  std::set<va_t> DecodeFailureAddresses;
  std::set<va_t> UnsupportedInstructionAddresses;
  std::set<va_t> TruncatedPathAddresses;
  std::vector<RelocatedInstructionAddressOccurrence>
      RelocatedInstructionAddressOccurrences;
  std::vector<I386GetPcOccurrence> I386GetPcOccurrences;
  std::vector<RelocatedInstructionScalarOperandOccurrence>
      RelocatedInstructionScalarOperandOccurrences;
  std::vector<RelocatedInstructionScalarModelOccurrence>
      RelocatedInstructionScalarModelOccurrences;
  std::optional<size_t> I386GOTModelEvidenceBudgetForTesting;
  std::optional<size_t> I386GOTOFFProposalEvidenceBudgetForTesting;
  std::optional<size_t> StackTableEvidenceBudgetForTesting;
  std::optional<size_t> MaskFixedPointEvidenceBudgetForTesting;
  std::optional<size_t> NestedMutationTrackingStageAllowanceForTesting;
  std::optional<size_t> FiniteSetSymbolEvidenceBudgetForTesting;
  std::optional<size_t> GuardQueryMatchEvidenceBudgetForTesting;
  /// One candidate-local allowance for i386 GOTOFF reaching-value evidence.
  /// It is reset exactly once at resolver entry; its actual use is charged to
  /// the candidate/stage aggregate before the candidate outcome is committed.
  mutable size_t I386GOTOFFProposalEvidenceRemaining = 0;
  /// An exact i386 GOTOFF address shape reached the model-zero proof seam for
  /// the current candidate.  Set before any budgeted model/query work so
  /// exhaustion cannot erase the branch identity and misclassify it as a
  /// callback.
  mutable bool I386GOTOFFProposalShapeClaimed = false;
  /// Sticky exhaustion bit for the current candidate.  An unfinished exact
  /// GOTOFF query is evidence-incomplete, never definitive proposal loss.
  mutable bool I386GOTOFFProposalEvidenceIncomplete = false;
  /// The per-stage exact call/POP + GOTPC model batch exhausted its own graph
  /// allowance.  Consumers must not interpret the resulting empty model
  /// inventory as definitive callback evidence.
  bool I386GOTModelEvidenceIncomplete = false;
  /// The current exact GOTOFF base/address occurrence is completely proven to
  /// reach a decoded scalar field whose bytes have multiple relocation
  /// writers.  Kept separate from the general proposal-budget flag so missing
  /// model metadata elsewhere cannot preserve an unrelated i386 branch.
  mutable bool I386GOTOFFAmbiguousModelReach = false;
  /// The current candidate has completed an exact, non-ambiguous i386 GOT-base
  /// model proof.  Its subsequent target/address role queries may reuse the
  /// same query-local private-frame escape audit; unrelated candidates and
  /// ordinary value queries retain the opaque call barrier.
  mutable bool I386GOTOFFPrivateFrameModelAuthenticated = false;
  mutable bool I386GOTOFFGraphQueryIssuedForTesting = false;
  mutable bool I386GOTOFFGraphQueryBudgetExhaustedForTesting = false;
  /// One transactional allowance for stack-materialized table evidence in the
  /// current resolver graph.  Candidate retries in one stage share the same
  /// monotonically decreasing balance; a bounded fixed-point rebuild receives
  /// a fresh allowance for its newly published graph.
  mutable size_t StackTableEvidenceRemaining = 0;
  /// Exact literal coordinates admitted by an empty-edge mask or modulo proof
  /// may expose case code that has not been decoded yet.  These targets are
  /// used only to continue recursive descent in the next bounded resolver
  /// stage; they are never published as a jump table until the complete least
  /// fixed point closes.
  struct CandidateFixedPointExploration {
    std::vector<va_t> Targets;
    bool RequiresGraphGrowth = false;
    bool CompleteDenseRuntimeCoordinates = false;
    std::optional<InstructionMode> ExchangeMode;
  };
  mutable std::map<va_t, CandidateFixedPointExploration>
      CandidateFixedPointExplorationTargets;
  mutable size_t MaxCandidateFixedPointExplorationTargetCountForTesting = 0;
  /// Branches whose stack-table proof stopped because the current stage's
  /// allowance was exhausted.  They are neither failed table proofs nor
  /// tail-call evidence: retain their original opaque indirect-branch identity
  /// and publish the address as unsafe.
  mutable std::set<va_t> StackTableEvidenceIncompleteBranches;
  /// Indirect jumps that read a frame copy of this function's labels, with
  /// where the relocated slots it was copied from start
  /// (resolveStackMaterializedTableSource found the copy).  The proof that
  /// every path makes the copy can still fail, and no table is recovered
  /// then; the jump is no tail call for that, since a label is no entry, and
  /// dispatchUnprovedBranchesByValue sends it to the label its value names.
  /// An observation is never withdrawn: it claims no target.
  mutable std::map<va_t, va_t> FrameLabelTableSources;
  /// Branches whose final runtime-index proof was incomplete.  A physical
  /// table shape plus an unfinished mask/domain certificate is not evidence
  /// for either a switch or a function-pointer tail call, so retain the source
  /// INDIR_BR identity and publish it as unsafe.
  std::set<va_t> IndexDomainEvidenceIncompleteBranches;
  /// Indirect jumps some resolution in this build claimed as table-shaped.
  /// A proposal stage that runs out of shared evidence before reaching such a
  /// branch leaves it as undecided as a candidate whose own proof ran out, so
  /// it receives the same IndexDomainEvidenceIncompleteBranches marker.
  std::set<va_t> ShapeClaimedBranches;
  /// Indirect jumps whose exact physical LOAD/address roles and local table
  /// destinations prove dispatch identity even when selector-domain recovery
  /// is definitively rejected, and i386 ELF jumps that read labels of their
  /// own function through an exact GOTOFF field
  /// (jumpReadsOwnLabelsThroughI386GOTOFF), whose roles need no proof to say
  /// as much.  This certificate preserves branch semantics; it never
  /// authorizes targets or relocation suppression.
  std::set<va_t> ValidatedPhysicalJumpTableBranches;
  /// Cross-generation identity of the exact ambiguous MayDepend query.  It
  /// deliberately excludes LowIR variables and proof-root sets: both are
  /// generation-local representations.  The branch/use occurrence, selected
  /// input side and table base are immutable and therefore suitable for exact
  /// pending/replay retirement.
  using I386GOTOFFAmbiguityReplayKey = detail::I386GOTOFFAmbiguityReplayKey;
  /// Same-stage memoization additionally includes the concrete LowIR input
  /// and candidate proof roots, because those affect the actual graph query
  /// even though they must not leak into the cross-generation replay key.
  using I386GOTOFFModelReachCacheKey =
      std::tuple<va_t, va_t, int, int, va_t, uint8_t, uint64_t, uint16_t,
                 uint8_t, uint64_t, std::vector<va_t>>;
  /// Exact i386 GOTOFF branches whose selected base completely and
  /// positively depends on a multiply-owned GOTPC relocation field.  This is
  /// a semantic local rejection, not resource incompleteness: retain only the
  /// affected branch as opaque without rolling back sibling candidates.
  std::set<va_t> AmbiguousI386GOTPCBranches;
  /// Fail-closed carry for a complete ambiguity proof observed in any
  /// non-stable resolver graph.  It is not a semantic certificate and is
  /// replaced only by a successful stable-stage replay; rollback or graph
  /// growth may therefore preserve the branch identity without publishing the
  /// provisional proof.
  std::set<va_t> PendingAmbiguousI386GOTPCBranches;
  std::set<I386GOTOFFAmbiguityReplayKey> PendingAmbiguousI386GOTPCKeys;
  /// Generation-local shadow for AmbiguousI386GOTPCBranches.  A resolver
  /// stage may discover new case edges after proving MayDepend, so only the
  /// stable no-progress graph is allowed to commit this semantic certificate.
  std::set<va_t> StageAmbiguousI386GOTPCBranches;
  /// Branches whose exact GOTPC model/ambiguity query completed in the current
  /// immutable graph, regardless of its boolean result.  A stable stage may
  /// retire a pending fail-closed carry only with this per-branch replay marker
  /// merely reaching a global fixed point does not prove that a changed slice
  /// revisited the proof seam.
  mutable std::set<I386GOTOFFAmbiguityReplayKey> StageReplayedI386GOTPCKeys;
  /// Positive ambiguity query keys accumulated by the current candidate.  The
  /// top-level resolver moves them into stage/pending state only after the
  /// candidate-local account has prepaid all persistent set work.
  mutable std::set<I386GOTOFFAmbiguityReplayKey> CurrentI386GOTOFFAmbiguityKeys;
  /// Candidate root sets are stable only within one resolver graph.  The
  /// current branch is part of the key because a consumer audit excludes that
  /// branch's own frozen proposal while retaining its siblings.  Cache
  /// accepted and rejected queries for the current stage, then clear this map
  /// whenever multi-stage resolution rebuilds reachability.
  mutable std::map<detail::I386GOTOFFProposalRootCacheKey,
                   std::optional<std::set<va_t>>>
      I386GOTOFFProposalRootCache;
  /// Whole-CFG reaching-value queries are the dominant proposal cost.  Cache
  /// the exact use/input/table/root-set identity within one resolver stage;
  /// roots are part of the key so a provisional proof can never authorize the
  /// stricter final revalidation graph.
  struct I386GOTOFFModelReachResult {
    bool Authenticated = false;
    bool AmbiguousQueryIssued = false;
    bool AmbiguousReach = false;
  };
  mutable std::map<I386GOTOFFModelReachCacheKey, I386GOTOFFModelReachResult>
      I386GOTOFFModelReachCache;
  bool consumeI386GOTOFFProposalEvidence(size_t Amount = 1) const {
    if (Amount > I386GOTOFFProposalEvidenceRemaining) {
      I386GOTOFFProposalEvidenceRemaining = 0;
      I386GOTOFFProposalEvidenceIncomplete = true;
      return false;
    }
    I386GOTOFFProposalEvidenceRemaining -= Amount;
    return true;
  }
  bool consumeIncompleteBranchMarkerEvidence(size_t Amount = 1) const {
    if (Amount > IncompleteBranchMarkerEvidenceRemaining) {
      IncompleteBranchMarkerEvidenceRemaining = 0;
      IncompleteBranchMarkerEvidenceIncomplete = true;
      return false;
    }
    IncompleteBranchMarkerEvidenceRemaining -= Amount;
    return true;
  }
  std::optional<va_t>
  lookupAmbiguousI386GOTOFFField(va_t Begin, va_t End,
                                 bool &HasAdditionalField) const;
  bool consumeStackTableEvidence(size_t Amount = 1) const {
    if (Amount > StackTableEvidenceRemaining) {
      StackTableEvidenceRemaining = 0;
      return false;
    }
    StackTableEvidenceRemaining -= Amount;
    return true;
  }
  /// Exact table-base anchors materialized by relocation occurrences whose
  /// source instruction belongs to the currently published proof graph.
  /// Recomputed after each CFG rebuild so a speculative/pruned LEA cannot
  /// remain a permanent next-anchor/storage-bound fact.
  std::set<va_t>
  currentRelocatedInstructionTableAnchors(const BinaryImage &Img) const;
  va_t CurrentFuncEntry = 0;
  /// An immutable local-label array names one x86 cold part. Only a
  /// matching dispatch in this CFG can establish that relationship.
  ExceptionAddressRange CurrentLabelPart;
  /// Conservative decode/exploration envelope.  The next independently
  /// detected entry may bound this interval, but does not prove ownership of
  /// every interior address.
  std::optional<std::pair<va_t, va_t>> CurrentFuncRange;
  /// Function body range backed by positive ownership metadata: an exact-start
  /// primary unwind record, KnownCodeRange, or sized function symbol.  A rough
  /// next-entry boundary must never populate this range.
  std::optional<std::pair<va_t, va_t>> AuthoritativeCurrentFuncRange;
  /// The current function is Win64 code that moves no stack pointer and
  /// saves no register: it has no unwind record or one without operations.
  bool CurrentFuncIsFramelessLeaf = false;
  const BinaryImage *CurrentImg = nullptr;
  std::shared_ptr<RegistrationCallCalleeIndex> RegistrationCallees;
  RegistrationCallCalleeIndex *BorrowedRegistrationCallees = nullptr;
  /// One-build reverse index for image-global 32-bit relative-code
  /// relocations.  rebuildBlocks may run many times during resolver fixed-point
  /// replay; scanning every image slot on every stage multiplies unrelated
  /// module size into per-function work.  build() invalidates this cache even
  /// when the BinaryImage pointer and slot count are unchanged, because callers
  /// may reuse a mutable image object between builds.
  bool RelativeRelocationRootSourceCachePrepared = false;
  const BinaryImage *RelativeRelocationRootSourceCacheImage = nullptr;
  Arch RelativeRelocationRootSourceCacheArch = Arch::Unknown;
  InstructionMode RelativeRelocationRootSourceCacheMode =
      InstructionMode::Default;
  size_t RelativeRelocationRootSourceCacheSlotCount = 0;
  std::vector<std::pair<va_t, va_t>> RelativeRelocationRootSourceCache;
  size_t RelativeRelocationRootSourceCacheBuildCountForTesting = 0;
  size_t RelativeRelocationRootSourceCacheLookupCountForTesting = 0;
  const std::set<va_t> *KnownFuncEntries = nullptr;
  /// Filter, handler, and landing-pad VAs inside the current primary range.
  /// MSVC often labels those thunks as functions; they still belong to this
  /// CFG, so KnownFuncEntries must not clip or refuse them.
  std::set<va_t> CurrentExceptionalEntries;
  /// The current function's Itanium call-site ranges that enter one of its
  /// landing pads, as disjoint [Begin, End) pairs sorted by Begin.
  std::vector<std::pair<va_t, va_t>> CurrentLandingPadRanges;
  const libc::NoReturnTargetIndex *NoReturnTargets = nullptr;
  const libc::StackProbeIndex *StackProbes = nullptr;
  const NoReturnCalleeProver *NoReturnCallees = nullptr;
  unsigned NoReturnCalleeDepth = 0;
  const detail::AbsoluteRelocationRootIndex *AbsoluteRelocationRoots = nullptr;
  std::optional<detail::AbsoluteRelocationRootIndex>
      LocalAbsoluteRelocationRoots;
  const ExecutableCodeOwnerIndex *ExecutableCodeOwners = nullptr;
  /// Sorted normalized addresses of \ref BinaryImage function symbols, so a
  /// jump-table target check is a lookup, not a scan of every symbol.  Rebuilt
  /// when the image or its symbol vector changes.
  std::vector<va_t> FunctionSymbolIndex;
  const BinaryImage *FunctionSymbolIndexImage = nullptr;
  const void *FunctionSymbolIndexData = nullptr;
  size_t FunctionSymbolIndexCount = 0;
  /// Same answer as BinaryImage::hasFunctionSymbolAt.
  bool hasFunctionSymbolAtIndexed(const BinaryImage &Img, va_t Addr);
  const std::set<va_t> *CrossFunctionContinuationRoots = nullptr;
  const std::set<va_t> *ProtectedJumpTableRelocationSlots = nullptr;
  /// Owned one-shot history for the next build, plus the snapshot active in
  /// the current build.  Keeping these separate makes builder reuse safe even
  /// if the caller's source set has already gone out of scope.
  std::set<va_t> PendingPreviouslyPublishedJumpTableBranches;
  std::set<va_t> PreviouslyPublishedJumpTableBranches;
  const std::set<va_t> *UnsafeJumpTableBranches = nullptr;
  std::set<va_t> PotentialJumpTableBranches;
  /// Monotone identity for current non-call indirect branches that published
  /// at least one validated jump-table edge in this or a seeded earlier build.
  /// Unlike LostValidatedJumpTableBranches, this also includes branches whose
  /// final target set remains non-empty.
  std::set<va_t> EverPublishedJumpTableBranches;
  /// Indirect branches that published a validated jump table during this or a
  /// seeded earlier build but lost every target after final revalidation.
  /// They remain opaque INDIR_BR terminators: treating the now-unprovable
  /// guest dispatch as a function-pointer tail call would change semantics.
  std::set<va_t> LostValidatedJumpTableBranches;
  /// The table each jump recoverOwnLabelTableBranches dispatched by value
  /// reads: its address, the value the dispatch compares, and how many bytes
  /// each unit of displacement represents. The table's address is no address
  /// of the lifted program, so neither is the jump's value. The slot is the
  /// same number in both, and is what the dispatch compares, except for a
  /// table of RVAs: there it is the index, and IndexLabels holds the label
  /// that each one selects.
  struct OwnLabelTableRead {
    va_t Base = 0;
    JumpTableSelectorUseRef Compared;
    uint32_t Scale = 1;
    std::vector<va_t> IndexLabels;
  };
  std::map<va_t, OwnLabelTableRead> OwnLabelTableReads;
  /// Code references codeRefOnlyBasesOwnTables proved to be tables of this
  /// function's own code: never roots.
  std::set<va_t> OwnTableBaseCodeRefs;
  /// Code references whose bytes codeRefDecodesAsCode refuted as code: data,
  /// never roots, and no code address the function publishes.
  std::set<va_t> DataCodeRefs;
  bool PreservePotentialJumpTableBranches = false;
};

} // namespace neverd

#endif // NEVERD_IR_LOW_CFGBUILDER_H
