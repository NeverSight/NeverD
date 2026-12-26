//===- MedRegisterRecord.cpp - Records calls return in registers ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Making a call return a record of result registers.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedRegisterRecord.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedCallClobber.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

std::pair<int, int> freshMedIdentities(const MedFunc &Func) {
  int NextId = 0, NextVer = 0;
  const auto Bump = [&](const MedVar &V) {
    NextId = std::max(NextId, V.Id + 1);
    NextVer = std::max(NextVer, V.SSAVer + 1);
  };
  for (const auto &B : Func.Blocks) {
    for (const auto &O : B.Ops) {
      Bump(O.Output);
      for (uint8_t K = 0; K < O.NumInputs; ++K)
        Bump(O.Inputs[K]);
    }
    for (const auto &Phi : B.Phis) {
      Bump(Phi.Output);
      for (const auto &A : Phi.Args)
        Bump(A.second);
    }
  }
  for (const MedCallClobber &Clobber : Func.CallClobbers) {
    Bump(Clobber.Value);
    if (Clobber.PreservedPrefixSize > 0)
      Bump(Clobber.PreservedInput);
  }
  return {NextId, NextVer};
}

bool hasVectorEightbyte(const std::vector<MedReturnReg> &Fields,
                        const TargetRegInfo &TRI) {
  return TRI.VectorReturnFieldsAreEightbytes &&
         llvm::any_of(Fields, [](const MedReturnReg &F) { return F.IsFP; });
}

std::vector<MedOp> registerRecordExtracts(
    MedFunc &Func, MedOp &Call, const std::vector<MedReturnReg> &Fields,
    const TargetRegInfo &TRI, int &NextId, int &NextVer, MedVar &First) {
  uint16_t Total = 0;
  for (const auto &F : Fields)
    Total += F.Size ? F.Size : 8;
  const MedVar OrigOut = Call.Output;
  MedVar Tv;
  Tv.Kind = MedVar::Temp;
  Tv.TheArch = TRI.TheArch;
  Tv.Id = NextId++;
  Tv.SSAVer = 0;
  Tv.Size = Total;
  Call.Output = Tv;
  Call.RegisterReturnFields =
      std::make_shared<const std::vector<MedReturnReg>>(Fields);

  const bool WideViews = hasVectorEightbyte(Fields, TRI);
  const auto Clobbered = [&](const MedCallClobber &Clobber,
                             const MedReturnReg &F) {
    return Clobber.CallSiteId == Call.CallSiteId &&
           Clobber.Value.Kind == MedVar::Reg &&
           Clobber.Value.RegOff == F.RegOff &&
           (Clobber.Value.Size <= (F.Size ? F.Size : 8) ||
            (WideViews && F.IsFP && Clobber.PreservedPrefixSize == 0));
  };
  std::vector<MedOp> Extracts, Wide;
  const auto Widen = [&](const MedVar &View, const MedVar &Field) {
    MedOp Op;
    Op.Opcode = NdOp::INT_ZEXT;
    Op.Addr = Call.Addr;
    Op.Output = View;
    Op.addInput(Field);
    Wide.push_back(std::move(Op));
  };
  std::optional<MedVar> FirstField;
  uint16_t Cum = 0;
  for (const auto &F : Fields) {
    const uint16_t Sz = F.Size ? F.Size : 8;
    const bool Written =
        OrigOut.Kind == MedVar::Reg && OrigOut.RegOff == F.RegOff;
    MedVar Out;
    if (Written && OrigOut.Size == Sz) {
      Out = OrigOut;
    } else {
      Out.Kind = MedVar::Reg;
      Out.TheArch = TRI.TheArch;
      Out.RegOff = F.RegOff;
      Out.Id = NextId++;
      Out.SSAVer = NextVer++;
      Out.Size = Sz;
    }
    if (WideViews && Written && OrigOut.Size > Sz) {
      if (F.IsFP)
        Widen(OrigOut, Out);
      else
        keepReplacedCallOutput(Func, Call, OrigOut);
    }
    for (const MedCallClobber &Clobber : Func.CallClobbers) {
      if (!Clobbered(Clobber, F))
        continue;
      if (Clobber.Value.Size > Sz) {
        Widen(Clobber.Value, Out);
        continue;
      }
      MedOp View;
      View.Opcode = NdOp::SUBBYTES;
      View.Addr = Call.Addr;
      View.Output = Clobber.Value;
      View.addInput(Tv);
      View.addInput(MedVar::makeConst(Cum, TRI.PointerSize));
      Extracts.push_back(View);
    }
    MedOp Ex;
    Ex.Opcode = NdOp::SUBBYTES;
    Ex.Addr = Call.Addr;
    Ex.Output = Out;
    Ex.addInput(Tv);
    Ex.addInput(MedVar::makeConst(Cum, TRI.PointerSize));
    Extracts.push_back(Ex);
    if (!FirstField)
      FirstField = Out;
    Cum += Sz;
  }
  llvm::erase_if(Func.CallClobbers, [&](const MedCallClobber &Clobber) {
    return llvm::any_of(
        Fields, [&](const MedReturnReg &F) { return Clobbered(Clobber, F); });
  });
  First = FirstField.value_or(MedVar{});
  Extracts.insert(Extracts.end(), std::make_move_iterator(Wide.begin()),
                  std::make_move_iterator(Wide.end()));
  return Extracts;
}

std::vector<MedOp> registerRecordViews(MedFunc &Func, const MedOp &Call,
                                       const TargetRegInfo &TRI, int &NextId) {
  std::vector<MedOp> Views;
  if (!Call.RegisterReturnFields || Call.Output.Kind != MedVar::Temp)
    return Views;
  const auto Take = [&](const MedVar &Into, uint16_t At) {
    MedOp Op;
    Op.Opcode = NdOp::SUBBYTES;
    Op.Addr = Call.Addr;
    Op.Output = Into;
    Op.addInput(Call.Output);
    Op.addInput(MedVar::makeConst(At, TRI.PointerSize));
    Views.push_back(std::move(Op));
  };
  llvm::erase_if(Func.CallClobbers, [&](const MedCallClobber &Clobber) {
    const MedVar &View = Clobber.Value;
    if (Clobber.CallSiteId != Call.CallSiteId || View.Kind != MedVar::Reg ||
        Clobber.PreservedPrefixSize)
      return false;
    uint16_t At = 0;
    for (const MedReturnReg &F : *Call.RegisterReturnFields) {
      const uint16_t Bytes = F.Size ? F.Size : 8;
      if (F.IsFP || F.RegOff != View.RegOff) {
        At += Bytes;
        continue;
      }
      if (View.Size <= Bytes) {
        Take(View, At);
        return true;
      }
      MedVar Field;
      Field.Kind = MedVar::Temp;
      Field.TheArch = TRI.TheArch;
      Field.Id = NextId++;
      Field.SSAVer = 0;
      Field.Size = Bytes;
      Take(Field, At);
      MedOp Extend;
      Extend.Opcode = NdOp::INT_ZEXT;
      Extend.Addr = Call.Addr;
      Extend.Output = View;
      Extend.addInput(Field);
      Views.push_back(std::move(Extend));
      return true;
    }
    return false;
  });
  return Views;
}

} // namespace neverd
