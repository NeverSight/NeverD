//===- MIPSLiftR5900.cpp - The Emotion Engine's own instructions ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The R5900's instructions beyond MIPS IV that the lifter models: multiply
/// and multiply-add that also write a GPR, the second multiply/divide
/// pipeline with its own HI and LO, the 128-bit loads and stores, and the
/// multimedia instructions whose lanes QEMU's TX79 translator defines, with
/// the additions symmetric to its subtractions, and SYNC.P. The
/// processor's registers are 128 bits wide; the GPRs hold their low halves
/// and mipsreg::upper their high halves, which instructions of MIPS I-IV
/// leave as they were. Its other instructions, the vector unit's included,
/// are refused by name.
//===----------------------------------------------------------------------===//

#include "neverd/ir/intrinsics/MIPS/MIPSR5900.h"
#include "neverd/lift/MIPS/MIPSLifter.h"
#include "neverd/lift/MIPS/MIPSRegs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"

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
  // A 128-bit register as its low half, the GPR, and its high half.
  const auto Half = [&](unsigned Register, bool HighHalf) {
    if (!Register)
      return NdVar::cst(0, 8);
    return HighHalf ? NdVar::reg(mipsreg::upper(Register), 8)
                    : S.read(Register, 8);
  };
  const auto Lane = [&](NdVar Value, unsigned Bytes, unsigned Index) {
    const NdVar Out = S.makeTemp(Bytes);
    S.emit(NdOp::SUBBYTES, Out, {Value, NdVar::cst(Index * Bytes, 4)});
    return Out;
  };
  // Lanes of \p Bytes each, the least significant first, as one value.
  const auto Join = [&](llvm::ArrayRef<NdVar> Lanes, unsigned Bytes) {
    NdVar Out = Lanes.front();
    for (unsigned I = 1; I < Lanes.size(); ++I)
      Out = S.binary(NdOp::CONCAT, Lanes[I], Out, (I + 1) * Bytes);
    return Out;
  };
  const auto WriteRD = [&](NdVar Low128, NdVar High128) {
    if (!RD)
      return true;
    S.write(RD, Low128);
    S.emit(NdOp::COPY, NdVar::reg(mipsreg::upper(RD), 8), {High128});
    return true;
  };
  // Each lane of rs and rt, \p Bytes wide, combined by \p Combine.
  const auto Lanewise = [&](unsigned Bytes, auto Combine) {
    NdVar Halves[2];
    for (bool HighHalf : {false, true}) {
      const NdVar A = Half(RS, HighHalf), B = Half(RT, HighHalf);
      llvm::SmallVector<NdVar, 8> Lanes;
      for (unsigned I = 0; I < 8 / Bytes; ++I)
        Lanes.push_back(Combine(Lane(A, Bytes, I), Lane(B, Bytes, I), Bytes));
      Halves[HighHalf] = Join(Lanes, Bytes);
    }
    return WriteRD(Halves[0], Halves[1]);
  };
  const auto Arithmetic = [&](NdOp Opcode) {
    return [&, Opcode](NdVar A, NdVar B, unsigned Bytes) {
      return S.binary(Opcode, A, B, Bytes);
    };
  };
  // A true comparison sets every bit of its lane.
  const auto Compare = [&](bool Greater) {
    return [&, Greater](NdVar A, NdVar B, unsigned Bytes) {
      const NdVar Holds = Greater ? S.binary(NdOp::INT_SLESS, B, A, 1)
                                  : S.binary(NdOp::INT_EQUAL, A, B, 1);
      return S.select(Holds,
                      NdVar::cst(~uint64_t{0} >> (64 - 8 * Bytes), Bytes),
                      NdVar::cst(0, Bytes));
    };
  };
  const auto Bitwise = [&](NdOp Opcode, bool Invert) {
    NdVar Halves[2];
    for (bool HighHalf : {false, true}) {
      NdVar V = S.binary(Opcode, Half(RS, HighHalf), Half(RT, HighHalf), 8);
      if (Invert) {
        const NdVar Not = S.makeTemp(8);
        S.emit(NdOp::INT_NOT, Not, {V});
        V = Not;
      }
      Halves[HighHalf] = V;
    }
    return WriteRD(Halves[0], Halves[1]);
  };
  // The interleaving of rs's and rt's lanes of \p Bytes from one half of
  // each: rt's first.
  const auto Interleave = [&](unsigned Bytes, bool HighHalves) {
    const NdVar A = Half(RS, HighHalves), B = Half(RT, HighHalves);
    llvm::SmallVector<NdVar, 16> Lanes;
    for (unsigned I = 0; I < 8 / Bytes; ++I) {
      Lanes.push_back(Lane(B, Bytes, I));
      Lanes.push_back(Lane(A, Bytes, I));
    }
    const unsigned PerHalf = 8 / Bytes;
    return WriteRD(Join(llvm::ArrayRef(Lanes).take_front(PerHalf), Bytes),
                   Join(llvm::ArrayRef(Lanes).drop_front(PerHalf), Bytes));
  };
  // The lanes rd takes, Bytes each, the least significant first: of rt
  // when a pair's first member is 0, of rs when it is 1, by its index over
  // the whole 128 bits.
  const auto Gather = [&](unsigned Bytes,
                          llvm::ArrayRef<std::pair<unsigned, unsigned>> Map) {
    const unsigned PerHalf = 8 / Bytes;
    llvm::SmallVector<NdVar, 16> Lanes;
    for (const auto &[Source, Index] : Map)
      Lanes.push_back(Lane(Half(Source ? RS : RT, Index >= PerHalf), Bytes,
                           Index % PerHalf));
    return WriteRD(Join(llvm::ArrayRef(Lanes).take_front(PerHalf), Bytes),
                   Join(llvm::ArrayRef(Lanes).drop_front(PerHalf), Bytes));
  };
  // Each lane of rt alone, Bytes wide, through \p Map.
  const auto OwnLanes = [&](unsigned Bytes, auto Map) {
    if (RS)
      return false;
    NdVar Halves[2];
    for (bool HighHalf : {false, true}) {
      const NdVar Value = Half(RT, HighHalf);
      llvm::SmallVector<NdVar, 8> Lanes;
      for (unsigned I = 0; I < 8 / Bytes; ++I)
        Lanes.push_back(Map(Lane(Value, Bytes, I), Bytes));
      Halves[HighHalf] = Join(Lanes, Bytes);
    }
    return WriteRD(Halves[0], Halves[1]);
  };
  const auto Ones = [](unsigned Bytes) {
    return Bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * Bytes)) - 1;
  };
  // An addition or subtraction that stays within the lane's range: signed,
  // or unsigned at its maximum or at zero.
  const auto Saturating = [&](NdOp Opcode, bool Signed) {
    return [&, Opcode, Signed](NdVar A, NdVar B, unsigned Bytes) {
      if (!Signed && Opcode == NdOp::INT_SUB)
        return S.select(S.binary(NdOp::INT_LESS, A, B, 1), NdVar::cst(0, Bytes),
                        S.binary(NdOp::INT_SUB, A, B, Bytes));
      const unsigned Wide = 2 * Bytes;
      const NdVar Sum = S.binary(Opcode, S.resize(A, Wide, Signed),
                                 S.resize(B, Wide, Signed), Wide);
      const uint64_t Bits = 8 * Bytes;
      const NdVar Max = NdVar::cst(
          Signed ? (uint64_t{1} << (Bits - 1)) - 1 : Ones(Bytes), Wide);
      NdVar Result = S.select(
          S.binary(Signed ? NdOp::INT_SLESS : NdOp::INT_LESS, Max, Sum, 1), Max,
          Sum);
      if (Signed) {
        const NdVar Min =
            NdVar::cst(Ones(Wide) & ~((uint64_t{1} << (Bits - 1)) - 1), Wide);
        Result =
            S.select(S.binary(NdOp::INT_SLESS, Result, Min, 1), Min, Result);
      }
      return S.resize(Result, Bytes);
    };
  };
  const auto Extreme = [&](bool Greatest) {
    return [&, Greatest](NdVar A, NdVar B, unsigned) {
      const NdVar Less = S.binary(NdOp::INT_SLESS, A, B, 1);
      return Greatest ? S.select(Less, B, A) : S.select(Less, A, B);
    };
  };
  // The magnitude, with the most negative number's taken as the greatest.
  const auto Absolute = [&](NdVar A, unsigned Bytes) {
    const uint64_t Sign = uint64_t{1} << (8 * Bytes - 1);
    const NdVar Negated =
        S.binary(NdOp::INT_SUB, NdVar::cst(0, Bytes), A, Bytes);
    const NdVar Magnitude = S.select(
        S.binary(NdOp::INT_SLESS, A, NdVar::cst(0, Bytes), 1), Negated, A);
    return S.select(S.binary(NdOp::INT_EQUAL, A, NdVar::cst(Sign, Bytes), 1),
                    NdVar::cst(Sign - 1, Bytes), Magnitude);
  };
  const auto Shift = [&](NdOp Opcode, unsigned Amount) {
    return [&, Opcode, Amount](NdVar A, unsigned Bytes) {
      return S.binary(Opcode, A, NdVar::cst(Amount, Bytes), Bytes);
    };
  };
  // The low word of each half of rt shifted by the low five bits of the
  // same half's low word of rs, sign-extended to the half.
  const auto VariableShift = [&](NdOp Opcode) {
    NdVar Halves[2];
    for (bool HighHalf : {false, true}) {
      const NdVar Amount = S.binary(
          NdOp::INT_AND, Lane(Half(RS, HighHalf), 4, 0), NdVar::cst(31, 4), 4);
      Halves[HighHalf] = S.resize(
          S.binary(Opcode, Lane(Half(RT, HighHalf), 4, 0), Amount, 4), 8, true);
    }
    return WriteRD(Halves[0], Halves[1]);
  };
  switch (Op) {
  case SPECIAL:
    // MULT and MULTU that name rd also write it, with LO.
    if ((Fn == 24 || Fn == 25) && RD && !SA)
      return Multiply(false, Fn == 24, false);
    // SYNC.P waits for the instructions before it to complete: SYNC's
    // encoding with its type 16, which orders memory as every SYNC does.
    if (Fn == 15) {
      S.emitIntrinsic(Intrinsic::MIPSSync, {}, {NdVar::cst(SA, 1)});
      return true;
    }
    return false;
  case MMI:
    switch (Fn) {
    case 8: // MMI0
      switch (SA) {
      case 0:
      case 4:
      case 8:
        return Lanewise(SA == 0   ? 4
                        : SA == 4 ? 2
                                  : 1,
                        Arithmetic(NdOp::INT_ADD));
      case 1:
      case 5:
      case 9:
        return Lanewise(SA == 1   ? 4
                        : SA == 5 ? 2
                                  : 1,
                        Arithmetic(NdOp::INT_SUB));
      case 2:
      case 6:
      case 10:
        return Lanewise(SA == 2 ? 4 : SA == 6 ? 2 : 1, Compare(true));
      case 3:
      case 7:
        return Lanewise(SA == 3 ? 4 : 2, Extreme(true)); // PMAXW, PMAXH
      case 16:
      case 17:
      case 20:
      case 21:
      case 24:
      case 25: // PADDS and PSUBS of words, halfwords and bytes
        return Lanewise(
            SA < 20   ? 4
            : SA < 24 ? 2
                      : 1,
            Saturating(SA & 1 ? NdOp::INT_SUB : NdOp::INT_ADD, true));
      case 23: // PPACH
        return Gather(
            2,
            {{0, 0}, {0, 2}, {0, 4}, {0, 6}, {1, 0}, {1, 2}, {1, 4}, {1, 6}});
      case 27: // PPACB
        return Gather(1, {{0, 0},
                          {0, 2},
                          {0, 4},
                          {0, 6},
                          {0, 8},
                          {0, 10},
                          {0, 12},
                          {0, 14},
                          {1, 0},
                          {1, 2},
                          {1, 4},
                          {1, 6},
                          {1, 8},
                          {1, 10},
                          {1, 12},
                          {1, 14}});
      case 18:
        return Interleave(4, false); // PEXTLW
      case 19: {                     // PPACW
        const NdVar Low128 = S.binary(NdOp::CONCAT, Lane(Half(RT, true), 4, 0),
                                      Lane(Half(RT, false), 4, 0), 8);
        const NdVar High128 = S.binary(NdOp::CONCAT, Lane(Half(RS, true), 4, 0),
                                       Lane(Half(RS, false), 4, 0), 8);
        return WriteRD(Low128, High128);
      }
      case 22:
        return Interleave(2, false); // PEXTLH
      case 26:
        return Interleave(1, false); // PEXTLB
      default:
        return false;
      }
    case 40: // MMI1
      switch (SA) {
      case 2:
      case 6:
      case 10:
        return Lanewise(SA == 2 ? 4 : SA == 6 ? 2 : 1, Compare(false));
      case 18:
        return Interleave(4, true); // PEXTUW
      case 22:
        return Interleave(2, true); // PEXTUH
      case 26:
        return Interleave(1, true); // PEXTUB
      case 1:
      case 5: // PABSW, PABSH
        return OwnLanes(SA == 1 ? 4 : 2, Absolute);
      case 3:
      case 7:
        return Lanewise(SA == 3 ? 4 : 2, Extreme(false)); // PMINW, PMINH
      case 16:
      case 17:
      case 20:
      case 21:
      case 24:
      case 25: // PADDU and PSUBU of words, halfwords and bytes
        return Lanewise(
            SA < 20   ? 4
            : SA < 24 ? 2
                      : 1,
            Saturating(SA & 1 ? NdOp::INT_SUB : NdOp::INT_ADD, false));
      default:
        return false;
      }
    case 9: // MMI2
      switch (SA) {
      case 14: // PCPYLD
        return WriteRD(Half(RT, false), Half(RS, false));
      case 2:
        return VariableShift(NdOp::INT_LEFT); // PSLLVW
      case 3:
        return VariableShift(NdOp::INT_RIGHT); // PSRLVW
      case 8:
      case 9: // PMFHI and PMFLO: the 128-bit HI or LO, pipeline 1's above.
        if (RS || RT)
          return false;
        return WriteRD(SA == 8 ? High(false) : Low(false),
                       SA == 8 ? High(true) : Low(true));
      case 10: // PINTH
        return Gather(
            2,
            {{0, 0}, {1, 4}, {0, 1}, {1, 5}, {0, 2}, {1, 6}, {0, 3}, {1, 7}});
      case 26: // PEXEH
        return !RS && Gather(2, {{0, 2},
                                 {0, 1},
                                 {0, 0},
                                 {0, 3},
                                 {0, 6},
                                 {0, 5},
                                 {0, 4},
                                 {0, 7}});
      case 27: // PREVH
        return !RS && Gather(2, {{0, 3},
                                 {0, 2},
                                 {0, 1},
                                 {0, 0},
                                 {0, 7},
                                 {0, 6},
                                 {0, 5},
                                 {0, 4}});
      case 30: // PEXEW
        return !RS && Gather(4, {{0, 2}, {0, 1}, {0, 0}, {0, 3}});
      case 18:
        return Bitwise(NdOp::INT_AND, false);
      case 19:
        return Bitwise(NdOp::INT_XOR, false);
      case 31: { // PROT3W
        if (RS)
          return false;
        const NdVar Low = Half(RT, false), High = Half(RT, true);
        return WriteRD(
            S.binary(NdOp::CONCAT, Lane(High, 4, 0), Lane(Low, 4, 1), 8),
            S.binary(NdOp::CONCAT, Lane(High, 4, 1), Lane(Low, 4, 0), 8));
      }
      default:
        return false;
      }
    case 41: // MMI3
      switch (SA) {
      case 14: // PCPYUD
        return WriteRD(Half(RS, true), Half(RT, true));
      case 3:
        return VariableShift(NdOp::INT_ASHR); // PSRAVW
      case 8:
      case 9: { // PMTHI and PMTLO
        if (RT || RD)
          return false;
        const bool ToHigh = SA == 8;
        S.emit(NdOp::COPY, ToHigh ? High(false) : Low(false),
               {Half(RS, false)});
        S.emit(NdOp::COPY, ToHigh ? High(true) : Low(true), {Half(RS, true)});
        return true;
      }
      case 10: // PINTEH
        return Gather(
            2,
            {{0, 0}, {1, 0}, {0, 2}, {1, 2}, {0, 4}, {1, 4}, {0, 6}, {1, 6}});
      case 26: // PEXCH
        return !RS && Gather(2, {{0, 0},
                                 {0, 2},
                                 {0, 1},
                                 {0, 3},
                                 {0, 4},
                                 {0, 6},
                                 {0, 5},
                                 {0, 7}});
      case 30: // PEXCW
        return !RS && Gather(4, {{0, 0}, {0, 2}, {0, 1}, {0, 3}});
      case 18:
        return Bitwise(NdOp::INT_OR, false);
      case 19:
        return Bitwise(NdOp::INT_OR, true);
      case 27: { // PCPYH
        if (RS)
          return false;
        NdVar Halves[2];
        for (bool HighHalf : {false, true}) {
          const NdVar First = Lane(Half(RT, HighHalf), 2, 0);
          const NdVar Lanes[4] = {First, First, First, First};
          Halves[HighHalf] = Join(Lanes, 2);
        }
        return WriteRD(Halves[0], Halves[1]);
      }
      default:
        return false;
      }
    case 4: { // PLZCW: the leading bits equal to the sign of each low
              // word of rs, the sign itself left out.
      if (RT || SA)
        return false;
      NdVar Counts[2];
      for (unsigned I = 0; I < 2; ++I) {
        const NdVar Word = Lane(Half(RS, false), 4, I);
        const NdVar Rest =
            S.binary(NdOp::INT_XOR, Word,
                     S.binary(NdOp::INT_ASHR, Word, NdVar::cst(1, 4), 4), 4);
        const NdVar Leading = S.makeTemp(4);
        S.emit(NdOp::LZCOUNT, Leading, {Rest});
        Counts[I] = S.binary(NdOp::INT_SUB, Leading, NdVar::cst(1, 4), 4);
      }
      if (RD)
        S.write(RD, S.binary(NdOp::CONCAT, Counts[1], Counts[0], 8));
      return true;
    }
    case 52:
    case 54:
    case 55:
    case 60:
    case 62:
    case 63: { // PSLL, PSRL and PSRA of halfwords and of words by sa
      const bool Word = Fn >= 60;
      const NdOp Opcode = (Fn & 3) == 0   ? NdOp::INT_LEFT
                          : (Fn & 3) == 2 ? NdOp::INT_RIGHT
                                          : NdOp::INT_ASHR;
      return OwnLanes(Word ? 4 : 2, Shift(Opcode, Word ? SA : SA & 15));
    }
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
  case COP1:
    return liftR5900Float(S, Word);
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

bool MIPSLifter::liftR5900Float(State &S, uint32_t Word) const {
  using namespace mips::r5900;
  const unsigned Op = Word >> 26, RS = Word >> 21 & 31, RT = Word >> 16 & 31,
                 FS = Word >> 11 & 31, FD = Word >> 6 & 31, Fn = Word & 63;
  // Its 32 floating registers hold single precision each: the low words of
  // the FPR slots.
  const auto FPR = [](unsigned Register) {
    return NdVar::reg(mipsreg::w(Register), 4);
  };
  const auto Store = [&](unsigned Register, NdVar Value) {
    S.emit(NdOp::COPY, FPR(Register), {Value});
  };
  if (Op == LWC1 || Op == SWC1) {
    const NdVar Address =
        S.binary(NdOp::INT_ADD, S.read(RS),
                 NdVar::cst(uint64_t(int64_t(int16_t(Word))), S.Width));
    if (!Address.isConst() || (Address.Offset & 3))
      S.emitIntrinsic(Intrinsic::RequireAligned, {},
                      {S.resize(Address, 8), NdVar::scalar(4, 8)});
    if (Op == SWC1) {
      S.emit(NdOp::STORE, {}, {Address, FPR(RT)});
    } else {
      const NdVar Value = S.makeTemp(4);
      S.emit(NdOp::LOAD, Value, {Address});
      Store(RT, Value);
    }
    return true;
  }
  if (Op != COP1)
    return false;
  // MFC1 and MTC1 move the bits; CFC1 and CTC1 reach FCSR, which the lifter
  // keeps only as the condition its comparisons write.
  if (RS == 0 || RS == 4) {
    if (Word & 0x7ff)
      return false;
    if (RS == 4)
      Store(FS, S.read(RT, 4));
    else if (RT)
      S.write(RT, FPR(FS));
    return true;
  }
  const NdVar Condition = NdVar::reg(mipsreg::FPCondition, 1);
  if (RS == 16) {
    switch (Fn) {
    case 5: // ABS.S, NEG.S and MOV.S change no bit but the sign.
    case 6:
    case 7: {
      if (RT)
        return false;
      NdVar Value = FPR(FS);
      if (Fn == 5)
        Value = S.binary(NdOp::INT_AND, Value, NdVar::cst(0x7fffffff, 4), 4);
      else if (Fn == 7)
        Value = S.binary(NdOp::INT_XOR, Value, NdVar::cst(0x80000000, 4), 4);
      Store(FD, Value);
      return true;
    }
    case 48: // C.F.S: never true.
      if (FD)
        return false;
      S.emit(NdOp::COPY, Condition, {NdVar::cst(0, 1)});
      return true;
    default:
      break;
    }
  }
  const auto Form = mips::r5900FloatWordForm(Word);
  if (!Form)
    return false;
  llvm::SmallVector<NdVar, 3> Inputs;
  if (Form->ReadsFS)
    Inputs.push_back(FPR(FS));
  if (Form->ReadsFT)
    Inputs.push_back(FPR(RT));
  const NdVar Accumulator = NdVar::reg(mipsreg::FPAccumulator, 4);
  if (Form->ReadsAccumulator)
    Inputs.push_back(Accumulator);
  const NdVar Result = S.makeTemp(Form->resultBytes());
  if (Inputs.size() == 1)
    S.emitIntrinsic(Form->Id, Result, {Inputs[0]});
  else if (Inputs.size() == 2)
    S.emitIntrinsic(Form->Id, Result, {Inputs[0], Inputs[1]});
  else
    S.emitIntrinsic(Form->Id, Result, {Inputs[0], Inputs[1], Inputs[2]});
  if (Form->WritesCondition)
    S.emit(NdOp::COPY, Condition, {Result});
  else if (Form->WritesAccumulator)
    S.emit(NdOp::COPY, Accumulator, {Result});
  else
    Store(FD, Result);
  return true;
}

} // namespace neverd
