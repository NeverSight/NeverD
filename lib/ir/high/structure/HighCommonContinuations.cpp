//===- HighCommonContinuations.cpp - Share terminal continuations --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Fold a terminal conditional arm and an equivalent fallthrough suffix into
/// one continuation. Only temporary names confined to those copies may differ.
//===----------------------------------------------------------------------===//

#include "HighCFSimplifyDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/high/MedToHigh.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <functional>
#include <iterator>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {

using Counts = VarKeyMap<size_t>;

void countNames(const HighStmt &S, Counts &Into) {
  HighExprSet Seen;
  VarKeySet Names;
  std::vector<const HighExpr *> Work;
  forEachExpr(S, [&](const ExprPtr &E) { Work.push_back(E.get()); });
  while (!Work.empty()) {
    const auto *E = Work.back();
    Work.pop_back();
    if (!E || !Seen.insert(E).second)
      continue;
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi)
      Names.insert(varKey(E->Var));
    for (const MedVar &V : E->IntrinsicOutputs)
      Names.insert(varKey(V));
    E->forEachChildExpr(
        [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
  }
  for (auto Key : Names)
    ++Into[Key];
}

// One arm transfers a literal to the result register. The other arm
// already contains an unlocated copy of that return with the literal
// substituted. Keep the located exit and guard just the work.
bool joinCopiedLiteral(HighStmt &Guard, HighStmt &Exit,
                       const std::set<va_t> &Targets) {
  if (Guard.Body.size() != 1 || Guard.ElseBody.size() < 2 ||
      Exit.Kind != StmtKind::Return || !Exit.sourceAddress())
    return false;
  const auto &Set = Guard.Body.front();
  const auto &Copy = Guard.ElseBody.back();
  if (Copy.Kind != StmtKind::Return || Copy.sourceAddress() || !Set.IsPhiCopy ||
      Set.Kind != StmtKind::Assign || Set.KeepsName || !Set.Dst ||
      Set.Dst->Kind != ExprKind::Var ||
      (Set.Dst->Var.Kind != MedVar::Temp && Set.Dst->Var.Kind != MedVar::Reg) ||
      !Set.Val || Set.Val->Kind != ExprKind::Const || !Copy.RetVal ||
      Copy.RetVal->Kind != ExprKind::Const ||
      Copy.RetVal->ConstVal != Set.Val->ConstVal ||
      Copy.RetVal->ConstProvenance != Set.Val->ConstProvenance ||
      Copy.RetVal->AddressOwnerVA != Set.Val->AddressOwnerVA)
    return false;
  const HighStmt *Path[] = {&Set, &Copy, &Exit};
  for (const auto *S : Path)
    if (Targets.count(S->Addr) || S->LeavesTry || S->AbnormalExit ||
        !S->CxxContinuationReturnTargets.empty())
      return false;
  const auto &Read = Exit.RetVal;
  auto Word = [](const ExprPtr &E) {
    return E && E->Type && E->Type->Kind == NdTypeKind::Int;
  };
  const unsigned Width = Set.Dst->Var.Size;
  if (!Word(Read) || Read->Kind != ExprKind::UnaryOp ||
      Read->Op != NdOp::INT_ZEXT ||
      !Read->Operands[0]->structuralEq(*Set.Dst) || !Word(Set.Dst) ||
      !Word(Set.Val) || !Word(Copy.RetVal) ||
      Read->Type->Size != Copy.RetVal->Type->Size || !Width ||
      Width != Set.Val->Type->Size || Width != Set.Dst->Type->Size ||
      Width >= Read->Type->Size || Read->Type->Size > sizeof(uint64_t) ||
      !llvm::isUIntN(Width * 8, Set.Val->ConstVal))
    return false;
  Exit.RetVal = Copy.RetVal;
  Guard.ElseBody.pop_back();
  Guard.Kind = StmtKind::If;
  Guard.Cond = invertHighCond(std::move(Guard.Cond));
  Guard.Body = std::exchange(Guard.ElseBody, {});
  return true;
}

// A failure edge saves its object and status solely for the final
// cleanup. When success starts by releasing the same object, keep the
// short failure path with its release instead of carrying the pair over
// the rest of the function. Each execution still runs its own call.
bool separateCleanupExit(HighStmt &Guard, const HighStmt &Call,
                         const HighStmt &Exit, const std::set<va_t> &Targets) {
  if (Guard.Body.size() < 2 || Guard.ElseBody.size() != 2 ||
      Exit.Kind != StmtKind::Return || !Exit.RetVal ||
      !Exit.CxxContinuationReturnTargets.empty() || Exit.LeavesTry ||
      Exit.AbnormalExit || Targets.count(Exit.Addr) || Targets.count(Call.Addr))
    return false;
  auto Transfer = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.IsPhiCopy && !S.KeepsName && S.Dst &&
           S.Dst->Kind == ExprKind::Var && S.Val &&
           (S.Dst->Var.Kind == MedVar::Reg ||
            S.Dst->Var.Kind == MedVar::Temp) &&
           !Targets.count(S.Addr);
  };
  const auto &Object = Guard.ElseBody.front();
  const auto &Result = Guard.ElseBody.back();
  if (!Transfer(Object) || !Transfer(Result) ||
      Object.Val->Kind != ExprKind::Var)
    return false;
  const auto *Read = Exit.RetVal.get();
  if (Read->Kind == ExprKind::UnaryOp &&
      (Read->Op == NdOp::INT_ZEXT || Read->Op == NdOp::INT_SEXT))
    Read = Read->Operands[0].get();
  if (!Read->structuralEq(*Result.Dst))
    return false;
  auto Direct = [](const HighStmt &S, const HighExpr &Arg) {
    return S.Kind == StmtKind::Assign && !S.KeepsName && !S.IsPhiCopy &&
           S.Dst && S.Dst->Kind == ExprKind::Var &&
           (S.Dst->Var.Kind == MedVar::Reg ||
            S.Dst->Var.Kind == MedVar::Temp) &&
           S.Val && S.Val->Kind == ExprKind::Call && !S.Val->IsIndirectCall &&
           !S.Val->DoesNotReturn && S.Val->IntrinsicId == Intrinsic::None &&
           S.Val->Operands.size() == 1 &&
           S.Val->Operands.front()->structuralEq(Arg);
  };
  const auto &First = Guard.Body.front();
  if (!Direct(First, *Object.Val) || !Direct(Call, *Object.Dst) ||
      !isDuplicableTailCall(*Call.Val) || Call.LeavesTry || Call.AbnormalExit ||
      !Call.CxxContinuationReturnTargets.empty() ||
      First.Val->CallAddr != Call.Val->CallAddr ||
      First.Val->CallTarget != Call.Val->CallTarget)
    return false;
  for (const auto *S : {&Call, &Exit}) {
    auto &Copy = Guard.ElseBody.emplace_back(*S);
    Copy.NonEntryInstruction = S->sourceAddress();
    Copy.Addr = 0;
  }
  return true;
}

class TerminalMatch {
public:
  TerminalMatch(const Counts &AllNames, const std::set<va_t> &Targets,
                size_t &Budget)
      : AllNames(AllNames), Targets(Targets), Budget(Budget) {}

  bool match(const std::vector<HighStmt> &Left,
             const std::vector<HighStmt> &Right, size_t Begin) {
    if (!body(Left, 0, Right, Begin))
      return false;
    for (const HighStmt *S : Compared)
      countNames(*S, Inside);
    for (const auto &[From, To] : Renames)
      for (const auto Key : {From, varKey(To)}) {
        const auto Found = AllNames.find(Key);
        if (Found == AllNames.end() || Found->second != Inside[Key])
          return false;
      }
    return true;
  }

  // A final call can occur both on the early path and after the
  // fallthrough work. Keep that work in its own arm and have both
  // paths return the value of the very same call. Only the private
  // destination of the call may differ.
  bool shareFinalCall(std::vector<HighStmt> &Body) {
    auto Low = [](const ExprPtr &E) {
      if (E && E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
          E->Operands.size() == 2 && E->Operands[1]->Kind == ExprKind::Const &&
          E->Operands[1]->ConstVal == 0)
        return E->Operands[0];
      return E;
    };
    auto Direct = [&](const HighStmt &S) -> const HighExpr * {
      if (S.Kind != StmtKind::Assign || S.KeepsName || S.IsPhiCopy || !S.Dst ||
          S.Dst->Kind != ExprKind::Var ||
          (S.Dst->Var.Kind != MedVar::Reg && S.Dst->Var.Kind != MedVar::Temp) ||
          !S.Val || S.AbnormalExit || S.LeavesTry ||
          !S.CxxContinuationReturnTargets.empty())
        return nullptr;
      // A narrow ABI result can travel through a wider register. Compare
      // the complete views below; do not discard either conversion.
      auto E = S.Val;
      if (E->Kind == ExprKind::UnaryOp && E->Operands.size() == 1 &&
          (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT))
        E = E->Operands[0];
      E = Low(E);
      if (E->Kind != ExprKind::Call || E->IsIndirectCall || E->DoesNotReturn ||
          E->IntrinsicId != Intrinsic::None || !isDuplicableTailCall(*E))
        return nullptr;
      return E.get();
    };
    auto Returned = [&](const std::vector<HighStmt> &List) -> const HighStmt * {
      if (List.size() < 3)
        return nullptr;
      const auto &Ret = List.back();
      const auto &Call = List[List.size() - 2];
      if (Ret.Kind != StmtKind::Return || !Ret.RetVal ||
          !Ret.CxxContinuationReturnTargets.empty() || Ret.AbnormalExit ||
          Ret.LeavesTry || !Direct(Call) ||
          !Low(Ret.RetVal)->structuralEq(*Call.Dst) ||
          !equalSourceTypes(Low(Ret.RetVal)->Type, Call.Dst->Type))
        return nullptr;
      return &Call;
    };
    if (!Targets.empty())
      return false;
    const auto *Last = Returned(Body);
    if (!Last || Direct(*Last)->Operands.size() != 1 ||
        Direct(*Last)->Operands.front()->Kind != ExprKind::Var)
      return false;
    auto ResultType = Last->Dst->Type;
    const auto Result = Body.back().RetVal;
    const bool Narrow = Low(Result) != Result;
    const bool TailCall = Direct(*Last)->IsTailCall;
    auto Shared = Last->Val;
    bool Changed = false;
    // A trailing conditional in either arm can reach this continuation
    // too. Never cross a loop, a case boundary or intervening work.
    auto Join = [&](auto &&Self, std::vector<HighStmt> &Part, size_t End,
                    unsigned Depth) -> void {
      if (!End || End > Budget ||
          Depth >= limits::ir::kSourceRegionSectionDepth)
        return;
      Budget -= End;
      while (End && anchor(Part[End - 1]))
        --End;
      for (size_t I = 0; I + 1 < End; ++I) {
        auto &Guard = Part[I];
        if (Guard.Kind != StmtKind::If || !Guard.Cond ||
            !Guard.ElseBody.empty())
          continue;
        auto &Arm = Guard.Body;
        auto *Early = Returned(Arm);
        if (!Early || !equalSourceTypes(Early->Dst->Type, ResultType) ||
            TailCall != Direct(*Early)->IsTailCall ||
            Narrow != (Low(Arm.back().RetVal) != Arm.back().RetVal) ||
            !equalSourceTypes(Result->Type, Arm.back().RetVal->Type) ||
            !expression(Early->Val, Shared))
          continue;
        // The previous action may itself be an unlocated clone. The
        // other occurrence still has the original instruction address.
        size_t Stop = End;
        const auto &Action = Arm.front();
        const auto &After = Part[End - 1];
        const bool Common = Arm.size() == 3 && !Action.sourceAddress() &&
                            After.sourceAddress() && Direct(Action) &&
                            Direct(After) &&
                            expression(Action.Dst, After.Dst, true) &&
                            expression(Action.Val, After.Val, true);
        if (Common && --Stop == I + 1)
          continue;
        Shared = withMergedCallSites(Shared, Early->Val);
        Arm.resize(Arm.size() - (Common ? 3 : 2));
        Guard.ElseBody.assign(std::make_move_iterator(Part.begin() + I + 1),
                              std::make_move_iterator(Part.begin() + Stop));
        const auto &Test = Guard.Cond;
        const bool Zero = Test->Kind == ExprKind::BinOp &&
                          Test->Op == NdOp::INT_EQUAL &&
                          Test->Operands.size() == 2 &&
                          Test->Operands[1]->Kind == ExprKind::Const &&
                          !Test->Operands[1]->ConstVal;
        if (Arm.empty() ||
            (Zero &&
             llvm::all_of(llvm::ArrayRef(Arm).drop_front(),
                          [&](const HighStmt &S) { return anchor(S); }) &&
             Arm.front().Kind == StmtKind::If)) {
          Guard.Cond = invertHighCond(std::move(Guard.Cond));
          Arm.swap(Guard.ElseBody);
        }
        if (!Guard.ElseBody.empty())
          Guard.Kind = StmtKind::IfElse;
        Part.erase(Part.begin() + I + 1, Part.begin() + Stop);
        Changed = true;
        if (Common)
          return;
        End = I + 1;
        break;
      }
      if (!End)
        return;
      auto &Tail = Part[End - 1];
      if (Tail.Kind == StmtKind::If || Tail.Kind == StmtKind::IfElse) {
        Self(Self, Tail.Body, Tail.Body.size(), Depth + 1);
        Self(Self, Tail.ElseBody, Tail.ElseBody.size(), Depth + 1);
      }
    };
    Join(Join, Body, Body.size() - 2, 0);
    if (Changed)
      Body[Body.size() - 2].Val = std::move(Shared);
    return Changed;
  }

  // Structuring can leave an unlabelled copy of a short return path.
  // Unlike a common continuation, this is the same instruction sequence,
  // including register destinations, not just equivalent temporary names.
  bool clonedExit(const std::vector<HighStmt> &From,
                  std::vector<HighStmt> &Keep, size_t Start) {
    llvm::SmallVector<std::pair<const HighStmt *, HighStmt *>, 4> Pairs;
    size_t I = 0, J = Start;
    while (true) {
      while (I < From.size() && anchor(From[I]))
        ++I;
      while (J < Keep.size() && anchor(Keep[J]))
        ++J;
      if (I == From.size() || J == Keep.size())
        break;
      const auto &A = From[I++];
      auto &B = Keep[J++];
      if (!Budget || A.Kind != B.Kind ||
          (!Pairs.empty() && Pairs.back().first->Kind == StmtKind::Return) ||
          Targets.count(A.Addr) || Targets.count(B.Addr) || A.LeavesTry ||
          B.LeavesTry || A.AbnormalExit || B.AbnormalExit || A.KeepsName ||
          B.KeepsName || A.IsPhiCopy != B.IsPhiCopy ||
          !A.CxxContinuationReturnTargets.empty() ||
          !B.CxxContinuationReturnTargets.empty() ||
          (A.sourceAddress() && B.sourceAddress() &&
           A.sourceAddress() != B.sourceAddress()))
        return false;
      --Budget;
      if (A.Kind == StmtKind::Assign && A.Dst && B.Dst &&
          A.Dst->Kind == ExprKind::Var && B.Dst->Kind == ExprKind::Var) {
        if (!A.Val || !B.Val || !expression(A.Dst, B.Dst, /*Clone=*/true) ||
            !expression(A.Val, B.Val, /*Clone=*/true))
          return false;
      } else if (A.Kind == StmtKind::Return) {
        if (!expression(A.RetVal, B.RetVal, /*Clone=*/true))
          return false;
      } else {
        return false;
      }
      Pairs.emplace_back(&A, &B);
    }
    if (I != From.size() || J != Keep.size() || Pairs.empty() ||
        Pairs.back().first->Kind != StmtKind::Return)
      return false;
    for (const auto &[A, B] : Pairs)
      if (!B->sourceAddress()) {
        B->Addr = A->Addr;
        B->NonEntryInstruction = A->NonEntryInstruction;
      }
    return true;
  }

  // old = *slot; if (old) return use(old);
  // fresh = make(); *slot = fresh; return use(fresh);
  // The load and the published value can share one private name. Never
  // substitute a second load of the slot for the value passed to use().
  bool joinPublishedWord(std::vector<HighStmt> &Body,
                         const std::vector<size_t> &Positions, size_t N,
                         const std::vector<size_t> &Arm) {
    if (!N || Arm.size() != 2 || Positions.size() - N != 5)
      return false;
    const auto &Read = Body[Positions[N - 1]];
    auto &Guard = Body[Positions[N]];
    auto &Make = Body[Positions[N + 1]];
    auto &Store = Body[Positions[N + 2]];
    auto &Miss = Body[Positions[N + 3]];
    const auto &Hit = Guard.Body[Arm.front()];
    auto Local = [&](const HighStmt &S, size_t Uses) {
      if (S.Kind != StmtKind::Assign || S.IsPhiCopy || !S.Val || !S.Dst ||
          S.Dst->Kind != ExprKind::Var ||
          (S.Dst->Var.Kind != MedVar::Temp && S.Dst->Var.Kind != MedVar::Reg) ||
          Targets.count(S.Addr))
        return false;
      auto It = AllNames.find(varKey(S.Dst->Var));
      return It != AllNames.end() && It->second == Uses;
    };
    auto Same = [](const ExprPtr &A, const ExprPtr &B) {
      return A && B && A->Kind == ExprKind::Var && B->Kind == ExprKind::Var &&
             A->Var == B->Var && equalSourceTypes(A->Type, B->Type);
    };
    auto ReturnedCall = [&](const HighStmt &Call, const HighStmt &Ret) {
      return Local(Call, 2) && Call.Val->Kind == ExprKind::Call &&
             !Call.Val->IsIndirectCall && !Call.Val->DoesNotReturn &&
             Same(Call.Dst, Ret.RetVal) && !Targets.count(Ret.Addr) &&
             Ret.CxxContinuationReturnTargets.empty();
    };
    if (!ReturnedCall(Hit, Guard.Body[Arm.back()]) ||
        !ReturnedCall(Miss, Body[Positions.back()]) ||
        !equalSourceTypes(Hit.Dst->Type, Miss.Dst->Type) || !Local(Read, 3) ||
        !Local(Make, 3) || Read.Dst->Var.Kind != MedVar::Temp ||
        !equalSourceTypes(Read.Dst->Type, Make.Dst->Type) || !Read.Dst->Type ||
        Read.Dst->Type->Kind != NdTypeKind::Int ||
        !equalSourceTypes(Read.Val->Type, Read.Dst->Type) || !Make.Val->Type ||
        Make.Val->Type->Kind != NdTypeKind::Int ||
        Make.Val->Type->Size != Make.Dst->Type->Size)
      return false;
    const auto &Test = Guard.Cond;
    if (Test->Kind != ExprKind::BinOp || Test->Op != NdOp::INT_NOTEQUAL ||
        Test->Operands.size() != 2 || !Same(Test->Operands[0], Read.Dst) ||
        Test->Operands[1]->Kind != ExprKind::Const ||
        Test->Operands[1]->ConstVal || Read.Val->Kind != ExprKind::Load ||
        Read.Val->Operands.size() != 1 || Read.Val->SourceObservedLoad ||
        Read.Val->MemoryOrdering != NdMemoryOrdering::None ||
        Read.Val->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Make.Val->Kind != ExprKind::Call ||
        !Make.Val->IntrinsicOutputs.empty() || Make.Val->DoesNotReturn ||
        Store.Kind != StmtKind::Store || Store.ObservedStore ||
        Store.MemoryOrdering != NdMemoryOrdering::None ||
        Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Same(Store.StoreVal, Make.Dst) || !Store.StoreAddr ||
        (Store.StoreAddr->Kind != ExprKind::Const &&
         Store.StoreAddr->Kind != ExprKind::Var) ||
        !expression(Read.Val->Operands[0], Store.StoreAddr))
      return false;
    // Counts are per statement: the producer itself could also read the
    // old value of its destination (e.g. across loop iterations).
    HighStmt Producer;
    Producer.Val = Make.Val;
    Counts Inputs;
    countNames(Producer, Inputs);
    if (Inputs.count(varKey(Make.Dst->Var)))
      return false;
    // Compare the complete call contract with only the newly published
    // word substituted. Make a private copy; other expressions can share
    // the original call node.
    auto Shared = std::make_shared<HighExpr>(*Miss.Val);
    bool Replaced = false;
    for (auto &Arg : Shared->Operands)
      if (Same(Arg, Make.Dst)) {
        Arg = Read.Dst;
        Replaced = true;
      }
    if (!Replaced || !expression(Hit.Val, Shared))
      return false;
    // The two destinations have the same source type. In particular
    // any conversion of the producer's signedness still happens here.
    Make.Dst = Read.Dst;
    Store.StoreVal = Read.Dst;
    Miss.Val = std::move(Shared);
    return true;
  }

private:
  const Counts &AllNames;
  const std::set<va_t> &Targets;
  VarKeyMap<MedVar> Renames;
  VarKeySet Destinations;
  Counts Inside;
  std::vector<const HighStmt *> Compared;
  size_t &Budget;

  bool expression(const ExprPtr &L, const ExprPtr &R, bool Clone = false) {
    if (!L || !R)
      return L == R;
    // Compare the complete expression contract, including casts, memory
    // ordering and call arguments. No algebra or memory equivalence is guessed.
    std::function<ExprPtr(const ExprPtr &, bool)> Rename =
        [&](const ExprPtr &E, bool ApplyRenames) {
          if (!E || !Budget)
            return ExprPtr{};
          --Budget;
          if (!E->IntrinsicOutputs.empty() || E->SourceCallHint ||
              E->Kind == ExprKind::Undef)
            return ExprPtr{};
          auto Copy = std::make_shared<HighExpr>(*E);
          if (ApplyRenames &&
              (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi)) {
            if (auto It = Renames.find(varKey(E->Var)); It != Renames.end())
              Copy->Var = It->second;
          }
          for (ExprPtr &Operand : Copy->Operands) {
            Operand = Rename(Operand, ApplyRenames);
            if (!Operand)
              return ExprPtr{};
          }
          if (Copy->IndirectTarget) {
            Copy->IndirectTarget = Rename(Copy->IndirectTarget, ApplyRenames);
            if (!Copy->IndirectTarget)
              return ExprPtr{};
          }
          // An unresolved call carries its instruction address as a lookup key,
          // not its callee. The actual runtime target above must compare equal.
          if (Copy->Kind == ExprKind::Call && Copy->IsIndirectCall &&
              (Copy->CallTarget.empty() || Copy->CallTarget == "indirect") &&
              Copy->CallAddr == Copy->CallSiteAddr && Copy->IndirectTarget)
            Copy->CallAddr = 0;
          return Copy;
        };
    auto A = Rename(L, true);
    auto B = Rename(R, false);
    std::function<bool(const ExprPtr &, const ExprPtr &)> SameTypes =
        [&](const ExprPtr &X, const ExprPtr &Y) {
          if (!X || !Y)
            return X == Y;
          if ((Clone && X->CallSiteAddr != Y->CallSiteAddr) ||
              X->Kind != Y->Kind || X->IntrinsicId != Y->IntrinsicId ||
              !equalSourceTypes(X->Type, Y->Type) ||
              X->Operands.size() != Y->Operands.size())
            return false;
          if ((X->Kind == ExprKind::Var || X->Kind == ExprKind::Phi) &&
              X->Var != Y->Var)
            return false;
          for (size_t I = 0; I < X->Operands.size(); ++I)
            if (!SameTypes(X->Operands[I], Y->Operands[I]))
              return false;
          return SameTypes(X->IndirectTarget, Y->IndirectTarget);
        };
    return A && B && SameTypes(A, B) && A->structuralEq(*B);
  }

  bool statement(const HighStmt &L, const HighStmt &R) {
    if (!Budget || L.Kind != R.Kind || Targets.count(L.Addr) ||
        Targets.count(R.Addr) || L.MemoryOrdering != R.MemoryOrdering ||
        L.MemoryAddressSpace != R.MemoryAddressSpace || L.IsPhiCopy ||
        R.IsPhiCopy || !L.Cases.empty() || !R.Cases.empty() ||
        !L.DefaultBody.empty() || !R.DefaultBody.empty() ||
        !L.EHClauses.empty() || !R.EHClauses.empty() ||
        !L.EHClauseBodies.empty() || !R.EHClauseBodies.empty() ||
        !L.CxxContinuationReturnTargets.empty() ||
        !R.CxxContinuationReturnTargets.empty())
      return false;
    --Budget;
    Compared.push_back(&L);
    Compared.push_back(&R);
    switch (L.Kind) {
    case StmtKind::Assign:
      if (!L.Dst || !R.Dst || L.Dst->Kind != ExprKind::Var ||
          R.Dst->Kind != ExprKind::Var || L.Dst->Var.Kind != MedVar::Temp ||
          R.Dst->Var.Kind != MedVar::Temp ||
          !equalSourceTypes(L.Dst->Type, R.Dst->Type) ||
          Renames.count(varKey(L.Dst->Var)) ||
          !Destinations.insert(varKey(R.Dst->Var)).second)
        return false;
      // Compare the RHS before this assignment defines the new local.
      if (!expression(L.Val, R.Val))
        return false;
      Renames.emplace(varKey(L.Dst->Var), R.Dst->Var);
      break;
    case StmtKind::If:
    case StmtKind::IfElse:
    case StmtKind::Return:
    case StmtKind::Call:
    case StmtKind::Store:
    case StmtKind::ExprStmt:
      break;
    default:
      return false;
    }
    return expression(L.Dst, R.Dst) &&
           (L.Kind == StmtKind::Assign || expression(L.Val, R.Val)) &&
           expression(L.Cond, R.Cond) && expression(L.RetVal, R.RetVal) &&
           expression(L.CallExpr, R.CallExpr) &&
           expression(L.StoreAddr, R.StoreAddr) &&
           expression(L.StoreVal, R.StoreVal) && body(L.Body, 0, R.Body, 0) &&
           body(L.ElseBody, 0, R.ElseBody, 0);
  }

  bool anchor(const HighStmt &S) const {
    return !Targets.count(S.Addr) &&
           (S.Kind == StmtKind::Nop ||
            (S.Kind == StmtKind::Block && S.Body.empty()));
  }

  bool body(const std::vector<HighStmt> &L, size_t I,
            const std::vector<HighStmt> &R, size_t J) {
    while (true) {
      while (I < L.size() && anchor(L[I]))
        ++I;
      while (J < R.size() && anchor(R[J]))
        ++J;
      if (I == L.size() || J == R.size())
        return I == L.size() && J == R.size();
      if (!statement(L[I++], R[J++]))
        return false;
    }
  }
};

} // namespace

bool foldDuplicateTerminalContinuations(HighFunc &Func, const MedFunc *Med) {
  // A matched arm is deleted. The unwinder can enter a catch continuation or
  // landing pad inside it without any goto, and its calls may belong to a
  // different unwind state than the tail's; neither is visible here.
  if (hasExceptionFlow(Func, Med))
    return false;
  Counts AllNames;
  std::set<va_t> Targets;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto)
      Targets.insert(S.GotoTarget);
    for (const HighEHClause &Clause : S.EHClauses)
      Targets.insert(Clause.HandlerVA);
    countNames(S, AllNames);
  });
  bool Changed = false;
  size_t Budget = limits::ir::kHighCommonContinuationBudget;
  auto Anchor = [&](const HighStmt &S) {
    return !Targets.count(S.Addr) &&
           (S.Kind == StmtKind::Nop ||
            (S.Kind == StmtKind::Block && S.Body.empty()));
  };
  const auto Live = [&](const std::vector<HighStmt> &Body) {
    std::vector<size_t> Result;
    for (size_t I = 0; I < Body.size(); ++I)
      if (!Anchor(Body[I]))
        Result.push_back(I);
    return Result;
  };
  std::function<void(std::vector<HighStmt> &)> Visit = [&](auto &Body) {
    for (HighStmt &S : Body) {
      Visit(S.Body);
      Visit(S.ElseBody);
      // Stay inside each protection region; no EH wrapper is moved.
      for (auto &Clause : S.EHClauseBodies)
        Visit(Clause);
    }
    Changed |= TerminalMatch(AllNames, Targets, Budget).shareFinalCall(Body);
    const auto Positions = Live(Body);
    for (size_t N = 0; N < Positions.size(); ++N) {
      if (!Budget)
        return;
      const size_t I = Positions[N];
      HighStmt &Guard = Body[I];
      if (Guard.Kind == StmtKind::IfElse && Guard.Cond) {
        if (N + 2 == Positions.size() &&
            joinCopiedLiteral(Guard, Body[Positions.back()], Targets)) {
          Changed = true;
          continue;
        }
        if (N + 3 == Positions.size() &&
            separateCleanupExit(Guard, Body[Positions[N + 1]],
                                Body[Positions.back()], Targets)) {
          Changed = true;
          continue;
        }
      }
      // if (a) { if (b) return ...; } else { return ...; }
      // The second test still executes only when a holds.
      if (Guard.Kind == StmtKind::IfElse && Guard.Cond &&
          Guard.Body.size() == 1 && !Guard.ElseBody.empty()) {
        const auto &Inner = Guard.Body.front();
        if (Inner.Kind == StmtKind::If && Inner.Cond &&
            Inner.ElseBody.empty() && !Targets.count(Inner.Addr) &&
            !Inner.LeavesTry && !Inner.AbnormalExit &&
            TerminalMatch(AllNames, Targets, Budget)
                .clonedExit(Inner.Body, Guard.ElseBody, 0)) {
          Guard.Cond = HighExpr::makeBinop(
              NdOp::BOOL_OR, invertHighCond(std::move(Guard.Cond)), Inner.Cond);
          Guard.Cond->Type = NdType::makeInt(1, false);
          Guard.Kind = StmtKind::If;
          Guard.Body = std::move(Guard.ElseBody);
          Changed = true;
          continue;
        }
      }
      // Consecutive loop bounds can both leave for the same code. Route
      // the copied return through the existing break destination.
      if (Guard.Kind == StmtKind::While && N + 1 < Positions.size() &&
          Body[Positions.back()].Kind == StmtKind::Return &&
          Guard.Body.size() >= 2) {
        auto &First = Guard.Body.front();
        const auto &Next = Guard.Body[1];
        const auto &End = Guard.Body.back();
        auto LeavesLoop = [](const HighStmt &S) {
          return S.Kind == StmtKind::Break && !S.LeavesTry && !S.AbnormalExit;
        };
        const bool ExistingExit =
            LeavesLoop(End) ||
            (Next.Body.size() == 1 && LeavesLoop(Next.Body.front()));
        if (First.Kind == StmtKind::If && First.Cond &&
            First.ElseBody.empty() && Next.Kind == StmtKind::If &&
            Next.ElseBody.empty() && ExistingExit &&
            TerminalMatch(AllNames, Targets, Budget)
                .clonedExit(First.Body, Body, Positions[N + 1])) {
          First.Body.clear();
          First.Body.emplace_back().Kind = StmtKind::Break;
          Changed = true;
        }
      }
      if (Guard.Kind != StmtKind::If || !Guard.Cond || !Guard.ElseBody.empty())
        continue;
      const auto Arm = Live(Guard.Body);
      if (Arm.empty() || Guard.Body[Arm.back()].Kind != StmtKind::Return ||
          Body[Positions.back()].Kind != StmtKind::Return ||
          Positions.size() - N - 1 < Arm.size())
        continue;
      const size_t Tail = Positions[Positions.size() - Arm.size()];
      // No existing label may acquire the inverted guard when its prefix moves.
      bool Entered = false;
      bool StraightLine = true;
      for (size_t J = I + 1; J < Tail; ++J) {
        const auto Check = [&](const HighStmt &S) {
          if (!Budget) {
            Entered = true;
            return;
          }
          --Budget;
          Entered |= Targets.count(S.Addr) != 0;
          StraightLine &=
              S.Kind == StmtKind::Assign || S.Kind == StmtKind::ExprStmt ||
              S.Kind == StmtKind::Store || S.Kind == StmtKind::Call ||
              S.Kind == StmtKind::Block || S.Kind == StmtKind::Nop;
        };
        Check(Body[J]);
        walkStmts(Body[J].Body, Check);
        walkStmts(Body[J].ElseBody, Check);
        for (const auto &Case : Body[J].Cases)
          walkStmts(Case.Body, Check);
        walkStmts(Body[J].DefaultBody, Check);
        for (const auto &Clause : Body[J].EHClauseBodies)
          walkStmts(Clause, Check);
      }
      if (Entered)
        continue;
      // When a guard skips straight-line work, two distinct bare exits
      // share no computation. Preserve the early return and both sites.
      // A branching region can still benefit from a shared outer exit.
      const auto &Early = Guard.Body[Arm.back()];
      const auto &Final = Body[Positions.back()];
      if (StraightLine && Arm.size() == 1 && !Early.RetVal && !Final.RetVal &&
          Early.Addr && Final.Addr && Early.Addr != Final.Addr)
        continue;
      if (!TerminalMatch(AllNames, Targets, Budget)
               .match(Guard.Body, Body, Tail) &&
          !TerminalMatch(AllNames, Targets, Budget)
               .joinPublishedWord(Body, Positions, N, Arm))
        continue;
      Guard.Cond = invertHighCond(std::move(Guard.Cond));
      Guard.Body.assign(std::make_move_iterator(Body.begin() + I + 1),
                        std::make_move_iterator(Body.begin() + Tail));
      // Calls from the shared copies no longer have one instruction occurrence.
      for (size_t J = Tail; J < Body.size(); ++J) {
        auto ClearSites = [&](HighStmt &S) {
          forEachExpr(S,
                      [&](ExprPtr &E) { E = withMergedCallSites(E, nullptr); });
        };
        ClearSites(Body[J]);
        walkStmts(Body[J].Body, ClearSites);
        walkStmts(Body[J].ElseBody, ClearSites);
      }
      Body.erase(Body.begin() + I + 1, Body.begin() + Tail);
      Changed = true;
      break; // Rebuild positions on a later invocation, not from stale indexes.
    }
  };
  Visit(Func.Body);
  return Changed;
}

} // namespace neverd
