//===- BlockRegisterConstant.h - Constant registers -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Scalar register constants and bit-mask identities shared by IR consumers.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_BLOCKREGISTERCONSTANT_H
#define NEVERD_IR_LOW_BLOCKREGISTERCONSTANT_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

/// Whether \p Op XORs a register or temporary with itself: a machine zero
/// idiom at any width, 128/256/512-bit vector containers included, which
/// reads nothing of its input.  An effect-bearing operation or a slice of
/// another width is no such idiom.
inline bool isLowSelfXor(const LowOp &Op) {
  return Op.Opcode == NdOp::INT_XOR && Op.NumInputs == 2 &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         (Op.Output.isReg() || Op.Output.isTemp()) && Op.Output.Size &&
         (Op.Inputs[0].isReg() || Op.Inputs[0].isTemp()) &&
         Op.Inputs[0] == Op.Inputs[1] && Op.Output.Size == Op.Inputs[0].Size;
}

/// A scalar bit mask that fixes the result regardless of the other operand.
/// Callers must establish scalar provenance and matching operand widths.
inline std::optional<uint64_t>
absorbingBitwiseConstant(NdOp Opcode, uint16_t Bytes, uint64_t Value) {
  if (!Bytes || Bytes > sizeof(uint64_t))
    return std::nullopt;
  const uint64_t Mask = Bytes == sizeof(uint64_t)
                            ? ~uint64_t{0}
                            : (uint64_t{1} << (8 * Bytes)) - 1;
  if (Opcode == NdOp::INT_OR && (Value & Mask) == Mask)
    return Mask;
  if (Opcode == NdOp::INT_AND && (Value & Mask) == 0)
    return 0;
  return std::nullopt;
}

/// The constant `or r, -1` or `and r, 0` writes whatever the register held
/// (MSVC sets a register to all ones or zero this way): such an op reads
/// nothing of its register input.
inline std::optional<uint64_t> lowAbsorbingConstant(const LowOp &Op) {
  if ((Op.Opcode != NdOp::INT_OR && Op.Opcode != NdOp::INT_AND) ||
      Op.NumInputs != 2 || Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !(Op.Output.isReg() || Op.Output.isTemp()) || !Op.Output.Size ||
      Op.Output.Size > 8)
    return std::nullopt;
  for (unsigned I = 0; I < 2; ++I) {
    const NdVar &C = Op.Inputs[I];
    if (!C.isConst() || isAddressProvenance(C.Provenance) ||
        C.Size != Op.Output.Size || Op.Inputs[1 - I].Size != Op.Output.Size)
      continue;
    if (const auto Value =
            absorbingBitwiseConstant(Op.Opcode, Op.Output.Size, C.Offset))
      return Value;
  }
  return std::nullopt;
}

/// The constant register \p Offset of \p Size holds before Ops[End], when
/// the block sets it to one there (`mov w8, #93` writes w8, then extends it
/// into x8).  A write this cannot follow leaves the value unknown.
inline std::optional<uint64_t>
blockRegisterConstant(const std::vector<LowOp> &Ops, size_t End,
                      uint64_t Offset, uint16_t Size) {
  for (size_t K = End; K-- > 0;) {
    const LowOp &Op = Ops[K];
    if (!Op.Output.isReg() || Op.Output.Offset >= Offset + Size ||
        Offset >= Op.Output.Offset + Op.Output.Size)
      continue;
    // An OR of two constants is their value: `orr x8, xzr, #0x7c`, which Go's
    // assembler emits for a bitmask constant MOVZ could also encode, and for
    // which Capstone names no MOV alias.
    if (Op.Opcode == NdOp::INT_OR && Op.NumInputs == 2 &&
        Op.Output.Offset == Offset && Op.Output.Size == Size &&
        Op.Inputs[0].isConst() && Op.Inputs[1].isConst()) {
      const uint64_t Value = Op.Inputs[0].Offset | Op.Inputs[1].Offset;
      return Size >= 8 ? Value : Value & ((uint64_t{1} << (8 * Size)) - 1);
    }
    if (Op.Output.Offset != Offset || Op.Output.Size != Size ||
        Op.NumInputs != 1)
      return std::nullopt;
    if (Op.Opcode == NdOp::COPY && Op.Inputs[0].isConst())
      return Size >= 8
                 ? Op.Inputs[0].Offset
                 : Op.Inputs[0].Offset & ((uint64_t{1} << (8 * Size)) - 1);
    if (Op.Opcode != NdOp::INT_ZEXT || !Op.Inputs[0].isReg() ||
        Op.Inputs[0].Offset != Offset || Op.Inputs[0].Size >= Size)
      return std::nullopt;
    Size = Op.Inputs[0].Size;
  }
  return std::nullopt;
}

/// What \p Op does to the constant the low byte of \p Register holds:
/// nothing (nullopt), sets it to one, or leaves it unknown (negative).  A
/// call leaves it unknown, a write to another byte of the register (AH)
/// leaves it alone, and so does an extension of the register itself
/// (`xor eax, eax` writes EAX and zero-extends it into RAX).
inline std::optional<int16_t> lowByteWrite(const LowOp &Op, uint64_t Register) {
  if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
    return int16_t{-1};
  const NdVar &Out = Op.Output;
  if (!Out.isReg() || Out.Size == 0 || Out.Offset > Register ||
      Out.Offset + Out.Size <= Register)
    return std::nullopt;
  if (Out.Offset != Register)
    return int16_t{-1};
  if (Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 && Op.Inputs[0].isConst())
    return static_cast<int16_t>(Op.Inputs[0].Offset & 0xFF);
  if ((Op.Opcode == NdOp::INT_ZEXT || Op.Opcode == NdOp::INT_SEXT ||
       Op.Opcode == NdOp::COPY) &&
      Op.NumInputs >= 1 && Op.Inputs[0].isReg() &&
      Op.Inputs[0].Offset == Register)
    return std::nullopt;
  return int16_t{-1};
}

/// The constant the low byte of \p Register holds where the call at
/// \p CallIndex of \p Ops reads it: the last write of that byte before the
/// call (lowByteWrite).  Nullopt where another kind of write, an earlier
/// call or the block's start comes first.
inline std::optional<uint8_t> lowByteConstantAtCall(llvm::ArrayRef<LowOp> Ops,
                                                    size_t CallIndex,
                                                    uint64_t Register) {
  for (size_t I = std::min(CallIndex, Ops.size()); I-- > 0;)
    if (const std::optional<int16_t> Written = lowByteWrite(Ops[I], Register))
      return *Written < 0
                 ? std::nullopt
                 : std::optional<uint8_t>(static_cast<uint8_t>(*Written));
  return std::nullopt;
}

/// The successor a block enters with \p Register zero because it ends by
/// branching on that: the target of `test r, r; je`, or the fall-through of
/// `test r, r; jne` (\p Taken says which), at any width of the register.
/// Nullopt where the block ends another way, or writes the register's low
/// byte between the test and the branch.
inline std::optional<va_t> lowZeroTestedBranch(const LowBlock &Block,
                                               uint64_t Register, bool &Taken) {
  const std::vector<LowOp> &Ops = Block.Ops;
  if (Ops.size() < 3)
    return std::nullopt;
  const LowOp &Branch = Ops.back();
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs < 2 ||
      !Branch.Inputs[0].isConst())
    return std::nullopt;
  // The last write of \p Value before Ops[End].
  const auto WriteOf = [&](const NdVar &Value,
                           size_t End) -> std::optional<size_t> {
    for (size_t I = End; I-- > 0;)
      if (Ops[I].Output == Value)
        return I;
    return std::nullopt;
  };
  // The condition is the zero flag, or its negation.
  const std::optional<size_t> Condition =
      WriteOf(Branch.Inputs[1], Ops.size() - 1);
  if (!Condition || Ops[*Condition].NumInputs != 1 ||
      !Ops[*Condition].Inputs[0].isReg() ||
      (Ops[*Condition].Opcode != NdOp::COPY &&
       Ops[*Condition].Opcode != NdOp::BOOL_NOT))
    return std::nullopt;
  // The flag says whether the register, ANDed with itself, is zero.
  const std::optional<size_t> Flag =
      WriteOf(Ops[*Condition].Inputs[0], *Condition);
  if (!Flag || Ops[*Flag].Opcode != NdOp::INT_EQUAL ||
      Ops[*Flag].NumInputs != 2 || !Ops[*Flag].Inputs[1].isConst() ||
      Ops[*Flag].Inputs[1].Offset != 0)
    return std::nullopt;
  const std::optional<size_t> Test = WriteOf(Ops[*Flag].Inputs[0], *Flag);
  if (!Test || Ops[*Test].Opcode != NdOp::INT_AND ||
      Ops[*Test].NumInputs != 2 || !Ops[*Test].Inputs[0].isReg() ||
      Ops[*Test].Inputs[0] != Ops[*Test].Inputs[1] ||
      Ops[*Test].Inputs[0].Offset != Register ||
      Ops[*Test].Inputs[0].Size == 0 ||
      Ops[*Test].Output.Size != Ops[*Test].Inputs[0].Size ||
      Ops[*Flag].Inputs[0].Size != Ops[*Test].Output.Size)
    return std::nullopt;
  for (size_t I = *Test; I < Ops.size(); ++I)
    if (lowByteWrite(Ops[I], Register))
      return std::nullopt;
  Taken = Ops[*Condition].Opcode == NdOp::COPY;
  return static_cast<va_t>(Branch.Inputs[0].Offset);
}

/// The registers and temporaries whose low byte may hold a run-time value,
/// one no compiler knows when it compiles the code, on some way here: what a
/// load reads or a call returns, and what the code computes from such a value
/// by an operation that keeps its low byte unknown whatever the other
/// operand is, as an addition, an extension or a negation does.  An operation
/// that may reduce the byte to a constant holds none: a mask that keeps none
/// of its bits (`and r, 0xff00`) or sets all of them (`or r, 0xff`), a
/// product with a factor whose low byte is zero, a shift left by eight bits
/// or more, any shift right or slice of a higher byte (which a narrow load
/// leaves zero), and a difference or exclusive or of a value with itself; so
/// does any operation these rules do not follow, and one that needs two
/// run-time operands (a mask, factor or shift count in a register, a
/// selection), which may hold them on different ways.  Registers count by
/// their first byte, each eight bytes of register file one bit (AH holds
/// none).
///
/// Each run-time value carries a tag: a copy, an extension or the low slice
/// of a value keeps its tag, anything else computes a value with a new one,
/// so registers with one tag hold copies of one value.
class LowRunTimeBytes {
public:
  /// A run-time value's tag; zero for no run-time value.
  using Tag = uint64_t;
  /// Registers by bit (bitOf), with their values' tags, in order of bits.
  using RegisterTags = llvm::SmallVector<std::pair<unsigned, Tag>, 8>;

  explicit LowRunTimeBytes(RegisterTags Registers = {})
      : Registers(std::move(Registers)) {}

  /// The bit the register at \p Offset counts by, where it has one.
  static std::optional<unsigned> bitOf(uint64_t Offset) {
    if (Offset % 8 != 0 || Offset / 8 >= 64)
      return std::nullopt;
    return static_cast<unsigned>(Offset / 8);
  }

  /// The registers that hold a run-time low byte, with their tags.
  const RegisterTags &registers() const { return Registers; }

  /// The tag of the run-time value in \p Value's low byte, zero where none.
  Tag tagOf(const NdVar &Value) const {
    if (Value.isReg()) {
      const std::optional<unsigned> Bit = bitOf(Value.Offset);
      if (!Value.Size || !Bit)
        return 0;
      for (const auto &[Held, T] : Registers)
        if (Held == *Bit)
          return T;
      return 0;
    }
    if (Value.isTemp())
      for (const auto &[Offset, T] : Temporaries)
        if (Offset == Value.Offset)
          return T;
    return 0;
  }

  /// Advances past \p Op, whose result, where a computation gives it a new
  /// tag, takes \p Fresh.  A call leaves what it returns in its output and in
  /// \p ReturnRegister.
  void step(const LowOp &Op, uint64_t ReturnRegister, Tag Fresh) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      if (Op.Output.isReg() || Op.Output.isTemp())
        set(Op.Output, Fresh);
      if (const std::optional<unsigned> Bit = bitOf(ReturnRegister))
        setRegister(*Bit, Fresh);
      return;
    }
    if (Op.Output.isReg() || Op.Output.isTemp())
      set(Op.Output, computes(Op, Fresh));
  }

private:
  /// The tag of what \p Op leaves in its output's low byte.
  Tag computes(const LowOp &Op, Tag Fresh) const {
    const auto In = [&](unsigned I) {
      return I < Op.NumInputs && tagOf(Op.Inputs[I]) != 0;
    };
    const auto Literal = [&](unsigned I) -> std::optional<uint64_t> {
      if (I < Op.NumInputs && Op.Inputs[I].isConst())
        return Op.Inputs[I].Offset;
      return std::nullopt;
    };
    switch (Op.Opcode) {
    case NdOp::LOAD:
      return Fresh;
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      return Op.NumInputs == 1 ? tagOf(Op.Inputs[0]) : 0;
    case NdOp::SUBBYTES:
      return Op.NumInputs == 2 && Literal(1) == uint64_t{0}
                 ? tagOf(Op.Inputs[0])
                 : 0;
    case NdOp::INT_NEGATE:
    case NdOp::INT_NOT:
    case NdOp::INT_NEG2:
      return Op.NumInputs == 1 && In(0) ? Fresh : 0;
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_XOR:
      if (Op.NumInputs != 2)
        return 0;
      // Twice a value keeps its low byte unknown; the difference or the
      // exclusive or of a value with itself is zero.
      if (Op.Inputs[0] == Op.Inputs[1])
        return Op.Opcode == NdOp::INT_ADD && In(0) ? Fresh : 0;
      return In(0) || In(1) ? Fresh : 0;
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_MULT:
    case NdOp::INT_LEFT:
      if (Op.NumInputs != 2)
        return 0;
      for (unsigned I = 0; I < 2; ++I) {
        const std::optional<uint64_t> C = Literal(I);
        if (!C)
          continue;
        const uint64_t Low = *C & 0xFF;
        bool Keeps = false;
        switch (Op.Opcode) {
        case NdOp::INT_AND:
        case NdOp::INT_MULT:
          Keeps = Low != 0 && In(1 - I);
          break;
        case NdOp::INT_OR:
          Keeps = Low != 0xFF && In(1 - I);
          break;
        default:
          Keeps = I == 1 && *C < 8 && In(0);
          break;
        }
        return Keeps ? Fresh : 0;
      }
      return 0;
    default:
      return 0;
    }
  }

  void setRegister(unsigned Bit, Tag T) {
    auto At = llvm::lower_bound(Registers, std::pair<unsigned, Tag>{Bit, 0});
    if (At != Registers.end() && At->first == Bit) {
      if (T)
        At->second = T;
      else
        Registers.erase(At);
    } else if (T) {
      Registers.insert(At, {Bit, T});
    }
  }

  /// Records what a write of \p Out leaves: the value tagged \p T in the low
  /// byte it starts at, nothing run-time in any other register's first byte
  /// it covers.  A write above a register's first byte (AH) leaves that byte.
  void set(const NdVar &Out, Tag T) {
    if (Out.isTemp()) {
      for (auto &[Offset, Held] : Temporaries)
        if (Offset == Out.Offset) {
          Held = T;
          return;
        }
      Temporaries.push_back({Out.Offset, T});
      return;
    }
    for (uint64_t Base = (Out.Offset + 7) / 8 * 8; Base < Out.Offset + Out.Size;
         Base += 8)
      if (const std::optional<unsigned> Bit = bitOf(Base))
        setRegister(*Bit, Base == Out.Offset ? T : 0);
  }

  RegisterTags Registers;
  llvm::SmallVector<std::pair<uint64_t, Tag>, 16> Temporaries;
};

/// lowByteConstantAtCall across the blocks of one function: where the start
/// of the call's block comes before any write of the byte, the one constant
/// every way into that block leaves in it.  GCC sets AL with the
/// `xor eax, eax` that is also the result of the path that returns, before
/// the branch to the block that calls a variadic function.  The byte is
/// unknown where the function is entered, in a block no other leads to and
/// in one an exception enters, so a constant here holds on every path.  It
/// is zero on the edge a branch takes because the register is
/// (lowZeroTestedBranch): GCC also passes the AL it has just tested.
/// System V's AL, the count of vector registers a call passes a variadic
/// callee, is such a byte: MedIR (MedOp::VariadicVectorCount) and the callee
/// read summaries (RegisterStep::VectorCount) take it from here alike.
class LowByteConstantsAtCalls {
public:
  /// \p Blocks, which must outlive this, are the blocks of one function,
  /// entered at the first.  \p AcrossBlocks is false where a block may be
  /// entered some way its predecessors do not show (lowBlocksShowEveryEntry):
  /// only a call's own block answers then.
  LowByteConstantsAtCalls(llvm::ArrayRef<LowBlock> Blocks, uint64_t Register,
                          bool AcrossBlocks)
      : Blocks(Blocks), Register(Register), AcrossBlocks(AcrossBlocks) {}

  /// Whether some way into the call at \p CallIndex of \p Block leaves a
  /// run-time value in the byte (LowRunTimeBytes) that no test on the way
  /// pins (solveRunTime): no count, so the callee is of fixed arity, as
  /// System V loads AL with the count of vector registers for a variadic
  /// callee on every way to its call.  False where every way leaves a
  /// constant or a computation that may reduce to one, what the function was
  /// entered with or what an exception enters a block with.
  bool holdsRunTimeValue(const LowBlock &Block, size_t CallIndex) {
    const size_t Index = static_cast<size_t>(&Block - Blocks.data());
    LowRunTimeBytes::RegisterTags In;
    if (AcrossBlocks && !Blocks.empty()) {
      if (!RunTimeSolved)
        solveRunTime();
      if (Index >= RunTimeAtStart.size())
        return false;
      In = RunTimeAtStart[Index];
    }
    LowRunTimeBytes Bytes(std::move(In));
    for (size_t I = 0, End = std::min(CallIndex, Block.Ops.size()); I < End;
         ++I)
      Bytes.step(Block.Ops[I], Register, opTag(Index, I));
    return Bytes.tagOf(NdVar::reg(Register, 1)) != 0;
  }

  /// The constant at the call at \p CallIndex of \p Block, one of the
  /// function's blocks.
  std::optional<uint8_t> at(const LowBlock &Block, size_t CallIndex) {
    for (size_t I = std::min(CallIndex, Block.Ops.size()); I-- > 0;)
      if (const std::optional<int16_t> Written =
              lowByteWrite(Block.Ops[I], Register))
        return known(*Written);
    if (!AcrossBlocks || Blocks.empty())
      return std::nullopt;
    if (AtStart.empty())
      solve();
    const size_t Index = static_cast<size_t>(&Block - Blocks.data());
    return Index < AtStart.size() ? known(AtStart[Index]) : std::nullopt;
  }

private:
  /// A byte no constant is known for, and one no path has reached yet.
  static constexpr int16_t Unknown = -1, Unreached = -2;

  static std::optional<uint8_t> known(int16_t State) {
    return State < 0 ? std::nullopt
                     : std::optional<uint8_t>(static_cast<uint8_t>(State));
  }

  /// The byte at the start of each block: the greatest fixed point of the
  /// meet over each block's predecessors, from the unknown roots.
  void solve() {
    const size_t Count = Blocks.size();
    AtStart.assign(Count, Unreached);
    // What each block leaves the byte as, or Unreached where it passes on
    // what it was entered with.
    std::vector<int16_t> Effect(Count, Unreached), AtEnd(Count, Unreached);
    const std::vector<std::pair<int, size_t>> Index = indexById();
    for (size_t I = 0; I < Count; ++I) {
      const std::vector<LowOp> &Ops = Blocks[I].Ops;
      for (size_t K = 0; K < Ops.size(); ++K) {
        if (const std::optional<int16_t> Written =
                lowByteWrite(Ops[K], Register))
          Effect[I] = *Written;
      }
    }
    const auto IndexOf = [&](int Id) { return indexIn(Index, Id); };
    // Per block, the successor it enters with the byte zero, if any.
    std::vector<size_t> ZeroInto(Count, Count);
    for (size_t I = 0; I < Count; ++I) {
      const LowBlock &Block = Blocks[I];
      bool Taken = false;
      const std::optional<va_t> Target =
          Block.Succs.size() == 2 ? lowZeroTestedBranch(Block, Register, Taken)
                                  : std::nullopt;
      if (!Target)
        continue;
      const std::optional<size_t> First = IndexOf(Block.Succs[0]);
      const std::optional<size_t> Second = IndexOf(Block.Succs[1]);
      if (!First || !Second || *First == *Second)
        continue;
      const bool FirstIsTarget = Blocks[*First].StartAddr == *Target;
      if (FirstIsTarget == (Blocks[*Second].StartAddr == *Target))
        continue;
      ZeroInto[I] = FirstIsTarget == Taken ? *First : *Second;
    }
    std::vector<size_t> Work;
    Work.reserve(Count);
    for (size_t I = Count; I-- > 0;)
      Work.push_back(I);
    while (!Work.empty()) {
      const size_t I = Work.back();
      Work.pop_back();
      const LowBlock &Block = Blocks[I];
      int16_t In = Unreached;
      if (I == 0 || Block.Preds.empty() || !Block.ExceptionalPreds.empty())
        In = Unknown;
      else
        for (const int Pred : Block.Preds) {
          const std::optional<size_t> From = IndexOf(Pred);
          // The edge of a block reached counts, whatever the block leaves.
          int16_t Left = From ? AtEnd[*From] : Unknown;
          if (From && Left != Unreached && ZeroInto[*From] == I)
            Left = 0;
          if (Left == Unreached)
            continue;
          if (In == Unreached)
            In = Left;
          else if (In != Left)
            In = Unknown;
          if (In == Unknown)
            break;
        }
      AtStart[I] = In;
      const int16_t Out = Effect[I] == Unreached ? In : Effect[I];
      if (Out == AtEnd[I])
        continue;
      AtEnd[I] = Out;
      for (const int Succ : Block.Succs)
        if (const std::optional<size_t> To = IndexOf(Succ))
          Work.push_back(*To);
    }
  }

  /// Each block's index, by its id.
  std::vector<std::pair<int, size_t>> indexById() const {
    std::vector<std::pair<int, size_t>> Index;
    Index.reserve(Blocks.size());
    for (size_t I = 0; I < Blocks.size(); ++I)
      Index.push_back({Blocks[I].Id, I});
    std::sort(Index.begin(), Index.end());
    return Index;
  }

  static std::optional<size_t>
  indexIn(const std::vector<std::pair<int, size_t>> &Index, int Id) {
    const auto Found = std::lower_bound(Index.begin(), Index.end(),
                                        std::pair<int, size_t>{Id, 0});
    if (Found == Index.end() || Found->first != Id)
      return std::nullopt;
    return Found->second;
  }

  /// The tag of the value op \p Op of block \p Block computes
  /// (LowRunTimeBytes), and that of the value a block several ways enter
  /// starts with in the register of bit \p Bit.  Never zero; tags that
  /// collide only count copies of one value as copies of another.
  static LowRunTimeBytes::Tag opTag(size_t Block, size_t Op) {
    return static_cast<uint64_t>(Block) << 32 |
           (std::min<uint64_t>(Op, 0x7FFFFFFE) + 1);
  }
  static LowRunTimeBytes::Tag joinTag(size_t Block, unsigned Bit) {
    return static_cast<uint64_t>(Block) << 32 | 0x80000000u | Bit;
  }

  /// The op that last writes \p Value before Ops[End]; nullopt where none
  /// does, or the last write of any of its bytes writes others too.
  static std::optional<size_t> lastWrite(const std::vector<LowOp> &Ops,
                                         const NdVar &Value, size_t End) {
    for (size_t I = std::min(End, Ops.size()); I-- > 0;) {
      const NdVar &Out = Ops[I].Output;
      if (Out.Space != Value.Space || !Out.Size ||
          Out.Offset >= Value.Offset + Value.Size ||
          Value.Offset >= Out.Offset + Out.Size)
        continue;
      return Out == Value ? std::optional<size_t>(I) : std::nullopt;
    }
    return std::nullopt;
  }

  /// What an edge out of a block may pin: the values the ops at Reads read
  /// (an op's index, the value it reads), with each copy of them, or every
  /// register.
  struct EdgePins {
    bool All = false;
    llvm::SmallVector<std::pair<size_t, NdVar>, 4> Reads;
  };

  /// Whether \p Value, which Ops[Index] reads, holds what a load in the
  /// block read or a call in it returned, or a copy of that, on every way.
  static bool alwaysRunTime(const std::vector<LowOp> &Ops, size_t Index,
                            const NdVar &Value) {
    if (!Value.isReg() && !Value.isTemp())
      return false;
    for (size_t I = std::min(Index, Ops.size()); I-- > 0;) {
      const LowOp &Op = Ops[I];
      const NdVar &Out = Op.Output;
      if (Out.Space != Value.Space || !Out.Size ||
          Out.Offset >= Value.Offset + Value.Size ||
          Value.Offset >= Out.Offset + Out.Size)
        continue;
      if (Out.Offset != Value.Offset || Out.Size < Value.Size)
        return false;
      switch (Op.Opcode) {
      case NdOp::LOAD:
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
        return true;
      case NdOp::COPY:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
        return Op.NumInputs == 1 && alwaysRunTime(Ops, I, Op.Inputs[0]);
      case NdOp::SUBBYTES:
        return Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
               Op.Inputs[1].Offset == 0 && alwaysRunTime(Ops, I, Op.Inputs[0]);
      default:
        return false;
      }
    }
    return false;
  }

  /// Whether an op in Ops[Begin, End) writes any byte of \p Value.
  static bool writes(const std::vector<LowOp> &Ops, size_t Begin, size_t End,
                     const NdVar &Value) {
    for (size_t I = Begin, Last = std::min(End, Ops.size()); I < Last; ++I) {
      const NdVar &Out = Ops[I].Output;
      if (Out.Space == Value.Space && Out.Size &&
          Out.Offset < Value.Offset + Value.Size &&
          Value.Offset < Out.Offset + Out.Size)
        return true;
    }
    return false;
  }

  /// How addTested follows a tested value: as a test for equality, where an
  /// operand compared with a value no compiler knew is pinned to nothing; as
  /// any other test, which may pin each operand; and back from the target of
  /// a jump through a table, through the writes of registers in the block and
  /// the address a load reads, to the index.
  enum class Tested : uint8_t { Equality, Any, Targets };

  /// Adds to \p Pins the values a test of \p Value, which Ops[Index] reads,
  /// pins: a register's value, and what a temporary was computed from (a
  /// register tested against itself or a constant, each operand of any other
  /// computation as \p How says).  A loaded value is in no register a
  /// compiler knew of, or it would have tested that register.
  static void addTested(const std::vector<LowOp> &Ops, size_t Index,
                        const NdVar &Value, Tested How, EdgePins &Pins) {
    if (Pins.All || Value.isConst())
      return;
    if (Value.isReg()) {
      Pins.Reads.push_back({Index, Value});
      if (How != Tested::Targets)
        return;
    }
    const std::optional<size_t> Def = lastWrite(Ops, Value, Index);
    if (!Def) {
      Pins.All |= Value.isTemp();
      return;
    }
    addOperandsTested(Ops, *Def, How, Pins);
  }

  /// addTested for the operands of Ops[Def], whose result a test pins.
  static void addOperandsTested(const std::vector<LowOp> &Ops, size_t Def,
                                Tested How, EdgePins &Pins) {
    const LowOp &Op = Ops[Def];
    if (Op.Opcode == NdOp::LOAD && How != Tested::Targets)
      return;
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      if (How == Tested::Equality && Op.NumInputs == 2 &&
          Op.Inputs[0] != Op.Inputs[1] &&
          alwaysRunTime(Ops, Def, Op.Inputs[1 - I]))
        continue;
      addTested(Ops, Def, Op.Inputs[I], How, Pins);
    }
  }

  /// Adds to \p Pins what the flag Ops[Def] sets pins where it is \p Truth:
  /// the operands of a test for equality where it holds (the zero flag of
  /// `cmp`, `test` or any computation), of a test that a value is below one
  /// (the carry of `cmp r, 1`) or not above zero where it holds, and of the
  /// reverse of each where it fails.  A test of order or overflow and a
  /// constant flag pin nothing; any other computation of a flag may test
  /// what it reads, and pins each of its operands either way.
  static void addFlagPins(const std::vector<LowOp> &Ops, size_t Def, bool Truth,
                          EdgePins &Pins) {
    const LowOp &Op = Ops[Def];
    const auto Is = [&](unsigned I, uint64_t Value) {
      return Op.NumInputs == 2 && Op.Inputs[I].isConst() &&
             Op.Inputs[I].Offset == Value;
    };
    bool Pinning = false;
    switch (Op.Opcode) {
    case NdOp::INT_EQUAL:
      Pinning = Truth;
      break;
    case NdOp::INT_NOTEQUAL:
      Pinning = !Truth;
      break;
    case NdOp::INT_LESS:
      Pinning = Is(1, 1) ? Truth : Is(0, 0) && !Truth;
      break;
    case NdOp::INT_LESSEQUAL:
      Pinning = Is(1, 0) ? Truth : Is(0, 1) && !Truth;
      break;
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_CARRY:
    case NdOp::INT_SOVF:
    case NdOp::INT_SBOR:
      return;
    case NdOp::COPY:
      if (Op.NumInputs == 1 && Op.Inputs[0].isConst())
        return;
      addOperandsTested(Ops, Def, Tested::Any, Pins);
      return;
    default:
      addOperandsTested(Ops, Def, Tested::Any, Pins);
      return;
    }
    if (Pinning)
      addOperandsTested(Ops, Def, Tested::Equality, Pins);
  }

  /// addFlagPins for \p Flag, which Blocks[Block] reads at Ops[End] and does
  /// not write before: its last write in the blocks before, followed back
  /// while one way enters each, where each value it tested stays in its
  /// register up to End.  Every register where that cannot be shown.
  void addEarlierFlagPins(const std::vector<std::pair<int, size_t>> &Index,
                          size_t Block, size_t End, const NdVar &Flag,
                          bool Truth, EdgePins &Pins) const {
    // Blocks[Block] and the blocks before it that do not write the flag,
    // each entered only from the next.
    llvm::SmallVector<size_t, 4> Chain{Block};
    for (;;) {
      const LowBlock &Last = Blocks[Chain.back()];
      const std::optional<size_t> From =
          Last.Preds.size() == 1 && Last.ExceptionalPreds.empty()
              ? indexIn(Index, Last.Preds.front())
              : std::nullopt;
      if (!From || llvm::is_contained(Chain, *From)) {
        Pins.All = true;
        return;
      }
      const std::vector<LowOp> &Ops = Blocks[*From].Ops;
      const std::optional<size_t> Def = lastWrite(Ops, Flag, Ops.size());
      if (!Def) {
        if (writes(Ops, 0, Ops.size(), Flag)) {
          Pins.All = true;
          return;
        }
        Chain.push_back(*From);
        continue;
      }
      EdgePins Earlier;
      addFlagPins(Ops, *Def, Truth, Earlier);
      for (const auto &[At, Value] : Earlier.Reads) {
        bool Kept = !Earlier.All && !writes(Ops, At, Ops.size(), Value) &&
                    !writes(Blocks[Block].Ops, 0, End, Value);
        for (size_t K = 1; Kept && K < Chain.size(); ++K)
          Kept = !writes(Blocks[Chain[K]].Ops, 0, Blocks[Chain[K]].Ops.size(),
                         Value);
        if (!Kept) {
          Pins.All = true;
          return;
        }
        Pins.Reads.push_back({End, Value});
      }
      Pins.All |= Earlier.All;
      return;
    }
  }

  /// Adds to \p Pins what a branch on \p Value, which Ops[End] of
  /// Blocks[Block] reads, pins on the edge where \p Value is \p Truth: what
  /// each flag the condition makes hold there pins (addFlagPins), followed
  /// through copies, negations, a conjunction that holds and a disjunction
  /// that fails, and the operands of an equality that holds.  A disjunction
  /// that holds, a conjunction that fails and an exclusive or make no
  /// operand hold, as `jbe` holds on a range.  A flag set in a block before
  /// counts as addEarlierFlagPins says; a condition that cannot be followed
  /// pins every register.
  void addConditionPins(const std::vector<std::pair<int, size_t>> &Index,
                        size_t Block, size_t End, const NdVar &Value,
                        bool Truth, EdgePins &Pins) const {
    const std::vector<LowOp> &Ops = Blocks[Block].Ops;
    if (Pins.All || Value.isConst())
      return;
    const std::optional<size_t> Def = lastWrite(Ops, Value, End);
    if (!Def) {
      if (Value.isReg() && !writes(Ops, 0, End, Value))
        addEarlierFlagPins(Index, Block, End, Value, Truth, Pins);
      else
        Pins.All = true;
      return;
    }
    const LowOp &Op = Ops[*Def];
    if (Value.isReg()) {
      addFlagPins(Ops, *Def, Truth, Pins);
      return;
    }
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::BOOL_NOT:
      if (Op.NumInputs != 1) {
        Pins.All = true;
        return;
      }
      addConditionPins(Index, Block, *Def, Op.Inputs[0],
                       Op.Opcode == NdOp::COPY ? Truth : !Truth, Pins);
      return;
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
      if (Op.NumInputs != 2) {
        Pins.All = true;
        return;
      }
      if ((Op.Opcode == NdOp::BOOL_AND) == Truth)
        for (unsigned I = 0; I < 2; ++I)
          addConditionPins(Index, Block, *Def, Op.Inputs[I], Truth, Pins);
      return;
    case NdOp::BOOL_XOR:
      return;
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
      if ((Op.Opcode == NdOp::INT_EQUAL) == Truth)
        addOperandsTested(Ops, *Def, Tested::Equality, Pins);
      return;
    default:
      Pins.All = true;
      return;
    }
  }

  /// The registers that hold a run-time low byte on some way into each block
  /// (LowRunTimeBytes): the least fixed point of the union over each block's
  /// predecessors, where the function's entry and an exception's bring none.
  ///
  /// A compiler leaves out the load of a count where the register already
  /// holds it, which it knows from a constant it put there or from a branch
  /// on a test of the value for equality: GCC's common subexpression
  /// elimination records the value a test pins on each edge into a block no
  /// other leads to, for every register it knows holds that value, and
  /// passes the AL it has just tested zero.  So no register holds a run-time
  /// value on an edge that may pin it (addConditionPins) or a copy of it, nor
  /// on the edges of a jump through a table with a copy of its index.  That
  /// knowledge starts afresh where several ways meet, and so do the tags.  As
  /// MedABIPass's rules for a leftover on some way do, this takes each way the
  /// blocks show as one the code runs: a call that never returns must end its
  /// block.
  void solveRunTime() {
    using RegisterTags = LowRunTimeBytes::RegisterTags;
    using Tag = LowRunTimeBytes::Tag;
    const size_t Count = Blocks.size();
    const std::vector<std::pair<int, size_t>> Index = indexById();
    // Per block, what the edge it takes, the one it falls through and each
    // of its edges may pin, and the successors the first two enter.
    struct Exits {
      size_t Taken = SIZE_MAX, Fall = SIZE_MAX;
      std::array<EdgePins, 3> Pins; // taken, fall-through, every edge
    };
    std::vector<Exits> Out(Count);
    for (size_t I = 0; I < Count; ++I) {
      const LowBlock &Block = Blocks[I];
      if (Block.Ops.empty() || Block.Succs.empty())
        continue;
      const LowOp &Last = Block.Ops.back();
      const size_t End = Block.Ops.size() - 1;
      Exits &E = Out[I];
      if (Last.Opcode == NdOp::INDIR_BR) {
        if (Last.NumInputs)
          addTested(Block.Ops, End, Last.Inputs[0], Tested::Targets, E.Pins[2]);
        else
          E.Pins[2].All = true;
        continue;
      }
      if (Last.Opcode != NdOp::COND_BR)
        continue;
      if (Last.NumInputs < 2 || !Last.Inputs[0].isConst()) {
        E.Pins[2].All = true;
        continue;
      }
      addConditionPins(Index, I, End, Last.Inputs[1], true, E.Pins[0]);
      addConditionPins(Index, I, End, Last.Inputs[1], false, E.Pins[1]);
      size_t Targets = 0, Others = 0;
      for (const int Succ : Block.Succs)
        if (const std::optional<size_t> To = indexIn(Index, Succ)) {
          if (Blocks[*To].StartAddr == Last.Inputs[0].Offset) {
            E.Taken = *To;
            ++Targets;
          } else {
            E.Fall = *To;
            ++Others;
          }
        }
      if (Targets != 1 || Others != 1 || E.Taken == E.Fall) {
        for (unsigned W = 0; W < 2; ++W) {
          E.Pins[2].All |= E.Pins[W].All;
          E.Pins[2].Reads.append(E.Pins[W].Reads.begin(),
                                 E.Pins[W].Reads.end());
          E.Pins[W] = EdgePins();
        }
      }
    }
    RunTimeAtStart.assign(Count, RegisterTags());
    RunTimeSolved = true;
    // Per block, the registers it leaves holding a run-time value, the tags
    // of the values each of its edges pins (as Exits::Pins orders them), and
    // whether any way reaches its end.
    std::vector<RegisterTags> AtEnd(Count);
    std::vector<std::array<llvm::SmallVector<Tag, 4>, 3>> PinnedTags(Count);
    std::vector<uint8_t> EndReached(Count, 0);
    // What the way from Blocks[From] into Blocks[To] brings.
    const auto Brought = [&](size_t From, size_t To) {
      const Exits &E = Out[From];
      const std::array<llvm::SmallVector<Tag, 4>, 3> &Tags = PinnedTags[From];
      const bool Edge[3] = {E.Taken == To, E.Fall == To, true};
      for (unsigned W = 0; W < 3; ++W)
        if (Edge[W] && E.Pins[W].All)
          return RegisterTags();
      RegisterTags Left = AtEnd[From];
      llvm::erase_if(Left, [&](const std::pair<unsigned, Tag> &Held) {
        for (unsigned W = 0; W < 3; ++W)
          if (Edge[W] && llvm::is_contained(Tags[W], Held.second))
            return true;
        return false;
      });
      return Left;
    };
    std::vector<size_t> Work;
    Work.reserve(Count);
    for (size_t I = Count; I-- > 0;)
      Work.push_back(I);
    while (!Work.empty()) {
      const size_t I = Work.back();
      Work.pop_back();
      const LowBlock &Block = Blocks[I];
      RegisterTags In;
      for (const int Pred : Block.Preds) {
        const std::optional<size_t> From = indexIn(Index, Pred);
        if (!From || !EndReached[*From])
          continue;
        for (const std::pair<unsigned, Tag> &Held : Brought(*From, I)) {
          auto At =
              llvm::lower_bound(In, std::pair<unsigned, Tag>{Held.first, 0});
          if (At == In.end() || At->first != Held.first)
            In.insert(At, Held);
        }
      }
      // A block several ways enter starts each value afresh: a test before
      // pins none of them, and none is known for a copy of another.
      if (Block.Preds.size() > 1)
        for (auto &[Bit, T] : In)
          T = joinTag(I, Bit);
      RunTimeAtStart[I] = In;
      // Run the block, noting the tags of the values its edges pin where it
      // reads them.
      LowRunTimeBytes Bytes(std::move(In));
      std::array<llvm::SmallVector<Tag, 4>, 3> Tags;
      const Exits &E = Out[I];
      for (size_t K = 0; K < Block.Ops.size(); ++K) {
        for (unsigned W = 0; W < 3; ++W)
          for (const auto &[At, Value] : E.Pins[W].Reads)
            if (At == K)
              if (const Tag T = Bytes.tagOf(Value))
                Tags[W].push_back(T);
        Bytes.step(Block.Ops[K], Register, opTag(I, K));
      }
      if (EndReached[I] && AtEnd[I] == Bytes.registers() &&
          PinnedTags[I] == Tags)
        continue;
      AtEnd[I] = Bytes.registers();
      PinnedTags[I] = std::move(Tags);
      EndReached[I] = 1;
      for (const int Succ : Block.Succs)
        if (const std::optional<size_t> To = indexIn(Index, Succ))
          Work.push_back(*To);
    }
  }

  llvm::ArrayRef<LowBlock> Blocks;
  uint64_t Register;
  bool AcrossBlocks;
  /// Per block, the byte at its start; empty until a call asks.
  std::vector<int16_t> AtStart;
  /// Per block, the registers that hold a run-time low byte on some way
  /// into it, with their values' tags; solved once a call asks.
  std::vector<LowRunTimeBytes::RegisterTags> RunTimeAtStart;
  bool RunTimeSolved = false;
};

} // namespace neverd

#endif // NEVERD_IR_LOW_BLOCKREGISTERCONSTANT_H
