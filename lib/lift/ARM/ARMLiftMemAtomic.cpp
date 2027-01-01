//===- ARMLiftMemAtomic.cpp - ARM32 exclusive and ordered access lifter ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Load/store exclusive (LDREX*, STREX*), acquire/release (LDA*,
/// STL*), the SWP pair and the unprivileged LDRT/STRT accesses.
///
//===----------------------------------------------------------------------===//

#include "ARMLiftDetail.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/ARM/ARMExclusive.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/ARM/ARMLifter.h"

#include "llvm/Support/Debug.h"

#include <cstdint>
#include <cstring>
#include <optional>

#define DEBUG_TYPE "neverd-lift-arm"

namespace neverd {

namespace {

std::optional<Intrinsic> exclusiveInstruction(unsigned Opcode) {
  switch (Opcode) {
#define NEVERD_ARM_EXCLUSIVE(Opcode, Id, ...)                                  \
  case ARM_INS_##Opcode:                                                       \
    return Intrinsic::Id;
#include "neverd/ir/intrinsics/ARM/ARMExclusive.def"
  default:
    return std::nullopt;
  }
}

// An ordinary load can take a different exception at an unaligned address.
// STREX can fail even when the memory word still has its old value. Keep
// the monitor, the access width and the status that controls a retry.
bool liftExclusive(ARMLifter &L, ARMLifter::LiftState &S, const cs_insn *Insn,
                   const cs_arm &ARM, Intrinsic Id) {
  const auto Access = *armExclusiveAccess(Id);
  const unsigned Address = Access.Store ? 2 : 1;
  if (Insn->size != 4 || ARM.op_count != Address + 1 ||
      !isTransferRegister(ARM.operands[0]) || Insn->detail->writeback)
    return false;
  const auto &Mem = ARM.operands[Address];
  if (Mem.type != ARM_OP_MEM || Mem.mem.index != ARM_REG_INVALID ||
      (Mem.mem.base != ARM_REG_SP && Mem.mem.base != ARM_REG_LR &&
       (Mem.mem.base < ARM_REG_R0 || Mem.mem.base > ARM_REG_R12)))
    return false;
  // Only T32 LDREX / STREX have an offset, an unsigned imm8 in words.
  if (Mem.mem.disp &&
      (L.sourceMode() != InstructionMode::Thumb ||
       (Id != Intrinsic::ArmLdrex && Id != Intrinsic::ArmStrex) ||
       Mem.mem.disp < 0 || Mem.mem.disp % 4 || Mem.mem.disp / 4 > UINT8_MAX))
    return false;
  if (Access.Store && (!isTransferRegister(ARM.operands[1]) ||
                       ARM.operands[0].reg == ARM.operands[1].reg ||
                       ARM.operands[0].reg == Mem.mem.base))
    return false;
  const NdVar Result = L.operandWrite(ARM.operands[0]);
  const NdVar EA = L.operandEffAddr(S, Mem);
  const NdVar Size = NdVar::cst(Access.Bytes, 2);
  if (Access.Store) {
    NdVar Value = L.operandRead(S, ARM.operands[1]);
    if (Access.Bytes < Value.Size) {
      const auto Narrow = S.makeTemp(Access.Bytes);
      S.emit(NdOp::SUBBYTES, Narrow, {Value, NdVar::cst(0, 4)});
      Value = Narrow;
    }
    S.emitIntrinsic(Id, Result, {Value, EA, Size}, Access.Ordering);
  } else {
    const auto Value = S.makeTemp(Access.Bytes);
    S.emitIntrinsic(Id, Value, {EA, Size}, Access.Ordering);
    S.emit(Access.Bytes < Result.Size ? NdOp::INT_ZEXT : NdOp::COPY, Result,
           {Value});
  }
  return true;
}

} // namespace

bool liftMemAtomic(ARMLifter &L, ARMLifter::LiftState &S, const cs_insn *Insn,
                   const cs_arm &ARM) {
  if (const auto Id = exclusiveInstruction(Insn->id)) {
    if (liftExclusive(L, S, Insn, ARM, *Id))
      return true;
    S.Ops.resize(S.OpsStart);
    throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
  }
  switch (Insn->id) {
  // ========================================================================
  // Load exclusive / store exclusive / acquire / release
  // ========================================================================
  case ARM_INS_LDA:
  case ARM_INS_LDAB:
  case ARM_INS_LDAH: {
    if (ARM.op_count < 2)
      break;
    NdVar Dst = L.operandWrite(ARM.operands[0]);
    NdVar EA = (ARM.operands[1].type == ARM_OP_MEM)
                   ? L.operandEffAddr(S, ARM.operands[1])
                   : L.operandRead(S, ARM.operands[1]);
    const uint16_t LoadSz = Insn->id == ARM_INS_LDAB   ? 1
                            : Insn->id == ARM_INS_LDAH ? 2
                                                       : 4;
    if (LoadSz < 4) {
      NdVar Val = S.makeTemp(LoadSz);
      S.emit(NdOp::LOAD, Val, {EA});
      S.emit(NdOp::INT_ZEXT, Dst, {Val});
    } else {
      S.emit(NdOp::LOAD, Dst, {EA});
    }
    break;
  }
  case ARM_INS_LDREXD:
  case ARM_INS_LDAEXD: {
    if (ARM.op_count < 3)
      break;
    NdVar Dst1 = L.operandWrite(ARM.operands[0]);
    NdVar Dst2 = L.operandWrite(ARM.operands[1]);
    NdVar EA = (ARM.operands[2].type == ARM_OP_MEM)
                   ? L.operandEffAddr(S, ARM.operands[2])
                   : L.operandRead(S, ARM.operands[2]);
    NdVar EA2 = S.makeTemp(4);
    S.emit(NdOp::INT_ADD, EA2, {EA, NdVar::cst(4, 4)});
    NdVar V1 = S.makeTemp(4);
    NdVar V2 = S.makeTemp(4);
    S.emit(NdOp::LOAD, V1, {EA});
    S.emit(NdOp::LOAD, V2, {EA2});
    S.emit(NdOp::COPY, Dst1, {V1});
    S.emit(NdOp::COPY, Dst2, {V2});
    break;
  }
  case ARM_INS_STREXD:
  case ARM_INS_STLEXD: {
    if (ARM.op_count < 4)
      break;
    NdVar Status = L.operandWrite(ARM.operands[0]);
    NdVar Src1 = L.operandRead(S, ARM.operands[1]);
    NdVar Src2 = L.operandRead(S, ARM.operands[2]);
    NdVar EA = (ARM.operands[3].type == ARM_OP_MEM)
                   ? L.operandEffAddr(S, ARM.operands[3])
                   : L.operandRead(S, ARM.operands[3]);
    S.emit(NdOp::STORE, {}, {EA, Src1});
    NdVar EA2 = S.makeTemp(4);
    S.emit(NdOp::INT_ADD, EA2, {EA, NdVar::cst(4, 4)});
    S.emit(NdOp::STORE, {}, {EA2, Src2});
    S.emit(NdOp::COPY, Status, {NdVar::cst(0, 4)});
    break;
  }
  case ARM_INS_STL:
  case ARM_INS_STLB:
  case ARM_INS_STLH: {
    if (ARM.op_count < 2)
      break;
    NdVar Src = L.operandRead(S, ARM.operands[0]);
    uint16_t StoreSz = 4;
    if (Insn->id == ARM_INS_STLB)
      StoreSz = 1;
    else if (Insn->id == ARM_INS_STLH)
      StoreSz = 2;
    if (StoreSz < 4) {
      NdVar Trunc = S.makeTemp(StoreSz);
      S.emit(NdOp::SUBBYTES, Trunc, {Src, NdVar::cst(0, 4)});
      Src = Trunc;
    }
    NdVar EA = (ARM.operands[1].type == ARM_OP_MEM)
                   ? L.operandEffAddr(S, ARM.operands[1])
                   : L.operandRead(S, ARM.operands[1]);
    S.emit(NdOp::STORE, {}, {EA, Src});
    break;
  }
  case ARM_INS_SWP:
  case ARM_INS_SWPB: {
    if (ARM.op_count < 3)
      break;
    NdVar Dst = L.operandWrite(ARM.operands[0]);
    NdVar Src = L.operandRead(S, ARM.operands[1]);
    NdVar EA = (ARM.operands[2].type == ARM_OP_MEM)
                   ? L.operandEffAddr(S, ARM.operands[2])
                   : L.operandRead(S, ARM.operands[2]);
    S.emit(NdOp::LOAD, Dst, {EA});
    S.emit(NdOp::STORE, {}, {EA, Src});
    break;
  }

  // Unprivileged load/store
  case ARM_INS_LDRT:
  case ARM_INS_LDRBT:
  case ARM_INS_LDRHT:
  case ARM_INS_LDRSBT:
  case ARM_INS_LDRSHT: {
    if (ARM.op_count < 2)
      break;
    NdVar Dst = L.operandWrite(ARM.operands[0]);
    NdVar EA = (ARM.operands[1].type == ARM_OP_MEM)
                   ? L.operandEffAddr(S, ARM.operands[1])
                   : L.operandRead(S, ARM.operands[1]);
    // Byte/halfword forms access 1/2 bytes; sign- or zero-extend into the
    // register.  The old code loaded the full register width (4 bytes).
    uint16_t LoadSz = 4;
    if (Insn->id == ARM_INS_LDRBT || Insn->id == ARM_INS_LDRSBT)
      LoadSz = 1;
    else if (Insn->id == ARM_INS_LDRHT || Insn->id == ARM_INS_LDRSHT)
      LoadSz = 2;
    bool SignExt = (Insn->id == ARM_INS_LDRSBT || Insn->id == ARM_INS_LDRSHT);
    if (LoadSz < 4) {
      NdVar Val = S.makeTemp(LoadSz);
      S.emit(NdOp::LOAD, Val, {EA});
      S.emit(SignExt ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Dst, {Val});
    } else {
      S.emit(NdOp::LOAD, Dst, {EA});
    }
    break;
  }
  case ARM_INS_STRT:
  case ARM_INS_STRBT:
  case ARM_INS_STRHT: {
    if (ARM.op_count < 2)
      break;
    NdVar Src = L.operandRead(S, ARM.operands[0]);
    uint16_t StoreSz = 4;
    if (Insn->id == ARM_INS_STRBT)
      StoreSz = 1;
    else if (Insn->id == ARM_INS_STRHT)
      StoreSz = 2;
    if (StoreSz < 4) {
      NdVar Trunc = S.makeTemp(StoreSz);
      S.emit(NdOp::SUBBYTES, Trunc, {Src, NdVar::cst(0, 4)});
      Src = Trunc;
    }
    NdVar EA = (ARM.operands[1].type == ARM_OP_MEM)
                   ? L.operandEffAddr(S, ARM.operands[1])
                   : L.operandRead(S, ARM.operands[1]);
    S.emit(NdOp::STORE, {}, {EA, Src});
    break;
  }

  default:
    return false;
  }
  return true;
}

} // namespace neverd
