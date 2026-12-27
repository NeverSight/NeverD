//===- MedStackRecurrence.cpp - Counted stack recurrence bounds ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Prove finite unsigned iterations before bounding changing stack addresses.

#include "MedStackRecurrence.h"

#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/APInt.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {
namespace {

using Key = std::tuple<MedVar::VarKind, int, int>;
Key key(const MedVar &Value) { return {Value.Kind, Value.Id, Value.SSAVer}; }
bool same(const MedVar &A, const MedVar &B) {
  return key(A) == key(B) && A.Size == B.Size && A.TheArch == B.TheArch &&
         A.RenameTag == B.RenameTag &&
         (A.Kind != MedVar::Reg || A.RegOff == B.RegOff);
}
bool pure(const MedOp &Op) {
  return !Op.Dead && Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Op.IntrinsicOutputs.empty() &&
         Op.RegistrationRoot == MedOp::RegistrationRootKind::None;
}
bool scalarConstant(const MedVar &Value, unsigned Width) {
  return Value.isConst() && Value.Size == Width &&
         !isAddressProvenance(Value.Provenance);
}

class RecurrenceProof {
  struct Definition {
    const MedOp *Op = nullptr;
    const MedVar *Output = nullptr;
    int Block = -1;
    bool Ambiguous = false;
    const PhiNode *Phi = nullptr;
  };
  const MedFunc &Func;
  size_t &Remaining;
  std::map<Key, Definition> Definitions;

  bool charge(size_t Count = 1) {
    if (Count > Remaining) {
      Remaining = 0;
      return false;
    }
    Remaining -= Count;
    return true;
  }
  const Definition *definition(const MedVar &Value) const {
    const auto It = Definitions.find(key(Value));
    return It == Definitions.end() || It->second.Ambiguous ||
                   !same(*It->second.Output, Value)
               ? nullptr
               : &It->second;
  }
  // Only discard transfers that preserve every bit of the counter. This
  // includes the x86 low-dword / zero-extension copies around a 32-bit write.
  std::optional<MedVar> peel(MedVar Value, unsigned Width) {
    std::set<Key> Seen;
    while (true) {
      if (!charge() || Value.Size < Width || !Seen.insert(key(Value)).second)
        return {};
      const auto *Def = definition(Value);
      if (!Def || !Def->Op)
        return Value;
      const auto &Op = *Def->Op;
      if (!pure(Op))
        return {};
      if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) &&
          Op.NumInputs == 1 && Op.Inputs[0].Size >= Width &&
          (Op.Opcode != NdOp::COPY || Op.Inputs[0].Size == Value.Size))
        Value = Op.Inputs[0];
      else if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
               Op.Inputs[1].isConst() && !Op.Inputs[1].ConstVal &&
               !isAddressProvenance(Op.Inputs[1].Provenance) &&
               Op.Inputs[0].Size >= Value.Size)
        Value = Op.Inputs[0];
      else
        return Value;
    }
  }

  std::optional<std::pair<const Definition *, uint64_t>>
  step(const MedVar &Back, const MedVar &Header) {
    const auto Value = peel(Back, Header.Size);
    const auto *Def = Value ? definition(*Value) : nullptr;
    if (!Def || !Def->Op || !pure(*Def->Op) || !Header.Size ||
        Header.Size > sizeof(uint64_t) || Def->Op->Output.Size != Header.Size)
      return {};
    const auto &Op = *Def->Op;
    if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
        Op.NumInputs != 2 || !same(Op.Inputs[0], Header) ||
        !scalarConstant(Op.Inputs[1], Header.Size))
      return {};
    const uint64_t Mask = UINT64_MAX >> ((8 - Header.Size) * 8);
    const uint64_t Delta =
        (Op.Opcode == NdOp::INT_ADD ? Op.Inputs[1].ConstVal
                                    : uint64_t{0} - Op.Inputs[1].ConstVal) &
        Mask;
    return std::pair{Def, Delta};
  }

  bool index() {
    if (!charge(Func.Blocks.size()))
      return false;
    for (const auto &Block : Func.Blocks) {
      if (!charge(Block.Phis.size() + Block.Ops.size() + 1) || Block.Id < 0 ||
          size_t(Block.Id) >= Func.Blocks.size() ||
          &Func.Blocks[Block.Id] != &Block)
        return false;
      const auto Add = [&](const MedVar &Value, const MedOp *Op,
                           const PhiNode *Phi) {
        if (!Value.Size || Value.isConst())
          return;
        auto [It, New] = Definitions.emplace(
            key(Value), Definition{Op, &Value, Block.Id, false, Phi});
        if (!New)
          It->second.Ambiguous = true;
      };
      for (const auto &Phi : Block.Phis)
        Add(Phi.Output, nullptr, &Phi);
      for (const auto &Op : Block.Ops)
        Add(Op.Output, &Op, nullptr);
    }
    return true;
  }

  const MedOp *operation(const MedVar &V) const {
    const auto *D = definition(V);
    return D && D->Op && pure(*D->Op) ? D->Op : nullptr;
  }

  // The edge to To is taken exactly when V differs from Limit. In
  // particular, the nonzero guard must test the *same* value as the seed.
  bool takesWhenDifferent(const MedBlock &From, const MedBlock &To,
                          const MedVar &V, uint64_t Limit) const {
    if (From.Succs.size() != 2 || From.Ops.empty() || V.Id < 0 || V.isConst())
      return false;
    const auto &Br = From.Ops.back();
    if (Br.Opcode != NdOp::COND_BR || !pure(Br) || Br.NumInputs != 2 ||
        !Br.Inputs[0].isConst())
      return false;
    const auto *Test = operation(Br.Inputs[1]);
    if (Test && Test->Opcode == NdOp::BOOL_OR && Test->NumInputs == 2) {
      const unsigned I = Test->Inputs[0].isConst() ? 0 : 1;
      if (scalarConstant(Test->Inputs[I], 1) && !Test->Inputs[I].ConstVal)
        Test = operation(Test->Inputs[1 - I]);
    }
    if (!Test || Test->NumInputs != 2 ||
        (Test->Opcode != NdOp::INT_EQUAL && Test->Opcode != NdOp::INT_NOTEQUAL))
      return false;
    const unsigned I = Test->Inputs[0].isConst() ? 0 : 1;
    const auto &Compared = Test->Inputs[1 - I];
    if (!scalarConstant(Test->Inputs[I], V.Size) ||
        Test->Inputs[I].ConstVal != Limit || Compared.Size != V.Size)
      return false;
    if (!same(Compared, V)) {
      const auto *Mask = operation(Compared);
      if (!Mask || Mask->Opcode != NdOp::INT_AND || Mask->NumInputs != 2 ||
          !same(Mask->Inputs[0], V) || !same(Mask->Inputs[1], V))
        return false;
    }
    const bool Taken = Test->Opcode == NdOp::INT_NOTEQUAL;
    bool Found = false;
    for (int Id : From.Succs) {
      if (Id < 0 || size_t(Id) >= Func.Blocks.size() ||
          (Func.Blocks[Id].StartAddr == Br.Inputs[0].ConstVal) !=
              ((To.Id == Id) == Taken))
        return false;
      Found |= Id == To.Id;
    }
    return Found && From.Succs[0] != From.Succs[1];
  }

  // A wider countdown seeded by a narrow unsigned value still permits a
  // full-width wrap if zero can enter the loop. Require a dominating guard.
  std::optional<uint64_t> iterations(const MedBlock &Loop,
                                     const MedBlock &Entry) {
    if (!charge(Loop.Phis.size()))
      return {};
    for (const auto &Phi : Loop.Phis) {
      const auto &Count = Phi.Output;
      if (Phi.Args.size() != 2 || Phi.ExceptionalEntry || !definition(Count))
        continue;
      const unsigned Back = Phi.Args[0].first == Loop.Id ? 0 : 1;
      const auto &[From, Initial] = Phi.Args[1 - Back];
      const auto &[Latch, Next] = Phi.Args[Back];
      if (Latch != Loop.Id || From != Entry.Id || Initial.Size != Count.Size ||
          Next.Size != Count.Size)
        continue;
      const auto Change = step(Next, Count);
      if (!Change || Change->first->Block != Loop.Id ||
          Change->second != llvm::maxUIntN(8 * Count.Size) ||
          (!takesWhenDifferent(Loop, Loop, Count, 1) &&
           !takesWhenDifferent(Loop, Loop, Next, 0)))
        continue;
      if (scalarConstant(Initial, Count.Size) && Initial.ConstVal)
        return Initial.ConstVal;
      const auto *Ext = operation(Initial);
      if (!Ext || Ext->Opcode != NdOp::INT_ZEXT || Ext->NumInputs != 1 ||
          !Ext->Inputs[0].Size || Ext->Inputs[0].Size >= Count.Size ||
          Entry.Preds.size() != 1 || !Entry.Id ||
          !Entry.ExceptionalPreds.empty() ||
          Func.ModuleAnalysisRoots.count(Entry.StartAddr))
        continue;
      const int Guard = Entry.Preds.front();
      if (Guard >= 0 && size_t(Guard) < Func.Blocks.size() &&
          takesWhenDifferent(Func.Blocks[Guard], Entry, Ext->Inputs[0], 0))
        return llvm::maxUIntN(8 * Ext->Inputs[0].Size);
    }
    return {};
  }

  // Compilers can walk two arrays with one cursor: (base - origin) +
  // phi(origin + index, cursor + stride). Cancellation is modulo the
  // *same* pointer width. Only the resulting displacement must not wrap.
  std::optional<EntryStackOffsetRange>
  cursorRange(const MedVar &Cursor, const MedVar *Delta,
              EntryStackOffsetProof &Offsets) {
    const auto *Def = definition(Cursor);
    if (!Def || !Def->Phi || Def->Phi->ExceptionalEntry ||
        Def->Phi->Args.size() != 2 || (Cursor.Size != 4 && Cursor.Size != 8))
      return {};
    const auto &Loop = Func.Blocks[Def->Block];
    const auto &Args = Def->Phi->Args;
    const unsigned Back = Args[0].first == Loop.Id ? 0 : 1;
    const auto &[From, Initial] = Args[1 - Back];
    const auto &[Latch, Next] = Args[Back];
    if (Latch != Loop.Id || !Loop.Id || Loop.Preds.size() != 2 ||
        !Loop.ExceptionalPreds.empty() || From == Loop.Id || From < 0 ||
        size_t(From) >= Func.Blocks.size() ||
        std::minmax(Loop.Preds[0], Loop.Preds[1]) != std::minmax(From, Latch) ||
        Func.ModuleAnalysisRoots.count(Loop.StartAddr) ||
        Initial.Size != Cursor.Size || Next.Size != Cursor.Size)
      return {};
    const auto Advance = step(Next, Cursor);
    if (!Advance || Advance->first->Block != Loop.Id)
      return {};
    std::optional<int64_t> Base;
    uint64_t Index = 0;
    if (Delta) {
      const auto *Diff = operation(*Delta);
      const auto *Add = operation(Initial);
      if (Delta->Size != Cursor.Size || !Diff || !Add ||
          Diff->Opcode != NdOp::INT_SUB || Diff->NumInputs != 2 ||
          Add->Opcode != NdOp::INT_ADD || Add->NumInputs != 2)
        return {};
      const auto &Origin = Diff->Inputs[1];
      const unsigned I = same(Origin, Add->Inputs[0]) ? 0 : 1;
      if (Diff->Inputs[0].Size != Cursor.Size || Origin.Size != Cursor.Size ||
          Origin.Id < 0 || Origin.isConst() || !same(Origin, Add->Inputs[I]) ||
          Add->Inputs[1 - I].Size != Cursor.Size)
        return {};
      const auto *Ext = operation(Add->Inputs[1 - I]);
      if (!Ext || Ext->Opcode != NdOp::INT_ZEXT || Ext->NumInputs != 1 ||
          !Ext->Inputs[0].Size || Ext->Inputs[0].Size >= Cursor.Size)
        return {};
      Index = llvm::maxUIntN(8 * Ext->Inputs[0].Size);
      Base = Offsets.offset(Diff->Inputs[0]);
    } else {
      Base = Offsets.offset(Initial);
    }
    const auto Trips = iterations(Loop, Func.Blocks[From]);
    const int64_t Stride = llvm::SignExtend64(Advance->second, Cursor.Size * 8);
    int64_t Change, Low, High;
    if (!Base || !Trips || *Trips > INT64_MAX ||
        llvm::MulOverflow(Stride, int64_t(*Trips - 1), Change) ||
        llvm::AddOverflow(*Base, std::min<int64_t>(0, Change), Low) ||
        llvm::AddOverflow(*Base, int64_t(Index), High) ||
        llvm::AddOverflow(High, std::max<int64_t>(0, Change), High) ||
        !llvm::isIntN(Cursor.Size * 8, Low) ||
        !llvm::isIntN(Cursor.Size * 8, High))
      return {};
    return EntryStackOffsetRange{Low, High};
  }

public:
  RecurrenceProof(const MedFunc &Func, size_t &Remaining)
      : Func(Func), Remaining(Remaining) {}

  void boundCursors(
      llvm::ArrayRef<MedVar> Addresses,
      llvm::MutableArrayRef<std::optional<EntryStackOffsetRange>> Ranges,
      EntryStackOffsetProof &Offsets) {
    if (!index())
      return;
    for (size_t I = 0; I != Addresses.size(); ++I) {
      if (Ranges[I])
        continue;
      const auto &Address = Addresses[I];
      Ranges[I] = cursorRange(Address, nullptr, Offsets);
      const auto *Add = operation(Address);
      if (!Ranges[I] && Add && Add->Opcode == NdOp::INT_ADD &&
          Add->NumInputs == 2 && Add->Inputs[0].Size == Address.Size &&
          Add->Inputs[1].Size == Address.Size)
        for (unsigned J = 0; J != 2 && !Ranges[I]; ++J)
          Ranges[I] = cursorRange(Add->Inputs[J], &Add->Inputs[1 - J], Offsets);
      if (!Ranges[I])
        return;
    }
  }

  std::optional<CountedStackRecurrence> prove(const PhiNode &Stack) {
    if (Func.SkippedSSA || Func.AnalystStackFrame || Stack.ExceptionalEntry ||
        Stack.Args.size() != 2 || Stack.Output.Kind != MedVar::Reg ||
        (Stack.Output.Size != 4 && Stack.Output.Size != 8) ||
        Stack.Output.TheArch == Arch::Unknown)
      return {};
    const auto &TRI = getTargetRegInfo(Stack.Output.TheArch);
    if (Stack.Output.RegOff != TRI.StackPointer ||
        Stack.Output.Size != TRI.PointerSize || !index())
      return {};
    const auto *Def = definition(Stack.Output);
    if (!Def || Def->Phi != &Stack)
      return {};
    const auto *Header = &Func.Blocks[Def->Block];
    if (Header->Preds.size() != 2 || Header->Succs.size() != 2 ||
        !Header->ExceptionalPreds.empty() || Header->Ops.empty())
      return {};
    const auto &Branch = Header->Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.Dead ||
        Branch.NumInputs != 2 || !Branch.Inputs[0].isConst())
      return {};
    const auto *Guard = definition(Branch.Inputs[1]);
    if (!Guard || !Guard->Op || Guard->Block != Header->Id ||
        !pure(*Guard->Op) || Guard->Op->NumInputs != 2)
      return {};
    const auto &Compare = *Guard->Op;
    const bool ContinueOnTrue = Compare.Opcode == NdOp::INT_LESS;
    if (!ContinueOnTrue && Compare.Opcode != NdOp::INT_LESSEQUAL)
      return {};
    const MedVar &Counter = Compare.Inputs[ContinueOnTrue ? 0 : 1];
    const MedVar &Limit = Compare.Inputs[ContinueOnTrue ? 1 : 0];
    if (!Counter.Size || Counter.Size > sizeof(uint64_t) ||
        !scalarConstant(Limit, Counter.Size))
      return {};
    const auto CountPhi = std::find_if(
        Header->Phis.begin(), Header->Phis.end(),
        [&](const auto &Phi) { return same(Phi.Output, Counter); });
    if (CountPhi == Header->Phis.end() || CountPhi->ExceptionalEntry ||
        CountPhi->Args.size() != 2 || !definition(Counter))
      return {};
    const uint64_t Mask = UINT64_MAX >> ((8 - Counter.Size) * 8);
    const uint64_t Bound = Limit.ConstVal & Mask;
    if (!Bound)
      return {};
    for (unsigned Back = 0; Back != 2; ++Back) {
      const auto StackStep = step(Stack.Args[Back].second, Stack.Output);
      if (!StackStep)
        continue;
      const int BackId = Stack.Args[Back].first;
      const int EntryId = Stack.Args[Back ^ 1u].first;
      if (BackId < 0 || EntryId < 0 || BackId == EntryId ||
          size_t(BackId) >= Func.Blocks.size() ||
          size_t(EntryId) >= Func.Blocks.size() || BackId == Header->Id ||
          EntryId == Header->Id ||
          std::set<int>(Header->Preds.begin(), Header->Preds.end()) !=
              std::set<int>{BackId, EntryId})
        return {};
      const auto Arg = [&](int Pred) -> const MedVar * {
        const MedVar *Found = nullptr;
        for (const auto &[P, V] : CountPhi->Args)
          if (P == Pred) {
            if (Found)
              return nullptr;
            Found = &V;
          }
        return Found;
      };
      const auto *Incoming = Arg(EntryId);
      const auto *Changed = Arg(BackId);
      if (!Incoming || !Changed)
        return {};
      const auto Initial = peel(*Incoming, Counter.Size);
      const auto CountStep = step(*Changed, Counter);
      if (!Initial || !scalarConstant(*Initial, Counter.Size) || !CountStep ||
          !CountStep->second || CountStep->second > Mask - (Bound - 1))
        return {};
      const uint64_t First = Initial->ConstVal & Mask;
      if (First >= Bound)
        return {};
      // Rounding up without overflow. The last header visit may already fail
      // the guard; the guard still bounds the preceding update's operands.
      const uint64_t Trips = (Bound - First - 1) / CountStep->second + 1;
      const int64_t Delta =
          llvm::APInt(Stack.Output.Size * 8, StackStep->second).getSExtValue();
      int64_t Change;
      if (!Delta || Trips > INT64_MAX ||
          llvm::MulOverflow(Delta, int64_t(Trips), Change))
        return {};

      std::vector<std::set<int>> Preds(Func.Blocks.size());
      for (const auto &Block : Func.Blocks) {
        if (!charge(Block.Succs.size() + Block.Preds.size() + 1))
          return {};
        std::set<int> Unique;
        for (int Succ : Block.Succs) {
          if (Succ < 0 || size_t(Succ) >= Func.Blocks.size() ||
              !Unique.insert(Succ).second)
            return {};
          Preds[Succ].insert(Block.Id);
        }
      }
      for (const auto &Block : Func.Blocks)
        if (Preds[Block.Id] !=
                std::set<int>(Block.Preds.begin(), Block.Preds.end()) ||
            Preds[Block.Id].size() != Block.Preds.size())
          return {};
      std::set<int> Body;
      std::vector<int> Pending{BackId};
      while (!Pending.empty()) {
        const int Id = Pending.back();
        Pending.pop_back();
        if (!charge() || Id == EntryId || !Id)
          return {};
        if (Id == Header->Id || !Body.insert(Id).second)
          continue;
        const auto &Block = Func.Blocks[Id];
        if (!Block.ExceptionalPreds.empty() || Block.Preds.empty() ||
            !charge(Block.Preds.size()))
          return {};
        Pending.insert(Pending.end(), Block.Preds.begin(), Block.Preds.end());
      }
      for (va_t Root : Func.ModuleAnalysisRoots) {
        if (!charge() || Root == Header->StartAddr)
          return {};
        for (int Id : Body) {
          if (!charge() || Root == Func.Blocks[Id].StartAddr)
            return {};
        }
      }
      int Continue = -1;
      bool SawTarget = false;
      for (int Succ : Header->Succs) {
        const bool Taken =
            Func.Blocks[Succ].StartAddr == Branch.Inputs[0].ConstVal;
        SawTarget |= Taken;
        if (Taken == ContinueOnTrue)
          Continue = Succ;
        if (Body.count(Succ) != size_t(Taken == ContinueOnTrue))
          return {};
      }
      if (!SawTarget || Continue < 0 || !Body.count(Continue))
        return {};
      const auto OnceOnEveryBackedge = [&](int Update) {
        if (!Body.count(Update))
          return false;
        std::set<int> Seen;
        std::vector<int> Work{BackId};
        while (!Work.empty()) {
          const int Id = Work.back();
          Work.pop_back();
          if (!charge() || Id == Header->Id)
            return false;
          if (Id == Update || !Seen.insert(Id).second)
            continue;
          if (!charge(Func.Blocks[Id].Preds.size()))
            return false;
          Work.insert(Work.end(), Func.Blocks[Id].Preds.begin(),
                      Func.Blocks[Id].Preds.end());
        }
        Seen.clear();
        Work = Func.Blocks[Update].Succs;
        while (!Work.empty()) {
          const int Id = Work.back();
          Work.pop_back();
          if (!charge() || Id == Update)
            return false;
          if (!Body.count(Id) || !Seen.insert(Id).second)
            continue;
          if (!charge(Func.Blocks[Id].Succs.size()))
            return false;
          Work.insert(Work.end(), Func.Blocks[Id].Succs.begin(),
                      Func.Blocks[Id].Succs.end());
        }
        return true;
      };
      if (!OnceOnEveryBackedge(StackStep->first->Block) ||
          !OnceOnEveryBackedge(CountStep->first->Block))
        return {};
      return CountedStackRecurrence{Stack.Args[Back ^ 1u].second,
                                    std::min(Change, int64_t{0}),
                                    std::max(Change, int64_t{0})};
    }
    return {};
  }
};

} // namespace

std::optional<CountedStackRecurrence>
countedStackRecurrence(const MedFunc &Func, const PhiNode &Stack,
                       size_t &Remaining) {
  return RecurrenceProof(Func, Remaining).prove(Stack);
}

void boundCountedFrameCursors(
    const MedFunc &Func, llvm::ArrayRef<MedVar> Addresses,
    llvm::MutableArrayRef<std::optional<EntryStackOffsetRange>> Ranges,
    EntryStackOffsetProof &Offsets, size_t &Remaining) {
  RecurrenceProof(Func, Remaining).boundCursors(Addresses, Ranges, Offsets);
}

} // namespace neverd
