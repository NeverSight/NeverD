//===- MedStackAlignment.cpp - Proven entry-stack alignment -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Entry-stack offset proofs and alignment rewrites.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedStackAlignment.h"

#include "../../../safety/StackSlotFlow.h"
#include "../../AffineFrameState.h"
#include "../MedMemoryGuard.h"
#include "MedEntryStackOffsets.h"
#include "MedIndependentEntry.h"
#include "MedScalarBounds.h"
#include "MedScalarSelectRange.h"
#include "MedStackRecurrence.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedIntegerReturnRange.h"
#include "neverd/ir/med/MedProvenStackOffsets.h"
#include "neverd/ir/med/X86/X86RegistrationFrame.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {

using Key = std::tuple<MedVar::VarKind, int, int>;

Key key(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer}; }

bool sameOccurrence(const MedVar &A, const MedVar &B) {
  return key(A) == key(B) && A.Size == B.Size && A.TheArch == B.TheArch &&
         A.RenameTag == B.RenameTag &&
         (A.Kind != MedVar::Reg || A.RegOff == B.RegOff);
}

struct AlignmentResult {
  unsigned BaseIndex = 0;
  uint64_t Remainder = 0;
  int64_t Offset = 0;
};

struct AlignmentMask {
  unsigned BaseIndex = 0;
  uint64_t Alignment = 0;
};

std::optional<AlignmentMask> alignmentMask(const MedOp &Op,
                                           unsigned PointerSize) {
  if ((PointerSize != 4 && PointerSize != 8) || Op.Opcode != NdOp::INT_AND ||
      Op.NumInputs != 2 || Op.Output.Size != PointerSize ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Op.IntrinsicOutputs.empty())
    return std::nullopt;
  for (unsigned I = 0; I != 2; ++I) {
    const MedVar &Base = Op.Inputs[I];
    const MedVar &Mask = Op.Inputs[I ^ 1u];
    if (Base.isConst() || Base.Size != PointerSize || !Mask.isConst() ||
        Mask.Size != PointerSize || isAddressProvenance(Mask.Provenance))
      continue;
    const uint64_t WidthMask =
        PointerSize == 4 ? uint64_t{UINT32_MAX} : UINT64_MAX;
    if (Mask.ConstVal == 0 || (Mask.ConstVal & ~WidthMask))
      continue;
    const uint64_t Cleared = ~Mask.ConstVal & WidthMask;
    const uint64_t Alignment = Cleared + 1;
    if (Cleared && Alignment && (Alignment & (Alignment - 1)) == 0)
      return AlignmentMask{I, Alignment};
  }
  return std::nullopt;
}

unsigned definitionCapacity(const MedFunc &Func) {
  unsigned Count = 0;
  for (const MedBlock &Block : Func.Blocks) {
    Count += Block.Phis.size();
    for (const MedOp &Op : Block.Ops)
      if (!Op.Output.isConst() && Op.Output.Size != 0)
        ++Count;
  }
  return Count;
}

class StackOffsetProof {
  struct CompletedProof {
    MedVar Occurrence;
    int64_t Offset;
    size_t Steps;
    unsigned Depth;
  };

  struct ValueDefinition {
    const MedOp *Op = nullptr;
    const PhiNode *Join = nullptr;
    bool Ambiguous = false;
    size_t ActiveContext = 0;
    /// This definition's number among the proof's definitions.
    unsigned Index = 0;
    bool EntryChecked = false;
    bool EntryLiveIn = false;
    std::optional<int64_t> ProvenOffset;
    std::optional<EntryStackOffsetRange> ProvenRange;
  };

public:
  /// \p FollowJoins also takes a join whose incoming offsets agree, and an
  /// entry stack pointer no operation defines, which SSA makes the incoming
  /// value.  The alignment rewrite keeps the stricter proof.
  StackOffsetProof(const MedFunc &Func, Arch Architecture, BinaryFormat Format,
                   StackEntryKind Entry, bool FollowJoins = false,
                   llvm::ArrayRef<ProvenStackOffset> Seeds = {},
                   bool OnlySeededRoots = false,
                   llvm::ArrayRef<ProvenStackOffsetRange> RangeSeeds = {},
                   const MedCallReturnRanges *CallReturns = nullptr,
                   const BinaryImage *RangeImage = nullptr)
      : Func(Func), TRI(getTargetRegInfo(Architecture)),
        AddressBytes(TRI.addressRegisterBytes()), Architecture(Architecture),
        Format(Format), Entry(Entry), FollowJoins(FollowJoins),
        OnlySeededRoots(OnlySeededRoots), Definitions(definitionCapacity(Func)),
        JointFrame(JointWork,
                   guaranteedEntryStackAlignment(Architecture, Format, Entry),
                   syntheticEntryStackResidue(Architecture, Format, Entry)),
        CallReturns(CallReturns), RangeImage(RangeImage) {
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis) {
        auto &Definition = Definitions[key(Phi.Output)];
        if (!FollowJoins || Definition.Join || Definition.Op)
          Definition.Ambiguous = true;
        else
          Definition.Join = &Phi;
      }
      for (const MedOp &Op : Block.Ops) {
        if (Op.Output.isConst() || Op.Output.Size == 0)
          continue;
        auto &Definition = Definitions[key(Op.Output)];
        if (Definition.Op || Definition.Join)
          Definition.Ambiguous = true;
        if (!Definition.Op)
          Definition.Op = &Op;
      }
    }
    unsigned Number = 0;
    for (auto &Numbered : Definitions)
      Numbered.second.Index = Number++;
    for (const auto &Seed : Seeds) {
      if (!Seed.Definition)
        continue;
      const auto Found = Definitions.find(key(Seed.Definition->Output));
      if (Found == Definitions.end() || Found->second.Ambiguous ||
          Found->second.Op != Seed.Definition || Seed.Definition->Dead ||
          Seed.Definition->Output.Size != AddressBytes ||
          !fitsPointerOffset(Seed.Offset))
        continue;
      auto &Definition = Found->second;
      if (Definition.ProvenOffset && Definition.ProvenOffset != Seed.Offset)
        Definition.Ambiguous = true;
      else
        Definition.ProvenOffset = Seed.Offset;
    }
    for (const auto &Seed : RangeSeeds) {
      if (bool(Seed.Definition) == bool(Seed.Join) ||
          Seed.Range.Min > Seed.Range.Max ||
          !fitsPointerOffset(Seed.Range.Min) ||
          !fitsPointerOffset(Seed.Range.Max))
        continue;
      const MedVar &Output =
          Seed.Definition ? Seed.Definition->Output : Seed.Join->Output;
      const auto Found = Definitions.find(key(Output));
      if (Found == Definitions.end() || Found->second.Ambiguous ||
          Output.Size != AddressBytes ||
          (Seed.Definition &&
           (Found->second.Op != Seed.Definition || Seed.Definition->Dead)) ||
          (Seed.Join && Found->second.Join != Seed.Join))
        continue;
      auto &Definition = Found->second;
      if (Definition.ProvenRange &&
          (Definition.ProvenRange->Min != Seed.Range.Min ||
           Definition.ProvenRange->Max != Seed.Range.Max))
        Definition.Ambiguous = true;
      else
        Definition.ProvenRange = Seed.Range;
    }
  }

  StackOffsetProof(const StackOffsetProof &) = delete;
  StackOffsetProof &operator=(const StackOffsetProof &) = delete;

  std::optional<AlignmentResult> alignment(const MedOp &Op,
                                           unsigned Depth = 0) {
    if (Depth == 0)
      Steps = 0;
    const auto Mask = alignmentMask(Op, AddressBytes);
    if (!Mask || Mask->Alignment >
                     guaranteedEntryStackAlignment(Architecture, Format, Entry))
      return std::nullopt;
    auto Offset = resolve(Op.Inputs[Mask->BaseIndex], Depth + 1);
    if (!Offset)
      return std::nullopt;
    const uint64_t Remainder =
        (uint64_t(*Offset) +
         syntheticEntryStackResidue(Architecture, Format, Entry)) &
        (Mask->Alignment - 1);
    auto Aligned = safety::detail::checkedStackOffset(
        *Offset, static_cast<int64_t>(Remainder), true);
    if (!Aligned || !fitsPointerOffset(*Aligned))
      return std::nullopt;
    return AlignmentResult{Mask->BaseIndex, Remainder, *Aligned};
  }

  bool realignmentRoot(const MedOp &Op,
                       const std::set<const MedOp *> &EarlierEntryOps) {
    const auto Mask = alignmentMask(Op, AddressBytes);
    if (!Mask || Op.Output.Kind != MedVar::Reg ||
        Op.Output.TheArch != Architecture ||
        Op.Output.RegOff != TRI.StackPointer ||
        Op.RegistrationRoot != MedOp::RegistrationRootKind::None)
      return false;
    const auto Definition = Definitions.find(key(Op.Output));
    if (Definition == Definitions.end() || Definition->second.Ambiguous ||
        Definition->second.Op != &Op)
      return false;
    AllowedDefinitions = &EarlierEntryOps;
    return offset(Op.Inputs[Mask->BaseIndex]).has_value();
  }

  /// The offset of \p Value from the authenticated entry stack pointer.
  /// resolve() proves the inputs of a join one inside another. It charges
  /// each way to a shared input again, so a run of joins, such as the one
  /// every protected scope of a function adds to its frame pointer, uses up
  /// its allowance, and it gives up on a definition it meets again inside its
  /// own proof, as the loops of a parser, whose states all join the stack
  /// pointer, make it do. cyclicStackOffset() answers for both.
  std::optional<int64_t> offset(const MedVar &Value) {
    Steps = 0;
    llvm::SaveAndRestore Exact(ExactQuery, true);
    if (const auto Offset = resolve(Value, 0))
      return Offset;
    return FollowJoins && !OnlySeededRoots && !AllowedDefinitions
               ? cyclicStackOffset(Value)
               : std::nullopt;
  }

  std::optional<EntryStackOffsetProof::Alternatives>
  fixedAlternatives(const MedVar &Value) {
    // Follow only transparent edges. An arithmetic step must be exact even
    // if the recurrence it belongs to has finite bounds.
    Steps = 0;
    bool HasCycle = false;
    EntryStackOffsetProof::Alternatives Result;
    const auto Edges = phiComponentBoundaries(
        Value, 0, HasCycle, /*RangeQuery=*/false, &Result.Joins);
    if (!Edges)
      return std::nullopt;
    llvm::SaveAndRestore Exact(ExactQuery, true);
    for (const auto &[Arg, Depth] : *Edges) {
      const auto At = resolve(Arg, Depth);
      if (!At)
        return std::nullopt;
      Result.Offsets.push_back(*At);
    }
    auto &Offsets = Result.Offsets;
    llvm::sort(Offsets);
    Offsets.erase(std::unique(Offsets.begin(), Offsets.end()), Offsets.end());
    return Result;
  }

  std::optional<int64_t> cyclicStackOffset(const MedVar &Value) {
    const auto Joint = jointStackOffset(Value);
    return Joint && !Joint->Anchor ? std::optional(Joint->Offset)
                                   : std::nullopt;
  }

  bool samePrivateSlot(const MedVar &A, const MedVar &B, uint16_t Bytes) {
    if (const auto Exact = offset(A))
      return *Exact <= -int64_t(Bytes) && offset(B) == Exact;
    // offset() has already solved the affine equations. Equal bounds alone
    // would let two unrelated realignments stand for the same stack word.
    const auto Left = jointStackOffset(A);
    if (!Left || !Left->Anchor)
      return false;
    const auto Range = bounds(*Left);
    if (!Range || Range->Max > -int64_t(Bytes))
      return false;
    const auto Right = jointStackOffset(B);
    return Right && Left->Anchor == Right->Anchor &&
           Left->Offset == Right->Offset;
  }

private:
  /// Where the joint equations put a value: at \p Offset from the entry
  /// stack pointer, or from the \p Anchor a realignment of it made.
  struct JointOffset {
    int64_t Offset = 0;
    uint32_t Anchor = 0;
  };

  /// The bounds of \p Joint from the entry stack pointer, both of which the
  /// native width must hold.
  std::optional<EntryStackOffsetRange> bounds(const JointOffset &Joint) const {
    const auto Anchor = JointFrame.anchorBounds(Joint.Anchor);
    if (!Anchor)
      return std::nullopt;
    const auto Lower =
        safety::detail::checkedStackOffset(Anchor->first, Joint.Offset, false);
    const auto Upper =
        safety::detail::checkedStackOffset(Anchor->second, Joint.Offset, false);
    if (!Lower || !Upper || !fitsPointerOffset(*Lower) ||
        !fitsPointerOffset(*Upper))
      return std::nullopt;
    return EntryStackOffsetRange{*Lower, *Upper};
  }

  std::optional<EntryStackOffsetRange> jointRange(const MedVar &Value) {
    if (!FollowJoins || OnlySeededRoots || AllowedDefinitions)
      return std::nullopt;
    const auto Joint = jointStackOffset(Value);
    return Joint ? bounds(*Joint) : std::nullopt;
  }

  // A join of SP versions may close over several overlapping loops, each
  // with different outgoing stack arguments. Solve the reachable equations
  // together: all incoming edges must agree, every component needs an entry
  // origin, and even an adjustment cancelled later must fit the pointer.
  // A realignment the entry's own alignment does not settle starts an origin
  // of its own, whose distance from the entry stack pointer is only bounded.
  // One solution answers for every value of its system, so all queries of a
  // function visit each definition once; a system over the limit refuses its
  // values.
  std::optional<JointOffset> jointStackOffset(const MedVar &Root) {
    if (const MedVar *Native = containedAddress(Root))
      return jointStackOffset(*Native);
    using Frame = detail::AffineFrameState;
    JointWork = {kMaxJointSteps, true};
    JointFrame.clearEquations();
    auto &Remaining = JointWork.Remaining;
    auto &Complete = JointWork.Complete;
    auto &Charge = JointWork;
    auto &State = JointFrame;
    llvm::DenseMap<Key, Frame::Result> Nodes;
    llvm::SmallVector<std::pair<ValueDefinition *, Frame::Result>, 16> Pending;
    auto Input = [&](const MedVar &V) {
      if (!Charge(1) || V.Size != AddressBytes ||
          (V.Kind != MedVar::Reg && V.Kind != MedVar::Temp))
        return Frame::invalid();
      const auto K = key(V);
      const auto It = Definitions.find(K);
      auto *Def = It == Definitions.end() ? nullptr : &It->second;
      if (Def && Def->Ambiguous)
        return Frame::invalid();
      if (V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer &&
          authenticatedEntryLiveIn(V, Def))
        return Frame::constant(0);
      if (!Def || (!Def->Join && !Def->Op) ||
          !sameOccurrence(Def->Join ? Def->Join->Output : Def->Op->Output, V))
        return Frame::invalid();
      if (const auto Known = JointOffsets.find(K); Known != JointOffsets.end())
        return Known->second ? Frame::anchored(Known->second->Anchor,
                                               Known->second->Offset)
                             : Frame::invalid();
      auto [At, New] = Nodes.try_emplace(K);
      if (New) {
        At->second = State.reference();
        Pending.emplace_back(Def, At->second);
      }
      return At->second;
    };
    auto Transfer = [&](const ValueDefinition &Def) {
      if (const auto *Phi = Def.Join) {
        if (Phi->ExceptionalEntry || Phi->Args.size() > Remaining)
          return Frame::invalid();
        llvm::SmallVector<Frame::Result, 4> Inputs;
        for (const auto &Edge : Phi->Args)
          Inputs.push_back(Input(Edge.second));
        return State.merge(Inputs);
      }
      const auto &Op = *Def.Op;
      if (Op.Dead || Op.RegistrationRoot != MedOp::RegistrationRootKind::None ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !Op.IntrinsicOutputs.empty())
        return Frame::invalid();
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
        return Input(Op.Inputs[0]);
      Steps = 0;
      if (const MedVar *Native = nativeAddressRoundTrip(Op))
        return Input(*Native);
      if (const auto Mask = alignmentMask(Op, AddressBytes))
        return State.align(Input(Op.Inputs[Mask->BaseIndex]), Mask->Alignment);
      if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
          Op.NumInputs != 2)
        return Frame::invalid();
      const unsigned Base =
          Op.Opcode == NdOp::INT_ADD && Op.Inputs[0].isConst() ? 1 : 0;
      const auto &Amount = Op.Inputs[1 - Base];
      const auto Delta = safety::detail::signedStackConstant(Amount);
      // A narrow immediate as in resolve(): only a nonnegative one has the
      // same value under either extension.
      if (!Delta || !stableScalarConstant(Amount) ||
          (Amount.Size != AddressBytes &&
           (Amount.Size > AddressBytes || *Delta < 0)))
        return Frame::invalid();
      return State.adjust(Input(Op.Inputs[Base]), *Delta,
                          Op.Opcode == NdOp::INT_SUB);
    };
    const auto Result = Input(Root);
    while (Complete && !Pending.empty()) {
      auto [Def, Node] = Pending.pop_back_val();
      State.define(Node, Transfer(*Def));
    }
    const auto Answer =
        [&](const Frame::Result &Node) -> std::optional<JointOffset> {
      const auto At = Complete ? State.value(Node) : Frame::invalid();
      if (At.K != Frame::Kind::Value || !Complete)
        return std::nullopt;
      return JointOffset{At.Offset, At.Anchor};
    };
    if (Result.K != Frame::Kind::Reference)
      return Answer(Result);
    // Solving charges too: ask for the root before any answer is kept.
    Answer(Result);
    if (AddressBytes < 8)
      for (const auto &Entry : Nodes)
        if (const auto Offset = Answer(Entry.second);
            Offset && !bounds(*Offset))
          Complete = false;
    for (const auto &Entry : Nodes)
      JointOffsets.try_emplace(Entry.first, Answer(Entry.second));
    return JointOffsets.lookup(key(Root));
  }

public:
  // 68000 word and long accesses both require even addresses. The
  // intrinsic carries a zero-extended address. Prove the low bits in
  // the original address space, before the synthetic frame is allocated.
  bool satisfiedStackCheck(const MedOp &Op) {
    if (Architecture != Arch::M68K || Op.Dead || Op.NumInputs != 3 ||
        !isMemoryPreservingGuard(Op, Architecture) ||
        Op.Inputs[0].ConstVal != uint64_t(Intrinsic::RequireAligned))
      return false;
    const uint64_t Alignment = Op.Inputs[2].ConstVal;
    if (Alignment > guaranteedEntryStackAlignment(Architecture, Format, Entry))
      return false;
    const auto &Address = Op.Inputs[1];
    const auto It = Definitions.find(key(Address));
    if (It == Definitions.end() || It->second.Ambiguous)
      return false;
    const auto *Ext = It->second.Op;
    if (!Ext || Ext->Dead || !sameOccurrence(Ext->Output, Address) ||
        Ext->Opcode != NdOp::INT_ZEXT || Ext->NumInputs != 1 ||
        Ext->Inputs[0].Size != AddressBytes)
      return false;
    const auto Delta = offset(Ext->Inputs[0]);
    return Delta && ((uint64_t(*Delta) +
                      syntheticEntryStackResidue(Architecture, Format, Entry)) &
                     (Alignment - 1)) == 0;
  }

  std::optional<int64_t> independentOffset(const MedVar &Value) {
    // Keep a root query's budget and cycle state independent of earlier roots.
    // Active definitions and assumptions are restored by the traversal itself.
    Completed.clear();
    FailedRoots.clear();
    FailedRootDefinitions = 0;
    ContextUses = 0;
    Deepest = 0;
    CycleHit = false;
    return offset(Value);
  }

  /// The bounds of \p Value's offset from the entry stack pointer. The joint
  /// equations answer for a value at a constant distance from a realigned
  /// stack pointer, however many pushes and joins lie between; the nested
  /// proof takes bounded dynamic amounts too.
  std::optional<EntryStackOffsetRange> range(const MedVar &Value) {
    if (const auto Joint = jointRange(Value))
      return Joint;
    Steps = 0;
    return resolveRange(Value, 0);
  }

  std::optional<uint64_t> residue(const MedVar &Value, uint64_t Alignment) {
    Steps = 0;
    return resolveResidue(Value, Alignment, 0);
  }

  /// The largest offset \p Value can have: the longest way to it from exact
  /// offsets through copies, displacements, alignment masks and joins. A
  /// dynamic allocation in a loop has such a bound without a lower one. A
  /// cycle that can raise the offset, or an input with no way from an exact
  /// offset, leaves no bound.
  std::optional<int64_t> upperBound(const MedVar &Value) {
    if (const auto Joint = jointRange(Value))
      return Joint->Max;
    Steps = 0;
    const auto *SavedCallReturns = CallReturns;
    const auto RestoreCalls =
        llvm::scope_exit([&] { CallReturns = SavedCallReturns; });
    if (CallReturns && !CallReturns->empty()) {
      // A nonnegative call result can still move the complete offset across
      // the native signed boundary. Admit new callee facts only when both
      // endpoints fit; otherwise keep the existing local one-sided proof.
      const auto Bounded = resolveRange(Value, 0);
      if (Steps > kMaxProofSteps)
        return std::nullopt;
      if (Bounded)
        return Bounded->Max;
      CallReturns = nullptr;
    }
    struct Node;
    struct Edge {
      Node *From;
      int64_t Delta;
    };
    struct Node {
      std::optional<int64_t> Bound;
      std::vector<Edge> In;
      MedVar Occurrence;
      bool Exact = false;
      bool Expanded = false;
      bool Ordered = false;
    };
    std::map<Key, Node> Nodes;
    std::vector<MedVar> Work{Value};
    while (!Work.empty()) {
      const MedVar Current = Work.back();
      Work.pop_back();
      if (++Steps > kMaxProofSteps || Current.Size != AddressBytes ||
          (Current.Kind != MedVar::Reg && Current.Kind != MedVar::Temp))
        return std::nullopt;
      const Key K = key(Current);
      Node &N = Nodes[K];
      if (N.Expanded)
        continue;
      N.Expanded = true;
      N.Occurrence = Current;
      if (const auto Known = UpperBounds.find(K);
          Known != UpperBounds.end() &&
          sameOccurrence(Known->second.first, Current)) {
        N.Bound = Known->second.second;
        N.Exact = true;
        continue;
      }
      const auto Found = Definitions.find(K);
      ValueDefinition *Definition =
          Found == Definitions.end() ? nullptr : &Found->second;
      if (Definition && Definition->Ambiguous)
        return std::nullopt;
      // Only the entry stack pointer and proven seeds have an offset of their
      // own. Every other value is reached through the graph, so a join many
      // ways share is visited once instead of proved again for each way in.
      if (!OnlySeededRoots && Current.Kind == MedVar::Reg &&
          Current.RegOff == TRI.StackPointer &&
          authenticatedEntryLiveIn(Current, Definition)) {
        N.Bound = 0;
        N.Exact = true;
        continue;
      }
      if (!Definition)
        return std::nullopt;
      if (Definition->ProvenOffset && Definition->Op &&
          sameOccurrence(Definition->Op->Output, Current)) {
        N.Bound = Definition->ProvenOffset;
        N.Exact = true;
        continue;
      }
      if (Definition->ProvenRange) {
        const MedVar &Output =
            Definition->Op ? Definition->Op->Output : Definition->Join->Output;
        if (!sameOccurrence(Output, Current))
          return std::nullopt;
        N.Bound = Definition->ProvenRange->Max;
        N.Exact = true;
        continue;
      }
      const auto Follow = [&](const MedVar &From, int64_t Delta) {
        N.In.push_back({&Nodes[key(From)], Delta});
        Work.push_back(From);
      };
      if (Definition->Join) {
        const PhiNode &Phi = *Definition->Join;
        if (!sameOccurrence(Phi.Output, Current) || Phi.Args.empty() ||
            Phi.ExceptionalEntry)
          return std::nullopt;
        for (const auto &[Pred, Arg] : Phi.Args)
          Follow(Arg, 0);
        continue;
      }
      const MedOp *Op = Definition->Op;
      if (!Op || !sameOccurrence(Op->Output, Current) || Op->Dead ||
          Op->MemoryOrdering != NdMemoryOrdering::None ||
          Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !Op->IntrinsicOutputs.empty())
        return std::nullopt;
      // A registration root names its own frame coordinate.
      if (Op->RegistrationRoot != MedOp::RegistrationRootKind::None) {
        const auto Exact = resolve(Current, 0);
        if (!Exact)
          return std::nullopt;
        N.Bound = *Exact;
        N.Exact = true;
        continue;
      }
      if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1) {
        Follow(Op->Inputs[0], 0);
        continue;
      }
      if (const MedVar *Native = nativeAddressRoundTrip(*Op)) {
        Follow(*Native, 0);
        continue;
      }
      // Clearing low bits only lowers the address.
      if (const auto Mask = alignmentMask(*Op, AddressBytes)) {
        Follow(Op->Inputs[Mask->BaseIndex], 0);
        continue;
      }
      if ((Op->Opcode != NdOp::INT_ADD && Op->Opcode != NdOp::INT_SUB) ||
          Op->NumInputs != 2)
        return std::nullopt;
      const bool Subtract = Op->Opcode == NdOp::INT_SUB;
      const unsigned BaseIndex = !Subtract && Op->Inputs[0].isConst() ? 1 : 0;
      const MedVar &Delta = Op->Inputs[1 - BaseIndex];
      if (Delta.Size != AddressBytes)
        return std::nullopt;
      // A proven allocation lowers its base by a nonnegative amount.
      if (Subtract && BaseIndex == 0 && Allocations.count(Op)) {
        Follow(Op->Inputs[BaseIndex], 0);
        continue;
      }
      const auto Displacement = scalarRange(Delta, 1);
      if (Steps > kMaxProofSteps)
        return std::nullopt;
      if (Displacement.getUnsignedMax().isNegative()) {
        if (!stableScalarConstant(Delta) || !Displacement.isSingleElement())
          return std::nullopt;
        // SUB SP, -N cleans up outgoing arguments just like ADD SP, N, and
        // ADD SP, -N allocates just like SUB SP, N. Keep the first as a
        // rising edge, not a new root: the complete cycle must still prove
        // that every way back balances the pushes.
        const auto Step = safety::detail::checkedStackOffset(
            0, Displacement.getUnsignedMax().getSExtValue(), Subtract);
        if (!Step || !fitsPointerOffset(*Step))
          return std::nullopt;
        Follow(Op->Inputs[BaseIndex], *Step);
        continue;
      }
      const int64_t Raise =
          Subtract ? -int64_t(Displacement.getUnsignedMin().getZExtValue())
                   : int64_t(Displacement.getUnsignedMax().getZExtValue());
      Follow(Op->Inputs[BaseIndex], Raise);
    }
    // Take a value after the ones it is reached from, as far as no loop
    // forbids it: pushes, pops and joins then settle in one round.
    Node &Root = Nodes.at(key(Value));
    std::vector<Node *> Order;
    std::vector<std::pair<Node *, size_t>> Path{{&Root, 0}};
    Root.Ordered = true;
    while (!Path.empty()) {
      auto &[N, Next] = Path.back();
      if (Next == N->In.size()) {
        Order.push_back(N);
        Path.pop_back();
        continue;
      }
      Node *From = N->In[Next++].From;
      if (!From->Ordered) {
        From->Ordered = true;
        Path.emplace_back(From, 0);
      }
    }
    // Relax every way in until nothing rises. Without a cycle that raises the
    // offset this settles within one round per value.
    bool Changed = true;
    for (size_t Round = 0; Changed; ++Round) {
      if (Round > Nodes.size())
        return std::nullopt;
      Changed = false;
      for (Node *N : Order) {
        if (N->Exact)
          continue;
        for (const Edge &E : N->In) {
          if (++Steps > kMaxProofSteps)
            return std::nullopt;
          if (!E.From->Bound)
            continue;
          const auto Raised = safety::detail::checkedStackOffset(
              *E.From->Bound, E.Delta, false);
          if (!Raised || !fitsPointerOffset(*Raised))
            return std::nullopt;
          if (!N->Bound || *Raised > *N->Bound) {
            N->Bound = Raised;
            Changed = true;
          }
        }
      }
    }
    for (const Node *N : Order)
      for (const Edge &E : N->In)
        if (!E.From->Bound)
          return std::nullopt;
    // Each value reached has every way into it here, so its bound is its own
    // whichever query asks.
    for (const auto &[K, N] : Nodes)
      UpperBounds.insert_or_assign(K, std::pair{N.Occurrence, *N.Bound});
    return Root.Bound;
  }

  llvm::ConstantRange scalar(const MedVar &Value,
                             const MedBlock *At = nullptr) {
    if (At)
      if (auto Constraint = entryConstraint(*At)) {
        ScalarConstraints.push_back(std::move(*Constraint));
        const auto Clear =
            llvm::scope_exit([&] { ScalarConstraints.pop_back(); });
        return scalar(Value);
      }
    const auto Range = scalarRange(Value, 0);
    return Steps > kMaxProofSteps ? llvm::ConstantRange(Value.Size * 8, true)
                                  : Range;
  }

  // Fold only the displacement of a proved entry-frame allocation. The
  // original load and any divide fault guard retain their own effects.
  void simplifyAllocation(MedOp &Op, llvm::ArrayRef<MedOp> Prefix,
                          int64_t &FrameSize) {
    if (Op.Opcode != NdOp::INT_SUB || Op.NumInputs != 2 || Op.Dead ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op.IntrinsicOutputs.empty() || Op.Output.Kind != MedVar::Reg ||
        Op.Output.RegOff != TRI.StackPointer ||
        Op.Output.Size != AddressBytes || Op.Inputs[0].Size != AddressBytes ||
        Op.Inputs[1].Size != AddressBytes || Op.Inputs[1].isConst() ||
        Func.AnalystStackFrame || Func.SkippedSSA)
      return;
    const auto Base = offset(Op.Inputs[0]);
    if (!Base || *Base > 0 || *Base < -limits::ir::kSourceStackFrameMaxFrame)
      return;
    llvm::SaveAndRestore Active(AllocationPrefix, Prefix);
    const auto Size = scalar(Op.Inputs[1]);
    const auto *Exact = Size.getSingleElement();
    if (Exact && Exact->ule(limits::ir::kSourceStackFrameMaxFrame + *Base)) {
      Op.Inputs[1] = MedVar::makeConst(Exact->getZExtValue(), AddressBytes,
                                       ConstantAddressProvenance::Scalar);
      // Both C routes allocate storage from this extent, including outgoing
      // pointers into the allocation whose only consumer is another call.
      FrameSize = std::max(FrameSize, Exact->getSExtValue() - *Base);
    }
  }

private:
  llvm::ArrayRef<MedOp> AllocationPrefix;

  // The first preceding write must define precisely these bytes. Only
  // address arithmetic may separate it from the load. Do not project this
  // local memory fact through calls, aliases or control-flow joins.
  std::optional<MedVar> allocationReload(const MedOp &Load, unsigned Depth) {
    if (AllocationPrefix.empty() || Func.FrameSize <= 0 ||
        Load.NumInputs != 1 || Load.Output.Size > AddressBytes)
      return std::nullopt;
    const auto Address = resolve(Load.Inputs[0], Depth + 1);
    if (!Address || *Address >= 0 || *Address < -Func.FrameSize ||
        *Address > -static_cast<int64_t>(Load.Output.Size))
      return std::nullopt;
    bool Before = false;
    for (const MedOp &Prev : llvm::reverse(AllocationPrefix)) {
      if (++Steps > kMaxProofSteps)
        break;
      if (!Before) {
        Before = &Prev == &Load;
        continue;
      }
      if (Prev.Dead || Prev.MemoryOrdering != NdMemoryOrdering::None ||
          Prev.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !Prev.IntrinsicOutputs.empty())
        break;
      if (Prev.Opcode == NdOp::COPY || Prev.Opcode == NdOp::INT_ADD ||
          Prev.Opcode == NdOp::INT_SUB)
        continue;
      if (Prev.Opcode == NdOp::STORE && Prev.NumInputs == 2 &&
          Prev.Inputs[1].Size == Load.Output.Size &&
          stableScalarConstant(Prev.Inputs[1]) &&
          resolve(Prev.Inputs[0], Depth + 1) == Address)
        return Prev.Inputs[1];
      break;
    }
    return std::nullopt;
  }

  const std::optional<CountedStackRecurrence> &recurrence(const PhiNode &Phi) {
    const auto K = key(Phi.Output);
    const auto [It, New] = Recurrences.emplace(K, std::nullopt);
    if (New && Steps < kMaxProofSteps) {
      size_t Remaining = kMaxProofSteps - Steps;
      It->second = countedStackRecurrence(Func, Phi, Remaining);
      Steps = kMaxProofSteps - Remaining;
    }
    return It->second;
  }
  std::map<Key, std::optional<CountedStackRecurrence>> Recurrences;

  std::vector<detail::ScalarConstraint> ScalarConstraints;

  // A single ordinary edge is evidence for uses in this block only.
  // Check both successors by address. Their order carries no truth value.
  std::optional<detail::ScalarConstraint>
  entryConstraint(const MedBlock &Block) {
    if (!RangeImage || Func.SkippedSSA || Block.Role != MedBlockRole::Machine ||
        Block.isRuntimeEntry() || Block.Preds.size() != 1 ||
        detail::hasIndependentEntry(Func, Block, *RangeImage))
      return std::nullopt;
    const auto Machine = [&](int Id) -> const MedBlock * {
      if (Id < 0 || size_t(Id) >= Func.Blocks.size())
        return nullptr;
      const auto &B = Func.Blocks[Id];
      return B.Id == Id && B.Role == MedBlockRole::Machine ? &B : nullptr;
    };
    const auto *Pred = Machine(Block.Preds.front());
    if (!Pred || Pred == &Block || Pred->Ops.empty() || Pred->Succs.size() != 2)
      return std::nullopt;
    const auto &Branch = Pred->Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.Dead ||
        Branch.NumInputs != 2 || !Branch.Inputs[0].isConst())
      return std::nullopt;
    const auto *A = Machine(Pred->Succs[0]);
    const auto *B = Machine(Pred->Succs[1]);
    const auto Target = Branch.Inputs[0].ConstVal;
    if (!A || !B || (A != &Block && B != &Block) ||
        (A->StartAddr == Target) == (B->StartAddr == Target))
      return std::nullopt;
    detail::ScalarSelectRange Proof(
        [&](const MedVar &V) { return scalarDefinition(V); }, sameOccurrence,
        [&](const MedVar &V) { return stableScalarConstant(V); }, Steps);
    return Proof.condition(Branch.Inputs[1], Block.StartAddr == Target, 0);
  }

  bool stableScalarConstant(const MedVar &Value) const {
    return Value.isConst() && !isAddressProvenance(Value.Provenance) &&
           !(RangeImage &&
             Value.Provenance == ConstantAddressProvenance::Unknown &&
             RangeImage->isPotentiallyRelocatableAddress(Value.ConstVal));
  }

  std::optional<const MedOp *> scalarDefinition(const MedVar &Value) const {
    if (Value.isConst() || !Value.Size)
      return std::nullopt;
    const auto At = Definitions.find(key(Value));
    if (At == Definitions.end())
      return nullptr;
    const auto &Def = At->second;
    if (Def.Ambiguous)
      return std::nullopt;
    if (Def.Join)
      return sameOccurrence(Def.Join->Output, Value) &&
                     !Def.Join->ExceptionalEntry
                 ? std::optional<const MedOp *>(nullptr)
                 : std::nullopt;
    const MedOp *Op = Def.Op;
    if (!Op || !sameOccurrence(Op->Output, Value) || Op->Dead ||
        Op->MemoryOrdering != NdMemoryOrdering::None ||
        Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op->IntrinsicOutputs.empty())
      return std::nullopt;
    return Op;
  }

  // The n32 ABI passes a sign-extended 32-bit stack pointer in a 64-bit
  // register. Compilers adjust it with ADDIU, whose result is a sign-extended
  // word. Recover the full input for that exact sequence. An arbitrary low
  // slice or a zero extension does not prove a machine stack address.
  const MedVar *n32WordAdjustment(const MedOp &Op, int64_t &Delta) {
    if (!hasMIPS32BitAddressIn64BitGPR(Architecture) ||
        Op.Opcode != NdOp::INT_SEXT || Op.NumInputs != 1 ||
        Op.Output.Size != AddressBytes || Op.Inputs[0].Size != TRI.PointerSize)
      return nullptr;
    const auto Add = scalarDefinition(Op.Inputs[0]);
    if (!Add || !*Add || (*Add)->Opcode != NdOp::INT_ADD ||
        (*Add)->NumInputs != 2 ||
        (AllowedDefinitions && !AllowedDefinitions->count(*Add)))
      return nullptr;
    const unsigned I = (*Add)->Inputs[0].isConst() ? 0 : 1;
    const MedVar &Immediate = (*Add)->Inputs[I];
    const MedVar &Word = (*Add)->Inputs[1 - I];
    if (Word.Size != TRI.PointerSize || Immediate.Size != TRI.PointerSize ||
        !stableScalarConstant(Immediate))
      return nullptr;
    const auto Slice = scalarDefinition(Word);
    if (!Slice || !*Slice || (*Slice)->Opcode != NdOp::SUBBYTES ||
        (*Slice)->NumInputs != 2 || (*Slice)->Inputs[0].Size != AddressBytes ||
        !stableScalarConstant((*Slice)->Inputs[1]) ||
        (*Slice)->Inputs[1].ConstVal != 0 ||
        (AllowedDefinitions && !AllowedDefinitions->count(*Slice)))
      return nullptr;
    Steps += 2;
    Delta = static_cast<int32_t>(Immediate.ConstVal);
    return &(*Slice)->Inputs[0];
  }

  const MedVar *nativeAddressRoundTrip(const MedOp &Op) {
    if (!FollowJoins || AddressBytes != 4 || Op.Dead ||
        Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
        Op.Output.Size != AddressBytes || !stableScalarConstant(Op.Inputs[1]) ||
        Op.Inputs[1].ConstVal != 0 ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op.IntrinsicOutputs.empty())
      return nullptr;
    // LEA returns the low native pointer from a zero-extended address
    // container. Charge the skipped extension and use this same relation in
    // exact, component and one-sided proofs, including loop backedges.
    const MedVar *Native = containedAddress(Op.Inputs[0]);
    return Native && ++Steps <= kMaxProofSteps ? Native : nullptr;
  }

  /// The native pointer in \p Container, the zero-extended 64-bit value a
  /// 32-bit target's memory accesses take it in, or null.
  const MedVar *containedAddress(const MedVar &Container) const {
    if (!FollowJoins || AddressBytes != 4 || Container.Size != sizeof(uint64_t))
      return nullptr;
    const auto Carrier = scalarDefinition(Container);
    return Carrier && *Carrier && (*Carrier)->Opcode == NdOp::INT_ZEXT &&
                   (*Carrier)->NumInputs == 1 &&
                   (*Carrier)->Inputs[0].Size == AddressBytes
               ? &(*Carrier)->Inputs[0]
               : nullptr;
  }

  llvm::ConstantRange scalarSlice(const MedVar &Value, unsigned Offset,
                                  unsigned Bytes, unsigned Depth) {
    const unsigned Bits = Bytes * 8;
    if (++Steps > kMaxProofSteps ||
        Depth > limits::ir::kMedStackAlignmentResolveDepthLimit)
      return llvm::ConstantRange(Bits, true);
    // A low-byte query must not lose its known bytes by first joining the
    // complete value with an unrelated, unconstrained upper register slice.
    const auto Def = scalarDefinition(Value);
    if (Def && *Def) {
      const auto &Op = **Def;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].Size == Value.Size)
        return scalarSlice(Op.Inputs[0], Offset, Bytes, Depth + 1);
      if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
          stableScalarConstant(Op.Inputs[1]) &&
          Op.Inputs[0].Size >= Value.Size &&
          Op.Inputs[1].ConstVal <= Op.Inputs[0].Size - Value.Size)
        return scalarSlice(Op.Inputs[0], Offset + Op.Inputs[1].ConstVal, Bytes,
                           Depth + 1);
      if (Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2 && Op.Inputs[0].Size &&
          Op.Inputs[1].Size &&
          Op.Inputs[0].Size + Op.Inputs[1].Size == Value.Size) {
        const unsigned Low = Op.Inputs[1].Size;
        if (Offset >= Low)
          return scalarSlice(Op.Inputs[0], Offset - Low, Bytes, Depth + 1);
        if (Offset + Bytes <= Low)
          return scalarSlice(Op.Inputs[1], Offset, Bytes, Depth + 1);
      }
    }
    const auto Input = scalarRange(Value, Depth + 1);
    return Input
        .lshr(llvm::ConstantRange(llvm::APInt(Input.getBitWidth(), Offset * 8)))
        .zextOrTrunc(Bits);
  }

  /// Low bits survive native wrapping, independently of any signed bounds.
  std::optional<uint64_t> scalarResidue(const MedVar &Value, uint64_t Alignment,
                                        unsigned Depth) {
    const uint64_t Mask = Alignment - 1;
    if (++Steps > kMaxProofSteps ||
        Depth > limits::ir::kMedStackAlignmentResolveDepthLimit ||
        !Value.Size || Value.Size > sizeof(uint64_t) ||
        (Value.Size < sizeof(uint64_t) && Mask >> (Value.Size * 8)))
      return std::nullopt;
    if (Value.isConst())
      return isAddressProvenance(Value.Provenance)
                 ? std::nullopt
                 : std::optional(Value.ConstVal & Mask);
    const auto Found = Definitions.find(key(Value));
    if (Found == Definitions.end() || Found->second.Ambiguous ||
        !RangeActive.insert(key(Value)).second)
      return std::nullopt;
    const auto Clear = llvm::scope_exit([&] { RangeActive.erase(key(Value)); });
    const MedOp *Op = Found->second.Op;
    if (!Op || !sameOccurrence(Op->Output, Value) || Op->Dead ||
        Op->MemoryOrdering != NdMemoryOrdering::None ||
        Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op->IntrinsicOutputs.empty())
      return std::nullopt;
    if (Op->NumInputs == 1 &&
        ((Op->Opcode == NdOp::COPY && Op->Inputs[0].Size == Value.Size) ||
         ((Op->Opcode == NdOp::INT_ZEXT || Op->Opcode == NdOp::INT_SEXT) &&
          Op->Inputs[0].Size < Value.Size)))
      return scalarResidue(Op->Inputs[0], Alignment, Depth + 1);
    if (Op->NumInputs != 2 || Op->Inputs[0].Size != Value.Size ||
        Op->Inputs[1].Size != Value.Size)
      return std::nullopt;
    // A mask can fix the low bits even when its other input has no range or
    // known bits. Do not ask that input to prove anything about its sign.
    if (Op->Opcode == NdOp::INT_AND)
      for (unsigned I = 0; I != Op->NumInputs; ++I) {
        const MedVar &Input = Op->Inputs[I];
        if (Input.isConst() && !isAddressProvenance(Input.Provenance) &&
            !(Input.ConstVal & Mask))
          return 0;
      }
    if (Op->Opcode != NdOp::INT_ADD && Op->Opcode != NdOp::INT_SUB &&
        Op->Opcode != NdOp::INT_AND)
      return std::nullopt;
    const auto Left = scalarResidue(Op->Inputs[0], Alignment, Depth + 1);
    const auto Right = scalarResidue(Op->Inputs[1], Alignment, Depth + 1);
    if (!Left || !Right)
      return std::nullopt;
    if (Op->Opcode == NdOp::INT_AND)
      return *Left & *Right;
    return (Op->Opcode == NdOp::INT_SUB ? *Left - *Right : *Left + *Right) &
           Mask;
  }

  std::optional<uint64_t> resolveResidue(const MedVar &Value,
                                         uint64_t Alignment, unsigned Depth) {
    if (++Steps > kMaxProofSteps ||
        Depth > limits::ir::kMedStackAlignmentResolveDepthLimit ||
        Value.Size != AddressBytes || Value.TheArch != Architecture ||
        (Value.Kind != MedVar::Reg && Value.Kind != MedVar::Temp))
      return std::nullopt;
    const auto Found = Definitions.find(key(Value));
    ValueDefinition *Definition =
        Found == Definitions.end() ? nullptr : &Found->second;
    if (Definition && Definition->Ambiguous)
      return std::nullopt;
    if (Value.Kind == MedVar::Reg && Value.RegOff == TRI.StackPointer &&
        authenticatedEntryLiveIn(Value, Definition))
      return 0;
    if (!Definition || !RangeActive.insert(key(Value)).second)
      return std::nullopt;
    const auto Clear = llvm::scope_exit([&] { RangeActive.erase(key(Value)); });
    if (Definition->Join) {
      bool HasCycle = false;
      const auto Boundaries = phiComponentBoundaries(Value, Depth, HasCycle);
      if (!Boundaries)
        return std::nullopt;
      std::optional<uint64_t> Agreed;
      for (const auto &[Boundary, AtDepth] : *Boundaries) {
        const auto Incoming = resolveResidue(Boundary, Alignment, AtDepth);
        if (!Incoming || (Agreed && Agreed != Incoming))
          return std::nullopt;
        Agreed = Incoming;
      }
      return Agreed;
    }
    const MedOp *Op = Definition->Op;
    if (!Op || !sameOccurrence(Op->Output, Value) || Op->Dead ||
        Op->RegistrationRoot != MedOp::RegistrationRootKind::None ||
        Op->MemoryOrdering != NdMemoryOrdering::None ||
        Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op->IntrinsicOutputs.empty())
      return std::nullopt;
    if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1)
      return resolveResidue(Op->Inputs[0], Alignment, Depth + 1);
    if (const MedVar *Native = nativeAddressRoundTrip(*Op))
      return resolveResidue(*Native, Alignment, Depth + 2);
    if ((Op->Opcode != NdOp::INT_ADD && Op->Opcode != NdOp::INT_SUB) ||
        Op->NumInputs != 2 || Op->Inputs[0].Size != AddressBytes ||
        Op->Inputs[1].Size != AddressBytes)
      return std::nullopt;
    const bool Subtract = Op->Opcode == NdOp::INT_SUB;
    for (unsigned I = 0; I != (Subtract ? 1u : 2u); ++I) {
      const auto Base = resolveResidue(Op->Inputs[I], Alignment, Depth + 1);
      if (!Base)
        continue;
      const auto Delta =
          scalarResidue(Op->Inputs[I ^ 1u], Alignment, Depth + 1);
      if (Delta)
        return (Subtract ? *Base - *Delta : *Base + *Delta) & (Alignment - 1);
    }
    return std::nullopt;
  }

  /// Scalar bounds retain machine-width wrapping. Unknown scalar values have
  /// their full bit range; only a narrower extension or mask can bound them.
  llvm::ConstantRange scalarRange(const MedVar &Value, unsigned Depth) {
    const unsigned Bits = Value.Size * 8;
    llvm::ConstantRange Full(Bits, true);
    if (++Steps > kMaxProofSteps ||
        Depth > limits::ir::kMedStackAlignmentResolveDepthLimit)
      return Full;
    if (Value.isConst()) {
      if (isAddressProvenance(Value.Provenance) ||
          (RangeImage &&
           Value.Provenance == ConstantAddressProvenance::Unknown &&
           RangeImage->isPotentiallyRelocatableAddress(Value.ConstVal)))
        return Full;
      return llvm::ConstantRange(llvm::APInt(Bits, Value.ConstVal));
    }
    for (auto At = ScalarConstraints.rbegin(); At != ScalarConstraints.rend();
         ++At)
      if (sameOccurrence(At->Root, Value))
        return At->Values;
    const auto Found = Definitions.find(key(Value));
    if (Found == Definitions.end() || Found->second.Ambiguous ||
        !RangeActive.insert(key(Value)).second)
      return Full;
    const auto Clear = llvm::scope_exit([&] { RangeActive.erase(key(Value)); });
    const auto &Definition = Found->second;
    if (Definition.Join) {
      const PhiNode &Phi = *Definition.Join;
      if (!sameOccurrence(Phi.Output, Value) || Phi.Args.empty() ||
          Phi.ExceptionalEntry)
        return Full;
      llvm::ConstantRange Result(Bits, false);
      for (const auto &[Pred, Arg] : Phi.Args) {
        if (Arg.Size != Value.Size)
          return Full;
        Result = Result.unionWith(scalarRange(Arg, Depth + 1));
      }
      return Result;
    }
    const MedOp *Op = Definition.Op;
    if (!Op || !sameOccurrence(Op->Output, Value) || Op->Dead ||
        Op->MemoryOrdering != NdMemoryOrdering::None ||
        Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op->IntrinsicOutputs.empty())
      return Full;
    if (Op->Opcode == NdOp::LOAD && !AllocationPrefix.empty())
      if (const auto Stored = allocationReload(*Op, Depth))
        return scalarRange(*Stored, Depth + 1);
    if (CallReturns && Op->Opcode == NdOp::CALL && Op->NumInputs &&
        Op->Inputs[0].isConst() && !Op->DoesNotReturn && !Op->SourceCallHint &&
        !Op->ScalarCallSignature && !Op->IntegerCallSignature &&
        Value.Kind == MedVar::Reg && Value.RegOff == TRI.IntReturnReg &&
        Value.Size == TRI.PointerSize && Value.TheArch == Architecture) {
      const auto It = CallReturns->find(Op->Inputs[0].ConstVal);
      if (It != CallReturns->end()) {
        const auto &Range = It->second;
        if (Range.Architecture == Architecture && Range.Size == Value.Size &&
            Range.Min <= Range.Max &&
            (Value.Size == sizeof(uint64_t) || Range.Max <= UINT32_MAX))
          return llvm::ConstantRange::getNonEmpty(
              llvm::APInt(Bits, Range.Min), llvm::APInt(Bits, Range.Max) + 1);
      }
    }
    // A native unsigned division widens its dividend and extracts the low
    // quotient. Only use the quotient if no upper bit can be discarded.
    if (!AllocationPrefix.empty() && Op->Opcode == NdOp::SUBBYTES &&
        Op->NumInputs == 2 && stableScalarConstant(Op->Inputs[1]) &&
        !Op->Inputs[1].ConstVal && Op->Inputs[0].Size == Value.Size * 2 &&
        Value.Size <= AddressBytes) {
      const auto Def = scalarDefinition(Op->Inputs[0]);
      if (Def && *Def && (*Def)->Opcode == NdOp::INT_DIV) {
        const auto Quotient = scalarRange(Op->Inputs[0], Depth + 1);
        if (Quotient.getUnsignedMax().getActiveBits() <= Bits)
          return Quotient.truncate(Bits);
      }
    }
    if (Op->Opcode == NdOp::SUBBYTES && Op->NumInputs == 2 &&
        Op->Inputs[0].Size >= Value.Size && Op->Inputs[0].Size <= 8 &&
        Op->Inputs[1].isConst() &&
        !isAddressProvenance(Op->Inputs[1].Provenance) &&
        Op->Inputs[1].ConstVal <= Op->Inputs[0].Size - Value.Size) {
      return scalarSlice(Op->Inputs[0], Op->Inputs[1].ConstVal, Value.Size,
                         Depth + 1);
    }
    if (Value.Size <= 8 &&
        (Op->Opcode == NdOp::INT_OR || Op->Opcode == NdOp::SELECT)) {
      detail::ScalarSelectRange Proof(
          [&](const MedVar &V) { return scalarDefinition(V); }, sameOccurrence,
          [&](const MedVar &V) { return stableScalarConstant(V); }, Steps);
      if (const auto Select = Proof.selection(*Op, Depth + 1)) {
        const auto True = Proof.condition(Select->Condition, true, Depth + 1);
        const auto False = Proof.condition(Select->Condition, false, Depth + 1);
        if (True && False) {
          const auto Arm = [&](const MedVar &V,
                               const detail::ScalarConstraint &Constraint) {
            auto Refined = Constraint;
            for (const auto &Parent : ScalarConstraints)
              if (sameOccurrence(Parent.Root, Refined.Root))
                Refined.Values = Refined.Values.intersectWith(Parent.Values);
            if (Refined.Values.isEmptySet())
              return llvm::ConstantRange(Bits, false);
            ScalarConstraints.push_back(std::move(Refined));
            const auto Clear =
                llvm::scope_exit([&] { ScalarConstraints.pop_back(); });
            return scalarRange(V, Depth + 1);
          };
          const auto Left = Arm(Select->TrueValue, *True);
          const auto Right = Arm(Select->FalseValue, *False);
          return Left.unionWith(Right);
        }
      }
    }
    if (Op->NumInputs == 1 && Op->Inputs[0].Size &&
        Op->Inputs[0].Size <= Value.Size) {
      if (Op->Opcode == NdOp::COPY && Op->Inputs[0].Size == Value.Size)
        return scalarRange(Op->Inputs[0], Depth + 1);
      if (Op->Opcode == NdOp::INT_ZEXT)
        return scalarRange(Op->Inputs[0], Depth + 1).zeroExtend(Bits);
      if (Op->Opcode == NdOp::INT_SEXT)
        return scalarRange(Op->Inputs[0], Depth + 1).signExtend(Bits);
    }
    if (Op->NumInputs == 2 && Op->Inputs[0].Size == Value.Size &&
        Op->Inputs[1].Size == Value.Size) {
      const auto Left = scalarRange(Op->Inputs[0], Depth + 1);
      const auto Right = scalarRange(Op->Inputs[1], Depth + 1);
      switch (Op->Opcode) {
      case NdOp::INT_ADD:
        return Left.add(Right);
      case NdOp::INT_SUB:
        return Left.sub(Right);
      case NdOp::INT_MULT:
        return Left.multiply(Right);
      case NdOp::INT_DIV:
        return !AllocationPrefix.empty() && !Right.getUnsignedMin().isZero()
                   ? Left.udiv(Right)
                   : Full;
      case NdOp::INT_OR:
        return !AllocationPrefix.empty() ? Left.binaryOr(Right) : Full;
      case NdOp::INT_AND:
        return Left.binaryAnd(Right);
      case NdOp::INT_LEFT:
        // LLVM's range operation models oversized shifts as poison, while
        // machine-value proofs cannot derive a bound from that assumption.
        return Right.getUnsignedMax().ult(Bits) ? Left.shl(Right) : Full;
      case NdOp::INT_RIGHT:
        return Right.getUnsignedMax().ult(Bits) ? Left.lshr(Right) : Full;
      default:
        break;
      }
    }
    return Full;
  }

  std::optional<EntryStackOffsetRange> resolveRange(const MedVar &Value,
                                                    unsigned Depth) {
    if (++Steps > kMaxProofSteps ||
        Depth > limits::ir::kMedStackAlignmentResolveDepthLimit ||
        Value.Size != AddressBytes ||
        (Value.Kind != MedVar::Reg && Value.Kind != MedVar::Temp))
      return std::nullopt;
    const auto Found = Definitions.find(key(Value));
    if (Found != Definitions.end() && !Found->second.Ambiguous &&
        Found->second.ProvenRange) {
      const auto &Definition = Found->second;
      const MedVar &Output =
          Definition.Op ? Definition.Op->Output : Definition.Join->Output;
      if (sameOccurrence(Output, Value))
        return Definition.ProvenRange;
    }
    if (const auto Exact = resolve(Value, Depth))
      return EntryStackOffsetRange{*Exact, *Exact};
    if (Found == Definitions.end() || Found->second.Ambiguous ||
        !RangeActive.insert(key(Value)).second)
      return std::nullopt;
    const auto Clear = llvm::scope_exit([&] { RangeActive.erase(key(Value)); });
    const auto &Definition = Found->second;
    if (Definition.Join) {
      if (!sameOccurrence(Definition.Join->Output, Value))
        return std::nullopt;
      if (const auto &Loop = recurrence(*Definition.Join)) {
        const auto Base = resolveRange(Loop->Base, Depth + 1);
        if (Base) {
          const auto Lower = safety::detail::checkedStackOffset(
              Base->Min, Loop->MinimumChange, false);
          const auto Upper = safety::detail::checkedStackOffset(
              Base->Max, Loop->MaximumChange, false);
          if (Lower && Upper && fitsPointerOffset(*Lower) &&
              fitsPointerOffset(*Upper))
            return EntryStackOffsetRange{*Lower, *Upper};
        }
        return std::nullopt;
      }
      bool HasCycle = false;
      const auto Boundaries =
          phiComponentBoundaries(Value, Depth, HasCycle, /*RangeQuery=*/true);
      if (!Boundaries)
        return std::nullopt;
      std::optional<EntryStackOffsetRange> Result;
      for (const auto &[Boundary, AtDepth] : *Boundaries) {
        const auto Incoming = resolveRange(Boundary, AtDepth);
        if (!Incoming)
          return std::nullopt;
        if (!Result)
          Result = Incoming;
        else {
          Result->Min = std::min(Result->Min, Incoming->Min);
          Result->Max = std::max(Result->Max, Incoming->Max);
        }
      }
      return Result;
    }
    const MedOp *Op = Definition.Op;
    if (!Op || !sameOccurrence(Op->Output, Value) || Op->Dead ||
        Op->MemoryOrdering != NdMemoryOrdering::None ||
        Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op->IntrinsicOutputs.empty())
      return std::nullopt;
    if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1)
      return resolveRange(Op->Inputs[0], Depth + 1);
    if (const MedVar *Native = nativeAddressRoundTrip(*Op))
      return resolveRange(*Native, Depth + 2);
    if (const auto Mask = alignmentMask(*Op, AddressBytes)) {
      // A stronger alignment than the entry ABI guarantees still only
      // subtracts 0..alignment-1 bytes. Do not assume an exact residue.
      const auto Base = resolveRange(Op->Inputs[Mask->BaseIndex], Depth + 1);
      if (!Base)
        return std::nullopt;
      const auto Lower = safety::detail::checkedStackOffset(
          Base->Min, static_cast<int64_t>(Mask->Alignment - 1), true);
      if (!Lower || !fitsPointerOffset(*Lower))
        return std::nullopt;
      return EntryStackOffsetRange{*Lower, Base->Max};
    }
    if ((Op->Opcode != NdOp::INT_ADD && Op->Opcode != NdOp::INT_SUB) ||
        Op->NumInputs != 2)
      return std::nullopt;
    const bool Subtract = Op->Opcode == NdOp::INT_SUB;
    const unsigned BaseIndex = !Subtract && Op->Inputs[0].isConst() ? 1 : 0;
    const auto Base = resolveRange(Op->Inputs[BaseIndex], Depth + 1);
    const MedVar &Delta = Op->Inputs[1 - BaseIndex];
    if (!Base || Delta.Size != AddressBytes)
      return std::nullopt;
    const auto Displacement = scalarRange(Delta, Depth + 1);
    if (Steps > kMaxProofSteps ||
        (Displacement.getUnsignedMax().isNegative() &&
         (!stableScalarConstant(Delta) || !Displacement.isSingleElement())))
      return std::nullopt;
    const int64_t Min = Displacement.getUnsignedMin().getSExtValue();
    const int64_t Max = Displacement.getUnsignedMax().getSExtValue();
    const auto Lower = safety::detail::checkedStackOffset(
        Base->Min, Subtract ? Max : Min, Subtract);
    const auto Upper = safety::detail::checkedStackOffset(
        Base->Max, Subtract ? Min : Max, Subtract);
    if (!Lower || !Upper || !fitsPointerOffset(*Lower) ||
        !fitsPointerOffset(*Upper))
      return std::nullopt;
    return EntryStackOffsetRange{*Lower, *Upper};
  }

  bool authenticatedEntryLiveIn(const MedVar &Value,
                                ValueDefinition *Definition) {
    // Alignment rewrites can change the entry COPY prefix. Only read-only
    // offset queries reuse authentication, and only for the exact occurrence.
    if (!FollowJoins)
      return safety::detail::isAuthenticatedEntryRegisterLiveIn(Func, Value);
    // An undefined version-zero value is an SSA live-in. A PHI remains a
    // definition even at version zero; a closed cycle cannot seed itself.
    if (!Definition)
      return Value.SSAVer == 0;
    if (!Definition->Op)
      return false;
    if (!Definition->EntryChecked) {
      Definition->EntryLiveIn =
          safety::detail::isAuthenticatedEntryRegisterLiveIn(
              Func, Definition->Op->Output);
      Definition->EntryChecked = true;
    }
    return Definition->EntryLiveIn && safety::detail::sameRegisterOccurrence(
                                          Definition->Op->Output, Value);
  }

  // An incoming edge can be a balanced adjustment back to this join.
  // Check such edges again under the offset established independently
  // by the other inputs, preserving each edge's actual traversal depth.
  using Incoming = std::pair<const MedVar *, unsigned>;
  template <typename Range, typename Project>
  std::optional<int64_t> agree(const MedVar &Root, const Range &Edges,
                               Project Edge) {
    std::optional<int64_t> Agreed;
    llvm::SmallVector<Incoming, 4> Cyclic;
    for (const auto &E : Edges) {
      auto [Arg, AtDepth] = Edge(E);
      const bool OuterCycle = CycleHit;
      CycleHit = false;
      const std::optional<int64_t> Offset = resolve(*Arg, AtDepth);
      const bool ThroughCycle = !Offset && CycleHit;
      CycleHit = OuterCycle;
      if (ThroughCycle) {
        Cyclic.emplace_back(Arg, AtDepth);
        continue;
      }
      if (!Offset || (Agreed && *Agreed != *Offset))
        return std::nullopt;
      Agreed = Offset;
    }
    if (!Agreed)
      return std::nullopt;
    if (Cyclic.empty())
      return Agreed;
    const Key K = key(Root);
    Assumed.emplace(K, *Agreed);
    bool Holds = true;
    for (const auto &[Arg, AtDepth] : Cyclic) {
      const std::optional<int64_t> Offset = resolve(*Arg, AtDepth);
      if (!Offset || *Offset != *Agreed) {
        Holds = false;
        break;
      }
    }
    Assumed.erase(K);
    return Holds ? Agreed : std::nullopt;
  }

  bool fitsPointerOffset(int64_t Offset) const {
    return TRI.PointerSize == 8 ||
           Offset == static_cast<int64_t>(static_cast<int32_t>(Offset));
  }

  /// A set of mutually dependent PHIs denotes one offset only when every
  /// value entering the set proves that same offset. Proving one PHI at a
  /// time cannot establish this invariant for overlapping loop backedges:
  /// each nested proof can encounter another still-active PHI. Copies carry
  /// the same value around these cycles; other definitions remain boundaries
  /// and retain resolve()'s semantics.
  std::optional<std::vector<std::pair<MedVar, unsigned>>>
  phiComponentBoundaries(const MedVar &Root, unsigned Depth, bool &HasCycle,
                         bool RangeQuery = false,
                         std::vector<const PhiNode *> *Joins = nullptr) {
    std::set<Key> Visited, Active;
    std::vector<std::pair<MedVar, unsigned>> Boundaries;
    std::set<Key> Seeded;
    std::map<Key, std::set<Key>> Users;
    const Key RootKey = key(Root);
    const auto Visit = [&](const auto &Self, const MedVar &Value,
                           unsigned AtDepth,
                           std::optional<Key> Parent) -> bool {
      Deepest = std::max(Deepest, AtDepth);
      if (++Steps > kMaxProofSteps ||
          AtDepth > limits::ir::kMedStackAlignmentResolveDepthLimit)
        return false;
      if (Value.Size != AddressBytes ||
          (Value.Kind != MedVar::Reg && Value.Kind != MedVar::Temp))
        return false;
      const Key K = key(Value);
      const auto Found = Definitions.find(K);
      ValueDefinition *Definition =
          Found == Definitions.end() ? nullptr : &Found->second;
      if (Definition)
        lookAt(*Definition);
      if (Definition && Definition->Ambiguous)
        return false;
      const MedOp *Op = Definition ? Definition->Op : nullptr;
      const bool EntryOrigin = !OnlySeededRoots && Value.Kind == MedVar::Reg &&
                               Value.RegOff == TRI.StackPointer &&
                               authenticatedEntryLiveIn(Value, Definition);
      const bool Copy =
          Op && sameOccurrence(Op->Output, Value) && !Op->Dead &&
          Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
          Op->Inputs[0].Size == Value.Size &&
          Op->RegistrationRoot == MedOp::RegistrationRootKind::None &&
          Op->MemoryOrdering == NdMemoryOrdering::None &&
          Op->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          Op->IntrinsicOutputs.empty();
      const MedVar *RoundTrip = Op && sameOccurrence(Op->Output, Value)
                                    ? nativeAddressRoundTrip(*Op)
                                    : nullptr;
      const MedVar *Forward = Copy ? &Op->Inputs[0] : RoundTrip;
      if (!Definition || (!Definition->Join && !Forward) || Assumed.count(K) ||
          Definition->ProvenOffset || Definition->ProvenRange || EntryOrigin ||
          (RangeQuery && K != RootKey && Definition->Join &&
           sameOccurrence(Definition->Join->Output, Value) &&
           recurrence(*Definition->Join))) {
        Boundaries.emplace_back(Value, AtDepth);
        if (Parent)
          Seeded.insert(*Parent);
        return true;
      }
      const PhiNode *Phi = Definition->Join;
      if ((Phi && (!sameOccurrence(Phi->Output, Value) || Phi->Args.empty() ||
                   Phi->ExceptionalEntry)) ||
          (Definition->ActiveContext == Assumed.size() + 1 && K != RootKey))
        return false;
      if (Parent)
        Users[K].insert(*Parent);
      if (Active.count(K)) {
        HasCycle = true;
        return true;
      }
      if (!Visited.insert(K).second)
        return true;
      Active.insert(K);
      if (Phi) {
        if (Joins) {
          if (!hasCompleteIncoming(*Phi))
            return false;
          Joins->push_back(Phi);
        }
        for (const auto &[Pred, Arg] : Phi->Args) {
          (void)Pred;
          if (!Self(Self, Arg, AtDepth + 1, K))
            return false;
        }
      } else {
        if (!Self(Self, *Forward, AtDepth + (RoundTrip ? 2 : 1), K))
          return false;
      }
      Active.erase(K);
      return true;
    };
    if (!Visit(Visit, Root, Depth, std::nullopt) || Boundaries.empty())
      return std::nullopt;
    // Every PHI in the reachable component must itself reach an outside
    // origin. A separate unseeded cycle is still unknown even if another
    // arm of the queried PHI has a valid stack origin.
    std::vector<Key> Pending(Seeded.begin(), Seeded.end());
    while (!Pending.empty()) {
      const auto Current = Pending.back();
      Pending.pop_back();
      for (const auto &User : Users[Current]) {
        if (++Steps > kMaxProofSteps)
          return std::nullopt;
        if (Seeded.insert(User).second)
          Pending.push_back(User);
      }
    }
    if (Seeded.size() != Visited.size())
      return std::nullopt;
    return Boundaries;
  }

  bool hasCompleteIncoming(const PhiNode &Join) {
    if (!CompleteJoins) {
      CompleteJoins = std::make_unique<llvm::DenseSet<const PhiNode *>>();
      safety::detail::ExactPhiGraph Graph(Func);
      for (auto [I, Block] : llvm::enumerate(Func.Blocks))
        for (const PhiNode &Phi : Block.Phis)
          if (Graph.hasCompleteIncoming(I, Phi))
            CompleteJoins->insert(&Phi);
    }
    return CompleteJoins->contains(&Join);
  }

  std::optional<int64_t> joinPhiComponent(const MedVar &Root, unsigned Depth) {
    bool HasCycle = false;
    const auto Boundaries = phiComponentBoundaries(Root, Depth, HasCycle);
    if (!Boundaries || !HasCycle)
      return std::nullopt;
    // Pure PHI/copy cycles may also have a boundary that pushes and
    // restores SP. Do not assume the whole component: replay through
    // the root only, so unrelated cycles still need their own seed.
    return agree(Root, *Boundaries,
                 [](const auto &E) { return Incoming{&E.first, E.second}; });
  }

  std::optional<int64_t> resolveJoin(const MedVar &Value,
                                     ValueDefinition &Definition,
                                     unsigned Depth) {
    // Shared joins branch into the same inputs repeatedly. Linear definitions
    // keep their ordinary traversal; only this read-only join proof looks up
    // completed work. The current resolve() has already charged its own step
    // and checked the occurrence, depth and active definition.
    const Key K = key(Value);
    if (auto It = Completed.find(K); It != Completed.end()) {
      const CompletedProof &Proof = It->second;
      if (sameOccurrence(Value, Proof.Occurrence) &&
          Proof.Steps <= kMaxProofSteps - Steps &&
          Proof.Depth <=
              ::neverd::limits::ir::kMedStackAlignmentResolveDepthLimit -
                  Depth) {
        // Charge every original input traversal, including repeated DAG edges.
        Steps += Proof.Steps;
        Deepest = std::max(Deepest, Depth + Proof.Depth);
        return Proof.Offset;
      }
    }
    const size_t Before = Steps;
    const size_t BeforeContext = ContextUses;
    const unsigned OuterDepth = Deepest;
    Deepest = Depth;
    const auto &Phi = *Definition.Join;
    auto Result = Phi.ExceptionalEntry
                      ? std::nullopt
                      : agree(Value, Phi.Args, [Depth](const auto &E) {
                          return Incoming{&E.second, Depth + 1};
                        });
    if (!Result && ContextUses != BeforeContext && !JoiningComponent &&
        Steps < kMaxProofSteps) {
      JoiningComponent = true;
      Result = joinPhiComponent(Value, Depth);
      JoiningComponent = false;
    }
    const unsigned InnerDepth = Deepest;
    Deepest = std::max(OuterDepth, InnerDepth);
    // A successful traversal that never reads a loop assumption or an active
    // definition is independent of its ancestors. Failed or cyclic proofs
    // remain live queries, including joins that establish an assumed offset.
    if (Result && ContextUses == BeforeContext)
      Completed.insert_or_assign(
          K,
          CompletedProof{Value, *Result, Steps - Before, InnerDepth - Depth});
    return Result;
  }

  /// resolveJoin, remembering a join that fails where an exact query reaches
  /// it with no join being proved and nothing assumed. Only single-input
  /// definitions then lie between the query and the join. Each passes the
  /// join's answer on and stays active meanwhile, and the join's proof can
  /// tell which query it serves only by looking at one of them. A later
  /// query that keeps active the same ones of the definitions the failed
  /// proof looked at, and reaches the join at the same depth, therefore
  /// starts the same proof. It repeats that proof or runs out of steps, and
  /// no proof succeeds after that; a proof that ran out itself is only known
  /// to run out again from a start with no more steps left.
  std::optional<int64_t> resolveRootJoin(const MedVar &Value,
                                         ValueDefinition &Definition,
                                         unsigned Depth) {
    const bool Root = ExactQuery && !ActiveJoins && Assumed.empty() &&
                      !JoiningComponent && !AllowedDefinitions;
    if (!Root) {
      ++ActiveJoins;
      const auto Result = resolveJoin(Value, Definition, Depth);
      --ActiveJoins;
      return Result;
    }
    // The definitions active above the join that a proof looked at.
    const auto OuterLookedAt = [&](const std::vector<unsigned> &LookedAt) {
      llvm::SmallVector<unsigned, 4> Outer;
      for (const ValueDefinition *Active : OuterDefinitions)
        if (std::binary_search(LookedAt.begin(), LookedAt.end(), Active->Index))
          Outer.push_back(Active->Index);
      llvm::sort(Outer);
      return Outer;
    };
    const Key K = key(Value);
    if (const auto Known = FailedRoots.find(K); Known != FailedRoots.end())
      for (const FailedRoot &Failed : Known->second)
        if (sameOccurrence(Value, Failed.Occurrence) && Depth == Failed.Depth &&
            (!Failed.OutOfSteps || Steps >= Failed.Steps) &&
            OuterLookedAt(Failed.LookedAt) == Failed.Outer)
          return std::nullopt;
    if (RootLookedAt.size() != Definitions.size())
      RootLookedAt.resize(Definitions.size());
    RootLooking = true;
    const size_t EntrySteps = Steps;
    ++ActiveJoins;
    const auto Result = resolveJoin(Value, Definition, Depth);
    --ActiveJoins;
    RootLooking = false;
    const auto Forget = llvm::make_scope_exit([&] {
      for (unsigned Index : RootLookedAtList)
        RootLookedAt.reset(Index);
      RootLookedAtList.clear();
    });
    if (Result)
      return Result;
    // Keeping no record only repeats the proof.
    auto &Failures = FailedRoots[K];
    if (Failures.size() >= limits::ir::kMedStackAlignmentMaxFailedRootProofs ||
        RootLookedAtList.size() >
            limits::ir::kMedStackAlignmentMaxFailedRootDefinitions -
                FailedRootDefinitions)
      return Result;
    FailedRootDefinitions += RootLookedAtList.size();
    FailedRoot Failed;
    Failed.Occurrence = Value;
    Failed.Depth = Depth;
    Failed.OutOfSteps = Steps > kMaxProofSteps;
    Failed.Steps = EntrySteps;
    Failed.LookedAt.assign(RootLookedAtList.begin(), RootLookedAtList.end());
    llvm::sort(Failed.LookedAt);
    Failed.Outer = OuterLookedAt(Failed.LookedAt);
    Failures.push_back(std::move(Failed));
    return Result;
  }

  /// A proof of a root join looks at \p Definition: at whether it is active.
  void lookAt(const ValueDefinition &Definition) {
    if (RootLooking && !RootLookedAt.test(Definition.Index)) {
      RootLookedAt.set(Definition.Index);
      RootLookedAtList.push_back(Definition.Index);
    }
  }

  std::optional<int64_t> resolve(const MedVar &Query, unsigned Depth) {
    // A copy or constant displacement continues the same proof. Follow such a
    // run without recursion, so a long push/discard sequence is one chain and
    // not nested proofs, then replay its displacements from the base value
    // with the same per-step checks a recursive traversal applies.
    llvm::SmallVector<std::pair<int64_t, bool>, 8> Links;
    llvm::SmallVector<std::pair<ValueDefinition *, size_t>, 8> Activated;
    const size_t OuterBefore = OuterDefinitions.size();
    auto Restore = llvm::make_scope_exit([&] {
      for (auto It = Activated.rbegin(); It != Activated.rend(); ++It)
        It->first->ActiveContext = It->second;
      OuterDefinitions.resize(OuterBefore);
    });
    const auto Replay =
        [&](std::optional<int64_t> Offset) -> std::optional<int64_t> {
      for (auto It = Links.rbegin(); Offset && It != Links.rend(); ++It) {
        Offset =
            safety::detail::checkedStackOffset(*Offset, It->first, It->second);
        if (Offset && !fitsPointerOffset(*Offset))
          Offset.reset();
      }
      return Offset;
    };
    const MedVar *Current = &Query;
    for (;;) {
      const MedVar &Value = *Current;
      Deepest = std::max(Deepest, Depth);
      const bool WideAddress =
          FollowJoins && AddressBytes == 4 && Value.Size == sizeof(uint64_t);
      // Keep the per-query work limit even when shared inputs reuse a proof.
      if (++Steps > kMaxProofSteps ||
          Depth > ::neverd::limits::ir::kMedStackAlignmentResolveDepthLimit)
        return std::nullopt;
      if ((Value.Size != AddressBytes && !WideAddress) ||
          (Value.Kind != MedVar::Reg && Value.Kind != MedVar::Temp) ||
          (AllowedDefinitions && Value.TheArch != Architecture))
        return std::nullopt;
      const Key K = key(Value);
      const auto It = Definitions.find(K);
      ValueDefinition *Definition =
          It == Definitions.end() ? nullptr : &It->second;
      if (Definition)
        lookAt(*Definition);
      // An induction assumption changes the query: an arithmetic definition
      // active outside that assumption must be checked again on the backedge.
      // The scoped marker still rejects cycles within the same context. Zero
      // means inactive; nested assumptions are pushed and popped in call
      // order.
      const size_t Context = Assumed.size() + 1;
      if (Definition && Definition->Ambiguous)
        return std::nullopt;
      // A range is not one executable stack value. Only a singleton may
      // participate in an exact query through the same current definition.
      if (Definition && Definition->ProvenRange) {
        const MedVar &Output =
            Definition->Op ? Definition->Op->Output : Definition->Join->Output;
        if (!sameOccurrence(Output, Value) ||
            Definition->ProvenRange->Min != Definition->ProvenRange->Max)
          return std::nullopt;
        return Replay(Definition->ProvenRange->Min);
      }
      if (AllowedDefinitions &&
          (!Definition || !Definition->Op ||
           !AllowedDefinitions->count(Definition->Op) ||
           Definition->Op->MemoryOrdering != NdMemoryOrdering::None ||
           Definition->Op->MemoryAddressSpace !=
               NdMemoryAddressSpace::Default ||
           !Definition->Op->IntrinsicOutputs.empty()))
        return std::nullopt;
      if (WideAddress) {
        // The lifter carries native 32-bit memory addresses in a zero-extended
        // 64-bit address container. This preserves the target pointer; it is
        // not a truncation of a 64-bit SP or an eight-byte incoming SP seed.
        const MedOp *Op = Definition ? Definition->Op : nullptr;
        if (!Op || Definition->ActiveContext == Context ||
            !sameOccurrence(Op->Output, Value) ||
            Op->Opcode != NdOp::INT_ZEXT || Op->NumInputs != 1 ||
            Op->Inputs[0].Size != AddressBytes ||
            Op->MemoryOrdering != NdMemoryOrdering::None ||
            Op->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            !Op->IntrinsicOutputs.empty())
          return std::nullopt;
        llvm::SaveAndRestore Active(Definition->ActiveContext, Context);
        if (ExactQuery && !ActiveJoins)
          OuterDefinitions.push_back(Definition);
        return Replay(resolve(Op->Inputs[0], Depth + 1));
      }
      if (!OnlySeededRoots && Value.Kind == MedVar::Reg &&
          Value.RegOff == TRI.StackPointer &&
          authenticatedEntryLiveIn(Value, Definition))
        return Replay(0);
      if (Definition && Definition->ProvenOffset && Definition->Op &&
          sameOccurrence(Definition->Op->Output, Value))
        return Replay(Definition->ProvenOffset);
      if (auto It = Assumed.find(K); It != Assumed.end()) {
        ++ContextUses;
        return Replay(It->second);
      }
      if (!Definition)
        return std::nullopt;
      if (Definition->ActiveContext == Context) {
        ++ContextUses;
        CycleHit = true;
        return std::nullopt;
      }
      Activated.emplace_back(Definition, Definition->ActiveContext);
      Definition->ActiveContext = Context;
      if (Definition->Join)
        return Replay(resolveRootJoin(Value, *Definition, Depth));
      if (ExactQuery && !ActiveJoins)
        OuterDefinitions.push_back(Definition);
      std::optional<int64_t> Result;
      if (Definition->Op) {
        const MedOp &Op = *Definition->Op;
        if (sameOccurrence(Op.Output, Value) &&
            Op.MemoryOrdering == NdMemoryOrdering::None &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.IntrinsicOutputs.empty()) {
          if (Op.RegistrationRoot != MedOp::RegistrationRootKind::None) {
            if (!OnlySeededRoots && Architecture == Arch::X86 &&
                Format == BinaryFormat::COFF) {
              const auto Coordinate = registrationRootFrameCoordinate(Func, Op);
              if (Coordinate && Coordinate->Alignment == 1)
                Result = int64_t(Coordinate->EntryOffset) +
                         Coordinate->AlignedOffset;
            }
          } else if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
            Links.emplace_back(0, false);
            Current = &Op.Inputs[0];
            continue;
          } else if (Op.Opcode == NdOp::INT_SEXT &&
                     hasMIPS32BitAddressIn64BitGPR(Architecture)) {
            int64_t Delta;
            if (const MedVar *Base = n32WordAdjustment(Op, Delta)) {
              Links.emplace_back(Delta, false);
              Current = Base;
              continue;
            }
          } else if (const MedVar *Native = nativeAddressRoundTrip(Op)) {
            Result = resolve(*Native, Depth + 2);
          } else if ((Op.Opcode == NdOp::INT_ADD ||
                      Op.Opcode == NdOp::INT_SUB) &&
                     Op.NumInputs == 2) {
            unsigned BaseIndex =
                Op.Opcode == NdOp::INT_ADD && Op.Inputs[0].isConst() ? 1 : 0;
            const MedVar &Base = Op.Inputs[BaseIndex];
            const MedVar &Delta = Op.Inputs[1 - BaseIndex];
            auto Signed = safety::detail::signedStackConstant(Delta);
            // ARM64 immediates can retain their encoded 32-bit carrier in a
            // pointer-width ADD/SUB. A nonnegative narrow constant has the
            // same value under either extension. Do not guess the extension
            // of a negative narrow carrier or admit a wider/truncated
            // displacement.
            if (Signed && (Delta.Size == AddressBytes ||
                           (Delta.Size < AddressBytes && *Signed >= 0))) {
              Links.emplace_back(*Signed, Op.Opcode == NdOp::INT_SUB);
              Current = &Base;
              continue;
            }
          } else if (!OnlySeededRoots && Op.Opcode == NdOp::INT_AND) {
            if (auto Aligned = alignment(Op, Depth + 1))
              Result = Aligned->Offset;
          } else if (!OnlySeededRoots && Op.Opcode == NdOp::INT_OR &&
                     Op.NumInputs == 2 && Value.Size == AddressBytes &&
                     Op.Inputs[0].Size == AddressBytes &&
                     Op.Inputs[1].Size == AddressBytes) {
            // A subword can be addressed by setting low bits of the
            // containing word. Only bits fixed by the ABI are known.
            // Bits already set do not increase the displacement.
            const unsigned I = Op.Inputs[0].isConst() ? 0 : 1;
            const auto &Mask = Op.Inputs[I];
            if (stableScalarConstant(Mask) &&
                Mask.ConstVal <
                    guaranteedEntryStackAlignment(Architecture, Format, Entry))
              if (auto Base = resolve(Op.Inputs[1 - I], Depth + 1)) {
                const uint64_t Bits =
                    static_cast<uint64_t>(*Base) +
                    syntheticEntryStackResidue(Architecture, Format, Entry);
                Result = safety::detail::checkedStackOffset(
                    *Base, static_cast<int64_t>(Mask.ConstVal & ~Bits), false);
              }
          }
        }
      }
      if (Result && !fitsPointerOffset(*Result))
        Result.reset();
      return Replay(Result);
    }
  }

  const MedFunc &Func;
  const TargetRegInfo &TRI;
  const uint16_t AddressBytes;
  Arch Architecture;
  BinaryFormat Format;
  StackEntryKind Entry;
  bool FollowJoins;
  bool OnlySeededRoots;
  // A realignment root must be established by the exact entry prefix already
  // executed before its mask. Ordinary entry-offset queries also follow joins.
  const std::set<const MedOp *> *AllowedDefinitions = nullptr;
  std::unique_ptr<llvm::DenseSet<const PhiNode *>> CompleteJoins;
  // All definitions are inserted before queries begin, so their addresses stay
  // stable during traversal. Only read-only proofs follow joins. Their
  // completed traversals retain the exact occurrence, work and depth proved.
  llvm::DenseMap<Key, ValueDefinition> Definitions;
  llvm::DenseMap<Key, CompletedProof> Completed;
  /// A proof of a join that failed with no join active above it
  /// (resolveRootJoin): where it started, the definitions it looked at, and
  /// which of those were active above the join.
  struct FailedRoot {
    MedVar Occurrence;
    unsigned Depth = 0;
    /// Whether the proof ran out of steps, and the steps taken before it.
    bool OutOfSteps = false;
    size_t Steps = 0;
    llvm::SmallVector<unsigned, 4> Outer;
    std::vector<unsigned> LookedAt;
  };
  llvm::DenseMap<Key, llvm::SmallVector<FailedRoot, 1>> FailedRoots;
  /// The definitions the kept failed proofs looked at, in all.
  size_t FailedRootDefinitions = 0;
  /// What upperBound answered for each value a query reached.
  llvm::DenseMap<Key, std::pair<MedVar, int64_t>> UpperBounds;
  /// The work the joint equations of one query may still take.
  struct JointBudget {
    size_t Remaining = 0;
    bool Complete = true;
    bool operator()(size_t N) {
      if (N > Remaining)
        return Complete = false;
      Remaining -= N;
      return true;
    }
  } JointWork;
  /// The equations of the current query and the anchors of every one so far.
  detail::AffineFrameState JointFrame;
  /// What jointStackOffset answered for each value of a system it solved.
  llvm::DenseMap<Key, std::optional<JointOffset>> JointOffsets;
  bool ExactQuery = false;
  unsigned ActiveJoins = 0;
  /// The single-input definitions active above the first join of an exact
  /// query, outermost first.
  llvm::SmallVector<const ValueDefinition *, 8> OuterDefinitions;
  /// The definitions the current root join's proof has looked at.
  bool RootLooking = false;
  llvm::BitVector RootLookedAt;
  llvm::SmallVector<unsigned, 64> RootLookedAtList;
  std::set<Key> RangeActive;
  size_t ContextUses = 0;
  unsigned Deepest = 0;
  std::map<Key, int64_t> Assumed;
  bool CycleHit = false;
  bool JoiningComponent = false;
  static constexpr size_t kMaxProofSteps =
      ::neverd::limits::ir::kMedStackAlignmentMaxProofSteps;
  static constexpr size_t kMaxJointSteps =
      ::neverd::limits::ir::kMedStackAlignmentMaxJointSteps;
  size_t Steps = 0;
  const MedCallReturnRanges *CallReturns;
  const BinaryImage *RangeImage;

public:
  /// Subtractions the caller proved never raise the stack pointer
  /// (ProvenStackAllocation). Only upperBound reads them.
  std::set<const MedOp *> Allocations;
};

} // namespace

std::vector<std::optional<uint64_t>>
unsignedScalarUpperBounds(const MedFunc &Func, const BinaryImage &Image,
                          llvm::ArrayRef<MedVar> Values,
                          llvm::ArrayRef<const MedBlock *> At) {
  StackOffsetProof Proof(Func, Image.Arch, Image.abiFormat(),
                         StackEntryKind::Call, false, {}, false, {}, nullptr,
                         &Image);
  std::vector<std::optional<uint64_t>> Bounds;
  Bounds.reserve(Values.size());
  for (const auto &[I, Value] : llvm::enumerate(Values)) {
    const auto Range = Proof.scalar(Value, I < At.size() ? At[I] : nullptr);
    Bounds.push_back(
        Range.isFullSet() || Range.isEmptySet()
            ? std::nullopt
            : std::optional(Range.getUnsignedMax().getZExtValue()));
  }
  return Bounds;
}

struct MedEntryStackOffsets::Impl {
  StackOffsetProof Proof;

  Impl(const MedFunc &Func, Arch Architecture, BinaryFormat Format)
      : Proof(Func, Architecture, Format, Func.EntryKind,
              /*FollowJoins=*/true) {}
};

MedEntryStackOffsets::MedEntryStackOffsets(const MedFunc &Func,
                                           Arch Architecture,
                                           BinaryFormat Format)
    : Func(Func), Architecture(Architecture), Format(Format) {}

MedEntryStackOffsets::~MedEntryStackOffsets() = default;

std::optional<int64_t> MedEntryStackOffsets::query(const MedVar &Value) {
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return std::nullopt;
  if (!Index)
    Index = std::make_unique<Impl>(Func, Architecture, Format);
  return Index->Proof.independentOffset(Value);
}

std::optional<int64_t>
MedEntryStackOffsets::queryCyclicSP(const MedVar &Value) {
  if (!Index)
    Index = std::make_unique<Impl>(Func, Architecture, Format);
  return Index->Proof.cyclicStackOffset(Value);
}

void MedEntryStackOffsets::invalidate() { Index.reset(); }

std::optional<MedIntegerReturnRange>
integerReturnRange(const MedFunc &Func, const LowFunc &Source,
                   const BinaryImage &Image) {
  const auto &TRI = getTargetRegInfo(Image.Arch);
  if (Func.AnalysisOnly || Source.AnalysisOnly || !TRI.ReturnOperandIsValue ||
      (TRI.PointerSize != 4 && TRI.PointerSize != 8) ||
      Func.Entry != Source.Entry || !Source.hasCompleteLiftCoverage() ||
      !Source.UnsafeIndirectBranchAddresses.empty() ||
      !Source.CxxContinuationEntries.empty() || Func.SkippedSSA ||
      Func.AnalystStackFrame || Func.SourceTypeHint ||
      !Func.MultiReturn.empty() || Func.ExplicitX87ReturnValue ||
      Func.ReturnsVectorRegister || Source.Blocks.empty() ||
      Func.Blocks.empty())
    return std::nullopt;
  for (va_t Root : Source.ModuleAnalysisRoots)
    if (Root != Source.Entry)
      return std::nullopt;
  if (Source.ExceptionMetadata &&
      (Source.ExceptionMetadata->Personality != ExceptionPersonality::None ||
       Source.ExceptionMetadata->ParseStatus != ExceptionParseStatus::Complete))
    return std::nullopt;

  size_t Remaining = limits::ir::kMedIntegerReturnRangeMaxOps;
  const auto Charge = [&](size_t Count) {
    if (Count > Remaining)
      return false;
    Remaining -= Count;
    return true;
  };
  // Inspect the machine body too: source lowering can remove calls or change
  // a return carrier. Neither transformation establishes a leaf result proof.
  std::set<std::pair<va_t, int>> Returns;
  for (const LowBlock &Block : Source.Blocks) {
    if (!Charge(1) || !Charge(Block.Ops.size()) || Block.Ops.empty() ||
        !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
      return std::nullopt;
    for (const LowOp &Op : Block.Ops) {
      switch (Op.Opcode) {
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::INDIR_BR:
      case NdOp::INTRINSIC:
        return std::nullopt;
      case NdOp::RETURN:
        if (&Op != &Block.Ops.back() || !Block.Succs.empty() ||
            Op.NumInputs != 1 || !Op.Inputs[0].isReg() ||
            Op.Inputs[0].Offset != TRI.IntReturnReg ||
            Op.Inputs[0].Size != TRI.PointerSize ||
            !Returns.emplace(Op.Addr, Op.Seq).second)
          return std::nullopt;
        break;
      default:
        break;
      }
    }
  }
  if (Returns.empty())
    return std::nullopt;

  std::map<int, std::set<int>> Incoming;
  std::set<int> Blocks;
  bool HasEntry = false;
  for (const MedBlock &Block : Func.Blocks) {
    if (!Charge(1) || !Charge(Block.Ops.size()) || !Charge(Block.Phis.size()) ||
        Block.Ops.empty() || !Block.ExceptionalPreds.empty() ||
        !Block.ExceptionalSuccs.empty() || !Blocks.insert(Block.Id).second)
      return std::nullopt;
    if (Block.isFunctionEntry(Func.Entry)) {
      if (HasEntry || !Block.Preds.empty())
        return std::nullopt;
      HasEntry = true;
    }
    for (int Succ : Block.Succs)
      if (!Incoming[Succ].insert(Block.Id).second)
        return std::nullopt;
  }
  if (!HasEntry)
    return std::nullopt;
  std::vector<MedVar> Values;
  for (const MedBlock &Block : Func.Blocks) {
    for (int Succ : Block.Succs)
      if (!Blocks.count(Succ))
        return std::nullopt;
    const auto &Preds = Incoming[Block.Id];
    if (Block.Preds.size() != Preds.size() ||
        std::set<int>(Block.Preds.begin(), Block.Preds.end()) != Preds)
      return std::nullopt;
    for (const PhiNode &Phi : Block.Phis)
      if (!Charge(Phi.Args.size()) ||
          !hasCompleteOrdinaryPhiInputs(Block, Phi, Preds))
        return std::nullopt;
    const auto Last = Block.Ops.back().Opcode;
    if ((Last == NdOp::RETURN && !Block.Succs.empty()) ||
        (Last == NdOp::BRANCH && Block.Succs.size() != 1) ||
        (Last == NdOp::COND_BR && Block.Succs.size() != 2) ||
        (Last != NdOp::RETURN && Last != NdOp::BRANCH && Last != NdOp::COND_BR))
      return std::nullopt;
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::INTRINSIC)
        return std::nullopt;
      if (Op.Opcode != NdOp::RETURN)
        continue;
      if (&Op != &Block.Ops.back() || Op.Dead || Op.NumInputs != 1 ||
          Op.HasSourceErrorResult || Op.Inputs[0].Size != TRI.PointerSize ||
          !Returns.erase({Op.Addr, Op.OriginSeq}))
        return std::nullopt;
      Values.push_back(Op.Inputs[0]);
    }
  }
  if (!Returns.empty())
    return std::nullopt;
  StackOffsetProof Proof(Func, Image.Arch, Image.abiFormat(),
                         StackEntryKind::Call, true, {}, false, {}, nullptr,
                         &Image);
  llvm::ConstantRange Range(TRI.PointerSize * 8, false);
  for (const MedVar &Value : Values)
    Range = Range.unionWith(Proof.scalar(Value));
  if (Range.isEmptySet() || Range.isFullSet() ||
      (Range.getUnsignedMin().isZero() && Range.getUnsignedMax().isAllOnes()))
    return std::nullopt;
  return MedIntegerReturnRange{Image.Arch, TRI.PointerSize,
                               Range.getUnsignedMin().getZExtValue(),
                               Range.getUnsignedMax().getZExtValue()};
}

std::vector<MedVar> entryStackRealignmentRoots(const MedFunc &Func,
                                               Arch Architecture,
                                               BinaryFormat Format) {
  const MedBlock *Entry = nullptr;
  for (const auto &Block : Func.Blocks)
    if (Block.isFunctionEntry(Func.Entry)) {
      if (Entry)
        return {};
      Entry = &Block;
    }
  if (!Entry || !Entry->Preds.empty() || !Entry->ExceptionalPreds.empty())
    return {};
  for (const auto &Block : Func.Blocks) {
    for (int Successor : Block.Succs)
      if (Successor == Entry->Id)
        return {};
    for (const auto &Successor : Block.ExceptionalSuccs)
      if (Successor.BlockId == Entry->Id)
        return {};
  }
  StackOffsetProof Proof(Func, Architecture, Format, StackEntryKind::Call);
  std::vector<MedVar> Roots;
  std::set<const MedOp *> EarlierEntryOps;
  for (const auto &Op : Entry->Ops) {
    if (Proof.realignmentRoot(Op, EarlierEntryOps))
      Roots.push_back(Op.Output);
    EarlierEntryOps.insert(&Op);
  }
  return Roots;
}

/// Whether a return of \p Func takes the word at the stack pointer the
/// function was entered with: a return address, which a call left there.
static bool returnsWhereItWasEntered(const MedFunc &Func, Arch Architecture,
                                     BinaryFormat Format) {
  const TargetRegInfo &TRI = getTargetRegInfo(Architecture);
  const auto IsStackPointer = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer &&
           V.Size == TRI.PointerSize;
  };
  std::map<int, const MedBlock *> Blocks;
  for (const MedBlock &Block : Func.Blocks)
    Blocks.emplace(Block.Id, &Block);
  std::vector<MedVar> Found;
  std::set<int> Seen;
  // What the first \p Count operations of a block leave in the register, or
  // the ends of the blocks in front of it do.
  std::vector<std::pair<const MedBlock *, size_t>> Work;
  for (const MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      if (!Block.Ops[I].Dead && Block.Ops[I].Opcode == NdOp::RETURN)
        Work.emplace_back(&Block, I);
  while (!Work.empty()) {
    const auto [Block, Count] = Work.back();
    Work.pop_back();
    const auto Before = llvm::ArrayRef(Block->Ops).take_front(Count);
    const auto Set = llvm::find_if(llvm::reverse(Before), [&](const MedOp &Op) {
      return !Op.Dead && IsStackPointer(Op.Output);
    });
    if (Set != Before.rend())
      Found.push_back(Set->Output);
    else
      for (int Pred : Block->Preds)
        if (const auto It = Blocks.find(Pred);
            It != Blocks.end() && Seen.insert(Pred).second)
          Work.emplace_back(It->second, It->second->Ops.size());
  }
  return llvm::is_contained(entryStackOffsets(Func, Found, Architecture, Format,
                                              StackEntryKind::Call),
                            std::optional<int64_t>(0));
}

/// Whether \p Func's own accesses prove that no call entered it: each guarded
/// one at a constant from the stack pointer at its entry is aligned with that
/// stack pointer aligned, and misaligned where a call leaves it.  Code a call
/// enters would fault at every one of them, as one that returns to its caller
/// does.
static bool alignedAccessesRefuteCall(const MedFunc &Func, Arch Architecture,
                                      BinaryFormat Format) {
  const uint64_t Residue =
      syntheticEntryStackResidue(Architecture, Format, StackEntryKind::Call);
  if (Architecture != Arch::X64 || !Residue)
    return false;
  std::vector<MedVar> Addresses;
  std::vector<uint64_t> Alignments;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead && isMemoryPreservingGuard(Op, Architecture) &&
          Op.Inputs[0].ConstVal == uint64_t(Intrinsic::RequireAligned) &&
          !Op.Inputs[1].isConst() && Op.Inputs[2].ConstVal > Residue &&
          Op.Inputs[2].ConstVal <= kSyntheticStackAlignment) {
        Addresses.push_back(Op.Inputs[1]);
        Alignments.push_back(Op.Inputs[2].ConstVal);
      }
  if (Addresses.empty())
    return false;
  const auto Offsets = entryStackOffsets(Func, Addresses, Architecture, Format,
                                         StackEntryKind::Call);
  bool Refuted = false;
  for (size_t I = 0; I < Addresses.size(); ++I) {
    if (!Offsets[I])
      continue;
    // The alignment is above the residue, so an address aligned without it
    // is not with it.
    if (uint64_t(*Offsets[I]) & (Alignments[I] - 1))
      return false;
    Refuted = true;
  }
  return Refuted && !returnsWhereItWasEntered(Func, Architecture, Format);
}

StackEntryKind functionEntryKind(const MedFunc &Func, StackEntryKind AtEntry,
                                 Arch Architecture, BinaryFormat Format) {
  // A processor exception with an error code enters as a process does: the
  // stack pointer 16-byte aligned, on no return address. The function's own
  // unwind record says so.
  bool Interrupted = false;
  if (Func.ExceptionMetadata &&
      Func.ExceptionMetadata->CodeRange.Begin == Func.Entry) {
    if (x64EntersBelowAnErrorCode(*Func.ExceptionMetadata))
      return StackEntryKind::ProcessEntry;
    // Without the code the processor leaves the stack pointer where a call
    // does, whatever the function's accesses would need.
    const auto Frame = x64EntryMachineFrame(*Func.ExceptionMetadata);
    Interrupted = Frame && !Frame->DeclaredAt && !Frame->StubBytes;
  }
  if (!Interrupted && alignedAccessesRefuteCall(Func, Architecture, Format))
    return StackEntryKind::ProcessEntry;
  if (AtEntry != StackEntryKind::ProcessEntry)
    return AtEntry;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::RETURN)
        return StackEntryKind::Call;
  return StackEntryKind::ProcessEntry;
}

std::optional<int64_t> entryStackOffset(const MedFunc &Func,
                                        const MedVar &Value, Arch Architecture,
                                        BinaryFormat Format,
                                        StackEntryKind Entry) {
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return std::nullopt;
  return StackOffsetProof(Func, Architecture, Format, Entry,
                          /*FollowJoins=*/true)
      .offset(Value);
}

std::vector<std::optional<int64_t>>
entryStackOffsets(const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
                  Arch Architecture, BinaryFormat Format,
                  StackEntryKind Entry) {
  std::vector<std::optional<int64_t>> Offsets(Values.size());
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return Offsets;
  StackOffsetProof Proof(Func, Architecture, Format, Entry,
                         /*FollowJoins=*/true);
  for (size_t I = 0; I < Values.size(); ++I)
    Offsets[I] = Proof.offset(Values[I]);
  return Offsets;
}

class EntryStackOffsetProof::Proof : public StackOffsetProof {
public:
  using StackOffsetProof::StackOffsetProof;
};

EntryStackOffsetProof::EntryStackOffsetProof(const MedFunc &Func,
                                             Arch Architecture,
                                             BinaryFormat Format,
                                             StackEntryKind Entry)
    : Func(Func), Architecture(Architecture), Format(Format), Entry(Entry) {}

EntryStackOffsetProof::~EntryStackOffsetProof() = default;

EntryStackOffsetProof::Proof *EntryStackOffsetProof::proof() {
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return nullptr;
  if (!Built)
    Built = std::make_unique<Proof>(Func, Architecture, Format, Entry,
                                    /*FollowJoins=*/true);
  return Built.get();
}

std::optional<int64_t> EntryStackOffsetProof::offset(const MedVar &Value) {
  if (Proof *P = proof())
    return P->offset(Value);
  return std::nullopt;
}

bool EntryStackOffsetProof::samePrivateSlot(const MedVar &A, const MedVar &B,
                                            uint16_t Bytes) {
  if (!Bytes)
    return false;
  Proof *P = proof();
  return P && P->samePrivateSlot(A, B, Bytes);
}

std::optional<EntryStackOffsetProof::Alternatives>
EntryStackOffsetProof::fixedAlternatives(const MedVar &Value) {
  if (Proof *P = proof())
    return P->fixedAlternatives(Value);
  return std::nullopt;
}

int64_t privateFrameBias(const MedFunc &Func, Arch Architecture,
                         BinaryFormat Format) {
  const int64_t Bias = stackPointerBias(Architecture);
  if (!Bias || Func.FrameSize <= 0 || Func.SkippedSSA ||
      Func.AnalystStackFrame || Func.IsVariadic ||
      !Func.MutableStackParamHomes.empty() || Func.ExceptionMetadata)
    return 0;

  // A bias is a property of the register, not a reservation of memory.
  // Use an aligned object ending at the ABI stack top only when every
  // memory effect fits. Otherwise keep the register-relative allocation,
  // including its residue. Neither case changes machine displacements.
  EntryStackOffsetProof Proof(Func, Architecture, Format, Func.EntryKind);
  bool SawAccess = false;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        return 0;
      if (!opcodeSupportsMemoryAddressSpace(Op.Opcode))
        continue;
      const bool Store = Op.Opcode == NdOp::STORE && Op.NumInputs == 2;
      if ((!Store && (Op.Opcode != NdOp::LOAD || Op.NumInputs != 1)) ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return 0;
      const auto At = Proof.offset(Op.Inputs[0]);
      const uint16_t Width = Store ? Op.Inputs[1].Size : Op.Output.Size;
      if (!At || !Width || *At < Bias - Func.FrameSize || *At > Bias - Width)
        return 0;
      SawAccess = true;
    }
  return SawAccess ? Bias : 0;
}

std::vector<std::optional<EntryStackOffsetRange>>
entryStackOffsetRanges(const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
                       Arch Architecture, BinaryFormat Format,
                       StackEntryKind Entry,
                       const MedCallReturnRanges *CallReturns) {
  std::vector<std::optional<EntryStackOffsetRange>> Ranges(Values.size());
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return Ranges;
  StackOffsetProof Proof(Func, Architecture, Format, Entry, true, {}, false, {},
                         CallReturns);
  for (size_t I = 0; I < Values.size(); ++I)
    Ranges[I] = Proof.range(Values[I]);
  return Ranges;
}

std::vector<std::optional<int64_t>>
entryStackOffsetUpperBounds(const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
                            Arch Architecture, BinaryFormat Format,
                            StackEntryKind Entry,
                            const MedCallReturnRanges *CallReturns) {
  std::vector<std::optional<int64_t>> Bounds(Values.size());
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return Bounds;
  StackOffsetProof Proof(Func, Architecture, Format, Entry, true, {}, false, {},
                         CallReturns);
  for (size_t I = 0; I < Values.size(); ++I)
    Bounds[I] = Proof.upperBound(Values[I]);
  return Bounds;
}

std::vector<std::optional<int64_t>> entryStackOffsetUpperBoundsWithAllocations(
    const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
    llvm::ArrayRef<ProvenStackAllocation> Allocations, Arch Architecture,
    BinaryFormat Format, StackEntryKind Entry) {
  std::vector<std::optional<int64_t>> Bounds(Values.size());
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return Bounds;
  StackOffsetProof Proof(Func, Architecture, Format, Entry, true);
  for (const ProvenStackAllocation &Allocation : Allocations)
    if (Allocation.Definition && !Allocation.Definition->Dead &&
        Allocation.MaximumBytes <= uint64_t(INT64_MAX))
      Proof.Allocations.insert(Allocation.Definition);
  for (size_t I = 0; I < Values.size(); ++I)
    Bounds[I] = Proof.upperBound(Values[I]);
  return Bounds;
}

std::vector<std::optional<uint64_t>>
entryStackOffsetResidues(const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
                         Arch Architecture, BinaryFormat Format,
                         uint64_t Alignment, StackEntryKind Entry) {
  std::vector<std::optional<uint64_t>> Residues(Values.size());
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty() ||
      Alignment < 2 || (Alignment & (Alignment - 1)) ||
      (TRI.PointerSize == 4 && Alignment > UINT32_MAX))
    return Residues;
  StackOffsetProof Proof(Func, Architecture, Format, Entry,
                         /*FollowJoins=*/true);
  for (size_t I = 0; I < Values.size(); ++I)
    Residues[I] = Proof.residue(Values[I], Alignment);
  return Residues;
}

std::vector<std::optional<int64_t>> entryStackOffsetsFromProvenDefinitions(
    const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
    llvm::ArrayRef<ProvenStackOffset> Seeds, Arch Architecture,
    BinaryFormat Format, StackEntryKind Entry) {
  std::vector<std::optional<int64_t>> Offsets(Values.size());
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return Offsets;
  StackOffsetProof Proof(Func, Architecture, Format, Entry,
                         /*FollowJoins=*/true, Seeds);
  for (size_t I = 0; I < Values.size(); ++I)
    Offsets[I] = Proof.offset(Values[I]);
  return Offsets;
}

std::vector<std::optional<EntryStackOffsetRange>>
entryStackOffsetRangesFromProvenDefinitions(
    const MedFunc &Func, llvm::ArrayRef<MedVar> Values,
    llvm::ArrayRef<ProvenStackOffsetRange> Seeds, Arch Architecture,
    BinaryFormat Format, StackEntryKind Entry) {
  std::vector<std::optional<EntryStackOffsetRange>> Ranges(Values.size());
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return Ranges;
  StackOffsetProof Proof(Func, Architecture, Format, Entry,
                         /*FollowJoins=*/true, {},
                         /*OnlySeededRoots=*/false, Seeds);
  for (size_t I = 0; I < Values.size(); ++I)
    Ranges[I] = Proof.range(Values[I]);
  return Ranges;
}

std::vector<std::optional<int64_t>> stackOffsetsRelativeToDefinition(
    const MedFunc &Func, llvm::ArrayRef<MedVar> Values, const MedOp &Root,
    Arch Architecture, BinaryFormat Format) {
  std::vector<std::optional<int64_t>> Offsets(Values.size());
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return Offsets;
  const ProvenStackOffset Seed{&Root, 0};
  StackOffsetProof Proof(Func, Architecture, Format, StackEntryKind::Call,
                         /*FollowJoins=*/true, {Seed},
                         /*OnlySeededRoots=*/true);
  for (size_t I = 0; I < Values.size(); ++I)
    Offsets[I] = Proof.offset(Values[I]);
  return Offsets;
}

void simplifyProvenStackAlignment(MedFunc &Func, Arch Architecture,
                                  BinaryFormat Format, StackEntryKind Entry) {
  const auto &TRI = getTargetRegInfo(Architecture);
  if ((TRI.PointerSize != 4 && TRI.PointerSize != 8) || Func.Blocks.empty())
    return;
  StackOffsetProof Proof(Func, Architecture, Format, Entry);
  MedBlock &First = Func.Blocks.front();
  if (First.isFunctionEntry(Func.Entry) && First.Preds.empty() &&
      First.ExceptionalPreds.empty() && First.ExceptionalSuccs.empty())
    for (size_t I = 0; I < First.Ops.size(); ++I)
      if (First.Ops[I].Opcode == NdOp::INT_SUB)
        Proof.simplifyAllocation(First.Ops[I],
                                 llvm::ArrayRef(First.Ops).take_front(I),
                                 Func.FrameSize);
  llvm::SmallPtrSet<const MedOp *, 8> Satisfied;
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops)
      if (Architecture == Arch::M68K && Proof.satisfiedStackCheck(Op)) {
        Satisfied.insert(&Op);
      } else if (const auto Aligned = Proof.alignment(Op)) {
        const MedVar Base = Op.Inputs[Aligned->BaseIndex];
        Op.Inputs[0] = Base;
        if (Aligned->Remainder == 0) {
          Op.Opcode = NdOp::COPY;
          Op.NumInputs = 1;
        } else {
          Op.Opcode = NdOp::INT_SUB;
          Op.Inputs[1] = MedVar::makeConst(Aligned->Remainder, Base.Size,
                                           ConstantAddressProvenance::Scalar);
          Op.NumInputs = 2;
        }
      }
  // The proof holds pointers into the operation lists. Erase only once
  // it has finished. A Dead bit alone cannot retire a trapping intrinsic:
  // the liveness pass correctly treats each remaining check as essential.
  if (!Satisfied.empty())
    for (MedBlock &Block : Func.Blocks)
      Block.Ops.erase(std::remove_if(Block.Ops.begin(), Block.Ops.end(),
                                     [&](const MedOp &Op) {
                                       return Satisfied.contains(&Op);
                                     }),
                      Block.Ops.end());
}

} // namespace neverd
