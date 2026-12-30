//===- I386GOTData.h - Linked GOT-relative data addresses -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind an i386 GOT-relative LEA or indexed memory operand while the
/// definition of the GOT register is still available in SSA.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_X86_I386GOTDATA_H
#define NEVERD_LIB_IR_MED_X86_I386GOTDATA_H

#include "neverd/Common.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/object/SectionNames.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

namespace neverd::x86 {

/// Clang can spill the GOT, branch on the index and reload the saved word
/// only on the non-null path. Accept an exact private word after a direct
/// save, in that block or its single-predecessor successor. A call, another
/// write or an independent entry ends the proof.
inline llvm::DenseSet<const MedOp *>
savedI386GotLoads(const MedFunc &Func,
                  llvm::function_ref<bool(const MedVar &)> IsGotSum) {
  EntryStackOffsetProof Stack(Func, Arch::X86, BinaryFormat::ELF,
                              Func.EntryKind);
  const auto Barrier = [](const MedOp &Op) {
    return Op.SourceCallHint || Op.Opcode == NdOp::CALL ||
           Op.Opcode == NdOp::INDIR_CALL ||
           Op.MemoryOrdering != NdMemoryOrdering::None ||
           Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
           (Op.Opcode != NdOp::LOAD &&
            opcodeSupportsMemoryAddressSpace(Op.Opcode));
  };
  llvm::DenseMap<const MedOp *, int64_t> Saves;
  llvm::DenseMap<int, const MedOp *> Last;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Dead || !Barrier(Op))
        continue;
      Last[Block.Id] = &Op;
      if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 || Op.SourceCallHint ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !IsGotSum(Op.Inputs[1]))
        continue;
      if (auto Offset = Stack.offset(Op.Inputs[0]);
          Offset && *Offset <= -int64_t(Op.Inputs[1].Size))
        Saves[&Op] = *Offset;
    }

  llvm::DenseSet<const MedOp *> Loads;
  if (Saves.empty())
    return Loads;
  for (const auto &Block : Func.Blocks) {
    const MedOp *Write = nullptr;
    if (!Block.isFunctionEntry(Func.Entry) && !Block.isRuntimeEntry() &&
        Block.Preds.size() == 1 && Block.Preds.front() != Block.Id)
      Write = Last.lookup(Block.Preds.front());
    for (const auto &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (Barrier(Op))
        Write = &Op;
      if (!Write || Op.Opcode != NdOp::LOAD || Op.NumInputs != 1 ||
          Op.Output.Size != 4)
        continue;
      const auto Saved = Saves.find(Write);
      if (Saved != Saves.end() && Stack.offset(Op.Inputs[0]) == Saved->second)
        Loads.insert(&Op);
    }
  }
  return Loads;
}

inline void bindI386GotData(MedFunc &Func, const LowFunc &Low,
                            const BinaryImage &Image, va_t GOT) {
  if (Func.SkippedSSA)
    return;
  // A thunk is a COPY of its return address. A call/pop has a separate
  // model bound to the authenticated POP's SSA output.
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
  if (Calls.empty() && Func.I386GetPcModels.empty())
    return;

  using Key = std::tuple<int, int, int, uint16_t>;
  const auto Identity = [](const MedVar &V) -> Key {
    return {V.Kind, V.Id, V.SSAVer, V.Size};
  };
  llvm::DenseMap<Key, MedOp *> Defs;
  for (auto &Block : Func.Blocks)
    for (auto &Op : Block.Ops) {
      if (Op.Dead || (Op.Output.Size != 4 && Op.Output.Size != 8) ||
          Op.Output.Id < 0)
        continue;
      const auto [It, Unique] = Defs.try_emplace(Identity(Op.Output), &Op);
      if (!Unique)
        It->second = nullptr;
    }
  const auto Def = [&](const MedVar &V, NdOp Opcode, unsigned Arity) {
    const auto It = Defs.find(Identity(V));
    MedOp *Op = It == Defs.end() ? nullptr : It->second;
    return Op && Op->Opcode == Opcode && Op->NumInputs == Arity &&
                   Op->RegistrationRoot == MedOp::RegistrationRootKind::None &&
                   !Op->SourceCallHint && Op->IntrinsicOutputs.empty()
               ? Op
               : nullptr;
  };
  const auto IsGotSum = [&](const MedVar &V) {
    const auto *Adjust = Def(V, NdOp::INT_ADD, 2);
    if (!Adjust || V.Size != 4 || Adjust->Inputs[0].Size != 4 ||
        !Adjust->Inputs[1].isConst() || Adjust->Inputs[1].Size != 4 ||
        Adjust->Inputs[1].Provenance != ConstantAddressProvenance::Scalar)
      return false;
    const auto *Origin = Def(Adjust->Inputs[0], NdOp::COPY, 1);
    if (!Origin || Origin->Output.Kind != MedVar::Reg)
      return false;
    const uint32_t Delta = Adjust->Inputs[1].ConstVal;
    for (const auto &Pop : Func.I386GetPcModels)
      if (Identity(Pop.Output) == Identity(Origin->Output))
        return uint32_t(Pop.PCValue + Delta) == GOT;
    const auto It = Calls.find(Origin->Addr);
    if (It == Calls.end())
      return false;
    const auto &PC = *It->second;
    return Origin->OriginSeq == PC.OpSeq &&
           Origin->Output.RegOff == PC.OutputWitness.Offset &&
           Origin->Inputs[0].isConst() && Origin->Inputs[0].Size == 4 &&
           !isAddressProvenance(Origin->Inputs[0].Provenance) &&
           Origin->Inputs[0].ConstVal == PC.PCValue &&
           Adjust->Addr == PC.PCValue && uint32_t(PC.PCValue + Delta) == GOT;
  };

  const auto Reloads = savedI386GotLoads(Func, IsGotSum);
  const auto IsGOT = [&](const MedVar &V) {
    if (IsGotSum(V))
      return true;
    const auto *Copy = Def(V, NdOp::COPY, 1);
    if (Reloads.empty() || !Copy || V.Kind != MedVar::Reg || V.Size != 4)
      return false;
    const auto *Load = Def(Copy->Inputs[0], NdOp::LOAD, 1);
    return Load && Load->Addr == Copy->Addr && Reloads.contains(Load);
  };

  // Check the effective address at its use. LEA narrows the widened
  // address to a register. A segmented operand is not an image pointer.
  const auto AddressSum = [&](MedOp &Use) -> MedOp * {
    if (Use.Dead || !Use.NumInputs || Use.Addr == InvalidVA ||
        Use.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Use.RegistrationRoot != MedOp::RegistrationRootKind::None ||
        Use.SourceCallHint || !Use.IntrinsicOutputs.empty())
      return nullptr;
    const auto *Address = &Use.Inputs[0];
    if (Use.Opcode == NdOp::COPY && Use.NumInputs == 1 &&
        Use.Output.Kind == MedVar::Reg && Use.Output.Size == 4) {
      const auto *LowWord = Def(*Address, NdOp::SUBBYTES, 2);
      if (!LowWord || LowWord->Addr != Use.Addr || Address->Size != 4 ||
          !LowWord->Inputs[1].isConst() || LowWord->Inputs[1].ConstVal)
        return nullptr;
      Address = &LowWord->Inputs[0];
    } else if (Use.Opcode != NdOp::LOAD && Use.Opcode != NdOp::STORE) {
      return nullptr;
    }
    const auto *Wide = Def(*Address, NdOp::INT_ZEXT, 1);
    if (!Wide || Wide->Addr != Use.Addr || Address->Size != 8 ||
        Wide->Inputs[0].Kind != MedVar::Temp || Wide->Inputs[0].Size != 4)
      return nullptr;
    auto *Sum = Def(Wide->Inputs[0], NdOp::INT_ADD, 2);
    if (!Sum || Sum->Addr != Use.Addr || Sum->Inputs[0].Size != 4 ||
        Sum->Inputs[1].Size != 4)
      return nullptr;
    return Sum;
  };

  // Clang can add the GOTOFF displacement to an already indexed register.
  // Only rebase that final add. The earlier sum and its flags can have
  // other users, including a load of an unrelated table.
  const auto SplitIndex = [&](MedOp &Use) -> MedVar {
    if (Use.Output.Kind != MedVar::Reg || Use.Output.Size != 4 ||
        Def(Use.Output, NdOp::INT_ADD, 2) != &Use || Use.Addr == InvalidVA ||
        Use.Inputs[0].Kind != MedVar::Reg || Use.Inputs[0].Size != 4 ||
        Use.Output.RegOff != Use.Inputs[0].RegOff)
      return {};
    const auto &Input = Use.Inputs[0];
    if (auto *Lea = Def(Input, NdOp::COPY, 1)) {
      const auto *Sum = AddressSum(*Lea);
      if (!Sum || Sum->Inputs[1].isConst())
        return {};
      const auto *Base = Def(Sum->Inputs[0], NdOp::COPY, 1);
      if (Base && Base->Addr == Lea->Addr && IsGOT(Base->Inputs[0]))
        return Sum->Inputs[1];
    } else if (const auto *Sum = Def(Input, NdOp::INT_ADD, 2)) {
      const auto &Index = Sum->Inputs[0];
      if (Index.Kind == MedVar::Reg && Index.Size == 4 &&
          Index.RegOff == Input.RegOff && IsGOT(Sum->Inputs[1]) &&
          !IsGOT(Index))
        return Index;
    }
    return {};
  };

  struct Operand {
    MedOp *Op;
    MedVar Index;
  };
  struct Data {
    std::vector<Operand> Uses;
    va_t Owner = InvalidVA;
    bool Ambiguous = false;
    bool ConstantPool = false;
  };
  std::map<va_t, Data> Candidates;
  for (auto &Block : Func.Blocks)
    for (auto &Use : Block.Ops) {
      const bool Split = Use.Opcode == NdOp::INT_ADD;
      auto *Sum = Split ? &Use : AddressSum(Use);
      if (!Sum || Sum->NumInputs != 2 || !Sum->Inputs[1].isConst() ||
          Sum->Inputs[1].Size != 4 ||
          Sum->Inputs[1].Provenance != ConstantAddressProvenance::Scalar)
        continue;
      MedVar Index;
      if (Split) {
        Index = SplitIndex(Use);
        if (!Index.Size)
          continue;
      } else {
        const MedVar *Base = &Sum->Inputs[0];
        if (const auto *Indexed = Def(*Base, NdOp::INT_ADD, 2);
            Indexed && Indexed->Addr == Use.Addr) {
          Base = &Indexed->Inputs[0];
          Index = Indexed->Inputs[1];
          if (Index.Size != 4 || Index.isConst())
            continue;
        } else if (Use.Opcode != NdOp::COPY) {
          continue;
        }
        const auto *Copy = Def(*Base, NdOp::COPY, 1);
        if (!Copy || Copy->Addr != Use.Addr || !IsGOT(Copy->Inputs[0]))
          continue;
      }
      const va_t Address = uint32_t(GOT + Sum->Inputs[1].ConstVal);
      const auto *Sec = Image.getSectionFor(Address);
      if (Address == GOT || !Sec || !Sec->isReadable() || Sec->isExecutable())
        continue;
      auto &Candidate = Candidates[Address];
      Candidate.ConstantPool =
          !Sec->isWritable() && Sec->Name == section_names::elf::Rodata;
      Candidate.Uses.push_back({Index.Size ? Sum : &Use, Index});
    }
  if (Candidates.empty())
    return;
  // Both halves of a table element belong to one object. Do not choose
  // between different overlapping owners according to symbol order.
  for (const auto &Object : Image.ExactDataObjects) {
    if (!Object.Size ||
        Object.Evidence != ExactDataObjectEvidence::ELFObjectSymbol)
      continue;
    for (auto It = Candidates.lower_bound(Object.Base);
         It != Candidates.end() && It->first - Object.Base < Object.Size;
         ++It) {
      auto &Candidate = It->second;
      if (Candidate.Owner != InvalidVA && Candidate.Owner != Object.Base)
        Candidate.Ambiguous = true;
      Candidate.Owner = Object.Base;
    }
  }
  for (const auto &[Address, Candidate] : Candidates) {
    // A merged constant pool needs no symbol. Leave its owner unknown.
    if (Candidate.Ambiguous ||
        (Candidate.Owner == InvalidVA && !Candidate.ConstantPool))
      continue;
    const auto Base = MedVar::makeConst(
        Address, 4, ConstantAddressProvenance::DataAddress, Candidate.Owner);
    for (const auto &[Op, Index] : Candidate.Uses) {
      Op->Inputs[0] = Base;
      if (Index.Size)
        Op->Inputs[1] = Index;
    }
  }
}

} // namespace neverd::x86

#endif // NEVERD_LIB_IR_MED_X86_I386GOTDATA_H
