//===- UnsignedGuard.cpp - AArch64 unsigned guard proofs -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "UnsignedGuard.h"

#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/lift/AArch64/AArch64Regs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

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

} // namespace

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
