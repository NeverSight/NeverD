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
/// the shift-amount register, 128-bit loads and stores, the multimedia
/// instructions on 128-bit registers, its breakpoint and performance counter
/// registers, and the vector unit's macro instructions with the moves, loads
/// and stores of its registers, as GNU binutils encodes them.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_IR_INTRINSICS_MIPS_MIPSR5900_H
#define NEVERD_IR_INTRINSICS_MIPS_MIPSR5900_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/MIPS/MIPSHistoricalISA.h"

#include <cstdint>
#include <optional>

namespace neverd::mips {

namespace r5900 {
inline constexpr unsigned SPECIAL = 0, REGIMM = 1, COP0 = 16, COP1 = 17,
                          COP2 = 18, COP1X = 19, MMI = 28, LQ = 30, SQ = 31,
                          CACHE = 47, LL = 48, LWC1 = 49, LWC2 = 50, PREF = 51,
                          LLD = 52, LDC1 = 53, LQC2 = 54, SC = 56, SWC1 = 57,
                          SWC2 = 58, SCD = 60, SDC1 = 61, SQC2 = 62;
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

/// The vector unit's macro instructions, COP2 words with bit 25 set, by
/// the function field below 60, then by bits 10:6 and 1:0 of the rest.
inline constexpr const char *VU0Lower[60] = {
    "vaddx",   "vaddy",    "vaddz",  "vaddw",  "vsubx",   "vsuby",  "vsubz",
    "vsubw",   "vmaddx",   "vmaddy", "vmaddz", "vmaddw",  "vmsubx", "vmsuby",
    "vmsubz",  "vmsubw",   "vmaxx",  "vmaxy",  "vmaxz",   "vmaxw",  "vminix",
    "vminiy",  "vminiz",   "vminiw", "vmulx",  "vmuly",   "vmulz",  "vmulw",
    "vmulq",   "vmaxi",    "vmuli",  "vminii", "vaddq",   "vmaddq", "vaddi",
    "vmaddi",  "vsubq",    "vmsubq", "vsubi",  "vmsubi",  "vadd",   "vmadd",
    "vmul",    "vmax",     "vsub",   "vmsub",  "vopmsub", "vmini",  "viadd",
    "visub",   "viaddi",   nullptr,  "viand",  "vior",    nullptr,  nullptr,
    "vcallms", "vcallmsr", nullptr,  nullptr};
inline constexpr const char *VU0Upper[68] = {
    "vaddax",  "vadday",  "vaddaz",  "vaddaw",  "vsubax",  "vsubay",  "vsubaz",
    "vsubaw",  "vmaddax", "vmadday", "vmaddaz", "vmaddaw", "vmsubax", "vmsubay",
    "vmsubaz", "vmsubaw", "vitof0",  "vitof4",  "vitof12", "vitof15", "vftoi0",
    "vftoi4",  "vftoi12", "vftoi15", "vmulax",  "vmulay",  "vmulaz",  "vmulaw",
    "vmulaq",  "vabs",    "vmulai",  "vclipw",  "vaddaq",  "vmaddaq", "vaddai",
    "vmaddai", "vsubaq",  "vmsubaq", "vsubai",  "vmsubai", "vadda",   "vmadda",
    "vmula",   nullptr,   "vsuba",   "vmsuba",  "vopmula", "vnop",    "vmove",
    "vmr32",   nullptr,   nullptr,   "vlqi",    "vsqi",    "vlqd",    "vsqd",
    "vdiv",    "vsqrt",   "vrsqrt",  "vwaitq",  "vmtir",   "vmfir",   "vilwr",
    "viswr",   "vrnext",  "vrget",   "vrinit",  "vrxor"};

/// How a vector-unit macro instruction names its operands. VF registers
/// are 128-bit vectors of four floats, x the lowest, which most forms
/// write only in the components of the destination mask in bits 24:21,
/// x the highest bit; VI registers hold 16-bit integers.
enum class VU0Form : uint8_t {
  None,
  Three,          ///< .dest fd, fs, ft
  Broadcast,      ///< .dest fd, fs, ft's component in bits 1:0
  Quotient,       ///< .dest fd, fs, Q
  Immediate,      ///< .dest fd, fs, I
  Accumulate,     ///< .dest ACC, fs, ft
  AccBroadcast,   ///< .dest ACC, fs, ft's component
  AccQuotient,    ///< .dest ACC, fs, Q
  AccImmediate,   ///< .dest ACC, fs, I
  Outer,          ///< .xyz fd, fs, ft
  AccOuter,       ///< .xyz ACC, fs, ft
  Unary,          ///< .dest ft, fs
  Clip,           ///< .xyz fs, ft.w
  Integer,        ///< id, is, it
  IntegerAdd,     ///< it, is, a signed 5-bit immediate
  Call,           ///< an unsigned 15-bit microinstruction address / 8
  CallRegister,   ///< is
  Fixed,          ///< no operands
  Divide,         ///< Q, fs's component in bits 22:21, ft's in 24:23
  Root,           ///< Q, ft's component in bits 24:23
  ToInteger,      ///< it, fs's component in bits 22:21
  FromInteger,    ///< .dest ft, is
  IntegerLoad,    ///< .one component it, (is)
  IntegerStore,   ///< .one component it, (is)
  LoadIncrement,  ///< .dest ft, (is++)
  StoreIncrement, ///< .dest fs, (it++)
  LoadDecrement,  ///< .dest ft, (--is)
  StoreDecrement, ///< .dest fs, (--it)
  RandomRead,     ///< .dest ft, R
  RandomWrite,    ///< R, fs's component in bits 22:21
};

/// The operand form of the vector-unit macro instruction \p Word, or None
/// for a word that is no such instruction or sets a field its form leaves
/// clear.
constexpr VU0Form r5900VU0Form(uint32_t Word) {
  if (Word >> 26 != COP2 || !(Word >> 25 & 1))
    return VU0Form::None;
  const unsigned Dest = Word >> 21 & 15, FT = Word >> 16 & 31,
                 FS = Word >> 11 & 31, Fn = Word & 63;
  const auto Clear = [&](VU0Form Form, bool Valid) {
    return Valid ? Form : VU0Form::None;
  };
  if (Fn < 60) {
    if (!VU0Lower[Fn])
      return VU0Form::None;
    if (Fn < 28)
      return VU0Form::Broadcast;
    switch (Fn) {
    case 28:
    case 32:
    case 33:
    case 36:
    case 37:
      return Clear(VU0Form::Quotient, !FT);
    case 29:
    case 30:
    case 31:
    case 34:
    case 35:
    case 38:
    case 39:
      return Clear(VU0Form::Immediate, !FT);
    case 46:
      return Clear(VU0Form::Outer, Dest == 14);
    case 48:
    case 49:
    case 52:
    case 53:
      return Clear(VU0Form::Integer, !Dest);
    case 50:
      return Clear(VU0Form::IntegerAdd, !Dest);
    case 56:
      return Clear(VU0Form::Call, !Dest);
    case 57:
      return Clear(VU0Form::CallRegister, !Dest && !FT);
    default:
      return VU0Form::Three;
    }
  }
  const unsigned Index = (Word >> 6 & 31) << 2 | (Fn & 3);
  if (Index >= 68 || !VU0Upper[Index])
    return VU0Form::None;
  const bool OneComponent = Dest == 8 || Dest == 4 || Dest == 2 || Dest == 1;
  if (Index < 16 || (Index >= 24 && Index < 28))
    return VU0Form::AccBroadcast;
  switch (Index) {
  case 28:
  case 32:
  case 33:
  case 36:
  case 37:
    return Clear(VU0Form::AccQuotient, !FT);
  case 30:
  case 34:
  case 35:
  case 38:
  case 39:
    return Clear(VU0Form::AccImmediate, !FT);
  case 31:
    return Clear(VU0Form::Clip, Dest == 14);
  case 40:
  case 41:
  case 42:
  case 44:
  case 45:
    return VU0Form::Accumulate;
  case 46:
    return Clear(VU0Form::AccOuter, Dest == 14);
  case 47:
  case 59:
    return Clear(VU0Form::Fixed, !Dest && !FT && !FS);
  case 52:
    return VU0Form::LoadIncrement;
  case 53:
    return VU0Form::StoreIncrement;
  case 54:
    return VU0Form::LoadDecrement;
  case 55:
    return VU0Form::StoreDecrement;
  case 56:
  case 58:
    return VU0Form::Divide;
  case 57:
    return Clear(VU0Form::Root, (Dest & 3) == 1 && !FS);
  case 60:
    return Clear(VU0Form::ToInteger, !(Dest & 12));
  case 61:
    return VU0Form::FromInteger;
  case 62:
    return Clear(VU0Form::IntegerLoad, OneComponent);
  case 63:
    return Clear(VU0Form::IntegerStore, OneComponent);
  case 64:
  case 65:
    return Clear(VU0Form::RandomRead, !FS);
  case 66:
  case 67:
    return Clear(VU0Form::RandomWrite, !(Dest & 12) && !FT);
  default:
    return VU0Form::Unary;
  }
}

/// The name of the vector-unit macro instruction \p Word without its
/// destination mask, or null.
constexpr const char *r5900VU0Mnemonic(uint32_t Word) {
  if (r5900VU0Form(Word) == VU0Form::None)
    return nullptr;
  const unsigned Fn = Word & 63;
  return Fn < 60 ? VU0Lower[Fn] : VU0Upper[(Word >> 6 & 31) << 2 | (Fn & 3)];
}
} // namespace r5900

/// One of the R5900's floating-point operations, which are not IEEE 754's:
/// they round toward zero, take no infinities or NaNs, an exponent of all
/// ones being an ordinary number, and read and write denormals as zero. The
/// lifter keeps each as a native operation whose inputs are the 32-bit
/// values it reads, fs, ft and the accumulator in that order as it reads
/// them, and whose result is the value it writes to fd or the accumulator,
/// or the byte of its condition.
struct R5900FloatForm {
  Intrinsic Id;
  const char *Name;
  unsigned Format, Function;
  bool ReadsFS, ReadsFT, ReadsAccumulator;
  bool WritesAccumulator, WritesCondition;
  constexpr unsigned arity() const {
    return ReadsFS + ReadsFT + ReadsAccumulator;
  }
  constexpr unsigned resultBytes() const { return WritesCondition ? 1 : 4; }
  /// The instruction with fd, fs and ft the registers \p FD, \p FS and
  /// \p FT, its fields for those it does not name clear.
  constexpr uint32_t word(unsigned FD, unsigned FS, unsigned FT) const {
    const bool NamesFD = !WritesAccumulator && !WritesCondition;
    return 0x44000000u | Format << 21 | (ReadsFT ? FT : 0) << 16 |
           (ReadsFS ? FS : 0) << 11 | (NamesFD ? FD : 0) << 6 | Function;
  }
};

/// The floating-point operation \p Id stands for, or none.
constexpr std::optional<R5900FloatForm> r5900FloatForm(Intrinsic Id) {
  switch (Id) {
#define NEVERD_MIPS_R5900_FLOAT(Name, Value, CName, Format, Function, Reads,   \
                                Writes)                                        \
  case Intrinsic::Name:                                                        \
    return R5900FloatForm{Intrinsic::Name,  CName,                             \
                          Format,           Function,                          \
                          (Reads & 1) != 0, (Reads & 2) != 0,                  \
                          (Reads & 4) != 0, Writes == 1,                       \
                          Writes == 2};
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.def"
  default:
    return std::nullopt;
  }
}

/// The floating-point operation of the R5900 that \p Word encodes with the
/// fields its form leaves clear clear, or none: COP1's single-precision
/// arithmetic and the conversion of a word.
constexpr std::optional<R5900FloatForm> r5900FloatWordForm(uint32_t Word) {
  const unsigned Format = Word >> 21 & 31, Function = Word & 63;
  switch (Format << 6 | Function) {
#define NEVERD_MIPS_R5900_FLOAT(Name, Value, CName, Format, Function, Reads,   \
                                Writes)                                        \
  case Format << 6 | Function: {                                               \
    const auto Form = r5900FloatForm(Intrinsic::Name);                         \
    if (Word >> 26 != 17 ||                                                    \
        Form->word(Word >> 6 & 31, Word >> 11 & 31, Word >> 16 & 31) != Word)  \
      return std::nullopt;                                                     \
    return Form;                                                               \
  }
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.def"
  default:
    return std::nullopt;
  }
}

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
    // The breakpoint registers, MFC0 and MTC0 of register 24 with the
    // register selected in bits 2:0, and the performance counters,
    // register 25 with the counter in bits 5:1 and bit 0 set for a count.
    if ((RS == 0 || RS == 4) && RD == 24 && !(Word & 0x7f8) &&
        (Word & 7) != 1) {
      constexpr const char *From[8] = {"mfbpc", nullptr,  "mfiab", "mfiabm",
                                       "mfdab", "mfdabm", "mfdvb", "mfdvbm"};
      constexpr const char *To[8] = {"mtbpc", nullptr,  "mtiab", "mtiabm",
                                     "mtdab", "mtdabm", "mtdvb", "mtdvbm"};
      return RS ? To[Word & 7] : From[Word & 7];
    }
    if ((RS == 0 || RS == 4) && RD == 25 && !(Word & 0x7c0))
      return RS ? (Word & 1 ? "mtpc" : "mtps") : (Word & 1 ? "mfpc" : "mfps");
    // The branches on the condition the DMA controller drives.
    if (RS == 8 && RT < 4) {
      constexpr const char *Branch[4] = {"bc0f", "bc0t", "bc0fl", "bc0tl"};
      return Branch[RT];
    }
    return nullptr;
  case COP2:
    if (Word >> 25 & 1)
      return r5900VU0Mnemonic(Word);
    // The branches on the vector unit's condition.
    if (RS == 8) {
      constexpr const char *Branch[4] = {"bc2f", "bc2t", "bc2fl", "bc2tl"};
      return RT < 4 ? Branch[RT] : nullptr;
    }
    // Moves between the GPRs and the vector unit's VF and control
    // registers; bit 0 interlocks with a running microprogram.
    if (Word & 0x7fe)
      return nullptr;
    switch (RS) {
    case 1:
      return Word & 1 ? "qmfc2.i" : "qmfc2";
    case 2:
      return Word & 1 ? "cfc2.i" : "cfc2";
    case 5:
      return Word & 1 ? "qmtc2.i" : "qmtc2";
    case 6:
      return Word & 1 ? "ctc2.i" : "ctc2";
    default:
      return nullptr;
    }
  case LQC2:
    return "lqc2";
  case SQC2:
    return "sqc2";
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
    case 48: {
      constexpr const char *Formats[5] = {"pmfhl.lw", "pmfhl.uw", "pmfhl.slw",
                                          "pmfhl.lh", "pmfhl.sh"};
      return !RS && !RT && SA < 5 ? Formats[SA] : nullptr;
    }
    case 49:
      return !RT && !RD && !SA ? "pmthl.lw" : nullptr;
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
    if (RS != 16 || !r5900FloatWordForm(Word))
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
  case CACHE:
    return true;
  case COP0:
    // Word moves of any register, the TLB instructions and ERET; no
    // doubleword moves.
    if ((RS == 0 || RS == 4) && !(Word & 0x7ff))
      return true;
    return Word == 0x42000001 || Word == 0x42000002 || Word == 0x42000006 ||
           Word == 0x42000008 || Word == 0x42000018;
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
    // The moves of words, the branches on the condition, and of the
    // arithmetic of single precision what the R5900 has besides its own:
    // no doubles, long words, doubleword moves or rounding conversions.
    if (RS == 0 || RS == 2 || RS == 4 || RS == 6)
      return !(Word & 0x7ff);
    if (RS == 8)
      return RT < 4;
    if (RS == 16 && (Fn == 5 || Fn == 6 || Fn == 7))
      return !RT;
    if (RS == 16 && Fn == 48)
      return !(Word >> 6 & 31);
    // SQRT.S takes its operand from ft and leaves fs clear, as the
    // processor's manual has it; GNU as writes it in fs, which the lifter
    // refuses by name.
    if (RS == 16 && Fn == 4)
      return true;
    return r5900FloatWordForm(Word).has_value();
  default:
    break;
  }
  return historicalInstructionAvailable(Word, 3);
}

} // namespace neverd::mips

#endif // NEVERD_IR_INTRINSICS_MIPS_MIPSR5900_H
