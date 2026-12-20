//===- MedParameterMemory.h - Buffer element evidence ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Infer byte reads and indexed stores for source display. No inferred
/// type changes a memory width, a machine address or a calling convention.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_PASS_MEDPARAMETERMEMORY_H
#define NEVERD_IR_MED_PASS_MEDPARAMETERMEMORY_H

#include "../../../safety/StackSlotFlow.h"
#include "MedAlignmentPrecondition.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::detail {

class ParameterMemory {
  using Key = std::tuple<MedVar::VarKind, int, int>;
  static Key key(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer}; }
  struct Use {
    const MedOp *Op;
    unsigned Index;
  };
  struct Node {
    const MedOp *Def = nullptr;
    std::vector<Use> Uses;
    std::vector<const PhiNode *> Joins;
    bool crossesJoin() const { return Join || !Joins.empty(); }
    const PhiNode *Join = nullptr;
  };
  using EntryParameter =
      llvm::function_ref<std::optional<size_t>(const MedVar &)>;
  const MedFunc &Func;
  const TargetRegInfo &TRI;
  std::set<size_t> Conflicting;
  const std::set<size_t> &Indices;
  std::map<Key, Node> Values;
  std::map<size_t, std::set<Key>> Roots;
  std::vector<const MedOp *> Memory;
  std::set<const MedOp *> EntryStores;
  EntryStackOffsetProof Offsets;
  size_t Budget = limits::ir::kSourceFrameBorrowWork;

  bool charge(size_t Amount) {
    if (Amount > Budget)
      return false;
    Budget -= Amount;
    return true;
  }

  bool collect(EntryParameter Parameter, bool IndexedWrites = false) {
    if (Func.Blocks.empty() || !Func.CallInfos.empty() ||
        !Func.CallClobbers.empty() || Func.SourceTypeHint ||
        !charge(Func.Blocks.size()))
      return false;
    const auto observeEntry = [&](const MedVar &V) {
      if ((V.Kind != MedVar::Reg && V.Kind != MedVar::Param) || V.SSAVer)
        return true;
      if (!charge(Func.Params.size()))
        return false;
      const auto K = key(V);
      if (const auto P = Parameter(V))
        Roots[*P].insert(K);
      else if (V.Size != TRI.PointerSize) {
        MedVar Wide = V;
        Wide.Size = TRI.PointerSize;
        if (const auto P = Parameter(Wide))
          Conflicting.insert(*P);
      }
      return true;
    };
    for (const auto &Block : Func.Blocks)
      if (!charge(Block.Preds.size()) || !charge(Block.Succs.size()))
        return false;
    const safety::detail::ExactPhiGraph Graph(Func);
    for (size_t B = 0; B < Func.Blocks.size(); ++B) {
      const auto &Block = Func.Blocks[B];
      if (Block.Id < 0 || !Graph.hasCompleteNormalPredecessors(Block) ||
          !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty() ||
          !charge(Block.Ops.size()) || !charge(Block.Phis.size()))
        return false;
      for (int Id : Block.Succs)
        if (!Graph.blockById(Id))
          return false;
      for (const auto &Phi : Block.Phis) {
        auto &N = Values[key(Phi.Output)];
        if (N.Def || N.Join || !charge(Phi.Args.size()) ||
            Phi.ExceptionalEntry || !Graph.hasCompleteIncoming(B, Phi))
          return false;
        N.Join = &Phi;
      }
      for (const auto &Op : Block.Ops) {
        if (Op.Dead || Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.NumInputs > Op.Inputs.size() || !Op.IntrinsicOutputs.empty() ||
            Op.Opcode == NdOp::INDIR_BR ||
            (Op.Opcode == NdOp::INTRINSIC &&
             (!IndexedWrites || !alignmentPrecondition(Op, TRI.TheArch) ||
              Op.NumInputs != 3 || !Op.Inputs[1].isConst())) ||
            Op.Opcode == NdOp::ATOMIC_ADD || Op.Opcode == NdOp::ATOMIC_XCHG ||
            Op.Opcode == NdOp::ATOMIC_CMPXCHG || !charge(Op.NumInputs))
          return false;
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            key(Op.Output) == key(Op.Inputs[0]) &&
            Op.Output.Size == Op.Inputs[0].Size)
          continue;
        if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
          if (Op.NumInputs != (Op.Opcode == NdOp::LOAD ? 1 : 2))
            return false;
          Memory.push_back(&Op);
          if (&Block == &Func.Blocks.front() && Op.Opcode == NdOp::STORE)
            EntryStores.insert(&Op);
        }
        if (Op.Output.Size && !Op.Output.isConst()) {
          auto &Def = Values[key(Op.Output)].Def;
          if (Def || Values[key(Op.Output)].Join)
            return false;
          Def = &Op;
        }
        for (unsigned I = 0; I < Op.NumInputs; ++I) {
          const auto &V = Op.Inputs[I];
          if (V.isConst())
            continue;
          const auto K = key(V);
          Values[K].Uses.push_back({&Op, I});
          if (!observeEntry(V))
            return false;
        }
      }
    }
    // Only joins feeding an operation observe their inputs. The lifted
    // aliases of a wider register often have PHIs with no readers at all.
    std::vector<const PhiNode *> Work;
    for (const auto &[K, N] : Values)
      if (N.Join && !N.Uses.empty())
        Work.push_back(N.Join);
    while (!Work.empty()) {
      const auto *Phi = Work.back();
      Work.pop_back();
      for (const auto &[Pred, Arg] : Phi->Args) {
        if (Arg.isConst())
          continue;
        if (!observeEntry(Arg))
          return false;
        auto &N = Values[key(Arg)];
        if (N.Join && N.Uses.empty() && N.Joins.empty())
          Work.push_back(N.Join);
        N.Joins.push_back(Phi);
      }
    }
    return true;
  }

  const Use *soleUse(const MedVar &V) {
    const auto &N = Values[key(V)];
    if (N.crossesJoin() || !N.Def || N.Def->Output.Size != V.Size ||
        N.Uses.size() != 1)
      return nullptr;
    const auto &U = N.Uses.front();
    return U.Op->Inputs[U.Index].Size == V.Size ? &U : nullptr;
  }

  bool zero(const MedVar &V) {
    if (!V.Size)
      return false;
    if (V.isConst())
      return V.ConstVal == 0;
    const auto &N = Values[key(V)];
    const auto *D = N.Def;
    return D && !N.crossesJoin() && D->Output.Size == V.Size &&
           D->Opcode == NdOp::SUBBYTES && D->NumInputs == 2 &&
           D->Inputs[0].isConst() && !D->Inputs[0].ConstVal &&
           D->Inputs[1].isConst() &&
           D->Inputs[1].ConstVal < D->Inputs[0].Size &&
           V.Size <= D->Inputs[0].Size - D->Inputs[1].ConstVal;
  }

  // Unpacking a byte with itself, then shifting its highest copy back
  // down arithmetically, sign-extends it. No other use of those copies
  // may observe them as a repeated-byte word.
  bool shiftedSign(const MedOp &Pair) {
    const auto *Current = &Pair;
    while (charge(1)) {
      const auto &Bits = Current->Output;
      const auto &N = Values[key(Bits)];
      if (N.crossesJoin() || N.Def != Current || N.Uses.empty())
        return false;
      const auto *Next = N.Uses.front().Op;
      if (Next->NumInputs != 2 || Next->Inputs[0] != Bits ||
          Next->Inputs[0].Size != Bits.Size)
        return false;
      const auto &Right = Next->Inputs[1];
      if (Next->Opcode == NdOp::CONCAT && N.Uses.size() == 2 &&
          N.Uses.back().Op == Next && Right == Bits &&
          Right.Size == Bits.Size && Next->Output.Size == 2 * Bits.Size) {
        Current = Next;
        continue;
      }
      if (Next->Opcode != NdOp::INT_ASHR || N.Uses.size() != 1 ||
          Next->Output.Size != Bits.Size || !Right.Size)
        return false;
      const uint64_t Shift = (Bits.Size - 1u) * 8u;
      if (Right.isConst())
        return Right.ConstVal == Shift;
      const auto *D = Values[key(Right)].Def;
      return D && D->Opcode == NdOp::COPY && D->NumInputs == 1 &&
             D->Output.Size == Right.Size && D->Inputs[0].isConst() &&
             D->Inputs[0].Size == Right.Size && D->Inputs[0].ConstVal == Shift;
    }
    return false;
  }

  // The other packed sign extension pairs each low byte with the mask
  // from a signed comparison of that very same byte against zero.
  bool signPair(const Use &Low, const Use &Sign) {
    const auto &Pair = *Low.Op;
    if (Low.Index != 1 || Pair.Opcode != NdOp::CONCAT || Pair.NumInputs != 2 ||
        Pair.Inputs[0].Size != 1 || Pair.Output.Size != 2 || Sign.Index)
      return false;
    if (Sign.Op == &Pair)
      return shiftedSign(Pair);
    const auto &Test = *Sign.Op;
    if (Test.Opcode != NdOp::INT_SLESS || Test.NumInputs != 2 ||
        Test.Inputs[1].Size != 1 || !zero(Test.Inputs[1]) ||
        Test.Output.Size != 1)
      return false;
    const auto *Check = soleUse(Test.Output);
    if (!Check || Check->Index)
      return false;
    const auto &Select = *Check->Op;
    if (Select.Opcode != NdOp::SELECT || Select.NumInputs != 3 ||
        Select.Output.Size != 1 || !Select.Inputs[1].isConst() ||
        Select.Inputs[1].Size != 1 || Select.Inputs[1].ConstVal != 0xff ||
        Select.Inputs[2].Size != 1 || !zero(Select.Inputs[2]))
      return false;
    const auto *High = soleUse(Select.Output);
    return High && !High->Index && High->Op == &Pair;
  }

  // A packed load must split exactly into byte lanes. A missing lane, an
  // extra use of the word or conflicting extensions invalidate the proof.
  bool splitBytes(const MedVar &Word, uint16_t Bytes,
                  std::optional<bool> &Signed) {
    const auto &N = Values[key(Word)];
    if (N.crossesJoin() || Bytes > Word.Size || N.Uses.size() < Bytes ||
        N.Uses.size() > 2u * Bytes || !charge(N.Uses.size()))
      return false;
    std::map<uint64_t, std::vector<const Use *>> Lanes;
    for (const auto &[Op, I] : N.Uses) {
      if (I || Op->Opcode != NdOp::SUBBYTES || Op->NumInputs != 2 ||
          Op->Output.Size != 1 || Op->Inputs[0].Size != Word.Size ||
          !Op->Inputs[1].isConst() || Op->Inputs[1].ConstVal >= Bytes)
        return false;
      auto &Lane = Lanes[Op->Inputs[1].ConstVal];
      const auto *Use = soleUse(Op->Output);
      if (!Use || Lane.size() == 2)
        return false;
      Lane.push_back(Use);
    }
    if (Lanes.size() != Bytes)
      return false;
    for (const auto &[Offset, Lane] : Lanes) {
      bool Sign = false;
      const auto &[Op, I] = *Lane.front();
      if (Lane.size() == 2) {
        if (!signPair(*Lane[0], *Lane[1]) && !signPair(*Lane[1], *Lane[0]))
          return false;
        Sign = true;
      } else if (!I && Op->NumInputs == 1 && Op->Output.Size > 1 &&
                 (Op->Opcode == NdOp::INT_ZEXT ||
                  Op->Opcode == NdOp::INT_SEXT)) {
        Sign = Op->Opcode == NdOp::INT_SEXT;
      } else if (Op->Opcode != NdOp::CONCAT || I != 1 || Op->NumInputs != 2 ||
                 Op->Output.Size != Op->Inputs[0].Size + 1 ||
                 !zero(Op->Inputs[0])) {
        return false;
      }
      if (Signed && *Signed != Sign)
        return false;
      Signed = Sign;
    }
    return true;
  }

  // An unoptimized leaf stores its incoming pointer once. Every write
  // to that slot must be known and every overlapping read must retrieve
  // exactly that word. The caller checks all non-frame accesses separately.
  bool reloads(const MedOp &Store, std::vector<Key> &Work,
               std::set<const MedOp *> &OtherReads,
               bool IndexedWrites = false) {
    const auto &Entry = Func.Blocks.front();
    if (!EntryStores.count(&Store) || !Entry.isFunctionEntry(Func.Entry) ||
        !Entry.Preds.empty() || Func.FrameSize <= 0 || !charge(Memory.size()) ||
        !charge(Func.Blocks.size()))
      return false;
    for (const auto &Block : Func.Blocks)
      if (&Block != &Entry &&
          (Block.Preds.empty() || Block.isFunctionEntry(Func.Entry)))
        return false;
    const auto Slot = Offsets.offset(Store.Inputs[0]);
    const auto Word = TRI.PointerSize;
    if (!Slot || *Slot < -Func.FrameSize || *Slot > -int64_t(Word) ||
        *Slot % Word)
      return false;
    bool Found = false;
    for (const auto *Op : Memory) {
      if (Op == &Store) {
        Found = true;
        continue;
      }
      const auto Address = Offsets.offset(Op->Inputs[0]);
      const bool Load = Op->Opcode == NdOp::LOAD;
      if (!Address) {
        if (IndexedWrites ? Load : !Load)
          return false;
        OtherReads.insert(Op);
        continue;
      }
      const auto Bytes = Load ? Op->Output.Size : Op->Inputs[1].Size;
      if (!safety::detail::stackRangesOverlap(*Slot, Word, *Address, Bytes))
        continue;
      if (!Found || !Load || *Slot != *Address || Bytes != Word)
        return false;
      Work.push_back(key(Op->Output));
    }
    return Found;
  }

  // A bounds check can select either the extended byte or an error value.
  // The extension is observable only if the join returns every bit. Do
  // not propagate a byte interpretation to the other incoming values.
  bool returnedWhole(const PhiNode &Phi, uint16_t Bytes) {
    const auto &Result = Values[key(Phi.Output)];
    if (Phi.Output.Size != Bytes || Result.Uses.empty() ||
        !Result.Joins.empty() || !charge(Phi.Args.size() + Result.Uses.size()))
      return false;
    for (const auto &[Pred, Arg] : Phi.Args)
      if (Arg.Size != Bytes)
        return false;
    for (const auto &[Op, I] : Result.Uses)
      if (I || Op->Opcode != NdOp::RETURN || Op->NumInputs != 1 ||
          Op->Inputs[0].Size != Bytes)
        return false;
    return true;
  }

  // An initial widening may just fill a register. If only the low byte
  // is taken back, its next extension determines how it is used.
  bool observeByte(const MedVar &Byte, std::optional<bool> &Signed) {
    struct Step {
      MedVar Value;
      std::optional<bool> Extension;
    };
    std::vector<Step> Work{{Byte, std::nullopt}};
    while (!Work.empty()) {
      auto [V, Extension] = Work.back();
      Work.pop_back();
      const auto &N = Values[key(V)];
      if (N.Join || !N.Def || N.Def->Output.Size != V.Size ||
          !charge(1 + N.Uses.size() + N.Joins.size()))
        return false;
      for (const auto *Phi : N.Joins)
        if (!returnedWhole(*Phi, V.Size))
          return false;
      bool Observed = N.Uses.empty() || !N.Joins.empty();
      for (const auto &[Op, I] : N.Uses) {
        if (Op->Inputs[I].Size != V.Size)
          return false;
        if (!I && Op->NumInputs == 1 && Op->Opcode == NdOp::COPY &&
            Op->Output.Size == V.Size) {
          Work.push_back({Op->Output, Extension});
          continue;
        }
        const bool Sign = Op->Opcode == NdOp::INT_SEXT;
        if (!I && Op->NumInputs == 1 && Op->Output.Size > V.Size &&
            (Sign || Op->Opcode == NdOp::INT_ZEXT)) {
          Work.push_back({Op->Output, Extension.value_or(Sign)});
          continue;
        }
        if (!I && Op->Opcode == NdOp::SUBBYTES && Op->NumInputs == 2 &&
            Op->Inputs[1].isConst() && !Op->Inputs[1].ConstVal &&
            Op->Output.Size && Op->Output.Size < V.Size) {
          Work.push_back(
              {Op->Output, Op->Output.Size == 1 ? std::nullopt : Extension});
          continue;
        }
        Observed = true;
      }
      if (Observed) {
        if (!Extension || (Signed && *Signed != *Extension))
          return false;
        Signed = Extension;
      }
    }
    return true;
  }

  // Both operands of an address sum are machine words. Accept a second
  // word only when it has an independent reason to be an integer.
  bool indexValue(const MedVar &Offset, EntryParameter Parameter) {
    std::vector<MedVar> Work{Offset};
    std::set<Key> Seen;
    bool Source = false;
    while (!Work.empty()) {
      auto V = Work.back();
      Work.pop_back();
      if (!charge(1) || V.Size != TRI.PointerSize)
        return false;
      if (V.isConst()) {
        Source = true;
        continue;
      }
      if (!Seen.insert(key(V)).second)
        continue;
      if ((V.Kind == MedVar::Reg || V.Kind == MedVar::Param) && !V.SSAVer &&
          !charge(Func.Params.size()))
        return false;
      if (auto P = Parameter(V)) {
        if (!Indices.count(*P))
          return false;
        Source = true;
        continue;
      }
      const auto &N = Values[key(V)];
      if (N.Join) {
        if (N.Def || N.Join->Output.Size != V.Size ||
            !charge(N.Join->Args.size()))
          return false;
        for (const auto &[Pred, Arg] : N.Join->Args)
          Work.push_back(Arg);
        continue;
      }
      const auto *D = N.Def;
      if (!D || D->Output.Size != V.Size)
        return false;
      if (D->NumInputs == 1 &&
          (D->Opcode == NdOp::INT_SEXT || D->Opcode == NdOp::INT_ZEXT) &&
          D->Inputs[0].Size && D->Inputs[0].Size < V.Size) {
        Source = true;
        continue;
      }
      if (D->NumInputs == 1 && D->Opcode == NdOp::COPY) {
        Work.push_back(D->Inputs[0]);
        continue;
      }
      if (D->NumInputs == 2 && D->Inputs[1].isConst() &&
          (D->Opcode == NdOp::INT_ADD || D->Opcode == NdOp::INT_SUB ||
           D->Opcode == NdOp::INT_LEFT || D->Opcode == NdOp::INT_MULT)) {
        Work.push_back(D->Inputs[0]);
        continue;
      }
      return false;
    }
    return Source;
  }

  std::optional<bool> signedBytes(const std::set<Key> &Roots,
                                  EntryParameter Parameter) {
    std::vector<Key> Work(Roots.begin(), Roots.end());
    std::set<Key> Seen;
    std::set<const MedOp *> Reads, OtherReads;
    std::set<Key> Required;
    std::optional<bool> Signed;
    bool Spilled = false;
    while (!Work.empty()) {
      const auto K = Work.back();
      Work.pop_back();
      const auto &N = Values[K];
      if (!Seen.insert(K).second)
        continue;
      if (!charge(N.Uses.size() + N.Joins.size()) ||
          (N.Uses.empty() && N.Joins.empty()))
        return std::nullopt;
      if (N.Join) {
        if (N.Join->Output.Size != TRI.PointerSize ||
            !charge(N.Join->Args.size()))
          return std::nullopt;
        for (const auto &[Pred, Input] : N.Join->Args) {
          if (Input.isConst() || Input.Size != TRI.PointerSize)
            return std::nullopt;
          Required.insert(key(Input));
        }
      }
      for (const auto *Join : N.Joins)
        Work.push_back(key(Join->Output));
      for (const auto &[Op, I] : N.Uses) {
        if (Op->Inputs[I].Size != TRI.PointerSize)
          return std::nullopt;
        if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
            Op->Output.Size == TRI.PointerSize) {
          Work.push_back(key(Op->Output));
          continue;
        }
        if (Op->Opcode == NdOp::INT_ADD && Op->NumInputs == 2 &&
            Op->Output.Size == TRI.PointerSize) {
          const auto &Offset = Op->Inputs[1 - I];
          if (!indexValue(Offset, Parameter))
            return std::nullopt;
          Work.push_back(key(Op->Output));
          continue;
        }
        // An x86 register write can also define an unused low dword.
        if (!I && Op->Opcode == NdOp::SUBBYTES && Op->NumInputs == 2 &&
            Op->Inputs[1].isConst() && !Op->Inputs[1].ConstVal &&
            Op->Output.Kind == MedVar::Reg && Op->Output.Size == 4) {
          const auto &Low = Values[key(Op->Output)];
          if (!Low.crossesJoin() && Low.Uses.empty())
            continue;
        }
        if ((Op->Opcode == NdOp::INT_EQUAL ||
             Op->Opcode == NdOp::INT_NOTEQUAL) &&
            Op->NumInputs == 2) {
          const auto &Other = Op->Inputs[1 - I];
          if (Other.Size != TRI.PointerSize ||
              (Other.isConst() && Other.ConstVal))
            return std::nullopt;
          if (!Other.isConst())
            Required.insert(key(Other));
          continue;
        }
        if (Op->Opcode == NdOp::STORE && I == 1 && Roots.count(K) && !Spilled) {
          if (!reloads(*Op, Work, OtherReads))
            return std::nullopt;
          Spilled = true;
          continue;
        }
        if (Op->Opcode != NdOp::LOAD || !Op->Output.Size)
          return std::nullopt;
        Reads.insert(Op);
        if (Op->Output.Size == 1) {
          if (!observeByte(Op->Output, Signed))
            return std::nullopt;
          continue;
        }
        const auto &Read = Values[key(Op->Output)];
        if (Read.crossesJoin() || Read.Uses.empty() ||
            !charge(Read.Uses.size()))
          return std::nullopt;
        if (Read.Uses.front().Op->Opcode == NdOp::SUBBYTES) {
          if (!splitBytes(Op->Output, Op->Output.Size, Signed))
            return std::nullopt;
          continue;
        }
        for (const auto &[Use, Input] : Read.Uses) {
          if (Input || Use->NumInputs != 1 ||
              Use->Inputs[0].Size != Op->Output.Size ||
              Use->Output.Size <= Op->Output.Size ||
              Use->Opcode != NdOp::INT_ZEXT ||
              !splitBytes(Use->Output, Op->Output.Size, Signed))
            return std::nullopt;
        }
      }
    }
    // Every incoming address and every compared endpoint must be part
    // of the same chain, including backedges encountered before the step.
    for (const auto &K : Required)
      if (!Seen.count(K))
        return std::nullopt;
    for (const auto *Op : OtherReads)
      if (!Reads.count(Op))
        return std::nullopt;
    return Signed;
  }

  // A compare may see the index after its update or the count rounded
  // down to a full unrolled iteration. Follow only scalar views, a
  // constant increment of the cursor or a constant mask of the count.
  const MedVar *loopSource(const MedVar &Input, bool Bound) {
    const MedVar *V = &Input;
    while (!V->isConst() && charge(1)) {
      const auto *Op = Values[key(*V)].Def;
      if (!Op)
        return V;
      if (Op->Output.Size != V->Size)
        return nullptr;
      if ((Op->NumInputs == 1 &&
           (Op->Opcode == NdOp::INT_ZEXT || Op->Opcode == NdOp::INT_SEXT ||
            Op->Opcode == NdOp::COPY)) ||
          (Op->NumInputs == 2 && Op->Inputs[1].isConst() &&
           ((Op->Opcode == NdOp::SUBBYTES && !Op->Inputs[1].ConstVal) ||
            (Op->Opcode == (Bound ? NdOp::INT_AND : NdOp::INT_ADD) &&
             Op->Inputs[1].ConstVal)))) {
        V = &Op->Inputs[0];
        continue;
      }
      return V;
    }
    return nullptr;
  }

  std::optional<int64_t> frameLoad(const MedVar &Value) {
    const auto *Op = Values[key(Value)].Def;
    if (!Op || Op->Opcode != NdOp::LOAD || Op->Output.Size != Value.Size)
      return std::nullopt;
    const auto At = Offsets.offset(Op->Inputs[0]);
    if (!At || Func.FrameSize <= 0 || *At < -Func.FrameSize ||
        *At > -int64_t(Value.Size))
      return std::nullopt;
    return At;
  }

  bool readsCount(const MedVar &V) {
    const auto Incoming = [&](const MedVar &Value) {
      const auto &P = Func.Params[1];
      const auto &N = Values[key(Value)];
      return (Value.Kind == MedVar::Reg ||
              (Value.Kind == MedVar::Param && Value.Id == P.Id)) &&
             !Value.SSAVer && !N.Def && !N.Join && Value.Size == P.Size &&
             Value.RegOff == P.RegOff;
    };
    if (Incoming(V))
      return true;
    const auto Slot = frameLoad(V);
    if (!Slot || !charge(Memory.size()))
      return false;
    bool Saved = false;
    for (const auto *Op : Memory) {
      if (Op == Values[key(V)].Def && !Saved)
        return false;
      if (Op->Opcode != NdOp::STORE)
        continue;
      const auto At = Offsets.offset(Op->Inputs[0]);
      if (!At || !safety::detail::stackRangesOverlap(*Slot, V.Size, *At,
                                                     Op->Inputs[1].Size))
        continue;
      if (Saved || !EntryStores.count(Op) || *At != *Slot ||
          Op->Inputs[1].Size != V.Size || !Incoming(Op->Inputs[1]))
        return false;
      Saved = true;
    }
    return Saved;
  }

  // A constant operand of a call might instead be the value to write.
  // Require the callee to compare its second input with the very index
  // used in the address, and use that result to decide a branch.
  bool comparesCount(const std::set<Key> &Cursors,
                     const std::set<std::pair<int64_t, uint16_t>> &Slots) {
    for (const auto &B : Func.Blocks) {
      if (B.Ops.empty())
        continue;
      const auto &Branch = B.Ops.back();
      if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
          Branch.Inputs[1].isConst() || Branch.Inputs[1].Size != 1)
        continue;
      const auto *Test = Values[key(Branch.Inputs[1])].Def;
      if (!Test || Test->Output.Size != 1 || Test->NumInputs != 2 ||
          (Test->Opcode != NdOp::INT_EQUAL &&
           Test->Opcode != NdOp::INT_NOTEQUAL &&
           Test->Opcode != NdOp::INT_LESS && Test->Opcode != NdOp::INT_SLESS &&
           Test->Opcode != NdOp::INT_LESSEQUAL &&
           Test->Opcode != NdOp::INT_SLESSEQUAL))
        continue;
      for (unsigned I : {0u, 1u}) {
        const auto *Index = loopSource(Test->Inputs[I], false);
        if (!Index)
          continue;
        if (!Cursors.count(key(*Index))) {
          const auto At = frameLoad(*Index);
          if (!At || !Slots.count({*At, Index->Size}))
            continue;
        }
        const auto *Count = loopSource(Test->Inputs[1 - I], true);
        if (Count && readsCount(*Count))
          return true;
      }
    }
    return false;
  }

  // A vector loop can step a byte cursor while its scalar remainder
  // steps an element index. It supplies no element width on its own.
  // Require a zero origin, one fixed step and complete consecutive stores
  // of whole lanes at the matching width.
  using PackedStores = std::map<Key, std::map<uint64_t, const MedOp *>>;
  bool notePackedStore(const MedVar &Cursor, const MedVar &Addr,
                       PackedStores &Groups, std::set<const MedOp *> &Writes) {
    const auto &N = Values[key(Cursor)];
    if (!N.Join || N.Join->Output.Size != TRI.PointerSize)
      return false;
    auto *At = soleUse(Addr);
    if (!At)
      return false;
    uint64_t Offset = 0;
    if (At->Op->Opcode == NdOp::INT_ADD && At->Op->NumInputs == 2 &&
        At->Op->Output.Size == TRI.PointerSize) {
      const auto &Displacement = At->Op->Inputs[1 - At->Index];
      if (!Displacement.isConst() || Displacement.Size != TRI.PointerSize)
        return false;
      Offset = Displacement.ConstVal;
      At = soleUse(At->Op->Output);
    }
    if (!At || At->Index || At->Op->Opcode != NdOp::STORE ||
        At->Op->PrologueSave)
      return false;
    Writes.insert(At->Op);
    return Groups[key(Cursor)].emplace(Offset, At->Op).second;
  }

  bool zeroStart(const MedVar &Start) {
    const auto *V = &Start;
    while (!V->isConst() && charge(1)) {
      const auto *D = Values[key(*V)].Def;
      if (!D || D->Output.Size != V->Size ||
          !((D->NumInputs == 1 &&
             (D->Opcode == NdOp::COPY || D->Opcode == NdOp::INT_ZEXT)) ||
            (D->NumInputs == 2 && D->Opcode == NdOp::SUBBYTES &&
             D->Inputs[1].isConst() && !D->Inputs[1].ConstVal)))
        return false;
      V = &D->Inputs[0];
    }
    return V->isConst() && !V->ConstVal;
  }

  bool wholeLanes(const MedVar &Value, uint16_t Width) {
    std::vector<const MedVar *> Work{&Value};
    while (!Work.empty()) {
      const auto *V = Work.back();
      Work.pop_back();
      if (!charge(1) || V->Size < Width || V->Size % Width)
        return false;
      if (V->Size == Width)
        continue;
      if (V->isConst())
        return false;
      const auto *D = Values[key(*V)].Def;
      if (!D || D->Opcode != NdOp::CONCAT || D->NumInputs != 2 ||
          D->Output.Size != V->Size ||
          D->Inputs[0].Size + D->Inputs[1].Size != V->Size)
        return false;
      Work.push_back(&D->Inputs[0]);
      Work.push_back(&D->Inputs[1]);
    }
    return true;
  }

  bool coversWholeSteps(const PackedStores &Groups, uint16_t Width) {
    for (const auto &[Cursor, Stores] : Groups) {
      const auto &Join = *Values[Cursor].Join;
      if (Join.Args.size() != 2)
        return false;
      uint64_t Step = 0;
      for (const auto &[Offset, Store] : Stores) {
        const auto &Value = Store->Inputs[1];
        if (Offset != Step || Value.Size <= Width || !wholeLanes(Value, Width))
          return false;
        Step += Value.Size;
      }
      bool Updated = false;
      for (const auto &[Pred, Input] : Join.Args) {
        if (Input.Size != TRI.PointerSize)
          return false;
        if (zeroStart(Input))
          continue;
        const auto *D = Input.isConst() ? nullptr : Values[key(Input)].Def;
        if (!D || Updated || D->Opcode != NdOp::INT_ADD || D->NumInputs != 2 ||
            D->Output.Size != TRI.PointerSize || D->Inputs[0] != Join.Output ||
            D->Inputs[0].Size != TRI.PointerSize || !D->Inputs[1].isConst() ||
            D->Inputs[1].ConstVal != Step)
          return false;
        Updated = true;
      }
      if (!Updated)
        return false;
    }
    return true;
  }

public:
  ParameterMemory(const MedFunc &Function, const TargetRegInfo &Registers,
                  const std::set<size_t> &Indices)
      : Func(Function), TRI(Registers), Indices(Indices),
        Offsets(Func, TRI.TheArch, BinaryFormat::Unknown, Func.EntryKind) {}

  // The first parameter of a buffer/count leaf can also describe storage
  // at its call sites. Each external access must write a full element at
  // base + index * width, optionally plus a whole-element displacement.
  // This establishes a stride, never a bound or an alignment guarantee.
  uint16_t indexedWriteBytes(EntryParameter Parameter) {
    if (!collect(Parameter, /*IndexedWrites=*/true) || !Roots.count(0) ||
        Conflicting.count(0))
      return 0;
    const auto &Bases = Roots.at(0);
    std::vector<std::pair<Key, uint16_t>> Work;
    for (const auto &K : Bases)
      Work.emplace_back(K, 0);
    std::set<Key> Seen;
    PackedStores Packed;
    std::set<Key> Cursors;
    std::set<std::pair<int64_t, uint16_t>> Slots;
    std::set<const MedOp *> Writes;
    uint16_t Width = 0;
    bool Spilled = false;
    while (!Work.empty()) {
      const auto [K, Scale] = Work.back();
      Work.pop_back();
      const auto &N = Values[K];
      if (!Seen.insert(K).second || N.crossesJoin() || N.Uses.empty() ||
          !charge(N.Uses.size()))
        return 0;
      for (const auto &[Op, I] : N.Uses) {
        if (Op->Inputs[I].Size != TRI.PointerSize)
          return 0;
        if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
            Op->Output.Size == TRI.PointerSize) {
          Work.emplace_back(key(Op->Output), Scale);
          continue;
        }
        if (Op->Opcode == NdOp::INT_ADD && Op->NumInputs == 2 &&
            Op->Output.Size == TRI.PointerSize) {
          const auto &Offset = Op->Inputs[1 - I];
          if (Offset.Size != TRI.PointerSize)
            return 0;
          if (Scale) {
            if (!Offset.isConst() || Offset.ConstVal % Scale)
              return 0;
            Work.emplace_back(key(Op->Output), Scale);
            continue;
          }
          if (Offset.isConst())
            return 0;
          if (Values[key(Offset)].Join) {
            if (!notePackedStore(Offset, Op->Output, Packed, Writes))
              return 0;
            continue;
          }
          const auto *Product = Values[key(Offset)].Def;
          if (!Product || Product->Opcode != NdOp::INT_MULT ||
              Product->NumInputs != 2 ||
              Product->Output.Size != TRI.PointerSize ||
              Product->Inputs[0].isConst() || !Product->Inputs[1].isConst() ||
              !indexValue(Product->Inputs[0], Parameter))
            return 0;
          const auto Factor = Product->Inputs[1].ConstVal;
          if (Factor != 2 && Factor != 4 && Factor != 8)
            return 0;
          const auto *Index = loopSource(Product->Inputs[0], false);
          if (!Index)
            return 0;
          Cursors.insert(key(*Index));
          if (const auto Slot = frameLoad(*Index))
            Slots.emplace(*Slot, Index->Size);
          Work.emplace_back(key(Op->Output), static_cast<uint16_t>(Factor));
          continue;
        }
        if (Op->Opcode != NdOp::STORE || Op->PrologueSave)
          return 0;
        if (I == 1 && !Spilled && !Scale && Bases.count(K)) {
          std::vector<Key> Reloads;
          std::set<const MedOp *> Other;
          if (!reloads(*Op, Reloads, Other, /*IndexedWrites=*/true) ||
              Reloads.empty())
            return 0;
          for (const auto &V : Reloads)
            Work.emplace_back(V, 0);
          Spilled = true;
          continue;
        }
        if (I || !Scale || Op->Inputs[1].Size != Scale ||
            (Width && Scale != Width))
          return 0;
        Writes.insert(Op);
        Width = Scale;
      }
    }
    for (const auto *Op : Memory)
      if (!Writes.count(Op) && !Offsets.offset(Op->Inputs[0]) &&
          !(Op->Opcode == NdOp::LOAD && Op->Inputs[0].isConst()))
        return 0;
    if (!Width || !coversWholeSteps(Packed, Width) ||
        !comparesCount(Cursors, Slots))
      return 0;
    return Width;
  }

  std::map<size_t, bool> infer(EntryParameter Parameter) {
    std::map<size_t, bool> Result;
    if (!collect(Parameter))
      return Result;
    for (const auto &[I, Inputs] : Roots)
      if (!Indices.count(I) && !Conflicting.count(I))
        if (const auto Signed = signedBytes(Inputs, Parameter))
          Result.emplace(I, *Signed);
    return Result;
  }
};

} // namespace neverd::detail

#endif // NEVERD_IR_MED_PASS_MEDPARAMETERMEMORY_H
