//===- X86ModeSgxCETTests.inc - x64 enclave CET ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// User shadow stacks, indirect branch tracking and CET state across AEX.
//===----------------------------------------------------------------------===//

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

TEST_F(X86ModeSgxThreadTest,
       IndirectMemoryBranchesRespectAddressAndNoTrackPrefixes) {
  namespace le = llvm::support::endian;
  struct Case {
    std::vector<uint8_t> Prefix;
    bool EnableNoTrack, Call, Segmented, Address32, Tracked;
  };
  for (const auto &C :
       std::vector<Case>{{{0x3e}, true, true, false, false, false},
                         {{0x3e}, false, true, false, false, true},
                         {{}, true, false, false, false, true},
                         {{0x3e, 0x67}, true, true, false, true, false},
                         {{0x3e, 0x64}, true, true, true, false, true},
                         {{0x65, 0x3e, 0x67}, true, false, true, true, true}}) {
    SCOPED_TRACE(testing::PrintToString(C.Prefix));
    SCOPED_TRACE(C.EnableNoTrack);
    startThread();
    Features.CETShadowStack = Features.CETIndirectBranch = true;
    Controls.CR4 |= 1u << 23;
    le::write64le(Secs.Bytes.data() + 48, 5 | X86SgxFeatures::CET);
    Secs.Bytes[32] = 5 | (C.EnableNoTrack ? X86SgxCETState::NoTrack : 0);
    le::write32le(Secs.Bytes.data() + 20, 2);
    le::write64le(TCS.Bytes.data() + 48, Previous.Linear - Base);
    le::write64le(TCS.Bytes.data() + 56, Previous.Linear - Base);
    le::write64le(TCS.Bytes.data() + 72, 0x4040);
    const uint64_t SP = Previous.Linear + 0x280, SSP = Base + 0x4f80;
    le::write64le(TCS.Bytes.data() + 80, SSP);
    X86SgxPage Save{.Physical = Base + 0x4000,
                    .Linear = Base + 0x4000,
                    .OwnerSECS = Root,
                    .Type = X86SgxPageType::ShadowRest,
                    .Permissions =
                        MemoryPermission::Read | MemoryPermission::Write};
    auto Bytes = C.Prefix;
    // FF /2 or /4, [R8 + 2*R9 + 8]. The pointer and destination differ.
    Bytes.insert(Bytes.end(),
                 {0x43, 0xff, uint8_t(C.Call ? 0x54 : 0x64), 0x48, 8});
    privateInstruction(0, Bytes);
    privateInstruction(32, {0xc3});
    le::write64le(Previous.Bytes.data() + 0x300, Code.Linear + 32);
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
    R.GPR[8] = (C.Segmented ? 0 : Previous.Linear) + 0x2f0;
    if (C.Address32)
      R.GPR[8] |= uint64_t{1} << 48;
    R.GPR[9] = 4;
    uint64_t Budget = 2;
    auto Transfer = llvm::cantFail(Ex.run(Machine, Program, Budget));
    ASSERT_EQ(Transfer.Completions, 2u) << Transfer.OwnerError;
    EXPECT_EQ(R.PC, Code.Linear + 32);
    EXPECT_EQ(R.GPR[4], C.Call ? SP - 8 : SP);
    EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, C.Call ? SSP - 8 : SSP);
    EXPECT_EQ(
        bool(Memory->sgxMemory()->cet()->UserCET & X86SgxCETState::Tracker),
        C.Tracked);
    Budget = 1;
    auto AtTarget = llvm::cantFail(Ex.run(Machine, Program, Budget));
    if (C.Tracked) {
      ASSERT_EQ(AtTarget.DeliveredVector, 21u) << AtTarget.OwnerError;
      EXPECT_EQ(word(bytes(*Memory), R.GPR[4], 8), 0x8003u);
      llvm::cantFail(
          Memory->sgxMemory()->bindActive(X86SgxEnclave{Root, Base, 0x8000}));
      std::array<uint8_t, 8> FaultIP;
      ASSERT_EQ(llvm::cantFail(Memory->load({Previous.Linear + GPR + 136,
                                             MemoryAccessKind::Read, 3},
                                            FaultIP))
                    .Status,
                X86PageWalkStatus::Completed);
      EXPECT_EQ(le::read64le(FaultIP.data()), Code.Linear + 32);
    } else {
      ASSERT_EQ(AtTarget.Completions, 1u) << AtTarget.OwnerError;
      EXPECT_EQ(R.PC, Code.Linear + Bytes.size());
      EXPECT_EQ(R.GPR[4], SP);
      EXPECT_EQ(Memory->sgxMemory()->cet()->SSP, SSP);
    }
  }
}
