//===- AndroidPollTests.cpp - Scheduled readiness across guest threads
//===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Original SVC/libc callers, copied wait state and deterministic virtual time.

#include "AndroidServiceTest.h"
#include "LinuxFileTestMetadata.h"
#include "LinuxSystemTestData.h"
#include "gtest/gtest.h"

#include "neverd/emulation/ProcessReport.h"
#include "neverd/emulation/ProcessSession.h"

#include "llvm/Support/Endian.h"

#include <algorithm>
#include <initializer_list>
#include <string>

namespace neverd::emulation {
namespace {
constexpr uint64_t Buffer = 0x20000000;
class AndroidPoll : public AndroidServiceTest {
protected:
  void configure() override {
    selectFixture("poll");
    Options.Android->ThreadLimit = 3;
    Options.Android->TraceLimit = 50000;
    Options.Android->Memory.push_back(
        {Buffer, 8192, std::vector<uint8_t>(8192), false});
    Options.Android->ReadMemory.push_back({Buffer, 8192});
    Options.InstructionQuantum = 7;
    Options.Limits.Instructions = 50000;
    Options.LinuxTime.emplace().AdvanceOnIdle = true;
    Options.LinuxTime->Clocks[1] = {100, 0};
    Options.LinuxFiles.emplace();
    LinuxStreamConnection C0;
    C0.Peer = {2, 0, 0x23, 0x29, 127, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
    C0.ReceiveEvents = {{{0x5a}, 0, 0, 7}};
    Options.LinuxNetwork.emplace().Connections = {C0};
  }
  using AndroidServiceTest::run;
  ProcessResult run(uint64_t Route, uint64_t Capacity) {
    return run("poll_workers", {Buffer, Route, Capacity});
  }
  uint64_t word(const ProcessResult &R, unsigned I) {
    return llvm::support::endian::read64le(
        R.MemorySnapshots.at(0).Bytes.data() + 8 * I);
  }
  void completed(const ProcessResult &R) {
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    EXPECT_EQ(word(R, 10), 42u);
    EXPECT_EQ(word(R, 11), 43u);
    EXPECT_EQ(word(R, 12), 100u);
    EXPECT_EQ(word(R, 13), 3u);
    EXPECT_EQ(word(R, 14), 456u);
    EXPECT_FALSE(R.TraceTruncated);
    for (const auto &C : R.NativeCalls)
      EXPECT_TRUE(C.Result) << C.Name;
  }
};

TEST_P(AndroidPoll, GuestIDsUseOrdered32BitStores) {
  selectFixture("task");
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    auto R = run("task_ids", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    if (Route == 2) {
      for (auto Name : {"getresuid", "getresgid"})
        EXPECT_TRUE(std::any_of(R.NativeCalls.begin(), R.NativeCalls.end(),
                                [&](const auto &C) { return C.Name == Name; }));
    }
  }
}

TEST_P(AndroidPoll, GuestGroupsAndJobControlIDsUseProcObservations) {
  selectFixture("task");
  auto O = processOptionsFromJSON(GroupObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxFiles = O->LinuxFiles;
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    auto R = run("task_groups", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    if (Route == 2) {
      for (auto Name : {"getgroups", "getpgid", "getpgrp", "getsid"})
        EXPECT_TRUE(std::any_of(R.NativeCalls.begin(), R.NativeCalls.end(),
                                [&](const auto &C) { return C.Name == Name; }));
    }
  }
}

TEST_P(AndroidPoll, TaskIdentityAndRobustListsFollowLiveThreads) {
  selectFixture("task");
  Options.LinuxFiles->DynamicProc = LinuxProcOptions{"fixture", 12};
  Options.InstructionQuantum = 101;
  Options.Limits.Instructions = 200000;
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    auto R = run("task_identity", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.NativeThreads.size(), 2u);
    EXPECT_TRUE(R.NativeThreads[1].Retired);
    if (Route == 2) {
      for (auto Name : {"getppid", "prctl"})
        EXPECT_TRUE(std::any_of(R.NativeCalls.begin(), R.NativeCalls.end(),
                                [&](const auto &C) { return C.Name == Name; }));
    }
  }
}

TEST_P(AndroidPoll, TaskQueriesUseRawSyscallAndNamedBionicEntries) {
  selectFixture("task");
  auto O = processOptionsFromJSON(TaskObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  Options.LinuxPriority = O->LinuxPriority;
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    for (char Mode : {'r', 's', 'i', 'n'}) {
      SCOPED_TRACE(Mode);
      auto R = run("task_queries", {Route, unsigned(Mode)});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u);
    }
  }
}

TEST_P(AndroidPoll, ExtendedAttributesShareRawSyscallAndNamedBionicResults) {
  selectFixture("xattrs");
  auto O = processOptionsFromJSON(XAttrObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxFiles = O->LinuxFiles;
  Options.LinuxKernel = O->LinuxKernel;
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    auto R = run("xattr_queries", {Route, 'q'});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    auto Unknown = run("xattr_queries", {Route, 'u'});
    EXPECT_EQ(Unknown.Stop, ProcessStopReason::UnsupportedService)
        << Unknown.Diagnostic;
    EXPECT_NE(Unknown.Diagnostic.find("extended attributes"),
              std::string::npos);
  }
}

TEST_P(AndroidPoll, TaskQueriesRequireTheLiveThreadIdentity) {
  selectFixture("task");
  auto O = processOptionsFromJSON(TaskObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  Options.LinuxPriority = O->LinuxPriority;
  auto &K = *Options.LinuxKernel;
  K.Scheduling[1001] = {1, 17, false, std::nullopt, std::nullopt};
  K.Scheduling[1002] = K.Scheduling.at(1000);
  auto &Child = K.ResourceUsage->Threads[1001];
  Child.MaxRSSKiB = 8192;
  Child.UserNS = 111222333;
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    auto R = run("task_threads", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    EXPECT_EQ(R.NativeThreads.size(), 3u);
  }
}

TEST_P(AndroidPoll, SchedYieldSwitchesAfterReturningToTheCaller) {
  selectFixture("system");
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    auto R = run("yield_workers", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.NativeThreads.size(), 2u);
  }
}

TEST_P(AndroidPoll, PositionedFileIOUsesRawLibcAndLongOffsetAliases) {
  selectFixture("positioned");
  Options.LinuxFiles->DescriptorLimit = 16;
  Options.LinuxFiles->Files["/fixture/positioned"] = {'a', 'b', 'c'};
  Options.LinuxFiles->WriteLimits["/fixture/positioned"] = 32;
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("positioned_io", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}

TEST_P(AndroidPoll, FchmodAt2AvailabilityPrecedesBionicArgumentChecks) {
  selectFixture("files");
  Options.LinuxFiles = fileCreationTestInput();
  Options.LinuxFiles->SymbolicLinks["/mode-link"] = {'a'};
  Options.InstructionQuantum = 50000;
  Options.LinuxTime->Clocks[0] = {100, 123};
  for (auto Branch :
       {AndroidGKIKernel::Android14_6_1, AndroidGKIKernel::Android15_6_6}) {
    Options.LinuxKernel.emplace().GKI = Branch;
    auto R = run("files_mode_at2",
                 {Branch == AndroidGKIKernel::Android15_6_6 ? 1u : 0u});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}

TEST_P(AndroidPoll, UtimensAndFutimensShareTimesAcrossCallABIs) {
  selectFixture("files");
  Options.LinuxFiles = fileCreationTestInput();
  Options.LinuxTime->Clocks[0] = {100, 123};
  Options.Android->ThreadLimit = 1;
  Options.Android->Libraries["libfiles.so"] = {"utimensat", "futimens"};
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("files_times", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}

TEST_P(AndroidPoll, FileModeChangesRespectBionicPathDescriptors) {
  selectFixture("files");
  Options.LinuxFiles = fileCreationTestInput();
  Options.LinuxTime->Clocks[0] = {100, 123};
  Options.Android->ThreadLimit = 1;
  Options.Android->Libraries["libfiles.so"] = {"chmod", "fchmod", "fchmodat"};
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("files_modes", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    EXPECT_EQ(Options.LinuxFiles->Metadata.at("/fixture/data").Mode, 0100644u);
  }
  Options.LinuxFiles->DynamicProcFDs = false;
  auto Unknown = run("files_modes", {1});
  EXPECT_EQ(Unknown.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_NE(Unknown.Diagnostic.find("live proc FD links"), std::string::npos);
}

TEST_P(AndroidPoll, UmaskSharesOneCreationMaskAcrossCallABIs) {
  selectFixture("files");
  Options.LinuxFiles = fileCreationTestInput();
  Options.LinuxTime->Clocks[0] = {100, 123};
  Options.Android->ThreadLimit = 1;
  Options.Android->Libraries["libfiles.so"] = {"umask"};
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("files_umask", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    EXPECT_EQ(Options.LinuxFiles->DirectoryCreation->Umask, 0022u);
  }
}

TEST_P(AndroidPoll, SyncModesSurviveBionicOpenAndVectorIO) {
  selectFixture("truncate");
  Options.LinuxFiles->DescriptorLimit = 16;
  Options.LinuxFiles->Files["/fixture/truncate"] = {'a', 'b', 'c'};
  Options.LinuxFiles->WriteLimits["/fixture/truncate"] = 7;
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("sync_modes", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}

TEST_P(AndroidPoll, SyncPreservesBytesAndReturnsBionicErrno) {
  selectFixture("truncate");
  Options.LinuxFiles->DescriptorLimit = 16;
  Options.LinuxFiles->Files["/fixture/truncate"] = {'a', 'b', 'c'};
  Options.LinuxFiles->WriteLimits["/fixture/truncate"] = 7;
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    auto R = run("sync_io", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    if (Route == 2)
      for (auto Name : {"fsync", "fdatasync", "syncfs", "sync_file_range"})
        EXPECT_TRUE(std::any_of(R.NativeCalls.begin(), R.NativeCalls.end(),
                                [&](const auto &C) { return C.Name == Name; }));
  }
}

TEST_P(AndroidPoll, TruncateUsesBionicErrnoAndLongOffsetAliases) {
  selectFixture("truncate");
  Options.LinuxFiles->DescriptorLimit = 16;
  Options.LinuxFiles->Files["/fixture/truncate"] = {'a', 'b', 'c',
                                                    'd', 'e', 'f'};
  Options.LinuxFiles->WriteLimits["/fixture/truncate"] = 7;
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("truncate_io", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    if (Route >= 2) {
      for (auto Name : {Route == 2 ? "truncate" : "truncate64",
                        Route == 2 ? "ftruncate" : "ftruncate64"})
        EXPECT_TRUE(std::any_of(R.NativeCalls.begin(), R.NativeCalls.end(),
                                [&](const auto &C) { return C.Name == Name; }));
    }
  }
}

TEST_P(AndroidPoll, CreationQueryFollowsTheSelectedKernel) {
  selectFixture("truncate");
  Options.LinuxFiles = fileCreationTestInput();
  Options.LinuxTime->Clocks[0] = {100, 123};
  for (auto K :
       {AndroidGKIKernel::Android15_6_6, AndroidGKIKernel::Android16_6_12}) {
    Options.LinuxKernel.emplace().GKI = K;
    for (unsigned Route : {0u, 1u, 2u}) {
      SCOPED_TRACE(Route);
      auto R =
          run("creation_query", {Route, K == AndroidGKIKernel::Android16_6_12});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u);
    }
  }
}

TEST_P(AndroidPoll, MemFDUsesRawAndVariadicSyscallRoutes) {
  selectFixture("truncate");
  Options.LinuxFiles.emplace().MemFD = LinuxMemFDOptions{7, 131072, 3};
  Options.LinuxTime->Clocks[0] = {100, 123};
  for (auto K :
       {AndroidGKIKernel::Android12_5_10, AndroidGKIKernel::Android17_6_18}) {
    Options.LinuxKernel.emplace().GKI = K;
    for (unsigned Route : {0u, 1u}) {
      SCOPED_TRACE(Route);
      auto R =
          run("memfd_data", {Route, K == AndroidGKIKernel::Android17_6_18});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u);
    }
  }
}

TEST_P(AndroidPoll, OpenAt2SharesRawAndBionicSyscallResolution) {
  selectFixture("truncate");
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->SymbolicLinks["/fixture/link"] = {'d', 'a', 't', 'a'};
  Options.InstructionQuantum = 50000;
  for (auto K :
       {AndroidGKIKernel::Android12_5_10, AndroidGKIKernel::Android17_6_18}) {
    Options.LinuxKernel.emplace().GKI = K;
    for (unsigned Route : {0u, 1u}) {
      SCOPED_TRACE(Route);
      auto R =
          run("resolved_open", {Route, K == AndroidGKIKernel::Android17_6_18});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u);
    }
  }
}

TEST_P(AndroidPoll, OrdinaryOpenFlagsKeepBionicErrnoAndStatus) {
  selectFixture("truncate");
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->SymbolicLinks["/fixture/link"] = {'d', 'a', 't', 'a'};
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("ordinary_open", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}

TEST_P(AndroidPoll, PathDescriptorsUseBionicOpenAndOpenAtAliases) {
  selectFixture("truncate");
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->SymbolicLinks["/fixture/link"] = {'d', 'a', 't', 'a'};
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("path_only", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    for (auto Name : {"open", "open64", "openat", "openat64"}) {
      const auto Imported = llvm::any_of(
          R.NativeCalls, [&](const auto &E) { return E.Name == Name; });
      EXPECT_EQ(Imported,
                Route == (llvm::StringRef(Name).ends_with("64") ? 3u : 2u));
    }
  }
}

TEST_P(AndroidPoll, FallocateUsesBothBionicAliases) {
  selectFixture("truncate");
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->WriteLimits["/fixture/data"] = 16384;
  Options.LinuxTime->Clocks[0] = {100, 123};
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("allocate_extents", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    auto called = [&](llvm::StringRef Name) {
      return llvm::any_of(R.NativeCalls,
                          [&](const auto &E) { return E.Name == Name; });
    };
    EXPECT_EQ(called("fallocate"), Route == 2);
    EXPECT_EQ(called("fallocate64"), Route == 3);
  }
}

TEST_P(AndroidPoll, ExtentSeeksUseBothBionicAliases) {
  selectFixture("truncate");
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->WriteLimits["/fixture/data"] = 16384;
  Options.LinuxTime->Clocks[0] = {100, 123};
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("seek_extents", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}

TEST_P(AndroidPoll, FileTransfersShareRawAndBionicFileDescriptions) {
  selectFixture("truncate");
  Options.LinuxFiles = fileReplacementTestInput();
  Options.LinuxTime->Clocks[0] = {100, 123};
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("file_transfer", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    auto called = [&](llvm::StringRef Name) {
      return llvm::any_of(R.NativeCalls,
                          [&](const auto &Call) { return Call.Name == Name; });
    };
    EXPECT_EQ(called("syscall"), Route != 0);
    EXPECT_EQ(called("sendfile"), Route == 2);
    EXPECT_EQ(called("sendfile64"), Route == 3);
    EXPECT_FALSE(called("copy_file_range"));
  }
}

TEST_P(AndroidPoll, RenameAt2SharesReplacementAndExchangeWithBionic) {
  selectFixture("truncate");
  Options.LinuxFiles = fileReplacementTestInput();
  Options.LinuxTime->Clocks[0] = {100, 123};
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("rename_replace", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    auto called = [&](llvm::StringRef Name) {
      return llvm::any_of(R.NativeCalls,
                          [&](const auto &Call) { return Call.Name == Name; });
    };
    EXPECT_EQ(called("syscall"), Route != 0);
    EXPECT_EQ(called("rename"), Route == 2);
    EXPECT_EQ(called("renameat"), Route == 3);
    EXPECT_FALSE(called("renameat2"));
  }
}

TEST_P(AndroidPoll, UnlinkKeepsTheOpenObjectAcrossBionicAndRawCalls) {
  selectFixture("truncate");
  Options.LinuxFiles = fileCreationTestInput();
  Options.LinuxTime->Clocks[0] = {100, 123};
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    auto R = run("unlink_open", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}

TEST_P(AndroidPoll, ResourceAndPolicyQueriesPreserveBionicErrno) {
  selectFixture("system");
  Options.StackSize = 524288;
  Options.LinuxFiles->DescriptorLimit = 19;
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Route);
    Options.LinuxKernel.reset();
    const auto Check = [&](unsigned Mode) {
      SCOPED_TRACE(Mode);
      auto R = run("system_queries", {Route, Mode});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u);
    };
    Check('l');
    for (unsigned Mode : {'u', 'w'}) {
      auto R = run("system_queries", {Route, Mode});
      EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
    }
    if (Route == 3)
      continue; // Only the rlimit calls have an explicit 64-bit alias.
    Check('p');
    Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android15_6_6;
    Check('o');
    Options.LinuxKernel->GKI = AndroidGKIKernel::Android16_6_12;
    Check('e');
  }
}

TEST_P(AndroidPoll, AffinityChangesAreSharedByTrapsSyscallsAndBionic) {
  selectFixture("system");
  auto O = processOptionsFromJSON(AffinityObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  Options.Android->Memory.clear();
  Options.Android->ReadMemory.clear();
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && Arch != GuestArchitecture::AArch64)
      continue;
    SCOPED_TRACE(Page);
    Options.LinuxKernel->PageSize = Page;
    for (unsigned Route : {0u, 1u, 2u}) {
      auto R = run("system_queries", {Route, 'a'});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u) << Route;
    }
  }
}

TEST_P(AndroidPoll, AffinityIsInheritedAndCanTargetLiveSiblingThreads) {
  selectFixture("system");
  auto O = processOptionsFromJSON(AffinityObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  // A reaped child must be distinguished from an unknown foreign TID
  // even when the workload supplies no task catalogue.
  Options.LinuxKernel->Tasks.reset();
  Options.InstructionQuantum = 50000;
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    auto R = run("affinity_workers", {Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.NativeThreads.size(), 2u);
  }
}

TEST_P(AndroidPoll, RseqTracksAffinityAcrossIndependentThreadRegistrations) {
  selectFixture("rseq");
  auto O = processOptionsFromJSON(RseqObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  Options.Android->Memory.clear();
  Options.Android->ReadMemory.clear();
  Options.InstructionQuantum = 50000;
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && Arch != GuestArchitecture::AArch64)
      continue;
    SCOPED_TRACE(Page);
    Options.LinuxKernel->PageSize = Page;
    for (unsigned Route : {0u, 1u}) {
      SCOPED_TRACE(Route);
      Options.LinuxKernel->Rseq->ABI = LinuxRseqABI::V2;
      auto V2 = run("rseq_probe", {Route, 'v'});
      ASSERT_EQ(V2.Stop, ProcessStopReason::Returned) << V2.Diagnostic;
      EXPECT_EQ(V2.ReturnValue, 0u);
      Options.LinuxKernel->Rseq->ABI = LinuxRseqABI::Extended;
      auto R = run("rseq_probe", {Route, 'e'});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u);
      auto Threads = run("rseq_workers", {Route});
      ASSERT_EQ(Threads.Stop, ProcessStopReason::Returned)
          << Threads.Diagnostic;
      EXPECT_EQ(Threads.ReturnValue, 0u);
      ASSERT_EQ(Threads.NativeThreads.size(), 2u);
    }
  }
}

TEST_P(AndroidPoll, SystemQueriesUseKernelAndBionicConventions) {
  selectFixture("system");
  auto O = processOptionsFromJSON(SystemObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  Options.Android->Memory.clear();
  Options.Android->ReadMemory.clear();
  Options.Android->AuxiliaryVector =
      std::vector<AndroidAuxiliaryValue>{{17, 123}};
  for (unsigned ViaSyscall : {0u, 1u}) {
    auto R = run("system_queries", {ViaSyscall, 'x'});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u) << ViaSyscall;
  }
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && Arch != GuestArchitecture::AArch64)
      continue;
    SCOPED_TRACE(Page);
    Options.LinuxKernel->PageSize = Page;
    auto R = run("bionic_system", {Page});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    EXPECT_EQ(R.ReturnValue, 0u);
  }
}

TEST_P(AndroidPoll, SystemQueriesRejectMissingOrOverflowingObservations) {
  selectFixture("system");
  for (unsigned Name : {6u, 0x60u, 0x61u, 0x62u, 0x63u}) {
    auto R = run("bionic_system_query", {Name});
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService)
        << Name << R.Diagnostic;
  }
  auto &S = Options.LinuxKernel.emplace().Sysinfo.emplace();
  S.TotalRAM = S.FreeRAM = INT64_MAX;
  S.MemUnit = 4096;
  for (unsigned Name : {0x62u, 0x63u}) {
    auto R = run("bionic_system_query", {Name});
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
  }
  S.MemUnit = 1;
  S.BufferRAM = 1;
  auto R = run("bionic_system_query", {0x63});
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
}

TEST_P(AndroidPoll,
       CallerStackTLSCallbacksAndVariadicArgumentsMatchTheGuestABI) {
  selectFixture("abi");
  const bool X64 = Profile == ProcessProfile::AndroidNativeX64;
  auto R = run("abi_probe", {Buffer, 1, 2, 3, 4, 5, 6, 7, 8});
  ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  ASSERT_EQ(R.ReturnValue, 0u);
  EXPECT_EQ(R.Architecture,
            X64 ? GuestArchitecture::X64 : GuestArchitecture::AArch64);
  ASSERT_EQ(R.MemorySnapshots.size(), 1u);
  EXPECT_EQ(word(R, 0), 204u);
  EXPECT_EQ(word(R, 1), 1000u);
  EXPECT_EQ(word(R, 2), 1u);
  const auto &Bytes = R.MemorySnapshots.front().Bytes;
  const std::string Expected = "1/2/3/4/5/6/7/8/9.5";
  for (unsigned Offset : {64u, 160u}) {
    ASSERT_GT(Bytes.size(), Offset + Expected.size());
    EXPECT_EQ(std::string(Bytes.begin() + Offset,
                          Bytes.begin() + Offset + Expected.size()),
              Expected);
    EXPECT_EQ(Bytes[Offset + Expected.size()], 0u);
  }
  bool Seen = false;
  for (const auto &C : R.NativeCalls) {
    if (C.Name != "syscall")
      continue;
    Seen = true;
    EXPECT_EQ(C.ArgumentCount, X64 ? 7u : 8u);
    EXPECT_EQ(C.Arguments[6], 0x123u);
  }
  EXPECT_TRUE(Seen);
}

TEST_P(AndroidPoll, FixedFormattingUsesBothArgumentBanksAndTheSharedStack) {
  selectFixture("abi");
  auto R = run("abi_fixed", {Buffer});
  ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  ASSERT_EQ(R.ReturnValue, 0u);
  ASSERT_EQ(R.MemorySnapshots.size(), 1u);
  const auto &Bytes = R.MemorySnapshots.front().Bytes;
  const std::string Mixed =
      "1.2/-0.00/2./-0001.50/4/5.5/6.2/7.2/1234567/8.2/42/9.8";
  const std::string Special = "    +INF/NAN/-inf/0.125000";
  const std::string Expected[] = {Mixed, Mixed, Special, "1.50"};
  for (unsigned I = 0; I != 4; ++I) {
    SCOPED_TRACE(I);
    const unsigned Start = 64 + I * 96;
    const unsigned End = Start + Expected[I].size();
    ASSERT_GT(Bytes.size(), End);
    EXPECT_EQ(word(R, I), I == 3 ? 1000002u : Expected[I].size());
    EXPECT_EQ(std::string(Bytes.begin() + Start, Bytes.begin() + End),
              Expected[I]);
    EXPECT_EQ(Bytes[End], 0u);
  }
}

TEST_P(AndroidPoll, EntryObservationsReadGuestArgumentsAndThreadStorage) {
  selectFixture("abi");
  const bool X64 = Profile == ProcessProfile::AndroidNativeX64;
  const std::initializer_list<uint64_t> Args = {Buffer, 1, 2, 3, 4, 5, 6, 7, 8};
  auto Before = run("abi_probe", Args);
  ASSERT_EQ(Before.Stop, ProcessStopReason::Returned) << Before.Diagnostic;
  auto &Watch = Options.Android->ObserveExecution.emplace();
  Watch.PCs = {Before.Entry};
  Watch.Limit = 1;
  const unsigned Arg0 =
      X64 ? unsigned(X64Register::DI) : unsigned(AArch64Register::X0);
  const unsigned TLS = X64 ? unsigned(X64Register::FSBase)
                           : unsigned(AArch64Register::TPIDR_EL0);
  const unsigned Stack =
      X64 ? unsigned(X64Register::SP) : unsigned(AArch64Register::SP);
  Watch.ReadRegisterMemory = {
      {Arg0, 0, 8}, {TLS, 40, 8}, {Stack, X64 ? 8 : 0, 8}};
  auto After = run("abi_probe", Args);
  ASSERT_EQ(After.Stop, ProcessStopReason::Returned) << After.Diagnostic;
  EXPECT_EQ(After.ReturnValue, Before.ReturnValue);
  EXPECT_EQ(After.Instructions, Before.Instructions);
  ASSERT_EQ(After.ExecutionObservations.size(), 1u);
  const auto &O = After.ExecutionObservations.front();
  EXPECT_EQ(O.PC, Before.Entry);
  EXPECT_EQ(O.Registers[Arg0], Buffer);
  if (X64)
    EXPECT_EQ(O.Registers[Stack], O.SP);
  ASSERT_EQ(O.Memory.size(), 3u);
  EXPECT_EQ(O.Memory[0].Address, Buffer);
  EXPECT_EQ(O.Memory[0].Bytes, std::vector<uint8_t>(8));
  ASSERT_EQ(O.Memory[1].Bytes.size(), 8u);
  EXPECT_EQ(llvm::support::endian::read64le(O.Memory[1].Bytes.data()),
            0x91ab62e5347c2800ULL);
  ASSERT_EQ(O.Memory[2].Bytes.size(), 8u);
  EXPECT_EQ(O.Memory[2].Address, O.SP + (X64 ? 8 : 0));
  EXPECT_EQ(llvm::support::endian::read64le(O.Memory[2].Bytes.data()),
            X64 ? 6u : 8u);
}

TEST_P(AndroidPoll, BionicAndRawUnameShareOnlyTheDeclaredKernelIdentity) {
  selectFixture("identity");
  Options.Android->Memory[0].Bytes.assign(8192, 0xa5);
  for (uint64_t Route : {0, 1, 2}) {
    auto Missing = run("observe_identity", {Buffer, Route});
    ASSERT_EQ(Missing.Stop, ProcessStopReason::UnsupportedService)
        << Missing.Diagnostic;
    EXPECT_NE(Missing.Diagnostic.find("linux_kernel.uname"), std::string::npos);
  }
  Options.LinuxKernel.emplace().Identity = LinuxKernelIdentity{
      "node", "6.6.42-android15-3-fixture", "#1 SMP", "lab"};
  auto R = run("observe_identity", {Buffer, 0});
  ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  ASSERT_EQ(R.ReturnValue, 0u);
  ASSERT_EQ(R.MemorySnapshots.size(), 1u);
  std::vector<uint8_t> Expected(8192, 0xa5);
  auto Field = [&](size_t Offset, size_t Length, llvm::StringRef Text) {
    std::fill_n(Expected.begin() + Offset, Length, 0);
    std::copy(Text.begin(), Text.end(), Expected.begin() + Offset);
  };
  for (size_t Start : {0, 400}) {
    Field(Start, 65, "Linux");
    Field(Start + 65, 65, "node");
    Field(Start + 130, 65, "6.6.42-android15-3-fixture");
    Field(Start + 195, 65, "#1 SMP");
    Field(Start + 260, 65,
          Profile == ProcessProfile::AndroidNativeX64 ? "x86_64" : "aarch64");
    Field(Start + 325, 65, "lab");
  }
  Field(800, 5, "node");
  Field(808, 8, "lab");
  Field(816, 5, "node");
  Field(824, 4, "lab");
  EXPECT_EQ(R.MemorySnapshots[0].Bytes, Expected);
}

TEST_P(AndroidPoll, PrivateFutexMatchesAddressAndBitsetAndWakesOnlyOnce) {
  selectFixture("futex");
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android12_5_10;
  auto R = run("futex_workers", {Buffer});
  ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  ASSERT_EQ(R.ReturnValue, 0u);
  ASSERT_EQ(R.MemorySnapshots.size(), 1u);
  EXPECT_EQ(word(R, 0), 0u);
  EXPECT_EQ(word(R, 1), 77u);
  EXPECT_EQ(word(R, 2), 23u);
  EXPECT_EQ(word(R, 3), 0u);
  EXPECT_EQ(word(R, 4), 77u);
  EXPECT_EQ(word(R, 5), 17u);
}

TEST_P(AndroidPoll, FutexWaitVPreservesCopiedKeysAndIndexAcrossRequeue) {
  selectFixture("futex");
  for (uint64_t Mode : {0, 1, 2}) {
    SCOPED_TRACE(Mode);
    Options.LinuxKernel.emplace().GKI = Mode == 0
                                            ? AndroidGKIKernel::Android14_6_1
                                            : AndroidGKIKernel::Android16_6_12;
    auto R = run("move_waiter", {Buffer, Mode});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.MemorySnapshots.size(), 1u);
    EXPECT_EQ(word(R, 0), Mode == 2 ? 0u : 1u);
    EXPECT_EQ(word(R, 1), 77u);
  }
}

TEST_P(AndroidPoll, FutexWakeOpUsesOldSignedWordAndWakesTwoQueues) {
  selectFixture("futex");
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android13_5_15;
  auto R = run("atomic_wake", {Buffer});
  ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  ASSERT_EQ(R.ReturnValue, 0u);
  ASSERT_EQ(R.MemorySnapshots.size(), 1u);
  for (unsigned Start : {0, 3}) {
    EXPECT_EQ(word(R, Start), 0u);
    EXPECT_EQ(word(R, Start + 1), 77u);
    EXPECT_EQ(word(R, Start + 2), 7u);
  }
}

TEST_P(AndroidPoll, FutexRawAndBionicErrorsFollowSelectedKernel) {
  selectFixture("futex");
  for (auto [K, WaitV, Wait] :
       {std::tuple{AndroidGKIKernel::Android12_5_10, 38u, 38u},
        std::tuple{AndroidGKIKernel::Android15_6_6, 11u, 38u},
        std::tuple{AndroidGKIKernel::Android17_6_18, 11u, 11u}}) {
    SCOPED_TRACE(static_cast<unsigned>(K));
    Options.LinuxKernel.emplace().GKI = K;
    auto R = run("futex_availability", {Buffer});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.MemorySnapshots.size(), 1u);
    EXPECT_EQ(word(R, 0), UINT64_MAX);
    EXPECT_EQ(word(R, 1), WaitV);
    EXPECT_EQ(word(R, 2), uint64_t(0) - WaitV);
    EXPECT_EQ(word(R, 3), UINT64_MAX);
    EXPECT_EQ(word(R, 4), Wait);
    EXPECT_EQ(word(R, 5), uint64_t(0) - Wait);
  }
}

TEST_P(AndroidPoll, FutexTimeoutUsesRelativeMonotonicAndAbsoluteClocks) {
  selectFixture("futex");
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android17_6_18;
  Options.LinuxTime->Clocks[0] = {500, 0};
  auto R = run("futex_timers", {Buffer});
  ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  ASSERT_EQ(R.ReturnValue, 0u);
  ASSERT_EQ(R.MemorySnapshots.size(), 1u);
  EXPECT_EQ(word(R, 0), UINT64_MAX);
  EXPECT_EQ(word(R, 1), 110u);
  EXPECT_EQ(word(R, 2), 7u);
  EXPECT_EQ(word(R, 3), 100u);
  EXPECT_EQ(word(R, 4), 19u);
  EXPECT_EQ(word(R, 5), 100u);
  EXPECT_EQ(word(R, 6), 32u);
  EXPECT_EQ(word(R, 7), 500u);
  EXPECT_EQ(word(R, 8), 41u);
}

TEST_P(AndroidPoll, OriginalImportsAndRawWrappersWaitForSharedReadiness) {
  const char *Names[] = {"poll",        "ppoll",   "epoll_wait",
                         "epoll_pwait", "syscall", "syscall"};
  for (uint64_t Route = 0; Route != 6; ++Route) {
    auto R = run(Route, 0);
    completed(R);
    EXPECT_EQ(word(R, 0), 1u);
    EXPECT_EQ(word(R, 1), 73u);
    EXPECT_EQ(word(R, 2), 100u);
    EXPECT_EQ(word(R, 3), 7u);
    EXPECT_EQ(word(R, 4), 1u);
    EXPECT_EQ(word(R, 5), Route == 2 || Route == 3 || Route == 5
                              ? 0x1234567887654321ULL
                              : 0u);
    EXPECT_EQ(word(R, 7), Route == 4 ? 999993u : 1000000u);
    unsigned Calls = 0;
    for (const auto &C : R.NativeCalls)
      if (C.ThreadID == 1001 && C.Name == Names[Route]) {
        ++Calls;
        EXPECT_EQ(C.Result, 1u);
      }
    EXPECT_EQ(Calls, 1u);
  }
}
TEST_P(AndroidPoll, MissingReadinessIdentifiesTheTCPConnection) {
  Options.LinuxNetwork->Connections[0].ReceiveEvents.clear();
  for (uint64_t Route = 0; Route != 6; ++Route) {
    SCOPED_TRACE(Route);
    auto R = run(Route, 0);
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
    EXPECT_EQ(R.Diagnostic, "socket readiness has no offline observation "
                            "(TCP connection index 0, read readiness)");
    ASSERT_FALSE(R.NativeCalls.empty());
    EXPECT_FALSE(R.NativeCalls.back().Result);
  }
}

TEST_P(AndroidPoll, FortifiedWaitsPreserveTimeoutAndPollOnlyDeclaredEntries) {
  auto &C = Options.LinuxNetwork->Connections[0];
  C.ReceiveEvents.clear();
  C.ReceiveQuietAfterConnectNS = 1000000;
  struct Case {
    uint32_t Count;
    uint64_t Extent;
  };
  for (unsigned UsePPoll : {0u, 1u})
    for (Case Input : {Case{0, 0}, Case{1, 8}, Case{2, uint64_t(1) << 32}}) {
      SCOPED_TRACE(UsePPoll);
      SCOPED_TRACE(Input.Count);
      auto R =
          run("poll_checked", {Buffer, UsePPoll, Input.Count, Input.Extent});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u);
      EXPECT_EQ(word(R, 0), 0u);
      EXPECT_EQ(word(R, 1), 73u);
      EXPECT_EQ(word(R, 2), 100u);
      EXPECT_EQ(word(R, 3), 1000000u);
      EXPECT_EQ(word(R, 4), Input.Count ? 0u : 0xa5a5u);
      EXPECT_EQ(word(R, 5), Input.Count == 2 ? 0u : 0x5a5au);
      EXPECT_EQ(word(R, 6), 0u);
      EXPECT_EQ(word(R, 7), 1000000u);
    }
}

TEST_P(AndroidPoll, TimeoutsPreserveLibcTimespecAndUseVirtualMilliseconds) {
  auto &C = Options.LinuxNetwork->Connections[0];
  C.ReceiveEvents.clear();
  C.ReceiveQuietUntilNS = 2000000;
  for (uint64_t Route = 0; Route != 6; ++Route) {
    auto R = run(Route, 0);
    completed(R);
    EXPECT_EQ(word(R, 0), 0u);
    EXPECT_EQ(word(R, 1), 73u);
    EXPECT_EQ(word(R, 3), 1000000u);
    EXPECT_EQ(word(R, 7), Route == 4 ? 0u : 1000000u);
  }
}
TEST_P(AndroidPoll, StatxAndAccessShareFileObservationsThroughBionic) {
  selectFixture("statx");
  Options.LinuxFiles->Files["/fixture/data"] = {};
  Options.LinuxFiles->Metadata["/fixture/data"] = fileTestMetadata();
  for (auto [Release, NullPath] :
       {std::pair{AndroidGKIKernel::Android15_6_6, 0u},
        {AndroidGKIKernel::Android16_6_12, 1u},
        {AndroidGKIKernel::Android17_6_18, 2u}}) {
    Options.LinuxKernel.emplace().GKI = Release;
    for (uint64_t Bionic : {0u, 1u}) {
      auto R = run("statx_queries", {Bionic, NullPath, 0});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u) << Bionic << " null path " << NullPath;
    }
  }
}

TEST_P(AndroidPoll, RangeAndNanosecondWaitShareRawAndBionicResults) {
  selectFixture("range");
  for (bool Old : {true, false}) {
    Options.LinuxKernel.emplace().GKI = Old ? AndroidGKIKernel::Android13_5_10
                                            : AndroidGKIKernel::Android16_6_12;
    for (uint64_t Bionic : {0u, 1u}) {
      auto R = run("range_queries", {Bionic, Old});
      ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
      EXPECT_EQ(R.ReturnValue, 0u) << Bionic << " old=" << Old;
    }
  }
}

TEST_P(AndroidPoll, EpollFailuresConvertErrnoInTheCallingThread) {
  for (uint64_t Route : {2u, 3u, 5u}) {
    auto R = run(Route, 1);
    completed(R);
    EXPECT_EQ(word(R, 0), UINT64_MAX);
    EXPECT_EQ(word(R, 1), 9u);
  }
}
TEST_P(AndroidPoll, ConnectRelativeSilenceExpiresAtTheGuestDeadline) {
  auto &C = Options.LinuxNetwork->Connections[0];
  C.ReceiveEvents.clear();
  Options.Android->Memory.front().Bytes[4 * sizeof(uint64_t)] = 0xa5;
  Options.Android->ObserveMemoryOnFailure = true;
  for (uint64_t Route : {0u, 1u, 4u}) {
    SCOPED_TRACE(Route);
    C.ReceiveQuietAfterConnectNS = 1000000;
    auto R = run(Route, 0);
    completed(R);
    EXPECT_EQ(word(R, 0), 0u);
    EXPECT_EQ(word(R, 3), 1000000u);
    EXPECT_EQ(word(R, 4), 0u);
    EXPECT_EQ(word(R, 7), Route == 4 ? 0u : 1000000u);

    C.ReceiveQuietAfterConnectNS = 999999;
    auto Short = run(Route, 0);
    ASSERT_EQ(Short.Stop, ProcessStopReason::UnsupportedService);
    EXPECT_EQ(Short.Diagnostic, "socket readiness has no offline observation "
                                "(TCP connection index 0, read readiness), "
                                "receive quiet through 999999 ns elapsed");
    ASSERT_EQ(Short.MemorySnapshots.size(), 1u);
    EXPECT_EQ(word(Short, 4), 0xa5u);
  }
  Options.LinuxTime->AdvanceOnIdle = false;
  auto MissingClock = emulateProcess(Path, Profile, Options);
  ASSERT_FALSE(bool(MissingClock));
  EXPECT_NE(llvm::toString(MissingClock.takeError())
                .find("linux_time.advance_on_idle"),
            std::string::npos);
}
TEST_P(AndroidPoll, ReadVRetainsTheImportedArrayAndOpenDescription) {
  selectFixture("vectors");
  for (unsigned Route = 0; Route != 4; ++Route) {
    SCOPED_TRACE(Route);
    auto R = run("vector_wait", {Buffer, Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.MemorySnapshots.size(), 1u);
    EXPECT_EQ(word(R, 0), 8u);
    EXPECT_EQ(word(R, 1), 74u);
    EXPECT_EQ(word(R, 2), 0x667788u);
    EXPECT_EQ(word(R, 3), 0x1122334455u);
    EXPECT_EQ(word(R, 4), 99u);
    EXPECT_EQ(word(R, 5), 0u);
    EXPECT_EQ(word(R, 6), 37u);
  }
}

TEST_P(AndroidPoll, VectorSocketsPreserveOfflineTransferAndPacketBoundaries) {
  selectFixture("vectors");
  auto &C = Options.LinuxNetwork->Connections.front();
  C.ExpectedSend = {'H', 'i', '!'};
  C.ReceiveEvents = {{{1, 2, 3, 4}, 0, 3, 7}, {{9}, 0, 3, 11}};
  LinuxDatagramConnection D;
  D.Peer = C.Peer;
  D.ExpectedSend = {C.ExpectedSend};
  D.ReceiveEvents = {{{1, 2, 3, 4, 5, 6, 7}, 0, 1, 7}, {{9}, 0, 1, 11}};
  Options.LinuxNetwork->DatagramConnections = {D};
  for (unsigned Datagram = 0; Datagram != 2; ++Datagram) {
    SCOPED_TRACE(Datagram);
    auto R = run("vector_socket", {Buffer, Datagram});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.MemorySnapshots.size(), 1u);
    EXPECT_EQ(word(R, 0), Datagram ? 5u : 4u);
    EXPECT_EQ(word(R, 1), 0u);
    EXPECT_EQ(word(R, 2), 0x0201u);
    EXPECT_EQ(word(R, 3), Datagram ? 0x050403u : 0x0403u);
    EXPECT_EQ(word(R, 4), 9u);
    EXPECT_EQ(word(R, 5), 1u);
  }
}

TEST_P(AndroidPoll, TimerFDUsesOneDeadlineAcrossReadAndReadinessWaits) {
  for (unsigned Route = 0; Route != 4; ++Route) {
    SCOPED_TRACE(Route);
    auto R = run("timer_wait", {Buffer, Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    EXPECT_EQ(word(R, 0), 100u);
    EXPECT_EQ(word(R, 1), 17u);
    EXPECT_EQ(word(R, 2), 1u);
    EXPECT_EQ(word(R, 3), 4u);
    EXPECT_EQ(word(R, 4), 1u);
  }
}
TEST_P(AndroidPoll, EventFDCoheresAcrossBionicSyscallsAndReadiness) {
  auto R = run("event_counter", {Buffer});
  ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
  ASSERT_EQ(R.ReturnValue, 0u);
  EXPECT_EQ(word(R, 0), UINT64_MAX - 1);
  EXPECT_EQ(word(R, 1), 1u);
}
TEST_P(AndroidPoll, ThreadPidfdSignalsReapingBeforeJoinAcrossAllWaitSets) {
  Options.LinuxSignals.emplace().InitialMask = 1u << 9;
  for (unsigned Route = 0; Route != 3; ++Route) {
    SCOPED_TRACE(Route);
    Options.LinuxKernel.emplace().GKI = Route == 1
                                            ? AndroidGKIKernel::Android17_6_18
                                            : AndroidGKIKernel::Android16_6_12;
    auto R = run("pidfd_wait", {Buffer, Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.MemorySnapshots.size(), 1u);
    EXPECT_EQ(word(R, 0), 1001u);
    EXPECT_EQ(word(R, 1), 37u);
    EXPECT_EQ(word(R, 2), 100u);
    EXPECT_EQ(word(R, 3), 1000000u);
  }
}
TEST_P(AndroidPoll, SharedPipeWaitsKeepTheOpenEndAndWakeOnLastPeerClose) {
  for (unsigned Route = 0; Route != 6; ++Route) {
    SCOPED_TRACE(Route);
    Options.LinuxKernel.emplace().GKI = Route & 1
                                            ? AndroidGKIKernel::Android12_5_10
                                            : AndroidGKIKernel::Android16_6_12;
    auto R = run("pipe_wait", {Buffer, Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    ASSERT_EQ(R.MemorySnapshots.size(), 1u);
    EXPECT_EQ(word(R, 3), 51u);
    EXPECT_EQ(word(R, 0), Route < 2 ? 8u : 1u);
    if (Route < 2) {
      EXPECT_EQ(word(R, 1), 79u);
      EXPECT_EQ(word(R, 4), 33u);
    } else if (Route == 3) {
      // The waiter may run between write and the final close.
      EXPECT_TRUE(word(R, 1) == 1 || word(R, 1) == 17);
      EXPECT_EQ(word(R, 2), 0x1234567887654321ULL);
    } else {
      EXPECT_EQ(word(R, 1), Route == 2 ? 16u : 8u);
    }
  }
}

TEST_P(AndroidPoll, EventFDWaitRetainsDescriptionAndCopiedWriteValue) {
  for (unsigned Route = 0; Route != 6; ++Route) {
    SCOPED_TRACE(Route);
    auto R = run("event_wait", {Buffer, Route});
    ASSERT_EQ(R.Stop, ProcessStopReason::Returned) << R.Diagnostic;
    ASSERT_EQ(R.ReturnValue, 0u);
    EXPECT_EQ(word(R, 0), Route < 2 ? 8u : Route < 4 ? 0u : 1u);
    EXPECT_EQ(word(R, 2), 73u);
    EXPECT_EQ(word(R, 3), 42u);
    EXPECT_EQ(word(R, 4), 777u);
    if (Route == 0 || Route == 2)
      EXPECT_EQ(word(R, 1), 9u);
    else {
      EXPECT_EQ(word(R, 8), 9u);
      if (Route < 4)
        EXPECT_EQ(word(R, 6), UINT64_MAX - 1);
      else
        EXPECT_EQ(word(R, 1), 1u);
    }
    if (Route == 5)
      EXPECT_EQ(word(R, 5), 0x1234567887654321ULL);
  }
}
INSTANTIATE_TEST_SUITE_P(Backends, AndroidPoll, androidServiceInputs());
} // namespace
} // namespace neverd::emulation
