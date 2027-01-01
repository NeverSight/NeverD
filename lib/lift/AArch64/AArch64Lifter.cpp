//===- AArch64Lifter.cpp - AArch64 lifter dispatch & helpers ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Main dispatch for AArch64 instruction lifting, plus operand helpers.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/AArch64/AArch64Lifter.h"

#include "AArch64LiftDetail.h"

#include "neverd/decode/AArch64/AArch64DecodeContract.h"
#include "neverd/decode/AArch64/AArch64FastClassify.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/AArch64/AArch64AddressMemory.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SMETransfer.h"
#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/raw_ostream.h"

#include <bitset>
#include <cstring>

#define DEBUG_TYPE "neverd-lift-aarch64"

namespace neverd {

// ===----------------------------------------------------------------------===//
// AArch64Lifter construction
// ===----------------------------------------------------------------------===//

AArch64Lifter::AArch64Lifter(Arch A)
    : TargetArch(A),
      PreserveImmediateMemory(kAddressMemoryUnspecifiedImmediate) {}

// ===----------------------------------------------------------------------===//
// Operand read / write
// ===----------------------------------------------------------------------===//

NdVar AArch64Lifter::operandRead(LiftState &S, const cs_aarch64_op &Op) {
  switch (Op.type) {
  case AARCH64_OP_REG:
  case AARCH64_OP_PRED: {
    auto Reg = Op.type == AARCH64_OP_PRED ? Op.pred.reg : Op.reg;
    auto RI = mapCapstoneReg(static_cast<aarch64_reg>(Reg));
    if (RI.Size == 0)
      return NdVar::cst(0, 8);
    if (RI.Offset == a64reg::XZR)
      return NdVar::cst(0, RI.Size);
    NdVar RegVal = NdVar::reg(RI.Offset, RI.Size);

    if (Op.vector_index >= 0) {
      unsigned ElemSz = 0;
      switch (Op.vas) {
      case AARCH64LAYOUT_VL_B:
        ElemSz = 1;
        break;
      case AARCH64LAYOUT_VL_H:
        ElemSz = 2;
        break;
      case AARCH64LAYOUT_VL_S:
        ElemSz = 4;
        break;
      case AARCH64LAYOUT_VL_D:
        ElemSz = 8;
        break;
      default:
        break;
      }
      if (ElemSz > 0) {
        unsigned ByteOff = Op.vector_index * ElemSz;
        // vector_index is only checked as >= 0; a malformed encoding can index
        // a lane past the register.  Only extract when the element is fully in
        // range, otherwise fall through to a whole-register read so the
        // SUBBYTES never reads out of bounds.
        if (ByteOff + ElemSz <= RI.Size) {
          NdVar Elem = S.makeTemp(ElemSz);
          S.emit(NdOp::SUBBYTES, Elem, {RegVal, NdVar::cst(ByteOff, 4)});
          return Elem;
        }
      }
    }

    // Extended-register operand: <Wm|Xm>, <extend> {#amount}, e.g.
    //   add x0, x1, w2, sxtw   /   add x0, x1, w2, uxtb #3
    // The register's low ExtractSz bytes are sign/zero-extended to 64 bits and
    // then optionally left-shifted.  Ignoring the extend (the previous
    // behaviour) leaks the register's high bits / wrong sign into the result.
    if (Op.ext != AARCH64_EXT_INVALID) {
      unsigned ExtractSz = 8;
      bool Signed = false;
      switch (Op.ext) {
#define NEVERD_A64_EXTEND(Name, Bytes, Sign, Spelling)                         \
  case AARCH64_EXT_##Name:                                                     \
    ExtractSz = Bytes;                                                         \
    Signed = Sign;                                                             \
    break;
#include "neverd/decode/AArch64/AArch64RegisterExtend.def"
      default:
        break;
      }
      NdVar Ext;
      if (ExtractSz >= 8) {
        // Full 64-bit: take the X register view as-is.
        Ext = NdVar::reg(RI.Offset, 8);
      } else {
        NdVar Narrow = S.makeTemp(ExtractSz);
        S.emit(NdOp::SUBBYTES, Narrow, {RegVal, NdVar::cst(0, 4)});
        Ext = S.makeTemp(8);
        S.emit(Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Ext, {Narrow});
      }
      if (Op.shift.value != 0) {
        NdVar Shifted = S.makeTemp(8);
        S.emit(NdOp::INT_LEFT, Shifted, {Ext, NdVar::cst(Op.shift.value, 8)});
        return Shifted;
      }
      return Ext;
    }

    if (Op.shift.type != AARCH64_SFT_INVALID && Op.shift.value != 0) {
      NdVar Shifted = S.makeTemp(RI.Size);
      NdOp ShiftOp = NdOp::INT_LEFT;
      switch (Op.shift.type) {
      case AARCH64_SFT_LSL:
        ShiftOp = NdOp::INT_LEFT;
        break;
      case AARCH64_SFT_LSR:
        ShiftOp = NdOp::INT_RIGHT;
        break;
      case AARCH64_SFT_ASR:
        ShiftOp = NdOp::INT_ASHR;
        break;
      case AARCH64_SFT_ROR: {
        // Logical shifted-register ROR (`eor xD,xN,xM,ror #s`): rotate right by
        // a constant 0<s<width.  No dedicated rotate op, so OR the two halves.
        uint16_t Bits = static_cast<uint16_t>(RI.Size * 8);
        NdVar Hi = S.makeTemp(RI.Size);
        S.emit(NdOp::INT_RIGHT, Hi,
               {RegVal, NdVar::cst(Op.shift.value, RI.Size)});
        NdVar Lo = S.makeTemp(RI.Size);
        S.emit(NdOp::INT_LEFT, Lo,
               {RegVal, NdVar::cst(Bits - Op.shift.value, RI.Size)});
        S.emit(NdOp::INT_OR, Shifted, {Hi, Lo});
        return Shifted;
      }
      default:
        return RegVal;
      }
      S.emit(ShiftOp, Shifted, {RegVal, NdVar::cst(Op.shift.value, RI.Size)});
      return Shifted;
    }
    return RegVal;
  }
  case AARCH64_OP_IMM: {
    uint64_t Val = static_cast<uint64_t>(Op.imm);
    // Honour a shifted immediate (`add xD, xN, #imm, lsl #12`): the shift is
    // part of the operand's value.  The REG branch already applies its shift,
    // but the IMM branch used to drop it, so large ADD/SUB/etc. immediates were
    // off by the 12-bit shift (e.g. +0x20 instead of +0x20000).  MOVZ/MOVN/MOVK
    // compute the immediate themselves and do not route through here.
    if (Op.shift.type == AARCH64_SFT_LSL && Op.shift.value != 0)
      Val <<= Op.shift.value;
    uint16_t Sz = (Val <= UINT32_MAX) ? 4 : 8;
    return S.wideImmediate(Val, Sz);
  }
  case AARCH64_OP_MEM: {
    NdVar EA = S.makeTemp(8);
    bool First = true;
    auto Acc = [&](NdVar V) {
      if (First) {
        S.emit(NdOp::COPY, EA, {V});
        First = false;
      } else {
        S.emit(NdOp::INT_ADD, EA, {EA, V});
      }
    };

    if (Op.mem.base != AARCH64_REG_INVALID) {
      auto RI = mapCapstoneReg(static_cast<aarch64_reg>(Op.mem.base));
      Acc(NdVar::reg(RI.Offset, 8));
    }
    if (Op.mem.index != AARCH64_REG_INVALID)
      Acc(emitMemIndex(S, Op));
    if (Op.mem.disp != 0)
      Acc(NdVar::scalar(static_cast<uint64_t>(Op.mem.disp), 8));
    if (First)
      Acc(NdVar::scalar(0, 8));

    uint16_t Sz = 8;
    NdVar Result = S.makeTemp(Sz);
    S.emit(NdOp::LOAD, Result, {EA});
    return Result;
  }
  case AARCH64_OP_FP: {
    double FPVal = Op.fp;
    uint64_t Bits;
    std::memcpy(&Bits, &FPVal, 8);
    return NdVar::cst(Bits, 8);
  }
  default:
    return NdVar::cst(0, 8);
  }
}

NdVar AArch64Lifter::narrowToWidth(LiftState &S, NdVar V, uint16_t Sz) {
  if (Sz == 0 || V.Size <= Sz)
    return V;
  NdVar Narrow = S.makeTemp(Sz);
  S.emit(NdOp::SUBBYTES, Narrow, {V, NdVar::cst(0, 4)});
  return Narrow;
}

NdVar AArch64Lifter::emitMemIndex(LiftState &S, const cs_aarch64_op &Op) {
  auto RI = mapCapstoneReg(static_cast<aarch64_reg>(Op.mem.index));
  // UXTW/SXTW extend the 32-bit W view of the index to 64 bits.  Checking the
  // LSL shift first (the old behaviour) read the whole 64-bit X register and
  // shifted it, dropping the extend — a negative 32-bit (sxtw) index whose high
  // half is zero then became a huge positive offset instead of a negative one.
  // (S|U)XTX / no extend use the full X register.
  NdVar IdxVal;
  bool Ext32 = (Op.ext == AARCH64_EXT_SXTW || Op.ext == AARCH64_EXT_UXTW);
  bool Signed = (Op.ext == AARCH64_EXT_SXTW);
  if (Ext32) {
    IdxVal = S.makeTemp(8);
    S.emit(Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT, IdxVal,
           {NdVar::reg(RI.Offset, 4)});
  } else {
    IdxVal = NdVar::reg(RI.Offset, 8);
  }
  // For a memory index a non-zero shift amount is always the LSL scale (the
  // scaled-extend form carries it in shift.value with shift.type==LSL).
  if (Op.shift.value != 0) {
    NdVar Shifted = S.makeTemp(8);
    S.emit(NdOp::INT_LEFT, Shifted, {IdxVal, NdVar::cst(Op.shift.value, 8)});
    return Shifted;
  }
  return IdxVal;
}

NdVar AArch64Lifter::operandEffAddr(LiftState &S, const cs_aarch64_op &Op) {
  if (Op.type != AARCH64_OP_MEM) {
    // Register-indirect addressing (`[xN]` capstone may surface as a REG): the
    // operand value itself is the address.  Anything else: read it directly.
    return operandRead(S, Op);
  }
  NdVar EA = S.makeTemp(8);
  bool First = true;
  auto Acc = [&](NdVar V) {
    if (First) {
      S.emit(NdOp::COPY, EA, {V});
      First = false;
    } else {
      S.emit(NdOp::INT_ADD, EA, {EA, V});
    }
  };
  if (Op.mem.base != AARCH64_REG_INVALID) {
    auto RI = mapCapstoneReg(static_cast<aarch64_reg>(Op.mem.base));
    Acc(NdVar::reg(RI.Offset, 8));
  }
  if (Op.mem.index != AARCH64_REG_INVALID)
    Acc(emitMemIndex(S, Op));
  if (Op.mem.disp != 0)
    Acc(NdVar::cst(static_cast<uint64_t>(Op.mem.disp), 8));
  if (First)
    Acc(NdVar::cst(0, 8));
  return EA;
}

NdVar AArch64Lifter::operandWrite(const cs_aarch64_op &Op) {
  if (Op.type == AARCH64_OP_REG || Op.type == AARCH64_OP_PRED) {
    auto Reg = Op.type == AARCH64_OP_PRED ? Op.pred.reg : Op.reg;
    auto RI = mapCapstoneReg(static_cast<aarch64_reg>(Reg));
    if (RI.Size == 0)
      return NdVar::cst(0, 8);
    if (RI.Offset == a64reg::XZR)
      return NdVar::tmp(DiscardXzr32, RI.Size);
    return NdVar::reg(RI.Offset, RI.Size);
  }
  return NdVar::tmp(DiscardXzr64, 8);
}

// ===----------------------------------------------------------------------===//
// Main dispatch
// ===----------------------------------------------------------------------===//

void AArch64Lifter::lift(const cs_insn *Insn, std::vector<LowOp> &Ops,
                         bool ScalarWideImmediate,
                         std::optional<uint32_t> FollowingWord) {
  liftInstruction(Insn, Ops, ScalarWideImmediate, FollowingWord, false);
}

void AArch64Lifter::liftForControlFlow(const cs_insn *Insn,
                                       std::vector<LowOp> &Ops,
                                       std::optional<uint32_t> FollowingWord) {
  liftInstruction(Insn, Ops, false, FollowingWord, true);
}

void AArch64Lifter::liftInstruction(const cs_insn *Insn,
                                    std::vector<LowOp> &Ops,
                                    bool ScalarWideImmediate,
                                    std::optional<uint32_t> FollowingWord,
                                    bool ControlFlowOnly) {
  if (!Insn || !Insn->detail)
    throw UnliftedInstruction(Insn ? Insn->address : InvalidVA,
                              aarch64_decode::kMissingDetail, nullptr);
  // A decoded spelling is still useful for inspection, but an illegal or
  // architecturally unpredictable encoding has no ordinary LowIR semantics.
  // Refuse it even in permissive mode, before emitting any operations.
  // The decoder soft-fails a load whose transfer register is its base when
  // bits 11:10 are nonzero, taking them for writeback. An unprivileged
  // LDTR sets them too, but writes nothing back, so that pair is well defined.
  if (Insn->illegal && !aarch64_decode::isUnprivilegedLoadStore(
                           llvm::support::endian::read32le(Insn->bytes)))
    throw UnliftedInstruction(Insn->address, Insn->mnemonic, Insn->op_str);
  auto *Detail = Insn->detail;

  auto &ARM64 = Detail->aarch64;
  LiftState S(Insn->address, static_cast<uint16_t>(Insn->size), Ops);
  S.ScalarWideImmediate = ScalarWideImmediate;
  S.FollowingWord = FollowingWord;
  S.ControlFlowOnly = ControlFlowOnly;

  // SME borrows ordinary scalar and vector IDs. Keep unmodelled tile
  // operations out of those handlers, even in permissive and CFG-only lifts.
  for (unsigned I = 0; I < ARM64.op_count; ++I) {
    const auto &Op = ARM64.operands[I];
    const bool Table = Op.type == AARCH64_OP_REG && Op.reg == AARCH64_REG_ZT0;
    if (Op.type != AARCH64_OP_SME && !Table)
      continue;
    const AArch64SMETransfer Transfer{
        llvm::support::endian::read32le(Insn->bytes)};
    if (I != 0 || Insn->size != sizeof(uint32_t) || ARM64.op_count != 2 ||
        ARM64.operands[1].type != AARCH64_OP_MEM ||
        Insn->id != (Transfer.store() ? AARCH64_INS_STR : AARCH64_INS_LDR) ||
        !(Table ? Transfer.table() : Transfer.array()))
      throw UnliftedInstruction(Insn->address, Insn->mnemonic, Insn->op_str);

    // ZA and ZT0 are physical effects, not scalar SSA values. Both the
    // pointer and the dynamic W selector must remain live across the loop.
    const auto Word = NdVar::scalar(Transfer.Word, sizeof(uint32_t));
    const auto Base = NdVar::reg(
        Transfer.base() == 31 ? a64reg::SP : a64reg::X0 + Transfer.base() * 8,
        8);
    if (Table)
      S.emitVoidIntrinsic(Intrinsic::A64_SmeStateTransfer, {Word, Base});
    else
      S.emitVoidIntrinsic(
          Intrinsic::A64_SmeStateTransfer,
          {Word, Base, NdVar::reg(a64reg::X0 + Transfer.selector() * 8, 4)});
    return;
  }

  bool Handled = liftPAuth(*this, S, Insn, ARM64) ||
                 liftCPA(*this, S, Insn, ARM64) || liftCore(S, Insn, ARM64) ||
                 liftMem(S, Insn, ARM64) || liftCoreNEON(S, Insn, ARM64) ||
                 liftControl(S, Insn, ARM64) || liftAtomic(S, Insn, ARM64) ||
                 liftFP(S, Insn, ARM64) || liftSIMD(S, Insn, ARM64) ||
                 liftSIMDExt(S, Insn, ARM64);

  if (!Handled) {
    if (Strict)
      throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
    S.emit(NdOp::NOP, {}, {});
    LLVM_DEBUG(llvm::dbgs()
               << "Unlifted AArch64 instruction: " << Insn->mnemonic << " "
               << Insn->op_str << " @ 0x" << llvm::utohexstr(S.Addr) << "\n");
  }

  if (ControlFlowOnly)
    return;

  // Whole-register writes already emitted by this instruction take
  // precedence over extending its narrower writes. Track GPR byte offsets
  // exactly, and track NEON slots by the base of each full-width register.
  constexpr auto VectorBytes = aarch64_sve::kNeonStorageBytes;
  constexpr auto VectorCount = aarch64_sve::kVectorRegisterCount;
  constexpr auto VectorEnd = a64reg::V(VectorCount);
  const auto IsZeroExtendingWOffset = [](uint64_t Offset) {
    return Offset < a64reg::X29 || Offset == a64reg::SP;
  };
  std::bitset<a64reg::SP + 1> XWritten;
  std::bitset<VectorCount> QWritten;
  const size_t OpsEnd = Ops.size();
  for (size_t K = S.OpsStart; K < OpsEnd; ++K) {
    const NdVar &Out = Ops[K].Output;
    if (!Out.isReg())
      continue;
    if (Out.Size == 8 && IsZeroExtendingWOffset(Out.Offset))
      XWritten[Out.Offset] = true;
    if (Out.Size == VectorBytes && Out.Offset >= a64reg::V0 &&
        Out.Offset < VectorEnd) {
      const uint64_t VectorOffset = Out.Offset - a64reg::V0;
      if (VectorOffset % VectorBytes == 0)
        QWritten[VectorOffset / VectorBytes] = true;
    }
  }

  // W/X aliasing: writing Wn zero-extends into Xn.
  for (size_t K = S.OpsStart; K < OpsEnd; ++K) {
    const LowOp &Op = Ops[K];
    const uint64_t OutOff = Op.Output.Offset;
    if (!Op.Output.isReg() || Op.Output.Size != 4 ||
        !IsZeroExtendingWOffset(OutOff) || XWritten[OutOff])
      continue;
    if (OutOff == a64reg::SP) {
      const bool IsSelfCopy = Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
                              Op.Inputs[0].isReg() &&
                              Op.Inputs[0].Offset == a64reg::SP &&
                              Op.Inputs[0].Size == 4;
      if (IsSelfCopy)
        S.emitIntrinsic(Intrinsic::A64_WspZeroExtend, NdVar::reg(OutOff, 8),
                        {});
      else
        S.emitIntrinsic(Intrinsic::A64_WspWrite, NdVar::reg(OutOff, 8),
                        {NdVar::reg(OutOff, 4)});
    } else {
      S.emit(NdOp::INT_ZEXT, NdVar::reg(OutOff, 8), {NdVar::reg(OutOff, 4)});
    }
    XWritten[OutOff] = true;
  }

  // D/Q aliasing: a narrow output zeroes the rest of its enclosing register.
  for (size_t K = S.OpsStart; K < OpsEnd; ++K) {
    const NdVar Out = Ops[K].Output;
    if (!Out.isReg() || Out.Offset < a64reg::V0 || Out.Offset >= VectorEnd ||
        Out.Size >= VectorBytes)
      continue;
    const uint64_t Register = (Out.Offset - a64reg::V0) / VectorBytes;
    if (QWritten[Register])
      continue;
    S.emit(NdOp::INT_ZEXT, NdVar::reg(a64reg::V(Register), VectorBytes),
           {NdVar::reg(Out.Offset, Out.Size)});
    QWritten[Register] = true;
  }
}

// ===----------------------------------------------------------------------===//
// Decode-time instruction classification
// ===----------------------------------------------------------------------===//

void AArch64Lifter::fixupDecodedInsn(cs_insn *I) {
  // Capstone marks the memory operand of the multi-granule tag stores
  // as a read. Xn supplies the address, but the access writes memory.
  if ((I->id == AARCH64_INS_STGM || I->id == AARCH64_INS_STZGM) && I->detail) {
    auto &A = I->detail->aarch64;
    if (A.op_count == 2 && A.operands[1].type == AARCH64_OP_MEM)
      A.operands[1].access = CS_AC_WRITE;
  }
}

bool AArch64Lifter::isFunctionTerminator(const cs_insn *I) {
  if (I->size == sizeof(uint32_t) &&
      isAArch64PAuthLRReturnWord(llvm::support::endian::read32le(I->bytes)))
    return true;
  switch (I->id) {
#define NEVERD_A64_PAUTH_BRANCH(Insn, Mask, Word, Key, Zero, Kind)             \
  case AARCH64_INS_##Insn:                                                     \
    return NdOp::Kind != NdOp::INDIR_CALL;
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.def"

  case AARCH64_INS_RET:
  case AARCH64_INS_B:
  case AARCH64_INS_BR:
  case AARCH64_INS_ERET:
  case AARCH64_INS_BRK:
  case AARCH64_INS_HLT:
  case AARCH64_INS_UDF:
    return true;
  default:
    return false;
  }
}

bool AArch64Lifter::isResumableTrap(const cs_insn *I) {
  if (I->id != AARCH64_INS_BRK || I->size != 4)
    return false;
  const uint32_t Word = llvm::support::endian::read32le(I->bytes);
  return isAArch64ResumableBreakCode((Word >> 5) & 0xFFFF);
}

bool AArch64Lifter::isReturn(const cs_insn *I) {
  switch (I->id) {
  case AARCH64_INS_RET:
  case AARCH64_INS_RETAA:
  case AARCH64_INS_RETAB:
  case AARCH64_INS_RETAASPPC:
  case AARCH64_INS_RETABSPPC:
  case AARCH64_INS_ERET:
  case AARCH64_INS_ERETAA:
  case AARCH64_INS_ERETAB:
    return true;
  default:
    return false;
  }
}

va_t AArch64Lifter::directCallTarget(const cs_insn *I) {
  if (!I || I->id != AARCH64_INS_BL || I->size != sizeof(uint32_t))
    return InvalidVA;
  // Classification-only decoding still owns the raw BL displacement.
  return decodeBranchLinkTarget(llvm::support::endian::read32le(I->bytes),
                                I->address);
}

va_t AArch64Lifter::decodeBranchLinkTarget(uint32_t Word, va_t Addr) {
  // Single source of truth for the fixed-width BL classification, shared with
  // the front-end scans that bypass Capstone (see AArch64FastClassify.h).
  return a64fast::directCallTarget(Word, Addr);
}

} // namespace neverd
