//===- HighReturnSwitch.cpp - Constant results of a decision tree ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Prove a sparse unsigned dispatch over HighIR conditions and return values.
///
//===----------------------------------------------------------------------===//

#include "HighSourceRegions.h"

#include "neverd/ir/SourceReturnSwitch.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceFlow.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
namespace {
using source_regions::SelectorInterval;
using Result = source_regions::ConstantResult<HighStmt>;

bool integer(const ExprPtr &E) {
  return E && E->Type && E->Type->Kind == NdTypeKind::Int && E->Type->Size &&
         E->Type->Size <= sizeof(uint64_t) && !E->SourcePointerType &&
         E->IntrinsicId == Intrinsic::None && E->IntrinsicOutputs.empty() &&
         !E->IndirectTarget && E->MemoryOrdering == NdMemoryOrdering::None &&
         E->MemoryAddressSpace == NdMemoryAddressSpace::Default;
}

bool literal(const ExprPtr &E) {
  return integer(E) && E->Kind == ExprKind::Const && E->Operands.empty() &&
         (E->ConstProvenance == ConstantAddressProvenance::Unknown ||
          E->ConstProvenance == ConstantAddressProvenance::Scalar);
}

struct ReturnTree {
  ExprPtr Selector;

  bool matches(const ExprPtr &E) const {
    return integer(E) && E->Kind == ExprKind::Var && E->Operands.empty() &&
           E->Var.Kind == MedVar::Param &&
           E->Type->Size == Selector->Type->Size &&
           varKey(E->Var) == varKey(Selector->Var);
  }

  std::optional<bool> test(const ExprPtr &E, SelectorInterval &Range) const {
    if (!integer(E) || E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
      return std::nullopt;
    bool Flip = literal(E->Operands[0]);
    const auto &V = E->Operands[Flip];
    const auto &K = E->Operands[!Flip];
    if (!matches(V) || !literal(K) || V->Type->Size != K->Type->Size)
      return std::nullopt;
    return Range.test(E->Op, K->ConstVal & mask(K->Type->Size), Flip);
  }

  static uint64_t mask(unsigned Bytes) {
    return UINT64_MAX >> (64 - Bytes * 8);
  }

  std::optional<Result> result(const HighStmt &S,
                               SelectorInterval &Range) const {
    auto E = S.RetVal;
    while (Range.step() && integer(E)) {
      if (literal(E))
        return Result{E->ConstVal & mask(E->Type->Size), &S};
      if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::INT_ZEXT &&
          E->Operands.size() == 1 && integer(E->Operands[0]) &&
          E->Operands[0]->Type->Size <= E->Type->Size) {
        E = E->Operands[0];
        continue;
      }
      if (E->Kind != ExprKind::BinOp || E->Op != NdOp::SELECT ||
          E->Operands.size() != 3)
        return std::nullopt;
      auto Yes = test(E->Operands[0], Range);
      if (!Yes)
        return std::nullopt;
      const auto &Arm = E->Operands[*Yes ? 1 : 2];
      if (!integer(Arm) || Arm->Type->Size != E->Type->Size)
        return std::nullopt;
      E = Arm;
    }
    return std::nullopt;
  }

  // Each selected arm must end in a result. The only implicit continuation
  // is the untaken edge of a one-armed if. Empty label anchors have no work.
  std::optional<Result> follow(const std::vector<HighStmt> &Body,
                               SelectorInterval &Range, unsigned Depth) const {
    if (Depth > limits::kMaxCompareTreeEvalDepth)
      return std::nullopt;
    for (const auto &S : Body) {
      if (!Range.step())
        return std::nullopt;
      if (S.Kind == StmtKind::Nop ||
          (S.Kind == StmtKind::Block && S.Body.empty()))
        continue;
      if (S.Kind == StmtKind::Return)
        return result(S, Range);
      if (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) {
        auto Yes = test(S.Cond, Range);
        if (!Yes)
          return std::nullopt;
        if (!*Yes && S.Kind == StmtKind::If && S.ElseBody.empty())
          continue;
        return follow(*Yes ? S.Body : S.ElseBody, Range, Depth + 1);
      }
      if (S.Kind != StmtKind::Switch || !matches(S.SwitchExpr))
        return std::nullopt;
      for (const auto &Case : S.Cases) {
        if (Case.FallsThrough || !Range.step())
          return std::nullopt;
        if (Range.compare(Case.Value & mask(Selector->Type->Size)) == 0)
          return follow(Case.Body, Range, Depth + 1);
      }
      return follow(S.DefaultBody, Range, Depth + 1);
    }
    return std::nullopt;
  }
};

// A literal or local, optionally read through a low-word view. Keep
// the conversion itself, never a second evaluation of a load or call.
bool localResult(const ExprPtr &E) {
  if (!integer(E))
    return false;
  auto Simple = [](const ExprPtr &V) {
    return literal(V) ||
           (integer(V) && V->Kind == ExprKind::Var && V->Operands.empty() &&
            (V->Var.Kind == MedVar::Temp || V->Var.Kind == MedVar::Reg ||
             V->Var.Kind == MedVar::Param));
  };
  if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::INT_ZEXT &&
      E->Operands.size() == 1)
    return Simple(E->Operands[0]) &&
           E->Operands[0]->Type->Size <= E->Type->Size;
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
      E->Operands.size() == 2 && literal(E->Operands[1]) &&
      !E->Operands[1]->ConstVal)
    return Simple(E->Operands[0]) &&
           E->Operands[0]->Type->Size >= E->Type->Size;
  return Simple(E);
}

bool foldExit(const HighStmt &Copy, HighStmt &Return, const TypeRef &Result) {
  if (Return.Kind != StmtKind::Return || Copy.Kind != StmtKind::Assign ||
      !Copy.IsPhiCopy || Copy.KeepsName || !integer(Copy.Dst) ||
      !integer(Return.RetVal) || !localResult(Copy.Val) ||
      (Copy.sourceAddress() && Return.sourceAddress() &&
       Copy.sourceAddress() != Return.sourceAddress()) ||
      Copy.Dst->Kind != ExprKind::Var ||
      Copy.MemoryOrdering != NdMemoryOrdering::None ||
      Copy.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto &Dst = Copy.Dst->Var;
  if (Dst.Kind != MedVar::Temp &&
      !(Dst.Kind == MedVar::Reg && Dst.RenameTag >= 0))
    return false;

  // The edge ends here, without another use, label or side effect. Do not
  // forward by SSA number after coalescing: different values can share the
  // same printed local, and a copy can still read a different one.
  auto Read = Return.RetVal;
  const bool Boolean = literal(Copy.Val) && Copy.Val->ConstVal <= 1;
  if (Boolean && Read->Kind == ExprKind::UnaryOp &&
      Read->Op == NdOp::INT_ZEXT && Read->Operands.size() == 1)
    Read = Read->Operands[0];
  if (Boolean && integer(Read) && Read->Kind == ExprKind::BinOp &&
      Read->Op == NdOp::INT_AND && Read->Operands.size() == 2 &&
      literal(Read->Operands[1]) && Read->Operands[1]->ConstVal == 1)
    Read = Read->Operands[0];
  if (integer(Read) && Read->Kind == ExprKind::BinOp &&
      Read->Op == NdOp::SUBBYTES && Read->Operands.size() == 2 &&
      literal(Read->Operands[1]) && !Read->Operands[1]->ConstVal)
    Read = Read->Operands[0];
  if (!integer(Read) || Read->Kind != ExprKind::Var ||
      !Read->Operands.empty() ||
      highSourceLocalIdentity(Read->Var) != highSourceLocalIdentity(Dst))
    return false;
  const auto Type = Return.RetVal->Type;
  if (Boolean) {
    Return.RetVal = HighExpr::makeConst(Copy.Val->ConstVal, Type->Size,
                                        ConstantAddressProvenance::Scalar);
    Return.RetVal->Type = Type;
  } else {
    // Replacing a narrow store by its original wide operand, or
    // substituting a different view of the same register, loses bits.
    if (!Result || Result->Kind != NdTypeKind::Int ||
        Result->Size != Type->Size || Copy.Dst->Type->Size != Type->Size ||
        Dst.Size != Type->Size || Read->Type->Size < Type->Size ||
        Read->Var.Size < Type->Size || Copy.Val->Type->Size != Type->Size)
      return false;
    Return.RetVal = Copy.Val;
  }
  if (!Return.sourceAddress()) {
    Return.Addr = Copy.Addr;
    Return.NonEntryInstruction = Copy.NonEntryInstruction;
  }
  return true;
}
} // namespace

bool foldHighExitCopies(HighFunc &Function) {
  bool Changed = false;
  auto Tail = [&](std::vector<HighStmt> &Body) {
    // A coalesced edge can end in several consecutive transfers.
    // Consume the suffix once, stopping at the first distinct anchor.
    while (Body.size() >= 2) {
      auto &Copy = Body[Body.size() - 2];
      if (!foldExit(Copy, Body.back(), Function.ReturnType))
        break;
      Copy = std::move(Body.back());
      Body.pop_back();
      Changed = true;
    }
  };
  Tail(Function.Body);
  walkStmts(Function.Body, [&](HighStmt &S) {
    Tail(S.Body);
    Tail(S.ElseBody);
    for (auto &C : S.Cases)
      Tail(C.Body);
    Tail(S.DefaultBody);
  });
  return Changed;
}

bool recoverHighReturnSwitch(HighFunc &Function) {
  if (Function.Body.empty())
    return false;
  const auto &First = Function.Body.front();
  const auto &Type = Function.ReturnType;
  if (!Type || Type->Kind != NdTypeKind::Int || !Type->Size ||
      Type->Size > sizeof(uint64_t) || Function.ReturnsNoValue ||
      (First.Kind != StmtKind::If && First.Kind != StmtKind::IfElse) ||
      !First.Cond || First.Cond->Operands.size() != 2)
    return false;
  ReturnTree Tree{First.Cond->Operands[literal(First.Cond->Operands[0])]};
  if (!Tree.matches(Tree.Selector))
    return false;
  bool OnlyDecisions = true;
  walkStmts(Function.Body, [&](const HighStmt &S) {
    OnlyDecisions &= S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse ||
                     S.Kind == StmtKind::Return || S.Kind == StmtKind::Switch ||
                     S.Kind == StmtKind::Nop ||
                     (S.Kind == StmtKind::Block && S.Body.empty());
  });
  if (!OnlyDecisions)
    return false;
  auto Cases = source_regions::collectReturnSwitch<HighStmt>(
      Tree.Selector->Type->Size * 8, [&](SelectorInterval &Range) {
        auto Value = Tree.follow(Function.Body, Range, 0);
        if (Value && (Value->Origin->RetVal->Type->Size < Type->Size ||
                      Value->Value > ReturnTree::mask(Type->Size)))
          Value.reset();
        return Value;
      });
  if (!Cases)
    return false;
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = First.Addr;
  Dispatch.NonEntryInstruction = First.NonEntryInstruction;
  Dispatch.SwitchExpr = Tree.Selector;
  // Keep the same unsigned bit-pattern domain as the proved comparisons.
  // In particular, a signed char promotes to a negative int before switch.
  if (Tree.Selector->Type->IsSigned) {
    auto Cast = std::make_shared<HighExpr>();
    Cast->Kind = ExprKind::Cast;
    Cast->Type = Cast->CastTo =
        NdType::makeInt(Tree.Selector->Type->Size, false);
    Cast->Operands.push_back(Tree.Selector);
    Dispatch.SwitchExpr = std::move(Cast);
  }
  auto Return = [&](Result R) {
    HighStmt S;
    S.Kind = StmtKind::Return;
    if (R.Origin)
      S.NonEntryInstruction = R.Origin->sourceAddress();
    S.RetVal = HighExpr::makeConst(R.Value, Type->Size,
                                   ConstantAddressProvenance::Scalar);
    S.RetVal->Type = Type;
    return S;
  };
  for (const auto &[Key, R] : Cases->Cases)
    Dispatch.Cases.push_back({Key, {Return(R)}});
  Dispatch.DefaultBody.push_back(Return(Cases->Default));
  Function.Body.clear();
  Function.Body.push_back(std::move(Dispatch));
  return true;
}

} // namespace neverd
