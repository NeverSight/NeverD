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

#include "neverd/ir/med/MIPS/MIPSAccessChecks.h"

#include "../../../../safety/StackSlotFlow.h"
#include "../../MedMemoryGuard.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedScalarShapes.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/MathExtras.h"

#include <cstdint>
#include <optional>
#include <tuple>

namespace neverd {
namespace {

using Key = std::tuple<unsigned, int, int, unsigned>;

Key key(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer, V.Size}; }

bool tracked(const MedVar &V) {
  // An unbound register read can produce a fresh unknown on each use.
  return (V.Kind == MedVar::Reg || V.Kind == MedVar::Temp ||
          V.Kind == MedVar::Param) &&
         V.Id >= 0 && V.SSAVer >= 0 &&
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

bool scalarWord(const MedVar &V) {
  return V.isConst() && V.Size == sizeof(uint64_t) &&
         V.Provenance == ConstantAddressProvenance::Scalar &&
         llvm::isInt<32>(int64_t(V.ConstVal));
}

bool endsFacts(const MedOp &Op, Arch Target) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
         Op.DoesNotReturn ||
         (Op.Opcode == NdOp::INTRINSIC && !isMemoryPreservingGuard(Op, Target));
}

// A PHI can carry a word even at a loop header. Prove this directly from
// the incoming values. Never rely on a check inside the loop, or assume a
// property of the PHI itself to prove one of its incoming values.
class IncomingWords {
  struct Site {
    const MedBlock *Block = nullptr;
    const PhiNode *Phi = nullptr;
    const MedOp *Op = nullptr;
  };
  const Arch Target;
  safety::detail::ExactPhiGraph Graph;
  using Identity = std::tuple<unsigned, int, int>;
  llvm::DenseMap<Identity, Site> Sites;

  void record(const MedVar &V, Site S) {
    if (V.Size && (V.Kind == MedVar::Reg || V.Kind == MedVar::Temp)) {
      auto [It, Added] = Sites.try_emplace(Identity{V.Kind, V.Id, V.SSAVer}, S);
      if (!Added)
        It->second = {};
    }
  }

  Site lookup(const MedVar &V) const {
    if (V.Size != sizeof(uint64_t) || V.Id < 0 || V.SSAVer < 0 ||
        (V.TheArch != Arch::Unknown && V.TheArch != Target))
      return {};
    auto S = Sites.lookup({V.Kind, V.Id, V.SSAVer});
    if (!S.Phi && !S.Op)
      return {};
    const auto &Out = S.Phi ? S.Phi->Output : S.Op->Output;
    if (V.Size != Out.Size || V.RenameTag != Out.RenameTag ||
        V.TheArch != Out.TheArch ||
        (V.Kind == MedVar::Reg && V.RegOff != Out.RegOff))
      return {};
    return S;
  }

  bool producer(const MedOp &Op) const {
    if ((Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_SEXT) ||
        Op.NumInputs != 1 || Op.Inputs.empty() || Op.Dead ||
        Op.RegistrationRoot != MedOp::RegistrationRootKind::None ||
        !Op.IntrinsicOutputs.empty() || Op.SourceCallHint ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    const auto &In = Op.Inputs[0];
    return In.isConst() ? In.Provenance == ConstantAddressProvenance::Scalar
                        : tracked(In) && (In.TheArch == Arch::Unknown ||
                                          In.TheArch == Target);
  }

  bool wordOnEdge(int Pred, const MedVar &V) const {
    if (V.isConst())
      return scalarWord(V);
    auto S = lookup(V);
    if (!S.Op || S.Block->Id != Pred)
      return false;
    // The lifter writes a sign-extended temporary to the destination GPR.
    if (S.Op->Opcode == NdOp::COPY) {
      const auto Source = lookup(S.Op->Inputs[0]);
      if (!Source.Op || Source.Block != S.Block || Source.Op >= S.Op)
        return false;
      S = Source;
    }
    return S.Op->Opcode == NdOp::INT_SEXT &&
           S.Op->Inputs[0].Size == sizeof(uint32_t);
  }

public:
  IncomingWords(const MedFunc &Func, Arch Target)
      : Target(Target), Graph(Func) {
    for (const auto &B : Func.Blocks) {
      for (const auto &Phi : B.Phis)
        record(Phi.Output, {&B, &Phi});
      bool Available = true;
      for (const auto &Op : llvm::reverse(B.Ops)) {
        if (!Op.Dead && endsFacts(Op, Target))
          Available = false;
        record(Op.Output,
               {&B, nullptr, Available && producer(Op) ? &Op : nullptr});
        for (const auto &Extra : Op.IntrinsicOutputs)
          record(Extra, {});
      }
    }
  }

  bool proves(int Index, const MedBlock &Block, const MedVar &V) const {
    auto S = lookup(V);
    return S.Phi && S.Block == &Block && !S.Phi->ExceptionalEntry &&
           Graph.hasCompleteIncoming(Index, *S.Phi) &&
           llvm::all_of(S.Phi->Args, [&](const auto &Arg) {
             return wordOnEdge(Arg.first, Arg.second);
           });
  }
};

class BlockChecks {
  bool BeforeBarrier = true;
  llvm::SmallDenseMap<Key, Value, 8> Values;
  llvm::SmallDenseMap<Key, CheckedAddress, 8> Addresses;

  Value get(const MedVar &V) const {
    const auto It = Values.find(key(V));
    return It != Values.end() ? It->second : Value{key(V)};
  }

  bool knownWord(const MedVar &V) const {
    if (V.isConst())
      return scalarWord(V);
    return V.Size == sizeof(uint64_t) && tracked(V) && get(V).Word;
  }

  void define(const MedOp &Op) {
    const auto &Out = Op.Output;
    if (!tracked(Out) || !Op.NumInputs || Op.NumInputs > Op.Inputs.size())
      return;
    // A bitwise operation applies the same truth table to the sign bit
    // and every copy above it. The low address bits can change, so start
    // a new base even when both inputs are words.
    switch (Op.Opcode) {
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
    case NdOp::INT_NOT:
    case NdOp::INT_NEGATE:
      if (Out.Size == sizeof(uint64_t) &&
          Op.NumInputs == medScalarInputCount(Op.Opcode) &&
          knownWord(Op.Inputs[0]) &&
          (Op.NumInputs == 1 || knownWord(Op.Inputs[1])))
        Values[key(Out)] = {key(Out), 0, true};
      return;
    default:
      break;
    }
    if (!tracked(Op.Inputs[0]))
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
  bool implied(const MedOp &Op, Arch Target,
               llvm::function_ref<bool(const MedVar &)> WordAtEntry) {
    if (Op.Dead)
      return false;
    if (endsFacts(Op, Target)) {
      BeforeBarrier = false;
      Values.clear();
      Addresses.clear();
      return false;
    }
    if (Op.Opcode != NdOp::INTRINSIC) {
      define(Op);
      return false;
    }
    const auto &Input = Op.Inputs[1];
    if (Op.SourceObserved)
      return false;
    const auto ID = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
    if (!tracked(Input))
      return ID == Intrinsic::MIPSRequireWord && scalarWord(Input);
    Value V = get(Input);
    if (ID == Intrinsic::MIPSRequireWord) {
      if (V.Word)
        return true;
      V.Word = true;
      Values[key(Input)] = V;
      return BeforeBarrier && WordAtEntry(Input);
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

void findImpliedMIPSChecks(const MedFunc &Func, Arch Target,
                           llvm::SmallPtrSetImpl<const MedOp *> &Omit) {
  Omit.clear();
  if (!isMIPS(Target) || Func.SkippedSSA)
    return;
  std::optional<IncomingWords> Words;
  for (const auto &[Index, Block] : llvm::enumerate(Func.Blocks)) {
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
      continue;
    auto WordAtEntry = [&](const MedVar &V) {
      if (Block.Phis.empty() || !Index || Block.isRuntimeEntry() ||
          !isMIPS64(Target))
        return false;
      if (!Words)
        Words.emplace(Func, Target);
      return Words->proves(Index, Block, V);
    };
    BlockChecks Checks;
    for (const auto &Op : Ops)
      if (Checks.implied(Op, Target, WordAtEntry))
        Omit.insert(&Op);
  }
}

} // namespace neverd
