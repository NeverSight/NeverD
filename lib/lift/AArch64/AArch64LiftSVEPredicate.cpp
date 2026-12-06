//===- AArch64LiftSVEPredicate.cpp - SVE predicate and length control -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Predicate generation and manipulation (PTRUE/PFALSE/PFIRST/
/// PNEXT/PSEL/PUNPK), vector-length arithmetic (RDVL/ADDVL/CNTB/
/// INCB/DECB/SQINCB/...), element ops (SEL/SPLICE/CPY/INDEX), the WHILExx
/// predicates and the BRK* predicate breaks.
///
//===----------------------------------------------------------------------===//

#include "AArch64LiftDetail.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVECount.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVEPredicate.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/AArch64/AArch64Lifter.h"
#include "neverd/support/BinaryEncoding.h"

namespace neverd {

bool liftSVEPredicate(AArch64Lifter &L, AArch64Lifter::LiftState &S,
                      const cs_insn *Insn, const cs_aarch64 &ARM64) {
  auto sveElementSize = [](AArch64Layout_VectorLayout Layout) -> uint16_t {
    switch (Layout) {
    case AARCH64LAYOUT_VL_B:
      return 1;
    case AARCH64LAYOUT_VL_H:
      return 2;
    case AARCH64LAYOUT_VL_S:
      return 4;
    case AARCH64LAYOUT_VL_D:
      return 8;
    default:
      return 0;
    }
  };

  auto scaleSVECount = [&](NdVar Count, int64_t Multiplier) {
    if (Multiplier == 1)
      return Count;
    const NdVar Scaled = S.makeTemp(Count.Size);
    S.emit(NdOp::INT_MULT, Scaled,
           {Count, NdVar::cst(static_cast<uint64_t>(Multiplier), Count.Size)});
    return Scaled;
  };

  auto emitPhysicalCount = [&] {
    const auto Count = aarch64_sve::decodeCount(readLE<uint32_t>(Insn->bytes));
    if (!Count)
      throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
    const NdVar Word = NdVar::scalar(Count->Word, sizeof(uint32_t));
    if (Count->Vector) {
      S.emitVoidIntrinsic(Intrinsic::A64_SveVectorCount, {Word});
      return;
    }
    NdVar Dst = L.operandWrite(ARM64.operands[0]);
    // A W destination defines the entire X register by zero extension.
    Dst.Size = sizeof(uint64_t);
    if (Count->readsScalar()) {
      NdVar Source = L.operandRead(S, ARM64.operands[0]);
      if (Count->Narrow)
        Source.Size = sizeof(uint32_t);
      S.emitIntrinsic(Intrinsic::A64_SveScalarCount, Dst, {Word, Source});
    } else {
      S.emitIntrinsic(Intrinsic::A64_SveScalarCount, Dst, {Word});
    }
  };

  switch (Insn->id) {
  // ========================================================================
  // SVE / SVE2 — predicate and control operations
  // ========================================================================
  case AARCH64_INS_PTRUE: {
    const uint32_t Word = readLE<uint32_t>(Insn->bytes);
    if (aarch64_sve::isPtrueCounter(Word)) {
      S.emitVoidIntrinsic(Intrinsic::A64_SveRegisterTransfer,
                          {NdVar::scalar(Word, sizeof(Word))});
      break;
    }
    const auto Operands = aarch64_sve::decodePtrue(Word);
    if (!Operands)
      throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
    S.emitIntrinsic(
        Intrinsic::A64_SvePtrue,
        NdVar::reg(a64reg::P(Operands->Predicate), a64reg::PSize),
        {NdVar::cst(Operands->Pattern, aarch64_sve::kPatternOperandBytes),
         NdVar::cst(Operands->ElementBytes,
                    aarch64_sve::kElementOperandBytes)});
    break;
  }
  case AARCH64_INS_PTRUES:
    // PTRUES also writes NZCV; the value-only predicate contract cannot
    // publish those flag semantics.
    throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
  case AARCH64_INS_PFALSE: {
    if (ARM64.op_count >= 1) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      S.emit(NdOp::COPY, Dst, {NdVar::cst(0, Dst.Size)});
    }
    break;
  }
  case AARCH64_INS_PFIRST:
  case AARCH64_INS_PNEXT:
  case AARCH64_INS_PSEL:
  case AARCH64_INS_PEXT:
  case AARCH64_INS_PUNPKHI:
  case AARCH64_INS_PUNPKLO: {
    if (ARM64.op_count >= 2) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      NdVar Src = L.operandRead(S, ARM64.operands[1]);
      S.emit(NdOp::COPY, Dst, {Src});
    }
    break;
  }
  case AARCH64_INS_RDFFR:
    // The unpredicated RDFFR names the predicate (Pd, bits 3:0) FFR is read
    // into, the instruction the C prints.
    if (const uint32_t Word = readLE<uint32_t>(Insn->bytes);
        (Word & 0xFFFFFFF0) == 0x2519F000) {
      S.emitVoidIntrinsic(Intrinsic::A64_Rdffr, {NdVar::cst(Word & 0xF, 1)});
      break;
    }
    [[fallthrough]];
  case AARCH64_INS_PTEST:
  case AARCH64_INS_RDFFRS:
    throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
  case AARCH64_INS_WRFFR: {
    const auto Predicate =
        aarch64_sve::wrffrPredicate(readLE<uint32_t>(Insn->bytes));
    if (!Predicate)
      throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
    S.emitVoidIntrinsic(Intrinsic::A64_Wrffr, {NdVar::cst(*Predicate, 1)});
    break;
  }
  case AARCH64_INS_SETFFR:
    S.emitIntrinsic(Intrinsic::A64_Setffr);
    break;
  case AARCH64_INS_RDVL:
  case AARCH64_INS_RDSVL:
  case AARCH64_INS_ADDVL:
  case AARCH64_INS_ADDPL:
  case AARCH64_INS_ADDSVL:
  case AARCH64_INS_ADDSPL: {
    const bool Read =
        Insn->id == AARCH64_INS_RDVL || Insn->id == AARCH64_INS_RDSVL;
    const bool Streaming = Insn->id == AARCH64_INS_RDSVL ||
                           Insn->id == AARCH64_INS_ADDSVL ||
                           Insn->id == AARCH64_INS_ADDSPL;
    const bool Predicate =
        Insn->id == AARCH64_INS_ADDPL || Insn->id == AARCH64_INS_ADDSPL;
    const NdVar Dst = L.operandWrite(ARM64.operands[0]);
    NdVar Length = S.makeTemp(Dst.Size);
    if (Streaming)
      S.emitIntrinsic(Intrinsic::A64_SmeCntsb, Length);
    else
      S.emitIntrinsic(Intrinsic::A64_SveCntb, Length,
                      {NdVar::cst(aarch64_sve::kPtruePatternAll,
                                  aarch64_sve::kPatternOperandBytes)});
    if (Predicate) {
      const NdVar Bytes = S.makeTemp(Dst.Size);
      S.emit(NdOp::INT_RIGHT, Bytes, {Length, NdVar::cst(3, Dst.Size)});
      Length = Bytes;
    }
    const NdVar Offset =
        scaleSVECount(Length, ARM64.operands[Read ? 1 : 2].imm);
    if (Read)
      S.emit(NdOp::COPY, Dst, {Offset});
    else
      S.emit(NdOp::INT_ADD, Dst, {L.operandRead(S, ARM64.operands[1]), Offset});
    break;
  }
  case AARCH64_INS_CNTB:
  case AARCH64_INS_CNTD:
  case AARCH64_INS_CNTH:
  case AARCH64_INS_CNTW:
  case AARCH64_INS_INCB:
  case AARCH64_INS_INCD:
  case AARCH64_INS_INCH:
  case AARCH64_INS_INCW:
  case AARCH64_INS_DECB:
  case AARCH64_INS_DECD:
  case AARCH64_INS_DECH:
  case AARCH64_INS_DECW: {
    // These fields are shared by scalar CNT, INC and DEC (including aliases).
    const uint32_t Word = readLE<uint32_t>(Insn->bytes);
    const unsigned Pattern = (Word >> aarch64_sve::kPtruePatternShift) &
                             aarch64_sve::kPtruePatternMask;
    constexpr Intrinsic Counts[] = {
        Intrinsic::A64_SveCntb, Intrinsic::A64_SveCnth, Intrinsic::A64_SveCntw,
        Intrinsic::A64_SveCntd};
    const auto Element = (Word >> aarch64_sve::kPtrueElementShift) &
                         aarch64_sve::kPtrueElementMask;
    const unsigned Multiplier = ((Word >> 16) & 15) + 1;
    const NdVar Dst = L.operandWrite(ARM64.operands[0]);
    if (Dst.Size == a64reg::ZSize) {
      emitPhysicalCount();
      break;
    }
    if (Dst.Size != sizeof(uint64_t))
      throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
    const NdVar Count = S.makeTemp(Dst.Size);
    S.emitIntrinsic(Counts[Element], Count,
                    {NdVar::cst(Pattern, aarch64_sve::kPatternOperandBytes)});
    const NdVar Scaled = scaleSVECount(Count, Multiplier);
    // Bit 20 selects a read-modify-write, bit 10 selects subtraction.
    if (Word & (1u << 20))
      S.emit((Word & (1u << 10)) ? NdOp::INT_SUB : NdOp::INT_ADD, Dst,
             {Dst, Scaled});
    else
      S.emit(NdOp::COPY, Dst, {Scaled});
    break;
  }
  case AARCH64_INS_CNTP:
  case AARCH64_INS_INCP:
  case AARCH64_INS_DECP:
  case AARCH64_INS_SQDECB:
  case AARCH64_INS_SQDECD:
  case AARCH64_INS_SQDECH:
  case AARCH64_INS_SQDECW:
  case AARCH64_INS_SQDECP:
  case AARCH64_INS_UQDECB:
  case AARCH64_INS_UQDECD:
  case AARCH64_INS_UQDECH:
  case AARCH64_INS_UQDECW:
  case AARCH64_INS_UQDECP:
  case AARCH64_INS_SQINCB:
  case AARCH64_INS_SQINCD:
  case AARCH64_INS_SQINCH:
  case AARCH64_INS_SQINCW:
  case AARCH64_INS_SQINCP:
  case AARCH64_INS_UQINCB:
  case AARCH64_INS_UQINCD:
  case AARCH64_INS_UQINCH:
  case AARCH64_INS_UQINCP:
  case AARCH64_INS_UQINCW:
    emitPhysicalCount();
    break;

  // SVE element operations
  case AARCH64_INS_SEL: {
    if (ARM64.op_count < 3)
      break;
    NdVar Dst = L.operandWrite(ARM64.operands[0]);
    NdVar A = L.operandRead(S, ARM64.operands[1]);
    S.emit(NdOp::COPY, Dst, {A});
    break;
  }
  case AARCH64_INS_SPLICE:
  case AARCH64_INS_COMPACT: {
    if (ARM64.op_count >= 2) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      NdVar Src = L.operandRead(S, ARM64.operands[ARM64.op_count - 1]);
      S.emit(NdOp::COPY, Dst, {Src});
    }
    break;
  }
  case AARCH64_INS_CPY:
  case AARCH64_INS_CLASTA:
  case AARCH64_INS_CLASTB:
  case AARCH64_INS_LASTA: {
    if (ARM64.op_count >= 2) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      NdVar Src = L.operandRead(S, ARM64.operands[ARM64.op_count - 1]);
      S.emit(NdOp::COPY, Dst, {Src});
    }
    break;
  }
  case AARCH64_INS_LASTB: {
    if (ARM64.op_count >= 3) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      // LASTB's W form writes the architecturally zero-extended X register.
      // Model that directly so return-value recovery sees the real X0 def.
      if (Dst.Size == 4 && Dst.Offset < a64reg::X29)
        Dst = NdVar::reg(Dst.Offset, 8);
      NdVar Pred = L.operandRead(S, ARM64.operands[1]);
      NdVar Src = L.operandRead(S, ARM64.operands[2]);
      uint16_t ElemSize = sveElementSize(ARM64.operands[2].vas);
      if (ElemSize != 0)
        S.emitIntrinsic(Intrinsic::A64_SveLastb, Dst,
                        {Pred, Src, NdVar::cst(ElemSize, 1)});
    }
    break;
  }
  case AARCH64_INS_INDEX: {
    if (ARM64.op_count >= 3) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      NdVar Start = L.operandRead(S, ARM64.operands[1]);
      NdVar Step = L.operandRead(S, ARM64.operands[2]);
      uint16_t ElemSize = sveElementSize(ARM64.operands[0].vas);
      if (ElemSize != 0)
        S.emitIntrinsic(Intrinsic::A64_SveIndex, Dst,
                        {Start, Step, NdVar::cst(ElemSize, 1)});
    }
    break;
  }
  case AARCH64_INS_INSR:
  case AARCH64_INS_DUPM:
  case AARCH64_INS_DUPQ: {
    if (ARM64.op_count >= 2) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      NdVar Src = L.operandRead(S, ARM64.operands[ARM64.op_count - 1]);
      S.emit(NdOp::COPY, Dst, {Src});
    }
    break;
  }
  case AARCH64_INS_MOVT: {
    if (ARM64.op_count < 2)
      break;
    NdVar Dst = L.operandWrite(ARM64.operands[0]);
    NdVar Src = L.operandRead(S, ARM64.operands[1]);
    S.emit(NdOp::COPY, Dst, {Src});
    break;
  }

  // SVE WHILExx predicates
  case AARCH64_INS_WHILEGE:
  case AARCH64_INS_WHILEGT:
  case AARCH64_INS_WHILEHI:
  case AARCH64_INS_WHILEHS:
  case AARCH64_INS_WHILELE:
  case AARCH64_INS_WHILELO:
  case AARCH64_INS_WHILELS:
  case AARCH64_INS_WHILELT:
  case AARCH64_INS_WHILERW:
  case AARCH64_INS_WHILEWR: {
    if (ARM64.op_count >= 1) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      S.emit(NdOp::COPY, Dst, {NdVar::cst(0xFFFFFFFFFFFFFFFFULL, Dst.Size)});
    }
    break;
  }
  case AARCH64_INS_CTERMEQ:
  case AARCH64_INS_CTERMNE: {
    if (ARM64.op_count < 2)
      break;
    NdVar A = L.operandRead(S, ARM64.operands[0]);
    NdVar B = L.operandRead(S, ARM64.operands[1]);
    NdVar Cmp = S.makeTemp(1);
    S.emit(NdOp::INT_EQUAL, Cmp, {A, B});
    break;
  }

  // SVE BRKA/BRKB/BRKN/BRKPA/BRKPB — predicate break
  case AARCH64_INS_BRKA:
  case AARCH64_INS_BRKAS:
  case AARCH64_INS_BRKB:
  case AARCH64_INS_BRKBS:
  case AARCH64_INS_BRKN:
  case AARCH64_INS_BRKNS:
  case AARCH64_INS_BRKPA:
  case AARCH64_INS_BRKPAS:
  case AARCH64_INS_BRKPB:
  case AARCH64_INS_BRKPBS: {
    if (ARM64.op_count >= 2) {
      NdVar Dst = L.operandWrite(ARM64.operands[0]);
      NdVar Src = L.operandRead(S, ARM64.operands[ARM64.op_count - 1]);
      S.emit(NdOp::COPY, Dst, {Src});
    }
    break;
  }

  default:
    return false;
  }
  return true;
}

} // namespace neverd
