//===- X86ModeSgxTrackingTests.inc - Cross-CPU enclave shootdowns ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Drive the package's ENCLS leaves while two logical processors use distinct
/// TCS and SSA pages in the same enclave.
//===----------------------------------------------------------------------===//

TEST_F(X86ModeSgxThreadTest, PagingWaitsForPriorEntriesAcrossEexitAndPeerIpi) {
  if (!X86ModeExecution::supportsAuthenticatedSgxPaging())
    GTEST_SKIP() << "No software EPC AES-GCM provider in this build";
  start(Mode::Long64);
  auto Manager = Machine;
  startThread();
  privateInstruction(0, Enclu);
  constexpr uint64_t ManagerPC = 0x1700, Info = 0x2200, Buffer = 0x24000,
                     Meta = 0x26000, VA = Root + 4096;
  add(ManagerPC, Mode::Long64, {0x0f, 0x01, 0xcf});
  put(Info + 8, Buffer);
  put(Info + 16, Meta);
  auto SecondTCS = TCS, SecondSSA = Previous, FirstData = Next, LateData = Next;
  SecondTCS.Linear = SecondTCS.Physical = Base + 0x4000;
  llvm::support::endian::write64le(SecondTCS.Bytes.data() + 16, 0x5000);
  llvm::support::endian::write32le(SecondTCS.Bytes.data() + 28, 1);
  SecondSSA.Linear = SecondSSA.Physical = Base + 0x5000;
  FirstData.Linear = FirstData.Physical = Base + 0x6000;
  LateData.Linear = LateData.Physical = Base + 0x7000;
  auto Package =
      llvm::cantFail(X86SgxMemory::create({Secs,
                                           TCS,
                                           Code,
                                           Previous,
                                           Next,
                                           SecondTCS,
                                           SecondSSA,
                                           FirstData,
                                           LateData,
                                           {.Physical = VA, .Valid = false}}));
  auto First = Package->createLogicalProcessor();
  auto Second = Package->createLogicalProcessor();
  llvm::cantFail(First->bindX87({}, 3));
  llvm::cantFail(Second->bindX87({}, 3));
  auto MemoryFor = [&](std::unique_ptr<X86SgxMemory> EPC) {
    return llvm::cantFail(
        X86PagedMemory::createWithSgx(RAM, Features, Controls, std::move(EPC)));
  };
  auto Supervisor = MemoryFor(std::move(Package));
  auto A = MemoryFor(std::move(First)), B = MemoryFor(std::move(Second));
  auto Peer = Machine;
  auto Step = [&](X86PagedMemory &M, X86ModeState &S) {
    X86ModeExecution Execution(M, Options);
    uint64_t Budget = 1;
    return llvm::cantFail(Execution.run(S, Program, Budget));
  };
  auto Manage = [&](unsigned Op, uint64_t BX, uint64_t CX, unsigned Status,
                    unsigned SlotOffset = 0) {
    auto &R = Manager.Core.Core.Core.Core.Core.Core;
    R.PC = ManagerPC;
    R.GPR[0] = Op;
    R.GPR[3] = BX;
    R.GPR[1] = CX;
    R.GPR[2] = VA + SlotOffset;
    const auto Result = Step(*Supervisor, Manager);
    ASSERT_EQ(Result.Completions, 1u) << Result.OwnerError;
    EXPECT_EQ(R.GPR[0], Status);
    if (Op != 10)
      EXPECT_EQ(R.RFlags & 0x8d5u, Status ? 0x40u : 0u);
  };
  auto Transfer = [&](X86PagedMemory &M, X86ModeState &S, bool Enter,
                      uint64_t Arg) {
    auto &R = S.Core.Core.Core.Core.Core.Core;
    R.PC = Enter ? 0x1000 : Code.Linear;
    R.GPR[0] = Enter ? 2 : 4;
    R.GPR[3] = Arg;
    R.GPR[1] = 0x1800;
    const auto Result = Step(M, S);
    ASSERT_EQ(Result.Completions, 1u) << Result.OwnerError;
    EXPECT_EQ(M.sgxMemory()->hasRunningThread(), Enter);
  };
  ASSERT_NO_FATAL_FAILURE(Transfer(*A, Machine, true, TCS.Linear));
  ASSERT_NO_FATAL_FAILURE(Transfer(*B, Peer, true, SecondTCS.Linear));
  ASSERT_NO_FATAL_FAILURE(Manage(10, 3, VA, 10));
  ASSERT_NO_FATAL_FAILURE(Manage(3, 0, FirstData.Physical, 14));
  ASSERT_NO_FATAL_FAILURE(Manage(9, 0, FirstData.Physical, 0));
  ASSERT_NO_FATAL_FAILURE(Manage(12, 0, Root, 0));
  ASSERT_NO_FATAL_FAILURE(Manage(11, Info, FirstData.Physical, 11));
  ASSERT_NO_FATAL_FAILURE(Manage(9, 0, LateData.Physical, 0));
  ASSERT_NO_FATAL_FAILURE(Manage(12, 0, Root, 17));
  ASSERT_NO_FATAL_FAILURE(Transfer(*A, Machine, false, 0x1000));
  ASSERT_NO_FATAL_FAILURE(Transfer(*A, Machine, true, TCS.Linear));
  ASSERT_NO_FATAL_FAILURE(Manage(12, 0, Root, 17));
  X86InterruptRouter Router;
  for (uint32_t Id : {0, 1})
    llvm::cantFail(
        Router.addProcessor(Id, {*X86LocalApicFixed::fromState({}, 0)}));
  llvm::cantFail(Router.writeICR(0, (uint64_t{1} << 32) | 64));
  uint64_t Budget = 0;
  auto Interrupted = llvm::cantFail(
      X86ModeExecution(*B, Options).run(Peer, {}, Budget, {Router, 1}));
  ASSERT_EQ(Interrupted.DeliveredVector, 64u) << Interrupted.OwnerError;
  ASSERT_FALSE(B->sgxMemory()->hasRunningThread());
  ASSERT_TRUE(A->sgxMemory()->hasRunningThread());
  ASSERT_NO_FATAL_FAILURE(Manage(11, Info, LateData.Physical, 11));
  ASSERT_NO_FATAL_FAILURE(Manage(11, Info, FirstData.Physical, 0));
  // EWB published FirstData's linear address in PAGEINFO. Empty it for EWB.
  std::array<uint8_t, 8> Zero{};
  ASSERT_EQ(llvm::cantFail(
                Supervisor->store({Info, MemoryAccessKind::Write, 0}, Zero))
                .Status,
            X86PageWalkStatus::Completed);
  ASSERT_NO_FATAL_FAILURE(Manage(12, 0, Root, 0));
  ASSERT_NO_FATAL_FAILURE(Manage(11, Info, LateData.Physical, 11));
  ASSERT_NO_FATAL_FAILURE(Transfer(*A, Machine, false, 0x1000));
  ASSERT_NO_FATAL_FAILURE(Manage(11, Info, LateData.Physical, 0, 8));
}
