//===- X86ModeInterruptRouterTests.inc - IPIs and device delivery ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise interprocessor and device events through independent CPU banks.
//===----------------------------------------------------------------------===//

TEST_F(X86ModeInterruptTest, GuestWritesX2ApicAndPeerAcceptsAtBoundary) {
  start(Mode::Long64);
  add(0x1000, Mode::Long64, {0x0f, 0x30});
  add(0x1002, Mode::Long64, {0x0f, 0x32});
  bindMemory();
  X86ModeExecution Execution(*Memory, Options);
  X86InterruptRouter Router;
  for (uint32_t ID : {1u, 0x12345u})
    llvm::cantFail(
        Router.addProcessor(ID, {*X86LocalApicFixed::fromState({}, 0)}));
  auto Peer = Machine;
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  R.GPR[0] = 0x40;
  R.GPR[1] = X86InterruptRouter::ICRMsr;
  R.GPR[2] = 0x12345;
  uint64_t Budget = 1;
  auto Send =
      llvm::cantFail(Execution.run(Machine, Program, Budget, {Router, 1}));
  ASSERT_EQ(Send.Completions, 1u) << Send.OwnerError;
  EXPECT_EQ(R.PC, 0x1002u);
  auto &Receiver = llvm::cantFail(Router.inputs(0x12345)).APIC;
  EXPECT_EQ(Receiver.nextFixedInterrupt(), 0x40u);
  EXPECT_FALSE(llvm::cantFail(Router.inputs(1)).APIC.nextFixedInterrupt());
  R.GPR[0] = R.GPR[2] = UINT64_MAX;
  Budget = 1;
  ASSERT_EQ(llvm::cantFail(Execution.run(Machine, Program, Budget, {Router, 1}))
                .Completions,
            1u);
  EXPECT_EQ(R.GPR[0], 0x40u);
  EXPECT_EQ(R.GPR[2], 0x12345u);
  auto &PeerRegs = Peer.Core.Core.Core.Core.Core.Core;
  PeerRegs.RFlags &= ~uint64_t{0x200};
  auto Deferred =
      llvm::cantFail(Execution.run(Peer, {}, Budget, {Router, 0x12345}));
  EXPECT_TRUE(Deferred.BudgetExhausted);
  EXPECT_EQ(Receiver.nextFixedInterrupt(), 0x40u);
  PeerRegs.RFlags |= 0x200;
  auto Taken =
      llvm::cantFail(Execution.run(Peer, {}, Budget, {Router, 0x12345}));
  ASSERT_TRUE(Taken.EventAccepted) << Taken.OwnerError;
  EXPECT_EQ(Taken.DeliveredVector, 0x40);
  EXPECT_FALSE(Receiver.nextFixedInterrupt());
  EXPECT_EQ(Receiver.state().ISR[2], 1u);
}

TEST(X86InterruptRouterTest,
     LogicalMulticastAndIpiShorthandsUseIndependentBanks) {
  X86InterruptRouter Router;
  for (uint32_t ID : {1u, 16u, 17u, 18u})
    llvm::cantFail(
        Router.addProcessor(ID, {*X86LocalApicFixed::fromState({}, 0)}));
  llvm::cantFail(Router.writeICR(1, (uint64_t{0x10005} << 32) | 0xc00));
  for (uint32_t ID : {1u, 16u, 17u, 18u})
    EXPECT_EQ(llvm::cantFail(Router.inputs(ID)).NMIPending,
              ID == 16 || ID == 18);
  llvm::cantFail(Router.writeICR(1, 0xc0200)); // all excluding self, SMI
  EXPECT_FALSE(llvm::cantFail(Router.inputs(1)).SMIPending);
  EXPECT_TRUE(llvm::cantFail(Router.inputs(17)).SMIPending);
  llvm::cantFail(Router.writeICR(1, (uint64_t{17} << 32) | 0x641));
  auto &Peer = llvm::cantFail(Router.inputs(17));
  EXPECT_EQ(Peer.StartupVector, 0x41);
  llvm::cantFail(Router.writeICR(1, (uint64_t{17} << 32) | 0xc500));
  EXPECT_TRUE(Peer.INITPending);
  EXPECT_FALSE(Peer.StartupVector);
  llvm::cantFail(Router.writeICR(1, 0x80052)); // all including self, fixed
  EXPECT_TRUE(
      llvm::cantFail(Router.writeMSR(1, X86InterruptRouter::SelfIPIMsr, 0x70)));
  EXPECT_EQ(llvm::cantFail(Router.inputs(1)).APIC.nextFixedInterrupt(), 0x70);
  EXPECT_EQ(Peer.APIC.nextFixedInterrupt(), 0x52);
  EXPECT_EQ(llvm::cantFail(Router.readICR(1)), 0x80052u);
  auto Invalid = Router.writeICR(1, 0x80000 | 0x740);
  EXPECT_TRUE(bool(Invalid));
  llvm::consumeError(std::move(Invalid));
  EXPECT_EQ(llvm::cantFail(Router.readICR(1)), 0x80052u);
}

TEST(X86InterruptRouterTest, DeviceEdgesLevelsMaskAndDirectedEOI) {
  for (bool Suppress : {false, true}) {
    X86InterruptRouter Router;
    X86LocalApicFixedState Local;
    Local.EOIBroadcastSuppressed = Suppress;
    llvm::cantFail(
        Router.addProcessor(7, {*X86LocalApicFixed::fromState(Local, 0)}));
    auto &APIC = llvm::cantFail(Router.inputs(7)).APIC;
    llvm::cantFail(Router.bindPin(1, 7, 0x40, true, true));
    llvm::cantFail(Router.setPinAsserted(1, true));
    EXPECT_FALSE(APIC.nextFixedInterrupt());
    llvm::cantFail(Router.setPinMasked(1, false));
    ASSERT_TRUE(APIC.acceptFixedInterrupt(0x40));
    EXPECT_FALSE(
        llvm::cantFail(Router.writeMSR(7, X86InterruptRouter::EOIMsr, 1)));
    ASSERT_TRUE(
        llvm::cantFail(Router.writeMSR(7, X86InterruptRouter::EOIMsr, 0)));
    if (Suppress) {
      EXPECT_FALSE(APIC.nextFixedInterrupt());
      Router.ioApicEOI(0x40);
    }
    ASSERT_TRUE(APIC.acceptFixedInterrupt(0x40));
    llvm::cantFail(Router.setPinAsserted(1, false));
    (void)llvm::cantFail(Router.endOfInterrupt(7));
    Router.ioApicEOI(0x40);
    EXPECT_FALSE(APIC.nextFixedInterrupt());
    llvm::cantFail(Router.bindPin(2, 7, 0x60, false, false));
    llvm::cantFail(Router.setPinAsserted(2, true));
    ASSERT_TRUE(APIC.acceptFixedInterrupt(0x60));
    (void)llvm::cantFail(Router.endOfInterrupt(7));
    llvm::cantFail(Router.setPinAsserted(2, true));
    EXPECT_FALSE(APIC.nextFixedInterrupt());
    llvm::cantFail(Router.setPinAsserted(2, false));
    llvm::cantFail(Router.setPinAsserted(2, true));
    llvm::cantFail(Router.writeMSI(0xfee07000, 0x4070));
    ASSERT_TRUE(APIC.acceptFixedInterrupt(0x70));
    (void)llvm::cantFail(Router.endOfInterrupt(7));
    EXPECT_EQ(APIC.nextFixedInterrupt(), 0x60);
  }
}
