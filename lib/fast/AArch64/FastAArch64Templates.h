//===- FastAArch64Templates.h - Repeated scalar lifts -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_AARCH64_FASTAARCH64TEMPLATES_H
#define NEVERD_LIB_FAST_AARCH64_FASTAARCH64TEMPLATES_H

#include "../FastTemplates.h"

#include "neverd/decode/Decoder.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"

namespace neverd::fast {

/// Reuse complete scalar, PC-relative address and direct transfer lifts in an
/// arm64 kernel reading. Address fields and transfer decisions stay with the
/// individual walk. A budgeted foreground request uses its own decoder.
class AArch64Templates : public LiftTemplates {
  enum ControlSlot : unsigned {
    Return,
    Call,
    Jump,
    Conditional,
    Compare = Conditional + 16,
    // Compare variants select W/X, zero/nonzero and Rt.
    BitTest = Compare + 2 * 2 * 32,
    // A bit test selects the bit (including the W/X choice), sense and Rt.
    Address = BitTest + 64 * 2 * 32,
    // ADR and ADRP select a destination and use different address units.
    ControlSlots = Address + 2 * 32
  };
  static_assert(ScalarLiftSlots + ControlSlots < UINT16_MAX);
  static_assert(limits::kMaxAArch64TemplateOps <= limits::kMaxTemplateOps);

  // Plain ADD/SUB have one scalar input that varies with imm12. Flag
  // writers take extra copies of the operands. Keep them on exact keys.
  static bool addSubImmediate(uint32_t Word) {
    return (Word & 0x3f800000u) == 0x11000000u;
  }

  // MOVZ Wd, #imm16 writes one four-byte constant, even for zero.
  // Keep shifted, inverted, merging and X-register forms distinct.
  static bool moveImmediate(uint32_t Word) {
    return (Word & 0xffe00000u) == 0x52800000u;
  }

  // A nonzero imm12 changes a single operand of an addition. Keep the
  // zero aliases, operation, width, shift and registers distinct.
  static uint32_t scalarKey(uint32_t Word, int64_t &Delta) {
    if (moveImmediate(Word)) {
      constexpr uint32_t Mask = 0xffffu << 5;
      Delta = (Word & Mask) >> 5;
      return Word & ~Mask;
    }
    Delta = 0;
    constexpr uint32_t Units = 0xfffu << 10;
    if (!(Word & Units))
      return Word;
    unsigned Shift;
    if (aarch64::isUnsignedOffsetMemory(Word) && !(Word & (1u << 23)))
      Shift = Word >> 30;
    else if (addSubImmediate(Word))
      Shift = Word & (1u << 22) ? 12 : 0;
    else
      return Word;
    Delta = ((Word & Units) >> 10) << Shift;
    return (Word & ~Units) | (1u << 10);
  }

  // A write to Wd can also extend the same value into Xd.
  static bool singleWrite(llvm::ArrayRef<WalkOp> Ops) {
    return Ops.size() == 1 ||
           (Ops.size() == 2 && Ops.front().Output.Size == 4 &&
            Ops[1].Opcode == NdOp::INT_ZEXT && Ops[1].NumInputs == 1 &&
            Ops[1].Inputs[0] == Ops.front().Output);
  }

  static VariableField
  arithmeticField(uint32_t Word, llvm::ArrayRef<WalkOp> Ops, int64_t Delta) {
    const unsigned Size = (Word >> 31) ? 8 : 4;
    const auto &Op = Ops.front();
    // The immediate, even for an X register, fits a four-byte
    // scalar after either shift. Preserve the lifted operand width.
    const auto Kind = Word & (1u << 30) ? NdOp::INT_SUB : NdOp::INT_ADD;
    if (Op.Opcode != Kind || !Op.Output.isReg() || Op.Output.Size != Size ||
        Op.NumInputs != 2 || !Op.Inputs[0].isReg() ||
        Op.Inputs[1] != NdVar::scalar(Delta, 4) || !singleWrite(Ops))
      return {};
    return {4, 0};
  }

  // Only bind a scalar added to the base temporary immediately before
  // the load or store. This excludes register offsets and address values.
  static VariableField memoryField(llvm::ArrayRef<WalkOp> Ops, int64_t Delta) {
    for (size_t I = 1; I + 1 < Ops.size(); ++I) {
      const auto &Add = Ops[I];
      if (Add.Opcode != NdOp::INT_ADD)
        continue;
      const auto &Base = Ops[I - 1];
      const auto &Access = Ops[I + 1];
      if (Base.Opcode == NdOp::COPY && Base.NumInputs == 1 &&
          Base.Inputs[0].isReg() && Base.Output == Add.Output &&
          Add.Output.isTemp() && Add.Output.Size == 8 && Add.NumInputs == 2 &&
          Add.Inputs[0] == Add.Output &&
          Add.Inputs[1] == NdVar::scalar(Delta, 8) &&
          (Access.Opcode == NdOp::LOAD || Access.Opcode == NdOp::STORE) &&
          Access.NumInputs && Access.Inputs[0] == Add.Output)
        return {4, static_cast<uint8_t>(I)};
      break;
    }
    return {};
  }

public:
  void enable(const BinaryImage &Image, const size_t *Budget, Table &Shared) {
    if (Image.Arch == Arch::AArch64 && Image.AArch64LinuxKernel && !Budget &&
        !Image.IsRelocatable)
      open(Image.Arch, false, ControlSlots, &Shared);
  }

  // The key retains every bit except the displacement. Leave BC.cond,
  // AL/NV, indirect transfers and noncanonical returns to the decoder.
  Control control(uint32_t Word, va_t At) const {
    auto *Slots = Cache->Controls;
    if (!aarch64::isBranchOrSystem(Word)) {
      if ((Word & 31) != 31)
        if (auto Target = aarch64::decodePCRelativeAddress(Word, At))
          return {Slots + Address + (Word >> 31) * 32 + (Word & 31), *Target,
                  4};
      return {};
    }
    if (Word == 0xd65f03c0)
      return {Slots + Return, InvalidVA, 4};
    if (branch::A64BranchOrLink.matches(Word)) {
      const auto Target = branch::a64BranchTarget(Word, At);
      if (!Target)
        return {};
      const unsigned Slot = branch::A64BranchLink.matches(Word) ? Call : Jump;
      return {Slots + Slot, *Target, 4};
    }
    const auto Delta = branch::a64ConditionalBranchDisplacement(Word);
    if (!Delta)
      return {};
    const va_t Target = At + static_cast<va_t>(*Delta);
    if ((*Delta < 0 && Target > At) || (*Delta > 0 && Target < At))
      return {};
    unsigned Slot;
    if (branch::A64ConditionalBranch.matches(Word)) {
      if ((Word & 31) >= 14)
        return {};
      Slot = Conditional + (Word & 15);
    } else {
      const unsigned Variant =
          ((Word >> 31) << 6) | (((Word >> 24) & 1) << 5) | (Word & 31);
      Slot = branch::A64CompareBranch.matches(Word)
                 ? Compare + Variant
                 : BitTest + (((Word >> 19) & 31) << 7) + Variant;
    }
    return {Slots + Slot, Target, 4};
  }

  void rememberControl(Control C, const DecodedInsn &DI,
                       llvm::ArrayRef<WalkOp> Lifted, uint64_t Writes) const {
    if (DI.Size != 4 || !DI.Raw || DI.Raw->illegal || DI.AArch64Prefix ||
        Lifted.empty() || Lifted.size() > limits::kMaxAArch64TemplateOps)
      return;
    const auto Slot = C.Slot - Cache->Controls;
    const auto &Last = Lifted.back();
    const bool Link = Slot == Call;
    if (Slot >= Address) {
      const auto Index = static_cast<unsigned>(Slot - Address);
      const bool Page = Index >= 32;
      const auto Value = Page ? NdVar::addressFragment(C.Target, 8)
                              : NdVar::address(C.Target, 8);
      if (DI.Id != (Page ? AARCH64_INS_ADRP : AARCH64_INS_ADR) ||
          Lifted.size() != 1 || Last.Opcode != NdOp::COPY ||
          Last.Output != NdVar::reg(a64reg::X0 + 8 * (Index & 31), 8) ||
          Last.NumInputs != 1 || Last.Inputs[0] != Value)
        return;
    } else if (Slot == Return) {
      if (Lifted.size() != 1 || Last.Opcode != NdOp::RETURN)
        return;
    } else {
      const auto Expected = Link           ? NdOp::CALL
                            : Slot == Jump ? NdOp::BRANCH
                                           : NdOp::COND_BR;
      if (Last.Opcode != Expected || !Last.NumInputs ||
          Last.Inputs[0] != NdVar::cst(C.Target, 8))
        return;
      // BL also writes the link. Check it separately, even when the
      // first call targets its next PC.
      if (Link) {
        const auto &LR = Lifted.front();
        if (Lifted.size() != 2 || LR.Opcode != NdOp::COPY ||
            LR.Output != NdVar::reg(a64reg::X30, 8) || LR.NumInputs != 1 ||
            LR.Inputs[0] != NdVar::cst(DI.Addr + 4, 8))
          return;
      }
    }
    for (const auto &Op : Lifted)
      if (Op.InDelaySlot || Op.Elements || Op.Inputs.More ||
          (&Op != &Last && !Link && !Op.Output.isTemp()))
        return;
    C.publish(*this, Lifted, Writes, Link);
  }

  const Entry *lookup(uint32_t Word, int64_t &Delta, Entry *&Vacant) const {
    const auto Key = scalarKey(Word, Delta);
    return probe(Key * 0x9e3779b9u, Vacant,
                 [Key](const Entry &Slot) { return Slot.Bytes == Key; });
  }

  void remember(Entry &Slot, uint32_t Word, const DecodedInsn &DI,
                llvm::ArrayRef<WalkOp> Ops, uint64_t Writes) const {
    // Only publish after a complete decode and lift. No instruction
    // here reads the PC, a following instruction or a literal pool.
    if (DI.Size != 4 || !DI.Raw || DI.Raw->illegal || DI.AArch64Prefix ||
        Ops.empty() || Ops.size() > limits::kMaxAArch64TemplateOps ||
        aarch64::isLiteralMemory(Word))
      return;
    switch (DI.Id) {
    case AARCH64_INS_HINT: {
      // Only NOP and BTI c, j and jc with a no-op lift. The two
      // selector bits distinguish the permitted BTI forms.
      constexpr uint32_t Kind = 3u << 6;
      const bool BTI = (Word | Kind) == aarch64::kBTI_JC && (Word & Kind);
      if ((Word != aarch64::kNop && !BTI) || Ops.size() != 1 ||
          Ops.front().Opcode != NdOp::NOP)
        return;
      break;
    }
    case AARCH64_INS_CSEL:
    case AARCH64_INS_CSINC:
    case AARCH64_INS_CSINV:
    case AARCH64_INS_CSNEG:
    case AARCH64_INS_LDRSB:
    case AARCH64_INS_LDRSH:
    case AARCH64_INS_LDURB:
    case AARCH64_INS_LDURH:
    case AARCH64_INS_LDURSB:
    case AARCH64_INS_LDURSH:
    case AARCH64_INS_LDURSW:
    case AARCH64_INS_STURB:
    case AARCH64_INS_STURH:
    case AARCH64_INS_LDP:
    case AARCH64_INS_STP:
    case AARCH64_INS_LDR:
    case AARCH64_INS_LDRB:
    case AARCH64_INS_LDRH:
    case AARCH64_INS_LDRSW:
    case AARCH64_INS_LDUR:
    case AARCH64_INS_STR:
    case AARCH64_INS_STRB:
    case AARCH64_INS_STRH:
    case AARCH64_INS_STUR:
    case AARCH64_INS_MOV:
    case AARCH64_INS_MOVZ:
    case AARCH64_INS_MOVN:
    case AARCH64_INS_MOVK:
    case AARCH64_INS_ADD:
    case AARCH64_INS_ADDS:
    case AARCH64_INS_SUB:
    case AARCH64_INS_SUBS:
    case AARCH64_INS_AND:
    case AARCH64_INS_ANDS:
    case AARCH64_INS_ORR:
    case AARCH64_INS_EOR:
    case AARCH64_INS_UBFM:
    case AARCH64_INS_SBFM:
      break;
    default:
      return;
    }
    size_t Extra = 0;
    for (const WalkOp &Op : Ops) {
      if (Op.InDelaySlot || Op.Elements || Op.Output.Size > 8)
        return;
      // SELECT's false operand belongs to the publishing walk. Copy
      // it into the same arena as the immutable operations.
      if (Op.Inputs.More) {
        if (Op.Opcode != NdOp::SELECT || Op.NumInputs != 3)
          return;
        Extra += Op.NumInputs - WalkOp::Operands::Inline;
      }
    }
    int64_t Delta;
    const auto Key = scalarKey(Word, Delta);
    VariableField Field;
    if (moveImmediate(Word)) {
      const auto &Op = Ops.front();
      if (Op.Opcode != NdOp::COPY || !Op.Output.isReg() ||
          Op.Output.Size != 4 || Op.NumInputs != 1 ||
          Op.Inputs[0] != NdVar::cst(Delta, 4) || !singleWrite(Ops))
        return;
      Field.Bytes = 4;
      Field.Immediate = true;
    } else if (Delta) {
      Field = addSubImmediate(Word) ? arithmeticField(Word, Ops, Delta)
                                    : memoryField(Ops, Delta);
      if (!Field.Bytes)
        return;
    }
    if (!claim(Slot, Key))
      return;
    Slot.Bytes = Key;
    Slot.Size = 4;
    Slot.Writes = Cache->placeOf(Writes);
    auto Copy = copy(Slot, Ops, Extra);
    if (Field.Bytes) {
      Slot.Field = Field;
      Copy[Field.Operation].Bind = Field.Immediate
                                       ? WalkOp::Binding::Immediate32
                                       : WalkOp::Binding::Displacement;
    }
    Slot.Status.store(Entry::Ready, std::memory_order_release);
  }
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_AARCH64_FASTAARCH64TEMPLATES_H
