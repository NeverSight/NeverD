//===- TargetRegInfoELFInteger.cpp - ELF integer register conventions -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Integer carriers for the supported ELF System V targets.
///
//===----------------------------------------------------------------------===//

#include "TargetRegInfoDetail.h"

#include "neverd/ArchSupport.h"
#include "neverd/lift/AVR/AVRRegisters.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/lift/M68K/M68KRegisters.h"
#include "neverd/lift/PowerPC/PowerPCFloatingRegisters.h"
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/loader/ELF/PowerPCABI.h"

#include <array>
#include <cstddef>
#include <cstdio>

namespace neverd {
namespace {
using integerreg::gpr;
template <unsigned First, size_t Count> constexpr auto registers() {
  std::array<uint64_t, Count> Result{};
  for (unsigned I = 0; I < Count; ++I)
    Result[I] = gpr(First + I);
  return Result;
}
constexpr auto GPRs = registers<0, 32>();
constexpr auto RVArgs = registers<10, 8>();
using integerreg::riscv::fpr;
constexpr std::array RVFPArgs = {fpr(10), fpr(11), fpr(12), fpr(13),
                                 fpr(14), fpr(15), fpr(16), fpr(17)};
constexpr auto PPCArgs = registers<3, 8>();
constexpr std::array PPCFPArgs = {ppc::fpr(1), ppc::fpr(2), ppc::fpr(3),
                                  ppc::fpr(4), ppc::fpr(5), ppc::fpr(6),
                                  ppc::fpr(7), ppc::fpr(8)};
// gp and tp are fixed throughout ordinary psABI calls.
constexpr uint64_t RVSaved[] = {gpr(3),  gpr(4),  gpr(8),  gpr(9),  gpr(18),
                                gpr(19), gpr(20), gpr(21), gpr(22), gpr(23),
                                gpr(24), gpr(25), gpr(26), gpr(27)};
constexpr auto PPCSaved = registers<14, 18>();
constexpr uint64_t PPCVectors[] = {
#define NEVERD_PPC_VMX_REGISTER(Index) ppc::vr(Index),
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.def"
};
static_assert(std::size(PPCVectors) == ppc::VectorCount);
constexpr const char *RVNames[] = {
    "zero", "ra", "sp", "gp", "tp",  "t0",  "t1", "t2", "s0", "s1", "a0",
    "a1",   "a2", "a3", "a4", "a5",  "a6",  "a7", "s2", "s3", "s4", "s5",
    "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
constexpr const char *PPCNames[] = {
    "r0",  "r1",  "r2",  "r3",  "r4",  "r5",  "r6",  "r7",  "r8",  "r9",  "r10",
    "r11", "r12", "r13", "r14", "r15", "r16", "r17", "r18", "r19", "r20", "r21",
    "r22", "r23", "r24", "r25", "r26", "r27", "r28", "r29", "r30", "r31"};
constexpr const char *RVFPNames[] = {
    "ft0", "ft1", "ft2",  "ft3",  "ft4", "ft5", "ft6",  "ft7",
    "fs0", "fs1", "fa0",  "fa1",  "fa2", "fa3", "fa4",  "fa5",
    "fa6", "fa7", "fs2",  "fs3",  "fs4", "fs5", "fs6",  "fs7",
    "fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"};
const char *rvName(uint64_t Off, uint16_t) {
  if (Off >= fpr(0) && Off < fpr(32) && Off % 8 == 0)
    return RVFPNames[(Off - fpr(0)) / 8];
  if (Off == integerreg::PC)
    return "pc";
  return Off >= gpr(0) && Off < gpr(32) && Off % 8 == 0 ? RVNames[Off / 8 - 1]
                                                        : "unknown";
}
const char *ppcName(uint64_t Off, uint16_t) {
  using integerreg::PC;
  using namespace integerreg::ppc;
  if (ppc::isFPR(Off)) {
    static constexpr const char *Names[] = {
#define NEVERD_PPC_VMX_REGISTER(Index) "f" #Index,
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.def"
    };
    return Names[(Off - ppc::fpr(0)) / 8];
  }
  if (Off == PC)
    return "pc";
  if (Off == LR)
    return "lr";
  if (Off == CTR)
    return "ctr";
  if (Off == XER)
    return "xer";
  static constexpr const char *CRNames[] = {
      "cr0_lt", "cr0_gt", "cr0_eq", "cr0_so", "cr1_lt", "cr1_gt", "cr1_eq",
      "cr1_so", "cr2_lt", "cr2_gt", "cr2_eq", "cr2_so", "cr3_lt", "cr3_gt",
      "cr3_eq", "cr3_so", "cr4_lt", "cr4_gt", "cr4_eq", "cr4_so", "cr5_lt",
      "cr5_gt", "cr5_eq", "cr5_so", "cr6_lt", "cr6_gt", "cr6_eq", "cr6_so",
      "cr7_lt", "cr7_gt", "cr7_eq", "cr7_so"};
  if (Off >= crBit(0) && Off < crBit(32))
    return CRNames[Off - crBit(0)];
  if (Off >= ppc::vr(0) && Off < ppc::vr(ppc::VectorCount) &&
      (Off - ppc::vr(0)) % ppc::VectorBytes == 0) {
    static constexpr const char *Names[] = {
#define NEVERD_PPC_VMX_REGISTER(Index) "v" #Index,
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.def"
    };
    return Names[(Off - ppc::vr(0)) / ppc::VectorBytes];
  }
  return Off >= gpr(0) && Off < gpr(32) && Off % 8 == 0 ? PPCNames[Off / 8 - 1]
                                                        : "unknown";
}

// SPARC: r0-r31 are %g0-%g7, %o0-%o7, %l0-%l7 and %i0-%i7. Arguments go in
// %o0-%o5 and the result comes back in %o0 (and %o1 for a pair); a callee's
// `save` gives it new %l and %o registers, so the caller's %l and %i stay.
constexpr auto SPARCArgs = registers<8, 6>();
// A call's arguments past the sixth lie above the window's save area: on
// SPARC32 past its 16 words, the hidden result word and the six argument
// words; on SPARC64 past 16 doublewords and six more, from the stack
// pointer, which that ABI biases by 2047.
constexpr int64_t SPARC32StackArgumentBase = 16 * 4 + 4 + 6 * 4;
constexpr int64_t SPARC64StackArgumentBase =
    stackPointerBias(Arch::SPARC64) + 16 * 8 + 6 * 8;
constexpr auto SPARCSaved = registers<16, 16>();
constexpr const char *SPARCNames[] = {
    "g0", "g1", "g2", "g3", "g4", "g5", "g6", "g7", "o0", "o1", "o2",
    "o3", "o4", "o5", "sp", "o7", "l0", "l1", "l2", "l3", "l4", "l5",
    "l6", "l7", "i0", "i1", "i2", "i3", "i4", "i5", "fp", "i7"};
const char *sparcName(uint64_t Off, uint16_t) {
  using namespace integerreg::sparc;
  if (Off == integerreg::PC)
    return "pc";
  if (Off == Y)
    return "y";
  static constexpr const char *Codes[] = {"icc_n", "icc_z", "icc_v", "icc_c",
                                          "xcc_n", "xcc_z", "xcc_v", "xcc_c"};
  if (Off >= ICC && Off < XCC + 4)
    return Codes[Off - ICC];
  return Off >= gpr(0) && Off < gpr(32) && Off % 8 == 0
             ? SPARCNames[Off / 8 - 1]
             : "unknown";
}

TargetRegInfo sparcInfo(Arch A) {
  TargetRegInfo Info;
  Info.TheArch = A;
  Info.FullRegWidth = Info.PointerSize = A == Arch::SPARC64 ? 8 : 4;
  Info.MinInsnAlign = 4;
  Info.IntParamRegs = SPARCArgs;
  Info.IntReturnRegs = Info.IntParamRegs.take_front(2);
  Info.IntReturnReg = Info.IntReturnRegs[0];
  Info.IntReturnReg2 = Info.IntReturnRegs[1];
  Info.IntegerReturnPairHighFirst = true;
  Info.StackPointer = gpr(14);
  Info.FramePointer = gpr(30);
  Info.ProgramCounter = integerreg::PC;
  Info.LinkRegister = gpr(15);
  Info.CalleeSaveRegs = SPARCSaved;
  Info.GeneralRegs = llvm::ArrayRef(GPRs).drop_front();
  Info.GetRegName = sparcName;
  Info.CallStackArgumentBase =
      A == Arch::SPARC64 ? SPARC64StackArgumentBase : SPARC32StackArgumentBase;
  return Info;
}

// Xtensa: a0-a15 as the current window names them, a1 the stack pointer.
// Under the windowed ABI a call rotates the window by eight, so its
// caller's a10-a15 carry the arguments, a10 and a11 bring back the result,
// a8 takes the return address and a0-a7 stay; a7 keeps the frame. Under
// CALL0 the arguments go in a2-a7, a0 takes the return address and the
// callee keeps a12-a15, a15 holding the frame.
constexpr auto XtensaWindowArgs = registers<10, 6>();
constexpr uint64_t XtensaWindowKept[] = {gpr(0), gpr(2), gpr(3), gpr(4),
                                         gpr(5), gpr(6), gpr(7)};
constexpr auto XtensaCall0Args = registers<2, 6>();
constexpr auto XtensaCall0Kept = registers<12, 4>();
constexpr const char *XtensaNames[] = {"a0",  "a1",  "a2",  "a3", "a4",  "a5",
                                       "a6",  "a7",  "a8",  "a9", "a10", "a11",
                                       "a12", "a13", "a14", "a15"};
constexpr const char *XtensaFloatNames[] = {
    "f0", "f1", "f2",  "f3",  "f4",  "f5",  "f6",  "f7",
    "f8", "f9", "f10", "f11", "f12", "f13", "f14", "f15"};
constexpr const char *XtensaBooleanNames[] = {
    "b0", "b1", "b2",  "b3",  "b4",  "b5",  "b6",  "b7",
    "b8", "b9", "b10", "b11", "b12", "b13", "b14", "b15"};
constexpr const char *XtensaCallerNames[] = {
    "caller_a0", "caller_a1", "caller_a2", "caller_a3",
    "caller_a4", "caller_a5", "caller_a6", "caller_a7"};
const char *xtensaName(uint64_t Off, uint16_t) {
  using namespace integerreg::xtensa;
  if (Off == integerreg::PC)
    return "pc";
  if (Off == SAR)
    return "sar";
  if (Off == LBEG)
    return "lbeg";
  if (Off == LEND)
    return "lend";
  if (Off == LCOUNT)
    return "lcount";
  if (Off >= Caller && Off < CallerEnd && (Off - Caller) % 8 == 0)
    return XtensaCallerNames[(Off - Caller) / 8];
  if (Off == SCOMPARE1)
    return "scompare1";
  if (Off >= FR && Off < BR && (Off - FR) % 8 == 0)
    return XtensaFloatNames[(Off - FR) / 8];
  if (Off >= BR && Off < BREnd)
    return XtensaBooleanNames[Off - BR];
  return Off >= gpr(0) && Off < gpr(16) && Off % 8 == 0
             ? XtensaNames[Off / 8 - 1]
             : "unknown";
}

TargetRegInfo xtensaInfo(Arch A) {
  const bool Windowed = A == Arch::XTENSA;
  TargetRegInfo Info;
  Info.TheArch = A;
  Info.FullRegWidth = Info.PointerSize = 4;
  Info.MinInsnAlign = 1;
  Info.IntParamRegs = Windowed ? llvm::ArrayRef<uint64_t>(XtensaWindowArgs)
                               : llvm::ArrayRef<uint64_t>(XtensaCall0Args);
  Info.IntReturnRegs = Info.IntParamRegs.take_front(2);
  Info.IntReturnReg = Info.IntReturnRegs[0];
  Info.IntReturnReg2 = Info.IntReturnRegs[1];
  Info.StackPointer = gpr(1);
  Info.FramePointer = gpr(Windowed ? 7 : 15);
  Info.ProgramCounter = integerreg::PC;
  Info.LinkRegister = gpr(Windowed ? 8 : 0);
  Info.CalleeSaveRegs = Windowed ? llvm::ArrayRef<uint64_t>(XtensaWindowKept)
                                 : llvm::ArrayRef<uint64_t>(XtensaCall0Kept);
  Info.GeneralRegs = llvm::ArrayRef(GPRs).take_front(16);
  // The Boolean registers hold one truth value each, as flags do.
  Info.FlagRangeStart = integerreg::xtensa::br(0);
  Info.FlagRangeEnd = integerreg::xtensa::BREnd - 1;
  Info.GetRegName = xtensaName;
  return Info;
}

// AVR: sixteen pairs, each an even register and the next as its low and
// high byte. Arguments go in pairs from r25:r24 down to r9:r8, a value of
// four bytes in two of them, its high half in the higher pair; the result
// comes back the same way. The callee keeps r2-r17 and r28-r29; r1 holds
// zero across calls and r0 is scratch. The stack pointer holds the image
// address of the next free byte, past which a call's return address lies:
// its arguments on the stack start three bytes up.
using avr::reg::pair;
constexpr uint64_t AVRArgs[] = {pair(12), pair(11), pair(10), pair(9), pair(8),
                                pair(7),  pair(6),  pair(5),  pair(4)};
constexpr uint64_t AVRSaved[] = {pair(1), pair(2), pair(3), pair(4), pair(5),
                                 pair(6), pair(7), pair(8), pair(14)};
constexpr uint64_t AVRPairs[] = {pair(0),  pair(1),  pair(2),  pair(3),
                                 pair(4),  pair(5),  pair(6),  pair(7),
                                 pair(8),  pair(9),  pair(10), pair(11),
                                 pair(12), pair(13), pair(14), pair(15)};
constexpr auto avrSubRegs() {
  std::array<SubRegEntry, 32> Result{};
  for (unsigned K = 0; K < 16; ++K) {
    Result[2 * K] = {pair(K), 2, pair(K), 1, 0, false};
    Result[2 * K + 1] = {pair(K), 2, pair(K) + 1, 1, 1, false};
  }
  return Result;
}
constexpr auto AVRSubRegs = avrSubRegs();
// A caller leaves the arguments past the registers from where its stack
// pointer names the last byte pushed; the callee finds them past the return
// address (integerArgumentLayout).
constexpr int64_t AVRStackArgumentBase = 0;
const char *avrName(uint64_t Off, uint16_t Size) {
  namespace ar = avr::reg;
  static constexpr const char *Bytes[] = {
      "r0",  "r1",  "r2",  "r3",  "r4",  "r5",  "r6",  "r7",
      "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
      "r16", "r17", "r18", "r19", "r20", "r21", "r22", "r23",
      "r24", "r25", "r26", "r27", "r28", "r29", "r30", "r31"};
  static constexpr const char *Pairs[] = {
      "r0_1",   "r2_3",   "r4_5",   "r6_7",   "r8_9",   "r10_11",
      "r12_13", "r14_15", "r16_17", "r18_19", "r20_21", "r22_23",
      "r24_25", "r26_27", "r28_29", "r30_31"};
  static constexpr const char *Flags[] = {"sreg_c", "sreg_z", "sreg_n",
                                          "sreg_v", "sreg_s", "sreg_h",
                                          "sreg_t", "sreg_i"};
  if (Off == integerreg::PC)
    return "pc";
  if (Off == ar::SP)
    return "sp";
  if (Off == ar::RAMPZ)
    return "rampz";
  if (Off == ar::EIND)
    return "eind";
  if (Off >= ar::Flags && Off < ar::FlagsEnd)
    return Flags[Off - ar::Flags];
  if (Off >= pair(0) && Off < pair(16)) {
    const uint64_t K = (Off - pair(0)) / 8, Byte = (Off - pair(0)) % 8;
    if (Byte == 0 && Size >= 2)
      return Pairs[K];
    if (Byte < 2)
      return Bytes[2 * K + Byte];
  }
  return "unknown";
}

TargetRegInfo avrInfo() {
  TargetRegInfo Info;
  Info.TheArch = Arch::AVR;
  Info.FullRegWidth = 2;
  Info.CIntBytes = 2;
  // An image address: the data space lies at 0x800000.
  Info.PointerSize = 4;
  Info.MinInsnAlign = 2;
  Info.IntParamRegs = AVRArgs;
  Info.IntReturnRegs = llvm::ArrayRef(AVRArgs).take_front(2);
  Info.IntReturnReg = pair(12);
  Info.IntReturnReg2 = pair(11);
  Info.IntegerReturnPairHighFirst = true;
  Info.StackPointer = avr::reg::SP;
  Info.ProgramCounter = integerreg::PC;
  Info.CalleeSaveRegs = AVRSaved;
  Info.GeneralRegs = AVRPairs;
  Info.SubRegs = AVRSubRegs;
  Info.NarrowWritesKeepWideBytes = true;
  Info.FlagCF = avr::reg::flag(avr::reg::C);
  Info.FlagZF = avr::reg::flag(avr::reg::Z_);
  Info.FlagNF = avr::reg::flag(avr::reg::N);
  Info.FlagVF = avr::reg::flag(avr::reg::V);
  Info.FlagRangeStart = avr::reg::Flags;
  Info.FlagRangeEnd = avr::reg::FlagsEnd - 1;
  Info.GetRegName = avrName;
  Info.CallStackArgumentBase = AVRStackArgumentBase;
  return Info;
}

const char *m68kName(uint64_t Off, uint16_t) {
  static constexpr const char *Names[] = {"d0", "d1", "d2", "d3", "d4", "d5",
                                          "d6", "d7", "a0", "a1", "a2", "a3",
                                          "a4", "a5", "a6", "a7"};
  static constexpr const char *Flags[] = {"c", "v", "z", "n", "x"};
  if (Off == integerreg::PC)
    return "pc";
  if (Off >= m68k::C && Off <= m68k::X)
    return Flags[Off - m68k::C];
  if (Off >= m68k::data(0) && Off <= m68k::SP && Off % 8 == 0)
    return Names[Off / 8 - 1];
  return "unknown";
}

constexpr auto SPUWords = [] {
  std::array<uint64_t, spu::kRegisterCount * spu::kWordsPerRegister> Words{};
  for (unsigned I = 0; I < Words.size(); ++I)
    Words[I] =
        spu::word(I / spu::kWordsPerRegister, I % spu::kWordsPerRegister);
  return Words;
}();

const char *spuName(uint64_t Off, uint16_t) {
  if (Off == spu::kPC)
    return "pc";
  if (Off < SPUWords.front() || Off > SPUWords.back() || Off % spu::kWordBytes)
    return "unknown";
  static const auto Names = [] {
    std::array<std::array<char, sizeof("r127_3")>, SPUWords.size()> Result{};
    for (unsigned I = 0; I < Result.size(); ++I) {
      const unsigned R = I / spu::kWordsPerRegister;
      const unsigned L = I % spu::kWordsPerRegister;
      auto &Name = Result[I];
      if (L)
        std::snprintf(Name.data(), Name.size(), "r%u_%u", R, L);
      else
        std::snprintf(Name.data(), Name.size(), "r%u", R);
    }
    return Result;
  }();
  return Names[(Off - SPUWords.front()) / spu::kWordBytes].data();
}

TargetRegInfo spuInfo() {
  // Each general register has four word cells. Scalar arguments and
  // results use the preferred word, but preservation is quadword-wide.
  static constexpr auto Arguments = [] {
    std::array<uint64_t, spu::kArgumentCount> Registers{};
    for (unsigned I = 0; I < Registers.size(); ++I)
      Registers[I] = spu::word(spu::kFirstArgument + I);
    return Registers;
  }();
  static constexpr auto Preserved = [] {
    std::array<uint64_t, (1 + spu::kRegisterCount - spu::kFirstSaved) *
                             spu::kWordsPerRegister>
        Registers{};
    unsigned I = 0;
    for (uint64_t Word : SPUWords)
      if ((Word >= spu::word(spu::kStackRegister) &&
           Word < spu::word(spu::kStackRegister + 1)) ||
          Word >= spu::word(spu::kFirstSaved))
        Registers[I++] = Word;
    return Registers;
  }();
  TargetRegInfo Info;
  Info.TheArch = Arch::SPU;
  Info.FullRegWidth = Info.PointerSize = spu::kWordBytes;
  Info.MinInsnAlign = spu::kInstructionBytes;
  Info.GeneralRegs = SPUWords;
  Info.IntParamRegs = Arguments;
  Info.IntReturnRegs = Info.IntParamRegs.take_front();
  Info.IntReturnReg = Arguments.front();
  Info.StackPointer = spu::word(spu::kStackRegister);
  Info.LinkRegister = spu::word(spu::kLinkRegister);
  Info.ProgramCounter = spu::kPC;
  Info.CallStackArgumentBase = spu::kFrameHeaderBytes;
  Info.CalleeSaveRegs = Preserved;
  Info.GetRegName = spuName;
  return Info;
}

TargetRegInfo integerInfo(Arch A) {
  if (A == Arch::SPU)
    return spuInfo();
  if (isAVR(A))
    return avrInfo();
  if (isSPARC(A))
    return sparcInfo(A);
  if (isXtensa(A))
    return xtensaInfo(A);
  TargetRegInfo Info;
  const bool RV = isRISCV(A);
  Info.TheArch = A;
  Info.FullRegWidth = Info.PointerSize = isRISCV64(A) || isPowerPC64(A) ? 8 : 4;
  if (A == Arch::M68K) {
    static constexpr uint64_t Saved[] = {
        m68k::data(2),    m68k::data(3),    m68k::data(4),    m68k::data(5),
        m68k::data(6),    m68k::data(7),    m68k::address(2), m68k::address(3),
        m68k::address(4), m68k::address(5), m68k::FP};
    Info.MinInsnAlign = 2;
    Info.GeneralRegs = llvm::ArrayRef(GPRs).take_front(16);
    Info.IntReturnRegs = Info.GeneralRegs.take_front(2);
    Info.IntReturnReg = m68k::data(0);
    Info.IntReturnReg2 = m68k::data(1);
    Info.IntegerReturnPairHighFirst = true;
    Info.StackPointer = m68k::SP;
    Info.FramePointer = m68k::FP;
    Info.ProgramCounter = integerreg::PC;
    Info.CallPushesReturnAddress = true;
    Info.ReturnOperandIsValue = true;
    Info.ArithmeticWritesFlags = true;
    Info.CalleeSaveRegs = Saved;
    Info.GetRegName = m68kName;
    Info.FlagCF = Info.FlagRangeStart = m68k::C;
    Info.FlagVF = m68k::V;
    Info.FlagZF = m68k::Z;
    Info.FlagNF = m68k::N;
    Info.FlagRangeEnd = m68k::X;
    return Info;
  }
  Info.MinInsnAlign = RV ? 2 : 4;
  Info.IntParamRegs = RV ? llvm::ArrayRef(RVArgs) : llvm::ArrayRef(PPCArgs);
  Info.IntReturnRegs = Info.IntParamRegs.take_front(2);
  Info.IntReturnReg = Info.IntReturnRegs[0];
  Info.IntReturnReg2 = Info.IntReturnRegs[1];
  Info.IntegerReturnPairHighFirst = !archLittleEndian(A);
  Info.StackPointer = gpr(RV ? 2 : 1);
  Info.FramePointer = gpr(RV ? 8 : 31);
  Info.ProgramCounter = integerreg::PC;
  Info.LinkRegister = RV ? gpr(1) : integerreg::ppc::LR;
  Info.CalleeSaveRegs = RV ? llvm::ArrayRef(RVSaved) : llvm::ArrayRef(PPCSaved);
  Info.GeneralRegs =
      RV ? llvm::ArrayRef(GPRs).drop_front() : llvm::ArrayRef(GPRs);
  Info.GetRegName = RV ? rvName : ppcName;
  if (RV) {
    Info.VecRegBase = fpr(0);
    Info.VecRegCount = 32;
    Info.VecRegStride = Info.VecRegWidth = 8;
    if (hasRISCVDoubleABI(A)) {
      Info.FPABIRegWidth = 8;
      Info.FPParamRegs = RVFPArgs;
      Info.FPReturnRegs = Info.FPParamRegs.take_front(2);
      Info.FPReturnReg = fpr(10);
    }
  } else {
    const llvm::ArrayRef<uint64_t> Vectors(PPCVectors);
    Info.VecRegBase = ppc::vr(0);
    Info.VecRegCount = Vectors.size();
    Info.VecRegWidth = Info.VecRegStride = ppc::VectorBytes;
    Info.VectorParamRegs =
        Vectors.slice(ppc::FirstVectorArgument, ppc::VectorArgumentCount);
    Info.FPABIRegWidth = isPowerPC64(A) ? ppc::VectorBytes : 8;
    Info.FPParamRegs = isPowerPC64(A) ? Info.VectorParamRegs
                                      : llvm::ArrayRef<uint64_t>(PPCFPArgs);
    Info.FPReturnRegs = Info.FPParamRegs.take_front(1);
    Info.FPReturnReg = Info.FPReturnRegs.front();
    Info.CallStackArgumentBase =
        isPowerPC64ELFv1(A) ? ppc_elf::ELFv1StackArgumentBase
        : isPowerPC64(A)    ? ppc_elf::ELFv2StackArgumentBase
                            : ppc_elf::PPC32StackArgumentBase;
  }
  return Info;
}
} // namespace
const TargetRegInfo &getELFIntegerRegInfo(Arch Target) {
  switch (Target) {
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling)                    \
  case Arch::Name: {                                                           \
    static const TargetRegInfo Info = integerInfo(Arch::Name);                 \
    return Info;                                                               \
  }
#include "neverd/ELFIntegerTargets.def"

  default:
    llvm_unreachable("unexpected integer ELF target");
  }
}
} // namespace neverd
