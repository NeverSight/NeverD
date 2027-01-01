//===- MedDominatedSelects.cpp - Selections a branch decides --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Fold a selection whose condition a dominating conditional branch, or its
/// own operands, decide, and a branch whose condition the branches above it
/// decide.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedDominatedSelects.h"

#include "../lower/LowToMedCallReturnDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/ARM/ARMCallObservations.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedDCE.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/lift/ARM/ARMRegs.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {

using ValueKey = std::pair<int, int>;

/// What defines \p V: a variable, which one view of a register is, and which
/// of its definitions.
ValueKey valueKey(const MedVar &V) { return {V.Id, V.SSAVer}; }

/// What a read of a value counts as a read of.  The views of a register each
/// number their versions, but MedDCE takes a read of one for a read of the
/// others' too, and so do these counts: a register's value goes by its offset
/// and version, any other value by its own identity.
using Definition = std::tuple<uint8_t, uint64_t, int>;

Definition definitionKey(const MedVar &V) {
  if (V.Kind == MedVar::Reg)
    return {1, V.RegOff, V.SSAVer};
  return {0, static_cast<uint64_t>(static_cast<uint32_t>(V.Id)), V.SSAVer};
}

/// An operand of a condition: a constant, or an SSA value.
struct Operand {
  bool Constant = false;
  uint64_t Value = 0;
  uint16_t Size = 0;
  ValueKey Key{0, 0};

  bool operator==(const Operand &Other) const {
    return Constant == Other.Constant && Size == Other.Size &&
           (Constant ? Value == Other.Value : Key == Other.Key);
  }
  bool operator<(const Operand &Other) const {
    return std::tie(Constant, Size, Value, Key) <
           std::tie(Other.Constant, Other.Size, Other.Value, Other.Key);
  }
};

/// A condition in a form two equal conditions share: a comparison of two
/// operands, or a value that is none, and whether it is negated.
struct Condition {
  NdOp Opcode = NdOp::NOP;
  Operand Left, Right;
  bool Negated = false;

  bool sameTest(const Condition &Other) const {
    return Opcode == Other.Opcode && Left == Other.Left && Right == Other.Right;
  }
};

/// A branch's value on entry to a block: \p Cond holds \p Value there.
struct Fact {
  Condition Cond;
  bool Value = false;
  /// The index of the block it holds from, -1 where it holds on one edge.
  int From = -1;
};

/// The outcomes a comparison of two numbers can have, as a set.
enum Outcome : uint8_t { Less = 1, Equal = 2, Greater = 4, Any = 7 };

/// The outcomes of comparing A with B as those of comparing B with A.
uint8_t mirrored(uint8_t Outcomes) {
  return (Outcomes & Equal) | (Outcomes & Less ? Greater : 0) |
         (Outcomes & Greater ? Less : 0);
}

/// A comparison as the outcomes it holds for, of the numbers read as signed
/// or as unsigned ones.  Equality is the same outcome either way.
struct Comparison {
  uint8_t Outcomes = 0;
  bool Signed = false, Unsigned = false;
};

std::optional<Comparison> comparisonOf(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::INT_EQUAL:
    return Comparison{Equal, true, true};
  case NdOp::INT_LESS:
    return Comparison{Less, false, true};
  case NdOp::INT_LESSEQUAL:
    return Comparison{Less | Equal, false, true};
  case NdOp::INT_SLESS:
    return Comparison{Less, true, false};
  case NdOp::INT_SLESSEQUAL:
    return Comparison{Less | Equal, true, false};
  default:
    return std::nullopt;
  }
}

/// The numbers a value of \p Bits bits can be, as a range of signed and one of
/// unsigned numbers.
class NumberRange {
public:
  explicit NumberRange(unsigned Bits)
      : Signed(llvm::APInt::getSignedMinValue(Bits),
               llvm::APInt::getSignedMaxValue(Bits)),
        Unsigned(llvm::APInt::getZero(Bits), llvm::APInt::getMaxValue(Bits)) {}

  /// Keep the numbers for which comparing them with \p C has one of
  /// \p Test's outcomes.
  void restrict(const Comparison &Test, const llvm::APInt &C) {
    if (Test.Signed)
      cut(Signed, Test.Outcomes, C, /*IsSigned=*/true);
    if (Test.Unsigned)
      cut(Unsigned, Test.Outcomes, C, /*IsSigned=*/false);
    // A range on one side of zero is one range read either way.
    if (Empty)
      return;
    if (Signed.first.isNonNegative() || Signed.second.isNegative()) {
      if (Signed.first.ugt(Unsigned.first))
        Unsigned.first = Signed.first;
      if (Signed.second.ult(Unsigned.second))
        Unsigned.second = Signed.second;
    }
    if (Unsigned.second.isNonNegative() || Unsigned.first.isNegative()) {
      if (Unsigned.first.sgt(Signed.first))
        Signed.first = Unsigned.first;
      if (Unsigned.second.slt(Signed.second))
        Signed.second = Unsigned.second;
    }
    Empty |=
        Signed.first.sgt(Signed.second) || Unsigned.first.ugt(Unsigned.second);
  }

  /// The outcomes comparing a number of the range with \p C can have.
  uint8_t outcomes(const llvm::APInt &C, bool IsSigned) const {
    if (Empty)
      return 0;
    uint8_t Result = 0;
    if (IsSigned) {
      Result |= Signed.first.slt(C) ? Less : 0;
      Result |= Signed.second.sgt(C) ? Greater : 0;
    } else {
      Result |= Unsigned.first.ult(C) ? Less : 0;
      Result |= Unsigned.second.ugt(C) ? Greater : 0;
    }
    if (Signed.first.sle(C) && Signed.second.sge(C) && Unsigned.first.ule(C) &&
        Unsigned.second.uge(C))
      Result |= Equal;
    return Result;
  }

private:
  using Bounds = std::pair<llvm::APInt, llvm::APInt>;
  Bounds Signed, Unsigned;
  bool Empty = false;

  void cut(Bounds &Range, uint8_t Outcomes, const llvm::APInt &C,
           bool IsSigned) {
    const auto Below = [&](const llvm::APInt &A, const llvm::APInt &B) {
      return IsSigned ? A.slt(B) : A.ult(B);
    };
    if (!(Outcomes & Greater) && Below(C, Range.second))
      Range.second = C;
    if (!(Outcomes & Less) && Below(Range.first, C))
      Range.first = C;
    // Without equality an end of the range that is C moves past it.
    if (!(Outcomes & Equal)) {
      if (Range.first == C && Range.second == C)
        Empty = true;
      else if (Range.first == C)
        ++Range.first;
      else if (Range.second == C)
        --Range.second;
    }
  }
};

class Folder {
public:
  explicit Folder(MedFunc &Func) : Func(Func) { indexDefinitions(); }

  /// The operation that defines \p V, where one does.
  const MedOp *definitionOf(const MedVar &V) const { return definition(V); }

  /// Replace each selection whose condition its operands decide: a value an
  /// OR sets a bit of is never zero (`or rax, 1; bsr r8, rax` keeps R8's old
  /// value only where RAX is zero).
  ///
  /// An arm that is itself a selection on the same condition, or on its
  /// negation, is the arm that one takes there: of `ite eq; moveq r4, #2;
  /// movne r4, #1` no way on reads what R4 held before.
  bool foldDecided() {
    bool Changed = false;
    for (MedBlock &Block : Func.Blocks)
      for (MedOp &Op : Block.Ops) {
        if (Op.Opcode != NdOp::SELECT || Op.NumInputs != 3 ||
            Op.Inputs[0].isConst())
          continue;
        Changed |= foldNestedArms(Op);
        bool Negated = false;
        const MedOp *Test = definition(Op.Inputs[0]);
        for (unsigned Depth = 0; Test && Depth < 8; ++Depth) {
          if (Test->Opcode == NdOp::BOOL_NOT && Test->NumInputs == 1)
            Negated = !Negated;
          else if (!(Test->Opcode == NdOp::COPY && Test->NumInputs == 1 &&
                     Test->Inputs[0].Size == Test->Output.Size))
            break;
          Test = definition(Test->Inputs[0]);
        }
        if (!Test || Test->NumInputs != 2 ||
            (Test->Opcode != NdOp::INT_EQUAL &&
             Test->Opcode != NdOp::INT_NOTEQUAL))
          continue;
        bool Zero = false;
        for (unsigned I = 0; I != 2 && !Zero; ++I)
          Zero = Test->Inputs[1 - I].isConst() &&
                 Test->Inputs[1 - I].ConstVal == 0 && setsABit(Test->Inputs[I]);
        if (!Zero)
          continue;
        // `x == 0` is false, `x != 0` true.
        const bool Holds = (Test->Opcode == NdOp::INT_NOTEQUAL) != Negated;
        const MedVar Taken = Op.Inputs[Holds ? 1 : 2];
        Op.Opcode = NdOp::COPY;
        Op.Inputs[0] = Taken;
        Op.NumInputs = 1;
        Changed = true;
      }
    return Changed;
  }

  /// Replace with zero each PHI arm that \p Undefined says brings no value
  /// and that nothing sees (unseen).
  bool foldGuardedArms(llvm::function_ref<bool(const MedVar &)> Undefined) {
    if (llvm::none_of(Func.Blocks, [&](const MedBlock &Block) {
          return llvm::any_of(Block.Phis, [&](const PhiNode &Phi) {
            return llvm::any_of(Phi.Args, [&](const auto &Arm) {
              return !Arm.second.isConst() && Undefined(Arm.second);
            });
          });
        }))
      return false;
    if (!buildDominators())
      return false;
    collectFacts();
    if (Facts.empty())
      return false;
    indexReaders();
    bool Changed = false;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      if (Order[I] < 0)
        continue;
      for (PhiNode &Phi : Func.Blocks[I].Phis)
        for (unsigned Arm = 0; Arm < Phi.Args.size(); ++Arm) {
          MedVar &Value = Phi.Args[Arm].second;
          if (Value.isConst() || !Undefined(Value) || !unseen(Phi, Arm, I))
            continue;
          Value = MedVar::makeConst(0, Phi.Output.Size);
          Changed = true;
        }
    }
    return Changed;
  }

  /// Replace with zero each PHI arm that no read sees: the PHI's one use is
  /// a selection later in its block that writes the PHI's own register,
  /// after nothing that reads registers it does not name, and the branch
  /// that ends the arm's edge decides the selection for its other arm.
  /// `ite ne; ldrne r3, [r5, #0xc]; addeq r3, r0, #0xc` skips the load where
  /// Z is set and selects r0 + 12 there: what R3 held before is never read.
  bool foldUnobservedArms(bool HasArmPhi) {
    if (!buildDominators())
      return false;
    struct Use {
      unsigned Count = 0;
      size_t Block = 0, Op = 0;
    };
    llvm::DenseMap<Definition, Use> Uses;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      const MedBlock &Block = Func.Blocks[I];
      // A PHI's read is not a selection's.
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &[Pred, Arg] : Phi.Args)
          if (!Arg.isConst())
            Uses[definitionKey(Arg)].Count += 2;
      for (size_t K = 0; K < Block.Ops.size(); ++K)
        for (unsigned N = 0; N < Block.Ops[K].NumInputs; ++N)
          if (const MedVar &In = Block.Ops[K].Inputs[N]; !In.isConst()) {
            Use &Read = Uses[definitionKey(In)];
            ++Read.Count;
            Read.Block = I;
            Read.Op = K;
          }
    }
    bool Changed = false;
    llvm::SmallVector<MedVar, 4> Orphans;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      MedBlock &Block = Func.Blocks[I];
      if (Order[I] < 0 || !Block.ExceptionalSuccs.empty())
        continue;
      for (PhiNode &P : Block.Phis) {
        const auto Read = Uses.find(definitionKey(P.Output));
        if (P.Output.Kind != MedVar::Reg || followsCarriers(P.Output) ||
            Read == Uses.end() || Read->second.Count != 1 ||
            Read->second.Block != I)
          continue;
        const MedOp &Select = Block.Ops[Read->second.Op];
        const unsigned Arm =
            Select.Opcode != NdOp::SELECT || Select.NumInputs != 3 ? 0
            : Select.Inputs[1] == P.Output                         ? 1
            : Select.Inputs[2] == P.Output                         ? 2
                                                                   : 0;
        // Past the selection the register holds another value, so no read
        // the ABI later gives a call or a return can see the PHI's.
        if (!Arm || Select.Output.Kind != MedVar::Reg ||
            Select.Output.RegOff != P.Output.RegOff ||
            Select.Output.Size != P.Output.Size ||
            std::any_of(Block.Ops.begin(), Block.Ops.begin() + Read->second.Op,
                        readsUnnamedState))
          continue;
        const Condition Selects = canonical(Select.Inputs[0]);
        for (auto &[Pred, Arg] : P.Args) {
          const auto From = IndexOfId.find(Pred);
          // An edge back into the block may test a value it redefines.
          if (Arg.isConst() || From == IndexOfId.end() ||
              Order[From->second] < 0 ||
              dominates(static_cast<int>(I), static_cast<int>(From->second)))
            continue;
          const std::optional<Fact> Edge = edgeFact(From->second, I);
          if (!Edge || !Selects.sameTest(Edge->Cond))
            continue;
          const bool Holds =
              Edge->Value != (Selects.Negated != Edge->Cond.Negated);
          if ((Holds ? 1u : 2u) == Arm)
            continue;
          Orphans.push_back(Arg);
          Arg = MedVar::makeConst(0, P.Output.Size);
          Changed = true;
        }
      }
    }
    if (HasArmPhi) {
      for (const MedOp &Op : Func.Blocks.front().Ops) {
        if (!isEntrySeed(Op))
          break;
        ++EntrySeeds;
      }
      Changed |= foldCarriedArms(Orphans);
      // A tail transfer can still carry IP implicitly. Keep its original
      // register PHI intact. When the only explicit read masks a shift
      // count, give just that computation the inputs its predicate uses.
      std::optional<int> NextId;
      for (size_t I = 0; I < Func.Blocks.size(); ++I) {
        MedBlock &B = Func.Blocks[I];
        if (!B.Succs.empty() || Order[I] < 0 || !B.ExceptionalPreds.empty() ||
            !llvm::any_of(
                B.Ops,
                [](const MedOp &Op) {
                  return Op.Opcode == NdOp::CALL && Op.IsTailCall;
                }))
          continue;
        std::optional<PhiNode> Count;
        for (const PhiNode &P : B.Phis) {
          if (!guardedRegister(P.Output) || P.Output.RegOff != armreg::R12 ||
              P.ExceptionalEntry || P.Args.size() != 2)
            continue;
          const auto Read = Uses.find(definitionKey(P.Output));
          if (Read == Uses.end() || Read->second.Count != 1 ||
              Read->second.Block != I)
            continue;
          const size_t K = Read->second.Op;
          auto &Mask = B.Ops[K];
          if (Mask.Opcode != NdOp::INT_AND || Mask.NumInputs != 2 ||
              Mask.Output.Kind != MedVar::Temp || Mask.Inputs[0] != P.Output ||
              Mask.Inputs[0].Size != P.Output.Size || !Mask.Inputs[1].isConst())
            continue;
          for (size_t A = 0; A < P.Args.size(); ++A) {
            const auto &[Pred, Arg] = P.Args[A];
            const auto From = IndexOfId.find(Pred);
            if (Arg.Kind != MedVar::Reg || Arg.RegOff != P.Output.RegOff ||
                Arg.Size != P.Output.Size || From == IndexOfId.end() ||
                Order[From->second] < 0)
              continue;
            const auto Edge = edgeFact(From->second, I);
            if (!Edge || !unobservedFrom(I, K + 1, Mask.Output, Edge))
              continue;
            if (!NextId)
              NextId = med_calling_conv_detail::nextValueId(Func);
            Count = P;
            Count->Output.Kind = MedVar::Temp;
            Count->Output.RegOff = 0;
            Count->Output.Id = (*NextId)++;
            Count->Args[A].second = MedVar::makeConst(0, P.Output.Size);
            Mask.Inputs[0] = Count->Output;
            break;
          }
          if (Count)
            break;
        }
        if (Count) {
          B.Phis.push_back(std::move(*Count));
          Changed = true;
        }
      }
    }
    if (Changed)
      removeUnreadMerges(Orphans);
    return Changed;
  }

  /// Whether an arm of a PHI of \p V's register is followed wherever what it
  /// brings goes (unobservedFrom): an ARM argument register, whose value on
  /// entry would make a parameter.  `itt ne; ldrbne r3, [r1, #5]; tstne r3,
  /// #0x18` tests what it loaded only where the load ran, and a function
  /// that reads R3 nowhere else takes no fourth argument.
  static bool followsCarriers(const MedVar &V) {
    return V.Kind == MedVar::Reg && V.TheArch == Arch::ARM &&
           llvm::is_contained(getTargetRegInfo(V.TheArch).IntParamRegs,
                              V.RegOff);
  }

  // A predicated load can borrow a saved word or IP until it is
  // overwritten. Require a deciding edge for these non-argument words.
  // unobservedFrom still counts a register live at return as a use.
  static bool guardedRegister(const MedVar &V) {
    return V.TheArch == Arch::ARM && V.Kind == MedVar::Reg &&
           V.RegOff >= armreg::R4 && V.RegOff <= armreg::R12 &&
           V.Size == getTargetRegInfo(Arch::ARM).FullRegWidth;
  }

  bool sourceSecondArgumentUnread(const MedVar &Word) {
    if (!buildDominators())
      return false;
    const auto &Ops = Func.Blocks.front().Ops;
    for (size_t K = 0; K < Ops.size() && isEntrySeed(Ops[K]); ++K) {
      const auto &Seed = Ops[K].Output;
      if (Seed.Kind != MedVar::Reg || Seed.RegOff != armreg::R1)
        continue;
      if (Seed.Id != Word.Id || Seed.Size != Word.Size || Seed.SSAVer ||
          Seed.TheArch != Arch::ARM || Ops[K].Inputs[0] != Seed)
        return false;
      indexReads();
      return unobservedFrom(0, K + 1, Seed, std::nullopt,
                            /*ScalarSource=*/true);
    }
    return false;
  }

  /// Replace with zero each arm of a register PHI that nothing
  /// observes on any way on from its edge (unobservedFrom), where the branch
  /// that ends the edge, or one on the way, decides what is selected.  The
  /// values replaced go to \p Orphans.
  bool foldCarriedArms(llvm::SmallVectorImpl<MedVar> &Orphans) {
    indexReads();
    bool Changed = false;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      MedBlock &Block = Func.Blocks[I];
      if (Order[I] < 0 || !Block.ExceptionalSuccs.empty())
        continue;
      // The selection can also precede the branch and its PHI:
      // addlt r2, r0, #12; ldrge r2, [r0, #20]. The false arm of
      // the add keeps the incoming r2, but only until the load. Follow
      // the result under that arm's condition, including implicit reads.
      // Thumb also uses saved GPRs as scratch between the save and restore.
      // The entry copy stays live for its save and any other users.
      for (size_t K = 0; K < Block.Ops.size(); ++K) {
        MedOp &Op = Block.Ops[K];
        if (Op.Opcode != NdOp::SELECT || Op.NumInputs != 3 ||
            Op.Output.Kind != MedVar::Reg || Op.Output.TheArch != Arch::ARM ||
            Op.Output.RegOff > armreg::R12 || Op.Inputs[0].isConst() ||
            Op.Inputs[1].Size != Op.Output.Size ||
            Op.Inputs[2].Size != Op.Output.Size)
          continue;
        for (unsigned Arm : {1u, 2u}) {
          const MedVar &Old = Op.Inputs[Arm];
          if (Old.Kind != MedVar::Reg || Old.RegOff != Op.Output.RegOff ||
              !entryCopyOf(Old) ||
              !unobservedFrom(I, K + 1, Op.Output,
                              Fact{canonical(Op.Inputs[0]), Arm == 1}))
            continue;
          Orphans.push_back(Old);
          const MedVar Taken = Op.Inputs[Arm == 1 ? 2 : 1];
          Op.Opcode = NdOp::COPY;
          Op.Inputs[0] = Taken;
          Op.NumInputs = 1;
          Changed = true;
          break;
        }
      }
      for (PhiNode &P : Block.Phis) {
        const bool Guarded = guardedRegister(P.Output);
        if (!Guarded && !followsCarriers(P.Output))
          continue;
        for (auto &[Pred, Arg] : P.Args) {
          const auto From = IndexOfId.find(Pred);
          // An edge back into the block may test a value it redefines.
          if (Arg.isConst() || From == IndexOfId.end() ||
              Order[From->second] < 0 ||
              dominates(static_cast<int>(I), static_cast<int>(From->second)))
            continue;
          const auto Edge = edgeFact(From->second, I);
          if (Guarded &&
              (!Edge || Arg.Kind != MedVar::Reg ||
               Arg.RegOff != P.Output.RegOff || Arg.Size != P.Output.Size))
            continue;
          if (!unobservedFrom(I, 0, P.Output, Edge))
            continue;
          Orphans.push_back(Arg);
          Arg = MedVar::makeConst(0, P.Output.Size);
          Changed = true;
        }
      }
    }
    return Changed;
  }

  /// The blocks that read each value: an operation's, or a PHI's own.
  void indexReads() {
    LiveIn.clear();
    ReadsIn.clear();
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      const MedBlock &Block = Func.Blocks[I];
      const auto Note = [&](const MedVar &V) {
        if (V.isConst())
          return;
        auto &Blocks = ReadsIn[definitionKey(V)];
        if (!llvm::is_contained(Blocks, I))
          Blocks.push_back(I);
      };
      for (const PhiNode &Phi : Block.Phis) {
        for (const auto &[Pred, Arg] : Phi.Args)
          Note(Arg);
        if (Phi.ExceptionalEntry)
          Note(*Phi.ExceptionalEntry);
      }
      for (size_t K = I == 0 ? EntrySeeds : 0; K < Block.Ops.size(); ++K) {
        const MedOp &Op = Block.Ops[K];
        for (unsigned N = 0; N < Op.NumInputs; ++N)
          Note(Op.Inputs[N]);
      }
    }
  }

  // Re-entering a loop does not necessarily read the old value. Trace
  // each reader backwards to the first definition on each path. A PHI
  // reads its backedge before any PHI in the block replaces its output.
  // Cache the result across arms. Exhaustion keeps the original walk.
  bool mayReadOnEntry(const Definition &Key, size_t At) const {
    const auto Reads = ReadsIn.find(Key);
    if (Reads == ReadsIn.end())
      return false;
    auto [It, Inserted] = LiveIn.try_emplace(Key);
    auto &Live = It->second;
    if (Inserted) {
      const auto ReadsKey = [&](const MedVar &V) {
        return !V.isConst() && definitionKey(V) == Key;
      };
      const auto Kills = [&](const MedVar &V) {
        return V.Size && ReadsKey(V) &&
               (V.Kind == MedVar::Temp ||
                (V.Kind == MedVar::Reg && V.TheArch == Arch::ARM &&
                 V.Size == getTargetRegInfo(Arch::ARM).FullRegWidth));
      };
      const auto DefinedFirst = [&](const MedBlock &Block) {
        if (!Block.ExceptionalSuccs.empty())
          return false;
        for (const auto &Phi : Block.Phis) {
          if (Phi.ExceptionalEntry && ReadsKey(*Phi.ExceptionalEntry))
            return false;
          for (const auto &[Pred, Arg] : Phi.Args)
            if (ReadsKey(Arg))
              return false;
        }
        for (const auto &Phi : Block.Phis)
          if (Kills(Phi.Output))
            return true;
        for (const auto &Op : Block.Ops) {
          for (unsigned I = 0; I < Op.NumInputs; ++I)
            if (ReadsKey(Op.Inputs[I]))
              return false;
          if (Kills(Op.Output))
            return true;
        }
        return false;
      };
      llvm::SmallVector<size_t, 8> Pending(Reads->second.begin(),
                                           Reads->second.end());
      llvm::DenseSet<size_t> Seen;
      Live.emplace();
      while (!Pending.empty()) {
        const size_t B = Pending.pop_back_val();
        if (!Seen.insert(B).second)
          continue;
        if (Seen.size() > limits::ir::kUnobservedArmWalkBlocks) {
          Live.reset();
          break;
        }
        if (DefinedFirst(Func.Blocks[B]))
          continue;
        Live->push_back(B);
        llvm::append_range(Pending, Predecessors[B]);
      }
    }
    return !Live || llvm::is_contained(*Live, At);
  }

  /// Whether \p Op belongs to the entry prefix of identity copies that SSA
  /// inserts for live-in registers and flags (in variable-id order).
  static bool isEntrySeed(const MedOp &Op) {
    if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1)
      return false;
    const MedVar &In = Op.Inputs[0], &Out = Op.Output;
    if (In.Kind != Out.Kind || In.Size != Out.Size)
      return false;
    if (Out.Kind == MedVar::Flag)
      return In == Out && In.SSAVer == 0 && In.RegOff == Out.RegOff;
    return Out.Kind == MedVar::Reg && In.RegOff == Out.RegOff &&
           med_calling_conv_detail::isEntryLiveInCopy(Op, Out.RegOff);
  }

  /// Whether an operation only computes its result from its operands: it
  /// reads no memory, cannot trap and leaves no other state.
  static bool onlyComputes(NdOp Opcode) {
    switch (Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR:
    case NdOp::INT_MULT:
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_SLESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::INT_NEGATE:
    case NdOp::INT_NOT:
    case NdOp::INT_CARRY:
    case NdOp::INT_SOVF:
    case NdOp::INT_SBOR:
    case NdOp::INT_NEG2:
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
    case NdOp::BOOL_NOT:
    case NdOp::CONCAT:
    case NdOp::SUBBYTES:
    case NdOp::POPCOUNT:
    case NdOp::LZCOUNT:
      return true;
    default:
      return false;
    }
  }

  /// The value \p Facts give the condition \p V, where one decides it: past
  /// negations, copies and the selections they decide (`tstne` keeps Z where
  /// the IT condition fails, so a branch on the new Z tests the old one).
  std::optional<bool> decide(MedVar V, llvm::ArrayRef<Fact> Facts) const {
    unsigned Remaining = limits::kMaxScalarBranchFiniteDepth;
    return decide(V, Facts, Remaining);
  }

  std::optional<bool> decide(MedVar V, llvm::ArrayRef<Fact> Facts,
                             unsigned &Remaining) const {
    bool Negated = false;
    while (Remaining) {
      --Remaining;
      if (V.isConst())
        return (V.ConstVal != 0) != Negated;
      const MedOp *Def = definition(V);
      if (Def && Def->Opcode == NdOp::BOOL_NOT && Def->NumInputs == 1) {
        Negated = !Negated;
        V = Def->Inputs[0];
        continue;
      }
      if (Def && Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          Def->Inputs[0].Size == V.Size) {
        V = Def->Inputs[0];
        continue;
      }
      if (Def && Def->Opcode == NdOp::SELECT && Def->NumInputs == 3 &&
          Def->Inputs[1].Size == V.Size && Def->Inputs[2].Size == V.Size)
        if (const std::optional<bool> Arm =
                decide(Def->Inputs[0], Facts, Remaining)) {
          V = Def->Inputs[*Arm ? 1 : 2];
          continue;
        }
      break;
    }
    const Condition Test = canonical(V);
    for (const Fact &F : Facts)
      if (Test.sameTest(F.Cond))
        return (F.Value != (Test.Negated != F.Cond.Negated)) != Negated;
    return std::nullopt;
  }

  /// The value \p Facts give the comparison \p V where it is another one of the
  /// same operands (`x > y` after `x == y`), or of a value with another
  /// constant (`x > 0x59` after `x < 0x5a`).
  std::optional<bool>
  decideComparison(const MedVar &V, llvm::ArrayRef<const Fact *> Facts) const {
    const Condition Test = canonical(V);
    std::optional<Comparison> Asked = comparisonOf(Test.Opcode);
    if (!Asked || Test.Left == Test.Right ||
        Test.Left.Size != Test.Right.Size ||
        (Test.Left.Constant && Test.Right.Constant) || !Test.Left.Size ||
        Test.Left.Size > sizeof(uint64_t))
      return std::nullopt;
    const unsigned Bits = Test.Left.Size * 8;
    // The value compared with a constant, from its left.
    const bool Mirror = Test.Left.Constant;
    const Operand &Value = Mirror ? Test.Right : Test.Left;
    const Operand &Other = Mirror ? Test.Left : Test.Right;
    const auto Constant = [&](const Operand &O) {
      return llvm::APInt(Bits, O.Value, /*isSigned=*/false,
                         /*implicitTrunc=*/true);
    };
    if (Mirror)
      Asked->Outcomes = mirrored(Asked->Outcomes);
    NumberRange Range(Bits);
    uint8_t Signed = Any, Unsigned = Any;
    for (const Fact *F : Facts) {
      std::optional<Comparison> Held = comparisonOf(F->Cond.Opcode);
      if (!Held || F->Cond.Left.Size != Test.Left.Size ||
          F->Cond.Right.Size != Test.Left.Size)
        continue;
      const bool FromLeft = F->Cond.Left == Value;
      if (!FromLeft && !(F->Cond.Right == Value))
        continue;
      const Operand &With = FromLeft ? F->Cond.Right : F->Cond.Left;
      if (F->Value == F->Cond.Negated)
        Held->Outcomes ^= Any;
      if (!FromLeft)
        Held->Outcomes = mirrored(Held->Outcomes);
      if (Other.Constant && With.Constant) {
        Range.restrict(*Held, Constant(With));
      } else if (With == Other) {
        if (Held->Signed)
          Signed &= Held->Outcomes;
        if (Held->Unsigned)
          Unsigned &= Held->Outcomes;
      }
    }
    if (Other.Constant) {
      Signed = Range.outcomes(Constant(Other), /*IsSigned=*/true);
      Unsigned = Range.outcomes(Constant(Other), /*IsSigned=*/false);
    } else if (!(Signed & Unsigned & Equal)) {
      Signed &= ~Equal;
      Unsigned &= ~Equal;
    } else if (Signed == Equal || Unsigned == Equal) {
      Signed = Unsigned = Equal;
    }
    const uint8_t Possible = Asked->Signed ? Signed : Unsigned;
    // No outcome at all: nothing runs here, and nothing is decided.
    if (!Possible)
      return std::nullopt;
    if (!(Possible & Asked->Outcomes))
      return Test.Negated;
    if (!(Possible & ~Asked->Outcomes))
      return !Test.Negated;
    return std::nullopt;
  }

  /// Replace each conditional branch whose condition the branches above it
  /// decide by a jump to the successor it always takes, where another way
  /// still reaches the other one.
  bool foldBranches() {
    if (!buildDominators())
      return false;
    collectFacts();
    if (Facts.empty())
      return false;
    bool Changed = false;
    for (size_t Index = 0; Index < Func.Blocks.size(); ++Index) {
      if (Order[Index] < 0)
        continue;
      const auto Targets = branchTargets(Index);
      if (!Targets)
        continue;
      llvm::SmallVector<const Fact *, 8> Known;
      for (int Up = static_cast<int>(Index);; Up = Idom[Up]) {
        if (const auto Found = Facts.find(Up); Found != Facts.end())
          for (const Fact &F : Found->second)
            Known.push_back(&F);
        if (Idom[Up] == Up)
          break;
      }
      if (Known.empty())
        continue;
      MedOp &Branch = Func.Blocks[Index].Ops.back();
      const Condition Test = canonical(Branch.Inputs[1]);
      std::optional<bool> Holds;
      for (const Fact *F : Known)
        if (Test.sameTest(F->Cond)) {
          Holds = F->Value != (Test.Negated != F->Cond.Negated);
          break;
        }
      if (!Holds)
        Holds = decideComparison(Branch.Inputs[1], Known);
      if (!Holds)
        continue;
      const size_t Live = *Holds ? Targets->first : Targets->second;
      const size_t Dead = *Holds ? Targets->second : Targets->first;
      // The test above a computed jump is the bound of its table.
      const auto Dispatches = [&](size_t I) {
        const MedBlock &Block = Func.Blocks[I];
        return !Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::INDIR_BR;
      };
      if (Dispatches(Live) || Dispatches(Dead) || !reachedPast(Index, Dead))
        continue;
      MedBlock &Block = Func.Blocks[Index], &Left = Func.Blocks[Dead];
      Branch.Opcode = NdOp::BRANCH;
      Branch.Inputs[0] =
          MedVar::makeConst(Func.Blocks[Live].StartAddr, Branch.Inputs[0].Size);
      Branch.Inputs[1] = {};
      Branch.NumInputs = 1;
      llvm::erase(Block.Succs, Left.Id);
      llvm::erase(Left.Preds, Block.Id);
      for (PhiNode &Phi : Left.Phis)
        llvm::erase_if(Phi.Args,
                       [&](const auto &Arg) { return Arg.first == Block.Id; });
      Changed = true;
    }
    return Changed;
  }

  /// Evidence is tied to the original direct transfer. A changed target,
  /// a prototype or an omitted callee cannot prove the argument unused.
  bool tailIgnores(const MedOp &Op, uint64_t Register, uint16_t Bytes) const {
    if (!Op.IsTailCall)
      return false;
    const uint32_t Unread = armUnreadArgumentWords(Func, Op);
    if (!Unread)
      return false;
    const auto &TRI = getTargetRegInfo(Arch::ARM);
    for (const auto &[K, Reg] : llvm::enumerate(TRI.IntParamRegs))
      if (Reg == Register && Bytes <= TRI.PointerSize)
        return (Unread & (uint32_t{1} << K)) != 0;
    return false;
  }

  /// Whether nothing observes \p Value, from operation \p FirstOp of the
  /// block at \p At on, on any way that starts where \p Edge holds.  What
  /// is computed from it only by operations that compute (onlyComputes)
  /// carries it on; a selection \p Edge, or a branch on the way, decides
  /// drops it when it takes its other arm.  Anything else that reads a
  /// carrier observes it: memory, a call, a branch's condition, a trap.  So
  /// does what reads registers its operands do not name while one holds a
  /// carrier: a call or a tail call, an intrinsic, an exception, and a
  /// return of any register but an argument register that returns nothing.
  bool unobservedFrom(size_t At, size_t FirstOp, const MedVar &Value,
                      std::optional<Fact> Edge,
                      bool ScalarSource = false) const {
    const TargetRegInfo &TRI = getTargetRegInfo(Value.TheArch);
    // A register an argument passes and a return does not hand back.
    const auto Scratch = [&](uint64_t RegOff) {
      return (ScalarSource && RegOff == TRI.IntReturnReg2) ||
             (!TRI.isReturnReg(RegOff) &&
              llvm::is_contained(TRI.IntParamRegs, RegOff));
    };
    /// A way into a block: the predecessor it comes from (none for the
    /// start), the registers that hold a carrier there, by offset and
    /// width, and what holds of the branches on the way.
    struct Way {
      size_t Block = 0;
      std::optional<size_t> Pred;
      llvm::SmallVector<std::pair<uint64_t, uint16_t>, 4> Registers;
      llvm::SmallVector<Fact, 4> Facts;
      /// The values that carry the value on this way: what a block defines
      /// carries it on one way into the block and not on another.
      llvm::SmallVector<Definition, 8> Carried;
    };
    // Ways already walked, by block, predecessor, registers, facts and
    // carriers.
    using FactKey = std::tuple<NdOp, Operand, Operand, bool, bool>;
    using Register = std::pair<uint64_t, uint16_t>;
    std::set<std::tuple<size_t, std::optional<size_t>, std::vector<Register>,
                        std::vector<FactKey>, std::vector<Definition>>>
        Seen;
    std::vector<Way> Work;
    {
      Way First;
      First.Block = At;
      if (Value.Kind == MedVar::Reg)
        First.Registers.push_back({Value.RegOff, Value.Size});
      First.Carried.push_back(definitionKey(Value));
      if (Edge)
        First.Facts.push_back(*Edge);
      Work.push_back(std::move(First));
    }
    unsigned Steps = 0;
    while (!Work.empty()) {
      Way W = std::move(Work.back());
      Work.pop_back();
      {
        std::vector<Register> Regs(W.Registers.begin(), W.Registers.end());
        llvm::sort(Regs);
        std::vector<FactKey> Holds;
        for (const Fact &F : W.Facts)
          Holds.emplace_back(F.Cond.Opcode, F.Cond.Left, F.Cond.Right,
                             F.Cond.Negated, F.Value);
        llvm::sort(Holds);
        std::vector<Definition> Values(W.Carried.begin(), W.Carried.end());
        llvm::sort(Values);
        if (!Seen.insert({W.Block, W.Pred, std::move(Regs), std::move(Holds),
                          std::move(Values)})
                 .second)
          continue;
      }
      const auto Carries = [&](const MedVar &V) {
        return !V.isConst() && llvm::is_contained(W.Carried, definitionKey(V));
      };
      if (++Steps > limits::ir::kUnobservedArmWalkBlocks)
        return false;
      const size_t B = W.Block;
      const MedBlock &Block = Func.Blocks[B];
      if (!Block.ExceptionalSuccs.empty())
        return false;
      const auto Write = [&](const MedVar &Out, bool Carrier) {
        if (!Out.Size || Out.isConst())
          return;
        if (Out.Kind == MedVar::Reg) {
          const auto Found = llvm::find_if(W.Registers, [&](const auto &R) {
            return R.first == Out.RegOff;
          });
          if (Carrier) {
            if (Found == W.Registers.end())
              W.Registers.push_back({Out.RegOff, Out.Size});
            else
              Found->second = std::max(Found->second, Out.Size);
          } else if (Found != W.Registers.end()) {
            if (Out.Size >= Found->second)
              W.Registers.erase(Found);
            else
              // A wider read of this version still sees the surviving bytes.
              Carrier = true;
          }
        }
        // On re-entering a block its SSA definitions execute again. Each
        // new value supersedes the one this instruction made last time.
        const Definition Key = definitionKey(Out);
        if (Carrier) {
          if (!llvm::is_contained(W.Carried, Key))
            W.Carried.push_back(Key);
        } else
          llvm::erase(W.Carried, Key);
      };
      // All PHIs read the predecessor's values before any PHI writes the
      // new iteration's values (including PHIs that exchange old outputs).
      if (W.Pred) {
        llvm::SmallVector<bool, 8> Incoming;
        llvm::SmallVector<uint64_t, 4> CarriedRegisters;
        for (const PhiNode &Phi : Block.Phis) {
          bool Carrier = false;
          for (const auto &[Pred, Arg] : Phi.Args) {
            const auto From = IndexOfId.find(Pred);
            Carrier |= From != IndexOfId.end() && From->second == *W.Pred &&
                       Carries(Arg);
          }
          Incoming.push_back(Carrier);
          if (Carrier && Phi.Output.Kind == MedVar::Reg)
            CarriedRegisters.push_back(Phi.Output.RegOff);
        }
        for (size_t I = 0; I < Block.Phis.size(); ++I) {
          const MedVar &Out = Block.Phis[I].Output;
          // Aliased register PHIs describe simultaneous views. If one
          // brings a carrier, conservatively mark all views of that register.
          const bool Carrier =
              Incoming[I] || (Out.Kind == MedVar::Reg &&
                              llvm::is_contained(CarriedRegisters, Out.RegOff));
          Write(Out, Carrier);
        }
      }
      for (size_t K = W.Pred ? 0 : FirstOp; K < Block.Ops.size(); ++K) {
        const MedOp &Op = Block.Ops[K];
        bool In = false;
        for (unsigned N = 0; N < Op.NumInputs; ++N)
          In |= Carries(Op.Inputs[N]);
        bool Out = false;
        switch (Op.Opcode) {
        case NdOp::SELECT: {
          if (Op.NumInputs != 3 || Carries(Op.Inputs[0]))
            return false;
          const std::optional<bool> Taken = decide(Op.Inputs[0], W.Facts);
          Out = Taken ? Carries(Op.Inputs[*Taken ? 1 : 2])
                      : Carries(Op.Inputs[1]) || Carries(Op.Inputs[2]);
          break;
        }
        case NdOp::CALL:
        case NdOp::INDIR_CALL:
          if (In || (ScalarSource && !W.Registers.empty()) ||
              (Op.CalleeRegisterArgs < 0 && llvm::any_of(
                                                W.Registers,
                                                [&](const auto &R) {
                                                  return !tailIgnores(
                                                      Op, R.first, R.second);
                                                })))
            return false;
          break;
        case NdOp::INTRINSIC:
          if (In || !W.Registers.empty())
            return false;
          break;
        case NdOp::RETURN:
          if (In || llvm::any_of(W.Registers, [&](const auto &R) {
                return !Scratch(R.first);
              }))
            return false;
          break;
        case NdOp::BRANCH:
        case NdOp::COND_BR:
        case NdOp::INDIR_BR:
          if (In)
            return false;
          break;
        default:
          if (In && !onlyComputes(Op.Opcode))
            return false;
          Out = In;
          break;
        }
        Write(Op.Output, Out);
      }
      // Where control goes on: the successors the last branch leaves for,
      // each with what its edge says of the branch's condition.
      llvm::SmallVector<std::pair<size_t, std::optional<Fact>>, 2> Next;
      const MedOp *Last = Block.Ops.empty() ? nullptr : &Block.Ops.back();
      llvm::SmallVector<size_t, 2> Succs;
      for (int Id : Block.Succs) {
        const auto Found = IndexOfId.find(Id);
        if (Found == IndexOfId.end())
          return false;
        if (!llvm::is_contained(Succs, Found->second))
          Succs.push_back(Found->second);
      }
      // An unaccounted conditional fall-through may leave the function.
      if (Last && Last->Opcode == NdOp::COND_BR && Succs.size() != 2 &&
          !W.Registers.empty())
        return false;
      // A branch to code outside the function passes its registers on.
      if (Last &&
          (Last->Opcode == NdOp::BRANCH || Last->Opcode == NdOp::COND_BR) &&
          Last->NumInputs && Last->Inputs[0].isConst() &&
          llvm::none_of(Succs,
                        [&](size_t Succ) {
                          return Func.Blocks[Succ].StartAddr ==
                                 Last->Inputs[0].ConstVal;
                        }) &&
          !W.Registers.empty())
        return false;
      if (Last && Last->Opcode == NdOp::INDIR_BR && Succs.empty() &&
          !W.Registers.empty())
        return false;
      if (Last && Last->Opcode == NdOp::COND_BR && Last->NumInputs >= 2 &&
          Last->Inputs[0].isConst() && !Last->Inputs[1].isConst() &&
          Succs.size() == 2 &&
          (Func.Blocks[Succs[0]].StartAddr == Last->Inputs[0].ConstVal) !=
              (Func.Blocks[Succs[1]].StartAddr == Last->Inputs[0].ConstVal)) {
        const Condition Cond = canonical(Last->Inputs[1]);
        const std::optional<bool> Taken = decide(Last->Inputs[1], W.Facts);
        for (size_t Succ : Succs) {
          const bool ToTarget =
              Func.Blocks[Succ].StartAddr == Last->Inputs[0].ConstVal;
          if (Taken && *Taken != ToTarget)
            continue;
          Next.push_back({Succ, Fact{Cond, ToTarget}});
        }
      } else {
        for (size_t Succ : Succs)
          Next.push_back({Succ, std::nullopt});
      }
      for (const auto &[Succ, Branch] : Next) {
        if (W.Registers.empty() &&
            llvm::none_of(W.Carried, [&](const Definition &Key) {
              return mayReadOnEntry(Key, Succ);
            }))
          continue;
        Way Into;
        Into.Block = Succ;
        Into.Pred = B;
        Into.Registers = W.Registers;
        Into.Carried = W.Carried;
        // A fact of one pass round a loop need not hold on the next.
        if (Order[Succ] > Order[B]) {
          Into.Facts = W.Facts;
          if (Branch)
            Into.Facts.push_back(*Branch);
        }
        Work.push_back(std::move(Into));
      }
    }
    return true;
  }

  /// Remove each PHI of a register, from the values in \p Orphans on, that
  /// nothing reads any more: no operation or PHI names it, its block reads
  /// no register a call, a return or an intrinsic names only later, and
  /// every successor takes another value of the register on its edge or
  /// writes the whole register before anything could read it so.  What it
  /// merged loses that read in turn.
  void removeUnreadMerges(llvm::ArrayRef<MedVar> Orphans) {
    llvm::DenseMap<Definition, unsigned> Reads;
    // Each merge by the definition it makes; one that two PHIs make (two
    // views of a register) is never removed.
    llvm::DenseMap<Definition, std::pair<size_t, size_t>> Merges;
    llvm::DenseSet<Definition> Shared;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      const MedBlock &Block = Func.Blocks[I];
      for (size_t K = 0; K < Block.Phis.size(); ++K) {
        const PhiNode &Phi = Block.Phis[K];
        if (!Merges.try_emplace(definitionKey(Phi.Output), I, K).second)
          Shared.insert(definitionKey(Phi.Output));
        for (const auto &[Pred, Arg] : Phi.Args)
          if (!Arg.isConst())
            ++Reads[definitionKey(Arg)];
      }
      for (size_t K = I == 0 ? EntrySeeds : 0; K < Block.Ops.size(); ++K) {
        const MedOp &Op = Block.Ops[K];
        for (unsigned N = 0; N < Op.NumInputs; ++N)
          if (!Op.Inputs[N].isConst())
            ++Reads[definitionKey(Op.Inputs[N])];
      }
    }
    llvm::SmallVector<MedVar, 8> Work(Orphans.begin(), Orphans.end());
    llvm::DenseSet<Definition> Removed;
    // What the function was entered with in an argument register, where
    // nothing reads it any more.
    llvm::SmallVector<MedVar, 4> Entries;
    while (!Work.empty()) {
      const MedVar V = Work.pop_back_val();
      const Definition Key = definitionKey(V);
      const auto Merge = Merges.find(Key);
      if (followsCarriers(V) && Merge == Merges.end() &&
          Reads.lookup(Key) == 0 && entryCopyOf(V) &&
          llvm::none_of(Entries, [&](const MedVar &E) {
            return definitionKey(E) == Key;
          }))
        Entries.push_back(V);
      if (V.isConst() || V.Kind != MedVar::Reg || Merge == Merges.end() ||
          Shared.contains(Key) || Removed.contains(Key) ||
          Reads.lookup(Key) != 0 || !mergeEndsUnread(Merge->second.first, V))
        continue;
      Removed.insert(Key);
      PhiNode &Phi =
          Func.Blocks[Merge->second.first].Phis[Merge->second.second];
      for (const auto &[Pred, Arg] : Phi.Args)
        if (!Arg.isConst()) {
          --Reads[definitionKey(Arg)];
          Work.push_back(Arg);
        }
    }
    if (!Removed.empty())
      for (MedBlock &Block : Func.Blocks)
        llvm::erase_if(Block.Phis, [&](const PhiNode &Phi) {
          return Removed.contains(definitionKey(Phi.Output));
        });
    dropUnreadEntries(Entries);
  }
  /// The index in the first block of the copy that declares \p V the value
  /// its register holds on entry (`COPY R3 R3`), if one does.
  std::optional<size_t> entryCopyOf(const MedVar &V) const {
    const MedBlock &Entry = Func.Blocks.front();
    for (size_t K = 0; K < EntrySeeds; ++K) {
      const MedOp &Op = Entry.Ops[K];
      if (definitionKey(Op.Output) == definitionKey(V))
        return K;
    }
    return std::nullopt;
  }

  /// Remove the entry copy of each argument register in \p Entries whose
  /// value nothing reads and nothing observes on any way from the entry
  /// (unobservedFrom): the function takes no argument there, so ABI
  /// discovery must not find one.
  void dropUnreadEntries(llvm::ArrayRef<MedVar> Entries) {
    if (Entries.empty())
      return;
    indexReads();
    llvm::SmallVector<size_t, 4> Copies;
    for (const MedVar &V : Entries) {
      const std::optional<size_t> Copy = entryCopyOf(V);
      if (Copy && !ReadsIn.count(definitionKey(V)) &&
          !ReadsIn.count(
              definitionKey(Func.Blocks.front().Ops[*Copy].Inputs[0])) &&
          unobservedFrom(0, *Copy + 1, V, std::nullopt))
        Copies.push_back(*Copy);
    }
    llvm::sort(Copies, std::greater<size_t>());
    MedBlock &Entry = Func.Blocks.front();
    for (size_t Copy : Copies)
      Entry.Ops.erase(Entry.Ops.begin() + static_cast<long>(Copy));
  }

  /// Whether no read follows the merge \p V at the top of the block at
  /// \p At: nothing in the block reads registers its operands do not name,
  /// no branch leaves the function, and each successor takes another value
  /// of V's register on its edge or writes the whole register before it
  /// could.
  bool mergeEndsUnread(size_t At, const MedVar &V) const {
    const MedBlock &Block = Func.Blocks[At];
    if (!Block.ExceptionalSuccs.empty() || Block.Succs.empty() ||
        llvm::any_of(Block.Ops, readsRegistersImplicitly))
      return false;
    // A branch out of the function is a tail call, which reads what the ABI
    // gives it.
    for (const MedOp &Op : Block.Ops)
      if ((Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) &&
          Op.NumInputs && Op.Inputs[0].isConst() &&
          llvm::none_of(Block.Succs, [&](int Id) {
            const auto Found = IndexOfId.find(Id);
            return Found != IndexOfId.end() &&
                   Func.Blocks[Found->second].StartAddr ==
                       Op.Inputs[0].ConstVal;
          }))
        return false;
    const auto Writes = [&](const MedVar &Out) {
      return Out.Kind == MedVar::Reg && Out.RegOff == V.RegOff &&
             Out.Size >= V.Size;
    };
    if (llvm::any_of(Block.Ops,
                     [&](const MedOp &Op) { return Writes(Op.Output); }))
      return true;
    for (int Id : Block.Succs) {
      const auto Found = IndexOfId.find(Id);
      if (Found == IndexOfId.end())
        return false;
      const MedBlock &Succ = Func.Blocks[Found->second];
      if (!Succ.ExceptionalSuccs.empty())
        return false;
      if (llvm::any_of(Succ.Phis,
                       [&](const PhiNode &Phi) { return Writes(Phi.Output); }))
        continue;
      bool Rewritten = false;
      for (const MedOp &Op : Succ.Ops) {
        if (readsRegistersImplicitly(Op))
          return false;
        if (Writes(Op.Output)) {
          Rewritten = true;
          break;
        }
      }
      if (!Rewritten)
        return false;
    }
    return true;
  }

  /// Whether \p Op reads registers its operands do not name: a call or a
  /// return reads what the ABI later gives it, and an indirect branch may
  /// leave for a call.
  static bool readsRegistersImplicitly(const MedOp &Op) {
    return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::INTRINSIC ||
           Op.Opcode == NdOp::INDIR_BR;
  }

  /// Whether \p V is 0 or 1, as every comparison is.
  bool isTruthValue(const MedVar &V) const {
    const MedOp *Def = definition(V);
    return Def && Def->Output == V && V.Size == 1 &&
           yieldsTruthValue(Def->Opcode);
  }

  /// Take each arm of the selection \p Op past the selections on the same
  /// predicate that make it.  One that is the predicate itself is true or
  /// false there: `cmp r1, #0; cmpne r2, #5` leaves Z set where the second
  /// comparison does not run.
  bool foldNestedArms(MedOp &Op) const {
    bool Changed = false;
    std::optional<Condition> Outer;
    for (unsigned Arm : {1u, 2u})
      for (unsigned Depth = 0; Depth < limits::ir::kMaxNestedSelections;
           ++Depth) {
        MedVar &In = Op.Inputs[Arm];
        const MedOp *Inner = definition(In);
        if (!Inner || Inner == &Op || Inner->Opcode != NdOp::SELECT ||
            Inner->NumInputs != 3 || Inner->Output != In ||
            Inner->Output.Size != In.Size || Inner->Inputs[0].isConst())
          break;
        if (!Outer)
          Outer = canonical(Op.Inputs[0]);
        const auto Same = isPredicate(canonical(Inner->Inputs[0]), *Outer);
        if (!Same)
          break;
        const MedVar &Taken = Inner->Inputs[*Same == (Arm == 1) ? 1 : 2];
        if (Taken.Size != In.Size || Taken == In)
          break;
        In = Taken;
        Changed = true;
      }
    for (unsigned Arm : {1u, 2u})
      if (MedVar &In = Op.Inputs[Arm]; !In.isConst() && isTruthValue(In)) {
        if (!Outer)
          Outer = canonical(Op.Inputs[0]);
        if (const auto Same = isPredicate(canonical(In), *Outer)) {
          In = MedVar::makeConst(*Same == (Arm == 1), 1);
          Changed = true;
        }
      }
    return Changed;
  }

  /// Whether \p A holds wherever \p B does, and only there: true, or false
  /// where it holds just where \p B does not. Nothing where neither is known.
  /// ARM's GT, `!Z && N == V`, is the negation of its LE, `Z || N != V`, and
  /// each predicated instruction computes its own.
  std::optional<bool> isPredicate(const Condition &A,
                                  const Condition &B) const {
    if (A.sameTest(B))
      return A.Negated == B.Negated;
    if (samePredicate(A, B))
      return A.Negated == B.Negated;
    if (A.Opcode != NdOp::NOP || B.Opcode != NdOp::NOP || A.Left.Constant ||
        B.Left.Constant)
      return std::nullopt;
    const MedOp *X = Defs.lookup(A.Left.Key);
    const MedOp *Y = Defs.lookup(B.Left.Key);
    if (X && Y && X->Opcode == NdOp::SELECT && Y->Opcode == NdOp::SELECT) {
      const std::optional<bool> Same = isSameChoice(*X, *Y);
      return Same ? std::optional<bool>(*Same == (A.Negated == B.Negated))
                  : std::nullopt;
    }
    const auto Joins = [](const MedOp *Op, NdOp Opcode) {
      return Op && Op->Opcode == Opcode && Op->NumInputs == 2;
    };
    if (!(Joins(X, NdOp::BOOL_AND) && Joins(Y, NdOp::BOOL_OR)) &&
        !(Joins(X, NdOp::BOOL_OR) && Joins(Y, NdOp::BOOL_AND)))
      return std::nullopt;
    for (unsigned I = 0; I != 2; ++I) {
      const Condition Left = canonical(X->Inputs[I]);
      const Condition Right = canonical(Y->Inputs[I]);
      if (!Left.sameTest(Right) || Left.Negated == Right.Negated)
        return std::nullopt;
    }
    return A.Negated != B.Negated;
  }

  /// Whether the choices \p X and \p Y between truth values, by one condition
  /// or by its negation, choose the same one always, or never.
  std::optional<bool> isSameChoice(const MedOp &X, const MedOp &Y) const {
    if (X.NumInputs != 3 || Y.NumInputs != 3 || X.Output.Size != 1 ||
        Y.Output.Size != 1 || X.Inputs[0].isConst() || Y.Inputs[0].isConst())
      return std::nullopt;
    const Condition Of = canonical(X.Inputs[0]), By = canonical(Y.Inputs[0]);
    if (!samePredicate(Of, By))
      return std::nullopt;
    std::optional<bool> Same;
    for (const unsigned Arm : {1u, 2u}) {
      const MedVar &Left = X.Inputs[Arm];
      const MedVar &Right = Y.Inputs[Of.Negated == By.Negated ? Arm : 3 - Arm];
      std::optional<bool> Agree;
      if (Left.isConst() && Right.isConst()) {
        if (Left.ConstVal > 1 || Right.ConstVal > 1)
          return std::nullopt;
        Agree = Left.ConstVal == Right.ConstVal;
      } else if (isTruthValue(Left) && isTruthValue(Right)) {
        const Condition Taken = canonical(Left), Other = canonical(Right);
        if (samePredicate(Taken, Other))
          Agree = Taken.Negated == Other.Negated;
      }
      if (!Agree || (Same && *Same != *Agree))
        return std::nullopt;
      Same = Agree;
    }
    return Same;
  }

  // ARM LE and LS rebuild Z || (N != V) and !C || Z for each
  // predicated instruction. Match the flag operands, including their
  // polarity, even when the intermediate comparisons have distinct names.
  bool samePredicate(const Condition &A, const Condition &B) const {
    if (A.sameTest(B))
      return true;
    if (A.Opcode != NdOp::NOP || B.Opcode != NdOp::NOP || A.Left.Constant ||
        B.Left.Constant)
      return false;
    const MedOp *X = Defs.lookup(A.Left.Key);
    const MedOp *Y = Defs.lookup(B.Left.Key);
    if (!X || !Y || X->Opcode != Y->Opcode || X->NumInputs != 2 ||
        Y->NumInputs != 2 ||
        (X->Opcode != NdOp::BOOL_OR && X->Opcode != NdOp::BOOL_AND))
      return false;
    for (unsigned I = 0; I < X->NumInputs; ++I) {
      const auto Left = canonical(X->Inputs[I]);
      const auto Right = canonical(Y->Inputs[I]);
      if (Left.Negated != Right.Negated || !Left.sameTest(Right))
        return false;
    }
    return true;
  }

  /// A Thumb IT instruction can select a register and then compare it
  /// under the same predicate. A comparison temporary used only by that
  /// predicate's selected flags sees just the selected register word.
  /// Keep the register definition itself intact for all other readers.
  bool foldPredicatedInputs() {
    struct Demand {
      size_t Remaining = 0;
      std::optional<Fact> Guard;
    };
    llvm::DenseMap<ValueKey, Demand> Uses;
    const auto Count = [&](const MedVar &V) {
      if (V.Kind == MedVar::Temp)
        ++Uses[{V.Id, V.SSAVer}].Remaining;
    };
    for (const auto &Block : Func.Blocks) {
      for (const auto &Phi : Block.Phis) {
        for (const auto &[Pred, V] : Phi.Args)
          Count(V);
        if (Phi.ExceptionalEntry)
          Count(*Phi.ExceptionalEntry);
      }
      for (const auto &Op : Block.Ops)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          Count(Op.Inputs[I]);
    }

    // A PHI, an unguarded use or a different predicate leaves a count
    // outstanding. No traversal order can turn a missing proof into a fact.
    const auto Require = [&](const MedVar &V, const Fact &Under) {
      if (V.Kind != MedVar::Temp)
        return;
      auto &Use = Uses.find({V.Id, V.SSAVer})->second;
      if (!Use.Guard)
        Use.Guard = Under;
      if (Use.Guard->Value == Under.Value &&
          samePredicate(Use.Guard->Cond, Under.Cond))
        --Use.Remaining;
    };
    bool Changed = false;
    for (auto &Block : Func.Blocks)
      for (auto &Op : llvm::reverse(Block.Ops)) {
        if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
            !Op.Inputs[0].isConst()) {
          Condition Test = canonical(Op.Inputs[0]);
          const bool Positive = !Test.Negated;
          Test.Negated = false;
          Require(Op.Inputs[1], {Test, Positive});
          Require(Op.Inputs[2], {Test, !Positive});
          continue;
        }
        if (Op.Output.Kind != MedVar::Temp || !onlyComputes(Op.Opcode))
          continue;
        const auto Found = Uses.find({Op.Output.Id, Op.Output.SSAVer});
        if (Found == Uses.end() || Found->second.Remaining ||
            !Found->second.Guard || definition(Op.Output) != &Op)
          continue;
        const Fact &Under = *Found->second.Guard;
        for (unsigned I = 0; I < Op.NumInputs; ++I) {
          auto &In = Op.Inputs[I];
          Require(In, Under);
          if (In.Kind != MedVar::Reg || In.TheArch != Arch::ARM)
            continue;
          const auto *Select = definition(In);
          if (!Select || Select->Opcode != NdOp::SELECT ||
              Select->NumInputs != 3 || Select->Output != In ||
              Select->Output.Size != In.Size ||
              Select->Output.RegOff != In.RegOff)
            continue;
          const auto Test = canonical(Select->Inputs[0]);
          if (!samePredicate(Test, Under.Cond))
            continue;
          const auto &Taken =
              Select->Inputs[Under.Value != Test.Negated ? 1 : 2];
          if (Taken.Size == In.Size && Taken != In) {
            In = Taken;
            Changed = true;
          }
        }
      }
    return Changed;
  }

  // A loop can enter with a tested word spilled into the frame and
  // continue after testing a reload. The SSA names differ. Require every
  // incoming edge to establish the same nonzero word, and stop at anything
  // that could change it, including an unclassified memory access.
  bool nonzeroFrameWord(size_t Index, const Condition &Test, Arch A) {
    if (!Index || Test.Opcode != NdOp::INT_EQUAL || Test.Left.Constant ||
        !Test.Right.Constant || Test.Right.Value || Test.Left.Size != 4 ||
        Predecessors[Index].size() < 2 ||
        !Func.Blocks[Index].ExceptionalPreds.empty())
      return false;
    const auto *Load = Defs.lookup(Test.Left.Key);
    if (!Load || Load->Opcode != NdOp::LOAD)
      return false;

    auto Word = [&](const MedOp &Op) -> std::optional<int64_t> {
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          (Op.Opcode == NdOp::LOAD ? Op.Output : Op.Inputs[1]).Size != 4)
        return std::nullopt;
      if (!Stack)
        Stack.emplace(Func, A, BinaryFormat::Unknown);
      const auto At = Stack->offset(Op.Inputs[0]);
      if (!At || *At > -4 || *At < INT32_MIN || *At % 4)
        return std::nullopt;
      return At;
    };
    const auto Slot = Word(*Load);
    if (!Slot)
      return false;
    const auto &Ops = Func.Blocks[Index].Ops;
    auto First = llvm::find_if(
        Ops, [](const MedOp &Op) { return !onlyComputes(Op.Opcode); });
    if (First == Ops.end() || &*First != Load)
      return false;

    auto ExcludesZero = [&](const Fact &F, const MedVar &V) {
      return F.Cond.Opcode == NdOp::INT_EQUAL && F.Value == F.Cond.Negated &&
             F.Cond.Right == Test.Right && F.Cond.Left == operand(V);
    };
    auto OnEdge = [&](size_t From) {
      const auto &B = Func.Blocks[From];
      if (!B.ExceptionalSuccs.empty())
        return false;
      for (const auto &Op : llvm::reverse(B.Ops)) {
        if (onlyComputes(Op.Opcode) || Op.Opcode == NdOp::COND_BR ||
            Op.Opcode == NdOp::BRANCH)
          continue;
        if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE)
          return false;
        const auto At = Word(Op);
        if (!At)
          return false;
        if (At != Slot)
          continue; // Two distinct aligned frame words cannot overlap.
        if (Op.Opcode == NdOp::LOAD) {
          auto Edge = edgeFact(From, Index);
          return Edge && ExcludesZero(*Edge, Op.Output);
        }
        auto It = Facts.find(From);
        return From && It != Facts.end() &&
               llvm::any_of(It->second, [&](const Fact &F) {
                 return ExcludesZero(F, Op.Inputs[1]);
               });
      }
      return false;
    };
    return llvm::all_of(Predecessors[Index], OnEdge);
  }

  /// What the branches above the block at \p Index have found their conditions
  /// to be, the nearest first.
  llvm::SmallVector<const Fact *, 8> knownAt(size_t Index) const {
    llvm::SmallVector<const Fact *, 8> Known;
    for (int Up = static_cast<int>(Index);; Up = Idom[Up]) {
      if (const auto Found = Facts.find(Up); Found != Facts.end())
        for (const Fact &F : Found->second)
          Known.push_back(&F);
      if (Idom[Up] == Up)
        return Known;
    }
  }

  /// The arm the selection \p Op takes where \p Known holds, if that says it.
  const MedVar *takenArm(const MedOp &Op,
                         llvm::ArrayRef<const Fact *> Known) const {
    if (Known.empty() || Op.Opcode != NdOp::SELECT || Op.NumInputs != 3 ||
        Op.Inputs[0].isConst())
      return nullptr;
    const Condition Selects = canonical(Op.Inputs[0]);
    for (const Fact *F : Known)
      if (const std::optional<bool> Same = isPredicate(Selects, F->Cond))
        return &Op.Inputs[F->Value == *Same ? 1 : 2];
    return nullptr;
  }

  /// The operation of the instruction at \p Addr that computes \p V for that
  /// instruction alone.
  const MedOp *computedAt(const MedVar &V, va_t Addr) const {
    const MedOp *Def = V.Kind == MedVar::Temp ? definition(V) : nullptr;
    return Def && Def->Addr == Addr && Def->Output == V &&
                   Def->Output.Size == V.Size && onlyComputes(Def->Opcode)
               ? Def
               : nullptr;
  }

  /// Whether \p V can hold what nothing put there: what a call leaves in a
  /// register it may change, or a register on entry that brings no argument,
  /// itself or through what only merges, chooses or computes.
  bool mayBeUnset(const MedVar &V) {
    indexMerges();
    llvm::SmallVector<MedVar, 8> Open{V};
    llvm::DenseSet<ValueKey> Seen;
    while (!Open.empty()) {
      const MedVar At = Open.pop_back_val();
      if (At.isConst() || !Seen.insert(valueKey(At)).second)
        continue;
      if (Seen.size() > limits::ir::kMaxUnsetValueSteps ||
          Clobbered.contains(valueKey(At)))
        return true;
      if (const PhiNode *Phi = Merges.lookup(valueKey(At)).Phi) {
        if (Phi->ExceptionalEntry)
          return true;
        for (const auto &[Pred, Arg] : Phi->Args)
          Open.push_back(Arg);
        continue;
      }
      const MedOp *Def = definition(At);
      if (!Def || (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
                   Def->Inputs[0] == Def->Output)) {
        const TargetRegInfo &TRI = getTargetRegInfo(At.TheArch);
        if (At.Kind != MedVar::Reg || At.SSAVer ||
            (At.RegOff != TRI.StackPointer &&
             !llvm::is_contained(TRI.IntParamRegs, At.RegOff)))
          return true;
        continue;
      }
      if (Def->Opcode == NdOp::SELECT || onlyComputes(Def->Opcode))
        for (unsigned I = 0; I < Def->NumInputs; ++I)
          Open.push_back(Def->Inputs[I]);
    }
    return false;
  }

  /// The result of \p Def, an operation of a predicated instruction, computed
  /// again before the operation \p At of the block in hand, where \p Known
  /// holds. Where its condition fails, the instruction computes nothing, and
  /// what it would read may hold nothing. The lift computes before it
  /// chooses, on both ways, so a read past the choice needs its own.
  std::optional<MedVar> computeAgain(const MedOp &Def, size_t At,
                                     llvm::ArrayRef<const Fact *> Known) {
    const ValueKey Key{Def.Output.Id, Def.Output.SSAVer};
    if (const auto Found = Again.find(Key); Found != Again.end())
      return Found->second;
    if (Again.size() >= limits::ir::kMaxPredicatedComputations)
      return std::nullopt;
    // Taking the place first bounds the recursion below.
    Again.try_emplace(Key, Def.Output);
    MedOp Copy = Def;
    for (unsigned I = 0; I < Copy.NumInputs; ++I) {
      MedVar &In = Copy.Inputs[I];
      takeArm(In, Copy.Opcode, I, Known, At);
      if (const MedOp *Part = computedAt(In, Def.Addr); Part && mayBeUnset(In))
        if (const auto Value = computeAgain(*Part, At, Known))
          In = *Value;
    }
    Copy.OriginSeq = -1;
    Copy.Output.SSAVer = NextVersion++;
    const MedVar Result = Copy.Output;
    Again[Key] = Result;
    Made.emplace_back(At, std::move(Copy));
    return Result;
  }

  /// Read as operand \p Index of a \p Reader where \p Known holds the arm that
  /// the selection \p In takes there, or what the merge \p In took. A selection
  /// can stand *before* the branch on its condition: `movne r2, #42; strbne r2,
  /// [r3]` skips the store with a branch, and a predicated epilogue updates SP
  /// and then leaves. The selection itself stays, for a join can still observe
  /// its other arm. \p At is the reader's place in the block in hand, where one
  /// can compute for it.
  bool takeArm(MedVar &In, NdOp Reader, unsigned Index,
               llvm::ArrayRef<const Fact *> Known,
               std::optional<size_t> At = std::nullopt) {
    bool Changed = false;
    for (unsigned Depth = 0; Depth < limits::ir::kMaxNestedSelections;
         ++Depth) {
      if (In.isConst())
        break;
      const MedOp *Def = nullptr;
      std::optional<MedVar> Taken;
      if (Selections.contains({In.Id, In.SSAVer})) {
        Def = definition(In);
        if (!Def || Def->Output != In || Def->Output.Size != In.Size)
          break;
        if (const MedVar *Arm = takenArm(*Def, Known))
          Taken = *Arm;
      } else {
        Taken = arrivedValue(In, Known);
      }
      if (!Taken || Taken->Size != In.Size || *Taken == In)
        break;
      // The stack pointer keeps its name.
      if (In.Kind == MedVar::Reg &&
          In.RegOff == getTargetRegInfo(In.TheArch).StackPointer &&
          (Taken->Kind != In.Kind || Taken->RegOff != In.RegOff))
        break;
      MedVar Value = *Taken;
      if (const MedOp *Computes = Def ? computedAt(Value, Def->Addr) : nullptr;
          Computes && mayBeUnset(Value)) {
        const auto Computed =
            At ? computeAgain(*Computes, *At, Known) : std::nullopt;
        if (!Computed)
          break;
        Value = *Computed;
      } else if (Value.isConst()) {
        if (!canPropagateConstantToOperand(Reader, Index))
          break;
        if (Value.Provenance == ConstantAddressProvenance::Unknown &&
            isNumericConstantOperand(Reader, Index))
          Value.Provenance = ConstantAddressProvenance::Scalar;
      }
      In = Value;
      Changed = true;
    }
    return Changed;
  }

  // A branch can test a tag chosen in parallel with a payload:
  //   tag = end ? 2 : match ? 1 : 0;
  //   val = end ? old : match ? next : old;
  // Only tag != 0 *and* tag != 2 justify reading next. Follow the
  // surviving arm, never constrain the condition of a skipped selection.
  void appendTagFacts(size_t At, Fact Guard,
                      llvm::SmallVectorImpl<Fact> &Out) const {
    // A conditional compare may select a flag or a fixed default.
    // Only the outcome opposite to the default proves both tests.
    std::optional<Fact> Other;
    if (Guard.Cond.Opcode == NdOp::NOP && !Guard.Cond.Left.Constant &&
        Guard.Cond.Left.Size == 1) {
      const MedOp *Flag = Defs.lookup(Guard.Cond.Left.Key);
      if (!Flag || Flag->Opcode != NdOp::SELECT || Flag->NumInputs != 3 ||
          Flag->Inputs[0].isConst() || Flag->Output.Size != 1)
        return;
      const bool Set = Guard.Value != Guard.Cond.Negated;
      const bool Yes = Flag->Inputs[2].isConst();
      const auto &Default = Flag->Inputs[Yes ? 2 : 1];
      const auto &Result = Flag->Inputs[Yes ? 1 : 2];
      if (!Default.isConst() || Default.Size != 1 || Result.Size != 1 ||
          Result.isConst() || Default.ConstVal > 1 || Default.ConstVal == Set)
        return;
      Other = Fact{canonical(Result), Set, Guard.From};
      Guard = {canonical(Flag->Inputs[0]), Yes, Guard.From};
    }
    const Condition &Test = Guard.Cond;
    const Operand Tag = Test.Left;
    if (Test.Opcode != NdOp::INT_EQUAL || Tag.Constant ||
        !Test.Right.Constant || Test.Right.Size != Tag.Size || !Tag.Size ||
        Tag.Size > 8)
      return;
    const MedOp *Def = Defs.lookup(Tag.Key);
    uint64_t Bits = 0;
    // A shared marker bit may be set on every tag. Apply it to
    // candidates, not to the comparison (it can alias two tags).
    if (Def && Def->Opcode == NdOp::INT_OR && Def->NumInputs == 2 &&
        Def->Output.Size == Tag.Size && Def->Inputs[0].Size == Tag.Size &&
        Def->Inputs[1].Size == Tag.Size && Def->Inputs[1].isConst()) {
      Bits = Def->Inputs[1].ConstVal;
      Def = definition(source(Def->Inputs[0]));
    }
    if (!Def || Def->Opcode != NdOp::SELECT)
      return;
    const uint64_t Mask = llvm::maskTrailingOnes<uint64_t>(8 * Tag.Size);
    const auto Excluded = [&](const MedVar &V) {
      if (!V.isConst())
        return false;
      const uint64_t Value = (V.ConstVal | Bits) & Mask;
      const auto Contradicts = [&](const Fact &F) {
        const Condition &C = F.Cond;
        return C.Opcode == NdOp::INT_EQUAL && C.Left == Tag &&
               C.Right.Constant && C.Right.Size == Tag.Size &&
               (Value == (C.Right.Value & Mask)) != (F.Value != C.Negated);
      };
      if (Contradicts(Guard) || (Other && Contradicts(*Other)))
        return true;
      // Each single-entry edge contributes one original fact, first
      // in its list. Never depend on the order of derived facts.
      for (int I = NearestFact[At]; I >= 0; I = NearestFact[Idom[I]]) {
        if (I != Guard.From && Contradicts(Facts.find(I)->second.front()))
          return true;
        if (I == Idom[I])
          break;
      }
      return false;
    };
    for (unsigned Depth = 0; Depth < limits::ir::kMaxNestedSelections;
         ++Depth) {
      if (!Def || Def->Opcode != NdOp::SELECT || Def->NumInputs != 3 ||
          Def->Inputs[0].isConst() || Def->Output.Size != Tag.Size ||
          Def->Inputs[1].Size != Tag.Size || Def->Inputs[2].Size != Tag.Size)
        break;
      const MedVar Yes = source(Def->Inputs[1]), No = source(Def->Inputs[2]);
      const bool SkipYes = Excluded(Yes);
      if (SkipYes == Excluded(No))
        break;
      Out.push_back({canonical(Def->Inputs[0]), !SkipYes, Guard.From});
      Def = definition(SkipYes ? No : Yes);
    }
  }

  /// Replace each selection that a branch above it decides by the arm it
  /// takes, and each read of one below such a branch.
  bool run() {
    if (!buildDominators())
      return false;
    collectFacts();
    if (Facts.empty())
      return false;
    for (auto &[At, Here] : Facts) {
      const Fact Edge = Here.front();
      appendTagFacts(At, Edge, Here);
    }
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::SELECT && Op.Output.Size)
          Selections.insert({Op.Output.Id, Op.Output.SSAVer});
    NextVersion = lowtomed_detail::nextDefinitionVersion(Func);
    std::vector<std::pair<size_t, NewOps>> Additions;
    bool Changed = false;
    for (size_t Index = 0; Index < Func.Blocks.size(); ++Index) {
      if (Order[Index] < 0)
        continue;
      MedBlock &Block = Func.Blocks[Index];
      // A PHI reads each of its arms at the end of the block it comes from,
      // under the branch that ends that.
      for (PhiNode &Phi : Block.Phis)
        for (auto &[Pred, Arg] : Phi.Args) {
          if (Arg.isConst() || !Selections.contains({Arg.Id, Arg.SSAVer}))
            continue;
          const auto From = IndexOfId.find(Pred);
          if (From == IndexOfId.end() || Order[From->second] < 0)
            continue;
          const std::optional<Fact> Edge = edgeFact(From->second, Index);
          llvm::SmallVector<const Fact *, 8> Known = knownAt(From->second);
          if (Edge)
            Known.insert(Known.begin(), &*Edge);
          Changed |= takeArm(Arg, NdOp::COPY, 0, Known);
        }
      auto Known = knownAt(Index);
      if (Known.empty() && Predecessors[Index].size() < 2)
        continue;
      Again.clear();
      for (size_t At = 0; At < Block.Ops.size(); ++At) {
        MedOp &Op = Block.Ops[At];
        for (unsigned I = 0; I < Op.NumInputs; ++I) {
          MedVar &In = Op.Inputs[I];
          // A conditional move can replace the last branch. Its guard
          // holds for that one operand only, not for other users.
          if (I && Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
              !Op.Inputs[0].isConst() && !In.isConst() &&
              Selections.contains(valueKey(In))) {
            llvm::SmallVector<Fact, 2> Local;
            appendTagFacts(Index, {canonical(Op.Inputs[0]), I == 1}, Local);
            if (!Local.empty()) {
              for (const Fact &F : Local)
                Known.push_back(&F);
              Changed |= takeArm(In, Op.Opcode, I, Known);
              Known.resize(Known.size() - Local.size());
              continue;
            }
          }
          Changed |= takeArm(In, Op.Opcode, I, Known, At);
        }
        const MedVar *Taken = takenArm(Op, Known);
        // In an x86 loop, a nonzero word every edge into this block leaves in
        // the frame decides a test too.
        if (!Taken && Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
            !Op.Inputs[0].isConst() &&
            (Op.Output.TheArch == Arch::X86 ||
             Op.Output.TheArch == Arch::X64) &&
            Op.Output.Kind == MedVar::Reg && Op.Output.Size == 4)
          if (const Condition Selects = canonical(Op.Inputs[0]);
              nonzeroFrameWord(Index, Selects, Op.Output.TheArch))
            Taken = &Op.Inputs[Selects.Negated ? 1 : 2];
        if (Taken) {
          Op.Opcode = NdOp::COPY;
          Op.Inputs[0] = *Taken;
          Op.NumInputs = 1;
          Changed = true;
        }
      }
      if (!Made.empty())
        Additions.emplace_back(Index, std::exchange(Made, {}));
    }
    // Defs points into the blocks, so they grow only now.
    for (auto &[Index, New] : Additions)
      insert(Func.Blocks[Index].Ops, std::move(New));
    if (!Additions.empty())
      indexDefinitions();
    return Changed;
  }

  /// Replace each read of a value \p Wanted names that a selection made by
  /// the arm it took, where the branches above the read decide the test. A
  /// PHI reads its arm on the edge.
  bool readDecided(llvm::function_ref<bool(const MedVar &)> Wanted) {
    if (!buildDominators())
      return false;
    collectFacts();
    bool Changed = false;
    const auto Read = [&](MedVar &In, llvm::ArrayRef<const Fact *> Known) {
      while (Wanted(In)) {
        const MedOp *Def = definition(In);
        const MedVar *Taken = Def ? takenArm(*Def, Known) : nullptr;
        if (!Taken)
          return;
        In = *Taken;
        Changed = true;
      }
    };
    for (size_t Index = 0; Index < Func.Blocks.size(); ++Index) {
      if (Order[Index] < 0)
        continue;
      MedBlock &Block = Func.Blocks[Index];
      for (PhiNode &Phi : Block.Phis)
        for (auto &[Pred, Arm] : Phi.Args) {
          const auto From = IndexOfId.find(Pred);
          if (!Wanted(Arm) || From == IndexOfId.end() ||
              Order[From->second] < 0)
            continue;
          llvm::SmallVector<const Fact *, 8> Known = knownAt(From->second);
          const std::optional<Fact> Edge = edgeFact(From->second, Index);
          if (Edge)
            Known.push_back(&*Edge);
          Read(Arm, Known);
        }
      const llvm::SmallVector<const Fact *, 8> Known = knownAt(Index);
      if (Known.empty())
        continue;
      for (MedOp &Op : Block.Ops)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          Read(Op.Inputs[I], Known);
    }
    return Changed;
  }

private:
  /// New operations of a block, each with the place of the one it precedes,
  /// in order.
  using NewOps = std::vector<std::pair<size_t, MedOp>>;

  static void insert(std::vector<MedOp> &Ops, NewOps New) {
    std::vector<MedOp> Joined;
    Joined.reserve(Ops.size() + New.size());
    auto Next = New.begin();
    for (size_t At = 0; At < Ops.size(); ++At) {
      for (; Next != New.end() && Next->first == At; ++Next)
        Joined.push_back(std::move(Next->second));
      Joined.push_back(std::move(Ops[At]));
    }
    Ops = std::move(Joined);
  }

  void indexDefinitions() {
    Defs.clear();
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Size && Op.Output.Kind != MedVar::Const)
          Defs.try_emplace({Op.Output.Id, Op.Output.SSAVer}, &Op);
  }

  MedFunc &Func;
  std::optional<EntryStackOffsetProof> Stack;
  size_t EntrySeeds = 0;
  llvm::DenseMap<ValueKey, const MedOp *> Defs;
  llvm::DenseMap<int, size_t> IndexOfId;
  /// Each block's reverse post-order number from the entry, -1 where no
  /// path from the entry reaches it.
  std::vector<int> Order;
  /// Each reached block's immediate dominator, by index.
  std::vector<int> Idom;
  llvm::DenseMap<int, llvm::SmallVector<Fact, 2>> Facts;
  /// The nearest block at or above each reached one in the dominator tree that
  /// has facts, -1 where none does (collectFacts).
  std::vector<int> NearestFact;
  /// The values that selections define (run).
  llvm::DenseSet<ValueKey> Selections;
  /// What run() computes again in the block in hand, by the value it had, and
  /// the operations that do.
  llvm::DenseMap<ValueKey, MedVar> Again;
  NewOps Made;
  int NextVersion = 0;
  /// A merge at the start of the block at Join.
  struct Merge {
    const PhiNode *Phi = nullptr;
    size_t Join = 0;
  };
  /// The merges that define values, and what calls may leave in registers, by
  /// definition and by call site and register (indexMerges).
  bool MergesIndexed = false;
  llvm::DenseMap<ValueKey, Merge> Merges;
  llvm::DenseSet<ValueKey> Clobbered;
  llvm::DenseSet<std::pair<uint32_t, uint64_t>> ClobberedAt;
  /// The block that defines each value, -1 where that is not one
  /// (indexDefiningBlocks).
  bool BlocksIndexed = false;
  llvm::DenseMap<ValueKey, int> DefinedIn;
  /// Which way in brought which facts, for the blocks asked for (waysInto).
  struct WayIn {
    int Pred = 0;
    llvm::SmallVector<Fact, 2> Found;
  };
  llvm::DenseMap<size_t, std::unique_ptr<std::vector<WayIn>>> WaysIn;
  /// Where a value is read: by an operation of the block at At, or by the arm
  /// Arm of Phi, a merge at the start of the block at Join, on the way there
  /// from the end of the block at At. At is -1 where the place is not known.
  struct Reader {
    int At = -1;
    const PhiNode *Phi = nullptr;
    unsigned Arm = 0;
    size_t Join = 0;
  };
  llvm::DenseMap<Definition, llvm::SmallVector<Reader, 2>> Readers;
  /// The calls whose arguments a record of the function lists, by their block's
  /// id and their place in it.
  llvm::DenseSet<std::pair<int, int>> Recorded;
  /// Whether the function has a call whose arguments are not known, and the
  /// blocks from which control reaches code that may read any register, or
  /// that hold such code (indexReaders).
  bool UnboundCalls = false;
  llvm::DenseSet<size_t> BeforeOpaqueRead;
  /// The merges of a block that a way into it brings a constant, each with
  /// the test for that constant, by the predecessor's id and the block's index
  /// (constantsFrom).
  using MergedConstant = std::pair<const PhiNode *, Condition>;
  llvm::DenseMap<std::pair<int, size_t>,
                 std::unique_ptr<std::vector<MergedConstant>>>
      Constants;
  /// What unseen has found of the arms it passed: Seen, Unseen, or the number
  /// of the last walk that met one and ended before it was known.
  enum : unsigned { Seen, Unseen, NoWalk };
  llvm::DenseMap<std::pair<const PhiNode *, unsigned>, unsigned> Arms;
  unsigned LastWalk = NoWalk;
  /// Where the register of a merge may be read without being named
  /// (unnamedReads).
  llvm::DenseMap<const PhiNode *, std::optional<llvm::SmallVector<size_t, 4>>>
      Unnamed;
  /// The blocks that read each value (indexReads).
  llvm::DenseMap<Definition, llvm::SmallVector<size_t, 2>> ReadsIn;
  std::vector<llvm::SmallVector<size_t, 4>> Predecessors;
  mutable llvm::DenseMap<Definition,
                         std::optional<llvm::SmallVector<size_t, 2>>>
      LiveIn;
  /// Whether the dominators were built, once they were asked for.
  std::optional<bool> Dominators;

  const MedOp *definition(const MedVar &V) const {
    if (V.isConst())
      return nullptr;
    const auto Found = Defs.find({V.Id, V.SSAVer});
    return Found == Defs.end() ? nullptr : Found->second;
  }

  /// The constant \p V holds: itself, or a copy of one.
  std::optional<uint64_t> constantOf(const MedVar &V) const {
    if (V.isConst())
      return V.ConstVal;
    const MedOp *Def = definition(V);
    if (Def && Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
        Def->Inputs[0].isConst() && Def->Inputs[0].Size == V.Size)
      return Def->Inputs[0].ConstVal;
    return std::nullopt;
  }

  /// Index the merges and what calls may leave in registers.
  void indexMerges() {
    if (std::exchange(MergesIndexed, true))
      return;
    for (size_t I = 0; I < Func.Blocks.size(); ++I)
      for (const PhiNode &Phi : Func.Blocks[I].Phis)
        Merges.try_emplace(valueKey(Phi.Output), Merge{&Phi, I});
    for (const MedCallClobber &Clobber : Func.CallClobbers) {
      Clobbered.insert(valueKey(Clobber.Value));
      if (Clobber.Value.Kind == MedVar::Reg)
        ClobberedAt.insert({Clobber.CallSiteId, Clobber.Value.RegOff});
    }
  }

  /// Index which block defines each value.
  void indexDefiningBlocks() {
    if (std::exchange(BlocksIndexed, true))
      return;
    const auto Note = [&](const MedVar &V, int At) {
      if (V.isConst() || !V.Size)
        return;
      const auto [Found, New] = DefinedIn.try_emplace(valueKey(V), At);
      if (!New && Found->second != At)
        Found->second = -1;
    };
    llvm::DenseMap<uint32_t, int> CallSites;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      const int At = static_cast<int>(I);
      for (const PhiNode &Phi : Func.Blocks[I].Phis)
        Note(Phi.Output, At);
      for (const MedOp &Op : Func.Blocks[I].Ops) {
        Note(Op.Output, At);
        for (const MedVar &Output : Op.IntrinsicOutputs)
          Note(Output, At);
        if (Op.CallSiteId)
          CallSites.try_emplace(Op.CallSiteId, At);
      }
    }
    for (const MedCallClobber &Clobber : Func.CallClobbers) {
      const auto Site = CallSites.find(Clobber.CallSiteId);
      Note(Clobber.Value, Site == CallSites.end() ? -1 : Site->second);
    }
  }

  /// Index where each value is read.
  void indexReaders() {
    const auto Note = [&](const MedVar &V, const Reader &By) {
      if (!V.isConst())
        Readers[definitionKey(V)].push_back(By);
    };
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      const MedBlock &Block = Func.Blocks[I];
      for (const PhiNode &Phi : Block.Phis) {
        for (unsigned Arm = 0; Arm < Phi.Args.size(); ++Arm) {
          const auto From = IndexOfId.find(Phi.Args[Arm].first);
          Note(Phi.Args[Arm].second,
               {From == IndexOfId.end() ? -1 : static_cast<int>(From->second),
                &Phi, Arm, I});
        }
        if (Phi.ExceptionalEntry)
          Note(*Phi.ExceptionalEntry, {});
      }
      for (const MedOp &Op : Block.Ops)
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          Note(Op.Inputs[K], {static_cast<int>(I)});
    }
    for (const MedCallClobber &Clobber : Func.CallClobbers)
      if (Clobber.PreservedPrefixSize)
        Note(Clobber.PreservedInput, {});
    // Call recovery lists what a call takes beside its operands.
    for (const MedCallInfo &Call : Func.CallInfos) {
      const auto At = IndexOfId.find(Call.BlockId);
      const int Block =
          At == IndexOfId.end() ? -1 : static_cast<int>(At->second);
      for (const MedVar &Arg : Call.Args)
        Note(Arg, {Block});
      // What a callee nothing describes takes through a pointer is only a
      // guess there: a register that brings what an earlier call left ends it.
      if (!Call.IsIndirect || Call.ArgumentsFromPrototype)
        Recorded.insert({Call.BlockId, Call.OpIdx});
    }
    llvm::SmallVector<size_t, 8> Open;
    for (size_t At = 0; At < Func.Blocks.size(); ++At) {
      const MedBlock &Block = Func.Blocks[At];
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const NdOp Opcode = Block.Ops[I].Opcode;
        if (Opcode == NdOp::CALL || Opcode == NdOp::INDIR_CALL)
          UnboundCalls |= !hasBoundArguments(Block, I);
        else if (readsAnyRegister(Block, Opcode) &&
                 BeforeOpaqueRead.insert(At).second)
          Open.push_back(At);
      }
    }
    while (!Open.empty()) {
      const MedBlock &Block = Func.Blocks[Open.pop_back_val()];
      const auto Enter = [&](int Id) {
        if (const auto From = IndexOfId.find(Id);
            From != IndexOfId.end() &&
            BeforeOpaqueRead.insert(From->second).second)
          Open.push_back(From->second);
      };
      for (int Id : Block.Preds)
        Enter(Id);
      for (const ExceptionalEdge &Edge : Block.ExceptionalPreds)
        Enter(Edge.BlockId);
    }
  }

  /// Whether an operation \p Opcode of \p Block may read a register that it
  /// does not name, whichever that is: an intrinsic, or a branch out of the
  /// function to code that this knows nothing of.
  static bool readsAnyRegister(const MedBlock &Block, NdOp Opcode) {
    switch (Opcode) {
    case NdOp::INTRINSIC:
      return true;
    case NdOp::BRANCH:
    case NdOp::INDIR_BR:
      return Block.Succs.empty();
    case NdOp::COND_BR:
      return Block.Succs.size() < 2;
    default:
      return false;
    }
  }

  /// Whether \p V still is what it was when the block at \p Join was entered,
  /// wherever that block dominates: it is defined above it. What a loop
  /// defines in the block or below may be new by then.
  bool definedAbove(const ValueKey &V, size_t Join) {
    indexDefiningBlocks();
    const auto Found = DefinedIn.find(V);
    if (Found == DefinedIn.end())
      return V.second == 0;
    const int At = Found->second, Below = static_cast<int>(Join);
    return At >= 0 && Order[At] >= 0 && At != Below && dominates(At, Below);
  }

  /// Whether \p Cond says of the block at \p Join, wherever that dominates,
  /// what it said when the block was entered: what it tests is defined above.
  /// Each predicated ARM instruction works its predicate out from the flags.
  bool settledAbove(const Condition &Cond, size_t Join) {
    const auto Above = [&](const Operand &V) {
      return V.Constant || definedAbove(V.Key, Join);
    };
    if (Cond.Opcode != NdOp::NOP)
      return Above(Cond.Left) && Above(Cond.Right);
    if (Above(Cond.Left))
      return true;
    const MedOp *Def = Defs.lookup(Cond.Left.Key);
    return Def && Def->NumInputs == 2 &&
           (Def->Opcode == NdOp::BOOL_AND || Def->Opcode == NdOp::BOOL_OR) &&
           llvm::all_of(llvm::ArrayRef<MedVar>(Def->Inputs.data(), 2),
                        [&](const MedVar &In) {
                          const Condition Part = canonical(In);
                          return Above(Part.Left) &&
                                 (Part.Opcode == NdOp::NOP ||
                                  Above(Part.Right));
                        });
  }

  /// What the branches since its immediate dominator have found on each way
  /// into the block at \p Join.
  const std::vector<WayIn> &waysInto(size_t Join) {
    std::unique_ptr<std::vector<WayIn>> &Ways = WaysIn[Join];
    if (Ways)
      return *Ways;
    Ways = std::make_unique<std::vector<WayIn>>();
    for (size_t From : Predecessors[Join]) {
      WayIn Way;
      Way.Pred = Func.Blocks[From].Id;
      if (const std::optional<Fact> Edge = edgeFact(From, Join))
        Way.Found.push_back(*Edge);
      for (int Up = static_cast<int>(From); Up != Idom[Join]; Up = Idom[Up]) {
        if (const auto Found = Facts.find(Up); Found != Facts.end())
          llvm::append_range(Way.Found, Found->second);
        if (Idom[Up] == Up)
          break;
      }
      if (!Way.Found.empty())
        Ways->push_back(std::move(Way));
    }
    return *Ways;
  }

  /// Whether the block at \p Join cannot have been entered from the block
  /// \p Pred where \p Known, a fact found since, holds: a branch on that way
  /// found the opposite, of values that are still the same.
  bool rulesOut(const Fact &Known, int Pred, size_t Join) {
    const std::vector<WayIn> &Ways = waysInto(Join);
    const auto Way =
        llvm::find_if(Ways, [&](const WayIn &W) { return W.Pred == Pred; });
    return Way != Ways.end() &&
           llvm::any_of(Way->Found,
                        [&](const Fact &F) {
                          const auto Same = isPredicate(F.Cond, Known.Cond);
                          return Same && F.Value != (Known.Value == *Same);
                        }) &&
           settledAbove(Known.Cond, Join);
  }

  /// Whether a return can hand back what the register of \p V holds. A RETURN
  /// does not name the registers of the result.
  bool holdsResult(const MedVar &V) const {
    if (Func.ReturnsNoValue)
      return false;
    const TargetRegInfo &TRI = getTargetRegInfo(V.TheArch);
    return V.RegOff == TRI.IntReturnReg ||
           (TRI.IntReturnReg2 && V.RegOff == TRI.IntReturnReg2) ||
           llvm::is_contained(TRI.IntReturnRegs, V.RegOff) ||
           llvm::any_of(Func.MultiReturn,
                        [&](const MedReturnReg &Field) {
                          return Field.RegOff == V.RegOff;
                        }) ||
           (mayReturnFloating(Func) &&
            (TRI.isReturnReg(V.RegOff) || TRI.isX87ReturnReg(V.RegOff) ||
             llvm::is_contained(TRI.FPReturnRegs, V.RegOff)));
  }

  /// The blocks where an operation may read \p V, a merge at the start of the
  /// block at \p Join, without naming it, or nothing where the ways on are too
  /// many to follow.  A return hands back the registers of the result, a call
  /// whose arguments are not bound to it takes those the convention passes
  /// them in, and so may the code that a branch out of the function enters.
  std::optional<llvm::SmallVector<size_t, 4>> findUnnamedReads(const MedVar &V,
                                                               size_t Join) {
    llvm::SmallVector<size_t, 4> Reads;
    if (V.Kind != MedVar::Reg)
      return Reads;
    indexMerges();
    const bool Result = holdsResult(V);
    const TargetRegInfo &TRI = getTargetRegInfo(V.TheArch);
    const bool Argument = llvm::is_contained(TRI.IntParamRegs, V.RegOff) ||
                          llvm::is_contained(TRI.FPParamRegs, V.RegOff);
    if (!Result && !(Argument && UnboundCalls) &&
        !BeforeOpaqueRead.contains(Join))
      return Reads;
    const auto Replaces = [&](const MedVar &Output) {
      return Output.Kind == MedVar::Reg && Output.RegOff == V.RegOff &&
             Output.Size >= V.Size;
    };
    llvm::SmallVector<size_t, 8> Open{Join};
    llvm::DenseSet<size_t> Seen{Join};
    while (!Open.empty()) {
      const size_t At = Open.pop_back_val();
      const MedBlock &Block = Func.Blocks[At];
      bool Read = false, Replaced = false;
      for (size_t I = 0; I < Block.Ops.size() && !Replaced; ++I) {
        const MedOp &Op = Block.Ops[I];
        Replaced =
            Replaces(Op.Output) ||
            llvm::any_of(Op.IntrinsicOutputs, Replaces) ||
            (Op.CallSiteId && ClobberedAt.contains({Op.CallSiteId, V.RegOff}));
        if (Op.Opcode == NdOp::RETURN) {
          Read |= Result;
          Replaced = true;
        } else if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          Read |= Argument && !hasBoundArguments(Block, I);
        } else {
          Read |= readsAnyRegister(Block, Op.Opcode);
        }
      }
      if (Read)
        Reads.push_back(At);
      if (Replaced)
        continue;
      const auto Enter = [&](int Id) {
        const auto Next = IndexOfId.find(Id);
        // The arm of a merge reads the value where it says so.
        if (Next == IndexOfId.end() ||
            llvm::any_of(
                Func.Blocks[Next->second].Phis,
                [&](const PhiNode &Phi) { return Replaces(Phi.Output); }))
          return;
        if (Seen.insert(Next->second).second)
          Open.push_back(Next->second);
      };
      for (int Id : Block.Succs)
        Enter(Id);
      for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
        Enter(Edge.BlockId);
      if (Seen.size() > limits::ir::kUnobservedArmWalkBlocks)
        return std::nullopt;
    }
    return Reads;
  }

  /// The same for the merge \p Phi, found once.
  const std::optional<llvm::SmallVector<size_t, 4>> &
  unnamedReads(const PhiNode &Phi, size_t Join) {
    const auto [Found, New] = Unnamed.try_emplace(&Phi);
    if (New)
      Found->second = findUnnamedReads(Phi.Output, Join);
    return Found->second;
  }

  /// Whether the values that the call at \p Index of \p Block takes are known:
  /// its operands name them, or the function's call records settle them.
  bool hasBoundArguments(const MedBlock &Block, size_t Index) const {
    const MedOp &Call = Block.Ops[Index];
    return Call.IntegerCallSignature || Call.ScalarCallSignature ||
           Call.ExactArguments ||
           (Call.CalleeRegisterArgs >= 0 && Call.CalleeVectorArgs >= 0) ||
           Recorded.contains({Block.Id, static_cast<int>(Index)});
  }

  /// The merges at the start of the block at \p Join that are a constant
  /// where the block \p Pred brings them, each with the test for that
  /// constant.
  llvm::ArrayRef<MergedConstant> constantsFrom(int Pred, size_t Join) {
    std::unique_ptr<std::vector<MergedConstant>> &Known =
        Constants[{Pred, Join}];
    if (Known)
      return *Known;
    Known = std::make_unique<std::vector<MergedConstant>>();
    for (const PhiNode &Phi : Func.Blocks[Join].Phis) {
      if (Phi.Output.isConst())
        continue;
      const auto Arm = llvm::find_if(
          Phi.Args, [&](const auto &A) { return A.first == Pred; });
      const std::optional<uint64_t> C =
          Arm == Phi.Args.end() ? std::nullopt : constantOf(Arm->second);
      if (!C)
        continue;
      Condition Test;
      Test.Opcode = NdOp::INT_EQUAL;
      Test.Left = operand(Phi.Output);
      Test.Right.Constant = true;
      Test.Right.Value = *C;
      Test.Right.Size = Phi.Output.Size;
      if (Test.Right < Test.Left)
        std::swap(Test.Left, Test.Right);
      Known->push_back({&Phi, Test});
    }
    return *Known;
  }

  /// Whether nothing sees what the arm \p Arm of \p Phi, a merge at the start
  /// of the block at \p Join, brings: each read of the merge is another
  /// merge's arm that nothing sees, or stands where a branch has ruled out
  /// that the block was entered that way.  Such a branch finds the opposite of
  /// what one on that way did (`ldreq r2, [r2]; streq r2, [r3]`), or that
  /// another merge of the block is not the constant C it is on that edge:
  /// `xor ebx, ebx` on one way and `mov rbx, rsi; mov r12, rdx` on the other,
  /// then `test rbx, rbx; je; call [r12]`, reads R12 only where it came from
  /// RDX (a Rust `Option` of a boxed trait object, whose data pointer is null
  /// where its vtable is unset).
  bool unseen(const PhiNode &Phi, unsigned Arm, size_t Join) {
    const unsigned Walk = ++LastWalk;
    // Whether this walk has to follow an arm, and what is known of it: an
    // earlier walk may have settled it, or this one met it already.
    const auto Meets = [&](const PhiNode *Merge, unsigned Way) {
      unsigned &Known = Arms.try_emplace({Merge, Way}, NoWalk).first->second;
      const bool Follow = Known >= NoWalk && Known != Walk;
      if (Follow)
        Known = Walk;
      return std::pair(Follow, Known);
    };
    if (const auto [Follow, Known] = Meets(&Phi, Arm); !Follow)
      return Known == Unseen;
    // The arms met, each with the one whose merge it reads.
    struct Step {
      Reader By;
      int From = -1;
    };
    llvm::SmallVector<Step, 8> Steps{{{-1, &Phi, Arm, Join}, -1}};
    const auto Sees = [&](int At) {
      for (; At >= 0; At = Steps[At].From)
        Arms[{Steps[At].By.Phi, Steps[At].By.Arm}] = Seen;
      return false;
    };
    for (int At = 0; At < static_cast<int>(Steps.size()); ++At) {
      if (Steps.size() > limits::ir::kUnobservedArmWalkBlocks)
        return Sees(0);
      const Reader By = Steps[At].By;
      const int Pred = By.Phi->Args[By.Arm].first;
      const auto Excludes = [&](const Fact &Known) {
        return llvm::any_of(constantsFrom(Pred, By.Join),
                            [&](const auto &Partner) {
                              return Partner.first != By.Phi &&
                                     Partner.second.sameTest(Known.Cond) &&
                                     Known.Value == Known.Cond.Negated;
                            }) ||
               rulesOut(Known, Pred, By.Join);
      };
      if (const auto Found = Readers.find(definitionKey(By.Phi->Output));
          Found != Readers.end())
        for (const Reader &Next : Found->second) {
          if (Next.At < 0 || Order[Next.At] < 0)
            return Sees(At);
          if (foundSince(Next, By.Join, Excludes))
            continue;
          if (!Next.Phi)
            return Sees(At);
          const auto [Follow, Known] = Meets(Next.Phi, Next.Arm);
          if (Follow)
            Steps.push_back({Next, At});
          else if (Known == Seen)
            return Sees(At);
        }
      const auto &Places = unnamedReads(*By.Phi, By.Join);
      if (!Places || llvm::any_of(*Places, [&](size_t Place) {
            return !dominates(static_cast<int>(By.Join),
                              static_cast<int>(Place)) ||
                   !foundSince({static_cast<int>(Place)}, By.Join, Excludes);
          }))
        return Sees(At);
    }
    for (const Step &Met : Steps)
      Arms[{Met.By.Phi, Met.By.Arm}] = Unseen;
    return true;
  }

  /// Whether \p Says holds of a fact that a branch since the block at
  /// \p Join, which dominates it, has found for \p By.
  bool foundSince(const Reader &By, size_t Join,
                  llvm::function_ref<bool(const Fact &)> Says) {
    if (By.Phi)
      if (const std::optional<Fact> Edge = edgeFact(By.At, By.Join);
          Edge && Says(*Edge))
        return true;
    // Blocks that Join dominates come behind it.
    for (int Up = NearestFact[By.At]; Up >= 0 && Order[Up] > Order[Join];
         Up = NearestFact[Idom[Up]])
      if (llvm::any_of(Facts.find(Up)->second, Says))
        return true;
    return false;
  }

  /// What the merge \p In took where \p Known holds, the nearest fact first:
  /// what one way into its block brings, where the branches since rule out
  /// every way that brings another.  A read there can name a constant, and a
  /// value defined above the block, which it does where the merge may be
  /// unset: `ldrlt r3, [pc, #64]; addlt r3, pc, r3` adds the word it loaded.
  std::optional<MedVar> arrivedValue(const MedVar &In,
                                     llvm::ArrayRef<const Fact *> Known) {
    if (Known.empty())
      return std::nullopt;
    indexMerges();
    const Merge Merged = Merges.lookup(valueKey(In));
    if (!Merged.Phi || Merged.Phi->Output != In ||
        Merged.Phi->ExceptionalEntry ||
        !Func.Blocks[Merged.Join].ExceptionalPreds.empty())
      return std::nullopt;
    const auto Since = Known.take_while([&](const Fact *F) {
      return F->From < 0 || Order[F->From] > Order[Merged.Join];
    });
    if (Since.empty() || waysInto(Merged.Join).empty())
      return std::nullopt;
    const MedVar *Only = nullptr;
    for (const auto &[Pred, Arg] : Merged.Phi->Args) {
      if (llvm::any_of(Since, [&, From = Pred](const Fact *F) {
            return rulesOut(*F, From, Merged.Join);
          }))
        continue;
      if (Only && *Only != Arg)
        return std::nullopt;
      Only = &Arg;
    }
    if (!Only || Only->Size != In.Size)
      return std::nullopt;
    if (const MedVar *Constant = constantBehind(*Only))
      return *Constant;
    if (!definedAbove(valueKey(*Only), Merged.Join) || !mayBeUnset(In))
      return std::nullopt;
    return *Only;
  }

  /// The constant \p V holds, past the copies it went through.
  const MedVar *constantBehind(const MedVar &V) const {
    const MedVar *At = &V;
    for (unsigned Depth = 0; Depth < 8 && !At->isConst(); ++Depth) {
      const MedOp *Def = definition(*At);
      if (!Def || Def->Opcode != NdOp::COPY || Def->NumInputs != 1 ||
          Def->Output.Size != At->Size || Def->Inputs[0].Size != At->Size)
        return nullptr;
      At = &Def->Inputs[0];
    }
    return At->isConst() ? At : nullptr;
  }

  /// Whether the block at \p A dominates the block at \p B.
  bool dominates(int A, int B) const {
    for (int Up = B;; Up = Idom[Up]) {
      if (Up == A)
        return true;
      if (Idom[Up] == Up)
        return false;
    }
  }

  /// Whether \p V, past its copies, is an OR with a constant that sets one
  /// of \p V's bits.
  bool setsABit(MedVar V) const {
    for (unsigned Depth = 0; Depth < 8; ++Depth) {
      const MedOp *Def = definition(V);
      if (!Def || Def->NumInputs < 1 || Def->Output.Size != V.Size)
        return false;
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          Def->Inputs[0].Size == V.Size) {
        V = Def->Inputs[0];
        continue;
      }
      if (Def->Opcode != NdOp::INT_OR || Def->NumInputs != 2 || !V.Size)
        return false;
      const uint64_t Mask =
          V.Size >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * V.Size)) - 1;
      return llvm::any_of(llvm::ArrayRef<MedVar>(Def->Inputs.data(), 2),
                          [&](const MedVar &In) {
                            return In.isConst() && (In.ConstVal & Mask);
                          });
    }
    return false;
  }

  /// \p V past the copies and the idempotent operations that only pass it
  /// on (`test rdx, rdx` compares `rdx & rdx`).
  MedVar source(MedVar V) const {
    for (unsigned Depth = 0; Depth < 8 && !V.isConst(); ++Depth) {
      const MedOp *Def = definition(V);
      if (!Def)
        break;
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          Def->Inputs[0].Size == V.Size) {
        V = Def->Inputs[0];
        continue;
      }
      // The branch can compare x directly where the flag producer
      // tested x - 0. Only a same-width identity preserves the test.
      if (Def->Opcode == NdOp::INT_SUB && Def->NumInputs == 2 &&
          Def->Inputs[1].isConst() && Def->Inputs[1].ConstVal == 0 &&
          Def->Inputs[0].Size == V.Size && Def->Inputs[1].Size == V.Size &&
          Def->Output.Size == V.Size) {
        V = Def->Inputs[0];
        continue;
      }
      if ((Def->Opcode == NdOp::INT_AND || Def->Opcode == NdOp::INT_OR) &&
          Def->NumInputs == 2 && !Def->Inputs[0].isConst() &&
          Def->Inputs[0] == Def->Inputs[1] && Def->Inputs[0].Size == V.Size) {
        V = Def->Inputs[0];
        continue;
      }
      // `sub eax, esi` writes all of RAX, and each flag reads EAX of it.
      if (Def->Opcode == NdOp::SUBBYTES && Def->NumInputs == 2 &&
          Def->Inputs[1].isConst() && Def->Inputs[1].ConstVal == 0)
        if (const MedOp *Wide = definition(Def->Inputs[0]);
            Wide && Wide->NumInputs == 1 &&
            (Wide->Opcode == NdOp::INT_ZEXT ||
             Wide->Opcode == NdOp::INT_SEXT) &&
            Wide->Output.Size == Def->Inputs[0].Size &&
            Wide->Inputs[0].Size == V.Size) {
          V = Wide->Inputs[0];
          continue;
        }
      break;
    }
    return V;
  }

  Operand operand(const MedVar &Of) const {
    const MedVar V = source(Of);
    Operand Result;
    Result.Size = V.Size;
    if (V.isConst()) {
      Result.Constant = true;
      Result.Value = V.ConstVal;
    } else {
      Result.Key = valueKey(V);
    }
    return Result;
  }

  Condition canonical(MedVar V) const {
    Condition Result;
    for (unsigned Depth = 0; Depth < 8; ++Depth) {
      const MedOp *Def = definition(V);
      if (!Def || Def->NumInputs < 1)
        break;
      if (Def->Opcode == NdOp::BOOL_NOT && Def->NumInputs == 1) {
        Result.Negated = !Result.Negated;
        V = Def->Inputs[0];
        continue;
      }
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          Def->Inputs[0].Size == V.Size && !Def->Inputs[0].isConst()) {
        V = Def->Inputs[0];
        continue;
      }
      break;
    }
    const MedOp *Def = definition(V);
    switch (Def ? Def->Opcode : NdOp::NOP) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_SLESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESSEQUAL:
      if (Def->NumInputs == 2) {
        Result.Opcode = Def->Opcode;
        MedVar Left = source(Def->Inputs[0]);
        MedVar Right = source(Def->Inputs[1]);
        // The zero flag of a comparison: a - b is zero where a equals b.
        if ((Def->Opcode == NdOp::INT_EQUAL ||
             Def->Opcode == NdOp::INT_NOTEQUAL) &&
            Right.isConst() && Right.ConstVal == 0)
          if (const MedOp *Made = definition(Left);
              Made && Made->Opcode == NdOp::INT_SUB && Made->NumInputs == 2 &&
              Made->Output.Size == Left.Size &&
              Made->Inputs[0].Size == Left.Size &&
              Made->Inputs[1].Size == Left.Size) {
            Left = Made->Inputs[0];
            Right = Made->Inputs[1];
          }
        Result.Left = operand(Left);
        Result.Right = operand(Right);
        // Equality is one test whichever way round, and inequality its
        // negation; a <= b is the negation of b < a.
        const auto Negate = [&Result](NdOp Opcode) {
          Result.Opcode = Opcode;
          Result.Negated = !Result.Negated;
        };
        if (Result.Opcode == NdOp::INT_NOTEQUAL) {
          Negate(NdOp::INT_EQUAL);
        } else if (Result.Opcode == NdOp::INT_LESSEQUAL ||
                   Result.Opcode == NdOp::INT_SLESSEQUAL) {
          Negate(Result.Opcode == NdOp::INT_LESSEQUAL ? NdOp::INT_LESS
                                                      : NdOp::INT_SLESS);
          std::swap(Result.Left, Result.Right);
        }
        if (Result.Opcode == NdOp::INT_EQUAL && Result.Right < Result.Left)
          std::swap(Result.Left, Result.Right);
        return Result;
      }
      break;
    default:
      break;
    }
    Result.Left = operand(V);
    return Result;
  }

  /// Whether \p Op reads registers its inputs do not name: a call or a
  /// return reads what the ABI later gives it, a branch leaves the block.
  static bool readsUnnamedState(const MedOp &Op) {
    switch (Op.Opcode) {
    case NdOp::BRANCH:
    case NdOp::COND_BR:
    case NdOp::INDIR_BR:
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
    case NdOp::RETURN:
    case NdOp::INTRINSIC:
      return true;
    default:
      return false;
    }
  }

  /// The value the conditional branch that ends the block at \p From gives
  /// its condition on the edge to the block at \p To.
  std::optional<Fact> edgeFact(size_t From, size_t To) const {
    const MedBlock &Block = Func.Blocks[From];
    if (Block.Ops.empty())
      return std::nullopt;
    const MedOp &Branch = Block.Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs < 2 ||
        !Branch.Inputs[0].isConst() || Branch.Inputs[1].isConst())
      return std::nullopt;
    llvm::SmallVector<size_t, 2> Succs;
    for (int Id : Block.Succs)
      if (const auto Found = IndexOfId.find(Id);
          Found != IndexOfId.end() && !llvm::is_contained(Succs, Found->second))
        Succs.push_back(Found->second);
    if (Succs.size() != 2 || !llvm::is_contained(Succs, To))
      return std::nullopt;
    const va_t Target = Branch.Inputs[0].ConstVal;
    if ((Func.Blocks[Succs[0]].StartAddr == Target) ==
        (Func.Blocks[Succs[1]].StartAddr == Target))
      return std::nullopt;
    return Fact{canonical(Branch.Inputs[1]),
                Func.Blocks[To].StartAddr == Target};
  }

  /// The successors a conditional branch that ends the block at \p Index has,
  /// by index: where it jumps, and where it falls through.
  std::optional<std::pair<size_t, size_t>> branchTargets(size_t Index) const {
    const MedBlock &Block = Func.Blocks[Index];
    if (Block.Ops.empty() || Block.Succs.size() != 2 ||
        Block.Succs[0] == Block.Succs[1])
      return std::nullopt;
    const MedOp &Branch = Block.Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
        !Branch.Inputs[0].isConst() || Branch.Inputs[1].isConst())
      return std::nullopt;
    const auto First = IndexOfId.find(Block.Succs[0]);
    const auto Second = IndexOfId.find(Block.Succs[1]);
    if (First == IndexOfId.end() || Second == IndexOfId.end())
      return std::nullopt;
    const va_t Target = Branch.Inputs[0].ConstVal;
    const bool FirstTaken = Func.Blocks[First->second].StartAddr == Target;
    const bool SecondTaken = Func.Blocks[Second->second].StartAddr == Target;
    if (FirstTaken == SecondTaken)
      return std::nullopt;
    return FirstTaken ? std::pair(First->second, Second->second)
                      : std::pair(Second->second, First->second);
  }

  /// Whether a way from the entry reaches the block at \p To without the edge
  /// to it that leaves the block at \p From.
  bool reachedPast(size_t From, size_t To) const {
    std::vector<char> Seen(Func.Blocks.size(), 0);
    llvm::SmallVector<size_t, 32> Work{0};
    Seen[0] = 1;
    while (!Work.empty()) {
      const size_t At = Work.pop_back_val();
      const auto Visit = [&](int Id) {
        const auto Found = IndexOfId.find(Id);
        if (Found == IndexOfId.end() || Seen[Found->second] ||
            (At == From && Found->second == To))
          return;
        Seen[Found->second] = 1;
        Work.push_back(Found->second);
      };
      for (int Id : Func.Blocks[At].Succs)
        Visit(Id);
      for (const ExceptionalEdge &Edge : Func.Blocks[At].ExceptionalSuccs)
        Visit(Edge.BlockId);
      if (Seen[To])
        return true;
    }
    return false;
  }

  /// Reverse post-order from the first block, and the immediate dominators
  /// of the blocks it reaches (Cooper, Harvey and Kennedy).  An exceptional
  /// edge enters its handler as a normal one does.
  bool buildDominators() {
    if (Dominators)
      return *Dominators;
    Dominators = false;
    const size_t N = Func.Blocks.size();
    if (N < 2)
      return false;
    for (size_t I = 0; I < N; ++I)
      if (!IndexOfId.try_emplace(Func.Blocks[I].Id, I).second)
        return false;
    const auto Successors = [&](size_t I) {
      llvm::SmallVector<size_t, 4> Result;
      const MedBlock &Block = Func.Blocks[I];
      for (int Id : Block.Succs)
        if (const auto Found = IndexOfId.find(Id); Found != IndexOfId.end())
          Result.push_back(Found->second);
      for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
        if (const auto Found = IndexOfId.find(Edge.BlockId);
            Found != IndexOfId.end())
          Result.push_back(Found->second);
      return Result;
    };
    Order.assign(N, -1);
    std::vector<size_t> PostOrder;
    std::vector<char> Seen(N, 0);
    std::vector<std::pair<size_t, llvm::SmallVector<size_t, 4>>> Stack;
    Seen[0] = 1;
    Stack.emplace_back(0, Successors(0));
    while (!Stack.empty()) {
      auto &[Block, Next] = Stack.back();
      if (Next.empty()) {
        PostOrder.push_back(Block);
        Stack.pop_back();
        continue;
      }
      const size_t Succ = Next.back();
      Next.pop_back();
      if (!Seen[Succ]) {
        Seen[Succ] = 1;
        Stack.emplace_back(Succ, Successors(Succ));
      }
    }
    std::vector<size_t> Rpo(PostOrder.rbegin(), PostOrder.rend());
    for (size_t I = 0; I < Rpo.size(); ++I)
      Order[Rpo[I]] = static_cast<int>(I);
    Predecessors.resize(N);
    for (size_t I : Rpo)
      for (size_t Succ : Successors(I))
        Predecessors[Succ].push_back(I);
    Idom.assign(N, -1);
    Idom[0] = 0;
    const auto Intersect = [&](int A, int B) {
      while (A != B) {
        while (Order[A] > Order[B])
          A = Idom[A];
        while (Order[B] > Order[A])
          B = Idom[B];
      }
      return A;
    };
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (size_t I : llvm::drop_begin(Rpo)) {
        int New = -1;
        for (size_t Pred : Predecessors[I]) {
          if (Idom[Pred] < 0)
            continue;
          New = New < 0 ? static_cast<int>(Pred)
                        : Intersect(static_cast<int>(Pred), New);
        }
        if (New >= 0 && Idom[I] != New) {
          Idom[I] = New;
          Changed = true;
        }
      }
    }
    Dominators = true;
    return true;
  }

  /// The value each conditional branch gives its condition in a successor
  /// that only its edge enters.
  void collectFacts() {
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      const MedBlock &Block = Func.Blocks[I];
      if (Order[I] < 0 || Block.Ops.empty())
        continue;
      const MedOp &Branch = Block.Ops.back();
      if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs < 2 ||
          !Branch.Inputs[0].isConst() || Branch.Inputs[1].isConst())
        continue;
      llvm::SmallVector<size_t, 2> Succs;
      for (int Id : Block.Succs)
        if (const auto Found = IndexOfId.find(Id);
            Found != IndexOfId.end() &&
            !llvm::is_contained(Succs, Found->second))
          Succs.push_back(Found->second);
      if (Succs.size() != 2)
        continue;
      const va_t Target = Branch.Inputs[0].ConstVal;
      const bool FirstTaken = Func.Blocks[Succs[0]].StartAddr == Target;
      const bool SecondTaken = Func.Blocks[Succs[1]].StartAddr == Target;
      if (FirstTaken == SecondTaken)
        continue;
      const Condition Cond = canonical(Branch.Inputs[1]);
      for (size_t K = 0; K < 2; ++K) {
        const MedBlock &Succ = Func.Blocks[Succs[K]];
        if (Succ.Preds.size() != 1 || Succ.Preds.front() != Block.Id ||
            !Succ.ExceptionalPreds.empty())
          continue;
        const int At = static_cast<int>(Succs[K]);
        Facts[At].push_back({Cond, K == 0 ? FirstTaken : SecondTaken, At});
      }
    }
    // A block comes behind its dominators in the order.
    std::vector<int> Reached(Func.Blocks.size(), -1);
    for (size_t I = 0; I < Func.Blocks.size(); ++I)
      if (Order[I] >= 0)
        Reached[Order[I]] = static_cast<int>(I);
    NearestFact.assign(Func.Blocks.size(), -1);
    for (int At : Reached)
      if (At >= 0)
        NearestFact[At] = Facts.contains(At) ? At : NearestFact[Idom[At]];
  }
};

} // namespace

bool armSourceSecondArgumentUnread(MedFunc &Func) {
  // R1 may still hold the incoming word at BX LR. Only a settled,
  // single-word source result lets us exclude this implicit observer.
  if (!Func.CompleteLiftCoverage || Func.AnalysisOnly || Func.SkippedSSA ||
      Func.Blocks.empty() || Func.Blocks.front().StartAddr != Func.Entry ||
      !Func.Blocks.front().Preds.empty() ||
      !Func.UnsafeIndirectBranchAddresses.empty() ||
      llvm::any_of(Func.ModuleAnalysisRoots,
                   [&](va_t Root) { return Root != Func.Entry; }) ||
      Func.SourceTypeHint || Func.IsVariadic || Func.SourceParametersBound ||
      Func.EntryKind != StackEntryKind::Call || !Func.MultiReturn.empty() ||
      !Func.ReturnType || Func.ReturnType->Size != sizeof(uint32_t) ||
      Func.Params.size() != 2 || !Func.IntegerArgumentRegisters.empty())
    return false;
  const auto &Word = Func.Params.back();
  return Word.Kind == MedVar::Param && Word.RegOff == armreg::R1 &&
         Word.Size == sizeof(uint32_t) && Word.Id >= 0 &&
         Folder(Func).sourceSecondArgumentUnread(Word);
}

bool foldGuardedUndefinedArms(MedFunc &Func, Arch Architecture) {
  if (Func.SkippedSSA || Func.Blocks.size() < 3)
    return false;
  const TargetRegInfo &TRI = getTargetRegInfo(Architecture);
  llvm::DenseSet<ValueKey> Clobbers;
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    Clobbers.insert({Clobber.Value.Id, Clobber.Value.SSAVer});
  Folder Fold(Func);
  // What an earlier call left in a register, or what a register no
  // parameter arrives in held on entry: neither the function nor its caller
  // set it.  The stack, frame and link registers hold an address on entry.
  const auto Undefined = [&](const MedVar &V) {
    if (V.Kind != MedVar::Reg)
      return false;
    if (Clobbers.contains({V.Id, V.SSAVer}))
      return true;
    if (V.SSAVer != 0 || V.RegOff == TRI.StackPointer ||
        V.RegOff == TRI.FramePointer ||
        (TRI.LinkRegister && V.RegOff == TRI.LinkRegister) ||
        llvm::any_of(Func.Params,
                     [&](const MedVar &P) { return P.RegOff == V.RegOff; }))
      return false;
    // Version zero can also name the first real write.
    const MedOp *Def = Fold.definitionOf(V);
    return !Def || (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
                    Def->Inputs[0] == Def->Output);
  };
  return Fold.foldGuardedArms(Undefined);
}

bool foldDominatedSelects(MedFunc &Func) {
  if (Func.SkippedSSA)
    return false;
  bool HasSelect = false, HasBranch = false, HasARMRegisterSelect = false;
  // A skipped ARM load makes a merge, whose readers the same predicate skips.
  bool HasARMMerge = false;
  for (const MedBlock &Block : Func.Blocks) {
    HasARMMerge |= llvm::any_of(Block.Phis, [](const PhiNode &Phi) {
      return Phi.Output.Kind == MedVar::Reg && Phi.Output.TheArch == Arch::ARM;
    });
    for (const MedOp &Op : Block.Ops) {
      HasSelect |= Op.Opcode == NdOp::SELECT;
      HasARMRegisterSelect |= Op.Opcode == NdOp::SELECT &&
                              Op.Output.Kind == MedVar::Reg &&
                              Op.Output.TheArch == Arch::ARM;
    }
    HasBranch |= !Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::COND_BR;
  }
  if (!HasSelect && !HasARMMerge)
    return false;
  Folder Fold(Func);
  bool Changed = Fold.foldDecided();
  if (HasBranch)
    Changed |= Fold.run();
  if (HasARMRegisterSelect)
    Changed |= Fold.foldPredicatedInputs();
  return Changed;
}

bool readDecidedStackPointers(MedFunc &Func, Arch Architecture) {
  const TargetRegInfo &TRI = getTargetRegInfo(Architecture);
  const auto IsStackPointer = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && TRI.isStackPointer(V.RegOff) &&
           V.Size == TRI.PointerSize;
  };
  return !Func.SkippedSSA &&
         llvm::any_of(Func.Blocks,
                      [&](const MedBlock &Block) {
                        return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
                          return Op.Opcode == NdOp::SELECT &&
                                 IsStackPointer(Op.Output);
                        });
                      }) &&
         Folder(Func).readDecided(IsStackPointer);
}

bool foldDecidedBranches(MedFunc &Func) {
  // The reconstruction of a registration frame's states replays the machine's
  // own edges.
  if (Func.SkippedSSA || Func.Blocks.size() < 3 || Func.RegistrationStates ||
      (Func.ExceptionMetadata && Func.ExceptionMetadata->Registration))
    return false;
  unsigned Branches = 0;
  for (const MedBlock &Block : Func.Blocks)
    Branches += !Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::COND_BR;
  return Branches > 1 && Folder(Func).foldBranches();
}

bool foldUnobservedPhiArms(MedFunc &Func) {
  if (Func.SkippedSSA || Func.Blocks.size() < 3)
    return false;
  // Check for a candidate before building dominators or indexing reads.
  const auto Candidate = [](const MedBlock &Block) {
    return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
      return Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
             Op.Output.Kind == MedVar::Reg &&
             llvm::any_of(Block.Phis, [&](const PhiNode &Phi) {
               return Phi.Output.Kind == MedVar::Reg &&
                      Phi.Output.RegOff == Op.Output.RegOff &&
                      Phi.Output.Size == Op.Output.Size &&
                      (Op.Inputs[1] == Phi.Output ||
                       Op.Inputs[2] == Phi.Output);
             });
    });
  };
  // An ARM argument register's arm is followed further (followsCarriers):
  // a selection anywhere after its PHI may drop what it brings.
  const bool HasArmPhi = llvm::any_of(Func.Blocks, [](const MedBlock &Block) {
    return llvm::any_of(Block.Phis, [](const PhiNode &P) {
      return Folder::followsCarriers(P.Output) ||
             Folder::guardedRegister(P.Output);
    });
  });
  const auto Guarded = [](const MedBlock &Block) {
    if (llvm::any_of(Block.Ops, [](const MedOp &Op) {
          return Op.Opcode == NdOp::SELECT && Op.NumInputs == 3;
        }))
      return true;
    // ITTT NE can lower to three branches on the same flags, with no
    // SELECT. The join of the first load then guards the next use.
    if (Block.Ops.empty() || Block.Ops.back().Opcode != NdOp::COND_BR)
      return false;
    for (const auto &Phi : Block.Phis)
      if (Folder::followsCarriers(Phi.Output))
        for (const auto &[Pred, V] : Phi.Args)
          if (V.Kind == MedVar::Reg && V.RegOff == Phi.Output.RegOff &&
              !V.SSAVer)
            return true;
    return false;
  };
  const bool CandidateFound = HasArmPhi ? llvm::any_of(Func.Blocks, Guarded)
                                        : llvm::any_of(Func.Blocks, Candidate);
  return CandidateFound && Folder(Func).foldUnobservedArms(HasArmPhi);
}

} // namespace neverd
