//===- MIPSLiftR6.cpp - MIPS32/64 Release 6 encodings -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ArchSupport.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.h"
#include "neverd/lift/MIPS/MIPSLifter.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/Support/MathExtras.h"

namespace neverd {

bool MIPSLifter::isR6Compact(uint32_t Word) {
  const unsigned Op = Word >> 26;
  switch (Op) {
  case 6:
  case 7:
  case 22:
  case 23:
    return ((Word >> 16) & 31) != 0;
  case 8:
  case 24:
  case 50:
  case 54:
  case 58:
  case 62:
    return true;
  default:
    return false;
  }
}

MIPSLifter::Encoding MIPSLifter::release6Encoding(uint32_t Word) const {
  const unsigned Op = Word >> 26, Fn = Word & 63, RT = (Word >> 16) & 31;
  // Reused majors must never enter the pre-r6 HI/LO, merge-load, COP1 or
  // branch-likely handlers. Only shared encodings are dispatched to that ISA.
  if (Op == 17 && (((Word >> 21) & 31) == 9 || ((Word >> 21) & 31) == 13))
    return Encoding{Word, 4}; // BC1EQZ/BC1NEZ have a physical delay slot.
  if (Op == 0 && Fn == 9) {
    if (((Word >> 11) & 31) == 0)
      Word = (Word & ~63u) | 8; // R6 JR is JALR zero,rs.
    return Encoding{Word, 4};
  }
  if ((Op == 1 &&
       (RT <= 1 || ((RT == 16 || RT == 17) && ((Word >> 21) & 31) == 0))) ||
      (Op >= 2 && Op <= 5) || ((Op == 6 || Op == 7) && !RT))
    return Encoding{Word, 4};
  if (Op == 0 && (Fn <= 4 || Fn == 6 || Fn == 7 || Fn == 15 || Fn == 20 ||
                  Fn == 22 || Fn == 23 || (Fn >= 32 && Fn <= 47) || Fn >= 56))
    return Encoding{Word};
  // AUI with $zero as its base is LUI and has the same word result.
  if (Op == 15 && !(Word & 0x03e00000))
    return Encoding{Word};
  if ((Op >= 9 && Op <= 14) || Op == 25 || Op == 32 || Op == 33 || Op == 35 ||
      Op == 36 || Op == 37 || Op == 39 || Op == 40 || Op == 41 || Op == 43 ||
      Op == 55 || Op == 63)
    return Encoding{Word};
  return Encoding{.Word = Word, .R6 = true};
}

uint64_t MIPSLifter::r6BranchTarget(uint32_t Word, uint64_t PC,
                                    unsigned Size) const {
  const unsigned Op = Word >> 26;
  const int64_t Offset = Op == 50 || Op == 58   ? llvm::SignExtend64<26>(Word)
                         : Op == 54 || Op == 62 ? llvm::SignExtend64<21>(Word)
                                                : int16_t(Word);
  const uint64_t Address =
      PC + Size + Offset * (Mode == InstructionMode::MicroMIPS ? 2 : 4);
  return isMIPS64(Target) ? Address : uint32_t(Address);
}

bool MIPSLifter::isR6ConditionalCompact(uint32_t Branch) {
  const unsigned Op = Branch >> 26;
  return isR6Compact(Branch) && Op != 50 && Op != 58 &&
         !((Op == 54 || Op == 62) && !(Branch & 0x03e00000));
}

std::optional<bool>
MIPSLifter::r6ForbiddenFollower(llvm::ArrayRef<uint8_t> Code, bool Little) {
  if (Code.size() < 4)
    return std::nullopt;
  const auto Branch = readTargetEndian<uint32_t>(Code.data(), Little);
  if (!isR6ConditionalCompact(Branch))
    return false;
  if (Code.size() < 8)
    return std::nullopt;
  const auto Next = readTargetEndian<uint32_t>(Code.data() + 4, Little);
  const unsigned Op = Next >> 26, RT = (Next >> 16) & 31,
                 RS = (Next >> 21) & 31;
  return isR6Compact(Next) || (Op >= 2 && Op <= 7) ||
         (Op == 0 && (Next & 63) == 9) ||
         (Op == 1 && (RT <= 1 || ((RT == 16 || RT == 17) && !RS))) ||
         ((Op == 17 || Op == 18) && (RS == 9 || RS == 13)) || Next == 0x140 ||
         Next == 0x42000018 || Next == 0x42000058 || Next == 0x4200001f ||
         (Next & 0xffe0003f) == 0x42000020;
}

bool MIPSLifter::liftR6Compact(State &S, uint32_t Word,
                               bool ForbiddenFollower) const {
  const unsigned Op = Word >> 26, RS = (Word >> 21) & 31,
                 RT = (Word >> 16) & 31;
  const bool Indirect = (Op == 54 || Op == 62) && !RS;
  const auto Zero = NdVar::cst(0, S.Width);
  NdVar TargetValue;
  if (Indirect) {
    // JRC and JALRC sample the callable register before a possible link write.
    TargetValue = S.makeTemp(S.Width);
    const int16_t Offset = int16_t(Word);
    if (Offset)
      S.emit(NdOp::INT_ADD, TargetValue,
             {S.read(RT), NdVar::cst(int64_t(Offset), S.Width)});
    else
      S.emit(NdOp::COPY, TargetValue, {S.read(RT)});
  } else
    TargetValue = NdVar::cst(r6BranchTarget(Word, S.Addr, S.InsnSize), S.Width);
  const auto Next = NdVar::cst(S.Width == 4 ? uint32_t(S.Addr + S.InsnSize)
                                            : S.Addr + S.InsnSize,
                               S.Width);
  std::optional<NdVar> Predicate;
  bool Link = Op == 58 || (Indirect && Op == 62);
  if (Op == 54 || Op == 62) {
    if (!Indirect)
      Predicate = S.binary(Op == 54 ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL,
                           S.read(RS), Zero, 1);
  } else if (Op == 8 || Op == 24) {
    const bool Equal = Op == 8;
    if (RS >=
        RT) { // BOVC / BNVC: either invalid word input also counts as overflow.
      const auto A = S.read(RS, 4), B = S.read(RT, 4);
      const auto Sum =
          S.binary(NdOp::INT_ADD, S.resize(A, 8, true), S.resize(B, 8, true));
      auto Overflow = S.binary(NdOp::INT_NOTEQUAL, Sum,
                               S.resize(S.resize(Sum, 4), 8, true), 1);
      if (S.Width == 8)
        for (auto R : {RS, RT})
          Overflow = S.binary(NdOp::BOOL_OR, Overflow,
                              S.binary(NdOp::INT_NOTEQUAL, S.read(R),
                                       S.resize(S.read(R, 4), 8, true), 1),
                              1);
      Predicate = S.binary(Equal ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
                           Overflow, NdVar::cst(0, 1), 1);
    } else {
      Link = !RS;
      Predicate = S.binary(Equal ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL,
                           S.read(RS), S.read(RT), 1);
    }
  } else if (Op == 6 || Op == 7 || Op == 22 || Op == 23) {
    if (!RS || RS == RT) {
      Link = Op == 6 || Op == 7;
      const bool Less = (Op & 1) != 0;
      const auto V = S.read(RT);
      if (!RS)
        Predicate = Less ? S.binary(NdOp::INT_SLESS, Zero, V, 1)
                         : S.binary(NdOp::INT_SLESSEQUAL, V, Zero, 1);
      else
        Predicate = Less ? S.binary(NdOp::INT_SLESS, V, Zero, 1)
                         : S.binary(NdOp::INT_SLESSEQUAL, Zero, V, 1);
    } else {
      const bool Signed = Op >= 22;
      Predicate = (Op & 1) ? S.binary(Signed ? NdOp::INT_SLESS : NdOp::INT_LESS,
                                      S.read(RS), S.read(RT), 1)
                           : S.binary(Signed ? NdOp::INT_SLESSEQUAL
                                             : NdOp::INT_LESSEQUAL,
                                      S.read(RT), S.read(RS), 1);
    }
  }
  if (Link && Predicate && RT == 31)
    return false; // conditional link must be restartable
  if (Link)
    S.write(31, NdVar::cst(Next.Offset | (Mode == InstructionMode::MicroMIPS),
                           S.Width));
  if (ForbiddenFollower)
    S.emitIntrinsic(Intrinsic::MIPSRequireTakenBranch, {}, {*Predicate});
  if (Link) {
    if (Predicate)
      S.emit(
          NdOp::COND_BR, {},
          {Next, S.binary(NdOp::INT_EQUAL, *Predicate, NdVar::cst(0, 1), 1)});
    S.emit(Indirect ? NdOp::INDIR_CALL : NdOp::CALL,
           NdVar::reg(mipsreg::V0, S.Width), {TargetValue});
  } else if (Predicate) {
    S.emit(NdOp::COND_BR, {}, {TargetValue, *Predicate});
  } else {
    S.emit(!Indirect            ? NdOp::BRANCH
           : Word == 0xd81f0000 ? NdOp::RETURN
                                : NdOp::INDIR_BR,
           {}, {TargetValue});
  }
  return true;
}

bool MIPSLifter::liftScalarFloat(State &S, uint32_t Word) const {
  const size_t Before = S.Ops.size();
  bool Odd = false;
  if (!liftScalarFloatOperation(S, Word, Odd))
    return false;
  if (!EvenFPRsOnly || !Odd)
    return true;
  // An odd-numbered FPR of FPXX code is a register of its own under FR=1
  // and the upper half of a pair under FR=0: its meaning is the mode's.
  S.Ops.resize(Before);
  return false;
}

bool MIPSLifter::liftScalarFloatOperation(State &S, uint32_t Word,
                                          bool &Odd) const {
  const unsigned Op = Word >> 26, Fmt = Word >> 21 & 31, FT = Word >> 16 & 31,
                 FS = Word >> 11 & 31, FD = Word >> 6 & 31, Fn = Word & 63;
  const auto FPR = [&Odd](unsigned R, uint16_t Bytes) {
    Odd |= (R & 1) != 0;
    return NdVar::reg(mipsreg::w(R), Bytes);
  };
  const auto ReadFPR = [&](unsigned R, uint16_t Bytes) {
    return FP32Registers && Bytes == 8
               ? S.binary(NdOp::CONCAT, FPR(R + 1, 4), FPR(R, 4), 8)
               : FPR(R, Bytes);
  };
  const auto StoreFPR = [&](unsigned R, NdVar Value,
                            std::optional<NdVar> Predicate = std::nullopt) {
    if (FP32Registers) {
      // FR=0 stores only the architectural word of each FPR. Snapshot the
      // selected double before either member of an overlapping pair changes.
      if (Predicate)
        Value = S.select(*Predicate, Value, ReadFPR(R, Value.Size));
      if (Value.Size == 8) {
        const auto High = S.makeTemp(4);
        S.emit(NdOp::SUBBYTES, High, {Value, NdVar::cst(4, 4)});
        S.emit(NdOp::COPY, FPR(R, 4), {S.resize(Value, 4)});
        S.emit(NdOp::COPY, FPR(R + 1, 4), {High});
      } else
        S.emit(NdOp::COPY, FPR(R, 4), {Value});
      return;
    }
    const bool Word = Value.Size == 4;
    // StoreFPR(S/W) leaves the high 32 bits unpredictable even when a
    // previous DMTC1 defined them. MTHC1 can define them subsequently.
    if (Word) {
      auto Unknown = S.makeTemp(S.Width);
      S.emitIntrinsic(Intrinsic::MIPSUnpredictable, Unknown);
      Value = S.binary(NdOp::CONCAT, S.resize(Unknown, 4), Value, 8);
    }
    if (Predicate) {
      if (Word) {
        // Transport an unpredictable upper word without observing it. SELECT
        // requires a known chosen value in strict concrete evaluation.
        const auto Mask =
            S.binary(NdOp::INT_SUB, NdVar::cst(0, 8), S.resize(*Predicate, 8));
        const auto Inverse =
            S.binary(NdOp::INT_XOR, Mask, NdVar::cst(UINT64_MAX, 8));
        Value = S.binary(NdOp::INT_OR, S.binary(NdOp::INT_AND, Value, Mask),
                         S.binary(NdOp::INT_AND, FPR(R, 8), Inverse));
      } else
        Value = S.select(*Predicate, Value, FPR(R, 8));
    }
    S.emit(NdOp::COPY, FPR(R, 8), {Value});
  };
  const bool Indexed =
      ISARevision != 6 && Op == 19 &&
      (Fn == 0 || Fn == 1 || Fn == 5 || Fn == 8 || Fn == 9 || Fn == 13);
  if (Indexed || Op == 49 || Op == 53 || Op == 57 || Op == 61) {
    const bool Store = (Indexed ? Fn : Op) & 8;
    if (Indexed && ((Store ? FD : FS) || (FP32Registers && (Fn & 4))))
      return false;
    const unsigned Bytes = Indexed ? (Fn & 1 ? 8 : 4) : (Op & 4 ? 8 : 4);
    const unsigned Register = Indexed ? (Store ? FS : FD) : FT;
    if (FP32Registers && Bytes == 8 && (Register & 1))
      return false;
    auto Address = S.binary(
        NdOp::INT_ADD, S.read(Fmt),
        Indexed ? S.read(FT) : NdVar::cst(int64_t(int16_t(Word)), S.Width));
    if (Indexed && (Fn & 4)) // LUXC1/SUXC1 ignore the low three address bits.
      Address =
          S.binary(NdOp::INT_AND, Address, NdVar::cst(~uint64_t(7), S.Width));
    else if (ISARevision != 6)
      S.emitIntrinsic(Intrinsic::RequireAligned, {},
                      {S.resize(Address, 8), NdVar::scalar(Bytes, 8)});
    if (Store)
      S.emit(NdOp::STORE, {}, {Address, ReadFPR(Register, Bytes)});
    else {
      auto Value = S.makeTemp(Bytes);
      S.emit(NdOp::LOAD, Value, {Address});
      StoreFPR(Register, Value);
    }
    return true;
  }
  if (ISARevision != 6 && Op == 0 && Fn == 1 && !FD && !(FT & 2)) {
    const auto Control = S.floatConditions(HistoricalISA != 0);
    const auto Bit =
        S.binary(NdOp::INT_AND, Control, NdVar::cst(1u << (FT >> 2), 4));
    const auto Taken = S.binary(FT & 1 ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
                                Bit, NdVar::cst(0, 4), 1);
    S.write(FS, S.select(Taken, S.read(Fmt), S.read(FS)));
    return true;
  }
  if (Op != 17 && (Op != 19 || ISARevision == 6))
    return false;
  if (ISARevision == 6 && Mode == InstructionMode::MicroMIPS &&
      (Fmt == 9 || Fmt == 13)) {
    const auto Bit = S.binary(NdOp::INT_AND, FPR(FT, 4), NdVar::cst(1, 4));
    const auto Taken = S.binary(Fmt == 9 ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL,
                                Bit, NdVar::cst(0, 4), 1);
    S.emit(
        NdOp::COND_BR, {},
        {NdVar::cst(r6BranchTarget(Word, S.Addr, S.InsnSize), S.Width), Taken});
    return true;
  }
  if (Op == 17 && Fmt < 8) {
    if ((Word & 0x7ff) || ((Fmt == 1 || Fmt == 5) && S.Width != 8))
      return false;
    if (FP32Registers && (Fmt & 1) && (FS & 1))
      return false;
    switch (Fmt) {
    case 0:
    case 1:
    case 3: { // MFC1, DMFC1, MFHC1
      auto Value = ReadFPR(FS, Fmt == 0 ? 4 : 8);
      if (Fmt == 3) {
        Value = S.makeTemp(4);
        S.emit(NdOp::SUBBYTES, Value, {ReadFPR(FS, 8), NdVar::cst(4, 4)});
      }
      if (FT)
        S.write(FT, Value);
      else
        S.emit(NdOp::NOP, {}, {}); // Move into the hardwired zero register.
      return true;
    }
    case 2:   // CFC1
    case 6: { // CTC1
      const bool Write = Fmt == 6;
      if (!mips::scalarFPControlSelector(FS, Write))
        return false;
      const auto Selector = NdVar::cst(FS, 1);
      if (Write)
        S.emitIntrinsic(Intrinsic::MIPSWriteFPControl, {},
                        {Selector, S.read(FT, 4)});
      else {
        const auto Value = S.makeTemp(4);
        S.emitIntrinsic(Intrinsic::MIPSReadFPControl, Value, {Selector});
        if (FT)
          S.write(FT, Value);
      }
      return true;
    }
    case 4:
    case 5: // MTC1, DMTC1
      StoreFPR(FS, S.read(FT, Fmt == 4 ? 4 : 8));
      return true;
    case 7: // MTHC1 preserves the low word.
      StoreFPR(FS, S.binary(NdOp::CONCAT, S.read(FT, 4), FPR(FS, 4), 8));
      return true;
    default:
      return false;
    }
  }
  if (const auto Id =
          mips::scalarFPArithmetic(Word, ISARevision, FP32Registers)) {
    const auto &F = mips::scalarFPOperation(*Id);
    if (FP32Registers &&
        ((F.InputBytes == 8 && ((FS & 1) || (F.Arity >= 2 && (FT & 1)) ||
                                (F.Arity == 3 && (Fmt & 1)))) ||
         (F.OutputBytes == 8 && (FD & 1))))
      return false;
    const auto X = ReadFPR(FS, F.InputBytes);
    if (F.writesCondition()) {
      S.emitIntrinsic(*Id, {},
                      {NdVar::cst(FD >> 2, 1), X, ReadFPR(FT, F.InputBytes)});
      return true;
    }
    const auto Out = S.makeTemp(F.OutputBytes);
    if (F.Arity == 3)
      S.emitIntrinsic(*Id, Out,
                      {ReadFPR(Op == 19 ? Fmt : FD, F.InputBytes), X,
                       ReadFPR(FT, F.InputBytes)});
    else if (F.Arity == 2)
      S.emitIntrinsic(*Id, Out, {X, ReadFPR(FT, F.InputBytes)});
    else
      S.emitIntrinsic(*Id, Out, {X});
    StoreFPR(FD, Out);
    return true;
  }
  if (ISARevision != 6 && !FP32Registers) {
    const auto Half = [&](NdVar V, bool Upper) {
      if (!Upper)
        return S.resize(V, 4);
      const auto Result = S.makeTemp(4);
      S.emit(NdOp::SUBBYTES, Result, {V, NdVar::cst(4, 4)});
      return Result;
    };
    if (Op == 19 && Fn == 30) { // ALNV.PS
      const auto Offset =
          S.binary(NdOp::INT_AND, S.read(Fmt), NdVar::cst(7, S.Width));
      const auto Bad =
          S.binary(NdOp::INT_NOTEQUAL,
                   S.binary(NdOp::INT_AND, Offset, NdVar::cst(3, S.Width)),
                   NdVar::cst(0, S.Width), 1);
      const auto A = FPR(FS, 8), B = FPR(FT, 8);
      const auto Merged =
          S.binary(NdOp::CONCAT, Half(archLittleEndian(Target) ? B : A, false),
                   Half(archLittleEndian(Target) ? A : B, true), 8);
      const auto Value =
          S.select(S.binary(NdOp::INT_EQUAL, Offset, NdVar::cst(0, S.Width), 1),
                   A, Merged);
      const auto Guard = [&](NdVar Lane) {
        const auto Result = S.makeTemp(Lane.Size);
        S.emitIntrinsic(Intrinsic::MIPSExtractResult, Result, {Bad, Lane});
        return Result;
      };
      StoreFPR(FD, isMIPS64(Target)
                       ? Guard(Value)
                       : S.binary(NdOp::CONCAT, Guard(Half(Value, true)),
                                  Guard(Half(Value, false)), 8));
      return true;
    }
    if (Op == 17 && Fmt == 16 && Fn == 38) { // CVT.PS.S is a bit merge.
      StoreFPR(FD, S.binary(NdOp::CONCAT, FPR(FS, 4), FPR(FT, 4), 8));
      return true;
    }
    if (Op == 17 && Fmt == 22) {
      const auto X = FPR(FS, 8), Y = FPR(FT, 8);
      if ((Fn == 32 || Fn == 40) && !FT) { // CVT.S.PU / CVT.S.PL
        StoreFPR(FD, Half(X, Fn == 32));
        return true;
      }
      if (Fn >= 44 && Fn <= 47) { // PLL / PLU / PUL / PUU
        StoreFPR(FD,
                 S.binary(NdOp::CONCAT, Half(X, Fn & 2), Half(Y, Fn & 1), 8));
        return true;
      }
      if (Fn == 17 && !(FT & 6)) { // MOVF/T.PS selects each lane separately.
        const auto Control = S.floatConditions(HistoricalISA != 0);
        const auto Lane = [&](unsigned I) {
          const auto Bit = S.binary(NdOp::INT_AND, Control,
                                    NdVar::cst(1u << ((FT >> 2) + I), 4));
          const auto Taken =
              S.binary(FT & 1 ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL, Bit,
                       NdVar::cst(0, 4), 1);
          return S.select(Taken, Half(X, I), Half(FPR(FD, 8), I));
        };
        StoreFPR(FD, S.binary(NdOp::CONCAT, Lane(1), Lane(0), 8));
        return true;
      }
      if (Fn == 18 || Fn == 19) { // MOVZ/N.PS
        const auto Taken =
            S.binary(Fn == 18 ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL,
                     S.read(FT), NdVar::cst(0, S.Width), 1);
        StoreFPR(FD, X, Taken);
        return true;
      }
      if (Fn == 6 && !FT) {
        StoreFPR(FD, X);
        return true;
      }
      return false;
    }
  }
  if (Op != 17 || (Fmt != 16 && Fmt != 17))
    return false;
  const uint16_t Bytes = Fmt == 16 ? 4 : 8;
  if (FP32Registers && Bytes == 8 && ((FS | FD) & 1))
    return false;
  const auto X = ReadFPR(FS, Bytes), Z = NdVar::cst(0, Bytes);
  const auto Sign = uint64_t{1} << (8 * Bytes - 1);
  if (ISARevision != 6) {
    if (Fn == 17 && !(FT & 2)) { // MOVF/T.fmt
      const auto Control = S.floatConditions(HistoricalISA != 0);
      const auto Bit =
          S.binary(NdOp::INT_AND, Control, NdVar::cst(1u << (FT >> 2), 4));
      const auto Taken = S.binary(FT & 1 ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
                                  Bit, NdVar::cst(0, 4), 1);
      StoreFPR(FD, X, Taken);
      return true;
    }
    if (Fn == 18 || Fn == 19) { // MOVZ/N.fmt tests a GPR, not an FPR.
      const auto Taken =
          S.binary(Fn == 18 ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL, S.read(FT),
                   NdVar::cst(0, S.Width), 1);
      StoreFPR(FD, X, Taken);
      return true;
    }
    if (Fn != 6 || FT)
      return false;
    StoreFPR(FD, X); // MOV.fmt does not modify FCSR, even for signaling NaNs.
    return true;
  }
  if (Fn == 16 || Fn == 20 || Fn == 23) {
    const auto Y = ReadFPR(FT, Bytes);
    const auto Predicate = Fn == 16 ? FPR(FD, Bytes) : Y;
    const auto Bit = S.binary(NdOp::INT_AND, Predicate, NdVar::cst(1, Bytes));
    const auto Set = S.binary(NdOp::INT_NOTEQUAL, Bit, Z, 1);
    StoreFPR(FD, Fn == 16   ? S.select(Set, Y, X)
                 : Fn == 20 ? S.select(Set, Z, X)
                            : S.select(Set, X, Z));
    return true;
  }
  if (FT)
    return false;
  if (Fn == 5 || Fn == 6 || Fn == 7) {
    // Release 6 mandates ABS2008: ABS and NEG are non-arithmetic bit moves.
    StoreFPR(FD, Fn == 6 ? X
                         : S.binary(Fn == 5 ? NdOp::INT_AND : NdOp::INT_XOR, X,
                                    NdVar::cst(Fn == 5 ? ~Sign : Sign, Bytes)));
    return true;
  }
  if (Fn != 27)
    return false;
  StoreFPR(FD, S.floatClass(X));
  return true;
}

bool MIPSLifter::liftRelease6(State &S, uint32_t Word) const {
  const unsigned Op = Word >> 26, RS = (Word >> 21) & 31,
                 RT = (Word >> 16) & 31;
  const unsigned RD = (Word >> 11) & 31, SA = (Word >> 6) & 31, Fn = Word & 63;
  const bool Wide = S.Width == 8;

  if (Op == 17 || Op == 49 || Op == 53 || Op == 57 || Op == 61)
    return liftScalarFloat(S, Word);
  if (Op == 15 || (Op == 29 && Wide && RS) ||
      (Op == 1 && Wide && (RT == 6 || RT == 30))) {
    const unsigned Shift = Op != 1 ? 16 : RT == 6 ? 32 : 48;
    const uint16_t Bytes = Op == 15 ? 4 : 8;
    S.write(
        Op == 1 ? RS : RT,
        S.binary(NdOp::INT_ADD, S.read(RS, Bytes),
                 NdVar::cst(uint64_t(int64_t(int16_t(Word))) << Shift, Bytes)));
    return true;
  }
  if (Op == 59) { // PCREL
    const unsigned Kind = (Word >> 19) & 3;
    uint64_t Address = S.Addr;
    if (Mode == InstructionMode::MicroMIPS && Kind < 3)
      Address &= ~uint64_t(3);
    unsigned Bytes = 0;
    if (Kind < 3) {
      if (Kind == 2 && !Wide)
        return false;
      Address += llvm::SignExtend64<19>(Word) * 4;
      Bytes = Kind ? 4 : 0;
    } else if (((Word >> 18) & 7) == 6 && Wide) {
      Address = (Address & ~uint64_t(7)) + llvm::SignExtend64<18>(Word) * 8;
      Bytes = 8;
    } else if (RT == 30 || RT == 31) {
      Address += int64_t(int16_t(Word)) * 65536;
      if (RT == 31)
        Address &= ~uint64_t(0xffff);
    } else
      return false;
    NdVar Value = NdVar::cst(Wide ? Address : uint32_t(Address), S.Width);
    if (Bytes) {
      const auto Loaded = S.makeTemp(Bytes);
      S.emit(NdOp::LOAD, Loaded, {Value});
      Value = Loaded;
    }
    S.write(RS, Value, Kind != 2);
    return true;
  }
  if (Op == 16 || (Op == 31 && (Fn == 0x25 || Fn == 0x35 || Fn == 0x3b)))
    return liftSystem(S, Word);
  if (Op == 31) {
    if (const auto R = mips::r6Reservation(Word)) {
      if (R->ElementBytes > S.Width ||
          (!R->Store && R->Paired && RT && RT == RD))
        return false;
      auto Address = S.read(RS);
      if (!R->Paired) {
        const auto Offset = llvm::SignExtend64<9>(Word >> 7);
        if (Offset)
          Address =
              S.binary(NdOp::INT_ADD, Address, NdVar::cst(Offset, S.Width));
      }
      if (R->Store) {
        const auto Result = S.makeTemp(4);
        if (R->Paired)
          S.emitIntrinsic(R->Id, Result, {Address, S.read(RT), S.read(RD)});
        else
          S.emitIntrinsic(R->Id, Result, {Address, S.read(RT)});
        S.write(RT, Result);
      } else {
        const auto Value = S.makeTemp(R->bytes());
        S.emitIntrinsic(R->Id, Value, {Address});
        S.write(RT, S.resize(Value, R->ElementBytes));
        if (R->Paired && RD) {
          const auto High = S.makeTemp(R->ElementBytes);
          S.emit(NdOp::SUBBYTES, High, {Value, NdVar::cst(R->ElementBytes, 4)});
          S.write(RD, High);
        }
      }
      return true;
    }
    const uint16_t Bytes = Fn == 36 ? 8 : 4;
    if ((Fn == 32 || Fn == 36) && Bytes <= S.Width) {
      const unsigned BP = SA & (Bytes - 1);
      if (SA == 8 + BP) { // ALIGN: (rt << 8*bp) | (rs >> 8*(bytes-bp)).
        auto V = S.read(RT, Bytes);
        if (BP)
          V = S.binary(NdOp::INT_OR,
                       S.binary(NdOp::INT_LEFT, V, NdVar::cst(8 * BP, Bytes)),
                       S.binary(NdOp::INT_RIGHT, S.read(RS, Bytes),
                                NdVar::cst(8 * (Bytes - BP), Bytes)));
        S.write(RD, V);
        return true;
      }
      if (!SA && !RS) {
        auto V = S.read(RT, Bytes);
        for (unsigned N : {1u, 2u, 4u}) {
          const auto Mask = NdVar::cst(UINT64_MAX / ((1u << N) + 1), Bytes);
          V = S.binary(
              NdOp::INT_OR,
              S.binary(NdOp::INT_LEFT, S.binary(NdOp::INT_AND, V, Mask),
                       NdVar::cst(N, Bytes)),
              S.binary(NdOp::INT_AND,
                       S.binary(NdOp::INT_RIGHT, V, NdVar::cst(N, Bytes)),
                       Mask));
        }
        S.write(RD, V);
        return true;
      }
    }
    return liftBitfield(S, Word);
  }
  if (Op != 0)
    return false;
  if ((Fn == 53 || Fn == 55) && !SA) {
    const auto Cond = S.binary(Fn == 53 ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL,
                               S.read(RT), NdVar::cst(0, S.Width), 1);
    S.write(RD, S.select(Cond, S.read(RS), NdVar::cst(0, S.Width)));
    return true;
  }
  if ((Fn == 5 || (Fn == 21 && Wide)) && SA < 4) {
    const uint16_t Bytes = Fn == 5 ? 4 : 8;
    S.write(RD, S.binary(NdOp::INT_ADD,
                         S.binary(NdOp::INT_LEFT, S.read(RS, Bytes),
                                  NdVar::cst(SA + 1, Bytes)),
                         S.read(RT, Bytes)));
    return true;
  }
  if (Fn >= 16 && Fn <= 19 && SA == 1 && !RT) {
    const uint16_t Bytes = Fn < 18 ? 4 : 8;
    if (Bytes > S.Width)
      return false;
    if (Bytes == 4)
      S.requireWord(RS);
    auto X = S.read(RS, Bytes);
    if (Fn & 1) {
      const auto V = S.makeTemp(Bytes);
      S.emit(NdOp::INT_NOT, V, {X});
      X = V;
    }
    const auto Count = S.makeTemp(Bytes);
    S.emit(NdOp::LZCOUNT, Count, {X});
    S.write(RD, Count);
    return true;
  }
  if (Fn < 24 || Fn > 31 || (SA != 2 && SA != 3))
    return false;
  const uint16_t Bytes = Fn & 4 ? 8 : 4;
  if (Bytes > S.Width)
    return false;
  const bool Signed = !(Fn & 1), High = SA == 3;
  const auto A = S.read(RS, Bytes), B = S.read(RT, Bytes);
  if (Bytes == 4 && Wide && (High || (Fn & 2))) {
    for (unsigned R : {RS, RT}) {
      if (Signed) {
        S.requireWord(R);
        continue;
      }
      const auto Input = S.read(R), Low = S.read(R, 4);
      const auto ZExt = S.binary(NdOp::INT_EQUAL, Input, S.resize(Low, 8), 1);
      S.emitIntrinsic(Intrinsic::MIPSRequireWord, {},
                      {S.select(ZExt, S.resize(Low, 8, true), Input)});
    }
  }
  if (!(Fn & 2)) {
    if (!High) {
      S.write(RD, S.binary(NdOp::INT_MULT, A, B));
      return true;
    }
    const auto Product =
        S.binary(NdOp::INT_MULT, S.resize(A, Bytes * 2, Signed),
                 S.resize(B, Bytes * 2, Signed));
    const auto V = S.makeTemp(Bytes);
    S.emit(NdOp::SUBBYTES, V, {Product, NdVar::cst(Bytes, 4)});
    S.write(RD, V);
    return true;
  }
  const auto Result = S.makeTemp(8);
  S.divide(A, B, Signed, High ? NdVar{} : Result, High ? Result : NdVar{});
  S.write(RD, S.resize(Result, Bytes));
  return true;
}

// Legacy HI/LO and Release 6 GPR division share result and exceptional-input
// semantics. Emit only the requested results with a single guarded divisor.
void MIPSLifter::State::divide(NdVar A, NdVar B, bool Signed, NdVar Quotient,
                               NdVar Remainder) {
  const auto Bytes = A.Size;
  const auto Zero = binary(NdOp::INT_EQUAL, B, NdVar::cst(0, Bytes), 1);
  auto Avoid = Zero;
  if (Signed) {
    const auto Min =
        binary(NdOp::INT_EQUAL, A,
               NdVar::cst(uint64_t(1) << (Bytes * 8 - 1), Bytes), 1);
    Avoid = binary(
        NdOp::BOOL_OR, Zero,
        binary(NdOp::BOOL_AND, Min,
               binary(NdOp::INT_EQUAL, B, NdVar::cst(UINT64_MAX, Bytes), 1), 1),
        1);
  }
  // MIN/-1 has the low quotient MIN and remainder zero. Replacing that
  // divisor with +1 gives both results without host or LLVM divide overflow.
  const auto Safe = select(Avoid, NdVar::cst(1, Bytes), B);
  const auto Write = [&](NdVar Dest, NdOp Opcode) {
    if (Dest.Size)
      emitIntrinsic(Intrinsic::MIPSRelease6DivideResult, Dest,
                    {Zero, resize(binary(Opcode, A, Safe), 8, true)});
  };
  Write(Quotient, Signed ? NdOp::INT_SDIV : NdOp::INT_DIV);
  Write(Remainder, Signed ? NdOp::INT_SREM : NdOp::INT_REM);
}
} // namespace neverd
