//===- X86ModeCETSupervisorTests.inc - x64 supervisor shadow data
//----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Follow busy-token ownership and supervisor writes to a user shadow page.
//===----------------------------------------------------------------------===//

#if defined(__linux__) && defined(__x86_64__)
void X86ModeCETEventTest::supervisorTokenSequence(bool Original) {
  mapCET(false);
  auto &Regs = Machine.Core.Core.Core.Core.Core.Core;
  constexpr uint64_t Value = 0x11223344aabbccddULL;
  Regs.GPR[0] = Value;
  Regs.GPR[6] = KernelToken;
  Regs.GPR[7] = UserTop;
  Regs.RFlags |= 0x8d5;
  uint64_t PC = Regs.PC;
  PC = add(PC, Mode::Long64, {0xf3, 0x0f, 1, 0xe8}); // SETSSBSY
  PC = add(PC, Mode::Long64,
           {0x66, 0x48, 0x0f, 0x38, 0xf5, 7}); // WRUSSQ [RDI], RAX
  PC = add(PC, Mode::Long64,
           {0x66, 0x0f, 0x38, 0xf5, 0x47, 4});          // WRUSSD [RDI+4], EAX
  PC = add(PC, Mode::Long64, {0xf3, 0x0f, 0xae, 0x36}); // CLRSSBSY [RSI]
  PC = add(PC, Mode::Long64, {0xf3, 0x0f, 0xae, 0x36}); // invalid token
  PC = add(PC, Mode::Long64, {0x66, 0x48, 0x0f, 0x38, 0xf5, 7});
  add(PC, Mode::Long64, {0x90});
  X86SgxFeatures F;
  F.ShadowStack = true;
  std::shared_ptr<X86SgxMemory> Bank =
      llvm::cantFail(X86SgxMemory::create({}, {}, F));
  X86SystemCETState System{.SupervisorCET = 1,
                           .PrivilegeSSP = {KernelToken, 0, 0, 0}};
  llvm::cantFail(Bank->bindCET({0, KernelTop}, System));
  Memory = llvm::cantFail(
      X86PagedMemory::createWithSgx(RAM, Features, Controls, Bank));
  X64PagedNativeCPU Native;
  if (Original) {
    ASSERT_NO_FATAL_FAILURE(startOriginalCET(Native));
    if (testing::Test::IsSkipped())
      return;
    kvm_regs Initial{};
    ASSERT_EQ(ioctl(Native.CPU, KVM_GET_REGS, &Initial), 0);
    Initial.rax = Regs.GPR[0];
    Initial.rsi = Regs.GPR[6];
    Initial.rdi = Regs.GPR[7];
    ASSERT_EQ(ioctl(Native.CPU, KVM_SET_REGS, &Initial), 0);
  }
  const uint64_t Narrow = (Value << 32) | uint32_t(Value);
  struct Observation {
    uint64_t SSP, Token, UserBytes, Flags;
  };
  const Observation Expected[]{{KernelToken, KernelToken | 1, 0, 0x8d5},
                               {KernelToken, KernelToken | 1, Value, 0x8d5},
                               {KernelToken, KernelToken | 1, Narrow, 0x8d5},
                               {0, KernelToken, Narrow, 0},
                               {0, KernelToken, Narrow, 1},
                               {0, KernelToken, Value, 1}};
  X86ModeExecution Execution(*Memory, Options);
  for (size_t I = 0; I < std::size(Expected); ++I) {
    SCOPED_TRACE(I);
    if (I + 1 == std::size(Expected)) {
      // CPL0 WRUSS requires CR4.CET even when U_CET and S_CET both equal zero.
      System.SupervisorCET = 0;
      llvm::cantFail(Bank->bindCET(*Bank->cet(), System));
      if (Original) {
        MSR M;
        M.Entry.index = 0x6a2;
        ASSERT_EQ(ioctl(Native.CPU, KVM_SET_MSRS, &M), 1);
      }
    }
    uint64_t Budget = 1;
    auto Step = Execution.run(Machine, Program, Budget);
    ASSERT_TRUE(bool(Step)) << llvm::toString(Step.takeError());
    ASSERT_EQ(Step->Completions, 1u) << Step->OwnerError;
    ASSERT_EQ(Regs.PC, Program[I + 1].Address);
    const auto Image = bytes(*Memory);
    EXPECT_EQ(Bank->cet()->SSP, Expected[I].SSP);
    EXPECT_EQ(word(Image, KernelToken, 8), Expected[I].Token);
    EXPECT_EQ(word(Image, UserTop, 8), Expected[I].UserBytes);
    EXPECT_EQ(Regs.RFlags & 0x8d5, Expected[I].Flags);
    if (Original) {
      kvm_regs Sample{};
      ASSERT_NO_FATAL_FAILURE(stopOriginal(Native, Regs.PC, Sample));
      ASSERT_NO_FATAL_FAILURE(checkNativeSSP(Native));
      EXPECT_EQ(Sample.rflags & 0x8d5, Regs.RFlags & 0x8d5);
      for (auto A : {KernelToken, UserTop})
        EXPECT_EQ(std::memcmp(Image.data() + A, Native.RAM + A, 8), 0) << A;
    }
  }
}

TEST_F(X86ModeCETEventTest,
       SupervisorBusyTokensAndUserWritesUseTheirOwnControls) {
  ASSERT_NO_FATAL_FAILURE(supervisorTokenSequence(false));
}

TEST_F(X86ModeCETEventTest, OriginalSupervisorBusyTokensAndUserWritesMatchKvm) {
  ASSERT_NO_FATAL_FAILURE(supervisorTokenSequence(true));
  if (!testing::Test::IsSkipped())
    RecordProperty("supervisor_shadow_instructions", 6);
}
#endif
