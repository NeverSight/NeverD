//===- MIPSRegs.cpp - Classic MIPS register names ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// ABI-aware names for the classic MIPS integer register bank.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/MIPS/MIPSRegs.h"

#include <array>

namespace neverd {
namespace {

struct RegisterNames {
  const char *O32;
  const char *N64;
};

constexpr auto Names = [] {
  std::array<RegisterNames, mipsreg::FPCondition / mipsreg::SlotBytes + 1>
      Result{};
#define NEVERD_MIPS_REGISTER(Name, Index, O32, N64) Result[Index] = {O32, N64};
#include "neverd/lift/MIPS/MIPSRegisters.def"
  return Result;
}();

#define NEVERD_MIPS_REGISTER_TEXT(Name, Text) constexpr char Name[] = Text;
#include "neverd/lift/MIPS/MIPSRegisters.def"

struct VectorRegisterNames {
  const char *Scalar;
  const char *Vector;
};
constexpr auto VectorNames = [] {
  std::array<VectorRegisterNames, mipsreg::VectorCount> Result{};
#define NEVERD_MIPS_VECTOR_REGISTER(Index, ScalarName, VectorName)             \
  Result[Index] = {ScalarName, VectorName};
#include "neverd/lift/MIPS/MIPSVectorRegisters.def"
  return Result;
}();

// The high words of 64-bit GPRs that o32 code names apart from their low
// words, as a 64-bit operation on its 32-bit values reads them.
constexpr auto HighWordNames = [] {
  std::array<const char *, 32> Result{};
#define NEVERD_MIPS_GPR(Name, Index, O32, N64, Reg) Result[Index] = O32 "_high";
#include "neverd/lift/MIPS/MIPSRegisters.def"
  return Result;
}();

// The R5900's high halves, by the names of their GPRs.
constexpr auto UpperNames = [] {
  std::array<RegisterNames, 32> Result{};
#define NEVERD_MIPS_GPR(Name, Index, O32, N64, Reg)                            \
  Result[Index] = {O32 "_upper", N64 "_upper"};
#include "neverd/lift/MIPS/MIPSRegisters.def"
  return Result;
}();

// The R5900's second HI and LO, its shift amount, its floating-point
// accumulator and condition, and its high halves.
const char *r5900Name(uint64_t Offset, uint16_t Size, bool N64) {
  if (mipsreg::isUpper(Offset) && Size <= 8) {
    const auto &Name = UpperNames[(Offset - mipsreg::UpperBase) / 8];
    return N64 ? Name.N64 : Name.O32;
  }
  if ((Offset == mipsreg::HI1 || Offset == mipsreg::LO1 ||
       Offset == mipsreg::SA || Offset == mipsreg::FPAccumulator ||
       Offset == mipsreg::FPCondition) &&
      Size <= 8)
    return Names[Offset / mipsreg::SlotBytes].O32;
  return nullptr;
}

const char *vectorName(uint64_t Offset, uint16_t Size) {
  const auto &Name =
      VectorNames[(Offset - mipsreg::VectorBase) / mipsreg::VectorBytes];
  return Size <= 8 ? Name.Scalar : Size == 16 ? Name.Vector : UnknownRegister;
}

} // namespace

const char *getMIPS32RegName(uint64_t Offset, uint16_t Size) {
  if (mipsreg::isVector(Offset))
    return vectorName(Offset, Size);
  return Offset % mipsreg::SlotBytes == 0 && Offset <= mipsreg::AC0Pending &&
                 Size <= 4
             ? Names[Offset / mipsreg::SlotBytes].O32
             : UnknownRegister;
}

const char *getMIPS64O32RegName(uint64_t Offset, uint16_t Size) {
  if (Offset <= mipsreg::PC && Offset % mipsreg::SlotBytes == 0 && Size <= 8)
    return Names[Offset / mipsreg::SlotBytes].O32;
  if (const char *Name = r5900Name(Offset, Size, false))
    return Name;
  if (Offset < mipsreg::r(32) && Offset % mipsreg::SlotBytes == 4 && Size <= 4)
    return HighWordNames[Offset / mipsreg::SlotBytes];
  return getMIPS32RegName(Offset, Size);
}

const char *getMIPS64RegName(uint64_t Offset, uint16_t Size) {
  if (mipsreg::isVector(Offset))
    return vectorName(Offset, Size);
  return Offset % mipsreg::SlotBytes == 0 &&
                 ((Offset <= mipsreg::PC && Size <= 8) ||
                  (Offset == mipsreg::DSPControl && Size <= 4) ||
                  (Offset == mipsreg::AC0Pending && Size == 1))
             ? Names[Offset / mipsreg::SlotBytes].N64
             : UnknownRegister;
}

} // namespace neverd
