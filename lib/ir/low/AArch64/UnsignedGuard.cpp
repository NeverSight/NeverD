//===- UnsignedGuard.cpp - AArch64 unsigned guard proofs -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "UnsignedGuard.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/lift/AArch64/AArch64Regs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/bit.h"

#include <optional>
#include <utility>

namespace neverd::aarch64 {
namespace {

using Operations = llvm::ArrayRef<LowOp>;
using RootQuery = llvm::function_ref<bool(va_t)>;

struct Comparison {
  NdVar Left;
  NdVar Right;
  Operations Prefix;
};

// Read the flags produced by the actual CMP, not an arbitrary subtraction
// in the vicinity. Temps from different instructions are independent.
std::optional<Comparison> comparison(Operations Ops) {
  if (Ops.size() < 6)
    return std::nullopt;
  const auto Cmp = Ops.take_back(6);
  const auto &Sub = Cmp[0];
  if (Sub.Opcode != NdOp::INT_SUB || !Sub.Output.isTemp() ||
      !Sub.Inputs[0].isReg() || Sub.Output.Size != Sub.Inputs[0].Size ||
      Cmp[1].Opcode != NdOp::INT_EQUAL ||
      Cmp[1].Output != NdVar::reg(a64reg::ZFLAG, 1) ||
      Cmp[1].Inputs[0] != Sub.Output || !Cmp[1].Inputs[1].isConst() ||
      Cmp[1].Inputs[1].Offset ||
      Cmp[2].Output != NdVar::reg(a64reg::NFLAG, 1) ||
      Cmp[3].Opcode != NdOp::INT_LESS || Cmp[3].Inputs[0] != Sub.Inputs[0] ||
      Cmp[3].Inputs[1] != Sub.Inputs[1] || Cmp[4].Opcode != NdOp::BOOL_NOT ||
      Cmp[4].Output != NdVar::reg(a64reg::CFLAG, 1) ||
      Cmp[4].Inputs[0] != Cmp[3].Output ||
      Cmp[5].Output != NdVar::reg(a64reg::VFLAG, 1) || Sub.Addr != Cmp[5].Addr)
    return std::nullopt;
  return Comparison{Sub.Inputs[0], Sub.Inputs[1], Ops.drop_back(6)};
}

struct UpperGuard {
  NdVar Index;
  uint64_t Maximum;
  Operations Prefix;
  bool OnTakenEdge;
};

std::optional<UpperGuard> upperGuard(const LowBlock &Block) {
  Operations Ops(Block.Ops);
  if (Ops.size() < 8 || Ops.back().Opcode != NdOp::COND_BR ||
      !Ops.back().Inputs[0].isConst())
    return std::nullopt;
  const auto &Branch = Ops.back();
  const auto &Test = Ops[Ops.size() - 2];
  if (Test.Addr != Branch.Addr || Test.Output != Branch.Inputs[1])
    return std::nullopt;
  Ops = Ops.drop_back(2);
  const auto Carry = NdVar::reg(a64reg::CFLAG, 1);
  const auto Zero = NdVar::reg(a64reg::ZFLAG, 1);
  // B.HI: C && !Z. B.LS: Z || !C. B.HS: C.
  const bool HigherOrSame = Test.Opcode == NdOp::COPY;
  const bool LowerOrSame = Test.Opcode == NdOp::BOOL_OR;
  if (Test.Inputs[0] != (LowerOrSame ? Zero : Carry))
    return std::nullopt;
  if (!HigherOrSame) {
    if ((!LowerOrSame && Test.Opcode != NdOp::BOOL_AND) ||
        Ops.back().Addr != Branch.Addr || Ops.back().Opcode != NdOp::BOOL_NOT ||
        Ops.back().Inputs[0] != (LowerOrSame ? Carry : Zero) ||
        Ops.back().Output != Test.Inputs[1])
      return std::nullopt;
    Ops = Ops.drop_back();
  }
  // A scheduled register-offset store has no writeback and preserves NZCV.
  if (!Ops.empty() && !Ops.back().Output.Size &&
      lowAArch64AddressMemoryShapeIsValid(Ops.back()))
    Ops = Ops.drop_back();
  const auto Cmp = comparison(Ops);
  if (!Cmp || !Cmp->Right.isConst() || (HigherOrSame && !Cmp->Right.Offset))
    return std::nullopt;
  return UpperGuard{Cmp->Left, Cmp->Right.Offset - HigherOrSame, Cmp->Prefix,
                    LowerOrSame};
}

bool clobbersRegisters(const LowOp &Op) {
  if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
    return true;
  if (Op.Opcode != NdOp::INTRINSIC)
    return false;
  return !lowAArch64AddressMemoryShapeIsValid(Op) &&
         !lowIntrinsicWritesOnlyItsOutput(Op) &&
         !(Op.NumInputs && Op.Inputs[0].isConst() &&
           Op.Inputs[0].Offset == static_cast<uint64_t>(Intrinsic::Msr));
}

bool writes(const LowOp &Op, NdVar Reg) {
  return Op.Output.isReg() && Op.Output.Offset < Reg.Offset + Reg.Size &&
         Op.Output.Offset + Op.Output.Size > Reg.Offset;
}

// Skip the W write's explicit zero-extension to X. Stop on aliasing
// partial writes and calls: an unknown live-in never supplies a mask.
const LowOp *lastDefinition(Operations &Ops, NdVar Index) {
  while (!Ops.empty()) {
    const auto &Op = Ops.back();
    Ops = Ops.drop_back();
    if (clobbersRegisters(Op))
      return &Op;
    if (!writes(Op, Index))
      continue;
    if (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0] == Index &&
        Op.Output.Offset == Index.Offset)
      continue;
    return &Op;
  }
  return nullptr;
}

bool definesBound(const LowOp &Def, NdVar Index, uint64_t Maximum) {
  if (!Def.Output.isReg() || Def.Output.Offset != Index.Offset ||
      Def.Output.Size < Index.Size)
    return false;
  if (Def.Opcode == NdOp::COPY && Def.Inputs[0].isConst())
    return Def.Inputs[0].Offset <= Maximum;
  return Def.Opcode == NdOp::INT_AND && Def.Inputs[1].isConst() &&
         Def.Inputs[1].Offset <= Maximum;
}

bool spend(size_t &Work, size_t Amount) {
  if (Amount > Work) {
    Work = 0;
    return false;
  }
  Work -= Amount;
  return true;
}

bool boundedPaths(const LowFunc &Func, const LowBlock &Block,
                  const UpperGuard &Guard, RootQuery IsRoot, size_t &Work) {
  llvm::SmallVector<const LowBlock *, 8> Pending{&Block};
  llvm::SmallDenseSet<int, 8> Seen;
  bool HasSource = false;
  while (!Pending.empty()) {
    const auto *Current = Pending.pop_back_val();
    if (!Seen.insert(Current->Id).second)
      continue;
    Operations Ops =
        Current == &Block ? Guard.Prefix : Operations(Current->Ops);
    if (!spend(Work, 1 + Ops.size() + Current->Preds.size()))
      return false;
    if (const auto *Def = lastDefinition(Ops, Guard.Index)) {
      if (!definesBound(*Def, Guard.Index, Guard.Maximum))
        return false;
      HasSource = true;
      continue;
    }
    if (Current->Preds.empty() || !Current->ExceptionalPreds.empty() ||
        IsRoot(Current->StartAddr))
      return false;
    for (int Id : Current->Preds) {
      const auto &Pred = Func.Blocks[Id];
      // A guard on X also bounds W, but not conversely.
      if (&Pred != &Block && Pred.Succs.size() == 2)
        if (const auto Prior = upperGuard(Pred);
            Prior && Prior->Index.Offset == Guard.Index.Offset &&
            Prior->Index.Size >= Guard.Index.Size &&
            Prior->Maximum <= Guard.Maximum &&
            (Prior->OnTakenEdge ? Pred.Ops.back().Inputs[0].Offset
                                : Pred.EndAddr) == Current->StartAddr) {
          HasSource = true;
          continue;
        }
      Pending.push_back(&Pred);
    }
  }
  return HasSource;
}

bool increment(const LowOp *Op, NdVar Reg) {
  return Op && Op->Opcode == NdOp::INT_ADD && Op->Output == Reg &&
         Op->Inputs[0] == Reg && Op->Inputs[1].isConst() &&
         Op->Inputs[1].Offset == 1;
}

// i = 0; n = (input & mask) + 1; do { ... } while (++i != n).
// Walking back from the latch must close at this very header. Prove that
// neither operand changes on *any* case path, including indirect edges.
bool countedLoop(const LowFunc &Func, const LowBlock &Block,
                 const UpperGuard &Guard, RootQuery IsRoot, size_t &Work) {
  const auto Index = Guard.Index;
  if (!Guard.Prefix.empty() || Block.Preds.size() != 2 ||
      !Block.ExceptionalPreds.empty() || IsRoot(Block.StartAddr) ||
      Index.Size != 4 || Guard.Maximum >= UINT32_MAX)
    return false;
  const LowBlock *Latch = &Func.Blocks[Block.Preds[0]];
  const LowBlock *Init = &Func.Blocks[Block.Preds[1]];
  if (Latch->EndAddr != Block.StartAddr)
    std::swap(Latch, Init);
  if (Latch->EndAddr != Block.StartAddr || Latch->Succs.size() != 2 ||
      !spend(Work, 2 * Init->Ops.size() + Latch->Ops.size() + 1))
    return false;
  Operations Ops(Latch->Ops);
  if (Ops.size() < 8 || Ops.back().Opcode != NdOp::COND_BR ||
      Ops[Ops.size() - 2].Opcode != NdOp::COPY ||
      Ops[Ops.size() - 2].Inputs[0] != NdVar::reg(a64reg::ZFLAG, 1) ||
      Ops[Ops.size() - 2].Output != Ops.back().Inputs[1] ||
      Ops[Ops.size() - 2].Addr != Ops.back().Addr)
    return false;
  const auto Cmp = comparison(Ops.drop_back(2));
  if (!Cmp || Cmp->Right != Index || Cmp->Left == Index ||
      Cmp->Left.Size != Index.Size)
    return false;
  const auto Count = Cmp->Left;
  Operations Body = Cmp->Prefix;
  const auto *Step = lastDefinition(Body, Index);
  if (!increment(Step, Index))
    return false;
  Operations InitOps(Init->Ops);
  const auto *Zero = lastDefinition(InitOps, Index);
  if (!Zero || !definesBound(*Zero, Index, 0))
    return false;
  InitOps = Init->Ops;
  if (!increment(lastDefinition(InitOps, Count), Count))
    return false;
  const auto *Mask = lastDefinition(InitOps, Count);
  if (!Mask || !definesBound(*Mask, Count, Guard.Maximum))
    return false;
  llvm::SmallVector<const LowBlock *, 8> Pending{Latch};
  llvm::SmallDenseSet<int, 8> Seen;
  bool Closed = false;
  while (!Pending.empty()) {
    const auto *Current = Pending.pop_back_val();
    if (Current == &Block) {
      Closed = true;
      continue;
    }
    if (!Seen.insert(Current->Id).second)
      continue;
    if (!spend(Work, 1 + Current->Ops.size() + Current->Preds.size()) ||
        Current->Preds.empty() || !Current->ExceptionalPreds.empty() ||
        IsRoot(Current->StartAddr))
      return false;
    for (const auto &Op :
         Current == Latch ? Cmp->Prefix : Operations(Current->Ops)) {
      if (clobbersRegisters(Op) || writes(Op, Count))
        return false;
      if (writes(Op, Index) && &Op != Step &&
          !(Op.Addr == Step->Addr && Op.Opcode == NdOp::INT_ZEXT &&
            Op.Inputs[0] == Index && Op.Output.Offset == Index.Offset))
        return false;
    }
    for (int Id : Current->Preds)
      Pending.push_back(&Func.Blocks[Id]);
  }
  return Closed;
}

// The argument proof follows only GPR copies and their actual last
// definitions. Direct AAPCS64 calls preserve x19-x29, not an arbitrary
// register that happened to contain an argument before the call.
bool destroysInput(const LowOp &Op, NdVar Lane) {
  if (Op.Opcode == NdOp::CALL && Op.Inputs[0].isConst() &&
      Lane.Offset >= a64reg::X19 && Lane.Offset <= a64reg::X29)
    return false;
  if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs && Op.Inputs[0].isConst()) {
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
    if (Id == Intrinsic::Dmb || Id == Intrinsic::Dsb || Id == Intrinsic::Isb ||
        Id == Intrinsic::Pacia || Id == Intrinsic::Pacib ||
        lowIntrinsicHasOnlyValueEffects(Op))
      return false;
  }
  return clobbersRegisters(Op);
}

struct Source {
  const LowBlock *Block;
  const LowOp *Def; // null only for a live-in
  NdVar Lane;
};

// Follow all predecessors, including loop latches. A backedge must not
// bypass a definition, substitute another lane, or import a second root.
std::optional<Source> source(const LowFunc &F, const LowBlock &Block,
                             Operations Prefix, NdVar Lane, RootQuery IsRoot,
                             size_t &Work) {
  if (!Lane.isReg() || Lane.Offset > a64reg::X29)
    return std::nullopt;
  llvm::SmallVector<std::pair<const LowBlock *, NdVar>, 8> Todo{{&Block, Lane}};
  llvm::SmallDenseSet<std::pair<int, uint64_t>, 8> Seen;
  std::optional<Source> Result;
  bool First = true;
  while (!Todo.empty()) {
    auto [B, R] = Todo.pop_back_val();
    if (!First && !Seen.insert({B->Id, R.Offset}).second)
      continue;
    Operations Ops = First ? Prefix : Operations(B->Ops);
    First = false;
    if (!spend(Work, 1 + Ops.size() + B->Preds.size()))
      return std::nullopt;
    const LowOp *Def = nullptr;
    for (const auto &Op : llvm::reverse(Ops)) {
      if (destroysInput(Op, R))
        return std::nullopt;
      if (!writes(Op, R))
        continue;
      if (Op.Output.Offset != R.Offset || Op.Output.Size < R.Size)
        return std::nullopt;
      if (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0] == R)
        continue;
      if (Op.Opcode == NdOp::COPY && Op.Inputs[0].isReg() &&
          Op.Inputs[0].Offset <= a64reg::X29 && Op.Inputs[0].Size >= R.Size) {
        R.Offset = Op.Inputs[0].Offset;
        continue;
      }
      Def = &Op;
      break;
    }
    if (!Def) {
      if (!B->ExceptionalPreds.empty())
        return std::nullopt;
      if (B->StartAddr != F.Entry) {
        if (IsRoot(B->StartAddr) || B->Preds.empty())
          return std::nullopt;
        for (int P : B->Preds)
          Todo.emplace_back(&F.Blocks[P], R);
        continue;
      }
      if (!B->Preds.empty() || R.Offset > a64reg::X7)
        return std::nullopt;
    }
    if (Result && (Result->Def != Def || Result->Lane != R))
      return std::nullopt;
    Result = Source{B, Def, R};
  }
  return Result;
}

// ANDS bits, masked, other; B.EQ exit; RBIT tmp, bits; CLZ index, tmp.
// On the nonzero edge CLZ(RBIT(bits)) is a set-bit position of the
// reaching mask, never the input width. Retain holes in sparse masks.
std::optional<uint64_t> bitPositions(const LowFunc &F, const Source &Index,
                                     RootQuery IsRoot, size_t &Work) {
  const LowBlock &B = *Index.Block;
  if (B.Preds.size() != 1 || !B.ExceptionalPreds.empty() ||
      B.StartAddr == F.Entry || IsRoot(B.StartAddr) || B.Ops.size() < 2 ||
      Index.Def != &B.Ops[1] || Index.Def->Opcode != NdOp::LZCOUNT)
    return std::nullopt;
  const auto &Rev = B.Ops.front();
  if (Rev.Opcode != NdOp::INTRINSIC || Rev.NumInputs != 2 ||
      Rev.Inputs[0] !=
          NdVar::cst(static_cast<uint64_t>(Intrinsic::A64_Rbit), 2) ||
      Rev.Output != Index.Def->Inputs[0] || Rev.Output.Size != 8)
    return std::nullopt;
  const auto &P = F.Blocks[B.Preds.front()];
  if (P.Succs.size() != 2 || P.EndAddr != B.StartAddr || P.Ops.size() < 7)
    return std::nullopt;
  const auto Test = Operations(P.Ops).take_back(7);
  const auto &And = Test.front();
  if (And.Opcode != NdOp::INT_AND || And.Output != Rev.Inputs[1] ||
      And.Output.Size != 8 || Test[1].Opcode != NdOp::INT_EQUAL ||
      Test[1].Inputs[0] != And.Output || !Test[1].Inputs[1].isConst() ||
      Test[1].Inputs[1].Offset ||
      Test[1].Output != NdVar::reg(a64reg::ZFLAG, 1) ||
      Test[4].Addr != And.Addr || Test[5].Opcode != NdOp::COPY ||
      Test[5].Inputs[0] != Test[1].Output || Test[6].Opcode != NdOp::COND_BR ||
      Test[6].Addr != Test[5].Addr || Test[6].Inputs[1] != Test[5].Output)
    return std::nullopt;
  for (NdVar R : {And.Inputs[0], And.Inputs[1]}) {
    const auto S =
        source(F, P, Operations(P.Ops).drop_back(7), R, IsRoot, Work);
    if (S && S->Def && S->Def->Opcode == NdOp::INT_AND &&
        S->Def->Inputs[1].isConst() && S->Def->Inputs[1].Offset)
      return S->Def->Inputs[1].Offset;
  }
  return std::nullopt;
}

using Values = llvm::SmallDenseSet<uint32_t, 8>;
bool callInputs(const BinaryImage &Img, va_t Entry, NdVar Argument,
                CallerLift Lift, RootQuery IsRoot, size_t &Work,
                Values &Inputs) {
  if (Argument.Size != 4 || Argument.Offset > a64reg::X7)
    return false;
  return visitKernelCalls(
             Img, Entry, Lift,
             [&](const LowFunc &F, const LowBlock &B, unsigned Call) {
               const auto S = source(F, B, Operations(B.Ops).take_front(Call),
                                     Argument, IsRoot, Work);
               if (!S || !S->Def)
                 return false;
               if (S->Def->Opcode == NdOp::COPY && S->Def->Inputs[0].isConst())
                 Inputs.insert(static_cast<uint32_t>(S->Def->Inputs[0].Offset));
               else if (auto Bits = bitPositions(F, *S, IsRoot, Work)) {
                 for (auto M = *Bits; M; M &= M - 1)
                   Inputs.insert(llvm::countr_zero(M));
               } else
                 return false;
               return Inputs.size() <= limits::kMaxScalarBranchFiniteValues;
             }) &&
         !Inputs.empty();
}

struct Equality {
  NdVar Argument;
  NdVar Mask;
  uint32_t Value;
  bool Taken;
};

// (argument - immediate) == mask, with the subtraction in the same W
// lane as CMP. Either polarity may implement an early exit.
std::optional<Equality> equality(const LowFunc &F, const LowBlock &B,
                                 RootQuery IsRoot, size_t &Work) {
  const Operations Ops(B.Ops);
  if (Ops.size() < 9 || Ops.back().Opcode != NdOp::COND_BR ||
      !Ops.back().Inputs[0].isConst() ||
      Ops.back().Inputs[0].Offset == B.EndAddr)
    return std::nullopt;
  const auto &Test = Ops[Ops.size() - 2];
  if ((Test.Opcode != NdOp::COPY && Test.Opcode != NdOp::BOOL_NOT) ||
      Test.Output != Ops.back().Inputs[1] || Test.Addr != Ops.back().Addr ||
      Test.Inputs[0] != NdVar::reg(a64reg::ZFLAG, 1))
    return std::nullopt;
  auto Cmp = comparison(Ops.drop_back(2));
  if (!Cmp || Cmp->Left.Size != 4 || !Cmp->Right.isReg() ||
      Cmp->Right.Size != 4)
    return std::nullopt;
  auto Prefix = Cmp->Prefix;
  const auto *Sub = lastDefinition(Prefix, Cmp->Left);
  if (!Sub || Sub->Opcode != NdOp::INT_SUB || Sub->Output != Cmp->Left ||
      !Sub->Inputs[1].isConst() || Sub->Inputs[0].Size != 4)
    return std::nullopt;
  const auto Input = source(F, B, Prefix, Sub->Inputs[0], IsRoot, Work);
  if (!Input || Input->Def)
    return std::nullopt;
  return Equality{Input->Lane, Cmp->Right,
                  static_cast<uint32_t>(Sub->Inputs[1].Offset),
                  Test.Opcode == NdOp::COPY};
}

// If reaching this comparison with a different difference would require
// passing an earlier equality exit, that value cannot reach the branch.
// Stop at the actual mask definition: a second execution of the SELECT
// is an independent choice even when it has the same static address.
bool excluded(const LowFunc &F, const LowBlock &Block, const Equality &Final,
              uint32_t Difference, RootQuery IsRoot, size_t &Work) {
  llvm::SmallVector<const LowBlock *, 8> Todo{&Block};
  llvm::SmallDenseSet<int, 8> Seen;
  while (!Todo.empty()) {
    const auto *B = Todo.pop_back_val();
    if (!Seen.insert(B->Id).second)
      continue;
    if (!spend(Work, 1 + B->Ops.size() + B->Preds.size()) || B->Preds.empty() ||
        !B->ExceptionalPreds.empty() || IsRoot(B->StartAddr))
      return false;
    for (const auto &Op : B->Ops)
      if (writes(Op, Final.Mask) || destroysInput(Op, Final.Mask))
        return false;
    for (int I : B->Preds) {
      const auto &P = F.Blocks[I];
      if (const auto Prior = equality(F, P, IsRoot, Work);
          Prior && Prior->Argument == Final.Argument &&
          Prior->Mask == Final.Mask && Prior->Value == Difference &&
          (Prior->Taken ? P.EndAddr : P.Ops.back().Inputs[0].Offset) ==
              B->StartAddr)
        continue;
      Todo.push_back(&P);
    }
  }
  return true;
}

} // namespace

std::optional<std::pair<va_t, va_t>>
provenKernelCallGuard(const BinaryImage &Img, const LowFunc &F, CallerLift Lift,
                      RootQuery IsRoot, size_t &Work) {
  if (F.Blocks.empty() || !Work)
    return std::nullopt;
  const auto &Entry = F.Blocks.front();
  if (Entry.StartAddr != F.Entry || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty())
    return std::nullopt;
  Values Inputs;
  if (const auto G = upperGuard(Entry); G && G->Prefix.empty()) {
    if (callInputs(Img, F.Entry, G->Index, Lift, IsRoot, Work, Inputs) &&
        llvm::all_of(Inputs, [&](uint32_t V) { return V <= G->Maximum; }))
      return std::pair(Entry.Ops.back().Addr,
                       G->OnTakenEdge ? Entry.Ops.back().Inputs[0].Offset
                                      : Entry.EndAddr);
    return std::nullopt;
  }
  for (const auto &B : llvm::reverse(F.Blocks)) {
    const auto Test = equality(F, B, IsRoot, Work);
    if (!Test)
      continue;
    const auto Mask = source(F, B, B.Ops, Test->Mask, IsRoot, Work);
    if (!Mask || !Mask->Def || Mask->Def->Opcode != NdOp::SELECT ||
        Mask->Def->Output.Size != 4 || !Mask->Def->Inputs[1].isConst() ||
        !Mask->Def->Inputs[2].isConst())
      continue;
    if (!callInputs(Img, F.Entry, Test->Argument, Lift, IsRoot, Work, Inputs))
      return std::nullopt;
    for (uint32_t V : Inputs)
      for (const auto &Choice : {Mask->Def->Inputs[1], Mask->Def->Inputs[2]}) {
        const uint32_t Diff = V - static_cast<uint32_t>(Choice.Offset);
        if (Diff != Test->Value && !excluded(F, B, *Test, Diff, IsRoot, Work))
          return std::nullopt;
      }
    return std::pair(B.Ops.back().Addr,
                     Test->Taken ? B.Ops.back().Inputs[0].Offset : B.EndAddr);
  }
  return std::nullopt;
}

std::optional<va_t> provenGuardSuccessor(const LowFunc &Func,
                                         const LowBlock &Block,
                                         RootQuery IsRoot, size_t &Work) {
  const auto Guard = upperGuard(Block);
  if (!Guard || (!boundedPaths(Func, Block, *Guard, IsRoot, Work) &&
                 !countedLoop(Func, Block, *Guard, IsRoot, Work)))
    return std::nullopt;
  return Guard->OnTakenEdge ? Block.Ops.back().Inputs[0].Offset : Block.EndAddr;
}

} // namespace neverd::aarch64
