//===- MedDominatedSelects.cpp - Selections a branch decides --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Fold a selection whose condition a dominating conditional branch, or its
/// own operands, decide.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedDominatedSelects.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {

using ValueKey = std::pair<int, int>;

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
};

class Folder {
public:
  explicit Folder(MedFunc &Func) : Func(Func) {
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Size && Op.Output.Kind != MedVar::Const)
          Defs.try_emplace({Op.Output.Id, Op.Output.SSAVer}, &Op);
  }

  /// The operation that defines \p V, where one does.
  const MedOp *definitionOf(const MedVar &V) const { return definition(V); }

  /// Replace each selection whose condition its operands decide: a value an
  /// OR sets a bit of is never zero (`or rax, 1; bsr r8, rax` keeps R8's old
  /// value only where RAX is zero).
  bool foldDecided() {
    bool Changed = false;
    for (MedBlock &Block : Func.Blocks)
      for (MedOp &Op : Block.Ops) {
        if (Op.Opcode != NdOp::SELECT || Op.NumInputs != 3 ||
            Op.Inputs[0].isConst())
          continue;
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
  /// where another PHI of the block brings a constant C on the same edge and
  /// every use of the first is where a branch has ruled out the second being
  /// C: no use sees what that edge brings.  `xor ebx, ebx` on one way and
  /// `mov rbx, rsi; mov r12, rdx` on the other, then `test rbx, rbx; je;
  /// call [r12]`, reads R12 only where it came from RDX (a Rust `Option` of
  /// a boxed trait object, whose data pointer is null where its vtable is
  /// unset).
  bool foldGuardedArms(llvm::function_ref<bool(const MedVar &)> Undefined) {
    if (!buildDominators())
      return false;
    collectFacts();
    if (Facts.empty())
      return false;
    // Where each value is read: the block of an operation that reads it,
    // or the predecessor a PHI takes it from.
    llvm::DenseMap<ValueKey, llvm::SmallVector<int, 4>> Uses;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      const MedBlock &Block = Func.Blocks[I];
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &[Pred, Arg] : Phi.Args)
          if (!Arg.isConst()) {
            const auto From = IndexOfId.find(Pred);
            Uses[{Arg.Id, Arg.SSAVer}].push_back(
                From == IndexOfId.end() ? -1 : static_cast<int>(From->second));
          }
      for (const MedOp &Op : Block.Ops)
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          if (!Op.Inputs[K].isConst())
            Uses[{Op.Inputs[K].Id, Op.Inputs[K].SSAVer}].push_back(
                static_cast<int>(I));
    }
    bool Changed = false;
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      MedBlock &Block = Func.Blocks[I];
      if (Order[I] < 0 || Block.Phis.size() < 2)
        continue;
      for (PhiNode &P : Block.Phis) {
        const auto Read = Uses.find({P.Output.Id, P.Output.SSAVer});
        if (Read == Uses.end())
          continue;
        for (auto &[Pred, Arg] : P.Args) {
          if (Arg.isConst() || !Undefined(Arg))
            continue;
          for (const PhiNode &G : Block.Phis) {
            if (&G == &P || G.Output.isConst())
              continue;
            const auto Arm = llvm::find_if(
                G.Args, [&](const auto &A) { return A.first == Pred; });
            if (Arm == G.Args.end())
              continue;
            const std::optional<uint64_t> C = constantOf(Arm->second);
            if (!C)
              continue;
            Condition Test;
            Test.Opcode = NdOp::INT_EQUAL;
            Test.Left = operand(G.Output);
            Test.Right.Constant = true;
            Test.Right.Value = *C;
            Test.Right.Size = G.Output.Size;
            if (Test.Right < Test.Left)
              std::swap(Test.Left, Test.Right);
            if (!llvm::all_of(Read->second, [&](int At) {
                  return ruledOutAt(At, Test, static_cast<int>(I));
                }))
              continue;
            Arg = MedVar::makeConst(0, P.Output.Size);
            Changed = true;
            break;
          }
        }
      }
    }
    return Changed;
  }

  bool run() {
    if (!buildDominators())
      return false;
    collectFacts();
    if (Facts.empty())
      return false;
    bool Changed = false;
    for (size_t Index = 0; Index < Func.Blocks.size(); ++Index) {
      if (Order[Index] < 0)
        continue;
      MedBlock &Block = Func.Blocks[Index];
      llvm::SmallVector<const Fact *, 8> Known;
      for (int Up = static_cast<int>(Index);;) {
        if (const auto Found = Facts.find(Up); Found != Facts.end())
          for (const Fact &F : Found->second)
            Known.push_back(&F);
        if (Idom[Up] == Up)
          break;
        Up = Idom[Up];
      }
      if (Known.empty())
        continue;
      for (MedOp &Op : Block.Ops) {
        if (Op.Opcode != NdOp::SELECT || Op.NumInputs != 3 ||
            Op.Inputs[0].isConst())
          continue;
        const Condition Selects = canonical(Op.Inputs[0]);
        for (const Fact *F : Known) {
          if (!Selects.sameTest(F->Cond))
            continue;
          const bool Holds = F->Value != (Selects.Negated != F->Cond.Negated);
          const MedVar Taken = Op.Inputs[Holds ? 1 : 2];
          Op.Opcode = NdOp::COPY;
          Op.Inputs[0] = Taken;
          Op.NumInputs = 1;
          Changed = true;
          break;
        }
      }
    }
    return Changed;
  }

private:
  MedFunc &Func;
  llvm::DenseMap<ValueKey, const MedOp *> Defs;
  llvm::DenseMap<int, size_t> IndexOfId;
  /// Each block's reverse post-order number from the entry, -1 where no
  /// path from the entry reaches it.
  std::vector<int> Order;
  /// Each reached block's immediate dominator, by index.
  std::vector<int> Idom;
  llvm::DenseMap<int, llvm::SmallVector<Fact, 2>> Facts;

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

  /// Whether a branch above the block at \p At has ruled \p Test out, from
  /// a block that does not dominate the block at \p Join, which defines
  /// the tested value: a way back through \p Join would test another
  /// instance of it.
  bool ruledOutAt(int At, const Condition &Test, int Join) const {
    if (At < 0 || Order[At] < 0)
      return false;
    for (int Up = At;;) {
      if (const auto Found = Facts.find(Up); Found != Facts.end())
        for (const Fact &F : Found->second)
          if (Test.sameTest(F.Cond) && F.Value == F.Cond.Negated &&
              !dominates(Up, Join))
            return true;
      if (Idom[Up] == Up)
        return false;
      Up = Idom[Up];
    }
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
  Operand operand(MedVar V) const {
    for (unsigned Depth = 0; Depth < 8 && !V.isConst(); ++Depth) {
      const MedOp *Def = definition(V);
      if (!Def)
        break;
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          Def->Inputs[0].Size == V.Size) {
        V = Def->Inputs[0];
        continue;
      }
      if ((Def->Opcode == NdOp::INT_AND || Def->Opcode == NdOp::INT_OR) &&
          Def->NumInputs == 2 && !Def->Inputs[0].isConst() &&
          Def->Inputs[0] == Def->Inputs[1] && Def->Inputs[0].Size == V.Size) {
        V = Def->Inputs[0];
        continue;
      }
      break;
    }
    Operand Result;
    Result.Size = V.Size;
    if (V.isConst()) {
      Result.Constant = true;
      Result.Value = V.ConstVal;
    } else {
      Result.Key = {V.Id, V.SSAVer};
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
        Result.Left = operand(Def->Inputs[0]);
        Result.Right = operand(Def->Inputs[1]);
        // Equality is one test whichever way round, and inequality its
        // negation.
        if (Result.Opcode == NdOp::INT_NOTEQUAL) {
          Result.Opcode = NdOp::INT_EQUAL;
          Result.Negated = !Result.Negated;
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

  /// Reverse post-order from the first block, and the immediate dominators
  /// of the blocks it reaches (Cooper, Harvey and Kennedy).  An exceptional
  /// edge enters its handler as a normal one does.
  bool buildDominators() {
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
    std::vector<llvm::SmallVector<size_t, 4>> Predecessors(N);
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
        Facts[static_cast<int>(Succs[K])].push_back(
            {Cond, K == 0 ? FirstTaken : SecondTaken});
      }
    }
  }
};

} // namespace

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
  bool HasSelect = false, HasBranch = false;
  for (const MedBlock &Block : Func.Blocks) {
    for (const MedOp &Op : Block.Ops)
      HasSelect |= Op.Opcode == NdOp::SELECT;
    HasBranch |= !Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::COND_BR;
  }
  if (!HasSelect)
    return false;
  Folder Fold(Func);
  bool Changed = Fold.foldDecided();
  if (HasBranch)
    Changed |= Fold.run();
  return Changed;
}

} // namespace neverd
