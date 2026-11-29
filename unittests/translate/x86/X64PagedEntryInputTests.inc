//===- X64PagedEntryInputTests.inc - Single original instruction inputs --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the real fetch, operand and retirement owners over synthetic RAM.
//===----------------------------------------------------------------------===//

TEST_F(X64PagedExecutionTest, EntryCR3WriteChangesTheNextDataTranslation) {
  const std::vector<uint8_t> Bytes{0x0f, 0x22, 0xd8};
  reset(Bytes);
  put(0x1a000, 0x1b007);
  put(0x1b000, 0x1c007);
  put(0x1c000, 0x1d007);
  put(0x1d100, 0x31007); // 0x20000 maps to the second data page.
  put(0x31000, 0x42);
  Memory = llvm::cantFail(X86PagedMemory::create(RAM, Features, Controls));
  const auto Read = [&] {
    std::array<uint8_t, 1> Data{};
    auto R = llvm::cantFail(
        Memory->load({0x20000, MemoryAccessKind::Read, 0}, Data));
    EXPECT_EQ(R.Status, X86PageWalkStatus::Completed);
    return Data.front();
  };
  auto &Core = State.Core.Core.Core.Core;
  Core.GPR[0] = 0x1a000;
  EXPECT_EQ(Read(), 0x11);
  X64PagedExecution Context(*Memory);
  const auto Result = llvm::cantFail(Context.execute(
      State, 0x1000, Bytes,
      [](void *S, void *) {
        static_cast<X64ContinuationStateV6 *>(S)->Core.Core.Core.Core.PC += 3;
        return uint64_t(X64PagedExit::EntrySystem);
      },
      [](void *, void *) { return uint64_t{0}; }, 0xffbf, 48));
  ASSERT_TRUE(Result.InstructionCompleted);
  EXPECT_EQ(Core.PC, 0x1003u);
  EXPECT_EQ(Memory->controls().CR3, 0x1a000u);
  EXPECT_EQ(Read(), 0x42);
}

TEST_F(X64PagedExecutionTest, EntryCR4ReportsFaultsIndependentOfUnboundBits) {
  enum Outcome { Fault, Input, Complete };
  struct Case {
    uint64_t Value;
    std::optional<uint32_t> Other;
    Outcome Expected;
  };
  constexpr uint32_t PAE = 1u << 5, OSFXSR = 1u << 9, SMAP = 1u << 21;
  const Case Cases[] = {
      {PAE | OSFXSR | (uint64_t{1} << 63), {}, Fault},
      {PAE | SMAP, {}, Fault},
      {OSFXSR, {}, Fault},
      {PAE | OSFXSR, {}, Input},
      {PAE | OSFXSR, 0, Fault},
      {PAE | OSFXSR, OSFXSR, Complete},
      {PAE | SMAP, SMAP, Input},
  };
  const std::vector<uint8_t> Bytes{0x0f, 0x22, 0xe0};
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Value);
    reset(Bytes);
    Memory = llvm::cantFail(X86PagedMemory::create(RAM, Features, Controls));
    State.Core.Core.Core.Core.GPR[0] = C.Value;
    const auto Before = State;
    X64PagedEntryInputs Inputs;
    Inputs.OtherCR4Features = C.Other;
    X64PagedExecution Context(*Memory, {.EntryInputs = &Inputs});
    auto R = llvm::cantFail(Context.execute(
        State, 0x1000, Bytes,
        [](void *S, void *) {
          static_cast<X64ContinuationStateV6 *>(S)->Core.Core.Core.Core.PC += 3;
          return uint64_t(X64PagedExit::EntrySystem);
        },
        [](void *, void *) { return uint64_t{0}; }, 0xffbf, 48));
    EXPECT_EQ(Memory->controls().CR4, C.Expected == Complete ? C.Value : PAE);
    if (C.Expected == Fault) {
      ASSERT_TRUE(R.Exception);
      EXPECT_EQ(R.Exception->Vector, 13);
      EXPECT_TRUE(R.InstructionAttempted);
    } else if (C.Expected == Input) {
      EXPECT_EQ(R.Exit, uint64_t(X64PagedExit::InputRequired));
      EXPECT_FALSE(R.InstructionAttempted);
      EXPECT_TRUE(State == Before);
    } else {
      EXPECT_TRUE(R.InstructionCompleted);
      EXPECT_EQ(State.Core.Core.Core.Core.PC, 0x1003u);
    }
  }
}

TEST_F(X64PagedExecutionTest, EntryClockConsumesOnlyTheMatchingOccurrence) {
  const std::vector<uint8_t> Bytes{0x0f, 0x31};
  reset(Bytes);
  Memory = llvm::cantFail(X86PagedMemory::create(RAM, Features, Controls));
  X64PagedObservation Record{0x1001, X64PagedObservedOperation::Timestamp, 0,
                             X64PagedObservedOutcome::Completed,
                             0xfedcba9876543210ULL};
  X64PagedEntryInputs Inputs{llvm::ArrayRef(Record)};
  X64PagedExecution Context(*Memory, {.EntryInputs = &Inputs});
  const auto Step = [&] {
    return llvm::cantFail(Context.execute(
        State, 0x1000, Bytes,
        [](void *S, void *) {
          static_cast<X64ContinuationStateV6 *>(S)->Core.Core.Core.Core.PC =
              0x1002;
          return uint64_t(X64PagedExit::EntrySystem);
        },
        [](void *, void *) { return uint64_t{0}; }, 0xffbf, 48));
  };
  const auto Before = State;
  auto R = Step();
  EXPECT_EQ(R.Exit, uint64_t(X64PagedExit::InputRequired));
  EXPECT_FALSE(R.InstructionAttempted);
  EXPECT_TRUE(State == Before);
  EXPECT_EQ(Inputs.Consumed, 0u);
  Record.PC = 0x1000;
  R = Step();
  EXPECT_TRUE(R.InstructionCompleted);
  EXPECT_EQ(State.Core.Core.Core.Core.GPR[0], 0x76543210u);
  EXPECT_EQ(State.Core.Core.Core.Core.GPR[2], 0xfedcba98u);
  EXPECT_EQ(Inputs.Consumed, 1u);
  State = Before;
  EXPECT_EQ(Step().Exit, uint64_t(X64PagedExit::InputRequired));
}

TEST_F(X64PagedExecutionTest, EntryCompareExchangeRequiresWritableOriginalRAM) {
  const std::vector<uint8_t> Bytes{0x66, 0xf0, 0x0f, 0xb1, 0x0f};
  for (const auto Mode : {0, 1, 2, 3}) {
    reset(Bytes);
    if (Mode == 1)
      put(0x13100, 0x30005); // Readable, supervisor WP enabled.
    Memory = llvm::cantFail(X86PagedMemory::create(RAM, Features, Controls));
    X64PagedEntryInputs Inputs;
    Inputs.SerializedLockedRAM = Mode != 0;
    State.Core.Core.Core.Core.GPR[0] = Mode == 3 ? 0x2211 : 0x22ff;
    X64PagedExecution Context(*Memory, {.EntryInputs = &Inputs});
    auto R = llvm::cantFail(Context.execute(
        State, 0x1000, Bytes,
        [](void *S, void *E) {
          auto &Core =
              static_cast<X64ContinuationStateV6 *>(S)->Core.Core.Core.Core;
          auto &X = *static_cast<X64PagedExchange *>(E);
          X.Value = (Core.GPR[0] & 0xffff) | 0xbbee0000;
          if (neverd_x64_paged_access_v1(
                  E, Core.GPR[7],
                  x64PagedLockedSize(2, X64PagedLocked::CompareExchange),
                  uint64_t(X64PagedAccess::Locked)))
            return uint64_t(X64PagedExit::AccessFault);
          Core.GPR[0] = X.Value;
          Core.PC += 5;
          return uint64_t{0};
        },
        [](void *, void *) { return uint64_t{0}; }, 0xffbf, 48));
    EXPECT_EQ(Memory->physicalMemory()
                  .loadScalar(0x30000, GuestScalarWidth::I64)
                  .Value,
              Mode == 3 ? 0x887766554433bbeeULL : 0x8877665544332211ULL);
    if (Mode == 0) {
      EXPECT_FALSE(R.InstructionAttempted);
      EXPECT_EQ(R.Exit, uint64_t(X64PagedExit::InputRequired));
    } else if (Mode == 1) {
      ASSERT_TRUE(R.Exception);
      EXPECT_EQ(R.Exception->Vector, 14);
      EXPECT_EQ(R.Exception->ErrorCode, 3u);
      EXPECT_FALSE(R.InstructionCompleted);
    } else {
      EXPECT_TRUE(R.InstructionCompleted);
      EXPECT_EQ(State.Core.Core.Core.Core.GPR[0], 0x2211u);
      EXPECT_EQ(State.Core.Core.Core.Core.PC, 0x1005u);
    }
  }
}

TEST_F(X64PagedExecutionTest,
       EntryAlignedVectorChecksAvailabilityBeforeOperand) {
  const std::vector<uint8_t> Bytes{0x0f, 0x28, 0x07};
  for (const unsigned Vector : {6u, 7u, 13u, 14u}) {
    reset(Bytes);
    Controls.CR4 |= 0x200;
    if (Vector == 6)
      Controls.CR0 |= 12; // EM and TS together.
    if (Vector == 7)
      Controls.CR0 |= 8;
    State.Core.Core.Core.Core.GPR[7] = Vector == 14 ? 0x20000 : 0x20001;
    put(0x13100, 0);
    Memory = llvm::cantFail(X86PagedMemory::create(RAM, Features, Controls));
    X64PagedExecution Context(*Memory);
    auto Result = llvm::cantFail(Context.execute(
        State, 0x1000, Bytes,
        [](void *S, void *E) {
          auto &Core =
              static_cast<X64ContinuationStateV6 *>(S)->Core.Core.Core.Core;
          return neverd_x64_paged_access_v1(E, Core.GPR[7], 16,
                                            uint64_t(X64PagedAccess::Load) |
                                                kX64PagedSseAccess |
                                                kX64PagedAlignedSseAccess)
                     ? uint64_t(X64PagedExit::AccessFault)
                     : uint64_t{0};
        },
        [](void *, void *) { return uint64_t{0}; }, 0xffbf, 48));
    ASSERT_TRUE(Result.Exception);
    EXPECT_EQ(Result.Exception->Vector, Vector);
    EXPECT_FALSE(Result.InstructionCompleted);
    EXPECT_EQ(Result.Exception->CR2.has_value(), Vector == 14);
  }
}

TEST_F(X64PagedExecutionTest,
       EntryVerifyWriteReadsOriginalDescriptorAndPrivilege) {
  const std::vector<uint8_t> Bytes{0x0f, 0x00, 0x2f};
  for (uint16_t Selector : {0, 4, 8, 16, 19, 35, 72}) {
    reset(Bytes);
    put(0x30000, Selector);
    Memory = llvm::cantFail(X86PagedMemory::create(RAM, Features, Controls));
    X64PagedExecution Context(*Memory);
    auto Result = llvm::cantFail(Context.execute(
        State, 0x1000, Bytes,
        [](void *S, void *E) {
          auto &Core =
              static_cast<X64ContinuationStateV6 *>(S)->Core.Core.Core.Core;
          auto &X = *static_cast<X64PagedExchange *>(E);
          if (neverd_x64_paged_access_v1(E, Core.GPR[7], 2,
                                         uint64_t(X64PagedAccess::Load)) ||
              neverd_x64_paged_access_v1(E, X.Value, 0,
                                         uint64_t(X64PagedAccess::VerifyWrite)))
            return uint64_t(X64PagedExit::AccessFault);
          Core.RFlags = (Core.RFlags & ~uint64_t{64}) | (X.Value << 6);
          Core.PC += 3;
          return uint64_t(X64PagedExit::DescriptorQuery);
        },
        [](void *, void *) { return uint64_t{0}; }, 0xffbf, 48));
    EXPECT_TRUE(Result.InstructionCompleted);
    EXPECT_EQ(Result.Exit, uint64_t(X64PagedExit::DescriptorQuery));
    EXPECT_EQ(bool(State.Core.Core.Core.Core.RFlags & 64),
              Selector == 16 || Selector == 35);
  }
}

TEST_F(X64PagedExecutionTest,
       EntryMSRUsesLiveSelectorAndRequiresTheExactWrite) {
  const std::vector<uint8_t> Bytes{0x0f, 0x30};
  reset(Bytes);
  auto &Core = State.Core.Core.Core.Core;
  Core.GPR[1] = 0x49;
  Core.GPR[0] = 1;
  Core.GPR[2] = 0;
  Memory = llvm::cantFail(X86PagedMemory::create(RAM, Features, Controls));
  X64PagedObservation Record{0x1000, X64PagedObservedOperation::WriteMSR, 0x48,
                             X64PagedObservedOutcome::Completed, 1};
  X64PagedEntryInputs Inputs{llvm::ArrayRef(Record)};
  X64PagedExecution Context(*Memory, {.EntryInputs = &Inputs});
  const auto Step = [&] {
    return llvm::cantFail(Context.execute(
        State, 0x1000, Bytes,
        [](void *S, void *) {
          static_cast<X64ContinuationStateV6 *>(S)->Core.Core.Core.Core.PC += 2;
          return uint64_t(X64PagedExit::EntrySystem);
        },
        [](void *, void *) { return uint64_t{0}; }, 0xffbf, 48));
  };
  const auto Before = State;
  EXPECT_EQ(Step().Exit, uint64_t(X64PagedExit::InputRequired));
  Record.Selector = 0x49;
  Record.Value = 3;
  EXPECT_EQ(Step().Exit, uint64_t(X64PagedExit::InputRequired));
  EXPECT_EQ(Inputs.Consumed, 0u);
  EXPECT_TRUE(State == Before);
  Record.Value = 1;
  auto Completed = Step();
  EXPECT_TRUE(Completed.InstructionCompleted);
  EXPECT_EQ(Completed.Exit, uint64_t(X64PagedExit::ObservedMSRWrite));
  EXPECT_EQ(Inputs.Consumed, 1u);
  State = Before;
  Inputs.Consumed = 0;
  Record.Outcome = X64PagedObservedOutcome::GeneralProtection;
  auto Fault = Step();
  ASSERT_TRUE(Fault.Exception);
  EXPECT_EQ(Fault.Exception->Vector, 13);
  EXPECT_TRUE(Fault.InstructionAttempted);
  EXPECT_FALSE(Fault.InstructionCompleted);
  EXPECT_EQ(Inputs.Consumed, 1u);
}

TEST_F(X64PagedExecutionTest, EntryPrefetchUsesOnlyTheOriginalTargetProfile) {
  const std::vector<uint8_t> Bytes{0x0f, 0x0d, 0x0f};
  for (auto Policy : {std::optional<X64PagedPrefetchW>{},
                      std::optional{X64PagedPrefetchW::Hint},
                      std::optional{X64PagedPrefetchW::Ignored},
                      std::optional{X64PagedPrefetchW::UndefinedOpcode}}) {
    reset(Bytes);
    put(0x13100, 0);
    Memory = llvm::cantFail(X86PagedMemory::create(RAM, Features, Controls));
    X64PagedEntryInputs Inputs;
    Inputs.PrefetchW = Policy;
    X64PagedExecution Context(*Memory, {.EntryInputs = &Inputs});
    auto Result = llvm::cantFail(Context.execute(
        State, 0x1000, Bytes,
        [](void *S, void *E) {
          auto &Core =
              static_cast<X64ContinuationStateV6 *>(S)->Core.Core.Core.Core;
          if (neverd_x64_paged_access_v1(
                  E, Core.GPR[7], 0, uint64_t(X64PagedAccess::WritePrefetch)))
            return uint64_t(X64PagedExit::AccessFault);
          Core.PC += 3;
          return uint64_t(X64PagedExit::PrefetchHint);
        },
        [](void *, void *) { return uint64_t{0}; }, 0xffbf, 48));
    if (!Policy) {
      EXPECT_EQ(Result.Exit, uint64_t(X64PagedExit::InputRequired));
      EXPECT_FALSE(Result.InstructionAttempted);
    } else if (*Policy == X64PagedPrefetchW::UndefinedOpcode) {
      ASSERT_TRUE(Result.Exception);
      EXPECT_EQ(Result.Exception->Vector, 6);
    } else {
      EXPECT_TRUE(Result.InstructionCompleted);
      EXPECT_EQ(Result.Exit, *Policy == X64PagedPrefetchW::Hint ? 31u : 0u);
      EXPECT_EQ(Result.PrefetchAddress.has_value(),
                *Policy == X64PagedPrefetchW::Hint);
    }
  }
}
