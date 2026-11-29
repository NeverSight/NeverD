//===- X86ModeInterruptRouterKvmTests.inc - Interrupt fabric comparisons --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Compare both vCPU interrupt banks, device level service and EOI with KVM.
//===----------------------------------------------------------------------===//

#if defined(__linux__) && defined(__x86_64__)
TEST_F(X86ModeInterruptTest, OriginalPeerIpiAndDeviceInterruptsMatchKvm) {
  namespace le = llvm::support::endian;
  constexpr uint8_t IPI = 0x61, MSI = 0x71, Line = 0x72, Pin = 18;
  start(Mode::Long64);
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  R.RFlags &= ~uint64_t{0x200};
  add(0x1000, Mode::Long64, {0x0f, 0x30, 0xe6, 0xe1}); // WRMSR ICR, OUT
  add(0x1800, Mode::Long64, {0xe6, 0xef});
  add(0x4000 + 16 * Line, Mode::Long64, {0xe6, 0xe2, 0x0f, 0x30, 0xe6, 0xe3});

  X64PagedNativeCPU Native;
  ASSERT_NO_FATAL_FAILURE(Native.initialize(0));
  if (testing::Test::IsSkipped())
    return;
  auto *CPUID = reinterpret_cast<kvm_cpuid2 *>(Native.CPUIDStorage.data());
  if (!std::any_of(CPUID->entries, CPUID->entries + CPUID->nent,
                   [](const auto &E) {
                     return E.function == 1 && (E.ecx & (1u << 21));
                   }) ||
      ioctl(Native.KVM, KVM_CHECK_EXTENSION, KVM_CAP_SIGNAL_MSI) <= 0)
    GTEST_SKIP() << "KVM does not expose x2APIC and MSI";

  const int Peer = ioctl(Native.VM, KVM_CREATE_VCPU, 1);
  ASSERT_GE(Peer, 0);
  llvm::scope_exit ClosePeer([&] { close(Peer); });
  ASSERT_EQ(ioctl(Peer, KVM_SET_CPUID2, CPUID), 0);
  auto *PeerRun = static_cast<kvm_run *>(mmap(
      nullptr, Native.RunSize, PROT_READ | PROT_WRITE, MAP_SHARED, Peer, 0));
  ASSERT_NE(PeerRun, MAP_FAILED);
  llvm::scope_exit Unmap([&] { munmap(PeerRun, Native.RunSize); });

  Native.Initial.apic_base |= 1u << 10;
  ASSERT_NO_FATAL_FAILURE(initializeOriginal(Native));
  kvm_sregs S{};
  ASSERT_EQ(ioctl(Native.CPU, KVM_GET_SREGS, &S), 0);
  S.apic_base &= ~(uint64_t{1} << 8); // The second processor is an AP.
  ASSERT_EQ(ioctl(Peer, KVM_SET_SREGS, &S), 0);
  for (int CPU : {Native.CPU, Peer}) {
    kvm_lapic_state L{};
    ASSERT_EQ(ioctl(CPU, KVM_GET_LAPIC, &L), 0);
    le::write32le(L.regs + 0xf0, 0x1ff);
    ASSERT_EQ(ioctl(CPU, KVM_SET_LAPIC, &L), 0);
  }
  kvm_mp_state Running{KVM_MP_STATE_RUNNABLE};
  ASSERT_EQ(ioctl(Peer, KVM_SET_MP_STATE, &Running), 0);
  kvm_regs Regs{};
  ASSERT_EQ(ioctl(Native.CPU, KVM_GET_REGS, &Regs), 0);
  Regs.rax = IPI;
  Regs.rcx = X86InterruptRouter::ICRMsr;
  Regs.rdx = 1;
  ASSERT_EQ(ioctl(Native.CPU, KVM_SET_REGS, &Regs), 0);
  Regs.rip = 0x1800;
  Regs.rsp = 0x1e000;
  Regs.rflags = 0x202;
  Regs.rax = Regs.rdx = 0;
  Regs.rcx = X86InterruptRouter::EOIMsr;
  ASSERT_EQ(ioctl(Peer, KVM_SET_REGS, &Regs), 0);

  X86InterruptRouter Router;
  for (unsigned ID : {0u, 1u})
    llvm::cantFail(
        Router.addProcessor(ID, {*X86LocalApicFixed::fromState({}, 0)}));
  auto PortExit = [](int CPU, const kvm_run &Run, uint16_t Port) {
    ASSERT_EQ(ioctl(CPU, KVM_RUN, 0), 0) << errno;
    ASSERT_EQ(Run.exit_reason, unsigned(KVM_EXIT_IO));
    EXPECT_EQ(Run.io.direction, KVM_EXIT_IO_OUT);
    EXPECT_EQ(Run.io.port, Port);
  };
  auto CompareBanks = [&] {
    for (unsigned ID : {0u, 1u}) {
      kvm_lapic_state L{};
      ASSERT_EQ(ioctl(ID ? Peer : Native.CPU, KVM_GET_LAPIC, &L), 0);
      const auto &Bank = llvm::cantFail(Router.inputs(ID)).APIC.state();
      for (uint8_t Vector : {IPI, MSI, Line}) {
        SCOPED_TRACE(ID);
        SCOPED_TRACE(unsigned(Vector));
        const unsigned Word = Vector / 32, Mask = 1u << (Vector % 32);
        auto Bits = [&](unsigned Base) {
          return le::read32le(L.regs + Base + Word * 16) & Mask;
        };
        EXPECT_EQ(Bits(0x200), Bank.IRR[Word] & Mask);
        EXPECT_EQ(Bits(0x100), Bank.ISR[Word] & Mask);
        EXPECT_EQ(Bits(0x180), Bank.TMR[Word] & Mask);
      }
    }
  };

  ASSERT_NO_FATAL_FAILURE(PortExit(Native.CPU, *Native.Run, 0xe1));
  llvm::cantFail(Router.writeICR(0, (uint64_t{1} << 32) | IPI));
  ASSERT_NO_FATAL_FAILURE(CompareBanks());
  kvm_msi Message{};
  Message.address_lo = 0xfee00000;
  Message.data = MSI;
  ASSERT_GT(ioctl(Native.VM, KVM_SIGNAL_MSI, &Message), 0);
  llvm::cantFail(Router.writeMSI(Message.address_lo, Message.data));
  ASSERT_NO_FATAL_FAILURE(CompareBanks());

  kvm_irqchip Chip{};
  Chip.chip_id = KVM_IRQCHIP_IOAPIC;
  ASSERT_EQ(ioctl(Native.VM, KVM_GET_IRQCHIP, &Chip), 0);
  Chip.chip.ioapic.redirtbl[Pin].bits = (uint64_t{1} << 56) | (1u << 15) | Line;
  ASSERT_EQ(ioctl(Native.VM, KVM_SET_IRQCHIP, &Chip), 0);
  llvm::cantFail(Router.bindPin(Pin, 1, Line, true, false));
  kvm_irq_level Source{};
  Source.irq = Pin;
  Source.level = 1;
  ASSERT_EQ(ioctl(Native.VM, KVM_IRQ_LINE, &Source), 0);
  llvm::cantFail(Router.setPinAsserted(Pin, true));
  ASSERT_NO_FATAL_FAILURE(CompareBanks());
  ASSERT_EQ(ioctl(Native.VM, KVM_GET_IRQCHIP, &Chip), 0);
  ASSERT_NE(Chip.chip.ioapic.redirtbl[Pin].bits & (1u << 14), 0u);

  ASSERT_NO_FATAL_FAILURE(PortExit(Peer, *PeerRun, 0xe2));
  ASSERT_TRUE(llvm::cantFail(Router.inputs(1)).APIC.acceptFixedInterrupt(Line));
  ASSERT_NO_FATAL_FAILURE(CompareBanks());
  Source.level = 0;
  ASSERT_EQ(ioctl(Native.VM, KVM_IRQ_LINE, &Source), 0);
  llvm::cantFail(Router.setPinAsserted(Pin, false));
  ASSERT_NO_FATAL_FAILURE(PortExit(Peer, *PeerRun, 0xe3));
  ASSERT_TRUE(llvm::cantFail(Router.endOfInterrupt(1)));
  ASSERT_NO_FATAL_FAILURE(CompareBanks());
  ASSERT_EQ(ioctl(Native.VM, KVM_GET_IRQCHIP, &Chip), 0);
  EXPECT_EQ(Chip.chip.ioapic.redirtbl[Pin].bits & (1u << 14), 0u);
  RecordProperty("peer_device_stages", 5);
}
#endif
