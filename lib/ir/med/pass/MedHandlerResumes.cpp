//===- MedHandlerResumes.cpp - Where handlers resume a function -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Splits the runtime's entries for termination handlers from the blocks they
/// lead to, and removes the PHIs that merge nothing afterwards.
///
//===----------------------------------------------------------------------===//

#include "MedHandlerResumes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Sequence.h"

#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

void splitSEHHandlerResumes(MedFunc &Func) {
  if (Func.SEHHandlerUnwindTargets.empty())
    return;
  const size_t Count = Func.Blocks.size();
  // The function's own entry stays without a predecessor.
  for (size_t B = 1; B < Count; ++B) {
    if (!Func.SEHHandlerUnwindTargets.count(Func.Blocks[B].StartAddr))
      continue;
    MedBlock Resume;
    Resume.Id = static_cast<int>(Func.Blocks.size());
    Resume.Role = MedBlockRole::HandlerResume;
    // It holds no instruction; an address would alias the block's label and
    // block lookups.
    Resume.StartAddr = InvalidVA;
    Resume.EndAddr = InvalidVA;
    Resume.Succs.push_back(static_cast<int>(B));
    Func.Blocks[B].Preds.push_back(Resume.Id);
    Func.Blocks.push_back(std::move(Resume));
  }
}

void foldSEHHandlerResumeJoins(MedFunc &Func) {
  using Name = std::pair<int, int>;
  const auto NameOf = [](const MedVar &V) { return Name{V.Id, V.SSAVer}; };
  // By the name a resume block gives a register, the one it restores there.
  std::map<Name, MedVar> Restored;
  std::vector<int> Joins;
  for (const MedBlock &Block : Func.Blocks) {
    if (Block.Role != MedBlockRole::HandlerResume)
      continue;
    Joins.push_back(Block.Succs.front());
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Id == Op.Output.Id)
        Restored.emplace(NameOf(Op.Output), Op.Inputs[0]);
  }
  if (Joins.empty())
    return;
  // The PHIs that read each name, and those still to look at.
  struct Join {
    MedBlock *Block;
    size_t Index;
  };
  std::map<Name, std::vector<Join>> Readers;
  for (MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Phis.size(); ++I)
      for (const auto &Arm : Block.Phis[I].Args)
        if (Arm.second.Id >= 0)
          Readers[NameOf(Arm.second)].push_back({&Block, I});
  std::vector<Join> Work;
  std::map<Name, MedVar> Folded;
  for (int B : Joins)
    for (size_t I = 0; I < Func.Blocks[B].Phis.size(); ++I)
      Work.push_back({&Func.Blocks[B], I});
  const auto Resolve = [&](MedVar V) {
    for (auto At = Folded.find(NameOf(V)); At != Folded.end();
         At = Folded.find(NameOf(V)))
      V = At->second;
    return V;
  };
  while (!Work.empty()) {
    const Join At = Work.back();
    Work.pop_back();
    const PhiNode &Phi = At.Block->Phis[At.Index];
    if (Phi.ExceptionalEntry || Phi.Output.Id < 0 ||
        Folded.count(NameOf(Phi.Output)))
      continue;
    std::optional<MedVar> One;
    const bool Same = llvm::all_of(Phi.Args, [&](const auto &Arm) {
      MedVar V = Resolve(Arm.second);
      if (const auto Source = Restored.find(NameOf(V));
          Source != Restored.end())
        V = Resolve(Source->second);
      if (V.Id < 0 || V.Kind != Phi.Output.Kind || V.Size != Phi.Output.Size)
        return false;
      if (V == Phi.Output)
        return true;
      if (One && *One != V)
        return false;
      One = V;
      return true;
    });
    if (!Same || !One)
      continue;
    Folded.emplace(NameOf(Phi.Output), *One);
    if (const auto Users = Readers.find(NameOf(Phi.Output));
        Users != Readers.end())
      llvm::append_range(Work, Users->second);
  }
  for (int B : Joins) {
    MedBlock &Block = Func.Blocks[B];
    if (Block.Ops.empty() || Block.Ops.front().Output.Id < 0)
      continue;
    const MedOp &First = Block.Ops.front();
    std::erase_if(Block.Phis, [&](const PhiNode &Phi) {
      return Phi.Output.Id == First.Output.Id && !Phi.ExceptionalEntry &&
             llvm::none_of(
                 llvm::seq<unsigned>(First.NumInputs),
                 [&](unsigned I) { return First.Inputs[I] == Phi.Output; });
    });
  }
  if (Folded.empty())
    return;
  const auto Rename = [&](MedVar &V) {
    if (V.Id >= 0)
      V = Resolve(V);
  };
  for (MedBlock &Block : Func.Blocks) {
    std::erase_if(Block.Phis, [&](const PhiNode &Phi) {
      return Folded.count(NameOf(Phi.Output)) != 0;
    });
    for (PhiNode &Phi : Block.Phis) {
      for (auto &Arm : Phi.Args)
        Rename(Arm.second);
      if (Phi.ExceptionalEntry)
        Rename(*Phi.ExceptionalEntry);
    }
    for (MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Rename(Op.Inputs[I]);
  }
  for (MedCallClobber &Clobber : Func.CallClobbers)
    Rename(Clobber.PreservedInput);
}

} // namespace neverd
