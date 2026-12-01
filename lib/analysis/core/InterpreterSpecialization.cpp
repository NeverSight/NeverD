//===- InterpreterSpecialization.cpp - LowIR partial evaluation -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/analysis/InterpreterSpecialization.h"

#include "../arch/x86_64/NativeStackControl.h"
#include "../arch/x86_64/StringTransfer.h"
#include "../arch/x86_64/X64CallContinuation.h"
#include "../arch/x86_64/X64Recovery.h"
#include "../arch/x86_64/X64TaskPriority.h"
#include "ControlDiscovery.h"
#include "FiniteQueryCache.h"
#include "FiniteValues.h"
#include "FrameEntryConstraints.h"
#include "FrameOffsets.h"
#include "RawEnvironment.h"
#include "RecoveryArchitecture.h"
#include "ReturningCallState.h"

#include "neverd/analysis/Limits.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowArchitecturalValue.h"
#include "neverd/ir/low/LowRawEnvironment.h"
#include "neverd/symbolic/SymExec.h"
#include "neverd/symbolic/SymKnownBits.h"
#include "neverd/symbolic/SymMBA.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <bit>
#include <deque>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <utility>

namespace neverd::analysis {
namespace {

using namespace symbolic;
using ByteKey = std::pair<SymSpace, uint64_t>;
using Constants = std::map<ByteKey, uint8_t>;
using detail::FiniteValues;
using detail::FiniteValueStatus;

/// A finite relation over selected control fields. Empty Fields denotes Top.
/// Field IDs index the register hints followed by the frame-slot hints. Only
/// numeric tuples cross a node boundary; symbolic identities remain local.
struct ControlRelation {
  std::vector<uint32_t> Fields;
  /// A tuple constrains only these bits of each physical field. Other bits
  /// remain runtime inputs, including other flags in a shared byte.
  std::vector<uint64_t> Masks;
  std::vector<std::vector<uint64_t>> Tuples;

  bool operator==(const ControlRelation &) const = default;
};

struct FrameOrigins {
  /// May originate from the entry root or memory of unknown provenance.
  /// This survives projection even when the affine value itself is lost.
  std::set<ByteKey> UnsafeScalars;
  /// Original entry registers are external by default. A call makes every
  /// unpreserved byte unsafe, including bytes never read in this context.
  bool RegistersDefaultUnsafe = false;
  std::set<uint64_t> SafeRegisters;
  /// May-undefined x64 flags; joins take the union. An undefined entry flag
  /// cannot become source-defined merely because symbolic algebra simplifies
  /// an expression that still reads it in the residual program.
  std::set<uint64_t> UndefinedFlags;
  /// Unlike physical entry registers, an unseen lifter temporary is not a
  /// caller-supplied external input. It needs a positive defining provenance.
  std::set<uint64_t> ExternalTemporaries;
  /// Must facts: these frame bytes were written with external scalar origins.
  /// Values may be dynamic, e.g. a caller's output pointer spilled to a frame.
  std::set<uint64_t> ExternalFrameBytes;
};

struct EntryPointer {
  /// Zero names the frame; otherwise the declaration index plus one. Distinct
  /// identities do not assert unequal physical pointer values.
  size_t Root = 0;
  uint64_t Offset = 0;

  bool isFrame() const { return Root == 0; }
  bool operator==(const EntryPointer &) const = default;
  bool operator<(const EntryPointer &Other) const {
    return std::tie(Root, Offset) < std::tie(Other.Root, Other.Offset);
  }
};

struct FrameFacts {
  /// Exact, complete entry pointers stored at frame-relative addresses.
  /// Partial and potentially aliasing writes invalidate the complete pointer.
  std::map<uint64_t, EntryPointer> AffineValues;
  /// All incoming paths still hold the original opaque caller return word.
  bool EntryReturnSlotIntact = false;
  bool NativeStackActive = false;
  std::set<uint64_t> NativeReturnSlots;
  /// Exact size of each currently live nullable call-result object. A later
  /// invocation at the same site replaces its identity and size.
  std::map<size_t, uint64_t> ReturnedObjectSizes;
  /// A branch may prove whether the current result is nonnull. Missing means
  /// both outcomes remain possible; joins retain only identical facts.
  std::map<size_t, bool> ReturnedObjectNonNull;
};

struct ControlMarginal {
  uint32_t Field;
  uint64_t Mask;
  // A complete finite domain of one masked field. Separate domains impose
  // no correlation; their product remains an overapproximation when a joint
  // tuple set exceeds its bound. An absent domain denotes Top. Values are
  // sorted by complete enumeration and by the masked union at a join.
  std::vector<uint64_t> Values;
  bool operator==(const ControlMarginal &) const = default;
};

struct ControlRange {
  uint32_t Field;
  uint64_t Mask;
  uint64_t Minimum;
  uint64_t Maximum;
  bool operator==(const ControlRange &) const = default;
};

struct ObjectRegisterRange {
  size_t RootIndex;
  uint64_t Minimum;
  uint64_t Maximum;
  bool operator==(const ObjectRegisterRange &) const = default;
};

struct ObjectRangeSeed {
  SymRef Value;
  SymRef Root;
};

struct FrameRegisterRange {
  uint64_t Minimum;
  uint64_t Maximum;
  bool operator==(const FrameRegisterRange &) const = default;
};

struct Projection {
  uint32_t FrameResidue = 0;
  Constants Scalars;
  /// Complete 64-bit register values equal to a declared entry root plus a
  /// modular displacement. No arbitrary expression escapes a node context.
  std::map<uint64_t, EntryPointer> AffineRegisters;
  /// Exhaustive modular offsets from the physical entry frame. Independent
  /// register domains retain no correlations or symbolic identities. Absence
  /// denotes Top; joins union offsets and widen when the tuple cap is exceeded.
  std::map<uint64_t, std::vector<uint64_t>> FrameRegisterOffsets;
  /// Proved nonwrapping modular offsets from the physical entry frame. A
  /// missing range is Top; joins widen only values proved on each edge.
  std::map<uint64_t, FrameRegisterRange> FrameRegisterRanges;
  /// Every value equals the current returned-object root plus an offset in
  /// this proved inclusive range. Missing means unconstrained. This relation
  /// survives joins that discard differing exact pointer displacements.
  std::map<uint64_t, ObjectRegisterRange> ObjectRegisterRanges;
  /// Complete register equalities proved on each predecessor. A new node
  /// uses them to relate independently seeded object-relative offsets.
  std::set<std::pair<uint64_t, uint64_t>> ObjectRegisterEqualities;
  /// Complete additive-inverse register pairs proved on every predecessor.
  /// These preserve a negated frame pointer across independently seeded nodes.
  std::set<std::pair<uint64_t, uint64_t>> InverseRegisterPairs;
  /// Complete values of nominated eight-byte entry-frame words. A missing
  /// domain is Top. Each predecessor proves its own values before a join can
  /// retain their union; no numeric entry-frame address is assumed.
  std::map<uint64_t, std::vector<uint64_t>> FrameValueDomains;
  std::map<uint64_t, uint8_t> FrameBytes;
  std::map<uint64_t, uint8_t> AbsoluteBytes;
  /// Exact physical CALL words relative to the current RSP. These facts are
  /// kept only while every intervening write is proved to miss their bytes.
  std::vector<std::pair<uint64_t, va_t>> NativeCallReturnCells;
  /// Current complete pointer words in absolute memory, each equal to a
  /// declared object root plus a displacement. Guest writes may erase these
  /// facts; joins retain only relations common to every incoming edge.
  std::map<uint64_t, EntryPointer> AbsoluteAffineValues;
  FrameFacts Frame;
  FrameOrigins Origins;
  ControlRelation Controls;
  // Exhaustive two-column projections survive when an unrelated field makes
  // the full joint relation too large. Their conjunction is an
  // overapproximation, never an assumed independence between columns.
  std::vector<ControlRelation> ControlPairs;
  std::vector<ControlMarginal> Marginals;
  std::vector<ControlRange> Ranges;
};

struct ContextKey {
  SpecializationCursor Cursor;
  std::vector<std::optional<uint64_t>> Controls;
  // Only the physical successor with a proved register partition uses this
  // value. Keep distinct cases separate while their guards remain in the
  // residual graph.
  std::optional<uint64_t> RegisterPartition;
  // A proved entry-frame byte separates only its nominated successor.
  std::optional<uint64_t> FramePartition;
  // A complete entry-relative pointer is a structural fact, not a numeric
  // constant. Keep its displacement separately so a selected virtual stack
  // cursor can distinguish contexts without fixing the invocation's address.
  std::vector<std::optional<EntryPointer>> FrameControls;
  bool NativeStackActive = false;
  bool EntryReturnSlotIntact = false;
  std::optional<uint64_t> StackDisplacement;
  std::vector<std::pair<uint64_t, std::optional<uint64_t>>> ReturnSlots;
  std::vector<std::pair<uint64_t, va_t>> NativeCallReturnCells;
  std::vector<std::optional<uint64_t>> ReturnedObjectSizes;
  std::vector<std::optional<bool>> ReturnedObjectNonNull;
  uint32_t FrameResidue = 0;

  bool operator<(const ContextKey &Other) const {
    return std::tie(Cursor.Address, Cursor.Mode, Controls, RegisterPartition,
                    FramePartition, FrameControls, NativeStackActive,
                    EntryReturnSlotIntact, StackDisplacement, ReturnSlots,
                    NativeCallReturnCells, ReturnedObjectSizes,
                    ReturnedObjectNonNull, FrameResidue) <
           std::tie(Other.Cursor.Address, Other.Cursor.Mode, Other.Controls,
                    Other.RegisterPartition, Other.FramePartition,
                    Other.FrameControls, Other.NativeStackActive,
                    Other.EntryReturnSlotIntact, Other.StackDisplacement,
                    Other.ReturnSlots, Other.NativeCallReturnCells,
                    Other.ReturnedObjectSizes, Other.ReturnedObjectNonNull,
                    Other.FrameResidue);
  }
};

struct NativeSlice {
  LowInstructionBoundary Origin;
  size_t FirstOp = 0;
  size_t OpCount = 0;
  bool Synthetic = false;
  std::optional<SpecializationExternalExit> ExternalExit;
  std::optional<SpecializationReturningCall> ReturningCall;
};

struct Node {
  ContextKey Key;
  Projection Incoming;
  LowBlock Block;
  std::vector<NativeSlice> Slices;
  std::vector<SpecializationReadWitness> Reads;
  // Candidate-routing edges only; these never authorize residual control.
  std::vector<SpecializationCursor> Transfers;
  bool ConditionalGuard = false;
  bool Pending = false;
};

struct LiveNativeCallReturnCell {
  symbolic::SymRef Address;
  va_t Target = 0;
};

std::optional<uint64_t> affineDisplacement(SymContext &Ctx, SymRef Value,
                                           SymRef Root) {
  return detail::frameRelativeOffset(Ctx, Value, Root);
}

std::optional<uint64_t> constantDifference(SymContext &Ctx, SymRef Value,
                                           SymRef Base) {
  if (!Value || !Base || Ctx.width(Value) != 64 || Ctx.width(Base) != 64)
    return std::nullopt;
  if (const auto Difference = Ctx.asConst(Ctx.mkSub(Value, Base)))
    return Difference->getZExtValue();
  return std::nullopt;
}

bool frameRangeMissesCell(const FrameRegisterRange &Range, uint64_t Delta,
                          uint64_t AccessBytes, uint64_t Cell) {
  if (!AccessBytes)
    return false;
  const uint64_t Minimum = Range.Minimum + Delta;
  const uint64_t Maximum = Range.Maximum + Delta;
  // A single unsigned interval cannot express a modular wrap. Fall back to
  // the symbolic proof instead of dropping either half of the range.
  if (Minimum > Maximum)
    return false;
  const uint64_t DangerousBegin = Cell - (AccessBytes - 1);
  const uint64_t DangerousEnd = Cell + 7;
  if (DangerousBegin <= DangerousEnd)
    return Maximum < DangerousBegin || Minimum > DangerousEnd;
  return Minimum > DangerousEnd && Maximum < DangerousBegin;
}

std::optional<uint64_t> nativeStackRelativeOffset(const SymContext &Ctx,
                                                  SymRef Value, SymRef Base) {
  if (!Value || !Base || Ctx.width(Value) != 64 || Ctx.width(Base) != 64)
    return std::nullopt;
  const auto Split = [&](SymRef Address) {
    if (Ctx.op(Address) == SymOp::Add && Ctx.numOperands(Address) == 2)
      for (unsigned I = 0; I != 2; ++I) {
        const auto Constant = Ctx.operand(Address, I);
        if (Ctx.isConst(Constant))
          return std::pair{Ctx.operand(Address, 1 - I),
                           Ctx.constValue(Constant).getZExtValue()};
      }
    return std::pair{Address, uint64_t{0}};
  };
  const auto [ValueRoot, ValueOffset] = Split(Value);
  const auto [BaseRoot, BaseOffset] = Split(Base);
  return ValueRoot == BaseRoot
             ? std::optional<uint64_t>(ValueOffset - BaseOffset)
             : std::nullopt;
}

Projection project(SymState &State, SymRef Root,
                   const std::set<uint64_t> &AffineCandidates,
                   const FrameOrigins &Origins, const FrameFacts &Frame) {
  Projection Result;
  Result.Origins = Origins;
  Result.Frame = Frame;
  for (const auto &Byte : State.constantScalarBytes())
    Result.Scalars.emplace(ByteKey{Byte.Space, Byte.Offset}, Byte.Value);
  for (const auto &Byte : State.constantAbsoluteBytes())
    Result.AbsoluteBytes.emplace(Byte.Offset, Byte.Value);
  if (Root) {
    for (uint64_t Offset : AffineCandidates)
      if (const auto Displacement = affineDisplacement(
              State.context(), State.read(SymSpace::Register, Offset, 8), Root))
        Result.AffineRegisters.emplace(Offset, EntryPointer{0, *Displacement});
    for (const auto &Byte : State.constantRegionBytes(Root))
      Result.FrameBytes.emplace(Byte.Offset, Byte.Value);
  }
  return Result;
}

SymRef entryPointerValue(SymContext &Ctx, SymRef FrameRoot,
                         llvm::ArrayRef<SymRef> ObjectRoots,
                         const EntryPointer &Pointer) {
  const auto Root =
      Pointer.isFrame() ? FrameRoot : ObjectRoots[Pointer.Root - 1];
  return Ctx.mkAdd(Root, Ctx.mkConst(64, Pointer.Offset));
}

void seed(SymContext &Ctx, SymState &State, SymRef Root,
          llvm::ArrayRef<SymRef> ObjectRoots, const Projection &Values,
          const std::optional<SpecializationFrameSlot> &EntryReturnSlot) {
  for (const auto &[Key, Value] : Values.Scalars)
    State.write(Key.first, Key.second, Ctx.mkConst(8, Value));
  if (Root) {
    for (const auto &[Register, Offsets] : Values.FrameRegisterOffsets)
      if (!Values.AffineRegisters.count(Register))
        State.write(SymSpace::Register, Register,
                    Ctx.mkAdd(Root, Ctx.mkFreshVar(64, "frame_offset")));
    for (const auto &[Register, Range] : Values.FrameRegisterRanges)
      if (!Values.AffineRegisters.count(Register) &&
          !Values.FrameRegisterOffsets.count(Register))
        State.write(SymSpace::Register, Register,
                    Ctx.mkAdd(Root, Ctx.mkFreshVar(64, "frame_range_offset")));
    for (const auto &[Register, Range] : Values.ObjectRegisterRanges)
      if (!Values.AffineRegisters.count(Register) &&
          Range.RootIndex < ObjectRoots.size())
        State.write(SymSpace::Register, Register,
                    Ctx.mkAdd(ObjectRoots[Range.RootIndex],
                              Ctx.mkFreshVar(64, "object_offset")));
    for (const auto &[Register, Pointer] : Values.AffineRegisters)
      State.write(SymSpace::Register, Register,
                  entryPointerValue(Ctx, Root, ObjectRoots, Pointer));
    // Rebuild each finite word as an unconstrained carrier. Its incoming
    // predicate restricts the current value to the proved domain; later
    // writes still invalidate or change it through ordinary memory semantics.
    for (const auto &Domain : Values.FrameValueDomains)
      State.store(Ctx.mkAdd(Root, Ctx.mkConst(64, Domain.first)),
                  Ctx.mkFreshVar(64, "frame_word"));
    // A complete affine value takes precedence over independently projected
    // byte marginals. They can agree only under the incoming frame predicate,
    // which has not been installed yet and is not a syntactic equality.
    for (const auto &[Offset, Value] : Values.FrameBytes)
      State.store(Ctx.mkAdd(Root, Ctx.mkConst(64, Offset)),
                  Ctx.mkConst(8, Value));
    for (const auto &[Offset, Pointer] : Values.Frame.AffineValues)
      State.store(Ctx.mkAdd(Root, Ctx.mkConst(64, Offset)),
                  entryPointerValue(Ctx, Root, ObjectRoots, Pointer));
    if (Values.Frame.EntryReturnSlotIntact) {
      const auto &Slot = *EntryReturnSlot;
      State.store(
          Ctx.mkAdd(Root, Ctx.mkConst(64, static_cast<uint64_t>(Slot.Offset))),
          Ctx.mkFreshVar(Slot.Bytes * 8, "entry_return_word"));
    }
  }
  // These are current predecessor facts, intersected after all guest writes.
  // Seed the absolute bank directly: a program STORE would invalidate frame
  // facts, while replacing memory knowledge would retire the frame's unknown
  // input identities used by control-state discovery.
  for (const auto &[Offset, Value] : Values.AbsoluteBytes)
    State.write(SymSpace::Memory, Offset, Ctx.mkConst(8, Value));
  for (const auto &[Offset, Pointer] : Values.AbsoluteAffineValues)
    State.write(SymSpace::Memory, Offset,
                entryPointerValue(Ctx, Root, ObjectRoots, Pointer));
}

template <class Map> bool intersectMap(Map &Into, const Map &Incoming) {
  bool Changed = false;
  for (auto It = Into.begin(); It != Into.end();) {
    const auto Found = Incoming.find(It->first);
    if (Found == Incoming.end() || Found->second != It->second) {
      It = Into.erase(It);
      Changed = true;
    } else {
      ++It;
    }
  }
  return Changed;
}

bool joinControls(ControlRelation &Into, const ControlRelation &Incoming,
                  uint32_t Limit, uint32_t &Widenings) {
  if (Into.Fields.empty())
    return false;
  ControlRelation Joined;
  std::set_intersection(Into.Fields.begin(), Into.Fields.end(),
                        Incoming.Fields.begin(), Incoming.Fields.end(),
                        std::back_inserter(Joined.Fields));
  for (auto It = Joined.Fields.begin(); It != Joined.Fields.end();) {
    const auto Left =
        std::lower_bound(Into.Fields.begin(), Into.Fields.end(), *It);
    const auto Right =
        std::lower_bound(Incoming.Fields.begin(), Incoming.Fields.end(), *It);
    const uint64_t Mask = Into.Masks[Left - Into.Fields.begin()] &
                          Incoming.Masks[Right - Incoming.Fields.begin()];
    if (Mask) {
      Joined.Masks.push_back(Mask);
      ++It;
    } else
      It = Joined.Fields.erase(It);
  }
  if (!Joined.Fields.empty()) {
    std::set<std::vector<uint64_t>> Rows;
    const auto AddRows = [&](const ControlRelation &Source) {
      for (const auto &Row : Source.Tuples) {
        std::vector<uint64_t> Projected;
        for (size_t I = 0; I < Joined.Fields.size(); ++I) {
          const auto At = std::lower_bound(
              Source.Fields.begin(), Source.Fields.end(), Joined.Fields[I]);
          Projected.push_back(Row[At - Source.Fields.begin()] &
                              Joined.Masks[I]);
        }
        Rows.insert(std::move(Projected));
        if (Rows.size() > Limit)
          return false;
      }
      return true;
    };
    if (!AddRows(Into) || !AddRows(Incoming)) {
      Joined = {};
      ++Widenings;
    } else {
      Joined.Tuples.assign(Rows.begin(), Rows.end());
    }
  }
  if (Joined == Into)
    return false;
  Into = std::move(Joined);
  return true;
}

bool joinMarginals(std::vector<ControlMarginal> &Into,
                   const std::vector<ControlMarginal> &Incoming, uint32_t Limit,
                   uint32_t &Widenings) {
  std::vector<ControlMarginal> Joined;
  for (const auto &Old : Into) {
    const auto It =
        std::lower_bound(Incoming.begin(), Incoming.end(), Old.Field,
                         [](const auto &Column, uint32_t Field) {
                           return Column.Field < Field;
                         });
    if (It == Incoming.end() || It->Field != Old.Field)
      continue;
    const uint64_t Mask = Old.Mask & It->Mask;
    if (!Mask)
      continue;
    std::set<uint64_t> Values;
    const auto Add = [&](const auto &Source) {
      for (auto Value : Source) {
        Values.insert(Value & Mask);
        if (Values.size() > Limit)
          return false;
      }
      return true;
    };
    if (!Add(Old.Values) || !Add(It->Values)) {
      ++Widenings;
      if (Old.Values.empty() || It->Values.empty())
        continue;
      const uint64_t First = Old.Values.front() & Mask;
      uint64_t VaryingBits = 0;
      for (uint64_t Value : Old.Values)
        VaryingBits |= First ^ (Value & Mask);
      for (uint64_t Value : It->Values)
        VaryingBits |= First ^ (Value & Mask);
      const uint64_t StableMask = Mask & ~VaryingBits;
      if (StableMask)
        Joined.push_back({Old.Field, StableMask, {First & StableMask}});
      continue;
    }
    Joined.push_back({Old.Field, Mask, {Values.begin(), Values.end()}});
  }
  if (Into == Joined)
    return false;
  Into = std::move(Joined);
  return true;
}

bool joinControlPairs(std::vector<ControlRelation> &Into,
                      const std::vector<ControlRelation> &Incoming,
                      uint32_t Limit, uint32_t &Widenings) {
  bool Changed = false;
  for (auto It = Into.begin(); It != Into.end();) {
    const auto At =
        std::lower_bound(Incoming.begin(), Incoming.end(), It->Fields,
                         [](const auto &Pair, const auto &Fields) {
                           return Pair.Fields < Fields;
                         });
    if (At == Incoming.end() || At->Fields != It->Fields) {
      It = Into.erase(It);
      Changed = true;
      continue;
    }
    Changed |= joinControls(*It, *At, Limit, Widenings);
    if (It->Fields.size() != 2)
      It = Into.erase(It);
    else
      ++It;
  }
  return Changed;
}

bool joinControlRanges(std::vector<ControlRange> &Into,
                       const std::vector<ControlRange> &Incoming) {
  bool Changed = false;
  for (auto It = Into.begin(); It != Into.end();) {
    const auto At = std::lower_bound(
        Incoming.begin(), Incoming.end(), It->Field,
        [](const auto &Range, uint32_t Field) { return Range.Field < Field; });
    if (At == Incoming.end() || At->Field != It->Field ||
        At->Mask != It->Mask) {
      It = Into.erase(It);
      Changed = true;
      continue;
    }
    // Widen moving endpoints at the first bit where old and new differ.
    // Retaining their common high prefix matters for absolute addresses:
    // rounding every positive address toward zero loses the containing
    // region. Each endpoint can still move at most the carrier width times.
    if (At->Minimum < It->Minimum) {
      const unsigned Bits = std::bit_width(It->Minimum ^ At->Minimum);
      const uint64_t Mask = llvm::APInt::getLowBitsSet(64, Bits).getZExtValue();
      It->Minimum &= ~Mask;
      Changed = true;
    }
    if (At->Maximum > It->Maximum) {
      const unsigned Bits = std::bit_width(It->Maximum ^ At->Maximum);
      const uint64_t Mask = llvm::APInt::getLowBitsSet(64, Bits).getZExtValue();
      It->Maximum |= Mask;
      Changed = true;
    }
    ++It;
  }
  return Changed;
}

bool unsafeOriginByte(SymSpace Space, uint64_t Offset,
                      const FrameOrigins &Origins) {
  if (Origins.UnsafeScalars.count({Space, Offset}))
    return true;
  return Space == SymSpace::Register
             ? Origins.RegistersDefaultUnsafe &&
                   !Origins.SafeRegisters.count(Offset)
             : !Origins.ExternalTemporaries.count(Offset);
}

bool intersect(Projection &Into, const Projection &Incoming,
               uint32_t TupleLimit, uint32_t NativeReturnTupleLimit,
               uint32_t &Widenings) {
  bool Changed = intersectMap(Into.Scalars, Incoming.Scalars);
  Changed |= intersectMap(Into.AffineRegisters, Incoming.AffineRegisters);
  for (auto It = Into.FrameRegisterOffsets.begin();
       It != Into.FrameRegisterOffsets.end();) {
    const auto Found = Incoming.FrameRegisterOffsets.find(It->first);
    if (Found == Incoming.FrameRegisterOffsets.end()) {
      It = Into.FrameRegisterOffsets.erase(It);
      Changed = true;
      continue;
    }
    std::vector<uint64_t> Joined;
    std::set_union(It->second.begin(), It->second.end(), Found->second.begin(),
                   Found->second.end(), std::back_inserter(Joined));
    if (Joined.size() > TupleLimit) {
      It = Into.FrameRegisterOffsets.erase(It);
      Changed = true;
      ++Widenings;
      continue;
    }
    if (Joined != It->second) {
      It->second = std::move(Joined);
      Changed = true;
    }
    ++It;
  }
  for (auto It = Into.FrameRegisterRanges.begin();
       It != Into.FrameRegisterRanges.end();) {
    const auto Found = Incoming.FrameRegisterRanges.find(It->first);
    if (Found == Incoming.FrameRegisterRanges.end()) {
      It = Into.FrameRegisterRanges.erase(It);
      Changed = true;
      continue;
    }
    if (Found->second.Minimum < It->second.Minimum) {
      It->second.Minimum = std::bit_floor(Found->second.Minimum);
      Changed = true;
    }
    if (Found->second.Maximum > It->second.Maximum) {
      It->second.Maximum =
          llvm::APInt::getLowBitsSet(64, std::bit_width(Found->second.Maximum))
              .getZExtValue();
      Changed = true;
    }
    if (!It->second.Minimum && It->second.Maximum == UINT64_MAX) {
      It = Into.FrameRegisterRanges.erase(It);
      Changed = true;
      continue;
    }
    ++It;
  }
  for (auto It = Into.ObjectRegisterRanges.begin();
       It != Into.ObjectRegisterRanges.end();) {
    const auto Found = Incoming.ObjectRegisterRanges.find(It->first);
    if (Found == Incoming.ObjectRegisterRanges.end() ||
        Found->second.RootIndex != It->second.RootIndex) {
      It = Into.ObjectRegisterRanges.erase(It);
      Changed = true;
      continue;
    }
    const uint64_t Minimum =
        std::min(It->second.Minimum, Found->second.Minimum);
    const uint64_t Maximum =
        std::max(It->second.Maximum, Found->second.Maximum);
    if (Minimum != It->second.Minimum || Maximum != It->second.Maximum) {
      It->second.Minimum = Minimum;
      It->second.Maximum = Maximum;
      Changed = true;
    }
    ++It;
  }
  for (auto It = Into.ObjectRegisterEqualities.begin();
       It != Into.ObjectRegisterEqualities.end();) {
    if (!Incoming.ObjectRegisterEqualities.count(*It)) {
      It = Into.ObjectRegisterEqualities.erase(It);
      Changed = true;
    } else {
      ++It;
    }
  }
  for (auto It = Into.InverseRegisterPairs.begin();
       It != Into.InverseRegisterPairs.end();) {
    if (!Incoming.InverseRegisterPairs.count(*It)) {
      It = Into.InverseRegisterPairs.erase(It);
      Changed = true;
    } else {
      ++It;
    }
  }
  for (auto It = Into.FrameValueDomains.begin();
       It != Into.FrameValueDomains.end();) {
    const auto Found = Incoming.FrameValueDomains.find(It->first);
    if (Found == Incoming.FrameValueDomains.end()) {
      It = Into.FrameValueDomains.erase(It);
      Changed = true;
      continue;
    }
    std::vector<uint64_t> Joined;
    std::set_union(It->second.begin(), It->second.end(), Found->second.begin(),
                   Found->second.end(), std::back_inserter(Joined));
    const uint32_t Limit =
        Into.Frame.NativeReturnSlots.count(It->first) &&
                Incoming.Frame.NativeReturnSlots.count(It->first)
            ? NativeReturnTupleLimit
            : TupleLimit;
    if (Joined.size() > Limit) {
      It = Into.FrameValueDomains.erase(It);
      Changed = true;
      ++Widenings;
      continue;
    }
    if (Joined != It->second) {
      It->second = std::move(Joined);
      Changed = true;
    }
    ++It;
  }
  Changed |= intersectMap(Into.FrameBytes, Incoming.FrameBytes);
  Changed |= intersectMap(Into.AbsoluteBytes, Incoming.AbsoluteBytes);
  if (Into.NativeCallReturnCells != Incoming.NativeCallReturnCells) {
    std::vector<std::pair<uint64_t, va_t>> Common;
    std::set_intersection(
        Into.NativeCallReturnCells.begin(), Into.NativeCallReturnCells.end(),
        Incoming.NativeCallReturnCells.begin(),
        Incoming.NativeCallReturnCells.end(), std::back_inserter(Common));
    Changed |= Common != Into.NativeCallReturnCells;
    Into.NativeCallReturnCells = std::move(Common);
  }
  Changed |=
      intersectMap(Into.AbsoluteAffineValues, Incoming.AbsoluteAffineValues);
  Changed |= intersectMap(Into.Frame.AffineValues, Incoming.Frame.AffineValues);
  Changed |= intersectMap(Into.Frame.ReturnedObjectSizes,
                          Incoming.Frame.ReturnedObjectSizes);
  Changed |= intersectMap(Into.Frame.ReturnedObjectNonNull,
                          Incoming.Frame.ReturnedObjectNonNull);
  if (Into.Frame.EntryReturnSlotIntact &&
      !Incoming.Frame.EntryReturnSlotIntact) {
    Into.Frame.EntryReturnSlotIntact = false;
    Changed = true;
  }
  Changed |=
      joinControls(Into.Controls, Incoming.Controls, TupleLimit, Widenings);
  Changed |= joinControlPairs(Into.ControlPairs, Incoming.ControlPairs,
                              TupleLimit, Widenings);
  Changed |=
      joinMarginals(Into.Marginals, Incoming.Marginals, TupleLimit, Widenings);
  Changed |= joinControlRanges(Into.Ranges, Incoming.Ranges);
  if (Into.Origins.RegistersDefaultUnsafe) {
    // Filter in place: no copied set, equality walk or full replacement
    // retirement. An incoming default-safe state denotes an implicit universe.
    for (auto It = Into.Origins.SafeRegisters.begin();
         It != Into.Origins.SafeRegisters.end();) {
      if (unsafeOriginByte(SymSpace::Register, *It, Incoming.Origins) ||
          unsafeOriginByte(SymSpace::Register, *It, Into.Origins)) {
        It = Into.Origins.SafeRegisters.erase(It);
        Changed = true;
      } else
        ++It;
    }
  } else if (Incoming.Origins.RegistersDefaultUnsafe) {
    // The old default-safe input has no finite safe table. Test its old
    // predicate before changing the default and install only common safe bytes.
    for (uint64_t Byte : Incoming.Origins.SafeRegisters)
      if (!unsafeOriginByte(SymSpace::Register, Byte, Into.Origins) &&
          !unsafeOriginByte(SymSpace::Register, Byte, Incoming.Origins))
        Into.Origins.SafeRegisters.insert(Byte);
    Into.Origins.RegistersDefaultUnsafe = true;
    Changed = true;
  }
  const auto OldUnsafe = Into.Origins.UnsafeScalars.size();
  Into.Origins.UnsafeScalars.insert(Incoming.Origins.UnsafeScalars.begin(),
                                    Incoming.Origins.UnsafeScalars.end());
  Changed |= OldUnsafe != Into.Origins.UnsafeScalars.size();
  const auto OldUndefined = Into.Origins.UndefinedFlags.size();
  Into.Origins.UndefinedFlags.insert(Incoming.Origins.UndefinedFlags.begin(),
                                     Incoming.Origins.UndefinedFlags.end());
  Changed |= OldUndefined != Into.Origins.UndefinedFlags.size();
  for (auto It = Into.Origins.ExternalTemporaries.begin();
       It != Into.Origins.ExternalTemporaries.end();) {
    if (!Incoming.Origins.ExternalTemporaries.count(*It)) {
      It = Into.Origins.ExternalTemporaries.erase(It);
      Changed = true;
    } else {
      ++It;
    }
  }
  for (auto It = Into.Origins.ExternalFrameBytes.begin();
       It != Into.Origins.ExternalFrameBytes.end();) {
    if (!Incoming.Origins.ExternalFrameBytes.count(*It)) {
      It = Into.Origins.ExternalFrameBytes.erase(It);
      Changed = true;
    } else {
      ++It;
    }
  }
  return Changed;
}

bool unsafeOrigin(const NdVar &Value, const FrameOrigins &Origins) {
  if (Value.isConst())
    return false;
  const SymSpace Space =
      Value.isReg() ? SymSpace::Register : SymSpace::Temporary;
  for (uint16_t I = 0; I < Value.Size; ++I)
    if (unsafeOriginByte(Space, Value.Offset + I, Origins))
      return true;
  return false;
}

void setUnsafeOrigin(const NdVar &Value, bool Unsafe, FrameOrigins &Origins) {
  if (!Value.isReg() && !Value.isTemp())
    return;
  const SymSpace Space =
      Value.isReg() ? SymSpace::Register : SymSpace::Temporary;
  for (uint16_t I = 0; I < Value.Size; ++I) {
    const ByteKey Key{Space, Value.Offset + I};
    if (Unsafe)
      Origins.UnsafeScalars.insert(Key);
    else
      Origins.UnsafeScalars.erase(Key);
    if (Value.isTemp()) {
      if (Unsafe)
        Origins.ExternalTemporaries.erase(Value.Offset + I);
      else
        Origins.ExternalTemporaries.insert(Value.Offset + I);
    } else if (Origins.RegistersDefaultUnsafe) {
      if (Unsafe)
        Origins.SafeRegisters.erase(Value.Offset + I);
      else
        Origins.SafeRegisters.insert(Value.Offset + I);
    }
  }
}

std::optional<uint64_t> constantWord(const Constants &State,
                                     SymRegisterRange Range,
                                     llvm::endianness Order) {
  uint64_t Value = 0;
  for (uint16_t I = 0; I < Range.Bytes; ++I) {
    const auto Found = State.find({SymSpace::Register, Range.Offset + I});
    if (Found == State.end())
      return std::nullopt;
    const unsigned Shift =
        8 * (Order == llvm::endianness::little ? I : Range.Bytes - I - 1);
    Value |= uint64_t{Found->second} << Shift;
  }
  return Value;
}

std::optional<uint64_t>
constantFrameWord(const std::map<uint64_t, uint8_t> &Bytes,
                  SpecializationFrameSlot Slot, llvm::endianness Order) {
  uint64_t Value = 0;
  for (uint16_t I = 0; I < Slot.Bytes; ++I) {
    const auto Found = Bytes.find(static_cast<uint64_t>(Slot.Offset) + I);
    if (Found == Bytes.end())
      return std::nullopt;
    const unsigned Shift =
        8 * (Order == llvm::endianness::little ? I : Slot.Bytes - I - 1);
    Value |= uint64_t{Found->second} << Shift;
  }
  return Value;
}

bool scalarLocation(const NdVar &Value) {
  return Value.isReg() || Value.isTemp();
}

bool validValue(const NdVar &Value) {
  return (scalarLocation(Value) || Value.isConst()) && Value.Size != 0 &&
         Value.Size <= 8 &&
         (Value.isConst() || Value.Offset <= InvalidVA - (Value.Size - 1));
}

// Keep whole-width values separate from scalar addresses, controls and counts.
// SymExec owns their semantics; this path never splits a guest memory access
// or supplies a wide input to a scalar source/proof interface.
bool supportedWideOperation(const LowOp &Op,
                            const SpecializationOptions &Options) {
  if (!Options.ExplicitMachineState || !Options.NormalNonfaultingExecution ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None)
    return false;
  const auto Wide = [](const NdVar &V) {
    return V.Size == 16 && (scalarLocation(V) || V.isConst()) &&
           (V.isConst() || V.Offset <= InvalidVA - 15);
  };
  const bool Output = scalarLocation(Op.Output) && Wide(Op.Output);
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_NOT:
    return Output && Op.NumInputs == 1 && Wide(Op.Inputs[0]);
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    return Output && Op.NumInputs == 1 && validValue(Op.Inputs[0]);
  case NdOp::CONCAT: {
    // Packed lanes are assembled incrementally, so intermediate pieces need
    // not have a power-of-two width. Keep the complete value bounded to 128
    // bits and require exact concatenation without truncation or padding.
    const auto Piece = [](const NdVar &V) {
      return V.Size && V.Size <= 16 && (scalarLocation(V) || V.isConst()) &&
             (V.isConst() || V.Offset <= InvalidVA - (V.Size - 1));
    };
    return scalarLocation(Op.Output) && Piece(Op.Output) && Op.NumInputs == 2 &&
           Piece(Op.Inputs[0]) && Piece(Op.Inputs[1]) &&
           Op.Output.Size == Op.Inputs[0].Size + Op.Inputs[1].Size;
  }
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_MULT:
    return Output && Op.NumInputs == 2 && Wide(Op.Inputs[0]) &&
           Wide(Op.Inputs[1]);
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
    return scalarLocation(Op.Output) && Op.Output.Size == 1 &&
           validValue(Op.Output) && Op.NumInputs == 2 && Wide(Op.Inputs[0]) &&
           Wide(Op.Inputs[1]);
  case NdOp::SUBBYTES:
    return scalarLocation(Op.Output) && validValue(Op.Output) &&
           Op.NumInputs == 2 && Wide(Op.Inputs[0]) && Op.Inputs[1].isConst() &&
           validValue(Op.Inputs[1]) &&
           Op.Inputs[1].Offset <= 16U - Op.Output.Size;
  case NdOp::LOAD:
  case NdOp::STORE: {
    const bool Load = Op.Opcode == NdOp::LOAD;
    const unsigned Arity = Load ? 1 : 2;
    if (Op.NumInputs != Arity && Op.NumInputs != Arity + 1)
      return false;
    if (Op.NumInputs == Arity + 1 &&
        (!Op.Inputs[0].isConst() || !validValue(Op.Inputs[0])))
      return false;
    const auto Memory = lowMemoryOperands(Op);
    return Memory.Complete && Memory.AccessSize == 16 &&
           validValue(*Memory.Address) &&
           (Load ? Output
                 : Op.Output.Size == 0 && Memory.StoredValue &&
                       Wide(*Memory.StoredValue));
  }
  default:
    return false;
  }
}

/// The allowlist is intentionally narrower than SymExec. In particular its BV
/// division model does not certify architectural division faults, and naming an
/// opaque result is not permission to publish a replacement of its instruction.
bool supported(const LowOp &Op, const SpecializationOptions &Options) {
  if (Op.Opcode == NdOp::INTRINSIC)
    if (const auto Store = retainedStoreEvaluation(Op, Options))
      return supportedWideOperation(*Store, Options);
  if (Op.Opcode == NdOp::ATOMIC_CMPXCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
      Op.Opcode == NdOp::ATOMIC_XCHG)
    return Options.ExplicitMachineState && Options.NormalNonfaultingExecution &&
           supportsAtomicWritePreservation(Op);
  if (Op.NumInputs > std::size(Op.Inputs) ||
      Op.MemoryOrdering != NdMemoryOrdering::None)
    return false;
  if (Op.Output.Size > 8 ||
      std::any_of(Op.Inputs, Op.Inputs + Op.NumInputs,
                  [](const NdVar &V) { return V.Size > 8; }))
    return supportedWideOperation(Op, Options);
  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default &&
      !supportsRuntimeMemoryOperation(Op, Options))
    return false;
  for (unsigned I = 0; I < Op.NumInputs; ++I)
    if (!validValue(Op.Inputs[I]))
      return false;
  const bool Output = scalarLocation(Op.Output) && validValue(Op.Output);
  const bool NoOutput = Op.Output.Size == 0;
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::INT_NEGATE:
  case NdOp::INT_NOT:
  case NdOp::INT_NEG2:
  case NdOp::BOOL_NOT:
  case NdOp::POPCOUNT:
  case NdOp::LZCOUNT:
    return Output && Op.NumInputs == 1;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_MULT:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::CONCAT:
  case NdOp::SUBBYTES:
    return Output && Op.NumInputs == 2;
  case NdOp::SELECT:
    return Output && Op.NumInputs == 3;
  case NdOp::EXTRACT:
    return Output && Op.NumInputs == 3;
  case NdOp::INSERT:
    return Output && Op.NumInputs == 4;
  case NdOp::LOAD:
    return Output && (Op.NumInputs == 1 || Op.NumInputs == 2) &&
           lowMemoryOperands(Op).Complete;
  case NdOp::STORE:
    return NoOutput && (Op.NumInputs == 2 || Op.NumInputs == 3) &&
           lowMemoryOperands(Op).Complete;
  case NdOp::BRANCH:
    return NoOutput && Op.NumInputs == 1 && Op.Inputs[0].isConst();
  case NdOp::COND_BR:
    return NoOutput && Op.NumInputs == 2 && Op.Inputs[0].isConst();
  case NdOp::INDIR_BR:
    return NoOutput && Op.NumInputs == 1;
  case NdOp::RETURN:
    return NoOutput && Op.NumInputs <= 1;
  case NdOp::NOP:
    return NoOutput && Op.NumInputs == 0;
  case NdOp::INTRINSIC:
    return x64::runtimeFlagsIntrinsic(Op, Options.X64FlagsProfile) ||
           detail::stringTransferShape(Op) ||
           supportsRuntimeControlOperation(Op, Options) ||
           (Options.X64CR8State && detail::taskPriorityOperation(Op));
  default:
    return false;
  }
}

enum class TargetSetResult { Exact, Unknown, BudgetExceeded };

TargetSetResult finiteTargets(SymContext &Ctx, SymRef Value,
                              std::set<uint64_t> &Targets, uint32_t Limit) {
  std::set<SymRef> Visited;
  std::vector<SymRef> Pending{Value};
  while (!Pending.empty()) {
    const SymRef Current = Pending.back();
    Pending.pop_back();
    if (!Current)
      return TargetSetResult::Unknown;
    if (!Visited.insert(Current).second)
      continue;
    if (const auto Constant = Ctx.asConst(Current)) {
      if (Constant->getBitWidth() > 64)
        return TargetSetResult::Unknown;
      Targets.insert(Constant->getZExtValue());
      if (Targets.size() > Limit)
        return TargetSetResult::BudgetExceeded;
      continue;
    }
    if (Ctx.node(Current).Op != SymOp::Ite)
      return TargetSetResult::Unknown;
    Pending.push_back(Ctx.operand(Current, 1));
    Pending.push_back(Ctx.operand(Current, 2));
  }
  return TargetSetResult::Exact;
}

LowOp branchTo(int NodeId) {
  LowOp Op;
  Op.Opcode = NdOp::BRANCH;
  // Until final publication control constants name node IDs, not guest VAs.
  Op.addInput(NdVar::cst(static_cast<uint64_t>(NodeId), 8));
  return Op;
}

// Candidates are precision requests, never semantic facts. A failed attempt
// may propose fields, but only a complete fresh fixed point may be published.
enum class ControlDemand {
  Target,
  Memory,
  Producer,
  Closure,
  DeferredProducer,
  DeferredGuard
};
using ProducerDemand =
    std::tuple<va_t, InstructionMode, bool, uint64_t, uint16_t>;
struct DeferredProducerDemand {
  uint64_t CarrierOffset;
  uint16_t CarrierBytes;
  uint64_t DemandedBits;
};
struct ProducerBitView {
  uint32_t Low;
  uint32_t Bits;
};

struct ControlRefinement {
  explicit ControlRefinement(uint64_t CacheWords) : Proofs(CacheWords) {}
  detail::FiniteQueryCache Proofs;
  std::unique_ptr<RecoveryMachineExitLookup> MachineExits;
  std::unique_ptr<RecoveryReturningCallLookup> ReturningCalls;
  std::vector<SymRegisterRange> Registers;
  std::vector<SpecializationFrameSlot> Slots;
  std::vector<SymRegisterRange> ContextRegisters;
  std::vector<SpecializationFrameSlot> ContextSlots;
  std::vector<SymRegisterRange> PendingContextRegisters;
  std::vector<SpecializationFrameSlot> PendingContextSlots;
  // Exact direct-memory nominations must survive until context promotion is
  // decided, even when a wider relation could carry their bits.
  std::vector<SymRegisterRange> AddressRegisters;
  std::vector<SpecializationFrameSlot> AddressSlots;
  std::map<ProducerDemand, uint64_t> ProducerDemands;
  std::map<ProducerDemand, uint64_t> PendingProducerDemands;
  std::map<std::pair<va_t, InstructionMode>, std::set<uint64_t>> FrameWordHints;
  std::map<ProducerDemand, DeferredProducerDemand> DeferredProducerDemands;
  std::map<ProducerDemand, DeferredProducerDemand> DeferredGuardDemands;
  uint64_t Visits = 0;
  uint32_t CreatedNodes = 0;
  // A complete low-bit partition of the physical entry root, never an ABI
  // assumption. Nominations carry no facts; each case still proves offsets.
  uint32_t FrameMask = 0;
  // At most 31 distinct proper low-bit masks fit the supported nominations.
  // Optional business values may nominate wider masks than a real stack use;
  // try smaller cases first instead of imposing their maximum on every root.
  std::set<uint32_t> CandidateFrameMasks;
  // Precision requests only: a complete fresh edge proof must establish the
  // cases. Physical ranges survive control-field renumbering across retries.
  std::map<std::pair<va_t, InstructionMode>, SymRegisterRange>
      RegisterPartitions;
  std::map<std::pair<va_t, InstructionMode>,
           std::set<std::pair<uint64_t, uint16_t>>>
      ContextRegisterOmissions;
  std::map<std::pair<va_t, InstructionMode>, int64_t> FramePartitions;
  std::map<std::pair<va_t, InstructionMode>, std::vector<uint64_t>> TargetHints;
  bool BudgetExceeded = false;
  bool FieldBudgetExceeded = false;
  bool PrecisionFailure = false;
  // Finite dispatch is already a valid abstraction. Walk its optional guard
  // dependencies only after the existing precision mechanisms have stalled.
  bool DiscoverFiniteGuards = false;

  void exceedFieldBudget() {
    BudgetExceeded = true;
    FieldBudgetExceeded = true;
  }
};

template <class Field>
std::vector<Field>
canonicalControlFields(const std::vector<Field> &Existing,
                       const std::vector<Field> &Pending, size_t ManualCount,
                       const std::vector<Field> &Contexts,
                       const std::vector<Field> &PendingContexts,
                       const std::vector<Field> &AddressFields) {
  std::vector<Field> All = Existing;
  All.insert(All.end(), Pending.begin(), Pending.end());
  std::vector<Field> Result;
  for (size_t I = 0; I < All.size(); ++I) {
    const auto &Candidate = All[I];
    const auto ContainsExact = [&](const auto &Fields) {
      return std::any_of(Fields.begin(), Fields.end(), [&](const auto &Other) {
        return Candidate.Offset == Other.Offset &&
               Candidate.Bytes == Other.Bytes;
      });
    };
    bool Redundant = false;
    if (I >= ManualCount && !ContainsExact(Contexts) &&
        !ContainsExact(PendingContexts) && !ContainsExact(AddressFields))
      for (size_t J = 0; J < All.size(); ++J) {
        if (I == J)
          continue;
        const auto &Other = All[J];
        const uint64_t Delta = static_cast<uint64_t>(Candidate.Offset) -
                               static_cast<uint64_t>(Other.Offset);
        if (Delta < Other.Bytes && Candidate.Bytes <= Other.Bytes - Delta &&
            (Candidate.Bytes != Other.Bytes || J < I)) {
          Redundant = true;
          break;
        }
      }
    if (!Redundant)
      Result.push_back(Candidate);
  }
  return Result;
}

size_t canonicalControlCount(const SpecializationOptions &Options,
                             const ControlRefinement &Refinement,
                             size_t ManualRegisters, size_t ManualSlots) {
  return canonicalControlFields(Options.ControlRegisters, Refinement.Registers,
                                ManualRegisters, Refinement.ContextRegisters,
                                Refinement.PendingContextRegisters,
                                Refinement.AddressRegisters)
             .size() +
         canonicalControlFields(Options.ControlFrameSlots, Refinement.Slots,
                                ManualSlots, Refinement.ContextSlots,
                                Refinement.PendingContextSlots,
                                Refinement.AddressSlots)
             .size();
}

enum class GuardFieldAction { None, Add, PromoteContext };
struct GuardRefinementRequest {
  GuardFieldAction FieldAction;
  uint64_t ProducerBits;

  bool useful() const {
    return FieldAction != GuardFieldAction::None || ProducerBits;
  }
};

// Selection and activation must agree about whether a guard can request new
// precision. Otherwise an exhausted inner dispatch can permanently hide the
// outer guard that would exclude its whole unsupported arm.
GuardRefinementRequest guardRefinementRequest(
    const ProducerDemand &Demand, const DeferredProducerDemand &Carrier,
    const SpecializationOptions &Options, const ControlRefinement &Refinement,
    size_t ManualRegisters, size_t ManualSlots) {
  const auto Classify = [&](const auto &Existing, const auto &Contexts,
                            size_t ManualCount, const auto &Field) {
    const auto Same = [&](const auto &Other) {
      return Field.Offset == Other.Offset && Field.Bytes == Other.Bytes;
    };
    if (std::none_of(Existing.begin(), Existing.end(), Same))
      return GuardFieldAction::Add;
    if (std::none_of(Existing.begin(), Existing.begin() + ManualCount, Same) &&
        std::none_of(Contexts.begin(), Contexts.end(), Same))
      return GuardFieldAction::PromoteContext;
    return GuardFieldAction::None;
  };
  const auto Action =
      std::get<2>(Demand)
          ? Classify(
                Options.ControlRegisters, Refinement.ContextRegisters,
                ManualRegisters,
                SymRegisterRange{Carrier.CarrierOffset, Carrier.CarrierBytes})
          : Classify(Options.ControlFrameSlots, Refinement.ContextSlots,
                     ManualSlots,
                     SpecializationFrameSlot{
                         static_cast<int64_t>(Carrier.CarrierOffset),
                         Carrier.CarrierBytes});
  const auto Known = Refinement.ProducerDemands.find(Demand);
  return {Action,
          Carrier.DemandedBits &
              ~(Known == Refinement.ProducerDemands.end() ? uint64_t{0}
                                                          : Known->second)};
}

class Specializer {
public:
  Specializer(SpecializationProvider &Provider, SpecializationCursor Entry,
              const SpecializationOptions &Options, size_t ManualRegisters,
              size_t ManualSlots, ControlRefinement &Refinement,
              SpecializationResult Previous,
              std::shared_ptr<const SpecializationRawEnvironment> RawDomain)
      : Provider(Provider), Entry(Entry), Options(Options),
        RawDomain(std::move(RawDomain)), ManualRegisters(ManualRegisters),
        ManualSlots(ManualSlots), Refinement(Refinement),
        Result(std::move(Previous)) {
    Result.Diagnostic.clear();
  }

  SpecializationResult run();
  SpecializationResult closeProducerDemands(SpecializationResult Previous);
  SpecializationResult refineRegisterPartition(SpecializationResult Previous,
                                               bool &Changed);
  void refineFailureGuards();
  bool sawFiniteDispatch() const { return SawFiniteDispatch; }
  bool needsNativeReturnStoreRefinement() const {
    return NativeReturnStoreFailure;
  }
  bool needsRuntimeValidityRefinement() const { return RuntimeValidityFailure; }
  SpecializationResult refineTargetContexts(SpecializationResult Previous,
                                            bool &Changed);

private:
  bool fail(SpecializationStatus Status, std::string Message) {
    Result.Status = Status;
    Result.Diagnostic =
        FailureCursor == InvalidVA
            ? std::move(Message)
            : "at 0x" + llvm::utohexstr(FailureCursor) + ": " + Message;
    Failed = true;
    return false;
  }
  void discover(SymState &State, SymRef Value, SymRef Root,
                ControlDemand Demand = ControlDemand::Target,
                bool SeparateContexts = false);
  llvm::SmallVector<uint64_t, 4> producerMasks(SpecializationCursor Successor,
                                               uint32_t Field) const;
  llvm::SmallVector<ProducerBitView, 4>
  producerViews(SpecializationCursor Successor, uint32_t Field) const;
  bool admitDestination(SpecializationCursor Cursor);
  std::optional<SpecializationCursor>
  uniqueSuccessor(const SpecializationInstruction &Instruction, StepResult Flow,
                  SymExec &Exec, SymContext &Ctx);
  int enqueue(SpecializationCursor Cursor, const Projection &Incoming);
  bool evaluate(int Id);
  bool visitDiscovery();
  bool preparePredecessors();
  void schedulePredecessors(SpecializationCursor Cursor);
  bool emitTargets(Node &Draft, const SpecializationInstruction &Instruction,
                   const LowOp &Original, LowOp Residual, SymExec &Exec,
                   SymContext &Ctx, SymState &State, SymRef FrameRoot,
                   llvm::ArrayRef<SymRef> ObjectRoots,
                   const FrameOrigins &Origins, const FrameFacts &Frame,
                   StepResult Flow, bool CertifiedOuterReturn);
  bool publish();
  SymRef controlValue(SymState &State, SymRef Root, uint32_t Field);
  SymRef controlPredicate(SymState &State, SymRef Root,
                          const ControlRelation &Relation);
  FiniteValues enumerate(SymContext &Ctx, SymRef Predicate,
                         llvm::ArrayRef<SymRef> Values, uint32_t Limit,
                         detail::FiniteValueObserver Observe = {});
  bool proveTargetHintCoverage(SymContext &Ctx,
                               const SpecializationInstruction &Instruction,
                               SymRef Predicate, SymRef TargetValue,
                               uint32_t TargetLimit, uint16_t TargetBytes,
                               std::set<uint64_t> *Targets = nullptr);
  bool projectEdge(SymState &State, SymRef Root,
                   llvm::ArrayRef<SymRef> ObjectRoots,
                   const FrameOrigins &Origins, const FrameFacts &Frame,
                   SymRef Predicate, SpecializationCursor Successor,
                   const Projection &Incoming, Projection &Out,
                   bool &Reachable);
  bool projectRange(SymContext &Ctx, SymRef Predicate, SymRef Value,
                    SymRef Root, uint32_t Field, uint64_t Mask, Projection &Out,
                    bool &Reachable);
  bool projectUnsignedBounds(
      SymContext &Ctx, SymRef Predicate, SymRef Value, SymRef Root,
      std::optional<std::pair<uint64_t, uint64_t>> &Bounds, bool &Reachable);
  int addDispatchNode(const LowInstructionBoundary &Origin, const NdVar &Target,
                      uint64_t Value, int Taken, int Other,
                      bool Synthetic = false);
  bool
  lowerImmutableRead(const LowOp &Original,
                     llvm::ArrayRef<std::pair<uint64_t, llvm::APInt>> Values,
                     std::vector<LowOp> &Ops);
  bool addFrameDispatch(llvm::ArrayRef<int> Entries);
  enum class FrameOffsetProof { Optional, Demanded, Required };
  std::optional<uint64_t>
  frameOffset(SymContext &Ctx, SymRef Predicate, SymRef Value, SymRef Root,
              FrameOffsetProof Proof = FrameOffsetProof::Optional,
              bool *RootDependent = nullptr);
  SymRef memoryExtentsOverlap(SymContext &Ctx, SymRef Left, uint64_t LeftBytes,
                              SymRef Right, uint64_t RightBytes,
                              SymRef NormalizedDistance = {});
  bool chargeObjectWork(uint64_t Count);
  bool chargeCallWork(uint64_t Count);
  bool applyReturningCall(SymState &State, SymRef FrameRoot, SymRef CallerStack,
                          int64_t PreservedBegin,
                          const SpecializationReturningCall &Call,
                          const RecoveryCallTransition &Policy,
                          llvm::ArrayRef<ReturningCallFrameOutput> Outputs,
                          FrameOrigins &Origins, FrameFacts &Frame);
  bool applyReturningResultObject(SymExec &Exec, SymState &State,
                                  SymRef FrameRoot,
                                  std::vector<SymRef> &ObjectRoots,
                                  const SpecializationReturningCall &Call,
                                  const RecoveryCallTransition &Policy,
                                  SymRef SizeValue, FrameFacts &Frame);
  bool createObjectRoots(SymContext &Ctx, std::vector<SymRef> &Roots);
  std::optional<EntryPointer> objectPointer(SymContext &Ctx, SymRef Value,
                                            llvm::ArrayRef<SymRef> Roots);
  std::optional<EntryPointer>
  storedPointer(SymContext &Ctx, SymRef Predicate, SymRef Value,
                SymRef FrameRoot, llvm::ArrayRef<SymRef> ObjectRoots,
                FrameOffsetProof Proof = FrameOffsetProof::Optional);
  bool projectObjects(SymState &State, llvm::ArrayRef<SymRef> Roots,
                      Projection &Out);
  bool projectObjectRegisterRanges(SymState &State,
                                   llvm::ArrayRef<SymRef> Roots,
                                   const FrameFacts &Frame, SymRef Predicate,
                                   const Projection &Incoming, Projection &Out);

  SpecializationProvider &Provider;
  SpecializationCursor Entry;
  const SpecializationOptions &Options;
  const std::shared_ptr<const SpecializationRawEnvironment> RawDomain;
  std::vector<RecoveryResultObjectSite> ReturnedObjects;
  const size_t ManualRegisters;
  const size_t ManualSlots;
  ControlRefinement &Refinement;
  SpecializationResult Result;
  // Borrowed only while evaluate() owns the matching context and cache.
  MBARewriteCache *FrameRewrites = nullptr;
  // Reuse only the unsearched encoding of one path predicate in this node.
  detail::FiniteDomainEncoding *FiniteEncoding = nullptr;
  // Borrowed only while evaluate() owns the matching fresh symbolic state.
  const std::map<uint64_t, SymRef> *FrameRangeSeeds = nullptr;
  // Borrowed only while emitTargets() projects this transfer's successors.
  detail::ControlDependencyCache *DependencyCache = nullptr;
  std::vector<Node> Nodes;
  std::vector<LiveNativeCallReturnCell> LiveNativeCallReturnCells;
  std::map<ContextKey, int> Indices;
  std::map<std::pair<va_t, InstructionMode>, uint32_t> ContextCounts;
  std::deque<int> Pending;
  int EntryNode = 0;
  uint32_t FrameResidue = 0;
  bool Failed = false;
  int FailureNode = -1;
  bool SawUndecidedGuard = false;
  // Preserve the attempt-wide signal for failure-driven guard nomination.
  bool SawUnprovedNativeReturnStore = false;
  // Only writes in the current rebuilt node can taint its outgoing words.
  bool SawUnprovedNativeReturnStoreInNode = false;
  bool NativeReturnStoreFailure = false;
  bool RuntimeValidityFailure = false;
  bool SawFiniteDispatch = false;
  va_t FailureCursor = InvalidVA;
  SpecializationCursor DemandCursor;
  std::set<uint64_t> AffineCandidates;
  bool ReplayingDemands = false;
  std::map<std::pair<va_t, InstructionMode>, std::set<int>> Predecessors;
  std::deque<int> DemandQueue;
  std::set<int> QueuedDemands;
  // A distinct temporary is needed only in synthetic finite-target dispatch.
  // Native temporaries are checked before publication to prevent collisions.
  static constexpr uint64_t DispatchTemp = uint64_t{1} << 62;
  static constexpr uint64_t ReadAddressTemp = DispatchTemp + 8;
  static constexpr uint64_t ReadConditionTemp = DispatchTemp + 16;
  static constexpr uint64_t NativeReturnTemp = DispatchTemp + 24;
  static constexpr uint64_t NativeCallTargetTemp = DispatchTemp + 32;
  static constexpr uint64_t FrameAddressTemp = DispatchTemp + 40;
  static constexpr uint64_t FrameValueTemp = DispatchTemp + 48;
  static constexpr uint64_t DispatchTargetTemp = DispatchTemp + 56;
};

/// Complete modular byte footprints, including partial/straddling overlap.
SymRef Specializer::memoryExtentsOverlap(SymContext &Ctx, SymRef Left,
                                         uint64_t LeftBytes, SymRef Right,
                                         uint64_t RightBytes,
                                         SymRef NormalizedDistance) {
  // Share the exact modular distance for object-domain queries, including
  // cells outside the declared frame. Independent forward/reverse subtraction
  // circuits can otherwise exhaust bounded SAT search for the same footprint.
  // A retained root-plus-offset relation may already supply a shorter distance.
  // Empty object domains retain the prior query shape.
  if (!NormalizedDistance && (!Options.EntryFrameExcludedObjects.empty() ||
                              !Options.EntryFrameLoadedObjects.empty()))
    NormalizedDistance = Ctx.mkSub(Left, Right);
  if (NormalizedDistance)
    return Ctx.mkOr(
        Ctx.mkUlt(NormalizedDistance, Ctx.mkConst(64, RightBytes)),
        Ctx.mkUlt(Ctx.mkNeg(NormalizedDistance), Ctx.mkConst(64, LeftBytes)));
  return Ctx.mkOr(
      Ctx.mkUlt(Ctx.mkSub(Left, Right), Ctx.mkConst(64, RightBytes)),
      Ctx.mkUlt(Ctx.mkSub(Right, Left), Ctx.mkConst(64, LeftBytes)));
}

bool Specializer::chargeObjectWork(uint64_t Count) {
  if (Result.EvaluatedOperations > Options.MaxOperations ||
      Count > Options.MaxOperations - Result.EvaluatedOperations)
    return fail(SpecializationStatus::BudgetExceeded,
                "entry object operation budget exhausted");
  Result.EvaluatedOperations += Count;
  return true;
}

bool Specializer::chargeCallWork(uint64_t Count) {
  if (Result.EvaluatedOperations > Options.MaxOperations ||
      Count > Options.MaxOperations - Result.EvaluatedOperations)
    return fail(SpecializationStatus::BudgetExceeded,
                "returning-call transition/provenance budget exhausted");
  Result.EvaluatedOperations += Count;
  return true;
}

bool Specializer::applyReturningCall(
    SymState &State, SymRef FrameRoot, SymRef CallerStack,
    int64_t PreservedBegin, const SpecializationReturningCall &Call,
    const RecoveryCallTransition &Policy,
    llvm::ArrayRef<ReturningCallFrameOutput> Outputs, FrameOrigins &Origins,
    FrameFacts &Frame) {
  const uint64_t Begin = static_cast<uint64_t>(PreservedBegin);
  const uint64_t Size =
      static_cast<uint64_t>(Options.EntryFrameBounds->End) - Begin;
  uint64_t Work = Options.MaxOperations - Result.EvaluatedOperations;
  const auto Current = State.materializedRegionRanges(FrameRoot, Work);
  Result.EvaluatedOperations = Options.MaxOperations - Work;
  if (!Current)
    return fail(SpecializationStatus::BudgetExceeded,
                "returning-call current-memory query budget exhausted");
  const uint64_t LookupCost = std::bit_width(Current->size()) + 1;
  const auto Keep = [&](uint64_t Offset, uint16_t Bytes) {
    // Byte-wise checks also handle cells that straddle modular offset zero.
    // No absent byte is read or promoted from historical load provenance.
    for (uint16_t I = 0; I < Bytes; ++I) {
      if (!chargeCallWork(LookupCost))
        return false;
      const uint64_t Byte = Offset + I;
      bool Preserved = Byte - Begin < Size;
      for (const auto &Range : Policy.PreservedFrameRanges) {
        if (!chargeCallWork(1))
          return false;
        const uint64_t RangeBegin = static_cast<uint64_t>(Range.Begin);
        Preserved |=
            Byte - RangeBegin < static_cast<uint64_t>(Range.End) - RangeBegin;
      }
      if (!Preserved)
        return false;
      auto At = std::upper_bound(Current->begin(), Current->end(), Byte,
                                 [](uint64_t Value, const auto &Range) {
                                   return Value < Range.Offset;
                                 });
      if (At == Current->begin())
        return false;
      --At;
      if (Byte - At->Offset >= At->Bytes)
        return false;
    }
    return true;
  };
  // Precharge sidecar traversal, replacement and retirement before copying.
  for (size_t Count :
       {Origins.UnsafeScalars.size(), Origins.SafeRegisters.size(),
        Origins.ExternalTemporaries.size(), Origins.ExternalFrameBytes.size(),
        Origins.UndefinedFlags.size(), Frame.AffineValues.size(),
        Frame.NativeReturnSlots.size(), Frame.ReturnedObjectSizes.size(),
        Frame.ReturnedObjectNonNull.size()})
    if (!chargeCallWork(Count) || !chargeCallWork(Count))
      return false;
  FrameFacts NextFrame;
  NextFrame.NativeStackActive = Frame.NativeStackActive;
  NextFrame.ReturnedObjectSizes = Frame.ReturnedObjectSizes;
  NextFrame.ReturnedObjectNonNull = Frame.ReturnedObjectNonNull;
  if (Frame.EntryReturnSlotIntact) {
    const auto &Slot = *Options.EntryReturnSlot;
    NextFrame.EntryReturnSlotIntact =
        Keep(static_cast<uint64_t>(Slot.Offset), Slot.Bytes);
  }
  for (const auto &[Offset, Value] : Frame.AffineValues)
    if (Keep(Offset, Policy.Stack.Size))
      NextFrame.AffineValues.emplace(Offset, Value);
  for (uint64_t Offset : Frame.NativeReturnSlots)
    if (Keep(Offset, Policy.Stack.Size))
      NextFrame.NativeReturnSlots.insert(Offset);
  FrameOrigins NextOrigins;
  NextOrigins.RegistersDefaultUnsafe = true;
  for (uint64_t Offset : Origins.ExternalFrameBytes)
    if (Keep(Offset, 1))
      NextOrigins.ExternalFrameBytes.insert(Offset);
  if (Failed)
    return false;
  for (const auto &Range : Policy.PreservedRegisters) {
    if (!chargeCallWork(1))
      return false;
    for (uint16_t I = 0; I < Range.Bytes; ++I) {
      if (!chargeCallWork(3))
        return false;
      const uint64_t Byte = Range.Offset + I;
      if (!unsafeOriginByte(SymSpace::Register, Byte, Origins))
        NextOrigins.SafeRegisters.insert(Byte);
      if (Origins.UndefinedFlags.count(Byte))
        NextOrigins.UndefinedFlags.insert(Byte);
    }
  }
  ReturningCallStateEffect Effect;
  Effect.MaxWork = Options.MaxOperations - Result.EvaluatedOperations;
  Effect.MaxNodes = Options.MaxSymbolicNodes;
  applyReturningCallState(State, FrameRoot, CallerStack, PreservedBegin,
                          Options.EntryFrameBounds->End,
                          Call.Original.Fallthrough.Address, Policy, Effect,
                          Outputs);
  Result.EvaluatedOperations += Effect.WorkUsed;
  if (Effect.Status != SpecializationStatus::Complete)
    // A failed composition belongs only to this evaluator and is discarded.
    return fail(Effect.Status, Effect.Diagnostic);
  for (const auto &Output : Outputs) {
    for (uint16_t I = 0; I < Output.Bytes; ++I) {
      const uint64_t Offset = Output.Offset + I;
      NextOrigins.ExternalFrameBytes.erase(Offset);
      for (auto It = NextFrame.AffineValues.begin();
           It != NextFrame.AffineValues.end();) {
        if (!chargeCallWork(1))
          return false;
        if (Offset - It->first < Policy.Stack.Size)
          It = NextFrame.AffineValues.erase(It);
        else
          ++It;
      }
      if (NextFrame.EntryReturnSlotIntact && Options.EntryReturnSlot &&
          Offset - static_cast<uint64_t>(Options.EntryReturnSlot->Offset) <
              Options.EntryReturnSlot->Bytes)
        NextFrame.EntryReturnSlotIntact = false;
    }
  }
  for (uint64_t Flag : Policy.FreshFlags)
    NextOrigins.UndefinedFlags.erase(Flag);
  setUnsafeOrigin(Policy.Stack, true, NextOrigins);
  setUnsafeOrigin(Policy.ProgramCounter, false, NextOrigins);
  Origins = std::move(NextOrigins);
  Frame = std::move(NextFrame);
  return true;
}

bool Specializer::applyReturningResultObject(
    SymExec &Exec, SymState &State, SymRef FrameRoot,
    std::vector<SymRef> &ObjectRoots, const SpecializationReturningCall &Call,
    const RecoveryCallTransition &Policy, SymRef SizeValue, FrameFacts &Frame) {
  if (!Policy.ReturnedObject)
    return true;
  const auto &Object = *Policy.ReturnedObject;
  if (!FrameRoot || !Options.EntryFrameBounds || !Policy.Stack.Size ||
      !Object.Result.isReg() || Object.Result.Size != Policy.Stack.Size ||
      !Object.Size.isReg() || Object.Size.Size != Policy.Stack.Size ||
      !SizeValue)
    return fail(SpecializationStatus::InvalidInput,
                "invalid returning-call result-object locations");
  auto &Ctx = State.context();
  const auto ExactSize = enumerate(Ctx, Exec.pathPredicate(), {SizeValue}, 1);
  if (Failed)
    return false;
  if (ExactSize.Status != FiniteValueStatus::Complete ||
      ExactSize.Tuples.size() != 1 || ExactSize.Tuples.front().size() != 1 ||
      !ExactSize.Tuples.front().front() ||
      ExactSize.Tuples.front().front() > INT64_MAX)
    return fail(SpecializationStatus::Unsupported,
                "returning-call result-object size is not an exact positive "
                "finite value");
  const uint64_t Size = ExactSize.Tuples.front().front();
  size_t Index = 0;
  for (; Index < ReturnedObjects.size(); ++Index) {
    if (!chargeObjectWork(1))
      return false;
    if (ReturnedObjects[Index].CallAddress == Call.Original.Origin.Address)
      break;
  }
  if (Index == ReturnedObjects.size() ||
      ReturnedObjects[Index].Locations.Result != Object.Result ||
      ReturnedObjects[Index].Locations.Size != Object.Size ||
      ReturnedObjects[Index].Locations.Exclusions != Object.Exclusions)
    return fail(SpecializationStatus::InvalidInput,
                "returning-call result object has no architecture owner");
  if (!chargeObjectWork(Object.Exclusions.size()))
    return false;
  const size_t RootIndex = Options.EntryFrameExcludedObjects.size() +
                           Options.EntryFrameLoadedObjects.size() + Index;
  if (RootIndex >= ObjectRoots.size() || !chargeObjectWork(3))
    return false;
  const size_t RootIdentity = RootIndex + 1;
  for (auto It = Frame.AffineValues.begin(); It != Frame.AffineValues.end();) {
    if (!chargeObjectWork(1))
      return false;
    if (It->second.Root == RootIdentity)
      It = Frame.AffineValues.erase(It);
    else
      ++It;
  }
  // A repeated call is independent of its predecessor, including any older
  // result from the same static site that remains in preserved memory.
  const SymRef Root = Ctx.mkFreshVar(64, "returning_call_object");
  ObjectRoots[RootIndex] = Root;
  State.write(SymSpace::Register, Object.Result.Offset, Root);
  Frame.ReturnedObjectSizes[Index] = Size;
  Frame.ReturnedObjectNonNull.erase(Index);
  const auto &Bounds = *Options.EntryFrameBounds;
  Exec.assume(detail::nullableObjectFramePredicate(Ctx, FrameRoot, Bounds.Begin,
                                                   Bounds.End, Root,
                                                   static_cast<int64_t>(Size)));
  for (const auto &Range : Object.Exclusions)
    Exec.assume(detail::nullableObjectExclusionPredicate(
        Ctx, Root, static_cast<int64_t>(Size), Range.Begin, Range.End));
  AffineCandidates.insert(Object.Result.Offset);
  if (Ctx.numNodes() > Options.MaxSymbolicNodes)
    return fail(SpecializationStatus::BudgetExceeded,
                "returning-call result-object node budget exhausted");
  return true;
}

bool Specializer::createObjectRoots(SymContext &Ctx,
                                    std::vector<SymRef> &Roots) {
  const size_t Count = Options.EntryFrameExcludedObjects.size() +
                       Options.EntryFrameLoadedObjects.size() +
                       ReturnedObjects.size();
  if (!chargeObjectWork(Count))
    return false;
  Roots.reserve(Count);
  for (size_t I = 0; I < Count; ++I) {
    Roots.push_back(Ctx.mkFreshVar(64, "entry_object"));
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "entry object symbolic-node budget exhausted");
  }
  return true;
}

std::optional<EntryPointer>
Specializer::objectPointer(SymContext &Ctx, SymRef Value,
                           llvm::ArrayRef<SymRef> Roots) {
  for (size_t I = 0; I < Roots.size(); ++I) {
    if (!chargeObjectWork(1))
      return std::nullopt;
    if (const auto Offset = affineDisplacement(Ctx, Value, Roots[I]))
      return EntryPointer{I + 1, *Offset};
  }
  return std::nullopt;
}

std::optional<EntryPointer>
Specializer::storedPointer(SymContext &Ctx, SymRef Predicate, SymRef Value,
                           SymRef FrameRoot, llvm::ArrayRef<SymRef> ObjectRoots,
                           FrameOffsetProof Proof) {
  if (const auto Offset = frameOffset(Ctx, Predicate, Value, FrameRoot, Proof))
    return EntryPointer{0, *Offset};
  return Failed ? std::nullopt : objectPointer(Ctx, Value, ObjectRoots);
}

bool Specializer::projectObjects(SymState &State, llvm::ArrayRef<SymRef> Roots,
                                 Projection &Out) {
  if (Roots.empty())
    return true;
  for (uint64_t Register : AffineCandidates) {
    if (!chargeObjectWork(1))
      return false;
    if (Out.AffineRegisters.count(Register))
      continue;
    if (const auto Pointer =
            objectPointer(State.context(),
                          State.read(SymSpace::Register, Register, 8), Roots))
      Out.AffineRegisters.emplace(Register, *Pointer);
    if (Failed)
      return false;
    if (State.context().numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "entry object projection symbolic-node budget exhausted");
  }
  for (const auto &Object : Options.EntryFrameLoadedObjects) {
    if (!chargeObjectWork(1))
      return false;
    const auto Value = State.loadMaterialized(
        State.context().mkConst(64, Object.PointerAddress), 8);
    if (Value)
      if (const auto Pointer = objectPointer(State.context(), Value, Roots))
        Out.AbsoluteAffineValues.emplace(Object.PointerAddress, *Pointer);
    if (Failed)
      return false;
    if (State.context().numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "loaded entry object projection symbolic-node budget "
                  "exhausted");
  }
  // A guest can write an object pointer to absolute memory after entry.
  // Project only complete current words that are exactly one declared root
  // plus a displacement. Joins intersect these facts before another node
  // can use them.
  uint64_t Work = Options.MaxOperations - Result.EvaluatedOperations;
  const auto Ranges = State.materializedAbsoluteRanges(Work);
  Result.EvaluatedOperations = Options.MaxOperations - Work;
  if (!Ranges)
    return true;
  SymContext &Ctx = State.context();
  const uint16_t PointerBytes = Ctx.width(Roots.front()) / 8;
  for (const auto &Range : *Ranges) {
    if (Range.Bytes < PointerBytes)
      continue;
    for (uint64_t I = 0; I <= Range.Bytes - PointerBytes; ++I) {
      const uint64_t Address = Range.Offset + I;
      if (Out.AbsoluteAffineValues.count(Address))
        continue;
      if (Roots.size() >= Options.MaxOperations - Result.EvaluatedOperations)
        return true;
      ++Result.EvaluatedOperations;
      const auto Value = State.loadMaterialized(
          Ctx.mkConst(Ctx.width(Roots.front()), Address), PointerBytes);
      if (!Value)
        continue;
      if (const auto Pointer = objectPointer(Ctx, Value, Roots))
        Out.AbsoluteAffineValues.emplace(Address, *Pointer);
      if (Failed)
        return false;
      if (Ctx.numNodes() > Options.MaxSymbolicNodes)
        return fail(SpecializationStatus::BudgetExceeded,
                    "current object projection symbolic-node budget "
                    "exhausted");
    }
  }
  return true;
}

bool Specializer::projectObjectRegisterRanges(
    SymState &State, llvm::ArrayRef<SymRef> Roots, const FrameFacts &Frame,
    SymRef Predicate, const Projection &Incoming, Projection &Out) {
  if (Frame.ReturnedObjectSizes.empty() ||
      (!Options.ProveStoreFrameSeparation &&
       !Options.ProveStoreReturnSlotSeparation))
    return true;
  SymContext &Ctx = State.context();
  const size_t ReturnBegin = Options.EntryFrameExcludedObjects.size() +
                             Options.EntryFrameLoadedObjects.size();
  for (uint64_t Register : AffineCandidates) {
    const SymRef Value = State.read(SymSpace::Register, Register, 8);
    const auto Exact = Out.AffineRegisters.find(Register);
    for (const auto &[Index, Size] : Frame.ReturnedObjectSizes) {
      const size_t RootIndex = ReturnBegin + Index;
      if (!Size || RootIndex >= Roots.size())
        continue;
      if (Exact != Out.AffineRegisters.end()) {
        if (Exact->second.Root == RootIndex + 1 && Exact->second.Offset <= Size)
          Out.ObjectRegisterRanges.emplace(
              Register, ObjectRegisterRange{RootIndex, Exact->second.Offset,
                                            Exact->second.Offset});
        break;
      }
      const SymRef Base = Roots[RootIndex];
      if (!Ctx.isVar(Base) || !Ctx.containsVariable(Value, Ctx.varId(Base)))
        continue;
      const SymRef Offset = Ctx.mkSub(Value, Base);
      // A failed or incomplete optional proof never creates a range. Once
      // containment is proved, partial endpoint searches retain the original
      // conservative bounds.
      const auto Check = [&](SymRef Bound) -> int {
        if (Result.EvaluatedOperations >= Options.MaxOperations) {
          fail(SpecializationStatus::BudgetExceeded,
               "object pointer range projection budget exhausted");
          return -1;
        }
        ++Result.EvaluatedOperations;
        if (Ctx.numNodes() > Options.MaxSymbolicNodes) {
          fail(SpecializationStatus::BudgetExceeded,
               "object pointer range projection node budget exhausted");
          return -1;
        }
        const auto Domain = enumerate(Ctx, Predicate, {Bound}, 1);
        if (Failed)
          return -1;
        if (Domain.Status == FiniteValueStatus::TooManyValues)
          return 2;
        if (Domain.Status != FiniteValueStatus::Complete ||
            Domain.Tuples.size() != 1)
          return -1;
        return Domain.Tuples.front() == std::vector<uint64_t>{1} ? 1 : 0;
      };
      if (Check(Ctx.mkUle(Offset, Ctx.mkConst(64, Size))) != 1) {
        if (Failed)
          return false;
        continue;
      }
      uint64_t Minimum = 0;
      uint64_t Ceiling = Size;
      while (Minimum < Ceiling) {
        const uint64_t Middle = Minimum + (Ceiling - Minimum) / 2 + 1;
        const int Above = Check(Ctx.mkUle(Ctx.mkConst(64, Middle), Offset));
        if (Failed)
          return false;
        if (Above < 0)
          break;
        if (Above == 1)
          Minimum = Middle;
        else
          Ceiling = Middle - 1;
      }
      uint64_t Maximum = Size;
      uint64_t Floor = 0;
      while (Floor < Maximum) {
        const uint64_t Middle = Floor + (Maximum - Floor) / 2;
        const int Below = Check(Ctx.mkUle(Offset, Ctx.mkConst(64, Middle)));
        if (Failed)
          return false;
        if (Below < 0)
          break;
        if (Below == 1)
          Maximum = Middle;
        else
          Floor = Middle + 1;
      }
      Out.ObjectRegisterRanges.emplace(
          Register, ObjectRegisterRange{RootIndex, Minimum, Maximum});
      break;
    }
  }
  for (auto Left = Out.ObjectRegisterRanges.begin();
       Left != Out.ObjectRegisterRanges.end(); ++Left)
    for (auto Right = std::next(Left); Right != Out.ObjectRegisterRanges.end();
         ++Right) {
      if (Left->second.RootIndex != Right->second.RootIndex)
        continue;
      if (!chargeObjectWork(1))
        return false;
      const auto LeftValue = State.read(SymSpace::Register, Left->first, 8);
      const auto RightValue = State.read(SymSpace::Register, Right->first, 8);
      const auto Pair = std::pair{Left->first, Right->first};
      bool Equal = LeftValue == RightValue;
      if (!Equal)
        if (const auto Offset = affineDisplacement(Ctx, LeftValue, RightValue))
          Equal = *Offset == 0;
      if (!Equal && Incoming.ObjectRegisterEqualities.count(Pair)) {
        const auto Proof =
            enumerate(Ctx, Predicate, {Ctx.mkEq(LeftValue, RightValue)}, 1);
        if (Failed)
          return false;
        Equal = Proof.Status == FiniteValueStatus::Complete &&
                Proof.Tuples == std::vector<std::vector<uint64_t>>{{1}};
      }
      if (Equal)
        Out.ObjectRegisterEqualities.insert(Pair);
    }
  return true;
}

std::optional<uint64_t> Specializer::frameOffset(SymContext &Ctx,
                                                 SymRef Predicate, SymRef Value,
                                                 SymRef Root,
                                                 FrameOffsetProof Proof,
                                                 bool *RootDependent) {
  if (RootDependent)
    *RootDependent = false;
  if (const auto Offset = affineDisplacement(Ctx, Value, Root)) {
    if (RootDependent)
      *RootDependent = true;
    return Offset;
  }
  if (!Root || !Value || Ctx.width(Value) != 64)
    return std::nullopt;
  // Recovery uses a fresh physical root in each node. Only expressions that
  // still contain that identity are optional pointer candidates; an unrelated
  // business value must not consume solver queries merely because it is wide.
  // This filter proves no nonalias, nonuniqueness, or reachability fact.
  std::set<SymRef> Seen;
  llvm::SmallVector<SymRef, 16> Work{Value};
  bool ContainsRoot = false;
  uint32_t CandidateMask = 0;
  uint64_t Visits = 1;
  if (!Options.MaxSymbolicNodes) {
    fail(SpecializationStatus::BudgetExceeded,
         "frame dependency walk exceeded its symbolic-node budget");
    return std::nullopt;
  }
  while (!Work.empty()) {
    const auto Current = Work.pop_back_val();
    if (Current == Root) {
      ContainsRoot = true;
      continue;
    }
    if (!Seen.insert(Current).second)
      continue;
    const auto Operands = Ctx.operands(Current);
    for (auto Operand : Operands) {
      if (Visits >= Options.MaxSymbolicNodes) {
        fail(SpecializationStatus::BudgetExceeded,
             "frame dependency walk exceeded its symbolic-node budget");
        return std::nullopt;
      }
      ++Visits;
      if (Ctx.op(Current) == SymOp::And && Ctx.width(Operand) <= 64)
        if (const auto Mask = Ctx.asConst(Operand)) {
          const auto Low = ~*Mask;
          if (Low.isMask() && !Low.isZero() && Low.getActiveBits() < 32)
            CandidateMask = std::max(CandidateMask,
                                     (uint32_t{1} << Low.getActiveBits()) - 1);
        }
      Work.push_back(Operand);
    }
  }
  if (RootDependent)
    *RootDependent = ContainsRoot;
  if (!ContainsRoot)
    return std::nullopt;
  // Alignment-shaped expressions are useful optional pointer facts. Other
  // root-dependent business arithmetic need not be proved just to preserve
  // its original operation. A demanded projection or required memory/control
  // offset also queries without an alignment-shaped nomination.
  if (Proof == FrameOffsetProof::Optional && !CandidateMask)
    return std::nullopt;
  detail::FrameOffsetNormalization Normalization;
  Normalization.Rewrites = FrameRewrites;
  Normalization.MaxWork =
      std::min(Options.MaxFrameOffsetNormalizationWorkPerProof,
               Result.EvaluatedOperations < Options.MaxOperations
                   ? Options.MaxOperations - Result.EvaluatedOperations
                   : uint64_t{0});
  const auto Offset =
      FiniteEncoding && &FiniteEncoding->context() == &Ctx
          ? detail::proveFrameOffset(
                *FiniteEncoding, Predicate, Value, Root,
                Options.MaxSolverQueries, Options.MaxSymbolicNodes,
                Result.SolverQueries, &Refinement.Proofs, &Normalization)
          : detail::proveFrameOffset(Ctx, Predicate, Value, Root, Options,
                                     Result.SolverQueries, &Refinement.Proofs,
                                     &Normalization);
  Result.EvaluatedOperations += Normalization.WorkUsed;
  switch (Offset.Status) {
  case detail::FrameOffsetStatus::Exact:
    return Offset.Offset;
  case detail::FrameOffsetStatus::Invalid:
    fail(SpecializationStatus::InvalidInput, "invalid frame-offset proof");
    break;
  case detail::FrameOffsetStatus::BudgetExceeded:
    if (Proof == FrameOffsetProof::Required ||
        Ctx.numNodes() > Options.MaxSymbolicNodes)
      fail(SpecializationStatus::BudgetExceeded,
           "frame-offset proof exceeded its solver or symbolic-node budget");
    break;
  case detail::FrameOffsetStatus::NonUnique:
    if (CandidateMask)
      Refinement.CandidateFrameMasks.insert(CandidateMask);
    break;
  case detail::FrameOffsetStatus::Infeasible:
    break;
  }
  return std::nullopt;
}

void Specializer::discover(SymState &State, SymRef Value, SymRef Root,
                           ControlDemand Demand, bool SeparateContexts) {
  if (!Options.DiscoverControlState || Refinement.BudgetExceeded)
    return;
  if (ReplayingDemands && Demand != ControlDemand::Closure)
    return;
  const auto Remaining = Options.MaxDiscoveryVisits - Refinement.Visits;
  auto Dependencies =
      DependencyCache
          ? DependencyCache->gather(State, Value, Root, Remaining)
          : detail::gatherControlDependencies(State, Value, Root, Remaining);
  Refinement.Visits += Dependencies.Visited;
  if (Dependencies.Status == detail::ControlDiscoveryStatus::BudgetExceeded) {
    Refinement.BudgetExceeded = true;
    return;
  }
  const auto Add = [&](auto &Pending, const auto &Existing, const auto &Field,
                       auto &ContextFields, auto &PendingContexts,
                       auto &AddressFields, bool Register, size_t ManualCount,
                       uint64_t DemandedBits) {
    if (Refinement.BudgetExceeded)
      return;
    if (Demand == ControlDemand::Memory &&
        std::none_of(
            AddressFields.begin(), AddressFields.end(), [&](const auto &Other) {
              return Field.Offset == Other.Offset && Field.Bytes == Other.Bytes;
            }))
      AddressFields.push_back(Field);
    auto Carrier = Field;
    bool HasCarrier = false;
    // A stored range is only a carrier for exact bit demands. A wider
    // carrier may retain a masked relation even when its full value is not
    // finite. Direct memory nominations retain their exact range, because
    // they may later be promoted to a context key over complete bytes.
    if (Demand != ControlDemand::Memory) {
      for (size_t I = 0; I < Existing.size(); ++I) {
        const auto &Other = Existing[I];
        const uint64_t Delta = static_cast<uint64_t>(Field.Offset) -
                               static_cast<uint64_t>(Other.Offset);
        if (Delta < Other.Bytes && Field.Bytes <= Other.Bytes - Delta &&
            (!HasCarrier || Other.Bytes < Carrier.Bytes)) {
          Carrier = Other;
          HasCarrier = true;
        }
      }
    }
    const auto Same = [&](const auto &Other) {
      return Carrier.Offset == Other.Offset && Carrier.Bytes == Other.Bytes;
    };
    // Symbolic inputs belong to this node's entry. Restrict backward producer
    // demands to that program point: a physical register may hold unrelated
    // business data in another handler. Locations nominate precision only.
    const ProducerDemand Producer{DemandCursor.Address, DemandCursor.Mode,
                                  Register, static_cast<uint64_t>(Field.Offset),
                                  Field.Bytes};
    const auto KnownBits = [&](const auto &Demands) {
      const auto It = Demands.find(Producer);
      return It == Demands.end() ? uint64_t{0} : It->second;
    };
    const uint64_t NewBits =
        DemandedBits & ~(KnownBits(Refinement.ProducerDemands) |
                         KnownBits(Refinement.PendingProducerDemands));
    if (Demand == ControlDemand::Closure) {
      // Close only dependencies carried by the current field set. A finite
      // producer can depend on many ordinary runtime inputs: allocating those
      // fields here would bypass the immediate/deferred refinement policy.
      if (HasCarrier && NewBits) {
        Refinement.PendingProducerDemands[Producer] |= NewBits;
        schedulePredecessors(DemandCursor);
      }
      return;
    }
    if (Demand == ControlDemand::DeferredProducer ||
        Demand == ControlDemand::DeferredGuard) {
      const bool Guard = Demand == ControlDemand::DeferredGuard;
      const uint64_t Bits = Guard ? DemandedBits : NewBits;
      auto &Demands = Guard ? Refinement.DeferredGuardDemands
                            : Refinement.DeferredProducerDemands;
      if (Bits) {
        const uint64_t CarrierOffset = static_cast<uint64_t>(Carrier.Offset);
        auto [It, Inserted] = Demands.emplace(
            Producer,
            DeferredProducerDemand{CarrierOffset, Carrier.Bytes, Bits});
        // Keep a common physical carrier across observations, falling back
        // to the original narrow location if the chosen ranges disagree.
        if (!Inserted) {
          if (It->second.CarrierOffset != CarrierOffset ||
              It->second.CarrierBytes != Carrier.Bytes) {
            It->second.CarrierOffset = static_cast<uint64_t>(Field.Offset);
            It->second.CarrierBytes = Field.Bytes;
          }
          It->second.DemandedBits |= Bits;
        }
      }
      return;
    }
    if (NewBits)
      Refinement.PendingProducerDemands[Producer] |= NewBits;
    const auto PromoteContext = [&](const auto &Location) {
      const auto Matches = [&](const auto &Other) {
        return Location.Offset == Other.Offset && Location.Bytes == Other.Bytes;
      };
      if (std::none_of(Existing.begin(), Existing.begin() + ManualCount,
                       Matches) &&
          std::none_of(ContextFields.begin(), ContextFields.end(), Matches) &&
          std::none_of(PendingContexts.begin(), PendingContexts.end(), Matches))
        PendingContexts.push_back(Location);
    };
    if (SeparateContexts)
      PromoteContext(Field);
    if (Demand == ControlDemand::Memory) {
      // A guard can make a complete relative pointer numerically narrow. Its
      // remaining byte demand still needs the original pointer's affine
      // context: a byte alone cannot key an entry-relative displacement.
      // Nominate only already tracked full address carriers, retaining the
      // narrow field and its exact producer bits independently. No fact is
      // introduced here; enqueue still requires a proved value or offset.
      for (const auto &Other : Existing) {
        const uint64_t Delta = static_cast<uint64_t>(Field.Offset) -
                               static_cast<uint64_t>(Other.Offset);
        if (Other.Bytes == 8 && Delta < Other.Bytes &&
            Field.Bytes <= Other.Bytes - Delta &&
            std::any_of(
                AddressFields.begin(), AddressFields.end(),
                [&](const auto &Address) {
                  return Address.Offset == Other.Offset &&
                         Address.Bytes == Other.Bytes;
                }))
          PromoteContext(Other);
      }
    }
    if (std::any_of(Existing.begin(), Existing.end(), Same)) {
      // First try relational propagation. If an exact memory address still
      // cannot be established on a later attempt, separate only its already
      // tracked dependencies by proved constants or frame displacements. This
      // is bounded context refinement, never a sample-based input binding.
      if (Demand == ControlDemand::Memory)
        PromoteContext(Field);
      return;
    }
    if (std::any_of(Pending.begin(), Pending.end(), Same))
      return;
    Pending.push_back(Carrier);
    // An eight-byte carrier contains at most 36 distinct byte ranges. Beyond
    // this coarse bound no later nomination can make the batch fit. Defer
    // the exact check until the whole batch can supply its wider carriers.
    const uint64_t RawCount =
        Options.ControlRegisters.size() + Options.ControlFrameSlots.size() +
        Refinement.Registers.size() + Refinement.Slots.size();
    if (RawCount > uint64_t{36} * Options.MaxControlFields) {
      Refinement.exceedFieldBudget();
      return;
    }
  };
  for (const auto &Range : Dependencies.RegisterRanges)
    Add(Refinement.Registers, Options.ControlRegisters,
        SymRegisterRange{Range.Offset, Range.Bytes},
        Refinement.ContextRegisters, Refinement.PendingContextRegisters,
        Refinement.AddressRegisters, true, ManualRegisters, Range.DemandedBits);
  for (const auto &Slot : Dependencies.FrameSlots)
    Add(Refinement.Slots, Options.ControlFrameSlots,
        SpecializationFrameSlot{Slot.Offset, Slot.Bytes},
        Refinement.ContextSlots, Refinement.PendingContextSlots,
        Refinement.AddressSlots, false, ManualSlots, Slot.DemandedBits);
  if (canonicalControlCount(Options, Refinement, ManualRegisters, ManualSlots) >
      Options.MaxControlFields)
    Refinement.exceedFieldBudget();
}

llvm::SmallVector<uint64_t, 4>
Specializer::producerMasks(SpecializationCursor Successor,
                           uint32_t Field) const {
  const bool Register = Field < Options.ControlRegisters.size();
  const uint64_t Offset =
      Register
          ? Options.ControlRegisters[Field].Offset
          : static_cast<uint64_t>(
                Options
                    .ControlFrameSlots[Field - Options.ControlRegisters.size()]
                    .Offset);
  const uint16_t Bytes =
      Register
          ? Options.ControlRegisters[Field].Bytes
          : Options.ControlFrameSlots[Field - Options.ControlRegisters.size()]
                .Bytes;
  llvm::SmallVector<uint64_t, 4> Masks;
  const bool Little = Options.ByteOrder == llvm::endianness::little;
  const auto &Demands = ReplayingDemands ? Refinement.PendingProducerDemands
                                         : Refinement.ProducerDemands;
  auto It =
      Demands.lower_bound({Successor.Address, Successor.Mode, Register, 0, 0});
  for (; It != Demands.end(); ++It) {
    const auto &[Address, Mode, IsRegister, DemandOffset, DemandBytes] =
        It->first;
    if (Address != Successor.Address || Mode != Successor.Mode ||
        IsRegister != Register)
      break;
    uint64_t Mask = 0;
    for (uint32_t Bit = 0; Bit < 8 * DemandBytes; ++Bit) {
      if (!(It->second & (uint64_t{1} << Bit)))
        continue;
      const uint64_t Byte =
          DemandOffset + (Little ? Bit / 8 : DemandBytes - 1 - Bit / 8);
      const uint64_t Relative = Byte - Offset;
      if (Relative < Bytes) {
        const uint32_t FieldBit =
            8 * (Little ? Relative : Bytes - 1 - Relative) + Bit % 8;
        Mask |= uint64_t{1} << FieldBit;
      }
    }
    if (Mask)
      Masks.push_back(Mask);
  }
  return Masks;
}

llvm::SmallVector<ProducerBitView, 4>
Specializer::producerViews(SpecializationCursor Successor,
                           uint32_t Field) const {
  const uint16_t Bytes =
      Field < Options.ControlRegisters.size()
          ? Options.ControlRegisters[Field].Bytes
          : Options.ControlFrameSlots[Field - Options.ControlRegisters.size()]
                .Bytes;
  llvm::SmallVector<ProducerBitView, 4> Views;
  uint64_t DemandedBits = 0;
  for (uint64_t Mask : producerMasks(Successor, Field))
    DemandedBits |= Mask;
  // Preserve exact bit demands between phases. Rounding a flag bit to a byte
  // would pull unrelated producers back into the next discovery round. Union
  // overlapping views and walk each contiguous run once, retaining gaps.
  for (uint32_t Bit = 0; Bit < 8 * Bytes;) {
    if (!(DemandedBits & (uint64_t{1} << Bit))) {
      ++Bit;
      continue;
    }
    const uint32_t First = Bit++;
    while (Bit < 8 * Bytes && (DemandedBits & (uint64_t{1} << Bit)))
      ++Bit;
    Views.push_back({First, Bit - First});
  }
  return Views;
}

bool Specializer::lowerImmutableRead(
    const LowOp &Original,
    llvm::ArrayRef<std::pair<uint64_t, llvm::APInt>> Values,
    std::vector<LowOp> &Ops) {
  const bool SameValue =
      std::all_of(Values.begin(), Values.end(), [&](const auto &Value) {
        return Value.second == Values.front().second;
      });
  // NdVar constants carry at most 64 bits. Materialize the complete value in
  // storage-order scalar parts, including both halves of an admitted wide read.
  const uint64_t Parts = (Original.Output.Size + 7) / 8;
  const uint64_t Count = SameValue ? Parts : (Parts + 1) * Values.size();
  // The original LOAD was already charged. Charge every additional residual
  // operation before materializing the replacement, including address capture.
  if (Count - 1 > Options.MaxOperations - Result.EvaluatedOperations)
    return fail(SpecializationStatus::BudgetExceeded,
                "immutable-read lowering operation budget exhausted");
  Result.EvaluatedOperations += Count - 1;
  const auto Add = [&](NdOp Opcode, NdVar Output,
                       std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = Original.Addr;
    Op.Seq = Original.Seq;
    for (const NdVar &Input : Inputs)
      Op.addInput(Input);
    Ops.push_back(Op);
  };
  const auto Address = *lowMemoryOperands(Original).Address;
  const NdVar Captured = NdVar::tmp(ReadAddressTemp, Address.Size);
  const NdVar Condition = NdVar::tmp(ReadConditionTemp, 1);
  if (!SameValue)
    // Capture before writing Output: a LOAD may overwrite its address register
    // or only some overlapping byte lanes of that register.
    Add(NdOp::COPY, Captured, {Address});
  const auto WriteValue = [&](const llvm::APInt &Value, bool Select) {
    for (uint16_t Offset = 0; Offset < Original.Output.Size; Offset += 8) {
      NdVar Part = Original.Output;
      Part.Offset += Offset;
      Part.Size = std::min<uint16_t>(8, Original.Output.Size - Offset);
      const unsigned Bit =
          8 * (Options.ByteOrder == llvm::endianness::little
                   ? Offset
                   : Original.Output.Size - Offset - Part.Size);
      const NdVar Number = NdVar::scalar(
          Value.extractBitsAsZExtValue(Part.Size * 8, Bit), Part.Size);
      if (Select)
        Add(NdOp::SELECT, Part, {Condition, Number, Part});
      else
        Add(NdOp::COPY, Part, {Number});
    }
  };
  WriteValue(Values.back().second, false);
  if (!SameValue)
    for (size_t I = Values.size() - 1; I > 0; --I) {
      Add(NdOp::INT_EQUAL, Condition,
          {Captured, NdVar::scalar(Values[I - 1].first, Address.Size)});
      WriteValue(Values[I - 1].second, true);
    }
  return true;
}

SymRef Specializer::controlValue(SymState &State, SymRef Root, uint32_t Field) {
  if (Field < Options.ControlRegisters.size()) {
    const auto &Range = Options.ControlRegisters[Field];
    return State.read(SymSpace::Register, Range.Offset, Range.Bytes);
  }
  const auto &Slot =
      Options.ControlFrameSlots[Field - Options.ControlRegisters.size()];
  SymContext &Ctx = State.context();
  return State.load(Ctx.mkAdd(Root, Ctx.mkConst(64, Slot.Offset)), Slot.Bytes);
}

SymRef Specializer::controlPredicate(SymState &State, SymRef Root,
                                     const ControlRelation &Relation) {
  SymContext &Ctx = State.context();
  if (Relation.Fields.empty())
    return Ctx.mkTrue();
  llvm::SmallVector<SymRef, 8> Values;
  for (size_t I = 0; I < Relation.Fields.size(); ++I) {
    const SymRef Value = controlValue(State, Root, Relation.Fields[I]);
    Values.push_back(
        Ctx.mkAnd(Value, Ctx.mkConst(Ctx.width(Value), Relation.Masks[I])));
  }
  llvm::SmallVector<SymRef, 8> Cases;
  for (const auto &Tuple : Relation.Tuples) {
    llvm::SmallVector<SymRef, 8> Equal;
    for (size_t I = 0; I < Values.size(); ++I)
      Equal.push_back(
          Ctx.mkEq(Values[I], Ctx.mkConst(Ctx.width(Values[I]), Tuple[I])));
    Cases.push_back(Ctx.mkAnd(Equal));
  }
  return Ctx.mkOr(Cases);
}

FiniteValues Specializer::enumerate(SymContext &Ctx, SymRef Predicate,
                                    llvm::ArrayRef<SymRef> Values,
                                    uint32_t Limit,
                                    detail::FiniteValueObserver Observe) {
  if (Ctx.numNodes() > Options.MaxSymbolicNodes) {
    fail(SpecializationStatus::BudgetExceeded,
         "specialization symbolic-node budget exhausted");
    return {FiniteValueStatus::Unknown, {}};
  }
  // A fixed tuple has exactly the same feasible domain as the empty
  // projection. Reuse that completed predicate proof across different
  // constants, but never infer reachability from the constants themselves.
  if (!Values.empty()) {
    std::vector<uint64_t> Constants;
    for (const auto Value : Values) {
      if (!Value || Value.index() >= Ctx.numNodes() || !Ctx.width(Value) ||
          Ctx.width(Value) > 64)
        break;
      const auto Number = Ctx.asConst(Value);
      if (!Number)
        break;
      Constants.push_back(Number->getZExtValue());
    }
    if (Constants.size() == Values.size()) {
      // Observers still receive the original tuple, including cache hits.
      // Rejecting its address or extent cannot complete a provisional proof.
      const auto ObserveConstants = [&](llvm::ArrayRef<uint64_t>) {
        return !Observe || Observe(Constants);
      };
      auto Domain = enumerate(Ctx, Predicate, {}, Limit, ObserveConstants);
      if (Domain.Status == FiniteValueStatus::Complete)
        for (auto &Tuple : Domain.Tuples)
          Tuple = Constants;
      return Domain;
    }
  }
  auto Cached = Refinement.Proofs.lookup(Ctx, Predicate, Values, Limit);
  auto Domain =
      Cached ? std::move(*Cached)
      : FiniteEncoding && &FiniteEncoding->context() == &Ctx
          ? detail::enumerateFiniteValues(*FiniteEncoding, Predicate, Values,
                                          Limit, Options.MaxSolverQueries,
                                          Options.MaxSymbolicNodes,
                                          Result.SolverQueries, Observe)
          : detail::enumerateFiniteValues(Ctx, Predicate, Values, Limit,
                                          Options, Result.SolverQueries,
                                          Observe);
  // Cached tuples prove only the numeric domain. Revalidate every observer
  // requirement against the current provider before consuming any evidence.
  if (Cached && Domain.Status == FiniteValueStatus::Complete && Observe)
    for (const auto &Tuple : Domain.Tuples)
      if (!Observe(Tuple))
        return {FiniteValueStatus::Unknown, {}};
  if (Ctx.numNodes() > Options.MaxSymbolicNodes) {
    fail(SpecializationStatus::BudgetExceeded,
         "specialization symbolic-node budget exhausted");
    return {FiniteValueStatus::Unknown, {}};
  }
  if (!Cached)
    Refinement.Proofs.store(Ctx, Predicate, Values, Limit, Domain);
  if (Domain.Status == FiniteValueStatus::Invalid)
    fail(SpecializationStatus::InvalidInput,
         "invalid finite-value proof query");
  else if (Domain.Status == FiniteValueStatus::QueryBudgetExceeded)
    fail(SpecializationStatus::BudgetExceeded,
         "specialization solver-query budget exhausted");
  return Domain;
}

bool Specializer::proveTargetHintCoverage(
    SymContext &Ctx, const SpecializationInstruction &Instruction,
    SymRef Predicate, SymRef TargetValue, uint32_t TargetLimit,
    uint16_t TargetBytes, std::set<uint64_t> *Targets) {
  const auto Hints = Refinement.TargetHints.find(
      {Instruction.Origin.Address, Instruction.Origin.Mode});
  if (Hints == Refinement.TargetHints.end() ||
      Hints->second.size() > TargetLimit || !TargetValue ||
      !Ctx.width(TargetValue) || Ctx.width(TargetValue) > 64)
    return false;
  llvm::SmallVector<SymRef, 16> Cases;
  for (uint64_t Target : Hints->second) {
    if (Ctx.width(TargetValue) < 64 && Target >> Ctx.width(TargetValue))
      continue;
    auto Canonical = canonicalizeLowControlTarget(
        Target, Instruction.Origin.Mode, Instruction.Origin.TargetMode,
        TargetBytes);
    if (!Canonical) {
      llvm::consumeError(Canonical.takeError());
      return false;
    }
    if (Result.EvaluatedOperations >= Options.MaxOperations) {
      fail(SpecializationStatus::BudgetExceeded,
           "indirect target hint work budget exhausted");
      return false;
    }
    ++Result.EvaluatedOperations;
    Cases.push_back(
        Ctx.mkEq(TargetValue, Ctx.mkConst(Ctx.width(TargetValue), Target)));
  }
  if (Cases.empty())
    return false;
  const auto Outside = Ctx.mkAnd(Predicate, Ctx.mkNot(Ctx.mkOr(Cases)));
  const auto Coverage = enumerate(Ctx, Outside, {}, 1);
  if (Coverage.Status != FiniteValueStatus::Complete ||
      !Coverage.Tuples.empty())
    return false;
  if (Targets)
    for (uint64_t Target : Hints->second)
      if (Ctx.width(TargetValue) == 64 || !(Target >> Ctx.width(TargetValue)))
        Targets->insert(Target);
  return true;
}

bool Specializer::projectRange(SymContext &Ctx, SymRef Predicate, SymRef Value,
                               SymRef Root, uint32_t Field, uint64_t Mask,
                               Projection &Out, bool &Reachable) {
  std::optional<std::pair<uint64_t, uint64_t>> Bounds;
  if (!projectUnsignedBounds(Ctx, Predicate, Value, Root, Bounds, Reachable))
    return false;
  if (Bounds)
    Out.Ranges.push_back({Field, Mask, Bounds->first, Bounds->second});
  return true;
}

bool Specializer::projectUnsignedBounds(
    SymContext &Ctx, SymRef Predicate, SymRef Value, SymRef Root,
    std::optional<std::pair<uint64_t, uint64_t>> &Bounds, bool &Reachable) {
  const unsigned Width = Ctx.width(Value);
  const uint64_t Full = llvm::APInt::getLowBitsSet(64, Width).getZExtValue();
  if (Root) {
    // Absolute ranges of frame-derived addresses compete with the relative
    // frame proofs that actually resolve their loads and stores. Omit this
    // optional projection unless the demanded bits are independent of Root.
    const auto Dependence = detail::gatherVariableBitDemand(
        Ctx, Value, Root,
        std::min<uint64_t>(Options.MaxSymbolicNodes,
                           Options.MaxOperations - Result.EvaluatedOperations));
    Result.EvaluatedOperations += Dependence.Visited;
    if (!Dependence.Bits || *Dependence.Bits)
      return true;
  }
  // Completely independent wide inputs do not need optional numeric bounds.
  // This omission is a precision choice, never a range assertion.
  if (detail::hasUnconstrainedProjectionInput(Ctx, Predicate, Value,
                                              static_cast<uint32_t>(Full),
                                              Options.MaxSymbolicNodes))
    return true;
  const auto Domain = enumerate(Ctx, Predicate, {}, 1);
  if (Failed)
    return false;
  if (Domain.Status != FiniteValueStatus::Complete)
    return true;
  if (Domain.Tuples.empty()) {
    Reachable = false;
    return true;
  }
  uint64_t Minimum = 0, Maximum = Full;
  unsigned Work = static_cast<unsigned>(
      std::min<uint64_t>(SymKnownBits::MaxQueryWork,
                         Options.MaxOperations - Result.EvaluatedOperations));
  const auto Available = Work;
  SymKnownBits Known(Ctx);
  if (const auto Bits = Known.query(Value, Work)) {
    Minimum = Bits->getMinValue().getZExtValue();
    Maximum = Bits->getMaxValue().getZExtValue();
  }
  Result.EvaluatedOperations += Available - Work;
  for (bool FindMaximum : {false, true}) {
    uint64_t Low = Minimum, High = Maximum;
    while (Low < High) {
      if (Result.EvaluatedOperations >= Options.MaxOperations)
        return fail(SpecializationStatus::BudgetExceeded,
                    "control range projection budget exhausted");
      ++Result.EvaluatedOperations;
      const uint64_t Middle = Low + (High - Low) / 2;
      const auto Bound = Ctx.mkUle(Value, Ctx.mkConst(Width, Middle));
      const auto Proof = enumerate(Ctx, Predicate, {Bound}, 1);
      if (Failed)
        return false;
      if (Proof.Status == FiniteValueStatus::Complete &&
          Proof.Tuples == std::vector<std::vector<uint64_t>>{{0}}) {
        Minimum = std::max(Minimum, Middle + 1);
        Low = Middle + 1;
      } else if (Proof.Status == FiniteValueStatus::Complete &&
                 Proof.Tuples == std::vector<std::vector<uint64_t>>{{1}}) {
        Maximum = std::min(Maximum, Middle);
        High = Middle;
      } else if (Proof.Status == FiniteValueStatus::TooManyValues) {
        // Both Boolean values have witnesses. Only the search bracket moves;
        // no universal bound is learned from either individual witness.
        if (FindMaximum)
          Low = Middle + 1;
        else
          High = Middle;
      } else {
        // An incomplete optional query retains only already proved bounds.
        break;
      }
    }
  }
  if (Minimum || Maximum != Full)
    Bounds = std::make_pair(Minimum, Maximum);
  return true;
}

bool Specializer::projectEdge(SymState &State, SymRef Root,
                              llvm::ArrayRef<SymRef> ObjectRoots,
                              const FrameOrigins &Origins,
                              const FrameFacts &Frame, SymRef Predicate,
                              SpecializationCursor Successor,
                              const Projection &Incoming, Projection &Out,
                              bool &Reachable) {
  SymContext &Ctx = State.context();
  if (ReplayingDemands) {
    // Reuse the scalar evaluator to transfer exact bit dependencies, without
    // importing any value, feasibility, or correlation into the failed graph.
    // Only a subsequent fresh fixed point can prove those facts.
    for (uint32_t Field = 0; Field < Options.ControlRegisters.size() +
                                         Options.ControlFrameSlots.size();
         ++Field) {
      const auto Views = producerViews(Successor, Field);
      if (Views.empty())
        continue;
      const SymRef Value = controlValue(State, Root, Field);
      for (const auto &View : Views)
        discover(State, Ctx.mkExtract(Value, View.Low, View.Bits), Root,
                 ControlDemand::Closure);
      if (Refinement.BudgetExceeded)
        return fail(SpecializationStatus::BudgetExceeded,
                    "control-state dependency closure budget exhausted");
    }
    return true;
  }
  if (Origins.RegistersDefaultUnsafe &&
      !chargeCallWork(Origins.SafeRegisters.size()))
    return false;
  Out = project(State, Root, AffineCandidates, Origins, Frame);
  if (!LiveNativeCallReturnCells.empty()) {
    const auto &StackRegister = *Options.FrameBaseRegister;
    const auto Stack = State.read(SymSpace::Register, StackRegister.Offset,
                                  StackRegister.Bytes);
    for (const auto &Cell : LiveNativeCallReturnCells) {
      if (Result.EvaluatedOperations >= Options.MaxOperations)
        return fail(SpecializationStatus::BudgetExceeded,
                    "native call-return projection budget exhausted");
      ++Result.EvaluatedOperations;
      if (const auto Offset =
              nativeStackRelativeOffset(Ctx, Cell.Address, Stack))
        Out.NativeCallReturnCells.emplace_back(*Offset, Cell.Target);
    }
    std::sort(Out.NativeCallReturnCells.begin(),
              Out.NativeCallReturnCells.end());
    Out.NativeCallReturnCells.erase(
        std::unique(Out.NativeCallReturnCells.begin(),
                    Out.NativeCallReturnCells.end()),
        Out.NativeCallReturnCells.end());
  }
  if (!projectObjects(State, ObjectRoots, Out))
    return false;
  Out.FrameResidue = FrameResidue;
  Reachable = !Ctx.isConstZero(Predicate);
  if (!Reachable)
    return true;
  if (!projectObjectRegisterRanges(State, ObjectRoots, Frame, Predicate,
                                   Incoming, Out))
    return false;
  if (Root) {
    // Discover exact inverse expressions without querying every register
    // pair. On later edges, only previously retained pairs need a solver
    // proof; an incomplete proof discards the relation.
    if (!Out.AffineRegisters.empty()) {
      std::map<SymRef, std::vector<uint64_t>> RegistersByValue;
      for (uint64_t Register : AffineCandidates) {
        if (Result.EvaluatedOperations >= Options.MaxOperations)
          return fail(SpecializationStatus::BudgetExceeded,
                      "inverse register projection budget exhausted");
        ++Result.EvaluatedOperations;
        const SymRef Value = State.read(SymSpace::Register, Register, 8);
        if (!Ctx.isConst(Value))
          RegistersByValue[Value].push_back(Register);
      }
      for (const auto &[Register, Pointer] : Out.AffineRegisters) {
        if (!Pointer.isFrame())
          continue;
        if (Result.EvaluatedOperations >= Options.MaxOperations)
          return fail(SpecializationStatus::BudgetExceeded,
                      "inverse register projection budget exhausted");
        ++Result.EvaluatedOperations;
        const SymRef Value = State.read(SymSpace::Register, Register, 8);
        const auto Other = RegistersByValue.find(Ctx.mkNeg(Value));
        if (Ctx.numNodes() > Options.MaxSymbolicNodes)
          return fail(SpecializationStatus::BudgetExceeded,
                      "inverse register projection node budget exhausted");
        if (Other == RegistersByValue.end())
          continue;
        for (uint64_t Right : Other->second)
          if (Register != Right)
            Out.InverseRegisterPairs.insert(std::minmax(Register, Right));
      }
    }
    for (const auto &[Left, Right] : Incoming.InverseRegisterPairs) {
      if (Out.InverseRegisterPairs.count({Left, Right}))
        continue;
      if (Result.EvaluatedOperations >= Options.MaxOperations)
        return fail(SpecializationStatus::BudgetExceeded,
                    "inverse register proof budget exhausted");
      ++Result.EvaluatedOperations;
      const auto Relation =
          Ctx.mkEq(Ctx.mkAdd(State.read(SymSpace::Register, Left, 8),
                             State.read(SymSpace::Register, Right, 8)),
                   Ctx.mkConst(64, 0));
      if (Ctx.numNodes() > Options.MaxSymbolicNodes)
        return fail(SpecializationStatus::BudgetExceeded,
                    "inverse register proof node budget exhausted");
      const auto Proof = enumerate(Ctx, Predicate, {Relation}, 1);
      if (Failed)
        return false;
      if (Proof.Status == FiniteValueStatus::Complete &&
          Proof.Tuples == std::vector<std::vector<uint64_t>>{{1}})
        Out.InverseRegisterPairs.insert({Left, Right});
    }
  }
  if (Root) {
    // A live physical return word is a bounded candidate, not an asserted
    // target. Prove its full current domain before carrying it to a successor.
    // After a write that may alias it without a separation proof, its memory
    // mixes the call's return address with stored bytes: that domain names no
    // return target, and the refinement the write requested must prove the
    // separation first, so no domain is proved for it, whether carried in,
    // new or hinted.
    const auto MixedReturnWord = [&](uint64_t Slot) {
      return SawUnprovedNativeReturnStoreInNode &&
             Frame.NativeReturnSlots.count(Slot);
    };
    std::set<uint64_t> Slots;
    for (const auto &Domain : Incoming.FrameValueDomains)
      if (!MixedReturnWord(Domain.first))
        Slots.insert(Domain.first);
    if (!SawUnprovedNativeReturnStoreInNode)
      Slots.insert(Frame.NativeReturnSlots.begin(),
                   Frame.NativeReturnSlots.end());
    const auto Hints =
        Refinement.FrameWordHints.find({Successor.Address, Successor.Mode});
    if (Hints != Refinement.FrameWordHints.end())
      for (uint64_t Slot : Hints->second)
        if (!MixedReturnWord(Slot))
          Slots.insert(Slot);
    for (uint64_t Slot : Slots) {
      bool CompleteWord = false;
      if (State.hasMaterializedRegionRange(Root, Slot, 8)) {
        if (Result.EvaluatedOperations >= Options.MaxOperations)
          return fail(SpecializationStatus::BudgetExceeded,
                      "frame word projection budget exhausted");
        ++Result.EvaluatedOperations;
        const auto Value =
            State.load(Ctx.mkAdd(Root, Ctx.mkConst(64, Slot)), 8);
        const uint32_t Limit = Frame.NativeReturnSlots.count(Slot)
                                   ? Options.nativeReturnWordLimit()
                                   : Options.MaxControlTuples;
        const auto Domain = enumerate(Ctx, Predicate, {Value}, Limit);
        if (Failed)
          return false;
        CompleteWord = Domain.Status == FiniteValueStatus::Complete &&
                       !Domain.Tuples.empty();
        if (CompleteWord) {
          if (Domain.Tuples.size() >
              Options.MaxOperations - Result.EvaluatedOperations)
            return fail(SpecializationStatus::BudgetExceeded,
                        "frame word projection budget exhausted");
          Result.EvaluatedOperations += Domain.Tuples.size();
          std::vector<uint64_t> Values;
          Values.reserve(Domain.Tuples.size());
          for (const auto &Tuple : Domain.Tuples)
            Values.push_back(Tuple.front());
          llvm::sort(Values);
          Values.erase(std::unique(Values.begin(), Values.end()), Values.end());
          for (uint64_t I = 0; I < 8; ++I) {
            const unsigned Shift =
                8 * (Options.ByteOrder == llvm::endianness::little ? I : 7 - I);
            const uint8_t Byte = Values.front() >> Shift;
            if (std::all_of(
                    Values.begin(), Values.end(), [&](uint64_t Candidate) {
                      return static_cast<uint8_t>(Candidate >> Shift) == Byte;
                    }))
              Out.FrameBytes[Slot + I] = Byte;
          }
          Out.FrameValueDomains.emplace(Slot, std::move(Values));
        }
      }
      if (CompleteWord)
        continue;
      // A variable byte can make the complete word exceed the tuple limit.
      // Keep only byte values independently proved on this physical edge.
      for (uint64_t I = 0; I < 8; ++I) {
        const uint64_t Offset = Slot + I;
        if (Out.FrameBytes.count(Offset) ||
            !State.hasMaterializedRegionRange(Root, Offset, 1))
          continue;
        if (Result.EvaluatedOperations >= Options.MaxOperations)
          return fail(SpecializationStatus::BudgetExceeded,
                      "frame byte projection budget exhausted");
        ++Result.EvaluatedOperations;
        const auto Byte =
            State.loadMaterialized(Ctx.mkAdd(Root, Ctx.mkConst(64, Offset)), 1);
        if (!Byte)
          continue;
        if (const auto Constant = Ctx.asConst(Byte)) {
          Out.FrameBytes[Offset] = Constant->getZExtValue();
          continue;
        }
        const auto Domain = enumerate(Ctx, Predicate, {Byte}, 1);
        if (Failed)
          return false;
        if (Domain.Status == FiniteValueStatus::Complete &&
            Domain.Tuples.size() == 1 && Domain.Tuples.front().size() == 1)
          Out.FrameBytes[Offset] = Domain.Tuples.front().front();
      }
    }
    const auto Partition =
        Refinement.FramePartitions.find({Successor.Address, Successor.Mode});
    if (Partition != Refinement.FramePartitions.end()) {
      const uint64_t Offset = static_cast<uint64_t>(Partition->second);
      if (!Out.FrameBytes.count(Offset) &&
          State.hasMaterializedRegionRange(Root, Offset, 1)) {
        if (Result.EvaluatedOperations >= Options.MaxOperations)
          return fail(SpecializationStatus::BudgetExceeded,
                      "frame partition byte projection budget exhausted");
        ++Result.EvaluatedOperations;
        const SymRef Byte =
            State.loadMaterialized(Ctx.mkAdd(Root, Ctx.mkConst(64, Offset)), 1);
        if (Byte) {
          if (const auto Constant = Ctx.asConst(Byte)) {
            Out.FrameBytes[Offset] = Constant->getZExtValue();
          } else {
            const auto Domain = enumerate(Ctx, Predicate, {Byte}, 1);
            if (Failed)
              return false;
            if (Domain.Status == FiniteValueStatus::Complete &&
                Domain.Tuples.size() == 1 && Domain.Tuples.front().size() == 1)
              Out.FrameBytes[Offset] = Domain.Tuples.front().front();
          }
        }
      }
    }
  }
  // An edge guard may establish an offset that was not unique in its source
  // block. Keep the fact in this projection only: mutating State would leak
  // the guard into sibling edges evaluated from the same source state.
  std::set<uint64_t> DemandedAffineRegisters;
  for (uint32_t Field = 0; Field < Options.ControlRegisters.size(); ++Field)
    if (Options.ControlRegisters[Field].Bytes == 8 &&
        !producerViews(Successor, Field).empty())
      DemandedAffineRegisters.insert(Options.ControlRegisters[Field].Offset);
  if (Root)
    for (uint64_t Register : AffineCandidates) {
      bool RootDependent = false;
      if (!Out.AffineRegisters.count(Register))
        if (const auto Offset =
                frameOffset(Ctx, Predicate,
                            State.read(SymSpace::Register, Register, 8), Root,
                            DemandedAffineRegisters.count(Register)
                                ? FrameOffsetProof::Demanded
                                : FrameOffsetProof::Optional,
                            &RootDependent))
          Out.AffineRegisters.emplace(Register, EntryPointer{0, *Offset});
      if (Failed)
        return false;
      // Store proofs need the pointer's displacement, not its unbounded
      // absolute address. Retain a finite domain only after exhaustive proof;
      // unrelated wide values never nominate these optional queries.
      if (!Options.ProveStoreReturnSlotSeparation &&
          !Options.ProveStoreFrameSeparation)
        continue;
      if (Result.EvaluatedOperations >= Options.MaxOperations)
        return fail(SpecializationStatus::BudgetExceeded,
                    "frame offset projection budget exhausted");
      ++Result.EvaluatedOperations;
      const auto Exact = Out.AffineRegisters.find(Register);
      if (Exact != Out.AffineRegisters.end()) {
        if (Exact->second.isFrame()) {
          Out.FrameRegisterOffsets.emplace(
              Register, std::vector<uint64_t>{Exact->second.Offset});
          Out.FrameRegisterRanges.emplace(
              Register,
              FrameRegisterRange{Exact->second.Offset, Exact->second.Offset});
        }
        continue;
      }
      if (FrameRangeSeeds) {
        const auto Range = Incoming.FrameRegisterRanges.find(Register);
        const auto Seed = FrameRangeSeeds->find(Register);
        if (Range != Incoming.FrameRegisterRanges.end() &&
            Seed != FrameRangeSeeds->end())
          if (const auto Delta = constantDifference(
                  Ctx, State.read(SymSpace::Register, Register, 8),
                  Seed->second)) {
            const uint64_t Minimum = Range->second.Minimum + *Delta;
            const uint64_t Maximum = Range->second.Maximum + *Delta;
            if (Minimum <= Maximum && (Minimum || Maximum != UINT64_MAX))
              Out.FrameRegisterRanges.emplace(
                  Register, FrameRegisterRange{Minimum, Maximum});
          }
      }
      if (!RootDependent)
        continue;
      const auto Offset =
          Ctx.mkSub(State.read(SymSpace::Register, Register, 8), Root);
      if (detail::hasUnconstrainedProjectionInput(Ctx, Predicate, Offset,
                                                  Options.MaxControlTuples,
                                                  Options.MaxSymbolicNodes))
        continue;
      const auto Domain =
          enumerate(Ctx, Predicate, {Offset}, Options.MaxControlTuples);
      if (Failed)
        return false;
      if (Domain.Status != FiniteValueStatus::Complete) {
        // A demanded address can have too many frame-relative offsets for a
        // finite set while still occupying a bounded interval. Project only
        // the modular displacement; an absolute pointer range would depend
        // on the unconstrained entry-frame base.
        if (RootDependent && DemandedAffineRegisters.count(Register) &&
            !Out.FrameRegisterRanges.count(Register)) {
          std::optional<std::pair<uint64_t, uint64_t>> Bounds;
          if (!projectUnsignedBounds(Ctx, Predicate, Offset, {}, Bounds,
                                     Reachable))
            return false;
          if (!Reachable)
            return true;
          if (Bounds)
            Out.FrameRegisterRanges.emplace(
                Register, FrameRegisterRange{Bounds->first, Bounds->second});
        }
        continue;
      }
      if (Domain.Tuples.empty())
        continue;
      std::vector<uint64_t> Offsets;
      Offsets.reserve(Domain.Tuples.size());
      for (const auto &Tuple : Domain.Tuples)
        Offsets.push_back(Tuple.front());
      const auto [Minimum, Maximum] =
          std::minmax_element(Offsets.begin(), Offsets.end());
      if (*Minimum || *Maximum != UINT64_MAX)
        Out.FrameRegisterRanges[Register] = {*Minimum, *Maximum};
      Out.FrameRegisterOffsets.emplace(Register, std::move(Offsets));
    }

  const auto RecordConstant = [&](uint32_t Field, uint64_t Value,
                                  uint64_t VaryingBits = 0) {
    const bool Register = Field < Options.ControlRegisters.size();
    const uint64_t Offset =
        Register ? Options.ControlRegisters[Field].Offset
                 : static_cast<uint64_t>(
                       Options
                           .ControlFrameSlots[Field -
                                              Options.ControlRegisters.size()]
                           .Offset);
    const uint16_t Bytes =
        Register
            ? Options.ControlRegisters[Field].Bytes
            : Options.ControlFrameSlots[Field - Options.ControlRegisters.size()]
                  .Bytes;
    for (uint16_t I = 0; I < Bytes; ++I) {
      const unsigned Shift =
          8 *
          (Options.ByteOrder == llvm::endianness::little ? I : Bytes - I - 1);
      if (((VaryingBits >> Shift) & 0xff) != 0)
        continue;
      if (Register)
        Out.Scalars[{SymSpace::Register, Offset + I}] = Value >> Shift;
      else
        Out.FrameBytes[Offset + I] = Value >> Shift;
    }
    // Conditional numeric facts do not erase frame provenance. In particular
    // an affine entry-root register is restored as that root at the next node,
    // even when this edge also proves its numeric value.
  };

  std::vector<uint32_t> Fields;
  std::vector<uint64_t> Masks;
  llvm::SmallVector<SymRef, 8> Values;
  std::vector<std::vector<uint64_t>> ColumnDomains;
  std::vector<uint64_t> FirstTuple;
  std::vector<uint64_t> VaryingValues;
  size_t VaryingColumn = 0;
  bool MultipleVarying = false;
  bool ProvedReachable = Ctx.isConstOnes(Predicate);
  std::optional<bool> WideFrameRootDomain;
  const size_t FieldCount =
      Options.ControlRegisters.size() + Options.ControlFrameSlots.size();
  for (uint32_t Field = 0; Field < FieldCount; ++Field) {
    SymRef Value = controlValue(State, Root, Field);
    uint64_t FirstValue = 0;
    std::vector<uint64_t> ColumnDomain;
    uint64_t Mask =
        llvm::APInt::getLowBitsSet(64, Ctx.width(Value)).getZExtValue();
    if (const auto Constant = Ctx.asConst(Value)) {
      FirstValue = Constant->getZExtValue();
      ColumnDomain.push_back(FirstValue);
      RecordConstant(Field, FirstValue);
    } else {
      const auto Views = producerViews(Successor, Field);
      const bool Producer = !Views.empty();
      const bool Register = Field < Options.ControlRegisters.size();
      const bool Manual =
          Register ? Field < ManualRegisters
                   : Field - Options.ControlRegisters.size() < ManualSlots;
      const auto IsContext = [&](const auto &Fields, const auto &Location) {
        return std::any_of(Fields.begin(), Fields.end(),
                           [&](const auto &Other) {
                             return Location.Offset == Other.Offset &&
                                    Location.Bytes == Other.Bytes;
                           });
      };
      const bool Context =
          Register
              ? IsContext(Refinement.ContextRegisters,
                          Options.ControlRegisters[Field])
              : IsContext(
                    Refinement.ContextSlots,
                    Options.ControlFrameSlots[Field -
                                              Options.ControlRegisters.size()]);
      const auto DiscoverProducer = [&](ControlDemand Demand) {
        for (const auto &View : Views) {
          discover(State, Ctx.mkExtract(Value, View.Low, View.Bits), Root,
                   Demand);
        }
      };
      // Automatically discovered locations can carry unrelated data in other
      // handlers. Preserve their finite relations only at demanded entries;
      // otherwise an irrelevant cross product can widen the useful relation.
      // Promoted fields still participate wherever they key a context. The
      // structural constants and affine facts above have an independent proof
      // and remain available regardless of demand.
      if (!Manual && !Producer && !Context)
        continue;
      // A control bit may share storage with unbounded runtime data. Prove
      // only the demanded bits for ordinary automatic fields; retaining a
      // masked tuple never assigns a value to the remaining bits.
      uint64_t ProducerMask = 0;
      for (const auto &View : Views)
        ProducerMask |=
            llvm::APInt::getBitsSet(64, View.Low, View.Low + View.Bits)
                .getZExtValue();
      if (!Manual && !Context)
        Mask = ProducerMask;
      SymRef ProjectedValue;
      const auto Prove = [&]() -> FiniteValues {
        ProjectedValue = Ctx.mkAnd(Value, Ctx.mkConst(Ctx.width(Value), Mask));
        if (detail::hasUnconstrainedProjectionInput(
                Ctx, Predicate, ProjectedValue, Options.MaxControlTuples,
                Options.MaxSymbolicNodes))
          return {FiniteValueStatus::Unknown, {}};
        if (Ctx.width(Value) == 64 && Mask == UINT64_MAX &&
            affineDisplacement(Ctx, Value, Root)) {
          if (!WideFrameRootDomain)
            WideFrameRootDomain = detail::frameRootDomainExceedsLimit(
                State, Predicate, Root, Options.EntryFrameBounds,
                Options.MaxControlTuples, Options.MaxSymbolicNodes);
          // On a reachable path, the declared interval still gives this
          // bijective translation more values than the actual tuple limit.
          // This refusal proves neither feasibility nor a finite relation;
          // narrow producer demands and the final reachability check remain.
          if (*WideFrameRootDomain)
            return {FiniteValueStatus::TooManyValues, {}};
        }
        return enumerate(Ctx, Predicate, {ProjectedValue},
                         Options.MaxControlTuples);
      };
      auto Single = Prove();
      bool PartialProof = false;
      if (Failed)
        return false;
      // An address carrier can carry proved numeric bounds even when its
      // complete value set is too large for finite control tuples. With
      // discovery enabled, query only fields nominated by a memory address.
      // This includes context fields: a join can otherwise discard the range
      // before a later producer consumes the same pointer.
      bool AddressSelected = Manual && !Options.DiscoverControlState;
      if ((Manual || Context) && Options.DiscoverControlState) {
        if (Register) {
          const auto &Range = Options.ControlRegisters[Field];
          AddressSelected =
              llvm::any_of(Refinement.AddressRegisters, [&](const auto &Other) {
                return Other.Offset == Range.Offset &&
                       Other.Bytes == Range.Bytes;
              });
        } else {
          const auto &Slot =
              Options
                  .ControlFrameSlots[Field - Options.ControlRegisters.size()];
          AddressSelected =
              llvm::any_of(Refinement.AddressSlots, [&](const auto &Other) {
                return Other.Offset == Slot.Offset && Other.Bytes == Slot.Bytes;
              });
        }
      }
      if ((Producer || AddressSelected) &&
          !affineDisplacement(Ctx, Value, Root) &&
          (Single.Status == FiniteValueStatus::Unknown ||
           Single.Status == FiniteValueStatus::TooManyValues)) {
        if (!projectRange(Ctx, Predicate, ProjectedValue, Root, Field, Mask,
                          Out, Reachable))
          return false;
        if (!Reachable)
          return true;
      }
      // Manual and context fields still try their full relation globally.
      // If that proof is inconclusive, a narrower demand can retain useful
      // finite bits without supplying an unproved context-key byte. Solver
      // failures and exhausted global budgets never enter this fallback.
      if ((Single.Status == FiniteValueStatus::Unknown ||
           Single.Status == FiniteValueStatus::TooManyValues) &&
          ProducerMask && ProducerMask != Mask) {
        Mask = ProducerMask;
        Single = Prove();
        if (Failed)
          return false;
      }
      // A selected word can mix a finite selector with unbounded payload or
      // address bits. Its complete domain may be too large even though a
      // subword still carries useful control information. Keep only an
      // exhaustive proof in the original bit positions, never a sampled
      // subset or a value for the rest of the word. This bounded search does
      // not change producer demands: unproved bits still need refinement.
      // With discovery enabled, wait for a consumer instead of searching
      // every manual/context field globally. A retained affine pointer
      // already has a stronger root-relative fact than numeric low bits.
      if ((Producer || (!Options.DiscoverControlState && Manual)) &&
          !affineDisplacement(Ctx, Value, Root) &&
          (Single.Status == FiniteValueStatus::Unknown ||
           Single.Status == FiniteValueStatus::TooManyValues)) {
        const uint64_t RequestedMask = Mask;
        const auto Offset =
            Register
                ? Options.ControlRegisters[Field].Offset
                : static_cast<uint64_t>(
                      Options
                          .ControlFrameSlots[Field -
                                             Options.ControlRegisters.size()]
                          .Offset);
        const auto AlreadyProjected = [&](uint64_t Part) {
          for (unsigned Byte = 0; Byte < Ctx.width(Value) / 8; ++Byte) {
            const unsigned Shift = Options.ByteOrder == llvm::endianness::little
                                       ? 8 * Byte
                                       : Ctx.width(Value) - 8 * (Byte + 1);
            if (((Part >> Shift) & 0xff) &&
                !(Register
                      ? Out.Scalars.count({SymSpace::Register, Offset + Byte})
                      : Out.FrameBytes.count(Offset + Byte)))
              return false;
          }
          return true;
        };
        // A full-address demand may overlap an earlier narrow producer
        // demand. Keep the exact requested masks as proof candidates before
        // trying generic subwords; their union remains the discovery demand.
        auto DemandedMasks = producerMasks(Successor, Field);
        std::sort(DemandedMasks.begin(), DemandedMasks.end(),
                  [](uint64_t Left, uint64_t Right) {
                    return std::make_pair(std::popcount(Left), Left) <
                           std::make_pair(std::popcount(Right), Right);
                  });
        llvm::SmallVector<uint64_t, 16> Candidates;
        Candidates.append(DemandedMasks.begin(), DemandedMasks.end());
        for (unsigned Bits : {32U, 16U, 8U}) {
          if (Bits >= Ctx.width(Value))
            continue;
          for (unsigned End = Ctx.width(Value); End >= Bits; End -= Bits) {
            Candidates.push_back(
                llvm::APInt::getBitsSet(64, End - Bits, End).getZExtValue());
          }
        }
        std::set<uint64_t> Tried;
        bool Found = false;
        for (uint64_t Candidate : Candidates) {
          const uint64_t Part = RequestedMask & Candidate;
          if (!Part || Part == RequestedMask || !Tried.insert(Part).second)
            continue;
          // Structurally constant whole bytes are already projected by
          // project(). Do not let them hide a useful varying subword or
          // spuriously classify a producer as newly finite.
          if (AlreadyProjected(Part))
            continue;
          // Numeric fragments of a frame address add redundant absolute
          // domains and can obscure the stronger root-relative refinement.
          // Omit this optional candidate when it may depend on the root;
          // independent selector bits in the same word remain eligible.
          if (Root) {
            const auto Dependencies = detail::gatherControlDependencies(
                State, Ctx.mkAnd(Value, Ctx.mkConst(Ctx.width(Value), Part)),
                Root, Options.MaxSymbolicNodes);
            if (!Dependencies.FrameRootBits || *Dependencies.FrameRootBits)
              continue;
          }
          Mask = Part;
          Single = Prove();
          if (Failed)
            return false;
          if (Single.Status == FiniteValueStatus::Complete) {
            if (Single.Tuples.size() == 1) {
              // A solver-proved constant window may not have folded into
              // structural byte facts. Retain those bytes, then keep looking
              // for a varying selector elsewhere in the mixed carrier.
              RecordConstant(Field, Single.Tuples.front().front(), ~Mask);
              ProvedReachable = true;
              if (AlreadyProjected(Mask)) {
                Single = {FiniteValueStatus::Unknown, {}};
                continue;
              }
            }
            PartialProof = true;
            Found = true;
            break;
          }
        }
        if (!Found)
          Mask = RequestedMask;
      }
      if (Single.Status != FiniteValueStatus::Complete) {
        if (Producer)
          DiscoverProducer(ControlDemand::Producer);
        continue;
      }
      if (Single.Tuples.empty()) {
        Reachable = false;
        return true;
      }
      ProvedReachable = true;
      FirstValue = Single.Tuples.front().front();
      for (const auto &Tuple : Single.Tuples)
        ColumnDomain.push_back(Tuple.front());
      if (Producer)
        // A finite subword does not finish the original producer demand.
        // Keep its dependency refinement active for the unproved bits.
        DiscoverProducer(Context || PartialProof
                             ? ControlDemand::Producer
                             : ControlDemand::DeferredProducer);
      // A complete word domain can prove individual constant byte lanes even
      // when the whole word varies. Preserve those lanes for exact address
      // arithmetic without registering redundant narrow control fields.
      const uint64_t First = Single.Tuples.front().front();
      uint64_t VaryingBits = 0;
      for (const auto &Tuple : Single.Tuples)
        VaryingBits |= First ^ Tuple.front();
      RecordConstant(Field, First, VaryingBits | ~Mask);
      Value = ProjectedValue;
    }
    Fields.push_back(Field);
    Masks.push_back(Mask);
    Values.push_back(Value);
    ColumnDomains.push_back(std::move(ColumnDomain));
  }
  // Preserve every proved marginal even when its independent varying bits
  // can be factored out of the joint relation below. A wide carrier can have
  // constant high bits that are not whole-byte scalar facts.
  for (size_t I = 0; I < ColumnDomains.size(); ++I)
    Out.Marginals.push_back({Fields[I], Masks[I], ColumnDomains[I]});
  // N independent source bits and an exhaustive domain of exactly 2^N
  // values prove this column contributes its complete marginal on every
  // reachable combination of the other columns. The carrier's mask need
  // not have N bits: extensions and constant lanes do not add choices.
  // Prove independence against the original full set before removing any
  // column; cardinality alone does not establish a Cartesian factor.
  std::vector<bool> FreeFactors(Fields.size(), false);
  for (size_t I = 0; I < Fields.size(); ++I) {
    const auto Cardinality = ColumnDomains[I].size();
    if (Cardinality <= 1 || !llvm::isPowerOf2_64(Cardinality))
      continue;
    llvm::SmallVector<SymRef, 8> Related;
    for (size_t J = 0; J < Values.size(); ++J)
      if (J != I)
        Related.push_back(Values[J]);
    FreeFactors[I] = detail::hasUnconstrainedProjectionInput(
        Ctx, Predicate, Values[I], Cardinality - 1, Options.MaxSymbolicNodes,
        Related);
  }
  for (size_t I = Fields.size(); I > 0; --I)
    if (FreeFactors[I - 1]) {
      Fields.erase(Fields.begin() + I - 1);
      Masks.erase(Masks.begin() + I - 1);
      Values.erase(Values.begin() + I - 1);
      ColumnDomains.erase(ColumnDomains.begin() + I - 1);
    }
  for (size_t I = 0; I < ColumnDomains.size(); ++I) {
    FirstTuple.push_back(ColumnDomains[I].front());
    if (ColumnDomains[I].size() > 1) {
      if (!VaryingValues.empty())
        MultipleVarying = true;
      else {
        VaryingColumn = I;
        VaryingValues = std::move(ColumnDomains[I]);
      }
    }
  }
  // Enumerating the complete tuple, rather than multiplying the separately
  // proved field ranges, preserves correlations in dispatch decoding. An
  // unknown field is omitted, never concretized from a model witness.
  FiniteValues Joint;
  if (ProvedReachable && !MultipleVarying) {
    // Under this exact predicate every other column has one proved value.
    // Each witness of the sole varying column therefore extends to exactly
    // one joint tuple. No Cartesian product or sampled correlation is used.
    Joint.Status = FiniteValueStatus::Complete;
    if (VaryingValues.empty())
      Joint.Tuples.push_back(std::move(FirstTuple));
    else
      for (uint64_t Value : VaryingValues) {
        auto Tuple = FirstTuple;
        Tuple[VaryingColumn] = Value;
        Joint.Tuples.push_back(std::move(Tuple));
      }
  } else
    Joint = enumerate(Ctx, Predicate, Values, Options.MaxControlTuples);
  if (Failed)
    return false;
  // A full tuple may exceed its cap because of independent runtime data.
  // Retain complete smaller relations under the same tuple/query/work limits.
  // Project successful joint rows too, so all incoming edges use the same
  // pair domain at a join. Missing or over-budget pairs introduce no fact.
  for (size_t I = 0; I < Fields.size(); ++I)
    for (size_t J = I + 1; J < Fields.size(); ++J) {
      const uint64_t Work = Joint.Status == FiniteValueStatus::Complete
                                ? Joint.Tuples.size() + 1
                                : 1;
      if (Work > Options.MaxOperations - Result.EvaluatedOperations)
        return fail(SpecializationStatus::BudgetExceeded,
                    "control pair projection budget exhausted");
      Result.EvaluatedOperations += Work;
      FiniteValues Pair;
      if (Joint.Status == FiniteValueStatus::Complete) {
        std::set<std::vector<uint64_t>> Rows;
        for (const auto &Row : Joint.Tuples)
          Rows.insert({Row[I], Row[J]});
        Pair = {FiniteValueStatus::Complete, {Rows.begin(), Rows.end()}};
      } else if (Fields.size() > 2) {
        Pair = enumerate(Ctx, Predicate, {Values[I], Values[J]},
                         Options.MaxControlTuples);
        if (Failed)
          return false;
      }
      if (Pair.Status == FiniteValueStatus::Complete) {
        if (Pair.Tuples.empty()) {
          Reachable = false;
          return true;
        }
        Out.ControlPairs.push_back({{Fields[I], Fields[J]},
                                    {Masks[I], Masks[J]},
                                    std::move(Pair.Tuples)});
      }
    }
  if (Joint.Status != FiniteValueStatus::Complete) {
    if (!Fields.empty())
      ++Result.RelationalWidenings;
    return true;
  }
  Reachable = !Joint.Tuples.empty();
  if (Reachable && !Fields.empty())
    Out.Controls = {std::move(Fields), std::move(Masks),
                    std::move(Joint.Tuples)};
  return true;
}

bool Specializer::admitDestination(SpecializationCursor Cursor) {
  if (Cursor.Address == InvalidVA)
    return fail(SpecializationStatus::UnresolvedControl,
                "control destination is the invalid address sentinel");
  return true;
}

std::optional<SpecializationCursor>
Specializer::uniqueSuccessor(const SpecializationInstruction &Instruction,
                             StepResult Flow, SymExec &Exec, SymContext &Ctx) {
  const bool Conditional = Flow == StepResult::CondBranch;
  const auto Value = Conditional ? Exec.branchCondition() : Exec.branchTarget();
  const auto Domain = enumerate(Ctx, Exec.pathPredicate(), {Value}, 1);
  if (Failed || Domain.Status != FiniteValueStatus::Complete ||
      Domain.Tuples.size() != 1)
    return std::nullopt;
  const uint64_t Only = Domain.Tuples.front().front();
  if (Conditional && !Only)
    return Instruction.Fallthrough;
  const auto Target = Conditional
                          ? Ctx.asConst(Exec.branchTarget())
                          : std::optional<llvm::APInt>(llvm::APInt(64, Only));
  if (!Target || Target->getBitWidth() > 64)
    return std::nullopt;
  auto Canonical = canonicalizeLowControlTarget(
      Target->getZExtValue(), Instruction.Origin.Mode,
      Instruction.Origin.TargetMode, Ctx.width(Exec.branchTarget()) / 8);
  if (!Canonical) {
    fail(SpecializationStatus::UnresolvedControl,
         llvm::toString(Canonical.takeError()));
    return std::nullopt;
  }
  return SpecializationCursor{Canonical->Address, Canonical->Mode};
}

int Specializer::enqueue(SpecializationCursor Cursor,
                         const Projection &Incoming) {
  if (!admitDestination(Cursor))
    return -1;
  ContextKey Key{Cursor, {}};
  Key.FrameResidue = Incoming.FrameResidue;
  const auto FrameControl = [](const auto &Values, uint64_t Offset,
                               uint16_t Bytes) -> std::optional<EntryPointer> {
    if (Bytes != 8)
      return std::nullopt;
    const auto At = Values.find(Offset);
    return At == Values.end() ? std::nullopt
                              : std::optional<EntryPointer>(At->second);
  };
  const auto RegisterControl = [&](const SymRegisterRange &Range) {
    Key.Controls.push_back(
        constantWord(Incoming.Scalars, Range, Options.ByteOrder));
    Key.FrameControls.push_back(
        FrameControl(Incoming.AffineRegisters, Range.Offset, Range.Bytes));
  };
  const auto SlotControl = [&](const SpecializationFrameSlot &Slot) {
    Key.Controls.push_back(
        constantFrameWord(Incoming.FrameBytes, Slot, Options.ByteOrder));
    Key.FrameControls.push_back(FrameControl(Incoming.Frame.AffineValues,
                                             static_cast<uint64_t>(Slot.Offset),
                                             Slot.Bytes));
  };
  // Ordinary automatically demanded fields refine joins only. Context
  // separation additionally requires selective memory refinement or the
  // stalled-target fallback; both share cumulative node and per-address bounds.
  for (size_t I = 0; I < ManualRegisters; ++I)
    RegisterControl(Options.ControlRegisters[I]);
  for (size_t I = 0; I < ManualSlots; ++I)
    SlotControl(Options.ControlFrameSlots[I]);
  const auto Omitted =
      Refinement.ContextRegisterOmissions.find({Cursor.Address, Cursor.Mode});
  for (const auto &Range : Refinement.ContextRegisters)
    if (Omitted == Refinement.ContextRegisterOmissions.end() ||
        !Omitted->second.count({Range.Offset, Range.Bytes}))
      RegisterControl(Range);
  for (const auto &Slot : Refinement.ContextSlots)
    SlotControl(Slot);
  if (const auto Partition =
          Refinement.RegisterPartitions.find({Cursor.Address, Cursor.Mode});
      Partition != Refinement.RegisterPartitions.end())
    Key.RegisterPartition =
        constantWord(Incoming.Scalars, Partition->second, Options.ByteOrder);
  if (const auto Partition =
          Refinement.FramePartitions.find({Cursor.Address, Cursor.Mode});
      Partition != Refinement.FramePartitions.end())
    Key.FramePartition = constantFrameWord(
        Incoming.FrameBytes, {Partition->second, 1}, Options.ByteOrder);
  Key.NativeStackActive = Incoming.Frame.NativeStackActive;
  Key.EntryReturnSlotIntact = Incoming.Frame.EntryReturnSlotIntact;
  Key.NativeCallReturnCells = Incoming.NativeCallReturnCells;
  Key.ReturnedObjectSizes.reserve(ReturnedObjects.size());
  Key.ReturnedObjectNonNull.reserve(ReturnedObjects.size());
  for (size_t I = 0; I < ReturnedObjects.size(); ++I) {
    const auto At = Incoming.Frame.ReturnedObjectSizes.find(I);
    Key.ReturnedObjectSizes.push_back(
        At == Incoming.Frame.ReturnedObjectSizes.end()
            ? std::nullopt
            : std::optional<uint64_t>(At->second));
    const auto Nullness = Incoming.Frame.ReturnedObjectNonNull.find(I);
    Key.ReturnedObjectNonNull.push_back(
        Nullness == Incoming.Frame.ReturnedObjectNonNull.end()
            ? std::nullopt
            : std::optional<bool>(Nullness->second));
  }
  if (Key.NativeStackActive) {
    const auto At =
        Incoming.AffineRegisters.find(Options.FrameBaseRegister->Offset);
    if (At != Incoming.AffineRegisters.end() && At->second.isFrame())
      Key.StackDisplacement = At->second.Offset;
    for (uint64_t Offset : Incoming.Frame.NativeReturnSlots)
      Key.ReturnSlots.emplace_back(
          Offset, constantFrameWord(Incoming.FrameBytes,
                                    {static_cast<int64_t>(Offset), 8},
                                    Options.ByteOrder));
  }
  const auto Existing = Indices.find(Key);
  if (Existing != Indices.end()) {
    Node &Old = Nodes[Existing->second];
    if ((Old.Incoming.Origins.RegistersDefaultUnsafe ||
         Incoming.Origins.RegistersDefaultUnsafe) &&
        (!chargeCallWork(Old.Incoming.Origins.SafeRegisters.size()) ||
         !chargeCallWork(Incoming.Origins.SafeRegisters.size()) ||
         !chargeCallWork(Old.Incoming.Origins.SafeRegisters.size()) ||
         !chargeCallWork(Incoming.Origins.SafeRegisters.size())))
      return -1;
    if (intersect(Old.Incoming, Incoming, Options.MaxControlTuples,
                  Options.nativeReturnWordLimit(),
                  Result.RelationalWidenings) &&
        !Old.Pending) {
      Old.Pending = true;
      Pending.push_back(Existing->second);
    }
    return Existing->second;
  }
  auto &Count = ContextCounts[{Cursor.Address, Cursor.Mode}];
  if (Incoming.Origins.RegistersDefaultUnsafe &&
      !chargeCallWork(Incoming.Origins.SafeRegisters.size()))
    return -1;
  if (Refinement.CreatedNodes >= Options.MaxNodes ||
      Count >= Options.MaxContextsPerAddress) {
    fail(SpecializationStatus::BudgetExceeded,
         "specialization context budget exhausted");
    return -1;
  }
  ++Count;
  const int Id = static_cast<int>(Nodes.size());
  Node New;
  New.Key = Key;
  New.Incoming = Incoming;
  New.Pending = true;
  ++Refinement.CreatedNodes;
  Nodes.push_back(std::move(New));
  Indices.emplace(std::move(Key), Id);
  Pending.push_back(Id);
  return Id;
}

bool Specializer::addFrameDispatch(llvm::ArrayRef<int> Entries) {
  // Every residue in the declared entry domain is present. The final arm is
  // a proved complement within that domain. High root bits remain free.
  const uint64_t Stride =
      Options.EntryFrameAlignment ? Options.EntryFrameAlignment->Alignment : 1;
  if (Entries.size() != (uint64_t{Refinement.FrameMask} + 1) / Stride ||
      Entries.empty())
    return fail(SpecializationStatus::InvalidInput,
                "incomplete entry-frame partition");
  EntryNode = Entries.back();
  for (size_t I = Entries.size() - 1; I > 0; --I) {
    if (Refinement.CreatedNodes >= Options.MaxNodes ||
        Result.EvaluatedOperations > Options.MaxOperations ||
        3 > Options.MaxOperations - Result.EvaluatedOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "entry-frame dispatch budget exhausted");
    Node New;
    LowOp Mask;
    Mask.Opcode = NdOp::INT_AND;
    Mask.Output = NdVar::tmp(FrameAddressTemp, 8);
    Mask.addInput(NdVar::reg(Options.FrameBaseRegister->Offset, 8));
    Mask.addInput(NdVar::scalar(Refinement.FrameMask, 8));
    New.Block.Ops.push_back(Mask);
    LowOp Compare;
    Compare.Opcode = NdOp::INT_EQUAL;
    Compare.Output = NdVar::tmp(DispatchTemp, 1);
    Compare.addInput(Mask.Output);
    Compare.addInput(NdVar::scalar(Nodes[Entries[I - 1]].Key.FrameResidue, 8));
    New.Block.Ops.push_back(Compare);
    LowOp Branch;
    Branch.Opcode = NdOp::COND_BR;
    Branch.addInput(NdVar::cst(static_cast<uint64_t>(Entries[I - 1]), 8));
    Branch.addInput(Compare.Output);
    New.Block.Ops.push_back(Branch);
    New.Block.Succs = {Entries[I - 1], EntryNode};
    New.Slices.push_back({{}, 0, 3, true});
    EntryNode = static_cast<int>(Nodes.size());
    Nodes.push_back(std::move(New));
    ++Refinement.CreatedNodes;
    Result.EvaluatedOperations += 3;
  }
  return true;
}

int Specializer::addDispatchNode(const LowInstructionBoundary &Origin,
                                 const NdVar &Target, uint64_t Value, int Taken,
                                 int Other, bool Synthetic) {
  if (Refinement.CreatedNodes >= Options.MaxNodes) {
    fail(SpecializationStatus::BudgetExceeded,
         "finite dispatch node budget exhausted");
    return -1;
  }
  if (2 > Options.MaxOperations - Result.EvaluatedOperations) {
    fail(SpecializationStatus::BudgetExceeded,
         "finite dispatch operation budget exhausted");
    return -1;
  }
  Result.EvaluatedOperations += 2;
  Node New;
  LowOp Compare;
  Compare.Opcode = NdOp::INT_EQUAL;
  Compare.Output = NdVar::tmp(DispatchTemp, 1);
  Compare.addInput(Target);
  Compare.addInput(NdVar::scalar(Value, Target.Size));
  New.Block.Ops.push_back(Compare);
  LowOp Branch;
  Branch.Opcode = NdOp::COND_BR;
  Branch.addInput(NdVar::cst(static_cast<uint64_t>(Taken), 8));
  Branch.addInput(Compare.Output);
  New.Block.Ops.push_back(Branch);
  New.Block.Succs = {Taken, Other};
  New.Slices.push_back({Origin, 0, 2, Synthetic});
  const int Id = static_cast<int>(Nodes.size());
  ++Refinement.CreatedNodes;
  Nodes.push_back(std::move(New));
  return Id;
}

bool Specializer::emitTargets(
    Node &Draft, const SpecializationInstruction &Instruction,
    const LowOp &Original, LowOp Residual, SymExec &Exec, SymContext &Ctx,
    SymState &State, SymRef FrameRoot, llvm::ArrayRef<SymRef> ObjectRoots,
    const FrameOrigins &Origins, const FrameFacts &Frame, StepResult Flow,
    bool CertifiedOuterReturn) {
  std::optional<detail::ControlDependencyCache> LocalDependencies;
  llvm::SaveAndRestore<detail::ControlDependencyCache *> RestoreDependencies(
      DependencyCache, nullptr);
  const auto ReuseDependencies = [&]() {
    LocalDependencies.emplace(Ctx, Options.MaxSymbolicNodes);
    DependencyCache = &*LocalDependencies;
  };
  if (ReplayingDemands) {
    if (Nodes[FailureNode].Transfers.size() > 1)
      ReuseDependencies();
    // The saved edges route candidates through previously observed native
    // transfers, including successors behind synthetic dispatch chains. They
    // do not enumerate or prune targets in this replay, or assume an edge's
    // target equality and thereby erase the dependency being traced.
    for (const auto &Transfer : Nodes[FailureNode].Transfers) {
      Projection Unused;
      bool Reachable = true;
      if (!projectEdge(State, FrameRoot, ObjectRoots, Origins, Frame,
                       Exec.pathPredicate(), Transfer, Draft.Incoming, Unused,
                       Reachable))
        return false;
    }
    return true;
  }
  if (Flow == StepResult::Return) {
    if (!Options.X64MachineExits.empty() && !CertifiedOuterReturn)
      return fail(SpecializationStatus::UnresolvedControl,
                  "machine region has no proved outer RETURN boundary");
    if (Options.RequireRestoredFrameAtReturn) {
      const auto &Base = *Options.FrameBaseRegister;
      const auto StackValue =
          State.read(SymSpace::Register, Base.Offset, Base.Bytes);
      const auto Displacement =
          frameOffset(Ctx, Exec.pathPredicate(), StackValue, FrameRoot,
                      FrameOffsetProof::Required);
      if (Failed)
        return false;
      if (!Displacement) {
        discover(State, StackValue, FrameRoot, ControlDemand::Memory);
        Refinement.PrecisionFailure = true;
      }
      if (!Displacement || *Displacement != 0)
        return fail(SpecializationStatus::Unsupported,
                    "RETURN requires the restored entry frame; RET dispatch is "
                    "unsupported");
    }
    Draft.Block.Ops.push_back(std::move(Residual));
    return true;
  }

  const SymRef Path = Exec.pathPredicate();
  const auto projectCase =
      [&](SpecializationCursor Cursor, SymRef Predicate,
          std::optional<uint64_t> KnownTarget,
          std::optional<std::pair<SymRegisterRange, uint64_t>> RegisterCase)
      -> int {
    Projection EdgeState;
    bool Reachable = true;
    if (!projectEdge(State, FrameRoot, ObjectRoots, Origins, Frame, Predicate,
                     Cursor, Draft.Incoming, EdgeState, Reachable))
      return -1;
    if (!Reachable)
      return -2;
    if (RegisterCase) {
      const auto &[Range, Value] = *RegisterCase;
      for (uint16_t I = 0; I < Range.Bytes; ++I) {
        const unsigned Shift =
            8 * (Options.ByteOrder == llvm::endianness::little
                     ? I
                     : Range.Bytes - I - 1);
        EdgeState.Scalars[{SymSpace::Register, Range.Offset + I}] =
            static_cast<uint8_t>(Value >> Shift);
      }
    }
    if (Flow == StepResult::CondBranch) {
      // The successor receives a fresh symbolic object root. Retain only a
      // nullness outcome proved for this exact edge; the nullable declaration
      // alone cannot establish which branch was taken.
      const size_t ReturnBegin = Options.EntryFrameExcludedObjects.size() +
                                 Options.EntryFrameLoadedObjects.size();
      for (const auto &ObjectSize : Frame.ReturnedObjectSizes) {
        const size_t Index = ObjectSize.first;
        if (Frame.ReturnedObjectNonNull.count(Index))
          continue;
        if (!chargeObjectWork(1))
          return -1;
        const auto IsNull =
            Ctx.mkEq(ObjectRoots[ReturnBegin + Index], Ctx.mkConst(64, 0));
        if (Ctx.numNodes() > Options.MaxSymbolicNodes) {
          fail(SpecializationStatus::BudgetExceeded,
               "returned object branch node budget exhausted");
          return -1;
        }
        const auto Nullness = enumerate(Ctx, Predicate, {IsNull}, 1);
        if (Failed)
          return -1;
        if (Nullness.Status == FiniteValueStatus::Complete &&
            Nullness.Tuples.size() == 1 && Nullness.Tuples.front().size() == 1)
          EdgeState.Frame.ReturnedObjectNonNull[Index] =
              Nullness.Tuples.front().front() == 0;
      }
    }
    if (KnownTarget && Flow == StepResult::IndirectBranch &&
        scalarLocation(Original.Inputs[0])) {
      // The retained live operand is exactly what residual dispatch tests.
      // Its selected edge proves this value, as well as the joint control
      // relation projected under the same target equality above.
      const NdVar &Operand = Original.Inputs[0];
      const SymSpace Space =
          Operand.isReg() ? SymSpace::Register : SymSpace::Temporary;
      for (uint16_t I = 0; I < Operand.Size; ++I) {
        const unsigned Shift =
            8 * (Options.ByteOrder == llvm::endianness::little
                     ? I
                     : Operand.Size - I - 1);
        EdgeState.Scalars[{Space, Operand.Offset + I}] =
            static_cast<uint8_t>(*KnownTarget >> Shift);
      }
      // Numeric edge equality does not erase the operand's frame origin.
      // seed() may restore its retained affine entry-root expression instead
      // of these scalar bytes; treating that root as external would let a
      // subsequent non-affine address bypass the return-slot write guard.
    }
    return enqueue(Cursor, EdgeState);
  };
  const auto edge = [&](SpecializationCursor Cursor, SymRef Guard,
                        std::optional<uint64_t> KnownTarget) -> int {
    const SymRef Predicate = Ctx.mkAnd(Path, Guard);
    const auto Partition =
        Refinement.RegisterPartitions.find({Cursor.Address, Cursor.Mode});
    int Next = -1;
    if (Partition != Refinement.RegisterPartitions.end()) {
      const auto &Range = Partition->second;
      const SymRef Value =
          State.read(SymSpace::Register, Range.Offset, Range.Bytes);
      // A failed node only nominated this range. Each actual predecessor,
      // including a later one, must prove its own complete domain under its
      // current path and transfer guard. Never reuse old values or formulas.
      const auto Domain =
          enumerate(Ctx, Predicate, {Value}, Options.MaxControlTuples);
      if (Failed)
        return -1;
      if (Domain.Status == FiniteValueStatus::Complete) {
        std::vector<std::pair<uint64_t, int>> Cases;
        for (const auto &Tuple : Domain.Tuples) {
          if (++Result.EvaluatedOperations > Options.MaxOperations) {
            fail(SpecializationStatus::BudgetExceeded,
                 "register-case projection budget exhausted");
            return -1;
          }
          const SymRef Case = Ctx.mkAnd(
              Predicate,
              Ctx.mkEq(Value, Ctx.mkConst(Ctx.width(Value), Tuple[0])));
          const int Id = projectCase(Cursor, Case, KnownTarget,
                                     std::make_pair(Range, Tuple[0]));
          if (Id == -1)
            return -1;
          if (Id >= 0)
            Cases.emplace_back(Tuple[0], Id);
        }
        Next = Cases.empty() ? -2 : Cases.back().second;
        for (size_t I = Cases.size(); I > 1; --I) {
          // Read the retained physical register after the original transfer's
          // effects. The last arm is exhaustive within this edge's domain.
          // These guards are not additional native instruction occurrences.
          Next = addDispatchNode(
              Instruction.Origin, NdVar::reg(Range.Offset, Range.Bytes),
              Cases[I - 2].first, Cases[I - 2].second, Next, true);
          if (Next < 0)
            return -1;
        }
      } else {
        // Incomplete domains do not authorize a partial dispatch. Keep the
        // ordinary conservative edge; its successor still has to finish.
        Next = projectCase(Cursor, Predicate, KnownTarget, std::nullopt);
      }
    } else {
      Next = projectCase(Cursor, Predicate, KnownTarget, std::nullopt);
    }
    if (Next >= 0)
      Draft.Transfers.push_back(Cursor);
    return Next;
  };
  const auto destination = [&](uint64_t Address, SymRef Guard) -> int {
    auto Target = canonicalizeLowControlTarget(Address, Instruction.Origin.Mode,
                                               Instruction.Origin.TargetMode,
                                               Original.Inputs[0].Size);
    if (!Target) {
      fail(SpecializationStatus::UnresolvedControl,
           llvm::toString(Target.takeError()));
      return -1;
    }
    return edge({Target->Address, Target->Mode}, Guard, Address);
  };

  if (Flow == StepResult::Continue) {
    const int Next =
        edge(Instruction.Fallthrough, Ctx.mkConst(1, 1), std::nullopt);
    if (Next < 0)
      return Next == -1 ? false
                        : fail(SpecializationStatus::InvalidInput,
                               "fallthrough partition has no reachable case");
    Draft.Block.Ops.push_back(branchTo(Next));
    Draft.Block.Succs = {Next};
    return true;
  }
  if (Flow == StepResult::CondBranch) {
    const auto Address = Ctx.asConst(Exec.branchTarget());
    if (!Address || Address->getBitWidth() > 64)
      return fail(SpecializationStatus::UnresolvedControl,
                  "conditional branch has no exact destination");
    const SymRef Condition = Exec.branchCondition();
    ReuseDependencies();
    const int Taken = destination(Address->getZExtValue(), Condition);
    if (Taken == -1)
      return false;
    const int Other =
        edge(Instruction.Fallthrough, Ctx.mkNot(Condition), std::nullopt);
    if (Other == -1)
      return false;
    if (Taken == -2 && Other == -2)
      return fail(SpecializationStatus::InvalidInput,
                  "conditional context has no satisfiable successor");
    if (Taken == -2 || Other == -2 || Taken == Other) {
      const int Next = Taken == -2 ? Other : Taken;
      Draft.Block.Ops.push_back(branchTo(Next));
      Draft.Block.Succs = {Next};
      return true;
    }
    // A widened decoder state can expose an unsupported error arm before
    // reaching indirect dispatch. Retain only bounded dependency locations;
    // activate them if the attempt fails, never assume the guard is false.
    SawUndecidedGuard |= Options.DiscoverControlState;
    discover(State, Condition, FrameRoot, ControlDemand::DeferredGuard);
    Draft.ConditionalGuard = true;
    Residual.Inputs[0] = NdVar::cst(static_cast<uint64_t>(Taken), 8);
    Draft.Block.Ops.push_back(std::move(Residual));
    Draft.Block.Succs = {Taken, Other};
    return true;
  }

  std::set<uint64_t> Targets;
  const SymRef TargetValue = Exec.branchTarget();
  const uint32_t TargetLimit =
      Instruction.NativeStackControl == SpecializationNativeStackControl::Return
          ? Options.nativeReturnTargetLimit()
          : Options.MaxIndirectTargets;
  const auto Structural = finiteTargets(Ctx, TargetValue, Targets, TargetLimit);
  if (Structural != TargetSetResult::Exact) {
    Targets.clear();
    const bool HintsComplete =
        proveTargetHintCoverage(Ctx, Instruction, Path, TargetValue,
                                TargetLimit, Original.Inputs[0].Size, &Targets);
    if (Failed)
      return false;
    if (HintsComplete)
      ++Result.ProvenControlTargetHints;
    if (!HintsComplete) {
      auto Domain = enumerate(Ctx, Path, {TargetValue}, TargetLimit);
      if (Failed)
        return false;
      if (Domain.Status == FiniteValueStatus::Unknown)
        return fail(SpecializationStatus::BudgetExceeded,
                    "finite indirect-target proof exceeded its solver budget");
      if (Domain.Status != FiniteValueStatus::Complete) {
        discover(State, TargetValue, FrameRoot);
        return fail(
            Structural == TargetSetResult::BudgetExceeded
                ? SpecializationStatus::BudgetExceeded
                : SpecializationStatus::UnresolvedControl,
            "indirect control target is not an exact finite constant set");
      }
      for (const auto &Tuple : Domain.Tuples)
        Targets.insert(Tuple.front());
    }
  }
  std::vector<std::pair<uint64_t, int>> Destinations;
  if (Targets.size() > 1)
    ReuseDependencies();
  for (uint64_t Target : Targets) {
    SymRef Guard =
        Ctx.mkEq(TargetValue, Ctx.mkConst(Ctx.width(TargetValue), Target));
    const int Next = destination(Target, Guard);
    if (Next == -1)
      return false;
    if (Next != -2)
      Destinations.emplace_back(Target, Next);
  }
  if (Destinations.empty())
    return fail(SpecializationStatus::InvalidInput,
                "indirect context has no satisfiable successor");
  if (Destinations.size() > 1) {
    // A finite domain can still contain spurious arms after a join loses a
    // decoder relation. Retain the dispatch dependencies just as for a native
    // conditional branch, so a later failure can nominate guard refinement.
    // The finite proof and each edge predicate still authorize the graph;
    // these deferred demands neither prune an arm nor bind its target value.
    SawFiniteDispatch = true;
    if (Refinement.DiscoverFiniteGuards) {
      SawUndecidedGuard |= Options.DiscoverControlState;
      discover(State, TargetValue, FrameRoot, ControlDemand::DeferredGuard);
      Draft.ConditionalGuard = true;
    }
  }
  int Head = Destinations.back().second;
  // Dispatch reads the retained target operand. No expression mentioning an
  // old or overwritten physical register is re-serialized into the program.
  NdVar Target = Original.Inputs[0];
  if (Destinations.size() > 1 && Target.isTemp()) {
    if (Result.EvaluatedOperations >= Options.MaxOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "finite dispatch snapshot operation budget exhausted");
    ++Result.EvaluatedOperations;
    LowOp Snapshot;
    Snapshot.Opcode = NdOp::COPY;
    Snapshot.Output = NdVar::tmp(DispatchTargetTemp, Target.Size);
    Snapshot.addInput(Target);
    Draft.Block.Ops.push_back(Snapshot);
    Target = Snapshot.Output;
  }
  for (size_t I = Destinations.size() - 1; I > 0; --I) {
    Head =
        addDispatchNode(Instruction.Origin, Target, Destinations[I - 1].first,
                        Destinations[I - 1].second, Head);
    if (Head < 0)
      return false;
  }
  Draft.Block.Ops.push_back(branchTo(Head));
  Draft.Block.Succs = {Head};
  return true;
}

bool Specializer::evaluate(int Id) {
  FailureNode = Id;
  // Earlier nodes already projected only their proved current memory facts.
  // A write from another evaluation cannot taint this node's outgoing word.
  SawUnprovedNativeReturnStoreInNode = false;
  if (Result.NodeEvaluations == UINT32_MAX ||
      ++Result.NodeEvaluations > Options.MaxNodeEvaluations)
    return fail(SpecializationStatus::BudgetExceeded,
                "specialization fixed-point evaluation budget exhausted");
  // No reference into Nodes survives enqueue(), which may grow the vector.
  Node Draft;
  if (Nodes[Id].Incoming.Origins.RegistersDefaultUnsafe &&
      (!chargeCallWork(Nodes[Id].Incoming.Origins.SafeRegisters.size()) ||
       !chargeCallWork(Nodes[Id].Incoming.Origins.SafeRegisters.size())))
    return false;
  Draft.Key = Nodes[Id].Key;
  FrameResidue = Draft.Key.FrameResidue;
  DemandCursor = Draft.Key.Cursor;
  Draft.Incoming = Nodes[Id].Incoming;
  SymContext Ctx;
  detail::FiniteDomainEncoding Encoding(
      Ctx, detail::finiteProofSolverOptions(Options));
  llvm::SaveAndRestore<detail::FiniteDomainEncoding *> RestoreFiniteEncoding(
      FiniteEncoding, &Encoding);
  // A node may normalize several related addresses, including across chained
  // transfers. Only exact context-local derivations survive those queries;
  // reevaluation and projection start with a new cache and symbolic context.
  MBARewriteCache Rewrites(Ctx);
  llvm::SaveAndRestore<MBARewriteCache *> RestoreFrameRewrites(FrameRewrites,
                                                               &Rewrites);
  SymState State(Ctx, Options.ByteOrder);
  const SymRef FrameRoot =
      Options.FrameBaseRegister ? Ctx.mkFreshVar(64, "entry_frame") : SymRef();
  std::vector<SymRef> ObjectRoots;
  if (!createObjectRoots(Ctx, ObjectRoots))
    return false;
  if (!ObjectRoots.empty() &&
      (!chargeObjectWork(Draft.Incoming.AffineRegisters.size()) ||
       !chargeObjectWork(Draft.Incoming.Frame.AffineValues.size()) ||
       !chargeObjectWork(Draft.Incoming.AbsoluteAffineValues.size())))
    return false;
  if (Draft.Incoming.Frame.EntryReturnSlotIntact &&
      !chargeCallWork(Options.EntryReturnSlot->Bytes))
    return false;
  if (Draft.Incoming.FrameValueDomains.size() >
      Options.MaxOperations - Result.EvaluatedOperations)
    return fail(SpecializationStatus::BudgetExceeded,
                "frame word carrier budget exhausted");
  Result.EvaluatedOperations += Draft.Incoming.FrameValueDomains.size();
  seed(Ctx, State, FrameRoot, ObjectRoots, Draft.Incoming,
       Options.EntryReturnSlot);
  std::map<uint64_t, SymRef> FrameSeeds;
  for (const auto &[Register, Range] : Draft.Incoming.FrameRegisterRanges)
    FrameSeeds.emplace(Register, State.read(SymSpace::Register, Register, 8));
  llvm::SaveAndRestore<const std::map<uint64_t, SymRef> *> RestoreFrameSeeds(
      FrameRangeSeeds, &FrameSeeds);
  std::map<uint64_t, ObjectRangeSeed> ObjectSeeds;
  if (Options.ProveStoreFrameSeparation) {
    if (!chargeObjectWork(Draft.Incoming.ObjectRegisterRanges.size()))
      return false;
    for (const auto &[Register, Range] : Draft.Incoming.ObjectRegisterRanges)
      if (Range.RootIndex < ObjectRoots.size())
        ObjectSeeds.emplace(
            Register,
            ObjectRangeSeed{State.read(SymSpace::Register, Register, 8),
                            ObjectRoots[Range.RootIndex]});
  }
  LiveNativeCallReturnCells.clear();
  if (!Draft.Incoming.NativeCallReturnCells.empty()) {
    const auto &StackRegister = *Options.FrameBaseRegister;
    const auto Stack = State.read(SymSpace::Register, StackRegister.Offset,
                                  StackRegister.Bytes);
    for (const auto &[Offset, Target] : Draft.Incoming.NativeCallReturnCells)
      LiveNativeCallReturnCells.push_back(
          {Ctx.mkAdd(Stack, Ctx.mkConst(64, Offset)), Target});
  }
  if ((!ObjectRoots.empty() || Options.EntryReturnSlot) &&
      Ctx.numNodes() > Options.MaxSymbolicNodes)
    return fail(SpecializationStatus::BudgetExceeded,
                Options.EntryReturnSlot
                    ? "entry return-slot seeding symbolic-node budget exhausted"
                    : "entry object seeding symbolic-node budget exhausted");
  seedRuntimeMemoryState(Ctx, State, Options);
  auto RuntimeControls = seedRuntimeControlState(Ctx, State, Options);
  // Rebuilt nodes forget correlations, including prior writes, but retain the
  // full architectural domain. Runtime intrinsics are never removed.
  SymRef TaskPriority =
      Options.X64CR8State ? Ctx.mkZExt(Ctx.mkFreshVar(4, "cr8"), 64) : SymRef();
  FrameOrigins Origins = Draft.Incoming.Origins;
  FrameFacts Frame = Draft.Incoming.Frame;
  // Assumptions only accumulate within this node. A proved nonnull object
  // remains nonnull for later stores until a call creates a different root.
  std::set<uint32_t> ProvedNonnullObjectRoots;
  SymExec Exec(Ctx, State);
  auto IncomingPredicate =
      controlPredicate(State, FrameRoot, Draft.Incoming.Controls);
  for (const auto &[Slot, Values] : Draft.Incoming.FrameValueDomains) {
    if (!FrameRoot || Values.empty() ||
        Values.size() > Options.MaxOperations - Result.EvaluatedOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "frame word predicate budget exhausted");
    Result.EvaluatedOperations += Values.size();
    const auto Value =
        State.load(Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, Slot)), 8);
    llvm::SmallVector<SymRef, 8> Cases;
    for (uint64_t Item : Values)
      Cases.push_back(Ctx.mkEq(Value, Ctx.mkConst(64, Item)));
    IncomingPredicate = Ctx.mkAnd(IncomingPredicate, Ctx.mkOr(Cases));
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "frame word predicate symbolic-node budget exhausted");
  }
  for (const auto &Range : Draft.Incoming.Ranges) {
    if (Result.EvaluatedOperations >= Options.MaxOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "control range predicate budget exhausted");
    ++Result.EvaluatedOperations;
    auto Value = controlValue(State, FrameRoot, Range.Field);
    const auto Width = Ctx.width(Value);
    Value = Ctx.mkAnd(Value, Ctx.mkConst(Width, Range.Mask));
    IncomingPredicate = Ctx.mkAnd(
        {IncomingPredicate, Ctx.mkUle(Ctx.mkConst(Width, Range.Minimum), Value),
         Ctx.mkUle(Value, Ctx.mkConst(Width, Range.Maximum))});
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "control range predicate symbolic-node budget exhausted");
  }
  for (const auto &Pair : Draft.Incoming.ControlPairs) {
    const uint64_t Work = Pair.Tuples.size() + 1;
    if (Work > Options.MaxOperations - Result.EvaluatedOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "control pair predicate budget exhausted");
    Result.EvaluatedOperations += Work;
    IncomingPredicate =
        Ctx.mkAnd(IncomingPredicate, controlPredicate(State, FrameRoot, Pair));
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "control pair predicate symbolic-node budget exhausted");
  }
  for (const auto &[Register, Offsets] : Draft.Incoming.FrameRegisterOffsets) {
    if (Draft.Incoming.AffineRegisters.count(Register))
      continue;
    if (Offsets.size() > Options.MaxOperations - Result.EvaluatedOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "frame offset predicate budget exhausted");
    Result.EvaluatedOperations += Offsets.size();
    const auto Offset =
        Ctx.mkSub(State.read(SymSpace::Register, Register, 8), FrameRoot);
    llvm::SmallVector<SymRef, 8> Cases;
    for (uint64_t Value : Offsets)
      Cases.push_back(Ctx.mkEq(Offset, Ctx.mkConst(64, Value)));
    IncomingPredicate = Ctx.mkAnd(IncomingPredicate, Ctx.mkOr(Cases));
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "frame offset predicate symbolic-node budget exhausted");
  }
  for (const auto &[Register, Range] : Draft.Incoming.FrameRegisterRanges) {
    if (Draft.Incoming.AffineRegisters.count(Register) ||
        Draft.Incoming.FrameRegisterOffsets.count(Register))
      continue;
    if (2 > Options.MaxOperations - Result.EvaluatedOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "frame range predicate budget exhausted");
    Result.EvaluatedOperations += 2;
    const auto Offset =
        Ctx.mkSub(State.read(SymSpace::Register, Register, 8), FrameRoot);
    IncomingPredicate = Ctx.mkAnd(
        {IncomingPredicate, Ctx.mkUle(Ctx.mkConst(64, Range.Minimum), Offset),
         Ctx.mkUle(Offset, Ctx.mkConst(64, Range.Maximum))});
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "frame range predicate symbolic-node budget exhausted");
  }
  for (const auto &[Register, Range] : Draft.Incoming.ObjectRegisterRanges) {
    if (Range.RootIndex >= ObjectRoots.size() ||
        2 > Options.MaxOperations - Result.EvaluatedOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "object pointer range predicate budget exhausted");
    Result.EvaluatedOperations += 2;
    const auto Offset = Ctx.mkSub(State.read(SymSpace::Register, Register, 8),
                                  ObjectRoots[Range.RootIndex]);
    IncomingPredicate = Ctx.mkAnd(
        {IncomingPredicate, Ctx.mkUle(Ctx.mkConst(64, Range.Minimum), Offset),
         Ctx.mkUle(Offset, Ctx.mkConst(64, Range.Maximum))});
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "object pointer range predicate node budget exhausted");
  }
  for (const auto &[Left, Right] : Draft.Incoming.ObjectRegisterEqualities) {
    if (!chargeObjectWork(1))
      return false;
    IncomingPredicate = Ctx.mkAnd(
        IncomingPredicate, Ctx.mkEq(State.read(SymSpace::Register, Left, 8),
                                    State.read(SymSpace::Register, Right, 8)));
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "object register equality predicate node budget exhausted");
  }
  for (const auto &[Left, Right] : Draft.Incoming.InverseRegisterPairs) {
    if (Result.EvaluatedOperations >= Options.MaxOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "inverse register predicate budget exhausted");
    ++Result.EvaluatedOperations;
    IncomingPredicate =
        Ctx.mkAnd(IncomingPredicate,
                  Ctx.mkEq(Ctx.mkAdd(State.read(SymSpace::Register, Left, 8),
                                     State.read(SymSpace::Register, Right, 8)),
                           Ctx.mkConst(64, 0)));
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "inverse register predicate node budget exhausted");
  }
  if (Options.EntryFrameBounds) {
    const auto &Bounds = *Options.EntryFrameBounds;
    IncomingPredicate = Ctx.mkAnd(
        IncomingPredicate, detail::nonwrappingFramePredicate(
                               Ctx, FrameRoot, Bounds.Begin, Bounds.End));
    for (const auto &Range : Bounds.ExcludedAddressRanges) {
      if (Result.EvaluatedOperations >= Options.MaxOperations)
        return fail(SpecializationStatus::BudgetExceeded,
                    "entry frame exclusion predicate budget exhausted");
      ++Result.EvaluatedOperations;
      IncomingPredicate =
          Ctx.mkAnd(IncomingPredicate, detail::excludedFrameRangePredicate(
                                           Ctx, FrameRoot, Bounds.Begin,
                                           Bounds.End, Range.Begin, Range.End));
      if (Ctx.numNodes() > Options.MaxSymbolicNodes)
        return fail(SpecializationStatus::BudgetExceeded,
                    "entry frame exclusion node budget exhausted");
    }
  }
  for (size_t I = 0; I < ObjectRoots.size(); ++I) {
    if (!chargeObjectWork(1))
      return false;
    const auto DirectCount = Options.EntryFrameExcludedObjects.size();
    const auto LoadedCount = Options.EntryFrameLoadedObjects.size();
    const auto &Bounds = *Options.EntryFrameBounds;
    if (I >= DirectCount + LoadedCount) {
      const size_t Index = I - DirectCount - LoadedCount;
      const auto At = Draft.Incoming.Frame.ReturnedObjectSizes.find(Index);
      if (At == Draft.Incoming.Frame.ReturnedObjectSizes.end())
        continue;
      IncomingPredicate =
          Ctx.mkAnd(IncomingPredicate,
                    detail::nullableObjectFramePredicate(
                        Ctx, FrameRoot, Bounds.Begin, Bounds.End,
                        ObjectRoots[I], static_cast<int64_t>(At->second)));
      const auto &Exclusions = ReturnedObjects[Index].Locations.Exclusions;
      if (!chargeObjectWork(Exclusions.size()))
        return false;
      for (const auto &Range : Exclusions)
        IncomingPredicate =
            Ctx.mkAnd(IncomingPredicate,
                      detail::nullableObjectExclusionPredicate(
                          Ctx, ObjectRoots[I], static_cast<int64_t>(At->second),
                          Range.Begin, Range.End));
      const auto Nullness =
          Draft.Incoming.Frame.ReturnedObjectNonNull.find(Index);
      if (Nullness != Draft.Incoming.Frame.ReturnedObjectNonNull.end()) {
        const auto IsNull = Ctx.mkEq(ObjectRoots[I], Ctx.mkConst(64, 0));
        IncomingPredicate = Ctx.mkAnd(
            IncomingPredicate, Nullness->second ? Ctx.mkNot(IsNull) : IsNull);
      }
      if (Ctx.numNodes() > Options.MaxSymbolicNodes)
        return fail(SpecializationStatus::BudgetExceeded,
                    "returned object predicate symbolic-node budget "
                    "exhausted");
      continue;
    }
    const auto [Begin, End] =
        I < DirectCount
            ? std::pair{Options.EntryFrameExcludedObjects[I].Begin,
                        Options.EntryFrameExcludedObjects[I].End}
            : std::pair{Options.EntryFrameLoadedObjects[I - DirectCount].Begin,
                        Options.EntryFrameLoadedObjects[I - DirectCount].End};
    IncomingPredicate = Ctx.mkAnd(
        IncomingPredicate,
        detail::nonwrappingFramePredicate(Ctx, ObjectRoots[I], Begin, End));
    IncomingPredicate = Ctx.mkAnd(IncomingPredicate,
                                  detail::disjointFrameRangesPredicate(
                                      Ctx, FrameRoot, Bounds.Begin, Bounds.End,
                                      ObjectRoots[I], Begin, End));
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(SpecializationStatus::BudgetExceeded,
                  "entry object predicate symbolic-node budget exhausted");
  }
  const auto &Joint = Draft.Incoming.Controls;
  for (const auto &Column : Draft.Incoming.Marginals) {
    // Omit only a membership explicitly implied by every retained joint row.
    const auto At = std::lower_bound(Joint.Fields.begin(), Joint.Fields.end(),
                                     Column.Field);
    if (At != Joint.Fields.end() && *At == Column.Field) {
      const size_t Index = At - Joint.Fields.begin();
      if ((Joint.Masks[Index] & Column.Mask) == Column.Mask &&
          std::all_of(Joint.Tuples.begin(), Joint.Tuples.end(),
                      [&](const auto &Row) {
                        return std::binary_search(Column.Values.begin(),
                                                  Column.Values.end(),
                                                  Row[Index] & Column.Mask);
                      }))
        continue;
    }
    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
      return fail(
          SpecializationStatus::BudgetExceeded,
          "control marginal predicate exceeded its symbolic-node budget");
    auto Value = controlValue(State, FrameRoot, Column.Field);
    Value = Ctx.mkAnd(Value, Ctx.mkConst(Ctx.width(Value), Column.Mask));
    llvm::SmallVector<SymRef, 8> Cases;
    for (auto Item : Column.Values) {
      if (Ctx.numNodes() > Options.MaxSymbolicNodes)
        return fail(
            SpecializationStatus::BudgetExceeded,
            "control marginal predicate exceeded its symbolic-node budget");
      Cases.push_back(Ctx.mkEq(Value, Ctx.mkConst(Ctx.width(Value), Item)));
    }
    IncomingPredicate = Ctx.mkAnd({IncomingPredicate, Ctx.mkOr(Cases)});
  }
  if (Ctx.numNodes() > Options.MaxSymbolicNodes)
    return fail(SpecializationStatus::BudgetExceeded,
                "control marginal predicate exceeded its symbolic-node budget");
  Exec.assume(IncomingPredicate);
  if (Refinement.FrameMask)
    Exec.assume(
        Ctx.mkEq(Ctx.mkAnd(FrameRoot, Ctx.mkConst(64, Refinement.FrameMask)),
                 Ctx.mkConst(64, FrameResidue)));
  const auto EntryPredicate = Exec.pathPredicate();
  std::optional<bool> WideFrameRootDomain;
  SpecializationCursor Cursor = Draft.Key.Cursor;
  bool Finished = false;
  uint32_t ChainedTransfers = 0;
  const uint32_t ChainedVisitLimit = Options.chainedVisitLimit();
  std::map<std::pair<va_t, InstructionMode>, uint32_t> ChainedDestinations;
  if (ChainedVisitLimit && !ReplayingDemands)
    ChainedDestinations[{Cursor.Address, Cursor.Mode}] = 1;
  while (!Finished) {
    std::optional<SpecializationCursor> ChainedSuccessor;
    FailureCursor = Cursor.Address;
    auto Fetched = Provider.instruction(Cursor);
    if (!Fetched)
      return fail(SpecializationStatus::Unsupported,
                  llvm::toString(Fetched.takeError()));
    const auto &Instruction = *Fetched;
    if (std::any_of(Instruction.Ops.begin(), Instruction.Ops.end(),
                    [](const LowOp &Op) {
                      return Op.NumInputs > std::size(Op.Inputs);
                    }))
      return fail(SpecializationStatus::InvalidInput,
                  "provider operation exceeds its operand capacity");
    if (Instruction.Origin.Address != Cursor.Address ||
        Instruction.Origin.Mode != Cursor.Mode || !Instruction.Origin.Size ||
        Instruction.Fallthrough.Address == InvalidVA ||
        hasLowInstructionControlFlag(
            Instruction.Origin.ControlFlags,
            LowInstructionControlFlag::InstructionGuard))
      return fail(SpecializationStatus::InvalidInput,
                  "provider returned an inconsistent or unsupported "
                  "instruction boundary");
    LowBlock InputBlock;
    InputBlock.StartAddr = Cursor.Address;
    if (Instruction.Origin.Size > InvalidVA - Cursor.Address)
      return fail(SpecializationStatus::InvalidInput,
                  "provider instruction extent overflows");
    InputBlock.EndAddr = Cursor.Address + Instruction.Origin.Size;
    InputBlock.Ops = Instruction.Ops;
    InputBlock.InstructionBoundaries.push_back(Instruction.Origin);
    if (auto Error = validateLowInstructionBoundaries(
            InputBlock, LowInstructionBoundaryRequirement::Required))
      return fail(SpecializationStatus::InvalidInput,
                  llvm::toString(std::move(Error)));
    // Resolve a caller-declared machine exit before classifying the terminator.
    // A declared exit ends the region at this address; a Trap kind legitimately
    // falls on an opaque terminator (see SpecializationX64MachineExit).
    std::optional<SpecializationExternalExit> ExternalExit;
    uint64_t ExitWork = Options.MaxOperations - Result.EvaluatedOperations;
    const bool LookedUp =
        Refinement.MachineExits->lookup(Cursor.Address, ExitWork, ExternalExit);
    Result.EvaluatedOperations = Options.MaxOperations - ExitWork;
    if (!LookedUp)
      return fail(SpecializationStatus::BudgetExceeded,
                  "machine-exit lookup budget exhausted");
    if (ExternalExit)
      ExternalExit->Original = Instruction;
    std::optional<SpecializationReturningCall> ReturningCall;
    uint64_t CallWork = Options.MaxOperations - Result.EvaluatedOperations;
    const bool CallLookedUp = Refinement.ReturningCalls->lookup(
        Cursor.Address, CallWork, ReturningCall);
    Result.EvaluatedOperations = Options.MaxOperations - CallWork;
    if (!CallLookedUp)
      return fail(SpecializationStatus::BudgetExceeded,
                  "returning-call lookup budget exhausted");
    if (ReturningCall)
      ReturningCall->Original = Instruction;
    // An undeclared opaque terminator is unsupported semantics, not malformed
    // provider input. Recovery may refine the controlling state and prove its
    // path unreachable; InvalidInput would incorrectly disable that retry. A
    // declared machine exit at this address ends the region instead.
    if (Instruction.Origin.Control == LowInstructionControl::Terminator &&
        !ExternalExit)
      return fail(SpecializationStatus::Unsupported,
                  "opaque native terminator requires exception semantics");
    const auto UsesReservedTemporary = [&](const NdVar &V) {
      return V.isTemp() &&
             (V.Offset >= DispatchTemp || V.Size > DispatchTemp - V.Offset);
    };
    // Check the original operands before expansion introduces its own scratch
    // values. This also gives every reserved range the same input diagnostic.
    for (const auto &Op : Instruction.Ops)
      if (UsesReservedTemporary(Op.Output) ||
          std::any_of(Op.Inputs, Op.Inputs + Op.NumInputs,
                      UsesReservedTemporary))
        return fail(SpecializationStatus::InvalidInput,
                    "native temporary overlaps the reserved dispatch range");
    const NdVar ReadSample = NdVar::tmp(DispatchTargetTemp + 8, 16);
    const auto RuntimeRead =
        lowerRuntimeRegisterRead(Instruction, Options, ReadSample);
    std::vector<LowOp> Operations = Instruction.Ops;
    if (Instruction.TerminalImport) {
      if (std::find(Options.X64TerminalImports.begin(),
                    Options.X64TerminalImports.end(),
                    Instruction.TerminalImport->Binding) ==
          Options.X64TerminalImports.end())
        return fail(SpecializationStatus::InvalidInput,
                    "provider terminal import has no declared domain");
      if (auto Error = validateX64TerminalImportCall(Instruction))
        return fail(SpecializationStatus::InvalidInput,
                    llvm::toString(std::move(Error)));
      ExternalExit.emplace();
      ExternalExit->Original = Instruction;
    }
    bool ExpandedReturn = false;
    bool CertifiedOuterReturn = false;
    bool ExpandedIndirectCall = false;
    bool PendingUnrootedNativeCall = false;
    bool RetainedTerminator = false;
    std::optional<va_t> KnownUnrootedReturnTarget;
    size_t NativeCallPrefixSize = 0;
    SymRef CallerStack;
    int64_t PreservedBegin = 0;
    if (ReturningCall) {
      if (ExternalExit || !FrameRoot || !RawDomain || !Options.EntryFrameBounds)
        return fail(SpecializationStatus::InvalidInput,
                    "returning call has no disjoint raw machine domain");
      const auto &Base = *Options.FrameBaseRegister;
      CallerStack = State.read(SymSpace::Register, Base.Offset, Base.Bytes);
      const auto Offset = frameOffset(Ctx, Exec.pathPredicate(), CallerStack,
                                      FrameRoot, FrameOffsetProof::Required);
      if (Failed)
        return false;
      if (!Offset) {
        discover(State, CallerStack, FrameRoot, ControlDemand::Memory);
        Refinement.PrecisionFailure = true;
        return fail(
            SpecializationStatus::Unsupported,
            "returning call requires an exact entry-relative caller RSP");
      }
      const int64_t StackOffset = static_cast<int64_t>(*Offset);
      const auto &Bounds = *Options.EntryFrameBounds;
      const int64_t Outgoing =
          static_cast<int64_t>(ReturningCall->Declaration.OutgoingBytes);
      if (StackOffset < INT64_MIN + Base.Bytes ||
          StackOffset - Base.Bytes < Bounds.Begin ||
          StackOffset > INT64_MAX - Outgoing ||
          StackOffset + Outgoing >= Bounds.End)
        return fail(SpecializationStatus::InvalidInput,
                    "returning-call push/outgoing extent leaves no contained "
                    "current-frame suffix");
      PreservedBegin = StackOffset + Outgoing;
      const int64_t PushBegin = StackOffset - Base.Bytes;
      for (const auto &Range : ReturningCall->Declaration.PreservedFrameRanges)
        if (Range.End > PushBegin)
          return fail(SpecializationStatus::InvalidInput,
                      "returning-call preserved frame range overlaps the "
                      "physical call push or outgoing stack area");
      const NdVar Scratch = NdVar::tmp(NativeCallTargetTemp, Base.Bytes);
      const NdVar Reserved[] = {
          NdVar::tmp(DispatchTemp, 8), NdVar::tmp(ReadAddressTemp, 8),
          NdVar::tmp(ReadConditionTemp, 8), NdVar::tmp(NativeReturnTemp, 8)};
      auto Expanded = expandX64ReturningCall(
          Instruction,
          x64::returningCallDeclarationWords(ReturningCall->Declaration),
          Scratch, Reserved);
      if (!Expanded)
        return fail(SpecializationStatus::InvalidInput,
                    llvm::toString(Expanded.takeError()));
      ReturningCall->ExpansionScratch = Scratch;
      ReturningCall->OriginalOperationDigest =
          Expanded->Receipt.OriginalOperationDigest;
      ReturningCall->ExpandedOperationDigest =
          Expanded->Receipt.ExpandedOperationDigest;
      Operations = std::move(Expanded->Ops);
      ExpandedIndirectCall = Expanded->ExpandedIndirectCall;
      NativeCallPrefixSize = Expanded->OriginalPrefixSize;
    } else if (ExternalExit && ExternalExit->MachineExit) {
      const bool IsReturn = ExternalExit->MachineExit->Kind ==
                            SpecializationX64MachineExitKind::Return;
      const NdVar Scratch =
          NdVar::tmp(IsReturn ? NativeReturnTemp : NativeCallTargetTemp, 8);
      const NdVar Reserved[] = {
          NdVar::tmp(DispatchTemp, 8), NdVar::tmp(ReadAddressTemp, 8),
          NdVar::tmp(ReadConditionTemp, 8),
          NdVar::tmp(IsReturn ? NativeCallTargetTemp : NativeReturnTemp, 8)};
      auto Expanded = expandX64MachineExit(
          Instruction, *ExternalExit->MachineExit, Scratch, Reserved);
      if (!Expanded)
        return fail(SpecializationStatus::InvalidInput,
                    llvm::toString(Expanded.takeError()));
      ExternalExit->ExpansionScratch = Scratch;
      ExternalExit->OriginalOperationDigest =
          Expanded->Receipt.OriginalOperationDigest;
      ExternalExit->ExpandedOperationDigest =
          Expanded->Receipt.ExpandedOperationDigest;
      Operations = std::move(Expanded->Ops);
      ExpandedReturn = Expanded->ExpandedReturn;
      ExpandedIndirectCall = Expanded->ExpandedIndirectCall;
      RetainedTerminator = Expanded->RetainedTerminator;
      NativeCallPrefixSize = Expanded->OriginalPrefixSize;
    } else if (Instruction.NativeStackControl !=
               SpecializationNativeStackControl::None) {
      if (!FrameRoot ||
          (!Options.RequireRestoredFrameAtReturn &&
           Options.X64MachineExits.empty()) ||
          Instruction.Fallthrough.Address != InputBlock.EndAddr ||
          Instruction.Fallthrough.Mode != Cursor.Mode ||
          Instruction.Ops.empty())
        return fail(SpecializationStatus::InvalidInput,
                    "native stack control requires an exact instruction and "
                    "a verified entry stack root");
      const auto &Base = *Options.FrameBaseRegister;
      const NdVar Stack = NdVar::reg(Base.Offset, Base.Bytes);
      const auto StackValue =
          State.read(SymSpace::Register, Base.Offset, Base.Bytes);
      const auto Displacement =
          frameOffset(Ctx, Exec.pathPredicate(), StackValue, FrameRoot,
                      FrameOffsetProof::Required);
      if (Failed)
        return false;
      // A raw region has explicit outgoing transfers rather than an ordinary
      // restored-frame return boundary. Its physical calls and internal
      // returns can use an arbitrary current stack. Only proved root-relative
      // cells may enter the frame projection or its preservation inventory.
      const bool RawRegion = RawDomain && !Options.RequireRestoredFrameAtReturn;
      if (!Displacement && !RawRegion) {
        // A joined address carrier may have lost the saved stack's relation.
        // Nominate its dependencies just as for an unresolved memory address;
        // only a fresh complete proof can establish the required offset.
        discover(State, StackValue, FrameRoot, ControlDemand::Memory);
        Refinement.PrecisionFailure = true;
        return fail(SpecializationStatus::Unsupported,
                    "native stack control has no exact entry-relative stack "
                    "pointer");
      }
      const bool IsReturn = Instruction.NativeStackControl ==
                            SpecializationNativeStackControl::Return;
      const NdVar Scratch =
          NdVar::tmp(IsReturn ? NativeReturnTemp : NativeCallTargetTemp, 8);
      const NdVar Reserved[] = {
          NdVar::tmp(DispatchTemp, 8), NdVar::tmp(ReadAddressTemp, 8),
          NdVar::tmp(ReadConditionTemp, 8),
          NdVar::tmp(IsReturn ? NativeCallTargetTemp : NativeReturnTemp, 8)};
      CertifiedOuterReturn = IsReturn && Displacement == 0 &&
                             (!RawRegion || (Options.EntryReturnSlot &&
                                             Frame.EntryReturnSlotIntact));
      auto Expanded = expandNativeStackControl(
          Instruction, Stack, Scratch,
          CertifiedOuterReturn ? NativeReturnExpansion::OuterFunctionBoundary
                               : NativeReturnExpansion::InternalTransfer,
          Reserved);
      if (!Expanded)
        return fail(SpecializationStatus::InvalidInput,
                    llvm::toString(Expanded.takeError()));
      if (ExternalExit) {
        ExternalExit->ExpansionScratch = Scratch;
        ExternalExit->OriginalOperationDigest =
            Expanded->Receipt.OriginalOperationDigest;
        ExternalExit->ExpandedOperationDigest =
            Expanded->Receipt.ExpandedOperationDigest;
      }
      Operations = std::move(Expanded->Ops);
      ExpandedReturn = Expanded->ExpandedReturn;
      ExpandedIndirectCall = Expanded->ExpandedIndirectCall;
      NativeCallPrefixSize = Expanded->OriginalPrefixSize;
      Frame.NativeStackActive = true;
      if (Instruction.NativeStackControl ==
              SpecializationNativeStackControl::Call &&
          Displacement) {
        // Frame offsets are uint64_t modular displacements, just like the
        // architectural stack arithmetic. Subtraction through zero is defined.
        Frame.NativeReturnSlots.insert(*Displacement - uint64_t{8});
        if (Frame.NativeReturnSlots.size() > Options.MaxNativeReturnSlots)
          return fail(SpecializationStatus::BudgetExceeded,
                      "native return-slot context budget exhausted");
      } else if (Instruction.NativeStackControl ==
                     SpecializationNativeStackControl::Call &&
                 RawRegion) {
        PendingUnrootedNativeCall = true;
      } else if (ExpandedReturn) {
        const SymRef ReturnAddress =
            Displacement ? Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, *Displacement))
                         : Exec.operandValue(Stack);
        for (const auto &Cell : LiveNativeCallReturnCells)
          if (nativeStackRelativeOffset(Ctx, Cell.Address, ReturnAddress) ==
              0) {
            if (KnownUnrootedReturnTarget &&
                *KnownUnrootedReturnTarget != Cell.Target) {
              KnownUnrootedReturnTarget.reset();
              break;
            }
            KnownUnrootedReturnTarget = Cell.Target;
          }
        const SymRef ReturnValue =
            KnownUnrootedReturnTarget
                ? Ctx.mkConst(64, *KnownUnrootedReturnTarget)
                : State.load(ReturnAddress, Stack.Size);
        // A proposed target set is useful here too: the later indirect edge
        // checker already proves its coverage, but this early native RET
        // check used to enumerate the word before reaching that checker.
        const bool HintedTargets =
            !KnownUnrootedReturnTarget && !Ctx.asConst(ReturnValue) &&
            proveTargetHintCoverage(
                Ctx, Instruction, Exec.pathPredicate(), ReturnValue,
                Options.nativeReturnTargetLimit(), Stack.Size);
        if (Failed)
          return false;
        FiniteValues Targets;
        if (!HintedTargets)
          Targets = enumerate(Ctx, Exec.pathPredicate(), {ReturnValue},
                              Options.nativeReturnTargetLimit());
        if (Failed)
          return false;
        if (!HintedTargets && Targets.Status == FiniteValueStatus::Unknown)
          return fail(SpecializationStatus::BudgetExceeded,
                      "native return-target proof exceeded its solver budget");
        if (!HintedTargets && (Targets.Status != FiniteValueStatus::Complete ||
                               Targets.Tuples.empty())) {
          NativeReturnStoreFailure =
              SawUnprovedNativeReturnStore && Displacement &&
              Frame.NativeReturnSlots.count(*Displacement);
          discover(State, ReturnValue, FrameRoot);
          return fail(
              SpecializationStatus::UnresolvedControl,
              "native return address is not an exact finite target set");
        }
        if (Displacement)
          Frame.NativeReturnSlots.erase(*Displacement);
        if (KnownUnrootedReturnTarget)
          std::erase_if(LiveNativeCallReturnCells, [&](const auto &Cell) {
            return nativeStackRelativeOffset(Ctx, Cell.Address,
                                             ReturnAddress) == 0;
          });
      }
      // Reaching the untouched entry return slot is an outer exit even when
      // native code has discarded one or more intermediate frames.
    } else if (Instruction.IsNativeCall &&
               Instruction.Origin.Control == LowInstructionControl::None) {
      // The architecture already emitted this call-to-fallthrough push.
      // Validate it through the same owner without adding another push or stack
      // context.
      auto Expanded = expandNativeStackControl(
          Instruction, NdVar::reg(x64::StackPointer, 8),
          NdVar::tmp(NativeCallTargetTemp, 8),
          NativeReturnExpansion::InternalTransfer);
      if (!Expanded)
        return fail(SpecializationStatus::InvalidInput,
                    llvm::toString(Expanded.takeError()));
      Operations = std::move(Expanded->Ops);
    }
    NativeSlice Slice{Instruction.Origin, Draft.Block.Ops.size(), 0};
    std::set<uint64_t> CopiedFrameSlots;
    std::optional<size_t> StringTransferEnd;
    // LowIR temporary offsets are reused by each native instruction. A prior
    // instruction (or a previous loop iteration) cannot define this one's
    // temporary inputs, even if the numeric offset happens to match.
    std::set<uint64_t> DefinedTemporaries;
    const bool FreshChoices =
        Options.UndefinedModel == SpecializationUndefinedModel::FreshScalarV1;
    if (FreshChoices) {
      const auto &Description = Instruction.UndefinedEffects;
      const uint64_t Visits = uint64_t(Operations.size()) + 1;
      const uint64_t Remaining =
          Options.MaxOperations - Result.EvaluatedOperations;
      if (!Visits || Description.Effects.size() >= Remaining / Visits)
        return fail(SpecializationStatus::BudgetExceeded,
                    "architectural-choice audit budget exhausted");
      // Pay the digest and each bounded scan before examining effect payloads.
      Result.EvaluatedOperations += Visits * (Description.Effects.size() + 1);
      // Reuse the architecture owner's exact disabled-CET byte/effect
      // audit. A profile-preserving RDSSP has no new arbitrary production;
      // this does not promote its general missing sidecar to complete.
      const bool PreservingProfile =
          Options.X64CetDisabled &&
          Instruction.ProfileProjection ==
              InterpreterProfileProjection::CetDisabledReadShadowStackV1 &&
          x64::isCetDisabledProjection(Instruction);
      if (Instruction.ProfileProjection != InterpreterProfileProjection::None &&
          !PreservingProfile)
        return fail(
            SpecializationStatus::Unsupported,
            "architectural choices require an audited profile projection");
      // A retained trap is an authenticated unexecuted boundary. Its
      // missing post-trap effects cannot describe executed scalar work.
      if (Description.Coverage != LowUndefinedCoverage::Complete &&
          !RetainedTerminator && !PreservingProfile)
        return fail(SpecializationStatus::Unsupported,
                    "architectural choices require complete undefined effects");
      if (Description.OpCount != Instruction.Ops.size() ||
          Description.OperationDigest !=
              lowUndefinedOperationDigest(Instruction.Ops))
        return fail(SpecializationStatus::InvalidInput,
                    "architectural-choice operation evidence is stale");
      if (!Description.Effects.empty() &&
          (Instruction.Origin.Control != LowInstructionControl::None ||
           Instruction.NativeStackControl !=
               SpecializationNativeStackControl::None ||
           RuntimeRead || ExternalExit))
        return fail(SpecializationStatus::Unsupported,
                    "architectural choices require an ordinary scalar span");
      for (const auto &Effect : Description.Effects) {
        if (UsesReservedTemporary(Effect.Output) ||
            (Effect.When && UsesReservedTemporary(*Effect.When)))
          return fail(SpecializationStatus::InvalidInput,
                      "architectural choice overlaps reserved temporaries");
        if (Effect.AfterOp > Operations.size() ||
            !makeLowArchitecturalValue(Effect, Cursor.Address))
          return fail(SpecializationStatus::Unsupported,
                      "unsupported architectural-choice effect");
      }
    }
    const auto ApplyChoices = [&](uint64_t Completed) {
      if (!FreshChoices)
        return true;
      for (const auto &Effect : Instruction.UndefinedEffects.Effects) {
        if (Effect.AfterOp != Completed)
          continue;
        auto Production = makeLowArchitecturalValue(Effect, Cursor.Address);
        assert(Production && "effects validated before execution");
        for (unsigned J : {1U, 2U}) {
          const auto &Input = Production->Inputs[J];
          if (Input.isTemp())
            for (uint16_t Byte = 0; Byte != Input.Size; ++Byte)
              if (!DefinedTemporaries.count(Input.Offset + Byte))
                return fail(SpecializationStatus::InvalidInput,
                            "architectural choice reads an unbound temporary");
        }
        const auto Old = Exec.operandValue(Production->Inputs[1]);
        const auto Guard = Exec.operandValue(Production->Inputs[2]);
        if (Effect.When && !Effect.When->isConst()) {
          const auto Domain = enumerate(Ctx, Exec.pathPredicate(), {Guard}, 2);
          if (Failed)
            return false;
          if (Domain.Status != FiniteValueStatus::Complete ||
              Domain.Tuples.empty() ||
              std::any_of(Domain.Tuples.begin(), Domain.Tuples.end(),
                          [](const auto &Tuple) {
                            return Tuple.size() != 1 || Tuple.front() > 1;
                          }))
            return fail(SpecializationStatus::Unsupported,
                        "architectural-choice guard is not proved Boolean");
        }
        const unsigned Width = Effect.Output.Size * 8;
        const auto Fresh =
            Ctx.mkFreshVar(Effect.BitCount, "architectural_choice");
        const auto Bits = Ctx.mkShl(Ctx.mkZExtOrTrunc(Fresh, Width),
                                    Ctx.mkConst(Width, Effect.BitOffset));
        const auto Mask = llvm::APInt::getBitsSet(
            Width, Effect.BitOffset, Effect.BitOffset + Effect.BitCount);
        const auto Updated = Ctx.mkOr(Ctx.mkAnd(Old, Ctx.mkConst(~Mask)), Bits);
        State.write(Effect.Output.isReg() ? SymSpace::Register
                                          : SymSpace::Temporary,
                    Effect.Output.Offset,
                    Ctx.mkIte(Ctx.mkNe(Guard, Ctx.mkZero(8)), Updated, Old));
        setUnsafeOrigin(Effect.Output, true, Origins);
        for (uint16_t Byte = 0; Byte != Effect.Output.Size; ++Byte)
          if (Effect.Output.isTemp())
            DefinedTemporaries.insert(Effect.Output.Offset + Byte);
          else
            Origins.UndefinedFlags.erase(Effect.Output.Offset + Byte);
        Draft.Block.Ops.push_back(*Production);
        if (Ctx.numNodes() > Options.MaxSymbolicNodes)
          return fail(SpecializationStatus::BudgetExceeded,
                      "architectural-choice symbolic-node budget exhausted");
      }
      return true;
    };
    if (!ApplyChoices(0))
      return false;
    for (size_t I = 0; I < Operations.size(); ++I) {
      if (++Result.EvaluatedOperations > Options.MaxOperations)
        return fail(SpecializationStatus::BudgetExceeded,
                    "specialization operation budget exhausted");
      if (Ctx.numNodes() > Options.MaxSymbolicNodes)
        return fail(SpecializationStatus::BudgetExceeded,
                    "specialization symbolic-node budget exhausted");
      LowOp Original = Operations[I];
      if (Original.Opcode == NdOp::INTRINSIC || Original.Opcode == NdOp::CALL ||
          Original.Opcode == NdOp::INDIR_CALL)
        LiveNativeCallReturnCells.clear();
      if (ReturningCall && I + 1 == Operations.size()) {
        LiveNativeCallReturnCells.clear();
        if (!lowRawReturningCallShapeIsValid(Original))
          return fail(SpecializationStatus::InvalidInput,
                      "returning-call expansion has a malformed raw event");
        auto Architecture = recoveryArchitecture(Options.Architecture);
        if (!Architecture)
          return fail(SpecializationStatus::InvalidInput,
                      llvm::toString(Architecture.takeError()));
        const auto Policy =
            (*Architecture)->returningCallTransition(*ReturningCall);
        const SymRef ResultSize =
            Policy.ReturnedObject
                ? State.read(Policy.ReturnedObject->Size.isReg()
                                 ? SymSpace::Register
                                 : SymSpace::Temporary,
                             Policy.ReturnedObject->Size.Offset,
                             Policy.ReturnedObject->Size.Size)
                : SymRef();
        std::vector<ReturningCallFrameOutput> Outputs;
        Outputs.reserve(Policy.FrameOutputs.size());
        for (const auto &Output : Policy.FrameOutputs) {
          if (!Output.Bytes ||
              (!Output.CallerStackOffset &&
               (!Output.Pointer.isReg() || Output.Pointer.Size != 8)))
            return fail(SpecializationStatus::InvalidInput,
                        "invalid returning-call frame output location");
          SymRef Pointer;
          if (Output.CallerStackOffset) {
            if (!chargeCallWork(8))
              return false;
            const SymRef ArgumentAddress = Ctx.mkAdd(
                CallerStack, Ctx.mkConst(64, *Output.CallerStackOffset));
            const auto ArgumentOffset =
                frameOffset(Ctx, Exec.pathPredicate(), ArgumentAddress,
                            FrameRoot, FrameOffsetProof::Required);
            if (Failed)
              return false;
            if (!ArgumentOffset) {
              discover(State, ArgumentAddress, FrameRoot,
                       ControlDemand::Memory);
              Refinement.PrecisionFailure = true;
              return fail(SpecializationStatus::Unsupported,
                          "returning-call stack argument requires an exact "
                          "entry-relative address");
            }
            const auto &Bounds = *Options.EntryFrameBounds;
            const int64_t Begin = static_cast<int64_t>(*ArgumentOffset);
            if (Begin < Bounds.Begin || Begin >= Bounds.End ||
                uint64_t{8} >
                    static_cast<uint64_t>(Bounds.End) - *ArgumentOffset ||
                !State.hasMaterializedRegionRange(FrameRoot, *ArgumentOffset,
                                                  8))
              return fail(SpecializationStatus::Unsupported,
                          "returning-call stack argument requires a "
                          "complete current frame pointer word");
            Pointer = State.load(
                Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, *ArgumentOffset)), 8);
          } else {
            Pointer = State.read(SymSpace::Register, Output.Pointer.Offset, 8);
          }
          const auto Offset =
              frameOffset(Ctx, Exec.pathPredicate(), Pointer, FrameRoot,
                          FrameOffsetProof::Required);
          if (Failed)
            return false;
          if (!Offset) {
            discover(State, Pointer, FrameRoot, ControlDemand::Memory);
            Refinement.PrecisionFailure = true;
            return fail(SpecializationStatus::Unsupported,
                        "returning-call frame output requires an exact "
                        "entry-relative pointer");
          }
          const int64_t Begin = static_cast<int64_t>(*Offset);
          const auto &Bounds = *Options.EntryFrameBounds;
          if (Begin < Bounds.Begin || Begin >= Bounds.End ||
              Output.Bytes > static_cast<uint64_t>(Bounds.End) - *Offset)
            return fail(SpecializationStatus::InvalidInput,
                        "returning-call frame output exceeds entry bounds");
          Outputs.push_back({*Offset, Output.Bytes});
        }
        if (!applyReturningCall(State, FrameRoot, CallerStack, PreservedBegin,
                                *ReturningCall, Policy, Outputs, Origins,
                                Frame))
          return false;
        if (!applyReturningResultObject(Exec, State, FrameRoot, ObjectRoots,
                                        *ReturningCall, Policy, ResultSize,
                                        Frame))
          return false;
        Draft.Block.Ops.push_back(Original);
        continue;
      }
      if (Origins.RegistersDefaultUnsafe) {
        if (!chargeCallWork(Original.Output.Size))
          return false;
        for (unsigned J = 0; J < Original.NumInputs; ++J)
          if (!chargeCallWork(Original.Inputs[J].Size))
            return false;
      }
      const bool RuntimeReadOperation = RuntimeRead && I == 0;
      const bool TerminalOperation =
          RetainedTerminator && I + 1 == Operations.size();
      if (!RuntimeReadOperation && !TerminalOperation &&
          !supported(Original, Options))
        return fail(SpecializationStatus::Unsupported,
                    std::string("unsupported specialization operation: ") +
                        ndOpName(Original.Opcode));
      for (unsigned J = 0; J < Original.NumInputs; ++J) {
        const NdVar &Input = Original.Inputs[J];
        if (!Input.isReg())
          continue;
        for (uint16_t B = 0; B < Input.Size; ++B)
          if (Origins.UndefinedFlags.count(Input.Offset + B))
            return fail(SpecializationStatus::Unsupported,
                        "native operation reads an unbound entry flag");
      }
      const auto ReservedTemporary = [&](const NdVar &V) {
        // Original operands were checked before the architecture owner
        // introduced this exact scratch carrier for the physical exit.
        if (ExternalExit && ExternalExit->MachineExit &&
            V == ExternalExit->ExpansionScratch)
          return false;
        if (ExpandedReturn && V == NdVar::tmp(NativeReturnTemp, 8))
          return false;
        if (ExpandedIndirectCall && I >= NativeCallPrefixSize &&
            V == NdVar::tmp(NativeCallTargetTemp, 8))
          return false;
        return UsesReservedTemporary(V);
      };
      if (ReservedTemporary(Original.Output) ||
          std::any_of(Original.Inputs, Original.Inputs + Original.NumInputs,
                      ReservedTemporary))
        return fail(SpecializationStatus::InvalidInput,
                    "native temporary overlaps the reserved dispatch range");
      for (unsigned J = 0; J < Original.NumInputs; ++J) {
        const NdVar &Input = Original.Inputs[J];
        if (!Input.isTemp())
          continue;
        for (uint16_t B = 0; B < Input.Size; ++B)
          if (!DefinedTemporaries.count(Input.Offset + B))
            return fail(SpecializationStatus::Unsupported,
                        "native operation reads an unbound temporary");
      }
      if (const auto Shape = detail::stringTransferShape(Original)) {
        const auto NominateCountPartition = [&](SymRef Value) {
          const auto &Count = Original.Inputs[Shape->CountInput];
          const auto Point = std::make_pair(Cursor.Address, Cursor.Mode);
          if (!Options.DiscoverControlState || ReplayingDemands ||
              !Count.isReg() || Cursor == Entry ||
              Refinement.RegisterPartitions.count(Point))
            return false;
          // The dispatch reads the physical register before this instruction.
          // Reject a prefix or choice that has already changed that value.
          const auto Overlaps = [&](const NdVar &Output) {
            return Output.isReg() && Output.Size &&
                   (Output.Offset <= Count.Offset
                        ? Count.Offset - Output.Offset < Output.Size
                        : Output.Offset - Count.Offset < Count.Size);
          };
          const uint64_t Work = I + Instruction.UndefinedEffects.Effects.size();
          if (Work > Options.MaxOperations - Result.EvaluatedOperations) {
            fail(SpecializationStatus::BudgetExceeded,
                 "repeated count nomination budget exhausted");
            return false;
          }
          Result.EvaluatedOperations += Work;
          for (size_t J = 0; J < I; ++J)
            if (Overlaps(Operations[J].Output))
              return false;
          for (const auto &Effect : Instruction.UndefinedEffects.Effects)
            if (FreshChoices && Effect.AfterOp <= I && Overlaps(Effect.Output))
              return false;
          if (detail::hasUnconstrainedProjectionInput(
                  Ctx, Exec.pathPredicate(), Value, Options.MaxControlTuples,
                  Options.MaxSymbolicNodes))
            return false;
          const auto Domain = enumerate(Ctx, Exec.pathPredicate(), {Value},
                                        Options.MaxControlTuples);
          if (Failed || Domain.Status != FiniteValueStatus::Complete ||
              Domain.Tuples.size() < 2)
            return false;
          // This is a location nomination, not an entry value. Every fresh
          // predecessor must prove its complete domain and emit live guards.
          Refinement.RegisterPartitions.emplace(
              Point, SymRegisterRange{Count.Offset, Count.Size});
          Refinement.Registers.push_back({Count.Offset, Count.Size});
          Refinement.PendingContextRegisters.push_back(
              {Count.Offset, Count.Size});
          return true;
        };
        const auto Singleton = [&](SymRef Value) -> std::optional<uint64_t> {
          if (const auto Constant = Ctx.asConst(Value))
            return Constant->getZExtValue();
          const auto Domain = enumerate(Ctx, Exec.pathPredicate(), {Value}, 1);
          if (Failed)
            return std::nullopt;
          if (Domain.Status == FiniteValueStatus::Unknown) {
            fail(SpecializationStatus::BudgetExceeded,
                 "repeated memory transfer value proof exceeded its budget");
            return std::nullopt;
          }
          if (Domain.Status != FiniteValueStatus::Complete ||
              Domain.Tuples.size() != 1) {
            const bool Partitioned = NominateCountPartition(Value);
            if (Failed)
              return std::nullopt;
            if (!Partitioned)
              discover(State, Value, FrameRoot, ControlDemand::Memory);
            Refinement.PrecisionFailure = true;
            RuntimeValidityFailure = true;
            fail(SpecializationStatus::Unsupported,
                 "repeated memory transfer requires a proved count");
            return std::nullopt;
          }
          return Domain.Tuples.front().front();
        };
        const auto Count =
            Singleton(Exec.operandValue(Original.Inputs[Shape->CountInput]));
        if (!Count)
          return false;
        std::optional<bool> Backward = false;
        if (*Count) {
          auto Direction = Exec.operandValue(Original.Inputs[4]);
          if (Shape->CompleteState)
            Direction = Ctx.mkAnd(Direction,
                                  Ctx.mkConst(32, 1u << X86RepDirectionShift));
          const auto Constant = Ctx.asConst(
              Ctx.mkNe(Direction, Ctx.mkZero(Original.Inputs[4].Size * 8)));
          Backward = Constant ? std::optional<bool>(!Constant->isZero())
                              : std::nullopt;
        }
        // The lowering scans the entire current instruction for disjoint
        // scratch space. Charge that work even for a zero-length transfer.
        if (Operations.size() >
            Options.MaxOperations - Result.EvaluatedOperations)
          return fail(SpecializationStatus::BudgetExceeded,
                      "repeated memory transfer scratch scan budget exhausted");
        Result.EvaluatedOperations += Operations.size();
        // The current operation is already charged. Its first scalar
        // replacement uses that charge, and all others pass through this loop.
        uint64_t Remaining =
            Options.MaxOperations - Result.EvaluatedOperations + 1;
        const bool RuntimeDirection = !Backward && *Count;
        const uint64_t PerElement = Shape->elementOperations(RuntimeDirection);
        const uint64_t Completion =
            Shape->fixedOperations(*Count, RuntimeDirection);
        if (Remaining < Completion ||
            *Count > (Remaining - Completion) / PerElement)
          return fail(SpecializationStatus::BudgetExceeded,
                      "repeated memory transfer exceeds operation budget");
        if (FrameRoot && Backward && !Shape->Fill && *Count &&
            *Count <=
                std::numeric_limits<uint64_t>::max() / Shape->ElementBytes) {
          const auto Source =
              frameOffset(Ctx, Exec.pathPredicate(),
                          Exec.operandValue(Original.Inputs[1]), FrameRoot);
          const auto Destination =
              frameOffset(Ctx, Exec.pathPredicate(),
                          Exec.operandValue(Original.Inputs[2]), FrameRoot);
          if (Failed)
            return false;
          if (Source && Destination) {
            const uint64_t Bytes = *Count * Shape->ElementBytes;
            const uint64_t Back = *Backward ? Bytes - Shape->ElementBytes : 0;
            for (const auto &[Offset, Value] : Frame.AffineValues) {
              if (++Result.EvaluatedOperations > Options.MaxOperations)
                return fail(SpecializationStatus::BudgetExceeded,
                            "copied frame-slot discovery budget exhausted");
              const uint64_t Relative = Offset - (*Source - Back);
              if (Relative < Bytes && Bytes - Relative >= 8)
                CopiedFrameSlots.insert(*Destination - Back + Relative);
            }
          }
        }
        Remaining = Options.MaxOperations - Result.EvaluatedOperations + 1;
        Remaining = std::min<uint64_t>(Remaining, Operations.max_size() -
                                                      (Operations.size() - 1));
        if (Remaining < Completion ||
            *Count > (Remaining - Completion) / PerElement)
          return fail(SpecializationStatus::BudgetExceeded,
                      "repeated memory transfer exceeds operation budget");
        auto Expanded = detail::lowerStringTransfer(
            Original, *Count, Backward, Operations, DispatchTemp, Remaining);
        if (!Expanded)
          return fail(SpecializationStatus::InvalidInput,
                      llvm::toString(Expanded.takeError()));
        Operations.erase(Operations.begin() + I);
        Operations.insert(Operations.begin() + I, Expanded->begin(),
                          Expanded->end());
        StringTransferEnd = I + Expanded->size() - 1;
        Original = Operations[I];
      }
      LowOp Residual = Original;
      if (Original.Opcode == NdOp::INTRINSIC)
        if (const auto Store = retainedStoreEvaluation(Original, Options))
          Original = *Store;
      LowOp Evaluated = Original;
      const bool RuntimeMemory =
          Original.MemoryAddressSpace != NdMemoryAddressSpace::Default;
      const auto PriorityOperation = detail::taskPriorityOperation(Original);
      const bool RuntimeControl =
          supportsRuntimeControlOperation(Original, Options);
      const bool EnvironmentRead =
          (RuntimeMemory && Original.Opcode == NdOp::LOAD) ||
          PriorityOperation == detail::X64TaskPriorityOperation::Read ||
          RuntimeControl;
      const bool CompareExchange = Original.Opcode == NdOp::ATOMIC_CMPXCHG;
      const bool AtomicAdd = Original.Opcode == NdOp::ATOMIC_ADD;
      const bool AtomicWrite =
          CompareExchange || AtomicAdd || Original.Opcode == NdOp::ATOMIC_XCHG;
      // An offset's provenance says nothing about the value read through an
      // arbitrary base. Keep that value unsafe through copies and frame spills.
      bool OutputUnsafe = EnvironmentRead || AtomicWrite;
      bool ExactFrameAddress = false;
      SymRef FiniteFrameReadValue;
      bool StoreWithinEntryFrame = false;
      bool ProvedFrameSeparation = false;
      std::optional<size_t> ProvedReturnedObjectWrite;
      std::optional<SymStorePreservation> StorePreservation;
      llvm::SmallVector<SymStorePreservationRange, 4> ProvedStoreRanges;
      llvm::SmallVector<SymStorePreservationRegion, 4> ProvedAbsoluteRanges;
      llvm::SmallVector<SymStorePreservationRegion, 4> ConditionalFrameStores;
      for (unsigned J = 0; J < Original.NumInputs; ++J)
        OutputUnsafe |= unsafeOrigin(Original.Inputs[J], Origins);
      if (!LiveNativeCallReturnCells.empty() &&
          (Original.Opcode == NdOp::STORE || AtomicWrite)) {
        const auto Memory = lowMemoryOperands(Original);
        const auto Address = Exec.memoryAddressValue(Original);
        if (RuntimeMemory || Ctx.width(Address) != 64) {
          LiveNativeCallReturnCells.clear();
        } else {
          for (auto It = LiveNativeCallReturnCells.begin();
               It != LiveNativeCallReturnCells.end();) {
            if (Result.EvaluatedOperations >= Options.MaxOperations)
              return fail(SpecializationStatus::BudgetExceeded,
                          "native call-return separation budget exhausted");
            ++Result.EvaluatedOperations;
            if (const auto Delta =
                    nativeStackRelativeOffset(Ctx, Address, It->Address)) {
              // The common symbolic base cancels modulo the address width.
              // This also covers byte ranges that straddle address zero.
              if (*Delta >= 8 && uint64_t{0} - *Delta >= Memory.AccessSize) {
                ++It;
                continue;
              }
              It = LiveNativeCallReturnCells.erase(It);
              continue;
            }
            const auto Overlap = memoryExtentsOverlap(
                Ctx, Address, Memory.AccessSize, It->Address, 8);
            if (Ctx.numNodes() > Options.MaxSymbolicNodes)
              return fail(SpecializationStatus::BudgetExceeded,
                          "native call-return separation node budget "
                          "exhausted");
            const auto Domain =
                enumerate(Ctx, Exec.pathPredicate(), {Overlap}, 1);
            if (Failed)
              return false;
            if (Domain.Status == FiniteValueStatus::Complete &&
                Domain.Tuples == std::vector<std::vector<uint64_t>>{{0}})
              ++It;
            else
              It = LiveNativeCallReturnCells.erase(It);
          }
        }
      }
      if (FrameRoot && (!RuntimeMemory || Original.Opcode == NdOp::STORE) &&
          (Original.Opcode == NdOp::LOAD || Original.Opcode == NdOp::STORE ||
           AtomicWrite)) {
        const auto Memory = lowMemoryOperands(Original);
        // An offset behind a runtime base is not a frame address, even when
        // the offset itself contains the frame root. Separation checks below
        // use the executed full address; ordinary unknown writes invalidate
        // every unproved frame fact.
        bool RootDependent = false;
        const auto Displacement =
            RuntimeMemory
                ? std::nullopt
                : frameOffset(Ctx, Exec.pathPredicate(),
                              Exec.operandValue(*Memory.Address), FrameRoot,
                              FrameOffsetProof::Required, &RootDependent);
        if (Failed)
          return false;
        if (Displacement) {
          ExactFrameAddress = true;
          if (Options.ProveStoreFrameSeparation &&
              (Original.Opcode == NdOp::STORE || AtomicWrite)) {
            if (Result.EvaluatedOperations >= Options.MaxOperations)
              return fail(SpecializationStatus::BudgetExceeded,
                          "frame write containment budget exhausted");
            ++Result.EvaluatedOperations;
            const auto &Bounds = *Options.EntryFrameBounds;
            const auto Begin = static_cast<int64_t>(*Displacement);
            StoreWithinEntryFrame =
                Begin >= Bounds.Begin && Begin < Bounds.End &&
                Memory.AccessSize <= static_cast<uint64_t>(Bounds.End) -
                                         static_cast<uint64_t>(Begin);
          }
          State.write(SymSpace::Temporary, FrameAddressTemp,
                      Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, *Displacement)));
          Evaluated.Inputs[Memory.Address - Original.Inputs] =
              NdVar::tmp(FrameAddressTemp, 8);
        }
        if (Original.Opcode == NdOp::LOAD || AtomicWrite) {
          // Each atomic returns the pre-write memory value. Capture its
          // origin before the write changes frame-byte metadata.
          OutputUnsafe = true;
          if (Displacement) {
            OutputUnsafe = false;
            for (unsigned B = 0; B < Memory.AccessSize; ++B)
              OutputUnsafe |=
                  !Origins.ExternalFrameBytes.count(*Displacement + B);
          } else if (Original.Opcode == NdOp::LOAD && !RuntimeMemory &&
                     RootDependent) {
            const auto Offset =
                Ctx.mkSub(Exec.operandValue(*Memory.Address), FrameRoot);
            // A symbolic index is not a distinct memory region. Reuse the
            // current frame bytes only after proving the entire offset set.
            // The original runtime LOAD remains in the residual; unknown
            // bytes and mixed pointer origins stay unknown or unsafe.
            if (!detail::hasUnconstrainedProjectionInput(
                    Ctx, Exec.pathPredicate(), Offset, Options.MaxControlTuples,
                    Options.MaxSymbolicNodes)) {
              const auto UsefulRead = [&](llvm::ArrayRef<uint64_t> Tuple) {
                if (Memory.AccessSize >
                    Options.MaxOperations - Result.EvaluatedOperations)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "indexed frame read inspection budget exhausted");
                Result.EvaluatedOperations += Memory.AccessSize;
                const auto At = Tuple.front();
                if (State.hasMaterializedRegionRange(FrameRoot, At,
                                                     Memory.AccessSize))
                  return true;
                // Stop at the first candidate with neither a complete
                // current value nor complete external provenance. Enumerating
                // a large uninitialized array cannot improve this load. This
                // abandons the whole proof; it never filters an address out.
                for (unsigned B = 0; B < Memory.AccessSize; ++B)
                  if (!Origins.ExternalFrameBytes.count(At + B))
                    return false;
                return true;
              };
              const auto Domain =
                  enumerate(Ctx, Exec.pathPredicate(), {Offset},
                            Options.MaxControlTuples, UsefulRead);
              if (Failed)
                return false;
              if (Domain.Status == FiniteValueStatus::Complete &&
                  !Domain.Tuples.empty()) {
                OutputUnsafe = false;
                for (const auto &Tuple : Domain.Tuples) {
                  if (Memory.AccessSize >
                      Options.MaxOperations - Result.EvaluatedOperations)
                    return fail(SpecializationStatus::BudgetExceeded,
                                "indexed frame read byte budget exhausted");
                  Result.EvaluatedOperations += Memory.AccessSize;
                  const auto At = Tuple.front();
                  for (unsigned B = 0; B < Memory.AccessSize; ++B)
                    OutputUnsafe |= !Origins.ExternalFrameBytes.count(At + B);
                  const auto Value =
                      State.load(Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, At)),
                                 Memory.AccessSize);
                  FiniteFrameReadValue =
                      FiniteFrameReadValue
                          ? Ctx.mkIte(Ctx.mkEq(Offset, Ctx.mkConst(64, At)),
                                      Value, FiniteFrameReadValue)
                          : Value;
                  if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                    return fail(SpecializationStatus::BudgetExceeded,
                                "indexed frame read symbolic-node budget "
                                "exhausted");
                }
              }
            }
          }
        }
        if (Original.Opcode == NdOp::STORE || AtomicWrite) {
          if (!Displacement && !RuntimeMemory &&
              Options.ExternalStoresDisjointEntryFrame &&
              !unsafeOrigin(*Memory.Address, Origins)) {
            const auto &Bounds = *Options.EntryFrameBounds;
            StorePreservation =
                SymStorePreservation{FrameRoot, Bounds.Begin, Bounds.End};
          }
          if (!Displacement && !StorePreservation &&
              Options.ProveStoreFrameSeparation) {
            const auto &Bounds = *Options.EntryFrameBounds;
            const auto Address = Exec.memoryAddressValue(Original);
            if (Ctx.width(Address) == 64) {
              if (Result.EvaluatedOperations >= Options.MaxOperations)
                return fail(SpecializationStatus::BudgetExceeded,
                            "frame separation predicate budget exhausted");
              ++Result.EvaluatedOperations;
              const auto First = Ctx.mkAdd(
                  FrameRoot,
                  Ctx.mkConst(64, static_cast<uint64_t>(Bounds.Begin)));
              const auto Bytes = static_cast<uint64_t>(Bounds.End) -
                                 static_cast<uint64_t>(Bounds.Begin);
              SymRef Distance;
              // A joined register can retain a proved object-relative range
              // after its exact displacement is lost. Reuse that range only
              // when the executed address differs from the entry value by an
              // exact nonnegative constant and the same object root is live.
              if (!ObjectSeeds.empty()) {
                const size_t ReturnBegin =
                    Options.EntryFrameExcludedObjects.size() +
                    Options.EntryFrameLoadedObjects.size();
                for (const auto &[Register, Range] :
                     Draft.Incoming.ObjectRegisterRanges) {
                  if (!chargeObjectWork(1))
                    return false;
                  if (Range.RootIndex < ReturnBegin ||
                      Range.RootIndex >= ObjectRoots.size())
                    continue;
                  const size_t Index = Range.RootIndex - ReturnBegin;
                  const auto Size = Frame.ReturnedObjectSizes.find(Index);
                  const auto Seed = ObjectSeeds.find(Register);
                  if (Size == Frame.ReturnedObjectSizes.end() ||
                      Seed == ObjectSeeds.end() ||
                      Seed->second.Root != ObjectRoots[Range.RootIndex] ||
                      Memory.AccessSize > Size->second ||
                      Range.Minimum > Range.Maximum ||
                      Range.Maximum > Size->second - Memory.AccessSize)
                    continue;
                  const auto Delta =
                      constantDifference(Ctx, Address, Seed->second.Value);
                  if (!Delta ||
                      *Delta > Size->second - Memory.AccessSize - Range.Maximum)
                    continue;
                  const auto Known = Frame.ReturnedObjectNonNull.find(Index);
                  const bool Nonnull =
                      Known != Frame.ReturnedObjectNonNull.end() &&
                      Known->second;
                  bool NullCaseDisjoint = Nonnull;
                  if (!NullCaseDisjoint) {
                    if (!chargeObjectWork(Bounds.ExcludedAddressRanges.size()))
                      return false;
                    NullCaseDisjoint =
                        llvm::any_of(Bounds.ExcludedAddressRanges,
                                     [&](const auto &Excluded) {
                                       return Excluded.Begin == 0 &&
                                              Excluded.End >= Size->second;
                                     });
                  }
                  if (!NullCaseDisjoint)
                    continue;
                  StorePreservation =
                      SymStorePreservation{FrameRoot, Bounds.Begin, Bounds.End};
                  ProvedFrameSeparation = true;
                  if (Nonnull)
                    ProvedReturnedObjectWrite = Index;
                  break;
                }
              }
              std::optional<EntryPointer> Object;
              if (!StorePreservation)
                Object = objectPointer(Ctx, Address, ObjectRoots);
              if (Failed)
                return false;
              if (Object) {
                const size_t ReturnBegin =
                    Options.EntryFrameExcludedObjects.size() +
                    Options.EntryFrameLoadedObjects.size();
                if (Object->Root > ReturnBegin) {
                  const auto At = Frame.ReturnedObjectSizes.find(
                      Object->Root - ReturnBegin - 1);
                  if (At != Frame.ReturnedObjectSizes.end() &&
                      Object->Offset < At->second &&
                      Memory.AccessSize <= At->second - Object->Offset) {
                    // A complete write inside a proved nonnull object's
                    // declared extent misses the disjoint entry frame.
                    if (!chargeObjectWork(1))
                      return false;
                    const size_t Index = Object->Root - ReturnBegin - 1;
                    const SymRef Root = ObjectRoots[Object->Root - 1];
                    const auto Known = Frame.ReturnedObjectNonNull.find(Index);
                    bool Nonnull = Known != Frame.ReturnedObjectNonNull.end() &&
                                   Known->second;
                    if (!Nonnull && Ctx.isVar(Root))
                      Nonnull = ProvedNonnullObjectRoots.count(Ctx.varId(Root));
                    if (!Nonnull) {
                      const auto IsNull = Ctx.mkEq(Root, Ctx.mkConst(64, 0));
                      if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                        return fail(SpecializationStatus::BudgetExceeded,
                                    "returned object separation node budget "
                                    "exhausted");
                      const auto Proof =
                          enumerate(Ctx, Exec.pathPredicate(), {IsNull}, 1);
                      if (Failed)
                        return false;
                      Nonnull = Proof.Status == FiniteValueStatus::Complete &&
                                Proof.Tuples ==
                                    std::vector<std::vector<uint64_t>>{{0}};
                      if (Nonnull && Ctx.isVar(Root))
                        ProvedNonnullObjectRoots.insert(Ctx.varId(Root));
                    }
                    if (Nonnull) {
                      StorePreservation = SymStorePreservation{
                          FrameRoot, Bounds.Begin, Bounds.End};
                      ProvedFrameSeparation = true;
                      ProvedReturnedObjectWrite = Index;
                    }
                  }
                }
              }
              if (!StorePreservation) {
                const size_t ReturnBegin =
                    Options.EntryFrameExcludedObjects.size() +
                    Options.EntryFrameLoadedObjects.size();
                for (const auto &[Index, ObjectBytes] :
                     Frame.ReturnedObjectSizes) {
                  if (!chargeObjectWork(1))
                    return false;
                  if (Memory.AccessSize > ObjectBytes ||
                      ReturnBegin + Index >= ObjectRoots.size())
                    continue;
                  const SymRef Root = ObjectRoots[ReturnBegin + Index];
                  if (!Ctx.isVar(Root) ||
                      !Ctx.containsVariable(Address, Ctx.varId(Root)))
                    continue;
                  // Relative containment is valid for a symbolic offset too.
                  // The declared object is nonwrapping, so a modular distance
                  // no greater than size minus access denotes a complete
                  // in-object write on every nonnull execution.
                  const SymRef Offset = Ctx.mkSub(Address, Root);
                  const SymRef InObject = Ctx.mkUle(
                      Offset, Ctx.mkConst(64, ObjectBytes - Memory.AccessSize));
                  if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                    return fail(SpecializationStatus::BudgetExceeded,
                                "returned object containment node budget "
                                "exhausted");
                  const auto Containment =
                      enumerate(Ctx, Exec.pathPredicate(), {InObject}, 1);
                  if (Failed)
                    return false;
                  if (Containment.Status != FiniteValueStatus::Complete ||
                      Containment.Tuples !=
                          std::vector<std::vector<uint64_t>>{{1}})
                    continue;
                  // A null result has no object. Its contained write lies in
                  // [0, ObjectBytes), so only an explicit exclusion of that
                  // entire low range can establish frame separation without
                  // a nonnull proof.
                  if (!chargeObjectWork(Bounds.ExcludedAddressRanges.size()))
                    return false;
                  bool NullCaseDisjoint = llvm::any_of(
                      Bounds.ExcludedAddressRanges, [&](const auto &Range) {
                        return Range.Begin == 0 && Range.End >= ObjectBytes;
                      });
                  bool Nonnull = false;
                  if (!NullCaseDisjoint) {
                    const auto Known = Frame.ReturnedObjectNonNull.find(Index);
                    Nonnull = Known != Frame.ReturnedObjectNonNull.end() &&
                              Known->second;
                    NullCaseDisjoint = Nonnull;
                  }
                  if (!NullCaseDisjoint) {
                    const SymRef IsNull = Ctx.mkEq(Root, Ctx.mkConst(64, 0));
                    if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                      return fail(SpecializationStatus::BudgetExceeded,
                                  "returned object nullness node budget "
                                  "exhausted");
                    const auto Nullness =
                        enumerate(Ctx, Exec.pathPredicate(), {IsNull}, 1);
                    if (Failed)
                      return false;
                    Nonnull = Nullness.Status == FiniteValueStatus::Complete &&
                              Nullness.Tuples ==
                                  std::vector<std::vector<uint64_t>>{{0}};
                    NullCaseDisjoint = Nonnull;
                  }
                  if (!NullCaseDisjoint)
                    continue;
                  StorePreservation =
                      SymStorePreservation{FrameRoot, Bounds.Begin, Bounds.End};
                  ProvedFrameSeparation = true;
                  if (Nonnull)
                    ProvedReturnedObjectWrite = Index;
                  break;
                }
              }
              if (!StorePreservation) {
                if (Object)
                  Distance = Ctx.mkAdd(
                      Ctx.mkSub(ObjectRoots[Object->Root - 1], FrameRoot),
                      Ctx.mkConst(64, Object->Offset -
                                          static_cast<uint64_t>(Bounds.Begin)));
                const auto Overlap = memoryExtentsOverlap(
                    Ctx, Address, Memory.AccessSize, First, Bytes, Distance);
                if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "frame separation node budget exhausted");
                const auto Domain =
                    enumerate(Ctx, Exec.pathPredicate(), {Overlap}, 1);
                if (Failed)
                  return false;
                if (Domain.Status == FiniteValueStatus::Unknown)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "frame separation proof exceeded its budget");
                if (Domain.Status == FiniteValueStatus::Complete &&
                    Domain.Tuples == std::vector<std::vector<uint64_t>>{{0}}) {
                  StorePreservation =
                      SymStorePreservation{FrameRoot, Bounds.Begin, Bounds.End};
                  ProvedFrameSeparation = true;
                }
              }
            }
          }
          if (!Displacement && !StorePreservation &&
              Options.ProveStoreReturnSlotSeparation &&
              (Options.RequireRestoredFrameAtReturn ||
               !Options.X64MachineExits.empty()) &&
              Options.FrameBaseRegister->Offset == x64::StackPointer &&
              !Frame.NativeReturnSlots.empty()) {
            const auto Address = Exec.memoryAddressValue(Original);
            // The preservation owner requires the executed address itself to
            // have this width. Narrow stores keep ordinary havoc; extending
            // only the proof expression would not change that owner contract.
            if (Ctx.width(Address) == 64) {
              for (uint64_t Slot : Frame.NativeReturnSlots) {
                if (Result.EvaluatedOperations >= Options.MaxOperations)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "native return-cell traversal budget exhausted");
                ++Result.EvaluatedOperations;
                const int64_t Begin = static_cast<int64_t>(Slot);
                // A region has no implicit outer return word. A physical
                // internal CALL may therefore legitimately occupy offset zero.
                if ((!Slot && Options.X64MachineExits.empty()) ||
                    Begin > std::numeric_limits<int64_t>::max() - 8)
                  continue;
                bool RangeMissesCell = false;
                if (FrameRangeSeeds)
                  for (const auto &[Register, Range] :
                       Draft.Incoming.FrameRegisterRanges) {
                    if (Result.EvaluatedOperations >= Options.MaxOperations)
                      return fail(SpecializationStatus::BudgetExceeded,
                                  "native return-cell range budget exhausted");
                    ++Result.EvaluatedOperations;
                    const auto Seed = FrameRangeSeeds->find(Register);
                    if (Seed == FrameRangeSeeds->end())
                      continue;
                    const auto Delta =
                        constantDifference(Ctx, Address, Seed->second);
                    if (Delta && frameRangeMissesCell(
                                     Range, *Delta, Memory.AccessSize, Slot)) {
                      RangeMissesCell = true;
                      break;
                    }
                  }
                if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "native return-cell range node budget exhausted");
                if (RangeMissesCell) {
                  if (!StorePreservation)
                    StorePreservation =
                        SymStorePreservation{FrameRoot, Begin, Begin + 8};
                  else
                    ProvedStoreRanges.push_back({Begin, Begin + 8});
                  continue;
                }
                const auto Cell = Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, Slot));
                const auto Overlap = memoryExtentsOverlap(
                    Ctx, Address, Memory.AccessSize, Cell, 8);
                if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                  return fail(
                      SpecializationStatus::BudgetExceeded,
                      "native return-cell separation node budget exhausted");
                const auto Domain =
                    enumerate(Ctx, Exec.pathPredicate(), {Overlap}, 1);
                if (Failed)
                  return false;
                if (Domain.Status == FiniteValueStatus::Unknown)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "native return-cell separation proof exceeded "
                              "its budget");
                if (Domain.Status != FiniteValueStatus::Complete ||
                    Domain.Tuples != std::vector<std::vector<uint64_t>>{{0}})
                  continue;
                if (!StorePreservation)
                  StorePreservation =
                      SymStorePreservation{FrameRoot, Begin, Begin + 8};
                else
                  ProvedStoreRanges.push_back({Begin, Begin + 8});
              }
              if (StorePreservation)
                StorePreservation->AdditionalRanges = ProvedStoreRanges;
            }
          }
          const auto PreservationMetadataWork = [&]() {
            const uint64_t Work = 1 + ProvedStoreRanges.size();
            if (Work > Options.MaxOperations - Result.EvaluatedOperations)
              return false;
            Result.EvaluatedOperations += Work;
            return true;
          };
          const auto InPreservedFrame = [&](uint64_t Offset, unsigned Bytes) {
            if (!StorePreservation)
              return false;
            const auto Contains = [&](int64_t First, int64_t End) {
              const uint64_t Begin = static_cast<uint64_t>(First);
              const uint64_t Size = static_cast<uint64_t>(End) - Begin;
              return Bytes <= Size && Offset - Begin <= Size - Bytes;
            };
            if (Contains(StorePreservation->Begin, StorePreservation->End))
              return true;
            return llvm::any_of(ProvedStoreRanges, [&](const auto &Range) {
              return Contains(Range.Begin, Range.End);
            });
          };
          // Preserve a current saved entry pointer only after proving that
          // this write misses its complete physical cell. This carries no
          // new alias premise; an overlapping or unknown
          // footprint still drops the saved relation below.
          if (!Displacement && Options.ProveStoreReturnSlotSeparation &&
              !Frame.AffineValues.empty()) {
            const auto Address = Exec.memoryAddressValue(Original);
            if (Ctx.width(Address) == 64) {
              for (const auto &[Slot, Value] : Frame.AffineValues) {
                if (!PreservationMetadataWork())
                  return fail(SpecializationStatus::BudgetExceeded,
                              "saved frame-address traversal budget exhausted");
                const int64_t Begin = static_cast<int64_t>(Slot);
                if (Begin > std::numeric_limits<int64_t>::max() - 8 ||
                    InPreservedFrame(Slot, 8))
                  continue;
                const auto Cell = Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, Slot));
                const auto Overlap = memoryExtentsOverlap(
                    Ctx, Address, Memory.AccessSize, Cell, 8);
                if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                  return fail(
                      SpecializationStatus::BudgetExceeded,
                      "saved frame-address separation node budget exhausted");
                const auto Domain =
                    enumerate(Ctx, Exec.pathPredicate(), {Overlap}, 1);
                if (Failed)
                  return false;
                if (Domain.Status == FiniteValueStatus::Unknown)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "saved frame-address separation proof exceeded "
                              "its budget");
                if (Domain.Status != FiniteValueStatus::Complete ||
                    Domain.Tuples != std::vector<std::vector<uint64_t>>{{0}}) {
                  // A possible alias cannot preserve the pointer relation.
                  // Its current bytes can still carry the exact conditional
                  // write effect when another region has a proved
                  // preservation contract for this same STORE.
                  if (Original.Opcode == NdOp::STORE &&
                      State.hasMaterializedRegionRange(FrameRoot, Slot, 8))
                    ConditionalFrameStores.push_back(
                        {FrameRoot, Begin, Begin + 8});
                  continue;
                }
                if (!StorePreservation)
                  StorePreservation =
                      SymStorePreservation{FrameRoot, Begin, Begin + 8};
                else
                  ProvedStoreRanges.push_back({Begin, Begin + 8});
              }
              if (StorePreservation)
                StorePreservation->AdditionalRanges = ProvedStoreRanges;
            }
          }
          // Current scalar values need the same physical protection as saved
          // frame addresses. The projection exports extents only: no new load,
          // value identity, object boundary or separation premise is created.
          if (!Displacement && Options.ProveStoreReturnSlotSeparation) {
            const auto Address = Exec.memoryAddressValue(Original);
            if (Ctx.width(Address) == 64) {
              uint64_t RemainingWork =
                  Options.MaxOperations - Result.EvaluatedOperations;
              const auto Ranges =
                  State.materializedRegionRanges(FrameRoot, RemainingWork);
              Result.EvaluatedOperations =
                  Options.MaxOperations - RemainingWork;
              if (!Ranges)
                return fail(SpecializationStatus::BudgetExceeded,
                            "materialized frame projection budget exhausted");
              for (const auto &Range : *Ranges) {
                uint64_t Offset = Range.Offset;
                uint64_t RemainingBytes = Range.Bytes;
                while (RemainingBytes) {
                  const unsigned Bytes = std::min<uint64_t>(RemainingBytes, 8);
                  const uint64_t Slot = Offset;
                  Offset += Bytes;
                  RemainingBytes -= Bytes;
                  if (!PreservationMetadataWork())
                    return fail(
                        SpecializationStatus::BudgetExceeded,
                        "materialized frame traversal budget exhausted");
                  const int64_t Begin = static_cast<int64_t>(Slot);
                  if (Begin > std::numeric_limits<int64_t>::max() - Bytes ||
                      InPreservedFrame(Slot, Bytes))
                    continue;
                  const auto Cell = Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, Slot));
                  const auto Overlap = memoryExtentsOverlap(
                      Ctx, Address, Memory.AccessSize, Cell, Bytes);
                  if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                    return fail(
                        SpecializationStatus::BudgetExceeded,
                        "materialized frame separation node budget exhausted");
                  const auto Domain =
                      enumerate(Ctx, Exec.pathPredicate(), {Overlap}, 1);
                  if (Failed)
                    return false;
                  // This byte is only an optional preservation candidate.
                  // An incomplete local proof leaves it to ordinary alias
                  // invalidation; demanded return-slot checks still run below.
                  if (Domain.Status != FiniteValueStatus::Complete ||
                      Domain.Tuples != std::vector<std::vector<uint64_t>>{{0}})
                    continue;
                  if (!StorePreservation)
                    StorePreservation = SymStorePreservation{
                        FrameRoot, Begin, Begin + static_cast<int64_t>(Bytes)};
                  else if (StorePreservation->End == Begin)
                    StorePreservation->End += Bytes;
                  else if (!ProvedStoreRanges.empty() &&
                           ProvedStoreRanges.back().End == Begin)
                    ProvedStoreRanges.back().End += Bytes;
                  else
                    ProvedStoreRanges.push_back(
                        {Begin, Begin + static_cast<int64_t>(Bytes)});
                }
              }
              if (StorePreservation)
                StorePreservation->AdditionalRanges = ProvedStoreRanges;
            }
          }
          // A potentially aliasing write can erase the value of a live native
          // return word before a later RET demands it. Retain the address's
          // dependency locations while they are still available; the fresh
          // refinement attempt must prove every separation again. No value or
          // nonalias fact is imported from this failed preservation attempt.
          if (!Displacement && !ReplayingDemands &&
              Options.DiscoverControlState &&
              Options.ProveStoreReturnSlotSeparation) {
            for (uint64_t Slot : Frame.NativeReturnSlots) {
              if (!PreservationMetadataWork())
                return fail(SpecializationStatus::BudgetExceeded,
                            "native return-cell dependency budget exhausted");
              if (!InPreservedFrame(Slot, 8)) {
                SawUnprovedNativeReturnStore = true;
                SawUnprovedNativeReturnStoreInNode = true;
                discover(State, Exec.memoryAddressValue(Original), FrameRoot,
                         ControlDemand::Memory, /*SeparateContexts=*/true);
                break;
              }
            }
          }
          if (Displacement) {
            for (auto It = Frame.AffineValues.begin();
                 It != Frame.AffineValues.end();) {
              bool Overlaps = false;
              for (unsigned B = 0; B < Memory.AccessSize; ++B)
                Overlaps |= *Displacement + B - It->first < 8;
              if (Overlaps)
                It = Frame.AffineValues.erase(It);
              else
                ++It;
            }
            if (Memory.AccessSize == 8 && !AtomicWrite) {
              // A complete saved root may later restore stack or control
              // state. Prove its displacement before projection even when its
              // expression has no alignment-shaped mask.
              if (const auto Value = storedPointer(
                      Ctx, Exec.pathPredicate(),
                      Exec.operandValue(*Memory.StoredValue), FrameRoot,
                      ObjectRoots, FrameOffsetProof::Demanded)) {
                Frame.AffineValues[*Displacement] = *Value;
                State.write(
                    SymSpace::Temporary, FrameValueTemp,
                    entryPointerValue(Ctx, FrameRoot, ObjectRoots, *Value));
                Evaluated.Inputs[Memory.StoredValue - Original.Inputs] =
                    NdVar::tmp(FrameValueTemp, 8);
              }
              if (Failed)
                return false;
            }
          } else if (!StorePreservation) {
            Frame.AffineValues.clear();
          } else {
            for (auto It = Frame.AffineValues.begin();
                 It != Frame.AffineValues.end();) {
              if (!PreservationMetadataWork())
                return fail(SpecializationStatus::BudgetExceeded,
                            "frame preservation metadata budget exhausted");
              if (!InPreservedFrame(It->first, 8))
                It = Frame.AffineValues.erase(It);
              else
                ++It;
            }
          }
          if (Frame.EntryReturnSlotIntact) {
            const auto &Slot = *Options.EntryReturnSlot;
            const uint64_t Offset = static_cast<uint64_t>(Slot.Offset);
            if (Displacement) {
              for (unsigned B = 0; B < Memory.AccessSize; ++B)
                if (*Displacement + B - Offset < Slot.Bytes)
                  Frame.EntryReturnSlotIntact = false;
            } else {
              if (!PreservationMetadataWork())
                return fail(SpecializationStatus::BudgetExceeded,
                            "entry return-slot preservation budget exhausted");
              if (!InPreservedFrame(Offset, Slot.Bytes))
                Frame.EntryReturnSlotIntact = false;
            }
          }
          // A complete frame proof also covers its contained entry return
          // word. Unchecked preservation and bounds that omit any return byte
          // still require the independent control-slot check.
          if (Options.RequireRestoredFrameAtReturn &&
              !(ProvedFrameSeparation && Options.EntryFrameBounds->Begin <= 0 &&
                Options.EntryFrameBounds->End >= 8)) {
            if (Displacement) {
              for (unsigned B = 0; B < Memory.AccessSize; ++B)
                if (*Displacement + B < 8)
                  return fail(SpecializationStatus::Unsupported,
                              "STORE overlaps the entry return control slot");
            } else if (RuntimeMemory ||
                       unsafeOrigin(*Memory.Address, Origins)) {
              bool Separated = false;
              if (Options.ProveStoreReturnSlotSeparation) {
                // Unknown provenance alone cannot prove separation. The current
                // path may nevertheless prove that the complete STORE misses
                // the entry return slot, for example through disjoint alignment
                // residues. Both modular distances are needed for straddling.
                auto Address = Exec.memoryAddressValue(Original);
                if (Ctx.width(Address) < 64)
                  Address = Ctx.mkZExt(Address, 64);
                const auto Overlap = memoryExtentsOverlap(
                    Ctx, Address, Memory.AccessSize, FrameRoot, 8);
                if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                  return fail(
                      SpecializationStatus::BudgetExceeded,
                      "entry control-slot separation node budget exhausted");
                const auto Domain =
                    enumerate(Ctx, Exec.pathPredicate(), {Overlap}, 1);
                if (Failed)
                  return false;
                if (Domain.Status == FiniteValueStatus::Unknown)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "entry control-slot separation proof exceeded "
                              "its budget");
                Separated =
                    Domain.Status == FiniteValueStatus::Complete &&
                    Domain.Tuples == std::vector<std::vector<uint64_t>>{{0}};
              }
              if (!Separated) {
                discover(State, Exec.operandValue(*Memory.Address), FrameRoot,
                         ControlDemand::Memory);
                Refinement.PrecisionFailure = true;
                return fail(SpecializationStatus::Unsupported,
                            "STORE has unresolved frame-derived or unknown "
                            "address origin");
              }
              // Entry separation grants no external provenance. Only the
              // individually proved frame cells above may survive havoc.
            } else if (!Options.ExternalStoresPreserveEntryReturnSlot) {
              return fail(SpecializationStatus::Unsupported,
                          "external STORE requires an entry control-slot "
                          "nonalias contract");
            }
          }
          // Addition keeps the old value as a dependency; exchange replaces
          // it. A compare-exchange also depends on the expected value,
          // because failure retains the old bytes.
          const bool ValueUnsafe =
              unsafeOrigin(*Memory.StoredValue, Origins) ||
              (AtomicAdd && OutputUnsafe) ||
              (CompareExchange &&
               (OutputUnsafe || unsafeOrigin(*Memory.ExpectedValue, Origins)));
          if (Displacement) {
            for (unsigned B = 0; B < Memory.AccessSize; ++B) {
              const uint64_t Offset = *Displacement + B;
              if (ValueUnsafe)
                Origins.ExternalFrameBytes.erase(Offset);
              else
                Origins.ExternalFrameBytes.insert(Offset);
            }
          } else if (ValueUnsafe && !StorePreservation) {
            Origins.ExternalFrameBytes.clear();
          } else if (ValueUnsafe) {
            for (auto It = Origins.ExternalFrameBytes.begin();
                 It != Origins.ExternalFrameBytes.end();) {
              if (!PreservationMetadataWork())
                return fail(SpecializationStatus::BudgetExceeded,
                            "frame preservation provenance budget exhausted");
              if (!InPreservedFrame(*It, 1))
                It = Origins.ExternalFrameBytes.erase(It);
              else
                ++It;
            }
          }
          // An unknown write of external-origin bytes may change known frame
          // values, but cannot turn already-external bytes into root pointers.
          // SymState still invalidates their constant values independently.
        }
      }
      // An ordinary symbolic store also havocs the absolute bank. Preserve
      // only its current materialized cells whose complete byte footprints
      // are proved disjoint from this particular write under this path.
      if ((Original.Opcode == NdOp::STORE || AtomicWrite) &&
          Options.ProveStoreFrameSeparation) {
        const auto Memory = lowMemoryOperands(Evaluated);
        const auto Address = Exec.memoryAddressValue(Evaluated);
        if (Ctx.width(Address) == 64 && !Ctx.isConst(Address)) {
          uint64_t Work = Options.MaxOperations - Result.EvaluatedOperations;
          const auto Ranges = State.materializedAbsoluteRanges(Work);
          Result.EvaluatedOperations = Options.MaxOperations - Work;
          if (!Ranges)
            return fail(SpecializationStatus::BudgetExceeded,
                        "absolute memory projection budget exhausted");
          for (const auto &Range : *Ranges) {
            uint64_t Offset = Range.Offset;
            uint64_t Remaining = Range.Bytes;
            while (Remaining) {
              const unsigned Bytes = std::min<uint64_t>(Remaining, 8);
              const int64_t Begin = static_cast<int64_t>(Offset);
              Offset += Bytes;
              Remaining -= Bytes;
              if (Result.EvaluatedOperations >= Options.MaxOperations)
                return fail(SpecializationStatus::BudgetExceeded,
                            "absolute memory separation budget exhausted");
              ++Result.EvaluatedOperations;
              if (Begin > std::numeric_limits<int64_t>::max() - Bytes)
                continue;
              bool Disjoint = false;
              if (StoreWithinEntryFrame)
                for (const auto &Excluded :
                     Options.EntryFrameBounds->ExcludedAddressRanges) {
                  if (Result.EvaluatedOperations >= Options.MaxOperations)
                    return fail(
                        SpecializationStatus::BudgetExceeded,
                        "absolute exclusion containment budget exhausted");
                  ++Result.EvaluatedOperations;
                  const auto First = static_cast<uint64_t>(Begin);
                  if (First >= Excluded.Begin && First < Excluded.End &&
                      Bytes <= Excluded.End - First) {
                    // Both complete extents lie in regions already declared
                    // disjoint by the nonwrapping entry-frame predicate.
                    Disjoint = true;
                    break;
                  }
                }
              if (!Disjoint && ProvedReturnedObjectWrite)
                for (const auto &Excluded :
                     ReturnedObjects[*ProvedReturnedObjectWrite]
                         .Locations.Exclusions) {
                  if (!chargeObjectWork(1))
                    return false;
                  const auto First = static_cast<uint64_t>(Begin);
                  if (First >= Excluded.Begin && First < Excluded.End &&
                      Bytes <= Excluded.End - First) {
                    // The complete write is inside the current nonnull
                    // result object, which the callee contract excludes here.
                    Disjoint = true;
                    break;
                  }
                }
              if (!Disjoint) {
                const auto Overlap = memoryExtentsOverlap(
                    Ctx, Address, Memory.AccessSize,
                    Ctx.mkConst(64, static_cast<uint64_t>(Begin)), Bytes);
                if (Ctx.numNodes() > Options.MaxSymbolicNodes)
                  return fail(
                      SpecializationStatus::BudgetExceeded,
                      "absolute memory separation node budget exhausted");
                const auto Domain =
                    enumerate(Ctx, Exec.pathPredicate(), {Overlap}, 1);
                if (Failed)
                  return false;
                if (Domain.Status == FiniteValueStatus::Unknown)
                  return fail(SpecializationStatus::BudgetExceeded,
                              "absolute memory separation proof exceeded its "
                              "budget");
                if (Domain.Status != FiniteValueStatus::Complete ||
                    Domain.Tuples != std::vector<std::vector<uint64_t>>{{0}})
                  continue;
              }
              if (!StorePreservation)
                StorePreservation =
                    SymStorePreservation{{}, Begin, Begin + Bytes};
              else if (!StorePreservation->Base) {
                // One bank uses one range union, so preserving sparse cells
                // does not rescan every byte for each independent region.
                if (StorePreservation->End == Begin)
                  StorePreservation->End += Bytes;
                else if (!ProvedStoreRanges.empty() &&
                         ProvedStoreRanges.back().End == Begin)
                  ProvedStoreRanges.back().End += Bytes;
                else
                  ProvedStoreRanges.push_back({Begin, Begin + Bytes});
              } else if (!ProvedAbsoluteRanges.empty() &&
                         ProvedAbsoluteRanges.back().End == Begin)
                ProvedAbsoluteRanges.back().End += Bytes;
              else
                ProvedAbsoluteRanges.push_back({{}, Begin, Begin + Bytes});
            }
          }
          if (StorePreservation) {
            if (!StorePreservation->Base)
              StorePreservation->AdditionalRanges = ProvedStoreRanges;
            StorePreservation->AdditionalRegions = ProvedAbsoluteRanges;
          }
        }
      }
      if (FrameRoot) {
        if (Original.Output.isReg() && Original.Output.Size == 8)
          AffineCandidates.insert(Original.Output.Offset);
        for (unsigned J = 0; J < Original.NumInputs; ++J)
          if (Original.Inputs[J].isReg() && Original.Inputs[J].Size == 8)
            AffineCandidates.insert(Original.Inputs[J].Offset);
      }
      for (unsigned J = 0; J < Original.NumInputs; ++J) {
        if (!scalarLocation(Original.Inputs[J]))
          continue;
        if (const auto Constant =
                Ctx.asConst(Exec.operandValue(Original.Inputs[J]))) {
          if (Constant->getBitWidth() <= 64)
            Residual.Inputs[J] = isNumericConstantOperand(Original.Opcode, J)
                                     ? NdVar::scalar(Constant->getZExtValue(),
                                                     Original.Inputs[J].Size)
                                     : NdVar::cst(Constant->getZExtValue(),
                                                  Original.Inputs[J].Size);
        }
      }
      bool FoldedImmutableRead = false;
      std::vector<LowOp> ImmutableOps;
      SymRef FiniteReadValue =
          KnownUnrootedReturnTarget && ExpandedReturn &&
                  Original.Opcode == NdOp::LOAD &&
                  Original.Output == NdVar::tmp(NativeReturnTemp, 8)
              ? Ctx.mkConst(64, *KnownUnrootedReturnTarget)
              : SymRef();
      // Admission above limits wide reads to the explicit nonfaulting domain.
      // Every feasible address still needs one complete, untruncated witness.
      if (Original.Opcode == NdOp::LOAD && !RuntimeMemory && !ExternalExit &&
          !FiniteFrameReadValue && !FiniteReadValue && !ReturningCall) {
        const auto Memory = lowMemoryOperands(Original);
        const SymRef Address = Exec.operandValue(*Memory.Address);
        // Exact root-relative translation preserves domain cardinality, even
        // under the declared nonwrapping bounds. Cache the refusal only for
        // the unchanged entry predicate; chained guards require a new proof.
        // Neither the runtime read nor reachability is removed by this proof.
        bool FreeFrameAddress = false;
        if (ExactFrameAddress) {
          const auto Predicate = Exec.pathPredicate();
          if (Predicate == EntryPredicate) {
            if (!WideFrameRootDomain)
              WideFrameRootDomain = detail::frameRootDomainExceedsLimit(
                  State, Predicate, FrameRoot, Options.EntryFrameBounds,
                  Options.MaxImmutableReadAddresses, Options.MaxSymbolicNodes);
            FreeFrameAddress = *WideFrameRootDomain;
          } else {
            FreeFrameAddress = detail::frameRootDomainExceedsLimit(
                State, Predicate, FrameRoot, Options.EntryFrameBounds,
                Options.MaxImmutableReadAddresses, Options.MaxSymbolicNodes);
          }
        }
        struct CertifiedRead {
          SpecializationReadWitness Witness;
          llvm::APInt Value;
        };
        std::vector<CertifiedRead> Reads;
        const auto ObserveRead = [&](llvm::ArrayRef<uint64_t> Tuple) {
          const va_t VA = Tuple.front();
          auto Read = Provider.immutableRead(VA, Memory.AccessSize);
          if (!Read)
            return false;
          if (Read->Bytes.size() != Memory.AccessSize || Read->Bytes.empty() ||
              Read->Bytes.size() > 16 ||
              VA > InvalidVA - (Read->Bytes.size() - 1))
            return fail(
                SpecializationStatus::InvalidInput,
                "immutable-read certificate has an invalid byte extent");
          llvm::APInt Value(Memory.AccessSize * 8, 0);
          for (size_t B = 0; B < Read->Bytes.size(); ++B) {
            const unsigned Shift =
                8 * (Options.ByteOrder == llvm::endianness::little
                         ? B
                         : Read->Bytes.size() - B - 1);
            Value |=
                llvm::APInt(Value.getBitWidth(), Read->Bytes[B]).shl(Shift);
          }
          Reads.push_back({{Original.Addr, Original.Seq, VA,
                            std::move(Read->Bytes), std::move(Read->Evidence)},
                           Value});
          return true;
        };
        // One feasible address without immutable evidence refutes replacement
        // of this entire read. Stop the optional enumeration, retaining the
        // runtime access. No partial witnesses or values enter the residual.
        auto Addresses =
            FreeFrameAddress
                ? FiniteValues{FiniteValueStatus::TooManyValues, {}}
                : enumerate(Ctx, Exec.pathPredicate(), {Address},
                            Options.MaxImmutableReadAddresses, ObserveRead);
        if (Failed)
          return false;
        if (Addresses.Status == FiniteValueStatus::Complete &&
            !Addresses.Tuples.empty()) {
          std::sort(Reads.begin(), Reads.end(),
                    [](const auto &Left, const auto &Right) {
                      return Left.Witness.Address < Right.Witness.Address;
                    });
          std::vector<std::pair<uint64_t, llvm::APInt>> Values;
          for (const auto &Read : Reads)
            Values.emplace_back(Read.Witness.Address, Read.Value);
          FiniteReadValue = Ctx.mkConst(Values.back().second);
          for (size_t J = Values.size() - 1; J > 0; --J)
            FiniteReadValue =
                Ctx.mkIte(Ctx.mkEq(Address, Ctx.mkConst(Ctx.width(Address),
                                                        Values[J - 1].first)),
                          Ctx.mkConst(Values[J - 1].second), FiniteReadValue);
          if (!lowerImmutableRead(Original, Values, ImmutableOps))
            return false;
          if (ImmutableOps.size() == 1) {
            Residual = ImmutableOps.front();
            FoldedImmutableRead = true;
          }
          // Numeric data values are not loader-authenticated host pointers,
          // even when their bits happen to equal an image string/code VA.
          for (auto &Read : Reads)
            Draft.Reads.push_back(std::move(Read.Witness));
        }
      }
      const unsigned BeforeOpaque = Exec.opaqueOperationCount();
      // Do not seed certified reads by pretending a guest STORE happened:
      // that would clobber retained frame facts under the correct alias rules.
      StepResult Flow = StepResult::Continue;
      if (RuntimeReadOperation) {
        if (!RuntimeRead->SampleBytes ||
            RuntimeRead->SampleBytes > ReadSample.Size)
          return fail(SpecializationStatus::InvalidInput,
                      "invalid runtime read sample width");
        State.write(
            SymSpace::Temporary, ReadSample.Offset,
            State.freshInput("runtime_read", RuntimeRead->SampleBytes * 8));
        for (const auto &Scalar : RuntimeRead->Ops) {
          if (++Result.EvaluatedOperations > Options.MaxOperations)
            return fail(SpecializationStatus::BudgetExceeded,
                        "runtime read transition operation budget exhausted");
          if (lowMemoryOperands(Scalar).Complete ||
              Exec.step(Scalar) != StepResult::Continue)
            return fail(SpecializationStatus::Unsupported,
                        "symbolic runtime read transition was not exact");
          if (Ctx.numNodes() > Options.MaxSymbolicNodes)
            return fail(
                SpecializationStatus::BudgetExceeded,
                "runtime read transition symbolic-node budget exhausted");
        }
        // Only these outputs are defined by this native occurrence. Runtime
        // answers grant no external-pointer or frame-alias fact.
        for (const NdVar &Output : RuntimeRead->PlaceholderOutputs) {
          setUnsafeOrigin(Output, true, Origins);
          for (uint16_t B = 0; B < Output.Size; ++B)
            DefinedTemporaries.insert(Output.Offset + B);
        }
        OutputUnsafe = true;
      } else if (RuntimeControl) {
        uint64_t Scratch = DispatchTargetTemp + 8;
        const auto Transition = lowerRuntimeControlOperation(
            Original, State, RuntimeControls, Options, [&](uint16_t Bytes) {
              const auto Slot = NdVar::tmp(Scratch, Bytes);
              Scratch += Bytes;
              return Slot;
            });
        if (!Transition)
          return fail(SpecializationStatus::InvalidInput,
                      "invalid runtime control transition");
        for (const auto &Scalar : Transition->Ops) {
          if (++Result.EvaluatedOperations > Options.MaxOperations)
            return fail(
                SpecializationStatus::BudgetExceeded,
                "runtime control transition operation budget exhausted");
          if (Scalar.Opcode == NdOp::STORE ||
              lowMemoryOperands(Scalar).StoredValue ||
              Exec.step(Scalar) != StepResult::Continue)
            return fail(SpecializationStatus::Unsupported,
                        "runtime control transition was not exact");
          if (Ctx.numNodes() > Options.MaxSymbolicNodes)
            return fail(SpecializationStatus::BudgetExceeded,
                        "runtime control symbolic-node budget exhausted");
        }
        if (Transition->Rejected) {
          const auto Rejected = Exec.operandValue(*Transition->Rejected);
          const auto Bad = enumerate(Ctx, Exec.pathPredicate(), {Rejected}, 1);
          if (Failed)
            return false;
          if (Bad.Status == FiniteValueStatus::Unknown)
            return fail(SpecializationStatus::BudgetExceeded,
                        "runtime control validity proof exceeded its budget");
          if (Bad.Status != FiniteValueStatus::Complete ||
              Bad.Tuples != std::vector<std::vector<uint64_t>>{{0}}) {
            // A node boundary may have dropped the input bits establishing
            // validity, e.g. an aligned cursor's low bits in a loop. Request
            // their producers, then re-prove the complete transition on a
            // fresh attempt. Never assume the rejection predicate is false.
            if (!Ctx.asConst(Rejected)) {
              discover(State, Rejected, FrameRoot, ControlDemand::Target);
              Refinement.PrecisionFailure = true;
              // First recover the rejected value's actual bit dependencies.
              // An unrelated predecessor guard can demand a wide counter
              // before the address's alignment bits have crossed a cut.
              RuntimeValidityFailure = true;
            }
            return fail(SpecializationStatus::Unsupported,
                        Transition->InvalidValueDiagnostic);
          }
        }
        if (Transition->OutputState) {
          const auto &[Index, Value] = *Transition->OutputState;
          if (auto Error =
                  commitRuntimeControlState(State, RuntimeControls, Index,
                                            Exec.operandValue(Value), Options))
            return fail(SpecializationStatus::InvalidInput,
                        llvm::toString(std::move(Error)));
        }
      } else if (PriorityOperation) {
        // Scratch is live only for this transition. Keeping the resulting
        // SymRef locally avoids collision with later string/frame scratch.
        const auto PrioritySlot = NdVar::tmp(FrameValueTemp, 8);
        State.write(SymSpace::Temporary, PrioritySlot.Offset, TaskPriority);
        uint64_t Scratch = DispatchTargetTemp + 8;
        const auto Transition = detail::lowerX64TaskPriority(
            Original, PrioritySlot, [&](uint16_t Bytes) {
              auto Value = NdVar::tmp(Scratch, Bytes);
              Scratch += Bytes;
              return Value;
            });
        if (!Transition)
          return fail(SpecializationStatus::InvalidInput,
                      "invalid task-priority transition");
        for (const auto &Scalar : Transition->Ops) {
          if (++Result.EvaluatedOperations > Options.MaxOperations)
            return fail(SpecializationStatus::BudgetExceeded,
                        "task-priority transition operation budget exhausted");
          if (Exec.step(Scalar) != StepResult::Continue)
            return fail(SpecializationStatus::Unsupported,
                        "symbolic task-priority transition was not exact");
          if (Ctx.numNodes() > Options.MaxSymbolicNodes)
            return fail(SpecializationStatus::BudgetExceeded,
                        "task-priority symbolic-node budget exhausted");
        }
        if (Transition->Rejected) {
          const auto Bad =
              enumerate(Ctx, Exec.pathPredicate(),
                        {Exec.operandValue(*Transition->Rejected)}, 1);
          if (Failed)
            return false;
          if (Bad.Status == FiniteValueStatus::Unknown)
            return fail(SpecializationStatus::BudgetExceeded,
                        "task-priority reserved-bit proof exceeded its budget");
          if (Bad.Status != FiniteValueStatus::Complete ||
              Bad.Tuples != std::vector<std::vector<uint64_t>>{{0}})
            return fail(SpecializationStatus::Unsupported,
                        "CR8 write may set reserved bits");
        }
        TaskPriority = Exec.operandValue(PrioritySlot);
      } else if (TerminalOperation) {
        // The architecture authenticated this region boundary. Its effect
        // stays in the residual; execution beyond it is outside the domain.
      } else if (Original.Opcode == NdOp::INTRINSIC) {
        // The architecture admits the runtime flag operation. Keep the
        // original operation in the residual while using a fresh
        // symbolic input for each machine snapshot. Its origin is unknown,
        // especially for the entry-return-slot nonalias proof.
        if (static_cast<Intrinsic>(Original.Inputs[0].Offset) ==
            Intrinsic::Pushf) {
          if (!Origins.UndefinedFlags.empty())
            return fail(SpecializationStatus::Unsupported,
                        "PUSHFQ reads a modelled flag without a source "
                        "definition");
          State.write(SymSpace::Temporary, Original.Output.Offset,
                      State.freshInput("x64_pushfq", 64));
          OutputUnsafe = true;
        }
      } else {
        bool TrackNativeReturnWithoutPreservation = false;
        const bool MayTrackNativeReturn = FrameRoot &&
                                          Original.Opcode == NdOp::STORE &&
                                          !Frame.NativeReturnSlots.empty();
        const auto ConditionalAddress =
            MayTrackNativeReturn && !StorePreservation &&
                    Options.ProveStoreReturnSlotSeparation
                ? Exec.memoryAddressValue(Evaluated)
                : SymRef{};
        if (MayTrackNativeReturn &&
            (StorePreservation ||
             (ConditionalAddress && Ctx.width(ConditionalAddress) == 64))) {
          const auto ContainsSlot = [](int64_t Begin, int64_t End,
                                       uint64_t Slot) {
            const uint64_t Size =
                static_cast<uint64_t>(End) - static_cast<uint64_t>(Begin);
            return Size >= 8 && Slot - static_cast<uint64_t>(Begin) <= Size - 8;
          };
          for (uint64_t Slot : Frame.NativeReturnSlots) {
            if (Result.EvaluatedOperations >= Options.MaxOperations)
              return fail(SpecializationStatus::BudgetExceeded,
                          "conditional native return-cell budget exhausted");
            ++Result.EvaluatedOperations;
            const int64_t Begin = static_cast<int64_t>(Slot);
            if (Begin > std::numeric_limits<int64_t>::max() - 8 ||
                !State.hasMaterializedRegionRange(FrameRoot, Slot, 8))
              continue;
            if (StorePreservation && StorePreservation->Base == FrameRoot &&
                (ContainsSlot(StorePreservation->Begin, StorePreservation->End,
                              Slot) ||
                 llvm::any_of(ProvedStoreRanges, [&](const auto &Range) {
                   return ContainsSlot(Range.Begin, Range.End, Slot);
                 })))
              continue;
            TrackNativeReturnWithoutPreservation |= !StorePreservation;
            if (llvm::any_of(ConditionalFrameStores, [&](const auto &Region) {
                  return Region.Base == FrameRoot && Region.Begin == Begin &&
                         Region.End == Begin + 8;
                }))
              continue;
            // The physical return word is a current scalar cell. Retain both
            // alias outcomes without treating its address as disjoint.
            ConditionalFrameStores.push_back({FrameRoot, Begin, Begin + 8});
          }
        }
        if (StorePreservation)
          StorePreservation->MaxWork =
              Options.MaxOperations - Result.EvaluatedOperations;
        std::optional<SymConditionalStore> Conditional;
        if (!ConditionalFrameStores.empty() &&
            (StorePreservation || TrackNativeReturnWithoutPreservation)) {
          Conditional.emplace();
          Conditional->MaxWork =
              Options.MaxOperations - Result.EvaluatedOperations;
          if (StorePreservation) {
            Conditional->TrackedRegions = ConditionalFrameStores;
            Flow = Exec.stepWithConditionalStore(
                FoldedImmutableRead ? Residual : Evaluated, *Conditional,
                *StorePreservation);
          } else {
            // Without a preservation contract, the symbolic owner updates
            // every current memory byte and charges the complete work.
            Flow = Exec.stepWithConditionalStore(
                FoldedImmutableRead ? Residual : Evaluated, *Conditional);
          }
          if (Conditional->Status == SymConditionalStoreStatus::BudgetExceeded)
            return fail(SpecializationStatus::BudgetExceeded,
                        "conditional frame store budget exhausted");
          if (Conditional->WorkUsed >
              Options.MaxOperations - Result.EvaluatedOperations)
            return fail(SpecializationStatus::BudgetExceeded,
                        "conditional frame store budget exhausted");
          Result.EvaluatedOperations += Conditional->WorkUsed;
        } else {
          Flow = Exec.step(FoldedImmutableRead ? Residual : Evaluated, nullptr,
                           StorePreservation ? &*StorePreservation : nullptr);
        }
        if (StorePreservation) {
          if (StorePreservation->WorkUsed >
              Options.MaxOperations - Result.EvaluatedOperations)
            return fail(SpecializationStatus::BudgetExceeded,
                        "frame preservation byte budget exhausted");
          Result.EvaluatedOperations += StorePreservation->WorkUsed;
          if (StorePreservation->Status ==
              SymStorePreservationStatus::BudgetExceeded)
            return fail(SpecializationStatus::BudgetExceeded,
                        "frame preservation byte budget exhausted");
        }
      }
      if (Flow == StepResult::Unmodelled ||
          Exec.opaqueOperationCount() != BeforeOpaque)
        return fail(SpecializationStatus::Unsupported,
                    "symbolic execution declined exact scalar semantics");
      if (Ctx.numNodes() > Options.MaxSymbolicNodes)
        return fail(SpecializationStatus::BudgetExceeded,
                    "specialization symbolic-node budget exhausted");
      if (FiniteFrameReadValue)
        State.write(Original.Output.isReg() ? SymSpace::Register
                                            : SymSpace::Temporary,
                    Original.Output.Offset, FiniteFrameReadValue);
      if (FiniteReadValue) {
        State.write(Original.Output.isReg() ? SymSpace::Register
                                            : SymSpace::Temporary,
                    Original.Output.Offset, FiniteReadValue);
        OutputUnsafe = false;
      }
      if (scalarLocation(Original.Output)) {
        if (FrameRoot && Original.Output.Size == 8 && OutputUnsafe &&
            !EnvironmentRead) {
          if (const auto Offset =
                  frameOffset(Ctx, Exec.pathPredicate(),
                              Exec.operandValue(Original.Output), FrameRoot))
            State.write(Original.Output.isReg() ? SymSpace::Register
                                                : SymSpace::Temporary,
                        Original.Output.Offset,
                        Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, *Offset)));
          if (Failed)
            return false;
        }
        if (!EnvironmentRead && Ctx.asConst(Exec.operandValue(Original.Output)))
          OutputUnsafe = false;
        setUnsafeOrigin(Original.Output, OutputUnsafe, Origins);
        if (Original.Output.isTemp())
          for (uint16_t B = 0; B < Original.Output.Size; ++B)
            DefinedTemporaries.insert(Original.Output.Offset + B);
        if (Original.Output.isReg())
          for (uint16_t B = 0; B < Original.Output.Size; ++B)
            Origins.UndefinedFlags.erase(Original.Output.Offset + B);
      }
      if (StringTransferEnd == I) {
        // All byte stores have invalidated overlapping old pointer facts.
        // Re-establish only complete pointers proved from the actual ordered
        // transfer's final memory. Later writes use the usual invalidation.
        for (uint64_t Offset : CopiedFrameSlots) {
          if (++Result.EvaluatedOperations > Options.MaxOperations)
            return fail(SpecializationStatus::BudgetExceeded,
                        "copied frame-slot proof budget exhausted");
          const auto Value =
              State.load(Ctx.mkAdd(FrameRoot, Ctx.mkConst(64, Offset)), 8);
          if (Ctx.numNodes() > Options.MaxSymbolicNodes)
            return fail(SpecializationStatus::BudgetExceeded,
                        "copied frame-slot symbolic-node budget exhausted");
          if (const auto Pointer = storedPointer(Ctx, Exec.pathPredicate(),
                                                 Value, FrameRoot, ObjectRoots))
            Frame.AffineValues[Offset] = *Pointer;
          if (Failed)
            return false;
          if (Ctx.numNodes() > Options.MaxSymbolicNodes)
            return fail(SpecializationStatus::BudgetExceeded,
                        "copied frame-slot symbolic-node budget exhausted");
        }
        CopiedFrameSlots.clear();
        StringTransferEnd.reset();
      }
      if (Flow == StepResult::Continue) {
        // Keep the certified physical call span byte-for-byte in LowIR. Its
        // target remains a runtime LOAD even if a provider offers a snapshot.
        if (ExternalExit || ReturningCall)
          Residual = Original;
        if (ImmutableOps.empty())
          Draft.Block.Ops.push_back(std::move(Residual));
        else
          Draft.Block.Ops.insert(Draft.Block.Ops.end(),
                                 std::make_move_iterator(ImmutableOps.begin()),
                                 std::make_move_iterator(ImmutableOps.end()));
        if (!ApplyChoices(I + 1))
          return false;
        continue;
      }
      if (I + 1 != Operations.size())
        return fail(SpecializationStatus::Unsupported,
                    "control transfer before the end of a lifted instruction");
      if (ExternalExit) {
        if ((!ExpandedIndirectCall && !ExternalExit->MachineExit) ||
            Original.Opcode != NdOp::INDIR_BR)
          return fail(SpecializationStatus::InvalidInput,
                      "external exit lacks its exact physical transfer");
        Draft.Block.Ops.push_back(Original);
        Finished = true;
        continue;
      }
      if (PendingUnrootedNativeCall) {
        if (LiveNativeCallReturnCells.size() + Frame.NativeReturnSlots.size() >=
            Options.MaxNativeReturnSlots)
          return fail(SpecializationStatus::BudgetExceeded,
                      "native call-return context budget exhausted");
        LiveNativeCallReturnCells.push_back(
            {State.read(SymSpace::Register, Options.FrameBaseRegister->Offset,
                        Options.FrameBaseRegister->Bytes),
             Instruction.Fallthrough.Address});
      }
      if (Flow != StepResult::Return) {
        if (ReplayingDemands &&
            Draft.Slices.size() + 1 < Nodes[Id].Slices.size()) {
          // Replay the committed occurrences, including repeated addresses.
          // This routes candidate demands only: no edge equality, new proof,
          // state fact, witness or graph mutation is authorized by the route.
          const auto &Next = Nodes[Id].Slices[Draft.Slices.size() + 1].Origin;
          ChainedSuccessor = SpecializationCursor{Next.Address, Next.Mode};
        } else if (!ReplayingDemands &&
                   ChainedTransfers < Options.MaxChainedTransfers) {
          ChainedSuccessor = uniqueSuccessor(Instruction, Flow, Exec, Ctx);
          if (Failed)
            return false;
          if (ChainedSuccessor &&
              Refinement.RegisterPartitions.count(
                  {ChainedSuccessor->Address, ChainedSuccessor->Mode}))
            ChainedSuccessor.reset();
          // Cap repeated destinations with ordinary edge projection, without
          // eliding instructions or successors. A cap above one can retain
          // relations through short repeated handlers. Check before increment
          // so UINT32_MAX remains a valid bound. Demand replay above follows
          // the committed occurrences rather than applying this policy again.
          if (ChainedSuccessor && ChainedVisitLimit) {
            auto &Visits = ChainedDestinations[{ChainedSuccessor->Address,
                                                ChainedSuccessor->Mode}];
            if (Visits >= ChainedVisitLimit)
              ChainedSuccessor.reset();
            else
              ++Visits;
          }
        }
        if (ChainedSuccessor) {
          if (!admitDestination(*ChainedSuccessor))
            return false;
          ++ChainedTransfers;
          // The original transfer has no remaining effect; native stack
          // expansion has already executed. Keep its provenance slice below.
          continue;
        }
      }
      if (!emitTargets(Draft, Instruction, Original, std::move(Residual), Exec,
                       Ctx, State, FrameRoot, ObjectRoots, Origins, Frame, Flow,
                       CertifiedOuterReturn))
        return false;
      Finished = true;
    }
    // A trap exit retains its trap op as the region's last effect; there is no
    // physical transfer to drive the ExternalExit finish path above, so the
    // declared trap boundary ends the region here.
    if (RetainedTerminator)
      Finished = true;
    Slice.OpCount = Draft.Block.Ops.size() - Slice.FirstOp;
    Slice.ExternalExit = std::move(ExternalExit);
    Slice.ReturningCall = std::move(ReturningCall);
    Draft.Slices.push_back(std::move(Slice));
    if (Instruction.Ops.empty() &&
        ++Result.EvaluatedOperations > Options.MaxOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "empty-instruction exploration budget exhausted");
    if (ChainedSuccessor) {
      Cursor = *ChainedSuccessor;
      continue;
    }
    if (!Finished &&
        Refinement.RegisterPartitions.count(
            {Instruction.Fallthrough.Address, Instruction.Fallthrough.Mode})) {
      if (Result.EvaluatedOperations >= Options.MaxOperations)
        return fail(SpecializationStatus::BudgetExceeded,
                    "fallthrough partition operation budget exhausted");
      ++Result.EvaluatedOperations;
      const size_t First = Draft.Block.Ops.size();
      if (!emitTargets(Draft, Instruction, {}, {}, Exec, Ctx, State, FrameRoot,
                       ObjectRoots, Origins, Frame, StepResult::Continue,
                       false))
        return false;
      Draft.Slices.push_back({{}, First, Draft.Block.Ops.size() - First, true});
      Finished = true;
    }
    if (!Finished) {
      if (Instruction.Fallthrough == Cursor)
        return fail(SpecializationStatus::InvalidInput,
                    "non-branching instruction does not advance the cursor");
      Cursor = Instruction.Fallthrough;
    }
  }
  if (Ctx.numNodes() > Options.MaxSymbolicNodes)
    return fail(SpecializationStatus::BudgetExceeded,
                "specialization symbolic-node budget exhausted");
  if (ReplayingDemands)
    return true;
  Nodes[Id].Block = std::move(Draft.Block);
  Nodes[Id].Slices = std::move(Draft.Slices);
  Nodes[Id].Reads = std::move(Draft.Reads);
  Nodes[Id].Transfers = std::move(Draft.Transfers);
  Nodes[Id].ConditionalGuard = Draft.ConditionalGuard;
  return true;
}

bool Specializer::visitDiscovery() {
  if (Refinement.Visits >= Options.MaxDiscoveryVisits) {
    Refinement.BudgetExceeded = true;
    return fail(SpecializationStatus::BudgetExceeded,
                "control-state dependency closure budget exhausted");
  }
  Result.DiscoveryVisits = ++Refinement.Visits;
  return true;
}

void Specializer::schedulePredecessors(SpecializationCursor Cursor) {
  const auto At = Predecessors.find({Cursor.Address, Cursor.Mode});
  if (At == Predecessors.end())
    return;
  for (int Id : At->second) {
    if (!visitDiscovery())
      return;
    if (QueuedDemands.insert(Id).second)
      DemandQueue.push_back(Id);
  }
}

SpecializationResult
Specializer::refineRegisterPartition(SpecializationResult Previous,
                                     bool &Changed) {
  Result = std::move(Previous);
  Changed = false;
  if (FailureNode < 0)
    return std::move(Result);
  const auto &Incoming = Nodes[FailureNode].Incoming;
  const auto Cursor = Nodes[FailureNode].Key.Cursor;
  // Entry seeds have no predecessor at which to test a live control value.
  // A request can separate one physical range per destination; further lost
  // correlations remain conservative instead of causing identical retries.
  if (Cursor == Entry ||
      Refinement.RegisterPartitions.count({Cursor.Address, Cursor.Mode}))
    return std::move(Result);
  const auto Work = [&]() {
    if (++Result.EvaluatedOperations > Options.MaxOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "register-case nomination budget exhausted");
    return true;
  };
  std::optional<SymRegisterRange> Candidate;
  bool CandidateAddressesMemory = false;
  const auto &Relation = Incoming.Controls;
  for (size_t I = 0; I < Relation.Fields.size(); ++I) {
    if (!Work())
      return std::move(Result);
    const uint32_t Field = Relation.Fields[I];
    if (Field >= Options.ControlRegisters.size())
      continue;
    const auto &Range = Options.ControlRegisters[Field];
    if (Relation.Masks[I] !=
        llvm::APInt::getLowBitsSet(64, Range.Bytes * 8).getZExtValue())
      continue;
    bool Context = Field < ManualRegisters;
    for (const auto &Other : Refinement.ContextRegisters) {
      if (!Work())
        return std::move(Result);
      Context |= Range.Offset == Other.Offset && Range.Bytes == Other.Bytes;
    }
    if (!Context)
      continue;
    bool Defined = true;
    for (uint16_t B = 0; B < Range.Bytes; ++B) {
      if (!Work())
        return std::move(Result);
      Defined &= !Incoming.Origins.UndefinedFlags.count(Range.Offset + B);
    }
    if (!Defined)
      continue;
    bool Varying = false;
    for (const auto &Tuple : Relation.Tuples) {
      if (!Work())
        return std::move(Result);
      Varying |= Tuple[I] != Relation.Tuples.front()[I];
    }
    if (!Varying)
      continue;
    bool AddressesMemory = false;
    for (const auto &Other : Refinement.AddressRegisters) {
      if (!Work())
        return std::move(Result);
      AddressesMemory |= Range.Offset - Other.Offset < Other.Bytes ||
                         Other.Offset - Range.Offset < Range.Bytes;
    }
    if (!Candidate || (AddressesMemory && !CandidateAddressesMemory)) {
      Candidate = Range;
      CandidateAddressesMemory = AddressesMemory;
    }
  }
  if (Candidate) {
    if (Result.ControlRefinements >= Options.MaxControlRefinements) {
      fail(SpecializationStatus::BudgetExceeded,
           "register-case refinement budget exhausted");
      return std::move(Result);
    }
    Refinement.RegisterPartitions.emplace(
        std::make_pair(Cursor.Address, Cursor.Mode), *Candidate);
    ++Result.ControlRefinements;
    Refinement.PrecisionFailure = false;
    Changed = true;
  }
  return std::move(Result);
}

bool Specializer::preparePredecessors() {
  Predecessors.clear();
  // Old synthetic dispatch chains can be unreachable after reprocessing.
  // Follow only the currently observed graph; native address zero is valid,
  // so identify native nodes by Indices rather than a sentinel cursor.
  std::set<int> Native;
  for (const auto &[Key, Id] : Indices) {
    if (!visitDiscovery())
      return false;
    Native.insert(Id);
  }
  std::set<int> Seen;
  std::deque<int> Queue{EntryNode};
  while (!Queue.empty()) {
    const int Id = Queue.front();
    Queue.pop_front();
    if (!Seen.insert(Id).second)
      continue;
    if (!visitDiscovery())
      return false;
    const auto &Current = Nodes[Id];
    if (Native.count(Id))
      for (const auto &Transfer : Current.Transfers) {
        if (!visitDiscovery())
          return false;
        Predecessors[{Transfer.Address, Transfer.Mode}].insert(Id);
      }
    for (int Next : Current.Block.Succs) {
      if (!visitDiscovery())
        return false;
      Queue.push_back(Next);
    }
  }
  return true;
}

SpecializationResult
Specializer::refineTargetContexts(SpecializationResult Previous,
                                  bool &Changed) {
  Result = std::move(Previous);
  Changed = false;
  if (Result.Status != SpecializationStatus::UnresolvedControl ||
      FailureNode < 0)
    return std::move(Result);
  // Ordinary dependency, guard and partition refinements have already
  // stalled. Inspect only this failed graph's observed predecessor cone;
  // eagerly separating every discovered field would unroll business loops.
  // This walk nominates one physical carrier, never a value or an edge fact.
  if (!preparePredecessors())
    return std::move(Result);
  std::set<int> Seen;
  std::deque<int> Queue{FailureNode};
  while (!Queue.empty()) {
    const int Id = Queue.front();
    Queue.pop_front();
    if (!Seen.insert(Id).second)
      continue;
    if (!visitDiscovery())
      return std::move(Result);
    const auto Cursor = Nodes[Id].Key.Cursor;
    // Entry inputs have no incoming edge at which to establish a context.
    if (Cursor != Entry) {
      auto Demand = Refinement.ProducerDemands.lower_bound(
          {Cursor.Address, Cursor.Mode, false, 0, 0});
      for (; Demand != Refinement.ProducerDemands.end(); ++Demand) {
        const auto &[Address, Mode, Register, Offset, Bytes] = Demand->first;
        if (Address != Cursor.Address || Mode != Cursor.Mode)
          break;
        if (!visitDiscovery())
          return std::move(Result);
        if (!Demand->second)
          continue;
        const auto Nominate = [&](const auto &Fields, size_t Manual,
                                  const auto &Contexts, auto &Into) {
          for (size_t I = Manual; I < Fields.size(); ++I) {
            if (!visitDiscovery())
              return false;
            const auto &Field = Fields[I];
            bool Already = false;
            for (const auto &Other : Contexts) {
              if (!visitDiscovery())
                return false;
              Already |=
                  Field.Offset == Other.Offset && Field.Bytes == Other.Bytes;
            }
            if (Already)
              continue;
            bool Overlap = false;
            for (uint32_t Bit = 0; Bit < uint32_t(Bytes) * 8; ++Bit) {
              if (!visitDiscovery())
                return false;
              if (!(Demand->second & (uint64_t{1} << Bit)))
                continue;
              const uint64_t Byte =
                  Offset + (Options.ByteOrder == llvm::endianness::little
                                ? Bit / 8
                                : Bytes - 1 - Bit / 8);
              Overlap |=
                  Byte - static_cast<uint64_t>(Field.Offset) < Field.Bytes;
            }
            if (!Overlap)
              continue;
            if (Result.ControlRefinements >= Options.MaxControlRefinements) {
              fail(SpecializationStatus::BudgetExceeded,
                   "target-context refinement budget exhausted");
              return false;
            }
            // A fresh attempt must prove complete constants or exact frame
            // offsets for every context key. Partial demanded bits do not
            // authorize filling the rest of a carrier or dropping unknown
            // later predecessors. Existing ranges keep their own identity.
            Into.push_back(Field);
            ++Result.ControlRefinements;
            ++Result.DiscoveredContextFields;
            Refinement.PrecisionFailure = false;
            Changed = true;
            return true;
          }
          return true;
        };
        if (Register) {
          if (!Nominate(Options.ControlRegisters, ManualRegisters,
                        Refinement.ContextRegisters,
                        Refinement.ContextRegisters))
            return std::move(Result);
        } else if (!Nominate(Options.ControlFrameSlots, ManualSlots,
                             Refinement.ContextSlots, Refinement.ContextSlots))
          return std::move(Result);
        if (Changed)
          return std::move(Result);
      }
    }
    const auto Parents = Predecessors.find({Cursor.Address, Cursor.Mode});
    if (Parents != Predecessors.end())
      for (int Parent : Parents->second) {
        if (!visitDiscovery())
          return std::move(Result);
        Queue.push_back(Parent);
      }
  }
  return std::move(Result);
}

SpecializationResult
Specializer::closeProducerDemands(SpecializationResult Previous) {
  Result = std::move(Previous);
  if (Options.ControlRegisters.empty() && Options.ControlFrameSlots.empty())
    return std::move(Result);
  std::set<std::pair<va_t, InstructionMode>> Seeds;
  for (const auto &[Demand, Bits] : Refinement.PendingProducerDemands) {
    if (!visitDiscovery())
      return std::move(Result);
    const auto &[Address, Mode, Register, Offset, Bytes] = Demand;
    const auto Covered = [&](const auto &Fields) {
      return std::any_of(Fields.begin(), Fields.end(), [&](const auto &Field) {
        const uint64_t Delta = Offset - static_cast<uint64_t>(Field.Offset);
        return Delta < Field.Bytes && Bytes <= Field.Bytes - Delta;
      });
    };
    if (Bits && (Register ? Covered(Options.ControlRegisters)
                          : Covered(Options.ControlFrameSlots)))
      Seeds.emplace(Address, Mode);
  }
  // Newly nominated storage needs a fresh attempt before it can be projected.
  // Replaying without an existing carrier would spend work without adding any
  // precision, particularly on the first zero-hint attempt.
  if (Seeds.empty())
    return std::move(Result);
  const auto OriginalStatus = Result.Status;
  const auto OriginalDiagnostic = Result.Diagnostic;
  const bool OriginalPrecisionFailure = Refinement.PrecisionFailure;
  if (!preparePredecessors())
    return std::move(Result);
  for (const auto &[Address, Mode] : Seeds) {
    schedulePredecessors({Address, Mode});
    if (Refinement.BudgetExceeded)
      return std::move(Result);
  }

  ReplayingDemands = true;
  while (!DemandQueue.empty()) {
    const int Id = DemandQueue.front();
    DemandQueue.pop_front();
    QueuedDemands.erase(Id);
    Failed = false;
    // Reuse the sole instruction evaluator, charging its operations, queries,
    // symbolic nodes and dependency visits to the same cumulative budgets.
    // No replay can enqueue nodes or commit its residual/read witnesses.
    if (!evaluate(Id) &&
        (Result.Status == SpecializationStatus::BudgetExceeded ||
         Result.Status == SpecializationStatus::InvalidInput)) {
      Result.DiscoveryVisits = Refinement.Visits;
      return std::move(Result);
    }
  }
  ReplayingDemands = false;
  Refinement.PrecisionFailure = OriginalPrecisionFailure;
  Result.Status = OriginalStatus;
  Result.Diagnostic = OriginalDiagnostic;
  Result.DiscoveryVisits = Refinement.Visits;
  return std::move(Result);
}

bool Specializer::publish() {
  FailureCursor = InvalidVA;
  // Reprocessing may leave old synthetic dispatch chains unreachable. Publish
  // only the final graph, in root-first order, and derive all predecessor
  // lists.
  std::vector<int> Order;
  std::set<int> Reachable;
  std::deque<int> Queue{EntryNode};
  while (!Queue.empty()) {
    const int Id = Queue.front();
    Queue.pop_front();
    if (Id < 0 || static_cast<size_t>(Id) >= Nodes.size())
      return fail(SpecializationStatus::InvalidInput,
                  "invalid residual CFG edge");
    if (!Reachable.insert(Id).second)
      continue;
    Order.push_back(Id);
    for (int Next : Nodes[Id].Block.Succs)
      Queue.push_back(Next);
  }
  std::map<int, int> Remap;
  std::map<int, va_t> Labels;
  // Labels are control identities, never runtime addresses. There is no
  // reserved half of the guest address space: native code may occupy either
  // half. Keep the public entry anchor, and find one checked contiguous range
  // disjoint from every explored native extent (including stale nodes).
  uint64_t LabelCount = 0;
  for (int Id : Order) {
    const auto Count = Nodes[Id].Slices.size();
    if (!Count || Count > InvalidVA - LabelCount)
      return fail(SpecializationStatus::InvalidInput,
                  "invalid residual instruction span");
    LabelCount += Count;
  }
  std::vector<std::pair<va_t, va_t>> NativeRanges{
      {Entry.Address, Entry.Address + 1}};
  for (const Node &N : Nodes)
    for (const NativeSlice &Slice : N.Slices) {
      if (Slice.Synthetic)
        continue;
      const auto &Origin = Slice.Origin;
      if (!Origin.Size || Origin.Address == InvalidVA ||
          Origin.Size > InvalidVA - Origin.Address)
        return fail(SpecializationStatus::InvalidInput,
                    "invalid native origin extent for residual labels");
      NativeRanges.emplace_back(Origin.Address, Origin.Address + Origin.Size);
    }
  std::sort(NativeRanges.begin(), NativeRanges.end());
  size_t RangeCount = 0;
  for (const auto Range : NativeRanges) {
    if (RangeCount && Range.first <= NativeRanges[RangeCount - 1].second)
      NativeRanges[RangeCount - 1].second =
          std::max(NativeRanges[RangeCount - 1].second, Range.second);
    else
      NativeRanges[RangeCount++] = Range;
  }
  NativeRanges.resize(RangeCount);
  const auto FindLabels = [&](va_t Candidate) -> std::optional<va_t> {
    for (const auto &[Begin, End] : NativeRanges) {
      if (End <= Candidate)
        continue;
      if (Candidate < Begin && LabelCount <= Begin - Candidate)
        return Candidate;
      Candidate = End;
    }
    if (LabelCount <= InvalidVA - Candidate)
      return Candidate;
    return std::nullopt;
  };
  auto LabelBase = FindLabels(uint64_t{1} << 63);
  if (!LabelBase)
    LabelBase = FindLabels(0);
  if (!LabelBase)
    return fail(SpecializationStatus::InvalidInput,
                "no disjoint residual instruction label range");
  va_t NextLabel = *LabelBase;
  for (int Id : Order) {
    Remap[Id] = static_cast<int>(Remap.size()) + 1;
    Labels[Id] = NextLabel;
    NextLabel += Nodes[Id].Slices.size();
  }
  LowFunc Function;
  Function.Entry = Entry.Address;
  // An entry anchor keeps the public native entry while all cloned instruction
  // spans remain contiguous and disjoint. Mixing one native start with distant
  // synthetic instruction addresses would violate LowIR boundary invariants.
  LowBlock Anchor;
  Anchor.Id = 0;
  Anchor.StartAddr = Entry.Address;
  Anchor.EndAddr = Entry.Address + 1;
  Anchor.Succs = {Remap.at(EntryNode)};
  LowOp AnchorBranch = branchTo(0);
  AnchorBranch.Inputs[0] = NdVar::cst(Labels.at(EntryNode), 8);
  AnchorBranch.Addr = Entry.Address;
  if (RawDomain) {
    if (Result.EvaluatedOperations >= Options.MaxOperations)
      return fail(SpecializationStatus::BudgetExceeded,
                  "raw environment requirement operation budget exhausted");
    ++Result.EvaluatedOperations;
    Anchor.Ops.push_back(makeLowRawEnvironmentRequirement(
        rawEnvironmentDigestWords(*RawDomain), Entry.Address));
  }
  AnchorBranch.Seq = Anchor.Ops.size();
  Anchor.Ops.push_back(AnchorBranch);
  LowInstructionBoundary AnchorBoundary;
  AnchorBoundary.Address = Entry.Address;
  AnchorBoundary.Size = 1;
  AnchorBoundary.OpCount = Anchor.Ops.size();
  AnchorBoundary.Control = LowInstructionControl::Branch;
  AnchorBoundary.ControlFlags = LowInstructionControlFlag::Branch;
  AnchorBoundary.Immediate = Labels.at(EntryNode);
  Anchor.InstructionBoundaries.push_back(AnchorBoundary);
  Function.Blocks.push_back(std::move(Anchor));
  ++Function.DecodedInstructionCount;
  ++Function.LiftedInstructionCount;
  for (int Id : Order) {
    LowBlock Block = Nodes[Id].Block;
    Block.Id = Remap[Id];
    Block.StartAddr = Labels[Id];
    Block.Preds.clear();
    for (int &Successor : Block.Succs)
      Successor = Remap.at(Successor);
    for (LowOp &Op : Block.Ops) {
      if (Op.Output.isTemp() && Op.Output.Offset == DispatchTargetTemp &&
          Function.FunctionTemporaries.empty())
        Function.FunctionTemporaries.push_back({DispatchTargetTemp, 8});
      if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR)
        Op.Inputs[0] =
            NdVar::cst(Labels.at(static_cast<int>(Op.Inputs[0].Offset)), 8);
    }
    va_t InstructionLabel = Block.StartAddr;
    for (const NativeSlice &Slice : Nodes[Id].Slices) {
      const va_t Address = InstructionLabel++;
      LowInstructionBoundary Boundary;
      Boundary.Address = Address;
      Boundary.Size = 1;
      Boundary.FirstOp = Slice.FirstOp;
      Boundary.OpCount = Slice.OpCount;
      // These are residual instructions, not a claim that synthetic labels
      // obey the original ISA's encoded instruction width or execution mode.
      for (size_t I = Slice.FirstOp; I < Slice.FirstOp + Slice.OpCount; ++I) {
        LowOp &Op = Block.Ops[I];
        Op.Addr = Address;
        Op.Seq = static_cast<int>(I - Slice.FirstOp);
        if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
          Boundary.Control = LowInstructionControl::Branch;
          Boundary.ControlFlags = LowInstructionControlFlag::Branch;
          Boundary.Immediate = Op.Inputs[0].Offset;
          if (Op.Opcode == NdOp::COND_BR)
            Boundary.ControlFlags |= LowInstructionControlFlag::Conditional;
        } else if (Op.Opcode == NdOp::INDIR_BR) {
          Boundary.Control = LowInstructionControl::Branch;
          Boundary.ControlFlags = LowInstructionControlFlag::Branch |
                                  LowInstructionControlFlag::Indirect;
        } else if (Op.Opcode == NdOp::RETURN) {
          Boundary.Control = LowInstructionControl::Return;
          Boundary.ControlFlags = LowInstructionControlFlag::Return;
          Boundary.Immediate = Slice.Origin.Immediate;
        }
      }
      if (Slice.ExternalExit &&
          Slice.Origin.Control == LowInstructionControl::Terminator) {
        // No transfer op set the boundary above; the retained trap op ends the
        // region, so reflect the native terminator on the residual boundary.
        Boundary.Control = Slice.Origin.Control;
        Boundary.ControlFlags = Slice.Origin.ControlFlags;
      }
      Block.InstructionBoundaries.push_back(Boundary);
      if (Slice.ExternalExit) {
        auto Exit = *Slice.ExternalExit;
        Exit.ResidualAddress = Address;
        Exit.ResidualOperationDigest =
            lowUndefinedOperationDigest(llvm::ArrayRef<LowOp>(Block.Ops).slice(
                Slice.FirstOp, Slice.OpCount));
        auto Architecture = recoveryArchitecture(Options.Architecture);
        if (!Architecture)
          return fail(SpecializationStatus::Unsupported,
                      llvm::toString(Architecture.takeError()));
        Exit.IdentityDigest = (*Architecture)->externalExitDigest(Exit);
        Result.ExternalExits.push_back(std::move(Exit));
      }
      if (Slice.ReturningCall) {
        auto Call = *Slice.ReturningCall;
        Call.ResidualAddress = Address;
        Call.ResidualOperationDigest =
            lowUndefinedOperationDigest(llvm::ArrayRef<LowOp>(Block.Ops).slice(
                Slice.FirstOp, Slice.OpCount));
        auto Architecture = recoveryArchitecture(Options.Architecture);
        if (!Architecture)
          return fail(SpecializationStatus::InvalidInput,
                      llvm::toString(Architecture.takeError()));
        Call.IdentityDigest = (*Architecture)->returningCallDigest(Call);
        Result.ReturningCalls.push_back(std::move(Call));
      }
      if (!Slice.Synthetic)
        Result.Origins.push_back({Address, Slice.Origin});
      ++Function.DecodedInstructionCount;
      ++Function.LiftedInstructionCount;
    }
    Block.EndAddr = Block.InstructionBoundaries.empty()
                        ? Block.StartAddr + 1
                        : Block.InstructionBoundaries.back().Address + 1;
    Result.Reads.insert(Result.Reads.end(), Nodes[Id].Reads.begin(),
                        Nodes[Id].Reads.end());
    Function.Blocks.push_back(std::move(Block));
  }
  for (const LowBlock &Block : Function.Blocks)
    for (int Next : Block.Succs)
      Function.Blocks[Next].Preds.push_back(Block.Id);
  Function.ModuleAnalysisRoots.insert(Entry.Address);
  Function.OrdinaryModuleAnalysisRoots.insert(Entry.Address);
  if (auto Error = validateLowInstructionBoundaries(
          Function, LowInstructionBoundaryRequirement::Required))
    return fail(SpecializationStatus::InvalidInput,
                llvm::toString(std::move(Error)));
  Result.Residual = std::move(Function);
  // Raw results validate all exits once after publication, under their
  // independently bounded complete-result integrity interface.
  if (!RawDomain)
    if (auto Error = validateSpecializationExternalExits(Result, Options))
      return fail(SpecializationStatus::InvalidInput,
                  llvm::toString(std::move(Error)));
  Result.Status = SpecializationStatus::Complete;
  return true;
}

void Specializer::refineFailureGuards() {
  if (FailureNode < 0 || Refinement.DeferredGuardDemands.empty())
    return;
  // Refine the nearest undecided guards that can reach this failure. When a
  // write has lost a native return cell, include the ancestor guards too:
  // separating only its advancing pointer can unroll a bounded loop before
  // the controlling count has entered the projection.
  // Edges already belong to the bounded attempted graph. This reverse
  // walk is only candidate selection and proves no path infeasible.
  const auto ChargeVisit = [&]() {
    if (Refinement.Visits >= Options.MaxDiscoveryVisits) {
      Refinement.BudgetExceeded = true;
      Refinement.PrecisionFailure = true;
      return false;
    }
    ++Refinement.Visits;
    return true;
  };
  std::set<std::pair<va_t, InstructionMode>> RefinableGuards;
  for (const auto &[Demand, Carrier] : Refinement.DeferredGuardDemands) {
    if (!ChargeVisit())
      return;
    if (guardRefinementRequest(Demand, Carrier, Options, Refinement,
                               ManualRegisters, ManualSlots)
            .useful())
      RefinableGuards.emplace(std::get<0>(Demand), std::get<1>(Demand));
  }
  std::vector<std::vector<int>> Predecessors(Nodes.size());
  const bool FailedAtEntryAfterStore =
      SawUnprovedNativeReturnStore &&
      Result.Status == SpecializationStatus::Unsupported &&
      FailureCursor == Nodes[FailureNode].Key.Cursor.Address;
  for (size_t I = 0; I < Nodes.size(); ++I)
    for (int Next : Nodes[I].Block.Succs) {
      if (!ChargeVisit())
        return;
      Predecessors[Next].push_back(static_cast<int>(I));
      // A conditional store can leave a finite return word with an
      // unsupported target. Recover the preceding loop guards in the same
      // attempt as the store address. Every target is still re-proved.
      if (Next == FailureNode && FailedAtEntryAfterStore &&
          Nodes[I].Block.Succs.size() > 1 && !Nodes[I].Slices.empty() &&
          Nodes[I].Slices.back().Origin.Control ==
              LowInstructionControl::Return)
        NativeReturnStoreFailure = true;
    }
  std::set<std::pair<va_t, InstructionMode>> Guards;
  bool SawReachableGuard = false;
  std::vector<bool> Seen(Nodes.size(), false);
  std::vector<int> Frontier{FailureNode};
  Seen[FailureNode] = true;
  while (!Frontier.empty() && (Guards.empty() || NativeReturnStoreFailure)) {
    std::vector<int> NextFrontier;
    for (int Current : Frontier)
      for (int Parent : Predecessors[Current]) {
        if (!ChargeVisit())
          return;
        if (Seen[Parent])
          continue;
        Seen[Parent] = true;
        const auto &Cursor = Nodes[Parent].Key.Cursor;
        SawReachableGuard |= Nodes[Parent].ConditionalGuard;
        const bool Selected =
            Nodes[Parent].ConditionalGuard &&
            RefinableGuards.count({Cursor.Address, Cursor.Mode});
        if (Selected)
          Guards.emplace(Nodes[Parent].Key.Cursor.Address,
                         Nodes[Parent].Key.Cursor.Mode);
        if (!Selected || NativeReturnStoreFailure)
          NextFrontier.push_back(Parent);
      }
    Frontier = std::move(NextFrontier);
  }
  std::erase_if(Refinement.DeferredGuardDemands, [&](const auto &Entry) {
    return !Guards.count({std::get<0>(Entry.first), std::get<1>(Entry.first)});
  });
  // Exhausting guard nominations does not settle the failure. Other deferred
  // producers or register-case refinement may still recover the relation.
  // Preserve that eligibility while allowing the guard search to move outwards.
  Refinement.PrecisionFailure |= SawReachableGuard;
}

SpecializationResult Specializer::run() {
  if (Entry.Address == InvalidVA ||
      (Options.ByteOrder != llvm::endianness::little &&
       Options.ByteOrder != llvm::endianness::big) ||
      !Options.MaxNodes || !Options.MaxContextsPerAddress ||
      !Options.MaxOperations || !Options.MaxNodeEvaluations ||
      !Options.MaxIndirectTargets || !Options.MaxNativeReturnSlots ||
      (Options.MaxNativeReturnTargets && !*Options.MaxNativeReturnTargets) ||
      !Options.MaxImmutableReadAddresses || !Options.MaxControlTuples ||
      !Options.MaxControlFields || !Options.MaxSolverQueries ||
      !Options.MaxSolverGates ||
      Options.MaxSolverGates > std::numeric_limits<size_t>::max() ||
      !Options.MaxSolverConflicts || !Options.MaxSolverPropagations ||
      !Options.MaxSolverWatchVisits || !Options.MaxSymbolicNodes) {
    fail(SpecializationStatus::InvalidInput,
         "invalid specialization entry or budget");
    return std::move(Result);
  }
  if ((Options.NormalNonfaultingExecution || Options.X64CetDisabled) &&
      !Options.ExplicitMachineState) {
    fail(SpecializationStatus::InvalidInput,
         "machine execution preconditions require an explicit machine-state "
         "interface");
    return std::move(Result);
  }
  if (auto Error = validateRuntimeMemoryOptions(Options)) {
    fail(SpecializationStatus::InvalidInput, llvm::toString(std::move(Error)));
    return std::move(Result);
  }
  if (auto Error = validateRuntimeControlOptions(Options)) {
    fail(SpecializationStatus::InvalidInput, llvm::toString(std::move(Error)));
    return std::move(Result);
  }
  if (Options.X64CR8State &&
      (!Options.ExplicitMachineState || !Options.NormalNonfaultingExecution ||
       !Options.X64FlagsProfile ||
       !isKernelX64MachineStateProfile(*Options.X64FlagsProfile))) {
    fail(SpecializationStatus::InvalidInput,
         "CR8 state requires an explicit nonfaulting kernel machine profile");
    return std::move(Result);
  }
  if (!Options.X64TerminalImports.empty() &&
      (!Options.FrameBaseRegister ||
       Options.FrameBaseRegister->Offset != x64::StackPointer ||
       Options.FrameBaseRegister->Bytes != 8 ||
       !Options.RequireRestoredFrameAtReturn)) {
    fail(SpecializationStatus::InvalidInput,
         "terminal imports require the verified entry RSP root");
    return std::move(Result);
  }
  // A prepared raw domain already validated the unchanged terminal list.
  // Refinement only adds precision hints; do not rescan names on each attempt.
  if (!RawDomain) {
    if (auto Error = validateX64TerminalImportDomain(Options)) {
      llvm::handleAllErrors(
          std::move(Error), [&](const llvm::ErrorInfoBase &E) {
            fail(E.convertToErrorCode() ==
                         std::make_error_code(std::errc::value_too_large)
                     ? SpecializationStatus::BudgetExceeded
                     : SpecializationStatus::InvalidInput,
                 E.message());
          });
      return std::move(Result);
    }
  }
  if (Options.ControlRegisters.size() + Options.ControlFrameSlots.size() >
      Options.MaxControlFields) {
    fail(SpecializationStatus::BudgetExceeded,
         "control projection field budget exhausted");
    return std::move(Result);
  }
  for (const auto &Range : Options.ControlRegisters)
    if (!Range.Bytes || Range.Bytes > 8 ||
        Range.Offset > InvalidVA - (Range.Bytes - 1)) {
      fail(SpecializationStatus::InvalidInput,
           "invalid control register range");
      return std::move(Result);
    }
  if (Options.FrameBaseRegister &&
      (Options.FrameBaseRegister->Bytes != 8 ||
       Options.FrameBaseRegister->Offset > InvalidVA - 7)) {
    fail(SpecializationStatus::InvalidInput,
         "frame root must name one complete 64-bit register");
    return std::move(Result);
  }
  if (Options.EntryFrameAlignment &&
      (!Options.ExplicitMachineState || !Options.FrameBaseRegister ||
       Options.FrameBaseRegister->Offset != x64::StackPointer ||
       !Options.EntryFrameAlignment->valid())) {
    fail(SpecializationStatus::InvalidInput,
         "entry alignment requires explicit machine state, an RSP frame root, "
         "and a power-of-two alignment with a smaller residue");
    return std::move(Result);
  }
  if (Options.EntryFrameBounds &&
      (!Options.FrameBaseRegister ||
       Options.EntryFrameBounds->Begin >= Options.EntryFrameBounds->End)) {
    fail(SpecializationStatus::InvalidInput,
         "entry frame bounds require a root and a nonempty range");
    return std::move(Result);
  }
  if (Options.EntryFrameBounds) {
    const auto &Ranges = Options.EntryFrameBounds->ExcludedAddressRanges;
    if (Ranges.size() > Options.MaxOperations - Result.EvaluatedOperations) {
      fail(SpecializationStatus::BudgetExceeded,
           "entry frame exclusion validation budget exhausted");
      return std::move(Result);
    }
    Result.EvaluatedOperations += Ranges.size();
    for (const auto &Range : Ranges)
      if (Range.Begin >= Range.End) {
        fail(SpecializationStatus::InvalidInput,
             "invalid excluded entry frame address range");
        return std::move(Result);
      }
  }
  if (Options.ProveStoreFrameSeparation &&
      (!Options.FrameBaseRegister || !Options.EntryFrameBounds)) {
    fail(SpecializationStatus::InvalidInput,
         "proved frame separation requires an entry root and frame bounds");
    return std::move(Result);
  }
  if (Options.ExternalStoresDisjointEntryFrame &&
      (!Options.ExplicitMachineState || !Options.EntryFrameBounds ||
       !Options.FrameBaseRegister ||
       Options.FrameBaseRegister->Offset != x64::StackPointer)) {
    fail(SpecializationStatus::InvalidInput,
         "external-store frame separation requires explicit machine state, "
         "an RSP frame root and entry frame bounds");
    return std::move(Result);
  }
  if (Options.RequireRestoredFrameAtReturn && !Options.FrameBaseRegister) {
    fail(SpecializationStatus::InvalidInput,
         "return-frame verification requires an entry frame root");
    return std::move(Result);
  }
  for (const auto &Slot : Options.ControlFrameSlots)
    if (!Options.FrameBaseRegister || !Slot.Bytes || Slot.Bytes > 8 ||
        static_cast<uint64_t>(Slot.Offset) > InvalidVA - (Slot.Bytes - 1)) {
      fail(SpecializationStatus::InvalidInput,
           "invalid entry-relative control frame slot");
      return std::move(Result);
    }
  if (RawDomain) {
    auto Architecture = recoveryArchitecture(Options.Architecture);
    if (!Architecture) {
      fail(SpecializationStatus::InvalidInput,
           llvm::toString(Architecture.takeError()));
      return std::move(Result);
    }
    ReturnedObjects = (*Architecture)->returningCallResultObjects(Options);
    if (!chargeObjectWork(ReturnedObjects.size()))
      return std::move(Result);
  }
  SymContext Ctx;
  SymState Initial(Ctx, Options.ByteOrder);
  std::set<ByteKey> Seeded;
  SymRef FrameRoot;
  FrameOrigins InitialOrigins;
  if (Options.FrameBaseRegister) {
    // The root names the function-entry value, independently of each node's
    // current register inputs. Losing an affine relation must not silently
    // identify a later, dynamic stack pointer with this original value.
    FrameRoot = Ctx.mkFreshVar(64, "entry_frame");
    const uint64_t Offset = Options.FrameBaseRegister->Offset;
    Initial.write(SymSpace::Register, Offset, FrameRoot);
    AffineCandidates.insert(Offset);
    for (unsigned I = 0; I < 8; ++I)
      Seeded.emplace(SymSpace::Register, Offset + I);
    setUnsafeOrigin(NdVar::reg(Offset, 8), true, InitialOrigins);
  }
  std::vector<SymRef> ObjectRoots;
  if (!createObjectRoots(Ctx, ObjectRoots) ||
      !chargeObjectWork(ObjectRoots.size()))
    return std::move(Result);
  for (size_t I = 0; I < Options.EntryFrameExcludedObjects.size(); ++I) {
    const auto &Register = Options.EntryFrameExcludedObjects[I].Register;
    Initial.write(SymSpace::Register, Register.Offset, ObjectRoots[I]);
    AffineCandidates.insert(Register.Offset);
    for (unsigned B = 0; B < Register.Bytes; ++B)
      Seeded.emplace(SymSpace::Register, Register.Offset + B);
    if (Ctx.numNodes() > Options.MaxSymbolicNodes) {
      fail(SpecializationStatus::BudgetExceeded,
           "entry object binding symbolic-node budget exhausted");
      return std::move(Result);
    }
  }
  // Source ABIs do not provide arbitrary incoming arithmetic flag values.
  // A retained PUSHFQ may use them only after reachable native code has
  // defined every modelled flag; must-provenance joins preserve this condition.
  for (uint64_t Flag : x64::ModelledFlags) {
    setUnsafeOrigin(NdVar::reg(Flag, 1), true, InitialOrigins);
    if (!Options.ExplicitMachineState)
      InitialOrigins.UndefinedFlags.insert(Flag);
  }
  for (const auto &Constant : Options.EntryConstants) {
    const NdVar &Location = Constant.Location;
    if (!Location.isReg() || !validValue(Location)) {
      fail(SpecializationStatus::InvalidInput,
           "entry constants must bind physical registers");
      return std::move(Result);
    }
    constexpr SymSpace Space = SymSpace::Register;
    for (unsigned I = 0; I < Location.Size; ++I)
      if (!Seeded.emplace(Space, Location.Offset + I).second) {
        fail(SpecializationStatus::InvalidInput,
             "overlapping entry constant bindings");
        return std::move(Result);
      }
    Initial.write(Space, Location.Offset,
                  Ctx.mkConst(8 * Location.Size, Constant.Value));
    setUnsafeOrigin(Location, false, InitialOrigins);
    for (uint16_t I = 0; I < Location.Size; ++I)
      InitialOrigins.UndefinedFlags.erase(Location.Offset + I);
  }
  for (size_t I = 0; I < Options.EntryFrameLoadedObjects.size(); ++I) {
    if (!chargeObjectWork(1))
      return std::move(Result);
    const auto &Object = Options.EntryFrameLoadedObjects[I];
    const auto Root = ObjectRoots[Options.EntryFrameExcludedObjects.size() + I];
    if (!Initial.store(Ctx.mkConst(64, Object.PointerAddress), Root)) {
      fail(SpecializationStatus::InvalidInput,
           "loaded entry object pointer field could not be seeded");
      return std::move(Result);
    }
    if (Ctx.numNodes() > Options.MaxSymbolicNodes) {
      fail(SpecializationStatus::BudgetExceeded,
           "loaded entry object binding symbolic-node budget exhausted");
      return std::move(Result);
    }
  }
  if (!Refinement.MachineExits) {
    auto Architecture = recoveryArchitecture(Options.Architecture);
    if (!Architecture) {
      fail(SpecializationStatus::Unsupported,
           llvm::toString(Architecture.takeError()));
      return std::move(Result);
    }
    uint64_t Work = Options.MaxOperations - Result.EvaluatedOperations;
    auto Index = (*Architecture)->prepareMachineExitLookup(Options, Work);
    Result.EvaluatedOperations = Options.MaxOperations - Work;
    if (!Index) {
      llvm::handleAllErrors(
          std::move(Index.takeError()), [&](const llvm::ErrorInfoBase &Error) {
            fail(Error.convertToErrorCode() ==
                         std::make_error_code(std::errc::value_too_large)
                     ? SpecializationStatus::BudgetExceeded
                     : SpecializationStatus::InvalidInput,
                 Error.message());
          });
      return std::move(Result);
    }
    Refinement.MachineExits = std::move(*Index);
  }
  if (!Refinement.ReturningCalls) {
    auto Architecture = recoveryArchitecture(Options.Architecture);
    if (!Architecture) {
      fail(SpecializationStatus::InvalidInput,
           llvm::toString(Architecture.takeError()));
      return std::move(Result);
    }
    uint64_t Work = Options.MaxOperations - Result.EvaluatedOperations;
    auto Index = (*Architecture)->prepareReturningCallLookup(Options, Work);
    Result.EvaluatedOperations = Options.MaxOperations - Work;
    if (!Index) {
      llvm::handleAllErrors(
          Index.takeError(), [&](const llvm::ErrorInfoBase &Error) {
            fail(Error.convertToErrorCode() ==
                         std::make_error_code(std::errc::value_too_large)
                     ? SpecializationStatus::BudgetExceeded
                     : SpecializationStatus::InvalidInput,
                 Error.message());
          });
      return std::move(Result);
    }
    Refinement.ReturningCalls = std::move(*Index);
  }
  std::vector<int> Entries;
  FrameFacts InitialFrame;
  InitialFrame.EntryReturnSlotIntact = Options.EntryReturnSlot.has_value();
  auto InitialProjection = project(Initial, FrameRoot, AffineCandidates,
                                   InitialOrigins, InitialFrame);
  if (!projectObjects(Initial, ObjectRoots, InitialProjection))
    return std::move(Result);
  const uint64_t FirstResidue =
      Options.EntryFrameAlignment ? Options.EntryFrameAlignment->Residue : 0;
  const uint64_t Stride =
      Options.EntryFrameAlignment ? Options.EntryFrameAlignment->Alignment : 1;
  if ((uint64_t{Refinement.FrameMask} + 1) / Stride >
      Options.MaxContextsPerAddress) {
    fail(SpecializationStatus::BudgetExceeded,
         "entry-frame partition budget exhausted");
    return std::move(Result);
  }
  for (uint64_t Residue = FirstResidue; Residue <= Refinement.FrameMask;
       Residue += Stride) {
    auto Incoming = InitialProjection;
    Incoming.FrameResidue = static_cast<uint32_t>(Residue);
    Entries.push_back(enqueue(Entry, Incoming));
    if (Failed)
      break;
  }
  if (!Failed)
    addFrameDispatch(Entries);
  // Residues have disjoint context keys. Finish one case's fixed point before
  // starting the next, so a precision failure does not first repeat the same
  // prefix in every case. All entry nodes and dispatch arms already exist;
  // dependency closure can still traverse the complete attempted graph, and
  // publication still requires every case under the same cumulative budgets.
  std::deque<int> EntryPending;
  EntryPending.swap(Pending);
  while (!Failed && (!Pending.empty() || !EntryPending.empty())) {
    if (Pending.empty()) {
      Pending.push_back(EntryPending.front());
      EntryPending.pop_front();
    }
    const int Id = Pending.front();
    Pending.pop_front();
    Nodes[Id].Pending = false;
    evaluate(Id);
  }
  if (!Failed)
    publish();
  Result.Contexts += static_cast<uint32_t>(Indices.size());
  if (Failed) {
    if (Result.Status == SpecializationStatus::Unsupported &&
        SawUndecidedGuard && Refinement.BudgetExceeded)
      Refinement.PrecisionFailure = true;
    if (((Result.Status == SpecializationStatus::Unsupported &&
          !RuntimeValidityFailure) ||
         (Result.Status == SpecializationStatus::UnresolvedControl &&
          NativeReturnStoreFailure)) &&
        !Refinement.DeferredGuardDemands.empty() && FailureNode >= 0) {
      refineFailureGuards();
    }
    Result.Residual = {};
    Result.Origins.clear();
    Result.Reads.clear();
    Result.ExternalExits.clear();
    Result.ReturningCalls.clear();
    Result.RawEnvironment.reset();
  }
  return std::move(Result);
}

} // namespace

SpecializationResult
specializeInterpreter(SpecializationProvider &Provider,
                      SpecializationCursor Entry,
                      const SpecializationOptions &Options) {
  // Select native policy from the independent caller before fetching code.
  if (auto Architecture = recoveryArchitecture(Options.Architecture);
      !Architecture) {
    SpecializationResult Unsupported;
    Unsupported.Status = SpecializationStatus::Unsupported;
    Unsupported.Diagnostic = llvm::toString(Architecture.takeError());
    return Unsupported;
  }
  // Bind the original caller domain once, before any instruction fetch or
  // precision refinement. Learned control hints never alter this declaration.
  const auto RawDomain = Provider.rawEnvironment();
  if (auto Error = validatePreparedRawEnvironment(RawDomain, Options)) {
    SpecializationResult Invalid;
    llvm::handleAllErrors(std::move(Error), [&](const llvm::ErrorInfoBase &E) {
      Invalid.Status = E.convertToErrorCode() ==
                               std::make_error_code(std::errc::value_too_large)
                           ? SpecializationStatus::BudgetExceeded
                           : SpecializationStatus::InvalidInput;
      Invalid.Diagnostic = E.message();
    });
    return Invalid;
  }
  SpecializationOptions Effective = Options;
  ControlRefinement Refinement(Options.MaxSymbolicNodes);
  if (Options.ControlProducerHints.size() >
          limits::analysis::kMaxControlProducerHints ||
      Options.ControlPartitionHints.size() >
          limits::analysis::kMaxControlPartitionHints ||
      Options.ContextRegisterOmissionHints.size() >
          limits::analysis::kMaxContextRegisterOmissionHints ||
      Options.ControlTargetHints.size() >
          limits::analysis::kMaxControlTargetHintSites ||
      Options.ControlFramePartitionHints.size() >
          limits::analysis::kMaxControlPartitionHints -
              Options.ControlPartitionHints.size() ||
      Options.ControlProducerHints.size() > Options.MaxDiscoveryVisits ||
      Options.ControlPartitionHints.size() >
          Options.MaxDiscoveryVisits - Options.ControlProducerHints.size() ||
      Options.ControlFramePartitionHints.size() >
          Options.MaxDiscoveryVisits - Options.ControlProducerHints.size() -
              Options.ControlPartitionHints.size()) {
    SpecializationResult Limited;
    Limited.Status = SpecializationStatus::BudgetExceeded;
    Limited.Diagnostic = "control precision hint budget exhausted";
    return Limited;
  }
  size_t TargetHintValues = 0;
  for (const auto &Hint : Options.ControlTargetHints) {
    if (Hint.Targets.size() >
        limits::analysis::kMaxControlTargetHintValues - TargetHintValues) {
      SpecializationResult Limited;
      Limited.Status = SpecializationStatus::BudgetExceeded;
      Limited.Diagnostic = "control target hint budget exhausted";
      return Limited;
    }
    TargetHintValues += Hint.Targets.size();
    if (Hint.Cursor.Address == InvalidVA ||
        !isSingleInstructionMode(Hint.Cursor.Mode) || Hint.Targets.empty() ||
        Hint.Targets.size() > std::max(Options.MaxIndirectTargets,
                                       Options.nativeReturnTargetLimit()) ||
        !std::is_sorted(Hint.Targets.begin(), Hint.Targets.end()) ||
        std::adjacent_find(Hint.Targets.begin(), Hint.Targets.end()) !=
            Hint.Targets.end() ||
        !Refinement.TargetHints
             .emplace(std::make_pair(Hint.Cursor.Address, Hint.Cursor.Mode),
                      Hint.Targets)
             .second) {
      SpecializationResult Invalid;
      Invalid.Status = SpecializationStatus::InvalidInput;
      Invalid.Diagnostic = "invalid control target hint";
      return Invalid;
    }
  }
  for (const auto &Hint : Options.ControlProducerHints) {
    if (Hint.Cursor.Address == InvalidVA ||
        !isSingleInstructionMode(Hint.Cursor.Mode) || !Hint.Bytes ||
        Hint.Bytes > 8 || !Hint.DemandedBits ||
        (Hint.Bytes < 8 && Hint.DemandedBits >> (8 * Hint.Bytes)) ||
        Hint.Offset > InvalidVA - (Hint.Bytes - 1) ||
        (!Hint.Register && !Options.FrameBaseRegister)) {
      SpecializationResult Invalid;
      Invalid.Status = SpecializationStatus::InvalidInput;
      Invalid.Diagnostic = "invalid control producer hint";
      return Invalid;
    }
    Refinement.ProducerDemands[{Hint.Cursor.Address, Hint.Cursor.Mode,
                                Hint.Register, Hint.Offset, Hint.Bytes}] |=
        Hint.DemandedBits;
    if (!Hint.Register && Hint.Bytes == 8 && Hint.DemandedBits == UINT64_MAX)
      Refinement.FrameWordHints[{Hint.Cursor.Address, Hint.Cursor.Mode}].insert(
          Hint.Offset);
  }
  for (const auto &Hint : Options.ContextRegisterOmissionHints) {
    const auto &Range = Hint.Register;
    const auto Manual =
        llvm::any_of(Options.ControlRegisters, [&](const auto &Other) {
          return Range.Offset == Other.Offset && Range.Bytes == Other.Bytes;
        });
    if (Hint.Cursor.Address == InvalidVA ||
        !isSingleInstructionMode(Hint.Cursor.Mode) || !Range.Bytes ||
        Range.Bytes > sizeof(uint64_t) ||
        Range.Offset > InvalidVA - (Range.Bytes - 1) || Manual ||
        !Refinement
             .ContextRegisterOmissions[{Hint.Cursor.Address, Hint.Cursor.Mode}]
             .insert({Range.Offset, Range.Bytes})
             .second) {
      SpecializationResult Invalid;
      Invalid.Status = SpecializationStatus::InvalidInput;
      Invalid.Diagnostic = "invalid context register omission hint";
      return Invalid;
    }
  }
  for (const auto &Hint : Options.ControlPartitionHints) {
    const auto &Range = Hint.Register;
    if (Hint.Cursor.Address == InvalidVA || Hint.Cursor == Entry ||
        !isSingleInstructionMode(Hint.Cursor.Mode) || !Range.Bytes ||
        Range.Bytes > 8 || Range.Offset > InvalidVA - (Range.Bytes - 1)) {
      SpecializationResult Invalid;
      Invalid.Status = SpecializationStatus::InvalidInput;
      Invalid.Diagnostic = "invalid control partition hint";
      return Invalid;
    }
    const auto Point = std::make_pair(Hint.Cursor.Address, Hint.Cursor.Mode);
    const auto [At, Added] =
        Refinement.RegisterPartitions.emplace(Point, Range);
    if (!Added && (At->second.Offset != Range.Offset ||
                   At->second.Bytes != Range.Bytes)) {
      SpecializationResult Invalid;
      Invalid.Status = SpecializationStatus::InvalidInput;
      Invalid.Diagnostic = "conflicting control partition hints";
      return Invalid;
    }
    const auto Same = [&](const auto &Other) {
      return Other.Offset == Range.Offset && Other.Bytes == Range.Bytes;
    };
    if (std::none_of(Options.ControlRegisters.begin(),
                     Options.ControlRegisters.end(), Same) &&
        std::none_of(Refinement.ContextRegisters.begin(),
                     Refinement.ContextRegisters.end(), Same))
      Refinement.ContextRegisters.push_back(Range);
  }
  for (const auto &Hint : Options.ControlFramePartitionHints) {
    if (Hint.Cursor.Address == InvalidVA || Hint.Cursor == Entry ||
        !isSingleInstructionMode(Hint.Cursor.Mode) ||
        !Options.FrameBaseRegister) {
      SpecializationResult Invalid;
      Invalid.Status = SpecializationStatus::InvalidInput;
      Invalid.Diagnostic = "invalid control frame partition hint";
      return Invalid;
    }
    const auto Point = std::make_pair(Hint.Cursor.Address, Hint.Cursor.Mode);
    const auto [At, Added] =
        Refinement.FramePartitions.emplace(Point, Hint.Offset);
    if (!Added && At->second != Hint.Offset) {
      SpecializationResult Invalid;
      Invalid.Status = SpecializationStatus::InvalidInput;
      Invalid.Diagnostic = "conflicting control frame partition hints";
      return Invalid;
    }
  }
  Effective.ControlRegisters = canonicalControlFields(
      Effective.ControlRegisters, Refinement.Registers,
      Options.ControlRegisters.size(), Refinement.ContextRegisters,
      Refinement.PendingContextRegisters, Refinement.AddressRegisters);
  if (Effective.ControlRegisters.size() + Effective.ControlFrameSlots.size() >
      Options.MaxControlFields) {
    SpecializationResult Limited;
    Limited.Status = SpecializationStatus::BudgetExceeded;
    Limited.Diagnostic = "control partition field budget exhausted";
    return Limited;
  }
  Refinement.Visits = Options.ControlProducerHints.size() +
                      Options.ControlPartitionHints.size() +
                      Options.ControlFramePartitionHints.size();
  if (Options.EntryFrameAlignment && Options.EntryFrameAlignment->valid())
    Refinement.FrameMask = Options.EntryFrameAlignment->Alignment - 1;
  SpecializationResult Result;
  Result.DiscoveryVisits = Refinement.Visits;
  std::string LastRecoveryFrontier;
  const auto Finish = [&]() {
    std::map<ProducerDemand, uint64_t> Hints = Refinement.ProducerDemands;
    for (const auto &[Demand, Bits] : Refinement.PendingProducerDemands)
      Hints[Demand] |= Bits;
    Result.ControlProducerHintsTruncated =
        Hints.size() > limits::analysis::kMaxControlProducerHints;
    for (const auto &[Demand, Bits] : Hints) {
      if (Result.ControlProducerHints.size() ==
          limits::analysis::kMaxControlProducerHints)
        break;
      const auto &[Address, Mode, Register, Offset, Bytes] = Demand;
      Result.ControlProducerHints.push_back(
          {{Address, Mode}, Register, Offset, Bytes, Bits});
    }
    Result.ControlPartitionHintsTruncated =
        Refinement.RegisterPartitions.size() >
        limits::analysis::kMaxControlPartitionHints;
    for (const auto &[Point, Range] : Refinement.RegisterPartitions) {
      if (Result.ControlPartitionHints.size() ==
          limits::analysis::kMaxControlPartitionHints)
        break;
      Result.ControlPartitionHints.push_back(
          {{Point.first, Point.second}, Range});
    }
    Result.ControlFramePartitionHintsTruncated =
        Refinement.FramePartitions.size() >
        limits::analysis::kMaxControlPartitionHints;
    for (const auto &[Point, Offset] : Refinement.FramePartitions) {
      if (Result.ControlFramePartitionHints.size() ==
          limits::analysis::kMaxControlPartitionHints)
        break;
      Result.ControlFramePartitionHints.push_back(
          {{Point.first, Point.second}, Offset});
    }
    // Refinement can exhaust a shared ledger while replaying an earlier
    // prefix. Keep the last semantic failure as context for that limit,
    // without treating its abstract path as a feasible execution or changing
    // the terminal status, counters or publication decision.
    if (Result.Status == SpecializationStatus::BudgetExceeded &&
        !LastRecoveryFrontier.empty() &&
        Result.Diagnostic != LastRecoveryFrontier)
      Result.Diagnostic += "; last recovery frontier: " + LastRecoveryFrontier;
    return std::move(Result);
  };
  for (;;) {
    Refinement.DeferredProducerDemands.clear();
    Refinement.DeferredGuardDemands.clear();
    Specializer Attempt(Provider, Entry, Effective,
                        Options.ControlRegisters.size(),
                        Options.ControlFrameSlots.size(), Refinement,
                        std::move(Result), RawDomain);
    Result = Attempt.run();
    if (Result.complete())
      LastRecoveryFrontier.clear();
    else if (Result.Status == SpecializationStatus::Unsupported ||
             Result.Status == SpecializationStatus::UnresolvedControl)
      LastRecoveryFrontier = Result.Diagnostic;
    Result.DiscoveryVisits = Refinement.Visits;
    // Precision hints can survive a frame-partition retry. They never revive
    // a terminal failure or authorize more work after a budget is exhausted.
    if (Result.Status == SpecializationStatus::BudgetExceeded ||
        Result.Status == SpecializationStatus::InvalidInput)
      return Finish();
    if (Result.complete() && RawDomain) {
      if (auto Error = sealRawEnvironment(Result, RawDomain, Options)) {
        llvm::handleAllErrors(
            std::move(Error), [&](const llvm::ErrorInfoBase &E) {
              Result.Status =
                  E.convertToErrorCode() ==
                          std::make_error_code(std::errc::value_too_large)
                      ? SpecializationStatus::BudgetExceeded
                      : SpecializationStatus::InvalidInput;
              Result.Diagnostic = E.message();
            });
        Result.Residual = {};
        Result.Origins.clear();
        Result.Reads.clear();
        Result.ExternalExits.clear();
        Result.ReturningCalls.clear();
        Result.RawEnvironment.reset();
      }
      return Finish();
    }
    const auto TryFiniteGuards = [&]() {
      if (!Options.DiscoverControlState || Refinement.DiscoverFiniteGuards ||
          Refinement.BudgetExceeded || !Attempt.sawFiniteDispatch() ||
          (Result.Status != SpecializationStatus::Unsupported &&
           Result.Status != SpecializationStatus::UnresolvedControl))
        return false;
      if (Result.ControlRefinements >= Options.MaxControlRefinements) {
        Result.Status = SpecializationStatus::BudgetExceeded;
        Result.Diagnostic = "finite-guard refinement budget exhausted";
        return false;
      }
      Refinement.DiscoverFiniteGuards = true;
      ++Result.ControlRefinements;
      // The fresh attempt shares all work ledgers and must re-prove every
      // edge. Enabling dependency collection introduces no semantic fact.
      return true;
    };
    const auto TryFramePartition = [&]() {
      const auto NextFrameMask =
          Refinement.CandidateFrameMasks.upper_bound(Refinement.FrameMask);
      if (Result.complete() ||
          (Result.Status != SpecializationStatus::Unsupported &&
           Result.Status != SpecializationStatus::UnresolvedControl) ||
          NextFrameMask == Refinement.CandidateFrameMasks.end())
        return false;
      const uint64_t Stride = Options.EntryFrameAlignment
                                  ? Options.EntryFrameAlignment->Alignment
                                  : 1;
      if ((uint64_t{*NextFrameMask} + 1) / Stride >
              Options.MaxContextsPerAddress ||
          Result.ControlRefinements >= Options.MaxControlRefinements) {
        Result.Status = SpecializationStatus::BudgetExceeded;
        Result.Diagnostic = "entry-frame partition budget exhausted";
        return false;
      }
      Refinement.FrameMask = *NextFrameMask;
      ++Result.ControlRefinements;
      // The same node, operation, evaluation, query and proof-cache ledgers
      // cover the failed attempt and every residue of the complete retry.
      return true;
    };
    if (Result.complete() || !Options.DiscoverControlState ||
        (Result.Status != SpecializationStatus::UnresolvedControl &&
         !Refinement.PrecisionFailure &&
         !(Result.Status == SpecializationStatus::Unsupported &&
           Attempt.sawFiniteDispatch()))) {
      if (TryFramePartition())
        continue;
      return Finish();
    }
    bool HasCandidates = !Refinement.Registers.empty() ||
                         !Refinement.Slots.empty() ||
                         !Refinement.PendingContextRegisters.empty() ||
                         !Refinement.PendingContextSlots.empty() ||
                         !Refinement.PendingProducerDemands.empty();
    const auto ActivateGuardDemands = [&]() {
      for (const auto &[Demand, Carrier] : Refinement.DeferredGuardDemands) {
        const auto &[Offset, Bytes, Bits] = Carrier;
        const auto Request = guardRefinementRequest(
            Demand, Carrier, Effective, Refinement,
            Options.ControlRegisters.size(), Options.ControlFrameSlots.size());
        const auto Add = [&](auto &Pending, auto &PendingContexts,
                             const auto &Field) {
          const auto Same = [&](const auto &Other) {
            return Field.Offset == Other.Offset && Field.Bytes == Other.Bytes;
          };
          if (Request.FieldAction == GuardFieldAction::None)
            return;
          auto &Destination = Request.FieldAction == GuardFieldAction::Add
                                  ? Pending
                                  : PendingContexts;
          if (std::none_of(Destination.begin(), Destination.end(), Same)) {
            Destination.push_back(Field);
            HasCandidates = true;
          }
          // Recover a lost return cell with both the advancing address and
          // its predecessor guards in the same fresh attempt. Delaying the
          // guard's context until a second failure can exhaust contexts on
          // an otherwise bounded pointer loop.
          if (Attempt.needsNativeReturnStoreRefinement() &&
              Request.FieldAction == GuardFieldAction::Add &&
              std::none_of(PendingContexts.begin(), PendingContexts.end(),
                           Same))
            PendingContexts.push_back(Field);
        };
        if (std::get<2>(Demand))
          Add(Refinement.Registers, Refinement.PendingContextRegisters,
              SymRegisterRange{Offset, Bytes});
        else
          Add(Refinement.Slots, Refinement.PendingContextSlots,
              SpecializationFrameSlot{static_cast<int64_t>(Offset), Bytes});
        if (Request.ProducerBits) {
          Refinement.PendingProducerDemands[Demand] |= Request.ProducerBits;
          HasCandidates = true;
        }
        const uint64_t RawCount = Effective.ControlRegisters.size() +
                                  Effective.ControlFrameSlots.size() +
                                  Refinement.Registers.size() +
                                  Refinement.Slots.size();
        if (RawCount > uint64_t{36} * Options.MaxControlFields) {
          Refinement.exceedFieldBudget();
          break;
        }
      }
      if (!Refinement.BudgetExceeded &&
          canonicalControlCount(
              Effective, Refinement, Options.ControlRegisters.size(),
              Options.ControlFrameSlots.size()) > Options.MaxControlFields)
        Refinement.exceedFieldBudget();
    };
    if (((Result.Status == SpecializationStatus::Unsupported &&
          !Attempt.needsRuntimeValidityRefinement()) ||
         (Result.Status == SpecializationStatus::UnresolvedControl &&
          Attempt.needsNativeReturnStoreRefinement())) &&
        !Refinement.BudgetExceeded)
      ActivateGuardDemands();
    // An exhaustive finite transfer already supplies a useful abstraction.
    // Expanding all its producers eagerly can consume the field budget on
    // ordinary runtime inputs while another unresolved field needs precision.
    // Only fall back to these dependencies after immediate refinement stalls.
    // The saved requests contain entry locations, never symbolic identities
    // or values from the failed attempt.
    if (!HasCandidates && !Refinement.BudgetExceeded) {
      for (const auto &[Demand, Carrier] : Refinement.DeferredProducerDemands) {
        const bool Register = std::get<2>(Demand);
        const auto &[Offset, Bytes, Bits] = Carrier;
        const auto Add = [&](auto &Pending, const auto &Existing,
                             const auto &Field) {
          const auto Same = [&](const auto &Other) {
            return Field.Offset == Other.Offset && Field.Bytes == Other.Bytes;
          };
          if (std::any_of(Existing.begin(), Existing.end(), Same) ||
              std::any_of(Pending.begin(), Pending.end(), Same))
            return;
          Pending.push_back(Field);
          const uint64_t RawCount = Effective.ControlRegisters.size() +
                                    Effective.ControlFrameSlots.size() +
                                    Refinement.Registers.size() +
                                    Refinement.Slots.size();
          if (RawCount > uint64_t{36} * Options.MaxControlFields)
            Refinement.exceedFieldBudget();
        };
        if (Register)
          Add(Refinement.Registers, Effective.ControlRegisters,
              SymRegisterRange{Offset, Bytes});
        else
          Add(Refinement.Slots, Effective.ControlFrameSlots,
              SpecializationFrameSlot{static_cast<int64_t>(Offset), Bytes});
        Refinement.PendingProducerDemands[Demand] |= Bits;
        if (Refinement.BudgetExceeded)
          break;
      }
      if (canonicalControlCount(
              Effective, Refinement, Options.ControlRegisters.size(),
              Options.ControlFrameSlots.size()) > Options.MaxControlFields)
        Refinement.exceedFieldBudget();
      HasCandidates |= !Refinement.PendingProducerDemands.empty();
    }
    // A widened guard can also cause an unknown indirect target or a runtime
    // validity failure. First exhaust the value's immediate and deferred
    // producers; even selecting guards consumes the shared discovery budget.
    // A fresh attempt must still prove the transition valid or its arm dead.
    if (!HasCandidates && !Refinement.BudgetExceeded &&
        (Result.Status == SpecializationStatus::UnresolvedControl ||
         Attempt.needsRuntimeValidityRefinement())) {
      Attempt.refineFailureGuards();
      Result.DiscoveryVisits = Refinement.Visits;
      if (!Refinement.BudgetExceeded)
        ActivateGuardDemands();
    }
    if (Refinement.BudgetExceeded ||
        (HasCandidates &&
         Result.ControlRefinements >= Options.MaxControlRefinements)) {
      Result.Status = SpecializationStatus::BudgetExceeded;
      if (Refinement.FieldBudgetExceeded)
        Result.Diagnostic = "control-state field budget exhausted";
      else if (Refinement.BudgetExceeded)
        Result.Diagnostic = "control-state dependency budget exhausted";
      else
        Result.Diagnostic = "control-state refinement count budget exhausted";
      return Finish();
    }
    if (!HasCandidates) {
      bool Partitioned = false;
      Result = Attempt.refineRegisterPartition(std::move(Result), Partitioned);
      if (Partitioned)
        continue;
      if (Result.Status == SpecializationStatus::BudgetExceeded)
        return Finish();
      // Frame masks are optional precision nominations gathered throughout
      // the attempted graph. A business value can nominate a wide mask with
      // no bearing on the failed address, transfer or guard. Give actual
      // control dependencies their bounded retry before partitioning every
      // entry residue (or rejecting an incidental over-budget candidate).
      // Retain the nominations: an aligned pointer may have lost its root
      // relation at an earlier projection before the required use fails.
      if (TryFramePartition())
        continue;
      if (Result.Status == SpecializationStatus::BudgetExceeded)
        return Finish();
      Result = Attempt.refineTargetContexts(std::move(Result), Partitioned);
      if (Partitioned)
        continue;
      if (TryFiniteGuards())
        continue;
      return Finish();
    }
    Result = Attempt.closeProducerDemands(std::move(Result));
    if (Result.Status == SpecializationStatus::BudgetExceeded ||
        Result.Status == SpecializationStatus::InvalidInput)
      return Finish();
    // Rebuild field IDs only at the fresh-graph boundary. Persistent producer
    // demands retain their original locations and masks, so a later wider
    // carrier can replace earlier ordinary subranges without dropping bits.
    // Manual, context, and direct-memory ranges retain their exact identity.
    Effective.ControlRegisters = canonicalControlFields(
        Effective.ControlRegisters, Refinement.Registers,
        Options.ControlRegisters.size(), Refinement.ContextRegisters,
        Refinement.PendingContextRegisters, Refinement.AddressRegisters);
    Effective.ControlFrameSlots = canonicalControlFields(
        Effective.ControlFrameSlots, Refinement.Slots,
        Options.ControlFrameSlots.size(), Refinement.ContextSlots,
        Refinement.PendingContextSlots, Refinement.AddressSlots);
    Result.DiscoveredControlFields +=
        Refinement.Registers.size() + Refinement.Slots.size();
    Refinement.ContextRegisters.insert(
        Refinement.ContextRegisters.end(),
        Refinement.PendingContextRegisters.begin(),
        Refinement.PendingContextRegisters.end());
    Refinement.ContextSlots.insert(Refinement.ContextSlots.end(),
                                   Refinement.PendingContextSlots.begin(),
                                   Refinement.PendingContextSlots.end());
    Result.DiscoveredContextFields +=
        Refinement.PendingContextRegisters.size() +
        Refinement.PendingContextSlots.size();
    for (const auto &[Demand, Bits] : Refinement.PendingProducerDemands)
      Refinement.ProducerDemands[Demand] |= Bits;
    ++Result.ControlRefinements;
    Refinement.PendingProducerDemands.clear();
    Refinement.PendingContextRegisters.clear();
    Refinement.PendingContextSlots.clear();
    Refinement.Registers.clear();
    Refinement.Slots.clear();
    Refinement.PrecisionFailure = false;
    // Top joined with a new relation remains Top: retaining the old graph
    // would never recover the lost precision. Field IDs and all symbolic
    // identities are rebuilt together; failed residuals/witnesses stay empty.
  }
}

} // namespace neverd::analysis
