//===- StackSlotFlow.h - Reaching stack-slot values ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SAFETY_STACKSLOTFLOW_H
#define NEVERD_LIB_SAFETY_STACKSLOTFLOW_H

#include "neverd/ir/med/MedIR.h"
#include "neverd/safety/Limits.h"

#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <type_traits>
#include <utility>
#include <vector>

namespace neverd::safety::detail {

struct ReachingStackValues {
  bool Complete = false;
  bool Reachable = false;
  bool MayBeUninitialized = false;
  bool HasUnknownWrites = false;
  std::vector<MedVar> Values;
};

/// Validates the normal-edge predecessor relation used by exact PHI proofs.
/// A malformed or partial CFG must never turn a subset of incoming values into
/// an exact fact.
class ExactPhiGraph {
public:
  explicit ExactPhiGraph(const MedFunc &F) : F(F) {
    for (const MedBlock &Block : F.Blocks)
      if (!Blocks.emplace(Block.Id, &Block).second)
        UniqueBlockIds = false;

    for (const MedBlock &Block : F.Blocks) {
      std::set<int> Seen;
      for (int SuccId : Block.Succs) {
        if (!Seen.insert(SuccId).second)
          DuplicateIncomingEdges.insert(SuccId);
        ReversePredecessors[SuccId].insert(Block.Id);
      }
    }
  }

  const MedBlock *blockById(int Id) const {
    const auto It = Blocks.find(Id);
    return It == Blocks.end() ? nullptr : It->second;
  }

  bool hasCompleteNormalPredecessors(const MedBlock &Block) const {
    if (!UniqueBlockIds || Blocks.find(Block.Id) == Blocks.end() ||
        Blocks.at(Block.Id) != &Block || DuplicateIncomingEdges.count(Block.Id))
      return false;

    std::set<int> Declared;
    for (int PredId : Block.Preds) {
      if (Blocks.find(PredId) == Blocks.end() ||
          !Declared.insert(PredId).second)
        return false;
    }

    auto It = ReversePredecessors.find(Block.Id);
    return It == ReversePredecessors.end() ? Declared.empty()
                                           : It->second == Declared;
  }

  bool hasCompleteIncoming(int BlockIndex, const PhiNode &Phi) const {
    if (BlockIndex < 0 || BlockIndex >= static_cast<int>(F.Blocks.size()) ||
        Phi.Output.Size == 0 || Phi.Args.empty())
      return false;
    const MedBlock &Block = F.Blocks[BlockIndex];
    if (!hasCompleteNormalPredecessors(Block) || Block.Preds.empty() ||
        Phi.Args.size() != Block.Preds.size())
      return false;

    const std::set<int> Expected(Block.Preds.begin(), Block.Preds.end());
    std::set<int> Actual;
    for (const auto &[PredId, Arg] : Phi.Args)
      if (!Expected.count(PredId) || !Actual.insert(PredId).second ||
          Arg.Size != Phi.Output.Size)
        return false;
    return Actual == Expected;
  }

private:
  const MedFunc &F;
  std::map<int, const MedBlock *> Blocks;
  std::map<int, std::set<int>> ReversePredecessors;
  std::set<int> DuplicateIncomingEdges;
  bool UniqueBlockIds = true;
};

inline bool sameRegisterOccurrence(const MedVar &Left, const MedVar &Right) {
  return Left.Kind == MedVar::Reg && Right.Kind == MedVar::Reg &&
         Left.Id == Right.Id && Left.SSAVer == Right.SSAVer &&
         Left.RegOff == Right.RegOff && Left.Size == Right.Size &&
         Left.TheArch == Right.TheArch && Left.RenameTag == Right.RenameTag;
}

/// Recognizes the canonical MedIR marker for an incoming machine register.
/// The marker must be a self-copy in the unique entry block's leading COPY
/// prefix; a same-shaped copy later in the function is an ordinary definition.
inline bool isAuthenticatedEntryRegisterLiveIn(const MedFunc &F,
                                               const MedVar &Value) {
  if (Value.Kind != MedVar::Reg || Value.SSAVer != 0 || Value.Size == 0)
    return false;

  const MedBlock *Entry = nullptr;
  for (const MedBlock &Block : F.Blocks) {
    if (!Block.isFunctionEntry(F.Entry))
      continue;
    if (Entry)
      return false;
    Entry = &Block;
  }
  if (!Entry)
    return false;

  for (const MedOp &Op : Entry->Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (Op.NumInputs == 1 && sameRegisterOccurrence(Op.Output, Value) &&
        sameRegisterOccurrence(Op.Inputs[0], Op.Output))
      return true;
  }
  return false;
}

/// An ordinary incoming register has the same frame origin with or without
/// its synthetic self-copy. Callers must first reject ambiguous or call-defined
/// values and consume their normal proof step; this does not authenticate
/// SP/FP.
inline bool isAuthenticatedNonFrameEntryRegister(const MedFunc &F,
                                                 const MedVar &Value,
                                                 uint64_t StackPointerReg,
                                                 uint64_t FramePointerReg) {
  return Value.RegOff != StackPointerReg && Value.RegOff != FramePointerReg &&
         isAuthenticatedEntryRegisterLiveIn(F, Value);
}

inline bool isAtomicMemoryAccess(NdOp Opcode) {
  return Opcode == NdOp::ATOMIC_XCHG || Opcode == NdOp::ATOMIC_ADD ||
         Opcode == NdOp::ATOMIC_CMPXCHG;
}

inline bool isStackMemoryRead(NdOp Opcode) {
  return Opcode == NdOp::LOAD || isAtomicMemoryAccess(Opcode);
}

inline bool isStackMemoryWrite(NdOp Opcode) {
  return Opcode == NdOp::STORE || isAtomicMemoryAccess(Opcode);
}

inline const MedVar *rawMemoryAddress(const MedOp &Op) {
  if (Op.NumInputs == 0)
    return nullptr;
  if (Op.Opcode == NdOp::LOAD)
    return &Op.Inputs[Op.NumInputs >= 2 ? 1 : 0];
  if (Op.Opcode == NdOp::STORE)
    return &Op.Inputs[Op.NumInputs >= 3 ? 1 : 0];
  if (isAtomicMemoryAccess(Op.Opcode))
    return &Op.Inputs[0];
  return nullptr;
}

inline const MedVar *memoryAddress(const MedOp &Op) {
  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return nullptr;
  return rawMemoryAddress(Op);
}

inline const MedVar *storedValue(const MedOp &Op) {
  if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2)
    return nullptr;
  return &Op.Inputs[Op.NumInputs >= 3 ? 2 : 1];
}

inline bool stackRangesOverlap(int64_t A, uint16_t ASize, int64_t B,
                               uint16_t BSize) {
  if (ASize == 0 || BSize == 0)
    return true;
  auto endsBefore = [](int64_t Start, uint16_t Size, int64_t Other) {
    return Start < Other &&
           static_cast<uint64_t>(Other) - static_cast<uint64_t>(Start) >= Size;
  };
  return !endsBefore(A, ASize, B) && !endsBefore(B, BSize, A);
}

inline std::optional<int64_t> signedStackConstant(const MedVar &Value) {
  if (!Value.isConst() || Value.Size == 0 || Value.Size > sizeof(uint64_t))
    return std::nullopt;
  if (isAddressProvenance(Value.Provenance))
    return std::nullopt;
  const unsigned Bits = static_cast<unsigned>(Value.Size) * 8;
  const uint64_t Mask = Bits == 64 ? std::numeric_limits<uint64_t>::max()
                                   : (uint64_t{1} << Bits) - 1;
  const uint64_t Truncated = Value.ConstVal & Mask;
  const uint64_t Sign = uint64_t{1} << (Bits - 1);
  if ((Truncated & Sign) == 0)
    return static_cast<int64_t>(Truncated);
  return -1 - static_cast<int64_t>((~Truncated) & Mask);
}

inline std::optional<int64_t> checkedStackOffset(int64_t Base, int64_t Delta,
                                                 bool Subtract) {
  constexpr int64_t Min = std::numeric_limits<int64_t>::min();
  constexpr int64_t Max = std::numeric_limits<int64_t>::max();
  if (!Subtract) {
    if ((Delta > 0 && Base > Max - Delta) || (Delta < 0 && Base < Min - Delta))
      return std::nullopt;
    return Base + Delta;
  }
  if ((Delta > 0 && Base < Min + Delta) || (Delta < 0 && Base > Max + Delta))
    return std::nullopt;
  return Base - Delta;
}

template <typename FindOp, typename FindPhi>
bool aliasesWholeFrame(const MedVar &Root, uint64_t StackPointerReg,
                       uint64_t FramePointerReg, FindOp OpFor, FindPhi PhiFor) {
  std::vector<MedVar> Active;
  unsigned Remaining =
      ::neverd::limits::safety::kStackSlotFlowAliasesWholeFrameRemaining;
  std::function<bool(const MedVar &)> Prove = [&](const MedVar &Current) {
    if (Current.isConst())
      return false;
    if (Current.Kind == MedVar::Reg && (Current.RegOff == StackPointerReg ||
                                        Current.RegOff == FramePointerReg))
      return true;
    if (Remaining == 0 ||
        std::find(Active.begin(), Active.end(), Current) != Active.end())
      return true;
    --Remaining;
    Active.push_back(Current);
    struct Pop {
      std::vector<MedVar> &Values;
      ~Pop() { Values.pop_back(); }
    } Guard{Active};

    if (const PhiNode *Phi = PhiFor(Current)) {
      if (Phi->Args.empty())
        return true;
      for (const auto &[Pred, Arg] : Phi->Args) {
        (void)Pred;
        if (Arg.Size != Current.Size || Prove(Arg))
          return true;
      }
      return false;
    }

    const MedOp *Op = OpFor(Current);
    if (!Op)
      return false;
    auto sameSize = [&](unsigned Input) {
      return Input < Op->NumInputs && Op->Inputs[Input].Size == Current.Size;
    };
    auto scalarZero = [&](unsigned Input) {
      return Input < Op->NumInputs && Op->Inputs[Input].isConst() &&
             Op->Inputs[Input].ConstVal == 0 &&
             !isAddressProvenance(Op->Inputs[Input].Provenance);
    };
    switch (Op->Opcode) {
    case NdOp::COPY:
    case NdOp::CAST:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      return Op->NumInputs == 1 && sameSize(0) && Prove(Op->Inputs[0]);
    case NdOp::SUBBYTES:
      return (Op->NumInputs == 1 || (Op->NumInputs == 2 && scalarZero(1))) &&
             sameSize(0) && Prove(Op->Inputs[0]);
    case NdOp::INT_ADD:
      return Op->NumInputs == 2 &&
             ((sameSize(0) && scalarZero(1) && Prove(Op->Inputs[0])) ||
              (scalarZero(0) && sameSize(1) && Prove(Op->Inputs[1])));
    case NdOp::INT_SUB:
      return Op->NumInputs == 2 && sameSize(0) && scalarZero(1) &&
             Prove(Op->Inputs[0]);
    case NdOp::SELECT:
      return Op->NumInputs == 3 && ((!sameSize(1) || Prove(Op->Inputs[1])) ||
                                    (!sameSize(2) || Prove(Op->Inputs[2])));
    default:
      return false;
    }
  };
  return Prove(Root);
}

/// Topology shared by stack queries on the same unchanged Med function.
/// Unlike an exact PHI, a stack value also follows exceptional edges.
class StackSlotGraph {
public:
  explicit StackSlotGraph(const MedFunc &F) : Function(F) {
    for (size_t I = 0; I < F.Blocks.size(); ++I)
      if (!Index.emplace(F.Blocks[I].Id, I).second)
        return;

    std::vector<std::set<int>> Incoming(F.Blocks.size());
    for (const auto &Block : F.Blocks) {
      const auto Note = [&](int Id) {
        const auto Succ = indexOf(Id);
        if (!Succ)
          return false;
        Incoming[*Succ].insert(Block.Id);
        return true;
      };
      for (int Id : Block.Succs)
        if (!Note(Id))
          return;
      for (const auto &Edge : Block.ExceptionalSuccs)
        if (Edge.BlockId >= 0 && !Note(Edge.BlockId))
          return;
    }
    std::optional<size_t> Root;
    for (size_t I = 0; I < F.Blocks.size(); ++I) {
      const auto &Block = F.Blocks[I];
      std::set<int> Declared(Block.Preds.begin(), Block.Preds.end());
      for (const auto &Edge : Block.ExceptionalPreds)
        if (Edge.BlockId >= 0)
          Declared.insert(Edge.BlockId);
      if (Declared != Incoming[I])
        return;
      if (Block.isFunctionEntry(F.Entry)) {
        if (Root)
          return;
        Root = I;
      }
    }
    if (!Root)
      for (size_t I = 0; I < F.Blocks.size(); ++I)
        if (Incoming[I].empty()) {
          if (Root)
            return;
          Root = I;
        }
    if (!Root)
      return;
    Entry = Root;
    Writes.resize(F.Blocks.size());
    for (size_t I = 0; I < F.Blocks.size(); ++I) {
      const auto &Ops = F.Blocks[I].Ops;
      for (size_t J = 0; J < Ops.size(); ++J) {
        const auto Opcode = Ops[J].Opcode;
        if (Opcode == NdOp::CALL || Opcode == NdOp::INDIR_CALL ||
            isStackMemoryWrite(Opcode))
          Writes[I].push_back(J);
      }
    }
  }

  const std::vector<size_t> &writes(size_t I) const { return Writes[I]; }

  std::optional<size_t> indexOf(int Id) const {
    if (Id >= 0 && size_t(Id) < Function.Blocks.size() &&
        Function.Blocks[Id].Id == Id)
      return size_t(Id);
    const auto It = Index.find(Id);
    if (It == Index.end())
      return std::nullopt;
    return It->second;
  }

  const MedFunc &function() const { return Function; }
  std::optional<size_t> entry() const { return Entry; }

private:
  const MedFunc &Function;
  std::map<int, size_t> Index;
  std::optional<size_t> Entry;
  std::vector<std::vector<size_t>> Writes;
};

template <typename ResolveOffset, typename MayBeFrameAddress,
          typename MayAliasWholeFrame,
          typename CallPreservesSlot = std::nullptr_t>
ReachingStackValues reachingStackValues(
    const StackSlotGraph &Graph, int LoadBlockId, int LoadOpIdx,
    int64_t TargetOffset, uint16_t LoadSize, ResolveOffset Resolve,
    MayBeFrameAddress MayBeFrame, MayAliasWholeFrame AliasesWholeFrame,
    bool RequireMemoryRead = true, bool InvalidateEscapedAddresses = true,
    CallPreservesSlot PreservesCall = nullptr) {
  ReachingStackValues Result;
  if (LoadOpIdx < 0 || LoadSize == 0)
    return Result;

  const auto Entry = Graph.entry();
  const auto LoadAt = Graph.indexOf(LoadBlockId);
  if (!Entry || !LoadAt)
    return Result;
  const auto &F = Graph.function();
  const auto &LoadBlock = F.Blocks[*LoadAt];
  if (size_t(LoadOpIdx) >= LoadBlock.Ops.size() ||
      LoadBlock.Ops[LoadOpIdx].MemoryAddressSpace !=
          NdMemoryAddressSpace::Default ||
      (RequireMemoryRead &&
       !isStackMemoryRead(LoadBlock.Ops[LoadOpIdx].Opcode)))
    return Result;

  // Values are operands of the unchanged function. Borrow them for the
  // fixed point and return owned copies only at the queried load.
  struct State {
    bool Reachable = false;
    bool Uninitialized = false;
    bool Invalid = false;
    llvm::SmallVector<const MedVar *, 1> Values;

    bool contains(const MedVar &Value) const {
      return std::any_of(Values.begin(), Values.end(),
                         [&](const MedVar *V) { return *V == Value; });
    }
  };
  auto same = [](const State &A, const State &B) {
    if (A.Reachable != B.Reachable || A.Uninitialized != B.Uninitialized ||
        A.Invalid != B.Invalid || A.Values.size() != B.Values.size())
      return false;
    for (const MedVar *Value : A.Values)
      if (!B.contains(*Value))
        return false;
    return true;
  };
  auto merge = [&](State &Dst, const State &Src) {
    if (!Src.Reachable)
      return false;
    const bool NewFlags = !Dst.Reachable ||
                          (Src.Uninitialized && !Dst.Uninitialized) ||
                          (Src.Invalid && !Dst.Invalid);
    const size_t OldSize = Dst.Values.size();
    Dst.Reachable = true;
    Dst.Uninitialized |= Src.Uninitialized;
    Dst.Invalid |= Src.Invalid;
    for (const MedVar *Value : Src.Values)
      if (!Dst.contains(*Value))
        Dst.Values.push_back(Value);
    return NewFlags || OldSize != Dst.Values.size();
  };
  auto invalidate = [](State &S) {
    S.Uninitialized = false;
    S.Invalid = true;
    S.Values.clear();
  };
  auto transferOp = [&](const MedBlock &Block, size_t I, State &S) {
    const MedOp &Op = Block.Ops[I];
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      if constexpr (!std::is_same_v<CallPreservesSlot, std::nullptr_t>) {
        // A pre-ABI client may supply an exact call/slot proof, including
        // its outgoing argument area. Unknown calls must return false.
        if (!PreservesCall(Op, TargetOffset, LoadSize))
          invalidate(S);
        return;
      }
      if (const MedCallInfo *CI = F.findCall(Block.Id, static_cast<int>(I))) {
        for (const MedVar &Arg : CI->Args) {
          const std::optional<int64_t> Off = Resolve(Arg);
          if (Off ? (stackRangesOverlap(*Off, 1, TargetOffset, LoadSize) ||
                     AliasesWholeFrame(Arg))
                  : MayBeFrame(Arg)) {
            invalidate(S);
            break;
          }
        }
      } else {
        // Without the ABI inventory there is no sound way to exclude a hidden
        // pointer to this frame slot.
        invalidate(S);
      }
      return;
    }
    if (!isStackMemoryWrite(Op.Opcode))
      return;
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
      const MedVar *EscapedValue = storedValue(Op);
      if (EscapedValue && InvalidateEscapedAddresses) {
        const std::optional<int64_t> Escaped = Resolve(*EscapedValue);
        if (Escaped
                ? (stackRangesOverlap(*Escaped, 1, TargetOffset, LoadSize) ||
                   AliasesWholeFrame(*EscapedValue))
                : MayBeFrame(*EscapedValue))
          invalidate(S);
      }
      return;
    }
    const MedVar *Addr = memoryAddress(Op);
    if (!Addr) {
      invalidate(S);
      return;
    }
    const MedVar *Value = storedValue(Op);
    auto valueEscapesTarget = [&] {
      if (!Value || !InvalidateEscapedAddresses)
        return false;
      const std::optional<int64_t> Escaped = Resolve(*Value);
      return Escaped
                 ? (stackRangesOverlap(*Escaped, 1, TargetOffset, LoadSize) ||
                    AliasesWholeFrame(*Value))
                 : MayBeFrame(*Value);
    };
    std::optional<int64_t> WriteOffset = Resolve(*Addr);
    if (!WriteOffset) {
      if (MayBeFrame(*Addr) || valueEscapesTarget())
        invalidate(S);
      return;
    }
    const uint16_t WriteSize = Value ? Value->Size : Op.Output.Size;
    if (!stackRangesOverlap(*WriteOffset, WriteSize, TargetOffset, LoadSize)) {
      if (valueEscapesTarget())
        invalidate(S);
      return;
    }
    if (Value && WriteSize == LoadSize && *WriteOffset == TargetOffset) {
      S.Uninitialized = false;
      S.Invalid = false;
      S.Values.clear();
      S.Values.push_back(Value);
    } else {
      invalidate(S);
    }
  };
  auto transfer = [&](size_t BlockIndex, size_t Boundary, State S,
                      State *Prefixes) {
    const auto &Block = F.Blocks[BlockIndex];
    if (!S.Reachable || Boundary > Block.Ops.size()) {
      S.Invalid |= Boundary > Block.Ops.size();
      return S;
    }
    // A handler can observe any prefix. Between indexed writes the state
    // is unchanged, so these are all the distinct prefix states.
    if (Prefixes)
      merge(*Prefixes, S);
    for (size_t I : Graph.writes(BlockIndex)) {
      if (I >= Boundary)
        break;
      transferOp(Block, I, S);
      if (Prefixes)
        merge(*Prefixes, S);
    }
    return S;
  };

  struct BlockState {
    State In;
    State Out;
    State ExceptionalOut;
  };
  std::vector<BlockState> States(F.Blocks.size());
  States[*Entry].In.Reachable = true;
  States[*Entry].In.Uninitialized = true;
  std::vector<size_t> Work{*Entry};
  while (!Work.empty()) {
    const size_t I = Work.back();
    Work.pop_back();
    const auto &Block = F.Blocks[I];
    auto &Here = States[I];
    State ExceptionalPrefixes;
    State Next = transfer(
        I, Block.Ops.size(), Here.In,
        Block.ExceptionalSuccs.empty() ? nullptr : &ExceptionalPrefixes);
    if (same(Here.Out, Next) && same(Here.ExceptionalOut, ExceptionalPrefixes))
      continue;
    Here.Out = std::move(Next);
    Here.ExceptionalOut = std::move(ExceptionalPrefixes);
    auto propagate = [&](int Succ, const State &Value) {
      const auto At = Graph.indexOf(Succ);
      if (!At)
        return false;
      if (merge(States[*At].In, Value))
        Work.push_back(*At);
      return true;
    };
    for (int Succ : Block.Succs)
      if (!propagate(Succ, Here.Out))
        return Result;
    for (const auto &Edge : Block.ExceptionalSuccs)
      if (Edge.BlockId >= 0 && !propagate(Edge.BlockId, Here.ExceptionalOut))
        return Result;
  }

  State AtLoad =
      transfer(*LoadAt, size_t(LoadOpIdx), States[*LoadAt].In, nullptr);
  Result.Reachable = AtLoad.Reachable;
  Result.MayBeUninitialized = AtLoad.Uninitialized;
  Result.HasUnknownWrites = AtLoad.Invalid;
  for (const MedVar *Value : AtLoad.Values)
    Result.Values.push_back(*Value);
  if (!AtLoad.Reachable || AtLoad.Uninitialized || AtLoad.Invalid ||
      AtLoad.Values.empty())
    return Result;
  Result.Complete = true;
  return Result;
}

template <typename... Args>
ReachingStackValues reachingStackValues(const MedFunc &F, Args &&...Params) {
  return reachingStackValues(StackSlotGraph(F), std::forward<Args>(Params)...);
}

} // namespace neverd::safety::detail

#endif // NEVERD_LIB_SAFETY_STACKSLOTFLOW_H
