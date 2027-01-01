//===- MedProbingLoads.cpp - Loads that matter for their fault ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Follows the address of a load back to the stack pointer or to a place in
/// the image, both of which are always mapped.
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedProbingLoads.h"

#include "../MedMemoryGuard.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/UnsignedBounds.h"
#include "neverd/libc/WindowsCRT.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <optional>
#include <set>

namespace neverd {

ProbingLoads::ProbingLoads(const MedFunc &Func, const BinaryImage *Image,
                           Arch TheArch, BinaryFormat Format,
                           const DispatcherArguments *Called)
    : Func(Func), Image(Image), Called(Called), TheArch(TheArch),
      Possible(Format == BinaryFormat::COFF && !Func.SkippedSSA &&
               !(Image && Image->ExceptionMetadata.GoModule)) {}

void ProbingLoads::index() {
  if (Indexed)
    return;
  Indexed = true;
  for (const MedBlock &Block : Func.Blocks) {
    Blocks.try_emplace(Block.Id, &Block);
    for (const PhiNode &Phi : Block.Phis)
      Phis.try_emplace({Phi.Output.Id, Phi.Output.SSAVer}, &Phi);
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Id >= 0 &&
          // An entry value's own copy defines nothing.
          !(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Op.Inputs[0].Id == Op.Output.Id &&
            Op.Inputs[0].SSAVer == Op.Output.SSAVer))
        Definitions.try_emplace({Op.Output.Id, Op.Output.SSAVer}, &Op);
  }
  for (const MedCallInfo &Call : Func.CallInfos)
    if (const auto Block = Blocks.find(Call.BlockId);
        Block != Blocks.end() && Call.OpIdx >= 0 &&
        static_cast<size_t>(Call.OpIdx) < Block->second->Ops.size() &&
        libc::returnsWindowsCRTVariable(Call.TargetName))
      RuntimeVariables.insert(&Block->second->Ops[Call.OpIdx]);
}

bool ProbingLoads::inExceptionPointers(MedVar Address) const {
  if (!Called || !Called->Exception)
    return false;
  for (int Depth = 0; Depth < limits::kMaxStackPtrTraceDepth; ++Depth) {
    if (Address.Id < 0)
      return false;
    const auto Definition = Definitions.find({Address.Id, Address.SSAVer});
    if (Definition == Definitions.end())
      return Address.Kind == MedVar::Reg &&
             Address.RegOff == *Called->Exception &&
             !Phis.count({Address.Id, Address.SSAVer});
    const MedOp &Op = *Definition->second;
    if (!(Op.Opcode == NdOp::COPY && Op.NumInputs == 1) &&
        !(Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
          Op.Inputs[1].isConst()))
      return false;
    Address = Op.Inputs[0];
  }
  return false;
}

bool ProbingLoads::staysMapped(const MedVar &Address, bool Write) {
  index();
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  std::map<ValueId, bool> &Known = Mapped[Write];
  // What a value says by itself; nothing where its definition decides.
  const auto Alone = [&](const MedVar &V) -> std::optional<bool> {
    if (V.isConst()) {
      const Segment *Mapping =
          Image ? Image->getSegmentFor(V.ConstVal) : nullptr;
      return Mapping && Mapping->isReadable() &&
             (!Write || Mapping->isWritable());
    }
    // C has no name for an address the machine leaves unspecified, such as one
    // from the stack pointer of a handler whose frame is not known.
    if (V.Kind == MedVar::Unspecified ||
        (V.Kind == MedVar::Reg && TRI.isStackPointer(V.RegOff)))
      return true;
    const ValueId Key{V.Id, V.SSAVer};
    if (Phis.count(Key))
      return std::nullopt;
    const auto Definition = Definitions.find(Key);
    if (V.Id < 0 || Definition == Definitions.end())
      // The caller's frame, or this one's where an exception handler enters.
      return V.Kind == MedVar::Reg &&
             (TRI.isFramePointer(V.RegOff) ||
              (Called && (Called->Frame.count(V.RegOff) ||
                          Called->Exception == V.RegOff)));
    if (!Definition->second->NumInputs)
      return false;
    switch (Definition->second->Opcode) {
    case NdOp::INT_ADD:
    case NdOp::INT_OR:
    case NdOp::COPY:
    case NdOp::SUBBYTES:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::INT_AND:
    case NdOp::INT_SUB:
      return std::nullopt;
    case NdOp::LOAD:
      // The exception's record and its context.
      return inExceptionPointers(Definition->second->Inputs[0]);
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
      return RuntimeVariables.count(Definition->second) != 0;
    default:
      return false;
    }
  };
  // The values an address made of others comes from.
  const auto Sources = [&](const ValueId &Key) {
    llvm::SmallVector<MedVar, 2> Inputs;
    if (const auto Phi = Phis.find(Key); Phi != Phis.end()) {
      for (const auto &Incoming : Phi->second->Args)
        Inputs.push_back(Incoming.second);
      return Inputs;
    }
    const MedOp &Op = *Definitions.find(Key)->second;
    Inputs.push_back(Op.Inputs[0]);
    if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_OR) &&
        Op.NumInputs > 1)
      Inputs.push_back(Op.Inputs[1]);
    return Inputs;
  };
  const auto Holds = [&](const MedVar &V) {
    const std::optional<bool> Own = Alone(V);
    return Own ? *Own : Known.at({V.Id, V.SSAVer});
  };
  if (const std::optional<bool> Own = Alone(Address))
    return *Own;
  // Sources come before what is made of them, but for the ways around a loop:
  // a pointer a loop steps on points where it started. All are taken for
  // mapped until one of their sources is not.
  std::vector<ValueId> Order;
  std::vector<std::pair<ValueId, bool>> Work{
      {{Address.Id, Address.SSAVer}, false}};
  while (!Work.empty()) {
    const auto [Key, Done] = Work.back();
    Work.pop_back();
    if (Done) {
      Order.push_back(Key);
      continue;
    }
    if (!Known.emplace(Key, true).second)
      continue;
    Work.emplace_back(Key, true);
    for (const MedVar &Source : Sources(Key))
      if (!Alone(Source))
        Work.emplace_back(ValueId{Source.Id, Source.SSAVer}, false);
  }
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const ValueId &Key : Order) {
      bool &Stays = Known.at(Key);
      if (!Stays)
        continue;
      const auto Inputs = Sources(Key);
      // An index stays in the object its base points into.
      Stays = Phis.count(Key) ? llvm::all_of(Inputs, Holds)
                              : llvm::any_of(Inputs, Holds);
      Changed |= !Stays;
    }
  }
  return Known.at({Address.Id, Address.SSAVer});
}

bool ProbingLoads::computedAlike(const MedVar &A, const MedVar &B,
                                 bool ThroughMemory) {
  index();
  int Budget = limits::kMaxStackPtrTraceDepth;
  return computedAlike(A, B, ThroughMemory, Budget);
}

bool ProbingLoads::computedAlike(const MedVar &A, const MedVar &B,
                                 bool ThroughMemory, int &Budget) {
  if (A.isConst() || B.isConst())
    return A.isConst() && B.isConst() && A.ConstVal == B.ConstVal;
  if (A.Id == B.Id && A.SSAVer == B.SSAVer)
    return true;
  if (A.Size != B.Size)
    return false;
  const auto DefinitionOf = [&](MedVar V) -> const MedOp * {
    while (Budget-- > 0) {
      const auto Found = Definitions.find({V.Id, V.SSAVer});
      if (V.Id < 0 || Found == Definitions.end())
        return nullptr;
      if (Found->second->Opcode != NdOp::COPY || !Found->second->NumInputs)
        return Found->second;
      V = Found->second->Inputs[0];
    }
    return nullptr;
  };
  const MedOp *Left = DefinitionOf(A), *Right = DefinitionOf(B);
  if (!Left || !Right)
    return false;
  if (Left == Right)
    return true;
  if (Left->Opcode != Right->Opcode || Left->NumInputs != Right->NumInputs ||
      !Left->NumInputs)
    return false;
  switch (Left->Opcode) {
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_LEFT:
  case NdOp::INT_AND:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::SUBBYTES:
    break;
  case NdOp::LOAD:
    if (ThroughMemory)
      break;
    return false;
  default:
    return false;
  }
  for (uint8_t I = 0; I < Left->NumInputs; ++I)
    if (!computedAlike(Left->Inputs[I], Right->Inputs[I], ThroughMemory,
                       Budget))
      return false;
  return true;
}

static uint64_t unsignedWidthMask(uint16_t Size) {
  return Size >= 8 ? UINT64_MAX : (uint64_t{1} << (Size * 8)) - 1;
}

std::optional<uint64_t> ProbingLoads::unsignedUpperBound(const MedVar &Value,
                                                         int &Budget) {
  index();
  if (!Value.Size || Value.Size > 8)
    return std::nullopt;
  const uint64_t Mask = unsignedWidthMask(Value.Size);
  if (Value.isConst())
    return Value.ConstVal & Mask;
  if (Budget-- <= 0 || Value.Id < 0 || Phis.count({Value.Id, Value.SSAVer}))
    return std::nullopt;
  const auto Found = Definitions.find({Value.Id, Value.SSAVer});
  if (Found == Definitions.end() || !Found->second->NumInputs)
    return std::nullopt;
  const MedOp &Op = *Found->second;
  const auto Input = [&](unsigned I) {
    return unsignedUpperBound(Op.Inputs[I], Budget);
  };
  if (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
      Op.Opcode == NdOp::SUBBYTES)
    return Input(0);
  if (Op.NumInputs != 2)
    return std::nullopt;
  if (Op.Opcode != NdOp::INT_LEFT && Op.Opcode != NdOp::INT_RIGHT &&
      (Op.Inputs[0].Size != Op.Output.Size ||
       Op.Inputs[1].Size != Op.Output.Size))
    return std::nullopt;
  if (Op.Opcode == NdOp::INT_AND)
    for (unsigned I = 0; I != 2; ++I)
      if (Op.Inputs[I].isConst())
        return Op.Inputs[I].ConstVal & unsignedWidthMask(Op.Inputs[I].Size);
  const auto Left = Input(0), Right = Input(1);
  if (!Left || !Right)
    return std::nullopt;
  switch (Op.Opcode) {
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_ADD:
  case NdOp::INT_MULT:
  case NdOp::INT_SUB:
    return unsignedBinaryUpperBound(Op.Opcode, *Left, *Right, Mask);
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT: {
    if (!Op.Inputs[1].isConst() || !Op.Output.Size)
      return std::nullopt;
    const unsigned Bits = Op.Inputs[0].Size * 8;
    const uint64_t Count = std::min<uint64_t>(
        Op.Inputs[1].ConstVal & unsignedWidthMask(Op.Inputs[1].Size), Bits);
    if (Count == Bits)
      return uint64_t{0};
    return unsignedBinaryUpperBound(Op.Opcode, *Left, Count, Mask);
  }
  default:
    return std::nullopt;
  }
}

std::optional<uint64_t>
ProbingLoads::positiveOffsetUpperBound(const MedVar &Base,
                                       const MedVar &Address, int &Budget) {
  if (Base.Size != Address.Size)
    return std::nullopt;
  int SameBudget = Budget;
  if (computedAlike(Base, Address, /*ThroughMemory=*/false, SameBudget))
    return 0;
  if (Budget-- <= 0 || Address.Id < 0 ||
      Phis.count({Address.Id, Address.SSAVer}))
    return std::nullopt;
  const auto Found = Definitions.find({Address.Id, Address.SSAVer});
  if (Found == Definitions.end() || !Found->second->NumInputs)
    return std::nullopt;
  const MedOp &Op = *Found->second;
  if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
      Op.Output.Size == Op.Inputs[0].Size)
    return positiveOffsetUpperBound(Base, Op.Inputs[0], Budget);
  if (Op.Opcode != NdOp::INT_ADD || Op.NumInputs != 2 ||
      Op.Output.Size != Op.Inputs[0].Size ||
      Op.Output.Size != Op.Inputs[1].Size)
    return std::nullopt;
  for (unsigned I = 0; I != 2; ++I) {
    const MedVar &Along = Op.Inputs[I];
    const MedVar &Offset = Op.Inputs[1 - I];
    const auto BasePart = positiveOffsetUpperBound(Base, Along, Budget);
    if (!BasePart)
      continue;
    std::optional<uint64_t> Addend;
    if (Offset.isConst())
      Addend = Offset.ConstVal & unsignedWidthMask(Offset.Size);
    else
      Addend = unsignedUpperBound(Offset, Budget);
    if (!Addend || *Addend > UINT64_MAX - *BasePart)
      return std::nullopt;
    return *BasePart + *Addend;
  }
  return std::nullopt;
}

bool ProbingLoads::coveredByAccess(const MedOp &Prior, const MedVar &Address,
                                   uint16_t Size) {
  uint16_t Width = 0;
  if (Prior.Opcode == NdOp::STORE && Prior.NumInputs >= 2)
    Width = Prior.Inputs[1].Size;
  else if (Prior.Opcode == NdOp::LOAD && Prior.NumInputs)
    Width = Prior.Output.Size;
  if (!Width || Width < Size)
    return false;
  int SameBudget = limits::kMaxStackPtrTraceDepth;
  if (computedAlike(Prior.Inputs[0], Address, /*ThroughMemory=*/false,
                    SameBudget))
    return true;
  int OffsetBudget = limits::kMaxStackPtrTraceDepth;
  const auto Offset =
      positiveOffsetUpperBound(Prior.Inputs[0], Address, OffsetBudget);
  return Offset && Size <= Width && *Offset <= uint64_t(Width - Size);
}

namespace {
bool isCall(const MedOp &Op) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
}
} // namespace

bool ProbingLoads::mayFault(const MedBlock &Block, size_t Index) {
  const MedOp &Load = Block.Ops[Index];
  if (!Possible || Load.Opcode != NdOp::LOAD || !Load.NumInputs ||
      staysMapped(Load.Inputs[0]))
    return false;
  const auto SamePlace = [&](const MedOp &Op) {
    return (Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD) &&
           coveredByAccess(Op, Load.Inputs[0], Load.Output.Size);
  };
  for (size_t I = Index + 1;
       I < Block.Ops.size() && Block.Ops[I].Addr == Load.Addr; ++I)
    if (Block.Ops[I].Opcode == NdOp::STORE && SamePlace(Block.Ops[I]))
      return false;
  // The one way here, as long as nothing on it may unmap the place.
  const MedBlock *At = &Block;
  for (int Steps = 0; Steps < limits::kMaxStackPtrTraceDepth; ++Steps) {
    while (Index-- > 0) {
      const MedOp &Op = At->Ops[Index];
      if (isCall(Op) || (Op.Opcode == NdOp::INTRINSIC &&
                         !isMemoryPreservingGuard(Op, TheArch)))
        return true;
      if (SamePlace(Op))
        return false;
    }
    if (At->Preds.size() != 1 || !At->ExceptionalPreds.empty())
      return true;
    const auto Before = Blocks.find(At->Preds.front());
    if (Before == Blocks.end())
      return true;
    At = Before->second;
    Index = At->Ops.size();
  }
  return true;
}

bool ProbingLoads::isTouch(const MedBlock &Block, size_t Index,
                           const MedOp &Load) {
  const MedOp &Store = Block.Ops[Index];
  if (!Possible || Load.Output.Size != Store.Inputs[1].Size ||
      !computedAlike(Load.Inputs[0], Store.Inputs[0],
                     /*ThroughMemory=*/true) ||
      staysMapped(Store.Inputs[0], /*Write=*/true))
    return false;
  std::set<int> Seen;
  std::vector<std::pair<const MedBlock *, size_t>> Work{{&Block, Index}};
  while (!Work.empty()) {
    auto [At, End] = Work.back();
    Work.pop_back();
    bool Open = true;
    while (Open && End-- > 0) {
      if (&At->Ops[End] == &Load)
        return true;
      Open = !isCall(At->Ops[End]);
    }
    if (Open)
      for (int Before : At->Preds)
        if (const auto Found = Blocks.find(Before);
            Found != Blocks.end() && Seen.insert(Before).second)
          Work.emplace_back(Found->second, Found->second->Ops.size());
  }
  return false;
}

} // namespace neverd
