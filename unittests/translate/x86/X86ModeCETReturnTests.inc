//===- X86ModeCETReturnTests.inc - x64 far return shadow state ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Same-CPL RETF preserves the current token. An outer return releases it.
//===----------------------------------------------------------------------===//

#if defined(__linux__) && defined(__x86_64__)
void X86ModeCETEventTest::farReturn(bool Outer, bool Original, bool BadShadow) {
  SCOPED_TRACE(testing::Message() << "outer=" << Outer << " bad=" << BadShadow);
  mapCET(false);
  auto &State = Machine.Core.Core;
  auto &R = State.Core.Core.Core.Core;
  constexpr uint64_t Target = 0x1100;
  const uint16_t CS = Outer ? 0x33 : State.Core.CS.Selector;
  const uint64_t OldSSP = Outer ? KernelToken : KernelToken - 24;
  put(0x8030, 0x00affb000000ffffULL);
  put(0x8038, 0x00cff3000000ffffULL);
  put(R.GPR[4], Target);
  put(R.GPR[4] + 8, CS);
  if (Outer) {
    put(R.GPR[4] + 16, 0x1c000);
    put(R.GPR[4] + 24, 0x3b);
  } else {
    put(OldSSP, KernelTop);
    put(OldSSP + 8, Target + BadShadow);
    put(OldSSP + 16, CS);
  }
  put(KernelToken, KernelToken | 1);
  add(R.PC, Mode::Long64, {0x48, 0xcb});
  add(Target, Mode::Long64, {0x90});
  X86SgxFeatures F;
  F.ShadowStack = true;
  auto Bank = llvm::cantFail(X86SgxMemory::create({}, {}, F));
  llvm::cantFail(Bank->bindCET(
      {1, OldSSP},
      {.SupervisorCET = 1, .PrivilegeSSP = {KernelToken, 0, 0, UserTop}}));
  Memory = llvm::cantFail(
      X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(Bank)));
  X64PagedNativeCPU Native;
  if (Original) {
    ASSERT_NO_FATAL_FAILURE(startOriginalCET(Native));
    if (testing::Test::IsSkipped())
      return;
  }
  auto Result = returnX64PagedFar(State, *Memory, 8, 0,
                                  X64PagedAlignmentPriority::AfterPaging,
                                  X64PagedFarReturnProfile::SelectorFirst);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  if (BadShadow) {
    ASSERT_TRUE(Result->Exception);
    EXPECT_EQ(Result->Exception->Vector, 21);
    EXPECT_EQ(Result->Exception->ErrorCode, 2u);
    EXPECT_EQ(R.PC, 0x1000u);
    EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, OldSSP);
    EXPECT_EQ(word(bytes(*Memory), KernelToken, 8), KernelToken | 1);
    return;
  }
  ASSERT_TRUE(Result->Completed);
  ASSERT_EQ(R.PC, Target);
  EXPECT_EQ(State.Core.CS.Selector, CS);
  EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, Outer ? UserTop : KernelTop);
  EXPECT_EQ(word(bytes(*Memory), KernelToken, 8),
            KernelToken | uint64_t(!Outer));
  if (Original) {
    kvm_regs Sample{};
    ASSERT_NO_FATAL_FAILURE(stopOriginal(Native, Target, Sample));
    EXPECT_EQ(Sample.rsp, R.GPR[4]);
    ASSERT_NO_FATAL_FAILURE(checkNativeSSP(Native));
    EXPECT_EQ(llvm::support::endian::read64le(Native.RAM + KernelToken),
              word(bytes(*Memory), KernelToken, 8));
  }
}

TEST_F(X86ModeCETEventTest, FarReturnsCheckFramesAndReleaseOnlyOuterTokens) {
  ASSERT_NO_FATAL_FAILURE(farReturn(false, false));
  ASSERT_NO_FATAL_FAILURE(farReturn(true, false));
  ASSERT_NO_FATAL_FAILURE(farReturn(false, false, true));
}

TEST_F(X86ModeCETEventTest, OriginalFarReturnsMatchKvmShadowTokens) {
  for (bool Outer : {false, true}) {
    ASSERT_NO_FATAL_FAILURE(farReturn(Outer, true));
    if (testing::Test::IsSkipped())
      return;
  }
  RecordProperty("cet_far_returns", 2);
}
#endif
