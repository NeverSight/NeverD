//===- LowMaskedMerges.cpp - Partial register writes in full ones ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/LowMaskedMerges.h"

#include <algorithm>

namespace neverd {

void findMaskedMerges(const LowBlock &Block, std::map<size_t, uint8_t> &Writes,
                      std::set<size_t> &Reads) {
  auto Same = [](const NdVar &A, const NdVar &B) {
    return A.Space == B.Space && A.Offset == B.Offset && A.Size == B.Size;
  };
  for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
    const size_t First = Boundary.FirstOp;
    const size_t End =
        std::min<size_t>(First + Boundary.OpCount, Block.Ops.size());
    for (size_t I = First; I < End; ++I) {
      const LowOp &And = Block.Ops[I];
      if (And.Opcode != NdOp::INT_AND || And.NumInputs != 2 ||
          !And.Output.isTemp() || !And.Inputs[0].isReg() ||
          !And.Inputs[1].isConst() || And.Inputs[0].Offset % 8 != 0)
        continue;
      const NdVar &Reg = And.Inputs[0];
      const unsigned Width = Reg.Size;
      if (Width < 2 || Width > 8 || And.Output.Size != Width)
        continue;
      const uint64_t All =
          Width == 8 ? ~uint64_t{0} : (uint64_t{1} << (Width * 8)) - 1;
      const uint64_t Mask = And.Inputs[1].Offset & All;
      unsigned Low = 0;
      while (Low < Width && ((Mask >> (Low * 8)) & 0xFF) == 0)
        ++Low;
      if (Low == 0 || Low >= Width ||
          (Mask | ((uint64_t{1} << (Low * 8)) - 1)) != All)
        continue;
      // The first OR of t, and the copy of its result back into R.
      size_t Or = End, Copy = End;
      for (size_t J = I + 1; J < End && Or == End; ++J) {
        const LowOp &Op = Block.Ops[J];
        if (Op.Opcode == NdOp::INT_OR && Op.NumInputs == 2 &&
            Op.Output.isTemp() && Op.Output.Size == Width &&
            (Same(Op.Inputs[0], And.Output) || Same(Op.Inputs[1], And.Output)))
          Or = J;
      }
      for (size_t K = Or + 1; K < End && Copy == End; ++K) {
        const LowOp &Op = Block.Ops[K];
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Same(Op.Inputs[0], Block.Ops[Or].Output) && Same(Op.Output, Reg))
          Copy = K;
      }
      if (Copy == End)
        continue;
      // Nothing else in the instruction reads t or u or writes R meanwhile.
      bool Clean = true;
      for (size_t J = First; J < End && Clean; ++J) {
        const LowOp &Op = Block.Ops[J];
        for (uint8_t In = 0; In < Op.NumInputs; ++In)
          Clean &= (J == Or || !Same(Op.Inputs[In], And.Output)) &&
                   (J == Copy || !Same(Op.Inputs[In], Block.Ops[Or].Output));
        if (J > I && J < Copy && Op.Output.isReg() &&
            Op.Output.Offset / 8 == Reg.Offset / 8)
          Clean = false;
      }
      if (!Clean)
        continue;
      Reads.insert(I);
      Writes[Copy] = static_cast<uint8_t>(Low);
    }
  }
}

} // namespace neverd
