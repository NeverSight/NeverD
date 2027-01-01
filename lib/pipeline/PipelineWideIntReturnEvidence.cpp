//===- PipelineWideIntReturnEvidence.cpp - Register-pair evidence --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Requires a high-word carrier on every return path, including independent
/// roots, before promoting a 32-bit function to a register-pair result.
///
//===----------------------------------------------------------------------===//

#include "PipelineWideIntReturnDetail.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedReturnArguments.h"
#include "neverd/ir/med/X86/X86RegistrationFrame.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

unsigned pairResultWordBytes(const TargetRegInfo &TRI) {
  return isAVR(TRI.TheArch) ? TRI.integerReturnWordBytes() : TRI.PointerSize;
}

namespace {

/// The byte offset, in a pair result, of the word the second carrier holds:
/// the high word's, but on the AVR, whose first carrier holds the high word,
/// the low word's.
unsigned secondWordOffset(const TargetRegInfo &TRI) {
  return isAVR(TRI.TheArch) ? TRI.integerReturnWordOffset(1) : TRI.PointerSize;
}

} // namespace
namespace {

using ValueKey = std::tuple<MedVar::VarKind, int, int>;
ValueKey key(const MedVar &Value) {
  return {Value.Kind, Value.Id, Value.SSAVer};
}

bool isEntryIdentity(const MedOp &Op) {
  return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
         Op.Output == Op.Inputs[0];
}

class PairReturnEvidence {
  const MedFunc &Func;
  const TargetRegInfo &TRI;
  const int EntryBlock;
  const bool ShiftReturnsInputOnZero;
  std::map<int, const MedBlock *> Blocks;
  std::map<ValueKey, std::pair<const MedOp *, int>> Definitions;
  std::map<ValueKey, std::pair<const PhiNode *, int>> Phis;

  bool isIncomingWord(const MedVar &V, uint64_t Reg) const {
    if (V.Kind != MedVar::Reg || V.RegOff != Reg ||
        V.Size != pairResultWordBytes(TRI))
      return false;
    const auto It = Definitions.find(key(V));
    return It == Definitions.end()
               ? V.SSAVer == 0 && !Phis.count(key(V))
               : It->second.second == EntryBlock &&
                     isIncomingRegisterCopy(*It->second.first);
  }

  // An i386 LEA can hide the base of the low result behind the lifter's
  // 32-bit address calculation, extension and low view. Only follow the
  // temporaries of this instruction, not other uses of a returned pair.
  bool usesHighWordAsBase(const MedBlock &Block, const MedOp &Low,
                          const MedVar &High) const {
    if (TRI.TheArch != Arch::X86 || High.Size != 4 || Low.Output.Size != 4 ||
        Low.Opcode != NdOp::COPY || Low.NumInputs != 1)
      return false;
    const auto Local = [&](const MedVar &V, unsigned Size) -> const MedOp * {
      if (V.Kind != MedVar::Temp || V.Size != Size)
        return nullptr;
      const auto It = Definitions.find(key(V));
      if (It == Definitions.end() || It->second.second != Block.Id)
        return nullptr;
      const auto *Def = It->second.first;
      return Def->Addr == Low.Addr && Def->Output.Size == Size ? Def : nullptr;
    };
    const auto *View = Local(Low.Inputs[0], 4);
    if (!View || View->Opcode != NdOp::SUBBYTES || View->NumInputs != 2 ||
        !View->Inputs[1].isConst() || View->Inputs[1].ConstVal != 0)
      return false;
    const auto *Ext = Local(View->Inputs[0], 8);
    if (!Ext || Ext->Opcode != NdOp::INT_ZEXT || Ext->NumInputs != 1 ||
        Ext->Inputs[0].Size != 4)
      return false;
    const auto &Address = Ext->Inputs[0];
    if (Address == High)
      return true;
    const auto *Add = Local(Address, 4);
    return Add && Add->Opcode == NdOp::INT_ADD && Add->NumInputs == 2 &&
           Add->Inputs[0].Size == 4 && Add->Inputs[0] == High &&
           Add->Inputs[1].isConst();
  }

  // i386 epilogues can discard a reserved word with POP EDX. An
  // address-taken callback is not an EDX:EAX producer if even one path
  // reaches the pop without having supplied that word. A PUSH or an
  // explicit write to the reservation is different.
  bool popsUnwrittenWord(const MedBlock &Block, size_t Index) const {
    if (TRI.TheArch != Arch::X86 || Index < 2)
      return false;
    const MedOp &Copy = Block.Ops[Index];
    // SSA can fold the separate write of the incremented stack pointer.
    const MedOp &Previous = Block.Ops[Index - 1];
    if (Index >= 3 && Previous.Opcode == NdOp::COPY &&
        Previous.Addr == Copy.Addr && Previous.Output.Kind == MedVar::Reg &&
        Previous.Output.RegOff == TRI.StackPointer && Previous.NumInputs == 1 &&
        Previous.Inputs[0] == Block.Ops[Index - 2].Output)
      --Index;
    const MedOp &Advance = Block.Ops[Index - 1], &Read = Block.Ops[Index - 2];
    if (Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
        Advance.Opcode != NdOp::INT_ADD || Advance.NumInputs != 2 ||
        Read.Opcode != NdOp::LOAD || Read.NumInputs != 1 ||
        Copy.Addr != Read.Addr || Advance.Addr != Read.Addr ||
        !(Copy.Inputs[0] == Read.Output) ||
        !(Advance.Inputs[0] == Read.Inputs[0]) ||
        !Advance.Inputs[1].isConst() ||
        Advance.Inputs[1].ConstVal != TRI.PointerSize)
      return false;
    const MedVar &SP = Read.Inputs[0];
    if (SP.Kind != MedVar::Reg || SP.RegOff != TRI.StackPointer)
      return false;
    const auto It = Definitions.find(key(SP));
    if (It == Definitions.end())
      return false;
    const auto *Reserve = It->second.first;
    if (Reserve->Opcode != NdOp::INT_SUB || Reserve->NumInputs != 2 ||
        Reserve->Inputs[0].Kind != MedVar::Reg ||
        Reserve->Inputs[0].RegOff != TRI.StackPointer ||
        !Reserve->Inputs[1].isConst() ||
        Reserve->Inputs[1].ConstVal < TRI.PointerSize)
      return false;
    // Walk only paths on which the new SP has not been used, including
    // to form a spilled address or to pass a pointer into a call.
    std::vector<std::pair<const MedBlock *, size_t>> Work{{&Block, Index - 2}};
    std::set<int> Seen;
    while (!Work.empty()) {
      auto [B, End] = Work.back();
      Work.pop_back();
      if (!Seen.insert(B->Id).second)
        continue;
      bool Used = false;
      while (End && !Used) {
        const auto &Op = B->Ops[--End];
        if (&Op == Reserve)
          return true;
        // A store can name this word via a different frame base.
        Used = Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::ATOMIC_ADD ||
               Op.Opcode == NdOp::ATOMIC_XCHG;
        for (unsigned I = 0; I < Op.NumInputs && !Used; ++I)
          Used = Op.Inputs[I] == SP;
      }
      if (!Used)
        for (int Id : B->Preds)
          if (const auto P = Blocks.find(Id); P != Blocks.end())
            Work.emplace_back(P->second, P->second->Ops.size());
    }
    return false;
  }

  bool testsIncomingZero(const MedOp &Branch, bool Taken, uint64_t Reg) const {
    auto Definition = [&](const MedVar &V) -> const MedOp * {
      const auto It = Definitions.find(key(V));
      return It == Definitions.end() ? nullptr : It->second.first;
    };
    const MedOp *Cmp = Definition(Branch.Inputs[1]);
    if (Cmp && Cmp->Opcode == NdOp::BOOL_NOT && Cmp->NumInputs == 1) {
      Taken = !Taken;
      Cmp = Definition(Cmp->Inputs[0]);
    }
    if (!Cmp || Cmp->NumInputs != 2 ||
        Cmp->Opcode != (Taken ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL))
      return false;
    const MedVar *Word = &Cmp->Inputs[0], *Zero = &Cmp->Inputs[1];
    if (Word->isConst())
      std::swap(Word, Zero);
    return Zero->isConst() && Zero->ConstVal == 0 && Zero->Size == Word->Size &&
           isIncomingWord(*Word, Reg);
  }

  bool dominatesEdge(int Definition, int Predecessor) const {
    std::vector<int> Pending{Predecessor};
    std::set<int> Seen;
    bool ReachedDefinition = false;
    while (!Pending.empty()) {
      const int Id = Pending.back();
      Pending.pop_back();
      if (Id == Definition) {
        ReachedDefinition = true;
        continue;
      }
      if (!Seen.insert(Id).second)
        continue;
      const auto It = Blocks.find(Id);
      if (It == Blocks.end() || Id == EntryBlock || It->second->Preds.empty() ||
          !It->second->ExceptionalPreds.empty())
        return false;
      Pending.insert(Pending.end(), It->second->Preds.begin(),
                     It->second->Preds.end());
    }
    return ReachedDefinition;
  }

  // A checked call can branch around another call. On the detour the
  // compiler saves both words in nonvolatile registers and restores them.
  // Copy propagation names the original SSA values at both restores, so
  // neither a no-return assumption nor a guessed register mask is needed.
  bool
  forwardsRestoredPair(const MedBlock &Join,
                       llvm::function_ref<bool(const MedOp &)> Forward) const {
    if (Join.Id == EntryBlock || Join.Preds.size() != 2 ||
        Join.Preds.front() == Join.Preds.back() ||
        !Join.ExceptionalPreds.empty())
      return false;
    const auto Word = [&](const MedVar &V, uint64_t Reg) {
      return V.Kind == MedVar::Reg && V.RegOff == Reg &&
             V.Size == pairResultWordBytes(TRI) && V.Id >= 0 && V.SSAVer >= 0;
    };
    for (int Direct : Join.Preds) {
      int Restore =
          Direct == Join.Preds.front() ? Join.Preds.back() : Join.Preds.front();
      const auto Source = Blocks.find(Direct);
      if (Source == Blocks.end() || !dominatesEdge(Direct, Restore))
        continue;
      auto Original = [&](uint64_t Reg) -> const MedVar * {
        const MedVar *Value = nullptr;
        for (const PhiNode &Phi : Join.Phis) {
          if (Phi.Output.Kind != MedVar::Reg || Phi.Output.RegOff != Reg)
            continue;
          if (Value || Phi.ExceptionalEntry || Phi.Args.size() != 2 ||
              !Word(Phi.Output, Reg))
            return nullptr;
          auto *A = &Phi.Args.front(), *B = &Phi.Args.back();
          if (B->first == Direct)
            std::swap(A, B);
          if (A->first != Direct || B->first != Restore ||
              !Word(A->second, Reg) || !Word(B->second, Reg))
            return nullptr;
          const auto It = Definitions.find(key(B->second));
          if (It == Definitions.end() || It->second.second != Restore)
            return nullptr;
          const MedOp &Copy = *It->second.first;
          if (Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
              !Word(Copy.Inputs[0], Reg) || Copy.Inputs[0] != A->second)
            return nullptr;
          Value = &A->second;
        }
        return Value;
      };
      const MedVar *First = Original(TRI.IntReturnReg);
      if (!First || !Original(TRI.IntReturnReg2))
        continue;
      for (const MedOp &Op : llvm::reverse(Source->second->Ops)) {
        if (Op.Opcode == NdOp::CALL)
          return Op.Output == *First && Forward(Op);
        if (Op.Opcode == NdOp::INDIR_CALL || !Op.IntrinsicOutputs.empty() ||
            (Op.Output.Kind == MedVar::Reg &&
             (Op.Output.RegOff == TRI.IntReturnReg ||
              Op.Output.RegOff == TRI.IntReturnReg2)))
          break;
      }
    }
    return false;
  }

  // MedVar equality identifies the SSA name. A returned word must
  // retain its physical register and its entire width as well.
  static bool sameRegisterWord(const MedVar &A, const MedVar &B) {
    return A.Kind == MedVar::Reg && A == B && A.RegOff == B.RegOff &&
           A.Size == B.Size;
  }

  bool splitsPair(llvm::ArrayRef<MedOp> Ops, const MedVar &Low,
                  const MedVar &High) const {
    if (Ops.size() < 3)
      return false;
    const auto &Provider = Ops.front();
    const unsigned Width = pairResultWordBytes(TRI);
    if (Provider.Output.Kind != MedVar::Temp ||
        Provider.Output.Size != 2 * Width)
      return false;
    auto Slice = [&](const MedOp &Op, const MedVar &Word, uint64_t Reg,
                     unsigned Offset) {
      return Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
             Op.Inputs[0] == Provider.Output &&
             Op.Inputs[0].Size == 2 * Width && Op.Inputs[1].isConst() &&
             Op.Inputs[1].ConstVal == Offset && Op.Output.Kind == MedVar::Reg &&
             Op.Output.RegOff == Reg && Op.Output.Size == Width &&
             sameRegisterWord(Op.Output, Word);
    };
    return Slice(Ops[1], Low, TRI.IntReturnReg, 0) &&
           Slice(Ops[2], High, TRI.IntReturnReg2, Width);
  }

  // A protected call may save both words while its handler returns
  // directly through the shared epilogue. Require both checked sites
  // to call the same provider, with the saved pair on the other edge.
  bool sameRegistrationProvider(const RegistrationDisplayFacts &View,
                                const MedOp &Call, int Other, const MedVar &Low,
                                const MedVar &High) const {
    auto Site = [&](const MedOp &Op) {
      const auto It = View.PrivateStackCalls.find({Op.Addr, Op.OriginSeq});
      return It != View.PrivateStackCalls.end() && Op.Opcode == NdOp::CALL &&
             Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
             Op.Inputs[0].ConstVal == It->second.Target && Op.CallSiteId &&
             !Op.SourceCallHint && !Op.ScalarCallSignature &&
             !Op.IntegerCallSignature && !Op.RegisterReturnFields &&
             !Op.DoesNotReturn && !Op.IsTailCall && !Op.PreservesCallerSaved;
    };
    const auto It = Blocks.find(Other);
    if (It == Blocks.end() || !Site(Call))
      return false;
    const auto &Ops = It->second->Ops;
    for (const auto &[I, Op] : llvm::enumerate(Ops))
      if (Op.Opcode == NdOp::CALL && Site(Op) &&
          Op.CallSiteId != Call.CallSiteId && Op.Addr != Call.Addr &&
          Op.Inputs[0] == Call.Inputs[0] &&
          splitsPair(llvm::ArrayRef(Ops).drop_front(I), Low, High))
        return true;
    return false;
  }

  // A no-argument callback can have a direct fast path. Check both
  // projections of the *same* wide call, then match its equality edge
  // with the target dispatched through EAX on the other edge.
  const MedOp *guardedDispatch(const MedBlock &Join, const MedBlock &Indirect,
                               const MedOp &Call, int Other, const MedVar &Low,
                               const MedVar &High) const {
    auto It = Blocks.find(Other);
    if (It == Blocks.end() || &Call != &Indirect.Ops.front())
      return nullptr;
    const auto &Direct = *It->second;
    if (Direct.Preds.size() != 1 || Direct.Preds != Indirect.Preds ||
        !Direct.ExceptionalPreds.empty() ||
        !Indirect.ExceptionalPreds.empty() ||
        !Direct.ExceptionalSuccs.empty() ||
        !Indirect.ExceptionalSuccs.empty() || Direct.Succs.size() != 1 ||
        Direct.Succs.front() != Join.Id || Direct.Succs != Indirect.Succs ||
        Direct.Ops.size() < 3)
      return nullptr;
    const auto &Provider = Direct.Ops.front();
    const unsigned Width = pairResultWordBytes(TRI);
    if (Provider.Opcode != NdOp::CALL || Provider.NumInputs != 1 ||
        !Provider.Inputs[0].isConst() || !Provider.IntegerCallSignature ||
        Provider.SourceCallHint || Provider.DoesNotReturn ||
        Provider.IsTailCall || !splitsPair(Direct.Ops, Low, High))
      return nullptr;

    It = Blocks.find(Direct.Preds.front());
    if (It == Blocks.end())
      return nullptr;
    const auto &Guard = *It->second;
    if (Guard.Succs.size() != 2 || !Guard.ExceptionalSuccs.empty() ||
        !llvm::is_contained(Guard.Succs, Direct.Id) ||
        !llvm::is_contained(Guard.Succs, Indirect.Id) || Guard.Ops.size() < 3)
      return nullptr;
    const auto &Branch = Guard.Ops.back();
    const auto &Test = Guard.Ops[Guard.Ops.size() - 2];
    if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
        !Branch.Inputs[0].isConst() || Branch.Inputs[1] != Test.Output ||
        (Test.Opcode != NdOp::INT_EQUAL && Test.Opcode != NdOp::INT_NOTEQUAL) ||
        Test.NumInputs != 2 || Test.Inputs[0] != Call.Inputs[0] ||
        Test.Inputs[0].Size != Width || !Test.Inputs[1].isConst() ||
        Test.Inputs[1].Size != Width ||
        Test.Inputs[1].ConstVal != Provider.Inputs[0].ConstVal)
      return nullptr;
    const auto &Taken = Test.Opcode == NdOp::INT_EQUAL ? Direct : Indirect;
    return Taken.StartAddr == Branch.Inputs[0].ConstVal
               ? &Guard.Ops[Guard.Ops.size() - 3]
               : nullptr;
  }

  // The high word of a narrow call starts out as a call clobber.
  // Check both words of that call against the incoming edge. The other
  // edge must supply a declared literal or guarded pair, or the same
  // proved provider at another checked Win32 call site.
  bool
  forwardsJoinedPair(const MedBlock &Block, const PhiNode &Low,
                     const PhiNode &High,
                     llvm::function_ref<bool(const MedOp &)> Forward,
                     const RegistrationDisplayFacts *View = nullptr) const {
    if (Block.Preds.size() != 2 || !Block.ExceptionalPreds.empty() ||
        High.ExceptionalEntry || !Func.UnsafeIndirectBranchAddresses.empty())
      return false;
    const unsigned Width = pairResultWordBytes(TRI);
    for (int Pred : Block.Preds) {
      const int Other = Pred == Block.Preds.front() ? Block.Preds.back()
                                                    : Block.Preds.front();
      auto Word = [&](const PhiNode &Phi, uint64_t Reg,
                      const MedVar *&OtherWord) -> const MedVar * {
        if (Phi.Args.size() != 2 || Phi.Output.Size != Width)
          return nullptr;
        auto *A = &Phi.Args.front(), *B = &Phi.Args.back();
        if (A->first != Pred)
          std::swap(A, B);
        const auto &V = A->second;
        if (A->first != Pred || B->first != Other || Other == Pred ||
            V.Kind != MedVar::Reg || V.RegOff != Reg || V.Size != Width ||
            B->second.Size != Width)
          return nullptr;
        OtherWord = &B->second;
        return &V;
      };
      const MedVar *OtherLow = nullptr, *OtherHigh = nullptr;
      const MedVar *First = Word(Low, TRI.IntReturnReg, OtherLow);
      const MedVar *Second = Word(High, TRI.IntReturnReg2, OtherHigh);
      if (!First || !Second)
        continue;
      const auto It = Definitions.find(key(*First));
      if (It == Definitions.end() || It->second.second != Pred)
        continue;
      const MedOp &Call = *It->second.first;
      if (!Call.CallSiteId || !Call.NumInputs ||
          !sameRegisterWord(Call.Output, *First) || Call.SourceCallHint ||
          Call.ScalarCallSignature || Call.RegisterReturnFields ||
          Call.PreservesCallerSaved || Call.DoesNotReturn || Call.IsTailCall)
        continue;
      auto Literal = [](const MedVar &V) {
        return V.isConst() &&
               (V.Provenance == ConstantAddressProvenance::Unknown ||
                V.Provenance == ConstantAddressProvenance::Scalar);
      };
      const auto ForwardsBoth = [&] {
        return llvm::any_of(Func.CallClobbers,
                            [&](const MedCallClobber &C) {
                              return C.CallSiteId == Call.CallSiteId &&
                                     !C.PreservedPrefixSize &&
                                     sameRegisterWord(C.Value, *Second);
                            }) &&
               Forward(Call);
      };
      if (View)
        return sameRegistrationProvider(*View, Call, Other, *OtherLow,
                                        *OtherHigh) &&
               ForwardsBoth();
      const bool OtherLiteral = Literal(*OtherLow) && Literal(*OtherHigh);
      if (Call.Opcode == NdOp::CALL) {
        // The independently declared direct provider can already have
        // bound register and stack arguments. They do not describe EDX.
        if (OtherLiteral && Call.Inputs[0].isConst())
          return ForwardsBoth();
        continue;
      }
      // In regparm(3) a different target register could leave EAX
      // carrying an argument. Require the dispatch itself in EAX.
      if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
          Call.Inputs[0].isConst() || Call.Inputs[0].Size != Width ||
          Call.IntegerCallSignature)
        continue;
      const auto &Arm = *Blocks.at(Pred);
      const MedOp *Dispatch = nullptr;
      if (OtherLiteral) {
        if (&Call != &Arm.Ops.front())
          Dispatch = &Call - 1;
      } else {
        Dispatch =
            guardedDispatch(Block, Arm, Call, Other, *OtherLow, *OtherHigh);
      }
      if (!Dispatch || Dispatch->Opcode != NdOp::COPY ||
          Dispatch->NumInputs != 1 || Dispatch->Output.Kind != MedVar::Reg ||
          Dispatch->Output.RegOff != TRI.IntReturnReg ||
          Dispatch->Output.Size != Width || Dispatch->Inputs[0].Size != Width ||
          (Dispatch->Inputs[0] != Call.Inputs[0] &&
           Dispatch->Output != Call.Inputs[0]))
        return false;
      return ForwardsBoth();
    }
    return false;
  }

  bool
  phiHasDefinedInputs(const PhiNode &Phi, int BlockId, bool ZeroShift,
                      const MedOp *PairReturn,
                      llvm::function_ref<bool(const MedOp &)> Forward) const {
    const PhiNode *FirstWord = nullptr;
    if (ZeroShift || PairReturn)
      for (const PhiNode &P : Blocks.at(BlockId)->Phis)
        if (P.Output.Kind == MedVar::Reg &&
            P.Output.RegOff == TRI.IntReturnReg &&
            P.Output.Size == pairResultWordBytes(TRI) && !P.ExceptionalEntry &&
            (!PairReturn || P.Output == PairReturn->Inputs[0]))
          FirstWord = &P;
    if (PairReturn && FirstWord && Forward &&
        forwardsJoinedPair(*Blocks.at(BlockId), *FirstWord, Phi, Forward))
      return true;
    std::vector<std::pair<MedVar, int>> Pending{{Phi.Output, BlockId}};
    std::set<ValueKey> Seen;
    bool HasDefinition = false;
    while (!Pending.empty()) {
      const auto [Value, Predecessor] = Pending.back();
      Pending.pop_back();
      if (Value.Size < pairResultWordBytes(TRI))
        return false;
      if (Value.isConst()) {
        HasDefinition = true;
        continue;
      }
      if (const auto It = Phis.find(key(Value)); It != Phis.end()) {
        const auto [InputPhi, Owner] = It->second;
        if (!dominatesEdge(Owner, Predecessor) || InputPhi->Args.empty() ||
            InputPhi->ExceptionalEntry)
          return false;
        if (!Seen.insert(key(Value)).second)
          continue;
        for (const auto &[Pred, Input] : InputPhi->Args) {
          if (FirstWord && InputPhi == &Phi &&
              isIncomingWord(Input, TRI.IntReturnReg2) &&
              llvm::any_of(FirstWord->Args, [&](const auto &Arg) {
                return Arg.first == Pred &&
                       isIncomingWord(Arg.second, TRI.IntReturnReg);
              })) {
            const auto It = Blocks.find(Pred);
            // A declared pair can have an unchanged exit that shares
            // its epilogue with a computed pair. Both incoming words
            // must belong to this edge, with no intervening clobber.
            if (It != Blocks.end() &&
                ((PairReturn && returnsIncomingI386Pair(Func, *It->second,
                                                        *PairReturn, TRI)) ||
                 (ZeroShift &&
                  forwardsInputOnZero(*It->second, It->second->Ops.size(),
                                      Blocks.at(Owner)))))
              continue;
          }
          Pending.push_back({Input, Pred});
        }
        continue;
      }
      const auto It = Definitions.find(key(Value));
      if (It == Definitions.end() ||
          !dominatesEdge(It->second.second, Predecessor))
        return false;
      const MedOp &Definition = *It->second.first;
      if (isEntryIdentity(Definition) ||
          (Definition.Opcode == NdOp::COPY && Definition.NumInputs == 1 &&
           Definition.Inputs[0].Kind == MedVar::Unspecified))
        return false;
      HasDefinition = true;
    }
    return HasDefinition;
  }

public:
  PairReturnEvidence(const MedFunc &Func, const TargetRegInfo &TRI,
                     bool ShiftReturnsInputOnZero)
      : Func(Func), TRI(TRI),
        EntryBlock(Func.Blocks.empty() ? -1 : Func.Blocks.front().Id),
        ShiftReturnsInputOnZero(ShiftReturnsInputOnZero &&
                                TRI.IntParamRegs.size() >= 3 &&
                                TRI.IntParamRegs[0] == TRI.IntReturnReg &&
                                TRI.IntParamRegs[1] == TRI.IntReturnReg2) {
    for (const MedBlock &Block : Func.Blocks) {
      Blocks.emplace(Block.Id, &Block);
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Size)
          Definitions.emplace(key(Op.Output), std::pair{&Op, Block.Id});
      for (const PhiNode &Phi : Block.Phis)
        Phis.emplace(key(Phi.Output), std::pair{&Phi, Block.Id});
    }
  }

  bool takesZeroEdge(const MedBlock &Block, size_t End, const MedBlock *Next,
                     uint64_t Reg) const {
    while (End && Block.Ops[End - 1].Opcode != NdOp::COND_BR) {
      if (Next)
        return false;
      --End;
    }
    if (!End)
      return false;
    const MedOp &Branch = Block.Ops[End - 1];
    if (Branch.NumInputs != 2 || !Branch.Inputs[0].isConst())
      return false;
    const MedBlock *Taken = nullptr;
    for (int Id : Block.Succs) {
      const auto It = Blocks.find(Id);
      if (It != Blocks.end() && It->second != &Block &&
          It->second->StartAddr == Branch.Inputs[0].ConstVal) {
        if (Taken)
          return false;
        Taken = It->second;
      }
    }
    return Taken &&
           (!Next || (Block.Succs.size() == 2 &&
                      std::count(Block.Succs.begin(), Block.Succs.end(),
                                 Next->Id) == 1)) &&
           testsIncomingZero(Branch, Next == Taken, Reg);
  }

  // A conditional early return can reuse the tested argument as the
  // zero word of a pair. A different argument, a partial test, a clobber,
  // or another incoming edge does not establish its value.
  bool returnsZeroSecondWord(const MedBlock &Exit) const {
    if (Exit.Preds.size() != 1 || !Exit.ExceptionalPreds.empty() ||
        Exit.isFunctionEntry(Func.Entry) ||
        std::find(TRI.IntParamRegs.begin(), TRI.IntParamRegs.end(),
                  TRI.IntReturnReg2) == TRI.IntParamRegs.end())
      return false;
    auto Pred = Blocks.find(Exit.Preds.front());
    return Pred != Blocks.end() && Pred->second != &Exit &&
           takesZeroEdge(*Pred->second, Pred->second->Ops.size(), &Exit,
                         TRI.IntReturnReg2) &&
           registerUntouchedFromEntry(Func, Exit, TRI.IntReturnReg2,
                                      TRI.PointerSize, TRI.TheArch);
  }

  // RV32 branches to a shared return. PPC32 can place a conditional return
  // in the block itself. Both must test the incoming count and preserve both
  // argument words along the returning edge.
  bool forwardsInputOnZero(const MedBlock &Block, size_t End,
                           const MedBlock *Next = nullptr) const {
    if (!ShiftReturnsInputOnZero ||
        !takesZeroEdge(Block, End, Next, TRI.IntParamRegs[2]))
      return false;
    return registerUntouchedFromEntry(Func, Block, TRI.IntReturnReg,
                                      pairResultWordBytes(TRI), TRI.TheArch) &&
           registerUntouchedFromEntry(Func, Block, TRI.IntReturnReg2,
                                      pairResultWordBytes(TRI), TRI.TheArch);
  }

  bool
  highWordReaches(const MedBlock &ReturnBlock, size_t ReturnIndex,
                  llvm::function_ref<bool(const MedOp &)> ForwardsPair,
                  bool DeclaredPair,
                  llvm::function_ref<bool(const MedOp &)> KnownPair) const {
    bool PairIntact = true;
    const MedVar *GuardedResult = nullptr;
    const MedBlock *Block = &ReturnBlock;
    size_t End = ReturnIndex;
    std::set<int> Seen;
    while (Seen.insert(Block->Id).second) {
      for (size_t I = End; I-- > 0;) {
        const MedOp &Op = Block->Ops[I];
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          if (Op.Opcode == NdOp::CALL && PairIntact && ForwardsPair &&
              (!GuardedResult || (Op.Output == *GuardedResult &&
                                  Op.Output.Size == GuardedResult->Size)) &&
              ForwardsPair(Op))
            return true;
          // A proved register-only, void thunk (e.g. preempt_schedule)
          // can sit between a returned pair and a cold exit. Require both
          // full words, not just an unrelated callee-save marker.
          const bool SavesPair =
              TRI.TheArch == Arch::X86 && !Op.Output.Size &&
              callPreservesRegisterBytes(TRI.TheArch, Op.CallPreservedGPRs,
                                         TRI.IntReturnReg, TRI.PointerSize) &&
              callPreservesRegisterBytes(TRI.TheArch, Op.CallPreservedGPRs,
                                         TRI.IntReturnReg2, TRI.PointerSize);
          if (!Op.PreservesCallerSaved && !SavesPair)
            return false;
          const MedOp &Return = ReturnBlock.Ops[ReturnIndex];
          if (DeclaredPair && SavesPair && Op.Opcode == NdOp::CALL &&
              !Op.DoesNotReturn && !Op.IsTailCall &&
              Op.IntrinsicOutputs.empty() && Return.NumInputs == 1)
            GuardedResult = &Return.Inputs[0];
          else
            PairIntact = false;
        }
        if (Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
            (Op.Output.RegOff == TRI.IntReturnReg ||
             Op.Output.RegOff == TRI.IntReturnReg2))
          PairIntact = false;
        if (Op.Output.Kind != MedVar::Reg ||
            Op.Output.RegOff != TRI.IntReturnReg2 || !Op.Output.Size)
          continue;
        const bool HighSlice = Op.Opcode == NdOp::SUBBYTES &&
                               Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
                               Op.Inputs[1].ConstVal == secondWordOffset(TRI);
        if (Op.Opcode == NdOp::SUBBYTES && !HighSlice)
          continue;
        if (Op.Output.Size < pairResultWordBytes(TRI) || isEntryIdentity(Op) ||
            popsUnwrittenWord(*Block, I) ||
            (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
             Op.Inputs[0].Kind == MedVar::Unspecified))
          return false;
        // A pointer calculation can leave its base in the high register.
        // Reading that base to form the low result is not a second result.
        for (size_t J = I + 1; J < End; ++J) {
          const MedOp &Use = Block->Ops[J];
          if (Use.Output.Kind != MedVar::Reg ||
              Use.Output.RegOff != TRI.IntReturnReg)
            continue;
          for (uint8_t K = 0; K < Use.NumInputs; ++K)
            if (Use.Inputs[K] == Op.Output)
              return false;
          if (usesHighWordAsBase(*Block, Use, Op.Output))
            return false;
        }
        return true;
      }
      if (PairIntact && !GuardedResult && ForwardsPair &&
          forwardsRestoredPair(*Block, ForwardsPair))
        return true;
      // The join can dominate a guarded epilogue. Only cross that
      // guard with both return words intact; its own PHIs are producers.
      const bool IntactToJoin = PairIntact;
      for (const PhiNode &Phi : Block->Phis) {
        if (Phi.Output.Kind == MedVar::Reg &&
            (Phi.Output.RegOff == TRI.IntReturnReg ||
             Phi.Output.RegOff == TRI.IntReturnReg2))
          PairIntact = false;
        if (Phi.Output.Kind == MedVar::Reg &&
            Phi.Output.RegOff == TRI.IntReturnReg2 &&
            Phi.Output.Size >= pairResultWordBytes(TRI)) {
          const auto &Return = ReturnBlock.Ops[ReturnIndex];
          if (TRI.TheArch == Arch::X86 && IntactToJoin && !GuardedResult &&
              Return.NumInputs == 1 && Func.CompleteLiftCoverage &&
              !Func.SkippedSSA && Func.RegistrationStates &&
              Func.RegistrationStates->Display && KnownPair) {
            for (const auto &Low : Block->Phis)
              if (!Low.ExceptionalEntry && Low.Output.Kind == MedVar::Reg &&
                  Low.Output.RegOff == TRI.IntReturnReg &&
                  sameRegisterWord(Low.Output, Return.Inputs[0]) &&
                  forwardsJoinedPair(*Block, Low, Phi, KnownPair,
                                     &*Func.RegistrationStates->Display))
                return true;
          }
          const bool Incoming =
              DeclaredPair && TRI.TheArch == Arch::X86 && Return.NumInputs == 1;
          const bool Join =
              (ShiftReturnsInputOnZero || Incoming) &&
              (Block == &ReturnBlock || (Incoming && IntactToJoin)) &&
              std::none_of(Block->Ops.begin(), Block->Ops.begin() + End,
                           [&](const MedOp &Op) {
                             return Op.Output.Kind == MedVar::Reg &&
                                    Op.Output.RegOff == TRI.IntReturnReg &&
                                    Op.Output.Size;
                           });
          return phiHasDefinedInputs(
              Phi, Block->Id,
              Join && ShiftReturnsInputOnZero && Block == &ReturnBlock,
              Join && Incoming ? &Return : nullptr, ForwardsPair);
        }
      }
      // A guard can split after the common literal or high-word load.
      // SSA does not need a PHI for an unchanged word.
      if (DeclaredPair && TRI.TheArch == Arch::X86 && Block->Preds.size() > 1)
        return commonI386HighWord(Func, *Block, Blocks,
                                  ReturnBlock.Ops[ReturnIndex]) != nullptr;
      if (Block->Preds.size() != 1 || !Block->ExceptionalPreds.empty())
        return false;
      const auto Pred = Blocks.find(Block->Preds.front());
      if (Pred == Blocks.end())
        return false;
      Block = Pred->second;
      End = Block->Ops.size();
    }
    return false;
  }
};

} // namespace

bool returnsRegisterPairI64(
    const MedFunc &Func, const TargetRegInfo &TRI,
    llvm::function_ref<bool(const MedOp &)> KnownPair,
    bool ShiftReturnsInputOnZero,
    llvm::function_ref<bool(const MedOp &)> ForwardsPair, bool DeclaredPair) {
  if ((TRI.PointerSize != 4 && !isAVR(TRI.TheArch)) || !TRI.IntReturnReg2)
    return false;
  PairReturnEvidence Evidence(Func, TRI, ShiftReturnsInputOnZero);
  bool SawIndependentReturn = false;
  for (const MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Return = Block.Ops[I];
      if (Return.Opcode != NdOp::RETURN)
        continue;
      // Filter and cleanup exits return to the runtime, not to the caller
      // that consumed the two words of this function's result.
      if (TRI.TheArch == Arch::X86 &&
          isRegistrationDisplayRuntimeReturn(Func, Return.Addr))
        continue;
      // A projected subregister return (e.g. AL after copying a
      // predicate from EDX) is not the low word of an integer pair.
      // A high-register write and a caller's loop PHI cannot widen it.
      if (Return.NumInputs == 1 && Return.Inputs[0].Kind == MedVar::Reg &&
          Return.Inputs[0].RegOff == TRI.IntReturnReg &&
          Return.Inputs[0].Size < TRI.integerReturnWordBytes())
        return false;
      if (Evidence.highWordReaches(Block, I, ForwardsPair, DeclaredPair,
                                   KnownPair) ||
          Evidence.forwardsInputOnZero(Block, I)) {
        SawIndependentReturn = true;
        continue;
      }
      // A branch testing an argument cannot, by itself, establish a
      // register-pair result. Another exit must produce one independently.
      if (Evidence.returnsZeroSecondWord(Block))
        continue;
      SawIndependentReturn = true;
      // A zero denominator, for instance, can return the incoming zero
      // period without writing either half. A read of EDX by a caller
      // alone is not a declaration of such a pair.
      if (DeclaredPair && returnsIncomingI386Pair(Func, Block, Return, TRI))
        continue;
      if (!I)
        return false;
      const MedOp &Call = Block.Ops[I - 1];
      if ((Call.Opcode != NdOp::CALL && Call.Opcode != NdOp::INDIR_CALL) ||
          Call.Addr != Return.Addr || !KnownPair(Call))
        return false;
    }
  return SawIndependentReturn;
}

bool returnsRegisterPairI64(const MedFunc &Func, const TargetRegInfo &TRI) {
  return returnsRegisterPairI64(Func, TRI, [](const MedOp &) { return false; });
}

} // namespace neverd
