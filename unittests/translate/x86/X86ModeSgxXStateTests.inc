//===- X86ModeSgxXStateTests.inc - x64 enclave XSAVE ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Extended component images, PKRU and extended feature disable on entry.
//===----------------------------------------------------------------------===//

// AEX uses the standard XSAVE64 layout. Observe component 9 on the host
// without changing its protection keys or requiring an enclave device.
static std::optional<std::array<uint8_t, 8>>
nativePKRUXSave(const std::array<uint8_t, 8> &Seed) {
#if defined(__linux__) && defined(__x86_64__)
  unsigned A, B, C, D;
  if (!__get_cpuid(1, &A, &B, &C, &D) || !(C & (1u << 27)) ||
      !__get_cpuid_count(7, 0, &A, &B, &C, &D) || !(C & (1u << 4)))
    return std::nullopt;
  asm volatile("xgetbv" : "=a"(A), "=d"(D) : "c"(0));
  if (!(A & X86SgxMemory::PKRUComponent))
    return std::nullopt;
  __cpuid_count(0xd, 0, A, B, C, D);
  const size_t AreaSize = B;
  __cpuid_count(0xd, 9, A, B, C, D);
  if (A < Seed.size() || B > AreaSize || AreaSize - B < Seed.size())
    return std::nullopt;
  std::vector<uint8_t> Storage(AreaSize + 63);
  size_t Space = Storage.size();
  void *Base = Storage.data();
  auto *Area = static_cast<uint8_t *>(std::align(64, AreaSize, Base, Space));
  std::copy(Seed.begin(), Seed.end(), Area + B);
  asm volatile("xsave64 (%0)"
               :
               : "r"(Area), "a"(uint32_t(X86SgxMemory::PKRUComponent)), "d"(0)
               : "memory");
  std::array<uint8_t, 8> Image;
  std::copy_n(Area + B, Image.size(), Image.begin());
  return Image;
#else
  return std::nullopt;
#endif
}

TEST_F(X86ModeSgxThreadTest, ProtectionKeysUseSelectedStandardStateAndCPInfo) {
  namespace le = llvm::support::endian;
  std::array<uint8_t, 8> Seed{};
  le::write32le(Seed.data() + 4, 0xa5a5a5a5);
  const auto Native = nativePKRUXSave(Seed);
  RecordProperty("native_xsave_pkru", Native.has_value() ? 1 : 0);
  for (bool SaveKeys : {false, true})
    for (bool ReportCP : {false, true}) {
      SCOPED_TRACE(SaveKeys);
      SCOPED_TRACE(ReportCP);
      startThread();
      Features.PKU = true;
      Controls.CR4 |= (1u << 18) | (1u << 22);
      Options.Legacy.ControlRegisters->OtherCR4Features |=
          (1u << 18) | (1u << 22);
      const uint32_t Keys = Native ? le::read32le(Native->data()) : 0x80;
      Controls.PKRU = Keys;
      const uint64_t XFRM = 3 | (SaveKeys ? X86SgxMemory::PKRUComponent : 0);
      le::write64le(Secs.Bytes.data() + 56, XFRM);
      le::write32le(Secs.Bytes.data() + 16, 2);
      le::write32le(Secs.Bytes.data() + 20, ReportCP ? 2 : 1);
      // Place component 9 on the second SSA page to exercise its cached
      // translation.
      X86SgxFeatures F;
      F.SupportedXFRM = 3 | X86SgxMemory::PKRUComponent;
      F.PKRUOffset = 4160;
      F.CPInfo = ReportCP;
      const size_t KeyOffset = *F.PKRUOffset % X86SgxPage::Size;
      std::copy(Seed.begin(), Seed.end(), Next.Bytes.begin() + KeyOffset);
      auto EPC = llvm::cantFail(
          X86SgxMemory::create({Secs, TCS, Code, Previous, Next}, {}, F));
      llvm::cantFail(EPC->bindX87({}, F.SupportedXFRM));
      Memory = llvm::cantFail(X86PagedMemory::createWithSgx(
          RAM, Features, Controls, std::move(EPC)));
      X86ModeExecution Ex(*Memory, Options);
      uint64_t Budget = 1;
      auto Enter = llvm::cantFail(Ex.run(Machine, Program, Budget));
      ASSERT_EQ(Enter.Completions, 1u) << Enter.OwnerError;
      const auto Inside = Machine; // retain original user selectors for ERESUME
      X64ContinuationEventV1 CP{};
      CP.SavedPC = Machine.Core.Core.Core.Core.Core.Core.PC;
      CP.Vector = 21;
      CP.Kind = X86EventKind::Fault;
      CP.ErrorCode = 0x8003;
      auto Delivered = llvm::cantFail(
          deliverX64PagedEvent(Machine.Core.Core, *Memory, CP, 0xffff));
      EXPECT_TRUE(Delivered.InputAccepted);
      EXPECT_FALSE(Memory->sgxMemory()->active());
      EXPECT_EQ(Memory->controls().PKRU, SaveKeys ? 0u : Keys);
      const auto &Handler = Machine.Core.Core.Core.Core.Core.Core;
      EXPECT_EQ(word(bytes(*Memory), Handler.GPR[4], 8), 0x8003u);
      Machine = Inside;
      auto &R = Machine.Core.Core.Core.Core.Core.Core;
      R.PC = 0x1000;
      R.GPR[0] = 3;
      R.GPR[1] = 0x1800;
      R.GPR[3] = Base;
      auto Outside = Memory->controls();
      Outside.PKRU = 0;
      llvm::cantFail(Memory->bindControls(Outside));
      Budget = 1;
      auto Resumed = llvm::cantFail(Ex.run(Machine, Program, Budget));
      ASSERT_EQ(Resumed.Completions, 1u) << Resumed.OwnerError;
      EXPECT_EQ(Memory->controls().PKRU, SaveKeys ? Keys : 0u);
      std::array<uint8_t, 8> KeyImage{};
      ASSERT_EQ(llvm::cantFail(Memory->load({Next.Linear + KeyOffset,
                                             MemoryAccessKind::Read, 3},
                                            KeyImage))
                    .Status,
                X86PageWalkStatus::Completed);
      auto Expected = Seed;
      if (SaveKeys)
        le::write32le(Expected.data(), Keys);
      EXPECT_EQ(KeyImage, Expected);
      if (SaveKeys && Native)
        EXPECT_EQ(KeyImage, *Native);
      std::array<uint8_t, 184 + 16> Saved{};
      ASSERT_EQ(llvm::cantFail(Memory->load({Next.Linear + GPR - 16,
                                             MemoryAccessKind::Read, 3},
                                            Saved))
                    .Status,
                X86PageWalkStatus::Completed);
      EXPECT_EQ(le::read64le(Saved.data()), 0u);
      EXPECT_EQ(le::read32le(Saved.data() + 8), ReportCP ? 0x8003u : 0u);
      EXPECT_EQ(le::read32le(Saved.data() + 16 + 160),
                ReportCP ? 0x80000315u : 0u);
    }
}

TEST_F(X86ModeSgxThreadTest, ExtendedComponentsCrossPagesAndHonorXstateBV) {
  namespace le = llvm::support::endian;
  for (bool Initial : {false, true}) {
    SCOPED_TRACE(Initial);
    startThread();
    Controls.CR4 |= 1u << 18;
    Options.Legacy.ControlRegisters->OtherCR4Features |= 1u << 18;
    X86SgxFeatures F;
    F.SupportedXFRM = 7 | F.MPX | F.AVX512 | F.AMX | (1u << 19);
    F.XSaveOffsets = {{3, 832},  {4, 896},   {5, 960},   {6, 3584},
                      {7, 4096}, {17, 6016}, {18, 8128}, {19, 16512}};
    le::write32le(Secs.Bytes.data() + 16, 5);
    le::write64le(Secs.Bytes.data() + 56, F.SupportedXFRM);
    std::vector<X86SgxPage> Pages{Secs, TCS, Code, Previous, Next};
    for (unsigned I = 2; I < 5; ++I) {
      auto P = Previous;
      P.Linear += I * X86SgxPage::Size;
      P.Physical = P.Linear;
      Pages.push_back(std::move(P));
    }
    auto EPC = llvm::cantFail(X86SgxMemory::create(std::move(Pages), {}, F));
    auto BadMask = EPC->bindX87({}, F.SupportedXFRM & ~(1u << 5));
    EXPECT_TRUE(bool(BadMask));
    llvm::consumeError(std::move(BadMask));
    llvm::cantFail(EPC->bindX87({}, F.SupportedXFRM));
    std::map<unsigned, std::vector<uint8_t>> Banks;
    for (unsigned Bit : {3, 4, 5, 17, 18, 19}) {
      auto &Data = Banks[Bit];
      Data.resize(EPC->xstateComponent(Bit).size());
      ASSERT_FALSE(Data.empty());
      if (Bit == 17) {
        Data[0] = 1;
        Data[16] = 64;
        Data[48] = 16;
      } else if (Bit == 4) {
        le::write64le(Data.data(), 0x12340001);
      } else {
        for (unsigned I = 0; I < Data.size(); ++I)
          Data[I] = uint8_t((I * 29 + Bit) % 253 + 1);
      }
      llvm::cantFail(EPC->bindXStateComponent(Bit, Data));
    }
    Memory = llvm::cantFail(
        X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));
    X86ModeExecution Ex(*Memory, Options);
    auto &R = Machine.Core.Core.Core.Core.Core.Core;
    for (unsigned I = 0; I < 32; ++I)
      for (unsigned J = 0; J < 64; ++J)
        R.ZMM[I][J] = uint8_t(I * 5 + J + 2);
    const auto Outside = Machine;
    uint64_t Budget = 1;
    auto Enter = llvm::cantFail(Ex.run(Machine, Program, Budget));
    ASSERT_EQ(Enter.Completions, 1u) << Enter.OwnerError;
    // A sibling thread in the same enclave can select the initial image in
    // this thread's SSA. Exercise that path with a second AEX/ERESUME below.
    for (unsigned Cycle = 0; Cycle != (Initial ? 2u : 1u); ++Cycle) {
      auto IRQ =
          llvm::cantFail(Ex.interrupt(Machine, X86EventKind::Interrupt, 0x40));
      ASSERT_TRUE(IRQ.EventAccepted) << IRQ.OwnerError;
      for (const auto &[Bit, Expected] : Banks)
        EXPECT_TRUE(llvm::all_of(Memory->sgxMemory()->xstateComponent(Bit),
                                 [](uint8_t Byte) { return Byte == 0; }));
      for (const auto &Reg : R.ZMM)
        EXPECT_TRUE(llvm::all_of(Reg, [](uint8_t Byte) { return Byte == 0; }));
      if (!Initial || Cycle == 1) {
        auto *Private = Memory->sgxMemory();
        llvm::cantFail(Private->bindActive(X86SgxEnclave{Root, Base, 0x8000}));
        std::array<uint8_t, 8> BV{};
        le::write64le(BV.data(), Initial ? 7 : UINT64_C(0x00ff800012340ffd));
        if (!Initial)
          le::write64le(Banks.at(4).data(), UINT64_C(0xffff800012340001));
        ASSERT_EQ(llvm::cantFail(
                      Memory->store({Previous.Linear +
                                         (Initial ? 512 : F.XSaveOffsets.at(4)),
                                     MemoryAccessKind::Write, 3},
                                    BV))
                      .Status,
                  X86PageWalkStatus::Completed);
        llvm::cantFail(Private->bindActive({}));
      }
      Machine = Outside;
      for (auto &Reg : R.ZMM)
        std::fill(std::begin(Reg), std::end(Reg), 0xcc);
      R.GPR[0] = 3;
      Budget = 1;
      auto Resumed = llvm::cantFail(Ex.run(Machine, Program, Budget));
      ASSERT_EQ(Resumed.Completions, 1u) << Resumed.OwnerError;
      for (const auto &[Bit, Expected] : Banks) {
        auto Actual = Memory->sgxMemory()->xstateComponent(Bit);
        if (Initial && Cycle == 1)
          EXPECT_TRUE(
              llvm::all_of(Actual, [](uint8_t Byte) { return Byte == 0; }));
        else
          EXPECT_EQ(Actual, llvm::ArrayRef(Expected));
      }
      for (unsigned I = 0; I < 32; ++I)
        for (unsigned J = 0; J < 64; ++J)
          ASSERT_EQ(R.ZMM[I][J], Initial && Cycle == 1 && (I >= 16 || J >= 32)
                                     ? 0
                                     : uint8_t(I * 5 + J + 2));
      std::vector<uint8_t> Tile(8192);
      ASSERT_EQ(llvm::cantFail(Memory->load({Previous.Linear + 8128,
                                             MemoryAccessKind::Read, 3},
                                            Tile))
                    .Status,
                X86PageWalkStatus::Completed);
      EXPECT_EQ(Tile, Banks.at(18));
    }
  }
}

TEST_F(X86ModeSgxThreadTest,
       ExtendedFeatureDisableFaultsEntryAndResumeBeforePublishingState) {
  namespace le = llvm::support::endian;
  constexpr uint64_t Tile = uint64_t{1} << 18;
  startThread();
  Controls.CR4 |= 1u << 18;
  Options.Legacy.ControlRegisters->OtherCR4Features |= 1u << 18;
  X86SgxFeatures F;
  F.SupportedXFRM = 3 | F.AMX;
  F.XSaveOffsets = {{17, 576}, {18, 640}};
  le::write32le(Secs.Bytes.data() + 16, 3);
  le::write64le(Secs.Bytes.data() + 56, F.SupportedXFRM);
  auto Third = Previous;
  Third.Linear = Third.Physical = Base + 0x4000;
  constexpr uint64_t Handler = 0x4070;
  add(Handler, Mode::Long64, {0x0f, 0x32});     // RDMSR, XFD_ERR
  add(Handler + 2, Mode::Long64, {0x0f, 0x30}); // WRMSR, XFD
  auto EPC = llvm::cantFail(
      X86SgxMemory::create({Secs, TCS, Code, Previous, Next, Third}, {}, F));
  llvm::cantFail(EPC->bindX87({}, F.SupportedXFRM));
  Memory = llvm::cantFail(
      X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));
  using XFD = X86ExtendedFeatureDisable;
  Machine.XFD = XFD{Tile, Tile, 0};
  const auto Outside = Machine;
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  X86ModeExecution Ex(*Memory, Options);
  auto One = [&] {
    uint64_t Budget = 1;
    return llvm::cantFail(Ex.run(Machine, Program, Budget));
  };
  for (uint32_t Leaf : {2u, 3u}) {
    SCOPED_TRACE(Leaf);
    Machine = Outside;
    R.GPR[0] = Leaf;
    auto Fault = One();
    ASSERT_EQ(Fault.DeliveredVector, 7u) << Fault.OwnerError;
    ASSERT_FALSE(Memory->sgxMemory()->active());
    ASSERT_EQ(R.PC, Handler);
    EXPECT_EQ(word(bytes(*Memory), R.GPR[4], 8), 0x1000u);
    EXPECT_EQ(Machine.XFD->Error, Tile);
    R.GPR[1] = XFD::ErrorMSR;
    ASSERT_EQ(One().Completions, 1u);
    EXPECT_EQ(R.GPR[0], Tile);
    EXPECT_EQ(R.GPR[2], 0u);
    R.GPR[1] = XFD::ControlMSR;
    R.GPR[0] = R.GPR[2] = 0;
    ASSERT_EQ(One().Completions, 1u);
    const auto Enabled = *Machine.XFD;
    EXPECT_EQ(Enabled.Disabled, 0u);
    EXPECT_EQ(Enabled.Error, Tile);
    Machine = Outside;
    Machine.XFD = Enabled;
    R.GPR[0] = Leaf;
    ASSERT_EQ(One().Completions, 1u);
    EXPECT_TRUE(Memory->sgxMemory()->active());
    EXPECT_EQ(R.PC, Code.Linear);
    ASSERT_TRUE(
        llvm::cantFail(Ex.interrupt(Machine, X86EventKind::Interrupt, 0x40))
            .EventAccepted);
  }
  Machine = Outside;
  R.GPR[0] = 3;
  auto Control = Memory->controls();
  Control.CR0 |= 8; // CR0.TS raises its own #NM and leaves IA32_XFD_ERR alone.
  llvm::cantFail(Memory->bindControls(Control));
  ASSERT_EQ(One().DeliveredVector, 7u);
  EXPECT_EQ(Machine.XFD->Error, 0u);
  R.PC = Handler + 2;
  R.GPR[1] = XFD::ControlMSR;
  R.GPR[0] = 1; // An unsupported MSR bit faults without modifying either value.
  R.GPR[2] = 0;
  ASSERT_EQ(One().DeliveredVector, 13u);
  EXPECT_EQ(*Machine.XFD, (XFD{Tile, Tile, 0}));
}
