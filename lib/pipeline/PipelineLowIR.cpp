//===- PipelineLowIR.cpp - LowIR pipeline stage --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// LowIR construction for the decompilation pipeline.
///
//===----------------------------------------------------------------------===//

#include "AArch64CountedClear.h"
#include "AArch64HypAlias.h"
#include "AArch64StoredCallbacks.h"
#include "MIPS/MIPS16EntryAdapter.h"
#include "PipelineAnalysis.h"
#include "PipelineCallAbiDetail.h"
#include "PipelineLowIRDetail.h"
#include "PipelineSEHRuntimeMemory.h"
#include "PipelineTrimStorage.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/debug/DWARFLoader.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/ARMCallRegisters.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/GuardedZeroSelect.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/low/MIPS/MIPSControlTarget.h"
#include "neverd/ir/low/MIPS/MIPSTimingCheck.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/ir/low/RegistrationLeafPrefixMemo.h"
#include "neverd/ir/low/RetainedCallReads.h"
#include "neverd/ir/low/SEHArm64Cookie.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/low/ThumbCxxFrame.h"
#include "neverd/ir/low/X86/X64HandlerArguments.h"
#include "neverd/ir/low/X86/X64HomeSlots.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/libc/LibCArityPrototype.h"
#include "neverd/libc/LibCFixedIntegerArguments.h"
#include "neverd/libc/LibCFloatingArguments.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCRecordArguments.h"
#include "neverd/libc/LibCTablePrototype.h"
#include "neverd/libc/LibCVariadicArguments.h"
#include "neverd/libc/StackProbeIndex.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/AArch64LinuxTrace.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARM64CxxCatch.h"
#include "neverd/loader/COFF/ARMFH3Frame.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/loader/FunctionNames.h"
#include "neverd/loader/LinkerThunk.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86/X64DispatchFrame.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/object/SectionNames.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/Diagnostic.h"
#include "neverd/support/Parallel.h"
#include "neverd/types/BTFTypeImport.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/iterator_range.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <capstone/capstone.h>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace neverd {

namespace pipeline_detail {
namespace {

bool storageRangesMayOverlap(const JumpTableStorageRange &Left,
                             const JumpTableStorageRange &Right,
                             size_t &WorkRemaining) {
  if (WorkRemaining == 0)
    return true;
  --WorkRemaining;
  const std::optional<va_t> LeftEnd = Left.storageEnd();
  const std::optional<va_t> RightEnd = Right.storageEnd();
  if (!LeftEnd || !RightEnd)
    return true;
  if (*LeftEnd <= Right.BaseAddr || *RightEnd <= Left.BaseAddr)
    return false;
  if (Left.PhysicalSlotCount > limits::kMaxJumpTableEntries ||
      Right.PhysicalSlotCount > limits::kMaxJumpTableEntries)
    return true;

  const JumpTableStorageRange *Probe = &Left;
  const JumpTableStorageRange *Other = &Right;
  va_t OtherEnd = *RightEnd;
  if (Right.PhysicalSlotCount < Left.PhysicalSlotCount) {
    Probe = &Right;
    Other = &Left;
    OtherEnd = *LeftEnd;
  }
  for (uint64_t I = 0; I < Probe->PhysicalSlotCount; ++I) {
    if (WorkRemaining == 0)
      return true;
    --WorkRemaining;
    const va_t ProbeStart = Probe->BaseAddr + I * Probe->EntryStride;
    const va_t ProbeEnd = ProbeStart + Probe->EntrySize;
    if (ProbeEnd <= Other->BaseAddr || ProbeStart >= OtherEnd)
      continue;
    const uint64_t LastStartBeforeProbeEnd = std::min<uint64_t>(
        (ProbeEnd - 1 - Other->BaseAddr) / Other->EntryStride,
        Other->PhysicalSlotCount - 1);
    const va_t OtherStart =
        Other->BaseAddr + LastStartBeforeProbeEnd * Other->EntryStride;
    if (OtherStart + Other->EntrySize > ProbeStart)
      return true;
  }
  return false;
}

} // namespace

bool tableObjectSummaryMayAlias(
    const BinaryImage & /*Img*/, va_t RootIdentity,
    llvm::ArrayRef<JumpTableStorageRange> RootRanges, va_t OwnerIdentity,
    llvm::ArrayRef<JumpTableStorageRange> OwnerRanges, size_t *WorkRemaining) {
  if (RootIdentity == InvalidVA)
    return false;
  if (RootIdentity == OwnerIdentity)
    return true;
  size_t LocalWorkRemaining = limits::kMaxJumpTableEvidenceWork;
  size_t &Remaining = WorkRemaining ? *WorkRemaining : LocalWorkRemaining;
  for (const JumpTableStorageRange &RootRange : RootRanges)
    for (const JumpTableStorageRange &OwnerRange : OwnerRanges)
      if (storageRangesMayOverlap(RootRange, OwnerRange, Remaining))
        return true;
  return false;
}

} // namespace pipeline_detail

namespace {

bool hasRealOps(const LowFunc &Func) {
  for (auto &Blk : Func.Blocks)
    for (auto &Op : Blk.Ops)
      if (Op.Opcode != NdOp::NOP)
        return true;
  return false;
}

void annotateDebugInfo(LowFunc &Func, DebugContext &Dbg) {
  // `functionName` is publics-only. `resolveFunction` walks S_LOCAL / TPI
  // and is the `--func` LowIR cost of a moderately sized helper; HighC
  // still calls it when it needs params or frame slots.
  if (auto Name = Dbg.functionName(Func.Entry))
    Func.DebugName = *Name;
}

struct ModuleJumpTableOwner {
  size_t FuncIndex = 0;
  va_t BranchAddr = InvalidVA;
  va_t StorageIdentityVA = InvalidVA;
  // The published slot identities stay in the immutable LowFunc.
  llvm::ArrayRef<JumpTableStorageRange> StorageRanges;
  std::vector<JumpTableStorageRange> PhysicalIdentityRanges;
  bool Writable = true;
  std::set<va_t> RequestedSlots;
};

enum class ModuleAddressOwnerKind : uint8_t {
  Unknown,
  Container,
  TableObject,
};

struct ModuleAddressAnchor {
  va_t Address = InvalidVA;
  va_t OwnerVA = InvalidVA;
  ModuleAddressOwnerKind OwnerKind = ModuleAddressOwnerKind::Unknown;

  bool operator==(const ModuleAddressAnchor &Other) const = default;

  bool operator<(const ModuleAddressAnchor &Other) const {
    return std::tie(Address, OwnerVA, OwnerKind) <
           std::tie(Other.Address, Other.OwnerVA, Other.OwnerKind);
  }
};

struct ModuleAddressRootScope {
  /// TableObject is a durable logical-object may-dependency learned from an
  /// exact in-envelope address.  Later concrete values may leave that numeric
  /// envelope, but widening must retain the object identity rather than use a
  /// representative address for alias decisions.  Container and Unknown are
  /// progressively wider wildcard scopes.
  va_t OwnerVA = InvalidVA;
  ModuleAddressOwnerKind OwnerKind = ModuleAddressOwnerKind::Unknown;

  bool operator==(const ModuleAddressRootScope &Other) const = default;

  bool operator<(const ModuleAddressRootScope &Other) const {
    return std::tie(OwnerVA, OwnerKind) <
           std::tie(Other.OwnerVA, Other.OwnerKind);
  }
};

va_t storageRangeOwnerVA(const BinaryImage &Img,
                         const JumpTableStorageRange &Range) {
  if (const Section *Sec = Img.getSectionFor(Range.BaseAddr))
    return Sec->VA;
  if (const Segment *Seg = Img.getSegmentFor(Range.BaseAddr))
    return Seg->VA;
  return InvalidVA;
}

// A recovered dense table may describe one run per slot. Keep the
// exact ranges for load authentication, but charge and query the retained
// physical interval index by run. Coalesce only touching bytes of equal
// width in one container. Never fill holes or discard a malformed range.
std::vector<JumpTableStorageRange> physicalOwnerRanges(const BinaryImage &Img,
                                                       const JumpTable &JT) {
  if (JT.ExactPhysicalStorageRange)
    return {*JT.ExactPhysicalStorageRange};
  std::vector<JumpTableStorageRange> Runs;
  va_t Container = InvalidVA;
  for (const JumpTableStorageRange &Range : JT.StorageRanges) {
    const va_t Next = storageRangeOwnerVA(Img, Range);
    if (!Runs.empty() && Next != InvalidVA && Next == Container &&
        Range.EntryStride == Range.EntrySize &&
        Range.PhysicalSlotCount <= limits::kMaxJumpTableEntries) {
      auto &Last = Runs.back();
      if (Last.EntryStride == Range.EntryStride &&
          Last.EntrySize == Range.EntrySize &&
          Last.PhysicalSlotCount <=
              limits::kMaxJumpTableEntries - Range.PhysicalSlotCount &&
          Last.storageEnd() == Range.BaseAddr && Range.storageEnd()) {
        Last.PhysicalSlotCount += Range.PhysicalSlotCount;
        continue;
      }
    }
    Container = Next;
    Runs.push_back(Range);
  }
  return Runs;
}

bool addressOwnerMatches(const BinaryImage &Img,
                         const ModuleJumpTableOwner &Owner,
                         const JumpTableStorageRange &Range,
                         const ModuleAddressAnchor &Anchor) {
  switch (Anchor.OwnerKind) {
  case ModuleAddressOwnerKind::Unknown:
    return true;
  case ModuleAddressOwnerKind::Container:
    return Anchor.OwnerVA != InvalidVA &&
           Anchor.OwnerVA == storageRangeOwnerVA(Img, Range);
  case ModuleAddressOwnerKind::TableObject:
    return Anchor.OwnerVA != InvalidVA &&
           Anchor.OwnerVA == Owner.StorageIdentityVA;
  }
  return false;
}

bool isExactRelativeTableAnchor(
    const BinaryImage &Img,
    const std::set<va_t> *OccurrenceRelativeTableAnchors, va_t Address) {
  return Img.RelCodeTableAnchors.count(Address) != 0 ||
         (OccurrenceRelativeTableAnchors &&
          OccurrenceRelativeTableAnchors->count(Address) != 0);
}

bool storageEnvelopeContainsOrOnePast(
    const BinaryImage &Img, const ModuleJumpTableOwner &Owner,
    const ModuleAddressAnchor &Anchor,
    const std::set<va_t> *OccurrenceRelativeTableAnchors) {
  return std::any_of(
      Owner.PhysicalIdentityRanges.begin(), Owner.PhysicalIdentityRanges.end(),
      [&](const JumpTableStorageRange &Range) {
        if (!addressOwnerMatches(Img, Owner, Range, Anchor))
          return false;
        const std::optional<va_t> End = Range.storageEnd();
        if (!End || Anchor.Address < Range.BaseAddr || Anchor.Address > *End)
          return false;
        // A loader-authenticated relative-table anchor at the
        // exact end starts a new physical object.  Prefer that
        // identity over treating the address as one-past this
        // owner; ordinary unclaimed one-past pointers retain
        // their conservative object association.
        return Anchor.Address != *End ||
               !isExactRelativeTableAnchor(Img, OccurrenceRelativeTableAnchors,
                                           Anchor.Address);
      });
}

bool moduleAddressSummaryMayAliasOwner(
    const BinaryImage &Img,
    const std::map<va_t, std::set<va_t>> &TableObjectAliases,
    const ModuleJumpTableOwner &Owner, const ModuleAddressRootScope &Root) {
  switch (Root.OwnerKind) {
  case ModuleAddressOwnerKind::Unknown:
    return true;
  case ModuleAddressOwnerKind::Container:
    return Root.OwnerVA != InvalidVA &&
           std::any_of(Owner.PhysicalIdentityRanges.begin(),
                       Owner.PhysicalIdentityRanges.end(),
                       [&](const JumpTableStorageRange &Range) {
                         return storageRangeOwnerVA(Img, Range) == Root.OwnerVA;
                       });
  case ModuleAddressOwnerKind::TableObject:
    if (Root.OwnerVA == InvalidVA)
      return false;
    if (Root.OwnerVA == Owner.StorageIdentityVA)
      return true;
    const auto It = TableObjectAliases.find(Root.OwnerVA);
    return It != TableObjectAliases.end() &&
           It->second.count(Owner.StorageIdentityVA) != 0;
  }
  return false;
}

struct StorageAccessIntersection {
  bool Complete = true;
  bool Any = false;
  std::set<va_t> RequestedSlots;
};

StorageAccessIntersection storageAccessIntersection(
    const BinaryImage &Img, const ModuleJumpTableOwner &Owner,
    const ModuleAddressAnchor &Anchor, uint16_t AccessSize) {
  StorageAccessIntersection Result;
  const va_t Address = Anchor.Address;
  if (AccessSize == 0 || AccessSize > InvalidVA - Address) {
    Result.Complete = false;
    return Result;
  }
  const va_t AccessEnd = Address + AccessSize;
  size_t Work = 0;
  for (const JumpTableStorageRange &Range : Owner.PhysicalIdentityRanges) {
    if (!addressOwnerMatches(Img, Owner, Range, Anchor))
      continue;
    if (Range.EntrySize == 0 || Range.EntryStride < Range.EntrySize ||
        Range.PhysicalSlotCount == 0 ||
        Range.PhysicalSlotCount > limits::kMaxJumpTableEntries - Work) {
      Result.Complete = false;
      return Result;
    }
    Work += Range.PhysicalSlotCount;
    const std::optional<va_t> RangeEnd = Range.storageEnd();
    if (!RangeEnd) {
      Result.Complete = false;
      return Result;
    }
    if (AccessEnd <= Range.BaseAddr || Address >= *RangeEnd)
      continue;

    // Solve `[A,A+N) intersects [B+i*S,B+i*S+E)` without enumerating slots.
    // First is the lowest slot whose occupied bytes end after Address; Last is
    // the highest slot whose occupied bytes start before AccessEnd.
    uint64_t First = 0;
    if (Address >= Range.BaseAddr &&
        Address - Range.BaseAddr >= Range.EntrySize)
      First =
          (Address - Range.BaseAddr - Range.EntrySize) / Range.EntryStride + 1;
    const uint64_t Last = (AccessEnd - 1 - Range.BaseAddr) / Range.EntryStride;
    if (First > Last || First >= Range.PhysicalSlotCount)
      continue;
    const uint64_t LastInRange =
        std::min<uint64_t>(Last, Range.PhysicalSlotCount - 1);
    for (uint64_t I = First; I <= LastInRange; ++I) {
      Result.Any = true;
      const va_t Slot = Range.BaseAddr + I * Range.EntryStride;
      if (Owner.RequestedSlots.count(Slot))
        Result.RequestedSlots.insert(Slot);
    }
  }
  return Result;
}

bool storageMayBeWritable(const BinaryImage &Img,
                          const ModuleJumpTableOwner &Owner, va_t Entry) {
  // Kernel .rodata can include boot-writable state in the same section.
  // The loader checks the precise immutable prefix, the parent and all
  // relocations. Only that complete label array has this narrower owner.
  if (Img.X86LinuxSites && Owner.PhysicalIdentityRanges.size() == 1) {
    const auto &Range = Owner.PhysicalIdentityRanges.front();
    const unsigned Word = Img.getPointerSize();
    if (Range.EntrySize == Word && Range.EntryStride == Word &&
        Range.PhysicalSlotCount <= limits::kMaxJumpTableEntries)
      if (const auto *Labels = x86LinuxLabelTable(Img, Entry);
          Labels && Labels->Base == Range.BaseAddr &&
          Labels->Bytes / Word == Range.PhysicalSlotCount)
        return false;
  }
  size_t Work = 0;
  for (const JumpTableStorageRange &Range : Owner.PhysicalIdentityRanges) {
    if (Range.EntrySize == 0 || Range.EntryStride < Range.EntrySize ||
        Range.PhysicalSlotCount == 0 ||
        Range.PhysicalSlotCount > limits::kMaxJumpTableEntries - Work)
      return true;
    Work += Range.PhysicalSlotCount;
    for (uint64_t I = 0; I < Range.PhysicalSlotCount; ++I) {
      if (I != 0 && Range.EntryStride > (InvalidVA - Range.BaseAddr) / I)
        return true;
      const va_t Slot = Range.BaseAddr + I * Range.EntryStride;
      if (Range.EntrySize - 1 > InvalidVA - Slot)
        return true;
      const va_t Last = Slot + Range.EntrySize - 1;
      const Section *FirstSection = Img.getSectionFor(Slot);
      const Section *LastSection = Img.getSectionFor(Last);
      if (FirstSection != LastSection) {
        const Segment *FirstSegment = Img.getSegmentFor(Slot);
        const Segment *LastSegment = Img.getSegmentFor(Last);
        if (FirstSection || LastSection || FirstSegment != LastSegment)
          return true;
      }
      if (isRuntimeWritableAddress(Img, Slot) ||
          isRuntimeWritableAddress(Img, Last))
        return true;
    }
  }
  return false;
}

std::vector<const LowOp *> instructionLoads(const LowFunc &Func,
                                            va_t InsnAddr) {
  std::vector<const LowOp *> Loads;
  for (const LowBlock &Block : Func.Blocks)
    for (const LowOp &Op : Block.Ops)
      if (Op.Addr == InsnAddr && Op.Opcode == NdOp::LOAD)
        Loads.push_back(&Op);
  return Loads;
}

bool isAuthenticatedTableLoad(const LowFunc &Func, va_t Addr, int Seq,
                              const ModuleJumpTableOwner &Owner) {
  for (const JumpTable &JT : Func.JumpTables) {
    if (JT.AnalysisOnly)
      continue;
    const bool SameStorage = std::any_of(
        JT.StorageRanges.begin(), JT.StorageRanges.end(),
        [&](const JumpTableStorageRange &Range) {
          return std::any_of(Owner.StorageRanges.begin(),
                             Owner.StorageRanges.end(),
                             [&](const JumpTableStorageRange &OwnerRange) {
                               return Range == OwnerRange;
                             });
        });
    if (!SameStorage)
      continue;
    if (std::any_of(JT.AuthenticatedTableLoads.begin(),
                    JT.AuthenticatedTableLoads.end(),
                    [&](const JumpTableOpOccurrence &Load) {
                      return Load.Addr == Addr && Load.Seq == Seq;
                    }))
      return true;
  }
  return false;
}

bool isUniquelyAuthenticatedTableLoad(const LowFunc &Func, va_t Addr,
                                      const ModuleJumpTableOwner &Owner) {
  const std::vector<const LowOp *> Loads = instructionLoads(Func, Addr);
  if (Loads.size() != 1)
    return false;
  const LowOp &LoadOp = *Loads.front();
  if (!isAuthenticatedTableLoad(Func, LoadOp.Addr, LoadOp.Seq, Owner))
    return false;
  return std::any_of(
      Func.JumpTables.begin(), Func.JumpTables.end(), [&](const JumpTable &JT) {
        return std::any_of(JT.AuthenticatedTableLoads.begin(),
                           JT.AuthenticatedTableLoads.end(),
                           [&](const JumpTableOpOccurrence &Load) {
                             return Load.Addr == LoadOp.Addr &&
                                    Load.Seq == LoadOp.Seq &&
                                    Load.Size == LoadOp.Output.Size;
                           });
      });
}

struct ModuleAddressUse {
  enum class Kind : uint8_t { Load, PointerEscape, WriteThrough };
  size_t FuncIndex = 0;
  va_t Addr = InvalidVA;
  int Seq = -1;
  Kind UseKind = Kind::PointerEscape;
  // Nonzero for an escape only when its single base and the whole extent
  // have been proved (vector publication or a kernel mapping alias).
  uint16_t AccessSize = 0;
  std::set<ModuleAddressAnchor> ExactAddresses;
  std::set<ModuleAddressRootScope> RootScopes;
  bool Imprecise = false;
};

using LowValueKey = std::tuple<VnodeSpace, uint64_t, uint16_t>;
struct ModuleAddressFacts {
  /// Finite may-owner summaries identify a table object, containing section
  /// or segment, or an unknown module object.  Concrete addresses live only
  /// in ExactValues, so summary scopes can never enter numeric arithmetic.
  std::set<ModuleAddressRootScope> Roots;
  std::set<ModuleAddressAnchor> ExactValues;
  std::set<int64_t> FrameOffsets;
  /// Persistent may-alias state for a STACK cell.  Once an address covering
  /// the cell escapes, later strong stores cannot make the cell private again:
  /// the external holder may read or overwrite it at any subsequent call.
  bool FrameCellEscaped = false;
  bool FrameCellPresent = false;
  bool FrameCellOutgoingSeed = false;
  bool MayBeNonFrame = false;
  bool Imprecise = false;
  bool ExactValuesWidened = false;
  /// All tracked addresses in this register came from ordinary BR edges.
  /// Reading it for a new definition or merging any other address retires
  /// the proof. Missing scalar arms still make the general value imprecise.
  bool UnchangedLanding = false;
  /// FrameOffsets grew past its finite bound (a pointer walking the frame in
  /// a loop).  The set then holds a single placeholder offset: the value is
  /// some frame address at an unknown offset, and MayBeNonFrame/Imprecise
  /// make every consumer treat it as such.
  bool FrameOffsetsWidened = false;

  bool empty() const { return Roots.empty() && ExactValues.empty(); }
  bool hasState() const {
    return !empty() || !FrameOffsets.empty() || MayBeNonFrame;
  }
  bool isPrivateFrameOnly() const {
    return FrameOffsets.size() == 1 && !MayBeNonFrame && empty() && !Imprecise;
  }
  bool operator==(const ModuleAddressFacts &Other) const {
    return Roots == Other.Roots && ExactValues == Other.ExactValues &&
           FrameOffsets == Other.FrameOffsets &&
           FrameCellEscaped == Other.FrameCellEscaped &&
           FrameCellPresent == Other.FrameCellPresent &&
           FrameCellOutgoingSeed == Other.FrameCellOutgoingSeed &&
           MayBeNonFrame == Other.MayBeNonFrame &&
           Imprecise == Other.Imprecise &&
           UnchangedLanding == Other.UnchangedLanding &&
           ExactValuesWidened == Other.ExactValuesWidened &&
           FrameOffsetsWidened == Other.FrameOffsetsWidened;
  }
};
using ModuleAddressState = std::map<LowValueKey, ModuleAddressFacts>;

/// Whether \p Now keeps every fact of \p Before: each of its keys, with the
/// same or more roots, exact values and frame offsets (a widened set keeps
/// them all) and every flag it set.
bool addressStateCovers(const ModuleAddressState &Now,
                        const ModuleAddressState &Before) {
  auto factsCover = [](const ModuleAddressFacts &A,
                       const ModuleAddressFacts &B) {
    auto includes = [](const auto &Big, const auto &Small) {
      return std::includes(Big.begin(), Big.end(), Small.begin(), Small.end());
    };
    auto keeps = [](bool A, bool B) { return A || !B; };
    return includes(A.Roots, B.Roots) &&
           (A.ExactValuesWidened || includes(A.ExactValues, B.ExactValues)) &&
           (A.FrameOffsetsWidened ||
            includes(A.FrameOffsets, B.FrameOffsets)) &&
           keeps(A.FrameCellEscaped, B.FrameCellEscaped) &&
           keeps(A.FrameCellPresent, B.FrameCellPresent) &&
           keeps(A.FrameCellOutgoingSeed, B.FrameCellOutgoingSeed) &&
           keeps(A.MayBeNonFrame, B.MayBeNonFrame) &&
           keeps(A.Imprecise, B.Imprecise) &&
           (!A.UnchangedLanding || B.UnchangedLanding || B.empty()) &&
           keeps(A.ExactValuesWidened, B.ExactValuesWidened) &&
           keeps(A.FrameOffsetsWidened, B.FrameOffsetsWidened);
  };
  for (const auto &[Key, Facts] : Before) {
    const auto It = Now.find(Key);
    if (It == Now.end() || !factsCover(It->second, Facts))
      return false;
  }
  return true;
}

/// The facts of \p State under keys in \p Space.  The map orders its keys by
/// space first, so they are one run of it: a scan of the registers need not
/// visit every frame cell and temporary, nor a scan of the frame the rest.
template <typename StateT> auto entriesIn(StateT &State, VnodeSpace Space) {
  return llvm::make_range(
      State.lower_bound(LowValueKey{Space, 0, 0}),
      State.upper_bound(LowValueKey{Space, std::numeric_limits<uint64_t>::max(),
                                    std::numeric_limits<uint16_t>::max()}));
}

struct ReturnedCodeEvidence {
  std::vector<std::set<va_t>> TargetsByFunction;
  std::vector<bool> CompleteByFunction;
  std::vector<std::vector<LowCxxContinuationExitEvidence>>
      OccurrencesByFunction;
  /// Whether OccurrencesByFunction names every RETURN of the function: one
  /// no instruction owns (in the block CFG recovery adds for a conditional
  /// tail call) has no identity an exit record could name.
  std::vector<bool> ExitsCompleteByFunction;
};

struct LocalUnwindContinuationEvidence {
  std::vector<std::set<va_t>> TargetsByFunction;
  std::vector<bool> CompleteByFunction;
  std::vector<bool> SawCallByFunction;
  std::vector<std::vector<LowSEHLocalUnwindEvidence>> SameFrameCallsByFunction;

  /// Count functions, none of which calls the local-unwind routine.
  void reset(size_t Count) {
    TargetsByFunction.assign(Count, {});
    CompleteByFunction.assign(Count, true);
    SawCallByFunction.assign(Count, false);
    SameFrameCallsByFunction.assign(Count, {});
  }
};

/// An import whose calls name a local-unwind continuation, whatever module
/// exports it.  Only what isLowSEHLocalUnwindCallee accepts says how such a
/// call resumes.
bool isLocalUnwindImport(const Import &Imported) {
  return stripLeadingUnderscores(Imported.Name) == "local_unwind";
}

/// Whether a call of \p Callee names a local-unwind continuation: the stub of
/// such an import, or the routine the image holds itself.
bool entersLocalUnwind(const BinaryImage &Img, va_t Callee) {
  const Import *Imported = Img.findImportStubAt(Callee);
  return (Imported && isLocalUnwindImport(*Imported)) ||
         isLowSEHLocalUnwindCallee(Img, Callee);
}

enum class ModuleAddressEdgeTraversal : uint8_t {
  OrdinaryAndExceptional,
  OrdinaryOnly,
  // Inventory each declared activation separately, without forwarding values
  // across a personality-defined exceptional edge. This mode never produces
  // an ordinary returned-continuation certificate.
  IndependentlyRootedOrdinaryOnly,
};

struct ModuleEvidenceBudget {
  explicit ModuleEvidenceBudget(
      std::optional<size_t> TestLimit,
      size_t Allowance = limits::kMaxJumpTableEvidenceWork)
      : Remaining(std::min(TestLimit.value_or(Allowance), Allowance)) {}

  size_t Remaining = 0;

  bool consume(size_t Amount = 1) {
    if (Amount > Remaining)
      return false;
    Remaining -= Amount;
    return true;
  }
};

LowValueKey lowValueKey(const NdVar &Value) {
  return {Value.Space, Value.Offset, Value.Size};
}

uint64_t coerceUnsigned(uint64_t Value, uint16_t Size) {
  if (Size == 0 || Size >= sizeof(uint64_t))
    return Value;
  return Value & ((uint64_t{1} << (Size * 8)) - 1);
}

uint64_t signExtendUnsigned(uint64_t Value, uint16_t InputSize,
                            uint16_t OutputSize) {
  Value = coerceUnsigned(Value, InputSize);
  if (InputSize != 0 && InputSize < sizeof(uint64_t)) {
    const unsigned InputBits = InputSize * 8;
    const uint64_t SignBit = uint64_t{1} << (InputBits - 1);
    if ((Value & SignBit) != 0)
      Value |= ~((uint64_t{1} << InputBits) - 1);
  }
  return coerceUnsigned(Value, OutputSize);
}

std::optional<int64_t> signedConstantAtArithmeticWidth(uint64_t Value,
                                                       uint16_t OutputSize) {
  if (OutputSize == 0 || OutputSize > sizeof(uint64_t))
    return std::nullopt;
  const unsigned Bits = OutputSize * 8;
  llvm::APInt Pattern(Bits, coerceUnsigned(Value, OutputSize));
  return Pattern.sextOrTrunc(64).getSExtValue();
}

bool adjustFrameOffsets(ModuleAddressFacts &Facts, uint64_t RawDelta,
                        uint16_t ArithmeticSize, bool Subtract) {
  if (Facts.FrameOffsets.empty() || Facts.FrameOffsetsWidened)
    return true;
  const std::optional<int64_t> Delta =
      signedConstantAtArithmeticWidth(RawDelta, ArithmeticSize);
  if (!Delta) {
    Facts.FrameOffsets.clear();
    Facts.MayBeNonFrame = true;
    Facts.Imprecise = true;
    return false;
  }
  std::set<int64_t> Adjusted;
  for (int64_t Offset : Facts.FrameOffsets) {
    int64_t Result = 0;
    const bool Overflow = Subtract ? llvm::SubOverflow(Offset, *Delta, Result)
                                   : llvm::AddOverflow(Offset, *Delta, Result);
    if (Overflow) {
      Facts.FrameOffsets.clear();
      Facts.MayBeNonFrame = true;
      Facts.Imprecise = true;
      return false;
    }
    Adjusted.insert(Result);
  }
  Facts.FrameOffsets = std::move(Adjusted);
  return true;
}

/// Collect occurrence-backed table-address uses that do not depend on loader
/// relocation maps.  This deliberately computes a may-set: retaining an extra
/// mirror field is harmless, while missing one can make a later function read
/// a stale zero.  Exact address provenance is required at the root; scalar
/// numeric coincidence never creates a use.  Each function's solve reads no
/// other function's state, so a caller that consumes only some functions'
/// results passes them as FunctionScope and the inventory reads those alone.
/// A function of a scope whose returned code or local unwinds cannot be read
/// then withholds its own evidence, which says nothing of the others'.
bool collectLowAddressUses(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    const std::vector<ModuleJumpTableOwner> &Owners,
    std::vector<ModuleAddressUse> &Uses, ModuleEvidenceBudget &Budget,
    std::optional<size_t> TestBudget,
    const std::set<va_t> *AdditionalExactRoots = nullptr,
    ReturnedCodeEvidence *ReturnedCode = nullptr,
    ModuleAddressEdgeTraversal EdgeTraversal =
        ModuleAddressEdgeTraversal::OrdinaryAndExceptional,
    LocalUnwindContinuationEvidence *LocalUnwind = nullptr,
    const std::set<va_t> *OccurrenceTableAnchors = nullptr,
    const LowSEHWritableImageRanges *SEHWritable = nullptr,
    const std::vector<bool> *FunctionScope = nullptr,
    const std::set<va_t> *ModuleEntries = nullptr) {
  auto inScope = [&](size_t FuncIndex) {
    return !FunctionScope || (*FunctionScope)[FuncIndex];
  };
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const std::vector<TargetRegisterRange> PreservedRanges =
      TRI.callPreservedRanges(Img.abiFormat());
  // The image's writable ranges, where the caller keeps them, are the ones
  // collectLowSEHRuntimeMemory would read again.  Only a local-unwind frame
  // proof reads runtime memory.
  const LowSEHRuntimeMemory SEHRuntimeMemory =
      LocalUnwind ? collectLowSEHRuntimeMemory(Img, Funcs, SEHWritable)
                  : LowSEHRuntimeMemory{};
  std::map<va_t, const LowFunc *> SEHCallees;
  if (LocalUnwind)
    for (const auto &Func : Funcs)
      if (!SEHCallees.emplace(Func.Entry, &Func).second)
        return false;
  // The fixed point may visit blocks a fixed number of times, or a number per
  // operation it reads where that is more: the work a solve needs grows with
  // the code, so a large module is no reason to give up.  Address-use
  // receipts and complete-CFG frame dataflow count different work. Charging
  // every lifted operation to the small address-use budget would reject a
  // straight-line function before its first continuation and would also
  // discard unrelated module ownership evidence. Keep a separate, cumulative
  // cap for frame transfers, joins and dependency hashing.  A queue debit
  // alone does not bound repeatedly visiting a long block, so every operation
  // in both the fixed point and the final recording pass is charged as well.
  size_t ScanOps = 0;
  for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex)
    // The frame proof of a local unwind reads the callees of its function.
    if (inScope(FuncIndex) || LocalUnwind)
      for (const LowBlock &Block : Funcs[FuncIndex].Blocks)
        ScanOps += Block.Ops.size();
  const size_t FixpointAllowance = std::max(
      size_t{limits::kMaxJumpTableEvidenceWork} *
          size_t{limits::kMaxMultiStageRetries},
      llvm::SaturatingMultiply(
          ScanOps,
          ::neverd::limits::pipeline::kPipelineLowIRAddressVisitsPerOp));
  const size_t TransferAllowance =
      llvm::SaturatingMultiply(FixpointAllowance, size_t{16});
  size_t SEHFrameWorkRemaining =
      std::min(TestBudget.value_or(TransferAllowance), TransferAllowance);
  auto failCollect = [](const char *, size_t = 0, va_t = InvalidVA) {
    return false;
  };
  // A test budget stands in for the visit allowance, which the transfer
  // account keeps sixteen times of.
  size_t FixpointWorkRemaining =
      std::min(TestBudget.value_or(FixpointAllowance), FixpointAllowance);
  size_t TransferWorkRemaining =
      llvm::SaturatingMultiply(FixpointWorkRemaining, size_t{16});
  if (ReturnedCode) {
    ReturnedCode->TargetsByFunction.assign(Funcs.size(), {});
    ReturnedCode->CompleteByFunction.assign(Funcs.size(), true);
    ReturnedCode->OccurrencesByFunction.assign(Funcs.size(), {});
    ReturnedCode->ExitsCompleteByFunction.assign(Funcs.size(), true);
  }
  if (LocalUnwind)
    LocalUnwind->reset(Funcs.size());

  std::map<va_t, std::vector<const ModuleJumpTableOwner *>> OwnersByContainer;
  for (const ModuleJumpTableOwner &Owner : Owners) {
    if (Owner.StorageIdentityVA == InvalidVA)
      return failCollect("invalid-owner-identity");
    std::set<va_t> OwnerContainers;
    for (const JumpTableStorageRange &Range : Owner.PhysicalIdentityRanges) {
      const va_t ContainerVA = storageRangeOwnerVA(Img, Range);
      if (ContainerVA == InvalidVA || !Range.storageEnd())
        return failCollect("invalid-owner-range");
      OwnerContainers.insert(ContainerVA);
    }
    for (va_t ContainerVA : OwnerContainers)
      OwnersByContainer[ContainerVA].push_back(&Owner);
  }
  std::set<va_t> AdditionalExactOwnerVAs;
  if (AdditionalExactRoots)
    for (va_t Address : *AdditionalExactRoots) {
      if (const Section *Sec = Img.getSectionFor(Address))
        AdditionalExactOwnerVAs.insert(Sec->VA);
      else if (const Segment *Seg = Img.getSegmentFor(Address))
        AdditionalExactOwnerVAs.insert(Seg->VA);
    }

  auto exactCouldMatchAnyOwner = [&](const ModuleAddressAnchor &Exact) {
    // Returned-code completeness is decided at the exact RETURN occurrence.
    // Keep every authenticated alternative until then: filtering an address
    // merely because its owner differs from every candidate owner would turn
    // `{candidate, other-exact}` into a falsely complete singleton.
    if (ReturnedCode && AdditionalExactRoots)
      return true;
    if (AdditionalExactRoots && AdditionalExactRoots->count(Exact.Address) != 0)
      return true;
    // PC-relative materialization commonly starts from the instruction-end
    // address and reaches the published code target through a constant ADD.
    // Retain intermediate exact values in the same authenticated container;
    // only final RETURN values that exactly match AdditionalExactRoots are
    // exported as continuation evidence.
    if (Exact.OwnerVA != InvalidVA &&
        AdditionalExactOwnerVAs.count(Exact.OwnerVA) != 0)
      return true;
    switch (Exact.OwnerKind) {
    case ModuleAddressOwnerKind::Unknown:
      return true;
    case ModuleAddressOwnerKind::Container:
      return Exact.OwnerVA != InvalidVA &&
             OwnersByContainer.count(Exact.OwnerVA) != 0;
    case ModuleAddressOwnerKind::TableObject:
      return Exact.OwnerVA != InvalidVA &&
             std::any_of(Owners.begin(), Owners.end(),
                         [&](const ModuleJumpTableOwner &Owner) {
                           return Owner.StorageIdentityVA == Exact.OwnerVA;
                         });
    }
    return false;
  };

  auto classifyExactRoot = [&](std::set<ModuleAddressRootScope> &Roots,
                               const ModuleAddressAnchor &Exact,
                               bool IncludeFallback) {
    if (Exact.OwnerKind == ModuleAddressOwnerKind::Unknown ||
        Exact.OwnerVA == InvalidVA) {
      if (IncludeFallback)
        Roots.insert({InvalidVA, ModuleAddressOwnerKind::Unknown});
      return false;
    }
    if (Exact.OwnerKind == ModuleAddressOwnerKind::TableObject) {
      Roots.insert({Exact.OwnerVA, ModuleAddressOwnerKind::TableObject});
      return true;
    }

    // A final public exact DataAddress occurrence for a relocation-backed
    // table slot supplies the same logical-object identity used by the local
    // CFG builder.  Loader-authenticated relative anchors carry that identity
    // directly.  In both cases keep every containing owner for an interior
    // anchor, but at an exact end prefer the adjacent object over the previous
    // table's one-past envelope.
    const bool IsExactTableAnchor =
        Img.RelCodeTableAnchors.count(Exact.Address) != 0 ||
        (OccurrenceTableAnchors &&
         OccurrenceTableAnchors->count(Exact.Address) != 0);
    bool MatchedTable = IsExactTableAnchor;
    if (IsExactTableAnchor)
      Roots.insert({Exact.Address, ModuleAddressOwnerKind::TableObject});
    if (auto It = OwnersByContainer.find(Exact.OwnerVA);
        It != OwnersByContainer.end()) {
      for (const ModuleJumpTableOwner *Owner : It->second) {
        if (Owner->StorageIdentityVA == InvalidVA)
          continue;
        const bool Contains =
            std::any_of(Owner->PhysicalIdentityRanges.begin(),
                        Owner->PhysicalIdentityRanges.end(),
                        [&](const JumpTableStorageRange &Range) {
                          if (storageRangeOwnerVA(Img, Range) != Exact.OwnerVA)
                            return false;
                          const std::optional<va_t> End = Range.storageEnd();
                          if (!End || Exact.Address < Range.BaseAddr ||
                              Exact.Address > *End)
                            return false;
                          if (IsExactTableAnchor && Exact.Address == *End)
                            return false;
                          return true;
                        });
        if (!Contains)
          continue;
        Roots.insert(
            {Owner->StorageIdentityVA, ModuleAddressOwnerKind::TableObject});
        MatchedTable = true;
      }
    }
    if (!MatchedTable && IncludeFallback)
      Roots.insert({Exact.OwnerVA, ModuleAddressOwnerKind::Container});
    return MatchedTable;
  };

  auto initializeExactRoots = [&](ModuleAddressFacts &Facts) {
    Facts.Roots.clear();
    for (auto It = Facts.ExactValues.begin(); It != Facts.ExactValues.end();) {
      if (!exactCouldMatchAnyOwner(*It))
        It = Facts.ExactValues.erase(It);
      else
        ++It;
    }
    for (const ModuleAddressAnchor &Exact : Facts.ExactValues)
      classifyExactRoot(Facts.Roots, Exact, true);
  };
  auto reclassifyExactRoots = [&](ModuleAddressFacts &Facts) {
    std::set<ModuleAddressRootScope> ObjectRoots;
    std::set<ModuleAddressRootScope> FallbackRoots;
    bool AllTableObjects = !Facts.ExactValues.empty();
    for (const ModuleAddressAnchor &Exact : Facts.ExactValues) {
      const bool IsTableObject = classifyExactRoot(ObjectRoots, Exact, false);
      AllTableObjects &= IsTableObject;
      if (!IsTableObject)
        classifyExactRoot(FallbackRoots, Exact, true);
    }
    if (AllTableObjects && !Facts.Imprecise && !Facts.ExactValuesWidened) {
      Facts.Roots = std::move(ObjectRoots);
      return;
    }
    Facts.Roots.insert(ObjectRoots.begin(), ObjectRoots.end());
    if (Facts.Roots.empty())
      Facts.Roots.insert(FallbackRoots.begin(), FallbackRoots.end());
  };

  // What one function's solve spends and records.  A solve reads the module
  // facts above and its own function, never another function's state.
  struct SolveAccounts {
    size_t Fixpoint = 0;
    size_t Transfer = 0;
    size_t SEHFrame = 0;
    size_t Evidence = 0;
    std::vector<ModuleAddressUse> Uses;
    // The register containing a register, which every read and write asks of
    // each register entry it scans; it depends on the target alone.
    llvm::DenseMap<std::pair<uint64_t, uint16_t>, std::pair<uint64_t, uint16_t>>
        WideRegisters;
  };
  auto solveFunction = [&](size_t FuncIndex, SolveAccounts &Accounts) {
    auto consumeFixpointWork = [&]() {
      if (Accounts.Fixpoint == 0)
        return false;
      --Accounts.Fixpoint;
      return true;
    };
    auto wideRegister = [&](uint64_t Offset, uint16_t Size) {
      auto [It, Inserted] = Accounts.WideRegisters.try_emplace({Offset, Size});
      if (Inserted)
        It->second = TRI.findWideReg(Offset, Size);
      return It->second;
    };
    const LowFunc &Func = Funcs[FuncIndex];
    const size_t BlockCount = Func.Blocks.size();
    std::map<int, size_t> PositionForId;
    for (size_t I = 0; I < BlockCount; ++I)
      PositionForId[Func.Blocks[I].Id] = I;
    std::map<std::pair<va_t, int>, RelocatedInstructionAddressOccurrence>
        ExactOutputMaterializations;
    auto sameOutputMaterialization =
        [](const RelocatedInstructionAddressOccurrence &Left,
           const RelocatedInstructionAddressOccurrence &Right) {
          // FieldVA identifies one provenance source, not a distinct result.
          // Multiple authenticated literals may feed the same exact output;
          // module transfer needs one value summary while LowFunc retains the
          // complete source occurrence set.  Every semantic result/role field
          // must still agree before the records can share an (Addr, Seq) key.
          return Left.TargetVA == Right.TargetVA &&
                 Left.TargetOwnerVA == Right.TargetOwnerVA &&
                 Left.Width == Right.Width &&
                 Left.Provenance == Right.Provenance &&
                 Left.OutputOpcode == Right.OutputOpcode &&
                 Left.OutputWitness == Right.OutputWitness;
        };
    for (const RelocatedInstructionAddressOccurrence &Occurrence :
         Func.RelocatedInstructionAddressOccurrences) {
      if (!Occurrence.DefinesOutput)
        continue;
      if (Occurrence.Authority ==
          RelocatedInstructionAddressProofKind::X86PCRelativeCodeAddress) {
        const va_t NormalizedTarget =
            normalizeCodeAddress(Occurrence.TargetVA, Img.Arch, Img.Mode);
        if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64) ||
            Occurrence.FieldVA != InvalidVA ||
            Occurrence.Width != Img.getPointerSize() ||
            Occurrence.Provenance != ConstantAddressProvenance::CodeAddress ||
            !Occurrence.PCRelativeFromInstructionEnd ||
            Occurrence.OutputOpcode != NdOp::COPY ||
            !Occurrence.OutputWitness.isReg() ||
            Occurrence.SeedInstructionAddr != Occurrence.InstructionAddr ||
            Occurrence.SeedOpSeq != Occurrence.OpSeq ||
            Occurrence.SeedOpcode != Occurrence.OutputOpcode ||
            !Occurrence.SeedInputWitness.isTemp() ||
            Occurrence.SeedInputWitness.Size != Occurrence.Width ||
            Occurrence.SeedOutputWitness != Occurrence.OutputWitness ||
            !Img.hasExecutableCodeOwnerAt(NormalizedTarget) ||
            !Img.relocatedTargetBelongsToOwner(NormalizedTarget,
                                               Occurrence.TargetOwnerVA) ||
            std::find(Func.CodeRefTargets.begin(), Func.CodeRefTargets.end(),
                      NormalizedTarget) == Func.CodeRefTargets.end())
          return failCollect("invalid-x86-code-address-materialization",
                             FuncIndex, Occurrence.InstructionAddr);
      }
      // A subset-path materialization does not describe the other reaching
      // values of the output.  Treating its relocation target as the complete
      // value set would lose another authenticated page (or an opaque live-in)
      // and could miss a writable-table escape.  Until the public witness can
      // carry every reaching alternative, make module arbitration incomplete:
      // its fallback preserves all mirrors and rejects writable static tables.
      if (Occurrence.OutputMayDepend)
        return failCollect("partial-output-materialization", FuncIndex,
                           Occurrence.InstructionAddr);
      if (Occurrence.InstructionAddr == InvalidVA || Occurrence.OpSeq < 0 ||
          Occurrence.TargetVA == InvalidVA ||
          Occurrence.TargetOwnerVA == InvalidVA ||
          Occurrence.OutputOpcode == NdOp::NOP ||
          (!Occurrence.OutputWitness.isReg() &&
           !Occurrence.OutputWitness.isTemp()) ||
          Occurrence.OutputWitness.Size == 0)
        return failCollect("invalid-output-materialization", FuncIndex,
                           Occurrence.InstructionAddr);
      const auto Key =
          std::make_pair(Occurrence.InstructionAddr, Occurrence.OpSeq);
      auto [It, Inserted] =
          ExactOutputMaterializations.emplace(Key, Occurrence);
      if (!Inserted && !sameOutputMaterialization(It->second, Occurrence))
        return failCollect("conflicting-output-materialization", FuncIndex,
                           Occurrence.InstructionAddr);
    }
    std::vector<ModuleAddressState> InStates(BlockCount);
    std::vector<ModuleAddressState> OutStates(BlockCount);
    // Only a terminal instruction guard with distinct, proven successors
    // can have a writeback that is certain on its fallthrough edge alone.
    std::map<std::pair<int, int>, ModuleAddressState> GuardFallthroughs;
    std::map<std::pair<va_t, int>, LowCxxContinuationExitEvidence>
        ReturnedOccurrences;
    std::optional<LowSEHFrameProof> SEHFrameProof;
    std::optional<pipeline_detail::HypPublications> HypUses;

    auto mergeFacts = [&](ModuleAddressFacts &Into,
                          const ModuleAddressFacts &From) {
      if (!From.empty())
        Into.UnchangedLanding =
            From.UnchangedLanding && (Into.empty() || Into.UnchangedLanding);
      Into.Roots.insert(From.Roots.begin(), From.Roots.end());
      Into.ExactValues.insert(From.ExactValues.begin(), From.ExactValues.end());
      Into.FrameOffsets.insert(From.FrameOffsets.begin(),
                               From.FrameOffsets.end());
      Into.FrameCellEscaped |= From.FrameCellEscaped;
      Into.FrameCellPresent |= From.FrameCellPresent;
      Into.FrameCellOutgoingSeed |= From.FrameCellOutgoingSeed;
      Into.MayBeNonFrame |= From.MayBeNonFrame;
      Into.Imprecise |= From.Imprecise;
      Into.ExactValuesWidened |= From.ExactValuesWidened;
      if (Into.ExactValuesWidened ||
          Into.ExactValues.size() >
              ::neverd::limits::pipeline::
                  kPipelineLowIRMaxExactAddressAlternatives) {
        Into.ExactValues.clear();
        Into.ExactValuesWidened = true;
        Into.Imprecise = true;
      }
      Into.FrameOffsetsWidened |= From.FrameOffsetsWidened;
      // An imprecise value that may lie outside the frame is read only for
      // whether it carries a frame address: its escape marks every frame
      // cell, a load through it reads none and a store through it clears
      // them all.  Its finite offsets would feed nothing but the convergence
      // test, so it takes the widened form now rather than gain one offset a
      // round until the bound widens it.
      if (!Into.FrameOffsets.empty() &&
          (Into.FrameOffsetsWidened || (Into.MayBeNonFrame && Into.Imprecise) ||
           Into.FrameOffsets.size() >
               ::neverd::limits::pipeline::
                   kPipelineLowIRMaxFrameOffsetAlternatives)) {
        Into.FrameOffsets = {0};
        Into.FrameOffsetsWidened = true;
        Into.MayBeNonFrame = true;
        Into.Imprecise = true;
      }
      const bool Complete =
          Into.Roots.size() <= limits::kMaxJumpTableEvidenceWork &&
          Into.FrameOffsets.size() <= limits::kMaxJumpTableEvidenceWork;
      return Complete;
    };
    auto mergePredecessors = [&](const LowBlock &Block,
                                 ModuleAddressState &Merged) {
      std::vector<int> Preds = Block.Preds;
      if (EdgeTraversal == ModuleAddressEdgeTraversal::OrdinaryAndExceptional)
        for (const ExceptionalEdge &Edge : Block.ExceptionalPreds)
          Preds.push_back(Edge.BlockId);
      if (Preds.empty())
        return true;
      std::map<LowValueKey, size_t> Seen;
      for (size_t N = 0; N < Preds.size(); ++N) {
        const int PredId = Preds[N];
        auto Pos = PositionForId.find(PredId);
        if (Pos == PositionForId.end())
          continue;
        const auto *Incoming = &OutStates[Pos->second];
        if (!GuardFallthroughs.empty()) {
          const auto Edge = GuardFallthroughs.find({PredId, Block.Id});
          if (Edge != GuardFallthroughs.end())
            Incoming = &Edge->second;
        }
        // On an ordinary BR Xn edge Xn contains this successor's PC.
        // An exception or a skipped operation supplies no such fact.
        const LowBlock &Pred = Func.Blocks[Pos->second];
        const LowOp *Transfer = Pred.Ops.empty() ? nullptr : &Pred.Ops.back();
        const bool CaseEdge =
            Img.Arch == Arch::AArch64 && !Owners.empty() &&
            N < Block.Preds.size() && Incoming == &OutStates[Pos->second] &&
            Transfer && Transfer->Opcode == NdOp::INDIR_BR &&
            Transfer->NumInputs == 1 && Transfer->Inputs[0].isReg() &&
            Transfer->Inputs[0].Size == 8 && Block.StartAddr != InvalidVA &&
            (Pred.InstructionBoundaries.empty() ||
             !hasLowInstructionControlFlag(
                 Pred.InstructionBoundaries.back().ControlFlags,
                 LowInstructionControlFlag::InstructionGuard));
        for (const auto &[Key, Facts] : *Incoming) {
          if (CaseEdge && Key == lowValueKey(Transfer->Inputs[0]) &&
              Facts.Imprecise && !Facts.empty() && !Facts.ExactValuesWidened &&
              Facts.FrameOffsets.empty() && !Facts.FrameOffsetsWidened) {
            ModuleAddressFacts Target = Facts;
            Target.ExactValues = {{Block.StartAddr}};
            Target.UnchangedLanding = true;
            if (!mergeFacts(Merged[Key], Target))
              return false;
          } else if (!mergeFacts(Merged[Key], Facts))
            return false;
          ++Seen[Key];
        }
      }
      for (auto &[Key, Facts] : Merged)
        if (Seen[Key] != Preds.size()) {
          Facts.Imprecise = true;
          Facts.MayBeNonFrame = true;
        }
      return true;
    };
    // A vector restore can choose between an ADR and a per-CPU load. The
    // missing fact on the load edge makes the join imprecise, even though
    // the only tracked address reaches MSR unchanged. Refine this operand
    // only at publication, never a root after arbitrary address arithmetic.
    auto vectorPublicationBytes =
        [&](const LowBlock &Join, size_t Index,
            const ModuleAddressFacts &Facts) -> uint16_t {
      const auto &Write = Join.Ops[Index];
      if (Write.NumInputs != 3 || Write.Output.Size ||
          Write.Inputs[0] !=
              NdVar::cst(static_cast<uint16_t>(Intrinsic::Msr), 2) ||
          Write.Inputs[1] != NdVar::scalar(AARCH64_SYSREG_VBAR_EL1, 2) ||
          Img.Arch != Arch::AArch64 || Img.IsRelocatable ||
          !Img.BytePatchRanges.empty() || Func.AnalysisOnly ||
          !Func.hasCompleteLiftCoverage() || Join.Preds.size() != 2 ||
          !Join.ExceptionalPreds.empty() || Facts.ExactValuesWidened ||
          Facts.ExactValues.size() != 1 || !Facts.FrameOffsets.empty() ||
          Facts.Roots.size() != 1 ||
          Facts.Roots.begin()->OwnerKind != ModuleAddressOwnerKind::Unknown)
        return 0;
      const NdVar Reg = Write.Inputs[2];
      if (!Reg.isReg() || Reg.Size != 8)
        return 0;
      auto A = PositionForId.find(Join.Preds[0]);
      auto B = PositionForId.find(Join.Preds[1]);
      if (A == PositionForId.end() || B == PositionForId.end())
        return 0;
      if (Func.Blocks[A->second].EndAddr == Join.StartAddr)
        std::swap(A, B);
      const auto &Head = Func.Blocks[A->second];
      const auto &Reload = Func.Blocks[B->second];
      if (Head.EndAddr != Reload.StartAddr ||
          Reload.EndAddr != Join.StartAddr || Head.Succs.size() != 2 ||
          !Head.hasSucc(Join.Id) || !Head.hasSucc(Reload.Id) ||
          Reload.Preds.size() != 1 || Reload.Preds.front() != Head.Id ||
          Reload.Succs.size() != 1 || Reload.Succs.front() != Join.Id ||
          !Head.ExceptionalPreds.empty() || !Head.ExceptionalSuccs.empty() ||
          !Reload.ExceptionalPreds.empty() ||
          !Reload.ExceptionalSuccs.empty() ||
          GuardFallthroughs.contains({Head.Id, Join.Id}) ||
          GuardFallthroughs.contains({Reload.Id, Join.Id}) ||
          Head.InstructionBoundaries.size() < 2 || Head.Ops.empty() ||
          Head.Ops.back().Opcode != NdOp::COND_BR || Reload.Ops.empty() ||
          Reload.Ops.back().Output != Reg ||
          !lowAArch64AddressLoadShapeIsValid(Reload.Ops.back()))
        return 0;
      const auto Key = lowValueKey(Reg);
      const auto &Direct = OutStates[A->second];
      const auto It = Direct.find(Key);
      if (It == Direct.end() || It->second.Imprecise ||
          It->second.ExactValues != Facts.ExactValues ||
          OutStates[B->second].contains(Key))
        return 0;
      const auto &Def =
          Head.InstructionBoundaries[Head.InstructionBoundaries.size() - 2];
      if (Def.OpCount != 1 || Def.FirstOp >= Head.Ops.size())
        return 0;
      const auto &ADR = Head.Ops[Def.FirstOp];
      const va_t Base = Facts.ExactValues.begin()->Address;
      if (ADR.Opcode != NdOp::COPY || ADR.Output != Reg || ADR.NumInputs != 1 ||
          ADR.Inputs[0] != NdVar::address(Base, 8))
        return 0;
      const auto &K = *Img.AArch64LinuxKernel;
      const auto End = K.vectorEnd(Img, Base);
      if (!End || *End <= Base || *End - Base > UINT16_MAX ||
          (K.TableSize && K.AlternativeSites.empty()))
        return 0;
      auto Fixed = [&](va_t PC) {
        const auto Jump =
            llvm::lower_bound(K.JumpLabels, PC, [](const auto &J, va_t VA) {
              return J.Site < VA;
            });
        return PC <= InvalidVA - 4 &&
               (Jump == K.JumpLabels.end() || Jump->Site != PC) &&
               !K.isReplacementStorage(PC) &&
               !K.mayPatchInstructions(Img, PC, PC + 4) &&
               !Img.hasUnappliedCodeRelocation(PC, 4);
      };
      auto IndependentEntry = [&](va_t PC) {
        return PC == Func.Entry || PC == Img.Entry ||
               Func.ModuleAnalysisRoots.contains(PC) ||
               Func.OrdinaryModuleAnalysisRoots.contains(PC) ||
               ModuleEntries->contains(PC);
      };
      // Both arms of a static key or a direct B/NOP alternative are
      // represented above. Only that single-word alternative is a pure
      // selector: replacement code can modify the register it forwards.
      const va_t Branch = Head.Ops.back().Addr;
      if (!Fixed(ADR.Addr) || !Fixed(Reload.Ops.back().Addr) ||
          Branch > InvalidVA - 4 || K.isReplacementStorage(Branch) ||
          Img.hasUnappliedCodeRelocation(Branch, 4) ||
          IndependentEntry(Branch) || !Fixed(Write.Addr) ||
          IndependentEntry(Write.Addr))
        return 0;
      if (K.mayPatchInstructions(Img, Branch, Branch + 4)) {
        const auto Alts = aarch64LinuxAlternativesFrom(Img, Branch);
        if (Alts.empty() || Alts.front().Site != Branch ||
            Alts.front().Size != 4 ||
            Alts.front().DirectTarget != Join.StartAddr)
          return 0;
      }
      // The compiler can schedule the stack-canary read between the
      // join and MSR. Check the complete prefix, including W aliases and
      // the address calculation of a load. No implicit register writers
      // or instruction gaps; another MSR also ends this backwards walk.
      va_t Next = Write.Addr;
      for (size_t I = Index; I; --I) {
        const auto &Op = Join.Ops[I - 1];
        if (Op.Addr != Next) {
          if (!Fixed(Op.Addr) || Op.Addr + 4 != Next ||
              IndependentEntry(Op.Addr))
            return 0;
          Next = Op.Addr;
        }
        const bool ReadSystem =
            Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 2 &&
            Op.Inputs[0] == NdVar::cst(unsigned(Intrinsic::Mrs), 2);
        if ((!ReadSystem && Op.Opcode != NdOp::COPY &&
             Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::LOAD) ||
            (!Op.Output.isTemp() && !Op.Output.isReg()) ||
            (Op.Output.isReg() && Op.Output.Offset == Reg.Offset))
          return 0;
        for (unsigned J = 0; J < Op.NumInputs; ++J)
          if (Op.Inputs[J].isReg() && Op.Inputs[J].Offset == Reg.Offset)
            return 0;
      }
      if (Next != Join.StartAddr ||
          (Index && !K.exceptionSitesIn(Next, Write.Addr).empty()))
        return 0;
      return static_cast<uint16_t>(*End - Base);
    };
    auto mergeAlternativeStates = [&](const ModuleAddressState &First,
                                      const ModuleAddressState &Second,
                                      ModuleAddressState &Merged) {
      std::map<LowValueKey, unsigned> Seen;
      auto MergeOne = [&](const ModuleAddressState &Alternative) {
        for (const auto &[Key, Facts] : Alternative) {
          if (!mergeFacts(Merged[Key], Facts))
            return false;
          ++Seen[Key];
        }
        return true;
      };
      if (!MergeOne(First) || !MergeOne(Second))
        return false;
      for (auto &[Key, Facts] : Merged)
        if (Seen[Key] != 2) {
          // The value/cell exists on only one execution of the predicated
          // instruction.  Keep its authenticated roots as may-information,
          // but never treat the missing arm as an exact definition.
          Facts.Imprecise = true;
          Facts.MayBeNonFrame = true;
        }
      return true;
    };
    auto transfer = [&](const LowBlock &Block, ModuleAddressState State,
                        std::vector<ModuleAddressUse> *RecordedUses,
                        ModuleAddressState &Result,
                        bool *FallthroughChanged = nullptr) {
      if (Block.Ops.size() > Accounts.Transfer)
        return false;
      Accounts.Transfer -= Block.Ops.size();
      // The architectural stack epoch is a durable fact only at the real
      // function entry.  A disconnected relocation root, or a path after an
      // opaque/pivoting SP definition, must never manufacture a fresh epoch 0
      // merely because the current state has no SP key.
      if (Block.StartAddr == Func.Entry && Img.getPointerSize() != 0) {
        ModuleAddressFacts &EntrySP =
            State[{VnodeSpace::REG, TRI.StackPointer,
                   static_cast<uint16_t>(Img.getPointerSize())}];
        EntrySP.FrameOffsets.insert(0);
      }
      struct RegisterLane {
        uint64_t WideOffset = 0;
        uint16_t WideSize = 0;
        uint16_t Begin = 0;
        uint16_t End = 0;
      };
      auto registerLane = [&](uint64_t Offset,
                              uint16_t Size) -> std::optional<RegisterLane> {
        if (Size == 0)
          return std::nullopt;
        if (TRI.isFlag(Offset, Size))
          return RegisterLane{Offset, Size, 0, Size};
        const auto [WideOffset, WideSize] = wideRegister(Offset, Size);
        int ByteOffset = 0;
        if (WideOffset != Offset || WideSize != Size) {
          ByteOffset = TRI.subRegByteOffset(Offset, Size, WideOffset, WideSize);
          if (ByteOffset < 0 ||
              static_cast<uint64_t>(ByteOffset) + Size > WideSize)
            return RegisterLane{Offset, Size, 0, Size};
        }
        return RegisterLane{WideOffset, WideSize,
                            static_cast<uint16_t>(ByteOffset),
                            static_cast<uint16_t>(ByteOffset + Size)};
      };
      auto registerLanesOverlap = [](const RegisterLane &Left,
                                     const RegisterLane &Right) {
        return Left.WideOffset == Right.WideOffset &&
               Left.WideSize == Right.WideSize && Left.Begin < Right.End &&
               Right.Begin < Left.End;
      };
      bool RegisterProjectionComplete = true;
      auto factsFor = [&](const NdVar &Value) {
        ModuleAddressFacts Facts;
        if (Value.Size == 0)
          return Facts;
        auto It = State.find(lowValueKey(Value));
        if (It != State.end() && Value.Space != VnodeSpace::REG)
          return It->second;
        if (Value.Space == VnodeSpace::REG) {
          const std::optional<RegisterLane> Requested =
              registerLane(Value.Offset, Value.Size);
          if (Requested) {
            bool Projected = false;
            if (It != State.end()) {
              Facts = It->second;
              Projected = true;
            }
            for (const auto &[Key, ExistingFacts] :
                 entriesIn(State, VnodeSpace::REG)) {
              const auto &[Space, Offset, Size] = Key;
              (void)Space;
              if (Key == lowValueKey(Value))
                continue;
              const std::optional<RegisterLane> Existing =
                  registerLane(Offset, Size);
              if (!Existing || Existing->WideOffset != Requested->WideOffset ||
                  Existing->WideSize != Requested->WideSize ||
                  Existing->Begin > Requested->Begin ||
                  Existing->End < Requested->End)
                continue;
              ModuleAddressFacts View = ExistingFacts;
              // A sub-register read is a value projection, not the original
              // pointer or frame-base identity.  Preserve the authenticated
              // object roots as may-dependencies, but do not turn coincident
              // low bits into a new exact address or frame epoch.
              if (Existing->Begin != Requested->Begin ||
                  Existing->End != Requested->End) {
                reclassifyExactRoots(View);
                View.ExactValues.clear();
                if (!View.FrameOffsets.empty()) {
                  View.FrameOffsets.clear();
                  View.MayBeNonFrame = true;
                }
                View.FrameCellEscaped = false;
                View.FrameCellPresent = false;
                View.FrameCellOutgoingSeed = false;
                View.Imprecise = true;
              }
              if (!Projected) {
                Facts = std::move(View);
                Projected = true;
              } else if (!mergeFacts(Facts, View)) {
                RegisterProjectionComplete = false;
                return Facts;
              }
            }
            if (Projected) {
              Facts.UnchangedLanding = false;
              return Facts;
            }
          }
        }
        if (Value.isConst()) {
          if (isExactAddressProvenance(Value.Provenance)) {
            const va_t Address = coerceUnsigned(Value.Offset, Value.Size);
            const ModuleAddressAnchor Anchor{
                Address, Value.AddressOwnerVA,
                Value.AddressOwnerVA == InvalidVA
                    ? ModuleAddressOwnerKind::Unknown
                    : ModuleAddressOwnerKind::Container};
            Facts.ExactValues.insert(Anchor);
            initializeExactRoots(Facts);
            Facts.MayBeNonFrame = !Facts.empty();
          }
          return Facts;
        }
        return Facts;
      };
      bool CheckedClear = false;
      bool RecordedClear = false;
      std::optional<pipeline_detail::CountedClear> Clear;
      auto addUse = [&](const LowOp &Op, ModuleAddressUse::Kind Kind,
                        const ModuleAddressFacts &Facts,
                        uint16_t AccessSize = 0) {
        if (!RecordedUses)
          return true;
        // Only occurrence-backed table-address roots participate in module
        // arbitration.  A frame-only address is handled by the frame-memory
        // escape lattice below; an arbitrary scalar/opaque pointer does not
        // become a may-alias to every table merely because it is imprecise.
        if (Facts.empty())
          return true;
        if (Accounts.Evidence == 0)
          return false;
        --Accounts.Evidence;
        ModuleAddressUse Use;
        Use.FuncIndex = FuncIndex;
        Use.Addr = Op.Addr;
        Use.Seq = Op.Seq;
        Use.UseKind = Kind;
        Use.AccessSize = AccessSize;
        // Only the recording pass can specialize the footprint. Leave
        // register propagation, writeback and frame escapes untouched.
        if (ModuleEntries && Facts.Imprecise &&
            Kind == ModuleAddressUse::Kind::WriteThrough &&
            Op.Opcode == NdOp::STORE && AccessSize == 8 && Op.NumInputs == 2 &&
            Op.Inputs[1].isConst() && Op.Inputs[1].Offset == 0) {
          if (!CheckedClear) {
            CheckedClear = true;
            bool Exhausted = false;
            Clear = pipeline_detail::aarch64CountedClear(
                Img, Func, Block, PositionForId, *ModuleEntries,
                Accounts.Transfer, Exhausted);
            if (Exhausted)
              return false;
          }
          if (Clear && Op.Addr >= Block.StartAddr &&
              Op.Addr < Block.EndAddr - 8) {
            // Each STORE spends its own evidence, but the same aggregate
            // footprint need only be intersected with each owner once.
            if (RecordedClear)
              return true;
            RecordedClear = true;
            Use.AccessSize = Clear->Bytes;
            Use.ExactAddresses.insert(ModuleAddressAnchor{Clear->Start});
            RecordedUses->push_back(std::move(Use));
            return true;
          }
        }
        // Exact transforms name the concrete field being read.  Roots are
        // retained for imprecise arithmetic/merges, where any address in the
        // containing physical object may be reached and the whole owner must
        // be preserved.
        if (!Facts.Imprecise && !Facts.ExactValues.empty())
          Use.ExactAddresses = Facts.ExactValues;
        else {
          Use.RootScopes = Facts.Roots;
          Use.ExactAddresses = Facts.ExactValues;
        }
        Use.Imprecise = Facts.Imprecise;
        RecordedUses->push_back(std::move(Use));
        return true;
      };
      auto coerceFacts = [&](ModuleAddressFacts Facts, uint16_t Size) {
        std::set<ModuleAddressAnchor> Coerced;
        for (ModuleAddressAnchor Anchor : Facts.ExactValues) {
          Anchor.Address = coerceUnsigned(Anchor.Address, Size);
          Coerced.insert(Anchor);
        }
        Facts.ExactValues = std::move(Coerced);
        reclassifyExactRoots(Facts);
        return Facts;
      };
      auto signExtendFacts = [&](ModuleAddressFacts Facts, uint16_t InputSize,
                                 uint16_t OutputSize) {
        std::set<ModuleAddressAnchor> ExtendedValues;
        for (ModuleAddressAnchor Anchor : Facts.ExactValues) {
          Anchor.Address =
              signExtendUnsigned(Anchor.Address, InputSize, OutputSize);
          ExtendedValues.insert(Anchor);
        }
        Facts.ExactValues = std::move(ExtendedValues);
        reclassifyExactRoots(Facts);
        return Facts;
      };
      auto frameMemoryKey = [](int64_t Offset, uint16_t Size) {
        return LowValueKey{VnodeSpace::STACK, static_cast<uint64_t>(Offset),
                           Size};
      };
      auto allFrameMemoryEscapedKey = []() {
        // Real memory accesses never have width zero.  A zero-width STACK
        // cell is therefore an unambiguous lattice sentinel saying that an
        // imprecise frame address escaped and every present/future frame cell
        // must be treated as externally aliased.
        return LowValueKey{VnodeSpace::STACK, uint64_t{0}, uint16_t{0}};
      };
      auto frameIntervalsOverlap = [](int64_t Left, uint16_t LeftSize,
                                      int64_t Right, uint16_t RightSize) {
        if (LeftSize == 0 || RightSize == 0)
          return true;
        int64_t LeftEnd = 0;
        int64_t RightEnd = 0;
        if (llvm::AddOverflow(Left, static_cast<int64_t>(LeftSize), LeftEnd) ||
            llvm::AddOverflow(Right, static_cast<int64_t>(RightSize), RightEnd))
          return true;
        return Left < RightEnd && Right < LeftEnd;
      };
      auto eraseFrameMemory = [&](const ModuleAddressFacts &Address,
                                  uint16_t AccessSize) {
        const bool Exact = Address.isPrivateFrameOnly();
        const int64_t ExactOffset =
            Exact ? *Address.FrameOffsets.begin() : int64_t{0};
        for (auto It = State.begin(); It != State.end();) {
          const auto &[Space, RawOffset, StoredSize] = It->first;
          if (Space != VnodeSpace::STACK) {
            ++It;
            continue;
          }
          const int64_t StoredOffset = static_cast<int64_t>(RawOffset);
          if (!Exact || frameIntervalsOverlap(ExactOffset, AccessSize,
                                              StoredOffset, StoredSize)) {
            if (It->second.FrameCellEscaped) {
              ModuleAddressFacts Tombstone;
              Tombstone.FrameCellEscaped = true;
              It->second = std::move(Tombstone);
              ++It;
            } else {
              It = State.erase(It);
            }
          } else {
            ++It;
          }
        }
      };
      auto markFrameMemoryEscaped = [&](const ModuleAddressFacts &Address,
                                        uint16_t AccessSize) {
        if (AccessSize == 0)
          return false;
        // A finite may-set is sufficient: every frame alternative becomes a
        // persistent escaped interval.  A simultaneous non-frame arm is
        // handled by the ordinary pointer-escape use and does not erase the
        // known frame aliases.  An empty set simply means this value carried
        // no frame address to mark.
        if (Address.FrameOffsets.empty())
          return true;
        if (Address.Imprecise || Address.MayBeNonFrame ||
            Address.FrameOffsets.size() != 1) {
          State[allFrameMemoryEscapedKey()].FrameCellEscaped = true;
          for (auto &[Key, Stored] : entriesIn(State, VnodeSpace::STACK))
            Stored.FrameCellEscaped = true;
          return true;
        }
        for (int64_t EscapedOffset : Address.FrameOffsets) {
          for (auto &[Key, Stored] : State) {
            const auto &[Space, RawOffset, StoredSize] = Key;
            if (Space == VnodeSpace::STACK &&
                frameIntervalsOverlap(EscapedOffset, AccessSize,
                                      static_cast<int64_t>(RawOffset),
                                      StoredSize))
              Stored.FrameCellEscaped = true;
          }
          State[frameMemoryKey(EscapedOffset, AccessSize)].FrameCellEscaped =
              true;
        }
        return true;
      };
      auto frameMemoryMayHaveEscaped = [&](const ModuleAddressFacts &Address,
                                           uint16_t AccessSize) {
        if (AccessSize == 0 || Address.FrameOffsets.empty() ||
            Address.MayBeNonFrame || Address.Imprecise)
          return true;
        for (int64_t Offset : Address.FrameOffsets)
          for (const auto &[Key, Stored] :
               entriesIn(State, VnodeSpace::STACK)) {
            const auto &[Space, RawOffset, StoredSize] = Key;
            (void)Space;
            if (Stored.FrameCellEscaped &&
                frameIntervalsOverlap(Offset, AccessSize,
                                      static_cast<int64_t>(RawOffset),
                                      StoredSize))
              return true;
          }
        return false;
      };
      auto loadFrameMemory = [&](const ModuleAddressFacts &Address,
                                 uint16_t AccessSize) {
        ModuleAddressFacts Loaded;
        if (AccessSize == 0 || Address.FrameOffsets.empty())
          return Loaded;
        if (Address.MayBeNonFrame) {
          Loaded.MayBeNonFrame = true;
          Loaded.Imprecise = true;
          return Loaded;
        }
        bool MissingAlternative = false;
        for (int64_t LoadOffset : Address.FrameOffsets) {
          bool Found = false;
          for (const auto &[Key, Stored] :
               entriesIn(State, VnodeSpace::STACK)) {
            const auto &[Space, RawOffset, StoredSize] = Key;
            (void)Space;
            if (!frameIntervalsOverlap(LoadOffset, AccessSize,
                                       static_cast<int64_t>(RawOffset),
                                       StoredSize))
              continue;
            Found = true;
            if (Stored.FrameCellEscaped) {
              Loaded = ModuleAddressFacts{};
              Loaded.MayBeNonFrame = true;
              Loaded.Imprecise = true;
              return Loaded;
            }
            if (!mergeFacts(Loaded, Stored)) {
              Loaded = ModuleAddressFacts{};
              Loaded.MayBeNonFrame = true;
              Loaded.Imprecise = true;
              return Loaded;
            }
            if (LoadOffset != static_cast<int64_t>(RawOffset) ||
                AccessSize != StoredSize)
              Loaded.Imprecise = true;
          }
          MissingAlternative |= !Found;
        }
        Loaded.Imprecise |=
            Address.FrameOffsets.size() != 1 || MissingAlternative;
        Loaded.MayBeNonFrame |= MissingAlternative;
        // These flags describe the STACK cell, not the value loaded from it.
        Loaded.FrameCellEscaped = false;
        Loaded.FrameCellPresent = false;
        Loaded.FrameCellOutgoingSeed = false;
        return Loaded;
      };
      auto escapeFrameAddress = [&](const LowOp &Op,
                                    const ModuleAddressFacts &Address,
                                    uint16_t AccessSize) {
        if (Address.FrameOffsets.empty())
          return true;
        const ModuleAddressFacts Contents =
            loadFrameMemory(Address, AccessSize);
        if (!addUse(Op, ModuleAddressUse::Kind::PointerEscape, Contents) ||
            !markFrameMemoryEscaped(Address, AccessSize))
          return false;
        eraseFrameMemory(Address, AccessSize);
        return true;
      };
      auto storeFrameMemory = [&](int64_t Offset, uint16_t AccessSize,
                                  ModuleAddressFacts Stored,
                                  bool EscapedCell = false) {
        Stored.FrameCellEscaped = EscapedCell;
        Stored.FrameCellPresent = true;
        Stored.FrameCellOutgoingSeed = false;
        const ModuleAddressFacts CurrentSP = factsFor(NdVar::reg(
            TRI.StackPointer, static_cast<uint16_t>(TRI.PointerSize)));
        if (CurrentSP.isPrivateFrameOnly()) {
          int64_t OutgoingBase = *CurrentSP.FrameOffsets.begin();
          if (Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF) {
            int64_t WithShadow = 0;
            if (!llvm::AddOverflow(OutgoingBase, int64_t{32}, WithShadow))
              OutgoingBase = WithShadow;
          }
          Stored.FrameCellOutgoingSeed = Offset == OutgoingBase;
        }
        State[frameMemoryKey(Offset, AccessSize)] = std::move(Stored);
      };

      std::map<size_t, size_t> GuardEnds;
      std::optional<int> WritebackSuccessor;
      for (const LowInstructionBoundary &Boundary :
           Block.InstructionBoundaries) {
        if (!hasLowInstructionControlFlag(
                Boundary.ControlFlags,
                LowInstructionControlFlag::InstructionGuard))
          continue;
        if (Boundary.FirstOp > Block.Ops.size() || Boundary.OpCount == 0 ||
            Boundary.OpCount > Block.Ops.size() - Boundary.FirstOp)
          return false;
        const size_t First = static_cast<size_t>(Boundary.FirstOp);
        const size_t End = First + static_cast<size_t>(Boundary.OpCount);
        if (!GuardEnds.emplace(First, End).second)
          return false;
        // A direct guard can skip the final register writeback (e.g. a
        // faulting load). The old destination survives on the skip edge,
        // not on the edge that executes the write. Never separate edges
        // that share a destination or lack a matching physical successor.
        if (!FallthroughChanged || Boundary.DelaySlot ||
            End != Block.Ops.size() || Boundary.OpCount < 2 ||
            Boundary.Address + Boundary.Size != Block.EndAddr ||
            Block.Succs.size() != 2 || !Block.ExceptionalSuccs.empty())
          continue;
        const LowOp &Guard = Block.Ops[End - 2];
        const LowOp &Write = Block.Ops.back();
        if (Guard.Opcode != NdOp::COND_BR || Guard.NumInputs != 2 ||
            !Guard.Inputs[0].isConst() || Guard.Addr != Boundary.Address ||
            Write.Addr != Guard.Addr || Write.Opcode != NdOp::SUBBYTES ||
            !Write.Output.isReg() || Guard.Inputs[0].Offset == Block.EndAddr ||
            std::any_of(
                Block.Ops.begin() + First, Block.Ops.end() - 2,
                [](const LowOp &Op) { return Op.Opcode == NdOp::COND_BR; }))
          continue;
        bool HasSkip = false;
        std::optional<int> Next;
        for (int Id : Block.Succs) {
          const auto It = PositionForId.find(Id);
          if (It == PositionForId.end())
            continue;
          const va_t Address = Func.Blocks[It->second].StartAddr;
          HasSkip |= Address == Guard.Inputs[0].Offset;
          if (Address == Block.EndAddr)
            Next = Id;
        }
        if (HasSkip)
          WritebackSuccessor = Next;
      }
      std::optional<ModuleAddressState> GuardSkipState;
      size_t ActiveGuardEnd = 0;
      auto finishInstructionGuard = [&](size_t NextOp) {
        if (!GuardSkipState || NextOp != ActiveGuardEnd)
          return true;
        ModuleAddressState Joined;
        if (!mergeAlternativeStates(*GuardSkipState, State, Joined))
          return false;
        if (WritebackSuccessor && NextOp == Block.Ops.size()) {
          auto &Edge = GuardFallthroughs[{Block.Id, *WritebackSuccessor}];
          if (Edge != State) {
            Edge = std::move(State);
            *FallthroughChanged = true;
          }
        }
        State = std::move(Joined);
        GuardSkipState.reset();
        ActiveGuardEnd = 0;
        return true;
      };

      for (size_t OpIndex = 0; OpIndex < Block.Ops.size(); ++OpIndex) {
        if (auto It = GuardEnds.find(OpIndex); It != GuardEnds.end()) {
          if (GuardSkipState)
            return false;
          GuardSkipState = State;
          ActiveGuardEnd = It->second;
        }
        const LowOp &Op = Block.Ops[OpIndex];
        std::optional<ModuleAddressFacts> MemoryEffectOutput;
        const LowMemoryOperandView Memory = lowMemoryOperands(Op);
        const bool IsMemoryEffect =
            Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE ||
            Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
            Op.Opcode == NdOp::ATOMIC_CMPXCHG;
        if (IsMemoryEffect && !Memory.Complete)
          return false;
        if (Img.Arch == Arch::AArch64 &&
            lowAArch64AddressLoadShapeIsValid(Op)) {
          // The original checked load observes its address without publishing
          // it or clobbering ABI argument registers. Keep both operand roots
          // as a conservative read footprint; neither the effective address
          // nor the loaded value is an unchecked base-plus-index expression.
          ModuleAddressFacts Address =
              factsFor(Op.Inputs[kAddressMemoryBaseOperand + 1]);
          if (!mergeFacts(Address,
                          factsFor(Op.Inputs[kAddressMemoryIndexOperand + 1])))
            return false;
          reclassifyExactRoots(Address);
          Address.Imprecise = true;
          if (!addUse(Op, ModuleAddressUse::Kind::Load, Address,
                      Op.Output.Size))
            return false;
          if (!Address.FrameOffsets.empty()) {
            // A dynamic checked address can read any retained private spill.
            // Preserve their possible pointee roots without claiming an exact
            // address, frame-cell identity, or successful access. A later use
            // of the loaded pointer must still expose a writable table.
            ModuleAddressFacts Loaded;
            for (const auto &[Key, Stored] :
                 entriesIn(State, VnodeSpace::STACK))
              if (std::get<2>(Key) != 0 && !mergeFacts(Loaded, Stored))
                return false;
            reclassifyExactRoots(Loaded);
            Loaded.ExactValues.clear();
            Loaded.FrameCellEscaped = false;
            Loaded.FrameCellPresent = false;
            Loaded.FrameCellOutgoingSeed = false;
            Loaded.MayBeNonFrame = true;
            Loaded.Imprecise = true;
            MemoryEffectOutput = std::move(Loaded);
          }
        } else if (Op.Opcode == NdOp::LOAD && Memory.Complete) {
          if (!addUse(Op, ModuleAddressUse::Kind::Load,
                      factsFor(*Memory.Address), Memory.AccessSize))
            return false;
        } else if (Op.Opcode == NdOp::STORE && Memory.Complete) {
          // Writing through a table-derived pointer invalidates the static
          // index-to-target mapping.  Storing the pointer value merely exposes
          // it to arbitrary downstream indexing; keep these effects separate
          // so module arbitration can reject the former table while only
          // retaining mirrors for the latter.
          const ModuleAddressFacts Destination = factsFor(*Memory.Address);
          ModuleAddressFacts StoredValue = factsFor(*Memory.StoredValue);
          const bool EscapedPrivateCell =
              Destination.isPrivateFrameOnly() &&
              frameMemoryMayHaveEscaped(Destination, Memory.AccessSize);
          const bool StoredValueEscapes =
              !Destination.isPrivateFrameOnly() || EscapedPrivateCell;
          if (StoredValueEscapes &&
              !escapeFrameAddress(Op, StoredValue, TRI.PointerSize))
            return false;
          eraseFrameMemory(Destination, Memory.AccessSize);
          if (Destination.isPrivateFrameOnly()) {
            if (EscapedPrivateCell) {
              // Even an externally aliased cell records a concrete write at
              // the current call-site stack coordinate.  Its contents remain
              // unknown, but the presence marker is needed to advance over a
              // scalar ABI slot and inspect later stack arguments.
              storeFrameMemory(*Destination.FrameOffsets.begin(),
                               Memory.AccessSize, ModuleAddressFacts{}, true);
            } else {
              storeFrameMemory(*Destination.FrameOffsets.begin(),
                               Memory.AccessSize, StoredValue);
            }
          }
          // Keep the forward facts (including private spills) as they
          // were. Only the escaped store may use a complete set of
          // independently proved incoming callback addresses.
          if (RecordedUses && ModuleEntries && StoredValueEscapes &&
              Img.AArch64LinuxKernel && Op.Addr == Block.StartAddr &&
              Memory.AccessSize == 8 && StoredValue.Imprecise &&
              !StoredValue.ExactValuesWidened &&
              !StoredValue.ExactValues.empty() &&
              StoredValue.FrameOffsets.empty() &&
              StoredValue.Roots.size() == 1 &&
              StoredValue.Roots.begin()->OwnerKind ==
                  ModuleAddressOwnerKind::Unknown &&
              GuardFallthroughs.empty()) {
            bool Exhausted = false;
            const auto Targets = pipeline_detail::aarch64StoredCallbacks(
                Img, Func, Block, OpIndex, *Memory.StoredValue, PositionForId,
                *ModuleEntries, Accounts.Transfer, Exhausted);
            if (Exhausted)
              return false;
            if (llvm::all_of(StoredValue.ExactValues, [&](const auto &A) {
                  return llvm::is_contained(Targets, A.Address);
                })) {
              for (va_t Target : Targets)
                StoredValue.ExactValues.insert({Target});
              StoredValue.Imprecise = false;
            }
          }
          if (!addUse(Op, ModuleAddressUse::Kind::WriteThrough, Destination,
                      Memory.AccessSize) ||
              (StoredValueEscapes &&
               !addUse(Op, ModuleAddressUse::Kind::PointerEscape, StoredValue)))
            return false;
        } else if ((Op.Opcode == NdOp::ATOMIC_XCHG ||
                    Op.Opcode == NdOp::ATOMIC_ADD ||
                    Op.Opcode == NdOp::ATOMIC_CMPXCHG) &&
                   Memory.Complete) {
          const ModuleAddressFacts Destination = factsFor(*Memory.Address);
          const ModuleAddressFacts StoredValue = factsFor(*Memory.StoredValue);
          const uint16_t AccessSize = Memory.AccessSize;
          ModuleAddressFacts OldValue =
              loadFrameMemory(Destination, AccessSize);
          if (OldValue.hasState())
            MemoryEffectOutput = OldValue;
          const bool EscapedPrivateCell =
              Destination.isPrivateFrameOnly() &&
              frameMemoryMayHaveEscaped(Destination, AccessSize);
          const bool StoredValueEscapes =
              !Destination.isPrivateFrameOnly() || EscapedPrivateCell;
          if (StoredValueEscapes &&
              !escapeFrameAddress(Op, StoredValue, TRI.PointerSize))
            return false;
          eraseFrameMemory(Destination, AccessSize);

          if (Destination.isPrivateFrameOnly() && !EscapedPrivateCell) {
            const int64_t Offset = *Destination.FrameOffsets.begin();
            if (Op.Opcode == NdOp::ATOMIC_XCHG) {
              ModuleAddressFacts NewValue = StoredValue;
              storeFrameMemory(Offset, AccessSize, std::move(NewValue));
            } else if (Op.Opcode == NdOp::ATOMIC_CMPXCHG) {
              ModuleAddressFacts Possible = OldValue;
              if (!mergeFacts(Possible, StoredValue))
                return false;
              Possible.Imprecise = true;
              storeFrameMemory(Offset, AccessSize, std::move(Possible));
            }
            // ATOMIC_ADD transforms the cell value; after the kill above no
            // exact frame-memory fact may survive.
          }
          if (!addUse(Op, ModuleAddressUse::Kind::WriteThrough, Destination,
                      AccessSize))
            return false;
          if (StoredValueEscapes &&
              !addUse(Op, ModuleAddressUse::Kind::PointerEscape, StoredValue))
            return false;
        } else if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
                   (Op.Opcode == NdOp::INTRINSIC &&
                    !lowIntrinsicHasOnlyValueEffects(Op) &&
                    !lowIntrinsicWritesOnlyItsOutput(Op) &&
                    !lowIntrinsicMovesX87State(Op)) ||
                   Op.Opcode == NdOp::RETURN) {
          if (Op.Opcode == NdOp::RETURN) {
            ModuleAddressFacts Returned;
            std::vector<ModuleAddressFacts> EscapedFrameAddresses;
            bool HasExplicitReturnValue = false;
            auto mergeReturnValue = [&](const ModuleAddressFacts &Value) {
              ModuleAddressFacts NonFrameValue = Value;
              NonFrameValue.FrameOffsets.clear();
              NonFrameValue.FrameCellEscaped = false;
              if (!mergeFacts(Returned, NonFrameValue))
                return false;
              if (!Value.FrameOffsets.empty()) {
                const ModuleAddressFacts Contents =
                    loadFrameMemory(Value, TRI.PointerSize);
                if (!mergeFacts(Returned, Contents))
                  return false;
                EscapedFrameAddresses.push_back(Value);
              }
              return true;
            };
            for (uint8_t I = 0; I < Op.NumInputs; ++I) {
              const NdVar &Input = Op.Inputs[I];
              if (Input.isReg() && TRI.isLinkRegister(Input.Offset))
                continue;
              HasExplicitReturnValue = true;
              if (!mergeReturnValue(factsFor(Input)))
                return false;
            }
            if (!HasExplicitReturnValue) {
              // ARM/AArch64 RETURN carries the control-flow target (LR/X30),
              // not the returned value.  In that representation recover the
              // ordinary scalar ABI result explicitly.  Do not treat every
              // register that *could* participate in a multi-register struct
              // return as live: without a signature that made i386 EDX and
              // AArch64 X1 false pointer escapes whenever they merely held a
              // stale unrelated value at an ordinary scalar return.
              for (const auto &[Key, Facts] :
                   entriesIn(State, VnodeSpace::REG)) {
                const auto &[Space, Offset, Size] = Key;
                (void)Space;
                (void)Size;
                const bool IsPrimaryIntegerReturn = Offset == TRI.IntReturnReg;
                const bool IsPrimaryFPReturn =
                    TRI.FPReturnReg != 0 && Offset == TRI.FPReturnReg;
                if ((IsPrimaryIntegerReturn || IsPrimaryFPReturn) &&
                    !mergeReturnValue(Facts))
                  return false;
              }
            }
            if (RecordedUses && ReturnedCode &&
                (Op.Addr == InvalidVA || Op.Seq < 0)) {
              // No exit record can name this RETURN, so neither what this
              // function returns nor its exits are complete.  That is this
              // function's evidence, not every other function's.
              ReturnedCode->CompleteByFunction[FuncIndex] = false;
              ReturnedCode->ExitsCompleteByFunction[FuncIndex] = false;
              ReturnedCode->TargetsByFunction[FuncIndex].clear();
            } else if (RecordedUses && ReturnedCode) {
              std::set<va_t> &Targets =
                  ReturnedCode->TargetsByFunction[FuncIndex];
              LowCxxContinuationExitEvidence Occurrence;
              Occurrence.ReturnAddr = Op.Addr;
              Occurrence.ReturnSeq = Op.Seq;
              Occurrence.Complete =
                  !Returned.Imprecise && !Returned.ExactValuesWidened;
              if (Occurrence.Complete && AdditionalExactRoots) {
                for (const ModuleAddressAnchor &Exact : Returned.ExactValues) {
                  if (AdditionalExactRoots->count(Exact.Address) == 0) {
                    Occurrence.Complete = false;
                    break;
                  }
                  Occurrence.Targets.push_back(Exact.Address);
                }
              }
              if (!Occurrence.Complete) {
                ReturnedCode->CompleteByFunction[FuncIndex] = false;
                Targets.clear();
                Occurrence.Targets.clear();
              } else if (ReturnedCode->CompleteByFunction[FuncIndex]) {
                Targets.insert(Occurrence.Targets.begin(),
                               Occurrence.Targets.end());
              }
              std::sort(Occurrence.Targets.begin(), Occurrence.Targets.end());
              Occurrence.Targets.erase(std::unique(Occurrence.Targets.begin(),
                                                   Occurrence.Targets.end()),
                                       Occurrence.Targets.end());
              if (!ReturnedOccurrences
                       .emplace(std::make_pair(Occurrence.ReturnAddr,
                                               Occurrence.ReturnSeq),
                                std::move(Occurrence))
                       .second)
                return false;
            }
            if (!addUse(Op, ModuleAddressUse::Kind::PointerEscape, Returned))
              return false;
            for (const ModuleAddressFacts &Address : EscapedFrameAddresses)
              if (!markFrameMemoryEscaped(Address, TRI.PointerSize))
                return false;
            for (const ModuleAddressFacts &Address : EscapedFrameAddresses)
              eraseFrameMemory(Address, TRI.PointerSize);
          }
          if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
              Op.Opcode == NdOp::INTRINSIC) {
            if (RecordedUses && LocalUnwind && Op.Opcode == NdOp::CALL &&
                Op.NumInputs != 0 && Op.Inputs[0].isConst() &&
                Img.Arch == Arch::X64 && Img.Format == BinaryFormat::COFF) {
              const va_t CalleeVA = normalizeCodeAddress(
                  static_cast<va_t>(Op.Inputs[0].Offset), Img.Arch, Img.Mode);
              if (entersLocalUnwind(Img, CalleeVA)) {
                LocalUnwind->SawCallByFunction[FuncIndex] = true;
                if (TRI.Win64ParamRegs.size() < 2 || TRI.PointerSize == 0) {
                  LocalUnwind->CompleteByFunction[FuncIndex] = false;
                } else {
                  const ModuleAddressFacts Continuation = factsFor(
                      NdVar::reg(TRI.Win64ParamRegs[1], TRI.PointerSize));
                  if (Continuation.Imprecise ||
                      Continuation.ExactValuesWidened ||
                      Continuation.ExactValues.size() != 1 ||
                      !AdditionalExactRoots) {
                    LocalUnwind->CompleteByFunction[FuncIndex] = false;
                  } else {
                    const va_t Target =
                        Continuation.ExactValues.begin()->Address;
                    if (AdditionalExactRoots->count(Target) == 0)
                      LocalUnwind->CompleteByFunction[FuncIndex] = false;
                    else {
                      LocalUnwind->TargetsByFunction[FuncIndex].insert(Target);
                      if (isLowSEHLocalUnwindCallee(Img, CalleeVA)) {
                        // The complete decoded LowIR proof owns equality of
                        // the physical SP and the frame argument. The address
                        // inventory owns only continuation identity and uses;
                        // its independently rooted frame lattice cannot veto
                        // or replace a checked runtime-activation coordinate.
                        if (!SEHFrameProof)
                          SEHFrameProof =
                              proveLowSEHFrames(Func, TRI, Accounts.SEHFrame,
                                                &SEHCallees, &SEHRuntimeMemory);
                        const auto Proof =
                            SEHFrameProof->Calls.find({Op.Addr, Op.Seq});
                        if (Proof != SEHFrameProof->Calls.end())
                          LocalUnwind->SameFrameCallsByFunction[FuncIndex]
                              .push_back({Target, Op.Addr, Op.Seq, CalleeVA,
                                          Proof->second,
                                          SEHFrameProof->DependencyDigest,
                                          SEHFrameProof->CalleeDependencies,
                                          SEHFrameProof->UsesRuntimeMemory});
                      }
                    }
                  }
                }
              }
            }
            // LowIR calls do not enumerate ABI argument registers as explicit
            // operands.  Any authenticated address still live in the register
            // state can therefore be handed to an opaque callee; for writable
            // table storage that is mutation evidence, not merely a mirror
            // consumer.  Combining the facts into one use keeps this scan
            // bounded independently of register count.
            ModuleAddressFacts ImplicitArguments;
            std::vector<ModuleAddressFacts> EscapedFrameAddresses;
            enum class Operand { Other, FirstInput, X4 };
            auto mergeCallArgument = [&](const ModuleAddressFacts &Facts,
                                         Operand Where = Operand::Other) {
              // A bounded argument is a separate use. Neither an unrelated
              // pointer nor a frame cell inherits its disjointness proof.
              if (RecordedUses && ModuleEntries && Where != Operand::Other &&
                  Img.AArch64LinuxKernel && Facts.Imprecise &&
                  !Facts.ExactValuesWidened && Facts.FrameOffsets.empty() &&
                  Facts.ExactValues.size() == 1 &&
                  Facts.ExactValues.begin()->Address ==
                      Img.AArch64LinuxKernel->HypAlias.PerCPUBase.first) {
                if (!HypUses) {
                  bool Exhausted = false;
                  HypUses = pipeline_detail::aarch64HypPublications(
                      Img, Func, PositionForId, *ModuleEntries,
                      Accounts.Transfer, Exhausted);
                  if (Exhausted)
                    return false;
                }
                if (Where == Operand::FirstInput
                        ? &Op == HypUses->Update
                        : &Op == HypUses->Hint || &Op == HypUses->Call)
                  return addUse(Op, ModuleAddressUse::Kind::PointerEscape,
                                Facts, HypUses->Bytes);
              }
              // Arguments are separate uses, not arms of one value.
              // As in addUse, a rootless scalar or frame cell contributes
              // no module address. Its imprecision must not widen another
              // argument's precise pointer to a whole container.
              if (!Facts.empty()) {
                ModuleAddressFacts NonFrameFacts = Facts;
                NonFrameFacts.FrameOffsets.clear();
                NonFrameFacts.FrameCellEscaped = false;
                NonFrameFacts.FrameCellPresent = false;
                NonFrameFacts.FrameCellOutgoingSeed = false;
                if (!mergeFacts(ImplicitArguments, NonFrameFacts))
                  return false;
              }
              if (!Facts.FrameOffsets.empty()) {
                ModuleAddressFacts Contents =
                    loadFrameMemory(Facts, TRI.PointerSize);
                if (!Contents.empty() &&
                    !mergeFacts(ImplicitArguments, Contents))
                  return false;
                EscapedFrameAddresses.push_back(Facts);
              }
              return true;
            };
            // Unlike CALL, an intrinsic carries its data operands explicitly.
            // A memory/opaque intrinsic may observe an address in a temporary
            // even when no ABI argument register contains that address.
            if (Op.Opcode == NdOp::INTRINSIC)
              for (uint8_t I = 1; I < Op.NumInputs; ++I) {
                const auto Input = factsFor(Op.Inputs[I]);
                if (RecordedUses && ModuleEntries && I == 2 && Input.Imprecise)
                  if (const auto Bytes =
                          vectorPublicationBytes(Block, OpIndex, Input)) {
                    if (!addUse(Op, ModuleAddressUse::Kind::PointerEscape,
                                Input, Bytes))
                      return false;
                    continue;
                  }
                if (!mergeCallArgument(Input, I == 1 ? Operand::FirstInput
                                                     : Operand::Other))
                  return false;
              }
            for (const auto &[Key, Facts] : entriesIn(State, VnodeSpace::REG)) {
              if (TRI.regToArgIdx(std::get<1>(Key),
                                  Img.abiFormat() == BinaryFormat::COFF) < 0)
                continue;
              // Keep an unchanged branch register separate from unrelated
              // imprecise arguments. Its possible tracked values are exactly
              // the incoming PCs. Check each, including one-past addresses.
              if (Facts.UnchangedLanding && !Facts.ExactValuesWidened &&
                  !Facts.ExactValues.empty() && Facts.FrameOffsets.empty()) {
                if (RecordedUses) {
                  ModuleAddressFacts Label;
                  Label.ExactValues = Facts.ExactValues;
                  if (!addUse(Op, ModuleAddressUse::Kind::PointerEscape, Label))
                    return false;
                }
                continue;
              }
              if (!mergeCallArgument(Facts, std::get<1>(Key) == a64reg::X4 &&
                                                    std::get<2>(Key) == 8
                                                ? Operand::X4
                                                : Operand::Other))
                return false;
            }

            // Stack-passed arguments form a bounded contiguous call-site
            // window.  SysV/AAPCS/i386 start at the current SP; Win64 starts
            // after the 32-byte shadow space.  Scalar cells are retained as
            // markers so a pointer in the second or later stack argument is
            // not hidden by an untracked first scalar argument.
            const ModuleAddressFacts CurrentSP = factsFor(NdVar::reg(
                TRI.StackPointer, static_cast<uint16_t>(TRI.PointerSize)));
            bool WindowKnown = CurrentSP.isPrivateFrameOnly();
            if (WindowKnown) {
              int64_t Cursor = *CurrentSP.FrameOffsets.begin();
              if (Img.Arch == Arch::X64 &&
                  Img.abiFormat() == BinaryFormat::COFF) {
                int64_t AfterShadow = 0;
                if (llvm::AddOverflow(Cursor, int64_t{32}, AfterShadow))
                  return false;
                Cursor = AfterShadow;
              }
              for (size_t CellIndex = 0;
                   CellIndex < ::neverd::limits::pipeline::
                                   kPipelineLowIRMaxOutgoingStackCells;
                   ++CellIndex) {
                const ModuleAddressFacts *Cell = nullptr;
                uint16_t CellSize = 0;
                for (const auto &[Key, Facts] :
                     entriesIn(State, VnodeSpace::STACK)) {
                  const auto &[Space, RawOffset, StoredSize] = Key;
                  (void)Space;
                  if (StoredSize == 0 || !Facts.FrameCellPresent ||
                      static_cast<int64_t>(RawOffset) != Cursor)
                    continue;
                  // Paths that stored different widths at this coordinate
                  // join into two cells.  Which one the callee reads, and
                  // where its next argument starts, is then unknown: the
                  // window is as ambiguous as one behind a pivoted SP.
                  if (Cell != nullptr) {
                    WindowKnown = false;
                    break;
                  }
                  Cell = &Facts;
                  CellSize = StoredSize;
                }
                if (!WindowKnown || !Cell)
                  break;
                if (CellIndex == 0 && !Cell->FrameCellOutgoingSeed)
                  break;
                if (!mergeCallArgument(*Cell))
                  return false;
                uint64_t SlotAdvance = CellSize;
                if (TRI.PointerSize != 0) {
                  const uint64_t Remainder = SlotAdvance % TRI.PointerSize;
                  if (Remainder != 0) {
                    const uint64_t Padding = TRI.PointerSize - Remainder;
                    if (Padding > UINT64_MAX - SlotAdvance)
                      return false;
                    SlotAdvance += Padding;
                  }
                  SlotAdvance =
                      std::max<uint64_t>(SlotAdvance, TRI.PointerSize);
                }
                if (SlotAdvance > static_cast<uint64_t>(INT64_MAX))
                  return false;
                int64_t Next = 0;
                if (llvm::AddOverflow(Cursor, static_cast<int64_t>(SlotAdvance),
                                      Next))
                  return false;
                Cursor = Next;
              }
            }
            if (!WindowKnown) {
              // An ambiguous/pivoted call SP cannot establish a finite ABI
              // window.  Preserve soundness locally by treating every
              // address-bearing frame cell as a possible stack argument;
              // this does not poison unrelated functions or tables.
              for (const auto &[Key, Facts] :
                   entriesIn(State, VnodeSpace::STACK))
                if (std::get<2>(Key) != 0 && Facts.FrameCellPresent &&
                    !mergeCallArgument(Facts))
                  return false;
            }
            if (!addUse(Op, ModuleAddressUse::Kind::PointerEscape,
                        ImplicitArguments))
              return false;

            // Once a callee sees a private-frame address it may overwrite the
            // pointee.  Kill only the escaped cells; unrelated private spills
            // remain stable across the call.
            for (const ModuleAddressFacts &Address : EscapedFrameAddresses)
              if (!markFrameMemoryEscaped(Address, TRI.PointerSize))
                return false;
            for (const ModuleAddressFacts &Address : EscapedFrameAddresses)
              eraseFrameMemory(Address, TRI.PointerSize);

            // A call is a reaching-definition barrier for caller-saved
            // registers and instruction-local temporaries.  Retaining their
            // pre-call address facts would later authenticate a stale table
            // base/index.  Preserve only byte views fully covered by the ABI's
            // nonvolatile ranges, or what Go code keeps across the call.
            const va_t Callee = Op.Opcode == NdOp::CALL && Op.NumInputs &&
                                        Op.Inputs[0].isConst()
                                    ? Op.Inputs[0].Offset
                                    : InvalidVA;
            const CallRegisterContract Contract =
                callRegisterContractOf(Img, Func.Entry, Callee);
            const std::optional<uint64_t> Result =
                goCallResultRegister(Img, Contract, Callee);
            for (auto It = State.begin(); It != State.end();) {
              const auto &[Space, Offset, Size] = It->first;
              bool Preserved = false;
              if (Space == VnodeSpace::REG &&
                  Contract != CallRegisterContract::Platform)
                Preserved = goContractKeptBytes(TRI, Contract, Offset, Size,
                                                Result) >= Size;
              else if (Space == VnodeSpace::REG && Size <= InvalidVA - Offset)
                for (const TargetRegisterRange &Range : PreservedRanges)
                  if (Range.Bytes <= InvalidVA - Range.Offset &&
                      Offset >= Range.Offset &&
                      Offset + Size <= Range.Offset + Range.Bytes) {
                    Preserved = true;
                    break;
                  }
              if (Space == VnodeSpace::STACK)
                Preserved = true;
              if (Preserved)
                ++It;
              else
                It = State.erase(It);
            }
          }
        }

        if (Op.Output.Size != 0 && !Op.Output.isConst()) {
          ModuleAddressFacts Output;
          switch (Op.Opcode) {
          case NdOp::COPY:
            if (Op.NumInputs != 0) {
              Output = coerceFacts(factsFor(Op.Inputs[0]), Op.Output.Size);
              if (!Output.FrameOffsets.empty() &&
                  Op.Inputs[0].Size != Op.Output.Size)
                Output.MayBeNonFrame = true;
            }
            break;
          case NdOp::INT_ZEXT:
            if (Op.NumInputs != 0) {
              Output = coerceFacts(factsFor(Op.Inputs[0]), Op.Output.Size);
              const bool CanonicalGuestAddressWidening =
                  Op.Inputs[0].Size == TRI.PointerSize &&
                  Op.Output.Size == sizeof(va_t) &&
                  Op.Output.Space == VnodeSpace::TEMP;
              if (!Output.FrameOffsets.empty() &&
                  !CanonicalGuestAddressWidening)
                Output.MayBeNonFrame = true;
            }
            break;
          case NdOp::INT_SEXT:
            if (Op.NumInputs != 0) {
              Output = signExtendFacts(factsFor(Op.Inputs[0]),
                                       Op.Inputs[0].Size, Op.Output.Size);
              if (!Output.FrameOffsets.empty())
                Output.MayBeNonFrame = true;
            }
            break;
          case NdOp::SUBBYTES:
            if (Op.NumInputs != 0) {
              Output = factsFor(Op.Inputs[0]);
              if (Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
                  Op.Inputs[1].Offset == 0) {
                Output = coerceFacts(std::move(Output), Op.Output.Size);
              } else if (Output.hasState()) {
                // A non-zero or dynamic lane extraction is not an address-
                // preserving cast.  Keep the authenticated source anchor as a
                // may-alias root, but never manufacture an exact address from
                // the low bytes; module arbitration will preserve the complete
                // owning object.
                reclassifyExactRoots(Output);
                Output.ExactValues.clear();
                Output.MayBeNonFrame = true;
                Output.Imprecise = true;
              }
            }
            break;
          case NdOp::SELECT: {
            bool MissingArm = false;
            for (uint8_t I = 1; I < Op.NumInputs; ++I) {
              ModuleAddressFacts Arm = factsFor(Op.Inputs[I]);
              MissingArm |= !Arm.hasState();
              if (!mergeFacts(Output, Arm))
                return false;
            }
            Output.Imprecise |= MissingArm;
            Output.MayBeNonFrame |= MissingArm;
            break;
          }
          case NdOp::INT_ADD:
          case NdOp::INT_SUB:
            if (Op.NumInputs >= 2) {
              ModuleAddressFacts Left = factsFor(Op.Inputs[0]);
              ModuleAddressFacts Right = factsFor(Op.Inputs[1]);
              if (Left.hasState()) {
                if (Op.Inputs[1].isConst())
                  adjustFrameOffsets(Left, Op.Inputs[1].Offset, Op.Output.Size,
                                     Op.Opcode == NdOp::INT_SUB);
                else if (!Left.FrameOffsets.empty()) {
                  Left.FrameOffsets.clear();
                  Left.MayBeNonFrame = true;
                  Left.Imprecise = true;
                }
                if (!mergeFacts(Output, Left))
                  return false;
                Output.ExactValues.clear();
                if (Op.Inputs[1].isConst() && !Output.ExactValuesWidened) {
                  for (ModuleAddressAnchor Anchor : Left.ExactValues) {
                    Anchor.Address = coerceUnsigned(
                        Op.Opcode == NdOp::INT_ADD
                            ? Anchor.Address + Op.Inputs[1].Offset
                            : Anchor.Address - Op.Inputs[1].Offset,
                        Op.Output.Size);
                    Output.ExactValues.insert(Anchor);
                  }
                  reclassifyExactRoots(Output);
                } else {
                  Output.Imprecise = true;
                  Output.MayBeNonFrame |= !Output.FrameOffsets.empty();
                }
              }
              if (Op.Opcode == NdOp::INT_ADD && Right.hasState()) {
                if (Op.Inputs[0].isConst())
                  adjustFrameOffsets(Right, Op.Inputs[0].Offset, Op.Output.Size,
                                     false);
                else if (!Right.FrameOffsets.empty()) {
                  Right.FrameOffsets.clear();
                  Right.MayBeNonFrame = true;
                  Right.Imprecise = true;
                }
                if (!mergeFacts(Output, Right))
                  return false;
                if (Op.Inputs[0].isConst() && !Output.ExactValuesWidened) {
                  Output.ExactValues.clear();
                  for (ModuleAddressAnchor Anchor : Right.ExactValues) {
                    Anchor.Address = coerceUnsigned(
                        Anchor.Address + Op.Inputs[0].Offset, Op.Output.Size);
                    Output.ExactValues.insert(Anchor);
                  }
                  reclassifyExactRoots(Output);
                } else {
                  Output.ExactValues.clear();
                  Output.Imprecise = true;
                  Output.MayBeNonFrame |= !Output.FrameOffsets.empty();
                }
              }
            }
            break;
          case NdOp::LOAD:
            if (Memory.Complete)
              Output =
                  loadFrameMemory(factsFor(*Memory.Address), Memory.AccessSize);
            break;
          case NdOp::STORE:
          case NdOp::ATOMIC_XCHG:
          case NdOp::ATOMIC_ADD:
          case NdOp::ATOMIC_CMPXCHG:
            if (MemoryEffectOutput)
              Output = *MemoryEffectOutput;
            break;
          case NdOp::CALL:
          case NdOp::INDIR_CALL:
          case NdOp::RETURN:
            // Reading an address from memory does not preserve the address of
            // the memory field in the result; observable effects were recorded
            // above and do not forward operand provenance into their outputs.
            break;
          case NdOp::INTRINSIC:
            if (MemoryEffectOutput) {
              Output = *MemoryEffectOutput;
              break;
            }
            if (!lowIntrinsicHasOnlyValueEffects(Op))
              break;
            [[fallthrough]];
          default:
            // A pure, unmodelled value transform is not itself an externally
            // observable pointer escape.  Carry authenticated object roots
            // forward as an imprecise result so a later STORE/CALL/RETURN still
            // vetoes suppression, but do not mark frame memory externally
            // aliased merely because flag arithmetic compares or hashes SP/FP.
            for (uint8_t I = 0; I < Op.NumInputs; ++I) {
              ModuleAddressFacts Input = factsFor(Op.Inputs[I]);
              Input.FrameOffsets.clear();
              Input.FrameCellEscaped = false;
              Input.FrameCellPresent = false;
              Input.FrameCellOutgoingSeed = false;
              if (Input.empty())
                continue;
              reclassifyExactRoots(Input);
              Input.ExactValues.clear();
              Input.MayBeNonFrame = true;
              Input.Imprecise = true;
              if (!mergeFacts(Output, Input))
                return false;
            }
            break;
          }
          if (auto Materialized =
                  ExactOutputMaterializations.find({Op.Addr, Op.Seq});
              Materialized != ExactOutputMaterializations.end()) {
            const RelocatedInstructionAddressOccurrence &Occurrence =
                Materialized->second;
            if (Op.Opcode != Occurrence.OutputOpcode ||
                Op.Output != Occurrence.OutputWitness)
              return false;
            const ModuleAddressAnchor Anchor{Occurrence.TargetVA,
                                             Occurrence.TargetOwnerVA,
                                             ModuleAddressOwnerKind::Container};
            ModuleAddressFacts Certified;
            Certified.ExactValues.insert(Anchor);
            initializeExactRoots(Certified);
            Certified.MayBeNonFrame = !Certified.empty();
            if (!Occurrence.OutputMayDepend) {
              Output = std::move(Certified);
            } else {
              Certified.ExactValues.clear();
              Certified.Imprecise = true;
              if (!mergeFacts(Output, Certified))
                return false;
            }
          }
          if (!Output.hasState() && Op.Output.Space == VnodeSpace::REG &&
              (TRI.isStackPointer(Op.Output.Offset) ||
               TRI.isFramePointer(Op.Output.Offset))) {
            // An unmodelled SP/FP definition is a persistent epoch barrier.  Do
            // not erase it: erasure would let a later lookup reseed the
            // physical register as the original frame base.
            Output.MayBeNonFrame = true;
            Output.Imprecise = true;
          }
          std::optional<LowValueKey> WideOutputKey;
          ModuleAddressFacts WideOutput;
          if (Op.Output.Space == VnodeSpace::REG) {
            if (std::optional<RegisterLane> Written =
                    registerLane(Op.Output.Offset, Op.Output.Size)) {
              const bool ZeroExtends =
                  TRI.writeZeroExtends(Op.Output.Offset, Op.Output.Size) &&
                  Written->WideSize > Op.Output.Size;
              const bool PartialWrite =
                  !ZeroExtends &&
                  (Written->Begin != 0 || Written->End != Written->WideSize);
              if (ZeroExtends) {
                // A narrow architectural write first truncates to the written
                // lane and only then zero-extends into the full register.  A
                // frame offset cannot survive that value-changing round trip:
                // ESP/WSP derived from the old SP is a new, non-frame epoch.
                if (!Output.FrameOffsets.empty()) {
                  Output.FrameOffsets.clear();
                  Output.MayBeNonFrame = true;
                  Output.Imprecise = true;
                }
                Written->Begin = 0;
                Written->End = Written->WideSize;
                WideOutputKey = LowValueKey{
                    VnodeSpace::REG, Written->WideOffset, Written->WideSize};
                WideOutput = coerceFacts(Output, Written->WideSize);
              } else if (PartialWrite) {
                // A byte/word write does not define the rest of its containing
                // architectural register.  Retain every authenticated root
                // that may survive in an uncovered lane, and include the new
                // lane as another may-source.  The combined full-width value is
                // no longer an exact pointer (nor an affine SP/FP epoch), but
                // dropping those roots would let `movb %dil,%dil` or an AH
                // write erase a live table pointer before an opaque call.
                ModuleAddressFacts Combined;
                for (const auto &[Key, ExistingFacts] :
                     entriesIn(State, VnodeSpace::REG)) {
                  const auto &[Space, Offset, Size] = Key;
                  (void)Space;
                  const std::optional<RegisterLane> Existing =
                      registerLane(Offset, Size);
                  if (!Existing ||
                      Existing->WideOffset != Written->WideOffset ||
                      Existing->WideSize != Written->WideSize ||
                      (Existing->Begin >= Written->Begin &&
                       Existing->End <= Written->End))
                    continue;
                  ModuleAddressFacts Surviving = ExistingFacts;
                  reclassifyExactRoots(Surviving);
                  Surviving.ExactValues.clear();
                  Surviving.UnchangedLanding = false;
                  if (!Surviving.FrameOffsets.empty()) {
                    Surviving.FrameOffsets.clear();
                    Surviving.MayBeNonFrame = true;
                  }
                  Surviving.FrameCellEscaped = false;
                  Surviving.FrameCellPresent = false;
                  Surviving.FrameCellOutgoingSeed = false;
                  Surviving.Imprecise = true;
                  if (!mergeFacts(Combined, Surviving))
                    return false;
                }
                ModuleAddressFacts NewLane = Output;
                reclassifyExactRoots(NewLane);
                NewLane.ExactValues.clear();
                if (!NewLane.FrameOffsets.empty()) {
                  NewLane.FrameOffsets.clear();
                  NewLane.MayBeNonFrame = true;
                }
                NewLane.FrameCellEscaped = false;
                NewLane.FrameCellPresent = false;
                NewLane.FrameCellOutgoingSeed = false;
                if (NewLane.hasState()) {
                  NewLane.Imprecise = true;
                  if (!mergeFacts(Combined, NewLane))
                    return false;
                }
                if (Combined.hasState()) {
                  Combined.Imprecise = true;
                  WideOutputKey = LowValueKey{
                      VnodeSpace::REG, Written->WideOffset, Written->WideSize};
                  WideOutput = std::move(Combined);
                }
              }
              for (auto It = State.begin(); It != State.end();) {
                if (std::get<0>(It->first) != VnodeSpace::REG) {
                  ++It;
                  continue;
                }
                const std::optional<RegisterLane> Existing = registerLane(
                    std::get<1>(It->first), std::get<2>(It->first));
                if (Existing && registerLanesOverlap(*Written, *Existing))
                  It = State.erase(It);
                else
                  ++It;
              }
            }
          } else {
            State.erase(lowValueKey(Op.Output));
          }
          if (Output.hasState())
            State[lowValueKey(Op.Output)] = std::move(Output);
          if (WideOutputKey && WideOutput.hasState())
            State[*WideOutputKey] = std::move(WideOutput);
        }
        if (!finishInstructionGuard(OpIndex + 1))
          return false;
      }
      if (GuardSkipState)
        return false;
      if (!RegisterProjectionComplete)
        return false;
      Result = std::move(State);
      return true;
    };

    std::vector<size_t> Queue;
    std::vector<bool> Queued(BlockCount, false);
    std::vector<bool> Reached(BlockCount, false);
    std::vector<bool> Processed(BlockCount, false);
    auto queueRoot = [&](va_t Root) {
      for (size_t I = 0; I < BlockCount; ++I) {
        const LowBlock &Block = Func.Blocks[I];
        if (Root < Block.StartAddr || Root >= Block.EndAddr || Queued[I])
          continue;
        if (!consumeFixpointWork())
          return false;
        Queued[I] = true;
        Reached[I] = true;
        Queue.push_back(I);
        return true;
      }
      return true;
    };
    const std::set<va_t> &AnalysisRoots =
        EdgeTraversal == ModuleAddressEdgeTraversal::OrdinaryOnly
            ? Func.OrdinaryModuleAnalysisRoots
            : Func.ModuleAnalysisRoots;
    if (!AnalysisRoots.empty()) {
      for (va_t Root : AnalysisRoots)
        if (!queueRoot(Root))
          return false;
    } else {
      // Hand-built/legacy LowIR predating explicit root metadata still has a
      // single durable function entry.  Falling back to every no-predecessor
      // block would recreate the dead-root self-bootstrap above.
      if (!queueRoot(Func.Entry))
        return false;
    }
    // A predecessor not yet visited reads as one that keeps no fact, so a
    // first visit marks every fact it joins imprecise.  The solve is then not
    // monotone: those marks can clear once every predecessor has been read,
    // and a loop can carry both states around it forever (a frame address
    // stored through a marked frame base escapes, and not once the base is
    // exact).  A retreat is a changed input that lacks a fact the previous
    // one had.  After one block has retreated
    // kPipelineLowIRAddressRetreatsBeforeJoin times, every block of the
    // function also joins its previous input.  That only adds facts, so the
    // inputs ascend through a finite lattice and the solve ends.  A function
    // that settles sooner is solved exactly as before.
    std::vector<size_t> Retreats(BlockCount, 0);
    bool JoinPreviousInputs = false;
    for (size_t Cursor = 0; Cursor < Queue.size(); ++Cursor) {
      const size_t BlockIndex = Queue[Cursor];
      Queued[BlockIndex] = false;
      if (!consumeFixpointWork())
        return false;
      ModuleAddressState Input;
      if (!mergePredecessors(Func.Blocks[BlockIndex], Input))
        return failCollect("merge-preds", FuncIndex,
                           Func.Blocks[BlockIndex].StartAddr);
      if (JoinPreviousInputs && Processed[BlockIndex]) {
        ModuleAddressState Joined;
        if (!mergeAlternativeStates(InStates[BlockIndex], Input, Joined))
          return failCollect("merge-previous-input", FuncIndex,
                             Func.Blocks[BlockIndex].StartAddr);
        Input = std::move(Joined);
      }
      // The graph and transfer rules are frozen for this solve. Identical
      // incoming facts already have a complete output; final use recording
      // remains a separate transfer below.
      if (Processed[BlockIndex] && Input == InStates[BlockIndex])
        continue;
      if (Processed[BlockIndex] && !JoinPreviousInputs &&
          !addressStateCovers(Input, InStates[BlockIndex]) &&
          ++Retreats[BlockIndex] > ::neverd::limits::pipeline::
                                       kPipelineLowIRAddressRetreatsBeforeJoin)
        JoinPreviousInputs = true;
      ModuleAddressState Output;
      bool FallthroughChanged = false;
      if (!transfer(Func.Blocks[BlockIndex], Input, nullptr, Output,
                    &FallthroughChanged))
        return failCollect("transfer-fixpoint", FuncIndex,
                           Func.Blocks[BlockIndex].StartAddr);
      const bool FirstVisit = !Processed[BlockIndex];
      Processed[BlockIndex] = true;
      // Recording needs the latest input even when this block kills every
      // changed fact. Only a changed output can affect a successor.
      InStates[BlockIndex] = std::move(Input);
      if (!FirstVisit && !FallthroughChanged && Output == OutStates[BlockIndex])
        continue;
      OutStates[BlockIndex] = std::move(Output);
      auto queueSucc = [&](int SuccId) {
        auto Pos = PositionForId.find(SuccId);
        if (Pos != PositionForId.end() && !Queued[Pos->second]) {
          if (!consumeFixpointWork())
            return false;
          Queued[Pos->second] = true;
          Reached[Pos->second] = true;
          Queue.push_back(Pos->second);
        }
        return true;
      };
      for (int Succ : Func.Blocks[BlockIndex].Succs)
        if (!queueSucc(Succ))
          return false;
      if (EdgeTraversal == ModuleAddressEdgeTraversal::OrdinaryAndExceptional)
        for (const ExceptionalEdge &Edge :
             Func.Blocks[BlockIndex].ExceptionalSuccs)
          if (!queueSucc(Edge.BlockId))
            return false;
    }
    for (size_t I = 0; I < BlockCount; ++I) {
      if (!Reached[I])
        continue;
      ModuleAddressState Ignored;
      // The recording pass reads each input state for the last time.
      if (!transfer(Func.Blocks[I], std::move(InStates[I]), &Accounts.Uses,
                    Ignored))
        return failCollect("transfer-record", FuncIndex,
                           Func.Blocks[I].StartAddr);
    }
    if (ReturnedCode) {
      auto &Published = ReturnedCode->OccurrencesByFunction[FuncIndex];
      Published.reserve(ReturnedOccurrences.size());
      for (auto &[Key, Occurrence] : ReturnedOccurrences) {
        (void)Key;
        Published.push_back(std::move(Occurrence));
      }
    }
    return true;
  };

  // A returned-code or local-unwind solve writes per-function evidence, and a
  // local-unwind frame proof that exhausts the frame account withholds that
  // proof rather than failing: those solves run one after another, each from
  // the accounts the last one left.
  if (ReturnedCode || LocalUnwind) {
    SolveAccounts Accounts;
    Accounts.Fixpoint = FixpointWorkRemaining;
    Accounts.Transfer = TransferWorkRemaining;
    Accounts.SEHFrame = SEHFrameWorkRemaining;
    Accounts.Evidence = Budget.Remaining;
    for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex) {
      if (!inScope(FuncIndex) || solveFunction(FuncIndex, Accounts))
        continue;
      if (!FunctionScope)
        return false;
      if (ReturnedCode) {
        ReturnedCode->TargetsByFunction[FuncIndex].clear();
        ReturnedCode->CompleteByFunction[FuncIndex] = false;
        ReturnedCode->OccurrencesByFunction[FuncIndex].clear();
        ReturnedCode->ExitsCompleteByFunction[FuncIndex] = false;
      }
      if (LocalUnwind) {
        LocalUnwind->TargetsByFunction[FuncIndex].clear();
        LocalUnwind->CompleteByFunction[FuncIndex] = false;
        LocalUnwind->SameFrameCallsByFunction[FuncIndex].clear();
      }
    }
    Budget.Remaining = Accounts.Evidence;
    Uses.insert(Uses.end(), std::make_move_iterator(Accounts.Uses.begin()),
                std::make_move_iterator(Accounts.Uses.end()));
    return true;
  }

  // Any other exhausted account fails the inventory, so arbitration's solves
  // run in parallel.  Each may spend what the others have not yet charged: a
  // solve that cannot fit, or a charge that overdraws an account, means the
  // module's total would.  Charging what each spent in function order then
  // fails exactly where one solve after another would, and leaves the same
  // uses in the same order.
  struct Spent {
    size_t Fixpoint = 0;
    size_t Transfer = 0;
    size_t Evidence = 0;
    std::vector<ModuleAddressUse> Uses;
  };
  std::vector<Spent> SpentBy(Funcs.size());
  std::vector<uint64_t> Weights(Funcs.size(), 0);
  for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex)
    if (inScope(FuncIndex))
      for (const LowBlock &Block : Funcs[FuncIndex].Blocks)
        Weights[FuncIndex] += Block.Ops.size() + 1;
  std::atomic<bool> Failed{false};
  std::atomic<size_t> FixpointCharged{0};
  std::atomic<size_t> TransferCharged{0};
  std::atomic<size_t> EvidenceCharged{0};
  auto left = [](size_t Allowance, const std::atomic<size_t> &Charged) {
    const size_t Used = Charged.load(std::memory_order_relaxed);
    return Used < Allowance ? Allowance - Used : 0;
  };
  auto overdraws = [](std::atomic<size_t> &Charged, size_t Amount,
                      size_t Allowance) {
    return Charged.fetch_add(Amount, std::memory_order_relaxed) + Amount >
           Allowance;
  };
  parallelForEachWeighted(Weights, [&](auto Claim, size_t Total) {
    SolveAccounts Accounts;
    for (size_t FuncIndex = Claim(); FuncIndex < Total; FuncIndex = Claim()) {
      if (!inScope(FuncIndex) || Failed.load(std::memory_order_relaxed))
        continue;
      const size_t Fixpoint = left(FixpointWorkRemaining, FixpointCharged);
      const size_t Transfer = left(TransferWorkRemaining, TransferCharged);
      const size_t Evidence = left(Budget.Remaining, EvidenceCharged);
      Accounts.Fixpoint = Fixpoint;
      Accounts.Transfer = Transfer;
      Accounts.SEHFrame = SEHFrameWorkRemaining;
      Accounts.Evidence = Evidence;
      Accounts.Uses.clear();
      if (!solveFunction(FuncIndex, Accounts)) {
        Failed.store(true, std::memory_order_relaxed);
        continue;
      }
      Spent Function{Fixpoint - Accounts.Fixpoint, Transfer - Accounts.Transfer,
                     Evidence - Accounts.Evidence, std::move(Accounts.Uses)};
      if (overdraws(FixpointCharged, Function.Fixpoint,
                    FixpointWorkRemaining) ||
          overdraws(TransferCharged, Function.Transfer,
                    TransferWorkRemaining) ||
          overdraws(EvidenceCharged, Function.Evidence, Budget.Remaining))
        Failed.store(true, std::memory_order_relaxed);
      SpentBy[FuncIndex] = std::move(Function);
    }
  });
  if (Failed.load())
    return false;
  for (Spent &Function : SpentBy) {
    if (Function.Fixpoint > FixpointWorkRemaining ||
        Function.Transfer > TransferWorkRemaining ||
        !Budget.consume(Function.Evidence))
      return false;
    FixpointWorkRemaining -= Function.Fixpoint;
    TransferWorkRemaining -= Function.Transfer;
    Uses.insert(Uses.end(), std::make_move_iterator(Function.Uses.begin()),
                std::make_move_iterator(Function.Uses.end()));
  }
  return true;
}

/// The exception records whose code range begins at \p Entry, in no
/// particular order.  The start index, sorted by start, finds them when it
/// lists every record; an image holds tens of thousands.
llvm::SmallVector<const ExceptionFunction *, 2>
exceptionRecordsStartingAt(const ExceptionInfo &Info, va_t Entry) {
  llvm::SmallVector<const ExceptionFunction *, 2> Found;
  if (Info.FunctionIndex.size() != Info.Functions.size()) {
    for (const ExceptionFunction &F : Info.Functions)
      if (F.CodeRange.Begin == Entry)
        Found.push_back(&F);
    return Found;
  }
  const auto Starts = [&](size_t Index) {
    return Info.Functions[Index].CodeRange.Begin;
  };
  for (auto It = llvm::partition_point(
           Info.FunctionIndex,
           [&](size_t Index) { return Starts(Index) < Entry; });
       It != Info.FunctionIndex.end() && Starts(*It) == Entry; ++It)
    Found.push_back(&Info.Functions[*It]);
  return Found;
}

struct EHContinuationRootDiscovery {
  std::map<va_t, std::set<va_t>> RootsByOwner;
  std::map<va_t, std::vector<LowCxxContinuationEntryEvidence>> EntriesByOwner;
  std::map<va_t, std::vector<LowSEHLocalUnwindEvidence>> LocalUnwindsByOwner;
  std::vector<std::vector<LowCxxContinuationExitEvidence>>
      CxxContinuationExitsByFunction;
  std::vector<bool> CxxContinuationExitAnalysisCompleteByFunction;
  bool AnalysisComplete = true;
};

/// Route explicit FH4 continuations and recover the continuation values
/// returned by separated FH3 catch funclets.  A plain FH3 code reference is
/// deliberately insufficient: the source must be a complete catch
/// contribution declared by the target owner's try map, and bounded LowIR
/// dataflow must prove that the referenced address reaches an ordinary return
/// value.  The result stays pipeline-local so provisional evidence can be
/// discarded and recomputed after module arbitration.
} // namespace

namespace pipeline_detail {
std::vector<std::pair<va_t, va_t>>
fh4ContinuationCandidates(const BinaryImage &Img) {
  std::vector<std::pair<va_t, va_t>> Candidates;
  if (Img.Format != BinaryFormat::COFF)
    return Candidates;
  const auto IsFH4 = [](const ExceptionFunction &F) {
    return F.Kind == RuntimeFunctionKind::Primary &&
           F.ParseStatus == ExceptionParseStatus::Complete && F.Cxx &&
           F.Cxx->NativeEncoding == CxxExceptionInfo::Encoding::FH4;
  };
  // The functions of each FH4 function information record, in order: a
  // continuation names one of them.
  std::map<va_t, std::vector<const ExceptionFunction *>> ByFuncInfo;
  for (const ExceptionFunction &F : Img.ExceptionMetadata.Functions)
    if (IsFH4(F))
      ByFuncInfo[F.Cxx->NativeFuncInfoVA].push_back(&F);
  for (const ExceptionFunction &Declaring : Img.ExceptionMetadata.Functions) {
    if (!IsFH4(Declaring) || Declaring.Cxx->NativeFuncInfoVA == 0)
      continue;
    const std::vector<const ExceptionFunction *> &Sharing =
        ByFuncInfo.at(Declaring.Cxx->NativeFuncInfoVA);
    for (const CxxTryBlock &Try : Declaring.Cxx->TryBlocks)
      for (const CxxCatchHandler &Handler : Try.Handlers)
        for (va_t Target : Handler.ContinuationVAs) {
          Target = normalizeCodeAddress(Target, Img.Arch, Img.Mode);
          if (Declaring.CodeRange.contains(Target))
            continue;
          // The one function of the record that holds the target past its
          // start.
          const ExceptionFunction *Owner = nullptr;
          for (const ExceptionFunction *Candidate : Sharing) {
            if (Target <= Candidate->CodeRange.Begin ||
                Target >= Candidate->CodeRange.End)
              continue;
            if (Owner) {
              Owner = nullptr;
              break;
            }
            Owner = Candidate;
          }
          if (Owner && Img.hasExecutableCodeOwnerAt(Target))
            Candidates.emplace_back(Owner->CodeRange.Begin, Target);
        }
  }
  return Candidates;
}
} // namespace pipeline_detail

namespace {
/// RET transfers control through LR but FH3 returns the continuation in
/// X0. Each path into a shared epilogue must materialize a full ADRP/ADD
/// pair. An unknown arm invalidates the complete occurrence, even when
/// another arm names a perfectly valid destination.
std::vector<va_t> arm64CatchTargets(const LowFunc &Func, const LowBlock &Exit,
                                    const TargetRegInfo &TRI,
                                    ModuleEvidenceBudget &Budget) {
  const NdVar X0 = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
  std::vector<std::pair<const LowBlock *, const LowOp *>> Pending{
      {&Exit, nullptr}};
  std::set<int> Visited;
  std::set<va_t> Targets;
  while (!Pending.empty()) {
    auto [Block, Add] = Pending.back();
    Pending.pop_back();
    if (!Visited.insert(Block->Id).second || !Block->ExceptionalPreds.empty())
      return {};
    bool Found = false;
    for (auto I = Block->Ops.rbegin(); I != Block->Ops.rend(); ++I) {
      if (!Budget.consume())
        return {};
      if (I->Opcode == NdOp::CALL || I->Opcode == NdOp::INDIR_CALL ||
          I->Opcode == NdOp::INTRINSIC)
        return {};
      if (!I->Output.isReg() || I->Output.Offset != X0.Offset)
        continue;
      if (I->Output != X0)
        return {};
      if (!Add) {
        if (I->Opcode != NdOp::INT_ADD || I->NumInputs != 2 ||
            I->Inputs[0] != X0 || !I->Inputs[1].isConst() ||
            I->Inputs[1].Offset >= kPageSize4K)
          return {};
        Add = &*I;
        continue;
      }
      if (I->Opcode != NdOp::COPY || I->NumInputs != 1 ||
          !I->Inputs[0].isConst() || I->Inputs[0].Size != TRI.PointerSize ||
          I->Inputs[0].Provenance !=
              ConstantAddressProvenance::AddressFragment ||
          !Func.ExceptionMetadata ||
          !Func.ExceptionMetadata->CodeRange.contains(I->Addr) ||
          !Func.ExceptionMetadata->CodeRange.contains(Add->Addr) ||
          I->Inputs[0].Offset % kPageSize4K || Add->Addr <= I->Addr ||
          Add->Addr - I->Addr != sizeof(uint32_t))
        return {};
      const auto Target = I->Inputs[0].Offset + Add->Inputs[1].Offset;
      if (Target % sizeof(uint32_t))
        return {};
      Targets.insert(Target);
      Found = true;
      break;
    }
    if (Found)
      continue;
    // Branches back to an entry do not define X0 for its first execution.
    if (Block->StartAddr == Func.Entry ||
        Func.ModuleAnalysisRoots.count(Block->StartAddr) ||
        Block->Preds.empty() || (Add && Block->Preds.size() != 1))
      return {};
    for (int Id : Block->Preds) {
      if (!Budget.consume() || Id < 0 || size_t(Id) >= Func.Blocks.size())
        return {};
      const auto &Pred = Func.Blocks[Id];
      if (!Pred.hasSucc(Block->Id))
        return {};
      Pending.emplace_back(&Pred, Add);
    }
  }
  return {Targets.begin(), Targets.end()};
}

/// Whether \p Func names an address in one of \p Containers, or one of an
/// unknown container.  collectLowAddressUses starts its facts at exactly
/// these constants and materialized outputs, so it records no use of such an
/// address for any other function.
bool namesAddressIn(const LowFunc &Func, const std::set<va_t> &Containers) {
  for (const RelocatedInstructionAddressOccurrence &Occurrence :
       Func.RelocatedInstructionAddressOccurrences)
    if (Occurrence.DefinesOutput &&
        (Occurrence.OutputMayDepend ||
         Containers.count(Occurrence.TargetOwnerVA)))
      return true;
  for (const LowBlock &Block : Func.Blocks)
    for (const LowOp &Op : Block.Ops)
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (const NdVar &Value = Op.Inputs[I];
            Value.isConst() && isExactAddressProvenance(Value.Provenance) &&
            (Value.AddressOwnerVA == InvalidVA ||
             Containers.count(Value.AddressOwnerVA)))
          return true;
  return false;
}

/// A local-unwind target every known call of which resumes the frame it is
/// made in, and those calls.
struct SameFrameUnwindTarget {
  size_t FuncIndex = 0;
  va_t Target = InvalidVA;
  /// The section or segment the target lies in, as address facts name it.
  va_t Container = InvalidVA;
  std::vector<LowSEHLocalUnwindEvidence> Calls;
  /// Whether nothing but those calls uses the address.
  bool Exclusive = true;
};

/// Clear SameFrameUnwindTarget::Exclusive for each target that one of
/// \p Uses, other than its own calls, names or may name.
void findForeignUses(std::vector<SameFrameUnwindTarget> &Targets,
                     const std::vector<ModuleAddressUse> &Uses) {
  std::map<va_t, std::vector<SameFrameUnwindTarget *>> ByAddress, ByContainer;
  for (SameFrameUnwindTarget &Target : Targets) {
    ByAddress[Target.Target].push_back(&Target);
    ByContainer[Target.Container].push_back(&Target);
  }
  for (const ModuleAddressUse &Use : Uses) {
    // The generic call-use summary includes unspecified registers and frame
    // contents.  This exact runtime ABI consumes only the two arguments the
    // call's evidence certifies, the exact target among them.
    auto Loses = [&](SameFrameUnwindTarget *Target) {
      if (Use.FuncIndex == Target->FuncIndex &&
          Use.UseKind == ModuleAddressUse::Kind::PointerEscape &&
          llvm::any_of(Target->Calls, [&](const auto &Call) {
            return Use.Addr == Call.CallAddr && Use.Seq == Call.CallSeq;
          }))
        return false;
      Target->Exclusive = false;
      return true;
    };
    // A target leaves a list as it loses, and a use is the own call of one
    // target at most, so each list is walked in full once.
    auto LoseIn = [&](auto &Lists, va_t Key) {
      if (auto Found = Lists.find(Key); Found != Lists.end())
        llvm::erase_if(Found->second, Loses);
    };
    for (const ModuleAddressAnchor &Exact : Use.ExactAddresses)
      LoseIn(ByAddress, Exact.Address);
    for (const ModuleAddressRootScope &Root : Use.RootScopes) {
      if (Root.OwnerKind != ModuleAddressOwnerKind::Unknown)
        LoseIn(ByContainer, Root.OwnerVA);
      else
        for (auto &[Container, Held] : ByContainer)
          llvm::erase_if(Held, Loses);
    }
  }
}

EHContinuationRootDiscovery collectWindowsEHContinuationRoots(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    const std::set<va_t> &FunctionEntries, std::optional<size_t> TestBudget,
    bool CompleteModule = true,
    const std::vector<std::pair<va_t, va_t>> *FH4Candidates = nullptr,
    const LowSEHWritableImageRanges *SEHWritable = nullptr,
    bool SourceProjection = true) {
  EHContinuationRootDiscovery Result;
  Result.CxxContinuationExitsByFunction.assign(Funcs.size(), {});
  Result.CxxContinuationExitAnalysisCompleteByFunction.assign(Funcs.size(),
                                                              false);
  if (Img.Format != BinaryFormat::COFF)
    return Result;

  auto isFunctionEntry = [&](va_t Addr) {
    return Img.isFunctionEntryCandidateAt(Addr) &&
           (FunctionEntries.count(Addr) != 0 ||
            Img.hasKnownFunctionEntryAt(Addr));
  };

  // A catch continuation an FH4 handler names in another function of its
  // record is a root of that function where it starts no function.
  std::vector<std::pair<va_t, va_t>> OwnFH4Candidates;
  if (!FH4Candidates)
    OwnFH4Candidates = pipeline_detail::fh4ContinuationCandidates(Img);
  for (const auto &[Owner, Target] :
       FH4Candidates ? *FH4Candidates : OwnFH4Candidates)
    if (isFunctionEntry(Owner) && !isFunctionEntry(Target))
      Result.RootsByOwner[Owner].insert(Target);

  // Where a local unwind's target is named only as the routine's argument.
  for (const LowFunc &Func : Funcs)
    for (va_t Target : collectLowSEHLocalUnwindTargets(
             Func, Img, getTargetRegInfo(Img.Arch))) {
      const ExceptionFunction *Owner = nullptr;
      bool Ambiguous = false;
      for (const ExceptionFunction &Candidate :
           Img.ExceptionMetadata.Functions) {
        if (Candidate.Kind != RuntimeFunctionKind::Primary ||
            Candidate.ParseStatus != ExceptionParseStatus::Complete ||
            !Candidate.SEH || Target <= Candidate.CodeRange.Begin ||
            Target >= Candidate.CodeRange.End)
          continue;
        Ambiguous = Owner != nullptr;
        Owner = &Candidate;
      }
      if (Owner && !Ambiguous && isFunctionEntry(Owner->CodeRange.Begin) &&
          !isFunctionEntry(Target))
        Result.RootsByOwner[Owner->CodeRange.Begin].insert(Target);
    }

  // In the table ABIs a catch funclet returns the address its parent
  // continues at: always in FH3, and in FH4 where the handler that names it
  // records no continuation of its own.  Other Windows targets either use
  // registration records or carry explicit continuation metadata handled
  // above.
  const bool ARM64 = Img.Arch == Arch::AArch64 && SourceProjection;
  const bool Thumb =
      Img.Arch == Arch::ARM && SourceProjection && !Img.IsRelocatable;
  const bool ArmSource = ARM64 || Thumb;
  if (Img.Arch != Arch::X64 && !ArmSource)
    return Result;

  // An FH4 handler that records its continuations names where the runtime
  // resumes its parent: in the parent's frame, as at an address an FH3
  // funclet returns.  The CFG builder already made each one in the parent's
  // range an ordinary root, entered with the entry SP; this entry gives it
  // the frame it runs in.  A continuation the code also takes the address of
  // is entered from there too, so it keeps the ordinary root alone.
  std::optional<detail::AbsoluteRelocationRootIndex> MapTargetRelocations;
  for (const LowFunc &Func : Funcs) {
    if (!Func.ExceptionMetadata)
      continue;
    const ExceptionFunction &EH = *Func.ExceptionMetadata;
    if (EH.Kind != RuntimeFunctionKind::Primary ||
        EH.ParseStatus != ExceptionParseStatus::Complete || !EH.Cxx ||
        EH.Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH4 ||
        EH.CodeRange.Begin != Func.Entry)
      continue;
    for (const CxxTryBlock &Try : EH.Cxx->TryBlocks)
      for (const CxxCatchHandler &Handler : Try.Handlers)
        for (va_t Target : Handler.ContinuationVAs) {
          Target = normalizeCodeAddress(Target, Img.Arch, Img.Mode);
          if (Target <= EH.CodeRange.Begin || Target >= EH.CodeRange.End ||
              !Func.OrdinaryModuleAnalysisRoots.count(Target) ||
              llvm::is_contained(Func.CodeRefTargets, Target))
            continue;
          if (!MapTargetRelocations)
            MapTargetRelocations.emplace(Img);
          std::map<va_t, std::set<va_t>> Sources;
          if (!MapTargetRelocations->collectOrdinarySources(
                  Img, Target - 1, Target + 1, Sources) ||
              !Sources.empty())
            continue;
          Result.EntriesByOwner[Func.Entry].push_back(
              {Target,
               normalizeCodeAddress(Handler.HandlerVA, Img.Arch, Img.Mode),
               InvalidVA, -1});
        }
  }

  const auto ReturnsContinuation = [](const CxxExceptionInfo &Cxx) {
    return Cxx.NativeEncoding == CxxExceptionInfo::Encoding::FH3 ||
           Cxx.NativeEncoding == CxxExceptionInfo::Encoding::FH4;
  };
  auto exactCatchRecord = [&](va_t Entry) -> const ExceptionFunction * {
    const ExceptionFunction *Match = nullptr;
    for (const ExceptionFunction *F :
         exceptionRecordsStartingAt(Img.ExceptionMetadata, Entry)) {
      if (F->Kind != RuntimeFunctionKind::Primary ||
          F->ParseStatus != ExceptionParseStatus::Complete || !F->Cxx ||
          !ReturnsContinuation(*F->Cxx))
        continue;
      if (Match)
        return nullptr;
      Match = F;
    }
    return Match;
  };
  // An FH4 catch funclet that handles no exception itself has no handler
  // data of its own, so no FuncInfo of its own says that it is one: the try
  // that names it as a handler with no continuation of its own does, in its
  // parent's FuncInfo or in that of the funclet it is nested in. MSVC /Od
  // gives most catch blocks no data, and each returns where its parent
  // continues.
  std::map<va_t, const ExceptionFunction *> FH4NamedCatches;
  for (const ExceptionFunction &F : Img.ExceptionMetadata.Functions) {
    if (F.Kind != RuntimeFunctionKind::Primary ||
        F.ParseStatus != ExceptionParseStatus::Complete || !F.Cxx ||
        F.Cxx->NativeEncoding != CxxExceptionInfo::Encoding::FH4)
      continue;
    for (const CxxTryBlock &Try : F.Cxx->TryBlocks)
      for (const CxxCatchHandler &Handler : Try.Handlers)
        if (Handler.HandlerVA && Handler.ContinuationVAs.empty())
          FH4NamedCatches.emplace(
              normalizeCodeAddress(Handler.HandlerVA, Img.Arch, Img.Mode), &F);
  }
  auto dataLessRecordAt = [&](va_t Entry) {
    size_t Count = 0;
    for (const ExceptionFunction *F :
         exceptionRecordsStartingAt(Img.ExceptionMetadata, Entry)) {
      if (F->Kind != RuntimeFunctionKind::Primary ||
          F->ParseStatus != ExceptionParseStatus::Complete || F->Cxx || F->SEH)
        return false;
      ++Count;
    }
    return Count == 1;
  };
  std::map<va_t, seh_local_unwind::Arm64GuardedResume> GuardedResumes;
  std::vector<const ExceptionFunction *> CatchSources(Funcs.size(), nullptr);
  bool HasCatchSource = false;
  for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex) {
    if (ARM64)
      if (const auto Resume =
              seh_local_unwind::arm64GuardedResume(Img, Funcs[FuncIndex])) {
        auto [It, Unique] =
            GuardedResumes.emplace(Funcs[FuncIndex].Entry, *Resume);
        if (!Unique)
          It->second = {};
      }
    const ExceptionFunction *Source = exactCatchRecord(Funcs[FuncIndex].Entry);
    if (!Source) {
      // The record of the try that names it stands for its FuncInfo.
      const auto Named = FH4NamedCatches.find(Funcs[FuncIndex].Entry);
      if (Named != FH4NamedCatches.end() &&
          dataLessRecordAt(Funcs[FuncIndex].Entry)) {
        CatchSources[FuncIndex] = Named->second;
        HasCatchSource = true;
      }
      continue;
    }
    // An FH3 catch funclet is a function of its parent's separated FuncInfo
    // group; an FH4 one's own FuncInfo says that it is one.
    if (!Source->Cxx->IsCatchFunclet ||
        (Source->Cxx->NativeEncoding == CxxExceptionInfo::Encoding::FH3 &&
         !Source->Cxx->IsSeparated))
      continue;
    CatchSources[FuncIndex] = Source;
    HasCatchSource = true;
  }
  std::set<va_t> CandidateTargets;
  for (const LowFunc &Func : Funcs)
    for (va_t Target : Func.CodeRefTargets) {
      Target = normalizeCodeAddress(Target, Img.Arch, Img.Mode);
      // Ordinary calls already name function entries.  Returned-code
      // dataflow is only for mid-function continuations (local-unwind /
      // FH3 catch).  Walking every call target on a `--func` C++ body
      // is the LowIR cost of moderately sized helpers.
      if (isFunctionEntry(Target) || !Img.hasExecutableCodeOwnerAt(Target))
        continue;
      CandidateTargets.insert(Target);
    }
  // A source-level local-unwind helper also consumes returned-code analysis,
  // even when the module has no separated FH3 catch contribution.  Conversely,
  // an FH3 catch with no address candidates must still publish a completed,
  // exact-empty occurrence snapshot rather than looking unanalysed.
  if (!HasCatchSource && (ArmSource || CandidateTargets.empty()))
    return Result;

  ReturnedCodeEvidence Returned;
  LocalUnwindContinuationEvidence LocalUnwind;
  std::vector<ModuleAddressUse> IgnoredUses;
  const std::vector<ModuleJumpTableOwner> NoTableOwners;
  size_t ModuleOps = 0;
  for (const LowFunc &Func : Funcs)
    for (const LowBlock &Block : Func.Blocks)
      ModuleOps += Block.Ops.size();
  ModuleEvidenceBudget Budget(
      TestBudget,
      std::max(size_t{limits::kMaxJumpTableEvidenceWork},
               ModuleOps /
                   ::neverd::limits::pipeline::kPipelineLowIROpsPerAddressUse));
  // Ordinary catch returns and local-unwind call uses have different entry
  // domains. Preserve the ordinary-only returned-value proof. A separate
  // address inventory visits runtime activation roots from unknown state and
  // follows only ordinary edges; frame equality still comes from LowIR's
  // decoded-frame authority, never from this inventory or the runtime name.
  //
  // Only a catch funclet's returned value is read below, so that inventory
  // reads the funclets alone, as the local-unwind inventory reads the
  // functions that call the routine.  What one of them names is a fact of its
  // own code: one that cannot be read, or that computes its target, withholds
  // its own continuations and no other function's.
  if (ArmSource) {
    const auto &TRI = getTargetRegInfo(Img.Arch);
    Returned.TargetsByFunction.resize(Funcs.size());
    Returned.OccurrencesByFunction.resize(Funcs.size());
    Returned.CompleteByFunction.assign(Funcs.size(), false);
    Returned.ExitsCompleteByFunction.assign(Funcs.size(), false);
    for (size_t I = 0; I < Funcs.size(); ++I) {
      if (!CatchSources[I] || CatchSources[I]->Cxx->NativeEncoding !=
                                  CxxExceptionInfo::Encoding::FH3)
        continue;
      const auto &F = Funcs[I];
      bool Complete = true;
      for (const auto &B : F.Blocks)
        for (const LowOp &Op : B.Ops) {
          if (Op.Opcode != NdOp::RETURN)
            continue;
          std::vector<va_t> Targets;
          if (Thumb) {
            if (const auto Target =
                    thumbCatchTarget(Img, F, B, Budget.Remaining))
              Targets.push_back(*Target);
          } else if (Op.NumInputs == 1 && Op.Inputs[0].isReg() &&
                     TRI.isLinkRegister(Op.Inputs[0].Offset) &&
                     Op.Inputs[0].Size == TRI.PointerSize)
            Targets = arm64CatchTargets(F, B, TRI, Budget);
          if (&Op != &B.Ops.back() || Targets.empty() || !F.ExceptionMetadata ||
              !F.ExceptionMetadata->CodeRange.contains(Op.Addr)) {
            Complete = false;
            break;
          }
          Returned.TargetsByFunction[I].insert(Targets.begin(), Targets.end());
          Returned.OccurrencesByFunction[I].push_back(
              {Op.Addr, Op.Seq, std::move(Targets), true});
        }
      Returned.CompleteByFunction[I] = Complete;
      Returned.ExitsCompleteByFunction[I] = Complete;
    }
  } else if (HasCatchSource) {
    std::vector<bool> CatchFunclets(Funcs.size());
    for (size_t I = 0; I < Funcs.size(); ++I)
      CatchFunclets[I] = CatchSources[I] != nullptr;
    std::vector<ModuleAddressUse> ReturnedUses;
    if (!collectLowAddressUses(Img, Funcs, NoTableOwners, ReturnedUses, Budget,
                               TestBudget, &CandidateTargets, &Returned,
                               ModuleAddressEdgeTraversal::OrdinaryOnly,
                               nullptr, nullptr, SEHWritable, &CatchFunclets)) {
      Result.AnalysisComplete = false;
      return Result;
    }
  }
  std::vector<bool> Unwinders(Funcs.size(), false);
  bool HasUnwinder = false;
  if (!ArmSource) {
    std::map<va_t, bool> Routines;
    for (size_t I = 0; I < Funcs.size(); ++I)
      for (const LowBlock &Block : Funcs[I].Blocks)
        for (const LowOp &Op : Block.Ops) {
          if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
              !Op.Inputs[0].isConst())
            continue;
          const va_t Callee = normalizeCodeAddress(
              static_cast<va_t>(Op.Inputs[0].Offset), Img.Arch, Img.Mode);
          const auto [Known, New] = Routines.try_emplace(Callee, false);
          if (New)
            Known->second = entersLocalUnwind(Img, Callee);
          if (Known->second)
            Unwinders[I] = HasUnwinder = true;
        }
  }
  if (!HasUnwinder ||
      !collectLowAddressUses(
          Img, Funcs, NoTableOwners, IgnoredUses, Budget, TestBudget,
          &CandidateTargets, nullptr,
          ModuleAddressEdgeTraversal::IndependentlyRootedOrdinaryOnly,
          &LocalUnwind, nullptr, SEHWritable, &Unwinders))
    LocalUnwind.reset(Funcs.size());

  // A same-function unwind target is not an independent machine entry merely
  // because LEA takes its address. Certify every observable use before giving
  // it that narrower role. Relocation-backed pointers, foreign uses, widened
  // values, and calls with a different/unknown frame retain the ordinary role.
  std::set<va_t> InspectedEntries;
  for (const LowFunc &F : Funcs) {
    CompleteModule &= !F.Blocks.empty() && F.hasCompleteLiftCoverage();
    InspectedEntries.insert(F.Entry);
  }
  // Only a module, which a selection never is, can be complete: once it is
  // not, the image's other entries say nothing more.
  for (auto Entry = FunctionEntries.begin();
       CompleteModule && Entry != FunctionEntries.end(); ++Entry)
    if (!InspectedEntries.count(*Entry) && !Img.findImportStubAt(*Entry))
      CompleteModule = false;
  std::vector<SameFrameUnwindTarget> SameFrame;
  std::optional<detail::AbsoluteRelocationRootIndex> RelocationRoots;
  for (size_t I = 0; CompleteModule && I < Funcs.size(); ++I) {
    const LowFunc &F = Funcs[I];
    if (!F.ExceptionMetadata || !F.ExceptionMetadata->SEH ||
        !LocalUnwind.CompleteByFunction[I] ||
        LocalUnwind.SameFrameCallsByFunction[I].empty())
      continue;
    const auto &EH = *F.ExceptionMetadata;
    std::map<va_t, std::vector<LowSEHLocalUnwindEvidence>> Candidates;
    for (const auto &Call : LocalUnwind.SameFrameCallsByFunction[I])
      if (Call.Target != F.Entry && EH.ownsCode(Call.Target) &&
          !isFunctionEntry(Call.Target))
        Candidates[Call.Target].push_back(Call);
    for (auto &[Target, Calls] : Candidates) {
      if (!RelocationRoots)
        RelocationRoots.emplace(Img);
      std::map<va_t, std::set<va_t>> Sources;
      if (!RelocationRoots->collectSources(Img, Target - 1, Target + 1,
                                           Sources) ||
          !Sources.empty())
        continue;
      const Section *Section = Img.getSectionFor(Target);
      const Segment *Segment = Img.getSegmentFor(Target);
      SameFrame.push_back({I, Target,
                           Section   ? Section->VA
                           : Segment ? Segment->VA
                                     : InvalidVA,
                           std::move(Calls)});
    }
  }
  if (!SameFrame.empty()) {
    std::set<va_t> Targets, Containers;
    for (const SameFrameUnwindTarget &Target : SameFrame) {
      Targets.insert(Target.Target);
      Containers.insert(Target.Container);
    }
    std::vector<bool> Namers(Funcs.size(), false);
    for (size_t I = 0; I < Funcs.size(); ++I)
      Namers[I] = namesAddressIn(Funcs[I], Containers);
    // An inventory that is not complete shows no address to be exclusive.
    std::vector<ModuleAddressUse> Uses;
    if (collectLowAddressUses(
            Img, Funcs, NoTableOwners, Uses, Budget, TestBudget, &Targets,
            nullptr,
            ModuleAddressEdgeTraversal::IndependentlyRootedOrdinaryOnly,
            nullptr, nullptr, nullptr, &Namers)) {
      findForeignUses(SameFrame, Uses);
      for (const SameFrameUnwindTarget &Target : SameFrame)
        if (Target.Exclusive) {
          auto &Calls =
              Result.LocalUnwindsByOwner[Funcs[Target.FuncIndex].Entry];
          Calls.insert(Calls.end(), Target.Calls.begin(), Target.Calls.end());
        }
    }
  }

  for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex) {
    if (FuncIndex >= LocalUnwind.SawCallByFunction.size() ||
        !LocalUnwind.SawCallByFunction[FuncIndex])
      continue;
    const LowFunc &Source = Funcs[FuncIndex];
    const ExceptionFunction *SourceRuntimeFunction = nullptr;
    bool SourceRuntimeFunctionAmbiguous = false;
    for (const ExceptionFunction *Candidate :
         exceptionRecordsStartingAt(Img.ExceptionMetadata, Source.Entry)) {
      if (Candidate->ParseStatus != ExceptionParseStatus::Complete)
        continue;
      if (SourceRuntimeFunction) {
        SourceRuntimeFunction = nullptr;
        SourceRuntimeFunctionAmbiguous = true;
        break;
      }
      SourceRuntimeFunction = Candidate;
    }
    if (SourceRuntimeFunctionAmbiguous || !SourceRuntimeFunction)
      continue;

    std::set<va_t> PublishedBySource;
    for (va_t Target : Source.CodeRefTargets)
      PublishedBySource.insert(
          normalizeCodeAddress(Target, Img.Arch, Img.Mode));
    for (va_t Target : LocalUnwind.TargetsByFunction[FuncIndex]) {
      Target = normalizeCodeAddress(Target, Img.Arch, Img.Mode);
      if (PublishedBySource.count(Target) == 0 || isFunctionEntry(Target) ||
          !Img.hasExecutableCodeOwnerAt(Target))
        continue;

      const ExceptionFunction *Owner = nullptr;
      bool OwnerAmbiguous = false;
      for (const ExceptionFunction &Candidate :
           Img.ExceptionMetadata.Functions) {
        if (Candidate.Kind != RuntimeFunctionKind::Primary ||
            Candidate.ParseStatus != ExceptionParseStatus::Complete ||
            !Candidate.SEH || Target <= Candidate.CodeRange.Begin ||
            Target >= Candidate.CodeRange.End)
          continue;
        if (Owner) {
          Owner = nullptr;
          OwnerAmbiguous = true;
          break;
        }
        Owner = &Candidate;
      }
      if (!OwnerAmbiguous && Owner && isFunctionEntry(Owner->CodeRange.Begin) &&
          Owner->CodeRange.Begin != Source.Entry)
        Result.RootsByOwner[Owner->CodeRange.Begin].insert(Target);
    }
  }

  auto uniqueCatchOwner =
      [&](va_t Target,
          CxxExceptionInfo::Encoding Encoding) -> const ExceptionFunction * {
    const ExceptionFunction *Match = nullptr;
    for (const ExceptionFunction &F : Img.ExceptionMetadata.Functions) {
      if (F.Kind != RuntimeFunctionKind::Primary ||
          F.ParseStatus != ExceptionParseStatus::Complete || !F.Cxx ||
          F.Cxx->NativeEncoding != Encoding || Target <= F.CodeRange.Begin ||
          Target >= F.CodeRange.End)
        continue;
      if (Match)
        return nullptr;
      Match = &F;
    }
    return Match;
  };

  for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex) {
    const ExceptionFunction *Source = CatchSources[FuncIndex];
    if (!Source)
      continue;
    Result.CxxContinuationExitAnalysisCompleteByFunction[FuncIndex] =
        Returned.ExitsCompleteByFunction[FuncIndex];
    Result.CxxContinuationExitsByFunction[FuncIndex] =
        Returned.OccurrencesByFunction[FuncIndex];
    if (FuncIndex >= Returned.CompleteByFunction.size() ||
        !Returned.CompleteByFunction[FuncIndex])
      continue;
    const LowFunc &SourceLow = Funcs[FuncIndex];

    std::set<va_t> PublishedBySource;
    for (va_t Target : SourceLow.CodeRefTargets)
      PublishedBySource.insert(
          normalizeCodeAddress(Target, Img.Arch, Img.Mode));
    size_t Owned = 0;
    for (va_t Target : Returned.TargetsByFunction[FuncIndex]) {
      Target = normalizeCodeAddress(Target, Img.Arch, Img.Mode);
      // X64 LEA publishes a code reference. The ARM targets can build
      // the address in pieces, proved together at the return above.
      if ((!ArmSource && PublishedBySource.count(Target) == 0) ||
          isFunctionEntry(Target) || !Img.hasExecutableCodeOwnerAt(Target))
        continue;
      const ExceptionFunction *Owner =
          uniqueCatchOwner(Target, Source->Cxx->NativeEncoding);
      if (!Owner || !isFunctionEntry(Owner->CodeRange.Begin))
        continue;
      if (Thumb &&
          !coff_loader::thumbFH3Continuation(Img, *Owner, *Source, Target))
        continue;
      // Adding a disconnected continuation without projecting its parent
      // frame would turn the saved X29 into a spurious input of the caller.
      if (ARM64) {
        const auto Entry = Owner->CodeRange.Begin;
        const auto Part = coff_loader::msvcCxxPart(*Owner->Cxx, Entry);
        if (Part.Role != coff_loader::MsvcCxxRole::Parent) {
          const auto Plan = coff_loader::arm64NestedCatch(Img, *Owner);
          const bool Planned = Plan && Entry == Plan->Catch &&
                               SourceLow.Entry == Plan->Inner &&
                               Target == Plan->InnerResume;
          if (!Planned && !coff_loader::arm64LocalCatchResume(
                              Img, *Owner, SourceLow.Entry, Target))
            continue;
        }
        uint32_t Local = 0;
        if (Owner->GSCookie) {
          const auto It = GuardedResumes.find(Entry);
          if (It == GuardedResumes.end() || It->second.Target != Target)
            continue;
          Local = It->second.LocalBytes;
        }
        if (!coff_loader::msvcCxxBridgeRefusal(Img.Arch, *Owner, &Img, Local)
                 .empty())
          continue;
      }
      // The owner names this funclet as a handler that continues where it
      // returns: one that records no continuation address.
      const bool DeclaresSource = std::any_of(
          Owner->Cxx->TryBlocks.begin(), Owner->Cxx->TryBlocks.end(),
          [&](const CxxTryBlock &Try) {
            return std::any_of(Try.Handlers.begin(), Try.Handlers.end(),
                               [&](const CxxCatchHandler &Handler) {
                                 return Handler.ContinuationVAs.empty() &&
                                        normalizeCodeAddress(
                                            Handler.HandlerVA, Img.Arch,
                                            Img.Mode) == SourceLow.Entry;
                               });
          });
      const bool SameGroup =
          Owner->Cxx->NativeFuncInfoVA &&
          Owner->Cxx->NativeFuncInfoVA == Source->Cxx->NativeFuncInfoVA;
      if (DeclaresSource && (!ArmSource || SameGroup)) {
        ++Owned;
        Result.RootsByOwner[Owner->CodeRange.Begin].insert(Target);
        // The continuation runs in its owner's frame, which the funclet
        // was entered with: an FH3 funclet as a function of the owner's
        // FuncInfo group, an FH4 one, with a FuncInfo of its own, as the
        // handler the owner's FuncInfo names.
        if (Source->Cxx->NativeEncoding == CxxExceptionInfo::Encoding::FH4 ||
            SameGroup)
          for (const auto &Exit : Returned.OccurrencesByFunction[FuncIndex])
            if (Exit.Complete && llvm::is_contained(Exit.Targets, Target))
              Result.EntriesByOwner[Owner->CodeRange.Begin].push_back(
                  {Target, SourceLow.Entry, Exit.ReturnAddr, Exit.ReturnSeq});
      }
    }
    if (ArmSource && Owned != Returned.TargetsByFunction[FuncIndex].size()) {
      Result.CxxContinuationExitAnalysisCompleteByFunction[FuncIndex] = false;
      Result.CxxContinuationExitsByFunction[FuncIndex].clear();
    }
  }
  return Result;
}

struct ModuleJumpTableArbitration {
  std::set<va_t> ProtectedRelocationSlots;
  std::set<va_t> UnsafeBranches;
  bool AnalysisComplete = true;
};

static std::optional<va_t> dataPointerValue(const BinaryImage &Img, va_t Slot) {
  const uint8_t *P = Img.readVA(Slot, Img.getPointerSize());
  if (!P)
    return std::nullopt;
  return readPtr(P, Img.is64Bit(), archLittleEndian(Img.Arch));
}

// One immutable image, not one scan per selected function. Only build the
// reverse index when the live inventory alone would exhaust the pair scan.
// Preserve every source slot: equal targets can have distinct one-past owners.
class ModuleDataPointerIndex {
  using Entry = std::pair<va_t, va_t>;
  mutable std::once_flag Once;
  mutable std::optional<std::vector<Entry>> Entries;
  mutable std::once_flag ObjectOnce;
  mutable std::vector<Entry> ObjectFields;

public:
  bool namesKernelObject(const BinaryImage &Img, va_t Slot, va_t Target) const {
    if (!Img.AArch64LinuxKernel)
      return false;
    std::call_once(ObjectOnce, [&] {
      ObjectFields = aarch64LinuxMetadataObjectPointers(Img);
    });
    return llvm::binary_search(ObjectFields, Entry{Slot, Target});
  }

  std::optional<llvm::ArrayRef<Entry>> get(const BinaryImage &Img) const {
    std::call_once(Once, [&] {
      const size_t N = Img.DataPtrRelocSlots.size();
      if (!N || N > limits::pipeline::kPipelineLowIRMaxDataPointerIndexEntries)
        return;
      // Prepay the worst-case segment walk for every readVA and the sort
      // before retaining any input. An unreadable slot invalidates the index.
      const size_t PerSlot = limits::kMaxJumpTableCandidateEvidenceWork / N;
      const size_t Sort = 2 * detail::orderedContainerLookupWork(N);
      if (Sort > PerSlot || Img.Segments.size() > PerSlot - Sort)
        return;
      std::vector<Entry> Sorted;
      Sorted.reserve(N);
      for (va_t Slot : Img.DataPtrRelocSlots) {
        const auto Target = dataPointerValue(Img, Slot);
        if (!Target)
          return;
        Sorted.emplace_back(*Target, Slot);
      }
      llvm::sort(Sorted);
      Entries.emplace(std::move(Sorted));
    });
    if (!Entries)
      return std::nullopt;
    return llvm::ArrayRef<Entry>(*Entries);
  }
};

ModuleJumpTableArbitration collectModuleJumpTableArbitration(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    std::optional<size_t> TestBudget, const ModuleDataPointerIndex &Pointers,
    const std::set<va_t> &Entries) {
  ModuleJumpTableArbitration Result;
  ModuleEvidenceBudget Budget(TestBudget);
  size_t PairScanRemaining = size_t{limits::kMaxJumpTableEvidenceWork} *
                             size_t{limits::kMaxMultiStageRetries};
  // Final-graph replay is proof work, distinct from retaining a source-index
  // node or screening a pair. Every replay shares this one finite balance.
  size_t SourceProofRemaining =
      std::min(TestBudget.value_or(limits::kMaxJumpTableCandidateEvidenceWork),
               size_t{limits::kMaxJumpTableCandidateEvidenceWork});
  auto scanPair = [&](size_t Amount = 1) {
    if (Amount > PairScanRemaining)
      return false;
    PairScanRemaining -= Amount;
    return true;
  };
  std::vector<ModuleJumpTableOwner> Owners;
  std::set<va_t> Requested;
  for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex)
    for (const JumpTable &JT : Funcs[FuncIndex].JumpTables) {
      if (JT.AnalysisOnly || JT.StorageRanges.empty())
        continue;
      ModuleJumpTableOwner Owner;
      Owner.FuncIndex = FuncIndex;
      Owner.BranchAddr = JT.InsnAddr;
      Owner.StorageIdentityVA =
          JT.HasBaseAddr
              ? JT.BaseAddr
              : (JT.StorageRanges.empty() ? InvalidVA
                                          : JT.StorageRanges.front().BaseAddr);
      Owner.StorageRanges = JT.StorageRanges;
      Owner.PhysicalIdentityRanges = physicalOwnerRanges(Img, JT);
      Owner.Writable = storageMayBeWritable(Img, Owner, Funcs[FuncIndex].Entry);
      // An embedded kernel data object is visible outside the selected
      // functions. Its caller can change a relative offset before entry,
      // even when no STORE is present in this LowIR selection. Keep the
      // branch identity so MedIR can dispatch on the actual load.
      if (Owner.Writable && Img.AArch64LinuxKernel && JT.IsRelative &&
          JT.HasBaseAddr &&
          Img.AArch64LinuxKernel->embeddedDataAt(JT.BaseAddr)) {
        Result.UnsafeBranches.insert(JT.InsnAddr);
        Result.ProtectedRelocationSlots.insert(
            JT.SuppressibleRelocationSlots.begin(),
            JT.SuppressibleRelocationSlots.end());
      }
      Owner.RequestedSlots.insert(JT.SuppressibleRelocationSlots.begin(),
                                  JT.SuppressibleRelocationSlots.end());
      Requested.insert(Owner.RequestedSlots.begin(),
                       Owner.RequestedSlots.end());
      Owners.push_back(std::move(Owner));
    }
  if (Owners.empty())
    return Result;
  // Arbitration decides which requested relocation slots stay protected and
  // which writable tables become unsafe.  With no requested slot and no
  // writable owner neither decision has a member, whatever the module's
  // address uses are, so the complete answer is the empty one and the module
  // inventory below has nothing to settle.  An owner whose storage does not
  // read as one table counts as writable and still takes the inventory.
  const bool AnyWritableOwner = std::any_of(
      Owners.begin(), Owners.end(),
      [](const ModuleJumpTableOwner &Owner) { return Owner.Writable; });
  if (Requested.empty() && !AnyWritableOwner)
    return Result;
  auto abandonAnalysis = [&]() {
    Result.AnalysisComplete = false;
    Result.ProtectedRelocationSlots.insert(Requested.begin(), Requested.end());
    for (const ModuleJumpTableOwner &Owner : Owners)
      if (Owner.Writable)
        Result.UnsafeBranches.insert(Owner.BranchAddr);
    return Result;
  };
  if (!Budget.consume(Owners.size()) || !Budget.consume(Requested.size()))
    return abandonAnalysis();

  // Loader table-anchor metadata is format-dependent and may not name the
  // first relocation slot of an adjacent relative table.  A final public
  // occurrence can supply that missing identity, but only when the final
  // public inventory exactly consumes or defines a data address and the target
  // itself is a relative-code or code-pointer relocation slot.  This mirrors
  // CFGBuilder::currentRelocatedInstructionTableAnchors: CFG publication has
  // already revalidated every retained occurrence against its final
  // Boundary/Op.  Prepay every attacker-controlled field check and ordered-
  // container operation; on exhaustion the local set is discarded and
  // arbitration protects every requested slot.
  std::set<va_t> OccurrenceTableAnchors;
  std::set<va_t> OccurrenceRelativeTableAnchors;
  const size_t RelCodeRelocationLookupWork =
      detail::orderedContainerLookupWork(Img.RelCodeRelocSlots.size());
  const size_t CodePointerRelocationLookupWork =
      detail::orderedContainerLookupWork(Img.CodePtrRelocSlots.size());
  for (const LowFunc &Func : Funcs)
    for (const RelocatedInstructionAddressOccurrence &Occurrence :
         Func.RelocatedInstructionAddressOccurrences) {
      constexpr size_t PredicateFixedWork = 4;
      if (!scanPair(PredicateFixedWork))
        return abandonAnalysis();
      if (Occurrence.OutputMayDepend || Occurrence.TargetVA == InvalidVA ||
          Occurrence.Provenance != ConstantAddressProvenance::DataAddress)
        continue;
      if (!scanPair(RelCodeRelocationLookupWork))
        return abandonAnalysis();
      const bool IsRelativeAnchor =
          Img.RelCodeRelocSlots.count(Occurrence.TargetVA) != 0;
      bool IsCodePointerAnchor = false;
      if (!IsRelativeAnchor) {
        if (!scanPair(CodePointerRelocationLookupWork))
          return abandonAnalysis();
        IsCodePointerAnchor =
            Img.CodePtrRelocSlots.count(Occurrence.TargetVA) != 0;
      }
      if (!IsRelativeAnchor && !IsCodePointerAnchor)
        continue;
      const size_t AnchorInsertWork =
          detail::orderedContainerLookupWork(OccurrenceTableAnchors.size()) + 2;
      if (!Budget.consume(AnchorInsertWork))
        return abandonAnalysis();
      OccurrenceTableAnchors.insert(Occurrence.TargetVA);
      if (IsRelativeAnchor) {
        const size_t RelativeAnchorInsertWork =
            detail::orderedContainerLookupWork(
                OccurrenceRelativeTableAnchors.size()) +
            2;
        if (!Budget.consume(RelativeAnchorInsertWork))
          return abandonAnalysis();
        OccurrenceRelativeTableAnchors.insert(Occurrence.TargetVA);
      }
    }

  struct CompletePhysicalEnvelope {
    va_t Begin = InvalidVA;
    va_t End = InvalidVA;
    bool Complete = false;
  };
  std::vector<CompletePhysicalEnvelope> PhysicalEnvelopes(Owners.size());
  CompletePhysicalEnvelope AllPhysicalStorage;
  AllPhysicalStorage.Complete = true;
  for (size_t OwnerIndex = 0; OwnerIndex < Owners.size(); ++OwnerIndex) {
    const ModuleJumpTableOwner &Owner = Owners[OwnerIndex];
    if (!Budget.consume(Owner.PhysicalIdentityRanges.size()))
      return abandonAnalysis();
    CompletePhysicalEnvelope Envelope;
    Envelope.Complete = !Owner.PhysicalIdentityRanges.empty();
    for (const JumpTableStorageRange &Range : Owner.PhysicalIdentityRanges) {
      const std::optional<va_t> End = Range.storageEnd();
      if (!End) {
        Envelope.Complete = false;
        break;
      }
      if (Envelope.Begin == InvalidVA || Range.BaseAddr < Envelope.Begin)
        Envelope.Begin = Range.BaseAddr;
      if (Envelope.End == InvalidVA || *End > Envelope.End)
        Envelope.End = *End;
    }
    PhysicalEnvelopes[OwnerIndex] = Envelope;
    AllPhysicalStorage.Complete &= Envelope.Complete;
    if (Envelope.Complete) {
      if (AllPhysicalStorage.Begin == InvalidVA ||
          Envelope.Begin < AllPhysicalStorage.Begin)
        AllPhysicalStorage.Begin = Envelope.Begin;
      if (AllPhysicalStorage.End == InvalidVA ||
          Envelope.End > AllPhysicalStorage.End)
        AllPhysicalStorage.End = Envelope.End;
    }
  }
  // Retain a prefix maximum of the complete owner envelopes. The last start
  // at or before an address then proves whether any envelope covers it, even
  // when envelopes overlap or nest. Do not scan the unrelated space between
  // disjoint owners as though the whole module were one table object.
  std::map<va_t, va_t> PhysicalEndByBegin;
  if (AllPhysicalStorage.Complete) {
    for (const CompletePhysicalEnvelope &Envelope : PhysicalEnvelopes) {
      if (!scanPair(
              detail::orderedContainerLookupWork(PhysicalEndByBegin.size())) ||
          !Budget.consume())
        return abandonAnalysis();
      auto [It, Inserted] =
          PhysicalEndByBegin.emplace(Envelope.Begin, Envelope.End);
      if (!Inserted)
        It->second = std::max(It->second, Envelope.End);
    }
    va_t End = 0;
    for (auto &[Begin, PrefixEnd] : PhysicalEndByBegin) {
      if (!scanPair())
        return abandonAnalysis();
      End = std::max(End, PrefixEnd);
      PrefixEnd = End;
    }
  }
  // This is only a rejection filter for exact addresses. Each owner keeps
  // its sparse filler, internal gaps and one-past endpoint; possible matches
  // still use the owner-aware checks below. An incomplete range disables it.
  // A frozen gap proves every strictly interior address disjoint. Reuse that
  // one interval across nearby inputs, each still paying its field-scan debit.
  std::optional<std::pair<va_t, va_t>> LastPhysicalGap;
  auto outsideAllPhysicalStorage = [&](va_t Address) -> std::optional<bool> {
    if (!AllPhysicalStorage.Complete)
      return false;
    if (Address < AllPhysicalStorage.Begin || Address > AllPhysicalStorage.End)
      return true;
    if (LastPhysicalGap && Address > LastPhysicalGap->first &&
        Address < LastPhysicalGap->second)
      return true;
    if (!scanPair(
            detail::orderedContainerLookupWork(PhysicalEndByBegin.size())))
      return std::nullopt;
    const auto After = PhysicalEndByBegin.upper_bound(Address);
    if (After == PhysicalEndByBegin.begin())
      return true;
    const va_t BeforeEnd = std::prev(After)->second;
    if (Address <= BeforeEnd)
      return false;
    if (After != PhysicalEndByBegin.end())
      LastPhysicalGap = std::pair{BeforeEnd, After->first};
    return true;
  };

  std::map<va_t, std::set<va_t>> TableObjectAliases;
  size_t TableAliasWorkRemaining = limits::kMaxJumpTableEvidenceWork;
  for (const ModuleJumpTableOwner &Owner : Owners)
    TableObjectAliases[Owner.StorageIdentityVA].insert(Owner.StorageIdentityVA);
  for (size_t Left = 0; Left < Owners.size(); ++Left)
    for (size_t Right = Left + 1; Right < Owners.size(); ++Right) {
      if (!scanPair())
        return abandonAnalysis();
      const CompletePhysicalEnvelope &LeftEnvelope = PhysicalEnvelopes[Left];
      const CompletePhysicalEnvelope &RightEnvelope = PhysicalEnvelopes[Right];
      if (LeftEnvelope.Complete && RightEnvelope.Complete &&
          (LeftEnvelope.End <= RightEnvelope.Begin ||
           RightEnvelope.End <= LeftEnvelope.Begin))
        continue;
      if (!pipeline_detail::tableObjectSummaryMayAlias(
              Img, Owners[Left].StorageIdentityVA,
              Owners[Left].PhysicalIdentityRanges,
              Owners[Right].StorageIdentityVA,
              Owners[Right].PhysicalIdentityRanges, &TableAliasWorkRemaining))
        continue;
      TableObjectAliases[Owners[Left].StorageIdentityVA].insert(
          Owners[Right].StorageIdentityVA);
      TableObjectAliases[Owners[Right].StorageIdentityVA].insert(
          Owners[Left].StorageIdentityVA);
    }

  std::set<va_t> &Protected = Result.ProtectedRelocationSlots;
  // Preserve/veto dominates a suppression request when two recovered tables
  // share physical storage or one table's local consumer audit retained a
  // field that another table requested to suppress.
  for (va_t Slot : Requested)
    for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex)
      for (const JumpTable &JT : Funcs[FuncIndex].JumpTables) {
        if (!scanPair())
          return abandonAnalysis();
        const auto OwnsRequestedSlot = [&](const JumpTableStorageRange &Range) {
          return Range.ownsStorageAddress(Slot);
        };
        if (!(JT.ExactPhysicalStorageRange
                  ? OwnsRequestedSlot(*JT.ExactPhysicalStorageRange)
                  : std::any_of(JT.StorageRanges.begin(),
                                JT.StorageRanges.end(), OwnsRequestedSlot)))
          continue;
        if (!Budget.consume())
          return abandonAnalysis();
        if (!JT.suppressesRelocationSlot(Slot))
          Protected.insert(Slot);
      }

  auto protectWholeOwner = [&](const ModuleJumpTableOwner &Owner) {
    Protected.insert(Owner.RequestedSlots.begin(), Owner.RequestedSlots.end());
  };
  std::vector<ModuleAddressUse> Uses;
  if (!collectLowAddressUses(Img, Funcs, Owners, Uses, Budget, TestBudget,
                             nullptr, nullptr,
                             ModuleAddressEdgeTraversal::OrdinaryAndExceptional,
                             nullptr, &OccurrenceTableAnchors, nullptr, nullptr,
                             Img.AArch64LinuxKernel ? &Entries : nullptr))
    return abandonAnalysis();
  auto summaryRootMayCoverField = [&](const ModuleAddressRootScope &Root,
                                      va_t FieldVA, uint8_t FieldWidth) {
    switch (Root.OwnerKind) {
    case ModuleAddressOwnerKind::Unknown:
      return true;
    case ModuleAddressOwnerKind::Container: {
      va_t FieldOwner = InvalidVA;
      if (const Section *Sec = Img.getSectionFor(FieldVA))
        FieldOwner = Sec->VA;
      else if (const Segment *Seg = Img.getSegmentFor(FieldVA))
        FieldOwner = Seg->VA;
      return FieldOwner != InvalidVA && Root.OwnerVA == FieldOwner;
    }
    case ModuleAddressOwnerKind::TableObject:
      for (const ModuleJumpTableOwner &Candidate : Owners) {
        if (Candidate.StorageIdentityVA != Root.OwnerVA)
          continue;
        for (const JumpTableStorageRange &Range :
             Candidate.PhysicalIdentityRanges) {
          const std::optional<va_t> End = Range.storageEnd();
          if (!End)
            return true;
          const va_t FieldEnd = FieldVA + FieldWidth;
          if (FieldVA < *End && Range.BaseAddr < FieldEnd)
            return true;
        }
      }
      return false;
    }
    return false;
  };
  auto reachableLoadCoversField = [&](va_t FieldVA, uint8_t FieldWidth,
                                      const ModuleJumpTableOwner &Owner) {
    if (FieldWidth == 0 || FieldWidth > InvalidVA - FieldVA)
      return true;
    const va_t FieldEnd = FieldVA + FieldWidth;
    for (const ModuleAddressUse &Use : Uses) {
      if (Use.UseKind != ModuleAddressUse::Kind::Load || Use.AccessSize == 0)
        continue;
      // The exact target-table LOAD is the recovered dispatch consumer, not
      // an independent read of its relocation fields.  The ordinary use loop
      // below already applies this same occurrence+owner exclusion; applying
      // the relocation-field veto first without it made every TwoTable slot
      // protected, reintroduced all case roots, and invalidated the very CFG
      // certificate that authenticated the LOAD.  Any sibling LOAD still
      // reaches this path and preserves the affected field/object.
      if (isAuthenticatedTableLoad(Funcs[Use.FuncIndex], Use.Addr, Use.Seq,
                                   Owner))
        continue;
      for (const ModuleAddressRootScope &Root : Use.RootScopes)
        if (summaryRootMayCoverField(Root, FieldVA, FieldWidth))
          return true;
      for (const ModuleAddressAnchor &Anchor : Use.ExactAddresses) {
        if (Use.AccessSize > InvalidVA - Anchor.Address)
          return true;
        const va_t AccessEnd = Anchor.Address + Use.AccessSize;
        if (Anchor.Address < FieldEnd && FieldVA < AccessEnd)
          return true;
      }
    }
    return false;
  };
  auto relocationContainerMayOwn = [&](const ModuleJumpTableOwner &Owner,
                                       va_t TargetOwnerVA) {
    if (TargetOwnerVA == InvalidVA)
      return true;
    return std::any_of(Owner.PhysicalIdentityRanges.begin(),
                       Owner.PhysicalIdentityRanges.end(),
                       [&](const JumpTableStorageRange &Range) {
                         return storageRangeOwnerVA(Img, Range) ==
                                TargetOwnerVA;
                       });
  };
  struct ExactSource {
    size_t FuncIndex = 0;
    const RelocatedInstructionAddressOccurrence *Occurrence = nullptr;
  };
  // Index the frozen public inventory once instead of scanning every source
  // for every loader field. Preserve all sources, including conflicting and
  // imprecise ones; anchor eligibility is not source eligibility. Only actual
  // loader fields query this index below, so indexing a source needs no
  // preliminary lookup in both loader maps. Unmatched keys grant no authority
  // and still spend the same bounded retention account.
  std::map<va_t, std::vector<ExactSource>> SourcesByField;
  for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex)
    for (const auto &Occurrence :
         Funcs[FuncIndex].RelocatedInstructionAddressOccurrences) {
      if (!scanPair())
        return abandonAnalysis();
      if (Occurrence.FieldVA == InvalidVA)
        continue;
      if (!scanPair(detail::orderedContainerLookupWork(SourcesByField.size())))
        return abandonAnalysis();
      auto It = SourcesByField.lower_bound(Occurrence.FieldVA);
      if (It == SourcesByField.end() || It->first != Occurrence.FieldVA) {
        if (!Budget.consume())
          return abandonAnalysis();
        It = SourcesByField.emplace_hint(It, Occurrence.FieldVA,
                                         std::vector<ExactSource>{});
      }
      if (!Budget.consume())
        return abandonAnalysis();
      It->second.push_back({FuncIndex, &Occurrence});
    }

  // An occurrence's address is a unique identity within this immutable input
  // inventory. Equal fields in the same function still receive independent
  // bindings; an imprecise duplicate cannot borrow a successful source proof.
  std::map<const RelocatedInstructionAddressOccurrence *,
           std::optional<JumpTableStorageRange>>
      FinalSourceAccesses;

  auto protectRelocationUse = [&](va_t FieldVA,
                                  const RelocatedAddressField &Field) {
    if (!scanPair())
      return false;
    // A complete absolute target outside every physical envelope cannot
    // expose an owner, regardless of which instruction contexts name it.
    // Screen it before paying for the field/source lookup. PC-relative loader
    // approximations must still reach the exact-source/container logic.
    if (!Field.PCRelativeFromInstructionEnd) {
      const auto Outside = outsideAllPhysicalStorage(Field.TargetVA);
      if (!Outside)
        return false;
      if (*Outside)
        return true;
    }
    if (!scanPair(detail::orderedContainerLookupWork(SourcesByField.size())))
      return false;
    const auto Sources = SourcesByField.find(FieldVA);
    const llvm::ArrayRef<ExactSource> ExactSources =
        Sources == SourcesByField.end()
            ? llvm::ArrayRef<ExactSource>()
            : llvm::ArrayRef<ExactSource>(Sources->second);

    // A loader-side PC-relative TargetVA is only an approximation until
    // the containing instruction end is known.  Published exact
    // occurrences below carry the recomputed target.  With no such
    // occurrence, fail closed as an unclassified data/global relocation
    // and use only its container owner; do not authorize by the numeric
    // approximation.
    const bool HasExactPCRelativeTarget =
        !Field.PCRelativeFromInstructionEnd || !ExactSources.empty();
    for (const ModuleJumpTableOwner &Owner : Owners) {
      if (!scanPair())
        return false;
      bool TargetsOwner = false;
      if (!Field.PCRelativeFromInstructionEnd) {
        const ModuleAddressAnchor Target{
            Field.TargetVA, Field.TargetOwnerVA,
            Field.TargetOwnerVA == InvalidVA
                ? ModuleAddressOwnerKind::Unknown
                : ModuleAddressOwnerKind::Container};
        TargetsOwner = storageEnvelopeContainsOrOnePast(
            Img, Owner, Target, &OccurrenceRelativeTableAnchors);
      } else {
        for (const ExactSource &Source : ExactSources) {
          if (!scanPair())
            return false;
          const RelocatedInstructionAddressOccurrence &Occurrence =
              *Source.Occurrence;
          const ModuleAddressAnchor Target{
              Occurrence.TargetVA, Occurrence.TargetOwnerVA,
              Occurrence.TargetOwnerVA == InvalidVA
                  ? ModuleAddressOwnerKind::Unknown
                  : ModuleAddressOwnerKind::Container};
          if (storageEnvelopeContainsOrOnePast(
                  Img, Owner, Target, &OccurrenceRelativeTableAnchors)) {
            TargetsOwner = true;
            break;
          }
        }
        if (!HasExactPCRelativeTarget)
          TargetsOwner = relocationContainerMayOwn(Owner, Field.TargetOwnerVA);
      }
      if (!TargetsOwner)
        continue;
      if (!Budget.consume())
        return false;
      // A reachable memory read is authoritative data use even if a
      // bogus code root also made the same bytes a published instruction.
      // Apply this veto before interpreting instruction sources.
      if (reachableLoadCoversField(FieldVA, Field.Width, Owner)) {
        protectWholeOwner(Owner);
        continue;
      }
      if (ExactSources.empty()) {
        // A data/global occurrence has no function-local proof limiting
        // how the exposed pointer will be used.  The same conservative
        // rule applies to an unexplored relocation in executable bytes:
        // without a final exact occurrence it is indistinguishable from
        // inline data.
        protectWholeOwner(Owner);
        continue;
      }
      for (const ExactSource &Source : ExactSources) {
        if (!scanPair())
          return false;
        const size_t FuncIndex = Source.FuncIndex;
        const va_t InsnAddr = Source.Occurrence->InstructionAddr;
        if (FuncIndex == Owner.FuncIndex)
          continue; // candidate-local audit already handled it
        if (isUniquelyAuthenticatedTableLoad(Funcs[FuncIndex], InsnAddr, Owner))
          continue;
        if (!scanPair(
                detail::orderedContainerLookupWork(FinalSourceAccesses.size())))
          return false;
        auto Access = FinalSourceAccesses.find(Source.Occurrence);
        if (Access == FinalSourceAccesses.end()) {
          if (!Budget.consume())
            return false;
          const auto Range = CFGBuilder::proveInstructionLocalTableSource(
              Img, Funcs[FuncIndex], *Source.Occurrence, SourceProofRemaining);
          if (SourceProofRemaining == 0)
            return false;
          Access = FinalSourceAccesses.emplace(Source.Occurrence, Range).first;
        }
        if (Access->second) {
          const auto End = Access->second->storageEnd();
          bool Disjoint =
              End.has_value() && !Owner.PhysicalIdentityRanges.empty();
          for (const JumpTableStorageRange &Old :
               Owner.PhysicalIdentityRanges) {
            if (!scanPair())
              return false;
            const auto OldEnd = Old.storageEnd();
            // Whole envelopes also preserve sparse filler/gap identities.
            Disjoint &=
                End && OldEnd &&
                (*End <= Old.BaseAddr || *OldEnd <= Access->second->BaseAddr);
          }
          if (Disjoint)
            continue;
        }
        // A loader record has no LowOp sequence identity.  Unless this
        // machine instruction contains exactly one LOAD and that exact
        // occurrence is an authenticated table role, its address shape is
        // unknown: retaining only the numerically named slot would miss a
        // dynamic offset, subpiece, or sibling LOAD.
        protectWholeOwner(Owner);
      }
    }
    return true;
  };
  for (const auto &[FieldVA, Field] : Img.DataAddressRelocOperands)
    if (!protectRelocationUse(FieldVA, Field))
      return abandonAnalysis();
  for (const auto &[FieldVA, Field] : Img.CodeAddressRelocOperands)
    if (!protectRelocationUse(FieldVA, Field))
      return abandonAnalysis();
  auto protectDataPointer = [&](va_t PointerSlot, va_t Target) {
    const auto Outside = outsideAllPhysicalStorage(Target);
    if (!Outside)
      return false;
    if (*Outside)
      return true;
    va_t TargetOwnerVA = InvalidVA;
    if (auto It = Img.DataPtrRelocTargetOwners.find(PointerSlot);
        It != Img.DataPtrRelocTargetOwners.end())
      TargetOwnerVA = It->second;
    for (size_t I = 0; I < Owners.size(); ++I) {
      if (!scanPair())
        return false;
      const auto &Owner = Owners[I];
      if (storageEnvelopeContainsOrOnePast(
              Img, Owner,
              ModuleAddressAnchor{Target, TargetOwnerVA,
                                  TargetOwnerVA == InvalidVA
                                      ? ModuleAddressOwnerKind::Unknown
                                      : ModuleAddressOwnerKind::Container},
              &OccurrenceRelativeTableAnchors)) {
        // Only an exact pointer to a separate object at the exclusive end
        // can be disjoint. Interior pointers and untyped aliases still veto.
        const auto &Envelope = PhysicalEnvelopes[I];
        if (Envelope.Complete && Envelope.End == Target &&
            Pointers.namesKernelObject(Img, PointerSlot, Target))
          continue;
        if (!Budget.consume())
          return false;
        protectWholeOwner(Owner);
        // A relocation-backed global pointer exposes the complete writable
        // table to code outside this occurrence-level LowIR analysis.  A later
        // load through that pointer deliberately loses the pointee provenance,
        // so conservatively reject the static mapping rather than waiting for
        // an unobservable STORE-through alias.
        if (Owner.Writable)
          Result.UnsafeBranches.insert(Owner.BranchAddr);
      }
    }
    return true;
  };
  if (Img.DataPtrRelocSlots.size() > PairScanRemaining) {
    if (!AllPhysicalStorage.Complete ||
        !scanPair(
            detail::orderedContainerLookupWork(Img.DataPtrRelocSlots.size())))
      return abandonAnalysis();
    const auto Index = Pointers.get(Img);
    if (!Index)
      return abandonAnalysis();
    // The end is inclusive: a one-past pointer still needs the owner check.
    auto It =
        llvm::lower_bound(*Index, AllPhysicalStorage.Begin,
                          [](const auto &E, va_t A) { return E.first < A; });
    for (; It != Index->end() && It->first <= AllPhysicalStorage.End; ++It)
      if (!scanPair() || !protectDataPointer(It->second, It->first))
        return abandonAnalysis();
  } else {
    for (va_t Slot : Img.DataPtrRelocSlots) {
      if (!scanPair())
        return abandonAnalysis();
      const auto Target = dataPointerValue(Img, Slot);
      if (!Target || !protectDataPointer(Slot, *Target))
        return abandonAnalysis();
    }
  }

  for (const ModuleAddressUse &Use : Uses)
    for (const auto &[I, Owner] : llvm::enumerate(Owners)) {
      if (!scanPair())
        return abandonAnalysis();
      const bool Writable = Owner.Writable;
      if (Use.FuncIndex == Owner.FuncIndex &&
          Use.UseKind == ModuleAddressUse::Kind::Load)
        continue;
      if (Use.FuncIndex == Owner.FuncIndex &&
          Use.UseKind == ModuleAddressUse::Kind::PointerEscape && !Writable)
        continue;
      if (Use.UseKind == ModuleAddressUse::Kind::Load &&
          isAuthenticatedTableLoad(Funcs[Use.FuncIndex], Use.Addr, Use.Seq,
                                   Owner))
        continue;
      if (Use.UseKind == ModuleAddressUse::Kind::PointerEscape &&
          Use.AccessSize) {
        // Only strictly disjoint objects. An incomplete envelope or either
        // one-past boundary keeps the original conservative root check.
        const auto &Envelope = PhysicalEnvelopes[I];
        const va_t Start = Use.ExactAddresses.begin()->Address;
        if (Envelope.Complete &&
            (Envelope.End < Start || Start + Use.AccessSize < Envelope.Begin))
          continue;
      }
      bool TouchesObject = false;
      bool IntersectionComplete = true;
      std::set<va_t> TouchedRequestedSlots;
      for (const ModuleAddressRootScope &Root : Use.RootScopes)
        TouchesObject |= moduleAddressSummaryMayAliasOwner(
            Img, TableObjectAliases, Owner, Root);
      for (const ModuleAddressAnchor &Address : Use.ExactAddresses) {
        if (Use.Imprecise ||
            Use.UseKind == ModuleAddressUse::Kind::PointerEscape) {
          TouchesObject |= storageEnvelopeContainsOrOnePast(
              Img, Owner, Address, &OccurrenceRelativeTableAnchors);
          continue;
        }
        StorageAccessIntersection Intersection =
            storageAccessIntersection(Img, Owner, Address, Use.AccessSize);
        IntersectionComplete &= Intersection.Complete;
        TouchesObject |= Intersection.Any;
        TouchedRequestedSlots.insert(Intersection.RequestedSlots.begin(),
                                     Intersection.RequestedSlots.end());
      }
      if (!TouchesObject && IntersectionComplete)
        continue;
      if (!Budget.consume())
        return abandonAnalysis();
      if (Use.UseKind == ModuleAddressUse::Kind::WriteThrough && Writable) {
        Result.UnsafeBranches.insert(Owner.BranchAddr);
        protectWholeOwner(Owner);
        continue;
      }
      if (Use.UseKind == ModuleAddressUse::Kind::PointerEscape && Writable) {
        Result.UnsafeBranches.insert(Owner.BranchAddr);
        protectWholeOwner(Owner);
        continue;
      }
      if (Use.UseKind == ModuleAddressUse::Kind::Load && !Use.Imprecise &&
          IntersectionComplete && !TouchedRequestedSlots.empty())
        Protected.insert(TouchedRequestedSlots.begin(),
                         TouchedRequestedSlots.end());
      else
        protectWholeOwner(Owner);
    }
  return Result;
}

} // namespace

namespace pipeline_detail {

ModuleJumpTableArbitrationTestResult
arbitrateModuleJumpTablesForTesting(const BinaryImage &Img,
                                    const std::vector<LowFunc> &Funcs,
                                    std::optional<size_t> TestBudget) {
  std::set<va_t> Entries;
  if (Img.AArch64LinuxKernel) {
    for (const auto &S : Img.Symbols)
      if (S.IsFunc)
        Entries.insert(S.Addr);
    for (const auto &F : Funcs)
      Entries.insert(F.Entry);
  }
  ModuleJumpTableArbitration Result = collectModuleJumpTableArbitration(
      Img, Funcs, TestBudget, ModuleDataPointerIndex{}, Entries);
  return {std::move(Result.UnsafeBranches), Result.AnalysisComplete,
          std::move(Result.ProtectedRelocationSlots)};
}

ReturnedCodeEvidenceTestResult collectReturnedCodeEvidenceForTesting(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    const std::set<va_t> &CandidateTargets, std::optional<size_t> TestBudget) {
  ModuleEvidenceBudget Budget(TestBudget);
  ReturnedCodeEvidence Returned;
  std::vector<ModuleAddressUse> IgnoredUses;
  const std::vector<ModuleJumpTableOwner> NoTableOwners;
  const bool AnalysisComplete = collectLowAddressUses(
      Img, Funcs, NoTableOwners, IgnoredUses, Budget, TestBudget,
      &CandidateTargets, &Returned, ModuleAddressEdgeTraversal::OrdinaryOnly);
  if (!AnalysisComplete)
    return {};
  return {std::move(Returned.TargetsByFunction),
          std::move(Returned.CompleteByFunction),
          std::move(Returned.OccurrencesByFunction), AnalysisComplete};
}

WindowsEHContinuationRootTestResult collectWindowsEHContinuationRootsForTesting(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    const std::set<va_t> &FunctionEntries, std::optional<size_t> TestBudget,
    bool CompleteModule) {
  EHContinuationRootDiscovery Result = collectWindowsEHContinuationRoots(
      Img, Funcs, FunctionEntries, TestBudget, CompleteModule);
  return {std::move(Result.RootsByOwner), std::move(Result.LocalUnwindsByOwner),
          Result.AnalysisComplete};
}

} // namespace pipeline_detail

//===----------------------------------------------------------------------===//
// buildLowIR — Phase 1
//===----------------------------------------------------------------------===//

namespace pipeline_detail {
/// What computeCallRegisterEffects reads of a callee's body: its register
/// effect, the fixed arguments of the formatted calls it makes, and whether
/// it forwards to the guard dispatcher.  The effect read every call's fixed
/// arguments as the run had collected them by then (Consulted, absent ones
/// too); it stands for another run only where that run gives each of those
/// calls the same.
struct CalleeFacts {
  LocalRegisterEffect Effect;
  std::vector<std::pair<va_t, GPRReadWidths>> FormattedReads;
  std::vector<std::pair<va_t, std::optional<GPRReadWidths>>> Consulted;
  Win64ArgumentTransfer Transfer;
  bool ForwardsToGuardDispatch = false;
};

/// CalleeFacts by callee entry, for one analysis cache's facts.  A body is
/// lifted, and its effect computed, once rather than in every run whose
/// callees reach it.
class CalleeFactsCache {
public:
  std::shared_ptr<const CalleeFacts> find(va_t Entry) {
    std::lock_guard<std::mutex> Lock(Mutex);
    const auto Found = Index.find(Entry);
    if (Found == Index.end())
      return nullptr;
    Items.splice(Items.begin(), Items, Found->second);
    return Items.front().Facts;
  }
  /// Keep \p Facts for \p Entry.  Without \p Evict, a cache with no room
  /// keeps what it holds (warming fills it in entry order).
  void insert(va_t Entry, std::shared_ptr<const CalleeFacts> Facts,
              bool Evict) {
    const size_t Size = bytes(*Facts);
    std::lock_guard<std::mutex> Lock(Mutex);
    if (Size > MaxBytes)
      return;
    if (const auto Found = Index.find(Entry); Found != Index.end()) {
      Bytes -= Found->second->Bytes;
      Items.erase(Found->second);
      Index.erase(Found);
    }
    if (!Evict && Size > MaxBytes - Bytes)
      return;
    while (!Items.empty() && Size > MaxBytes - Bytes) {
      Bytes -= Items.back().Bytes;
      Index.erase(Items.back().Entry);
      Items.pop_back();
    }
    Items.push_front({Entry, std::move(Facts), Size});
    Index[Entry] = Items.begin();
    Bytes += Size;
  }
  void clear() {
    std::lock_guard<std::mutex> Lock(Mutex);
    Items.clear();
    Index.clear();
    LastReads.reset();
    Bytes = 0;
  }

  CallRegisterSummaries solveReads(const LocalRegisterEffectRefs &Effects,
                                   GPRFamilyMask Volatile,
                                   GPRFamilyMask Arguments) {
    auto Current = std::make_shared<RetainedCallReads>();
    Current->Entries.reserve(Effects.size());
    std::shared_ptr<const RetainedCallReads> Previous;
    {
      std::lock_guard<std::mutex> Lock(Mutex);
      Previous = LastReads;
      // Only the exact immutable effect admitted for this run can be a
      // witness in another run. A selected function's own effect belongs
      // to this run alone, even if its address is in the callee cache.
      for (const auto &[Entry, Effect] : Effects) {
        const auto It = Index.find(Entry);
        if (It == Index.end())
          continue;
        const auto &Owner = It->second->Facts;
        if (&Owner->Effect == Effect)
          Current->Entries[Entry].Owner =
              std::shared_ptr<const LocalRegisterEffect>(Owner, Effect);
      }
    }
    auto Result =
        solveRetainingCallReads(Effects, Volatile, Arguments, Previous.get(),
                                *Current, CallRegisterOutput::ReadsAndWrites);
    {
      std::lock_guard<std::mutex> Lock(Mutex);
      LastReads = std::move(Current);
    }
    return Result;
  }

private:
  // Joined effects take a few kilobytes a function: room for a kernel's.
  static constexpr size_t MaxBytes =
      ::neverd::limits::pipeline::kPipelineLowIRMaxBytes;
  struct Item {
    va_t Entry;
    std::shared_ptr<const CalleeFacts> Facts;
    size_t Bytes;
  };
  static size_t bytes(const CalleeFacts &Facts) {
    constexpr size_t Node = 6 * sizeof(void *);
    const LocalRegisterEffect &Effect = Facts.Effect;
    size_t Bytes =
        sizeof(Item) + sizeof(CalleeFacts) + 2 * Node +
        Effect.Blocks.capacity() * sizeof(RegisterBlock) +
        Effect.ExitConstants.capacity() * sizeof(GPRExitConstants::value_type) +
        (Effect.Callees.size() + Effect.NoReturnCallees.size() +
         Effect.StackTailCallees.size()) *
            (Node + sizeof(va_t)) +
        Facts.FormattedReads.capacity() * sizeof(Facts.FormattedReads.front()) +
        Facts.Consulted.capacity() * sizeof(Facts.Consulted.front());
    if (Effect.RegisterLeaf)
      Bytes += sizeof(*Effect.RegisterLeaf) +
               Effect.RegisterLeaf->capacity() * sizeof(LowOp);
    for (const RegisterBlock &Block : Effect.Blocks)
      Bytes += Block.Steps.capacity() * sizeof(RegisterStep) +
               Block.Succs.capacity() * sizeof(size_t);
    return Bytes;
  }
  std::mutex Mutex;
  std::list<Item> Items;
  std::unordered_map<va_t, std::list<Item>::iterator> Index;
  std::shared_ptr<const RetainedCallReads> LastReads;
  size_t Bytes = 0;
};

/// The fixed arguments of the formatted calls in \p Blocks, as
/// computeCallRegisterEffects merges them into a run's FixedCallReads; with
/// \p Converted, the calls themselves too.
std::vector<std::pair<va_t, GPRReadWidths>>
formattedCallReadsOf(const BinaryImage &Img,
                     const std::map<va_t, FormattedCall> &Calls) {
  std::vector<std::pair<va_t, GPRReadWidths>> Reads;
  Reads.reserve(Calls.size());
  for (const auto &[Address, Call] : Calls) {
    GPRReadWidths Widths{};
    for (const FormattedCallArgument &Argument : Call.Arguments) {
      if (Argument.EntryStackOffset)
        continue;
      if (const auto Family = registerFamilyOf(Img.Arch, Argument.Register))
        Widths[Family->first] = std::max<uint8_t>(
            Widths[Family->first],
            static_cast<uint8_t>(Family->second + Argument.Bytes));
    }
    Reads.emplace_back(Address, Widths);
  }
  return Reads;
}

/// The registers each call to Go 1.26's runtime.panicBounds in \p Blocks
/// reads, appended to \p Reads: the index and the bound its
/// PCDATA_PanicBounds entry names, and no register else (goBoundsFailureAt).
/// The routine itself saves every register to find those two, which as its
/// summary made each function that checks a bound read them all.
void appendGoBoundsCallReads(
    const BinaryImage &Img, llvm::ArrayRef<LowBlock> Blocks,
    std::vector<std::pair<va_t, GPRReadWidths>> &Reads) {
  const auto &Go = Img.ExceptionMetadata.GoModule;
  if (!Go || Go->PanicBoundsEntry == InvalidVA || Img.Arch != Arch::X64)
    return;
  for (const LowBlock &Block : Blocks)
    for (const LowOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
          Op.Inputs[0].isConst())
        if (const std::optional<GoBoundsFailure> Failure =
                goBoundsFailureAt(Img, Op.Addr, Op.Inputs[0].Offset)) {
          GPRReadWidths Widths{};
          for (const GoBoundsOperand &Operand :
               {Failure->Index, Failure->Bound})
            if (Operand.Register)
              if (const auto Family = registerFamilyOf(Img.Arch, Operand.Value))
                Widths[Family->first] = 8;
          Reads.emplace_back(Op.Addr, Widths);
        }
}

// A PVOP_VCALL can be the first operation of a forwarding wrapper.
// Waiting for MedIR to bind its arguments loses the wrapper's live-ins.
// A fixed call has ordinary clobbers; PVOP_*CALLEE must instead keep
// its preserved-register summary in summarizeRecoveredCallRegisters.
void appendParavirtCallReads(
    Arch A, const X86LinuxCalls *Calls, llvm::ArrayRef<LowBlock> Blocks,
    std::vector<std::pair<va_t, GPRReadWidths>> &Reads) {
  if (!Calls || Calls->ParavirtSites.empty())
    return;
  const auto Word = getTargetRegInfo(A).PointerSize;
  for (const auto &Block : Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs != 1 ||
          !Op.Inputs[0].isConst())
        continue;
      const auto It = Calls->ParavirtSites.find(Op.Addr);
      if (It == Calls->ParavirtSites.end() || It->second.calleeSave() ||
          It->second.Slot != Op.Inputs[0].Offset)
        continue;
      GPRReadWidths Widths{};
      for (uint64_t Reg : It->second.argumentRegisters(A))
        Widths[Reg / 8] = Word;
      Reads.emplace_back(Op.Addr, Widths);
    }
}

std::vector<std::pair<va_t, GPRReadWidths>>
formattedCallReads(const BinaryImage &Img, const CallRegisterBodyView &Body,
                   std::map<va_t, FormattedCall> *Converted,
                   const X86LinuxCalls *LinuxCalls) {
  std::map<va_t, FormattedCall> Calls;
  pipeline_detail::collectFormattedCalls(Img, Body.Blocks, Calls,
                                         Body.HasIndependentRoots);
  auto Reads = formattedCallReadsOf(Img, Calls);
  if (Converted)
    for (auto &[Address, Call] : Calls)
      Converted->emplace(Address, std::move(Call));
  appendGoBoundsCallReads(Img, Body.Blocks, Reads);
  appendParavirtCallReads(Img.Arch, LinuxCalls, Body.Blocks, Reads);
  return Reads;
}

void mergeFixedCallReads(std::map<va_t, GPRReadWidths> &Into,
                         llvm::ArrayRef<std::pair<va_t, GPRReadWidths>> Reads) {
  for (const auto &[Address, Widths] : Reads) {
    GPRReadWidths &Merged = Into[Address];
    for (size_t I = 0; I < Merged.size(); ++I)
      Merged[I] = std::max(Merged[I], Widths[I]);
  }
}

/// What localRegisterEffect reads of \p Reads for the calls in \p Blocks.
std::vector<std::pair<va_t, std::optional<GPRReadWidths>>>
consultedCallReads(llvm::ArrayRef<LowBlock> Blocks,
                   const std::map<va_t, GPRReadWidths> &Reads) {
  std::vector<std::pair<va_t, std::optional<GPRReadWidths>>> Consulted;
  for (const LowBlock &Block : Blocks)
    for (const LowOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        const auto Found = Reads.find(Op.Addr);
        Consulted.emplace_back(Op.Addr, Found == Reads.end()
                                            ? std::nullopt
                                            : std::optional(Found->second));
      }
  return Consulted;
}

std::unordered_map<va_t, size_t>
firstFunctionAudits(const std::vector<PipelineFunctionAudit> &Audits) {
  std::unordered_map<va_t, size_t> First;
  First.reserve(Audits.size());
  for (size_t I = 0; I < Audits.size(); ++I)
    First.try_emplace(Audits[I].Entry, I);
  return First;
}

bool consultedReadsHold(const CalleeFacts &Facts,
                        const std::map<va_t, GPRReadWidths> &Reads) {
  return llvm::all_of(Facts.Consulted, [&](const auto &Call) {
    const auto Found = Reads.find(Call.first);
    return Found == Reads.end() ? !Call.second
                                : Call.second && *Call.second == Found->second;
  });
}

/// What computeCallRegisterEffects gives an x64 run, solved once over every
/// function of an image (Pipeline::prepareCallSummaries).  A run of one of
/// the image's symbol starts takes these instead of solving its callees.
struct ImageCallSummaries {
  decltype(PipelineResult::CallPrototypeArguments) PrototypeArguments;
  decltype(PipelineResult::CallUserPrototypes) UserPrototypes;
  decltype(PipelineResult::CallFloatReturns) FloatReturns;
  decltype(PipelineResult::CallEntryFloatingArguments) EntryFloatingArguments;
  decltype(PipelineResult::CallEntryIntegerArguments) EntryIntegerArguments;
  decltype(PipelineResult::CallEntryVariadicArguments) EntryVariadicArguments;
  decltype(PipelineResult::CallDispatchThunks) DispatchThunks;
  decltype(PipelineResult::CallArgumentForwarders) ArgumentForwarders;
  decltype(PipelineResult::CallMayWriteGPRs) MayWrite;
  decltype(PipelineResult::CallBodyMayWriteGPRs) BodyMayWrite;
  decltype(PipelineResult::CallExitConstants) ExitConstants;
  decltype(PipelineResult::CallRegisterLeaves) RegisterLeaves;
  decltype(PipelineResult::CallArgumentTransfers) ArgumentTransfers;
  decltype(PipelineResult::CallEntryReadGPRs) EntryReads;
  decltype(PipelineResult::CallUnreadGPRs) Unread;
  decltype(PipelineResult::CallUnreadStackWords) UnreadStackWords;
  decltype(PipelineResult::UnreadHomeSpills) UnreadHomeSpills;
  decltype(PipelineResult::CallEntryStackArgs) EntryStackArgs;
  decltype(PipelineResult::CallVariadicFrom) VariadicFrom;
  decltype(PipelineResult::HandlerArguments) HandlerArguments;
  /// The entries of EntryStackArgs at an import whose count is not negative
  /// (PipelineResult::CallEntryStackArgImports).
  std::shared_ptr<const std::vector<va_t>> StackArgImports;
  /// The functions the solve found called, those more functions call first,
  /// then by address: the order Pipeline::prefillCalleeSignatures reads them.
  std::vector<va_t> CalleesByCallers;
};

/// The summaries a solve over every function of \p Img gave \p Solved.
ImageCallSummaries imageCallSummariesOf(const BinaryImage &Img,
                                        PipelineResult &&Solved) {
  ImageCallSummaries Image;
  Image.PrototypeArguments = std::move(Solved.CallPrototypeArguments);
  Image.UserPrototypes = std::move(Solved.CallUserPrototypes);
  Image.FloatReturns = std::move(Solved.CallFloatReturns);
  Image.EntryFloatingArguments = std::move(Solved.CallEntryFloatingArguments);
  Image.EntryIntegerArguments = std::move(Solved.CallEntryIntegerArguments);
  Image.EntryVariadicArguments = std::move(Solved.CallEntryVariadicArguments);
  Image.DispatchThunks = std::move(Solved.CallDispatchThunks);
  Image.ArgumentForwarders = std::move(Solved.CallArgumentForwarders);
  Image.MayWrite = std::move(Solved.CallMayWriteGPRs);
  Image.BodyMayWrite = std::move(Solved.CallBodyMayWriteGPRs);
  Image.ExitConstants = std::move(Solved.CallExitConstants);
  Image.RegisterLeaves = std::move(Solved.CallRegisterLeaves);
  Image.ArgumentTransfers = std::move(Solved.CallArgumentTransfers);
  Image.EntryReads = std::move(Solved.CallEntryReadGPRs);
  Image.Unread = std::move(Solved.CallUnreadGPRs);
  Image.UnreadStackWords = std::move(Solved.CallUnreadStackWords);
  Image.UnreadHomeSpills = std::move(Solved.UnreadHomeSpills);
  Image.EntryStackArgs = std::move(Solved.CallEntryStackArgs);
  Image.VariadicFrom = std::move(Solved.CallVariadicFrom);
  Image.HandlerArguments = std::move(Solved.HandlerArguments);
  // An image's summaries hold every function: listing their imports once
  // spares each run an import query per function.
  auto Imports = std::make_shared<std::vector<va_t>>();
  for (const auto &[Target, Count] : Image.EntryStackArgs)
    if (Count >= 0 && Img.findImportAt(Target))
      Imports->push_back(Target);
  Image.StackArgImports = std::move(Imports);
  return Image;
}

/// Give \p Result the summaries of \p Image, as the run's own solve would.
void applyImageCallSummaries(const ImageCallSummaries &Image,
                             PipelineResult &Result) {
  Result.CallPrototypeArguments = Image.PrototypeArguments;
  Result.CallUserPrototypes = Image.UserPrototypes;
  Result.CallFloatReturns = Image.FloatReturns;
  Result.CallEntryFloatingArguments = Image.EntryFloatingArguments;
  Result.CallEntryIntegerArguments = Image.EntryIntegerArguments;
  Result.CallEntryVariadicArguments = Image.EntryVariadicArguments;
  Result.CallDispatchThunks = Image.DispatchThunks;
  Result.CallArgumentForwarders = Image.ArgumentForwarders;
  Result.CallMayWriteGPRs = Image.MayWrite;
  Result.CallBodyMayWriteGPRs = Image.BodyMayWrite;
  Result.CallExitConstants = Image.ExitConstants;
  Result.CallRegisterLeaves = Image.RegisterLeaves;
  Result.CallArgumentTransfers = Image.ArgumentTransfers;
  Result.CallEntryReadGPRs = Image.EntryReads;
  Result.CallUnreadGPRs = Image.Unread;
  Result.CallUnreadStackWords = Image.UnreadStackWords;
  Result.UnreadHomeSpills = Image.UnreadHomeSpills;
  Result.CallEntryStackArgs = Image.EntryStackArgs;
  Result.CallEntryStackArgImports = Image.StackArgImports;
  Result.CallVariadicFrom = Image.VariadicFrom;
  Result.HandlerArguments = Image.HandlerArguments;
}
} // namespace pipeline_detail

namespace {
/// True when \p F only jumps through the load configuration's Control Flow
/// Guard dispatch pointer, as ntoskrnl's KeGuardDispatchICall does with
/// `jmp [__guard_dispatch_icall_fptr]`.  Whichever dispatcher the runtime
/// installs in that pointer calls RAX with the caller's argument registers.
/// CFG construction keeps such a function's own jump through the slot while
/// it lifts every other transfer through it as one through RAX
/// (CFGBuilderX86GuardDispatch.cpp).
bool forwardsToGuardDispatch(const BinaryImage &Img,
                             llvm::ArrayRef<LowBlock> Blocks) {
  if (Blocks.size() != 1)
    return false;
  const std::vector<LowOp> &Ops = Blocks.front().Ops;
  if (Ops.size() != 2 || Ops[0].Opcode != NdOp::INDIR_CALL ||
      Ops[0].NumInputs != 1 || Ops[1].Opcode != NdOp::RETURN)
    return false;
  // A constant input to an indirect transfer names the slot it loads from.
  const NdVar &Slot = Ops[0].Inputs[0];
  return Slot.isConst() && Slot.Size == Img.getPointerSize() &&
         (Img.hasRuntimeCallablePointerSlotAt(
              Slot.Offset, RuntimeCallablePointerSlotKind::GuardCFDispatch) ||
          Img.hasRuntimeCallablePointerSlotAt(
              Slot.Offset, RuntimeCallablePointerSlotKind::GuardXFGDispatch));
}

// The register solver already visits omitted callees, including ones
// whose stack bounds mean no later MedIR body is needed. Keep just the
// transfer, not a second lift or a copy of the instructions. A Win64
// wrapper can swap arguments through RAX, and a dword move only forwards
// the low four bytes even though it writes the whole register.
Win64ArgumentTransfer argumentTransfer(const BinaryImage &Img,
                                       const CallRegisterBodyView &Body) {
  if (Img.Arch != Arch::X64 || Img.abiFormat() != BinaryFormat::COFF ||
      Img.IsRelocatable || Body.Blocks.size() != 1 ||
      !lowBlocksShowEveryEntry(Body))
    return {};
  const auto &B = Body.Blocks.front();
  if (!B.ExceptionalSuccs.empty() || !B.Succs.empty() || !B.Preds.empty() ||
      B.Ops.empty() || B.Ops.back().Opcode != NdOp::RETURN)
    return {};
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Args = TRI.Win64ParamRegs;
  using Input = Win64ArgumentTransfer::Input;
  std::array<Input, kX64VectorFamilyBase> Registers{};
  Win64ArgumentTransfer Result;
  for (unsigned I = 0; I < Args.size(); ++I)
    Registers[Args[I] / 8] = {static_cast<uint8_t>(I), 8};
  const auto Word = [&](const NdVar &V) {
    return V.isReg() && V.Offset % 8 == 0 && V.Offset / 8 < Registers.size() &&
           (V.Size == 4 || V.Size == 8);
  };
  for (const auto &Op : llvm::ArrayRef(B.Ops).drop_back()) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      if (Result.Target != InvalidVA || Op.NumInputs != 1 ||
          !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 8)
        return {};
      Result.Target = Op.Inputs[0].Offset;
      Result.ThroughSlot = Op.Opcode == NdOp::INDIR_CALL;
      for (unsigned I = 0; I < Args.size(); ++I)
        Result.Arguments[I] = Registers[Args[I] / 8];
      continue;
    }
    const auto &Out = Op.Output;
    // Shadow-space reservation/release also writes flags and temporaries.
    // None may observe an argument or feed a forwarded register.
    if (Out.isTemp() || (Out.isReg() && TRI.isFlag(Out.Offset, Out.Size))) {
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].isReg() && !TRI.isStackPointer(Op.Inputs[I].Offset))
          return {};
      continue;
    }
    if (!Word(Out))
      return {};
    if (TRI.isStackPointer(Out.Offset) && Op.NumInputs == 2 &&
        (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
        Op.Inputs[0] == Out && Op.Inputs[1].isConst())
      continue;
    if (Result.Target != InvalidVA || Op.NumInputs != 1 ||
        (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT))
      return {};
    const auto &In = Op.Inputs[0];
    if (!In.isConst() && !Word(In))
      return {};
    auto &Value = Registers[Out.Offset / 8];
    Value = In.isConst() ? Input{} : Registers[In.Offset / 8];
    Value.Bytes = std::min<unsigned>(Value.Bytes, std::min(In.Size, Out.Size));
  }
  return Result;
}

using DeclaredCallArguments =
    std::variant<FixedIntegerCallArguments, FloatingCallArguments>;

std::optional<DeclaredCallArguments>
declaredCallArguments(const FunctionSym &Function, const BinaryImage &Image,
                      const DebugContext *Debug) {
  // MIPS keeps integer-only signatures in its scalar descriptor too.
  if (!isMIPS(Image.Arch))
    if (auto Integer = libc::fixedIntegerCallArguments(
            Function, Image.Arch, Image.abiFormat(), Debug))
      return std::move(*Integer);
  if (auto Floating = libc::floatingCallArguments(
          Function, Image.Arch, Image.abiFormat(), Debug,
          isMIPS(Image.Arch) ? Image.instructionModeAt(Function.Addr)
                                   .value_or(InstructionMode::Default)
                             : InstructionMode::Default))
    return std::move(*Floating);
  return std::nullopt;
}

/// The registers a function returns \p Result in, and how many bytes of
/// each.  One too wide for a register, which compilers return in different
/// ones, has all of them, and so has a record, whose members decide.
GPRReadWidths resultRegisterBytes(const NdType &Result,
                                  const BinaryImage &Image) {
  const TargetRegInfo &TRI = getTargetRegInfo(Image.Arch);
  GPRReadWidths Bytes{};
  const auto Holds = [&](uint64_t Register, uint16_t Size) {
    if (const auto Family = registerFamilyOf(Image.Arch, Register);
        Family && Family->first < Bytes.size())
      Bytes[Family->first] = static_cast<uint8_t>(Size);
  };
  if (Result.Kind == NdTypeKind::Void)
    return Bytes;
  const bool Word = Result.Size <= TRI.PointerSize;
  if (Word && Result.Kind == NdTypeKind::Float) {
    Holds(TRI.FPReturnReg, static_cast<uint16_t>(Result.Size));
  } else if (Word && (Result.Kind == NdTypeKind::Int ||
                      Result.Kind == NdTypeKind::Ptr || Result.IsEnum)) {
    Holds(TRI.IntReturnReg, TRI.PointerSize);
  } else {
    for (const uint64_t Register : {TRI.IntReturnReg, TRI.IntReturnReg2})
      Holds(Register, TRI.PointerSize);
    for (const uint64_t Register : TRI.FPReturnRegs)
      Holds(Register, kX64VectorFamilyBytes);
  }
  return Bytes;
}

/// The arguments of the libc imports that \p Funcs and the callees
/// \p Effects summarizes call: the registers each reads, and with \p
/// StackArguments the argument positions its stack arguments imply.
struct ImportPrototypeArguments {
  std::map<va_t, GPRReadWidths> Reads;
  std::map<va_t, int> StackArgs;
  /// The variadic routines among them, whose StackArgs counts only the fixed
  /// parameters: a call may pass any number of stack arguments after those.
  std::set<va_t> VariadicStackArgs;
  /// The bytes of the scalar float each routine returns, where it does.
  std::map<va_t, uint16_t> FloatReturns;
  /// What the prototypes of the image's own exported routines that \p
  /// Effects summarizes declare: their callers pass at least these, which
  /// join what each body reads itself.
  std::map<va_t, GPRReadWidths> DeclaredReads;
  std::map<va_t, int> DeclaredStackArgs;
  /// What debug information or the user states of the functions \p Effects
  /// summarizes, as solveCallRegisterEffects takes it.
  std::map<va_t, StatedCallRegisters> Stated;
  /// Where every argument is on the stack (i386), the StackArgs a typed
  /// prototype counts slot by slot, unlike the arity tables, which count a
  /// LONGLONG as one argument.
  std::set<va_t> StackSlots;
  /// The bytes of those slots a stdcall routine pops as it returns.
  std::map<va_t, int> StackPops;
  /// The integer arguments each import's prototype counts, where the setup
  /// of each call gives it its arguments (Windows on ARM64).
  std::map<va_t, int> Counts;
  std::map<va_t, FloatingCallArguments> FloatingArguments;
  std::map<va_t, FixedIntegerCallArguments> IntegerArguments;
  std::map<va_t, std::vector<uint16_t>> VariadicArguments;
  /// The imports whose integer arguments a user declaration or header record
  /// layout specifies, overriding the parameter counts in the arity tables.
  std::set<va_t> PrototypeDeclared;
  /// The explicitly user-declared subset, for source-binding precedence.
  std::set<va_t> UserDeclared;
};

/// The arguments of the libc imports that \p Funcs and the callees
/// \p Effects summarizes call, keyed by the address each call names its
/// import by: an executable stub or a slot the loader binds, listed in the
/// import directory or not (importCalleeName).  A stub lifted as a function
/// is keyed too.  A call in a function whose own summary is incomplete still
/// passes its import's parameters.  Only a routine with a fixed prototype is
/// listed: the one the user declares (userPrototype), where it takes only
/// integer arguments, which decides over the tables (PrototypeDeclared); else
/// one of the image format's own runtime (LibCPrototype, such as the Windows C
/// runtime's `_initterm`), else one the arity tables give (LibCNames.h), by the
/// exact name where the import entry is the C name, else one the program's
/// types declare (\p Dbg's resolvePrototypeABI), as the Windows kernel's
/// headers declare the routines a driver imports.  A routine the image exports
/// whose name binds a prototype (\p Dbg's resolveFunction) is listed too: where
/// \p Effects summarizes its body, in DeclaredReads and DeclaredStackArgs,
/// which join what the body reads, otherwise as an import is. Each integer
/// register argument is read pointer-wide.  A floating argument is listed only
/// under System V, which passes it in the next vector register at its width,
/// and only when every argument has a register. The arguments past the
/// registers are on the stack, which only a convention that summarizes stack
/// arguments (\p StackArguments) counts; elsewhere such a routine is not
/// listed. Without \p RegisterArguments an import takes every argument on the
/// stack. A call to one of \p DispatchThunks, where given, calls its target
/// register.
ImportPrototypeArguments importPrototypeArguments(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    const LocalRegisterEffectRefs &Effects, bool StackArguments,
    const DebugContext *Dbg, bool RegisterArguments = true,
    const std::map<va_t, PointerVariableCallee> *PointerCallees = nullptr,
    const std::vector<va_t> *ExportStarts = nullptr,
    const std::vector<va_t> *AlsoClassify = nullptr,
    const std::set<va_t> *DispatchThunks = nullptr) {
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const llvm::ArrayRef<uint64_t> Registers =
      RegisterArguments
          ? llvm::ArrayRef<uint64_t>(
                TRI.integerArgumentLayout(Img.abiFormat()).Registers)
          : llvm::ArrayRef<uint64_t>();
  const CallArgumentConvention *Convention =
      callArgumentConvention(Img.Arch, Img.abiFormat());
  const bool VectorArguments = RegisterArguments && Img.Arch == Arch::X64 &&
                               Convention &&
                               !Convention->PositionalArgumentSlots;
  // A positional convention passes argument K in slot K's integer or vector
  // register by its class.
  const bool SlotVectors = RegisterArguments && Img.Arch == Arch::X64 &&
                           Convention && Convention->PositionalArgumentSlots &&
                           Convention->VectorArgumentsFromCalleeSummary;
  // The integer arguments of a routine, the widths of its floating ones,
  // which take vector registers, and each argument's floating width in
  // order (0 for an integer one).
  struct Arguments {
    int Integers = 0;
    /// A record may use stack slots while leaving integer registers free.
    std::optional<int> Registers;
    std::vector<uint8_t> Floats;
    std::vector<uint8_t> Order;
    /// The bytes each integer argument declares, in order, where a
    /// prototype gives them.
    std::vector<uint8_t> IntegerBytes;
    /// Integers counts the stack slots every argument fills.
    bool Slots = false;
    /// The routine pops its stack arguments (stdcall).
    bool CalleePops = false;
    /// Integers counts a variadic routine's fixed parameters, which a call
    /// may follow with any number of arguments.
    bool Variadic = false;
  };
  // The prototype the program's types declare for a routine of another
  // module.  A positional convention passes a record by value in an integer
  // register or by its address there; another convention's rules for one
  // are not read here.
  auto Declared = [&](const std::string &Name) -> std::optional<FunctionSym> {
    if (!Dbg)
      return std::nullopt;
    return Dbg->resolvePrototypeABI(
        cNameOfStatedName(Name, Img.Format, Img.Arch));
  };
  auto SignatureArguments =
      [&](const FunctionSym &Function) -> std::optional<Arguments> {
    if (Function.IsVariadic)
      return std::nullopt;
    const bool Positional = Convention && Convention->PositionalArgumentSlots;
    // Where every argument is on the stack (i386), fastcall and thiscall
    // pass leading ones in registers, which these positions do not describe.
    if (!RegisterArguments && (Function.CallConv == DebugCallConv::Fastcall ||
                               Function.CallConv == DebugCallConv::Thiscall))
      return std::nullopt;
    Arguments Result;
    Result.CalleePops = !RegisterArguments &&
                        Function.CallConv == DebugCallConv::Stdcall &&
                        !Function.Params.empty();
    for (const auto &[ParamName, Type] : Function.Params) {
      (void)ParamName;
      if (!Type)
        return std::nullopt;
      // On the stack an argument takes the slots it fills, a record's by
      // value too: a LONGLONG, a double and a POINT take two on i386.
      if (!RegisterArguments) {
        if (!Type->Size ||
            (Type->Kind != NdTypeKind::Int && Type->Kind != NdTypeKind::Ptr &&
             Type->Kind != NdTypeKind::Float &&
             Type->Kind != NdTypeKind::Struct))
          return std::nullopt;
        Result.Integers += static_cast<int>((Type->Size + TRI.PointerSize - 1) /
                                            TRI.PointerSize);
        Result.Order.push_back(0);
        Result.IntegerBytes.push_back(static_cast<uint8_t>(TRI.PointerSize));
        Result.Slots = true;
        continue;
      }
      if (Type->Kind == NdTypeKind::Float &&
          (Type->Size == sizeof(float) || Type->Size == sizeof(double))) {
        Result.Floats.push_back(static_cast<uint8_t>(Type->Size));
        Result.Order.push_back(Result.Floats.back());
        continue;
      }
      // An enumeration passes as the integer it is.
      const bool Integer = Type->Kind == NdTypeKind::Int ||
                           (Type->Kind == NdTypeKind::Struct && Type->IsEnum);
      if (!Integer && Type->Kind != NdTypeKind::Ptr &&
          (Type->Kind != NdTypeKind::Struct || !Positional))
        return std::nullopt;
      // An integer wider than a register takes more than one, an ARM pair's
      // aligned, which these positions do not describe.
      if (Integer && Type->Size > TRI.PointerSize)
        return std::nullopt;
      ++Result.Integers;
      Result.Order.push_back(0);
      // A record takes its whole slot, by value or by its address.
      Result.IntegerBytes.push_back(static_cast<uint8_t>(
          Integer && Type->Size && Type->Size < TRI.PointerSize
              ? Type->Size
              : TRI.PointerSize));
    }
    return Result;
  };
  // The prototype the user declares for a routine of another module, where
  // it takes only integer arguments: the user may declare a routine of a C
  // library's name that a library of the program's own exports.
  auto UserArguments = [&](const std::optional<FunctionSym> &Function)
      -> std::optional<Arguments> {
    if (!Function || !isUserFunctionDeclaration(*Function))
      return std::nullopt;
    std::optional<Arguments> Result = SignatureArguments(*Function);
    if (Result && !Result->Floats.empty())
      return std::nullopt;
    return Result;
  };
  // Whether an export names \p Addr; ExportStarts, where given, lists the
  // address of every export.
  auto Exported = [&](va_t Addr) {
    return ExportStarts ? std::binary_search(ExportStarts->begin(),
                                             ExportStarts->end(), Addr)
                        : Img.findExportAt(Addr) != nullptr;
  };
  // A runtime's own prototype names its routine exactly, where stripping
  // leading underscores for the arity tables could reach another runtime's.
  auto RoutineArguments = [&](const std::string &Name,
                              const std::optional<FunctionSym> &Function)
      -> std::optional<Arguments> {
    if (const libc::LibCPrototype *Prototype =
            libc::libcPrototype(Name, Img.abiFormat())) {
      if (Prototype->Variadic)
        return std::nullopt;
      Arguments Result;
      for (const std::string_view Type :
           llvm::ArrayRef(Prototype->Params.data(), Prototype->ParamCount)) {
        if (!libc::isFloatingType(Type)) {
          ++Result.Integers;
          Result.Order.push_back(0);
          continue;
        }
        if (Type != "float" && Type != "double")
          return std::nullopt;
        Result.Floats.push_back(Type == "float" ? sizeof(float)
                                                : sizeof(double));
        Result.Order.push_back(Result.Floats.back());
      }
      // A Windows API routine pops what it takes, one word for each parameter
      // where each fills one.  Without that the stack pointer after it is
      // wrong, and what a frame without EBP reads through it.
      if (!RegisterArguments && libc::i386WinapiStackBytes(*Prototype)) {
        Result.Slots = true;
        Result.CalleePops = true;
      }
      return Result;
    }
    // A PE import entry is the C name: MSVC's `_pipe(fds, size, mode)` is
    // not POSIX `pipe(fds)`, which stripping its underscore would reach.
    const auto Arity =
        importNamesAreCNames(Img.Format)
            ? libc::libcArity(Name, libc::libcVariantOf(Img), TRI.PointerSize)
            : libc::libcArityForSymbol(Name, libc::libcVariantOf(Img),
                                       TRI.PointerSize);
    if (!Arity || Arity->IntArgs < 0) {
      if (Function)
        if (std::optional<Arguments> Declared = SignatureArguments(*Function))
          return Declared;
      // A variadic routine reads its fixed parameters, integers all, where
      // its variadic arguments follow them in the argument registers
      // (`open(path, flags, ...)`): a caller passing one on untouched passes
      // it as its own parameter. The tables name it by its C name, which a
      // Mach-O import spells with one more underscore (`_fcntl`, which Go's
      // libc trampolines jump to).
      const std::string CName =
          importNamesAreCNames(Img.Format)
              ? Name
              : cNameOfSymbol(Name, Img.Format, Img.Arch).str();
      if (!Convention || !Convention->VariadicImportArgumentsInRegisters ||
          !libc::isKnownFunction(CName))
        return std::nullopt;
      const unsigned Fixed =
          libc::varArgFixedCount(CName, libc::libcVariantOf(Img));
      if (!Fixed)
        return std::nullopt;
      Arguments Result;
      Result.Integers = static_cast<int>(Fixed);
      Result.Order.assign(Fixed, 0);
      Result.Variadic = true;
      return Result;
    }
    Arguments Result;
    Result.Integers = Arity->IntArgs;
    // Publish physical positions before the incoming-register save pass.
    // A stack word passed to fma may be an untouched incoming register.
    if (const int Words = libc::aapcs32FloatingArgumentWords(*Arity);
        Words && Convention && Convention->ExternalFloatsInCoreRegisters &&
        Convention->ExternalFloatsInCoreRegisters(Img)) {
      Result.Integers += Words;
      Result.Order.assign(Result.Integers, 0);
      return Result;
    }
    Result.Floats.assign(Arity->FpArgs,
                         Arity->FpIsFloat ? sizeof(float) : sizeof(double));
    // The tables list the integer arguments first unless FpFirst.
    const std::vector<uint8_t> Integers(Arity->IntArgs, 0);
    Result.Order = Arity->FpFirst ? Result.Floats : Integers;
    const std::vector<uint8_t> &Rest =
        Arity->FpFirst ? Integers : Result.Floats;
    Result.Order.insert(Result.Order.end(), Rest.begin(), Rest.end());
    return Result;
  };
  // Where every argument is on the stack (i386 Windows), the thunk an import
  // library links for a stdcall routine, and its import slot, spell the
  // bytes the routine pops (`_NlsValidateLocale@8`): its arguments, slot by
  // slot, where no declaration gives them.
  std::map<va_t, unsigned> DecoratedBytes;
  if (!RegisterArguments)
    for (const Symbol &Sym : Img.Symbols)
      if (const std::optional<unsigned> Bytes =
              stdcallArgumentBytes(Sym.Name, Img.abiFormat(), Img.Arch);
          Bytes && *Bytes % TRI.PointerSize == 0)
        DecoratedBytes.try_emplace(Sym.Addr, *Bytes);
  // What the declaration of a variadic function of this image states: its
  // calls pass the arguments before the variable ones as it declares them, and
  // each what it sets past them.
  auto StatedVariadic =
      [&](const FunctionSym &Function) -> std::optional<StatedCallRegisters> {
    if (!Convention || !Convention->VariadicFromSummary)
      return std::nullopt;
    const auto Named =
        libc::variadicCallArguments(Function, Img.Arch, Img.abiFormat());
    if (!Named)
      return std::nullopt;
    StatedCallRegisters Known;
    Known.Results = resultRegisterBytes(*Function.ReturnType, Img);
    Known.VariadicFrom = static_cast<int>(Named->size());
    for (size_t K = 0; K < Registers.size(); ++K)
      if (const auto Family = gprFamilyOf(Img.Arch, Registers[K])) {
        if (K < Named->size())
          Known.Parameters[*Family] = static_cast<uint8_t>((*Named)[K]);
        else
          Known.Variable |= GPRFamilyMask(1) << *Family;
      }
    return Known;
  };
  auto DecoratedArguments = [&](va_t Addr) -> std::optional<Arguments> {
    const auto It = DecoratedBytes.find(Addr);
    if (It == DecoratedBytes.end())
      return std::nullopt;
    Arguments Result;
    Result.Integers = static_cast<int>(It->second / TRI.PointerSize);
    Result.Order.assign(static_cast<size_t>(Result.Integers), 0);
    Result.IntegerBytes.assign(static_cast<size_t>(Result.Integers),
                               static_cast<uint8_t>(TRI.PointerSize));
    Result.Slots = true;
    Result.CalleePops = true;
    return Result;
  };
  // The floating type the routine returns, by the same declarations.
  auto RoutineFloatReturn =
      [&](const std::string &Name,
          const std::optional<FunctionSym> &Function) -> uint16_t {
    if (const libc::LibCPrototype *Prototype =
            libc::libcPrototype(Name, Img.Format))
      return libc::floatReturnBytes(*Prototype);
    const auto Arity =
        importNamesAreCNames(Img.Format)
            ? libc::libcArity(Name, libc::libcVariantOf(Img), TRI.PointerSize)
            : libc::libcArityForSymbol(Name, libc::libcVariantOf(Img),
                                       TRI.PointerSize);
    if (Arity)
      return libc::floatReturnBytes(*Arity);
    if (Function && Function->ReturnType &&
        Function->ReturnType->Kind == NdTypeKind::Float &&
        (Function->ReturnType->Size == sizeof(float) ||
         Function->ReturnType->Size == sizeof(double)))
      return Function->ReturnType->Size;
    return 0;
  };
  ImportPrototypeArguments Result;
  std::set<va_t> Seen;
  std::optional<ExecutableCodeOwnerIndex> MIPS16Owners;
  auto Classify = [&](va_t Addr) {
    if (!Seen.insert(Addr).second)
      return;
    if (Dbg && isMIPS(Img.Arch) && !isMIPS64(Img.Arch) && Img.MIPS &&
        Img.MIPS->HasMIPS16 &&
        Img.instructionModeAt(Addr) == InstructionMode::MIPSClassic) {
      if (!MIPS16Owners)
        MIPS16Owners.emplace(Img);
      if (auto Adapter = pipeline_detail::proveMIPS16EntryAdapter(
              Img, Addr, *Dbg, &*MIPS16Owners)) {
        // The classic entry keeps its own physical parameter transport. The
        // compressed body is a separate callee even though both implement one
        // logical declaration; no machine target or symbol is rewritten here.
        Result.FloatingArguments.emplace(Addr,
                                         std::move(Adapter->EntryArguments));
        Result.FloatingArguments.try_emplace(Adapter->Body,
                                             std::move(Adapter->BodyArguments));
        Result.PrototypeDeclared.insert(Addr);
        Result.PrototypeDeclared.insert(Adapter->Body);
        if (Adapter->UserDeclared) {
          Result.UserDeclared.insert(Addr);
          Result.UserDeclared.insert(Adapter->Body);
        }
        return;
      }
    }
    std::string Name = importCalleeName(Img, Addr);
    // A function-pointer variable another module's routine starts at takes
    // that routine's arguments, keyed by the variable's address.
    if (Name.empty() && PointerCallees)
      if (const auto Callee = PointerCallees->find(Addr);
          Callee != PointerCallees->end())
        Name = Callee->second.ImportName;
    std::optional<Arguments> Routine;
    // The summary of an exported routine's own body joins its prototype.
    bool Joins = false;
    // The result registers of one whose calls debug information or the user
    // states.
    std::optional<GPRReadWidths> StatedResults;
    bool PrototypeOwnsArguments = false;
    bool UserDeclared = false;
    if (!Name.empty()) {
      // Every adapter reads this same declaration. Convert its type graph
      // once, including a missing declaration, before classifying its parts.
      std::optional<FunctionSym> Function = Declared(Name);
      // MIPS needs the scalar widths before assigning physical arguments
      // and proving which result bytes a subsequent spill can preserve.
      if (!Function && isMIPS(Img.Arch) && Img.isELF())
        Function =
            libc::gnuImportPrototype(Name, libc::libcVariantOf(Img), Img.Arch);
      if (!Function)
        Function =
            libc::runtimeVariadicPrototype(Name, Img.Arch, Img.abiFormat());
      // A C library routine of floating arguments no header declares here,
      // as an MSVC image's UCRT math is: its arity table types them.  Its
      // calls passed `log` and `exp` no argument, the double in XMM0 being
      // no integer register a Win64 call takes positionally.
      if (!Function)
        Function = libc::arityFloatPrototype(Name, libc::libcVariantOf(Img),
                                             TRI.PointerSize);
      // A routine of the C library's prototype table no header declares
      // here, with a parameter wider than an argument word, which its count
      // alone cannot place: the table's types.  Counted a word each,
      // `__stdio_common_vfprintf`'s 64-bit options were two arguments, on
      // ARM32 (which no Windows header library covers) and x86 alike.
      // A headerless WINAPI call also needs the fixed contract before
      // SSA: the same imported pointer can survive a preceding call in a
      // nonvolatile register. A count alone does not bind that target.
      if (!Function)
        if (std::optional<FunctionSym> Table =
                libc::tablePrototype(Name, Img.abiFormat(), Img.Arch);
            Table && (libc::libcPrototype(Name, Img.abiFormat())->Winapi ||
                      llvm::any_of(Table->Params, [&](const auto &Param) {
                        return Param.second->Size > TRI.PointerSize;
                      })))
          Function = std::move(Table);
      // The base AAPCS returns a routine's floating value in the integer
      // registers the call already writes: the floating bank holds none of it.
      const bool ReturnsInCoreRegisters =
          Convention && Convention->ExternalFloatsInCoreRegisters &&
          Convention->ExternalFloatsInCoreRegisters(Img);
      if (const uint16_t Bytes = RoutineFloatReturn(Name, Function);
          Bytes && !ReturnsInCoreRegisters)
        Result.FloatReturns[Addr] = Bytes;
      // Bind a complete fixed declaration before SSA, including stack values
      // written in predecessor blocks. Counts alone cannot retain those uses.
      if (Convention && Convention->ImportArgumentsFromPrototype)
        if (Function)
          if (auto Integer = libc::fixedIntegerCallArguments(
                  *Function, Img.Arch, Img.abiFormat())) {
            Result.IntegerArguments.emplace(Addr, std::move(*Integer));
            Result.PrototypeDeclared.insert(Addr);
            if (isUserFunctionDeclaration(*Function))
              Result.UserDeclared.insert(Addr);
          }
      Routine = UserArguments(Function);
      UserDeclared = Routine.has_value();
      PrototypeOwnsArguments = Routine.has_value();
      // A variadic declaration supplies a minimum prefix, never an exact
      // arity. A selected declaration keeps precedence over a runtime table.
      if (!Routine)
        if (Function)
          if (auto Prefix = libc::variadicCallArguments(*Function, Img.Arch,
                                                        Img.abiFormat())) {
            GPRReadWidths Widths{};
            for (size_t I = 0; I < Prefix->size() && I < Registers.size(); ++I)
              if (const auto Family = gprFamilyOf(Img.Arch, Registers[I]))
                Widths[*Family] = (*Prefix)[I];
            Result.Reads.emplace(Addr, Widths);
            if (StackArguments && Prefix->size() > Registers.size())
              Result.StackArgs.emplace(Addr, Prefix->size());
            Result.VariadicStackArgs.insert(Addr);
            Result.VariadicArguments.emplace(Addr, std::move(*Prefix));
            if (isUserFunctionDeclaration(*Function)) {
              Result.PrototypeDeclared.insert(Addr);
              Result.UserDeclared.insert(Addr);
            }
            return;
          }
      // A complete fixed FP header signature gives the SSA call its physical
      // register operands even when the caller only forwards them untouched.
      // Do not encode ARM64 registers in the x64 GPR family summaries below.
      if (!Routine && Convention &&
          (Convention->ArgumentsFromCallSetup ||
           Convention->RegisterArgumentsFromCalleeSummary))
        if (Function)
          if (auto Floating = libc::floatingCallArguments(
                  *Function, Img.Arch, Img.abiFormat(), nullptr,
                  isMIPS(Img.Arch) ? Img.instructionModeAt(Addr).value_or(
                                         InstructionMode::Default)
                                   : InstructionMode::Default)) {
            // On MIPS a scalar layout also covers all-GPR calls. It owns
            // the result kind and width as well as the argument locations.
            // Binding the argument-only contract first would hide that
            // result, or bind both contracts for a call with no arguments.
            if (isMIPS(Img.Arch))
              Result.IntegerArguments.erase(Addr);
            Result.FloatingArguments.emplace(Addr, std::move(*Floating));
            Result.PrototypeDeclared.insert(Addr);
            if (isUserFunctionDeclaration(*Function))
              Result.UserDeclared.insert(Addr);
            if (Convention->ArgumentsFromCallSetup &&
                !Convention->RegparmOnlyForInternalCalls)
              return;
          }
      // Header arity is a count of source parameters. A record's pieces take
      // the target ABI's registers or stack positions before those tables.
      if (!Routine)
        if (Function)
          if (const auto Layout = libc::recordCallArguments(
                  *Function, Img.Arch, Img.abiFormat(),
                  libc::libcVariantOf(Img))) {
            Arguments Record;
            Record.Integers = static_cast<int>(Layout->Positions);
            Record.Registers = static_cast<int>(Layout->Registers);
            Record.Order.assign(Layout->Positions, 0);
            Record.Slots = !RegisterArguments;
            Record.CalleePops = !RegisterArguments &&
                                Function->CallConv == DebugCallConv::Stdcall;
            Routine = std::move(Record);
            PrototypeOwnsArguments = true;
          }
      // A platform integer default must not compete with a typed floating
      // layout or turn an explicitly declared variadic prefix into a ceiling.
      if (Convention && Convention->PrototypeIntegerArguments &&
          !Result.PrototypeDeclared.count(Addr) && !PrototypeOwnsArguments)
        if (auto Integer = Convention->PrototypeIntegerArguments(Name))
          Result.IntegerArguments.emplace(Addr, std::move(*Integer));
      if (!Routine)
        Routine = RoutineArguments(Name, Function);
      if (!Routine)
        Routine = DecoratedArguments(Addr);
    } else {
      // Both scalar and floating calls use the same exact native declaration.
      // An internal call needs an authenticated native signature or a
      // declaration explicitly bound to this address.
      if (!Dbg)
        return;
      const auto DeclaredAt = [&](va_t Entry) -> std::optional<FunctionSym> {
        if (auto Stated = Dbg->resolveCallSignature(Entry))
          return Stated;
        const auto BoundEntries = Dbg->boundFunctionEntries();
        if (!Exported(Entry) && !Dbg->hasAuthenticatedFunctionSignatures() &&
            !std::binary_search(BoundEntries.begin(), BoundEntries.end(),
                                Entry))
          return std::nullopt;
        return Dbg->resolveFunction(Entry);
      };
      // One that only jumps on, as an incremental linker's thunk does, is
      // called as the function it reaches.
      va_t Callee = Addr;
      std::optional<FunctionSym> Function = DeclaredAt(Callee);
      if (!Function)
        if (Callee = forwardedEntry(Img, Addr); Callee != Addr)
          Function = DeclaredAt(Callee);
      if (!Function)
        return;
      if (Function->Addr == Callee && Effects.count(Addr))
        if (const auto Known = StatedVariadic(*Function)) {
          Result.Stated[Addr] = *Known;
          return;
        }
      if (Function->Addr == Callee && Convention &&
          Convention->ImportArgumentsFromPrototype) {
        if (auto Arguments = declaredCallArguments(*Function, Img, Dbg)) {
          if (auto *Integer =
                  std::get_if<FixedIntegerCallArguments>(&*Arguments))
            Result.IntegerArguments.emplace(Addr, std::move(*Integer));
          else {
            auto *Floating = std::get_if<FloatingCallArguments>(&*Arguments);
            if (Floating->ReturnKind == NdTypeKind::Float)
              Result.FloatReturns[Addr] = Floating->ReturnBytes;
            Result.FloatingArguments.emplace(Addr, std::move(*Floating));
          }
          PrototypeOwnsArguments = true;
        }
        if (PrototypeOwnsArguments) {
          Result.PrototypeDeclared.insert(Addr);
          if (isUserFunctionDeclaration(*Function))
            Result.UserDeclared.insert(Addr);
          if (RegisterArguments && Img.Arch != Arch::X64)
            return;
          // x64 forwarders read the declared registers too. i386 also needs
          // its physical stack-slot count and stdcall cleanup.
          Routine = SignatureArguments(*Function);
          Joins = RegisterArguments && Effects.count(Addr) != 0;
          if (Function->ReturnType)
            StatedResults = resultRegisterBytes(*Function->ReturnType, Img);
        }
      }
      if (!PrototypeOwnsArguments) {
        if (!RegisterArguments || !Exported(Callee) ||
            Function->PrototypeLibrary.empty())
          return;
        Routine = SignatureArguments(*Function);
        if (!Routine)
          return;
        Joins = Effects.count(Addr) != 0;
        PrototypeOwnsArguments = true;
      }
    }
    if (Routine && !Routine->Floats.empty() && !SlotVectors &&
        (!VectorArguments ||
         Routine->Floats.size() > kX64VectorArgumentFamilies ||
         Routine->Integers > static_cast<int>(Registers.size())))
      return;
    // Positions take every argument in a positional convention, else the
    // integer ones.
    const std::optional<int> Count =
        !Routine      ? std::nullopt
        : SlotVectors ? std::optional<int>(Routine->Order.size())
                      : std::optional<int>(Routine->Integers);
    const int InRegisters =
        Routine && Routine->Registers
            ? *Routine->Registers
            : std::min(Count.value_or(0), static_cast<int>(Registers.size()));
    if (!Count || (*Count > InRegisters && !StackArguments))
      return;
    // Setup-only conventions currently publish one dense count. A signature
    // whose register padding needs a separate count cannot use that channel.
    if (Convention && Convention->ArgumentsFromCallSetup &&
        Routine->Registers &&
        InRegisters != std::min(*Count, static_cast<int>(Registers.size())))
      return;
    GPRReadWidths Widths{};
    // An import's integer arguments are read pointer-wide; an exported
    // routine's body reads what its prototype declares, which joins its own
    // reads: a BOOLEAN's caller may set only its low byte.
    size_t Integer = 0;
    for (int K = 0; K < InRegisters; ++K) {
      if (SlotVectors && Routine->Order[K]) {
        Widths[kX64VectorFamilyBase + K] = Routine->Order[K];
        continue;
      }
      const uint8_t Bytes = Joins && Integer < Routine->IntegerBytes.size()
                                ? Routine->IntegerBytes[Integer]
                                : static_cast<uint8_t>(TRI.PointerSize);
      ++Integer;
      if (const auto Family = gprFamilyOf(Img.Arch, Registers[K]))
        Widths[*Family] = Bytes;
    }
    if (!SlotVectors)
      for (size_t K = 0; K < Routine->Floats.size(); ++K)
        Widths[kX64VectorFamilyBase + K] = Routine->Floats[K];
    if (Joins && StatedResults)
      Result.Stated[Addr] = {Widths, *StatedResults};
    else
      (Joins ? Result.DeclaredReads : Result.Reads)[Addr] = Widths;
    // Counted as positions, the registers' included, as the stack summary
    // counts them (LocalRegisterEffect::StackArgs); 0 for none on the stack.
    if (StackArguments)
      (Joins ? Result.DeclaredStackArgs : Result.StackArgs)[Addr] =
          *Count > InRegisters ? *Count : 0;
    if (Routine->Variadic)
      Result.VariadicStackArgs.insert(Addr);
    if (RegisterArguments && !Name.empty() && Convention &&
        Convention->ArgumentsFromCallSetup && Routine->Floats.empty())
      Result.Counts[Addr] = *Count;
    if (StackArguments && !RegisterArguments && !Joins &&
        (Routine->Slots || Routine->Order.empty())) {
      Result.StackSlots.insert(Addr);
      if (Routine->CalleePops && *Count > 0)
        Result.StackPops[Addr] = *Count * static_cast<int>(TRI.PointerSize);
    }
    if (PrototypeOwnsArguments) {
      Result.PrototypeDeclared.insert(Addr);
      if (UserDeclared)
        Result.UserDeclared.insert(Addr);
    }
  };
  // Whether a call's target is a value the caller computed: an indirect call
  // through one, or a dispatcher call, which MedIR gives its target register.
  bool ComputedTargets = false;
  for (const LowFunc &F : Funcs) {
    if (isMIPS(Img.Arch) && Img.MIPS && Img.MIPS->HasMIPS16)
      Classify(F.Entry);
    for (const LowBlock &Block : F.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const LowOp &Op = Block.Ops[I];
        if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
            Op.NumInputs == 0)
          continue;
        if (Op.Inputs[0].isConst()) {
          Classify(Op.Inputs[0].Offset);
          ComputedTargets |=
              DispatchThunks && DispatchThunks->count(Op.Inputs[0].Offset);
          continue;
        }
        ComputedTargets |= Op.Opcode == NdOp::INDIR_CALL;
        // A register loaded from the slot names the import as the slot does
        // (LowToMed's RegisterCallSlot).
        if (Op.Opcode == NdOp::INDIR_CALL && Op.Inputs[0].isReg())
          if (const std::optional<va_t> Slot =
                  loadedCallSlot(F, Block, I, Op.Inputs[0]))
            Classify(*Slot);
      }
  }
  // An import's declaration belongs to the image, independently of whether
  // the caller loads its IAT word directly or caches that value in its frame.
  // Late target discovery (MedCallTarget.h) must find the same pre-SSA
  // argument contract for any slot such a computed target was loaded from.
  // Without one, no call can observe the imports nothing above names.
  if (ComputedTargets) {
    for (const auto &Import : Img.Imports)
      if (Import.IATAddr)
        Classify(Import.IATAddr);
    for (const auto &[Slot, Name] : Img.ImportPtrSlots)
      Classify(Slot);
  }
  // Addresses no call above names, classified as a call to them would be.
  if (AlsoClassify)
    for (const va_t Addr : *AlsoClassify)
      Classify(Addr);
  for (const auto &[Entry, Effect] : Effects) {
    Classify(Entry);
    for (const RegisterBlock &Block : Effect->Blocks)
      for (const RegisterStep &Step : Block.Steps) {
        if (Step.ImportCallee != InvalidVA)
          Classify(Step.ImportCallee);
        // A callee lifted only for its summary calls through a variable too.
        if (Step.ArgumentsFrom != InvalidVA)
          Classify(Step.ArgumentsFrom);
      }
  }
  return Result;
}

/// What a call through each function-pointer variable of \p PointerCallees
/// passes the arguments of (PipelineResult::CallArgumentSources): another
/// module's routine, keyed by the variable's address, or this image's, by
/// its entry.
std::map<va_t, va_t> callArgumentSourcesOf(
    const BinaryImage &Img,
    const std::map<va_t, PointerVariableCallee> &PointerCallees) {
  std::map<va_t, va_t> Sources;
  for (const auto &[Slot, Callee] : PointerCallees)
    Sources.emplace(Slot, Callee.ImportName.empty() ? Callee.LocalEntry : Slot);
  // A register loaded from an import slot reads the same declared arguments
  // as a call through the slot itself. This proves its ABI, not its target.
  for (const auto &Import : Img.Imports)
    if (Import.IATAddr && !Import.Name.empty())
      Sources.try_emplace(Import.IATAddr, Import.IATAddr);
  return Sources;
}

/// The address of every export of \p Img, sorted and each once.
std::vector<va_t> exportStarts(const BinaryImage &Img) {
  std::vector<va_t> Starts;
  Starts.reserve(Img.Exports.size());
  for (const Export &Exp : Img.Exports)
    Starts.push_back(Exp.Addr);
  llvm::sort(Starts);
  Starts.erase(std::unique(Starts.begin(), Starts.end()), Starts.end());
  return Starts;
}

/// Import counts and native call declarations of \p Img, reused from \p Kept
/// when its image and debug inputs match (PipelineAnalysisCache::ImportCounts).
std::shared_ptr<const ImageImportCounts> imageImportArguments(
    const BinaryImage &Img, const DebugContext *Dbg,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const std::vector<va_t> *ExportStarts,
    std::shared_ptr<const ImageImportCounts> *Kept) {
  std::shared_ptr<const ImageImportCounts> Everywhere =
      Kept && *Kept && (*Kept)->readFrom(Img, Dbg) ? *Kept : nullptr;
  if (!Everywhere) {
    std::vector<va_t> Addresses;
    for (const auto &[Addr, Name] : Img.getImportAddressNames())
      Addresses.push_back(Addr);
    for (const RelocationEntry &Rel : Img.Relocations)
      if (!Rel.SymbolName.empty())
        Addresses.push_back(Rel.Address);
    for (const auto &[Slot, Callee] : PointerCallees)
      Addresses.push_back(Slot);
    for (const Export &Exp : Img.Exports)
      Addresses.push_back(Exp.Addr);
    if (Dbg) {
      const auto BoundEntries = Dbg->boundFunctionEntries();
      Addresses.insert(Addresses.end(), BoundEntries.begin(),
                       BoundEntries.end());
    }
    const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
    // Every export is classified. Keep exact address membership indexed
    // through that pass even when the caller has no symbol inventory.
    std::vector<va_t> LocalExports;
    if (Dbg && !ExportStarts) {
      LocalExports = exportStarts(Img);
      ExportStarts = &LocalExports;
    }
    ImportPrototypeArguments Prototyped =
        importPrototypeArguments(Img, {}, {}, /*StackArguments=*/true, Dbg,
                                 /*RegisterArguments=*/!Convention ||
                                     !Convention->RegparmOnlyForInternalCalls,
                                 &PointerCallees, ExportStarts, &Addresses);
    // Omitted bodies need the same private native declarations as selected
    // bodies. Resolve this image inventory once, in parallel, rather than
    // scanning it or rebuilding type graphs for each selected function.
    if (Dbg && Dbg->hasAuthenticatedFunctionSignatures()) {
      std::vector<va_t> NativeEntries;
      for (const Symbol &Symbol : Img.Symbols)
        if (Symbol.IsFunc && !Symbol.IsBoundaryGuess &&
            !Prototyped.IntegerArguments.count(Symbol.Addr) &&
            !Prototyped.FloatingArguments.count(Symbol.Addr))
          NativeEntries.push_back(Symbol.Addr);
      for (const auto &[Slot, Callee] : PointerCallees)
        if (Callee.ImportName.empty())
          NativeEntries.push_back(Callee.LocalEntry);
      std::sort(NativeEntries.begin(), NativeEntries.end());
      NativeEntries.erase(
          std::unique(NativeEntries.begin(), NativeEntries.end()),
          NativeEntries.end());
      std::vector<std::optional<DeclaredCallArguments>> NativeArguments(
          NativeEntries.size());
      parallelForEach(NativeEntries.size(), [&](auto Claim, size_t Total) {
        for (size_t I; (I = Claim()) < Total;)
          if (const auto Function = Dbg->resolveFunction(NativeEntries[I]);
              Function && Function->Addr == NativeEntries[I])
            NativeArguments[I] = declaredCallArguments(*Function, Img, Dbg);
      });
      for (size_t I = 0; I < NativeEntries.size(); ++I)
        if (auto &Arguments = NativeArguments[I]) {
          if (auto *Integer =
                  std::get_if<FixedIntegerCallArguments>(&*Arguments))
            Prototyped.IntegerArguments.try_emplace(NativeEntries[I],
                                                    std::move(*Integer));
          else
            Prototyped.FloatingArguments.try_emplace(
                NativeEntries[I],
                std::move(std::get<FloatingCallArguments>(*Arguments)));
        }
    }
    Everywhere = std::make_shared<const ImageImportCounts>(ImageImportCounts{
        &Img, Dbg, Img.Imports.data(), Img.Imports.size(),
        Img.Relocations.data(), Img.Relocations.size(), Img.Exports.data(),
        Img.Exports.size(), Img.Symbols.data(), Img.Symbols.size(),
        std::move(Prototyped.Counts), std::move(Prototyped.StackArgs),
        std::move(Prototyped.StackSlots),
        std::move(Prototyped.FloatingArguments),
        std::move(Prototyped.IntegerArguments),
        std::move(Prototyped.VariadicArguments)});
    if (Kept)
      *Kept = Everywhere;
  }
  return Everywhere;
}

/// Omitted callees read the image's declarations, including imports absent
/// from the selection. Warming and demand conversion share that same input.
void setOmittedImportArguments(
    const BinaryImage &Img, const DebugContext *Dbg,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const std::vector<va_t> *ExportStarts,
    std::shared_ptr<const ImageImportCounts> *Kept, PipelineResult &Result) {
  const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
  if (!Convention || !Convention->ImportArgumentsFromPrototype ||
      !Convention->ArgumentsFromCallSetup)
    return;
  const auto Arguments =
      imageImportArguments(Img, Dbg, PointerCallees, ExportStarts, Kept);
  Result.OmittedCalleeVariadicArguments =
      std::shared_ptr<const std::map<va_t, std::vector<uint16_t>>>(
          Arguments, &Arguments->VariadicArguments);
  Result.OmittedCalleeIntegerArguments =
      std::shared_ptr<const std::map<va_t, FixedIntegerCallArguments>>(
          Arguments, &Arguments->IntegerArguments);
  Result.OmittedCalleeFloatingArguments =
      std::shared_ptr<const std::map<va_t, FloatingCallArguments>>(
          Arguments, &Arguments->FloatingArguments);
  if (Convention->RegparmOnlyForInternalCalls) {
    Result.OmittedCalleeStackArgs = std::shared_ptr<const std::map<va_t, int>>(
        Arguments, &Arguments->StackArgs);
    Result.OmittedCalleeStackSlots = std::shared_ptr<const std::set<va_t>>(
        Arguments, &Arguments->StackSlots);
  } else {
    Result.OmittedCalleeArgumentCounts =
        std::shared_ptr<const std::map<va_t, int>>(Arguments,
                                                   &Arguments->Counts);
  }
}

static LocalRegisterEffect summarizeRecoveredCallRegisters(
    const BinaryImage &Img, const CallRegisterBodyView &Body,
    const libc::NoReturnTargetIndex &NoReturnTargets,
    const std::map<va_t, GPRReadWidths> &FixedCallReads,
    const std::map<va_t, va_t> &ArgumentSources,
    const libc::StackProbeIndex &StackProbes, const X86LinuxCalls *LinuxCalls) {
  // Late MedIR target recovery cannot repair a summary that already treated
  // this call as opaque. Demand analysis and cache warmup use the same proof.
  // Only this private summary view changes; lifting retains the original
  // machine operand, especially a captured mutable import.  A body with no
  // such call is summarized in place.
  std::optional<CallRegisterBody> Projection;
  size_t Work = limits::ir::kSourceFrameAnalysisRemaining;
  std::optional<std::map<SourceCallOccurrenceKey, va_t>> ScalarTargets;
  // A relocatable object's call becomes a call to its own routine only
  // where lifting makes it one (LowToMedConverter::convert): through a
  // pointer that is an address of the object's own, never a scalar that
  // equals one, a slot, or a register constant.
  for (size_t B = 0; B < Body.Blocks.size(); ++B) {
    auto Targets =
        resolveLowBlockCallTargets(Body.Blocks[B], Img.Arch, &Work, &Img);
    for (size_t I = 0; !Img.IsRelocatable && I < Body.Blocks[B].Ops.size();
         ++I) {
      // Only the register summary may traverse the linked native paravirt
      // implementation. The mutable paravirt slot stays indirect in the
      // public body. An unverified site still has unknown effects.
      const auto &Op = Body.Blocks[B].Ops[I];
      if (LinuxCalls && Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs == 1 &&
          Op.Inputs[0].isConst()) {
        if (auto It = LinuxCalls->ParavirtSites.find(Op.Addr);
            It != LinuxCalls->ParavirtSites.end() && It->second.calleeSave() &&
            It->second.Slot == Op.Inputs[0].Offset)
          Targets.insert_or_assign(I, MedCallTarget{It->second.Native, false});
      }
      if (const auto &Call = Body.Blocks[B].Ops[I];
          !Targets.count(I) && Call.Opcode == NdOp::INDIR_CALL &&
          Call.NumInputs == 1 && !Call.Inputs[0].isConst()) {
        const auto Site = sourceCallOccurrenceKey(Call);
        if (!Site)
          continue;
        if (!ScalarTargets)
          ScalarTargets = constantRegisterCallTargets(Body);
        if (const auto Found = ScalarTargets->find(*Site);
            Found != ScalarTargets->end())
          Targets.try_emplace(I, MedCallTarget{Found->second, false});
      }
    }
    for (const auto &[Index, Target] : Targets) {
      if (Img.IsRelocatable &&
          (Target.ThroughSlot || !Target.addressesImage(true)))
        continue;
      const auto CodeTarget =
          Target.ThroughSlot ? std::optional<va_t>(Target.Address)
                             : qualifiedMIPSCallTarget(Img, Body.Blocks[B],
                                                       Index, Target.Address);
      if (!CodeTarget)
        continue;
      if (Target.ThroughSlot ? importCalleeName(Img, Target.Address).empty()
                             : !Img.hasExecutableCodeOwnerAt(*CodeTarget))
        continue;
      if (!Projection) {
        Projection.emplace();
        Projection->Blocks.assign(Body.Blocks.begin(), Body.Blocks.end());
        Projection->Complete = Body.Complete;
        Projection->UnsafeIndirectBranches = Body.UnsafeIndirectBranches;
        Projection->HasIndependentRoots = Body.HasIndependentRoots;
      }
      auto &Call = Projection->Blocks[B].Ops[Index];
      // This private view must also expose an import's register reads.
      // A caller forwarding RCX still owns that incoming parameter even
      // when the callable was transported through a frame slot.
      Call.Opcode = Target.ThroughSlot ? NdOp::INDIR_CALL : NdOp::CALL;
      Call.Inputs[0] = NdVar::cst(*CodeTarget, Call.Inputs[0].Size);
    }
  }
  return localRegisterEffect(
      Img, Projection ? CallRegisterBodyView(*Projection) : Body,
      &NoReturnTargets, &FixedCallReads, &ArgumentSources, &StackProbes);
}

/// Bind only complete, register-only SysV signatures. The linked BTF
/// describes source parameters, not all the registers or stack slots a
/// callee happens to read (e.g. in a profiling or tracing prologue).
llvm::Error collectKernelRegisterArguments(
    const BinaryImage &Img, const LocalRegisterEffectRefs &Effects,
    const DebugContext *Dbg, std::map<va_t, GPRReadWidths> &Reads,
    std::map<va_t, int> &Stack,
    std::map<va_t, FixedIntegerCallArguments> &Arguments,
    const ImportPrototypeArguments &Prototypes, PipelineResult &Result) {
  auto Data = linuxKernelTypeBytes(Img);
  if (!Data)
    return Data.takeError();
  if (Data->empty())
    return llvm::Error::success();
  llvm::DenseMap<llvm::StringRef, va_t> ByName;
  llvm::DenseMap<va_t, llvm::StringRef> ByAddress;
  for (const auto &S : Img.Symbols) {
    if (!S.IsFunc || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated ||
        S.Name.empty())
      continue;
    auto [It, New] = ByName.try_emplace(S.Name, S.Addr);
    if (!New && It->second != S.Addr)
      It->second = InvalidVA;
    if (!Effects.count(S.Addr))
      continue;
    auto [At, Unique] = ByAddress.try_emplace(S.Addr, S.Name);
    if (!Unique && At->second != S.Name)
      At->second = {};
  }
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const auto Layout = TRI.integerArgumentLayout(Img.abiFormat());
  std::vector<va_t> Empty;
  auto Error = types::visitBTFIntegerFunctions(
      *Data, TRI.PointerSize,
      [&](llvm::StringRef Name, llvm::ArrayRef<uint16_t> Widths,
          bool Variadic) {
        // A BTF ellipsis is not a complete scalar contract. In particular
        // it cannot substitute for an imported libc variadic declaration.
        // Assembly routines also have zero-parameter placeholders in
        // linked BTF (including aliases of memcpy). Such records are not
        // evidence that a routine takes no machine inputs.
        if (Variadic || Widths.size() > Layout.Registers.size())
          return;
        const auto It = ByName.find(Name);
        if (It == ByName.end() || It->second == InvalidVA)
          return;
        const va_t Entry = It->second;
        if (ByAddress.lookup(Entry) != Name || !Img.isCodeAddress(Entry) ||
            Prototypes.PrototypeDeclared.count(Entry) ||
            (Dbg && Dbg->resolveFunction(Entry)))
          return;
        if (Widths.empty()) {
          if (!Reads.count(Entry))
            Empty.push_back(Entry);
          return;
        }
        GPRReadWidths Inputs{};
        FixedIntegerCallArguments Args;
        for (unsigned I = 0; I < Widths.size(); ++I) {
          const auto Reg = Layout.Registers[I];
          Inputs[Reg / 8] = Widths[I];
          Args.Parameters.push_back(
              {SourceABICarrierKind::IntegerRegister, Reg, 0, Widths[I]});
        }
        Reads.emplace(Entry, Inputs);
        Stack.emplace(Entry, 0);
        Arguments.emplace(Entry, std::move(Args));
        Result.CallPrototypeArguments.insert(Entry);
      });
  if (Error)
    return Error;
  // Ask once for the selected candidates, not once per call. The BTF
  // visitor has already excluded aggregate results (hidden sret pointer).
  if (!Empty.empty() && Img.hasSection(".debug_aranges")) {
    llvm::sort(Empty);
    for (va_t Entry :
         DWARFDebugContext::embeddedParameterlessDefinitions(Img, Empty)) {
      Reads.try_emplace(Entry);
      Stack.try_emplace(Entry, 0);
      Arguments.try_emplace(Entry);
      Result.CallPrototypeArguments.insert(Entry);
    }
  }
  return llvm::Error::success();
}

// A use in the first run of straight-line steps after a call can
// also need a write proof. A read here selects a candidate only: it
// says nothing about whether the callee actually preserves that input.
bool readsI386ScratchAfter(const LocalRegisterEffect &Effect,
                           const RegisterBlock &Block, size_t I) {
  const auto Reads = [](const RegisterStep &S) {
    return S.Reads[x86reg::RCX / 8] || S.Reads[x86reg::RDX / 8];
  };
  if (I + 1 < Block.Steps.size())
    return Reads(Block.Steps[I + 1]);
  if (Block.Succs.size() != 1)
    return false;
  const auto &Next = Effect.Blocks[Block.Succs.front()].Steps;
  return !Next.empty() && Reads(Next.front());
}

// A Linux static call's initial target (including a bare RET) is not
// a preservation contract. This holds whether we lift the trampoline
// for the user or inspect a prospective leaf on demand.
bool mutableI386Trampoline(llvm::StringRef Name) {
  return Name.starts_with("__SCT__");
}

// Use the existing step summaries. Bound work per caller, not per
// selection: unrelated callers must not exhaust another's allowance.
// Deduplicate the actual decodes across the whole selection.
llvm::SmallVector<const Symbol *, 8>
omittedI386Leaves(const BinaryImage &Image,
                  const LocalRegisterEffectRefs &Effects,
                  llvm::DenseSet<va_t> &Discovered) {
  llvm::SmallVector<const Symbol *, 8> Candidates;
  llvm::SmallDenseSet<va_t, 8> Seen;
  const auto Collect = [&](const LocalRegisterEffect &Effect) {
    Seen.clear();
    size_t Remaining = limits::pipeline::kI386RepeatedLeafTargets;
    for (const auto &Block : Effect.Blocks)
      for (auto [I, Step] : llvm::enumerate(Block.Steps)) {
        const auto Entry = Step.Callee;
        if (Entry == InvalidVA || Step.TailCallee || Step.Exits ||
            (Seen.insert(Entry).second &&
             !readsI386ScratchAfter(Effect, Block, I)) ||
            !Discovered.insert(Entry).second)
          continue;
        const auto *S = Image.findSymbolAt(Entry);
        if (!S || !S->IsFunc || S->Origin != NameOrigin::Stated ||
            S->IsBoundaryGuess || !S->Size || mutableI386Trampoline(S->Name) ||
            S->Size > limits::pipeline::kI386RepeatedLeafBytes ||
            !Image.isCodeRange(Entry, S->Size) ||
            Image.functionHasBytePatch(Entry))
          continue;
        Candidates.push_back(S);
        if (!--Remaining)
          return;
      }
  };
  for (const auto &[_, Effect] : Effects)
    Collect(*Effect);
  return Candidates;
}

// Reject calls before building a graph: the normal i386 builder can
// recursively prove stack pops. This cheap screen never grants a fact;
// only the complete graph and the existing write solver do that.
bool mayBeI386Leaf(const BinaryImage &Image, const Symbol &S, Decoder &Dec) {
  const auto *Bytes = Image.readVA(S.Addr, S.Size);
  if (!Bytes)
    return false;
  for (size_t At = 0; At < S.Size;) {
    DecodedInsn I;
    if (!Dec.decodeOneLight(Bytes + At, S.Size - At, S.Addr + At, I) ||
        I.Id == X86_INS_CALL || I.Id == X86_INS_LCALL)
      return false;
    At += I.Size;
  }
  return true;
}

/// With \p ImageSummaries, a run takes those, solved over the whole image,
/// and only collects its own functions' formatted calls.  With \p WholeImage,
/// the solve reads every function of FuncEntries (Result.LowFuncs is empty)
/// and every callee they reach, and classifies every import, as a computed
/// call target may be any. False where a decoder cannot initialize, leaving
/// Result without summaries. With \p CallerCounts,
/// a whole-image solve counts there the functions that call each callee.
bool computeCallRegisterEffects(
    const BinaryImage &Img, const ReadOnlyBytesIndex &Fixups,
    const std::set<va_t> &FuncEntries,
    const libc::NoReturnTargetIndex &NoReturnTargets,
    const libc::StackProbeIndex &StackProbes,
    const InternalNoReturnIndex &NoReturnCallees,
    const detail::AbsoluteRelocationRootIndex &AbsoluteRelocationRoots,
    const ExecutableCodeOwnerIndex *CodeOwnerIndex,
    const std::shared_ptr<X87CallGraphCache> &X87Graphs,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    const SharedValue<std::map<va_t, va_t>> *ArgumentSources,
    pipeline_detail::CalleeFactsCache &KnownCallees, const DebugContext *Dbg,
    const std::map<va_t, std::string> *FunctionNames,
    const std::vector<va_t> *ExportStarts,
    std::shared_ptr<const ImageImportCounts> *KeptImportCounts,
    const pipeline_detail::ImageCallSummaries *ImageSummaries, bool WholeImage,
    PipelineResult &Result, bool SharedAnalysis,
    std::map<va_t, uint32_t> *CallerCounts = nullptr) {
  // A call through a function-pointer variable passes the arguments of the
  // routine the variable starts at (PointerCallees): another module's, whose
  // prototype is kept under the variable's address, or this image's, by its
  // entry.
  if (ArgumentSources)
    Result.CallArgumentSources = *ArgumentSources;
  else
    Result.CallArgumentSources = callArgumentSourcesOf(Img, PointerCallees);
  Result.CallPrototypeArguments.clear();
  Result.CallUserPrototypes.clear();
  Result.CallEntryStackArgImports.reset();
  // A callee's body as a run takes it: retained and validated, or lifted
  // with the run's settings.
  auto BuildCallee = [&](Decoder &Dec, va_t Entry) {
    CFGBuilder ExtraCFG;
    NoReturnCallees.configureCalleeBuilder(ExtraCFG);
    ExtraCFG.setStackProbeIndex(&StackProbes);
    ExtraCFG.setX87CallGraphCache(X87Graphs);
    // The shared inventory preserves getFunctionNameAt's export/symbol
    // precedence. A recursive call closure must not scan the whole image
    // again for each callee whose body has not been kept yet.
    std::string Name;
    if (FunctionNames) {
      const auto Named = FunctionNames->find(Entry);
      Name = Named != FunctionNames->end()
                 ? Named->second
                 : (kAutoFuncPrefix + llvm::utohexstr(Entry)).str();
    } else {
      Name = Img.getFunctionNameAt(Entry);
    }
    return ExtraCFG.build(Img, Dec, Entry, Name);
  };
  // AArch64 and i386 continue into the shared effect collection and publish
  // only CallMayWriteGPRs. The x64 tail below would replace the prototype and
  // stack facts this branch already recorded.
  const bool SummarizeCallWritesOnly =
      Img.Arch == Arch::AArch64 || Img.Arch == Arch::X86;
  if (Img.Arch != Arch::X64) {
    // Format bindings carry explicit operands into MedIR independently of
    // the register-effect summaries below.
    for (const LowFunc &Function : Result.LowFuncs) {
      std::vector<SharedFormattedCall> Shared;
      pipeline_detail::collectFormattedCalls(Img, Function,
                                             Result.FormattedCalls, &Shared);
      if (!Shared.empty())
        Result.SharedFormattedCalls.emplace(Function.Entry, std::move(Shared));
    }
    // Where an import takes every argument on the stack (i386: regparm is
    // for internal calls only), there are no register summaries, but a
    // prototyped import still reads its count of stack arguments.
    if (const CallArgumentConvention *Convention =
            callArgumentConvention(Img.Arch, Img.abiFormat());
        Convention && Convention->ImportArgumentsFromPrototype &&
        Convention->StackArgumentSummary &&
        Convention->RegparmOnlyForInternalCalls) {
      ImportPrototypeArguments Prototyped = importPrototypeArguments(
          Img, Result.LowFuncs, {}, /*StackArguments=*/true, Dbg,
          /*RegisterArguments=*/false, &PointerCallees);
      Result.CallEntryStackArgs = std::move(Prototyped.StackArgs);
      Result.CallEntryStackSlots = std::move(Prototyped.StackSlots);
      Result.CallEntryStackPops = std::move(Prototyped.StackPops);
      Result.CallEntryFloatingArguments =
          std::move(Prototyped.FloatingArguments);
      Result.CallEntryIntegerArguments = std::move(Prototyped.IntegerArguments);
      Result.CallFloatReturns = std::move(Prototyped.FloatReturns);
      Result.CallPrototypeArguments = std::move(Prototyped.PrototypeDeclared);
      Result.CallUserPrototypes = std::move(Prototyped.UserDeclared);
      Result.CallEntryVariadicArguments =
          std::move(Prototyped.VariadicArguments);
    } else if (Convention && Convention->ImportArgumentsFromPrototype &&
               Convention->ArgumentsFromCallSetup) {
      // Where the setup of each call gives it its arguments (Windows on
      // ARM64), a prototyped import's declaration still counts them.
      ImportPrototypeArguments Prototyped = importPrototypeArguments(
          Img, Result.LowFuncs, {}, /*StackArguments=*/true, Dbg,
          /*RegisterArguments=*/true, &PointerCallees);
      Result.CallEntryArgumentCounts = std::move(Prototyped.Counts);
      Result.CallEntryFloatingArguments =
          std::move(Prototyped.FloatingArguments);
      Result.CallEntryIntegerArguments = std::move(Prototyped.IntegerArguments);
      Result.CallFloatReturns = std::move(Prototyped.FloatReturns);
      Result.CallPrototypeArguments = std::move(Prototyped.PrototypeDeclared);
      Result.CallUserPrototypes = std::move(Prototyped.UserDeclared);
      Result.CallEntryVariadicArguments =
          std::move(Prototyped.VariadicArguments);
    }
    setOmittedImportArguments(Img, Dbg, PointerCallees, ExportStarts,
                              KeptImportCounts, Result);
    if (Img.Arch == Arch::ARM) {
      // Inspect the direct targets omitted by a restricted run without
      // adding them to the functions to be emitted.
      std::optional<Decoder> ArmDecoder;
      const auto ReadOmitted = [&](va_t Entry) -> LowFunc {
        if (!FuncEntries.count(Entry) || Img.findImportAt(Entry) ||
            Img.isImportStubAt(Entry) ||
            !Img.hasExecutableCodeOwnerAt(Entry, CodeOwnerIndex))
          return {};
        if (!ArmDecoder && !ArmDecoder.emplace().init(Img)) {
          ArmDecoder.reset();
          return {};
        }
        return BuildCallee(*ArmDecoder, Entry);
      };
      auto Unread = armUnreadTailArguments(Result.LowFuncs, ReadOmitted);
      addARMHighWordOverwrites(Result.LowFuncs, Unread, ReadOmitted);
      Result.CallUnreadGPRs = std::move(Unread);
    }
    // Other architectures end here; AArch64 and i386 go on to the shared
    // effect collection below, which publishes only CallMayWriteGPRs.
    if (!SummarizeCallWritesOnly)
      return true;
  }
  if (ImageSummaries) {
    // The run's formatted calls, joined in its functions' order as below.
    for (const LowFunc &LF : Result.LowFuncs) {
      std::map<va_t, FormattedCall> Calls;
      std::vector<SharedFormattedCall> Shared;
      pipeline_detail::collectFormattedCalls(Img, LF, Calls, &Shared);
      for (auto &[Address, Call] : Calls)
        Result.FormattedCalls.emplace(Address, std::move(Call));
      if (!Shared.empty())
        Result.SharedFormattedCalls.emplace(LF.Entry, std::move(Shared));
    }
    pipeline_detail::applyImageCallSummaries(*ImageSummaries, Result);
    return true;
  }
  // Each function's effect.  A callee's is the one its kept facts hold,
  // which the run reads in place (Kept holds them); the run copies an
  // effect only to change it.
  LocalRegisterEffectRefs Effects;
  std::vector<std::shared_ptr<const void>> Kept;
  llvm::DenseSet<va_t> Discovered;
  std::vector<va_t> Work;
  std::set<va_t> GuardForwarders;
  // A call a constant format describes reads exactly what it names; the
  // functions MedIR converts also pass those arguments (FormattedCall).
  std::map<va_t, GPRReadWidths> FixedCallReads;
  const auto LinuxCalls = Img.Arch == Arch::X64 ? x86LinuxCalls(Img) : nullptr;
  auto CollectFormattedCalls = [&](const CallRegisterBodyView &Body,
                                   bool Converted) {
    auto Reads = pipeline_detail::formattedCallReads(
        Img, Body, Converted ? &Result.FormattedCalls : nullptr,
        LinuxCalls.get());
    pipeline_detail::mergeFixedCallReads(FixedCallReads, Reads);
    return Reads;
  };
  auto Summarize = [&](const CallRegisterBodyView &Body) {
    return summarizeRecoveredCallRegisters(
        Img, Body, NoReturnTargets, FixedCallReads,
        Result.callArgumentSources(), StackProbes, LinuxCalls.get());
  };
  // Every function's own summary.  Each reads, at its calls, the fixed reads
  // the functions before it and itself leave: FixedCallReads joins them in
  // the functions' order.  Their formatted calls are read in parallel and
  // joined in that order, then the summaries run in parallel against the
  // joined reads; a body holding a site that a later function's reads still
  // change reads that site as it stood after its own.
  const size_t Own = Result.LowFuncs.size();
  std::vector<uint64_t> OwnWeights(Own, 1);
  for (size_t I = 0; I < Own; ++I)
    for (const LowBlock &Block : Result.LowFuncs[I].Blocks)
      OwnWeights[I] += Block.Ops.size();
  std::vector<std::map<va_t, FormattedCall>> OwnCalls(Own);
  std::vector<std::vector<SharedFormattedCall>> OwnShared(Own);
  std::vector<std::vector<std::pair<va_t, GPRReadWidths>>> OwnReads(Own);
  parallelForEachWeighted(OwnWeights, [&](auto Claim, size_t N) {
    ReadOnlyBytesScope ReadScope(Fixups);
    for (size_t I; (I = Claim()) < N;) {
      const CallRegisterBodyView Body(Result.LowFuncs[I]);
      // A function of the run knows where its other roots begin, its
      // landing pads among them: a format one block sets reaches the call
      // the next block makes, as C++ code that may throw splits them.
      pipeline_detail::collectFormattedCalls(Img, Result.LowFuncs[I],
                                             OwnCalls[I], &OwnShared[I]);
      OwnReads[I] = pipeline_detail::formattedCallReadsOf(Img, OwnCalls[I]);
      // The run's own bounds checks read as a callee's do
      // (formattedCallReads), where every function of a whole image is the
      // run's own.
      pipeline_detail::appendGoBoundsCallReads(Img, Body.Blocks, OwnReads[I]);
      pipeline_detail::appendParavirtCallReads(Img.Arch, LinuxCalls.get(),
                                               Body.Blocks, OwnReads[I]);
    }
  });
  // Each site's reads by function, in order, and the last function whose
  // reads changed what the site joins.
  std::unordered_map<va_t, std::vector<std::pair<size_t, GPRReadWidths>>>
      SiteReads;
  std::unordered_map<va_t, size_t> SettledBy;
  for (size_t I = 0; I < Own; ++I) {
    for (auto &[Address, Call] : OwnCalls[I])
      Result.FormattedCalls.emplace(Address, std::move(Call));
    if (!OwnShared[I].empty())
      Result.SharedFormattedCalls.emplace(Result.LowFuncs[I].Entry,
                                          std::move(OwnShared[I]));
    for (const auto &[Address, Widths] : OwnReads[I]) {
      const auto [Joined, Added] = FixedCallReads.try_emplace(Address);
      const GPRReadWidths Before = Joined->second;
      pipeline_detail::mergeFixedCallReads(FixedCallReads,
                                           {std::make_pair(Address, Widths)});
      if (Added || Joined->second != Before)
        SettledBy[Address] = I;
      SiteReads[Address].emplace_back(I, Widths);
    }
  }
  OwnCalls.clear();
  OwnReads.clear();
  std::vector<std::shared_ptr<const LocalRegisterEffect>> OwnEffects(Own);
  std::vector<uint8_t> OwnForwards(Own, 0);
  parallelForEachWeighted(OwnWeights, [&](auto Claim, size_t N) {
    ReadOnlyBytesScope ReadScope(Fixups);
    for (size_t I; (I = Claim()) < N;) {
      const LowFunc &LF = Result.LowFuncs[I];
      // A summary reads the sites of its body's operations only.
      const auto ChangedLater = [&] {
        for (const LowBlock &Block : LF.Blocks)
          for (const LowOp &Op : Block.Ops)
            if (const auto Site = SettledBy.find(Op.Addr);
                Site != SettledBy.end() && Site->second > I)
              return true;
        return false;
      };
      std::optional<std::map<va_t, GPRReadWidths>> AsThen;
      if (!SettledBy.empty() && ChangedLater()) {
        AsThen.emplace();
        for (const LowBlock &Block : LF.Blocks)
          for (const LowOp &Op : Block.Ops)
            if (const auto Site = SiteReads.find(Op.Addr);
                Site != SiteReads.end() && !AsThen->count(Op.Addr))
              for (const auto &[By, Widths] : Site->second) {
                if (By > I)
                  break;
                pipeline_detail::mergeFixedCallReads(
                    *AsThen, {std::make_pair(Op.Addr, Widths)});
              }
      }
      OwnEffects[I] = std::make_shared<const LocalRegisterEffect>(
          summarizeRecoveredCallRegisters(
              Img, CallRegisterBodyView(LF), NoReturnTargets,
              AsThen ? *AsThen : FixedCallReads, Result.CallArgumentSources,
              StackProbes, LinuxCalls.get()));
      OwnForwards[I] = forwardsToGuardDispatch(Img, LF.Blocks);
    }
  });
  const bool I386Kernel =
      Img.Arch == Arch::X86 && Img.isELF() && isLinuxKernelTypeImage(Img);
  for (size_t I = 0; I < Own; ++I) {
    const LowFunc &LF = Result.LowFuncs[I];
    Discovered.insert(LF.Entry);
    if (I386Kernel && mutableI386Trampoline(LF.Name))
      continue;
    Effects[LF.Entry] = OwnEffects[I].get();
    Kept.push_back(std::move(OwnEffects[I]));
    if (OwnForwards[I])
      GuardForwarders.insert(LF.Entry);
    Work.push_back(LF.Entry);
  }
  // An i386 callee's graph proves the stack pops of its own callees through
  // their graphs in turn (getCheckedX86IndependentCalleeStackPop), which a
  // closure over a large image multiplies past any budget. Never expand
  // the i386 frontier recursively. Untouched regparm inputs can still
  // feed a second call or a push after the first call.
  // Prove that from the callee's actual writes, not its source signature.
  if (Img.Arch == Arch::X86) {
    Work.clear();
    if (I386Kernel) {
      const auto Leaves = omittedI386Leaves(Img, Effects, Discovered);
      Decoder Dec;
      if (!Leaves.empty() && !Dec.init(Img))
        return false;
      for (const Symbol *S : Leaves) {
        if (!mayBeI386Leaf(Img, *S, Dec))
          continue;
        const auto Body = BuildCallee(Dec, S->Addr);
        const CallRegisterBodyView View(Body);
        if (!lowBlocksShowEveryEntry(View) ||
            llvm::any_of(Body.Blocks, [&](const LowBlock &B) {
              return B.StartAddr < S->Addr || B.EndAddr - S->Addr > S->Size ||
                     !B.ExceptionalSuccs.empty();
            }))
          continue;
        auto Effect = std::make_shared<LocalRegisterEffect>(Summarize(View));
        if (Effect->Unknown || !Effect->Callees.empty() ||
            !Effect->NoReturnCallees.empty())
          continue;
        Effects[S->Addr] = Effect.get();
        Kept.push_back(std::move(Effect));
      }
    }
  }
  // The whole image's first frontier is every function, in address order.
  bool SeedImage = WholeImage && Img.Arch != Arch::X86;
  // Reserve callees one breadth-first frontier at a time in the original
  // caller/address order, to the complete dependency closure. A discovered
  // target is queued once, so recursive components need no depth cutoff or
  // recursive host stack. Only independent CFG builds run concurrently.
  for (size_t Next = 0; Next < Work.size() || SeedImage;) {
    const size_t FrontierEnd = Work.size();
    std::vector<va_t> Pending;
    for (; Next < FrontierEnd; ++Next) {
      const va_t Caller = Work[Next];
      const LocalRegisterEffect &CallerEffect = *Effects.at(Caller);
      // Callees is already ordered. Only build a temporary union when
      // other edges could add a destination. Count it once per caller.
      llvm::SmallVector<va_t, 4> Extra;
      llvm::append_range(Extra, CallerEffect.NoReturnCallees);
      // A call through a function-pointer variable reads the arguments of
      // the routine of this image the variable starts at.
      for (const RegisterBlock &Block : CallerEffect.Blocks)
        for (const RegisterStep &Step : Block.Steps)
          if (Step.ArgumentsFrom != InvalidVA)
            Extra.push_back(Step.ArgumentsFrom);
      auto Admit = [&](va_t Callee) {
        if (WholeImage && CallerCounts)
          ++(*CallerCounts)[Callee];
        if (Img.hasExecutableCodeOwnerAt(Callee) &&
            Discovered.insert(Callee).second)
          Pending.push_back(Callee);
      };
      if (Extra.empty()) {
        for (va_t Callee : CallerEffect.Callees)
          Admit(Callee);
      } else {
        llvm::append_range(Extra, CallerEffect.Callees);
        llvm::sort(Extra);
        for (va_t Callee : llvm::make_range(Extra.begin(), llvm::unique(Extra)))
          Admit(Callee);
      }
    }
    if (SeedImage) {
      SeedImage = false;
      for (const va_t Entry : FuncEntries)
        if (Img.hasExecutableCodeOwnerAt(Entry) &&
            Discovered.insert(Entry).second) {
          Pending.push_back(Entry);
        }
    }
    // Give parallel workers enough admitted bodies to overlap costly callees
    // across the old eight-body barriers. Publication remains in Pending
    // order, and the next breadth-first frontier is still discovered only
    // after this one finishes. Retain at most 32 bodies and four active CFG
    // builders; a serial run keeps its smaller eight-body working set.
    const size_t BatchSize =
        workerThreadCount() > 1
            ? ::neverd::limits::pipeline::
                  kPipelineLowIRComputeCallRegisterEffectsBatchSizeSelected
            : ::neverd::limits::pipeline::
                  kPipelineLowIRComputeCallRegisterEffectsBatchSizeDefault;
    for (size_t Begin = 0; Begin < Pending.size(); Begin += BatchSize) {
      const size_t Count = std::min(BatchSize, Pending.size() - Begin);
      std::vector<std::shared_ptr<const pipeline_detail::CalleeFacts>> Known(
          Count);
      // An empty work list needs no worker stack. A missing body still
      // needs a worker even when its byte count is unknown.
      std::vector<uint64_t> Weights;
      std::atomic<bool> Initialized{true};
      uint64_t Bytes = 0;
      for (size_t I = 0; I < Count; ++I) {
        const va_t Entry = Pending[Begin + I];
        Known[I] = KnownCallees.find(Entry);
        if (Known[I])
          continue;
        if (Weights.empty())
          Weights.resize(Count);
        const va_t End = Img.getFunctionMetadataEnd(Entry, CodeOwnerIndex);
        if (End != InvalidVA && End > Entry)
          Weights[I] = std::min<uint64_t>(End - Entry, 1u << 20);
        Bytes += Weights[I];
      }
      std::vector<LowFunc> Bodies(Weights.size());
      std::vector<std::shared_ptr<const CallRegisterBody>> CachedBodies(
          Weights.size());
      parallelForEachWeighted(
          Weights,
          [&](auto Claim, size_t N) {
            ReadOnlyBytesScope ReadScope(Fixups);
            // A worker opens a decoder only for a body it builds: a warmed
            // run knows most callees from their facts or kept bodies.
            std::optional<Decoder> ExtraDec;
            for (size_t I; (I = Claim()) < N;) {
              if (Known[I])
                continue;
              const va_t Entry = Pending[Begin + I];
              CachedBodies[I] = CFGBuilder::cachedCallRegisterBody(
                  X87Graphs, Img, Entry, &FuncEntries, &NoReturnTargets,
                  &NoReturnCallees, &AbsoluteRelocationRoots, CodeOwnerIndex);
              if (CachedBodies[I])
                continue;
              if (!ExtraDec && !ExtraDec.emplace().init(Img)) {
                Initialized.store(false, std::memory_order_relaxed);
                return;
              }
              Bodies[I] = BuildCallee(*ExtraDec, Entry);
            }
          },
          Bytes >= ::neverd::limits::pipeline::kPipelineLowIRMinParallelBytes
              ? 2
              : limits::kMinParallelIRWorkItems,
          /*MaxThreads=*/4);
      if (!Initialized.load(std::memory_order_relaxed))
        return false;
      for (size_t I = 0; I < Count; ++I) {
        const va_t Callee = Pending[Begin + I];
        if (const auto &Facts = Known[I]) {
          // What an earlier run or warming read of the body stands while
          // this run gives its calls the same fixed arguments.
          pipeline_detail::mergeFixedCallReads(FixedCallReads,
                                               Facts->FormattedReads);
          if (pipeline_detail::consultedReadsHold(*Facts, FixedCallReads)) {
            if (Facts->Transfer.Target != InvalidVA)
              Result.CallArgumentTransfers.mutate().emplace(Callee,
                                                            Facts->Transfer);
            Effects[Callee] = &Facts->Effect;
            Kept.push_back(Facts);
            if (Facts->ForwardsToGuardDispatch)
              GuardForwarders.insert(Callee);
            Work.push_back(Callee);
            continue;
          }
          // A fully cached batch can still need a body here if the
          // ordered merge above changed a call this summary consulted.
          if (Bodies.empty()) {
            Bodies.resize(Count);
            CachedBodies.resize(Count);
          }
          CachedBodies[I] = CFGBuilder::cachedCallRegisterBody(
              X87Graphs, Img, Callee, &FuncEntries, &NoReturnTargets,
              &NoReturnCallees, &AbsoluteRelocationRoots, CodeOwnerIndex);
          if (!CachedBodies[I]) {
            Decoder Dec;
            if (!Dec.init(Img))
              return false;
            Bodies[I] = BuildCallee(Dec, Callee);
          }
        }
        const CallRegisterBodyView Body =
            CachedBodies[I] ? CallRegisterBodyView(*CachedBodies[I])
                            : CallRegisterBodyView(Bodies[I]);
        auto Reads = CollectFormattedCalls(Body, /*Converted=*/false);
        auto Facts = std::make_shared<pipeline_detail::CalleeFacts>();
        Facts->Effect = Summarize(Body);
        Facts->Transfer = argumentTransfer(Img, Body);
        if (Facts->Transfer.Target != InvalidVA)
          Result.CallArgumentTransfers.mutate().emplace(Callee,
                                                        Facts->Transfer);
        Effects[Callee] = &Facts->Effect;
        Kept.push_back(Facts);
        const bool Forwards = forwardsToGuardDispatch(Img, Body.Blocks);
        if (Forwards)
          GuardForwarders.insert(Callee);
        Facts->FormattedReads = std::move(Reads);
        Facts->Consulted =
            pipeline_detail::consultedCallReads(Body.Blocks, FixedCallReads);
        Facts->ForwardsToGuardDispatch = Forwards;
        KnownCallees.insert(Callee, std::move(Facts), /*Evict=*/true);
        Work.push_back(Callee);
      }
    }
  }
  // A Go stub the loader lists as never returning stays out of the
  // discovery above (LocalRegisterEffect::NoReturnCallees), so no summary
  // names its registers.  Its callers still bind them, in its order
  // (goRegisterStubArguments); nothing else of its body enters the solve.
  std::map<va_t, FixedIntegerCallArguments> ListedGoStubs;
  if (!SummarizeCallWritesOnly && Img.ExceptionMetadata.GoModule &&
      Img.ExceptionMetadata.GoModule->StackArguments) {
    std::set<va_t> Listed;
    for (const auto &[Caller, Effect] : Effects)
      for (const RegisterBlock &Block : Effect->Blocks)
        for (const RegisterStep &Step : Block.Steps)
          if (Step.Exits && Step.Callee != InvalidVA &&
              !Effects.count(Step.Callee) &&
              goTakesStackArguments(Img, Step.Callee))
            Listed.insert(Step.Callee);
    std::optional<Decoder> ListedDec;
    for (const va_t Entry : Listed) {
      const std::shared_ptr<const CallRegisterBody> Cached =
          CFGBuilder::cachedCallRegisterBody(
              X87Graphs, Img, Entry, &FuncEntries, &NoReturnTargets,
              &NoReturnCallees, &AbsoluteRelocationRoots, CodeOwnerIndex);
      LowFunc Built;
      if (!Cached) {
        if (!ListedDec && !ListedDec.emplace().init(Img))
          break;
        Built = BuildCallee(*ListedDec, Entry);
      }
      const CallRegisterBodyView Body =
          Cached ? CallRegisterBodyView(*Cached) : CallRegisterBodyView(Built);
      if (std::optional<FixedIntegerCallArguments> Stub =
              goRegisterStubArguments(Img, Entry, Body.Blocks))
        ListedGoStubs.emplace(Entry, std::move(*Stub));
    }
  }
  std::vector<std::pair<va_t, va_t>> VariadicTails;
  if (Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF) {
    std::map<va_t, const LowFunc *> OwnBodies;
    std::optional<Decoder> ReaderDec;
    const auto VisitBody =
        [&](va_t Entry, llvm::function_ref<void(CallRegisterBodyView)> Visit) {
          if (OwnBodies.empty())
            for (const LowFunc &LF : Result.LowFuncs)
              OwnBodies.emplace(LF.Entry, &LF);
          if (const auto Body = OwnBodies.find(Entry); Body != OwnBodies.end())
            return Visit(CallRegisterBodyView(*Body->second));
          if (!Img.hasExecutableCodeOwnerAt(Entry))
            return;
          if (const auto Cached = CFGBuilder::cachedCallRegisterBody(
                  X87Graphs, Img, Entry, &FuncEntries, &NoReturnTargets,
                  &NoReturnCallees, &AbsoluteRelocationRoots, CodeOwnerIndex))
            return Visit(CallRegisterBodyView(*Cached));
          if (!ReaderDec && !ReaderDec.emplace().init(Img)) {
            ReaderDec.reset();
            return;
          }
          const LowFunc Body = BuildCallee(*ReaderDec, Entry);
          Visit(CallRegisterBodyView(Body));
        };
    // MSVC homes an argument register first where a local takes over its slot.
    // That is an argument only where a routine handed the slot's address reads
    // the register there.
    X64ArgumentReads Reads(Img, VisitBody, &StackProbes);
    if (!Img.ExceptionMetadata.GoModule)
      VariadicTails = x64VariadicTails(Effects, VisitBody);
    for (auto &[Entry, Effect] : settleX64HomeSpills(Effects, Reads)) {
      auto Settled =
          std::make_shared<const LocalRegisterEffect>(std::move(Effect));
      Effects[Entry] = Settled.get();
      Kept.push_back(std::move(Settled));
    }
    std::set<va_t> Unread;
    for (const auto &[Entry, Effect] : Effects)
      Unread.insert(Effect->UnreadHomeSpills.begin(),
                    Effect->UnreadHomeSpills.end());
    Result.UnreadHomeSpills = std::move(Unread);
    // A stack argument only a handler uses is one of the function's too.
    const IntegerArgumentLayout Arguments =
        getTargetRegInfo(Img.Arch).integerArgumentLayout(Img.abiFormat());
    std::map<va_t, X64HandlerArguments> Handled;
    for (auto &[Entry, Effect] : Effects) {
      const ExceptionFunction *EH =
          Img.ExceptionMetadata.findFunctionEntry(Entry);
      if (!EH || !coff_loader::callbacksReceiveFrame(*EH))
        continue;
      std::optional<X64HandlerArguments> Used =
          x64HandlerArguments(Img, *EH, VisitBody, &StackProbes);
      if (!Used)
        continue;
      int64_t Last = Arguments.EntryStackBase - Arguments.SlotBytes;
      for (const std::set<int64_t> *Words : {&Used->Read, &Used->Written})
        if (!Words->empty())
          Last = std::max(Last, *Words->rbegin());
      const int Count = static_cast<int>(Arguments.Registers.size() +
                                         (Last - Arguments.EntryStackBase) /
                                             Arguments.SlotBytes) +
                        1;
      if (Last >= Arguments.EntryStackBase && Effect->VariadicFrom < 0 &&
          Count > Effect->ExactStackArgs) {
        auto Taken = std::make_shared<LocalRegisterEffect>(*Effect);
        Taken->StackArgs = std::max(Taken->StackArgs, Count);
        Taken->ExactStackArgs = Count;
        Effect = Taken.get();
        Kept.push_back(std::move(Taken));
      }
      Handled.emplace(Entry, std::move(*Used));
    }
    Result.HandlerArguments = std::move(Handled);
  }
  if (SummarizeCallWritesOnly) {
    // X0-X15 are caller-saved. The x86 volatile set omits X3-X5 and X12-X15,
    // so reusing it would report a call as preserving those registers. V0-V7
    // are caller-saved too. Argument families feed entry reads, which this
    // path does not publish. Every i386 convention (cdecl, stdcall,
    // thiscall, fastcall, regparm) leaves EAX, ECX and EDX to the callee and
    // keeps EBX, ESP, EBP, ESI and EDI; its vector registers have no family,
    // so no call preserves them.
    GPRFamilyMask Volatile = (GPRFamilyMask(1) << 16) - 1;
    Volatile |= vectorArgumentFamilies(kX64VectorArgumentFamilies);
    if (Img.Arch == Arch::X86)
      Volatile = (GPRFamilyMask(1) << (x86reg::RAX / 8)) |
                 (GPRFamilyMask(1) << (x86reg::RCX / 8)) |
                 (GPRFamilyMask(1) << (x86reg::RDX / 8));
    // AArch64 code that is not Go's publishes its routines' entry reads too,
    // with X0-X7 for argument families. No convention there binds a call's
    // arguments from them (RegisterArgumentsFromCalleeSummary), but a call
    // that takes a word where an earlier call left its result reads that
    // call's record (LowToMedConverter::modelCallStructReturn). Go's
    // routines keep their own register orders.
    const bool PublishEntryReads =
        Img.Arch == Arch::AArch64 && !Img.ExceptionMetadata.GoModule;
    GPRFamilyMask ArgumentFamilies = 0;
    if (PublishEntryReads)
      for (const uint64_t Register : getTargetRegInfo(Img.Arch)
                                         .integerArgumentLayout(Img.abiFormat())
                                         .Registers)
        if (const std::optional<unsigned> Family =
                gprFamilyOf(Img.Arch, Register))
          ArgumentFamilies |= GPRFamilyMask(1) << *Family;
    CallRegisterSummaries Summaries =
        SharedAnalysis && Img.AArch64LinuxKernel && PublishEntryReads
            ? KnownCallees.solveReads(Effects, Volatile, ArgumentFamilies)
            : solveCallRegisterEffects(Effects, Volatile, ArgumentFamilies);
    if (const auto *Kernel = Img.AArch64LinuxKernel.get()) {
      // AArch64 GPR family numbers match the architectural X registers.
      for (const auto &[Entry, Preserved] : Kernel->PreservedGPRs)
        if (!Img.functionHasBytePatch(Entry))
          Summaries.MayWrite.try_emplace(Entry, ~GPRFamilyMask(0))
              .first->second &= ~Preserved;
    }
    Result.CallMayWriteGPRs = std::move(Summaries.MayWrite);
    Result.CallBodyMayWriteGPRs = std::move(Summaries.BodyMayWrite);
    if (PublishEntryReads)
      Result.CallEntryReadGPRs = std::move(Summaries.EntryReads);
    // The setup of a call gives it its arguments by position, which a
    // storing write barrier's X2 and X3 are not: its callers bind them, in
    // its order (LocalRegisterEffect::GoFixedArguments).
    for (const auto &[Entry, Effect] : Effects)
      if (Effect->GoFixedArguments)
        Result.CallEntryIntegerArguments.mutate().try_emplace(
            Entry, *Effect->GoFixedArguments);
    return true;
  }
  auto Family = [](uint64_t RegOff) {
    return GPRFamilyMask(1) << (RegOff / 8);
  };
  const bool Win64 = Img.abiFormat() == BinaryFormat::COFF;
  GPRFamilyMask Volatile = Family(x86reg::RAX) | Family(x86reg::RCX) |
                           Family(x86reg::RDX) | Family(x86reg::R8) |
                           Family(x86reg::R9) | Family(x86reg::R10) |
                           Family(x86reg::R11);
  GPRFamilyMask Arguments = Family(x86reg::RCX) | Family(x86reg::RDX) |
                            Family(x86reg::R8) | Family(x86reg::R9);
  if (!Win64) {
    Volatile |= Family(x86reg::RSI) | Family(x86reg::RDI);
    Arguments |= Family(x86reg::RSI) | Family(x86reg::RDI);
  }
  // A call clobbers the vector argument registers the convention does not
  // preserve (Win64's XMM6 and up are callee-saved).  Code no summary
  // describes takes no vector argument: an import that does has a
  // prototype.
  const CallArgumentConvention *VectorConvention =
      callArgumentConvention(Img.Arch, Img.abiFormat());
  Volatile |= vectorArgumentFamilies(
      VectorConvention && VectorConvention->VolatileVectorFamilies
          ? std::min(VectorConvention->VolatileVectorFamilies,
                     kX64VectorArgumentFamilies)
          : kX64VectorArgumentFamilies);
  // Documented contracts (WindowsKernelRoutines.inc): a Control Flow Guard
  // dispatcher is an indirect call, and a WDK routine reads exactly its
  // prototype's parameters however its body forwards registers.  A forwarder
  // to the load configuration's dispatch pointer is a dispatcher by that
  // pointer's contract, whatever its name.
  std::set<va_t> DispatchThunks;
  std::map<va_t, GPRReadWidths> FixedEntryReads;
  std::map<va_t, int> FixedEntryStackArgs;
  // Imports whose FixedEntryStackArgs count only a variadic prefix.
  std::set<va_t> VariadicStackArgs;
  std::map<va_t, StatedCallRegisters> Stated;
  std::map<va_t, FixedIntegerCallArguments> FixedEntryIntegerArguments;
  if (Win64) {
    DispatchThunks = GuardForwarders;
    const auto *Convention = callArgumentConvention(Img.Arch, Img.abiFormat());
    auto Classify = [&](va_t Entry, llvm::StringRef Name) {
      if (Name.empty() || Entry == InvalidVA)
        return;
      if (libc::isIndirectCallDispatchThunk(Name)) {
        DispatchThunks.insert(Entry);
        return;
      }
      const libc::WindowsKernelPrototype *Proto =
          libc::windowsKernelPrototype(Name);
      if (!Proto)
        return;
      Result.CallPrototypeArguments.insert(Entry);
      // Internal named routines use the same complete operand contract as
      // imports. Counts alone leave register-only calls open to incidental
      // frame stores during later argument recovery.
      if (Convention && Convention->PrototypeIntegerArguments)
        if (auto Integer = Convention->PrototypeIntegerArguments(Name))
          FixedEntryIntegerArguments.emplace(Entry, std::move(*Integer));
      static constexpr uint64_t Win64Args[] = {x86reg::RCX, x86reg::RDX,
                                               x86reg::R8, x86reg::R9};
      GPRReadWidths Widths{};
      for (unsigned I = 0; I < 4 && I < Proto->ArgCount; ++I)
        Widths[Win64Args[I] / 8] = Proto->ArgWidths[I];
      FixedEntryReads[Entry] = Widths;
      FixedEntryStackArgs[Entry] =
          Proto->ArgCount > std::size(Win64Args) ? Proto->ArgCount : 0;
    };
    // A focused PE load keeps only requested publics in the image. A
    // reached native service still has its header contract. Read its exact
    // public only when its complete dispatch instructions match.
    const bool SparsePublics = Dbg && !Img.LoadOnlyFunctionEntries.empty();
    const auto ClassifyCallee = [&](va_t Entry, llvm::StringRef Name) {
      if (!isSynthesizedFuncName(Name)) {
        Classify(Entry, Name);
        return;
      }
      if (SparsePublics && decodeX64DispatchFrame(Img, Entry))
        if (const auto Public = Dbg->functionName(Entry))
          Classify(Entry, *Public);
    };
    if (FunctionNames) {
      // Effects already contains one entry per reached callee.
      for (const auto &[Entry, Effect] : Effects) {
        const auto Named = FunctionNames->find(Entry);
        ClassifyCallee(Entry, Named != FunctionNames->end()
                                  ? llvm::StringRef(Named->second)
                                  : llvm::StringRef());
      }
    } else {
      std::set<va_t> Callees;
      for (const auto &[Entry, Effect] : Effects)
        Callees.insert(Entry);
      for (const auto &[Entry, Name] : functionNamesAt(Img, Callees))
        ClassifyCallee(Entry, Name);
    }
    for (const Import &Imp : Img.Imports)
      Classify(Imp.IATAddr, Imp.Name);
  }
  // A libc import with a fixed prototype reads its parameters however the
  // code reaches it; a documented contract above decides first.
  if (const CallArgumentConvention *Convention =
          callArgumentConvention(Img.Arch, Img.abiFormat());
      Convention && Convention->ImportArgumentsFromPrototype) {
    // A solve of the whole image has no run's calls to scan: any import may
    // be a computed target.
    std::vector<va_t> ImportSlots;
    if (WholeImage) {
      for (const Import &Imp : Img.Imports)
        if (Imp.IATAddr)
          ImportSlots.push_back(Imp.IATAddr);
      for (const auto &[Slot, Name] : Img.ImportPtrSlots)
        ImportSlots.push_back(Slot);
    }
    ImportPrototypeArguments Prototyped = importPrototypeArguments(
        Img, Result.LowFuncs, Effects, Convention->StackArgumentSummary, Dbg,
        /*RegisterArguments=*/true, &PointerCallees, ExportStarts,
        WholeImage ? &ImportSlots : nullptr, &DispatchThunks);
    if (Img.Arch == Arch::X64 && Img.isELF() && !Effects.empty() &&
        isLinuxKernelTypeImage(Img) && Img.hasSection(".BTF") &&
        Img.BytePatchRanges.empty()) {
      if (auto Error = collectKernelRegisterArguments(
              Img, Effects, Dbg, FixedEntryReads, FixedEntryStackArgs,
              FixedEntryIntegerArguments, Prototyped, Result))
        syncWarning() << "pipeline: ignoring kernel call signatures: "
                      << llvm::toString(std::move(Error)) << "\n";
    }
    // An exported body joins its declared reads into the entry summary.
    // Its recovered body alone cannot later truncate those arguments.
    for (va_t Addr : Prototyped.PrototypeDeclared)
      if (!DispatchThunks.count(Addr))
        Result.CallPrototypeArguments.insert(Addr);
    // A local import can share a WDK name. An explicit declaration with a
    // recovered register/stack layout replaces all parts of the name default.
    for (va_t Addr : Prototyped.UserDeclared) {
      if (!DispatchThunks.count(Addr) && Prototyped.Reads.count(Addr) &&
          FixedEntryReads.erase(Addr)) {
        FixedEntryStackArgs.erase(Addr);
        FixedEntryIntegerArguments.erase(Addr);
      }
    }
    for (auto &[Addr, Widths] : Prototyped.Reads)
      if (!DispatchThunks.count(Addr) &&
          FixedEntryReads.try_emplace(Addr, Widths).second &&
          Prototyped.PrototypeDeclared.count(Addr)) {
        Result.CallPrototypeArguments.insert(Addr);
        if (Prototyped.UserDeclared.count(Addr))
          Result.CallUserPrototypes.insert(Addr);
      }
    for (auto &[Addr, Count] : Prototyped.StackArgs)
      if (!DispatchThunks.count(Addr))
        FixedEntryStackArgs.try_emplace(Addr, Count);
    // The run's own copy of an effect it changes.
    auto Change = [&](const LocalRegisterEffect *&Effect) {
      auto Changed = std::make_shared<LocalRegisterEffect>(*Effect);
      Effect = Changed.get();
      Kept.push_back(Changed);
      return Changed.get();
    };
    Stated = std::move(Prototyped.Stated);
    // An exported routine's body reads its declared parameters at entry, as
    // its callers pass them, whatever else it reads.
    for (const auto &[Addr, Widths] : Prototyped.DeclaredReads)
      if (auto Effect = Effects.find(Addr); Effect != Effects.end() &&
                                            !Effect->second->Blocks.empty() &&
                                            !FixedEntryReads.count(Addr)) {
        RegisterStep Declared;
        Declared.Reads = Widths;
        std::vector<RegisterStep> &Steps =
            Change(Effect->second)->Blocks.front().Steps;
        Steps.insert(Steps.begin(), Declared);
      }
    for (const auto &[Addr, Count] : Prototyped.DeclaredStackArgs)
      if (auto Effect = Effects.find(Addr);
          Effect != Effects.end() && !Effect->second->UnknownStackReads &&
          Count > Effect->second->StackArgs)
        Change(Effect->second)->StackArgs = Count;
    Result.CallFloatReturns = std::move(Prototyped.FloatReturns);
    Result.CallEntryFloatingArguments = std::move(Prototyped.FloatingArguments);
    // The callers of a Go stub or a storing write barrier bind its operands,
    // in its order (LocalRegisterEffect::GoFixedArguments).
    for (const auto &[Entry, Effect] : Effects)
      if (Effect->GoFixedArguments)
        FixedEntryIntegerArguments.try_emplace(Entry,
                                               *Effect->GoFixedArguments);
    for (auto &[Entry, Stub] : ListedGoStubs)
      FixedEntryIntegerArguments.try_emplace(Entry, std::move(Stub));
    Result.CallEntryIntegerArguments = std::move(FixedEntryIntegerArguments);
    Result.CallEntryIntegerArguments.mutate().merge(
        Prototyped.IntegerArguments);
    Result.CallEntryVariadicArguments = std::move(Prototyped.VariadicArguments);
    VariadicStackArgs = std::move(Prototyped.VariadicStackArgs);
  }
  // The verified preemption trampoline has no C arguments and restores
  // every GPR. Propagating the pushes invents arguments; just suppressing
  // them loses a caller input first used after the call. Give the solve
  // the net contract, not a body-write proof. Keep vector clobbers.
  std::optional<LocalRegisterEffect> Preempt;
  if (LinuxCalls)
    for (const auto &[Target, Call] : LinuxCalls->Direct) {
      if (Call.Preserved != 0xffffu || !Call.Arguments.Parameters.empty() ||
          Call.Result)
        continue;
      auto It = Effects.find(Target);
      if (It == Effects.end() || FixedEntryReads.count(Target))
        continue;
      if (!Preempt)
        Preempt.emplace().Writes = Volatile & ~Call.Preserved;
      It->second = &*Preempt;
      FixedEntryReads.try_emplace(Target, GPRReadWidths{});
    }
  // A function that only passes the arguments it is entered with on to a
  // routine one of them names (argumentForwarders) reads what its callers
  // set (forwarderEntryReads), where no prototype says what it reads, and
  // call recovery passes them through its call (forwardsIndirectly) on ELF
  // images and on PE ones.  A Windows thunk may reach its routine through a
  // dispatcher, and its arguments have positions.
  Result.CallArgumentForwarders.clear();
  if ((Img.abiFormat() == BinaryFormat::ELF || Win64) &&
      !Img.ExceptionMetadata.GoModule) {
    Result.CallArgumentForwarders = argumentForwarders(Effects, DispatchThunks);
    const IntegerArgumentLayout Own =
        getTargetRegInfo(Img.Arch).integerArgumentLayout(Img.abiFormat());
    for (auto &[Entry, Reads] : forwarderEntryReads(
             Effects, Img.Arch, Own.Registers, Volatile, DispatchThunks,
             VectorConvention && VectorConvention->PositionalArgumentSlots,
             FixedEntryReads, Stated))
      FixedEntryReads.try_emplace(Entry, Reads);
  }
  CallRegisterSummaries Summaries = solveCallRegisterEffects(
      Effects, Volatile, Arguments, DispatchThunks, FixedEntryReads,
      FixedEntryStackArgs, VariadicStackArgs, Stated);
  // A .plt.got entry may tail through a local function slot without
  // being an import. Use the same non-conflicting code relocation as
  // indirect argument recovery, not the current bytes of a data word.
  // Only the open suffix transfers, not the implementation or effects.
  if (Img.Arch == Arch::X64 && Img.isELF() && !Img.IsRelocatable &&
      !Summaries.VariadicFrom.empty() && !Img.CodePtrRelocSlots.empty()) {
    const auto &Sources = Result.callArgumentSources();
    if (const Section *Sec = Img.getSectionByName(section_names::elf::PltGot);
        Sec && Sec->isExecutable() &&
        Sec->Size <= std::numeric_limits<size_t>::max())
      forEachX86ImportThunk(
          Img, Img.readVA(Sec->VA, Sec->Size), Sec->Size, Sec->VA,
          [&](va_t Thunk, size_t Size, va_t Slot) {
            const auto It = Sources.find(Slot);
            if (It == Sources.end() || It->second == Slot ||
                !Summaries.VariadicFrom.count(It->second) ||
                !Img.isCodeRange(Thunk, Size) || Img.findImportAt(Thunk) ||
                Img.hasBytePatchIn(Thunk, Size) ||
                Img.hasBytePatchIn(Slot, Img.getPointerSize()) ||
                Img.functionHasBytePatch(It->second))
              return;
            VariadicTails.emplace_back(Thunk, It->second);
          });
  }
  // A forwarding tail takes the same open suffix. Only publish it after
  // resolving the target's actual contract. In particular, keep a fixed
  // declaration on either end of the jump. The nearest jump comes first,
  // so a rejected entry cannot pass the suffix on to an outer jump.
  for (const auto &[Entry, Target] : VariadicTails)
    if (!Stated.count(Entry) && !FixedEntryReads.count(Entry) &&
        !FixedEntryStackArgs.count(Entry) && !Stated.count(Target) &&
        !FixedEntryReads.count(Target))
      if (const auto It = Summaries.VariadicFrom.find(Target);
          It != Summaries.VariadicFrom.end())
        Summaries.VariadicFrom.try_emplace(Entry, It->second);
  Result.CallDispatchThunks = std::move(DispatchThunks);
  Result.CallMayWriteGPRs = std::move(Summaries.MayWrite);
  Result.CallBodyMayWriteGPRs = std::move(Summaries.BodyMayWrite);
  Result.CallExitConstants = std::move(Summaries.ExitConstants);
  for (const auto &[Entry, Effect] : Effects)
    if (Effect->RegisterLeaf)
      Result.CallRegisterLeaves.mutate().emplace(Entry, Effect->RegisterLeaf);
  Result.CallEntryReadGPRs = std::move(Summaries.EntryReads);
  // Go assembly that takes its arguments in registers of its own takes those
  // it reads, which its callers bind in its order (goEntryRegisterOperands).
  // Only a complete body that calls nothing reads no register but as an
  // operand: a routine that calls out saves the registers its callee may
  // change (`gcWriteBarrier<>` before `wbBufFlush`, `asyncPreempt`).  One
  // that leaves only to resume saved state calls nothing either: `gogo<>`
  // takes the gobuf in BX and the goroutine in DX.
  if (Img.ExceptionMetadata.GoModule)
    for (const auto &[Entry, Reads] : Result.CallEntryReadGPRs.get())
      if (const auto Effect = Effects.find(Entry);
          Effect != Effects.end() &&
          (!Effect->second->Unknown || Effect->second->OnlyResumesContext) &&
          !Effect->second->Incomplete && Effect->second->Callees.empty() &&
          Effect->second->NoReturnCallees.empty())
        if (std::optional<FixedIntegerCallArguments> Operands =
                goEntryRegisterOperands(Img, Entry, Reads))
          Result.CallEntryIntegerArguments.mutate().try_emplace(
              Entry, std::move(*Operands));
  Result.CallUnreadGPRs = std::move(Summaries.Unread);
  Result.CallEntryStackArgs = std::move(Summaries.EntryStackArgs);
  Result.CallVariadicFrom = std::move(Summaries.VariadicFrom);
  const IntegerArgumentLayout StackLayout =
      getTargetRegInfo(Img.Arch).integerArgumentLayout(Img.abiFormat());
  // The exception handlers of a function read its stack arguments too.
  const auto HandlerReads = [&](va_t Entry) -> StackWordMask {
    const ExceptionFunction *EH =
        Img.ExceptionMetadata.findFunctionEntry(Entry);
    if (!EH || !coff_loader::callbacksReceiveFrame(*EH))
      return 0;
    const auto Used = Result.HandlerArguments.find(Entry);
    if (Used == Result.HandlerArguments.end())
      return ~StackWordMask{0};
    StackWordMask Words = 0;
    for (const std::set<int64_t> *Offsets :
         {&Used->second.Read, &Used->second.Written})
      for (int64_t Offset : *Offsets)
        Words |= stackArgumentWords(StackLayout, Offset, Offset);
    return Words;
  };
  std::map<va_t, StackWordMask> UnreadWords;
  const auto NoteUnreadWords = [&](va_t Entry, const auto &Parameters) {
    StackWordMask Declared = 0;
    for (const auto &Parameter : Parameters)
      if (Parameter.Kind == SourceABICarrierKind::Stack)
        Declared |= stackArgumentWords(
            StackLayout, Parameter.StackOffset,
            Parameter.StackOffset + std::max<int64_t>(Parameter.Bytes, 1) - 1);
    if (!Declared)
      return;
    if (const StackWordMask Unread =
            Declared & unreadStackWords(Effects, Entry, HandlerReads))
      UnreadWords.emplace(Entry, Unread);
  };
  for (const auto &[Entry, Arguments] : Result.CallEntryIntegerArguments.get())
    NoteUnreadWords(Entry, Arguments.Parameters);
  for (const auto &[Entry, Arguments] : Result.CallEntryFloatingArguments.get())
    NoteUnreadWords(Entry, Arguments.Scalars);
  Result.CallUnreadStackWords = std::move(UnreadWords);
  return true;
}
} // namespace

MIPSImportBindings omittedMIPSImports(const BinaryImage &Image,
                                      const PipelineResult &Result,
                                      const DebugContext *Debug) {
  // A selection containing only direct local calls may not have needed
  // any of the slots or stubs used by the body it left out. Classify each
  // missing import once, under the same declarations and overrides.
  MIPSImportBindings Bindings{Result.CallEntryFloatingArguments.get(),
                              Result.CallUserPrototypes.get()};
  const auto *Convention =
      callArgumentConvention(Image.Arch, Image.abiFormat());
  if (!Convention || !Convention->ImportArgumentsFromPrototype)
    return Bindings;
  std::vector<va_t> Missing;
  const auto Collect = [&](va_t Address) {
    if (Address && !Bindings.Signatures.contains(Address) &&
        !Bindings.UserPrototypes.contains(Address))
      Missing.push_back(Address);
  };
  for (const Import &Imp : Image.Imports)
    Collect(Imp.IATAddr);
  for (const auto &[Address, Index] : Image.ImportStubIndices)
    Collect(Address);
  for (const auto &[Address, Name] : Image.ImportPtrSlots)
    Collect(Address);
  if (!Missing.empty()) {
    auto Imported = importPrototypeArguments(
        Image, {}, {}, Convention->StackArgumentSummary, Debug,
        /*RegisterArguments=*/true, nullptr, nullptr, &Missing);
    Bindings.Signatures.merge(Imported.FloatingArguments);
    Bindings.UserPrototypes.merge(Imported.UserDeclared);
  }
  return Bindings;
}

struct PipelineAnalysisCache::Impl {
  static std::map<std::string, uint16_t>
  declaredX87Imports(const BinaryImage &Image, const DebugContext *Debug) {
    std::map<std::string, uint16_t> Returns;
    if (Image.Arch != Arch::X86 || !Debug)
      return Returns;
    for (const auto &Import : Image.Imports)
      if (const auto Function = Debug->resolvePrototypeABI(
              cNameOfStatedName(Import.Name, Image.Format, Image.Arch)))
        // A routine of floating arguments may return an integer, as `lrint`
        // and `isnan` do: only a floating result is left in ST0.
        if (const auto Signature = libc::floatingCallArguments(
                *Function, Image.Arch, Image.abiFormat());
            Signature && Signature->ReturnKind == NdTypeKind::Float &&
            !Signature->ReturnElements)
          Returns.emplace(Import.Name, Signature->ReturnBytes);
    return Returns;
  }

  /// These indexes read the image, not a selection's extra entry boundaries.
  /// Keep them while replacing SelectionFacts for another unnamed function.
  struct ImageInputs {
    const BinaryImage *Image;
    DebugContext *Debug;
    const std::shared_ptr<const SymbolInventory> Inventory;
    const std::set<uint64_t> VerifiedEntries;
    libc::NoReturnTargetIndex Targets;
    /// Shared with each run (PipelineResult::StackProbeIndex).
    const std::shared_ptr<const libc::StackProbeIndex> SharedStackProbes;
    const libc::StackProbeIndex &StackProbes;
    const std::map<va_t, PointerVariableCallee> &PointerCallees;
    /// What a call through each of those variables passes the arguments of
    /// (PipelineResult::CallArgumentSources), which every run shares.
    const SharedValue<std::map<va_t, va_t>> ArgumentSources;
    const std::map<std::string, uint16_t> X87FloatingImports;
    detail::AbsoluteRelocationRootIndex Roots;
    const std::shared_ptr<const ExecutableCodeOwnerIndex> Owners;
    ModuleDataPointerIndex DataPointers;
    /// The image's writable ranges that each run's SEH runtime catalog reads
    /// (PipelineResult::SEHWritableImageRanges).
    const std::shared_ptr<const LowSEHWritableImageRanges> SEHWritable;

    ImageInputs(const BinaryImage &Img, DebugContext *Dbg,
                std::shared_ptr<const SymbolInventory> Inventory)
        : Image(&Img), Debug(Dbg), Inventory(std::move(Inventory)),
          VerifiedEntries(Img.VerifiedFunctionEntries),
          Targets(
              Img,
              Dbg ? libc::NoReturnTargetIndex::NameResolver(
                        [Dbg](va_t Addr) { return Dbg->functionName(Addr); })
                  : libc::NoReturnTargetIndex::NameResolver(),
              Dbg ? libc::NoReturnTargetIndex::DeclaredNoReturn(
                        [Dbg, &Img](llvm::StringRef Name) {
                          return Dbg->prototypeDoesNotReturn(
                              cNameOfStatedName(Name, Img.Format, Img.Arch));
                        })
                  : libc::NoReturnTargetIndex::DeclaredNoReturn()),
          SharedStackProbes(std::make_shared<const libc::StackProbeIndex>(Img)),
          StackProbes(*SharedStackProbes),
          PointerCallees(this->Inventory->Calls->pointerCallees()),
          ArgumentSources(callArgumentSourcesOf(Img, PointerCallees)),
          X87FloatingImports(declaredX87Imports(Img, Dbg)), Roots(Img),
          Owners(std::make_shared<const ExecutableCodeOwnerIndex>(
              Img, Img.AArch64LinuxKernel
                       ? ExecutableCodeOwnerIndex::SymbolLookup::Indexed
                       : ExecutableCodeOwnerIndex::SymbolLookup::Linear)),
          SEHWritable(std::make_shared<const LowSEHWritableImageRanges>(
              lowSEHWritableImageRanges(Img))) {}

    /// Import-address names (getImportAddressNames). HighIR lays a run's own
    /// function, debug and thunk names over this map and takes them off
    /// before returning. The fingerprint is the import storage and the counts
    /// admission of an import stub reads. Exception metadata is not in it, so
    /// reset the cache before changing the image.
    struct ImportNameMemo {
      const void *ImportData = nullptr;
      size_t ImportCount = 0;
      size_t StubCount = 0;
      size_t DataInCodeCount = 0;
      size_t ContinuationCount = 0;
      std::shared_ptr<std::map<va_t, std::string>> Names;
      /// The addresses Names names as the image gives them, before any run
      /// lays its own names over them: every address a call reaches an
      /// import through (importCallAddresses).
      std::shared_ptr<const std::set<va_t>> CallAddresses;

      bool matches(const BinaryImage &Img) const {
        return Names &&
               ImportData == static_cast<const void *>(Img.Imports.data()) &&
               ImportCount == Img.Imports.size() &&
               StubCount == Img.ImportStubIndices.size() &&
               DataInCodeCount == Img.DataInCode.size() &&
               ContinuationCount == Img.ContinuationCodeStarts.size();
      }
    };
    ImportNameMemo ImportNames;

    bool readsFrom(const BinaryImage &Img, const DebugContext *Dbg) const {
      return Image == &Img && Debug == Dbg;
    }
    bool matches(const BinaryImage &Img, DebugContext *Dbg,
                 const SymbolInventory *CandidateInventory) const {
      return Image == &Img && Debug == Dbg &&
             Inventory.get() == CandidateInventory &&
             VerifiedEntries == Img.VerifiedFunctionEntries;
    }
  };

  static std::shared_ptr<ImageInputs>
  imageInputs(const BinaryImage &Img, DebugContext *Dbg,
              std::shared_ptr<const SymbolInventory> Inventory,
              const std::shared_ptr<Impl> &SymbolFacts,
              const std::shared_ptr<Impl> &SelectionFacts) {
    for (const auto &Kept : {SymbolFacts, SelectionFacts})
      if (Kept && Kept->Inputs->matches(Img, Dbg, Inventory.get()))
        return Kept->Inputs;
    return std::make_shared<ImageInputs>(Img, Dbg, std::move(Inventory));
  }

  const std::shared_ptr<ImageInputs> Inputs;
  /// The symbol inventory whose starts Entries are, if they are only those.
  const std::shared_ptr<const SymbolInventory> BuiltFrom;
  // Never changes, so the graph cache matches it by identity.
  const std::set<va_t> Entries;
  mutable pipeline_detail::CalleeFactsCache CalleeFacts;
  /// The image's call-register summaries once Pipeline::prepareCallSummaries
  /// solved them, for runs of the symbol inventory's starts: kept only in
  /// the inventory's facts, which a changed inventory replaces.
  std::shared_ptr<const pipeline_detail::ImageCallSummaries> CallSummaries;
  /// Whether warming found no room for another body.  Later pages lift each
  /// function once, for its callee facts.
  bool BodiesFull = false;
  InternalNoReturnIndex Callees;
  std::shared_ptr<X87CallGraphCache> Graphs;

  /// Entries are the inventory's starts when \p SymbolEntries is true.
  Impl(std::shared_ptr<ImageInputs> Inputs, std::set<va_t> Entries,
       bool RetainBodies, bool SymbolEntries, size_t RetentionLimit)
      : Inputs(std::move(Inputs)),
        BuiltFrom(SymbolEntries ? this->Inputs->Inventory : nullptr),
        Entries(std::move(Entries)),
        Callees(*this->Inputs->Image, &this->Entries, &this->Inputs->Targets,
                &this->Inputs->Roots, this->Inputs->Owners.get()),
        Graphs(createGraphCache(RetainBodies, RetentionLimit)) {}

  /// A cache of x87 call graphs for builders that borrow these facts: Graphs,
  /// and the one a run's jump-table rebuilds keep (buildLowIR).
  std::shared_ptr<X87CallGraphCache>
  createGraphCache(bool RetainBodies, size_t Limit = SIZE_MAX) const {
    return createX87CallGraphCache(
        &Callees, &Inputs->Targets, RetainBodies,
        {limits::kMaxPipelineCallGraphEntries,
         std::min(limits::kMaxPipelineCallGraphBytes, Limit),
         std::min(limits::kMaxPipelineCallBodyBytes, Limit)},
        &Entries, Inputs->X87FloatingImports);
  }

  /// The facts a selected-function run of a symbol start keeps (buildLowIR),
  /// with what every run reads of the image's names, runtime routines and
  /// catch continuations, read here rather than in the first run.
  static Impl &symbolFacts(const BinaryImage &Img, DebugContext *Dbg,
                           PipelineAnalysisCache &Cache) {
    const auto Inventory =
        PipelineAnalysisCache::SymbolInventory::of(Img, Cache);
    const std::vector<va_t> &CandidateEntries = Inventory->Starts;
    (void)Inventory->functionNames(Img);
    (void)Inventory->runtimeRoutineCalls(Img);
    (void)Inventory->fh4ContinuationCandidates(Img);
    // Facts for another symbol inventory serve no later run.
    if (!Cache.Facts ||
        !Cache.Facts->matches(Img, Dbg, CandidateEntries, Inventory.get()))
      Cache.Facts = std::make_shared<Impl>(
          imageInputs(Img, Dbg, Inventory, Cache.Facts, Cache.SelectionFacts),
          std::set<va_t>(CandidateEntries.begin(), CandidateEntries.end()),
          /*RetainBodies=*/true, /*SymbolEntries=*/true, Cache.RetentionLimit);
    else
      Cache.Facts->Callees.trimMemoizedProofs(
          limits::kMaxRetainedNoReturnAnswers);
    return *Cache.Facts;
  }

  /// \p CandidateEntries is sorted and holds each entry once. BuiltFrom
  /// permits the identity shortcut only when these are the inventory's starts.
  bool matches(const BinaryImage &Img, DebugContext *Dbg,
               llvm::ArrayRef<va_t> CandidateEntries,
               const SymbolInventory *Inventory) const {
    // Object identity is only a guard: the owner must retire this state on
    // reload/mutation. These two inventories can grow during const analysis,
    // and affect CFG boundaries, ownership and proof work charges.  Entries
    // read from the same inventory are its starts; a grown symbol table reads
    // another.
    return Inputs->matches(Img, Dbg, Inventory) &&
           ((BuiltFrom.get() == Inventory) ||
            std::equal(Entries.begin(), Entries.end(), CandidateEntries.begin(),
                       CandidateEntries.end()));
  }
};

std::shared_ptr<X87CallGraphCache>
Pipeline::x87CallGraphsForTesting(const PipelineAnalysisCache &Cache) {
  return Cache.Facts ? Cache.Facts->Graphs : nullptr;
}

void PipelineAnalysisCache::forgetPrototypes() {
  // Only the solve reads a debug context's prototypes (importPrototypeArguments
  // binds an export's).  The image inputs read its names and its library's
  // prototypes by name, which no declaration changes; callee effects
  // (summarizeRecoveredCallRegisters), no-return proofs and call graphs read
  // the bodies with those.
  for (const std::shared_ptr<Impl> &Kept : {Facts, SelectionFacts})
    if (Kept)
      Kept->CallSummaries.reset();
  ImportCounts.reset();
}

std::map<va_t, std::string> *
Pipeline::importAddressNames(const BinaryImage &Img,
                             PipelineAnalysisCache *Cache,
                             const std::set<va_t> **CallAddresses) {
  if (CallAddresses)
    *CallAddresses = nullptr;
  if (!Cache)
    return nullptr;
  // Facts and a selection can each hold image inputs. Prefer a memo that
  // already names this image's imports; otherwise fill the first inputs that
  // belong to it. HighIR removes whatever it adds before it returns.
  using InputsPtr = std::shared_ptr<PipelineAnalysisCache::Impl::ImageInputs>;
  InputsPtr Inputs;
  for (const std::shared_ptr<PipelineAnalysisCache::Impl> &Kept :
       {Cache->Facts, Cache->SelectionFacts}) {
    if (!Kept || !Kept->Inputs || Kept->Inputs->Image != &Img)
      continue;
    if (!Inputs)
      Inputs = Kept->Inputs;
    if (Kept->Inputs->ImportNames.matches(Img)) {
      Inputs = Kept->Inputs;
      break;
    }
  }
  if (!Inputs)
    return nullptr;
  PipelineAnalysisCache::Impl::ImageInputs::ImportNameMemo &Memo =
      Inputs->ImportNames;
  if (Memo.matches(Img)) {
    if (CallAddresses)
      *CallAddresses = Memo.CallAddresses.get();
    return Memo.Names.get();
  }
  auto Built = std::make_shared<std::map<va_t, std::string>>(
      Img.getImportAddressNames());
  auto Calls = std::make_shared<std::set<va_t>>();
  for (const auto &[Addr, Name] : *Built)
    Calls->insert(Calls->end(), Addr);
  Memo.Names.reset();
  Memo.ImportData = static_cast<const void *>(Img.Imports.data());
  Memo.ImportCount = Img.Imports.size();
  Memo.StubCount = Img.ImportStubIndices.size();
  Memo.DataInCodeCount = Img.DataInCode.size();
  Memo.ContinuationCount = Img.ContinuationCodeStarts.size();
  Memo.Names = std::move(Built);
  Memo.CallAddresses = std::move(Calls);
  if (CallAddresses)
    *CallAddresses = Memo.CallAddresses.get();
  return Memo.Names.get();
}

const std::set<va_t> &Pipeline::importCallAddressesOf(
    const BinaryImage &Img, PipelineAnalysisCache *Cache, std::set<va_t> &Own) {
  const std::set<va_t> *Kept = nullptr;
  importAddressNames(Img, Cache, &Kept);
  if (Kept)
    return *Kept;
  Own = importCallAddresses(Img);
  return Own;
}

namespace {
/// The starts of the image's function symbols that are not boundary
/// guesses, sorted and each once: the entries every run knows.  An image
/// holds tens of thousands, which a sorted vector gathers and compares with
/// the kept facts' far sooner than a set is built and torn down per run.
std::vector<va_t> symbolFunctionStarts(const BinaryImage &Img,
                                       const std::set<va_t> &BoundaryGuesses) {
  std::vector<va_t> Starts;
  Starts.reserve(Img.Symbols.size());
  // A fragment that continues another function (Img.ContinuationCodeStarts)
  // begins none, though a symbol names it (`foo.cold`).
  for (const auto &Sym : Img.Symbols)
    if (Sym.IsFunc && !BoundaryGuesses.count(Sym.Addr) &&
        !Img.isFunctionContinuationAt(Sym.Addr))
      Starts.push_back(Sym.Addr);
  llvm::sort(Starts);
  Starts.erase(std::unique(Starts.begin(), Starts.end()), Starts.end());
  return Starts;
}

} // namespace

PipelineAnalysisCache::SymbolInventory::SymbolInventory(
    const BinaryImage &Img, std::shared_ptr<const ImageCallIndexes> Calls)
    : BoundaryGuesses(Img.boundaryGuessFunctionStarts()),
      Starts(symbolFunctionStarts(Img, BoundaryGuesses)),
      ExportStarts(exportStarts(Img)), Fixups(Img), Calls(std::move(Calls)),
      RangeData(Img.KnownCodeRanges.data()),
      RangeCount(Img.KnownCodeRanges.size()),
      ContinuationCount(Img.ContinuationCodeStarts.size()),
      CodeNamedCount(Img.CodeNamedFunctionStarts.size()) {}

bool PipelineAnalysisCache::SymbolInventory::readFrom(
    const BinaryImage &Img) const {
  return Calls->readFrom(Img) && RangeData == Img.KnownCodeRanges.data() &&
         RangeCount == Img.KnownCodeRanges.size() &&
         ContinuationCount == Img.ContinuationCodeStarts.size() &&
         CodeNamedCount == Img.CodeNamedFunctionStarts.size();
}

const ExecutableCodeOwnerIndex *
PipelineAnalysisCache::SymbolInventory::existingCodeOwners(
    const PipelineAnalysisCache &Cache) const {
  for (const auto *Kept : {Cache.Facts.get(), Cache.SelectionFacts.get()})
    if (Kept && Kept->Inputs->Inventory.get() == this)
      return Kept->Inputs->Owners.get();
  return nullptr;
}

const std::map<va_t, std::string> &
PipelineAnalysisCache::SymbolInventory::functionNames(
    const BinaryImage &Img) const {
  assert(Calls->readFrom(Img));
  return Calls->functionNames();
}

const std::vector<std::pair<va_t, va_t>> &
PipelineAnalysisCache::SymbolInventory::fh4ContinuationCandidates(
    const BinaryImage &Img) const {
  if (!FH4ContinuationCandidates)
    FH4ContinuationCandidates = pipeline_detail::fh4ContinuationCandidates(Img);
  return *FH4ContinuationCandidates;
}

const std::map<va_t, Intrinsic> &
PipelineAnalysisCache::SymbolInventory::runtimeRoutineCalls(
    const BinaryImage &Img) const {
  if (!RuntimeRoutineCalls)
    RuntimeRoutineCalls = runtimeRoutineCallsOf(Img, Img.Arch);
  return *RuntimeRoutineCalls;
}

std::shared_ptr<const PipelineAnalysisCache::SymbolInventory>
PipelineAnalysisCache::SymbolInventory::of(const BinaryImage &Img,
                                           PipelineAnalysisCache &Cache) {
  if (!Cache.Inventory || !Cache.Inventory->readFrom(Img)) {
    const auto &Memo = Cache.CalleeSignatures;
    auto Calls = Memo ? Memo->callIndexes(Img)
                      : std::make_shared<const ImageCallIndexes>(Img);
    Cache.Inventory = std::make_shared<const SymbolInventory>(Img, Calls);
    if (Memo)
      Memo->InventoryCalls = Calls;
  }
  return Cache.Inventory;
}

const ItaniumVTableIndex &PipelineAnalysisCache::SymbolInventory::virtualTables(
    const BinaryImage &Img) const {
  if (!VirtualTables)
    VirtualTables.emplace(Img);
  return *VirtualTables;
}

namespace {
/// Keep what a run reads of each of \p Functions as a callee
/// (computeCallRegisterEffects), with only the function's own formatted
/// calls giving fixed arguments; a run whose other bodies give one of its
/// calls more takes the body again.  The cache keeps what it has room for.
void warmCalleeFacts(
    const BinaryImage &Img, const ReadOnlyBytesIndex &Fixups,
    llvm::ArrayRef<va_t> Functions,
    const std::shared_ptr<X87CallGraphCache> &Graphs,
    const std::set<va_t> &Entries, const libc::NoReturnTargetIndex &Targets,
    const InternalNoReturnIndex &Callees,
    const detail::AbsoluteRelocationRootIndex &Roots,
    const ExecutableCodeOwnerIndex &Owners,
    const libc::StackProbeIndex &StackProbes,
    const std::map<va_t, PointerVariableCallee> &PointerCallees,
    pipeline_detail::CalleeFactsCache &Known) {
  std::vector<va_t> Missing;
  for (va_t Entry : Functions)
    if (Img.isFunctionEntryCandidateAt(Entry) && !Known.find(Entry))
      Missing.push_back(Entry);
  if (Missing.empty())
    return;
  std::vector<std::shared_ptr<const CallRegisterBody>> Cached(Missing.size());
  std::vector<LowFunc> Built(Missing.size());
  std::vector<char> Taken(Missing.size(), 0);
  std::vector<uint64_t> Weights(Missing.size(), 0);
  for (size_t I = 0; I < Missing.size(); ++I) {
    const va_t End = Img.getFunctionMetadataEnd(Missing[I], &Owners);
    if (End != InvalidVA && End > Missing[I])
      Weights[I] = std::min<uint64_t>(End - Missing[I], 1u << 20);
  }
  std::vector<std::exception_ptr> Failures(Missing.size());
  parallelForEachWeighted(
      Weights,
      [&](auto Claim, size_t N) {
        ReadOnlyBytesScope ReadScope(Fixups);
        Decoder Dec;
        if (!Dec.init(Img))
          return;
        CFGBuilder Builder;
        Callees.configureCalleeBuilder(Builder);
        Builder.setStackProbeIndex(&StackProbes);
        Builder.setX87CallGraphCache(Graphs);
        for (size_t I; (I = Claim()) < N;)
          try {
            Cached[I] = CFGBuilder::cachedCallRegisterBody(
                Graphs, Img, Missing[I], &Entries, &Targets, &Callees, &Roots,
                &Owners);
            if (!Cached[I])
              Built[I] = Builder.build(Img, Dec, Missing[I],
                                       Img.getFunctionNameAt(Missing[I]));
            Taken[I] = 1;
          } catch (...) {
            Failures[I] = std::current_exception();
          }
      },
      1, std::min(workerThreadCount(), 4u));
  for (const std::exception_ptr &Failure : Failures)
    if (Failure)
      std::rethrow_exception(Failure);
  const auto LinuxCalls = Img.Arch == Arch::X64 ? x86LinuxCalls(Img) : nullptr;
  // computeCallRegisterEffects reads calls through pointer variables so.
  std::map<va_t, va_t> ArgumentSources;
  for (const auto &[Slot, Callee] : PointerCallees)
    ArgumentSources.emplace(Slot, Callee.ImportName.empty() ? Callee.LocalEntry
                                                            : Slot);
  for (size_t I = 0; I < Missing.size(); ++I) {
    if (!Taken[I])
      continue;
    const CallRegisterBodyView Body = Cached[I]
                                          ? CallRegisterBodyView(*Cached[I])
                                          : CallRegisterBodyView(Built[I]);
    auto Callee = std::make_shared<pipeline_detail::CalleeFacts>();
    Callee->FormattedReads = pipeline_detail::formattedCallReads(
        Img, Body, nullptr, LinuxCalls.get());
    std::map<va_t, GPRReadWidths> FixedCallReads;
    pipeline_detail::mergeFixedCallReads(FixedCallReads,
                                         Callee->FormattedReads);
    Callee->Effect = summarizeRecoveredCallRegisters(
        Img, Body, Targets, FixedCallReads, ArgumentSources, StackProbes,
        LinuxCalls.get());
    Callee->Consulted =
        pipeline_detail::consultedCallReads(Body.Blocks, FixedCallReads);
    Callee->Transfer = argumentTransfer(Img, Body);
    Callee->ForwardsToGuardDispatch = forwardsToGuardDispatch(Img, Body.Blocks);
    Known.insert(Missing[I], std::move(Callee), /*Evict=*/false);
  }
}
} // namespace

std::optional<AnalysisCacheWarmup>
Pipeline::warmAnalysisCache(const BinaryImage &Img, const PipelineOptions &Opts,
                            DebugContext *Dbg, llvm::ArrayRef<va_t> Functions) {
  if (!Opts.AnalysisCache)
    return std::nullopt;
  if (Img.Arch != Arch::X64) {
    // i386, AArch64 and ARM runs share those facts too (sharedAnalysisCache).
    if (Img.Arch == Arch::X86 || Img.Arch == Arch::AArch64 ||
        Img.Arch == Arch::ARM)
      PipelineAnalysisCache::Impl::symbolFacts(Img, Dbg, *Opts.AnalysisCache);
    // Where each call's setup gives its arguments, a restricted run reads
    // the signature bodies of the callees it leaves out. Those conversions
    // read the image's import counts and stack-slot identities, together with
    // the function-pointer variables' routines, independently of the current
    // selection's calls. Warming supplies those same declaration facts.
    const CallArgumentConvention *Convention =
        callArgumentConvention(Img.Arch, Img.abiFormat());
    if (!needsCallSignatureRecovery(Convention) || Img.IsRelocatable)
      return std::nullopt;
    PipelineAnalysisCache &Cache = *Opts.AnalysisCache;
    const std::map<va_t, PointerVariableCallee> PointerCallees =
        collectPointerVariableCallees(Img);
    PipelineResult Summaries;
    Summaries.KnownFunctionEntries = Opts.KnownFunctionEntries;
    // SharedValue::share() 持有一次构建的共享实例：后续每个 run 拷贝时
    // 只增加引用计数，不复制 map 内容。
    Summaries.CallArgumentSources.share(
        std::make_shared<const std::map<va_t, va_t>>(
            callArgumentSourcesOf(Img, PointerCallees)));
    setOmittedImportArguments(Img, Dbg, PointerCallees,
                              /*ExportStarts=*/nullptr, &Cache.ImportCounts,
                              Summaries);
    Summaries.CalleeSignatureMemo = Cache.calleeSignatures();
    return warmOmittedCallees(Img, Summaries, Functions);
  }
  // The entries a selected-function run of a symbol start knows (buildLowIR
  // below): its own entry adds nothing to them, so its run shares this state.
  PipelineAnalysisCache &Cache = *Opts.AnalysisCache;
  auto &Facts = PipelineAnalysisCache::Impl::symbolFacts(Img, Dbg, Cache);
  Facts.Inputs->Targets.clearMemoizedNames();
  const auto &Inputs = *Facts.Inputs;
  // Bodies and graphs serve the call proofs of the functions runs lift
  // themselves; a callee is read from its facts.  Once no body fits, a page
  // only lifts each function for its callee facts, once.
  CFGBuilder::CallGraphWarmup Warmup;
  if (!Facts.BodiesFull) {
    Warmup = CFGBuilder::warmCallGraphs(
        Facts.Graphs, Img, Functions, &Facts.Entries, &Inputs.Targets,
        &Facts.Callees, &Inputs.Roots, Inputs.Owners.get(),
        workerThreadCount());
    Facts.BodiesFull = Warmup.Full;
  }
  // Once the image's summaries are solved, runs of these entries read no
  // callee's facts.
  if (!Facts.CallSummaries)
    warmCalleeFacts(Img, Inputs.Inventory->Fixups, Functions, Facts.Graphs,
                    Facts.Entries, Inputs.Targets, Facts.Callees, Inputs.Roots,
                    *Inputs.Owners, Inputs.StackProbes, Inputs.PointerCallees,
                    Facts.CalleeFacts);
  return AnalysisCacheWarmup{Warmup.Retained, Facts.BodiesFull};
}

bool Pipeline::prepareCallSummaries(const BinaryImage &Img,
                                    const PipelineOptions &Opts,
                                    DebugContext *Dbg, bool *Solved) {
  if (Solved)
    *Solved = false;
  if (!Opts.AnalysisCache || Img.Arch != Arch::X64)
    return false;
  PipelineAnalysisCache &Cache = *Opts.AnalysisCache;
  auto &Facts = PipelineAnalysisCache::Impl::symbolFacts(Img, Dbg, Cache);
  if (Facts.CallSummaries)
    return true;
  Facts.Inputs->Targets.clearMemoizedNames();
  const auto &Inputs = *Facts.Inputs;
  const auto &Inventory = *Facts.Inputs->Inventory;
  // Every function is read as a run reads a callee, in address order, so
  // the summaries do not depend on which function a session decompiled
  // first.
  PipelineResult Whole;
  std::map<va_t, uint32_t> Callers;
  if (!computeCallRegisterEffects(
          Img, Inventory.Fixups, Facts.Entries, Inputs.Targets,
          Inputs.StackProbes, Facts.Callees, Inputs.Roots, Inputs.Owners.get(),
          Facts.Graphs, Inputs.PointerCallees, &Inputs.ArgumentSources,
          Facts.CalleeFacts, Dbg, &Inventory.functionNames(Img),
          &Inventory.ExportStarts,
          /*KeptImportCounts=*/nullptr, /*ImageSummaries=*/nullptr,
          /*WholeImage=*/true, Whole, /*SharedAnalysis=*/true, &Callers))
    return false;
  auto Summaries = pipeline_detail::imageCallSummariesOf(Img, std::move(Whole));
  // The callees most functions read first: a function's run reads its
  // direct callees' bodies, and shares those of the ones many call.
  std::vector<std::pair<uint32_t, va_t>> Ranked;
  Ranked.reserve(Callers.size());
  for (const auto &[Callee, Count] : Callers)
    Ranked.emplace_back(Count, Callee);
  llvm::stable_sort(
      Ranked, [](const auto &A, const auto &B) { return A.first > B.first; });
  Summaries.CalleesByCallers.reserve(Ranked.size());
  for (const auto &[Count, Callee] : Ranked)
    Summaries.CalleesByCallers.push_back(Callee);
  Facts.CallSummaries =
      std::make_shared<const pipeline_detail::ImageCallSummaries>(
          std::move(Summaries));
  // Runs of these entries read the summaries now, not each callee's facts.
  Facts.CalleeFacts.clear();
  if (Solved)
    *Solved = true;
  return true;
}

bool Pipeline::holdsCallSummaries(const BinaryImage &Img,
                                  const PipelineOptions &Opts,
                                  const DebugContext *Dbg) {
  if (!Opts.AnalysisCache || !Opts.AnalysisCache->Facts)
    return false;
  const auto &Facts = *Opts.AnalysisCache->Facts;
  return Facts.CallSummaries && Facts.Inputs->readsFrom(Img, Dbg);
}

std::optional<AnalysisCacheWarmup> Pipeline::prefillCalleeSignatures(
    const BinaryImage &Img, const PipelineOptions &Opts, DebugContext *Dbg,
    size_t First, size_t Count, std::optional<size_t> &Next) {
  Next.reset();
  if (!Opts.AnalysisCache || Img.Arch != Arch::X64)
    return std::nullopt;
  PipelineAnalysisCache &Cache = *Opts.AnalysisCache;
  auto &Facts = PipelineAnalysisCache::Impl::symbolFacts(Img, Dbg, Cache);
  if (!Facts.CallSummaries)
    return std::nullopt;
  // What a run of a symbol start reads its callees under
  // (computeCallRegisterEffects): the image's summaries, the routines its
  // function-pointer variables start at, and its imports' declarations.
  PipelineResult Summaries;
  Summaries.CallArgumentSources = Facts.Inputs->ArgumentSources;
  setOmittedImportArguments(Img, Dbg, Facts.Inputs->PointerCallees,
                            &Facts.Inputs->Inventory->ExportStarts,
                            &Cache.ImportCounts, Summaries);
  pipeline_detail::applyImageCallSummaries(*Facts.CallSummaries, Summaries);
  Summaries.CalleeSignatureMemo = Cache.calleeSignatures();
  const std::vector<va_t> &Order = Facts.CallSummaries->CalleesByCallers;
  // Past the order the cursor steps the image-wide solve of the bodies read
  // (stepGlobalCalleeSignatures) until it completes.
  if (First >= Order.size()) {
    static const std::map<va_t, std::string> NoNames;
    const std::map<va_t, std::string> *Names = importAddressNames(Img, &Cache);
    if (!stepGlobalCalleeSignatures(Img, Summaries, Names ? *Names : NoNames,
                                    Count))
      Next = First + 1;
    return AnalysisCacheWarmup{};
  }
  Count = std::min(Count, Order.size() - First);
  const AnalysisCacheWarmup Warmup = prefillOmittedCallees(
      Img, Summaries, llvm::ArrayRef<va_t>(Order).slice(First, Count));
  if (!Warmup.Full && First + Count < Order.size())
    Next = First + Count;
  else if (solvesGlobalCalleeSignatures(Img, Summaries))
    Next = Order.size();
  return Warmup;
}

void Pipeline::buildLowIR(
    const BinaryImage &Img,
    const std::vector<std::pair<va_t, std::string>> &Candidates,
    const PipelineOptions &Opts, DebugContext *Dbg, PipelineResult &Result) {
  const size_t Total = Candidates.size();
  std::vector<LowFunc> AllLow(Total);
  const auto AnalysisSelection =
      pipeline_detail::analysisRegistrationSelection(Img, Opts);
  // Detected candidates plus every confirmed function-symbol start. Selecting
  // bodies must not change their boundaries: one unwind range can cover
  // independently callable entries, including address-taken ones. CFGBuilder
  // also queries
  // RuntimeFunctionAddrs / KnownCodeRanges / ExceptionMetadata live so a
  // tail `jmp` to `_report_gsfailure` still becomes call+ret.
  // A padding-boundary guess is not a tail-call target: MSVC separates
  // hot/cold chunks of one function with the same int3 padding, and a jump
  // into such a chunk must keep its code in the jumping function.
  // The same symbol inventory owns both full-image and selected-function CFGs;
  // unselected bodies need not be lifted to preserve their entry boundaries.
  const bool Restricted =
      !Opts.OnlyFunctionEntries.empty() || Opts.MaxFunctions != 0;
  PipelineAnalysisCache LocalCache;
  PipelineAnalysisCache *Shared = sharedAnalysisCache(Img, Opts);
  PipelineAnalysisCache &Cache = Shared ? *Shared : LocalCache;
  const auto Inventory = PipelineAnalysisCache::SymbolInventory::of(Img, Cache);
  const std::set<va_t> &BoundaryGuesses = Inventory->BoundaryGuesses;
  const std::vector<va_t> &SymbolStarts = Inventory->Starts;
  std::vector<va_t> Added;
  const auto Add = [&](va_t Entry) {
    if (!Img.isFunctionEntryCandidateAt(Entry))
      return;
    if (!std::binary_search(SymbolStarts.begin(), SymbolStarts.end(), Entry))
      Added.push_back(Entry);
  };
  for (const auto &C : Candidates)
    if (!BoundaryGuesses.count(C.first))
      Add(C.first);
  if (Opts.OnlyFunctionEntries.empty()) {
    // A chained-unwind continuation is part of its parent function: a jump
    // to it must be followed, not modeled as a tail call to a missing one.
    for (const auto &[Start, End] : Img.KnownCodeRanges) {
      (void)End;
      if (Start != 0 && Img.hasKnownFunctionEntryAt(Start))
        Add(Start);
    }
  }
  const bool AddsEntries = !Added.empty();
  std::vector<va_t> MergedEntries;
  if (AddsEntries) {
    llvm::sort(Added);
    Added.erase(std::unique(Added.begin(), Added.end()), Added.end());
    MergedEntries.reserve(SymbolStarts.size() + Added.size());
    std::merge(SymbolStarts.begin(), SymbolStarts.end(), Added.begin(),
               Added.end(), std::back_inserter(MergedEntries));
  }
  const std::vector<va_t> &CandidateEntries =
      AddsEntries ? MergedEntries : SymbolStarts;
  // A selection that is not a symbol start adds its own entry and keys other
  // facts, kept beside the symbol inventory's rather than in their place.
  std::shared_ptr<PipelineAnalysisCache::Impl> &Kept =
      AddsEntries ? Cache.SelectionFacts : Cache.Facts;
  if (!Kept || !Kept->matches(Img, Dbg, CandidateEntries, Inventory.get()))
    Kept = std::make_shared<PipelineAnalysisCache::Impl>(
        PipelineAnalysisCache::Impl::imageInputs(
            Img, Dbg, Inventory, Cache.Facts, Cache.SelectionFacts),
        std::set<va_t>(CandidateEntries.begin(), CandidateEntries.end()),
        Restricted, /*SymbolEntries=*/!AddsEntries, Cache.RetentionLimit);
  else {
    // Earlier runs' no-return answers hold for the same facts, and replaying
    // a retained body asks them again; the screening data behind them does
    // not accumulate.  Lazy names are resolved again each run.
    Kept->Callees.trimMemoizedProofs(limits::kMaxRetainedNoReturnAnswers);
  }
  const auto &Facts = *Kept;
  Facts.Inputs->Targets.clearMemoizedNames();
  const auto &Inputs = *Facts.Inputs;
  const auto &FuncEntries = Facts.Entries;
  const auto &NoReturnTargets = Inputs.Targets;
  const auto &AbsoluteRelocationRoots = Inputs.Roots;
  const auto *CodeOwnerIndex = Inputs.Owners.get();
  const auto &NoReturnCallees = Facts.Callees;
  const auto &X87Graphs = Facts.Graphs;
  // A small selected-function batch runs inline. Give its independent call
  // proofs the otherwise unused worker quota; parallel CFG batches and the
  // extra-callee frontier keep their existing outer parallelism.
  const unsigned X87ProofThreads = Total < limits::kMinParallelIRWorkItems
                                       ? std::min(workerThreadCount(), 4u)
                                       : 1;

  std::vector<uint64_t> Weight(
      Total, ::neverd::limits::pipeline::kPipelineLowIRMaxDecodeWeight);
  for (size_t I = 0; I + 1 < Total; ++I) {
    uint64_t Gap = Candidates[I + 1].first - Candidates[I].first;
    Weight[I] = std::min(
        Gap, ::neverd::limits::pipeline::kPipelineLowIRMaxDecodeWeight);
  }

  // Registration stack proofs repeat the same fresh query for one callee from
  // many callers. The image does not change during these builds, so their
  // recorded answers, replayed with their work, are the fresh ones.
  RegistrationStackPopMemo StackPops(Img);
  RegistrationLeafPrefixMemo LeafPrefixes(Img);
  // An ordinary build asks the x87 call graph of each callee it calls, and a
  // graph not yet kept lifts the callee again, often while the callee's own
  // build is still running in the batch: on a switch-heavy x64 image those
  // second lifts took about a tenth of the whole run's CPU in this pass
  // alone.  A batch run in one thread lifts each called function twice the
  // same way, once for its first caller's graph and once for itself (42% of
  // pcre2_match.o's CPU went to its matcher's second lift).  An x64 batch of
  // any size therefore first builds every function without the x87 fixup,
  // which asks no graph, each build keeping the graph its callers will ask
  // for (buildDeferringX87).  A second pass keeps each body the fixup would
  // leave unchanged and builds the rest again, reading the graphs kept.  A
  // batch whose facts keep callee bodies (a selected run's) keeps its single
  // pass, as buildDeferringX87 decides: those bodies come from the graph
  // builds the first pass leaves out.
  const bool DeferX87Fixup = Img.Arch == Arch::X64 && X87Graphs;
  std::vector<std::optional<CFGBuilder::DeferredX87Build>> Deferred(
      DeferX87Fixup ? Total : 0);
  // An unnamed selection normally adds just itself. For non-object PE32
  // the raw projection only uses the ordered lookup height for table work;
  // a private proof charging the exact count excludes its graph. The max
  // with unchanged image inventories preserves equality of these heights.
  const auto LookupHeight = [](size_t N) {
    return N > 1 ? std::bit_width(N - 1) : 0;
  };
  const bool BorrowSymbolGraphs =
      Added.size() == 1 && Img.Arch == Arch::X86 && Img.isCOFF() &&
      !Img.IsRelocatable && Img.Bits == Bitness::Bits32 && Cache.Facts &&
      Cache.Facts->Inputs == Facts.Inputs &&
      Cache.Facts->BuiltFrom == Inventory &&
      LookupHeight(SymbolStarts.size()) == LookupHeight(FuncEntries.size());
  const auto configure = [&](CFGBuilder &LocalCFG) {
    if (BorrowSymbolGraphs) {
      LocalCFG.X87SymbolGraphs = Cache.Facts->Graphs.get();
      LocalCFG.ExtraX87Entry = Added.front();
    }
    LocalCFG.setAnalysisRecoveryEnabled(Opts.allowsAnalysisRecovery());
    NoReturnCallees.configureCalleeBuilder(LocalCFG);
    LocalCFG.setStackProbeIndex(&Inputs.StackProbes);
    LocalCFG.setX87CallGraphCache(X87Graphs);
    LocalCFG.setX87CallProofThreads(X87ProofThreads);
  };
  // Which candidates' bodies are the machine-faithful attempt of a selected
  // SEH scope table; each worker writes only its own candidates.
  std::vector<uint8_t> MachineSEH(Total, 0);
  const auto build = [&](CFGBuilder &Builder, Decoder &Dec, size_t I) {
    const auto &[Entry, Name] = Candidates[I];
    const bool CxxTries = AnalysisSelection.SelectedCxxTries.count(Entry);
    MachineSEH[I] = 0;
    if (CxxTries || AnalysisSelection.SelectedSEHScopes.count(Entry)) {
      // Resolve selected catches and scopes using the same roots and
      // continuation policy as this pass, with tentative stack and
      // control-flow recovery disabled.
      Builder.setAnalysisRecoveryEnabled(false);
      auto Machine = Builder.build(Img, Dec, Entry, Name);
      Builder.setAnalysisRecoveryEnabled(true);
      const auto &States = Machine.RegistrationStates;
      // Runtime object access includes the frame lifetime, catch objects and
      // callback states. The structurer also needs native call-frame effects.
      // Native scope lowering needs the chain, callback and incoming-frame
      // proofs its emitter checks.
      const bool Proved =
          States &&
          (CxxTries ? States->RuntimeObjectAccessesComplete &&
                          States->CallFrameEffectsComplete &&
                          States->CxxContinuationsComplete
                    : !States->RequiresOriginalProcess && States->Complete &&
                          States->CallbackStatesComplete &&
                          States->RegistrationLifetimeComplete &&
                          States->ChainOperationsComplete &&
                          States->IncomingFrameAccessesComplete);
      if (!Machine.AnalysisOnly && Machine.hasCompleteLiftCoverage() &&
          Machine.UnprovenReturnAddresses.empty() && Proved) {
        MachineSEH[I] = !CxxTries;
        return Machine;
      }
    }
    return Builder.build(Img, Dec, Entry, Name);
  };
  const auto finish = [&](size_t I) {
    pipeline_detail::prepareAnalysisBody(Img, Opts, AnalysisSelection.Callbacks,
                                         AllLow[I]);
    trimFuncStorage(AllLow[I]);
  };
  parallelForEachWeighted(Weight, [&](auto Claim, size_t N) {
    ReadOnlyBytesScope ReadScope(Inventory->Fixups);
    RegistrationStackPopMemoScope StackPopScope(StackPops);
    RegistrationLeafPrefixMemoScope LeafPrefixScope(LeafPrefixes);
    Decoder LocalDec;
    if (!LocalDec.init(Img))
      return;
    CFGBuilder LocalCFG;
    configure(LocalCFG);
    for (size_t I; (I = Claim()) < N;) {
      // Only the initial default construction may reuse a complete body.
      // Module table arbitration and continuation closure below still rebuild
      // with their own protected roots and policies.
      auto Cached = CFGBuilder::cachedDefaultFunction(
          X87Graphs, Img, Candidates[I].first, Candidates[I].second,
          &FuncEntries, &NoReturnTargets, &NoReturnCallees,
          &AbsoluteRelocationRoots, CodeOwnerIndex);
      if (!Cached && DeferX87Fixup) {
        Deferred[I] = CFGBuilder::buildDeferringX87(
            X87Graphs, Img, LocalDec, Candidates[I].first, Candidates[I].second,
            &FuncEntries, &NoReturnTargets, &NoReturnCallees,
            &AbsoluteRelocationRoots, CodeOwnerIndex);
        if (Deferred[I])
          continue;
      }
      AllLow[I] = Cached ? std::move(*Cached) : build(LocalCFG, LocalDec, I);
      finish(I);
    }
  });
  if (DeferX87Fixup)
    parallelForEachWeighted(Weight, [&](auto Claim, size_t N) {
      ReadOnlyBytesScope ReadScope(Inventory->Fixups);
      RegistrationStackPopMemoScope StackPopScope(StackPops);
      RegistrationLeafPrefixMemoScope LeafPrefixScope(LeafPrefixes);
      Decoder LocalDec;
      if (!LocalDec.init(Img))
        return;
      CFGBuilder LocalCFG;
      configure(LocalCFG);
      for (size_t I; (I = Claim()) < N;) {
        if (!Deferred[I])
          continue;
        AllLow[I] =
            CFGBuilder::deferredBuildStandsIn(
                X87Graphs, Img, *Deferred[I], &FuncEntries, &NoReturnTargets,
                &NoReturnCallees, &AbsoluteRelocationRoots, CodeOwnerIndex)
                ? std::move(Deferred[I]->Func)
                : LocalCFG.build(Img, LocalDec, Candidates[I].first,
                                 Candidates[I].second);
        Deferred[I].reset();
        finish(I);
      }
    });
  if (Opts.X87GraphBuildsForTesting)
    *Opts.X87GraphBuildsForTesting +=
        CFGBuilder::x87CallGraphBuildsForTesting(X87Graphs);

  std::vector<std::set<va_t>> EverPublishedJumpTableBranchHistory(Total);
  for (size_t I = 0; I < Total; ++I)
    EverPublishedJumpTableBranchHistory[I].insert(
        AllLow[I].EverPublishedJumpTableBranchAddresses.begin(),
        AllLow[I].EverPublishedJumpTableBranchAddresses.end());

  // Per-function recovery cannot see a later function that independently
  // reads or escapes one of its table's relocation slots.  Resolve that
  // module-wide veto after every provisional LowFunc exists, then rebuild only
  // affected owners with a frozen protected set.  Protection is monotone:
  // preserve/unknown evidence always dominates suppression, and rebuilding an
  // owner restores the corresponding relocation CFG roots as well as the LLVM
  // mirror field.  Iterate because a restored root can expose another
  // occurrence, but never let a later pass retract protection.
  std::set<va_t> ProtectedRelocationSlots;
  std::set<va_t> UnsafeJumpTableBranches;
  bool PreservePotentialJumpTableBranches = false;
  std::map<va_t, std::set<va_t>> ContinuationRootsByOwner;
  std::map<va_t, std::set<va_t>> BaselineOrdinaryRoots;
  for (const auto &Function : AllLow)
    BaselineOrdinaryRoots[Function.Entry] =
        Function.OrdinaryModuleAnalysisRoots;
  std::map<va_t, std::vector<LowCxxContinuationEntryEvidence>>
      StableCxxContinuationEntriesByOwner;
  std::map<va_t, std::vector<LowSEHLocalUnwindEvidence>>
      StableLocalUnwindsByOwner;
  std::vector<std::vector<LowCxxContinuationExitEvidence>>
      StableCxxContinuationExitsByFunction;
  std::vector<bool> StableCxxContinuationExitAnalysisCompleteByFunction;
  bool HasStableCxxContinuationExitSnapshot = false;
  auto clearStableCxxContinuationExitSnapshot = [&]() {
    StableCxxContinuationEntriesByOwner.clear();
    StableLocalUnwindsByOwner.clear();
    StableCxxContinuationExitsByFunction.clear();
    StableCxxContinuationExitAnalysisCompleteByFunction.clear();
    HasStableCxxContinuationExitSnapshot = false;
  };
  // Continuation discovery need not change any body. The same immutable
  // AllLow then has the same module arbitration, including budget refusals.
  // Keep one result within this run; every body replacement below retires it
  // before parallel builders can change its inputs. Image publication occurs
  // only after both fixed points finish.
  std::optional<ModuleJumpTableArbitration> CachedArbitration;
  auto arbitrationForCurrentBodies =
      [&]() -> const ModuleJumpTableArbitration & {
    if (!CachedArbitration)
      CachedArbitration = collectModuleJumpTableArbitration(
          Img, AllLow, Opts.JumpTableEvidenceBudgetForTesting,
          Inputs.DataPointers, FuncEntries);
    return *CachedArbitration;
  };
  // Rebuilt owners build under this run's protected relocation slots, and
  // their x87 graphs and answers hold for those slots alone.  They keep them
  // in a cache of their own: the facts' cache keeps one context, and theirs
  // would replace every graph and answer the image's later runs read.
  std::shared_ptr<X87CallGraphCache> RebuildGraphs;
  // What each function's last rebuild read besides the image and the run's
  // fixed indexes.  A build is a function of these (its memos replay the
  // work they record), so a function asked to rebuild under the inputs of
  // its last rebuild already holds the body that build would make.  The
  // slot, branch and history sets only grow during the run, so equal sizes
  // are equal sets; continuation roots can be withdrawn, so they are kept
  // whole.  The initial lift reads none of these sets and never matches.
  struct RebuildInputs {
    size_t ProtectedSlots;
    size_t UnsafeBranches;
    bool PreservePotentialBranches;
    std::optional<std::set<va_t>> ContinuationRoots;
    size_t PublishedHistory;
    bool operator==(const RebuildInputs &) const = default;
  };
  std::vector<std::optional<RebuildInputs>> LastRebuildInputs(Total);
  auto rebuildFunctions = [&](const std::vector<bool> &Rebuild) {
    std::vector<std::optional<RebuildInputs>> Stale(Total);
    size_t StaleCount = 0;
    for (size_t I = 0; I < Total; ++I) {
      if (!Rebuild[I])
        continue;
      const auto Continuations =
          ContinuationRootsByOwner.find(Candidates[I].first);
      RebuildInputs Next{
          ProtectedRelocationSlots.size(), UnsafeJumpTableBranches.size(),
          PreservePotentialJumpTableBranches,
          Continuations == ContinuationRootsByOwner.end()
              ? std::nullopt
              : std::optional<std::set<va_t>>(Continuations->second),
          EverPublishedJumpTableBranchHistory[I].size()};
      if (LastRebuildInputs[I] == Next)
        continue;
      Stale[I] = std::move(Next);
      ++StaleCount;
    }
    if (Opts.RebuiltFunctionsForTesting)
      *Opts.RebuiltFunctionsForTesting += StaleCount;
    if (!StaleCount)
      return;
    CachedArbitration.reset();
    if (!RebuildGraphs)
      RebuildGraphs = Facts.createGraphCache(/*RetainBodies=*/false);
    parallelForEachWeighted(Weight, [&](auto Claim, size_t N) {
      ReadOnlyBytesScope ReadScope(Inventory->Fixups);
      RegistrationStackPopMemoScope StackPopScope(StackPops);
      RegistrationLeafPrefixMemoScope LeafPrefixScope(LeafPrefixes);
      Decoder LocalDec;
      if (!LocalDec.init(Img))
        return;
      CFGBuilder LocalCFG;
      LocalCFG.setAnalysisRecoveryEnabled(Opts.allowsAnalysisRecovery());
      NoReturnCallees.configureCalleeBuilder(LocalCFG);
      LocalCFG.setStackProbeIndex(&Inputs.StackProbes);
      LocalCFG.setX87CallGraphCache(RebuildGraphs);
      LocalCFG.setX87CallProofThreads(X87ProofThreads);
      LocalCFG.setProtectedJumpTableRelocationSlots(&ProtectedRelocationSlots);
      LocalCFG.setUnsafeJumpTableBranches(&UnsafeJumpTableBranches);
      LocalCFG.setPreservePotentialJumpTableBranches(
          PreservePotentialJumpTableBranches);
      for (size_t I; (I = Claim()) < N;) {
        if (!Stale[I])
          continue;
        auto Continuations = ContinuationRootsByOwner.find(Candidates[I].first);
        LocalCFG.setCrossFunctionContinuationRoots(
            Continuations == ContinuationRootsByOwner.end()
                ? nullptr
                : &Continuations->second);
        LocalCFG.setPreviouslyPublishedJumpTableBranches(
            &EverPublishedJumpTableBranchHistory[I]);
        AllLow[I] = build(LocalCFG, LocalDec, I);
        pipeline_detail::prepareAnalysisBody(
            Img, Opts, AnalysisSelection.Callbacks, AllLow[I]);
        EverPublishedJumpTableBranchHistory[I].insert(
            AllLow[I].EverPublishedJumpTableBranchAddresses.begin(),
            AllLow[I].EverPublishedJumpTableBranchAddresses.end());
        trimFuncStorage(AllLow[I]);
        LastRebuildInputs[I] = std::move(Stale[I]);
      }
    });
  };

  const std::vector<bool> RebuildAll(Total, true);
  bool ArbitrationStable = false;
  bool PreserveAllRelocationSlots = false;
  const size_t MaxArbitrationPasses = limits::kMaxJumpTableEvidenceWork + 1;
  for (size_t Pass = 0; Pass < MaxArbitrationPasses; ++Pass) {
    ModuleJumpTableArbitration Discovered = arbitrationForCurrentBodies();
    if (!Discovered.AnalysisComplete) {
      ProtectedRelocationSlots.insert(
          Discovered.ProtectedRelocationSlots.begin(),
          Discovered.ProtectedRelocationSlots.end());
      UnsafeJumpTableBranches.insert(Discovered.UnsafeBranches.begin(),
                                     Discovered.UnsafeBranches.end());
      PreserveAllRelocationSlots = true;
      break;
    }
    std::vector<va_t> NewlyProtected;
    std::set_difference(Discovered.ProtectedRelocationSlots.begin(),
                        Discovered.ProtectedRelocationSlots.end(),
                        ProtectedRelocationSlots.begin(),
                        ProtectedRelocationSlots.end(),
                        std::back_inserter(NewlyProtected));
    std::vector<va_t> NewlyUnsafe;
    std::set_difference(
        Discovered.UnsafeBranches.begin(), Discovered.UnsafeBranches.end(),
        UnsafeJumpTableBranches.begin(), UnsafeJumpTableBranches.end(),
        std::back_inserter(NewlyUnsafe));
    if (NewlyProtected.empty() && NewlyUnsafe.empty()) {
      ArbitrationStable = true;
      break;
    }
    ProtectedRelocationSlots.insert(NewlyProtected.begin(),
                                    NewlyProtected.end());
    UnsafeJumpTableBranches.insert(NewlyUnsafe.begin(), NewlyUnsafe.end());

    std::vector<bool> Rebuild(Total, false);
    for (size_t I = 0; I < Total; ++I)
      for (const JumpTable &JT : AllLow[I].JumpTables)
        if (std::find(NewlyUnsafe.begin(), NewlyUnsafe.end(), JT.InsnAddr) !=
                NewlyUnsafe.end() ||
            std::any_of(
                NewlyProtected.begin(), NewlyProtected.end(),
                [&](va_t Slot) { return JT.suppressesRelocationSlot(Slot); })) {
          Rebuild[I] = true;
          break;
        }
    if (std::none_of(Rebuild.begin(), Rebuild.end(),
                     [](bool Value) { return Value; })) {
      ArbitrationStable = true;
      break;
    }

    rebuildFunctions(Rebuild);
  }
  if (!ArbitrationStable || PreserveAllRelocationSlots) {
    // A budget/iteration failure is uncertainty, not absence of consumers.
    // Disable relocation suppression module-wide and rebuild every candidate
    // once so the public CFG and LLVM mirror agree on the same fail-closed
    // decision, including tables discovered only through restored roots.
    ProtectedRelocationSlots.insert(Img.CodePtrRelocSlots.begin(),
                                    Img.CodePtrRelocSlots.end());
    PreservePotentialJumpTableBranches = true;
    bool FallbackStable = false;
    for (size_t Pass = 0; Pass < limits::kMaxMultiStageRetries; ++Pass) {
      // Restoring every relocation root may expose functions/tables that were
      // absent from the pre-fallback snapshot.  Rebuild first, then discover
      // every newly visible writable owner and repeat so its branch receives
      // the independent do-not-tailcall / trap identity as well.
      rebuildFunctions(RebuildAll);
      std::vector<va_t> NewlyUnsafe;
      for (const LowFunc &Func : AllLow)
        for (const JumpTable &JT : Func.JumpTables) {
          ModuleJumpTableOwner Owner;
          Owner.StorageRanges = JT.StorageRanges;
          Owner.PhysicalIdentityRanges = physicalOwnerRanges(Img, JT);
          if (storageMayBeWritable(Img, Owner, Func.Entry) &&
              !UnsafeJumpTableBranches.count(JT.InsnAddr))
            NewlyUnsafe.push_back(JT.InsnAddr);
        }
      std::sort(NewlyUnsafe.begin(), NewlyUnsafe.end());
      NewlyUnsafe.erase(std::unique(NewlyUnsafe.begin(), NewlyUnsafe.end()),
                        NewlyUnsafe.end());
      if (NewlyUnsafe.empty()) {
        FallbackStable = true;
        break;
      }
      UnsafeJumpTableBranches.insert(NewlyUnsafe.begin(), NewlyUnsafe.end());
    }
    if (!FallbackStable) {
      // The set is monotone, so one final rebuild publishes every unsafe
      // identity discovered within the bounded loop.  Any unresolved marked
      // branch still remains an INDIR_BR and traps in LLVM/HighIR.
      rebuildFunctions(RebuildAll);
    }
  }

  auto clearContinuationRoots = [&]() {
    if (ContinuationRootsByOwner.empty())
      return;
    std::vector<bool> Rebuild(Total, false);
    for (size_t I = 0; I < Total; ++I)
      Rebuild[I] = ContinuationRootsByOwner.count(Candidates[I].first) != 0;
    ContinuationRootsByOwner.clear();
    rebuildFunctions(Rebuild);
  };
  auto closeEHContinuations = [&]() {
    clearStableCxxContinuationExitSnapshot();
    for (size_t Pass = 0; Pass < limits::kMaxMultiStageRetries; ++Pass) {
      EHContinuationRootDiscovery Discovered =
          collectWindowsEHContinuationRoots(
              Img, AllLow, FuncEntries,
              Opts.EHContinuationEvidenceBudgetForTesting,
              Opts.OnlyFunctionEntries.empty() && !Opts.MaxFunctions &&
                  Opts.FunctionEdits.empty(),
              Shared ? &Inventory->fh4ContinuationCandidates(Img) : nullptr,
              Inputs.SEHWritable.get(), Opts.usesSourceDeclarations());
      if (!Discovered.AnalysisComplete) {
        clearContinuationRoots();
        return false;
      }

      // Recompute the complete owner map on every round.  Adding a disconnected
      // root can expose an alternate return path or a conflicting address
      // materialization, so previously accepted evidence is not intrinsically
      // monotone.  Exact replacement makes the transaction retractable; an
      // oscillation is bounded below and ultimately restores the root-free
      // baseline rather than publishing a stale union.
      if (Discovered.RootsByOwner == ContinuationRootsByOwner) {
        if (Discovered.CxxContinuationExitsByFunction.size() != Total ||
            Discovered.CxxContinuationExitAnalysisCompleteByFunction.size() !=
                Total) {
          clearContinuationRoots();
          return false;
        }
        StableCxxContinuationExitsByFunction =
            std::move(Discovered.CxxContinuationExitsByFunction);
        StableCxxContinuationEntriesByOwner =
            std::move(Discovered.EntriesByOwner);
        StableLocalUnwindsByOwner = std::move(Discovered.LocalUnwindsByOwner);
        StableCxxContinuationExitAnalysisCompleteByFunction =
            std::move(Discovered.CxxContinuationExitAnalysisCompleteByFunction);
        HasStableCxxContinuationExitSnapshot = true;
        return true;
      }

      std::vector<bool> Rebuild(Total, false);
      for (size_t I = 0; I < Total; ++I) {
        const va_t Owner = Candidates[I].first;
        const auto Old = ContinuationRootsByOwner.find(Owner);
        const auto Next = Discovered.RootsByOwner.find(Owner);
        if (Old == ContinuationRootsByOwner.end() &&
            Next == Discovered.RootsByOwner.end())
          continue;
        if (Old == ContinuationRootsByOwner.end() ||
            Next == Discovered.RootsByOwner.end() ||
            Old->second != Next->second)
          Rebuild[I] = true;
      }
      ContinuationRootsByOwner = std::move(Discovered.RootsByOwner);
      rebuildFunctions(Rebuild);
    }

    // A bounded least-fixed-point that did not converge is not a partial
    // certificate.  Withdraw every inferred root and restore the owners from
    // their ordinary entry/EH metadata before later stages inspect them.
    clearContinuationRoots();
    clearStableCxxContinuationExitSnapshot();
    return false;
  };

  // Continuation blocks can expose a table consumer that was absent from the
  // entry-only baseline.  If that changes module arbitration, withdraw all EH
  // roots, rebuild the baseline under the new monotone protection set, and
  // compute the least fixed point again.  No provisional code reference is
  // published to BinaryImage during these rounds.
  bool ContinuationAndArbitrationStable = false;
  for (size_t Pass = 0; Pass < limits::kMaxMultiStageRetries; ++Pass) {
    if (!closeEHContinuations()) {
      ContinuationAndArbitrationStable = true;
      break;
    }
    ModuleJumpTableArbitration Discovered = arbitrationForCurrentBodies();
    if (!Discovered.AnalysisComplete) {
      clearStableCxxContinuationExitSnapshot();
      clearContinuationRoots();
      ProtectedRelocationSlots.insert(Img.CodePtrRelocSlots.begin(),
                                      Img.CodePtrRelocSlots.end());
      UnsafeJumpTableBranches.insert(Discovered.UnsafeBranches.begin(),
                                     Discovered.UnsafeBranches.end());
      PreservePotentialJumpTableBranches = true;
      rebuildFunctions(RebuildAll);
      ContinuationAndArbitrationStable = true;
      break;
    }

    std::vector<va_t> NewlyProtected;
    std::set_difference(Discovered.ProtectedRelocationSlots.begin(),
                        Discovered.ProtectedRelocationSlots.end(),
                        ProtectedRelocationSlots.begin(),
                        ProtectedRelocationSlots.end(),
                        std::back_inserter(NewlyProtected));
    std::vector<va_t> NewlyUnsafe;
    std::set_difference(
        Discovered.UnsafeBranches.begin(), Discovered.UnsafeBranches.end(),
        UnsafeJumpTableBranches.begin(), UnsafeJumpTableBranches.end(),
        std::back_inserter(NewlyUnsafe));
    if (NewlyProtected.empty() && NewlyUnsafe.empty()) {
      ContinuationAndArbitrationStable = true;
      break;
    }

    ProtectedRelocationSlots.insert(NewlyProtected.begin(),
                                    NewlyProtected.end());
    UnsafeJumpTableBranches.insert(NewlyUnsafe.begin(), NewlyUnsafe.end());
    clearStableCxxContinuationExitSnapshot();
    ContinuationRootsByOwner.clear();
    rebuildFunctions(RebuildAll);
  }
  if (!ContinuationAndArbitrationStable) {
    clearStableCxxContinuationExitSnapshot();
    clearContinuationRoots();
  }

  // Publish one immutable occurrence batch only after both the continuation
  // closure and module table arbitration agree on this exact AllLow snapshot.
  // Until this point every discovery result is pipeline-local and retractable;
  // any failure above leaves every function visibly unanalysed.
  for (LowFunc &Function : AllLow) {
    Function.CxxContinuationExits.clear();
    Function.CxxContinuationEntries.clear();
    Function.SEHLocalUnwindContinuations.clear();
    Function.CxxContinuationExitAnalysisComplete = false;
  }
  if (ContinuationAndArbitrationStable &&
      HasStableCxxContinuationExitSnapshot &&
      StableCxxContinuationExitsByFunction.size() == Total &&
      StableCxxContinuationExitAnalysisCompleteByFunction.size() == Total) {
    for (size_t I = 0; I < Total; ++I) {
      if (auto Found = StableLocalUnwindsByOwner.find(AllLow[I].Entry);
          Found != StableLocalUnwindsByOwner.end())
        AllLow[I].SEHLocalUnwindContinuations = std::move(Found->second);
      if (auto Found =
              StableCxxContinuationEntriesByOwner.find(AllLow[I].Entry);
          Found != StableCxxContinuationEntriesByOwner.end())
        for (const auto &Entry : Found->second)
          // A continuation the FH4 handler map names is an ordinary root of
          // the baseline because the map names it.
          if (Entry.declaredByHandlerMap() ||
              !BaselineOrdinaryRoots[AllLow[I].Entry].count(Entry.Target))
            AllLow[I].CxxContinuationEntries.push_back(Entry);
      if (!StableCxxContinuationExitAnalysisCompleteByFunction[I])
        continue;
      AllLow[I].CxxContinuationExits =
          std::move(StableCxxContinuationExitsByFunction[I]);
      AllLow[I].CxxContinuationExitAnalysisComplete = true;
    }
  }

  // Only the final reachable functions publish relocation-free PC-relative
  // code identities.  Keeping publication after both fixed points prevents a
  // provisional producer or withdrawn continuation from becoming stale
  // image-global evidence.
  for (const LowFunc &Function : AllLow)
    if (!Function.AnalysisOnly)
      for (va_t Ref : Function.CodeRefTargets)
        Img.CodeRefTargets.insert(Ref);
  // CodeRefTargets affects later address propagation and x87 tag entry seeds,
  // but not the raw machine graphs retained by X87Graphs: their builders skip
  // floating-stack normalization. Keep those facts for extra-callee analysis.
  // Ordinary builders normalize stack and tags against the newly published
  // roots. Complete-function reuse requires the independent no-stack witness;
  // neither a tag-dependent normalized CFG nor a caller's effect answer is
  // shared.

  for (size_t I = 0; I < Total; ++I)
    if (MachineSEH[I])
      Result.NativeSEHSelections.insert(Candidates[I].first);
  size_t FuncCount = 0;
  // This loop changes no audit's entry and adds none.
  const auto FirstAudits =
      pipeline_detail::firstFunctionAudits(Result.FunctionAudits);
  for (size_t I = 0; I < Total; ++I) {
    auto &Low = AllLow[I];
    const auto FirstAudit = FirstAudits.find(Candidates[I].first);
    auto AuditIt = FirstAudit == FirstAudits.end()
                       ? Result.FunctionAudits.end()
                       : Result.FunctionAudits.begin() + FirstAudit->second;
    if (AuditIt != Result.FunctionAudits.end()) {
      AuditIt->DecodedInstructions = Low.DecodedInstructionCount;
      AuditIt->LiftedInstructions = Low.LiftedInstructionCount;
      AuditIt->DecodeFailures = Low.DecodeFailureAddresses;
      AuditIt->UnsupportedInstructions = Low.UnsupportedInstructionAddresses;
      if (!Low.UnsupportedInstructionAddresses.empty())
        if (const auto Hazard = mips::findTimingHazard(Img, Low))
          AuditIt->Diagnostic = mips::timingHazardText(*Hazard);
      AuditIt->UnprovenReturns = Low.UnprovenReturnAddresses;
      AuditIt->TruncatedPaths = Low.TruncatedPathAddresses;
      // A failed path need not be the last one in address order. Keep
      // independent block starts available to the instruction view even
      // when this run goes straight to source rather than stopping at CFG.
      if (Opts.DeferMedIR || (Opts.allowsAnalysisRecovery() &&
                              !Low.hasCompleteInstructionLift())) {
        std::set<va_t> Addresses;
        for (const auto &Block : Low.Blocks)
          for (const auto &Instruction : Block.InstructionBoundaries)
            Addresses.insert(Instruction.Address);
        Addresses.insert(Low.UnsupportedInstructionAddresses.begin(),
                         Low.UnsupportedInstructionAddresses.end());
        AuditIt->NativeInstructionAddresses.assign(Addresses.begin(),
                                                   Addresses.end());
      }
    }

    if (Opts.MaxFunctions > 0 && FuncCount >= Opts.MaxFunctions) {
      if (AuditIt != Result.FunctionAudits.end())
        AuditIt->Disposition = PipelineFunctionDisposition::SkippedLimit;
      continue;
    }
    if (!hasRealOps(Low)) {
      if (AuditIt != Result.FunctionAudits.end())
        AuditIt->Disposition =
            Low.hasCompleteInstructionLift()
                ? PipelineFunctionDisposition::RejectedLowIR
                : PipelineFunctionDisposition::RejectedIncomplete;
      continue;
    }
    // Native proof failures do not hide decoded analysis operations; their
    // refusal addresses and analysis-only marker remain visible. Missing
    // instruction semantics still reject the body in every mode. A path that
    // left the mapped image is recorded separately in the audit.
    if (!Low.hasCompleteInstructionLift() &&
        !(Opts.allowsAnalysisRecovery() && Low.AnalysisOnly &&
          pipeline_detail::hasAnalysisInstructionBody(Low))) {
      if (AuditIt != Result.FunctionAudits.end())
        AuditIt->Disposition = PipelineFunctionDisposition::RejectedIncomplete;
      continue;
    }

    if (Dbg && Dbg->hasInfo())
      annotateDebugInfo(Low, *Dbg);
    if (Low.OriginalSize == 0) {
      const auto *Kernel = Img.AArch64LinuxKernel.get();
      // A legacy .fixup can be megabytes away. Its PCs are owned, but
      // the symbol ends at the end of its verified main assembly body.
      if (Kernel && !Kernel->ExceptionBodies.empty()) {
        if (const auto It = Kernel->ExceptionBodies.find(Low.Entry);
            It != Kernel->ExceptionBodies.end())
          Low.OriginalSize = It->second.End - Low.Entry;
      }
      if (!Low.OriginalSize && Kernel && !Kernel->ReplacementRanges.empty()) {
        va_t End = Low.Entry;
        for (const auto &Block : Low.Blocks)
          if (Block.EndAddr > End &&
              !Kernel->isReplacementStorage(Block.StartAddr))
            End = Block.EndAddr;
        Low.OriginalSize = End - Low.Entry;
      } else if (!Low.OriginalSize) {
        Low.OriginalSize = Low.computedSize();
      }
      Low.SizeFromBlocks = true;
    }
    // A `bsr` the code reaches only with a nonzero source writes its result:
    // the kept destination is no read of it.
    foldGuardedZeroSelects(Low, &Img);

    Result.LowFuncs.push_back(std::move(Low));
    if (AuditIt != Result.FunctionAudits.end())
      AuditIt->HasLowIR = true;
    ++FuncCount;
  }

  Result.SEHWritableImageRanges = Inputs.SEHWritable;
  Result.StackProbeIndex = Inputs.SharedStackProbes;
  // A run of a symbol start reads the image's summaries once a session
  // solved them (prepareCallSummaries); one that adds its own entry keys
  // other facts.
  auto Prepare = [Kept, Inventory, UseShared = Shared != nullptr, AddsEntries,
                  &Img, Dbg](PipelineResult &Output,
                             PipelineAnalysisCache *RunCache) {
    const auto &Facts = *Kept;
    const auto &Inputs = *Facts.Inputs;
    const auto *Names = UseShared ? &Inventory->functionNames(Img) : nullptr;
    (void)computeCallRegisterEffects(
        Img, Inventory->Fixups, Facts.Entries, Inputs.Targets,
        Inputs.StackProbes, Facts.Callees, Inputs.Roots, Inputs.Owners.get(),
        Facts.Graphs, Inputs.PointerCallees, &Inputs.ArgumentSources,
        Facts.CalleeFacts, Dbg, Names,
        UseShared ? &Inventory->ExportStarts : nullptr,
        RunCache ? &RunCache->ImportCounts : nullptr,
        UseShared && !AddsEntries ? Facts.CallSummaries.get() : nullptr,
        /*WholeImage=*/false, Output, UseShared);
    // ImageCallIndexes already retains the names. Share the same code
    // owners with supplementary callee lifts while this image is adopted.
    if (Img.AArch64LinuxKernel && Names && Output.CalleeSignatureMemo)
      Output.CalleeSignatureMemo->adopt(Img, Output, Inputs.Owners);
  };
  if (Opts.DeferMedIR)
    Result.PendingCallEffects = std::move(Prepare);
  else
    Prepare(Result, Opts.AnalysisCache);
}

void Pipeline::completeCallEffects(const PipelineOptions &Opts,
                                   PipelineResult &Result) {
  if (auto Prepare = std::move(Result.PendingCallEffects)) {
    Result.PendingCallEffects = {};
    Prepare(Result, Opts.AnalysisCache);
  }
}

} // namespace neverd
