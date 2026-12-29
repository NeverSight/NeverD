//===- SEHExitRouting.cpp - Ways out past a filled clause -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SEHExitRouting.h"

#include "HighCFSimplifyDetail.h"
#include "SEHFilterValues.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <tuple>
#include <utility>

namespace neverd::seh_finally {

namespace {

/// Has \p Test, which ifExitCode made, hold for \p Code too.
void addExitCode(HighStmt &Test, const MedVar &Flag, uint64_t Code) {
  Test.Cond = HighExpr::makeBinop(NdOp::BOOL_OR, std::move(Test.Cond),
                                  ifExitCode(Flag, Code, HighStmt()).Cond);
  Test.Cond->Type = NdType::makeInt(1);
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

/// Whether \p S clears \p Flag, as ExitRouting::route does before each `__try`
/// it routes the exits of.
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

/// Whether \p Clause, or a part of it that no `__finally` of its own holds,
/// asks how the `__try` was left.
bool asksHowItWasLeft(const std::vector<HighStmt> &Clause) {
  return llvm::any_of(Clause, [](const HighStmt &S) {
    bool Asks = false;
    forEachExpr(S, [&](const ExprPtr &E) {
      Asks |= seh_filter::callsNamed(E.get(), kAbnormalTermination);
    });
    Asks |= asksHowItWasLeft(S.Body) || asksHowItWasLeft(S.ElseBody) ||
            asksHowItWasLeft(S.DefaultBody);
    for (const SwitchCase &Case : S.Cases)
      Asks |= asksHowItWasLeft(Case.Body);
    for (size_t K = 0; K < S.EHClauseBodies.size(); ++K)
      Asks |= S.EHClauses[K].Kind != HighEHClauseKind::SEHFinally &&
              asksHowItWasLeft(S.EHClauseBodies[K]);
    return Asks;
  });
}

/// Leaves the `__try`s of one function normally, outermost first: a jump out of
/// several goes on from one to the next.
class NormalExits {
public:
  NormalExits(HighFunc &Func, Arch TargetArch)
      : Func(Func), Exits(Func), Routing(Names, Labels, Exits, TargetArch) {}

  void run() {
    bool Any = false;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      Any |= tellsWaysOutApart(S);
      if (S.Addr && S.Addr != InvalidVA)
        Labels.insert(S.Addr);
      if (S.Kind == StmtKind::While && S.LoopHeaderAddr)
        Labels.insert(S.LoopHeaderAddr);
    });
    if (!Any)
      return;
    Names = firstFreeNames(Func.Body);
    routeList(Func.Body, {});
    Routing.finish(Func.Body);
  }

private:
  HighFunc &Func;
  FuncletNames Names;
  /// The addresses of the function's statements and what else has a label.
  std::set<va_t> Labels;
  UnwindExits Exits;
  ExitRouting Routing;

  /// Where a normal exit of List[\p I] goes on: past the tests of the exit
  /// code, none of which holds for it.
  std::set<va_t> landing(const std::vector<HighStmt> &List, size_t I,
                         const std::set<va_t> &Continuation) const {
    while (I + 1 < List.size() && Routing.passesOn(List[I + 1]))
      ++I;
    return nextAddresses(List, I, Continuation);
  }

  void routeList(std::vector<HighStmt> &List,
                 const std::set<va_t> &Continuation) {
    for (size_t I = 0; I < List.size(); ++I) {
      if (tellsWaysOutApart(List[I])) {
        const size_t Before = List.size();
        routeTry(List, I, landing(List, I, Continuation));
        // One statement went before the try.
        if (List.size() != Before)
          ++I;
      }
      const std::set<va_t> Next = landing(List, I, Continuation);
      HighStmt &S = List[I];
      std::set<va_t> BodyEnd = Next;
      if (S.Kind == StmtKind::DoWhile || S.Kind == StmtKind::For) {
        BodyEnd.clear();
      } else if (S.Kind == StmtKind::While) {
        BodyEnd.clear();
        if (S.LoopHeaderAddr)
          BodyEnd.insert(S.LoopHeaderAddr);
      }
      routeList(S.Body, BodyEnd);
      routeList(S.ElseBody, Next);
      for (SwitchCase &Case : S.Cases)
        routeList(Case.Body, Next);
      routeList(S.DefaultBody, Next);
      for (size_t K = 0; K < S.EHClauseBodies.size(); ++K)
        routeList(S.EHClauseBodies[K],
                  S.EHClauses[K].Kind == HighEHClauseKind::SEHExcept
                      ? Next
                      : std::set<va_t>());
    }
  }

  void routeTry(std::vector<HighStmt> &List, size_t I,
                const std::set<va_t> &Continuation) {
    HighStmt &Try = List[I];
    dropFallthroughExits(Try, Continuation, gotoTargets(Func.Body), Exits);
    Exits.rebuild();
    const ProtectedExits Leaving = scanProtectedExits(
        Try, Continuation, [](const HighStmt &S) { return S.AbnormalExit; });
    for (HighStmt *Exit : Leaving.ToContinuation)
      Exit->LeavesTry = true;
    Routing.route(List, I, Continuation, Leaving.Stranded);
  }
};

} // namespace

bool tellsWaysOutApart(const HighStmt &Try) {
  if (Try.Kind != StmtKind::SEHTry || !Try.EHIsReducible ||
      Try.EHClauses.size() != 1 || Try.EHClauseBodies.size() != 1 ||
      Try.EHClauses.front().Kind != HighEHClauseKind::SEHFinally ||
      Try.EHClauseBodies.front().empty())
    return false;
  switch (Try.EHClauses.front().FinallyKind) {
  case HighEHClause::FinallyBody::AbnormalWork:
    return true;
  case HighEHClause::FinallyBody::WholeBody:
    return asksHowItWasLeft(Try.EHClauseBodies.front());
  default:
    return false;
  }
}

void routeNormalExits(HighFunc &Func, Arch TargetArch) {
  NormalExits(Func, TargetArch).run();
}

bool ExitRouting::returnsWhatHandlersMaySet(const HighStmt &S) {
  return S.Kind == StmtKind::Return && S.RetVal && !readsNothing(S.RetVal);
}

bool ExitRouting::passesOn(const HighStmt &S) const {
  return Flag && testsExitCode(S, *Flag);
}

void ExitRouting::finish(std::vector<HighStmt> &Body) const {
  if (!Flag)
    return;
  shortenExitTests(Body, *Flag, false);
  AbandonedExits(*Flag).run(Body, false);
}

void ExitRouting::route(std::vector<HighStmt> &List, size_t I,
                        const std::set<va_t> &Continuation,
                        const std::vector<HighStmt *> &Stranded) {
  if (Stranded.empty())
    return Exits.rebuild();
  if (!Flag)
    Flag = takeExitFlag(Names, TargetArch);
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
      Jump.Code = ++Codes;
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
          Set ? Set : Codes + 1);
      Jump.Code = Place->second;
      Codes = std::max(Codes, Jump.Code);
      bool Tested =
          !New || (Goes && !Exit->AbnormalExit && Continuation.count(Target));
      if (!Tested) {
        const auto [Test, First] = Tests.try_emplace(
            {Exit->Kind, Target, Exit->AbnormalExit}, Made.size());
        Tested = !First;
        if (Tested)
          addExitCode(Made[Test->second], *Flag, Jump.Code);
      }
      if (Tested) {
        Routes.emplace(Exit, std::move(Jump));
        continue;
      }
    }
    Made.push_back(ifExitCode(*Flag, Jump.Code, std::move(After)));
    Routes.emplace(Exit, std::move(Jump));
  }
  if (Landing)
    Made.front().Addr = Landing;
  const va_t Resume = Continuation.empty() ? 0 : *Continuation.begin();
  ExitRouter(Routes, *Flag, Resume, TakeLanding).run(List[I].Body);
  List.insert(List.begin() + static_cast<ptrdiff_t>(I) + 1,
              std::make_move_iterator(Made.begin()),
              std::make_move_iterator(Made.end()));
  // The try starts with no code: one an earlier run of it set is still there
  // when a loop comes back.
  List.insert(List.begin() + static_cast<ptrdiff_t>(I),
              setExitCode(*Flag, 0, List[I].Addr));
  Exits.rebuild();
}

} // namespace neverd::seh_finally
