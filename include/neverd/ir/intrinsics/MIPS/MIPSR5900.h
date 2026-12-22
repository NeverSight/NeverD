//===- MIPSR5900.h - The R5900's instruction set ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Which words the PlayStation 2's R5900 executes, shared by the decoder and
/// the lifter. Its core instructions are MIPS III's without doubleword
/// multiplication and division, LL/SC and their doubleword forms, LDC1 and
/// SDC1 and the floating formats of double precision and long words, with
/// MIPS IV's conditional moves and prefetch, as GCC describes the processor.
/// The Emotion Engine adds its own instructions: three-operand multiply and
/// multiply-add, a second multiply/divide pipeline with its own HI and LO,
/// the shift-amount register, 128-bit loads and stores and the multimedia
/// instructions on 128-bit registers, as GNU binutils encodes them.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_IR_INTRINSICS_MIPS_MIPSR5900_H
#define NEVERD_IR_INTRINSICS_MIPS_MIPSR5900_H

#include "neverd/ir/intrinsics/MIPS/MIPSHistoricalISA.h"

#include <cstdint>

namespace neverd::mips {

namespace r5900 {
inline constexpr unsigned SPECIAL = 0, REGIMM = 1, COP0 = 16, COP1 = 17,
                          COP2 = 18, COP1X = 19, MMI = 28, LQ = 30, SQ = 31,
                          LL = 48, LWC2 = 50, PREF = 51, LLD = 52, LDC1 = 53,
                          LQC2 = 54, SC = 56, SWC2 = 58, SCD = 60, SDC1 = 61,
                          SQC2 = 62;
// The multimedia groups' names, by the sa field.
inline constexpr const char *MMI0[32] = {
    "paddw",  "psubw",  "pcgtw",  "pmaxw",  "paddh",  "psubh",  "pcgth",
    "pmaxh",  "paddb",  "psubb",  "pcgtb",  nullptr,  nullptr,  nullptr,
    nullptr,  nullptr,  "paddsw", "psubsw", "pextlw", "ppacw",  "paddsh",
    "psubsh", "pextlh", "ppach",  "paddsb", "psubsb", "pextlb", "ppacb",
    nullptr,  nullptr,  "pext5",  "ppac5"};
inline constexpr const char *MMI1[32] = {
    nullptr,  "pabsw",  "pceqw",  "pminw",  "padsbh", "pabsh",  "pceqh",
    "pminh",  nullptr,  nullptr,  "pceqb",  nullptr,  nullptr,  nullptr,
    nullptr,  nullptr,  "padduw", "psubuw", "pextuw", nullptr,  "padduh",
    "psubuh", "pextuh", nullptr,  "paddub", "psubub", "pextub", "qfsrv",
    nullptr,  nullptr,  nullptr,  nullptr};
inline constexpr const char *MMI2[32] = {
    "pmaddw", nullptr,  "psllvw", "psrlvw", "pmsubw", nullptr,  nullptr,
    nullptr,  "pmfhi",  "pmflo",  "pinth",  nullptr,  "pmultw", "pdivw",
    "pcpyld", nullptr,  "pmaddh", "phmadh", "pand",   "pxor",   "pmsubh",
    "phmsbh", nullptr,  nullptr,  nullptr,  nullptr,  "pexeh",  "prevh",
    "pmulth", "pdivbw", "pexew",  "prot3w"};
inline constexpr const char *MMI3[32] = {
    "pmadduw", nullptr, nullptr, "psravw", nullptr, nullptr,   nullptr,
    nullptr,   "pmthi", "pmtlo", "pinteh", nullptr, "pmultuw", "pdivuw",
    "pcpyud",  nullptr, nullptr, nullptr,  "por",   "pnor",    nullptr,
    nullptr,   nullptr, nullptr, nullptr,  nullptr, "pexch",   "pcpyh",
    nullptr,   nullptr, "pexcw", nullptr};
} // namespace r5900

/// The name of the Emotion Engine's own instruction \p Word, or null for a
/// word that is no such instruction.
constexpr const char *r5900OwnMnemonic(uint32_t Word) {
  using namespace r5900;
  const unsigned Op = Word >> 26, RS = Word >> 21 & 31, RT = Word >> 16 & 31,
                 RD = Word >> 11 & 31, SA = Word >> 6 & 31, Fn = Word & 63;
  switch (Op) {
  case SPECIAL:
    if ((Fn == 24 || Fn == 25) && RD && !SA)
      return Fn == 24 ? "mult" : "multu";
    if (Fn == 40 && !RS && !RT && !SA)
      return "mfsa";
    if (Fn == 41 && !RT && !RD && !SA)
      return "mtsa";
    if (Fn == 15 && SA == 16 && !RS && !RT && !RD)
      return "sync.p";
    return nullptr;
  case REGIMM:
    if (RT == 24)
      return "mtsab";
    if (RT == 25)
      return "mtsah";
    return nullptr;
  case COP0:
    if (Word == 0x42000038)
      return "ei";
    if (Word == 0x42000039)
      return "di";
    return nullptr;
  case MMI:
    switch (Fn) {
    case 0:
      return "madd";
    case 1:
      return "maddu";
    case 4:
      return !RT && !SA ? "plzcw" : nullptr;
    case 8:
      return MMI0[SA];
    case 9:
      return MMI2[SA];
    case 16:
      return "mfhi1";
    case 17:
      return "mthi1";
    case 18:
      return "mflo1";
    case 19:
      return "mtlo1";
    case 24:
      return "mult1";
    case 25:
      return "multu1";
    case 26:
      return "div1";
    case 27:
      return "divu1";
    case 32:
      return "madd1";
    case 33:
      return "maddu1";
    case 40:
      return MMI1[SA];
    case 41:
      return MMI3[SA];
    case 48:
      return "pmfhl";
    case 49:
      return "pmthl";
    case 52:
      return "psllh";
    case 54:
      return "psrlh";
    case 55:
      return "psrah";
    case 60:
      return "psllw";
    case 62:
      return "psrlw";
    case 63:
      return "psraw";
    default:
      return nullptr;
    }
  case LQ:
    return "lq";
  case SQ:
    return "sq";
  case COP1:
    if (RS != 16)
      return nullptr;
    switch (Fn) {
    case 22:
      return "rsqrt.s";
    case 24:
      return "adda.s";
    case 25:
      return "suba.s";
    case 26:
      return "mula.s";
    case 28:
      return "madd.s";
    case 29:
      return "msub.s";
    case 30:
      return "madda.s";
    case 31:
      return "msuba.s";
    case 40:
      return "max.s";
    case 41:
      return "min.s";
    default:
      return nullptr;
    }
  default:
    return nullptr;
  }
}

/// Whether the R5900 executes \p Word as an instruction of the MIPS I-IV
/// instruction sets.
constexpr bool r5900StandardInstructionAvailable(uint32_t Word) {
  using namespace r5900;
  const unsigned Op = Word >> 26, RS = Word >> 21 & 31, RT = Word >> 16 & 31,
                 SA = Word >> 6 & 31, Fn = Word & 63;
  switch (Op) {
  case SPECIAL:
    if (Fn >= 28 && Fn <= 31)
      return false; // DMULT, DMULTU, DDIV, DDIVU
    if (Fn == 10 || Fn == 11)
      return !SA; // MOVZ and MOVN
    break;
  case PREF:
    return true;
  case LL:
  case LLD:
  case SC:
  case SCD:
  case LDC1:
  case SDC1:
  case LWC2:
  case SWC2:
  case COP1X:
  case MMI:
  case LQ:
  case SQ:
  case LQC2:
  case SQC2:
  case COP2:
    return false;
  case COP1:
    // Doubleword moves, and the formats of double precision and long words.
    if (RS == 1 || RS == 5 || RS == 17 || RS == 21)
      return false;
    if (RS == 8)
      return RT < 2; // BC1F and BC1T
    break;
  default:
    break;
  }
  return historicalInstructionAvailable(Word, 3);
}

} // namespace neverd::mips

#endif // NEVERD_IR_INTRINSICS_MIPS_MIPSR5900_H
