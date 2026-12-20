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
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/lift/M68K/M68KRegisters.h"
#include "neverd/lift/PowerPC/PowerPCFloatingRegisters.h"
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.h"
#include "neverd/loader/ELF/PowerPCABI.h"

#include <array>
#include <cstddef>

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

TargetRegInfo integerInfo(Arch A) {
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
