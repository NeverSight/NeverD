//===- ComputedBranchScalars.cpp - Numeric dispatch operands -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bind numeric code-layout arithmetic only when all its uses are local
/// arithmetic or dispatches whose case keys are physical target addresses.
///
//===----------------------------------------------------------------------===//

#include "ComputedBranchScalars.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

bool hasTotalBranchScalarShape(const MedOp &Op) {
  if (!Op.IntrinsicOutputs.empty() || Op.NumInputs > 2 ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.RegistrationRoot != MedOp::RegistrationRootKind::None)
    return false;
  LowOp Shape;
  Shape.Opcode = Op.Opcode;
  Shape.Output = NdVar::tmp(0, Op.Output.Size);
  for (unsigned I = 0; I < Op.NumInputs; ++I) {
    const auto &Input = Op.Inputs[I];
    auto Operand = Input.isConst() ? NdVar::cst(Input.ConstVal, Input.Size)
                                   : NdVar::tmp(I, Input.Size);
    Operand.Provenance = Input.Provenance;
    Shape.addInput(Operand);
  }
  return bool(lowScalarConstantResult(Shape, [](const NdVar &V) {
    return std::optional<uint64_t>{V.isConst() ? V.Offset : 0};
  }));
}

namespace {
// A writable mapping does not prove that slot i still selects target i.
// It also does not change how the machine computes a PC from the bytes it
// fetched. Keep the observed load, not the table index or a relocated PC.
// The switch's ordinary value-dispatch default rejects every other value.
bool kernelOffsetTable(const JumpTable &JT, const LowFunc &Low) {
  const unsigned W = JT.EntrySize;
  return JT.MutatedUnsafe && !JT.AnalysisOnly && !JT.ValueDispatch &&
         Low.UnsafeIndirectBranchAddresses.contains(JT.InsnAddr) &&
         JT.IndexDomainAuthenticated && JT.HasBaseAddr && JT.HasTargetBase &&
         JT.IsRelative && JT.HasDispatchSlotMap && !JT.TwoLevelIndex &&
         !JT.TwoTableSelect && !JT.PreScaledIndex &&
         JT.SuppressibleRelocationSlots.empty() &&
         (W == 1 || W == 2 || W == 4) && JT.IsSigned == (W == 4) &&
         JT.EntryStride == W && JT.AuthenticatedTableLoads.size() == 1 &&
         JT.AuthenticatedTableLoads.front().Size == W &&
         JT.AuthenticatedTableLoads.front().Addr == JT.TableLoadAddr &&
         JT.TableLoadAddr < JT.InsnAddr && JT.InsnAddr < InvalidVA - 4 &&
         ((JT.TableLoadAddr | JT.InsnAddr | JT.TargetBase) & 3) == 0 &&
         !JT.Targets.empty() &&
         JT.Targets.size() <= limits::kMaxJumpTableEntries &&
         JT.Targets.size() == JT.SlotIndices.size();
}

void dispatchOnOffset(JumpTable &JT, const LowOp &Read,
                      const BinaryImage &Img) {
  const unsigned W = JT.EntrySize;
  const size_t N = JT.Targets.size();
  if (Read.Output.Size != W ||
      Read.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      (Read.Opcode != NdOp::LOAD && !lowAArch64AddressLoadShapeIsValid(Read)) ||
      Img.AArch64LinuxKernel->mayPatchInstructions(Img, JT.TableLoadAddr,
                                                   JT.InsnAddr + 4) ||
      Img.hasBytePatchIn(JT.BaseAddr, W * N))
    return;
  const auto *Bytes = Img.readVA(JT.BaseAddr, W * N);
  if (!Bytes)
    return;

  JumpTable Value;
  Value.InsnAddr = JT.InsnAddr;
  Value.ValueDispatch = true;
  Value.MutatedUnsafe = true;
  Value.SelectorUseRefs.push_back({Read.Addr, Read.Seq, Read.Opcode,
                                   JumpTableSelectorUseRef::ValueRole::Output,
                                   0, Read.Output.Size});
  // Compact entries count instructions. A signed word counts bytes.
  // Recheck each physical slot before replacing the copied MedIR record;
  // repeated offsets have one case, in first occurrence order.
  llvm::DenseSet<va_t> Seen;
  Seen.reserve(N);
  for (size_t I = 0; I < N; ++I, Bytes += W) {
    const int64_t Label = W == 4   ? int64_t(readLE<int32_t>(Bytes))
                          : W == 2 ? int64_t(readLE<uint16_t>(Bytes))
                                   : int64_t(*Bytes);
    const int64_t Offset = W == 4 ? Label : Label * 4;
    if (JT.SlotIndices[I] != I || Offset % 4 ||
        (Offset < 0 ? JT.TargetBase < uint64_t(-Offset)
                    : JT.TargetBase >= InvalidVA - uint64_t(Offset)) ||
        JT.TargetBase + Offset != JT.Targets[I])
      return;
    if (Seen.insert(JT.Targets[I]).second) {
      Value.Targets.push_back(JT.Targets[I]);
      Value.CaseLabels.push_back(Label);
    }
  }
  JT = std::move(Value);
}

using Key = std::tuple<MedVar::VarKind, int, int, uint16_t>;
Key key(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer, V.Size}; }

bool physicalTargetSelector(const JumpTable &JT) {
  // A dispatch by value compares what the jump read from the image's slots,
  // which hold its labels as numbers already: no constant of the function
  // needs another coordinate for it.
  if (JT.HasBaseAddr || JT.EntrySize || JT.Targets.empty() ||
      JT.ValueDispatch || JT.Targets.size() != JT.CaseLabels.size() ||
      JT.SelectorUseRefs.size() != 1)
    return false;
  const auto &Ref = JT.SelectorUseRefs.front();
  if (Ref.Addr != JT.InsnAddr || Ref.ExpectedOpcode != NdOp::INDIR_BR ||
      Ref.Role != JumpTableSelectorUseRef::ValueRole::Input || Ref.InputNo)
    return false;
  for (size_t I = 0; I < JT.Targets.size(); ++I)
    if (uint64_t(JT.CaseLabels[I]) != JT.Targets[I])
      return false;
  return true;
}
} // namespace

void bindAArch64KernelOffsets(MedFunc &F, const LowFunc &Low,
                              const BinaryImage &Image) {
  if (Image.IsRelocatable || F.AnalysisOnly || !Low.hasCompleteLiftCoverage())
    return;
  // Arm64 register-indexed reads can be checked address intrinsics. Match
  // the resolver's exact output occurrence, never another register lifetime.
  using Occurrence = std::pair<va_t, int>;
  llvm::SmallDenseMap<Occurrence, const LowOp *, 4> Loads;
  for (const auto &JT : F.JumpTables)
    if (kernelOffsetTable(JT, Low))
      Loads.try_emplace(
          Occurrence{JT.TableLoadAddr, JT.AuthenticatedTableLoads.front().Seq},
          nullptr);
  if (Loads.empty())
    return;
  for (const auto &Block : Low.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::INTRINSIC) {
        auto It = Loads.find({Op.Addr, Op.Seq});
        if (It == Loads.end())
          continue;
        if (It->second)
          Loads.erase(It);
        else
          It->second = &Op;
      }
  for (auto &JT : F.JumpTables)
    if (kernelOffsetTable(JT, Low))
      if (const auto *Read = Loads.lookup(
              {JT.TableLoadAddr, JT.AuthenticatedTableLoads.front().Seq}))
        dispatchOnOffset(JT, *Read, Image);
}

bool preserveComputedBranchScalars(MedFunc &F, const BinaryImage &Image) {
  std::map<va_t, std::pair<JumpTableSelectorUseRef, bool>> Selectors;
  for (const JumpTable &JT : F.JumpTables)
    if (physicalTargetSelector(JT))
      Selectors.emplace(JT.InsnAddr, std::pair{JT.SelectorUseRefs.front(),
                                               JT.OriginalAddressSelector});
  if (Selectors.empty())
    return true;
  if (F.SkippedSSA)
    return false;
  size_t Remaining = limits::kMaxScalarBranchEvidenceWork;
  const auto Spend = [&] {
    if (!Remaining)
      return false;
    --Remaining;
    return true;
  };
  struct Node {
    MedOp *Op = nullptr;
    PhiNode *Phi = nullptr;
  };
  std::map<Key, Node> Definitions;
  std::map<Key, std::vector<Node>> Uses;
  std::set<const MedOp *> Dispatches;
  std::vector<std::pair<MedVar, bool>> Backward;
  for (MedBlock &Block : F.Blocks) {
    for (PhiNode &Phi : Block.Phis) {
      if (!Spend() ||
          !Definitions.emplace(key(Phi.Output), Node{nullptr, &Phi}).second)
        return false;
      for (auto &[Pred, V] : Phi.Args) {
        if (!Spend())
          return false;
        if (!V.isConst())
          Uses[key(V)].push_back({nullptr, &Phi});
      }
    }
    for (MedOp &Op : Block.Ops) {
      if (!Spend())
        return false;
      if (Op.Dead)
        continue;
      if (Op.Output.Size && !Op.Output.isConst() &&
          !Definitions.emplace(key(Op.Output), Node{&Op, nullptr}).second)
        return false;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (!Op.Inputs[I].isConst())
          Uses[key(Op.Inputs[I])].push_back({&Op, nullptr});
      const auto At = Selectors.find(Op.Addr);
      if (At != Selectors.end() && Op.Opcode == NdOp::INDIR_BR &&
          Op.NumInputs == 1 && Op.OriginSeq == At->second.first.Seq &&
          Op.Inputs[0].Size == At->second.first.ExpectedSize) {
        Dispatches.insert(&Op);
        Backward.emplace_back(Op.Inputs[0], At->second.second);
      }
    }
  }
  if (Dispatches.size() != Selectors.size())
    return false;
  std::set<std::pair<Key, bool>> SeenBackward;
  std::set<std::tuple<Key, bool, bool>> SeenForward;
  std::vector<std::tuple<Key, bool, bool>> Forward;
  std::set<MedVar *> Constants;
  bool UnprovedFragment = false;
  const auto Collect = [&](MedVar &V, const MedVar &Output, bool Original,
                           bool Arithmetic) {
    if (!V.isConst()) {
      Backward.emplace_back(V, Original);
      return;
    }
    if (V.Provenance == ConstantAddressProvenance::AddressFragment) {
      UnprovedFragment = true;
      return;
    }
    if (V.Provenance != ConstantAddressProvenance::Scalar &&
        V.Size >= Image.getPointerSize() &&
        (isAddressProvenance(V.Provenance) ||
         Image.getSegmentFor(V.ConstVal))) {
      if (!Original)
        Constants.insert(&V);
      Forward.emplace_back(key(Output), Original, Arithmetic);
    }
  };
  while (!Backward.empty() || !Forward.empty()) {
    while (!Backward.empty()) {
      if (!Spend())
        return false;
      const auto [V, Original] = Backward.back();
      Backward.pop_back();
      if (V.isConst() || !SeenBackward.emplace(key(V), Original).second)
        continue;
      const auto At = Definitions.find(key(V));
      if (At == Definitions.end())
        continue;
      const Node N = At->second;
      if (N.Phi) {
        for (auto &[Pred, Input] : N.Phi->Args) {
          if (!Spend())
            return false;
          Collect(Input, N.Phi->Output, Original, false);
        }
      } else if (hasTotalBranchScalarShape(*N.Op))
        for (unsigned I = 0; I < N.Op->NumInputs; ++I)
          Collect(N.Op->Inputs[I], N.Op->Output, Original,
                  N.Op->Opcode != NdOp::COPY);
    }
    if (Forward.empty())
      break;
    const auto [V, Original, Arithmetic] = Forward.back();
    Forward.pop_back();
    if (!Spend())
      return false;
    if (!SeenForward.emplace(V, Original, Arithmetic).second)
      continue;
    for (const Node &N : Uses[V]) {
      if (!Spend())
        return false;
      if (N.Op && Dispatches.count(N.Op))
        continue;
      if (N.Phi) {
        Forward.emplace_back(key(N.Phi->Output), Original, Arithmetic);
        Backward.emplace_back(N.Phi->Output, Original);
      } else {
        if (!hasTotalBranchScalarShape(*N.Op)) {
          // The original-address projector can duplicate an exact pointer
          // COPY/PHI for the selector while preserving its observable identity.
          // Arithmetic in original code coordinates cannot escape that way:
          // relocated block labels need not retain their byte distances.
          if (!Original || Arithmetic)
            return false;
          continue;
        }
        Forward.emplace_back(key(N.Op->Output), Original,
                             Arithmetic || N.Op->Opcode != NdOp::COPY);
        Backward.emplace_back(N.Op->Output, Original);
      }
    }
  }
  // Publish atomically. A failed closure leaves every pointer occurrence with
  // its original identity and cannot authorize partially numeric arithmetic.
  if (UnprovedFragment)
    return false;
  for (MedVar *V : Constants)
    V->Provenance = ConstantAddressProvenance::Scalar;
  return true;
}
} // namespace neverd
