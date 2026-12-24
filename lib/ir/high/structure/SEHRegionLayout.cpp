//===- SEHRegionLayout.cpp - Table SEH regions as one C block -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SEHRegionLayout.h"

#include "HighCFSimplifyDetail.h"
#include "SEHFinallyBodiesDetail.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {

bool hasAddress(const HighStmt &S) { return S.Addr && S.Addr != InvalidVA; }

/// How often a statement of another address comes before one of each address,
/// in the order the statements print.  A label goes to the first of them, so
/// an address that starts once names one place.
std::map<va_t, unsigned> addressStarts(const std::vector<HighStmt> &Body) {
  std::map<va_t, unsigned> Starts;
  va_t Last = 0;
  walkStmts(Body, [&](const HighStmt &S) {
    if (hasAddress(S) && S.Addr != Last)
      ++Starts[Last = S.Addr];
  });
  return Starts;
}

/// The jump out of \p S an `__except` clause without a body is: to its
/// handler, still a block of the function.
std::optional<size_t> unfilledExcept(const HighStmt &S, size_t From) {
  if (S.Kind == StmtKind::SEHTry)
    for (size_t I = From; I < S.EHClauses.size(); ++I)
      if (S.EHClauses[I].Kind == HighEHClauseKind::SEHExcept &&
          (I >= S.EHClauseBodies.size() || S.EHClauseBodies[I].empty()))
        return I;
  return std::nullopt;
}

HighStmt jumpTo(va_t Target, va_t From) {
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.Addr = From;
  Jump.GotoTarget = Target;
  return Jump;
}

/// The jumps into a region that arrive past its start, at one of \p Labels.
class LateEntries {
public:
  LateEntries(std::set<va_t> Labels, va_t Entry, const MedVar &Selector)
      : Entry(Entry), Selector(Selector), Labels(std::move(Labels)) {}

  void redirect(std::vector<HighStmt> &Stmts) {
    for (size_t I = 0; I < Stmts.size(); ++I) {
      HighStmt &S = Stmts[I];
      redirect(S.Body);
      redirect(S.ElseBody);
      for (SwitchCase &Case : S.Cases)
        redirect(Case.Body);
      redirect(S.DefaultBody);
      for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
        redirect(Clause);
      for (std::optional<size_t> C = unfilledExcept(S, 0); C;
           C = unfilledExcept(S, *C + 1)) {
        const va_t Handler = S.EHClauses[*C].HandlerVA;
        if (!Labels.count(Handler))
          continue;
        S.EHClauseBodies.resize(S.EHClauses.size());
        S.EHClauseBodies[*C] = {select(Handler, S.Addr), jumpTo(Entry, S.Addr)};
      }
      if (S.Kind != StmtKind::Goto || !Labels.count(S.GotoTarget))
        continue;
      HighStmt Select = select(S.GotoTarget, S.Addr);
      S.GotoTarget = Entry;
      Stmts.insert(Stmts.begin() + static_cast<ptrdiff_t>(I),
                   std::move(Select));
      ++I;
    }
  }

  /// The region's first statements: on to where a redirected jump goes.
  std::vector<HighStmt> dispatch() const {
    std::vector<HighStmt> Out;
    for (const auto &[Target, Code] : Codes) {
      HighStmt Branch =
          seh_finally::ifExitCode(Selector, Code, jumpTo(Target, Entry));
      Branch.Body.insert(Branch.Body.begin(),
                         seh_finally::setExitCode(Selector, 0, Entry));
      Out.push_back(std::move(Branch));
    }
    return Out;
  }

private:
  HighStmt select(va_t Target, va_t From) {
    const uint64_t Next = Codes.size() + 1;
    return seh_finally::setExitCode(
        Selector, Codes.try_emplace(Target, Next).first->second, From);
  }

  va_t Entry;
  const MedVar &Selector;
  std::set<va_t> Labels;
  std::map<va_t, uint64_t> Codes;
};

/// Where the labels and the jumps of a body stand: in the protected code of
/// which SEH tries.
class TryPlaces {
public:
  /// The tries around a statement, outermost first, by their number in the
  /// order they print.
  using Around = std::vector<size_t>;

  explicit TryPlaces(const std::vector<HighStmt> &Body) { visit(Body, {}); }

  /// The first try that a jump enters past its start, and how many jumps enter
  /// one so.
  std::pair<std::optional<size_t>, size_t> lateEntered() const {
    std::optional<size_t> First;
    size_t Count = 0;
    for (const auto &[Target, From] : Jumps) {
      const auto Label = Labels.find(Target);
      if (Label == Labels.end())
        continue;
      for (const size_t Try : Label->second)
        if (!llvm::is_contained(From, Try)) {
          First = std::min(First.value_or(Try), Try);
          ++Count;
          break;
        }
    }
    return {First, Count};
  }

  /// The labels in the protected code of try \p Try.
  std::set<va_t> labelsIn(size_t Try) const {
    std::set<va_t> Inside;
    for (const auto &[Address, Place] : Labels)
      if (llvm::is_contained(Place, Try))
        Inside.insert(Address);
    return Inside;
  }

  /// Whether a jump to its own address reaches try \p Try and nothing before.
  bool startsAtItsAddress(size_t Try) const { return Named[Try]; }

private:
  // A label prints at the first statement of its address.
  bool label(va_t Address, const Around &Place) {
    return Address && Address != InvalidVA &&
           Labels.try_emplace(Address, Place).second;
  }

  void visit(const std::vector<HighStmt> &Stmts, const Around &Place) {
    for (const HighStmt &S : Stmts) {
      const bool First = label(S.Addr, Place);
      if (S.LoopHeaderAddr)
        label(S.LoopHeaderAddr, Place);
      forEachJumpOf(S, [&](va_t Target) { Jumps.emplace_back(Target, Place); });
      Around Inner = Place;
      if (S.Kind == StmtKind::SEHTry) {
        Inner.push_back(Named.size());
        Named.push_back(First);
      }
      visit(S.Body, Inner);
      visit(S.ElseBody, Place);
      for (const SwitchCase &Case : S.Cases)
        visit(Case.Body, Place);
      visit(S.DefaultBody, Place);
      for (const std::vector<HighStmt> &Clause : S.EHClauseBodies)
        visit(Clause, Place);
    }
  }

  std::map<va_t, Around> Labels;
  std::vector<std::pair<va_t, Around>> Jumps;
  std::vector<bool> Named;
};

/// SEH try number \p Index of \p Body, in the order they print.
HighStmt &tryAt(std::vector<HighStmt> &Body, size_t Index) {
  HighStmt *Found = nullptr;
  walkStmts(Body, [&](HighStmt &S) {
    if (S.Kind == StmtKind::SEHTry && !Found && Index-- == 0)
      Found = &S;
  });
  return *Found;
}

} // namespace

void forEachJumpOf(const HighStmt &S, llvm::function_ref<void(va_t)> Visit) {
  if (S.Kind == StmtKind::Goto)
    Visit(S.GotoTarget);
  for (std::optional<size_t> C = unfilledExcept(S, 0); C;
       C = unfilledExcept(S, *C + 1))
    Visit(S.EHClauses[*C].HandlerVA);
}

bool gatherGuardedRuns(std::vector<HighStmt> &Body,
                       llvm::function_ref<bool(const HighStmt &)> Guarded) {
  // The body as pieces, a guarded one first or second, each in one place.  A
  // statement without an address belongs with the one before it.
  struct Piece {
    size_t Begin, End;
    bool Guarded;
  };
  std::vector<Piece> Pieces;
  for (size_t I = 0; I < Body.size(); ++I) {
    const bool Inside = hasAddress(Body[I])
                            ? Guarded(Body[I])
                            : !Pieces.empty() && Pieces.back().Guarded;
    if (Pieces.empty() || Pieces.back().Guarded != Inside)
      Pieces.push_back({I, I, Inside});
    ++Pieces.back().End;
  }
  std::vector<size_t> Order;
  size_t FirstRun = Pieces.size(), LastRun = 0;
  for (size_t I = 0; I < Pieces.size(); ++I)
    if (Pieces[I].Guarded) {
      FirstRun = std::min(FirstRun, I);
      LastRun = I;
    }
  if (FirstRun >= LastRun)
    return false;
  for (size_t I = 0; I < FirstRun; ++I)
    Order.push_back(I);
  for (const bool Inside : {true, false})
    for (size_t I = FirstRun; I <= LastRun; ++I)
      if (Pieces[I].Guarded == Inside)
        Order.push_back(I);
  for (size_t I = LastRun + 1; I < Pieces.size(); ++I)
    Order.push_back(I);

  // A piece that ran on into the next one jumps there where it no longer
  // stands before it.
  const std::map<va_t, unsigned> Starts = addressStarts(Body);
  std::vector<va_t> Falls(Pieces.size(), 0);
  for (size_t K = 0; K < Order.size(); ++K) {
    const size_t I = Order[K];
    const size_t Next = I + 1;
    if (Next == Pieces.size() ||
        (K + 1 < Order.size() && Order[K + 1] == Next) ||
        highStmtEndsItsBlock(Body[Pieces[I].End - 1]))
      continue;
    const HighStmt &Target = Body[Pieces[Next].Begin];
    const auto Found = Starts.find(Target.Addr);
    if (!hasAddress(Target) || Found == Starts.end() || Found->second != 1)
      return false;
    Falls[I] = Target.Addr;
  }
  std::vector<HighStmt> Gathered;
  Gathered.reserve(Body.size() + Pieces.size());
  for (const size_t I : Order) {
    Gathered.insert(Gathered.end(),
                    std::make_move_iterator(
                        Body.begin() + static_cast<ptrdiff_t>(Pieces[I].Begin)),
                    std::make_move_iterator(
                        Body.begin() + static_cast<ptrdiff_t>(Pieces[I].End)));
    if (Falls[I])
      Gathered.push_back(jumpTo(Falls[I], Gathered.back().Addr));
  }
  Body = std::move(Gathered);
  return true;
}

void enterRegionAtItsStart(std::vector<HighStmt> &Outside, size_t &RegionAt,
                           std::vector<HighStmt> &Region, va_t Entry,
                           const MedVar &Selector) {
  std::set<va_t> Labels;
  walkStmts(Region, [&](const HighStmt &S) {
    if (hasAddress(S) && S.Addr != Entry)
      Labels.insert(S.Addr);
  });
  LateEntries Entries(std::move(Labels), Entry, Selector);
  const auto At = Outside.begin() + static_cast<ptrdiff_t>(RegionAt);
  std::vector<HighStmt> After(std::make_move_iterator(At),
                              std::make_move_iterator(Outside.end()));
  Outside.erase(At, Outside.end());
  Entries.redirect(Outside);
  RegionAt = Outside.size();
  Entries.redirect(After);
  Outside.insert(Outside.end(), std::make_move_iterator(After.begin()),
                 std::make_move_iterator(After.end()));
  std::vector<HighStmt> Dispatch = Entries.dispatch();
  Region.insert(Region.begin(), std::make_move_iterator(Dispatch.begin()),
                std::make_move_iterator(Dispatch.end()));
}

size_t jumpsIntoTries(const std::vector<HighStmt> &Body) {
  return TryPlaces(Body).lateEntered().second;
}

void enterTriesAtTheirStart(std::vector<HighStmt> &Body,
                            llvm::function_ref<MedVar()> TakeSelector) {
  // A try prints before those in it, so every try around the first one a jump
  // enters late holds that jump too, and a jump to its start is one C has.
  // What its first statements go on to can enter only tries in it.
  while (true) {
    const TryPlaces Places(Body);
    const std::optional<size_t> Late = Places.lateEntered().first;
    if (!Late || !Places.startsAtItsAddress(*Late))
      return;
    const MedVar Selector = TakeSelector();
    HighStmt &Try = tryAt(Body, *Late);
    LateEntries Entries(Places.labelsIn(*Late), Try.Addr, Selector);
    std::vector<HighStmt> Region = std::move(Try.Body);
    Try.Body.clear();
    Entries.redirect(Body);
    std::vector<HighStmt> Dispatch = Entries.dispatch();
    Region.insert(Region.begin(), std::make_move_iterator(Dispatch.begin()),
                  std::make_move_iterator(Dispatch.end()));
    tryAt(Body, *Late).Body = std::move(Region);
  }
}

} // namespace neverd
