//===- M68KLifter.cpp - Motorola 68000 integer instructions -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lift the base integer unit. Effective addresses use 32-bit arithmetic.
/// A narrow operation on Dn retains the unselected bits. Address-register
/// arithmetic has full width and leaves the condition codes alone.
//===----------------------------------------------------------------------===//

#include "neverd/lift/M68K/M68KLifter.h"

#include "../IntegerLiftState.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/M68K/InstructionIDs.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/M68K/IntegerTrap.h"
#include "neverd/ir/intrinsics/M68K/TestAndSet.h"
#include "neverd/lift/M68K/M68KRegisters.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/Support/Endian.h"

#include <bit>
#include <cstdint>
#include <optional>
#include <utility>

namespace neverd::m68k {
namespace {

using Operand = cs_m68k_op;
constexpr uint16_t Long = 4;
constexpr uint16_t Word = 2;

bool isData(m68k_reg R) { return R >= M68K_REG_D0 && R <= M68K_REG_D7; }
bool isAddress(m68k_reg R) { return R >= M68K_REG_A0 && R <= M68K_REG_A7; }

bool isBitOperation(unsigned Id) {
  return Id == M68K_INS_BTST || Id == M68K_INS_BCHG || Id == M68K_INS_BCLR ||
         Id == M68K_INS_BSET;
}

uint32_t relative(const cs_insn &I, int32_t Displacement) {
  // A branch counts from the next word. A PC-relative operand counts from
  // its own extension word. Account for fields before that word, never for
  // a MOVE destination that follows the source.
  const auto &D = I.detail->m68k;
  const auto &First = D.operands[0];
  const bool LongMath = D.op_size.cpu_size == M68K_CPU_SIZE_LONG &&
                        (I.id == M68K_INS_MULU || I.id == M68K_INS_MULS ||
                         I.id == M68K_INS_DIVU || I.id == M68K_INS_DIVS ||
                         I.id == M68K_INS_DIVUL || I.id == M68K_INS_DIVSL);
  unsigned Prefix = 0;
  if (I.id == M68K_INS_CMPI)
    Prefix = D.op_size.cpu_size == M68K_CPU_SIZE_LONG ? Long : Word;
  else if (I.id == M68K_INS_MOVEM || I.id == M68K_INS_CALLM ||
           I.id == M68K_INS_CMP2 || I.id == M68K_INS_CHK2 || LongMath ||
           First.mem.bitfield ||
           (I.id == M68K_INS_BTST && First.type == M68K_OP_IMM))
    Prefix = Word;
  return uint32_t(I.address) + Word + Prefix + uint32_t(Displacement);
}

bool pcRelative(m68k_address_mode Mode) {
  return Mode == M68K_AM_PCI_DISP || Mode == M68K_AM_PCI_INDEX_8_BIT_DISP ||
         Mode == M68K_AM_PCI_INDEX_BASE_DISP ||
         Mode == M68K_AM_PC_MEMI_PRE_INDEX ||
         Mode == M68K_AM_PC_MEMI_POST_INDEX;
}

std::optional<uint32_t> staticAddress(const cs_insn &I, const Operand &O) {
  if (O.type != M68K_OP_MEM)
    return std::nullopt;
  switch (O.address_mode) {
  case M68K_AM_PCI_DISP:
    return relative(I, O.mem.disp);
  case M68K_AM_PCI_INDEX_BASE_DISP:
  case M68K_AM_AREGI_INDEX_BASE_DISP:
    if (O.mem.index_reg != M68K_REG_INVALID)
      return std::nullopt;
    if (O.mem.base_reg == M68K_REG_INVALID)
      return uint32_t(O.mem.in_disp);
    if (O.mem.base_reg == M68K_REG_PC)
      return relative(I, O.mem.in_disp);
    return std::nullopt;
  case M68K_AM_ABSOLUTE_DATA_LONG:
    return uint32_t(O.mem.address);
  case M68K_AM_ABSOLUTE_DATA_SHORT:
    return uint32_t(int32_t(int16_t(O.mem.address)));
  default:
    return std::nullopt;
  }
}

bool isCountedBranch(const cs_insn &I) {
  return I.size == 4 && (I.bytes[0] & 0xf0) == 0x50 &&
         (I.bytes[1] & 0xf8) == 0xc8;
}

bool isConditionalTrap(const cs_insn &I) {
  const auto &D = I.detail->m68k;
  if (D.op_size.type != M68K_SIZE_TYPE_CPU || (I.bytes[0] & 0xf0) != 0x50 ||
      TrapConditions[I.bytes[0] & 15].Id != I.id)
    return false;
  const auto Selector = I.bytes[1];
  const auto Size = D.op_size.cpu_size;
  if (Selector == 0xfc)
    return I.size == Word && !D.op_count && Size == M68K_CPU_SIZE_NONE;
  const unsigned Width = Selector == 0xfa ? Word : Selector == 0xfb ? Long : 0;
  const auto &Field = D.operands[0];
  if (!Width || Size != Width || I.size != Word + Width || D.op_count != 1 ||
      Field.type != M68K_OP_IMM)
    return false;
  const auto *Extra = I.bytes + Word;
  return Field.imm == (Width == Word ? llvm::support::endian::read16be(Extra)
                                     : llvm::support::endian::read32be(Extra));
}

bool isInstructionException(const cs_insn &I) {
  if (I.size != Word)
    return false;
  const auto Bits = llvm::support::endian::read16be(I.bytes);
  const auto E = instructionException(Bits);
  if (!E)
    return false;
  const auto &D = I.detail->m68k;
  if (D.op_size.type != M68K_SIZE_TYPE_CPU ||
      D.op_size.cpu_size != M68K_CPU_SIZE_NONE)
    return false;
  const auto Matches = [&](unsigned Id, unsigned Field) {
    return I.id == Id && D.op_count == 1 && D.operands[0].type == M68K_OP_IMM &&
           D.operands[0].imm == Field;
  };
  switch (E->Operation) {
  case InstructionException::Illegal:
    return I.id == M68K_INS_ILLEGAL && !D.op_count;
  case InstructionException::LineA:
    return Matches(LineAId, Bits);
  case InstructionException::LineF:
    return Matches(LineFId, Bits);
  case InstructionException::Trap:
    return Matches(M68K_INS_TRAP, Bits & 15);
  }
  return false;
}

bool validReturn(const cs_insn &I) {
  const auto &D = I.detail->m68k;
  if (I.size < Word || D.op_size.type != M68K_SIZE_TYPE_CPU)
    return false;
  const auto Bits = llvm::support::endian::read16be(I.bytes);
  const auto &Field = D.operands[0];
  if (I.id == M68K_INS_RTD)
    return Bits == 0x4e74 && I.size == Word + Word &&
           D.op_size.cpu_size == M68K_CPU_SIZE_WORD && D.op_count == 1 &&
           Field.type == M68K_OP_IMM &&
           Field.imm == llvm::support::endian::read16be(I.bytes + Word);
  if (I.size != Word || D.op_size.cpu_size != M68K_CPU_SIZE_NONE)
    return false;
  if (I.id == M68K_INS_RTM)
    return (Bits & 0xfff0) == 0x06c0 && D.op_count == 1 &&
           Field.type == M68K_OP_REG && Field.reg == M68K_REG_D0 + (Bits & 15);
  return !D.op_count && ((I.id == M68K_INS_RTS && Bits == 0x4e75) ||
                         (I.id == M68K_INS_RTR && Bits == 0x4e77) ||
                         (I.id == M68K_INS_RTE && Bits == 0x4e73));
}

} // namespace

std::optional<uint32_t> absolutePush(const cs_insn &I) {
  if (I.id != M68K_INS_PEA || !I.detail || I.detail->m68k.op_count != 1)
    return std::nullopt;
  const auto &O = I.detail->m68k.operands[0];
  switch (O.address_mode) {
  case M68K_AM_ABSOLUTE_DATA_SHORT:
    if (I.size == Word + Word &&
        llvm::support::endian::read16be(I.bytes) == 0x4878 &&
        llvm::support::endian::read16be(I.bytes + Word) == O.mem.address)
      return staticAddress(I, O);
    break;
  case M68K_AM_ABSOLUTE_DATA_LONG:
    if (I.size == Word + Long &&
        llvm::support::endian::read16be(I.bytes) == 0x4879 &&
        llvm::support::endian::read32be(I.bytes + Word) == O.mem.address)
      return staticAddress(I, O);
    break;
  default:
    break;
  }
  return std::nullopt;
}

IntegerControl control(const cs_insn &I) {
  if (!I.detail)
    return {};
  const auto &D = I.detail->m68k;
  if (isInstructionException(I) ||
      (I.id == M68K_INS_TRAPT && isConditionalTrap(I)))
    return {NdOp::INTRINSIC};
  if (I.id == M68K_INS_RTS || I.id == M68K_INS_RTR || I.id == M68K_INS_RTD ||
      I.id == M68K_INS_RTE || I.id == M68K_INS_RTM) {
    if (!validReturn(I))
      return {};
    return {I.id == M68K_INS_RTE ? NdOp::INDIR_BR : NdOp::RETURN};
  }
  if ((I.bytes[0] & 0xf0) == 0x60 || isCountedBranch(I)) {
    const bool DB = isCountedBranch(I);
    if (D.op_count != (DB ? 2 : 1))
      return {};
    const auto &Branch = D.operands[D.op_count - 1];
    if (Branch.type != M68K_OP_BR_DISP)
      return {};
    const NdOp Op = I.id == M68K_INS_BRA   ? NdOp::BRANCH
                    : I.id == M68K_INS_BSR ? NdOp::CALL
                                           : NdOp::COND_BR;
    return {Op, relative(I, Branch.br_disp.disp)};
  }
  if ((I.id == M68K_INS_JMP || I.id == M68K_INS_JSR) && D.op_count == 1) {
    const bool Call = I.id == M68K_INS_JSR;
    if (auto Dest = staticAddress(I, D.operands[0]))
      return {Call ? NdOp::CALL : NdOp::BRANCH, *Dest};
    return {Call ? NdOp::INDIR_CALL : NdOp::INDIR_BR};
  }
  return {};
}

namespace {

struct State : IntegerLiftState {
  const cs_insn &I;
  const cs_m68k &D;

  const Core CPU;
  bool PushesNumber = false;

  State(const cs_insn &I, std::vector<LowOp> &Ops, Core CPU)
      : IntegerLiftState(I.address, I.size, Ops, Long), I(I), D(I.detail->m68k),
        CPU(CPU) {}

  [[noreturn]] void refuse() const {
    throw UnliftedInstruction(Addr, I.mnemonic, I.op_str);
  }

  NdVar full(m68k_reg R) const {
    if (isData(R))
      return NdVar::reg(data(R - M68K_REG_D0), Long);
    if (isAddress(R))
      return NdVar::reg(address(R - M68K_REG_A0), Long);
    refuse();
  }

  static NdVar flag(uint64_t Offset) { return NdVar::reg(Offset, 1); }
  static NdVar literal(uint64_t Value, uint16_t Bytes) {
    return NdVar::scalar(
        Value & (UINT64_MAX >> ((sizeof(Value) - Bytes) * kBitsPerByte)),
        Bytes);
  }

  void assign(NdVar To, NdVar Value) { emit(NdOp::COPY, To, {Value}); }

  void writeData(m68k_reg R, NdVar Value) {
    if (!isData(R))
      refuse();
    auto Dest = full(R);
    if (Value.Size == Long) {
      assign(Dest, Value);
      return;
    }
    const auto High =
        op(NdOp::INT_AND, Dest, imm(~literal(UINT32_MAX, Value.Size).Offset));
    emit(NdOp::INT_OR, Dest, {High, resize(Value, Long)});
  }

  void signs(NdVar Value) {
    const auto Zero = literal(0, Value.Size);
    emit(NdOp::INT_EQUAL, flag(Z), {Value, Zero});
    emit(NdOp::INT_SLESS, flag(N), {Value, Zero});
  }

  void logic(NdVar Value) {
    signs(Value);
    assign(flag(C), literal(0, 1));
    assign(flag(V), literal(0, 1));
  }

  NdVar arithmetic(bool Subtract, NdVar L, NdVar R, bool Compare = false) {
    const auto Result = op(Subtract ? NdOp::INT_SUB : NdOp::INT_ADD, L, R);
    emit(Subtract ? NdOp::INT_LESS : NdOp::INT_CARRY, flag(C), {L, R});
    emit(Subtract ? NdOp::INT_SBOR : NdOp::INT_SOVF, flag(V), {L, R});
    if (!Compare)
      assign(flag(X), flag(C));
    signs(Result);
    return Result;
  }

  NdVar extendedArithmetic(bool Subtract, NdVar L, NdVar R) {
    const auto Carry = Subtract ? NdOp::INT_LESS : NdOp::INT_CARRY;
    const auto Overflow = Subtract ? NdOp::INT_SBOR : NdOp::INT_SOVF;
    const auto Arith = Subtract ? NdOp::INT_SUB : NdOp::INT_ADD;
    const auto Extend = resize(flag(X), L.Size);
    const auto Partial = op(Arith, L, R);
    const auto Result = op(Arith, Partial, Extend);
    // Either step can carry. Two signed overflows cancel when the extend
    // bit brings a result just outside the signed range back into range.
    emit(NdOp::BOOL_OR, flag(C),
         {op(Carry, L, R, 1), op(Carry, Partial, Extend, 1)});
    emit(NdOp::BOOL_XOR, flag(V),
         {op(Overflow, L, R, 1), op(Overflow, Partial, Extend, 1)});
    assign(flag(X), flag(C));
    const auto Zero = literal(0, L.Size);
    emit(NdOp::INT_SLESS, flag(N), {Result, Zero});
    // A chain of extended operations preserves Z until one limb is nonzero.
    emit(NdOp::BOOL_AND, flag(Z),
         {flag(Z), op(NdOp::INT_EQUAL, Result, Zero, 1)});
    return Result;
  }

  // The low bit of the condition code inverts the positive condition.
  NdVar predicate() {
    unsigned CC = I.bytes[0] & 15;
    NdVar Test;
    switch (CC >> 1) {
    case 0:
      return literal(1 - CC, 1);
    case 1:
      Test = op(NdOp::BOOL_OR, flag(C), flag(Z));
      break;
    case 2:
      Test = flag(C);
      break;
    case 3:
      Test = flag(Z);
      break;
    case 4:
      Test = flag(V);
      break;
    case 5:
      Test = flag(N);
      break;
    case 6:
      Test = op(NdOp::BOOL_XOR, flag(N), flag(V));
      break;
    case 7:
      Test = op(NdOp::BOOL_OR, flag(Z), op(NdOp::BOOL_XOR, flag(N), flag(V)));
      break;
    }
    return (CC & 1) ? Test : op(NdOp::BOOL_NOT, Test);
  }

  NdVar add(NdVar Base, int32_t Displacement) {
    return Displacement ? op(NdOp::INT_ADD, Base, imm(Displacement)) : Base;
  }

  enum class IndexForm { Brief, Full, Preindexed, Postindexed };

  NdVar indexed(const Operand &O, IndexForm Form) {
    const bool Brief = Form == IndexForm::Brief;
    const bool Post = Form == IndexForm::Postindexed;
    const bool Indirect = Post || Form == IndexForm::Preindexed;
    const auto &M = O.mem;
    if ((!Brief || M.scale > 1) && CPU != Core::M68020)
      refuse();
    const int32_t Displacement = Brief ? M.disp : M.in_disp;
    NdVar Base;
    if (M.base_reg == M68K_REG_PC && pcRelative(O.address_mode))
      Base = NdVar::dataAddress(relative(I, Displacement), Long);
    else if (isAddress(M.base_reg))
      Base = add(full(M.base_reg), Displacement);
    else if (M.base_reg == M68K_REG_INVALID && !Brief)
      Base = NdVar::dataAddress(uint32_t(Displacement), Long);
    else
      refuse();

    // The index is part of the pointer address for preindexing, and part
    // of the final address for postindexing. Apply the outer displacement last.
    if (Post)
      Base = load(Base, Long);
    if (M.index_reg != M68K_REG_INVALID) {
      auto Index = full(M.index_reg);
      if (!M.index_size)
        Index = resize(resize(Index, Word), Long, true);
      if (M.scale > 1)
        Index = op(NdOp::INT_MULT, Index, imm(M.scale));
      Base = op(NdOp::INT_ADD, Base, Index);
    } else if (Brief || Post) {
      refuse();
    }
    if (Form == IndexForm::Preindexed)
      Base = load(Base, Long);
    return Indirect ? add(Base, M.out_disp) : Base;
  }

  NdVar addressOf(const Operand &O) {
    if (O.type != M68K_OP_MEM)
      refuse();
    if (const auto A = staticAddress(I, O))
      return NdVar::dataAddress(*A, Long);
    switch (O.address_mode) {
    case M68K_AM_REGI_ADDR:
    case M68K_AM_REGI_ADDR_POST_INC:
    case M68K_AM_REGI_ADDR_PRE_DEC:
    case M68K_AM_REGI_ADDR_DISP:
      if (!isAddress(O.mem.base_reg))
        refuse();
      return add(full(O.mem.base_reg), O.mem.disp);
    case M68K_AM_PCI_INDEX_8_BIT_DISP:
    case M68K_AM_AREGI_INDEX_8_BIT_DISP:
      return indexed(O, IndexForm::Brief);
    case M68K_AM_PCI_INDEX_BASE_DISP:
    case M68K_AM_AREGI_INDEX_BASE_DISP:
      return indexed(O, IndexForm::Full);
    case M68K_AM_PC_MEMI_PRE_INDEX:
    case M68K_AM_MEMI_PRE_INDEX:
      return indexed(O, IndexForm::Preindexed);
    case M68K_AM_PC_MEMI_POST_INDEX:
    case M68K_AM_MEMI_POST_INDEX:
      return indexed(O, IndexForm::Postindexed);
    default:
      refuse();
    }
  }

  // A read-modify-write has a single effective address. Update its base
  // exactly once, even if a byte operation moves A7 by two bytes.
  struct Place {
    const Operand &O;
    uint16_t Bytes;
    NdVar EA;
    uint16_t Increment;
  };

  void requireEven(NdVar EA) {
    emitIntrinsic(Intrinsic::RequireAligned, {},
                  {resize(EA, 8), NdVar::scalar(2, 8)});
  }

  void requireDataAlignment(NdVar EA) {
    // The MC68020 permits unaligned data accesses. A control transfer
    // still needs an even instruction address on every core.
    if (CPU != Core::M68020)
      requireEven(EA);
  }

  Place locate(const Operand &O, uint16_t Bytes) {
    Place P{O, Bytes, {}, 0};
    if (O.type == M68K_OP_IMM || O.type == M68K_OP_REG)
      return P;
    P.EA = addressOf(O);
    const uint16_t Delta =
        O.mem.base_reg == M68K_REG_A7 && Bytes == 1 ? Word : Bytes;
    if (O.address_mode == M68K_AM_REGI_ADDR_PRE_DEC)
      emit(NdOp::INT_SUB, P.EA, {P.EA, imm(Delta)});
    if (O.address_mode == M68K_AM_REGI_ADDR_POST_INC)
      P.Increment = Delta;
    if (Bytes != 1)
      requireDataAlignment(P.EA);
    return P;
  }

  void finish(const Place &P) {
    if (P.Increment)
      emit(NdOp::INT_ADD, P.EA, {P.EA, imm(P.Increment)});
  }

  NdVar read(const Place &P) {
    if (P.O.type == M68K_OP_REG) {
      if (P.Bytes == 1 && !isData(P.O.reg))
        refuse();
      return resize(full(P.O.reg), P.Bytes);
    }
    if (P.O.type == M68K_OP_IMM)
      return literal(P.O.imm, P.Bytes);
    return load(P.EA, P.Bytes);
  }

  NdVar source(const Operand &O, uint16_t Bytes) {
    Place P = locate(O, Bytes);
    const auto Value = read(P);
    finish(P);
    return Value;
  }

  void write(const Place &P, NdVar Value) {
    if (P.O.type == M68K_OP_REG)
      writeData(P.O.reg, Value);
    else if (P.O.type == M68K_OP_MEM && !pcRelative(P.O.address_mode))
      emit(NdOp::STORE, {}, {P.EA, Value});
    else
      refuse();
    finish(P);
  }

  void push(NdVar Value) {
    const auto Stack = full(M68K_REG_A7);
    if (Value.isReg() && Value.Offset == SP)
      Value = op(NdOp::COPY, Value);
    emit(NdOp::INT_SUB, Stack, {Stack, imm(Long)});
    requireDataAlignment(Stack);
    emit(NdOp::STORE, {}, {Stack, Value});
  }

  // MOVEP uses one byte of each successive bus word. Either byte lane
  // may be selected, so even-address checks for ordinary words do not
  // apply. Issue high bytes first and leave the condition codes alone.
  void movePeripheral(uint16_t Bytes) {
    const bool Store = D.operands[0].type == M68K_OP_REG;
    const auto &Register = D.operands[Store ? 0 : 1];
    const auto &Memory = D.operands[Store ? 1 : 0];
    if ((Bytes != Word && Bytes != Long) || Register.type != M68K_OP_REG ||
        !isData(Register.reg) || Memory.type != M68K_OP_MEM ||
        Memory.address_mode != M68K_AM_REGI_ADDR_DISP)
      refuse();
    const auto Base = addressOf(Memory);
    if (Store) {
      const auto Value = full(Register.reg);
      for (unsigned I = 0; I < Bytes; ++I) {
        const auto Byte = op(NdOp::SUBBYTES, Value, imm(Bytes - 1 - I), 1);
        emit(NdOp::STORE, {}, {add(Base, I * Word), Byte});
      }
      return;
    }
    const auto ReadPair = [&](unsigned Offset) {
      const auto High = load(add(Base, Offset), 1);
      const auto Low = load(add(Base, Offset + Word), 1);
      return op(NdOp::CONCAT, High, Low, Word);
    };
    auto Value = ReadPair(0);
    if (Bytes == Long)
      Value = op(NdOp::CONCAT, Value, ReadPair(2 * Word), Long);
    writeData(Register.reg, Value);
  }

  void moveMultiple(uint16_t Bytes) {
    const bool Store = D.operands[0].type == M68K_OP_REG_BITS;
    const auto &List = D.operands[Store ? 0 : 1];
    const auto &Memory = D.operands[Store ? 1 : 0];
    const bool Pre = Memory.address_mode == M68K_AM_REGI_ADDR_PRE_DEC;
    const bool Post = Memory.address_mode == M68K_AM_REGI_ADDR_POST_INC;
    if (List.type != M68K_OP_REG_BITS || !List.register_bits ||
        List.register_bits > UINT16_MAX || (Store && Post) || (!Store && Pre) ||
        (Bytes != Word && Bytes != Long))
      refuse();
    // The decoder puts the predecrement mask in D0..A7 order.
    // The 68000 and 68010 store the original base if a predecrement
    // transfer also saves that register (M68000 PRM, MOVEM). The 68020
    // instead subtracts one operand size before storing the base.
    auto Base = addressOf(Memory);
    if (!Store && Base.isReg())
      Base = op(NdOp::COPY, Base);
    requireDataAlignment(Base);
    int Offset = 0;
    for (unsigned K = 0; K < 16; ++K) {
      const unsigned Index = Pre ? 15 - K : K;
      if (!(List.register_bits & (1u << Index)))
        continue;
      if (Pre)
        Offset -= Bytes;
      const auto EA = add(Base, Offset);
      if (Store) {
        auto Value = reg(Index);
        if (Pre && CPU == Core::M68020 && Value == Base)
          Value = add(Base, -int32_t(Bytes));
        emit(NdOp::STORE, {}, {EA, resize(Value, Bytes)});
      } else
        assign(reg(Index), resize(load(EA, Bytes), Long, true));
      if (!Pre)
        Offset += Bytes;
    }
    if (Pre || Post)
      emit(NdOp::INT_ADD, full(Memory.mem.base_reg), {Base, imm(Offset)});
  }

  void branch(IntegerControl Flow) {
    if (Flow.Opcode == NdOp::INTRINSIC) {
      emitIntrinsic(Intrinsic::M68KInstructionException, {},
                    {literal(llvm::support::endian::read16be(I.bytes), Word)});
      Audited = true;
      return;
    }
    // An exception frame, a module frame and callee stack cleanup each
    // need more than the ABI return value and implicit PC pop.
    if (I.id == M68K_INS_RTE || I.id == M68K_INS_RTM ||
        (I.id == M68K_INS_RTD && (CPU == Core::M68000 || D.operands[0].imm)))
      refuse();
    if (Flow.Opcode == NdOp::RETURN) {
      if (I.id == M68K_INS_RTR) {
        const auto Stack = full(M68K_REG_A7);
        requireDataAlignment(Stack);
        applyCCR(M68K_INS_MOVE, resize(load(Stack, Word), 1));
        emit(NdOp::INT_ADD, Stack, {Stack, imm(Word)});
      }
      emit(NdOp::RETURN, {}, {full(M68K_REG_D0)});
      return;
    }
    // Like the other integer targets, a call defines the ABI result
    // register. The saved PC belongs to the callee's stack frame.
    const bool Call =
        Flow.Opcode == NdOp::CALL || Flow.Opcode == NdOp::INDIR_CALL;
    const auto Result = Call ? full(M68K_REG_D0) : NdVar{};
    if (Flow.Target == InvalidVA) {
      auto Dest = addressOf(D.operands[0]);
      requireEven(Dest);
      emit(Flow.Opcode, Result, {Dest});
      return;
    }
    if (Flow.Target & 1)
      refuse();
    const auto Dest = NdVar::codeAddress(Flow.Target, Long);
    if (Flow.Opcode != NdOp::COND_BR) {
      emit(Flow.Opcode, Result, {Dest});
      return;
    }
    NdVar Taken = predicate();
    if (isCountedBranch(I)) {
      const auto &Counter = D.operands[0];
      if (Counter.type != M68K_OP_REG || !isData(Counter.reg))
        refuse();
      const auto Original = resize(full(Counter.reg), Word);
      auto Reduced = op(NdOp::INT_SUB, Original, literal(1, Word));
      writeData(Counter.reg, select(Taken, Original, Reduced));
      const auto More =
          op(NdOp::INT_NOTEQUAL, Reduced, literal(UINT16_MAX, Word), 1);
      Taken = op(NdOp::BOOL_AND, op(NdOp::BOOL_NOT, Taken), More);
    }
    emit(NdOp::COND_BR, {}, {Dest, Taken});
  }

  NdVar bitSelector(uint8_t Selector) {
    if (M68K_BF_IS_REG(Selector))
      return full(m68k_reg(M68K_REG_D0 + M68K_BF_REG_NUM(Selector)));
    return imm(Selector);
  }

  struct FieldMemory {
    NdVar Address;
    NdVar Aligned;
    NdVar Rotation;
    uint16_t Head;
    unsigned TailBytes;
    struct {
      NdVar Address;
      NdVar Active;
    } Tail[Long]{};
  };

  FieldMemory readMemoryField(const Operand &O, NdVar Offset, NdVar Shift) {
    constexpr uint16_t Wide = sizeof(uint64_t);
    constexpr unsigned Bits = Long * kBitsPerByte;
    constexpr unsigned LastBit = kBitsPerByte - 1;
    const auto &M = O.mem;
    const bool Variable = M68K_BF_IS_REG(M.width);
    const unsigned First = Offset.isConst() ? M.offset % kBitsPerByte : 0;
    const unsigned Last = Offset.isConst() ? First : LastBit;
    const auto BytesFor = [](unsigned Bits) {
      return (Bits + kBitsPerByte - 1) / kBitsPerByte;
    };
    const unsigned MinBytes = BytesFor(First + (Variable ? 1 : M.width));
    const unsigned Bytes = BytesFor(Last + (Variable ? Bits : M.width));
    const uint16_t Head = std::bit_floor(MinBytes);
    auto EA = addressOf(O);
    auto Bit = imm(First);
    if (Offset.isConst()) {
      EA = add(EA, M.offset / kBitsPerByte);
    } else {
      // Offset -1 names bit seven of the preceding byte.
      const auto ByteOffset = op(NdOp::INT_ASHR, Offset,
                                 imm(std::countr_zero(unsigned{kBitsPerByte})));
      Bit = op(NdOp::INT_AND, Offset, imm(LastBit));
      EA = op(NdOp::INT_ADD, EA, ByteOffset);
    }

    // Always read the largest native prefix guaranteed to be covered.
    // A field can span five bytes. Inactive suffix bytes contribute zero
    // to the window without touching their addresses, even at a page end.
    auto Window = resize(load(EA, Head), Wide);
    const auto Padding = (Wide - Bytes) * kBitsPerByte;
    const auto Rotation =
        Bit.isConst()
            ? literal(Padding + First, Wide)
            : op(NdOp::INT_ADD, literal(Padding, Wide), resize(Bit, Wide));
    FieldMemory Result{EA, {}, Rotation, Head, Bytes - Head};
    NdVar End;
    if (MinBytes != Bytes) {
      const auto Length =
          Variable ? op(NdOp::INT_SUB, imm(Bits), Shift) : imm(M.width);
      End = op(NdOp::INT_ADD, Bit, Length);
    }
    for (unsigned I = Head; I < Bytes; ++I) {
      auto &Tail = Result.Tail[I - Head];
      Tail.Address = add(EA, I);
      NdVar Byte;
      if (I < MinBytes) {
        Byte = load(Tail.Address, 1);
      } else {
        Tail.Active = op(NdOp::INT_LESS, imm(I * kBitsPerByte), End, 1);
        Byte = makeTemp(1);
        emitIntrinsic(Intrinsic::M68KLoadFieldByte, Byte,
                      {Tail.Address, Tail.Active});
      }
      Window = op(NdOp::INT_OR,
                  op(NdOp::INT_LEFT, Window, literal(kBitsPerByte, Wide)),
                  resize(Byte, Wide));
    }
    Result.Aligned = rotate(Window, Rotation);
    return Result;
  }

  void writeMemoryField(const FieldMemory &M, NdVar Updated) {
    constexpr uint16_t Wide = sizeof(uint64_t);
    const auto Aligned =
        op(NdOp::CONCAT, Updated, resize(M.Aligned, Long), Wide);
    const auto Window = rotate(Aligned, M.Rotation, true);
    const auto Head = M.TailBytes
                          ? op(NdOp::INT_RIGHT, Window,
                               literal(M.TailBytes * kBitsPerByte, Wide))
                          : Window;
    emit(NdOp::STORE, {}, {M.Address, resize(Head, M.Head)});
    for (unsigned I = 0; I < M.TailBytes; ++I) {
      const auto &Tail = M.Tail[I];
      const auto Byte = op(NdOp::SUBBYTES, Window, imm(M.TailBytes - I - 1), 1);
      if (Tail.Active.Size)
        emitIntrinsic(Intrinsic::M68KStoreFieldByte, {},
                      {Tail.Address, Tail.Active, Byte});
      else
        emit(NdOp::STORE, {}, {Tail.Address, Byte});
    }
  }

  void bitField() {
    const bool Insert = I.id == M68K_INS_BFINS;
    const auto &Field = D.operands[Insert ? 1 : 0];
    const auto &Other = D.operands[Insert ? 0 : 1];
    const bool Memory = Field.type == M68K_OP_MEM;
    if (CPU != Core::M68020 || !Field.mem.bitfield ||
        (!Memory && (Field.type != M68K_OP_REG || !isData(Field.reg))) ||
        (D.op_count == 2 && (Other.type != M68K_OP_REG || !isData(Other.reg))))
      refuse();
    const auto &M = Field.mem;
    constexpr unsigned Bits = Long * kBitsPerByte;
    if ((!M68K_BF_IS_REG(M.width) && (!M.width || M.width > Bits)) ||
        (!M68K_BF_IS_REG(M.offset) && M.offset >= Bits))
      refuse();
    const auto RawOffset = bitSelector(M.offset);
    const auto Offset = Memory || RawOffset.isConst()
                            ? RawOffset
                            : op(NdOp::INT_AND, RawOffset, imm(Bits - 1));
    const auto Width = bitSelector(M.width);
    // Left justify the field, with register bit zero at the MSB. Negating
    // the width modulo 32 also makes a dynamic zero select all 32 bits.
    const auto Shift = Width.isConst()
                           ? imm(Bits - Width.Offset)
                           : op(NdOp::INT_AND, op(NdOp::INT_SUB, imm(0), Width),
                                imm(Bits - 1));
    const auto Mask = op(NdOp::INT_LEFT, imm(UINT32_MAX), Shift);
    std::optional<FieldMemory> Window;
    NdVar Rotated;
    if (Memory) {
      Window = readMemoryField(Field, Offset, Shift);
      Rotated = op(NdOp::SUBBYTES, Window->Aligned, imm(Long), Long);
    } else {
      Rotated = rotate(full(Field.reg), Offset);
    }
    const auto Value = Insert ? op(NdOp::INT_LEFT, full(Other.reg), Shift)
                              : op(NdOp::INT_AND, Rotated, Mask);
    logic(Value);
    Audited = true;
    NdVar Updated;
    switch (I.id) {
    case M68K_INS_BFTST:
      return;
    case M68K_INS_BFEXTU:
    case M68K_INS_BFEXTS:
      assign(full(Other.reg),
             op(I.id == M68K_INS_BFEXTU ? NdOp::INT_RIGHT : NdOp::INT_ASHR,
                Value, Shift));
      return;
    case M68K_INS_BFFFO: {
      const auto Length = op(NdOp::INT_SUB, imm(Bits), Shift);
      const auto Index = select(flag(Z), Length, op(NdOp::LZCOUNT, Value));
      assign(full(Other.reg), op(NdOp::INT_ADD, Offset, Index));
      return;
    }
    case M68K_INS_BFCHG:
      Updated = op(NdOp::INT_XOR, Rotated, Mask);
      break;
    case M68K_INS_BFSET:
      Updated = op(NdOp::INT_OR, Rotated, Mask);
      break;
    case M68K_INS_BFCLR:
    case M68K_INS_BFINS:
      Updated = op(NdOp::INT_AND, Rotated, op(NdOp::INT_NOT, Mask));
      if (Insert)
        Updated = op(NdOp::INT_OR, Updated, Value);
      break;
    default:
      refuse();
    }
    if (Window) {
      if (pcRelative(Field.address_mode))
        refuse();
      writeMemoryField(*Window, Updated);
    } else {
      assign(full(Field.reg), rotate(Updated, Offset, true));
    }
  }

  void packDigits() {
    const auto &A = D.operands[0], &B = D.operands[1], &Adjust = D.operands[2];
    const bool Memory = A.type == M68K_OP_MEM;
    if (CPU != Core::M68020 || D.op_count != 3 || Adjust.type != M68K_OP_IMM)
      refuse();
    if (Memory) {
      if (B.type != M68K_OP_MEM ||
          A.address_mode != M68K_AM_REGI_ADDR_PRE_DEC ||
          B.address_mode != M68K_AM_REGI_ADDR_PRE_DEC)
        refuse();
    } else if (A.type != M68K_OP_REG || B.type != M68K_OP_REG ||
               !isData(A.reg) || !isData(B.reg)) {
      refuse();
    }

    // The unpacked digits occupy the low nibbles of two bytes. Apply
    // the 16-bit adjustment on the unpacked side, including any carry.
    const bool Pack = I.id == M68K_INS_PACK;
    const auto Adjustment = literal(Adjust.imm, Word);
    NdVar Input;
    if (Memory && Pack) {
      const auto Low = source(A, 1);
      const auto High = source(A, 1);
      Input = op(NdOp::CONCAT, High, Low, Word);
    } else {
      Input = resize(source(A, Pack ? Word : 1), Word);
    }
    if (Pack)
      Input = op(NdOp::INT_ADD, Input, Adjustment);
    const auto Low = op(NdOp::INT_AND, Input, literal(0x0f, Word));
    const auto High =
        op(Pack ? NdOp::INT_RIGHT : NdOp::INT_LEFT, Input, literal(4, Word));
    auto Value =
        op(NdOp::INT_OR, Low,
           op(NdOp::INT_AND, High, literal(Pack ? 0xf0 : 0xf00, Word)));
    if (!Pack)
      Value = op(NdOp::INT_ADD, Value, Adjustment);
    if (Memory && !Pack) {
      const auto Lower = resize(Value, 1);
      write(locate(B, 1), Lower);
      const auto Upper = op(NdOp::SUBBYTES, Value, imm(1), 1);
      write(locate(B, 1), Upper);
    } else {
      const auto Result = Pack ? resize(Value, 1) : Value;
      write(locate(B, Result.Size), Result);
    }
    Audited = true;
  }

  void bitOperation() {
    const auto &Index = D.operands[0], &Target = D.operands[1];
    if (Index.type != M68K_OP_IMM &&
        (Index.type != M68K_OP_REG || !isData(Index.reg)))
      refuse();
    const bool Register = Target.type == M68K_OP_REG && isData(Target.reg);
    if (!Register && Target.type != M68K_OP_MEM &&
        !(I.id == M68K_INS_BTST && Index.type == M68K_OP_REG &&
          Target.type == M68K_OP_IMM))
      refuse();
    const uint16_t Bytes = Register ? Long : 1;
    const auto Number = op(NdOp::INT_AND, source(Index, Bytes),
                           literal(Bytes * kBitsPerByte - 1, Bytes));
    const auto Mask = op(NdOp::INT_LEFT, literal(1, Bytes), Number);
    const auto Dest = locate(Target, Bytes);
    const auto Old = read(Dest);
    emit(NdOp::INT_EQUAL, flag(Z),
         {op(NdOp::INT_AND, Old, Mask), literal(0, Bytes)});
    switch (I.id) {
    case M68K_INS_BTST:
      finish(Dest);
      return;
    case M68K_INS_BCHG:
      write(Dest, op(NdOp::INT_XOR, Old, Mask));
      return;
    case M68K_INS_BCLR:
      write(Dest, op(NdOp::INT_AND, Old, op(NdOp::INT_NOT, Mask)));
      return;
    case M68K_INS_BSET:
      write(Dest, op(NdOp::INT_OR, Old, Mask));
      return;
    default:
      refuse();
    }
  }

  NdVar readCCR() {
    // Unimplemented bits read as zeros. MOVE from CCR does not update flags.
    auto Value = literal(0, Word);
    unsigned Index = 0;
    for (const auto Offset : {C, V, Z, N, X}) {
      const auto Bit = op(NdOp::INT_AND, flag(Offset), literal(1, 1));
      const auto Mask =
          op(NdOp::INT_LEFT, resize(Bit, Word), literal(Index++, Word));
      Value = op(NdOp::INT_OR, Value, Mask);
    }
    return Value;
  }

  void writeCCR(const Operand &A, uint16_t Bytes) {
    // MOVE to CCR reads a word. Only its low five bits are implemented
    // on the 68000. The immediate logical forms operate on a byte.
    const bool Move = I.id == M68K_INS_MOVE;
    if (Move ? (Bytes != Word || (A.type == M68K_OP_REG && !isData(A.reg)))
             : (Bytes != 1 || A.type != M68K_OP_IMM))
      refuse();
    applyCCR(I.id, resize(source(A, Bytes), 1));
  }

  void applyCCR(unsigned Id, NdVar Value) {
    unsigned Index = 0;
    for (const auto Offset : {C, V, Z, N, X}) {
      const auto Dest = flag(Offset);
      const auto Mask = literal(1u << Index++, 1);
      const auto Bit = op(NdOp::INT_NOTEQUAL, op(NdOp::INT_AND, Value, Mask),
                          literal(0, 1), 1);
      switch (Id) {
      case M68K_INS_MOVE:
        assign(Dest, Bit);
        break;
      case M68K_INS_ANDI:
        emit(NdOp::BOOL_AND, Dest, {Dest, Bit});
        break;
      case M68K_INS_ORI:
        emit(NdOp::BOOL_OR, Dest, {Dest, Bit});
        break;
      case M68K_INS_EORI:
        emit(NdOp::BOOL_XOR, Dest, {Dest, Bit});
        break;
      default:
        refuse();
      }
    }
  }

  LowInstructionUndefinedEffects *Undefined = nullptr;
  bool Audited = false;

  void undefinedBit(uint64_t Offset, std::optional<NdVar> When = std::nullopt) {
    if (Undefined)
      Undefined->Effects.push_back(
          {Ops.size() - OpsStart, flag(Offset), 0, 1, When});
  }

  struct LongRegisters {
    NdVar Low;
    NdVar High;
    bool Pair;
  };

  LongRegisters longRegisters(const Operand &Dest) {
    if (CPU != Core::M68020 ||
        (Dest.type != M68K_OP_REG && Dest.type != M68K_OP_REG_PAIR))
      refuse();
    const bool Pair = Dest.type == M68K_OP_REG_PAIR;
    const auto Low = Pair ? Dest.reg_pair.reg_1 : Dest.reg;
    const auto High = Pair ? Dest.reg_pair.reg_0 : Low;
    if (!isData(Low) || !isData(High))
      refuse();
    return {full(Low), full(High), Pair};
  }

  void multiplyLong(const Operand &A, const Operand &B, bool Signed) {
    const auto Dest = longRegisters(B);
    // Writing both halves to the same register is undefined for MULx.L.
    if (Dest.Pair && Dest.High == Dest.Low)
      refuse();
    constexpr uint16_t Wide = sizeof(uint64_t);
    const auto R = resize(source(A, Long), Wide, Signed);
    const auto L = resize(Dest.Low, Wide, Signed);
    const auto Product = op(NdOp::INT_MULT, L, R);
    const auto Low = resize(Product, Long);
    if (Dest.Pair) {
      logic(Product);
      emit(NdOp::SUBBYTES, Dest.High, {Product, imm(Long)});
    } else {
      signs(Low);
      assign(flag(C), literal(0, 1));
      // A truncated product overflows if extending it back cannot
      // reproduce the exact 64-bit signed or unsigned product.
      emit(NdOp::INT_NOTEQUAL, flag(V), {Product, resize(Low, Wide, Signed)});
    }
    assign(Dest.Low, Low);
    Audited = true;
  }

  void divide(const Operand &A, const Operand &B, uint16_t Bytes) {
    const bool Signed = I.id == M68K_INS_DIVS || I.id == M68K_INS_DIVSL;
    const bool NarrowPair = I.id == M68K_INS_DIVSL || I.id == M68K_INS_DIVUL;
    if ((Bytes != Long && Bytes != Word) ||
        (Bytes == Word &&
         (B.type != M68K_OP_REG || !isData(B.reg) || NarrowPair)) ||
        (A.type == M68K_OP_REG && !isData(A.reg)))
      refuse();
    const auto Dest = Bytes == Long
                          ? longRegisters(B)
                          : LongRegisters{full(B.reg), full(B.reg), false};
    if (NarrowPair && (!Dest.Pair || Dest.High == Dest.Low))
      refuse();

    const auto Divisor = source(A, Bytes);
    const auto Zero = op(NdOp::INT_EQUAL, Divisor, literal(0, Bytes), 1);
    emitIntrinsic(Intrinsic::M68KDivideByZero, {}, {Zero});

    // A pair names both dividend halves except for DIVSL and DIVUL, where
    // the first register is only a remainder destination.
    constexpr uint16_t Wide = sizeof(uint64_t);
    const bool WideDividend = Dest.Pair && !NarrowPair;
    const auto L = WideDividend ? op(NdOp::CONCAT, Dest.High, Dest.Low, Wide)
                                : resize(Dest.Low, Wide, Signed);
    auto R = resize(select(Zero, literal(1, Bytes), Divisor), Wide, Signed);
    if (Signed && WideDividend) {
      // Guard signed host overflow in INT64_MIN / -1. Dividing by +1
      // in this case also overflows the 32-bit quotient, so neither
      // destination is written and the same flag rule applies.
      const auto Min =
          op(NdOp::INT_EQUAL, L, literal(uint64_t(INT64_MIN), Wide), 1);
      const auto MinusOne =
          op(NdOp::INT_EQUAL, R, literal(UINT64_MAX, Wide), 1);
      R = select(op(NdOp::BOOL_AND, Min, MinusOne, 1), literal(1, Wide), R);
    }
    const auto Quotient = op(Signed ? NdOp::INT_SDIV : NdOp::INT_DIV, L, R);
    const auto Low = resize(Quotient, Bytes);
    const auto Overflow =
        op(NdOp::INT_NOTEQUAL, Quotient, resize(Low, Wide, Signed), 1);
    NdVar Result = Low;
    if (Bytes == Word || Dest.High != Dest.Low) {
      const auto Remainder =
          resize(op(Signed ? NdOp::INT_SREM : NdOp::INT_REM, L, R), Bytes);
      if (Bytes == Word)
        Result = op(NdOp::CONCAT, Remainder, Low, Long);
      else
        assign(Dest.High, select(Overflow, Dest.High, Remainder));
    }
    assign(Dest.Low, select(Overflow, Dest.Low, Result));
    assign(flag(V), Overflow);
    assign(flag(C), literal(0, 1));

    // N and Z follow the quotient on success. On overflow these same bits
    // are only one possible realization. Record both independent choices
    // at the original operation boundary using the saved overflow predicate.
    signs(Low);
    undefinedBit(N, Overflow);
    undefinedBit(Z, Overflow);
    Audited = true;
  }

  void checkBounds(const Operand &A, m68k_reg Register, uint16_t Bytes) {
    const auto Upper = source(A, Bytes);
    const auto Value = resize(full(Register), Bytes);
    const auto Negative = op(NdOp::INT_SLESS, Value, literal(0, Bytes), 1);
    const auto Above = op(NdOp::INT_SLESS, Upper, Value, 1);
    assign(flag(N), Negative);
    emitIntrinsic(Intrinsic::M68KCheckBounds, {},
                  {op(NdOp::BOOL_OR, Negative, Above)});
    // Only X is preserved on the ordinary continuation. Materialize one
    // choice for each unspecified bit and expose the complete arbitrary set.
    for (const auto Offset : {Z, V, C})
      assign(flag(Offset), literal(0, 1));
    for (const auto Offset : {N, Z, V, C})
      undefinedBit(Offset);
    Audited = true;
  }

  void compareBounds(const Operand &A, const Operand &B, uint16_t Bytes) {
    if (CPU != Core::M68020 || (Bytes != 1 && Bytes != Word && Bytes != Long) ||
        A.type != M68K_OP_MEM || A.address_mode == M68K_AM_REGI_ADDR_POST_INC ||
        A.address_mode == M68K_AM_REGI_ADDR_PRE_DEC || B.type != M68K_OP_REG ||
        (!isData(B.reg) && !isAddress(B.reg)))
      refuse();
    const auto Base = addressOf(A);
    const uint16_t Width = isAddress(B.reg) ? Long : Bytes;
    const auto Lower = resize(load(Base, Bytes), Width, true);
    const auto Upper = resize(load(add(Base, Bytes), Bytes), Width, true);
    const auto Value = resize(full(B.reg), Width);
    // Translate the lower bound to zero at the comparison width. This
    // covers signed and unsigned intervals, including ones crossing zero.
    const auto Range = op(NdOp::INT_SUB, Upper, Lower);
    const auto Offset = op(NdOp::INT_SUB, Value, Lower);
    emit(NdOp::INT_LESS, flag(C), {Range, Offset});
    emit(NdOp::BOOL_OR, flag(Z),
         {op(NdOp::INT_EQUAL, Lower, Value, 1),
          op(NdOp::INT_EQUAL, Upper, Value, 1)});
    for (const auto Bit : {N, V})
      assign(flag(Bit), literal(0, 1));
    if (I.id == M68K_INS_CHK2)
      emitIntrinsic(Intrinsic::M68KCheckBounds, {}, {flag(C)});
    undefinedBit(N);
    undefinedBit(V);
    Audited = true;
  }

  void decimal(const Place &Dest, NdVar L, NdVar R) {
    if (Dest.Bytes != 1 || L.Size != 1 || R.Size != 1)
      refuse();
    const auto Units = [&](NdVar V) {
      return op(NdOp::INT_AND, V, literal(15, 1));
    };
    const auto Invalid = [&](NdVar V, NdVar Low) {
      return op(NdOp::BOOL_OR, op(NdOp::INT_LESS, literal(9, 1), Low, 1),
                op(NdOp::INT_LESS, literal(0x99, 1), V, 1));
    };
    const auto A = Units(L), B = Units(R);
    // The programmer's manual specifies packed decimal operands only.
    // Stop outside that domain without assigning an exception vector.
    auto Bad = Invalid(R, B);
    if (I.id != M68K_INS_NBCD)
      Bad = op(NdOp::BOOL_OR, Invalid(L, A), Bad);
    emitIntrinsic(Intrinsic::M68KInvalidBCD, {}, {Bad});

    // Correct the units digit first. In a word the corrected sum cannot
    // wrap, and a borrow wraps above every valid two-digit result.
    const bool Add = I.id == M68K_INS_ABCD;
    const auto Arithmetic = Add ? NdOp::INT_ADD : NdOp::INT_SUB;
    const auto WithX = op(NdOp::INT_ADD, B, flag(X));
    const auto Adjust =
        Add ? op(NdOp::INT_LESS, literal(9, 1), op(NdOp::INT_ADD, A, WithX), 1)
            : op(NdOp::INT_LESS, A, WithX, 1);
    const auto Partial = op(Arithmetic, resize(L, Word),
                            resize(op(NdOp::INT_ADD, R, flag(X)), Word));
    const auto Corrected =
        op(Arithmetic, Partial,
           select(Adjust, literal(6, Word), literal(0, Word)));
    const auto Carry = op(NdOp::INT_LESS, literal(0x99, Word), Corrected, 1);
    const auto Result = op(Arithmetic, resize(Corrected, 1),
                           select(Carry, literal(0x60, 1), literal(0, 1)));
    assign(flag(C), Carry);
    assign(flag(X), Carry);
    emit(NdOp::BOOL_AND, flag(Z),
         {flag(Z), op(NdOp::INT_EQUAL, Result, literal(0, 1), 1)});
    for (auto Offset : {N, V})
      assign(flag(Offset), literal(0, 1));
    write(Dest, Result);
    undefinedBit(N);
    undefinedBit(V);
    Audited = true;
  }

  void binary(uint16_t Bytes) {
    if (isBitOperation(I.id))
      return bitOperation();
    const Operand &A = D.operands[0], &B = D.operands[1];
    if (I.id == M68K_INS_CMP2 || I.id == M68K_INS_CHK2)
      return compareBounds(A, B, Bytes);
    if (B.type == M68K_OP_REG && B.reg == M68K_REG_CCR)
      return writeCCR(A, Bytes);
    if (I.id == M68K_INS_MOVE && A.type == M68K_OP_REG &&
        A.reg == M68K_REG_CCR) {
      if (CPU == Core::M68000 || Bytes != Word)
        refuse();
      const auto Dest = locate(B, Word);
      write(Dest, readCCR());
      return;
    }
    if (I.id == M68K_INS_MOVEP)
      return movePeripheral(Bytes);
    if (I.id == M68K_INS_MOVEM) {
      moveMultiple(Bytes);
      return;
    }
    if (I.id == M68K_INS_MOVEQ) {
      if (A.type != M68K_OP_IMM || B.type != M68K_OP_REG)
        refuse();
      auto Value = imm(int32_t(int8_t(A.imm)));
      logic(Value);
      writeData(B.reg, Value);
      return;
    }
    if (I.id == M68K_INS_LINK) {
      if ((Bytes != Word && !(CPU == Core::M68020 && Bytes == Long)) ||
          A.type != M68K_OP_REG || !isAddress(A.reg) || A.reg == M68K_REG_A7 ||
          B.type != M68K_OP_IMM)
        refuse();
      const auto Frame = full(A.reg), Stack = full(M68K_REG_A7);
      push(Frame);
      assign(Frame, Stack);
      const int32_t Displacement =
          Bytes == Word ? int16_t(B.imm) : int32_t(B.imm);
      emit(NdOp::INT_ADD, Stack, {Stack, imm(Displacement)});
      return;
    }
    if (I.id == M68K_INS_EXG) {
      if (A.type != M68K_OP_REG || B.type != M68K_OP_REG)
        refuse();
      const auto Left = full(A.reg), Right = full(B.reg);
      const auto Old = op(NdOp::COPY, Left);
      assign(Left, Right);
      assign(Right, Old);
      return;
    }
    if (I.id == M68K_INS_CMPM) {
      if (Bytes != Long && Bytes != Word && Bytes != 1)
        refuse();
      if (A.type != M68K_OP_MEM || B.type != M68K_OP_MEM ||
          A.address_mode != M68K_AM_REGI_ADDR_POST_INC ||
          B.address_mode != M68K_AM_REGI_ADDR_POST_INC)
        refuse();
      // Sequence both increments even when Ax == Ay.
      const auto R = source(A, Bytes);
      const auto L = source(B, Bytes);
      arithmetic(true, L, R, true);
      return;
    }
    if (B.type == M68K_OP_REG && isAddress(B.reg)) {
      const auto Dest = full(B.reg);
      if (I.id == M68K_INS_LEA) {
        assign(Dest, addressOf(A));
        return;
      }
      if (Bytes != Word && Bytes != Long)
        refuse();
      const auto R = resize(source(A, Bytes), Long, true);
      switch (I.id) {
      case M68K_INS_MOVEA:
        assign(Dest, R);
        return;
      case M68K_INS_ADDQ:
      case M68K_INS_ADDA:
        emit(NdOp::INT_ADD, Dest, {Dest, R});
        return;
      case M68K_INS_SUBQ:
      case M68K_INS_SUBA:
        emit(NdOp::INT_SUB, Dest, {Dest, R});
        return;
      case M68K_INS_CMPA:
        arithmetic(true, Dest, R, true);
        return;
      default:
        refuse();
      }
    }
    if (Bytes != Long && Bytes != Word && Bytes != 1)
      refuse();
    if (I.id == M68K_INS_DIVS || I.id == M68K_INS_DIVU ||
        I.id == M68K_INS_DIVSL || I.id == M68K_INS_DIVUL)
      return divide(A, B, Bytes);
    if (I.id == M68K_INS_CHK) {
      if ((Bytes != Word && !(CPU == Core::M68020 && Bytes == Long)) ||
          B.type != M68K_OP_REG || !isData(B.reg) ||
          (A.type == M68K_OP_REG && !isData(A.reg)))
        refuse();
      return checkBounds(A, B.reg, Bytes);
    }
    if (I.id == M68K_INS_MULS || I.id == M68K_INS_MULU) {
      const bool Signed = I.id == M68K_INS_MULS;
      if (Bytes == Long)
        return multiplyLong(A, B, Signed);
      if (Bytes != Word || B.type != M68K_OP_REG || !isData(B.reg))
        refuse();
      auto R = resize(source(A, Word), Long, Signed);
      auto L = resize(source(B, Word), Long, Signed);
      auto Value = op(NdOp::INT_MULT, L, R);
      logic(Value);
      assign(full(B.reg), Value);
      return;
    }
    auto R = source(A, Bytes);
    if (I.id == M68K_INS_MOVE) {
      // MOVE.L An,-(An) reads the old base. A postincrement source
      // completes before the destination's effective address is computed.
      if (R.isReg() && B.type == M68K_OP_MEM &&
          B.address_mode == M68K_AM_REGI_ADDR_PRE_DEC &&
          full(B.mem.base_reg).Offset == R.Offset)
        R = op(NdOp::COPY, R);
      auto Dest = locate(B, Bytes);
      logic(R);
      write(Dest, R);
      return;
    }
    const auto Dest = locate(B, Bytes);
    const auto L = read(Dest);
    NdVar Value;
    switch (I.id) {
    case M68K_INS_ABCD:
    case M68K_INS_SBCD:
    case M68K_INS_ADDX:
    case M68K_INS_SUBX:
      if (!((A.type == M68K_OP_REG && B.type == M68K_OP_REG && isData(A.reg) &&
             isData(B.reg)) ||
            (A.type == M68K_OP_MEM && B.type == M68K_OP_MEM &&
             A.address_mode == M68K_AM_REGI_ADDR_PRE_DEC &&
             B.address_mode == M68K_AM_REGI_ADDR_PRE_DEC)))
        refuse();
      if (I.id == M68K_INS_ABCD || I.id == M68K_INS_SBCD)
        return decimal(Dest, L, R);
      write(Dest, extendedArithmetic(I.id == M68K_INS_SUBX, L, R));
      return;
    case M68K_INS_CMP:
    case M68K_INS_CMPI:
      arithmetic(true, L, R, true);
      finish(Dest);
      return;
    case M68K_INS_ADD:
    case M68K_INS_ADDI:
    case M68K_INS_ADDQ:
      write(Dest, arithmetic(false, L, R));
      return;
    case M68K_INS_SUB:
    case M68K_INS_SUBI:
    case M68K_INS_SUBQ:
      write(Dest, arithmetic(true, L, R));
      return;
    case M68K_INS_AND:
    case M68K_INS_ANDI:
      Value = op(NdOp::INT_AND, L, R);
      break;
    case M68K_INS_OR:
    case M68K_INS_ORI:
      Value = op(NdOp::INT_OR, L, R);
      break;
    case M68K_INS_EOR:
    case M68K_INS_EORI:
      Value = op(NdOp::INT_XOR, L, R);
      break;
    default:
      refuse();
    }
    logic(Value);
    write(Dest, Value);
  }

  void unary(uint16_t Bytes) {
    const auto &A = D.operands[0];
    if (I.id == M68K_INS_UNLK) {
      if (A.type != M68K_OP_REG || !isAddress(A.reg) || A.reg == M68K_REG_A7)
        refuse();
      const auto Frame = full(A.reg), Stack = full(M68K_REG_A7);
      assign(Stack, Frame);
      requireDataAlignment(Stack);
      assign(Frame, load(Stack, Long));
      emit(NdOp::INT_ADD, Stack, {Stack, imm(Long)});
      return;
    }
    if (I.id == M68K_INS_PEA) {
      auto Value = addressOf(A);
      if (PushesNumber)
        Value = NdVar::scalar(Value.Offset, Long);
      push(Value);
      return;
    }
    if (I.id == M68K_INS_SWAP) {
      if (A.type != M68K_OP_REG || !isData(A.reg))
        refuse();
      auto V = rotate(full(A.reg), imm(16));
      logic(V);
      assign(full(A.reg), V);
      return;
    }
    if (Bytes != Long && Bytes != Word && Bytes != 1)
      refuse();
    const auto Dest = locate(A, Bytes);
    NdVar Value;
    switch (I.id) {
    case M68K_INS_CLR:
      // On a 68000 CLR to memory reads the old value before writing.
      if (CPU == Core::M68000 && A.type == M68K_OP_MEM)
        (void)read(Dest);
      Value = literal(0, Bytes);
      break;
    case M68K_INS_TAS: {
      if (Bytes != 1)
        refuse();
      NdVar Original;
      if (A.type == M68K_OP_REG && isData(A.reg)) {
        Original = read(Dest);
        write(Dest, op(NdOp::INT_OR, Original, literal(kTestAndSetMask, 1)));
      } else if (A.type == M68K_OP_MEM && !pcRelative(A.address_mode)) {
        Original = makeTemp(Bytes);
        emitIntrinsic(
            Intrinsic::M68KTestAndSet, Original,
            {literal(kTestAndSetMask, Bytes), Dest.EA, literal(Bytes, Word)},
            kTestAndSetOrder);
        finish(Dest);
      } else
        refuse();
      logic(Original);
      Audited = true;
      return;
    }
    case M68K_INS_TST:
      logic(read(Dest));
      finish(Dest);
      return;
    case M68K_INS_NEG:
      write(Dest, arithmetic(true, literal(0, Bytes), read(Dest)));
      return;
    case M68K_INS_NBCD:
      return decimal(Dest, literal(0, 1), read(Dest));
    case M68K_INS_NEGX:
      write(Dest, extendedArithmetic(true, literal(0, Bytes), read(Dest)));
      return;
    case M68K_INS_NOT:
      Value = op(NdOp::INT_NOT, read(Dest));
      break;
    case M68K_INS_EXTB:
      if (CPU != Core::M68020 || Bytes != Long || A.type != M68K_OP_REG ||
          !isData(A.reg))
        refuse();
      Value = resize(resize(full(A.reg), 1), Long, true);
      break;
    case M68K_INS_EXT:
      if (A.type != M68K_OP_REG || !isData(A.reg) || Bytes < Word)
        refuse();
      Value = resize(resize(full(A.reg), Bytes / 2), Bytes, true);
      break;
    default:
      // Scc writes a byte of all ones on a true condition.
      if ((I.bytes[0] & 0xf0) == 0x50 && (I.bytes[1] & 0xc0) == 0xc0 &&
          Bytes == 1 &&
          (A.type == M68K_OP_MEM || (A.type == M68K_OP_REG && isData(A.reg)))) {
        // As with CLR, the 68000 reads a memory destination first.
        if (CPU == Core::M68000 && A.type == M68K_OP_MEM)
          (void)read(Dest);
        write(Dest, select(predicate(), literal(255, 1), literal(0, 1)));
        return;
      }
      refuse();
    }
    logic(Value);
    write(Dest, Value);
  }

  void shift(uint16_t Bytes) {
    if ((D.op_count != 1 && D.op_count != 2) ||
        (Bytes != 1 && Bytes != Word && Bytes != Long))
      refuse();
    const auto &A = D.operands[0], &B = D.operands[D.op_count - 1];
    const bool Memory = D.op_count == 1;
    if (Memory ? (Bytes != Word || B.type != M68K_OP_MEM)
               : (B.type != M68K_OP_REG || !isData(B.reg)))
      refuse();
    // Register counts use the low six bits. Widen before shifting so
    // counts at and beyond the operand width never become modulo shifts.
    const unsigned Bits = Bytes * kBitsPerByte;
    const auto Wide = [](uint64_t V) { return NdVar::scalar(V, 8); };
    NdVar Count;
    if (Memory)
      Count = Wide(1);
    else if (A.type == M68K_OP_IMM && A.imm && A.imm <= 8)
      Count = Wide(A.imm);
    else if (A.type == M68K_OP_REG && isData(A.reg))
      Count = resize(op(NdOp::INT_AND, full(A.reg), imm(63)), 8);
    else
      refuse();
    const auto Zero = op(NdOp::INT_EQUAL, Count, Wide(0), 1);
    const auto Dest = locate(B, Bytes);
    const auto Old = read(Dest);
    const bool Rotate = I.id == M68K_INS_ROL || I.id == M68K_INS_ROR;
    const bool ThroughX = I.id == M68K_INS_ROXL || I.id == M68K_INS_ROXR;
    const bool Right = I.id == M68K_INS_ASR || I.id == M68K_INS_LSR ||
                       I.id == M68K_INS_ROR || I.id == M68K_INS_ROXR;
    const bool Signed = I.id == M68K_INS_ASR;
    const auto Bit = [&](NdVar V, unsigned N) {
      if (N)
        V = op(NdOp::INT_RIGHT, V, literal(N, V.Size));
      return resize(op(NdOp::INT_AND, V, literal(1, V.Size)), 1);
    };
    NdVar Value, Carry;
    if (ThroughX) {
      // Rotate a 9-, 17- or 33-bit value. Both shifts stay below 64,
      // even for a multiple of the cycle length. At count zero C takes X.
      const auto Extension = op(NdOp::INT_LEFT, resize(flag(X), 8), Wide(Bits));
      const auto Input = op(NdOp::INT_OR, resize(Old, 8), Extension);
      const auto Cycle = Wide(Bits + 1);
      const auto N = op(NdOp::INT_REM, Count, Cycle);
      const auto Inverse = op(NdOp::INT_SUB, Cycle, N);
      const auto LeftPart = op(NdOp::INT_LEFT, Input, Right ? Inverse : N);
      const auto RightPart = op(NdOp::INT_RIGHT, Input, Right ? N : Inverse);
      const auto Rotated = op(NdOp::INT_OR, LeftPart, RightPart);
      Value = resize(Rotated, Bytes);
      Carry = Bit(Rotated, Bits);
      assign(flag(X), Carry);
    } else if (Rotate) {
      Value = rotate(Old, resize(Count, Bytes), Right);
      Carry = Bit(Value, Right ? Bits - 1 : 0);
    } else {
      auto Input = resize(Old, 8, Signed);
      const auto Shift = !Right   ? NdOp::INT_LEFT
                         : Signed ? NdOp::INT_ASHR
                                  : NdOp::INT_RIGHT;
      auto Shifted = op(Shift, Input, Count);
      Value = resize(Shifted, Bytes);
      if (Right) {
        auto Before =
            op(NdOp::INT_AND, op(NdOp::INT_SUB, Count, Wide(1)), Wide(63));
        Carry = Bit(op(Shift, Input, Before), 0);
      } else
        Carry = Bit(Shifted, Bits);
      assign(flag(X), Count.isConst() ? Carry : select(Zero, flag(X), Carry));
    }
    assign(flag(C), ThroughX || Count.isConst()
                        ? Carry
                        : select(Zero, literal(0, 1), Carry));
    if (I.id == M68K_INS_ASL) {
      // ASL overflows if any step changed the sign. The surviving value
      // can reconstruct the original by sign extension exactly otherwise.
      auto Back = op(NdOp::INT_ASHR, resize(Value, 8, true), Count);
      emit(NdOp::INT_NOTEQUAL, flag(V), {Back, resize(Old, 8, true)});
    } else
      assign(flag(V), literal(0, 1));
    signs(Value);
    write(Dest, Value);
  }

  void compareSwap(uint16_t Bytes) {
    const auto &Compare = D.operands[0], &Update = D.operands[1],
               &Memory = D.operands[2];
    if (CPU != Core::M68020 || D.op_count != 3 ||
        (Bytes != 1 && Bytes != Word && Bytes != Long) ||
        Compare.type != M68K_OP_REG || !isData(Compare.reg) ||
        Update.type != M68K_OP_REG || !isData(Update.reg) ||
        Memory.type != M68K_OP_MEM || pcRelative(Memory.address_mode))
      refuse();
    const auto Expected = resize(full(Compare.reg), Bytes);
    const auto Desired = resize(full(Update.reg), Bytes);
    const auto Dest = locate(Memory, Bytes);
    const auto Old = makeTemp(Bytes);
    emit(NdOp::ATOMIC_CMPXCHG, Old, {Dest.EA, Expected, Desired},
         NdMemoryOrdering::SequentiallyConsistent);
    finish(Dest);
    // Set flags as for CMP Dc,<ea>. On success the old value already
    // equals Dc, so writing back that value also covers the failure case.
    arithmetic(true, Old, Expected, true);
    writeData(Compare.reg, Old);
    Audited = true;
  }

  void conditionalTrap() {
    if (CPU != Core::M68020 || !isConditionalTrap(I))
      refuse();
    // The extension belongs to the handler, not to the condition test.
    emitIntrinsic(Intrinsic::M68KTrapCondition, {}, {predicate()});
    Audited = true;
  }

  void run() {
    if (I.id >= M68K_INS_TRAPT && I.id <= M68K_INS_TRAPLE)
      return conditionalTrap();
    if (auto Flow = control(I); Flow.Opcode != NdOp::NOP) {
      branch(Flow);
      return;
    }
    if (I.id == M68K_INS_TRAPV && !D.op_count && I.size == Word) {
      emitIntrinsic(Intrinsic::M68KTrapOverflow, {}, {flag(V)});
      Audited = true;
      return;
    }
    if (I.id == M68K_INS_NOP && I.size == Word) {
      emit(NdOp::NOP, {}, {});
      return;
    }
    if (D.op_size.type != M68K_SIZE_TYPE_CPU)
      refuse();
    if (I.id == M68K_INS_PACK || I.id == M68K_INS_UNPK)
      return packDigits();
    if (D.operands[0].mem.bitfield ||
        (D.op_count == 2 && D.operands[1].mem.bitfield))
      return bitField();
    const auto Bytes = static_cast<uint16_t>(D.op_size.cpu_size);
    if (I.id == M68K_INS_CAS)
      return compareSwap(Bytes);
    if (I.id == M68K_INS_ASL || I.id == M68K_INS_ASR || I.id == M68K_INS_LSL ||
        I.id == M68K_INS_LSR || I.id == M68K_INS_ROL || I.id == M68K_INS_ROR ||
        I.id == M68K_INS_ROXL || I.id == M68K_INS_ROXR)
      return shift(Bytes);
    if (D.op_count == 2)
      binary(Bytes);
    else if (D.op_count == 1)
      unary(Bytes);
    else
      refuse();
  }
};

} // namespace

void lift(const cs_insn &I, std::vector<LowOp> &Ops,
          LowInstructionUndefinedEffects *Undefined, Core CPU,
          llvm::ArrayRef<RelocatedScalarOperand> Scalars) {
  if (!I.detail || I.id == M68K_INS_INVALID)
    throw UnliftedInstruction(I.address, I.mnemonic, I.op_str);
  State S(I, Ops, CPU);
  if (!Scalars.empty() && absolutePush(I))
    for (const auto &Field : Scalars)
      if (Field.Semantics == RelocatedScalarOperand::Kind::M68KAbsolutePush &&
          Field.FieldVA == I.address + Word && Field.Width == I.size - Word &&
          Field.EncodedValue == I.detail->m68k.operands[0].mem.address)
        S.PushesNumber = true;
  llvm::scope_exit Rollback([&] { Ops.resize(S.OpsStart); });
  std::optional<LowInstructionUndefinedEffects> Draft;
  if (Undefined)
    S.Undefined = &Draft.emplace();
  S.run();
  if (Undefined) {
    Draft->OpCount = Ops.size() - S.OpsStart;
    if (S.Audited) {
      Draft->Coverage = LowUndefinedCoverage::Complete;
      Draft->OperationDigest = lowUndefinedOperationDigest(
          llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart));
    } else {
      Draft->Diagnostic =
          "instruction form has no complete undefined-output audit";
    }
    *Undefined = std::move(*Draft);
  }
  Rollback.release();
}

} // namespace neverd::m68k
