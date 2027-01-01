//===- MedFlagConditionsTests.cpp - Flags read as their comparison --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Checks that a condition on the flags another block set, or that an earlier
/// condition chose, becomes a comparison of the numbers and holds for the same
/// ones.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/med/flags/MedFlagsDetail.h"

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <map>
#include <tuple>
#include <vector>

using namespace neverd;

namespace {

/// The flags of taking one number from another. Machines differ in the carry:
/// x86 sets it for a borrow, ARM for none.
struct Flags {
  MedVar Zero, Negative, Overflow, Carry;
  bool CarryIsBorrow = true;
};

/// The conditions that instructions test, by their x86 names.
constexpr const char *Conditions[] = {"e", "ne", "l",  "ge", "le",
                                      "g", "b",  "ae", "be", "a"};

/// A function over byte-wide numbers whose first block sets flags and whose
/// second one tests them.
class FlagProgram {
public:
  FlagProgram() {
    Func.Blocks.resize(2);
    Func.Blocks[0].Id = 0;
    Func.Blocks[0].Succs = {1};
    Func.Blocks[1].Id = 1;
    Func.Blocks[1].Preds = {0};
  }

  static MedVar number(int Index) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.Id = Index;
    V.Size = 1;
    V.RegOff = static_cast<uint64_t>(Index) * 8;
    return V;
  }

  MedVar value(MedVar::VarKind Kind) {
    MedVar V;
    V.Kind = Kind;
    V.Id = NextId++;
    V.Size = 1;
    return V;
  }

  MedVar add(unsigned Block, NdOp Opcode, MedVar::VarKind Kind,
             std::initializer_list<MedVar> Inputs) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = value(Kind);
    for (const MedVar &Input : Inputs)
      Op.addInput(Input);
    Func.Blocks[Block].Ops.push_back(Op);
    return Op.Output;
  }
  MedVar temp(unsigned Block, NdOp Opcode,
              std::initializer_list<MedVar> Inputs) {
    return add(Block, Opcode, MedVar::Temp, Inputs);
  }

  Flags compare(unsigned Block, const MedVar &A, const MedVar &B,
                bool CarryIsBorrow) {
    const MedVar Zero = MedVar::makeConst(0, 1);
    const MedVar Result = temp(Block, NdOp::INT_SUB, {A, B});
    Flags F;
    F.CarryIsBorrow = CarryIsBorrow;
    F.Zero = add(Block, NdOp::INT_EQUAL, MedVar::Flag, {Result, Zero});
    F.Negative = add(Block, NdOp::INT_SLESS, MedVar::Flag, {Result, Zero});
    F.Overflow = add(Block, NdOp::INT_SBOR, MedVar::Flag, {A, B});
    if (CarryIsBorrow)
      F.Carry = add(Block, NdOp::INT_LESS, MedVar::Flag, {A, B});
    else
      F.Carry = add(Block, NdOp::BOOL_NOT, MedVar::Flag,
                    {temp(Block, NdOp::INT_LESS, {A, B})});
    return F;
  }

  /// The flags of \p Then where \p Condition holds, else those of \p Otherwise.
  Flags choose(unsigned Block, const MedVar &Condition, const Flags &Then,
               const Flags &Otherwise) {
    const auto Choose = [&](const MedVar &X, const MedVar &Y) {
      return add(Block, NdOp::SELECT, MedVar::Flag, {Condition, X, Y});
    };
    Flags F;
    F.CarryIsBorrow = Then.CarryIsBorrow;
    F.Zero = Choose(Then.Zero, Otherwise.Zero);
    F.Negative = Choose(Then.Negative, Otherwise.Negative);
    F.Overflow = Choose(Then.Overflow, Otherwise.Overflow);
    F.Carry = Choose(Then.Carry, Otherwise.Carry);
    return F;
  }

  /// The condition \p Name of \p F, as an instruction computes it.
  MedVar test(unsigned Block, llvm::StringRef Name, const Flags &F) {
    const auto Not = [&](const MedVar &V) {
      return temp(Block, NdOp::BOOL_NOT, {V});
    };
    const auto Borrow = [&](bool Negated) {
      return Negated == F.CarryIsBorrow ? Not(F.Carry)
                                        : temp(Block, NdOp::COPY, {F.Carry});
    };
    if (Name == "e")
      return temp(Block, NdOp::COPY, {F.Zero});
    if (Name == "ne")
      return Not(F.Zero);
    if (Name == "b")
      return Borrow(false);
    if (Name == "ae")
      return Borrow(true);
    if (Name == "be")
      return temp(Block, NdOp::BOOL_OR, {Borrow(false), F.Zero});
    if (Name == "a")
      return temp(Block, NdOp::BOOL_AND, {Borrow(true), Not(F.Zero)});
    const bool Less = Name == "l" || Name == "le";
    const MedVar Order =
        temp(Block, Less ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
             {F.Negative, F.Overflow});
    if (Name == "le")
      return temp(Block, NdOp::BOOL_OR, {F.Zero, Order});
    if (Name == "g")
      return temp(Block, NdOp::BOOL_AND, {Not(F.Zero), Order});
    return Order;
  }

  /// Something that reads \p Values, the only ones that matter, and nothing
  /// that none of them needs.
  void keep(unsigned Block, std::initializer_list<MedVar> Values) {
    for (const MedVar &V : Values) {
      MedOp Op;
      Op.Opcode = NdOp::RETURN;
      Op.addInput(V);
      Func.Blocks[Block].Ops.push_back(Op);
    }
    while (dropUnread())
      ;
  }

  void fold() { foldFlagConditions(Func); }

  const MedOp *definition(const MedVar &V) const {
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Kind == V.Kind && Op.Output == V)
          return &Op;
    return nullptr;
  }

  bool has(NdOp Opcode) const {
    return llvm::any_of(Func.Blocks, [&](const MedBlock &Block) {
      return llvm::any_of(Block.Ops,
                          [&](const MedOp &Op) { return Op.Opcode == Opcode; });
    });
  }

  bool readsFlags() const {
    return llvm::any_of(Func.Blocks, [](const MedBlock &Block) {
      return llvm::any_of(Block.Ops, [](const MedOp &Op) {
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].Kind == MedVar::Flag)
            return true;
        return false;
      });
    });
  }

  /// What each value read by keep() is where the numbers are \p Numbers.
  std::vector<uint8_t> run(llvm::ArrayRef<uint8_t> Numbers) const {
    std::map<std::tuple<int, int, int>, uint8_t> Values;
    const auto Key = [](const MedVar &V) {
      return std::tuple<int, int, int>(V.Kind, V.Id, V.SSAVer);
    };
    for (size_t I = 0; I < Numbers.size(); ++I)
      Values[Key(number(static_cast<int>(I)))] = Numbers[I];
    std::vector<uint8_t> Kept;
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops) {
        std::array<uint8_t, 3> In = {};
        for (unsigned I = 0; I < Op.NumInputs && I < In.size(); ++I) {
          if (Op.Inputs[I].isConst()) {
            In[I] = static_cast<uint8_t>(Op.Inputs[I].ConstVal);
            continue;
          }
          const auto Found = Values.find(Key(Op.Inputs[I]));
          EXPECT_NE(Found, Values.end()) << "a value is read before it is set";
          if (Found != Values.end())
            In[I] = Found->second;
        }
        if (Op.Opcode == NdOp::RETURN)
          Kept.push_back(In[0]);
        else
          Values[Key(Op.Output)] = compute(Op.Opcode, In);
      }
    return Kept;
  }

  MedFunc Func;

private:
  static bool reads(const MedOp &Op, const MedVar &V) {
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (Op.Inputs[I].Kind == V.Kind && Op.Inputs[I] == V)
        return true;
    return false;
  }

  bool isRead(const MedVar &V) const {
    return llvm::any_of(Func.Blocks, [&](const MedBlock &Block) {
      return llvm::any_of(Block.Phis,
                          [&](const PhiNode &Phi) {
                            return llvm::any_of(Phi.Args, [&](const auto &Arg) {
                              return Arg.second.Kind == V.Kind &&
                                     Arg.second == V;
                            });
                          }) ||
             llvm::any_of(Block.Ops,
                          [&](const MedOp &Op) { return reads(Op, V); });
    });
  }

  bool dropUnread() {
    size_t Dropped = 0;
    for (MedBlock &Block : Func.Blocks)
      Dropped += std::erase_if(Block.Ops, [&](const MedOp &Op) {
        return Op.Opcode != NdOp::RETURN && !isRead(Op.Output);
      });
    return Dropped != 0;
  }

  static uint8_t compute(NdOp Opcode, const std::array<uint8_t, 3> &In) {
    const uint8_t A = In[0], B = In[1];
    const auto SA = static_cast<int8_t>(A), SB = static_cast<int8_t>(B);
    const uint8_t Difference = static_cast<uint8_t>(A - B);
    const uint8_t Sum = static_cast<uint8_t>(A + B);
    switch (Opcode) {
    case NdOp::COPY:
      return A;
    case NdOp::INT_ADD:
      return Sum;
    case NdOp::INT_SUB:
      return Difference;
    case NdOp::INT_EQUAL:
      return A == B;
    case NdOp::INT_NOTEQUAL:
      return A != B;
    case NdOp::INT_LESS:
      return A < B;
    case NdOp::INT_LESSEQUAL:
      return A <= B;
    case NdOp::INT_SLESS:
      return SA < SB;
    case NdOp::INT_SLESSEQUAL:
      return SA <= SB;
    case NdOp::INT_CARRY:
      return Sum < A;
    case NdOp::INT_SOVF:
      return static_cast<uint8_t>((~(A ^ B) & (A ^ Sum)) >> 7) & 1;
    case NdOp::INT_SBOR:
      return static_cast<uint8_t>(((A ^ B) & (A ^ Difference)) >> 7) & 1;
    case NdOp::BOOL_NOT:
      return !A;
    case NdOp::BOOL_AND:
      return A && B;
    case NdOp::BOOL_OR:
      return A || B;
    case NdOp::BOOL_XOR:
      return !A != !B;
    case NdOp::SELECT:
      return A ? B : In[2];
    default:
      ADD_FAILURE() << "no meaning for opcode " << static_cast<int>(Opcode);
      return 0;
    }
  }

  int NextId = 100;
};

/// Numbers around which the signed, the unsigned and the wrapped order differ.
constexpr uint8_t Edges[] = {0,    1,    2,    0x3F, 0x40, 0x7E, 0x7F,
                             0x80, 0x81, 0xBF, 0xC0, 0xFE, 0xFF};

/// Folds \p Program and expects what it keeps to be the same for all numbers
/// made of \p Of, the first \p Count of the function's.
void expectSameAfterFold(FlagProgram &Program, llvm::ArrayRef<uint8_t> Of,
                         unsigned Count) {
  const FlagProgram Before = Program;
  Program.fold();
  size_t Ways = 1;
  for (unsigned I = 0; I < Count; ++I)
    Ways *= Of.size();
  for (size_t Way = 0; Way < Ways; ++Way) {
    llvm::SmallVector<uint8_t, 4> Numbers;
    for (size_t Rest = Way; Numbers.size() < Count; Rest /= Of.size())
      Numbers.push_back(Of[Rest % Of.size()]);
    ASSERT_EQ(Before.run(Numbers), Program.run(Numbers)) << "way " << Way;
  }
}

bool comparesNumbers(const MedOp *Op, const MedVar &A, const MedVar &B) {
  if (!Op || Op->NumInputs != 2)
    return false;
  switch (Op->Opcode) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
    return (Op->Inputs[0] == A && Op->Inputs[1] == B) ||
           (Op->Inputs[0] == B && Op->Inputs[1] == A);
  default:
    return false;
  }
}

TEST(MedFlagConditions, ATestInAnotherBlockComparesTheNumbers) {
  const MedVar A = FlagProgram::number(0), B = FlagProgram::number(1);
  for (const bool CarryIsBorrow : {true, false})
    for (const char *Name : Conditions) {
      SCOPED_TRACE(std::string(Name) + (CarryIsBorrow ? " x86" : " arm"));
      FlagProgram Program;
      const Flags F = Program.compare(0, A, B, CarryIsBorrow);
      const MedVar Test = Program.test(1, Name, F);
      Program.keep(1, {Test});
      expectSameAfterFold(Program, Edges, 2);
      const llvm::StringRef Tests(Name);
      // One flag, or its negation, stays that; what combines two is one
      // comparison, and nothing keeps the flags it read.
      if (Tests == "e" || Tests == "ne" || Tests == "b" || Tests == "ae")
        continue;
      EXPECT_TRUE(comparesNumbers(Program.definition(Test), A, B));
      EXPECT_FALSE(Program.readsFlags());
      EXPECT_FALSE(Program.has(NdOp::INT_SBOR));
      EXPECT_FALSE(Program.has(NdOp::INT_SUB));
    }
}

TEST(MedFlagConditions, ANumberComparedWithZeroIsRead) {
  // `test eax, eax` sets the flags by the number itself.
  const MedVar A = FlagProgram::number(0), Zero = MedVar::makeConst(0, 1);
  for (const char *Name : {"l", "ge", "le", "g"}) {
    SCOPED_TRACE(Name);
    FlagProgram Program;
    Flags F;
    F.Zero = Program.add(0, NdOp::INT_EQUAL, MedVar::Flag, {A, Zero});
    F.Negative = Program.add(0, NdOp::INT_SLESS, MedVar::Flag, {A, Zero});
    F.Overflow = F.Carry = Zero;
    const MedVar Test = Program.test(1, Name, F);
    Program.keep(1, {Test});
    expectSameAfterFold(Program, Edges, 1);
    EXPECT_TRUE(comparesNumbers(Program.definition(Test), A, Zero));
  }
}

TEST(MedFlagConditions, WhatOneComparisonDoesNotTellStays) {
  const MedVar A = FlagProgram::number(0), B = FlagProgram::number(1),
               C = FlagProgram::number(2);
  enum { TwoSubtractions, SignedAndUnsigned, Sum, Joined, Cases };
  for (int Case = 0; Case < Cases; ++Case) {
    SCOPED_TRACE(Case);
    FlagProgram Program;
    const Flags F = Program.compare(0, A, B, true);
    MedVar Test;
    switch (Case) {
    case TwoSubtractions: {
      const Flags Other = Program.compare(0, A, C, true);
      Test = Program.temp(1, NdOp::INT_NOTEQUAL, {F.Negative, Other.Overflow});
      break;
    }
    case SignedAndUnsigned:
      Test = Program.temp(1, NdOp::BOOL_OR,
                          {F.Carry, Program.temp(1, NdOp::INT_NOTEQUAL,
                                                 {F.Negative, F.Overflow})});
      break;
    case Sum: {
      // `add` leaves the sign of a sum and the overflow of making it.
      const MedVar Result = Program.temp(0, NdOp::INT_ADD, {A, B});
      const MedVar Sign = Program.add(0, NdOp::INT_SLESS, MedVar::Flag,
                                      {Result, MedVar::makeConst(0, 1)});
      const MedVar Wraps = Program.add(0, NdOp::INT_SOVF, MedVar::Flag, {A, B});
      Test = Program.temp(1, NdOp::INT_NOTEQUAL, {Sign, Wraps});
      break;
    }
    case Joined: {
      // The sign that a join brings is the one of no single comparison.
      PhiNode Phi;
      Phi.Output = Program.value(MedVar::Flag);
      Phi.Args = {{0, F.Negative}};
      Program.Func.Blocks[1].Phis.push_back(Phi);
      Test = Program.temp(1, NdOp::INT_NOTEQUAL, {Phi.Output, F.Overflow});
      break;
    }
    }
    Program.keep(1, {Test});
    const MedOp Before = *Program.definition(Test);
    Program.fold();
    const MedOp *After = Program.definition(Test);
    ASSERT_TRUE(After);
    EXPECT_EQ(After->Opcode, Before.Opcode);
    EXPECT_EQ(After->Inputs[0], Before.Inputs[0]);
    EXPECT_EQ(After->Inputs[1].Kind, Before.Inputs[1].Kind);
  }
}

TEST(MedFlagConditions, AFlagAnotherBlockTestsNamesTheNumbers) {
  // The branch at the end of the first block reads the numbers by then, so
  // the later test has to be seen to be the same one.
  const MedVar A = FlagProgram::number(0), B = FlagProgram::number(1);
  FlagProgram Program;
  const Flags F = Program.compare(0, A, B, true);
  const MedVar Difference = Program.Func.Blocks[0].Ops[0].Output;
  Program.keep(1, {F.Zero, Difference});
  expectSameAfterFold(Program, Edges, 2);
  const MedOp *Test = Program.definition(F.Zero);
  ASSERT_TRUE(Test);
  EXPECT_EQ(Test->Opcode, NdOp::INT_EQUAL);
  EXPECT_TRUE(comparesNumbers(Test, A, B));
  // What else reads the difference still does.
  EXPECT_TRUE(Program.definition(Difference));
}

TEST(MedFlagConditions, AConditionalCompareIsAChoice) {
  // `ccmp c, d, #nzcv, cond` compares where the condition holds, and sets the
  // flags it names where it does not.
  const MedVar A = FlagProgram::number(0), B = FlagProgram::number(1),
               C = FlagProgram::number(2), D = FlagProgram::number(3);
  for (const char *First : Conditions)
    for (const char *Then : Conditions)
      for (unsigned Else = 0; Else < 16; ++Else) {
        SCOPED_TRACE(std::string(First) + " then " + Then + ", else " +
                     std::to_string(Else));
        FlagProgram Program;
        const MedVar Holds =
            Program.test(0, First, Program.compare(0, A, B, false));
        const auto Bit = [&](unsigned Index) {
          return MedVar::makeConst((Else >> Index) & 1, 1);
        };
        Flags Fixed;
        Fixed.Overflow = Bit(0);
        Fixed.Carry = Bit(1);
        Fixed.Zero = Bit(2);
        Fixed.Negative = Bit(3);
        const Flags F =
            Program.choose(0, Holds, Program.compare(0, C, D, false), Fixed);
        const MedVar Test = Program.test(1, Then, F);
        Program.keep(1, {Test});
        constexpr uint8_t Numbers[] = {0, 1, 0x7F, 0x80};
        expectSameAfterFold(Program, Numbers, 4);
        if (HasFatalFailure())
          return;
        // The overflow of a subtraction is no part of either comparison.
        EXPECT_FALSE(Program.has(NdOp::INT_SBOR));
      }
}

TEST(MedFlagConditions, ACompareOnAConditionLeavesNoOtherFlags) {
  // `cmp a, b; cmpCC c, d` keeps the first comparison's flags where CC does
  // not hold for them.
  const MedVar A = FlagProgram::number(0), B = FlagProgram::number(1),
               C = FlagProgram::number(2), D = FlagProgram::number(3);
  for (const char *First : Conditions)
    for (const char *Then : Conditions) {
      SCOPED_TRACE(std::string(First) + " then " + Then);
      FlagProgram Program;
      const Flags Old = Program.compare(0, A, B, false);
      const MedVar Holds = Program.test(0, First, Old);
      const Flags F =
          Program.choose(0, Holds, Program.compare(0, C, D, false), Old);
      const MedVar Test = Program.test(1, Then, F);
      Program.keep(1, {Test});
      constexpr uint8_t Numbers[] = {0, 1, 0x7F, 0x80, 0xFF};
      expectSameAfterFold(Program, Numbers, 4);
      if (HasFatalFailure())
        return;
      EXPECT_FALSE(Program.has(NdOp::INT_SBOR));
    }
  // Where a and b are equal, a is not the greater: that side is a constant.
  FlagProgram Program;
  const Flags Old = Program.compare(0, A, B, false);
  const MedVar Differ = Program.test(0, "ne", Old);
  const Flags F =
      Program.choose(0, Differ, Program.compare(0, C, D, false), Old);
  const MedVar Test = Program.test(1, "g", F);
  Program.keep(1, {Test, F.Zero});
  Program.fold();
  const MedOp *Choice = Program.definition(Test);
  ASSERT_TRUE(Choice);
  ASSERT_EQ(Choice->Opcode, NdOp::SELECT);
  EXPECT_TRUE(comparesNumbers(Program.definition(Choice->Inputs[1]), C, D));
  ASSERT_TRUE(Choice->Inputs[2].isConst());
  EXPECT_EQ(Choice->Inputs[2].ConstVal, 0u);
  // And the flag that is kept there says that they are.
  const MedOp *Zero = Program.definition(F.Zero);
  ASSERT_TRUE(Zero);
  ASSERT_TRUE(Zero->Inputs[2].isConst());
  EXPECT_EQ(Zero->Inputs[2].ConstVal, 1u);
}

TEST(MedFlagConditions, TheSameChoiceIsMadeOnce) {
  // Each instruction of an IT block tests its condition anew.
  const MedVar A = FlagProgram::number(0), B = FlagProgram::number(1),
               C = FlagProgram::number(2), D = FlagProgram::number(3);
  FlagProgram Program;
  const Flags Old = Program.compare(0, A, B, false);
  const Flags F = Program.choose(0, Program.test(0, "ne", Old),
                                 Program.compare(0, C, D, false), Old);
  const MedVar Greater = Program.test(1, "g", F);
  const MedVar Again = Program.test(1, "g", F);
  const MedVar NotGreater = Program.test(1, "le", F);
  Program.keep(1, {Greater, Again, NotGreater});
  constexpr uint8_t Numbers[] = {0, 1, 0x7F, 0x80, 0xFF};
  expectSameAfterFold(Program, Numbers, 4);
  ASSERT_TRUE(Program.definition(Greater));
  EXPECT_EQ(Program.definition(Greater)->Opcode, NdOp::SELECT);
  ASSERT_TRUE(Program.definition(Again));
  EXPECT_EQ(Program.definition(Again)->Opcode, NdOp::COPY);
  EXPECT_EQ(Program.definition(Again)->Inputs[0], Greater);
  ASSERT_TRUE(Program.definition(NotGreater));
  EXPECT_EQ(Program.definition(NotGreater)->Opcode, NdOp::BOOL_NOT);
  EXPECT_EQ(Program.definition(NotGreater)->Inputs[0], Greater);
}

TEST(MedFlagConditions, AConditionWrittenAgainIsStillKnown) {
  // The folds within a block write a condition as its comparison in front of
  // what tests it, under the name it has, and leave the first one standing
  // where a subtraction comes between.
  const MedVar A = FlagProgram::number(0), B = FlagProgram::number(1),
               C = FlagProgram::number(2), D = FlagProgram::number(3);
  for (const bool ReadsLater : {false, true}) {
    SCOPED_TRACE(ReadsLater ? "numbers made after it" : "numbers of the test");
    FlagProgram Program;
    const Flags Old = Program.compare(0, A, B, false);
    const MedVar Holds = Program.test(0, "ge", Old);
    const Flags New = Program.compare(0, C, D, false);
    MedVar Left = A;
    if (ReadsLater)
      Left = Program.temp(0, NdOp::COPY, {A});
    MedOp Again;
    Again.Opcode = NdOp::INT_SLESSEQUAL;
    Again.Output = Holds;
    Again.addInput(B);
    Again.addInput(Left);
    const Flags F = [&] {
      Program.Func.Blocks[0].Ops.push_back(Again);
      return Program.choose(0, Holds, New, Old);
    }();
    const MedVar Test = Program.test(1, "l", F);
    Program.keep(1, {Test});
    constexpr uint8_t Numbers[] = {0, 1, 0x7F, 0x80, 0xFF};
    expectSameAfterFold(Program, Numbers, 4);
    if (HasFatalFailure())
      return;
    const MedOp *Choice = Program.definition(Test);
    ASSERT_TRUE(Choice);
    // The old flags are left where a is the less, and that is what they say.
    if (!ReadsLater) {
      ASSERT_EQ(Choice->Opcode, NdOp::SELECT);
      ASSERT_TRUE(Choice->Inputs[2].isConst());
      EXPECT_EQ(Choice->Inputs[2].ConstVal, 1u);
    }
  }
}

} // namespace
