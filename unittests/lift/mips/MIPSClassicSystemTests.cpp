//===- MIPSClassicSystemTests.cpp - Classic MIPS system transfers --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read physical MIPS32/64 encodings through the decoder and execute them
/// against a caller-owned system context. Check effects at both GPR widths.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/MIPS/MIPSCachePlatform.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/lift/MIPS/MIPSRegs.h"

#include "llvm/Support/Endian.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd {
namespace {

class MIPSClassicSystem : public testing::TestWithParam<Arch> {
protected:
  BinaryImage Image;
  Decoder Decode;

  void SetUp() override {
    Image.Arch = GetParam();
    Image.Bits = isMIPS64(GetParam()) ? Bitness::Bits64 : Bitness::Bits32;
    Image.MIPS.emplace();
    Image.MIPS->ABI = isMIPSN32(GetParam())  ? MIPSABI::N32
                      : isMIPS64(GetParam()) ? MIPSABI::N64
                                             : MIPSABI::O32;
  }

  uint64_t word(uint32_t Value) const {
    return isMIPS64(GetParam()) ? uint64_t(int64_t(int32_t(Value))) : Value;
  }

  bool lift(uint32_t Word, std::vector<LowOp> &Ops) {
    uint8_t Bytes[4];
    llvm::support::endian::write32(Bytes, Word,
                                   archLittleEndian(GetParam())
                                       ? llvm::endianness::little
                                       : llvm::endianness::big);
    DecodedInsn Instruction;
    if (Decode.decodeOneForLift(Bytes, sizeof(Bytes), 0x10100, Instruction) !=
        4)
      return false;
    try {
      Decode.liftToLow(Instruction, Ops);
    } catch (const UnliftedInstruction &) {
      EXPECT_TRUE(Ops.empty());
      return false;
    }
    return true;
  }

  bool run(uint32_t Word, NdOpEmulator &E, MIPSSystemContext &C) {
    std::vector<LowOp> Ops;
    if (!lift(Word, Ops))
      return false;
    for (const auto &Op : Ops)
      if (!(Op.Opcode == NdOp::INTRINSIC ? E.stepMIPSSystem(Op, C)
                                         : E.step(Op)))
        return false;
    return true;
  }
};

TEST_P(MIPSClassicSystem, HardwareReadsKeepThePhysicalRegisterAndBytes) {
  for (unsigned Revision : {2u, 3u, 5u}) {
    SCOPED_TRACE(Revision);
    Image.MIPS->ISARevision = Revision;
    ASSERT_TRUE(Decode.init(Image));
    for (bool Text : {false, true}) {
      SCOPED_TRACE(Text);
      Decode.setText(Text);
      Decode.setDetail(Text);
      for (unsigned Index : {0u, 1u, 2u, 3u, 29u, 30u, 31u}) {
        SCOPED_TRACE(Index);
        uint8_t Bytes[4];
        const auto Order = archLittleEndian(GetParam())
                               ? llvm::endianness::little
                               : llvm::endianness::big;
        const auto Word = 0x7c02003bu | (Index << 11);
        llvm::support::endian::write32(Bytes, Word, Order);
        DecodedInsn I;
        ASSERT_EQ(Text
                      ? Decode.decodeOne(Bytes, sizeof(Bytes), 0x10100, I)
                      : Decode.decodeOneLight(Bytes, sizeof(Bytes), 0x10100, I),
                  4);
        EXPECT_EQ(I.Id, MIPS_INS_RDHWR);
        ASSERT_NE(I.Raw, nullptr);
        EXPECT_EQ(llvm::support::endian::read32(I.Raw->bytes, Order), Word);
        if (!Text)
          continue;
        ASSERT_NE(I.Raw->detail, nullptr);
        const auto &M = I.Raw->detail->mips;
        ASSERT_EQ(M.op_count, 2);
        EXPECT_EQ(M.operands[0].reg, MIPS_REG_V0);
        EXPECT_EQ(M.operands[0].access, CS_AC_WRITE);
        EXPECT_EQ(M.operands[1].reg, MIPS_REG_HWR0 + Index);
        EXPECT_EQ(M.operands[1].access, CS_AC_READ);
        EXPECT_EQ(I.Raw->op_str, "$v0, $" + std::to_string(Index));
      }
    }
  }
}

TEST_P(MIPSClassicSystem, StatusAndHardwareReadsNeedTheIssuingContext) {
  for (unsigned Revision : {2u, 3u, 5u}) {
    SCOPED_TRACE(Revision);
    Image.MIPS->ISARevision = Revision;
    ASSERT_TRUE(Decode.init(Image));
    NdOpEmulator E(Image);
    E.setStrictMode(true);
    E.setRegister(mipsreg::V0, 7);
    MIPSSystemContext C;
    C.Status = 0x80000101;
    EXPECT_FALSE(run(0x40026000, E, C)); // mfc0 v0,Status
    EXPECT_FALSE(run(0x41626000, E, C)); // di v0
    EXPECT_EQ(E.getRegister(mipsreg::V0), 7u);
    C.CP0Usable = true;
    ASSERT_TRUE(run(0x41626000, E, C));
    EXPECT_EQ(E.getRegister(mipsreg::V0), word(0x80000101));
    EXPECT_EQ(C.Status, 0x80000100u);
    EXPECT_TRUE(C.ExecutionHazardPending);
    EXPECT_FALSE(run(0x40026000, E, C));
    ASSERT_TRUE(run(0x000000c0, E, C)); // ehb
    ASSERT_TRUE(run(0x40026000, E, C));
    EXPECT_EQ(E.getRegister(mipsreg::V0), word(0x80000100));
    ASSERT_TRUE(run(0x41606020, E, C)); // ei zero
    EXPECT_EQ(C.Status, 0x80000101u);
    ASSERT_TRUE(run(0x000000c0, E, C));
    // A board supplies writable Status bits. No board means no write.
    EXPECT_FALSE(run(0x40806000, E, C));
    EXPECT_EQ(C.Status, 0x80000101u);

    C.CP0Usable = false;
    constexpr uint64_t UserLocal = 0xbadca11f81234567ull;
    C.Hardware = MIPSHardwareObservation{29, UserLocal};
    EXPECT_FALSE(run(0x7c02e83b, E, C)); // rdhwr v0,$29
    ASSERT_TRUE(C.Hardware);
    C.HWREna = 1u << 29;
    ASSERT_TRUE(run(0x7c02e83b, E, C));
    EXPECT_EQ(E.getRegister(mipsreg::V0),
              isMIPS64(GetParam()) ? UserLocal : uint32_t(UserLocal));
    EXPECT_FALSE(C.Hardware);
    EXPECT_FALSE(run(0x7c02e83b, E, C));
    C.Hardware = MIPSHardwareObservation{2, 0x80000003};
    C.HWREna = 1u << 2;
    ASSERT_TRUE(run(0x7c02103b, E, C)); // rdhwr v0,$2
    EXPECT_EQ(E.getRegister(mipsreg::V0), word(0x80000003));
    C.Hardware = MIPSHardwareObservation{2, 47};
    C.HWREna |= 1u << 3;
    EXPECT_FALSE(run(0x7c00183b, E, C)); // wrong observation for $3
    ASSERT_TRUE(C.Hardware);
    ASSERT_TRUE(run(0x7c00103b, E, C)); // rdhwr zero,$2 still observes
    EXPECT_FALSE(C.Hardware);
    EXPECT_EQ(E.getRegister(mipsreg::V0), word(0x80000003));
  }
}

TEST_P(MIPSClassicSystem, CP0TransfersPreserveSelectorsAndViews) {
  class Board final : public MIPSCP0Platform {
  public:
    uint64_t Value = 0;
    std::optional<uint32_t> readWord(uint8_t Key,
                                     MIPSSystemContext &) override {
      if (Key == 0x6d)
        return uint32_t(Value);
      return std::nullopt;
    }
    bool writeWord(uint8_t Key, uint32_t V, MIPSSystemContext &) override {
      if (Key != 0x6d)
        return false;
      Value = V;
      return true;
    }
    std::optional<uint64_t> readExtended(uint8_t Key, MIPSCP0ExtendedView View,
                                         MIPSSystemContext &) override {
      if (Key == 0x6d && View == MIPSCP0ExtendedView::Doubleword)
        return Value;
      return std::nullopt;
    }
    bool writeExtended(uint8_t Key, MIPSCP0ExtendedView View, uint64_t V,
                       MIPSSystemContext &) override {
      if (Key != 0x6d || View != MIPSCP0ExtendedView::Doubleword)
        return false;
      Value = V;
      return true;
    }
  } B;
  for (unsigned Revision : {1u, 2u, 3u, 5u}) {
    SCOPED_TRACE(Revision);
    Image.MIPS->ISARevision = Revision;
    ASSERT_TRUE(Decode.init(Image));
    NdOpEmulator E(Image);
    E.setStrictMode(true);
    MIPSSystemContext C;
    C.CP0Usable = true;
    C.CP0 = &B;
    for (bool Double : {false, true}) {
      if (Double && !isMIPS64(GetParam()))
        continue;
      SCOPED_TRACE(Double);
      constexpr uint64_t Data = 0x1234567880000001ull;
      E.setRegister(mipsreg::A0, isMIPS64(GetParam()) ? Data : uint32_t(Data));
      ASSERT_TRUE(run(Double ? 0x40a46803 : 0x40846803, E, C));
      EXPECT_EQ(B.Value, Double ? Data : uint32_t(Data));
      EXPECT_TRUE(C.ExecutionHazardPending);
      C.completeInstructionHazardBarrier();
      ASSERT_TRUE(run(Double ? 0x40226803 : 0x40026803, E, C));
      EXPECT_EQ(E.getRegister(mipsreg::V0),
                Double ? Data : word(uint32_t(Data)));
      EXPECT_FALSE(run(0x40026802, E, C));
    }
  }
}

TEST_P(MIPSClassicSystem, CacheRequestsCarryTheReleaseAndSignedOffset) {
  class Board final : public MIPSCachePlatform {
  public:
    std::optional<MIPSCacheRequest> Request;
    std::optional<MIPSCacheTranslation> translateDataRead(uint32_t V) override {
      return MIPSCacheTranslation{MIPSCacheMapping::Cached, V};
    }
    std::optional<MIPSCacheTranslation>
    translateDataRead64(uint64_t V) override {
      return MIPSCacheTranslation{MIPSCacheMapping::Cached, V};
    }
    bool apply(const MIPSCacheRequest &R) override {
      Request = R;
      return true;
    }
  } B;
  for (unsigned Revision : {1u, 2u, 3u, 5u}) {
    SCOPED_TRACE(Revision);
    Image.MIPS->ISARevision = Revision;
    ASSERT_TRUE(Decode.init(Image));
    NdOpEmulator E(Image);
    E.setStrictMode(true);
    const uint64_t Base = isMIPS64(GetParam()) ? 0x100009000ull : 0x9000;
    E.setRegister(mipsreg::A0, Base);
    MIPSSystemContext C;
    C.Cache = &B;
    B.Request.reset();
    EXPECT_FALSE(run(0xbc958000, E, C)); // cache 21,-32768(a0)
    EXPECT_FALSE(B.Request);
    ASSERT_TRUE(run(0xcc9e7fff, E, C)); // pref 30,32767(a0)
    ASSERT_TRUE(B.Request);
    EXPECT_EQ(B.Request->Encoding, 30u);
    EXPECT_EQ(B.Request->ISARevision, Revision);
    EXPECT_EQ(B.Request->VirtualAddress, Base + 32767);
    C.CP0Usable = true;
    ASSERT_TRUE(run(0xbc958000, E, C));
    EXPECT_EQ(B.Request->Encoding, 21u);
    EXPECT_EQ(B.Request->ISARevision, Revision);
    EXPECT_EQ(B.Request->VirtualAddress, Base - 32768);
    EXPECT_EQ(B.Request->Action, MIPSCacheAction::HitWritebackInvalidate);
  }
}

TEST_P(MIPSClassicSystem, RefusesUnavailableAndReservedEncodings) {
  for (unsigned Revision : {1u, 2u, 3u, 5u}) {
    SCOPED_TRACE(Revision);
    Image.MIPS->ISARevision = Revision;
    ASSERT_TRUE(Decode.init(Image));
    const auto Reject = [&](uint32_t Word) {
      SCOPED_TRACE(Word);
      std::vector<LowOp> Ops;
      EXPECT_FALSE(lift(Word, Ops));
      EXPECT_TRUE(Ops.empty());
    };
    Reject(0x40026008); // reserved MFC0 field
    Reject(0x40426000); // high-word view needs additional profile evidence
    Reject(0x40020001); // no MT ASE
    Reject(0x7c02e87b); // nonzero hardware selector
    Reject(0x7c02203b); // hardware register 4 requires Release 6
    Reject(0x41626001); // reserved DI field
    if (Revision == 1) {
      Reject(0x41626000);
      Reject(0x41626020);
      Reject(0x7c02e83b);
    }
    if (!isMIPS64(GetParam())) {
      Reject(0x40226803);
      Reject(0x40a46803);
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Profiles, MIPSClassicSystem,
                         testing::Values(Arch::MIPS32, Arch::MIPS32EL,
                                         Arch::MIPS64, Arch::MIPS64EL,
                                         Arch::MIPS64N32, Arch::MIPS64N32EL));
} // namespace
} // namespace neverd
