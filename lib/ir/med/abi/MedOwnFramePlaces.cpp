//===- MedOwnFramePlaces.cpp - Frame words a function uses itself ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedOwnFramePlaces.h"

#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"

using namespace neverd;

OwnFramePlaces::OwnFramePlaces(
    const MedFunc &Func, const TargetRegInfo &TRI,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> PlaceOf) {
  const auto Use = [&](const MedVar &Address) {
    if (const auto At = PlaceOf(Address))
      Offsets.push_back(*At);
  };
  const auto IsOwnLoad = [&](llvm::ArrayRef<MedOp> Ops, size_t Load) {
    for (size_t I = Load + 1; I < Ops.size() && Ops[I].Addr == Ops[Load].Addr;
         ++I) {
      const MedOp &Op = Ops[I];
      if (Op.Opcode == NdOp::STORE &&
          PlaceOf(Op.Inputs[0]) == PlaceOf(Ops[Load].Inputs[0]))
        return false;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        for (uint8_t K = 1; K < Op.NumInputs; ++K)
          if (Op.Inputs[K] == Ops[Load].Output)
            return false;
    }
    return true;
  };
  for (const MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::LOAD) {
        if (IsOwnLoad(Block.Ops, I))
          Use(Op.Inputs[0]);
      } else if (Op.Opcode == NdOp::STORE) {
        Use(Op.Inputs[1]);
      } else if (Op.Output.Kind == MedVar::Reg &&
                 !TRI.isStackPointer(Op.Output.RegOff)) {
        Use(Op.Output);
      }
    }
  llvm::sort(Offsets);
}

bool OwnFramePlaces::anyIn(int64_t Offset, int64_t Bytes) const {
  const auto It = llvm::lower_bound(Offsets, Offset);
  return It != Offsets.end() && *It - Offset < Bytes;
}
