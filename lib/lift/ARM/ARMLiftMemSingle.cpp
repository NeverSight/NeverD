//===- ARMLiftMemSingle.cpp - ARM32 single-register load/store lifter ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// LDR/LDRB/LDRH/LDRSB/LDRSH and STR/STRB/STRH (including the
/// single-register push/pop aliases) plus the LDRD/STRD pair.
///
//===----------------------------------------------------------------------===//

#include "ARMLiftDetail.h"

#include "neverd/ir/intrinsics/ARM/ARM7Memory.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/ARM/ARMLifter.h"

#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"

#include <cstring>
#include <optional>

#define DEBUG_TYPE "neverd-lift-arm"

namespace neverd {

namespace {

// ARM7TDMI, GBATEK "Mis-aligned" transfers. Writeback uses the effective
// address. Only the memory transaction rounds down, before any rotation.
bool needsAlignment(const ARMLifter &L, const cs_arm_op &Mem, unsigned Size) {
  if (!L.usesARM7DataAccesses() || Size == 1)
    return false;
  // The literal PC is word aligned. An index scaled by the access
  // width preserves that alignment, including LDRLS pc,[pc,Rn,LSL #2].
  if (Mem.mem.base != ARM_REG_PC ||
      (static_cast<uint32_t>(Mem.mem.disp) & (Size - 1)))
    return true;
  return Mem.mem.index != ARM_REG_INVALID &&
         (Mem.shift.type != ARM_SFT_LSL ||
          Mem.shift.value < llvm::Log2_32(Size));
}

NdVar alignedAddress(ARMLifter::LiftState &S, NdVar Address, unsigned Size) {
  const NdVar Aligned = S.makeTemp(4);
  S.emit(NdOp::INT_AND, Aligned, {Address, NdVar::cst(~(Size - 1), 4)});
  return Aligned;
}

// A halfword is zero-extended before rotating the full 32-bit register.
void loadRotated(ARMLifter &L, ARMLifter::LiftState &S, const cs_insn *Insn,
                 NdVar Dst, NdVar Address, NdVar Val) {
  const auto Literal = armLiteralRead(*Insn, L.sourceMode());
  std::optional<ARM7RotatedLoad> Fixed;
  if (Literal && !Insn->detail->writeback)
    Fixed = arm7RotatedLoad(Literal->first, Val.Size);
  const NdVar BusAddress = Fixed ? NdVar::address(Fixed->Address, 4)
                                 : alignedAddress(S, Address, Val.Size);
  S.emit(NdOp::LOAD, Val, {BusAddress});
  NdVar Word = Val;
  if (Val.Size < 4) {
    Word = S.makeTemp(4);
    S.emit(NdOp::INT_ZEXT, Word, {Val});
  }
  if (Fixed) {
    S.emit(NdOp::COPY, Dst,
           {L.emitImmShift(S, Word, ARM_SFT_ROR, Fixed->Rotate)});
    return;
  }
  const NdVar Bytes = S.makeTemp(4);
  const NdVar Shift = S.makeTemp(4);
  const NdVar Opposite = S.makeTemp(4);
  const NdVar Left = S.makeTemp(4);
  const NdVar Low = S.makeTemp(4);
  const NdVar High = S.makeTemp(4);
  S.emit(NdOp::INT_AND, Bytes, {Address, NdVar::cst(Val.Size - 1, 4)});
  S.emit(NdOp::INT_LEFT, Shift, {Bytes, NdVar::cst(3, 4)});
  S.emit(NdOp::INT_SUB, Opposite, {NdVar::cst(0, 4), Shift});
  S.emit(NdOp::INT_AND, Left, {Opposite, NdVar::cst(31, 4)});
  S.emit(NdOp::INT_RIGHT, Low, {Word, Shift});
  S.emit(NdOp::INT_LEFT, High, {Word, Left});
  S.emit(NdOp::INT_OR, Dst, {Low, High});
}

} // namespace

bool liftMemSingle(ARMLifter &L, ARMLifter::LiftState &S, const cs_insn *Insn,
                   const cs_arm &ARM) {
  auto Load = [&](uint16_t LoadSz, bool SignExt) {
    // capstone aliases a single-register `pop {Rt}` (= `ldr Rt, [sp], #4`) to
    // ARM_INS_LDR with mnemonic "pop" and ONLY the Rt operand (the [sp] base is
    // implicit, mirroring the multi-register `pop` -> LDM alias).  Without this
    // it falls through the op_count<2 guard below and the load is dropped (the
    // value silently stays whatever Rt already held).
    if (ARM.op_count == 1 && isAliasMnemonic(Insn, "pop")) {
      NdVar Dst = L.operandWrite(ARM.operands[0]);
      NdVar Sp = NdVar::reg(armreg::SP, 4);
      S.emit(NdOp::LOAD, Dst, {Sp});
      S.emit(NdOp::INT_ADD, Sp, {Sp, NdVar::cst(4, 4)});
      return;
    }
    if (ARM.op_count < 2)
      return;
    NdVar Dst = L.operandWrite(ARM.operands[0]);

    if (ARM.operands[1].type == ARM_OP_MEM) {
      auto &MemOp = ARM.operands[1];
      NdVar EA = L.emitSingleMemAddr(S, Insn, ARM, MemOp);

      // LDRSH changes the width of the access itself. Two speculative
      // reads, or a halfword read followed by a select, can touch a device
      // the instruction did not read.
      if (SignExt && LoadSz == 2 && needsAlignment(L, MemOp, LoadSz)) {
        S.emitIntrinsic(Intrinsic::Arm7Ldrsh, Dst, {EA});
        return;
      }
      NdVar Val = S.makeTemp(LoadSz);
      if (!SignExt && needsAlignment(L, MemOp, LoadSz)) {
        loadRotated(L, S, Insn, Dst, EA, Val);
        return;
      }
      S.emit(NdOp::LOAD, Val, {EA});

      if (SignExt && LoadSz < 4)
        S.emit(NdOp::INT_SEXT, Dst, {Val});
      else if (LoadSz < 4)
        S.emit(NdOp::INT_ZEXT, Dst, {Val});
      else
        S.emit(NdOp::COPY, Dst, {Val});
    } else {
      NdVar Val = L.operandRead(S, ARM.operands[1]);
      S.emit(NdOp::COPY, Dst, {Val});
    }
  };
  auto Store = [&](uint16_t StoreSz) {
    // capstone aliases a single-register `push {Rt}` (= `str Rt, [sp, #-4]!`)
    // to ARM_INS_STR with mnemonic "push" and ONLY the Rt operand (the [sp]
    // base is implicit, mirroring the multi-register `push` -> STM alias).
    if (ARM.op_count == 1 && isAliasMnemonic(Insn, "push")) {
      NdVar Src = L.operandRead(S, ARM.operands[0]);
      NdVar Sp = NdVar::reg(armreg::SP, 4);
      S.emit(NdOp::INT_SUB, Sp, {Sp, NdVar::cst(4, 4)});
      S.emit(NdOp::STORE, {}, {Sp, Src});
      return;
    }
    if (ARM.op_count < 2)
      return;
    NdVar Src = L.operandRead(S, ARM.operands[0]);

    if (StoreSz < 4) {
      NdVar Trunc = S.makeTemp(StoreSz);
      S.emit(NdOp::SUBBYTES, Trunc, {Src, NdVar::cst(0, 4)});
      Src = Trunc;
    }

    if (ARM.operands[1].type == ARM_OP_MEM) {
      auto &MemOp = ARM.operands[1];
      NdVar EA = L.emitSingleMemAddr(S, Insn, ARM, MemOp);
      if (needsAlignment(L, MemOp, StoreSz))
        EA = alignedAddress(S, EA, StoreSz);
      S.emit(NdOp::STORE, {}, {EA, Src});
    }
  };

  switch (Insn->id) {
#define NEVERD_ARM_LOAD(Name, Bytes, Signed)                                   \
  case ARM_INS_##Name:                                                         \
    Load(Bytes, Signed);                                                       \
    break;
#define NEVERD_ARM_STORE(Name, Bytes)                                          \
  case ARM_INS_##Name:                                                         \
    Store(Bytes);                                                              \
    break;
#include "ARMIntegerForms.def"

  case ARM_INS_LDRD: {
    if (ARM.op_count < 3)
      break;
    NdVar Dst1 = L.operandWrite(ARM.operands[0]);
    NdVar Dst2 = L.operandWrite(ARM.operands[1]);
    if (ARM.operands[2].type == ARM_OP_MEM) {
      auto &MemOp = ARM.operands[2];
      // Build the access EA mirroring the single-register LDR path: base +
      // (optionally scaled/shifted/subtracted) index + signed displacement.
      // The old code summed only base + raw disp -> register-offset forms
      // dropped the index and `[Rn,#-imm]` added instead of subtracted.
      bool PostIdx = Insn->detail->writeback && ARM.post_index;
      NdVar EA = L.emitLdrdStrdEA(S, MemOp, PostIdx);

      NdVar EA2 = S.makeTemp(4);
      S.emit(NdOp::INT_ADD, EA2, {EA, NdVar::cst(4, 4)});
      NdVar V1 = S.makeTemp(4);
      NdVar V2 = S.makeTemp(4);
      S.emit(NdOp::LOAD, V1, {EA});
      S.emit(NdOp::LOAD, V2, {EA2});
      // Both words are read before either architectural destination is
      // updated.  In particular, LDRD may use a destination as its base.
      S.emit(NdOp::COPY, Dst1, {V1});
      S.emit(NdOp::COPY, Dst2, {V2});

      L.emitLdrdStrdWriteback(S, Insn, ARM, MemOp, EA);
    }
    break;
  }
  case ARM_INS_STRD: {
    if (ARM.op_count < 3)
      break;
    NdVar Src1 = L.operandRead(S, ARM.operands[0]);
    NdVar Src2 = L.operandRead(S, ARM.operands[1]);
    if (ARM.operands[2].type == ARM_OP_MEM) {
      auto &MemOp = ARM.operands[2];
      bool PostIdx = Insn->detail->writeback && ARM.post_index;
      NdVar EA = L.emitLdrdStrdEA(S, MemOp, PostIdx);

      S.emit(NdOp::STORE, {}, {EA, Src1});
      NdVar EA2 = S.makeTemp(4);
      S.emit(NdOp::INT_ADD, EA2, {EA, NdVar::cst(4, 4)});
      S.emit(NdOp::STORE, {}, {EA2, Src2});

      L.emitLdrdStrdWriteback(S, Insn, ARM, MemOp, EA);
    }
    break;
  }

  default:
    return false;
  }
  return true;
}

} // namespace neverd
