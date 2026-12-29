//===- MIPSScalarTests.cpp - Merge loads and MUL effects -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check exact byte footprints, unchanged destinations on faults, and explicit
/// HI/LO invalidation independently of generated source.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/lift/MIPS/MIPSRegs.h"

#ifdef NEVERD_MIPS_UNICORN_REFERENCE
#include "unicorn/unicorn.h"
#endif

#include <array>
#include <memory>
#include <vector>

using namespace neverd;

namespace {

class MIPSScalar : public testing::TestWithParam<Arch> {
protected:
  std::array<uint8_t, 4> bytes(uint32_t Word) const {
    std::array<uint8_t, 4> Bytes;
    for (unsigned I = 0; I != 4; ++I)
      Bytes[I] =
          uint8_t(Word >> (8 * (archLittleEndian(GetParam()) ? I : 3 - I)));
    return Bytes;
  }

  std::vector<LowOp> lift(uint32_t Word) const {
    Decoder Decode;
    EXPECT_TRUE(Decode.init(GetParam()));
    const auto Bytes = bytes(Word);
    DecodedInsn Instruction;
    EXPECT_EQ(Decode.decodeOneForLift(Bytes.data(), Bytes.size(), 0x1000,
                                      Instruction),
              4);
    std::vector<LowOp> Ops;
    Decode.liftToLow(Instruction, Ops);
    return Ops;
  }

  bool execute(NdOpEmulator &Emulator, uint32_t Word) const {
    for (const auto &Op : lift(Word))
      if (!Emulator.step(Op))
        return false;
    return true;
  }

  BinaryImage image(uint64_t First, llvm::ArrayRef<uint8_t> Data) const {
    BinaryImage Image;
    Image.Arch = GetParam();
    Image.Bits = isMIPS64(GetParam()) ? Bitness::Bits64 : Bitness::Bits32;
    Segment Segment;
    Segment.VA = First;
    Segment.Data.assign(Data.begin(), Data.end());
    Segment.Size = Segment.FileSz = Data.size();
    Segment.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Image.Segments.push_back(std::move(Segment));
    return Image;
  }
};

struct StoreForm {
  unsigned Bytes;
  unsigned Opcode;
  Intrinsic Id;
  bool Left;
};

// Physical major opcodes from MIPS64 Volume II-A, independent of the lifter
// table.
constexpr StoreForm StoreForms[] = {{4, 42, Intrinsic::MIPSSwl, true},
                                    {4, 46, Intrinsic::MIPSSwr, false},
                                    {8, 44, Intrinsic::MIPSSdl, true},
                                    {8, 45, Intrinsic::MIPSSdr, false}};

TEST_P(MIPSScalar, ClassicReservationsUseTheFullAddressAndOriginalStoreValue) {
  const bool Wide = isMIPS64(GetParam());
  const bool Little = archLittleEndian(GetParam());
  const va_t Base = Wide ? 0x100002000ull : 0x2000;
  for (bool Double : {false, true}) {
    if (Double && !Wide)
      continue;
    SCOPED_TRACE(Double);
    const uint32_t LL = Double ? 0xd082fff8 : 0xc082fff8; // v0,-8(a0)
    const uint32_t SC = Double ? 0xf082fff8 : 0xe082fff8;
    const unsigned Bytes = Double ? 8 : 4;
    const auto AsGPR = [&](uint64_t Value) -> uint64_t {
      if (!Wide)
        return uint32_t(Value);
      return Double ? Value : uint64_t(int64_t(int32_t(Value)));
    };
    std::vector<uint8_t> Data(16, 0xa5);
    const uint64_t Initial = 0x9123456789abcdefull;
    for (unsigned I = 0; I < Bytes; ++I)
      Data[Little ? I : Bytes - 1 - I] = uint8_t(Initial >> (I * 8));
    auto Image = image(Base, Data);
    NdOpEmulator E(Image);
    E.setStrictMode(true);
    E.setRegister(mipsreg::V0, 7);
    E.setRegister(mipsreg::A0, Base + 8);
    EXPECT_FALSE(execute(E, LL)); // No reservation model.
    EXPECT_EQ(E.getRegister(mipsreg::V0), 7u);
    ASSERT_TRUE(E.setMIPSReservationModel(16));
    EXPECT_FALSE(execute(E, SC)); // Unknown incoming reservation.
    EXPECT_EQ(E.getRegister(mipsreg::V0), 7u);
    ASSERT_TRUE(execute(E, LL));
    EXPECT_EQ(E.getRegister(mipsreg::V0), AsGPR(Initial));
    E.clearMIPSReservation();
    E.setRegister(mipsreg::V0, 3);
    ASSERT_TRUE(execute(E, SC));
    EXPECT_EQ(E.getRegister(mipsreg::V0), 0u);
    ASSERT_TRUE(execute(E, LL));
    EXPECT_EQ(E.getRegister(mipsreg::V0), AsGPR(Initial));

    // The SC target register is both its data and its base. The success
    // flag must overwrite it only after the old value has reached memory.
    ASSERT_TRUE(execute(E, Double ? 0xf084fff8 : 0xe084fff8));
    EXPECT_EQ(E.getRegister(mipsreg::A0), 1u);
    E.setRegister(mipsreg::A0, Base + 8);
    ASSERT_TRUE(execute(E, SC));
    EXPECT_EQ(E.getRegister(mipsreg::V0), 0u);
    ASSERT_TRUE(execute(E, LL));
    EXPECT_EQ(E.getRegister(mipsreg::V0), AsGPR(Base + 8));
    for (unsigned I = 0; I != Data.size(); ++I) {
      LowOp Read;
      Read.Opcode = NdOp::LOAD;
      Read.Output = NdVar::tmp(0x9000, 1);
      Read.addInput(NdVar::cst(Base + I, Wide ? 8 : 4));
      ASSERT_TRUE(E.step(Read));
      EXPECT_EQ(E.getRegister(0x9000),
                I >= Bytes ? 0xa5
                           : uint8_t((Base + 8) >>
                                     (8 * (Little ? I : Bytes - 1 - I))));
    }
    // Even a discarded result must update reservation state. The zero
    // register as SC source writes zero and consumes the reservation.
    E.clearMIPSReservation();
    ASSERT_TRUE(execute(E, LL & ~0x20000u));
    if (Wide) {
      EXPECT_FALSE(execute(E, SC ^ 0x10000000u));
      EXPECT_EQ(E.getRegister(mipsreg::V0), AsGPR(Base + 8));
    }
    ASSERT_TRUE(execute(E, SC & ~0x20000u));
    ASSERT_TRUE(execute(E, SC));
    EXPECT_EQ(E.getRegister(mipsreg::V0), 0u);
    ASSERT_TRUE(execute(E, LL));
    EXPECT_EQ(E.getRegister(mipsreg::V0), 0u);
    E.setRegister(mipsreg::V0, 13);
    E.setRegister(mipsreg::A0, Base + 9);
    EXPECT_FALSE(execute(E, LL));
    EXPECT_FALSE(execute(E, SC));
    EXPECT_EQ(E.getRegister(mipsreg::V0), 13u);
  }
}

TEST_P(MIPSScalar, ClassicReservationsRequireTheRightISAAndGPRWidth) {
  const bool Wide = isMIPS64(GetParam());
  BinaryImage Image;
  Image.Arch = GetParam();
  Image.Bits = Wide ? Bitness::Bits64 : Bitness::Bits32;
  Image.MIPS.emplace();
  Image.MIPS->ABI = Wide ? MIPSABI::N64 : MIPSABI::O32;
  for (unsigned Revision : {1u, 2u, 3u, 5u, 6u}) {
    SCOPED_TRACE(Revision);
    Image.MIPS->ISARevision = Revision;
    Decoder Decode;
    ASSERT_TRUE(Decode.init(Image));
    for (uint32_t Word : {0xc0820000, 0xe0820000, 0xd0820000, 0xf0820000}) {
      SCOPED_TRACE(Word);
      const bool Double = Word & 0x10000000;
      const bool Store = Word & 0x20000000;
      const bool Allowed = Revision != 6 && (!Double || Wide);
      const auto Bytes = bytes(Word);
      DecodedInsn Instruction;
      std::vector<LowOp> Ops;
      if (!Decode.decodeOneForLift(Bytes.data(), Bytes.size(), 0x1000,
                                   Instruction)) {
        EXPECT_FALSE(Allowed);
        continue;
      }
      if (!Allowed) {
        EXPECT_THROW(Decode.liftToLow(Instruction, Ops), UnliftedInstruction);
        EXPECT_TRUE(Ops.empty());
        continue;
      }
      Decode.liftToLow(Instruction, Ops);
      ASSERT_FALSE(Ops.empty());
      ASSERT_EQ(Ops.front().Opcode, NdOp::INTRINSIC);
      const auto Transfer =
          mips::reservationTransfer(Intrinsic(Ops.front().Inputs[0].Offset));
      ASSERT_TRUE(Transfer);
      EXPECT_EQ(Transfer->Store, Store);
      EXPECT_FALSE(Transfer->Paired);
      EXPECT_EQ(Transfer->bytes(), Double ? 8 : 4);
    }
  }
}

TEST_P(MIPSScalar, MergeStoresWriteOnlySelectedBytesWithoutReadingNeighbors) {
  const bool Little = archLittleEndian(GetParam());
  const unsigned GPRBytes = isMIPS64(GetParam()) ? 8 : 4;
  const uint64_t Base = GPRBytes == 8 ? UINT64_C(0x100002000) : 0x2000;
  for (const auto &Form : StoreForms) {
    if (Form.Bytes > GPRBytes)
      continue;
    for (unsigned Offset = 0; Offset < Form.Bytes; ++Offset)
      for (unsigned Register : {0u, 2u, 4u}) {
        const unsigned Count =
            Form.Left == Little ? Offset + 1 : Form.Bytes - Offset;
        const unsigned First = Form.Left == Little ? 0 : Offset;
        const uint64_t Value = Register == 0   ? 0
                               : Register == 4 ? Base + Offset
                                               : UINT64_C(0xd2c3b4a589abcdef);
        const uint32_t Word =
            (Form.Opcode << 26) | (4u << 21) | (Register << 16);
        auto Image = image(Base + First, std::vector<uint8_t>(Count, 0xa5));
        Image.Segments[0].Flags = SegmentFlags::Writable; // no reads permitted
        NdOpEmulator E(Image);
        E.setStrictMode(true);
        E.setLoadCollect(true);
        E.setRegister(mipsreg::V0, Value);
        E.setRegister(mipsreg::A0, Base + Offset);
        ASSERT_TRUE(execute(E, Word));
        EXPECT_TRUE(E.getLoadRecords().empty());
        for (unsigned I = 0; I < Count; ++I) {
          LowOp Read;
          Read.Opcode = NdOp::LOAD;
          Read.Output = NdVar::tmp(0x9000, 1);
          Read.addInput(NdVar::cst(Base + First + I, GPRBytes));
          ASSERT_TRUE(E.step(Read));
          const unsigned Lane = (Form.Left ? Form.Bytes - Count : 0) +
                                (Little ? I : Count - 1 - I);
          EXPECT_EQ(E.getRegister(0x9000), uint8_t(Value >> (Lane * 8)));
        }
        for (unsigned Cut = 0; Cut < Count; ++Cut) {
          auto Short = image(Base + First, std::vector<uint8_t>(Cut, 0xa5));
          NdOpEmulator Bad(Short);
          Bad.setStrictMode(true);
          Bad.setRegister(mipsreg::A0, Base + Offset);
          Bad.setRegister(mipsreg::V0, Value);
          EXPECT_FALSE(execute(Bad, Word));
          for (unsigned I = 0; I < Cut; ++I) {
            LowOp Read;
            Read.Opcode = NdOp::LOAD;
            Read.Output = NdVar::tmp(0x9000, 1);
            Read.addInput(NdVar::cst(Base + First + I, GPRBytes));
            ASSERT_TRUE(Bad.step(Read));
            EXPECT_EQ(Bad.getRegister(0x9000), 0xa5u);
          }
        }
      }
  }
}

TEST_P(MIPSScalar, MergeStoreRejectsMissingStateAndMalformedContracts) {
  auto Image = image(0x2000, std::vector<uint8_t>(8, 0xa5));
  const unsigned GPRBytes = isMIPS64(GetParam()) ? 8 : 4;
  for (const auto &Form : StoreForms) {
    LowOp Base;
    Base.Opcode = NdOp::INTRINSIC;
    Base.addInput(NdVar::cst(uint64_t(Form.Id), sizeof(Intrinsic)));
    Base.addInput(NdVar::reg(mipsreg::A0, GPRBytes));
    Base.addInput(NdVar::reg(mipsreg::V0, Form.Bytes));
    NdOpEmulator Valid(Image);
    Valid.setStrictMode(true);
    Valid.setRegister(mipsreg::A0, 0x2001);
    Valid.setRegister(mipsreg::V0, 0x12345678);
    if (Form.Bytes > GPRBytes) {
      EXPECT_FALSE(Valid.step(Base));
      continue;
    }
    ASSERT_TRUE(Valid.step(Base));
    LowOp ReadValid;
    ReadValid.Opcode = NdOp::LOAD;
    ReadValid.Output = NdVar::tmp(0x9000, 4);
    ReadValid.addInput(NdVar::cst(0x2000, GPRBytes));
    ASSERT_TRUE(Valid.step(ReadValid));
    ASSERT_NE(Valid.getRegister(0x9000), 0xa5a5a5a5u);
    for (unsigned Case = 0; Case < 7; ++Case) {
      LowOp Op = Base;
      NdOpEmulator E(Image);
      E.setStrictMode(true);
      if (Case != 0)
        E.setRegister(mipsreg::A0, 0x2001);
      if (Case != 1)
        E.setRegister(mipsreg::V0, 0x12345678);
      if (Case == 2)
        Op.Output = NdVar::reg(mipsreg::V1, 4);
      if (Case == 3)
        Op.Inputs[2].Size = Form.Bytes == 4 ? 8 : 4;
      if (Case == 4)
        Op.Inputs[1].Size = 2;
      if (Case == 5)
        Op.MemoryOrdering = NdMemoryOrdering::Acquire;
      if (Case == 6)
        Op.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
      EXPECT_FALSE(E.step(Op));
      LowOp Read;
      Read.Opcode = NdOp::LOAD;
      Read.Output = NdVar::tmp(0x9000, 8);
      Read.addInput(NdVar::cst(0x2000, GPRBytes));
      ASSERT_TRUE(E.step(Read));
      EXPECT_EQ(E.getRegister(0x9000), UINT64_C(0xa5a5a5a5a5a5a5a5));
    }
  }
}

TEST_P(MIPSScalar, MergeStoreObservesOnlyWrittenSourceBytes) {
  const unsigned Width = isMIPS64(GetParam()) ? 8 : 4;
  for (const auto &Form : StoreForms) {
    if (Form.Bytes > Width)
      continue;
    auto Image = image(0x2000, std::vector<uint8_t>(Form.Bytes, 0xa5));
    NdOpEmulator E(Image);
    E.setStrictMode(true);
    LowOp Unknown;
    Unknown.Opcode = NdOp::INTRINSIC;
    Unknown.Output = NdVar::reg(mipsreg::V0, Width);
    Unknown.addInput(
        NdVar::cst(uint64_t(Intrinsic::MIPSUnpredictable), sizeof(Intrinsic)));
    ASSERT_TRUE(E.step(Unknown));
    LowOp Byte;
    Byte.Opcode = NdOp::COPY;
    Byte.Output = NdVar::reg(mipsreg::V0, 1);
    Byte.addInput(NdVar::cst(0x78, 1));
    ASSERT_TRUE(E.step(Byte));
    // The right store reads the defined low byte. The left store would
    // read an unknown high byte, so it must leave memory untouched.
    const unsigned Offset =
        Form.Left == archLittleEndian(GetParam()) ? 0 : Form.Bytes - 1;
    LowOp Store;
    Store.Opcode = NdOp::INTRINSIC;
    Store.addInput(NdVar::cst(uint64_t(Form.Id), sizeof(Intrinsic)));
    Store.addInput(NdVar::cst(0x2000 + Offset, Width));
    Store.addInput(NdVar::reg(mipsreg::V0, Form.Bytes));
    EXPECT_EQ(E.step(Store), !Form.Left);
    for (unsigned I = 0; I < Form.Bytes; ++I) {
      LowOp Read;
      Read.Opcode = NdOp::LOAD;
      Read.Output = NdVar::tmp(0x9000, 1);
      Read.addInput(NdVar::cst(0x2000 + I, Width));
      ASSERT_TRUE(E.step(Read));
      EXPECT_EQ(E.getRegister(0x9000),
                !Form.Left && I == Offset ? 0x78u : 0xa5u);
    }
  }
}

TEST_P(MIPSScalar, EveryMergeStoreOffsetMatchesPinnedUnicorn) {
#ifndef NEVERD_MIPS_UNICORN_REFERENCE
  GTEST_SKIP() << "The pinned Unicorn reference was not built";
#else
  const bool Wide = isMIPS64(GetParam()), Little = archLittleEndian(GetParam());
  const std::array<uint8_t, 8> Data = {0x83, 0x21, 0x46, 0x65,
                                       0x9a, 0xbc, 0xde, 0xf1};
  for (const auto &Form : StoreForms) {
    if (Form.Bytes == 8 && !Wide)
      continue;
    for (unsigned Offset = 0; Offset < Form.Bytes; ++Offset) {
      uc_engine *Raw = nullptr;
      const auto Mode = static_cast<uc_mode>(
          (Wide ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
          (Little ? UC_MODE_LITTLE_ENDIAN : UC_MODE_BIG_ENDIAN));
      ASSERT_EQ(uc_open(UC_ARCH_MIPS, Mode, &Raw), UC_ERR_OK);
      std::unique_ptr<uc_engine, decltype(&uc_close)> Reference(Raw, uc_close);
      ASSERT_EQ(
          uc_ctl_set_cpu_model(Raw, Wide ? int(UC_CPU_MIPS64_MIPS64R2_GENERIC)
                                         : int(UC_CPU_MIPS32_24KC)),
          UC_ERR_OK);
      ASSERT_EQ(uc_mem_map(Raw, 0x1000, 0x2000, UC_PROT_ALL), UC_ERR_OK);
      const uint32_t Word =
          (Form.Opcode << 26) | (4u << 21) | (2u << 16) | Offset;
      const auto Code = bytes(Word);
      ASSERT_EQ(uc_mem_write(Raw, 0x1000, Code.data(), Code.size()), UC_ERR_OK);
      ASSERT_EQ(uc_mem_write(Raw, 0x2000, Data.data(), Data.size()), UC_ERR_OK);
      uint64_t Base = 0x2000, Value = UINT64_C(0xdeadbeef89abcdef);
      ASSERT_EQ(uc_reg_write(Raw, UC_MIPS_REG_A0, &Base), UC_ERR_OK);
      ASSERT_EQ(uc_reg_write(Raw, UC_MIPS_REG_V0, &Value), UC_ERR_OK);
      ASSERT_EQ(uc_emu_start(Raw, 0x1000, 0x1004, 0, 1), UC_ERR_OK);
      std::array<uint8_t, 8> Expected;
      ASSERT_EQ(uc_mem_read(Raw, 0x2000, Expected.data(), Expected.size()),
                UC_ERR_OK);
      auto Image = image(0x2000, Data);
      NdOpEmulator E(Image);
      E.setStrictMode(true);
      E.setRegister(mipsreg::A0, Base);
      E.setRegister(mipsreg::V0, Wide ? Value : uint32_t(Value));
      ASSERT_TRUE(execute(E, Word));
      for (unsigned I = 0; I < Data.size(); ++I) {
        LowOp Read;
        Read.Opcode = NdOp::LOAD;
        Read.Output = NdVar::tmp(0x9000, 1);
        Read.addInput(NdVar::cst(Base + I, Wide ? 8 : 4));
        ASSERT_TRUE(E.step(Read));
        EXPECT_EQ(E.getRegister(0x9000), Expected[I]);
      }
    }
  }
#endif
}

TEST_P(MIPSScalar, WordDivisionPreservesQuotientRemainderAndUndefinedResults) {
  auto Image = image(0x2000, {});
  const bool Wide = isMIPS64(GetParam());
  const auto Extend = [&](uint32_t V) -> uint64_t {
    return Wide ? mips::signExtendWord(V) : V;
  };
  constexpr uint32_t Cases[][4] = {
      {10, 3, 3, 1},
      {uint32_t(-10), 3, uint32_t(-3), uint32_t(-1)},
      {10, uint32_t(-3), uint32_t(-3), 1},
      {uint32_t(-10), uint32_t(-3), 3, uint32_t(-1)},
      {0x80000000, 0xffffffff, 0x80000000, 0},
      {0x80000000, 3, 0xd5555556, 0xfffffffe},
      {0xffffffff, 0x80000000, 0, 0xffffffff},
      {0, 7, 0, 0}};
  for (bool Signed : {false, true}) {
    const uint32_t Word = Signed ? 0x0085001a : 0x0085001b;
    for (const auto &C : Cases) {
      NdOpEmulator E(Image);
      E.setStrictMode(true);
      E.setRegister(mipsreg::A0, Extend(C[0]));
      E.setRegister(mipsreg::A1, Extend(C[1]));
      ASSERT_TRUE(execute(E, Word));
      EXPECT_EQ(E.getRegister(mipsreg::LO),
                Extend(Signed ? C[2] : C[0] / C[1]));
      EXPECT_EQ(E.getRegister(mipsreg::HI),
                Extend(Signed ? C[3] : C[0] % C[1]));
      E.setRegister(mipsreg::A1, 0);
      ASSERT_TRUE(execute(E, Word));
      EXPECT_FALSE(E.getRegister(mipsreg::LO));
      EXPECT_FALSE(E.getRegister(mipsreg::HI));
      ASSERT_TRUE(execute(E, 0x00001012)); // transport the unknown quotient
      EXPECT_FALSE(E.getRegister(mipsreg::V0));
      E.setRegister(mipsreg::A1, 1);
      ASSERT_TRUE(execute(E, Word));
      EXPECT_EQ(E.getRegister(mipsreg::LO), Extend(C[0]));
      EXPECT_EQ(E.getRegister(mipsreg::HI), 0u);
    }
    if (Wide)
      for (unsigned Input : {mipsreg::A0, mipsreg::A1}) {
        NdOpEmulator E(Image);
        E.setStrictMode(true);
        E.setRegister(mipsreg::A0, 10);
        E.setRegister(mipsreg::A1, 3);
        E.setRegister(Input, 0x80000000); // non-sign-extended word
        E.setRegister(mipsreg::HI, 111);
        E.setRegister(mipsreg::LO, 222);
        EXPECT_FALSE(execute(E, Word));
        EXPECT_EQ(E.getRegister(mipsreg::HI), 111u);
        EXPECT_EQ(E.getRegister(mipsreg::LO), 222u);
      }
  }
}

TEST_P(MIPSScalar, ConditionalTrapsCompareFullRegistersAndSignedImmediates) {
  auto Image = image(0x2000, {});
  const uint64_t Mask = isMIPS64(GetParam()) ? UINT64_MAX : UINT32_MAX;
  // Each row supplies one pair that traps and one that continues. The
  // unsigned immediate comparisons must also sign-extend the immediate.
  struct Case {
    unsigned Kind;
    uint64_t Traps, Continues;
  };
  const Case Cases[] = {
      {0, 0, Mask - 2},   // TGE
      {1, Mask, 0x10000}, // TGEU
      {2, Mask - 2, 0},   // TLT
      {3, 0x10000, Mask}, // TLTU
      {4, Mask - 1, 0},   // TEQ
      {6, 0, Mask - 1},   // TNE
  };
  for (const auto &C : Cases)
    for (uint32_t Word : {0x0085fff0u | C.Kind, 0x0488fffeu | (C.Kind << 16)}) {
      SCOPED_TRACE(Word);
      const auto Ops = lift(Word);
      ASSERT_FALSE(Ops.empty());
      const auto &Check = Ops.back();
      ASSERT_TRUE(mipsScalarLowShapeIsValid(Check, GetParam()));
      EXPECT_EQ(Check.Opcode, NdOp::INTRINSIC);
      EXPECT_EQ(Check.Output.Size, 0u);
      EXPECT_EQ(Check.NumInputs, 2u);
      for (const uint64_t A : {C.Traps, C.Continues}) {
        NdOpEmulator E(Image);
        E.setStrictMode(true);
        E.setRegister(mipsreg::A0, A);
        E.setRegister(mipsreg::A1, Mask - 1);
        for (size_t I = 0; I + 1 < Ops.size(); ++I)
          ASSERT_TRUE(E.step(Ops[I]));
        EXPECT_EQ(E.step(Check), A == C.Continues);
        EXPECT_EQ(E.getRegister(mipsreg::A0), A);
        EXPECT_EQ(E.getRegister(mipsreg::A1), Mask - 1);
      }
      NdOpEmulator Missing(Image);
      Missing.setStrictMode(true);
      EXPECT_FALSE(Missing.step(Check));
      auto Bad = Check;
      Bad.Inputs[1] = NdVar::cst(0, 4);
      EXPECT_FALSE(mipsScalarLowShapeIsValid(Bad, GetParam()));
      EXPECT_FALSE(Missing.step(Bad));
      Bad.Inputs[1] = NdVar::cst(2, 1);
      EXPECT_FALSE(mipsScalarLowShapeIsValid(Bad, GetParam()));
      EXPECT_FALSE(Missing.step(Bad));
      Bad.Inputs[1] = NdVar::cst(0, 1);
      Bad.Output = NdVar::reg(mipsreg::V0, 4);
      EXPECT_FALSE(mipsScalarLowShapeIsValid(Bad, GetParam()));
      EXPECT_FALSE(Missing.step(Bad));
    }
  if (isMIPS64(GetParam())) {
    NdOpEmulator E(Image);
    E.setStrictMode(true);
    E.setRegister(mipsreg::A0, uint64_t{1} << 32);
    E.setRegister(mipsreg::A1, 0);
    EXPECT_TRUE(execute(E, 0x008501f4)); // teq a0,a1,7
  }
}

TEST_P(MIPSScalar, WordDivisionValidatesShapesAndAllInputBytesBeforeWriting) {
  auto Image = image(0x2000, {});
  for (Intrinsic Id :
       {Intrinsic::MIPSDivWord, Intrinsic::MIPSDivUnsignedWord}) {
    LowOp Base;
    Base.Opcode = NdOp::INTRINSIC;
    Base.Output = NdVar::reg(mipsreg::HI, 8);
    Base.addInput(NdVar::cst(uint64_t(Id), sizeof(Intrinsic)));
    Base.addInput(NdVar::reg(mipsreg::A0, 4));
    Base.addInput(NdVar::reg(mipsreg::A1, 4));
    for (unsigned Case = 0; Case != 8; ++Case) {
      auto Op = Base;
      NdOpEmulator E(Image);
      E.setStrictMode(true);
      E.setRegister(mipsreg::HI, 99);
      if (Case != 0)
        E.setRegister(mipsreg::A0, 7);
      if (Case != 1)
        E.setRegister(mipsreg::A1, 3);
      switch (Case) {
      case 2:
        Op.Output.Size = 4;
        break;
      case 3:
        Op.Inputs[1].Size = 8;
        break;
      case 4:
        Op.Inputs[2].Size = 8;
        break;
      case 5:
        Op.addInput(NdVar::cst(0, 4));
        break;
      case 6:
        Op.MemoryOrdering = NdMemoryOrdering::Acquire;
        break;
      case 7:
        Op.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
        break;
      }
      EXPECT_FALSE(E.step(Op));
      EXPECT_EQ(E.getRegister(mipsreg::HI), 99u);
    }
    EXPECT_TRUE(mips::isPureScalarValue(Id));
    EXPECT_TRUE(isSideeffectIntrinsic(Id)); // fresh unknown values cannot CSE
  }
}

TEST_P(MIPSScalar, MergeReadsOnlySelectedBytesAndPreservesOtherLanes) {
  const bool Little = archLittleEndian(GetParam());
  const bool Wide = isMIPS64(GetParam());
  const std::array<uint8_t, 8> Data = {0x83, 0x21, 0x46, 0x65,
                                       0x9a, 0xbc, 0xde, 0xf1};
  for (unsigned Size : {4u, 8u}) {
    if (Size == 8 && !Wide)
      continue;
    for (bool Left : {true, false})
      for (unsigned Offset = 0; Offset != Size; ++Offset)
        for (uint64_t Old :
             {UINT64_C(0x12345678), UINT64_C(0xffffffffaabbccdd)}) {
          SCOPED_TRACE(testing::Message()
                       << Size << ':' << Left << ':' << Offset << ':' << Old);
          // Address/register lanes from the ISA's left/right byte diagrams.
          const unsigned AddressLane = Little ? Size - 1 - Offset : Offset;
          const unsigned First = Left ? Offset : (Little ? Offset : 0);
          const unsigned Start = Left && Little ? 0 : First;
          const unsigned Count = Left ? Size - AddressLane : AddressLane + 1;
          const unsigned RegStart = Left ? Size - Count : 0;
          uint64_t Expected = Wide ? Old : uint32_t(Old);
          for (unsigned I = 0; I != Count; ++I) {
            const unsigned Shift = 8 * (RegStart + I);
            const auto Byte = Data[Start + (Little ? I : Count - 1 - I)];
            Expected = (Expected & ~(UINT64_C(255) << Shift)) |
                       (uint64_t(Byte) << Shift);
          }
          if (Size == 4)
            Expected =
                Wide ? mips::signExtendWord(Expected) : uint32_t(Expected);
          // No bytes outside this subrange exist in the image. An aligned
          // whole-word read plus masking would fail this check.
          auto Image =
              image(0x2000 + Start, llvm::ArrayRef(Data).slice(Start, Count));
          NdOpEmulator Emulator(Image);
          Emulator.setStrictMode(true);
          Emulator.setLoadCollect(true);
          Emulator.setRegister(mipsreg::A0, 0x2010);
          Emulator.setRegister(mipsreg::V0, Wide ? Old : uint32_t(Old));
          const unsigned Opcode =
              Size == 8 ? (Left ? 0x1a : 0x1b) : (Left ? 0x22 : 0x26);
          const uint32_t Word = (Opcode << 26) | (4 << 21) | (2 << 16) |
                                uint16_t(int(Offset) - 16);
          ASSERT_TRUE(execute(Emulator, Word));
          EXPECT_EQ(Emulator.getRegister(mipsreg::V0), Expected);
          ASSERT_EQ(Emulator.getLoadRecords().size(), Count);
          for (unsigned I = 0; I != Count; ++I) {
            EXPECT_EQ(Emulator.getLoadRecords()[I].Addr, 0x2000 + Start + I);
            EXPECT_EQ(Emulator.getLoadRecords()[I].Size, 1);
          }
          EXPECT_FALSE(Emulator.skips().any());
          if (Count > 1) {
            auto FaultImage = image(
                0x2000 + Start, llvm::ArrayRef(Data).slice(Start, Count - 1));
            NdOpEmulator Fault(FaultImage);
            Fault.setStrictMode(true);
            Fault.setRegister(mipsreg::A0, 0x2010);
            Fault.setRegister(mipsreg::V0, Wide ? Old : uint32_t(Old));
            EXPECT_FALSE(execute(Fault, Word));
            EXPECT_EQ(Fault.getRegister(mipsreg::V0),
                      Wide ? Old : uint32_t(Old));
          }
        }
  }
}

TEST_P(MIPSScalar, ZeroDestinationStillReadsAndBaseMayEqualDestination) {
  const std::array<uint8_t, 4> Data = {0x80, 0x91, 0xa2, 0xb3};
  auto Image = image(0x2000, Data);
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);
  Emulator.setLoadCollect(true);
  Emulator.setRegister(mipsreg::A0, 0x2000);
  ASSERT_TRUE(execute(Emulator, 0x88800001)); // lwl zero,1(a0)
  EXPECT_FALSE(Emulator.getLoadRecords().empty());
  EXPECT_FALSE(Emulator.getRegister(mipsreg::Zero));
  Emulator.setRegister(mipsreg::A0, 0x3000);
  EXPECT_FALSE(execute(Emulator, 0x88800001));
  Emulator.setRegister(mipsreg::A0, 0x2000);
  ASSERT_TRUE(execute(Emulator, 0x88840001)); // lwl a0,1(a0)
  EXPECT_NE(Emulator.getRegister(mipsreg::A0), 0x2000u);
}

TEST_P(MIPSScalar, WordAccumulatesUseTheLowHalvesOfBothMultiplyRegisters) {
  const bool Wide = isMIPS64(GetParam());
  const auto Extend = [Wide](uint32_t Bits) -> uint64_t {
    return Wide ? uint64_t(int64_t(int32_t(Bits))) : Bits;
  };
  auto Image = image(0x2000, {});
  for (uint32_t Word : {0x70850000, 0x70850001, 0x70850004, 0x70850005}) {
    SCOPED_TRACE(Word);
    const auto Ops = lift(Word);
    ASSERT_FALSE(Ops.empty());
    for (uint32_t A : {0u, 3u, 0x80000000u, 0xffffffffu})
      for (uint32_t B : {0u, 5u, 0x80000001u, 0xffffffffu})
        for (uint64_t Seed : {UINT64_C(0), UINT64_C(0x800000007fffffff),
                              UINT64_C(0x12345678ffffffff), UINT64_MAX}) {
          SCOPED_TRACE(A);
          SCOPED_TRACE(B);
          SCOPED_TRACE(Seed);
          NdOpEmulator E(Image);
          E.setStrictMode(true);
          E.setRegister(mipsreg::A0, Extend(A));
          E.setRegister(mipsreg::A1, Extend(B));
          E.setRegister(mipsreg::HI,
                        (Seed >> 32) |
                            (Wide ? UINT64_C(0x55aa55aa00000000) : 0));
          E.setRegister(mipsreg::LO, Wide ? Seed : uint32_t(Seed));
          E.setRegister(mipsreg::AC0Pending, 1);
          for (const auto &Op : Ops)
            ASSERT_TRUE(E.step(Op));
          const uint64_t Product =
              Word & 1 ? uint64_t(A) * B
                       : uint64_t(int64_t(int32_t(A)) * int64_t(int32_t(B)));
          const uint64_t Result = Word & 4 ? Seed - Product : Seed + Product;
          EXPECT_EQ(E.getRegister(mipsreg::HI), Extend(uint32_t(Result >> 32)));
          EXPECT_EQ(E.getRegister(mipsreg::LO), Extend(uint32_t(Result)));
          EXPECT_EQ(E.getRegister(mipsreg::AC0Pending), 0u);
        }
    if (Wide)
      for (const auto Bad : {mipsreg::A0, mipsreg::A1}) {
        NdOpEmulator E(Image);
        E.setStrictMode(true);
        E.setRegister(mipsreg::A0, 1);
        E.setRegister(mipsreg::A1, 2);
        E.setRegister(Bad, UINT64_C(0x0000000080000000));
        E.setRegister(mipsreg::HI, 3);
        E.setRegister(mipsreg::LO, 4);
        E.setRegister(mipsreg::AC0Pending, 1);
        EXPECT_FALSE(execute(E, Word));
        EXPECT_EQ(E.getRegister(mipsreg::HI), 3u);
        EXPECT_EQ(E.getRegister(mipsreg::LO), 4u);
        EXPECT_EQ(E.getRegister(mipsreg::AC0Pending), 1u);
      }
  }
}

TEST_P(MIPSScalar, WordAccumulatesRequireTheClassicEncodingWithoutDSP) {
  auto Image = image(0x2000, {});
  Image.MIPS.emplace();
  Image.MIPS->ABI = isMIPS64(GetParam()) ? MIPSABI::N64 : MIPSABI::O32;
  for (unsigned Revision : {1u, 2u, 3u, 5u, 6u}) {
    SCOPED_TRACE(Revision);
    Image.MIPS->ISARevision = Revision;
    Decoder Decode;
    ASSERT_TRUE(Decode.init(Image));
    for (uint32_t Base : {0x70850000, 0x70850001, 0x70850004, 0x70850005})
      for (uint32_t Extra : {0, 0x40, 0x800, 0x2000}) {
        SCOPED_TRACE(Base | Extra);
        const auto Bytes = bytes(Base | Extra);
        DecodedInsn Instruction;
        std::vector<LowOp> Ops;
        const bool Allowed = Revision != 6 && Extra == 0;
        if (!Decode.decodeOneForLift(Bytes.data(), Bytes.size(), 0x1000,
                                     Instruction)) {
          EXPECT_FALSE(Allowed);
          continue;
        }
        if (Allowed) {
          ASSERT_NO_THROW(Decode.liftToLow(Instruction, Ops));
          EXPECT_FALSE(Ops.empty());
        } else {
          EXPECT_THROW(Decode.liftToLow(Instruction, Ops), UnliftedInstruction);
          EXPECT_TRUE(Ops.empty());
        }
      }
  }
}

TEST_P(MIPSScalar, MulInvalidatesBothAccumulatorsUntilTheyAreOverwritten) {
  auto Image = image(0x2000, {});
  for (unsigned Destination : {0u, 2u}) {
    NdOpEmulator Emulator(Image);
    Emulator.setStrictMode(true);
    Emulator.setRegister(mipsreg::A0, UINT64_C(0xffffffff80000001));
    Emulator.setRegister(mipsreg::A1, 3);
    Emulator.setRegister(mipsreg::HI, 111);
    Emulator.setRegister(mipsreg::LO, 222);
    ASSERT_TRUE(execute(Emulator, 0x70850002 | (Destination << 11)));
    if (Destination)
      EXPECT_EQ(Emulator.getRegister(mipsreg::V0),
                isMIPS64(GetParam()) ? UINT64_C(0xffffffff80000003)
                                     : UINT64_C(0x80000003));
    EXPECT_FALSE(Emulator.getRegister(mipsreg::HI));
    EXPECT_FALSE(Emulator.getRegister(mipsreg::LO));
    EXPECT_TRUE(execute(Emulator, 0x00001010)); // mfhi v0 transports unknown
    EXPECT_FALSE(Emulator.getRegister(mipsreg::V0));
    EXPECT_FALSE(Emulator.getRegisterBytes(mipsreg::V0));
    EXPECT_TRUE(execute(Emulator, 0x00001012)); // mflo v0 transports unknown
    EXPECT_FALSE(Emulator.getRegister(mipsreg::V0));
    EXPECT_FALSE(execute(Emulator, 0x00441021)); // addu v0,v0,a0 observes it
    ASSERT_TRUE(execute(Emulator, 0x00800011));  // mthi a0
    ASSERT_TRUE(execute(Emulator, 0x00001010));
    EXPECT_TRUE(execute(Emulator, 0x00001012));
    EXPECT_FALSE(Emulator.getRegister(mipsreg::V0));
    ASSERT_TRUE(execute(Emulator, 0x00850018)); // mult a0,a1
    ASSERT_TRUE(execute(Emulator, 0x00001012));
    EXPECT_FALSE(Emulator.skips().any());
  }
  if (isMIPS64(GetParam())) {
    NdOpEmulator Emulator(Image);
    Emulator.setStrictMode(true);
    Emulator.setRegister(mipsreg::A0, UINT64_C(0x0000000080000001));
    Emulator.setRegister(mipsreg::A1, 3);
    Emulator.setRegister(mipsreg::V0, 123);
    EXPECT_FALSE(execute(Emulator, 0x70851002));
    EXPECT_EQ(Emulator.getRegister(mipsreg::V0), 123u);
  }
}

TEST_P(MIPSScalar, CompletePairsDiscardArbitraryIncomingBitsInEitherOrder) {
  const bool Wide = isMIPS64(GetParam());
  const bool Little = archLittleEndian(GetParam());
  const std::array<uint8_t, 16> Data = {0x80, 0x91, 0xa2, 0xb3, 0x44, 0x55,
                                        0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb,
                                        0xcc, 0xdd, 0xee, 0xff};
  for (unsigned Size : {4u, 8u}) {
    if (Size == 8 && !Wide)
      continue;
    for (unsigned Offset = 0; Offset != Size; ++Offset)
      for (bool LeftFirst : {false, true})
        for (uint64_t Old : {UINT64_C(0x12345678abcdef98),
                             UINT64_C(0x0000000080000000), UINT64_MAX}) {
          SCOPED_TRACE(testing::Message() << Size << ':' << Offset << ':'
                                          << LeftFirst << ':' << Old);
          auto Image = image(0x2000, Data);
          NdOpEmulator Emulator(Image);
          Emulator.setStrictMode(true);
          Emulator.setLoadCollect(true);
          Emulator.setRegister(mipsreg::A0, 0x2000 + Offset);
          Emulator.setRegister(mipsreg::V0, Wide ? Old : uint32_t(Old));
          const uint32_t Left = ((Size == 4 ? 0x22u : 0x1au) << 26) |
                                (4 << 21) | (2 << 16) | (Little ? Size - 1 : 0);
          const uint32_t Right = ((Size == 4 ? 0x26u : 0x1bu) << 26) |
                                 (4 << 21) | (2 << 16) |
                                 (Little ? 0 : Size - 1);
          ASSERT_TRUE(execute(Emulator, LeftFirst ? Left : Right));
          ASSERT_TRUE(execute(Emulator, LeftFirst ? Right : Left));
          uint64_t Expected = 0;
          for (unsigned I = 0; I != Size; ++I)
            Expected |= uint64_t(Data[Offset + I])
                        << (8 * (Little ? I : Size - 1 - I));
          if (Size == 4 && Wide)
            Expected = mips::signExtendWord(Expected);
          EXPECT_EQ(Emulator.getRegister(mipsreg::V0), Expected);
          EXPECT_GE(Emulator.getLoadRecords().size(), Size);
          EXPECT_FALSE(Emulator.skips().any());
        }
  }
}

TEST_P(MIPSScalar, PartialLwrExposesOnlyBitsSharedByBothPermittedResults) {
  if (!isMIPS64(GetParam()))
    return;
  const std::array<uint8_t, 4> Data = {0x11, 0x22, 0x33, 0x44};
  auto Image = image(0x2000, Data);
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);
  Emulator.setRegister(mipsreg::A0, 0x2000);
  // The upper word can be 0x00000080 or zero. Bit 39 is the sole difference.
  Emulator.setRegister(mipsreg::V0, UINT64_C(0x0000008012345678));
  ASSERT_TRUE(execute(Emulator, 0x98820001)); // lwr v0,1(a0)
  EXPECT_FALSE(Emulator.getRegister(mipsreg::V0));
  EXPECT_FALSE(Emulator.getRegisterBytes(mipsreg::V0));
  auto Slice = [&](NdVar Source, unsigned Offset, unsigned Bytes) {
    LowOp Op;
    Op.Opcode = NdOp::SUBBYTES;
    Op.Output = NdVar::tmp(0x9000, Bytes);
    Op.addInput(Source);
    Op.addInput(NdVar::cst(Offset, 8));
    return Emulator.step(Op);
  };
  ASSERT_TRUE(Slice(NdVar::reg(mipsreg::V0, 8), 0, 4));
  EXPECT_EQ(Emulator.getRegister(0x9000), archLittleEndian(GetParam())
                                              ? UINT64_C(0x12443322)
                                              : UINT64_C(0x12341122));
  ASSERT_TRUE(Slice(NdVar::reg(mipsreg::V0, 8), 5, 3));
  EXPECT_EQ(Emulator.getRegister(0x9000), 0u);
  ASSERT_TRUE(Slice(NdVar::reg(mipsreg::V0, 8), 4, 1));
  EXPECT_FALSE(Emulator.getRegister(0x9000));
  LowOp Extend;
  Extend.Opcode = NdOp::INT_SEXT;
  Extend.Output = NdVar::tmp(0x9010, 8);
  Extend.addInput(NdVar::tmp(0x9000, 1));
  ASSERT_TRUE(Emulator.step(Extend));
  ASSERT_TRUE(Slice(NdVar::tmp(0x9010, 8), 4, 4));
  EXPECT_FALSE(Emulator.getRegister(0x9000));
  Extend.Opcode = NdOp::INT_ZEXT;
  Extend.Inputs[0] = NdVar::reg(mipsreg::V0, 4);
  ASSERT_TRUE(Emulator.step(Extend));
  ASSERT_TRUE(Slice(NdVar::tmp(0x9010, 8), 4, 4));
  EXPECT_EQ(Emulator.getRegister(0x9000), 0u);

  // A word store observes only the defined low word; a doubleword store
  // would expose the implementation-dependent bit and must refuse.
  EXPECT_FALSE(execute(Emulator, 0xfc820000)); // sd v0,0(a0)
  ASSERT_TRUE(execute(Emulator, 0xac820000));  // sw v0,0(a0)
  ASSERT_TRUE(execute(Emulator, 0x8c830000));  // lw v1,0(a0)
  EXPECT_EQ(Emulator.getRegister(mipsreg::V1), archLittleEndian(GetParam())
                                                   ? UINT64_C(0x12443322)
                                                   : UINT64_C(0x12341122));

  Emulator.setRegister(mipsreg::A0, 0x3000);
  EXPECT_FALSE(
      execute(Emulator, 0x88820001)); // fault leaves uncertain rt intact
  EXPECT_FALSE(Emulator.getRegister(mipsreg::V0));
  ASSERT_TRUE(Slice(NdVar::reg(mipsreg::V0, 8), 0, 4));
  EXPECT_EQ(Emulator.getRegister(0x9000), archLittleEndian(GetParam())
                                              ? UINT64_C(0x12443322)
                                              : UINT64_C(0x12341122));
}

TEST_P(MIPSScalar, CompletePairsRefineAFullyUnknownDestination) {
  const bool Wide = isMIPS64(GetParam());
  const bool Little = archLittleEndian(GetParam());
  const std::array<uint8_t, 16> Data = {0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5,
                                        0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xfb,
                                        0xfc, 0xfd, 0xfe, 0xff};
  for (unsigned Size : {4u, 8u}) {
    if (Size == 8 && !Wide)
      continue;
    for (bool LeftFirst : {false, true}) {
      auto Image = image(0x2000, Data);
      NdOpEmulator Emulator(Image);
      Emulator.setStrictMode(true);
      Emulator.setRegister(mipsreg::A0, 0x2001);
      LowOp Unknown;
      Unknown.Opcode = NdOp::INTRINSIC;
      Unknown.Output = NdVar::reg(mipsreg::V0, Wide ? 8 : 4);
      Unknown.addInput(NdVar::cst(uint64_t(Intrinsic::MIPSUnpredictable),
                                  sizeof(Intrinsic)));
      ASSERT_TRUE(Emulator.step(Unknown));
      const uint32_t Left = ((Size == 4 ? 0x22u : 0x1au) << 26) | (4 << 21) |
                            (2 << 16) | (Little ? Size - 1 : 0);
      const uint32_t Right = ((Size == 4 ? 0x26u : 0x1bu) << 26) | (4 << 21) |
                             (2 << 16) | (Little ? 0 : Size - 1);
      ASSERT_TRUE(execute(Emulator, LeftFirst ? Left : Right));
      EXPECT_FALSE(Emulator.getRegister(mipsreg::V0));
      ASSERT_TRUE(execute(Emulator, LeftFirst ? Right : Left));
      uint64_t Expected = 0;
      for (unsigned I = 0; I != Size; ++I)
        Expected |= uint64_t(Data[I + 1]) << (8 * (Little ? I : Size - 1 - I));
      if (Size == 4 && Wide)
        Expected = mips::signExtendWord(Expected);
      EXPECT_EQ(Emulator.getRegister(mipsreg::V0), Expected);
      EXPECT_FALSE(Emulator.skips().any());
    }
  }
}

TEST_P(MIPSScalar, UnknownValuesRespectWritesCallsResetAndMissingOperands) {
  auto Image = image(0x2000, {});
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);
  const unsigned Width = isMIPS64(GetParam()) ? 8 : 4;
  LowOp Unknown;
  Unknown.Opcode = NdOp::INTRINSIC;
  Unknown.Output = NdVar::reg(mipsreg::HI, Width);
  Unknown.addInput(
      NdVar::cst(uint64_t(Intrinsic::MIPSUnpredictable), sizeof(Intrinsic)));
  ASSERT_TRUE(Emulator.step(Unknown));
  LowOp Copy;
  Copy.Opcode = NdOp::COPY;
  Copy.Output = NdVar::reg(mipsreg::S0, Width);
  Copy.addInput(NdVar::reg(mipsreg::HI, Width));
  ASSERT_TRUE(Emulator.step(Copy));
  EXPECT_FALSE(Emulator.getRegister(mipsreg::S0));

  Copy.Output = NdVar::tmp(0x9000, Width);
  ASSERT_TRUE(Emulator.step(Copy));
  Copy.Output.Size = 1;
  Copy.Inputs[0] = NdVar::cst(0x56, 1);
  ASSERT_TRUE(Emulator.step(Copy));
  EXPECT_EQ(Emulator.getRegister(0x9000), 0x56u); // fresh narrow temporary
  Copy.Output = NdVar::reg(mipsreg::S0, 1);
  ASSERT_TRUE(Emulator.step(Copy));
  EXPECT_FALSE(Emulator.getRegister(mipsreg::S0)); // partial physical overwrite
  LowOp Slice;
  Slice.Opcode = NdOp::SUBBYTES;
  Slice.Output = NdVar::tmp(0x9000, 1);
  Slice.addInput(NdVar::reg(mipsreg::S0, Width));
  Slice.addInput(NdVar::cst(0, Width));
  ASSERT_TRUE(Emulator.step(Slice));
  EXPECT_EQ(Emulator.getRegister(0x9000), 0x56u);

  Copy.Output = NdVar::tmp(0x9000, Width);
  Copy.Inputs[0] = NdVar::reg(mipsreg::T9, Width); // never seeded
  ASSERT_TRUE(Emulator.step(Copy));
  EXPECT_FALSE(Emulator.getRegister(0x9000));
  LowOp Join;
  Join.Opcode = NdOp::CONCAT;
  Join.Output = NdVar::tmp(0x9000, 8);
  Join.addInput(NdVar::reg(mipsreg::HI, 4));
  Join.addInput(NdVar::reg(mipsreg::T9, 4));
  ASSERT_TRUE(Emulator.step(Join));
  EXPECT_FALSE(Emulator.getRegister(0x9000));

  LowOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(NdVar::cst(0x2000, Width));
  Store.addInput(NdVar::reg(mipsreg::S0, Width));
  EXPECT_FALSE(Emulator.step(Store));
  Emulator.setCallPreservedRegisters({mipsreg::S0});
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(NdVar::cst(0x4000, Width));
  ASSERT_TRUE(Emulator.step(Call));
  EXPECT_FALSE(Emulator.getRegister(mipsreg::S0));
  EXPECT_FALSE(Emulator.getRegister(mipsreg::HI));
  ASSERT_TRUE(Emulator.step(Slice));
  EXPECT_EQ(Emulator.getRegister(0x9000), 0x56u);
  Emulator.setRegister(mipsreg::S0, 0x1234);
  EXPECT_EQ(Emulator.getRegister(mipsreg::S0), 0x1234u);
  ASSERT_TRUE(Emulator.step(Unknown));
  Emulator.setRegisterBytes(mipsreg::HI, std::array<uint8_t, 1>{0x78});
  EXPECT_EQ(Emulator.getRegister(mipsreg::HI), 0x78u);
  ASSERT_TRUE(Emulator.step(Unknown));
  Emulator.reset();
  EXPECT_FALSE(Emulator.getRegister(mipsreg::HI));
  Emulator.setRegister(mipsreg::HI, 0x90);
  EXPECT_EQ(Emulator.getRegister(mipsreg::HI), 0x90u);
}

TEST_P(MIPSScalar, UncertainTransportRejectsMalformedViewsBeforeWriting) {
  auto Image = image(0x2000, {});
  NdOpEmulator Emulator(Image);
  const unsigned Width = isMIPS64(GetParam()) ? 8 : 4;
  LowOp Unknown;
  Unknown.Opcode = NdOp::INTRINSIC;
  Unknown.Output = NdVar::reg(mipsreg::HI, Width);
  Unknown.addInput(
      NdVar::cst(uint64_t(Intrinsic::MIPSUnpredictable), sizeof(Intrinsic)));
  ASSERT_TRUE(Emulator.step(Unknown));
  for (unsigned Case = 0; Case != 7; ++Case) {
    SCOPED_TRACE(Case);
    Emulator.setRegister(mipsreg::V0, 123);
    LowOp Copy;
    Copy.Opcode = NdOp::COPY;
    Copy.Output = NdVar::reg(mipsreg::V0, Width);
    Copy.addInput(NdVar::reg(mipsreg::HI, Width));
    switch (Case) {
    case 0:
      Copy.Output.Size = 0;
      break;
    case 1:
      Copy.Output.Size = 16; // vector uncertainty has no scalar contract
      break;
    case 2:
      Copy.Inputs[0].Size = 0;
      break;
    case 3:
      Copy.addInput(NdVar::cst(0, Width));
      break;
    case 4:
      Copy.Opcode = NdOp::SUBBYTES;
      Copy.addInput(NdVar::cst(Width, Width));
      break;
    case 5:
      Copy.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
      break;
    case 6:
      Copy.MemoryOrdering = NdMemoryOrdering::Acquire;
      break;
    }
    EXPECT_FALSE(Emulator.step(Copy));
    EXPECT_EQ(Emulator.getRegister(mipsreg::V0), 123u);
    EXPECT_FALSE(Emulator.skips().any());
  }
}

TEST_P(MIPSScalar, EveryMergeOffsetMatchesPinnedUnicorn) {
#ifndef NEVERD_MIPS_UNICORN_REFERENCE
  GTEST_SKIP() << "The pinned Unicorn reference was not built";
#else
  const bool Wide = isMIPS64(GetParam());
  const bool Little = archLittleEndian(GetParam());
  const std::array<uint8_t, 8> Data = {0x83, 0x21, 0x46, 0x65,
                                       0x9a, 0xbc, 0xde, 0xf1};
  for (unsigned Size : {4u, 8u}) {
    if (Size == 8 && !Wide)
      continue;
    for (bool Left : {true, false})
      for (unsigned Offset = 0; Offset != Size; ++Offset) {
        SCOPED_TRACE(testing::Message()
                     << Size << ':' << Left << ':' << Offset);
        uc_engine *Raw = nullptr;
        const auto Mode = static_cast<uc_mode>(
            (Wide ? UC_MODE_MIPS64 : UC_MODE_MIPS32) |
            (Little ? UC_MODE_LITTLE_ENDIAN : UC_MODE_BIG_ENDIAN));
        ASSERT_EQ(uc_open(UC_ARCH_MIPS, Mode, &Raw), UC_ERR_OK);
        std::unique_ptr<uc_engine, decltype(&uc_close)> Reference(Raw,
                                                                  uc_close);
        ASSERT_EQ(
            uc_ctl_set_cpu_model(Raw, Wide ? int(UC_CPU_MIPS64_MIPS64R2_GENERIC)
                                           : int(UC_CPU_MIPS32_24KC)),
            UC_ERR_OK);
        ASSERT_EQ(uc_mem_map(Raw, 0x1000, 0x2000, UC_PROT_ALL), UC_ERR_OK);
        const unsigned Opcode =
            Size == 8 ? (Left ? 0x1a : 0x1b) : (Left ? 0x22 : 0x26);
        const uint32_t Word = (Opcode << 26) | (4 << 21) | (2 << 16) | Offset;
        const auto Code = bytes(Word);
        ASSERT_EQ(uc_mem_write(Raw, 0x1000, Code.data(), Code.size()),
                  UC_ERR_OK);
        ASSERT_EQ(uc_mem_write(Raw, 0x2000, Data.data(), Data.size()),
                  UC_ERR_OK);
        uint64_t Base = 0x2000, Old = UINT64_C(0xffffffffaabbccdd), Actual = 0;
        ASSERT_EQ(uc_reg_write(Raw, UC_MIPS_REG_A0, &Base), UC_ERR_OK);
        ASSERT_EQ(uc_reg_write(Raw, UC_MIPS_REG_V0, &Old), UC_ERR_OK);
        ASSERT_EQ(uc_emu_start(Raw, 0x1000, 0x1004, 0, 1), UC_ERR_OK);
        ASSERT_EQ(uc_reg_read(Raw, UC_MIPS_REG_V0, &Actual), UC_ERR_OK);
        auto Image = image(0x2000, Data);
        NdOpEmulator Emulator(Image);
        Emulator.setStrictMode(true);
        Emulator.setRegister(mipsreg::A0, Base);
        Emulator.setRegister(mipsreg::V0, Wide ? Old : uint32_t(Old));
        ASSERT_TRUE(execute(Emulator, Word));
        EXPECT_EQ(Emulator.getRegister(mipsreg::V0),
                  Wide ? Actual : uint32_t(Actual));
      }
  }
#endif
}

TEST_P(MIPSScalar, MalformedScalarContractsFailBeforeReadingOrWriting) {
  const unsigned Width = isMIPS64(GetParam()) ? 8 : 4;
  const std::array<uint8_t, 4> Data = {0x80, 0x91, 0xa2, 0xb3};
  auto Image = image(0x2000, Data);
  for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
    SCOPED_TRACE(Mutation);
    LowOp Op;
    Op.Opcode = NdOp::INTRINSIC;
    Op.Output = NdVar::reg(mipsreg::V0, 4);
    Op.addInput(NdVar::cst(uint64_t(Intrinsic::MIPSLwl), sizeof(Intrinsic)));
    Op.addInput(NdVar::cst(0x2000, Width));
    Op.addInput(NdVar::cst(0, 4));
    switch (Mutation) {
    case 0:
      Op.NumInputs = 2;
      break;
    case 1:
      Op.Inputs[0].Size = 8;
      break;
    case 2:
      Op.Inputs[1].Size = 2;
      break;
    case 3:
      Op.Inputs[2].Size = 8;
      break;
    case 4:
      Op.Output.Size = 8;
      break;
    case 5:
      Op.Output = NdVar::cst(0, 4);
      break;
    case 6:
      Op.MemoryOrdering = NdMemoryOrdering::Acquire;
      break;
    case 7:
      Op.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
      break;
    }
    NdOpEmulator Emulator(Image);
    Emulator.setStrictMode(true);
    Emulator.setLoadCollect(true);
    Emulator.setRegister(mipsreg::V0, 123);
    EXPECT_FALSE(Emulator.step(Op));
    EXPECT_EQ(Emulator.getRegister(mipsreg::V0), 123u);
    EXPECT_TRUE(Emulator.getLoadRecords().empty());
    EXPECT_FALSE(Emulator.skips().any());
  }
}

TEST_P(MIPSScalar,
       PartialAccumulatorWritesTransportUnconsumedProducerUnknowns) {
  auto Image = image(0x2000, {});
  for (bool Strict : {false, true})
    for (bool High : {false, true})
      for (uint32_t Producer :
           {0x00850018u, 0x00850019u, 0x0085001au, 0x0085001bu})
        for (bool Consume : {false, true}) {
          NdOpEmulator E(Image);
          E.setStrictMode(Strict);
          E.setRegister(mipsreg::A0, 10);
          E.setRegister(mipsreg::A1, 3);
          E.setRegister(mipsreg::A2, 99);
          ASSERT_TRUE(execute(E, Producer));
          const auto Other = High ? mipsreg::LO : mipsreg::HI;
          const auto Expected = E.getRegister(Other);
          if (Consume)
            ASSERT_TRUE(execute(E, 0x00000010)); // MFHI $zero consumes too.
          ASSERT_TRUE(execute(E, High ? 0x00c00011 : 0x00c00013));
          EXPECT_EQ(E.getRegister(High ? mipsreg::HI : mipsreg::LO), 99u);
          if (Consume)
            EXPECT_EQ(E.getRegister(Other), Expected);
          else
            EXPECT_FALSE(E.getRegister(Other));
          ASSERT_TRUE(execute(E, High ? 0x00001012 : 0x00001010));
          if (!Consume)
            EXPECT_FALSE(E.getRegister(mipsreg::V0));
          // A fresh pair is well-defined even after the unknown transport.
          ASSERT_TRUE(execute(E, 0x00800011));
          ASSERT_TRUE(execute(E, 0x00a00013));
          EXPECT_EQ(E.getRegister(mipsreg::HI), 10u);
          EXPECT_EQ(E.getRegister(mipsreg::LO), 3u);
        }
  NdOpEmulator E(Image);
  E.setStrictMode(true);
  E.setRegister(mipsreg::A0, 7);
  E.setRegister(mipsreg::A1, 9);
  ASSERT_TRUE(execute(E, 0x00800011)); // Entry producer history is unknown.
  EXPECT_FALSE(E.getRegister(mipsreg::LO));
  ASSERT_TRUE(execute(E, 0x00a00013));
  EXPECT_EQ(E.getRegister(mipsreg::HI), 7u);
  EXPECT_EQ(E.getRegister(mipsreg::LO), 9u);
}

INSTANTIATE_TEST_SUITE_P(EndianAndWidth, MIPSScalar,
                         testing::Values(Arch::MIPS32, Arch::MIPS32EL,
                                         Arch::MIPS64, Arch::MIPS64EL));

} // namespace
