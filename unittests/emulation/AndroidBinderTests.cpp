//===- AndroidBinderTests.cpp - Binder control and looper state boundaries
//---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Original guest callers across relocation packing and CPU transports.
//===----------------------------------------------------------------------===//
#include "AndroidServiceTest.h"
#include "gtest/gtest.h"

#include "neverd/emulation/ProcessSession.h"

namespace neverd::emulation {
namespace {
class AndroidBinder : public AndroidServiceTest {
protected:
  void configure() override {
    selectFixture("binder");
    auto &D = Options.LinuxFiles.emplace().Devices["/dev/binder"];
    D.AccessMode = 2;
    D.Binder = true;
    Options.Android->ThreadLimit = 3;
    Options.InstructionQuantum = 83;
    Options.Limits.Instructions = 200000;
    Options.Limits.Events = 5000;
    Options.Limits.TimeoutMicroseconds = 30000000;
  }
};
TEST_P(AndroidBinder, ControlProtocolAndExactGuardedOutputs) {
  auto R = run("binder_control");
  EXPECT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  EXPECT_EQ(R.ReturnValue, 0u);
}
TEST_P(AndroidBinder, AliasesShareStateAndSeparateOpensDoNot) {
  auto R = run("binder_descriptions");
  EXPECT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  EXPECT_EQ(R.ReturnValue, 0u);
}
TEST_P(AndroidBinder, KernelThreadsHaveSeparateLoopers) {
  auto R = run("binder_threads");
  EXPECT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  EXPECT_EQ(R.ReturnValue, 0u);
}
TEST_P(AndroidBinder, MissingPeersAndTransactionsDoNotSucceed) {
  for (const char *Entry :
       {"binder_unknown_transaction", "binder_blocking",
        "binder_partial_command", "binder_oneway_transaction"}) {
    SCOPED_TRACE(Entry);
    auto R = run(Entry);
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
    EXPECT_NE(R.Diagnostic.find("Binder"), std::string::npos) << R.Diagnostic;
  }
}
TEST_P(AndroidBinder, GuestServicesExecuteSynchronousTransactionsAndReplies) {
  Options.Android->ThreadLimit =
      5; // Four successive service thread identities.
  auto R = run("binder_service_transactions");
  EXPECT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  EXPECT_EQ(R.ReturnValue, 0u);
}
TEST_P(AndroidBinder, MissingTargetErrorsRemainQueuedUntilReadCapacityFits) {
  for (const char *Entry :
       {"binder_missing_targets", "binder_object_transaction"}) {
    SCOPED_TRACE(Entry);
    auto R = run(Entry);
    EXPECT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}
TEST_P(AndroidBinder, LargeArenasRetainMultipleCopiedRequestsAndReplies) {
  auto R = run("binder_large_arena_transactions");
  EXPECT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  EXPECT_EQ(R.ReturnValue, 0u);
}
INSTANTIATE_TEST_SUITE_P(Backends, AndroidBinder, androidServiceInputs());
} // namespace
} // namespace neverd::emulation
