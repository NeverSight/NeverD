//===- X86ScalarSigns.cpp - Masks read as a scalar's sign -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X86ScalarSigns.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X86SignMask.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// The bytes a legacy SSE operation reads and writes of a vector register.
constexpr uint16_t VectorBytes = 16;

/// Whether \p Op may change a scalar's sign with a mask.
bool isVectorBitwise(const MedOp &Op) {
  return (Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR ||
          Op.Opcode == NdOp::INT_XOR) &&
         !Op.Dead && Op.NumInputs == 2 && Op.Output.Size == VectorBytes &&
         Op.Inputs[0].Size == VectorBytes && Op.Inputs[1].Size == VectorBytes &&
         Op.Inputs[0] != Op.Inputs[1];
}

/// The byte a SUBBYTES starts at, where it is one of a constant offset.
std::optional<uint64_t> sliceStart(const MedOp &Op) {
  if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
      !Op.Inputs[1].isConst())
    return std::nullopt;
  return Op.Inputs[1].ConstVal;
}

class SignMasks {
public:
  SignMasks(MedFunc &Func, const BinaryImage &Image,
            llvm::ArrayRef<uint64_t> ScalarArguments)
      : Func(Func), Image(Image), ScalarArguments(ScalarArguments) {}

  bool rewrite(const std::function<int()> &NewTemp);

private:
  /// An operation that changes a scalar's sign, and the operand that holds
  /// the scalar.
  struct Match {
    X86SignMask Change;
    unsigned Value = 0;
  };
  /// Who reads a value: an operation, or a PHI.
  struct Reader {
    const MedOp *Op = nullptr;
    const PhiNode *Phi = nullptr;
  };
  using ValueSet = llvm::DenseSet<MedValueKey, MedValueKeyInfo>;

  void indexValues();
  const MedOp *definition(const MedVar &V) const {
    return V.isConst() ? nullptr : Definitions.lookup(medValueKey(V));
  }
  std::optional<Match> match(const MedOp &Op) const;
  std::optional<uint64_t> address(const MedVar &V, unsigned Depth = 0) const;
  std::optional<uint32_t> word(const MedVar &V, uint64_t Offset,
                               unsigned Depth = 0) const;
  bool holdsScalar(const MedVar &V, unsigned Bytes, ValueSet &Seen) const;
  bool readAbove(const MedVar &V, unsigned Bytes, ValueSet &Seen) const;

  MedFunc &Func;
  const BinaryImage &Image;
  llvm::ArrayRef<uint64_t> ScalarArguments;
  MedValueMap<const MedOp *> Definitions;
  MedValueMap<const PhiNode *> Merges;
  MedValueMap<llvm::SmallVector<Reader, 2>> Readers;
};

void SignMasks::indexValues() {
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis) {
      Merges.try_emplace(medValueKey(Phi.Output), &Phi);
      for (const auto &Arm : Phi.Args)
        if (!Arm.second.isConst())
          Readers[medValueKey(Arm.second)].push_back({nullptr, &Phi});
    }
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Output.Size && !Op.Output.isConst())
        Definitions.try_emplace(medValueKey(Op.Output), &Op);
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (!Op.Inputs[I].isConst())
          Readers[medValueKey(Op.Inputs[I])].push_back({&Op, nullptr});
    }
  }
}

/// The number \p V holds, where constants alone make it.
std::optional<uint64_t> SignMasks::address(const MedVar &V,
                                           unsigned Depth) const {
  const auto Wrapped = [&](uint64_t Value) {
    return V.Size >= sizeof(uint64_t)
               ? Value
               : Value & ((uint64_t{1} << (V.Size * 8)) - 1);
  };
  if (V.isConst())
    return Wrapped(V.ConstVal);
  const MedOp *Def =
      Depth < limits::ir::kX86ScalarSignsDepthLimit ? definition(V) : nullptr;
  if (!Def)
    return std::nullopt;
  if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1)
    return address(Def->Inputs[0], Depth + 1);
  if ((Def->Opcode != NdOp::INT_ADD && Def->Opcode != NdOp::INT_SUB) ||
      Def->NumInputs != 2)
    return std::nullopt;
  const auto Left = address(Def->Inputs[0], Depth + 1);
  const auto Right = address(Def->Inputs[1], Depth + 1);
  if (!Left || !Right)
    return std::nullopt;
  return Wrapped(Def->Opcode == NdOp::INT_ADD ? *Left + *Right
                                              : *Left - *Right);
}

/// The 32-bit word at byte \p Offset of \p V, where constants or read-only
/// data make it.
std::optional<uint32_t> SignMasks::word(const MedVar &V, uint64_t Offset,
                                        unsigned Depth) const {
  constexpr unsigned Bytes = sizeof(uint32_t);
  if (Offset + Bytes > V.Size)
    return std::nullopt;
  if (V.isConst()) {
    if (isAddressProvenance(V.Provenance) || Offset + Bytes > sizeof(uint64_t))
      return std::nullopt;
    return static_cast<uint32_t>(V.ConstVal >> (Offset * 8));
  }
  const MedOp *Def =
      Depth < limits::ir::kX86ScalarSignsDepthLimit ? definition(V) : nullptr;
  if (!Def)
    return std::nullopt;
  switch (Def->Opcode) {
  case NdOp::COPY:
    return word(Def->Inputs[0], Offset, Depth + 1);
  case NdOp::INT_ZEXT: {
    const uint16_t Kept = Def->Inputs[0].Size;
    if (Offset >= Kept)
      return 0;
    return word(Def->Inputs[0], Offset, Depth + 1);
  }
  case NdOp::SUBBYTES: {
    const auto Start = sliceStart(*Def);
    return Start ? word(Def->Inputs[0], *Start + Offset, Depth + 1)
                 : std::nullopt;
  }
  case NdOp::CONCAT: {
    if (Def->NumInputs != 2)
      return std::nullopt;
    const uint16_t Low = Def->Inputs[1].Size;
    return Offset < Low ? word(Def->Inputs[1], Offset, Depth + 1)
                        : word(Def->Inputs[0], Offset - Low, Depth + 1);
  }
  case NdOp::LOAD: {
    if (Def->NumInputs != 1 || Def->MemoryOrdering != NdMemoryOrdering::None ||
        Def->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return std::nullopt;
    const auto At = address(Def->Inputs[0]);
    const auto Value = At ? readImmutableImageScalar(Image, *At + Offset, Bytes)
                          : std::nullopt;
    return Value ? std::optional<uint32_t>(static_cast<uint32_t>(*Value))
                 : std::nullopt;
  }
  default:
    return std::nullopt;
  }
}

std::optional<SignMasks::Match> SignMasks::match(const MedOp &Op) const {
  if (!isVectorBitwise(Op))
    return std::nullopt;
  for (const unsigned Mask : {1u, 0u})
    if (const auto Change = x86SignMask(Op.Opcode, [&](unsigned Word) {
          return word(Op.Inputs[Mask], uint64_t{Word} * sizeof(uint32_t));
        }))
      return Match{*Change, 1 - Mask};
  return std::nullopt;
}

/// Whether the low \p Bytes of the vector register value \p V are a scalar,
/// with nothing of its own above: a scalar operation keeps there what the
/// register held before, and a load clears it.
bool SignMasks::holdsScalar(const MedVar &V, unsigned Bytes,
                            ValueSet &Seen) const {
  if (V.isConst() || Seen.size() >= limits::ir::kX86ScalarSignsWork)
    return false;
  // A loop's value is what its other arms are.
  if (!Seen.insert(medValueKey(V)).second)
    return true;
  if (const PhiNode *Phi = Merges.lookup(medValueKey(V)))
    return !Phi->ExceptionalEntry && llvm::all_of(Phi->Args, [&](auto &Arm) {
      return holdsScalar(Arm.second, Bytes, Seen);
    });
  const MedOp *Def = definition(V);
  if (!Def)
    return V.Kind == MedVar::Reg && V.SSAVer == 0 &&
           llvm::is_contained(ScalarArguments, V.RegOff);
  if (const auto Changed = match(*Def))
    return Changed->Change.Bytes == Bytes &&
           holdsScalar(Def->Inputs[Changed->Value], Bytes, Seen);
  switch (Def->Opcode) {
  case NdOp::COPY:
    return holdsScalar(Def->Inputs[0], Bytes, Seen);
  case NdOp::INT_ZEXT:
    // Above the scalar, or above the register (a VEX form).
    return Def->Inputs[0].Size == Bytes ||
           (Def->Inputs[0].Size == VectorBytes &&
            holdsScalar(Def->Inputs[0], Bytes, Seen));
  case NdOp::SUBBYTES:
    return sliceStart(*Def) == 0 && Def->Output.Size >= VectorBytes &&
           holdsScalar(Def->Inputs[0], Bytes, Seen);
  case NdOp::CONCAT: {
    if (Def->NumInputs != 2)
      return false;
    if (Def->Inputs[1].Size == VectorBytes)
      return holdsScalar(Def->Inputs[1], Bytes, Seen);
    if (Def->Inputs[1].Size != Bytes)
      return false;
    const MedVar &Above = Def->Inputs[0];
    if (Above.isConst())
      return Above.ConstVal == 0;
    const MedOp *Kept = definition(Above);
    return Kept && sliceStart(*Kept) == Bytes;
  }
  default:
    return false;
  }
}

/// Whether anything but a later write that keeps them reads the bytes of
/// \p V above its low \p Bytes.
bool SignMasks::readAbove(const MedVar &V, unsigned Bytes,
                          ValueSet &Seen) const {
  if (Seen.size() >= limits::ir::kX86ScalarSignsWork)
    return true;
  if (!Seen.insert(medValueKey(V)).second)
    return false;
  const auto Found = Readers.find(medValueKey(V));
  if (Found == Readers.end())
    return false;
  // Lanes a scalar operation keeps are read where its result is.
  const auto OnlyKept = [&](const MedVar &Lanes) {
    const auto Users = Readers.find(medValueKey(Lanes));
    return Users == Readers.end() ||
           llvm::all_of(Users->second, [&](const Reader &User) {
             return User.Op && User.Op->Opcode == NdOp::CONCAT &&
                    User.Op->NumInputs == 2 && User.Op->Inputs[0] == Lanes &&
                    User.Op->Inputs[1] != Lanes &&
                    User.Op->Inputs[1].Size == Bytes &&
                    !readAbove(User.Op->Output, Bytes, Seen);
           });
  };
  return llvm::any_of(Found->second, [&](const Reader &R) {
    if (R.Phi)
      return readAbove(R.Phi->Output, Bytes, Seen);
    const MedOp &Op = *R.Op;
    switch (Op.Opcode) {
    case NdOp::SUBBYTES: {
      const auto Start = sliceStart(Op);
      if (!Start)
        return true;
      if (*Start == 0 && Op.Output.Size > Bytes)
        return readAbove(Op.Output, Bytes, Seen);
      return *Start + Op.Output.Size > Bytes && !OnlyKept(Op.Output);
    }
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_NOT:
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
      return readAbove(Op.Output, Bytes, Seen);
    case NdOp::CONCAT:
      return Op.NumInputs != 2 || Op.Inputs[1] != V ||
             readAbove(Op.Output, Bytes, Seen);
    default:
      return true;
    }
  });
}

bool SignMasks::rewrite(const std::function<int()> &NewTemp) {
  if (llvm::none_of(Func.Blocks, [](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, isVectorBitwise);
      }))
    return false;
  indexValues();
  std::vector<std::vector<std::pair<size_t, Match>>> Matches(
      Func.Blocks.size());
  bool Any = false;
  for (size_t B = 0; B < Func.Blocks.size(); ++B)
    for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I) {
      const MedOp &Op = Func.Blocks[B].Ops[I];
      const std::optional<Match> Found = match(Op);
      if (!Found)
        continue;
      ValueSet Written, Read;
      if (!holdsScalar(Op.Inputs[Found->Value], Found->Change.Bytes, Written) &&
          readAbove(Op.Output, Found->Change.Bytes, Read))
        continue;
      Matches[B].push_back({I, *Found});
      Any = true;
    }
  if (!Any)
    return false;
  // The indexes point into the operations, which move from here on.
  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    if (Matches[B].empty())
      continue;
    std::vector<MedOp> Ops;
    Ops.reserve(Func.Blocks[B].Ops.size() + Matches[B].size() * 7);
    auto Next = Matches[B].begin();
    for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I) {
      MedOp Op = std::move(Func.Blocks[B].Ops[I]);
      if (Next == Matches[B].end() || Next->first != I) {
        Ops.push_back(std::move(Op));
        continue;
      }
      const auto &[Change, Value] = (Next++)->second;
      const auto Emit = [&](NdOp Opcode, uint16_t Size,
                            std::initializer_list<MedVar> Inputs) {
        MedOp New;
        New.Opcode = Opcode;
        New.Addr = Op.Addr;
        New.Output.Kind = MedVar::Temp;
        New.Output.Id = NewTemp();
        New.Output.Size = Size;
        New.Output.TheArch = Op.Output.TheArch;
        for (const MedVar &Input : Inputs)
          New.addInput(Input);
        const MedVar Result = New.Output;
        Ops.push_back(std::move(New));
        return Result;
      };
      const auto Slice = [&](const MedVar &V, unsigned Start, uint16_t Size) {
        return Emit(NdOp::SUBBYTES, Size,
                    {V, MedVar::makeConst(Start, sizeof(uint32_t),
                                          ConstantAddressProvenance::Scalar)});
      };
      const uint16_t Bytes = Change.Bytes, Above = VectorBytes - Bytes;
      MedVar Scalar = Slice(Op.Inputs[Value], 0, Bytes);
      if (Change.Magnitude)
        Scalar = Emit(NdOp::FLOAT_ABS, Bytes, {Scalar});
      if (Change.Negated)
        Scalar = Emit(NdOp::FLOAT_NEG, Bytes, {Scalar});
      const MedVar Kept = Slice(Op.Inputs[Value], Bytes, Above);
      const MedVar Mask = Slice(Op.Inputs[1 - Value], Bytes, Above);
      const MedVar Lanes = Emit(Op.Opcode, Above, {Kept, Mask});
      Op.Opcode = NdOp::CONCAT;
      Op.Inputs[0] = Lanes;
      Op.Inputs[1] = Scalar;
      Ops.push_back(std::move(Op));
    }
    Func.Blocks[B].Ops = std::move(Ops);
  }
  return true;
}

} // namespace

bool readX86SignMasks(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                      const BinaryImage &Image,
                      const std::function<int()> &NewTemp) {
  if ((Architecture != Arch::X64 && Architecture != Arch::X86) ||
      Func.SkippedSSA)
    return false;
  // Windows passes a vector by its address: what arrives in a register is a
  // scalar.
  llvm::ArrayRef<uint64_t> ScalarArguments;
  if (Architecture == Arch::X64 && Format == BinaryFormat::COFF)
    ScalarArguments = getTargetRegInfo(Architecture).floatingParamRegs(Format);
  return SignMasks(Func, Image, ScalarArguments).rewrite(NewTemp);
}

} // namespace neverd
