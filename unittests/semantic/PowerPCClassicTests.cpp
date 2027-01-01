//===- PowerPCClassicTests.cpp - Instructions of 32-bit PowerPC ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Run the scalar floating-point and the multiple-word instructions of 32-bit
/// PowerPC, and its rotates under a mask, in Unicorn and their lifted
/// operations in the emulator, and compare what both leave in the registers,
/// the condition register and memory.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/lift/PowerPC/PowerPCFloatingRegisters.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <unicorn/unicorn.h>
#include <utility>
#include <vector>

using namespace neverd;
namespace {

constexpr va_t kCode = 0x1000, kData = 0x3000, kPlace = kData + 0x100;
/// A temporary no lifted instruction uses.
constexpr uint64_t kSpare = 0x7000;

/// The instructions name f1 as their target, f2, f3 and f4 as operands, r3 as
/// a base and r4 as an index.
constexpr uint32_t arithmetic(unsigned Primary, unsigned Extended, unsigned A,
                              unsigned B, unsigned C) {
  return Primary << 26 | 1 << 21 | A << 16 | B << 11 | C << 6 | Extended << 1;
}
constexpr uint32_t indexed(unsigned Extended, unsigned T = 1) {
  return 31u << 26 | T << 21 | 3 << 16 | 4 << 11 | Extended << 1;
}
constexpr uint32_t displaced(unsigned Primary, unsigned T, unsigned Offset) {
  return Primary << 26 | T << 21 | 3 << 16 | Offset;
}

/// One 32-bit processor of each kind, with the code and the data mapped.
class PowerPCClassic : public ::testing::TestWithParam<Arch> {
protected:
  void SetUp() override {
    Img.Arch = GetParam();
    Img.Bits = Bitness::Bits32;
    Segment &Data = Img.Segments.emplace_back();
    Data.Name = ".data";
    Data.VA = kData;
    Data.Size = Data.FileSz = 0x1000;
    Data.Data.assign(Data.Size, 0);
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    ASSERT_TRUE(D.init(Img));
    uc_engine *Opened = nullptr;
    ASSERT_EQ(uc_open(UC_ARCH_PPC, uc_mode(UC_MODE_BIG_ENDIAN | UC_MODE_PPC32),
                      &Opened),
              UC_ERR_OK);
    Engine.reset(Opened);
    // Floating point is available, and the data in the image's order.
    uint64_t MSR = 0x2000 | uint64_t(archLittleEndian(Img.Arch));
    ASSERT_EQ(uc_reg_write(Opened, UC_PPC_REG_MSR, &MSR), UC_ERR_OK);
    ASSERT_EQ(uc_mem_map(Opened, kCode, 0x2000, UC_PROT_ALL), UC_ERR_OK);
    ASSERT_EQ(uc_mem_map(Opened, kData, 0x1000, UC_PROT_ALL), UC_ERR_OK);
  }

  llvm::endianness order() const {
    return archLittleEndian(Img.Arch) ? llvm::endianness::little
                                      : llvm::endianness::big;
  }

  /// Decode \p Word, each at an address of its own: Unicorn keeps what it
  /// translated.
  void lift(uint32_t Word) {
    At += 4;
    uint8_t Bytes[4];
    llvm::support::endian::write32(Bytes, Word, order());
    ASSERT_EQ(uc_mem_write(Engine.get(), At, Bytes, 4), UC_ERR_OK);
    ASSERT_EQ(D.decodeOneForLift(Bytes, 4, At, Insn), 4);
    Ops.clear();
    ASSERT_NO_THROW(D.liftToLow(Insn, Ops));
    ASSERT_FALSE(Ops.empty());
  }

  /// The eight bytes at \p Address as the emulator has them.
  std::optional<uint64_t> emulatedMemory(va_t Address) {
    LowOp Load;
    Load.Opcode = NdOp::LOAD;
    Load.Output = NdVar::tmp(kSpare, 8);
    Load.addInput(NdVar::cst(Address, 4));
    if (!Emu->step(Load))
      return std::nullopt;
    return Emu->getRegister(kSpare);
  }
  void setMemory(va_t Address, uint64_t Value) {
    uint8_t Bytes[8];
    llvm::support::endian::write64(Bytes, Value, order());
    ASSERT_EQ(uc_mem_write(Engine.get(), Address, Bytes, 8), UC_ERR_OK);
    LowOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(NdVar::cst(Address, 4));
    Store.addInput(NdVar::scalar(Value, 8));
    ASSERT_TRUE(Emu->step(Store));
  }

  /// Run the instruction in Unicorn and its operations in the emulator.
  void runBoth() {
    for (const LowOp &Op : Ops)
      ASSERT_TRUE(Emu->step(Op)) << ndOpName(Op.Opcode);
    const uc_err Status = uc_emu_start(Engine.get(), At, At + 4, 0, 1);
    ASSERT_EQ(Status, UC_ERR_OK) << uc_strerror(Status);
  }

  /// Run it on these registers and this memory at kPlace.
  void run(const std::vector<uint64_t> &Floats, uint64_t Memory = 0,
           uint32_t Base = kPlace, uint32_t Index = 0) {
    Emu.emplace(Img);
    Emu->setStrictMode(true);
    Emu->setRegister(integerreg::ppc::XER, 0);
    const uint64_t Integers[] = {Base, Index};
    for (unsigned I = 0; I < 2; ++I) {
      uint64_t V = Integers[I];
      ASSERT_EQ(uc_reg_write(Engine.get(), UC_PPC_REG_3 + I, &V), UC_ERR_OK);
      Emu->setRegister(integerreg::gpr(3 + I), V);
    }
    for (unsigned I = 0; I < 5; ++I) {
      uint64_t V = I >= 1 && I <= Floats.size() ? Floats[I - 1] : 0;
      ASSERT_EQ(uc_reg_write(Engine.get(), UC_PPC_REG_FPR0 + I, &V), UC_ERR_OK);
      Emu->setRegister(ppc::fpr(I), V);
    }
    ASSERT_NO_FATAL_FAILURE(setMemory(kPlace, Memory));
    runBoth();
  }

  uint64_t machineFloat(unsigned Index) {
    uint64_t V = 0;
    EXPECT_EQ(uc_reg_read(Engine.get(), UC_PPC_REG_FPR0 + Index, &V),
              UC_ERR_OK);
    return V;
  }
  uint64_t machineInteger(unsigned Index) {
    uint64_t V = 0;
    EXPECT_EQ(uc_reg_read(Engine.get(), UC_PPC_REG_0 + Index, &V), UC_ERR_OK);
    return V;
  }
  uint64_t machineMemory(va_t Address) {
    uint8_t Bytes[8] = {};
    EXPECT_EQ(uc_mem_read(Engine.get(), Address, Bytes, 8), UC_ERR_OK);
    return llvm::support::endian::read64(Bytes, order());
  }

  /// f1 is the same number, or no number, on both sides.
  void expectSameFloat(const char *Name) {
    const uint64_t Real = machineFloat(1);
    const auto Lifted = Emu->getRegister(ppc::fpr(1));
    ASSERT_TRUE(Lifted) << Name;
    if (std::isnan(std::bit_cast<double>(Real)))
      EXPECT_TRUE(std::isnan(std::bit_cast<double>(*Lifted))) << Name;
    else
      EXPECT_EQ(*Lifted, Real) << Name;
  }

  BinaryImage Img;
  Decoder D;
  std::unique_ptr<uc_engine, decltype(&uc_close)> Engine{nullptr, uc_close};
  std::optional<NdOpEmulator> Emu;
  DecodedInsn Insn;
  std::vector<LowOp> Ops;
  va_t At = kCode;
};

using Double = std::numeric_limits<double>;
using Single = std::numeric_limits<float>;

const double Doubles[] = {0.0,
                          -0.0,
                          1.0,
                          -1.5,
                          2.5,
                          1.0 / 3,
                          -4503601774854144.0,
                          2147483647.0,
                          2147483648.0,
                          -2147483648.0,
                          -2147483649.5,
                          1e300,
                          -1e300,
                          Double::min(),
                          -Double::denorm_min(),
                          Double::infinity(),
                          -Double::infinity(),
                          Double::quiet_NaN()};
const float Singles[] = {0.0f,
                         -0.0f,
                         1.0f,
                         -1.5f,
                         0.1f,
                         16777215.0f,
                         -3.4e38f,
                         1.7e38f,
                         Single::min(),
                         -Single::denorm_min(),
                         Single::infinity(),
                         -Single::infinity(),
                         Single::quiet_NaN()};

uint64_t bits(double V) { return std::bit_cast<uint64_t>(V); }

struct Form {
  const char *Name;
  uint32_t Word;
  unsigned Operands;
};

TEST_P(PowerPCClassic, ArithmeticRoundsAsTheProcessorDoes) {
  for (const unsigned Primary : {63u, 59u}) {
    std::vector<uint64_t> Values;
    if (Primary == 63)
      for (const double V : Doubles)
        Values.push_back(bits(V));
    else
      for (const float V : Singles)
        Values.push_back(bits(V));
    // fmul multiplies by its fourth field, and a fused form adds the third.
    const Form Forms[] = {
        {"fadd", arithmetic(Primary, 21, 2, 3, 0), 2},
        {"fsub", arithmetic(Primary, 20, 2, 3, 0), 2},
        {"fmul", arithmetic(Primary, 25, 2, 0, 3), 2},
        {"fdiv", arithmetic(Primary, 18, 2, 3, 0), 2},
        {"fmadd", arithmetic(Primary, 29, 2, 4, 3), 3},
        {"fmsub", arithmetic(Primary, 28, 2, 4, 3), 3},
        {"fnmadd", arithmetic(Primary, 31, 2, 4, 3), 3},
        {"fnmsub", arithmetic(Primary, 30, 2, 4, 3), 3},
    };
    for (const Form &F : Forms) {
      SCOPED_TRACE(::testing::Message()
                   << F.Name << (Primary == 59 ? "s" : ""));
      ASSERT_NO_FATAL_FAILURE(lift(F.Word));
      for (const uint64_t A : Values)
        for (const uint64_t B : Values)
          for (const uint64_t C :
               F.Operands == 3 ? Values : std::vector<uint64_t>{0}) {
            SCOPED_TRACE(::testing::Message()
                         << std::bit_cast<double>(A) << ", "
                         << std::bit_cast<double>(B) << ", "
                         << std::bit_cast<double>(C));
            ASSERT_NO_FATAL_FAILURE(run({0, A, B, C}));
            ASSERT_NO_FATAL_FAILURE(expectSameFloat(F.Name));
          }
    }
  }
}

TEST_P(PowerPCClassic, MovesAndConversionsKeepWhatTheProcessorKeeps) {
  // One operand, f3.
  const Form Forms[] = {
      {"fmr", arithmetic(63, 72, 0, 3, 0), 1},
      {"fneg", arithmetic(63, 40, 0, 3, 0), 1},
      {"fabs", arithmetic(63, 264, 0, 3, 0), 1},
      {"fnabs", arithmetic(63, 136, 0, 3, 0), 1},
      {"frsp", arithmetic(63, 12, 0, 3, 0), 1},
      {"fctiw", arithmetic(63, 14, 0, 3, 0), 1},
      {"fctiwz", arithmetic(63, 15, 0, 3, 0), 1},
  };
  std::vector<double> Values(std::begin(Doubles), std::end(Doubles));
  Values.insert(Values.end(), {0.5, 1.5, -0.5, -2.5, 3.4e38, 1e-46, 1.0000001});
  for (const Form &F : Forms) {
    SCOPED_TRACE(F.Name);
    ASSERT_NO_FATAL_FAILURE(lift(F.Word));
    const bool ToWord = llvm::StringRef(F.Name).starts_with("fcti");
    for (const double V : Values) {
      SCOPED_TRACE(V);
      ASSERT_NO_FATAL_FAILURE(run({0, 0, bits(V)}));
      if (!ToWord) {
        ASSERT_NO_FATAL_FAILURE(expectSameFloat(F.Name));
        continue;
      }
      // The high half is the processor's to choose.
      const auto Lifted = Emu->getRegister(ppc::fpr(1));
      ASSERT_TRUE(Lifted);
      EXPECT_EQ(uint32_t(*Lifted), uint32_t(machineFloat(1)));
    }
  }
}

TEST_P(PowerPCClassic, ASelectionAsksOnlyWhetherItsFirstOperandIsBelowZero) {
  ASSERT_NO_FATAL_FAILURE(lift(arithmetic(63, 23, 2, 4, 3)));
  for (const double A : Doubles) {
    SCOPED_TRACE(A);
    ASSERT_NO_FATAL_FAILURE(run({0, bits(A), bits(1.25), bits(-7.5)}));
    ASSERT_NO_FATAL_FAILURE(expectSameFloat("fsel"));
  }
}

TEST_P(PowerPCClassic, AComparisonSetsOneBitOfItsField) {
  // fcmpu cr3 and fcmpo cr6, of f2 with f3 and of f2 with itself.
  for (const auto &[Word, Field] :
       {std::pair<uint32_t, unsigned>{63u << 26 | 3 << 23 | 2 << 16 | 3 << 11,
                                      3},
        {63u << 26 | 6 << 23 | 2 << 16 | 3 << 11 | 32 << 1, 6},
        {63u << 26 | 2 << 16 | 2 << 11, 0}}) {
    ASSERT_NO_FATAL_FAILURE(lift(Word));
    for (const double A : Doubles)
      for (const double B : Doubles) {
        SCOPED_TRACE(::testing::Message() << Field << ": " << A << ", " << B);
        ASSERT_NO_FATAL_FAILURE(run({0, bits(A), bits(B)}));
        uint32_t CR = 0;
        ASSERT_EQ(uc_reg_read(Engine.get(), UC_PPC_REG_CR0 + Field, &CR),
                  UC_ERR_OK);
        for (unsigned Bit = 0; Bit < 4; ++Bit)
          EXPECT_EQ(Emu->getRegister(integerreg::ppc::crBit(4 * Field + Bit)),
                    (CR >> (3 - Bit)) & 1)
              << Bit;
      }
  }
}

TEST_P(PowerPCClassic, TransfersChangeTheFormatAndTheBase) {
  struct Transfer {
    const char *Name;
    uint32_t Word;
    bool IsSingle, Store, Update;
    uint32_t Base, Index;
  };
  const Transfer Transfers[] = {
      {"lfs", displaced(48, 1, 8), true, false, false, kPlace - 8, 0},
      {"lfsu", displaced(49, 1, 8), true, false, true, kPlace - 8, 0},
      {"lfd", displaced(50, 1, 0), false, false, false, kPlace, 0},
      {"lfdu", displaced(51, 1, 0xfff0), false, false, true, kPlace + 16, 0},
      {"stfs", displaced(52, 1, 8), true, true, false, kPlace - 8, 0},
      {"stfsu", displaced(53, 1, 0xfff8), true, true, true, kPlace + 8, 0},
      {"stfd", displaced(54, 1, 8), false, true, false, kPlace - 8, 0},
      {"stfdu", displaced(55, 1, 8), false, true, true, kPlace - 8, 0},
      {"lfsx", indexed(535), true, false, false, kPlace - 4, 4},
      {"lfsux", indexed(567), true, false, true, kPlace - 4, 4},
      {"lfdx", indexed(599), false, false, false, kPlace, 0},
      {"lfdux", indexed(631), false, false, true, kPlace + 8, uint32_t(-8)},
      {"stfsx", indexed(663), true, true, false, kPlace, 0},
      {"stfsux", indexed(695), true, true, true, kPlace - 8, 8},
      {"stfdx", indexed(727), false, true, false, kPlace, 0},
      {"stfdux", indexed(759), false, true, true, kPlace - 8, 8},
      {"stfiwx", indexed(983), false, true, false, kPlace, 0},
  };
  for (const Transfer &T : Transfers) {
    SCOPED_TRACE(T.Name);
    ASSERT_NO_FATAL_FAILURE(lift(T.Word));
    std::vector<uint64_t> Values;
    if (T.IsSingle)
      for (const float V : Singles)
        // In memory a single lies in the four bytes at the place.
        Values.push_back(T.Store
                             ? bits(V)
                             : uint64_t(std::bit_cast<uint32_t>(V))
                                   << (archLittleEndian(Img.Arch) ? 0 : 32));
    else
      for (const double V : Doubles)
        Values.push_back(bits(V));
    for (const uint64_t V : Values) {
      SCOPED_TRACE(::testing::Message() << std::hex << V);
      ASSERT_NO_FATAL_FAILURE(run({T.Store ? V : 0},
                                  T.Store ? 0x1122334455667788 : V, T.Base,
                                  T.Index));
      ASSERT_NO_FATAL_FAILURE(expectSameFloat(T.Name));
      EXPECT_EQ(emulatedMemory(kPlace), machineMemory(kPlace));
      EXPECT_EQ(Emu->getRegister(integerreg::gpr(3)), machineInteger(3));
      EXPECT_EQ(machineInteger(3), T.Update ? kPlace : T.Base);
    }
  }
}

TEST_P(PowerPCClassic, AMultipleTransferMovesEveryRegisterFromItsFirst) {
  // lmw and stmw of r27 to r31 at 16(r3); a load overwrites no base.
  if (GetParam() == Arch::PPC32LE)
    GTEST_SKIP() << "the processor takes these in big-endian mode only";
  for (const bool Store : {false, true}) {
    ASSERT_NO_FATAL_FAILURE(lift(displaced(Store ? 47 : 46, 27, 16)));
    Emu.emplace(Img);
    Emu->setStrictMode(true);
    for (unsigned I = 0; I < 32; ++I) {
      uint64_t V = I == 3 ? kPlace - 16 : 0x01010101u * I;
      ASSERT_EQ(uc_reg_write(Engine.get(), UC_PPC_REG_0 + I, &V), UC_ERR_OK);
      Emu->setRegister(integerreg::gpr(I), V);
    }
    for (unsigned I = 0; I < 4; ++I)
      ASSERT_NO_FATAL_FAILURE(
          setMemory(kPlace + 8 * I, 0x8899aabbccddeeff - I));
    ASSERT_NO_FATAL_FAILURE(runBoth());
    for (unsigned I = 0; I < 32; ++I)
      EXPECT_EQ(Emu->getRegister(integerreg::gpr(I)), machineInteger(I)) << I;
    for (unsigned I = 0; I < 4; ++I)
      EXPECT_EQ(emulatedMemory(kPlace + 8 * I), machineMemory(kPlace + 8 * I));
    // The fifth word lies at the third eight bytes' beginning.
    EXPECT_EQ(machineInteger(31), Store ? 0x1f1f1f1fu : 0x8899aabbu);
  }
}

TEST_P(PowerPCClassic, ARotationUnderAMaskMovesTheBitsItNames) {
  // rlwinm and rlwimi r4, r3, N, First, Last, whose bit 0 is the highest: the
  // masks that shift, extract, clear and rotate, one that wraps around, and
  // those that scale a byte, a halfword and thirteen bits.
  const auto Lift = [&](unsigned Primary, unsigned N, unsigned First,
                        unsigned Last) {
    lift(Primary << 26 | 3 << 21 | 4 << 16 | N << 11 | First << 6 | Last << 1);
  };
  const auto Holds = [&](NdOp Opcode) {
    return llvm::any_of(Ops,
                        [&](const LowOp &Op) { return Op.Opcode == Opcode; });
  };
  for (const unsigned Primary : {21u, 20u})
    for (unsigned N = 0; N < 32; ++N) {
      const std::pair<unsigned, unsigned> Masks[] = {
          {0, 31 - N},
          {(32 - N) % 32, 31},
          {N, 31},
          {0, 31},
          {31 - N, 31 - N},
          {5, 20},
          {20, 5},
          {N < 24 ? 24 - N : 0, 31 - N},
          {N < 16 ? 16 - N : 0, 31 - N},
          {N < 19 ? 19 - N : 0, 31 - N}};
      for (const auto &[First, Last] : Masks) {
        SCOPED_TRACE(::testing::Message()
                     << Primary << ": " << N << ", " << First << ", " << Last);
        ASSERT_NO_FATAL_FAILURE(Lift(Primary, N, First, Last));
        for (const uint32_t Value : {0x89abcdefu, 0x00000001u, 0x80000000u}) {
          ASSERT_NO_FATAL_FAILURE(run({}, 0, Value, 0x12345678));
          EXPECT_EQ(Emu->getRegister(integerreg::gpr(4)), machineInteger(4));
        }
      }
    }
  // slwi, srwi, clrlwi and clrlslwi are what C calls them.
  const struct {
    unsigned N, First, Last;
    std::vector<NdOp> Does;
  } Forms[] = {{2, 0, 29, {NdOp::INT_LEFT}},
               {16, 0, 15, {NdOp::INT_LEFT}},
               {28, 4, 31, {NdOp::INT_RIGHT}},
               {24, 24, 31, {NdOp::INT_RIGHT, NdOp::INT_ZEXT}},
               {0, 24, 31, {NdOp::INT_ZEXT}},
               {0, 20, 31, {NdOp::INT_AND}},
               {2, 22, 29, {NdOp::INT_ZEXT, NdOp::INT_LEFT}},
               {2, 18, 29, {NdOp::INT_AND, NdOp::INT_LEFT}}};
  for (const auto &F : Forms) {
    SCOPED_TRACE(::testing::Message() << F.N << ", " << F.First);
    ASSERT_NO_FATAL_FAILURE(Lift(21, F.N, F.First, F.Last));
    for (const NdOp Opcode : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ZEXT,
                              NdOp::INT_AND, NdOp::INT_OR})
      EXPECT_EQ(Holds(Opcode), llvm::is_contained(F.Does, Opcode))
          << ndOpName(Opcode);
  }
}

TEST_P(PowerPCClassic, ATrapOnEveryConditionNeverReturns) {
  // tw 31, whatever its registers hold.
  for (const uint32_t Word : {0x7fe00008u, 0x7ffff808u}) {
    ASSERT_NO_FATAL_FAILURE(lift(Word));
    ASSERT_EQ(Ops.size(), 1u);
    EXPECT_EQ(Ops[0].Opcode, NdOp::INTRINSIC);
    ASSERT_TRUE(Ops[0].Inputs[0].isConst());
    EXPECT_EQ(Ops[0].Inputs[0].Offset, uint64_t(Intrinsic::PPCTrap));
  }
}

TEST_P(PowerPCClassic, WhatIsNotModelledIsRefused) {
  std::vector<uint32_t> Words = {
      arithmetic(63, 21, 2, 3, 0) | 1,          // fadd.: records in cr1
      arithmetic(63, 21, 2, 3, 1),              // fadd with a reserved field
      arithmetic(63, 583, 0, 0, 0),             // mffs
      arithmetic(63, 711, 0, 3, 0),             // mtfsf 1
      arithmetic(59, 24, 0, 3, 0),              // fres, an estimate
      arithmetic(63, 26, 0, 3, 0),              // frsqrte, an estimate
      49u << 26 | 1 << 21 | 8,                  // lfsu with no base
      31u << 26 | 1 << 21 | 4 << 11 | 631 << 1, // lfdux with no base
      31u << 26 | 4 << 21 | 3 << 16 | 4 << 11 | 4 << 1, // tweq r3, r4
      3u << 26 | 31 << 21 | 22, // twi 31: a kernel resumes it
      displaced(46, 2, 0),      // lmw over its own base
  };
  if (GetParam() == Arch::PPC32LE)
    Words.insert(Words.end(), {displaced(46, 27, 0), displaced(47, 27, 0)});
  for (const uint32_t Word : Words) {
    SCOPED_TRACE(::testing::Message() << std::hex << Word);
    uint8_t Bytes[4];
    llvm::support::endian::write32(Bytes, Word, order());
    DecodedInsn I;
    if (D.decodeOneForLift(Bytes, 4, kCode, I) != 4)
      continue;
    std::vector<LowOp> None;
    EXPECT_THROW(D.liftToLow(I, None), UnliftedInstruction);
  }
}

INSTANTIATE_TEST_SUITE_P(PPC32, PowerPCClassic,
                         ::testing::Values(Arch::PPC32, Arch::PPC32LE),
                         [](const auto &Info) {
                           return Info.param == Arch::PPC32 ? "Big" : "Little";
                         });

} // namespace
