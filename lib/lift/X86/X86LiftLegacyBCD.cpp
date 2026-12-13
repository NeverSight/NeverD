//===- X86LiftLegacyBCD.cpp - x86 BCD and 8086-legacy instruction lifter --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The 32-bit-only legacy integer instructions: the BCD
/// adjust family (AAA/AAS/AAD/AAM/DAA/DAS), the BOUND range
/// check, INTO, the undocumented SALC, and the far-pointer
/// loads (LDS/LES/LSS/LFS/LGS).
///
//===----------------------------------------------------------------------===//

#include "X86DecimalAdjustAudit.h"
#include "X86LegacyMemoryAudit.h"
#include "X86LegacyScalarPrefixes.h"
#include "X86LiftDetail.h"
#include "X86NativeMemory.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/X86/X86Lifter.h"

#include <optional>

#define DEBUG_TYPE "neverd-lift-x86"

namespace neverd {

bool liftLegacyBCD(X86Lifter &L, X86Lifter::LiftState &S, const cs_insn *Insn,
                   const cs_x86 &X86) {
  unsigned InsnId = Insn->id;
  std::optional<X86DecimalAdjustInstruction> Adjust;
  if (decimaladjust::isInstruction(InsnId)) {
    Adjust = decimaladjust::encoding(Insn, L.targetArch());
    if (!Adjust || Adjust->raisesDivideError())
      throw UnliftedInstruction(Insn->address, Insn->mnemonic, Insn->op_str);
  }
  switch (InsnId) {

  // Defined BCD values and flags. The shared audit records undefined outputs
  // separately; ordinary source has no #DE continuation for AAM base zero.
  case X86_INS_AAA:
  case X86_INS_AAS: {
    bool IsSub = (InsnId == X86_INS_AAS);
    NdVar AL = NdVar::reg(x86reg::RAX, 1);
    NdVar AH = NdVar::reg(x86reg::RAX + 1, 1);
    NdVar OldAL = S.makeTemp(1), OldAH = S.makeTemp(1), Af = S.makeTemp(1);
    S.emit(NdOp::COPY, OldAL, {AL});
    S.emit(NdOp::COPY, OldAH, {AH});
    S.emit(NdOp::COPY, Af, {NdVar::reg(x86reg::AF, 1)});
    // cond = ((AL & 0xF) > 9) || AF
    NdVar Lo = S.makeTemp(1);
    S.emit(NdOp::INT_AND, Lo, {OldAL, NdVar::cst(0x0F, 1)});
    NdVar LoGt9 = S.makeTemp(1);
    S.emit(NdOp::INT_LESS, LoGt9, {NdVar::cst(9, 1), Lo});
    NdVar Cond = S.makeTemp(1);
    S.emit(NdOp::INT_OR, Cond, {LoGt9, Af});
    // AH carry-in: AAA when AL+6 overflows the byte (AL>0xF9); AAS when AL<6.
    NdVar ICarry = S.makeTemp(1);
    if (IsSub)
      S.emit(NdOp::INT_LESS, ICarry, {OldAL, NdVar::cst(6, 1)});
    else
      S.emit(NdOp::INT_LESS, ICarry, {NdVar::cst(0xF9, 1), OldAL});
    // AL' = (cond ? AL±6 : AL) & 0xF
    NdVar AlAdj = S.makeTemp(1);
    S.emit(IsSub ? NdOp::INT_SUB : NdOp::INT_ADD, AlAdj,
           {OldAL, NdVar::cst(6, 1)});
    NdVar AlSel = S.makeTemp(1);
    S.emit(NdOp::SELECT, AlSel, {Cond, AlAdj, OldAL});
    NdVar AlNew = S.makeTemp(1);
    S.emit(NdOp::INT_AND, AlNew, {AlSel, NdVar::cst(0x0F, 1)});
    // AH' = cond ? AH ±(1 + icarry) : AH
    NdVar Step = S.makeTemp(1);
    S.emit(NdOp::INT_ADD, Step, {NdVar::cst(1, 1), ICarry});
    NdVar AhAdj = S.makeTemp(1);
    S.emit(IsSub ? NdOp::INT_SUB : NdOp::INT_ADD, AhAdj, {OldAH, Step});
    NdVar AhSel = S.makeTemp(1);
    S.emit(NdOp::SELECT, AhSel, {Cond, AhAdj, OldAH});
    S.emit(NdOp::COPY, AL, {AlNew});
    S.emit(NdOp::COPY, AH, {AhSel});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::CF, 1), {Cond});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::AF, 1), {Cond});
    break;
  }
  case X86_INS_DAA:
  case X86_INS_DAS: {
    bool IsSub = (InsnId == X86_INS_DAS);
    NdVar AL = NdVar::reg(x86reg::RAX, 1);
    NdVar OldAL = S.makeTemp(1), Cf = S.makeTemp(1), Af = S.makeTemp(1);
    S.emit(NdOp::COPY, OldAL, {AL});
    S.emit(NdOp::COPY, Cf, {NdVar::reg(x86reg::CF, 1)});
    S.emit(NdOp::COPY, Af, {NdVar::reg(x86reg::AF, 1)});
    // cond1 = ((AL & 0xF) > 9) || AF  -> nibble adjust by ±6
    NdVar Lo = S.makeTemp(1);
    S.emit(NdOp::INT_AND, Lo, {OldAL, NdVar::cst(0x0F, 1)});
    NdVar LoGt9 = S.makeTemp(1);
    S.emit(NdOp::INT_LESS, LoGt9, {NdVar::cst(9, 1), Lo});
    NdVar Cond1 = S.makeTemp(1);
    S.emit(NdOp::INT_OR, Cond1, {LoGt9, Af});
    NdVar Al6 = S.makeTemp(1);
    S.emit(IsSub ? NdOp::INT_SUB : NdOp::INT_ADD, Al6,
           {OldAL, NdVar::cst(6, 1)});
    NdVar Al1 = S.makeTemp(1);
    S.emit(NdOp::SELECT, Al1, {Cond1, Al6, OldAL});
    // cond2 = (AL > 0x99) || CF  -> high adjust by ±0x60
    NdVar Gt99 = S.makeTemp(1);
    S.emit(NdOp::INT_LESS, Gt99, {NdVar::cst(0x99, 1), OldAL});
    NdVar Cond2 = S.makeTemp(1);
    S.emit(NdOp::INT_OR, Cond2, {Gt99, Cf});
    NdVar Al60 = S.makeTemp(1);
    S.emit(IsSub ? NdOp::INT_SUB : NdOp::INT_ADD, Al60,
           {Al1, NdVar::cst(0x60, 1)});
    NdVar AlNew = S.makeTemp(1);
    S.emit(NdOp::SELECT, AlNew, {Cond2, Al60, Al1});
    // CF: DAS adds the nibble-borrow term (AL<6 || CF) gated by cond1.
    NdVar CfNew = Cond2;
    if (IsSub) {
      NdVar AlLt6 = S.makeTemp(1);
      S.emit(NdOp::INT_LESS, AlLt6, {OldAL, NdVar::cst(6, 1)});
      NdVar Borrow = S.makeTemp(1);
      S.emit(NdOp::INT_OR, Borrow, {AlLt6, Cf});
      NdVar Cf1 = S.makeTemp(1);
      S.emit(NdOp::INT_AND, Cf1, {Cond1, Borrow});
      CfNew = S.makeTemp(1);
      S.emit(NdOp::INT_OR, CfNew, {Cf1, Cond2});
    }
    S.emit(NdOp::COPY, AL, {AlNew});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::AF, 1), {Cond1});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::CF, 1), {CfNew});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::OF, 1), {NdVar::cst(0, 1)});
    L.emitZSPF(S, AlNew);
    break;
  }
  case X86_INS_AAM:
  case X86_INS_AAD: {
    bool IsMul = (InsnId == X86_INS_AAM);
    const uint64_t Base = Adjust->Base;
    NdVar AL = NdVar::reg(x86reg::RAX, 1);
    NdVar AH = NdVar::reg(x86reg::RAX + 1, 1);
    NdVar OldAL = S.makeTemp(1), OldAH = S.makeTemp(1);
    S.emit(NdOp::COPY, OldAL, {AL});
    S.emit(NdOp::COPY, OldAH, {AH});
    NdVar AlNew = S.makeTemp(1), AhNew = S.makeTemp(1);
    if (IsMul) {
      S.emit(NdOp::INT_DIV, AhNew, {OldAL, NdVar::cst(Base, 1)});
      S.emit(NdOp::INT_REM, AlNew, {OldAL, NdVar::cst(Base, 1)});
    } else {
      NdVar Prod = S.makeTemp(1);
      S.emit(NdOp::INT_MULT, Prod, {OldAH, NdVar::cst(Base, 1)});
      S.emit(NdOp::INT_ADD, AlNew, {Prod, OldAL});
      S.emit(NdOp::COPY, AhNew, {NdVar::cst(0, 1)});
    }
    S.emit(NdOp::COPY, AL, {AlNew});
    S.emit(NdOp::COPY, AH, {AhNew});
    // These concrete placeholders are superseded by the undefined-output
    // producers when the consumer requests the architectural state contract.
    L.emitZSPF(S, AlNew);
    S.emit(NdOp::COPY, NdVar::reg(x86reg::CF, 1), {NdVar::cst(0, 1)});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::OF, 1), {NdVar::cst(0, 1)});
    S.emit(NdOp::COPY, NdVar::reg(x86reg::AF, 1), {NdVar::cst(0, 1)});
    break;
  }

  case X86_INS_BOUND: {
    legacyvalidation::ScalarPrefixes P;
    if (L.targetArch() != Arch::X86 || !Insn->detail || Insn->size > 15 ||
        !legacyvalidation::scalarPrefixes(Insn, false, P) || P.F3 ||
        P.OpcodeOffset + 2 > Insn->size || X86.op_count != 2)
      return false;
    const unsigned Width = P.Operand16 ? 2 : 4;
    const unsigned AddressBytes = P.Address ? 2 : 4;
    const auto ModRM = Insn->bytes[P.OpcodeOffset + 1];
    const auto Index =
        mapCapstoneReg(static_cast<x86_reg>(X86.operands[0].reg));
    if (Insn->bytes[P.OpcodeOffset] != 0x62 || X86.opcode[0] != 0x62 ||
        X86.opcode[1] || X86.opcode[2] || X86.opcode[3] || ModRM >> 6 == 3 ||
        X86.modrm != ModRM || X86.encoding.modrm_offset != P.OpcodeOffset + 1 ||
        X86.encoding.imm_size || X86.encoding.imm_offset || X86.rex ||
        X86.rex2 || X86.eflags || X86.prefix[0] || X86.prefix[1] != P.Segment ||
        X86.prefix[2] != (P.Operand16 ? 0x66 : 0) ||
        X86.prefix[3] != (P.Address ? 0x67 : 0) ||
        X86.addr_size != AddressBytes || X86.operands[0].type != X86_OP_REG ||
        X86.operands[0].size != Width || X86.operands[0].access != CS_AC_READ ||
        X86.operands[1].access != CS_AC_READ || Index.Size != Width ||
        Index.Offset != ((ModRM >> 3) & 7) * 8 ||
        !legacyaudit::memoryOperand(
            Insn, X86.operands[1], 2 * Width, AddressBytes, false, 0,
            P.OpcodeOffset + 2, 0, apxvalidation::segmentRegister(P.Segment)))
      return false;
    const auto Prefix =
        P.Segment ? P.Segment
                  : x86NativeI386Segment(Arch::X86, 0, X86.operands[1]);
    S.emitIntrinsic(Intrinsic::Bound, NdVar(),
                    {NdVar::reg(Index.Offset, Width),
                     S.computeEA(X86.operands[1], true, true),
                     NdVar::scalar(AddressBytes * 8, 4),
                     NdVar::scalar(Prefix, 4)});
    break;
  }
  case X86_INS_INTO:
    S.emitIntrinsic(Intrinsic::Into);
    break;

  // SALC — set AL from carry (undocumented but used).
  // AL = CF ? 0xFF : 0x00
  case X86_INS_SALC: {
    NdVar Al = NdVar::reg(x86reg::RAX, 1);
    NdVar CfExt = S.makeTemp(1);
    S.emit(NdOp::INT_NEG2, CfExt, {NdVar::reg(x86reg::CF, 1)});
    S.emit(NdOp::COPY, Al, {CfExt});
    break;
  }

  // A far-pointer load also validates and installs a segment descriptor.
  // A scalar COPY cannot preserve the selector and hidden descriptor state
  // or the fault-before-publication boundary.
  case X86_INS_LSS:
    if (L.isLinuxKernel() && L.targetArch() == Arch::X86 && X86.op_count == 2 &&
        X86.operands[0].type == X86_OP_REG && X86.operands[0].size == 4 &&
        X86.operands[1].type == X86_OP_MEM && X86.prefix[2] != 0x66 &&
        S.AddressSize == 4) {
      // The old ESP still participates in effective address calculation.
      // One native LSS validates the descriptor and returns the offset
      // only after installing SS, before either new value is observed.
      const auto NewOffset = S.makeTemp(4);
      if (!S.emitMemoryIntrinsic(Intrinsic::X86LoadSS32, X86.operands[1], {},
                                 NewOffset))
        return false;
      S.emit(NdOp::COPY, L.operandWrite(X86.operands[0]), {NewOffset});
      break;
    }
    return false;
  case X86_INS_LDS:
  case X86_INS_LES:
  case X86_INS_LFS:
  case X86_INS_LGS:
    throw UnliftedInstruction(Insn->address, Insn->mnemonic, Insn->op_str);

  default:
    return false;
  }
  if (Adjust)
    decimaladjust::record(S, *Adjust);
  return true;
}

} // namespace neverd
