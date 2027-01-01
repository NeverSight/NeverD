//===- SEHFilterValueTests.cpp - Filters folded into one expression ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The expression of an `__except` does what its filter's statements do, in
/// their order: a small machine runs both.
///
//===----------------------------------------------------------------------===//

#include "../core/HighBodyBuilder.h"
#include "../core/HighMachine.h"
#include "FrameExprText.h"
#include "SEHFilterValues.h"
#include "SEHFrameTouches.h"
#include "X86/RegistrationFilterBody.h"
#include "gtest/gtest.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

#include <array>
#include <cstdint>
#include <functional>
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

/// Where the machine keeps the stack pointer at entry and the memory other
/// code has as well.
constexpr uint64_t Stack = 0x7fff0000, Shared = 0x1000;
/// The words of the frame below this belong to the filter, and those below
/// Floor are on the stack it runs on.
constexpr int64_t OwnWords = -0x28, Floor = -0x50, Lowest = -0x60;
/// Scratch space below the parent for values kept by an x86 filter.
constexpr int64_t RegistrationBottom = -0x200;
constexpr size_t SharedWords = 64;

/// Few values, so that two are often equal, also in their lower half alone.
constexpr uint64_t Values[] = {0,          1,          2,           3,
                               ~0ull,      0x80000000, 0x100000000, 0x100000001,
                               0xffffffff, 0,          1,           2};

const ExprPtr FramePointer = Function::variable(MedVar::Reg, 90, 0x28);
constexpr int64_t FramePointerAt = -0x10;

ExprPtr frameAddress(int64_t Disp, Arch TargetArch) {
  const TypeRef Pointer = TargetArch == Arch::X86 ? Half : Word;
  const uint64_t StackPointer = getTargetRegInfo(TargetArch).StackPointer;
  ExprPtr Base = Function::variable(MedVar::Reg, 91, StackPointer, Pointer);
  if (Disp % 16) {
    Base = Function::variable(MedVar::Reg, FramePointer->Var.Id,
                              FramePointer->Var.RegOff, Pointer);
    Disp -= FramePointerAt;
  }
  const NdOp Op = Disp < 0 ? NdOp::INT_SUB : NdOp::INT_ADD;
  Base->Var.TheArch = TargetArch;
  return Function::step(
      Op, Base, number(Disp < 0 ? -Disp : Disp, Pointer->Size), Pointer);
}
ExprPtr at(int64_t Disp) { return frameAddress(Disp, Arch::X64); }
ExprPtr word(int64_t Disp, TypeRef Type = Word) {
  return Function::load(at(Disp), std::move(Type));
}
ExprPtr is(ExprPtr A, ExprPtr B, NdOp Op = NdOp::INT_EQUAL) {
  return Function::step(Op, std::move(A), std::move(B), Truth);
}
ExprPtr local(int Id, TypeRef Type = Word) {
  // A call names a register of the filter's that nothing sets.
  constexpr uint64_t RBX = 0x18;
  return Function::variable(Id % 2 ? MedVar::Reg : MedVar::Temp, Id, RBX,
                            std::move(Type));
}
const ExprPtr NeverSet = local(1001);
constexpr uint64_t Garbage = 0x5a5a;

ExprPtr fold(const std::vector<HighStmt> &Body) {
  const std::map<VarKey, int64_t> Frames = {
      {varKey(FramePointer->Var), FramePointerAt}};
  seh_filter::FilterFrame Frame;
  Frame.TargetArch = Arch::X64;
  Frame.Frames = &Frames;
  Frame.IsPrivate = [](int64_t At, const HighExpr &) { return At < OwnWords; };
  Frame.StackFloor = Floor;
  return seh_filter::foldFilterBody(Body, Frame);
}

/// Runs a filter's statements, or its value. A call of a routine sees all
/// memory but the filter's own words, and changes it.
struct Machine : high_body::HighMachine {
  std::array<uint8_t, 0x40 - RegistrationBottom> Frame{};
  std::array<uint64_t, SharedWords> Others{};
  std::array<uint64_t, 3> Arguments{};
  std::vector<uint64_t> Calls;
  /// How often each word of the others' was read.
  std::map<uint64_t, unsigned> Reads;
  std::map<VarKey, uint64_t> Variables;

  uint64_t load(uint64_t Address, uint16_t Size) override {
    if (Address - Shared < 8 * SharedWords) {
      ++Reads[Address];
      return truncated(Others[(Address - Shared) / 8], Size);
    }
    uint64_t Value = 0;
    for (uint16_t I = Size; I-- > 0;)
      Value = Value << 8 | byte(Address + I);
    return Value;
  }
  void store(uint64_t Address, uint64_t Value, uint16_t Size) override {
    if (Address - Shared < 8 * SharedWords) {
      Others[(Address - Shared) / 8] = Value;
      return;
    }
    for (uint16_t I = 0; I < Size; ++I)
      byte(Address + I) = static_cast<uint8_t>(Value >> (8 * I));
  }
  uint8_t &byte(uint64_t Address) {
    return Frame.at(Address - Stack -
                    static_cast<uint64_t>(RegistrationBottom));
  }
  /// The frame without the filter's words and the stack it runs on.
  std::vector<uint8_t> visible() const {
    return {Frame.begin() + (OwnWords - RegistrationBottom), Frame.end()};
  }

  uint64_t variable(const HighExpr &E) override {
    if (E.Var.Kind == MedVar::Param)
      return Arguments.at(E.Var.Id);
    if (seh_filter::isEntryStackPointer(E, E.Var.TheArch))
      return Stack;
    return Variables.at(varKey(E.Var));
  }

  uint64_t call(const HighExpr &, const std::vector<uint64_t> &Given) override {
    uint64_t Seen = 17;
    for (const uint64_t Part : Given)
      Seen = Seen * 31 + Part;
    for (const uint8_t Part : visible())
      Seen = Seen * 31 + Part;
    for (uint64_t &Other : Others)
      Seen = Seen * 31 + Other++;
    Calls.push_back(Seen);
    byte(Stack - 0x20) += 3;
    return Values[Seen % std::size(Values)];
  }

  /// Runs \p List from its statement \p From on. Leaves the value it returns,
  /// or in \p Jump where it goes to in a list around it.
  std::optional<uint64_t> run(const std::vector<HighStmt> &List, va_t &Jump) {
    for (size_t I = 0; I < List.size(); ++I) {
      const HighStmt &S = List[I];
      std::optional<uint64_t> Result;
      switch (S.Kind) {
      case StmtKind::Nop:
        break;
      case StmtKind::Block:
        Result = run(S.Body, Jump);
        break;
      case StmtKind::Assign:
        Variables[varKey(S.Dst->Var)] = value(S.Val);
        break;
      case StmtKind::Store: {
        const uint64_t Address = value(S.StoreAddr);
        store(Address, value(S.StoreVal), S.StoreVal->Type->Size);
        break;
      }
      case StmtKind::Call:
        value(S.CallExpr);
        break;
      case StmtKind::If:
      case StmtKind::IfElse:
        Result = run(value(S.Cond) ? S.Body : S.ElseBody, Jump);
        break;
      case StmtKind::Goto:
        Jump = S.GotoTarget;
        break;
      case StmtKind::Return:
        return value(S.RetVal);
      default:
        ADD_FAILURE() << "a statement of kind " << static_cast<int>(S.Kind);
      }
      if (Result)
        return Result;
      if (!Jump)
        continue;
      const auto Target = llvm::find_if(
          List, [&](const HighStmt &T) { return T.Addr == Jump; });
      if (Target == List.end())
        return std::nullopt;
      Jump = 0;
      I = static_cast<size_t>(Target - List.begin()) - 1;
    }
    return std::nullopt;
  }
};

/// Whether \p Value does what \p Body does, whenever a filter runs: also the
/// second and the third time, when the frame holds what the runs before left.
/// A body that C itself lets run in two orders says nothing.
void expectSame(const std::vector<HighStmt> &Body, const ExprPtr &Value,
                uint64_t Seed, int64_t Bottom = Lowest) {
  for (const uint64_t First : {0, 1, 3})
    for (const bool Backwards : {false, true}) {
      std::mt19937 Random(static_cast<uint32_t>(Seed + First));
      const auto Any = [&] { return Values[Random() % std::size(Values)]; };
      Machine Original;
      for (int64_t At = Bottom; At < 0x40; At += 8)
        Original.store(Stack + static_cast<uint64_t>(At), Any(), 8);
      for (uint64_t &Other : Original.Others)
        Other = Any();
      // The last one leads to a word of the function's or of the others'.
      static constexpr uint64_t Pointers[] = {Stack - 0x20, Stack - 0x18,
                                              Shared + 8};
      Original.Arguments = {First, Any(),
                            Pointers[Random() % std::size(Pointers)]};
      Machine Folded = Original, Reversed = Original;
      Folded.Backwards = Backwards;
      Reversed.Backwards = true;
      for (int Run = 0; Run < 3; ++Run) {
        const uint64_t Below = Any();
        for (Machine *M : {&Original, &Reversed, &Folded}) {
          M->Reads.clear();
          M->Variables = {{varKey(FramePointer->Var),
                           Stack + static_cast<uint64_t>(FramePointerAt)},
                          {varKey(NeverSet->Var), Garbage}};
          // The stack the filter runs on is anyone's between two runs.
          for (int64_t At = Bottom; At < Floor; At += 8)
            M->store(Stack + static_cast<uint64_t>(At), Below, 8);
        }
        va_t Jump = 0;
        const std::optional<uint64_t> Decided = Original.run(Body, Jump);
        ASSERT_TRUE(Decided && !Jump) << "seed " << Seed;
        if (Reversed.run(Body, Jump) != Decided ||
            Reversed.Calls != Original.Calls ||
            Reversed.Frame != Original.Frame ||
            Reversed.Others != Original.Others)
          return;
        // The dispatcher reads 32 bits.
        ASSERT_EQ(static_cast<uint32_t>(Folded.value(Value)),
                  static_cast<uint32_t>(*Decided))
            << "seed " << Seed << " run " << Run;
        ASSERT_EQ(Folded.Calls, Original.Calls) << "seed " << Seed;
        ASSERT_EQ(Folded.visible(), Original.visible()) << "seed " << Seed;
        ASSERT_EQ(Folded.Others, Original.Others) << "seed " << Seed;
        for (const auto &[Address, Times] : Folded.Reads)
          ASSERT_LE(Times, Original.Reads[Address])
              << "seed " << Seed << " reads a word again";
      }
    }
}

/// Makes filters at random.
struct Maker {
  std::mt19937 Random;
  unsigned Variables = 0;
  unsigned OthersRead = 0;
  va_t NextLabel = 0x2000;
  bool MayCall = false;

  Arch TargetArch;
  explicit Maker(uint32_t Seed, Arch TargetArch = Arch::X64)
      : Random(Seed), TargetArch(TargetArch) {
    MayCall = chance(2);
  }

  ExprPtr at(int64_t Disp) const { return frameAddress(Disp, TargetArch); }
  ExprPtr word(int64_t Disp, TypeRef Type = Word) const {
    return Function::load(at(Disp), std::move(Type));
  }

  bool chance(unsigned OneIn) { return Random() % OneIn == 0; }
  template <size_t N> int64_t one(const int64_t (&Of)[N]) {
    return Of[Random() % N];
  }

  ExprPtr constant(const TypeRef &Type) {
    const uint64_t Value = Values[Random() % std::size(Values)];
    return number(Machine::truncated(Value, Type->Size), Type->Size);
  }

  /// A word of the frame, the filter's own or the function's.
  int64_t place(TypeRef &Type) {
    const bool Own = chance(2);
    Type = chance(4) ? Half : Word;
    const int64_t Whole = Own ? one({-0x40, -0x38}) : one({-0x20, -0x18});
    return Type->Size == 4 && chance(2) ? Whole + 4 : Whole;
  }

  ExprPtr as(ExprPtr E, const TypeRef &Type) {
    if (E->Type->Size == Type->Size)
      return E;
    if (E->Type->Size < Type->Size) {
      ExprPtr Wide = HighExpr::makeUnary(
          chance(3) ? NdOp::INT_SEXT : NdOp::INT_ZEXT, std::move(E));
      Wide->Type = Type;
      return Wide;
    }
    return Function::step(NdOp::SUBBYTES, std::move(E), number(0), Type);
  }

  ExprPtr leaf(const TypeRef &Type) {
    switch (Random() % 6) {
    case 0:
      if (chance(8))
        return as(word(Floor - 8), Type);
      return constant(Type);
    case 1:
      return as(Function::parameter(static_cast<int>(Random() % 2)), Type);
    case 2:
      if (chance(4))
        return Function::load(Function::parameter(2), Type);
      // Each of these reads another word.
      if (chance(2) && OthersRead + 1 < SharedWords)
        return Function::load(number(Shared + 8 * ++OthersRead), Type);
      [[fallthrough]];
    case 3: {
      TypeRef Held;
      const int64_t At = place(Held);
      return as(word(At, Held), Type);
    }
    default:
      return Variables ? as(local(static_cast<int>(Random() % Variables)), Type)
                       : number(1, Type->Size);
    }
  }

  ExprPtr value(const TypeRef &Type, unsigned Depth = 2) {
    if (!Depth || chance(3))
      return leaf(Type);
    switch (Random() % 6) {
    case 0:
      return as(decision(Depth - 1), Type);
    case 1:
      if (MayCall && chance(3)) {
        ExprPtr Address = chance(2)
                              ? number(Shared + 8 * (Random() % SharedWords))
                              : at(-0x18);
        ExprPtr Adds = Function::step(NdOp::ATOMIC_ADD, std::move(Address),
                                      value(Type, 0), Type);
        Adds->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
        return Adds;
      }
      if (MayCall && chance(2)) {
        std::vector<ExprPtr> Arguments = {value(Word, Depth - 1)};
        if (chance(3))
          Arguments.push_back(chance(3) ? NeverSet : value(Word, 0));
        return as(Function::called("work", std::move(Arguments)), Type);
      }
      [[fallthrough]];
    case 2: {
      if (!chance(3))
        return Function::step(NdOp::INT_SUB, value(Type, Depth - 1),
                              value(Type, Depth - 1), Type);
      ExprPtr Choice = Function::step(NdOp::SELECT, decision(Depth - 1),
                                      value(Type, Depth - 1), Type);
      Choice->Operands.push_back(value(Type, Depth - 1));
      return Choice;
    }
    default:
      return Function::step(NdOp::INT_ADD, value(Type, Depth - 1),
                            value(Type, Depth - 1), Type);
    }
  }

  ExprPtr decision(unsigned Depth = 2) {
    if (Depth && chance(6))
      return Function::step(chance(2) ? NdOp::BOOL_AND : NdOp::BOOL_OR,
                            decision(Depth - 1), decision(Depth - 1), Truth);
    const TypeRef Type = chance(3) ? Half : Word;
    // How the machine compares.
    if (Depth && chance(4)) {
      const TypeRef Wide = chance(3) ? Half : Word;
      ExprPtr A = value(Wide, Depth - 1);
      ExprPtr B = chance(2) ? constant(Wide) : value(Wide, Depth - 1);
      return is(as(Function::step(chance(2) ? NdOp::INT_SUB : NdOp::INT_ADD,
                                  std::move(A), std::move(B), Wide),
                   Type),
                number(0, Type->Size),
                chance(2) ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL);
    }
    static constexpr NdOp Tests[] = {NdOp::INT_EQUAL, NdOp::INT_NOTEQUAL,
                                     NdOp::INT_LESS, NdOp::INT_SLESS};
    ExprPtr A = value(Type, Depth), B = value(Type, Depth ? Depth - 1 : 0);
    return is(std::move(A), std::move(B), Tests[Random() % 4]);
  }

  /// Statements that assign the same variables on every way.
  void steps(Function &F, unsigned Count, unsigned Depth, va_t Out) {
    for (unsigned I = 0; I < Count; ++I)
      switch (Random() % 8) {
      case 0:
      case 1: {
        ExprPtr Value = value(Word);
        // Mostly a new variable.
        const bool Again = Variables && chance(5);
        F.set(local(static_cast<int>(Again ? Random() % Variables : Variables)),
              std::move(Value));
        Variables += !Again;
        break;
      }
      case 2:
        if (MayCall) {
          F.call("work", {value(Word, 1)});
          break;
        }
        [[fallthrough]];
      case 3:
        if (chance(3)) {
          F.store(chance(3) ? Function::parameter(2)
                            : number(Shared + 8 * (Random() % SharedWords)),
                  value(Word));
          break;
        }
        if (chance(4)) {
          F.store(at(Floor - 8), value(Word, 1));
          break;
        }
        [[fallthrough]];
      case 4:
      case 5:
      case 6: {
        TypeRef Type;
        const int64_t At = place(Type);
        F.store(at(At), value(Type));
        break;
      }
      default: {
        if (!Depth)
          break;
        const unsigned Before = Variables;
        ExprPtr If = decision();
        Function Then, Else;
        steps(Then, 1 + Random() % 2, Depth - 1, Out);
        if (chance(4)) {
          Then.returns(chance(2) ? decision(1) : constant(Half));
        } else if (Out && chance(3)) {
          HighStmt Leaves;
          Leaves.Kind = StmtKind::Goto;
          Leaves.GotoTarget = Out;
          Then.add(std::move(Leaves));
        }
        Variables = Before;
        if (chance(2))
          steps(Else, 1 + Random() % 2, Depth - 1, Out);
        Variables = Before;
        F.decides(std::move(If), Then, Else);
        break;
      }
      }
  }

  std::vector<HighStmt> filter() {
    Function F;
    const va_t End = chance(2) ? NextLabel : 0;
    steps(F, 1 + Random() % 4, 2, End);
    if (End) {
      HighStmt Here;
      Here.Kind = StmtKind::Block;
      Here.Addr = End;
      // What the jump passes sets nothing the end reads.
      Variables = 0;
      F.add(std::move(Here));
    }
    F.returns(chance(4) ? value(Half) : decision());
    return std::move(F.F.Body);
  }
};

TEST(SEHFilterFolding, TheExpressionDoesWhatTheFilterDoes) {
  constexpr uint32_t Filters = 40000;
  unsigned Folded = 0;
  for (uint32_t Seed = 0; Seed < Filters && !HasFatalFailure(); ++Seed) {
    const std::vector<HighStmt> Body = Maker(Seed).filter();
    const ExprPtr Value = fold(Body);
    if (!Value)
      continue;
    ++Folded;
    expectSame(Body, Value, Seed);
  }
  EXPECT_GT(Folded, Filters / 2);
}

const ExprPtr A = Function::parameter(0), B = Function::parameter(1),
              C = Function::parameter(2);
/// A word of the function's frame, and one of the filter's own.
constexpr int64_t Public = -0x20, Own = -0x40;

ExprPtr work(ExprPtr Argument) {
  return Function::called("work", {std::move(Argument)});
}
std::string folded(const Function &F) { return spelled(fold(F.F.Body)); }

TEST(SEHFilterFolding, AReadTakesWhatTheFilterWrote) {
  // `__except (++Tries == 5)`
  Function Counts;
  Counts.store(at(Public), plus(word(Public), number(1)))
      .returns(is(word(Public), number(5)));
  EXPECT_EQ(folded(Counts), "[-32] = [-32] + 1, [-32] == 5");
  Function Keeps;
  Keeps.store(at(Public), A).returns(is(word(Public), number(3)));
  EXPECT_EQ(folded(Keeps), "[-32] = a, a == 3");
  // Half of it is what memory holds.
  Function Halves;
  Halves.store(at(Public), A).returns(is(word(Public, Half), number(3, 4)));
  EXPECT_EQ(folded(Halves), "[-32] = a, [-32]:4 == 3");
}

TEST(SEHFilterFolding, AFrameAddressMayComeThroughAVariable) {
  const ExprPtr Address = local(12);
  Function Saved;
  Saved.set(Address, at(Own)).store(Address, B);
  Saved.returns(is(Function::load(Address), A));
  EXPECT_EQ(folded(Saved), "b == a");

  Function HalfRead;
  HalfRead.set(Address, at(Own)).store(at(Own), B);
  HalfRead.returns(is(Function::load(Address, Half), number(3, 4)));
  EXPECT_EQ(folded(HalfRead), "[-64] = b, [-64]:4 == 3");

  Function Below;
  Below.set(Address, at(Floor - 8)).returns(Function::load(Address));
  EXPECT_EQ(folded(Below), "none");
}

TEST(SEHFilterFolding, ExceptionRecordsNeedTheRightPointerAndWidth) {
  const std::map<VarKey, int64_t> Frames = {
      {varKey(FramePointer->Var), FramePointerAt}};
  const std::set<int64_t> Codes = {Public};
  seh_filter::ExceptionReads Reads(Frames, Own, Arch::X64, &Codes);
  const auto IsInfo = [&](const ExprPtr &E) {
    return seh_filter::callsNamed(Reads.rewrite(E).get(),
                                  seh_filter::kExceptionInformation);
  };
  const auto IsCode = [&](const ExprPtr &E) {
    return seh_filter::callsNamed(Reads.rewrite(E).get(),
                                  seh_filter::kExceptionCode);
  };
  EXPECT_TRUE(IsInfo(word(Own)));
  EXPECT_FALSE(IsInfo(word(Own, Half)));
  EXPECT_TRUE(IsCode(word(Public, Half)));
  EXPECT_FALSE(IsCode(word(Public)));

  const ExprPtr Info = Reads.rewrite(word(Own));
  const ExprPtr Record = Function::load(Info);
  const ExprPtr V = local(12);
  Reads.noteAssign(*V, *Record);
  EXPECT_TRUE(IsCode(Function::load(V, Half)));
  Reads.noteAssign(*V, *A);
  EXPECT_FALSE(IsCode(Function::load(V, Half)));
  EXPECT_FALSE(IsCode(Function::load(Function::load(Info, Half), Half)));
  Record->MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  EXPECT_FALSE(IsCode(Function::load(Record, Half)));

  // An x86 registration can put the pointers below the saved stack
  // pointer. An adjacent word and a partial read are still unavailable.
  seh_filter::FilterFrame Frame;
  Frame.TargetArch = Arch::X64;
  Frame.Frames = &Frames;
  Frame.StackFloor = Floor;
  Frame.PointersSlot = Floor - 8;
  const auto Read = [&](ExprPtr Address, TypeRef Type) {
    Function F;
    F.set(V, std::move(Address)).returns(Function::load(V, std::move(Type)));
    return seh_filter::foldFilterBody(F.F.Body, Frame);
  };
  EXPECT_TRUE(seh_filter::callsNamed(Read(at(Floor - 8), Word).get(),
                                     seh_filter::kExceptionInformation));
  EXPECT_FALSE(Read(at(Floor - 8), Half));
  EXPECT_FALSE(Read(at(Floor - 16), Word));
}

TEST(SEHFilterFolding, AFrameAddressNeedsAllItsBits) {
  const ExprPtr Address = at(Own);
  const ExprPtr Low = Function::step(NdOp::SUBBYTES, Address, number(0), Half);
  const ExprPtr Far = plus(Address, number(uint64_t{1} << 32));
  const ExprPtr Narrow = HighExpr::makeUnary(NdOp::INT_ZEXT, Low);
  Narrow->Type = Word;
  for (const ExprPtr &Other : {Far, Narrow}) {
    EXPECT_FALSE(seh_filter::frameDistance(Other.get(), {}, Arch::X64));
    EXPECT_FALSE(seh_finally::entryDistance(Other.get(), Arch::X64, {}));
    Function F;
    F.store(Address, A).returns(is(Function::load(Other), B));
    EXPECT_NE(folded(F), "a == b");
    size_t Budget = limits::ir::kSEHFilterFrameScanWork;
    EXPECT_TRUE(seh_finally::frameTouches(F.F.Body, Arch::X64, {}, {}, Budget)
                    .escapes());
  }
  const ExprPtr Negative = plus(at(0), number(uint64_t(Own)));
  EXPECT_EQ(seh_filter::frameDistance(Negative.get(), {}, Arch::X64), Own);
  EXPECT_EQ(seh_finally::entryDistance(Negative.get(), Arch::X64, {}), Own);
}

TEST(SEHFilterFolding, AFrameWordCanPointOutsideTheFrame) {
  const ExprPtr V = local(12);
  Function SharedRead;
  SharedRead.set(V, Function::load(word(Public))).returns(is(V, plus(V, B)));
  EXPECT_EQ(folded(SharedRead), "none");
  Function FrameRead;
  FrameRead.set(V, word(Public)).returns(is(V, plus(V, B)));
  EXPECT_EQ(folded(FrameRead), "[-32] == ([-32] + b)");
}

TEST(SEHFilterFolding, WrappingArithmeticPreservesTheReadWidth) {
  Function F;
  F.returns(Function::step(NdOp::INT_ADD, word(Public, Half), A,
                           NdType::makeInt(8, true)));
  EXPECT_EQ(folded(F), "[-32]:4 + a");
}

TEST(SEHFilterFolding, OnlyAWordOfItsOwnThatNoRunFindsGoes) {
  Function Goes;
  Goes.store(at(Own), work(A)).returns(is(word(Own), number(1)));
  EXPECT_EQ(folded(Goes), "work(a) == 1");
  // The next run reads what this one leaves.
  Function First, Then;
  Then.returns(number(2, 4));
  First.decides(is(word(Own), number(0)), Then)
      .store(at(Own), B)
      .returns(is(word(Own), number(1)));
  EXPECT_EQ(folded(First), "([-64] == 0) ? 2 : ([-64] = b, b == 1)");
  Function Sometimes, Sets;
  Sets.store(at(Own), B);
  Sometimes.decides(is(A, number(0)), Sets).returns(is(word(Own), number(1)));
  EXPECT_EQ(folded(Sometimes), "(a == 0) ? ([-64] = b, b == 1) : ([-64] == 1)");
  // Half of it is what memory holds, behind the call that made it.
  Function Halves;
  Halves.store(at(Own), work(A)).returns(is(word(Own, Half), number(3, 4)));
  EXPECT_EQ(folded(Halves), "[-64] = work(a), [-64]:4 == 3");
  // Neither its neighbour nor a call changes it.
  Function Apart;
  Apart.store(at(Own), B).store(at(Own + 8), A).call("work", {A});
  Apart.returns(is(word(Own), word(Own + 8)));
  EXPECT_EQ(folded(Apart), "work(a), b == a");
}

TEST(SEHFilterFolding, WhatRunsBehindACallReadsWhatItLeft) {
  const ExprPtr Holds = is(word(Public), number(1)), T = local(0);
  const auto Either = [](ExprPtr First, ExprPtr Then) {
    return Function::step(NdOp::BOOL_OR, std::move(First), std::move(Then),
                          Truth);
  };
  Function Reads, Kept, Stored, Through;
  Reads.store(at(Public), B).returns(Either(work(A), Holds));
  EXPECT_EQ(folded(Reads), "[-32] = b, work(a) || ([-32] == 1)");
  Kept.store(at(Public), B).store(at(Own), work(A));
  Kept.returns(Either(word(Own), Holds));
  EXPECT_EQ(folded(Kept), "[-32] = b, work(a) || ([-32] == 1)");
  Stored.store(at(Public), B).store(at(Public + 8), work(A)).returns(Holds);
  EXPECT_EQ(folded(Stored), "[-32] = b, [-24] = work(a), [-32] == 1");
  // So does what runs behind a write to any place.
  Through.store(at(Public), B).store(C, A).returns(Holds);
  EXPECT_EQ(folded(Through), "[-32] = b, [c] = a, [-32] == 1");
  // What was read before it cannot be read behind it.
  Function Before, Tests, Then;
  Before.set(T, word(Public)).returns(Either(work(A), is(T, number(1))));
  EXPECT_EQ(folded(Before), "none");
  Then.returns(T);
  Tests.set(T, word(Public)).decides(is(work(A), B), Then).returns(B);
  EXPECT_EQ(folded(Tests), "none");
}

TEST(SEHFilterFolding, ACallRunsOnceOnEveryWayInItsOrder) {
  const ExprPtr T = local(0), U = local(1);
  const auto After = [&](const std::function<void(Function &)> &Rest) {
    Function F;
    F.set(T, work(A));
    Rest(F);
    return folded(F);
  };
  EXPECT_EQ(After([&](Function &F) { F.returns(is(T, B)); }), "work(a) == b");
  // For what it does alone, and again.
  EXPECT_EQ(After([&](Function &F) { F.set(U, T).returns(B); }), "work(a), b");
  EXPECT_EQ(After([&](Function &F) {
              F.call("work", {T}).set(T, work(B)).returns(is(T, A));
            }),
            "work(work(a)), work(b) == a");
  EXPECT_EQ(After([&](Function &F) { F.returns(is(plus(T, T), B)); }), "none");
  // What reads it has no value, or takes the place of its own.
  EXPECT_EQ(After([&](Function &F) { F.set(U, plus(T, T)).returns(B); }),
            "none");
  EXPECT_EQ(After([&](Function &F) { F.set(T, B).returns(T); }), "none");
  // Read on one way, or where C may skip it.
  EXPECT_EQ(After([&](Function &F) {
              Function Then;
              Then.returns(T);
              F.decides(is(B, number(0)), Then).returns(B);
            }),
            "none");
  for (const ExprPtr &Read : {T, work(T)})
    EXPECT_EQ(After([&](Function &F) {
                F.returns(Function::step(NdOp::BOOL_AND, B, Read, Truth));
              }),
              "none");
  // Behind another one.
  EXPECT_EQ(After([&](Function &F) {
              F.set(U, work(B)).call("work", {U}).returns(is(T, B));
            }),
            "none");
  // C puts two operands in no order.
  EXPECT_EQ(After([&](Function &F) { F.returns(is(T, work(B))); }), "none");
  EXPECT_EQ(After([&](Function &F) { F.set(U, is(T, work(B))).returns(B); }),
            "none");
  EXPECT_EQ(After([&](Function &F) { F.returns(is(T, word(Public))); }),
            "none");
}

TEST(SEHFilterFolding, AnAtomicOperationRunsOnce) {
  ExprPtr Adds = Function::step(NdOp::ATOMIC_ADD, number(Shared), number(1));
  Adds->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  Function Once;
  Once.set(local(0), Adds).returns(is(local(0), number(1)));
  EXPECT_EQ(folded(Once), "add(4096, 1) == 1");
  Function Twice;
  Twice.set(local(0), Adds).returns(is(local(0), plus(local(0), B)));
  EXPECT_EQ(folded(Twice), "none");
}

TEST(SEHFilterFolding, ADifferenceIsAComparisonAtItsOwnWidth) {
  const auto Decides = [](ExprPtr Value, uint16_t Size = 8) {
    Function F;
    F.returns(is(std::move(Value), number(0, Size)));
    return folded(F);
  };
  const ExprPtr Difference = Function::step(NdOp::INT_SUB, A, B);
  EXPECT_EQ(Decides(Difference), "a == b");
  EXPECT_EQ(Decides(plus(A, number(5))), "a == -5");
  // Not what half as many bits make of the constant.
  EXPECT_EQ(Decides(plus(A, number(5, 4))), "(a + 5) == 0");
  // The upper halves may differ.
  EXPECT_EQ(
      Decides(Function::step(NdOp::SUBBYTES, Difference, number(0), Half), 4),
      "((a - b):4) == 0");
}

// `ExSystemExceptionFilter()`: the thread's previous mode.
TEST(SEHFilterFolding, AFilterAsksItsThread) {
  const TypeRef Byte = NdType::makeInt(1, false);
  ExprPtr Thread = Function::load(number(0x188));
  Thread->MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  Function F;
  F.store(at(Own), Thread)
      .store(at(Own + 8), Function::load(plus(word(Own), number(0x232)), Byte))
      .returns(is(word(Own + 8, Byte), number(0, 1), NdOp::INT_NOTEQUAL));
  EXPECT_EQ(folded(F), "[gs:[392] + 562]:1 != 0");
  // Its segment holds none of the frame's words.
  ExprPtr There = word(Own);
  There->MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  Function Reads, Writes;
  Reads.store(at(Own), A).returns(is(There, number(1)));
  EXPECT_EQ(folded(Reads), "gs:[-64] == 1");
  Writes.store(at(Own), A);
  Writes.F.Body.back().MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  Writes.returns(is(word(Own), number(1)));
  EXPECT_EQ(folded(Writes), "gs:[-64] = a, [-64] == 1");
}

TEST(SEHFilterFolding, WhatNoExpressionSaysLeavesTheFilterACall) {
  const auto Decides = [](ExprPtr Value) {
    Function F;
    F.returns(is(std::move(Value), number(1)));
    return folded(F);
  };
  EXPECT_EQ(Decides(work(A)), "work(a) == 1");
  ExprPtr Call = work(A);
  Call->IsIndirectCall = true;
  EXPECT_EQ(Decides(Call), "none");
  Call = work(A);
  Call->DoesNotReturn = true;
  EXPECT_EQ(Decides(Call), "none");
  Call = work(A);
  Call->IntrinsicId = Intrinsic::Rdtsc;
  EXPECT_EQ(Decides(Call), "none");
  ExprPtr Ordered = word(Public);
  Ordered->MemoryOrdering = NdMemoryOrdering::Acquire;
  EXPECT_EQ(Decides(Ordered), "none");
}

TEST(SEHFilterFolding, OnlyARegisterTheFilterNeverSetsStaysOne) {
  Function Never;
  Never.returns(Function::called("work", {A, NeverSet}));
  EXPECT_EQ(folded(Never), "work(a, v1001)");
  // This one holds what no expression can say.
  Function Unknown;
  Unknown.set(local(1), HighExpr::makeUndef(8))
      .returns(Function::called("work", {A, local(1)}));
  EXPECT_EQ(folded(Unknown), "none");
}

TEST(SEHFilterFolding, TheStackItRunsOnHoldsNothingOfTheValue) {
  Function Keeps;
  Keeps.store(at(Floor - 8), B).returns(is(A, number(1)));
  EXPECT_EQ(folded(Keeps), "a == 1");
  Function Reads;
  Reads.store(at(Floor - 8), B).returns(is(word(Floor - 8), number(1)));
  EXPECT_EQ(folded(Reads), "none");
  // Where nobody knows how far down it has come.
  ExprPtr Top = Function::variable(MedVar::Reg, 92,
                                   getTargetRegInfo(Arch::X64).StackPointer);
  Top->Var.SSAVer = 1;
  for (const int64_t At : {int64_t{0}, Floor - 8}) {
    const ExprPtr Address =
        At ? at(At) : Function::step(NdOp::INT_SUB, Top, number(8));
    Function Argument, Runs;
    Argument.store(Address, B).returns(is(A, number(1)));
    EXPECT_EQ(folded(Argument), "a == 1");
    Runs.store(Address, work(B)).returns(is(A, number(1)));
    EXPECT_EQ(folded(Runs), "none");
  }
}

/// The registration's entry stack and the stack a filter runs on have
/// different origins. Both use 32-bit addresses, even on a 64-bit host.
namespace registration {
ExprPtr variable(decltype(MedVar::Kind) Kind, int Id, uint64_t Register = 0) {
  ExprPtr E = Function::variable(Kind, Id, Register, Half);
  E->Var.TheArch = Arch::X86;
  return E;
}

ExprPtr below(int64_t Offset) {
  const auto SP = getTargetRegInfo(Arch::X86).StackPointer;
  return Function::step(NdOp::INT_SUB, variable(MedVar::Reg, 91, SP),
                        number(-Offset, Half->Size), Half);
}

seh_filter::RegistrationFilterFrame frame() {
  seh_filter::RegistrationFilterFrame Frame;
  Frame.TargetArch = Arch::X86;
  Frame.IsPrivate = [](int64_t At, const HighExpr &) { return At < OwnWords; };
  Frame.IsReachable = [](int64_t At) { return At >= OwnWords; };
  Frame.FreeBelow = Floor;
  return Frame;
}

ExprPtr decision(const Function &F,
                 const seh_filter::RegistrationFilterFrame &Frame = frame()) {
  return seh_filter::foldRegistrationFilterBody(F.F.Body, Frame);
}

TEST(RegistrationFilterFolding, TheEntryCanFollowTheCommonReturn) {
  auto Frame = frame();
  Frame.Entry = 0x120;
  HighStmt Result;
  Result.Kind = StmtKind::Return;
  Result.Addr = 0x100;
  const auto Value = variable(MedVar::Reg, 1);
  Result.RetVal = Value;
  HighStmt Set;
  Set.Kind = StmtKind::Assign;
  Set.Addr = *Frame.Entry;
  Set.Dst = Value;
  Set.Val = number(1, 4);
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = Result.Addr;
  const std::vector<HighStmt> Body{Result, Set, Jump};
  const auto Folded = seh_filter::foldRegistrationFilterBody(Body, Frame);
  ASSERT_TRUE(Folded);
  Machine M;
  EXPECT_EQ(M.value(Folded), 1u);
  Frame.Entry = 0x124;
  EXPECT_FALSE(seh_filter::foldRegistrationFilterBody(Body, Frame));
}

TEST(RegistrationFilterFolding, TheExpressionDoesWhatTheFilterDoes) {
  const std::map<VarKey, int64_t> Frames = {
      {varKey(FramePointer->Var), FramePointerAt}};
  auto Frame = frame();
  Frame.Frames = &Frames;
  // The generator can also name words below the parent's usual floor.
  Frame.FreeBelow = Lowest;
  constexpr uint32_t Filters = 20000;
  unsigned Folded = 0;
  for (uint32_t Seed = 0; Seed < Filters && !HasFatalFailure(); ++Seed) {
    const auto Body = Maker(Seed, Arch::X86).filter();
    if (const ExprPtr Value =
            seh_filter::foldRegistrationFilterBody(Body, Frame)) {
      ++Folded;
      expectSame(Body, Value, Seed, RegistrationBottom);
    }
  }
  EXPECT_GT(Folded, Filters / 2);
}

TEST(RegistrationFilterFolding, TheFilterStackIsNotTheRegistrationFrame) {
  auto Frame = frame();
  const auto SP = getTargetRegInfo(Arch::X86).StackPointer;
  const auto Top = variable(MedVar::Reg, 93, SP);
  Top->Var.SSAVer = 1;
  Frame.Stack = seh_filter::FilterStack{varKey(Top->Var), Floor};
  const auto Save = Function::step(NdOp::INT_SUB, Top, number(4, 4), Half);
  Function F;
  F.store(below(Public), number(27, 4))
      .store(Save, number(9, 4))
      .returns(Function::step(NdOp::INT_SUB,
                              Function::load(below(Public), Half),
                              Function::load(Save, Half), Half));
  const ExprPtr Value = decision(F, Frame);
  ASSERT_TRUE(Value);
  Machine M;
  EXPECT_EQ(M.value(Value), 18u);
  EXPECT_EQ(M.load(Stack + Public, 4), 27u);
  EXPECT_EQ(M.load(Stack + Floor - 8, 4), 0u);
}

TEST(RegistrationFilterFolding, AComparisonDoesNotNarrowTheOtherDecision) {
  const auto X = variable(MedVar::Param, 0);
  Function F, Then;
  Then.returns(is(X, number(1, 4)));
  F.decides(X, Then).returns(number(UINT32_MAX, 4));
  const ExprPtr Choice = decision(F);
  ASSERT_TRUE(Choice);
  ASSERT_TRUE(Choice->Type);
  EXPECT_EQ(Choice->Type->Size, 4u);
  expectSame(F.F.Body, Choice, 35);
}

TEST(RegistrationFilterFolding, ACallBeforeAChoiceRunsOnEitherPath) {
  const auto Argument = variable(MedVar::Param, 0);
  const auto Name = variable(MedVar::Temp, 100);
  ExprPtr Choice = Function::step(NdOp::SELECT, Argument, Name, Half);
  Choice->Operands.push_back(number(7, 4));
  Function F;
  F.set(Name, Function::called("work", {Argument}, Half)).returns(Choice);
  const ExprPtr Value = decision(F);
  ASSERT_TRUE(Value);
  expectSame(F.F.Body, Value, 31);
  auto NoSpace = frame();
  NoSpace.FreeBelow.reset();
  EXPECT_FALSE(decision(F, NoSpace));
}

TEST(RegistrationFilterFolding, ExceptionInformationKeepsThePointerWidth) {
  auto Frame = frame();
  Frame.PointersSlot = Public;
  Function F;
  F.returns(Function::load(below(Public), Half));
  const ExprPtr Read = decision(F, Frame);
  ASSERT_TRUE(
      seh_filter::callsNamed(Read.get(), seh_filter::kExceptionInformation));
  ASSERT_TRUE(Read->Type);
  EXPECT_EQ(Read->Type->Kind, NdTypeKind::Ptr);
  EXPECT_EQ(Read->Type->Size, getTargetRegInfo(Arch::X86).PointerSize);
}

TEST(RegistrationFilterFolding, AChangedPointerCannotNameExceptionInformation) {
  auto Frame = frame();
  Frame.PointersSlot = Public;
  Function F;
  F.store(below(Public + 1), number(9, 1))
      .returns(Function::load(below(Public), Half));
  EXPECT_FALSE(decision(F, Frame));
  Function Short;
  Short.returns(Function::load(below(Public), Truth));
  const ExprPtr Read = decision(Short, Frame);
  ASSERT_TRUE(Read);
  EXPECT_EQ(Read->Kind, ExprKind::Load);
}

TEST(RegistrationFilterFolding, ASecondInvocationSeesThePreviousStore) {
  const auto X = variable(MedVar::Param, 0);
  Function F, Then;
  // One path reads the upper half of a private slot. Another writes all
  // its bytes. The next invocation still sees that write.
  Then.returns(Function::load(below(Own + 2), NdType::makeInt(2, false)));
  F.decides(X, Then).store(below(Own), number(0x43210000, 4)).returns(X);
  const ExprPtr Value = decision(F);
  ASSERT_TRUE(Value);
  Machine M;
  EXPECT_EQ(M.value(Value), 0u);
  M.Arguments[0] = 1;
  EXPECT_EQ(M.value(Value), 0x4321u);
}

TEST(RegistrationFilterFolding, TheTestCanChangeWhatTheNextOperandReads) {
  Function F;
  const auto Test = Function::called("work", {}, Half);
  F.store(below(Public), number(9, 4))
      .returns(Function::step(
          NdOp::BOOL_OR, Test,
          is(Function::load(below(Public), Half), number(12, 4)), Truth));
  const ExprPtr Value = decision(F);
  ASSERT_TRUE(Value);
  expectSame(F.F.Body, Value, 29013);
}

TEST(RegistrationFilterFolding, ADeadStoreStillRunsItsCallsInOrder) {
  const auto T = variable(MedVar::Temp, 101);
  Function F;
  F.set(T, Function::called("first", {number(1, 4)}, Half))
      .store(below(Own),
             Function::step(NdOp::INT_ADD, T,
                            Function::called("second", {number(2, 4)}, Half),
                            Half))
      .returns(number(0, 4));
  const ExprPtr Value = decision(F);
  ASSERT_TRUE(Value);
  expectSame(F.F.Body, Value, 192595);
}

TEST(RegistrationFilterFolding, ACallCannotMoveBeforeAnEarlierRead) {
  const auto T = variable(MedVar::Temp, 101);
  const auto Call = Function::called("work", {number(1, 4)}, Half);
  Function F;
  F.set(T, Function::load(below(Public), Half))
      .returns(Function::step(NdOp::INT_SUB, Call, T, Half));
  const ExprPtr Value = decision(F);
  ASSERT_TRUE(Value);
  expectSame(F.F.Body, Value, 1560);
}

TEST(RegistrationFilterFolding, AVariableKeepsOneReadOfSharedMemory) {
  const auto T = variable(MedVar::Temp, 101);
  const auto Read = Function::load(number(Shared, 4), Half);
  Function F;
  F.set(T, Read).returns(Function::step(NdOp::INT_ADD, T, T, Half));
  const ExprPtr Value = decision(F);
  ASSERT_TRUE(Value);
  expectSame(F.F.Body, Value, 0);
  Function Store;
  Store.store(below(Public), Read).returns(Function::load(below(Public), Half));
  const ExprPtr Kept = decision(Store);
  ASSERT_TRUE(Kept);
  expectSame(Store.F.Body, Kept, 1);
}

TEST(RegistrationFilterFolding, ArgumentSetupCannotSwallowAnEffect) {
  const auto SP = getTargetRegInfo(Arch::X86).StackPointer;
  const auto Top = variable(MedVar::Reg, 93, SP);
  Top->Var.SSAVer = 1;
  const auto Address = Function::step(NdOp::INT_SUB, Top, number(4, 4), Half);
  Function Effect;
  Effect.store(Address, Function::called("work", {}, Half))
      .returns(number(1, 4));
  EXPECT_FALSE(decision(Effect));
  Function Ordered;
  Ordered.store(Address, number(5, 4)).returns(number(1, 4));
  Ordered.F.Body.front().MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  EXPECT_FALSE(decision(Ordered));
  auto Observed = Function::load(below(Public), Half);
  Observed->SourceObservedLoad = true;
  Function Read;
  Read.store(Address, Observed).returns(number(0, 4));
  EXPECT_FALSE(decision(Read));
}

/// A value computed before a second call or a partial write can be needed
/// several times, including on just one of a branch's paths. Compare the
/// calls and memory as well as the decision, in both C evaluation orders.
TEST(RegistrationFilterFolding, KeptWordsHaveTheirOriginalValues) {
  const auto X = variable(MedVar::Param, 0);
  const auto Y = variable(MedVar::Param, 1);
  const auto T = variable(MedVar::Temp, 101);
  const auto U = variable(MedVar::Temp, 102);
  const auto Load = [](int64_t At) { return Function::load(below(At), Half); };
  const auto Call = [](ExprPtr Argument) {
    return Function::called("work", {std::move(Argument)}, Half);
  };
  unsigned Folded = 0;
  constexpr unsigned Cases = 1024;
  for (unsigned I = 0; I < Cases && !HasFatalFailure(); ++I) {
    SCOPED_TRACE(I);
    Function F;
    const int64_t At = (I & 1) ? Public : Own;
    F.store(below(At), Y);
    F.set(T, (I & 2) ? Call(X) : Load(At));
    if (I & 4)
      F.store(below(At + ((I & 8) ? 1 : 0)), number(7, (I & 8) ? 1 : 4));
    if (I & 16)
      F.does(Call(Y));
    F.set(U, (I & 32) ? Call(T) : Load(Public));
    if (I & 64)
      F.store(below(Public), (I & 128) ? U : T);
    const auto Result = Function::step(NdOp::INT_SUB, T, U, Half);
    if (I & 256) {
      Function Then;
      Then.returns((I & 512) ? Load(At) : Y);
      F.decides(X, Then);
    }
    F.returns(Result);
    if (const ExprPtr Value = decision(F)) {
      ++Folded;
      expectSame(F.F.Body, Value, I);
    }
  }
  EXPECT_GT(Folded, Cases / 2);
}
} // namespace registration
} // namespace
