//===- HighCSEH.cpp - Native Windows SEH annotation -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep native dispatch visible when its protected ranges are not reducible.
//===----------------------------------------------------------------------===//

#include "../../../../ir/high/pass/HighFlowGraph.h"
#include "../../../../ir/high/structure/HighCFSimplifyDetail.h"
#include "../../COFFSEHFaults.h"
#include "../../COFFSEHStates.h"
#include "../HighCWriter.h"

#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SparseBitVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"

#include <algorithm>
#include <functional>
#include <stdexcept>

namespace neverd {

namespace {

/// Whether \p Body is what attachSEHHandlerEntryCopies gives an except clause
/// whose handler ordinary flow also enters: the copies of the values the
/// runtime enters the handler with, then the jump to the handler.  Such a
/// clause moves no handler code out of its native position.
bool isSEHHandlerEntryBody(const HighEHClause &Clause,
                           const std::vector<HighStmt> &Body) {
  if (Clause.Kind != HighEHClauseKind::SEHExcept || !Clause.HandlerVA ||
      Body.empty())
    return false;
  const HighStmt &Jump = Body.back();
  if (Jump.Kind != StmtKind::Goto || Jump.GotoTarget != Clause.HandlerVA)
    return false;
  return std::all_of(Body.begin(), Body.end() - 1, [](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Dst && S.Val;
  });
}

/// Whether \p S prints as a `__try` with an `__except`. A region that is not
/// reducible prints none (writeSEHTry).
bool printsExcept(const HighStmt &S) {
  return S.Kind == StmtKind::SEHTry && S.EHIsReducible &&
         S.EHClauses.size() == 1 && S.EHClauseBodies.size() == 1 &&
         S.EHClauses.front().Kind == HighEHClauseKind::SEHExcept;
}

} // namespace

c_stub::FaultCare HighCWriter::careOverFaults(const HighFunc &Func) {
  using c_stub::FaultCare;
  using Names = llvm::SparseBitVector<>;
  HeldHandlers.clear();
  // A `__finally`'s statements and a filter are functions of their own in C.
  const auto RunsApart = [](const HighStmt &S, size_t Clause) {
    return S.Kind == StmtKind::SEHTry &&
           S.EHClauses[Clause].Kind == HighEHClauseKind::SEHFinally;
  };
  // A call the compiler keeps is a way to the handler of its own. One made
  // through an import's slot prints the routine's name as well.
  const auto Kept = [&](const HighExpr &Call) {
    return Call.IntrinsicId == Intrinsic::None &&
           !c_stub::isCompilerKnownRoutine(callIdentifier(Call));
  };
  const auto Quiet = [&](const HighExpr &Address, uint64_t, bool) {
    return frameDisplacement(Address).has_value();
  };
  // Whether an instruction of \p S itself may fault. A value that prints at
  // its uses is computed there.
  const auto Faults = [&](const HighStmt &S) {
    bool AtUses = false;
    if (S.Kind == StmtKind::Assign && S.Dst &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)) {
      const std::string Name = varName(S.Dst->Var);
      AtUses = ValueForward.count(Name) || FieldForward.count(Name);
    }
    return (AtUses || !stmtHiddenFromC(S)) && highStmtMayFault(S, Quiet, Kept);
  };
  const std::function<bool(const std::vector<HighStmt> &)> FaultsIn =
      [&](const std::vector<HighStmt> &List) {
        return llvm::any_of(List, [&](const HighStmt &S) {
          if (Faults(S) || FaultsIn(S.Body) || FaultsIn(S.ElseBody) ||
              FaultsIn(S.DefaultBody) ||
              llvm::any_of(S.Cases, [&](const SwitchCase &C) {
                return FaultsIn(C.Body);
              }))
            return true;
          for (size_t I = 0; I < S.EHClauseBodies.size(); ++I)
            if (!RunsApart(S, I) && FaultsIn(S.EHClauseBodies[I]))
              return true;
          return false;
        });
      };
  std::vector<const HighStmt *> Tries;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (printsExcept(S) && FaultsIn(S.Body))
      Tries.push_back(&S);
  });
  if (Tries.empty())
    return FaultCare::None;
  // Without a call that may enter a handler Clang restores none of the
  // registers that a function called on x86 has to keep.
  if (Opts.TheArch == Arch::X86) {
    for (const HighStmt *Try : Tries)
      HeldHandlers.insert(Try->EHClauses.front().HandlerVA);
    return FaultCare::Held;
  }

  llvm::StringMap<unsigned> Numbers;
  const auto Number = [&](llvm::StringRef Name) {
    return Numbers.try_emplace(Name, Numbers.size()).first->second;
  };
  const auto Slot = [&](const HighExpr &Address) -> std::optional<unsigned> {
    if (const auto At = frameDisplacement(Address))
      return Number("@" + std::to_string(*At));
    return std::nullopt;
  };
  const std::function<void(const HighExpr &, Names &)> Read =
      [&](const HighExpr &E, Names &Into) {
        if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
          // An address in the frame is computed again where it is used.
          if (frameDisplacement(E))
            return;
          const std::string Name = copyForwardName(varName(E.Var));
          Into.set(Number(Name));
          // One that prints as the value it stands for reads what that reads.
          if (const auto It = ValueForward.find(Name);
              It != ValueForward.end() && It->second && It->second != &E)
            Read(*It->second, Into);
          return;
        }
        if (E.Kind == ExprKind::Load && !E.Operands.empty() && E.Operands[0])
          if (const auto At = Slot(*E.Operands[0])) {
            Into.set(*At);
            return;
          }
        E.forEachChildExpr([&](const ExprPtr &Child) { Read(*Child, Into); });
      };
  const auto Written = [&](const HighStmt &S) -> std::optional<unsigned> {
    if (S.Kind == StmtKind::Assign && S.Dst &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi))
      return Number(copyForwardName(varName(S.Dst->Var)));
    return S.Kind == StmtKind::Store && S.StoreAddr ? Slot(*S.StoreAddr)
                                                    : std::nullopt;
  };

  // What each statement still needs from before it.
  const HighFlowGraph Flow(Func.Body, [&](const HighStmt &S) {
    return (S.Kind == StmtKind::Goto && S.GotoTarget == InvalidVA) ||
           isNoReturnCallStmt(S);
  });
  if (!Flow.Complete)
    return FaultCare::InMemory;
  // The variable that the handler of \p Try sets first.
  const auto CodeName = [&](const HighStmt &Try) -> std::optional<unsigned> {
    const auto Code =
        SEHExceptionCodeNames.find(Try.EHClauses.front().HandlerVA);
    if (Code == SEHExceptionCodeNames.end())
      return std::nullopt;
    return Number(Code->second);
  };
  std::vector<HighFlowGraph::Raise> Raises;
  std::vector<Names> Reads(Flow.Nodes.size());
  std::vector<std::optional<unsigned>> Defines(Flow.Nodes.size());
  for (size_t N = 0; N < Flow.Nodes.size(); ++N) {
    const HighStmt *S = Flow.Nodes[N].Statement;
    if (!S || stmtHiddenFromC(*S))
      continue;
    forEachRhsExpr(*S, [&](const ExprPtr &E) { Read(*E, Reads[N]); });
    if (S->Dst && S->Dst->Kind != ExprKind::Var &&
        S->Dst->Kind != ExprKind::Phi)
      Read(*S->Dst, Reads[N]);
    Defines[N] = Written(*S);
    if (printsExcept(*S))
      Flow.addRaises(*S, 0, CodeName(*S), Raises);
  }
  const std::vector<Names> Needs =
      Flow.liveBefore(std::move(Reads), Defines, Raises);

  // Clang keeps in memory what a function apart shares with this one, and
  // what the `__try` itself touches.
  const std::function<void(const std::vector<HighStmt> &, Names &)> Touch =
      [&](const std::vector<HighStmt> &List, Names &Into) {
        walkStmts(List, [&](const HighStmt &S) {
          if (stmtHiddenFromC(S))
            return;
          forEachExpr(S, [&](const ExprPtr &E) { Read(*E, Into); });
          if (const auto Name = Written(S))
            Into.set(*Name);
        });
      };
  Names Shared;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    for (size_t I = 0; I < S.EHClauses.size(); ++I) {
      if (S.EHClauses[I].FilterValue)
        Read(*S.EHClauses[I].FilterValue, Shared);
      if (I < S.EHClauseBodies.size() && RunsApart(S, I))
        Touch(S.EHClauseBodies[I], Shared);
    }
  });
  llvm::erase_if(Tries, [&](const HighStmt *Try) {
    Names InMemory = Shared;
    Touch(Try->Body, InMemory);
    if (const auto Code = CodeName(*Try))
      InMemory.set(*Code);
    Names Lost = Needs[Flow.handlerEntry(*Try, 0)];
    Lost.intersectWithComplement(InMemory);
    if (Lost.empty())
      return false;
    HeldHandlers.insert(Try->EHClauses.front().HandlerVA);
    return true;
  });
  const auto Care = [&] {
    return HeldHandlers.empty() ? FaultCare::NoInline : FaultCare::Held;
  };
  if (Tries.empty())
    return Care();

  using c_stub::ConstantComputations;
  using Constant = ConstantComputations::Kind;
  ConstantComputations Constants(Flow.Nodes.size() + 1);
  // Its first point is the function's entry; node N is point N + 1.
  Constants.go(0, Flow.Entry + 1);
  // An object of the program is named where it is read or written.
  const auto NamesItself = [&](const HighExpr &Address) {
    const auto Object = constAddress(Address);
    return (Object && Opts.Image && Opts.Image->getSegmentFor(*Object)) ||
           Slot(Address);
  };
  const std::function<void(const HighExpr &, size_t)> Need =
      [&](const HighExpr &E, size_t At) {
        if (const auto Place = frameDisplacement(E)) {
          Constants.need(At, Constant::FrameAddress,
                         static_cast<uint64_t>(*Place));
          return;
        }
        const auto IsFloat = [](const HighExpr &Value) {
          return Value.Type && Value.Type->Kind == NdTypeKind::Float;
        };
        switch (E.Kind) {
        case ExprKind::Var:
        case ExprKind::Phi:
          if (const auto It =
                  ValueForward.find(copyForwardName(varName(E.Var)));
              It != ValueForward.end() && It->second && It->second != &E)
            Need(*It->second, At);
          return;
        case ExprKind::Const:
          if (IsFloat(E) ? E.ConstVal != 0
                         : c_stub::isWideNumber(
                               E.ConstVal, E.Type ? E.Type->Size : sizeof(va_t),
                               Opts.TheArch))
            Constants.need(At,
                           isAddressProvenance(E.ConstProvenance)
                               ? Constant::Address
                               : Constant::Number,
                           E.ConstVal);
          return;
        case ExprKind::Load:
          if (!E.Operands.empty() && E.Operands[0] &&
              NamesItself(*E.Operands[0]))
            return;
          break;
        case ExprKind::Call:
          if (!E.IsIndirectCall && DefinedFunctionsByAddress.count(E.CallAddr))
            Constants.expand(At);
          break;
        case ExprKind::UnaryOp:
        case ExprKind::Cast:
          if (IsFloat(E) ||
              (!E.Operands.empty() && E.Operands[0] && IsFloat(*E.Operands[0])))
            Constants.need(At, Constant::Operation,
                           static_cast<uint64_t>(E.Kind) << 32 |
                               static_cast<uint64_t>(E.Op));
          break;
        case ExprKind::BinOp:
          // A division by a number becomes a multiplication by another one.
          if ((E.Op == NdOp::INT_DIV || E.Op == NdOp::INT_SDIV ||
               E.Op == NdOp::INT_REM || E.Op == NdOp::INT_SREM) &&
              E.Type && E.Type->Size > 4 && E.Operands.size() == 2 &&
              E.Operands[1]->Kind == ExprKind::Const)
            Constants.need(At, Constant::Operation, E.Operands[1]->ConstVal);
          break;
        default:
          break;
        }
        E.forEachChildExpr([&](const ExprPtr &Child) { Need(*Child, At); });
      };
  for (size_t N = 0; N < Flow.Nodes.size(); ++N) {
    for (const size_t Next : Flow.Nodes[N].Successors)
      Constants.go(N + 1, Next + 1);
    const HighStmt *S = Flow.Nodes[N].Statement;
    if (!S || stmtHiddenFromC(*S))
      continue;
    forEachRhsExpr(*S, [&](const ExprPtr &E) {
      if (E != S->StoreAddr || !NamesItself(*E))
        Need(*E, N + 1);
    });
    if (S->Kind == StmtKind::SEHTry &&
        S->EHClauses.size() == S->EHClauseBodies.size())
      for (size_t I = 0; I < S->EHClauses.size(); ++I) {
        const size_t Entry = Flow.handlerEntry(*S, I) + 1;
        walkStmts(S->Body, [&](const HighStmt &Guarded) {
          Constants.go(Flow.NodeOf.at(&Guarded) + 1, Entry);
        });
      }
  }
  for (const HighStmt *Try : Tries)
    if (Constants.spanFault(Flow.handlerEntry(*Try, 0) + 1))
      HeldHandlers.insert(Try->EHClauses.front().HandlerVA);
  return Care();
}

std::string HighCWriter::sehTestLabel(unsigned Number) {
  return "__neverd_seh_test_" + std::to_string(Number);
}

void HighCWriter::planSEHStates(const HighFunc &Func) {
  SEHLandings.clear();
  SEHLandingsBehind.clear();
  SEHLandingsAtTest.clear();
  // A region that is not reducible prints no `__try` (the SEHTry case).
  const auto PrintsTry = [](const HighStmt &S) {
    return S.Kind == StmtKind::SEHTry && S.EHIsReducible &&
           S.EHClauses.size() == 1 && S.EHClauseBodies.size() == 1;
  };
  const auto IsExcept = [](const HighStmt &Try) {
    return Try.EHClauses.front().Kind == HighEHClauseKind::SEHExcept;
  };
  bool Excepts = false;
  walkStmts(Func.Body,
            [&](const HighStmt &S) { Excepts |= PrintsTry(S) && IsExcept(S); });
  if (!Excepts)
    return;
  const HighFlowGraph Flow(Func.Body, [&](const HighStmt &S) {
    return (S.Kind == StmtKind::Goto && S.GotoTarget == InvalidVA) ||
           isNoReturnCallStmt(S);
  });
  const auto Quiet = [&](const HighExpr &Address, uint64_t, bool) {
    return frameDisplacement(Address).has_value();
  };
  c_stub::SEHStateFlow States;
  for (const HighFlowGraph::Node &Node : Flow.Nodes)
    States.add(Node.Statement && !stmtHiddenFromC(*Node.Statement) &&
               highStmtMayFault(*Node.Statement, Quiet));
  States.enter(static_cast<unsigned>(Flow.Entry));
  // The node of a do-while is its test; its body is what is entered.
  const auto Entered = [&](size_t N) {
    const HighFlowGraph::Node &Node = Flow.Nodes[N];
    return static_cast<unsigned>(Node.Statement && Node.Statement->Kind ==
                                                       StmtKind::DoWhile
                                     ? Node.Successors.front()
                                     : N);
  };

  // The bodies a jump can leave: the `__try` of an `__except`, whose state it
  // takes along, and a `__finally`, a function of its own in C.
  struct Place {
    size_t Around;
    bool Guards;
    bool Apart;
  };
  std::vector<Place> Places{{0, false, false}};
  std::vector<size_t> PlaceOf(Flow.Nodes.size(), 0);
  // Whether a jump from \p From to \p To takes the state of a `__try` along.
  // One out of a `__finally` is made again in front of its try.
  const auto LeavesATry = [&](size_t From, size_t To) {
    std::set<size_t> Holding;
    for (size_t P = To; Holding.insert(P).second; P = Places[P].Around)
      ;
    bool Leaves = false;
    for (; !Holding.count(From); From = Places[From].Around)
      Leaves = !Places[From].Apart && (Leaves || Places[From].Guards);
    return Leaves;
  };
  // Where each jump lands: at a statement, whose label a goto names or whose
  // head a `continue` goes on with, at the test of a do-while, or behind the
  // loop or switch a `break` leaves.
  enum class At { Statement, Test, Behind };
  std::map<size_t, std::pair<size_t, At>> Jumps;
  // The addresses that may have a label before the statement being read.
  std::set<va_t> Seen;
  const std::function<void(const std::vector<HighStmt> &, size_t,
                           const HighStmt *, const HighStmt *,
                           const std::vector<va_t> &)>
      Walk = [&](const std::vector<HighStmt> &List, size_t In,
                 const HighStmt *Loop, const HighStmt *Breaks,
                 const std::vector<va_t> &Leave) {
        for (size_t I = 0; I < List.size(); ++I) {
          const HighStmt &S = List[I];
          const size_t N = Flow.NodeOf.at(&S);
          PlaceOf[N] = In;
          const bool IsLoop = S.Kind == StmtKind::While ||
                              S.Kind == StmtKind::DoWhile ||
                              S.Kind == StmtKind::For;
          const HighStmt *Continues = IsLoop ? &S : Loop;
          const HighStmt *Left =
              IsLoop || S.Kind == StmtKind::Switch ? &S : Breaks;
          std::vector<va_t> OwnLeave;
          if (S.Kind == StmtKind::Goto) {
            const auto Label = Flow.LabelAt.find(S.GotoTarget);
            if (Label != Flow.LabelAt.end() && !S.LeavesTry &&
                !isFallthroughTryExit(S) &&
                (S.AbnormalExit || !llvm::is_contained(Leave, S.GotoTarget)))
              Jumps.emplace(N, std::pair(Label->second, At::Statement));
          } else if (S.Kind == StmtKind::Break && Breaks) {
            Jumps.emplace(N, std::pair(Flow.NodeOf.at(Breaks), At::Behind));
          } else if (S.Kind == StmtKind::Continue && Loop) {
            Jumps.emplace(N, std::pair(Flow.NodeOf.at(Loop),
                                       Loop->Kind == StmtKind::DoWhile
                                           ? At::Test
                                           : At::Statement));
          } else if (S.Kind == StmtKind::SEHTry) {
            OwnLeave = tryLeaveTargets(List, I);
            llvm::erase_if(OwnLeave, [&](va_t A) { return Seen.count(A); });
          }
          Seen.insert(S.Addr);
          if (S.Kind == StmtKind::While)
            Seen.insert(S.LoopHeaderAddr);
          size_t Body = In;
          const bool Try = PrintsTry(S);
          if (Try) {
            Body = Places.size();
            Places.push_back({In, IsExcept(S), false});
          }
          const auto Starts = [&](const std::vector<HighStmt> &Part) {
            if (!Part.empty())
              States.enter(Entered(Flow.NodeOf.at(&Part.front())));
          };
          if (Try)
            Starts(S.Body);
          const bool Nested = S.Kind == StmtKind::SEHTry ||
                              S.Kind == StmtKind::CxxTry ||
                              S.Kind == StmtKind::ItaniumTry;
          Walk(S.Body, Body, Continues, Left, Nested ? OwnLeave : Leave);
          Walk(S.ElseBody, In, Loop, Breaks, Leave);
          for (const SwitchCase &Case : S.Cases)
            Walk(Case.Body, In, Loop, Left, Leave);
          Walk(S.DefaultBody, In, Loop, Left, Leave);
          for (size_t C = 0; C < S.EHClauseBodies.size(); ++C) {
            const std::vector<HighStmt> &Clause = S.EHClauseBodies[C];
            size_t Around = In;
            if (Try && !IsExcept(S)) {
              Around = Places.size();
              Places.push_back({In, false, true});
            }
            Starts(Clause);
            // An arm without a body goes on at its handler.
            if (Try && Clause.empty() && IsExcept(S)) {
              const auto Handler =
                  Flow.LabelAt.find(S.EHClauses.front().HandlerVA);
              States.enter(
                  FallthroughExceptArms.count(&S) ||
                          Handler == Flow.LabelAt.end()
                      ? static_cast<unsigned>(Flow.ListNext.at(&Clause))
                      : Entered(Handler->second));
            }
            Walk(Clause, Around, Loop, Breaks, {});
          }
        }
      };
  Walk(Func.Body, 0, nullptr, nullptr, {});

  // Each place a jump out of a try lands is a point of its own, before the
  // code there.
  std::map<std::pair<size_t, At>, unsigned> LandingAt;
  std::map<unsigned, std::pair<const HighStmt *, At>> Landings;
  for (size_t N = 0; N < Flow.Nodes.size(); ++N) {
    unsigned From = static_cast<unsigned>(N);
    if (const auto Jump = Jumps.find(N);
        Jump != Jumps.end() &&
        LeavesATry(PlaceOf[N], PlaceOf[Jump->second.first])) {
      const auto [Landing, New] = LandingAt.try_emplace(Jump->second, 0);
      if (New) {
        Landing->second = States.add();
        Landings.emplace(Landing->second,
                         std::pair(Flow.Nodes[Jump->second.first].Statement,
                                   Jump->second.second));
      }
      States.go(From, Landing->second, true);
      if (!New)
        continue;
      From = Landing->second;
    }
    for (const size_t Next : Flow.Nodes[N].Successors)
      States.go(From, static_cast<unsigned>(Next));
  }
  for (const unsigned Point : States.landings()) {
    const auto &[Stmt, Where] = Landings.at(Point);
    switch (Where) {
    case At::Statement:
      SEHLandings.insert(Stmt);
      break;
    case At::Test:
      SEHLandingsAtTest.emplace(Stmt, SEHLandingsAtTest.size() + 1);
      break;
    case At::Behind:
      SEHLandingsBehind.insert(Stmt);
      break;
    }
  }
}

std::string HighCWriter::sehFilterName(const HighEHClause &Clause) {
  if (Clause.Kind != HighEHClauseKind::SEHExcept || !Clause.FilterOrActionVA ||
      Clause.FilterValue)
    return {};
  // The runtime runs an x86 filter in the frame of its function, whose code it
  // is part of: one that made no expression is no function to call.
  if (Opts.TheArch == Arch::X86 && !calleeFormAt(Clause.FilterOrActionVA))
    return {};
  // Declarations and filter expressions must use the same definition/image/
  // debug identity. A named filter is a callee even though no Call expression
  // appears in the protected body.
  if (auto It = DefinedFunctionsByAddress.find(Clause.FilterOrActionVA);
      It != DefinedFunctionsByAddress.end() && It->second)
    return functionIdentifier(*It->second);
  if (Opts.Image) {
    const std::string &Listed = imageFunctionNameAt(Clause.FilterOrActionVA);
    if (!llvm::StringRef(Listed).starts_with(kAutoFuncPrefix))
      return functionIdentifier(Listed);
  }
  if (Dbg)
    if (auto Symbol = Dbg->resolveFunction(Clause.FilterOrActionVA);
        Symbol && !Symbol->Name.empty())
      return functionIdentifier(Symbol->Name);
  return functionIdentifier(
      (kAutoFuncPrefix + llvm::utohexstr(Clause.FilterOrActionVA)).str());
}

const HighFunc *HighCWriter::calleeFormAt(va_t Entry) const {
  if (const auto Defined = DefinedFunctionsByAddress.find(Entry);
      Defined != DefinedFunctionsByAddress.end())
    return Defined->second;
  for (const HighFunc *Callee : Opts.KnownCallees)
    if (Callee && Callee->Entry == Entry)
      return Callee;
  return nullptr;
}

// Pass the establisher inside the same storage the parent writes. The
// register layout alone proves neither the base nor the displacement.
std::optional<int64_t>
HighCWriter::sehFilterFrameOffset(const HighEHClause &Clause) const {
  if (Opts.Format != BinaryFormat::COFF || !CurrentFunc ||
      (CurrentFunc->FrameSize <= 0 && CurrentFunc->FrameHeadroom <= 0) ||
      Clause.Kind != HighEHClauseKind::SEHExcept || Clause.FilterValue ||
      !Clause.FilterOrActionVA)
    return std::nullopt;
  const HighFunc *Form = calleeFormAt(Clause.FilterOrActionVA);
  if (!Form)
    return std::nullopt;
  const auto &Filter = *Form;
  const auto &TRI = getTargetRegInfo(Opts.TheArch);
  const auto Regs = TRI.integerParamRegs(Opts.Format);
  if (Regs.size() < 2 || Filter.Params.size() != 2 ||
      emittedParamCount(Filter) != 2 || Filter.Params[0].RegOff != Regs[0] ||
      Filter.Params[1].RegOff != Regs[1])
    return std::nullopt;

  // Windows ARM passes the entry SP of the function whose scope table names
  // the filter, which a clean-up's own function had before the clean-up moved
  // here. On ARM64 the parent must have a consistent frame pointer across all
  // protected ranges of this filter.
  if (Opts.TheArch == Arch::ARM) {
    const auto &EH = CurrentFunc->ExceptionMetadata;
    if (!EH || !EH->SEH ||
        llvm::none_of(EH->SEH->Scopes, [&](const SEHScopeRecord &Scope) {
          return Scope.FilterOrFinallyVA == Clause.FilterOrActionVA;
        }))
      return std::nullopt;
    return 0;
  }
  const auto &FrameType = Filter.Params[1].Type;
  // A Win64 leaf can use its caller's home slots without adjusting RSP.
  // Require the same per-filter proof, including an explicit zero offset.
  if (CurrentFunc->FrameSize < 0 ||
      (!CurrentFunc->FrameSize && Opts.TheArch != Arch::X64) || !FrameType ||
      (FrameType->Kind != NdTypeKind::Ptr &&
       (FrameType->Kind != NdTypeKind::Int ||
        FrameType->Size != TRI.PointerSize)))
    return std::nullopt;
  if (Opts.TheArch == Arch::AArch64) {
    const auto &Bindings = CurrentFunc->SEHFuncletRegisters;
    const auto At = Bindings.find(Clause.FilterOrActionVA);
    if (At == Bindings.end())
      return std::nullopt;
    const auto FP = At->second.find(TRI.FramePointer);
    if (FP != At->second.end() &&
        FP->second.ValueKind ==
            SEHFuncletRegisterValue::Kind::EntryStackOffset &&
        FP->second.Offset >= -CurrentFunc->FrameSize && FP->second.Offset <= 0)
      return FP->second.Offset;
  }
  if (Opts.TheArch == Arch::X64) {
    const auto &Frames = CurrentFunc->SEHTerminationFrameBytes;
    const auto At = Frames.find(Clause.FilterOrActionVA);
    if (At != Frames.end() &&
        At->second <= static_cast<uint64_t>(CurrentFunc->FrameSize))
      return -static_cast<int64_t>(At->second);
  }
  return std::nullopt;
}

bool HighCWriter::sehCallbackReadsFrame(const HighStmt &Stmt) const {
  if (Opts.TheArch == Arch::X64 && CurrentFunc && Stmt.Kind == StmtKind::Call &&
      Stmt.CallExpr && Stmt.CallExpr->Operands.size() == 2 &&
      CurrentFunc->SEHTerminationFrameBytes.count(Stmt.CallExpr->CallAddr))
    return true;
  return llvm::any_of(Stmt.EHClauses, [&](const HighEHClause &Clause) {
    return sehFilterFrameOffset(Clause).has_value();
  });
}

bool HighCWriter::sehCallbackReadsFrame(const HighFunc &Func) const {
  bool Reads = false;
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    Reads |= sehCallbackReadsFrame(Stmt);
  });
  return Reads;
}

bool HighCWriter::sehFilterLacksFrame(const HighEHClause &Clause) const {
  if (Clause.Kind != HighEHClauseKind::SEHExcept || !Clause.FilterOrActionVA ||
      Clause.FilterValue)
    return false;
  const HighFunc *Form = calleeFormAt(Clause.FilterOrActionVA);
  if (!Form)
    return false;
  // The call passes the exception pointers and, where the frame storage
  // stands for it, the frame (sehFilterCallText).
  const size_t Takes = emittedParamCount(*Form);
  const size_t Passes =
      (Takes != 0) + (FrameStorageActive && sehFilterFrameOffset(Clause));
  return Takes > Passes;
}

std::string HighCWriter::sehFilterCallText(const HighEHClause &Clause) {
  const std::string Name = sehFilterName(Clause);
  if (Name.empty())
    return "(__builtin_trap(), 0 " +
           failClosedComment("exception filter has no form in C",
                             Clause.FilterOrActionVA) +
           ")";
  const HighFunc *Form = calleeFormAt(Clause.FilterOrActionVA);
  if (!Form)
    return Name + "(GetExceptionInformation())";
  // The dispatcher passes a filter the exception pointers and the
  // establisher frame. A filter whose form is known takes what it reads of
  // them, and its call passes what its definition takes, as the LLVM C
  // writer's does: pass the frame only when the source storage represents it.
  std::vector<ExprPtr> Arguments;
  if (emittedParamCount(*Form) != 0) {
    ExprPtr Pointers = HighExpr::makeCall("GetExceptionInformation", 0, {});
    Pointers->Type = NdType::makePtr();
    Arguments.push_back(std::move(Pointers));
  }
  if (auto Offset = sehFilterFrameOffset(Clause);
      FrameStorageActive && Offset) {
    const auto &TRI = getTargetRegInfo(Opts.TheArch);
    MedVar SP;
    SP.Kind = MedVar::Reg;
    SP.TheArch = Opts.TheArch;
    SP.RegOff = TRI.StackPointer;
    SP.Size = TRI.PointerSize;
    SP.SSAVer = 0;
    SP.RenameTag = -1;
    auto Frame = HighExpr::makeVar(SP, NdType::makeInt(SP.Size, false));
    if (*Offset)
      Frame = HighExpr::makeBinop(
          NdOp::INT_SUB, Frame,
          HighExpr::makeConst(-*Offset, SP.Size,
                              ConstantAddressProvenance::Scalar));
    Arguments.push_back(std::move(Frame));
  }
  ExprPtr Call =
      HighExpr::makeCall(Name, Clause.FilterOrActionVA, std::move(Arguments));
  Call->Type = Form->ReturnType;
  return exprStr(*Call);
}

void HighCWriter::writeSEHScopeAnnotation(const HighFunc &Func, int Indent) {
  if (!Func.ExceptionMetadata || !Func.ExceptionMetadata->SEH)
    return;
  const auto &Scopes = Func.ExceptionMetadata->SEH->Scopes;
  for (size_t I = 0; I < Scopes.size(); ++I) {
    const auto &Scope = Scopes[I];
    const char *Kind = Scope.Kind == SEHScopeKind::Finally    ? "finally"
                       : Scope.Kind == SEHScopeKind::CatchAll ? "except-all"
                                                              : "filter";
    emitIndent(Indent);
    OS << " * seh.scope[" << I << "]: " << Kind << " [0x"
       << llvm::utohexstr(Scope.GuardedRange.Begin) << ", 0x"
       << llvm::utohexstr(Scope.GuardedRange.End) << ")";
    if (Scope.FilterOrFinallyVA)
      OS << " filter_or_finally=0x" << llvm::utohexstr(Scope.FilterOrFinallyVA);
    if (Scope.NormalizedFilterVA)
      OS << " normalized_filter=0x"
         << llvm::utohexstr(Scope.NormalizedFilterVA);
    if (Scope.HandlerVA)
      OS << " handler=0x" << llvm::utohexstr(Scope.HandlerVA);
    if (Scope.ContinuationVA)
      OS << " continuation=0x" << llvm::utohexstr(Scope.ContinuationVA);
    OS << ", status=" << getExceptionParseStatusName(Scope.ParseStatus) << "\n";
  }
}

void HighCWriter::writeUnstructuredSEHRegion(const HighStmt &Stmt, int Indent) {
  // A handler keeps its native position in the body. A clause may carry only
  // the runtime's entry copies into a handler ordinary flow also reaches.
  std::vector<size_t> Entries;
  for (size_t I = 0; I < Stmt.EHClauseBodies.size(); ++I) {
    if (Stmt.EHClauseBodies[I].empty())
      continue;
    if (I >= Stmt.EHClauses.size() ||
        !isSEHHandlerEntryBody(Stmt.EHClauses[I], Stmt.EHClauseBodies[I]))
      throw std::invalid_argument(
          "unstructured SEH view requires the original native handler body");
    Entries.push_back(I);
  }
  emitIndent(Indent);
  OS << "/* unstructured SEH region [0x" << llvm::utohexstr(Stmt.EHRange.Begin)
     << ", 0x" << llvm::utohexstr(Stmt.EHRange.End)
     << "): dispatch is supplied by the image's exception runtime.\n";
  for (const auto &Clause : Stmt.EHClauses) {
    const bool Finally = Clause.Kind == HighEHClauseKind::SEHFinally;
    emitIndent(Indent);
    OS << " * " << (Finally ? "finally: action" : "except: filter") << " @ 0x"
       << llvm::utohexstr(Clause.FilterOrActionVA) << ", handler @ 0x"
       << llvm::utohexstr(Clause.HandlerVA) << ", state=" << Clause.State
       << ", status=" << getExceptionParseStatusName(Clause.ParseStatus);
    for (va_t Continuation : Clause.ContinuationVAs)
      OS << ", continuation @ 0x" << llvm::utohexstr(Continuation);
    if (!Finally && Clause.FilterValue)
      OS << ", filter_value=" << sehFilterValueText(*Clause.FilterValue);
    OS << "\n";
  }
  // These records remain essential when optional descriptive comments are
  // disabled. With comments enabled the function annotation already owns them.
  if (CurrentFunc && !Opts.EmitComments) {
    writeSEHScopeAnnotation(*CurrentFunc, Indent);
    writeRegistrationAnnotation(*CurrentFunc, Indent);
  }
  emitIndent(Indent);
  OS << " */\n";
  emitIndent(Indent);
  OS << "{\n";
  writeTryBody(Stmt.Body, Indent + 1);
  emitIndent(Indent);
  OS << "}\n";
  writeSEHHandlerEntries(Stmt, Entries, Indent);
}

void HighCWriter::writeSEHHandlerEntries(const HighStmt &Stmt,
                                         llvm::ArrayRef<size_t> Entries,
                                         int Indent) {
  if (Entries.empty())
    return;
  const std::string Platform = Opts.TheArch == Arch::X86 ? "x86" : "windows";
  const std::string Suffix = std::to_string(NativeExceptionRegionNumber++);
  const std::string After = "L_" + Platform + "_eh_after_" + Suffix;
  emitIndent(Indent);
  OS << "goto " << After << ";\n";
  const bool SavedHandler = InEHClauseBody;
  InEHClauseBody = true;
  llvm::scope_exit Restore([&] { InEHClauseBody = SavedHandler; });
  for (size_t I : Entries) {
    const std::string Address = llvm::utohexstr(Stmt.EHClauses[I].HandlerVA);
    emitIndent(Indent);
    OS << "/* Native exception entry to the handler @ 0x" << Address
       << ": entered by the exception runtime. */\n";
    emitIndent(Indent);
    OS << "L_" << Platform << "_entry_" << Address << "_" << Suffix << ": {\n";
    writeStmtsUnproved(Stmt.EHClauseBodies[I], Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
  }
  emitIndent(Indent);
  OS << After << ":;\n";
}

} // namespace neverd
