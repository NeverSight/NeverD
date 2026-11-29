//===- X86ModeCETSystemTests.inc - CET system register transfers
//-----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Compare fast privilege changes and guest RDMSR/WRMSR with an x64 KVM CPU.
//===----------------------------------------------------------------------===//

#if defined(__linux__) && defined(__x86_64__)
void X86ModeCETEventTest::systemTransfers(bool Original, bool Sysret) {
  mapCET(true);
  Options.Legacy.FastSystem = X86LegacyFastSystemProfile::IntelSEP;
  Controls.EFER |= 1;
  auto &V = Machine.Core.Core;
  auto &R = V.Core.Core.Core.Core;
  constexpr uint64_t Entry = 0x2000, Target = 0x1100, KernelSP = 0x1e000;
  Machine.Core.SysenterCS = 0x18;
  Machine.Core.SysenterESP = KernelSP;
  Machine.Core.SysenterEIP = Entry;
  V.Core.STAR = uint64_t{0x20} << 48;
  R.GPR[1] = Sysret ? Target : 0x18000;
  R.GPR[2] = Target;
  R.GPR[11] = 0x202;
  Program.clear();
  add(Entry + 4, Mode::Long64, {0x48, 0x0f, uint8_t(Sysret ? 7 : 0x35)});
  if (Sysret) {
    if (!hasCrossTargetClang())
      GTEST_SKIP() << "No test Clang";
    ASSERT_NO_FATAL_FAILURE(
        compileLong(false, "-O2", NEVERD_TEST_CLANG, false, Entry + 4, true));
  }
  auto Exit = Program.back();
  Program.clear();
  add(R.PC, Mode::Long64, {0x0f, 0x34});
  add(Entry, Mode::Long64, {0xf3, 0x0f, 0x1e, 0xfa});
  Program.push_back(Exit);
  add(Target, Mode::Long64, {0x90});
  X86SgxFeatures F;
  F.ShadowStack = F.IndirectBranchTracking = true;
  auto Bank = llvm::cantFail(X86SgxMemory::create({}, {}, F));
  llvm::cantFail(Bank->bindCET(
      {5, UserTop},
      {.SupervisorCET = 5, .PrivilegeSSP = {KernelToken, 0, 0, KernelTop}}));
  Memory = llvm::cantFail(
      X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(Bank)));
  X64PagedNativeCPU Native;
  if (Original) {
    ASSERT_NO_FATAL_FAILURE(startOriginalCET(Native));
    if (testing::Test::IsSkipped())
      return;
    for (auto [Index, Value] :
         {std::pair<unsigned, uint64_t>{0x174, Machine.Core.SysenterCS},
          {0x175, KernelSP},
          {0x176, Entry},
          {0xc0000081, V.Core.STAR}}) {
      MSR M;
      M.Entry.index = Index;
      M.Entry.data = Value;
      ASSERT_EQ(ioctl(Native.CPU, KVM_SET_MSRS, &M), 1) << Index;
    }
    kvm_regs Inputs{};
    ASSERT_EQ(ioctl(Native.CPU, KVM_GET_REGS, &Inputs), 0);
    Inputs.rcx = R.GPR[1];
    Inputs.rdx = R.GPR[2];
    Inputs.r11 = R.GPR[11];
    ASSERT_EQ(ioctl(Native.CPU, KVM_SET_REGS, &Inputs), 0);
  }
  X86ModeExecution Execution(*Memory, Options);
  for (uint64_t Next : {Entry, Entry + 4, Target}) {
    SCOPED_TRACE(testing::Message() << "sysret=" << Sysret << " next=" << Next);
    uint64_t Budget = 1;
    auto Step = Execution.run(Machine, Program, Budget);
    ASSERT_TRUE(bool(Step)) << llvm::toString(Step.takeError());
    ASSERT_EQ(Step->Completions, 1u) << Step->OwnerError;
    ASSERT_EQ(R.PC, Next);
    const auto &System = Memory->sgxMemory()->systemCET();
    EXPECT_EQ(System.PrivilegeSSP[3], UserTop);
    EXPECT_EQ(System.SupervisorCET,
              Next == Entry ? (5 | X86SgxCETState::Tracker) : 5);
    EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, Next == Target ? UserTop : 0);
    if (Original) {
      kvm_regs Sample{};
      ASSERT_NO_FATAL_FAILURE(stopOriginal(Native, Next, Sample));
      ASSERT_NO_FATAL_FAILURE(checkNativeSSP(Native));
      EXPECT_EQ(Sample.rsp, R.GPR[4]);
      for (auto [Index, Value] :
           {std::pair<unsigned, uint64_t>{0x6a2, System.SupervisorCET},
            {0x6a7, System.PrivilegeSSP[3]}}) {
        MSR M;
        M.Entry.index = Index;
        ASSERT_EQ(ioctl(Native.CPU, KVM_GET_MSRS, &M), 1);
        EXPECT_EQ(M.Entry.data, Value);
      }
    }
  }
}

void X86ModeCETEventTest::cetMSRs(bool Original) {
  mapCET(false);
  // Operating systems program CET MSRs before enabling CR4.CET.
  Controls.CR4 &= ~(uint64_t{1} << 23);
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  const std::pair<unsigned, uint64_t> Values[] = {{0x6a0, 3},
                                                  {0x6a2, 4},
                                                  {0x6a4, KernelToken},
                                                  {0x6a5, KernelTop + 4},
                                                  {0x6a6, KernelTop + 12},
                                                  {0x6a7, UserTop},
                                                  {0x6a8, Table + 1}};
  uint64_t PC = R.PC;
  for (size_t I = 0; I < std::size(Values); ++I) {
    PC = add(PC, Mode::Long64, {0x0f, 0x30});
    PC = add(PC, Mode::Long64, {0x0f, 0x32});
  }
  const auto FaultPC = PC;
  add(PC, Mode::Long64, {0x0f, 0x30});
  X86SgxFeatures F;
  F.ShadowStack = F.IndirectBranchTracking = true;
  auto Bank = llvm::cantFail(X86SgxMemory::create({}, {}, F));
  llvm::cantFail(Bank->bindCET({0, KernelTop}));
  Memory = llvm::cantFail(
      X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(Bank)));
  X64PagedNativeCPU Native;
  if (Original) {
    ASSERT_NO_FATAL_FAILURE(startOriginalCET(Native));
    if (testing::Test::IsSkipped())
      return;
  }
  auto Inputs = [&](unsigned Index, uint64_t Word) {
    R.GPR[0] = uint32_t(Word);
    R.GPR[1] = Index;
    R.GPR[2] = Word >> 32;
    if (Original) {
      kvm_regs I{};
      ASSERT_EQ(ioctl(Native.CPU, KVM_GET_REGS, &I), 0);
      I.rax = R.GPR[0];
      I.rcx = Index;
      I.rdx = R.GPR[2];
      ASSERT_EQ(ioctl(Native.CPU, KVM_SET_REGS, &I), 0);
    }
  };
  X86ModeExecution Run(*Memory, Options);
  for (auto [Index, Word] : Values) {
    SCOPED_TRACE(Index);
    for (bool Write : {true, false}) {
      ASSERT_NO_FATAL_FAILURE(Inputs(Index, Write ? Word : UINT64_MAX));
      uint64_t Budget = 1;
      const auto Next = R.PC + 2;
      auto Step = Run.run(Machine, Program, Budget);
      ASSERT_TRUE(bool(Step)) << llvm::toString(Step.takeError());
      ASSERT_EQ(Step->Completions, 1u) << Step->OwnerError;
      ASSERT_EQ(R.PC, Next);
      if (!Write)
        EXPECT_EQ((R.GPR[2] << 32) | R.GPR[0], Word);
      if (Original) {
        kvm_regs Sample{};
        ASSERT_NO_FATAL_FAILURE(stopOriginal(Native, Next, Sample));
        EXPECT_EQ(Sample.rax, R.GPR[0]);
        EXPECT_EQ(Sample.rdx, R.GPR[2]);
      }
    }
  }
  ASSERT_NO_FATAL_FAILURE(Inputs(0x6a0, 0x40)); // reserved control bit
  uint64_t Budget = 1;
  auto Fault = Run.run(Machine, Program, Budget);
  ASSERT_TRUE(bool(Fault)) << llvm::toString(Fault.takeError());
  ASSERT_EQ(Fault->DeliveredVector, 13) << Fault->OwnerError;
  EXPECT_EQ(Memory->sgxMemory()->cet()->UserCET, 3u);
  const auto Image = bytes(*Memory);
  EXPECT_EQ(word(Image, R.GPR[4], 8), 0u);
  EXPECT_EQ(word(Image, R.GPR[4] + 8, 8), FaultPC);
  if (Original) {
    kvm_regs Sample{};
    ASSERT_NO_FATAL_FAILURE(stopOriginal(Native, R.PC, Sample));
    ASSERT_EQ(Sample.rsp, R.GPR[4]);
    EXPECT_EQ(
        std::memcmp(Image.data() + Sample.rsp, Native.RAM + Sample.rsp, 16), 0);
  }
}

TEST_F(X86ModeCETEventTest, FastSystemTransfersAndMsrsUseLiveShadowRegisters) {
  ASSERT_NO_FATAL_FAILURE(systemTransfers(false, false));
  ASSERT_NO_FATAL_FAILURE(systemTransfers(false, true));
  ASSERT_NO_FATAL_FAILURE(cetMSRs(false));
}

TEST_F(X86ModeCETEventTest, OriginalFastSystemTransfersAndMsrsMatchKvm) {
  for (bool Sysret : {false, true}) {
    ASSERT_NO_FATAL_FAILURE(systemTransfers(true, Sysret));
    if (testing::Test::IsSkipped())
      return;
  }
  ASSERT_NO_FATAL_FAILURE(cetMSRs(true));
  if (!testing::Test::IsSkipped())
    RecordProperty("cet_system_steps", 21);
}
#endif
