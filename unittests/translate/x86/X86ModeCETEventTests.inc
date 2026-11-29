//===- X86ModeCETEventTests.inc - x64 IDT and IRET with CET ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Compare interrupt shadow frames, privilege SSPs, busy tokens and IRETQ.
//===----------------------------------------------------------------------===//

#if defined(__linux__) && defined(__x86_64__)
class X86ModeCETEventTest : public X86ModeSgxThreadTest {
protected:
  static constexpr uint64_t Handler = 0x1003, KernelToken = 0x15ff8,
                            UserTop = 0x16fe0, KernelTop = 0x17fe0,
                            InterruptToken = 0x18ff8, Table = 0xd000;

  void mapCET(bool FromUser) {
    if (FromUser)
      startThread();
    else
      start(Mode::Long64);
    Features.CETShadowStack = Features.CETIndirectBranch = true;
    Controls.CR4 |= 1u << 23;
    Options.Legacy.ControlRegisters->OtherCR4Features |= 1u << 23;
    put(0x10000, 0x11007);
    put(0x11000, 0x12007);
    put(0x12000, 0x13007);
    for (unsigned I = 0; I != 64; ++I)
      put(0x13000 + I * 8, (I << 12) | 7);
    for (auto A : {KernelToken, UserTop, KernelTop, InterruptToken})
      put(0x13000 + (A >> 12) * 8,
          (A & ~uint64_t{4095}) | (A == UserTop ? 0x65 : 0x61));
    put(Table + 8, InterruptToken);
    put(0xa000 + 36, 0x1e000);
    put(KernelToken, KernelToken);
    put(InterruptToken, InterruptToken);
  }

  struct MSR {
    uint32_t Count = 1, Padding = 0;
    kvm_msr_entry Entry{};
  };
  static kvm_one_reg liveSSP(uint64_t &Value) {
    // Linux KVM x86 register type 3, index 0 is the live guest SSP.
    return {KVM_REG_X86 | KVM_REG_SIZE_U64 | (uint64_t{3} << 32),
            reinterpret_cast<uintptr_t>(&Value)};
  }
  void checkNativeSSP(X64PagedNativeCPU &Native) {
    uint64_t Actual = 0;
    auto Live = liveSSP(Actual);
    ASSERT_EQ(ioctl(Native.CPU, KVM_GET_ONE_REG, &Live), 0) << errno;
    EXPECT_EQ(Actual, Memory->sgxMemory()->cet()->SSP);
  }
  void startOriginalCET(X64PagedNativeCPU &Native) {
    ASSERT_NO_FATAL_FAILURE(Native.initialize());
    if (testing::Test::IsSkipped())
      return;
    const auto *CPUID =
        reinterpret_cast<kvm_cpuid2 *>(Native.CPUIDStorage.data());
    const bool RequireIBT = (Memory->sgxMemory()->cet()->UserCET |
                             Memory->sgxMemory()->systemCET().SupervisorCET) &
                            X86SgxCETState::IBT;
    if (!std::any_of(CPUID->entries, CPUID->entries + CPUID->nent,
                     [RequireIBT](const auto &E) {
                       return E.function == 7 && !E.index &&
                              (E.ecx & (1u << 7)) &&
                              (!RequireIBT || (E.edx & (1u << 20)));
                     }))
      GTEST_SKIP() << "KVM CET shadow stack and IBT unavailable";
    ASSERT_NO_FATAL_FAILURE(initializeOriginal(Native));
    const auto &Bank = *Memory->sgxMemory()->cet();
    const auto &System = Memory->sgxMemory()->systemCET();
    uint64_t SSP = Bank.SSP;
    auto Live = liveSSP(SSP);
    ASSERT_EQ(ioctl(Native.CPU, KVM_SET_ONE_REG, &Live), 0) << errno;
    for (auto [Index, Value] :
         {std::pair<unsigned, uint64_t>{0x6a0, Bank.UserCET},
          {0x6a2, System.SupervisorCET},
          {0x6a4, System.PrivilegeSSP[0]},
          {0x6a7, System.PrivilegeSSP[3]},
          {0x6a8, System.InterruptSSPTable}}) {
      MSR M;
      M.Entry.index = Index;
      M.Entry.data = Value;
      ASSERT_EQ(ioctl(Native.CPU, KVM_SET_MSRS, &M), 1) << Index;
    }
  }
  void stopOriginal(X64PagedNativeCPU &Native, uint64_t PC, kvm_regs &Regs) {
    kvm_guest_debug Break{};
    Break.control = KVM_GUESTDBG_ENABLE | KVM_GUESTDBG_USE_HW_BP;
    Break.arch.debugreg[0] = PC;
    Break.arch.debugreg[7] = 0x401;
    ASSERT_EQ(ioctl(Native.CPU, KVM_SET_GUEST_DEBUG, &Break), 0);
    ASSERT_EQ(ioctl(Native.CPU, KVM_RUN, 0), 0) << errno;
    ASSERT_EQ(Native.Run->exit_reason, unsigned(KVM_EXIT_DEBUG)) << PC;
    ASSERT_EQ(ioctl(Native.CPU, KVM_GET_REGS, &Regs), 0);
    ASSERT_EQ(Regs.rip, PC);
  }
  void supervisorTokenSequence(bool Original);
  void systemTransfers(bool Original, bool Sysret);
  void cetMSRs(bool Original);
  void farReturn(bool Outer, bool Original, bool BadShadow = false);

  enum class Path { Model, KVM, HighC, LLVM, Repair, BadReturn };
  void roundTrip(bool FromUser, bool IST, Path Run, const char *Opt = "-O2",
                 const char *Compiler = NEVERD_TEST_CLANG) {
    const bool Compiled = Run == Path::HighC || Run == Path::LLVM;
    SCOPED_TRACE(testing::Message() << "user=" << FromUser << " IST=" << IST);
    namespace le = llvm::support::endian;
    mapCET(FromUser);
    put(0x9000 + 64 * 16, Handler | (uint64_t{24} << 16) |
                              (uint64_t(IST) << 32) | (uint64_t{0xee} << 40));
    Program.clear();
    add(0x1000, Mode::Long64, {0xcd, 0x40});
    add(0x1002, Mode::Long64, {0x90});
    add(Handler, Mode::Long64, {0xf3, 0x0f, 0x1e, 0xfa});
    add(Handler + 4, Mode::Long64, {0x48, 0xcf});
    Options.Long.IretAccessOrder = X64PagedIretAccessOrder::FlagsFirst;
    if (Compiled)
      ASSERT_NO_FATAL_FAILURE(
          compileLong(Run == Path::LLVM, Opt, Compiler, false, 0x1000));
    X86SgxFeatures F;
    F.ShadowStack = F.IndirectBranchTracking = true;
    auto EPC = llvm::cantFail(X86SgxMemory::create({}, {}, F));
    const uint64_t OldSSP = FromUser ? UserTop : KernelTop;
    X86SystemCETState System{.SupervisorCET = 5,
                             .PrivilegeSSP = {KernelToken, 0, 0, UserTop - 128},
                             .InterruptSSPTable = Table};
    llvm::cantFail(EPC->bindCET({5, OldSSP}, System));
    const uint64_t Top = IST        ? InterruptToken
                         : FromUser ? KernelToken
                                    : KernelTop;
    const auto Perm = RAM.Memory.front().Permissions;
    if (Run == Path::Repair) {
      auto Image = RAM.Memory.front().Bytes;
      RAM.Memory.front().Bytes.resize(Top);
      RAM.Memory.push_back(
          {Top + 8, Perm, 0, {Image.begin() + Top + 8, Image.end()}});
    }
    Memory = llvm::cantFail(
        X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));

    X64PagedNativeCPU Native;
    if (Run == Path::KVM) {
      ASSERT_NO_FATAL_FAILURE(startOriginalCET(Native));
      if (testing::Test::IsSkipped())
        return;
    }
    auto Compare = [&](uint64_t PC) {
      if (Run != Path::KVM)
        return;
      kvm_regs Regs{};
      ASSERT_NO_FATAL_FAILURE(stopOriginal(Native, PC, Regs));
      const auto &R = Machine.Core.Core.Core.Core.Core.Core;
      ASSERT_EQ(Regs.rip, R.PC);
      EXPECT_EQ(Regs.rsp, R.GPR[4]);
      ASSERT_NO_FATAL_FAILURE(checkNativeSSP(Native));
      for (auto [Index, Value] :
           {std::pair<unsigned, uint64_t>{0x6a0,
                                          Memory->sgxMemory()->cet()->UserCET},
            {0x6a2, Memory->sgxMemory()->systemCET().SupervisorCET},
            {0x6a7, Memory->sgxMemory()->systemCET().PrivilegeSSP[3]}}) {
        MSR M;
        M.Entry.index = Index;
        ASSERT_EQ(ioctl(Native.CPU, KVM_GET_MSRS, &M), 1);
        EXPECT_EQ(M.Entry.data, Value) << Index;
      }
      auto Image = bytes(*Memory);
      for (auto At : {KernelToken, InterruptToken, KernelTop})
        EXPECT_EQ(std::memcmp(Image.data() + At - 24, Native.RAM + At - 24, 32),
                  0)
            << At;
    };
    auto &V = Machine.Core.Core;
    const uint16_t OldCS = V.Core.CS.Selector;
    X64ContinuationEventV1 E{};
    E.SavedPC = 0x1002;
    E.Vector = 0x40;
    E.Kind = X86EventKind::Software;
    uint64_t Budget = 1;
    if (Compiled) {
      auto Enter = llvm::cantFail(
          X86ModeExecution(*Memory, Options).run(Machine, Program, Budget));
      ASSERT_EQ(Enter.DeliveredVector, 0x40) << Enter.OwnerError;
    } else {
      auto Enter = llvm::cantFail(deliverX64PagedEvent(V, *Memory, E, 0xffff));
      if (Run == Path::Repair) {
        ASSERT_EQ(Enter.Status, X64PagedEventStatus::BackingFault);
        ASSERT_TRUE(Enter.Continuation);
        EXPECT_TRUE(Enter.InputAccepted);
        ASSERT_EQ(Memory->sgxMemory()->systemCET(), System);
        ASSERT_EQ(Memory->sgxMemory()->cet()->SSP, OldSSP);
        auto Pending = *Enter.Continuation;
        llvm::cantFail(Memory->sgxMemory()->bindCET({5, OldSSP - 8}, System));
        auto Changed = resumeX64PagedEvent(V, *Memory, Pending, 0xffff);
        ASSERT_FALSE(bool(Changed));
        llvm::consumeError(Changed.takeError());
        llvm::cantFail(Memory->sgxMemory()->bindCET({5, OldSSP}, System));
        // Corrupt the completed IDT read before repairing the token backing.
        // Resuming must use the captured gate and leave its frame writes alone.
        ASSERT_EQ(Memory->physicalMemory()
                      .storeScalar(0x9400, GuestScalarWidth::I64, 0)
                      .Status,
                  GuestMemoryAccessStatus::Completed);
        GuestState Fixed = RAM;
        Fixed.Memory = Memory->physicalMemory().snapshotMemoryRegions();
        std::vector<uint8_t> TokenBytes(8);
        le::write64le(TokenBytes.data(), Top);
        Fixed.Memory.push_back({Top, Perm, 0, std::move(TokenBytes)});
        auto Repaired = X86PagedMemory::createWithSgx(
            Fixed, Features, Memory->controls(), Memory->sgxBank());
        ASSERT_TRUE(bool(Repaired)) << llvm::toString(Repaired.takeError());
        Memory = std::move(*Repaired);
        auto Resumed = resumeX64PagedEvent(V, *Memory, Pending, 0xffff);
        ASSERT_TRUE(bool(Resumed)) << llvm::toString(Resumed.takeError());
        Enter = std::move(*Resumed);
      }
      ASSERT_EQ(Enter.DeliveredVector, 0x40);
    }
    EXPECT_EQ(Memory->sgxMemory()->systemCET().SupervisorCET,
              5 | X86SgxCETState::Tracker);
    ASSERT_EQ(Memory->sgxMemory()->cet()->SSP, FromUser ? Top : Top - 24);
    const auto Image = bytes(*Memory);
    if (IST || FromUser)
      EXPECT_EQ(le::read64le(Image.data() + Top), Top | 1);
    if (!FromUser) {
      EXPECT_EQ(le::read64le(Image.data() + Top - 8), OldCS);
      EXPECT_EQ(le::read64le(Image.data() + Top - 16), E.SavedPC);
      EXPECT_EQ(le::read64le(Image.data() + Top - 24), OldSSP);
    } else
      EXPECT_EQ(Memory->sgxMemory()->systemCET().PrivilegeSSP[3], OldSSP);
    ASSERT_NO_FATAL_FAILURE(Compare(Handler));
    X86ModeExecution Execution(*Memory, Options);
    if (Compiled) {
      const auto &End = Program[2];
      X64PagedExecution Paged(*Memory, Options.Long);
      auto Step =
          Paged.execute(V, End.Address, End.Bytes, End.Body, End.Validate,
                        Options.MXCSRMask, Options.PagingAddressBits);
      ASSERT_TRUE(bool(Step)) << llvm::toString(Step.takeError());
      ASSERT_TRUE(Step->InstructionCompleted);
    } else {
      Budget = 1;
      auto End = llvm::cantFail(Execution.run(Machine, Program, Budget));
      ASSERT_EQ(End.Completions, 1u) << End.OwnerError;
    }
    EXPECT_EQ(Memory->sgxMemory()->systemCET().SupervisorCET, 5u);
    ASSERT_NO_FATAL_FAILURE(Compare(Handler + 4));
    if (Compiled) {
      Budget = 1;
      auto Back = llvm::cantFail(Execution.run(Machine, Program, Budget));
      ASSERT_EQ(Back.Completions, 1u) << Back.OwnerError;
    } else {
      if (Run == Path::BadReturn) {
        const auto SSP = Memory->sgxMemory()->cet()->SSP;
        auto &Physical = Memory->physicalMemory();
        ASSERT_EQ(
            Physical.storeScalar(SSP + 8, GuestScalarWidth::I64, 0x1003).Status,
            GuestMemoryAccessStatus::Completed);
        auto Fail = llvm::cantFail(returnX64PagedInterrupt(
            V, *Memory, 8, X64PagedAlignmentPriority::AfterPaging,
            X64PagedIretAccessOrder::FlagsFirst));
        ASSERT_TRUE(Fail.Exception);
        EXPECT_EQ(Fail.Exception->Vector, 21);
        EXPECT_EQ(Fail.Exception->ErrorCode, 2u);
        EXPECT_EQ(V.Core.Core.Core.Core.PC, Handler + 4);
        EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, SSP);
        EXPECT_EQ(word(bytes(*Memory), Top, 8), Top | 1);
        ASSERT_EQ(
            Physical.storeScalar(SSP + 8, GuestScalarWidth::I64, E.SavedPC)
                .Status,
            GuestMemoryAccessStatus::Completed);
      }
      auto Back = llvm::cantFail(returnX64PagedInterrupt(
          V, *Memory, 8, X64PagedAlignmentPriority::AfterPaging,
          X64PagedIretAccessOrder::FlagsFirst));
      ASSERT_TRUE(Back.Completed);
    }
    EXPECT_EQ(V.Core.CS.Selector, OldCS);
    EXPECT_EQ(V.Core.Core.Core.Core.PC, E.SavedPC);
    EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, OldSSP);
    if (IST || FromUser)
      EXPECT_EQ(word(bytes(*Memory), Top, 8), Top);
    ASSERT_NO_FATAL_FAILURE(Compare(E.SavedPC));
  }
};

TEST_F(X86ModeCETEventTest, InterruptAndIretTransferPrivilegeAndIstStacks) {
  for (bool User : {false, true})
    for (bool IST : {false, true})
      ASSERT_NO_FATAL_FAILURE(roundTrip(User, IST, Path::Model));
  ASSERT_NO_FATAL_FAILURE(roundTrip(true, true, Path::Repair));
  ASSERT_NO_FATAL_FAILURE(roundTrip(false, true, Path::BadReturn));
}

TEST_F(X86ModeCETEventTest, GeneratedInterruptAndIretUseTheLiveCetBanks) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "No test Clang";
  std::vector<const char *> Compilers{NEVERD_TEST_CLANG};
  if (const char *NeverC = std::getenv("NEVERD_TEST_NEVERC"))
    Compilers.push_back(NeverC);
  for (const auto *Compiler : Compilers)
    for (auto Source : {Path::HighC, Path::LLVM})
      for (const auto *Opt : {"-O0", "-O2"})
        ASSERT_NO_FATAL_FAILURE(roundTrip(true, true, Source, Opt, Compiler));
  RecordProperty("compiled_executions", int(Compilers.size() * 4));
}

TEST_F(X86ModeCETEventTest, OriginalSupervisorCetInterruptAndIretMatchKvm) {
  unsigned Transfers = 0;
  for (bool User : {false, true})
    for (bool IST : {false, true}) {
      ASSERT_NO_FATAL_FAILURE(roundTrip(User, IST, Path::KVM));
      if (testing::Test::IsSkipped())
        return;
      ++Transfers;
    }
  RecordProperty("cet_interrupt_roundtrips", Transfers);
}
#endif
