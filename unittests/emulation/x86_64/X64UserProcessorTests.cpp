//===- X64UserProcessorTests.cpp - Checked user processor instructions ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// CPUID, RDTSC and RDSSP as checked-user-x64-v1 completes them in the shared
// ISA layer: one processor on every backend, named for the vendor whose
// branch decoding the instance measured, whose reported features the checked
// inventory admits, a time stamp counter of retired instructions, and
// shadow-stack reads that are NOPs without CET.
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace neverd::emulation {
namespace {
#define NEVERD_USER_PROCESSOR_VALUE(Name, Value)                               \
  constexpr uint64_t Name = Value;
#define NEVERD_USER_PROCESSOR_BYTES(Name, ...)                                 \
  constexpr uint8_t Name[] = {__VA_ARGS__};
#include "X64UserProcessorCases.def"
#undef NEVERD_USER_PROCESSOR_BYTES
#undef NEVERD_USER_PROCESSOR_VALUE

constexpr uint32_t Leaves[] = {
#define NEVERD_USER_PROCESSOR_LEAF(Leaf) Leaf,
#include "X64UserProcessorCases.def"
#undef NEVERD_USER_PROCESSOR_LEAF
};

struct Answer {
  uint32_t EAX = 0, EBX = 0, ECX = 0, EDX = 0;
};

// The processor X64UserProcessor.def describes for a branch model, read
// independently of the backend's implementation.
Answer expected(uint32_t Leaf, X64BranchModel Model) {
  Answer A;
  bool Known = false;
#define NEVERD_X64_USER_LEAF(Number, Value)                                    \
  if (Leaf == Number) {                                                        \
    A.EAX = Value;                                                             \
    Known = true;                                                              \
  }
#include "arch/x86_64/X64UserProcessor.def"
#undef NEVERD_X64_USER_LEAF
  if (!Known)
    return {};
  if (Leaf == 0) {
#define NEVERD_X64_USER_VENDOR(Name, Text)                                     \
  if (Model == X64BranchModel::Name) {                                         \
    std::memcpy(&A.EBX, &Text[0], 4);                                          \
    std::memcpy(&A.EDX, &Text[4], 4);                                          \
    std::memcpy(&A.ECX, &Text[8], 4);                                          \
  }
#include "arch/x86_64/X64UserProcessor.def"
#undef NEVERD_X64_USER_VENDOR
    return A;
  }
#define NEVERD_X64_USER_BASELINE_FEATURE(Number, Register, Bit, Name)          \
  if (Leaf == Number)                                                          \
    A.Register |= uint32_t(1) << Bit;
#define NEVERD_X64_USER_FEATURE(Number, Register, Bit, Name, ...)              \
  NEVERD_X64_USER_BASELINE_FEATURE(Number, Register, Bit, Name)
#include "arch/x86_64/X64UserProcessor.def"
#undef NEVERD_X64_USER_FEATURE
#undef NEVERD_X64_USER_BASELINE_FEATURE
  return A;
}

// The instruction names a feature row lists, as its macro spells them.
std::vector<llvm::StringRef> names(llvm::StringRef Text) {
  llvm::SmallVector<llvm::StringRef, 8> Parts;
  Text.split(Parts, ',', -1, false);
  std::vector<llvm::StringRef> Names;
  for (auto Part : Parts)
    if (!Part.trim().empty())
      Names.push_back(Part.trim());
  return Names;
}

struct Parameter {
  const char *Name;
  ExecutionBackendKind Backend;
};
void PrintTo(const Parameter &P, std::ostream *OS) { *OS << P.Name; }
constexpr Parameter Parameters[] = {
#define NEVERD_USER_PROCESSOR_BACKEND(Name, Backend)                           \
  {#Name, ExecutionBackendKind::Backend},
#include "X64UserProcessorCases.def"
#undef NEVERD_USER_PROCESSOR_BACKEND
};

class X64UserProcessor : public testing::TestWithParam<Parameter> {
protected:
  std::unique_ptr<ExecutionBackend> CPU;
  unsigned Reads = 0, Writes = 0;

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
    for (unsigned R = unsigned(X64Register::AX);
         R <= unsigned(X64Register::R15); ++R)
      llvm::cantFail(CPU->setReg(X64Register(R), Seed + R));
  }
  void SetUp() override { create(ExecutionContract::CheckedUserX64); }

  std::map<CPURegister, RegisterValue> snapshot() {
    std::map<CPURegister, RegisterValue> Result;
    for (unsigned R = unsigned(CPURegister::X64AX);
         R <= unsigned(CPURegister::X64FP7); ++R)
      if (registerMatches(CPURegister(R), GuestArchitecture::X64))
        Result[CPURegister(R)] =
            llvm::cantFail(CPU->readRegister(CPURegister(R)));
    return Result;
  }
  // Places Bytes at Code and the program counter on them.
  void prepare(llvm::ArrayRef<uint8_t> Bytes) {
    llvm::cantFail(CPU->write(Code, Bytes));
    llvm::cantFail(CPU->setReg(X64Register::PC, Code));
  }
  // Runs from the program counter and stops before the instruction at
  // Code + Stop. A CPU that refused an instruction is not run again.
  ExecutionExit run(uint64_t Stop) {
    BackendHooks H;
    H.Read = [&](uint64_t, uint32_t) { ++Reads; };
    H.Write = [&](uint64_t, uint32_t, uint64_t) { ++Writes; };
    H.Instruction = [&, Stop](uint64_t PC, uint32_t) {
      if (PC == Code + Stop)
        CPU->stop();
    };
    llvm::cantFail(CPU->installHooks(H));
    auto Exit = CPU->runUntilExit(reg(X64Register::PC), Timeout);
    if (!Exit) {
      ADD_FAILURE() << llvm::toString(Exit.takeError());
      return {ExecutionExitKind::BackendFailure};
    }
    return std::move(*Exit);
  }
  ExecutionExit run(llvm::ArrayRef<uint8_t> Bytes, uint64_t Stop) {
    prepare(Bytes);
    return run(Stop);
  }
  uint64_t reg(X64Register R) { return llvm::cantFail(CPU->reg(R)); }
  X64BranchModel model() const {
    return CPU->x64BranchModel().value_or(X64BranchModel::Intel);
  }
};

TEST_P(X64UserProcessor, CPUIDReportsTheCheckedUserProcessor) {
  for (const uint32_t Leaf : Leaves) {
    SCOPED_TRACE(Leaf);
    // Only EAX's low half selects the leaf; ECX selects no subleaf.
    llvm::cantFail(CPU->setReg(X64Register::AX, UpperBits | Leaf));
    llvm::cantFail(CPU->setReg(X64Register::CX, Seed));
    prepare(CPUID);
    auto State = snapshot();
    const auto Exit = run(2);
    ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
    const auto A = expected(Leaf, model());
    State[CPURegister::X64AX][0] = A.EAX;
    State[CPURegister::X64BX][0] = A.EBX;
    State[CPURegister::X64CX][0] = A.ECX;
    State[CPURegister::X64DX][0] = A.EDX;
    State[CPURegister::X64PC][0] += 2;
    EXPECT_EQ(snapshot(), State);
  }
  EXPECT_EQ(Reads, 0u);
  EXPECT_EQ(Writes, 0u);
  // The vendor is the branch model's, and nothing beyond SSE2 is reported.
  llvm::cantFail(CPU->setReg(X64Register::AX, 0));
  ASSERT_EQ(run(CPUID, 2).Kind, ExecutionExitKind::Stopped);
  char Vendor[13] = {};
  const uint32_t Parts[] = {uint32_t(reg(X64Register::BX)),
                            uint32_t(reg(X64Register::DX)),
                            uint32_t(reg(X64Register::CX))};
  std::memcpy(Vendor, Parts, 12);
  EXPECT_STREQ(Vendor, model() == X64BranchModel::AMD ? "AuthenticAMD"
                                                      : "GenuineIntel");
  llvm::cantFail(CPU->setReg(X64Register::AX, 1));
  ASSERT_EQ(run(CPUID, 2).Kind, ExecutionExitKind::Stopped);
  EXPECT_EQ(reg(X64Register::CX) & ~(uint64_t(1) << 13), 0u);
  // The x86-64 baseline a C library checks: FPU, CX8, CMOV, MMX, FXSR, SSE
  // and SSE2.
  for (unsigned Bit : {0u, 8u, 15u, 23u, 24u, 25u, 26u})
    EXPECT_TRUE(reg(X64Register::DX) >> Bit & 1) << Bit;
  llvm::cantFail(CPU->setReg(X64Register::AX, 0));
  ASSERT_EQ(run(RexCPUID, sizeof(RexCPUID) - 1).Kind,
            ExecutionExitKind::Stopped);
  EXPECT_EQ(uint32_t(reg(X64Register::BX)), expected(0, model()).EBX);
}

TEST_P(X64UserProcessor, RDTSCReadsTheInstructionsTheGuestRetired) {
  const auto Exit = run(TimeStamps, sizeof(TimeStamps) - 1);
  ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
  // Two NOPs retired before the first RDTSC; the second follows it, two
  // MOVs and a NOP.
  EXPECT_EQ(reg(X64Register::R8), 2u);
  EXPECT_EQ(reg(X64Register::R9), 0u);
  EXPECT_EQ(reg(X64Register::AX), 6u);
  EXPECT_EQ(reg(X64Register::DX), 0u);
}

TEST_P(X64UserProcessor, RDTSCCountsREPElementsAndServiceInstructions) {
  llvm::cantFail(CPU->map(Data, Page, Read | Write | UserAccessible));
  llvm::cantFail(CPU->setReg(X64Register::CX, Elements));
  llvm::cantFail(CPU->setReg(X64Register::DI, Data));
  auto Exit = run(RepeatedSteps, sizeof(RepeatedSteps) - 1);
  ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
  // The first RDTSC, the MOV and every element precede the second RDTSC.
  EXPECT_EQ(reg(X64Register::R8), 0u);
  EXPECT_EQ(reg(X64Register::AX), 2 + Elements);
  EXPECT_EQ(reg(X64Register::CX), 0u);

  create(ExecutionContract::CheckedUserX64);
  if (HasFatalFailure() || IsSkipped())
    return;
  Exit = run(ServiceStep, sizeof(ServiceStep) - 1);
  ASSERT_EQ(Exit.Kind, ExecutionExitKind::ServiceRequest) << Exit.Diagnostic;
  ASSERT_TRUE(Exit.Service);
  ASSERT_EQ(CPU->takeServiceRequest(), Exit.Service);
  llvm::cantFail(CPU->setReg(X64Register::PC, Exit.Service->NextPC));
  Exit = run(sizeof(ServiceStep) - 1);
  ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
  EXPECT_EQ(reg(X64Register::AX), 1u);
}

TEST_P(X64UserProcessor, ShadowStackReadsAreNopsWithoutCET) {
  prepare(ShadowStack);
  auto State = snapshot();
  const auto Exit = run(sizeof(ShadowStack) - 1);
  ASSERT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
  State[CPURegister::X64PC][0] += sizeof(ShadowStack) - 1;
  EXPECT_EQ(snapshot(), State);
}

TEST_P(X64UserProcessor, PrefixedProcessorInstructionsAreRefused) {
  for (const auto Bytes : {llvm::ArrayRef<uint8_t>(SizedCPUID),
                           llvm::ArrayRef<uint8_t>(RepeatedCPUID),
                           llvm::ArrayRef<uint8_t>(SegmentCPUID)}) {
    SCOPED_TRACE(unsigned(Bytes[0]));
    create(ExecutionContract::CheckedUserX64);
    if (HasFatalFailure() || IsSkipped())
      return;
    prepare(Bytes);
    const auto Before = snapshot();
    const auto Exit = run(Bytes.size() - 1);
    EXPECT_EQ(Exit.Kind, ExecutionExitKind::UnsupportedOperation)
        << Exit.Diagnostic;
    ASSERT_TRUE(Exit.Fault);
    EXPECT_EQ(Exit.Fault->PC, Code);
    EXPECT_EQ(snapshot(), Before);
  }
}

// The baseline reports x87 and MMX without admitting their instructions:
// each still stops before effects.
TEST_P(X64UserProcessor, BaselineInstructionsOutsideTheInventoryStop) {
  for (const auto Bytes :
       {llvm::ArrayRef<uint8_t>(LoadOne), llvm::ArrayRef<uint8_t>(EmptyMMX),
        llvm::ArrayRef<uint8_t>(StoreControl)}) {
    SCOPED_TRACE(unsigned(Bytes[1]));
    create(ExecutionContract::CheckedUserX64);
    if (HasFatalFailure() || IsSkipped())
      return;
    llvm::cantFail(CPU->setReg(X64Register::SP, Code + Page / 2));
    prepare(Bytes);
    const auto Before = snapshot();
    const auto Exit = run(Bytes.size() - 1);
    EXPECT_EQ(Exit.Kind, ExecutionExitKind::UnsupportedOperation)
        << Exit.Diagnostic;
    EXPECT_EQ(snapshot(), Before);
    EXPECT_EQ(Writes, 0u);
  }
}

// A supervisor checked contract, and the driver profile whose sessions
// answer CPUID from declared rows, present no processor of their own.
TEST_P(X64UserProcessor, SupervisorContractsDoNotAnswerCPUID) {
  for (const auto Contract :
       {ExecutionContract::CheckedX64, ExecutionContract::Legacy}) {
    // The portable driver profile runs Unicorn unchecked: its own CPU model
    // answers CPUID there, not the user processor.
    if (GetParam().Backend == ExecutionBackendKind::Unicorn &&
        Contract == ExecutionContract::Legacy)
      continue;
    create(Contract);
    if (HasFatalFailure() || IsSkipped())
      return;
    llvm::cantFail(CPU->setReg(X64Register::AX, 0));
    prepare(CPUID);
    const auto Before = snapshot();
    const auto Exit = run(2);
    EXPECT_EQ(Exit.Kind, ExecutionExitKind::UnsupportedOperation)
        << Exit.Diagnostic;
    EXPECT_EQ(snapshot(), Before);
  }
}

INSTANTIATE_TEST_SUITE_P(Backends, X64UserProcessor,
                         testing::ValuesIn(Parameters),
                         [](const auto &Info) { return Info.param.Name; });

// Every feature the processor reports names instructions the checked user
// contract publishes as admitted.
TEST(X64UserProcessorFeatures, EveryReportedFeatureIsAdmitted) {
  const auto Capabilities = llvm::cantFail(executionCapabilities(
      ExecutionContract::CheckedUserX64, GuestArchitecture::X64));
  const auto Publishes = [](const ExecutionCapabilities &C,
                            llvm::StringRef Name) {
    return std::any_of(
        C.InstructionFamilies.begin(), C.InstructionFamilies.end(),
        [&](const char *Family) { return llvm::StringRef(Family) == Name; });
  };
  const auto Has = [&](llvm::StringRef Name) {
    return Publishes(Capabilities, Name);
  };
  // LM has no instruction names. Keep a string argument even when the
  // traditional MSVC preprocessor drops the omitted variadic argument.
#define NEVERD_X64_USER_FEATURE(Number, Register, Bit, Name, ...)              \
  for (llvm::StringRef Instruction : names("" #__VA_ARGS__))                   \
    EXPECT_TRUE(Has(Instruction)) << #Name << " states " << Instruction.str();
#include "arch/x86_64/X64UserProcessor.def"
#undef NEVERD_X64_USER_FEATURE
  // The baseline reports x87 and MMX without admitting them.
  for (const char *Unadmitted : {"FLD1", "EMMS", "FNSTCW"})
    EXPECT_FALSE(Has(Unadmitted)) << Unadmitted;
#define NEVERD_X64_USER_PROCESSOR_INSTRUCTION(Name, ...)                       \
  EXPECT_TRUE(Has(#Name));
#include "arch/x86_64/X64UserProcessor.def"
#undef NEVERD_X64_USER_PROCESSOR_INSTRUCTION
  // The supervisor contract publishes no user processor.
  const auto Supervisor = llvm::cantFail(executionCapabilities(
      ExecutionContract::CheckedX64, GuestArchitecture::X64));
  EXPECT_FALSE(Publishes(Supervisor, "CPUID"));
}
} // namespace
} // namespace neverd::emulation
