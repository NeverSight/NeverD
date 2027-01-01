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

const MedVar *i386PairLoadBase(llvm::ArrayRef<MedOp> Ops, const MedVar &Low,
                               const MedVar &High) {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  const auto Word = TRI.integerReturnWordBytes();
  auto Def = [&](const MedVar &V) -> const MedOp * {
    if (V.Kind != MedVar::Temp || V.Id < 0)
      return nullptr;
    for (const auto &Op : Ops)
      if (Op.Output == V && Op.Output.Size == V.Size)
        return &Op;
    return nullptr;
  };
  auto Address = [&](const MedVar &V) -> const MedVar * {
    const auto *Read = Def(V);
    if (!Read || Read->Opcode != NdOp::LOAD || Read->NumInputs != 1 ||
        V.Size != Word ||
        Read->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return nullptr;
    const auto &Addr = Read->Inputs[0];
    if (Addr.Size == Word)
      return &Addr;
    const auto *Wide = Def(Addr);
    return Wide && Wide->Opcode == NdOp::INT_ZEXT && Wide->NumInputs == 1 &&
                   Wide->Inputs[0].Size == Word && Addr.Size > Word
               ? &Wide->Inputs[0]
               : nullptr;
  };
  const auto *Base = Address(Low);
  if (!Base || Base->Kind != MedVar::Reg || Base->Id < 0 ||
      TRI.isFrameReg(Base->RegOff))
    return nullptr;
  const auto *Next = Address(High);
  const auto *Add = Next ? Def(*Next) : nullptr;
  if (!Add || Add->Opcode != NdOp::INT_ADD || Add->NumInputs != 2 ||
      Add->Inputs[0] != *Base || Add->Inputs[0].Size != Word ||
      !Add->Inputs[1].isConst() || Add->Inputs[1].ConstVal != Word)
    return nullptr;
  return Base;
}

namespace {

const MedVar *commonHighWord(const MedFunc &Func, const MedBlock &Join,
                             const std::map<int, const MedBlock *> &Blocks,
                             const MedVar *Low) {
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
  const MedVar *High = nullptr;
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
      if (High || Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
          Op.Output.RegOff != TRI.IntReturnReg2 || Op.Output.Size != Width ||
          Op.Inputs[0].Size != Width)
        return nullptr;
      if (!Op.Inputs[0].isConst() &&
          (!Low || !i386PairLoadBase(B.Ops, *Low, Op.Inputs[0])))
        return nullptr;
      High = &Op.Inputs[0];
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
  return High;
}

} // namespace

const MedVar *
commonI386HighLiteral(const MedFunc &Func, const MedBlock &Join,
                      const std::map<int, const MedBlock *> &Blocks) {
  return commonHighWord(Func, Join, Blocks, nullptr);
}

const MedVar *commonI386HighWord(const MedFunc &Func, const MedBlock &Join,
                                 const std::map<int, const MedBlock *> &Blocks,
                                 const MedOp &Return) {
  return commonHighWord(Func, Join, Blocks,
                        Return.NumInputs == 1 ? &Return.Inputs[0] : nullptr);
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
