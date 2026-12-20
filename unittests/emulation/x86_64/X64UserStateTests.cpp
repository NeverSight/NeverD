//===- X64UserStateTests.cpp - Checked user FXSAVE and FXRSTOR ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// FXSAVE and FXRSTOR as checked-user-x64-v1 admits them on KVM, WHP and
/// checked Unicorn, against an independent encoding of the 32-bit pointer
/// layout: what FXSAVE stores and leaves alone, what FXRSTOR loads, and the
/// faults and refusals that precede any effect.
///
//===----------------------------------------------------------------------===//

#include "X64DAZTestSupport.h"
#include "arch/x86_64/CheckedX64Backend.h"
#include "gtest/gtest.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

#include <array>
#include <vector>

namespace neverd::emulation {
namespace {
#define NEVERD_USER_STATE_VALUE(Name, Value) constexpr uint64_t Name = Value;
#define NEVERD_USER_STATE_BYTES(Name, ...)                                     \
  constexpr uint8_t Name[] = {__VA_ARGS__};
#include "X64UserStateCases.def"
#undef NEVERD_USER_STATE_BYTES
#undef NEVERD_USER_STATE_VALUE

using Image = std::array<uint8_t, Area>;

struct Parameter {
  const char *Name;
  ExecutionBackendKind Backend;
};
void PrintTo(const Parameter &P, std::ostream *OS) { *OS << P.Name; }
constexpr Parameter Parameters[] = {
#define NEVERD_USER_STATE_BACKEND(Name, Backend)                               \
  {#Name, ExecutionBackendKind::Backend},
#include "X64UserStateCases.def"
#undef NEVERD_USER_STATE_BACKEND
};

// A legacy state: the x87 control, status and abridged tag words, eight
// registers, MXCSR and sixteen XMM registers.
struct State {
  uint16_t Control, Status;
  uint8_t Tags;
  std::array<RegisterValue, 8> Registers;
  uint32_t MXCSR;
  std::array<ExecutionBackend::XmmValue, 16> Xmm;
};

State seeded(uint64_t Salt) {
  State S{uint16_t(Control), uint16_t(Status),
          uint8_t(Tags),     {},
          uint32_t(MXCSR),   {}};
  for (unsigned N = 0; N < 8; ++N)
    S.Registers[N] = {Seed ^ (Salt + N), Exponent + N};
  for (unsigned N = 0; N < 16; ++N)
    S.Xmm[N] = {Seed + Salt * 31 + N, ~Seed - N};
  return S;
}

// The 32-bit pointer layout of FXSAVE with no x87 instruction executed: a
// zero opcode and zero instruction and data pointers and selectors, ST(i) in
// slot i with TOP zero, and bytes 416-511 left as they were.
Image encoded(const State &S, uint32_t Mask, const Image &Before) {
  using namespace llvm::support::endian;
  Image Bytes = Before;
  std::fill(Bytes.begin(), Bytes.begin() + Written, 0);
  write16le(&Bytes[0], S.Control);
  write16le(&Bytes[2], S.Status);
  Bytes[4] = S.Tags;
  write32le(&Bytes[24], S.MXCSR);
  write32le(&Bytes[28], Mask);
  for (unsigned N = 0; N < 8; ++N) {
    write64le(&Bytes[32 + 16 * N], S.Registers[N][0]);
    write16le(&Bytes[40 + 16 * N], uint16_t(S.Registers[N][1]));
  }
  for (unsigned N = 0; N < 16; ++N) {
    write64le(&Bytes[160 + 16 * N], S.Xmm[N][0]);
    write64le(&Bytes[168 + 16 * N], S.Xmm[N][1]);
  }
  return Bytes;
}

class X64UserState : public testing::TestWithParam<Parameter> {
protected:
  std::unique_ptr<ExecutionBackend> CPU;

  void create(ExecutionContract Contract) {
    CPU.reset();
    auto Created = createExecutionBackend(GetParam().Backend, Contract, Limit);
    if (!Created) {
      auto E = Created.takeError();
      const bool Unavailable = E.isA<BackendUnavailableError>();
      const auto Reason = llvm::toString(std::move(E));
      if (Unavailable)
        GTEST_SKIP() << Reason;
      FAIL() << Reason;
    }
    CPU = std::move(Created->CPU);
    llvm::cantFail(
        CPU->map(Code, Page, Read | Write | Execute | UserAccessible));
    llvm::cantFail(CPU->map(Data, Page, Read | Write | UserAccessible));
    fill();
  }
  void SetUp() override { create(ExecutionContract::CheckedUserX64); }

  void fill() {
    llvm::cantFail(CPU->write(Data, std::vector<uint8_t>(Page, Fill)));
  }
  // RAM as it is, which a CPU that faulted or refused still reports.
  Image area(uint64_t Address) {
    Image Bytes;
    llvm::cantFail(CPU->snapshotBacking(Address, Bytes));
    return Bytes;
  }
  void load(const State &S) {
    llvm::cantFail(CPU->writeRegister(CPURegister::X64FPCW, {S.Control, 0}));
    llvm::cantFail(CPU->writeRegister(CPURegister::X64FPSW, {S.Status, 0}));
    llvm::cantFail(CPU->writeRegister(CPURegister::X64FPTag, {S.Tags, 0}));
    for (unsigned N = 0; N < 8; ++N)
      llvm::cantFail(CPU->writeRegister(
          CPURegister(unsigned(CPURegister::X64FP0) + N), S.Registers[N]));
    llvm::cantFail(CPU->setReg(X64Register::MXCSR, S.MXCSR));
    for (unsigned N = 0; N < 16; ++N)
      llvm::cantFail(CPU->setXmm(N, S.Xmm[N]));
  }
  State current() {
    auto Value = [&](CPURegister R) {
      return llvm::cantFail(CPU->readRegister(R));
    };
    State S{uint16_t(Value(CPURegister::X64FPCW)[0]),
            uint16_t(Value(CPURegister::X64FPSW)[0]),
            uint8_t(Value(CPURegister::X64FPTag)[0]),
            {},
            uint32_t(llvm::cantFail(CPU->reg(X64Register::MXCSR))),
            {}};
    for (unsigned N = 0; N < 8; ++N)
      S.Registers[N] = Value(CPURegister(unsigned(CPURegister::X64FP0) + N));
    for (unsigned N = 0; N < 16; ++N)
      S.Xmm[N] = llvm::cantFail(CPU->xmm(N));
    return S;
  }
  uint32_t savedMask() {
    const auto Supported =
        llvm::cantFail(CPU->supportedControlBits(CPURegister::X64MXCSR))[0];
    if (GetParam().Backend == ExecutionBackendKind::Unicorn)
      return uint32_t(Supported);

    // Check the host mask independently. The checked backend publishes
    // only the controls the guest can restore, even when the host has more.
    const auto Raw = daz_test::hostFXSaveMask();
    constexpr auto Controls =
        daz_test::BaselineMXCSRMask | daz_test::DenormalsAreZero;
    EXPECT_EQ(Supported, Raw ? Raw & Controls : daz_test::BaselineMXCSRMask);
    return uint32_t(Supported);
  }
  // Runs Bytes with RDI at Address and stops before the trailing NOP.
  ExecutionExit run(llvm::ArrayRef<uint8_t> Bytes, uint64_t Address) {
    llvm::cantFail(CPU->write(Code, Bytes));
    llvm::cantFail(CPU->setReg(X64Register::DI, Address));
    llvm::cantFail(CPU->setReg(X64Register::PC, Code));
    BackendHooks H;
    H.Instruction = [&, End = Code + Bytes.size() - 1](uint64_t PC, uint32_t) {
      if (PC == End)
        CPU->stop();
    };
    llvm::cantFail(CPU->installHooks(H));
    auto Exit = CPU->runUntilExit(Code, Timeout);
    if (!Exit) {
      ADD_FAILURE() << llvm::toString(Exit.takeError());
      return {ExecutionExitKind::BackendFailure};
    }
    return std::move(*Exit);
  }
};

bool operator==(const State &A, const State &B) {
  return A.Control == B.Control && A.Status == B.Status && A.Tags == B.Tags &&
         A.Registers == B.Registers && A.MXCSR == B.MXCSR && A.Xmm == B.Xmm;
}

// Reproduce a native save that advertises more control bits than the checked
// processor accepts, independently of the CPU running this test.
class WideMaskMachine final : public X64Machine {
public:
  explicit WideMaskMachine(MemoryProjection &Memory) : Memory(Memory) {}
  uint32_t mxcsrMask() const override {
    return x64::fp::ArchitecturalMXCSRMask;
  }
  llvm::Error step(X64MachineState &S, uint64_t, MachineRunControl) override {
    const auto Address = S.reg(X64Register::DI) + x64::fp::MXCSRMaskOffset;
    const auto &P = Memory.mappings().at(Address & ~(Page - 1));
    llvm::support::endian::write32le(
        Memory.physicalPointer(P.Physical + Address % Page), HostMXCSRMask);
    S.reg(X64Register::PC) += sizeof(Save) - 1;
    return llvm::Error::success();
  }

private:
  MemoryProjection &Memory;
};

TEST(X64UserSave, ObserversAndRAMSeeTheGuestMaskAcrossPages) {
  auto Memory = llvm::cantFail(MemoryProjection::create(Limit));
  auto Machine = std::make_unique<WideMaskMachine>(*Memory);
  auto CPU = llvm::cantFail(CheckedX64Backend::create(
      std::move(Memory), std::move(Machine), /*UserMode=*/true));
  llvm::cantFail(CPU->map(Code, Page, Read | Write | Execute | UserAccessible));
  llvm::cantFail(CPU->map(Data, 2 * Page, Read | Write | UserAccessible));
  llvm::cantFail(CPU->write(Code, Save));
  // The mask lands in the second page. Observe the full word containing it.
  const uint64_t Address = Data + Page - x64::VectorBytes;
  const auto Mask =
      llvm::cantFail(CPU->supportedControlBits(CPURegister::X64MXCSR))[0];
  Image Before;
  Before.fill(Fill);
  llvm::cantFail(CPU->write(Address, Before));
  llvm::cantFail(CPU->setReg(X64Register::DI, Address));
  for (bool Cancel : {true, false}) {
    BackendHooks Hooks;
    Hooks.Instruction = [&](uint64_t PC, uint32_t) {
      if (PC == Code + sizeof(Save) - 1)
        CPU->stop();
    };
    unsigned Seen = 0;
    Hooks.Write = [&](uint64_t A, uint32_t Size, uint64_t Value) {
      if (A != Address + x64::fp::MXCSROffset)
        return;
      ++Seen;
      EXPECT_EQ(Size, x64::WordBytes);
      EXPECT_EQ(Value >> 32, Mask);
      if (Cancel)
        CPU->stop();
    };
    llvm::cantFail(CPU->installHooks(Hooks));
    const auto Exit = llvm::cantFail(CPU->runUntilExit(Code, Timeout));
    ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
    EXPECT_EQ(Seen, 1u);
    Image After;
    llvm::cantFail(CPU->snapshotBacking(Address, After));
    Image Expected = Before;
    if (!Cancel)
      llvm::support::endian::write32le(&Expected[x64::fp::MXCSRMaskOffset],
                                       Mask);
    EXPECT_EQ(After, Expected);
  }
}

TEST_P(X64UserState, SaveStoresTheLegacyAreaAndKeepsItsTail) {
  const State S = seeded(0);
  load(S);
  const Image Before = area(Data);
  const auto Exit = run(Save, Data);
  ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
  EXPECT_EQ(area(Data), encoded(S, savedMask(), Before));
  EXPECT_EQ(current(), S);
}

TEST_P(X64UserState, RestoreLoadsTheAreaThatSaveReproduces) {
  load(seeded(0));
  State S = seeded(7);
  S.Control = 0x037f;
  S.Status = 0;
  S.Tags = 0x0f;
  S.MXCSR = 0x7f80;
  const Image Loaded = encoded(S, savedMask(), area(Data));
  llvm::cantFail(CPU->write(Data, Loaded));
  auto Exit = run(Restore, Data);
  ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
  EXPECT_EQ(current(), S);
  const Image Before = area(Data + Area);
  Exit = run(Save, Data + Area);
  ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
  EXPECT_EQ(area(Data + Area), encoded(S, savedMask(), Before));
}

TEST_P(X64UserState, MisalignedAreaRaisesGeneralProtectionBeforeEffects) {
  load(seeded(0));
  const Image Before = area(Data);
  const auto Exit = run(SaveOffset, Data);
  ASSERT_TRUE(Exit.Fault) << Exit.Diagnostic;
  EXPECT_EQ(Exit.Fault->Kind, BackendFaultKind::Interrupt);
  EXPECT_EQ(Exit.Fault->Interrupt, 13u);
  EXPECT_EQ(area(Data), Before);
}

TEST_P(X64UserState, AreaCrossingIntoAnUnmappedPageFaultsBeforeEffects) {
  load(seeded(0));
  const uint64_t Address = Data + Page - Area / 2;
  std::vector<uint8_t> Before(Area / 2);
  llvm::cantFail(CPU->snapshotBacking(Address, Before));
  const auto Exit = run(Save, Address);
  ASSERT_TRUE(Exit.Fault) << Exit.Diagnostic;
  std::vector<uint8_t> After(Area / 2);
  llvm::cantFail(CPU->snapshotBacking(Address, After));
  EXPECT_EQ(After, Before);
}

TEST_P(X64UserState, RestoreRefusesStateTheContractCannotCarry) {
  using namespace llvm::support::endian;
  const State S = seeded(3);
  const auto Base = encoded(S, savedMask(), area(Data));
  struct Case {
    unsigned Offset, Width;
    uint64_t Value;
    bool GeneralProtection;
  };
  // A nonzero opcode, instruction pointer or data selector; an unmasked
  // SIMD exception, which only a transport with precise SIMD exception
  // delivery admits, as for LDMXCSR; and a reserved MXCSR bit, which FXRSTOR
  // faults on.
  for (const Case C :
       {Case{6, 2, 0x1d9, false}, Case{8, 4, 0x1000, false},
        Case{20, 2, 0x2b, false}, Case{24, 4, UnmaskedMXCSR, false},
        Case{24, 4, ReservedMXCSR, true}}) {
    SCOPED_TRACE(C.Offset);
    create(ExecutionContract::CheckedUserX64);
    if (HasFatalFailure() || IsSkipped())
      return;
    load(seeded(0));
    auto Bytes = Base;
    if (C.Width == 2)
      write16le(&Bytes[C.Offset], uint16_t(C.Value));
    else
      write32le(&Bytes[C.Offset], uint32_t(C.Value));
    llvm::cantFail(CPU->write(Data, Bytes));
    const auto Exit = run(Restore, Data);
    if (C.Value == UnmaskedMXCSR && CPU->supportsSIMDExceptions()) {
      EXPECT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
      EXPECT_EQ(llvm::cantFail(CPU->reg(X64Register::MXCSR)), UnmaskedMXCSR);
      continue;
    }
    if (C.GeneralProtection) {
      ASSERT_TRUE(Exit.Fault) << Exit.Diagnostic;
      EXPECT_EQ(Exit.Fault->Interrupt, 13u);
    } else {
      EXPECT_EQ(Exit.Kind, ExecutionExitKind::UnsupportedOperation)
          << Exit.Diagnostic;
    }
    EXPECT_EQ(current(), seeded(0));
  }
}

TEST_P(X64UserState, OtherFormsAndContractsStayRefused) {
  for (const auto Bytes : {llvm::ArrayRef<uint8_t>(RepeatedSave),
                           llvm::ArrayRef<uint8_t>(SizedSave),
                           llvm::ArrayRef<uint8_t>(WideSave)}) {
    SCOPED_TRACE(unsigned(Bytes[0]));
    create(ExecutionContract::CheckedUserX64);
    if (HasFatalFailure() || IsSkipped())
      return;
    const Image Before = area(Data);
    const auto Exit = run(Bytes, Data);
    EXPECT_EQ(Exit.Kind, ExecutionExitKind::UnsupportedOperation)
        << Exit.Diagnostic;
    EXPECT_EQ(area(Data), Before);
  }
  // The supervisor checked contract does not admit the transfer.
  create(ExecutionContract::CheckedX64);
  if (HasFatalFailure() || IsSkipped())
    return;
  const auto Exit = run(Save, Data);
  EXPECT_EQ(Exit.Kind, ExecutionExitKind::UnsupportedOperation)
      << Exit.Diagnostic;
}

INSTANTIATE_TEST_SUITE_P(Backends, X64UserState, testing::ValuesIn(Parameters),
                         [](const auto &Info) { return Info.param.Name; });
} // namespace
} // namespace neverd::emulation
