//===- LowScalarConstant.cpp - Bounded integer constant evaluation -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shares width-correct scalar constant evaluation across LowIR analyses.

#include "neverd/ir/low/LowScalarConstant.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

std::optional<uint64_t> lowScalarConstantResult(
    const LowOp &Op,
    llvm::function_ref<std::optional<uint64_t>(const NdVar &)> ValueOf) {
  if (!Op.Output.Size || Op.Output.Size > 8 ||
      (!Op.Output.isReg() && !Op.Output.isTemp()) ||
      Op.NumInputs > std::size(Op.Inputs))
    return std::nullopt;
  const auto Mask = [](uint16_t Width) {
    return UINT64_MAX >> ((8 - Width) * 8);
  };
  // AArch64 immediates can retain their encoded scalar width. Coerce only
  // literal operands here; callback lookups must still see their exact lane.
  const auto NarrowLiteral = [&](const NdVar &V) {
    return V.isConst() && V.Size && V.Size < Op.Output.Size;
  };
  if (Op.NumInputs == 2 && Op.Output.Size > 1 &&
      (NarrowLiteral(Op.Inputs[0]) || NarrowLiteral(Op.Inputs[1])) &&
      (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB ||
       Op.Opcode == NdOp::INT_MULT || Op.Opcode == NdOp::INT_AND ||
       Op.Opcode == NdOp::INT_OR || Op.Opcode == NdOp::INT_XOR ||
       Op.Opcode == NdOp::INT_LEFT || Op.Opcode == NdOp::INT_RIGHT ||
       Op.Opcode == NdOp::INT_ASHR)) {
    LowOp Coerced = Op;
    for (unsigned I = 0; I != 2; ++I)
      if (NarrowLiteral(Coerced.Inputs[I])) {
        Coerced.Inputs[I].Offset &= Mask(Coerced.Inputs[I].Size);
        Coerced.Inputs[I].Size = Op.Output.Size;
      }
    return lowScalarConstantResult(Coerced, ValueOf);
  }
  std::optional<uint64_t> Result;
  if (Op.NumInputs == 1 &&
      (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
       Op.Opcode == NdOp::INT_SEXT || Op.Opcode == NdOp::INT_NOT ||
       Op.Opcode == NdOp::INT_NEGATE || Op.Opcode == NdOp::INT_NEG2 ||
       Op.Opcode == NdOp::BOOL_NOT)) {
    const auto Width = Op.Inputs[0].Size;
    const bool Extension =
        Op.Opcode == NdOp::INT_ZEXT || Op.Opcode == NdOp::INT_SEXT;
    if (!Width || Width > Op.Output.Size ||
        (Op.Opcode == NdOp::BOOL_NOT && (Width != 1 || Op.Output.Size != 1)) ||
        (!Extension && Width != Op.Output.Size))
      return std::nullopt;
    if (auto Value = ValueOf(Op.Inputs[0])) {
      const uint64_t Bits = *Value & Mask(Width);
      if (Op.Opcode == NdOp::INT_SEXT)
        Result = llvm::APInt(Width * 8, Bits)
                     .sextOrTrunc(Op.Output.Size * 8)
                     .getZExtValue();
      else if (Op.Opcode == NdOp::INT_NOT || Op.Opcode == NdOp::INT_NEGATE)
        Result = ~Bits;
      else if (Op.Opcode == NdOp::INT_NEG2)
        Result = uint64_t{0} - Bits;
      else
        Result = Op.Opcode == NdOp::BOOL_NOT ? !Bits : Bits;
    }
  } else if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2) {
    const unsigned Width = Op.Inputs[0].Size;
    const auto &Offset = Op.Inputs[1];
    if (Width < Op.Output.Size || Width > sizeof(uint64_t) ||
        !Offset.isConst() || !Offset.Size || Offset.Size > sizeof(uint64_t) ||
        isAddressProvenance(Offset.Provenance))
      return std::nullopt;
    // A literal in-range offset defines a total slice even for an unknown
    // input word. Shape queries keep the actual offset when testing the op.
    const uint64_t Byte = Offset.Offset & Mask(Offset.Size);
    if (Byte <= Width - Op.Output.Size)
      if (const auto Value = ValueOf(Op.Inputs[0]))
        Result = *Value >> (8 * Byte);
  } else if (Op.NumInputs == 2 && Op.Output.Size == 1 && Op.Inputs[0].Size &&
             Op.Inputs[0].Size <= 8 && Op.Inputs[0].Size == Op.Inputs[1].Size &&
             (Op.Opcode == NdOp::INT_EQUAL || Op.Opcode == NdOp::INT_NOTEQUAL ||
              Op.Opcode == NdOp::INT_LESS || Op.Opcode == NdOp::INT_LESSEQUAL ||
              Op.Opcode == NdOp::INT_SLESS ||
              Op.Opcode == NdOp::INT_SLESSEQUAL ||
              Op.Opcode == NdOp::INT_SBOR)) {
    const auto Left = ValueOf(Op.Inputs[0]);
    const auto Right = ValueOf(Op.Inputs[1]);
    if (Left && Right) {
      const auto Width = Op.Inputs[0].Size;
      if (Op.Opcode != NdOp::INT_SBOR)
        return compareLowIntegers(Op.Opcode, Width, *Left, *Right);
      const uint64_t L = *Left & Mask(Width), R = *Right & Mask(Width);
      bool Overflow;
      (void)llvm::APInt(Width * 8, L)
          .ssub_ov(llvm::APInt(Width * 8, R), Overflow);
      return Overflow;
    }
  } else if (Op.NumInputs == 2 &&
             (Op.Opcode == NdOp::INT_LEFT || Op.Opcode == NdOp::INT_RIGHT ||
              Op.Opcode == NdOp::INT_ASHR) &&
             Op.Inputs[0].Size == Op.Output.Size &&
             Op.Inputs[1].Size == Op.Output.Size) {
    const auto Left = ValueOf(Op.Inputs[0]);
    const auto Right = ValueOf(Op.Inputs[1]);
    if (Left && Right) {
      const unsigned Bits = Op.Output.Size * 8;
      const llvm::APInt Value(Bits, *Left);
      const unsigned Count =
          unsigned(std::min<uint64_t>(*Right & Mask(Op.Output.Size), Bits));
      // ISA count masking belongs to the lifter. LowIR shifts saturate at
      // their declared width; never perform an out-of-range host shift.
      Result = (Op.Opcode == NdOp::INT_LEFT ? Value.shl(Count)
                : Op.Opcode == NdOp::INT_RIGHT
                    ? Value.lshr(Count)
                    : Value.ashr(std::min(Count, Bits - 1)))
                   .getZExtValue();
    }
  } else if (Op.NumInputs == 2 &&
             (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB ||
              Op.Opcode == NdOp::INT_MULT || Op.Opcode == NdOp::INT_XOR ||
              Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR ||
              Op.Opcode == NdOp::BOOL_AND || Op.Opcode == NdOp::BOOL_OR ||
              Op.Opcode == NdOp::BOOL_XOR) &&
             Op.Inputs[0].Size == Op.Output.Size &&
             Op.Inputs[1].Size == Op.Output.Size) {
    if ((Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_SUB) &&
        Op.Inputs[0] == Op.Inputs[1] &&
        (Op.Inputs[0].isReg() || Op.Inputs[0].isTemp()))
      Result = 0;
    else {
      const auto Left = ValueOf(Op.Inputs[0]);
      const auto Right = ValueOf(Op.Inputs[1]);
      const uint64_t WidthMask = Mask(Op.Output.Size);
      if (Op.Opcode == NdOp::INT_AND && ((Left && (*Left & WidthMask) == 0) ||
                                         (Right && (*Right & WidthMask) == 0)))
        Result = 0;
      else if (Op.Opcode == NdOp::INT_OR &&
               ((Left && (*Left & WidthMask) == WidthMask) ||
                (Right && (*Right & WidthMask) == WidthMask)))
        Result = WidthMask;
      else if (Left && Right) {
        if (Op.Opcode == NdOp::BOOL_AND || Op.Opcode == NdOp::BOOL_OR ||
            Op.Opcode == NdOp::BOOL_XOR) {
          if (Op.Output.Size != 1)
            return std::nullopt;
          const bool L = (*Left & UINT8_MAX) != 0;
          const bool R = (*Right & UINT8_MAX) != 0;
          Result = Op.Opcode == NdOp::BOOL_AND  ? L && R
                   : Op.Opcode == NdOp::BOOL_OR ? L || R
                                                : L != R;
        } else
          Result = Op.Opcode == NdOp::INT_ADD    ? *Left + *Right
                   : Op.Opcode == NdOp::INT_SUB  ? *Left - *Right
                   : Op.Opcode == NdOp::INT_MULT ? *Left * *Right
                   : Op.Opcode == NdOp::INT_AND  ? *Left & *Right
                   : Op.Opcode == NdOp::INT_OR   ? *Left | *Right
                                                 : *Left ^ *Right;
      }
    }
  } else if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
             Op.Inputs[0].Size && Op.Inputs[0].Size <= sizeof(uint64_t) &&
             Op.Inputs[1].Size == Op.Output.Size &&
             Op.Inputs[2].Size == Op.Output.Size) {
    if (const auto Cond = ValueOf(Op.Inputs[0]))
      Result = ValueOf(Op.Inputs[(*Cond & Mask(Op.Inputs[0].Size)) ? 1 : 2]);
  }
  return Result ? std::optional<uint64_t>{*Result & Mask(Op.Output.Size)}
                : std::nullopt;
}

namespace {
using ValueLookup = llvm::function_ref<std::optional<uint64_t>(const NdVar &)>;

// Pack storage into words without promoting the proof to word granularity.
// A byte mask retains partial-register writes, including unaligned ranges.
// Replacing an aligned constant updates one existing node instead of freeing
// and allocating eight byte nodes on every machine operation.
class RegisterConstants {
  static constexpr unsigned WordBytes = sizeof(uint64_t);
  struct Word {
    uint64_t Bits = 0;
    uint8_t Known = 0;
  };
  std::map<uint64_t, Word> Words;

  static uint64_t base(uint64_t Offset) {
    return Offset & ~(uint64_t{WordBytes} - 1);
  }
  static uint64_t bitsMask(unsigned Size) {
    return UINT64_MAX >> ((WordBytes - Size) * 8);
  }
  static uint8_t byteMask(unsigned Begin, unsigned Size) {
    return static_cast<uint8_t>(((1U << Size) - 1) << Begin);
  }

public:
  void clear() { Words.clear(); }

  std::optional<uint64_t> read(uint64_t Offset, unsigned Size) const {
    uint64_t Bits = 0;
    for (unsigned I = 0; I < Size;) {
      const auto Address = Offset + I;
      const auto Begin = static_cast<unsigned>(Address - base(Address));
      const unsigned Count = std::min(Size - I, WordBytes - Begin);
      const auto Found = Words.find(base(Address));
      const auto Mask = byteMask(Begin, Count);
      if (Found == Words.end() || (Found->second.Known & Mask) != Mask)
        return {};
      Bits |= ((Found->second.Bits >> (Begin * 8)) & bitsMask(Count))
              << (I * 8);
      I += Count;
    }
    return Bits;
  }

  void write(uint64_t Offset, unsigned Size, uint64_t Bits) {
    for (unsigned I = 0; I < Size;) {
      const auto Address = Offset + I;
      const auto Begin = static_cast<unsigned>(Address - base(Address));
      const unsigned Count = std::min(Size - I, WordBytes - Begin);
      auto &Value = Words[base(Address)];
      const uint64_t Mask = bitsMask(Count) << (Begin * 8);
      Value.Bits =
          (Value.Bits & ~Mask) | ((Bits >> (I * 8)) << (Begin * 8) & Mask);
      Value.Known |= byteMask(Begin, Count);
      I += Count;
    }
  }

  void forget(uint64_t Offset, unsigned Size) {
    const uint64_t End = Offset + Size;
    // Visit only materialized words, even for a very wide unknown output.
    for (auto It = Words.lower_bound(base(Offset));
         It != Words.end() && It->first < End;) {
      const auto Begin =
          static_cast<unsigned>(Offset > It->first ? Offset - It->first : 0);
      const auto Count = static_cast<unsigned>(
          std::min<uint64_t>(WordBytes, End - It->first) - Begin);
      It->second.Known &= ~byteMask(Begin, Count);
      if (!It->second.Known)
        It = Words.erase(It);
      else
        ++It;
    }
  }
};

using ScalarSelection = llvm::function_ref<bool(const LowOp &)>;
using ScalarObservation = llvm::function_ref<void(const LowOp &, ValueLookup)>;

void visitScalarValues(const LowBlock &Block, RegisterConstants &Registers,
                       ScalarSelection Select, ScalarObservation Observe,
                       bool NumericOnly) {
  std::map<uint64_t, std::pair<uint16_t, uint64_t>> Temps;
  va_t Instruction = InvalidVA;
  auto ValueOf = [&](const NdVar &Value) -> std::optional<uint64_t> {
    if (!Value.Size || Value.Size > sizeof(uint64_t))
      return {};
    if (Value.isConst() &&
        (!NumericOnly || !isAddressProvenance(Value.Provenance)))
      return Value.Offset & (UINT64_MAX >> ((8 - Value.Size) * 8));
    if (Value.isTemp()) {
      const auto It = Temps.find(Value.Offset);
      if (It != Temps.end() && It->second.first == Value.Size)
        return It->second.second;
      return {};
    }
    if (!Value.isReg() || Value.Offset > UINT64_MAX - Value.Size)
      return {};
    return Registers.read(Value.Offset, Value.Size);
  };
  size_t BoundaryIndex = 0;
  for (size_t Index = 0; Index < Block.Ops.size(); ++Index) {
    const auto &Op = Block.Ops[Index];
    while (BoundaryIndex < Block.InstructionBoundaries.size() &&
           Block.InstructionBoundaries[BoundaryIndex].FirstOp +
                   Block.InstructionBoundaries[BoundaryIndex].OpCount <=
               Index)
      ++BoundaryIndex;
    // Temporaries belong to an execution unit. A delayed transfer captures
    // its target before the slot and reads that same temporary afterwards,
    // although its operations retain the two physical instruction addresses.
    const va_t Owner =
        BoundaryIndex < Block.InstructionBoundaries.size() &&
                Block.InstructionBoundaries[BoundaryIndex].FirstOp <= Index
            ? Block.InstructionBoundaries[BoundaryIndex].Address
            : Op.Addr;
    if (Owner != Instruction) {
      Temps.clear();
      Instruction = Owner;
    }
    if (Select(Op))
      Observe(Op, ValueOf);
    const auto IntrinsicId =
        Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                Op.Inputs[0].isConst() &&
                Op.Inputs[0].Size == sizeof(Intrinsic) &&
                Op.Inputs[0].Offset < static_cast<uint64_t>(Intrinsic::_Count)
            ? static_cast<Intrinsic>(Op.Inputs[0].Offset)
            : Intrinsic::None;
    // A taken BISL or BISLED may update interrupt mode between sampling
    // its target and using it. This leaves the captured word and GPRs
    // intact. Keep malformed effects as barriers.
    if (IntrinsicId == Intrinsic::SPUSetInterrupts &&
        spu::effect(IntrinsicId)->matches(Arch::SPU, Op, [](const NdVar &V) {
          return V.Offset;
        }))
      continue;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode == NdOp::INTRINSIC && !mipsScalarLowShapeIsValid(Op) &&
         !onlyChecksForAFault(IntrinsicId) &&
         !intrinsicWritesOnlyItsOutput(IntrinsicId) &&
         // A non-writeback address load kills its destination, not an
         // unrelated register between MOVZ and MOVK. Never fold the load.
         !lowAArch64AddressLoadShapeIsValid(Op) &&
         // A scalar PAC or AUT changes only its destination on the
         // continuing path. In particular AUTIASP invalidates LR, not
         // an integer literal just installed in w0. Do not fold the
         // authenticated value itself or extend this to branches.
         !aarch64PAuthOperation(IntrinsicId))) {
      Registers.clear();
      Temps.clear();
      continue;
    }
    const auto &Output = Op.Output;
    if (!Output.Size || (!Output.isReg() && !Output.isTemp()))
      continue;
    const auto Result =
        Op.MemoryOrdering == NdMemoryOrdering::None &&
                Op.MemoryAddressSpace == NdMemoryAddressSpace::Default
            ? lowScalarConstantResult(Op, ValueOf)
            : std::nullopt;
    if (Output.isTemp()) {
      if (Output.Offset > UINT64_MAX - Output.Size) {
        Temps.clear();
        continue;
      }
      // Known temporaries hold at most one scalar word. Visit just the
      // overlapping range, including a prior word's partial tail.
      const uint64_t Back = sizeof(uint64_t) - 1;
      for (auto It = Temps.lower_bound(
               Output.Offset > Back ? Output.Offset - Back : 0);
           It != Temps.end() && It->first < Output.Offset + Output.Size;) {
        if (Output.Offset < It->first + It->second.first)
          It = Temps.erase(It);
        else
          ++It;
      }
      if (Result)
        Temps[Output.Offset] = {Output.Size, *Result};
    } else if (Output.Offset <= UINT64_MAX - Output.Size) {
      // Erase overlapping byte facts even for a wide unknown result. Never
      // interpret an architectural subregister write as a whole GPR write.
      if (Result)
        Registers.write(Output.Offset, Output.Size, *Result);
      else
        Registers.forget(Output.Offset, Output.Size);
    } else
      Registers.clear();
  }
}

bool visitScalarBlockValues(llvm::ArrayRef<LowBlock> Blocks,
                            ScalarSelection Select, ScalarObservation Observe,
                            size_t &Remaining, bool NumericOnly = false) {
  for (const auto &Block : Blocks) {
    if (Block.Ops.size() > Remaining) {
      Remaining = 0;
      return false;
    }
    Remaining -= Block.Ops.size();
    if (llvm::none_of(Block.Ops, Select))
      continue;
    RegisterConstants Registers;
    visitScalarValues(Block, Registers, Select, Observe, NumericOnly);
  }
  return true;
}

bool visitInheritedScalarValues(
    const CallRegisterBodyView &Function, ScalarSelection Pending,
    ScalarObservation Observe, size_t &Remaining,
    bool AllowPartialForks = false, bool NumericOnly = false,
    llvm::function_ref<bool(const LowBlock &)> EquivalentDetour = {}) {
  if (!lowBlocksShowEveryEntry(Function))
    return true;
  const auto Spend = [&](size_t Count) {
    if (Count > Remaining) {
      Remaining = 0;
      return false;
    }
    Remaining -= Count;
    return true;
  };
  if (!Spend(Function.Blocks.size()))
    return false;
  llvm::DenseMap<int, const LowBlock *> Blocks;
  Blocks.reserve(Function.Blocks.size());
  for (const auto &Block : Function.Blocks)
    if (!Blocks.try_emplace(Block.Id, &Block).second)
      return true;
  const auto EquivalentPredecessor = [&](const LowBlock &Join) {
    const LowBlock *First = Blocks.lookup(Join.Preds[0]);
    const LowBlock *Second = Blocks.lookup(Join.Preds[1]);
    if (!First || !Second || First == Second)
      return static_cast<const LowBlock *>(nullptr);
    for (const auto [Head, Detour] :
         {std::pair{First, Second}, std::pair{Second, First}})
      if (Head->Succs.size() == 2 && llvm::is_contained(Head->Succs, Join.Id) &&
          llvm::is_contained(Head->Succs, Detour->Id) &&
          Head->ExceptionalSuccs.empty() && Head->ExceptionalPreds.empty() &&
          Detour->Preds.size() == 1 && Detour->Preds.front() == Head->Id &&
          Detour->Succs.size() == 1 && Detour->Succs.front() == Join.Id &&
          Detour->ExceptionalPreds.empty() &&
          Detour->ExceptionalSuccs.empty() && EquivalentDetour(*Detour))
        return Head;
    return static_cast<const LowBlock *>(nullptr);
  };
  for (const auto &Block : Function.Blocks) {
    if (llvm::none_of(Block.Ops, Pending))
      continue;
    llvm::SmallVector<const LowBlock *, 8> Path{&Block};
    llvm::SmallDenseSet<int, 8> Visited{Block.Id};
    bool Cyclic = false;
    while (Path.back() != &Function.Blocks.front()) {
      const auto &Current = *Path.back();
      if (!Spend(1))
        return false;
      if (!Current.ExceptionalPreds.empty())
        break;
      if (EquivalentDetour && Current.Preds.size() == 2)
        if (const LowBlock *Head = EquivalentPredecessor(Current)) {
          if (!Visited.insert(Head->Id).second) {
            Cyclic = true;
            break;
          }
          Path.push_back(Head);
          continue;
        }
      if (Current.Preds.size() != 1)
        break;
      const auto Found = Blocks.find(Current.Preds.front());
      if (Found == Blocks.end())
        break;
      const auto &Pred = *Found->second;
      if ((!AllowPartialForks && Pred.Succs.size() > 2) ||
          !llvm::is_contained(Pred.Succs, Current.Id) ||
          !Pred.ExceptionalSuccs.empty() || !Pred.ExceptionalPreds.empty() ||
          Pred.InstructionBoundaries.empty())
        break;
      const auto &Edge = Pred.InstructionBoundaries.back();
      if (!Edge.Size || Edge.Address < Pred.StartAddr ||
          Edge.Address >= Pred.EndAddr ||
          Edge.Size != Pred.EndAddr - Edge.Address ||
          Edge.FirstOp > Pred.Ops.size() ||
          Edge.OpCount != Pred.Ops.size() - Edge.FirstOp)
        break;
      const bool Conditional = hasLowInstructionControlFlag(
          Edge.ControlFlags, LowInstructionControlFlag::Conditional);
      const bool Direct =
          Edge.Control == LowInstructionControl::Branch && Edge.Immediate &&
          !hasLowInstructionControlFlag(Edge.ControlFlags,
                                        LowInstructionControlFlag::Indirect);
      // A register installed before a branch reaches either arm with a
      // unique predecessor. For call recovery require both ordinary edges
      // and an unconditional execution of the setup before the transfer.
      if (!AllowPartialForks && Conditional) {
        if (!Direct || Pred.Succs.size() != 2 || !Edge.OpCount ||
            Edge.DelaySlot || *Edge.Immediate == Pred.EndAddr ||
            hasLowInstructionControlFlag(
                Edge.ControlFlags, LowInstructionControlFlag::InstructionGuard))
          break;
        const auto &Jump = Pred.Ops.back();
        if (Jump.Opcode != NdOp::COND_BR || Jump.Addr != Edge.Address ||
            Jump.NumInputs != 2 || !Jump.Inputs[0].isConst() ||
            Jump.Inputs[0].Offset != *Edge.Immediate)
          break;
        const auto *A = Blocks.lookup(Pred.Succs[0]);
        const auto *B = Blocks.lookup(Pred.Succs[1]);
        if (!A || !B ||
            !((A->StartAddr == *Edge.Immediate &&
               B->StartAddr == Pred.EndAddr) ||
              (B->StartAddr == *Edge.Immediate &&
               A->StartAddr == Pred.EndAddr)))
          break;
        if (!Spend(A->Preds.size()) || !Spend(B->Preds.size()))
          return false;
        if (!llvm::is_contained(A->Preds, Pred.Id) ||
            !llvm::is_contained(B->Preds, Pred.Id))
          break;
      } else if (!AllowPartialForks && Pred.Succs.size() != 1)
        break;
      const bool Taken = Direct && *Edge.Immediate == Current.StartAddr;
      const bool Fallthrough = (Edge.Control == LowInstructionControl::None ||
                                (Direct && Conditional)) &&
                               Pred.EndAddr == Current.StartAddr;
      if (!Taken && !Fallthrough)
        break;
      if (!Visited.insert(Pred.Id).second) {
        Cyclic = true;
        break;
      }
      Path.push_back(&Pred);
    }
    if (Cyclic || Path.size() == 1)
      continue;
    RegisterConstants Registers;
    for (const LowBlock *Part : llvm::reverse(Path)) {
      if (!Spend(Part->Ops.size()))
        return false;
      visitScalarValues(
          *Part, Registers,
          [&](const LowOp &Op) { return Part == &Block && Pending(Op); },
          Observe, NumericOnly);
    }
  }
  return true;
}

} // namespace

std::map<SourceCallOccurrenceKey, va_t>
constantRegisterCallTargets(const LowFunc &Function) {
  return constantRegisterCallTargets(CallRegisterBodyView(Function));
}

std::map<SourceCallOccurrenceKey, va_t>
constantRegisterCallTargets(const CallRegisterBodyView &Function) {
  std::map<SourceCallOccurrenceKey, va_t> Targets;
  std::set<SourceCallOccurrenceKey> Seen, Repeated;
  size_t Remaining = limits::ir::kConstantRegisterCallOperations;
  const auto Select = [](const LowOp &Op) {
    return Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs == 1 &&
           !Op.Inputs[0].isConst();
  };
  const bool Complete = visitScalarBlockValues(
      Function.Blocks, Select,
      [&](const LowOp &Op, ValueLookup ValueOf) {
        if (const auto Site = sourceCallOccurrenceKey(Op)) {
          if (!Seen.insert(*Site).second) {
            Targets.erase(*Site);
            Repeated.insert(*Site);
          } else if (const auto Target = ValueOf(Op.Inputs[0]))
            Targets.emplace(*Site, *Target);
        }
      },
      Remaining);
  if (!Complete)
    return {};
  if (Targets.size() + Repeated.size() == Seen.size())
    return Targets;
  if (!visitInheritedScalarValues(
          Function,
          [&](const LowOp &Op) {
            if (Select(Op))
              if (const auto Site = sourceCallOccurrenceKey(Op))
                return !Targets.count(*Site) && !Repeated.count(*Site);
            return false;
          },
          [&](const LowOp &Op, ValueLookup ValueOf) {
            if (const auto Target = ValueOf(Op.Inputs[0]))
              Targets.emplace(*sourceCallOccurrenceKey(Op), *Target);
          },
          Remaining))
    return {};
  return Targets;
}

LowCallRegisterConstant
constantRegisterValueAtCall(const LowFunc &Function,
                            const SourceCallOccurrenceKey &Site,
                            const NdVar &Register) {
  LowCallRegisterConstant Result;
  if (!Register.isReg() || !Register.Size || Register.Size > 8)
    return Result;
  size_t Remaining = limits::ir::kConstantRegisterCallOperations;
  const bool Complete = visitScalarBlockValues(
      Function.Blocks,
      [&](const LowOp &Op) { return sourceCallOccurrenceKey(Op) == Site; },
      [&](const LowOp &, ValueLookup ValueOf) {
        if (Result.OccurrenceFound)
          Result.Value.reset();
        else {
          Result.OccurrenceFound = true;
          Result.Value = ValueOf(Register);
        }
      },
      Remaining);
  if (!Complete) {
    Result = {};
    Result.BudgetExceeded = true;
  }
  return Result;
}

std::map<const LowOp *, uint64_t> lowIntrinsicRegisterConstants(
    const LowFunc &Function, const NdVar &Register,
    llvm::function_ref<bool(const LowOp &)> Select,
    llvm::function_ref<bool(const LowBlock &)> EquivalentDetour) {
  std::map<const LowOp *, uint64_t> Result;
  size_t Matching = 0;
  size_t Remaining = limits::ir::kConstantRegisterCallOperations;
  const auto Observe = [&](const LowOp &Op, ValueLookup ValueOf) {
    if (const auto Value = ValueOf(Register))
      Result.try_emplace(&Op, *Value);
  };
  if (!visitScalarBlockValues(
          Function.Blocks, Select,
          [&](const LowOp &Op, ValueLookup ValueOf) {
            ++Matching;
            Observe(Op, ValueOf);
          },
          Remaining, /*NumericOnly=*/true))
    return {};
  if (Result.size() != Matching &&
      !visitInheritedScalarValues(
          CallRegisterBodyView(Function),
          [&](const LowOp &Op) { return Select(Op) && !Result.count(&Op); },
          Observe, Remaining, /*AllowPartialForks=*/true, /*NumericOnly=*/true,
          EquivalentDetour))
    return {};
  return Result;
}

std::set<const LowOp *>
lowBlockAbsorbingConstants(llvm::ArrayRef<LowBlock> Blocks, size_t &Remaining) {
  std::set<const LowOp *> Result;
  const bool Complete = visitScalarBlockValues(
      Blocks,
      [](const LowOp &Op) {
        return (Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR) &&
               Op.NumInputs == 2;
      },
      [&](const LowOp &Op, ValueLookup ValueOf) {
        LowOp Folded = Op;
        for (unsigned I = 0; I != 2; ++I)
          if (const auto Value = ValueOf(Op.Inputs[I]))
            Folded.Inputs[I] = NdVar::scalar(*Value, Op.Inputs[I].Size);
        if (lowAbsorbingConstant(Folded))
          Result.insert(&Op);
      },
      Remaining, true);
  return Complete ? Result : std::set<const LowOp *>{};
}

} // namespace neverd
