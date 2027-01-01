//===- MedFlagConditions.cpp - Conditions on flags as comparisons --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Write a condition on flags as the comparison that set them, wherever in the
/// function that one stands.
///
/// The folds of MedFlags.cpp look for the comparison among the operations of
/// one block.  Flags outlive a branch: `cmp a, b; je x; jl y` tests them
/// twice, and each predicated ARM instruction that a skipped load or store
/// sets apart from the others tests them again.  Every version of a flag has
/// one definition, though, so what such a condition reads is known all the
/// same.  Two numbers compare as less, equal or greater, and a condition that
/// tells nothing but for which of these it holds is one comparison of the two.
///
/// AArch64's CCMP, and an ARM compare that runs on a condition, choose the
/// flags: those of the comparison where the condition holds, and others where
/// it does not.  What reads them is then a comparison or a constant on either
/// side of that condition, and a choice between the two on both.
///
//===----------------------------------------------------------------------===//

#include "../lower/LowToMedCallReturnDetail.h"
#include "MedFlagsDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
namespace {

/// The orders of two numbers that a condition holds for, and as what kind of
/// numbers they are ordered. That they are equal or not says neither.
struct Orders {
  static constexpr uint8_t Less = 1, Equal = 2, Greater = 4, All = 7;
  enum class Kind : uint8_t { Either, Signed, Unsigned };

  uint8_t Holds = 0;
  Kind Of = Kind::Either;

  bool isConstant() const { return !Holds || Holds == All; }

  /// Whether the orders of \p Other are those of numbers of the same kind.
  bool comparesWith(const Orders &Other) const {
    return Of == Other.Of || Of == Kind::Either || Other.Of == Kind::Either;
  }
};

/// Two values that an instruction compared.
struct Compared {
  MedVar A, B;
};

/// What a condition comes down to: how two numbers compare, or nothing but a
/// truth value.
struct Reading {
  Compared Of;
  Orders Says;
};

class FlagConditions {
public:
  explicit FlagConditions(MedFunc &Func) : Func(Func) {}

  void run() {
    std::vector<std::pair<const MedBlock *, MedOp *>> Conditions;
    std::vector<MedVar> FlagReads;
    llvm::DenseSet<MedValueKey, MedValueKeyInfo> SetHere;
    for (MedBlock &Block : Func.Blocks) {
      SetHere.clear();
      for (MedOp &Op : Block.Ops) {
        if (combinesConditions(Op) || choosesFlag(Op))
          Conditions.emplace_back(&Block, &Op);
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          if (Op.Inputs[K].Kind == MedVar::Flag &&
              !SetHere.contains(medValueKey(Op.Inputs[K])))
            FlagReads.push_back(Op.Inputs[K]);
        if (Op.Output.Kind == MedVar::Flag)
          SetHere.insert(medValueKey(Op.Output));
      }
    }
    if (Conditions.empty() && FlagReads.empty())
      return;
    indexDefinitions();

    // Each is read as the instructions left it, before any of them changes.
    std::vector<std::pair<MedOp *, MedOp>> Changes;
    const MedBlock *Within = nullptr;
    for (const auto &[Block, Op] : Conditions) {
      if (Block != Within)
        Made.clear();
      Within = Block;
      std::optional<MedOp> Now;
      if (choosesFlag(*Op)) {
        Now = decideArms(*Op);
      } else if (readsMoreThanOneFlag(*Op)) {
        Now = comparisonFor(*Op);
        if (!Now)
          Now = choiceFor(*Op);
      }
      if (Now)
        Changes.emplace_back(Op, std::move(*Now));
    }
    // The branch below the comparison reads its operands by now, so a later
    // test of the same flag does too, and both can be seen to be one.
    llvm::DenseSet<const MedOp *> Tests;
    for (const MedVar &Flag : FlagReads)
      if (MedOp *Sets = Definitions.lookup(medValueKey(Flag));
          Sets && Tests.insert(Sets).second)
        if (std::optional<MedOp> Test = equalityOf(*Sets))
          Changes.emplace_back(Sets, std::move(*Test));
    if (Changes.empty())
      return;
    for (auto &[Op, Now] : Changes)
      *Op = std::move(Now);
    markUnread();
    for (MedBlock &Block : Func.Blocks)
      rebuild(Block);
  }

private:
  /// A condition that instructions chose flags by, and the side of it that is
  /// looked at: the input a selection takes where it holds (1) or not (2).
  struct Side {
    MedVar Condition;
    unsigned Arm = 1;
  };

  /// A condition made a choice of two readings by the condition its flags
  /// were chosen by.
  struct Choice {
    MedVar Condition;
    Reading Sides[2];
    MedVar Output;
  };

  /// Whether \p Op makes a condition of others, or of the sign and overflow
  /// flags, which a signed order is told by.
  static bool combinesConditions(const MedOp &Op) {
    if (Op.Output.Kind != MedVar::Temp || Op.Output.Size != 1)
      return false;
    switch (Op.Opcode) {
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
      return Op.NumInputs == 2;
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
      return Op.NumInputs == 2 && Op.Inputs[0].Kind == MedVar::Flag;
    case NdOp::BOOL_NOT:
      return Op.NumInputs == 1 && Op.Inputs[0].Kind == MedVar::Temp;
    default:
      return false;
    }
  }

  /// Whether the condition \p Op is more than one flag or the negation of
  /// one: `!Z`, however often it is negated again, is as good as any.
  bool readsMoreThanOneFlag(const MedOp &Op) const {
    const MedOp *At = &Op;
    for (unsigned Depth = 0;
         At && At->Opcode == NdOp::BOOL_NOT && At->NumInputs == 1 &&
         Depth < limits::ir::kMaxFlagConditionDepth;
         ++Depth)
      At = definition(At->Inputs[0]);
    return At && At->NumInputs == 2 && combinesConditions(*At);
  }

  /// Whether \p Op leaves a flag as one of two, by a variable condition.
  static bool choosesFlag(const MedOp &Op) {
    return Op.Output.Kind == MedVar::Flag && Op.Output.Size == 1 &&
           selectsOnVariable(Op);
  }

  /// Whether \p Op chooses its result by a variable condition.
  static bool selectsOnVariable(const MedOp &Op) {
    return Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
           !Op.Inputs[0].isConst() && Op.Inputs[0].Size == 1 &&
           Op.Inputs[1].Size == Op.Output.Size &&
           Op.Inputs[2].Size == Op.Output.Size;
  }

  static bool isLowPart(const MedOp &Op) {
    return Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
           Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 0;
  }

  static bool isZero(const MedVar &V) { return V.isConst() && V.ConstVal == 0; }

  /// Whether \p Op compares two numbers.
  static bool comparesNumbers(const MedOp &Op) {
    switch (Op.Opcode) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
      return Op.NumInputs == 2 && Op.Inputs[0].Kind != MedVar::Flag;
    default:
      return false;
    }
  }

  void indexDefinitions() {
    for (MedBlock &Block : Func.Blocks) {
      const auto IsHere = [&](const MedOp *Op) {
        return Op && Op >= Block.Ops.data() &&
               Op < Block.Ops.data() + Block.Ops.size();
      };
      // The folds within a block write a condition again under its own name,
      // as the comparison it is, in front of what tests it. That says what the
      // condition is wherever it is read, if the numbers were there from the
      // first.
      const auto IsWrittenAgain = [&](const MedOp *First, const MedOp *Again) {
        return IsHere(First) && Again && comparesNumbers(*Again) &&
               Again->Output.Size == First->Output.Size &&
               llvm::none_of(llvm::ArrayRef<MedVar>(Again->Inputs)
                                 .take_front(Again->NumInputs),
                             [&](const MedVar &In) {
                               const MedOp *Sets = definition(In);
                               return IsHere(Sets) && Sets >= First;
                             });
      };
      for (MedOp &Op : Block.Ops) {
        const auto Note = [&](const MedVar &V, MedOp *By) {
          if (V.Id < 0 || !V.Size)
            return;
          const auto [Found, New] = Definitions.try_emplace(medValueKey(V), By);
          if (!New)
            Found->second = IsWrittenAgain(Found->second, By) ? By : nullptr;
        };
        Note(Op.Output, &Op);
        for (const MedVar &Output : Op.IntrinsicOutputs)
          Note(Output, nullptr);
      }
    }
  }

  const MedOp *definition(const MedVar &V) const {
    return V.isConst() ? nullptr : Definitions.lookup(medValueKey(V));
  }

  /// \p V as it is on the side of a choice that is looked at.
  MedVar chosen(MedVar V) const {
    if (Looked)
      for (unsigned Depth = 0; Depth < limits::ir::kMaxFlagValueSteps;
           ++Depth) {
        const MedOp *Def = definition(V);
        if (!Def || !selectsOnVariable(*Def) || Def->Output.Size != V.Size ||
            medValueKey(Def->Inputs[0]) != medValueKey(Looked->Condition))
          break;
        V = Def->Inputs[Looked->Arm];
      }
    return V;
  }

  /// \p V past what only passes it on: a copy, or the low part of a register
  /// that holds it extended (`sub eax, esi` writes all of RAX).
  MedVar source(MedVar V) const {
    for (unsigned Depth = 0; Depth < limits::ir::kMaxFlagValueSteps; ++Depth) {
      V = chosen(V);
      const MedOp *Def = definition(V);
      if (!Def || Def->Output.Size != V.Size || !Def->NumInputs)
        break;
      const MedVar &In = Def->Inputs[0];
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          In.Size == V.Size) {
        V = In;
        continue;
      }
      if (!isLowPart(*Def))
        break;
      const MedOp *Wide = definition(In);
      if (!Wide || Wide->NumInputs != 1 || Wide->Output.Size != In.Size ||
          (Wide->Opcode != NdOp::INT_ZEXT && Wide->Opcode != NdOp::INT_SEXT) ||
          Wide->Inputs[0].Size != V.Size)
        break;
      V = Wide->Inputs[0];
    }
    return V;
  }

  /// Whether \p X and \p Y are one value.
  bool same(const MedVar &X, const MedVar &Y) const {
    const MedVar P = source(X), Q = source(Y);
    if (P.Size != Q.Size || P.isConst() != Q.isConst())
      return false;
    if (P.isConst())
      return P.ConstVal == Q.ConstVal;
    // Two reads of what nothing set need not see the same.
    if (P.Id < 0 || Q.Id < 0)
      return false;
    if (medValueKey(P) == medValueKey(Q))
      return true;
    // Each read of a register's low part takes it anew.
    const MedOp *Low = definition(P), *Other = definition(Q);
    return Low && Other && isLowPart(*Low) && isLowPart(*Other) &&
           Low->Output.Size == P.Size && Other->Output.Size == Q.Size &&
           Low->Inputs[0].Size == Other->Inputs[0].Size &&
           Low->Inputs[0].Id >= 0 && !Low->Inputs[0].isConst() &&
           medValueKey(Low->Inputs[0]) == medValueKey(Other->Inputs[0]);
  }

  /// The subtraction whose result \p V is.
  const MedOp *differenceOf(const MedVar &V) const {
    const MedOp *Def = definition(source(V));
    return Def && Def->Opcode == NdOp::INT_SUB && Def->NumInputs == 2 &&
                   Def->Output.Size == V.Size &&
                   Def->Inputs[0].Size == V.Size &&
                   Def->Inputs[1].Size == V.Size
               ? Def
               : nullptr;
  }

  /// Whether \p V is \p Of.A less \p Of.B, as the register holds it.
  bool isDifference(const MedVar &V, const Compared &Of) const {
    if (isZero(Of.B) && same(V, Of.A))
      return true;
    const MedOp *Sub = differenceOf(V);
    return Sub && same(Sub->Inputs[0], Of.A) && same(Sub->Inputs[1], Of.B);
  }

  /// Whether \p N and \p V are the sign and the overflow of taking \p Of.B
  /// from \p Of.A. They differ where that one is the less, as signed numbers.
  bool isSignedOrder(const MedVar &N, const MedVar &V,
                     const Compared &Of) const {
    const MedOp *Sign = definition(chosen(N));
    const MedOp *Overflow = definition(chosen(V));
    return Sign && Overflow && Sign->Opcode == NdOp::INT_SLESS &&
           Sign->NumInputs == 2 && isZero(Sign->Inputs[1]) &&
           isDifference(Sign->Inputs[0], Of) &&
           Overflow->Opcode == NdOp::INT_SBOR && Overflow->NumInputs == 2 &&
           same(Overflow->Inputs[0], Of.A) && same(Overflow->Inputs[1], Of.B);
  }

  static std::optional<Orders> negated(std::optional<Orders> Of) {
    if (Of)
      Of->Holds ^= Orders::All;
    return Of;
  }

  static std::optional<Orders> join(NdOp How, const std::optional<Orders> &X,
                                    const std::optional<Orders> &Y) {
    if (!X || !Y || !X->comparesWith(*Y))
      return std::nullopt;
    Orders Result;
    Result.Of = X->Of == Orders::Kind::Either ? Y->Of : X->Of;
    Result.Holds = How == NdOp::BOOL_AND  ? X->Holds & Y->Holds
                   : How == NdOp::BOOL_OR ? X->Holds | Y->Holds
                                          : X->Holds ^ Y->Holds;
    // Where less and greater count alike, the kind says nothing.
    if (!(Result.Holds & Orders::Less) == !(Result.Holds & Orders::Greater))
      Result.Of = Orders::Kind::Either;
    return Result;
  }

  /// The orders of \p Of for which the condition \p V holds, where it is
  /// nothing but a matter of these.
  std::optional<Orders> read(MedVar V, const Compared &Of,
                             unsigned Depth = 0) const {
    V = chosen(V);
    if (V.isConst()) {
      if (V.ConstVal > 1)
        return std::nullopt;
      Orders Always;
      Always.Holds = V.ConstVal ? Orders::All : 0;
      return Always;
    }
    const MedOp *Def = definition(V);
    if (!Def || V.Size != 1 || Def->Output.Size != 1 || !Def->NumInputs ||
        Depth >= limits::ir::kMaxFlagConditionDepth)
      return std::nullopt;
    const auto Part = [&](unsigned I) {
      return read(Def->Inputs[I], Of, Depth + 1);
    };
    if (Def->NumInputs == 1) {
      if (Def->Opcode == NdOp::COPY)
        return Part(0);
      return Def->Opcode == NdOp::BOOL_NOT ? negated(Part(0)) : std::nullopt;
    }
    if (Def->NumInputs != 2)
      return std::nullopt;
    const MedVar &Left = Def->Inputs[0], &Right = Def->Inputs[1];
    const auto Told = [](uint8_t Holds, Orders::Kind Kind) {
      Orders Result;
      Result.Holds = Holds;
      Result.Of = Kind;
      return Result;
    };
    switch (Def->Opcode) {
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
      return join(Def->Opcode, Part(0), Part(1));
    case NdOp::BOOL_XOR:
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL: {
      std::optional<Orders> Differ;
      if (Def->Opcode != NdOp::BOOL_XOR &&
          ((same(Left, Of.A) && same(Right, Of.B)) ||
           (same(Left, Of.B) && same(Right, Of.A)) ||
           (isZero(Right) && isDifference(Left, Of))))
        Differ = Told(Orders::Less | Orders::Greater, Orders::Kind::Either);
      else if (isSignedOrder(Left, Right, Of) || isSignedOrder(Right, Left, Of))
        Differ = Told(Orders::Less, Orders::Kind::Signed);
      else
        Differ = join(NdOp::BOOL_XOR, Part(0), Part(1));
      return Def->Opcode == NdOp::INT_EQUAL ? negated(Differ) : Differ;
    }
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL: {
      const bool Forward = same(Left, Of.A) && same(Right, Of.B);
      if (!Forward && !(same(Left, Of.B) && same(Right, Of.A)))
        return std::nullopt;
      const bool OrEqual = Def->Opcode == NdOp::INT_LESSEQUAL ||
                           Def->Opcode == NdOp::INT_SLESSEQUAL;
      const bool Signed =
          Def->Opcode == NdOp::INT_SLESS || Def->Opcode == NdOp::INT_SLESSEQUAL;
      return Told((Forward ? Orders::Less : Orders::Greater) |
                      (OrEqual ? Orders::Equal : 0),
                  Signed ? Orders::Kind::Signed : Orders::Kind::Unsigned);
    }
    case NdOp::INT_SBOR:
      // Taking nothing away never overflows.
      return isZero(Right) ? std::optional<Orders>(Orders()) : std::nullopt;
    default:
      return std::nullopt;
    }
  }

  /// What the comparisons in the condition \p V compared, the operands of a
  /// subtraction before the result of one.
  void collect(const MedVar &V, llvm::SmallVectorImpl<Compared> &Found,
               unsigned Depth = 0) const {
    const MedOp *Def = definition(chosen(V));
    if (!Def || Depth >= limits::ir::kMaxFlagConditionDepth ||
        Found.size() >= limits::ir::kMaxFlagConditionDepth)
      return;
    switch (Def->Opcode) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
      if (Def->Inputs[0].Kind == MedVar::Flag)
        break;
      [[fallthrough]];
    case NdOp::INT_SBOR:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
      if (Def->NumInputs != 2)
        return;
      if (isZero(Def->Inputs[1]))
        if (const MedOp *Sub = differenceOf(Def->Inputs[0]))
          Found.push_back({Sub->Inputs[0], Sub->Inputs[1]});
      Found.push_back({Def->Inputs[0], Def->Inputs[1]});
      return;
    case NdOp::COPY:
    case NdOp::BOOL_NOT:
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
      break;
    default:
      return;
    }
    for (unsigned I = 0; I < Def->NumInputs; ++I)
      collect(Def->Inputs[I], Found, Depth + 1);
  }

  std::optional<Reading> reading(const MedVar &V) const {
    llvm::SmallVector<Compared, 4> Pairs;
    collect(V, Pairs);
    for (const Compared &Of : Pairs)
      if (!Of.A.isConst() || !Of.B.isConst())
        if (const std::optional<Orders> Says = read(V, Of))
          return Reading{Of, *Says};
    if (const std::optional<Orders> Says = read(V, Compared()))
      return Reading{Compared(), *Says};
    return std::nullopt;
  }

  /// \p Op as the comparison that holds just where \p What says.
  static MedOp comparison(MedOp Op, const Reading &What) {
    const bool Signed = What.Says.Of == Orders::Kind::Signed;
    const bool Turned =
        !(What.Says.Holds & Orders::Less) && What.Says.Holds != Orders::Equal;
    switch (What.Says.Holds) {
    case Orders::Equal:
      Op.Opcode = NdOp::INT_EQUAL;
      break;
    case Orders::Less | Orders::Greater:
      Op.Opcode = NdOp::INT_NOTEQUAL;
      break;
    case Orders::Less:
    case Orders::Greater:
      Op.Opcode = Signed ? NdOp::INT_SLESS : NdOp::INT_LESS;
      break;
    default:
      Op.Opcode = Signed ? NdOp::INT_SLESSEQUAL : NdOp::INT_LESSEQUAL;
      break;
    }
    Op.NumInputs = 0;
    Op.addInput(Turned ? What.Of.B : What.Of.A);
    Op.addInput(Turned ? What.Of.A : What.Of.B);
    return Op;
  }

  /// The one comparison that the condition \p Op makes, if it is one.
  std::optional<MedOp> comparisonFor(const MedOp &Op) {
    const std::optional<Reading> What = reading(Op.Output);
    if (!What || What->Says.isConstant())
      return std::nullopt;
    noteChain(Op.Output);
    return comparison(Op, *What);
  }

  /// The condition by which instructions chose a flag that the condition \p V
  /// reads.
  std::optional<MedVar> choiceIn(const MedVar &V, unsigned Depth = 0) const {
    const MedOp *Def = definition(V);
    if (!Def || Depth >= limits::ir::kMaxFlagConditionDepth)
      return std::nullopt;
    if (V.Kind == MedVar::Flag && selectsOnVariable(*Def))
      return Def->Inputs[0];
    if (Def->Opcode != NdOp::COPY && Def->Opcode != NdOp::BOOL_NOT &&
        !combinesConditions(*Def))
      return std::nullopt;
    for (unsigned I = 0; I < Def->NumInputs; ++I)
      if (std::optional<MedVar> Choice = choiceIn(Def->Inputs[I], Depth + 1))
        return Choice;
    return std::nullopt;
  }

  /// Reduce \p What, which the arm \p Arm of a choice by \p Condition
  /// brings, to a constant where that condition leaves nothing else: `cmp a,
  /// b; cmpne c, d` leaves the flags of the first comparison where a and b
  /// are equal, and those say no more than that.
  void decide(Reading &What, const MedVar &Condition, unsigned Arm) const {
    const std::optional<Orders> When = read(Condition, What.Of);
    if (!When || !When->comparesWith(What.Says))
      return;
    const uint8_t Here = Arm == 1 ? When->Holds : When->Holds ^ Orders::All;
    if (!(What.Says.Holds & Here))
      What.Says.Holds = 0;
    else if ((What.Says.Holds & Here) == Here)
      What.Says.Holds = Orders::All;
  }

  /// The flag that \p Op chooses, with a constant for each side on which the
  /// condition of the choice decides it.
  std::optional<MedOp> decideArms(const MedOp &Op) {
    std::optional<MedOp> Result;
    for (const unsigned Arm : {1u, 2u}) {
      if (Op.Inputs[Arm].isConst())
        continue;
      std::optional<Reading> What = reading(Op.Inputs[Arm]);
      if (!What || What->Says.isConstant())
        continue;
      decide(*What, Op.Inputs[0], Arm);
      if (!What->Says.isConstant())
        continue;
      if (!Result)
        Result = Op;
      Result->Inputs[Arm] = MedVar::makeConst(What->Says.Holds != 0, 1);
      if (const MedOp *Sets = definition(Op.Inputs[Arm]);
          Sets && onlyCompares(*Sets) &&
          Chain.insert(medValueKey(Op.Inputs[Arm])).second)
        noteChain(Op.Inputs[Arm]);
    }
    return Result;
  }

  /// The condition \p Op as a choice between what it is where the flags it
  /// reads were set and what it is where they were not, if each of these is
  /// a comparison or a constant.
  std::optional<MedOp> choiceFor(const MedOp &Op) {
    const std::optional<MedVar> Condition = choiceIn(Op.Output);
    if (!Condition)
      return std::nullopt;
    llvm::SmallVector<Reading, 2> Sides;
    for (const unsigned Arm : {1u, 2u}) {
      Looked = Side{*Condition, Arm};
      std::optional<Reading> What = reading(Op.Output);
      Looked.reset();
      if (!What)
        return std::nullopt;
      decide(*What, *Condition, Arm);
      Sides.push_back(*What);
    }
    noteChain(Op.Output);
    MedOp Result = Op;
    Result.NumInputs = 0;
    if (Sides[0].Says.isConstant() && Sides[1].Says.isConstant()) {
      const bool Holds = Sides[0].Says.Holds != 0;
      const bool Same = Holds == (Sides[1].Says.Holds != 0);
      Result.Opcode = Same || Holds ? NdOp::COPY : NdOp::BOOL_NOT;
      Result.addInput(Same ? MedVar::makeConst(Holds, 1) : *Condition);
      return Result;
    }
    // Each instruction of an IT block tests its condition anew.
    for (const Choice &Before : Made) {
      if (medValueKey(Before.Condition) != medValueKey(*Condition))
        continue;
      const bool Negated = Before.Sides[0].Says.Holds != Sides[0].Says.Holds;
      const auto Agree = [&](unsigned I) {
        const Reading &X = Before.Sides[I], &Y = Sides[I];
        return X.Says.Holds ==
                   (Negated ? Y.Says.Holds ^ Orders::All : Y.Says.Holds) &&
               X.Says.comparesWith(Y.Says) &&
               (X.Says.isConstant() ||
                (same(X.Of.A, Y.Of.A) && same(X.Of.B, Y.Of.B)));
      };
      if (!Agree(0) || !Agree(1))
        continue;
      Result.Opcode = Negated ? NdOp::BOOL_NOT : NdOp::COPY;
      Result.addInput(Before.Output);
      return Result;
    }
    Made.push_back({*Condition, {Sides[0], Sides[1]}, Op.Output});
    Result.Opcode = NdOp::SELECT;
    Result.addInput(*Condition);
    if (!NextVersion)
      NextVersion = lowtomed_detail::nextDefinitionVersion(Func);
    for (const Reading &What : Sides) {
      if (What.Says.isConstant()) {
        Result.addInput(MedVar::makeConst(What.Says.Holds != 0, 1));
        continue;
      }
      MedOp Part = comparison(Op, What);
      Part.Output.SSAVer = (*NextVersion)++;
      Result.addInput(Part.Output);
      Added[&Op].push_back(std::move(Part));
    }
    return Result;
  }

  /// The test for a difference of zero that \p Op makes, as one of the two
  /// numbers for being equal.
  std::optional<MedOp> equalityOf(const MedOp &Op) {
    if (Op.Opcode != NdOp::INT_EQUAL || Op.NumInputs != 2 ||
        !isZero(Op.Inputs[1]))
      return std::nullopt;
    const MedOp *Sub = definition(Op.Inputs[0]);
    if (!Sub || Sub->Opcode != NdOp::INT_SUB || Sub->NumInputs != 2 ||
        Sub->Output.Size != Op.Inputs[0].Size ||
        Sub->Inputs[0].Size != Sub->Output.Size ||
        Sub->Inputs[1].Size != Sub->Output.Size ||
        (Sub->Inputs[0].isConst() && Sub->Inputs[1].isConst()))
      return std::nullopt;
    MedOp Result = Op;
    Result.NumInputs = 0;
    Result.addInput(Sub->Inputs[0]);
    Result.addInput(Sub->Inputs[1]);
    Chain.insert(medValueKey(Op.Inputs[0]));
    return Result;
  }

  /// Remember the flags and temporaries the condition \p V is made of, down
  /// to the numbers it compares.
  void noteChain(const MedVar &V) {
    const MedOp *Def = definition(V);
    if (!Def || Def->Opcode == NdOp::INT_SUB)
      return;
    for (unsigned I = 0; I < Def->NumInputs; ++I) {
      const MedVar &In = Def->Inputs[I];
      if (const MedOp *Part = definition(In);
          Part && onlyCompares(*Part) && Chain.insert(medValueKey(In)).second)
        noteChain(In);
    }
  }

  /// Mark what only the rewritten conditions read as dead.
  void markUnread() {
    llvm::DenseMap<MedValueKey, unsigned, MedValueKeyInfo> Reads;
    const auto Count = [&](const MedVar &V) {
      if (!V.isConst() && Chain.contains(medValueKey(V)))
        ++Reads[medValueKey(V)];
    };
    const auto CountInputs = [&](const MedOp &Op) {
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Count(Op.Inputs[I]);
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis) {
        for (const auto &[Pred, Arg] : Phi.Args)
          Count(Arg);
        if (Phi.ExceptionalEntry)
          Count(*Phi.ExceptionalEntry);
      }
      for (const MedOp &Op : Block.Ops) {
        CountInputs(Op);
        if (const auto New = Added.find(&Op); New != Added.end())
          for (const MedOp &Part : New->second)
            CountInputs(Part);
      }
    }
    llvm::SmallVector<MedValueKey, 16> Unread;
    for (const MedValueKey &Value : Chain)
      if (!Reads.contains(Value))
        Unread.push_back(Value);
    const auto Forget = [&](const MedOp &Op) {
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (!Op.Inputs[I].isConst())
          if (const auto Read = Reads.find(medValueKey(Op.Inputs[I]));
              Read != Reads.end() && !--Read->second)
            Unread.push_back(Read->first);
    };
    while (!Unread.empty()) {
      MedOp *Op = Definitions.lookup(Unread.pop_back_val());
      if (!Op || Op->Dead || !onlyCompares(*Op))
        continue;
      Op->Dead = true;
      Forget(*Op);
      if (const auto New = Added.find(Op); New != Added.end())
        for (const MedOp &Part : New->second)
          Forget(Part);
    }
  }

  /// Leave out what is dead in \p Block, and put the comparisons that a
  /// condition there chooses from in front of it.
  void rebuild(MedBlock &Block) const {
    if (llvm::none_of(Block.Ops, [&](const MedOp &Op) {
          return Op.Dead || Added.contains(&Op);
        }))
      return;
    std::vector<MedOp> Ops;
    Ops.reserve(Block.Ops.size());
    for (MedOp &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (const auto New = Added.find(&Op); New != Added.end())
        llvm::append_range(Ops, New->second);
      Ops.push_back(std::move(Op));
    }
    Block.Ops = std::move(Ops);
  }

  /// Whether \p Op computes a truth value, or the difference that one tests,
  /// and nothing else.
  static bool onlyCompares(const MedOp &Op) {
    if (!Op.IntrinsicOutputs.empty() ||
        (Op.Output.Kind != MedVar::Flag && Op.Output.Kind != MedVar::Temp))
      return false;
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::BOOL_NOT:
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_SBOR:
    case NdOp::INT_SUB:
    case NdOp::SELECT:
      return true;
    default:
      return false;
    }
  }

  MedFunc &Func;
  /// What defines each value, nothing where more than one operation does.  A
  /// temporary can have the number of the flag that a branch tests by it.
  llvm::DenseMap<MedValueKey, MedOp *, MedValueKeyInfo> Definitions;
  /// The side of a choice that values are read on at the moment.
  std::optional<Side> Looked;
  /// The choices made in the block at hand.
  llvm::SmallVector<Choice, 4> Made;
  /// The comparisons that a condition chooses from, by its operation.
  llvm::DenseMap<const MedOp *, llvm::SmallVector<MedOp, 2>> Added;
  std::optional<int> NextVersion;
  /// The flags and temporaries that rewritten conditions read before.
  llvm::DenseSet<MedValueKey, MedValueKeyInfo> Chain;
};

} // namespace

void foldFlagConditions(MedFunc &Func) {
  if (!Func.SkippedSSA)
    FlagConditions(Func).run();
}

} // namespace neverd
