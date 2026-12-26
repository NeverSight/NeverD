//===- SEHFinallyBodies.cpp - Windows __finally termination bodies -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What projecting a termination handler into its parent's `__finally`, or a
/// filter into its parent's `__except`, needs on every architecture, and the
/// dispatch to each architecture's projection of the callback's view of the
/// parent.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/high/SEHFinallyBodies.h"

#include "HighCFSimplifyDetail.h"
#include "SEHFilterValues.h"
#include "SEHFinallyBodiesDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Sequence.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MathExtras.h"

#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

namespace neverd {
namespace seh_finally {

/// A deep copy of \p E with fresh nodes, so mutations do not reach the
/// original funclet body (which other parents may also attach).
ExprPtr cloneExpr(const ExprPtr &E) {
  if (!E)
    return nullptr;
  auto Copy = std::make_shared<HighExpr>(*E);
  for (ExprPtr &Operand : Copy->Operands)
    Operand = cloneExpr(Operand);
  Copy->IndirectTarget = cloneExpr(Copy->IndirectTarget);
  return Copy;
}

HighStmt cloneStmt(const HighStmt &S) {
  HighStmt Copy = S;
  Copy.Dst = cloneExpr(S.Dst);
  Copy.Val = cloneExpr(S.Val);
  Copy.Cond = cloneExpr(S.Cond);
  Copy.RetVal = cloneExpr(S.RetVal);
  Copy.StoreAddr = cloneExpr(S.StoreAddr);
  Copy.StoreVal = cloneExpr(S.StoreVal);
  Copy.CallExpr = cloneExpr(S.CallExpr);
  Copy.SwitchExpr = cloneExpr(S.SwitchExpr);
  Copy.Body = cloneStmts(S.Body);
  Copy.ElseBody = cloneStmts(S.ElseBody);
  Copy.DefaultBody = cloneStmts(S.DefaultBody);
  for (SwitchCase &C : Copy.Cases)
    C.Body = cloneStmts(C.Body);
  for (HighEHClause &Clause : Copy.EHClauses)
    Clause.FilterValue = cloneExpr(Clause.FilterValue);
  for (auto &ClauseBody : Copy.EHClauseBodies)
    ClauseBody = cloneStmts(ClauseBody);
  return Copy;
}

std::vector<HighStmt> cloneStmts(const std::vector<HighStmt> &Stmts) {
  std::vector<HighStmt> Result;
  Result.reserve(Stmts.size());
  for (const HighStmt &S : Stmts)
    Result.push_back(cloneStmt(S));
  return Result;
}

/// Rewrite every expression of \p Stmts through \p Fn, children first, so a
/// substitution of a leaf is itself rewritten by its new parent's visit.
void mapExprs(std::vector<HighStmt> &Stmts,
              const std::function<ExprPtr(ExprPtr)> &Fn) {
  std::function<ExprPtr(ExprPtr)> Visit = [&](ExprPtr E) -> ExprPtr {
    if (!E)
      return nullptr;
    for (ExprPtr &Operand : E->Operands)
      Operand = Visit(Operand);
    E->IndirectTarget = Visit(E->IndirectTarget);
    return Fn(std::move(E));
  };
  walkStmts(Stmts, [&](HighStmt &S) {
    forEachExpr(S, [&](ExprPtr &E) { E = Visit(E); });
    for (HighEHClause &Clause : S.EHClauses)
      Clause.FilterValue = Visit(Clause.FilterValue);
  });
}

namespace {

/// Whether a constant may take part in a fold. An address is not a number:
/// folded, it would print as one.
bool scalarConstant(const HighExpr &E) {
  return E.ConstProvenance == ConstantAddressProvenance::Unknown ||
         E.ConstProvenance == ConstantAddressProvenance::Scalar;
}

uint64_t signExtend(uint64_t V, unsigned Bytes) {
  if (!Bytes || Bytes >= 8)
    return V;
  const uint64_t Low = (uint64_t(1) << (Bytes * 8)) - 1;
  V &= Low;
  if (V & (uint64_t(1) << (Bytes * 8 - 1)))
    V |= ~Low;
  return V;
}

/// Whether \p E computes a value rather than only restating one constant at
/// another width.
bool computes(const HighExpr &E) {
  if (E.Kind == ExprKind::BinOp)
    return true;
  if (E.Kind == ExprKind::UnaryOp && E.Op != NdOp::INT_ZEXT &&
      E.Op != NdOp::INT_SEXT && E.Op != NdOp::CAST)
    return true;
  return llvm::any_of(E.Operands,
                      [](const ExprPtr &Op) { return Op && computes(*Op); });
}

/// Whether every constant under \p E is explicitly a number.
bool explicitlyScalar(const HighExpr &E) {
  if (E.Kind == ExprKind::Const)
    return E.ConstProvenance == ConstantAddressProvenance::Scalar;
  return llvm::all_of(E.Operands, [](const ExprPtr &Op) {
    return Op && explicitlyScalar(*Op);
  });
}

/// \p E replaced by the constant it evaluates to, when it computes one.
ExprPtr foldExpr(ExprPtr E) {
  if (!E || E->Kind == ExprKind::Const || !E->Type ||
      E->Type->Kind != NdTypeKind::Int)
    return E;
  const auto V = foldToConstant(*E);
  // A width change of a constant whose provenance is not stated stays: the
  // writer may still print those bits as the address they name.
  if (!V || (!computes(*E) && !explicitlyScalar(*E)))
    return E;
  auto Const =
      HighExpr::makeConst(*V, E->Type->Size, ConstantAddressProvenance::Scalar);
  Const->Type = E->Type;
  return Const;
}

/// Rewrite \p Root, children first, through \p Fn.
void mapExpr(ExprPtr &Root, const std::function<ExprPtr(ExprPtr)> &Fn) {
  std::function<ExprPtr(ExprPtr)> Visit = [&](ExprPtr E) -> ExprPtr {
    if (!E)
      return nullptr;
    for (ExprPtr &Operand : E->Operands)
      Operand = Visit(Operand);
    E->IndirectTarget = Visit(E->IndirectTarget);
    return Fn(std::move(E));
  };
  Root = Visit(Root);
}

// HighIR's identity of a value, shared by every kind but parameters.
VarKey keyOf(const MedVar &V) { return varKey(V); }

/// Each variable \p Stmts define, with its number of definitions.
std::map<VarKey, unsigned>
countDefinitions(const std::vector<HighStmt> &Stmts) {
  std::map<VarKey, unsigned> Defs;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Dst && S.Dst->Kind == ExprKind::Var)
      ++Defs[keyOf(S.Dst->Var)];
    forEachExpr(S, [&](const ExprPtr &Root) {
      std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
        if (!E)
          return;
        for (const MedVar &Out : E->IntrinsicOutputs)
          ++Defs[keyOf(Out)];
        E->forEachChildExpr(Visit);
      };
      Visit(Root);
    });
  });
  return Defs;
}

/// A forward pass over a projected handler body: each use of a copy reads
/// the copied value, each expression is folded, and an `if` whose condition
/// folds keeps only the branch it takes.  A copy is dropped only where it
/// runs unconditionally and is its variable's one definition, and only when
/// it copies a constant or a value that is not defined again.
class ProjectedBodySimplifier {
public:
  explicit ProjectedBodySimplifier(const std::vector<HighStmt> &Body)
      : Defs(countDefinitions(Body)), Labels(gotoTargets(Body)) {}

  /// Whether nothing jumps inside the body, so a statement's place in the
  /// lists tells what runs before it.
  bool straightFlow() const { return Labels.empty(); }

  void run(std::vector<HighStmt> &In, std::map<VarKey, ExprPtr> &Copies,
           bool Unconditional, std::vector<HighStmt> &Out) {
    // A statement the pass drops leaves the label a jump lands on.
    auto Anchor = [&](const HighStmt &S) {
      if (!S.Addr || !Labels.count(S.Addr))
        return;
      HighStmt Kept;
      Kept.Kind = StmtKind::Block;
      Kept.Addr = S.Addr;
      Out.push_back(std::move(Kept));
    };
    for (HighStmt &S : In) {
      rewriteUses(S, Copies);
      if (S.Kind == StmtKind::Block) {
        Anchor(S);
        run(S.Body, Copies, Unconditional, Out);
        continue;
      }
      if ((S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) && S.Cond) {
        if (const auto Taken = foldToConstant(*S.Cond)) {
          Anchor(S);
          run(*Taken ? S.Body : S.ElseBody, Copies, Unconditional, Out);
          continue;
        }
        std::vector<HighStmt> Then, Else;
        std::map<VarKey, ExprPtr> Inner = Copies;
        run(S.Body, Inner, /*Unconditional=*/false, Then);
        Inner = Copies;
        run(S.ElseBody, Inner, /*Unconditional=*/false, Else);
        S.Body = std::move(Then);
        S.ElseBody = std::move(Else);
        if (S.Kind == StmtKind::IfElse && S.ElseBody.empty())
          S.Kind = StmtKind::If;
        Out.push_back(std::move(S));
        continue;
      }
      if (Unconditional && S.Kind == StmtKind::Assign && S.Dst &&
          S.Dst->Kind == ExprKind::Var && copyable(S.Val) &&
          Defs[keyOf(S.Dst->Var)] == 1) {
        Copies[keyOf(S.Dst->Var)] = S.Val;
        continue;
      }
      // What a loop, a switch or a nested region holds runs under conditions
      // of its own: its uses read the copies known here, and no copy goes.
      auto Nested = [&](std::vector<HighStmt> &List) {
        std::vector<HighStmt> Kept;
        std::map<VarKey, ExprPtr> Inner = Copies;
        run(List, Inner, /*Unconditional=*/false, Kept);
        List = std::move(Kept);
      };
      Nested(S.Body);
      Nested(S.ElseBody);
      for (SwitchCase &Case : S.Cases)
        Nested(Case.Body);
      Nested(S.DefaultBody);
      for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
        Nested(Clause);
      Out.push_back(std::move(S));
    }
  }

private:
  std::map<VarKey, unsigned> Defs;
  std::set<va_t> Labels;

  bool copyable(const ExprPtr &V) {
    if (!V || V->IndirectTarget)
      return false;
    if (V->Kind == ExprKind::Const)
      return true;
    return V->Kind == ExprKind::Var && Defs[keyOf(V->Var)] <= 1;
  }

  void rewriteUses(HighStmt &S, const std::map<VarKey, ExprPtr> &Copies) {
    auto Rewrite = [&](ExprPtr &Root) {
      mapExpr(Root, [&](ExprPtr E) -> ExprPtr {
        if (E && E->Kind == ExprKind::Var)
          if (auto It = Copies.find(keyOf(E->Var)); It != Copies.end())
            return cloneExpr(It->second);
        return foldExpr(std::move(E));
      });
    };
    forEachExpr(S, [&](ExprPtr &Root) {
      // The variable an assignment defines is not a use.
      if (&Root == &S.Dst && Root && Root->Kind == ExprKind::Var)
        return;
      Rewrite(Root);
    });
    for (HighEHClause &Clause : S.EHClauses)
      if (Clause.FilterValue)
        Rewrite(Clause.FilterValue);
  }
};

} // namespace

/// A pure integer value re-evaluated to one constant, when every leaf is a
/// numeric constant.  Covers the two's-complement idiom a compiler emits for
/// `AbnormalTermination()` (`(0 - (int)(flag != 0)) + k`), the byte a handler
/// stores its flag as, and the tests a handler makes of the flag.
std::optional<uint64_t> foldToConstant(const HighExpr &E, unsigned Depth) {
  if (Depth > limits::kMaxCExprPrintDepth)
    return std::nullopt;
  const uint64_t Mask = E.Type && E.Type->Size && E.Type->Size < 8
                            ? (uint64_t(1) << (E.Type->Size * 8)) - 1
                            : ~uint64_t(0);
  auto Trunc = [&](uint64_t V) { return V & Mask; };
  if (E.Kind == ExprKind::Const) {
    if (!scalarConstant(E))
      return std::nullopt;
    return Trunc(E.ConstVal);
  }
  auto Operand = [&](size_t I) -> std::optional<uint64_t> {
    return I < E.Operands.size() && E.Operands[I]
               ? foldToConstant(*E.Operands[I], Depth + 1)
               : std::nullopt;
  };
  auto OperandBytes = [&](size_t I) -> unsigned {
    return I < E.Operands.size() && E.Operands[I] && E.Operands[I]->Type
               ? E.Operands[I]->Type->Size
               : 0;
  };
  if (E.Kind == ExprKind::Cast || E.Kind == ExprKind::BitCast) {
    if (auto V = Operand(0))
      return Trunc(*V);
    return std::nullopt;
  }
  if (E.Kind == ExprKind::UnaryOp) {
    const auto V = Operand(0);
    if (!V)
      return std::nullopt;
    switch (E.Op) {
    case NdOp::INT_ZEXT:
    case NdOp::CAST:
      return Trunc(*V);
    case NdOp::INT_SEXT: {
      const unsigned Bytes = OperandBytes(0);
      if (!Bytes)
        return std::nullopt;
      return Trunc(signExtend(*V, Bytes));
    }
    case NdOp::INT_NEG2:
      return Trunc(0 - *V);
    // Both spellings of the complement; INT_NEG2 is the negation.
    case NdOp::INT_NEGATE:
    case NdOp::INT_NOT:
      return Trunc(~*V);
    case NdOp::BOOL_NOT:
      return *V == 0 ? 1 : 0;
    default:
      return std::nullopt;
    }
  }
  if (E.Kind != ExprKind::BinOp || E.Operands.size() != 2)
    return std::nullopt;
  const auto A = Operand(0);
  const auto B = Operand(1);
  if (!A || !B)
    return std::nullopt;
  auto Signed = [&](uint64_t V) -> std::optional<int64_t> {
    const unsigned Bytes = OperandBytes(0);
    if (!Bytes || Bytes != OperandBytes(1))
      return std::nullopt;
    return static_cast<int64_t>(signExtend(V, Bytes));
  };
  switch (E.Op) {
  case NdOp::INT_ADD:
    return Trunc(*A + *B);
  case NdOp::INT_SUB:
    return Trunc(*A - *B);
  case NdOp::INT_MULT:
    return Trunc(*A * *B);
  case NdOp::INT_AND:
    return Trunc(*A & *B);
  case NdOp::INT_OR:
    return Trunc(*A | *B);
  case NdOp::INT_XOR:
    return Trunc(*A ^ *B);
  case NdOp::INT_LEFT:
    return *B >= 64 ? 0 : Trunc(*A << *B);
  case NdOp::INT_RIGHT:
    return *B >= 64 ? 0 : Trunc(*A >> *B);
  case NdOp::SUBBYTES:
    // The value's bytes from the byte offset on, at the result's width.
    return *B >= 8 ? 0 : Trunc(*A >> (*B * 8));
  case NdOp::INT_EQUAL:
    return *A == *B ? 1 : 0;
  case NdOp::INT_NOTEQUAL:
    return *A != *B ? 1 : 0;
  case NdOp::INT_LESS:
    return *A < *B ? 1 : 0;
  case NdOp::INT_LESSEQUAL:
    return *A <= *B ? 1 : 0;
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL: {
    const auto SA = Signed(*A);
    const auto SB = Signed(*B);
    if (!SA || !SB)
      return std::nullopt;
    return (E.Op == NdOp::INT_SLESS ? *SA < *SB : *SA <= *SB) ? 1 : 0;
  }
  case NdOp::BOOL_AND:
    return *A != 0 && *B != 0 ? 1 : 0;
  case NdOp::BOOL_OR:
    return *A != 0 || *B != 0 ? 1 : 0;
  case NdOp::BOOL_XOR:
    return (*A != 0) != (*B != 0) ? 1 : 0;
  default:
    return std::nullopt;
  }
}

void simplifyProjectedBody(std::vector<HighStmt> &Body) {
  // The second pass counts definitions without the branches the first one
  // dropped, so a value an `if` chose on both arms is one copy by then.
  for (int Pass = 0; Pass < 2; ++Pass) {
    ProjectedBodySimplifier Simplifier(Body);
    std::map<VarKey, ExprPtr> Copies;
    std::vector<HighStmt> Out;
    Simplifier.run(Body, Copies, /*Unconditional=*/Simplifier.straightFlow(),
                   Out);
    Body = std::move(Out);
  }
}

std::set<VarKey> definedVariables(const std::vector<HighStmt> &Body) {
  std::set<VarKey> Defined;
  for (const auto &[Key, Count] : countDefinitions(Body))
    Defined.insert(Key);
  return Defined;
}

bool isEntryValue(const MedVar &V, const std::set<VarKey> &Defined) {
  return (V.Kind == MedVar::Reg || V.Kind == MedVar::Flag) && V.SSAVer == 0 &&
         !Defined.count(varKey(V));
}

bool funcletVariablesMovable(
    const std::vector<HighStmt> &Body, Arch TargetArch, int MaxParam,
    const std::function<bool(const MedVar &)> &EntryRegisterKnown) {
  const uint64_t SP = getTargetRegInfo(TargetArch).StackPointer;
  // Version 0 of a register the handler writes before reading is that
  // write, one of its own values; only an undefined one is read on entry.
  const std::set<VarKey> Defined = definedVariables(Body);
  auto Movable = [&](const MedVar &V) {
    switch (V.Kind) {
    case MedVar::Const:
    case MedVar::Temp:
      return true;
    case MedVar::Param:
      return V.Id >= 0 && V.Id <= MaxParam;
    case MedVar::Reg:
      // Its own stack pointer names its own frame, not the parent's; a
      // register it reads on entry is the dispatcher's unless the parent's
      // value is known.
      if (V.RegOff == SP)
        return false;
      return !isEntryValue(V, Defined) || EntryRegisterKnown(V);
    case MedVar::Flag:
      return !isEntryValue(V, Defined);
    case MedVar::SEHExceptionCode:
      // The code a nested `__except` arm of its own captures moves with it.
      return true;
    default:
      // Its own frame slots and return value are its own.
      return false;
    }
  };
  bool OK = true;
  walkStmts(Body, [&](const HighStmt &S) {
    // A definition of a parameter would make the substitution wrong.
    if (S.Dst && S.Dst->Kind == ExprKind::Var &&
        S.Dst->Var.Kind == MedVar::Param)
      OK = false;
    forEachExpr(S, [&](const ExprPtr &Root) {
      std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
        if (!E || !OK)
          return;
        if (E->Kind == ExprKind::EntryRegister ||
            (E->Kind == ExprKind::Var && !Movable(E->Var)))
          OK = false;
        for (const MedVar &Out : E->IntrinsicOutputs)
          if (Out.Kind == MedVar::Param || !Movable(Out))
            OK = false;
        E->forEachChildExpr(Visit);
      };
      Visit(Root);
    });
  });
  return OK;
}

namespace {

/// The variable numbers \p Stmts use.
std::set<int> usedIds(const std::vector<HighStmt> &Stmts) {
  std::set<int> Used;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E)
      return;
    if (E->Kind == ExprKind::Var && E->Var.Id >= 0)
      Used.insert(E->Var.Id);
    for (const MedVar &Out : E->IntrinsicOutputs)
      if (Out.Id >= 0)
        Used.insert(Out.Id);
    E->forEachChildExpr(Visit);
  };
  walkStmts(Stmts, [&](const HighStmt &S) {
    forEachExpr(S, Visit);
    for (const HighEHClause &Clause : S.EHClauses)
      Visit(Clause.FilterValue);
  });
  return Used;
}

/// The smallest variable number neither the parent, an attached body, nor
/// \p Avoid uses; nullopt past the int range.
std::optional<int> takeFreeId(FuncletNames &Names, const std::set<int> &Avoid) {
  auto Used = [&](int Id) {
    return Names.ParentIds->count(Id) || Names.Taken.count(Id);
  };
  // Every number below the cursor is used for good.
  while (Used(Names.Cursor)) {
    if (Names.Cursor == std::numeric_limits<int>::max())
      return std::nullopt;
    ++Names.Cursor;
  }
  int Id = Names.Cursor;
  while (Used(Id) || Avoid.count(Id)) {
    if (Id == std::numeric_limits<int>::max())
      return std::nullopt;
    ++Id;
  }
  Names.Taken.insert(Id);
  return Id;
}

} // namespace

bool renameFuncletLocals(std::vector<HighStmt> &Body, FuncletNames &Names) {
  // A name the handler's out-of-SSA pass gave keeps its sharing, past the
  // parent's names. An unnamed local keeps its kind, and so the way the
  // writer prints and inlines it, but takes a number of its own: its
  // spelling comes from the handler's numbering, which the parent's reuses.
  int MaxTag = -1;
  std::map<int, int> Fresh;
  const std::set<VarKey> Defined = definedVariables(Body);
  auto Unnamed = [&](const MedVar &V) {
    return V.RenameTag < 0 &&
           (V.Kind == MedVar::Temp || V.Kind == MedVar::Flag ||
            V.Kind == MedVar::Reg) &&
           !isEntryValue(V, Defined);
  };
  // Kinds share HighIR's numbering, and versions share a number's name.
  auto Local = [](const MedVar &V) { return V.Id; };
  // Each node once, even one the body shares.
  auto ForEachVar = [&](std::vector<HighStmt> &Stmts, auto &&Fn) {
    std::set<const HighExpr *> Seen;
    walkStmts(Stmts, [&](HighStmt &S) {
      forEachExpr(S, [&](ExprPtr &Root) {
        std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
          if (!E || !Seen.insert(E.get()).second)
            return;
          if (E->Kind == ExprKind::Var)
            Fn(E->Var);
          for (MedVar &Out : E->IntrinsicOutputs)
            Fn(Out);
          E->forEachChildExpr(Visit);
        };
        Visit(Root);
      });
    });
  };
  // A fresh number is none the handler uses either, so none is a number an
  // entry value it keeps still has.
  std::set<int> HandlerIds;
  int MaxCodeVersion = 0;
  ForEachVar(Body, [&](MedVar &V) {
    if (V.Id >= 0)
      HandlerIds.insert(V.Id);
    if (V.Kind == MedVar::SEHExceptionCode)
      MaxCodeVersion = std::max(MaxCodeVersion, V.SSAVer);
    if (V.RenameTag >= 0)
      MaxTag = std::max<int>(MaxTag, V.RenameTag);
    else if (Unnamed(V))
      Fresh.emplace(Local(V), 0);
  });
  if (Names.RenameTag < 0 ||
      Names.RenameTag + MaxTag > std::numeric_limits<int16_t>::max())
    return false;
  FuncletNames Moved = Names;
  for (auto &[Key, Id] : Fresh) {
    const std::optional<int> Free = takeFreeId(Moved, HandlerIds);
    if (!Free)
      return false;
    Id = *Free;
  }
  ForEachVar(Body, [&](MedVar &V) {
    if (V.Kind == MedVar::SEHExceptionCode)
      V.SSAVer += Names.ExceptionCodeVersion;
    if (V.RenameTag >= 0)
      V.RenameTag = static_cast<int16_t>(Names.RenameTag + V.RenameTag);
    else if (Unnamed(V))
      V.Id = Fresh.at(Local(V));
  });
  Moved.RenameTag += MaxTag + 1;
  Moved.ExceptionCodeVersion += MaxCodeVersion;
  Names = std::move(Moved);
  return true;
}

HighStmt setExitCode(const MedVar &Flag, uint64_t Code, va_t Addr) {
  HighStmt Set;
  Set.Kind = StmtKind::Assign;
  Set.Addr = Addr;
  Set.Dst = HighExpr::makeVar(Flag, NdType::makeInt(4));
  Set.Val = HighExpr::makeConst(Code, 4, ConstantAddressProvenance::Scalar);
  Set.Val->Type = NdType::makeInt(4);
  return Set;
}

HighStmt ifExitCode(const MedVar &Flag, uint64_t Code, HighStmt Then) {
  HighStmt If;
  If.Kind = StmtKind::If;
  If.Addr = Then.Addr;
  ExprPtr Value =
      HighExpr::makeConst(Code, 4, ConstantAddressProvenance::Scalar);
  Value->Type = NdType::makeInt(4);
  If.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL,
                                HighExpr::makeVar(Flag, NdType::makeInt(4)),
                                std::move(Value));
  If.Cond->Type = NdType::makeInt(1);
  If.Body.push_back(std::move(Then));
  return If;
}

/// Has \p Test, which ifExitCode made, hold for \p Code too.
void addExitCode(HighStmt &Test, const MedVar &Flag, uint64_t Code) {
  Test.Cond = HighExpr::makeBinop(NdOp::BOOL_OR, std::move(Test.Cond),
                                  ifExitCode(Flag, Code, HighStmt()).Cond);
  Test.Cond->Type = NdType::makeInt(1);
}

va_t takeLabel(std::set<va_t> &Labels, va_t Addr) {
  // Past what an address holds, so that no code is there.
  for (va_t Copy = 1;; ++Copy)
    if (const va_t Label = Addr ^ (Copy << 56 | Copy >> 8 << 48);
        Labels.insert(Label).second)
      return Label;
}

int takeFreeLocalId(FuncletNames &Names) {
  return takeFreeId(Names, {}).value_or(MedVar::UnspecifiedId);
}

MedVar takeFreeLocal(FuncletNames &Names, Arch TargetArch, uint16_t Size) {
  MedVar Local;
  Local.Kind = MedVar::Temp;
  Local.TheArch = TargetArch;
  Local.Id = takeFreeLocalId(Names);
  Local.SSAVer = 0;
  Local.RenameTag = -1;
  Local.Size = Size;
  return Local;
}

MedVar takeExitFlag(FuncletNames &Names, Arch TargetArch) {
  return takeFreeLocal(Names, TargetArch, 4);
}

MedVar entryStackPointer(const HighFunc &Parent, Arch TargetArch,
                         FuncletNames &Names) {
  std::optional<MedVar> Found;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E || Found)
      return;
    if (E->Kind == ExprKind::Var &&
        isSyntheticEntryStackPointer(E->Var, Parent, TargetArch) &&
        E->Var.Size == getTargetRegInfo(TargetArch).PointerSize) {
      Found = E->Var;
      return;
    }
    E->forEachChildExpr(Visit);
  };
  walkStmts(Parent.Body, [&](const HighStmt &S) { forEachExpr(S, Visit); });
  if (Found)
    return *Found;
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  MedVar SP;
  SP.Kind = MedVar::Reg;
  SP.TheArch = TargetArch;
  SP.RenameTag = -1;
  SP.SSAVer = 0;
  SP.Id = takeFreeId(Names, {}).value_or(MedVar::UnspecifiedId);
  SP.RegOff = TRI.StackPointer;
  SP.Size = TRI.PointerSize;
  return SP;
}

FuncletNames firstFreeNames(const std::vector<HighStmt> &Stmts) {
  FuncletNames Names;
  Names.RenameTag = maxRenameTag(Stmts) + 1;
  Names.ParentIds = std::make_shared<const std::set<int>>(usedIds(Stmts));
  // The numbering of the exception codes the parent's own arms capture.
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E)
      return;
    if (E->Kind == ExprKind::Var && E->Var.Kind == MedVar::SEHExceptionCode)
      Names.ExceptionCodeVersion =
          std::max(Names.ExceptionCodeVersion, E->Var.SSAVer);
    E->forEachChildExpr(Visit);
  };
  walkStmts(Stmts, [&](const HighStmt &S) { forEachExpr(S, Visit); });
  return Names;
}

ExprPtr makeAbnormalTermination() {
  // `AbnormalTermination()` is a compiler intrinsic declared by <excpt.h>,
  // like `GetExceptionCode()`; it takes no arguments and needs no declaration.
  ExprPtr Call = HighExpr::makeCall("AbnormalTermination", 0, {});
  Call->Type = NdType::makeInt(4);
  return Call;
}

int maxRenameTag(const std::vector<HighStmt> &Stmts) {
  int Max = -1;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E)
      return;
    Max = std::max<int>(Max, E->Var.RenameTag);
    for (const MedVar &Out : E->IntrinsicOutputs)
      Max = std::max<int>(Max, Out.RenameTag);
    E->forEachChildExpr(Visit);
  };
  walkStmts(Stmts, [&](const HighStmt &S) {
    forEachExpr(S, Visit);
    for (const HighEHClause &Clause : S.EHClauses)
      Visit(Clause.FilterValue);
  });
  return Max;
}

UnwindExits::UnwindExits(HighFunc &Parent) : Parent(Parent) { rebuild(); }

void UnwindExits::rebuild() {
  Copies.clear();
  Unstructured.clear();
  Jumps.clear();
  if (Parent.SEHLocalUnwindExits.empty())
    return;
  collect(Parent.Body);
  for (const Copy &C : Copies)
    Jumps.emplace(&(*C.List)[C.Jump], C.Exit->CallAddr);
  // A handler call no copy holds, such as one whose result the parent
  // reads, leaves its exit unstructured.
  std::map<va_t, size_t> Held;
  for (const Copy &C : Copies)
    Held[C.Exit->CallAddr] += C.Calls.size();
  std::map<va_t, size_t> Made;
  walkStmts(Parent.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &Root) {
      std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
        if (!E)
          return;
        if (E->Kind == ExprKind::Call)
          for (const MedSEHLocalUnwindExit &Exit : Parent.SEHLocalUnwindExits)
            if (Exit.CallAddr == E->CallSiteAddr &&
                llvm::any_of(Exit.Handlers, [&](const auto &H) {
                  return H.Entry == E->CallAddr;
                }))
              ++Made[Exit.CallAddr];
        E->forEachChildExpr(Visit);
      };
      Visit(Root);
    });
  });
  for (const auto &[Site, Count] : Made)
    if (Held[Site] != Count)
      Unstructured.insert(Site);
}

const MedSEHLocalUnwindExit::Handler *
UnwindExits::handlerCall(const HighStmt &S,
                         const MedSEHLocalUnwindExit *&Exit) const {
  const HighExpr *Call = nullptr;
  if (S.Kind == StmtKind::Call)
    Call = S.CallExpr.get();
  else if (S.Kind == StmtKind::ExprStmt && S.Val &&
           S.Val->Kind == ExprKind::Call)
    Call = S.Val.get();
  if (!Call || Call->Kind != ExprKind::Call || Call->IndirectTarget)
    return nullptr;
  for (const MedSEHLocalUnwindExit &Candidate : Parent.SEHLocalUnwindExits) {
    if (Candidate.CallAddr != Call->CallSiteAddr)
      continue;
    for (const MedSEHLocalUnwindExit::Handler &H : Candidate.Handlers)
      if (H.Entry == Call->CallAddr) {
        Exit = &Candidate;
        return &H;
      }
  }
  return nullptr;
}

namespace {

/// Whether \p Value is made of variables and numbers alone: evaluated before
/// or after a handler runs, it reads nothing the handler writes.
bool readsNothing(const ExprPtr &Value) {
  bool Pure = true;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E || !Pure)
      return;
    if (E->Kind == ExprKind::Call || E->Kind == ExprKind::Load ||
        E->Kind == ExprKind::Store || E->Kind == ExprKind::Undef ||
        E->MemoryOrdering != NdMemoryOrdering::None ||
        E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      Pure = false;
    E->forEachChildExpr(Visit);
  };
  Visit(Value);
  return Pure;
}

/// Whether \p S only moves values between variables: what a jump's block
/// sets for its target.
bool movesValuesOnly(const HighStmt &S) {
  return S.Kind == StmtKind::Nop ||
         (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var &&
          S.Val && readsNothing(S.Val));
}

} // namespace

void UnwindExits::collect(std::vector<HighStmt> &Stmts) {
  for (size_t I = 0; I < Stmts.size();) {
    const MedSEHLocalUnwindExit *Exit = nullptr;
    if (!handlerCall(Stmts[I], Exit)) {
      ++I;
      continue;
    }
    // The handlers in the exit's order, innermost first, and the values the
    // jump's block moves for its target.
    Copy C;
    C.List = &Stmts;
    C.Exit = Exit;
    const MedSEHLocalUnwindExit::Handler *Last = nullptr;
    size_t J = I;
    for (; J < Stmts.size(); ++J) {
      const MedSEHLocalUnwindExit *Next = nullptr;
      const MedSEHLocalUnwindExit::Handler *H = handlerCall(Stmts[J], Next);
      if (!H && movesValuesOnly(Stmts[J]))
        continue;
      if (!H || Next != Exit || (Last && H <= Last))
        break;
      C.Calls.push_back(J);
      Last = H;
    }
    // Structuring may have made the jump a `break` or a `continue` of a loop
    // around the exit, and routing its exits one to a landing.
    if (J == Stmts.size() || !((Stmts[J].Kind == StmtKind::Goto &&
                                (Stmts[J].GotoTarget == Exit->Target ||
                                 Landings.count(Stmts[J].GotoTarget))) ||
                               Stmts[J].Kind == StmtKind::Return ||
                               Stmts[J].Kind == StmtKind::Continue ||
                               Stmts[J].Kind == StmtKind::Break)) {
      Unstructured.insert(Exit->CallAddr);
      I = J;
      continue;
    }
    C.Jump = J;
    Copies.push_back(std::move(C));
    I = J + 1;
  }
  for (HighStmt &S : Stmts) {
    collect(S.Body);
    collect(S.ElseBody);
    for (SwitchCase &Case : S.Cases)
      collect(Case.Body);
    collect(S.DefaultBody);
    for (auto &ClauseBody : S.EHClauseBodies)
      collect(ClauseBody);
  }
}

const MedSEHLocalUnwindExit *
UnwindExits::fallingCopy(const std::vector<HighStmt> &Stmts, size_t End) const {
  const MedSEHLocalUnwindExit *Found = nullptr;
  for (size_t J = std::min(End, Stmts.size()); J-- > 0;) {
    const MedSEHLocalUnwindExit *Exit = nullptr;
    if (handlerCall(Stmts[J], Exit)) {
      if (Found && Exit != Found)
        break;
      Found = Exit;
      continue;
    }
    if (!movesValuesOnly(Stmts[J]))
      break;
  }
  return Found;
}

std::vector<va_t> UnwindExits::handlersRun(const HighStmt &Jump) const {
  std::vector<va_t> Handlers;
  if (!endsCopy(Jump))
    return Handlers;
  for (const Copy &C : Copies) {
    if (&(*C.List)[C.Jump] != &Jump)
      continue;
    const MedSEHLocalUnwindExit *Exit = nullptr;
    for (const size_t At : C.Calls)
      Handlers.push_back(handlerCall((*C.List)[At], Exit)->Entry);
  }
  return Handlers;
}

bool UnwindExits::endsCopy(const HighStmt &S) const {
  const auto It = Jumps.find(&S);
  return It != Jumps.end() && !Unstructured.count(It->second);
}

namespace {

/// The statement lists of \p Body and of everything nested in it, and the
/// addresses its statements print labels at.
void protectedContents(const std::vector<HighStmt> &Body,
                       std::set<const std::vector<HighStmt> *> &Lists,
                       std::set<va_t> &Labels) {
  Lists.insert(&Body);
  for (const HighStmt &S : Body) {
    if (S.Addr && S.Addr != InvalidVA)
      Labels.insert(S.Addr);
    if (S.Kind == StmtKind::While && S.LoopHeaderAddr)
      Labels.insert(S.LoopHeaderAddr);
    protectedContents(S.Body, Lists, Labels);
    protectedContents(S.ElseBody, Lists, Labels);
    for (const SwitchCase &Case : S.Cases)
      protectedContents(Case.Body, Lists, Labels);
    protectedContents(S.DefaultBody, Lists, Labels);
    for (const auto &ClauseBody : S.EHClauseBodies)
      protectedContents(ClauseBody, Lists, Labels);
  }
}

} // namespace

bool UnwindExits::runsInClause(const HighStmt &Jump, va_t Handler) const {
  if (!endsCopy(Jump))
    return false;
  for (const Copy &C : Copies) {
    if (&(*C.List)[C.Jump] != &Jump)
      continue;
    // It runs the handlers it still calls in order, innermost first, and a
    // clause runs after the explicit calls before it: only the last can go.
    if (C.Calls.empty())
      return false;
    const MedSEHLocalUnwindExit *Exit = nullptr;
    const auto *Last = handlerCall((*C.List)[C.Calls.back()], Exit);
    return Last && Last->Entry == Handler;
  }
  return false;
}

std::set<const HighStmt *> UnwindExits::runInClause(const HighStmt &Try,
                                                    va_t Handler) {
  std::set<const std::vector<HighStmt> *> Lists;
  std::set<va_t> Labels;
  protectedContents(Try.Body, Lists, Labels);
  Labels.erase(Try.Addr);
  std::set<const HighStmt *> Ran;
  // A list's copies come one after the other, before those of the lists nested
  // in it.  Last first, a deletion moves no statement a copy still names: the
  // jumps after it in its own list move up by one, and what is nested in those
  // stays where it is.
  for (const Copy &C : llvm::reverse(Copies)) {
    if (!Lists.count(C.List) || C.Calls.empty())
      continue;
    const MedSEHLocalUnwindExit *Exit = nullptr;
    const auto *H = handlerCall((*C.List)[C.Calls.back()], Exit);
    if (!H || H->Entry != Handler || !endsCopy((*C.List)[C.Jump]) ||
        ((*C.List)[C.Jump].Kind == StmtKind::Goto &&
         Labels.count((*C.List)[C.Jump].GotoTarget)))
      continue;
    // C runs the clause only when the goto leaves the try as a jump.
    (*C.List)[C.Jump].AbnormalExit = true;
    const HighStmt *First = C.List->data();
    std::set<const HighStmt *> Moved;
    for (auto It = Ran.lower_bound(First);
         It != Ran.end() && *It < First + C.List->size();)
      if (*It > First + C.Calls.back()) {
        Moved.insert(*It - 1);
        It = Ran.erase(It);
      } else
        ++It;
    C.List->erase(C.List->begin() + static_cast<ptrdiff_t>(C.Calls.back()));
    Ran.merge(Moved);
    Ran.insert(&(*C.List)[C.Jump - 1]);
  }
  rebuild();
  return Ran;
}

std::set<va_t> fallthroughAddresses(const std::vector<HighStmt> &Stmts,
                                    size_t Index) {
  // Empty anchors print nothing: each of their addresses is the point the
  // first statement that runs starts at.
  std::set<va_t> Addresses;
  for (size_t J = Index + 1; J < Stmts.size(); ++J) {
    const HighStmt &Next = Stmts[J];
    if (Next.Addr && Next.Addr != InvalidVA)
      Addresses.insert(Next.Addr);
    if (Next.Kind == StmtKind::While && Next.LoopHeaderAddr)
      Addresses.insert(Next.LoopHeaderAddr);
    if (Next.Kind != StmtKind::Nop &&
        !(Next.Kind == StmtKind::Block && Next.Body.empty()))
      break;
  }
  return Addresses;
}

void dropFallthroughExits(HighStmt &Try, const std::set<va_t> &Continuation,
                          const std::set<va_t> &Labels,
                          const UnwindExits &Exits) {
  auto Hidden = [](const HighStmt &S) {
    return S.Kind == StmtKind::Nop ||
           (S.Kind == StmtKind::Block && S.Body.empty());
  };
  // Only what runs last can fall through: the end of a branch, of a nested
  // try's body, or of an `__except` arm that resumes after its try.
  std::function<void(std::vector<HighStmt> &)> Tail =
      [&](std::vector<HighStmt> &Stmts) {
        size_t End = Stmts.size();
        while (End && Hidden(Stmts[End - 1]))
          --End;
        if (!End)
          return;
        HighStmt &Last = Stmts[End - 1];
        switch (Last.Kind) {
        case StmtKind::Goto:
          if (Continuation.count(Last.GotoTarget) && !Labels.count(Last.Addr) &&
              !Last.AbnormalExit && !Exits.endsCopy(Last)) {
            Stmts.erase(Stmts.begin() + static_cast<ptrdiff_t>(End - 1));
            Tail(Stmts);
          }
          return;
        case StmtKind::If:
        case StmtKind::IfElse:
          Tail(Last.Body);
          Tail(Last.ElseBody);
          return;
        case StmtKind::Block:
          Tail(Last.Body);
          return;
        case StmtKind::SEHTry:
          if (!Last.EHIsReducible)
            return;
          Tail(Last.Body);
          for (size_t I = 0;
               I < Last.EHClauses.size() && I < Last.EHClauseBodies.size(); ++I)
            if (Last.EHClauses[I].Kind == HighEHClauseKind::SEHExcept)
              Tail(Last.EHClauseBodies[I]);
          return;
        default:
          return;
        }
      };
  Tail(Try.Body);
}

void restoreFallingUnwindJumps(HighStmt &Try,
                               const std::set<va_t> &Continuation,
                               const UnwindExits &Exits) {
  auto Hidden = [](const HighStmt &S) {
    return S.Kind == StmtKind::Nop ||
           (S.Kind == StmtKind::Block && S.Body.empty());
  };
  std::function<void(std::vector<HighStmt> &)> Tail =
      [&](std::vector<HighStmt> &Stmts) {
        size_t End = Stmts.size();
        while (End && Hidden(Stmts[End - 1]))
          --End;
        if (!End)
          return;
        if (const MedSEHLocalUnwindExit *Exit = Exits.fallingCopy(Stmts, End)) {
          // Before any anchor that ends the list: a jump landing there still
          // falls out normally.
          if (Continuation.count(Exit->Target)) {
            HighStmt Jump;
            Jump.Kind = StmtKind::Goto;
            Jump.Addr = Stmts[End - 1].Addr;
            Jump.GotoTarget = Exit->Target;
            Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(End),
                         std::move(Jump));
          }
          return;
        }
        HighStmt &Last = Stmts[End - 1];
        switch (Last.Kind) {
        case StmtKind::If:
        case StmtKind::IfElse:
          Tail(Last.Body);
          Tail(Last.ElseBody);
          return;
        case StmtKind::Block:
          Tail(Last.Body);
          return;
        case StmtKind::SEHTry:
          if (!Last.EHIsReducible)
            return;
          Tail(Last.Body);
          for (size_t I = 0;
               I < Last.EHClauses.size() && I < Last.EHClauseBodies.size(); ++I)
            if (Last.EHClauses[I].Kind == HighEHClauseKind::SEHExcept)
              Tail(Last.EHClauseBodies[I]);
          return;
        default:
          return;
        }
      };
  Tail(Try.Body);
}

namespace {

/// The target of a call that unwinds to an address, past the casts its value
/// goes through: `_local_unwind(frame, target)` or ARM's `__jump_unwind`
/// (HighExpr::IsLocalUnwind).
std::optional<va_t> localUnwindCallTarget(const ExprPtr &Value) {
  const HighExpr *E = Value.get();
  while (E && (E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast ||
               (E->Kind == ExprKind::UnaryOp &&
                (E->Op == NdOp::CAST || E->Op == NdOp::INT_ZEXT ||
                 E->Op == NdOp::INT_SEXT)) ||
               (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES)))
    E = E->Operands.empty() ? nullptr : E->Operands[0].get();
  if (!E || E->Kind != ExprKind::Call || !E->IsLocalUnwind ||
      E->Operands.size() < 2)
    return std::nullopt;
  const HighExpr *Target = E->Operands[1].get();
  while (Target &&
         (Target->Kind == ExprKind::Cast || Target->Kind == ExprKind::BitCast ||
          (Target->Kind == ExprKind::UnaryOp &&
           (Target->Op == NdOp::CAST || Target->Op == NdOp::INT_ZEXT))))
    Target = Target->Operands.empty() ? nullptr : Target->Operands[0].get();
  if (!Target || Target->Kind != ExprKind::Const)
    return std::nullopt;
  return static_cast<va_t>(Target->ConstVal);
}

/// The value of \p S that is all it does, or null.
const ExprPtr *wholeValue(const HighStmt &S) {
  switch (S.Kind) {
  case StmtKind::Call:
    return &S.CallExpr;
  case StmtKind::ExprStmt:
  case StmtKind::Assign:
    return &S.Val;
  case StmtKind::Return:
    return &S.RetVal;
  default:
    return nullptr;
  }
}

} // namespace

void jumpLocalUnwinds(std::vector<HighStmt> &Stmts,
                      const std::set<va_t> &Targets, Arch TargetArch) {
  walkStmts(Stmts, [&](HighStmt &S) {
    const ExprPtr *Value = wholeValue(S);
    if (!Value || !*Value)
      return;
    const std::optional<va_t> Named = localUnwindCallTarget(*Value);
    if (!Named)
      return;
    // Windows on ARM runs only Thumb code, whose addresses carry the low bit.
    const va_t Target = static_cast<va_t>(
        normalizeCodeAddress(*Named, TargetArch, InstructionMode::Thumb));
    if (!Targets.count(Target))
      return;
    // The call never returns; what follows it in its list prints as what
    // follows any jump does.
    HighStmt Jump;
    Jump.Kind = StmtKind::Goto;
    Jump.Addr = S.Addr;
    Jump.GotoTarget = Target;
    Jump.AbnormalExit = true;
    S = std::move(Jump);
  });
}

namespace {

/// Whether control can reach the end of \p Stmts.
bool listRunsPast(const std::vector<HighStmt> &Stmts) {
  for (const HighStmt &S : Stmts)
    switch (S.Kind) {
    case StmtKind::Return:
    case StmtKind::Goto:
    case StmtKind::Break:
    case StmtKind::Continue:
      return false;
    case StmtKind::IfElse:
      if (!listRunsPast(S.Body) && !listRunsPast(S.ElseBody))
        return false;
      break;
    case StmtKind::Block:
      if (!listRunsPast(S.Body))
        return false;
      break;
    case StmtKind::Call:
      if (isTerminatingHighCall(S.CallExpr))
        return false;
      break;
    case StmtKind::SEHTry:
      // A `__finally` runs as the jump that leaves the try goes on; control
      // goes past the statement by its protected body or an `__except` arm.
      if (S.EHIsReducible && !listRunsPast(S.Body) &&
          llvm::none_of(
              llvm::seq<size_t>(0, S.EHClauseBodies.size()), [&](size_t K) {
                return K < S.EHClauses.size() &&
                       S.EHClauses[K].Kind == HighEHClauseKind::SEHExcept &&
                       listRunsPast(S.EHClauseBodies[K]);
              }))
        return false;
      break;
    default:
      break;
    }
  return true;
}

/// The labels statements of \p Stmts may be jumped to at.
std::set<va_t> landingAddresses(const std::vector<HighStmt> &Stmts) {
  std::set<va_t> Labels = gotoTargets(Stmts);
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::While && S.LoopHeaderAddr)
      Labels.insert(S.LoopHeaderAddr);
    for (const HighEHClause &Clause : S.EHClauses)
      if (Clause.HandlerVA)
        Labels.insert(Clause.HandlerVA);
  });
  return Labels;
}

/// Settles the `return`s of a handler's body for the clause that holds it.
class ReturnSettler {
public:
  ReturnSettler(std::vector<HighStmt> &Body, const std::set<va_t> *Leaving)
      : Body(Body), Labels(landingAddresses(Body)), Leaving(Leaving) {}

  bool run() {
    if (!settle(Body, /*Tail=*/true, Way::Jump))
      return false;
    if (EndLabel) {
      HighStmt Anchor;
      Anchor.Kind = StmtKind::Block;
      Anchor.Addr = *EndLabel;
      Body.push_back(std::move(Anchor));
    }
    return true;
  }

private:
  /// How a `return` that is not at the clause's end gets there.
  enum class Way : uint8_t {
    /// Past the statements after it.
    Jump,
    /// By ending the innermost `__try`: nothing follows that try, and its
    /// clause does nothing when control leaves it.
    Leave,
    /// Out of a `__try` whose `__finally` runs for the jump as it does for the
    /// `return`.
    Unwind,
    /// Not at all.
    None,
  };

  std::vector<HighStmt> &Body;
  std::set<va_t> Labels;
  const std::set<va_t> *Leaving;
  /// Where a `return` that is not at the clause's end jumps to.
  std::optional<va_t> EndLabel;

  /// Whether C runs nothing when control leaves \p Try from its protected
  /// body, by a jump or at its end.
  static bool leavesQuietly(const HighStmt &Try) {
    for (size_t K = 0; K < Try.EHClauses.size(); ++K) {
      const HighEHClause &Clause = Try.EHClauses[K];
      if (Clause.Kind != HighEHClauseKind::SEHExcept &&
          (Clause.FinallyKind == HighEHClause::FinallyBody::OutOfLine ||
           K >= Try.EHClauseBodies.size() || !Try.EHClauseBodies[K].empty()))
        return false;
    }
    return true;
  }

  bool leaves(const HighStmt &Return) const {
    return Leaving && Leaving->count(Return.Addr);
  }

  bool labelFollows(const std::vector<HighStmt> &Stmts, size_t I) const {
    return std::any_of(
        Stmts.begin() + static_cast<ptrdiff_t>(I) + 1, Stmts.end(),
        [&](const HighStmt &S) { return Labels.count(S.Addr) != 0; });
  }

  /// Settle \p Stmts, whose end ends the clause when \p Tail; a `return`
  /// before it goes there by \p Out.  False when one is left that cannot.
  bool settle(std::vector<HighStmt> &Stmts, bool Tail, Way Out) {
    // A last `return` that does nothing else leaves its statement before it
    // at the end of the clause.
    while (Tail && !Stmts.empty() && Stmts.back().Kind == StmtKind::Return &&
           !Labels.count(Stmts.back().Addr) && !leaves(Stmts.back()) &&
           !returnedWork(Stmts.back()))
      Stmts.pop_back();
    for (size_t I = 0; I < Stmts.size(); ++I) {
      const bool Last = I + 1 == Stmts.size();
      switch (Stmts[I].Kind) {
      case StmtKind::Return: {
        if (leaves(Stmts[I]))
          break;
        if (Out == Way::None)
          return false;
        std::optional<HighStmt> Work = returnedWork(Stmts[I]);
        const va_t Addr = Stmts[I].Addr;
        const bool AtEnd = Tail && !labelFollows(Stmts, I);
        size_t Keep = I;
        if (AtEnd)
          Stmts.resize(Keep);
        else
          Stmts.erase(Stmts.begin() + static_cast<ptrdiff_t>(Keep));
        // A jump that lands on the `return` still lands here.
        if (Labels.count(Addr)) {
          HighStmt Anchor;
          Anchor.Kind = StmtKind::Block;
          Anchor.Addr = Addr;
          Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(Keep),
                       std::move(Anchor));
          ++Keep;
        }
        if (Work) {
          Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(Keep),
                       std::move(*Work));
          ++Keep;
        }
        if (AtEnd)
          return true;
        if (!EndLabel) {
          // An address no statement of the body has.
          va_t Last = 0;
          walkStmts(Body, [&](const HighStmt &S) {
            if (S.Addr != InvalidVA)
              Last = std::max(Last, S.Addr);
          });
          EndLabel = std::max(Last, Addr) + 1;
        }
        HighStmt Jump;
        Jump.Kind = StmtKind::Goto;
        Jump.Addr = Addr;
        Jump.GotoTarget = *EndLabel;
        Jump.LeavesTry = Out == Way::Leave;
        Jump.AbnormalExit = Out == Way::Unwind;
        Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(Keep),
                     std::move(Jump));
        I = Keep;
        break;
      }
      case StmtKind::If:
        // `if (c) { A; return; } B` is `if (c) { A } else { B }`, in which each
        // arm's end is the clause's.
        if (Tail && !Last && !listRunsPast(Stmts[I].Body) &&
            !labelFollows(Stmts, I)) {
          HighStmt &If = Stmts[I];
          If.ElseBody.assign(std::make_move_iterator(Stmts.begin() + I + 1),
                             std::make_move_iterator(Stmts.end()));
          If.Kind = StmtKind::IfElse;
          Stmts.resize(I + 1);
          HighStmt &Kept = Stmts[I];
          if (!settle(Kept.Body, true, Out) ||
              !settle(Kept.ElseBody, true, Out))
            return false;
          if (Kept.ElseBody.empty())
            Kept.Kind = StmtKind::If;
          return true;
        }
        if (!settle(Stmts[I].Body, Tail && Last, Out))
          return false;
        break;
      case StmtKind::IfElse:
        if (!settle(Stmts[I].Body, Tail && Last, Out) ||
            !settle(Stmts[I].ElseBody, Tail && Last, Out))
          return false;
        if (Stmts[I].ElseBody.empty())
          Stmts[I].Kind = StmtKind::If;
        break;
      case StmtKind::Block:
        if (!settle(Stmts[I].Body, Tail && Last, Out))
          return false;
        break;
      case StmtKind::SEHTry:
      case StmtKind::CxxTry:
      case StmtKind::ItaniumTry: {
        // A region structuring left out prints as a plain block.
        if (!Stmts[I].EHIsReducible) {
          if (!settle(Stmts[I].Body, Tail && Last, Out))
            return false;
          break;
        }
        const bool Quiet = Tail && Last && Stmts[I].Kind == StmtKind::SEHTry &&
                           leavesQuietly(Stmts[I]);
        if (!settle(Stmts[I].Body, Quiet,
                    Stmts[I].Kind != StmtKind::SEHTry ? Way::None
                    : Quiet                           ? Way::Leave
                                                      : Way::Unwind))
          return false;
        for (size_t K = 0; K < Stmts[I].EHClauseBodies.size(); ++K) {
          const bool Except =
              K < Stmts[I].EHClauses.size() &&
              Stmts[I].EHClauses[K].Kind == HighEHClauseKind::SEHExcept;
          // A `__finally` clause's own returns were settled when it was
          // filled; an `__except` arm runs on where its try ends.
          if (Except && !settle(Stmts[I].EHClauseBodies[K], Tail && Last, Out))
            return false;
        }
        break;
      }
      default: {
        HighStmt &S = Stmts[I];
        if (!settle(S.Body, false, Out) || !settle(S.ElseBody, false, Out) ||
            !settle(S.DefaultBody, false, Out))
          return false;
        for (SwitchCase &Case : S.Cases)
          if (!settle(Case.Body, false, Out))
            return false;
        break;
      }
      }
    }
    return true;
  }
};

/// \p Stmts holds a `__try` whose empty `__except` arm jumps to a handler
/// after it, past a statement that does not run on, and only that arm enters
/// the handler's code: the code is the arm's, as its source wrote it.
void inlineExceptArms(std::vector<HighStmt> &Stmts,
                      const std::vector<HighStmt> &Whole) {
  for (size_t I = 0; I < Stmts.size(); ++I) {
    HighStmt &S = Stmts[I];
    inlineExceptArms(S.Body, Whole);
    inlineExceptArms(S.ElseBody, Whole);
    for (SwitchCase &Case : S.Cases)
      inlineExceptArms(Case.Body, Whole);
    inlineExceptArms(S.DefaultBody, Whole);
    for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
      inlineExceptArms(Clause, Whole);
    if (S.Kind != StmtKind::SEHTry || !S.EHIsReducible ||
        S.EHClauses.size() != 1 || S.EHClauseBodies.size() != 1 ||
        S.EHClauses.front().Kind != HighEHClauseKind::SEHExcept ||
        !S.EHClauseBodies.front().empty())
      continue;
    const va_t Handler = S.EHClauses.front().HandlerVA;
    size_t K = I + 1;
    while (K < Stmts.size() && Stmts[K].Addr != Handler)
      ++K;
    if (K == Stmts.size() || K == I + 1 ||
        listRunsPast({Stmts.begin() + static_cast<ptrdiff_t>(K) - 1,
                      Stmts.begin() + static_cast<ptrdiff_t>(K)}))
      continue;
    // The handler's code: up to what does not run on, or to the list's end.
    size_t End = K;
    while (End < Stmts.size()) {
      const bool RunsOn =
          listRunsPast({Stmts.begin() + static_cast<ptrdiff_t>(End),
                        Stmts.begin() + static_cast<ptrdiff_t>(End) + 1});
      ++End;
      if (!RunsOn)
        break;
    }
    // Running off the list must be what falling out of the try does.
    const bool Falls =
        End == Stmts.size() &&
        listRunsPast({Stmts.begin() + static_cast<ptrdiff_t>(K),
                      Stmts.begin() + static_cast<ptrdiff_t>(End)});
    if (Falls && Stmts[I + 1].Kind != StmtKind::Return)
      continue;
    // Nothing else enters it.
    std::set<va_t> Inside;
    for (size_t J = K; J < End; ++J)
      walkStmts(std::vector<HighStmt>{Stmts[J]}, [&](const HighStmt &Stmt) {
        if (Stmt.Addr)
          Inside.insert(Stmt.Addr);
      });
    bool Entered = false;
    walkStmts(Whole, [&](const HighStmt &Stmt) {
      if (Stmt.Kind == StmtKind::Goto && Inside.count(Stmt.GotoTarget))
        Entered = true;
      for (const HighEHClause &Clause : Stmt.EHClauses)
        if (&Clause != &S.EHClauses.front() && Inside.count(Clause.HandlerVA))
          Entered = true;
    });
    if (Entered)
      continue;
    S.EHClauseBodies.front().assign(
        std::make_move_iterator(Stmts.begin() + static_cast<ptrdiff_t>(K)),
        std::make_move_iterator(Stmts.begin() + static_cast<ptrdiff_t>(End)));
    Stmts.erase(Stmts.begin() + static_cast<ptrdiff_t>(K),
                Stmts.begin() + static_cast<ptrdiff_t>(End));
  }
}

} // namespace

bool settleHandlerReturns(std::vector<HighStmt> &Body,
                          const std::set<va_t> *Leaving) {
  inlineExceptArms(Body, Body);
  return ReturnSettler(Body, Leaving).run();
}

namespace {

/// Whether evaluating \p E only computes a value: no memory, call or unknown.
bool computesOnly(const HighExpr &E) {
  if (E.Kind == ExprKind::Call || E.Kind == ExprKind::Load ||
      E.Kind == ExprKind::Store || E.Kind == ExprKind::Undef ||
      E.MemoryOrdering != NdMemoryOrdering::None ||
      E.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  return llvm::all_of(E.Operands, [](const ExprPtr &Operand) {
    return !Operand || computesOnly(*Operand);
  });
}

/// Remove from \p Stmts the assignments of values nothing in \p Reads reads.
/// A variable as the source spells it: renaming gives an out-of-SSA name its
/// own tag on a number that a handler's other variables may share.
using PrintedName = std::pair<VarKey, int>;
PrintedName printedName(const MedVar &V) { return {keyOf(V), V.RenameTag}; }

bool dropUnreadIn(std::vector<HighStmt> &Stmts,
                  const std::map<PrintedName, unsigned> &Reads,
                  const std::set<va_t> &Labels) {
  bool Changed = false;
  for (size_t I = 0; I < Stmts.size();) {
    HighStmt &S = Stmts[I];
    Changed |= dropUnreadIn(S.Body, Reads, Labels);
    Changed |= dropUnreadIn(S.ElseBody, Reads, Labels);
    for (SwitchCase &Case : S.Cases)
      Changed |= dropUnreadIn(Case.Body, Reads, Labels);
    Changed |= dropUnreadIn(S.DefaultBody, Reads, Labels);
    for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
      Changed |= dropUnreadIn(Clause, Reads, Labels);
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var &&
        S.Val && computesOnly(*S.Val) &&
        !Reads.count(printedName(S.Dst->Var)) && !Labels.count(S.Addr)) {
      Stmts.erase(Stmts.begin() + static_cast<ptrdiff_t>(I));
      Changed = true;
      continue;
    }
    ++I;
  }
  return Changed;
}

/// Where \p E addresses \p Handler's own frame, as a displacement from its
/// entry stack pointer.
std::optional<int64_t>
ownFrameOffset(const HighExpr *E, uint64_t StackPointer,
               const std::map<PrintedName, std::optional<int64_t>> &Moved,
               unsigned Depth = 0) {
  if (!E || Depth > limits::kMaxCExprPrintDepth)
    return std::nullopt;
  if (E->Kind == ExprKind::Var) {
    if (const auto It = Moved.find(printedName(E->Var)); It != Moved.end())
      return It->second;
    return E->Var.Kind == MedVar::Reg && E->Var.RegOff == StackPointer &&
                   E->Var.SSAVer == 0 && E->Var.RenameTag < 0
               ? std::optional<int64_t>(0)
               : std::nullopt;
  }
  if (E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast)
    return E->Operands.size() == 1
               ? ownFrameOffset(E->Operands[0].get(), StackPointer, Moved,
                                Depth + 1)
               : std::nullopt;
  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_ADD && E->Op != NdOp::INT_SUB) || !E->Operands[1] ||
      E->Operands[1]->Kind != ExprKind::Const)
    return std::nullopt;
  const std::optional<int64_t> Base =
      ownFrameOffset(E->Operands[0].get(), StackPointer, Moved, Depth + 1);
  if (!Base)
    return std::nullopt;
  const int64_t Step = static_cast<int64_t>(E->Operands[1]->ConstVal);
  return E->Op == NdOp::INT_ADD ? *Base + Step : *Base - Step;
}

} // namespace

void dropUnreadValues(std::vector<HighStmt> &Body) {
  const std::set<va_t> Labels = landingAddresses(Body);
  for (bool Changed = true; Changed;) {
    std::map<PrintedName, unsigned> Reads;
    std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
      if (!E)
        return;
      if (E->Kind == ExprKind::Var)
        ++Reads[printedName(E->Var)];
      E->forEachChildExpr(Visit);
    };
    walkStmts(Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &Root) {
        if (&Root == &S.Dst && Root->Kind == ExprKind::Var)
          return;
        Visit(Root);
      });
      for (const HighEHClause &Clause : S.EHClauses)
        Visit(Clause.FilterValue);
    });
    Changed = dropUnreadIn(Body, Reads, Labels);
  }
}

bool localizeHandlerFrame(std::vector<HighStmt> &Body, Arch TargetArch) {
  const uint64_t SP = getTargetRegInfo(TargetArch).StackPointer;
  // What the names of the moved stack pointer hold, where one assignment gives
  // each: a handler that passes stack arguments addresses them through one, and
  // AArch64's `str x0, [sp, #-16]!` through the temporary of its writeback.
  std::map<PrintedName, std::optional<int64_t>> Moved;
  walkStmts(Body, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || S.Dst->Kind != ExprKind::Var ||
        (S.Dst->Var.Kind != MedVar::Temp &&
         (S.Dst->Var.Kind != MedVar::Reg || S.Dst->Var.RegOff != SP ||
          S.Dst->Var.RenameTag < 0)))
      return;
    const auto Offset = ownFrameOffset(S.Val.get(), SP, Moved);
    const auto [It, First] = Moved.try_emplace(printedName(S.Dst->Var), Offset);
    if (!First)
      It->second = std::nullopt;
  });
  auto SlotOffset = [&](const HighExpr *Address) {
    return ownFrameOffset(Address, SP, Moved);
  };
  // Each slot's accesses, which must agree on its width.
  struct Slot {
    uint16_t Size = 0;
    TypeRef Type;
    bool Read = false;
    MedVar Local;
  };
  std::map<int64_t, Slot> Slots;
  int NextId = 0;
  bool Consistent = true;
  auto Note = [&](int64_t Offset, uint16_t Size, const TypeRef &Type,
                  bool Read) {
    Slot &Found = Slots[Offset];
    if (Found.Size && Found.Size != Size)
      Consistent = false;
    Found.Size = Size;
    if (!Found.Type)
      Found.Type = Type;
    Found.Read |= Read;
  };
  std::function<void(const ExprPtr &)> NoteReads = [&](const ExprPtr &E) {
    if (!E)
      return;
    if (E->Kind == ExprKind::Var && E->Var.Id >= NextId)
      NextId = E->Var.Id + 1;
    if (E->Kind == ExprKind::Load && E->Operands.size() == 1 && E->Type &&
        E->Type->Size)
      if (const auto Offset = SlotOffset(E->Operands[0].get())) {
        Note(*Offset, E->Type->Size, E->Type, /*Read=*/true);
        return;
      }
    E->forEachChildExpr(NoteReads);
  };
  walkStmts(Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Store && S.StoreAddr && S.StoreVal &&
        S.StoreVal->Type && S.StoreVal->Type->Size) {
      if (const auto Offset = SlotOffset(S.StoreAddr.get())) {
        Note(*Offset, S.StoreVal->Type->Size, S.StoreVal->Type, /*Read=*/false);
        NoteReads(S.StoreVal);
        return;
      }
    }
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Load &&
        S.Dst->Operands.size() == 1 && S.Dst->Type && S.Dst->Type->Size) {
      if (const auto Offset = SlotOffset(S.Dst->Operands[0].get())) {
        Note(*Offset, S.Dst->Type->Size, S.Dst->Type, /*Read=*/false);
        NoteReads(S.Val);
        return;
      }
    }
    forEachExpr(S, NoteReads);
  });
  if (!Consistent)
    return false;
  if (Slots.empty())
    return true;
  // Slots that overlap are one object at two widths.
  int64_t End = std::numeric_limits<int64_t>::min();
  for (auto &[Offset, Found] : Slots) {
    if (Offset < End)
      return false;
    End = Offset + Found.Size;
    Found.Local.Kind = MedVar::Temp;
    Found.Local.TheArch = TargetArch;
    Found.Local.Id = NextId++;
    Found.Local.SSAVer = 0;
    Found.Local.RenameTag = -1;
    Found.Local.Size = Found.Size;
  }
  std::function<ExprPtr(ExprPtr)> Rewrite = [&](ExprPtr E) -> ExprPtr {
    if (!E)
      return E;
    if (E->Kind == ExprKind::Load && E->Operands.size() == 1)
      if (const auto Offset = SlotOffset(E->Operands[0].get()))
        return HighExpr::makeVar(Slots.at(*Offset).Local, E->Type);
    for (ExprPtr &Operand : E->Operands)
      Operand = Rewrite(Operand);
    E->IndirectTarget = Rewrite(E->IndirectTarget);
    return E;
  };
  std::function<void(std::vector<HighStmt> &)> Walk =
      [&](std::vector<HighStmt> &Stmts) {
        for (size_t I = 0; I < Stmts.size();) {
          HighStmt &S = Stmts[I];
          std::optional<int64_t> Written;
          if (S.Kind == StmtKind::Store && S.StoreAddr)
            Written = SlotOffset(S.StoreAddr.get());
          else if (S.Kind == StmtKind::Assign && S.Dst &&
                   S.Dst->Kind == ExprKind::Load && S.Dst->Operands.size() == 1)
            Written = SlotOffset(S.Dst->Operands[0].get());
          if (Written) {
            const Slot &Found = Slots.at(*Written);
            ExprPtr Value = S.Kind == StmtKind::Store ? S.StoreVal : S.Val;
            // A slot nothing reads holds nothing the clause wants.
            if (!Found.Read) {
              Stmts.erase(Stmts.begin() + static_cast<ptrdiff_t>(I));
              continue;
            }
            HighStmt Copy;
            Copy.Kind = StmtKind::Assign;
            Copy.Addr = S.Addr;
            Copy.Dst = HighExpr::makeVar(Found.Local, Found.Type);
            Copy.Val = Rewrite(Value);
            S = std::move(Copy);
            ++I;
            continue;
          }
          forEachExpr(S, [&](ExprPtr &Root) { Root = Rewrite(Root); });
          Walk(S.Body);
          Walk(S.ElseBody);
          for (SwitchCase &Case : S.Cases)
            Walk(Case.Body);
          Walk(S.DefaultBody);
          for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
            Walk(Clause);
          ++I;
        }
      };
  Walk(Body);
  // The moved stack pointer may have nothing left to address.
  dropUnreadValues(Body);
  return true;
}

void relabelHandlerCopy(std::vector<HighStmt> &Body, std::set<va_t> &Labels) {
  // The labels the copy prints: its own statements' a jump lands on.
  std::set<va_t> Own;
  walkStmts(Body, [&](const HighStmt &S) {
    Own.insert(S.Addr);
    if (S.Kind == StmtKind::While)
      Own.insert(S.LoopHeaderAddr);
  });
  Own.erase(0);
  std::map<va_t, va_t> Fresh;
  for (const va_t Label : landingAddresses(Body))
    if (Own.count(Label) && !Labels.insert(Label).second)
      Fresh[Label] = takeLabel(Labels, Label);
  if (Fresh.empty())
    return;
  const auto Moved = [&](va_t Addr) {
    const auto It = Fresh.find(Addr);
    return It == Fresh.end() ? Addr : It->second;
  };
  walkStmts(Body, [&](HighStmt &S) {
    S.Addr = Moved(S.Addr);
    if (S.Kind == StmtKind::While)
      S.LoopHeaderAddr = Moved(S.LoopHeaderAddr);
    if (S.Kind == StmtKind::Goto)
      S.GotoTarget = Moved(S.GotoTarget);
    for (HighEHClause &Clause : S.EHClauses) {
      Clause.HandlerVA = Moved(Clause.HandlerVA);
      for (va_t &Continuation : Clause.ContinuationVAs)
        Continuation = Moved(Continuation);
    }
  });
}

namespace {

/// Gives arm \p K of \p Try the jump that it makes without a body: to its
/// handler.  An arm that holds a handler without statements makes none.
void spellEmptyArm(HighStmt &Try, size_t K) {
  const HighEHClause &Clause = Try.EHClauses[K];
  if (!Try.EHClauseBodies[K].empty() ||
      Clause.Kind != HighEHClauseKind::SEHExcept || !Clause.HandlerVA ||
      Clause.FinallyKind == HighEHClause::FinallyBody::WholeBody)
    return;
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.Addr = Try.Addr;
  Jump.GotoTarget = Clause.HandlerVA;
  Try.EHClauseBodies[K].push_back(std::move(Jump));
}

} // namespace

ProtectedExits
scanProtectedExits(HighStmt &Try, const std::set<va_t> &Continuation,
                   llvm::function_ref<bool(const HighStmt &)> RunsClause) {
  ProtectedExits Result;
  std::set<const std::vector<HighStmt> *> Lists;
  std::set<va_t> Labels;
  protectedContents(Try.Body, Lists, Labels);
  // The label of the try's own address stands before it.
  Labels.erase(Try.Addr);
  std::function<void(std::vector<HighStmt> &, unsigned, unsigned, unsigned)>
      Scan = [&](std::vector<HighStmt> &Stmts, unsigned InnerTries,
                 unsigned Loops, unsigned Switches) {
        for (HighStmt &S : Stmts) {
          switch (S.Kind) {
          case StmtKind::Goto:
            if (S.GotoTarget == InvalidVA || S.LeavesTry ||
                Labels.count(S.GotoTarget) || RunsClause(S))
              break;
            if (!InnerTries && !S.AbnormalExit &&
                Continuation.count(S.GotoTarget))
              Result.ToContinuation.push_back(&S);
            else
              Result.Stranded.push_back(&S);
            break;
          case StmtKind::Return:
            if (!RunsClause(S))
              Result.Stranded.push_back(&S);
            break;
          case StmtKind::Break:
            if (!Loops && !Switches && !RunsClause(S))
              Result.Stranded.push_back(&S);
            break;
          case StmtKind::Continue:
            if (!Loops && !RunsClause(S))
              Result.Stranded.push_back(&S);
            break;
          case StmtKind::While:
          case StmtKind::DoWhile:
          case StmtKind::For:
            Scan(S.Body, InnerTries, Loops + 1, Switches);
            break;
          case StmtKind::Switch:
            for (SwitchCase &Case : S.Cases)
              Scan(Case.Body, InnerTries, Loops, Switches + 1);
            Scan(S.DefaultBody, InnerTries, Loops, Switches + 1);
            break;
          case StmtKind::SEHTry:
            if (!S.EHIsReducible)
              Result.UnstructuredRegion = true;
            Scan(S.Body, InnerTries + 1, Loops, Switches);
            // An arm is outside its own `__try`, in the enclosing one.  An
            // empty arm jumps to its handler: say so, where that leaves the
            // try and a jump has to be told from a normal exit.
            for (size_t K = 0; K < S.EHClauseBodies.size(); ++K) {
              if (K < S.EHClauses.size() &&
                  !Labels.count(S.EHClauses[K].HandlerVA))
                spellEmptyArm(S, K);
              Scan(S.EHClauseBodies[K], InnerTries, Loops, Switches);
            }
            break;
          case StmtKind::CxxTry:
          case StmtKind::ItaniumTry:
            Result.UnstructuredRegion = true;
            break;
          default:
            Scan(S.Body, InnerTries, Loops, Switches);
            Scan(S.ElseBody, InnerTries, Loops, Switches);
            break;
          }
        }
      };
  Scan(Try.Body, 0, 0, 0);
  return Result;
}

namespace {

/// Where control goes past \p List[\p I], past the list's end to
/// \p Continuation.
std::set<va_t> nextAddresses(const std::vector<HighStmt> &List, size_t I,
                             const std::set<va_t> &Continuation) {
  std::set<va_t> Next = fallthroughAddresses(List, I);
  for (size_t J = I + 1; J < List.size(); ++J) {
    const HighStmt &S = List[J];
    if (S.Kind != StmtKind::Nop &&
        !(S.Kind == StmtKind::Block && S.Body.empty()))
      return Next;
  }
  Next.insert(Continuation.begin(), Continuation.end());
  return Next;
}

/// The arm of an `__except` region in \p Stmts that does nothing but enter
/// \p Handler, empty or holding the jump.
HighStmt *findExceptEntering(std::vector<HighStmt> &Stmts, va_t Handler) {
  for (HighStmt &S : Stmts) {
    if (S.Kind == StmtKind::SEHTry && S.EHIsReducible &&
        S.EHClauses.size() == 1 && S.EHClauseBodies.size() == 1 &&
        S.EHClauses.front().Kind == HighEHClauseKind::SEHExcept &&
        S.EHClauses.front().HandlerVA == Handler) {
      const std::vector<HighStmt> &Arm = S.EHClauseBodies.front();
      if (Arm.empty() ||
          (Arm.size() == 1 && Arm.front().Kind == StmtKind::Goto &&
           Arm.front().GotoTarget == Handler))
        return &S;
    }
    for (std::vector<HighStmt> *List : {&S.Body, &S.ElseBody, &S.DefaultBody})
      if (HighStmt *Found = findExceptEntering(*List, Handler))
        return Found;
    for (SwitchCase &Case : S.Cases)
      if (HighStmt *Found = findExceptEntering(Case.Body, Handler))
        return Found;
    for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
      if (HighStmt *Found = findExceptEntering(Clause, Handler))
        return Found;
  }
  return nullptr;
}

} // namespace

void mergeSplitFinallyRanges(std::vector<HighStmt> &List, size_t I,
                             const std::vector<HighStmt> &Whole,
                             const std::set<va_t> &Continuation,
                             UnwindExits &Exits) {
  if (!isEmptyFinallyRegion(List[I]))
    return;
  const va_t Handler = List[I].EHClauses.front().FilterOrActionVA;
  for (size_t K = I + 1; K < List.size();) {
    HighStmt &Later = List[K];
    if (!isEmptyFinallyRegion(Later) ||
        Later.EHClauses.front().FilterOrActionVA != Handler ||
        Later.Body.empty()) {
      ++K;
      continue;
    }
    // Structuring may have folded the range's last jump into falling out.
    restoreFallingUnwindJumps(Later, nextAddresses(List, K, Continuation),
                              Exits);
    Exits.rebuild();
    if (listRunsPast(Later.Body)) {
      ++K;
      continue;
    }
    // The arm that runs this range's code, which only it enters.
    va_t Entry = Later.Addr;
    HighStmt *Inner = findExceptEntering(List[I].Body, Entry);
    for (size_t F = 0; !Inner && F < Later.Body.size(); ++F) {
      Entry = Later.Body[F].Addr;
      Inner = findExceptEntering(List[I].Body, Entry);
      if (Later.Body[F].Kind != StmtKind::Block &&
          Later.Body[F].Kind != StmtKind::Nop)
        break;
    }
    unsigned Named = 0;
    walkStmts(Whole, [&](const HighStmt &S) {
      Named += S.Kind == StmtKind::Goto && S.GotoTarget == Entry;
    });
    if (!Inner || Named > Inner->EHClauseBodies.front().size()) {
      ++K;
      continue;
    }
    Inner->EHClauseBodies.front() = std::move(Later.Body);
    ExceptionAddressRange &Range = List[I].EHRange;
    if (Later.EHRange.isValid()) {
      Range.Begin = std::min(Range.Begin, Later.EHRange.Begin);
      Range.End = std::max(Range.End, Later.EHRange.End);
    }
    // What jumped over this range now falls where it landed.
    const std::set<va_t> After = fallthroughAddresses(List, K);
    List.erase(List.begin() + static_cast<ptrdiff_t>(K));
    if (K > I + 1 && List[K - 1].Kind == StmtKind::Goto &&
        After.count(List[K - 1].GotoTarget) && !List[K - 1].AbnormalExit)
      List.erase(List.begin() + static_cast<ptrdiff_t>(K - 1));
    return;
  }
}

std::optional<HighStmt> returnedWork(const HighStmt &Return) {
  bool Calls = false;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E || Calls)
      return;
    Calls = E->Kind == ExprKind::Call;
    E->forEachChildExpr(Visit);
  };
  Visit(Return.RetVal);
  if (!Calls)
    return std::nullopt;
  HighStmt Work;
  Work.Kind = StmtKind::ExprStmt;
  Work.Addr = Return.Addr;
  Work.Val = Return.RetVal;
  return Work;
}

bool isEmptyFinallyRegion(const HighStmt &S) {
  return S.Kind == StmtKind::SEHTry && S.EHIsReducible &&
         S.EHClauses.size() == 1 && S.EHClauseBodies.size() == 1 &&
         S.EHClauses.front().Kind == HighEHClauseKind::SEHFinally &&
         S.EHClauses.front().FinallyKind ==
             HighEHClause::FinallyBody::OutOfLine &&
         S.EHClauseBodies.front().empty();
}

HighStmt guardAbnormalWork(std::vector<HighStmt> Abnormal) {
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Cond = makeAbnormalTermination();
  Guard.Body = std::move(Abnormal);
  return Guard;
}

namespace {

bool stmtEqual(const HighStmt &A, const HighStmt &B) {
  // `*p = v` reaches HighIR as a Store or as an assignment to a load; compare
  // the address and value either way.
  auto deref = [](const HighStmt &S, ExprPtr &Addr, ExprPtr &Val) {
    if (S.Kind == StmtKind::Store) {
      Addr = S.StoreAddr;
      Val = S.StoreVal;
      return true;
    }
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Load &&
        !S.Dst->Operands.empty()) {
      Addr = S.Dst->Operands[0];
      Val = S.Val;
      return true;
    }
    return false;
  };
  auto eq = [](const ExprPtr &X, const ExprPtr &Y) {
    if (!X || !Y)
      return X == Y;
    return X->structuralEq(*Y);
  };
  ExprPtr AAddr, AVal, BAddr, BVal;
  const bool ADeref = deref(A, AAddr, AVal);
  const bool BDeref = deref(B, BAddr, BVal);
  if (ADeref && BDeref)
    return eq(AAddr, BAddr) && eq(AVal, BVal);
  if (ADeref || BDeref || A.Kind != B.Kind)
    return false;
  auto listsEqual = [](const std::vector<HighStmt> &X,
                       const std::vector<HighStmt> &Y) {
    return llvm::equal(X, Y, stmtEqual);
  };
  switch (A.Kind) {
  case StmtKind::Assign:
  case StmtKind::ExprStmt:
  case StmtKind::Call:
    return eq(A.Dst, B.Dst) && eq(A.Val, B.Val) && eq(A.CallExpr, B.CallExpr);
  case StmtKind::If:
  case StmtKind::IfElse:
    return eq(A.Cond, B.Cond) && listsEqual(A.Body, B.Body) &&
           listsEqual(A.ElseBody, B.ElseBody);
  case StmtKind::Block:
    return listsEqual(A.Body, B.Body);
  case StmtKind::Goto:
    return A.GotoTarget == B.GotoTarget;
  case StmtKind::Nop:
    return true;
  default:
    // Nothing else is known to be one statement's copy of another.
    return false;
  }
}

/// The dereferenced address of a `*p = v` statement, either spelling, else
/// null.
const HighExpr *storeAddress(const HighStmt &S) {
  if (S.Kind == StmtKind::Store)
    return S.StoreAddr.get();
  if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Load &&
      !S.Dst->Operands.empty())
    return S.Dst->Operands[0].get();
  return nullptr;
}

/// Where the parent's statements after \p TryIndex begin the inline normal-path
/// copy of the finally: the leading run equal to the funclet body with the
/// abnormal flag folded false.  Returns the count to remove, or nullopt when no
/// such run is proved.  A deleted statement must not be a branch target, and
/// the run must not be an ambiguous prefix of a longer repetition, so removing
/// it cannot drop the parent's real continuation or a label a goto needs.
std::optional<size_t> inlineCopyLength(const std::vector<HighStmt> &Body,
                                       size_t TryIndex,
                                       const std::vector<HighStmt> &NormalBody,
                                       const std::set<va_t> &Targets) {
  if (NormalBody.empty() || TryIndex + 1 + NormalBody.size() > Body.size())
    return std::nullopt;
  for (size_t I = 0; I < NormalBody.size(); ++I) {
    const HighStmt &S = Body[TryIndex + 1 + I];
    if (!stmtEqual(S, NormalBody[I]))
      return std::nullopt;
    if (S.Addr && S.Addr != InvalidVA && Targets.count(S.Addr))
      return std::nullopt;
  }
  // If the statement right after the run repeats the last store's address, the
  // run could be a coincidental prefix rather than exactly the copy.
  const size_t After = TryIndex + 1 + NormalBody.size();
  if (const HighExpr *Last = storeAddress(Body[After - 1]);
      Last && After < Body.size())
    if (const HighExpr *Next = storeAddress(Body[After]);
        Next && Next->structuralEq(*Last))
      return std::nullopt;
  return NormalBody.size();
}

/// Whether \p Stmts end in a call that does not return.
bool endsInTermination(const std::vector<HighStmt> &Stmts) {
  return !Stmts.empty() && Stmts.back().Kind == StmtKind::Call &&
         isTerminatingHighCall(Stmts.back().CallExpr);
}

/// `__leave`, ending the innermost `__try` normally.
HighStmt leaveTry(va_t Addr, va_t Continuation) {
  HighStmt Leave;
  Leave.Kind = StmtKind::Goto;
  Leave.Addr = Addr;
  Leave.GotoTarget = Continuation;
  Leave.LeavesTry = true;
  return Leave;
}

/// Whether \p Cond is `Flag == k`, or several of them.
bool testsExitCode(const HighExpr *Cond, const MedVar &Flag) {
  if (!Cond || Cond->Kind != ExprKind::BinOp || Cond->Operands.size() != 2)
    return false;
  if (Cond->Op == NdOp::BOOL_OR)
    return testsExitCode(Cond->Operands[0].get(), Flag) &&
           testsExitCode(Cond->Operands[1].get(), Flag);
  return Cond->Op == NdOp::INT_EQUAL && Cond->Operands[0] &&
         Cond->Operands[0]->Kind == ExprKind::Var &&
         varKey(Cond->Operands[0]->Var) == varKey(Flag);
}

/// Whether \p S goes on with an exit that left the `__try` before it.
bool testsExitCode(const HighStmt &S, const MedVar &Flag) {
  return S.Kind == StmtKind::If && testsExitCode(S.Cond.get(), Flag);
}

/// Routes jumps out of a protected body: each sets its code and leaves the
/// innermost `__try`, and each `__try` a jump left this way passes it on.  A
/// jump for which the machine still runs the handlers of some nested `__try`s
/// leaves those as a jump, for C to run their clauses, and goes on from the
/// test after the outermost of them.
///
/// C reads what a `return` gives back before it runs a clause and outside the
/// `__try`s it left: a value that reads memory or calls is read where the
/// machine reads it, before the jump or once those handlers have run.
///
/// A test names the codes it passes on: a `__try` nested in the body may set
/// some of its own, which stay set after they are used.
class ExitRouter {
public:
  struct Route {
    uint64_t Code = 0;
    /// The statement before the jump sets the code already.
    bool IsSet = false;
    /// The handlers of nested `__try`s the machine runs for the jump, in order.
    std::vector<va_t> Handlers;
    /// The label after the body's own `__try`, for a jump that runs its clause.
    va_t Landing = 0;
    /// Keeps the value a `return` gives back.
    std::optional<HighStmt> Value;
  };

  ExitRouter(const std::map<const HighStmt *, Route> &Routes,
             const MedVar &Flag, va_t Continuation,
             llvm::function_ref<va_t(va_t)> TakeLanding)
      : Routes(Routes), Flag(Flag), Continuation(Continuation),
        TakeLanding(TakeLanding) {}

  void run(std::vector<HighStmt> &Stmts) {
    // A code names its jump by where the jump stands, so what a jump adds goes
    // to a list of its own and moves none that is still to be read.
    std::vector<HighStmt> Result;
    Result.reserve(Stmts.size());
    for (HighStmt &S : Stmts) {
      if (const auto It = Routes.find(&S); It != Routes.end()) {
        leave(It->second, S.Addr, Result);
        continue;
      }
      if (S.Kind != StmtKind::SEHTry) {
        run(S.Body);
        run(S.ElseBody);
        for (SwitchCase &Case : S.Cases)
          run(Case.Body);
        run(S.DefaultBody);
        Result.push_back(std::move(S));
        continue;
      }
      const va_t Handler =
          S.EHClauses.size() == 1 &&
                  S.EHClauses.front().Kind == HighEHClauseKind::SEHFinally
              ? S.EHClauses.front().FilterOrActionVA
              : 0;
      Around.push_back({Handler, S.Addr, 0, {}, {}});
      run(S.Body);
      Nested Left = std::move(Around.back());
      Around.pop_back();
      // An arm stands in the enclosing `__try`.
      for (size_t K = 0; K < S.EHClauseBodies.size(); ++K)
        if (K < S.EHClauses.size() &&
            S.EHClauses[K].Kind == HighEHClauseKind::SEHExcept)
          run(S.EHClauseBodies[K]);
      Result.push_back(std::move(S));
      if (Left.Codes.empty())
        continue;
      llvm::sort(Left.Codes);
      Left.Codes.erase(std::unique(Left.Codes.begin(), Left.Codes.end()),
                       Left.Codes.end());
      const size_t After = Result.size();
      llvm::move(Left.Values, std::back_inserter(Result));
      HighStmt Pass = ifExitCode(Flag, Left.Codes.front(),
                                 leaveTry(Left.Addr, Continuation));
      Pass.Addr = 0;
      for (const uint64_t Code : llvm::drop_begin(Left.Codes))
        addExitCode(Pass, Flag, Code);
      Result.push_back(std::move(Pass));
      Result[After].Addr = Left.Landing;
      if (!Around.empty())
        llvm::append_range(Around.back().Codes, Left.Codes);
    }
    Stmts = std::move(Result);
  }

private:
  /// A `__try` around the statement at hand, nested in the body.
  struct Nested {
    va_t Handler = 0;
    va_t Addr = 0;
    /// The label of the test after it, once a jump lands there.
    va_t Landing = 0;
    /// The codes of the jumps that go on after it.
    std::vector<uint64_t> Codes;
    /// What the `return`s among them read there.
    std::vector<HighStmt> Values;
  };

  /// Take a jump at \p Addr out of the `__try`s around it, at the end of
  /// \p Stmts.
  void leave(const Route &Jump, va_t Addr, std::vector<HighStmt> &Stmts) {
    // The outermost nested `__try` whose clause runs for it.  A handler called
    // after those is not in the body, and the call stays: so do the others.
    Nested *Last = nullptr;
    if (!Jump.Landing && !Jump.Handlers.empty()) {
      const auto It = llvm::find_if(Around, [&](const Nested &Try) {
        return Try.Handler == Jump.Handlers.back();
      });
      Last = It == Around.end() ? nullptr : &*It;
    }
    if (Jump.Value && Last)
      Last->Values.push_back(
          ifExitCode(Flag, Jump.Code, cloneStmt(*Jump.Value)));
    else if (Jump.Value)
      Stmts.push_back(cloneStmt(*Jump.Value));
    if (!Jump.IsSet)
      Stmts.push_back(setExitCode(Flag, Jump.Code, Addr));
    if (Last) {
      if (!Last->Landing)
        Last->Landing = TakeLanding(Last->Addr);
      Last->Codes.push_back(Jump.Code);
    } else if (!Jump.Landing) {
      if (!Around.empty())
        Around.back().Codes.push_back(Jump.Code);
      Stmts.push_back(leaveTry(Addr, Continuation));
      return;
    }
    HighStmt Out;
    Out.Kind = StmtKind::Goto;
    Out.Addr = Addr;
    Out.GotoTarget = Last ? Last->Landing : Jump.Landing;
    // The body's own clause has the jump run its handler.
    Out.AbnormalExit = !Last;
    Stmts.push_back(std::move(Out));
  }

  const std::map<const HighStmt *, Route> &Routes;
  const MedVar &Flag;
  va_t Continuation;
  /// A label for what follows the `__try` at an address.
  llvm::function_ref<va_t(va_t)> TakeLanding;
  /// Outermost first.
  std::vector<Nested> Around;
};

/// Whether \p S clears \p Flag, as routeExits does before each `__try` it
/// routes the exits of.
bool clearsExitCode(const HighStmt &S, const MedVar &Flag) {
  return S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var &&
         varKey(S.Dst->Var) == varKey(Flag) && S.Val &&
         S.Val->Kind == ExprKind::Const && S.Val->ConstVal == 0;
}

/// Prints a test in \p Stmts that passes an exit on as `if (Flag)` where the
/// routed `__try` around it holds no other: every code set there leaves it.
/// \p Alone says so of the list itself.
void shortenExitTests(std::vector<HighStmt> &Stmts, const MedVar &Flag,
                      bool Alone) {
  for (size_t I = 0; I < Stmts.size(); ++I) {
    HighStmt &S = Stmts[I];
    if (Alone && testsExitCode(S, Flag) && S.Body.size() == 1 &&
        S.Body.front().LeavesTry) {
      ExprPtr Zero =
          HighExpr::makeConst(0, 4, ConstantAddressProvenance::Scalar);
      Zero->Type = NdType::makeInt(4);
      S.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL,
                                   HighExpr::makeVar(Flag, NdType::makeInt(4)),
                                   std::move(Zero));
      S.Cond->Type = NdType::makeInt(1);
      continue;
    }
    bool Inside = Alone;
    if (S.Kind == StmtKind::SEHTry && I && clearsExitCode(Stmts[I - 1], Flag)) {
      Inside = true;
      walkStmts(S.Body, [&](const HighStmt &Nested) {
        Inside &= !clearsExitCode(Nested, Flag);
      });
    }
    shortenExitTests(S.Body, Flag, Inside);
    shortenExitTests(S.ElseBody, Flag, Alone);
    for (SwitchCase &Case : S.Cases)
      shortenExitTests(Case.Body, Flag, Alone);
    shortenExitTests(S.DefaultBody, Flag, Alone);
    for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
      shortenExitTests(Clause, Flag, Alone);
  }
}

/// Clears \p Flag where control goes on inside a routed `__try` after an exit
/// was abandoned on its way: in an `__except` arm that catches what a clause or
/// the value of a `return` raised, and before a jump out of a clause.  The code
/// would still say where the exit went when the routed `__try` is left some
/// other way.
class AbandonedExits {
public:
  explicit AbandonedExits(const MedVar &Flag) : Flag(Flag) {}

  struct Codes {
    /// The statements set a code.
    bool Set = false;
    /// What runs once one is set may raise.
    bool Raises = false;
  };

  /// Handles \p Stmts, which a routed `__try` holds if \p Routed.
  Codes run(std::vector<HighStmt> &Stmts, bool Routed) {
    Codes All;
    for (size_t I = 0; I < Stmts.size(); ++I) {
      HighStmt &S = Stmts[I];
      All.Set |= setsExitCode(S);
      All.Raises |= testsExitCode(S, Flag) && !S.Body.empty() &&
                    S.Body.front().Kind == StmtKind::Assign;
      const bool IsTry = S.Kind == StmtKind::SEHTry;
      Codes Own = run(
          S.Body, Routed || (IsTry && I && clearsExitCode(Stmts[I - 1], Flag)));
      add(All, run(S.ElseBody, Routed));
      for (SwitchCase &Case : S.Cases)
        add(All, run(Case.Body, Routed));
      add(All, run(S.DefaultBody, Routed));
      for (size_t K = 0;
           IsTry && K < S.EHClauses.size() && K < S.EHClauseBodies.size();
           ++K) {
        std::vector<HighStmt> &Clause = S.EHClauseBodies[K];
        if (S.EHClauses[K].Kind == HighEHClauseKind::SEHFinally) {
          if (!Own.Set)
            continue;
          if (Routed)
            clearBeforeJumps(Clause);
          walkStmts(Clause, [&](const HighStmt &Nested) {
            Own.Raises |= highStmtMayFault(Nested);
          });
          continue;
        }
        add(All, run(Clause, Routed));
        if (!Routed || !Own.Raises ||
            (!Clause.empty() && setsExitCode(Clause.front())))
          continue;
        spellEmptyArm(S, K);
        Clause.insert(Clause.begin(), setExitCode(Flag, 0, 0));
      }
      add(All, Own);
    }
    return All;
  }

private:
  bool setsExitCode(const HighStmt &S) const {
    return S.Kind == StmtKind::Assign && S.Dst &&
           S.Dst->Kind == ExprKind::Var && varKey(S.Dst->Var) == varKey(Flag) &&
           !clearsExitCode(S, Flag);
  }

  static void add(Codes &To, const Codes &More) {
    To.Set |= More.Set;
    To.Raises |= More.Raises;
  }

  void clearBeforeJumps(std::vector<HighStmt> &Stmts) {
    for (size_t I = 0; I < Stmts.size(); ++I) {
      if (Stmts[I].Kind == StmtKind::Goto && Stmts[I].AbnormalExit) {
        Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(I),
                     setExitCode(Flag, 0, Stmts[I].Addr));
        ++I;
        continue;
      }
      clearBeforeJumps(Stmts[I].Body);
      clearBeforeJumps(Stmts[I].ElseBody);
      for (SwitchCase &Case : Stmts[I].Cases)
        clearBeforeJumps(Case.Body);
      clearBeforeJumps(Stmts[I].DefaultBody);
      for (std::vector<HighStmt> &Clause : Stmts[I].EHClauseBodies)
        clearBeforeJumps(Clause);
    }
  }

  const MedVar &Flag;
};

/// What statements touch of their function's frame: the bytes they read or
/// write directly, by entry-SP displacement and width, and whether the frame's
/// address goes anywhere a load or a store does not take it straight to, such
/// as a variable, a call or memory, where any of it may be read or written.
struct FrameTouches {
  /// A frame address a store keeps in a word of the frame, which leaves for
  /// anywhere else only where something reads that word (foldFilterLists).
  struct Kept {
    int64_t Address;
    int64_t Word;
    uint64_t Size;
  };
  std::vector<std::pair<int64_t, uint64_t>> Bytes;
  /// Those of \ref Bytes that are read.
  std::vector<std::pair<int64_t, uint64_t>> Reads;
  /// The displacements of the frame addresses that go anywhere else.
  std::vector<int64_t> Addresses;
  std::vector<Kept> KeptAddresses;
  /// The frame is reached where this cannot follow.
  bool Lost = false;

  bool escapes() const { return Lost || !Addresses.empty(); }

  bool reads(int64_t At, uint64_t Size) const {
    return llvm::any_of(Reads, [&](const auto &Read) {
      return Read.first < At + static_cast<int64_t>(Size) &&
             At < Read.first + static_cast<int64_t>(Read.second);
    });
  }

  /// Whether this takes the frame address at \p At, kept in a word or not.
  bool takes(int64_t At) const {
    return llvm::is_contained(Addresses, At) ||
           llvm::any_of(KeptAddresses,
                        [&](const Kept &K) { return K.Address == At; });
  }

  bool overlaps(int64_t At, uint64_t Size) const {
    return escapes() || llvm::any_of(Bytes, [&](const auto &Touched) {
             return Touched.first < At + static_cast<int64_t>(Size) &&
                    At < Touched.first + static_cast<int64_t>(Touched.second);
           });
  }
};

/// The variable a HighIR name prints as (HighCWriter::rawVarName): a renamed
/// name is its number's, whichever register or temporary it came from, kept
/// apart from every identity varKey gives.
VarKey printedVar(const MedVar &V) {
  return V.RenameTag >= 0 ? VarKey{std::numeric_limits<int>::min(), V.RenameTag}
                          : varKey(V);
}

/// The distance of \p E from the entry stack pointer, the stack pointer's
/// name the projections spell the parent's frame from (entryStackPointer), or
/// from a variable \p Aliases gives a fixed distance (by printedVar): past
/// views, by constants added or taken away.
std::optional<int64_t> entryDistance(const HighExpr *E, uint64_t StackPointer,
                                     const std::map<VarKey, int64_t> &Aliases) {
  E = seh_filter::peelViews(E);
  if (!E)
    return std::nullopt;
  if (E->Kind == ExprKind::Var) {
    if (E->Var.Kind == MedVar::Reg && E->Var.RegOff == StackPointer &&
        E->Var.SSAVer == 0 && E->Var.RenameTag < 0)
      return 0;
    const auto It = Aliases.find(printedVar(E->Var));
    return It == Aliases.end() ? std::nullopt
                               : std::optional<int64_t>(It->second);
  }
  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_ADD && E->Op != NdOp::INT_SUB))
    return std::nullopt;
  const HighExpr *Step = seh_filter::peelViews(E->Operands[1].get());
  const HighExpr *From = E->Operands[0].get();
  if (E->Op == NdOp::INT_ADD && (!Step || Step->Kind != ExprKind::Const)) {
    From = E->Operands[1].get();
    Step = seh_filter::peelViews(E->Operands[0].get());
  }
  if (!Step || Step->Kind != ExprKind::Const)
    return std::nullopt;
  const auto Base = entryDistance(From, StackPointer, Aliases);
  if (!Base)
    return std::nullopt;
  const int64_t Delta = llvm::SignExtend64<32>(Step->ConstVal);
  return E->Op == NdOp::INT_ADD ? *Base + Delta : *Base - Delta;
}

/// The variables a function gives frame addresses (`v0 = RSP - 0x38`), as the
/// writer's frame aliases: pointer-width variables, as they print, whose every
/// assignment is the same address of the frame, perhaps through another such
/// variable.  The stack pointer the prologue leaves is one, whichever of its
/// names a use reads, also where a copied tail assigns it again.  A variable
/// assigned anything else is none, and each value it is assigned counts where
/// it is assigned.  \p Definitions receives the aliases' assignments.
std::map<VarKey, int64_t>
frameAliases(const std::vector<HighStmt> &Body, Arch TargetArch,
             std::set<const HighStmt *> &Definitions) {
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  std::map<VarKey, std::vector<const HighStmt *>> Assignments;
  walkStmts(Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var)
      Assignments[printedVar(S.Dst->Var)].push_back(&S);
  });
  std::map<VarKey, int64_t> Aliases;
  // A variable defined from another resolves once that one has.
  for (bool Grew = true; Grew;) {
    Grew = false;
    for (const auto &[Key, Stmts] : Assignments) {
      if (Aliases.count(Key))
        continue;
      std::optional<int64_t> Same;
      for (const HighStmt *S : Stmts) {
        const auto At =
            S->Val && S->Dst->Var.Size == TRI.PointerSize
                ? entryDistance(S->Val.get(), TRI.StackPointer, Aliases)
                : std::nullopt;
        if (!At || (Same && *Same != *At)) {
          Same.reset();
          break;
        }
        Same = At;
      }
      if (!Same)
        continue;
      Aliases.emplace(Key, *Same);
      Definitions.insert(Stmts.begin(), Stmts.end());
      Grew = true;
    }
  }
  return Aliases;
}

/// What \p Stmts, their clauses' filter values included, touch of their
/// function's frame, in the coordinates the filter folder reads it in, reading
/// \p Aliases' names as the addresses they hold and leaving out their
/// \p Definitions.  Any other name of the stack pointer, such as one a move
/// renamed, reaches the frame where this cannot follow, as does running out of
/// \p Budget, one expression node each.
FrameTouches frameTouches(const std::vector<HighStmt> &Stmts, Arch TargetArch,
                          const std::map<VarKey, int64_t> &Aliases,
                          const std::set<const HighStmt *> &Definitions,
                          size_t &Budget) {
  FrameTouches Touches;
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  auto Width = [&](const TypeRef &Type) -> uint64_t {
    return Type && Type->Size ? Type->Size : TRI.PointerSize;
  };
  auto Offset = [&](const ExprPtr &Address) {
    return entryDistance(Address.get(), TRI.StackPointer, Aliases);
  };
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E)
      return;
    if (!Budget) {
      Touches.Lost = true;
      return;
    }
    --Budget;
    if (E->Kind == ExprKind::Var && E->Var.Kind == MedVar::Reg &&
        E->Var.RegOff == TRI.StackPointer && !Offset(E)) {
      Touches.Lost = true;
      return;
    }
    if (E->Kind == ExprKind::Load && !E->Operands.empty()) {
      if (const auto At = Offset(E->Operands[0])) {
        Touches.Bytes.emplace_back(*At, Width(E->Type));
        Touches.Reads.emplace_back(*At, Width(E->Type));
        return;
      }
    } else if (E->Kind == ExprKind::Store && E->Operands.size() == 2) {
      // A filter value's write (seh_filter::foldFilterBody).
      if (const auto At = Offset(E->Operands[0])) {
        Touches.Bytes.emplace_back(*At, Width(E->Type));
        if (const auto Kept = Offset(E->Operands[1]))
          Touches.KeptAddresses.push_back({*Kept, *At, Width(E->Type)});
        else
          Visit(E->Operands[1]);
        return;
      }
    } else if (const auto At = Offset(E)) {
      Touches.Addresses.push_back(*At);
      return;
    }
    E->forEachChildExpr(Visit);
  };
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (Definitions.count(&S))
      return;
    bool KeptValue = false;
    if (S.Kind == StmtKind::Store && S.StoreAddr) {
      if (const auto At = Offset(S.StoreAddr)) {
        const uint64_t Size =
            Width(S.StoreVal ? S.StoreVal->Type : S.StoreAddr->Type);
        Touches.Bytes.emplace_back(*At, Size);
        if (const auto Kept = Offset(S.StoreVal)) {
          Touches.KeptAddresses.push_back({*Kept, *At, Size});
          KeptValue = true;
        }
      } else
        Visit(S.StoreAddr);
    }
    forEachExpr(S, [&](const ExprPtr &E) {
      if (&E != &S.StoreAddr && !(KeptValue && &E == &S.StoreVal))
        Visit(E);
    });
    for (const HighEHClause &Clause : S.EHClauses)
      Visit(Clause.FilterValue);
  });
  return Touches;
}

/// Whether a termination handler of \p Stmts still runs out of line, as a call
/// or from the runtime alone, where what it reads of the frame is not in them.
bool runsHandlerOutOfLine(const std::vector<HighStmt> &Stmts) {
  bool Found = false;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::SEHTry)
      return;
    if (!S.EHIsReducible)
      Found = true;
    for (const HighEHClause &Clause : S.EHClauses)
      if (Clause.Kind == HighEHClauseKind::SEHFinally &&
          Clause.FinallyKind == HighEHClause::FinallyBody::OutOfLine)
        Found = true;
  });
  return Found;
}

/// Fills the `__finally` clauses of one function, outermost first: a local
/// unwind's handler calls leave the exit in the order of the clauses that take
/// them.
class ParentFill {
public:
  ParentFill(HighFunc &Parent, const std::map<va_t, HighFunc *> &ByEntry,
             const std::map<va_t, HighFunc *> &Filters,
             const std::map<va_t, const HighFunc *> &Units, Arch TargetArch,
             std::set<va_t> *Merged,
             std::unique_ptr<HandlerProjection> Projection)
      : Parent(Parent), ByEntry(ByEntry), Filters(Filters), Units(Units),
        TargetArch(TargetArch), Merged(Merged),
        Projection(std::move(Projection)), Exits(Parent) {}

  void run() {
    takeResumes(Parent.Body);
    // The targets a handler's certified local unwinds may jump to, where the
    // parent has code to land on.  Another handler's runtime call stays one.
    walkStmts(Parent.Body, [&](const HighStmt &S) {
      if (S.Addr && S.Addr != InvalidVA)
        Labels.insert(S.Addr);
      if (S.Kind == StmtKind::While && S.LoopHeaderAddr)
        Labels.insert(S.LoopHeaderAddr);
    });
    for (va_t Target : Parent.SEHHandlerUnwindTargets)
      if (Labels.count(Target) && !Labels.count(sehResumeEntry(Target)))
        UnwindTargets.insert(Target);
    fillList(Parent.Body, {});
    if (ExitFlag) {
      shortenExitTests(Parent.Body, *ExitFlag, false);
      AbandonedExits(*ExitFlag).run(Parent.Body, false);
    }
    // Once every `__finally` holds its handler, what the parent's statements
    // touch of its frame is all there is to know.
    if (!Filters.empty())
      foldFilterLists(Parent.Body);
  }

private:
  HighFunc &Parent;
  const std::map<va_t, HighFunc *> &ByEntry;
  /// The filter callbacks some function's scope table names, by entry.
  const std::map<va_t, HighFunc *> &Filters;
  /// The unit's functions by entry, when it has filter callbacks.
  const std::map<va_t, const HighFunc *> &Units;
  Arch TargetArch;
  std::set<va_t> *Merged;
  std::unique_ptr<HandlerProjection> Projection;
  UnwindExits Exits;
  std::set<va_t> UnwindTargets;
  /// By such a target: the statements that set what the exception runtime
  /// brings there, which the jump of a clause runs first.
  std::map<va_t, std::vector<HighStmt>> Resumes;
  bool Prepared = false;
  FuncletNames Names;
  /// The addresses of the function's statements and what else has a label.
  std::set<va_t> Labels;
  /// What says which jump left a try (routeExits), and the codes it took.
  std::optional<MedVar> ExitFlag;
  uint64_t ExitCodes = 0;

  void prepare() {
    if (Prepared)
      return;
    Names = firstFreeNames(Parent.Body);
    Projection->prepare(Names);
    Prepared = true;
  }

  /// Cuts the runs that set what the exception runtime brings out of \p List
  /// and the lists its statements hold: a loop that takes the rest of the
  /// function takes them with it.  One that is no longer whole stays, and the
  /// calls that need it keep their runtime form.
  void takeResumes(std::vector<HighStmt> &List) {
    for (size_t Begin = 0; Begin < List.size(); ++Begin) {
      HighStmt &First = List[Begin];
      takeResumes(First.Body);
      takeResumes(First.ElseBody);
      for (SwitchCase &Case : First.Cases)
        takeResumes(Case.Body);
      takeResumes(First.DefaultBody);
      for (std::vector<HighStmt> &Clause : First.EHClauseBodies)
        takeResumes(Clause);
      const va_t Entry = First.Addr;
      if (!Parent.SEHHandlerUnwindTargets.count(sehResumeEntry(Entry)))
        continue;
      // They may use names of their own.
      prepare();
      std::vector<HighStmt> Run;
      size_t End = Begin;
      bool Whole = false;
      for (; !Whole && End < List.size() && List[End].Addr == Entry; ++End) {
        const HighStmt &S = List[End];
        if (S.Kind == StmtKind::Assign)
          Run.push_back(cloneStmt(S));
        else if (S.Kind == StmtKind::Goto && S.GotoTarget == InvalidVA)
          Whole = true;
        else if (S.Kind != StmtKind::Nop &&
                 (S.Kind != StmtKind::Block || !S.Body.empty()))
          break;
      }
      if (!Whole)
        continue;
      Resumes.emplace(sehResumeEntry(Entry), std::move(Run));
      List.erase(List.begin() + static_cast<ptrdiff_t>(Begin),
                 List.begin() + static_cast<ptrdiff_t>(End));
      --Begin;
    }
  }

  /// Has each jump of the handler's body \p List to a block the runtime
  /// resumes the parent at set what the runtime brings there.
  void bringResumes(std::vector<HighStmt> &List) {
    for (size_t I = 0; I < List.size(); ++I) {
      HighStmt &S = List[I];
      bringResumes(S.Body);
      bringResumes(S.ElseBody);
      for (SwitchCase &Case : S.Cases)
        bringResumes(Case.Body);
      bringResumes(S.DefaultBody);
      for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
        bringResumes(Clause);
      const auto Found = Resumes.find(S.GotoTarget);
      if (S.Kind != StmtKind::Goto || !S.AbnormalExit || Found == Resumes.end())
        continue;
      std::vector<HighStmt> Run = cloneStmts(Found->second);
      for (HighStmt &Brought : Run)
        Brought.Addr = S.Addr;
      List.insert(List.begin() + static_cast<ptrdiff_t>(I),
                  std::make_move_iterator(Run.begin()),
                  std::make_move_iterator(Run.end()));
      I += Run.size();
    }
  }

  /// \p Handler's body spelled in the parent (HandlerProjection::project).
  std::optional<std::vector<HighStmt>> projectHandler(const HighFunc &Handler,
                                                      const ExprPtr &Flag,
                                                      FuncletNames &Into) {
    std::optional<std::vector<HighStmt>> Body =
        Projection->project(Handler, UnwindTargets, Flag, Into);
    if (Body)
      bringResumes(*Body);
    return Body;
  }

  /// The `__except` clauses whose filter is a callback the unit holds, and
  /// that callback's body spelled in the parent.
  struct PendingFilter {
    HighEHClause *Clause = nullptr;
    std::vector<HighStmt> Body;
  };

  void collectFilters(std::vector<HighStmt> &List,
                      std::vector<PendingFilter> &Pending) {
    for (HighStmt &S : List) {
      if (S.Kind == StmtKind::SEHTry && S.EHIsReducible &&
          S.EHClauses.size() == 1 &&
          S.EHClauses.front().Kind == HighEHClauseKind::SEHExcept &&
          !S.EHClauses.front().FilterValue)
        if (std::optional<std::vector<HighStmt>> Body =
                projectFilter(S.EHClauses.front()))
          Pending.push_back({&S.EHClauses.front(), std::move(*Body)});
      collectFilters(S.Body, Pending);
      collectFilters(S.ElseBody, Pending);
      for (SwitchCase &Case : S.Cases)
        collectFilters(Case.Body, Pending);
      collectFilters(S.DefaultBody, Pending);
      for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
        collectFilters(Clause, Pending);
    }
  }

  /// \p Clause's filter callback spelled in the parent: its body, with the
  /// exception pointers GetExceptionInformation().  Nullopt when the unit does
  /// not hold it or it does not move.
  std::optional<std::vector<HighStmt>> projectFilter(HighEHClause &Clause) {
    const auto Found = Filters.find(Clause.FilterOrActionVA);
    if (Found == Filters.end() || !Found->second || Found->second == &Parent)
      return std::nullopt;
    const HighFunc &Filter = *Found->second;
    if (Filter.ExceptionMetadata &&
        (Filter.ExceptionMetadata->Cxx || Filter.ExceptionMetadata->Itanium ||
         Filter.ExceptionMetadata->Registration ||
         (Filter.ExceptionMetadata->SEH &&
          !Filter.ExceptionMetadata->SEH->Scopes.empty())))
      return std::nullopt;
    prepare();
    // What a body takes of the names is gone once it folds: the expression
    // holds the parent's own.
    FuncletNames FilterNames = Names;
    std::optional<std::vector<HighStmt>> Body = Projection->projectFilter(
        Filter,
        seh_filter::callOfRuntime(seh_filter::kExceptionInformation, nullptr),
        FilterNames);
    if (!Body)
      return std::nullopt;
    // <excpt.h> declares the exception pointers a pointer, whatever word the
    // callback read its argument as.
    mapExprs(*Body, [](ExprPtr E) -> ExprPtr {
      if (seh_filter::callsNamed(E.get(), seh_filter::kExceptionInformation))
        E->Type = NdType::makePtr();
      return E;
    });
    return Body;
  }

  /// Each `__except` expression from its filter callback, folded from the
  /// callback's body spelled in the parent, which C evaluates where the
  /// dispatcher calls the callback.  A write to the parent's frame goes only
  /// where nothing else can read it: no statement of the parent, no other
  /// filter, and no handler that still runs out of line touches those bytes,
  /// and no address of the frame leaves for anywhere else, as with the
  /// temporaries a compiler keeps for a filter in its parent's frame.  An
  /// address kept in a word nothing reads goes nowhere: MSVC saves its frame
  /// for `_local_unwind`, whose call a `__finally`'s jump out replaced.  A
  /// callback keeps its call when one expression cannot say what it does, or
  /// its expression would read what C cannot give it (spelledInParent).
  void foldFilterLists(std::vector<HighStmt> &Body) {
    std::vector<PendingFilter> Pending;
    collectFilters(Body, Pending);
    if (Pending.empty())
      return;
    const bool Framed = Parent.FrameSize > 0 || Parent.FrameHeadroom > 0;
    const bool Knowable = Framed && !runsHandlerOutOfLine(Body);
    size_t Budget = limits::ir::kSEHFilterFrameScanWork;
    FrameTouches Own;
    Own.Lost = !Framed;
    std::vector<FrameTouches> Touches(Pending.size());
    std::map<VarKey, int64_t> Aliases;
    if (Framed) {
      std::set<const HighStmt *> Definitions;
      Aliases = frameAliases(Body, TargetArch, Definitions);
      Own = frameTouches(Body, TargetArch, Aliases, Definitions, Budget);
      for (size_t I = 0; I < Pending.size(); ++I)
        Touches[I] =
            frameTouches(Pending[I].Body, TargetArch, Aliases, {}, Budget);
    }
    const auto KeptLeaves = [&](const FrameTouches &Keeper) {
      return llvm::any_of(Keeper.KeptAddresses, [&](const auto &K) {
        return Own.reads(K.Word, K.Size) ||
               llvm::any_of(Touches, [&](const FrameTouches &T) {
                 return T.reads(K.Word, K.Size);
               });
      });
    };
    const bool Leaves = KeptLeaves(Own) || llvm::any_of(Touches, KeptLeaves);
    for (size_t I = 0; I < Pending.size(); ++I) {
      seh_filter::FilterFrame Frame;
      Frame.TargetArch = TargetArch;
      Frame.IsPrivate = [&](int64_t Word, const HighExpr &Written) {
        if (!Knowable || Leaves || Own.escapes() || Touches[I].escapes())
          return false;
        const uint64_t Size = Written.Type && Written.Type->Size
                                  ? Written.Type->Size
                                  : getTargetRegInfo(TargetArch).PointerSize;
        if (Own.overlaps(Word, Size))
          return false;
        for (size_t J = 0; J < Pending.size(); ++J)
          if (J != I && Touches[J].overlaps(Word, Size))
            return false;
        return true;
      };
      ExprPtr Value = seh_filter::foldFilterBody(Pending[I].Body, Frame);
      if (!Value)
        continue;
      Value = dispositionOf(std::move(Value));
      if (!spelledInParent(Value, Own, Aliases, Budget))
        continue;
      Pending[I].Clause->FilterValue = std::move(Value);
      if (Merged)
        Merged->insert(Pending[I].Clause->FilterOrActionVA);
    }
  }

  /// Whether the writer prints \p Value as C that evaluates as the callback
  /// did: an integer, reading no value of a call of a unit function that
  /// returns none, and reaching the frame only as the parent's own code does
  /// (\p Own, whose direct accesses witness each word even where the rest of
  /// its frame is lost), each word it reads one the parent's statements read
  /// at that width, and each address it takes one the parent takes.  A word it
  /// only writes the writer names as it names the parent's.  A word the
  /// parent only writes, as an argument a compiler spills for its callbacks
  /// while the parent's code reads the register, may print as nothing the C
  /// program writes.
  bool spelledInParent(const ExprPtr &Value, const FrameTouches &Own,
                       const std::map<VarKey, int64_t> &Aliases,
                       size_t &Budget) const {
    if (Value->Type && Value->Type->Kind != NdTypeKind::Int)
      return false;
    if (readsNothingReturned(Value))
      return false;
    HighStmt Holder;
    Holder.Kind = StmtKind::ExprStmt;
    Holder.Val = Value;
    const FrameTouches Used =
        frameTouches({Holder}, TargetArch, Aliases, {}, Budget);
    if (Used.Lost)
      return false;
    for (const auto &Read : Used.Reads)
      if (!llvm::is_contained(Own.Reads, Read))
        return false;
    for (const int64_t At : Used.Addresses)
      if (!Own.takes(At))
        return false;
    for (const auto &Kept : Used.KeptAddresses)
      if (!Own.takes(Kept.Address))
        return false;
    return true;
  }

  /// Whether C shows \p Func returning nothing, as the writer decides
  /// (analyzeVoidReturn): by its source type, its own type, or the contract
  /// MedIR settled for its callers.
  static bool returnsNothing(const HighFunc &Func) {
    if (Func.SourceTypeHint && Func.SourceTypeHint->ReturnType)
      return Func.SourceTypeHint->ReturnType->Kind == NdTypeKind::Void;
    return !Func.ReturnType || Func.ReturnType->Kind == NdTypeKind::Void ||
           Func.ReturnsNoValue;
  }

  /// Whether \p Value reads the value of a call of a function of the unit
  /// that returns nothing; the left side of a comma reads none.
  bool readsNothingReturned(const ExprPtr &Value) const {
    std::function<bool(const ExprPtr &, bool)> Reads = [&](const ExprPtr &E,
                                                           bool Read) -> bool {
      if (!E)
        return false;
      if (Read && E->Kind == ExprKind::Call && !E->IsIndirectCall &&
          E->CallAddr)
        if (const auto It = Units.find(E->CallAddr);
            It != Units.end() && It->second && returnsNothing(*It->second))
          return true;
      if (E->Kind == ExprKind::BinOp && E->Op == NdOp::NOP &&
          E->Operands.size() == 2)
        return Reads(E->Operands[0], false) || Reads(E->Operands[1], Read);
      return llvm::any_of(E->Operands, [&](const ExprPtr &Operand) {
        return Reads(Operand, true);
      });
    };
    return Reads(Value, true);
  }

  /// \p Value as the disposition the dispatcher reads, a 32-bit integer: a
  /// view widening it to the register says nothing more.
  static ExprPtr dispositionOf(ExprPtr Value) {
    if (Value->Kind == ExprKind::BinOp && Value->Op == NdOp::NOP &&
        Value->Operands.size() == 2) {
      auto Copy = std::make_shared<HighExpr>(*Value);
      Copy->Operands[1] = dispositionOf(Copy->Operands[1]);
      Copy->Type = Copy->Operands[1]->Type;
      return Copy;
    }
    if (Value->Kind == ExprKind::BinOp && Value->Op == NdOp::SELECT &&
        Value->Operands.size() == 3) {
      auto Copy = std::make_shared<HighExpr>(*Value);
      Copy->Operands[1] = dispositionOf(Copy->Operands[1]);
      Copy->Operands[2] = dispositionOf(Copy->Operands[2]);
      return Copy;
    }
    for (unsigned Depth = 0; Depth <= limits::kMaxIntegerViewUnwrapDepth;
         ++Depth) {
      const bool Widens =
          (Value->Kind == ExprKind::Cast || Value->Kind == ExprKind::BitCast ||
           (Value->Kind == ExprKind::UnaryOp &&
            (Value->Op == NdOp::INT_ZEXT || Value->Op == NdOp::INT_SEXT ||
             Value->Op == NdOp::CAST))) &&
          Value->Operands.size() == 1 && Value->Operands[0] && Value->Type &&
          Value->Type->Kind == NdTypeKind::Int && Value->Operands[0]->Type &&
          Value->Operands[0]->Type->Kind == NdTypeKind::Int &&
          Value->Operands[0]->Type->Size <= sizeof(int32_t) &&
          Value->Operands[0]->Type->Size <= Value->Type->Size;
      if (!Widens)
        break;
      Value = Value->Operands[0];
    }
    return Value;
  }

  /// Where a normal exit of List[\p I] goes on: past the tests of the exit
  /// code, none of which holds for it.
  std::set<va_t> landing(const std::vector<HighStmt> &List, size_t I,
                         const std::set<va_t> &Continuation) const {
    while (ExitFlag && I + 1 < List.size() &&
           testsExitCode(List[I + 1], *ExitFlag))
      ++I;
    return nextAddresses(List, I, Continuation);
  }

  void fillList(std::vector<HighStmt> &List,
                const std::set<va_t> &Continuation) {
    for (size_t I = 0; I < List.size(); ++I) {
      if (isEmptyFinallyRegion(List[I])) {
        mergeSplitFinallyRanges(List, I, Parent.Body, Continuation, Exits);
        Exits.rebuild();
        fillRegion(List, I, landing(List, I, Continuation));
      }
      const std::set<va_t> Next = landing(List, I, Continuation);
      HighStmt &S = List[I];
      std::set<va_t> BodyEnd = Next;
      if (S.Kind == StmtKind::DoWhile || S.Kind == StmtKind::For)
        BodyEnd.clear();
      else if (S.Kind == StmtKind::While) {
        BodyEnd.clear();
        if (S.LoopHeaderAddr)
          BodyEnd.insert(S.LoopHeaderAddr);
      }
      fillList(S.Body, BodyEnd);
      fillList(S.ElseBody, Next);
      for (SwitchCase &Case : S.Cases)
        fillList(Case.Body, Next);
      fillList(S.DefaultBody, Next);
      // A `__finally` clause holds a handler filled on its own.
      for (size_t K = 0; K < S.EHClauseBodies.size(); ++K)
        if (K < S.EHClauses.size() &&
            S.EHClauses[K].Kind == HighEHClauseKind::SEHExcept)
          fillList(S.EHClauseBodies[K], Next);
    }
  }

  void fillRegion(std::vector<HighStmt> &List, size_t I,
                  const std::set<va_t> &Continuation) {
    HighStmt &Stmt = List[I];
    HighEHClause &Clause = Stmt.EHClauses.front();
    const va_t FuncletVA = Clause.FilterOrActionVA;
    const auto Found = ByEntry.find(FuncletVA);
    if (Found == ByEntry.end() || !Found->second || Found->second == &Parent) {
      return;
    }
    const HighFunc &Handler = *Found->second;
    if (Handler.ExceptionMetadata &&
        (Handler.ExceptionMetadata->Cxx || Handler.ExceptionMetadata->Itanium ||
         Handler.ExceptionMetadata->Registration)) {
      return;
    }
    prepare();

    // What runs while unwinding, with the flag set.
    FuncletNames AbnormalNames = Names;
    std::optional<std::vector<HighStmt>> Abnormal = projectHandler(
        Handler, HighExpr::makeConst(1, 4, ConstantAddressProvenance::Scalar),
        AbnormalNames);
    if (!Abnormal) {
      return;
    }
    // A handler with nothing to do while unwinding leaves C's clause empty:
    // no exit of the try can tell it from an out-of-line one.
    if (Abnormal->empty()) {
      Clause.FinallyKind = HighEHClause::FinallyBody::AbnormalWork;
      if (Merged)
        Merged->insert(FuncletVA);
      const std::set<const HighStmt *> Ran = Exits.runInClause(Stmt, FuncletVA);
      std::vector<HighStmt *> Late;
      walkStmts(Stmt.Body, [&](HighStmt &S) {
        if (Ran.count(&S) && returnsWhatHandlersMaySet(S))
          Late.push_back(&S);
      });
      routeExits(List, I, Continuation, Late);
      return;
    }
    // The protected body's normal exits fall through to what follows it, the
    // inline normal-path copy; only a local unwind leaves it as a jump, which
    // now runs the handler as the clause.
    dropFallthroughExits(Stmt, Continuation, gotoTargets(Parent.Body), Exits);
    restoreFallingUnwindJumps(Stmt, Continuation, Exits);
    Exits.rebuild();
    ProtectedExits Leaving =
        scanProtectedExits(Stmt, Continuation, [&](const HighStmt &Jump) {
          return Exits.runsInClause(Jump, FuncletVA);
        });
    if (Leaving.UnstructuredRegion) {
      return;
    }
    for (HighStmt *Exit : Leaving.ToContinuation)
      Exit->LeavesTry = true;
    const bool Routing = !Leaving.Stranded.empty();

    // Prove the statements after the `__try` are the inline normal-path copy,
    // the body with its flag folded false, and if so run the whole finally in
    // the clause (`__finally { *Counter += 1; }`).  Otherwise that copy stays
    // and the clause holds what runs while unwinding, so the finally never
    // runs twice (`__finally { if (AbnormalTermination()) *Counter = 99; }`).
    std::optional<size_t> CopyLength;
    std::optional<std::vector<HighStmt>> Whole;
    FuncletNames WholeNames = Names;
    if (!Routing && !endsInTermination(*Abnormal)) {
      FuncletNames NormalNames = Names;
      std::optional<std::vector<HighStmt>> Normal = projectHandler(
          Handler, HighExpr::makeConst(0, 4, ConstantAddressProvenance::Scalar),
          NormalNames);
      if (Normal)
        CopyLength =
            inlineCopyLength(List, I, *Normal, gotoTargets(Parent.Body));
      if (CopyLength)
        Whole = projectHandler(Handler, makeAbnormalTermination(), WholeNames);
    }

    // A later attach takes fresh names past the ones this one takes.
    const std::set<const HighStmt *> Ran = Exits.runInClause(Stmt, FuncletVA);
    if (Whole) {
      relabelHandlerCopy(*Whole, Labels);
      Stmt.EHClauseBodies.front() = std::move(*Whole);
      Clause.FinallyKind = HighEHClause::FinallyBody::WholeBody;
      List.erase(List.begin() + I + 1, List.begin() + I + 1 + *CopyLength);
      Names = WholeNames;
    } else {
      relabelHandlerCopy(*Abnormal, Labels);
      Stmt.EHClauseBodies.front().push_back(
          guardAbnormalWork(std::move(*Abnormal)));
      Clause.FinallyKind = HighEHClause::FinallyBody::AbnormalWork;
      Names = AbnormalNames;
    }
    if (Merged)
      Merged->insert(FuncletVA);
    // Taking the handler's calls out moved the statements after them.
    routeExits(List, I, Continuation,
               scanProtectedExits(Stmt, Continuation, [&](const HighStmt &S) {
                 return Ran.count(&S) && !returnsWhatHandlersMaySet(S);
               }).Stranded);
  }

  /// Whether \p S is a `return` that reads its value where a handler that runs
  /// before it may have written.
  static bool returnsWhatHandlersMaySet(const HighStmt &S) {
    return S.Kind == StmtKind::Return && S.RetVal && !readsNothing(S.RetVal);
  }

  /// C runs a filled clause for a jump out of its `__try`, and reads it as an
  /// abnormal termination, where the machine leaves without running the
  /// handler: each such jump says where it goes, leaves the try normally, and
  /// is made after it.  So is a `return` for which the clause runs, but whose
  /// value the machine reads after that.
  void routeExits(std::vector<HighStmt> &List, size_t I,
                  const std::set<va_t> &Continuation,
                  const std::vector<HighStmt *> &Stranded) {
    if (Stranded.empty())
      return Exits.rebuild();
    if (!ExitFlag)
      ExitFlag = takeExitFlag(Names, TargetArch);
    const auto TakeLanding = [&](va_t Addr) {
      const va_t Label = takeLabel(Labels, Addr);
      Exits.land(Label);
      return Label;
    };
    // The jumps, in order, each to be made after the try unless it lands where
    // the try falls through anyway.  Those that go to one place share a code
    // when the same nested clauses run for them: a nested `__try` that one of
    // them leaves normally and the other does not has to tell them apart.
    std::map<const HighStmt *, ExitRouter::Route> Routes;
    std::map<std::tuple<StmtKind, va_t, bool, std::vector<va_t>, uint64_t>,
             uint64_t>
        Places;
    std::map<std::tuple<StmtKind, va_t, bool>, size_t> Tests;
    std::vector<HighStmt> Made;
    va_t Landing = 0;
    for (HighStmt *Exit : Stranded) {
      ExitRouter::Route Jump;
      Jump.Handlers = Exits.handlersRun(*Exit);
      HighStmt After = cloneStmt(*Exit);
      if (Exit->Kind == StmtKind::Return) {
        Jump.Code = ++ExitCodes;
        const bool ReadsLate = returnsWhatHandlersMaySet(*Exit);
        if (ReadsLate && Exit->AbnormalExit) {
          // The outermost clause that runs for it is this one's: it goes on
          // from here as any `return` does.
          if (!Landing)
            Landing = TakeLanding(List[I].Addr);
          Jump.Landing = Landing;
          After.AbnormalExit = false;
        } else if (ReadsLate && Exit->RetVal->Type) {
          const TypeRef Type = Exit->RetVal->Type;
          const MedVar Kept = takeFreeLocal(Names, TargetArch, Type->Size);
          HighStmt &Keep = Jump.Value.emplace();
          Keep.Kind = StmtKind::Assign;
          Keep.Addr = Exit->Addr;
          Keep.Dst = HighExpr::makeVar(Kept, Type);
          Keep.Val = std::move(After.RetVal);
          After.RetVal = HighExpr::makeVar(Kept, Type);
        }
      } else {
        // A jump to where another try's exits land follows its code.
        const bool Goes = Exit->Kind == StmtKind::Goto;
        const va_t Target = Goes ? Exit->GotoTarget : 0;
        Jump.IsSet = Goes && Exits.isLanding(Target);
        const uint64_t Set = Jump.IsSet ? (Exit - 1)->Val->ConstVal : 0;
        const auto [Place, New] = Places.try_emplace(
            {Exit->Kind, Target, Exit->AbnormalExit, Jump.Handlers, Set},
            Set ? Set : ExitCodes + 1);
        Jump.Code = Place->second;
        ExitCodes = std::max(ExitCodes, Jump.Code);
        bool Tested =
            !New || (Goes && !Exit->AbnormalExit && Continuation.count(Target));
        if (!Tested) {
          const auto [Test, First] = Tests.try_emplace(
              {Exit->Kind, Target, Exit->AbnormalExit}, Made.size());
          Tested = !First;
          if (Tested)
            addExitCode(Made[Test->second], *ExitFlag, Jump.Code);
        }
        if (Tested) {
          Routes.emplace(Exit, std::move(Jump));
          continue;
        }
      }
      Made.push_back(ifExitCode(*ExitFlag, Jump.Code, std::move(After)));
      Routes.emplace(Exit, std::move(Jump));
    }
    if (Landing)
      Made.front().Addr = Landing;
    const va_t Resume = Continuation.empty() ? 0 : *Continuation.begin();
    ExitRouter(Routes, *ExitFlag, Resume, TakeLanding).run(List[I].Body);
    List.insert(List.begin() + static_cast<ptrdiff_t>(I) + 1,
                std::make_move_iterator(Made.begin()),
                std::make_move_iterator(Made.end()));
    // The try starts with no code: one an earlier run of it set is still there
    // when a loop comes back.
    List.insert(List.begin() + static_cast<ptrdiff_t>(I),
                setExitCode(*ExitFlag, 0, List[I].Addr));
    Exits.rebuild();
  }
};

} // namespace

} // namespace seh_finally

void attachSEHFinallyBodies(std::vector<HighFunc> &Funcs, Arch TargetArch,
                            std::set<va_t> *Merged) {
  using namespace seh_finally;
  if (TargetArch != Arch::X64 && TargetArch != Arch::ARM &&
      TargetArch != Arch::AArch64)
    return;
  // Index just the callbacks some function's scope table names, so a unit
  // without one pays nothing.
  std::map<va_t, HighFunc *> ByEntry;
  std::map<va_t, HighFunc *> Filters;
  auto OutOfLine = [](const HighFunc &Func, const SEHScopeRecord &S) {
    return S.FilterOrFinallyVA &&
           !Func.ExceptionMetadata->ownsCode(S.FilterOrFinallyVA);
  };
  auto OutOfLineFinally = [&](const HighFunc &Func, const SEHScopeRecord &S) {
    return S.Kind == SEHScopeKind::Finally && OutOfLine(Func, S);
  };
  for (const HighFunc &Func : Funcs)
    if (Func.ExceptionMetadata && Func.ExceptionMetadata->SEH)
      for (const SEHScopeRecord &Scope : Func.ExceptionMetadata->SEH->Scopes)
        if (OutOfLineFinally(Func, Scope))
          ByEntry.emplace(Scope.FilterOrFinallyVA, nullptr);
        else if (Scope.Kind == SEHScopeKind::Filter && OutOfLine(Func, Scope))
          Filters.emplace(Scope.FilterOrFinallyVA, nullptr);
  if (ByEntry.empty() && Filters.empty())
    return;
  std::map<va_t, const HighFunc *> Units;
  for (HighFunc &Func : Funcs) {
    if (auto It = ByEntry.find(Func.Entry); It != ByEntry.end() && !It->second)
      It->second = &Func;
    if (auto It = Filters.find(Func.Entry); It != Filters.end() && !It->second)
      It->second = &Func;
    if (!Filters.empty())
      Units.emplace(Func.Entry, &Func);
  }

  // A handler's own `__finally` clauses fill before a parent takes its body,
  // whichever order the unit holds them in.
  std::set<const HighFunc *> Visited;
  std::function<void(HighFunc &)> Fill = [&](HighFunc &Func) {
    if (!Visited.insert(&Func).second || !Func.ExceptionMetadata ||
        !Func.ExceptionMetadata->SEH)
      return;
    for (const SEHScopeRecord &Scope : Func.ExceptionMetadata->SEH->Scopes)
      if (OutOfLineFinally(Func, Scope))
        if (const auto It = ByEntry.find(Scope.FilterOrFinallyVA);
            It != ByEntry.end() && It->second)
          Fill(*It->second);
    ParentFill(Func, ByEntry, Filters, Units, TargetArch, Merged,
               TargetArch == Arch::X64 ? makeX64Projection(Func)
                                       : makeARMProjection(Func, TargetArch))
        .run();
  };
  for (HighFunc &Func : Funcs)
    Fill(Func);
}

void spellSEHCallbackFrames(std::vector<HighFunc> &Funcs, Arch TargetArch) {
  if (TargetArch != Arch::AArch64)
    return;
  // The one function whose scope table names each out-of-line callback, or
  // null where several do.
  std::map<va_t, const HighFunc *> Parents;
  for (const HighFunc &Func : Funcs)
    if (Func.ExceptionMetadata && Func.ExceptionMetadata->SEH)
      for (const SEHScopeRecord &Scope : Func.ExceptionMetadata->SEH->Scopes)
        if ((Scope.Kind == SEHScopeKind::Finally ||
             Scope.Kind == SEHScopeKind::Filter) &&
            Scope.FilterOrFinallyVA &&
            !Func.ExceptionMetadata->ownsCode(Scope.FilterOrFinallyVA))
          if (const auto [It, New] =
                  Parents.try_emplace(Scope.FilterOrFinallyVA, &Func);
              !New && It->second != &Func)
            It->second = nullptr;
  if (Parents.empty())
    return;
  // A callback a function calls, or whose address it takes, keeps the
  // arguments that function gives it.
  std::set<va_t> Referenced;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E)
      return;
    if (E->Kind == ExprKind::Call && Parents.count(E->CallAddr))
      Referenced.insert(E->CallAddr);
    if (E->Kind == ExprKind::Const) {
      if (Parents.count(E->ConstVal))
        Referenced.insert(E->ConstVal);
      if (Parents.count(E->AddressOwnerVA))
        Referenced.insert(E->AddressOwnerVA);
    }
    E->forEachChildExpr(Visit);
  };
  for (const HighFunc &Func : Funcs)
    walkStmts(Func.Body, [&](const HighStmt &S) {
      forEachExpr(S, Visit);
      for (const HighEHClause &Clause : S.EHClauses)
        Visit(Clause.FilterValue);
    });
  for (HighFunc &Func : Funcs)
    if (const auto It = Parents.find(Func.Entry);
        It != Parents.end() && It->second && It->second != &Func &&
        !Referenced.count(Func.Entry))
      seh_finally::spellAArch64CallbackFrame(Func, *It->second);
}

} // namespace neverd
