//===- HighDispatcherEntryTests.cpp - Code the unwinder enters ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A landing pad that only runs cleanups stands in its function's body without
/// a jump that names it.  The rewrites of the statement tree are told where
/// the exception dispatcher enters, and leave what runs from there as it was.
/// So do the rewrites of values with what a pad reads once a call has raised.
/// Random bodies run here before and after each of them.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/high/pass/HighDCEDetail.h"
#include "../../../lib/ir/high/structure/HighCFSimplifyDetail.h"
#include "gtest/gtest.h"

#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/lift/X86/X86Regs.h"

#include <array>
#include <bit>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace neverd;

/// The input the conditions read, and the locals: values of one register.
constexpr int Input = 0, Locals = 3;

ExprPtr number(uint64_t Value) { return HighExpr::makeConst(Value, 8); }

ExprPtr variable(int Id) {
  MedVar V;
  V.Kind = Id == Input ? MedVar::Param : MedVar::Reg;
  V.Id = Id;
  V.SSAVer = Id;
  V.RegOff = x86reg::RAX;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(8, false));
}

std::string printed(const std::vector<HighStmt> &Body) {
  std::string Text;
  for (const HighStmt &S : Body)
    Text += S.str() + "\n";
  return Text;
}

/// Runs a body the way its C runs.  A label stands ahead of the first
/// statement printed at its address, so a jump to a do-while enters its body.
class Machine {
  struct Step {
    enum Action { Do, Unless, Jump, Choose, Return } Kind;
    const HighStmt *S = nullptr;
    size_t Target = 0;
    std::map<uint64_t, size_t> Cases;
  };
  static constexpr size_t None = ~size_t(0);
  std::vector<Step> Steps;
  std::map<va_t, size_t> Labels;
  std::vector<std::pair<size_t, va_t>> Jumps;

  size_t emit(typename Step::Action Kind, const HighStmt *S = nullptr,
              size_t Target = None) {
    Steps.push_back({Kind, S, Target, {}});
    return Steps.size() - 1;
  }

  /// Points the jumps to nowhere in \p Leaves here.
  void land(std::vector<size_t> &Leaves) {
    for (size_t I : Leaves)
      Steps[I].Target = Steps.size();
    Leaves.clear();
  }

  void compile(const std::vector<HighStmt> &Body, std::vector<size_t> *Breaks,
               std::vector<size_t> *Continues) {
    for (const HighStmt &S : Body) {
      if (S.Addr && S.Addr != InvalidVA)
        Labels.emplace(S.Addr, Steps.size());
      switch (S.Kind) {
      case StmtKind::Assign:
      case StmtKind::Call:
        emit(Step::Do, &S);
        break;
      case StmtKind::Nop:
        break;
      case StmtKind::Block:
        compile(S.Body, Breaks, Continues);
        break;
      case StmtKind::Return:
        emit(Step::Return, &S);
        break;
      case StmtKind::Goto:
        Jumps.emplace_back(emit(Step::Jump), S.GotoTarget);
        break;
      case StmtKind::Break:
      case StmtKind::Continue: {
        std::vector<size_t> *Leaves =
            S.Kind == StmtKind::Break ? Breaks : Continues;
        ASSERT_NE(Leaves, nullptr) << "nothing to leave";
        Leaves->push_back(emit(Step::Jump));
        break;
      }
      case StmtKind::If:
      case StmtKind::IfElse: {
        std::vector<size_t> Else{emit(Step::Unless, &S)}, End;
        compile(S.Body, Breaks, Continues);
        if (!S.ElseBody.empty())
          End.push_back(emit(Step::Jump));
        land(Else);
        compile(S.ElseBody, Breaks, Continues);
        land(End);
        break;
      }
      case StmtKind::While: {
        const size_t Top = Steps.size();
        // A rotated loop can spell while (1) with no condition. Like the
        // C writer, only evaluate the test when the loop has one.
        std::vector<size_t> Exit, Again;
        if (S.Cond)
          Exit.push_back(emit(Step::Unless, &S));
        compile(S.Body, &Exit, &Again);
        for (size_t I : Again)
          Steps[I].Target = Top;
        emit(Step::Jump, nullptr, Top);
        land(Exit);
        break;
      }
      case StmtKind::DoWhile: {
        const size_t Top = Steps.size();
        std::vector<size_t> Exit, Again;
        compile(S.Body, &Exit, &Again);
        land(Again);
        if (S.Cond)
          Exit.push_back(emit(Step::Unless, &S));
        emit(Step::Jump, nullptr, Top);
        land(Exit);
        break;
      }
      case StmtKind::Switch: {
        const size_t Choose = emit(Step::Choose, &S);
        std::vector<size_t> Exit;
        for (const SwitchCase &C : S.Cases) {
          Steps[Choose].Cases.emplace(C.Value, Steps.size());
          if (C.FallsThrough)
            continue;
          compile(C.Body, &Exit, Continues);
          Exit.push_back(emit(Step::Jump));
        }
        Steps[Choose].Target = Steps.size();
        compile(S.DefaultBody, &Exit, Continues);
        land(Exit);
        break;
      }
      case StmtKind::SEHTry: {
        std::vector<size_t> End;
        compile(S.Body, Breaks, Continues);
        End.push_back(emit(Step::Jump));
        ASSERT_EQ(S.EHClauses.size(), S.EHClauseBodies.size());
        for (size_t C = 0; C < S.EHClauses.size(); ++C) {
          Labels.emplace(S.EHClauses[C].HandlerVA, Steps.size());
          compile(S.EHClauseBodies[C], Breaks, Continues);
          End.push_back(emit(Step::Jump));
        }
        land(End);
        break;
      }
      default:
        FAIL() << "no rule for " << S.str();
      }
    }
  }

  using Values = std::array<uint64_t, Locals + 1>;
  static uint64_t value(const HighExpr &E, const Values &At) {
    auto Of = [&](size_t I) { return value(*E.Operands.at(I), At); };
    if (E.Kind == ExprKind::Const)
      return E.ConstVal;
    if (E.Kind == ExprKind::Var)
      return At.at(E.Var.Id);
    if (E.Kind == ExprKind::Cast)
      return Of(0);
    if (E.Kind == ExprKind::UnaryOp && E.Op == NdOp::BOOL_NOT)
      return !Of(0);
    if (E.Kind == ExprKind::BinOp)
      switch (E.Op) {
      case NdOp::INT_ADD:
        return Of(0) + Of(1);
      case NdOp::INT_AND:
        return Of(0) & Of(1);
      case NdOp::INT_EQUAL:
        return Of(0) == Of(1);
      case NdOp::INT_NOTEQUAL:
        return Of(0) != Of(1);
      case NdOp::BOOL_AND:
        return Of(0) && Of(1);
      case NdOp::BOOL_OR:
        return Of(0) || Of(1);
      case NdOp::SELECT:
        return Of(0) ? Of(1) : Of(2);
      default:
        break;
      }
    ADD_FAILURE() << "no rule for " << E.str();
    return 0;
  }

public:
  /// False where a jump names an address that no statement has.
  bool Complete = true;

  explicit Machine(const std::vector<HighStmt> &Body) {
    compile(Body, nullptr, nullptr);
    for (const auto &[Jump, Address] : Jumps) {
      const auto Label = Labels.find(Address);
      Complete &= Label != Labels.end();
      Steps[Jump].Target = Label == Labels.end() ? Steps.size() : Label->second;
    }
  }

  bool holds(va_t Address) const { return Labels.count(Address) != 0; }

  /// The calls that run with \p X as the input, and the value returned.  The
  /// body is entered at its top, or where \p Pad is given at that address: at
  /// once, or when the call numbered \p Raises raises.
  std::vector<uint64_t> run(uint64_t X, std::optional<va_t> Pad = std::nullopt,
                            size_t Raises = 0) const {
    Values At{};
    At[Input] = X;
    for (int I = 1; I <= Locals; ++I)
      At[I] = 0xA0 + I;
    std::vector<uint64_t> Trace;
    size_t PC = Pad && !Raises ? Labels.at(*Pad) : 0, Calls = 0;
    // Between calls, revisiting the same instruction with the same locals
    // repeats forever. No event can then precede the fuel marker. Sample one
    // state at powers of two so a long cycle needs no table of visited states.
    size_t SavedPC = PC, SavedCalls = Calls;
    Values Saved = At;
    for (unsigned Fuel = 0; PC < Steps.size(); ++Fuel) {
      if (Fuel == 3000 ||
          (Fuel && PC == SavedPC && Calls == SavedCalls && At == Saved))
        return Trace.push_back(~uint64_t(0)), Trace;
      if (std::has_single_bit(Fuel)) {
        SavedPC = PC;
        SavedCalls = Calls;
        Saved = At;
      }
      const Step &Now = Steps[PC++];
      switch (Now.Kind) {
      case Step::Do:
        if (Now.S->Kind == StmtKind::Assign) {
          At.at(Now.S->Dst->Var.Id) = value(*Now.S->Val, At);
          break;
        }
        for (const ExprPtr &Argument : Now.S->CallExpr->Operands)
          Trace.push_back(value(*Argument, At));
        if (++Calls == 10)
          return Trace;
        if (Calls == Raises)
          PC = Labels.at(*Pad);
        break;
      case Step::Unless:
        if (!value(*Now.S->Cond, At))
          PC = Now.Target;
        break;
      case Step::Jump:
        PC = Now.Target;
        break;
      case Step::Choose: {
        const auto Case = Now.Cases.find(value(*Now.S->SwitchExpr, At));
        PC = Case == Now.Cases.end() ? Now.Target : Case->second;
        break;
      }
      case Step::Return:
        Trace.push_back(Now.S->RetVal ? value(*Now.S->RetVal, At) : 0);
        return Trace;
      }
    }
    Trace.push_back(1);
    return Trace;
  }
};

TEST(HighDispatcherEntries, CycleCheckIncludesLocalsAndCalls) {
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Cond = number(1);
  EXPECT_EQ(Machine({Loop}).run(0), std::vector<uint64_t>{~uint64_t(0)});

  HighStmt Event;
  Event.Kind = StmtKind::Call;
  Event.CallExpr = HighExpr::makeCall("event", 0x9000, {variable(Input)});
  Loop.Body = {Event};
  EXPECT_EQ(Machine({Loop}).run(7), std::vector<uint64_t>(10, 7));

  HighStmt Increment, Return;
  Increment.Kind = StmtKind::Assign;
  Increment.Dst = variable(1);
  Increment.Val = HighExpr::makeBinop(NdOp::INT_ADD, variable(1), number(1));
  Loop.Body = {Increment};
  Loop.Cond =
      HighExpr::makeBinop(NdOp::INT_NOTEQUAL, variable(1), number(0xA9));
  Return.Kind = StmtKind::Return;
  Return.RetVal = variable(1);
  EXPECT_EQ(Machine({Loop, Return}).run(0), std::vector<uint64_t>{0xA9});
}

/// A random body and the addresses in it that the unwinder enters.
class Program {
  std::minstd_rand Random;
  const bool Values, Renamed;
  int Left;
  va_t Next = 0x1000;
  std::vector<va_t> Open;

  unsigned pick(unsigned N) { return Random() / 64 % N; }

  ExprPtr local(int Id) const {
    auto E = variable(Id);
    if (Renamed && Id != Input)
      E->Var.RenameTag = Id;
    return E;
  }

  ExprPtr condition() {
    // An input bit, or whether a local that a loop may change has one.
    const int Of = pick(4) ? Input : 1 + pick(Locals);
    return HighExpr::makeBinop(
        pick(2) ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
        HighExpr::makeBinop(NdOp::INT_AND, local(Of), number(1 << pick(3))),
        number(0));
  }

  HighStmt statement(int Depth, bool InLoop, bool InSwitch, bool InTry) {
    HighStmt S;
    // One instruction in ten is two statements.
    S.Addr = pick(10) ? Next += 0x10 : Next;
    if (!InTry && S.Addr == Next)
      Open.push_back(S.Addr);
    --Left;
    auto Nested = [&](bool Loop, bool Switch) {
      return list(Depth + 1, 1 + pick(3), Loop, Switch, InTry);
    };
    const unsigned Shape = pick(Depth < 3 ? 24 : 11);
    switch (Shape) {
    case 0:
    case 1:
    case 2: {
      S.Kind = StmtKind::Assign;
      const int To = 1 + pick(Locals), From = 1 + pick(Locals);
      S.Dst = local(To);
      S.IsPhiCopy = Values && To != From && pick(2);
      S.Val = S.IsPhiCopy ? local(From)
              : pick(2)   ? number(pick(8))
                          : HighExpr::makeBinop(NdOp::INT_ADD, local(From),
                                                number(1 + pick(4)));
      break;
    }
    default:
      S.Kind = StmtKind::Call;
      S.CallExpr = HighExpr::makeCall(
          "event", 0x9000, {number(S.Addr), local(1 + pick(Locals))});
      break;
    case 6:
    case 7:
    case 8:
      S.Kind = StmtKind::Goto;
      break;
    case 9:
      S.Kind = StmtKind::Return;
      S.RetVal = local(1 + pick(Locals));
      break;
    case 10:
      if (!InLoop && !InSwitch)
        return S; // An anchor.
      S.Kind = InLoop && !InSwitch && pick(3) == 0 ? StmtKind::Continue
                                                   : StmtKind::Break;
      break;
    case 11:
    case 12:
    case 13:
    case 14:
    case 15:
      S.Kind = StmtKind::If;
      S.Cond = condition();
      S.Body = Nested(InLoop, InSwitch);
      break;
    case 16:
    case 17:
      S.Kind = StmtKind::IfElse;
      S.Cond = condition();
      S.Body = Nested(InLoop, InSwitch);
      S.ElseBody = Nested(InLoop, InSwitch);
      break;
    case 18:
    case 19:
      S.Kind = StmtKind::While;
      S.Cond = pick(3) ? number(1) : condition();
      S.Body = Nested(true, false);
      break;
    case 20:
      S.Kind = StmtKind::DoWhile;
      S.Cond = condition();
      S.Body = Nested(true, false);
      break;
    case 21:
    case 22: {
      S.Kind = StmtKind::Switch;
      S.SwitchExpr =
          HighExpr::makeBinop(NdOp::INT_AND, local(Input), number(3));
      const unsigned Cases = 2 + pick(2);
      for (unsigned C = 0; C < Cases; ++C)
        S.Cases.push_back({C, Nested(InLoop, true)});
      if (pick(3))
        S.DefaultBody = Nested(InLoop, true);
      break;
    }
    case 23: {
      if (InTry || Values)
        return S;
      S.Kind = StmtKind::SEHTry;
      S.EHRange = {S.Addr, S.Addr + 1};
      S.Body = list(Depth + 1, 1 + pick(3), false, false, true);
      HighEHClause Clause;
      Clause.Kind = HighEHClauseKind::SEHExcept;
      S.EHClauseBodies = {list(Depth + 1, 1 + pick(2), false, false, true)};
      Clause.HandlerVA = S.EHClauseBodies.front().front().Addr;
      S.EHClauses = {Clause};
      break;
    }
    }
    return S;
  }

  std::vector<HighStmt> list(int Depth, unsigned Count, bool InLoop,
                             bool InSwitch, bool InTry) {
    std::vector<HighStmt> Statements;
    do
      Statements.push_back(statement(Depth, InLoop, InSwitch, InTry));
    while (Statements.size() < Count && Left > 0);
    return Statements;
  }

public:
  std::vector<HighStmt> Body;
  std::set<va_t> Pads;

  /// With \p Values a body for the rewrites of values: every local has one
  /// from the start, and some copies between them stand for a merge's.
  explicit Program(unsigned Seed, bool Values = false, bool Renamed = false)
      : Random(Seed), Values(Values), Renamed(Renamed) {
    Left = 6 + pick(12);
    Body = list(0, ~0u, false, false, false);
    for (int I = Values ? 1 : Locals + 1; I <= Locals; ++I) {
      HighStmt First;
      First.Kind = StmtKind::Assign;
      First.Addr = 0xff0;
      First.Dst = local(I);
      First.Val = number(0x50 + I);
      Body.insert(Body.begin(), First);
    }
    HighStmt End;
    End.Kind = StmtKind::Return;
    End.Addr = Next += 0x10;
    End.RetVal = local(1);
    Body.push_back(End);
    Open.push_back(End.Addr);
    walkStmts(Body, [&](HighStmt &S) {
      if (S.Kind == StmtKind::Goto)
        S.GotoTarget = Open[pick(Open.size())];
    });
    for (unsigned I = 1 + pick(2); I; --I)
      Pads.insert(Open[pick(Open.size())]);
  }
};

/// One reference execution per argument and entry. Each rewrite runs on an
/// independent tree, but all of them must preserve these same observations.
class ReferenceRuns {
  struct Run {
    uint64_t X;
    std::optional<va_t> Pad;
    size_t Raises;
    std::vector<uint64_t> Trace;
  };
  std::vector<Run> Normal, Exceptional;

  static std::string check(const Machine &After, const std::vector<Run> &Runs) {
    for (const auto &R : Runs) {
      if (R.Pad && !After.holds(*R.Pad))
        return "a pad has no label";
      if (After.run(R.X, R.Pad, R.Raises) == R.Trace)
        continue;
      if (!R.Pad)
        return "from the top with " + std::to_string(R.X);
      return "from pad " + std::to_string(*R.Pad) + " with " +
             std::to_string(R.X) + " at call " + std::to_string(R.Raises);
    }
    return {};
  }

public:
  /// A raise at call zero enters the pad immediately, with no local set.
  ReferenceRuns(const std::vector<HighStmt> &Before, const std::set<va_t> &Pads,
                size_t FirstRaise = 0) {
    const Machine Was(Before);
    EXPECT_TRUE(Was.Complete);
    for (uint64_t X = 0; X < 8; ++X) {
      Normal.push_back({X, std::nullopt, 0, Was.run(X)});
      for (const va_t Pad : Pads)
        for (size_t Raises = FirstRaise; Raises < 4; ++Raises)
          Exceptional.push_back({X, Pad, Raises, Was.run(X, Pad, Raises)});
    }
  }

  std::string difference(const std::vector<HighStmt> &Body) const {
    const Machine After(Body);
    if (!After.Complete)
      return "a jump has no target";
    auto Why = check(After, Normal);
    return Why.empty() ? check(After, Exceptional) : Why;
  }

  bool breaksOnlyPad(const std::vector<HighStmt> &Body) const {
    const Machine After(Body);
    return After.Complete && check(After, Normal).empty() &&
           !check(After, Exceptional).empty();
  }
};

/// The random bodies do not include grouped instructions or temporaries,
/// and rarely put a pad on an empty label or a switch's sole exit.
using Body = std::vector<HighStmt>;
struct EntryExample {
  Body Before;
  va_t Entry;
  bool SingleAssignment = false;
};

std::vector<EntryExample> entryExamples() {
  constexpr va_t Pad = 0x1040, Join = 0x1060;
  auto stmt = [](StmtKind Kind, va_t Address, Body Inner = {}) {
    HighStmt S;
    S.Kind = Kind;
    S.Addr = Address;
    S.Body = std::move(Inner);
    if (Kind == StmtKind::If)
      S.Cond =
          HighExpr::makeBinop(NdOp::INT_NOTEQUAL, variable(Input), number(0));
    if (Kind == StmtKind::While)
      S.Cond = number(1);
    return S;
  };
  auto ret = [&](va_t Address, ExprPtr Value) {
    auto S = stmt(StmtKind::Return, Address);
    S.RetVal = std::move(Value);
    return S;
  };
  auto set = [&](va_t Address, uint64_t N) {
    auto S = stmt(StmtKind::Assign, Address);
    S.Dst = variable(1);
    S.Val = number(N);
    return S;
  };
  auto jump = [&](va_t Address, va_t Target) {
    auto S = stmt(StmtKind::Goto, Address);
    S.GotoTarget = Target;
    return S;
  };
  auto dispatch = [&](Body Arm, Body Default) {
    auto S = stmt(StmtKind::Switch, 0x1010);
    S.SwitchExpr = variable(Input);
    auto &C = S.Cases.emplace_back();
    C.Value = 1;
    C.Body = std::move(Arm);
    S.DefaultBody = std::move(Default);
    return S;
  };
  const auto Result = ret(Join, variable(1));
  const auto Stop = stmt(StmtKind::Break, 0x1020);
  const auto Empty = stmt(StmtKind::Nop, Pad);
  std::vector<EntryExample> Cases;
  auto add = [&](Body B) { Cases.push_back({std::move(B), Pad}); };

  // An address on a group, not on either effect, or on an empty suffix.
  add({stmt(StmtKind::Block, Pad, {set(0, 3), set(0, 7)}), Result});
  add({stmt(StmtKind::While, 0x1010, {ret(0x1020, number(3)), Empty}), Result});
  add({stmt(StmtKind::While, 0x1010, {Stop, ret(0x1030, number(2))}),
       jump(0x1038, 0x1030), Empty});
  auto Incoming = set(0x1020, 2);
  Incoming.Val = HighExpr::makeBinop(NdOp::INT_ADD, variable(Input), number(2));
  add({stmt(StmtKind::If, 0x1010, {Incoming, jump(0x1030, Join)}), Empty,
       set(0x1050, 7), Result});

  // The first occurrence of a label wins even if a handler or another
  // branch carries a second copy of the same instruction.
  auto Try = stmt(StmtKind::SEHTry, 0x1010, {jump(Pad, Join)});
  auto &Handler = Try.EHClauses.emplace_back();
  Handler.Kind = HighEHClauseKind::SEHExcept;
  Handler.HandlerVA = 0x1030;
  Try.EHClauseBodies = {{set(0x1030, 2), ret(Pad, number(1))}};
  add({Try, ret(Join, number(2))});
  auto S = dispatch({Stop}, {ret(Pad, number(2))});
  add({S, ret(Pad, number(3))});
  auto &Other = S.Cases.emplace_back();
  Other.Value = 2;
  Other.Body = {jump(0x1030, Join)};
  add({S, set(Pad, 3), Result});

  // Enter directly on the transfer rather than its condition.
  S = dispatch({ret(0x1020, number(3))}, {jump(Pad, Join)});
  add({stmt(StmtKind::If, 0x1000, {S}), Result});
  Cases.push_back({{stmt(StmtKind::If, 0x1000, {S}), Result}, Join});
  add({stmt(StmtKind::If, 0x1000, {ret(0x1010, number(2)), set(0x1020, 7)}),
       stmt(StmtKind::If, 0x1030, {jump(Pad, 0x1020)}), Result});

  // Two copies of a return tail. The pad can skip the first definition.
  auto Temp = variable(1);
  Temp->Var.Kind = MedVar::Temp;
  auto A = set(0x1030, 3), B = set(0x1050, 7);
  A.Dst = B.Dst = Temp;
  add({stmt(StmtKind::If, 0x1010, {A, ret(Pad, Temp)}), B, ret(Join, Temp)});

  // Copying the return tail preserves the result but duplicates the
  // dispatcher's assignment. Check its multiplicity as well.
  Cases.push_back(
      {{jump(0x1010, Pad), ret(0x1020, number(5)), set(Pad, 7), Result},
       Pad,
       true});
  return Cases;
}

using Entries = std::set<va_t>;
struct Rewrite {
  const char *Name;
  std::function<void(HighFunc &, const Entries &)> Run;
};

const std::vector<Rewrite> &rewrites() {
  static const std::vector<Rewrite> All = {
#define ON_BODY(Name)                                                          \
  {                                                                            \
    #Name, [](HighFunc &F, const Entries &E) { Name(F.Body, E); }              \
  }
#define ON_FUNCTION(Name)                                                      \
  {                                                                            \
    #Name, [](HighFunc &F, const Entries &E) { Name(F, E); }                   \
  }
      ON_BODY(hoistTryExitJumps),
      ON_BODY(groupSwitchCases),
      ON_BODY(flattenBlocks),
      ON_BODY(duplicateSmallJumpTails),
      ON_BODY(dropJumpsToTheNextStatement),
      ON_BODY(busiestExitFollowsTheSwitch),
      ON_BODY(breakToTheLoopFollow),
      ON_BODY(rotateLoopsToTheirEntry),
      ON_BODY(hoistLoopExitTests),
      ON_BODY(moveLoopTailsToTheirBreak),
      ON_BODY(moveSwitchTailsToTheirExit),
      ON_BODY(absorbSwitchRangeGuards),
      ON_BODY(unwrapLoopsThatNeverRepeat),
      ON_BODY(loopsForArmsJumpingBack),
      ON_BODY(loopsForNestedJumpsBack),
      ON_BODY(loopJumpsAsBreakAndContinue),
      ON_BODY(foldTempsInReturnTails),
      ON_BODY(loopifyTrailingArmBodies),
      ON_BODY(hoistSharedArmTails),
      ON_FUNCTION(invertSkipGotos),
      ON_FUNCTION(sinkJoinDefaultsLate),
      ON_FUNCTION(elseArmsForFallthroughJumps),
      ON_FUNCTION(mergeJumpsIntoNextIfArms),
#undef ON_BODY
#undef ON_FUNCTION
      {"duplicateSmallReturnTails",
       [](HighFunc &F, const Entries &E) {
         duplicateSmallReturnTails(F.Body, /*PrintedSize=*/true, E);
       }},
      {"reduceSingleUseGotos",
       [](HighFunc &F, const Entries &E) {
         reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true, E);
       }},
      {"structureIfElse",
       [](HighFunc &F, const Entries &E) {
         structureIfElse(F, 10, nullptr, E);
       }},
  };
  return All;
}

/// How many bodies a rewrite changed, and how often hiding a pad changed
/// its observable behavior or duplicated its protected assignment.
struct Tally {
  unsigned Changed = 0, Broke = 0, Duplicated = 0;
};

void expectTold(const std::map<std::string, Tally> &Tallies) {
  for (const auto &[Name, Of] : Tallies) {
    std::cout << Name << ' ' << Of.Changed << ' ' << Of.Broke << ' '
              << Of.Duplicated << '\n';
    EXPECT_NE(Of.Changed, 0u) << Name << " rewrote no body";
    if (Name == "duplicateSmallReturnTails") {
      // Copies of a pure suffix have the same result at either site.
      EXPECT_NE(Of.Duplicated, 0u) << Name;
    } else {
      EXPECT_NE(Of.Broke, 0u)
          << Name << " did not exercise the dispatcher entry guard";
    }
  }
}

TEST(HighDispatcherEntries, EachRewriteKeepsWhatRunsFromAPad) {
  std::map<std::string, Tally> Tallies;
  const auto Examples = entryExamples();
  for (size_t I = 0; I < Examples.size(); ++I) {
    const auto &[Before, Pad, SingleAssignment] = Examples[I];
    const ReferenceRuns Expected(Before, {Pad});
    for (const Rewrite &R : rewrites()) {
      SCOPED_TRACE(R.Name);
      SCOPED_TRACE(I);
      HighFunc With, Without;
      With.Entry = Without.Entry = 0x1000;
      With.Body = entryExamples()[I].Before;
      Without.Body = entryExamples()[I].Before;
      R.Run(With, {Pad});
      R.Run(Without, {});
      ASSERT_EQ(Expected.difference(With.Body), "") << printed(With.Body);
      Tally &Of = Tallies[R.Name];
      Of.Changed += printed(With.Body) != printed(Before);
      Of.Broke += Expected.breaksOnlyPad(Without.Body);
      if (SingleAssignment) {
        auto Assignments = [](const HighFunc &F) {
          unsigned Count = 0;
          walkStmts(F.Body, [&](const HighStmt &S) {
            Count += S.Kind == StmtKind::Assign;
          });
          return Count;
        };
        EXPECT_EQ(Assignments(With), 1u);
        Of.Duplicated += Assignments(Without) > 1;
      }
    }
  }
  for (unsigned Seed = 1; Seed <= 20000; ++Seed) {
    const Program P(Seed);
    const ReferenceRuns Expected(P.Body, P.Pads);
    const std::string Original = printed(P.Body);
    for (const Rewrite &R : rewrites()) {
      HighFunc Told;
      Told.Entry = 0x1000;
      HighFunc Untold;
      Untold.Entry = Told.Entry;
      Told.Body = Program(Seed).Body;
      Untold.Body = Program(Seed).Body;
      R.Run(Told, P.Pads);
      Tally &Of = Tallies[R.Name];
      Of.Changed += printed(Told.Body) != Original;
      ASSERT_EQ(Expected.difference(Told.Body), "")
          << R.Name << ", seed " << Seed << ", pads "
          << testing::PrintToString(P.Pads) << "\n"
          << printed(P.Body) << "-->\n"
          << printed(Told.Body);
      R.Run(Untold, {});
      Of.Broke += Expected.breaksOnlyPad(Untold.Body);
    }
  }
  expectTold(Tallies);
}

TEST(HighDispatcherEntries,
     ACopyCannotMoveAcrossAFaultThatReadsItsDestination) {
  for (const auto Op : {NdOp::INT_DIV, NdOp::INT_ADD}) {
    SCOPED_TRACE(ndOpName(Op));
    HighFunc F;
    auto Set = [&](int Id, ExprPtr Value) {
      HighStmt &S = F.Body.emplace_back();
      S.Kind = StmtKind::Assign;
      S.Dst = variable(Id);
      S.Val = std::move(Value);
      S.Addr = 0x1000 + F.Body.size();
    };
    Set(1, number(6));
    Set(2, number(7));
    Set(3, HighExpr::makeBinop(Op, number(77), variable(Input)));
    Set(1, variable(2));
    auto &Ret = F.Body.emplace_back();
    Ret.Kind = StmtKind::Return;
    Ret.RetVal = variable(3);
    auto &Pad = F.Body.emplace_back();
    Pad.Kind = StmtKind::Return;
    Pad.RetVal = variable(1);
    Pad.Addr = 0x1040;
    auto &Info = F.ExceptionMetadata.emplace().Itanium.emplace();
    Info.IsCallSiteAddressForm = true;
    auto &Site = Info.CallSites.emplace_back();
    Site.GuardedRange = {0x1003, 0x1004};
    Site.LandingPadVA = Pad.Addr;
    EXPECT_EQ(foldCopiesIntoDefinitions(F), Op == NdOp::INT_ADD);
    EXPECT_EQ(F.Body[1].Dst->Var.Id, Op == NdOp::INT_ADD ? 1 : 2);
  }
}

TEST(HighDispatcherEntries, TheOtherArmOfAThrowKeepsItsBlockAndEntry) {
  HighStmt Throw;
  Throw.Kind = StmtKind::Call;
  Throw.Addr = 0x1010;
  Throw.CallExpr = HighExpr::makeCall("_CxxThrowException", 0x5000, {});
  HighStmt Set;
  Set.Kind = StmtKind::Assign;
  Set.Addr = 0x1030;
  Set.Dst = variable(1);
  Set.Val = number(7);
  HighStmt Block;
  Block.Kind = StmtKind::Block;
  Block.Addr = 0x1020;
  Block.Body = {Set};
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = 0x1000;
  Branch.Cond = variable(Input);
  Branch.Body = {Throw};
  Branch.ElseBody = {Block};
  HighStmt Ret;
  Ret.Kind = StmtKind::Return;
  Ret.Addr = 0x1040;
  Ret.RetVal = variable(1);
  HighFunc F;
  F.Entry = Branch.Addr;
  F.Body = {Branch, Ret};
  structureIfElse(F, 10, nullptr, {Block.Addr});
  Machine After(F.Body);
  EXPECT_EQ(After.run(0), std::vector<uint64_t>({7}));
  ASSERT_TRUE(After.holds(Block.Addr));
  EXPECT_EQ(After.run(1, Block.Addr), std::vector<uint64_t>({7}));
}

TEST(HighDispatcherEntries, EachValueRewriteKeepsWhatAPadReads) {
  struct ValueRewrite {
    const char *Name;
    std::function<void(HighFunc &)> Run;
    bool Renamed = false;
  };
  const std::vector<ValueRewrite> Rewrites = {
      {"foldCopiesIntoDefinitions",
       [](HighFunc &F) { foldCopiesIntoDefinitions(F); }},
      {"coalesceHighPhiCopies", [](HighFunc &F) { coalesceHighPhiCopies(F); },
       true},
      {"eliminateHighDeadPhiCopies",
       [](HighFunc &F) { eliminateHighDeadPhiCopies(F); }},
      {"eliminateUnusedValues", [](HighFunc &F) { eliminateUnusedValues(F); }},
      {"postRenameCleanup", [](HighFunc &F) { postRenameCleanup(F); }},
  };
  std::map<std::string, Tally> Tallies;
  for (unsigned Seed = 1; Seed <= 40000; ++Seed) {
    const Program P(Seed, /*Values=*/true);
    const ReferenceRuns Expected(P.Body, P.Pads, /*FirstRaise=*/1);
    const std::string Original = printed(P.Body);
    const std::string Renamed =
        printed(Program(Seed, /*Values=*/true, /*Renamed=*/true).Body);
    HighFunc Untold;
    Untold.Entry = 0xff0;
    HighFunc Told = Untold;
    auto &EH = Told.ExceptionMetadata.emplace();
    EH.Personality = ExceptionPersonality::GxxPersonalityV0;
    EH.Itanium.emplace();
    EH.Itanium->IsCallSiteAddressForm = true;
    for (const va_t Pad : P.Pads) {
      ItaniumCallSite Site;
      Site.GuardedRange = {0xff0, 0x2000};
      Site.LandingPadVA = Pad;
      EH.Itanium->CallSites.push_back(Site);
    }
    for (const ValueRewrite &R : Rewrites) {
      HighFunc With = Told, Without = Untold;
      // Coalescing works on renamed locals and rewrites shared expressions
      // in place. Generate independent trees so neither run can change the
      // original or the other run's input.
      With.Body = Program(Seed, /*Values=*/true, R.Renamed).Body;
      Without.Body = Program(Seed, /*Values=*/true, R.Renamed).Body;
      const auto &Before = R.Renamed ? Renamed : Original;
      R.Run(With);
      Tally &Of = Tallies[R.Name];
      Of.Changed += printed(With.Body) != Before;
      ASSERT_EQ(Expected.difference(With.Body), "")
          << R.Name << ", seed " << Seed << ", pads "
          << testing::PrintToString(P.Pads) << "\n"
          << Before << "-->\n"
          << printed(With.Body);
      R.Run(Without);
      Of.Broke += Expected.breaksOnlyPad(Without.Body);
    }
  }
  expectTold(Tallies);
}

} // namespace
