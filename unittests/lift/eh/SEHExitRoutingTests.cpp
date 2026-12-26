//===- SEHExitRoutingTests.cpp - Exits of filled __finally clauses -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Once a `__finally` clause holds its termination handler, C runs it for
/// every way out of the `__try`; the machine runs the handler for an exception
/// and for a local unwind alone, and leaves any other way through code of its
/// own.  attachSEHFinallyBodies has to say which is which.  Generated
/// functions nest `__try`s and leave them every way a compiler does: off the
/// end, by jumps forward and back, by `break`, `continue` and `return`, by
/// local unwinds that run all of the handlers on the way or only the outer
/// ones.  Each runs twice on the same inputs, as the machine runs what
/// HighIR says before the handlers move, and as C runs it after; both must do
/// the same things in the same order.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/SEHFinallyBodies.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using namespace neverd;

constexpr va_t ParentVA = 0x140001000;
constexpr va_t HandlerVA = 0x140100000;
constexpr va_t MarkVA = 0x140200000;
constexpr va_t TestVA = 0x140300000;
constexpr va_t ValueVA = 0x140400000;
constexpr va_t CellVA = 0x140500000;
constexpr unsigned Cells = 3;

ExprPtr number(uint64_t Value) {
  ExprPtr E = HighExpr::makeConst(Value, 4, ConstantAddressProvenance::Scalar);
  E->Type = NdType::makeInt(4);
  return E;
}

ExprPtr callOf(va_t Entry, std::vector<ExprPtr> Args = {}) {
  ExprPtr E = HighExpr::makeCall("f_" + std::to_string(Entry & 0xfffff), Entry,
                                 std::move(Args));
  E->Type = NdType::makeInt(4);
  return E;
}

ExprPtr cell(unsigned Index) {
  ExprPtr Address = HighExpr::makeConst(CellVA + Index * 4, 8);
  Address->Type = NdType::makePtr(NdType::makeInt(4));
  return HighExpr::makeLoad(std::move(Address), NdType::makeInt(4));
}

/// The state both runs start from and the choices both make.
struct Input {
  uint64_t Seed = 0;
  /// The event that raises an exception, if one does.
  std::optional<unsigned> RaiseAt;
};

/// What one program did, up to a limit both runs share.
struct Trace {
  std::vector<std::string> Events;
  /// What the run met that no program may do.
  std::string Error;
};

constexpr unsigned MaxEvents = 120;

/// Runs a function's HighIR.
class Runner {
public:
  enum class Rules {
    /// Before the handlers move: a jump out of a `__try` runs nothing, the
    /// explicit calls run the handlers of a local unwind, and the runtime runs
    /// a handler for an exception.
    Machine,
    /// After: a filled clause runs for every way out.
    C,
  };

  Runner(const HighFunc &Parent, const std::map<va_t, HighFunc> &Handlers,
         Rules How, const Input &In)
      : Parent(Parent), Handlers(Handlers), How(How), In(In), Choices(In.Seed) {
    for (unsigned I = 0; I < Cells; ++I)
      Memory[CellVA + I * 4] = 100 + I;
    label(Parent.Body);
  }

  Trace run() {
    const Flow End = list(Parent.Body);
    if (!full()) {
      if (End.K == Flow::Jump)
        Out.Error = "a jump lands nowhere";
      else if (End.K == Flow::Leave || End.K == Flow::Break ||
               End.K == Flow::Continue)
        Out.Error = "a statement leaves nothing";
      Out.Events.push_back(End.K == Flow::Raise ? "raises out"
                           : Result ? "returns " + std::to_string(*Result)
                                    : "returns");
    }
    return std::move(Out);
  }

private:
  struct Flow {
    enum Kind { Next, Jump, Leave, Break, Continue, Return, Raise, Stop } K;
    va_t To = 0;
    /// The jump runs the filled clauses it leaves, as the machine ran those
    /// handlers for it, or runs them for a jump out of a handler.
    bool Unwinds = false;
    /// The handler that raised or jumped, which an exit had called.  Its scope
    /// is over, and so are those inside it.
    va_t From = 0;
  };

  const HighFunc &Parent;
  const std::map<va_t, HighFunc> &Handlers;
  Rules How;
  Input In;
  std::mt19937_64 Choices;
  std::map<va_t, uint64_t> Memory;
  std::map<VarKey, uint64_t> Vars;
  /// C has one label for an address, where the first statement of the function
  /// that has it is.
  std::map<va_t, const HighStmt *> Labels;
  /// The abnormal flag of the clause or handler at hand.
  std::vector<uint64_t> Abnormal;
  unsigned Made = 0;
  bool Raised = false;
  /// What the last `return` gives back.
  std::optional<uint64_t> Result;
  Trace Out;

  bool full() const {
    return Out.Events.size() >= MaxEvents || !Out.Error.empty();
  }

  void label(const std::vector<HighStmt> &Stmts) {
    walkStmts(Stmts, [&](const HighStmt &S) {
      if (S.Addr)
        Labels.emplace(S.Addr, &S);
    });
  }

  void event(std::string What) {
    if (full())
      return;
    Out.Events.push_back(std::move(What));
    Raised = Raised || (In.RaiseAt && Made == *In.RaiseAt);
    ++Made;
  }

  uint64_t value(const ExprPtr &E) {
    if (!E) {
      Out.Error = "an expression is missing";
      return 0;
    }
    switch (E->Kind) {
    case ExprKind::Const:
      return E->ConstVal;
    case ExprKind::Var:
      if (E->Var.Kind == MedVar::Param)
        return Abnormal.empty() ? 0 : Abnormal.back();
      return Vars[varKey(E->Var)];
    case ExprKind::Load:
      return Memory[E->Operands[0]->ConstVal];
    case ExprKind::Cast:
    case ExprKind::BitCast:
      return value(E->Operands[0]);
    case ExprKind::UnaryOp:
      if (E->Op == NdOp::BOOL_NOT)
        return !value(E->Operands[0]);
      return value(E->Operands[0]);
    case ExprKind::Call: {
      if (E->CallTarget == "AbnormalTermination") {
        if (Abnormal.empty())
          Out.Error = "the flag is read outside a clause";
        return Abnormal.empty() ? 0 : Abnormal.back();
      }
      if (E->CallAddr >= TestVA && E->CallAddr < ValueVA) {
        const uint64_t Taken = Choices() % 5 < 2;
        event("test " + std::to_string(E->CallAddr - TestVA) + " " +
              std::to_string(Taken));
        return Taken;
      }
      event("value " + std::to_string(E->CallAddr - ValueVA));
      return E->CallAddr - ValueVA;
    }
    case ExprKind::BinOp: {
      const uint64_t A = value(E->Operands[0]);
      if (E->Op == NdOp::BOOL_OR)
        return A || value(E->Operands[1]);
      if (E->Op == NdOp::BOOL_AND)
        return A && value(E->Operands[1]);
      const uint64_t B = value(E->Operands[1]);
      switch (E->Op) {
      case NdOp::INT_EQUAL:
        return A == B;
      case NdOp::INT_NOTEQUAL:
        return A != B;
      default:
        break;
      }
      [[fallthrough]];
    }
    default:
      Out.Error = "an expression this cannot run";
      return 0;
    }
  }

  /// One termination handler, as the runtime or an exit calls it.
  Flow handler(va_t Entry, uint64_t Flag) {
    const auto It = Handlers.find(Entry);
    if (It == Handlers.end()) {
      event("handler " + std::to_string(Entry - HandlerVA) + " " +
            std::to_string(Flag));
      return Raised ? raise() : Flow{Flow::Next};
    }
    // A function's labels are its own.
    std::map<va_t, const HighStmt *> Own;
    std::swap(Own, Labels);
    label(It->second.Body);
    const Flow End = clause(It->second.Body, Flag);
    std::swap(Own, Labels);
    return End;
  }

  Flow clause(const std::vector<HighStmt> &Body, uint64_t Flag) {
    const std::optional<uint64_t> Kept = Result;
    Abnormal.push_back(Flag);
    const Flow End = list(Body);
    Abnormal.pop_back();
    Result = Kept;
    return End.K == Flow::Return ? Flow{Flow::Next} : End;
  }

  Flow raise() {
    Raised = false;
    return {Flow::Raise};
  }

  Flow list(const std::vector<HighStmt> &Stmts) {
    // Once an exit has run handlers it is where it goes, out of their scopes.
    va_t Over = 0;
    for (size_t I = 0; I < Stmts.size();) {
      if (full())
        return {Flow::Stop};
      Flow End = statement(Stmts[I]);
      if (End.K == Flow::Raise && !End.From)
        End.From = Over;
      const ExprPtr &Call = Stmts[I].CallExpr;
      if (How == Rules::Machine)
        Over = Stmts[I].Kind == StmtKind::Call && callsHandler(Call)
                   ? Call->CallAddr
                   : Over;
      if (End.K == Flow::Jump) {
        const auto At = Labels.find(End.To);
        const auto Here = At == Labels.end()
                              ? Stmts.end()
                              : llvm::find_if(Stmts, [&](const HighStmt &S) {
                                  return &S == At->second;
                                });
        if (Here == Stmts.end())
          return End;
        I = static_cast<size_t>(Here - Stmts.begin());
        Over = 0;
        continue;
      }
      if (End.K != Flow::Next)
        return End;
      ++I;
    }
    return {Flow::Next};
  }

  /// Whether the call \p E runs a handler, for a local unwind.
  bool callsHandler(const ExprPtr &E) const {
    return E && E->Kind == ExprKind::Call && E->CallAddr >= HandlerVA &&
           E->CallAddr < MarkVA;
  }

  Flow statement(const HighStmt &S) {
    switch (S.Kind) {
    case StmtKind::Nop:
      return {Flow::Next};
    case StmtKind::Block:
      return list(S.Body);
    case StmtKind::Call:
    case StmtKind::ExprStmt: {
      const ExprPtr &E = S.Kind == StmtKind::Call ? S.CallExpr : S.Val;
      if (callsHandler(E)) {
        Flow End = handler(E->CallAddr, value(E->Operands[0]));
        // To C it is a call like any other.
        if (How == Rules::Machine && End.K != Flow::Next && !End.From)
          End.From = E->CallAddr;
        return End;
      }
      if (E && E->IsLocalUnwind)
        return {Flow::Jump, E->Operands[1]->ConstVal, true};
      if (E && E->Kind == ExprKind::Call && E->CallAddr >= MarkVA &&
          E->CallAddr < TestVA)
        event("mark " + std::to_string(E->CallAddr - MarkVA));
      else
        value(E);
      return Raised ? raise() : Flow{Flow::Next};
    }
    case StmtKind::Assign: {
      const uint64_t V = value(S.Val);
      if (Raised)
        return raise();
      Vars[varKey(S.Dst->Var)] = V;
      return {Flow::Next};
    }
    case StmtKind::Store: {
      const uint64_t V = value(S.StoreVal);
      Memory[S.StoreAddr->ConstVal] = V;
      event("store " + std::to_string(S.StoreAddr->ConstVal - CellVA) + " " +
            std::to_string(V));
      return Raised ? raise() : Flow{Flow::Next};
    }
    case StmtKind::If:
    case StmtKind::IfElse: {
      const uint64_t Taken = value(S.Cond);
      if (Raised)
        return raise();
      return list(Taken ? S.Body : S.ElseBody);
    }
    case StmtKind::While:
      for (;;) {
        if (full())
          return {Flow::Stop};
        const uint64_t Taken = value(S.Cond);
        if (Raised)
          return raise();
        if (!Taken)
          return {Flow::Next};
        const Flow End = list(S.Body);
        if (End.K == Flow::Break)
          return {Flow::Next};
        if (End.K != Flow::Next && End.K != Flow::Continue)
          return End;
      }
    case StmtKind::Goto:
      if (S.LeavesTry)
        return {Flow::Leave};
      return {Flow::Jump, S.GotoTarget, S.AbnormalExit};
    case StmtKind::Break:
      return {Flow::Break, 0, S.AbnormalExit};
    case StmtKind::Continue:
      return {Flow::Continue, 0, S.AbnormalExit};
    case StmtKind::Return: {
      Result.reset();
      if (S.RetVal)
        Result = value(S.RetVal);
      return Raised ? raise() : Flow{Flow::Return, 0, S.AbnormalExit};
    }
    case StmtKind::SEHTry:
      return tryStatement(S);
    default:
      Out.Error = "a statement this cannot run";
      return {Flow::Stop};
    }
  }

  Flow tryStatement(const HighStmt &S) {
    const HighEHClause &Clause = S.EHClauses.front();
    Flow End = list(S.Body);
    if (End.K == Flow::Stop || full())
      return {Flow::Stop};
    // The dispatcher works through the scopes, from the handler's on.
    const bool Dispatched =
        End.K == Flow::Raise ||
        (How == Rules::Machine && End.K == Flow::Jump && End.Unwinds);
    if (Dispatched && End.From) {
      if (End.From == Clause.FilterOrActionVA)
        End.From = 0;
      return End;
    }
    if (Clause.Kind == HighEHClauseKind::SEHExcept) {
      if (End.K == Flow::Leave)
        return {Flow::Next};
      if (End.K != Flow::Raise)
        return End;
      event("caught");
      Raised = false;
      // An arm without a body goes to its handler.
      if (S.EHClauseBodies.front().empty())
        return {Flow::Jump, Clause.HandlerVA};
      return list(S.EHClauseBodies.front());
    }
    const bool Filled =
        How == Rules::C &&
        Clause.FinallyKind != HighEHClause::FinallyBody::OutOfLine;
    if (Dispatched) {
      const Flow Ran = Filled ? clause(S.EHClauseBodies.front(), 1)
                              : handler(Clause.FilterOrActionVA, 1);
      return Ran.K == Flow::Next ? End : Ran;
    }
    const bool Normal = End.K == Flow::Next || End.K == Flow::Leave;
    // An empty clause runs nothing, whatever way it is left.
    if (Filled && !S.EHClauseBodies.front().empty()) {
      if (!Normal && !End.Unwinds)
        Out.Error = "C runs a clause the machine does not";
      const Flow Ran = clause(S.EHClauseBodies.front(), !Normal);
      if (Ran.K != Flow::Next)
        return Ran;
    }
    return Normal ? Flow{Flow::Next} : End;
  }
};

/// One function with its termination handlers.
struct Program {
  HighFunc Parent;
  /// Those the unit holds; the parent's table names the rest too.
  std::map<va_t, HighFunc> Handlers;
};

class Generator {
public:
  /// With \p Complete, the unit holds every handler, as C needs to run them
  /// where only the runtime does: for an exception or a jump out of another.
  Generator(uint64_t Seed, bool Complete) : Random(Seed), Complete(Complete) {}

  Program make() {
    P.Parent.Name = "parent";
    P.Parent.Entry = ParentVA;
    P.Parent.ReturnType = NdType::makeInt(4);
    OneTarget = pick(2);
    P.Parent.Body = list(4, false);
    HighStmt Last;
    Last.Kind = StmtKind::Return;
    Last.Addr = name();
    Last.RetVal = result();
    P.Parent.Body.push_back(std::move(Last));
    address();
    P.Parent.ExceptionMetadata = table({ParentVA, ParentVA + 0x10000}, Rows);
    return std::move(P);
  }

private:
  /// A handler, by what it does on an abnormal exit and on a normal one.
  struct Work {
    va_t Entry = 0;
    std::vector<HighStmt> Normal;
  };
  /// A `__try` around the code at hand.
  struct Scope {
    /// Null for one with an `__except`.
    const Work *Finally = nullptr;
  };
  /// A list of statements around the code at hand.
  struct Place {
    size_t Depth = 0;
    std::vector<va_t> Labels;
  };

  std::mt19937_64 Random;
  bool Complete;
  Program P;
  std::vector<SEHScopeRecord> Rows;
  std::map<va_t, Work> Works;
  std::vector<Scope> Scopes;
  std::vector<Place> Places;
  /// The `__try`s around the innermost loop.
  std::optional<size_t> LoopDepth;
  /// Most jumps go to one place, each its own way.
  bool OneTarget = false;
  va_t Names = 1;
  unsigned Made = 0, Marks = 0, Tests = 0, Values = 0;

  unsigned pick(unsigned Below) {
    return static_cast<unsigned>(Random() % Below);
  }
  va_t name() { return Names++; }

  static ExceptionFunction table(ExceptionAddressRange Code,
                                 std::vector<SEHScopeRecord> Scopes) {
    ExceptionFunction EH;
    EH.CodeRange = Code;
    EH.Encoding = ExceptionEncoding::X64UnwindV1;
    EH.ParseStatus = ExceptionParseStatus::Complete;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    EH.SEH.emplace();
    EH.SEH->Scopes = std::move(Scopes);
    return EH;
  }

  /// A `__try` that \p Finally ends, without its body yet.
  static HighStmt finallyTry(const Work &Finally) {
    HighStmt Try;
    Try.Kind = StmtKind::SEHTry;
    Try.EHIsReducible = true;
    HighEHClause Clause;
    Clause.Kind = HighEHClauseKind::SEHFinally;
    Clause.FilterOrActionVA = Finally.Entry;
    Try.EHClauses.push_back(Clause);
    Try.EHClauseBodies.emplace_back();
    return Try;
  }
  static SEHScopeRecord finallyRow(const Work &Finally) {
    SEHScopeRecord Row;
    Row.GuardedRange = {ParentVA, ParentVA + 4};
    Row.Kind = SEHScopeKind::Finally;
    Row.FilterOrFinallyVA = Finally.Entry;
    return Row;
  }

  HighStmt mark() {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.Addr = name();
    S.CallExpr = callOf(MarkVA + Marks++);
    return S;
  }
  HighStmt store() {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = name();
    S.StoreAddr = cell(pick(Cells))->Operands[0];
    S.StoreVal = number(pick(100));
    return S;
  }
  ExprPtr test() { return callOf(TestVA + Tests++); }
  /// What a function returns: nothing, a number, memory, or what a call does.
  ExprPtr result() {
    switch (pick(4)) {
    case 0:
      return nullptr;
    case 1:
      return number(pick(100));
    case 2:
      return cell(pick(Cells));
    default:
      return callOf(ValueVA + Values++);
    }
  }

  /// A termination handler and the parent's own copy of its normal work.  One
  /// that is not \p Inside another may hold a `__try` itself.
  const Work &work(bool Inside = false) {
    const unsigned Number = Made++;
    const va_t Entry = HandlerVA + Number * 0x100;
    HighFunc Handler;
    Handler.Name = "handler_" + std::to_string(Number);
    Handler.Entry = Entry;
    Handler.ReturnType = NdType::makeVoid();
    Handler.Params = {
        {"abnormal", NdType::makeInt(4), x86reg::RCX, 0},
        {"frame", NdType::makePtr(NdType::makeVoid()), x86reg::RDX, 1}};
    MedVar Flag;
    Flag.Kind = MedVar::Param;
    Flag.TheArch = Arch::X64;
    Flag.Id = 0;
    Flag.RegOff = x86reg::RCX;
    Flag.Size = 4;
    Flag.RenameTag = -1;
    Work W;
    W.Entry = Entry;
    const auto Do = [&] { return pick(3) ? mark() : store(); };
    // Work behind a jump, for which each copy needs a label of its own.
    const auto Skipping = [&] {
      std::vector<HighStmt> Stmts(1);
      HighStmt &If = Stmts.front();
      If.Kind = StmtKind::If;
      If.Addr = name();
      If.Cond = test();
      Stmts.push_back(Do());
      Stmts.push_back(Do());
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.Addr = name();
      Jump.GotoTarget = Stmts.back().Addr;
      Stmts.front().Body.push_back(std::move(Jump));
      return Stmts;
    };
    const auto Flagged = [&](bool WhenAbnormal, std::vector<HighStmt> Then) {
      HighStmt If;
      If.Kind = StmtKind::If;
      If.Addr = name();
      If.Cond = HighExpr::makeBinop(
          WhenAbnormal ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
          HighExpr::makeVar(Flag, NdType::makeInt(4)), number(0));
      If.Cond->Type = NdType::makeInt(1);
      If.Body = std::move(Then);
      return If;
    };
    const auto Always = [&](std::vector<HighStmt> Stmts) {
      llvm::append_range(W.Normal, Stmts);
      llvm::append_range(Handler.Body, Stmts);
    };
    bool Held = true;
    // One more ends the unwinding itself, by a jump past its own `__try`.
    if (Complete && !pick(6)) {
      const Place &To = Places[pick(static_cast<unsigned>(Places.size()))];
      HighStmt Unwind;
      Unwind.Kind = StmtKind::Call;
      Unwind.Addr = name();
      Unwind.CallExpr = HighExpr::makeCall(
          "_local_unwind", 0,
          {number(0),
           number(To.Labels[pick(static_cast<unsigned>(To.Labels.size()))])});
      Unwind.CallExpr->IsLocalUnwind = true;
      HighStmt If;
      If.Kind = StmtKind::If;
      If.Addr = name();
      If.Cond = test();
      If.Body.push_back(std::move(Unwind));
      Handler.Body.push_back(Flagged(true, {If}));
    }
    switch (pick(Inside ? 10 : 12)) {
    case 0:
      Handler.Body.push_back(Flagged(true, {Do()}));
      break;
    case 1:
      Always({Do()});
      break;
    case 2:
      Handler.Body.push_back(Flagged(true, {Do()}));
      Always({Do()});
      break;
    case 3:
      Always({Do()});
      Handler.Body.push_back(Flagged(true, {Do()}));
      break;
    case 4: {
      const HighStmt Else = Do();
      W.Normal.push_back(Else);
      Handler.Body.push_back(Flagged(true, {Do()}));
      Handler.Body.push_back(Flagged(false, {Else}));
      break;
    }
    case 5: {
      const HighStmt Else = Do();
      W.Normal.push_back(Else);
      Handler.Body.push_back(Flagged(false, {Else}));
      break;
    }
    case 6:
      break;
    case 7:
      Always(Skipping());
      break;
    case 8:
      Handler.Body.push_back(Flagged(true, Skipping()));
      break;
    case 10:
    case 11: {
      const Work &Finally = work(/*Inside=*/true);
      std::vector<HighStmt> Stmts = {finallyTry(Finally)};
      Stmts.front().Addr = name();
      Stmts.front().Body = pick(2) ? Skipping() : std::vector{Do()};
      copyInline(Finally, Stmts);
      Rows.push_back(finallyRow(Finally));
      Handler.ExceptionMetadata =
          table({Entry, Entry + 0x100}, {finallyRow(Finally)});
      if (pick(2))
        Always(std::move(Stmts));
      else
        Handler.Body.push_back(Flagged(true, std::move(Stmts)));
      break;
    }
    default:
      Held = Complete;
      break;
    }
    HighStmt End;
    End.Kind = StmtKind::Return;
    End.Addr = name();
    Handler.Body.push_back(std::move(End));
    if (Held)
      P.Handlers.emplace(Entry, std::move(Handler));
    return Works.emplace(Entry, std::move(W)).first->second;
  }

  /// The parent's own copy of a handler's normal work, at new addresses.
  void copyInline(const Work &W, std::vector<HighStmt> &To) {
    std::vector<HighStmt> Copy = W.Normal;
    std::map<va_t, va_t> Named;
    walkStmts(Copy, [&](HighStmt &S) { S.Addr = Named[S.Addr] = name(); });
    walkStmts(Copy, [&](HighStmt &S) {
      if (S.Kind == StmtKind::Goto)
        S.GotoTarget = Named.at(S.GotoTarget);
    });
    llvm::append_range(To, Copy);
  }

  /// A statement of a list around the code at hand, and that list's depth.
  std::pair<size_t, va_t> anyLabel() {
    if (OneTarget && pick(4))
      return {Places.front().Depth, Places.front().Labels.back()};
    const Place &To = Places[pick(static_cast<unsigned>(Places.size()))];
    return {To.Depth, To.Labels[pick(static_cast<unsigned>(To.Labels.size()))]};
  }

  /// A way out of the code at hand, with what the machine runs on the way.
  std::vector<HighStmt> exit() {
    std::vector<HighStmt> Stmts;
    HighStmt Jump;
    Jump.Addr = name();
    size_t Reached = 0;
    const unsigned Way = pick(10);
    if (Way == 0) {
      Jump.Kind = StmtKind::Return;
      Jump.RetVal = result();
    } else if (Way < 3 && LoopDepth) {
      Jump.Kind = pick(2) ? StmtKind::Break : StmtKind::Continue;
      Reached = *LoopDepth;
    } else {
      Jump.Kind = StmtKind::Goto;
      std::tie(Reached, Jump.GotoTarget) = anyLabel();
    }
    // The runtime takes it out of some `__try`s, code of the parent's own out
    // of those inside and around them.
    size_t Unwound = Reached, Resumed = Reached;
    if (const unsigned Crossed =
            static_cast<unsigned>(Scopes.size() - Reached)) {
      Unwound += std::min<unsigned>(pick(2 * Crossed + 1), Crossed);
      Resumed +=
          pick(3) ? 0 : pick(static_cast<unsigned>(Unwound - Reached) + 1);
    }
    const auto CopyOut = [&](size_t From, size_t To) {
      const size_t Before = Stmts.size();
      while (From-- > To)
        if (Scopes[From].Finally)
          copyInline(*Scopes[From].Finally, Stmts);
      return Stmts.size() != Before;
    };
    CopyOut(Scopes.size(), Unwound);
    MedSEHLocalUnwindExit Exit;
    Exit.CallAddr = name();
    for (size_t I = Unwound; I-- > Resumed;) {
      if (!Scopes[I].Finally)
        continue;
      HighStmt Run;
      Run.Kind = StmtKind::Call;
      Run.Addr = Exit.CallAddr;
      Run.CallExpr = callOf(Scopes[I].Finally->Entry, {number(1), number(0)});
      Run.CallExpr->CallSiteAddr = Exit.CallAddr;
      Stmts.push_back(std::move(Run));
      Exit.Handlers.push_back({Scopes[I].Finally->Entry, 0});
    }
    // Work of an outer handler's after the calls leaves them calls of the C,
    // which an exception out of one reaches another way.
    const size_t Calls = Stmts.size();
    if (CopyOut(Resumed, Reached) && Complete && !Exit.Handlers.empty())
      Stmts.resize(Calls);
    const bool Lands = Stmts.size() == Calls && Jump.Kind == StmtKind::Goto;
    Exit.Target = Lands ? Jump.GotoTarget : name();
    if (!Exit.Handlers.empty())
      P.Parent.SEHLocalUnwindExits.push_back(std::move(Exit));
    Stmts.push_back(std::move(Jump));
    return Stmts;
  }

  std::vector<HighStmt> list(unsigned Depth, bool InTry) {
    const unsigned Count = 1 + pick(4);
    // A jump may name any statement of a list around it.
    Places.push_back({Scopes.size(), {}});
    for (unsigned I = 0; I < Count; ++I)
      Places.back().Labels.push_back(name());
    const std::vector<va_t> Labels = Places.back().Labels;
    std::vector<HighStmt> Stmts;
    for (unsigned I = 0; I < Count; ++I) {
      const size_t First = Stmts.size();
      const unsigned What = pick(12);
      if (Depth && What < 5)
        tryAround(Depth - 1, Stmts);
      else if (What < 8 && InTry) {
        HighStmt If;
        If.Kind = StmtKind::If;
        If.Cond = test();
        If.Body = exit();
        Stmts.push_back(std::move(If));
      } else if (Depth && What == 8) {
        HighStmt If;
        If.Kind = StmtKind::IfElse;
        If.Cond = test();
        If.Body = list(Depth - 1, InTry);
        If.ElseBody = list(Depth - 1, InTry);
        Stmts.push_back(std::move(If));
      } else if (Depth && What == 9) {
        HighStmt Loop;
        Loop.Kind = StmtKind::While;
        Loop.Cond = test();
        const std::optional<size_t> Outer = LoopDepth;
        LoopDepth = Scopes.size();
        Loop.Body = list(Depth - 1, InTry);
        LoopDepth = Outer;
        Stmts.push_back(std::move(Loop));
      } else {
        Stmts.push_back(pick(4) ? mark() : store());
      }
      Stmts[First].Addr = Labels[I];
    }
    // An exit may stand at the end of a list, with nothing after it.
    if (InTry && !pick(4))
      llvm::append_range(Stmts, exit());
    Places.pop_back();
    return Stmts;
  }

  void tryAround(unsigned Depth, std::vector<HighStmt> &To) {
    HighStmt Try;
    const Work *Finally = nullptr;
    if (pick(5)) {
      Finally = &work();
      Try = finallyTry(*Finally);
      Rows.push_back(finallyRow(*Finally));
    } else {
      Try.Kind = StmtKind::SEHTry;
      Try.EHIsReducible = true;
      HighEHClause Clause;
      Clause.Kind = HighEHClauseKind::SEHExcept;
      if (pick(3)) {
        Try.EHClauseBodies.push_back(list(Depth, !Scopes.empty()));
        Clause.HandlerVA = Try.EHClauseBodies.front().front().Addr;
      } else {
        Try.EHClauseBodies.emplace_back();
        Clause.HandlerVA = anyLabel().second;
      }
      Try.EHClauses.push_back(Clause);
    }
    Scopes.push_back({Finally});
    Try.Body = list(Depth, true);
    Scopes.pop_back();
    To.push_back(std::move(Try));
    if (Finally)
      copyInline(*Finally, To);
  }

  /// Give every statement the address it prints at, in order.
  void address() {
    std::map<va_t, va_t> Named;
    va_t Next = ParentVA;
    walkStmts(P.Parent.Body, [&](HighStmt &S) {
      const auto [It, New] = Named.try_emplace(S.Addr, Next + 4);
      if (New)
        Next += 4;
      S.Addr = It->second;
    });
    const auto Moved = [&](va_t Name) {
      const auto It = Named.find(Name);
      return It == Named.end() ? Next + 4 * Name : It->second;
    };
    walkStmts(P.Parent.Body, [&](HighStmt &S) {
      if (S.Kind == StmtKind::Goto)
        S.GotoTarget = Moved(S.GotoTarget);
      if (S.CallExpr && S.CallExpr->CallSiteAddr)
        S.CallExpr->CallSiteAddr = Moved(S.CallExpr->CallSiteAddr);
      for (HighEHClause &Clause : S.EHClauses)
        if (Clause.HandlerVA)
          Clause.HandlerVA = Moved(Clause.HandlerVA);
    });
    for (MedSEHLocalUnwindExit &Exit : P.Parent.SEHLocalUnwindExits) {
      Exit.CallAddr = Moved(Exit.CallAddr);
      Exit.Target = Moved(Exit.Target);
    }
    for (auto &[Entry, Handler] : P.Handlers)
      walkStmts(Handler.Body, [&](HighStmt &S) {
        if (!S.CallExpr || !S.CallExpr->IsLocalUnwind)
          return;
        va_t &Target = S.CallExpr->Operands[1]->ConstVal;
        Target = Moved(Target);
        P.Parent.SEHHandlerUnwindTargets.insert(Target);
      });
  }
};

struct Outcome {
  size_t Programs = 0;
  size_t Runs = 0;
  size_t Filled = 0;
  size_t Routed = 0;
};

std::string joined(const Trace &T) {
  std::string Text;
  for (const std::string &Event : T.Events)
    Text += "  " + Event + "\n";
  return Text + (T.Error.empty() ? "" : "  error: " + T.Error + "\n");
}

/// \p Stmts as an outline, for a failure's message.
void outline(const std::vector<HighStmt> &Stmts, unsigned Indent,
             std::string &Text) {
  const auto Hex = [](va_t A) {
    char Buffer[32];
    std::snprintf(Buffer, sizeof(Buffer), "%llx",
                  static_cast<unsigned long long>(A));
    return std::string(Buffer);
  };
  std::function<std::string(const ExprPtr &)> Expr =
      [&](const ExprPtr &E) -> std::string {
    if (!E)
      return "";
    switch (E->Kind) {
    case ExprKind::Const:
      return std::to_string(E->ConstVal);
    case ExprKind::Var:
      return "v" + std::to_string(E->Var.Id);
    case ExprKind::Load:
      return "cell" + std::to_string((E->Operands[0]->ConstVal - CellVA) / 4);
    case ExprKind::Call: {
      const std::pair<va_t, const char *> Bases[] = {{ValueVA, "value"},
                                                     {TestVA, "test"},
                                                     {MarkVA, "mark"},
                                                     {HandlerVA, "handler"}};
      for (const auto &[Base, Name] : Bases)
        if (E->CallAddr >= Base)
          return Name + std::to_string(E->CallAddr - Base) + "()";
      return E->CallTarget + "()";
    }
    default: {
      std::string All = "(op" + std::to_string(static_cast<int>(E->Op));
      for (const ExprPtr &Operand : E->Operands)
        All += " " + Expr(Operand);
      return All + ")";
    }
    }
  };
  for (const HighStmt &S : Stmts) {
    const std::string Pad(Indent * 2, ' ');
    Text += Hex(S.Addr) + ":" + Pad;
    switch (S.Kind) {
    case StmtKind::Call:
      Text += Expr(S.CallExpr) + "\n";
      break;
    case StmtKind::ExprStmt:
      Text += Expr(S.Val) + "\n";
      break;
    case StmtKind::Assign:
      Text += Expr(S.Dst) + " = " + Expr(S.Val) + "\n";
      break;
    case StmtKind::Store:
      Text += "cell" + std::to_string((S.StoreAddr->ConstVal - CellVA) / 4) +
              " = " + Expr(S.StoreVal) + "\n";
      break;
    case StmtKind::Goto:
      Text += S.LeavesTry ? "leave\n"
                          : "goto " + Hex(S.GotoTarget) +
                                (S.AbnormalExit ? " (unwinds)\n" : "\n");
      break;
    case StmtKind::Break:
      Text += S.AbnormalExit ? "break (unwinds)\n" : "break\n";
      break;
    case StmtKind::Continue:
      Text += S.AbnormalExit ? "continue (unwinds)\n" : "continue\n";
      break;
    case StmtKind::Return:
      Text +=
          "return " + Expr(S.RetVal) + (S.AbnormalExit ? " (unwinds)\n" : "\n");
      break;
    case StmtKind::If:
    case StmtKind::IfElse:
      Text += "if " + Expr(S.Cond) + "\n";
      outline(S.Body, Indent + 1, Text);
      if (!S.ElseBody.empty()) {
        Text += Pad + "else\n";
        outline(S.ElseBody, Indent + 1, Text);
      }
      break;
    case StmtKind::While:
      Text += "while " + Expr(S.Cond) + "\n";
      outline(S.Body, Indent + 1, Text);
      break;
    case StmtKind::SEHTry: {
      const HighEHClause &Clause = S.EHClauses.front();
      Text += "try\n";
      outline(S.Body, Indent + 1, Text);
      Text += Pad;
      if (Clause.Kind == HighEHClauseKind::SEHExcept)
        Text += "except\n";
      else
        Text += "finally handler" +
                std::to_string(Clause.FilterOrActionVA - HandlerVA) +
                (Clause.FinallyKind == HighEHClause::FinallyBody::OutOfLine
                     ? " out of line\n"
                     : "\n");
      outline(S.EHClauseBodies.front(), Indent + 1, Text);
      break;
    }
    default:
      Text += "?\n";
      break;
    }
  }
}

std::string describe(const Program &P, const HighFunc &After) {
  std::string Text = "before\n";
  outline(P.Parent.Body, 1, Text);
  for (const auto &[Entry, Handler] : P.Handlers) {
    Text += "handler" + std::to_string(Entry - HandlerVA) + "\n";
    outline(Handler.Body, 1, Text);
  }
  Text += "after\n";
  outline(After.Body, 1, Text);
  return Text;
}

/// Runs the programs of \p Seeds and compares; stops at the first that
/// differs.
Outcome compare(uint64_t First, uint64_t Count, bool Raises) {
  Outcome Result;
  for (uint64_t Seed = First; Seed < First + Count; ++Seed) {
    const Program P = Generator(Seed, /*Complete=*/Raises).make();
    std::vector<HighFunc> Unit{P.Parent};
    for (const auto &[Entry, Handler] : P.Handlers)
      Unit.push_back(Handler);
    attachSEHFinallyBodies(Unit, Arch::X64);
    ++Result.Programs;
    walkStmts(Unit.front().Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::SEHTry ||
          S.EHClauses.front().Kind != HighEHClauseKind::SEHFinally)
        return;
      const bool Filled = S.EHClauses.front().FinallyKind !=
                          HighEHClause::FinallyBody::OutOfLine;
      Result.Filled += Filled;
      EXPECT_TRUE(Filled || !Raises) << "seed " << Seed;
    });
    walkStmts(Unit.front().Body,
              [&](const HighStmt &S) { Result.Routed += S.LeavesTry; });
    for (unsigned Try = 0; Try < 24; ++Try) {
      Input In;
      In.Seed = Seed * 1000 + Try;
      if (Raises && Try % 2)
        In.RaiseAt = (Seed + Try) % 24;
      const Trace Before =
          Runner(P.Parent, P.Handlers, Runner::Rules::Machine, In).run();
      const Trace After =
          Runner(Unit.front(), P.Handlers, Runner::Rules::C, In).run();
      ++Result.Runs;
      if (Before.Events == After.Events && Before.Error == After.Error)
        continue;
      ADD_FAILURE() << "seed " << Seed << " input " << Try << "\n"
                    << describe(P, Unit.front()) << "machine\n"
                    << joined(Before) << "C\n"
                    << joined(After);
      return Result;
    }
  }
  return Result;
}

TEST(SEHExitRouting, EveryWayOutRunsWhatTheMachineRuns) {
  const Outcome Done = compare(1, 2000, /*Raises=*/false);
  EXPECT_GT(Done.Filled, Done.Programs / 2);
  EXPECT_GT(Done.Routed, Done.Programs / 2);
}

TEST(SEHExitRouting, ExceptionsAndHandlersThatJumpMeetTheSameHandlers) {
  const Outcome Done = compare(100001, 2000, /*Raises=*/true);
  EXPECT_GT(Done.Filled, Done.Programs / 2);
  // Two jumps to one place, one of which a nested clause runs for; and an
  // arm that catches what the value of a `return` raised.
  for (const uint64_t Rare : {105051, 133702})
    compare(Rare, 1, /*Raises=*/true);
}

// What the runtime brings to the place a handler resumes stands in a run of
// statements behind the function's body.  A loop that takes the rest of that
// body takes the run with it.
TEST(SEHExitRouting, AClauseSetsWhatTheRuntimeBringsFromInsideALoop) {
  constexpr va_t Place = ParentVA + 0x40;
  MedVar Result;
  Result.Kind = MedVar::Reg;
  Result.TheArch = Arch::X64;
  Result.Id = 1;
  Result.RegOff = x86reg::RAX;
  Result.Size = 4;
  const auto At = [](StmtKind Kind, va_t Addr) {
    HighStmt S;
    S.Kind = Kind;
    S.Addr = Addr;
    return S;
  };
  const auto Set = [&](va_t Addr, uint64_t Value) {
    HighStmt S = At(StmtKind::Assign, Addr);
    S.Dst = HighExpr::makeVar(Result, NdType::makeInt(4));
    S.Val = number(Value);
    return S;
  };
  SEHScopeRecord Row;
  Row.GuardedRange = {ParentVA, ParentVA + 0x10};
  Row.Kind = SEHScopeKind::Finally;
  Row.FilterOrFinallyVA = HandlerVA;
  ExceptionFunction EH;
  EH.CodeRange = {ParentVA, ParentVA + 0x100};
  EH.Encoding = ExceptionEncoding::X64UnwindV1;
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.Personality = ExceptionPersonality::CSpecificHandler;
  EH.SEH.emplace();
  EH.SEH->Scopes = {Row};

  HighFunc Handler;
  Handler.Name = "handler";
  Handler.Entry = HandlerVA;
  Handler.ReturnType = NdType::makeVoid();
  Handler.Params = {
      {"abnormal", NdType::makeInt(4), x86reg::RCX, 0},
      {"frame", NdType::makePtr(NdType::makeVoid()), x86reg::RDX, 1}};
  HighStmt Unwind = At(StmtKind::Call, HandlerVA + 4);
  Unwind.CallExpr = HighExpr::makeCall(
      "_local_unwind", 0, {number(0), HighExpr::makeConst(Place, 8)});
  Unwind.CallExpr->IsLocalUnwind = true;
  Handler.Body = {Unwind, At(StmtKind::Return, HandlerVA + 8)};

  for (const bool Looped : {false, true}) {
    SCOPED_TRACE(Looped);
    HighFunc Parent;
    Parent.Name = "parent";
    Parent.Entry = ParentVA;
    Parent.ReturnType = NdType::makeInt(4);
    Parent.ExceptionMetadata = EH;
    Parent.SEHHandlerUnwindTargets = {Place, sehResumeEntry(Place)};
    HighStmt Try = At(StmtKind::SEHTry, ParentVA);
    Try.EHIsReducible = true;
    HighEHClause Clause;
    Clause.Kind = HighEHClauseKind::SEHFinally;
    Clause.FilterOrActionVA = HandlerVA;
    Try.EHClauses = {Clause};
    Try.EHClauseBodies.emplace_back();
    Try.Body = {Set(ParentVA + 4, 3)};
    HighStmt Back = At(StmtKind::Return, Place);
    Back.RetVal = HighExpr::makeVar(Result, NdType::makeInt(4));
    HighStmt Leave = At(StmtKind::Goto, sehResumeEntry(Place));
    Leave.GotoTarget = InvalidVA;
    std::vector<HighStmt> Rest = {Set(ParentVA + 0x20, 9), Back,
                                  At(StmtKind::Block, sehResumeEntry(Place)),
                                  Set(sehResumeEntry(Place), 7), Leave};
    if (Looped) {
      HighStmt Loop = At(StmtKind::While, ParentVA + 0x20);
      Loop.Cond = number(1);
      Loop.Body = std::move(Rest);
      Parent.Body = {Try, Loop};
    } else {
      Parent.Body = {Try};
      llvm::append_range(Parent.Body, Rest);
    }
    std::vector<HighFunc> Unit{Parent, Handler};
    attachSEHFinallyBodies(Unit, Arch::X64);

    // The clause sets the 7 and jumps there; the run itself is gone.
    const HighStmt &Filled = Unit.front().Body.front();
    ASSERT_EQ(Filled.Kind, StmtKind::SEHTry);
    EXPECT_NE(Filled.EHClauses.front().FinallyKind,
              HighEHClause::FinallyBody::OutOfLine);
    std::vector<uint64_t> Brought;
    unsigned Jumps = 0;
    walkStmts(Filled.EHClauseBodies.front(), [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Assign && S.Val->Kind == ExprKind::Const)
        Brought.push_back(S.Val->ConstVal);
      Jumps += S.Kind == StmtKind::Goto && S.GotoTarget == Place;
      EXPECT_FALSE(S.CallExpr && S.CallExpr->IsLocalUnwind);
    });
    EXPECT_EQ(Brought, std::vector<uint64_t>{7});
    EXPECT_EQ(Jumps, 1u);
    walkStmts(Unit.front().Body, [&](const HighStmt &S) {
      EXPECT_NE(S.Addr, sehResumeEntry(Place));
    });
  }
}

} // namespace
