//===- SEHFrameTouches.cpp - What statements reach of a frame ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Trace stack addresses through HighIR statements and record which bytes
/// a callback can observe or change.
///
//===----------------------------------------------------------------------===//

#include "SEHFrameTouches.h"

#include "SEHFilterValues.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighExprEvaluation.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd::seh_finally {

namespace {

/// The variable a HighIR name prints as (HighCWriter::rawVarName): a renamed
/// name is its number's, whichever register or temporary it came from, kept
/// apart from every identity varKey gives.
VarKey printedVar(const MedVar &V) {
  return V.RenameTag >= 0 ? VarKey{std::numeric_limits<int>::min(), V.RenameTag}
                          : varKey(V);
}

} // namespace

std::optional<int64_t> entryDistance(const HighExpr *E, Arch TargetArch,
                                     const std::map<VarKey, int64_t> &Aliases) {
  return seh_filter::frameDistanceFrom(
      E, TargetArch, [&](const MedVar &V) -> std::optional<int64_t> {
        if (V.Kind == MedVar::Reg && !V.SSAVer && V.RenameTag < 0 &&
            V.RegOff == getTargetRegInfo(TargetArch).StackPointer)
          return 0;
        const auto It = Aliases.find(printedVar(V));
        return It == Aliases.end() ? std::nullopt
                                   : std::optional<int64_t>(It->second);
      });
}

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
        const auto At = S->Val && S->Dst->Var.Size == TRI.PointerSize
                            ? entryDistance(S->Val.get(), TargetArch, Aliases)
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

namespace {

/// Walks statements for what they touch (frameTouches).
class TouchWalk {
public:
  TouchWalk(Arch TargetArch, const std::map<VarKey, int64_t> &Aliases,
            const std::set<va_t> &Callbacks, size_t &Budget)
      : TargetArch(TargetArch), TRI(getTargetRegInfo(TargetArch)),
        Aliases(Aliases), Callbacks(Callbacks), Budget(Budget) {}

  void statement(const HighStmt &S) {
    // What a store writes, and an assignment to a place in memory.
    const ExprPtr *Written[] = {nullptr, nullptr};
    if (S.Kind == StmtKind::Store && S.StoreAddr) {
      Written[0] = &S.StoreAddr;
      Written[1] = &S.StoreVal;
      write(S.StoreAddr.get(), S.StoreVal.get(),
            S.StoreVal ? S.StoreVal->Type : S.StoreAddr->Type);
    } else if (S.Kind == StmtKind::Assign && S.Dst &&
               S.Dst->Kind == ExprKind::Load && S.Dst->Operands.size() == 1) {
      Written[0] = &S.Dst;
      Written[1] = &S.Val;
      write(S.Dst->Operands[0].get(), S.Val.get(), S.Dst->Type);
    }
    forEachExprAndFilter(S, [&](const ExprPtr &E) {
      if (&E != Written[0] && &E != Written[1])
        handOn(E.get());
    });
  }

  FrameTouches take() { return std::move(Touches); }

private:
  /// A frame address a value is, or, where \ref Moves says that values only
  /// the run knows are added to it, starts from.
  struct Place {
    int64_t At;
    bool Moves;
  };

  const Arch TargetArch;
  const TargetRegInfo &TRI;
  const std::map<VarKey, int64_t> &Aliases;
  const std::set<va_t> &Callbacks;
  size_t &Budget;
  FrameTouches Touches;

  std::optional<int64_t> fixed(const HighExpr *E) const {
    return entryDistance(E, TargetArch, Aliases);
  }

  uint64_t width(const TypeRef &Type) const {
    return Type && Type->Size ? Type->Size : TRI.PointerSize;
  }

  /// \p E goes where this does not follow it.
  void handOn(const HighExpr *E) {
    if (const auto At = value(E))
      Touches.Addresses.push_back(At->At);
  }

  void write(const HighExpr *Address, const HighExpr *Value,
             const TypeRef &Type) {
    const auto At = value(Address);
    if (At && !At->Moves) {
      const uint64_t Size = width(Type);
      Touches.Bytes.emplace_back(At->At, Size);
      Touches.Writes.emplace_back(At->At, Size);
      if (const auto Kept = fixed(Value)) {
        Touches.KeptAddresses.push_back({*Kept, At->At, Size});
        return;
      }
    } else if (At) {
      Touches.Addresses.push_back(At->At);
    }
    handOn(Value);
  }

  /// What \p E is of the frame, having noted what computing it touches.
  std::optional<Place> value(const HighExpr *E) {
    if (!E)
      return std::nullopt;
    if (!Budget) {
      Touches.Lost = true;
      return std::nullopt;
    }
    --Budget;
    if (const auto At = fixed(E))
      return Place{*At, /*Moves=*/false};
    if (const HighExpr *Viewed = seh_filter::peelViews(E); Viewed != E) {
      // A view that the fixed-address proof rejected may have dropped bits.
      if (value(Viewed))
        Touches.Lost = true;
      return std::nullopt;
    }
    if (E->Kind == ExprKind::Var) {
      Touches.Lost |=
          E->Var.Kind == MedVar::Reg && E->Var.RegOff == TRI.StackPointer;
      return std::nullopt;
    }
    if (E->Kind == ExprKind::Load && E->Operands.size() == 1) {
      if (const auto At = value(E->Operands[0].get())) {
        if (At->Moves) {
          Touches.Addresses.push_back(At->At);
        } else {
          Touches.Bytes.emplace_back(At->At, width(E->Type));
          Touches.Reads.emplace_back(At->At, width(E->Type));
        }
      }
      return std::nullopt;
    }
    // A filter value's write (seh_filter::foldFilterBody).
    if (E->Kind == ExprKind::Store && E->Operands.size() == 2) {
      write(E->Operands[0].get(), E->Operands[1].get(), E->Type);
      return std::nullopt;
    }
    if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2 &&
        (E->Op == NdOp::INT_ADD || E->Op == NdOp::INT_SUB))
      return sum(*E);
    const bool Known =
        E->Kind == ExprKind::Call && Callbacks.count(E->CallAddr);
    E->forEachChildExpr([&](const ExprPtr &Operand) {
      if (const auto At = value(Operand.get()); At && !Known)
        Touches.Addresses.push_back(At->At);
    });
    return std::nullopt;
  }

  /// A sum with one address in it starts from there, by its constants; what
  /// else it adds moves it.  The distance of two addresses is a number.
  std::optional<Place> sum(const HighExpr &E) {
    const HighExpr *Sides[] = {E.Operands[0].get(), E.Operands[1].get()};
    const std::optional<Place> At[] = {value(Sides[0]), value(Sides[1])};
    const bool Adds = E.Op == NdOp::INT_ADD;
    const size_t From = At[0] ? 0 : 1;
    if (!At[From] || At[1 - From] || (From && !Adds)) {
      for (const auto &Side : At)
        if (Side)
          Touches.Addresses.push_back(Side->At);
      return std::nullopt;
    }
    // A constant sum of a known base would have been fixed already.
    // Losing its width or overflowing its displacement loses the location.
    if (const HighExpr *Step = seh_filter::peelViews(Sides[1 - From]);
        Step && Step->Kind == ExprKind::Const) {
      Touches.Lost = true;
      return std::nullopt;
    }
    return Place{At[From]->At, /*Moves=*/true};
  }
};

} // namespace

FrameTouches frameTouches(const std::vector<HighStmt> &Stmts, Arch TargetArch,
                          const std::map<VarKey, int64_t> &Aliases,
                          const std::set<const HighStmt *> &Definitions,
                          size_t &Budget, const std::set<va_t> &Callbacks) {
  TouchWalk Walk(TargetArch, Aliases, Callbacks, Budget);
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (!Definitions.count(&S))
      Walk.statement(S);
  });
  return Walk.take();
}

} // namespace neverd::seh_finally
