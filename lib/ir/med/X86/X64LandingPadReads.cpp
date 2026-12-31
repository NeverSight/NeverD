//===- X64LandingPadReads.cpp - Preserved values on faults ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Find preserved register writes that can follow a fault in the same
/// protected block. A load can itself overwrite the register on success.
///
//===----------------------------------------------------------------------===//

#include "X64LandingPadReads.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/MedIR.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace neverd {

void X64LandingPadReads::collect(const MedFunc &Func, const TargetRegInfo &TRI,
                                 BinaryFormat Format) {
  for (const MedBlock &Block : Func.Blocks) {
    if (Block.ExceptionalSuccs.empty())
      continue;
    const auto &Ops = Block.Ops;
    size_t First = Ops.size(), Last = 0;
    for (size_t I = 0; I < Ops.size(); ++I) {
      if (!opcodeMayRaise(Ops[I].Opcode))
        continue;
      if (First == Ops.size())
        First = I;
      Last = I;
    }
    if (First == Ops.size())
      continue;

    // One instruction may lower to several operations. None of its outputs
    // reaches the pad if the instruction faults.
    while (First && Ops[First - 1].Addr == Ops[First].Addr)
      --First;
    while (Last && Ops[Last - 1].Addr == Ops[Last].Addr)
      --Last;
    Source At{Ops[First].Addr, {}, {}};
    for (size_t I = Ops.size(); I-- > 0;) {
      if (I < First && At.Reads.empty())
        break;
      const auto Write = [&](const MedVar &V) {
        if (V.Kind != MedVar::Reg || V.Id < 0 || !V.Size)
          return;
        if (I < First) {
          if (auto It = At.Reads.find(V.Id); It != At.Reads.end())
            It->second.DefinedBefore = true;
          return;
        }
        if (TRI.isGeneralReg(V.RegOff) && !TRI.isStackPointer(V.RegOff) &&
            TRI.isCallPreserved(V.RegOff, V.Size, Format))
          At.Reads[V.Id].Ambiguous |= I < Last;
      };
      Write(Ops[I].Output);
      for (const MedVar &V : Ops[I].IntrinsicOutputs)
        Write(V);
    }
    if (At.Reads.empty())
      continue;
    for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
      At.FaultOnly.emplace(Edge.BlockId, true);
    for (int Succ : Block.Succs)
      if (auto It = At.FaultOnly.find(Succ); It != At.FaultOnly.end())
        It->second = false;
    Sources.emplace(Block.Id, std::move(At));
  }
}

X64LandingPadReads::Source *X64LandingPadReads::source(int Block) {
  const auto It = Sources.find(Block);
  return It == Sources.end() ? nullptr : &It->second;
}

const X64LandingPadReads::Read *X64LandingPadReads::read(int From, int To,
                                                         int Id) const {
  const auto It = Sources.find(From);
  if (It == Sources.end())
    return nullptr;
  const auto Pad = It->second.FaultOnly.find(To);
  if (Pad == It->second.FaultOnly.end())
    return nullptr;
  const auto V = It->second.Reads.find(Id);
  if (V == It->second.Reads.end())
    return nullptr;
  // SSA stores one argument per predecessor. An ordinary edge from the
  // same block would carry the later write in that very same argument.
  static constexpr Read Shared{false, true, std::nullopt};
  return Pad->second ? &V->second : &Shared;
}

// An exceptional edge has no ordinary branch on which to place a PHI copy.
// With only one incoming value its definition belongs at the pad itself.
void X64LandingPadReads::lowerSingleInputs(MedFunc &Func) const {
  for (MedBlock &Block : Func.Blocks) {
    if (Block.ExceptionalPreds.empty() || Block.Phis.empty())
      continue;
    std::vector<MedOp> Copies;
    std::erase_if(Block.Phis, [&](const PhiNode &Phi) {
      if (Phi.ExceptionalEntry || Phi.Args.size() != 1 ||
          !read(Phi.Args.front().first, Block.Id, Phi.Output.Id))
        return false;
      MedOp &Copy = Copies.emplace_back();
      Copy.Opcode = NdOp::COPY;
      Copy.Addr = Block.StartAddr;
      Copy.Output = Phi.Output;
      Copy.addInput(Phi.Args.front().second);
      return true;
    });
    if (!Copies.empty())
      Block.Ops.insert(Block.Ops.begin(), Copies.begin(), Copies.end());
  }
}

} // namespace neverd
