//===- X64WordLaneTests.cpp - Checked XMM lane insertion/extraction -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "X64VectorTestSupport.h"

#include <climits>
#include <stdexcept>

namespace neverd::emulation {
namespace {
using namespace vector_test;
constexpr Input Words{{0x0123456789abcdefULL, 0xfedcba9876543210ULL},
                      {0xa5a5f00ddead8001ULL, 0x0123456789abcdefULL}};
constexpr unsigned Controls[] = {0, 1, 2, 3, 4, 5, 6, 7, 0x80, 0xf9, 0xff};
constexpr unsigned Registers[] = {0, 7, 8, 15};
constexpr unsigned ElementBytes = 2;

// Original SSE2 encodings, independent of the admission inventory. PEXTRW
// reverses the ModRM roles: reg selects the GPR and r/m selects the XMM.
std::vector<uint8_t> instruction(bool Extract, bool Memory, unsigned Vector,
                                 bool ExtendedGPR, unsigned Control,
                                 bool RexW = false) {
  const unsigned General = ExtendedGPR ? 15 : 0;
  const unsigned Reg = Extract ? General : Vector;
  const unsigned RM = Memory ? 1 : Extract ? Vector : General;
  std::vector<uint8_t> Bytes{0x66};
  const unsigned Rex =
      0x40 | (RexW ? 8 : 0) | (Reg >= 8 ? 4 : 0) | (RM >= 8 ? 1 : 0);
  if (Rex != 0x40)
    Bytes.push_back(Rex);
  Bytes.push_back(0x0f);
  Bytes.push_back(Extract ? 0xc5 : 0xc4);
  Bytes.push_back((Memory ? 0 : 0xc0) | ((Reg & 7) << 3) | (RM & 7));
  Bytes.push_back(Control);
  return Bytes;
}

uint64_t word(const RegisterValue &V, unsigned Control) {
  const unsigned Lane = Control & 7;
  return (V[Lane / 4] >> (16 * (Lane % 4))) & UINT16_MAX;
}
void insert(RegisterValue &V, unsigned Control, uint64_t Value) {
  const unsigned Lane = Control & 7;
  const unsigned Shift = 16 * (Lane % 4);
  V[Lane / 4] = (V[Lane / 4] & ~(uint64_t(UINT16_MAX) << Shift)) |
                ((Value & UINT16_MAX) << Shift);
}

class X64WordLane : public X64VectorTest {
protected:
  void initialize(unsigned Vector, uint64_t Address = Data) {
    seed(Words, Address);
    llvm::cantFail(CPU->setReg(X64Register::PC, Code));
    llvm::cantFail(CPU->setXmm(Vector, Words.Left));
    llvm::cantFail(CPU->setReg(X64Register::AX, Words.Right[0]));
    llvm::cantFail(CPU->setReg(X64Register::R15, Words.Right[0]));
  }
  void mapSecondPage() {
    llvm::cantFail(
        CPU->map(Data + PageSize, PageSize, Read | Write | UserAccessible));
    llvm::cantFail(CPU->mapAlias(Alias + PageSize, Data + PageSize, PageSize,
                                 Read | Write | UserAccessible));
  }
  void checkRegisters(bool Extract) {
    for (unsigned Vector : Registers)
      for (unsigned Control : Controls)
        for (bool Extended : {false, true})
          for (bool RexW : {false, true}) {
            SCOPED_TRACE(Vector);
            SCOPED_TRACE(Control);
            SCOPED_TRACE(Extended);
            SCOPED_TRACE(RexW);
            initialize(Vector);
            auto Expected = snapshot();
            if (Extract)
              Expected[Extended ? CPURegister::X64R15 : CPURegister::X64AX] = {
                  word(Words.Left, Control), 0};
            else
              insert(Expected[vectorRegister(GuestArchitecture::X64, Vector)],
                     Control, Words.Right[0]);
            unsigned Accesses = 0;
            BackendHooks Hooks;
            Hooks.Read = [&](uint64_t, unsigned) { ++Accesses; };
            Hooks.Write = [&](uint64_t, unsigned, uint64_t) { ++Accesses; };
            const auto Bytes =
                instruction(Extract, false, Vector, Extended, Control, RexW);
            const auto Exit = run(Bytes, std::move(Hooks));
            ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
            Expected[CPURegister::X64PC] = {Code + Bytes.size(), 0};
            EXPECT_EQ(snapshot(), Expected);
            EXPECT_EQ(Accesses, 0u);
          }
  }
};

TEST_P(X64WordLane, InsertRegisterPreservesOtherLanesAndState) {
  checkRegisters(false);
}
TEST_P(X64WordLane, ExtractRegisterZeroExtendsAndPreservesSource) {
  checkRegisters(true);
}

TEST_P(X64WordLane, MemoryReadsExactlyTwoBytesIncludingPageEndAndUnaligned) {
  for (unsigned Vector : Registers)
    for (unsigned Control : Controls)
      for (uint64_t Offset : {uint64_t(1), PageSize - ElementBytes}) {
        initialize(Vector, Data + Offset);
        llvm::cantFail(
            CPU->writeInteger(Data + Offset, Words.Right[0], ElementBytes));
        auto Expected = snapshot();
        unsigned Reads = 0, Writes = 0;
        BackendHooks Hooks;
        Hooks.Read = [&](uint64_t Address, unsigned Size) {
          EXPECT_EQ(Address, Data + Offset);
          EXPECT_EQ(Size, ElementBytes);
          EXPECT_EQ(snapshot(), Expected);
          ++Reads;
        };
        Hooks.Write = [&](uint64_t, unsigned, uint64_t) { ++Writes; };
        // The next page is absent: a widened read would fault at page end.
        const auto Bytes = instruction(false, true, Vector, false, Control);
        const auto Exit = run(Bytes, std::move(Hooks));
        ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
        insert(Expected[vectorRegister(GuestArchitecture::X64, Vector)],
               Control, Words.Right[0]);
        Expected[CPURegister::X64PC] = {Code + Bytes.size(), 0};
        EXPECT_EQ(snapshot(), Expected);
        EXPECT_EQ(Reads, 1u);
        EXPECT_EQ(Writes, 0u);
        EXPECT_EQ(llvm::cantFail(CPU->readInteger(Data + Offset, ElementBytes)),
                  Words.Right[0] & UINT16_MAX);
      }
}

TEST_P(X64WordLane, InsertByteSelectsLowByteOfRegisterOrLastByteOfPage) {
  constexpr uint64_t Last = Data + PageSize - 1;
  for (bool Memory : {false, true})
    for (unsigned Control = 0; Control <= UINT8_MAX; ++Control) {
      SCOPED_TRACE(Memory);
      SCOPED_TRACE(Control);
      initialize(15, Last);
      if (Memory)
        llvm::cantFail(CPU->writeInteger(Last, 0xb7, 1));
      auto Expected = snapshot();
      const auto RAM = llvm::cantFail(CPU->readInteger(Last, 1));
      unsigned Reads = 0;
      BackendHooks Hooks;
      Hooks.Read = [&](uint64_t Address, unsigned Size) {
        EXPECT_EQ(Address, Last);
        EXPECT_EQ(Size, 1u);
        EXPECT_EQ(snapshot(), Expected);
        ++Reads;
      };
      Hooks.Write = [&](uint64_t, unsigned, uint64_t) { ADD_FAILURE(); };
      const uint8_t Bytes[] = {0x66,
                               uint8_t(Memory ? 0x44 : 0x45),
                               0x0f,
                               0x3a,
                               0x20,
                               uint8_t(Memory ? 0x39 : 0xff),
                               uint8_t(Control)};
      const auto Exit = run(Bytes, std::move(Hooks));
      ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
      const unsigned Lane = Control & 15;
      const unsigned Shift = (Lane % WordBytes) * CHAR_BIT;
      auto &Part = Expected[CPURegister::X64V15][Lane / WordBytes];
      const uint64_t Byte = Memory ? 0xb7 : (Words.Right[0] & UINT8_MAX);
      Part = (Part & ~(uint64_t(UINT8_MAX) << Shift)) | (Byte << Shift);
      Expected[CPURegister::X64PC] = {Code + sizeof(Bytes), 0};
      EXPECT_EQ(snapshot(), Expected);
      EXPECT_EQ(llvm::cantFail(CPU->readInteger(Last, 1)), RAM);
      EXPECT_EQ(Reads, unsigned(Memory));
    }
}

TEST_P(X64WordLane, InsertDWordPreservesOtherLanesAndReadsExactlyFourBytes) {
  // PINSRD xmm15, r15d or [rcx], imm8. The upper six bits are ignored.
  constexpr RegisterValue Inserted[] = {
      {0x01234567dead8001ULL, 0xfedcba9876543210ULL},
      {0xdead800189abcdefULL, 0xfedcba9876543210ULL},
      {0x0123456789abcdefULL, 0xfedcba98dead8001ULL},
      {0x0123456789abcdefULL, 0xdead800176543210ULL}};
  constexpr unsigned Width = 4;
  for (uint64_t Offset : {uint64_t(0), uint64_t(1), PageSize - Width}) {
    const bool Memory = Offset != 0;
    for (unsigned Control : Controls) {
      SCOPED_TRACE(Offset);
      SCOPED_TRACE(Control);
      initialize(15, Data + Offset);
      if (Memory)
        llvm::cantFail(CPU->writeInteger(Data + Offset, Words.Right[0], Width));
      auto Expected = snapshot();
      unsigned Reads = 0, Writes = 0;
      BackendHooks Hooks;
      Hooks.Read = [&](uint64_t Address, unsigned Size) {
        EXPECT_EQ(Address, Data + Offset);
        EXPECT_EQ(Size, Width);
        EXPECT_EQ(snapshot(), Expected);
        ++Reads;
      };
      Hooks.Write = [&](uint64_t, unsigned, uint64_t) { ++Writes; };
      const uint8_t Bytes[] = {0x66,
                               uint8_t(Memory ? 0x44 : 0x45),
                               0x0f,
                               0x3a,
                               0x22,
                               uint8_t(Memory ? 0x39 : 0xff),
                               uint8_t(Control)};
      const auto Exit = run(Bytes, std::move(Hooks));
      ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
      Expected[vectorRegister(GuestArchitecture::X64, 15)] =
          Inserted[Control & 3];
      Expected[CPURegister::X64PC] = {Code + sizeof(Bytes), 0};
      EXPECT_EQ(snapshot(), Expected);
      EXPECT_EQ(Reads, Memory ? 1u : 0u);
      EXPECT_EQ(Writes, 0u);
    }
  }
}

TEST_P(X64WordLane, BinderPointersInsertAsQuadWords) {
  for (uint64_t Offset : {uint64_t(0), uint64_t(1), PageSize - 8}) {
    const bool Memory = Offset != 0;
    for (unsigned Control : Controls) {
      SCOPED_TRACE(Offset);
      SCOPED_TRACE(Control);
      initialize(15, Data + Offset);
      if (Memory)
        llvm::cantFail(CPU->writeInteger(Data + Offset, Words.Right[0], 8));
      auto Expected = snapshot();
      unsigned Reads = 0, Writes = 0;
      BackendHooks Hooks;
      Hooks.Read = [&](uint64_t Address, unsigned Size) {
        EXPECT_EQ(Address, Data + Offset);
        EXPECT_EQ(Size, 8u);
        EXPECT_EQ(snapshot(), Expected);
        ++Reads;
      };
      Hooks.Write = [&](uint64_t, unsigned, uint64_t) { ++Writes; };
      // PINSRQ xmm15, r15 or [rcx], imm8.
      const uint8_t Bytes[] = {0x66,
                               uint8_t(Memory ? 0x4c : 0x4d),
                               0x0f,
                               0x3a,
                               0x22,
                               uint8_t(Memory ? 0x39 : 0xff),
                               uint8_t(Control)};
      const auto Exit = run(Bytes, std::move(Hooks));
      ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
      Expected[CPURegister::X64V15][Control & 1] = Words.Right[0];
      Expected[CPURegister::X64PC] = {Code + sizeof(Bytes), 0};
      EXPECT_EQ(snapshot(), Expected);
      EXPECT_EQ(Reads, Memory ? 1u : 0u);
      EXPECT_EQ(Writes, 0u);
    }
  }
}

TEST_P(X64WordLane, ExtractDWordsQuadWordsAndFloatBits) {
  // PEXTRD, PEXTRQ and EXTRACTPS. The dword results include the sign bit
  // and an unquieted signaling NaN. No floating-point conversion occurs.
  constexpr RegisterValue Source{0x7f80000189abcdefULL, 0xfedcba9876543210ULL};
  constexpr uint64_t DWords[] = {0x89abcdef, 0x7f800001, 0x76543210,
                                 0xfedcba98};
  for (unsigned Kind : {0u, 1u, 2u}) {
    const bool Wide = Kind == 1;
    const unsigned Size = Wide ? 8 : 4;
    for (uint64_t Offset : {uint64_t(0), uint64_t(1), PageSize - Size}) {
      const bool Memory = Offset != 0;
      const uint64_t Address = Data + Offset;
      for (unsigned Control : Controls) {
        SCOPED_TRACE(Kind);
        SCOPED_TRACE(Offset);
        SCOPED_TRACE(Control);
        initialize(15, Address);
        llvm::cantFail(CPU->setXmm(15, Source));
        if (Memory) {
          llvm::cantFail(CPU->writeInteger(Address - 1, 0x74, 1));
          llvm::cantFail(CPU->writeInteger(Address, 0, Size));
          if (Offset == 1)
            llvm::cantFail(CPU->writeInteger(Address + Size, 0xab, 1));
        }
        auto Expected = snapshot();
        const uint64_t Lane = Wide ? Source[Control & 1] : DWords[Control & 3];
        unsigned Reads = 0, Writes = 0;
        BackendHooks Hooks;
        Hooks.Read = [&](uint64_t, unsigned) { ++Reads; };
        Hooks.Write = [&](uint64_t At, unsigned Count, uint64_t Value) {
          EXPECT_EQ(At, Address);
          EXPECT_EQ(Count, Size);
          EXPECT_EQ(Value, Lane);
          EXPECT_EQ(snapshot(), Expected);
          ++Writes;
        };
        const uint8_t Bytes[] = {
            0x66,
            uint8_t((Memory ? 0x44 : 0x45) | (Wide ? 8 : 0)),
            0x0f,
            0x3a,
            uint8_t(Kind == 2 ? 0x17 : 0x16),
            uint8_t(Memory ? 0x39 : 0xff),
            uint8_t(Control)};
        const auto Exit = run(Bytes, std::move(Hooks));
        ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
        if (Memory) {
          EXPECT_EQ(llvm::cantFail(CPU->readInteger(Address, Size)), Lane);
          EXPECT_EQ(llvm::cantFail(CPU->readInteger(Address - 1, 1)), 0x74u);
          if (Offset == 1)
            EXPECT_EQ(llvm::cantFail(CPU->readInteger(Address + Size, 1)),
                      0xabu);
        } else {
          Expected[CPURegister::X64R15] = {Lane, 0};
        }
        Expected[CPURegister::X64PC] = {Code + sizeof(Bytes), 0};
        EXPECT_EQ(snapshot(), Expected);
        EXPECT_EQ(Reads, 0u);
        EXPECT_EQ(Writes, Memory ? 1u : 0u);
      }
    }
  }
}

TEST_P(X64WordLane, ExtractStorePreflightsBothPagesAndCanBeCancelled) {
  mapSecondPage();
  const uint64_t Address = Data + PageSize - 3;
  initialize(15, Address);
  llvm::cantFail(CPU->writeInteger(Address, Words.Right[0], 8));
  const auto Before = snapshot();
  llvm::cantFail(
      CPU->protect(Data + PageSize, PageSize, Read | UserAccessible));
  const uint8_t Bytes[] = {0x66, 0x4c, 0x0f, 0x3a, 0x16, 0x39, 0xff};
  BackendHooks Hooks;
  // Pre-effect hooks observe the attempted store before the page check.
  unsigned Previews = 0;
  Hooks.Write = [&](uint64_t At, unsigned Size, uint64_t Value) {
    EXPECT_EQ(At, Address);
    EXPECT_EQ(Size, 8u);
    EXPECT_EQ(Value, Words.Left[1]);
    EXPECT_EQ(snapshot(), Before);
    ++Previews;
  };
  Hooks.RecoverableFault = [](const BackendFault &) { return true; };
  const auto Fault = run(Bytes, std::move(Hooks));
  ASSERT_EQ(Fault.Kind, ExecutionExitKind::RecoverableFault)
      << Fault.Diagnostic;
  ASSERT_TRUE(Fault.Fault);
  EXPECT_EQ(Fault.Fault->Access, BackendAccessKind::Write);
  EXPECT_EQ(Fault.Fault->Address, Data + PageSize);
  EXPECT_EQ(Fault.Fault->Size, 5u);
  EXPECT_EQ(Fault.Fault->Kind, BackendFaultKind::Protection);
  EXPECT_EQ(Previews, 1u);
  EXPECT_EQ(snapshot(), Before);
  EXPECT_EQ(llvm::cantFail(CPU->readInteger(Address, 8)), Words.Right[0]);
  ASSERT_TRUE(CPU->takeRecoverableFault());
  llvm::cantFail(
      CPU->protect(Data + PageSize, PageSize, Read | Write | UserAccessible));
  BackendHooks Cancel;
  Cancel.Write = [&](uint64_t At, unsigned Size, uint64_t Value) {
    EXPECT_EQ(At, Address);
    EXPECT_EQ(Size, 8u);
    EXPECT_EQ(Value, Words.Left[1]);
    ++Previews;
    CPU->stop();
  };
  const auto Stop = run(Bytes, std::move(Cancel));
  ASSERT_EQ(Stop.Kind, ExecutionExitKind::Stopped) << Stop.Diagnostic;
  EXPECT_EQ(Previews, 2u);
  EXPECT_EQ(snapshot(), Before);
  EXPECT_EQ(llvm::cantFail(CPU->readInteger(Address, 8)), Words.Right[0]);
  const auto Retry = run(Bytes);
  ASSERT_EQ(Retry.Kind, ExecutionExitKind::Stopped) << Retry.Diagnostic;
  EXPECT_EQ(llvm::cantFail(CPU->readInteger(Address, 8)), Words.Left[1]);
}

TEST_P(X64WordLane, CrossPageFaultsPreserveStateAndRetry) {
  enum class Mapping { Absent, Denied, SupervisorOnly };
  for (unsigned Page : {0u, 1u})
    for (auto Kind :
         {Mapping::Absent, Mapping::Denied, Mapping::SupervisorOnly}) {
      if (Kind == Mapping::SupervisorOnly && !GetParam().User)
        continue;
      reset();
      ASSERT_FALSE(HasFatalFailure());
      mapSecondPage();
      const uint64_t Address = Data + PageSize - 1;
      initialize(15, Address);
      llvm::cantFail(CPU->writeInteger(Address, Words.Right[0], ElementBytes));
      const auto Before = snapshot();
      const uint64_t PageAddress = Data + Page * PageSize;
      if (Kind == Mapping::Absent)
        llvm::cantFail(CPU->addressSpace()->unmap(PageAddress, PageSize));
      else
        llvm::cantFail(CPU->protect(
            PageAddress, PageSize,
            Kind == Mapping::Denied ? Write | UserAccessible : Read | Write));
      BackendHooks Hooks;
      Hooks.RecoverableFault = [](const BackendFault &) { return true; };
      const auto Bytes = instruction(false, true, 15, false, 0xff);
      const auto Exit = run(Bytes, std::move(Hooks));
      ASSERT_EQ(Exit.Kind, ExecutionExitKind::RecoverableFault)
          << Exit.Diagnostic;
      ASSERT_TRUE(Exit.Fault);
      EXPECT_EQ(Exit.Fault->Address, Page ? PageAddress : Address);
      EXPECT_EQ(Exit.Fault->Size, 1u);
      EXPECT_EQ(Exit.Fault->Access, BackendAccessKind::Read);
      EXPECT_EQ(Exit.Fault->Kind, Kind == Mapping::Absent
                                      ? BackendFaultKind::UnmappedMemory
                                      : BackendFaultKind::Protection);
      EXPECT_EQ(snapshot(), Before);
      ASSERT_TRUE(CPU->takeRecoverableFault());
      if (Kind == Mapping::Absent)
        llvm::cantFail(CPU->mapAlias(PageAddress, Alias + Page * PageSize,
                                     PageSize, Read | Write | UserAccessible));
      else
        llvm::cantFail(
            CPU->protect(PageAddress, PageSize, Read | Write | UserAccessible));
      const auto Retry = run(Bytes);
      ASSERT_EQ(Retry.Kind, ExecutionExitKind::Stopped) << Retry.Diagnostic;
      auto Expected = Before;
      insert(Expected[CPURegister::X64V15], 0xff, Words.Right[0]);
      Expected[CPURegister::X64PC] = {Code + Bytes.size(), 0};
      EXPECT_EQ(snapshot(), Expected);
      EXPECT_EQ(llvm::cantFail(CPU->readInteger(Address, ElementBytes)),
                Words.Right[0] & UINT16_MAX);
    }
}

TEST_P(X64WordLane, ObserverCancellationPrecedesRegisterEffects) {
  for (bool Fail : {false, true}) {
    reset();
    ASSERT_FALSE(HasFatalFailure());
    initialize(15);
    const auto Before = snapshot();
    BackendHooks Hooks;
    unsigned Reads = 0;
    Hooks.Read = [&](uint64_t Address, unsigned Size) {
      EXPECT_EQ(Address, Data);
      EXPECT_EQ(Size, ElementBytes);
      ++Reads;
      if (Fail)
        throw std::runtime_error("word insertion observer failure");
      CPU->stop();
    };
    const auto Exit =
        run(instruction(false, true, 15, false, 7), std::move(Hooks));
    EXPECT_EQ(Exit.Kind, Fail ? ExecutionExitKind::BackendFailure
                              : ExecutionExitKind::Stopped);
    EXPECT_EQ(snapshot(), Before);
    EXPECT_EQ(Reads, 1u);
  }
}

TEST_P(X64WordLane, UnsupportedNeighborFormsRejectBeforeDataEffects) {
  const std::vector<std::vector<uint8_t>> Forms{
      {0x0f, 0xc4, 0x01, 0xff},                   // MMX PINSRW
      {0x0f, 0xc5, 0xc0, 0xff},                   // MMX PEXTRW
      {0xc5, 0xf9, 0xc4, 0x01, 0xff},             // VPINSRW
      {0xc5, 0xf9, 0xc5, 0xc0, 0xff},             // VPEXTRW
      {0x62, 0xf1, 0x7d, 0x08, 0xc4, 0x01, 0xff}, // EVEX VPINSRW
      {0x66, 0x0f, 0x3a, 0x15, 0xc0, 0xff},       // SSE4.1 PEXTRW
      {0x66, 0x0f, 0x3a, 0x15, 0x01, 0xff},       // SSE4.1 m16
      {0xc4, 0xe3, 0x79, 0x20, 0x01, 0xff},       // VPINSRB
      {0xf0, 0x66, 0x0f, 0x3a, 0x20, 0x01, 0xff}, // LOCK PINSRB
      {0xc4, 0xe3, 0x79, 0x22, 0x01, 0xff},       // VPINSRD
      {0xf0, 0x66, 0x0f, 0x3a, 0x22, 0x01, 0xff}, // LOCK PINSRD
      {0xc4, 0xe3, 0xf9, 0x22, 0x01, 0xff},       // VPINSRQ
      {0x66, 0x0f, 0x3a, 0x14, 0x01, 0xff},       // PEXTRB
      {0xc4, 0xe3, 0x79, 0x16, 0x01, 0xff},       // VPEXTRD
      {0xc4, 0xe3, 0xf9, 0x16, 0x01, 0xff},       // VPEXTRQ
      {0xc4, 0xe3, 0x79, 0x17, 0x01, 0xff},       // VEXTRACTPS
      {0xf0, 0x66, 0x0f, 0x3a, 0x16, 0x01, 0xff}, // LOCK PEXTRD
      {0xf0, 0x66, 0x0f, 0xc4, 0x01, 0xff}};      // LOCK PINSRW
  for (const auto &Bytes : Forms) {
    reset();
    ASSERT_FALSE(HasFatalFailure());
    initialize(0);
    const auto Before = snapshot();
    unsigned Accesses = 0;
    BackendHooks Hooks;
    Hooks.Read = [&](uint64_t, unsigned) { ++Accesses; };
    Hooks.Write = [&](uint64_t, unsigned, uint64_t) { ++Accesses; };
    const auto Exit = run(Bytes, std::move(Hooks));
    EXPECT_EQ(Exit.Kind, ExecutionExitKind::UnsupportedOperation)
        << Exit.Diagnostic;
    EXPECT_EQ(snapshot(), Before);
    EXPECT_EQ(Accesses, 0u);
  }
}

INSTANTIATE_TEST_SUITE_P(ExplicitBackends, X64WordLane,
                         testing::ValuesIn(Parameters),
                         [](const auto &Info) { return Info.param.Name; });
} // namespace
} // namespace neverd::emulation
