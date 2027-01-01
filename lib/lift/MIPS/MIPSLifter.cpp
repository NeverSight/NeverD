//===- MIPSLifter.cpp - Classic MIPS integer semantics -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lift classic MIPS integer encodings. Capstone owns disassembly; raw fields
/// preserve operand roles across its aliases and pseudo-instruction names.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/MIPS/MIPSLifter.h"

#include "MIPSIntegerOpcodes.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/MIPS/MIPSDSP.h"
#include "neverd/ir/intrinsics/MIPS/MIPSHistoricalISA.h"
#include "neverd/ir/intrinsics/MIPS/MIPSHistoricalTiming.h"
#include "neverd/ir/intrinsics/MIPS/MIPSR5900.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.h"
#include "neverd/lift/MIPS/MIPSRegs.h"

#include "llvm/Support/Compiler.h"
#include "llvm/Support/Endian.h"

#include <stdexcept>

namespace neverd {

MIPSLifter::MIPSLifter(Arch Target, InstructionMode Mode, uint8_t Revision,
                       uint8_t Historical)
    : Target(Target), Mode(Mode), ISARevision(Revision),
      HistoricalISA(Historical), LittleEndian(archLittleEndian(Target)),
      RegisterBytes(isMIPS64(Target) ? 8 : 4),
      EncodingProfile(Revision | uint16_t(Historical) << 8),
      TimedInstructions(Historical >= 1 && Historical <= 3) {
  if ((isMIPS64O32(Target) || isMIPSEABI(Target)) &&
      (Revision || Historical != 3 || isMIPSCompressedMode(Mode)))
    throw std::invalid_argument(
        "wide-GPR o32 and EABI require classic MIPS III");
}

uint32_t MIPSLifter::word(const cs_insn &Instruction) const {
  if (Instruction.size != 4)
    throw UnliftedInstruction(Instruction.address, Instruction.mnemonic,
                              "MIPS requires a four-byte classic encoding");
  return LittleEndian ? llvm::support::endian::read32le(Instruction.bytes)
                      : llvm::support::endian::read32be(Instruction.bytes);
}

bool MIPSLifter::hasDelaySlot(uint32_t Word) {
  const unsigned Opcode = Word >> 26;
  if (Opcode == mips::major::SPECIAL)
    return (Word & 63) == mips::special::JR ||
           (Word & 63) == mips::special::JALR;
  if (Opcode == mips::major::REGIMM) {
    const unsigned RT = (Word >> 16) & 31;
    return RT <= 3 || (RT >= 16 && RT <= 19) || (Word >> 16) == 0x041c;
  }
  if (Opcode == mips::major::COP1) {
    const unsigned RS = (Word >> 21) & 31;
    return RS == 8 || RS == 11 || RS == 15 || RS >= 24;
  }
  // The branches on coprocessor 0's and 2's conditions, as on COP1's.
  if (Opcode == mips::major::COP0 || Opcode == mips::r5900::COP2)
    return ((Word >> 21) & 31) == 8;
  return (Opcode >= mips::major::J && Opcode <= mips::major::BGTZ) ||
         (Opcode >= mips::major::BEQL && Opcode <= mips::major::BGTZL);
}

namespace {
/// Classic B and compact B normalize to BEQ zero,zero. BEQL zero,zero
/// likewise executes its slot on every visit.
bool isZeroEqualityBranch(uint32_t Word) {
  return (Word >> 16) == 0x1000 || (Word >> 16) == 0x5000;
}

std::optional<mips::HistoricalTrap> classicTrap(uint32_t Word,
                                                unsigned Revision, bool R5900,
                                                InstructionMode Mode) {
  if (R5900 || isMIPSCompressedMode(Mode) ||
      (Word >> 26 == mips::major::REGIMM && Revision == 6))
    return std::nullopt;
  return mips::historicalTrap(Word);
}

/// An equality test of one register against itself is independent of the
/// ten-bit trap code. The immediate forms sign-extend before comparison,
/// including when the comparison treats both operands as unsigned.
bool trapAlwaysTaken(uint32_t Word, mips::HistoricalTrap Trap) {
  using enum mips::HistoricalTrap;
  const unsigned RS = Word >> 21 & 31;
  if (Word >> 26 == mips::major::SPECIAL)
    return RS == (Word >> 16 & 31) &&
           (Trap == Equal || Trap == SignedGE || Trap == UnsignedGE);
  const int16_t Imm = static_cast<int16_t>(Word);
  switch (Trap) {
  case UnsignedGE:
    return Imm == 0;
  case SignedGE:
    return RS == 0 && Imm <= 0;
  case SignedLT:
    return RS == 0 && Imm > 0;
  case Equal:
    return RS == 0 && Imm == 0;
  case NotEqual:
  case UnsignedLT:
    return RS == 0 && Imm != 0;
  }
  return false;
}

// Keep the historical catalog out of the inlined modern/compressed path.
LLVM_ATTRIBUTE_NOINLINE bool
historicalEncodingAvailable(Arch Target, unsigned Revision, unsigned Level,
                            uint32_t Word, bool PairedFPRs) {
  return Level >= 1 && Level <= 5 && !Revision &&
         isMIPS64(Target) == (Level >= 3) &&
         (Level <= 3
              ? bool(mips::historicalInstructionTiming(Word, Level, PairedFPRs))
              : mips::historicalInstructionAvailable(Word, Level));
}
} // namespace

/// MIPS32/64 Volume II-A, appendix A. The classic integer and COP1 encodings
/// shared with the earlier ISA retain their existing operand checks.
LLVM_ATTRIBUTE_NOINLINE std::optional<uint32_t>
MIPSLifter::classicReleaseOneEncoding(uint32_t Word) const {
  const bool Wide = RegisterBytes == 8;
  const unsigned Op = Word >> 26, RS = Word >> 21 & 31, Fn = Word & 63;
  if (Word == 0xc0)
    return 0x40; // EHB executes as SSNOP on Release 1.
  if (Word == 0x140)
    return 0; // PAUSE executes as a NOP on a core without the instruction.
  if (!Wide && mips::historicalDoublewordGPRInstruction(Word))
    return std::nullopt;
  if (Op == mips::major::SPECIAL &&
      (Fn == mips::special::JR || Fn == mips::special::JALR) && (Word & 0x7c0))
    return std::nullopt; // Release 1 defines only the zero JR/JALR hint.
  if (Op == mips::major::COP0) {
    // Base CP0 moves and privileged CO operations. Shadow GPR and interrupt
    // enable/disable transfers have different selectors, introduced in R2.
    if (RS == 0 || RS == 4 || (Wide && (RS == 1 || RS == 5)))
      return Word;
    if (Word == 0x42000001 || Word == 0x42000002 || Word == 0x42000006 ||
        Word == 0x42000008 || Word == 0x42000018 || Word == 0x4200001f ||
        (Word & 0xffe0003f) == 0x42000020)
      return Word; // TLBR/WI/WR/P, ERET, DERET, WAIT.
    return std::nullopt;
  }
  // SPECIAL2 adds multiply/accumulate and count leading bits.
  if (Op == mips::major::SPECIAL2) {
    if (Fn == mips::special2::MADD || Fn == mips::special2::MADDU ||
        Fn == mips::special2::MUL || Fn == mips::special2::MSUB ||
        Fn == mips::special2::MSUBU || Fn == mips::special2::CLZ ||
        Fn == mips::special2::CLO ||
        (Wide && (Fn == mips::special2::DCLZ || Fn == mips::special2::DCLO)) ||
        Fn == mips::special2::SDBBP)
      return Word;
    return std::nullopt;
  }
  if (Op == mips::major::CACHE)
    return Word;
  if (!Wide) {
    // COP1X, long conversions, paired-single and reciprocal operations
    // require MIPS64 on Release 1. MIPS32 has a 32-bit FPR file.
    if (Op == mips::major::COP1X ||
        (Op == mips::major::COP1 &&
         (RS == 21 || RS == 22 ||
          (RS >= 16 && ((Fn >= 8 && Fn <= 11) || Fn == 21 || Fn == 22 ||
                        Fn == 37 || Fn == 38)))))
      return std::nullopt;
  }
  if (mips::historicalInstructionAvailable(Word, 5))
    return Word;
  return std::nullopt;
}

LLVM_ATTRIBUTE_ALWAYS_INLINE std::optional<MIPSLifter::Encoding>
MIPSLifter::encoding(const cs_insn &Instruction) const {
  if (Mode == InstructionMode::MicroMIPS)
    return HistoricalISA ? std::nullopt : microEncoding(Instruction);
  if (Mode == InstructionMode::MIPS16)
    return HistoricalISA ? std::nullopt : mips16Encoding(Instruction);
  uint32_t Word = word(Instruction);
  // The R5900 has its own instruction set, a subset of MIPS IV with the
  // Emotion Engine's instructions, of which only the branches on
  // coprocessor 0's and 2's conditions have delay slots.
  if (R5900) {
    if (mips::r5900OwnMnemonic(Word))
      return Encoding{Word, hasDelaySlot(Word) ? 4u : 0u};
    if (!mips::r5900StandardInstructionAvailable(Word))
      return std::nullopt;
  }
  // Classify the immutable profile once at construction; the common r2 path
  // uses one load/comparison without admitting contradictory historical data.
  if (EncodingProfile != 2 && !R5900) {
    if (EncodingProfile == 6)
      return release6Encoding(Word);
    if (EncodingProfile == 1) {
      const auto Canonical = classicReleaseOneEncoding(Word);
      if (!Canonical)
        return std::nullopt;
      Word = *Canonical;
    }
    if (HistoricalISA &&
        !historicalEncodingAvailable(Target, ISARevision, HistoricalISA, Word,
                                     FP32Registers))
      return std::nullopt;
  }
  // A JALR with a hardwired zero link register has JR semantics on r2/r5.
  if ((Word & 0xfc1fffffu) == 9)
    return Encoding{(Word & ~63u) | 8u, 4};

  // The R5900's branches on its floating condition read the register its
  // comparisons write.
  if (((Word >> 16) == 0x041c && !HasDSP) ||
      (Word >> 26 == mips::major::COP1 && hasDelaySlot(Word) &&
       (((Word >> 21) & 31) == 8 ? !HasScalarFP && !R5900 : !HasMSA)))
    return std::nullopt;
  if (Word >> 26 == mips::major::JALX) {
    if (Mode != InstructionMode::MIPSClassic)
      return std::nullopt;
    return Encoding{Word, 4}; // JALX requires admitted alternate ISA.
  }
  return Encoding{Word, hasDelaySlot(Word) ? 4u : 0u};
}

unsigned MIPSLifter::delaySlotBytes(const cs_insn &Instruction) const {
  if (Mode == InstructionMode::MicroMIPS)
    return microDelaySlotBytes(Instruction);
  const auto Code = Mode == InstructionMode::MIPS16
                        ? mips16JumpEncoding(Instruction)
                        : encoding(Instruction);
  return Code ? Code->SlotBytes : 0;
}

LowInstructionTargetMode
MIPSLifter::controlTargetMode(const cs_insn &Instruction) const {
  const auto Code = encoding(Instruction);
  if (Code && Code->R6 && Mode != InstructionMode::Default &&
      ((Code->Word >> 21) == (54u << 5) || (Code->Word >> 21) == (62u << 5)))
    return LowInstructionTargetMode::FromTargetBit0;
  if (!Code || Code->R6 || Code->hasSequence() ||
      Mode == InstructionMode::Default)
    return LowInstructionTargetMode::Preserve;
  if (Code->Word >> 26 == mips::major::JALX)
    return isMIPSCompressedMode(Mode) ? LowInstructionTargetMode::MIPSClassic
           : HasMIPS16                ? LowInstructionTargetMode::MIPS16
                                      : LowInstructionTargetMode::MicroMIPS;
  if (Code->Word >> 26 == mips::major::SPECIAL &&
      ((Code->Word & 63) == mips::special::JR ||
       (Code->Word & 63) == mips::special::JALR))
    return HasMIPS16 || Mode == InstructionMode::MIPS16
               ? LowInstructionTargetMode::FromMIPS16TargetBit0
               : LowInstructionTargetMode::FromTargetBit0;
  return LowInstructionTargetMode::Preserve;
}

bool MIPSLifter::isReturn(const cs_insn &Instruction) const {
  const auto Code = encoding(Instruction);
  if (Code && Code->R6)
    return Code->Word == 0xd81f0000;                               // JRC ra
  return Code && !Code->hasSequence() && Code->Word == 0x03e00008; // JR/JRC ra
}

bool MIPSLifter::isAlignmentNop(const cs_insn &Instruction) const {
  const auto Code = encoding(Instruction);
  return Code && !Code->hasSequence() &&
         (Code->Word == 0 ||
          (Instruction.size == 2 &&
           (Code->Word == 33 || Code->Word == 37))); // MOVE16 zero,zero
}

bool MIPSLifter::isFunctionTerminator(const cs_insn &Instruction) const {
  const auto Code = encoding(Instruction);
  if (!Code || Code->hasSequence())
    return false;
  const uint32_t Word = Code->Word;
  if (!TimedInstructions)
    if (auto Trap = classicTrap(Word, ISARevision, R5900, Mode))
      return trapAlwaysTaken(Word, *Trap);
  if (Code->R6)
    return Word >> 26 == 50 || (Word >> 21) == (54u << 5);
  return isZeroEqualityBranch(Word) || Word >> 26 == mips::major::J ||
         (Word & 0xfc1fffff) == 8; // B / J / JR
}

va_t MIPSLifter::directCallTarget(const cs_insn &Instruction) const {
  const auto Code = encoding(Instruction);
  if (!Code || Code->hasSequence())
    return InvalidVA;
  const uint32_t Word = Code->Word;
  if (Code->R6)
    return Word >> 26 == 58
               ? r6BranchTarget(Word, Instruction.address, Instruction.size)
               : InvalidVA;
  // Conditional link branches require their predicate when establishing a
  // no-return call. They remain discoverable from lifted control flow.
  if (Word >> 26 != mips::major::JAL && Word >> 26 != mips::major::JALX)
    return InvalidVA;
  const unsigned Shift =
      Mode == InstructionMode::MicroMIPS && Word >> 26 != mips::major::JALX ? 1
                                                                            : 2;
  const uint64_t TargetAddress = ((Instruction.address + Instruction.size) &
                                  ~((uint64_t{1} << (26 + Shift)) - 1)) |
                                 (uint64_t(Word & 0x03ffffff) << Shift);
  return isMIPS64(Target) ? TargetAddress : uint32_t(TargetAddress);
}

NdVar MIPSLifter::State::resize(NdVar Value, uint16_t Bytes, bool SignExtend) {
  if (Value.Size == Bytes)
    return Value;
  const NdVar Result = makeTemp(Bytes);
  if (Value.Size > Bytes)
    emit(NdOp::SUBBYTES, Result, {Value, NdVar::cst(0, 4)});
  else
    emit(SignExtend ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Result, {Value});
  return Result;
}

NdVar MIPSLifter::State::read(unsigned Register, uint16_t Bytes) {
  if (!Bytes)
    Bytes = Width;
  if (!Register)
    return NdVar::cst(0, Bytes);
  return resize(NdVar::reg(mipsreg::r(Register), Width), Bytes);
}

NdVar MIPSLifter::State::floatConditions(bool Historical) {
  const auto Control = makeTemp(4);
  emitIntrinsic(Intrinsic::MIPSReadFPControl, Control,
                {NdVar::cst(Historical ? 31 : 25, 1)});
  if (!Historical)
    return Control;
  const auto First =
      binary(NdOp::INT_AND, binary(NdOp::INT_RIGHT, Control, NdVar::cst(23, 4)),
             NdVar::cst(1, 4));
  const auto Rest =
      binary(NdOp::INT_AND, binary(NdOp::INT_RIGHT, Control, NdVar::cst(24, 4)),
             NdVar::cst(254, 4));
  return binary(NdOp::INT_OR, First, Rest);
}

void MIPSLifter::State::requireWord(unsigned Register) {
  if (Width == 8 && Register)
    emitIntrinsic(Intrinsic::MIPSRequireWord, {}, {read(Register)});
}

void MIPSLifter::State::write(unsigned Register, NdVar Value, bool SignExtend) {
  if (!Register)
    return;
  emit(NdOp::COPY, NdVar::reg(mipsreg::r(Register), Width),
       {resize(Value, Width, SignExtend)});
}

NdVar MIPSLifter::State::binary(NdOp Opcode, NdVar A, NdVar B, uint16_t Bytes) {
  const NdVar Result = makeTemp(Bytes ? Bytes : A.Size);
  emit(Opcode, Result, {A, B});
  return Result;
}

bool MIPSLifter::liftInteger(State &S, uint32_t Word) const {
  const unsigned Opcode = Word >> 26;
  const unsigned RS = (Word >> 21) & 31;
  const unsigned RT = (Word >> 16) & 31;
  const unsigned RD = (Word >> 11) & 31;
  const unsigned SA = (Word >> 6) & 31;
  const unsigned Function = Word & 63;
  const uint64_t Immediate = static_cast<uint64_t>(int64_t(int16_t(Word)));
  const bool Wide = S.Width == 8;

  if (((Mode == InstructionMode::MIPS16 && HasMIPS16E2 && !Wide) ||
       (ISARevision == 6 && Word == 0x140)) &&
      liftSystem(S, Word))
    return true;
  if (Word == 0x00000140 || Word == 0x000000c0) {
    if (!HistoricalISA) {
      if (Word == 0x00000140)
        return false; // PAUSE requires an admitted execution profile.
      S.emitIntrinsic(Intrinsic::MIPSExecutionHazardBarrier, {});
      return true;
    }
  }
  if ((Word & 0xfffff83f) == 0x0000000f) { // SYNC stype
    S.emitIntrinsic(Intrinsic::MIPSSync, {}, {NdVar::cst(SA, 1)});
    return true;
  }
  if (Word == 0) {
    S.emit(NdOp::NOP, {}, {});
    return true;
  }
  if (Opcode == mips::major::SPECIAL) {
    switch (Function) {
    case mips::special::SLL:
    case mips::special::SRL: // SRL / ROTR
    case mips::special::SRA:
    case mips::special::SLLV:
    case mips::special::SRLV: // SRLV / ROTRV
    case mips::special::SRAV:
    case mips::special::DSLLV:
    case mips::special::DSRLV: // DSRLV / DROTRV
    case mips::special::DSRAV:
    case mips::special::DSLL:
    case mips::special::DSRL: // DSRL / DROTR
    case mips::special::DSRA:
    case mips::special::DSLL32:
    case mips::special::DSRL32: // DSRL32 / DROTR32
    case mips::special::DSRA32: {
      const bool Double = Function >= mips::special::DSLLV;
      if (Double && !Wide)
        return false;
      const uint16_t Bytes = Double ? 8 : 4;
      const bool Variable =
          Function == mips::special::SLLV || Function == mips::special::SRLV ||
          Function == mips::special::SRAV || Function == mips::special::DSLLV ||
          Function == mips::special::DSRLV || Function == mips::special::DSRAV;
      const bool Rotate = (Function & 3) == 2 && (Variable ? SA == 1 : RS == 1);
      if ((Variable && SA != unsigned(Rotate)) ||
          (!Variable && RS != unsigned(Rotate)))
        return false;
      // SLL/SLLV accept arbitrary upper bits; right shifts and rotates do not.
      // Only the shifted value is constrained, never the variable count.
      if (!Double && (Function & 3) != 0)
        S.requireWord(RT);
      NdVar Shift =
          Variable
              ? S.binary(NdOp::INT_AND, S.read(RS, Bytes),
                         NdVar::cst(Bytes * 8 - 1, Bytes))
              : NdVar::cst(SA + (Function >= mips::special::DSLL32 ? 32 : 0),
                           Bytes);
      NdVar Value = S.read(RT, Bytes);
      // A zero shift copies the selected width. In particular, n32 uses
      // SLL by zero to sign-extend a function pointer before JALR. Keep the
      // word read and register write without adding arithmetic to its origin.
      if (Shift.isConst() && Shift.Offset == 0) {
        S.write(RD, Value);
        return true;
      }
      NdOp Op = (Function & 3) == 0   ? NdOp::INT_LEFT
                : (Function & 3) == 2 ? NdOp::INT_RIGHT
                                      : NdOp::INT_ASHR;
      NdVar Result = S.binary(Op, Value, Shift);
      if (Rotate) {
        const NdVar Complement = S.binary(
            NdOp::INT_AND, S.binary(NdOp::INT_SUB, NdVar::cst(0, Bytes), Shift),
            NdVar::cst(Bytes * 8 - 1, Bytes));
        Result = S.binary(NdOp::INT_OR, Result,
                          S.binary(NdOp::INT_LEFT, Value, Complement));
      }
      S.write(RD, Result);
      return true;
    }
    case mips::special::LSA:
    case mips::special::DLSA: {
      if (!HasMSA || SA >= 4 || (Function == mips::special::DLSA && !Wide))
        return false;
      const uint16_t Bytes = Function == mips::special::DLSA ? 8 : 4;
      if (Bytes == 4)
        S.requireWord(RT); // RS is truncated before the shift.
      S.write(RD, S.binary(NdOp::INT_ADD,
                           S.binary(NdOp::INT_LEFT, S.read(RS, Bytes),
                                    NdVar::cst(SA + 1, Bytes)),
                           S.read(RT, Bytes)));
      return true;
    }
    case mips::special::MOVZ:
    case mips::special::MOVN: {
      if (SA)
        return false;
      NdVar Condition =
          S.binary(Function == mips::special::MOVZ ? NdOp::INT_EQUAL
                                                   : NdOp::INT_NOTEQUAL,
                   S.read(RT), NdVar::cst(0, S.Width), 1);
      NdVar Result = S.makeTemp(S.Width);
      S.emit(NdOp::SELECT, Result, {Condition, S.read(RS), S.read(RD)});
      S.write(RD, Result);
      return true;
    }
    case mips::special::MFHI:
    case mips::special::MFLO: {
      const unsigned Bank = RS & 3;
      if ((RS & ~3u) || RT || SA ||
          (Bank && (!HasDSP || Mode == InstructionMode::MIPS16)))
        return false;
      S.write(RD, NdVar::reg(Function == mips::special::MFHI
                                 ? mipsreg::accumulatorHI(Bank)
                                 : mipsreg::accumulatorLO(Bank),
                             S.Width));
      // Reading to $zero still consumes the pending arithmetic result.
      if (!Bank)
        S.emit(NdOp::COPY, NdVar::reg(mipsreg::AC0Pending, 1),
               {NdVar::cst(0, 1)});
      return true;
    }
    case mips::special::MTHI:
    case mips::special::MTLO: {
      const unsigned Bank = RD & 3;
      if (RT || (RD & ~3u) || SA ||
          (Bank && (!HasDSP || Mode == InstructionMode::MIPS16)))
        return false;
      if (!Bank) {
        const auto Other = NdVar::reg(
            Function == mips::special::MTHI ? mipsreg::LO : mipsreg::HI,
            S.Width);
        S.emitIntrinsic(Intrinsic::MIPSAccumulatorAfterWrite, Other,
                        {NdVar::reg(mipsreg::AC0Pending, 1), Other});
        S.emit(NdOp::COPY, NdVar::reg(mipsreg::AC0Pending, 1),
               {NdVar::cst(0, 1)});
      }
      S.emit(NdOp::COPY,
             NdVar::reg(Function == mips::special::MTHI
                            ? mipsreg::accumulatorHI(Bank)
                            : mipsreg::accumulatorLO(Bank),
                        S.Width),
             {S.read(RS)});
      return true;
    }
    case mips::special::MULT:
    case mips::special::MULTU:
    case mips::special::DMULT:
    case mips::special::DMULTU: {
      if (RD && HasDSP && Mode != InstructionMode::MIPS16 && RD <= 3 && !SA &&
          Function <= mips::special::MULTU) {
        S.requireWord(RS);
        S.requireWord(RT);
        const bool Signed = Function == mips::special::MULT;
        S.writeAccumulator(RD, S.binary(NdOp::INT_MULT,
                                        S.resize(S.read(RS, 4), 8, Signed),
                                        S.resize(S.read(RT, 4), 8, Signed)));
        return true;
      }
      if (RD || SA || (Function >= mips::special::DMULT && !Wide))
        return false;
      const uint16_t Bytes = Function >= mips::special::DMULT ? 8 : 4;
      const bool Signed = (Function & 1) == 0;
      if (Bytes == 4) {
        S.requireWord(RS);
        S.requireWord(RT);
      }
      const NdVar Product = S.binary(
          NdOp::INT_MULT, S.resize(S.read(RS, Bytes), Bytes * 2, Signed),
          S.resize(S.read(RT, Bytes), Bytes * 2, Signed));
      const NdVar Low = S.resize(Product, Bytes);
      const NdVar High = S.makeTemp(Bytes);
      S.emit(NdOp::SUBBYTES, High, {Product, NdVar::cst(Bytes, 4)});
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::LO, S.Width),
             {S.resize(Low, S.Width, true)});
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::HI, S.Width),
             {S.resize(High, S.Width, true)});
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::AC0Pending, 1),
             {NdVar::cst(1, 1)});
      return true;
    }
    case mips::special::DIV:
    case mips::special::DIVU: {
      if (RD || SA)
        return false;
      S.requireWord(RS);
      S.requireWord(RT);
      const auto Result = S.makeTemp(8);
      S.emitIntrinsic(Function == mips::special::DIV
                          ? Intrinsic::MIPSDivWord
                          : Intrinsic::MIPSDivUnsignedWord,
                      Result, {S.read(RS, 4), S.read(RT, 4)});
      const auto Low = S.resize(Result, 4);
      const auto High = S.makeTemp(4);
      S.emit(NdOp::SUBBYTES, High, {Result, NdVar::cst(4, 4)});
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::LO, S.Width),
             {S.resize(Low, S.Width, true)});
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::HI, S.Width),
             {S.resize(High, S.Width, true)});
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::AC0Pending, 1),
             {NdVar::cst(1, 1)});
      return true;
    }
    case mips::special::DDIV:
    case mips::special::DDIVU: {
      if (!Wide || RD || SA)
        return false;
      S.divide(S.read(RS), S.read(RT), Function == mips::special::DDIV,
               NdVar::reg(mipsreg::LO, 8), NdVar::reg(mipsreg::HI, 8));
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::AC0Pending, 1),
             {NdVar::cst(1, 1)});
      return true;
    }
    case mips::special::ADDU:
    case mips::special::SUBU:
    case mips::special::AND:
    case mips::special::OR:
    case mips::special::XOR:
    case mips::special::NOR:
    case mips::special::SLT:
    case mips::special::SLTU:
    case mips::special::DADDU:
    case mips::special::DSUBU: {
      if (SA || (Function >= mips::special::DADDU && !Wide))
        return false;
      // OR/XOR with architectural zero is a full-width move, including on
      // MIPS64. Retain that identity before source frame and return proofs;
      // ADDU's word truncation/sign extension is a different operation.
      if (RD &&
          (Function == mips::special::OR || Function == mips::special::XOR) &&
          (!RS || !RT)) {
        S.write(RD, S.read(RS ? RS : RT));
        return true;
      }
      const bool WordOperation =
          Function == mips::special::ADDU || Function == mips::special::SUBU;
      const uint16_t Bytes = WordOperation ? 4 : S.Width;
      if (WordOperation) {
        S.requireWord(RS);
        S.requireWord(RT);
      }
      const NdOp Op =
          Function == mips::special::ADDU || Function == mips::special::DADDU
              ? NdOp::INT_ADD
          : Function == mips::special::SUBU || Function == mips::special::DSUBU
              ? NdOp::INT_SUB
          : Function == mips::special::AND ? NdOp::INT_AND
          : Function == mips::special::OR || Function == mips::special::NOR
              ? NdOp::INT_OR
          : Function == mips::special::XOR ? NdOp::INT_XOR
          : Function == mips::special::SLT ? NdOp::INT_SLESS
                                           : NdOp::INT_LESS;
      const bool Compare =
          Function == mips::special::SLT || Function == mips::special::SLTU;
      // On MIPS64 a word read emits a truncation. Keep those operations in
      // source operand order on hosts with different argument evaluation order.
      const NdVar Left = S.read(RS, Bytes);
      const NdVar Right = S.read(RT, Bytes);
      NdVar Result = S.binary(Op, Left, Right, Compare ? 1 : Bytes);
      if (Function == mips::special::NOR) {
        NdVar Inverted = S.makeTemp(Bytes);
        S.emit(NdOp::INT_NOT, Inverted, {Result});
        Result = Inverted;
      }
      S.write(RD, Result, !Compare);
      return true;
    }
    default:
      return false;
    }
  }
  switch (Opcode) {
  case mips::major::ADDIU: // ADDIU (32-bit operation even on MIPS64)
    S.requireWord(RS);
    S.write(RT,
            S.binary(NdOp::INT_ADD, S.read(RS, 4), NdVar::cst(Immediate, 4)));
    return true;
  case mips::major::SLTI:
  case mips::major::SLTIU: // SLTIU also sign-extends its immediate before
                           // unsigned comparison
    S.write(
        RT,
        S.binary(Opcode == mips::major::SLTI ? NdOp::INT_SLESS : NdOp::INT_LESS,
                 S.read(RS), NdVar::cst(Immediate, S.Width), 1),
        false);
    return true;
  case mips::major::ANDI:
  case mips::major::ORI:
  case mips::major::XORI:
    S.write(RT, S.binary(Opcode == mips::major::ANDI  ? NdOp::INT_AND
                         : Opcode == mips::major::ORI ? NdOp::INT_OR
                                                      : NdOp::INT_XOR,
                         S.read(RS), NdVar::cst(Word & 0xffff, S.Width)));
    return true;
  case mips::major::LUI: // LUI sign-extends its 32-bit result on MIPS64
    if (RS)
      return false;
    S.write(RT, NdVar::cst(uint32_t(Word << 16), 4));
    return true;
  case mips::major::DADDIU:
    if (!Wide)
      return false;
    S.write(RT, S.binary(NdOp::INT_ADD, S.read(RS), NdVar::cst(Immediate, 8)));
    return true;
  case mips::major::SPECIAL2: {
    // MIPS32 and MIPS64 both accumulate a word product in HI:LO. Only
    // selecting a different accumulator requires the DSP extension.
    if ((Function == mips::special2::MADD ||
         Function == mips::special2::MADDU ||
         Function == mips::special2::MSUB ||
         Function == mips::special2::MSUBU) &&
        !SA && RD <= 3 && Mode != InstructionMode::MIPS16 && (!RD || HasDSP)) {
      S.requireWord(RS);
      S.requireWord(RT);
      const bool Signed = !(Function & 1);
      const auto Product =
          S.binary(NdOp::INT_MULT, S.resize(S.read(RS, 4), 8, Signed),
                   S.resize(S.read(RT, 4), 8, Signed));
      S.writeAccumulator(RD,
                         S.binary(Function & 4 ? NdOp::INT_SUB : NdOp::INT_ADD,
                                  S.accumulator(RD), Product));
      return true;
    }
    if (Function == mips::special2::MUL && !SA) {
      S.requireWord(RS);
      S.requireWord(RT);
      S.write(RD, S.binary(NdOp::INT_MULT, S.read(RS, 4), S.read(RT, 4)));
      // MUL leaves both accumulators unpredictable, even when rd is zero.
      // Separate definitions let SSA discard either result independently.
      S.emitIntrinsic(Intrinsic::MIPSUnpredictable,
                      NdVar::reg(mipsreg::HI, S.Width), {});
      S.emitIntrinsic(Intrinsic::MIPSUnpredictable,
                      NdVar::reg(mipsreg::LO, S.Width), {});
      S.emit(NdOp::COPY, NdVar::reg(mipsreg::AC0Pending, 1),
             {NdVar::cst(0, 1)});
      return true;
    }
    if (SA || RT != RD ||
        (Function != mips::special2::CLZ && Function != mips::special2::CLO &&
         Function != mips::special2::DCLZ &&
         Function != mips::special2::DCLO) ||
        (Function >= mips::special2::DCLZ && !Wide))
      return false;
    const uint16_t Bytes = Function >= mips::special2::DCLZ ? 8 : 4;
    if (Bytes == 4)
      S.requireWord(RS);
    NdVar Input = S.read(RS, Bytes);
    if (Function & 1) {
      NdVar Inverted = S.makeTemp(Bytes);
      S.emit(NdOp::INT_NOT, Inverted, {Input});
      Input = Inverted;
    }
    NdVar Result = S.makeTemp(Bytes);
    S.emit(NdOp::LZCOUNT, Result, {Input});
    S.write(RD, Result, false);
    return true;
  }
  case mips::major::MSA:
    return liftMSA(S, Word);
  case mips::major::COP0:
  case mips::major::CACHE:
  case mips::major::PREF:
  case mips::major::LL:
  case mips::major::LLD:
  case mips::major::SC:
  case mips::major::SCD:
    return mips::isPreR6Release(ISARevision) && !R5900 &&
           !isMIPSCompressedMode(Mode) && liftSystem(S, Word);
  case mips::major::SPECIAL3: // integer bitfields and lane permutations
    if (Function == 0x3b && ISARevision >= 2 &&
        mips::isPreR6Release(ISARevision) && !R5900 &&
        !isMIPSCompressedMode(Mode))
      return liftSystem(S, Word);
    return liftBitfield(S, Word) || liftDSP(S, Word);
  default:
    return false;
  }
}

bool MIPSLifter::liftHistoricalSystem(State &S, uint32_t Word) const {
  if (const unsigned Bytes = mips::historicalTrappingArithmeticBytes(Word)) {
    const bool Immediate = Word >> 26;
    const bool Subtract = !Immediate && (Word & 2);
    const unsigned RS = Word >> 21 & 31, RT = Word >> 16 & 31;
    if (Bytes == 4) {
      S.requireWord(RS);
      if (!Immediate)
        S.requireWord(RT);
    }
    const auto Left = S.read(RS, Bytes);
    const auto Right = Immediate
                           ? NdVar::cst(uint64_t(int64_t(int16_t(Word))), Bytes)
                           : S.read(RT, Bytes);
    const auto Overflow =
        S.binary(Subtract ? NdOp::INT_SBOR : NdOp::INT_SOVF, Left, Right, 1);
    S.emitIntrinsic(Intrinsic::MIPSHistoricalOverflow, {}, {Overflow});
    S.write(
        Immediate ? RT : (Word >> 11 & 31),
        S.binary(Subtract ? NdOp::INT_SUB : NdOp::INT_ADD, Left, Right, Bytes));
    return true;
  }
  if (Word == 0x42000010) {
    S.emitIntrinsic(Intrinsic::MIPSHistoricalRFE, {});
    return true;
  }
  if (Word >> 26 == mips::major::COP0)
    return liftSystem(S, Word);
  const auto Code = mips::historicalSoftwareExceptionCode(Word);
  if (!Code)
    return false;
  S.emitIntrinsic(Intrinsic::MIPSHistoricalException, {},
                  {NdVar::cst(Code, 1)});
  return true;
}

bool MIPSLifter::liftNonControl(State &S, Encoding Code, va_t BasePC) const {
  if (R5900 && mips::r5900OwnMnemonic(Code.Word))
    return liftR5900(S, Code.Word);
  // The R5900 prefetches as MIPS IV does.
  if (R5900 && Code.Word >> 26 == mips::r5900::PREF)
    return liftSystem(S, Code.Word);
  // Its floating-point unit is not IEEE 754's.
  if (R5900 && (Code.Word >> 26 == mips::r5900::COP1 ||
                Code.Word >> 26 == mips::r5900::LWC1 ||
                Code.Word >> 26 == mips::r5900::SWC1))
    return liftR5900Float(S, Code.Word);
  // Classic register traps carry a ten-bit code outside the comparison.
  // Release 6 retains them but reassigns the immediate forms. A scheduled
  // execution delivers the precise exception through its retirement state.
  const uint32_t Word = Code.Word;
  if (const auto Trap = classicTrap(Word, ISARevision, R5900, Mode)) {
    if (!TimedInstructions && trapAlwaysTaken(Word, *Trap)) {
      S.emitIntrinsic(Intrinsic::MIPSTrapIf, {}, {NdVar::cst(1, 1)});
      return true;
    }
    const auto Left = S.read(Word >> 21 & 31);
    const auto Right =
        Word >> 26 ? NdVar::cst(uint64_t(int64_t(int16_t(Word))), S.Width)
                   : S.read(Word >> 16 & 31);
    using enum mips::HistoricalTrap;
    NdVar Condition;
    switch (*Trap) {
    case SignedGE:
      Condition = S.binary(NdOp::INT_SLESSEQUAL, Right, Left, 1);
      break;
    case UnsignedGE:
      Condition = S.binary(NdOp::INT_LESSEQUAL, Right, Left, 1);
      break;
    case SignedLT:
      Condition = S.binary(NdOp::INT_SLESS, Left, Right, 1);
      break;
    case UnsignedLT:
      Condition = S.binary(NdOp::INT_LESS, Left, Right, 1);
      break;
    case Equal:
      Condition = S.binary(NdOp::INT_EQUAL, Left, Right, 1);
      break;
    case NotEqual:
      Condition = S.binary(NdOp::INT_NOTEQUAL, Left, Right, 1);
      break;
    }
    S.emitIntrinsic(TimedInstructions ? Intrinsic::MIPSHistoricalTrap
                                      : Intrinsic::MIPSTrapIf,
                    {}, {Condition});
    return true;
  }
  if (Code.R6)
    return liftRelease6(S, Code.Word);
  if (Code.hasSequence()) {
    if (Code.Sequence == SequenceKind::MIPS16Frame)
      liftMIPS16Frame(S, Code.Word);
    else
      liftMicroSequence(S, Code);
    return true;
  }
  if (HasScalarFP && Mode != InstructionMode::MIPS16 &&
      liftScalarFloat(S, Code.Word))
    return true;
  return Code.PCRelative
             ? liftPCRelative(S, Code.Word, BasePC)
             : liftInteger(S, Code.Word) || liftMemory(S, Code.Word);
}

// Keep historical retirement emission out of the modern/compressed hot path
// while sharing the instruction semantics and validation in one implementation.
template <bool Timed>
LLVM_ATTRIBUTE_ALWAYS_INLINE void
MIPSLifter::liftInstruction(const cs_insn &Instruction, std::vector<LowOp> &Ops,
                            std::optional<bool> ForbiddenFollower) const {
  const auto Code = encoding(Instruction);
  if (!Code)
    throw UnliftedInstruction(Instruction.address, Instruction.mnemonic,
                              "unsupported MIPS encoding/profile");
  const uint32_t Word = Code->Word;
  if (Code->SlotBytes)
    throw UnliftedInstruction(Instruction.address, Instruction.mnemonic,
                              "MIPS delayed transfer requires its slot");
  const size_t Begin = Ops.size();
  if (!Code->R6 && !Code->hasSequence() &&
      hasDelaySlot(Word)) { // A compact JRC has no physical slot.
    liftControl<Timed>(Instruction, nullptr, *Code, Ops);
    return;
  }
  State S(Instruction.address, Ops, RegisterBytes, Instruction.size);
  if constexpr (Timed) {
    S.emitIntrinsic(Intrinsic::MIPSHistoricalBegin, {},
                    {NdVar::cst(Word, 4), NdVar::cst(FP32Registers, 1)});
    if (Word == 0x42000018) {
      const auto Destination = S.makeTemp(S.Width);
      S.emitIntrinsic(Intrinsic::MIPSHistoricalERET, Destination);
      S.emitIntrinsic(Intrinsic::MIPSHistoricalRetire, {});
      S.emit(NdOp::INDIR_BR, {}, {Destination});
      return;
    }
  }
  if (Code->R6 && isR6Compact(Word)) {
    if (Mode != InstructionMode::MicroMIPS && !ForbiddenFollower.has_value() &&
        isR6ConditionalCompact(Word))
      throw UnliftedInstruction(Instruction.address, Instruction.mnemonic,
                                "missing Release 6 forbidden-slot instruction");
    if (liftR6Compact(S, Word, ForbiddenFollower.value_or(false)))
      return;
  } else if ((Timed && liftHistoricalSystem(S, Word)) ||
             liftNonControl(S, *Code, Instruction.address)) {
    if constexpr (Timed)
      S.emitIntrinsic(Intrinsic::MIPSHistoricalRetire, {});
    return;
  }
  Ops.resize(Begin);
  throw UnliftedInstruction(Instruction.address, Instruction.mnemonic,
                            Instruction.op_str);
}

// Keep this entry below the template definition so its first instantiation
// sees the inlining attribute.
void MIPSLifter::lift(const cs_insn &Instruction, std::vector<LowOp> &Ops,
                      std::optional<bool> ForbiddenFollower) const {
  if (TimedInstructions)
    return liftHistoricalInstruction(Instruction, Ops, ForbiddenFollower);
  return liftInstruction<false>(Instruction, Ops, ForbiddenFollower);
}

// The modern entry stays in place instead of adding a second out-of-line
// dispatch. Keep the larger historical body in its own call boundary.
LLVM_ATTRIBUTE_NOINLINE void MIPSLifter::liftHistoricalInstruction(
    const cs_insn &Instruction, std::vector<LowOp> &Ops,
    std::optional<bool> ForbiddenFollower) const {
  liftInstruction<true>(Instruction, Ops, ForbiddenFollower);
}

LowDelaySlot MIPSLifter::liftUnit(const cs_insn &Head, const cs_insn &Slot,
                                  std::vector<LowOp> &Ops) const {
  const auto Code = encoding(Head);
  if (!Code || !Code->SlotBytes || Slot.address != Head.address + Head.size ||
      (Code->SlotBytes != 1 && Slot.size != Code->SlotBytes))
    throw UnliftedInstruction(Head.address, Head.mnemonic,
                              "invalid MIPS delayed-control unit");
  if (TimedInstructions)
    return liftControl<true>(Head, &Slot, *Code, Ops);
  return liftControl<false>(Head, &Slot, *Code, Ops);
}

template <bool Timed>
LowDelaySlot MIPSLifter::liftControl(const cs_insn &Head, const cs_insn *Slot,
                                     Encoding Code,
                                     std::vector<LowOp> &Ops) const {
  const uint32_t Word = Code.Word;
  const auto SlotCode = Slot ? encoding(*Slot) : std::nullopt;
  if (Slot &&
      (!SlotCode || SlotCode->SlotBytes ||
       (Timed && SlotCode->Word == 0x42000018) ||
       (Mode == InstructionMode::MicroMIPS && SlotCode->hasSequence()) ||
       (SlotCode->R6 ? isR6Compact(SlotCode->Word)
                     : !SlotCode->hasSequence() &&
                           (hasDelaySlot(SlotCode->Word) ||
                            (!HistoricalISA && SlotCode->Word == 0x00000140) ||
                            SlotCode->Word >> 26 == mips::major::JALX))))
    throw UnliftedInstruction(
        Slot->address, Slot->mnemonic,
        "unsupported instruction or transfer in MIPS delay slot");
  const unsigned Opcode = Word >> 26;
  const unsigned RS = (Word >> 21) & 31;
  const unsigned RT = (Word >> 16) & 31;
  const unsigned RD = (Word >> 11) & 31;
  const unsigned SA = (Word >> 6) & 31;
  const unsigned Function = Word & 63;
  const size_t Begin = Ops.size();
  State S(Head.address, Ops, RegisterBytes, Head.size);
  if constexpr (Timed)
    S.emitIntrinsic(Intrinsic::MIPSHistoricalBegin, {},
                    {NdVar::cst(Word, 4), NdVar::cst(FP32Registers, 1)});
  const auto Address = [&](uint64_t Value) {
    return S.Width == 4 ? uint64_t(uint32_t(Value)) : Value;
  };
  const uint64_t Next = Head.address + Head.size;
  const uint64_t Resume = Address(Next + (Slot ? Slot->size : 0));
  unsigned Link = 0;
  const bool ReadPC = (Word >> 16) == 0x0410; // NAL / BLTZAL zero
  bool Conditional = false;
  bool Likely = false;
  bool Return = false;
  NdVar Condition;
  NdVar Destination;
  if (Opcode == mips::major::SPECIAL) {
    if (RT || SA || (Function == mips::special::JR && RD) ||
        (Function == mips::special::JALR && RD != 0 && RD == RS &&
         !(Mode == InstructionMode::MicroMIPS &&
           (Head.size == 2 || ISARevision == 6))))
      throw UnliftedInstruction(Head.address, Head.mnemonic,
                                "unsupported MIPS register-transfer encoding");
    Link = Function == mips::special::JALR ? RD : 0;
    Return = Function == mips::special::JR && RS == 31;
    // Snapshot before the slot and before writing a link register.
    Destination = S.makeTemp(S.Width);
    S.emit(NdOp::COPY, Destination, {S.read(RS)});
    if (Code.StackIncrement) {
      // JR(C)ADDIUSP performs a word ADDIU even on n64 and for offset zero.
      S.requireWord(29);
      S.write(29, S.binary(NdOp::INT_ADD, S.read(29, 4),
                           NdVar::cst(*Code.StackIncrement, 4)));
    }
  } else if (ReadPC) {
    Link = 31;
  } else if (Opcode == mips::major::J || Opcode == mips::major::JAL ||
             Opcode == mips::major::JALX) {
    Link = Opcode != mips::major::J ? 31 : 0;
    const unsigned Shift =
        Mode == InstructionMode::MicroMIPS && Opcode != mips::major::JALX ? 1
                                                                          : 2;
    Destination =
        NdVar::cst(Address((Next & ~((uint64_t{1} << (26 + Shift)) - 1)) |
                           (uint64_t(Word & 0x03ffffff) << Shift)),
                   S.Width);
  } else {
    // BAL is BGEZAL zero. Its likely form also always executes the slot.
    // A synthetic bypass edge would join the incoming return registers
    // with the call results, even though the call is unconditional.
    const bool AlwaysLink =
        Opcode == mips::major::REGIMM && !RS && (RT == 17 || RT == 19);
    Conditional = !isZeroEqualityBranch(Word) && !AlwaysLink;
    Destination = NdVar::cst(
        Address(Next + uint64_t(int64_t(int16_t(Word)) *
                                (isMIPSCompressedMode(Mode) ? 2 : 4))),
        S.Width);
    if (!Conditional) {
      // The delay slot, when present, always executes before the transfer.
      if (AlwaysLink)
        Link = 31;
    } else if ((Word >> 16) == 0x041c) {
      const auto Control = S.makeTemp(4);
      S.emitIntrinsic(Intrinsic::MIPSReadDSPControl, Control);
      // POS >= 32 depends only on bits 6:5 of a wide POS, or bit 5 on o32.
      const auto BranchBits = mips::dspControlMask(1, S.Width == 8) & ~31u;
      Condition =
          S.binary(NdOp::INT_NOTEQUAL,
                   S.binary(NdOp::INT_AND, Control, NdVar::cst(BranchBits, 4)),
                   NdVar::cst(0, 4), 1);
    } else if (Opcode == mips::major::COP1 && ISARevision == 6) {
      const auto Bit = S.binary(NdOp::INT_AND, NdVar::reg(mipsreg::w(RT), 4),
                                NdVar::cst(1, 4));
      Condition = S.binary(RS == 9 ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL, Bit,
                           NdVar::cst(0, 4), 1);
    } else if (Opcode == mips::major::COP1 &&
               RS == 8) { // BC1F/T and likely variants
      // The R5900's comparisons write its one condition apart from FCSR.
      const auto Control =
          R5900 ? S.resize(NdVar::reg(mipsreg::FPCondition, 1), 4)
                : S.floatConditions(HistoricalISA != 0);
      const auto Bit =
          S.binary(NdOp::INT_AND, Control, NdVar::cst(1u << (RT >> 2), 4));
      Condition = S.binary(RT & 1 ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL, Bit,
                           NdVar::cst(0, 4), 1);
      Likely = RT & 2;
    } else if (Opcode == mips::major::COP1) {
      const bool Whole = RS == 11 || RS == 15;
      const bool Nonzero = (RS & 4) != 0;
      const uint16_t Bytes = Whole ? 8 : 1u << (RS & 3);
      const bool All = Whole != Nonzero;
      for (unsigned I = 0; I != 16u / Bytes; ++I) {
        const auto Test =
            S.binary(Nonzero ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
                     S.vectorElement(RT, I, Bytes), NdVar::cst(0, Bytes), 1);
        Condition = I ? S.binary(All ? NdOp::BOOL_AND : NdOp::BOOL_OR,
                                 Condition, Test, 1)
                      : Test;
      }
    } else if (Opcode == mips::major::COP0 || Opcode == mips::r5900::COP2) {
      // A branch on coprocessor 0's or 2's condition tests state no source
      // the lifter follows defines: on the R5900, the DMA controller's and
      // the vector unit's.
      throw UnliftedInstruction(
          Head.address, Head.mnemonic,
          "MIPS branch on a coprocessor 0 or 2 condition is not modeled");
    } else if (Opcode == mips::major::REGIMM) {
      Link = RT >= 16 ? 31 : 0;
      if (Link && RS == 31)
        throw UnliftedInstruction(Head.address, Head.mnemonic,
                                  "MIPS branch-and-link cannot test ra");
      Likely = (RT & 2) != 0;
      Condition =
          S.binary(NdOp::INT_SLESS, S.read(RS), NdVar::cst(0, S.Width), 1);
      if (RT & 1) {
        NdVar Inverted = S.makeTemp(1);
        S.emit(NdOp::BOOL_NOT, Inverted, {Condition});
        Condition = Inverted;
      }
    } else {
      Likely = Opcode >= mips::major::BEQL;
      const unsigned Kind = Opcode & 3;
      if (Kind >= 2 && RT)
        throw UnliftedInstruction(Head.address, Head.mnemonic,
                                  "unsupported MIPS zero-branch encoding");
      Condition = S.binary(Kind == 0   ? NdOp::INT_EQUAL
                           : Kind == 1 ? NdOp::INT_NOTEQUAL
                                       : NdOp::INT_SLESSEQUAL,
                           S.read(RS),
                           Kind < 2 ? S.read(RT) : NdVar::cst(0, S.Width), 1);
      if (Kind == 3) {
        NdVar Inverted = S.makeTemp(1);
        S.emit(NdOp::BOOL_NOT, Inverted, {Condition});
        Condition = Inverted;
      }
    }
  }
  if (Link)
    S.write(Link,
            NdVar::cst(Resume | (isMIPSCompressedMode(Mode) ? 1 : 0), S.Width));
  if constexpr (Timed)
    S.emitIntrinsic(Intrinsic::MIPSHistoricalRetire, {});
  const auto GuardFalsePath = [&] {
    NdVar Inverted = S.makeTemp(1);
    S.emit(NdOp::BOOL_NOT, Inverted, {Condition});
    S.emit(NdOp::COND_BR, {}, {NdVar::cst(Resume, S.Width), Inverted});
  };
  if (Likely)
    GuardFalsePath();

  LowDelaySlot Member;
  Member.Offset = Head.size;
  Member.Size = Slot ? Slot->size : 0;
  Member.FirstOp = static_cast<uint32_t>(Ops.size() - Begin);
  const int HeadSequence = S.Seq;
  if (Slot) {
    S.Addr = Slot->address;
    S.InsnSize = Slot->size;
    S.Seq = 0;
    if constexpr (Timed)
      S.emitIntrinsic(Intrinsic::MIPSHistoricalBegin, {},
                      {NdVar::cst(SlotCode->Word, 4),
                       NdVar::cst(FP32Registers, 1),
                       Conditional ? Condition : NdVar::cst(!ReadPC, 1)});
    const bool Lifted = (Timed && liftHistoricalSystem(S, SlotCode->Word)) ||
                        liftNonControl(S, *SlotCode, Head.address);
    if (!Lifted) {
      Ops.resize(Begin);
      throw UnliftedInstruction(Slot->address, Slot->mnemonic, Slot->op_str);
    }
    if constexpr (Timed)
      S.emitIntrinsic(Intrinsic::MIPSHistoricalRetire, {});
  }
  Member.OpCount = static_cast<uint32_t>(Ops.size() - Begin - Member.FirstOp);
  S.Addr = Head.address;
  S.InsnSize = Head.size;
  S.Seq = HeadSequence;
  if (ReadPC) {
    S.emit(NdOp::BRANCH, {}, {NdVar::cst(Resume, S.Width)});
  } else if (Link) {
    if (Conditional && !Likely)
      GuardFalsePath();
    S.emit(Destination.isConst() ? NdOp::CALL : NdOp::INDIR_CALL,
           NdVar::reg(mipsreg::V0, S.Width), {Destination});
  } else if (Return) {
    S.emit(NdOp::RETURN, {}, {Destination});
  } else if (Conditional && !Likely) {
    S.emit(NdOp::COND_BR, {}, {Destination, Condition});
  } else {
    S.emit(Destination.isConst() ? NdOp::BRANCH : NdOp::INDIR_BR, {},
           {Destination});
  }
  return Member;
}

} // namespace neverd
