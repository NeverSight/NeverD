//===- I386StackInteger.cpp - Low bytes of cdecl inputs -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/I386StackInteger.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/SourceFrameAnalysis.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"

#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {
namespace {
using Key = std::tuple<MedVar::VarKind, int, int>;
Key key(const MedVar &Value) { return {Value.Kind, Value.Id, Value.SSAVer}; }

struct Use {
  const MedOp *Op;
  unsigned Index;
};

std::optional<I386StackInteger> extension(const Use &Read, uint16_t Bytes) {
  const auto &Op = *Read.Op;
  const bool Signed = Op.Opcode == NdOp::INT_SEXT;
  if (Read.Index || Op.NumInputs != 1 || Op.Inputs[0].Size != Bytes ||
      (Bytes != 1 && Bytes != 2) || Op.Output.Size != 4 ||
      (!Signed && Op.Opcode != NdOp::INT_ZEXT))
    return std::nullopt;
  return I386StackInteger{static_cast<uint8_t>(Bytes), Signed};
}

struct Access {
  const MedOp *Op;
  int64_t Offset;
  uint16_t Bytes;
};

/// Some compilers load all four bytes, take a low slice, and immediately
/// store it in a smaller home. Require a single store and an exact reload
/// with no other access to any of its bytes.
std::optional<I386StackInteger>
spilledExtension(const Use &Read, const std::map<Key, std::vector<Use>> &Uses,
                 const std::vector<Access> &Memory, size_t &Budget) {
  const auto &Slice = *Read.Op;
  const auto Bytes = Slice.Output.Size;
  if (Read.Index || Slice.Opcode != NdOp::SUBBYTES || Slice.NumInputs != 2 ||
      Slice.Inputs[0].Size != 4 || !Slice.Inputs[1].isConst() ||
      Slice.Inputs[1].ConstVal || (Bytes != 1 && Bytes != 2))
    return std::nullopt;
  auto OnlyUse = [&](const MedVar &Value) -> const Use * {
    auto It = Uses.find(key(Value));
    if (It == Uses.end() || It->second.size() != 1)
      return nullptr;
    const auto &U = It->second.front();
    if (U.Op <= &Slice || U.Op->Inputs[U.Index].Size != Bytes)
      return nullptr;
    return &U;
  };
  const auto *Save = OnlyUse(Slice.Output);
  if (!Save || Save->Index != 1 || Save->Op->Opcode != NdOp::STORE ||
      Save->Op->PrologueSave || Memory.size() > Budget / 2)
    return std::nullopt;
  Budget -= 2 * Memory.size();
  std::optional<int64_t> Home;
  for (const auto &A : Memory)
    if (A.Op == Save->Op)
      Home = A.Offset;
  if (!Home)
    return std::nullopt;
  const MedOp *Reload = nullptr;
  for (const auto &A : Memory) {
    if (A.Op == Save->Op || A.Offset + A.Bytes <= *Home ||
        *Home + Bytes <= A.Offset)
      continue;
    if (A.Op < Save->Op || A.Op->Opcode != NdOp::LOAD || Reload ||
        A.Offset != *Home || A.Bytes != Bytes)
      return std::nullopt;
    Reload = A.Op;
  }
  if (!Reload)
    return std::nullopt;
  const auto *Extend = OnlyUse(Reload->Output);
  return Extend && Extend->Op > Reload ? extension(*Extend, Bytes)
                                       : std::nullopt;
}
} // namespace

std::map<size_t, I386StackInteger>
i386StackIntegerViews(const MedFunc &Func, Arch TheArch, BinaryFormat Format) {
  if (TheArch != Arch::X86 || Format != BinaryFormat::ELF ||
      Func.CC != CallingConv::CDECL || Func.EntryKind != StackEntryKind::Call ||
      Func.CalleePopBytes || Func.IsVariadic || Func.SourceTypeHint ||
      Func.SourceParametersBound || Func.AnalysisOnly || Func.Params.empty() ||
      Func.FrameSize < 0 || Func.Blocks.size() != 1 ||
      !Func.CallInfos.empty() || !Func.CallClobbers.empty() ||
      !Func.MutableStackParamHomes.empty())
    return {};
  const auto &B = Func.Blocks.front();
  if (!B.isFunctionEntry(Func.Entry) || !B.Phis.empty() || !B.Preds.empty() ||
      !B.Succs.empty() || !B.ExceptionalPreds.empty() ||
      !B.ExceptionalSuccs.empty() || B.Ops.empty() ||
      B.Ops.back().Opcode != NdOp::RETURN)
    return {};
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  if (Func.Params.size() > Budget || B.Ops.size() > Budget - Func.Params.size())
    return {};
  Budget -= Func.Params.size() + B.Ops.size();
  const auto Word = getTargetRegInfo(TheArch).PointerSize;
  for (size_t I = 0; I < Func.Params.size(); ++I) {
    const auto &P = Func.Params[I];
    if (P.Kind != MedVar::Param || P.Id != static_cast<int>(I) || P.SSAVer ||
        P.RegOff != kNoParamReg || P.Size != Word)
      return {};
  }
  std::map<Key, std::vector<Use>> Uses;
  std::vector<Access> Memory;
  std::set<Key> Defined;
  EntryStackOffsetProof Offsets(Func, TheArch, Format, Func.EntryKind);
  for (const auto &Op : B.Ops) {
    if (Op.Dead || Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op.IntrinsicOutputs.empty() || Op.NumInputs > Op.Inputs.size() ||
        Op.NumInputs > Budget || Op.Output.Kind == MedVar::Param)
      return {};
    Budget -= Op.NumInputs;
    if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
      const bool Load = Op.Opcode == NdOp::LOAD;
      if (Op.NumInputs != (Load ? 1 : 2))
        return {};
      const auto At = Offsets.offset(Op.Inputs[0]);
      const auto Bytes = Load ? Op.Output.Size : Op.Inputs[1].Size;
      if (!Bytes || !At || *At < -Func.FrameSize || *At > -int64_t(Bytes))
        return {};
      Memory.push_back({&Op, *At, Bytes});
    } else if (&Op != &B.Ops.back() && !isSourceFrameScalarTransfer(Op.Opcode))
      return {};
    if (Op.Output.Size && !Defined.insert(key(Op.Output)).second)
      return {};
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      const auto &Input = Op.Inputs[I];
      if (Input.Kind == MedVar::Param &&
          (Input.Id < 0 ||
           static_cast<size_t>(Input.Id) >= Func.Params.size() ||
           Input.SSAVer || Input.RegOff != kNoParamReg))
        return {};
      if (!Input.isConst())
        Uses[key(Input)].push_back({&Op, I});
    }
  }

  std::map<size_t, I386StackInteger> Result;
  for (size_t I = 0; I < Func.Params.size(); ++I) {
    std::optional<I386StackInteger> View;
    for (const auto &U : Uses[key(Func.Params[I])]) {
      auto Found = extension(U, U.Op->Inputs[U.Index].Size);
      if (!Found)
        Found = spilledExtension(U, Uses, Memory, Budget);
      if (!Found || (View && View != Found)) {
        View.reset();
        break;
      }
      View = Found;
    }
    if (View)
      Result.emplace(I, *View);
  }
  return Result;
}

} // namespace neverd
