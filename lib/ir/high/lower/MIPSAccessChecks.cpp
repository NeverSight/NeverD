//===- MIPSAccessChecks.cpp - Implied access checks ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A successful address check constrains low bits of the same SSA value.
/// A word check constrains the entire value, including its upper half.
///
//===----------------------------------------------------------------------===//

#include "MIPSAccessChecks.h"

#include "../../med/MedMemoryGuard.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedScalarShapes.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"

#include <cstdint>
#include <tuple>

namespace neverd {
namespace {

using Key = std::tuple<unsigned, int, int, unsigned>;

Key key(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer, V.Size}; }

bool tracked(const MedVar &V) {
  return (V.Kind == MedVar::Reg || V.Kind == MedVar::Temp ||
          V.Kind == MedVar::Param) &&
         V.Id >= 0 &&
         (V.Size == sizeof(uint32_t) || V.Size == sizeof(uint64_t));
}

// Extension, truncation to a word and word arithmetic preserve these low
// bits even where the full address wraps. They need not preserve bit 63.
struct Value {
  Key Base;
  uint32_t Offset = 0;
  bool Word = false;
};

struct CheckedAddress {
  uint32_t Offset = 0;
  uint32_t Mask = 0;
};

class BlockChecks {
  llvm::SmallDenseMap<Key, Value, 8> Values;
  llvm::SmallDenseMap<Key, CheckedAddress, 8> Addresses;

  Value get(const MedVar &V) const {
    const auto It = Values.find(key(V));
    return It != Values.end() ? It->second : Value{key(V)};
  }

  void define(const MedOp &Op) {
    const auto &Out = Op.Output;
    if (!tracked(Out) || !Op.NumInputs || !tracked(Op.Inputs[0]))
      return;
    const auto &In = Op.Inputs[0];
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && In.Size == Out.Size) {
      Values[key(Out)] = get(In);
      return;
    }
    if ((Op.Opcode == NdOp::INT_SEXT || Op.Opcode == NdOp::INT_ZEXT) &&
        Op.NumInputs == 1 && In.Size < Out.Size) {
      auto V = get(In);
      V.Word = Op.Opcode == NdOp::INT_SEXT;
      Values[key(Out)] = V;
      return;
    }
    if (Op.Opcode == NdOp::SUBBYTES && medScalarByteProjectionIsValid(Op) &&
        !Op.Inputs[1].ConstVal && In.Size > Out.Size) {
      auto V = get(In);
      V.Word = false;
      Values[key(Out)] = V;
      return;
    }
    if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
        Op.NumInputs == 2 && In.Size == Out.Size &&
        Op.Inputs[1].Size == In.Size && Op.Inputs[1].isConst() &&
        Op.Inputs[1].Provenance == ConstantAddressProvenance::Scalar) {
      const uint32_t N = Op.Inputs[1].ConstVal;
      auto V = get(In);
      V.Offset += Op.Opcode == NdOp::INT_ADD ? N : -N;
      V.Word = false;
      Values[key(Out)] = V;
    }
  }

public:
  bool implied(const MedOp &Op, Arch Target) {
    if (Op.Dead)
      return false;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.DoesNotReturn ||
        (Op.Opcode == NdOp::INTRINSIC &&
         !isMemoryPreservingGuard(Op, Target))) {
      Values.clear();
      Addresses.clear();
      return false;
    }
    if (Op.Opcode != NdOp::INTRINSIC) {
      define(Op);
      return false;
    }
    const auto &Input = Op.Inputs[1];
    if (Op.SourceObserved || !tracked(Input))
      return false;
    const auto ID = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
    Value V = get(Input);
    if (ID == Intrinsic::MIPSRequireWord) {
      if (V.Word)
        return true;
      V.Word = true;
      Values[key(Input)] = V;
      return false;
    }
    // A predicated check may not execute. Never learn from it.
    if (ID != Intrinsic::RequireAligned || Op.NumInputs != 3 ||
        Op.Inputs[2].ConstVal - 1 > UINT32_MAX)
      return false;
    const uint32_t Mask = Op.Inputs[2].ConstVal - 1;
    auto &Known = Addresses[V.Base];
    if (Known.Mask >= Mask && !((V.Offset ^ Known.Offset) & Mask))
      return true;
    Known = {V.Offset, Mask};
    return false;
  }
};

} // namespace

void findImpliedMIPSChecks(const MedBlock &Block, Arch Target,
                           llvm::SmallVectorImpl<size_t> &Omit) {
  Omit.clear();
  // No address information is needed past the last check. Most blocks of
  // integer code have no checks at all.
  auto Ops = llvm::ArrayRef(Block.Ops);
  while (!Ops.empty()) {
    const auto &Op = Ops.back();
    if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
        Op.Inputs[0].isConst() &&
        (Op.Inputs[0].ConstVal == uint64_t(Intrinsic::RequireAligned) ||
         Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSRequireWord)))
      break;
    Ops = Ops.drop_back();
  }
  if (Ops.empty())
    return;
  BlockChecks Checks;
  for (const auto &[Index, Op] : llvm::enumerate(Ops))
    if (Checks.implied(Op, Target))
      Omit.push_back(Index);
}

} // namespace neverd
