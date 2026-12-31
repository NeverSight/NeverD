//===- NumberResult.cpp - What a body returns as a number -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NumberResult.h"

#include "BodyBlockIndex.h"

#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/SmallVector.h"

#include <optional>

namespace neverd {

namespace {

/// Whether the op at \p Index of \p Ops writes more than a double it loads,
/// itself or ahead of a copy in its instruction.
bool loadsVector(llvm::ArrayRef<LowOp> Ops, size_t Index) {
  NdVar Value = Ops[Index].Output;
  for (size_t I = Index + 1; I-- > 0 && Ops[I].Addr == Ops[Index].Addr;) {
    const LowOp &Op = Ops[I];
    if (Op.Output != Value)
      continue;
    if (Op.Opcode != NdOp::COPY)
      return Op.Opcode == NdOp::LOAD && Op.Output.Size > sizeof(double);
    Value = Op.Inputs[0];
  }
  return false;
}

} // namespace

std::optional<NumberResult> numberResult(llvm::ArrayRef<LowBlock> Blocks,
                                         const TargetRegInfo &Registers,
                                         const BodyBlockIndex &Index) {
  NumberResult Result;
  if (Blocks.empty() || !Registers.FPReturnReg)
    return Result;
  if (!Index.uniqueIDs())
    return std::nullopt;
  Result.Possible = true;
  const NdVar Register =
      NdVar::reg(Registers.FPReturnReg, Registers.FPABIRegWidth);
  bool Complete = true;
  llvm::BitVector Queued(Blocks.size());
  llvm::SmallVector<size_t, 16> Work;
  // Follows block B back from op End to what sets the register.  The ways into
  // the block ask on where nothing in it does.
  const auto Follow = [&](size_t B, size_t End) {
    const LowBlock &Block = Blocks[B];
    for (size_t I = End; I-- > 0;) {
      const LowOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        if (Op.NumInputs && Op.Inputs[0].isConst())
          Result.From.insert(Op.Inputs[0].Offset);
        return;
      }
      const NdVar &Set = Op.Output;
      if (Set.isReg() && Set.Offset < Register.Offset + Register.Size &&
          Register.Offset < Set.Offset + Set.Size) {
        Result.Possible &= !loadsVector(Block.Ops, I);
        return;
      }
    }
    Result.Entered |= B == 0;
    for (const int Id : Block.Preds) {
      const auto Before = Index.indexOf(Id);
      if (!Before) {
        Complete = false;
        return;
      }
      if (!Queued.test(*Before)) {
        Queued.set(*Before);
        Work.push_back(*Before);
      }
    }
  };
  for (size_t B = 0; B < Blocks.size(); ++B)
    for (size_t I = 0; I < Blocks[B].Ops.size(); ++I) {
      const LowOp &Op = Blocks[B].Ops[I];
      if (Op.Opcode == NdOp::RETURN)
        Follow(B, I);
      else if ((Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) &&
               Op.NumInputs && Op.Inputs[0].isConst() &&
               !Index.startsAt(Op.Inputs[0].Offset))
        Result.From.insert(Op.Inputs[0].Offset);
    }
  while (!Work.empty() && Result.Possible && Complete) {
    const size_t B = Work.pop_back_val();
    Follow(B, Blocks[B].Ops.size());
  }
  if (!Complete)
    return std::nullopt;
  return Result;
}

} // namespace neverd
