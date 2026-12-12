//===- GoResultValues.h - Values for Go result projection -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Fresh MedIR values and addresses for caller-owned Go results.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_ABI_GORESULTVALUES_H
#define NEVERD_LIB_IR_MED_ABI_GORESULTVALUES_H

#include "neverd/ir/med/MedIR.h"

#include <algorithm>

namespace neverd::go_result_detail {

/// The next unused value id and SSA version of \p Func.
struct FreshValues {
  int Id = 1;
  int Version = 1;

  explicit FreshValues(const MedFunc &Func) {
    const auto Bump = [&](const MedVar &V) {
      Id = std::max(Id, V.Id + 1);
      Version = std::max(Version, V.SSAVer + 1);
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const MedOp &Op : Block.Ops) {
        Bump(Op.Output);
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          Bump(Op.Inputs[I]);
      }
      for (const PhiNode &Phi : Block.Phis) {
        Bump(Phi.Output);
        for (const auto &[Pred, Input] : Phi.Args)
          Bump(Input);
      }
    }
    // HighIR keys a value by its id and version alone: one no operation
    // names any more, a parameter or what a call left, keeps them too.
    for (const MedVar &Param : Func.Params)
      Bump(Param);
    for (const MedCallClobber &Clobber : Func.CallClobbers) {
      Bump(Clobber.Value);
      Bump(Clobber.PreservedInput);
    }
  }

  MedVar temporary(Arch A, uint16_t Size) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.TheArch = A;
    V.Id = Id++;
    V.SSAVer = 0;
    V.Size = Size;
    return V;
  }

  MedVar registerValue(Arch A, uint64_t RegOff, uint16_t Size) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = A;
    V.RegOff = RegOff;
    V.Id = Id++;
    V.SSAVer = Version++;
    V.Size = Size;
    return V;
  }
};

/// The address \p Displacement bytes past \p Base, computed by \p Ops.
inline MedVar addressAt(const MedVar &Base, int64_t Displacement, va_t Addr,
                        Arch A, FreshValues &Fresh, std::vector<MedOp> &Ops) {
  if (!Displacement)
    return Base;
  MedOp Add;
  Add.Opcode = NdOp::INT_ADD;
  Add.Addr = Addr;
  Add.Output = Fresh.temporary(A, Base.Size);
  Add.addInput(Base);
  Add.addInput(
      MedVar::makeConst(static_cast<uint64_t>(Displacement), Base.Size));
  Ops.push_back(Add);
  return Ops.back().Output;
}

inline bool isCall(const MedOp &Op) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
}

} // namespace neverd::go_result_detail

#endif // NEVERD_LIB_IR_MED_ABI_GORESULTVALUES_H
