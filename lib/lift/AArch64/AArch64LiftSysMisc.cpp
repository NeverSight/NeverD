//===- AArch64LiftSysMisc.cpp - Memory tagging and system ops -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Memory-tagging load/store (STG/STZG/LDG/IRG/GMI/SUBP), the BC
/// branch, the misc integer ops UXTW/CTZ/AXFLAG/UDF, and the
/// system/debug/privileged group including TME, GCS and the
/// guarded-page GENTER/GEXIT.
///
//===----------------------------------------------------------------------===//

#include "AArch64LiftDetail.h"

#include "neverd/decode/AArch64/AArch64NativeDecode.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/AArch64/AArch64Lifter.h"

namespace neverd {

static bool liftTagMemory(AArch64Lifter &L, AArch64Lifter::LiftState &S,
                          const cs_insn *Insn, const cs_aarch64 &ARM64,
                          Intrinsic Id) {
  if (ARM64.op_count < 2 || ARM64.operands[0].type != AARCH64_OP_REG ||
      ARM64.operands[1].type != AARCH64_OP_MEM ||
      ARM64.operands[1].mem.base == AARCH64_REG_INVALID)
    return false;
  const auto &M = ARM64.operands[1];
  const auto RI = mapCapstoneReg(static_cast<aarch64_reg>(M.mem.base));
  const NdVar Base = NdVar::reg(RI.Offset, 8);
  NdVar EA = Base;
  if (!ARM64.post_index && M.mem.disp) {
    EA = S.makeTemp(8);
    S.emit(NdOp::INT_ADD, EA,
           {Base, NdVar::scalar(static_cast<uint64_t>(M.mem.disp), 8)});
  }

  const auto &Rt = ARM64.operands[0];
  // LDGM returns packed tags. Only LDG merges a single tag into Rt;
  // the decoder marks that destination read/write, not a base update.
  if (Id == Intrinsic::Ldgm || Id == Intrinsic::Ldg) {
    const NdVar Dst = L.operandWrite(Rt);
    if (Id == Intrinsic::Ldgm)
      S.emitIntrinsic(Id, Dst, {EA});
    else
      S.emitIntrinsic(Id, Dst, {L.operandRead(S, Rt), EA});
    return true;
  }

  // The tag comes from the old source even when it aliases the base.
  // Post-indexing applies the scaled displacement only after the access.
  S.emitVoidIntrinsic(Id, {L.operandRead(S, Rt), EA});
  if (!Insn->detail->writeback)
    return true;
  if (ARM64.post_index) {
    int64_t Delta = M.mem.disp;
    if (ARM64.op_count >= 3 && ARM64.operands[2].type == AARCH64_OP_IMM)
      Delta = ARM64.operands[2].imm;
    if (Delta)
      S.emit(NdOp::INT_ADD, Base,
             {Base, NdVar::scalar(static_cast<uint64_t>(Delta), 8)});
  } else {
    S.emit(NdOp::COPY, Base, {EA});
  }
  return true;
}

bool liftSysMisc(AArch64Lifter &L, AArch64Lifter::LiftState &S,
                 const cs_insn *Insn, const cs_aarch64 &ARM64) {
  switch (Insn->id) {
  // ========================================================================
  // Memory tagging (MTE, ARMv8.5)
  // ========================================================================
  case AARCH64_INS_STG:
    return liftTagMemory(L, S, Insn, ARM64, Intrinsic::Stg);
  case AARCH64_INS_STZG:
    return liftTagMemory(L, S, Insn, ARM64, Intrinsic::Stzg);
  case AARCH64_INS_ST2G:
    return liftTagMemory(L, S, Insn, ARM64, Intrinsic::St2g);
  case AARCH64_INS_STZ2G:
    return liftTagMemory(L, S, Insn, ARM64, Intrinsic::Stz2g);
  case AARCH64_INS_STGM:
    return liftTagMemory(L, S, Insn, ARM64, Intrinsic::Stgm);
  case AARCH64_INS_STZGM:
    return liftTagMemory(L, S, Insn, ARM64, Intrinsic::Stzgm);
  case AARCH64_INS_STGP: {
    if (ARM64.op_count < 3)
      break;
    NdVar Src1 = L.operandRead(S, ARM64.operands[0]);
    NdVar Src2 = L.operandRead(S, ARM64.operands[1]);
    NdVar EA = L.operandEffAddr(S, ARM64.operands[2]);
    S.emit(NdOp::STORE, {}, {EA, Src1});
    NdVar EA2 = S.makeTemp(8);
    S.emit(NdOp::INT_ADD, EA2, {EA, NdVar::cst(Src1.Size, 8)});
    S.emit(NdOp::STORE, {}, {EA2, Src2});
    break;
  }
  case AARCH64_INS_LDG:
    return liftTagMemory(L, S, Insn, ARM64, Intrinsic::Ldg);
  case AARCH64_INS_LDGM:
    return liftTagMemory(L, S, Insn, ARM64, Intrinsic::Ldgm);
  case AARCH64_INS_IRG: {
    if ((ARM64.op_count != 2 && ARM64.op_count != 3) ||
        ARM64.operands[0].type != AARCH64_OP_REG ||
        ARM64.operands[1].type != AARCH64_OP_REG ||
        (ARM64.op_count == 3 && ARM64.operands[2].type != AARCH64_OP_REG))
      return false;
    const NdVar Dst = L.operandWrite(ARM64.operands[0]);
    const NdVar Address = L.operandRead(S, ARM64.operands[1]);
    const NdVar Exclude = ARM64.op_count == 3
                              ? L.operandRead(S, ARM64.operands[2])
                              : NdVar::cst(0, 8); // omitted Xm is XZR
    S.emitIntrinsic(Intrinsic::Irg, Dst, {Address, Exclude});
    break;
  }
  case AARCH64_INS_GMI: {
    if (ARM64.op_count < 2)
      break;
    NdVar Dst = L.operandWrite(ARM64.operands[0]);
    NdVar Src = L.operandRead(S, ARM64.operands[1]);
    S.emit(NdOp::COPY, Dst, {Src});
    break;
  }
  case AARCH64_INS_SUBP:
  case AARCH64_INS_SUBPS: {
    if (ARM64.op_count < 3)
      break;
    NdVar Dst = L.operandWrite(ARM64.operands[0]);
    NdVar A = L.operandRead(S, ARM64.operands[1]);
    NdVar B = L.operandRead(S, ARM64.operands[2]);
    S.emit(NdOp::INT_SUB, Dst, {A, B});
    if (Insn->id == AARCH64_INS_SUBPS) {
      S.emit(NdOp::INT_EQUAL, NdVar::reg(a64reg::ZFLAG, 1),
             {Dst, NdVar::cst(0, Dst.Size)});
      S.emit(NdOp::INT_SLESS, NdVar::reg(a64reg::NFLAG, 1),
             {Dst, NdVar::cst(0, Dst.Size)});
    }
    break;
  }

  // ========================================================================
  // Branch: BC (conditional branch with hint)
  // ========================================================================
  case AARCH64_INS_BC: {
    if (ARM64.op_count < 1)
      break;
    NdVar Cond = L.buildCondCode(ARM64.cc, S);
    NdVar Target = NdVar::cst(static_cast<uint64_t>(ARM64.operands[0].imm), 8);
    S.emit(NdOp::COND_BR, {}, {Target, Cond});
    break;
  }

  // ========================================================================
  // Misc integer: UXTW, CTZ, AXFLAG, UDF
  // ========================================================================
  case AARCH64_INS_UXTW: {
    if (ARM64.op_count < 2)
      break;
    NdVar Dst = L.operandWrite(ARM64.operands[0]);
    NdVar Src = L.operandRead(S, ARM64.operands[1]);
    S.emit(NdOp::INT_ZEXT, Dst, {Src});
    break;
  }
  case AARCH64_INS_CTZ: {
    if (ARM64.op_count < 2)
      break;
    NdVar Dst = L.operandWrite(ARM64.operands[0]);
    NdVar Src = L.operandRead(S, ARM64.operands[1]);
    // CTZ counts TRAILING zeros; the old code emitted LZCOUNT (leading).
    // ctz(x) = popcount(~x & (x-1))  (mirrors the x86 TZCNT lowering).
    NdVar NotX = S.makeTemp(Src.Size);
    S.emit(NdOp::INT_NOT, NotX, {Src});
    NdVar XM1 = S.makeTemp(Src.Size);
    S.emit(NdOp::INT_SUB, XM1, {Src, NdVar::cst(1, Src.Size)});
    NdVar Iso = S.makeTemp(Src.Size);
    S.emit(NdOp::INT_AND, Iso, {NotX, XM1});
    S.emit(NdOp::POPCOUNT, Dst, {Iso});
    break;
  }
  case AARCH64_INS_AXFLAG: {
    // FEAT_FlagM2: convert NZCV from the Arm encoding to the "alternative"
    // (JavaScript) FP-compare encoding.  Depends on Z, V, C (per the ARM ARM /
    // QEMU `gen_axflag`):
    //   N = 0;  Z = Z OR V;  C = C AND NOT V;  V = 0.
    // Was a bare opaque `A64_Axflag` intrinsic that left NeverD's modelled
    // flags untouched, so the conversion was lost.
    NdVar OldZ = S.makeTemp(1);
    S.emit(NdOp::COPY, OldZ, {NdVar::reg(a64reg::ZFLAG, 1)});
    NdVar OldV = S.makeTemp(1);
    S.emit(NdOp::COPY, OldV, {NdVar::reg(a64reg::VFLAG, 1)});
    NdVar OldC = S.makeTemp(1);
    S.emit(NdOp::COPY, OldC, {NdVar::reg(a64reg::CFLAG, 1)});
    NdVar NotV = S.makeTemp(1);
    S.emit(NdOp::BOOL_NOT, NotV, {OldV});
    S.emit(NdOp::COPY, NdVar::reg(a64reg::NFLAG, 1), {NdVar::cst(0, 1)});
    S.emit(NdOp::BOOL_OR, NdVar::reg(a64reg::ZFLAG, 1), {OldZ, OldV});
    S.emit(NdOp::BOOL_AND, NdVar::reg(a64reg::CFLAG, 1), {OldC, NotV});
    S.emit(NdOp::COPY, NdVar::reg(a64reg::VFLAG, 1), {NdVar::cst(0, 1)});
    break;
  }
  case AARCH64_INS_UDF:
    // An undefined-instruction exception, with the code the C writers print.
    if (const std::optional<uint64_t> Code = exceptionCode(ARM64))
      S.emitIntrinsic(Intrinsic::Udf_A64, NdVar::reg(a64reg::X0, 8),
                      {NdVar::cst(*Code, 2)});
    else
      S.emitIntrinsic(Intrinsic::Udf_A64);
    break;

  // ========================================================================
  // System / debug / privileged
  // ========================================================================
  // None of these writes X0. The system field distinguishes BRB IALL from
  // BRB INJ, and TRCIT reads the value to be traced from its register.
  case AARCH64_INS_SB:
    S.emitVoidIntrinsic(Intrinsic::A64_Sb,
                        {NdVar::scalar(systemInstructionField(Insn), 2)});
    break;
  case AARCH64_INS_TSB:
    S.emitVoidIntrinsic(Intrinsic::A64_Tsb,
                        {NdVar::scalar(systemInstructionField(Insn), 2)});
    break;
  case AARCH64_INS_BRB:
    S.emitVoidIntrinsic(Intrinsic::A64_Brb,
                        {NdVar::scalar(systemInstructionField(Insn), 2)});
    break;
  case AARCH64_INS_TRCIT:
    if (ARM64.op_count != 1 || ARM64.operands[0].type != AARCH64_OP_REG)
      return false;
    S.emitVoidIntrinsic(Intrinsic::A64_Trcit,
                        {NdVar::scalar(systemInstructionField(Insn), 2),
                         L.operandRead(S, ARM64.operands[0])});
    break;
  case AARCH64_INS_DCPS1:
  case AARCH64_INS_DCPS2:
  case AARCH64_INS_DCPS3:
  case AARCH64_INS_DRPS:
  case AARCH64_INS_SDSB:
    // Debug state transitions and SDSB cannot be represented as BRB.
    return false;
  case AARCH64_INS_WFET:
  case AARCH64_INS_WFIT:
    // WFxT reads its absolute timeout from Xt (31 is XZR), without writing X0.
    if (ARM64.op_count != 1 || ARM64.operands[0].type != AARCH64_OP_REG ||
        ARM64.operands[0].reg != a64native::gpr(Insn->bytes[0] & 31u, true))
      return false;
    S.emitVoidIntrinsic(Insn->id == AARCH64_INS_WFIT ? Intrinsic::A64_Wfit
                                                     : Intrinsic::A64_Wfet,
                        {NdVar::scalar(systemInstructionField(Insn), 2),
                         L.operandRead(S, ARM64.operands[0])});
    break;
  case AARCH64_INS_SYSL: {
    // A SYS operation that reads a result into its register.
    if (ARM64.op_count < 1 || ARM64.operands[0].type != AARCH64_OP_REG)
      return false;
    S.emitIntrinsic(Intrinsic::Dc, L.operandWrite(ARM64.operands[0]),
                    {NdVar::cst(systemInstructionField(Insn), 2)});
    break;
  }
  case AARCH64_INS_AT_AS1ELX: {
    const NdVar Field = NdVar::cst(systemInstructionField(Insn), 2);
    if (ARM64.op_count >= 1 &&
        ARM64.operands[ARM64.op_count - 1].type == AARCH64_OP_REG)
      S.emitVoidIntrinsic(
          Intrinsic::At,
          {Field, L.operandRead(S, ARM64.operands[ARM64.op_count - 1])});
    else
      S.emitVoidIntrinsic(Intrinsic::At, {Field});
    break;
  }
  // SYSP, MRRS and MSRR move a register pair, which no intrinsic here
  // carries: they fail clearly rather than run as another instruction.

  // TME (Transactional Memory Extension)
  case AARCH64_INS_TSTART: {
    if (ARM64.op_count >= 1) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      S.emit(NdOp::COPY, Dst, {NdVar::cst(0, Dst.Size)});
    }
    break;
  }
  case AARCH64_INS_TTEST: {
    if (ARM64.op_count >= 1) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      S.emit(NdOp::COPY, Dst, {NdVar::cst(0, Dst.Size)});
    }
    break;
  }
  case AARCH64_INS_TCOMMIT:
    S.emitIntrinsic(Intrinsic::A64_Tcommit);
    break;
  case AARCH64_INS_TCANCEL:
    S.emitIntrinsic(Intrinsic::A64_Tcancel);
    break;

  // GCS (Guarded Control Stack)
  case AARCH64_INS_GCSPOPCX:
  case AARCH64_INS_GCSPOPM:
  case AARCH64_INS_GCSPOPX:
  case AARCH64_INS_GCSPUSHM:
  case AARCH64_INS_GCSPUSHX:
  case AARCH64_INS_GCSSS1:
  case AARCH64_INS_GCSSS2:
    S.emitIntrinsic(Intrinsic::A64_Gcsstr);
    break;
  case AARCH64_INS_GCSSTR:
    S.emitIntrinsic(Intrinsic::A64_Gcsstr);
    break;
  case AARCH64_INS_GCSSTTR:
    S.emitIntrinsic(Intrinsic::A64_Gcssttr);
    break;

  // GENTER / GEXIT (Guarded pages)
  case AARCH64_INS_GENTER:
    S.emitIntrinsic(Intrinsic::A64_Genter);
    break;
  case AARCH64_INS_GEXIT:
    S.emitIntrinsic(Intrinsic::A64_Gexit);
    break;

  default:
    return false;
  }
  return true;
}

} // namespace neverd
