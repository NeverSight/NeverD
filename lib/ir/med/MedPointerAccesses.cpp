//===- MedPointerAccesses.cpp - What code does through a pointer ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedPointerAccesses.h"

#include "neverd/ir/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <set>
#include <tuple>

namespace neverd {
namespace {

/// \p Var, a constant, as a signed value of its width.
int64_t signedValue(const MedVar &Var) {
  const unsigned Bits = Var.Size ? std::min(Var.Size * 8u, 64u) : 64u;
  uint64_t Value = Var.ConstVal;
  if (Bits < 64) {
    const uint64_t Mask = (uint64_t(1) << Bits) - 1;
    Value &= Mask;
    if (Value >> (Bits - 1))
      Value |= ~Mask;
  }
  return static_cast<int64_t>(Value);
}

/// An operation that only moves an address or adds to it.
bool movesAddress(const MedOp &Op) {
  return Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ADD ||
         Op.Opcode == NdOp::INT_SUB;
}

bool ordinaryJoin(const MedFunc &Func, const MedBlock &Block,
                  const PhiNode &Phi) {
  if (Phi.ExceptionalEntry || !Block.ExceptionalPreds.empty() ||
      Block.isFunctionEntry(Func.Entry) || Phi.Args.size() < 2 ||
      Phi.Args.size() != Block.Preds.size() ||
      Phi.Args.size() > limits::ir::kMedPointerAccessesMaxChain)
    return false;
  const auto Root = Func.ModuleAnalysisRoots.lower_bound(Block.StartAddr);
  if (Root != Func.ModuleAnalysisRoots.end() &&
      (*Root == Block.StartAddr || *Root < Block.EndAddr))
    return false;
  std::set<int> Missing(Block.Preds.begin(), Block.Preds.end());
  for (const auto &Arg : Phi.Args)
    if (!Missing.erase(Arg.first))
      return false;
  return true;
}

} // namespace

MedPointerAccesses::MedPointerAccesses(const MedFunc &Func) {
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead && !Op.Output.isConst())
        Definitions.emplace(keyOf(Op.Output), &Op);

  auto Note = [&](const MedVar &Address, MedPointerAccess Access) {
    std::optional<std::pair<MedVar, int64_t>> Base = baseOf(Address);
    if (!Base)
      return;
    Access.Offset = Base->second;
    const Key BaseKey = keyOf(Base->first);
    Bases.emplace(BaseKey, Base->first);
    ByBase[BaseKey].push_back(Access);
    ByInstruction.emplace_back(Base->first, Access);
  };

  // The values the code uses otherwise than as an address or to compute
  // one: an address among them is passed on.
  std::set<Key> PassedOn;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis) {
      if (ordinaryJoin(Func, Block, Phi))
        Joins.emplace(keyOf(Phi.Output), &Phi);
      for (const auto &[Pred, Arg] : Phi.Args) {
        (void)Pred;
        PassedOn.insert(keyOf(Arg));
      }
    }
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead || movesAddress(Op))
        continue;
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const bool Address =
            I == 0 && (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE);
        if (!Address && !Op.Inputs[I].isConst())
          PassedOn.insert(keyOf(Op.Inputs[I]));
      }
    }
  }

  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      // A segment's bytes are no pointer's.
      if (Op.Dead || Op.NumInputs == 0 ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      if (Op.Opcode == NdOp::LOAD)
        Note(Op.Inputs[0],
             {Op.Addr, 0, Op.Output.Size, MedPointerAccess::Use::Read});
      else if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2)
        Note(Op.Inputs[0],
             {Op.Addr, 0, Op.Inputs[1].Size, MedPointerAccess::Use::Write});
    }
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead ||
          (Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
          !PassedOn.count(keyOf(Op.Output)))
        continue;
      std::optional<std::pair<MedVar, int64_t>> Base = baseOf(Op.Output);
      // The pointer itself passed on takes no member's address.
      if (Base && Base->second != 0)
        Note(Op.Output, {Op.Addr, 0, 0, MedPointerAccess::Use::Address});
    }
  for (auto &[BaseKey, Accesses] : ByBase)
    llvm::stable_sort(
        Accesses, [](const MedPointerAccess &L, const MedPointerAccess &R) {
          return std::tie(L.Addr, L.Offset) < std::tie(R.Addr, R.Offset);
        });
}

std::optional<std::pair<MedVar, int64_t>>
MedPointerAccesses::baseOf(const MedVar &Address) const {
  if (Address.isConst())
    return std::nullopt;
  using Location = std::pair<MedVar, int64_t>;
  // All incoming paths spend the same allowance. On failure the first join
  // and any displacement after it remain the address's original evidence.
  unsigned Remaining = limits::ir::kMedPointerAccessesMaxChain;
  std::optional<Location> Fallback;
  auto Follow = [&](auto &&Self, MedVar Var) -> std::optional<Location> {
    bool Exact = Var.Size == 4 || Var.Size == 8;
    int64_t Offset = 0;
    const MedOp *Select = nullptr;
    const PhiNode *Phi = nullptr;
    while (Remaining) {
      --Remaining;
      const auto Found = Definitions.find(keyOf(Var));
      if (Found == Definitions.end()) {
        if (auto It = Joins.find(keyOf(Var)); It != Joins.end())
          Phi = It->second;
        break;
      }
      const MedOp &Op = *Found->second;
      if (Op.Opcode == NdOp::SELECT) {
        Select = &Op;
        break;
      }
      Exact &= Op.Output.Size == Var.Size;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
        const auto &From = Op.Inputs[0];
        if (From.isConst() || From.Size != Var.Size || From == Var)
          break;
        Var = From;
        continue;
      }
      if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
          Op.NumInputs != 2)
        break;
      const bool Swap = Op.Opcode == NdOp::INT_ADD && Op.Inputs[0].isConst();
      const auto &Base = Op.Inputs[Swap ? 1 : 0];
      const auto &Delta = Op.Inputs[Swap ? 0 : 1];
      if (Base.isConst() || !Delta.isConst())
        break;
      const int64_t Bytes = signedValue(Delta);
      int64_t Next = 0;
      if (Op.Opcode == NdOp::INT_ADD ? llvm::AddOverflow(Offset, Bytes, Next)
                                     : llvm::SubOverflow(Offset, Bytes, Next)) {
        Exact = false;
        break;
      }
      // Keep the linear observation even when its width or extension is
      // ambiguous. It cannot establish equality across paths.
      Exact = Exact && Base.Size == Var.Size && Delta.Size &&
              Delta.Size <= Var.Size &&
              (Delta.Size == Var.Size || Bytes >= 0) &&
              llvm::isIntN(Var.Size * 8, Next);
      Offset = Next;
      Var = Base;
    }
    if (!Fallback)
      Fallback.emplace(Var, Offset);
    if (!Exact || !Remaining || Var.Kind == MedVar::Unspecified)
      return std::nullopt;
    if (!Select && !Phi)
      return Location{Var, Offset};

    std::optional<Location> Common;
    auto Agree = [&](const MedVar &Value) {
      if (Value.isConst() || Value.Kind == MedVar::Unspecified ||
          Value.Size != Var.Size || Value == Var)
        return false;
      const auto Base = Self(Self, Value);
      if (!Base || Base->first == Var)
        return false;
      if (!Common)
        Common = Base;
      return *Common == *Base;
    };
    if (Phi) {
      if (Phi->Output.Size != Var.Size)
        return std::nullopt;
      for (const auto &Arg : Phi->Args)
        if (!Agree(Arg.second))
          return std::nullopt;
    } else if (Select->Output.Size != Var.Size || Select->NumInputs != 3 ||
               !Agree(Select->Inputs[1]) || !Agree(Select->Inputs[2]))
      return std::nullopt;
    int64_t Total = 0;
    if (llvm::AddOverflow(Offset, Common->second, Total) ||
        !llvm::isIntN(Var.Size * 8, Total))
      return std::nullopt;
    return Location{Common->first, Total};
  };
  if (auto Base = Follow(Follow, Address))
    return Base;
  return Fallback;
}

std::optional<std::pair<MedVar, MedPointerAccess>>
MedPointerAccesses::at(va_t Addr) const {
  const std::pair<MedVar, MedPointerAccess> *Address = nullptr;
  for (const auto &Entry : ByInstruction) {
    if (Entry.second.Addr != Addr)
      continue;
    if (Entry.second.Kind != MedPointerAccess::Use::Address)
      return Entry;
    if (!Address)
      Address = &Entry;
  }
  if (Address)
    return *Address;
  return std::nullopt;
}

std::vector<MedPointerAccess>
MedPointerAccesses::through(const MedVar &Base) const {
  const auto Found = ByBase.find(keyOf(Base));
  return Found == ByBase.end() ? std::vector<MedPointerAccess>()
                               : Found->second;
}

std::vector<MedVar> MedPointerAccesses::bases() const {
  std::vector<MedVar> Result;
  Result.reserve(Bases.size());
  for (const auto &[BaseKey, Var] : Bases)
    Result.push_back(Var);
  return Result;
}

} // namespace neverd
