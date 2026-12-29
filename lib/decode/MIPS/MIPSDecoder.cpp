//===- MIPSDecoder.cpp - MIPS ASE physical decode adapters ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/MIPS/MIPSR5900.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalarFPOperations.h"
#include "neverd/lift/MIPS/MIPSDSP64.h"
#include "neverd/lift/MIPS/MIPSLifter.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/lift/MIPS/MicroMIPS64Release6.h"
#include "neverd/lift/MIPS/MicroMIPSLegacyFloat.h"
#include "neverd/lift/MIPS/MicroMIPSRelease6.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/Support/Compiler.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace neverd {
namespace {
const char *physicalMnemonic(csh Handle, unsigned ID) {
  switch (ID) {
#define NEVERD_MIPS_PHYSICAL_FORM(Name, Offset, Text)                          \
  case MIPSLifter::Name##ID:                                                   \
    return Text;
#include "neverd/lift/MIPS/MIPSPhysicalForms.def"
  default:
    return cs_insn_name(Handle, ID);
  }
}
constexpr std::array<mips_reg, 32> GPR = {
#define NEVERD_MIPS_GPR(Name, Index, O32, N64, Reg) Reg,
#include "neverd/lift/MIPS/MIPSRegisters.def"
};

/// Appends the text of the vector unit's macro instruction \p Word of
/// \p Form: its destination mask joins the mnemonic, a broadcast or
/// selected component the register it is taken from.
void vu0Text(uint32_t Word, mips::r5900::VU0Form Form, char *Mnemonic,
             size_t MnemonicBytes, char *Ops, size_t N) {
  using F = mips::r5900::VU0Form;
  constexpr char Component[4] = {'x', 'y', 'z', 'w'};
  const unsigned Dest = Word >> 21 & 15, FT = Word >> 16 & 31,
                 FS = Word >> 11 & 31, FD = Word >> 6 & 31;
  const bool Masked =
      Form != F::Integer && Form != F::IntegerAdd && Form != F::Call &&
      Form != F::CallRegister && Form != F::Fixed && Form != F::Divide &&
      Form != F::Root && Form != F::ToInteger && Form != F::RandomWrite;
  if (Masked) {
    size_t At = std::strlen(Mnemonic);
    if (At + 6 <= MnemonicBytes) {
      Mnemonic[At++] = '.';
      for (unsigned I = 0; I < 4; ++I)
        if (Dest >> (3 - I) & 1)
          Mnemonic[At++] = Component[I];
      Mnemonic[At] = 0;
    }
  }
  const char Bc = Component[Word & 3], Fsf = Component[Dest & 3],
             Ftf = Component[Dest >> 2];
  switch (Form) {
  case F::Three:
  case F::Outer:
    std::snprintf(Ops, N, "$vf%u, $vf%u, $vf%u", FD, FS, FT);
    break;
  case F::Broadcast:
    std::snprintf(Ops, N, "$vf%u, $vf%u, $vf%u%c", FD, FS, FT, Bc);
    break;
  case F::Quotient:
  case F::Immediate:
    std::snprintf(Ops, N, "$vf%u, $vf%u, $%c", FD, FS,
                  Form == F::Quotient ? 'Q' : 'I');
    break;
  case F::Accumulate:
  case F::AccOuter:
    std::snprintf(Ops, N, "$ACC, $vf%u, $vf%u", FS, FT);
    break;
  case F::AccBroadcast:
    std::snprintf(Ops, N, "$ACC, $vf%u, $vf%u%c", FS, FT, Bc);
    break;
  case F::AccQuotient:
  case F::AccImmediate:
    std::snprintf(Ops, N, "$ACC, $vf%u, $%c", FS,
                  Form == F::AccQuotient ? 'Q' : 'I');
    break;
  case F::Unary:
    std::snprintf(Ops, N, "$vf%u, $vf%u", FT, FS);
    break;
  case F::Clip:
    std::snprintf(Ops, N, "$vf%u, $vf%uw", FS, FT);
    break;
  case F::Integer:
    std::snprintf(Ops, N, "$vi%u, $vi%u, $vi%u", FD, FS, FT);
    break;
  case F::IntegerAdd:
    std::snprintf(Ops, N, "$vi%u, $vi%u, %d", FT, FS,
                  int(llvm::SignExtend32<5>(FD)));
    break;
  case F::Call:
    std::snprintf(Ops, N, "0x%x", (Word >> 6 & 0x7fff) * 8);
    break;
  case F::CallRegister:
    std::snprintf(Ops, N, "$vi%u", FS);
    break;
  case F::Divide:
    std::snprintf(Ops, N, "$Q, $vf%u%c, $vf%u%c", FS, Fsf, FT, Ftf);
    break;
  case F::Root:
    std::snprintf(Ops, N, "$Q, $vf%u%c", FT, Ftf);
    break;
  case F::ToInteger:
    std::snprintf(Ops, N, "$vi%u, $vf%u%c", FT, FS, Fsf);
    break;
  case F::FromInteger:
    std::snprintf(Ops, N, "$vf%u, $vi%u", FT, FS);
    break;
  case F::IntegerLoad:
  case F::IntegerStore:
    std::snprintf(Ops, N, "$vi%u, ($vi%u)", FT, FS);
    break;
  case F::LoadIncrement:
    std::snprintf(Ops, N, "$vf%u, ($vi%u++)", FT, FS);
    break;
  case F::StoreIncrement:
    std::snprintf(Ops, N, "$vf%u, ($vi%u++)", FS, FT);
    break;
  case F::LoadDecrement:
    std::snprintf(Ops, N, "$vf%u, (--$vi%u)", FT, FS);
    break;
  case F::StoreDecrement:
    std::snprintf(Ops, N, "$vf%u, (--$vi%u)", FS, FT);
    break;
  case F::RandomRead:
    std::snprintf(Ops, N, "$vf%u, $R", FT);
    break;
  case F::RandomWrite:
    std::snprintf(Ops, N, "$R, $vf%u%c", FS, Fsf);
    break;
  case F::Fixed:
  case F::None:
    Ops[0] = 0;
    break;
  }
}
} // namespace

bool Decoder::decodeR5900(const uint8_t *Bytes, uint32_t Word, const char *Name,
                          va_t Addr) {
  auto *DetailBuf = InsnBuf->detail;
  *InsnBuf = {};
  InsnBuf->detail = DetailBuf;
  InsnBuf->id = MIPSLifter::EmotionEngineID;
  InsnBuf->address = Addr;
  InsnBuf->size = 4;
  std::copy_n(Bytes, 4, InsnBuf->bytes);
  if (Text) {
    const unsigned Op = Word >> 26, RS = (Word >> 21) & 31,
                   RT = (Word >> 16) & 31, RD = (Word >> 11) & 31,
                   SA = (Word >> 6) & 31, Fn = Word & 63;
    const auto Reg = [](unsigned Index) {
      return getMIPS64O32RegName(mipsreg::r(Index), 8);
    };
    std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s", Name);
    auto &Ops = InsnBuf->op_str;
    const size_t N = sizeof(InsnBuf->op_str);
    if (Op == mips::r5900::LQ || Op == mips::r5900::SQ)
      std::snprintf(Ops, N, "$%s, %d($%s)", Reg(RT), int(int16_t(Word)),
                    Reg(RS));
    else if (Op == mips::r5900::LQC2 || Op == mips::r5900::SQC2)
      std::snprintf(Ops, N, "$vf%u, %d($%s)", RT, int(int16_t(Word)), Reg(RS));
    else if ((Op == mips::r5900::COP0 || Op == mips::r5900::COP2) && RS == 8) {
      uint64_t Target = Addr + 4 + (uint64_t(int64_t(int16_t(Word))) << 2);
      if (hasMIPS32BitAddressIn64BitGPR(TargetArch))
        Target = uint32_t(Target);
      std::snprintf(Ops, N, "0x%" PRIx64, Target);
    } else if (Op == mips::r5900::COP2 && (Word >> 25 & 1))
      vu0Text(Word, mips::r5900::r5900VU0Form(Word), InsnBuf->mnemonic,
              sizeof(InsnBuf->mnemonic), Ops, N);
    else if (Op == mips::r5900::COP2)
      std::snprintf(Ops, N, "$%s, $%s%u", Reg(RT), RS & 1 ? "vf" : "vi", RD);
    else if (Op == mips::r5900::COP0 && RD == 25)
      std::snprintf(Ops, N, "$%s, %u", Reg(RT), (Word >> 1) & 31);
    else if (Op == mips::r5900::COP0 && RD == 24)
      std::snprintf(Ops, N, "$%s", Reg(RT));
    else if (Op == mips::r5900::REGIMM)
      std::snprintf(Ops, N, "$%s, %u", Reg(RS), Word & 0xffff);
    else if (Op == mips::r5900::COP1) {
      // The forms that write the accumulator name no fd.
      if (Fn == 24 || Fn == 25 || Fn == 26 || Fn == 30 || Fn == 31)
        std::snprintf(Ops, N, "$f%u, $f%u", RD, RT);
      else
        std::snprintf(Ops, N, "$f%u, $f%u, $f%u", SA, RD, RT);
    } else if (Op == mips::r5900::COP0 || (Op == 0 && Fn == 15))
      Ops[0] = 0;
    else if (Op == 0 && Fn == 40)
      std::snprintf(Ops, N, "$%s", Reg(RD));
    else if (Op == 0 && Fn == 41)
      std::snprintf(Ops, N, "$%s", Reg(RS));
    else if (Op == mips::r5900::MMI && (Fn == 16 || Fn == 18 || Fn == 48 ||
                                        (Fn == 9 && (SA == 8 || SA == 9))))
      std::snprintf(Ops, N, "$%s", Reg(RD));
    else if (Op == mips::r5900::MMI && (Fn == 17 || Fn == 19 || Fn == 49 ||
                                        (Fn == 41 && (SA == 8 || SA == 9))))
      std::snprintf(Ops, N, "$%s", Reg(RS));
    else if (Op == mips::r5900::MMI && (Fn == 26 || Fn == 27))
      std::snprintf(Ops, N, "$%s, $%s", Reg(RS), Reg(RT));
    else if (Op == mips::r5900::MMI && Fn >= 52)
      std::snprintf(Ops, N, "$%s, $%s, %u", Reg(RD), Reg(RT), SA);
    else
      std::snprintf(Ops, N, "$%s, $%s, $%s", Reg(RD), Reg(RS), Reg(RT));
  }
  if (Detail)
    *DetailBuf = {};
  return true;
}

bool Decoder::decodeMIPSReservation(const uint8_t *Bytes, uint32_t Word,
                                    va_t Addr) {
  const auto R = mips::r6Reservation(Word);
  const bool Wide = isMIPS64(TargetArch);
  if (!R || (!Wide && R->ElementBytes == 8))
    return false;
  unsigned ID;
  switch (R->Id) {
#define NEVERD_MIPS_RESERVATION(Code, Width, Pair, Load, LID, LM, Store, SID,  \
                                SM, CSLoad, CSStore)                           \
  case Intrinsic::Load:                                                        \
    ID = CSLoad;                                                               \
    break;                                                                     \
  case Intrinsic::Store:                                                       \
    ID = CSStore;                                                              \
    break;
#include "neverd/ir/intrinsics/MIPS/MIPSReservation.def"
  default:
    llvm_unreachable("unknown MIPS reservation transfer");
  }
  auto *DetailBuf = InsnBuf->detail;
  *InsnBuf = {};
  InsnBuf->detail = DetailBuf;
  InsnBuf->id = ID;
  InsnBuf->address = Addr;
  InsnBuf->size = 4;
  std::copy_n(Bytes, 4, InsnBuf->bytes);
  const unsigned RS = (Word >> 21) & 31, RT = (Word >> 16) & 31,
                 RD = (Word >> 11) & 31;
  const auto Offset = R->Paired ? 0 : int(llvm::SignExtend64<9>(Word >> 7));
  if (Text) {
    const auto RegName = [&](unsigned Reg) {
      return Wide ? getMIPS64RegName(mipsreg::r(Reg), 8)
                  : getMIPS32RegName(mipsreg::r(Reg), 4);
    };
    std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                  physicalMnemonic(Handle, ID));
    if (R->Paired)
      std::snprintf(InsnBuf->op_str, sizeof(InsnBuf->op_str), "$%s, $%s, ($%s)",
                    RegName(RT), RegName(RD), RegName(RS));
    else
      std::snprintf(InsnBuf->op_str, sizeof(InsnBuf->op_str), "$%s, %d($%s)",
                    RegName(RT), Offset, RegName(RS));
  }
  if (Detail) {
    *DetailBuf = {};
    auto &M = DetailBuf->mips;
    auto &First = M.operands[M.op_count++];
    First.type = MIPS_OP_REG;
    First.reg = GPR[RT];
    First.access = R->Store ? CS_AC_READ_WRITE : CS_AC_WRITE;
    if (R->Paired) {
      auto &Second = M.operands[M.op_count++];
      Second.type = MIPS_OP_REG;
      Second.reg = GPR[RD];
      Second.access = R->Store ? CS_AC_READ : CS_AC_WRITE;
    }
    auto &Mem = M.operands[M.op_count++];
    Mem.type = MIPS_OP_MEM;
    Mem.mem = {GPR[RS], Offset};
    Mem.access = R->Store ? CS_AC_WRITE : CS_AC_READ;
  }
  return true;
}

bool Decoder::decodeMicroMIPSRelease6(const uint8_t *Bytes, size_t Len,
                                      va_t Addr) {
  if (Len < 2)
    return false;
  const bool Little = archLittleEndian(TargetArch);
  const auto First = readTargetEndian<uint16_t>(Bytes, Little);
  const unsigned Major = First >> 10;
  const unsigned Size = MIPSLifter::microInstructionBytes(First);
  if (Len < Size)
    return false;
  const uint32_t Word = Size == 2
                            ? First
                            : (uint32_t(First) << 16) |
                                  readTargetEndian<uint16_t>(Bytes + 2, Little);
  if (Size == 4) {
    if (auto FP = mips::microR6Float(Word)) {
      if (((*FP & 0xffc00030) == 0x46800010) ||
          ((*FP & 0xffc0003c) == 0x4600001c))
        return decodeR6FloatCompare(Bytes, *FP, Addr);
      const bool Branch = Major == 0x10;
      if (!decodeMIPSEquivalent(Bytes, *FP, Addr, Branch))
        return false;
      if (Branch) {
        InsnBuf->id =
            (Word >> 21 & 31) == 8 ? MIPS_INS_BC1EQZC : MIPS_INS_BC1NEZC;
        if (Text)
          std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                        cs_insn_name(Handle, InsnBuf->id));
      }
      return true;
    }
  }
  if (Size == 4 && Major == 0x18 && ((Word >> 12) & 1)) {
    const auto Classic = mips::microR6Reservation(Word);
    return Classic && decodeMIPSReservation(Bytes, *Classic, Addr);
  }
  if (Size == 4 && isMIPS64(TargetArch)) {
    if (Major == 0x1e) // The shared PCREL group includes LDPC and LWUPC.
      return decodeMIPSEquivalent(Bytes, (59u << 26) | (Word & 0x03ffffff),
                                  Addr);
    if (const auto Wide = mips::micro64R6Word(Word))
      return decodeMIPSEquivalent(Bytes, *Wide, Addr);
  }
  if (Size == 4 && Major == 0) {
    if (const auto Alu = mips::microR6ScaledALU(Word))
      return decodeMIPSEquivalent(Bytes, *Alu, Addr);
    if (const auto Hw = mips::microR6HardwareRegister(Word))
      return decodeMIPSHardwareRegister(Bytes, *Hw, Addr);
  }
  if (Size == 4 && (Major == 8 || Major == 0x18))
    if (const auto Cache = mips::microR6Cache(Word))
      return decodeMIPSEquivalent(Bytes, *Cache, Addr);
  const auto Branch = mips::microR6Compact(Word, Size);
  const bool Indexed =
      Size == 4 && (Major == 0x20 || Major == 0x28) && !(Word & 0x03e00000);
  const uint8_t *Code = Bytes;
  std::array<uint8_t, 4> Corrected;
  if (Indexed) {
    // The physical decoder interchanges the JIC and JIALC majors. Reuse its
    // correct operand and implicit link metadata for the actual instruction.
    std::copy_n(Bytes, Size, Corrected.begin());
    Corrected[Little ? 1 : 0] ^= 0x20;
    Code = Corrected.data();
  }
  uint64_t PC = Addr;
  size_t Remaining = Size;
  if (!cs_disasm_iter(Handle, &Code, &Remaining, &PC, InsnBuf) ||
      InsnBuf->size != Size)
    return false;
  if (Indexed)
    std::copy_n(Bytes, Size, InsnBuf->bytes);
  if (Branch && !Indexed) {
    const auto Target = MIPS->r6BranchTarget(*Branch, Addr, Size);
    if (Detail) {
      auto &M = InsnBuf->detail->mips;
      if (M.op_count && M.operands[M.op_count - 1].type == MIPS_OP_IMM)
        M.operands[M.op_count - 1].imm = Target;
    }
    if (Text) {
      char *Comma = std::strrchr(InsnBuf->op_str, ',');
      char *Out = Comma ? Comma + 1 : InsnBuf->op_str;
      std::snprintf(Out, sizeof(InsnBuf->op_str) - (Out - InsnBuf->op_str),
                    "%s0x%" PRIx64, Comma ? " " : "", Target);
    }
  }
  return true;
}

// Keep PS operand construction out of the common ASE decoder's register frame.
LLVM_ATTRIBUTE_NOINLINE bool
Decoder::decodeMIPSPairedSingle(const uint8_t *Bytes, uint32_t Physical,
                                va_t Addr) {
  // Missing PS forms reuse the scalar forms' operand roles. The catalog
  // owns arithmetic admission; the public record keeps the physical bytes.
  if (const auto Id = mips::scalarFPArithmetic(Physical, MIPSISARevision);
      Id && mips::scalarFPOperation(*Id).isPairedSingle()) {
    const auto Equivalent =
        Physical >> 26 == 19 ? Physical & ~6u : Physical & ~(6u << 21);
    if (!decodeMIPSEquivalent(Bytes, Equivalent, Addr))
      return false;
    InsnBuf->id = MIPS_INS_ENDING + 0x1000 + unsigned(*Id) -
                  unsigned(Intrinsic::MIPSFPADD_S);
    if (Text)
      std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                    mips::scalarFPOperation(*Id).Mnemonic);
    return true;
  }
  const unsigned Fn = Physical & 63, FT = Physical >> 16 & 31;
  unsigned ID = 0;
  const char *Mnemonic = nullptr;
  uint32_t Equivalent = Physical & ~(6u << 21);
  switch (Physical & 0xffe0003f) {
#define NEVERD_MIPS_PAIRED_DECODE(Word, PublicID, Name, Scalar, Unary)         \
  case Word:                                                                   \
    if (Unary && FT)                                                           \
      return false;                                                            \
    Mnemonic = Name;                                                           \
    ID = PublicID;                                                             \
    Equivalent = (Physical & 0x001fffc0) | Scalar;                             \
    break;
#include "neverd/lift/MIPS/MIPSPairedSingleDecode.def"
  }
  if (Physical >> 21 == 0x236) {
    if (Fn == 6 && !FT)
      ID = MIPSLifter::MovePairedSingleID;
    else if (Fn == 17 && !(FT & 6))
      ID = FT & 1 ? MIPSLifter::MoveTruePairedSingleID
                  : MIPSLifter::MoveFalsePairedSingleID;
    else if (Fn == 18 || Fn == 19)
      ID = Fn == 18 ? MIPSLifter::MoveZeroPairedSingleID
                    : MIPSLifter::MoveNonzeroPairedSingleID;
  }
  const bool Align = (Physical & 0xfc00003f) == 0x4c00001e;
  if (Align) {
    ID = MIPSLifter::AlignPairedSingleID;
    Equivalent = (Physical & 0x001fffc0) | 0x46000000; // ADD.S operand roles
  }
  if (ID) {
    if (!decodeMIPSEquivalent(Bytes, Equivalent, Addr))
      return false;
    InsnBuf->id = ID;
    if (Text)
      std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                    Mnemonic ? Mnemonic : physicalMnemonic(Handle, ID));
    if (Align) {
      const unsigned RS = Physical >> 21 & 31;
      if (Detail) {
        auto &M = InsnBuf->detail->mips;
        auto &Last = M.operands[M.op_count++];
        Last = {};
        Last.type = MIPS_OP_REG;
        Last.reg = GPR[RS];
        Last.access = CS_AC_READ;
      }
      if (Text) {
        const auto Name = isMIPS64(TargetArch)
                              ? getMIPS64RegName(mipsreg::r(RS), 8)
                              : getMIPS32RegName(mipsreg::r(RS), 4);
        const auto End = std::strlen(InsnBuf->op_str);
        std::snprintf(InsnBuf->op_str + End, sizeof(InsnBuf->op_str) - End,
                      ", $%s", Name);
      }
    }
    return true;
  }
  return false;
}

std::optional<bool> Decoder::decodeMIPSDSP64(const uint8_t *Bytes, size_t Len,
                                             va_t Addr) {
  if (Len < 4)
    return std::nullopt;
  const auto Physical =
      readTargetEndian<uint32_t>(Bytes, archLittleEndian(TargetArch));
  const auto Packed = mips::dsp64PackedForm(Physical);
  if (!Packed)
    return std::nullopt;
  if (!decodeMIPSEquivalent(Bytes, Packed->OperandTemplate, Addr))
    return false;
  InsnBuf->id = MIPS_INS_ENDING + 32 + (Physical & 0x7ff);
  if (Text)
    std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                  Packed->Mnemonic);
  if (Packed->LastImmediate) {
    // Capstone populates MIPS operands while rendering. Classification-only
    // decoding has no last operand, even with its detail option enabled.
    if (Detail && Text) {
      auto &Operands = InsnBuf->detail->mips;
      Operands.operands[Operands.op_count - 1].imm = *Packed->LastImmediate;
    }
    if (Text) {
      char *Out = std::strrchr(InsnBuf->op_str, ',') + 1;
      std::snprintf(Out, sizeof(InsnBuf->op_str) - (Out - InsnBuf->op_str),
                    " %d", int(*Packed->LastImmediate));
    }
  }
  return true;
}

bool Decoder::decodeMIPSASE(const uint8_t *Bytes, size_t Len, va_t Addr) {
  if (Len < 4)
    return false;
  const bool Little = archLittleEndian(TargetArch);
  const auto Physical = readTargetEndian<uint32_t>(Bytes, Little);
  const bool NAL = MIPSISARevision == 6 && Physical >> 16 == 0x0410;
  const bool RFE =
      Physical == 0x42000010 && MIPSHistoricalISA && MIPSHistoricalISA <= 2;
  const bool ERET = Physical == 0x42000018 && MIPSHistoricalISA >= 2 &&
                    MIPSHistoricalISA <= 3;
  if (NAL || RFE || ERET) {
    // Capstone omits NAL, RFE and the MIPS II implementation of ERET.
    // All have no explicit operands; their implicit state differs.
    cs_detail *D = InsnBuf->detail;
    *InsnBuf = {};
    InsnBuf->detail = D;
    InsnBuf->id = NAL   ? MIPSLifter::NoOpAndLinkID
                  : RFE ? MIPSLifter::RestoreFromExceptionID
                        : unsigned(MIPS_INS_ERET);
    InsnBuf->address = Addr;
    InsnBuf->size = 4;
    std::copy_n(Bytes, 4, InsnBuf->bytes);
    if (Text)
      std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                    physicalMnemonic(Handle, InsnBuf->id));
    if (Detail) {
      *D = {};
      if (NAL) {
        D->regs_read[D->regs_read_count++] = MIPS_REG_PC;
        D->regs_write[D->regs_write_count++] = MIPS_REG_RA;
      } else {
        D->regs_read[D->regs_read_count++] = MIPS_REG_COP012;
        D->regs_write[D->regs_write_count++] = MIPS_REG_COP012;
        if (ERET) {
          D->regs_read[D->regs_read_count++] = MIPS_REG_COP014;
          if (MIPSHistoricalISA == 3)
            D->regs_read[D->regs_read_count++] = MIPS_REG_COP030;
          D->regs_write[D->regs_write_count++] = MIPS_REG_PC;
        }
      }
    }
    return true;
  }
  if (MIPSISARevision == 6) {
    if ((Physical & 0xffc00030) == 0x46800010)
      return decodeR6FloatCompare(Bytes, Physical, Addr);
    const unsigned RS = (Physical >> 21) & 31;
    if ((Physical & 0xfc0007f8) == 0x40000000 && (RS == 2 || RS == 6)) {
      // MFHC0/MTHC0 have the same operand roles as MFC0/MTC0.
      if (!decodeMIPSEquivalent(Bytes, Physical & ~(2u << 21), Addr))
        return false;
      InsnBuf->id = RS == 2 ? MIPS_INS_MFHC0 : MIPS_INS_MTHC0;
      if (Text)
        std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                      cs_insn_name(Handle, InsnBuf->id));
      return true;
    }
  }
  if (!isMIPSCompressedMode(CurrentMode) &&
      decodeMIPSHardwareRegister(Bytes, Physical, Addr))
    return true;
  if (isMIPS64(TargetArch) && CurrentMode != InstructionMode::MicroMIPS) {
    if (MIPS->isDSPIndexedDoubleword(Physical)) {
      if (!decodeMIPSEquivalent(Bytes, Physical & ~0x200u, Addr))
        return false;
      InsnBuf->id = MIPSLifter::IndexedLoadDoublewordID;
      if (Text)
        std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                      physicalMnemonic(Handle, InsnBuf->id));
      return true;
    }
  }
  if (CurrentMode != InstructionMode::MicroMIPS)
    return MIPSISARevision != 6 && CurrentMode != InstructionMode::MIPS16 &&
           (Physical >> 26 == 17 || Physical >> 26 == 19) &&
           decodeMIPSPairedSingle(Bytes, Physical, Addr);
  const uint32_t MicroPhysical =
      uint32_t(readTargetEndian<uint16_t>(Bytes, Little)) << 16 |
      readTargetEndian<uint16_t>(Bytes + 2, Little);
  if (MIPSISARevision != 6)
    if (const auto FP = mips::microLegacyFloat(MicroPhysical))
      return decodeMIPSEquivalent(Bytes, *FP, Addr,
                                  MIPSLifter::hasDelaySlot(*FP)) ||
             decodeMIPSPairedSingle(Bytes, *FP, Addr);
  auto Classic =
      isMIPS64(TargetArch) ? mips::micro64Word(MicroPhysical) : std::nullopt;
  if (!Classic)
    Classic = MIPS->microASEWord(MicroPhysical);
  if (!Classic)
    return false;
  return decodeMIPSEquivalent(Bytes, *Classic, Addr,
                              MIPSLifter::hasDelaySlot(*Classic));
}

bool Decoder::decodeR6FloatCompare(const uint8_t *Bytes, uint32_t Classic,
                                   va_t Addr) {
  const auto Id = mips::scalarFPArithmetic(Classic);
  const auto Equivalent =
      (Classic & 0xffc00030) == 0x46800010 ? Classic & ~16u : Classic;
  if (!Id || !decodeMIPSEquivalent(Bytes, Equivalent, Addr))
    return false;
  // Capstone omits complemented symmetric predicates and interchanges MINA
  // with MAX. Their decoded counterparts have the same operand and FCSR roles.
  InsnBuf->id = MIPS_INS_ENDING + 0x1000 + unsigned(*Id) -
                unsigned(Intrinsic::MIPSFPADD_S);
  if (Text)
    std::snprintf(InsnBuf->mnemonic, sizeof(InsnBuf->mnemonic), "%s",
                  mips::scalarFPOperation(*Id).Mnemonic);
  return true;
}

bool Decoder::decodeMIPSHardwareRegister(const uint8_t *Bytes, uint32_t Word,
                                         va_t Addr) {
  const auto Key = mips::hardwareRegisterKey(Word, MIPSISARevision);
  const unsigned RT = (Word >> 16) & 31;
  // Capstone only decodes HWR29. Restore the actual hardware operand in
  // both the detail and the spelling, keeping the physical bytes.
  if (!Key || !decodeMIPSEquivalent(Bytes, 0x7c00e83b | (RT << 16), Addr))
    return false;
  const unsigned RD = *Key & 31, Selector = *Key >> 5;
  if (Detail) {
    auto &M = InsnBuf->detail->mips;
    M.op_count = 2;
    M.operands[0].type = MIPS_OP_REG;
    M.operands[0].reg = GPR[RT];
    M.operands[0].access = CS_AC_WRITE;
    M.operands[1].type = MIPS_OP_REG;
    M.operands[1].reg = static_cast<mips_reg>(MIPS_REG_HWR0 + RD);
    M.operands[1].access = CS_AC_READ;
    if (Selector) {
      auto &Sel = M.operands[M.op_count++];
      Sel = {};
      Sel.type = MIPS_OP_IMM;
      Sel.imm = Selector;
      Sel.access = CS_AC_READ;
    }
  }
  if (Text) {
    const auto Name = isMIPS64(TargetArch)
                          ? getMIPS64RegName(mipsreg::r(RT), 8)
                          : getMIPS32RegName(mipsreg::r(RT), 4);
    if (Selector)
      std::snprintf(InsnBuf->op_str, sizeof(InsnBuf->op_str), "$%s, $%u, %u",
                    Name, RD, Selector);
    else
      std::snprintf(InsnBuf->op_str, sizeof(InsnBuf->op_str), "$%s, $%u", Name,
                    RD);
  }
  return true;
}

bool Decoder::decodeMIPSEquivalent(const uint8_t *Bytes, uint32_t Classic,
                                   va_t Addr, bool HalfwordBranch) {
  const bool Little = archLittleEndian(TargetArch);
  const bool Micro = CurrentMode == InstructionMode::MicroMIPS;
  // Capstone has classic MSA and DSP tables for forms missing in its
  // microMIPS tables. Preserve physical bytes and address in the public record.
  if (Micro && !MicroASEHandle) {
    const auto Mode = static_cast<cs_mode>(
        (MIPSISARevision == 6
             ? (isMIPS64(TargetArch)
                    ? CS_MODE_MIPS64R6 |
                          (isMIPSN32(TargetArch) ? 0 : CS_MODE_MIPS_PTR64)
                    : CS_MODE_MIPS32R6)
         : MIPSISARevision == 5
             ? (isMIPS64(TargetArch) ? CS_MODE_MIPS64R5 : CS_MODE_MIPS32R5)
         : isMIPS64(TargetArch) ? CS_MODE_MIPS64R2
                                : CS_MODE_MIPS32R2) |
        (Little ? CS_MODE_LITTLE_ENDIAN : CS_MODE_BIG_ENDIAN));
    if (cs_open(CS_ARCH_MIPS, Mode, &MicroASEHandle) != CS_ERR_OK)
      return false;
    cs_option(MicroASEHandle, CS_OPT_DETAIL, Detail ? CS_OPT_ON : CS_OPT_OFF);
    cs_option(MicroASEHandle, CS_OPT_TEXT, Text ? CS_OPT_ON : CS_OPT_OFF);
  }
  uint8_t Encoded[4];
  llvm::support::endian::write32(Encoded, Classic,
                                 Little ? llvm::endianness::little
                                        : llvm::endianness::big);
  const uint8_t *Code = Encoded;
  size_t Size = sizeof(Encoded);
  // Classic branch operands are rendered with displacement * 4, micro with * 2.
  uint64_t PC = Addr;
  if (HalfwordBranch) {
    const int64_t Offset = int16_t(Classic);
    const auto Target = Addr + 4 + Offset * 2;
    PC = (isMIPS64(TargetArch) ? Target : uint32_t(Target)) - (4 + Offset * 4);
  }
  InsnBuf->illegal = false;
  if (!cs_disasm_iter(Micro ? MicroASEHandle : Handle, &Code, &Size, &PC,
                      InsnBuf))
    return false;
  InsnBuf->address = Addr;
  std::copy_n(Bytes, 4, InsnBuf->bytes);
  return true;
}

} // namespace neverd
