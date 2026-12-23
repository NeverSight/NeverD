//===- LowToMedMachineFlags.cpp - Machine flags in status images ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The x86 lifter builds a PUSHF image, and the ARM lifter the APSR word an
/// MRS reads, from the machine's status word (Pushf, ArmMrs): it clears each
/// modelled flag's bit and merges in that flag's value, which carries the
/// computation that set the flag and which a C translation cannot reproduce
/// in its own flags.  Where no modelled instruction has defined a flag since
/// its root was entered, or since an unmodelled effect left it, the machine
/// still holds that bit, so the image takes it from the machine value exactly
/// as __readeflags, or the MRS, returns it.  On entry the ARM procedure call
/// standard leaves the flags UNKNOWN, as the machine's are.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"

#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {

using ValueKey = std::tuple<int, int, int>;

ValueKey keyOf(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer}; }

struct ValueGraph {
  std::map<ValueKey, MedOp *> Defs;
  std::map<ValueKey, const PhiNode *> PhiDefs;
  std::map<ValueKey, std::vector<MedOp *>> Users;
  std::set<ValueKey> PhiUsed;
  std::set<ValueKey> MachineFlags;

  explicit ValueGraph(MedFunc &Func) {
    // A call defines a fresh flag version even when it has no expression
    // for that value. PUSHF can observe the bit in the native status word;
    // this does not make the bit available to a branch or any other user.
    for (const MedCallClobber &C : Func.CallClobbers)
      if (C.Value.Kind == MedVar::Flag && !C.PreservedPrefixSize &&
          (C.Value.TheArch == Arch::X86 || C.Value.TheArch == Arch::X64))
        MachineFlags.insert(keyOf(C.Value));
    for (MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        PhiDefs[keyOf(Phi.Output)] = &Phi;
      for (MedOp &Op : Block.Ops) {
        if (Op.Dead)
          continue;
        if (Op.Output.Size != 0)
          Defs[keyOf(Op.Output)] = &Op;
        for (const MedVar &Aux : Op.IntrinsicOutputs)
          Defs[keyOf(Aux)] = &Op;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (!Op.Inputs[I].isConst())
            Users[keyOf(Op.Inputs[I])].push_back(&Op);
      }
    }
    // Only a PHI something reads passes a value on: SSA construction also
    // places PHIs that nothing reads, and a temporary's first definition
    // shares version 0 with its undefined incoming value.
    std::vector<const PhiNode *> Live;
    std::set<ValueKey> Seen;
    for (const auto &[Key, Phi] : PhiDefs)
      if (Users.count(Key) && Seen.insert(Key).second)
        Live.push_back(Phi);
    while (!Live.empty()) {
      const PhiNode *Phi = Live.back();
      Live.pop_back();
      for (const auto &[Pred, Arg] : Phi->Args) {
        (void)Pred;
        const ValueKey Key = keyOf(Arg);
        PhiUsed.insert(Key);
        if (auto It = PhiDefs.find(Key);
            It != PhiDefs.end() && Seen.insert(Key).second)
          Live.push_back(It->second);
      }
    }
  }

  MedOp *def(const MedVar &V) const {
    auto It = Defs.find(keyOf(V));
    return It == Defs.end() ? nullptr : It->second;
  }

  /// The one operation reading \p V, when nothing else (a PHI included) does.
  MedOp *soleUser(const MedVar &V) const {
    const ValueKey Key = keyOf(V);
    auto It = Users.find(Key);
    if (It == Users.end() || It->second.size() != 1 || PhiUsed.count(Key))
      return nullptr;
    return It->second.front();
  }

  // An entry flag can have an explicit v0 = COPY v0. That is an
  // incoming value, not a computed bit or a loop through a PHI.
  bool nativeRoot(const MedVar &V) const {
    if (V.Kind == MedVar::Unspecified || MachineFlags.contains(keyOf(V)))
      return true;
    if (V.SSAVer != 0 || (V.Kind != MedVar::Flag && V.Kind != MedVar::Reg))
      return false;
    if (const auto *Op = def(V))
      return Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
             Op->Inputs[0] == V;
    return !PhiDefs.contains(keyOf(V));
  }

  /// True when the machine holds flag value \p V: no modelled instruction
  /// defined it since its root was entered (the incoming version, or copies
  /// of it), an unmodelled effect left it unspecified, or every path brings
  /// one of those.  ARM's GE flags lie outside its flag range, as registers.
  bool machineHolds(const MedVar &V, std::set<ValueKey> &Seen,
                    bool *HasNativeInput) const {
    if (nativeRoot(V)) {
      if (HasNativeInput)
        *HasNativeInput = true;
      return true;
    }
    if (V.Kind != MedVar::Flag && V.Kind != MedVar::Reg)
      return false;
    if (!Seen.insert(keyOf(V)).second)
      return true;
    if (const MedOp *Op = def(V))
      return Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
             machineHolds(Op->Inputs[0], Seen, HasNativeInput);
    if (auto It = PhiDefs.find(keyOf(V)); It != PhiDefs.end()) {
      bool All = true;
      for (const auto &Arg : It->second->Args) {
        All &= machineHolds(Arg.second, Seen, HasNativeInput);
        // A mixed PUSHF also needs to know whether a later arm comes
        // from a native source, even without a preceding call.
        if (!All && (!HasNativeInput || *HasNativeInput))
          return false;
      }
      return All;
    }
    return false;
  }

  /// True when flag value \p V is zero on every path.
  bool isZero(const MedVar &V, std::set<ValueKey> &Seen) const {
    if (V.isConst())
      return V.ConstVal == 0;
    if (!Seen.insert(keyOf(V)).second)
      return true;
    if (const MedOp *Op = def(V))
      return Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
             isZero(Op->Inputs[0], Seen);
    if (auto It = PhiDefs.find(keyOf(V)); It != PhiDefs.end())
      return llvm::all_of(It->second->Args, [&](const auto &Arg) {
        return isZero(Arg.second, Seen);
      });
    return false;
  }
};

/// A modelled flag and its bit in a status image.
struct ModelledBit {
  uint64_t Flag;
  unsigned Bit;
};

constexpr ModelledBit X86EFlagsBits[] = {
#define NEVERD_X86_EFLAGS_BIT(Flag, Bit) {x86reg::Flag, Bit},
#include "neverd/lift/X86/X86EFlags.def"
};

constexpr ModelledBit ARMApsrBits[] = {
#define NEVERD_ARM_APSR_BIT(Flag, Bit) {armreg::Flag, Bit},
#include "neverd/lift/ARM/ARMApsrFlags.def"
};

/// A status word an intrinsic reads from the machine, into which the lifter
/// merges the flags it models.
struct StatusImage {
  llvm::ArrayRef<ModelledBit> Bits;
  /// A flag C keeps clear, as the machine does whenever the modelled one is.
  std::optional<uint64_t> ClearFlag;

  std::optional<unsigned> bitOf(uint64_t Flag) const {
    for (const ModelledBit &Entry : Bits)
      if (Entry.Flag == Flag)
        return Entry.Bit;
    return std::nullopt;
  }
  bool isModelledBit(unsigned Bit) const {
    return llvm::any_of(
        Bits, [&](const ModelledBit &Entry) { return Entry.Bit == Bit; });
  }
};

/// The status image \p Op reads: x86's PUSHF, or an ARM MRS of APSR.
std::optional<StatusImage> statusImage(const MedOp &Op) {
  if (Op.Dead || Op.Opcode != NdOp::INTRINSIC || Op.NumInputs == 0 ||
      !Op.Inputs[0].isConst() || Op.Output.Kind != MedVar::Temp ||
      Op.Output.Size == 0 || Op.Output.Size > 8)
    return std::nullopt;
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
  if (Id == Intrinsic::Pushf && Op.NumInputs == 1)
    return StatusImage{X86EFlagsBits, x86reg::DF};
  if (Id == Intrinsic::ArmMrs && Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
      Op.Inputs[1].ConstVal == ArmMrsApsr && Op.Output.Size == 4)
    return StatusImage{ARMApsrBits, std::nullopt};
  return std::nullopt;
}

/// One modelled flag merged into a PUSHF image: `Next = Prev | zext(Flag) <<
/// Bit`.
struct FlagTerm {
  MedOp *Merge;
  MedOp *Extend;
  MedVar Prev;
  MedVar Flag;
  unsigned Bit;
};

/// The lifter's merge of a modelled flag into \p Prev, or nullopt.
std::optional<FlagTerm> matchFlagTerm(const ValueGraph &Graph, MedOp &Merge,
                                      const MedVar &Prev) {
  if (Merge.Opcode != NdOp::INT_OR || Merge.NumInputs != 2 ||
      Merge.Output.Kind != MedVar::Temp)
    return std::nullopt;
  const bool PrevFirst = keyOf(Merge.Inputs[0]) == keyOf(Prev);
  if (!PrevFirst && keyOf(Merge.Inputs[1]) != keyOf(Prev))
    return std::nullopt;
  const MedOp *Shift = Graph.def(Merge.Inputs[PrevFirst ? 1 : 0]);
  if (!Shift || Shift->Opcode != NdOp::INT_LEFT || Shift->NumInputs != 2 ||
      !Shift->Inputs[1].isConst())
    return std::nullopt;
  MedOp *Extend = Graph.def(Shift->Inputs[0]);
  if (!Extend || Extend->Opcode != NdOp::INT_ZEXT || Extend->NumInputs != 1)
    return std::nullopt;
  const MedVar &Flag = Extend->Inputs[0];
  if (Flag.Kind != MedVar::Flag && Flag.Kind != MedVar::Reg &&
      Flag.Kind != MedVar::Const && Flag.Kind != MedVar::Unspecified)
    return std::nullopt;
  return FlagTerm{&Merge, Extend, Prev, Flag,
                  static_cast<unsigned>(Shift->Inputs[1].ConstVal)};
}

// A PUSHF after a join may read a computed bit on one edge and the
// machine bit on another. Keep a shadow pair exclusively for status reads:
// the original PHI (and any ordinary arithmetic or branch use) is untouched.
// The machine bit comes from this PUSHF, not a speculative extra flags read.
struct StatusJoins {
  const ValueGraph &Graph;
  int &NextId;
  struct Bits {
    MedVar Computed, Native;
  };
  struct Join {
    PhiNode Computed, Native;
  };
  std::map<ValueKey, Join> Joins;
  std::map<MedOp *, std::vector<MedOp>> Before;

  MedVar temp(Arch A, uint16_t Bytes) {
    MedVar V;
    V.TheArch = A;
    V.Kind = MedVar::Temp;
    V.Size = Bytes;
    V.Id = NextId++;
    return V;
  }

  Bits split(const MedVar &V) {
    const auto Zero = MedVar::makeConst(0, 1);
    if (V.isConst())
      return {V, Zero};
    if (Graph.nativeRoot(V))
      return {Zero, MedVar::makeConst(1, 1)};
    if (V.Kind != MedVar::Flag)
      return {V, Zero};
    if (const auto *Op = Graph.def(V)) {
      if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1 && Op->Inputs[0] != V)
        return split(Op->Inputs[0]);
      return {V, Zero};
    }
    const auto It = Graph.PhiDefs.find(keyOf(V));
    if (It == Graph.PhiDefs.end() || It->second->ExceptionalEntry)
      return {V, Zero};
    // Install the two definitions before descending through a backedge.
    auto [Pos, New] = Joins.try_emplace(keyOf(V));
    Join &J = Pos->second;
    if (New) {
      J.Computed.Output = temp(V.TheArch, 1);
      J.Native.Output = temp(V.TheArch, 1);
      for (const auto &[Pred, Arg] : It->second->Args) {
        const auto Input = split(Arg);
        J.Computed.Args.emplace_back(Pred, Input.Computed);
        J.Native.Args.emplace_back(Pred, Input.Native);
      }
    }
    return {J.Computed.Output, J.Native.Output};
  }

  void merge(const FlagTerm &Term, const MedVar &Machine, uint64_t Bit) {
    if (Term.Flag.Kind != MedVar::Flag || Term.Flag.Size != 1 ||
        !Graph.PhiDefs.contains(keyOf(Term.Flag)))
      return;
    const auto *Shift = Graph.soleUser(Term.Extend->Output);
    if (!Shift || Graph.soleUser(Shift->Output) != Term.Merge)
      return;
    const auto Value = split(Term.Flag);
    if (Value.Native.isConst())
      return;
    auto &Ops = Before[Term.Extend];
    const auto emit = [&](NdOp Code, uint16_t Size,
                          std::initializer_list<MedVar> Args) {
      auto &Op = Ops.emplace_back();
      Op.Opcode = Code;
      Op.Addr = Term.Extend->Addr;
      Op.Output = temp(Machine.TheArch, Size);
      for (const auto &Arg : Args)
        Op.addInput(Arg);
      return Op.Output;
    };
    const auto Masked = emit(NdOp::INT_AND, Machine.Size,
                             {Machine, MedVar::makeConst(Bit, Machine.Size)});
    const auto Native = emit(NdOp::INT_NOTEQUAL, 1,
                             {Masked, MedVar::makeConst(0, Machine.Size)});
    Term.Extend->Inputs[0] =
        emit(NdOp::SELECT, 1, {Value.Native, Native, Value.Computed});
  }

  // Only now may the pointers in the def/use graph be invalidated.
  void commit(MedFunc &Func) {
    if (Before.empty())
      return;
    for (MedBlock &B : Func.Blocks) {
      const auto Count = B.Phis.size();
      for (size_t I = 0; I < Count; ++I) {
        auto It = Joins.find(keyOf(B.Phis[I].Output));
        if (It == Joins.end())
          continue;
        B.Phis.push_back(std::move(It->second.Computed));
        B.Phis.push_back(std::move(It->second.Native));
      }
      size_t Extra = 0;
      for (MedOp &Op : B.Ops)
        if (auto It = Before.find(&Op); It != Before.end())
          Extra += It->second.size();
      if (!Extra)
        continue;
      std::vector<MedOp> Updated;
      Updated.reserve(B.Ops.size() + Extra);
      for (MedOp &Op : B.Ops) {
        if (auto It = Before.find(&Op); It != Before.end())
          for (MedOp &Inserted : It->second)
            Updated.push_back(std::move(Inserted));
        Updated.push_back(std::move(Op));
      }
      B.Ops = std::move(Updated);
    }
  }
};
} // namespace

void foldMachineFlagsIntoStatusImages(MedFunc &Func, int &NextVarId) {
  std::vector<std::pair<MedOp *, StatusImage>> Reads;
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops)
      if (std::optional<StatusImage> Image = statusImage(Op))
        Reads.emplace_back(&Op, *Image);
  if (Reads.empty())
    return;

  const ValueGraph Graph(Func);
  StatusJoins Mixed{Graph, NextVarId, {}, {}};
  for (const auto &[Read, Status] : Reads) {
    const MedVar Machine = Read->Output;
    MedOp *Clear = Graph.soleUser(Machine);
    if (!Clear || Clear->Opcode != NdOp::INT_AND || Clear->NumInputs != 2 ||
        keyOf(Clear->Inputs[0]) != keyOf(Machine) ||
        !Clear->Inputs[1].isConst() || Clear->Output.Kind != MedVar::Temp ||
        Clear->Output.Size != Machine.Size)
      continue;

    std::vector<FlagTerm> Terms;
    MedVar Image = Clear->Output;
    while (MedOp *Merge = Graph.soleUser(Image)) {
      std::optional<FlagTerm> Term = matchFlagTerm(Graph, *Merge, Image);
      if (!Term)
        break;
      Image = Merge->Output;
      Terms.push_back(*Term);
    }

    const uint64_t SizeMask = Machine.Size == 8
                                  ? ~uint64_t{0}
                                  : (uint64_t{1} << (Machine.Size * 8)) - 1;
    uint64_t Kept = Clear->Inputs[1].ConstVal & SizeMask;
    for (const FlagTerm &Term : Terms) {
      // Only the lifter's own shape: a modelled flag at its position in the
      // image, cleared from the machine value.
      if (Term.Flag.Kind == MedVar::Const || Term.Bit >= Machine.Size * 8)
        continue;
      const uint64_t Bit = uint64_t{1} << Term.Bit;
      const bool Register =
          Term.Flag.Kind == MedVar::Flag || Term.Flag.Kind == MedVar::Reg;
      if ((Register ? Status.bitOf(Term.Flag.RegOff) != Term.Bit
                    : !Status.isModelledBit(Term.Bit)) ||
          (Kept & Bit))
        continue;
      std::set<ValueKey> Seen;
      bool FromMachine;
      bool HasNativeInput = false;
      if (Register && Term.Flag.RegOff == Status.ClearFlag)
        // C keeps DF clear outside its own string operations, as the
        // machine does whenever the modelled DF is zero.
        FromMachine = Graph.isZero(Term.Flag, Seen);
      else
        FromMachine = Graph.machineHolds(
            Term.Flag, Seen, Status.ClearFlag ? &HasNativeInput : nullptr);
      if (!FromMachine) {
        if (HasNativeInput)
          Mixed.merge(Term, Machine, Bit);
        continue;
      }
      Kept |= Bit;
      MedOp &Merge = *Term.Merge;
      Merge.Opcode = NdOp::COPY;
      Merge.Inputs[0] = Term.Prev;
      Merge.NumInputs = 1;
    }
    if (Kept == (Clear->Inputs[1].ConstVal & SizeMask))
      continue;
    if (Kept == SizeMask) {
      Clear->Opcode = NdOp::COPY;
      Clear->NumInputs = 1;
    } else {
      Clear->Inputs[1] = MedVar::makeConst(Kept, Machine.Size,
                                           ConstantAddressProvenance::Scalar);
    }
  }
  Mixed.commit(Func);
}

} // namespace neverd
