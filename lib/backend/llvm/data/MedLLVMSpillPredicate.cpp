//===- MedLLVMSpillPredicate.cpp - Stack-spill predicates ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Stack-slot predicates for MedLLVMEmitter's global-data resolution:
/// whether a slot's address escapes, whether a matching-key load reloads
/// it, and whether such a reload is used locally.  Together they decide
/// whether a spilled global base keeps its original VA or is symbolized
/// at the store, plus the value-VA folding those walks rely on.
///
//===----------------------------------------------------------------------===//

#include "neverd/Common.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/X86/X86RepAddresses.h"
#include "neverd/object/SectionNames.h"

#define DEBUG_TYPE "neverd-med-llvm-global-data"
#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

static bool isRetainedAddressStore(const MedOp &Op, Arch Target) {
  return Target == Arch::AArch64 && hasValidMedIntrinsicId(Op) &&
         Op.Inputs[0].ConstVal < static_cast<uint64_t>(Intrinsic::_Count) &&
         isAArch64AddressStoreIntrinsic(
             static_cast<Intrinsic>(Op.Inputs[0].ConstVal));
}

void MedLLVMEmitter::ensureAddrPredCache() const {
  if (AddrPredCacheFor == CurMedFunc)
    return;
  AddrPredCacheFor = CurMedFunc;
  SlotAddressEscapesCache.clear();
  SlotMatchingKeyLoadCache.clear();
  EscapingSlotKeys.reset();
  LoadedSlotValues.reset();
  SlotReloadUsedLocallyCache.clear();
  WritableDataSegCache.clear();
  PtrTableUniqueSegCache.clear();
}

bool MedLLVMEmitter::stackSlotAddressEscapes(const MedVar &SlotAddr) const {
  if (!CurMedFunc)
    return false;
  // Prefer the common entry-SP coordinate so an FP-relative load/store and an
  // SP-relative address passed to a callee compare equal. Preserve the legacy
  // identity key as a conservative fallback for frames whose root cannot be
  // proven affine (notably a live-in frame pointer).
  auto keyOf = [&](const MedVar &V) {
    if (auto Canonical = canonicalFrameSlotKey(V))
      return Canonical;
    return addrSlotKey(V, /*Depth=*/0, /*ThroughRegs=*/true);
  };
  auto Target = keyOf(SlotAddr);
  if (!Target)
    return false;
  ensureAddrPredCache();
  if (auto It = SlotAddressEscapesCache.find(*Target);
      It != SlotAddressEscapesCache.end())
    return It->second;
  // The slot's address passed as a call argument: a callee may write an
  // already- symbolized pointer through it (the escaping output-pointer shape,
  // #475). The slot's address stored to memory escapes the same way.
  if (!EscapingSlotKeys) {
    EscapingSlotKeys.emplace();
    for (const auto &CI : CurMedFunc->CallInfos)
      for (const auto &Arg : CI.Args)
        if (auto K = keyOf(Arg))
          EscapingSlotKeys->insert(*K);
    for (const auto &Blk : CurMedFunc->Blocks)
      for (const auto &Op : Blk.Ops) {
        const MedVar *Stored = nullptr;
        if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2)
          Stored = &Op.Inputs[1];
        else if (isRetainedAddressStore(Op, TargetArch) &&
                 aarch64AddressMemoryMedShapeIsValid(Op))
          Stored = &Op.Inputs[kAddressMemoryDataOperand + 1];
        if (Stored)
          if (auto K = keyOf(*Stored))
            EscapingSlotKeys->insert(*K);
      }
  }
  const bool Result = EscapingSlotKeys->count(*Target) != 0;
  SlotAddressEscapesCache[*Target] = Result;
  return Result;
}

bool MedLLVMEmitter::frameSlotHasMatchingKeyLoad(
    const MedVar &StoreAddr) const {
  if (!CurMedFunc)
    return false;
  auto keyOf = [&](const MedVar &V) {
    if (auto Canonical = canonicalFrameSlotKey(V))
      return Canonical;
    return addrSlotKey(V);
  };
  auto SK = keyOf(StoreAddr);
  if (!SK)
    return false;
  ensureAddrPredCache();
  if (auto It = SlotMatchingKeyLoadCache.find(*SK);
      It != SlotMatchingKeyLoadCache.end())
    return It->second;
  if (!LoadedSlotValues) {
    LoadedSlotValues.emplace();
    for (const auto &Blk : CurMedFunc->Blocks)
      for (const auto &Op : Blk.Ops)
        if (Op.Opcode == NdOp::LOAD && Op.NumInputs >= 1 &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
          if (auto LK = keyOf(Op.Inputs[0]))
            (*LoadedSlotValues)[*LK].push_back(Op.Output);
  }
  const bool Result = LoadedSlotValues->count(*SK) != 0;
  SlotMatchingKeyLoadCache[*SK] = Result;
  return Result;
}

bool MedLLVMEmitter::frameAccessesProvenDisjoint(const MedVar &A,
                                                 uint16_t ASize,
                                                 const MedVar &B,
                                                 uint16_t BSize) const {
  const unsigned PointerBytes = getTargetRegInfo(TargetArch).PointerSize;
  if (!CurMedFunc || PointerBytes == 0 || PointerBytes > sizeof(uint64_t) ||
      ASize == 0 || BSize == 0)
    return false;

  // Every nested range/recurrence/exact-slot walk spends the same budget.
  // Independent budgets multiply at call boundaries and post-decrement at
  // zero permits a sibling branch to continue with SIZE_MAX work remaining.
  size_t RemainingProofNodes = FrameProofBudgetForTesting.value_or(8192);
  auto charge = [&]() {
    if (RemainingProofNodes == 0)
      return false;
    --RemainingProofNodes;
    ++AddressProvenanceWork.AliasNodes;
    return true;
  };
  std::map<AddressProvenanceVarKey, std::optional<med_llvm::SlotKey>> ExactMemo;
  auto exactSlot = [&](const MedVar &Value) {
    const auto Key = addressProvenanceVarKey(Value);
    auto It = ExactMemo.find(Key);
    if (It != ExactMemo.end())
      return It->second;
    auto Result =
        canonicalFrameSlotKey(Value, false, nullptr, &RemainingProofNodes);
    ExactMemo.emplace(Key, Result);
    return Result;
  };

  // Intermediate endpoint arithmetic can exceed int64_t by one pointer-width
  // modulus plus an access size.  APInt keeps these proofs portable to MSVC,
  // which has no native 128-bit integer extension, without weakening the
  // overflow checks.
  static constexpr unsigned WideArithmeticBits = 128;
  auto wideSigned = [](int64_t Value) {
    return llvm::APInt(WideArithmeticBits, static_cast<uint64_t>(Value),
                       /*isSigned=*/true);
  };
  auto wideUnsigned = [](uint64_t Value) {
    return llvm::APInt(WideArithmeticBits, Value);
  };

  const auto *UniqueBlocks = uniqueBlocksById();
  if (!UniqueBlocks)
    return false;
  const std::map<int, const MedBlock *> &BlocksById = *UniqueBlocks;

  struct UnsignedRange {
    uint64_t Min = 0;
    uint64_t Max = 0;
  };
  auto maskForSize = [](uint16_t Size) -> std::optional<uint64_t> {
    if (Size == 0 || Size > sizeof(uint64_t))
      return std::nullopt;
    return Size == sizeof(uint64_t) ? std::numeric_limits<uint64_t>::max()
                                    : (uint64_t{1} << (Size * 8)) - 1;
  };
  auto sameValue = [&](const MedVar &Left, const MedVar &Right) {
    return !Left.isConst() && !Right.isConst() &&
           addressProvenanceVarKey(Left) == addressProvenanceVarKey(Right);
  };
  auto constantValue = [&](const MedVar &Value) -> std::optional<uint64_t> {
    if (!Value.isConst() || controlConstantMayRelocate(Value))
      return std::nullopt;
    auto Mask = maskForSize(Value.Size);
    return Mask ? std::optional<uint64_t>(Value.ConstVal & *Mask)
                : std::nullopt;
  };
  auto signedConstant = [&](const MedVar &Value,
                            uint16_t Width) -> std::optional<int64_t> {
    auto Raw = constantValue(Value);
    auto Mask = maskForSize(Width);
    if (!Raw || !Mask)
      return std::nullopt;
    const unsigned Bits = Width * 8;
    uint64_t Result = *Raw & *Mask;
    if (Bits < 64 && (Result & (uint64_t{1} << (Bits - 1))))
      Result |= ~*Mask;
    return static_cast<int64_t>(Result);
  };

  std::function<std::optional<int64_t>(const MedVar &, const MedVar &,
                                       std::set<AddressProvenanceVarKey>)>
      affineStepTo = [&](const MedVar &Start, const MedVar &Root,
                         std::set<AddressProvenanceVarKey> Seen)
      -> std::optional<int64_t> {
    if (Seen.size() >=
            ::neverd::limits::backend::
                kMedLLVMSpillPredicateMedLLVMEmitterFrameAccessesProvenDisjointAffineStepToSeenSizeLimit ||
        Start.isConst() || !charge())
      return std::nullopt;
    if (sameValue(Start, Root))
      return int64_t{0};
    if (!Seen.insert(addressProvenanceVarKey(Start)).second)
      return std::nullopt;
    const MedOp *Def = lookupDef(Start);
    if (!Def || Def->NumInputs < 1 || Def->Output.Size != Root.Size)
      return std::nullopt;
    if (Def->Opcode == NdOp::COPY && Def->Inputs[0].Size == Def->Output.Size)
      return affineStepTo(Def->Inputs[0], Root, std::move(Seen));
    if (Def->Opcode == NdOp::SUBBYTES && Def->NumInputs >= 2 &&
        Def->Inputs[0].Size == Def->Output.Size &&
        constantValue(Def->Inputs[1]) == std::optional<uint64_t>(0))
      return affineStepTo(Def->Inputs[0], Root, std::move(Seen));
    if ((Def->Opcode != NdOp::INT_ADD && Def->Opcode != NdOp::INT_SUB) ||
        Def->NumInputs < 2)
      return std::nullopt;

    const MedVar *Base = &Def->Inputs[0];
    const MedVar *DeltaValue = &Def->Inputs[1];
    if (Def->Opcode == NdOp::INT_ADD && Def->Inputs[0].isConst()) {
      Base = &Def->Inputs[1];
      DeltaValue = &Def->Inputs[0];
    }
    auto Delta = signedConstant(*DeltaValue, Def->Output.Size);
    auto BaseDelta = affineStepTo(*Base, Root, std::move(Seen));
    if (!Delta || !BaseDelta)
      return std::nullopt;
    int64_t SignedDelta = *Delta;
    if (Def->Opcode == NdOp::INT_SUB) {
      if (SignedDelta == std::numeric_limits<int64_t>::min())
        return std::nullopt;
      SignedDelta = -SignedDelta;
    }
    const llvm::APInt Sum = wideSigned(*BaseDelta) + wideSigned(SignedDelta);
    if (!Sum.isSignedIntN(64))
      return std::nullopt;
    return Sum.getSExtValue();
  };

  auto phiBlock = [&](const PhiNode &Phi) -> const MedBlock * {
    for (const MedBlock &Block : CurMedFunc->Blocks)
      for (const PhiNode &Candidate : Block.Phis)
        if (&Candidate == &Phi)
          return &Block;
    return nullptr;
  };
  auto recurrenceEdgeExcludes =
      [&](int PredId, const MedBlock &Successor,
          const MedVar &RecurrenceValue) -> std::optional<uint64_t> {
    auto PredIt = BlocksById.find(PredId);
    if (PredIt == BlocksById.end() || PredIt->second->Succs.size() != 2 ||
        PredIt->second->Ops.empty())
      return std::nullopt;
    const MedBlock &Pred = *PredIt->second;
    const MedOp &Branch = Pred.Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs < 2 ||
        !Branch.Inputs[0].isConst())
      return std::nullopt;

    const uint64_t TargetAddr = Branch.Inputs[0].ConstVal;
    bool SuccessorOnTrue = false;
    bool SawTarget = false;
    bool SawSuccessor = false;
    for (int SuccId : Pred.Succs) {
      auto SuccIt = BlocksById.find(SuccId);
      if (SuccIt == BlocksById.end())
        return std::nullopt;
      SawSuccessor |= SuccId == Successor.Id;
      if (SuccIt->second->StartAddr == TargetAddr) {
        if (SawTarget)
          return std::nullopt;
        SawTarget = true;
        SuccessorOnTrue = SuccId == Successor.Id;
      }
    }
    if (!SawTarget || !SawSuccessor)
      return std::nullopt;

    MedVar Condition = Branch.Inputs[1];
    bool Inverted = false;
    for (unsigned Guard = 0;
         Guard < ::neverd::limits::backend::
                     kMedLLVMSpillPredicateRecurrenceEdgeExcludesGuardLimit;
         ++Guard) {
      const MedOp *Def = lookupDef(Condition);
      if (!Def || Def->NumInputs < 1)
        break;
      if (Def->Opcode == NdOp::COPY &&
          Def->Inputs[0].Size == Def->Output.Size) {
        Condition = Def->Inputs[0];
        continue;
      }
      if (Def->Opcode == NdOp::BOOL_NOT) {
        Inverted = !Inverted;
        Condition = Def->Inputs[0];
        continue;
      }
      break;
    }
    const MedOp *Compare = lookupDef(Condition);
    if (!Compare || Compare->NumInputs < 2 ||
        (Compare->Opcode != NdOp::INT_EQUAL &&
         Compare->Opcode != NdOp::INT_NOTEQUAL))
      return std::nullopt;
    const MedVar *Other = nullptr;
    if (sameValue(Compare->Inputs[0], RecurrenceValue))
      Other = &Compare->Inputs[1];
    else if (sameValue(Compare->Inputs[1], RecurrenceValue))
      Other = &Compare->Inputs[0];
    if (!Other)
      return std::nullopt;
    auto Bound = constantValue(*Other);
    if (!Bound)
      return std::nullopt;

    const bool CompareTrueMeansNotEqual = Compare->Opcode == NdOp::INT_NOTEQUAL;
    const bool EdgeTakesCondition = SuccessorOnTrue != Inverted;
    const bool EdgeMeansNotEqual = EdgeTakesCondition
                                       ? CompareTrueMeansNotEqual
                                       : !CompareTrueMeansNotEqual;
    return EdgeMeansNotEqual ? Bound : std::nullopt;
  };

  std::map<AddressProvenanceVarKey, std::optional<UnsignedRange>> RangeMemo;
  std::set<AddressProvenanceVarKey> RangeActive;
  std::function<std::optional<UnsignedRange>(const MedVar &)> unsignedRange =
      [&](const MedVar &Value) -> std::optional<UnsignedRange> {
    auto Mask = maskForSize(Value.Size);
    if (!Mask || !charge())
      return std::nullopt;
    if (auto Constant = constantValue(Value))
      return UnsignedRange{*Constant, *Constant};
    if (Value.isConst())
      return std::nullopt;

    const AddressProvenanceVarKey Key = addressProvenanceVarKey(Value);
    if (auto It = RangeMemo.find(Key); It != RangeMemo.end())
      return It->second;
    if (!RangeActive.insert(Key).second)
      return std::nullopt;
    auto finish = [&](std::optional<UnsignedRange> Result) {
      RangeActive.erase(Key);
      RangeMemo.emplace(Key, Result);
      return Result;
    };
    auto merge =
        [](std::optional<UnsignedRange> Left,
           std::optional<UnsignedRange> Right) -> std::optional<UnsignedRange> {
      if (!Left || !Right)
        return std::nullopt;
      return UnsignedRange{std::min(Left->Min, Right->Min),
                           std::max(Left->Max, Right->Max)};
    };

    if (const PhiNode *Phi = lookupPhi(Value)) {
      const MedBlock *Owner = phiBlock(*Phi);
      if (!Owner)
        return finish(std::nullopt);
      std::optional<UnsignedRange> Initial;
      struct RecurrenceArm {
        int PredId = -1;
        MedVar Value;
        int64_t Step = 0;
      };
      std::vector<RecurrenceArm> Recurrences;
      bool SawFeasible = false;
      for (const auto &[PredId, Arg] : Phi->Args) {
        PhiEdgeFeasibility Edge = classifyPhiIncomingEdge(*Phi, PredId);
        if (Edge == PhiEdgeFeasibility::Infeasible)
          continue;
        if (Edge != PhiEdgeFeasibility::ProvenFeasible)
          return finish(std::nullopt);
        SawFeasible = true;
        if (auto Step = affineStepTo(Arg, Value, {})) {
          Recurrences.push_back({PredId, Arg, *Step});
          continue;
        }
        auto Arm = unsignedRange(Arg);
        if (!Arm)
          return finish(std::nullopt);
        Initial = Initial ? merge(Initial, Arm) : Arm;
      }
      if (!SawFeasible || !Initial)
        return finish(std::nullopt);
      if (Recurrences.empty())
        return finish(Initial);

      std::optional<RecurrenceArm> Positive;
      for (const RecurrenceArm &Arm : Recurrences) {
        if (Arm.Step == 0)
          continue;
        if (Arm.Step < 0 || Positive)
          return finish(std::nullopt);
        Positive = Arm;
      }
      if (!Positive)
        return finish(Initial);
      if (Initial->Min != Initial->Max)
        return finish(std::nullopt);
      auto Bound =
          recurrenceEdgeExcludes(Positive->PredId, *Owner, Positive->Value);
      const uint64_t Step = static_cast<uint64_t>(Positive->Step);
      if (!Bound || *Bound > *Mask || Step == 0)
        return finish(std::nullopt);
      // A negative byte index often advances to zero at machine width:
      // -48, -44, ..., -4; the zero result takes the exit edge. Its unsigned
      // interval ends immediately below the modulus, without a wrapped value
      // reaching this PHI. Prove that the step hits zero exactly; otherwise
      // the recurrence may wrap past the guard and visit arbitrary slots.
      if (*Bound == 0 && Initial->Min != 0) {
        const uint64_t Distance = (*Mask - Initial->Min) + 1;
        if (Step > Distance || Distance % Step != 0)
          return finish(std::nullopt);
        return finish(UnsignedRange{Initial->Min, *Mask - (Step - 1)});
      }
      if (Initial->Min >= *Bound || Step > *Bound - Initial->Min ||
          ((*Bound - Initial->Min) % Step) != 0)
        return finish(std::nullopt);
      return finish(UnsignedRange{Initial->Min, *Bound - Step});
    }

    const MedOp *Def = lookupDef(Value);
    if (!Def || Def->NumInputs < 1)
      return finish(std::nullopt);
    auto unary = [&]() { return unsignedRange(Def->Inputs[0]); };
    auto binary =
        [&]() -> std::optional<std::pair<UnsignedRange, UnsignedRange>> {
      if (Def->NumInputs < 2)
        return std::nullopt;
      auto Left = unsignedRange(Def->Inputs[0]);
      auto Right = unsignedRange(Def->Inputs[1]);
      return Left && Right ? std::optional(std::pair{*Left, *Right})
                           : std::nullopt;
    };

    switch (Def->Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
      if (auto Input = unary(); Input && Input->Max <= *Mask)
        return finish(Input);
      break;
    case NdOp::INT_SEXT:
      if (auto Input = unary()) {
        auto InputMask = maskForSize(Def->Inputs[0].Size);
        if (InputMask && Input->Max <= (*InputMask >> 1) && Input->Max <= *Mask)
          return finish(Input);
      }
      break;
    case NdOp::SUBBYTES:
      if (Def->NumInputs >= 2 &&
          constantValue(Def->Inputs[1]) == std::optional<uint64_t>(0))
        if (auto Input = unary(); Input && Input->Max <= *Mask)
          return finish(Input);
      break;
    case NdOp::INT_AND:
      if (Def->NumInputs >= 2) {
        if (auto Constant = constantValue(Def->Inputs[0]))
          return finish(UnsignedRange{0, *Constant & *Mask});
        if (auto Constant = constantValue(Def->Inputs[1]))
          return finish(UnsignedRange{0, *Constant & *Mask});
      }
      break;
    case NdOp::INT_ADD:
      if (auto Inputs = binary();
          Inputs && Inputs->first.Max <= *Mask - Inputs->second.Max)
        return finish(UnsignedRange{Inputs->first.Min + Inputs->second.Min,
                                    Inputs->first.Max + Inputs->second.Max});
      break;
    case NdOp::INT_SUB:
      if (auto Inputs = binary();
          Inputs && Inputs->first.Min >= Inputs->second.Max)
        return finish(UnsignedRange{Inputs->first.Min - Inputs->second.Max,
                                    Inputs->first.Max - Inputs->second.Min});
      break;
    case NdOp::INT_MULT:
      if (auto Inputs = binary();
          Inputs && (Inputs->first.Max == 0 ||
                     Inputs->second.Max <= *Mask / Inputs->first.Max))
        return finish(UnsignedRange{Inputs->first.Min * Inputs->second.Min,
                                    Inputs->first.Max * Inputs->second.Max});
      break;
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
      if (Def->NumInputs >= 2)
        if (auto Shift = constantValue(Def->Inputs[1])) {
          const unsigned Bits = Def->Output.Size * 8;
          if (*Shift >= Bits)
            return finish(UnsignedRange{0, 0});
          if (auto Input = unary()) {
            if (Def->Opcode == NdOp::INT_RIGHT)
              return finish(
                  UnsignedRange{Input->Min >> *Shift, Input->Max >> *Shift});
            if (Input->Max <= (*Mask >> *Shift))
              return finish(
                  UnsignedRange{Input->Min << *Shift, Input->Max << *Shift});
          }
        }
      break;
    case NdOp::SELECT:
      if (selectPreservesPointerValues(*Def))
        return finish(merge(unsignedRange(Def->Inputs[1]),
                            unsignedRange(Def->Inputs[2])));
      break;
    default:
      break;
    }
    return finish(std::nullopt);
  };

  struct FrameOffsetRange {
    std::pair<int, int> Root;
    int64_t Min = 0;
    int64_t Max = 0;
  };
  struct FrameRangeProof {
    bool Valid = false;
    std::optional<FrameOffsetRange> Range;
    std::set<AddressProvenanceVarKey> OpenCycles;
  };
  std::set<AddressProvenanceVarKey> ActiveFrameRanges;
  std::map<AddressProvenanceVarKey, FrameRangeProof> ProvenFrameRanges;
  std::function<FrameRangeProof(const MedVar &)> proveFrameOffsetRange =
      [&](const MedVar &Address) -> FrameRangeProof {
    if (Address.isConst() || Address.Size < PointerBytes || !charge())
      return {};
    const AddressProvenanceVarKey Key = addressProvenanceVarKey(Address);
    if (auto It = ProvenFrameRanges.find(Key); It != ProvenFrameRanges.end())
      return It->second;
    if (auto Exact = exactSlot(Address))
      return {true,
              FrameOffsetRange{Exact->first, Exact->second, Exact->second},
              {}};
    if (!ActiveFrameRanges.insert(Key).second)
      return {true, std::nullopt, {Key}};
    auto Cleanup = llvm::scope_exit([&] { ActiveFrameRanges.erase(Key); });
    auto Proof = [&]() -> FrameRangeProof {
      auto extend = [&](const FrameOffsetRange &Base,
                        const UnsignedRange &Delta,
                        bool Subtract) -> std::optional<FrameOffsetRange> {
        const llvm::APInt Min =
            wideSigned(Base.Min) +
            (Subtract ? -wideUnsigned(Delta.Max) : wideUnsigned(Delta.Min));
        const llvm::APInt Max =
            wideSigned(Base.Max) +
            (Subtract ? -wideUnsigned(Delta.Min) : wideUnsigned(Delta.Max));
        if (!Min.isSignedIntN(64) || !Max.isSignedIntN(64))
          return std::nullopt;
        return FrameOffsetRange{Base.Root, Min.getSExtValue(),
                                Max.getSExtValue()};
      };
      auto mergeProofs = [](const FrameRangeProof &Left,
                            const FrameRangeProof &Right) -> FrameRangeProof {
        if (!Left.Valid || !Right.Valid ||
            (Left.Range && Right.Range &&
             Left.Range->Root != Right.Range->Root))
          return {};
        std::optional<FrameOffsetRange> Range =
            Left.Range ? Left.Range : Right.Range;
        if (Left.Range && Right.Range)
          Range = FrameOffsetRange{Left.Range->Root,
                                   std::min(Left.Range->Min, Right.Range->Min),
                                   std::max(Left.Range->Max, Right.Range->Max)};
        auto Cycles = Left.OpenCycles;
        Cycles.insert(Right.OpenCycles.begin(), Right.OpenCycles.end());
        return {true, Range, std::move(Cycles)};
      };

      if (const PhiNode *Phi = lookupPhi(Address)) {
        FrameRangeProof Result;
        bool SawFeasible = false;
        for (const auto &[PredId, Arg] : Phi->Args) {
          PhiEdgeFeasibility Edge = classifyPhiIncomingEdge(*Phi, PredId);
          if (Edge == PhiEdgeFeasibility::Infeasible)
            continue;
          if (Edge != PhiEdgeFeasibility::ProvenFeasible)
            return {};
          FrameRangeProof Arm = proveFrameOffsetRange(Arg);
          if (!Arm.Valid)
            return {};
          Result = SawFeasible ? mergeProofs(Result, Arm) : Arm;
          if (!Result.Valid)
            return {};
          SawFeasible = true;
        }
        return SawFeasible ? Result : FrameRangeProof{};
      }

      const MedOp *Def = lookupDef(Address);
      if (!Def || Def->NumInputs < 1)
        return {};
      if (Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT ||
          Def->Opcode == NdOp::INT_SEXT || Def->Opcode == NdOp::SUBBYTES) {
        if (auto Forwarded = pointerPreservingInput(*Def))
          return proveFrameOffsetRange(*Forwarded);
        return {};
      }
      if ((Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB) &&
          Def->NumInputs >= 2) {
        auto extendProof = [&](const MedVar &BaseValue,
                               const MedVar &DeltaValue,
                               bool Subtract) -> FrameRangeProof {
          FrameRangeProof Base = proveFrameOffsetRange(BaseValue);
          auto Delta = unsignedRange(DeltaValue);
          if (!Base.Valid || !Delta ||
              (!Base.OpenCycles.empty() &&
               (Delta->Min != 0 || Delta->Max != 0)))
            return {};
          if (!Base.Range)
            return Delta->Min == 0 && Delta->Max == 0 ? Base
                                                      : FrameRangeProof{};
          auto Range = extend(*Base.Range, *Delta, Subtract);
          return Range ? FrameRangeProof{true, Range, Base.OpenCycles}
                       : FrameRangeProof{};
        };
        if (FrameRangeProof Left = extendProof(Def->Inputs[0], Def->Inputs[1],
                                               Def->Opcode == NdOp::INT_SUB);
            Left.Valid)
          return Left;
        if (Def->Opcode == NdOp::INT_ADD)
          return extendProof(Def->Inputs[1], Def->Inputs[0], false);
        return {};
      }
      if (selectPreservesPointerValues(*Def)) {
        FrameRangeProof True = proveFrameOffsetRange(Def->Inputs[1]);
        FrameRangeProof False = proveFrameOffsetRange(Def->Inputs[2]);
        return mergeProofs(True, False);
      }
      return {};
    }();
    // Close only a recurrence of this exact value with a known frame range.
    // A sibling's independent unanchored cycle cannot borrow that range.
    // Nonzero arithmetic on open cycles was rejected above; otherwise a
    // seeded cycle could spuriously acquire a finite interval while growing.
    if (Proof.Valid && Proof.Range) {
      Proof.OpenCycles.erase(Key);
      if (Proof.OpenCycles.empty())
        ProvenFrameRanges.emplace(Key, Proof);
    }
    return Proof;
  };
  auto frameOffsetRange =
      [&](const MedVar &Address) -> std::optional<FrameOffsetRange> {
    FrameRangeProof Proof = proveFrameOffsetRange(Address);
    return Proof.Valid && Proof.OpenCycles.empty() ? Proof.Range : std::nullopt;
  };

  auto ARange = frameOffsetRange(A);
  auto BRange = frameOffsetRange(B);

  // A dynamic allocation and its loop count often share a small masked
  // input. Independent intervals lose that correlation. Enumerate the full
  // masked domain only after certifying the pointer/count recurrence pair.
  auto correlatedRange =
      [&](const MedVar &Address) -> std::optional<FrameOffsetRange> {
    MedVar Pointer = Address;
    int64_t AddressDelta = 0;
    for (unsigned Depth = 0;
         Depth != ::neverd::limits::backend::kMaxSpillPredicateDepth; ++Depth) {
      if (!charge())
        return std::nullopt;
      if (lookupPhi(Pointer))
        break;
      const MedOp *Def = lookupDef(Pointer);
      if (!Def)
        return std::nullopt;
      if (auto Input = pointerPreservingInput(*Def)) {
        Pointer = *Input;
        continue;
      }
      if (Def->NumInputs < 2 || Def->Output.Size != PointerBytes ||
          (Def->Opcode != NdOp::INT_ADD && Def->Opcode != NdOp::INT_SUB))
        return std::nullopt;
      const MedVar *Base = &Def->Inputs[0];
      const MedVar *Offset = &Def->Inputs[1];
      if (Def->Opcode == NdOp::INT_ADD && Base->isConst())
        std::swap(Base, Offset);
      auto Delta = signedConstant(*Offset, PointerBytes);
      if (!Delta || Base->Size != PointerBytes)
        return std::nullopt;
      const llvm::APInt Sum =
          wideSigned(AddressDelta) + (Def->Opcode == NdOp::INT_SUB
                                          ? -wideSigned(*Delta)
                                          : wideSigned(*Delta));
      if (!Sum.isSignedIntN(64))
        return std::nullopt;
      AddressDelta = Sum.getSExtValue();
      Pointer = *Base;
    }
    const PhiNode *PointerPhi = lookupPhi(Pointer);
    const MedBlock *Header = PointerPhi ? phiBlock(*PointerPhi) : nullptr;
    if (!Header || Pointer.Size != PointerBytes ||
        PointerPhi->Args.size() != 2 || Header->Preds.size() != 2 ||
        !Header->ExceptionalPreds.empty() ||
        Header->Preds[0] == Header->Preds[1])
      return std::nullopt;
    std::set<int> ActualPreds;
    for (const MedBlock &Block : CurMedFunc->Blocks) {
      if (!charge())
        return std::nullopt;
      for (int Successor : Block.Succs) {
        if (!charge())
          return std::nullopt;
        if (Successor == Header->Id)
          ActualPreds.insert(Block.Id);
      }
      for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs) {
        if (!charge() || Edge.BlockId == Header->Id)
          return std::nullopt;
      }
    }
    if (ActualPreds !=
        std::set<int>(Header->Preds.begin(), Header->Preds.end()))
      return std::nullopt;
    int EntryPred = -1;
    int BackPred = -1;
    MedVar InitialPointer;
    int64_t PointerStep = 0;
    for (const auto &[Pred, Arg] : PointerPhi->Args) {
      if (!charge() || Arg.Size != Pointer.Size ||
          std::find(Header->Preds.begin(), Header->Preds.end(), Pred) ==
              Header->Preds.end() ||
          classifyPhiIncomingEdge(*PointerPhi, Pred) !=
              PhiEdgeFeasibility::ProvenFeasible)
        return std::nullopt;
      auto Step = affineStepTo(Arg, Pointer, {});
      if (Step) {
        if (BackPred != -1 || *Step <= 0)
          return std::nullopt;
        BackPred = Pred;
        PointerStep = *Step;
      } else {
        if (EntryPred != -1)
          return std::nullopt;
        EntryPred = Pred;
        InitialPointer = Arg;
      }
    }
    if (EntryPred == -1 || BackPred == -1 || EntryPred == BackPred)
      return std::nullopt;

    for (const PhiNode &CountPhi : Header->Phis) {
      if (!charge())
        return std::nullopt;
      if (CountPhi.Args.size() != 2 || !maskForSize(CountPhi.Output.Size))
        continue;
      const MedVar *InitialCount = nullptr;
      const MedVar *NextCount = nullptr;
      bool Valid = true;
      for (const auto &[Pred, Arg] : CountPhi.Args) {
        if (Arg.Size != CountPhi.Output.Size ||
            classifyPhiIncomingEdge(CountPhi, Pred) !=
                PhiEdgeFeasibility::ProvenFeasible) {
          Valid = false;
          break;
        }
        if (Pred == EntryPred && !InitialCount)
          InitialCount = &Arg;
        else if (Pred == BackPred && !NextCount)
          NextCount = &Arg;
        else
          Valid = false;
      }
      if (!Valid || !InitialCount || !NextCount)
        continue;
      auto Step = affineStepTo(*NextCount, CountPhi.Output, {});
      if (!Step || *Step >= 0 || *Step == std::numeric_limits<int64_t>::min() ||
          recurrenceEdgeExcludes(BackPred, *Header, *NextCount) !=
              std::optional<uint64_t>(0))
        continue;

      std::vector<std::pair<MedVar, uint64_t>> Seeds;
      std::set<AddressProvenanceVarKey> Seen;
      std::function<void(const MedVar &, unsigned)> findSeeds =
          [&](const MedVar &Value, unsigned Depth) {
            if (!charge() ||
                Depth == ::neverd::limits::backend::kMaxSpillPredicateDepth ||
                Value.isConst() ||
                !Seen.insert(addressProvenanceVarKey(Value)).second)
              return;
            const MedOp *Def = lookupDef(Value);
            if (!Def)
              return;
            if (Def->Opcode == NdOp::INT_AND && Def->NumInputs == 2)
              for (unsigned I = 0; I != 2; ++I)
                if (auto Mask = constantValue(Def->Inputs[I]);
                    Mask && *Mask <= 31 && Def->Output.Size == Value.Size &&
                    Def->Inputs[1 - I].Size == Value.Size)
                  Seeds.emplace_back(Value, *Mask);
            for (unsigned I = 0; I < Def->NumInputs; ++I)
              findSeeds(Def->Inputs[I], Depth + 1);
          };
      findSeeds(*InitialCount, 0);
      for (const auto &[Seed, Mask] : Seeds) {
        std::optional<FrameOffsetRange> Result;
        bool Complete = true;
        for (uint64_t Binding = 0; Binding <= Mask; ++Binding) {
          std::function<std::optional<uint64_t>(const MedVar &, unsigned)>
              eval = [&](const MedVar &Value,
                         unsigned Depth) -> std::optional<uint64_t> {
            auto WidthMask = maskForSize(Value.Size);
            if (!charge() ||
                Depth == ::neverd::limits::backend::kMaxSpillPredicateDepth ||
                !WidthMask)
              return std::nullopt;
            if (sameValue(Value, Seed))
              return Binding;
            if (auto Constant = constantValue(Value))
              return Constant;
            const MedOp *Def = lookupDef(Value);
            if (!Def || Def->NumInputs < 1)
              return std::nullopt;
            auto Left = eval(Def->Inputs[0], Depth + 1);
            if (!Left)
              return std::nullopt;
            switch (Def->Opcode) {
            case NdOp::COPY:
            case NdOp::INT_ZEXT:
              return *Left & *WidthMask;
            case NdOp::SUBBYTES:
              if (Def->NumInputs == 2 &&
                  constantValue(Def->Inputs[1]) == std::optional<uint64_t>(0))
                return *Left & *WidthMask;
              return std::nullopt;
            case NdOp::INT_NEG2:
              if (Def->Inputs[0].Size != Value.Size)
                return std::nullopt;
              return (uint64_t{0} - *Left) & *WidthMask;
            default:
              break;
            }
            if (Def->NumInputs != 2 || Def->Inputs[0].Size != Value.Size)
              return std::nullopt;
            auto Right = eval(Def->Inputs[1], Depth + 1);
            if (!Right)
              return std::nullopt;
            switch (Def->Opcode) {
            case NdOp::INT_ADD:
              return (*Left + *Right) & *WidthMask;
            case NdOp::INT_SUB:
              return (*Left - *Right) & *WidthMask;
            case NdOp::INT_MULT:
              return (*Left * *Right) & *WidthMask;
            case NdOp::INT_AND:
              return (*Left & *Right) & *WidthMask;
            case NdOp::INT_LEFT:
              return *Right >= Value.Size * 8 ? 0
                                              : (*Left << *Right) & *WidthMask;
            case NdOp::INT_RIGHT:
              return *Right >= Value.Size * 8 ? 0 : *Left >> *Right;
            default:
              return std::nullopt;
            }
          };
          std::function<std::optional<FrameOffsetRange>(const MedVar &,
                                                        unsigned)>
              frame = [&](const MedVar &Value,
                          unsigned Depth) -> std::optional<FrameOffsetRange> {
            if (!charge() ||
                Depth == ::neverd::limits::backend::kMaxSpillPredicateDepth ||
                Value.isConst())
              return std::nullopt;
            if (auto Exact = exactSlot(Value))
              return FrameOffsetRange{Exact->first, Exact->second,
                                      Exact->second};
            const MedOp *Def = lookupDef(Value);
            if (!Def)
              return std::nullopt;
            if (auto Input = pointerPreservingInput(*Def))
              return frame(*Input, Depth + 1);
            if (Def->NumInputs != 2 || Def->Output.Size < PointerBytes ||
                (Def->Opcode != NdOp::INT_ADD && Def->Opcode != NdOp::INT_SUB))
              return std::nullopt;
            for (unsigned I = 0; I != (Def->Opcode == NdOp::INT_ADD ? 2u : 1u);
                 ++I) {
              auto Base = frame(Def->Inputs[I], Depth + 1);
              if (!Base)
                continue;
              auto Raw = eval(Def->Inputs[1 - I], Depth + 1);
              if (!Raw)
                continue;
              const llvm::APInt Delta(PointerBytes * 8, *Raw);
              const llvm::APInt Offset = wideSigned(Base->Min) +
                                         (Def->Opcode == NdOp::INT_SUB
                                              ? -Delta.sext(WideArithmeticBits)
                                              : Delta.sext(WideArithmeticBits));
              if (!Offset.isSignedIntN(64))
                return std::nullopt;
              return FrameOffsetRange{Base->Root, Offset.getSExtValue(),
                                      Offset.getSExtValue()};
            }
            return std::nullopt;
          };
          auto Count = eval(*InitialCount, 0);
          auto Initial = frame(InitialPointer, 0);
          const uint64_t Decrement = static_cast<uint64_t>(-*Step);
          if (!Count || !Initial || *Count == 0 || *Count % Decrement != 0 ||
              *Count / Decrement >
                  ::neverd::limits::backend::
                      kMedLLVMSpillPredicateMedLLVMEmitterFrameAccessesProvenDisjointCorrelatedRangeCountDecrementLimit) {
            Complete = false;
            break;
          }
          const llvm::APInt Min =
              wideSigned(Initial->Min) + wideSigned(AddressDelta);
          const llvm::APInt Max =
              Min +
              wideSigned(PointerStep) * wideUnsigned(*Count / Decrement - 1);
          if (!Min.isSignedIntN(64) || !Max.isSignedIntN(64) ||
              (Result && Result->Root != Initial->Root)) {
            Complete = false;
            break;
          }
          FrameOffsetRange Arm{Initial->Root, Min.getSExtValue(),
                               Max.getSExtValue()};
          Result = Result ? FrameOffsetRange{Result->Root,
                                             std::min(Result->Min, Arm.Min),
                                             std::max(Result->Max, Arm.Max)}
                          : Arm;
        }
        if (Complete && Result && RemainingProofNodes != 0)
          return Result;
      }
    }
    return std::nullopt;
  };
  if (!ARange)
    ARange = correlatedRange(A);
  if (!BRange)
    BRange = correlatedRange(B);
  if (!ARange || !BRange || ARange->Root != BRange->Root)
    return false;

  // Two byte ranges alias after pointer-width wrapping iff the signed
  // difference interval contains a multiple of 2^N.
  const llvm::APInt Modulus = wideUnsigned(1).shl(PointerBytes * 8);
  const llvm::APInt DifferenceMin =
      wideSigned(ARange->Min) -
      (wideSigned(BRange->Max) + wideUnsigned(BSize - 1));
  const llvm::APInt DifferenceMax =
      (wideSigned(ARange->Max) + wideUnsigned(ASize - 1)) -
      wideSigned(BRange->Min);
  auto floorDiv = [](const llvm::APInt &Value, const llvm::APInt &Divisor) {
    if (!Value.isNegative())
      return Value.sdiv(Divisor);
    const llvm::APInt One(Value.getBitWidth(), 1);
    return -((-Value + Divisor - One).sdiv(Divisor));
  };
  auto ceilDiv = [&](const llvm::APInt &Value, const llvm::APInt &Divisor) {
    return -floorDiv(-Value, Divisor);
  };
  return ceilDiv(DifferenceMin, Modulus).sgt(floorDiv(DifferenceMax, Modulus));
}

std::optional<MedLLVMEmitter::FrameReloadOccurrenceKey>
MedLLVMEmitter::frameReloadOccurrenceKey(const MedOp &Load) {
  if (Load.Opcode != NdOp::LOAD || Load.NumInputs < 1 || Load.NumInputs > 6 ||
      Load.Output.Size == 0 ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return std::nullopt;
  std::array<AddressProvenanceVarKey, 6> Inputs{};
  for (uint8_t I = 0; I < Load.NumInputs; ++I)
    Inputs[I] = addressProvenanceVarKey(Load.Inputs[I]);
  return FrameReloadOccurrenceKey{static_cast<int>(Load.Opcode),
                                  static_cast<int>(Load.MemoryOrdering),
                                  Load.NumInputs,
                                  Load.Addr,
                                  Load.OriginSeq,
                                  Load.Output.Size,
                                  addressProvenanceVarKey(Load.Output),
                                  std::move(Inputs)};
}

void MedLLVMEmitter::invalidateFrameReloadSourceCache() const {
  FrameReloadSourceCacheFor = nullptr;
  FrameReloadOccurrenceIndexState = FrameReloadCacheState::Empty;
  FrameReloadOccurrenceIndex.clear();
  AmbiguousFrameReloadOccurrences.clear();
  FrameReloadSourceState = FrameReloadCacheState::Empty;
  FrameReloadBuildSawReentrantQuery = false;
  FrameReloadSourceCache.clear();
  FrameReloadAnalysisBuilt = false;
  FrameReloadIndex = {};
  ++FrameReloadSourceGeneration;
}

bool MedLLVMEmitter::ensureFrameReloadOccurrenceIndex() const {
  if (FrameReloadSourceCacheFor != CurMedFunc) {
    invalidateFrameReloadSourceCache();
    FrameReloadSourceCacheFor = CurMedFunc;
  }
  if (!CurMedFunc)
    return false;
  if (FrameReloadOccurrenceIndexState == FrameReloadCacheState::Ready)
    return true;
  if (FrameReloadOccurrenceIndexState == FrameReloadCacheState::Building)
    return false;

  FrameReloadOccurrenceIndexState = FrameReloadCacheState::Building;
  ++FrameReloadSourceWork.IndexBuilds;
  decltype(FrameReloadOccurrenceIndex) NextIndex;
  decltype(AmbiguousFrameReloadOccurrences) NextAmbiguous;
  for (size_t BlockIndex = 0; BlockIndex < CurMedFunc->Blocks.size();
       ++BlockIndex) {
    const MedBlock &Block = CurMedFunc->Blocks[BlockIndex];
    for (size_t OpIndex = 0; OpIndex < Block.Ops.size(); ++OpIndex) {
      auto Key = frameReloadOccurrenceKey(Block.Ops[OpIndex]);
      if (!Key || NextAmbiguous.count(*Key) != 0)
        continue;
      auto [It, Inserted] = NextIndex.emplace(
          *Key, FrameReloadOccurrenceLocator{BlockIndex, OpIndex});
      if (!Inserted) {
        NextIndex.erase(It);
        NextAmbiguous.insert(*Key);
      }
    }
  }

  // Publish only the complete index. The MedFunc body is immutable throughout
  // emission, so these numeric locators remain stable until the owner changes.
  FrameReloadOccurrenceIndex = std::move(NextIndex);
  AmbiguousFrameReloadOccurrences = std::move(NextAmbiguous);
  FrameReloadOccurrenceIndexState = FrameReloadCacheState::Ready;
  return true;
}
void MedLLVMEmitter::ensureFrameReloadAnalysis() const {
  if (!CurMedFunc || FrameReloadAnalysisBuilt)
    return;
  FrameReloadAnalysisBuilt = true;
  ++FrameReloadAnalysisBuilds;
  const MedFunc &Func = *CurMedFunc;
  std::map<int, const MedBlock *> BlocksById;
  for (const MedBlock &Block : Func.Blocks)
    if (!BlocksById.emplace(Block.Id, &Block).second)
      return;
  auto isMemoryWrite = [](NdOp Opcode) {
    return Opcode == NdOp::STORE || Opcode == NdOp::ATOMIC_XCHG ||
           Opcode == NdOp::ATOMIC_ADD || Opcode == NdOp::ATOMIC_CMPXCHG;
  };
  std::map<int, std::set<int>> DeclaredPreds;
  for (const MedBlock &Block : Func.Blocks) {
    auto [It, Inserted] =
        FrameReloadIndex.Blocks.emplace(Block.Id, FrameReloadBlock{});
    if (!Inserted)
      return;
    FrameReloadBlock &Indexed = It->second;
    if (Block.StartAddr == Func.Entry) {
      if (FrameReloadIndex.EntryBlockId >= 0)
        return;
      FrameReloadIndex.EntryBlockId = Block.Id;
    }
    Indexed.Successors = Block.Succs;
    for (int Successor : Block.Succs) {
      ControlValueBindings Facts =
          frameEdgeEqualityFacts(Block, Successor, BlocksById);
      if (!Facts.empty())
        Indexed.EqualityFacts.emplace(Successor, std::move(Facts));
    }
    for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
      if (Edge.BlockId >= 0)
        Indexed.Successors.push_back(Edge.BlockId);
    auto &Declared = DeclaredPreds[Block.Id];
    Declared.insert(Block.Preds.begin(), Block.Preds.end());
    for (const ExceptionalEdge &Edge : Block.ExceptionalPreds)
      if (Edge.BlockId >= 0)
        Declared.insert(Edge.BlockId);
    for (std::size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (isRetainedAddressStore(Op, TargetArch)) {
        FrameReloadWrite Write;
        Write.Index = I;
        Write.OriginalStore = &Op;
        Indexed.Writes.push_back(std::move(Write));
      }
      if (isMemoryWrite(Op.Opcode) &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        FrameReloadWrite Write;
        Write.Index = I;
        Write.HasAddress = Op.NumInputs >= 1;
        Write.IsStore = Op.Opcode == NdOp::STORE;
        if (Write.HasAddress)
          Write.Address = Op.Inputs[0];
        if (Write.IsStore && Op.NumInputs >= 2) {
          Write.HasValue = true;
          Write.Value = Op.Inputs[1];
          Write.Size = Op.Inputs[1].Size;
        } else {
          Write.HasValue = Op.Output.Size != 0;
          Write.Value = Op.Output;
          Write.Size = Op.Output.Size;
        }
        Indexed.Writes.push_back(std::move(Write));
      }
      if (auto Key = frameReloadOccurrenceKey(Op)) {
        FrameReloadLoadSite Site;
        Site.BlockId = Block.Id;
        Site.Index = I;
        if (!FrameReloadIndex.Loads.emplace(*Key, std::move(Site)).second)
          return;
      }
    }
  }
  if (FrameReloadIndex.EntryBlockId < 0)
    return;
  for (const auto &[Id, Block] : FrameReloadIndex.Blocks) {
    for (int SuccId : Block.Successors) {
      auto It = FrameReloadIndex.Blocks.find(SuccId);
      if (It == FrameReloadIndex.Blocks.end())
        return;
      It->second.StructuralPreds.insert(Id);
    }
  }
  for (const auto &[Id, Block] : FrameReloadIndex.Blocks) {
    auto It = DeclaredPreds.find(Id);
    if (It == DeclaredPreds.end() || It->second != Block.StructuralPreds)
      return;
  }
  std::vector<int> Pending{FrameReloadIndex.EntryBlockId};
  while (!Pending.empty()) {
    const int Id = Pending.back();
    Pending.pop_back();
    auto &Block = FrameReloadIndex.Blocks.at(Id);
    if (Block.EntryReachable)
      continue;
    Block.EntryReachable = true;
    Pending.insert(Pending.end(), Block.Successors.begin(),
                   Block.Successors.end());
  }
  FrameReloadIndex.Valid = true;
}

bool MedLLVMEmitter::collectFrameReloadSources(
    const MedOp &Load, std::vector<MedVar> &Sources,
    FrameReloadSourceMode Mode) const {
  Sources.clear();
  ++FrameReloadSourceWork.Queries;

  // Feasible-edge construction has not published a complete graph. Do not
  // consume an older terminal answer or create a new one in that provisional
  // generation.
  const bool BuildingFeasibleEdges =
      FeasibleEdgesFor == CurMedFunc &&
      FeasibleEdgeState == FeasibleEdgeCacheState::Building;
  if (BuildingFeasibleEdges) {
    // This is a semantic dependency re-entering an unpublished CFG
    // transaction. Make the feasible-edge builder discard every earlier
    // constant-condition pruning decision and republish from structure only;
    // returning a provisional negative here is conservative only when the
    // whole generation observes that sticky fallback.
    FeasibleEdgeBuildSawReentrantQuery = true;
    if (FrameReloadSourceState == FrameReloadCacheState::Building)
      FrameReloadBuildSawReentrantQuery = true;
    return false;
  }

  if (!CurMedFunc)
    return false;
  // Establish one complete feasible-CFG generation before opening the frame
  // proof transaction. Its start/publication invalidations then happen before
  // the occurrence index and source result are built, rather than rolling a
  // first otherwise-successful query back after callers have consumed it.
  ensureFeasibleEdgeCache();
  if (FeasibleEdgesFor != CurMedFunc ||
      FeasibleEdgeState != FeasibleEdgeCacheState::Ready)
    return false;

  auto Key = frameReloadOccurrenceKey(Load);
  if (!Key || !ensureFrameReloadOccurrenceIndex() ||
      AmbiguousFrameReloadOccurrences.count(*Key) != 0)
    return false;
  auto Locator = FrameReloadOccurrenceIndex.find(*Key);
  if (Locator == FrameReloadOccurrenceIndex.end() || !CurMedFunc ||
      Locator->second.BlockIndex >= CurMedFunc->Blocks.size())
    return false;
  const MedBlock &Block = CurMedFunc->Blocks[Locator->second.BlockIndex];
  if (Locator->second.OpIndex >= Block.Ops.size())
    return false;
  const MedOp &IndexedLoad = Block.Ops[Locator->second.OpIndex];
  // A copied lookalike is not an occurrence in this function. The indexed
  // operation itself is: its stable key is Key, computed from it above.
  if (&IndexedLoad != &Load)
    return false;

  if (FrameReloadSourceState == FrameReloadCacheState::Building) {
    FrameReloadBuildSawReentrantQuery = true;
    return false;
  }
  const auto CacheKey = std::make_pair(*Key, Mode);
  if (auto It = FrameReloadSourceCache.find(CacheKey);
      It != FrameReloadSourceCache.end()) {
    ++FrameReloadSourceWork.Hits;
    Sources = It->second.Sources;
    return It->second.Proven;
  }

  FrameReloadSourceState = FrameReloadCacheState::Building;
  FrameReloadBuildSawReentrantQuery = false;
  ++FrameReloadSourceWork.Builds;
  std::vector<MedVar> NextSources;
  const bool Proven =
      collectFrameReloadSourcesUncached(Load, NextSources, Mode);

  const bool CanPublish =
      FrameReloadSourceCacheFor == CurMedFunc &&
      FrameReloadSourceState == FrameReloadCacheState::Building &&
      !FrameReloadBuildSawReentrantQuery &&
      !(FeasibleEdgesFor == CurMedFunc &&
        FeasibleEdgeState == FeasibleEdgeCacheState::Building);
  if (!CanPublish) {
    if (FrameReloadSourceCacheFor == CurMedFunc &&
        FrameReloadSourceState == FrameReloadCacheState::Building)
      FrameReloadSourceState = FrameReloadSourceCache.empty()
                                   ? FrameReloadCacheState::Empty
                                   : FrameReloadCacheState::Ready;
    FrameReloadBuildSawReentrantQuery = false;
    Sources.clear();
    return false;
  }

  auto [Published, Inserted] = FrameReloadSourceCache.emplace(
      CacheKey, FrameReloadSourceResult{Proven, NextSources});
  (void)Inserted;
  FrameReloadSourceState = FrameReloadCacheState::Ready;
  Sources = Published->second.Sources;
  return Published->second.Proven;
}

bool MedLLVMEmitter::frameReloadHasAllPathInitializer(const MedOp &Load) const {
  if (!CurMedFunc || CurMedFunc->ExceptionMetadata ||
      Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
      Load.Output.Size == 0 ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto Slot = canonicalFrameSlotKey(Load.Inputs[0]);
  if (!Slot)
    return false;
  const MedBlock *Entry = nullptr;
  bool Member = false;
  for (const auto &Block : CurMedFunc->Blocks) {
    if (!Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty())
      return false;
    if (Block.StartAddr == CurMedFunc->Entry) {
      if (Entry)
        return false;
      Entry = &Block;
    }
    for (const auto &Op : Block.Ops)
      Member |= &Op == &Load;
  }
  if (!Entry || !Member || Load.Output.Size > 64)
    return false;
  // Initialization is per byte: one full-width store, or several narrower
  // stores that together cover the reloaded range, as when bytes written one
  // at a time are later moved as a word.  Each bit of a coverage mask is one
  // reloaded byte.
  const uint16_t Width = Load.Output.Size;
  const uint64_t Complete =
      Width == 64 ? ~uint64_t{0} : (uint64_t{1} << Width) - 1;
  auto coverage = [&](const MedOp &Op) -> uint64_t {
    if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None || Op.Inputs[1].Size == 0)
      return 0;
    const auto Stored = canonicalFrameSlotKey(Op.Inputs[0]);
    if (!Stored || Stored->first != Slot->first)
      return 0;
    if (Stored->second <=
            -::neverd::limits::backend::kMedLLVMSpillPredicateCoverageLimit ||
        Stored->second >=
            ::neverd::limits::backend::kMedLLVMSpillPredicateCoverageLimit ||
        Slot->second <=
            -::neverd::limits::backend::kMedLLVMSpillPredicateCoverageLimit ||
        Slot->second >=
            ::neverd::limits::backend::kMedLLVMSpillPredicateCoverageLimit)
      return 0;
    const int64_t Begin = std::max(Stored->second, Slot->second);
    const int64_t End = std::min(Stored->second + Op.Inputs[1].Size,
                                 Slot->second + int64_t{Width});
    if (Begin >= End)
      return 0;
    const uint64_t Bytes = static_cast<uint64_t>(End - Begin);
    const uint64_t Run =
        Bytes == 64 ? ~uint64_t{0} : (uint64_t{1} << Bytes) - 1;
    return Run << (Begin - Slot->second);
  };
  // The entry prefix is sufficient without consulting the CFG index. It also
  // remains usable during a provisional feasible-edge transaction.
  uint64_t EntryCovered = 0;
  for (const auto &Op : Entry->Ops) {
    if (&Op == &Load || Op.Opcode == NdOp::COND_BR ||
        Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::INDIR_BR ||
        Op.Opcode == NdOp::RETURN)
      break;
    EntryCovered |= coverage(Op);
    if (EntryCovered == Complete)
      return true;
  }

  // A later full-width STORE can initialize the slot too, provided every
  // structural path to this exact LOAD passes one. Reaching-source analysis
  // may still be incomplete when an indexed write could alias the slot; this
  // certificate establishes initialization only. The caller separately audits
  // every possibly aliasing write for scalar provenance.
  if (!FrameReloadAnalysisBuilt || !FrameReloadIndex.Valid)
    return false;
  const auto Key = frameReloadOccurrenceKey(Load);
  if (!Key)
    return false;
  const auto SiteIt = FrameReloadIndex.Loads.find(*Key);
  if (SiteIt == FrameReloadIndex.Loads.end())
    return false;
  const FrameReloadLoadSite Site = SiteIt->second;
  const auto *UniqueBlocks = uniqueBlocksById();
  if (!UniqueBlocks)
    return false;
  const std::map<int, const MedBlock *> &Blocks = *UniqueBlocks;
  const auto LoadBlock = Blocks.find(Site.BlockId);
  if (LoadBlock == Blocks.end() ||
      Site.Index >= LoadBlock->second->Ops.size() ||
      &LoadBlock->second->Ops[Site.Index] != &Load)
    return false;

  // Explore (block, covered bytes) states.  A mask has at most Width set
  // bits, and it only grows along a path, so the state space stays bounded.
  std::set<std::pair<int, uint64_t>> Visited;
  std::vector<std::pair<int, uint64_t>> Work{
      {FrameReloadIndex.EntryBlockId, 0}};
  bool SawLoad = false;
  while (!Work.empty()) {
    const auto [BlockId, PreviouslyCovered] = Work.back();
    Work.pop_back();
    if (!Visited.emplace(BlockId, PreviouslyCovered).second)
      continue;
    if (Visited.size() > limits::kMaxFrameInitializerStates)
      return false;
    const auto It = Blocks.find(BlockId);
    const auto Indexed = FrameReloadIndex.Blocks.find(BlockId);
    if (It == Blocks.end() || Indexed == FrameReloadIndex.Blocks.end())
      return false;
    const MedBlock &Block = *It->second;
    const size_t Boundary =
        BlockId == Site.BlockId ? Site.Index : Block.Ops.size();
    uint64_t Covered = PreviouslyCovered;
    for (size_t I = 0; I < Boundary; ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::INDIR_BR)
        return false;
      Covered |= coverage(Op);
    }
    if (BlockId == Site.BlockId) {
      SawLoad = true;
      if (Covered != Complete)
        return false;
      continue;
    }
    for (int Successor : Indexed->second.Successors)
      Work.emplace_back(Successor, Covered);
  }
  return SawLoad;
}

bool MedLLVMEmitter::indexedStoreAvoidsSlot(
    const MedVar &Address, const MedVar *SeparateIndex, uint16_t Width,
    const med_llvm::SlotKey &Slot, uint16_t SlotWidth, size_t &Work) const {
  const unsigned Bytes = getTargetRegInfo(TargetArch).PointerSize;
  if (Bytes == 0 || Bytes > sizeof(uint64_t) || Address.Size != Bytes ||
      !Width || !SlotWidth || Work == 0)
    return false;
  const auto *Blocks = uniqueBlocksById();
  if (!Blocks || !FrameReloadIndex.Valid)
    return false;
  auto charge = [&](size_t Cost = 1) {
    if (Cost > Work) {
      Work = 0;
      return false;
    }
    Work -= Cost;
    AddressProvenanceWork.AliasNodes += Cost;
    return true;
  };
  auto uncopy = [&](MedVar V) {
    while (!V.isConst() && charge()) {
      const MedOp *D = lookupDef(V);
      if (!D || D->Opcode != NdOp::COPY || D->NumInputs != 1 ||
          D->Inputs[0].Size != Bytes || D->Output.Size != Bytes ||
          addressProvenanceVarKey(D->Inputs[0]) == addressProvenanceVarKey(V))
        break;
      V = D->Inputs[0];
    }
    return V;
  };

  // A store to p[n - k] after selecting a buffer. Keep the full store
  // width in the proof, including a write that straddles the end.
  llvm::APInt Offset(Bytes * 8, 0);
  auto peelConstant = [&](MedVar Value) {
    const MedOp *Def = lookupDef(Value);
    if (!Def || Def->NumInputs != 2 || Def->Output.Size != Bytes ||
        (Def->Opcode != NdOp::INT_ADD && Def->Opcode != NdOp::INT_SUB) ||
        !Def->Inputs[1].isConst() || !Def->Inputs[1].Size ||
        Def->Inputs[1].Size > Bytes ||
        controlConstantMayRelocate(Def->Inputs[1]) ||
        Def->Inputs[0].Size != Bytes)
      return Value;
    // INT_ADD and INT_SUB zero-extend the narrower input. In particular,
    // AArch64 can subtract an i32 immediate from a full-width index.
    const auto &C = Def->Inputs[1];
    llvm::APInt Amount =
        llvm::APInt(C.Size * 8, C.ConstVal).zextOrTrunc(Bytes * 8);
    if (Def->Opcode == NdOp::INT_SUB)
      Amount.negate();
    Offset += Amount;
    return Def->Inputs[0];
  };
  // x86 usually displaces the sum. AArch64 may displace the index
  // first, or retain the base and the index as instruction operands.
  MedVar Base = Address, Index;
  if (SeparateIndex) {
    Index = *SeparateIndex;
  } else {
    const MedOp *End = lookupDef(peelConstant(Address));
    if (!End || End->Opcode != NdOp::INT_ADD || End->NumInputs != 2 ||
        End->Output.Size != Bytes || End->Inputs[0].Size != Bytes ||
        End->Inputs[1].Size != Bytes)
      return false;
    Base = End->Inputs[0];
    Index = End->Inputs[1];
    if (!varMayBeFrameAddress(Base))
      std::swap(Base, Index);
  }
  if (!lookupPhi(Base) || Index.Size != Bytes || !varMayBeFrameAddress(Base) ||
      varMayBeFrameAddress(Index))
    return false;
  Index = peelConstant(uncopy(Index));
  if (!Offset.isNegative())
    return false;

  // Join the two PHIs by predecessor, never by vector position. The
  // frame reload index already checked structural predecessors against
  // successors. No exceptional entry can supply an unrecorded arm.
  ensurePhiEdgeIndex();
  auto paired = [&](const MedVar &P, const MedVar &N, auto Visit) {
    const auto *PP = lookupPhi(P);
    const auto *NP = lookupPhi(N);
    if (!PP || !NP || P.Size != Bytes || N.Size != Bytes ||
        addressProvenanceVarKey(PP->Output) != addressProvenanceVarKey(P) ||
        addressProvenanceVarKey(NP->Output) != addressProvenanceVarKey(N) ||
        PP->Args.empty() || PP->Args.size() != NP->Args.size() ||
        !charge(PP->Args.size()))
      return false;
    const auto PI = PhiOwnerBlocks.find(PP), NI = PhiOwnerBlocks.find(NP);
    if (PI == PhiOwnerBlocks.end() || NI == PhiOwnerBlocks.end() ||
        PI->second != NI->second || PI->second == FrameReloadIndex.EntryBlockId)
      return false;
    const int Join = PI->second;
    const auto &Block = *Blocks->at(Join);
    const auto &Info = FrameReloadIndex.Blocks.at(Join);
    if (!Info.EntryReachable || !Block.ExceptionalPreds.empty() ||
        Block.Preds.size() != Info.StructuralPreds.size() ||
        PP->Args.size() != Info.StructuralPreds.size())
      return false;
    std::map<int, MedVar> Values;
    for (const auto &[Pred, V] : NP->Args)
      if (!Info.StructuralPreds.count(Pred) || V.Size != Bytes ||
          !Values.emplace(Pred, V).second)
        return false;
    for (const auto &[Pred, V] : PP->Args) {
      auto It = Values.find(Pred);
      if (It == Values.end() || V.Size != Bytes || !charge() ||
          !Visit(Pred, Join, uncopy(V), uncopy(It->second)))
        return false;
      Values.erase(It);
    }
    return Values.empty() && Work;
  };

  // Use a wider signed coordinate for both ends. No guest-width wrap
  // can connect these two ranges, even if the first index is zero.
  constexpr unsigned Wide = 128;
  const auto Signed = [](int64_t V) { return llvm::APInt(Wide, V, true); };
  const auto Low = llvm::APInt::getSignedMinValue(Bytes * 8).sext(Wide);
  const auto High = llvm::APInt::getSignedMaxValue(Bytes * 8).sext(Wide);
  const auto SlotBegin = Signed(Slot.second);
  const auto SlotLast = SlotBegin + (SlotWidth - 1);
  if (SlotBegin.slt(Low) || SlotLast.sgt(High))
    return false;
  auto disjoint = [&](const med_llvm::SlotKey &Root, uint64_t Bound) {
    const auto Begin = Signed(Root.second) + Offset.sext(Wide);
    const auto Last = Begin + Bound + (Width - 1);
    return Root.first == Slot.first && Begin.sge(Low) && Last.sle(High) &&
           (Last.slt(SlotBegin) || Begin.sgt(SlotLast));
  };

  // The absence of a visible frame root is insufficient on an
  // alternative path. A load or an arbitrary call may hide it. Accept
  // only a caller-supplied pointer or a proven non-frame call result.
  auto externalBuffer = [&](const MedVar &P) {
    const MedOp *D = lookupDef(P);
    if (!charge() || lookupPhi(P))
      return false;
    if (P.SSAVer == 0 && (P.Kind == MedVar::Param || P.Kind == MedVar::Reg) &&
        (!D || (D->Opcode == NdOp::COPY && D->NumInputs == 1 &&
                addressProvenanceVarKey(D->Inputs[0]) ==
                    addressProvenanceVarKey(P)))) {
      if (!charge(CurMedFunc->Params.size()))
        return false;
      return llvm::any_of(CurMedFunc->Params, [&](const MedVar &Param) {
        return Param.Id == P.Id && Param.Size == Bytes &&
               Param.RegOff == P.RegOff;
      });
    }
    if (!Img || Img->Arch != TargetArch || !D || D->Opcode != NdOp::SUBBYTES ||
        D->NumInputs != 2 ||
        addressProvenanceVarKey(D->Output) != addressProvenanceVarKey(P) ||
        !D->Inputs[1].isConst() || !D->Inputs[1].Size ||
        controlConstantMayRelocate(D->Inputs[1]))
      return false;
    const auto *Call = lookupDef(D->Inputs[0]);
    return Call && Call->Opcode == NdOp::CALL && Call->NumInputs &&
           Call->Inputs[0].isConst() && Call->Inputs[0].Size == Bytes &&
           !Call->DoesNotReturn &&
           addressProvenanceVarKey(Call->Output) ==
               addressProvenanceVarKey(D->Inputs[0]) &&
           goReturnsSliceStorage(*Img, Call->Inputs[0].ConstVal,
                                 Call->Output.Size, D->Inputs[1].ConstVal,
                                 Bytes);
  };

  // Follow only paired forwarding edges. A loop can carry the buffer
  // pointer and its limit unchanged. Advancing either one requires a
  // new proof. Every external frame seed must supply an exact bound.
  std::vector<std::pair<MedVar, MedVar>> Pending;
  bool SawFrame = false;
  auto guarded = [&](int Pred, int Join, MedVar P, MedVar N) {
    if (!varMayBeFrameAddress(P))
      return externalBuffer(P);
    const auto &From = *Blocks->at(Pred);
    if (!charge(From.Ops.size()))
      return false;
    const auto [Compare, Truth] = frameEdgeComparison(From, Join, *Blocks);
    if (Compare &&
        (Compare->Opcode == NdOp::INT_LESS ||
         Compare->Opcode == NdOp::INT_LESSEQUAL) &&
        Compare->Inputs[0].Size == Bytes) {
      const MedVar Length = uncopy(Compare->Inputs[Truth ? 0 : 1]);
      if (!N.isConst() && !Length.isConst() &&
          addressProvenanceVarKey(Length) == addressProvenanceVarKey(N)) {
        Pending.emplace_back(P, uncopy(Compare->Inputs[Truth ? 1 : 0]));
        return true;
      }
    }
    // A newly chosen stack buffer can have an exact first index. Limit
    // equality facts to the unique ordinary incoming edge of this arm.
    if (Pred == FrameReloadIndex.EntryBlockId || From.Preds.size() != 1 ||
        !From.ExceptionalPreds.empty() || !From.Phis.empty())
      return false;
    const auto &Facts =
        FrameReloadIndex.Blocks.at(From.Preds.front()).EqualityFacts;
    auto It = Facts.find(Pred);
    if (It == Facts.end() || It->second.empty())
      return false;
    auto Value = traceControlConst(N, &It->second);
    auto Root = canonicalFrameSlotKey(P, false, nullptr, &Work);
    if (!Value || !Root || !disjoint(*Root, *Value))
      return false;
    SawFrame = true;
    return true;
  };
  if (!paired(Base, uncopy(Index), guarded))
    return false;
  std::set<std::pair<AddressProvenanceVarKey, AddressProvenanceVarKey>> Seen;
  while (!Pending.empty()) {
    if (!charge())
      return false;
    auto [P, Limit] = Pending.back();
    Pending.pop_back();
    if (!varMayBeFrameAddress(P)) {
      if (!externalBuffer(P))
        return false;
      continue;
    }
    if (Limit.isConst()) {
      auto Root = canonicalFrameSlotKey(P, false, nullptr, &Work);
      if (!Root || controlConstantMayRelocate(Limit) ||
          !disjoint(*Root, Limit.ConstVal))
        return false;
      SawFrame = true;
      continue;
    }
    if (!Seen.emplace(addressProvenanceVarKey(P),
                      addressProvenanceVarKey(Limit))
             .second)
      continue;
    if (!paired(P, Limit, [&](int, int, MedVar Buffer, MedVar Capacity) {
          Pending.emplace_back(Buffer, Capacity);
          return true;
        }))
      return false;
  }
  return SawFrame && Work;
}

bool MedLLVMEmitter::collectFrameReloadSourcesUncached(
    const MedOp &Load, std::vector<MedVar> &Sources,
    FrameReloadSourceMode Mode) const {
  Sources.clear();
  const bool Escapes = CurMedFunc && Load.Opcode == NdOp::LOAD &&
                       Load.NumInputs >= 1 &&
                       stackSlotAddressEscapes(Load.Inputs[0]);
  if (!CurMedFunc || Load.Opcode != NdOp::LOAD || Load.NumInputs < 1 ||
      Load.Output.Size == 0 ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      (Mode == FrameReloadSourceMode::Exact && Escapes) ||
      (Mode == FrameReloadSourceMode::Runtime && !Escapes))
    return false;

  // A runtime-source audit does not project effects at an internal throw
  // point. Escaping exceptional exits cannot reach this load again, while a
  // handler that resumes in this function needs its own ordered edge proof.
  if (Mode == FrameReloadSourceMode::Runtime)
    for (const MedBlock &Block : CurMedFunc->Blocks) {
      auto Internal = [](const ExceptionalEdge &Edge) {
        return Edge.BlockId >= 0;
      };
      if (llvm::any_of(Block.ExceptionalSuccs, Internal) ||
          llvm::any_of(Block.ExceptionalPreds, Internal))
        return false;
    }

  const auto Target = canonicalFrameSlotKey(Load.Inputs[0]);
  if (!Target)
    return false;

  ensureFrameReloadAnalysis();
  if (!FrameReloadIndex.Valid)
    return false;
  auto Key = frameReloadOccurrenceKey(Load);
  if (!Key)
    return false;
  auto SiteIt = FrameReloadIndex.Loads.find(*Key);
  if (SiteIt == FrameReloadIndex.Loads.end())
    return false;
  const FrameReloadLoadSite Site = SiteIt->second;

  auto overlaps = [](int64_t A, uint16_t ASize, int64_t B, uint16_t BSize) {
    if (ASize == 0 || BSize == 0)
      return true;
    auto endsBefore = [](int64_t Start, uint16_t Size, int64_t Other) {
      return Start < Other &&
             static_cast<uint64_t>(Other) - static_cast<uint64_t>(Start) >=
                 Size;
    };
    return !endsBefore(A, ASize, B) && !endsBefore(B, BSize, A);
  };
  struct ReachingState {
    bool Reachable = false;
    bool Uninitialized = false;
    bool Invalid = false;
    std::vector<MedVar> Values;
  };
  auto addUnique = [](std::vector<MedVar> &Values, const MedVar &Value) {
    if (std::find(Values.begin(), Values.end(), Value) != Values.end())
      return false;
    Values.push_back(Value);
    return true;
  };
  auto sameState = [](const ReachingState &A, const ReachingState &B) {
    if (A.Reachable != B.Reachable || A.Uninitialized != B.Uninitialized ||
        A.Invalid != B.Invalid)
      return false;
    // These states cannot produce a reload value. Only a full-width exact
    // STORE can recover them, and that STORE replaces every reaching source.
    if (!A.Reachable || A.Uninitialized || A.Invalid)
      return true;
    if (A.Values.size() != B.Values.size())
      return false;
    if (A.Values == B.Values)
      return true;
    for (const MedVar &Value : A.Values)
      if (std::find(B.Values.begin(), B.Values.end(), Value) == B.Values.end())
        return false;
    return true;
  };
  auto mergeInto = [&](ReachingState &Dst, const ReachingState &Src) {
    if (!Src.Reachable)
      return false;
    bool Changed = !Dst.Reachable ||
                   (!Dst.Uninitialized && Src.Uninitialized) ||
                   (!Dst.Invalid && Src.Invalid);
    Dst.Reachable = true;
    Dst.Uninitialized |= Src.Uninitialized;
    Dst.Invalid |= Src.Invalid;
    if (Dst.Uninitialized || Dst.Invalid) {
      Dst.Values.clear();
      return Changed;
    }
    // The flags and union only grow. Record additions directly instead of
    // copying the old set and searching the enlarged set for every old value.
    for (const MedVar &Value : Src.Values)
      Changed |= addUnique(Dst.Values, Value);
    return Changed;
  };
  // The reload is fixed for this query. Reaching values and edge bindings
  // change during iteration, but the unbound alias proof for an exact write
  // footprint does not. Keep this cache within the enclosing immutable CFG
  // transaction; a reentrant or invalidated query cannot publish its result.
  std::map<std::pair<AddressProvenanceVarKey, uint16_t>, bool> DisjointWrites;
  std::map<const MedOp *, bool> DisjointIndexedWrites;
  size_t RuntimeWork = limits::backend::kMaxFrameRuntimeSourceWork;
  size_t BoundWork = FrameProofBudgetForTesting.value_or(
      limits::backend::kMaxFrameStoreBoundWork);
  auto originalStoreAvoidsSlot = [&](const MedOp &Op) {
    if (!aarch64AddressMemoryMedShapeIsValid(Op))
      return false;
    const auto Instruction = *aarch64AddressMemoryInstruction(
        Op.Inputs[kAddressMemoryWordOperand + 1].ConstVal);
    if (Instruction.stackBase())
      return false;
    const auto &Base = Op.Inputs[kAddressMemoryBaseOperand + 1];
    const auto &Index = Op.Inputs[kAddressMemoryIndexOperand + 1];
    // Apply the ordinary non-frame rule to both inputs before asking
    // about the address mode. A scale cannot introduce a frame root.
    if (!varMayBeFrameAddress(Base) && !varMayBeFrameAddress(Index))
      return true;
    // Keep checked AArch64 addressing intact. Only its successful
    // unscaled, full-register store can use the byte-range proof.
    return Instruction.hasRegisterIndex() && Instruction.usesFullWidthIndex() &&
           !Instruction.indexShift() &&
           indexedStoreAvoidsSlot(Base, &Index, Instruction.accessBytes(),
                                  *Target, Load.Output.Size, BoundWork);
  };
  bool Exhausted = false;
  auto consume = [&] {
    if (Mode == FrameReloadSourceMode::Exact)
      return true;
    if (!RuntimeWork) {
      Exhausted = true;
      return false;
    }
    --RuntimeWork;
    return true;
  };
  auto transfer = [&](const FrameReloadBlock &Block, std::size_t Boundary,
                      ReachingState State,
                      const ControlValueBindings *Bindings = nullptr) {
    if (!State.Reachable)
      return State;
    for (const FrameReloadWrite &Write : Block.Writes) {
      if (!consume()) {
        State.Invalid = true;
        return State;
      }
      if (Write.Index >= Boundary)
        break;
      if (Write.OriginalStore && Mode == FrameReloadSourceMode::Exact) {
        auto [It, Inserted] =
            DisjointIndexedWrites.try_emplace(Write.OriginalStore, false);
        if (Inserted)
          It->second = originalStoreAvoidsSlot(*Write.OriginalStore);
        if (It->second)
          continue;
      }
      if (!Write.HasAddress) {
        State.Invalid = true;
        State.Values.clear();
        continue;
      }
      const MedVar &WriteAddr = Write.Address;
      if (!varMayBeFrameAddress(WriteAddr)) {
        if (Mode == FrameReloadSourceMode::Exact)
          continue;
        // A known image object is disjoint from this frame. After an escape,
        // any other indirect write can overlap the reload; retain its source
        // as a possible runtime value, without treating it as initialization.
        uint64_t ImageVA = 0;
        if (resolveMaterializableDataAddress(WriteAddr, ImageVA))
          continue;
        if (Write.IsStore && Write.HasValue && Write.Size != 0 &&
            Write.Size <= Load.Output.Size) {
          addUnique(State.Values, Write.Value);
        } else {
          State.Invalid = true;
        }
        continue;
      }
      const uint16_t WriteSize = Write.Size;
      const auto WriteKey = canonicalFrameSlotKey(
          WriteAddr, /*RequireEntryStackPointer=*/false, Bindings);
      // A frame-derived write whose slot cannot be canonicalized, or whose
      // root differs from the reload's root, may still alias after an
      // unmodelled stack adjustment. Keep the state poisoned until a later
      // exact full-width STORE definitely overwrites the target slot.
      if (!WriteKey || WriteKey->first != Target->first) {
        bool ProvenDisjoint = false;
        if (!WriteKey) {
          const auto Footprint =
              std::make_pair(addressProvenanceVarKey(WriteAddr), WriteSize);
          auto [It, Inserted] = DisjointWrites.try_emplace(Footprint, false);
          if (Inserted) {
            It->second = frameAccessesProvenDisjoint(
                WriteAddr, WriteSize, Load.Inputs[0], Load.Output.Size);
            if (!It->second && Mode == FrameReloadSourceMode::Exact)
              It->second =
                  indexedStoreAvoidsSlot(WriteAddr, nullptr, WriteSize, *Target,
                                         Load.Output.Size, BoundWork);
          }
          ProvenDisjoint = It->second;
        }
        if (ProvenDisjoint)
          continue;
        State.Invalid = true;
        State.Values.clear();
        continue;
      }
      if (!overlaps(WriteKey->second, WriteSize, Target->second,
                    Load.Output.Size))
        continue;
      if (Write.IsStore && Write.HasValue && WriteSize != 0 &&
          WriteKey->second == Target->second && WriteSize == Load.Output.Size) {
        State.Uninitialized = false;
        State.Invalid = false;
        State.Values.clear();
        addUnique(State.Values, Write.Value);
        continue;
      }
      if (Mode == FrameReloadSourceMode::Runtime && Write.IsStore &&
          Write.HasValue && WriteSize != 0 && WriteSize <= Load.Output.Size) {
        // A partial write cannot initialize a whole word. Once a full store
        // has initialized it, keep both the old bytes and this new source in
        // the provenance audit instead of pretending to recover an exact word.
        addUnique(State.Values, Write.Value);
      } else {
        State.Uninitialized = false;
        State.Invalid = true;
        State.Values.clear();
      }
    }
    return State;
  };

  // A full-width local STORE replaces every possible incoming state. Reuse
  // the same transfer with an uninitialized input: success then needs no
  // predecessor values. Keep structural entry reachability, including
  // exceptional edges, rather than admitting a disconnected local store.
  // Runtime queries retain their complete bounded traversal and work charge.
  const auto &LoadBlock = FrameReloadIndex.Blocks.at(Site.BlockId);
  if (Mode == FrameReloadSourceMode::Exact && LoadBlock.EntryReachable) {
    ReachingState Unknown;
    Unknown.Reachable = true;
    Unknown.Uninitialized = true;
    const auto Local = transfer(LoadBlock, Site.Index, std::move(Unknown));
    // A local kill after the last exact STORE invalidates every incoming
    // source. Earlier blocks cannot repair a write that executes after them.
    if (Local.Invalid)
      return false;
    if (!Local.Uninitialized && !Local.Invalid && !Local.Values.empty()) {
      Sources = Local.Values;
      return true;
    }
  }

  // Forward may-reach dataflow over the exact slot. The immutable snapshot
  // keeps CFG and write construction out of this per-occurrence proof.
  std::map<int, ReachingState> InStates;
  std::map<std::pair<int, int>, ReachingState> EdgeOutStates;
  ReachingState Entry;
  Entry.Reachable = true;
  Entry.Uninitialized = true;
  if (!CurMedFunc->MutableStackParamHomes.empty() &&
      canonicalFrameSlotKey(Load.Inputs[0],
                            /*RequireEntryStackPointer=*/true) == Target) {
    const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
    const bool HaveTypes =
        CurMedFunc->hasTypeInfo() &&
        CurMedFunc->TypedParams.size() == CurMedFunc->Params.size();
    // declareFunc can override the Med parameter width with a typed or FP
    // ABI argument. Only certify integer STORE bytes represented exactly by
    // the incoming Med value; an unknown footprint may overlap any home.
    auto integerStoreWidth = [&](size_t Index) -> uint16_t {
      const MedVar &Param = CurMedFunc->Params[Index];
      if (Param.RegOff != kNoParamReg &&
          TRI.isFPArgReg(Param.RegOff, TargetFormat))
        return 0;
      if (HaveTypes) {
        const TypeRef &Type = CurMedFunc->TypedParams[Index].Type;
        if (!Type)
          return 8;
        if (Type->Kind != NdTypeKind::Int && Type->Kind != NdTypeKind::Unknown)
          return 0;
        return Type->Size > 0 ? Type->Size : 8;
      }
      return Param.Size != 0 ? Param.Size : 8;
    };
    // Match the actual prologue STORE order, including a later overlapping
    // home. Ordinary writes below still kill or replace these entry values.
    for (const auto &[Index, Offset] : CurMedFunc->MutableStackParamHomes) {
      if (Index < 0 || static_cast<size_t>(Index) >= CurMedFunc->Params.size())
        continue;
      const MedVar &Param = CurMedFunc->Params[static_cast<size_t>(Index)];
      const uint16_t Width = integerStoreWidth(static_cast<size_t>(Index));
      if (Width != 0 &&
          !overlaps(Offset, Width, Target->second, Load.Output.Size))
        continue;
      Entry.Values.clear();
      if (Offset == Target->second && Width == Load.Output.Size && Width != 0 &&
          Width <= 8 && Param.Size == Width && Param.Kind == MedVar::Param &&
          !lookupDef(Param) && !lookupPhi(Param)) {
        Entry.Uninitialized = false;
        Entry.Invalid = false;
        addUnique(Entry.Values, Param);
      } else {
        Entry.Invalid = true;
      }
    }
  }
  if (Mode == FrameReloadSourceMode::Exact) {
    // Exact transfer is identity until a full STORE or a kill replaces every
    // incoming state. Follow every structural predecessor only while that
    // suffix is transparent, keeping the same outgoing-edge equality facts.
    // Edge identities distinguish the facts of two exits from one block.
    if (!LoadBlock.EntryReachable)
      return false;
    std::vector<MedVar> Found;
    std::vector<std::pair<int, int>> PendingEdges;
    std::set<std::pair<int, int>> VisitedEdges;
    auto visit = [&](int BlockId, std::size_t Boundary,
                     const ControlValueBindings *Bindings) {
      const auto &Block = FrameReloadIndex.Blocks.at(BlockId);
      if (!Block.EntryReachable)
        return true;
      ReachingState Unknown;
      Unknown.Reachable = true;
      Unknown.Uninitialized = true;
      const auto Local =
          transfer(Block, Boundary, std::move(Unknown), Bindings);
      if (Local.Invalid)
        return false;
      if (!Local.Uninitialized && !Local.Values.empty()) {
        for (const auto &Value : Local.Values)
          addUnique(Found, Value);
        return true;
      }
      // Entry contributes the first invocation even when a loop also enters
      // that block. Backedges can contribute different initialized sources.
      if (BlockId == FrameReloadIndex.EntryBlockId) {
        if (Entry.Uninitialized || Entry.Invalid || Entry.Values.empty())
          return false;
        for (const auto &Value : Entry.Values)
          addUnique(Found, Value);
      }
      for (int Pred : Block.StructuralPreds)
        PendingEdges.emplace_back(Pred, BlockId);
      return true;
    };
    if (!visit(Site.BlockId, Site.Index, nullptr))
      return false;
    while (!PendingEdges.empty()) {
      const auto Edge = PendingEdges.back();
      PendingEdges.pop_back();
      if (!VisitedEdges.insert(Edge).second)
        continue;
      const auto &Block = FrameReloadIndex.Blocks.at(Edge.first);
      const auto Facts = Block.EqualityFacts.find(Edge.second);
      const ControlValueBindings *Bindings =
          Facts == Block.EqualityFacts.end() ? nullptr : &Facts->second;
      if (!visit(Edge.first, std::numeric_limits<std::size_t>::max(), Bindings))
        return false;
    }
    if (Found.empty())
      return false;
    Sources = std::move(Found);
    return true;
  }

  // Only predecessors of this exact LOAD can contribute a reaching source.
  // Structural predecessors include backedges and exceptional edges, so
  // later writes remain visible whenever control can return to the LOAD.
  std::set<int> Relevant{Site.BlockId};
  std::vector<int> Pending{Site.BlockId};
  while (!Pending.empty()) {
    const int Id = Pending.back();
    Pending.pop_back();
    for (int Pred : FrameReloadIndex.Blocks.at(Id).StructuralPreds)
      if (Relevant.insert(Pred).second)
        Pending.push_back(Pred);
  }
  if (!Relevant.count(FrameReloadIndex.EntryBlockId))
    return false;
  InStates[FrameReloadIndex.EntryBlockId] = Entry;
  // Process forward joins after their acyclic predecessors. A LIFO worklist
  // reaches a long chain of joins before each delayed STORE arm, repeatedly
  // propagating every partial source set through the remaining chain.
  std::vector<std::pair<int, size_t>> DFS{{FrameReloadIndex.EntryBlockId, 0}};
  std::set<int> Visited{FrameReloadIndex.EntryBlockId};
  std::vector<int> PostOrder;
  while (!DFS.empty()) {
    auto &[Id, Next] = DFS.back();
    const auto &Successors = FrameReloadIndex.Blocks.at(Id).Successors;
    if (Next == Successors.size()) {
      PostOrder.push_back(Id);
      DFS.pop_back();
      continue;
    }
    const int Successor = Successors[Next++];
    if (Relevant.count(Successor) && Visited.insert(Successor).second)
      DFS.emplace_back(Successor, 0);
  }
  std::map<int, size_t> Order;
  for (auto It = PostOrder.rbegin(); It != PostOrder.rend(); ++It)
    Order.emplace(*It, Order.size());
  // A pending block reads its latest merged state. Multiple predecessors can
  // update it before that visit without adding duplicate worklist entries.
  std::set<std::pair<size_t, int>> Work{{0, FrameReloadIndex.EntryBlockId}};
  while (!Work.empty()) {
    const int BlockId = Work.begin()->second;
    Work.erase(Work.begin());
    auto BlockIt = FrameReloadIndex.Blocks.find(BlockId);
    if (BlockIt == FrameReloadIndex.Blocks.end())
      return false;
    const FrameReloadBlock &Block = BlockIt->second;
    for (int SuccId : Block.Successors) {
      if (!Relevant.count(SuccId))
        continue;
      if (!consume())
        return false;
      if (FrameReloadIndex.Blocks.find(SuccId) == FrameReloadIndex.Blocks.end())
        return false;
      const auto Facts = Block.EqualityFacts.find(SuccId);
      const ControlValueBindings *Bindings =
          Facts == Block.EqualityFacts.end() ? nullptr : &Facts->second;
      ReachingState Next =
          transfer(Block, std::numeric_limits<std::size_t>::max(),
                   InStates[BlockId], Bindings);
      ReachingState &Previous = EdgeOutStates[{BlockId, SuccId}];
      if (sameState(Previous, Next))
        continue;
      Previous = Next;
      if (mergeInto(InStates[SuccId], Next))
        Work.emplace(Order.at(SuccId), SuccId);
    }
  }

  auto LoadBlockIt = FrameReloadIndex.Blocks.find(Site.BlockId);
  if (LoadBlockIt == FrameReloadIndex.Blocks.end())
    return false;
  ReachingState AtLoad =
      transfer(LoadBlockIt->second, Site.Index, InStates[Site.BlockId]);
  if (Exhausted || !AtLoad.Reachable || AtLoad.Uninitialized ||
      AtLoad.Invalid || AtLoad.Values.empty())
    return false;
  Sources = std::move(AtLoad.Values);
  return true;
}

std::optional<uint64_t> MedLLVMEmitter::traceValueVA(const MedVar &V,
                                                     int Depth) const {
  if (!CurMedFunc && !V.isConst())
    return std::nullopt;
  (void)Depth;
  auto mask = [](uint64_t X, uint16_t Size) -> uint64_t {
    if (Size == 0 || Size >= 8)
      return X;
    return X & ((1ULL << (Size * 8)) - 1);
  };
  using Key = std::tuple<int, int, int, uint16_t>;
  std::set<Key> Active;
  std::map<Key, std::optional<uint64_t>> Memo;
  std::function<std::optional<uint64_t>(const MedVar &)> Eval =
      [&](const MedVar &Cur) -> std::optional<uint64_t> {
    if (Cur.isConst())
      return Cur.ConstVal;
    // Match emission and table-base tracing for this exact certified SSA
    // occurrence; its original call/pop expression need not be foldable.
    if (valueIsAuthenticatedModelZero(Cur))
      return uint64_t{0};
    Key K = std::make_tuple(static_cast<int>(Cur.Kind), Cur.Id, Cur.SSAVer,
                            Cur.Size);
    if (auto It = Memo.find(K); It != Memo.end())
      return It->second;
    if (!Active.insert(K).second)
      return std::nullopt;

    std::optional<uint64_t> Result;
    const MedOp *Def = lookupDef(Cur);
    if (Def) {
      switch (Def->Opcode) {
      case NdOp::INTRINSIC:
        Result = x86RepConstantAddressOutput(*Def, Cur, TargetArch);
        break;
      case NdOp::COPY:
      case NdOp::INT_ZEXT:
        if (Def->NumInputs >= 1)
          if (auto B = Eval(Def->Inputs[0]))
            Result = mask(mask(*B, Def->Inputs[0].Size), Def->Output.Size);
        break;
      case NdOp::INT_SEXT:
        if (Def->NumInputs >= 1)
          if (auto B = Eval(Def->Inputs[0])) {
            unsigned InBits = Def->Inputs[0].Size * 8;
            uint64_t Value = mask(*B, Def->Inputs[0].Size);
            if (InBits != 0 && InBits < 64 &&
                (Value & (uint64_t(1) << (InBits - 1))))
              Value |= ~((uint64_t(1) << InBits) - 1);
            Result = mask(Value, Def->Output.Size);
          }
        break;
      case NdOp::SUBBYTES:
        if (Def->NumInputs >= 2 && Def->Inputs[1].isConst() &&
            Def->Inputs[1].ConstVal == 0)
          if (auto B = Eval(Def->Inputs[0]))
            Result = mask(*B, Def->Output.Size);
        break;
      case NdOp::INT_ADD:
        if (Def->NumInputs >= 2)
          if (auto A = Eval(Def->Inputs[0]))
            if (auto B = Eval(Def->Inputs[1]))
              Result = mask(*A + *B, Def->Output.Size);
        break;
      case NdOp::INT_SUB:
        if (Def->NumInputs >= 2)
          if (auto A = Eval(Def->Inputs[0]))
            if (auto B = Eval(Def->Inputs[1]))
              Result = mask(*A - *B, Def->Output.Size);
        break;
      default:
        break;
      }
    }
    Active.erase(K);
    Memo.emplace(K, Result);
    return Result;
  };
  return Eval(V);
}

bool MedLLVMEmitter::frameSlotReloadUsedLocally(const MedVar &StoreAddr) const {
  if (!CurMedFunc)
    return false;
  auto keyOf = [&](const MedVar &V) {
    if (auto Canonical = canonicalFrameSlotKey(V))
      return Canonical;
    return addrSlotKey(V);
  };
  auto SK = keyOf(StoreAddr);
  if (!SK)
    return false;
  ensureAddrPredCache();
  if (auto It = SlotReloadUsedLocallyCache.find(*SK);
      It != SlotReloadUsedLocallyCache.end())
    return It->second;

  if (!frameSlotHasMatchingKeyLoad(StoreAddr)) {
    SlotReloadUsedLocallyCache.emplace(*SK, false);
    return false;
  }

  auto isFwd = [](NdOp Op) {
    return Op == NdOp::COPY || Op == NdOp::INT_ZEXT || Op == NdOp::INT_SEXT ||
           Op == NdOp::SUBBYTES;
  };
  // Preserve the predicate's value identity: width changes still carry the
  // same reloaded value, while a different kind or SSA version does not.
  using UseKey = std::tuple<int, int, int>;
  auto useKey = [](const MedVar &V) {
    return UseKey{static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  std::map<UseKey, std::vector<UseKey>> ForwardedFrom;
  std::set<UseKey> UsedLocally;
  std::vector<UseKey> Work;
  auto markLocal = [&](const UseKey &Key) {
    if (UsedLocally.insert(Key).second)
      Work.push_back(Key);
  };
  // A reload is local exactly when a forwarding path reaches a non-forwarding
  // consumer other than RETURN. Solve that reachability once backwards from
  // all local consumers, instead of scanning every operation for each slot.
  for (const auto &Block : CurMedFunc->Blocks)
    for (const auto &Op : Block.Ops) {
      if (isFwd(Op.Opcode)) {
        if (Op.NumInputs < 1 || Op.Inputs[0].isConst() || Op.Output.isConst())
          continue;
        if (Op.Opcode == NdOp::SUBBYTES &&
            !(Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
              Op.Inputs[1].ConstVal == 0))
          continue;
        ForwardedFrom[useKey(Op.Output)].push_back(useKey(Op.Inputs[0]));
        continue;
      }
      if (Op.Opcode == NdOp::RETURN)
        continue;
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (!Op.Inputs[I].isConst())
          markLocal(useKey(Op.Inputs[I]));
    }
  while (!Work.empty()) {
    const UseKey Key = Work.back();
    Work.pop_back();
    if (auto It = ForwardedFrom.find(Key); It != ForwardedFrom.end())
      for (const UseKey &Input : It->second)
        markLocal(Input);
  }
  for (const auto &[Slot, Values] : *LoadedSlotValues) {
    const bool Local = llvm::any_of(Values, [&](const MedVar &Value) {
      return !Value.isConst() && UsedLocally.count(useKey(Value)) != 0;
    });
    SlotReloadUsedLocallyCache.emplace(Slot, Local);
  }
  return SlotReloadUsedLocallyCache.at(*SK);
}

} // namespace neverd
