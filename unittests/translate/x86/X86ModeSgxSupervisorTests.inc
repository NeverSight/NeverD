//===- X86ModeSgxSupervisorTests.inc - x64 ENCLS execution ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Build and measure private EPC pages using original supervisor opcodes.
//===----------------------------------------------------------------------===//

class X86ModeSgxSupervisorTest : public X86ModeInterruptTest {
protected:
  static constexpr uint64_t Root = 0x40000, Page = 0x41000, VA = 0x42000,
                            Info = 0x2000, Src = 0x3000, SI = 0x6800,
                            Base = 0x80000, Size = 0x8000;
  void setup(std::optional<std::array<uint8_t, 32>> LaunchKey = {}) {
    start(Mode::Long64);
    add(0x1000, Mode::Long64, {0x0f, 0x01, 0xcf});
    add(0x1010, Mode::Long64, {0x67, 0x0f, 0x01, 0xcf});
    add(0x1020, Mode::Long64, {0x66, 0x0f, 0x01, 0xcf});
    put(Info + 8, Src);
    put(Info + 16, SI);
    put(Src, Size);
    put(Src + 8, Base);
    put(Src + 16, 1);
    put(Src + 48, 4);
    put(Src + 56, 3);
    X86SgxFeatures Props;
    Props.MaxEnclaveSize64 = 36;
    Props.LaunchKeyHash = LaunchKey;
    auto EPC =
        llvm::cantFail(X86SgxMemory::create({{.Physical = Root, .Valid = false},
                                             {.Physical = Page, .Valid = false},
                                             {.Physical = VA, .Valid = false}},
                                            {}, Props));
    Memory = llvm::cantFail(
        X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));
  }

  X86ModeExecutionResult leaf(uint64_t AX, uint64_t BX, uint64_t CX,
                              uint64_t PC = 0x1000) {
    auto &R = Machine.Core.Core.Core.Core.Core.Core;
    R.PC = PC;
    R.GPR[0] = AX;
    R.GPR[3] = BX;
    R.GPR[1] = CX;
    uint64_t Budget = 1;
    X86ModeExecution Execution(*Memory, Options);
    return llvm::cantFail(Execution.run(Machine, Program, Budget));
  }

  void store(uint64_t Address, llvm::ArrayRef<uint8_t> B) {
    auto Write =
        llvm::cantFail(Memory->store({Address, MemoryAccessKind::Write, 0}, B));
    ASSERT_EQ(Write.Status, X86PageWalkStatus::Completed);
  }
  void value(uint64_t Address, uint64_t Value) {
    std::array<uint8_t, 8> Bytes;
    llvm::support::endian::write64le(Bytes.data(), Value);
    store(Address, Bytes);
  }
};

TEST_F(X86ModeSgxSupervisorTest, ConstructionMeasurementAndPageLifecycle) {
  setup();
  namespace le = llvm::support::endian;
  llvm::SHA256 Expected;
  std::array<uint8_t, 64> Block{};
  std::copy_n("ECREATE", 7, Block.begin());
  le::write32le(Block.data() + 8, 1);
  le::write64le(Block.data() + 12, Size);
  Expected.update(Block);
  auto &Regs = Machine.Core.Core.Core.Core.Core.Core;
  ASSERT_EQ(leaf(uint64_t{1} << 32, Info, Root, 0x1010).Completions, 1u);
  EXPECT_EQ(Regs.GPR[0], uint64_t{1} << 32);
  ASSERT_EQ(Memory->sgxMemory()->buildingMeasurement(Root), Expected.result());
  std::array<uint8_t, 4096> Payload{};
  for (unsigned I = 0; I < Payload.size(); ++I)
    Payload[I] = uint8_t(I * 7 + I / 256);
  store(Src, Payload);
  value(Info, Base + 0x2000);
  value(Info + 24, Root);
  value(SI, 0x205);
  ASSERT_EQ(leaf(1, Info, Page).Completions, 1u);
  Block.fill(0);
  std::copy_n("EADD", 4, Block.begin());
  le::write64le(Block.data() + 8, 0x2000);
  le::write64le(Block.data() + 16, 0x205);
  Expected.update(Block);
  EXPECT_EQ(Memory->sgxMemory()->buildingMeasurement(Root), Expected.result());
  ASSERT_EQ(leaf(6, Root, Page + 0x300).Completions, 1u);
  Block.fill(0);
  std::copy_n("EEXTEND", 7, Block.begin());
  le::write64le(Block.data() + 8, 0x2300);
  Expected.update(Block);
  Expected.update(llvm::ArrayRef(Payload).slice(0x300, 256));
  EXPECT_EQ(Memory->sgxMemory()->buildingMeasurement(Root), Expected.result());
  ASSERT_EQ(leaf(3, 0, Root).Completions, 1u);
  EXPECT_EQ(Regs.GPR[0], 13u);
  EXPECT_EQ(Regs.RFlags & 0x8d5, 0x40u);
  ASSERT_EQ(leaf(10, 3, VA).Completions, 1u);
  EXPECT_EQ(Regs.GPR[0], 10u);
  EXPECT_EQ(Regs.RFlags & 0x8d5, 0x40u);
  ASSERT_EQ(leaf(9, 0, VA).Completions, 1u);
  EXPECT_EQ(Regs.GPR[0], 5u);
  EXPECT_EQ(Regs.RFlags & 0x8d5, 1u);
  ASSERT_EQ(leaf(9, 0, Page).Completions, 1u);
  EXPECT_EQ(Regs.GPR[0], 0u);
  EXPECT_EQ(Regs.RFlags & 0x8d5, 0u);
  ASSERT_EQ(leaf(9, 0, Page).Completions, 1u);
  EXPECT_EQ(Regs.GPR[0], 3u);
  EXPECT_EQ(Regs.RFlags & 0x8d5, 1u);
  ASSERT_EQ(leaf(12, 0, Root).Completions, 1u);
  EXPECT_EQ(Regs.GPR[0], 0u);
  ASSERT_EQ(leaf(3, 0, Page).Completions, 1u);
  ASSERT_EQ(leaf(3, 0, Root).Completions, 1u);
  EXPECT_FALSE(Memory->sgxMemory()->buildingMeasurement(Root));
  ASSERT_EQ(leaf(9, 0, Page).Completions, 1u);
  EXPECT_EQ(Regs.GPR[0], 6u);
  EXPECT_EQ(Regs.RFlags & 0x8d5, 0x40u);
}

TEST_F(X86ModeSgxSupervisorTest, PrefixAndOperandFaultsDoNotPublishEPC) {
  for (unsigned Case = 0; Case != 4; ++Case) {
    setup();
    if (Case == 2)
      value(Src + 32, 1); // reserved in this CPU profile
    const auto Result = Case == 0   ? leaf(10, 3, VA, 0x1020)
                        : Case == 1 ? leaf(10, 7, VA)
                        : Case == 2 ? leaf(0, Info, Root)
                                    : leaf(10, 3, VA + 8);
    EXPECT_EQ(Result.Completions, 0u);
    EXPECT_EQ(Result.DeliveredVector, Case == 0 ? 6u : 13u)
        << Result.OwnerError;
    EXPECT_FALSE(Memory->sgxMemory()->buildingMeasurement(Root));
    EXPECT_EQ(leaf(10, 3, VA).Completions, 1u);
  }
}

TEST_F(X86ModeSgxSupervisorTest,
       InitializesOnlyTheMeasuredEnclaveWithAnAuthorizedSignature) {
  std::string Path = __FILE__;
  Path.resize(Path.find_last_of("/\\") + 1);
  std::ifstream File(Path + "Inputs/sgx-create-only.sigstruct",
                     std::ios::binary);
  ASSERT_TRUE(File);
  const std::vector<uint8_t> Original{std::istreambuf_iterator<char>(File), {}};
  ASSERT_EQ(Original.size(), 1808u);
  const auto Key = llvm::SHA256::hash(llvm::ArrayRef(Original).slice(128, 384));
  for (unsigned Case = 0; Case != 8; ++Case) {
    SCOPED_TRACE(Case);
    auto Launch = Key;
    if (Case == 1)
      Launch[0] ^= 1;
    setup(Launch);
    bool Pending = Case == 7;
    Options.EinitUnmaskedEvent = [&] { return std::exchange(Pending, false); };
    auto Signature = Original;
    if (Case == 2)
      Signature[0] ^= 1;
    if (Case == 3)
      Signature[516] ^= 1;
    if (Case == 4)
      Signature[1040] ^= 1;
    if (Case == 5)
      Signature[1424] ^= 1;
    if (Case == 6)
      value(Src, Size * 2);
    ASSERT_EQ(leaf(0, Info, Root).Completions, 1u);
    store(0x20000, Signature);
    auto &Regs = Machine.Core.Core.Core.Core.Core.Core;
    Regs.GPR[2] = 0x21000;
    ASSERT_EQ(leaf(2, 0x20000, Root).Completions, 1u);
    const unsigned Codes[] = {0, 16, 1, 8, 8, 8, 4, 128};
    EXPECT_EQ(Regs.GPR[0], Codes[Case]);
    EXPECT_EQ(Regs.RFlags & 0x8d5, Case ? 0x40u : 0u);
    EXPECT_EQ(Memory->sgxMemory()->buildingMeasurement(Root).has_value(),
              bool(Case));
    if (!Case)
      EXPECT_EQ(leaf(2, 0x20000, Root).DeliveredVector, 13);
    if (Case == 7) {
      ASSERT_EQ(leaf(2, 0x20000, Root).Completions, 1u);
      EXPECT_EQ(Regs.GPR[0], 0u);
      EXPECT_FALSE(Memory->sgxMemory()->buildingMeasurement(Root));
    }
  }
}

TEST_F(X86ModeSgxThreadTest, ProtectionKeysUseSelectedStandardStateAndCPInfo) {
  namespace le = llvm::support::endian;
  for (bool SaveKeys : {false, true})
    for (bool ReportCP : {false, true}) {
      SCOPED_TRACE(SaveKeys);
      SCOPED_TRACE(ReportCP);
      startThread();
      Features.PKU = true;
      Controls.CR4 |= (1u << 18) | (1u << 22);
      Options.Legacy.ControlRegisters->OtherCR4Features |=
          (1u << 18) | (1u << 22);
      constexpr uint32_t Keys = 0x80; // data on key zero remains accessible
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

TEST_F(X86ModeSgxSupervisorTest,
       AuthenticatedPagingRelocationTrackingAndReplay) {
  if (!X86ModeExecution::supportsAuthenticatedSgxPaging())
    GTEST_SKIP() << "No software EPC AES-GCM provider in this build";
  setup();
  namespace le = llvm::support::endian;
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  constexpr uint64_t Disk = 0x22000, Meta = 0x24000;
  ASSERT_EQ(leaf(0, Info, Root).Completions, 1u);
  std::array<uint8_t, 4096> Plain;
  for (unsigned I = 0; I < Plain.size(); ++I)
    Plain[I] = uint8_t(I * 31 + 12);
  store(Src, Plain);
  value(Info, Base);
  value(Info + 24, Root);
  value(SI, 0x203);
  ASSERT_EQ(leaf(1, Info, Page).Completions, 1u);
  ASSERT_EQ(leaf(10, 3, VA).Completions, 1u);
  value(Info, 0);
  value(Info + 8, Disk);
  value(Info + 16, Meta);
  value(Info + 24, 0);
  R.GPR[2] = VA + 16;
  ASSERT_EQ(leaf(11, Info, Page).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 10u);
  ASSERT_EQ(leaf(9, 0, Page).Completions, 1u);
  ASSERT_EQ(leaf(11, Info, Page).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 11u);
  ASSERT_EQ(leaf(12, 0, Root).Completions, 1u);
  ASSERT_EQ(leaf(11, Info, Page).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 0u);
  std::array<uint8_t, 4096> Cipher{};
  std::array<uint8_t, 128> PCMD{};
  auto read = [&](uint64_t Address, auto &Buffer) {
    ASSERT_EQ(llvm::cantFail(
                  Memory->load({Address, MemoryAccessKind::Read, 0}, Buffer))
                  .Status,
              X86PageWalkStatus::Completed);
  };
  read(Disk, Cipher);
  read(Meta, PCMD);
  EXPECT_NE(Cipher, Plain);
  EXPECT_EQ(le::read64le(PCMD.data()), 0x203u);
  EXPECT_NE(le::read64le(PCMD.data() + 64), 0u);
  EXPECT_EQ(word(bytes(*Memory), Info, 8), Base);
  value(Info + 24, Root);
  // Each failure leaves the VA version and the unused EPC page intact.
  for (unsigned Case = 0; Case != 4; ++Case) {
    auto BadData = Cipher;
    auto BadMeta = PCMD;
    if (Case == 0)
      BadData[2047] ^= 1;
    if (Case == 1)
      BadMeta[112] ^= 1;
    if (Case == 2)
      BadMeta[78] ^= 1;
    value(Info, Case == 3 ? Base + 4096 : Base);
    store(Disk, BadData);
    store(Meta, BadMeta);
    ASSERT_EQ(leaf(8, Info, Page).Completions, 1u);
    EXPECT_EQ(R.GPR[0], 9u);
    EXPECT_EQ(R.RFlags & 0x8d5, 0x40u);
  }
  value(Info, Base);
  store(Disk, Cipher);
  store(Meta, PCMD);
  ASSERT_EQ(leaf(7, Info, Page).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 0u);
  ASSERT_EQ(leaf(9, 0, Page).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 3u);
  ASSERT_EQ(leaf(3, 0, Page).Completions, 1u);
  ASSERT_EQ(leaf(8, Info, Page).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 9u);
}

TEST_F(X86ModeSgxSupervisorTest,
       PagedSECSRetainsMeasurementOnADifferentEPCPage) {
  if (!X86ModeExecution::supportsAuthenticatedSgxPaging())
    GTEST_SKIP() << "No software EPC AES-GCM provider in this build";
  setup();
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  ASSERT_EQ(leaf(0, Info, Root).Completions, 1u);
  const auto Digest = Memory->sgxMemory()->buildingMeasurement(Root);
  ASSERT_EQ(leaf(10, 3, VA).Completions, 1u);
  value(Info + 8, 0x22000);
  value(Info + 16, 0x24000);
  R.GPR[2] = VA;
  ASSERT_EQ(leaf(11, Info, Root).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 0u);
  EXPECT_FALSE(Memory->sgxMemory()->buildingMeasurement(Root));
  ASSERT_EQ(leaf(8, Info, Page).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 0u);
  EXPECT_EQ(Memory->sgxMemory()->buildingMeasurement(Page), Digest);
  ASSERT_EQ(leaf(8, Info, Root).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 9u);
}

TEST_F(X86ModeSgxSupervisorTest,
       AugmentRestrictAndTrimRequireTheCorrectPageState) {
  setup();
  namespace le = llvm::support::endian;
  X86SgxPage SECS{.Physical = Root, .Type = X86SgxPageType::SECS};
  le::write64le(SECS.Bytes.data(), Size);
  le::write64le(SECS.Bytes.data() + 8, Base);
  le::write64le(SECS.Bytes.data() + 48, 5);
  X86SgxPage Resident{.Physical = VA,
                      .Linear = Base + 4096,
                      .OwnerSECS = Root,
                      .Permissions =
                          MemoryPermission::Read | MemoryPermission::Write};
  X86SgxFeatures F;
  F.SGX2 = true;
  auto EPC = llvm::cantFail(X86SgxMemory::create(
      {SECS, Resident, {.Physical = Page, .Valid = false}}, {}, F));
  Memory = llvm::cantFail(
      X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));
  value(Info, Base);
  value(Info + 8, 0);
  value(Info + 16, 0);
  value(Info + 24, Root);
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  R.RFlags |= 0x41;
  ASSERT_EQ(leaf(13, Info, Page).Completions, 1u);
  EXPECT_EQ(R.RFlags & 0x41, 0x41u);
  EXPECT_EQ(R.GPR[0], 13u);
  value(SI, 0x201);
  ASSERT_EQ(leaf(14, SI, Page).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 20u);
  EXPECT_EQ(R.RFlags & 0x8d5, 0x40u);
  ASSERT_EQ(leaf(14, SI, VA).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 0u);
  ASSERT_EQ(leaf(12, 0, Root).Completions, 1u);
  value(SI, 0x400);
  ASSERT_EQ(leaf(15, SI, VA).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 0u);
  ASSERT_EQ(leaf(12, 0, Root).Completions, 1u);
  ASSERT_EQ(leaf(3, 0, VA).Completions, 1u);
  ASSERT_EQ(leaf(3, 0, Page).Completions, 1u);
  ASSERT_EQ(leaf(3, 0, Root).Completions, 1u);
  EXPECT_EQ(R.GPR[0], 0u);
}

TEST_F(X86ModeSgxThreadTest,
       CETSaveAreaShadowAccessAndResumeUseTheSelectedThread) {
  namespace le = llvm::support::endian;
  startThread();
  Features.CETShadowStack = Features.CETIndirectBranch = true;
  Controls.CR4 |= 1u << 23;
  le::write64le(Secs.Bytes.data() + 48, 5 | X86SgxFeatures::CET);
  Secs.Bytes[32] = 5;
  le::write32le(Secs.Bytes.data() + 20, 2);
  le::write64le(TCS.Bytes.data() + 72, 0x4040);
  constexpr uint64_t SSP = 0x45ff8;
  le::write64le(TCS.Bytes.data() + 80, SSP);
  X86SgxPage Save{.Physical = Base + 0x4000,
                  .Linear = Base + 0x4000,
                  .OwnerSECS = Root,
                  .Type = X86SgxPageType::ShadowRest,
                  .Permissions =
                      MemoryPermission::Read | MemoryPermission::Write};
  constexpr uint64_t OutsideSSP = 0xabcd0000;
  privateInstruction(0, {0xf3, 0x49, 0x0f, 0x1e, 0xcb}); // RDSSPQ R11
  privateInstruction(5, Enclu);
  X86SgxFeatures F;
  F.CPInfo = F.ShadowStack = F.IndirectBranchTracking = true;
  auto EPC = llvm::cantFail(
      X86SgxMemory::create({Secs, TCS, Code, Previous, Next, Save}, {}, F));
  llvm::cantFail(EPC->bindX87({}, 3));
  llvm::cantFail(EPC->bindCET({0, OutsideSSP}));
  Memory = llvm::cantFail(
      X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));
  auto User = Machine;
  X86ModeExecution Ex(*Memory, Options);
  uint64_t Budget = 2;
  auto Step = llvm::cantFail(Ex.run(Machine, Program, Budget));
  ASSERT_EQ(Step.Completions, 2u) << Step.OwnerError;
  EXPECT_EQ(Machine.Core.Core.Core.Core.Core.Core.GPR[11], SSP);
  ASSERT_EQ(Memory->sgxMemory()->cet(), (X86SgxCETState{5, SSP}));
  const std::array<uint8_t, 8> Marker{0x77};
  auto Faulting = llvm::cantFail(
      Memory->store({Save.Linear + 8, MemoryAccessKind::Write, 3}, Marker));
  ASSERT_TRUE(Faulting.Exception);
  EXPECT_EQ(Faulting.Exception->ErrorCode, 0x8007u);
  X86LinearAccess SS{Save.Linear + 8, MemoryAccessKind::Write, 3};
  SS.ShadowStack = true;
  EXPECT_EQ(llvm::cantFail(Memory->store(SS, Marker)).Status,
            X86PageWalkStatus::Completed);
  SS.Address = Previous.Linear;
  Faulting = llvm::cantFail(Memory->store(SS, Marker));
  ASSERT_TRUE(Faulting.Exception);
  EXPECT_EQ(Faulting.Exception->ErrorCode, 0x8047u);
  SS.Address = 0x1230;
  Faulting = llvm::cantFail(Memory->store(SS, Marker));
  ASSERT_TRUE(Faulting.Exception);
  EXPECT_EQ(Faulting.Exception->Vector, 13u);
  auto IRQ =
      llvm::cantFail(Ex.interrupt(Machine, X86EventKind::Interrupt, 0x40));
  ASSERT_TRUE(IRQ.EventAccepted) << IRQ.OwnerError;
  ASSERT_EQ(Memory->sgxMemory()->cet(), (X86SgxCETState{0, OutsideSSP}));
  Machine = User;
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  R.GPR[0] = 3;
  Budget = 1;
  auto Resume = llvm::cantFail(Ex.run(Machine, Program, Budget));
  ASSERT_EQ(Resume.Completions, 1u) << Resume.OwnerError;
  EXPECT_EQ(R.PC, Code.Linear + 5);
  EXPECT_EQ(Memory->sgxMemory()->cet(), (X86SgxCETState{5, SSP}));
  std::array<uint8_t, 16> Saved;
  ASSERT_EQ(
      llvm::cantFail(
          Memory->load({Save.Linear + 64, MemoryAccessKind::Read, 3}, Saved))
          .Status,
      X86PageWalkStatus::Completed);
  EXPECT_EQ(le::read64le(Saved.data()), SSP);
  EXPECT_EQ(le::read64le(Saved.data() + 8), 0u);
  R.GPR[0] = 4;
  R.GPR[3] = 0x1800;
  Budget = 1;
  ASSERT_EQ(llvm::cantFail(Ex.run(Machine, Program, Budget)).Completions, 1u);
  EXPECT_EQ(Memory->sgxMemory()->cet(), (X86SgxCETState{0, OutsideSSP}));
}

TEST_F(X86ModeSgxThreadTest, FreshShadowStackLinksRestoresAndChecksItsTokens) {
  namespace le = llvm::support::endian;
  startThread();
  Features.CETShadowStack = true;
  Controls.CR4 |= 1u << 23;
  le::write64le(Secs.Bytes.data() + 48, 5 | X86SgxFeatures::CET);
  Secs.Bytes[32] = 3;
  le::write32le(Secs.Bytes.data() + 20, 2);
  le::write64le(TCS.Bytes.data() + 72, 0x4040);
  X86SgxPage Rest{.Physical = Base + 0x4000,
                  .Linear = Base + 0x4000,
                  .OwnerSECS = Root,
                  .Type = X86SgxPageType::ShadowRest,
                  .Permissions =
                      MemoryPermission::Read | MemoryPermission::Write};
  X86SgxPage First = Rest;
  First.Linear = First.Physical = Base + 0x5000;
  First.Type = X86SgxPageType::ShadowFirst;
  const uint64_t Top = First.Linear + First.Bytes.size();
  le::write64le(First.Bytes.data() + First.Bytes.size() - 8, Top | 1);
  constexpr uint64_t Slot = Base + 0x4f78;
  le::write64le(Rest.Bytes.data() + (Slot - Rest.Linear), (Slot + 8) | 1);
  privateInstruction(0, {0xf3, 0x0f, 0x01, 0x2f});       // RSTORSSP [RDI]
  privateInstruction(4, {0xf3, 0x48, 0x0f, 0xae, 0xe8}); // INCSSPQ RAX
  privateInstruction(9, {0x4d, 0x0f, 0x38, 0xf6, 0x08}); // WRSSQ [R8], R9
  privateInstruction(14, {0xf3, 0x0f, 0x01, 0x2f});
  privateInstruction(18, {0xf3, 0x0f, 0x01, 0xea}); // SAVEPREVSSP
  privateInstruction(22, {0xf3, 0x0f, 0xae, 0xe8}); // INCSSPD EAX
  privateInstruction(26, {0xf3, 0x0f, 0x01, 0x2f});
  X86SgxFeatures F;
  F.ShadowStack = F.CPInfo = true;
  auto EPC = llvm::cantFail(X86SgxMemory::create(
      {Secs, TCS, Code, Previous, Next, Rest, First}, {}, F));
  llvm::cantFail(EPC->bindX87({}, 3));
  llvm::cantFail(EPC->bindCET({}));
  Memory = llvm::cantFail(
      X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));
  X86ModeExecution Ex(*Memory, Options);
  auto &R = Machine.Core.Core.Core.Core.Core.Core;
  auto Run = [&](uint64_t Budget) {
    return llvm::cantFail(Ex.run(Machine, Program, Budget));
  };
  auto Read = [&](uint64_t Address) {
    std::array<uint8_t, 8> Data{};
    EXPECT_EQ(
        llvm::cantFail(Memory->load({Address, MemoryAccessKind::Read, 3}, Data))
            .Status,
        X86PageWalkStatus::Completed);
    return le::read64le(Data.data());
  };
  auto Enter = Run(1);
  ASSERT_EQ(Enter.Completions, 1u) << Enter.OwnerError;
  ASSERT_EQ(Memory->sgxMemory()->cet()->SSP, 0u);
  R.GPR[7] = Top - 8;
  auto Restore = Run(1);
  ASSERT_EQ(Restore.Completions, 1u) << Restore.OwnerError;
  EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, Top - 8);
  EXPECT_EQ(Read(Top - 8), 3u);
  R.GPR[0] = 0x101;
  R.GPR[8] = First.Linear + 16;
  R.GPR[9] = 0xabcdef9876543210ULL;
  auto Write = Run(2);
  ASSERT_EQ(Write.Completions, 2u) << Write.OwnerError;
  EXPECT_EQ(Read(R.GPR[8]), R.GPR[9]);
  EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, Top);
  R.GPR[7] = Slot;
  Restore = Run(1);
  ASSERT_EQ(Restore.Completions, 1u) << Restore.OwnerError;
  EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, Slot);
  EXPECT_EQ(Read(Slot), Top | 3);
  auto Link = Run(1);
  ASSERT_EQ(Link.Completions, 1u) << Link.OwnerError;
  EXPECT_EQ(Read(Top - 8), Top | 1);
  EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, Slot + 8);
  auto Advance = Run(1);
  ASSERT_EQ(Advance.Completions, 1u) << Advance.OwnerError;
  EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, Slot + 12);
  auto Fault = Run(1);
  ASSERT_EQ(Fault.DeliveredVector, 21u) << Fault.OwnerError;
  EXPECT_EQ(word(bytes(*Memory), R.GPR[4], 8), 0x8004u);
  ASSERT_FALSE(Memory->sgxMemory()->active());
  llvm::cantFail(
      Memory->sgxMemory()->bindActive(X86SgxEnclave{Root, Base, 0x8000}));
  EXPECT_EQ(Read(Previous.Linear + GPR + 136), Code.Linear + 26);
  EXPECT_EQ(Read(Slot), Top | 3);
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
       NearTransfersCheckReturnAddressesAndIndirectTargets) {
  namespace le = llvm::support::endian;
  for (unsigned Scenario = 0; Scenario != 3; ++Scenario) {
    SCOPED_TRACE(Scenario);
    startThread();
    Features.CETShadowStack = Features.CETIndirectBranch = true;
    Controls.CR4 |= 1u << 23;
    le::write64le(Secs.Bytes.data() + 48, 5 | X86SgxFeatures::CET);
    Secs.Bytes[32] = 5;
    le::write32le(Secs.Bytes.data() + 20, 2);
    le::write64le(TCS.Bytes.data() + 72, 0x4040);
    const uint64_t SSP = Base + 0x4f80, SP = Base + 0x2280;
    le::write64le(TCS.Bytes.data() + 80, SSP);
    X86SgxPage Save{.Physical = Base + 0x4000,
                    .Linear = Base + 0x4000,
                    .OwnerSECS = Root,
                    .Type = X86SgxPageType::ShadowRest,
                    .Permissions =
                        MemoryPermission::Read | MemoryPermission::Write};
    privateInstruction(0, {0xe8, 11, 0, 0, 0}); // CALL +11
    privateInstruction(5, {0x41, 0xff, 0xe2});  // JMP R10
    privateInstruction(16, {0xc3});
    if (Scenario == 2)
      privateInstruction(32, {0x90});
    else
      privateInstruction(32, {0xf3, 0x0f, 0x1e, 0xfa});
    X86SgxFeatures F;
    F.CPInfo = F.ShadowStack = F.IndirectBranchTracking = true;
    auto EPC = llvm::cantFail(
        X86SgxMemory::create({Secs, TCS, Code, Previous, Next, Save}, {}, F));
    llvm::cantFail(EPC->bindX87({}, 3));
    llvm::cantFail(EPC->bindCET({}));
    Memory = llvm::cantFail(
        X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));
    X86ModeExecution Ex(*Memory, Options);
    auto &R = Machine.Core.Core.Core.Core.Core.Core;
    R.GPR[4] = SP;
    R.GPR[10] = Code.Linear + 32;
    uint64_t Budget = 2;
    auto Call = llvm::cantFail(Ex.run(Machine, Program, Budget));
    ASSERT_EQ(Call.Completions, 2u) << Call.OwnerError;
    EXPECT_EQ(R.PC, Code.Linear + 16);
    EXPECT_EQ(R.GPR[4], SP - 8);
    EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, SSP - 8);
    for (uint64_t Address : {SP - 8, SSP - 8}) {
      std::array<uint8_t, 8> V;
      ASSERT_EQ(
          llvm::cantFail(Memory->load({Address, MemoryAccessKind::Read, 3}, V))
              .Status,
          X86PageWalkStatus::Completed);
      EXPECT_EQ(le::read64le(V.data()), Code.Linear + 5);
    }
    if (Scenario == 1) {
      std::array<uint8_t, 8> Wrong{};
      ASSERT_EQ(llvm::cantFail(
                    Memory->store({SP - 8, MemoryAccessKind::Write, 3}, Wrong))
                    .Status,
                X86PageWalkStatus::Completed);
    }
    Budget = Scenario == 1 ? 1 : 3;
    auto End = llvm::cantFail(Ex.run(Machine, Program, Budget));
    if (!Scenario) {
      ASSERT_EQ(End.Completions, 3u) << End.OwnerError;
      EXPECT_EQ(R.PC, Code.Linear + 36);
      EXPECT_EQ(R.GPR[4], SP);
      EXPECT_EQ(Memory->sgxMemory()->cet(), (X86SgxCETState{5, SSP}));
      continue;
    }
    ASSERT_EQ(End.DeliveredVector, 21u) << End.OwnerError;
    EXPECT_EQ(word(bytes(*Memory), R.GPR[4], 8),
              Scenario == 1 ? 0x8001u : 0x8003u);
    auto *Private = Memory->sgxMemory();
    ASSERT_FALSE(Private->active());
    llvm::cantFail(Private->bindActive(X86SgxEnclave{Root, Base, 0x8000}));
    std::array<uint8_t, 184> Saved;
    ASSERT_EQ(llvm::cantFail(Memory->load({Previous.Linear + GPR,
                                           MemoryAccessKind::Read, 3},
                                          Saved))
                  .Status,
              X86PageWalkStatus::Completed);
    EXPECT_EQ(le::read64le(Saved.data() + 136),
              Code.Linear + (Scenario == 1 ? 16 : 32));
    EXPECT_EQ(le::read32le(Saved.data() + 160), 0x80000315u);
  }
}
