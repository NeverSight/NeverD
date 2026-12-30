//===- I386GOTData.h - Linked GOT-relative data addresses -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A get-PC thunk, the add that establishes the GOT, then an LEA of a
/// GOTOFF symbol. Bind that LEA before constant propagation turns the
/// complete address into a scalar index term.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_X86_I386GOTDATA_H
#define NEVERD_LIB_IR_MED_X86_I386GOTDATA_H

#include "neverd/Common.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/DenseMap.h"

#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

namespace neverd::x86 {

inline void bindI386GotData(MedFunc &Func, const LowFunc &Low,
                            const BinaryImage &Image) {
  if (Func.SkippedSSA || Low.I386GetPcOccurrences.empty() ||
      Image.ExactDataObjects.empty())
    return;
  const auto GOT = Image.linkedI386GlobalOffsetTable();
  if (!GOT)
    return;
  // A thunk is a COPY of its return address. A call/pop has a different
  // witness and retains its own reaching-store proof.
  std::map<va_t, const I386GetPcOccurrence *> Calls;
  for (const auto &PC : Low.I386GetPcOccurrences)
    if (PC.InstructionAddr != InvalidVA && PC.OpSeq >= 0 &&
        PC.InstructionAddr == PC.CallInstructionAddr &&
        PC.OutputOpcode == NdOp::COPY && PC.OutputWitness.isReg() &&
        PC.OutputWitness.Size == 4 && PC.InputWitness.isConst() &&
        PC.InputWitness.Size == 4 && PC.InputWitness.Offset == PC.PCValue) {
      if (!Calls.emplace(PC.InstructionAddr, &PC).second)
        return;
    }
  if (Calls.empty())
    return;

  using Key = std::tuple<int, int, int, uint16_t>;
  const auto Identity = [](const MedVar &V) -> Key {
    return {V.Kind, V.Id, V.SSAVer, V.Size};
  };
  std::map<va_t, std::vector<MedOp *>> Candidates;
  for (auto &Block : Func.Blocks) {
    llvm::DenseMap<Key, const MedOp *> Defs;
    const auto Def = [&](const MedVar &V, NdOp Opcode, unsigned Arity) {
      const auto It = Defs.find(Identity(V));
      const MedOp *Op = It == Defs.end() ? nullptr : It->second;
      return Op && Op->Opcode == Opcode && Op->NumInputs == Arity ? Op
                                                                  : nullptr;
    };
    const auto Add = [&](const MedVar &V) -> const MedOp * {
      const auto *Op = Def(V, NdOp::INT_ADD, 2);
      if (!Op || V.Size != 4 || Op->Inputs[0].Size != 4 ||
          !Op->Inputs[1].isConst() || Op->Inputs[1].Size != 4 ||
          Op->Inputs[1].Provenance != ConstantAddressProvenance::Scalar)
        return nullptr;
      return Op;
    };
    for (auto &Op : Block.Ops) {
      if (Op.Dead || !Op.Output.Size || Op.Output.Id < 0 ||
          Op.RegistrationRoot != MedOp::RegistrationRootKind::None ||
          Op.SourceCallHint || !Op.IntrinsicOutputs.empty() ||
          (Defs.empty() && !Calls.count(Op.Addr)))
        continue;
      const auto [ItDef, Inserted] = Defs.try_emplace(Identity(Op.Output), &Op);
      if (!Inserted) {
        ItDef->second = nullptr;
        continue;
      }
      if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
          Op.Output.Kind != MedVar::Reg || Op.Output.Size != 4 ||
          Op.Inputs[0].Size != 4)
        continue;
      // i386 LEA takes the low word of the zero-extended effective address.
      const auto *LowWord = Def(Op.Inputs[0], NdOp::SUBBYTES, 2);
      if (!LowWord || LowWord->Addr != Op.Addr ||
          !LowWord->Inputs[1].isConst() || LowWord->Inputs[1].ConstVal)
        continue;
      const auto *Wide = Def(LowWord->Inputs[0], NdOp::INT_ZEXT, 1);
      if (!Wide || Wide->Addr != Op.Addr || Wide->Output.Size != 8)
        continue;
      const auto *Sum = Add(Wide->Inputs[0]);
      if (!Sum || Sum->Addr != Op.Addr)
        continue;
      const auto *Base = Def(Sum->Inputs[0], NdOp::COPY, 1);
      if (!Base || Base->Addr != Op.Addr)
        continue;
      const auto *Adjust = Add(Base->Inputs[0]);
      if (!Adjust)
        continue;
      const auto *Origin = Def(Adjust->Inputs[0], NdOp::COPY, 1);
      if (!Origin || !Origin->Inputs[0].isConst() ||
          isAddressProvenance(Origin->Inputs[0].Provenance))
        continue;
      const auto It = Calls.find(Origin->Addr);
      if (It == Calls.end())
        continue;
      const auto &PC = *It->second;
      if (Origin->OriginSeq != PC.OpSeq || Origin->Output.Kind != MedVar::Reg ||
          Origin->Output.RegOff != PC.OutputWitness.Offset ||
          Origin->Inputs[0].Size != 4 ||
          Origin->Inputs[0].ConstVal != PC.PCValue ||
          Adjust->Addr != PC.PCValue ||
          uint32_t(PC.PCValue + Adjust->Inputs[1].ConstVal) != *GOT)
        continue;
      const va_t Address = uint32_t(*GOT + Sum->Inputs[1].ConstVal);
      const auto *Sec = Image.getSectionFor(Address);
      if (Address != *GOT && Sec && !Sec->isExecutable() && !Sec->isWritable())
        Candidates[Address].push_back(&Op);
    }
  }
  // The loader records only defined STT_OBJECTs contained in an allocated
  // section. Check them once for all matching LEAs in this function.
  if (Candidates.empty())
    return;
  for (const auto &Object : Image.ExactDataObjects) {
    if (!Object.Size ||
        Object.Evidence != ExactDataObjectEvidence::ELFObjectSymbol)
      continue;
    const auto It = Candidates.find(Object.Base);
    if (It == Candidates.end())
      continue;
    for (auto *Op : It->second)
      Op->Inputs[0] = MedVar::makeConst(
          Object.Base, 4, ConstantAddressProvenance::DataAddress, Object.Base);
    Candidates.erase(It);
    if (Candidates.empty())
      return;
  }
}

} // namespace neverd::x86

#endif // NEVERD_LIB_IR_MED_X86_I386GOTDATA_H
