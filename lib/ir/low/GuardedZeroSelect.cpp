//===- GuardedZeroSelect.cpp - Selects a zero test has decided ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/GuardedZeroSelect.h"

#include "LowStackOffsets.h"

#include "neverd/ir/Limits.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <limits>
#include <map>
#include <optional>

namespace neverd {

namespace {

bool same(const NdVar &A, const NdVar &B) {
  return A.Space == B.Space && A.Offset == B.Offset && A.Size == B.Size;
}

bool overlaps(const NdVar &A, const NdVar &B) {
  return A.Space == B.Space && A.Size && B.Size &&
         A.Offset < B.Offset + B.Size && B.Offset < A.Offset + A.Size;
}

bool isZero(const NdVar &V) { return V.isConst() && V.Offset == 0; }

/// Whether \p Op may change register \p Reg: a write to any of its bytes, or
/// a call, which changes registers it does not list.
bool mayWrite(const LowOp &Op, const NdVar &Reg) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
         overlaps(Op.Output, Reg);
}

/// The index of the op that last wrote \p Var before op \p End of \p Block,
/// following a temporary only within instruction \p Instruction.  None when
/// another write to its bytes comes first, or none is found.
std::optional<size_t> lastWrite(llvm::ArrayRef<LowOp> Ops, size_t End,
                                const NdVar &Var, va_t Instruction) {
  for (size_t K = End; K-- > 0;) {
    const LowOp &Op = Ops[K];
    if (Var.isTemp() && Op.Addr != Instruction)
      return std::nullopt;
    if (mayWrite(Op, Var))
      return same(Op.Output, Var) ? std::optional<size_t>(K) : std::nullopt;
  }
  return std::nullopt;
}

/// What the condition would be for a zero value at ReadAt. A SELECT
/// requires an exact zero test. A branch needs only to rule out zero.
struct ZeroTest {
  NdVar Value;
  bool TrueWhenZero = true;
  size_t ReadAt = 0;
};

/// The zero test that \p Cond, as op \p End of \p Block reads it, is:
/// `x == 0` or `x != 0` of a register, through copies and negations, the
/// register perhaps tested against itself (`test x, x`). On a known
/// branch edge we can also use a necessary condition of that edge.
std::optional<ZeroTest> zeroTestOf(llvm::ArrayRef<LowOp> Ops, size_t End,
                                   NdVar Cond, std::optional<bool> Edge = {}) {
  bool TrueWhenZero = true;
  va_t Instruction = Ops[End].Addr;
  for (int Depth = 0;
       Depth < ::neverd::limits::ir::kGuardedZeroSelectZeroTestOfDepthLimit;
       ++Depth) {
    const std::optional<size_t> At = lastWrite(Ops, End, Cond, Instruction);
    if (!At)
      return std::nullopt;
    const LowOp &Def = Ops[*At];
    End = *At;
    Instruction = Def.Addr;
    if ((Def.Opcode == NdOp::COPY || Def.Opcode == NdOp::BOOL_NOT) &&
        Def.NumInputs == 1) {
      if (Def.Opcode == NdOp::BOOL_NOT)
        TrueWhenZero = !TrueWhenZero;
      Cond = Def.Inputs[0];
      continue;
    }
    if (Def.NumInputs != 2)
      return std::nullopt;
    if (Edge) {
      // JA needs both !CF and !ZF. On the other arm of JBE, neither
      // CF nor ZF can hold. Follow the first required operand only.
      const bool Required = *Edge == TrueWhenZero;
      if ((Def.Opcode == NdOp::BOOL_AND && Required) ||
          (Def.Opcode == NdOp::BOOL_OR && !Required)) {
        Cond = Def.Inputs[0];
        continue;
      }
      // On the unsigned x >= C arm of CMP/JAE (or the carry test
      // above), a nonzero C excludes zero. The opposite arm proves
      // nothing about x. Never use this as an exact test for a SELECT.
      const auto &X = Def.Inputs[0], &C = Def.Inputs[1];
      if (!Required && Def.Opcode == NdOp::INT_LESS && X.isReg() &&
          C.isConst() && C.Offset && X.Size == C.Size && X.Size <= 8 &&
          llvm::isUIntN(X.Size * 8, C.Offset))
        return ZeroTest{X, TrueWhenZero, End};
    }
    // The true edge of x < 0 or 0 < x excludes zero. The other edge
    // includes it. Neither comparison can decide a SELECT on x != 0.
    const bool StrictSign = Edge && Def.Opcode == NdOp::INT_SLESS &&
                            Def.Inputs[0].Size != 0 &&
                            Def.Inputs[0].Size == Def.Inputs[1].Size;
    if (Def.Opcode != NdOp::INT_EQUAL && Def.Opcode != NdOp::INT_NOTEQUAL &&
        !StrictSign)
      return std::nullopt;
    if (Def.Opcode == NdOp::INT_NOTEQUAL || StrictSign)
      TrueWhenZero = !TrueWhenZero;
    const NdVar Value = isZero(Def.Inputs[1])   ? Def.Inputs[0]
                        : isZero(Def.Inputs[0]) ? Def.Inputs[1]
                                                : NdVar();
    if (Value.isReg())
      return ZeroTest{Value, TrueWhenZero, End};
    if (!Value.isTemp())
      return std::nullopt;
    const auto Source = lastWrite(Ops, End, Value, Instruction);
    if (!Source)
      return std::nullopt;
    if (!Edge && Ops[*Source].Opcode == NdOp::LOAD)
      return ZeroTest{Value, TrueWhenZero, *Source};
    // TEST sets the zero and sign flags from the same temporary x & x.
    const LowOp &And = Ops[*Source];
    if (And.Opcode != NdOp::INT_AND || And.NumInputs != 2 ||
        And.Inputs[0].Size != Value.Size || !And.Inputs[0].isReg() ||
        !same(And.Inputs[0], And.Inputs[1]))
      return std::nullopt;
    return ZeroTest{And.Inputs[0], TrueWhenZero, *Source};
  }
  return std::nullopt;
}

} // namespace

std::optional<NdVar> guardedNonzeroRegister(llvm::ArrayRef<LowOp> Ops,
                                            bool Taken) {
  if (Ops.empty())
    return std::nullopt;
  const LowOp &Branch = Ops.back();
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
      !Branch.Inputs[0].isConst())
    return std::nullopt;
  const auto Test = zeroTestOf(Ops, Ops.size() - 1, Branch.Inputs[1], Taken);
  if (!Test || Taken == Test->TrueWhenZero)
    return std::nullopt;
  for (size_t K = Test->ReadAt; K < Ops.size(); ++K)
    if (mayWrite(Ops[K], Test->Value))
      return std::nullopt;
  return Test->Value;
}

namespace {

/// On the edge to Block, which register is known to be nonzero?
std::optional<NdVar> nonzeroOnEdge(const LowBlock &Pred,
                                   const LowBlock &Block) {
  if (Pred.Ops.empty() || Pred.Succs.size() != 2 ||
      Pred.Succs[0] == Pred.Succs[1])
    return std::nullopt;
  return guardedNonzeroRegister(Pred.Ops, Block.StartAddr ==
                                              Pred.Ops.back().Inputs[0].Offset);
}

// A memory bit scan can reload a register just spilled to an allocated
// word of this block's frame. Track only copies and address arithmetic,
// and require the last store to be the exact, full-width spill. A call,
// another load, or an unclassified effect breaks the proof.
bool reloadsSpill(llvm::ArrayRef<LowOp> Ops, const NdVar &Reg,
                  const BinaryImage *Image, va_t Entry) {
  if (!Image || (Image->Arch != Arch::X64 && Image->Arch != Arch::X86) ||
      (Reg.Size != 4 && Reg.Size != 8))
    return false;
  const StackFrameModel Model(*Image, Entry);
  StackOffsetState State{{Model.StackPointer, {0, 0, 0}}};
  auto Slot = [&](const NdVar &Address) -> std::optional<int64_t> {
    const auto At = State.find({Address.Space, Address.Offset, Address.Size});
    const auto SP = State.find(Model.StackPointer);
    if (At == State.end() || SP == State.end() || At->second.Base ||
        At->second.Lo != At->second.Hi || SP->second.Base ||
        At->second.Lo < SP->second.Hi || At->second.Lo > -int64_t(Reg.Size) ||
        At->second.Lo % Reg.Size)
      return std::nullopt;
    return At->second.Lo;
  };
  std::optional<int64_t> Stored;
  for (const LowOp &Op : Ops) {
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    switch (Op.Opcode) {
    case NdOp::STORE:
      Stored = Op.NumInputs == 2 && same(Op.Inputs[1], Reg) ? Slot(Op.Inputs[0])
                                                            : std::nullopt;
      break;
    case NdOp::LOAD:
      return &Op == &Ops.back() && Op.NumInputs == 1 &&
             Op.Output.Size == Reg.Size && Stored &&
             Slot(Op.Inputs[0]) == Stored;
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_ZEXT:
    case NdOp::COPY:
      if (overlaps(Op.Output,
                   NdVar::reg(Model.StackPointer.Offset, Model.Width)))
        Stored.reset();
      transferStackOffsets(Model, Op, State);
      break;
    default:
      return false;
    }
  }
  return false;
}

std::optional<NdVar> selectedInput(llvm::ArrayRef<LowOp> Ops, size_t I,
                                   const NdVar &Reg, size_t FirstWrite,
                                   const BinaryImage *Image, va_t Entry) {
  const LowOp &Op = Ops[I];
  if (Op.Opcode != NdOp::SELECT || Op.NumInputs != 3)
    return std::nullopt;
  const auto Test = zeroTestOf(Ops, I, Op.Inputs[0]);
  // A nonzero register makes a wider view of it nonzero too.
  if (!Test || Test->ReadAt >= FirstWrite)
    return std::nullopt;
  if (Test->Value.isTemp()) {
    if (!reloadsSpill(Ops.take_front(Test->ReadAt + 1), Reg, Image, Entry))
      return std::nullopt;
  } else if (Test->Value.Space != Reg.Space ||
             Test->Value.Offset != Reg.Offset || Test->Value.Size < Reg.Size)
    return std::nullopt;
  return Test->TrueWhenZero ? Op.Inputs[2] : Op.Inputs[1];
}

/// A loop may scan a saved copy of the count while the entry test still
/// uses the original. Require the last write to *either* register to be an
/// exact copy between them. Look through one straight-line predecessor (a
/// feature check can separate the prologue from the entry test).
bool equalAtExit(const LowFunc &F, size_t Index,
                 const std::vector<std::vector<size_t>> &Preds, const NdVar &A,
                 const NdVar &B) {
  if (A.Size != B.Size)
    return false;
  for (bool Previous : {false, true}) {
    const LowBlock &Block = F.Blocks[Index];
    for (const auto &Op : llvm::reverse(Block.Ops)) {
      if (!mayWrite(Op, A) && !mayWrite(Op, B))
        continue;
      return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
             ((same(Op.Output, A) && same(Op.Inputs[0], B)) ||
              (same(Op.Output, B) && same(Op.Inputs[0], A)));
    }
    if (Previous || Block.StartAddr == F.Entry ||
        !Block.ExceptionalPreds.empty() || Preds[Index].size() != 1)
      break;
    Index = Preds[Index].front();
  }
  return false;
}

} // namespace

unsigned foldGuardedZeroSelects(LowFunc &F, const BinaryImage *Image) {
  // Every build gives its body here: most hold no select to fold.
  if (llvm::none_of(F.Blocks, [](const LowBlock &Block) {
        return llvm::any_of(Block.Ops, [](const LowOp &Op) {
          return Op.Opcode == NdOp::SELECT;
        });
      }))
    return 0;
  std::map<int, size_t> IndexOfId;
  for (size_t I = 0; I < F.Blocks.size(); ++I)
    IndexOfId[F.Blocks[I].Id] = I;
  std::vector<std::vector<size_t>> Preds(F.Blocks.size());
  for (size_t I = 0; I < F.Blocks.size(); ++I)
    for (int Succ : F.Blocks[I].Succs)
      if (const auto It = IndexOfId.find(Succ); It != IndexOfId.end())
        Preds[It->second].push_back(I);

  unsigned Folded = 0;
  for (size_t BI = 0; BI < F.Blocks.size(); ++BI) {
    LowBlock &Block = F.Blocks[BI];
    const auto &Incoming = Preds[BI];
    if (Incoming.empty() || Block.StartAddr == F.Entry ||
        !Block.ExceptionalPreds.empty() ||
        llvm::none_of(Block.Ops, [](const LowOp &Op) {
          return Op.Opcode == NdOp::SELECT;
        }))
      continue;
    // In a loop prefer the count tested by the back edge. On the first
    // iteration a different register may still carry the same count.
    const size_t First =
        llvm::is_contained(Incoming, BI) ? BI : Incoming.front();
    const auto Reg = nonzeroOnEdge(F.Blocks[First], Block);
    if (!Reg || !llvm::all_of(Incoming, [&](size_t PI) {
          if (PI == First)
            return true;
          const auto Other = nonzeroOnEdge(F.Blocks[PI], Block);
          return Other && (same(*Reg, *Other) ||
                           equalAtExit(F, PI, Preds, *Reg, *Other));
        }))
      continue;
    size_t FirstWrite = std::numeric_limits<size_t>::max();
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      LowOp &Op = Block.Ops[I];
      if (const auto Chosen =
              selectedInput(Block.Ops, I, *Reg, FirstWrite, Image, F.Entry)) {
        Op.Opcode = NdOp::COPY;
        Op.NumInputs = 0;
        Op.addInput(*Chosen);
        ++Folded;
      }
      if (FirstWrite == std::numeric_limits<size_t>::max() &&
          mayWrite(Op, *Reg))
        FirstWrite = I;
    }
  }
  return Folded;
}

} // namespace neverd
