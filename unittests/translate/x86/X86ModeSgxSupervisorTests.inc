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
  void setup(std::optional<std::array<uint8_t, 32>> LaunchKey = {},
             X86SgxFeatures Props = {}) {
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
