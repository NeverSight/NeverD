//===- MedReturnArguments.cpp - Incoming register returns ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedReturnArguments.h"

#include "neverd/ir/low/CallRegisterEffects.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

#include <map>
#include <set>
#include <vector>

namespace neverd {

const MedVar *
commonI386HighLiteral(const MedFunc &Func, const MedBlock &Join,
                      const std::map<int, const MedBlock *> &Blocks) {
  if (Func.SkippedSSA || Join.Preds.size() < 2 ||
      !Join.ExceptionalPreds.empty() || Join.isFunctionEntry(Func.Entry))
    return nullptr;
  const auto &TRI = getTargetRegInfo(Arch::X86);
  const unsigned Width = TRI.integerReturnWordBytes();
  auto Overlaps = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size &&
           V.RegOff < TRI.IntReturnReg2 + Width &&
           TRI.IntReturnReg2 < V.RegOff + V.Size;
  };
  const MedVar *Literal = nullptr;
  llvm::SmallVector<int, 8> Pending(Join.Preds.begin(), Join.Preds.end());
  llvm::SmallPtrSet<const MedBlock *, 8> Seen;
  while (!Pending.empty()) {
    auto It = Blocks.find(Pending.pop_back_val());
    if (It == Blocks.end() || It->second == &Join)
      return nullptr;
    const MedBlock &B = *It->second;
    if (!Seen.insert(&B).second)
      continue;
    bool Defined = false;
    for (auto I = B.Ops.rbegin(); I != B.Ops.rend(); ++I) {
      const MedOp &Op = *I;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          !Op.IntrinsicOutputs.empty())
        return nullptr;
      if (!Overlaps(Op.Output) || isRegisterLowView(Op))
        continue;
      if (Literal || Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
          Op.Output.RegOff != TRI.IntReturnReg2 || Op.Output.Size != Width ||
          !Op.Inputs[0].isConst() || Op.Inputs[0].Size != Width)
        return nullptr;
      Literal = &Op.Inputs[0];
      Defined = true;
      break;
    }
    if (Defined)
      continue;
    if (B.isFunctionEntry(Func.Entry) || B.Preds.empty() ||
        !B.ExceptionalPreds.empty() ||
        std::any_of(B.Phis.begin(), B.Phis.end(),
                    [&](const PhiNode &P) { return Overlaps(P.Output); }))
      return nullptr;
    Pending.append(B.Preds.begin(), B.Preds.end());
  }
  return Literal;
}

bool registerUntouchedFromEntry(const MedFunc &Med, const MedBlock &Block,
                                uint64_t Reg, uint16_t Width, Arch TheArch) {
  if (!Width)
    return false;
  auto Overlaps = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size > 0 && V.RegOff < Reg + Width &&
           Reg < V.RegOff + V.Size;
  };
  auto CallKeeps = [&](const MedOp &Op) {
    return Op.PreservesCallerSaved ||
           callPreservesRegisterBytes(TheArch, Op.CallPreservedGPRs, Reg,
                                      Width);
  };
  std::map<int, const MedBlock *> ById;
  for (const MedBlock &Candidate : Med.Blocks)
    ById.emplace(Candidate.Id, &Candidate);
  std::set<int> Seen{Block.Id};
  std::vector<const MedBlock *> Work{&Block};
  bool ReachedEntry = false;
  while (!Work.empty()) {
    const MedBlock &Current = *Work.back();
    Work.pop_back();
    ReachedEntry |= Current.isFunctionEntry(Med.Entry);
    if (!Current.ExceptionalPreds.empty())
      return false;
    for (const PhiNode &Phi : Current.Phis)
      if (Overlaps(Phi.Output))
        return false;
    for (const MedOp &Op : Current.Ops)
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL
              ? !CallKeeps(Op)
              : (Overlaps(Op.Output) && !isIncomingRegisterCopy(Op) &&
                 !isRegisterLowView(Op)))
        return false;
    if (Current.Preds.empty() && !Current.isFunctionEntry(Med.Entry))
      return false;
    for (const int Pred : Current.Preds) {
      const auto It = ById.find(Pred);
      if (It == ById.end())
        return false;
      if (Seen.insert(Pred).second)
        Work.push_back(It->second);
    }
  }
  return ReachedEntry;
}

} // namespace neverd
