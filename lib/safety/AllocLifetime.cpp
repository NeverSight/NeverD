//===- AllocLifetime.cpp - Heap allocation lifetime audit ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/safety/AllocLifetime.h"

#include "CallEffects.h"
#include "CopySemantics.h"
#include "IndexedCallCopy.h"
#include "IndexedReadOutput.h"
#include "SourceSemantics.h"
#include "StackSlotFlow.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/loader/BinaryImageModel.h"
#include "neverd/safety/Limits.h"
#include "neverd/safety/SinkScanner.h"
#include "neverd/solver/BitVectorSolver.h"
#include "neverd/symbolic/SymExplore.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSwitch.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <tuple>

using namespace neverd;
using namespace neverd::safety;

namespace {

using detail::IndexedEffects;
using detail::IndexedReadBlock;
using detail::keyOf;
using detail::nativeIndexedLoad;
using detail::preservesIndexedWrite;
using detail::unsignedConstant;
using detail::ValueKey;

enum class StringDuplicationKind : uint8_t {
  None,
  NullTerminated,
  WideNullTerminated,
  Counted
};

StringDuplicationKind stringDuplicationKind(llvm::StringRef Name) {
  return llvm::StringSwitch<StringDuplicationKind>(SinkCatalog::normalize(Name))
      .Case("strdup", StringDuplicationKind::NullTerminated)
      .Case("wcsdup", StringDuplicationKind::WideNullTerminated)
      .Case("strndup", StringDuplicationKind::Counted)
      .Default(StringDuplicationKind::None);
}

std::optional<uint64_t>
minimumStringDuplicationReadBytes(StringDuplicationKind Kind,
                                  BinaryFormat Format) {
  if (Kind != StringDuplicationKind::WideNullTerminated)
    return 1;
  switch (Format) {
  case BinaryFormat::COFF:
    return 2;
  case BinaryFormat::ELF:
  case BinaryFormat::MachO:
    return 4;
  default:
    return std::nullopt;
  }
}

bool mayForwardPointerInput(NdOp Op, unsigned Input) {
  switch (Op) {
  case NdOp::COPY:
  case NdOp::CAST:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::SUBBYTES:
  case NdOp::INT_SUB:
    return Input == 0;
  case NdOp::INT_ADD:
    return Input < 2;
  case NdOp::SELECT:
    return Input == 1 || Input == 2;
  default:
    return false;
  }
}

bool forwardsWholePointer(const MedOp &Op) {
  auto variable = [&](unsigned I) { return !Op.Inputs[I].isConst(); };
  auto sameSize = [&](unsigned Input) {
    return Input < Op.NumInputs && Op.Output.Size == Op.Inputs[Input].Size;
  };
  auto isZero = [&](unsigned Input) {
    return Input < Op.NumInputs && Op.Inputs[Input].isConst() &&
           Op.Inputs[Input].ConstVal == 0 &&
           !isAddressProvenance(Op.Inputs[Input].Provenance);
  };

  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::CAST:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    return Op.NumInputs == 1 && variable(0) && sameSize(0);
  case NdOp::SUBBYTES:
    return (Op.NumInputs == 1 || (Op.NumInputs == 2 && isZero(1))) &&
           variable(0) && sameSize(0);
  case NdOp::INT_ADD:
    return Op.NumInputs == 2 && ((variable(0) && sameSize(0) && isZero(1)) ||
                                 (isZero(0) && variable(1) && sameSize(1)));
  case NdOp::INT_SUB:
    return Op.NumInputs == 2 && variable(0) && sameSize(0) && isZero(1);
  case NdOp::SELECT:
    return Op.NumInputs == 3 && variable(1) && sameSize(1) && variable(2) &&
           sameSize(2);
  default:
    return false;
  }
}

// These rules describe SSA forwarding and the actual values reaching stack
// reloads. A possible alias needs any input. A whole-pointer alias needs
// every input of an exact rule, including every PHI or reload alternative.
class PointerAliasFlow {
  struct Rule {
    ValueKey Output;
    size_t Inputs;
    bool Exact;
  };
  std::vector<Rule> Rules;
  llvm::DenseMap<ValueKey, llvm::SmallVector<size_t, 2>> Uses;

public:
  void add(const ValueKey &Output, llvm::ArrayRef<ValueKey> Inputs,
           bool Exact) {
    if (Inputs.empty())
      return;
    const size_t Index = Rules.size();
    Rules.push_back({Output, Inputs.size(), Exact});
    for (const ValueKey &Input : Inputs)
      Uses[Input].push_back(Index);
  }

  llvm::DenseSet<ValueKey> closure(const ValueKey &Seed, bool Exact) const {
    llvm::DenseSet<ValueKey> Aliases;
    Aliases.insert(Seed);
    llvm::SmallVector<ValueKey, 16> Work{Seed};
    llvm::SmallVector<size_t, 16> Seen;
    if (Exact)
      Seen.resize(Rules.size());
    while (!Work.empty()) {
      const auto It = Uses.find(Work.pop_back_val());
      if (It == Uses.end())
        continue;
      for (size_t I : It->second) {
        const Rule &R = Rules[I];
        if (Exact && (!R.Exact || ++Seen[I] != R.Inputs))
          continue;
        if (Aliases.insert(R.Output).second)
          Work.push_back(R.Output);
      }
    }
    return Aliases;
  }
};

// A per-function memory model that resolves stack-slot addresses and records
// the spill/reload traffic, so a handle kept in a local slot is still tracked
// across an unoptimised binary's stores and loads.
struct MemModel {
  const MedFunc &F;
  uint64_t SP = 0, FP = 0;
  bool Have = false;
  mutable std::optional<EntryStackOffsetProof> MixedWidthStack;
  llvm::DenseMap<ValueKey, std::pair<int, int>> OpDef;
  llvm::DenseMap<ValueKey, std::pair<int, int>> PhiDef;
  llvm::DenseSet<ValueKey> AmbiguousDefs;
  llvm::DenseMap<int, unsigned> BlockIdCounts;
  llvm::DenseMap<int, llvm::DenseSet<int>> NormalPredecessors;
  llvm::DenseSet<int> BlocksWithDuplicateIncomingEdges;
  std::optional<PointerAliasFlow> AliasFlow;
  // The reaching-read transfer visits operands in F's immutable ops and call
  // arguments. Repeated visits can reuse a whole address query at that exact
  // occurrence. The reaching writes still depend on the slot and read site.
  mutable llvm::DenseMap<const MedVar *, std::optional<int64_t>> ReadOffsets;
  mutable llvm::DenseMap<const MedVar *, bool> ReadFrameAliases;
  static constexpr unsigned MaxProofSteps =
      ::neverd::limits::safety::kAllocLifetimeMaxProofSteps;

  MemModel(const MedFunc &Fn, const AnalysisInput &In) : F(Fn) {
    SP = In.StackPointerReg;
    FP = In.FramePointerReg;
    Have = In.StackRegsKnown;
    if (Have && In.Img && hasMIPS32BitAddressIn64BitGPR(In.Img->Arch))
      MixedWidthStack.emplace(F, In.Img->Arch, In.Img->abiFormat(),
                              F.EntryKind);
    const auto RecordDefinition = [&](auto &Definitions, const ValueKey &Key,
                                      std::pair<int, int> Location) {
      if (AmbiguousDefs.count(Key))
        return;
      if (OpDef.count(Key) || PhiDef.count(Key)) {
        AmbiguousDefs.insert(Key);
        OpDef.erase(Key);
        PhiDef.erase(Key);
        return;
      }
      Definitions[Key] = Location;
    };
    for (int Bi = 0; Bi < static_cast<int>(F.Blocks.size()); ++Bi) {
      ++BlockIdCounts[F.Blocks[Bi].Id];
      for (int Pi = 0; Pi < static_cast<int>(F.Blocks[Bi].Phis.size()); ++Pi) {
        const PhiNode &Phi = F.Blocks[Bi].Phis[Pi];
        if (!Phi.Output.isConst())
          RecordDefinition(PhiDef, keyOf(Phi.Output), {Bi, Pi});
      }
      for (int Oi = 0; Oi < static_cast<int>(F.Blocks[Bi].Ops.size()); ++Oi) {
        const MedOp &O = F.Blocks[Bi].Ops[Oi];
        if (!O.Output.isConst() &&
            (O.Output.Size > 0 || O.Output.Kind == MedVar::Reg))
          RecordDefinition(OpDef, keyOf(O.Output), {Bi, Oi});
      }
    }
    for (const MedBlock &Block : F.Blocks) {
      llvm::DenseSet<int> SeenSuccessors;
      for (int SuccId : Block.Succs) {
        if (!SeenSuccessors.insert(SuccId).second)
          BlocksWithDuplicateIncomingEdges.insert(SuccId);
        NormalPredecessors[SuccId].insert(Block.Id);
      }
    }
  }

  const MedOp *def(const MedVar &V) const {
    if (AmbiguousDefs.count(keyOf(V)))
      return nullptr;
    auto It = OpDef.find(keyOf(V));
    return It == OpDef.end()
               ? nullptr
               : &F.Blocks[It->second.first].Ops[It->second.second];
  }

  bool hasCompleteNormalPredecessors(const MedBlock &Block) const {
    auto BlockCount = BlockIdCounts.find(Block.Id);
    if (BlockCount == BlockIdCounts.end() || BlockCount->second != 1 ||
        BlocksWithDuplicateIncomingEdges.count(Block.Id))
      return false;
    const auto IsUniqueBlockId = [&](int Id) {
      auto It = BlockIdCounts.find(Id);
      return It != BlockIdCounts.end() && It->second == 1;
    };

    llvm::DenseSet<int> Expected;
    for (int PredId : Block.Preds)
      if (!IsUniqueBlockId(PredId) || !Expected.insert(PredId).second)
        return false;
    auto ActualIt = NormalPredecessors.find(Block.Id);
    if (ActualIt == NormalPredecessors.end())
      return Expected.empty();
    if (ActualIt->second.size() != Expected.size())
      return false;
    return std::all_of(Expected.begin(), Expected.end(), [&](int PredId) {
      return ActualIt->second.count(PredId) != 0;
    });
  }

  bool hasCompletePhiIncoming(int BlockIndex, const PhiNode &Phi) const {
    if (BlockIndex < 0 || BlockIndex >= static_cast<int>(F.Blocks.size()) ||
        Phi.Args.empty() ||
        (!Phi.Output.isConst() && AmbiguousDefs.count(keyOf(Phi.Output))))
      return false;
    const MedBlock &Block = F.Blocks[BlockIndex];
    if (!hasCompleteNormalPredecessors(Block) || Block.Preds.empty() ||
        Phi.Args.size() != Block.Preds.size())
      return false;

    llvm::DenseSet<int> Expected;
    for (int PredId : Block.Preds)
      Expected.insert(PredId);

    llvm::DenseSet<int> Actual;
    for (const auto &[PredId, Arg] : Phi.Args) {
      if (!Expected.count(PredId) || !Actual.insert(PredId).second ||
          Arg.Size != Phi.Output.Size)
        return false;
    }
    return Actual.size() == Expected.size();
  }

  bool isProvenZero(const MedVar &V) const {
    llvm::DenseSet<ValueKey> Active;
    unsigned Remaining = MaxProofSteps;
    std::function<bool(const MedVar &)> Resolve = [&](const MedVar &Current) {
      if (Current.isConst())
        return Current.ConstVal == 0 &&
               !isAddressProvenance(Current.Provenance);
      if (Remaining == 0)
        return false;
      const ValueKey Key = keyOf(Current);
      if (AmbiguousDefs.count(Key))
        return false;
      if (!Active.insert(Key).second)
        return false;
      struct PopActive {
        llvm::DenseSet<ValueKey> &Set;
        ValueKey Key;
        ~PopActive() { Set.erase(Key); }
      } Guard{Active, Key};
      --Remaining;

      if (auto It = PhiDef.find(Key); It != PhiDef.end()) {
        const PhiNode &Phi = F.Blocks[It->second.first].Phis[It->second.second];
        if (!hasCompletePhiIncoming(It->second.first, Phi))
          return false;
        return std::all_of(
            Phi.Args.begin(), Phi.Args.end(),
            [&](const auto &Arg) { return Resolve(Arg.second); });
      }

      const MedOp *Def = def(Current);
      if (!Def)
        return false;
      switch (Def->Opcode) {
      case NdOp::COPY:
      case NdOp::CAST:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::SUBBYTES:
        return Def->NumInputs >= 1 && Resolve(Def->Inputs[0]);
      case NdOp::SELECT:
        return Def->NumInputs == 3 && Resolve(Def->Inputs[1]) &&
               Resolve(Def->Inputs[2]);
      default:
        return false;
      }
    };
    return Resolve(V);
  }

  std::optional<int64_t> stackOffset(const MedVar &V) const {
    // The target's stack proof recognizes a signed word adjustment to a
    // full-width address register on n32 and MIPS III o32.
    if (MixedWidthStack)
      if (auto Offset = MixedWidthStack->offset(V))
        return Offset;
    llvm::DenseSet<ValueKey> Seen;
    return stackOffsetRec(V, 0, Seen);
  }

  std::optional<int64_t> stackOffsetThroughReloads(const MedVar &V) const {
    llvm::DenseSet<ValueKey> Active;
    std::map<ValueKey, std::optional<int64_t>> Cache;
    unsigned Remaining = MaxProofSteps;
    bool Incomplete = false;
    std::function<std::optional<int64_t>(const MedVar &)> Resolve =
        [&](const MedVar &Current) -> std::optional<int64_t> {
      if (Current.isConst())
        return std::nullopt;
      const ValueKey Key = keyOf(Current);
      if (auto It = Cache.find(Key); It != Cache.end())
        return It->second;
      if (std::optional<int64_t> Direct = stackOffset(Current)) {
        Cache[Key] = Direct;
        return Direct;
      }
      if (Remaining == 0 || !Active.insert(Key).second) {
        Incomplete = true;
        return std::nullopt;
      }
      struct PopActive {
        llvm::DenseSet<ValueKey> &Set;
        ValueKey Key;
        ~PopActive() { Set.erase(Key); }
      } Guard{Active, Key};
      --Remaining;

      auto finish = [&](std::optional<int64_t> Result) {
        if (!Incomplete)
          Cache[Key] = Result;
        return Result;
      };

      auto merge = [&](std::optional<int64_t> &Result,
                       const MedVar &Candidate) {
        std::optional<int64_t> Offset = Resolve(Candidate);
        if (!Offset || (Result && *Result != *Offset))
          return false;
        Result = Offset;
        return true;
      };

      std::optional<int64_t> Result;
      if (auto It = PhiDef.find(Key); It != PhiDef.end()) {
        const PhiNode &Phi = F.Blocks[It->second.first].Phis[It->second.second];
        if (!hasCompletePhiIncoming(It->second.first, Phi))
          return finish(std::nullopt);
        for (const auto &[Pred, Arg] : Phi.Args) {
          (void)Pred;
          if (!merge(Result, Arg))
            return finish(std::nullopt);
        }
        return finish(Result);
      }

      auto It = OpDef.find(Key);
      if (It == OpDef.end())
        return finish(std::nullopt);
      const MedBlock &Block = F.Blocks[It->second.first];
      const int OpIdx = It->second.second;
      const MedOp &Op = Block.Ops[OpIdx];
      auto sameSize = [&](unsigned Input) {
        return Input < Op.NumInputs && Op.Output.Size == Op.Inputs[Input].Size;
      };
      auto isZero = [&](unsigned Input) {
        return Input < Op.NumInputs && Op.Inputs[Input].isConst() &&
               Op.Inputs[Input].ConstVal == 0 &&
               !isAddressProvenance(Op.Inputs[Input].Provenance);
      };
      switch (Op.Opcode) {
      case NdOp::COPY:
      case NdOp::CAST:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
        if (Op.NumInputs == 1 && sameSize(0))
          Result = Resolve(Op.Inputs[0]);
        break;
      case NdOp::SUBBYTES:
        if ((Op.NumInputs == 1 || (Op.NumInputs == 2 && isZero(1))) &&
            sameSize(0))
          Result = Resolve(Op.Inputs[0]);
        break;
      case NdOp::INT_ADD:
        if (Op.NumInputs == 2 && sameSize(0) && isZero(1))
          Result = Resolve(Op.Inputs[0]);
        else if (Op.NumInputs == 2 && isZero(0) && sameSize(1))
          Result = Resolve(Op.Inputs[1]);
        break;
      case NdOp::INT_SUB:
        if (Op.NumInputs == 2 && sameSize(0) && isZero(1))
          Result = Resolve(Op.Inputs[0]);
        break;
      case NdOp::SELECT:
        if (Op.NumInputs >= 3 && sameSize(1) && sameSize(2) &&
            merge(Result, Op.Inputs[1]) && merge(Result, Op.Inputs[2]))
          break;
        Result.reset();
        break;
      case NdOp::LOAD: {
        detail::ReachingStackValues Reaching = reachingLoad(Block, OpIdx, Op);
        if (!Reaching.Complete || Reaching.Values.empty())
          break;
        for (const MedVar &Stored : Reaching.Values)
          if (!merge(Result, Stored)) {
            Result.reset();
            break;
          }
        break;
      }
      default:
        break;
      }
      return finish(Result);
    };
    return Resolve(V);
  }

  bool mayBeStackAddressThroughReloads(const MedVar &V) const {
    llvm::DenseMap<ValueKey, bool> Cache;
    llvm::DenseSet<ValueKey> Active;
    unsigned Remaining = MaxProofSteps;
    bool Incomplete = false;

    std::function<bool(const MedVar &, int)> MayBe = [&](const MedVar &Current,
                                                         int Depth) {
      if (!Have || Current.isConst())
        return false;
      const ValueKey Key = keyOf(Current);
      if (auto It = Cache.find(Key); It != Cache.end())
        return It->second;
      if (AmbiguousDefs.count(Key)) {
        Incomplete = true;
        return true;
      }
      if (stackOffset(Current)) {
        Cache[Key] = true;
        return true;
      }
      if (Depth >
              ::neverd::limits::safety::
                  kAllocLifetimeMayBeStackAddressThroughReloadsMayBeDepthLimit ||
          Remaining == 0) {
        Incomplete = true;
        return true;
      }
      if (!Active.insert(Key).second) {
        Incomplete = true;
        return true;
      }
      struct PopActive {
        llvm::DenseSet<ValueKey> &Set;
        ValueKey Key;
        ~PopActive() { Set.erase(Key); }
      } Guard{Active, Key};
      --Remaining;

      bool Result = false;
      if (detail::isAuthenticatedNonFrameEntryRegister(F, Current, SP, FP)) {
        Result = false;
      } else if (auto It = PhiDef.find(Key); It != PhiDef.end()) {
        const PhiNode &Phi = F.Blocks[It->second.first].Phis[It->second.second];
        if (!hasCompletePhiIncoming(It->second.first, Phi)) {
          Incomplete = true;
          Result = true;
        } else {
          for (const auto &[Pred, Arg] : Phi.Args) {
            (void)Pred;
            if (MayBe(Arg, Depth + 1)) {
              Result = true;
              break;
            }
          }
        }
      } else if (auto It = OpDef.find(Key); It != OpDef.end()) {
        const MedBlock &Block = F.Blocks[It->second.first];
        const int OpIdx = It->second.second;
        const MedOp &Op = Block.Ops[OpIdx];
        if (Op.Opcode == NdOp::LOAD) {
          detail::ReachingStackValues Reaching = reachingLoad(Block, OpIdx, Op);
          if (!Reaching.Complete) {
            Incomplete = true;
            Result = true;
          } else {
            for (const MedVar &Stored : Reaching.Values)
              if (MayBe(Stored, Depth + 1)) {
                Result = true;
                break;
              }
          }
        } else {
          unsigned Begin = 0;
          unsigned End = Op.NumInputs;
          switch (Op.Opcode) {
          case NdOp::COPY:
          case NdOp::CAST:
          case NdOp::INT_ZEXT:
          case NdOp::INT_SEXT:
          case NdOp::SUBBYTES:
            End = std::min<unsigned>(End, 1);
            break;
          case NdOp::SELECT:
            Begin = std::min<unsigned>(1, End);
            break;
          case NdOp::INT_ADD:
          case NdOp::INT_SUB:
            break;
          default:
            End = 0;
            break;
          }
          for (unsigned I = Begin; I < End; ++I)
            if (MayBe(Op.Inputs[I], Depth + 1)) {
              Result = true;
              break;
            }
        }
      }
      if (!Incomplete)
        Cache[Key] = Result;
      return Result;
    };
    return MayBe(V, 0);
  }

  std::optional<int64_t> stackOffsetRec(const MedVar &V, int Depth,
                                        llvm::DenseSet<ValueKey> &Seen) const {
    if (!Have || V.isConst() ||
        Depth >
            ::neverd::limits::safety::kAllocLifetimeStackOffsetRecDepthLimit)
      return std::nullopt;
    const ValueKey Key = keyOf(V);
    if (AmbiguousDefs.count(Key) || !Seen.insert(Key).second)
      return std::nullopt;
    struct PopSeen {
      llvm::DenseSet<ValueKey> &Set;
      ValueKey Key;
      ~PopSeen() { Set.erase(Key); }
    } Guard{Seen, Key};

    if (auto It = PhiDef.find(Key); It != PhiDef.end()) {
      const PhiNode &Phi = F.Blocks[It->second.first].Phis[It->second.second];
      if (V.Size == 0 || Phi.Output.Size != V.Size ||
          !hasCompletePhiIncoming(It->second.first, Phi))
        return std::nullopt;
      std::optional<int64_t> Result;
      for (const auto &[PredId, Arg] : Phi.Args) {
        (void)PredId;
        std::optional<int64_t> Offset = stackOffsetRec(Arg, Depth + 1, Seen);
        if (!Offset || (Result && *Result != *Offset))
          return std::nullopt;
        Result = Offset;
      }
      return Result;
    }

    const MedOp *Op = def(V);
    if (V.Kind == MedVar::Reg && (V.RegOff == SP || V.RegOff == FP)) {
      if (V.RegOff == SP && detail::isAuthenticatedEntryRegisterLiveIn(F, V))
        return 0;
      if (Op) {
        if (Op->Output.Size == 0 || Op->Output.Size != V.Size ||
            (Op->Opcode != NdOp::INT_ADD && Op->Opcode != NdOp::INT_SUB))
          return std::nullopt;
        return affine(*Op, Depth, Seen);
      }
      return V.RegOff == SP && V.SSAVer == 0 ? std::optional<int64_t>(0)
                                             : std::nullopt;
    }
    if (!Op)
      return std::nullopt;
    switch (Op->Opcode) {
    case NdOp::COPY:
    case NdOp::CAST:
      return Op->NumInputs == 1 && Op->Output.Size > 0 &&
                     Op->Output.Size == Op->Inputs[0].Size
                 ? stackOffsetRec(Op->Inputs[0], Depth + 1, Seen)
                 : std::nullopt;
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      return affine(*Op, Depth, Seen);
    default:
      return std::nullopt;
    }
  }

  std::optional<int64_t> affine(const MedOp &Op, int Depth,
                                llvm::DenseSet<ValueKey> &Seen) const {
    if (Op.NumInputs != 2 || Op.Output.Size == 0)
      return std::nullopt;
    const bool Sub = Op.Opcode == NdOp::INT_SUB;
    if (Op.Inputs[1].isConst()) {
      if (Op.Inputs[0].Size != Op.Output.Size ||
          Op.Inputs[1].Size > Op.Output.Size)
        return std::nullopt;
      auto Delta = detail::signedStackConstant(Op.Inputs[1]);
      if (auto B = stackOffsetRec(Op.Inputs[0], Depth + 1, Seen); B && Delta)
        return detail::checkedStackOffset(*B, *Delta, Sub);
    } else if (Op.Inputs[0].isConst() && !Sub) {
      if (Op.Inputs[1].Size != Op.Output.Size ||
          Op.Inputs[0].Size > Op.Output.Size)
        return std::nullopt;
      auto Delta = detail::signedStackConstant(Op.Inputs[0]);
      if (auto B = stackOffsetRec(Op.Inputs[1], Depth + 1, Seen); B && Delta)
        return detail::checkedStackOffset(*B, *Delta, false);
    }
    return std::nullopt;
  }

  bool mayBeStackAddress(const MedVar &Root) const {
    llvm::DenseMap<ValueKey, bool> Cache;
    llvm::DenseSet<ValueKey> Active;
    unsigned Remaining = MaxProofSteps;
    bool Incomplete = false;

    std::function<bool(const MedVar &, int)> Prove = [&](const MedVar &V,
                                                         int Depth) {
      if (!Have || V.isConst())
        return false;
      const ValueKey Key = keyOf(V);
      if (auto It = Cache.find(Key); It != Cache.end())
        return It->second;
      if (AmbiguousDefs.count(Key)) {
        Incomplete = true;
        return true;
      }
      if (Depth > ::neverd::limits::safety::
                      kAllocLifetimeMayBeStackAddressProveDepthLimit ||
          Remaining == 0) {
        Incomplete = true;
        return true;
      }
      if (!Active.insert(Key).second) {
        Incomplete = true;
        return true;
      }
      struct PopActive {
        llvm::DenseSet<ValueKey> &Set;
        ValueKey Key;
        ~PopActive() { Set.erase(Key); }
      } Guard{Active, Key};
      --Remaining;

      bool Result = false;
      if (detail::isAuthenticatedNonFrameEntryRegister(F, V, SP, FP)) {
        Result = false;
      } else if (V.Kind == MedVar::Reg && (V.RegOff == SP || V.RegOff == FP)) {
        Result = true;
      } else if (auto It = PhiDef.find(Key); It != PhiDef.end()) {
        const PhiNode &Phi = F.Blocks[It->second.first].Phis[It->second.second];
        if (!hasCompletePhiIncoming(It->second.first, Phi)) {
          Incomplete = true;
          Result = true;
        } else {
          for (const auto &[Pred, Arg] : Phi.Args) {
            (void)Pred;
            if (Prove(Arg, Depth + 1)) {
              Result = true;
              break;
            }
          }
        }
      } else if (const MedOp *Op = def(V)) {
        unsigned Begin = 0;
        unsigned End = Op->NumInputs;
        switch (Op->Opcode) {
        case NdOp::COPY:
        case NdOp::CAST:
        case NdOp::INT_ZEXT:
        case NdOp::INT_SEXT:
        case NdOp::SUBBYTES:
          End = std::min<unsigned>(End, 1);
          break;
        case NdOp::SELECT:
          Begin = std::min<unsigned>(1, End);
          break;
        case NdOp::INT_ADD:
        case NdOp::INT_SUB:
          break;
        default:
          End = 0;
          break;
        }
        for (unsigned I = Begin; I < End; ++I)
          if (Prove(Op->Inputs[I], Depth + 1)) {
            Result = true;
            break;
          }
      }
      if (!Incomplete)
        Cache[Key] = Result;
      return Result;
    };
    return Prove(Root, 0);
  }

  detail::ReachingStackValues reachingLoad(const MedBlock &B, int OpIdx,
                                           const MedOp &Op) const {
    if (!detail::isStackMemoryRead(Op.Opcode) || Op.NumInputs == 0 ||
        Op.Output.Size == 0 ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return {};
    const MedVar *Addr = detail::memoryAddress(Op);
    if (!Addr)
      return {};
    std::optional<int64_t> Off = stackOffset(*Addr);
    if (!Off)
      return {};
    auto Resolve = [&](const MedVar &V) { return stackOffset(V); };
    auto MayBeFrame = [&](const MedVar &V) { return mayBeStackAddress(V); };
    auto AliasesWholeFrame = [&](const MedVar &V) {
      if (!Have)
        return false;
      auto FindOp = [&](const MedVar &Current) { return def(Current); };
      auto FindPhi = [&](const MedVar &Current) -> const PhiNode * {
        auto It = PhiDef.find(keyOf(Current));
        if (It == PhiDef.end())
          return nullptr;
        const PhiNode &Phi = F.Blocks[It->second.first].Phis[It->second.second];
        if (hasCompletePhiIncoming(It->second.first, Phi))
          return &Phi;
        static const PhiNode IncompletePhi{};
        return &IncompletePhi;
      };
      return detail::aliasesWholeFrame(V, SP, FP, FindOp, FindPhi);
    };
    return detail::reachingStackValues(F, B.Id, OpIdx, *Off, Op.Output.Size,
                                       Resolve, MayBeFrame, AliasesWholeFrame);
  }

  detail::ReachingStackValues reachingRead(const MedBlock &B, int OpIdx,
                                           int64_t Offset,
                                           uint16_t Size) const {
    auto Resolve = [&](const MedVar &V) {
      auto [It, New] = ReadOffsets.try_emplace(&V);
      if (New)
        It->second = stackOffsetThroughReloads(V);
      return It->second;
    };
    auto MayBeFrame = [&](const MedVar &V) {
      auto [It, New] = ReadFrameAliases.try_emplace(&V);
      if (New)
        It->second = mayBeStackAddressThroughReloads(V);
      return It->second;
    };
    auto AliasesWholeFrame = [&](const MedVar &V) {
      if (!Have)
        return false;
      auto FindOp = [&](const MedVar &Current) { return def(Current); };
      auto FindPhi = [&](const MedVar &Current) -> const PhiNode * {
        auto It = PhiDef.find(keyOf(Current));
        if (It == PhiDef.end())
          return nullptr;
        const PhiNode &Phi = F.Blocks[It->second.first].Phis[It->second.second];
        if (hasCompletePhiIncoming(It->second.first, Phi))
          return &Phi;
        static const PhiNode IncompletePhi{};
        return &IncompletePhi;
      };
      return detail::aliasesWholeFrame(V, SP, FP, FindOp, FindPhi);
    };
    return detail::reachingStackValues(F, B.Id, OpIdx, Offset, Size, Resolve,
                                       MayBeFrame, AliasesWholeFrame,
                                       /*RequireMemoryRead=*/false,
                                       /*InvalidateEscapedAddresses=*/false);
  }

  void buildAliasFlow() {
    PointerAliasFlow &Flow = AliasFlow.emplace();
    llvm::SmallVector<ValueKey, 4> Inputs;
    for (int Bi = 0; Bi < static_cast<int>(F.Blocks.size()); ++Bi) {
      const MedBlock &B = F.Blocks[Bi];
      for (const PhiNode &Phi : B.Phis) {
        if (Phi.Output.isConst())
          continue;
        Inputs.clear();
        for (const auto &[Pred, Arg] : Phi.Args)
          if (!Arg.isConst())
            Inputs.push_back(keyOf(Arg));
        Flow.add(keyOf(Phi.Output), Inputs,
                 Inputs.size() == Phi.Args.size() &&
                     hasCompletePhiIncoming(Bi, Phi));
      }
      for (int Oi = 0; Oi < static_cast<int>(B.Ops.size()); ++Oi) {
        const MedOp &Op = B.Ops[Oi];
        if (Op.Output.isConst() || !Op.Output.Size)
          continue;
        Inputs.clear();
        bool Exact;
        if (detail::isStackMemoryRead(Op.Opcode)) {
          const auto Reaching = reachingLoad(B, Oi, Op);
          if (!Reaching.Reachable)
            continue;
          for (const MedVar &V : Reaching.Values)
            if (!V.isConst())
              Inputs.push_back(keyOf(V));
          Exact = Reaching.Complete && Inputs.size() == Reaching.Values.size();
        } else {
          for (unsigned I = 0; I < Op.NumInputs; ++I)
            if (mayForwardPointerInput(Op.Opcode, I) && !Op.Inputs[I].isConst())
              Inputs.push_back(keyOf(Op.Inputs[I]));
          Exact = forwardsWholePointer(Op);
        }
        const ValueKey Output = keyOf(Op.Output);
        Flow.add(Output, Inputs, Exact && !AmbiguousDefs.count(Output));
      }
    }
  }

  std::pair<llvm::DenseSet<ValueKey>, llvm::DenseSet<ValueKey>>
  pointerAliases(const MedVar &Seed) {
    if (!AliasFlow)
      buildAliasFlow();
    const ValueKey K = keyOf(Seed);
    return {AliasFlow->closure(K, false), AmbiguousDefs.count(K)
                                              ? llvm::DenseSet<ValueKey>{}
                                              : AliasFlow->closure(K, true)};
  }
};

struct CFG {
  const MedFunc &F;
  llvm::DenseMap<int, int> IdToIndex;

  explicit CFG(const MedFunc &Fn) : F(Fn) {
    for (int I = 0; I < static_cast<int>(F.Blocks.size()); ++I)
      IdToIndex[F.Blocks[I].Id] = I;
  }

  bool blockReaches(int FromId, int ToId) const {
    if (FromId == ToId)
      return true;
    llvm::DenseSet<int> Seen;
    std::deque<int> Work{FromId};
    while (!Work.empty()) {
      int Cur = Work.front();
      Work.pop_front();
      auto It = IdToIndex.find(Cur);
      if (It == IdToIndex.end())
        continue;
      for (int Succ : F.Blocks[It->second].Succs) {
        if (Succ == ToId)
          return true;
        if (Seen.insert(Succ).second)
          Work.push_back(Succ);
      }
    }
    return false;
  }

  bool after(int ABlock, int AOp, int BBlock, int BOp) const {
    if (ABlock == BBlock) {
      if (BOp > AOp)
        return true;
      auto It = IdToIndex.find(ABlock);
      if (It == IdToIndex.end())
        return false;
      for (int Succ : F.Blocks[It->second].Succs)
        if (blockReaches(Succ, BBlock))
          return true;
      return false;
    }
    return blockReaches(ABlock, BBlock);
  }
};

const MedOp *opAt(const MedFunc &F, int BlockId, int OpIdx) {
  for (const MedBlock &B : F.Blocks)
    if (B.Id == BlockId)
      return (OpIdx >= 0 && OpIdx < static_cast<int>(B.Ops.size()))
                 ? &B.Ops[OpIdx]
                 : nullptr;
  return nullptr;
}

const MedBlock *blockAt(const MedFunc &F, int BlockId) {
  for (const MedBlock &B : F.Blocks)
    if (B.Id == BlockId)
      return &B;
  return nullptr;
}

va_t callVA(const MedFunc &F, const MedCallInfo &CI) {
  if (const MedOp *Op = opAt(F, CI.BlockId, CI.OpIdx))
    return Op->Addr;
  return 0;
}

FindingEvent findingEvent(const MedFunc &F, int BlockId, int OpIdx, va_t VA) {
  FindingEvent Event{BlockId, OpIdx, VA};
  if (const MedOp *Op = opAt(F, BlockId, OpIdx)) {
    Event.Seq = Op->OriginSeq;
    Event.Opcode = Op->Opcode;
  }
  return Event;
}

enum class HeapReturnState : uint8_t { No, May, Yes };

HeapReturnState combineHeapReturnCandidates(HeapReturnState Current,
                                            HeapReturnState Candidate) {
  if (Current == HeapReturnState::No)
    return Candidate;
  if (Candidate == HeapReturnState::No)
    return Current;
  // Yes means every relevant non-null return is proven owned.  Any competing
  // May candidate invalidates that universal claim, regardless of discovery
  // order; uncertainty is therefore absorbing once evidence exists.
  return Current == HeapReturnState::Yes && Candidate == HeapReturnState::Yes
             ? HeapReturnState::Yes
             : HeapReturnState::May;
}

struct Summary {
  HeapReturnState ReturnsHeap = HeapReturnState::No;
  llvm::DenseSet<int> FreesParam;
  llvm::DenseSet<int> MayFreeParam;
  llvm::DenseSet<int> EscapesParam;
  llvm::DenseSet<int> UnknownParam;
};

enum class EscapeState : uint8_t { No, Yes, Unknown };

struct ReturnContract {
  AuthenticatedReturnKind Kind = AuthenticatedReturnKind::Unknown;
  uint16_t Size = 0;
  bool HasValueWithoutCarrier = false;
  bool Conflicting = false;

  bool isPointerKind() const {
    return Kind == AuthenticatedReturnKind::Pointer;
  }
  bool hasNoValue() const { return Kind == AuthenticatedReturnKind::NoValue; }
};

struct ReturnCarrierValues {
  llvm::SmallVector<MedVar, 4> Values;
  bool HasPathWithoutCarrier = false;
  bool HasPotentialCarrier = false;
};

struct FreeEvent {
  int BlockId = -1;
  int OpIdx = -1;
  va_t VA = 0;
  va_t TargetAddr = 0;
  std::string Name;
  bool IsIndirect = false;
};

struct UseEvent {
  int BlockId = -1;
  int OpIdx = -1;
  va_t VA = 0;
  va_t TargetAddr = 0;
  std::string Name;
  bool IsIndirect = false;
};

struct CollectedUses {
  std::vector<UseEvent> Definite;
  std::vector<UseEvent> Possible;
};

struct EventCursor {
  size_t PathIndex = 0;
  bool Valid = false;
};

bool containsEventsInOrder(const symbolic::SymPath &Path,
                           llvm::ArrayRef<FindingEvent> Events,
                           EventCursor &Cursor) {
  Cursor = {};
  for (const FindingEvent &Event : Events) {
    bool Found = false;
    const size_t Start = Cursor.Valid ? Cursor.PathIndex : 0;
    for (size_t I = Start; I < Path.ExecutedOps.size(); ++I) {
      const symbolic::SymExecutedOp &Executed = Path.ExecutedOps[I];
      if (Event.Seq < 0)
        continue;
      // MedIR CFG simplification may renumber blocks after OriginSeq is
      // copied.  LowIR defines (Addr, Seq) as the stable operation-occurrence
      // identity, so a MedIR block id must not participate in the proof.
      const bool MatchesLocation =
          Executed.VA == Event.VA && Executed.Seq == Event.Seq;
      if (!MatchesLocation ||
          (Event.Opcode != NdOp::_COUNT && Executed.Opcode != Event.Opcode))
        continue;
      if (Cursor.Valid && I <= Cursor.PathIndex)
        continue;
      Cursor = {I, true};
      Found = true;
      break;
    }
    if (!Found)
      return false;
  }
  return true;
}

bool containsForbiddenAfter(const symbolic::SymPath &Path,
                            llvm::ArrayRef<FindingEvent> Events,
                            const EventCursor &Cursor) {
  if (std::any_of(Events.begin(), Events.end(),
                  [](const FindingEvent &Event) { return Event.Seq < 0; }))
    return true;
  const size_t Start = Cursor.Valid ? Cursor.PathIndex : 0;
  for (const FindingEvent &Event : Events)
    for (size_t I = Start; I < Path.ExecutedOps.size(); ++I) {
      const symbolic::SymExecutedOp &Executed = Path.ExecutedOps[I];
      const bool Matches =
          Executed.VA == Event.VA && Executed.Seq == Event.Seq &&
          (Event.Opcode == NdOp::_COUNT || Executed.Opcode == Event.Opcode);
      if (Matches && (!Cursor.Valid || I > Cursor.PathIndex))
        return true;
    }
  return false;
}

class Auditor {
public:
  Auditor(const AnalysisInput &In, const SinkCatalog &Cat,
          const SafetyBudgets &Budgets, DirectReadInitialization *DirectReads)
      : In(In), Cat(Cat), Budgets(Budgets), DirectReads(DirectReads),
        N32UserAddresses(detail::hasN32UserAddresses(In.Img)) {
    if (In.LowFuncs) {
      LowByEntry.reserve(In.LowFuncs->size());
      for (const LowFunc &F : *In.LowFuncs)
        LowByEntry.try_emplace(F.Entry, &F);
    }
    buildSummaries();
  }

  std::vector<Finding> run(llvm::function_ref<bool()> Canceled = nullptr) {
    std::vector<Finding> All;
    if (!In.MedFuncs)
      return All;
    if (!SummaryFixpointComplete && !In.MedFuncs->empty()) {
      const MedFunc &F = In.MedFuncs->front();
      Finding Fn;
      Fn.Origin = Track::Audit;
      Fn.Class = VulnClass::HeapLeak;
      Fn.TheVerdict = Verdict::Unknown;
      Fn.TheConfidence = Confidence::Low;
      Fn.Function = F.Name;
      Fn.FuncEntry = F.Entry;
      Fn.Name = "interprocedural lifetime summary";
      Fn.Sink = Fn.Name;
      Fn.Detail = "interprocedural heap lifetime summaries did not converge";
      Fn.BudgetHit = true;
      All.push_back(std::move(Fn));
      return All;
    }
    std::vector<Finding> Kept;
    for (const MedFunc &F : *In.MedFuncs) {
      if (Canceled && Canceled())
        break;
      All.clear();
      auditFunction(F, All);
      for (Finding &Fn : All) {
        if (Canceled && Canceled())
          return Kept;
        if (corroborate(Fn))
          Kept.push_back(std::move(Fn));
      }
    }
    return Kept;
  }

private:
  const AnalysisInput &In;
  const SinkCatalog &Cat;
  const SafetyBudgets &Budgets;
  DirectReadInitialization *DirectReads;
  const bool N32UserAddresses;
  llvm::DenseMap<va_t, const LowFunc *> LowByEntry;
  detail::IndexedCallLoadCounts CallLoadCounts;
  llvm::DenseMap<va_t, Summary> Summaries;
  bool SummaryFixpointComplete = true;

  std::string callName(const MedCallInfo &CI) const {
    return resolveCallName(In, CI);
  }

  va_t canonicalCallTarget(const MedCallInfo &CI) const {
    if (!In.Img)
      return CI.TargetAddr;
    return normalizeCodeAddress(CI.TargetAddr, In.Img->Arch, In.Img->Mode);
  }

  const MedFunc *internalCallee(const MedCallInfo &CI) const {
    if (CI.IsIndirect)
      return nullptr;
    const MedFunc *Callee = In.findMedFunc(canonicalCallTarget(CI));
    if (!Callee)
      return Callee;
    if (classifyNameSource(In, CI.TargetAddr, CI.TargetName, CI.IsIndirect) ==
        NameSource::Import)
      return nullptr;
    if (CI.TargetAddr != 0)
      return Callee;
    if (CI.TargetName.empty() || isSynthesizedFuncName(CI.TargetName))
      return nullptr;

    const std::string TargetName = SinkCatalog::normalize(callName(CI));
    const auto MatchesTarget = [&](llvm::StringRef Candidate) {
      return !Candidate.empty() &&
             SinkCatalog::normalize(Candidate) == TargetName;
    };
    if (!MatchesTarget(Callee->Name) && !MatchesTarget(Callee->DebugName))
      return nullptr;
    return Callee;
  }

  const Summary *callSummary(const MedCallInfo &CI) const {
    const MedFunc *Callee = internalCallee(CI);
    if (!Callee)
      return nullptr;
    auto It = Summaries.find(Callee->Entry);
    return It == Summaries.end() ? nullptr : &It->second;
  }

  const SinkEntry *matchedCatalogSink(const MedCallInfo &CI) const {
    return Cat.matchSink(callName(CI));
  }

  const SinkEntry *catalogSink(const MedCallInfo &CI) const {
    const SinkEntry *Entry = matchedCatalogSink(CI);
    if (!Entry || debugSinkSummaryConflicts(In, CI, *Entry))
      return nullptr;
    if (!resolveCallEffects(In, Cat, CI).supports(*Entry))
      return nullptr;
    return Entry;
  }

  bool argumentHasPointerWidth(const MedCallInfo &CI, int ArgIndex) const {
    return detail::callArgumentHasTargetPointerWidth(In.Img, CI, ArgIndex);
  }

  bool releaseArgumentHasPointerWidth(const MedCallInfo &CI, int Index) const {
    if (argumentHasPointerWidth(CI, Index))
      return true;
    if (!In.Img || !isMIPSN32(In.Img->Arch) || Index < 0 ||
        static_cast<size_t>(Index) >= CI.Args.size())
      return false;
    const MedVar &Arg = CI.Args[Index];
    const auto &TRI = getTargetRegInfo(In.Img->Arch);
    const auto Registers = TRI.integerParamRegs(In.Img->abiFormat());
    if (static_cast<size_t>(Index) >= Registers.size() ||
        Arg.Size != TRI.addressRegisterBytes())
      return false;
    // SSA can propagate a full-register literal NULL from a call delay slot.
    if (Arg.isConst())
      return Arg.ConstVal == 0 &&
             Arg.Provenance == ConstantAddressProvenance::Scalar;
    // SSA may retain the ABI argument register or propagate v0 directly
    // into it. Release still needs the allocation's exact alias at the call.
    return Arg.Kind == MedVar::Reg &&
           (Arg.RegOff == Registers[Index] || Arg.RegOff == TRI.IntReturnReg);
  }

  bool argumentHasSizeCarrierWidth(const MedCallInfo &CI, int ArgIndex) const {
    if (ArgIndex < 0 || ArgIndex >= static_cast<int>(CI.Args.size()))
      return false;
    const MedVar &Value = CI.Args[ArgIndex];
    if (detail::targetPointerBytes(In.Img) == 0 && Value.Size != 4 &&
        Value.Size != 8)
      return false;
    return detail::hasTargetSizeCarrierWidth(In.Img, Value);
  }

  std::optional<uint64_t>
  semanticArgumentConstant(const MedCallInfo &CI, int ArgIndex,
                           uint32_t SemanticBits = 0) const {
    if (!argumentHasSizeCarrierWidth(CI, ArgIndex))
      return std::nullopt;
    std::optional<uint64_t> Value = unsignedConstant(CI.Args[ArgIndex]);
    if (!Value || SemanticBits == 0 || SemanticBits >= 64)
      return Value;
    return *Value & ((uint64_t{1} << SemanticBits) - 1);
  }

  bool valueHasPointerWidth(const MedVar &Value) const {
    return detail::hasTargetPointerWidth(In.Img, Value);
  }

  // n32 returns a C pointer in the full v0 register. A wide temporary or
  // memory value has no such ABI contract.
  bool pointerReturnCarrier(const MedVar &Value) const {
    if (valueHasPointerWidth(Value))
      return true;
    if (!In.Img || !isMIPSN32(In.Img->Arch) || Value.Kind != MedVar::Reg)
      return false;
    const auto &TRI = getTargetRegInfo(In.Img->Arch);
    return Value.RegOff == TRI.IntReturnReg &&
           Value.Size == TRI.addressRegisterBytes();
  }

  bool pointerContractCompatible(const ReturnContract &Contract) const {
    if (!Contract.isPointerKind())
      return false;
    const uint16_t PointerBytes = detail::targetPointerBytes(In.Img);
    return Contract.Size == 0 || PointerBytes == 0 ||
           Contract.Size == PointerBytes;
  }

  ReturnContract returnContract(const MedFunc &F) const {
    ReturnContract Declared;
    if (In.Dbg && In.Dbg->hasAuthenticatedReturnDeclarations()) {
      const AuthenticatedReturnValueState State =
          In.Dbg->resolveAuthenticatedReturnValueState(F.Entry);
      Declared = {State.Kind, State.Size};
    }

    ReturnContract Explicit;
    switch (F.ReturnValueEvidence) {
    case MedReturnValueEvidence::ReturnsNoValue:
      Explicit.Kind = AuthenticatedReturnKind::NoValue;
      break;
    case MedReturnValueEvidence::ReturnsValue:
      // A generic has-value bit does not identify the ABI carrier class and
      // therefore cannot prove that an integer register owns a pointer.
      Explicit.HasValueWithoutCarrier = true;
      break;
    case MedReturnValueEvidence::ReturnsPointer:
      Explicit.Kind = AuthenticatedReturnKind::Pointer;
      break;
    case MedReturnValueEvidence::ReturnsInteger:
      Explicit.Kind = AuthenticatedReturnKind::Integer;
      break;
    case MedReturnValueEvidence::ReturnsFloatingPoint:
      Explicit.Kind = AuthenticatedReturnKind::FloatingPoint;
      break;
    case MedReturnValueEvidence::ReturnsAggregate:
      Explicit.Kind = AuthenticatedReturnKind::Aggregate;
      break;
    case MedReturnValueEvidence::Unknown:
      break;
    }

    // Conflicting trusted producers are not a license to choose whichever
    // result is more convenient for the analysis.  Preserve the uncertainty.
    if (Declared.Kind == AuthenticatedReturnKind::NoValue &&
        Explicit.HasValueWithoutCarrier)
      return {.Conflicting = true};
    if (Declared.Kind != AuthenticatedReturnKind::Unknown &&
        Explicit.Kind != AuthenticatedReturnKind::Unknown &&
        (Declared.Kind != Explicit.Kind ||
         (Declared.Size != 0 && Explicit.Size != 0 &&
          Declared.Size != Explicit.Size)))
      return {.Conflicting = true};
    if (Declared.Kind != AuthenticatedReturnKind::Unknown)
      return Declared;
    return Explicit;
  }

  ReturnCarrierValues abiReturnCarriers(const MedFunc &F,
                                        const MedBlock &ReturnBlock,
                                        int ReturnOpIndex, const MemModel &Mem,
                                        const ReturnContract &Contract,
                                        bool SameBlockOnly = false) const {
    ReturnCarrierValues Result;
    if (!In.Img) {
      Result.HasPotentialCarrier = true;
      return Result;
    }
    const TargetRegInfo &TRI = getTargetRegInfo(In.Img->Arch);
    if (TRI.TheArch == Arch::Unknown) {
      Result.HasPotentialCarrier = true;
      return Result;
    }
    const bool UsesFloatingCarrier =
        Contract.Kind == AuthenticatedReturnKind::FloatingPoint;
    const uint64_t ReturnReg =
        UsesFloatingCarrier ? TRI.fpReturnModelReg() : TRI.IntReturnReg;
    const auto IsReturnCarrier = [&](const MedVar &Value) {
      return Value.Kind == MedVar::Reg && Value.Size > 0 &&
             Value.RegOff == ReturnReg;
    };
    const auto OverlapsReturnCarrier = [&](const MedVar &Value) {
      if (Value.Kind != MedVar::Reg || Value.Size == 0)
        return false;
      return IsReturnCarrier(Value) ||
             TRI.isSubRegOf(Value.RegOff, Value.Size, ReturnReg,
                            TRI.PointerSize);
    };
    const auto Add = [&](const MedVar &Value) {
      if (!IsReturnCarrier(Value))
        return;
      if (!UsesFloatingCarrier && !pointerReturnCarrier(Value) &&
          !TRI.writeZeroExtends(Value.RegOff, Value.Size))
        Result.HasPotentialCarrier = true;
      const ValueKey Key = keyOf(Value);
      for (const MedVar &Existing : Result.Values)
        if (keyOf(Existing) == Key)
          return;
      Result.Values.push_back(Value);
    };
    const auto FindDefinition = [&](const MedBlock &Block, int Before) {
      bool FoundDefinition = false;
      const int Limit = std::min(Before, static_cast<int>(Block.Ops.size()));
      for (int I = Limit - 1; I >= 0; --I) {
        const MedOp &Op = Block.Ops[I];
        if (OverlapsReturnCarrier(Op.Output)) {
          // Only the canonical low-base view can describe a result value.
          // A newer overlapping write (notably x86 AH) still kills the older
          // full-register definition, but cannot itself be widened into one.
          if (IsReturnCarrier(Op.Output))
            Add(Op.Output);
          else {
            Result.HasPathWithoutCarrier = true;
            Result.HasPotentialCarrier = true;
          }
          return true;
        }
        if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
          continue;
        for (const MedCallClobber &Clobber : F.CallClobbers)
          if (Clobber.CallSiteId == Op.CallSiteId &&
              OverlapsReturnCarrier(Clobber.Value)) {
            if (IsReturnCarrier(Clobber.Value))
              Add(Clobber.Value);
            else {
              Result.HasPathWithoutCarrier = true;
              Result.HasPotentialCarrier = true;
            }
            FoundDefinition = true;
          }
        // A non-preserving call defines the ABI result even when no later use
        // caused its clobber SSA value to be materialized.  Either way, an
        // earlier allocation result cannot remain live across this boundary.
        if (FoundDefinition || !Op.PreservesCallerSaved) {
          if (!FoundDefinition)
            Result.HasPathWithoutCarrier = true;
          return true;
        }
      }
      return false;
    };
    if (SameBlockOnly) {
      if (!FindDefinition(ReturnBlock, ReturnOpIndex))
        Result.HasPathWithoutCarrier = true;
      return Result;
    }

    // RETURN operands are not a portable value channel: x86 RETURN commonly
    // names RAX, while ARM/AArch64 RETURN names LR/X30.  Recover the live
    // primary integer result from its ABI register along every predecessor
    // path instead.  SSA PHIs and call-clobber records stop the backward walk
    // at the same definition the emitter observes.
    std::deque<std::pair<int, int>> Work;
    std::set<std::pair<int, int>> Seen;
    Work.emplace_back(ReturnBlock.Id, ReturnOpIndex);
    while (!Work.empty()) {
      const auto [BlockId, Before] = Work.front();
      Work.pop_front();
      if (!Seen.insert({BlockId, Before}).second)
        continue;
      const MedBlock *Block = blockAt(F, BlockId);
      if (!Block) {
        Result.HasPathWithoutCarrier = true;
        continue;
      }

      if (FindDefinition(*Block, Before))
        continue;
      bool FoundDefinition = false;
      for (const PhiNode &Phi : Block->Phis)
        if (OverlapsReturnCarrier(Phi.Output)) {
          if (IsReturnCarrier(Phi.Output))
            Add(Phi.Output);
          else {
            Result.HasPathWithoutCarrier = true;
            Result.HasPotentialCarrier = true;
          }
          FoundDefinition = true;
        }
      if (FoundDefinition)
        continue;

      if (!Mem.hasCompleteNormalPredecessors(*Block)) {
        Result.HasPathWithoutCarrier = true;
        Result.HasPotentialCarrier = true;
        continue;
      }
      if (Block->Preds.empty()) {
        bool FoundParamCarrier = false;
        for (const MedVar &Param : F.Params) {
          FoundParamCarrier |= IsReturnCarrier(Param);
          Add(Param);
        }
        if (!FoundParamCarrier)
          Result.HasPathWithoutCarrier = true;
        continue;
      }
      for (int PredId : Block->Preds) {
        if (const MedBlock *Pred = blockAt(F, PredId))
          Work.emplace_back(PredId, static_cast<int>(Pred->Ops.size()));
        else
          Result.HasPathWithoutCarrier = true;
      }
    }
    return Result;
  }

  struct ReturnAliasState {
    bool SomeDefinite = false;
    bool Definite = false;
    bool Possible = false;
    bool MayReturnNonOwnedNonNull = false;
  };

  ReturnAliasState
  classifyReturnCarriers(const ReturnCarrierValues &Carriers,
                         const MemModel &Mem,
                         const llvm::DenseSet<ValueKey> &Aliases,
                         const llvm::DenseSet<ValueKey> &MustAliases) const {
    ReturnAliasState Result;
    bool AllDefinite =
        !Carriers.Values.empty() && !Carriers.HasPathWithoutCarrier;
    bool AnyPossible = false;
    for (const MedVar &Carrier : Carriers.Values) {
      const ValueKey Key = keyOf(Carrier);
      if (!Aliases.count(Key)) {
        AllDefinite = false;
        Result.MayReturnNonOwnedNonNull |= !Mem.isProvenZero(Carrier);
        continue;
      }
      if (MustAliases.count(Key) && pointerReturnCarrier(Carrier)) {
        Result.SomeDefinite = true;
      } else {
        AnyPossible = true;
        AllDefinite = false;
        Result.MayReturnNonOwnedNonNull = true;
      }
    }
    Result.Definite = Result.SomeDefinite && AllDefinite;
    Result.Possible = AnyPossible || Carriers.HasPotentialCarrier ||
                      (Result.SomeDefinite && !AllDefinite);
    Result.MayReturnNonOwnedNonNull |=
        Carriers.HasPathWithoutCarrier || Carriers.HasPotentialCarrier;
    return Result;
  }

  struct IncomingPhiReturnCarriers {
    ReturnCarrierValues Carriers;
    bool HasReturnCarrierPhi = false;
    bool Complete = true;
  };

  IncomingPhiReturnCarriers
  incomingPhiReturnCarriers(const MedFunc &F, int BlockIndex, int PredId,
                            const MemModel &Mem,
                            const ReturnContract &Contract) const {
    IncomingPhiReturnCarriers Result;
    if (!In.Img || BlockIndex < 0 ||
        BlockIndex >= static_cast<int>(F.Blocks.size()))
      return Result;
    const TargetRegInfo &TRI = getTargetRegInfo(In.Img->Arch);
    if (TRI.TheArch == Arch::Unknown)
      return Result;

    const bool UsesFloatingCarrier =
        Contract.Kind == AuthenticatedReturnKind::FloatingPoint;
    const uint64_t ReturnReg =
        UsesFloatingCarrier ? TRI.fpReturnModelReg() : TRI.IntReturnReg;
    const auto IsReturnCarrier = [&](const MedVar &Value) {
      return Value.Kind == MedVar::Reg && Value.Size > 0 &&
             Value.RegOff == ReturnReg;
    };
    const auto OverlapsReturnCarrier = [&](const MedVar &Value) {
      if (Value.Kind != MedVar::Reg || Value.Size == 0)
        return false;
      return IsReturnCarrier(Value) ||
             TRI.isSubRegOf(Value.RegOff, Value.Size, ReturnReg,
                            TRI.PointerSize);
    };
    const auto Add = [&](const MedVar &Value, const MedVar &Output) {
      if (!UsesFloatingCarrier && !pointerReturnCarrier(Output) &&
          !TRI.writeZeroExtends(Output.RegOff, Output.Size))
        Result.Carriers.HasPotentialCarrier = true;
      const ValueKey Key = keyOf(Value);
      for (const MedVar &Existing : Result.Carriers.Values)
        if (keyOf(Existing) == Key)
          return;
      Result.Carriers.Values.push_back(Value);
    };

    const MedBlock &Block = F.Blocks[BlockIndex];
    for (const PhiNode &Phi : Block.Phis) {
      if (!OverlapsReturnCarrier(Phi.Output))
        continue;
      Result.HasReturnCarrierPhi = true;
      if (!Mem.hasCompletePhiIncoming(BlockIndex, Phi)) {
        Result.Complete = false;
        continue;
      }
      if (!IsReturnCarrier(Phi.Output)) {
        Result.Carriers.HasPathWithoutCarrier = true;
        Result.Carriers.HasPotentialCarrier = true;
        continue;
      }
      auto Incoming =
          std::find_if(Phi.Args.begin(), Phi.Args.end(),
                       [&](const auto &Arg) { return Arg.first == PredId; });
      if (Incoming == Phi.Args.end()) {
        Result.Complete = false;
        continue;
      }
      Add(Incoming->second, Phi.Output);
    }
    return Result;
  }

  ReturnAliasState returnAliasAt(const MedFunc &F, const MedBlock &Block,
                                 int OpIndex, const MemModel &Mem,
                                 const llvm::DenseSet<ValueKey> &Aliases,
                                 const llvm::DenseSet<ValueKey> &MustAliases,
                                 const ReturnContract &Contract) const {
    const ReturnCarrierValues Carriers =
        abiReturnCarriers(F, Block, OpIndex, Mem, Contract);
    return classifyReturnCarriers(Carriers, Mem, Aliases, MustAliases);
  }

  struct ReturnEscapeEvents {
    std::vector<FreeEvent> Definite;
    std::vector<FreeEvent> Potential;
    std::vector<FreeEvent> NonOwnedNonNull;
  };

  ReturnEscapeEvents
  returnEscapeEvents(const MedFunc &F, const MemModel &Mem,
                     const llvm::DenseSet<ValueKey> &Aliases,
                     const llvm::DenseSet<ValueKey> &MustAliases,
                     const ReturnContract &Contract) const {
    ReturnEscapeEvents Events;
    if (Contract.hasNoValue())
      return Events;

    const auto addAliasEvent = [&](const ReturnAliasState &Alias, int BlockId,
                                   int OpIdx) {
      if (Alias.Definite && pointerContractCompatible(Contract)) {
        Events.Definite.push_back({BlockId, OpIdx});
      } else if (Alias.SomeDefinite || Alias.Possible) {
        Events.Potential.push_back({BlockId, OpIdx});
      }
      if (Alias.MayReturnNonOwnedNonNull)
        Events.NonOwnedNonNull.push_back({BlockId, OpIdx});
    };

    for (int BlockIndex = 0; BlockIndex < static_cast<int>(F.Blocks.size());
         ++BlockIndex) {
      const MedBlock &Block = F.Blocks[BlockIndex];
      for (int OpIdx = 0; OpIdx < static_cast<int>(Block.Ops.size()); ++OpIdx) {
        if (Block.Ops[OpIdx].Opcode != NdOp::RETURN)
          continue;
        const ReturnAliasState AtReturn =
            returnAliasAt(F, Block, OpIdx, Mem, Aliases, MustAliases, Contract);
        if (AtReturn.Definite) {
          addAliasEvent(AtReturn, Block.Id, OpIdx);
          continue;
        }

        // For an immediate shared RETURN, keep the carrier fact on its
        // incoming edge.  Pairing a free from one predecessor with an alias
        // from another would otherwise invent or erase ownership transfer.
        bool CorrelatedAllPredecessors =
            OpIdx == 0 && !Block.Preds.empty() &&
            Mem.hasCompleteNormalPredecessors(Block);
        std::vector<std::pair<int, ReturnAliasState>> IncomingStates;
        if (CorrelatedAllPredecessors) {
          for (int PredId : Block.Preds) {
            const MedBlock *Pred = blockAt(F, PredId);
            if (!Pred || Pred->Succs.size() != 1 ||
                Pred->Succs.front() != Block.Id) {
              CorrelatedAllPredecessors = false;
              break;
            }
            const IncomingPhiReturnCarriers PhiCarriers =
                incomingPhiReturnCarriers(F, BlockIndex, PredId, Mem, Contract);
            if (!PhiCarriers.Complete) {
              CorrelatedAllPredecessors = false;
              break;
            }
            const int EdgeOp = static_cast<int>(Pred->Ops.size());
            ReturnAliasState Incoming =
                PhiCarriers.HasReturnCarrierPhi
                    ? classifyReturnCarriers(PhiCarriers.Carriers, Mem, Aliases,
                                             MustAliases)
                    : returnAliasAt(F, *Pred, EdgeOp, Mem, Aliases, MustAliases,
                                    Contract);
            IncomingStates.emplace_back(PredId, Incoming);
          }
        }
        if (!CorrelatedAllPredecessors) {
          addAliasEvent(AtReturn, Block.Id, OpIdx);
          continue;
        }
        for (const auto &[PredId, Incoming] : IncomingStates) {
          const MedBlock *Pred = blockAt(F, PredId);
          const int EdgeOp = static_cast<int>(Pred->Ops.size());
          addAliasEvent(Incoming, PredId, EdgeOp);
        }
      }
    }
    return Events;
  }

  struct OwnershipPublication {
    const MedVar *Address = nullptr;
    const MedVar *Value = nullptr;
    const MedVar *AccessOutput = nullptr;
    bool Conditional = false;
  };

  static std::optional<OwnershipPublication>
  ownershipPublicationOf(const MedOp &Op) {
    if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2) {
      const int AddressIndex = Op.NumInputs >= 3 ? 1 : 0;
      return OwnershipPublication{&Op.Inputs[AddressIndex],
                                  &Op.Inputs[AddressIndex + 1], nullptr, false};
    }
    if (Op.Opcode == NdOp::ATOMIC_XCHG && Op.NumInputs >= 2)
      return OwnershipPublication{&Op.Inputs[0], &Op.Inputs[1], &Op.Output,
                                  false};
    if (Op.Opcode == NdOp::ATOMIC_CMPXCHG && Op.NumInputs >= 3)
      return OwnershipPublication{&Op.Inputs[0], &Op.Inputs[2], nullptr, true};
    return std::nullopt;
  }

  EscapeState
  publicationEscape(const MedOp &Op, const MemModel &Mem,
                    const llvm::DenseSet<ValueKey> &Aliases,
                    const llvm::DenseSet<ValueKey> &MustAliases) const {
    const std::optional<OwnershipPublication> Publication =
        ownershipPublicationOf(Op);
    if (!Publication || Publication->Value->isConst())
      return EscapeState::No;
    const ValueKey PublishedKey = keyOf(*Publication->Value);
    if (!Aliases.count(PublishedKey))
      return EscapeState::No;
    if (!valueHasPointerWidth(*Publication->Address))
      return EscapeState::Unknown;
    // The MedIR operand is only an offset within FS/GS.  Without an
    // authenticated segment base it proves neither a local frame spill nor a
    // fixed external publication target.
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return EscapeState::Unknown;
    if (Mem.stackOffset(*Publication->Address))
      return EscapeState::No;
    // An unresolved temporary may still name this frame.  Only a fixed
    // address proves publication outside it; unresolved destinations remain a
    // potential transfer for STORE and atomics alike.
    if (Publication->Conditional || !Publication->Address->isConst())
      return EscapeState::Unknown;
    if (!MustAliases.count(PublishedKey) ||
        !valueHasPointerWidth(*Publication->Value))
      return EscapeState::Unknown;
    if (Publication->AccessOutput &&
        (!valueHasPointerWidth(*Publication->AccessOutput) ||
         Publication->AccessOutput->Size != Publication->Value->Size))
      return EscapeState::Unknown;
    return EscapeState::Yes;
  }

  int catalogFreeArg(const MedCallInfo &CI) const {
    const SinkEntry *E = catalogSink(CI);
    if (!E)
      return -1;
    if (E->Kind == SinkKind::Free)
      return E->HandleArg;
    if (E->Kind == SinkKind::Realloc && E->Name == "reallocf")
      return E->HandleArg;
    return -1;
  }

  bool catalogFreeMayFail(const MedCallInfo &CI) const {
    const SinkEntry *E = catalogSink(CI);
    return E && E->Kind == SinkKind::Free && E->ReleaseMayFail;
  }

  bool freeArgMayFail(const MedCallInfo &CI, int ArgIndex) const {
    if (ArgIndex < 0)
      return false;
    if (ArgIndex == catalogFreeArg(CI))
      return catalogFreeMayFail(CI);
    if (const Summary *S = callSummary(CI))
      return S->MayFreeParam.count(ArgIndex) != 0;
    return false;
  }

  llvm::SmallVector<int, 4> freeArgsOf(const MedCallInfo &CI) const {
    llvm::SmallVector<int, 4> Args;
    int FA = catalogFreeArg(CI);
    if (FA >= 0) {
      Args.push_back(FA);
      return Args;
    }
    if (const Summary *S = callSummary(CI)) {
      for (int Param : S->FreesParam)
        Args.push_back(Param);
      for (int Param : S->MayFreeParam)
        if (std::find(Args.begin(), Args.end(), Param) == Args.end())
          Args.push_back(Param);
    }
    return Args;
  }

  HeapReturnState allocationState(const MedCallInfo &CI) const {
    if (const SinkEntry *E = catalogSink(CI))
      if (E->Kind == SinkKind::Alloc || E->Kind == SinkKind::Realloc)
        return HeapReturnState::Yes;
    if (const Summary *S = callSummary(CI))
      return S->ReturnsHeap;
    return HeapReturnState::No;
  }

  static bool sameSummary(const Summary &A, const Summary &B) {
    if (A.ReturnsHeap != B.ReturnsHeap ||
        A.FreesParam.size() != B.FreesParam.size() ||
        A.MayFreeParam.size() != B.MayFreeParam.size() ||
        A.EscapesParam.size() != B.EscapesParam.size() ||
        A.UnknownParam.size() != B.UnknownParam.size())
      return false;
    for (int P : A.FreesParam)
      if (!B.FreesParam.count(P))
        return false;
    for (int P : A.MayFreeParam)
      if (!B.MayFreeParam.count(P))
        return false;
    for (int P : A.EscapesParam)
      if (!B.EscapesParam.count(P))
        return false;
    for (int P : A.UnknownParam)
      if (!B.UnknownParam.count(P))
        return false;
    return true;
  }

  EscapeState callArgEscape(const MedCallInfo &CI, int ArgIndex) const {
    if (ArgIndex < 0 || ArgIndex >= static_cast<int>(CI.Args.size()))
      return EscapeState::Unknown;
    if (const SinkEntry *E = catalogSink(CI))
      if (E->Kind == SinkKind::Realloc && ArgIndex == E->HandleArg)
        return EscapeState::Unknown;
    if (ArgIndex == catalogFreeArg(CI))
      return releaseArgumentHasPointerWidth(CI, ArgIndex)
                 ? EscapeState::No
                 : EscapeState::Unknown;

    if (const MedFunc *Internal = internalCallee(CI)) {
      if (!argumentHasPointerWidth(CI, ArgIndex))
        return EscapeState::Unknown;
      auto It = Summaries.find(Internal->Entry);
      if (It == Summaries.end())
        return EscapeState::Unknown;
      if (It->second.EscapesParam.count(ArgIndex))
        return EscapeState::Yes;
      if (It->second.UnknownParam.count(ArgIndex))
        return EscapeState::Unknown;
      return EscapeState::No;
    }

    // A matching spelling is not an executable non-retention contract when
    // the exact external declaration contradicts the catalog roles.  The
    // audit reports that conflict separately, but must also keep this argument
    // unresolved so an accompanying leak candidate cannot override UNKNOWN.
    if (const SinkEntry *Matched = matchedCatalogSink(CI);
        Matched && debugSinkSummaryConflicts(In, CI, *Matched))
      return EscapeState::Unknown;

    // Only the executable semantics catalog can establish a non-retaining
    // contract. A custom discovery sink has NoEffect and remains unresolved.
    const CallEffects Effects = resolveCallEffects(In, Cat, CI);
    return Effects.has(CallEffectCapability::Capture) ? EscapeState::No
                                                      : EscapeState::Unknown;
  }

  Summary summarize(const MedFunc &F) const {
    Summary S;
    MemModel Mem(F, In);
    const ReturnContract HeapContract = returnContract(F);
    for (int PI = 0; PI < static_cast<int>(F.Params.size()); ++PI) {
      if (F.Params[PI].isConst())
        continue;
      auto [Alias, MustAlias] = Mem.pointerAliases(F.Params[PI]);
      std::vector<FreeEvent> DefiniteFrees;
      bool HasPotentialFree = false;
      for (const MedCallInfo &CI : F.CallInfos) {
        for (int FA : freeArgsOf(CI)) {
          if (FA < 0 || FA >= static_cast<int>(CI.Args.size()) ||
              CI.Args[FA].isConst())
            continue;
          const ValueKey ArgKey = keyOf(CI.Args[FA]);
          if (!releaseArgumentHasPointerWidth(CI, FA)) {
            HasPotentialFree |= Alias.count(ArgKey) != 0;
            continue;
          }
          if (MustAlias.count(ArgKey)) {
            if (freeArgMayFail(CI, FA))
              HasPotentialFree = true;
            else
              DefiniteFrees.push_back({CI.BlockId, CI.OpIdx, callVA(F, CI),
                                       CI.TargetAddr, callName(CI),
                                       CI.IsIndirect});
            break;
          } else if (Alias.count(ArgKey))
            HasPotentialFree = true;
        }
      }

      if (eventsCoverEveryExit(F, DefiniteFrees))
        S.FreesParam.insert(PI);
      else if (!DefiniteFrees.empty() || HasPotentialFree) {
        S.MayFreeParam.insert(PI);
        S.UnknownParam.insert(PI);
      }

      ReturnEscapeEvents ReturnEvents =
          returnEscapeEvents(F, Mem, Alias, MustAlias, HeapContract);
      std::vector<FreeEvent> DefiniteEscapes = std::move(ReturnEvents.Definite);
      bool HasPotentialEscape = !ReturnEvents.Potential.empty();
      for (const MedBlock &B : F.Blocks) {
        for (int OI = 0; OI < static_cast<int>(B.Ops.size()); ++OI) {
          const MedOp &Op = B.Ops[OI];
          switch (publicationEscape(Op, Mem, Alias, MustAlias)) {
          case EscapeState::Yes:
            DefiniteEscapes.push_back({B.Id, OI});
            break;
          case EscapeState::Unknown:
            HasPotentialEscape = true;
            break;
          case EscapeState::No:
            break;
          }
        }
      }
      for (const MedCallInfo &CI : F.CallInfos) {
        bool CallDefinitelyEscapes = false;
        bool CallMayEscape = false;
        for (int AI = 0; AI < static_cast<int>(CI.Args.size()); ++AI) {
          if (CI.Args[AI].isConst())
            continue;
          const ValueKey ArgKey = keyOf(CI.Args[AI]);
          if (!Alias.count(ArgKey))
            continue;
          switch (callArgEscape(CI, AI)) {
          case EscapeState::Yes:
            if (MustAlias.count(ArgKey))
              CallDefinitelyEscapes = true;
            else
              CallMayEscape = true;
            break;
          case EscapeState::Unknown:
            CallMayEscape = true;
            break;
          case EscapeState::No:
            break;
          }
        }
        if (CallDefinitelyEscapes)
          DefiniteEscapes.push_back({CI.BlockId, CI.OpIdx});
        else
          HasPotentialEscape |= CallMayEscape;
      }
      if (eventsCoverEveryExit(F, DefiniteEscapes))
        S.EscapesParam.insert(PI);
      else if (!DefiniteEscapes.empty() || HasPotentialEscape)
        S.UnknownParam.insert(PI);
    }

    if (HeapContract.hasNoValue())
      return S;

    for (const MedCallInfo &CI : F.CallInfos) {
      HeapReturnState Allocation = allocationState(CI);
      if (const SinkEntry *E = catalogSink(CI)) {
        if (E->Kind == SinkKind::Alloc && E->HandleArg >= 0)
          continue;
      }
      if (Allocation == HeapReturnState::No)
        continue;
      const MedOp *Op = opAt(F, CI.BlockId, CI.OpIdx);
      if (!Op || Op->Output.isConst() || Op->Output.Size == 0 ||
          !pointerReturnCarrier(Op->Output))
        continue;
      auto [Alias, MustAlias] = Mem.pointerAliases(Op->Output);
      const ReturnEscapeEvents ReturnEvents =
          returnEscapeEvents(F, Mem, Alias, MustAlias, HeapContract);
      std::vector<FreeEvent> DefiniteFrees;
      std::vector<FreeEvent> PotentialFrees;
      for (const MedCallInfo &FC : F.CallInfos)
        for (int FreeArg : freeArgsOf(FC)) {
          if (FreeArg < 0 || FreeArg >= static_cast<int>(FC.Args.size()) ||
              FC.Args[FreeArg].isConst())
            continue;
          const ValueKey FreeKey = keyOf(FC.Args[FreeArg]);
          if (!Alias.count(FreeKey))
            continue;
          if (MustAlias.count(FreeKey) &&
              releaseArgumentHasPointerWidth(FC, FreeArg) &&
              !freeArgMayFail(FC, FreeArg)) {
            DefiniteFrees.push_back({FC.BlockId, FC.OpIdx});
          } else {
            // A fallible, width-incomplete, or may-alias release can still
            // dispose of this allocation.  Keep the event so a later return
            // of the alias cannot be advertised as definite ownership.
            PotentialFrees.push_back({FC.BlockId, FC.OpIdx});
          }
          break;
        }
      bool DefiniteReturnProofIncomplete = false;
      const bool ReachesDefiniteReturn = reachesAnyEventWithoutBlocker(
          F, CI.BlockId, CI.OpIdx, ReturnEvents.Definite, DefiniteFrees,
          /*FollowExceptional=*/true, &DefiniteReturnProofIncomplete);
      const bool ReachesPotentialReturn = reachesAnyEventWithoutBlocker(
          F, CI.BlockId, CI.OpIdx, ReturnEvents.Potential, DefiniteFrees);
      const bool ReachesNonOwnedNonNullReturn = reachesAnyEventWithoutBlocker(
          F, CI.BlockId, CI.OpIdx, ReturnEvents.NonOwnedNonNull, {});
      if (!ReachesDefiniteReturn && !ReachesPotentialReturn)
        continue;

      const auto canReachAliasReturnAfter = [&](const FreeEvent &Free) {
        const std::vector<FreeEvent> FreeTarget{Free};
        if (!reachesAnyEventWithoutBlocker(F, CI.BlockId, CI.OpIdx, FreeTarget,
                                           {}))
          return false;
        return reachesAnyEventWithoutBlocker(F, Free.BlockId, Free.OpIdx,
                                             ReturnEvents.Definite, {}) ||
               reachesAnyEventWithoutBlocker(F, Free.BlockId, Free.OpIdx,
                                             ReturnEvents.Potential, {});
      };
      const bool MayReturnFreedAlias =
          std::any_of(DefiniteFrees.begin(), DefiniteFrees.end(),
                      canReachAliasReturnAfter) ||
          std::any_of(PotentialFrees.begin(), PotentialFrees.end(),
                      canReachAliasReturnAfter);

      const HeapReturnState Candidate =
          ReachesDefiniteReturn && !ReachesPotentialReturn &&
                  !ReachesNonOwnedNonNullReturn && !MayReturnFreedAlias &&
                  !DefiniteReturnProofIncomplete &&
                  pointerContractCompatible(HeapContract) &&
                  Allocation == HeapReturnState::Yes
              ? HeapReturnState::Yes
              : HeapReturnState::May;
      S.ReturnsHeap = combineHeapReturnCandidates(S.ReturnsHeap, Candidate);
    }
    return S;
  }

  void buildSummaries() {
    if (!In.MedFuncs)
      return;

    llvm::DenseMap<va_t, const MedFunc *> Functions;
    llvm::DenseMap<va_t, llvm::SmallVector<va_t, 4>> Callers;
    std::deque<va_t> Work;
    llvm::DenseSet<va_t> Queued;
    size_t SummaryStateUnits = In.MedFuncs->size();

    for (const MedFunc &F : *In.MedFuncs)
      for (const MedCallInfo &CI : F.CallInfos) {
        const MedFunc *Callee = internalCallee(CI);
        if (!Callee)
          continue;
        Callers[Callee->Entry].push_back(F.Entry);
      }

    // Only a resolved internal call reads a lifetime summary. auditFunction
    // still examines every body, including entries with no callers.
    if (Callers.empty())
      return;
    for (const MedFunc &F : *In.MedFuncs) {
      SummaryStateUnits += F.Params.size() * 5;
      if (!Callers.contains(F.Entry))
        continue;
      Functions[F.Entry] = &F;
      Work.push_back(F.Entry);
      Queued.insert(F.Entry);
    }

    // Each summary has one return fact plus a finite set of per-parameter
    // lifetime facts.  The input-scaled cap is only a termination guard for a
    // malformed or unexpectedly non-monotone summary cycle; exhausting it is
    // reported as UNKNOWN rather than publishing a partial fixed point.
    const size_t MaxChanges =
        std::max<size_t>(::neverd::limits::safety::
                             kAllocLifetimeBuildSummariesMaxChangesMaxArgument1,
                         SummaryStateUnits * 8 + 1);
    size_t Changes = 0;

    while (!Work.empty()) {
      const va_t Entry = Work.front();
      Work.pop_front();
      Queued.erase(Entry);
      Summary S = summarize(*Functions.find(Entry)->second);
      auto It = Summaries.find(Entry);
      if (It != Summaries.end() && sameSummary(It->second, S))
        continue;
      Summaries[Entry] = std::move(S);
      if (++Changes > MaxChanges) {
        SummaryFixpointComplete = false;
        break;
      }

      for (va_t Caller : Callers.find(Entry)->second)
        if (Functions.contains(Caller) && Queued.insert(Caller).second)
          Work.push_back(Caller);
    }
  }

  bool isEventSite(int BlockId, int OpIdx,
                   const std::vector<FreeEvent> &Events) const {
    for (const FreeEvent &Event : Events)
      if (Event.BlockId == BlockId && Event.OpIdx == OpIdx)
        return true;
    return false;
  }

  bool reachesExitWithoutEvent(const MedFunc &F, int StartBlock, int StartOp,
                               const std::vector<FreeEvent> &Events,
                               bool *ReachedEvent = nullptr,
                               bool FollowExceptional = true) const {
    llvm::DenseSet<ValueKey> SeenPts;
    llvm::DenseSet<int> ExpandedExceptional;
    std::deque<std::pair<int, int>> Work;
    auto enqueue = [&](int B, int O) {
      if (SeenPts.insert(ValueKey{0, B, O}).second)
        Work.emplace_back(B, O);
    };
    enqueue(StartBlock, StartOp + 1);
    while (!Work.empty()) {
      auto [BlkId, OpIdx] = Work.front();
      Work.pop_front();
      const MedBlock *Blk = nullptr;
      for (const MedBlock &B : F.Blocks)
        if (B.Id == BlkId) {
          Blk = &B;
          break;
        }
      if (!Blk)
        return true;
      if (FollowExceptional && ExpandedExceptional.insert(BlkId).second)
        for (const ExceptionalEdge &Edge : Blk->ExceptionalSuccs) {
          if (Edge.BlockId < 0)
            return true;
          enqueue(Edge.BlockId, 0);
        }
      if (isEventSite(BlkId, OpIdx, Events)) {
        if (ReachedEvent)
          *ReachedEvent = true;
        continue;
      }
      if (OpIdx >= static_cast<int>(Blk->Ops.size())) {
        if (Blk->Succs.empty())
          return true;
        for (int S : Blk->Succs)
          enqueue(S, 0);
        continue;
      }
      if (Blk->Ops[OpIdx].Opcode == NdOp::RETURN)
        return true;
      enqueue(BlkId, OpIdx + 1);
    }
    return false;
  }

  bool eventsCoverEveryExit(const MedFunc &F,
                            const std::vector<FreeEvent> &Events) const {
    if (F.Blocks.empty() || Events.empty())
      return false;
    int EntryBlock = F.Blocks.front().Id;
    for (const MedBlock &B : F.Blocks)
      if (B.isFunctionEntry(F.Entry)) {
        EntryBlock = B.Id;
        break;
      }
    bool ReachedEvent = false;
    const bool HasUncoveredExit =
        reachesExitWithoutEvent(F, EntryBlock, -1, Events, &ReachedEvent);
    return ReachedEvent && !HasUncoveredExit;
  }

  bool
  reachesAnyEventWithoutBlocker(const MedFunc &F, int StartBlock, int StartOp,
                                const std::vector<FreeEvent> &Targets,
                                const std::vector<FreeEvent> &Blockers,
                                bool FollowExceptional = true,
                                bool *TraversalIncomplete = nullptr) const {
    if (Targets.empty())
      return false;
    llvm::DenseSet<ValueKey> SeenPts;
    llvm::DenseSet<int> ExpandedExceptional;
    std::deque<std::pair<int, int>> Work;
    auto enqueue = [&](int BlockId, int OpIdx) {
      if (SeenPts.insert(ValueKey{0, BlockId, OpIdx}).second)
        Work.emplace_back(BlockId, OpIdx);
    };
    enqueue(StartBlock, StartOp + 1);
    bool ReachedTarget = false;
    while (!Work.empty()) {
      const auto [BlockId, OpIdx] = Work.front();
      Work.pop_front();
      const MedBlock *Block = nullptr;
      for (const MedBlock &Candidate : F.Blocks)
        if (Candidate.Id == BlockId) {
          Block = &Candidate;
          break;
        }
      if (!Block) {
        if (TraversalIncomplete)
          *TraversalIncomplete = true;
        continue;
      }
      if (FollowExceptional && ExpandedExceptional.insert(BlockId).second)
        for (const ExceptionalEdge &Edge : Block->ExceptionalSuccs) {
          if (Edge.BlockId >= 0)
            enqueue(Edge.BlockId, 0);
          else if (TraversalIncomplete)
            *TraversalIncomplete = true;
        }
      if (isEventSite(BlockId, OpIdx, Blockers))
        continue;
      if (isEventSite(BlockId, OpIdx, Targets)) {
        ReachedTarget = true;
        if (!TraversalIncomplete)
          return true;
        continue;
      }
      if (OpIdx >= static_cast<int>(Block->Ops.size())) {
        if (Block->Succs.empty() && TraversalIncomplete)
          *TraversalIncomplete = true;
        for (int Succ : Block->Succs)
          enqueue(Succ, 0);
        continue;
      }
      if (Block->Ops[OpIdx].Opcode != NdOp::RETURN)
        enqueue(BlockId, OpIdx + 1);
    }
    return ReachedTarget;
  }

  bool shouldReportLeak(const MedFunc &F, const MedCallInfo &Alloc,
                        const std::vector<FreeEvent> &Frees,
                        bool FollowExceptional = true) const {
    return reachesExitWithoutEvent(F, Alloc.BlockId, Alloc.OpIdx, Frees,
                                   nullptr, FollowExceptional);
  }

  bool hasUnresolvedLifecycleCall(const MedFunc &F, const CFG &G,
                                  const MedCallInfo &Alloc) const {
    for (const MedCallInfo &CI : F.CallInfos) {
      if (!G.after(Alloc.BlockId, Alloc.OpIdx, CI.BlockId, CI.OpIdx))
        continue;
      if (const SinkEntry *E = catalogSink(CI))
        if (E->Kind == SinkKind::Realloc &&
            (E->HandleArg < 0 ||
             E->HandleArg >= static_cast<int>(CI.Args.size()) ||
             !argumentHasPointerWidth(CI, E->HandleArg)))
          return true;
      for (int FreeArg : freeArgsOf(CI))
        if (FreeArg < 0 || FreeArg >= static_cast<int>(CI.Args.size()) ||
            !releaseArgumentHasPointerWidth(CI, FreeArg))
          return true;
      if (CI.Args.empty() && catalogSink(CI) == nullptr && !internalCallee(CI))
        return true;
    }
    return false;
  }

  unsigned summarizedCallsOnPath(
      const MedFunc &F, const LowFunc &LF, const symbolic::SymPath &Path,
      symbolic::SymContext &Ctx,
      llvm::SmallVectorImpl<uint32_t> &AllowedFreshVars) const {
    unsigned Count = 0;
    size_t CallResultIndex = 0;
    for (const symbolic::SymExecutedOp &Executed : Path.ExecutedOps) {
      const LowBlock *Block = nullptr;
      for (const LowBlock &Candidate : LF.Blocks)
        if (Candidate.Id == Executed.BlockId) {
          Block = &Candidate;
          break;
        }
      if (!Block || Executed.OpIndex >= Block->Ops.size())
        continue;
      const LowOp &Op = Block->Ops[Executed.OpIndex];
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      const symbolic::SymCallResult *ExecutedResult = nullptr;
      if (CallResultIndex < Path.CallResults.size()) {
        const symbolic::SymCallResult &Candidate =
            Path.CallResults[CallResultIndex];
        if (Candidate.BlockId == Executed.BlockId &&
            Candidate.OpIndex == Executed.OpIndex &&
            Candidate.CallVA == Executed.VA) {
          ExecutedResult = &Candidate;
          ++CallResultIndex;
        }
      }
      const MedCallInfo *Call = nullptr;
      for (const MedCallInfo &CI : F.CallInfos)
        if (const MedOp *Med = opAt(F, CI.BlockId, CI.OpIdx);
            Med && Executed.Seq >= 0 && Med->Addr == Executed.VA &&
            Med->OriginSeq == Executed.Seq && Med->Opcode == Executed.Opcode) {
          Call = &CI;
          break;
        }
      if (!Call)
        continue;
      const CallEffects Effects = resolveCallEffects(In, Cat, *Call);
      if (Effects) {
        ++Count;
        const SourceEntry *Source = Cat.matchSource(callName(*Call));
        // A return-only source explicitly models its result as external input.
        // Output sources summarize memory effects, not their scalar return.
        if (ExecutedResult && ExecutedResult->Value.isValid() && Source &&
            Source->OutArg < 0 && Source->returnCarriesInput() &&
            Effects.has(CallEffectCapability::Return) &&
            Effects.has(CallEffectCapability::Taint))
          Ctx.collectVars(ExecutedResult->Value, AllowedFreshVars);
      }
    }
    return Count;
  }

  bool corroborate(Finding &Fn) {
    const bool ConfirmUnsafe = Fn.TheVerdict == Verdict::Unsafe;
    const bool FilterUnknownLeakPath =
        Fn.TheVerdict == Verdict::Unknown && Fn.RequireReturnedPath &&
        Fn.RequireNonNullCallVA != 0 && !Fn.RequiredPathEvents.empty();
    if (!ConfirmUnsafe && !FilterUnknownLeakPath)
      return true;
    const LowFunc *LF = LowByEntry.lookup(Fn.FuncEntry);
    auto failClosed = [&](llvm::StringRef Reason, bool Budget = false) {
      if (ConfirmUnsafe) {
        Fn.TheVerdict = Verdict::Unknown;
        Fn.TheConfidence = Confidence::Low;
        Fn.Detail = "symbolic corroboration did not establish the candidate";
      }
      Fn.BudgetHit = Budget;
      Fn.Corroboration = Reason.str();
    };
    if (!LF || LF->Blocks.empty()) {
      failClosed("no LowIR path was available for corroboration");
      return true;
    }
    if (!LF->hasCompleteInstructionLift()) {
      failClosed("the containing function was not lifted completely");
      return true;
    }
    symbolic::SymContext Ctx;
    symbolic::ExploreOptions Opts;
    Opts.MaxPaths = Budgets.MaxPaths
                        ? Budgets.MaxPaths
                        : ::neverd::limits::safety::kDefaultExplorationPaths;
    Opts.MaxSteps = Budgets.MaxSteps
                        ? Budgets.MaxSteps
                        : ::neverd::limits::safety::kDefaultExplorationSteps;
    Opts.MaxLoopIterations =
        Budgets.MaxLoop
            ? Budgets.MaxLoop
            : ::neverd::limits::safety::kDefaultExplorationLoopVisits;
    if (In.Img) {
      const TargetRegInfo &TRI = getTargetRegInfo(In.Img->Arch);
      if (isMIPSN32(In.Img->Arch)) {
        Opts.WordCheckTarget = In.Img->Arch;
        Opts.ByteOrder = archLittleEndian(In.Img->Arch)
                             ? llvm::endianness::little
                             : llvm::endianness::big;
      }
      const uint16_t Bytes = TRI.PointerSize ? TRI.PointerSize : 8;
      for (const TargetRegisterRange &R :
           TRI.callPreservedRanges(In.Img->abiFormat())) {
        // The prologue and epilogue test the full n32 stack register. The
        // high word of a preserved SP does not become a fresh call result.
        const uint16_t Preserved = Opts.WordCheckTarget != Arch::Unknown &&
                                           R.Offset == TRI.StackPointer
                                       ? TRI.addressRegisterBytes()
                                       : R.Bytes;
        Opts.CallPreservedRegisters.push_back({R.Offset, Preserved});
      }
      Opts.TrackedCallResultRegister =
          symbolic::SymRegisterRange{TRI.IntReturnReg, Bytes};
    }
    symbolic::SymExploration Ex =
        symbolic::explorePathsDetailed(Ctx, *LF, Opts);
    const auto MissingSequence = [](llvm::ArrayRef<FindingEvent> Events) {
      return std::any_of(
          Events.begin(), Events.end(),
          [](const FindingEvent &Event) { return Event.Seq < 0; });
    };
    if (MissingSequence(Fn.RequiredPathEvents) ||
        MissingSequence(Fn.ForbiddenPathEvents)) {
      failClosed("candidate event lacks exact LowIR provenance");
      return true;
    }
    const MedFunc *Med = In.findMedFunc(Fn.FuncEntry);
    bool SawUnmodelled = false;
    bool SolverUnknown = false;
    for (const symbolic::SymPath &P : Ex.Paths) {
      if (Fn.RequireReturnedPath &&
          P.Outcome != symbolic::PathOutcome::Returned)
        continue;
      EventCursor Cursor;
      if (!containsEventsInOrder(P, Fn.RequiredPathEvents, Cursor))
        continue;
      if (containsForbiddenAfter(P, Fn.ForbiddenPathEvents, Cursor))
        continue;
      llvm::SmallVector<uint32_t, 8> AllowedFreshVars;
      const unsigned SummarizedCalls =
          Med ? summarizedCallsOnPath(*Med, *LF, P, Ctx, AllowedFreshVars) : 0;
      if (P.OpaqueOps != 0 || P.CallHavocs > SummarizedCalls) {
        SawUnmodelled = true;
        continue;
      }
      symbolic::SymRef Pred = P.predicate(Ctx);
      if (Fn.RequireNonNullCallVA) {
        symbolic::SymRef CallResult;
        unsigned Matches = 0;
        for (const symbolic::SymCallResult &Result : P.CallResults)
          if (Result.CallVA == Fn.RequireNonNullCallVA) {
            CallResult = Result.Value;
            ++Matches;
          }
        if (Matches != 1 || !CallResult.isValid()) {
          SawUnmodelled = true;
          continue;
        }
        if (In.Img && isMIPSN32(In.Img->Arch) && Ctx.width(CallResult) == 64) {
          // An n32 allocator returns the sign extension of a C pointer.
          // Unconstrained high bits must not turn a null pointer into a leak.
          const symbolic::SymRef Pointer = Ctx.mkExtract(CallResult, 0, 32);
          symbolic::SymRef Valid[] = {
              Pred, Ctx.mkEq(CallResult, Ctx.mkSExt(Pointer, 64))};
          Pred = Ctx.mkAnd(Valid);
        }
        symbolic::SymRef NonNull =
            Ctx.mkNe(CallResult, Ctx.mkZero(Ctx.width(CallResult)));
        symbolic::SymRef Parts[] = {Pred, NonNull};
        Pred = Ctx.mkAnd(Parts);
        Ctx.collectVars(CallResult, AllowedFreshVars);
      }
      llvm::DenseSet<uint32_t> AllowedFresh;
      for (uint32_t Id : AllowedFreshVars)
        AllowedFresh.insert(Id);
      llvm::SmallVector<uint32_t, 16> PredicateVars;
      Ctx.collectVars(Pred, PredicateVars);
      const bool DependsOnHavoc = std::any_of(
          PredicateVars.begin(), PredicateVars.end(), [&](uint32_t Id) {
            return Ctx.varInfo(Id).Fresh && !AllowedFresh.contains(Id);
          });
      if (DependsOnHavoc) {
        SawUnmodelled = true;
        continue;
      }
      solver::SolverOptions SolverOpts;
      SolverOpts.Sat.MaxConflicts = Budgets.SolverConflicts
                                        ? Budgets.SolverConflicts
                                        : kDefaultSafetySolverConflicts;
      const solver::SatResult Sat =
          solver::checkSat(Ctx, Pred, nullptr, SolverOpts);
      if (Sat == solver::SatResult::Unsat)
        continue;
      if (Sat != solver::SatResult::Sat) {
        SolverUnknown = true;
        continue;
      }
      if (ConfirmUnsafe)
        Fn.TheConfidence = Confidence::High;
      Fn.Corroboration =
          ConfirmUnsafe
              ? "candidate event sequence is feasible on a symbolic path"
              : "a necessary unresolved-lifetime path is feasible";
      if (!Ctx.isConstOnes(Pred))
        Fn.Constraints = Ctx.toString(Pred);
      return true;
    }
    if (SawUnmodelled)
      failClosed("a candidate path contained an unmodelled operation");
    else if (SolverUnknown)
      failClosed("the solver could not establish candidate feasibility", true);
    else if (!Ex.Complete)
      failClosed("symbolic exploration ended before all candidate paths", true);
    else
      return false;
    return true;
  }

  Finding baseFinding(const MedFunc &F, VulnClass Class, va_t VA,
                      const std::string &Name, va_t CalleeAddr,
                      bool IsIndirect) const {
    Finding Fn;
    Fn.Origin = Track::Audit;
    Fn.Class = Class;
    Fn.TheVerdict = Verdict::Unsafe;
    Fn.Function = F.Name;
    Fn.FuncEntry = F.Entry;
    Fn.Name = Name;
    if (const SinkEntry *Entry = Cat.matchSink(Name))
      Fn.Sink = Entry->Name;
    else
      Fn.Sink = SinkCatalog::normalize(Name);
    Fn.CallVA = VA;
    Fn.Source = classifyNameSource(In, CalleeAddr, Name, IsIndirect);
    if (In.Dbg)
      if (auto Loc = In.Dbg->sourceLocation(VA); Loc && !Loc->File.empty())
        Fn.SourceLoc = Loc->File + ":" + std::to_string(Loc->Line);
    return Fn;
  }

  void auditFunction(const MedFunc &F, std::vector<Finding> &Out) {
    CFG G(F);
    MemModel Mem(F, In);

    for (const MedCallInfo &CI : F.CallInfos) {
      const SinkEntry *Entry = matchedCatalogSink(CI);
      if (!Entry)
        continue;
      const bool DebugConflict = debugSinkSummaryConflicts(In, CI, *Entry);
      const bool MissingEffects =
          !DebugConflict && !internalCallee(CI) &&
          !resolveCallEffects(In, Cat, CI).supports(*Entry);
      if (DebugConflict || MissingEffects) {
        Finding Fn = baseFinding(F, Entry->Class, callVA(F, CI), callName(CI),
                                 CI.TargetAddr, CI.IsIndirect);
        Fn.TheVerdict = Verdict::Unknown;
        Fn.TheConfidence = Confidence::Low;
        if (Entry->Kind == SinkKind::Copy || Entry->Kind == SinkKind::Format) {
          Fn.SharedCheck =
              CatalogCheck{DebugConflict ? CatalogRequirement::DebugSignature
                                         : CatalogRequirement::CallEffects,
                           Entry->decidingArg()};
          Fn.Kind = Entry->Kind;
          Fn.BlockId = CI.BlockId;
          Fn.OpIdx = CI.OpIdx;
          if (const MedOp *Op = opAt(F, CI.BlockId, CI.OpIdx))
            Fn.OriginSeq = Op->OriginSeq;
        }
        Fn.Detail = DebugConflict
                        ? "debug function signature conflicts with sink summary"
                        : "no exact external-call effect summary applies";
        Out.push_back(std::move(Fn));
      }
    }

    if (DirectReads)
      auditUninitializedStackReads(F, Mem, Out);

    std::optional<ReturnContract> Contract;
    for (size_t I = 0; I < F.CallInfos.size(); ++I) {
      const MedCallInfo &CI = F.CallInfos[I];
      const HeapReturnState Allocation = allocationState(CI);
      if (Allocation == HeapReturnState::No)
        continue;
      const auto emitAllocationFinding = [&](Finding Fn) {
        if (Allocation == HeapReturnState::May) {
          if (Fn.TheVerdict != Verdict::Unknown) {
            Fn.TheVerdict = Verdict::Unknown;
            Fn.TheConfidence = Confidence::Low;
          }
          Fn.Detail = "callee may return heap ownership; " + Fn.Detail;
        }
        Out.push_back(std::move(Fn));
      };
      if (const SinkEntry *E = catalogSink(CI);
          E && E->Kind == SinkKind::Alloc && E->HandleArg >= 0) {
        Finding Fn = baseFinding(F, VulnClass::HeapLeak, callVA(F, CI),
                                 callName(CI), CI.TargetAddr, CI.IsIndirect);
        Fn.TheVerdict = Verdict::Unknown;
        Fn.TheConfidence = Confidence::Low;
        Fn.Detail = "allocation output handle was not recovered";
        emitAllocationFinding(std::move(Fn));
        continue;
      }
      const MedOp *AllocOp = opAt(F, CI.BlockId, CI.OpIdx);
      if (!AllocOp || AllocOp->Output.isConst() || AllocOp->Output.Size == 0) {
        Finding Fn = baseFinding(F, VulnClass::HeapLeak, callVA(F, CI),
                                 callName(CI), CI.TargetAddr, CI.IsIndirect);
        Fn.TheVerdict = Verdict::Unknown;
        Fn.TheConfidence = Confidence::Low;
        Fn.Detail = "allocation result was not recovered";
        emitAllocationFinding(std::move(Fn));
        continue;
      }
      if (!pointerReturnCarrier(AllocOp->Output)) {
        Finding Fn = baseFinding(F, VulnClass::HeapLeak, callVA(F, CI),
                                 callName(CI), CI.TargetAddr, CI.IsIndirect);
        Fn.TheVerdict = Verdict::Unknown;
        Fn.TheConfidence = Confidence::Low;
        Fn.Detail = "allocation result has incompatible target pointer width";
        emitAllocationFinding(std::move(Fn));
        continue;
      }

      auto [Alias, MustAlias] = Mem.pointerAliases(AllocOp->Output);
      const va_t AllocVA = callVA(F, CI);
      const std::vector<FreeEvent> AllocationSite = {
          {CI.BlockId, CI.OpIdx, AllocVA, CI.TargetAddr, callName(CI),
           CI.IsIndirect}};

      std::vector<FreeEvent> Frees;
      std::vector<FreeEvent> FallibleFrees;
      bool HasPotentialFree = false;
      for (const MedCallInfo &FC : F.CallInfos) {
        for (int FA : freeArgsOf(FC)) {
          if (FA < 0 || FA >= static_cast<int>(FC.Args.size()))
            continue;
          if (!releaseArgumentHasPointerWidth(FC, FA)) {
            HasPotentialFree = true;
            continue;
          }
          const ValueKey ArgKey = keyOf(FC.Args[FA]);
          if (MustAlias.count(ArgKey)) {
            FreeEvent Event{FC.BlockId,    FC.OpIdx,     callVA(F, FC),
                            FC.TargetAddr, callName(FC), FC.IsIndirect};
            if (freeArgMayFail(FC, FA)) {
              FallibleFrees.push_back(std::move(Event));
              HasPotentialFree = true;
            } else {
              Frees.push_back(std::move(Event));
            }
            break;
          }
          HasPotentialFree |= Alias.count(ArgKey) != 0;
        }
      }

      if (!Contract)
        Contract = returnContract(F);
      const EscapeState Escape =
          escapes(F, Mem, Alias, MustAlias, CI, *Contract);
      const bool UnresolvedLifecycle =
          HasPotentialFree || hasUnresolvedLifecycleCall(F, G, CI);

      bool ReportedDouble = false;
      for (size_t A = 0; A < Frees.size() && !ReportedDouble; ++A)
        for (size_t B = 0; B < Frees.size(); ++B) {
          const std::vector<FreeEvent> Target = {Frees[B]};
          const bool NormalPath = reachesAnyEventWithoutBlocker(
              F, Frees[A].BlockId, Frees[A].OpIdx, Target, AllocationSite,
              /*FollowExceptional=*/false);
          const bool ExceptionalPath =
              !NormalPath &&
              reachesAnyEventWithoutBlocker(F, Frees[A].BlockId, Frees[A].OpIdx,
                                            Target, AllocationSite,
                                            /*FollowExceptional=*/true);
          if (NormalPath || ExceptionalPath) {
            Finding Fn = baseFinding(F, VulnClass::DoubleFree, Frees[B].VA,
                                     Frees[B].Name, Frees[B].TargetAddr,
                                     Frees[B].IsIndirect);
            if (ExceptionalPath) {
              Fn.TheVerdict = Verdict::Unknown;
              Fn.TheConfidence = Confidence::Low;
              Fn.Detail = "a second release is reachable only through "
                          "exceptional control flow";
            } else {
              Fn.TheConfidence = Confidence::High;
              Fn.Detail = "handle released twice on a path";
              Fn.RequiredPathEvents = {
                  findingEvent(F, CI.BlockId, CI.OpIdx, callVA(F, CI)),
                  findingEvent(F, Frees[A].BlockId, Frees[A].OpIdx,
                               Frees[A].VA),
                  findingEvent(F, Frees[B].BlockId, Frees[B].OpIdx,
                               Frees[B].VA),
              };
              Fn.RequireNonNullCallVA = AllocVA;
            }
            emitAllocationFinding(std::move(Fn));
            ReportedDouble = true;
            break;
          }
        }

      if (!ReportedDouble && !FallibleFrees.empty()) {
        struct ReleaseRef {
          const FreeEvent *Event = nullptr;
          bool MayFail = false;
        };
        std::vector<ReleaseRef> Releases;
        Releases.reserve(Frees.size() + FallibleFrees.size());
        for (const FreeEvent &Fr : Frees)
          Releases.push_back({&Fr, false});
        for (const FreeEvent &Fr : FallibleFrees)
          Releases.push_back({&Fr, true});
        for (const ReleaseRef &First : Releases) {
          if (ReportedDouble)
            break;
          for (const ReleaseRef &Second : Releases) {
            if (!First.MayFail && !Second.MayFail)
              continue;
            const std::vector<FreeEvent> Target = {*Second.Event};
            if (!reachesAnyEventWithoutBlocker(
                    F, First.Event->BlockId, First.Event->OpIdx, Target,
                    AllocationSite, /*FollowExceptional=*/true))
              continue;
            Finding Fn = baseFinding(
                F, VulnClass::DoubleFree, Second.Event->VA, Second.Event->Name,
                Second.Event->TargetAddr, Second.Event->IsIndirect);
            Fn.TheVerdict = Verdict::Unknown;
            Fn.TheConfidence = Confidence::Low;
            Fn.Detail = "a conditional release may have occurred before a "
                        "later release";
            emitAllocationFinding(std::move(Fn));
            ReportedDouble = true;
            break;
          }
        }
      }

      CollectedUses Uses = collectUses(F, Alias, MustAlias, Frees);
      bool ReportedUAF = false;
      for (const FreeEvent &Fr : Frees) {
        if (ReportedUAF)
          break;
        for (const UseEvent &U : Uses.Definite) {
          const std::vector<FreeEvent> Target = {{U.BlockId, U.OpIdx}};
          const bool NormalPath = reachesAnyEventWithoutBlocker(
              F, Fr.BlockId, Fr.OpIdx, Target, AllocationSite,
              /*FollowExceptional=*/false);
          const bool ExceptionalPath =
              !NormalPath &&
              reachesAnyEventWithoutBlocker(F, Fr.BlockId, Fr.OpIdx, Target,
                                            AllocationSite,
                                            /*FollowExceptional=*/true);
          if (NormalPath || ExceptionalPath) {
            Finding Fn = baseFinding(F, VulnClass::UseAfterFree, U.VA, Fr.Name,
                                     Fr.TargetAddr, Fr.IsIndirect);
            if (ExceptionalPath) {
              Fn.TheVerdict = Verdict::Unknown;
              Fn.TheConfidence = Confidence::Low;
              Fn.Detail = "a post-release use is reachable only through "
                          "exceptional control flow";
            } else {
              Fn.TheConfidence = Confidence::High;
              Fn.Detail = "handle used after it was released";
              Fn.RequiredPathEvents = {
                  findingEvent(F, CI.BlockId, CI.OpIdx, callVA(F, CI)),
                  findingEvent(F, Fr.BlockId, Fr.OpIdx, Fr.VA),
                  findingEvent(F, U.BlockId, U.OpIdx, U.VA),
              };
              Fn.RequireNonNullCallVA = AllocVA;
            }
            emitAllocationFinding(std::move(Fn));
            ReportedUAF = true;
            break;
          }
        }
      }
      if (!ReportedUAF)
        for (const FreeEvent &Fr : Frees) {
          bool ReportedPossibleUAF = false;
          for (const UseEvent &U : Uses.Possible) {
            const std::vector<FreeEvent> Target = {{U.BlockId, U.OpIdx}};
            if (!reachesAnyEventWithoutBlocker(F, Fr.BlockId, Fr.OpIdx, Target,
                                               AllocationSite,
                                               /*FollowExceptional=*/true))
              continue;
            Finding Fn = baseFinding(F, VulnClass::UseAfterFree, U.VA, U.Name,
                                     U.TargetAddr, U.IsIndirect);
            Fn.TheVerdict = Verdict::Unknown;
            Fn.TheConfidence = Confidence::Low;
            Fn.Detail =
                U.Name == "memory_access"
                    ? "a derived address may access a handle after it "
                      "was released"
                    : "callee may access a handle after it was released";
            emitAllocationFinding(std::move(Fn));
            ReportedPossibleUAF = true;
            break;
          }
          if (ReportedPossibleUAF)
            break;
        }

      if (!ReportedUAF)
        for (const FreeEvent &Fr : FallibleFrees) {
          bool Found = false;
          auto reportPossibleUse = [&](const UseEvent &U) {
            const std::vector<FreeEvent> Target = {{U.BlockId, U.OpIdx}};
            if (!reachesAnyEventWithoutBlocker(F, Fr.BlockId, Fr.OpIdx, Target,
                                               AllocationSite,
                                               /*FollowExceptional=*/true))
              return false;
            Finding Fn = baseFinding(F, VulnClass::UseAfterFree, U.VA, Fr.Name,
                                     Fr.TargetAddr, Fr.IsIndirect);
            Fn.TheVerdict = Verdict::Unknown;
            Fn.TheConfidence = Confidence::Low;
            Fn.Detail = "a conditional release may have occurred before this "
                        "handle use";
            emitAllocationFinding(std::move(Fn));
            return true;
          };
          for (const UseEvent &U : Uses.Definite)
            if ((Found = reportPossibleUse(U)))
              break;
          if (!Found)
            for (const UseEvent &U : Uses.Possible)
              if ((Found = reportPossibleUse(U)))
                break;
          if (Found) {
            ReportedUAF = true;
            break;
          }
        }

      const bool MayLeakOnNormalPath =
          shouldReportLeak(F, CI, Frees, /*FollowExceptional=*/false);
      const bool MayLeakOnlyOnExceptionalPath =
          !MayLeakOnNormalPath &&
          shouldReportLeak(F, CI, Frees, /*FollowExceptional=*/true);
      const bool MayLeak = MayLeakOnNormalPath || MayLeakOnlyOnExceptionalPath;
      if (MayLeak && (Escape == EscapeState::Unknown || UnresolvedLifecycle)) {
        Finding Fn = baseFinding(F, VulnClass::HeapLeak, callVA(F, CI),
                                 callName(CI), CI.TargetAddr, CI.IsIndirect);
        Fn.TheVerdict = Verdict::Unknown;
        Fn.TheConfidence = Confidence::Low;
        Fn.Detail =
            UnresolvedLifecycle
                ? (!FallibleFrees.empty()
                       ? "heap lifetime depends on a conditional release"
                       : "heap lifetime depends on a call with unrecovered "
                         "arguments")
                : "heap handle may escape without an authenticated return or "
                  "retention contract";
        if (MayLeakOnNormalPath) {
          Fn.RequiredPathEvents = {
              findingEvent(F, CI.BlockId, CI.OpIdx, callVA(F, CI))};
          for (const FreeEvent &Fr : Frees)
            Fn.ForbiddenPathEvents.push_back(
                findingEvent(F, Fr.BlockId, Fr.OpIdx, Fr.VA));
          Fn.RequireReturnedPath = true;
          Fn.RequireNonNullCallVA = AllocVA;
        }
        emitAllocationFinding(std::move(Fn));
      } else if (MayLeak && Escape == EscapeState::No) {
        Finding Fn = baseFinding(F, VulnClass::HeapLeak, callVA(F, CI),
                                 callName(CI), CI.TargetAddr, CI.IsIndirect);
        if (MayLeakOnlyOnExceptionalPath) {
          Fn.TheVerdict = Verdict::Unknown;
          Fn.TheConfidence = Confidence::Low;
          Fn.Detail = "an unreleased allocation is reachable only through "
                      "exceptional control flow";
        } else {
          Fn.TheConfidence = Confidence::Medium;
          Fn.Detail = "allocation neither released nor escaped on every path";
          Fn.RequiredPathEvents = {
              findingEvent(F, CI.BlockId, CI.OpIdx, callVA(F, CI))};
          for (const FreeEvent &Fr : Frees)
            Fn.ForbiddenPathEvents.push_back(
                findingEvent(F, Fr.BlockId, Fr.OpIdx, Fr.VA));
          Fn.RequireReturnedPath = true;
          Fn.RequireNonNullCallVA = AllocVA;
        }
        emitAllocationFinding(std::move(Fn));
      }
    }
  }

  // A completed ordinary store of literal bytes initializes a following
  // ordinary load on the same path. Keep this write proof separate from
  // reaching-value recovery, which needs the exact value and width.
  bool precedingStoreInitializes(const MedOp &Store, const MedOp &Load,
                                 const MedVar &Addr,
                                 std::optional<int64_t> ReadOffset,
                                 const MemModel &Mem) const {
    if (Store.Opcode != NdOp::STORE || Load.Opcode != NdOp::LOAD ||
        Store.MemoryOrdering != NdMemoryOrdering::None ||
        Load.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    const MedVar *Value = detail::storedValue(Store);
    const MedVar *Dest = detail::memoryAddress(Store);
    // Address provenance describes how to interpret a constant. Its stored
    // bytes are defined even when the lifter has not classified their use.
    if (!Value || !Value->isConst() || Value->Size > sizeof(Value->ConstVal) ||
        Value->Size < Load.Output.Size || !Dest || Dest->Size != Addr.Size)
      return false;
    if (ReadOffset) {
      const auto Written = Mem.stackOffsetThroughReloads(*Dest);
      return Written && *Written <= *ReadOffset &&
             uint64_t(*ReadOffset) - uint64_t(*Written) <=
                 unsigned(Value->Size - Load.Output.Size);
    }
    return !Mem.AmbiguousDefs.count(keyOf(Addr)) &&
           detail::sameReadValue(Addr, *Dest);
  }

  std::optional<MedVar>
  indexedReturnValue(const MedFunc &F, const MemModel &Mem,
                     const IndexedReadBlock &Proof,
                     const ReturnContract &Contract) const {
    const MedBlock &B = Proof.Block;
    const MedOp &Ret = B.Ops.back();
    if (!In.Img || !B.Succs.empty() || !B.ExceptionalSuccs.empty() ||
        F.ReturnsNoValue || !F.MultiReturn.empty() ||
        Ret.Opcode != NdOp::RETURN || Ret.NumInputs != 1) {
      return std::nullopt;
    }
    if (Contract.Conflicting || Contract.hasNoValue() ||
        Contract.Kind == AuthenticatedReturnKind::FloatingPoint ||
        Contract.Kind == AuthenticatedReturnKind::Aggregate) {
      return std::nullopt;
    }
    const int ReturnIdx = static_cast<int>(B.Ops.size()) - 1;
    MedVar Value;
    if (hasExplicitIntegerReturnValue(Ret, In.Img->Arch, 1)) {
      Value = Ret.Inputs[0];
    } else {
      // A link-register RETURN names its control target. Recover the same
      // primary data carrier used by allocation-return analysis.
      const auto &TRI = getTargetRegInfo(In.Img->Arch);
      const auto Carriers = abiReturnCarriers(F, B, ReturnIdx, Mem, Contract,
                                              /*SameBlockOnly=*/true);
      if (TRI.ReturnOperandIsValue || Carriers.HasPotentialCarrier ||
          Carriers.HasPathWithoutCarrier || Carriers.Values.size() != 1 ||
          !pointerReturnCarrier(Carriers.Values.front())) {
        return std::nullopt;
      }
      Value = Carriers.Values.front();
      int Before = ReturnIdx;
      const MedOp *Def = Proof.definition(Value, Before);
      if (!Def || (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
                   detail::sameReadValue(Def->Inputs[0], Value))) {
        return std::nullopt;
      }
    }
    return Value;
  }

  void finishIndexedReads(const MedFunc &F, const MemModel &Mem,
                          const IndexedReadBlock &Proof,
                          llvm::ArrayRef<int> Written,
                          const IndexedEffects &Effects) const {
    if (Written.empty())
      return;
    IndexedReadOutput &Result = DirectReads->Indexed;
    const MedBlock &B = Proof.Block;
    const ReturnContract Contract = returnContract(F);
    const auto Carrier = indexedReturnValue(F, Mem, Proof, Contract);
    if (!Carrier) {
      Result.OutputUnknown += Written.size();
      return;
    }
    const int ReturnIdx = static_cast<int>(B.Ops.size()) - 1;
    const MedVar Value = *Carrier;
    const uint16_t Width =
        Contract.Size ? std::min(Contract.Size, Value.Size) : Value.Size;
    const MedOp *Returned = Proof.loadOrigin(Value, ReturnIdx, Width);
    const MedOp *Stored = nullptr, *Replaced = nullptr;
    const int LastStore = Effects.lastStore();
    if (LastStore >= 0 &&
        (Contract.Kind == AuthenticatedReturnKind::Unknown ||
         Contract.isPointerKind()) &&
        (valueHasPointerWidth(Value) ||
         (N32UserAddresses && pointerReturnCarrier(Value))) &&
        (Width == Value.Size ||
         (N32UserAddresses && Width == detail::targetPointerBytes(In.Img)))) {
      const MedOp &Store = B.Ops[LastStore];
      const MedVar *Dest = detail::memoryAddress(Store);
      const MedVar *Bytes = detail::storedValue(Store);
      if (Bytes && Dest &&
          Proof.sameReturnedAddress(*Dest, LastStore, Value, ReturnIdx)) {
        Stored = Proof.loadOrigin(*Bytes, LastStore, Bytes->Size);
        if (Bytes->isConst() && Bytes->Size <= sizeof(Bytes->ConstVal) &&
            Effects.Previous > Effects.Barrier) {
          const MedOp &Prior = B.Ops[Effects.Previous];
          const MedVar *PriorDest = detail::memoryAddress(Prior);
          const MedVar *PriorValue = detail::storedValue(Prior);
          if (PriorDest && PriorValue && PriorValue->Size <= Bytes->Size &&
              Proof.sameAddress(*PriorDest, Effects.Previous, *Dest, LastStore))
            Replaced = Proof.loadOrigin(*PriorValue, Effects.Previous,
                                        PriorValue->Size);
        }
      }
    }
    const auto PointerBase =
        Replaced ? Proof.pointerBaseDefinition(Value, ReturnIdx) : std::nullopt;
    for (int Index : Written) {
      if (Index <= Effects.Barrier)
        ++Result.OutputUnknown;
      else if (&B.Ops[Index] == Returned)
        ++Result.ReturnedValue;
      else if (&B.Ops[Index] == Stored)
        ++Result.ReturnedStorage;
      else if ((Value.isConst() && Index > Effects.Last) ||
               (&B.Ops[Index] == Replaced && Index > Effects.BeforePrevious &&
                PointerBase && Index > *PointerBase))
        ++Result.NoOutput;
      else
        ++Result.OutputUnknown;
    }
  }

  // A negative frame offset is private only while the caller has actually
  // allocated that range. Use the reaching full SP write in this block.
  std::optional<int64_t> callStackOffset(const IndexedReadBlock &Proof,
                                         const MemModel &Mem, int At) const {
    const auto &TRI = getTargetRegInfo(Proof.Target);
    for (const auto &O :
         llvm::reverse(llvm::ArrayRef(Proof.Block.Ops).take_front(At))) {
      if (O.Opcode == NdOp::CALL || O.Opcode == NdOp::INDIR_CALL)
        return std::nullopt;
      const auto &V = O.Output;
      if (V.Kind == MedVar::Reg &&
          detail::stackRangesOverlap(V.RegOff, V.Size, TRI.StackPointer,
                                     TRI.FullRegWidth))
        return V.RegOff == TRI.StackPointer && V.Size == TRI.FullRegWidth
                   ? Mem.stackOffsetThroughReloads(V)
                   : std::nullopt;
    }
    return std::nullopt;
  }

  bool indexedCallReturnsStorage(const MedFunc &F, const MemModel &Mem,
                                 const IndexedReadBlock &Proof, int At,
                                 const MedVar &Dest,
                                 bool CalleeReturnsDest) const {
    const MedBlock &B = Proof.Block;
    const MedOp &Call = B.Ops[At];
    const ReturnContract Contract = returnContract(F);
    if (Contract.Conflicting || Contract.hasNoValue() ||
        (Contract.Kind != AuthenticatedReturnKind::Unknown &&
         !Contract.isPointerKind()) ||
        (Contract.Size && Contract.Size != detail::targetPointerBytes(In.Img) &&
         Contract.Size != Dest.Size))
      return false;
    if (Call.IsTailCall) {
      const auto &Ret = B.Ops.back();
      return CalleeReturnsDest && !F.ReturnsNoValue && F.MultiReturn.empty() &&
             size_t(At + 2) == B.Ops.size() && Ret.IsTailCall &&
             Ret.Opcode == NdOp::RETURN && Ret.NumInputs == 1 &&
             detail::sameReadValue(Call.Output, Ret.Inputs[0]);
    }
    const auto Preserves = [&](const MedOp &O) {
      return preservesIndexedWrite(O, Proof.Target);
    };
    if (!B.ExceptionalSuccs.empty() ||
        !llvm::all_of(llvm::ArrayRef(B.Ops).drop_front(At + 1), Preserves))
      return false;
    if (B.Succs.empty()) {
      const auto V = indexedReturnValue(F, Mem, Proof, Contract);
      return V && Proof.sameReturnedAddress(Dest, At, *V, B.Ops.size() - 1);
    }
    if (B.Succs.size() != 1)
      return false;
    const MedBlock *Exit = blockAt(F, B.Succs.front());
    if (!Exit || Exit->Ops.empty() || Exit->Preds.size() != 1 ||
        Exit->Preds.front() != B.Id ||
        !Mem.hasCompleteNormalPredecessors(*Exit) || !Exit->Phis.empty() ||
        !Exit->ExceptionalPreds.empty() || !llvm::all_of(Exit->Ops, Preserves))
      return false;
    IndexedReadBlock ReturnProof{
        F, *Exit, Mem.OpDef, Mem.AmbiguousDefs, Proof.Target, N32UserAddresses};
    const auto V = indexedReturnValue(F, Mem, ReturnProof, Contract);
    if (!V)
      return false;
    const auto Returned = ReturnProof.address(*V, Exit->Ops.size() - 1);
    return Returned && Returned->Exact && !Returned->Index &&
           !Returned->Offset &&
           Proof.sameReturnedAddress(Dest, At, Returned->Base, At);
  }

  void auditIndexedCall(const MedFunc &F, const MemModel &Mem,
                        const IndexedReadBlock &Proof, const MedCallInfo &CI,
                        int LastWrite) {
    const int At = CI.OpIdx;
    const auto &Block = Proof.Block;
    const MedOp &Call = Block.Ops[At];
    const auto Physical = detail::indexedCallArguments(Block, At, Proof.Target);
    // Keep the inventory when only a recovered signature is available. A
    // positive result must specialize the values in the actual ABI registers.
    const llvm::ArrayRef<MedVar> Args = N32UserAddresses || !Physical
                                            ? llvm::ArrayRef(CI.Args)
                                            : llvm::ArrayRef(*Physical);
    if (Args.size() != 3)
      return;
    const auto Count = Proof.literal(Args[2], At);
    if (!Count || !*Count || *Count > limits::safety::kIndexedCallMaxBytes)
      return;
    const unsigned Bytes = *Count;
    const MedVar &Dest = Args[0], &Src = Args[1];
    const auto Read = Proof.address(Src, At, /*Inventory=*/true);
    if (!Read || !Read->Index)
      return;

    auto &Inventory = DirectReads->Indexed;
    auto &Site = Inventory.CallSites.emplace_back(
        IndexedCallSite{F.Entry, Call.Addr, CI.TargetAddr});
    const auto Output = Proof.address(Dest, At);
    const auto &TRI = getTargetRegInfo(Proof.Target);
    const LowFunc &Caller = *LowByEntry.lookup(F.Entry);
    const LowFunc *Callee = LowByEntry.lookup(CI.TargetAddr);
    const auto PrivateStore = [&](int I) {
      const MedOp &S = Block.Ops[I];
      const auto *Addr = detail::memoryAddress(S), *V = detail::storedValue(S);
      const auto Offset =
          Addr ? Mem.stackOffsetThroughReloads(*Addr) : std::nullopt;
      const auto SP = callStackOffset(Proof, Mem, I);
      return V && Offset && SP && *Offset >= *SP &&
             *Offset <= -int64_t(V->Size);
    };
    llvm::function_ref<bool(int)> IsPrivateStore = nullptr;
    if (Proof.Target == Arch::PPC32)
      IsPrivateStore = PrivateStore;
    bool ReturnsDestination = false;
    std::optional<IndexedCallContext> Context;
    const bool ActualArgs =
        Physical &&
        (!N32UserAddresses ||
         llvm::all_of(llvm::zip(*Physical, Args), [&](const auto &Pair) {
           const auto &[V, A] = Pair;
           if (detail::sameReadValue(V, A))
             return true;
           const auto C = detail::unsignedConstant(V);
           return C && C == detail::unsignedConstant(A);
         }));
    if (ActualArgs && !CI.IsIndirect && Call.Opcode == NdOp::CALL &&
        Call.NumInputs && Call.Inputs[0].isConst() &&
        Call.Inputs[0].ConstVal == CI.TargetAddr && Callee &&
        internalCallee(CI) && Block.Id >= 0 &&
        size_t(Block.Id) < Caller.Blocks.size() &&
        (Call.IsTailCall
             ? detail::indexedCallHasTailReturn(Caller, Caller.Blocks[Block.Id],
                                                Call.Addr, CI.TargetAddr,
                                                Proof.Target)
             : detail::indexedCallHasLocalContinuation(Caller.Blocks[Block.Id],
                                                       Call.Addr, CI.TargetAddr,
                                                       Proof.Target)) &&
        Output && Output->Exact && !Output->Index &&
        detail::isAuthenticatedEntryRegisterLiveIn(F, Output->Base) &&
        llvm::is_contained(TRI.integerParamRegs(In.Img->abiFormat()),
                           Output->Base.RegOff) &&
        (!N32UserAddresses || (Proof.signExtendedWord(Src, At) &&
                               Proof.signExtendedWord(Dest, At))) &&
        Proof.written(*Read, Bytes, LastWrite, IsPrivateStore)) {
      const auto SP = Proof.Target == Arch::PPC32
                          ? callStackOffset(Proof, Mem, At)
                          : std::nullopt;
      for (unsigned J = 0; J != 2; ++J) {
        // Enumerate source starts. The initialization check above covers
        // the full width, including the last byte of the last start.
        const auto R = Proof.sourceRange(*Read, J, 1);
        if (!R || !detail::sameReadValue(R->Base, Output->Base))
          continue;
        const auto First =
            detail::checkedStackOffset(R->Offsets.Min, Output->Offset, true);
        const auto Last =
            detail::checkedStackOffset(R->Offsets.Max, Output->Offset, true);
        if (First && Last) {
          Context = detail::proveIndexedCallCopy(
              LowByEntry, *Callee, Proof.Target, {*First, *Last}, Budgets,
              CallLoadCounts, Bytes, SP && *SP <= -8,
              Call.IsTailCall ? &ReturnsDestination : nullptr);
          if (Context)
            break;
        }
      }
    }
    if (!Context) {
      ++Inventory.WriteUnknown;
      return;
    }
    Site.WrittenBeforeRead = true;
    Site.ReturnedStorage =
        indexedCallReturnsStorage(F, Mem, Proof, At, Dest, ReturnsDestination);
    Site.Context = std::move(*Context);
    if (Site.ReturnedStorage)
      ++Inventory.ReturnedStorage;
    else
      ++Inventory.OutputUnknown;
  }

  void auditUninitializedStackReads(const MedFunc &F, const MemModel &Mem,
                                    std::vector<Finding> &Out) {
    llvm::SmallDenseMap<std::pair<int, int>, const MedCallInfo *, 4> ByteCalls;
    if (In.Img && !F.SkippedSSA && LowByEntry.contains(F.Entry) &&
        (N32UserAddresses ||
         (In.Img->abiFormat() == BinaryFormat::ELF &&
          (In.Img->Arch == Arch::PPC32 || hasRISCVDoubleABI(In.Img->Arch))))) {
      for (const MedCallInfo &CI : F.CallInfos) {
        if (N32UserAddresses) {
          if (CI.Args.size() != 3 || CI.Args[0].Size != 8 ||
              CI.Args[1].Size != 8 || CI.Args[2].Size != 8)
            continue;
          const auto Count = detail::unsignedConstant(CI.Args[2]);
          if (!Count || !*Count ||
              *Count > limits::safety::kIndexedCallMaxBytes)
            continue;
        }
        ByteCalls.try_emplace({CI.BlockId, CI.OpIdx}, &CI);
      }
    }
    // A dead source load may disappear from machine MedIR. Preserve the
    // native indexed occurrence as a coverage gap, using its exact origin.
    llvm::SmallDenseSet<std::pair<va_t, int>, 4> NativeIndexed;
    if (const LowFunc *Low = LowByEntry.lookup(F.Entry)) {
      for (const LowBlock &B : Low->Blocks) {
        for (size_t I = 1; I < B.Ops.size(); ++I) {
          const LowOp &Load = B.Ops[I];
          if (Load.Opcode == NdOp::LOAD && nativeIndexedLoad(B, I))
            NativeIndexed.insert({Load.Addr, Load.Seq});
        }
      }
    }
    for (const MedBlock &B : F.Blocks) {
      const Arch Target = In.Img ? In.Img->Arch : Arch::Unknown;
      IndexedReadBlock Proof{
          F, B, Mem.OpDef, Mem.AmbiguousDefs, Target, N32UserAddresses};
      llvm::SmallVector<int, 4> Written;
      IndexedEffects Effects;
      for (int Oi = 0; Oi < static_cast<int>(B.Ops.size()); ++Oi) {
        const MedOp &Op = B.Ops[Oi];
        const int PriorStore = Effects.lastStore();
        if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
            !ByteCalls.empty())
          if (const auto *CI = ByteCalls.lookup({B.Id, Oi}))
            auditIndexedCall(F, Mem, Proof, *CI, PriorStore);
        if (Op.Opcode == NdOp::STORE) {
          Effects.record(Oi, Op.MemoryOrdering == NdMemoryOrdering::None &&
                                 Op.MemoryAddressSpace ==
                                     NdMemoryAddressSpace::Default);
        } else if (Op.Opcode == NdOp::INTRINSIC &&
                   detail::indexedPartialStore(Op, Target)) {
          Effects.record(Oi, true);
        } else if ((PriorStore >= 0 || !Written.empty()) &&
                   !preservesIndexedWrite(Op, Target)) {
          Effects.record(Oi, false);
        }
        if (!detail::isStackMemoryRead(Op.Opcode))
          continue;
        const bool NativeIndex = Op.Opcode == NdOp::LOAD &&
                                 !NativeIndexed.empty() &&
                                 NativeIndexed.erase({Op.Addr, Op.OriginSeq});
        const MedVar *Addr = detail::memoryAddress(Op);
        if (!Addr || Op.Output.Size == 0) {
          const MedVar *Raw = detail::rawMemoryAddress(Op);
          const auto Shape = Op.Opcode == NdOp::LOAD && Raw
                                 ? Proof.address(*Raw, Oi, /*Inventory=*/true)
                                 : std::nullopt;
          DirectReads->Indexed.WriteUnknown +=
              NativeIndex || (Shape && Shape->Index);
          ++DirectReads->OutsideOrUnresolved;
          continue;
        }
        const std::optional<int64_t> Offset =
            Mem.stackOffsetThroughReloads(*Addr);
        // In a mixed-width frame a memory operation can address through
        // the full GPR that carries the ABI's four-byte pointer.
        const bool FullAddressRegister =
            Mem.MixedWidthStack &&
            Addr->Size == getTargetRegInfo(In.Img->Arch).addressRegisterBytes();
        const bool ValidWidth = valueHasPointerWidth(*Addr) ||
                                (Offset && *Offset < 0 && FullAddressRegister);
        const bool Adjacent =
            ValidWidth && Oi > 0 &&
            precedingStoreInitializes(B.Ops[Oi - 1], Op, *Addr, Offset, Mem);
        if (Op.Opcode == NdOp::LOAD && (!Offset || NativeIndex)) {
          // An instruction-local indexed load is already in the inventory.
          // With no reaching store its SSA address cannot add a write proof.
          const auto Shape = NativeIndex && PriorStore < 0
                                 ? std::nullopt
                                 : Proof.address(*Addr, Oi, /*Inventory=*/true);
          if (NativeIndex ||
              (Shape &&
               (Shape->Index || Mem.PhiDef.count(keyOf(Shape->Base))))) {
            const bool Covered =
                (ValidWidth || (N32UserAddresses && Addr->Size == 8)) &&
                Shape && Op.MemoryOrdering == NdMemoryOrdering::None &&
                Proof.written(*Shape, Op.Output.Size, PriorStore);
            if (Adjacent || Covered)
              Written.push_back(Oi);
            else
              ++DirectReads->Indexed.WriteUnknown;
            if (Covered && !Adjacent) {
              ++DirectReads->BoundedIndexStore;
              continue;
            }
          }
        }
        if (Adjacent) {
          ++DirectReads->PrecedingConstantStore;
          continue;
        }
        if (!Offset || *Offset >= 0) {
          ++DirectReads->OutsideOrUnresolved;
          continue;
        }
        // Bytes at or above the entry SP belong to the caller.
        if (!ValidWidth || Op.Output.Size > uint64_t{0} - uint64_t(*Offset)) {
          ++DirectReads->OutsideOrUnresolved;
          Finding Fn;
          Fn.Origin = Track::Audit;
          Fn.Class = VulnClass::UninitializedRead;
          Fn.TheVerdict = Verdict::Unknown;
          Fn.TheConfidence = Confidence::Low;
          Fn.Function = F.Name;
          Fn.FuncEntry = F.Entry;
          Fn.Name = Op.Opcode == NdOp::LOAD ? "stack_load" : "stack_atomic";
          Fn.Sink = Fn.Name;
          Fn.CallVA = Op.Addr;
          Fn.Source = NameSource::Synthetic;
          Fn.Flow = ArgFlow::Unknown;
          Fn.Detail =
              ValidWidth
                  ? "read extends into caller-owned stack storage"
                  : "memory address has incompatible target pointer width";
          if (In.Dbg)
            if (auto Loc = In.Dbg->sourceLocation(Op.Addr);
                Loc && !Loc->File.empty())
              Fn.SourceLoc = Loc->File + ":" + std::to_string(Loc->Line);
          Out.push_back(std::move(Fn));
          continue;
        }
        ++DirectReads->LocalStack;
        const detail::ReachingStackValues Reaching =
            Mem.reachingRead(B, Oi, *Offset, Op.Output.Size);
        if (!Reaching.Reachable ||
            (!Reaching.MayBeUninitialized && !Reaching.HasUnknownWrites))
          continue;

        const bool Definite =
            !Reaching.HasUnknownWrites && Reaching.Values.empty();
        Finding Fn;
        Fn.Origin = Track::Audit;
        Fn.Class = VulnClass::UninitializedRead;
        Fn.TheVerdict = Definite ? Verdict::Unsafe : Verdict::Unknown;
        Fn.TheConfidence = Definite ? Confidence::Medium : Confidence::Low;
        Fn.Function = F.Name;
        Fn.FuncEntry = F.Entry;
        Fn.Name = Op.Opcode == NdOp::LOAD ? "stack_load" : "stack_atomic";
        Fn.Sink = Fn.Name;
        Fn.CallVA = Op.Addr;
        Fn.Source = NameSource::Synthetic;
        Fn.Flow = ArgFlow::Unknown;
        Fn.Detail = Definite ? "local stack slot is read before any full-width "
                               "initialization"
                             : "local stack slot may be read before "
                               "initialization on a control-flow path";
        if (Definite)
          Fn.RequiredPathEvents = {findingEvent(F, B.Id, Oi, Op.Addr)};
        if (In.Dbg)
          if (auto Loc = In.Dbg->sourceLocation(Op.Addr);
              Loc && !Loc->File.empty())
            Fn.SourceLoc = Loc->File + ":" + std::to_string(Loc->Line);
        Out.push_back(std::move(Fn));
      }

      finishIndexedReads(F, Mem, Proof, Written, Effects);
    }
    DirectReads->Indexed.UnmatchedNative += NativeIndexed.size();

    auto auditCallStackSource = [&](const MedCallInfo &CI, int SourceArg,
                                    std::optional<uint64_t> Bytes,
                                    bool AccessMayBeSuppressed,
                                    llvm::StringRef UnknownDetail,
                                    llvm::StringRef DefiniteDetail,
                                    llvm::StringRef PossibleDetail) {
      if (SourceArg < 0 || SourceArg >= static_cast<int>(CI.Args.size()))
        return;
      const MedOp *CallOp = opAt(F, CI.BlockId, CI.OpIdx);
      if (!CallOp ||
          (CallOp->Opcode != NdOp::CALL && CallOp->Opcode != NdOp::INDIR_CALL))
        return;
      const MedBlock *Block = nullptr;
      for (const MedBlock &Candidate : F.Blocks)
        if (Candidate.Id == CI.BlockId) {
          Block = &Candidate;
          break;
        }
      if (!Block)
        return;
      const MedVar &Source = CI.Args[SourceArg];
      const std::optional<int64_t> Offset =
          Mem.stackOffsetThroughReloads(Source);
      if (!Offset || *Offset >= 0)
        return;
      if (!argumentHasPointerWidth(CI, SourceArg)) {
        Finding Fn = baseFinding(F, VulnClass::UninitializedRead, callVA(F, CI),
                                 callName(CI), CI.TargetAddr, CI.IsIndirect);
        Fn.ArgIndex = SourceArg;
        Fn.TheVerdict = Verdict::Unknown;
        Fn.TheConfidence = Confidence::Low;
        Fn.Detail = "call source pointer has incompatible target width";
        Out.push_back(std::move(Fn));
        return;
      }
      const bool CrossesEntry =
          Bytes && *Bytes > uint64_t{0} - uint64_t(*Offset);
      if (CrossesEntry || !Bytes ||
          *Bytes > std::numeric_limits<uint16_t>::max()) {
        Finding Fn = baseFinding(F, VulnClass::UninitializedRead, callVA(F, CI),
                                 callName(CI), CI.TargetAddr, CI.IsIndirect);
        Fn.ArgIndex = SourceArg;
        Fn.TheVerdict = Verdict::Unknown;
        Fn.TheConfidence = Confidence::Low;
        Fn.Detail =
            CrossesEntry
                ? "call source read extends into caller-owned stack storage"
                : UnknownDetail.str();
        Out.push_back(std::move(Fn));
        return;
      }
      const uint16_t ReadSize = static_cast<uint16_t>(*Bytes);
      const detail::ReachingStackValues Reaching =
          Mem.reachingRead(*Block, CI.OpIdx, *Offset, ReadSize);
      if (!Reaching.Reachable ||
          (!Reaching.MayBeUninitialized && !Reaching.HasUnknownWrites))
        return;

      const bool Definite = !AccessMayBeSuppressed &&
                            !Reaching.HasUnknownWrites &&
                            Reaching.Values.empty();
      Finding Fn = baseFinding(F, VulnClass::UninitializedRead, callVA(F, CI),
                               callName(CI), CI.TargetAddr, CI.IsIndirect);
      Fn.ArgIndex = SourceArg;
      Fn.TheVerdict = Definite ? Verdict::Unsafe : Verdict::Unknown;
      Fn.TheConfidence = Definite ? Confidence::Medium : Confidence::Low;
      Fn.Detail = (Definite ? DefiniteDetail : PossibleDetail).str();
      if (Definite)
        Fn.RequiredPathEvents = {
            findingEvent(F, CI.BlockId, CI.OpIdx, callVA(F, CI))};
      Out.push_back(std::move(Fn));
    };

    for (const MedCallInfo &CI : F.CallInfos) {
      if (!catalogSink(CI))
        continue;
      const StringDuplicationKind Kind = stringDuplicationKind(callName(CI));
      if (Kind == StringDuplicationKind::None)
        continue;
      std::optional<uint64_t> Bytes = minimumStringDuplicationReadBytes(
          Kind, In.Img ? In.Img->abiFormat() : BinaryFormat::Unknown);
      if (Kind == StringDuplicationKind::Counted) {
        if (CI.Args.size() <= 1)
          Bytes = std::nullopt;
        else if (std::optional<uint64_t> Limit =
                     semanticArgumentConstant(CI, 1)) {
          if (*Limit == 0)
            continue;
        } else {
          Bytes = std::nullopt;
        }
      }
      auditCallStackSource(
          CI, 0, Bytes, /*AccessMayBeSuppressed=*/false,
          "string duplication source has a runtime length that may read "
          "uninitialized local stack bytes",
          "string duplication reads a local stack byte before initialization",
          "string duplication may read a local stack byte before "
          "initialization on a control-flow path");
    }

    for (const MedCallInfo &CI : F.CallInfos) {
      const SinkEntry *E = catalogSink(CI);
      if (!E || E->Kind != SinkKind::Copy || E->SrcArg < 0 || E->LenArg < 0 ||
          E->SrcArg >= static_cast<int>(CI.Args.size()) ||
          E->LenArg >= static_cast<int>(CI.Args.size()))
        continue;
      if (!detail::isExactCopySourceRead(callName(CI)))
        continue;
      std::optional<uint64_t> Count = semanticArgumentConstant(CI, E->LenArg);
      if (Count && *Count == 0)
        continue;
      const std::optional<uint64_t> Bytes =
          Count ? detail::exactCopyReadBytes(callName(CI),
                                             In.Img ? In.Img->abiFormat()
                                                    : BinaryFormat::Unknown,
                                             *Count)
                : std::nullopt;
      bool AccessMayBeSuppressed = false;
      if (E->CapArg >= 0) {
        const std::optional<uint64_t> Capacity =
            semanticArgumentConstant(CI, E->CapArg);
        AccessMayBeSuppressed = !Count || !Capacity;
        if (Count && Capacity &&
            detail::fortifiedCountedAccessIsRejected(
                callName(CI),
                In.Img ? In.Img->abiFormat() : BinaryFormat::Unknown, *Count,
                *Capacity))
          continue;
      }
      auditCallStackSource(
          CI, E->SrcArg, Bytes, AccessMayBeSuppressed,
          !Count ? "copy source has a runtime length that may extend past "
                   "initialized local stack bytes"
                 : "copy source byte count exceeds the range of the local "
                   "stack initialization audit",
          "copy source reads local stack bytes before any full-width "
          "initialization",
          "copy source may read local stack bytes before initialization on a "
          "control-flow path");
    }
  }

  enum class CallUse : uint8_t { None, Definite, Possible };

  CallUse callUse(const MedCallInfo &CI, int ArgIndex) const {
    if (ArgIndex < 0 || ArgIndex >= static_cast<int>(CI.Args.size()))
      return CallUse::Possible;
    const CallEffects Effects = resolveCallEffects(In, Cat, CI);
    if (const SinkEntry *E = catalogSink(CI)) {
      switch (E->Kind) {
      case SinkKind::Copy:
        if (ArgIndex != E->DstArg && ArgIndex != E->SrcArg)
          return CallUse::None;
        if (!argumentHasPointerWidth(CI, ArgIndex))
          return CallUse::Possible;
        if (E->UnboundedWrite && ArgIndex == E->DstArg &&
            Cat.matchSource(callName(CI)) &&
            Effects.has(CallEffectCapability::Taint))
          return CallUse::Possible;
        if (E->LenArg >= 0 && E->LenArg < static_cast<int>(CI.Args.size()) &&
            E->CapArg >= 0 && E->CapArg < static_cast<int>(CI.Args.size())) {
          const std::optional<uint64_t> Count =
              semanticArgumentConstant(CI, E->LenArg);
          const std::optional<uint64_t> Capacity =
              semanticArgumentConstant(CI, E->CapArg);
          if (!Count || !Capacity)
            return CallUse::Possible;
          if (detail::fortifiedCountedAccessIsRejected(
                  callName(CI),
                  In.Img ? In.Img->abiFormat() : BinaryFormat::Unknown, *Count,
                  *Capacity))
            return CallUse::None;
        }
        if (!detail::copyAccessRequiresPositiveCount(
                callName(CI), /*IsDestination=*/ArgIndex == E->DstArg))
          return CallUse::Definite;
        if (E->LenArg < 0 || E->LenArg >= static_cast<int>(CI.Args.size()))
          return CallUse::Possible;
        if (std::optional<uint64_t> Count =
                semanticArgumentConstant(CI, E->LenArg))
          return *Count == 0 ? CallUse::None : CallUse::Definite;
        return CallUse::Possible;
      case SinkKind::Format:
        if ((ArgIndex == E->FmtArg || ArgIndex == E->DstArg) &&
            !argumentHasPointerWidth(CI, ArgIndex))
          return CallUse::Possible;
        if (E->LenArg >= 0 && E->LenArg < static_cast<int>(CI.Args.size()) &&
            E->CapArg >= 0 && E->CapArg < static_cast<int>(CI.Args.size())) {
          const std::optional<uint64_t> Limit =
              semanticArgumentConstant(CI, E->LenArg);
          const std::optional<uint64_t> Capacity =
              semanticArgumentConstant(CI, E->CapArg);
          if (!Limit || !Capacity)
            return CallUse::Possible;
          if (detail::fortifiedCountedAccessIsRejected(
                  callName(CI),
                  In.Img ? In.Img->abiFormat() : BinaryFormat::Unknown, *Limit,
                  *Capacity))
            return CallUse::None;
        }
        if (ArgIndex == E->FmtArg)
          return CallUse::Definite;
        if (ArgIndex == E->DstArg) {
          if (E->LenArg < 0)
            return CallUse::Definite;
          if (E->LenArg >= static_cast<int>(CI.Args.size()))
            return CallUse::Possible;
          if (std::optional<uint64_t> Limit =
                  semanticArgumentConstant(CI, E->LenArg))
            return *Limit == 0 ? CallUse::None : CallUse::Definite;
          return CallUse::Possible;
        }
        if (ArgIndex == E->LenArg || ArgIndex == E->CapArg)
          return CallUse::None;
        return CallUse::Possible;
      case SinkKind::Alloc: {
        if (E->HandleArg >= 0 && ArgIndex == E->HandleArg)
          return argumentHasPointerWidth(CI, ArgIndex) ? CallUse::Definite
                                                       : CallUse::Possible;
        if (ArgIndex == 0 &&
            stringDuplicationKind(callName(CI)) !=
                StringDuplicationKind::None &&
            !argumentHasPointerWidth(CI, ArgIndex))
          return CallUse::Possible;
        if (ArgIndex != 0)
          return CallUse::None;
        const StringDuplicationKind DupKind =
            stringDuplicationKind(callName(CI));
        if (DupKind == StringDuplicationKind::NullTerminated ||
            DupKind == StringDuplicationKind::WideNullTerminated)
          return CallUse::Definite;
        if (DupKind == StringDuplicationKind::Counted) {
          if (CI.Args.size() <= 1)
            return CallUse::Possible;
          if (std::optional<uint64_t> Limit = semanticArgumentConstant(CI, 1))
            return *Limit == 0 ? CallUse::None : CallUse::Definite;
          return CallUse::Possible;
        }
        return CallUse::None;
      }
      case SinkKind::Realloc:
        return ArgIndex == E->HandleArg
                   ? (argumentHasPointerWidth(CI, ArgIndex) ? CallUse::Definite
                                                            : CallUse::Possible)
                   : CallUse::None;
      case SinkKind::Free:
      case SinkKind::StackAlloc:
        return CallUse::None;
      case SinkKind::Exec:
      case SinkKind::Source:
        return CallUse::Possible;
      }
    }
    const std::string Name = callName(CI);
    if (std::optional<
            std::pair<std::string, safety::detail::FormattedSourceKind>>
            Formatted = Effects.family() == CallEffectFamily::FormattedInput
                            ? safety::detail::formattedSourceName(Name)
                            : std::nullopt) {
      const unsigned FixedCount = libc::varArgFixedCount(
          Formatted->first,
          In.Img ? libc::libcVariantOf(*In.Img) : libc::LibCVariant::GNU);
      return ArgIndex < static_cast<int>(FixedCount)
                 ? (argumentHasPointerWidth(CI, ArgIndex) ? CallUse::Definite
                                                          : CallUse::Possible)
                 : CallUse::Possible;
    }
    if (const SourceEntry *Source = Cat.matchSource(Name);
        Source && Effects.has(CallEffectCapability::Taint) &&
        Effects.has(CallEffectCapability::ModRef)) {
      if (ArgIndex != Source->OutArg)
        return CallUse::Possible;
      const std::string Normalized = SinkCatalog::normalize(Name);
      auto countedOutputUse = [&](int CountArg, uint32_t SemanticBits) {
        if (CountArg < 0 || CountArg >= static_cast<int>(CI.Args.size()))
          return CallUse::Possible;
        if (std::optional<uint64_t> Count =
                semanticArgumentConstant(CI, CountArg, SemanticBits))
          if (*Count == 0)
            return CallUse::None;
        return CallUse::Possible;
      };
      if (Normalized == "read" || Normalized == "pread" ||
          Normalized == "read_chk" || Normalized == "pread_chk" ||
          Normalized == "recv" || Normalized == "recvfrom" ||
          Normalized == "recv_chk" || Normalized == "recvfrom_chk")
        return countedOutputUse(
            2, In.Img && In.Img->abiFormat() == BinaryFormat::COFF ? 32 : 0);
      if (Normalized == "ReadFile" || Normalized == "GetEnvironmentVariableA" ||
          Normalized == "GetEnvironmentVariableW")
        return countedOutputUse(2, 32);
      if (Normalized == "fgets" || Normalized == "fgets_unlocked")
        return countedOutputUse(1, 32);
      if (Normalized == "fgets_chk" || Normalized == "fgets_unlocked_chk")
        return countedOutputUse(2, 32);
      if (Normalized == "fread" || Normalized == "fread_unlocked" ||
          Normalized == "fread_chk" || Normalized == "fread_unlocked_chk") {
        const bool Fortified = Normalized.ends_with("_chk");
        const int ElementSizeArg = Fortified ? 2 : 1;
        const int ElementCountArg = Fortified ? 3 : 2;
        if (ElementCountArg >= static_cast<int>(CI.Args.size()))
          return CallUse::Possible;
        const std::optional<uint64_t> ElementSize =
            semanticArgumentConstant(CI, ElementSizeArg);
        const std::optional<uint64_t> ElementCount =
            semanticArgumentConstant(CI, ElementCountArg);
        if ((ElementSize && *ElementSize == 0) ||
            (ElementCount && *ElementCount == 0))
          return CallUse::None;
        return CallUse::Possible;
      }
      // External input APIs may fail or produce no output. Without a call
      // result predicate, reaching the call proves only a possible access.
      return CallUse::Possible;
    }
    if (Effects.family() == CallEffectFamily::StringLength ||
        Effects.family() == CallEffectFamily::BoundedStringLength)
      return ArgIndex == 0
                 ? (argumentHasPointerWidth(CI, ArgIndex) ? CallUse::Definite
                                                          : CallUse::Possible)
                 : CallUse::None;
    return CallUse::Possible;
  }

  CollectedUses collectUses(const MedFunc &F,
                            const llvm::DenseSet<ValueKey> &Alias,
                            const llvm::DenseSet<ValueKey> &MustAlias,
                            const std::vector<FreeEvent> &Frees) const {
    auto isFree = [&](int BlockId, int OpIdx) {
      for (const FreeEvent &Fr : Frees)
        if (Fr.BlockId == BlockId && Fr.OpIdx == OpIdx)
          return true;
      return false;
    };

    CollectedUses Uses;
    for (const MedBlock &B : F.Blocks)
      for (int Oi = 0; Oi < static_cast<int>(B.Ops.size()); ++Oi) {
        const MedOp &Op = B.Ops[Oi];
        if (Op.Opcode == NdOp::LOAD || detail::isStackMemoryWrite(Op.Opcode)) {
          // StackSlotFlow deliberately rejects FS/GS operands because their
          // numeric offsets cannot identify the default stack domain.  A
          // lifetime use still needs the raw address carrier: if it aliases a
          // freed allocation, an unknown segment base makes the dereference
          // possible rather than impossible.
          const MedVar *Addr = detail::rawMemoryAddress(Op);
          if (!Addr || Addr->isConst())
            continue;
          const ValueKey AddrKey = keyOf(*Addr);
          if (!Alias.count(AddrKey))
            continue;
          UseEvent Event{B.Id, Oi, Op.Addr, 0, "memory_access", false};
          (Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
                   MustAlias.count(AddrKey) && valueHasPointerWidth(*Addr)
               ? Uses.Definite
               : Uses.Possible)
              .push_back(std::move(Event));
        }
      }
    for (const MedCallInfo &CI : F.CallInfos) {
      if (isFree(CI.BlockId, CI.OpIdx))
        continue;
      llvm::DenseSet<int> FreeArgs;
      for (int FA : freeArgsOf(CI))
        FreeArgs.insert(FA);
      CallUse Use = CallUse::None;
      for (int I = 0; I < static_cast<int>(CI.Args.size()); ++I) {
        if (FreeArgs.count(I) || CI.Args[I].isConst())
          continue;
        if (!Alias.count(keyOf(CI.Args[I])))
          continue;
        const CallUse ArgUse = callUse(CI, I);
        if (ArgUse == CallUse::Definite && MustAlias.count(keyOf(CI.Args[I]))) {
          Use = CallUse::Definite;
          break;
        }
        if (ArgUse != CallUse::None)
          Use = CallUse::Possible;
      }
      if (Use == CallUse::None)
        continue;
      UseEvent Event{CI.BlockId,    CI.OpIdx,     callVA(F, CI),
                     CI.TargetAddr, callName(CI), CI.IsIndirect};
      (Use == CallUse::Definite ? Uses.Definite : Uses.Possible)
          .push_back(std::move(Event));
    }
    return Uses;
  }

  EscapeState escapes(const MedFunc &F, const MemModel &Mem,
                      const llvm::DenseSet<ValueKey> &Alias,
                      const llvm::DenseSet<ValueKey> &MustAlias,
                      const MedCallInfo &Alloc,
                      const ReturnContract &Contract) const {
    ReturnEscapeEvents ReturnEvents =
        returnEscapeEvents(F, Mem, Alias, MustAlias, Contract);
    std::vector<FreeEvent> DefiniteEscapes = std::move(ReturnEvents.Definite);
    std::vector<FreeEvent> PotentialEscapes = std::move(ReturnEvents.Potential);
    for (const MedBlock &B : F.Blocks)
      for (int OI = 0; OI < static_cast<int>(B.Ops.size()); ++OI) {
        const MedOp &Op = B.Ops[OI];
        switch (publicationEscape(Op, Mem, Alias, MustAlias)) {
        case EscapeState::Yes:
          DefiniteEscapes.push_back({B.Id, OI});
          break;
        case EscapeState::Unknown:
          PotentialEscapes.push_back({B.Id, OI});
          break;
        case EscapeState::No:
          break;
        }
      }
    for (const MedCallInfo &CI : F.CallInfos) {
      if (CI.BlockId == Alloc.BlockId && CI.OpIdx == Alloc.OpIdx)
        continue;
      llvm::DenseSet<int> FreeArgs;
      for (int FA : freeArgsOf(CI))
        FreeArgs.insert(FA);
      bool CallDefinitelyEscapes = false;
      bool CallMayEscape = false;
      for (int I = 0; I < static_cast<int>(CI.Args.size()); ++I) {
        if (FreeArgs.count(I) || CI.Args[I].isConst())
          continue;
        if (!Alias.count(keyOf(CI.Args[I])))
          continue;
        switch (callArgEscape(CI, I)) {
        case EscapeState::Yes:
          if (MustAlias.count(keyOf(CI.Args[I])))
            CallDefinitelyEscapes = true;
          else
            CallMayEscape = true;
          break;
        case EscapeState::Unknown:
          CallMayEscape = true;
          break;
        case EscapeState::No:
          break;
        }
      }
      if (CallDefinitelyEscapes)
        DefiniteEscapes.push_back({CI.BlockId, CI.OpIdx});
      else if (CallMayEscape)
        PotentialEscapes.push_back({CI.BlockId, CI.OpIdx});
    }

    // Ownership has definitely left this function only when every exit
    // reachable after the allocation crosses a proven transfer event.  A
    // transfer on one sibling branch must not suppress a leak on another.
    bool ReachedDefiniteEscape = false;
    const bool HasUncoveredExit = reachesExitWithoutEvent(
        F, Alloc.BlockId, Alloc.OpIdx, DefiniteEscapes, &ReachedDefiniteEscape);
    if (ReachedDefiniteEscape && !HasUncoveredExit)
      return EscapeState::Yes;

    const bool ReachedPotentialEscape = reachesAnyEventWithoutBlocker(
        F, Alloc.BlockId, Alloc.OpIdx, PotentialEscapes, {});
    return ReachedDefiniteEscape || ReachedPotentialEscape
               ? EscapeState::Unknown
               : EscapeState::No;
  }
};

} // namespace

std::vector<Finding> neverd::safety::auditHeap(const AnalysisInput &In,
                                               const SinkCatalog &Cat,
                                               const SafetyBudgets &Budgets) {
  Auditor A(In, Cat, Budgets, nullptr);
  return A.run();
}

std::vector<Finding> neverd::safety::auditMemory(const AnalysisInput &In,
                                                 const SinkCatalog &Cat,
                                                 const SafetyBudgets &Budgets) {
  return auditMemory(In, Cat, Budgets, nullptr);
}

std::vector<Finding>
neverd::safety::auditMemory(const AnalysisInput &In, const SinkCatalog &Cat,
                            const SafetyBudgets &Budgets,
                            llvm::function_ref<bool()> Canceled) {
  DirectReadInitialization DirectReads;
  return auditMemory(In, Cat, Budgets, Canceled, DirectReads);
}

std::vector<Finding>
neverd::safety::auditMemory(const AnalysisInput &In, const SinkCatalog &Cat,
                            const SafetyBudgets &Budgets,
                            llvm::function_ref<bool()> Canceled,
                            DirectReadInitialization &DirectReads) {
  DirectReads = {};
  Auditor A(In, Cat, Budgets, &DirectReads);
  return A.run(Canceled);
}
