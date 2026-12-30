//===- SEHCallbackMemoryTests.cpp - What callbacks share with a function -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A filter or a termination handler spelled in its function reads and writes
/// what the callback does.  Generated functions keep words in their frame and
/// their parameters in the homes of these, and share both with their callbacks
/// and with the routines they hand an address to.  Each runs twice on the same
/// inputs: as the machine runs its callbacks on its frame, and as C runs it
/// after attachSEHFinallyBodies.
///
//===----------------------------------------------------------------------===//

#include "../core/HighBodyBuilder.h"
#include "../core/HighMachine.h"
#include "FrameExprText.h"
#include "gtest/gtest.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/SEHFinallyBodies.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;
using high_body::Function;
using high_body::number;
using high_body::plus;
using high_body::spelled;
using high_body::Word;

const TypeRef Half = NdType::makeInt(4, false);
const TypeRef Truth = NdType::makeInt(1, false);

constexpr va_t FunctionVA = 0x140001000, CallbackVA = 0x140100000;
/// The stack pointers at entry of the function and of its callbacks.
constexpr uint64_t Stack = 0x7fff0000, CallbackStack = 0x7ffe0000;
/// How far the frame that a callback gets lies below the former.
constexpr int64_t FrameBytes = 0x60;
/// What the runtime tells a filter of the exception.
constexpr uint64_t Pointers = 0x5000;

const ExprPtr StackPointer = Function::variable(
    MedVar::Reg, 900, getTargetRegInfo(Arch::X64).StackPointer);

/// The parameter of a number that a prologue saves, or another register for a
/// negative one, and how many of its low bytes.
struct Save {
  int Position;
  uint16_t Bytes;
};

struct Program {
  /// The function, and then its callbacks.
  std::vector<HighFunc> Unit;
  /// What the function's prologue saved without leaving a statement.
  std::map<int64_t, Save> Saved;
  /// The first home.
  int64_t Home = 0;
};

/// Runs a program and tells what can be seen of it.
class Runner : public high_body::HighMachine {
public:
  enum class Rules {
    /// The runtime calls the callbacks, and the function's own code follows
    /// where a `__try` ends.
    Machine,
    /// A clause that holds its handler runs it on every way out.
    C,
  };

  Runner(const Program &P, Rules How, uint64_t Seed)
      : P(P), How(How), Seed(Seed) {}

  std::string run() {
    const uint64_t First = pick(4);
    return run({First, First + 10});
  }

  std::string run(const std::vector<uint64_t> &Arguments) {
    for (const auto &[At, Of] : P.Saved) {
      store(place(At), Of.Position < 0 ? 77 : Arguments[size_t(Of.Position)],
            Of.Bytes);
      for (int64_t I = 0; I < Of.Bytes; ++I)
        Unsaid.insert(place(At + I));
    }
    try {
      event("returns " +
            std::to_string(entered(P.Unit.front(), Stack, Arguments)));
    } catch (const Unwinds &) {
      Seen += "leaves with an exception\n";
    } catch (const Ends &) {
    }
    return std::move(Seen);
  }

private:
  /// A function at work, with what its registers hold.
  struct Activation {
    const HighFunc *Of;
    uint64_t StackPointer;
    std::map<VarKey, uint64_t> Variables;
  };
  /// A `__try` that is entered.
  struct Scope {
    const HighStmt *Try;
    Activation *In;
  };
  /// An exception on its way to the `__except` of a `__try`, or out.
  struct Unwinds {
    const HighStmt *To;
  };
  /// Enough was seen.
  struct Ends {};

  const Program &P;
  Rules How;
  uint64_t Seed;
  std::map<uint64_t, uint8_t> Memory;
  /// The bytes that hold what no statement put there.
  std::set<uint64_t> Unsaid;
  std::vector<uint64_t> Kept;
  std::vector<Scope> Scopes;
  std::vector<uint64_t> Flags;
  Activation *Now = nullptr;
  unsigned Events = 0;
  std::string Seen;

  static uint64_t place(int64_t At) { return Stack + uint64_t(At); }

  /// A number that both runs draw alike.
  uint64_t pick(uint64_t Below) const {
    return std::mt19937_64(Seed * 1000 + Events)() % Below;
  }

  void event(const std::string &What) {
    Seen += What + "\n";
    if (++Events == 60)
      throw Ends{};
  }

  uint64_t variable(const HighExpr &E) override {
    if (E.Var.Kind == MedVar::Reg &&
        E.Var.RegOff == getTargetRegInfo(Arch::X64).StackPointer)
      return Now->StackPointer;
    return Now->Variables.at(varKey(E.Var));
  }

  uint64_t load(uint64_t Address, uint16_t Size) override {
    uint64_t Value = 0;
    bool Said = true;
    for (uint16_t I = Size; I-- > 0;) {
      const uint64_t At = Address + I;
      Said &= !Unsaid.count(At);
      // Whoever reads what nothing wrote finds the same in both runs.
      Value =
          Value << 8 | Memory.try_emplace(At, uint8_t(At * 7)).first->second;
    }
    if (!Said && How == Rules::C && Now->Of == &P.Unit.front())
      event("reads what no statement saved");
    return Value;
  }

  void store(uint64_t Address, uint64_t Value, uint16_t Size) override {
    for (uint16_t I = 0; I < Size; ++I) {
      Memory[Address + I] = uint8_t(Value >> (8 * I));
      Unsaid.erase(Address + I);
    }
  }

  uint64_t call(const HighExpr &E,
                const std::vector<uint64_t> &Given) override {
    if (E.CallTarget == "AbnormalTermination")
      return Flags.back();
    if (E.CallTarget == "GetExceptionInformation")
      return Pointers;
    if (const HighFunc *Callback = callback(E.CallAddr))
      return entered(*Callback, CallbackStack, Given);
    if (E.CallTarget == "keep") {
      Kept.push_back(Given[0]);
      event("keeps " + std::to_string(int64_t(Given[0] - Stack)));
    } else if (E.CallTarget != "work" && E.CallTarget != "risk" &&
               E.CallTarget != "handles") {
      // One gets the address of a word, one that of the whole frame.
      std::vector<uint64_t> At = E.CallTarget == "stir" ? Kept : Given;
      if (E.CallTarget == "reach")
        At = {Given[0] + uint64_t(FrameBytes + P.Home)};
      for (const uint64_t Address : At) {
        const uint64_t Old = load(Address, 8);
        store(Address, Old + 3, 8);
        event(E.CallTarget + " " + std::to_string(int64_t(Address - Stack)) +
              " from " + std::to_string(Old));
      }
    } else {
      std::string What = E.CallTarget;
      for (const uint64_t Argument : Given)
        What += " " + std::to_string(Argument);
      event(What);
      if (E.CallTarget == "risk" && !pick(3))
        raise();
    }
    return pick(3);
  }

  const HighFunc *callback(va_t Entry) const {
    const auto It = llvm::find_if(
        P.Unit, [&](const HighFunc &Func) { return Func.Entry == Entry; });
    return It == P.Unit.end() ? nullptr : &*It;
  }

  uint64_t entered(const HighFunc &Func, uint64_t StackPointer,
                   const std::vector<uint64_t> &Arguments) {
    Activation Here{&Func, StackPointer, {}};
    for (size_t I = 0; I < Arguments.size(); ++I)
      Here.Variables[varKey(Function::parameter(int(I))->Var)] = Arguments[I];
    Activation *const Caller = std::exchange(Now, &Here);
    const uint64_t Result = list(Func.Body).value_or(0);
    Now = Caller;
    return Result;
  }

  /// The runtime asks the filters, from the inside, before it unwinds anything.
  [[noreturn]] void raise() {
    for (const Scope &Around : llvm::reverse(Scopes)) {
      const HighEHClause &Clause = Around.Try->EHClauses.front();
      if (Clause.Kind != HighEHClauseKind::SEHExcept)
        continue;
      Activation *const Raises = std::exchange(Now, Around.In);
      const uint64_t Decided =
          Clause.FilterValue
              ? value(Clause.FilterValue)
              : entered(*callback(Clause.FilterOrActionVA), CallbackStack,
                        {Pointers, Now->StackPointer - FrameBytes});
      Now = Raises;
      if (uint32_t(Decided))
        throw Unwinds{Around.Try};
    }
    throw Unwinds{nullptr};
  }

  /// The handler of the `__finally` \p Try.
  void cleansUp(const HighStmt &Try, uint64_t Abnormal) {
    const HighEHClause &Clause = Try.EHClauses.front();
    if (Clause.FinallyKind == HighEHClause::FinallyBody::OutOfLine) {
      entered(*callback(Clause.FilterOrActionVA), CallbackStack,
              {Abnormal, Now->StackPointer - FrameBytes});
      return;
    }
    Flags.push_back(Abnormal);
    list(Try.EHClauseBodies.front());
    Flags.pop_back();
  }

  std::optional<uint64_t> tries(const HighStmt &Try) {
    const bool Finally =
        Try.EHClauses.front().Kind == HighEHClauseKind::SEHFinally;
    const size_t Depth = Scopes.size();
    Activation *const Here = Now;
    Scopes.push_back({&Try, Now});
    std::optional<uint64_t> Result;
    bool Handles = false;
    try {
      Result = list(Try.Body);
      Scopes.resize(Depth);
    } catch (const Unwinds &Way) {
      Scopes.resize(Depth);
      Now = Here;
      Handles = Way.To == &Try;
      if (Finally)
        cleansUp(Try, 1);
      if (!Handles)
        throw;
    }
    if (Handles)
      return list(Try.EHClauseBodies.front());
    if (Finally && Try.EHClauses.front().FinallyKind !=
                       HighEHClause::FinallyBody::OutOfLine)
      cleansUp(Try, 0);
    return Result;
  }

  /// Runs \p List and leaves what it returns.
  std::optional<uint64_t> list(const std::vector<HighStmt> &List) {
    for (const HighStmt &S : List) {
      std::optional<uint64_t> Result;
      switch (S.Kind) {
      case StmtKind::Nop:
        break;
      case StmtKind::Block:
        Result = list(S.Body);
        break;
      case StmtKind::Assign:
        Now->Variables[varKey(S.Dst->Var)] = value(S.Val);
        break;
      case StmtKind::Store: {
        const uint64_t Address = value(S.StoreAddr);
        store(Address, value(S.StoreVal), S.StoreVal->Type->Size);
        break;
      }
      case StmtKind::Call:
        value(S.CallExpr);
        break;
      case StmtKind::ExprStmt:
        value(S.Val);
        break;
      case StmtKind::If:
      case StmtKind::IfElse:
        Result = list(value(S.Cond) ? S.Body : S.ElseBody);
        break;
      case StmtKind::While:
        while (!Result && value(S.Cond))
          Result = list(S.Body);
        break;
      case StmtKind::SEHTry:
        Result = tries(S);
        break;
      case StmtKind::Return:
        return S.RetVal ? value(S.RetVal) : 0;
      default:
        ADD_FAILURE() << "a statement of kind " << static_cast<int>(S.Kind);
      }
      if (Result)
        return Result;
    }
    return std::nullopt;
  }
};

ExprPtr from(const ExprPtr &Base, int64_t Bytes) {
  return !Bytes ? Base
                : Function::step(Bytes < 0 ? NdOp::INT_SUB : NdOp::INT_ADD,
                                 Base, number(uint64_t(std::abs(Bytes))));
}

ExprPtr lowHalf(ExprPtr Value) {
  return Function::step(NdOp::SUBBYTES, std::move(Value), number(0), Half);
}

/// A `__try` around \p Body whose clause has the callback at \p Callback.
HighStmt tryWith(HighEHClauseKind Kind, va_t Callback, Function Body) {
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.EHIsReducible = true;
  Try.Body = std::move(Body.F.Body);
  HighEHClause &Clause = Try.EHClauses.emplace_back();
  Clause.Kind = Kind;
  Clause.FilterOrActionVA = Callback;
  Try.EHClauseBodies.emplace_back();
  return Try;
}

/// The callbacks of a function, and the rows of its scope table that name them.
struct CallbackTable {
  std::vector<HighFunc> Callbacks;
  std::vector<SEHScopeRecord> Rows;

  /// The callback that is added next.
  va_t next() const { return CallbackVA + 0x1000 * (Callbacks.size() + 1); }

  va_t add(SEHScopeKind Kind, Function Body) {
    HighFunc &Func = Body.F;
    Func.Entry = next();
    Func.FrameSize = 0x80;
    Func.Params = {{"first", Word, x86reg::RCX, 0},
                   {"frame", Word, x86reg::RDX, 1}};
    Func.ReturnType = Kind == SEHScopeKind::Filter ? Half : NdType::makeVoid();
    SEHScopeRecord &Row = Rows.emplace_back();
    Row.GuardedRange = {FunctionVA, FunctionVA + 4};
    Row.Kind = Kind;
    Row.FilterOrFinallyVA = Func.Entry;
    Callbacks.push_back(std::move(Func));
    return Row.FilterOrFinallyVA;
  }

  /// \p Func with these as its callbacks.
  std::vector<HighFunc> unit(HighFunc Func) const {
    Func.Entry = FunctionVA;
    ExceptionFunction &EH = Func.ExceptionMetadata.emplace();
    EH.CodeRange = {FunctionVA, FunctionVA + 0x100};
    EH.Encoding = ExceptionEncoding::X64UnwindV1;
    EH.ParseStatus = ExceptionParseStatus::Complete;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    EH.SEH.emplace().Scopes = Rows;
    for (const HighFunc &Callback : Callbacks)
      Func.SEHTerminationFrameBytes[Callback.Entry] = FrameBytes;
    std::vector<HighFunc> Unit = {std::move(Func)};
    llvm::append_range(Unit, Callbacks);
    for (HighFunc &Part : Unit) {
      va_t Next = Part.Entry;
      walkStmts(Part.Body, [&](HighStmt &S) { S.Addr = Next += 4; });
    }
    return Unit;
  }
};

/// Saves the parameter \p Of at \p At as a prologue does.
void saves(Function &F, int64_t At, const Save &Of) {
  const ExprPtr Whole = Function::parameter(Of.Position);
  F.store(from(StackPointer, At), Of.Bytes == 8 ? Whole : lowHalf(Whole));
}

/// Both filters see the same saved argument. The first changes it before
/// search continues to the outer filter. With no save left in HighIR the
/// outer read cannot move into the parent.
TEST(SEHCallbackMemory, OutOfLineFilterReadsTheInnerFiltersWrite) {
  for (const int64_t At : {-16, 8}) {
    SCOPED_TRACE(At);
    const ExprPtr Home = from(Function::parameter(1), FrameBytes + At);
    CallbackTable Table;
    Function Writer, Reader;
    Writer.store(Home, number(31)).returns(number(0, 4));
    Reader.call("work", {Function::load(Home)}).returns(number(1, 4));
    const va_t Inner = Table.add(SEHScopeKind::Filter, std::move(Writer));
    const va_t Outer = Table.add(SEHScopeKind::Filter, std::move(Reader));
    Function Parent, Nested;
    Parent.F.FrameSize = FrameBytes;
    Parent.F.FrameHeadroom = 24;
    Parent.F.SEHHomedArguments[At] = {0, 8};
    Nested.add(tryWith(HighEHClauseKind::SEHExcept, Inner,
                       Function().call("risk", {})));
    Parent.add(tryWith(HighEHClauseKind::SEHExcept, Outer, std::move(Nested)));
    Parent.returns(number(1));
    const Program Before{Table.unit(Parent.F), {{At, {0, 8}}}, At};
    Program After{Table.unit(Parent.F), Before.Saved, At};
    attachSEHFinallyBodies(After.Unit, Arch::X64);
    const HighStmt &Try = After.Unit.front().Body.front();
    EXPECT_FALSE(Try.EHClauses.front().FilterValue);
    ASSERT_FALSE(Try.Body.empty());
    EXPECT_EQ(spelled(Try.Body.front().EHClauses.front().FilterValue),
              "[" + std::to_string(At) + "] = 31, 0");
    bool Ran = false;
    for (unsigned Input = 0; Input < 16; ++Input) {
      const std::string Original =
          Runner(Before, Runner::Rules::Machine, Input).run();
      Ran |= Original.find("work 31") != std::string::npos;
      EXPECT_EQ(Runner(After, Runner::Rules::C, Input).run(), Original);
    }
    EXPECT_TRUE(Ran);
  }
}

/// Reading the saved bytes is a use of the entry argument only as long as
/// both still agree. A missing save cannot supply the changed value either.
TEST(SEHCallbackMemory, AParameterAndItsSavedBytesCanChangeSeparately) {
  const auto Filter = [](Function Parent, uint16_t Saved, TypeRef Read) {
    Parent.F.FrameSize = FrameBytes;
    Parent.F.FrameHeadroom = 24;
    Parent.F.SEHHomedArguments[8] = {0, Saved};
    CallbackTable Table;
    Function Reader;
    Reader.returns(Function::load(from(Function::parameter(1), FrameBytes + 8),
                                  std::move(Read)));
    const va_t Entry = Table.add(SEHScopeKind::Filter, std::move(Reader));
    Parent.add(tryWith(HighEHClauseKind::SEHExcept, Entry,
                       Function().call("risk", {})));
    auto Unit = Table.unit(std::move(Parent.F));
    attachSEHFinallyBodies(Unit, Arch::X64);
    return spelled(Unit.front().Body.back().EHClauses.front().FilterValue);
  };
  EXPECT_EQ(Filter({}, 8, Word), "a");
  EXPECT_EQ(Filter({}, 8, Half), "a:4");
  EXPECT_EQ(Filter({}, 4, Half), "a:4");
  EXPECT_EQ(Filter({}, 4, Word), "none");
  Function Changed;
  Changed.set(Function::parameter(0), number(21));
  EXPECT_EQ(Filter(Changed, 8, Word), "none");
  Function Saved;
  saves(Saved, 8, {0, 8});
  Saved.set(Function::parameter(0), number(21));
  EXPECT_EQ(Filter(Saved, 8, Word), "[8]");
  Function Aliased;
  saves(Aliased, 8, {0, 8});
  const ExprPtr Address = Function::variable(MedVar::Temp, 50);
  Aliased.set(Address, from(StackPointer, 8));
  Aliased.store(from(Address, 4), number(42, 4));
  EXPECT_EQ(Filter(Aliased, 8, Word), "[8]");
}

/// A filter that needs a termination handler's stack must run with that
/// stack, even when the parent has a word at the same displacement.
TEST(SEHCallbackMemory, AFilterCanReadTheCleanupsOwnFrame) {
  CallbackTable Table;
  Function Reader, Handler, Parent;
  const va_t Cleanup = Table.next();
  const va_t Filter = Cleanup + 0x1000;
  Reader.loops(Function::called("again", {}), Function().call("work", {}))
      .returns(Function::load(from(Function::parameter(1), FrameBytes - 32)));
  Handler.store(from(StackPointer, -32), number(11));
  Handler.add(tryWith(HighEHClauseKind::SEHExcept, Filter,
                      Function().call("risk", {})));
  Handler.returns(nullptr);
  Handler.F.Name = "cleanup";
  Reader.F.Name = "nested";
  Parent.F.FrameSize = FrameBytes;
  Parent.store(from(StackPointer, -32), number(29));
  Parent.add(tryWith(HighEHClauseKind::SEHFinally, Cleanup,
                     Function().call("risk", {})));
  Parent.returns(Function::load(from(StackPointer, -32)));
  ASSERT_EQ(Table.add(SEHScopeKind::Finally, std::move(Handler)), Cleanup);
  ASSERT_EQ(Table.add(SEHScopeKind::Filter, std::move(Reader)), Filter);
  auto Original = Table.unit(std::move(Parent.F));
  HighFunc &H = Original[1];
  ExceptionFunction &EH = H.ExceptionMetadata.emplace();
  EH.CodeRange = {Cleanup, Cleanup + 0x100};
  auto &Row = EH.SEH.emplace().Scopes.emplace_back();
  Row = Table.Rows.back();
  Row.GuardedRange = {Cleanup + 4, Cleanup + 12};
  H.SEHTerminationFrameBytes[Filter] = FrameBytes;
  Original.front().ExceptionMetadata->SEH->Scopes.pop_back();
  Original.front().SEHTerminationFrameBytes.erase(Filter);

  auto Unit = Original;
  std::set<va_t> Merged;
  attachSEHFinallyBodies(Unit, Arch::X64, &Merged);
  const HighStmt &Try = Unit.front().Body.at(1);
  ASSERT_EQ(Try.EHClauseBodies.front().size(), 1u);
  const HighStmt &Guard = Try.EHClauseBodies.front().front();
  ASSERT_EQ(Guard.Kind, StmtKind::If);
  ASSERT_EQ(Guard.Body.size(), 1u);
  const ExprPtr &Call = Guard.Body.front().CallExpr;
  ASSERT_TRUE(Call);
  EXPECT_EQ(Call->CallAddr, Cleanup);
  ASSERT_EQ(Call->Operands.size(), 2u);
  EXPECT_EQ(spelled(Call->Operands.front()), "1");
  EXPECT_EQ(
      seh_filter::frameDistance(Call->Operands.back().get(), {}, Arch::X64),
      -FrameBytes);
  EXPECT_FALSE(Merged.count(Cleanup));

  Original.front().SEHTerminationFrameBytes.clear();
  attachSEHFinallyBodies(Original, Arch::X64);
  const HighStmt &Unproved = Original.front().Body.at(1);
  EXPECT_EQ(Unproved.EHClauses.front().FinallyKind,
            HighEHClause::FinallyBody::OutOfLine);
}

/// Makes programs at random.
class Maker {
public:
  explicit Maker(uint64_t Seed) : Random(Seed) {}

  Program make() {
    const bool Framed = pick(4);
    HandsOn = pick(2);
    Keeps = Framed && HandsOn && pick(2);
    CallsHandlers = !pick(4);
    const int64_t Home = Made.Home = Framed && !pick(4) ? -0x10 : 8;
    for (int Position : {0, 1})
      Homes.push_back({Home + 8 * Position,
                       {Position, uint16_t(pick(4) ? 8 : 4)},
                       pick(4) != 0});
    Reassigns = !pick(4);
    if (Framed) {
      Words = {-0x20, -0x28, -0x30, -0x38};
      Scratch = {-0x48, -0x50};
    } else {
      Scratch = {0x20};
      Made.Saved[0x18] = {-1, 8};
      if (!pick(4))
        Scratch.push_back(0x18);
    }

    Function F;
    for (const int64_t At : Words)
      if (pick(2))
        F.store(at(Own, At), number(pick(5)));
    if (Keeps)
      F.store(at(Own, Keeper), handed(Own));
    steps(F, Own, 2 + pick(3), 3);
    F.returns(plus(word(Own), word(Own)));

    HighFunc &Func = F.F;
    Function Prologue;
    for (const auto &[At, Of, Proven] : Homes) {
      if (Proven)
        Func.SEHHomedArguments[At] = {unsigned(Of.Position), Of.Bytes};
      if (Proven && !Touched.count(At) && !Handed.count(At) && !CallsHandlers &&
          pick(2))
        Made.Saved.insert_or_assign(At, Of);
      else
        saves(Prologue, At, Of);
    }
    Func.Body.insert(Func.Body.begin(), Prologue.F.Body.begin(),
                     Prologue.F.Body.end());
    Func.FrameSize = Framed ? FrameBytes : 0;
    Func.FrameHeadroom = 24;
    // What is read through a name has a statement that saves it.
    if (Touched.count(0x18) || Handed.count(0x18))
      Made.Saved.erase(0x18);
    if (Framed && pick(2)) {
      FrameObjects &Objects = Func.ObjectRegions.emplace();
      for (const std::vector<int64_t> &Of : {Words, Scratch})
        for (const int64_t At : Of)
          Objects.Regions.push_back({At, At + 8});
      if (Home < 0)
        Objects.Regions.push_back({Home, Home + 16});
      if (Keeps)
        Objects.Regions.push_back({Keeper, Keeper + 8});
      Objects.Indexed = Indexes;
      llvm::sort(Objects.Regions, [](const auto &A, const auto &B) {
        return A.Begin < B.Begin;
      });
    }
    Made.Unit = Table.unit(std::move(Func));
    return std::move(Made);
  }

private:
  /// Who the statements at hand belong to, and how these name the function's
  /// frame: a callback's from the frame it gets.
  struct View {
    ExprPtr Base = StackPointer;
    int64_t BaseAt = 0;
    bool IsCallback = false;
    /// The first of its variables.
    unsigned First = 0;
  };
  struct Home {
    int64_t At;
    Save Of;
    /// Only the prologue writes it, of the function's own statements.
    bool Proven;
  };

  std::mt19937_64 Random;
  Program Made;
  const View Own;
  std::vector<Home> Homes;
  /// The words of the frame that the function uses, and those of its callbacks
  /// alone.
  std::vector<int64_t> Words, Scratch;
  bool HandsOn = false, CallsHandlers = false, Indexes = false;
  /// Whether the function gives its parameters other values.
  bool Reassigns = false;
  /// Whether a word of the frame keeps the address of another.
  bool Keeps = false;
  static constexpr int64_t Keeper = -0x40;
  /// The words that the function's own statements name, and those whose
  /// address goes to a routine.
  std::set<int64_t> Touched, Handed;
  /// The variables that are set where the next statement stands.
  unsigned Set = 0;
  unsigned Copies = 0;
  CallbackTable Table;
  std::vector<va_t> Filters;

  unsigned pick(unsigned Below) { return unsigned(Random() % Below); }

  ExprPtr at(const View &V, int64_t At) {
    if (!V.IsCallback)
      Touched.insert(At);
    return from(V.Base, At - V.BaseAt);
  }

  int64_t place(const View &V, bool Writes) {
    std::vector<int64_t> Of = Words;
    for (const Home &H : Homes)
      if (V.IsCallback || !Writes || !H.Proven)
        Of.push_back(H.At);
    if (V.IsCallback)
      llvm::append_range(Of, Scratch);
    // A function without words of its own keeps nothing.
    return Of.empty() ? -1 : Of[pick(unsigned(Of.size()))];
  }

  /// The address of a word, for more than a load or a store of it.
  ExprPtr handed(const View &V) {
    const int64_t At = place(V, /*Writes=*/false);
    Handed.insert(At);
    return at(V, At);
  }

  /// The address of a word to read or write there.  A function that hands
  /// addresses on also takes the one it keeps, or walks on to the next word.
  ExprPtr address(const View &V, bool Writes) {
    if (Keeps && !pick(5))
      return Function::load(at(V, Keeper));
    if (HandsOn && !pick(5)) {
      const int64_t At = place(V, /*Writes=*/false);
      if (At == Homes[0].At || (At < -0x20 && At > -0x40)) {
        Indexes = true;
        Handed.insert({At, At + 8});
        return plus(at(V, At),
                    Function::step(NdOp::INT_AND, value(V, 0), number(8)));
      }
    }
    return at(V, place(V, Writes));
  }

  ExprPtr word(const View &V) {
    if (!pick(6))
      return parameter(V, Homes[pick(2)]);
    const ExprPtr Address = address(V, /*Writes=*/false);
    return pick(5) ? Function::load(Address)
                   : widened(Function::load(Address, Half));
  }

  static ExprPtr widened(ExprPtr Low) {
    Low = HighExpr::makeUnary(NdOp::INT_ZEXT, std::move(Low));
    Low->Type = Word;
    return Low;
  }

  /// A parameter as the function has it, or as a callback finds it.
  ExprPtr parameter(const View &V, const Home &H) {
    const bool Whole = H.Of.Bytes == 8;
    if (V.IsCallback)
      return Whole ? Function::load(at(V, H.At))
                   : widened(Function::load(at(V, H.At), Half));
    const ExprPtr Value = Function::parameter(H.Of.Position);
    return Whole ? Value
                 : widened(
                       Function::step(NdOp::SUBBYTES, Value, number(0), Half));
  }

  /// A variable, some of a callback's on its own stack.
  static ExprPtr local(const View &V, unsigned I) {
    if (V.IsCallback && I % 3 == 0)
      return Function::load(from(StackPointer, -0x18 - 8 * int64_t(I)));
    return Function::variable(MedVar::Temp, int(V.First + I));
  }

  ExprPtr value(const View &V, unsigned Depth = 1) {
    switch (pick(7)) {
    case 0:
      return number(pick(5));
    case 1:
    case 2:
      if (Set)
        return local(V, pick(Set));
      [[fallthrough]];
    case 3:
      if (Depth)
        return plus(value(V, Depth - 1), value(V, Depth - 1));
      [[fallthrough]];
    default:
      return word(V);
    }
  }

  ExprPtr test(const View &V) {
    return Function::step(pick(2) ? NdOp::INT_EQUAL : NdOp::INT_LESS, value(V),
                          number(pick(8)), Truth);
  }

  /// Statements on a way of their own.
  template <typename FnT> Function way(FnT Make) {
    const unsigned Before = Set;
    Function F;
    Make(F);
    Set = Before;
    return F;
  }
  Function some(const View &V, unsigned Count, unsigned Depth) {
    return way([&](Function &F) { steps(F, V, Count, Depth); });
  }

  /// The statements of an `__except`, which says that it runs.
  Function handler(const View &V, unsigned Count, unsigned Depth) {
    return way([&](Function &F) {
      F.call("handles", {});
      steps(F, V, Count, Depth);
    });
  }

  /// Hands an address on.
  void passes(Function &F, const View &V) {
    switch (pick(8)) {
    case 0:
      F.call("keep", {handed(V)});
      return;
    case 1:
      F.call("work", {handed(V)});
      return;
    case 2:
      if (!V.IsCallback)
        break;
      Handed.insert(Made.Home);
      F.call("reach", {V.Base});
      return;
    case 3:
    case 4: {
      // A variable of one address, or of either of two.
      const ExprPtr Of =
          Function::variable(MedVar::Temp, int(V.First + 50 + Set));
      F.set(Of, handed(V));
      if (pick(2))
        F.decides(test(V),
                  way([&](Function &Then) { Then.set(Of, handed(V)); }));
      if (pick(2))
        F.store(Of, value(V));
      else
        F.call("grow", {Of});
      F.call("work", {Function::load(Of)});
      return;
    }
    case 5:
      if (!Keeps)
        break;
      F.store(at(V, Keeper), handed(V));
      return;
    default:
      break;
    }
    F.call("grow", {handed(V)});
  }

  /// \p Depth counts the `__try`s and loops that may still nest; a callback has
  /// none of these.
  void steps(Function &F, const View &V, unsigned Count, unsigned Depth) {
    for (unsigned I = 0; I < Count; ++I)
      switch (pick(V.IsCallback || !Depth ? 10 : 17)) {
      case 0:
      case 1:
      case 2:
      case 3: {
        if (place(V, /*Writes=*/true) == -1)
          break;
        const ExprPtr Address = address(V, /*Writes=*/true);
        ExprPtr Value = value(V);
        if (!pick(6))
          Value = lowHalf(std::move(Value));
        F.store(Address, std::move(Value));
        break;
      }
      case 4:
      case 5: {
        const ExprPtr Of = local(V, Set);
        ExprPtr Value = value(V);
        if (Reassigns && !pick(3)) {
          const ExprPtr Parameter = Function::parameter(int(pick(2)));
          if (!V.IsCallback)
            F.set(Parameter, std::move(Value));
          break;
        }
        if (Of->Kind == ExprKind::Load)
          F.store(Of->Operands[0], std::move(Value));
        else
          F.set(Of, std::move(Value));
        ++Set;
        break;
      }
      case 6:
        if (HandsOn) {
          passes(F, V);
          break;
        }
        [[fallthrough]];
      case 7:
        if (HandsOn && pick(2)) {
          F.call("stir", {});
          break;
        }
        [[fallthrough]];
      case 8:
        F.call("work", {value(V)});
        break;
      case 9:
        F.decides(test(V), some(V, 1 + pick(2), 0));
        break;
      case 10:
      case 11:
        F.call("risk", {value(V)});
        break;
      case 12:
        F.loops(Function::called("work", {value(V)}),
                some(V, 1 + pick(3), Depth - 1));
        break;
      case 13:
      case 14:
        guards(F, Depth - 1);
        break;
      default:
        cleans(F, Depth - 1);
        break;
      }
  }

  Function guarded(unsigned Depth) {
    return way([&](Function &F) {
      steps(F, Own, pick(2), 0);
      F.call("risk", {value(Own)});
      steps(F, Own, pick(3), Depth);
    });
  }

  /// Adds a callback that \p Make writes the statements of.
  template <typename FnT> va_t callback(SEHScopeKind Kind, FnT Make) {
    const unsigned Before = std::exchange(Set, 0);
    View V;
    V.Base = Function::parameter(1);
    V.BaseAt = -FrameBytes;
    V.IsCallback = true;
    Function F;
    // It may keep its frame pointer in its own home.
    if (!pick(3)) {
      const ExprPtr Kept = from(StackPointer, 0x10);
      F.store(Kept, V.Base);
      V.Base = Function::load(Kept);
    }
    Make(F, V);
    Set = Before;
    return Table.add(Kind, std::move(F));
  }

  /// A `__try` with an `__except`.
  void guards(Function &F, unsigned Depth) {
    // Two may share a filter.
    if (Filters.empty() || pick(4))
      Filters.push_back(
          callback(SEHScopeKind::Filter, [&](Function &Filter, const View &V) {
            steps(Filter, V, pick(3), 0);
            if (!pick(3)) {
              ExprPtr When = test(V);
              Filter.decides(std::move(When), way([&](Function &Then) {
                               steps(Then, V, pick(2), 0);
                               Then.returns(number(pick(2), 4));
                             }));
            }
            ExprPtr Decides = pick(4) ? test(V) : number(1, 4);
            if (Decides->Type->Size != 4) {
              Decides = HighExpr::makeUnary(NdOp::INT_ZEXT, std::move(Decides));
              Decides->Type = Half;
            }
            Filter.returns(std::move(Decides));
          }));
    HighStmt Try =
        tryWith(HighEHClauseKind::SEHExcept,
                Filters[pick(unsigned(Filters.size()))], guarded(Depth));
    Try.EHClauses.front().HandlerVA = FunctionVA + 8;
    Try.EHClauseBodies.front() = handler(Own, 1 + pick(2), Depth).F.Body;
    F.add(std::move(Try));
  }

  /// A `__try` whose filter adds one to the word at \p At and accepts: a
  /// callback in the function, and an expression already in a callback.
  HighStmt counting(const View &V, int64_t At, Function Body,
                    Function Handler) {
    const auto More = [&](const ExprPtr &Address) {
      return plus(Function::load(Address), number(1));
    };
    const ExprPtr One = number(1, 4);
    va_t Filter = CallbackVA - 0x100;
    ExprPtr Value;
    if (V.IsCallback) {
      const ExprPtr Address = at(V, At);
      Value = Function::called("", {Address, More(Address)});
      Value->Kind = ExprKind::Store;
      Value = Function::step(NdOp::NOP, Value, One, Half);
    } else {
      const std::mt19937_64 Outer = Random;
      Filter =
          callback(SEHScopeKind::Filter, [&](Function &F, const View &Its) {
            const ExprPtr Address = at(Its, At);
            F.store(Address, More(Address)).returns(One);
          });
      Random = Outer;
    }
    HighStmt Try =
        tryWith(HighEHClauseKind::SEHExcept, Filter, std::move(Body));
    Try.EHClauses.front().FilterValue = Value;
    Try.EHClauses.front().HandlerVA = Filter + 8;
    Try.EHClauseBodies.front() = std::move(Handler.F.Body);
    return Try;
  }

  /// What a termination handler does whatever its flag says: the same
  /// statements for the same \p Seed, in the handler or in the function's copy.
  void always(Function &F, const View &V, uint64_t Seed) {
    const std::mt19937_64 Outer = std::exchange(Random, std::mt19937_64(Seed));
    steps(F, V, pick(3), 0);
    if (!pick(5)) {
      const int64_t At =
          place(View{V.Base, V.BaseAt, /*IsCallback=*/true}, /*Writes=*/true);
      Function Body;
      Body.call("risk", {value(V)});
      F.add(counting(V, At, std::move(Body), handler(V, 1, 0)));
    }
    Random = Outer;
  }

  /// A `__try` with a `__finally`, and what the function's own code does where
  /// it ends.
  void cleans(Function &F, unsigned Depth) {
    const uint64_t Before = Random(), After = Random();
    const va_t Handler =
        callback(SEHScopeKind::Finally, [&](Function &F, const View &V) {
          always(F, V, Before);
          const unsigned Kept = Set;
          if (pick(2)) {
            ExprPtr Abnormal =
                Function::step(NdOp::INT_NOTEQUAL,
                               Function::variable(MedVar::Param, 0, 0, Half),
                               number(0, 4), Truth);
            F.decides(std::move(Abnormal), some(V, 1 + pick(2), 0));
          }
          Set = Kept;
          always(F, V, After);
          F.returns(nullptr);
        });
    F.add(tryWith(HighEHClauseKind::SEHFinally, Handler, guarded(Depth)));
    if (CallsHandlers) {
      ExprPtr Call = Function::called(
          "handler", {number(0), from(StackPointer, -FrameBytes)});
      Call->CallAddr = Handler;
      F.does(std::move(Call));
      return;
    }
    View Copy;
    Copy.First = 100 + 20 * Copies++;
    const unsigned Outer = std::exchange(Set, 0);
    always(F, Copy, Before);
    always(F, Copy, After);
    Set = Outer;
  }
};

TEST(SEHCallbackMemory, SpelledCallbacksDoWhatTheCallbacksDo) {
  constexpr uint64_t Programs = 6000;
  // Keep the small inputs that exercise both sides of the generated
  // comparisons. Replay the same event choices with distinct high halves,
  // including equal low words, a sign bit and a carry out of a saved DWORD.
  constexpr std::array<std::pair<uint64_t, uint64_t>, 4> Wide = {{
      {0x1122334400000001, 0x5566778800000001},
      {0x8000000080000000, 0x1122334400000000},
      {0x77665544FFFFFFFF, 0x4433221180000001},
      {0x0000000100000000, 0x80000000FFFFFFFE},
  }};
  unsigned Filters = 0, Folded = 0, Handlers = 0, Filled = 0;
  for (uint64_t Seed = 0; Seed < Programs && !HasFailure(); ++Seed) {
    const Program Before = Maker(Seed).make();
    Program After = Maker(Seed).make();
    attachSEHFinallyBodies(After.Unit, Arch::X64);
    walkStmts(After.Unit.front().Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::SEHTry)
        return;
      const HighEHClause &Clause = S.EHClauses.front();
      if (Clause.Kind == HighEHClauseKind::SEHFinally) {
        ++Handlers;
        Filled += Clause.FinallyKind != HighEHClause::FinallyBody::OutOfLine;
      } else {
        ++Filters;
        Folded += Clause.FilterValue != nullptr;
      }
    });
    for (uint64_t Input = 0; Input < Wide.size(); ++Input) {
      ASSERT_EQ(Runner(After, Runner::Rules::C, Input).run(),
                Runner(Before, Runner::Rules::Machine, Input).run())
          << "program " << Seed << ", input " << Input;
      const auto [A, B] = Wide[Input];
      ASSERT_EQ(Runner(After, Runner::Rules::C, Input).run({A, B}),
                Runner(Before, Runner::Rules::Machine, Input).run({A, B}))
          << "program " << Seed << ", wide input " << Input;
    }
  }
  EXPECT_GT(Folded, Filters / 4);
  EXPECT_GT(Filled, Handlers / 2);
}

} // namespace
