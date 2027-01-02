//===- IntegerABITests.cpp - Compiler-checked scalar call boundaries ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "HvfTestPolicy.h"
#include "gtest/gtest.h"

#include "neverd/emulation/CPU.h"
#include "neverd/emulation/IntegerABI.h"

#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/MemoryBuffer.h"

#include <array>
#include <filesystem>

namespace neverd::emulation {
namespace {
#define NEVERD_ABI_TEST_VALUE(Name, Value) constexpr uint64_t Name = Value;
#define NEVERD_ABI_TEST_TEXT(Name, Text) constexpr char Name[] = Text;
#define NEVERD_ABI_TEST_ARGUMENTS(...)                                         \
  constexpr uint64_t Arguments[] = {__VA_ARGS__};
#include "IntegerABICases.def"
#undef NEVERD_ABI_TEST_ARGUMENTS
#undef NEVERD_ABI_TEST_TEXT
#undef NEVERD_ABI_TEST_VALUE

TEST(IntegerCallLayout, PublishedStackBoundariesAndPayloadStayDisjoint) {
  struct Case {
    IntegerCallingConvention Convention;
    uint64_t Count, Reservation;
  };
  constexpr Case Cases[] = {
#define NEVERD_ABI_TEST_LAYOUT(Name, Count, Reservation)                       \
  {IntegerCallingConvention::Name, Count, Reservation},
#include "IntegerABICases.def"
#undef NEVERD_ABI_TEST_LAYOUT
  };
  for (const auto &C : Cases) {
    auto ABI = llvm::cantFail(IntegerABI::get(C.Convention));
    auto Layout = ABI.layoutCall(Stack, PageSize, C.Count, PayloadSize);
    ASSERT_TRUE(bool(Layout)) << llvm::toString(Layout.takeError());
    EXPECT_EQ(Layout->StackPointer,
              Stack + PageSize - PayloadSize - C.Reservation);
    EXPECT_EQ(Layout->PayloadAddress, Stack + PageSize - PayloadSize);
    EXPECT_LE(Layout->ReturnStackPointer, Layout->PayloadAddress);
    if (C.Count > ABI.info().Arguments.size()) {
      auto Last = llvm::cantFail(
          ABI.argumentLocation(Layout->StackPointer, C.Count - 1));
      EXPECT_LE(Last.Address + ABI.info().WordSize, Layout->PayloadAddress);
    }
  }
}

TEST(IntegerCallLayout, KernelI386RejectsWraparoundAndUsesRegparm3) {
  auto ABI = llvm::cantFail(
      IntegerABI::get(IntegerCallingConvention::LinuxKernelI386));
  constexpr CPURegister Order[] = {CPURegister::X86EAX, CPURegister::X86EDX,
                                   CPURegister::X86ECX};
  EXPECT_EQ(ABI.info().Arguments, llvm::ArrayRef(Order));
  EXPECT_EQ(ABI.info().WordSize, 4u);
  constexpr uint64_t Limit32 = uint64_t{1} << 32;
  auto Last = llvm::cantFail(ABI.argumentLocation(Limit32 - 8, 3));
  EXPECT_EQ(Last.Address, Limit32 - 4);
  EXPECT_EQ(Last.Register, CPURegister::Invalid);
  for (auto SP : {Limit32 - 4, Limit32, Limit32 + 4}) {
    auto Slot = ABI.argumentLocation(SP, 3);
    EXPECT_FALSE(bool(Slot));
    llvm::consumeError(Slot.takeError());
    auto After = ABI.returnStackPointer(SP);
    EXPECT_FALSE(bool(After));
    llvm::consumeError(After.takeError());
  }
  auto Invalid = ABI.layoutCall(Limit32 - PageSize, PageSize, 3);
  EXPECT_FALSE(bool(Invalid));
  llvm::consumeError(Invalid.takeError());
}

TEST(IntegerCallLayout, KernelI386CDeclHasNoRegisterSlotsOrPairPadding) {
  auto ABI = llvm::cantFail(
      IntegerABI::get(IntegerCallingConvention::LinuxKernelI386CDecl));
  EXPECT_TRUE(ABI.info().Arguments.empty());
  for (size_t I = 0; I != 6; ++I) {
    auto Slot = llvm::cantFail(ABI.argumentLocation(Stack, I));
    EXPECT_EQ(Slot.Register, CPURegister::Invalid);
    EXPECT_EQ(Slot.Address, Stack + 4 * (I + 1));
    auto Words = ABI.u64Words(I, 0xFEDCBA9876543210ULL);
    ASSERT_EQ(Words.size(), 2u);
    EXPECT_EQ(Words[0], 0x76543210u);
    EXPECT_EQ(Words[1], 0xFEDCBA98u);
  }
  auto Past = ABI.argumentLocation(UINT32_MAX - 3, 0);
  EXPECT_FALSE(bool(Past));
  llvm::consumeError(Past.takeError());
}

TEST(IntegerCallLayout, KernelI386KeepsBothHalvesTogether) {
  auto ABI = llvm::cantFail(
      IntegerABI::get(IntegerCallingConvention::LinuxKernelI386));
  constexpr uint64_t Wide = 0xFEDCBA9876543210ULL;
  constexpr uint64_t Pair[] = {0x76543210, 0xFEDCBA98};
  constexpr uint64_t Spilled[] = {0, 0x76543210, 0xFEDCBA98};
  for (size_t Used : {0, 1, 2, 3, 4, 5}) {
    auto Words = ABI.u64Words(Used, Wide);
    EXPECT_EQ(llvm::ArrayRef<uint64_t>(Words),
              Used == 2 ? llvm::ArrayRef(Spilled) : llvm::ArrayRef(Pair));
  }
  for (auto Convention :
       {IntegerCallingConvention::Win64, IntegerCallingConvention::SysVAMD64,
        IntegerCallingConvention::LinuxKernelAMD64,
        IntegerCallingConvention::AAPCS64}) {
    auto Other = llvm::cantFail(IntegerABI::get(Convention));
    auto Words = Other.u64Words(Other.info().Arguments.size() - 1, Wide);
    ASSERT_EQ(Words.size(), 1u);
    EXPECT_EQ(Words.front(), Wide);
  }
}

TEST(IntegerCallLayout, KernelI386RejectsWideWordsBeforeChangingMemoryOrCPU) {
  auto B = createExecutionBackend(ExecutionBackendKind::Unicorn,
                                  ExecutionContract::Software, Limit,
                                  GuestArchitecture::X86);
  if (!B) {
    auto E = B.takeError();
    if (E.isA<BackendUnavailableError>())
      GTEST_SKIP() << llvm::toString(std::move(E));
    FAIL() << llvm::toString(std::move(E));
  }
  auto &CPU = *B->CPU;
  auto ABI = llvm::cantFail(
      IntegerABI::get(IntegerCallingConvention::LinuxKernelI386));
  llvm::cantFail(CPU.map(Stack, PageSize, Read | Write | UserAccessible));
  llvm::cantFail(CPU.writeRegister(CPURegister::X86EAX, {11, 0}));
  llvm::cantFail(CPU.writeRegister(CPURegister::X86ESP, {Stack, 0}));
  llvm::cantFail(CPU.writeInteger(Stack + PageSize - 8, Canary, 8));
  const uint64_t Wide = uint64_t{1} << 32;
  llvm::Expected<IntegerCallLayout> Frames[] = {
      ABI.prepareCall(CPU, Stack, PageSize, Wide, {1}),
      ABI.prepareCall(CPU, Stack, PageSize, Code, {Wide}),
      ABI.prepareCall(CPU, Stack, PageSize, Code, {1, 2, 3, Wide})};
  for (auto &Frame : Frames) {
    EXPECT_FALSE(bool(Frame));
    llvm::consumeError(Frame.takeError());
  }
  auto Overflow = CPU.writeRegister(CPURegister::X86EAX, {Wide, 0});
  EXPECT_TRUE(bool(Overflow));
  llvm::consumeError(std::move(Overflow));
  EXPECT_EQ(llvm::cantFail(CPU.readRegister(CPURegister::X86EAX))[0], 11u);
  EXPECT_EQ(llvm::cantFail(CPU.readRegister(CPURegister::X86ESP))[0], Stack);
  EXPECT_EQ(llvm::cantFail(CPU.readInteger(Stack + PageSize - 8, 8)), Canary);
  llvm::cantFail(CPU.writeRegister(CPURegister::X86EDX, {0xFEDCBA98, 0}));
  EXPECT_EQ(llvm::cantFail(ABI.readResult(CPU, false)), 11u);
  EXPECT_EQ(llvm::cantFail(ABI.readResult(CPU, true)), 0xFEDCBA980000000BULL);
  const uint64_t Args[] = {UINT32_MAX, 2, 3, 4};
  auto Frame =
      llvm::cantFail(ABI.prepareCall(CPU, Stack, PageSize, Code, Args));
  EXPECT_EQ(llvm::cantFail(ABI.readReturnAddress(CPU, Frame.StackPointer)),
            Code);
  for (unsigned I = 0; I < std::size(Args); ++I)
    EXPECT_EQ(llvm::cantFail(ABI.readArgument(CPU, Frame.StackPointer, I)),
              Args[I]);
  EXPECT_EQ(llvm::cantFail(ABI.returnStackPointer(Frame.StackPointer)),
            Stack + PageSize - 4);
  EXPECT_FALSE(CPU.fault());
}

TEST(IntegerCallLayout, KernelAMD64AcceptsBothWordAlignedEntryOffsets) {
  auto Kernel = llvm::cantFail(
      IntegerABI::get(IntegerCallingConvention::LinuxKernelAMD64));
  auto User =
      llvm::cantFail(IntegerABI::get(IntegerCallingConvention::SysVAMD64));
  EXPECT_EQ(Kernel.info().Arguments, User.info().Arguments);
  EXPECT_EQ(Kernel.info().RedZoneSize, 0u);
  for (auto SP : {Stack, Stack + 8}) {
    auto Seventh = llvm::cantFail(Kernel.argumentLocation(SP, 6));
    EXPECT_EQ(Seventh.Register, CPURegister::Invalid);
    EXPECT_EQ(Seventh.Address, SP + 8);
  }
  auto Misaligned = Kernel.validateStackPointer(Stack + 4);
  EXPECT_TRUE(bool(Misaligned));
  llvm::consumeError(std::move(Misaligned));
  auto UserEntry = User.validateStackPointer(Stack);
  EXPECT_TRUE(bool(UserEntry));
  llvm::consumeError(std::move(UserEntry));
}

TEST(IntegerCallLayout, RejectsRangeOverflowAndPreservesTheRedZone) {
  constexpr IntegerCallingConvention Conventions[] = {
#define NEVERD_INTEGER_ABI(Name, ...) IntegerCallingConvention::Name,
#include "neverd/emulation/IntegerABI.def"
#undef NEVERD_INTEGER_ABI
  };
  for (auto Convention : Conventions) {
    auto ABI = llvm::cantFail(IntegerABI::get(Convention));
    std::array Results = {
        ABI.layoutCall(UINT64_MAX - PageSize, PageSize + 1, 0),
        ABI.layoutCall(Stack, PageSize - 1, 0),
        ABI.layoutCall(Stack, PageSize, UINT64_MAX),
        ABI.layoutCall(Stack, PageSize, 0, PayloadSize + 1),
        ABI.layoutCall(Stack, PageSize, 0, PageSize * 2)};
    for (auto &Result : Results) {
      EXPECT_FALSE(bool(Result));
      llvm::consumeError(Result.takeError());
    }
    auto Layout =
        llvm::cantFail(ABI.layoutCall(Stack, PageSize, ArgumentCount));
    auto Overflow = ABI.argumentLocation(Layout.StackPointer, UINT64_MAX);
    EXPECT_FALSE(bool(Overflow));
    llvm::consumeError(Overflow.takeError());
  }
  auto ABI =
      llvm::cantFail(IntegerABI::get(IntegerCallingConvention::SysVAMD64));
  auto TooSmall = ABI.layoutCall(Stack, ABI.info().RedZoneSize, 0);
  EXPECT_FALSE(bool(TooSmall));
  llvm::consumeError(TooSmall.takeError());
  auto Invalid = IntegerABI::get(static_cast<IntegerCallingConvention>(-1));
  EXPECT_FALSE(bool(Invalid));
  llvm::consumeError(Invalid.takeError());
}

struct Profile {
  const char *Name;
  ExecutionBackendKind Backend;
  IntegerCallingConvention Convention;
  GuestArchitecture ISA;
  ExecutionContract Contract;
  const char *Fixture;
};
constexpr Profile Profiles[] = {
#define NEVERD_ABI_TEST_PROFILE(Name, Backend, Convention, ISA, Contract)      \
  {#Name,                                                                      \
   ExecutionBackendKind::Backend,                                              \
   IntegerCallingConvention::Convention,                                       \
   GuestArchitecture::ISA,                                                     \
   ExecutionContract::Contract,                                                \
   #Convention ".obj"},
#include "IntegerABICases.def"
#undef NEVERD_ABI_TEST_PROFILE
};
void PrintTo(const Profile &P, std::ostream *OS) { *OS << P.Name; }

class IntegerCalls : public testing::TestWithParam<Profile> {
protected:
  std::unique_ptr<ExecutionBackend> CPU;
  IntegerABI ABI =
      llvm::cantFail(IntegerABI::get(IntegerCallingConvention::Win64));

  void SetUp() override {
    ABI = llvm::cantFail(IntegerABI::get(GetParam().Convention));
    auto B = createExecutionBackend(GetParam().Backend, GetParam().Contract,
                                    Limit, GetParam().ISA);
    if (!B) {
      auto E = B.takeError();
      const bool Unavailable = E.isA<BackendUnavailableError>();
      auto Reason = llvm::toString(std::move(E));
      if (Unavailable && !requireHvf(GetParam().Backend, GetParam().ISA))
        GTEST_SKIP() << Reason;
      FAIL() << Reason;
    }
    CPU = std::move(B->CPU);
    llvm::cantFail(CPU->map(Stack, PageSize, Read | Write | UserAccessible));
    llvm::cantFail(CPU->writeRegister(ABI.info().StackPointer, {Stack, 0}));
  }
  uint64_t reg(CPURegister R) {
    return llvm::cantFail(CPU->readRegister(R))[0];
  }
};

TEST_P(IntegerCalls, ReadsRegisterAndStackArgumentsAndReturnAddress) {
  auto Frame = llvm::cantFail(
      ABI.prepareCall(*CPU, Stack, PageSize, ReturnPC, Arguments, PayloadSize));
  for (size_t I = 0; I < std::size(Arguments); ++I)
    EXPECT_EQ(llvm::cantFail(ABI.readArgument(*CPU, Frame.StackPointer, I)),
              Arguments[I]);
  EXPECT_EQ(llvm::cantFail(ABI.readReturnAddress(*CPU, Frame.StackPointer)),
            ReturnPC);
  EXPECT_EQ(llvm::cantFail(ABI.returnStackPointer(Frame.StackPointer)),
            Frame.ReturnStackPointer);
  EXPECT_EQ(reg(ABI.info().StackPointer), Frame.StackPointer);
}

TEST_P(IntegerCalls, ShortCallClearsOnlyUnusedArgumentRegisters) {
  for (auto R : ABI.info().Arguments)
    llvm::cantFail(CPU->writeRegister(R, {Canary, 0}));
  const auto Preserved = GetParam().ISA == GuestArchitecture::X64
                             ? CPURegister::X64BX
                             : CPURegister::AArch64X18;
  llvm::cantFail(CPU->writeRegister(Preserved, {Canary, 0}));
  llvm::cantFail(
      ABI.prepareCall(*CPU, Stack, PageSize, ReturnPC, {Arguments[0]}));
  EXPECT_EQ(reg(ABI.info().Arguments[0]), Arguments[0]);
  for (auto R : ABI.info().Arguments.drop_front())
    EXPECT_EQ(reg(R), 0u);
  EXPECT_EQ(reg(Preserved), Canary);
}

TEST_P(IntegerCalls, InvalidLayoutAndPermissionsDoNotModifyCPUOrMemory) {
  llvm::cantFail(CPU->writeInteger(Stack + PageSize - sizeof(uint64_t), Canary,
                                   sizeof(uint64_t)));
  llvm::cantFail(CPU->writeRegister(ABI.info().Arguments[0], {Canary, 0}));
  for (uint64_t Payload : {PageSize * 2, PayloadSize + 1}) {
    auto Frame =
        ABI.prepareCall(*CPU, Stack, PageSize, ReturnPC, Arguments, Payload);
    EXPECT_FALSE(bool(Frame));
    llvm::consumeError(Frame.takeError());
  }
  llvm::cantFail(CPU->protect(Stack, PageSize, Read | UserAccessible));
  auto Frame = ABI.prepareCall(*CPU, Stack, PageSize, ReturnPC, Arguments);
  EXPECT_FALSE(bool(Frame));
  llvm::consumeError(Frame.takeError());
  EXPECT_EQ(reg(ABI.info().Arguments[0]), Canary);
  EXPECT_EQ(reg(ABI.info().StackPointer), Stack);
  EXPECT_EQ(llvm::cantFail(CPU->readInteger(Stack + PageSize - sizeof(uint64_t),
                                            sizeof(uint64_t))),
            Canary);
  EXPECT_FALSE(CPU->fault());
  llvm::cantFail(CPU->protect(Stack, PageSize, Read | Write | UserAccessible));
  auto Valid = ABI.prepareCall(*CPU, Stack, PageSize, ReturnPC, Arguments);
  EXPECT_TRUE(bool(Valid)) << llvm::toString(Valid.takeError());
}

TEST_P(IntegerCalls,
       RejectsCrossISAAndMisalignedArgumentAccessWithoutFaulting) {
  auto Other =
      llvm::cantFail(IntegerABI::get(GetParam().ISA == GuestArchitecture::X64
                                         ? IntegerCallingConvention::AAPCS64
                                         : IntegerCallingConvention::Win64));
  auto Frame = Other.prepareCall(*CPU, Stack, PageSize, ReturnPC, Arguments);
  EXPECT_FALSE(bool(Frame));
  llvm::consumeError(Frame.takeError());
  auto Result = ABI.readArgument(*CPU, Stack + 1, 0);
  EXPECT_FALSE(bool(Result));
  llvm::consumeError(Result.takeError());
  EXPECT_EQ(reg(ABI.info().StackPointer), Stack);
  EXPECT_FALSE(CPU->fault());
}

TEST_P(IntegerCalls,
       CompilerFunctionUsesStackArgumentsLocalsAndReturnsBalanced) {
#ifndef NEVERD_ABI_FIXTURE_DIR
  if (requireHvf(GetParam().Backend, GetParam().ISA))
    FAIL() << MissingCompiler;
  GTEST_SKIP() << MissingCompiler;
#else
  auto Buffer = llvm::MemoryBuffer::getFile(
      (std::filesystem::path(NEVERD_ABI_FIXTURE_DIR) / GetParam().Fixture)
          .string());
  ASSERT_TRUE(bool(Buffer)) << Buffer.getError().message();
  auto Object =
      llvm::object::ObjectFile::createObjectFile((*Buffer)->getMemBufferRef());
  ASSERT_TRUE(bool(Object)) << llvm::toString(Object.takeError());
  // The fixture is deliberately one self-contained function. LLVM, rather
  // than a test-local binary parser, provides its symbol and section bytes.
  bool Loaded = false;
  uint64_t Entry = 0;
  llvm::cantFail(CPU->map(Code, PageSize, Read | Write | UserAccessible));
  for (auto Symbol : (*Object)->symbols()) {
    if (llvm::cantFail(Symbol.getName()) != FixtureSymbol)
      continue;
    auto Section = llvm::cantFail(Symbol.getSection());
    ASSERT_NE(Section, (*Object)->section_end());
    ASSERT_TRUE(Section->isText());
    ASSERT_TRUE(Section->relocations().empty());
    auto Bytes = llvm::cantFail(Section->getContents());
    ASSERT_LT(Bytes.size(), ReturnPC - Code);
    llvm::cantFail(CPU->write(
        Code,
        llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(Bytes.data()),
                                Bytes.size())));
    Entry = Code + llvm::cantFail(Symbol.getAddress()) - Section->getAddress();
    Loaded = true;
  }
  ASSERT_TRUE(Loaded);
  llvm::cantFail(CPU->protect(Code, PageSize, Read | Execute | UserAccessible));
  auto Frame = llvm::cantFail(
      ABI.prepareCall(*CPU, Stack, PageSize, ReturnPC, Arguments, PayloadSize));
  llvm::cantFail(
      CPU->writeInteger(Frame.PayloadAddress, Canary, sizeof(uint64_t)));
  bool Returned = false;
  unsigned Count = 0;
  BackendHooks Hooks;
  Hooks.Instruction = [&](uint64_t PC, uint32_t) {
    Returned = PC == ReturnPC;
    if (Returned || ++Count == MaxInstructions)
      CPU->stop();
  };
  llvm::cantFail(CPU->installHooks(std::move(Hooks)));
  auto Exit = llvm::cantFail(CPU->runUntilExit(Entry, Timeout));
  EXPECT_EQ(Exit.Kind, ExecutionExitKind::Stopped) << Exit.Diagnostic;
  ASSERT_TRUE(Returned) << Exit.Diagnostic;
  const auto &A = Arguments;
  const uint64_t Expected =
      (((A[0] ^ A[9]) + A[1] + A[8]) ^ (A[2] * A[7] + A[3] - A[6])) +
      A[4] * A[5];
  EXPECT_EQ(reg(ABI.info().Result), Expected);
  EXPECT_EQ(reg(ABI.info().StackPointer), Frame.ReturnStackPointer);
  EXPECT_EQ(
      llvm::cantFail(CPU->readInteger(Frame.PayloadAddress, sizeof(uint64_t))),
      Canary);
#endif
}

INSTANTIATE_TEST_SUITE_P(Backends, IntegerCalls, testing::ValuesIn(Profiles),
                         [](const testing::TestParamInfo<Profile> &P) {
                           return P.param.Name;
                         });
} // namespace
} // namespace neverd::emulation
