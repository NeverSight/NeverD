//===- MIPSLiftR5900.cpp - The Emotion Engine's own instructions ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The R5900's instructions beyond MIPS IV that the lifter models: multiply
/// and multiply-add that also write a GPR, the second multiply/divide
/// pipeline with its own HI and LO, and the 128-bit loads and stores. The
/// processor's registers are 128 bits wide; the GPRs hold their low halves
/// and mipsreg::upper their high halves, which instructions of MIPS I-IV
/// leave as they were. Its other instructions are refused by name.
//===----------------------------------------------------------------------===//

#include "neverd/ir/intrinsics/MIPS/MIPSR5900.h"
#include "neverd/lift/MIPS/MIPSLifter.h"
#include "neverd/lift/MIPS/MIPSRegs.h"

namespace neverd {

bool MIPSLifter::liftR5900(State &S, uint32_t Word) const {
  using namespace mips::r5900;
  const unsigned Op = Word >> 26, RS = Word >> 21 & 31, RT = Word >> 16 & 31,
                 RD = Word >> 11 & 31, SA = Word >> 6 & 31, Fn = Word & 63;
  // Pipeline 1's HI and LO, which the R5900's instructions with the suffix
  // 1 use as those without it use HI and LO.
  const auto High = [&](bool One) {
    return NdVar::reg(One ? mipsreg::HI1 : mipsreg::HI, 8);
  };
  const auto Low = [&](bool One) {
    return NdVar::reg(One ? mipsreg::LO1 : mipsreg::LO, 8);
  };
  // The product of the low words of rs and rt, added to HI and LO's low
  // words taken as one doubleword for a multiply-add; each word goes to HI
  // and LO sign-extended, and the low one to rd.
  const auto Multiply = [&](bool One, bool Signed, bool Accumulate) {
    S.requireWord(RS);
    S.requireWord(RT);
    NdVar Product = S.binary(NdOp::INT_MULT, S.resize(S.read(RS, 4), 8, Signed),
                             S.resize(S.read(RT, 4), 8, Signed), 8);
    if (Accumulate) {
      const NdVar Sum = S.binary(NdOp::CONCAT, S.resize(High(One), 4),
                                 S.resize(Low(One), 4), 8);
      Product = S.binary(NdOp::INT_ADD, Sum, Product, 8);
    }
    const NdVar LowWord = S.resize(Product, 4);
    const NdVar HighWord = S.makeTemp(4);
    S.emit(NdOp::SUBBYTES, HighWord, {Product, NdVar::cst(4, 4)});
    S.emit(NdOp::COPY, Low(One), {S.resize(LowWord, 8, true)});
    S.emit(NdOp::COPY, High(One), {S.resize(HighWord, 8, true)});
    if (!One)
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::AC0Pending, 1),
             {NdVar::cst(1, 1)});
    if (RD)
      S.write(RD, LowWord);
    return true;
  };
  switch (Op) {
  case SPECIAL:
    // MULT and MULTU that name rd also write it, with LO.
    if ((Fn == 24 || Fn == 25) && RD && !SA)
      return Multiply(false, Fn == 24, false);
    return false;
  case MMI:
    switch (Fn) {
    case 0:
    case 1:
      return !SA && Multiply(false, Fn == 0, true);
    case 24:
    case 25:
      return !SA && Multiply(true, Fn == 24, false);
    case 32:
    case 33:
      return !SA && Multiply(true, Fn == 32, true);
    case 26:
    case 27: {
      if (RD || SA)
        return false;
      S.requireWord(RS);
      S.requireWord(RT);
      const auto Result = S.makeTemp(8);
      S.emitIntrinsic(Fn == 26 ? Intrinsic::MIPSDivWord
                               : Intrinsic::MIPSDivUnsignedWord,
                      Result, {S.read(RS, 4), S.read(RT, 4)});
      const auto Remainder = S.makeTemp(4);
      S.emit(NdOp::SUBBYTES, Remainder, {Result, NdVar::cst(4, 4)});
      S.emit(NdOp::COPY, Low(true), {S.resize(S.resize(Result, 4), 8, true)});
      S.emit(NdOp::COPY, High(true), {S.resize(Remainder, 8, true)});
      return true;
    }
    case 16:
    case 18:
      if (RS || RT || SA)
        return false;
      S.write(RD, Fn == 16 ? High(true) : Low(true));
      return true;
    case 17:
    case 19:
      if (RT || RD || SA)
        return false;
      S.emit(NdOp::COPY, Fn == 17 ? High(true) : Low(true), {S.read(RS, 8)});
      return true;
    default:
      return false;
    }
  case LQ:
  case SQ: {
    // The effective address without its low four bits: a quadword access
    // is aligned whatever the address.
    const NdVar Address =
        S.binary(NdOp::INT_AND,
                 S.binary(NdOp::INT_ADD, S.read(RS, 8),
                          NdVar::cst(uint64_t(int64_t(int16_t(Word))), 8), 8),
                 NdVar::cst(~uint64_t{15}, 8), 8);
    const NdVar Second = S.binary(NdOp::INT_ADD, Address, NdVar::cst(8, 8), 8);
    if (Op == SQ) {
      S.emit(NdOp::STORE, {}, {Address, S.read(RT, 8)});
      S.emit(
          NdOp::STORE, {},
          {Second, RT ? NdVar::reg(mipsreg::upper(RT), 8) : NdVar::cst(0, 8)});
      return true;
    }
    const NdVar First = S.makeTemp(8);
    const NdVar Upper = S.makeTemp(8);
    S.emit(NdOp::LOAD, First, {Address});
    S.emit(NdOp::LOAD, Upper, {Second});
    if (RT) {
      S.write(RT, First);
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::upper(RT), 8), {Upper});
    }
    return true;
  }
  default:
    return false;
  }
}

} // namespace neverd
