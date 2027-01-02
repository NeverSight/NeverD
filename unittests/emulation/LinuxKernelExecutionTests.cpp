//===- LinuxKernelExecutionTests.cpp - Checked kernel calls ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../lib/loader/AArch64LinuxKallsyms.h"
#include "HvfTestPolicy.h"
#include "gtest/gtest.h"
#include "os/linux/supervisor/LinuxKernelImage.h"
#include "os/linux/supervisor/LinuxModuleDependencies.h"

#include "neverd/emulation/ExecutionConfiguration.h"
#include "neverd/emulation/ExecutionRunFactory.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/ELF/ELFLoader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/JSON.h"

#include <set>
#include <tuple>

namespace neverd::emulation {
namespace {
using namespace linux_supervisor;
using namespace llvm::support::endian;
using namespace llvm::ELF;
using Reason = ExecutionRunReason;

struct Profile {
  const char *Name;
  ExecutionBackendKind Backend;
  GuestArchitecture ISA;
};
constexpr Profile Profiles[] = {
#define NEVERD_USER_PROFILE(Name, Backend, ISA, Contract)                      \
  {#Name, ExecutionBackendKind::Backend, GuestArchitecture::ISA},
#include "UserExecutionCases.def"
#undef NEVERD_USER_PROFILE
};
void PrintTo(const Profile &P, std::ostream *OS) { *OS << P.Name; }

class LinuxKernelExecution : public testing::TestWithParam<Profile> {
protected:
  std::filesystem::path Prefix;
  bool X64;
  IntegerCallingConvention ABI;
  void SetUp() override {
#ifndef NEVERD_KERNEL_FIXTURE_DIR
    GTEST_SKIP() << "Clang and ld.lld kernel fixtures unavailable";
#else
    X64 = GetParam().ISA == GuestArchitecture::X64;
    const bool I386 = GetParam().ISA == GuestArchitecture::X86;
    ABI = I386  ? IntegerCallingConvention::LinuxKernelI386
          : X64 ? IntegerCallingConvention::SysVAMD64
                : IntegerCallingConvention::AAPCS64;
    Prefix =
        std::filesystem::path(NEVERD_KERNEL_FIXTURE_DIR) / (I386  ? "I386-"
                                                            : X64 ? "X64-"
                                                                  : "AArch64-");
    ExecutionConfiguration Config;
    Config.Backend = GetParam().Backend;
    Config.Architecture = GetParam().ISA;
    Config.Contract = I386  ? ExecutionContract::Software
                      : X64 ? ExecutionContract::CheckedX64
                            : ExecutionContract::CheckedAArch64;
    auto Probe = probeExecutionBackend(Config);
    ASSERT_TRUE(bool(Probe)) << llvm::toString(Probe.takeError());
    if (Probe->Availability != BackendAvailability::Available) {
      if (requireHvf(Config.Backend, Config.Architecture))
        FAIL() << Probe->Reason;
      GTEST_SKIP() << Probe->Reason;
    }
#endif
  }
  std::shared_ptr<modules::ModuleSet> catalogue(const char *Suffix) const {
    modules::ModuleOptions O;
    auto File = Prefix;
    File += Suffix;
    O.Modules.push_back({"kernel", File, {}, modules::LoadPolicy::Lazy});
    if (llvm::StringRef(Suffix).starts_with("linked-heap-")) {
      O.Modules.push_back({"provider",
                           Prefix.string() + "linked-heap.elf",
                           {},
                           modules::LoadPolicy::Lazy});
      O.Modules.push_back({"heap_helper",
                           Prefix.string() + "linked-heap-valid.ko",
                           {},
                           modules::LoadPolicy::Lazy});
    }
    if (llvm::StringRef(Suffix).starts_with("linked-bus-")) {
      O.Modules.push_back({"provider",
                           Prefix.string() + "linked-bus.elf",
                           {},
                           modules::LoadPolicy::Lazy});
      O.Modules.push_back(
          {"other",
           Prefix.string() + (GetParam().ISA == GuestArchitecture::X86
                                  ? "linked-O2.elf"
                                  : "linked.elf"),
           {},
           modules::LoadPolicy::Lazy});
    }
    if (X64 && llvm::StringRef(Suffix) == "percpu.ko")
      O.Modules.push_back({"provider",
                           Prefix.string() + "percpu.elf",
                           {},
                           modules::LoadPolicy::Lazy});
    if (llvm::StringRef(Suffix) == "lifecycle-3.ko") {
      O.Modules.push_back({"life_base",
                           Prefix.string() + "lifecycle-1.ko",
                           {},
                           modules::LoadPolicy::Lazy});
      O.Modules.push_back({"life_bridge",
                           Prefix.string() + "lifecycle-2.ko",
                           {},
                           modules::LoadPolicy::Lazy});
    }
    if (llvm::StringRef(Suffix) == "shared-user.ko")
      O.Modules.push_back({"guest_provider",
                           Prefix.string() + "shared-provider.ko",
                           {},
                           modules::LoadPolicy::Lazy});
    if (llvm::StringRef(Suffix) == "leaf.ko") {
      O.Modules.push_back({"bridge",
                           Prefix.string() + "bridge.ko",
                           {},
                           modules::LoadPolicy::Lazy});
      O.Modules.push_back({"guest_consumer",
                           Prefix.string() + "bridge.ko",
                           {},
                           modules::LoadPolicy::Lazy});
      O.Modules.push_back({"unused",
                           Prefix.string() + "never-open-this-file.ko",
                           {},
                           modules::LoadPolicy::Lazy});
      O.Modules.push_back({"empty",
                           Prefix.string() + "consumer.ko",
                           {},
                           modules::LoadPolicy::Lazy});
    }
    if (llvm::StringRef(Suffix) == "leaf.ko" ||
        llvm::StringRef(Suffix) == "consumer.ko" ||
        llvm::StringRef(Suffix) == "mismatch.ko") {
      O.Modules.push_back(
          {"provider",
           Prefix.string() + (GetParam().ISA == GuestArchitecture::X86
                                  ? "linked-O2.elf"
                                  : "linked.elf"),
           {},
           modules::LoadPolicy::Lazy});
      const auto Other = Prefix.parent_path() /
                         (X64 ? "AArch64-linked.elf" : "X64-linked.elf");
      O.Modules.push_back({"other", Other, {}, modules::LoadPolicy::Lazy});
    }
    return llvm::cantFail(modules::ModuleSet::create(std::move(O)));
  }
  llvm::Expected<ExecutionRunFactoryResult>
  create(const char *Suffix, llvm::StringRef Fields,
         llvm::StringRef Options = "{}") const {
    auto JSON =
        (llvm::Twine(
             R"({"environment":{"kind":"linux-kernel","module_id":"kernel","cpu":{"backend":")") +
         executionBackendName(GetParam().Backend) + R"("})" + Fields +
         R"(},"run":)" + Options + "}")
            .str();
    auto I = executionCreationFromJSON(JSON);
    if (!I)
      return I.takeError();
    return createLinuxKernelExecution(std::move(*I), catalogue(Suffix));
  }
  uint64_t symbol(ExecutionRun &R, const char *Name) const {
    auto Sym = R.modules().lookupSymbol("kernel", Name);
    if (!Sym) {
      ADD_FAILURE() << llvm::toString(Sym.takeError());
      return 0;
    }
    EXPECT_TRUE(Sym->has_value()) << Name;
    return Sym->value_or(0);
  }
  void writeGuestWord(uint8_t *At, uint64_t Value) const {
    if (GetParam().ISA == GuestArchitecture::X86)
      write32le(At, uint32_t(Value));
    else
      write64le(At, Value);
  }
  uint64_t word(ExecutionRun &R, uint64_t Address) const {
    const bool I386 = GetParam().ISA == GuestArchitecture::X86;
    auto Data = R.readMemory(Address, I386 ? 4 : 8);
    if (!Data) {
      ADD_FAILURE() << llvm::toString(Data.takeError());
      return 0;
    }
    return I386 ? read32le(Data->data()) : read64le(Data->data());
  }
  llvm::json::Value report(const ExecutionRunFactoryResult &R) const {
    return llvm::cantFail(
        llvm::json::parse(llvm::cantFail(R.InspectEnvironment())));
  }
  void checkDependencyLifecycle();
  void checkDependencyDrivers();
  void checkSharedImports();
  void checkLinkedBus();
  void checkBusUnwind();
  void checkBusArguments();
  void checkUSBSelection();
  void checkKernelNumbers();
  void checkKernelTokens();
  void checkRWSemTransitions();
  void checkKernelScan();
  void checkUserBuffer();
  void checkUSBControl();
  void checkRegisterTransfers();
  void checkI2C();
  void checkSMBusFrames();
  void checkSMBusBuffers();
  void checkEmbeddedOwner();
  void checkPowerAndBusRegistrations();
  void checkTextSearch();
  void checkModuleRequests();
  void checkAddressNotifiers();
  void checkBluetoothLog();
  void checkReadOnlyBus();
  void checkDriverFieldWidth();
  void checkFirmwarePolicy();
  void checkAccessories();
  void checkIdleUSBRequest();
  void checkSeqFile();
  void checkSeqFileRefusals();
  void checkMutexInit();
  void checkMutexOwner();
  void checkNestedMutex();
  void checkMutexRefusals();
  void checkPacketAllocations();
  void checkPacketPurge();
  void checkPacketRelease();
  void checkReceivePackets();
  void checkPacketCursors();
  void checkPacketCopy();
  void checkPacketAttributes();
  void checkPacketCursorRefusals();
  void checkPacketQueues();
  void checkPacketQueueRefusals();
  void checkRCURead();
  void checkWaitEvent();
  void checkWaitResume();
  void checkTimedWait();
  void checkWaitQueueRefusals();
  void checkCompletionCounts();
  void checkCompletionTimeouts();
  void checkCompletionRefusals();
  void checkPlainSpinlocks();
  void checkSpinlockIRQs();
  void checkSpinlockEntry();
  void checkSpinlockRefusals();
  void checkRWLockIRQs();
  void checkRWLocks();
  void checkACPIBus();
  void checkRandomBytes();
  void checkBitmapWeights();
  void checkBitmapText();
  void checkBitmapFind();
  void checkRWSem();
  void checkKernelThread();
  void checkTraceReferences();
  void checkKernelWarnings();
  void checkTaint();
  void checkLockdown();
  void checkTargetFabrics();
  void checkIRQActions();
  void checkIRQDomains();
  void checkTimerWheel();
  void checkDynamicDebug();
  void checkManagedDevice();
  void checkDeviceEmit();
  void checkDeviceProbeErrors();
  void checkNetworkLogs();
  void checkSupplies();
  void checkRegulators();
  void checkRuntimePM();
  void checkResets();
  void checkClocks();
  void checkCarrier();
  void checkDeviceRefs();
  void checkDMABuffers();
  void checkDMAMasks();
  void checkPCIRegions();
  void checkPCIEnable();
  void checkPCICapabilities();
  void checkPCIWholeBAR();
  void checkPCIMappings();
  void checkPCIConfig();
  void checkGPIO();
  void checkTreeCells();
  void checkTreeStrings();
  void checkTreeOutputs();
  void checkDeviceErrors();
  void checkDelays();
  void checkTimeouts();
  void checkInterruptibleSleep();
  void checkScheduleTask();
  void checkDelayMismatch();
  void checkCalendar();
  void checkFixedTime();
  void checkDeviceNames();
  void checkRateLimit();
  void checkTimeErrors();
  void checkRoundedJiffies();
  void checkModuleParameters();
  void checkEmptyDeviceWalk();
  void checkMissingSymbols();
  void checkSimpleLED();
  void checkSerial();
  std::string serialRegistration(unsigned Mode, unsigned Layout,
                                 unsigned Fail = 0, bool Heap = true);
  void checkTTYDriverLifetime();
  void checkTTYDriverFailures();
  void checkTTYDriverBaud();
  std::string serialCore(unsigned Mode, unsigned Fail = 0);
  void checkUSBSerialArray();
  void checkUSBSerialMemberCannotRegisterTwice();
  void checkUSBSerialCore();
  void checkUSBSerialDetach();
  void checkUSBSerialOwnership();
  void checkPlatformDelete();
  void checkCPUID();
  void checkX86CPUIds();
  void checkBitmapImports();
  void checkStringLengths();
  void checkAttributeCopies();
  void checkListUpdates();
  void checkBrokenLists();
  void checkIdleTimers();
  void checkPCIFiles();
  void checkDirectories();
  void checkPlatformDevice();
  void checkPlatformRegistrations();
  void checkSlabCache();
  void checkACPIWalk();
  void checkBacklight();
  void checkACPIMatches();
  void checkDRMDevice();
  void checkClassDevices();
  void checkCharacterNumbers();
  void checkCharacterRanges();
  void checkIdleTeardown();
  void checkMemoryPages();
  void checkNodeHeap();
  void checkBitmapStorage();
  void checkKvmemdup();
  void checkHeapResize();
  void checkKvmallocFallback();
  void checkVirtualHeap();
  void checkLargeHeap();
  void checkACPITables();
  void checkIdleQueues();
  void checkPendingWork();
  void checkFlushWork();
  void checkDeferredMismatch();
  void checkDeferredConfig();
  void checkDelayedWork();
  void checkOwnedWork();
  void checkIdleQueueWork();
  void checkDiskResources();
  void checkDiskRelease();
  void checkQueueArguments();
  void checkEmptyIDR();
  void checkISCSITransport();
  void checkTransportHandles(bool SAS);
  void checkBottomHalves();
  void checkBottomHalfLocks();
  void checkNetlinkNotifier();
  void checkInlineIDs();
  void checkEmptyXArrays();
  void checkDisabledDebugFS();
  void checkDebugFSErrors();
  void checkWMIGuids();
  void checkVAFormat();
  void checkSysfsLinks();
  void checkEmptyPCIInventory();
  void checkVMBusInitialization();
  void checkReschedulePolicy();
  void checkBusNotifier();
  void checkBadBusNotifier();
  void checkDMIQueries();
  void checkDMICallbacks();
  void checkDMIValidation();
  void checkPortIO();
  void checkPortReservations();
  void checkPlatformPorts();
  void checkGenericNetlink();
  void checkPlatformName();
  void checkPlatformAddedPrefix();
  void checkPendingPointers();
  void checkIOMappings();
  void checkFirmwareCallbacks();
  void checkFirmwareBuffers();
  void checkFirmwareRequests();
  void checkFirmwareRelease();
  void checkFirmwareLifetime();
  void checkFirmwareFailures();
  void checkFirmwareInputs();
  void convert(ExecutionRun &R, const char *Name, llvm::StringRef Text,
               unsigned Base, int Status, unsigned Width, uint64_t Value) {
    SCOPED_TRACE(Name);
    SCOPED_TRACE(Text.str());
    GuestInvocationRequest Call;
    Call.Entry = symbol(R, Name);
    Call.ABI = ABI;
    std::vector<uint8_t> Input(Text.begin(), Text.end());
    Input.push_back(0);
    std::vector<uint8_t> Expected(16, 0xa5);
    Call.Buffers = {{Input.size(), Input, false},
                    {Expected.size(), Expected, true}};
    Call.Arguments = {{0, 0}};
    if (llvm::StringRef(Name) != "parse_kstrtobool")
      Call.Arguments.push_back({Base, {}});
    Call.Arguments.push_back({3, 1});
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Result = llvm::cantFail(R.run());
    ASSERT_TRUE(Result.Invocation) << Result.Diagnostic;
    EXPECT_EQ(int32_t(Result.Invocation->Value), Status);
    ASSERT_EQ(Result.Invocation->Buffers.size(), 2u);
    EXPECT_TRUE(Result.Invocation->Buffers[0].Bytes.empty());
    if (!Status)
      for (unsigned I = 0; I != Width; ++I)
        Expected[3 + I] = uint8_t(Value >> (8 * I));
    EXPECT_EQ(Result.Invocation->Buffers[1].Bytes, Expected);
  }
};

class LinuxI386Execution : public LinuxKernelExecution {};

TEST_P(LinuxKernelExecution,
       InitializationInvocationAndCleanupShareOneInstance) {
  for (const char *Suffix : {"O0.ko", "O2.ko"}) {
    SCOPED_TRACE(Suffix);
    auto Scene = create(
        Suffix, R"(,"symbol":"init_module","monotonic_ns":7,"cleanup":true)",
        R"({"pause_stages":["loaded","returned","cleaned"],"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto Loaded = llvm::cantFail(R.run());
    ASSERT_EQ(Loaded.Reason, Reason::Stage) << Loaded.Diagnostic;
    EXPECT_EQ(Loaded.Stage, "loaded");
    EXPECT_EQ(llvm::cantFail(R.inspect()).Instructions, 0u);
    const auto State = symbol(R, "guest_state");
    const auto Entry = symbol(R, "init_module");
    const auto Descriptor = symbol(R, "__this_module");
    EXPECT_EQ(word(R, State), 35u);
    EXPECT_EQ(word(R, Descriptor), Entry);
    EXPECT_EQ(word(R, Descriptor + 8), symbol(R, "cleanup_module"));
    auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
    EXPECT_TRUE(llvm::cantFail(Space->canAccess(Entry, 1, Execute)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Entry, 1, Write)));
    EXPECT_TRUE(llvm::cantFail(Space->canAccess(State, 8, Write)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(State, 1, Execute)));
    EXPECT_FALSE(
        llvm::cantFail(Space->canAccess(State, 1, Read | UserAccessible)));
    ASSERT_EQ(llvm::toString(R.resume()), "");
    auto Initialized = llvm::cantFail(R.run());
    ASSERT_EQ(Initialized.Reason, Reason::Stage) << Initialized.Diagnostic;
    ASSERT_EQ(Initialized.Stage, "returned");
    const auto Before = llvm::cantFail(R.inspect()).Instructions;
    EXPECT_GT(Before, 0u);
    EXPECT_EQ(word(R, State), 42u);
    auto Observation = report(*Scene);
    const auto *O = Observation.getAsObject();
    ASSERT_TRUE(O && O->getObject("kernel_calls"));
    EXPECT_EQ(O->getInteger("init_status"), 0);
    EXPECT_EQ(O->getBoolean("cleanup_returned"), false);
    EXPECT_EQ(O->getObject("kernel_calls")->getString("ktime_get_ns"), "0x1");

    GuestInvocationRequest Call;
    Call.Entry = symbol(R, "guest_add");
    Call.Arguments = {{9, {}}, {7, {}}};
    Call.ABI = IntegerCallingConvention::Win64;
    EXPECT_NE(llvm::toString(R.invoke(Call)), "");
    Call.ABI = IntegerCallingConvention::LinuxKernelI386CDecl;
    EXPECT_NE(llvm::toString(R.invoke(Call)), "");
    Call.ABI = ABI;
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Result = llvm::cantFail(R.run());
    ASSERT_TRUE(Result.Invocation) << Result.Diagnostic;
    EXPECT_EQ(Result.Invocation->Value, 58u);
    EXPECT_GT(llvm::cantFail(R.inspect()).Instructions, Before);

    Call.Entry = symbol(R, "guest_move");
    Call.Buffers = {{8, {1, 2, 3, 4, 5, 6, 7, 8}, true}};
    Call.Arguments = {{2, 0}, {0, 0}, {6, {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Moved = llvm::cantFail(R.run());
    ASSERT_TRUE(Moved.Invocation) << Moved.Diagnostic;
    EXPECT_EQ(Moved.Invocation->Value, 6u);
    ASSERT_EQ(Moved.Invocation->Buffers.size(), 1u);
    EXPECT_EQ(Moved.Invocation->Buffers[0].Bytes,
              std::vector<uint8_t>({1, 2, 1, 2, 3, 4, 5, 6}));
    ASSERT_EQ(llvm::toString(R.resume()), "");
    auto Cleaned = llvm::cantFail(R.run());
    ASSERT_EQ(Cleaned.Stage, "cleaned") << Cleaned.Diagnostic;
    EXPECT_EQ(word(R, State), 123u);
    EXPECT_EQ(report(*Scene).getAsObject()->getBoolean("cleanup_returned"),
              true);
    EXPECT_NE(llvm::toString(R.invoke(Call)), "");
    ASSERT_EQ(llvm::toString(R.resume()), "");
    EXPECT_EQ(llvm::cantFail(R.run()).Reason, Reason::Completed);
  }
}

TEST_P(LinuxKernelExecution, IntegerHelpersRetainWidthAndErrnoPrecedence) {
  auto Scene =
      create("parse.ko",
             R"(,"heap":{"size":4096,"fill":85},"symbol":"check_duplicate")",
             R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
  convert(R, "parse_kstrtoull", "+0XffffffffFFFFFFFF\n", 0, 0, 8, UINT64_MAX);
  convert(R, "parse_kstrtoll", "-9223372036854775808", 10, 0, 8, 1ULL << 63);
  convert(R, "parse__kstrtol", "-011", 0, 0, 8, uint64_t(-9));
  convert(R, "parse__kstrtoul", "010", 10, 0, 8, 10);
  convert(R, "parse_kstrtouint", "0xfffffffe", 16, 0, 4, UINT32_MAX - 1);
  convert(R, "parse_kstrtoint", "-2147483648", 0, 0, 4, 0x80000000);
  convert(R, "parse_kstrtou16", "ffff", 16, 0, 2, 65535);
  convert(R, "parse_kstrtos16", "-0x8000", 16, 0, 2, 32768);
  convert(R, "parse_kstrtou8", "11111111", 2, 0, 1, 255);
  convert(R, "parse_kstrtos8", "-128", 0, 0, 1, 128);
  convert(R, "parse_kstrtos8", "-129", 0, -34, 1, 0);
  convert(R, "parse_kstrtou8", "256x", 0, -22, 1, 0);
  convert(R, "parse_kstrtou8", "18446744073709551616x", 10, -34, 1, 0);
  convert(R, "parse_kstrtoll", "9223372036854775808", 10, -34, 8, 0);
  convert(R, "parse_kstrtoll", "-9223372036854775809", 10, -34, 8, 0);
  for (auto S : {"", "-", "+", "-0", " 1", "2 ", "2\n\n", "0x", "0x0x1", "09",
                 "0b10", "++1", "+-1"})
    convert(R, "parse_kstrtoull", S, 0, -22, 8, 0);
  ASSERT_EQ(llvm::toString(R.resume()), "");
  auto E = llvm::cantFail(R.run());
  ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
  auto Snapshot = report(*Scene);
  const auto *O = Snapshot.getAsObject();
  EXPECT_EQ(O->getString("return_value"), "0x1D");
  ASSERT_NE(O->getObject("kernel_calls"), nullptr);
  EXPECT_EQ(O->getObject("kernel_calls")->getString("kmemdup_noprof"), "0x1");
}

TEST_P(LinuxKernelExecution, BooleanPrefixesUseTheSelectedGKI) {
  struct Case {
    const char *Label;
    int Truth, Enable;
  };
  for (auto [Label, Truth, Enable] :
       {Case{"android12-5.10", -22, -22}, Case{"android13-5.10", -22, -22},
        Case{"android13-5.15", -22, -22}, Case{"android14-5.15", -22, -22},
        Case{"android14-6.1", 0, -22}, Case{"android15-6.6", 0, -22},
        Case{"android16-6.12", 0, -22}, Case{"android17-6.18", 0, 0}}) {
    SCOPED_TRACE(Label);
    auto Fields = (llvm::Twine(R"(,"gki":")") + Label + "\"").str();
    auto Scene = create("parse.ko", Fields, R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getString("gki"), Label);
    for (auto S : {"yes", "Y", "1a", "oN"})
      convert(R, "parse_kstrtobool", S, 0, 0, 1, 1);
    for (auto S : {"N", "0x1", "of", "OFF"})
      convert(R, "parse_kstrtobool", S, 0, 0, 1, 0);
    for (auto S : {"o", "", " OFF", "2"})
      convert(R, "parse_kstrtobool", S, 0, -22, 1, 0);
    convert(R, "parse_kstrtobool", "TRUE", 0, Truth, 1, 1);
    convert(R, "parse_kstrtobool", "f", 0, Truth, 1, 0);
    convert(R, "parse_kstrtobool", "E", 0, Enable, 1, 1);
    convert(R, "parse_kstrtobool", "disabled", 0, Enable, 1, 0);
  }
  for (auto [Mode, Truth, Enable] :
       {Case{"basic", -22, -22}, Case{"true-false", 0, -22},
        Case{"enable-disable", 0, 0}}) {
    auto Fields = (llvm::Twine(R"(,"kstrtobool":")") + Mode + "\"").str();
    auto Scene = create("parse.ko", Fields, R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    auto Snapshot = report(*Scene);
    EXPECT_FALSE(Snapshot.getAsObject()->get("gki"));
    EXPECT_EQ(Snapshot.getAsObject()->getString("kstrtobool"), Mode);
    convert(R, "parse_kstrtobool", "true", 0, Truth, 1, 1);
    convert(R, "parse_kstrtobool", "Disable", 0, Enable, 1, 0);
  }
  for (auto Fields : {R"(,"gki":"android18-7.0")", R"(,"gki":1)",
                      R"(,"kstrtobool":"unknown")", R"(,"kstrtobool":null)",
                      R"(,"gki":"android16-6.12","kstrtobool":"basic")"}) {
    auto Bad = create("parse.ko", Fields);
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, ConversionReadsStopAtTheRequiredByte) {
  auto Scene = create("parse.ko", "", R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
  constexpr uint64_t End = StackBase + StackBytes;
  GuestInvocationRequest Call;
  Call.Entry = symbol(R, "parse_kstrtobool");
  Call.ABI = ABI;
  // A one-byte prefix in the last readable byte needs no NUL or lookahead.
  ASSERT_EQ(llvm::toString(R.writeMemory(End - 1, {'Y'})), "");
  Call.Arguments = {{End - 1, {}}, {StackBase, {}}};
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Result = llvm::cantFail(R.run());
  ASSERT_TRUE(Result.Invocation) << Result.Diagnostic;
  EXPECT_EQ(Result.Invocation->Value, 0u);
  EXPECT_EQ(word(R, StackBase), 1u);
  EXPECT_EQ(report(*Scene).getAsObject()->getString("helper_bytes"), "0x2");
  Call.Arguments = {{0, {}}, {0, {}}};
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Null = llvm::cantFail(R.run());
  ASSERT_TRUE(Null.Invocation) << Null.Diagnostic;
  EXPECT_EQ(int32_t(Null.Invocation->Value), -22);
  ASSERT_EQ(llvm::toString(R.writeMemory(End - 1, {'T'})), "");
  Call.Arguments = {{End - 1, {}}, {StackBase, {}}};
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Stop = llvm::cantFail(R.run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("explicit gki"), std::string::npos);
}

TEST_P(LinuxKernelExecution, FailedInitializationSkipsCleanup) {
  auto Scene = create(
      "O2.ko", R"(,"symbol":"init_module","monotonic_ns":0,"cleanup":true)");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto E = llvm::cantFail(Scene->Run->run());
  ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
  auto Snapshot = report(*Scene);
  EXPECT_EQ(Snapshot.getAsObject()->getInteger("init_status"), -22);
  EXPECT_EQ(Snapshot.getAsObject()->getBoolean("cleanup_returned"), false);
  EXPECT_EQ(word(*Scene->Run, symbol(*Scene->Run, "guest_state")), 35u);
}

TEST_P(LinuxKernelExecution, LinkedHeapPreservesKernelExports) {
  const std::string Kernel =
      R"(,"kernel_id":"provider","symbol":"init_module")";
  const std::string Heap =
      R"(,"heap":{"size":4096,"fill":165,)"
      R"("kmalloc_caches":[{"offset":8,"size":64}],"linked_imports":{)";
  const std::string Functions = R"(["__kmalloc","kmalloc_trace","kfree"])";
  const auto Fields = Kernel + R"(,"resolve_dependencies":true)" + Heap +
                      R"("heap_helper":)" + Functions + "}}";
  auto Scene = create("linked-heap-client.ko", Fields);
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &Run = *Scene->Run;
  auto Done = llvm::cantFail(Run.run());
  ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
  auto Snapshot = report(*Scene);
  const auto &O = *Snapshot.getAsObject();
  EXPECT_EQ(O.getInteger("init_status"), 0xA508);
  EXPECT_FALSE(O.get("declared_imports"));
  EXPECT_EQ(O.getString("checked_versions"), "0x5");
  auto *Deps = O.getArray("dependencies");
  ASSERT_TRUE(Deps && Deps->size() == 1 && Deps->front().getAsObject());
  auto *Imports = Deps->front().getAsObject()->getObject("declared_imports");
  ASSERT_TRUE(Imports);
  for (auto *Name : {"__kmalloc", "kmalloc_trace", "kfree", "kmalloc_caches"}) {
    auto Real = llvm::cantFail(Run.modules().lookupExport("provider", Name));
    auto *Decl = Imports->getObject(Name);
    ASSERT_TRUE(Real && Decl);
    EXPECT_NE(Decl->getString("address"),
              "0x" + llvm::utohexstr(Real->Address));
  }
  auto *Usage = O.getObject("heap");
  ASSERT_TRUE(Usage);
  EXPECT_EQ(Usage->getString("allocations"), "0x2");
  EXPECT_EQ(Usage->getString("frees"), "0x2");
  EXPECT_EQ(Usage->getString("live"), "0x0");

  const auto Select = Heap + R"("kernel":)" + Functions + "}}";
  auto Reject = [&](const char *File, const std::string &Input,
                    llvm::StringRef Why) {
    auto Bad = create(File, Input);
    ASSERT_FALSE(bool(Bad)) << File << Input;
    const auto Message = llvm::toString(Bad.takeError());
    EXPECT_NE(Message.find(Why.str()), std::string::npos) << Message;
  };
  Reject("linked-heap-valid.ko", Select, "requires kernel_id");
  Reject("linked-heap-valid.ko",
         Kernel + Heap + R"("other":)" + Functions + "}}",
         "unknown heap.linked_imports module");
  Reject("linked-heap-valid.ko", Kernel + Heap + R"("kernel":["kfree"]}})",
         "requires a linked cache allocation call");
  Reject("linked-heap-mismatch.ko", Kernel + Select, "version mismatch");
  Reject("linked-heap-address.ko", Kernel + Select, "requires direct calls");
}

TEST_P(LinuxKernelExecution, DriverRegistrationUsesLinkedKernel) {
  checkLinkedBus();
}

void LinuxKernelExecution::checkLinkedBus() {
  const std::string Options =
      R"(,"kernel_id":"provider","symbol":"init_module","cleanup":true)";
  const std::string Records =
      R"(,"driver_registrations":[{"bus":"platform","driver":"sensor","errno":)";
  // Without a record the exported registration routine itself returns -11.
  for (int Error : {11, 0, 19}) {
    SCOPED_TRACE(Error);
    const bool Observe = Error != 11;
    auto Fields = Options;
    if (Observe)
      Fields += Records + std::to_string(Error) + "}]";
    auto Scene = create("linked-bus-valid.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    const auto Counter =
        llvm::cantFail(Run.modules().lookupSymbol("provider", "calls"));
    ASSERT_TRUE(Counter);
    EXPECT_EQ(word(Run, *Counter), 0u);
    EXPECT_EQ(word(Run, symbol(Run, "sensor")), 17u);
    auto Done = llvm::cantFail(Run.run());
    ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
    EXPECT_EQ(word(Run, *Counter), Observe ? 1u : 11u);
    EXPECT_EQ(word(Run, symbol(Run, "sensor")), 42u);
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getInteger("init_status"), -Error);
    EXPECT_EQ(O.getBoolean("cleanup_returned"), !Error);
    EXPECT_EQ(O.getString("kernel_id"), "provider");
    EXPECT_EQ(O.getString("checked_versions"), "0x3");
    EXPECT_EQ(O.getString("bound_symbols"), Observe ? "0x1" : "0x3");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    const auto *Imports = O.getObject("declared_imports");
    if (!Observe) {
      EXPECT_TRUE(Calls->empty());
      EXPECT_FALSE(Imports);
      EXPECT_FALSE(O.get("driver_registrations"));
      continue;
    }
    ASSERT_TRUE(Imports);
    EXPECT_EQ(Imports->size(), 2u);
    for (auto *Name :
         {"__platform_driver_register", "platform_driver_unregister"}) {
      const auto *Decl = Imports->getObject(Name);
      ASSERT_TRUE(Decl);
      EXPECT_EQ(Decl->getString("kind"), "bus_function");
      auto Real = llvm::cantFail(Run.modules().lookupExport("provider", Name));
      ASSERT_TRUE(Real);
      EXPECT_NE(Decl->getString("address"),
                "0x" + llvm::utohexstr(Real->Address));
    }
    EXPECT_EQ(Calls->getString("__platform_driver_register"), "0x1");
    EXPECT_EQ(Calls->get("platform_driver_unregister") != nullptr, !Error);
    EXPECT_FALSE(Calls->get("prepare_sensor"));
    const auto *Drivers = O.getObject("driver_registrations");
    ASSERT_TRUE(Drivers);
    EXPECT_EQ(Drivers->getString("active"), "0x0");
    EXPECT_EQ(Drivers->getString("consumed"), "0x1");
    const auto *Entries = Drivers->getArray("records");
    ASSERT_TRUE(Entries && Entries->size() == 1 &&
                Entries->front().getAsObject());
    EXPECT_EQ(Entries->front().getAsObject()->getString("status"),
              Error ? "failed" : "released");
  }
  auto Reject = [&](const char *File, const std::string &Input,
                    llvm::StringRef Why) {
    auto Bad = create(File, Input);
    ASSERT_FALSE(bool(Bad)) << File << Input;
    const auto Message = llvm::toString(Bad.takeError());
    EXPECT_NE(Message.find(Why.str()), std::string::npos) << Message;
  };
  const auto Bus = Records + "0}]";
  Reject("linked-bus-mismatch.ko", Options + Bus,
         "version mismatch: __platform_driver_register");
  Reject("linked-bus-address.ko", Options + Bus,
         "requires direct calls: __platform_driver_register");
  Reject("linked-bus-valid.ko", R"(,"kernel_id":"other")" + Bus,
         "requires a function export");
  Reject(
      "linked-bus-valid.ko",
      Options +
          R"(,"driver_registrations":[{"bus":"i2c","driver":"sensor","errno":0}])",
      "missing linked bus registration import: i2c_register_driver");
  Reject("linked-bus-valid.ko",
         Options + R"(,"driver_registrations":[{"misc":"sensor","errno":0}])",
         "only bus driver registrations");
  Reject("linked-bus-valid.ko",
         Options + Bus + R"(,"import_kinds":{"prepare_sensor":"function"})",
         "import_kinds requires a module without kernel_id");
}

TEST_P(LinuxKernelExecution, DriverRegistrationUnwindsInGuestCode) {
  checkBusUnwind();
}

void LinuxKernelExecution::checkBusUnwind() {
  constexpr const char *Objects[] = {"platform", "sensor", "controller",
                                     "bridge", "spi"};
  constexpr const char *Bus[] = {"platform", "i2c", "pci", "usb", "spi"};
  constexpr size_t Count = std::size(Bus);
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (size_t StopAt = 0; StopAt <= Count; ++StopAt) {
      SCOPED_TRACE(StopAt);
      const bool Success = StopAt == Count;
      std::string Fields =
          R"(,"symbol":"init_module","cleanup":true,"driver_registrations":[)";
      for (size_t I = 0; I < Count; ++I) {
        if (I)
          Fields += ",";
        Fields += std::string(R"({"bus":")") + Bus[I] + R"(","driver":")" +
                  Objects[I] + R"(","errno":)" + (I == StopAt ? "19" : "0");
        if (I == 2 || I == 3)
          Fields += R"(,"module_name":"guest_drivers")";
        if (I == 4)
          Fields += GetParam().ISA == GuestArchitecture::X86
                        ? R"(,"driver_offset":16)"
                        : R"(,"driver_offset":32)";
        Fields += "}";
      }
      auto Scene =
          create(Fixture, Fields + "]", R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getInteger("init_status"), Success ? 0 : -19);
      EXPECT_EQ(O.getBoolean("cleanup_returned"), Success);
      const auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
      EXPECT_EQ(D->getString("owner"),
                Hex(symbol(*Scene->Run, "__this_module")));
      EXPECT_EQ(D->getString("consumed"), Hex(Success ? Count : StopAt + 1));
      EXPECT_EQ(D->getString("active"), "0x0");
      const auto *Records = D->getArray("records");
      ASSERT_TRUE(Records);
      ASSERT_EQ(Records->size(), Count);
      for (size_t I = 0; I < Count; ++I) {
        const auto *R = (*Records)[I].getAsObject();
        ASSERT_TRUE(R);
        EXPECT_EQ(R->getString("bus"), Bus[I]);
        EXPECT_EQ(R->getString("address"),
                  Hex(symbol(*Scene->Run, Objects[I])));
        EXPECT_EQ(R->getString("status"), I < StopAt    ? "released"
                                          : I == StopAt ? "failed"
                                                        : "pending");
        if (I < StopAt)
          EXPECT_EQ(R->getInteger("release_order"), int64_t(StopAt - I));
        else
          EXPECT_FALSE(R->get("release_order"));
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationTracksDeviceClassLifetime) {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (bool Keyed : {false, true}) {
      SCOPED_TRACE(Keyed);
      const char *Class = Keyed ? "old_class" : "device_class";
      for (unsigned StopAt : {0, 1, 2}) {
        SCOPED_TRACE(StopAt);
        std::string Fields = R"(,"symbol":"guest_class_driver","arguments":[)";
        Fields += Keyed ? "1" : "0";
        Fields += R"(],"driver_registrations":[{"class":")";
        Fields += Class;
        Fields += StopAt == 0 ? R"(","errno":19})" : R"(","errno":0})";
        Fields += R"(,{"bus":"platform","driver":"platform","errno":)";
        Fields += StopAt == 1 ? "19}]" : "0}]";
        auto Scene = create(Fixture, Fields);
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto E = llvm::cantFail(Scene->Run->run());
        ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        auto Snapshot = report(*Scene);
        const auto &O = *Snapshot.getAsObject();
        EXPECT_EQ(O.getString("return_value"), StopAt == 2 ? "0x0" : "0x13");
        const auto *D = O.getObject("driver_registrations");
        ASSERT_TRUE(D);
        EXPECT_EQ(D->getString("consumed"), StopAt == 0 ? "0x1" : "0x2");
        EXPECT_EQ(D->getString("active"), "0x0");
        auto *Records = D->getArray("records");
        ASSERT_TRUE(Records);
        ASSERT_EQ(Records->size(), 2u);
        const auto &C = *(*Records)[0].getAsObject();
        auto Hex = [&](const char *Name) {
          return "0x" + llvm::utohexstr(symbol(*Scene->Run, Name));
        };
        EXPECT_EQ(C.getString("class"), Class);
        EXPECT_FALSE(C.get("driver") || C.get("bus"));
        EXPECT_EQ(C.getString("address"), Hex(Class));
        if (Keyed)
          EXPECT_EQ(C.getString("lock_class_key"), Hex("class_key"));
        else
          EXPECT_FALSE(C.get("lock_class_key"));
        EXPECT_EQ(C.getString("status"), StopAt == 0 ? "failed" : "released");
        if (StopAt)
          EXPECT_EQ(C.getInteger("release_order"), StopAt);
        const auto &P = *(*Records)[1].getAsObject();
        EXPECT_EQ(P.getString("status"), StopAt == 0   ? "pending"
                                         : StopAt == 1 ? "failed"
                                                       : "released");
        if (StopAt == 2)
          EXPECT_EQ(P.getInteger("release_order"), 1);
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksClassArguments) {
  struct Case {
    unsigned Mode;
    const char *Object, *Diagnostic;
    bool Active;
  };
  for (const auto &C : {
           Case{0, "old_class", "object or owner mismatch", false},
           Case{2, "old_class", "lock class key", false},
           Case{3, "device_class", "writable guest data", false},
           Case{4, "device_class", "no matching active driver", true},
       }) {
    SCOPED_TRACE(C.Mode);
    std::string Fields = R"(,"symbol":"guest_class_driver","arguments":[)";
    Fields += std::to_string(C.Mode) +
              R"(],"driver_registrations":[{"class":")" + C.Object +
              R"(","errno":0}])";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(C.Diagnostic), std::string::npos)
        << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("consumed"), C.Active ? "0x1" : "0x0");
    EXPECT_EQ(D->getString("active"), C.Active ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationUnwindsMiscAndLEDTriggers) {
  checkAccessories();
}

TEST_P(LinuxI386Execution, DriverRegistrationUnwindsMiscAndLEDTriggers) {
  checkAccessories();
}

void LinuxKernelExecution::checkAccessories() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Fail = 0; Fail <= 3; ++Fail) {
      SCOPED_TRACE(Fail);
      std::string Fields =
          R"(,"symbol":"guest_accessories","arguments":[0],"driver_registrations":[)";
      Fields += R"({"misc":"misc_device","errno":)";
      Fields += Fail == 1 ? "12}" : "0}";
      Fields += R"(,{"led_trigger":"led_a","errno":)";
      Fields += Fail == 2 ? "12}" : "0}";
      Fields += R"(,{"led_trigger":"led_b","errno":)";
      Fields += Fail == 3 ? "12}]" : "0}]";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Fail ? "0xC" : "0x0");
      const auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      const unsigned Count = Fail ? Fail : 3;
      EXPECT_EQ(D->getString("consumed"), "0x" + llvm::utohexstr(Count));
      EXPECT_EQ(D->getString("active"), "0x0");
      auto *R = D->getArray("records");
      ASSERT_TRUE(R);
      ASSERT_EQ(R->size(), 3u);
      const char *Names[] = {"misc_device", "led_a", "led_b"};
      for (unsigned I = 0; I < 3; ++I) {
        const auto &V = *(*R)[I].getAsObject();
        EXPECT_EQ(V.getString(I ? "led_trigger" : "misc"), Names[I]);
        EXPECT_FALSE(V.get("bus") || V.get("class") || V.get("driver"));
        EXPECT_EQ(V.getString("address"),
                  "0x" + llvm::utohexstr(symbol(*Scene->Run, Names[I])));
        if (Fail && I + 1 >= Fail) {
          EXPECT_EQ(V.getString("status"),
                    I + 1 == Fail ? "failed" : "pending");
          EXPECT_FALSE(V.get("release_order"));
        } else {
          EXPECT_EQ(V.getString("status"), "released");
          EXPECT_EQ(V.getInteger("release_order"), (Fail ? Fail - 1 : 3) - I);
        }
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationRequiresMatchingObjectKind) {
  for (auto [Mode, Key, Symbol, Error] :
       {std::tuple{0, "led_trigger", "misc_device", "mismatch"},
        std::tuple{1, "misc", "device_class", "requires writable"},
        std::tuple{2, "misc", "misc_device", "no matching active driver"}}) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_accessories","arguments":[)";
    Fields += std::to_string(Mode) + R"(],"driver_registrations":[{")";
    Fields += Key;
    Fields += R"(":")";
    Fields += Symbol;
    Fields +=
        R"(","errno":0},{"led_trigger":"led_a","errno":0},{"led_trigger":"led_b","errno":0}])";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Error), std::string::npos) << E.Diagnostic;
    if (Mode == 0) {
      EXPECT_NE(E.Diagnostic.find("expected led_trigger, observed misc"),
                std::string::npos)
          << E.Diagnostic;
      EXPECT_NE(E.Diagnostic.find("misc_register at driver_registrations[0]"),
                std::string::npos)
          << E.Diagnostic;
    }
    auto Snapshot = report(*Scene);
    const auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), Mode == 2 ? "0x3" : "0x0");
    EXPECT_EQ(D->getString("consumed"), Mode == 2 ? "0x3" : "0x0");
  }
}

constexpr const char *DeferredTask =
    R"(,"deferred_work":[{"work":"task","function":"worker","queue":"0x4B000000","cpu":32}])";

TEST_P(LinuxKernelExecution, DeferredWorkStaysPendingUntilCancelled) {
  checkPendingWork();
}
TEST_P(LinuxI386Execution, DeferredWorkStaysPendingUntilCancelled) {
  checkPendingWork();
}

void LinuxKernelExecution::checkPendingWork() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {0, 1, 2}) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_deferred","arguments":[)";
      Fields += std::to_string(Mode) + "]" + DeferredTask;
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &R = *Scene->Run;
      auto E = llvm::cantFail(R.run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      const bool Queued = Mode == 2;
      const unsigned Width = GetParam().ISA == GuestArchitecture::X86 ? 4 : 8;
      const uint64_t Idle = (0x7fffffffULL << (Mode == 1 ? 5 : 21)) &
                            (Width == 4 ? UINT32_MAX : UINT64_MAX);
      const auto Address = symbol(R, "task");
      EXPECT_EQ(word(R, Address), Idle + Queued);
      EXPECT_EQ(word(R, Address + Width), Address + Width);
      EXPECT_EQ(word(R, Address + 2 * Width), Address + Width);
      EXPECT_EQ(word(R, Address + 3 * Width), symbol(R, "worker"));
      const auto *W = O.getObject("deferred_work");
      ASSERT_TRUE(W);
      EXPECT_EQ(W->getString("pending"), Queued ? "0x1" : "0x0");
      auto *Items = W->getArray("items");
      ASSERT_TRUE(Items);
      ASSERT_EQ(Items->size(), 1u);
      auto &Item = *Items->front().getAsObject();
      EXPECT_EQ(Item.getString("work"), "task");
      EXPECT_EQ(Item.getString("function"), "worker");
      EXPECT_EQ(Item.getString("address"), "0x" + llvm::utohexstr(Address));
      EXPECT_EQ(Item.getString("callback"),
                "0x" + llvm::utohexstr(symbol(R, "worker")));
      EXPECT_EQ(Item.getString("queue"), "0x4B000000");
      EXPECT_EQ(Item.getInteger("cpu"), 32);
      EXPECT_EQ(Item.getBoolean("pending"), Queued);
      EXPECT_EQ(Item.getString("enqueued"), Queued ? "0x1" : "0x2");
      EXPECT_EQ(Item.getString("cancelled"), Queued ? "0x0" : "0x2");
      EXPECT_EQ(Item.getString("duplicate_queues"), Queued ? "0x0" : "0x1");
      EXPECT_EQ(Item.getString("idle_cancels"), Queued ? "0x1" : "0x2");
    }
  }
}

TEST_P(LinuxKernelExecution, DeferredWorkFlushesIdleItemsOnly) {
  checkFlushWork();
}
TEST_P(LinuxI386Execution, DeferredWorkFlushesIdleItemsOnly) {
  checkFlushWork();
}

void LinuxKernelExecution::checkFlushWork() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(
        Fixture,
        R"(,"symbol":"guest_static_work","deferred_work":[{"work":"preset","function":"worker"}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
  }
  constexpr auto Idle =
      R"(,"deferred_work":[{"work":"task","function":"worker"}])";
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 5; ++Mode) {
      SCOPED_TRACE(Mode);
      bool AllowQueue = Mode == 1 || Mode == 2;
      std::string Fields = R"(,"symbol":"guest_flush","arguments":[)";
      Fields += std::to_string(Mode == 5 ? 1 : Mode) + "]";
      Fields += AllowQueue ? DeferredTask : Idle;
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      const auto *Work = O.getObject("deferred_work");
      ASSERT_TRUE(Work && Work->getArray("items"));
      EXPECT_EQ(Work->getString("pending"), Mode == 1 ? "0x1" : "0x0");
      const auto &W = *(*Work->getArray("items"))[0].getAsObject();
      EXPECT_EQ(bool(W.get("cpu")), AllowQueue);
      EXPECT_EQ(bool(W.get("queue")), AllowQueue);
      EXPECT_EQ(W.getString("idle_cancels"), "0x0");
      EXPECT_EQ(W.getString("cancelled"), Mode == 2 ? "0x1" : "0x0");
      if (Mode == 0 || Mode == 2) {
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
        EXPECT_EQ(O.getObject("kernel_calls")->getString("flush_work"), "0x1");
      } else {
        const char *Reasons[] = {"",
                                 "cannot complete pending work",
                                 "",
                                 "function mismatch",
                                 "undeclared work_struct",
                                 "requires a declared queue and cpu"};
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Reasons[Mode]), std::string::npos)
            << Stop.Diagnostic;
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DeferredWorkRejectsUndeclaredOrChangedObjects) {
  checkDeferredMismatch();
}
TEST_P(LinuxI386Execution, DeferredWorkRejectsUndeclaredOrChangedObjects) {
  checkDeferredMismatch();
}

void LinuxKernelExecution::checkDeferredMismatch() {
  for (auto [Mode, Error] :
       {std::pair{0, "unmodeled kernel import: cancel_work_sync"},
        std::pair{3, "CPU or queue mismatch"},
        std::pair{4, "CPU or queue mismatch"},
        std::pair{5, "undeclared work_struct"},
        std::pair{6, "unsupported work_struct.data"},
        std::pair{7, "unlinked entry"}, std::pair{8, "function mismatch"},
        std::pair{9, "unsupported work_struct.data"},
        std::pair{10, "unsupported work_struct.data"},
        std::pair{11, "function mismatch"}}) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_deferred","arguments":[)";
    Fields += std::to_string(Mode) + "]";
    if (Mode)
      Fields += DeferredTask;
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Error), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *W = Snapshot.getAsObject()->getObject("deferred_work");
    if (!Mode) {
      EXPECT_FALSE(W);
      continue;
    }
    ASSERT_TRUE(W);
    EXPECT_EQ(W->getString("pending"), Mode >= 10 ? "0x1" : "0x0");
    const auto &Item = *W->getArray("items")->front().getAsObject();
    EXPECT_EQ(Item.getString("enqueued"), Mode >= 10 ? "0x1" : "0x0");
    EXPECT_EQ(Item.getString("cancelled"), "0x0");
  }
}

TEST_P(LinuxKernelExecution, DelayedWorkCommitsPendingBitWithTimer) {
  checkDelayedWork();
}
TEST_P(LinuxI386Execution, DelayedWorkCommitsPendingBitWithTimer) {
  checkDelayedWork();
}

void LinuxKernelExecution::checkDelayedWork() {
  const bool Narrow = GetParam().ISA == GuestArchitecture::X86;
  const std::string Now =
      Narrow ? R"("0xfffffffc")" : R"("0xfffffffffffffffc")";
  auto options = [&](unsigned Mode) {
    std::string Items, Work;
    auto add = [&](const std::string &Name, const std::string &State,
                   const std::string &Object = "") {
      if (!Work.empty()) {
        Work += ",";
        Items += ",";
      }
      Work += R"({"function":"worker","queue":"0x4b000000","cpu":32,"work":")" +
              Name + "\"" + Object + "}";
      Items +=
          R"({"delayed_work":")" + Name + R"(","initial":")" + State + "\"";
      if (Name == "quiet")
        Items += R"(,"deferrable":true)";
      Items += "}";
    };
    std::string Fields = R"(,"symbol":"guest_delayed","arguments":[)" +
                         std::to_string(Mode) + "," + Now + "]";
    if (Mode == 28) {
      Fields = R"(,"symbol":"guest_embedded","arguments":["0x30400000",64,)" +
               Now + ",21]";
      add("poll_work", "initialized",
          std::string(
              R"(,"container":{"size":256,"offset":64,"pool_shift":21,"member_size":)") +
              (Narrow ? "44}" : "88}"));
    } else if (Mode == 5 || Mode == 6)
      add(Mode == 5 ? "legacy" : "newer", "static");
    else {
      if (Mode != 1 && Mode != 2 && Mode != 12 && Mode != 13)
        add("first", "static");
      if (Mode == 1 || Mode == 2 || Mode == 3 || Mode == 12 || Mode == 13 ||
          Mode == 25 || Mode == 26)
        add("second", "zero");
      if (Mode == 4) {
        add("quiet", "static");
        Items += R"(,{"timer":"regular","initial":"zero","function":"tick"})";
      }
    }
    Fields +=
        R"(,"import_kinds":{"delayed_work_timer_fn":"function"},"jiffies":)" +
        Now;
    Fields += R"(,"deferred_work":[)" + Work +
              R"(],"module_timers":{"poison_delta":0,)";
    if (Mode == 5)
      Fields += R"("size":56,)";
    return Fields + R"("items":[)" + Items + "]}";
  };
  for (auto Fixture : {"delayed_work-O0.ko", "delayed_work-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {0, 1, 2, 3, 4, 5, 6, 26, 27, 28}) {
      if (Narrow && (Mode == 5 || Mode == 6))
        continue;
      SCOPED_TRACE(Mode);
      auto Scene = create(Fixture, options(Mode));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      const auto &W = *O.getObject("deferred_work");
      const auto &T = *O.getObject("module_timers");
      const auto &Item = *W.getArray("items")->front().getAsObject();
      const auto &Timer = *T.getArray("items")->front().getAsObject();
      EXPECT_EQ(Item.getString("timer"), Timer.getString("address"));
      EXPECT_EQ(Timer.getString("delayed_work"), Item.getString("work"));
      const auto *Count =
          Mode == 26 ? "0x2" : (Mode == 1 || Mode == 27 ? "0x1" : "0x0");
      EXPECT_EQ(T.getString("pending"), Count);
      EXPECT_EQ(W.getString("pending"), Count);
      if (!Mode) {
        EXPECT_EQ(Item.getString("enqueued"), "0x2");
        EXPECT_EQ(Item.getString("cancelled"), "0x2");
        EXPECT_EQ(Item.getString("modifications"), "0x2");
        EXPECT_EQ(Item.getString("idle_cancels"), "0x2");
        EXPECT_EQ(Item.getString("duplicate_queues"), "0x1");
      }
      if (Mode == 1)
        EXPECT_EQ(Timer.getString("expires"), "0x1");
      if (Mode == 4)
        EXPECT_NE(T.getString("bucket_base"),
                  T.getString("deferrable_bucket_base"));
      if (Mode == 28) {
        ASSERT_TRUE(Item.getObject("container"));
        EXPECT_EQ(Item.getString("address"), "0x30400040");
        EXPECT_EQ(Timer.getString("initial"), "initialized");
      }
    }
  }

  for (auto [Mode, Why] :
       {std::pair{7, "declaration mismatch"}, std::pair{9, "CPU or queue"},
        std::pair{11, "horizon"}, std::pair{12, "TIMER_IRQSAFE"},
        std::pair{13, "TIMER_IRQSAFE"}, std::pair{14, "workqueue API"},
        std::pair{16, "function mismatch"}, std::pair{17, "timer_list field"},
        std::pair{18, "pending work"}, std::pair{19, "timer_list field"},
        std::pair{20, "queue or cpu"}, std::pair{21, "queue or cpu"},
        std::pair{22, "timer_list field"}, std::pair{23, "work_struct.data"},
        std::pair{24, "horizon"}, std::pair{25, "timer_list field"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("delayed_work-O2.ko", options(Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    for (auto Key : {"module_timers", "deferred_work"})
      EXPECT_EQ(O.getObject(Key)->getString("pending"),
                Mode >= 18 ? "0x1" : "0x0");
  }

  for (auto [Before, After] :
       {std::pair{R"("offset":64)", R"("offset":65)"},
        std::pair{R"("size":256)", R"("size":72)"},
        std::pair{R"("pool_shift":21)", R"("pool_shift":12)"},
        std::pair{R"("initialized")", R"("static")"},
        std::pair{R"("cpu":32)", R"("cpu":0)"}}) {
    SCOPED_TRACE(After);
    auto Fields = options(28);
    auto Pos = Fields.find(Before);
    ASSERT_NE(Pos, std::string::npos);
    Fields.replace(Pos, llvm::StringRef(Before).size(), After);
    auto Scene = create("delayed_work-O2.ko", Fields);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DeferredWorkRejectsInvalidConfiguration) {
  checkDeferredConfig();
}
TEST_P(LinuxI386Execution, DeferredWorkRejectsInvalidConfiguration) {
  checkDeferredConfig();
}

void LinuxKernelExecution::checkDeferredConfig() {
  for (
      const char *Value :
      {R"([])", R"([5])", R"([{}])", R"([{"work":"task","queue":8,"cpu":32}])",
       R"([{"work":"task","function":"worker","queue":0,"cpu":32}])",
       R"([{"work":"task","function":"worker","queue":8}])",
       R"([{"work":"task","function":"worker","cpu":32}])",
       R"([{"work":"task","function":"worker","queue":3,"cpu":32}])",
       R"([{"work":"task","function":"worker","queue":8,"cpu":2147483648}])",
       R"([{"work":"task","function":"worker","queue":8,"cpu":0,"run":true}])",
       R"([{"work":"task","function":"task","queue":8,"cpu":0}])",
       R"([{"work":"task","function":"absent","queue":8,"cpu":0}])",
       R"([{"work":"absent","function":"worker","queue":8,"cpu":0}])",
       R"([{"work":"worker","function":"worker","queue":8,"cpu":0}])",
       R"([{"work":"task","function":"worker","queue":8,"cpu":0},{"work":"task","function":"worker","queue":16,"cpu":1}])",
       R"([{"work":"task","function":"worker","queue":8,"cpu":0}],"driver_registrations":[{"misc":"task","errno":0}])"}) {
    SCOPED_TRACE(Value);
    auto Scene =
        create("drivers-O2.ko", std::string(R"(,"deferred_work":)") + Value);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  const auto *Image =
      GetParam().ISA == GuestArchitecture::X86 ? "linked-O2.elf" : "linked.elf";
  auto Linked =
      create(Image, std::string(R"(,"symbol":"accumulate")") + DeferredTask);
  ASSERT_FALSE(bool(Linked));
  auto Message = llvm::toString(Linked.takeError());
  EXPECT_NE(Message.find("deferred_work"), std::string::npos) << Message;
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksEmbeddedOwner) {
  checkEmbeddedOwner();
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksPowerAndBusUnwind) {
  checkPowerAndBusRegistrations();
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksPowerAndBusUnwind) {
  checkPowerAndBusRegistrations();
}

void LinuxKernelExecution::checkPowerAndBusRegistrations() {
  const auto Offset =
      std::to_string(GetParam().ISA == GuestArchitecture::X86 ? 12 : 16);
  for (bool Power : {false, true}) {
    SCOPED_TRACE(Power);
    for (auto Opt : {"O0.ko", "O2.ko"}) {
      const auto File = std::string(Power ? "modrequest-" : "drivers-") + Opt;
      SCOPED_TRACE(File);
      auto Fields = [&](unsigned Stop, unsigned Mode, bool Null = true) {
        std::string F = Power ? R"(,"symbol":"guest_power_notifiers")"
                              : R"(,"symbol":"guest_extra_buses")";
        F += R"(,"arguments":[)" + std::to_string(Mode) +
             R"(],"driver_registrations":[)";
        F += Power
                 ? R"({"pm_notifier":"suspend_nb","callback":"power_event")"
                 : R"({"bus":"amba","driver":"legacy_driver","owner_offset":)" +
                       Offset;
        F += Stop == 0 ? R"(,"errno":19},)" : R"(,"errno":0},)";
        if (Power)
          F += R"({"cpu_pm_notifier":"cpu_nb","callback":"power_event")";
        else {
          F += R"({"bus":"pnp","driver":"pnp_driver","owner_offset":)" + Offset;
          if (Null)
            F += R"(,"owner_is_null":true)";
        }
        F += Stop == 1 ? R"(,"errno":19},)" : R"(,"errno":0},)";
        F += Power ? R"({"bus":"amba","driver":"monitor")"
                   : R"({"bus":"dp_aux","driver":"panel_aux")";
        F += Stop == 2 ? R"(,"errno":19}])" : R"(,"errno":0}])";
        return F;
      };
      for (unsigned Stop = 0; Stop <= 3; ++Stop) {
        SCOPED_TRACE(Stop);
        auto Scene = create(File.c_str(), Fields(Stop, 0));
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Done = llvm::cantFail(Scene->Run->run());
        ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
        auto Snapshot = report(*Scene);
        auto &O = *Snapshot.getAsObject();
        EXPECT_EQ(O.getString("return_value"), Stop == 3 ? "0x2A" : "0x13");
        auto *D = O.getObject("driver_registrations");
        ASSERT_TRUE(D);
        EXPECT_EQ(D->getString("active"), "0x0");
        auto *Records = D->getArray("records");
        ASSERT_TRUE(Records);
        ASSERT_EQ(Records->size(), 3u);
        for (unsigned I = 0; I < 3; ++I) {
          auto &R = *(*Records)[I].getAsObject();
          EXPECT_EQ(R.getString("status"), I < Stop    ? "released"
                                           : I == Stop ? "failed"
                                                       : "pending");
          if (I < Stop)
            EXPECT_EQ(R.getInteger("release_order"), Stop - I);
          if (Power && I < 2)
            EXPECT_EQ(R.getString("callback_address"),
                      "0x" +
                          llvm::utohexstr(symbol(*Scene->Run, "power_event")));
          if (!Power && I == 1)
            EXPECT_EQ(R.getBoolean("owner_is_null"), true);
        }
      }
      auto Reject = [&](unsigned Mode, const char *Why, bool Null = true) {
        SCOPED_TRACE(Mode);
        auto Scene = create(File.c_str(), Fields(3, Mode, Null));
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Done = llvm::cantFail(Scene->Run->run());
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        EXPECT_NE(Done.Diagnostic.find(Why), std::string::npos)
            << Done.Diagnostic;
      };
      if (Power) {
        Reject(1, "callback mismatch");
        Reject(2, "empty chain");
        Reject(3, "callback mismatch");
        Reject(4, "no matching active driver");
      } else {
        Reject(0, "embedded driver owner mismatch", false);
        Reject(1, "wrong owner");
        Reject(2, "no matching active driver");
      }
    }
  }
  auto Bad = create(
      "drivers-O2.ko",
      R"(,"driver_registrations":[{"bus":"pnp","driver":"pnp_driver","errno":0}])");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("owner_offset"),
            std::string::npos);
}

void LinuxKernelExecution::checkEmbeddedOwner() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const unsigned Offset = I386 ? 12 : 16;
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {0, 1, 2, 3, 4, 5, 6}) {
      SCOPED_TRACE(Mode);
      // 5 checks an explicitly empty owner. 6 supplies the same expectation
      // for a nonempty owner, which must still fail.
      const unsigned Argument = Mode == 5 ? 1 : Mode == 6 ? 0 : Mode;
      std::string Fields = R"(,"symbol":"guest_legacy_buses","arguments":[)";
      Fields += std::to_string(Argument) + R"(],"driver_registrations":[)";
      for (const char *Bus : {"virtio", "sdio", "acpi"}) {
        Fields += R"({"bus":")";
        Fields += Bus;
        Fields += R"(","driver":"legacy_driver","errno":0)";
        if (Mode != 3)
          Fields += R"(,"owner_offset":)" +
                    std::to_string(Mode == 4 ? (I386 ? 8 : 24) : Offset);
        if (Mode == 5 || Mode == 6)
          Fields += R"(,"owner_is_null":true)";
        Fields += "},";
      }
      Fields.back() = ']';
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
      ASSERT_TRUE(D);
      EXPECT_EQ(D->getString("active"), "0x0");
      if (Mode && Mode != 5) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        EXPECT_NE(E.Diagnostic.find("owner mismatch"), std::string::npos)
            << E.Diagnostic;
        EXPECT_EQ(D->getString("consumed"), "0x0");
        continue;
      }
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      EXPECT_EQ(D->getString("consumed"), "0x3");
      EXPECT_EQ(
          word(*Scene->Run, symbol(*Scene->Run, "legacy_driver") + Offset),
          Mode == 5 ? 0 : symbol(*Scene->Run, "__this_module"));
      auto *Records = D->getArray("records");
      ASSERT_TRUE(Records);
      for (unsigned I = 0; I < 3; ++I) {
        const auto &R = *(*Records)[I].getAsObject();
        EXPECT_EQ(R.getString("owner_offset"), "0x" + llvm::utohexstr(Offset));
        EXPECT_EQ(R.getBoolean("owner_is_null").value_or(false), Mode == 5);
        EXPECT_EQ(R.getInteger("release_order"), I + 1);
      }
    }
  }
}

std::string diskRegistration(unsigned Mode, unsigned Fail = 0) {
  std::string Fields = R"(,"symbol":"guest_disk","arguments":[)";
  Fields += std::to_string(Mode) + R"(],"driver_registrations":[)";
  Fields +=
      R"({"workqueue":"guest-storage-7","flags":4,"max_active":1,"queue":)";
  Fields += Fail == 1 ? "0}," : R"("0x4B000000"},)";
  Fields += R"({"block":"guestblk",)";
  if (Mode == 1)
    Fields += R"("major":511,)";
  else
    Fields +=
        Fail == 2 ? R"("major":0,)" : R"("major":0,"assigned_major":252,)";
  Fields += Fail == 2 ? R"("errno":16},)" : R"("errno":0},)";
  Fields += R"({"bus":"virtio","driver":"sensor","errno":)";
  Fields += Fail == 3 ? "19}]" : "0}]";
  return Fields;
}

TEST_P(LinuxKernelExecution, DriverRegistrationTracksWorkqueueAndBlockMajor) {
  checkDiskResources();
}
TEST_P(LinuxI386Execution, DriverRegistrationTracksWorkqueueAndBlockMajor) {
  checkDiskResources();
}

void LinuxKernelExecution::checkDiskResources() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {0, 1})
      for (unsigned Fail : {0, 1, 2, 3}) {
        SCOPED_TRACE(Mode);
        SCOPED_TRACE(Fail);
        auto Scene = create(Fixture, diskRegistration(Mode, Fail));
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto E = llvm::cantFail(Scene->Run->run());
        ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        auto Snapshot = report(*Scene);
        const auto &O = *Snapshot.getAsObject();
        const char *Expected[] = {Mode ? "0x1FF" : "0xFC", "0xC", "0x10",
                                  "0x13"};
        EXPECT_EQ(O.getString("return_value"), Expected[Fail]);
        const auto *D = O.getObject("driver_registrations");
        ASSERT_TRUE(D);
        EXPECT_EQ(D->getString("consumed"),
                  "0x" + llvm::utohexstr(Fail ? Fail : 3));
        EXPECT_EQ(D->getString("active"), "0x0");
        const auto *Records = D->getArray("records");
        ASSERT_TRUE(Records);
        ASSERT_EQ(Records->size(), 3u);
        const auto &Queue = *(*Records)[0].getAsObject();
        const auto &Block = *(*Records)[1].getAsObject();
        EXPECT_EQ(Queue.getString("workqueue"), "guest-storage-7");
        EXPECT_EQ(Queue.getString("queue"), Fail == 1 ? "0x0" : "0x4B000000");
        EXPECT_EQ(Queue.getString("flags"), "0x4");
        EXPECT_EQ(Queue.getInteger("max_active"), 1);
        EXPECT_FALSE(Queue.get("errno") || Queue.get("address"));
        EXPECT_EQ(Block.getString("block"), "guestblk");
        EXPECT_EQ(Block.getInteger("major"), Mode ? 511 : 0);
        if (Mode || Fail == 2)
          EXPECT_FALSE(Block.get("assigned_major"));
        else
          EXPECT_EQ(Block.getInteger("assigned_major"), 252);
        EXPECT_FALSE(Block.get("address"));
        unsigned Released = Fail ? Fail - 1 : 3;
        for (unsigned I = 0; I < 3; ++I) {
          const auto &R = *(*Records)[I].getAsObject();
          if (I < Released) {
            EXPECT_EQ(R.getString("status"), "released");
            EXPECT_EQ(R.getInteger("release_order"), Released - I);
          } else {
            EXPECT_EQ(R.getString("status"),
                      I + 1 == Fail ? "failed" : "pending");
            EXPECT_FALSE(R.get("release_order"));
          }
        }
      }
  }
}

TEST_P(LinuxKernelExecution,
       DriverRegistrationChecksNamedResourcesBeforeRelease) {
  checkDiskRelease();
}
TEST_P(LinuxI386Execution,
       DriverRegistrationChecksNamedResourcesBeforeRelease) {
  checkDiskRelease();
}

void LinuxKernelExecution::checkDiskRelease() {
  for (auto [Mode, Expected, Remaining] :
       {std::tuple{2, "probe", 1},
        std::tuple{3, "no matching active resource", 2},
        std::tuple{4, "name mismatch", 2},
        std::tuple{5, "no matching active resource", 1},
        std::tuple{6, "no matching active resource", 0},
        std::tuple{8, "no matching active resource", 0}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("drivers-O2.ko", diskRegistration(Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Expected), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), "0x" + llvm::utohexstr(Remaining));
    EXPECT_EQ(D->getString("consumed"), Mode == 2 ? "0x1" : "0x3");
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksQueueArguments) {
  checkQueueArguments();
}
TEST_P(LinuxI386Execution, DriverRegistrationChecksQueueArguments) {
  checkQueueArguments();
}

void LinuxKernelExecution::checkQueueArguments() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    std::string Fields = diskRegistration(7);
    Fields.replace(Fields.find("guest-storage-7"), 15, "guest-100000007-9");
    auto Scene = create(Fixture, Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0xFC");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("drain_workqueue"), "0x1");
    EXPECT_EQ(Calls->getString("destroy_workqueue"), "0x1");
  }
  for (auto [Needle, Replacement, Error] :
       {std::tuple{"guest-storage-7", "guest-storage-8", "name mismatch"},
        std::tuple{"flags\":4", "flags\":0", "flags"},
        std::tuple{"max_active\":1", "max_active\":2", "max_active"},
        std::tuple{"guestblk", "other", "name mismatch"},
        std::tuple{"guest-storage-7", "guest", "name mismatch"}}) {
    SCOPED_TRACE(Needle);
    std::string Fields = diskRegistration(0);
    Fields.replace(Fields.find(Needle), llvm::StringRef(Needle).size(),
                   Replacement);
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Error), std::string::npos) << E.Diagnostic;
    const bool Block = llvm::StringRef(Needle) == "guestblk";
    EXPECT_NE(
        E.Diagnostic.find(Block ? "__register_blkdev at driver_registrations[1]"
                                : "alloc_workqueue at driver_registrations[0]"),
        std::string::npos)
        << E.Diagnostic;
    if (llvm::StringRef(Needle).contains('"'))
      EXPECT_NE(E.Diagnostic.find("flags=4, max_active=1"), std::string::npos)
          << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("consumed"), Block ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution,
       DriverRegistrationRequiresLiveQueueAndEmptyDestroy) {
  checkOwnedWork();
}
TEST_P(LinuxI386Execution, DriverRegistrationRequiresLiveQueueAndEmptyDestroy) {
  checkOwnedWork();
}

void LinuxKernelExecution::checkOwnedWork() {
  for (unsigned Mode : {0, 1, 2, 3, 4, 5, 6, 7, 8}) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_owned_work","arguments":[)";
    Fields += std::to_string(Mode) + "]" + DeferredTask;
    Fields +=
        R"(,"driver_registrations":[{"workqueue":"task","flags":0,"max_active":0,"queue":"0x4B000000"}])";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    const bool Pending = Mode == 3 || Mode == 5 || Mode == 8;
    if (Mode == 0 || Mode == 4) {
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      if (Mode == 4) {
        const auto *Calls = O.getObject("kernel_calls");
        ASSERT_TRUE(Calls);
        EXPECT_EQ(Calls->getString("flush_workqueue"), "0x1");
        EXPECT_EQ(Calls->getString("__flush_workqueue"), "0x1");
        EXPECT_EQ(Calls->getString("destroy_workqueue"), "0x1");
      }
    } else {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      const char *Why = Pending     ? "cannot drain pending work"
                        : Mode >= 6 ? "no matching active resource"
                                    : "requires an active workqueue";
      EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
    }
    const auto *R = O.getObject("driver_registrations");
    ASSERT_TRUE(R);
    EXPECT_EQ(R->getString("active"), Pending || Mode == 7 ? "0x1" : "0x0");
    EXPECT_EQ(R->getString("consumed"), Mode == 1 ? "0x0" : "0x1");
    const auto *W = O.getObject("deferred_work");
    ASSERT_TRUE(W);
    EXPECT_EQ(W->getString("pending"), Pending ? "0x1" : "0x0");
  }
}

std::string transportRegistration(unsigned Mode, unsigned Fail = 0,
                                  unsigned Features = 2) {
  std::string Fields = R"(,"symbol":"guest_transports","arguments":[)";
  Fields += std::to_string(Mode) + R"(],"driver_registrations":[)";
  Fields += R"({"vsock":"guest_transport","features":)";
  Fields += std::to_string(Features) + R"(,"errno":)";
  Fields += Fail == 1 ? "16}," : "0},";
  Fields += R"({"vsock":"peer_transport","features":)";
  Fields += Mode == 1 || Mode == 4 ? "3" : "9";
  Fields += Fail == 2 ? R"(,"errno":16},)" : R"(,"errno":0},)";
  Fields += R"({"filesystem":")";
  Fields += Mode == 5 ? "device_class" : "guest_filesystem";
  Fields += Fail == 3 ? R"(","errno":19}])" : R"(","errno":0}])";
  return Fields;
}

TEST_P(LinuxKernelExecution, DriverRegistrationTracksTransportsAndFilesystem) {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    const std::pair<unsigned, unsigned> Cases[] = {
        {0, 0}, {0, 1}, {1, 2}, {0, 3}, {4, 0}};
    for (auto [Mode, Fail] : Cases) {
      SCOPED_TRACE(Mode);
      SCOPED_TRACE(Fail);
      const bool Reuse = Mode == 4;
      auto Scene = create(Fixture, transportRegistration(Mode, Fail));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      const char *Expected[] = {"0x0", "0x10", "0x10", "0x13"};
      EXPECT_EQ(O.getString("return_value"), Expected[Fail]);
      const auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      EXPECT_EQ(D->getString("active"), "0x0");
      const auto *Records = D->getArray("records");
      ASSERT_TRUE(Records);
      ASSERT_EQ(Records->size(), 3u);
      EXPECT_EQ((*Records)[0].getAsObject()->getInteger("features"), 2);
      EXPECT_EQ((*Records)[1].getAsObject()->getInteger("features"),
                Mode ? 3 : 9);
      EXPECT_EQ((*Records)[2].getAsObject()->getString("filesystem"),
                "guest_filesystem");
      const unsigned Released = Fail ? Fail - 1 : 3;
      const unsigned ReusedOrder[] = {1, 3, 2};
      for (unsigned I = 0; I < 3; ++I) {
        const auto &R = *(*Records)[I].getAsObject();
        if (I < Released) {
          EXPECT_EQ(R.getString("status"), "released");
          EXPECT_EQ(R.getInteger("release_order"),
                    Reuse ? ReusedOrder[I] : Released - I);
        } else {
          EXPECT_EQ(R.getString("status"),
                    I + 1 == Fail ? "failed" : "pending");
          EXPECT_FALSE(R.get("release_order"));
        }
      }
    }
  }
}

TEST_P(LinuxKernelExecution,
       DriverRegistrationChecksTransportRolesAndLifetime) {
  for (unsigned Mode : {0, 1, 2, 3, 5}) {
    SCOPED_TRACE(Mode);
    const auto Fields = transportRegistration(Mode, 0, Mode == 0 ? 1 : 2);
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    const char *Why[] = {"features mismatch",
                         "feature already in use",
                         "no matching active driver",
                         "no matching active driver",
                         "",
                         "writable guest data"};
    EXPECT_NE(E.Diagnostic.find(Why[Mode]), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *R = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(R);
    const char *Active[] = {"0x0", "0x1", "0x3", "0x2", "", "0x2"};
    EXPECT_EQ(R->getString("active"), Active[Mode]);
  }
}

std::string hotplugRegistration(unsigned Mode, unsigned Fail = 0) {
  std::string Fields = R"(,"symbol":"guest_cpu_states","arguments":[)";
  Fields += std::to_string(Mode) + R"(],"driver_registrations":[)";
  Fields += R"({"cpuhp":"guest:online","state":201,"dynamic_end":231,)";
  Fields += R"("startup":"cpu_online","teardown":"cpu_dead",)";
  Fields +=
      Fail == 1 ? R"("errno":28},)" : R"("assigned_state":205,"errno":0},)";
  Fields += R"({"cpuhp":"guest:dead","state":)";
  Fields += Mode == 9 ? "205" : "10";
  Fields += R"(,"teardown":"cpu_dead","errno":)";
  Fields += Fail == 2 ? "16}," : "0},";
  Fields += R"({"bus":"virtio","driver":"sensor","errno":)";
  Fields += Fail == 3 ? "19}]" : "0}]";
  return Fields;
}

TEST_P(LinuxKernelExecution, DriverRegistrationTracksMultiInstanceCPUStates) {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Fail : {0, 1, 2, 3}) {
      SCOPED_TRACE(Fail);
      auto Scene = create(Fixture, hotplugRegistration(0, Fail));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      const char *Expected[] = {"0xCD", "0x1C", "0x10", "0x13"};
      EXPECT_EQ(O.getString("return_value"), Expected[Fail]);
      const auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      EXPECT_EQ(D->getString("active"), "0x0");
      EXPECT_EQ(D->getString("consumed"),
                "0x" + llvm::utohexstr(Fail ? Fail : 3));
      const auto *Records = D->getArray("records");
      ASSERT_TRUE(Records);
      ASSERT_EQ(Records->size(), 3u);
      const auto &First = *(*Records)[0].getAsObject();
      const auto &Second = *(*Records)[1].getAsObject();
      EXPECT_EQ(First.getString("cpuhp"), "guest:online");
      EXPECT_EQ(First.getInteger("state"), 201);
      EXPECT_EQ(First.getInteger("dynamic_end"), 231);
      if (Fail != 1) {
        EXPECT_EQ(First.getInteger("assigned_state"), 205);
      } else {
        EXPECT_FALSE(First.get("assigned_state"));
      }
      EXPECT_EQ(First.getString("startup_address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "cpu_online")));
      EXPECT_EQ(First.getString("teardown_address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "cpu_dead")));
      EXPECT_EQ(First.getString("teardown_address"),
                Second.getString("teardown_address"));
      EXPECT_FALSE(Second.get("startup_address") ||
                   Second.get("assigned_state"));
      const unsigned Released = Fail ? Fail - 1 : 3;
      for (unsigned I = 0; I < 3; ++I) {
        const auto &R = *(*Records)[I].getAsObject();
        if (I < Released) {
          EXPECT_EQ(R.getString("status"), "released");
          EXPECT_EQ(R.getInteger("release_order"), Released - I);
        } else {
          EXPECT_EQ(R.getString("status"),
                    I + 1 == Fail ? "failed" : "pending");
        }
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksSingleCPUStateMode) {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    // Mode 2 passes false for the first state's multi_instance flag. It
    // still passes true for the second, independently registered state.
    auto Fields = hotplugRegistration(2);
    Fields.insert(Fields.find(R"("cpuhp")"), R"("multi_instance":false,)");
    auto Scene = create(Fixture, Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Done = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *O = Snapshot.getAsObject();
    EXPECT_EQ(O->getString("return_value"), "0xCD");
    const auto *D = O->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), "0x0");
    auto *Records = D->getArray("records");
    ASSERT_TRUE(Records);
    ASSERT_EQ(Records->size(), 3u);
    EXPECT_EQ((*Records)[0].getAsObject()->getBoolean("multi_instance"), false);
    EXPECT_FALSE((*Records)[1].getAsObject()->get("multi_instance"));
    Fields.replace(Fields.find("false"), 5, "0");
    auto Bad = create(Fixture, Fields);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("multi_instance"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationCallsSingleOnlineCPU) {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode < 7; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_cpu_callbacks","arguments":[)" +
                           std::to_string(Mode) +
                           R"(],"driver_registrations":[)";
      Fields +=
          R"({"cpuhp":"guest:device","multi_instance":false,"online_cpu":0,)";
      Fields +=
          R"("startup":"cpu_setup_device","teardown":"cpu_remove_device",)";
      if (Mode == 6)
        Fields += R"("state":10,"errno":0},)";
      else {
        Fields += R"("state":201,"dynamic_end":231,)";
        Fields += Mode == 2 ? R"("errno":28},)"
                            : R"("assigned_state":205,"errno":0},)";
      }
      Fields += R"({"bus":"virtio","driver":"sensor","errno":)";
      Fields += Mode == 1 ? "19}]" : "0}]";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode == 3 || Mode == 4 || Mode == 5) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Mode == 3   ? "negative errno"
                                       : Mode == 4 ? "nested CPU hotplug"
                                                   : "teardown callback"),
                  std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      EXPECT_EQ(D->getString("active"), "0x0");
      EXPECT_EQ(D->getString("consumed"), Mode == 2 ? "0x1" : "0x2");
      auto *Records = D->getArray("records");
      ASSERT_TRUE(Records);
      ASSERT_EQ(Records->size(), 2u);
      const auto &HP = *(*Records)[0].getAsObject();
      const auto &Child = *(*Records)[1].getAsObject();
      EXPECT_EQ(HP.getInteger("online_cpu"), 0);
      EXPECT_EQ(HP.getInteger("errno"), Mode == 1 ? 19 : Mode == 2 ? 28 : 0);
      if (Mode == 1 || Mode == 2) {
        EXPECT_EQ(HP.getString("status"), "failed");
        EXPECT_EQ(Child.getString("status"), Mode == 1 ? "failed" : "pending");
        if (Mode == 1)
          EXPECT_EQ(HP.getInteger("startup_status"), -19);
        else
          EXPECT_FALSE(HP.get("startup_status"));
        EXPECT_FALSE(HP.get("teardown_status") || HP.get("release_order"));
      } else {
        EXPECT_EQ(HP.getInteger("startup_status"), 0);
        EXPECT_EQ(HP.getInteger("teardown_status"), 0);
        EXPECT_EQ(HP.getInteger("release_order"), 2);
        EXPECT_EQ(Child.getInteger("release_order"), 1);
      }
    }
  }
  for (auto Input :
       {R"("multi_instance":true,"online_cpu":0,)", R"("online_cpu":0,)",
        R"("multi_instance":false,"online_cpu":1,)",
        R"("multi_instance":false,"online_cpu":false,)"}) {
    auto Fields = hotplugRegistration(0);
    Fields.insert(Fields.find(R"("cpuhp")"), Input);
    auto Bad = create("drivers-O2.ko", Fields);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("online_cpu"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationRejectsUndeclaredCPUCallbacks) {
  const char *Why[] = {"",
                       "invocation",
                       "callback mismatch",
                       "callback mismatch",
                       "state or order",
                       "name mismatch",
                       "no matching active",
                       "invocation",
                       "no matching active",
                       "already in use"};
  for (unsigned Mode = 1; Mode <= 9; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = create("drivers-O2.ko", hotplugRegistration(Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why[Mode]), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("consumed"), Mode <= 5   ? "0x0"
                                        : Mode == 9 ? "0x1"
                                                    : "0x3");
    EXPECT_EQ(D->getString("active"), Mode <= 5 || Mode == 8 ? "0x0" : "0x1");
  }
}

std::string LinuxKernelExecution::serialRegistration(unsigned Mode,
                                                     unsigned Layout,
                                                     unsigned Fail, bool Heap) {
  std::string Fields = R"(,"symbol":"guest_serial","arguments":[)";
  Fields += std::to_string(Mode) + "," + std::to_string(Layout) + "]";
  if (Heap)
    Fields += R"(,"heap":{"size":4096,"fill":165})";
  const char *Layouts[] = {"magic", "short", "enum"};
  Fields += R"(,"driver_registrations":[{"tty_alloc":4,"layout":")";
  Fields += GetParam().ISA == GuestArchitecture::X86 ? "ilp32-" : "lp64-";
  Fields += Layouts[Layout];
  Fields += Mode == 16 ? R"(","flags":524)"
            : Layout   ? R"(","flags":12)"
                       : R"(","flags":0)";
  Fields += Fail == 1 ? R"(,"errno":12},)" : R"(,"errno":0},)";
  Fields += R"({"bus_type":"serial_bus","errno":)";
  Fields += Fail == 2 ? "19}," : "0},";
  Fields += R"({"tty":"ttyS","driver_name":"serial","ops":"serial_ops",)";
  Fields += R"("minor_start":64,"major":)";
  Fields += Mode == 14 ? "0" : "4";
  if (Mode == 14 && Fail != 3)
    Fields += R"(,"assigned_major":244)";
  Fields += Fail == 3 ? R"(,"errno":16}])" : R"(,"errno":0}])";
  return Fields;
}

TEST_P(LinuxKernelExecution, DriverRegistrationSerialDriverLifetime) {
  checkTTYDriverLifetime();
}

TEST_P(LinuxI386Execution, DriverRegistrationSerialDriverLifetime) {
  checkTTYDriverLifetime();
}

void LinuxKernelExecution::checkTTYDriverLifetime() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Layout : {0, 1, 2}) {
      SCOPED_TRACE(Layout);
      for (unsigned Fail : {0, 1, 2, 3}) {
        SCOPED_TRACE(Fail);
        const unsigned Mode = Layout == 2 ? 14 : 0;
        auto Scene = create(Fixture, serialRegistration(Mode, Layout, Fail));
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto E = llvm::cantFail(Scene->Run->run());
        ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        auto Snapshot = report(*Scene);
        const auto &O = *Snapshot.getAsObject();
        const char *Result[] = {"0x2A", "0xC", "0x13", "0x10"};
        EXPECT_EQ(O.getString("return_value"), Result[Fail]);
        const auto *H = O.getObject("heap");
        ASSERT_TRUE(H);
        EXPECT_EQ(H->getString("live"), "0x0");
        EXPECT_EQ(H->getString("allocations"), Fail == 1 ? "0x0" : "0x1");
        EXPECT_EQ(H->getString("frees"), H->getString("allocations"));
        const auto *D = O.getObject("driver_registrations");
        ASSERT_TRUE(D);
        EXPECT_EQ(D->getString("active"), "0x0");
        EXPECT_EQ(D->getString("consumed"),
                  "0x" + llvm::utohexstr(Fail ? Fail : 3));
        const auto *Records = D->getArray("records");
        ASSERT_TRUE(Records);
        ASSERT_EQ(Records->size(), 3u);
        const auto &A = *(*Records)[0].getAsObject();
        EXPECT_EQ(A.getInteger("tty_alloc"), 4);
        const char *Suffix[] = {"magic", "short", "enum"};
        const bool ILP32 = GetParam().ISA == GuestArchitecture::X86;
        EXPECT_EQ(A.getString("layout"),
                  std::string(ILP32 ? "ilp32-" : "lp64-") + Suffix[Layout]);
        EXPECT_EQ(A.getString("flags"), Layout ? "0xC" : "0x0");
        EXPECT_EQ(bool(A.get("address")), Fail != 1);
        EXPECT_EQ((*Records)[1].getAsObject()->getString("bus_type"),
                  "serial_bus");
        const auto &T = *(*Records)[2].getAsObject();
        EXPECT_EQ(T.getString("ops_address"),
                  "0x" + llvm::utohexstr(symbol(*Scene->Run, "serial_ops")));
        EXPECT_EQ(T.getString("tty"), "ttyS");
        EXPECT_EQ(T.getInteger("major"), Mode == 14 ? 0 : 4);
        if (Mode == 14 && Fail != 3)
          EXPECT_EQ(T.getInteger("assigned_major"), 244);
        else
          EXPECT_FALSE(T.get("assigned_major"));
        if (!Fail || Fail == 3)
          EXPECT_EQ(A.getString("address"), T.getString("address"));
        const unsigned Released = Fail ? Fail - 1 : 3;
        for (unsigned I = 0; I < 3; ++I) {
          const auto &R = *(*Records)[I].getAsObject();
          if (I < Released) {
            EXPECT_EQ(R.getString("status"), "released");
            EXPECT_EQ(R.getInteger("release_order"), Released - I);
          } else {
            EXPECT_EQ(R.getString("status"),
                      I == Released ? "failed" : "pending");
            EXPECT_FALSE(R.get("release_order"));
          }
        }
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationSerialDriverRejectsInvalidUse) {
  checkTTYDriverFailures();
}

TEST_P(LinuxI386Execution, DriverRegistrationSerialDriverRejectsInvalidUse) {
  checkTTYDriverFailures();
}

void LinuxKernelExecution::checkTTYDriverFailures() {
  const bool ILP32 = GetParam().ISA == GuestArchitecture::X86;
  auto Wrong = serialRegistration(0, 1);
  const std::string Prefix = ILP32 ? "ilp32-" : "lp64-";
  Wrong.replace(Wrong.find(Prefix), Prefix.size(), ILP32 ? "lp64-" : "ilp32-");
  auto BadWidth = create("drivers-O2.ko", Wrong);
  ASSERT_FALSE(bool(BadWidth));
  EXPECT_NE(llvm::toString(BadWidth.takeError()).find("pointer width"),
            std::string::npos);
  const char *Why[] = {"explicit heap",
                       "owner or flags",
                       "or allocator",
                       "no matching active TTY",
                       "reference count",
                       "line array",
                       "owner",
                       "name mismatch",
                       "normal serial",
                       "operations",
                       "operations",
                       "",
                       "before the last put",
                       "no matching active TTY",
                       "",
                       "live allocation"};
  for (unsigned Mode = 0; Mode <= 15; ++Mode) {
    if (Mode == 14)
      continue;
    SCOPED_TRACE(Mode);
    auto Scene =
        create("drivers-O2.ko", serialRegistration(Mode, 1, 0, Mode != 0));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    if (Mode == 11) {
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getObject("heap")->getString("live"), "0x1");
      EXPECT_EQ(O.getObject("driver_registrations")->getString("active"),
                "0x3");
      continue;
    }
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why[Mode]), std::string::npos) << E.Diagnostic;
  }
  for (
      auto Bad :
      {R"({"tty_alloc":0,"flags":12,"layout":"lp64-short","errno":0})",
       R"({"tty_alloc":4097,"flags":12,"layout":"lp64-short","errno":0})",
       R"({"tty_alloc":1,"flags":4,"layout":"lp64-short","errno":0})",
       R"({"tty_alloc":1,"flags":12,"layout":"guess","errno":0})",
       R"({"tty_alloc":1,"flags":12,"errno":0})",
       R"({"tty":"ttyS","driver_name":"x","ops":"serial_ops","major":0,"minor_start":0,"errno":0})",
       R"({"tty":"ttyS","driver_name":"x","ops":"serial_ops","major":4,"assigned_major":4,"minor_start":0,"errno":0})",
       R"({"tty":"ttyS","driver_name":"x","ops":"__this_module","major":4,"minor_start":0,"errno":0})",
       R"({"tty":"ttyS","driver_name":"x","ops":"guest_serial","major":4,"minor_start":0,"errno":0})"}) {
    SCOPED_TRACE(Bad);
    auto Scene = create(
        "drivers-O2.ko",
        std::string(R"(,"symbol":"guest_serial","driver_registrations":[)") +
            Bad + "]");
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationSerialInitialSpeeds) {
  checkTTYDriverBaud();
}

TEST_P(LinuxI386Execution, DriverRegistrationSerialInitialSpeeds) {
  checkTTYDriverBaud();
}

void LinuxKernelExecution::checkTTYDriverBaud() {
  for (unsigned Layout : {1, 2}) {
    for (unsigned Mode : {16, 17, 18}) {
      SCOPED_TRACE(Layout);
      SCOPED_TRACE(Mode);
      auto Scene = create("drivers-O2.ko", serialRegistration(Mode, Layout));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      if (Mode != 16) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        EXPECT_NE(E.Diagnostic.find(Mode == 17 ? "live allocation"
                                               : "precede registration"),
                  std::string::npos)
            << E.Diagnostic;
        continue;
      }
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getObject("kernel_calls")
                    ->getString("tty_termios_encode_baud_rate"),
                "0x5");
      EXPECT_EQ(O.getObject("heap")->getString("live"), "0x0");
    }
  }
}

std::string serialArray(unsigned Mode) {
  std::string Fields = R"(,"symbol":"guest_serial_array","arguments":[)";
  Fields += std::to_string(Mode) + R"(],"driver_registrations":[)";
  std::string Entry = Mode == 4 ? R"({"usb_serial":"unterminated_group",)"
                                : R"({"usb_serial":"usb_group",)";
  if (Mode == 12)
    Entry = R"({"usb_serial":"changed_group",)";
  Entry += R"("driver_name":"group","ids":"usb_ids","drivers":)";
  if (Mode == 8)
    Entry += R"(["bridge","sensor"])";
  else if (Mode == 10)
    Entry += R"(["sensor","sensor"])";
  else if (Mode == 11)
    Entry += R"(["sensor"])";
  else
    Entry += R"(["sensor","bridge"])";
  Entry += Mode == 9 ? R"(,"errno":19})" : R"(,"errno":0})";
  const std::string Platform =
      R"({"bus":"platform","driver":"sensor","errno":0})";
  if (Mode == 13)
    Fields += Platform + ",";
  Fields += Entry;
  if (Mode == 6)
    Fields += "," + Entry;
  if (Mode == 14)
    Fields += "," + Platform;
  return Fields + "]";
}

TEST_P(LinuxKernelExecution, DriverRegistrationUSBSerialArray) {
  checkUSBSerialArray();
}

TEST_P(LinuxI386Execution, DriverRegistrationUSBSerialArray) {
  checkUSBSerialArray();
}

void LinuxKernelExecution::checkUSBSerialArray() {
  for (unsigned Mode = 0; Mode <= 11; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = create("drivers-O2.ko", serialArray(Mode));
    if (Mode >= 10) {
      ASSERT_FALSE(bool(Scene));
      llvm::consumeError(Scene.takeError());
      continue;
    }
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    const auto *D = O.getObject("driver_registrations");
    ASSERT_TRUE(D);
    if (Mode >= 2 && Mode <= 8) {
      const char *Why[] = {"",
                           "",
                           "owner or ID table",
                           "name mismatch",
                           "NULL-terminated",
                           "owner or ID table",
                           "already active",
                           "no matching active",
                           "array order"};
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find(Why[Mode]), std::string::npos)
          << E.Diagnostic;
      EXPECT_EQ(D->getString("consumed"),
                Mode == 6 || Mode == 7 ? "0x1" : "0x0");
      continue;
    }
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    EXPECT_EQ(O.getString("return_value"), Mode == 9 ? "0x13" : "0x2A");
    EXPECT_EQ(D->getString("active"), "0x0");
    const auto &Group = *(*D->getArray("records"))[0].getAsObject();
    EXPECT_EQ(Group.getString("status"), Mode == 9 ? "failed" : "released");
    EXPECT_EQ(Group.getString("address"),
              "0x" + llvm::utohexstr(symbol(*Scene->Run, "usb_group")));
    EXPECT_EQ(Group.getString("ids_address"),
              "0x" + llvm::utohexstr(symbol(*Scene->Run, "usb_ids")));
    auto *Targets = Group.getArray("driver_addresses");
    ASSERT_TRUE(Targets);
    ASSERT_EQ(Targets->size(), 2u);
    EXPECT_EQ((*Targets)[0].getAsString(),
              "0x" + llvm::utohexstr(symbol(*Scene->Run, "sensor")));
    EXPECT_EQ((*Targets)[1].getAsString(),
              "0x" + llvm::utohexstr(symbol(*Scene->Run, "bridge")));
  }
}

std::string LinuxKernelExecution::serialCore(unsigned Mode, unsigned Fail) {
  const bool ILP32 = GetParam().ISA == GuestArchitecture::X86;
  std::string Fields = R"(,"symbol":"guest_serial_core","arguments":[)";
  Fields += std::to_string(Mode) + R"(],"heap":{"size":4096,"fill":165},)";
  Fields += R"("driver_registrations":[{"bus_type":"serial_bus","errno":0},)";
  Fields +=
      R"({"usb_heap":"guest_usb","module_name":"guest_drivers","size":64,)";
  Fields += ILP32 ? R"("driver_offset":8,"attach_empty":true,"errno":)"
                  : R"("driver_offset":16,"attach_empty":true,"errno":)";
  Fields += Fail == 2 ? "19}," : "0},";
  Fields += R"({"usb_serial_driver":"serial_child","bus_type":"serial_bus",)";
  Fields += ILP32 ? R"("driver_offset":12,"usb_driver_offset":44,)"
                  : R"("driver_offset":16,"usb_driver_offset":64,)";
  Fields += R"("remove_file":"child_file","errno":)";
  Fields += Fail == 3 ? "16}]" : "0}]";
  return Fields;
}

TEST_P(LinuxKernelExecution,
       DriverRegistrationUSBSerialMemberCannotRegisterTwice) {
  checkUSBSerialMemberCannotRegisterTwice();
}

TEST_P(LinuxI386Execution,
       DriverRegistrationUSBSerialMemberCannotRegisterTwice) {
  checkUSBSerialMemberCannotRegisterTwice();
}

void LinuxKernelExecution::checkUSBSerialMemberCannotRegisterTwice() {
  for (unsigned Mode : {13, 14}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("drivers-O2.ko", serialArray(Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find("overlapping active"), std::string::npos)
        << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *R = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(R);
    EXPECT_EQ(R->getString("active"), "0x1");
    EXPECT_EQ(R->getString("consumed"), "0x1");
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationUSBSerialCore) {
  checkUSBSerialCore();
}

TEST_P(LinuxI386Execution, DriverRegistrationUSBSerialCore) {
  checkUSBSerialCore();
}

void LinuxKernelExecution::checkUSBSerialCore() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Fail : {0, 2, 3}) {
      SCOPED_TRACE(Fail);
      auto Scene = create(Fixture, serialCore(0, Fail));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Fail == 2   ? "0x13"
                                             : Fail == 3 ? "0x10"
                                                         : "0x2A");
      EXPECT_EQ(O.getObject("heap")->getString("live"), "0x0");
      const auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      EXPECT_EQ(D->getString("active"), "0x0");
      const auto *Rows = D->getArray("records");
      ASSERT_TRUE(Rows);
      ASSERT_EQ(Rows->size(), 3u);
      const auto &Bus = *(*Rows)[0].getAsObject();
      const auto &Host = *(*Rows)[1].getAsObject();
      const auto &Child = *(*Rows)[2].getAsObject();
      EXPECT_EQ(Bus.getInteger("release_order"), Fail ? Fail - 1 : 3);
      EXPECT_EQ(Child.getString("bus_address"), Bus.getString("address"));
      EXPECT_EQ(Host.getBoolean("attached"), !Fail);
      EXPECT_EQ(Child.getBoolean("removed"), !Fail);
      if (Fail == 2) {
        EXPECT_EQ(Host.getString("status"), "failed");
        EXPECT_EQ(Child.getString("status"), "pending");
        EXPECT_FALSE(Child.get("usb_driver"));
      } else {
        EXPECT_EQ(Host.getInteger("release_order"), Fail ? 1 : 2);
        EXPECT_EQ(Child.getString("usb_driver"), Host.getString("address"));
        EXPECT_EQ(Child.getString("status"), Fail ? "failed" : "released");
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationUSBSerialDetach) {
  checkUSBSerialDetach();
}

TEST_P(LinuxI386Execution, DriverRegistrationUSBSerialDetach) {
  checkUSBSerialDetach();
}

void LinuxKernelExecution::checkUSBSerialDetach() {
  for (unsigned Mode : {13, 14}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("drivers-O2.ko", serialCore(Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    const auto *Rows = O.getObject("driver_registrations")->getArray("records");
    ASSERT_TRUE(Rows);
    ASSERT_EQ(Rows->size(), 3u);
    EXPECT_EQ((*Rows)[1].getAsObject()->getInteger("release_order"), 1);
    EXPECT_EQ((*Rows)[2].getAsObject()->getBoolean("removed"), true);
    if (Mode == 14) {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find("or allocator"), std::string::npos)
          << E.Diagnostic;
      EXPECT_EQ(O.getObject("heap")->getString("live"), "0x1");
      EXPECT_EQ((*Rows)[2].getAsObject()->getString("status"), "active");
    } else {
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getObject("heap")->getString("live"), "0x0");
      EXPECT_EQ((*Rows)[2].getAsObject()->getInteger("release_order"), 2);
    }
  }
  auto Changed = create("drivers-O2.ko", serialArray(12));
  ASSERT_TRUE(bool(Changed)) << llvm::toString(Changed.takeError());
  auto E = llvm::cantFail(Changed->Run->run());
  EXPECT_EQ(E.State, ExecutionRunState::Failed);
  EXPECT_NE(E.Diagnostic.find("array order"), std::string::npos)
      << E.Diagnostic;
  auto Snapshot = report(*Changed);
  EXPECT_EQ(Snapshot.getAsObject()
                ->getObject("driver_registrations")
                ->getString("active"),
            "0x1");
}

TEST_P(LinuxKernelExecution, DriverRegistrationUSBSerialOwnership) {
  checkUSBSerialOwnership();
}

TEST_P(LinuxI386Execution, DriverRegistrationUSBSerialOwnership) {
  checkUSBSerialOwnership();
}

void LinuxKernelExecution::checkUSBSerialOwnership() {
  const char *Why[] = {"",
                       "declared guest allocation",
                       "or allocator",
                       "attach requires",
                       "serial bus",
                       "module owner",
                       "parent",
                       "bus still has",
                       "still has registered",
                       "no matching active",
                       "attach requires",
                       "attribute removal",
                       "attribute removal"};
  for (unsigned Mode = 1; Mode <= 12; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = create("drivers-O2.ko", serialCore(Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why[Mode]), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getObject("heap")->getString("live"),
              "0x1");
  }
  for (
      auto Bad :
      {R"({"usb_serial":"usb_group","driver_name":"x","ids":"usb_ids","drivers":[],"errno":0})",
       R"({"usb_heap":"x","module_name":"guest_drivers","size":64,"driver_offset":16,"errno":0})",
       R"({"usb_heap":"x","module_name":"guest_drivers","size":64,"driver_offset":56,"attach_empty":true,"errno":0})",
       R"({"usb_heap":"x","module_name":"guest_drivers","size":63,"driver_offset":8,"attach_empty":true,"errno":0})",
       R"({"usb_heap":"x","module_name":"guest_drivers","size":64,"driver_offset":6,"attach_empty":true,"errno":0})",
       R"({"usb_serial_driver":"serial_child","bus_type":"serial_bus","driver_offset":16,"usb_driver_offset":24,"errno":0})",
       R"({"usb_serial_driver":"serial_child","bus_type":"serial_bus","driver_offset":16,"usb_driver_offset":42,"errno":0})",
       R"({"usb_serial_driver":"serial_child","bus_type":"serial_bus","driver_offset":16,"usb_driver_offset":96,"errno":0})"}) {
    SCOPED_TRACE(Bad);
    auto Scene = create(
        "drivers-O2.ko",
        std::string(
            R"(,"symbol":"guest_serial_core","driver_registrations":[)") +
            Bad + "]");
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationOnlyDestroysEmptyIDRs) {
  checkEmptyIDR();
}

void LinuxKernelExecution::checkEmptyIDR() {
  const char *Why[] = {"", "lock is busy", "empty array",
                       "IDR initialization flags", "IDR initialization flags"};
  for (unsigned Mode = 0; Mode <= 4; ++Mode) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_idr_cleanup","arguments":[)";
    Fields += std::to_string(Mode) + (Mode == 4 ? ",25]" : ",28]");
    Fields += R"(,"spinlock_layout":"qspinlock","xarray_mark_shift":28)";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    if (Mode) {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find(Why[Mode]), std::string::npos)
          << E.Diagnostic;
    } else {
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
    }
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyOnlyAnswersExplicitRescheduleCheck) {
  checkReschedulePolicy();
}

void LinuxKernelExecution::checkReschedulePolicy() {
  for (bool Declared : {false, true}) {
    std::string Fields = R"(,"symbol":"guest_reschedule")";
    if (Declared)
      Fields += R"(,"driver_policy":{"need_resched":false})";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    if (!Declared) {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find("__cond_resched"), std::string::npos);
      continue;
    }
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("__cond_resched"), "0x1");
    if (X64 || GetParam().ISA == GuestArchitecture::X86) {
      EXPECT_EQ(Calls->getString("__SCT__might_resched"), "0x1");
      EXPECT_EQ(Calls->getString("__SCT__cond_resched"), "0x1");
    }
    ASSERT_TRUE(O.getObject("driver_policy"));
    EXPECT_EQ(O.getObject("driver_policy")->getBoolean("need_resched"), false);
  }
}

TEST_P(LinuxKernelExecution,
       DriverRegistrationDynamicMajorRequiresAnEmptyBucket) {
  for (unsigned Mode : {0, 1, 2}) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_major_collision","arguments":[)";
    Fields +=
        std::to_string(Mode) +
        R"(],"driver_registrations":[{"block":"disk1","major":260,"errno":0},)";
    Fields +=
        Mode == 2
            ? R"({"block":"disk2","major":260,"errno":0}])"
            : R"({"block":"disk2","major":0,"assigned_major":5,"errno":0}])";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    if (Mode == 1) {
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), "0x5");
    } else {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find("major already in use"), std::string::npos)
          << E.Diagnostic;
    }
    auto *D = O.getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), Mode == 1 ? "0x0" : "0x1");
    EXPECT_EQ(D->getString("consumed"), Mode == 1 ? "0x2" : "0x1");
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationRejectsInvalidResources) {
  for (
      auto Records :
      {R"([{"bus":"platform","driver":"legacy_driver","owner_offset":16,"errno":0}])",
       R"([{"bus":"virtio","driver":"legacy_driver","owner_offset":0,"errno":0}])",
       R"([{"bus":"sdio","driver":"legacy_driver","owner_offset":15,"errno":0}])",
       R"([{"bus":"sdio","driver":"legacy_driver","owner_is_null":true,"errno":0}])",
       R"([{"bus":"virtio","driver":"legacy_driver","owner_offset":16,"owner_is_null":1,"errno":0}])",
       R"([{"bus":"acpi","driver":"legacy_driver","owner_offset":32,"errno":0}])",
       R"([{"vsock":"guest_transport","features":0,"errno":0}])",
       R"([{"vsock":"guest_transport","features":16,"errno":0}])",
       R"([{"vsock":"guest_transport","features":4294967298,"errno":0}])",
       R"([{"vsock":"guest_transport","errno":0}])",
       R"([{"filesystem":"guest_filesystem","features":2,"errno":0}])",
       R"([{"sas":"sensor","transport":8,"errno":0}])",
       R"([{"sas_domain":"sensor","transport":1}])",
       R"([{"fc_transport":"sensor","transport":8,"errno":0}])",
       R"([{"fc_transport":"sensor","transport":8},{"spi_transport":"controller","transport":8}])",
       R"([{"sas":"sensor","transport":8},{"sas_domain":"controller","transport":8}])",
       R"([{"sas":"sensor","transport":8},{"workqueue":"a","queue":8,"flags":0,"max_active":0}])",
       R"([{"workqueue":"a","queue":8,"flags":0,"max_active":0},{"sas":"sensor","transport":8}])",
       R"([{"cpuhp":"a","state":0,"startup":"cpu_online","errno":0}])",
       R"([{"cpuhp":"a","state":10,"errno":0}])",
       R"([{"cpuhp":"a","state":10,"teardown":"sensor","errno":0}])",
       R"([{"cpuhp":"a","state":10,"startup":"absent","errno":0}])",
       R"([{"cpuhp":"a","state":10,"startup":"cpu_online","assigned_state":10,"errno":0}])",
       R"([{"cpuhp":"a","state":201,"startup":"cpu_online","dynamic_end":231,"errno":0}])",
       R"([{"cpuhp":"a","state":201,"startup":"cpu_online","dynamic_end":200,"errno":28}])",
       R"([{"cpuhp":"a","state":201,"startup":"cpu_online","dynamic_end":231,"assigned_state":232,"errno":0}])",
       R"([{"cpuhp":"a","state":201,"startup":"cpu_online","dynamic_end":231,"assigned_state":210,"errno":28}])",
       R"([{"block":"disk","major":0,"errno":0}])",
       R"([{"block":"disk","major":0,"assigned_major":255,"errno":0}])",
       R"([{"block":"disk","major":0,"assigned_major":0,"errno":0}])",
       R"([{"block":"disk","major":0,"assigned_major":1,"errno":16}])",
       R"([{"block":"disk","major":1,"assigned_major":2,"errno":0}])",
       R"([{"block":"disk","major":512,"errno":0}])",
       R"([{"block":"disk","major":1,"errno":4096}])",
       R"([{"block":"0123456789ABCDEF","major":1,"errno":0}])",
       R"([{"workqueue":"task","queue":0,"max_active":0}])",
       R"([{"workqueue":"task","queue":8,"flags":1,"max_active":0,"errno":0}])",
       R"([{"workqueue":"task","queue":7,"flags":0,"max_active":0}])",
       R"([{"workqueue":"task","queue":0,"flags":4294967296,"max_active":0}])",
       R"([{"workqueue":"task","queue":0,"flags":1,"max_active":2147483648}])",
       R"([{"workqueue":"task","queue":"0xfffffffffffffff8","flags":0,"max_active":0}])",
       R"([{"workqueue":"a","queue":8,"flags":0,"max_active":0},{"workqueue":"b","queue":8,"flags":0,"max_active":0}])"}) {
    SCOPED_TRACE(Records);
    auto Scene = create("drivers-O2.ko",
                        std::string(R"(,"driver_registrations":)") + Records);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationDistinguishesUSBDeviceDriver) {
  checkUSBSelection();
}

void LinuxKernelExecution::checkUSBSelection() {
  for (unsigned Fail : {0, 1, 2}) {
    SCOPED_TRACE(Fail);
    std::string Fields =
        R"(,"symbol":"guest_usb_selector","driver_registrations":[)";
    Fields += R"({"bus":"usb_device","driver":"controller","errno":)";
    Fields += Fail == 1 ? "19}," : "0},";
    Fields +=
        R"({"bus":"usb","driver":"bridge","module_name":"guest_drivers","errno":)";
    Fields += Fail == 2 ? "16}]" : "0}]";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    const char *Expected[] = {"0x0", "0x13", "0x10"};
    EXPECT_EQ(O.getString("return_value"), Expected[Fail]);
    const auto *D = O.getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), Fail == 2 ? "0x1" : "0x0");
    const auto *Records = D->getArray("records");
    ASSERT_TRUE(Records);
    ASSERT_EQ(Records->size(), 2u);
    const auto &Device = *(*Records)[0].getAsObject();
    EXPECT_EQ(Device.getString("bus"), "usb_device");
    EXPECT_FALSE(Device.get("module_name"));
    EXPECT_EQ(Device.getString("status"), Fail == 1   ? "failed"
                                          : Fail == 2 ? "active"
                                                      : "released");
    if (!Fail) {
      EXPECT_EQ(Device.getInteger("release_order"), 2);
      EXPECT_EQ((*Records)[1].getAsObject()->getInteger("release_order"), 1);
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationMatchesSASHandlesOnRelease) {
  checkTransportHandles(true);
}

TEST_P(LinuxKernelExecution, DriverRegistrationDistinguishesFCAndSPI) {
  checkTransportHandles(false);
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksTransportHandles) {
  checkTransportHandles(true);
  checkTransportHandles(false);
  for (auto Value : {"0xFFFFF008", "0x100000000"}) {
    std::string Fields =
        R"(,"symbol":"guest_fc_spi","driver_registrations":[{"fc_transport":"sensor","transport":")";
    Fields += Value;
    Fields += R"("}])";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_FALSE(bool(Scene)) << Value;
    EXPECT_NE(llvm::toString(Scene.takeError())
                  .find("invalid i386 driver resource handle"),
              std::string::npos);
  }
}

void LinuxKernelExecution::checkTransportHandles(bool SAS) {
  SCOPED_TRACE(SAS);
  for (unsigned Mode : {0, 1, 2, 3, 4}) {
    SCOPED_TRACE(Mode);
    std::string Fields = SAS ? R"(,"symbol":"guest_sas","arguments":[)"
                             : R"(,"symbol":"guest_fc_spi","arguments":[)";
    Fields += std::to_string(Mode) + R"(],"driver_registrations":[)";
    Fields += SAS ? R"({"sas":"sensor","transport":)"
                  : R"({"fc_transport":"sensor","transport":)";
    Fields += Mode == 3 ? "0}," : R"("0x4B000000"},)";
    Fields += SAS ? R"({"sas_domain":"controller","transport":)"
                  : R"({"spi_transport":"controller","transport":)";
    Fields += Mode == 4 ? "0}]" : R"("0x4B001000"}])";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    const auto *D = O.getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), Mode == 1 ? "0x2" : "0x0");
    if (Mode == 1 || Mode == 2) {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find("no matching active driver"),
                std::string::npos);
      continue;
    }
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    EXPECT_EQ(O.getString("return_value"), Mode ? "0xC" : "0x2A");
    const auto *Records = D->getArray("records");
    ASSERT_TRUE(Records);
    ASSERT_EQ(Records->size(), 2u);
    const auto &First = *(*Records)[0].getAsObject();
    const auto &Second = *(*Records)[1].getAsObject();
    EXPECT_EQ(First.getString("transport"), Mode == 3 ? "0x0" : "0x4B000000");
    EXPECT_EQ(Second.getString("transport"), Mode == 4 ? "0x0" : "0x4B001000");
    EXPECT_FALSE(First.get("errno") || Second.get("errno"));
    EXPECT_EQ(First.getString("status"), Mode == 3 ? "failed" : "released");
    EXPECT_EQ(Second.getString("status"), Mode == 3   ? "pending"
                                          : Mode == 4 ? "failed"
                                                      : "released");
    if (Mode != 3) {
      EXPECT_EQ(First.getInteger("release_order"), Mode == 4 ? 1 : 2);
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationReleasesISCSITemplate) {
  checkISCSITransport();
}

TEST_P(LinuxI386Execution, DriverRegistrationReleasesISCSITemplate) {
  checkISCSITransport();
}

void LinuxKernelExecution::checkISCSITransport() {
  for (unsigned Mode : {0, 1, 2}) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_iscsi","arguments":[)";
    Fields += std::to_string(Mode);
    Fields +=
        R"(],"driver_registrations":[{"iscsi_transport":"sensor","transport":)";
    Fields += Mode == 2 ? "0}]" : R"("0x4B000000"}])";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    const auto *D = O.getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), Mode == 1 ? "0x1" : "0x0");
    if (Mode == 1) {
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
      EXPECT_NE(Stop.Diagnostic.find("no matching active driver"),
                std::string::npos);
      continue;
    }
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    EXPECT_EQ(O.getString("return_value"), Mode ? "0xC" : "0x2A");
    const auto *Rows = D->getArray("records");
    ASSERT_TRUE(Rows);
    ASSERT_EQ(Rows->size(), 1u);
    EXPECT_EQ((*Rows)[0].getAsObject()->getString("status"),
              Mode ? "failed" : "released");
  }
}

TEST_P(LinuxKernelExecution, NetDeviceRunsGuestSetupAndReleasesTheAddress) {
  const char *Messages[] = {
      "",                                               // 0
      "",                                               // 1
      "",                                               // 2
      "net_device allocation",                          // 3
      "unexpected net_device_ops",                      // 4
      "unexpected net_device contents",                 // 5
      "duplicate ether_setup",                          // 6
      "six-byte address",                               // 7
      "unicast Ethernet",                               // 8
      "unexpected net_device contents",                 // 9
      "under RTNL",                                     // 10
      "RTNL state",                                     // 11
      "RTNL state",                                     // 12
      "invalid net_device release",                     // 13
      "no matching live net_device",                    // 14
      "unexpected net_device contents",                 // 15
      "unexpected net_device address",                  // 16
      "allocator",                                      // 17
      "name pattern mismatch",                          // 18
      "unbalanced net_device",                          // 19
      "allocator",                                      // 20
      "",                                               // 21
      "six-byte address",                               // 22
      "insufficient guest heap for net_device address", // 23
      "aliases guest memory",                           // 24
  };
  for (auto File : {"netdevice-O0.ko", "netdevice-O2.ko"}) {
    for (size_t Mode = 0; Mode < std::size(Messages); ++Mode) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_interface","arguments":[)";
      Fields += std::to_string(Mode);
      Fields += R"(],"import_data":{"init_net":{"size":4096}},
        "heap":{"size":4096,"fill":165},
        "import_kinds":{"eth_mac_addr":"opaque","eth_validate_addr":"opaque"},
        "driver_registrations":[{"net_device":"nd%d","setup":"configure",
        "ops":"methods","start_xmit":"transmit","unit":3,)";
      Fields += Mode == 2 ? R"("errno":19,)" : R"("ifindex":7,"errno":0,)";
      Fields += Mode == 24 ? R"("header_ops":"0x60000000",)"
                           : R"("header_ops":"0x4d00e000",)";
      Fields +=
          Mode == 23 ? R"("layout":{"size":4096,)" : R"("layout":{"size":512,)";
      Fields +=
          R"("ops_size":96,"name":0,"flags":16,"priv_flags":24,"netdev_ops":32,
        "ifindex":40,"hard_header_len":44,"mtu":20,"min_mtu":48,"max_mtu":52,
        "type":46,"min_header_len":56,"name_assign_type":57,"header_ops":64,"addr_len":58,
        "dev_addr":72,"broadcast":80,"num_tx_queues":112,"real_num_tx_queues":116,"num_rx_queues":120,
        "real_num_rx_queues":124,"tx_queue_len":128,"reg_state":59,"needs_free_netdev":60,"priv_destructor":136,
        "nd_net":144,"dev_addr_shadow":152}}])";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &D = *Root.getObject("driver_registrations");
      auto &Row = *D.getArray("records")->front().getAsObject();
      auto &Heap = *Root.getObject("heap");
      if (*Messages[Mode]) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Messages[Mode]), std::string::npos)
            << Stop.Diagnostic;
        bool BeforeSetup = Mode == 3 || Mode == 4 || Mode == 23 || Mode == 24;
        EXPECT_EQ(Heap.getString("live"),
                  BeforeSetup || Mode == 14 ? "0x0" : "0x2");
        if (BeforeSetup)
          EXPECT_EQ(Row.getString("status"), "pending");
        if (Mode == 11 || Mode == 12 || Mode == 13 || Mode == 16 || Mode == 17)
          EXPECT_EQ(Row.getString("status"), "active");
        if (Mode == 14)
          EXPECT_EQ(Row.getString("status"), "released");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      EXPECT_EQ(Heap.getString("live"), "0x0");
      EXPECT_EQ(Heap.getString("allocations"), "0x2");
      EXPECT_EQ(Heap.getString("frees"), "0x2");
      EXPECT_EQ(Row.getString("phase"), "freed");
      EXPECT_EQ(Row.getInteger("release_order"), 1);
      EXPECT_EQ(Row.getString("status"), Mode == 2 ? "failed" : "released");
      EXPECT_EQ(Row.getBoolean("rtnl_locked"), false);
      EXPECT_EQ(Row.getInteger("ifindex"), Mode == 2 || Mode == 21 ? 0 : 7);
      EXPECT_EQ(Row.getString("name"), Mode == 21 ? "nd%d" : "nd3");
      EXPECT_EQ(Row.getString("address_hex"), "123456789ABC");
      EXPECT_EQ(Row.getInteger("type"), 803);
      EXPECT_EQ(Row.getInteger("mtu"), 1500);
      EXPECT_EQ(Row.getString("priv_flags"), "0xA0820");
      EXPECT_FALSE(Root.getObject("kernel_calls")->get("eth_mac_addr"));
    }
  }
}

TEST_P(LinuxKernelExecution, PerNetRunsGuestInitAndExitWithPrivateStorage) {
  const char *Messages[] = {"",
                            "",
                            "operations mismatch",
                            "operations mismatch",
                            "namespace table mismatch",
                            "allocator",
                            "no matching active pernet",
                            "no matching active pernet",
                            "invalid pernet init status",
                            "ID or init_net.gen mismatch",
                            "",
                            "ID or init_net.gen mismatch",
                            "ID or init_net.gen mismatch",
                            "insufficient guest heap for pernet data"};
  for (auto File : {"pernet-O0.ko", "pernet-O2.ko"}) {
    for (size_t Mode = 0; Mode < std::size(Messages); ++Mode) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_pernet","arguments":[)";
      Fields += std::to_string(Mode);
      Fields += R"(],"import_data":{"init_net":{"size":4096,"writable":true}},
        "heap":{"size":4096,"fill":165},"spinlock_layout":"qspinlock",
        "xarray_mark_shift":27,"driver_registrations":[{)";
      Fields += Mode == 10 ? R"("pernet_subsys":"subsystems","id":17,)"
                           : R"("pernet_device":"devices","id":3,)";
      Fields += R"("init":"start_net","exit":"stop_net","id_symbol":"net_id",
                    "gen_offset":96,"private_size":)";
      Fields += Mode == 13 ? "8192}]" : "32}]";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &D = *Root.getObject("driver_registrations");
      auto &Row = *D.getArray("records")->front().getAsObject();
      auto &Heap = *Root.getObject("heap");
      if (*Messages[Mode]) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Messages[Mode]), std::string::npos)
            << Stop.Diagnostic;
        bool Unregistered = Mode == 6;
        bool BeforeInit =
            Mode == 2 || Mode == 3 || Mode == 9 || Mode == 12 || Mode == 13;
        EXPECT_EQ(Heap.getString("live"),
                  BeforeInit || Unregistered ? "0x0" : "0x2");
        EXPECT_EQ(Row.getString("status"), Unregistered ? "released"
                                           : Mode == 7 || Mode == 11
                                               ? "active"
                                               : "pending");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      EXPECT_EQ(Heap.getString("live"), "0x0");
      EXPECT_EQ(Heap.getString("allocations"), "0x2");
      EXPECT_EQ(Heap.getString("frees"), "0x2");
      EXPECT_EQ(Row.getInteger("size"), Mode == 10 ? 64 : 72);
      EXPECT_EQ(Row.getInteger("errno"), Mode == 1 ? 12 : 0);
      EXPECT_EQ(Row.getString("status"), Mode == 1 ? "failed" : "released");
      EXPECT_EQ(Row.getString("init_net"), Root.getObject("declared_imports")
                                               ->getObject("init_net")
                                               ->getString("address"));
      const auto &Calls = *Root.getObject("kernel_calls");
      if (Mode == 1) {
        EXPECT_FALSE(Calls.get("ida_alloc_range"));
        EXPECT_FALSE(Calls.get("unregister_pernet_device"));
      } else {
        EXPECT_EQ(Calls.getString("ida_alloc_range"), "0x1");
        EXPECT_EQ(Calls.getString("ida_free"), "0x1");
        EXPECT_EQ(Row.getInteger("release_order"), 1);
      }
    }
  }
}

TEST_P(LinuxKernelExecution, PerNetExitOnlyChecksLinksAndRTNL) {
  const char *Messages[] = {"",
                            "",
                            "unbalanced pernet",
                            "unbalanced pernet",
                            "holding the RTNL lock",
                            "operations mismatch",
                            "operations mismatch",
                            "namespace table mismatch",
                            "no matching active pernet",
                            "driver_policy.network_devices=none"};
  for (auto File : {"netns-O0.ko", "netns-O2.ko"}) {
    for (size_t Mode = 0; Mode < std::size(Messages); ++Mode) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_exit_only","arguments":[)";
      Fields += std::to_string(Mode);
      Fields += R"(],"heap":{"size":4096,"fill":165},
        "import_data":{"init_net":{"size":4096,"writable":true}},
        "driver_registrations":[{"pernet_device":"namespaces","exit":"depart"}])";
      if (Mode != 1 && Mode != 9)
        Fields += R"(,"driver_policy":{"network_devices":"none"})";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (*Messages[Mode]) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Messages[Mode]), std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      auto &Heap = *Root.getObject("heap");
      EXPECT_EQ(Heap.getString("live"), "0x0");
      EXPECT_EQ(Heap.getString("peak_bytes"), "0x10");
      EXPECT_EQ(Heap.getString("allocations"), "0x1");
      EXPECT_EQ(Heap.getString("frees"), "0x1");
      auto &D = *Root.getObject("driver_registrations");
      EXPECT_EQ(D.getString("active"), "0x0");
      auto &Row = *D.getArray("records")->front().getAsObject();
      EXPECT_EQ(Row.getString("status"), "released");
      EXPECT_EQ(Row.getString("exit"), "depart");
      EXPECT_EQ(Row.getInteger("release_order"), 1);
      EXPECT_EQ(Row.getString("init_net"), Root.getObject("declared_imports")
                                               ->getObject("init_net")
                                               ->getString("address"));
      for (auto Key : {"init", "id", "id_symbol", "private_size",
                       "private_data", "gen_offset", "net_generic"})
        EXPECT_FALSE(Row.get(Key)) << Key;
      if (Mode == 0) {
        EXPECT_EQ(Row.getString("rtnl_pairs"), "0x1");
        EXPECT_EQ(Row.getBoolean("rtnl_locked"), false);
      } else {
        EXPECT_FALSE(Row.get("rtnl_pairs"));
        EXPECT_FALSE(Row.get("rtnl_locked"));
      }
    }
  }
}

TEST_P(LinuxKernelExecution, PerNetCallbacksNeedNoPrivateSlot) {
  for (auto File : {"pernet-O0.ko", "pernet-O2.ko"}) {
    for (unsigned Fail : {0u, 1u}) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Fail);
      std::string Fields = R"(,"symbol":"guest_shared_net","arguments":[)";
      Fields += std::to_string(Fail);
      Fields += R"(],"heap":{"size":4096,"fill":165},
        "import_data":{"init_net":{"size":4096,"writable":true}},
        "driver_registrations":[{"pernet_device":"shared",
        "init":"start_shared","exit":"stop_shared"}])";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      auto &Heap = *Root.getObject("heap");
      EXPECT_EQ(Heap.getString("live"), "0x0");
      EXPECT_EQ(Heap.getString("peak_bytes"), "0x10");
      auto &Registry = *Root.getObject("driver_registrations");
      auto &Row = *Registry.getArray("records")->front().getAsObject();
      EXPECT_EQ(Row.getString("status"), Fail ? "failed" : "released");
      EXPECT_EQ(Row.getInteger("errno"), Fail ? 12 : 0);
      EXPECT_EQ(Row.getString("init"), "start_shared");
      EXPECT_FALSE(Row.get("net_generic"));
      EXPECT_FALSE(Row.get("private_data"));
      EXPECT_FALSE(Row.get("proc_net"));
    }
  }
}

TEST_P(LinuxKernelExecution, PerNetOwnsItsProcDirectory) {
  const char *Messages[] = {"",
                            "",
                            "",
                            "",
                            "mode, namespace",
                            "force_lookup",
                            "mode, namespace",
                            "directory name or parent",
                            "directory name or parent",
                            "proc_net mismatch",
                            "left a proc directory",
                            "left a proc directory",
                            "no matching active proc directory"};
  for (auto File : {"procnet-O0.ko", "procnet-O2.ko"}) {
    for (size_t Mode = 0; Mode < std::size(Messages); ++Mode) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_procnet","arguments":[)";
      Fields += std::to_string(Mode);
      Fields += R"(],"heap":{"size":16384,"fill":165},
        "driver_registrations":[{"pernet_subsys":"spaces","init":"start",
        "exit":"stop","net_size":4480,"proc_net_offset":248},
        {"proc_net_mkdir":"demo","parent":"0x48001000","directory":)";
      Fields += Mode == 1 ? "0" : R"("0x48002000")";
      Fields += "}]";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &D = *Root.getObject("driver_registrations");
      auto &Rows = *D.getArray("records");
      ASSERT_EQ(Rows.size(), 2u);
      auto &NS = *Rows.front().getAsObject();
      auto &Dir = *Rows.back().getAsObject();
      if (*Messages[Mode]) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Messages[Mode]), std::string::npos)
            << Stop.Diagnostic;
        if (Mode >= 4 && Mode <= 8) {
          EXPECT_EQ(NS.getString("status"), "pending");
          EXPECT_EQ(D.getString("active"), "0x0");
        }
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      auto &Heap = *Root.getObject("heap");
      EXPECT_EQ(Heap.getString("live"), "0x0");
      EXPECT_EQ(Heap.getString("allocations"), "0x2");
      EXPECT_EQ(Heap.getString("frees"), "0x2");
      EXPECT_EQ(Heap.getString("peak_bytes"), "0x2010");
      EXPECT_EQ(D.getString("active"), "0x0");
      EXPECT_EQ(NS.getString("proc_net"), Dir.getString("parent"));
      EXPECT_EQ(NS.getInteger("net_size"), 4480);
      EXPECT_FALSE(NS.get("id"));
      EXPECT_EQ(NS.getString("status"), Mode < 2 ? "released" : "failed");
      EXPECT_EQ(NS.getInteger("errno"), Mode < 2 ? 0 : 12);
      EXPECT_EQ(Dir.getString("status"), Mode == 1   ? "failed"
                                         : Mode == 2 ? "pending"
                                                     : "released");
      if (Mode == 0) {
        EXPECT_EQ(Dir.getInteger("release_order"), 1);
        EXPECT_EQ(NS.getInteger("release_order"), 2);
      }
    }
  }
}

TEST_P(LinuxKernelExecution, PerNetOwnsItsFilesAndTimer) {
  auto fields = [](unsigned Mode, const std::string &Item) {
    std::string F = R"(,"symbol":"guest_procnet","arguments":[)";
    F += std::to_string(Mode);
    F += R"(],"heap":{"size":16384,"fill":165},
      "jiffies":1003,"tick_hz":250,"module_timers":{"poison_delta":0,"size":)";
    F += Mode % 2 ? "40" : "56";
    F += R"(,"items":[)" + Item + R"(]},
      "driver_registrations":[{"pernet_subsys":"spaces","init":"start",
        "exit":"stop","net_size":4480,"proc_net_offset":248},
        {"proc_net_mkdir":"demo","parent":"0x48001000","directory":"0x48002000"},
        {"proc_create_net_single":"stats","parent":"0x48002000","mode":420,
         "show":"show_stats","data":0,"file":)";
    F += Mode == 14 ? "0" : R"("0x48003000")";
    F +=
        R"(},{"proc_create_net_single":"reset","parent":"0x48002000","mode":292,
              "show":"show_reset","data":3,"file":"0x48004000"}])";
    return F;
  };
  const std::string Timer =
      R"({"pernet_offset":4328,"initial":"zero","function":"update"})";
  const char *Errors[] = {
      "requires an empty directory", "left a pending timer",
      "mode, show or data",          "mode, show or data",
      "mode, show or data",          "unexpected timer_list"};
  for (auto File : {"procnet-O0.ko", "procnet-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 13; Mode < 16 + std::size(Errors); ++Mode) {
      SCOPED_TRACE(Mode);
      auto Scene =
          create(File, fields(Mode, Timer), R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &Reg = *Root.getObject("driver_registrations");
      auto &Rows = *Reg.getArray("records");
      ASSERT_EQ(Rows.size(), 4u);
      auto &NS = *Rows[0].getAsObject();
      auto &Files = *Rows[2].getAsObject();
      auto &T = *Root.getObject("module_timers")
                     ->getArray("items")
                     ->front()
                     .getAsObject();
      EXPECT_EQ(T.getString("pernet_offset"), "0x10E8");
      EXPECT_EQ(T.getString("expires"), "0x4E2");
      if (Mode >= 16) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Errors[Mode - 16]), std::string::npos)
            << Stop.Diagnostic;
        EXPECT_EQ(T.getBoolean("attached"), true);
        EXPECT_EQ(Root.getObject("heap")->getString("live"), "0x2");
        if (Mode == 17)
          EXPECT_EQ(T.getString("state"), "pending");
        if (Mode >= 18 && Mode <= 20)
          EXPECT_EQ(NS.getString("status"), "pending");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      EXPECT_EQ(Root.getObject("heap")->getString("live"), "0x0");
      EXPECT_EQ(Reg.getString("active"), "0x0");
      EXPECT_EQ(NS.getString("status"), Mode == 15 ? "failed" : "released");
      EXPECT_EQ(NS.getInteger("errno"), Mode == 15 ? 12 : 0);
      EXPECT_EQ(Rows[1].getAsObject()->getInteger("release_order"),
                Mode == 14 ? 2 : 3);
      EXPECT_EQ(Files.getString("status"), Mode == 14 ? "failed" : "released");
      EXPECT_EQ(Files.getInteger("mode"), 420);
      EXPECT_EQ(Files.getString("show_address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "show_stats")));
      EXPECT_EQ(Rows[3].getAsObject()->getInteger("release_order"), 1);
      EXPECT_EQ(Rows[3].getAsObject()->getString("data"), "0x3");
      EXPECT_EQ(T.getBoolean("attached"), false);
      EXPECT_EQ(T.getString("state"), "idle");
      EXPECT_EQ(T.getString("address"), "0x0");
    }
  }
  for (
      auto Item :
      {Timer + "," + Timer,
       std::string(
           R"({"pernet_offset":240,"initial":"zero","function":"update"})"),
       std::string(
           R"({"pernet_offset":4448,"initial":"zero","function":"update"})"),
       std::string(
           R"({"pernet_offset":4328,"initial":"static","function":"update"})")}) {
    SCOPED_TRACE(Item);
    auto Scene = create("procnet-O2.ko", fields(13, Item));
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("pernet timer"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, BottomHalvesPreserveTheIdleRescheduleBit) {
  checkBottomHalves();
}
TEST_P(LinuxI386Execution, BottomHalvesPreserveTheIdleRescheduleBit) {
  checkBottomHalves();
}

void LinuxKernelExecution::checkBottomHalves() {
  const bool Arm = GetParam().ISA == GuestArchitecture::AArch64;
  for (auto File : {"softirq-O0.ko", "softirq-O2.ko"}) {
    for (unsigned Offset : {0u, 8u, 16u}) {
      if (bool(Offset) != Arm)
        continue;
      for (unsigned Mode = 0; Mode <= 7; ++Mode) {
        SCOPED_TRACE(File);
        SCOPED_TRACE(Offset);
        SCOPED_TRACE(Mode);
        std::string Fields = R"(,"symbol":"guest_bh","arguments":[)";
        Fields += std::to_string(Mode) + "," + std::to_string(Offset) + "]";
        if (Arm) {
          Fields += R"(,"current_task":{"size":4096,"bytes_hex":")";
          Fields += std::string(2 * Offset, '0');
          Fields +=
              Mode == 6 ? R"(0000000000000000"})" : R"(0000000001000000"})";
        } else {
          Fields +=
              R"(,"import_data":{"__preempt_count":{"size":4,"per_cpu_offset":8}},
                     "per_cpu":{"size":4096,"bytes_hex":")";
          Fields += Mode == 6 ? R"(000000000000000000000000"})"
                              : R"(000000000000000000000080"})";
        }
        if (Mode != 7) {
          Fields +=
              R"(,"driver_policy":{"need_resched":false,"softirqs":{"pending":0)";
          if (Arm)
            Fields += R"(,"preempt_count_offset":)" + std::to_string(Offset);
          Fields += "}}";
        }
        auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Stop = llvm::cantFail(Scene->Run->run());
        if (Mode) {
          EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
          auto Why = Mode == 2   ? "SOFTIRQ_DISABLE_OFFSET"
                     : Mode == 7 ? "__local_bh_disable_ip"
                                 : "softirq";
          EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos)
              << Stop.Diagnostic;
          continue;
        }
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        auto Snapshot = report(*Scene);
        auto &Root = *Snapshot.getAsObject();
        EXPECT_EQ(Root.getString("return_value"), "0x2A");
        auto &BH = *Root.getObject("driver_policy")->getObject("softirqs");
        EXPECT_EQ(BH.getString("enables"), "0x2");
        EXPECT_EQ(BH.getString("disables"), "0x1");
      }
    }
  }
}

void LinuxKernelExecution::checkDeviceNames() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string Layout =
      Small ? R"(,"device_name_layout":{"driver":8,"bus":4,"class":12})"
            : R"(,"device_name_layout":{"driver":16,"bus":8,"class":24})";
  for (auto File : {"device_names-O0.ko", "device_names-O2.ko"}) {
    for (unsigned Mode = 0; Mode <= 6; ++Mode) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_driver_name","arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (Mode != 6)
        Fields += Layout;
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed) << Stop.Diagnostic;
        if (Mode == 6)
          EXPECT_NE(Stop.Diagnostic.find("device_name_layout"),
                    std::string::npos);
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      EXPECT_EQ(Root.getObject("kernel_calls")->getString("dev_driver_string"),
                "0x6");
      auto *Offsets = Root.getObject("device_name_layout");
      ASSERT_NE(Offsets, nullptr);
      EXPECT_EQ(Offsets->getInteger("driver"), Small ? 8 : 16);
      EXPECT_EQ(Offsets->getInteger("bus"), Small ? 4 : 8);
      EXPECT_EQ(Offsets->getInteger("class"), Small ? 12 : 24);
    }
  }
  for (auto Fields :
       {R"({"driver":0,"bus":8})", R"({"driver":0,"bus":0,"class":16})",
        R"({"driver":1,"bus":8,"class":16})",
        R"({"driver":4294967296,"bus":8,"class":16})"}) {
    auto Invalid = create(
        "device_names-O2.ko",
        std::string(R"(,"symbol":"guest_driver_name","device_name_layout":)") +
            Fields);
    ASSERT_FALSE(bool(Invalid));
    EXPECT_NE(llvm::toString(Invalid.takeError()).find("device_name_layout"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DeviceNamesFollowTheFirstPresentOwner) {
  checkDeviceNames();
}
TEST_P(LinuxI386Execution, DeviceNamesFollowTheFirstPresentOwner) {
  checkDeviceNames();
}

void LinuxKernelExecution::checkBottomHalfLocks() {
  const bool Arm = GetParam().ISA == GuestArchitecture::AArch64;
  auto Fields = [&](unsigned Step, bool Imported) {
    std::string Text =
        R"(,"spinlock_layout":"qspinlock","rwlock_layout":"qrwlock")";
    if (Arm)
      Text +=
          R"(,"current_task":{"size":4096,"bytes_hex":"00000000000000000000000001000000"})";
    else {
      Text +=
          R"(,"per_cpu":{"size":4096,"bytes_hex":"000000000000000000000080"})";
      if (Imported)
        Text +=
            R"(,"import_data":{"__preempt_count":{"size":4,"per_cpu_offset":8}})";
    }
    Text +=
        R"(,"driver_policy":{"need_resched":false,"softirqs":{"pending":0,"lock_offset":)";
    Text += std::to_string(Step);
    if (Arm)
      Text += R"(,"preempt_count_offset":8)";
    else if (!Imported)
      Text += R"(,"per_cpu_offset":8)";
    return Text + "}}";
  };
  for (unsigned Step : {512, 513}) {
    for (auto File : {"softirq-O0.ko", "softirq-O2.ko"}) {
      SCOPED_TRACE(Step);
      SCOPED_TRACE(File);
      auto Scene =
          create(File, Fields(Step, true) +
                           R"(,"symbol":"guest_bh_locks","arguments":[)" +
                           std::to_string(Step) + ",8]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      auto &B = *Root.getObject("driver_policy")->getObject("softirqs");
      EXPECT_EQ(B.getInteger("lock_offset"), Step);
      EXPECT_EQ(B.getString("disables"), "0x7");
      EXPECT_EQ(B.getString("enables"), "0x8");
    }
    auto Plain = create("spinlock-O2.ko",
                        Fields(Step, false) +
                            R"(,"symbol":"guest_spinlock","arguments":[8,0])");
    ASSERT_TRUE(bool(Plain)) << llvm::toString(Plain.takeError());
    auto Done = llvm::cantFail(Plain->Run->run());
    ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
    auto Snapshot = report(*Plain);
    EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
  }
  for (unsigned Mode = 0; Mode != 7; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = create("softirq-O2.ko", Fields(513, true),
                        R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(Run.run()).Stage, "loaded");
    auto Before = report(*Scene);
    const auto &B = *Before.getAsObject()
                         ->getObject("driver_policy")
                         ->getObject("softirqs");
    uint64_t Address = 0;
    ASSERT_FALSE(B.getString("counter").value_or("").getAsInteger(0, Address));
    const auto Lock = symbol(Run, "bh_test_lock");
    GuestInvocationRequest Req;
    Req.Entry = symbol(Run, "guest_bad_bh_lock");
    Req.ABI = ABI;
    Req.Arguments = {{Mode, {}}, {8, {}}, {Address, {}}};
    ASSERT_EQ(llvm::toString(Run.invoke(Req)), "");
    auto Stop = llvm::cantFail(Run.run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed) << Stop.Diagnostic;
    const char *Why[] = {"not writable", "nesting", "would block",
                         "nesting",      "queues",  "overlapping",
                         "nesting"};
    EXPECT_NE(Stop.Diagnostic.find(Why[Mode]), std::string::npos)
        << Stop.Diagnostic;
    const auto Value = llvm::cantFail(Run.readMemory(Address, 4));
    EXPECT_EQ(read32le(Value.data()),
              (Arm ? 0u : 0x80000000u) + (Mode == 3   ? 0xfe00u
                                          : Mode == 6 ? 0x200u
                                                      : 0u));
    const auto Bytes = llvm::cantFail(Run.readMemory(Lock, 8));
    EXPECT_EQ(read32le(Bytes.data()),
              unsigned(Mode == 1 || Mode == 2 || Mode == 6));
    EXPECT_EQ(read32le(Bytes.data() + 4), unsigned(Mode == 4));
    auto After = report(*Scene);
    auto &BH =
        *After.getAsObject()->getObject("driver_policy")->getObject("softirqs");
    EXPECT_EQ(BH.getString("disables"), "0x0");
    EXPECT_EQ(BH.getString("enables"), "0x0");
  }
  for (auto Step : {0u, 1u, 511u, 514u}) {
    auto Invalid = create("softirq-O2.ko", Fields(Step, true));
    ASSERT_FALSE(bool(Invalid));
    EXPECT_NE(llvm::toString(Invalid.takeError()).find("LOCK_OFFSET"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, BottomHalfLocksPublishTheLockAndCountTogether) {
  checkBottomHalfLocks();
}
TEST_P(LinuxI386Execution, BottomHalfLocksPublishTheLockAndCountTogether) {
  checkBottomHalfLocks();
}

TEST_P(LinuxKernelExecution, NetlinkNotifiersCheckTheCallbackAndChain) {
  checkNetlinkNotifier();
}
TEST_P(LinuxI386Execution, NetlinkNotifiersCheckTheCallbackAndChain) {
  checkNetlinkNotifier();
}

void LinuxKernelExecution::checkNetlinkNotifier() {
  for (auto File : {"notifier-O0.ko", "notifier-O2.ko"}) {
    for (unsigned Mode = 0; Mode <= 5; ++Mode) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_netlink","arguments":[)";
      Fields += std::to_string(Mode);
      Fields += R"(],"import_kinds":{"pci_bus_type":"opaque"},
          "driver_registrations":[{"netlink_notifier":"observer","callback":"changed","errno":)";
      Fields += Mode == 5 ? "12}]" : "0}]";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &Row = *Root.getObject("driver_registrations")
                       ->getArray("records")
                       ->front()
                       .getAsObject();
      if (Mode > 0 && Mode < 5) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find("notifier"), std::string::npos)
            << Stop.Diagnostic;
        EXPECT_EQ(Row.getString("status"), Mode < 3    ? "pending"
                                           : Mode == 3 ? "active"
                                                       : "released");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), Mode == 5 ? "0xC" : "0x2A");
      EXPECT_EQ(Row.getString("status"), Mode == 5 ? "failed" : "released");
      EXPECT_EQ(Row.getString("callback"), "changed");
    }
  }
}

TEST_P(LinuxKernelExecution, InlineIDsUseTheGuestWordSize) { checkInlineIDs(); }
TEST_P(LinuxI386Execution, InlineIDsUseTheGuestWordSize) { checkInlineIDs(); }

void LinuxKernelExecution::checkInlineIDs() {
  const char *Messages[] = {
      "",           "unallocated ID",       "requires a bitmap",
      "inline IDA", "initialization flags", "lock is busy",
      "inline IDA", "unallocated ID",       "requires a bitmap"};
  for (auto File : {"ida-O0.ko", "ida-O2.ko"}) {
    for (size_t Mode = 0; Mode < std::size(Messages); ++Mode) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_ids","arguments":[)";
      Fields += std::to_string(Mode);
      Fields += R"(],"spinlock_layout":"qspinlock","xarray_mark_shift":27)";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Messages[Mode]), std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      auto &Calls = *Root.getObject("kernel_calls");
      EXPECT_EQ(Calls.getString("ida_alloc_range"), "0x9");
      EXPECT_EQ(Calls.getString("ida_free"), "0x4");
      EXPECT_EQ(Calls.getString("ida_destroy"), "0x1");
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationOnlyCleansEmptyXArrays) {
  checkEmptyXArrays();
}

void LinuxKernelExecution::checkEmptyXArrays() {
  const char *Why[] = {"",
                       "",
                       "",
                       "",
                       "lock is busy",
                       "empty array",
                       "writable guest data",
                       "XArray initialization flags",
                       "IDA initialization flags",
                       "IDA initialization flags"};
  for (unsigned Mode = 0; Mode <= 9; ++Mode) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_array_cleanup","arguments":[)";
    Fields += std::to_string(Mode) + (Mode == 9 ? ",25]" : ",27]");
    Fields += R"(,"spinlock_layout":"qspinlock","xarray_mark_shift":27)";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    if (Mode > 3) {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find(Why[Mode]), std::string::npos)
          << E.Diagnostic;
      continue;
    }
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getInteger("xarray_mark_shift"), 27);
    EXPECT_EQ(O.getString("return_value"), "0x2A");
  }
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (auto [Mode, Message] : {std::pair{0, ""},
                                 {1, "busy"},
                                 {2, "flags"},
                                 {3, "empty array"},
                                 {4, ""},
                                 {5, "aligned index"},
                                 {6, "aligned index"},
                                 {7, "not readable"},
                                 {8, "mark"}}) {
      SCOPED_TRACE(Mode);
      auto Fields =
          R"(,"symbol":"guest_array_search","arguments":[)" +
          std::to_string(Mode) +
          R"(,27],"spinlock_layout":"qspinlock","xarray_mark_shift":27)";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (*Message) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Message), std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      ASSERT_TRUE(O.getObject("kernel_calls"));
      EXPECT_EQ(O.getObject("kernel_calls")->getString("xa_find"), "0x2");
      EXPECT_EQ(O.getObject("kernel_calls")->getString("xa_find_after"), "0x2");
    }
  }
  for (auto Fields :
       {R"(,"xarray_mark_shift":27)",
        R"(,"spinlock_layout":"qspinlock","xarray_mark_shift":4)",
        R"(,"spinlock_layout":"qspinlock","xarray_mark_shift":30)"}) {
    auto Bad = create("drivers-O2.ko", Fields);
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationUsesBusCallingConvention) {
  checkBusArguments();
}

void LinuxKernelExecution::checkBusArguments() {
  constexpr const char *Buses[] = {
      "hid", "serio",     "auxiliary", "vmbus",  "hda",  "mipi_dsi",
      "wmi", "soundwire", "serdev",    "virtio", "sdio", "acpi"};
  for (bool WrongName : {false, true}) {
    SCOPED_TRACE(WrongName);
    std::string Fields =
        R"(,"symbol":"guest_register_devices","driver_registrations":[)";
    for (llvm::StringRef Bus : Buses) {
      if (Bus != "hid")
        Fields += ",";
      Fields += R"({"driver":"sensor","errno":0,"bus":")" + Bus.str() + "\"";
      if (Bus == "hda" && WrongName)
        Fields += R"(,"module_name":"unexpected")";
      else if (Bus == "hid" || Bus == "serio" || Bus == "auxiliary" ||
               Bus == "vmbus" || Bus == "hda")
        Fields += R"(,"module_name":"guest_drivers")";
      Fields += "}";
    }
    auto Scene = create("drivers-O2.ko", Fields + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    if (WrongName) {
      ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
      EXPECT_NE(Stop.Diagnostic.find("module name mismatch"), std::string::npos)
          << Stop.Diagnostic;
    } else
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), "0x0");
    EXPECT_EQ(D->getString("consumed"), WrongName ? "0x4" : "0xC");
    auto *Records = D->getArray("records");
    ASSERT_TRUE(Records);
    ASSERT_EQ(Records->size(), std::size(Buses));
    for (size_t I = 0; I < Records->size(); ++I) {
      auto *R = (*Records)[I].getAsObject();
      ASSERT_TRUE(R);
      EXPECT_EQ(R->getString("status"),
                WrongName && I >= 4 ? "pending" : "released");
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksObjectsAndOwner) {
  constexpr char Platform[] =
      R"({"bus":"platform","driver":"platform","errno":0})";
  const std::string One =
      std::string(R"(,"driver_registrations":[)") + Platform + "]";
  for (unsigned Mode : {0u, 1u, 2u}) {
    SCOPED_TRACE(Mode);
    auto Scene =
        create("drivers-O2.ko",
               One + R"(,"symbol":"guest_register_platform","arguments":[)" +
                   std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    if (Mode) {
      EXPECT_NE(Stop.Diagnostic.find(
                    "__platform_driver_register at driver_registrations[0]"),
                std::string::npos)
          << Stop.Diagnostic;
      EXPECT_NE(Stop.Diagnostic.find(Mode == 1 ? "expected platform at 0x"
                                               : "wrong owner"),
                std::string::npos)
          << Stop.Diagnostic;
    } else
      EXPECT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("consumed"), Mode ? "0x0" : "0x1");
    EXPECT_EQ(D->getString("active"), Mode ? "0x0" : "0x1");
  }
  for (unsigned Mode : {0u, 1u, 2u}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("drivers-O0.ko", One, R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    auto Invoke = [&](const char *Name, unsigned V) {
      GuestInvocationRequest Call;
      Call.ABI = ABI;
      Call.Entry = symbol(R, Name);
      Call.Arguments = {{V, {}}};
      llvm::cantFail(R.invoke(Call));
      return llvm::cantFail(R.run());
    };
    ASSERT_TRUE(Invoke("guest_register_platform", 0).Invocation);
    if (!Mode)
      ASSERT_TRUE(Invoke("guest_release_platform", 0).Invocation);
    auto Stop = Invoke("guest_release_platform", Mode);
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find("matching active driver"), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), Mode ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksClassDeviceLifetime) {
  checkClassDevices();
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksClassDeviceLifetime) {
  checkClassDevices();
}

void LinuxKernelExecution::checkClassDevices() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  auto Fields = [](unsigned Mode, unsigned Error = 0) {
    std::string F = R"(,"symbol":"guest_class_devices","arguments":[)";
    F += std::to_string(Mode) +
         R"(],"heap":{"size":4096,"fill":165},"driver_registrations":[)";
    if (Mode == 9 || Mode == 10)
      F +=
          R"({"class_create":"ports","class_size":96,"class_release":"0x38100000","errno":0},)";
    else
      F += R"({"class":"port_class","errno":0},)";
    F += R"({"device_create":"ttyN7","class_record":0,"major":240,"minor":7,)";
    F += Error ? R"("errno":19})" : R"("device":"0x4b100000","errno":0})";
    if (Mode == 11)
      F +=
          R"(,{"device_create":"other","class_record":0,"major":240,"minor":7,"device":"0x4b100008","errno":0})";
    if (Mode == 12)
      F +=
          R"(,{"device_create":"ttyN7","class_record":0,"major":240,"minor":8,"device":"0x4b100008","errno":0})";
    return F + "]";
  };
  for (auto File : {"character-O0.ko", "character-O2.ko"})
    for (unsigned Mode : {0, 9}) {
      if (I386 && Mode == 9)
        continue;
      for (unsigned Error : {0, 19}) {
        SCOPED_TRACE(File);
        SCOPED_TRACE(Mode);
        SCOPED_TRACE(Error);
        auto Scene = create(File, Fields(Mode, Error));
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Done = llvm::cantFail(Scene->Run->run());
        ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
        auto Snapshot = report(*Scene);
        auto &O = *Snapshot.getAsObject();
        EXPECT_EQ(O.getString("return_value"), Error ? "0x13" : "0x2A");
        auto *D = O.getObject("driver_registrations");
        ASSERT_TRUE(D);
        EXPECT_EQ(D->getString("active"), "0x0");
        auto *Records = D->getArray("records");
        ASSERT_TRUE(Records);
        ASSERT_EQ(Records->size(), 2u);
        const auto &C = *(*Records)[0].getAsObject();
        const auto &V = *(*Records)[1].getAsObject();
        EXPECT_EQ(V.getString("device_create"), "ttyN7");
        EXPECT_EQ(V.getString("class_address"),
                  C.getString(Mode ? "class_address" : "address"));
        EXPECT_EQ(C.getInteger("release_order"), Error ? 1 : 2);
        EXPECT_EQ(V.getString("status"), Error ? "failed" : "released");
        if (Error)
          EXPECT_FALSE(V.get("device"));
        else {
          EXPECT_EQ(V.getString("device"), "0x4B100000");
          EXPECT_EQ(V.getInteger("release_order"), 1);
        }
      }
    }
  for (auto [Mode, Why] : {std::pair{1, "device class"},
                           {2, "parent"},
                           {3, "number mismatch"},
                           {4, "driver data"},
                           {5, "name mismatch"},
                           {6, "active device"},
                           {7, "device_destroy"},
                           {8, "device_destroy"},
                           {10, "active device"},
                           {11, "duplicate live"},
                           {12, "duplicate live"}}) {
    if (I386 && Mode == 10)
      continue;
    SCOPED_TRACE(Mode);
    auto Scene = create("character-O2.ko", Fields(Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
  }
  auto Reject = [&](llvm::StringRef From, llvm::StringRef To) {
    auto F = Fields(0);
    auto Off = F.find(From.str());
    ASSERT_NE(Off, std::string::npos);
    F.replace(Off, From.size(), To.str());
    auto Bad = create("character-O2.ko", F);
    EXPECT_FALSE(bool(Bad)) << F;
    llvm::consumeError(Bad.takeError());
  };
  Reject("ttyN7", "a/b");
  Reject(R"("class_record":0)", R"("class_record":1)");
  Reject(R"("major":240)", R"("major":4096)");
  Reject(R"("minor":7)", R"("minor":1048576)");
  Reject("0x4b100000", "0x4b100003");
  Reject("0x4b100000", "0");
  Reject(R"("device":"0x4b100000","errno":0)",
         R"("device":"0x4b100000","errno":16)");
  if (I386)
    Reject("0x4b100000", "0x100000000");
}

std::string characterRegistration(unsigned Mode, unsigned Fail = 0) {
  std::string Fields = R"(,"symbol":"guest_characters","arguments":[)";
  Fields += std::to_string(Mode) + R"(],"driver_registrations":[)";
  Fields += R"({"chrdev_region":"demo","major":0,"minor_start":7,"count":5,)";
  if (Mode != 2)
    Fields += R"("devt":"first",)";
  Fields +=
      Fail == 1 ? R"("errno":16},)" : R"("assigned_major":240,"errno":0},)";
  Fields +=
      R"({"chrdev":"ports","ops":"operations","major":0,"minor_start":3,"count":16,)";
  if (Mode == 12)
    Fields += R"("owner_is_null":true,)";
  if (Mode == 13)
    Fields += R"("assigned_major":240,"errno":0},)";
  else
    Fields +=
        Fail == 2 ? R"("errno":16},)" : R"("assigned_major":511,"errno":0},)";
  Fields += R"({"chrdev_region":"fixed","major":240,"minor_start":)";
  Fields += Mode == 10 ? "11" : "12";
  Fields += R"(,"count":2,"errno":)";
  Fields += Fail == 3 ? "16}," : "0},";
  Fields +=
      R"({"chrdev":"aux","ops":"operations","major":240,"minor_start":14,"count":1,)";
  if (Mode == 12)
    Fields += R"("owner_is_null":true,)";
  Fields += Fail == 4 ? R"("errno":16}])" : R"("errno":0}])";
  return Fields;
}

TEST_P(LinuxKernelExecution, DriverRegistrationCharacterNumbersAndRollback) {
  checkCharacterNumbers();
}

TEST_P(LinuxI386Execution, DriverRegistrationCharacterNumbersAndRollback) {
  checkCharacterNumbers();
}

void LinuxKernelExecution::checkCharacterNumbers() {
  for (auto Fixture : {"character-O0.ko", "character-O2.ko"})
    for (unsigned Fail : {0, 1, 2, 3, 4, 5}) {
      SCOPED_TRACE(Fixture);
      SCOPED_TRACE(Fail);
      const bool EmptyOwner = Fail == 5;
      const unsigned Error = EmptyOwner ? 0 : Fail;
      auto Scene =
          create(Fixture, characterRegistration(EmptyOwner ? 12 : 0, Error));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      auto E = llvm::cantFail(Run.run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Error ? "0x10" : "0x2A");
      const auto &D = *O.getObject("driver_registrations");
      EXPECT_EQ(D.getString("active"), "0x0");
      EXPECT_EQ(D.getString("consumed"),
                "0x" + llvm::utohexstr(Error ? Error : 4));
      const auto &Records = *D.getArray("records");
      ASSERT_EQ(Records.size(), 4u);
      EXPECT_EQ(Records[0].getAsObject()->getString("devt_address"),
                "0x" + llvm::utohexstr(symbol(Run, "first")));
      EXPECT_EQ(Records[1].getAsObject()->getString("ops_address"),
                "0x" + llvm::utohexstr(symbol(Run, "operations")));
      for (unsigned I = 1; I <= 4; ++I) {
        const auto &Row = *Records[I - 1].getAsObject();
        if (!Error || I < Error) {
          EXPECT_EQ(Row.getString("status"), "released");
          EXPECT_EQ(Row.getInteger("release_order"), (Error ? Error : 5) - I);
        } else {
          EXPECT_EQ(Row.getString("status"), Error == I ? "failed" : "pending");
          EXPECT_FALSE(Row.get("release_order"));
        }
      }
    }
}

TEST_P(LinuxI386Execution, DriverRegistrationCharacterIdentityAndRange) {
  checkCharacterRanges();
}

void LinuxKernelExecution::checkCharacterRanges() {
  for (unsigned Mode : {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 13}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("character-O2.ko", characterRegistration(Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    auto Snapshot = report(*Scene);
    const auto &D = *Snapshot.getAsObject()->getObject("driver_registrations");
    const unsigned Consumed = Mode < 4                  ? 0
                              : Mode <= 8 || Mode == 13 ? 1
                              : Mode == 11              ? 4
                                                        : 2;
    EXPECT_EQ(D.getString("consumed"), "0x" + llvm::utohexstr(Consumed))
        << E.Diagnostic;
    EXPECT_EQ(D.getString("active"),
              "0x" + llvm::utohexstr(Mode == 11 ? 0 : Consumed));
    if (Mode == 10 || Mode == 13)
      EXPECT_NE(E.Diagnostic.find("already in use"), std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationCharacterIdentityAndRange) {
  checkCharacterRanges();
  auto Fields = serialRegistration(19, 1);
  Fields.pop_back();
  Fields +=
      R"(,{"chrdev_region":"overlap","major":4,"minor_start":67,"count":2,"errno":0}])";
  auto Scene = create("drivers-O2.ko", Fields);
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto E = llvm::cantFail(Scene->Run->run());
  EXPECT_EQ(E.State, ExecutionRunState::Failed);
  EXPECT_NE(E.Diagnostic.find("already in use"), std::string::npos)
      << E.Diagnostic;
}

std::string classRegistration(unsigned Mode, unsigned Size, bool Fail = false) {
  const bool Legacy = Size == 120 || Size == 152;
  std::string Fields = R"(,"symbol":"guest_device_class","arguments":[)";
  Fields += std::to_string(Mode) + (Legacy ? ",1]" : ",0]");
  if (Mode != 11)
    Fields += R"(,"heap":{"size":4096,"fill":165})";
  std::string Class = R"({"class_create":"demo","class_size":)";
  Class += std::to_string(Size);
  if (Fail)
    Class += R"(,"errno":12})";
  else {
    Class += Mode == 12 ? R"(,"class_release":"0x60000000")"
                        : R"(,"class_release":"0x38100000")";
    if (Legacy)
      Class += R"(,"class_private":"0x38200000","dev_kobj":"0x38300000")";
    Class += R"(,"errno":0})";
  }
  Fields += R"(,"driver_registrations":[)" + Class;
  if (Mode == 8)
    Fields += "," + Class;
  return Fields + "]";
}

TEST_P(LinuxKernelExecution, DriverRegistrationCallsModuleClassRelease) {
  auto Fields = [](unsigned Mode, unsigned Size, unsigned Error = 0) {
    return R"(,"symbol":"guest_heap_class","arguments":[)" +
           std::to_string(Mode) + "," + std::to_string(Size) +
           R"(],"heap":{"size":4096,"fill":165},"driver_registrations":[)"
           R"({"heap_class":"guest","class_release":"guest_class_release",)"
           R"("dev_release":"guest_dev_release","class_size":)" +
           std::to_string(Size) + R"(,"errno":)" + std::to_string(Error) + "}]";
  };
  for (const char *File : {"heapclass-O0.ko", "heapclass-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Size : {96u, 120u, 128u, 152u}) {
      SCOPED_TRACE(Size);
      for (unsigned Error : {0u, 17u}) {
        auto Scene = create(
            File, Fields(0, Size, Error),
            R"({"instruction_quantum":1,"actions_per_run":1,"limits":{"instructions":2000}})");
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto &Run = *Scene->Run;
        for (;;) {
          auto E = llvm::cantFail(Run.run());
          if (E.Reason != Reason::Quantum) {
            ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
            break;
          }
          ASSERT_EQ(llvm::toString(Run.resume()), "");
        }
        auto Snapshot = report(*Scene);
        auto *O = Snapshot.getAsObject();
        ASSERT_TRUE(O);
        EXPECT_EQ(O->getString("return_value"), Error ? "0x7" : "0x2A");
        auto *Heap = O->getObject("heap");
        ASSERT_TRUE(Heap);
        EXPECT_EQ(Heap->getString("live"), "0x0");
        EXPECT_EQ(Heap->getString("frees"), "0x1");
        EXPECT_EQ(word(Run, symbol(Run, "released")), Error ? 0u : 1u);
        auto *D = O->getObject("driver_registrations");
        ASSERT_TRUE(D);
        ASSERT_EQ(D->getString("active"), "0x0");
        auto *R = D->getArray("records")->front().getAsObject();
        EXPECT_EQ(R->getString("status"), Error ? "failed" : "released");
        EXPECT_EQ(R->getString("heap_class"), "guest");
        EXPECT_EQ(R->getInteger("class_size"), Size);
        EXPECT_EQ(R->getString("class_release"), "guest_class_release");
        EXPECT_EQ(bool(R->get("lock_class_key")), Size == 120 || Size == 152);
      }
    }
    for (unsigned Mode = 1; Mode <= 8; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Scene = create(File, Fields(Mode, 120));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      EXPECT_EQ(E.State, ExecutionRunState::Failed) << E.Diagnostic;
      if (Mode != 4 && Mode != 8)
        EXPECT_NE(E.Diagnostic.find("heap_class"), std::string::npos)
            << E.Diagnostic;
    }
  }
  auto Bad = create("heapclass-O2.ko", Fields(0, 104));
  ASSERT_FALSE(bool(Bad));
  llvm::consumeError(Bad.takeError());
}

TEST_P(LinuxKernelExecution, DriverRegistrationCreatesAndDestroysClass) {
  for (auto Fixture : {"character-O0.ko", "character-O2.ko"})
    for (unsigned Size : {96, 120, 128, 152})
      for (unsigned Mode : {0, 9, 11}) {
        SCOPED_TRACE(Fixture);
        SCOPED_TRACE(Size);
        SCOPED_TRACE(Mode);
        const bool Legacy = Size == 120 || Size == 152;
        auto Scene = create(Fixture, classRegistration(Mode, Size, Mode == 11));
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto &R = *Scene->Run;
        auto E = llvm::cantFail(R.run());
        ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        auto Snapshot = report(*Scene);
        const auto &O = *Snapshot.getAsObject();
        const auto &D = *O.getObject("driver_registrations");
        EXPECT_EQ(O.getString("return_value"), Mode == 11 ? "0xC" : "0x2A");
        EXPECT_EQ(D.getString("active"), Mode == 9 ? "0x1" : "0x0");
        EXPECT_EQ(D.getString("consumed"), "0x1");
        const auto &Class = *D.getArray("records")->front().getAsObject();
        EXPECT_EQ(Class.getString("status"), Mode == 9    ? "active"
                                             : Mode == 11 ? "failed"
                                                          : "released");
        EXPECT_EQ(bool(Class.get("lock_class_key")), Legacy);
        if (Legacy)
          EXPECT_EQ(Class.getString("lock_class_key"),
                    "0x" + llvm::utohexstr(symbol(R, "key")));
        if (Mode == 11) {
          EXPECT_FALSE(O.get("heap"));
          EXPECT_FALSE(Class.get("class_address"));
          continue;
        }
        const auto &H = *O.getObject("heap");
        EXPECT_EQ(H.getString("allocations"), "0x1");
        EXPECT_EQ(H.getString("live"), Mode == 9 ? "0x1" : "0x0");
        EXPECT_EQ(H.getString("frees"), Mode == 9 ? "0x0" : "0x1");
        uint64_t Address = 0;
        ASSERT_FALSE(Class.getString("class_address")
                         .value_or("")
                         .getAsInteger(0, Address));
        if (Mode == 9)
          EXPECT_EQ(word(R, Address + (Legacy ? 24 : 16)), symbol(R, "custom"));
      }
}

TEST_P(LinuxKernelExecution, DriverRegistrationClassOwnershipFailures) {
  for (unsigned Mode : {1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12}) {
    SCOPED_TRACE(Mode);
    const bool Legacy = Mode <= 2 || Mode == 7;
    auto Scene =
        create("character-O2.ko", classRegistration(Mode, Legacy ? 120 : 96));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed) << E.Diagnostic;
    const auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    const auto &D = *O.getObject("driver_registrations");
    bool Created = Mode >= 3 && Mode <= 10;
    EXPECT_EQ(D.getString("consumed"), Created ? "0x1" : "0x0");
    EXPECT_EQ(D.getString("active"), Created && Mode != 10 ? "0x1" : "0x0");
    if (Created)
      EXPECT_EQ(O.getObject("heap")->getString("frees"),
                Mode == 10 ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationRejectsInvalidCharacterLayouts) {
  for (
      auto Record :
      {R"({"chrdev_region":"x","major":0,"assigned_major":1,"minor_start":0,"count":1,"errno":0})",
       R"({"chrdev_region":"x","major":0,"assigned_major":255,"minor_start":0,"count":1,"errno":0})",
       R"({"chrdev_region":"x","major":512,"minor_start":0,"count":1,"errno":0})",
       R"({"chrdev_region":"x","major":1,"minor_start":0,"count":0,"errno":0})",
       R"({"chrdev_region":"x","major":1,"minor_start":1048575,"count":2,"errno":0})",
       R"({"chrdev_region":"x","major":0,"minor_start":0,"count":1,"devt":"custom","assigned_major":234,"errno":0})",
       R"({"chrdev_region":"x","major":1,"minor_start":0,"count":1,"devt":"first","errno":0})",
       R"({"chrdev":"x","major":0,"assigned_major":384,"minor_start":0,"count":1,"ops":"operations","errno":16})",
       R"({"chrdev":"x","major":2,"minor_start":0,"count":1,"errno":0})",
       R"({"chrdev":"x","major":2,"minor_start":0,"count":1,"ops":"__this_module","errno":0})",
       R"({"class_create":"x","class_size":104,"errno":12})",
       R"({"class_create":"x","class_size":96,"class_release":8,"errno":12})",
       R"({"class_create":"x","class_size":96,"class_release":8,"class_private":32,"errno":0})",
       R"({"class_create":"x","class_size":96,"class_release":1,"errno":0})",
       R"({"class_create":"x","class_size":120,"class_release":8,"errno":0})",
       R"({"class_create":"x","class_size":120,"class_release":8,"class_private":8,"dev_kobj":16,"errno":0})"}) {
    SCOPED_TRACE(Record);
    auto Scene =
        create("character-O2.ko",
               std::string(
                   R"(,"symbol":"guest_characters","driver_registrations":[)") +
                   Record + "]");
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

std::string headerRegistrations(unsigned Mode, bool Invoke = false) {
  std::string S;
  if (!Invoke)
    S = R"(,"symbol":"guest_header","arguments":[)" + std::to_string(Mode) +
        "]";
  if (Mode != 8)
    S += R"(,"random_bytes_hex":"F0")";
  S += R"(,"driver_registrations":[)";
  if (Mode == 1 || Mode == 12) {
    S += R"({"lowpan_nhc":"header","next_header":17,"errno":0})";
    if (Mode == 12)
      S += R"(,{"lowpan_nhc":"duplicate_header","next_header":17,"errno":0})";
  } else {
    S +=
        R"({"lowpan_nhc":"old_header","next_header":17,"id_setup":"setup_id","errno":)";
    S += Mode == 2 ? "17}" : "0}";
  }
  return S + "]";
}

TEST_P(LinuxKernelExecution, DriverRegistrationExecutesLegacyHeaderSetup) {
  for (auto Fixture : {"protocol-O0.ko", "protocol-O2.ko"}) {
    for (unsigned Mode : {0, 1, 2}) {
      SCOPED_TRACE(Fixture);
      SCOPED_TRACE(Mode);
      auto Fields = headerRegistrations(Mode);
      if (!X64)
        Fields += R"(,"shadow_call_stack":true)";
      auto Scene = create(Fixture, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      auto E = llvm::cantFail(Run.run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Mode == 2 ? "0x11" : "0x2A");
      EXPECT_EQ(word(Run, symbol(Run, "setup_count")), Mode == 1 ? 0u : 1u);
      EXPECT_EQ(word(Run, symbol(Run, "id_bytes")), Mode == 1 ? 0u : 0xF8F0u);
      auto *Drivers = O.getObject("driver_registrations");
      ASSERT_TRUE(Drivers && Drivers->getArray("records"));
      EXPECT_EQ(Drivers->getString("active"), "0x0");
      const auto &R = *(*Drivers->getArray("records"))[0].getAsObject();
      EXPECT_EQ(R.getInteger("next_header"), 17);
      EXPECT_EQ(R.getString("status"), Mode == 2 ? "failed" : "released");
      if (Mode == 1) {
        EXPECT_FALSE(R.get("id_setup_address"));
        EXPECT_FALSE(R.get("setup_returned"));
      } else {
        EXPECT_EQ(R.getString("id_setup_address"),
                  "0x" + llvm::utohexstr(symbol(Run, "setup_id")));
        EXPECT_EQ(R.getBoolean("setup_returned"), true);
        EXPECT_EQ(O.getObject("kernel_calls")->getString("get_random_u8"),
                  "0x1");
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationResumesInsideGuestCallback) {
  auto Scene = create(
      "protocol-O2.ko", headerRegistrations(0),
      R"({"instruction_quantum":1,"actions_per_run":1,"limits":{"instructions":1000}})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &Run = *Scene->Run;
  const auto Count = symbol(Run, "setup_count");
  auto E = llvm::cantFail(Run.run());
  bool PausedInSetup = false;
  unsigned N = 0;
  while (E.Reason == Reason::Quantum) {
    ASSERT_LT(++N, 1100u);
    if (word(Run, Count)) {
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      if (D->getString("consumed") == "0x0") {
        EXPECT_EQ(D->getString("active"), "0x0");
        EXPECT_EQ((*D->getArray("records"))[0].getAsObject()->getBoolean(
                      "setup_returned"),
                  false);
        PausedInSetup = true;
      }
    }
    llvm::cantFail(Run.resume());
    E = llvm::cantFail(Run.run());
  }
  ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
  EXPECT_TRUE(PausedInSetup);
  EXPECT_EQ(word(Run, Count), 1u);
  EXPECT_EQ(report(*Scene).getAsObject()->getString("return_value"), "0x2A");
}

TEST_P(LinuxKernelExecution, DriverRegistrationCallbackDuringInvocation) {
  auto Fields = headerRegistrations(0, true);
  if (!X64)
    Fields += R"(,"shadow_call_stack":true)";
  auto Scene =
      create("protocol-O2.ko", Fields, R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &Run = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(Run.run()).Stage, "loaded");
  GuestInvocationRequest Call;
  Call.Entry = symbol(Run, "guest_header");
  Call.ABI = ABI;
  Call.Arguments = {{0, {}}};
  llvm::cantFail(Run.invoke(Call));
  auto Result = llvm::cantFail(Run.run());
  ASSERT_TRUE(Result.Invocation) << Result.Diagnostic;
  EXPECT_EQ(Result.Invocation->Value, 42u);
  EXPECT_EQ(word(Run, symbol(Run, "setup_count")), 1u);
  auto Snapshot = report(*Scene);
  EXPECT_EQ(Snapshot.getAsObject()
                ->getObject("driver_registrations")
                ->getString("consumed"),
            "0x1");
}

TEST_P(LinuxKernelExecution, DriverRegistrationIncompleteCallbackStaysPending) {
  for (unsigned Mode = 3; Mode <= 12; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = create("protocol-O2.ko", headerRegistrations(Mode),
                        R"({"limits":{"instructions":256}})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    auto E = llvm::cantFail(Run.run());
    if (Mode == 11) {
      EXPECT_EQ(E.Reason, Reason::InstructionLimit) << E.Diagnostic;
      EXPECT_EQ(llvm::cantFail(Run.inspect()).Instructions, 256u);
    } else {
      const char *Why[] = {"callback mismatch",
                           "writable ID",
                           "one-byte",
                           "selector mismatch",
                           "selector mismatch",
                           "get_random_u8",
                           "writable ID",
                           "lowpan_nhc_add",
                           "",
                           "selector already in use"};
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find(Why[Mode - 3]), std::string::npos)
          << E.Diagnostic;
    }
    auto Snapshot = report(*Scene);
    auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
    ASSERT_TRUE(D && D->getArray("records"));
    EXPECT_EQ(D->getString("consumed"), Mode == 12 ? "0x1" : "0x0");
    const auto &R = *D->getArray("records")->back().getAsObject();
    EXPECT_EQ(R.getString("status"), "pending");
    if (Mode != 12)
      EXPECT_EQ(R.getBoolean("setup_returned"), false);
    EXPECT_EQ(word(Run, symbol(Run, "setup_count")),
              Mode == 7 || Mode == 8 || Mode == 10 || Mode == 11 ? 1u : 0u);
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksProtocolSelectors) {
  for (unsigned Mode = 0; Mode <= 5; ++Mode) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_protocols","arguments":[)";
    Fields +=
        std::to_string(Mode) + R"(],"driver_registrations":[{"sock_diag":")";
    Fields += Mode == 1 ? "old_diag" : "diag";
    Fields +=
        R"(","family":30,"errno":0},{"ppp_compressor":"codec","protocol":26,"errno":0},{"tty_ldisc":"discipline","number":17,"errno":0},{"rtnl_link":"link","errno":0},{"rate_control":"rate","errno":)";
    Fields += Mode == 5 ? "12}]" : "0}]";
    auto Scene = create("protocol-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    auto *R = O.getObject("driver_registrations");
    ASSERT_TRUE(R && R->getArray("records"));
    if (Mode >= 2 && Mode <= 4) {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(
          E.Diagnostic.find(Mode == 2 ? "owner mismatch" : "selector mismatch"),
          std::string::npos)
          << E.Diagnostic;
      EXPECT_EQ(R->getString("active"), Mode == 2   ? "0x1"
                                        : Mode == 3 ? "0x2"
                                                    : "0x3");
      continue;
    }
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    EXPECT_EQ(O.getString("return_value"), Mode == 5 ? "0xC" : "0x2A");
    EXPECT_EQ(R->getString("active"), "0x0");
    EXPECT_EQ(R->getString("consumed"), "0x5");
    EXPECT_EQ(
        (*R->getArray("records"))[0].getAsObject()->getInteger("release_order"),
        Mode == 5 ? 4 : 5);
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationCANAndNetdeviceNotifier) {
  const char *Faults[] = {"",
                          "notifier callback mismatch",
                          "empty chain",
                          "active notifier",
                          "type or protocol mismatch",
                          "CAN ops mismatch",
                          "CAN prot mismatch",
                          "CAN protocol operations",
                          "owner mismatch",
                          "protocol name mismatch",
                          "protocol object size",
                          "owner mismatch",
                          "type or protocol mismatch",
                          "overlapping active driver",
                          "notifier callback mismatch",
                          "no matching active driver"};
  for (auto Fixture : {"protocol-O0.ko", "protocol-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 17; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_can","arguments":[)";
      Fields += std::to_string(Mode);
      Fields +=
          R"(],"driver_policy":{"network_devices":"none"},"driver_registrations":[{"netdevice_notifier":"observer","callback":"on_netdev","errno":)";
      Fields += Mode == 16 ? "12}" : "0}";
      if (Mode == 3)
        Fields +=
            R"(,{"netdevice_notifier":"other_observer","callback":"on_netdev","errno":0})";
      Fields +=
          R"(,{"can_proto":"raw_table","protocol":1,"socket_type":3,"ops":"raw_ops","prot":"raw_socket","name":"CAN_RAW","errno":)";
      Fields += Mode == 17 ? "16}" : "0}";
      if (Mode == 13)
        Fields +=
            R"(,{"proto":"raw_socket","name":"CAN_RAW","alloc_slab":false,"errno":0})";
      auto Scene = create(Fixture, Fields + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      const auto *R = O.getObject("driver_registrations");
      ASSERT_TRUE(R && R->getArray("records"));
      if (Mode && Mode < std::size(Faults)) {
        EXPECT_EQ(End.State, ExecutionRunState::Failed);
        EXPECT_NE(End.Diagnostic.find(Faults[Mode]), std::string::npos)
            << End.Diagnostic;
        EXPECT_EQ(R->getString("active"), Mode <= 2                  ? "0x0"
                                          : Mode >= 11 && Mode <= 13 ? "0x2"
                                                                     : "0x1");
        continue;
      }
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      ASSERT_TRUE(O.getObject("driver_policy"));
      EXPECT_EQ(O.getObject("driver_policy")->getString("network_devices"),
                "none");
      EXPECT_EQ(O.getString("return_value"), Mode == 16   ? "0xC"
                                             : Mode == 17 ? "0x10"
                                                          : "0x2A");
      EXPECT_EQ(R->getString("active"), "0x0");
      EXPECT_EQ(R->getString("consumed"), Mode == 16 ? "0x1" : "0x2");
      const auto &Rows = *R->getArray("records");
      ASSERT_EQ(Rows.size(), 2u);
      const auto &N = *Rows[0].getAsObject();
      const auto &P = *Rows[1].getAsObject();
      EXPECT_EQ(N.getString("callback"), "on_netdev");
      EXPECT_FALSE(N.get("bus_symbol"));
      EXPECT_FALSE(N.get("bus_address"));
      EXPECT_EQ(N.getString("status"), Mode == 16 ? "failed" : "released");
      EXPECT_EQ(P.getString("status"), Mode == 16   ? "pending"
                                       : Mode == 17 ? "failed"
                                                    : "released");
      EXPECT_EQ(P.getInteger("protocol"), 1);
      EXPECT_EQ(P.getInteger("socket_type"), 3);
      EXPECT_EQ(P.getString("name"), "CAN_RAW");
      EXPECT_EQ(P.getString("prot"), "raw_socket");
      EXPECT_EQ(P.getString("ops"), "raw_ops");
      EXPECT_NE(P.getString("ops_address"), P.getString("prot_address"));
      if (Mode != 16)
        EXPECT_EQ(N.getInteger("release_order"), Mode == 17 ? 1 : 2);
      if (Mode == 0)
        EXPECT_EQ(P.getInteger("release_order"), 1);
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationSocketProtocolAndPacketType) {
  const char *Faults[] = {"",
                          "",
                          "alloc_slab mismatch",
                          "ethertype mismatch",
                          "packet device mismatch",
                          "receive callback mismatch",
                          "receive callback mismatch",
                          "no matching active driver",
                          "protocol name mismatch"};
  for (auto Fixture : {"protocol-O0.ko", "protocol-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 9; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_packet","arguments":[)";
      Fields += std::to_string(Mode);
      Fields +=
          R"(],"driver_registrations":[{"proto":"datagram","name":"datagram","alloc_slab":true,"errno":)";
      Fields += Mode == 9 ? "105}" : "0}";
      Fields += R"(,{"packet_type":")";
      Fields += Mode == 1 ? "compact_packet" : "packet";
      Fields += R"(","ethertype":246,"receive":"receive_frame"}])";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      const auto *R = O.getObject("driver_registrations");
      ASSERT_TRUE(R && R->getArray("records"));
      if (Mode >= 2 && Mode < std::size(Faults)) {
        EXPECT_EQ(End.State, ExecutionRunState::Failed);
        EXPECT_NE(End.Diagnostic.find(Faults[Mode]), std::string::npos)
            << End.Diagnostic;
        EXPECT_EQ(R->getString("active"), Mode == 2                ? "0x0"
                                          : Mode == 6 || Mode == 7 ? "0x2"
                                                                   : "0x1");
        continue;
      }
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 9 ? "0x69" : "0x2A");
      EXPECT_EQ(R->getString("active"), "0x0");
      const auto &Rows = *R->getArray("records");
      ASSERT_EQ(Rows.size(), 2u);
      EXPECT_EQ(Rows[0].getAsObject()->getBoolean("alloc_slab"), true);
      EXPECT_EQ(Rows[1].getAsObject()->getInteger("ethertype"), 246);
      EXPECT_EQ(Rows[1].getAsObject()->getString("receive"), "receive_frame");
      EXPECT_FALSE(Rows[1].getAsObject()->get("errno"));
      if (Mode != 9) {
        EXPECT_EQ(Rows[1].getAsObject()->getInteger("release_order"), 1);
        EXPECT_EQ(Rows[0].getAsObject()->getInteger("release_order"), 2);
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationSocketAnd9PTransportIdentities) {
  for (auto Fixture : {"protocol-O0.ko", "protocol-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 10; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_p9_family","arguments":[)";
      Fields +=
          std::to_string(Mode) +
          R"(],"driver_registrations":[{"sock_family":"family","family":24,"create":"create_socket","errno":)";
      Fields += Mode == 9 ? "12}" : "0}";
      if (Mode == 3)
        Fields +=
            R"(,{"sock_family":"other_family","family":24,"create":"create_socket","errno":0})";
      Fields +=
          R"(,{"p9_transport":"tcp_transport","name":"tcp","create":"create_tcp"},{"p9_transport":")";
      Fields += Mode == 10 ? "compact_fd" : "fd_transport";
      Fields += R"(","name":"fd","create":"create_fd"}])";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      auto *R = O.getObject("driver_registrations");
      ASSERT_TRUE(R && R->getArray("records"));
      if (Mode && Mode < 9) {
        const char *Diagnoses[] = {"",
                                   "owner mismatch",
                                   "create callback mismatch",
                                   "selector already in use",
                                   "name mismatch",
                                   "create callback mismatch",
                                   "owner mismatch",
                                   "selector mismatch",
                                   "no matching active driver"};
        EXPECT_EQ(End.State, ExecutionRunState::Failed);
        EXPECT_NE(End.Diagnostic.find(Diagnoses[Mode]), std::string::npos)
            << End.Diagnostic;
        EXPECT_EQ(R->getString("active"), Mode <= 2                ? "0x0"
                                          : Mode == 4              ? "0x3"
                                          : Mode == 5 || Mode == 6 ? "0x2"
                                                                   : "0x1");
        continue;
      }
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 9 ? "0xC" : "0x2A");
      EXPECT_EQ(R->getString("active"), "0x0");
      EXPECT_EQ(R->getString("consumed"), Mode == 9 ? "0x1" : "0x3");
      const auto &Rows = *R->getArray("records");
      ASSERT_EQ(Rows.size(), 3u);
      EXPECT_EQ(Rows[0].getAsObject()->getInteger("family"), 24);
      EXPECT_EQ(Rows[0].getAsObject()->getString("create"), "create_socket");
      EXPECT_EQ(Rows[1].getAsObject()->getString("name"), "tcp");
      EXPECT_EQ(Rows[2].getAsObject()->getString("name"), "fd");
      EXPECT_FALSE(Rows[1].getAsObject()->get("errno"));
      if (Mode != 9) {
        EXPECT_EQ(Rows[0].getAsObject()->getInteger("release_order"), 3);
        EXPECT_EQ(Rows[1].getAsObject()->getInteger("release_order"), 1);
        EXPECT_EQ(Rows[2].getAsObject()->getInteger("release_order"), 2);
      }
    }
  }
}

TEST_P(LinuxKernelExecution,
       DriverRegistrationBinaryFileChecksReadsAndRemoval) {
  for (auto Fixture : {"binattr-O0.ko", "binattr-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Registration = [](llvm::StringRef Symbol, bool Simple, bool Fail) {
      std::string R = R"({"sysfs_bin":")";
      R += Symbol.str();
      R += R"(","parent_symbol":"kernel_kobj","name":"guest.bin","read":")";
      R += Simple ? "sysfs_bin_attr_simple_read" : "local_read";
      R += Fail ? R"(","errno":12})" : R"(","errno":0})";
      return R;
    };
    for (unsigned Mode = 0; Mode <= 19; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_sysfs_binary","arguments":[)";
      Fields +=
          std::to_string(Mode) +
          R"(],"import_data":{"kernel_kobj":{"size":4096,"bytes_hex":"0050341200000000"}},"import_kinds":{"sysfs_bin_attr_simple_read":"function"},"driver_registrations":[)";
      const char *Attr = Mode == 1    ? "old_attr"
                         : Mode == 17 ? "early_attr"
                         : Mode == 18 ? "debug_attr"
                         : Mode == 19 ? "debug_new_attr"
                                      : "new_attr";
      const bool Simple = Mode != 1 && Mode != 17 && Mode != 18;
      Fields += Registration(Attr, Simple, Mode == 16);
      if (Mode == 14)
        Fields += "," + Registration("old_attr", false, false);
      auto Scene = create(Fixture, Fields + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      auto *R = O.getObject("driver_registrations");
      ASSERT_TRUE(R && R->getArray("records"));
      if (Mode >= 2 && Mode < 16) {
        const char *Diagnoses[] = {"mode 0444",
                                   "binary size",
                                   "data extent",
                                   "callback mismatch",
                                   "callback mismatch",
                                   "parent mismatch",
                                   "outside the declared extent",
                                   "outside the declared extent",
                                   "binary size",
                                   "data changed",
                                   "callback mismatch",
                                   "parent mismatch",
                                   "already registered",
                                   "requires an active simple attribute"};
        EXPECT_EQ(End.State, ExecutionRunState::Failed);
        EXPECT_NE(End.Diagnostic.find(Diagnoses[Mode - 2]), std::string::npos)
            << End.Diagnostic;
        EXPECT_EQ(R->getString("consumed"), Mode <= 7 ? "0x0" : "0x1");
        EXPECT_EQ(R->getString("active"),
                  Mode <= 7 || Mode == 15 ? "0x0" : "0x1");
        continue;
      }
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 16 ? "0xC" : "0x2A");
      EXPECT_EQ(R->getString("active"), "0x0");
      const auto &Row = *(*R->getArray("records"))[0].getAsObject();
      EXPECT_EQ(Row.getString("size"), "0x6");
      EXPECT_EQ(Row.getInteger("mode"), 0444);
      EXPECT_EQ(Row.getString("parent"), "0x12345000");
      EXPECT_EQ(Row.getString("status"), Mode == 16 ? "failed" : "released");
      if (!Mode || Mode == 19) {
        EXPECT_TRUE(Row.getString("data"));
        EXPECT_EQ(O.getObject("kernel_calls")
                      ->getString("sysfs_bin_attr_simple_read"),
                  "0x2");
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationRejectsInvalidProtocolLayouts) {
  for (
      auto Item :
      {R"({"lowpan_nhc":"old_header","next_header":17,"errno":0})",
       R"({"lowpan_nhc":"header","next_header":17,"id_setup":"setup_id","errno":0})",
       R"({"lowpan_nhc":"old_header","next_header":17,"id_setup":"diag","errno":0})",
       R"({"lowpan_nhc":"header","next_header":256,"errno":0})",
       R"({"sock_diag":"header","family":30,"errno":0})",
       R"({"netdevice_notifier":"observer","callback":"on_netdev","errno":0})",
       R"({"can_proto":"raw_table","protocol":8,"socket_type":3,"ops":"raw_ops","prot":"raw_socket","name":"CAN_RAW","errno":0})",
       R"({"can_proto":"raw_table","protocol":1,"socket_type":7,"ops":"raw_ops","prot":"raw_socket","name":"CAN_RAW","errno":0})",
       R"({"can_proto":"raw_table","protocol":1,"socket_type":3,"ops":"family","prot":"raw_socket","name":"CAN_RAW","errno":0})",
       R"({"can_proto":"raw_table","protocol":1,"socket_type":3,"ops":"raw_ops","prot":"raw_ops","name":"CAN_RAW","errno":0})",
       R"({"proto":"datagram","name":"datagram","alloc_slab":1,"errno":0})",
       R"({"proto":"datagram","name":"too long to fit the inline name field","alloc_slab":false,"errno":0})",
       R"({"packet_type":"packet","ethertype":65536,"receive":"receive_frame"})",
       R"({"packet_type":"packet","ethertype":246,"receive":"receive_frame","errno":0})",
       R"({"packet_type":"packet","ethertype":246,"receive":"datagram"})",
       R"({"sock_family":"family","family":46,"create":"create_socket","errno":0})",
       R"({"sock_family":"family","family":24,"errno":0})",
       R"({"sock_family":"family","family":24,"create":"codec","errno":0})",
       R"({"sock_family":"diag","family":24,"create":"create_socket","errno":0})",
       R"({"p9_transport":"tcp_transport","name":"tcp","create":"create_tcp","errno":0})",
       R"({"p9_transport":"family","name":"tcp","create":"create_tcp"})",
       R"({"sysfs_bin":"family","parent_symbol":"kobj","name":"../invalid","read":"create_tcp","errno":0})",
       R"({"tty_ldisc":"discipline","errno":0})",
       R"({"ppp_compressor":"diag","protocol":26,"errno":0})"}) {
    auto Scene =
        create("protocol-O2.ko",
               std::string(R"(,"driver_registrations":[)") + Item + "]");
    ASSERT_FALSE(bool(Scene)) << Item;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyRequiresExplicitHyperVInitialization) {
  checkVMBusInitialization();
}

void LinuxKernelExecution::checkVMBusInitialization() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {0u, 1u, 2u, 3u}) {
      SCOPED_TRACE(Mode);
      const bool Ready = Mode == 1 || Mode == 2;
      const unsigned Error = Mode == 2 ? 22 : 0;
      std::string Fields =
          R"(,"symbol":"guest_vmbus_init","driver_registrations":[{"bus":"vmbus","driver":"sensor","module_name":"guest_drivers","errno":)";
      Fields += std::to_string(Error) + "}]";
      if (Mode != 3)
        Fields += Ready ? R"(,"driver_policy":{"hyperv_initialized":true})"
                        : R"(,"driver_policy":{"hyperv_initialized":false})";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Done = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      auto *Calls = O.getObject("kernel_calls");
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(Calls && D);
      EXPECT_EQ(D->getString("active"), "0x0");
      EXPECT_EQ(D->getString("consumed"), Ready ? "0x1" : "0x0");
      EXPECT_EQ(bool(Calls->get("__vmbus_driver_register")), Ready);
      EXPECT_EQ(bool(Calls->get("vmbus_driver_unregister")), Ready && !Error);
      if (Mode == 3) {
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        EXPECT_NE(Done.Diagnostic.find(
                      "unmodeled kernel import: hv_is_hyperv_initialized"),
                  std::string::npos)
            << Done.Diagnostic;
        EXPECT_FALSE(O.get("driver_policy"));
        continue;
      }
      ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
      EXPECT_EQ(Calls->getString("hv_is_hyperv_initialized"), "0x1");
      ASSERT_TRUE(O.getObject("driver_policy"));
      EXPECT_EQ(O.getObject("driver_policy")->getBoolean("hyperv_initialized"),
                Ready);
      uint64_t Value = 0;
      ASSERT_FALSE(
          O.getString("return_value").value_or("").getAsInteger(0, Value));
      EXPECT_EQ(uint32_t(Value), 0u - (Ready ? Error : 19u));
    }
  }
  auto Bad =
      create("drivers-O2.ko", R"(,"driver_policy":{"hyperv_initialized":1})");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError())
                .find("hyperv_initialized requires a boolean"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, DriverPolicyRemovesNamedSysfsLink) {
  checkSysfsLinks();
}
TEST_P(LinuxI386Execution, DriverPolicyRemovesNamedSysfsLink) {
  checkSysfsLinks();
}

void LinuxKernelExecution::checkSysfsLinks() {
  const std::string Entry =
      R"(,"symbol":"guest_link_removal","import_kinds":{"pci_bus_type":"opaque"})";
  const std::string List = R"(,"driver_policy":{"sysfs_links":[)";
  const std::string Row =
      R"({"parent":"pci_bus_type","name":"sample","present":true})";
  for (auto File : {"notifier-O0.ko", "notifier-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode < 5; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields = Entry + R"(,"arguments":[)" + std::to_string(Mode) + "]";
      if (Mode != 3)
        Fields +=
            List +
            (Mode == 4
                 ? R"({"parent":"pci_bus_type","name":"sample","present":false})"
                 : Row) +
            "]}";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Event = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      if (Mode && Mode < 4) {
        EXPECT_EQ(Event.State, ExecutionRunState::Failed);
        EXPECT_NE(Event.Diagnostic.find("sysfs"), std::string::npos)
            << Event.Diagnostic;
      } else {
        EXPECT_EQ(Event.Reason, Reason::Completed) << Event.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
      }
      if (Mode == 3)
        continue;
      auto *Links = O.getObject("driver_policy")->getArray("sysfs_links");
      ASSERT_TRUE(Links && Links->size() == 1);
      auto &Link = *Links->front().getAsObject();
      EXPECT_EQ(Link.getString("address"), O.getObject("declared_imports")
                                               ->getObject("pci_bus_type")
                                               ->getString("address"));
      EXPECT_EQ(Link.getBoolean("present"), Mode == 1 || Mode == 2);
      EXPECT_EQ(Link.getString("remove_calls"),
                !Mode || Mode == 4 ? "0x2" : "0x0");
    }
  }
  for (const auto &Bad :
       {Row + "," + Row,
        std::string(R"({"parent":"other","name":"sample","present":true})"),
        std::string(R"({"parent":"pci_bus_type","name":"a/b","present":true})"),
        std::string(
            R"({"parent":"pci_bus_type","name":"sample","present":0})")}) {
    auto Scene = create("notifier-O2.ko", Entry + List + Bad + "]}");
    if (Scene) {
      auto Stopped = llvm::cantFail(Scene->Run->run());
      EXPECT_EQ(Stopped.State, ExecutionRunState::Failed);
      EXPECT_NE(Stopped.Diagnostic.find("sysfs"), std::string::npos);
    } else
      llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyMatchesWMIGuids) { checkWMIGuids(); }
TEST_P(LinuxI386Execution, DriverPolicyMatchesWMIGuids) { checkWMIGuids(); }

void LinuxKernelExecution::checkWMIGuids() {
  const std::string Entry =
      R"(,"symbol":"guest_wmi_search","import_kinds":{"pci_bus_type":"opaque"})";
  const std::string Input = R"(,"driver_policy":{"wmi_guids":)";
  const std::string Listed = R"(["1a2B3c4D-5e6f-4123-9abc-defabcdefab1"])";
  for (auto Fixture : {"notifier-O0.ko", "notifier-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode < 4; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields = Entry + R"(,"arguments":[)" + std::to_string(Mode) + "]";
      if (Mode != 3)
        Fields += Input + (Mode == 0 ? Listed : "[]") + "}";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode >= 2) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Mode == 2 ? "not readable"
                                                 : "driver_policy.wmi_guids"),
                  std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      ASSERT_TRUE(O.getObject("kernel_calls"));
      EXPECT_EQ(O.getObject("kernel_calls")->getString("wmi_has_guid"), "0x5");
      const auto *Policy = O.getObject("driver_policy");
      ASSERT_TRUE(Policy);
      const auto *Guids = Policy->getArray("wmi_guids");
      ASSERT_TRUE(Guids);
      ASSERT_EQ(Guids->size(), Mode == 0 ? 1U : 0U);
      if (!Mode)
        EXPECT_EQ((*Guids)[0].getAsString(),
                  "1a2b3c4d-5e6f-4123-9abc-defabcdefab1");
    }
  }
  for (
      auto Bad :
      {"true", "[1]", R"([""])", R"(["1a2b3c4d-5e6f-4123-9abc-defabcdefabz"])",
       R"(["1a2b3c4d_5e6f-4123-9abc-defabcdefab1"])",
       R"(["1a2b3c4d-5e6f-4123-9abc-defabcdefab1","1A2B3C4D-5E6F-4123-9ABC-DEFABCDEFAB1"])"}) {
    auto Scene = create("notifier-O2.ko", Entry + Input + Bad + "}");
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("wmi_guids"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyRequiresExplicitEmptyPCIInventory) {
  checkEmptyPCIInventory();
}

void LinuxKernelExecution::checkEmptyPCIInventory() {
  for (auto Fixture : {"notifier-O0.ko", "notifier-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 9; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields =
          R"(,"symbol":"guest_pci_search","import_kinds":{"pci_bus_type":"opaque"},"arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (Mode != 4 && Mode != 7 && Mode != 9)
        Fields += R"(,"driver_policy":{"pci_devices":"none"})";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      if (Mode) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        const char *Reasons[] = {
            "",
            "non-null PCI iterator",
            "non-null PCI iterator",
            "non-null PCI iterator",
            "unmodeled kernel import: pci_get_device",
            "non-null PCI reference",
            "non-null PCI reference",
            "unmodeled kernel import: pci_get_domain_bus_and_slot",
            "non-null PCI iterator",
            "unmodeled kernel import: pci_get_base_class"};
        EXPECT_NE(E.Diagnostic.find(Reasons[Mode]), std::string::npos)
            << E.Diagnostic;
        continue;
      }
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      ASSERT_TRUE(O.getObject("driver_policy"));
      EXPECT_EQ(O.getObject("driver_policy")->getString("pci_devices"), "none");
      auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Calls);
      for (auto Name : {"pci_get_class", "pci_get_base_class", "pci_get_device",
                        "pci_get_subsys", "pci_get_domain_bus_and_slot",
                        "pci_dev_get", "pci_dev_put"})
        EXPECT_EQ(Calls->getString(Name), "0x1") << Name;
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationBindsBusNotifierToFunction) {
  checkBusNotifier();
}

void LinuxKernelExecution::checkBusNotifier() {
  for (unsigned Mode = 0; Mode <= 10; ++Mode) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_observer","arguments":[)";
    Fields += std::to_string(Mode) + "]";
    Fields += Mode == 6 ? R"(,"import_data":{"pci_bus_type":{"size":4096}})"
                        : R"(,"import_kinds":{"pci_bus_type":"opaque"})";
    Fields +=
        R"(,"driver_registrations":[{"bus_notifier":"observer","bus_symbol":"pci_bus_type","callback":"changed","errno":)";
    Fields += Mode == 10 ? "22}" : "0}";
    if (Mode == 5)
      Fields +=
          R"(,{"bus_notifier":"other","bus_symbol":"pci_bus_type","callback":"ignored","errno":0})";
    auto Scene = create("notifier-O2.ko", Fields + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    auto *D = O.getObject("driver_registrations");
    ASSERT_TRUE(D && D->getArray("records") &&
                !D->getArray("records")->empty());
    const auto &Row = *(*D->getArray("records"))[0].getAsObject();
    auto *Imports = O.getObject("declared_imports");
    ASSERT_TRUE(Imports && Imports->getObject("pci_bus_type"));
    EXPECT_EQ(Row.getString("bus_address"),
              Imports->getObject("pci_bus_type")->getString("address"));
    EXPECT_EQ(Row.getString("address"),
              "0x" + llvm::utohexstr(symbol(*Scene->Run, "observer")));
    EXPECT_EQ(Row.getString("callback_address"),
              "0x" + llvm::utohexstr(symbol(*Scene->Run, "changed")));
    if (Mode == 0 || Mode == 6 || Mode == 10) {
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 10 ? "0x16" : "0x2A");
    } else {
      const char *Why[] = {"",
                           "callback mismatch",
                           "empty chain",
                           "bus mismatch",
                           "callback mismatch",
                           "active notifier",
                           "",
                           "bus mismatch",
                           "no matching active",
                           "no matching active"};
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find(Why[Mode]), std::string::npos)
          << E.Diagnostic;
    }
    bool Pending = Mode >= 1 && Mode <= 3;
    bool Released = Mode == 0 || Mode == 9;
    EXPECT_EQ(D->getString("consumed"), Pending ? "0x0" : "0x1");
    EXPECT_EQ(Row.getString("status"), Pending      ? "pending"
                                       : Released   ? "released"
                                       : Mode == 10 ? "failed"
                                                    : "active");
    EXPECT_EQ(Row.get("release_order") != nullptr, Released);
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationValidatesBusNotifierBeforeRun) {
  checkBadBusNotifier();
}

void LinuxKernelExecution::checkBadBusNotifier() {
  for (
      auto Fields :
      {R"("observer","bus_symbol":"pci_bus_type")",
       R"("observer","bus_symbol":"missing","callback":"changed")",
       R"("observer","bus_symbol":"pci_bus_type","callback":"other")",
       R"("__this_module","bus_symbol":"pci_bus_type","callback":"changed")"}) {
    auto Scene = create(
        "notifier-O2.ko",
        std::string(
            R"(,"symbol":"guest_observer","import_kinds":{"pci_bus_type":"opaque"},"driver_registrations":[{"bus_notifier":)") +
            Fields + R"(,"errno":0}])");
    ASSERT_FALSE(bool(Scene)) << Fields;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationTracksACPIBusType) {
  checkACPIBus();
}

void LinuxKernelExecution::checkACPIBus() {
  for (unsigned Mode = 0; Mode <= 3; ++Mode) {
    std::string Fields = R"(,"symbol":"guest_acpi_glue","arguments":[)";
    Fields +=
        std::to_string(Mode) +
        R"(],"driver_registrations":[{"acpi_bus_type":"guest_acpi_bus","errno":)";
    auto Scene = create("drivers-O2.ko", Fields + (Mode == 3 ? "19}]" : "0}]"));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    if (Mode == 2)
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
    else {
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 3 ? "0x13" : "0x2A");
    }
    auto *D = O.getObject("driver_registrations");
    ASSERT_TRUE(D);
    EXPECT_EQ(D->getString("active"), Mode == 1 || Mode == 2 ? "0x1" : "0x0");
  }
}

void LinuxKernelExecution::checkRandomBytes() {
  const std::string Data = "0102830405060708098a0b0c0d0e0f101192";
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    for (unsigned Mode = 0; Mode <= 5; ++Mode) {
      SCOPED_TRACE(Fixture);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_random_stream","arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (Mode != 5) {
        auto Bytes = Mode == 3   ? Data.substr(0, 34)
                     : Mode == 4 ? Data.substr(0, 10)
                                 : Data;
        Fields += R"(,"random_bytes_hex":")" + Bytes + "\"";
      }
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      if (Mode) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        EXPECT_NE(E.Diagnostic.find(
                      Mode == 5   ? "unmodeled kernel import: get_random_u8"
                      : Mode == 1 ? "not writable"
                                  : "random_bytes_hex exhausted"),
                  std::string::npos)
            << E.Diagnostic;
      } else {
        ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
      }
      auto *R = O.getObject("random_bytes");
      if (Mode == 5) {
        EXPECT_FALSE(R);
        continue;
      }
      ASSERT_TRUE(R);
      EXPECT_EQ(R->getString("consumed"), Mode == 0   ? "0x12"
                                          : Mode == 3 ? "0xA"
                                                      : "0x3");
      EXPECT_EQ(R->getString("size"), Mode == 3   ? "0x11"
                                      : Mode == 4 ? "0x5"
                                                  : "0x12");
      auto &Run = *Scene->Run;
      auto Bytes =
          llvm::cantFail(Run.readMemory(symbol(Run, "random_output"), 4));
      EXPECT_EQ(llvm::toHex(Bytes),
                Mode == 0 || Mode == 3 ? "04050609" : "09090909");
    }
  }
}

TEST_P(LinuxKernelExecution,
       DriverPolicySharesExplicitRandomBytesAcrossHelpers) {
  checkRandomBytes();
}

TEST_P(LinuxI386Execution, DriverPolicySharesExplicitRandomBytesAcrossHelpers) {
  checkRandomBytes();
}

TEST_P(LinuxKernelExecution, DriverPolicyRejectsInvalidBootstrapInput) {
  for (const auto &Fields : std::vector<std::string>{
           R"(,"driver_policy":{"pci_devices":[]})",
           R"(,"driver_policy":{"pci_devices":"auto"})",
           R"(,"random_bytes_hex":false)", R"(,"random_bytes_hex":"")",
           R"(,"random_bytes_hex":"a")", R"(,"random_bytes_hex":"0q")",
           R"(,"random_bytes_hex":")" + std::string(131074, '0') + "\""}) {
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyUsesGuestFlagsAndDRMCategories) {
  for (bool USBOff : {false, true}) {
    SCOPED_TRACE(USBOff);
    auto Scene = create(
        "drivers-O2.ko",
        USBOff
            ? R"(,"symbol":"guest_driver_policy","driver_policy":{"usb_disabled":true,"firmware_drivers_only":false,"drm_debug":1})"
            : R"(,"symbol":"guest_driver_policy","driver_policy":{"usb_disabled":false,"firmware_drivers_only":true,"drm_debug":"0x8"})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), USBOff ? "0x1" : "0x6");
    const auto *P = O.getObject("driver_policy");
    ASSERT_TRUE(P);
    EXPECT_EQ(P->getBoolean("usb_disabled"), USBOff);
    EXPECT_EQ(P->getBoolean("firmware_drivers_only"), !USBOff);
    EXPECT_EQ(P->getString("drm_debug"), USBOff ? "0x1" : "0x8");
    EXPECT_FALSE(O.get("driver_registrations"));
    const auto *Log = O.getArray("printk");
    ASSERT_TRUE(Log && Log->size() == 1);
    const auto *Msg = (*Log)[0].getAsObject();
    ASSERT_TRUE(Msg);
    EXPECT_EQ(Msg->getInteger("level"), 7);
    EXPECT_EQ(Msg->getInteger("drm_category"), USBOff ? 0 : 3);
    EXPECT_EQ(Msg->getBoolean("newline"), USBOff);
    EXPECT_EQ(Msg->getString("text"), USBOff ? "usb 1" : "video 1:1");
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyObservesDisabledDebugFS) {
  checkDisabledDebugFS();
}

void LinuxKernelExecution::checkDisabledDebugFS() {
  auto Check = [&](const char *File, std::string Fields, bool Legacy) {
    SCOPED_TRACE(Fields);
    auto Scene =
        create(File, R"(,"symbol":"guest_debugfs_value_abi","arguments":[)" +
                         std::to_string(Legacy) + "]," + Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Policy = O.getObject("driver_policy");
    ASSERT_TRUE(Policy);
    EXPECT_EQ(Policy->getBoolean("debugfs_bool_ulong_dentry"), Legacy);
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("debugfs_create_bool"), "0x1");
    EXPECT_EQ(Calls->getString("debugfs_create_ulong"), "0x1");
  };
  const std::string Off = R"("driver_policy":{"debugfs":"off")";
  for (auto File : {"drivers-O0.ko", "drivers-O2.ko"}) {
    for (bool Legacy : {false, true})
      Check(File,
            Off + R"(,"debugfs_bool_ulong_dentry":)" +
                (Legacy ? "true}" : "false}"),
            Legacy);
    if (GetParam().ISA != GuestArchitecture::X86)
      for (auto GKI : {"android12-5.10", "android13-5.10", "android13-5.15",
                       "android14-5.15", "android14-6.1", "android15-6.6",
                       "android16-6.12", "android17-6.18"})
        Check(File, Off + R"(},"gki":")" + GKI + "\"",
              llvm::StringRef(GKI).ends_with("5.10"));
  }
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(
        Fixture,
        R"(,"symbol":"guest_debugfs_disabled","arguments":[0],"driver_policy":{"debugfs":"off"})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    ASSERT_TRUE(O.getObject("driver_policy"));
    EXPECT_EQ(O.getObject("driver_policy")->getString("debugfs"), "off");
    auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("debugfs_remove"), "0x2");
    for (auto Name : {"debugfs_initialized",        "debugfs_lookup",
                      "debugfs_create_dir",         "debugfs_create_file",
                      "debugfs_create_file_full",   "debugfs_create_file_short",
                      "debugfs_create_file_unsafe", "debugfs_create_file_size",
                      "debugfs_lookup_and_remove",  "debugfs_create_u8",
                      "debugfs_create_u16",         "debugfs_create_u32",
                      "debugfs_create_u64",         "debugfs_create_x8",
                      "debugfs_create_x16",         "debugfs_create_x32",
                      "debugfs_create_x64",         "debugfs_create_size_t",
                      "debugfs_create_atomic_t",    "debugfs_create_str",
                      "debugfs_create_regset32",    "debugfs_create_u32_array",
                      "debugfs_create_blob"})
      EXPECT_EQ(Calls->getString(Name), "0x1") << Name;
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyDoesNotAssumeDebugFSState) {
  checkDebugFSErrors();
}

void LinuxKernelExecution::checkDebugFSErrors() {
  for (
      const auto *Fields :
      {R"(,"driver_policy":{"debugfs_bool_ulong_dentry":false})",
       R"(,"driver_policy":{"debugfs":"off","debugfs_bool_ulong_dentry":1})",
       R"(,"driver_policy":{"debugfs":"off","debugfs_bool_ulong_dentry":true},"gki":"android13-5.10")"}) {
    if (GetParam().ISA == GuestArchitecture::X86 &&
        llvm::StringRef(Fields).contains("gki"))
      continue;
    auto Scene =
        create("drivers-O2.ko",
               std::string(R"(,"symbol":"guest_debugfs_disabled")") + Fields);
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(
        llvm::toString(Scene.takeError()).find("debugfs_bool_ulong_dentry"),
        std::string::npos);
  }
  for (auto [Mode, Error] :
       {std::pair{0, "unmodeled kernel import: debugfs_initialized"},
        std::pair{1, "cannot release a live entry"},
        std::pair{2, "regular file"}, std::pair{3, "regular file"},
        std::pair{4, "unmodeled kernel import: debugfs_create_u32_array"}}) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_debugfs_disabled","arguments":[)";
    Fields += std::to_string(Mode) + "]";
    if (Mode && Mode != 4)
      Fields += R"(,"driver_policy":{"debugfs":"off"})";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Error), std::string::npos) << E.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyRequiresIdleTeardownDeclarations) {
  checkIdleTeardown();
}

TEST_P(LinuxI386Execution, DriverPolicyRequiresIdleTeardownDeclarations) {
  checkIdleTeardown();
}

void LinuxKernelExecution::checkIdleTeardown() {
  const std::string Entry = R"(,"symbol":"guest_quiet_teardown")";
  const char *Policy =
      R"(,"driver_policy":{"rcu_callbacks":"none","mmu_notifier_callbacks":"none","vga_switcheroo":"none"})";
  auto Scene =
      create("modrequest-O2.ko", Entry + R"(,"arguments":[0])" + Policy);
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto Done = llvm::cantFail(Scene->Run->run());
  ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
  auto Snapshot = report(*Scene);
  auto *O = Snapshot.getAsObject();
  ASSERT_TRUE(O->getObject("driver_policy"));
  ASSERT_TRUE(O->getObject("kernel_calls"));
  EXPECT_EQ(O->getString("return_value"), "0x2A");
  unsigned Step = 0;
  for (auto [Key, Import] :
       {std::pair{"rcu_callbacks", "rcu_barrier"},
        {"mmu_notifier_callbacks", "mmu_notifier_synchronize"},
        {"vga_switcheroo", "vga_switcheroo_unregister_handler"}}) {
    SCOPED_TRACE(Import);
    EXPECT_EQ(O->getObject("driver_policy")->getString(Key), "none");
    EXPECT_EQ(O->getObject("kernel_calls")->getString(Import), "0x1");
    auto Arg = Entry + R"(,"arguments":[)" + std::to_string(++Step) + "]";
    auto Missing = create("modrequest-O0.ko",
                          Arg + R"(,"driver_policy":{"pci_devices":"none"})");
    ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
    auto Stop = llvm::cantFail(Missing->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Import), std::string::npos)
        << Stop.Diagnostic;
    auto Bad = create("modrequest-O0.ko",
                      Arg + R"(,"driver_policy":{")" + Key + R"(":"pending"})");
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find(Key), std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyDRMDeviceUsesTheVariadicABI) {
  checkDRMDevice();
}

TEST_P(LinuxI386Execution, DriverPolicyDRMDeviceUsesTheVariadicABI) {
  checkDRMDevice();
}

void LinuxKernelExecution::checkDRMDevice() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string Entry =
      R"(,"symbol":"guest_drm_device","driver_policy":{"drm_debug":)";
  const std::string Base = Entry + R"(8},"arguments":[)";
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Base + "0,305418240,3,0]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    ASSERT_TRUE(O.getObject("kernel_calls"));
    EXPECT_EQ(O.getObject("kernel_calls")->getString("__drm_dev_dbg"), "0x1");
    const auto *Log = O.getArray("printk");
    ASSERT_TRUE(Log && Log->size() == 1);
    const auto *Line = Log->front().getAsObject();
    ASSERT_TRUE(Line);
    EXPECT_EQ(Line->getInteger("level"), 7);
    EXPECT_EQ(Line->getString("text"), "gpu 12:34:56:78:90");
    EXPECT_EQ(Line->getInteger("drm_category"), 3);
    EXPECT_EQ(Line->getString("device"), "0x12345000");
  }
  const std::string Invalid = I386 ? "4294967295" : R"("0xffffffffffffffff")";
  auto Quiet = create("drivers-O2.ko", Base + "0," + Invalid + ",2,1]");
  ASSERT_TRUE(bool(Quiet)) << llvm::toString(Quiet.takeError());
  auto Stop = llvm::cantFail(Quiet->Run->run());
  EXPECT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
  auto Snapshot = report(*Quiet);
  EXPECT_FALSE(Snapshot.getAsObject()->get("printk"));
  EXPECT_EQ(Snapshot.getAsObject()->getString("helper_bytes"), "0x0");
  auto Reject = [&](std::string Args, const char *Why) {
    auto Bad = create("drivers-O2.ko", Base + Args + "]");
    ASSERT_TRUE(bool(Bad)) << llvm::toString(Bad.takeError());
    auto E = llvm::cantFail(Bad->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
  };
  Reject("1,0,3,0", "dynamic DRM");
  Reject("0," + Invalid + ",3,0", "device pointer");
  Reject(I386 ? "0,0,32,0" : "0,0,64,0", "category");
  Reject("0,0,3,1", "not readable");
  if (I386) {
    auto Wide = create("drivers-O2.ko", Entry + "4294967296}");
    ASSERT_FALSE(bool(Wide));
    EXPECT_NE(llvm::toString(Wide.takeError()).find("exceeds i386"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyChecksMaskBeforeDereferencingFormat) {
  // With the category disabled the format argument can remain unmapped.
  for (const auto *Args : {"0,63,1", "0,64,1", "1,1,1", "0,0,1"}) {
    SCOPED_TRACE(Args);
    auto Scene = create(
        "drivers-O0.ko",
        std::string(
            R"(,"symbol":"guest_drm_debug","driver_policy":{"drm_debug":1},"arguments":[)") +
            Args + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    if (llvm::StringRef(Args) == "0,63,1") {
      EXPECT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      EXPECT_FALSE(Snapshot.getAsObject()->get("printk"));
      EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
    } else
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  }
  auto Scene = create(
      "drivers-O2.ko",
      R"(,"symbol":"guest_drm_debug","driver_policy":{"usb_disabled":false},"arguments":[0,0,1])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto Stop = llvm::cantFail(Scene->Run->run());
  EXPECT_NE(Stop.Diagnostic.find("driver_policy.drm_debug"), std::string::npos)
      << Stop.Diagnostic;
  for (auto Value :
       {R"({})", R"({"usb_disabled":0})", R"({"firmware_drivers_only":null})",
        R"({"debugfs":"on"})", R"({"debugfs":false})", R"({"debugfs":null})",
        R"({"need_resched":true})", R"({"need_resched":0})",
        R"({"drm_debug":-1})", R"({"firmware_only":true})"}) {
    SCOPED_TRACE(Value);
    auto Bad =
        create("drivers-O2.ko", std::string(R"(,"driver_policy":)") + Value);
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution,
       DMIQueriesReturnGuestPointersAndMatchSystemTables) {
  checkDMIQueries();
}

void LinuxKernelExecution::checkDMIQueries() {
  for (auto Fixture : {"dmi-O0.ko", "dmi-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_dmi","dmi":{
      "bios_date":"","sys_vendor":"NeverD Labs","product_name":"Beam 7",
      "board_name":"K1","oem_strings":["panel-la"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    auto *Inventory = O.getObject("dmi");
    ASSERT_TRUE(Inventory);
    EXPECT_EQ(Inventory->getString("mapped_bytes"), "0x1000");
    EXPECT_EQ(Inventory->getString("oem_strings"), "0x1");
    auto *Addresses = Inventory->getObject("addresses");
    ASSERT_TRUE(Addresses && Addresses->size() == 4);
    ASSERT_TRUE(Addresses->getString("product_name"));
    EXPECT_EQ(O.getString("return_value"),
              Addresses->getString("product_name"));
    auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("dmi_first_match"), "0x2");
    EXPECT_EQ(Calls->getString("dmi_check_system"), "0x1");

    auto Empty = create(Fixture, R"(,"symbol":"guest_dmi_absent","dmi":{})");
    ASSERT_TRUE(bool(Empty)) << llvm::toString(Empty.takeError());
    auto Done = llvm::cantFail(Empty->Run->run());
    ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
    auto Result = report(*Empty);
    EXPECT_EQ(Result.getAsObject()->getString("return_value"), "0x1");
  }
}

TEST_P(LinuxKernelExecution, DMICallbacksResumeTableInGuestOrder) {
  checkDMICallbacks();
}

TEST_P(LinuxI386Execution, DMICallbacksResumeTableInGuestOrder) {
  checkDMICallbacks();
}

void LinuxKernelExecution::checkDMICallbacks() {
  for (auto *File : {"dmi-O0.ko", "dmi-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode : {0u, 1u, 2u}) {
      SCOPED_TRACE(Mode);
      std::string Fields =
          R"(,"symbol":"guest_dmi_callbacks","dmi":{"board_name":"K1"},"arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (GetParam().ISA == GuestArchitecture::AArch64)
        Fields += R"(,"shadow_call_stack":true)";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      auto Done = llvm::cantFail(Run.run());
      if (Mode == 2) {
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        EXPECT_NE(Done.Diagnostic.find("nested DMI match callback"),
                  std::string::npos)
            << Done.Diagnostic;
        continue;
      }
      ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
      EXPECT_EQ(word(Run, symbol(Run, "visit_order")), Mode ? 123u : 12u);
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Mode ? "0x4" : "0x3");
      auto *Inventory = O.getObject("dmi");
      auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Inventory && Calls);
      auto Count = Mode ? "0x3" : "0x2";
      EXPECT_EQ(Inventory->getString("callbacks_returned"), Count);
      EXPECT_EQ(Calls->getString("dmi_check_system"), "0x1");
      EXPECT_EQ(Calls->getString("dmi_match"), Count);
      EXPECT_EQ(Calls->getString("dmi_first_match"), Count);
    }
  }
}

TEST_P(LinuxKernelExecution, DMIValidatesSelectedRecordsAndProtectsStrings) {
  checkDMIValidation();
}

void LinuxKernelExecution::checkDMIValidation() {
  unsigned Mode = 0;
  for (auto Why : {"callback", "table slot", "unterminated DMI",
                   "information slot", "system ID table", ""}) {
    SCOPED_TRACE(Mode);
    auto Scene = create(
        "dmi-O2.ko",
        std::string(
            R"(,"symbol":"guest_dmi_invalid","dmi":{"sys_vendor":"N","board_name":"K1","product_name":"Test"},"arguments":[)") +
            std::to_string(Mode++) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    if (*Why)
      EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos)
          << Stop.Diagnostic;
  }
  for (auto Value :
       {R"([])", R"({"board":1})", R"({"board_name":null})",
        R"({"oem_strings":"A"})", R"({"oem_strings":["a\u0000b"]})"}) {
    auto Scene = create("dmi-O2.ko", std::string(R"(,"dmi":)") + Value);
    ASSERT_FALSE(bool(Scene)) << Value;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationRejectsInvalidObservations) {
  for (
      auto Records :
      {R"([])", R"([5])", R"([{"bus":"platform","driver":"platform"}])",
       R"([{"bus":"pci","driver":"controller","errno":0}])",
       R"([{"bus":"spi","driver":"spi","driver_offset":1,"errno":0}])",
       R"([{"bus":"unknown","driver":"platform","errno":0}])",
       R"([{"class":"","errno":0}])",
       R"([{"class":"device_class","misc":"misc_device","errno":0}])",
       R"([{"led_trigger":"led_a","driver_offset":8,"errno":0}])",
       R"([{"bus":"misc","driver":"misc_device","errno":0}])",
       R"([{"misc":"misc_device","module_name":"demo","errno":0}])",
       R"([{"class":"device_class","bus":"hid","errno":0}])",
       R"([{"class":"device_class","driver":"sensor","errno":0}])",
       R"([{"class":"device_class","module_name":"demo","errno":0}])",
       R"([{"class":"device_class","driver_offset":8,"errno":0}])",
       R"([{"bus":"i2c","driver":"sensor","driver_offset":8,"errno":0}])",
       R"([{"bus":"platform","driver":"platform","module_name":"m","errno":0}])",
       R"([{"bus":"platform","driver":"platform","errno":4096}])"}) {
    SCOPED_TRACE(Records);
    auto Scene = create("drivers-O2.ko",
                        std::string(R"(,"driver_registrations":)") + Records);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, LinkedImageUsesLinkAddressesAndExplicitEntry) {
  auto Scene =
      create("linked.elf", R"(,"symbol":"accumulate","arguments":[7,4])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  auto E = llvm::cantFail(R.run());
  ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
  EXPECT_EQ(word(R, symbol(R, "total")), 42u);
  EXPECT_EQ(symbol(R, "total"), symbol(R, "storage"));
  EXPECT_FALSE(llvm::cantFail(R.modules().lookupSymbol("kernel", "missing")));
  auto Data = create("linked.elf", R"(,"symbol":"total")");
  ASSERT_FALSE(bool(Data));
  EXPECT_NE(llvm::toString(Data.takeError()).find("non-executable"),
            std::string::npos);
  const auto Entry = symbol(R, "accumulate");
  EXPECT_EQ(Entry, X64 ? 0xffffffff81000000ULL : 0xffffffc080000000ULL);
  auto Snapshot = report(*Scene);
  EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
  auto Address =
      create("linked.elf", (llvm::Twine(R"(,"entry":")") +
                            std::to_string(Entry) + R"(","arguments":[2,3])")
                               .str());
  ASSERT_TRUE(bool(Address)) << llvm::toString(Address.takeError());
  auto Run = llvm::cantFail(Address->Run->run());
  ASSERT_EQ(Run.Reason, Reason::Completed) << Run.Diagnostic;
  auto Value = report(*Address);
  EXPECT_EQ(Value.getAsObject()->getString("return_value"), "0x1A");
}

TEST_P(LinuxKernelExecution, ModuleUsesOnlyTheDeclaredKernelsVersionedExports) {
  auto Scene = create(
      "consumer.ko",
      R"(,"kernel_id":"provider","symbol":"update_counter","arguments":[7])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  auto Address = llvm::cantFail(R.modules().lookupExport("provider", "total"));
  ASSERT_TRUE(Address);
  EXPECT_EQ(Address->Kind, modules::SymbolKind::Data);
  EXPECT_EQ(word(R, Address->Address), 17u);
  auto E = llvm::cantFail(R.run());
  ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
  EXPECT_EQ(word(R, Address->Address), 42u);
  auto Snapshot = report(*Scene);
  EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x3B");
  EXPECT_EQ(Snapshot.getAsObject()->getString("kernel_id"), "provider");
  EXPECT_EQ(Snapshot.getAsObject()->getString("bound_symbols"), "0x2");
  EXPECT_EQ(Snapshot.getAsObject()->getString("checked_versions"), "0x2");
  auto WrongVersion = create("mismatch.ko", R"(,"kernel_id":"provider")");
  ASSERT_FALSE(bool(WrongVersion));
  EXPECT_NE(
      llvm::toString(WrongVersion.takeError()).find("version mismatch: total"),
      std::string::npos);
  auto WrongISA = create("consumer.ko", R"(,"kernel_id":"other")");
  ASSERT_FALSE(bool(WrongISA));
  EXPECT_NE(llvm::toString(WrongISA.takeError()).find("architecture"),
            std::string::npos);
  auto Unpaired = create("consumer.ko", "");
  ASSERT_FALSE(bool(Unpaired));
  EXPECT_NE(llvm::toString(Unpaired.takeError()).find("total"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, SharesOnlyDeclaredImportsAcrossModules) {
  checkSharedImports();
}

TEST_P(LinuxKernelExecution, DependenciesStartAndUnwindInOrder) {
  checkDependencyLifecycle();
}
TEST_P(LinuxI386Execution, DependenciesStartAndUnwindInOrder) {
  checkDependencyLifecycle();
}

void LinuxKernelExecution::checkDependencyLifecycle() {
  const std::string Link = R"(,"dependency_ids":["life_base","life_bridge"])";
  const std::string Cycle =
      R"(,"dependency_lifecycle":["life_base","life_bridge"])";
  const std::string Setup =
      R"(,"symbol":"init_module","cleanup":true,"share_imports":true,)"
      R"("import_data":{"life_events":{"size":4096,"writable":true,"bytes_hex":"0)";
  const char *Stages =
      R"({"pause_stages":["loaded","dependencies_ready","returned","cleaned","dependencies_cleaned"]})";
  for (unsigned Fail = 0; Fail <= 4; ++Fail) {
    SCOPED_TRACE(Fail);
    auto Scene = create(
        "lifecycle-3.ko",
        Setup + std::to_string(Fail) + R"("}})" + Cycle +
            (Fail == 0 || Fail == 2 ? R"(,"resolve_dependencies":true)" : Link),
        Stages);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto E = llvm::cantFail(R.run());
    ASSERT_EQ(E.Stage, "loaded") << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *Imports = Snapshot.getAsObject()->getObject("declared_imports");
    ASSERT_TRUE(Imports && Imports->getObject("life_events"));
    uint64_t Address;
    ASSERT_FALSE(Imports->getObject("life_events")
                     ->getString("address")
                     ->getAsInteger(0, Address));
    auto Order = [&]() {
      auto Data = llvm::cantFail(R.readMemory(Address + 4, 4));
      return llvm::support::endian::read32le(Data.data());
    };
    auto Step = [&](llvm::StringRef Stage, unsigned Expected) {
      ASSERT_EQ(llvm::toString(R.resume()), "");
      auto Stop = llvm::cantFail(R.run());
      ASSERT_EQ(Stop.Stage, Stage) << Stop.Diagnostic;
      EXPECT_EQ(Order(), Expected);
    };
    EXPECT_EQ(Order(), 0u);
    bool DependencyFailed = Fail == 1 || Fail == 2;
    if (!DependencyFailed) {
      ASSERT_NO_FATAL_FAILURE(Step("dependencies_ready", 12));
      ASSERT_NO_FATAL_FAILURE(Step("returned", 123));
      if (Fail != 3)
        ASSERT_NO_FATAL_FAILURE(Step("cleaned", 1236));
    }
    unsigned Final[] = {123654, 1, 124, 12354, 123654};
    ASSERT_NO_FATAL_FAILURE(Step("dependencies_cleaned", Final[Fail]));
    Snapshot = report(*Scene);
    const auto &Root = *Snapshot.getAsObject();
    const auto *Deps = Root.getArray("dependencies");
    ASSERT_TRUE(Deps);
    ASSERT_EQ(Deps->size(), 2u);
    for (unsigned I = 0; I < 2; ++I) {
      const auto &D = *(*Deps)[I].getAsObject();
      EXPECT_EQ(D.getString("module_id"), I ? "life_bridge" : "life_base");
      EXPECT_TRUE(D.getString("init_entry") && D.getString("cleanup_entry"));
      bool Ran = !DependencyFailed || I < Fail;
      bool Cleaned = Ran && I + 1 != Fail;
      EXPECT_EQ(D.getBoolean("cleanup_returned"), Cleaned);
      EXPECT_EQ(D.getInteger("init_order").value_or(0), Ran ? I + 1 : 0);
      EXPECT_EQ(D.getInteger("cleanup_order").value_or(0),
                Cleaned ? (Fail == 2 ? 1 : 2 - I) : 0);
      if (Ran)
        EXPECT_EQ(D.getInteger("init_status"),
                  Fail == I + 1 ? -19 : (Fail == 4 && I == 1 ? 7 : 0));
      else
        EXPECT_FALSE(D.get("init_status"));
    }
    ASSERT_EQ(llvm::toString(R.resume()), "");
    auto Finish = R.run();
    ASSERT_TRUE(bool(Finish)) << llvm::toString(Finish.takeError());
    if (DependencyFailed) {
      EXPECT_FALSE(Root.get("init_status"));
      EXPECT_EQ(Root.getString("failed_dependency"),
                Fail == 1 ? "life_base" : "life_bridge");
      EXPECT_EQ(Finish->State, ExecutionRunState::Failed);
      EXPECT_NE(Finish->Diagnostic.find("dependency init_module failed"),
                std::string::npos);
    } else {
      EXPECT_EQ(Root.getInteger("init_status"), Fail == 3 ? -19 : 0);
      EXPECT_EQ(Root.getBoolean("cleanup_returned"), Fail != 3);
      EXPECT_EQ(Finish->Reason, Reason::Completed) << Finish->Diagnostic;
    }
  }
  for (const char *IDs :
       {"[]", R"(["life_main"])", R"(["life_base","life_base"])",
        R"(["life_bridge","life_base"])"}) {
    auto Scene =
        create("lifecycle-3.ko",
               Setup + R"(0"}})" + Link + R"(,"dependency_lifecycle":)" + IDs);
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("dependency_lifecycle"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DependencyDriverObjectsUseTheirOwnImage) {
  checkDependencyDrivers();
}
TEST_P(LinuxI386Execution, DependencyDriverObjectsUseTheirOwnImage) {
  checkDependencyDrivers();
}

void LinuxKernelExecution::checkDependencyDrivers() {
  const unsigned Width = GetParam().ISA == GuestArchitecture::X86 ? 4 : 8;
  const std::string Inputs =
      R"(,"symbol":"init_module","cleanup":true,"share_imports":true,)"
      R"("resolve_dependencies":true,"dependency_lifecycle":["life_base","life_bridge"],)"
      R"("driver_policy":{"debugfs":"off","cxl_einj":"off"},)"
      R"("deferred_work":[{"dependency_id":"life_bridge","work":"life_work","function":"idle"}],)"
      R"("driver_registrations":[)"
      R"({"dependency_id":"life_base","bus":"platform","driver":"life_platform","errno":0},)"
      R"({"dependency_id":"life_bridge","bus_type":"life_bus","errno":0},)"
      R"({"dependency_id":"life_bridge","device_driver":"life_child","bus_symbol":"life_bus",)"
      R"("name":"life","errno":0,"driver_offset":)" +
      std::to_string(Width) +
      R"(}],"import_data":{"life_events":{"size":4096,"writable":true,"bytes_hex":"0)";
  for (int Mode : {5, 6, 7, 8}) {
    SCOPED_TRACE(Mode);
    auto Scene =
        create("lifecycle-3.ko", Inputs + std::to_string(Mode) + R"("}})",
               R"({"pause_stages":["dependencies_ready"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    auto Step = llvm::cantFail(Run.run());
    if (Mode == 6 || Mode == 7) {
      EXPECT_EQ(Step.State, ExecutionRunState::Failed);
      EXPECT_NE(Step.Diagnostic.find(
                    Mode == 6 ? "wrong owner"
                              : "device_driver module owner mismatch"),
                std::string::npos)
          << Step.Diagnostic;
      continue;
    }
    ASSERT_EQ(Step.Stage, "dependencies_ready") << Step.Diagnostic;
    auto Check = [&](bool Released) {
      auto Snapshot = report(*Scene);
      const auto *Drivers =
          Snapshot.getAsObject()->getObject("driver_registrations");
      ASSERT_TRUE(Drivers);
      EXPECT_EQ(Drivers->getString("active"), Released ? "0x0" : "0x3");
      auto *Records = Drivers->getArray("records");
      ASSERT_TRUE(Records);
      ASSERT_EQ(Records->size(), 3u);
      auto &Base = *(*Records)[0].getAsObject();
      auto &Bus = *(*Records)[1].getAsObject();
      auto &Child = *(*Records)[2].getAsObject();
      EXPECT_EQ(Base.getString("dependency_id"), "life_base");
      EXPECT_EQ(Child.getString("dependency_id"), "life_bridge");
      ASSERT_TRUE(Base.getString("owner"));
      ASSERT_TRUE(Child.getString("owner"));
      EXPECT_NE(Drivers->getString("owner"), Base.getString("owner"));
      EXPECT_NE(Base.getString("owner"), Bus.getString("owner"));
      EXPECT_EQ(Bus.getString("owner"), Child.getString("owner"));
      EXPECT_EQ(Child.getString("bus_address"), Bus.getString("address"));
      if (Released) {
        EXPECT_EQ(Base.getInteger("release_order"), 3);
        EXPECT_EQ(Bus.getInteger("release_order"), 2);
        EXPECT_EQ(Child.getInteger("release_order"), 1);
      }
      const auto *Work = Snapshot.getAsObject()->getObject("deferred_work");
      ASSERT_TRUE(Work);
      const auto *Items = Work->getArray("items");
      ASSERT_TRUE(Items && Items->size() == 1);
      const auto &Item = *Items->front().getAsObject();
      EXPECT_EQ(Item.getString("dependency_id"), "life_bridge");
      EXPECT_EQ(Item.getString("idle_cancels"), Released ? "0x1" : "0x0");
      const auto *CPER = Item.getObject("cxl_cper");
      ASSERT_TRUE(CPER);
      EXPECT_EQ(CPER->getBoolean("registered"), !Released);
      EXPECT_EQ(CPER->getString("registrations"), "0x1");
      EXPECT_EQ(CPER->getString("unregistrations"), Released ? "0x1" : "0x0");
    };
    ASSERT_NO_FATAL_FAILURE(Check(false));
    ASSERT_EQ(llvm::toString(Run.resume()), "");
    Step = llvm::cantFail(Run.run());
    if (Mode == 8) {
      EXPECT_EQ(Step.State, ExecutionRunState::Failed);
      EXPECT_NE(Step.Diagnostic.find("still has an active device_driver"),
                std::string::npos)
          << Step.Diagnostic;
      continue;
    }
    ASSERT_EQ(Step.Reason, Reason::Completed) << Step.Diagnostic;
    ASSERT_NO_FATAL_FAILURE(Check(true));
  }
  auto Invalid = [&](llvm::StringRef From, llvm::StringRef To,
                     llvm::StringRef Expected) {
    auto Bad = Inputs + R"(5"}})";
    auto Pos = Bad.find(From.str());
    ASSERT_NE(Pos, std::string::npos);
    Bad.replace(Pos, From.size(), To.str());
    auto Scene = create("lifecycle-3.ko", Bad);
    ASSERT_FALSE(bool(Scene));
    auto Message = llvm::toString(Scene.takeError());
    EXPECT_NE(Message.find(Expected.str()), std::string::npos) << Message;
  };
  Invalid(R"("life_bridge","work")", R"("other","work")", "dependency_id");
  Invalid(R"("life_base","bus")", R"("other","bus")", "dependency_id");
  Invalid(R"("life_bridge","device_driver")", R"("life_base","device_driver")",
          "earlier bus_type");
  Invalid(R"("cxl_einj":"off")", R"("cxl_einj":"on")", "cxl_einj");
  Invalid(R"("driver_offset":)", R"("driver_offset":1000)",
          "invalid device_driver prefix");
}

void LinuxKernelExecution::checkSharedImports() {
  const std::string Inputs =
      R"(,"symbol":"init_module")"
      R"(,"import_data":{"shared_data":{"size":4096,"bytes_hex":"28","writable":true}})"
      R"(,"import_kinds":{"strlen":"function","common_marker":"opaque",)"
      R"("provider_marker":"opaque","user_marker":"opaque")";
  const std::string Dependencies = R"(,"dependency_ids":["guest_provider"])";
  const std::string Fields = R"(,"share_imports":true)" + Inputs;
  for (bool Resolve : {false, true}) {
    SCOPED_TRACE(Resolve);
    auto Scene = create(
        "shared-user.ko",
        Fields + "}" +
            (Resolve ? R"(,"resolve_dependencies":true)" : Dependencies));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getBoolean("share_imports"), true);
    EXPECT_EQ(O.getInteger("init_status"), 0);
    EXPECT_EQ(O.getString("checked_versions"), "0x1");
    ASSERT_TRUE(O.getObject("kernel_calls"));
    EXPECT_EQ(O.getObject("kernel_calls")->getString("strlen"), "0x2");
    auto *Imports = O.getObject("declared_imports");
    ASSERT_TRUE(Imports);
    ASSERT_EQ(Imports->size(), 5u);
    std::set<uint64_t> Addresses;
    for (const auto &[Name, V] : *Imports) {
      auto *Entry = V.getAsObject();
      ASSERT_TRUE(Entry && Entry->getString("address"));
      uint64_t Address;
      ASSERT_FALSE(Entry->getString("address")->getAsInteger(0, Address));
      EXPECT_TRUE(Addresses.insert(Address).second);
      if (Name == "shared_data") {
        EXPECT_EQ(Entry->getString("kind"), "data");
        EXPECT_EQ(word(*Scene->Run, Address), 42u);
      } else
        EXPECT_EQ(Entry->getString("kind"),
                  Name == "strlen" ? "function" : "opaque");
    }
  }
  for (const auto &[Options, Diagnostic] :
       {std::pair{Fields + "}", "requires module dependencies"},
        std::pair{Fields + R"(,"unused":"opaque"})" + Dependencies,
                  "unused import declaration"},
        std::pair{Fields + R"(,"shared_update":"function"})" + Dependencies,
                  "conflicts with provider"},
        std::pair{Inputs + "}" + Dependencies,
                  "unresolved module data reference"}}) {
    auto Bad = create("shared-user.ko", Options);
    ASSERT_FALSE(bool(Bad));
    auto Error = llvm::toString(Bad.takeError());
    EXPECT_NE(Error.find(Diagnostic), std::string::npos) << Error;
  }
}

TEST_P(LinuxKernelExecution, ExplicitDependenciesResolveAfterRelocation) {
  auto Scene = create(
      "leaf.ko",
      R"(,"kernel_id":"provider","dependency_ids":["bridge"],"monotonic_ns":37,"symbol":"init_module")");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  auto Total = llvm::cantFail(R.modules().lookupExport("provider", "total"));
  ASSERT_TRUE(Total);
  EXPECT_EQ(word(R, Total->Address), 17u);
  auto Update =
      llvm::cantFail(R.modules().lookupExport("bridge", "update_counter"));
  ASSERT_TRUE(Update);
  EXPECT_EQ(Update->Kind, modules::SymbolKind::Function);
  auto Result = llvm::cantFail(R.run());
  ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
  EXPECT_EQ(word(R, Total->Address), 42u);
  auto Snapshot = report(*Scene);
  auto *O = Snapshot.getAsObject();
  ASSERT_TRUE(O && O->getObject("kernel_calls"));
  EXPECT_EQ(O->getInteger("init_status"), 0);
  EXPECT_EQ(O->getString("checked_versions"), "0x1");
  EXPECT_EQ(O->getObject("kernel_calls")->getString("ktime_get_ns"), "0x1");
  const auto *D = O->getArray("dependencies");
  ASSERT_TRUE(D && D->size() == 1 && D->front().getAsObject());
  EXPECT_EQ(D->front().getAsObject()->getString("module_id"), "bridge");
  EXPECT_EQ(D->front().getAsObject()->getString("checked_versions"), "0x2");
  for (const auto &[Fields, Message] :
       {std::pair{R"(,"kernel_id":"provider")", "update_counter"},
        std::pair{R"(,"kernel_id":"provider","dependency_ids":["empty"])",
                  "export table"},
        std::pair{R"(,"dependency_ids":["bridge","bridge"])", "distinct"},
        std::pair{R"(,"dependency_ids":["kernel"])", "distinct"},
        std::pair{R"(,"dependency_ids":["provider"])", "architecture"}}) {
    auto Bad = create("leaf.ko", Fields);
    ASSERT_FALSE(bool(Bad)) << Fields;
    EXPECT_NE(llvm::toString(Bad.takeError()).find(Message), std::string::npos)
        << Fields;
  }
}

TEST_P(LinuxKernelExecution, DeclaredDependenciesUseOnlyNamedCatalogueIDs) {
  auto Scene = create(
      "leaf.ko",
      R"(,"kernel_id":"provider","resolve_dependencies":true,"monotonic_ns":37,"symbol":"init_module")");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &Run = *Scene->Run;
  EXPECT_FALSE(Run.modules().find("unused"));
  EXPECT_FALSE(Run.modules().find("bridge"));
  ASSERT_TRUE(Run.modules().find("guest_consumer"));
  auto Result = llvm::cantFail(Run.run());
  ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
  auto Snapshot = report(*Scene);
  const auto *O = Snapshot.getAsObject();
  ASSERT_TRUE(O);
  EXPECT_EQ(O->getString("dependency_source"), "modinfo");
  EXPECT_EQ(O->getInteger("init_status"), 0);
  const auto *D = O->getArray("dependencies");
  ASSERT_TRUE(D && D->size() == 1 && D->front().getAsObject());
  EXPECT_EQ(D->front().getAsObject()->getString("module_id"), "guest_consumer");
  EXPECT_EQ(D->front().getAsObject()->getString("checked_versions"), "0x2");

  auto Bad =
      create("leaf.ko", R"(,"resolve_dependencies":true,"dependency_ids":[])");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("choose"), std::string::npos);
  Bad = create("linked.elf", R"(,"resolve_dependencies":true)");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("Linux module"),
            std::string::npos);
  Bad = create("O2.ko", R"(,"resolve_dependencies":true)");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("depends"), std::string::npos);
}

LinuxModuleInfo declared(llvm::StringRef Name, llvm::StringRef Dependencies) {
  LinuxModuleInfo Info;
  Info.Name = Name;
  Info.Dependencies = Dependencies;
  return Info;
}

TEST(LinuxModuleDependencies, NormalizesDiamondsAndPreservesProviderOrder) {
  std::vector<std::string> Prepared;
  auto Order = moduleDependencyOrder(
      declared("root", "one,two,base-lib"),
      [&](llvm::StringRef ID) -> llvm::Expected<LinuxModuleInfo> {
        Prepared.push_back(ID.str());
        if (ID == "one")
          return declared("one", "base-lib");
        if (ID == "two")
          return declared("two", "base_lib,extra");
        return declared(ID, "");
      });
  ASSERT_TRUE(bool(Order)) << llvm::toString(Order.takeError());
  EXPECT_EQ(*Order,
            (std::vector<std::string>{"base_lib", "one", "extra", "two"}));
  EXPECT_EQ(Prepared,
            (std::vector<std::string>{"one", "base_lib", "two", "extra"}));
}

TEST(LinuxModuleDependencies, RejectsConflictsCyclesAndMalformedRecords) {
  auto Lookup = [](llvm::StringRef ID) -> llvm::Expected<LinuxModuleInfo> {
    if (ID == "wrong")
      return declared("other", "");
    if (ID == "missing")
      return failure("missing fixture");
    return declared(ID, ID == "a" ? "b" : "a");
  };
  for (const auto &[Input, Part] : {std::pair{"a", "cyclic"},
                                    {"root", "cyclic"},
                                    {"wrong", "disagrees"},
                                    {"missing", "missing fixture"},
                                    {"..", "invalid"},
                                    {"/tmp/x", "invalid"},
                                    {"a,", "empty"},
                                    {",a", "invalid"}}) {
    auto Result = moduleDependencyOrder(declared("root", Input), Lookup);
    ASSERT_FALSE(bool(Result)) << Input;
    EXPECT_NE(llvm::toString(Result.takeError()).find(Part), std::string::npos);
  }
}

TEST(LinuxModuleDependencies, BoundsDistinctProvidersBeforeLookup) {
  std::string Names;
  const auto Limit = limits::emulation::kLinuxKernelMaxDependencies;
  for (unsigned I = 0; I != Limit; ++I)
    Names += (I ? ",m" : "m") + std::to_string(I);
  unsigned Calls = 0;
  auto Lookup = [&](llvm::StringRef ID) -> llvm::Expected<LinuxModuleInfo> {
    ++Calls;
    return declared(ID, "");
  };
  auto Good = moduleDependencyOrder(declared("root", Names), Lookup);
  ASSERT_TRUE(bool(Good)) << llvm::toString(Good.takeError());
  EXPECT_EQ(Good->size(), Limit);
  EXPECT_EQ(Calls, Limit);
  Calls = 0;
  Names += ",m0,extra";
  auto Bad = moduleDependencyOrder(declared("root", Names), Lookup);
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("too many"),
            std::string::npos);
  EXPECT_EQ(Calls, Limit);
}

TEST_P(LinuxKernelExecution, ArenaAlignmentZeroFillReuseAndLifetime) {
  for (auto *Fixture : {"O0.ko", "O2.ko"}) {
    auto Scene =
        create(Fixture,
               R"(,"symbol":"guest_heap","heap":{"size":4096,"fill":"0xa5"})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x0");
    const auto *H = O.getObject("heap");
    ASSERT_NE(H, nullptr);
    EXPECT_EQ(H->getString("live"), "0x0");
    EXPECT_EQ(H->getString("peak_bytes"), "0x1000");
    EXPECT_EQ(H->getString("allocations"), "0x5");
    EXPECT_EQ(H->getString("frees"), "0x5");
    EXPECT_EQ(H->getString("failed"), "0x1");
    auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(HeapBase, 1, Execute)));
    EXPECT_EQ(word(*Scene->Run, HeapBase + 16), 0u);
  }
}

TEST_P(LinuxKernelExecution, SysfsUsesKernelPagesAndOneOptionalNewline) {
  const std::string Fields =
      R"(,"symbol":"guest_attributes","heap":{"size":65536,"fill":165})";
  for (unsigned Page : {4096u, 16384u, 65536u}) {
    if (X64 && Page != 4096)
      continue;
    const std::string Size = std::to_string(Page);
    const std::string Granule = X64 ? "" : ",\"kernel_page_size\":" + Size;
    for (auto *Fixture : {"sysfs-O0.ko", "sysfs-O2.ko"}) {
      SCOPED_TRACE(Fixture);
      SCOPED_TRACE(Page);
      auto Scene =
          create(Fixture, Fields + Granule + ",\"arguments\":[" + Size + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x0");
      EXPECT_EQ(O.getString("kernel_page_size"), "0x" + llvm::utohexstr(Page));
      ASSERT_TRUE(O.getObject("heap"));
      EXPECT_EQ(O.getObject("heap")->getString("live"), "0x0");
    }
  }
  for (unsigned Page : {0u, 8192u, X64 ? 16384u : 32768u}) {
    auto Scene =
        create("sysfs-O2.ko", ",\"kernel_page_size\":" + std::to_string(Page));
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("kernel_page_size"),
              std::string::npos);
  }
  if (!X64) {
    auto Scene = create("sysfs-O2.ko", Fields + R"(,"arguments":[4096])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find("kernel_page_size"), std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, SeqFileAppendsGuestBytesAndMarksOverflow) {
  checkSeqFile();
}

TEST_P(LinuxI386Execution, SeqFileCombinesRegparmAndCdecl) { checkSeqFile(); }

void LinuxKernelExecution::checkSeqFile() {
  for (const char *Fixture : {"seq-O0.ko", "seq-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_seq")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x0");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("seq_printf"), "0x5");
    EXPECT_EQ(Calls->getString("seq_puts"), "0x2");
    EXPECT_EQ(Calls->getString("__seq_puts"), "0x1");
    EXPECT_EQ(Calls->getString("seq_write"), "0x5");
    EXPECT_EQ(Calls->getString("seq_putc"), "0x4");
  }
}

TEST_P(LinuxKernelExecution, SeqFileRejectsInvalidBuffersAndFormats) {
  checkSeqFileRefusals();
}

TEST_P(LinuxI386Execution, SeqFileRejectsInvalidBuffersAndFormats) {
  checkSeqFileRefusals();
}

void LinuxKernelExecution::checkSeqFileRefusals() {
  unsigned Mode = 0;
  for (const char *Why :
       {"buffer or count", "buffer or count", "buffer or count",
        "overlapping seq_write", "not readable", "not writable",
        "format conversion", "format size exceeds INT_MAX",
        "overlapping seq_puts", "invalid seq_file address"}) {
    SCOPED_TRACE(Mode);
    auto Scene =
        create("seq-O2.ko", R"(,"symbol":"guest_seq_invalid","arguments":[)" +
                                std::to_string(Mode++) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, DynamicDebugPreservesSiteAndDeviceIdentities) {
  checkDynamicDebug();
}
TEST_P(LinuxI386Execution, DynamicDebugPreservesSiteAndDeviceIdentities) {
  checkDynamicDebug();
}

void LinuxKernelExecution::checkDynamicDebug() {
  for (const char *Fixture : {"device-O0.ko", "device-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(
        Fixture, R"(,"symbol":"guest_debug","arguments":["0x4100","0x1230"])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    auto *Rows = O.getArray("printk");
    ASSERT_TRUE(Rows && Rows->size() == 3);
    for (const auto &Value : *Rows) {
      auto *Row = Value.getAsObject();
      ASSERT_TRUE(Row);
      EXPECT_EQ(Row->getString("debug_descriptor"), "0x4100");
      EXPECT_EQ(Row->getInteger("level"), 7);
      EXPECT_EQ(Row->getBoolean("continuation"), false);
    }
    EXPECT_FALSE((*Rows)[0].getAsObject()->get("device"));
    EXPECT_EQ((*Rows)[0].getAsObject()->getString("text"), "\0012trace in -3");
    EXPECT_EQ((*Rows)[1].getAsObject()->getString("device"), "0x1230");
    EXPECT_EQ((*Rows)[1].getAsObject()->getString("text"),
              "dev 1:2:3:4:5:6:7 2a");
    EXPECT_EQ((*Rows)[1].getAsObject()->getBoolean("newline"), true);
    EXPECT_EQ((*Rows)[2].getAsObject()->getString("device"), "0x0");
    EXPECT_EQ((*Rows)[2].getAsObject()->getBoolean("newline"), false);
  }
  const char *InvalidSite = GetParam().ISA == GuestArchitecture::X86
                                ? R"("0xffffffff")"
                                : R"("0xffffffffffffffff")";
  for (const char *Site : {"0", InvalidSite}) {
    auto Scene = create(
        "device-O2.ko",
        std::string(R"(,"symbol":"guest_debug","arguments":[)") + Site + ",1]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find("debug descriptor"), std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, RegulatorConsumersTrackOwnershipAndRanges) {
  checkSupplies();
}
TEST_P(LinuxI386Execution, RegulatorConsumersTrackOwnershipAndRanges) {
  checkSupplies();
}

void LinuxKernelExecution::checkSupplies() {
  auto Create = [&](const char *File, const std::string &Rows,
                    bool Limit = false) {
    return create(File,
                  (Limit ? std::string(R"(,"symbol":"guest_supply_limit")")
                         : std::string(R"(,"symbol":"guest_supplies")")) +
                      R"(,"arguments":["0x1230",88],"regulators":{"initial":)" +
                      (Limit ? R"([{"consumer":88,"enabled":1}])" : "[]") +
                      R"(,"transactions":[)" + Rows + "]}");
  };
  const std::string Get =
      R"({"op":"devm_regulator_get_optional","device":"0x1230","supply":"vdd",)";
  const std::string Acquire = Get + R"("consumer":33})";
  const std::string Range =
      R"(,{"op":"regulator_set_voltage","consumer":33,"min_uV":1780000,"max_uV":1820000})";
  const std::string Load =
      R"(,{"op":"regulator_set_load","consumer":33,"load_uA":8000})";
  const std::string Enable = R"(,{"op":"regulator_enable","consumer":33})";
  const std::string Disable = R"(,{"op":"regulator_disable","consumer":33})";
  const std::string Release = R"(,{"op":"devm_regulator_put","consumer":33})";
  const std::string Limit = R"(
    {"op":"regulator_get_exclusive","device":"0x1230","supply":"io","consumer":34,"enabled":1},
    {"op":"regulator_is_enabled","consumer":34,"value":1},
    {"op":"regulator_set_current_limit","consumer":34,"min_uA":1000,"max_uA":2000},
    {"op":"regulator_get_current_limit","consumer":34,"value":1500},
    {"op":"regulator_disable","consumer":34},
    {"op":"regulator_put","consumer":34},
    {"op":"regulator_disable","consumer":88,"errno":16},
    {"op":"regulator_disable","consumer":88},
    {"op":"devm_regulator_get_enable_read_voltage","device":"0x1230","supply":"adc","value":3300000})";
  for (auto File : {"supplies-O0.ko", "supplies-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Check = [&](const std::string &Rows, llvm::StringRef Count,
                     llvm::StringRef Value, bool Extra = false) {
      auto Scene = Create(File, Rows, Extra);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), Value);
      auto *State = Root.getObject("regulators");
      ASSERT_NE(State, nullptr);
      EXPECT_EQ(State->getString("consumed"), Count);
      EXPECT_EQ(State->getString("transactions"), Count);
      EXPECT_EQ(State->getString("live"), Extra ? "0x2" : "0x0");
      EXPECT_EQ(State->getString("enabled"), Extra ? "0x1" : "0x0");
    };
    Check(
        Acquire + Range + Load + Enable +
            R"(,{"op":"regulator_get_voltage","consumer":33,"value":1800000})" +
            Disable + Release,
        "0x7", "0x2A");
    Check(Get + R"("errno":517})", "0x1", "0x2B");
    Check(Acquire + Range + Load +
              R"(,{"op":"regulator_enable","consumer":33,"errno":5})" + Release,
          "0x5", "0x2C");
    Check(Limit, "0x9", "0x2A", true);
  }
  for (
      const auto &Rows : std::vector<std::string>{
          "", Get + R"("consumer":0})", Get + R"("consumer":33,"errno":5})",
          Get + R"("consumer":33,"enabled":0})", Acquire + "," + Acquire,
          Acquire + Disable, Acquire + Release + Enable,
          Acquire + Enable + Release,
          Acquire + Enable +
              R"(,{"op":"regulator_disable","consumer":33,"errno":16})" +
              Release,
          Acquire + R"(,{"op":"regulator_put","consumer":33})",
          Acquire +
              R"(,{"op":"regulator_set_voltage","consumer":33,"min_uV":8,"max_uV":7})",
          Acquire +
              R"(,{"op":"regulator_get_voltage","consumer":33,"value":3,"errno":5})",
          Acquire + R"(,{"op":"regulator_is_enabled","consumer":33,"value":2})",
          Acquire +
              R"(,{"op":"regulator_set_load","consumer":33,"load_uA":2147483648})",
          R"({"op":"devm_regulator_get_enable","device":1,"supply":"vdd","consumer":33})"}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("supplies-O2.ko", Rows);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  for (
      const auto &Rows : std::vector<std::string>{
          Acquire, Acquire + Enable,
          Acquire +
              R"(,{"op":"regulator_set_voltage","consumer":33,"min_uV":0,"max_uV":1820000})",
          R"({"op":"devm_regulator_get_optional","device":1,"supply":"vdd","errno":517})",
          R"({"op":"devm_regulator_get_optional","device":"0x1230","supply":"vcc","errno":517})"}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("supplies-O2.ko", Rows);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_TRUE(llvm::StringRef(Stop.Diagnostic).contains("regulator"))
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("regulators");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("consumed"),
              Rows.starts_with(Acquire) ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, RegulatorBulkChecksSupplyArrayAndLifetime) {
  checkRegulators();
}
TEST_P(LinuxI386Execution, RegulatorBulkChecksSupplyArrayAndLifetime) {
  checkRegulators();
}

void LinuxKernelExecution::checkRegulators() {
  auto Create = [&](const char *File, const std::string &Rows, int Plain = 0,
                    int Mutate = 0) {
    return create(
        File,
        R"(,"symbol":"guest_regulators","arguments":["0x1230",)" +
            std::to_string(Plain) + "," + std::to_string(Mutate) +
            R"(],"regulator_bulk":{"layout":"supply-consumer-load-ret","transactions":[)" +
            Rows + "]}");
  };
  const std::string Get = R"({"op":"devm_regulator_bulk_get",)";
  const std::string PlainGet = R"({"op":"regulator_bulk_get",)";
  const std::string First =
      R"("group":"aux","device":"0x1230","supplies":[{"name":"vdd","consumer":33},)";
  const std::string Both =
      First + R"({"name":"vcc","consumer":34,"init_load_uA":350}]})";
  const std::string Acquire = Get + Both;
  const std::string Enable = R"(,{"op":"regulator_bulk_enable","group":"aux"})";
  const std::string Fail =
      R"(,{"op":"regulator_bulk_enable","group":"aux","errors":[5,22]})";
  const std::string Disable =
      R"(,{"op":"regulator_bulk_disable","group":"aux"})";
  const std::string Free = R"(,{"op":"regulator_bulk_free","group":"aux"})";
  for (auto File : {"regulators-O0.ko", "regulators-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Check = [&](const std::string &Rows, llvm::StringRef Count,
                     llvm::StringRef Value, bool Plain = false) {
      auto Scene = Create(File, Rows, Plain);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), Value);
      auto *State = Root.getObject("regulator_bulk");
      ASSERT_NE(State, nullptr);
      EXPECT_EQ(State->getString("consumed"), Count);
      EXPECT_EQ(State->getString("transactions"), Count);
      EXPECT_EQ(State->getString("live"),
                Plain || Value == "0x2B" ? "0x0" : "0x1");
      EXPECT_EQ(State->getString("enabled"), "0x0");
    };
    Check(Acquire + Enable + Disable, "0x3", "0x2A");
    Check(
        Get + First +
            R"({"name":"vcc","init_load_uA":350}],"errno":517,"failed_index":1})",
        "0x1", "0x2B");
    Check(Acquire + Fail, "0x2", "0x2C");
    Check(PlainGet + Both + Fail + Free, "0x3", "0x2C", true);
    Check(PlainGet + Both + Enable +
              R"(,{"op":"regulator_bulk_disable","group":"aux","errno":16})" +
              Disable + Free,
          "0x5", "0x2D", true);
  }
  for (
      const auto &Rows : std::vector<std::string>{
          "", Acquire + "," + Acquire, Acquire + Disable, Acquire + Free,
          Acquire + Fail + Disable, PlainGet + Both + Enable + Free,
          PlainGet + Both + Free + Enable,
          PlainGet + Both + "," + Get +
              R"("group":"ext","device":3,"supplies":[{"name":"aux","consumer":34}]})",
          Acquire +
              R"(,{"op":"regulator_bulk_enable","group":"aux","errors":[5]})",
          Acquire +
              R"(,{"op":"regulator_bulk_enable","group":"aux","errors":[0,4096]})",
          Get + First + R"({"name":"vcc","consumer":33}]})",
          Get + First +
              R"({"name":"vcc","consumer":34}],"errno":517,"failed_index":1})",
          Get + First + R"({"name":"vcc"}],"errno":517,"failed_index":2})",
          Get + First +
              R"({"name":"vcc","consumer":34,"init_load_uA":2147483648}]})"}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("regulators-O2.ko", Rows);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  for (
      const auto &Rows : std::vector<std::string>{
          Acquire, Acquire + Enable, PlainGet + Both,
          Get + First + R"({"name":"vcc","consumer":34}]})",
          Get + First + R"({"name":"aux","consumer":34,"init_load_uA":350}]})",
          Get +
              R"("group":"aux","device":"0x1230","supplies":[{"name":"vdd","consumer":33}]})"}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("regulators-O2.ko", Rows, 0, 1);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_TRUE(llvm::StringRef(Stop.Diagnostic).contains("regulator"))
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("regulator_bulk");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("consumed"),
              Rows.starts_with(Acquire) ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, RuntimePMReadsInlineUpdatesAndCommitsTogether) {
  checkRuntimePM();
}
TEST_P(LinuxI386Execution, RuntimePMReadsInlineUpdatesAndCommitsTogether) {
  checkRuntimePM();
}

void LinuxKernelExecution::checkRuntimePM() {
  const std::string USB = R"(
    ,"heap":{"size":4096,"fill":0},"symbol":"guest_usb_pm",
    "arguments":["0x60000000"],"monotonic_ns":"0x123456789abcdef0",
    "runtime_pm":{"layout":{"usage_count":16,"disable_depth":20,
      "runtime_status":24,"last_status":28,"runtime_error":32,
      "usb_interface_dev":16,"device_parent":8,"last_busy":40},
    "transactions":[
      {"op":"usb_autopm_get_interface","device":"0x60000010","usage":0,"errno":5,"latch_error":false},
      {"op":"usb_autopm_get_interface","device":"0x60000010","usage":0},
      {"op":"usb_autopm_get_interface_async","device":"0x60000010","usage":1},
      {"op":"usb_autopm_put_interface_no_suspend","device":"0x60000010","usage":2,"parent":"0x60000200"},
      {"op":"usb_autopm_get_interface_no_resume","device":"0x60000010","usage":1,"parent":"0x60000200"},
      {"op":"usb_autopm_put_interface_async","device":"0x60000010","usage":2,"parent":"0x60000200"},
      {"op":"usb_autopm_put_interface","device":"0x60000010","usage":1,"parent":"0x60000200"},
      {"op":"usb_autopm_get_interface_async","device":"0x60000010","usage":0},
      {"op":"usb_autopm_put_interface_no_suspend","device":"0x60000010","usage":1,"parent":"0x60000200"}]})";
  for (auto File : {"runtime_pm-O0.ko", "runtime_pm-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(File, USB);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    EXPECT_EQ(Root.getObject("runtime_pm")->getString("consumed"), "0x9");
  }
  {
    auto WrongParent = USB;
    WrongParent.replace(WrongParent.find("0x60000200"), 10, "0x60000300");
    auto Scene = create("runtime_pm-O2.ko", WrongParent);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find("parent mismatch"), std::string::npos)
        << Stop.Diagnostic;
    auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x60000020, 4));
    EXPECT_EQ(read32le(Bytes.data()), 2u);
    for (uint64_t Address : {0x60000228, 0x60000328})
      EXPECT_EQ(llvm::cantFail(Scene->Run->readMemory(Address, 8)),
                std::vector<uint8_t>(8));
    auto Snapshot = report(*Scene);
    EXPECT_EQ(
        Snapshot.getAsObject()->getObject("runtime_pm")->getString("consumed"),
        "0x3");
  }
  for (auto [From, To] :
       {std::pair<llvm::StringRef, llvm::StringRef>{R"("device_parent":8)",
                                                    R"("device_parent":16)"},
        {R"("last_busy":40)", R"("last_busy":32)"},
        {R"("usb_interface_dev":16)", R"("usb_interface_dev":2)"},
        {R"(,"monotonic_ns":"0x123456789abcdef0")", ""},
        {R"(,"parent":"0x60000200")", ""},
        {R"("parent":"0x60000200")", R"("parent":"0x60000000")"},
        {R"("usb_autopm_get_interface_async")",
         R"("usb_autopm_get_interface_async","flags":5)"}}) {
    SCOPED_TRACE(From.str());
    auto Invalid = USB;
    auto Pos = Invalid.find(From.str());
    ASSERT_NE(Pos, std::string::npos);
    Invalid.replace(Pos, From.size(), To.str());
    auto Scene = create("runtime_pm-O2.ko", Invalid);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  const std::string Layout =
      R"({"usage_count":4,"disable_depth":8,"runtime_status":12,"last_status":16,"runtime_error":20})";
  auto Create = [&](const char *File, const std::string &Rows,
                    const std::string &L,
                    const std::string &Entry = "guest_runtime_pm",
                    const std::string &Args = R"("0x60000000")") {
    return create(File, R"(,"heap":{"size":4096,"fill":0},"symbol":")" + Entry +
                            R"(","arguments":[)" + Args +
                            R"(],"runtime_pm":{"layout":)" + L +
                            R"(,"transactions":[)" + Rows + "]}");
  };
  const std::string Script = R"(
    {"op":"__pm_runtime_set_status","device":"0x60000000","status":2},
    {"op":"pm_runtime_enable","device":"0x60000000"},
    {"op":"__pm_runtime_resume","device":"0x60000000","flags":4,"usage":0},
    {"op":"__pm_runtime_idle","device":"0x60000000","flags":4,"usage":2},
    {"op":"__pm_runtime_suspend","device":"0x60000000","flags":12,"defer":true},
    {"op":"pm_runtime_get_if_active","device":"0x60000000","ignore_usage_count":false},
    {"op":"pm_runtime_get_if_active","device":"0x60000000","ignore_usage_count":true},
    {"op":"__pm_runtime_suspend","device":"0x60000000","flags":0,"usage":0},
    {"op":"__pm_runtime_resume","device":"0x60000000","flags":4,"errno":5,"latch_error":true},
    {"op":"__pm_runtime_set_status","device":"0x60000000","status":0,"usage":0},
    {"op":"__pm_runtime_disable","device":"0x60000000","check_resume":true})";
  for (auto File : {"runtime_pm-O0.ko", "runtime_pm-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = Create(File, Script, Layout);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto *State = Root.getObject("runtime_pm");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("consumed"), "0xB");
    EXPECT_EQ(State->getString("transactions"), "0xB");
    auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x60000000, 24));
    EXPECT_EQ(read32le(Bytes.data()), 1234u);
    EXPECT_EQ(read32le(Bytes.data() + 4), 0u);
    EXPECT_EQ(read32le(Bytes.data() + 8), 0xa5a50001u);
    EXPECT_EQ(read32le(Bytes.data() + 12), 0u);
    EXPECT_EQ(read32le(Bytes.data() + 16), 0u);
    EXPECT_EQ(read32le(Bytes.data() + 20), 0u);
  }
  const std::string Extended =
      R"({"usage_count":4,"disable_depth":8,"runtime_status":12,"last_status":16,"runtime_error":20,"autosuspend_delay":24})";
  const std::string Policy = R"(
    {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":-1},
    {"op":"__pm_runtime_use_autosuspend","device":"0x60000000","use":true},
    {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":-7,"usage":1},
    {"op":"pm_runtime_forbid","device":"0x60000000","usage":1},
    {"op":"pm_runtime_forbid","device":"0x60000000","usage":2},
    {"op":"pm_runtime_allow","device":"0x60000000","usage":2},
    {"op":"pm_runtime_allow","device":"0x60000000","usage":1},
    {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":25,"defer":true},
    {"op":"__pm_runtime_use_autosuspend","device":"0x60000000","use":false},
    {"op":"pm_runtime_forbid","device":"0x60000000","usage":0},
    {"op":"pm_runtime_allow","device":"0x60000000","usage":1})";
  for (auto File : {"runtime_pm-O0.ko", "runtime_pm-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = Create(File, Policy, Extended, "guest_autosuspend");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto *State = Root.getObject("runtime_pm");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("consumed"), "0xB");
    auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x60000000, 28));
    EXPECT_EQ(read32le(Bytes.data() + 8), 0xa5a50080u);
    EXPECT_EQ(read32le(Bytes.data() + 24), 25u);
  }
  for (
      const auto *Row :
      {R"({"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":-1})",
       R"({"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":24,"defer":true})",
       R"({"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":24,"usage":1})"}) {
    auto Scene = Create("runtime_pm-O2.ko", Row, Extended,
                        "guest_autosuspend_step", R"("0x60000000",0,24)");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x60000000, 28));
    EXPECT_EQ(Bytes, std::vector<uint8_t>(28));
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("runtime_pm");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("consumed"), "0x0");
  }
  for (
      const auto *Row :
      {R"({"op":"pm_runtime_set_autosuspend_delay","device":4,"delay":2147483648})",
       R"({"op":"pm_runtime_set_autosuspend_delay","device":4,"delay":-2147483649})",
       R"({"op":"__pm_runtime_use_autosuspend","device":4,"use":1})",
       R"({"op":"pm_runtime_forbid","device":4,"defer":true})"}) {
    auto Scene = Create("runtime_pm-O2.ko", Row, Extended);
    ASSERT_FALSE(bool(Scene)) << Row;
    llvm::consumeError(Scene.takeError());
  }
  const std::string Prefix =
      R"({"op":"__pm_runtime_resume","device":"0x60000000",)";
  struct ResumeCase {
    const char *Tail;
    bool Mismatch;
    bool Resumed;
  };
  for (const auto &[Tail, Mismatch, Resumed] :
       {ResumeCase{R"("flags":4,"errno":5,"latch_error":false})", false, false},
        ResumeCase{R"("flags":4})", false, true},
        ResumeCase{R"("flags":0})", true, false},
        ResumeCase{R"("flags":4,"usage":3})", true, false}}) {
    SCOPED_TRACE(Tail);
    auto Scene = Create("runtime_pm-O2.ko", Prefix + Tail, Layout,
                        "guest_pm_resume", R"("0x60000000",2,1,0)");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    if (Mismatch)
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    else
      EXPECT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x60000000, 24));
    EXPECT_EQ(read32le(Bytes.data() + 4), Resumed ? 2u : 1u);
    EXPECT_EQ(read32le(Bytes.data() + 12), Resumed ? 0u : 2u);
    EXPECT_EQ(read32le(Bytes.data() + 20), 0u);
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("runtime_pm");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("consumed"), Mismatch ? "0x0" : "0x1");
  }
  for (
      const auto &Row : std::vector<std::string>{
          Prefix + R"("flags":4,"errno":5})", Prefix + R"("flags":12})",
          Prefix + R"("flags":1,"errno":5,"latch_error":true})",
          Prefix + R"("flags":4,"defer":true})",
          R"({"op":"__pm_runtime_suspend","device":0,"flags":0})",
          R"({"op":"pm_runtime_allow","device":4})",
          R"({"op":"pm_runtime_get_if_active","device":4})",
          R"({"op":"pm_runtime_get_if_active","device":4,"ignore_usage_count":false},
              {"op":"pm_runtime_get_if_in_use","device":4})",
          R"({"op":"pm_runtime_get_if_in_use","device":4},
              {"op":"pm_runtime_get_if_active","device":4,"ignore_usage_count":true})",
          R"({"op":"__pm_runtime_set_status","device":4,"status":3})"}) {
    auto Scene = Create("runtime_pm-O2.ko", Row, Layout);
    ASSERT_FALSE(bool(Scene)) << Row;
    llvm::consumeError(Scene.takeError());
  }
  for (
      const auto *L :
      {R"({})",
       R"({"usage_count":4,"disable_depth":4,"runtime_status":12,"runtime_error":16})",
       R"({"usage_count":4,"disable_depth":9,"runtime_status":12,"runtime_error":16})"}) {
    auto Scene = Create("runtime_pm-O2.ko", Script, L);
    ASSERT_FALSE(bool(Scene)) << L;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, ResetControlsCheckSharedCountsAndGetterABIs) {
  checkResets();
}
TEST_P(LinuxI386Execution, ResetControlsCheckSharedCountsAndGetterABIs) {
  checkResets();
}

void LinuxKernelExecution::checkResets() {
  auto Create = [&](const char *File, const std::string &Rows,
                    const std::string &Symbol = "guest_resets",
                    const std::string &ABI = "booleans",
                    const std::string &Initial = "[]") {
    return create(
        File, R"(,"symbol":")" + Symbol +
                  R"(","arguments":["0x1230"],"reset_controls":{"get_abi":")" +
                  ABI + R"(","initial":)" + Initial + R"(,"transactions":[)" +
                  Rows + "]}");
  };
  const std::string Get =
      R"({"op":"__devm_reset_control_get","device":"0x1230","connection":"bus","flags":3,)";
  const std::string Shared = Get + R"("reset":33})";
  const std::string Start = Shared + R"(,
    {"op":"reset_control_deassert","reset":33},
    {"op":"reset_control_deassert","reset":33},
    {"op":"reset_control_status","reset":33,"status":0},
    {"op":"reset_control_assert","reset":33},
    {"op":"reset_control_assert","reset":33},)";
  const std::string Reset = R"({"op":"reset_control_reset","reset":33})";
  const std::string Rearm = R"({"op":"reset_control_rearm","reset":33})";
  const std::string Put = R"({"op":"reset_control_put","reset":33})";
  const std::string Exclusive =
      R"({"op":"__reset_control_get","device":"0x1230","index":7,"flags":2,"reset":33},)";
  for (auto File : {"resets-O0.ko", "resets-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Check = [&](const std::string &Rows, llvm::StringRef Count,
                     llvm::StringRef Value, bool Managed, bool Live) {
      auto Scene = Managed
                       ? Create(File, Rows)
                       : Create(File, Rows, "guest_reset_exclusive", "flags");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), Value);
      auto *State = Root.getObject("reset_controls");
      ASSERT_NE(State, nullptr);
      EXPECT_EQ(State->getString("consumed"), Count);
      EXPECT_EQ(State->getString("transactions"), Count);
      EXPECT_EQ(State->getString("live"), Live ? "0x1" : "0x0");
      EXPECT_EQ(State->getString("acquired"), "0x0");
      EXPECT_EQ(State->getString("deassert_count"), "0x0");
      EXPECT_EQ(State->getString("triggered_count"), "0x0");
    };
    Check(Start + Reset + "," + Reset + "," + Rearm + "," + Rearm, "0xA",
          "0x2A", true, true);
    Check(Get + R"("errno":517})", "0x1", "0x2B", true, false);
    Check(Get + R"("reset":0},{"op":"reset_control_reset","reset":0})", "0x2",
          "0x2C", true, false);
    Check(Start + R"({"op":"reset_control_reset","reset":33,"errno":5})", "0x7",
          "0x2D", true, true);
    Check(Exclusive + R"({"op":"reset_control_acquire","reset":33},
       {"op":"reset_control_deassert","reset":33},
       {"op":"reset_control_assert","reset":33},
       {"op":"reset_control_release","reset":33},
       {"op":"reset_control_reset","reset":33,"errno":1},)" +
              Put,
          "0x7", "0x2A", false, false);
    Check(Exclusive +
              R"({"op":"reset_control_acquire","reset":33,"errno":16},)" + Put,
          "0x3", "0x2E", false, false);
    auto Scene =
        Create(File, R"({"op":"reset_control_reset","reset":"0x1230"})",
               "guest_reset_pulse", "flags",
               R"([{"reset":"0x1230","flags":1,"triggered_count":2}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("reset_controls");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("triggered_count"), "0x3");
    auto Cleanup =
        create(File, R"(,"symbol":"guest_reset_unwind","arguments":["0x1230"],
      "gpio":[{"op":"gpiod_get_optional","device":"0x1230","connection":"reset","flags":3,"errno":2},
              {"op":"gpiod_put","descriptor":0}],
      "reset_controls":{"get_abi":"flags","transactions":[
        {"op":"__reset_control_get","device":"0x1230","connection":"phy","flags":6,"errno":517}]})");
    ASSERT_TRUE(bool(Cleanup)) << llvm::toString(Cleanup.takeError());
    auto End = llvm::cantFail(Cleanup->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Unwind = report(*Cleanup);
    EXPECT_EQ(Unwind.getAsObject()->getString("return_value"), "0x2A");
    auto *GPIO = Unwind.getAsObject()->getObject("gpio");
    ASSERT_NE(GPIO, nullptr);
    EXPECT_EQ(GPIO->getString("consumed"), "0x2");
    EXPECT_EQ(GPIO->getString("live"), "0x0");
  }
  for (
      const auto &Rows : std::vector<std::string>{
          "", Shared + "," + Shared, Put, Shared + "," + Put,
          Shared + "," + Rearm,
          Shared + R"(,{"op":"reset_control_assert","reset":33})",
          Shared + R"(,{"op":"reset_control_deassert","reset":33},)" + Reset,
          Shared + "," + Reset +
              R"(,{"op":"reset_control_reset","reset":33,"errno":5})",
          R"({"op":"__reset_control_get","device":1,"flags":4,"reset":0})",
          R"({"op":"__devm_reset_control_get","device":1,"flags":13,"reset":1})",
          Get + R"("reset":33,"errno":517})", Exclusive + Reset}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("resets-O2.ko", Rows);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  for (
      const auto &Rows : std::vector<std::string>{
          Shared, Shared + "," + Reset,
          R"({"op":"__devm_reset_control_get","device":"0x1230","connection":"bus","flags":6,"errno":517})",
          R"({"op":"__devm_reset_control_get","device":"0x1230","connection":"bus","flags":3,"index":1,"errno":517})",
          R"({"op":"__devm_reset_control_get","device":"0x1230","connection":"aux","flags":3,"errno":517})"}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("resets-O2.ko", Rows);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_TRUE(llvm::StringRef(Stop.Diagnostic).contains("reset"))
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("reset_controls");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("consumed"),
              Rows.starts_with(Shared) ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, ClockTransactionsCheckReferencesAndABI) {
  checkClocks();
}
TEST_P(LinuxI386Execution, ClockTransactionsCheckReferencesAndABI) {
  checkClocks();
}

void LinuxKernelExecution::checkClocks() {
  auto Create = [&](const char *File, const std::string &Rows,
                    const std::string &Initial = "[]",
                    const std::string &Symbol = "guest_clocks") {
    return create(
        File,
        R"(,"symbol":")" + Symbol +
            R"(","arguments":["0x1230","0x7000",24000000],"clocks":{"initial":)" +
            Initial + R"(,"transactions":[)" + Rows + "]}");
  };
  const std::string Get =
      R"({"op":"devm_clk_get_optional","device":"0x1230","connection":"bus",)";
  const std::string Acquire = Get + R"("clock":33})";
  const std::string Put =
      R"({"op":"devm_clk_put","device":"0x1230","clock":33})";
  const std::string Prepare = R"({"op":"clk_prepare","clock":33})";
  const std::string Start = Acquire + R"(,
    {"op":"clk_round_rate","clock":33,"rate":24000001,"result":24000000},
    {"op":"clk_set_rate","clock":33,"rate":24000000},
    {"op":"clk_get_rate","clock":33,"rate":24000000},)" +
                            Prepare;
  const std::string End = R"(,{"op":"clk_unprepare","clock":33},)" + Put;
  const std::string Pair = R"(
    {"op":"devm_clk_get_optional_enabled_with_rate","device":"0x1230",
     "connection":"ref","rate":24000000,"core":7,"clock":33},
    {"op":"clk_get","device":"0x1230","clock":34},
    {"op":"clk_is_match","clock":33,"other":"0x7000"},
    {"op":"clk_is_match","clock":33,"other":34},
    {"op":"clk_put","clock":34},)" +
                           Put;
  for (auto File : {"clocks-O0.ko", "clocks-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Check = [&](const std::string &Rows, llvm::StringRef Count,
                     llvm::StringRef Value, bool Borrowed = false) {
      auto Scene =
          Borrowed
              ? Create(
                    File, Rows,
                    R"([{"clock":"0x7000","core":7,"prepared":2,"enabled":1}])",
                    "guest_clock_pair")
              : Create(File, Rows);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), Value);
      auto *State = Root.getObject("clocks");
      ASSERT_NE(State, nullptr);
      EXPECT_EQ(State->getString("consumed"), Count);
      EXPECT_EQ(State->getString("transactions"), Count);
      EXPECT_EQ(State->getString("live"), Borrowed ? "0x1" : "0x0");
      EXPECT_EQ(State->getString("prepared"), Borrowed ? "0x2" : "0x0");
      EXPECT_EQ(State->getString("enabled"), Borrowed ? "0x1" : "0x0");
    };
    Check(
        Start +
            R"(,{"op":"clk_enable","clock":33},{"op":"clk_disable","clock":33})" +
            End,
        "0x9", "0x2A");
    Check(Get + R"("errno":517})", "0x1", "0x2B");
    Check(Get + R"("clock":0},{"op":"clk_get_rate","clock":0,"rate":0})", "0x2",
          "0x2C");
    Check(
        Acquire +
            R"(,{"op":"clk_round_rate","clock":33,"rate":24000001,"errno":22},)" +
            Put,
        "0x3", "0x2D");
    Check(Start + R"(,{"op":"clk_enable","clock":33,"errno":5})" + End, "0x8",
          "0x2E");
    Check(Pair, "0x6", "0x2A", true);
  }
  for (
      const auto &Rows : std::vector<std::string>{
          "", Acquire + "," + Acquire, Put, Acquire + "," + Put + "," + Prepare,
          Acquire + R"(,{"op":"clk_put","clock":33})",
          Acquire + R"(,{"op":"devm_clk_put","clock":33,"device":1})",
          Get + R"("errno":517,"clock":33})", Get + R"("errno":4096})",
          Get + R"("errno":2})", Get + R"("clock":"0xffffffffffffffff"})",
          R"({"op":"clk_get","device":0,"clock":0})",
          R"({"op":"clk_get_rate","clock":0,"rate":1})",
          Acquire + R"(,{"op":"clk_enable","clock":33})",
          Acquire + R"(,{"op":"clk_disable","clock":33})",
          Acquire + R"(,{"op":"clk_unprepare","clock":33})",
          Acquire + R"(,{"op":"clk_is_match","clock":33,"other":34})",
          Acquire +
              R"(,{"op":"clk_round_rate","clock":33,"rate":9,"errno":1,"result":7})",
          Start + "," + Put,
          Start + R"(,{"op":"clk_enable","clock":33})" + End}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("clocks-O2.ko", Rows);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  for (
      const auto &Rows : std::vector<std::string>{
          Acquire, Acquire + "," + Put,
          Acquire +
              R"(,{"op":"clk_round_rate","clock":33,"rate":99,"result":0})",
          R"({"op":"devm_clk_get_optional","device":1,"connection":"bus","errno":517})",
          R"({"op":"devm_clk_get_optional","device":"0x1230","connection":"aux","errno":517})",
          R"({"op":"devm_clk_get_optional","device":"0x1230","errno":517})"}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("clocks-O2.ko", Rows);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_TRUE(llvm::StringRef(Stop.Diagnostic).contains("clock"))
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("clocks");
    ASSERT_NE(State, nullptr);
    EXPECT_EQ(State->getString("consumed"),
              Rows.starts_with(Acquire) ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, CarrierUpdatesOnlyBeforeRegistration) {
  checkCarrier();
}
TEST_P(LinuxI386Execution, CarrierUpdatesOnlyBeforeRegistration) {
  checkCarrier();
}

void LinuxKernelExecution::checkCarrier() {
  auto Fields = [](unsigned Bad, const std::string &Policy) {
    return R"(,"symbol":"guest_carrier","heap":{"size":4096,"fill":165},"arguments":["0x60000100",)" +
           std::to_string(Bad) + R"(],"netif_carrier":)" + Policy;
  };
  const std::string Policy =
      R"({"devices":["0x60000100"],"layout":{"state":16,"reg_state":32}})";
  for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
    for (unsigned Bad : {0u, 1u, 2u, 3u}) {
      SCOPED_TRACE(Bad);
      auto Scene = create(File, Fields(Bad, Policy));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      if (Bad) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Bad == 2 ? "NETREG_UNINITIALIZED"
                                                : "undeclared"),
                  std::string::npos)
            << Stop.Diagnostic;
      } else {
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
      }
      auto *State = Snapshot.getAsObject()->getObject("netif_carrier");
      ASSERT_TRUE(State);
      EXPECT_EQ(State->getString("up"), "0x1");
      EXPECT_EQ(State->getString("down"), "0x1");
      EXPECT_EQ(State->getString("unchanged"), "0x2");
      EXPECT_EQ(State->getString("events"), "0x1");
      auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x6000010f, 19));
      EXPECT_EQ(Bytes.front(), 0xa5);
      EXPECT_EQ(Bytes[1], 1);
      EXPECT_EQ(Bytes[17], Bad == 2);
      EXPECT_EQ(Bytes.back(), 0xa5);
    }
  }
  for (auto Bad : {R"({"devices":[],"layout":{"state":16,"reg_state":32}})",
                   R"({"devices":[8,8],"layout":{"state":8,"reg_state":4}})",
                   R"({"devices":[8],"layout":{"state":8,"reg_state":10}})",
                   R"({"devices":[8],"layout":{"state":7,"reg_state":32}})",
                   R"({"devices":[0],"layout":{"state":16,"reg_state":32}})"}) {
    auto Scene = create("pci_config-O2.ko", Fields(0, Bad));
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DeviceRefsRespectFinalReleaseAndSaturation) {
  checkDeviceRefs();
}
TEST_P(LinuxI386Execution, DeviceRefsRespectFinalReleaseAndSaturation) {
  checkDeviceRefs();
}

void LinuxKernelExecution::checkDeviceRefs() {
  auto Fields = [](unsigned Bad, const std::string &Policy) {
    return R"(,"symbol":"guest_device_refs","heap":{"size":4096,"fill":165},"arguments":["0x60000100",)" +
           std::to_string(Bad) + R"(],"device_refs":)" + Policy;
  };
  const std::string Policy = R"({"devices":["0x60000100"],"refcount":16})";
  const uint32_t Values[] = {3, 3, 1, 0, 0x7fffffff, 0xc0000000};
  for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
    for (unsigned Bad = 0; Bad < 6; ++Bad) {
      SCOPED_TRACE(Bad);
      auto Scene = create(File, Fields(Bad, Policy));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      if (Bad) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Bad == 1   ? "undeclared"
                                       : Bad == 2 ? "final device"
                                                  : "unsaturated"),
                  std::string::npos)
            << Stop.Diagnostic;
      } else {
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
      }
      auto *State = Snapshot.getAsObject()->getObject("device_refs");
      ASSERT_TRUE(State);
      EXPECT_EQ(State->getString("gets"), "0x2");
      EXPECT_EQ(State->getString("puts"), "0x2");
      EXPECT_EQ(State->getString("null_calls"), "0x2");
      auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x6000010f, 6));
      EXPECT_EQ(Bytes.front(), 0xa5);
      EXPECT_EQ(Bytes.back(), 0xa5);
      EXPECT_EQ(llvm::support::endian::read32le(Bytes.data() + 1), Values[Bad]);
    }
  }
  for (auto Bad :
       {R"({"devices":[],"refcount":16})", R"({"devices":[8,8],"refcount":0})",
        R"({"devices":[8],"refcount":5})", R"({"devices":[0],"refcount":0})"}) {
    auto Scene = create("pci_config-O2.ko", Fields(0, Bad));
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DMAAllocationsRequireMatchingFreeAndBusAddress) {
  checkDMABuffers();
}
TEST_P(LinuxI386Execution, DMAAllocationsRequireMatchingFreeAndBusAddress) {
  checkDMABuffers();
}

void LinuxKernelExecution::checkDMABuffers() {
  auto Fields = [](unsigned Bits, unsigned Bad, const std::string &Handle) {
    return R"(,"symbol":"guest_dma_buffers","heap":{"size":131072,"fill":165},"kernel_page_size":4096,"arguments":["0x20010000",)" +
           std::to_string(Bits) + "," + std::to_string(Bad) +
           R"(],"dma_buffers":{"address_bits":)" + std::to_string(Bits) +
           R"(,"allocations":[{"device":"0x20010000","size":71,"gfp":"0xcc0","handle":)" +
           Handle +
           R"(},{"device":"0x20010000","size":39,"gfp":"0xcc0","handle":null},{"device":"0x20010000","size":4097,"gfp":"0xcc0","handle":)" +
           Handle + "}]}";
  };
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
    for (unsigned Bits : {32u, 64u}) {
      auto Scene = create(
          File, Fields(Bits, 0, Bits == 32 ? "0" : R"("0x123400000000")"));
      if (!I386 && Bits == 32) {
        ASSERT_FALSE(bool(Scene));
        llvm::consumeError(Scene.takeError());
        continue;
      }
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      auto *State = Root.getObject("dma_buffers");
      ASSERT_TRUE(State);
      EXPECT_EQ(State->getString("consumed"), "0x3");
      EXPECT_EQ(State->getString("failed"), "0x1");
      EXPECT_EQ(State->getString("freed"), "0x2");
      EXPECT_EQ(State->getString("live"), "0x0");
    }
  }
  for (unsigned Bad = 1; Bad <= 10; ++Bad) {
    SCOPED_TRACE(Bad);
    auto Scene = create("pci_config-O2.ko", Fields(64, Bad, "0"));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Bad == 3 ? "original device" : "DMA"),
              std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("dma_buffers");
    ASSERT_TRUE(State);
    EXPECT_EQ(State->getString("consumed"), Bad <= 2 ? "0x0" : "0x2");
    EXPECT_EQ(State->getString("live"), Bad <= 2 || Bad == 10 ? "0x0" : "0x1");
  }
  for (auto Handle : {"1", "4096", "-1", "true"}) {
    auto Scene = create("pci_config-O2.ko", Fields(64, 0, Handle));
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DMAMasksWriteOnlyTheSelectedGuestField) {
  checkDMAMasks();
}
TEST_P(LinuxI386Execution, DMAMasksWriteOnlyTheSelectedGuestField) {
  checkDMAMasks();
}

void LinuxKernelExecution::checkDMAMasks() {
  auto Fields = [](unsigned Bits, unsigned Bad, const std::string &Rows,
                   const std::string &Sync = "") {
    return R"(,"symbol":"guest_dma_masks","heap":{"size":4096,"fill":165},"arguments":["0x60000100",)" +
           std::to_string(Bits) + "," + std::to_string(Bad) +
           R"(],"dma_masks":{"layout":{"dma_mask":8,"coherent_dma_mask":16,"address_bits":)" +
           std::to_string(Bits) + Sync + R"(},"transactions":[)" + Rows + "]}";
  };
  const std::string Rows = R"(
    {"op":"dma_set_mask","device":"0x60000100","mask":"0xffffffffffffffff","supported":true},
    {"op":"dma_set_coherent_mask","device":"0x60000100","mask":"0x1ffffffff","supported":true},
    {"op":"dma_set_mask","device":"0x60000100","mask":"0x7fffffff","supported":false},
    {"op":"dma_set_coherent_mask","device":"0x60000100","mask":"0x7fffffff","supported":false},
    {"op":"dma_set_mask","device":"0x60000100","mask":65535,"supported":true},
    {"op":"dma_set_mask","device":"0x60000100","mask":"0x10000ffff","supported":true})";
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
    for (unsigned Bits : {32u, 64u}) {
      auto Scene = create(File, Fields(Bits, 0, Rows));
      if (!I386 && Bits == 32) {
        ASSERT_FALSE(bool(Scene));
        llvm::consumeError(Scene.takeError());
        continue;
      }
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      auto *State = Root.getObject("dma_masks");
      ASSERT_TRUE(State);
      EXPECT_EQ(State->getString("consumed"), "0x6");
      EXPECT_EQ(State->getString("errors"), "0x3");
    }
  }
  auto Flags = [&](const std::string &Sync, uint8_t Expected) {
    auto Scene = create("pci_config-O2.ko", Fields(64, 0, Rows, Sync));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
    auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x60000130, 2));
    EXPECT_EQ(Bytes[0], Expected);
    EXPECT_EQ(Bytes[1], 0xa5);
  };
  Flags(R"(,"dma_skip_sync_bit":385)", 0xa7);
  Flags(R"(,"dma_skip_sync_bit":385,"dma_coherent_bit":384)", 0xa7);
  Flags(R"(,"dma_skip_sync_bit":386,"dma_coherent_bit":393)", 0xa1);
  auto Reject = [&](unsigned Bad, const std::string &Input, const char *Reason,
                    const std::string &Sync = "") {
    auto Scene = create("pci_config-O2.ko", Fields(64, Bad, Input, Sync));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Reason), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(
        Snapshot.getAsObject()->getObject("dma_masks")->getString("consumed"),
        "0x0");
    auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x60000110, 24));
    for (auto Offset : {0, 16})
      EXPECT_EQ(llvm::support::endian::read64le(Bytes.data() + Offset),
                0xa5f80716bac3d294ULL);
  };
  Reject(3, Rows, "DMA mask destination");
  Reject(0, Rows, "direct DMA", R"(,"dma_skip_sync_bit":385,"dma_ops":40)");
  Reject(0, Rows, "overlaps sync flag", R"(,"dma_skip_sync_bit":256)");
  for (const char *Sync :
       {R"(,"dma_skip_sync_bit":64)", R"(,"dma_coherent_bit":384)",
        R"(,"dma_skip_sync_bit":384,"dma_coherent_bit":384)",
        R"(,"dma_skip_sync_bit":385,"dma_ops":48)"}) {
    auto Wrong = create("pci_config-O2.ko", Fields(64, 0, Rows, Sync));
    ASSERT_FALSE(bool(Wrong));
    llvm::consumeError(Wrong.takeError());
  }
  Reject(
      0,
      R"({"op":"dma_set_mask","device":"0x60000100","mask":"0xffffffff","supported":true})",
      "mismatch");
  for (const auto *Bad :
       {R"({"op":"dma_set_mask","device":8,"mask":0})",
        R"({"op":"dma_set_mask","device":8,"mask":0,"supported":0})",
        R"({"op":"dma_set_mask","device":3,"mask":0,"supported":false})",
        R"({"op":"dma_map_single","device":8,"mask":0,"supported":true})"}) {
    auto Scene = create("pci_config-O2.ko", Fields(64, 0, Bad));
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, PCIRegionClaimsAreAtomicAcrossBARs) {
  checkPCIRegions();
}
TEST_P(LinuxI386Execution, PCIRegionClaimsAreAtomicAcrossBARs) {
  checkPCIRegions();
}

void LinuxKernelExecution::checkPCIRegions() {
  auto Fields = [](unsigned Mode) {
    return R"(,"symbol":"guest_pci_regions","arguments":[7,8,)" +
           std::to_string(Mode) + R"(],"pci_regions":)";
  };
  const std::string Rows =
      R"([{"device":7,"memory":37,"io":2,"busy":32},{"device":8,"memory":5}])";
  for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
    auto Scene = create(File, Fields(0) + Rows);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto *State = Root.getObject("pci_regions");
    ASSERT_TRUE(State);
    EXPECT_EQ(State->getString("requests"), "0x9");
    EXPECT_EQ(State->getString("releases"), "0x5");
    EXPECT_EQ(State->getString("conflicts"), "0x3");
    auto *Devices = State->getArray("devices");
    ASSERT_TRUE(Devices);
    ASSERT_EQ(Devices->size(), 2u);
    EXPECT_EQ((*Devices)[0].getAsObject()->getString("owned"), "0x7");
    EXPECT_EQ((*Devices)[0].getAsObject()->getString("exclusive"), "0x5");
    EXPECT_EQ((*Devices)[1].getAsObject()->getString("owned"), "0x0");
    EXPECT_EQ((*Devices)[1].getAsObject()->getString("exclusive"), "0x0");
  }
  const char *Errors[] = {"live reservation", "standard PCI BAR",
                          "resource flags", "undeclared PCI"};
  for (unsigned Mode = 1; Mode <= 4; ++Mode) {
    auto Wrong = create("pci_config-O2.ko", Fields(Mode) + Rows);
    ASSERT_TRUE(bool(Wrong)) << llvm::toString(Wrong.takeError());
    auto Stop = llvm::cantFail(Wrong->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Errors[Mode - 1]), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Wrong);
    auto *State = Snapshot.getAsObject()->getObject("pci_regions");
    ASSERT_TRUE(State);
    EXPECT_EQ(State->getString("releases"), "0x0");
    EXPECT_EQ(
        (*State->getArray("devices"))[0].getAsObject()->getString("owned"),
        Mode == 1 ? "0x1" : "0x0");
  }
  for (auto Bad :
       {R"([])", R"([{"device":7}])", R"([{"device":7,"memory":1,"io":1}])",
        R"([{"device":7,"memory":1,"busy":2}])", R"([{"device":7,"io":64}])",
        R"([{"device":7,"io":1},{"device":7,"io":0}])"}) {
    auto Scene = create("pci_config-O2.ko", Fields(0) + Bad);
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, PCIEnableReferencesShareGuestState) {
  checkPCIEnable();
}
TEST_P(LinuxI386Execution, PCIEnableReferencesShareGuestState) {
  checkPCIEnable();
}

void LinuxKernelExecution::checkPCIEnable() {
  auto Fields = [](unsigned Mode, const std::string &Rows, unsigned Bit = 77) {
    return R"(,"symbol":"guest_pci_enable","heap":{"size":4096,"fill":0},"arguments":["0x60000100",)" +
           std::to_string(Mode) +
           R"(],"pci_device":{"layout":{"enable_cnt":4,"is_busmaster_bit":)" +
           std::to_string(Bit) + R"(},"transactions":[)" + Rows + "]}";
  };
  const std::string Rows = R"(
    {"op":"pci_enable_device_mem","device":"0x60000100","count":0,"errno":16},
    {"op":"pci_enable_device","device":"0x60000100","count":0},
    {"op":"pci_set_master","device":"0x60000100","count":1},
    {"op":"pci_enable_device_mem","device":"0x60000100","count":1},
    {"op":"pci_disable_device","device":"0x60000100","count":2},
    {"op":"pci_clear_master","device":"0x60000100","count":1},
    {"op":"pci_set_master","device":"0x60000100","count":1},
    {"op":"pci_disable_device","device":"0x60000100","count":1})";
  for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
    auto Scene = create(File, Fields(0, Rows));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    const auto *State = Root.getObject("pci_device");
    ASSERT_TRUE(State);
    EXPECT_EQ(State->getString("consumed"), "0x8");
    EXPECT_EQ(State->getString("errors"), "0x1");
  }
  auto Reject = [&](unsigned Mode, const char *Row, const char *Message) {
    auto Scene = create("pci_config-O2.ko", Fields(Mode, Row));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Message), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(
        Snapshot.getAsObject()->getObject("pci_device")->getString("consumed"),
        "0x0");
    auto Bytes = llvm::cantFail(Scene->Run->readMemory(0x60000104, 8));
    EXPECT_EQ(llvm::support::endian::read32le(Bytes.data()), Mode == 2
                                                                 ? 0x7fffffffu
                                                             : Mode == 3 ? 1u
                                                                         : 0u);
    EXPECT_EQ(llvm::support::endian::read32le(Bytes.data() + 4), 0xa5c35aa5u);
  };
  Reject(1, R"({"op":"pci_disable_device","device":"0x60000100"})",
         "unbalanced");
  Reject(2, R"({"op":"pci_enable_device","device":"0x60000100"})", "overflow");
  Reject(3, R"({"op":"pci_enable_device_mem","device":"0x60000100","errno":5})",
         "repeated");
  Reject(0, R"({"op":"pci_enable_device_mem","device":"0x60000100","count":1})",
         "count");
  Reject(0, R"({"op":"pci_enable_device_mem","device":"0x60000200"})",
         "target");
  for (unsigned Bit : {32u, 63u, 524288u}) {
    auto Bad = create("pci_config-O2.ko", Fields(0, Rows, Bit));
    ASSERT_FALSE(bool(Bad)) << Bit;
    llvm::consumeError(Bad.takeError());
  }
  for (auto Row :
       {R"({"op":"pci_enable_device","device":1})",
        R"({"op":"pci_disable_device","device":4,"errno":22})",
        R"({"op":"pci_enable_device","device":4,"count":2,"errno":22})",
        R"({"op":"pci_set_master","device":4,"count":"0x80000000"})"}) {
    auto Bad = create("pci_config-O2.ko", Fields(0, Row));
    ASSERT_FALSE(bool(Bad)) << Row;
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, PCICapabilitiesCheckListPositions) {
  checkPCICapabilities();
}
TEST_P(LinuxI386Execution, PCICapabilitiesCheckListPositions) {
  checkPCICapabilities();
}

void LinuxKernelExecution::checkPCICapabilities() {
  const std::string Fields =
      R"(,"symbol":"guest_pci_lookup","arguments":[7,8],"pci_config":[)";
  const std::string Rows = R"(
    {"op":"pci_find_capability","device":7,"cap":9,"value":64},
    {"op":"pci_read_config_byte","device":7,"offset":67,"value":8,"status":0},
    {"op":"pci_find_next_capability","device":7,"start":64,"cap":9,"value":252},
    {"op":"pci_find_next_capability","device":7,"start":252,"cap":9,"value":0},
    {"op":"pci_bus_find_capability","bus":8,"devfn":0,"cap":255,"value":128},
    {"op":"pci_find_ext_capability","device":7,"cap":65535,"value":256},
    {"op":"pci_find_next_ext_capability","device":7,"start":256,"cap":65535,"value":4092},
    {"op":"pci_find_next_ext_capability","device":7,"start":0,"cap":1,"value":0}])";
  for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
    auto Scene = create(File, Fields + Rows);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    const auto *State = Root.getObject("pci_config");
    ASSERT_TRUE(State);
    EXPECT_EQ(State->getString("lookups"), "0x7");
    EXPECT_EQ(State->getString("reads"), "0x1");
    EXPECT_EQ(State->getString("writes"), "0x0");
    EXPECT_EQ(State->getString("errors"), "0x0");
  }
  auto Mismatch = Rows;
  Mismatch.replace(Mismatch.find("\"start\":64"), 10, "\"start\":68");
  auto Wrong = create("pci_config-O2.ko", Fields + Mismatch);
  ASSERT_TRUE(bool(Wrong)) << llvm::toString(Wrong.takeError());
  auto Stop = llvm::cantFail(Wrong->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("start mismatch"), std::string::npos)
      << Stop.Diagnostic;
  auto Snapshot = report(*Wrong);
  EXPECT_EQ(
      Snapshot.getAsObject()->getObject("pci_config")->getString("consumed"),
      "0x2");
  for (
      auto Row :
      {R"({"op":"pci_find_capability","device":7,"cap":256,"value":0})",
       R"({"op":"pci_find_capability","device":7,"cap":9,"value":65})",
       R"({"op":"pci_find_capability","device":7,"cap":9,"value":256})",
       R"({"op":"pci_find_next_capability","device":7,"cap":9,"value":64,"start":64})",
       R"({"op":"pci_find_ext_capability","device":7,"cap":9,"value":252})",
       R"({"op":"pci_find_next_ext_capability","device":7,"cap":9,"value":0})"}) {
    auto Bad = create("pci_config-O2.ko", Fields + Row + "]");
    ASSERT_FALSE(bool(Bad)) << Row;
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, PCIWholeBARsReleaseWithIOUnmap) {
  checkPCIWholeBAR();
}
TEST_P(LinuxI386Execution, PCIWholeBARsReleaseWithIOUnmap) {
  checkPCIWholeBAR();
}

void LinuxKernelExecution::checkPCIWholeBAR() {
  auto Fields = [](unsigned Mode, unsigned Page) {
    return R"(,"symbol":"guest_pci_whole","arguments":[7,)" +
           std::to_string(Mode) + R"(],"kernel_page_size":)" +
           std::to_string(Page) +
           R"(,"io_mappings":{"address_bits":64,"requests":[)";
  };
  auto Rows = [](unsigned Page) {
    std::string Bytes(2 * Page, '0');
    Bytes.replace(70, 8, "23010276");
    auto R =
        R"({"op":"pci_ioremap_bar","device":7,"bar":3,"bar_start":"0x112340023","bar_size":4,"bytes_hex":")" +
        Bytes + R"("},)";
    Bytes.replace(70, 8, "00000000");
    Bytes.replace(0, 8, "23010276");
    return R +
           R"({"op":"pci_ioremap_wc_bar","device":7,"bar":5,"bar_start":0,"bar_size":4,"bytes_hex":")" +
           Bytes +
           R"("},{"op":"pci_ioremap_bar","device":7,"bar":1,"bar_start":0,"bar_size":0,"fail":true}]})";
  };
  for (unsigned Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && GetParam().ISA != GuestArchitecture::AArch64)
      continue;
    for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
      auto Scene = create(File, Fields(0, Page) + Rows(Page));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      const auto *State = Root.getObject("io_mappings");
      ASSERT_TRUE(State);
      EXPECT_EQ(State->getString("consumed"), "0x3");
      EXPECT_EQ(State->getString("released"), "0x2");
      EXPECT_EQ(State->getString("active"), "0x0");
    }
  }
  auto Wrong = create("pci_config-O2.ko", Fields(1, 4096) + Rows(4096));
  ASSERT_TRUE(bool(Wrong)) << llvm::toString(Wrong.takeError());
  auto Stop = llvm::cantFail(Wrong->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("owner mismatch"), std::string::npos)
      << Stop.Diagnostic;
  for (auto Extra : {R"("offset":0,)", R"("maxlen":0,)"}) {
    auto Bad = create("pci_config-O2.ko",
                      Fields(0, 4096) + "{" + Extra + Rows(4096).substr(1));
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, PCIMemoryBARsMatchOwnersAndClipRanges) {
  checkPCIMappings();
}
TEST_P(LinuxI386Execution, PCIMemoryBARsMatchOwnersAndClipRanges) {
  checkPCIMappings();
}

void LinuxKernelExecution::checkPCIMappings() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const bool ARM = GetParam().ISA == GuestArchitecture::AArch64;
  auto Fields = [](unsigned Mode, unsigned Page, bool Narrow) {
    auto S =
        R"(,"symbol":"guest_pci_map","arguments":[7,)" + std::to_string(Mode);
    S += R"(],"kernel_page_size":)" + std::to_string(Page);
    S +=
        R"(,"io_mappings":{"address_bits":)" + std::to_string(Narrow ? 32 : 64);
    S += R"(,"requests":[)";
    return S;
  };
  auto Rows = [](unsigned Page, bool Narrow) {
    std::string Bytes(2 * Page, '0');
    Bytes.replace(70, 8, "23010276");
    const std::string Shared = std::string(R"(,"device":7,"bar_start":")") +
                               (Narrow ? "0x12340000" : "0x112340000") +
                               R"(","bar_size":39,"bytes_hex":")" + Bytes +
                               "\"}";
    return R"({"op":"pci_iomap_range","bar":2,"offset":35,"maxlen":4)" +
           Shared + R"(,{"op":"pci_iomap","bar":2,"maxlen":0)" + Shared +
           R"(,{"op":"pci_iomap_wc","device":7,"bar":3,"maxlen":8,"bar_start":0,"bar_size":0,"fail":true},)" +
           R"({"op":"pci_iomap_wc_range","bar":4,"offset":35,"maxlen":1024)" +
           Shared + "]}";
  };

  for (unsigned Page : {4096u, 16384u, 65536u}) {
    if (!ARM && Page != 4096)
      continue;
    for (bool Narrow : {false, true}) {
      if (!I386 && Narrow)
        continue;
      for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
        SCOPED_TRACE(File);
        SCOPED_TRACE(Page);
        auto Scene = create(File, Fields(0, Page, Narrow) + Rows(Page, Narrow));
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Stop = llvm::cantFail(Scene->Run->run());
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        auto Snapshot = report(*Scene);
        const auto &Root = *Snapshot.getAsObject();
        EXPECT_EQ(Root.getString("return_value"), "0x2A");
        const auto *IO = Root.getObject("io_mappings");
        ASSERT_TRUE(IO);
        EXPECT_EQ(IO->getString("active"), "0x0");
        EXPECT_EQ(IO->getString("released"), "0x3");
        EXPECT_EQ(IO->getString("consumed"), "0x4");
        auto *Records = IO->getArray("records");
        ASSERT_TRUE(Records && Records->size() == 4);
        auto &First = *(*Records)[0].getAsObject();
        EXPECT_EQ(First.getString("physical"),
                  Narrow ? "0x12340023" : "0x112340023");
        EXPECT_EQ(First.getString("device"), "0x7");
        EXPECT_EQ(First.getInteger("bar"), 2);
        EXPECT_EQ(First.getString("offset"), "0x23");
        EXPECT_EQ((*Records)[1].getAsObject()->getString("size"), "0x27");
        EXPECT_EQ((*Records)[2].getAsObject()->getString("status"), "failed");
        EXPECT_EQ((*Records)[3].getAsObject()->getString("size"), "0x4");
      }
    }
  }

  for (unsigned Mode : {1u, 2u, 3u, 4u}) {
    auto Scene = create("pci_config-O2.ko",
                        Fields(Mode, 4096, false) + Rows(4096, false));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    const auto *Error = Mode == 3   ? "overlap"
                        : Mode == 4 ? "active mapping"
                                    : "owner mismatch";
    EXPECT_NE(Stop.Diagnostic.find(Error), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *IO = Snapshot.getAsObject()->getObject("io_mappings");
    ASSERT_TRUE(IO);
    EXPECT_EQ(IO->getString("consumed"), "0x1");
    EXPECT_EQ(IO->getString("active"), Mode == 4 ? "0x0" : "0x1");
  }
  for (
      auto Row :
      {R"({"op":"pci_iomap","device":7,"bar":6,"maxlen":8,"bar_start":0,"bar_size":0,"fail":true})",
       R"({"op":"pci_iomap","device":7,"bar":2,"bar_start":7,"bar_size":8,"offset":0,"maxlen":1,"fail":true})",
       R"({"op":"pci_iomap","device":7,"bar":2,"bar_start":"0xffffffffffffffff","bar_size":8,"maxlen":1,"fail":true})"}) {
    auto Bad = create("pci_config-O0.ko", Fields(0, 4096, false) + Row + "]}");
    ASSERT_FALSE(bool(Bad)) << Row;
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, PCIConfigUsesExactWidthsStatusAndGuestABI) {
  checkPCIConfig();
}
TEST_P(LinuxI386Execution, PCIConfigUsesExactWidthsStatusAndGuestABI) {
  checkPCIConfig();
}

void LinuxKernelExecution::checkPCIConfig() {
  const std::string Fields =
      R"(,"symbol":"guest_pci_config","arguments":[7,8],"pci_config":[)";
  const std::string First =
      R"({"op":"pci_read_config_byte","device":7,"offset":9,"value":"0xab","status":0})";
  const std::string Rows = First + R"(,
    {"op":"pci_write_config_byte","device":7,"offset":9,"value":90,"status":0},
    {"op":"pci_read_config_word","device":7,"offset":4,"value":"0xfeda","status":0},
    {"op":"pci_write_config_word","device":7,"offset":4,"value":"0x9876","status":0},
    {"op":"pci_read_config_dword","device":7,"offset":4092,"value":"0x87654321","status":0},
    {"op":"pci_write_config_dword","device":7,"offset":4092,"value":"0xdecafbad","status":"0x88"},
    {"op":"pci_bus_read_config_byte","bus":8,"devfn":0,"offset":4095,"status":"0x86"},
    {"op":"pci_bus_write_config_byte","bus":8,"devfn":0,"offset":255,"value":165,"status":0},
    {"op":"pci_bus_read_config_word","bus":8,"devfn":255,"offset":6,"status":"0x81","value":0},
    {"op":"pci_bus_write_config_word","bus":8,"devfn":255,"offset":6,"value":"0xfeda","status":0},
    {"op":"pci_bus_read_config_dword","bus":8,"devfn":39,"offset":256,"value":"0x10203040","status":0},
    {"op":"pci_bus_write_config_dword","bus":8,"devfn":39,"offset":256,"value":"0xfedcba98","status":0},
    {"op":"pci_read_config_word","device":7,"offset":3,"status":"0x87"},
    {"op":"pci_bus_write_config_dword","bus":8,"devfn":39,"offset":5,"value":0,"status":"0x87"}])";
  for (auto File : {"pci_config-O0.ko", "pci_config-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(File, Fields + Rows);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    const auto *State = Root.getObject("pci_config");
    ASSERT_TRUE(State);
    EXPECT_EQ(State->getString("transactions"), "0xE");
    EXPECT_EQ(State->getString("consumed"), "0xE");
    EXPECT_EQ(State->getString("reads"), "0x7");
    EXPECT_EQ(State->getString("writes"), "0x7");
    EXPECT_EQ(State->getString("errors"), "0x5");
  }
  auto Stopped = [&](const std::string &Options, llvm::StringRef Diagnostic,
                     llvm::StringRef Consumed) {
    auto Scene = create("pci_config-O2.ko", Options);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Diagnostic.str()), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *State = Snapshot.getAsObject()->getObject("pci_config");
    ASSERT_TRUE(State);
    EXPECT_EQ(State->getString("consumed"), Consumed);
  };
  Stopped(Fields + First + "]", "exhausted", "0x1");
  Stopped(
      Fields + First +
          R"(,{"op":"pci_write_config_byte","device":7,"offset":9,"value":91,"status":0}])",
      "write mismatch", "0x1");
  auto Mismatch = Rows;
  Mismatch.replace(Mismatch.find("\"devfn\":0"), 9, "\"devfn\":1");
  Stopped(Fields + Mismatch, "devfn mismatch", "0x6");
  Stopped(
      R"(,"symbol":"guest_pci_read","arguments":[7,1],"pci_config":[{"op":"pci_read_config_dword","device":7,"offset":4,"value":12,"status":0}])",
      "not writable", "0x0");

  for (
      auto Row :
      {R"({"op":"pci_read_config_byte","device":7,"offset":9,"status":0})",
       R"({"op":"pci_read_config_word","device":7,"offset":9,"value":0,"status":0})",
       R"({"op":"pci_read_config_dword","device":7,"offset":9,"value":0,"status":135})",
       R"({"op":"pci_write_config_byte","device":7,"offset":9,"value":256,"status":0})",
       R"({"op":"pci_bus_read_config_byte","bus":8,"devfn":256,"offset":9,"value":0,"status":0})",
       R"({"op":"pci_read_config_byte","device":7,"offset":4096,"status":134})",
       R"({"op":"pci_read_config_byte","device":7,"offset":0,"status":1})"}) {
    auto Bad = create("pci_config-O2.ko", Fields + Row + "]");
    ASSERT_FALSE(bool(Bad)) << Row;
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, GPIOTransactionsCheckLifetimeAndABI) {
  checkGPIO();
}
TEST_P(LinuxI386Execution, GPIOTransactionsCheckLifetimeAndABI) { checkGPIO(); }

void LinuxKernelExecution::checkGPIO() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string Chip = I386 ? "0xABCDEF00" : "0x123456ABCDEF00";
  const std::string Data = I386 ? "0x87654321" : "0x12345687654321";
  const std::string ChipOp =
      R"({"op":"gpiochip_get_data","chip":")" + Chip + R"(","data":)";
  auto ChipFields = [&](const std::string &Rows) {
    return R"(,"symbol":"guest_gpio_data","arguments":[")" + Chip +
           R"("],"gpio":[)" + Rows + "]";
  };
  for (auto File : {"gpio-O0.ko", "gpio-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene =
        create(File, ChipFields(ChipOp + "0}," + ChipOp + "\"" + Data + "\"}"));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), Data);
    auto *State = Root.getObject("gpio");
    ASSERT_TRUE(State);
    EXPECT_EQ(State->getString("consumed"), "0x2");
    EXPECT_EQ(State->getString("live"), "0x0");

    auto Wrong = create(
        File, ChipFields(R"({"op":"gpiochip_get_data","chip":7,"data":0})"));
    ASSERT_TRUE(bool(Wrong)) << llvm::toString(Wrong.takeError());
    auto Failed = llvm::cantFail(Wrong->Run->run());
    EXPECT_EQ(Failed.State, ExecutionRunState::Failed);
    EXPECT_NE(Failed.Diagnostic.find("GPIO chip mismatch"), std::string::npos);
    auto After = report(*Wrong);
    EXPECT_EQ(After.getAsObject()->getObject("gpio")->getString("consumed"),
              "0x0");
  }
  for (auto Row :
       {R"({"op":"gpiochip_get_data","chip":0,"data":0})",
        R"({"op":"gpiochip_get_data","chip":7})",
        R"({"op":"gpiochip_get_data","chip":7,"data":true})",
        R"({"op":"gpiochip_get_data","chip":7,"data":"0xFFFFFFFFFFFFFFFF"})",
        R"({"op":"gpiochip_get_data","chip":7,"data":0,"descriptor":5})"}) {
    auto Bad = create("gpio-O0.ko", ChipFields(Row));
    ASSERT_FALSE(bool(Bad)) << Row;
    llvm::consumeError(Bad.takeError());
  }

  auto Create = [&](const char *File, const std::string &Rows) {
    return create(File,
                  R"(,"symbol":"guest_gpio","arguments":["0x1230"],"gpio":[)" +
                      Rows + "]");
  };
  const std::string Get =
      R"({"op":"devm_gpiod_get_index_optional","device":"0x1230","connection":"reset","index":9,"flags":11,)";
  const auto Line = Get + R"("descriptor":"0x4567"})";
  const std::string Put =
      R"({"op":"devm_gpiod_put","device":"0x1230","descriptor":"0x4567"})";
  const auto Sequence = Line + R"(,
    {"op":"gpiod_direction_input","descriptor":"0x4567","errno":0},
    {"op":"gpiod_get_value_cansleep","descriptor":"0x4567","value":1},
    {"op":"gpiod_direction_output","descriptor":"0x4567","value":0,"errno":0},
    {"op":"gpiod_set_value_cansleep","descriptor":"0x4567","value":1,"errno":5},
    {"op":"gpiod_to_irq","descriptor":"0x4567","value":33},)" +
                        Put + R"(,
    {"op":"gpiod_get","device":"0x1230","flags":1,"descriptor":"0x4567"},
    {"op":"gpiod_set_value","descriptor":"0x4567","value":0},
    {"op":"gpiod_get_value","descriptor":"0x4567","errno":22},
    {"op":"gpiod_put","descriptor":"0x4567"})";
  for (auto File : {"gpio-O0.ko", "gpio-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Check = [&](const std::string &Rows, llvm::StringRef Count,
                     llvm::StringRef Value) {
      auto Scene = Create(File, Rows);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), Value);
      auto *State = Root.getObject("gpio");
      ASSERT_NE(State, nullptr);
      EXPECT_EQ(State->getString("consumed"), Count);
      EXPECT_EQ(State->getString("transactions"), Count);
      EXPECT_EQ(State->getString("live"), "0x0");
    };
    Check(Sequence, "0xB", "0x2A");
    Check(Get + R"("errno":517})", "0x1", "0x2B");
    Check(
        Get +
            R"("errno":2},{"op":"gpiod_get","device":"0x1230","flags":1,"errno":2})",
        "0x2", "0x2C");
  }
  for (
      auto &Rows : std::vector<std::string>{
          "", Line + "," + Line, Put, Line + "," + Put + "," + Put,
          Line + R"(,{"op":"gpiod_put","descriptor":"0x4567"})",
          Line + R"(,{"op":"devm_gpiod_put","descriptor":"0x4567","device":7})",
          Get + R"("errno":2,"descriptor":17})", Get + R"("errno":4096})",
          Line + R"(,{"op":"gpiod_to_irq","descriptor":"0x4567","value":0})",
          Line +
              R"(,{"op":"gpiod_get_value","descriptor":"0x4567","value":2})"}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("gpio-O2.ko", Rows);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  for (
      auto &Rows : std::vector<std::string>{
          Line, Line + "," + Put,
          R"({"op":"devm_gpiod_get_index_optional","device":"0x1230","connection":"other","index":9,"flags":11,"errno":2})",
          R"({"op":"devm_gpiod_get_index_optional","device":"0x1230","connection":"reset","index":9,"flags":7,"errno":2})"}) {
    SCOPED_TRACE(Rows);
    auto Scene = Create("gpio-O2.ko", Rows);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_TRUE(llvm::StringRef(Stop.Diagnostic).contains("GPIO"))
        << Stop.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, NetworkLogsRetainTheInterfaceAndPriority) {
  checkNetworkLogs();
}
TEST_P(LinuxI386Execution, NetworkLogsRetainTheInterfaceAndPriority) {
  checkNetworkLogs();
}

void LinuxKernelExecution::checkNetworkLogs() {
  auto Create = [&](const char *File, unsigned Mode) {
    return create(
        File,
        std::string(R"(,"symbol":"guest_net_log","arguments":["0x1230",)") +
            std::to_string(Mode) + "]");
  };
  for (auto File : {"device-O0.ko", "device-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = Create(File, 0);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto *Records = Root.getArray("printk");
    ASSERT_TRUE(Records && Records->size() == 9);
    constexpr const char *Text[] = {"power",
                                    "alert",
                                    "link -1",
                                    "termination: -EINVAL",
                                    "channel 2 12345678deadbeef",
                                    "state:up",
                                    "ids 1 2 3 4 5 6 7 -8",
                                    "\0013no interface",
                                    "queue 16"};
    for (unsigned I = 0; I < 9; ++I) {
      SCOPED_TRACE(I);
      const auto *Row = (*Records)[I].getAsObject();
      ASSERT_NE(Row, nullptr);
      EXPECT_EQ(Row->getString("text"), Text[I]);
      EXPECT_EQ(Row->getBoolean("newline"),
                I == 1 || I == 3 || I == 6 || I == 8);
      EXPECT_EQ(Row->getInteger("level"), I == 7 ? 5 : I == 8 ? 7 : I);
      EXPECT_EQ(Row->getString("net_device"), I == 7 ? "0x0" : "0x1230");
      EXPECT_FALSE(Row->get("device"));
      if (I == 8)
        EXPECT_EQ(Row->getString("debug_descriptor"), "0x4350");
      else
        EXPECT_FALSE(Row->get("debug_descriptor"));
    }
  }
  for (auto [Mode, Error] :
       {std::pair{1u, "kernel level prefix"}, std::pair{2u, "device pointer"},
        std::pair{3u, "dynamic debug descriptor"}}) {
    auto Scene = Create("device-O2.ko", Mode);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_TRUE(llvm::StringRef(Stop.Diagnostic).contains(Error))
        << Stop.Diagnostic;
    EXPECT_FALSE(report(*Scene).getAsObject()->get("printk"));
  }
}

TEST_P(LinuxKernelExecution, DeviceEmitReturnsBodyBytes) { checkDeviceEmit(); }
TEST_P(LinuxI386Execution, DeviceEmitReturnsBodyBytes) { checkDeviceEmit(); }

void LinuxKernelExecution::checkDeviceEmit() {
  auto Create = [&](const char *Fixture, unsigned Mode) {
    return create(Fixture, R"(,"symbol":"guest_emit","arguments":["0x1230",)" +
                               std::to_string(Mode) + "]");
  };
  for (auto File : {"device-O0.ko", "device-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = Create(File, 0);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto *Records = Root.getArray("printk");
    ASSERT_TRUE(Records && Records->size() == 3);
    auto Check = [&](unsigned I, unsigned Level, llvm::StringRef Text) {
      auto *Entry = (*Records)[I].getAsObject();
      ASSERT_NE(Entry, nullptr);
      EXPECT_EQ(Entry->getString("text"), Text);
      EXPECT_EQ(Entry->getInteger("level"), Level);
      EXPECT_EQ(Entry->getString("device"), "0x1230");
      EXPECT_EQ(Entry->getBoolean("newline"), true);
      EXPECT_EQ(Entry->getBoolean("continuation"), I == 0);
    };
    Check(0, 0, "bus 12 -7 12345678deadbeef -3 98");
    Check(1, 7, "");
    Check(2, 5, "ready");
  }
  auto Reject = [&](unsigned Mode, llvm::StringRef Error) {
    SCOPED_TRACE(Mode);
    auto Scene = Create("device-O2.ko", Mode);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_TRUE(llvm::StringRef(Stop.Diagnostic).contains(Error))
        << Stop.Diagnostic;
    EXPECT_FALSE(report(*Scene).getAsObject()->get("printk"));
  };
  Reject(1, "requires a priority");
  Reject(2, "requires a priority");
  Reject(3, "invalid device pointer");
  Reject(4, "invalid device pointer");
  Reject(5, "kernel log record budget");
  Reject(6, "unsupported kernel format");
}

TEST_P(LinuxKernelExecution, DeviceProbeErrorsRetainErrnoAndReason) {
  checkDeviceProbeErrors();
}
TEST_P(LinuxI386Execution, DeviceProbeErrorsRetainErrnoAndReason) {
  checkDeviceProbeErrors();
}

void LinuxKernelExecution::checkDeviceProbeErrors() {
  auto Create = [&](const char *Fixture, unsigned Mode, const char *Policy) {
    std::string Fields = R"(,"symbol":"guest_probe","arguments":["0x1230",)";
    Fields += std::to_string(Mode) + "]";
    if (Policy)
      Fields += std::string(R"(,"driver_policy":)") + Policy;
    return create(Fixture, Fields);
  };
  constexpr auto Modern =
      R"({"probe_enomem_log":false,"probe_deferred_debug":false})";
  constexpr auto Verbose =
      R"({"probe_enomem_log":true,"probe_deferred_debug":true})";
  for (auto File : {"device-O0.ko", "device-O2.ko"}) {
    SCOPED_TRACE(File);
    for (bool Print : {false, true}) {
      SCOPED_TRACE(Print);
      auto Scene = Create(File, 0, Print ? Verbose : Modern);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &Root = *Snapshot.getAsObject();
      ASSERT_EQ(Root.getString("return_value"), "0x2A");
      auto *Records = Root.getArray("printk");
      ASSERT_TRUE(Records && Records->size() == (Print ? 5u : 2u));
      auto Check = [&](unsigned I, unsigned Level, llvm::StringRef Text) {
        auto *Entry = (*Records)[I].getAsObject();
        ASSERT_NE(Entry, nullptr);
        EXPECT_EQ(Entry->getString("text"), Text);
        EXPECT_EQ(Entry->getInteger("level"), Level);
        EXPECT_EQ(Entry->getString("device"), "0x1230");
        EXPECT_EQ(Entry->getBoolean("newline"), I != 1 && I != 4);
      };
      Check(0, 3, "error -EINVAL: sensor 7/v1/-9 12345678deadbeef 4 -2");
      Check(1, 4, "error -4095: code 8");
      if (Print) {
        Check(2, 3, "error -ENOMEM: allocation");
        Check(3, 7, "error -EPROBE_DEFER: clock slow");
        Check(4, 7, "error -EPROBE_DEFER: bus 9");
      }
      auto *Deferred = Root.getArray("deferred_probes");
      ASSERT_TRUE(Deferred && Deferred->size() == 2);
      EXPECT_EQ(Deferred->front().getAsObject()->getString("device"), "0x1230");
      EXPECT_EQ(Deferred->front().getAsObject()->getString("reason"),
                "clock slow\n");
      EXPECT_EQ(Deferred->back().getAsObject()->getString("reason"), "bus 9");
    }
    // Suppressing ENOMEM does not access the unused format string.
    for (unsigned Mode : {4u, 7u}) {
      auto Scene = Create(File, Mode, Mode == 4 ? Modern : nullptr);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
      EXPECT_EQ(bool(Snapshot.getAsObject()->get("printk")), Mode == 7);
    }
  }
  auto Reject = [&](unsigned Mode, const char *Policy, llvm::StringRef Error) {
    auto Scene = Create("device-O2.ko", Mode, Policy);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_TRUE(llvm::StringRef(Stop.Diagnostic).contains(Error))
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_FALSE(Snapshot.getAsObject()->get("deferred_probes"));
  };
  Reject(1, Modern, "negative Linux errno");
  Reject(2, Modern, "negative Linux errno");
  Reject(3, Verbose, "requires a device");
  Reject(4, nullptr, "probe_enomem_log");
  Reject(5, nullptr, "probe_deferred_debug");
  Reject(5, Modern, "unsupported kernel format");
  Reject(6, Verbose, "kernel log record budget");
}

TEST_P(LinuxKernelExecution, DeviceAllocationsAndMessagesKeepTheirOwner) {
  checkManagedDevice();
}
TEST_P(LinuxI386Execution, DeviceAllocationsAndMessagesKeepTheirOwner) {
  checkManagedDevice();
}

void LinuxKernelExecution::checkManagedDevice() {
  for (auto *Fixture : {"device-O0.ko", "device-O2.ko"}) {
    auto Scene = create(
        Fixture,
        R"(,"symbol":"guest_device","arguments":["0x1230"],"heap":{"size":4096,"fill":165})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    ASSERT_EQ(O.getString("return_value"), "0x0");
    const auto *H = O.getObject("heap");
    ASSERT_NE(H, nullptr);
    EXPECT_EQ(H->getString("live"), "0x0");
    EXPECT_EQ(H->getString("managed_live"), "0x0");
    EXPECT_EQ(H->getString("managed_allocations"), "0x4");
    EXPECT_EQ(H->getString("allocations"), "0x5");
    EXPECT_EQ(H->getString("frees"), "0x5");
    EXPECT_EQ(H->getString("failed"), "0x1");
    const auto *Records = O.getArray("printk");
    ASSERT_TRUE(Records && Records->size() == 4u);
    unsigned I = 0;
    for (const auto &[Level, Text] : {std::pair{6, "sensor-255=-3"},
                                      {3, "sensor-255/09 -5 1 2 3 4 5 6"},
                                      {4, "\0016sensor"},
                                      {0, "missing"}}) {
      const auto *Row = (*Records)[I++].getAsObject();
      ASSERT_NE(Row, nullptr);
      EXPECT_EQ(Row->getString("device"), Level == 0 ? "0x0" : "0x1230");
      EXPECT_EQ(Row->getInteger("level"), Level);
      EXPECT_EQ(Row->getString("text"), Text);
      EXPECT_EQ(Row->getBoolean("newline"), Level != 4);
    }
  }
}

TEST_P(LinuxKernelExecution, DeviceReleaseAndLoggingFailuresRetainStorage) {
  checkDeviceErrors();
}
TEST_P(LinuxI386Execution, DeviceReleaseAndLoggingFailuresRetainStorage) {
  checkDeviceErrors();
}

void LinuxKernelExecution::checkDeviceErrors() {
  const char *InvalidDevice = GetParam().ISA == GuestArchitecture::X86
                                  ? R"("0xfffff001",0)"
                                  : R"("0xffffffffffffffff",0)";
  for (auto [Arguments, Diagnostic] : {std::pair{"0,0", "device identity"},
                                       {InvalidDevice, "device identity"},
                                       {"1,0", "original device"},
                                       {"1,1", "original device"},
                                       {"1,2", "original device"},
                                       {"1,3", "kernel level"},
                                       {"1,4", "format conversion"}}) {
    auto Scene = create(
        "device-O2.ko",
        std::string(
            R"(,"symbol":"guest_bad_device","heap":{"size":4096,"fill":0},"arguments":[)") +
            Arguments + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Diagnostic), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_FALSE(O.get("printk"));
    const auto *H = O.getObject("heap");
    ASSERT_NE(H, nullptr);
    EXPECT_EQ(H->getString("frees"), "0x0");
    EXPECT_EQ(H->getString("live"), Arguments[0] == '1' ? "0x1" : "0x0");
  }
}

TEST_P(LinuxI386Execution, DeviceCopyConsumesFourthArgumentOnStack) {
  for (auto *Fixture : {"device-O0.ko", "device-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    const std::string Fields = R"(,"symbol":"guest_device_copy",
      "heap":{"size":4096,"fill":165},"arguments":["0xfffff000",)";
    auto Scene = create(Fixture, Fields + "0]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x0");
    const auto *Heap = Snapshot.getAsObject()->getObject("heap");
    ASSERT_NE(Heap, nullptr);
    EXPECT_EQ(Heap->getString("managed_allocations"), "0x1");
    EXPECT_EQ(Heap->getString("live"), "0x0");

    auto DMA = create(Fixture, Fields + "1]");
    ASSERT_TRUE(bool(DMA)) << llvm::toString(DMA.takeError());
    auto Failed = llvm::cantFail(DMA->Run->run());
    EXPECT_EQ(Failed.State, ExecutionRunState::Failed);
    EXPECT_NE(Failed.Diagnostic.find("zone or no-fail"), std::string::npos)
        << Failed.Diagnostic;
  }
}

TEST_P(LinuxI386Execution, DeviceLogRejectsGuestErrorPointers) {
  auto Scene = create("device-O0.ko", R"(,"symbol":"guest_debug",
    "arguments":[4096,"0xfffff001"])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto E = llvm::cantFail(Scene->Run->run());
  EXPECT_EQ(E.State, ExecutionRunState::Failed);
  EXPECT_NE(E.Diagnostic.find("invalid device pointer"), std::string::npos)
      << E.Diagnostic;
  auto Snapshot = report(*Scene);
  const auto *Rows = Snapshot.getAsObject()->getArray("printk");
  ASSERT_TRUE(Rows && Rows->size() == 1);
  EXPECT_FALSE((*Rows)[0].getAsObject()->get("device"));
}

TEST_P(LinuxKernelExecution, CacheSlotsAreSharedReadonlyAllocationIdentities) {
  const std::string Heap =
      R"(,"heap":{"size":4096,"fill":165,"kmalloc_caches":[{"offset":8,"size":96},{"offset":"0x58","size":2048}]})";
  for (auto Fixture : {"cache-O0.ko", "cache-O2.ko"}) {
    auto Scene = create(Fixture, Heap + R"(,"symbol":"guest_allocations")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(CacheTableBase, 1, Execute)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(CacheTableBase, 1, Write)));
    EXPECT_EQ(word(R, CacheTableBase), 0u);
    EXPECT_EQ(word(R, CacheTableBase + 88), CacheHandleBase + 88);
    EXPECT_FALSE(
        llvm::cantFail(Space->canAccess(CacheHandleBase + 88, 1, Read)));
    auto E = llvm::cantFail(R.run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x0");
    EXPECT_EQ(O.getString("bound_symbols"), "0x1");
    const auto *H = O.getObject("heap");
    ASSERT_NE(H, nullptr);
    EXPECT_EQ(H->getString("kmalloc_caches_base"), "0x30000000");
    EXPECT_EQ(H->getString("kmalloc_cache_count"), "0x2");
    EXPECT_EQ(H->getString("live"), "0x0");
    EXPECT_EQ(H->getString("peak_bytes"), "0x880");
    EXPECT_EQ(H->getString("allocations"), "0x4");
    EXPECT_EQ(H->getString("frees"), "0x4");
    EXPECT_EQ(H->getString("failed"), "0x1");
  }
  for (auto [Function, Diagnostic] : {std::pair{"guest_bad_handle", "slot"},
                                      std::pair{"guest_missing_cache", "slot"},
                                      std::pair{"guest_bad_size", "size"},
                                      std::pair{"guest_store_table", ""}}) {
    auto Bad = create("cache-O2.ko", Heap + ",\"symbol\":\"" + Function + "\"");
    ASSERT_TRUE(bool(Bad)) << llvm::toString(Bad.takeError());
    auto E = llvm::cantFail(Bad->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed) << Function;
    if (*Diagnostic)
      EXPECT_NE(E.Diagnostic.find(Diagnostic), std::string::npos)
          << E.Diagnostic;
    EXPECT_FALSE(report(*Bad).getAsObject()->get("return_value"));
  }
  auto Unresolved = create("cache-O0.ko", R"(,"heap":{"size":4096,"fill":0})");
  ASSERT_FALSE(bool(Unresolved));
  EXPECT_NE(llvm::toString(Unresolved.takeError()).find("kmalloc_caches"),
            std::string::npos);
  auto Conflict = create("consumer.ko", Heap + R"(,"kernel_id":"provider")");
  ASSERT_FALSE(bool(Conflict));
  EXPECT_NE(llvm::toString(Conflict.takeError()).find("without kernel_id"),
            std::string::npos);
  for (auto Slots :
       {"[]", "true", R"([{"offset":0,"size":0}])",
        R"([{"offset":1,"size":8}])", R"([{"offset":4096,"size":8}])",
        R"([{"offset":0,"size":8},{"offset":"0x0","size":8}])",
        R"([{"offset":0,"size":8,"extra":1}])",
        R"([{"offset":0,"size":67108865}])"}) {
    auto Bad = create(
        "cache-O2.ko",
        std::string(R"(,"heap":{"size":4096,"fill":1,"kmalloc_caches":)") +
            Slots + "}");
    ASSERT_FALSE(bool(Bad)) << Slots;
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, RegisterImportsCheckOrderedAccessAndWidth) {
  checkRegisterTransfers();
}

TEST_P(LinuxI386Execution, RegisterImportsCheckOrderedAccessAndWidth) {
  checkRegisterTransfers();
}

void LinuxKernelExecution::checkRegisterTransfers() {
  std::string Inputs =
      R"(,"symbol":"guest_registers","arguments":["0xffff800023400000"],"regmap":[
    {"op":"read","map":"0xffff800023400000","reg":0,"value":"0x8000002a"},
    {"op":"write","map":"0xffff800023400000","reg":2,"value":42},
    {"op":"update_bits_base","map":"0xffff800023400000","reg":4,"mask":255,"value":42,"force":true,"changed":true},
    {"op":"update_bits_base","map":"0xffff800023400000","reg":4,"mask":255,"value":42,"changed":false},
    {"op":"update_bits_base","map":"0xffff800023400000","reg":6,"mask":255,"value":42,"changed":true},
    {"op":"bulk_read","map":"0xffff800023400000","reg":8,"width":2,"bytes_hex":"40306050"},
    {"op":"bulk_write","map":"0xffff800023400000","reg":16,"width":2,"bytes_hex":"40306050"},
    {"op":"raw_read","map":"0xffff800023400000","reg":20,"bytes_hex":"55aa77"},
    {"op":"raw_write","map":"0xffff800023400000","reg":24,"bytes_hex":"55aa77"},
    {"op":"read","map":"0xffff800023400000","reg":0,"errno":5},
    {"op":"write","map":"0xffff800023400000","reg":2,"value":42,"errno":22},
    {"op":"update_bits_base","map":"0xffff800023400000","reg":4,"mask":255,"value":42,"errno":5}])";
  if (GetParam().ISA == GuestArchitecture::X86) {
    const std::string Map = "0xffff800023400000";
    for (auto Pos = Inputs.find(Map); Pos != std::string::npos;
         Pos = Inputs.find(Map, Pos))
      Inputs.replace(Pos, Map.size(), "0x83400000");
  }
  for (auto Fixture : {"regmap-O0.ko", "regmap-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Inputs);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    // Scalar read, three change flags, two bulk and two raw transfers.
    EXPECT_EQ(O.getString("helper_bytes"), "0x15");
    ASSERT_TRUE(O.getObject("regmap"));
    EXPECT_EQ(O.getObject("regmap")->getString("transactions"), "0xC");
    EXPECT_EQ(O.getObject("regmap")->getString("consumed"), "0xC");
    EXPECT_EQ(O.getObject("kernel_calls")->getString("regmap_update_bits_base"),
              "0x4");
  }
  for (const auto &[Old, Replacement, Done] :
       {std::tuple{R"("reg":2,"value":42)", R"("reg":2,"value":41)", "0x1"},
        std::tuple{R"("force":true)", R"("force":false)", "0x2"},
        std::tuple{R"("reg":8,"width":2)", R"("reg":8,"width":1)", "0x5"},
        std::tuple{R"("reg":24,"bytes_hex":"55aa77")",
                   R"("reg":24,"bytes_hex":"55aa76")", "0x8"}}) {
    std::string Mismatch = Inputs;
    const auto Pos = Mismatch.find(Old);
    ASSERT_NE(Pos, std::string::npos) << Old;
    Mismatch.replace(Pos, llvm::StringRef(Old).size(), Replacement);
    auto Scene = create("regmap-O2.ko", Mismatch);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find("regmap transaction"), std::string::npos)
        << E.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(
        Snapshot.getAsObject()->getObject("regmap")->getString("consumed"),
        Done);
  }
}

TEST_P(LinuxI386Execution, RejectsWideAndErrorHandlesBeforeAccess) {
  for (std::string Handle : {"0xfffff001", "0xffffffff", "0x100000008"}) {
    SCOPED_TRACE(Handle);
    auto R =
        create("regmap-O2.ko", R"(,"regmap":[{"op":"read","reg":1,"map":")" +
                                   Handle + R"(","value":42}])");
    ASSERT_FALSE(bool(R));
    EXPECT_NE(llvm::toString(R.takeError()).find("regmap requires"),
              std::string::npos);
    auto S = create("smbus-O2.ko", R"(,"smbus":[{"op":"read_byte","client":")" +
                                       Handle + R"(","value":42}])");
    ASSERT_FALSE(bool(S));
    EXPECT_NE(llvm::toString(S.takeError()).find("smbus client"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, RegisterImportsPreserveUnconsumedObservations) {
  const std::string Access =
      R"(,"regmap":[{"op":"read","map":8,"reg":1,"value":42}])";
  for (auto Args : {"0,1,0", "8,2,0", "8,1,0"}) {
    auto Scene =
        create("regmap-O2.ko",
               Access + R"(,"symbol":"guest_read","arguments":[)" + Args + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getObject("regmap")->getString("consumed"), "0x0");
    EXPECT_EQ(O.getString("helper_bytes"), "0x0");
  }
  auto Async =
      create("regmap-O2.ko", R"(,"symbol":"guest_async","arguments":[8],
    "regmap":[{"op":"update_bits_base","map":8,"reg":4,"mask":255,"value":42,"changed":true}])");
  ASSERT_TRUE(bool(Async)) << llvm::toString(Async.takeError());
  auto E = llvm::cantFail(Async->Run->run());
  EXPECT_EQ(E.State, ExecutionRunState::Failed);
  EXPECT_NE(E.Diagnostic.find("asynchronous"), std::string::npos)
      << E.Diagnostic;
}

TEST_P(LinuxKernelExecution, RegisterImportsRejectInvalidDeclarations) {
  for (
      auto Item :
      {"", "null", R"({"op":"unknown","map":8,"reg":0})",
       R"({"op":"read","map":0,"reg":0,"value":1})",
       R"({"op":"read","map":"0xfffffffffffffff1","reg":0,"value":1})",
       R"({"op":"read","map":8,"reg":"0x100000000","value":1})",
       R"({"op":"read","map":8,"reg":0,"errno":0})",
       R"({"op":"read","map":8,"reg":0,"errno":5,"value":1})",
       R"({"op":"write","map":8,"reg":0,"value":"0x100000000"})",
       R"({"op":"write","map":8,"reg":0,"value":1,"errno":4096})",
       R"({"op":"update_bits_base","map":8,"reg":0,"value":1,"mask":1})",
       R"({"op":"update_bits_base","map":8,"reg":0,"value":1,"mask":1,"force":true,"changed":false})",
       R"({"op":"bulk_read","map":8,"reg":0,"width":3,"bytes_hex":"123456"})",
       R"({"op":"bulk_write","map":8,"reg":0,"width":2,"bytes_hex":"00"})",
       R"({"op":"raw_write","map":8,"reg":0,"bytes_hex":"xx"})",
       R"({"op":"raw_read","map":8,"reg":0,"width":1,"bytes_hex":"00"})"}) {
    auto Scene =
        create("regmap-O2.ko", std::string(R"(,"regmap":[)") + Item + "]");
    ASSERT_FALSE(bool(Scene)) << Item;
    llvm::consumeError(Scene.takeError());
  }
  auto Conflict = create(
      "consumer.ko",
      R"(,"kernel_id":"provider","regmap":[{"op":"read","map":8,"reg":0,"value":42}])");
  ASSERT_FALSE(bool(Conflict));
  EXPECT_NE(llvm::toString(Conflict.takeError()).find("without kernel_id"),
            std::string::npos);
}

constexpr llvm::StringLiteral PointerImports = R"(,"import_kinds":{
  "ktime_get":"function","deferred_callback":"function",
  "parameter_ops":"opaque","other_ops":"opaque"})";

TEST_P(LinuxKernelExecution, DeclaredImportsShareExactGuestAddresses) {
  for (const char *Fixture : {"imports-O0.ko", "imports-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(
        Fixture,
        PointerImports.str() +
            R"(,"symbol":"guest_imports","arguments":[0],"monotonic_ns":42)");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    ASSERT_TRUE(O.getObject("kernel_calls"));
    EXPECT_EQ(O.getObject("kernel_calls")->getString("ktime_get"), "0x2");
    const auto *Kinds = O.getObject("declared_imports");
    ASSERT_TRUE(Kinds && Kinds->size() == 4);
    auto &R = *Scene->Run;
    const auto TableVA = symbol(R, "relative_table");
    const auto Pair = word(R, TableVA);
    EXPECT_EQ(uint32_t(Pair),
              uint32_t(word(R, symbol(R, "callbacks") + 8) - TableVA));
    const auto ObjectVA = word(R, symbol(R, "tables"));
    EXPECT_EQ(uint32_t(Pair >> 32), uint32_t(ObjectVA - (TableVA + 4)));
    if (!X64)
      EXPECT_EQ(word(R, TableVA + 8), ObjectVA - (TableVA + 8));
    std::set<uint64_t> Addresses;
    for (auto [Name, Table, Index] : {std::tuple{"ktime_get", "callbacks", 0},
                                      {"deferred_callback", "callbacks", 1},
                                      {"parameter_ops", "tables", 0},
                                      {"other_ops", "tables", 1}}) {
      SCOPED_TRACE(Name);
      const auto *Entry = Kinds->getObject(Name);
      ASSERT_TRUE(Entry);
      const bool Opaque = llvm::StringRef(Table) == "tables";
      EXPECT_EQ(Entry->getString("kind"), Opaque ? "opaque" : "function");
      uint64_t Address = 0;
      ASSERT_FALSE(
          Entry->getString("address").value_or("").getAsInteger(0, Address));
      ASSERT_NE(Address, 0u);
      EXPECT_TRUE(Addresses.insert(Address).second);
      const auto Base = symbol(R, Table);
      EXPECT_EQ(word(R, Base + Index * 8), Address);
      if (Index == 0)
        EXPECT_EQ(word(R, Base + 16), Address);
      if (Opaque) {
        auto Bytes = R.readMemory(Address, 1);
        ASSERT_FALSE(bool(Bytes));
        llvm::consumeError(Bytes.takeError());
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DeclarationsProvideNeitherDataNorCallbackResults) {
  for (auto [Mode, Message] :
       {std::pair{1, "unmapped"},
        {2, "unmodeled kernel import: deferred_callback"}}) {
    auto Scene = create("imports-O2.ko",
                        PointerImports.str() +
                            R"(,"symbol":"guest_imports","arguments":[)" +
                            std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Message), std::string::npos) << E.Diagnostic;
    EXPECT_FALSE(report(*Scene).getAsObject()->get("return_value"));
  }
}

constexpr llvm::StringLiteral DataImports = R"(,"import_data":{
 "limits":{"size":4096,"bytes_hex":"0500"},
 "flags":{"size":4096,"bytes_hex":"7856341225000000"}})";

TEST_P(LinuxKernelExecution, ImportedDataUsesReadOnlyGuestPages) {
  for (const char *Fixture : {"data-O0.ko", "data-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene =
        create(Fixture,
               DataImports.str() + R"(,"symbol":"guest_data","arguments":[0])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    auto *Imports = O.getObject("declared_imports");
    ASSERT_TRUE(Imports && Imports->size() == 2);
    auto &R = *Scene->Run;
    const auto Flags = word(R, symbol(R, "limit_slot")) - 4;
    EXPECT_EQ(word(R, Flags), 0x2512345678ULL);
    EXPECT_EQ(word(R, Flags + 8192), 5u);
    for (const char *Key : {"flags", "limits"}) {
      const auto *Entry = Imports->getObject(Key);
      ASSERT_TRUE(Entry);
      EXPECT_EQ(Entry->getString("kind"), "data");
      EXPECT_EQ(Entry->getString("size"), "0x1000");
      uint64_t VA = 0;
      ASSERT_FALSE(
          Entry->getString("address").value_or("").getAsInteger(0, VA));
      EXPECT_EQ(VA, Flags + (llvm::StringRef(Key) == "flags" ? 0 : 8192));
    }
    for (auto Mode : {1, 2}) {
      auto Fault =
          create(Fixture, DataImports.str() +
                              R"(,"symbol":"guest_data","arguments":[)" +
                              std::to_string(Mode) + "]");
      ASSERT_TRUE(bool(Fault)) << llvm::toString(Fault.takeError());
      auto Stop = llvm::cantFail(Fault->Run->run());
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed) << Stop.Diagnostic;
      EXPECT_EQ(word(*Fault->Run, Flags), 0x2512345678ULL);
    }
  }
}

TEST_P(LinuxKernelExecution, ImportedDataWritesArePrivateAndOptIn) {
  const std::string Data = R"(,"import_data":{
    "flags":{"size":4096,"bytes_hex":"7856341225000000","writable":true},
    "limits":{"size":4096,"bytes_hex":"05","writable":false}},
    "symbol":"guest_data","arguments":[)";
  for (auto Fixture : {"data-O0.ko", "data-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {1, 0, 2}) {
      auto Scene = create(Fixture, Data + std::to_string(Mode) + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      const auto Flags = word(Run, symbol(Run, "limit_slot")) - 4;
      EXPECT_EQ(word(Run, Flags), 0x2512345678ULL);
      auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
      EXPECT_TRUE(llvm::cantFail(Space->canAccess(Flags, 4096, Read | Write)));
      EXPECT_FALSE(llvm::cantFail(Space->canAccess(Flags, 1, Execute)));
      EXPECT_FALSE(llvm::cantFail(Space->canAccess(Flags + 4096, 1, Read)));
      EXPECT_FALSE(llvm::cantFail(Space->canAccess(Flags + 8192, 1, Write)));
      auto E = llvm::cantFail(Run.run());
      if (Mode == 2) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed) << E.Diagnostic;
        continue;
      }
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Mode ? "0x0" : "0x2A");
      EXPECT_EQ(word(Run, Flags), Mode ? 0x2500000001ULL : 0x2512345678ULL);
      EXPECT_EQ(word(Run, Flags + 8192), 5u);
      const auto *Imports = O.getObject("declared_imports");
      ASSERT_TRUE(Imports);
      EXPECT_EQ(Imports->getObject("flags")->getBoolean("writable"), true);
      EXPECT_FALSE(Imports->getObject("limits")->get("writable"));
    }
  }
}

TEST_P(LinuxKernelExecution, ImportedDataRequiresExplicitWholePages) {
  for (const char *Value :
       {"null", "[]", "{}", R"({"":{"size":4096}})", R"({"flags":{"size":0}})",
        R"({"flags":{"size":3}})", R"({"flags":{"size":69632}})",
        R"({"flags":{"size":4096,"bytes_hex":"0"}})",
        R"({"flags":{"size":4096,"bytes_hex":"zz"}})",
        R"({"flags":{"size":4096,"writable":1}})",
        R"({"flags":{"size":4096,"writable":null}})",
        R"({"flags":{"size":4096,"write":true}})"}) {
    auto Bad = create("data-O2.ko", std::string(",\"import_data\":") + Value);
    ASSERT_FALSE(bool(Bad)) << Value;
    llvm::consumeError(Bad.takeError());
  }
  auto Reject = [&](std::string Fields, llvm::StringRef Why) {
    auto Bad = create("data-O2.ko", Fields);
    ASSERT_FALSE(bool(Bad));
    auto Message = llvm::toString(Bad.takeError());
    EXPECT_NE(Message.find(Why.str()), std::string::npos) << Message;
  };
  Reject(DataImports.str() + R"(,"import_kinds":{"flags":"opaque"})",
         "conflicting");
  Reject(DataImports.str() + R"(,"kernel_id":"provider")", "without kernel_id");
  Reject(DataImports.str() + R"(,"memory_limit":139264)", "memory");
  Reject(
      R"(,"import_data":{"flags":{"size":4096,"i386_page_offset":"0xc0000000"}})",
      "i386_page_offset requires an i386 module");
  Reject(
      R"(,"import_data":{"flags":{"size":4096},"limits":{"size":4096},"other":{"size":4096}})",
      "unused import");
  auto Beyond = create(
      "imports-OFFSET.ko",
      R"(,"import_kinds":{"ktime_get":"function","other_ops":"opaque","deferred_callback":"function"},"import_data":{"parameter_ops":{"size":4096}})");
  ASSERT_FALSE(bool(Beyond));
  EXPECT_NE(llvm::toString(Beyond.takeError()).find("exceeds object"),
            std::string::npos);
  auto Call = create(
      "imports-O2.ko",
      R"(,"import_kinds":{"ktime_get":"function","other_ops":"opaque","parameter_ops":"opaque"},"import_data":{"deferred_callback":{"size":4096}})");
  ASSERT_FALSE(bool(Call));
  EXPECT_NE(llvm::toString(Call.takeError()).find("cannot name a function"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, ImportKindsRespectELFTypesAndProviders) {
  for (const char *Fixture : {"imports-CODE.ko", "imports-OFFSET.ko"}) {
    SCOPED_TRACE(Fixture);
    auto R = create(Fixture, PointerImports);
    ASSERT_FALSE(bool(R));
    const auto Error = llvm::toString(R.takeError());
    EXPECT_NE(Error.find("exact symbol address: parameter_ops"),
              std::string::npos)
        << Error;
  }
  for (auto Bad : {"", R"(,"import_kinds":null)", R"(,"import_kinds":{})",
                   R"(,"import_kinds":[])", R"(,"import_kinds":{"":"opaque"})",
                   R"(,"import_kinds":{"bad\u0000key":"opaque"})",
                   R"(,"import_kinds":{"other_ops":"data"})"}) {
    auto Invalid = create("imports-O2.ko", Bad);
    ASSERT_FALSE(bool(Invalid)) << Bad;
    llvm::consumeError(Invalid.takeError());
  }
  auto Invalid = [&](llvm::StringRef From, llvm::StringRef To,
                     llvm::StringRef Why) {
    auto Fields = PointerImports.str();
    auto Pos = Fields.find(From.str());
    ASSERT_NE(Pos, std::string::npos);
    Fields.replace(Pos, From.size(), To.str());
    auto R = create("imports-O2.ko", Fields);
    ASSERT_FALSE(bool(R)) << Fields;
    auto Error = llvm::toString(R.takeError());
    EXPECT_NE(Error.find(Why.str()), std::string::npos) << Error;
  };
  Invalid(R"("parameter_ops":"opaque")", R"("parameter_ops":"function")",
          "parameter_ops");
  Invalid(R"("deferred_callback":"function")",
          R"("deferred_callback":"opaque")", "deferred_callback");
  Invalid(R"("ktime_get":"function")", R"("ktime_get":"opaque")", "ktime_get");
  Invalid(R"("other_ops":"opaque")",
          R"("other_ops":"opaque","absent":"opaque")", "unused import");
  auto Clash = create("time-O2.ko",
                      R"(,"jiffies":123,"import_kinds":{"jiffies":"opaque"})");
  ASSERT_FALSE(bool(Clash));
  EXPECT_NE(llvm::toString(Clash.takeError()).find("conflicts with provider"),
            std::string::npos);
  auto Linked = create(
      "consumer.ko",
      R"(,"kernel_id":"provider","import_kinds":{"missing":"function"})");
  ASSERT_FALSE(bool(Linked));
  EXPECT_NE(llvm::toString(Linked.takeError()).find("without kernel_id"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, InitializeRWSemaphore) { checkRWSem(); }
TEST_P(LinuxI386Execution, InitializeRWSemaphore) { checkRWSem(); }

void LinuxKernelExecution::checkRWSem() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const unsigned Width = I386 ? 4 : 8;
  const std::string Entry = R"(,"symbol":"guest_rwsem_init")";
  const std::string Layout = R"(,"rwsem_layout":"list-osq")";
  const std::string Extended = R"(,"rwsem_layout":"list-osq-clear-android")";
  for (auto Fixture : {"rwsem-O0.ko", "rwsem-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (bool Android : {false, true}) {
      auto Scene = create(Fixture, Entry + (Android ? Extended : Layout) +
                                       (Android ? R"(,"arguments":[1])"
                                                : R"(,"arguments":[0])"));
      if (Android && I386) {
        ASSERT_FALSE(bool(Scene));
        EXPECT_NE(llvm::toString(Scene.takeError()).find("rwsem_layout"),
                  std::string::npos);
        continue;
      }
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getString("helper_bytes"), Android ? "0x40"
                                             : I386  ? "0x18"
                                                     : "0x28");
      EXPECT_EQ(O.getString("rwsem_layout"),
                Android ? "list-osq-clear-android" : "list-osq");
      ASSERT_TRUE(O.getObject("kernel_calls"));
      EXPECT_EQ(O.getObject("kernel_calls")->getString("__init_rwsem"), "0x1");
    }
  }
  const std::string Probe =
      R"(,"symbol":"guest_rwsem_probe","heap":{"size":4096,"fill":165})";
  constexpr uint64_t End = HeapBase + 4096;
  for (auto [Address, Why] : {std::pair{End - Width, "not writable"},
                              {HeapBase + 1, "aligned"},
                              {0, "aligned"}}) {
    auto Scene = create("rwsem-O2.ko", Probe + Layout + R"(,"arguments":[)" +
                                           std::to_string(Address) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    EXPECT_EQ(word(*Scene->Run, End - Width),
              I386 ? 0xa5a5a5a5ULL : 0xa5a5a5a5a5a5a5a5ULL);
  }
  auto Missing = create("rwsem-O2.ko", Entry + R"(,"arguments":[0])");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  auto Stop = llvm::cantFail(Missing->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("rwsem_layout"), std::string::npos)
      << Stop.Diagnostic;
  auto Bad = create("rwsem-O2.ko", Entry + R"(,"rwsem_layout":"debug")");
  ASSERT_FALSE(bool(Bad));
  llvm::consumeError(Bad.takeError());
}

TEST_P(LinuxKernelExecution, DriverRegistrationPublishesUARTState) {
  checkSerial();
}
TEST_P(LinuxI386Execution, DriverRegistrationPublishesUARTState) {
  checkSerial();
}

void LinuxKernelExecution::checkSerial() {
  const std::string Registration =
      R"(,"driver_registrations":[{"uart_driver":"sample","driver_name":"uart-demo",)"
      R"("dev_name":"ttyTest","major":0,"minor":0,"nr":32,)";
  auto Entry = [](unsigned Mode) {
    return R"(,"symbol":"guest_serial","arguments":[)" + std::to_string(Mode) +
           "]";
  };
  for (const char *File : {"uart-O0.ko", "uart-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 8; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Scene = create(
          File,
          Entry(Mode) + Registration +
              (Mode == 8
                   ? R"("errno":12}])"
                   : R"("state":"0x35000000","tty_driver":"0x35100000","errno":0}])"));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      auto E = llvm::cantFail(Run.run());
      if (Mode && Mode != 8) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        EXPECT_NE(E.Diagnostic.find(Mode == 7 ? "no matching active driver"
                                              : "uart_driver"),
                  std::string::npos)
            << E.Diagnostic;
        continue;
      }
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      auto *O = Snapshot.getAsObject();
      EXPECT_EQ(O->getString("return_value"), Mode ? "0x7" : "0x2A");
      auto *D = O->getObject("driver_registrations");
      ASSERT_TRUE(D);
      EXPECT_EQ(D->getString("active"), "0x0");
      auto *Row = D->getArray("records")->front().getAsObject();
      EXPECT_EQ(Row->getString("uart_driver"), "sample");
      EXPECT_EQ(Row->getInteger("nr"), 32);
      EXPECT_EQ(Row->getString("status"), Mode ? "failed" : "released");
      const bool Small = GetParam().ISA == GuestArchitecture::X86;
      auto Addr = symbol(Run, "sample") + (Small ? 28 : 48);
      EXPECT_EQ(word(Run, Addr), 0u);
      EXPECT_EQ(word(Run, Addr + (Small ? 4 : 8)), 0u);
    }
  }
  for (auto Tail : {R"("state":16,"tty_driver":16,"errno":0}])",
                    R"("state":16,"tty_driver":24,"errno":12}])",
                    R"("state":16,"errno":0}])"}) {
    auto Bad = create("uart-O2.ko", Entry(0) + Registration + Tail);
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationDeletesDeviceBeforePut) {
  checkPlatformDelete();
}
TEST_P(LinuxI386Execution, DriverRegistrationDeletesDeviceBeforePut) {
  checkPlatformDelete();
}

void LinuxKernelExecution::checkPlatformDelete() {
  for (unsigned Mode = 0; Mode <= 4; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = create(
        "platform-O2.ko",
        R"(,"symbol":"guest_delete_platform","arguments":[)" +
            std::to_string(Mode) +
            R"(],"driver_registrations":[{"platform_device":"sensor","id":1,"name_pointer":true}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    if (Mode) {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find("platform"), std::string::npos)
          << E.Diagnostic;
      continue;
    }
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *O = Snapshot.getAsObject();
    EXPECT_EQ(O->getString("return_value"), "0x2A");
    auto *Row = O->getObject("driver_registrations")
                    ->getArray("records")
                    ->front()
                    .getAsObject();
    EXPECT_EQ(Row->getBoolean("deleted"), true);
    EXPECT_EQ(Row->getString("status"), "released");
    uint64_t Handle = 0;
    ASSERT_FALSE(Row->getString("device").value_or("").getAsInteger(0, Handle));
    auto Data = Scene->Run->readMemory(Handle, 1);
    ASSERT_FALSE(bool(Data));
    llvm::consumeError(Data.takeError());
  }
}

TEST_P(LinuxKernelExecution, EmptyHashTablesRequireIntactGuestState) {
  for (auto File : {"rhashtable-O0.ko", "rhashtable-O2.ko"}) {
    for (unsigned Mode = 0; Mode <= 10; ++Mode) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_table","arguments":[)";
      Fields += std::to_string(Mode);
      Fields += R"(],"heap":{"size":4096,"fill":165})";
      if (Mode != 9)
        Fields += R"(,"random_bytes_hex":"11223344")";
      Fields += R"(,"driver_registrations":[{"rhashtable":")";
      Fields += Mode == 6 ? "extra" : Mode == 7 ? "legacy_table" : "cells";
      Fields += R"(","params":")";
      Fields += Mode == 3 || Mode == 8 ? "unsupported" : "fixed";
      Fields += R"(","hash_function":"0x4D003000","resize_function":")";
      Fields += Mode == 10 ? "0x60000000" : "0x4D004000";
      Fields += R"(","work_size":)";
      Fields += Mode == 7 ? "48" : "32";
      Fields += Mode == 6 ? R"(,"work_shift":21}])" : R"(,"work_shift":5}])";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &D = *Root.getObject("driver_registrations");
      auto &Row = *D.getArray("records")->front().getAsObject();
      auto &Heap = *Root.getObject("heap");
      bool Active = Mode == 1 || Mode == 2 || Mode == 5;
      EXPECT_EQ(Heap.getString("live"), Active ? "0x1" : "0x0");
      EXPECT_EQ(D.getString("active"), Active ? "0x1" : "0x0");
      if (Mode != 0 && Mode != 6 && Mode != 7) {
        constexpr const char *Diagnostics[] = {
            "",
            "unchanged empty rhashtable buckets",
            "unchanged empty rhashtable",
            "unsupported rhashtable parameters",
            "no matching active rhashtable",
            "allocator",
            "",
            "",
            "object or parameters mismatch",
            "four random bytes",
            "aliases guest memory"};
        ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Diagnostics[Mode]), std::string::npos)
            << Stop.Diagnostic;
        EXPECT_EQ(Row.getString("status"), Active      ? "active"
                                           : Mode == 4 ? "released"
                                                       : "pending");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      EXPECT_EQ(Heap.getString("allocations"), "0x1");
      EXPECT_EQ(Heap.getString("frees"), "0x1");
      EXPECT_EQ(Row.getString("status"), "released");
      EXPECT_EQ(Row.getInteger("release_order"), 1);
      EXPECT_EQ(Row.getInteger("size"), Mode == 6   ? 152
                                        : Mode == 7 ? 168
                                                    : 136);
      EXPECT_EQ(Row.getInteger("buckets"), 16);
      EXPECT_EQ(Row.getInteger("key_len"), 2);
      EXPECT_EQ(Row.getInteger("max_elems"), 128);
      EXPECT_EQ(Row.getString("hash_rnd"), "0x44332211");
    }
  }
}

TEST_P(LinuxKernelExecution, TraceReferencesConsumeOrderedEvents) {
  checkTraceReferences();
}
TEST_P(LinuxI386Execution, TraceReferencesConsumeOrderedEvents) {
  checkTraceReferences();
}

void LinuxKernelExecution::checkTraceReferences() {
  enum Mode {
    Legacy,
    Systems,
    NullList,
    Failed,
    WrongSystem,
    EventError,
    RepeatPut
  };
  for (auto File : {"trace-O0.ko", "trace-O2.ko"}) {
    for (auto M : {Legacy, Systems, NullList, Failed, WrongSystem, EventError,
                   RepeatPut}) {
      SCOPED_TRACE(File);
      SCOPED_TRACE(int(M));
      std::string Fields = R"(,"symbol":"guest_trace","arguments":[)";
      Fields += M == Legacy      ? "0"
                : M == NullList  ? "2"
                : M == RepeatPut ? "3"
                                 : "1";
      Fields += R"(],"driver_registrations":[{"trace_array":"demo",)";
      if (M != Legacy)
        Fields +=
            M == NullList ? R"("systems":null,)" : R"("systems":"guest",)";
      if (M == Failed)
        Fields += R"("instance":0}])";
      else {
        Fields += R"("instance":"0x4D001000","events":[{"system":")";
        Fields += M == WrongSystem ? "other" : "guest";
        Fields += R"(","enable":true,"errno":)";
        Fields += M == EventError ? "5" : "0";
        Fields +=
            R"(},{"system":"guest","event":"idle","enable":false,"errno":0}]}])";
      }
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &D = *Root.getObject("driver_registrations");
      auto &Row = *D.getArray("records")->front().getAsObject();
      EXPECT_EQ(D.getString("consumed"), "0x1");
      EXPECT_EQ(D.getString("active"), M == WrongSystem ? "0x1" : "0x0");
      EXPECT_EQ(Row.getString("status"), M == Failed        ? "failed"
                                         : M == WrongSystem ? "active"
                                                            : "released");
      EXPECT_EQ(bool(Row.get("systems")), M != Legacy);
      if (M == NullList)
        ASSERT_TRUE(Row.get("systems")->getAsNull().has_value());
      if (M != Failed) {
        auto *Events = Row.getArray("events");
        ASSERT_NE(Events, nullptr);
        ASSERT_EQ(Events->size(), 2u);
        EXPECT_EQ(Events->front().getAsObject()->getBoolean("consumed"),
                  M != WrongSystem);
        EXPECT_EQ(Events->back().getAsObject()->getBoolean("consumed"),
                  M != WrongSystem && M != EventError);
      }
      if (M == WrongSystem || M == RepeatPut) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(
                      M == WrongSystem ? "trace system mismatch"
                                       : "no matching active trace instance"),
                  std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      uint64_t Value = 0;
      ASSERT_FALSE(
          Root.getString("return_value").value_or("").getAsInteger(0, Value));
      EXPECT_EQ(int32_t(Value), M == Failed ? -12 : M == EventError ? -5 : 42);
      if (M != Failed)
        EXPECT_EQ(Row.getInteger("release_order"), 1);
    }
  }
}

TEST_P(LinuxKernelExecution, WarningsRequireExactTableAndCallSite) {
  checkKernelWarnings();
}
TEST_P(LinuxI386Execution, WarningsRequireExactTableAndCallSite) {
  checkKernelWarnings();
}

void LinuxKernelExecution::checkKernelWarnings() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  enum Mode {
    Continue,
    StopWarn,
    StopTaint,
    ChangedEntry,
    Unlisted,
    Fatal,
    WrongText
  };
  for (bool Static : {false, true}) {
    if (Static && !X64)
      continue;
    const char *File = Static ? "warnings-once.ko" : "warnings.ko";
    const char *Layout = Static ? "relative-format"
                         : I386 ? "absolute"
                                : "relative";
    for (Mode M : {Continue, StopWarn, StopTaint, ChangedEntry, Unlisted, Fatal,
                   WrongText}) {
      if (Static && (M == Unlisted || M == Fatal))
        continue;
      SCOPED_TRACE(File);
      SCOPED_TRACE(int(M));
      std::string Fields = R"(,"symbol":")";
      Fields += M == Unlisted ? "guest_unlisted" : "init_module";
      Fields += R"(","driver_policy":{"taint":{"initial":0,"panic_on_taint":)";
      Fields += M == StopTaint ? "512" : "0";
      Fields += R"(}},"kernel_warnings":{"layout":")";
      Fields += Layout;
      Fields += R"(","panic_on_warn":)";
      Fields += M == StopWarn ? "true" : "false";
      Fields += R"(,"sites":[{"file":"drivers/guest/example.c",)";
      Fields +=
          M == Fatal ? R"("offset":12,"line":43,)" : R"("offset":0,"line":42,)";
      Fields += M == WrongText
                    ? R"("message":"other"}]})"
                    : R"("message":"Example device unavailable\n"}]})";
      auto Scene =
          create(File, Fields,
                 R"({"pause_stages":["loaded"],"instruction_quantum":1})");
      if (M == Fatal || (M == WrongText && Static)) {
        ASSERT_FALSE(bool(Scene));
        EXPECT_NE(llvm::toString(Scene.takeError())
                      .find(M == Fatal ? "line or flags mismatch"
                                       : "literal mismatch"),
                  std::string::npos);
        continue;
      }
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &R = *Scene->Run;
      ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
      auto Initial = report(*Scene);
      auto *Warnings = Initial.getAsObject()->getObject("kernel_warnings");
      ASSERT_NE(Warnings, nullptr);
      auto *Sites = Warnings->getArray("sites");
      ASSERT_NE(Sites, nullptr);
      ASSERT_EQ(Sites->size(), 1u);
      auto &Site = *Sites->front().getAsObject();
      EXPECT_EQ(Site.getString("reported"), "0x0");
      uint64_t Address, PC;
      ASSERT_FALSE(
          Site.getString("address").value_or("").getAsInteger(0, Address));
      ASSERT_FALSE(Site.getString("pc").value_or("").getAsInteger(0, PC));
      const auto Size = Static                                         ? 5
                        : GetParam().ISA == GuestArchitecture::AArch64 ? 4
                                                                       : 2;
      auto Code = llvm::cantFail(R.readMemory(PC, Size));
      if (M == ChangedEntry)
        ASSERT_EQ(
            llvm::toString(R.writeMemory(Address + (Static ? 14 : 10), {0, 0})),
            "");
      ASSERT_EQ(llvm::toString(R.resume()), "");
      auto Stop = llvm::cantFail(R.run());
      auto Final = report(*Scene);
      auto &Root = *Final.getAsObject();
      auto &W = *Root.getObject("kernel_warnings");
      auto &Item = *W.getArray("sites")->front().getAsObject();
      auto &T = *Root.getObject("driver_policy")->getObject("taint");
      if (M == ChangedEntry || M == Unlisted || M == WrongText) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        const char *Why = M == Unlisted    ? "unregistered module warning call"
                          : M == WrongText ? "literal mismatch"
                                           : "line or flags mismatch";
        EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos)
            << Stop.Diagnostic;
        EXPECT_EQ(Item.getString("reported"), "0x0");
        EXPECT_EQ(T.getString("mask"), "0x0");
        EXPECT_FALSE(Root.get("printk"));
        continue;
      }
      EXPECT_EQ(Item.getString("reported"), "0x1");
      EXPECT_EQ(Item.getString("suppressed"),
                Static && M == Continue ? "0x1" : "0x0");
      EXPECT_EQ(T.getString("mask"), M == StopWarn ? "0x0" : "0x200");
      EXPECT_EQ(T.getBoolean("panicked"), M == StopTaint);
      EXPECT_EQ(W.getBoolean("panicked"), M == StopWarn);
      auto *Log = Root.getArray("printk");
      ASSERT_NE(Log, nullptr);
      ASSERT_EQ(Log->size(), 1u);
      EXPECT_EQ(Log->front().getAsObject()->getInteger("level"), 4);
      EXPECT_EQ(Log->front().getAsObject()->getString("text"),
                "Example device unavailable");
      if (M != Continue) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(M == StopWarn ? "panic_on_warn"
                                                     : "panic_on_taint"),
                  std::string::npos);
        continue;
      }
      EXPECT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), "0x200");
      EXPECT_EQ(llvm::cantFail(R.readMemory(PC, Size)), Code);
    }
  }
}

TEST_P(LinuxKernelExecution, TaintStateIsLocalAndHonorsPanicMask) {
  checkTaint();
}
TEST_P(LinuxI386Execution, TaintStateIsLocalAndHonorsPanicMask) {
  checkTaint();
}

void LinuxKernelExecution::checkTaint() {
  const std::string Entry = R"(,"symbol":"guest_taint","arguments":[)";
  const std::string Policy =
      R"(],"driver_policy":{"taint":{"initial":"0x1000","panic_on_taint":)";
  for (auto File : {"drivers-O0.ko", "drivers-O2.ko"}) {
    for (auto Panic : {true, false}) {
      auto Scene = create(File, Entry + "0" + Policy + (Panic ? "4}}" : "0}}"));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &T = *Root.getObject("driver_policy")->getObject("taint");
      EXPECT_EQ(T.getString("mask"), "0x1004");
      EXPECT_EQ(T.getBoolean("panicked"), Panic);
      EXPECT_EQ(Root.getObject("kernel_calls")->getString("add_taint"),
                Panic ? "0x1" : "0x2");
      if (Panic) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find("panic_on_taint"), std::string::npos);
      } else {
        EXPECT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(Root.getString("return_value"), "0x2A");
      }
    }
  }
  const char *ReasonText[] = {"driver_policy.taint", "LOCKDEP_STILL_OK",
                              "unsupported taint flag"};
  for (unsigned I = 0; I < 3; ++I) {
    auto Scene = create("drivers-O2.ko",
                        Entry + std::to_string(I) + (I ? Policy + "0}}" : "]"));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(ReasonText[I]), std::string::npos)
        << Stop.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyLockdownChecksAreGuestOnly) {
  checkLockdown();
}
TEST_P(LinuxI386Execution, DriverPolicyLockdownChecksAreGuestOnly) {
  checkLockdown();
}

void LinuxKernelExecution::checkLockdown() {
  const std::string Start =
      R"(,"symbol":"guest_observed_check","import_kinds":{"param_ops_int":"opaque",)"
      R"("param_ops_ulong":"opaque","param_ops_bool":"opaque","param_ops_byte":"opaque",)"
      R"("param_ops_short":"opaque","param_array_ops":"opaque"},)"
      R"("module_parameters":[{"name":"hw","storage":"enabled","type":"byte","value":5}])";
  const std::string Policy = R"(,"driver_policy":{"lockdown":)";
  for (auto File : {"module_params-O0.ko", "module_params-O2.ko"}) {
    SCOPED_TRACE(File);
    for (auto ReasonCode : {2, 3}) {
      auto Scene = create(
          File, Start + Policy +
                    R"({"dev_mem":-1,"module_parameters":0}},"arguments":[)" +
                    std::to_string(ReasonCode) + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      const auto *P = O.getObject("driver_policy");
      ASSERT_TRUE(P);
      const auto *Checks = P->getObject("lockdown_checks");
      ASSERT_TRUE(Checks);
      EXPECT_EQ(Checks->getString("module_parameters"), "0x1");
      EXPECT_EQ(Checks->getString("dev_mem"), ReasonCode == 2 ? "0x1" : "0x0");
      auto *Rows = O.getArray("module_parameters");
      ASSERT_TRUE(Rows);
      EXPECT_EQ(Rows->front().getAsObject()->getBoolean("hardware"), true);
      if (ReasonCode == 2) {
        ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
      } else {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        EXPECT_NE(E.Diagnostic.find("security_locked_down"), std::string::npos);
      }
    }
    for (auto *Bad :
         {R"({"dev_mem":0})", R"({"module_parameters":-1})",
          R"({"module_parameters":true})", R"({"module_parameters":1})",
          R"({"unknown":0})", "{}", "null"}) {
      auto Scene = create(File, Start + Policy + Bad + "}");
      ASSERT_FALSE(bool(Scene)) << Bad;
      EXPECT_NE(llvm::toString(Scene.takeError()).find("lockdown"),
                std::string::npos);
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksTargetFabricTemplates) {
  checkTargetFabrics();
}
TEST_P(LinuxI386Execution, DriverRegistrationChecksTargetFabricTemplates) {
  checkTargetFabrics();
}

void LinuxKernelExecution::checkTargetFabrics() {
  for (auto File : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 5; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_target_fabrics","arguments":[)" +
                           std::to_string(Mode) +
                           R"(],"driver_registrations":[{"target_fabric":")";
      Fields += Mode == 2 ? "bad_fabric" : "fabric";
      Fields += R"(","name":"demo","errno":0},)";
      if (Mode == 3)
        Fields += R"({"target_fabric":"copy_fabric","name":"demo","errno":0})";
      else {
        Fields += R"({"target_fabric":"alt_fabric","name":")";
        Fields += Mode == 4 ? "wrong" : "demo_v";
        Fields += Mode == 5 ? R"(","errno":)" : R"(","alias":"virt","errno":)";
        Fields += Mode == 1 ? "12}" : "0}";
      }
      auto Scene = create(File, Fields + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      if (Mode >= 2) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        EXPECT_NE(E.Diagnostic.find("target_fabric"), std::string::npos);
        EXPECT_EQ(D->getString("consumed"), Mode == 2 ? "0x0" : "0x1");
        continue;
      }
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(D->getString("active"), "0x0");
      auto &Rows = *D->getArray("records");
      EXPECT_EQ(Rows[0].getAsObject()->getInteger("release_order"),
                Mode == 1 ? 1 : 2);
      EXPECT_EQ(Rows[1].getAsObject()->getString("status"),
                Mode == 1 ? "failed" : "released");
      EXPECT_EQ(Rows[1].getAsObject()->getString("alias"), "virt");
    }
  }
}

TEST_P(LinuxKernelExecution, IRQActionsRetainCallbacksAndReleaseKeys) {
  checkIRQActions();
}
TEST_P(LinuxI386Execution, IRQActionsRetainCallbacksAndReleaseKeys) {
  checkIRQActions();
}

void LinuxKernelExecution::checkIRQActions() {
  auto Create = [&](const char *File, unsigned Mode, unsigned FirstError = 0,
                    unsigned SecondError = 0) {
    std::string Fields = R"(,"symbol":"guest_irq_action","arguments":[)";
    Fields += std::to_string(Mode) + R"(],"driver_registrations":[)";
    Fields +=
        R"({"irq_action":"sensor","irq":17,"handler":"status_irq",)"
        R"("thread_fn":"sample_irq","flags":8321,"dev_id_symbol":"cookie","errno":)";
    Fields += std::to_string(FirstError) + "}";
    if (!FirstError) {
      Fields += R"(,{"irq_action":"second","irq":17,"thread_fn":"sample_irq",)"
                R"("device":"0x41000400","flags":)";
      Fields += Mode == 8 ? "8322" : "8321";
      Fields += Mode == 9 ? R"(,"dev_id_symbol":"cookie")"
                          : R"(,"dev_id":"0x42000400")";
      Fields += R"(,"errno":)" + std::to_string(SecondError) + "}";
    }
    return create(File, Fields + "]");
  };
  for (auto File : {"irq_action-O0.ko", "irq_action-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Error : {0u, 12u, 16u}) {
      SCOPED_TRACE(Error);
      auto Scene =
          Create(File, 0, Error == 16 ? Error : 0, Error == 12 ? Error : 0);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      const auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), Error == 16   ? "0x3"
                                                : Error == 12 ? "0x5"
                                                              : "0x2A");
      const auto &Drivers = *Root.getObject("driver_registrations");
      EXPECT_EQ(Drivers.getString("active"), "0x0");
      const auto &Rows = *Drivers.getArray("records");
      ASSERT_EQ(Rows.size(), Error == 16 ? 1u : 2u);
      const auto &First = *Rows.front().getAsObject();
      EXPECT_EQ(First.getString("status"), Error == 16 ? "failed" : "released");
      EXPECT_EQ(First.getString("handler_address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "status_irq")));
      EXPECT_EQ(First.getString("dev_id"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "cookie")));
      EXPECT_EQ(First.getString("name_address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "primary_name")));
      if (Error == 16)
        continue;
      EXPECT_EQ(First.getInteger("release_order"), Error ? 1 : 2);
      const auto &Second = *Rows.back().getAsObject();
      EXPECT_EQ(Second.getString("status"), Error ? "failed" : "released");
      EXPECT_EQ(Second.getString("device"), "0x41000400");
      EXPECT_FALSE(Second.get("handler"));
      EXPECT_EQ(Second.getString("thread_fn_address"),
                First.getString("thread_fn_address"));
      if (!Error)
        EXPECT_EQ(Second.getInteger("release_order"), 1);
    }
  }
  const char *Errors[] = {"",
                          "callback mismatch",
                          "flags or dev_id mismatch",
                          "name mismatch",
                          "no matching active",
                          "flags or dev_id mismatch",
                          "no matching active",
                          "no matching active",
                          "incompatible active",
                          "incompatible active"};
  for (unsigned Mode = 1; Mode < std::size(Errors); ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = Create("irq_action-O2.ko", Mode);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Errors[Mode]), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &Drivers =
        *Snapshot.getAsObject()->getObject("driver_registrations");
    EXPECT_EQ(Drivers.getString("active"), Mode < 4    ? "0x0"
                                           : Mode == 6 ? "0x2"
                                                       : "0x1");
  }
}

TEST_P(LinuxKernelExecution, IRQHierarchyRetainsNodeAndPrivateData) {
  checkIRQDomains();
}
TEST_P(LinuxI386Execution, IRQHierarchyRetainsNodeAndPrivateData) {
  checkIRQDomains();
}

void LinuxKernelExecution::checkIRQDomains() {
  auto Create = [&](const char *File, unsigned Mode, bool Allocate = true,
                    bool Hierarchy = true) {
    std::string Fields = R"(,"symbol":"guest_irq_domain","arguments":[)";
    Fields += std::to_string(Mode) +
              R"(],"heap":{"size":4096,"fill":165},"driver_registrations":[)";
    Fields += R"({"irq_fwnode":"vector","node":)";
    if (!Allocate)
      return create(File, Fields + "0}]");
    Fields += R"("0x4D001000"},{"acpi_irq_domain":")";
    Fields += Mode == 8 ? "extended_ops" : "vector_ops";
    Fields +=
        R"(","size":96,"host_size":64,"alloc":"give_irq","free":"drop_irq","activate":"enable_irq_line","node":"0x4D001000","domain":)";
    return create(File, Fields + (Hierarchy ? R"("0x4D002000"}])" : "0}]"));
  };
  for (auto File : {"irq_domain-O0.ko", "irq_domain-O2.ko"}) {
    for (unsigned Mode : {0u, 8u, 9u, 10u}) {
      SCOPED_TRACE(Mode);
      auto Scene = Create(File, Mode, Mode != 10, Mode != 9);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      EXPECT_EQ(Root.getString("return_value"), Mode == 10  ? "0x3"
                                                : Mode == 9 ? "0x5"
                                                            : "0x2A");
      EXPECT_EQ(Root.getObject("heap")->getString("live"), "0x0");
      const auto &D = *Root.getObject("driver_registrations");
      EXPECT_EQ(D.getString("active"), "0x0");
      auto &Rows = *D.getArray("records");
      ASSERT_EQ(Rows.size(), Mode == 10 ? 1u : 2u);
      const auto &Node = *Rows.front().getAsObject();
      EXPECT_EQ(Node.getString("status"), Mode == 10 ? "failed" : "released");
      if (Mode == 10)
        continue;
      EXPECT_EQ(Node.getInteger("release_order"), Mode == 9 ? 1 : 2);
      const auto &Domain = *Rows.back().getAsObject();
      EXPECT_EQ(Domain.getString("status"), Mode == 9 ? "failed" : "released");
      EXPECT_EQ(Domain.getString("host_data"), "0x60000000");
      EXPECT_EQ(Domain.getString("node"), Node.getString("node"));
      EXPECT_EQ(Domain.getString("activate_address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "enable_irq_line")));
    }
  }
  const char *Errors[] = {"",
                          "named irq_fwnode",
                          "name mismatch",
                          "expected live IRQ",
                          "ops mismatch",
                          "still in use",
                          "original device",
                          "no matching active IRQ"};
  for (unsigned I = 1; I < std::size(Errors); ++I) {
    SCOPED_TRACE(I);
    auto Scene = Create("irq_domain-O2.ko", I);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Errors[I]), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getObject("heap")->getString("live"), "0x1");
    EXPECT_EQ(Root.getObject("driver_registrations")->getString("active"),
              I <= 2             ? "0x0"
              : I == 5 || I == 6 ? "0x2"
                                 : "0x1");
  }
}

TEST_P(LinuxKernelExecution, TimersRelinkAtFrozenJiffies) { checkTimerWheel(); }
TEST_P(LinuxI386Execution, TimersRelinkAtFrozenJiffies) { checkTimerWheel(); }

TEST_P(LinuxKernelExecution, RoundsGuestJiffies) { checkRoundedJiffies(); }
TEST_P(LinuxI386Execution, RoundsGuestJiffies) { checkRoundedJiffies(); }

void LinuxKernelExecution::checkRoundedJiffies() {
  // HZ / 4 truncates to 62. A rounded absolute deadline must be in
  // the future, even when the guest unsigned long wraps at 32 bits.
  const struct {
    unsigned Op, Value, Result;
    bool Wrap;
  } Checks[] = {
      {0, 1250, 1250, false}, {1, 1250, 1500, false}, {0, 1311, 1250, false},
      {0, 1312, 1500, false}, {0, 1020, 1020, false}, {2, 250, 247, false},
      {3, 250, 497, false},   {2, 15, 10, true},      {3, 15, 260, true}};
  for (auto File : {"timers-O0.ko", "timers-O2.ko"}) {
    SCOPED_TRACE(File);
    for (const auto &C : Checks) {
      std::string F = R"(,"symbol":"guest_round","arguments":[)";
      F += std::to_string(C.Op) + "," + std::to_string(C.Value);
      F += R"(],"tick_hz":250,"jiffies":)";
      F += C.Wrap ? R"("0xfffffffffffffff6")" : "1003";
      SCOPED_TRACE(F);
      auto Scene = create(File, F);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      auto Snapshot = report(*Scene);
      EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"),
                "0x" + llvm::utohexstr(C.Result));
    }
  }
  const std::string Call = R"(,"symbol":"guest_round","arguments":[0,1250])";
  // The fixture also references the jiffies variable directly. A declared
  // data page satisfies the relocation but supplies no clock observation.
  auto Unlinked = create("timers-O2.ko", Call + R"(,"tick_hz":250)");
  ASSERT_FALSE(bool(Unlinked));
  EXPECT_NE(llvm::toString(Unlinked.takeError())
                .find("unresolved module data reference: jiffies"),
            std::string::npos);
  for (auto Observation :
       {R"(,"jiffies":1003)",
        R"(,"tick_hz":250,"import_data":{"jiffies":{"size":4096}})"}) {
    auto Scene = create("timers-O2.ko", Call + Observation);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(End.State, ExecutionRunState::Failed);
    EXPECT_NE(End.Diagnostic.find("requires tick_hz and jiffies"),
              std::string::npos)
        << End.Diagnostic;
  }
}

void LinuxKernelExecution::checkTimerWheel() {
  const unsigned W = GetParam().ISA == GuestArchitecture::X86 ? 4 : 8;
  const std::string Items =
      R"([{"timer":"first","function":"fire","initial":"zero"},)"
      R"({"timer":"second","function":"fire","initial":"static"},)"
      R"({"timer":"third","function":"fire","initial":"zero"},)"
      R"({"timer":"fourth","function":"fire","initial":"static"}])";
  const std::string Fields =
      R"(,"jiffies":"0xfffffffffffffff0","module_timers":{"poison_delta":0,"items":)" +
      Items + "}";
  for (auto File : {"timers-O0.ko", "timers-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene =
        create(File, Fields + R"(,"symbol":"init_module","cleanup":true)",
               R"({"pause_stages":["loaded","returned","cleaned"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto E = llvm::cantFail(R.run());
    ASSERT_EQ(E.Stage, "loaded") << E.Diagnostic;
    uint64_t A = symbol(R, "first"), B = symbol(R, "second"),
             C = symbol(R, "third"), D = symbol(R, "fourth");
    const uint64_t Fire = symbol(R, "fire");
    EXPECT_EQ(word(R, A + 3 * W), 0u);
    EXPECT_EQ(word(R, B), 0x300u);
    EXPECT_EQ(word(R, B + 3 * W), Fire);
    auto Snapshot = report(*Scene);
    auto *Timers = Snapshot.getAsObject()->getObject("module_timers");
    ASSERT_TRUE(Timers);
    EXPECT_EQ(Timers->getString("pending"), "0x0");
    EXPECT_EQ(Timers->getInteger("size"), 5 * W);
    uint64_t Base;
    ASSERT_FALSE(
        Timers->getString("bucket_base").value_or("").getAsInteger(0, Base));
    ASSERT_EQ(llvm::toString(R.resume()), "");
    E = llvm::cantFail(R.run());
    ASSERT_EQ(E.Stage, "returned") << E.Diagnostic;
    Snapshot = report(*Scene);
    ASSERT_EQ(Snapshot.getAsObject()->getInteger("init_status"), 0);
    Timers = Snapshot.getAsObject()->getObject("module_timers");
    ASSERT_TRUE(Timers);
    EXPECT_EQ(Timers->getString("pending"), "0x4");
    // A 32- or 64-bit wrap leaves expiry 234 or 734. The respective
    // levels are 1 and 2, each rounded to its next granule.
    const uint64_t Early = Base + 94 * W, Late = Base + 140 * W;
    EXPECT_EQ(word(R, Early), C);
    EXPECT_EQ(word(R, Late), B);
    EXPECT_EQ(word(R, C), A);
    EXPECT_EQ(word(R, C + W), Early);
    EXPECT_EQ(word(R, A + W), C);
    EXPECT_EQ(word(R, B), D);
    EXPECT_EQ(word(R, B + W), Late);
    EXPECT_EQ(word(R, D + W), B);
    EXPECT_EQ(word(R, A + 2 * W), 234u);
    EXPECT_EQ(word(R, B + 2 * W), 734u);
    EXPECT_EQ(word(R, A + 4 * W), 94u << 22);
    EXPECT_EQ(word(R, B + 4 * W), 140u << 22);
    ASSERT_EQ(llvm::toString(R.resume()), "");
    E = llvm::cantFail(R.run());
    ASSERT_EQ(E.Stage, "cleaned") << E.Diagnostic;
    EXPECT_EQ(word(R, symbol(R, "cleanup_status")), 42u);
    EXPECT_EQ(word(R, symbol(R, "callbacks")), 0u);
    for (auto Addr : {A, B, C, D}) {
      EXPECT_EQ(word(R, Addr), 0x122u);
      EXPECT_EQ(word(R, Addr + W), 0u);
      EXPECT_EQ(word(R, Addr + 3 * W), Addr == D ? 0u : Fire);
    }
    EXPECT_EQ(word(R, Early), 0u);
    EXPECT_EQ(word(R, Late), 0u);
    Snapshot = report(*Scene);
    Timers = Snapshot.getAsObject()->getObject("module_timers");
    ASSERT_TRUE(Timers);
    EXPECT_EQ(Timers->getString("pending"), "0x0");
    ASSERT_EQ(llvm::toString(R.resume()), "");
    EXPECT_EQ(llvm::cantFail(R.run()).Reason, Reason::Completed);
  }
  const char *Reasons[] = {"",
                           "inactive timer",
                           "declared function",
                           "zero flags",
                           "unexpected timer_list",
                           "unexpected timer_list",
                           "timer bucket head",
                           "wheel horizon"};
  for (unsigned I = 1; I < std::size(Reasons); ++I) {
    SCOPED_TRACE(I);
    auto Scene =
        create("timers-O2.ko",
               Fields + R"(,"symbol":"guest_timer_error","arguments":[)" +
                   std::to_string(I) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto E = llvm::cantFail(R.run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Reasons[I]), std::string::npos) << E.Diagnostic;
    if (I >= 5) {
      uint64_t A = symbol(R, "first"), B = symbol(R, "second"),
               C = symbol(R, "third");
      EXPECT_EQ(word(R, C), B);
      EXPECT_EQ(word(R, B), A);
      EXPECT_EQ(word(R, B + W), C);
      EXPECT_EQ(word(R, B + 2 * W), 235u);
      EXPECT_EQ(word(R, B + 4 * W), 94u << 22);
    }
  }
  for (
      const auto &Suffix :
      {R"(,"module_timers":{"poison_delta":0,"items":)" + Items + "}",
       R"(,"jiffies":0,"module_timers":{"poison_delta":0,"size":24,"items":)" +
           Items + "}",
       R"(,"jiffies":0,"module_timers":{"poison_delta":1,"items":)" + Items +
           "}",
       Fields +
           R"(,"driver_policy":{"idle_timers":[{"symbol":"first","offset":0,"size":)" +
           std::to_string(5 * W) + "}]}"}) {
    auto Scene = create("timers-O2.ko", R"(,"symbol":"init_module")" + Suffix);
    EXPECT_FALSE(bool(Scene));
    if (!Scene)
      llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, ModuleParametersBindBeforeEntry) {
  checkModuleParameters();
}
TEST_P(LinuxI386Execution, ModuleParametersBindBeforeEntry) {
  checkModuleParameters();
}

void LinuxKernelExecution::checkModuleParameters() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string Imports =
      R"(,"import_kinds":{"param_ops_int":"opaque","param_ops_ulong":"opaque",)"
      R"("param_ops_bool":"opaque","param_ops_byte":"opaque",)"
      R"("param_ops_short":"opaque","param_array_ops":"opaque"})";
  const std::string Entry =
      R"(,"symbol":"guest_parameters")" + Imports + R"(,"module_parameters":)";
  const std::string Max = Small ? "0xffffffff" : "0xffffffffffffffff";
  const std::string Values =
      R"([{"name":"port","type":"ulong","values":[768,")" + Max +
      R"("],"count":"used"},{"name":"irq","type":"int","values":[-3]},)"
      R"({"name":"limit","type":"short","storage":"threshold","value":-12},)"
      R"({"name":"quiet","type":"bool","value":true},)"
      R"({"name":"enabled","type":"byte","value":255}])";
  for (auto File : {"module_params-O0.ko", "module_params-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(File, Entry + Values, R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto Loaded = llvm::cantFail(R.run());
    ASSERT_EQ(Loaded.Reason, Reason::Stage) << Loaded.Diagnostic;
    const uint64_t Ports = symbol(R, "port");
    const unsigned W = Small ? 4 : 8;
    EXPECT_EQ(word(R, Ports), 768u);
    EXPECT_EQ(word(R, Ports + W), Small ? UINT32_MAX : UINT64_MAX);
    EXPECT_EQ(word(R, Ports + 2 * W), 33u);
    auto Count = llvm::cantFail(R.readMemory(symbol(R, "used"), 4));
    EXPECT_EQ(llvm::support::endian::read32le(Count.data()), 2u);
    auto IRQ = llvm::cantFail(R.readMemory(symbol(R, "irq"), 8));
    EXPECT_EQ(llvm::support::endian::read32le(IRQ.data()), uint32_t(-3));
    EXPECT_EQ(llvm::support::endian::read32le(IRQ.data() + 4), 7u);
    auto Snapshot = report(*Scene);
    auto *Rows = Snapshot.getAsObject()->getArray("module_parameters");
    ASSERT_TRUE(Rows);
    ASSERT_EQ(Rows->size(), 5u);
    auto &Row = *Rows->front().getAsObject();
    EXPECT_EQ(Row.getString("name"), "port");
    EXPECT_EQ(Row.getInteger("capacity"), 3);
    EXPECT_EQ(Row.getInteger("elements"), 2);
    EXPECT_EQ(Row.getInteger("width"), W);
    EXPECT_EQ((*Rows)[2].getAsObject()->getString("bytes_hex"), "f4ff");
    ASSERT_EQ(llvm::toString(R.resume()), "");
    auto E = llvm::cantFail(R.run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    EXPECT_EQ(report(*Scene).getAsObject()->getString("return_value"), "0x2A");
  }

  for (
      auto *Bad :
      {"[]", R"([{"name":"quiet","type":"bool","value":1}])",
       R"([{"name":"enabled","type":"byte","value":256}])",
       R"([{"name":"enabled","type":"byte","value":1,"values":[1]}])",
       R"([{"name":"port","type":"ulong","values":[]}])",
       R"([{"name":"port","type":"ulong","values":[1]}])",
       R"([{"name":"port","type":"ulong","values":[1],"count":"irq"}])",
       R"([{"name":"irq","type":"int","values":[1,2,3]}])",
       R"([{"name":"irq","type":"int","values":[1],"count":"used"}])",
       R"([{"name":"irq","type":"short","values":[1]}])",
       R"([{"name":"quiet","type":"byte","value":1}])",
       R"([{"name":"enabled","type":"byte","storage":"quiet","value":1}])",
       R"([{"name":"limit","type":"short","storage":"threshold","value":-32769}])",
       R"([{"name":"fixed","type":"byte","value":1}])",
       R"([{"name":"flagged","type":"byte","storage":"enabled","value":1}])",
       R"([{"name":"foreign","type":"byte","storage":"enabled","value":1}])",
       R"([{"name":"enabled","type":"byte","value":1},{"name":"alias","storage":"enabled","type":"byte","value":2}])",
       R"([{"name":"enabled","type":"byte","value":1},{"name":"enabled","type":"byte","value":2}])"}) {
    auto Scene = create("module_params-O2.ko", Entry + Bad);
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationEmptyDeviceWalk) {
  checkEmptyDeviceWalk();
}
TEST_P(LinuxI386Execution, DriverRegistrationEmptyDeviceWalk) {
  checkEmptyDeviceWalk();
}

void LinuxKernelExecution::checkEmptyDeviceWalk() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string PCI =
      R"({"bus":"pci","driver":"controller","module_name":"guest_drivers")";
  const std::string Platform = R"({"bus":"platform","driver":"platform")";
  const std::string Warn = R"(,"unregister_after_error":"warn")";
  const std::string Walk =
      R"(,"device_walk":{"devices":"none","callback":"visit_device","device_driver_offset":)";
  const std::string Registration = R"(],"driver_registrations":[)";
  for (auto File : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 12; ++Mode) {
      SCOPED_TRACE(Mode);
      const bool Failure = Mode >= 6 && Mode != 10;
      std::string Fields = R"(,"symbol":"guest_driver_walk","arguments":[)" +
                           std::to_string(Mode) + Registration +
                           (Mode == 12 ? Platform : PCI);
      if (Failure)
        Fields += std::string(R"(,"errno":19)") + (Mode == 9 ? "" : Warn);
      else {
        Fields += R"(,"errno":0)";
        if (Mode != 10)
          Fields += Walk + (Small ? "4}" : "8}");
      }
      auto Scene = create(File, Fields + "}]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      auto Event = llvm::cantFail(Run.run());
      auto Snapshot = report(*Scene);
      auto *D = Snapshot.getAsObject()->getObject("driver_registrations");
      ASSERT_TRUE(D);
      auto &Row = *D->getArray("records")->front().getAsObject();
      if (Mode == 0 || Mode == 5 || Mode == 6 || Mode == 12) {
        EXPECT_EQ(Event.Reason, Reason::Completed) << Event.Diagnostic;
        EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
      } else {
        EXPECT_EQ(Event.State, ExecutionRunState::Failed) << Event.Diagnostic;
        EXPECT_NE(Event.Diagnostic.find(Failure ? "no matching active driver"
                                                : "driver_for_each_device"),
                  std::string::npos);
      }
      if (Failure) {
        EXPECT_EQ(Row.getString("status"), Mode == 11 ? "pending" : "failed");
        EXPECT_FALSE(Row.get("release_order"));
        EXPECT_EQ(D->getString("active"), "0x0");
        if (Mode == 9)
          EXPECT_FALSE(Row.get("unregister_warned"));
        else
          EXPECT_EQ(Row.getBoolean("unregister_warned"),
                    Mode == 6 || Mode == 7 || Mode == 12);
      } else if (Mode != 10) {
        auto *W = Row.getObject("device_walk");
        ASSERT_TRUE(W);
        EXPECT_EQ(W->getString("calls"), Mode == 5   ? "0x2"
                                         : Mode == 0 ? "0x1"
                                                     : "0x0");
        EXPECT_EQ(Row.getString("status"),
                  Mode == 0 || Mode == 4 || Mode == 5 ? "released" : "active");
      }
    }
  }
  for (const auto &Bad :
       {PCI + R"(,"errno":0)" + Warn,
        PCI + R"(,"errno":19,"unregister_after_error":"ignore")",
        PCI + R"(,"errno":19)" + Walk + "0}",
        PCI + R"(,"errno":0)" + Walk + "1}",
        PCI + R"(,"errno":0)" + Walk + "64}"}) {
    auto Scene =
        create("drivers-O2.ko",
               std::string(R"(,"symbol":"guest_driver_walk","arguments":[0)") +
                   Registration + Bad + "}]");
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyExplicitMissingSymbols) {
  checkMissingSymbols();
}
TEST_P(LinuxI386Execution, DriverPolicyExplicitMissingSymbols) {
  checkMissingSymbols();
}

void LinuxKernelExecution::checkMissingSymbols() {
  const std::string Entry =
      R"(,"symbol":"guest_optional_symbol","arguments":[)";
  const std::string Policy = R"(,"driver_policy":{"missing_symbols":)";
  const std::string Requests =
      R"(,"module_requests":[{"name":"symbol:optional_read","wait":true,"result":-2}])";
  for (auto File : {"modrequest-O0.ko", "modrequest-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 3; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields = Entry + std::to_string(Mode) + "]" + Requests;
      if (Mode != 3)
        Fields += Policy + R"(["optional_read"]})";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      if (!Mode) {
        EXPECT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
      } else {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        EXPECT_NE(E.Diagnostic.find("__symbol_get"), std::string::npos);
      }
      auto *R = O.getObject("module_requests");
      ASSERT_TRUE(R);
      EXPECT_EQ(R->getString("consumed"),
                Mode == 1 || Mode == 3 ? "0x0" : "0x1");
      if (Mode != 3) {
        auto *P = O.getObject("driver_policy");
        ASSERT_TRUE(P);
        auto *C = P->getObject("symbol_misses");
        ASSERT_TRUE(C);
        EXPECT_EQ(C->getString("optional_read"), !Mode       ? "0x2"
                                                 : Mode == 1 ? "0x0"
                                                             : "0x1");
      }
    }
  }
  for (auto *Bad : {"[]", R"([""])", R"(["same","same"])", R"(["x",12])"}) {
    auto Scene = create("modrequest-O2.ko", Entry + "0]" + Policy + Bad + "}");
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationPublishesSimpleLED) {
  checkSimpleLED();
}
TEST_P(LinuxI386Execution, DriverRegistrationPublishesSimpleLED) {
  checkSimpleLED();
}

void LinuxKernelExecution::checkSimpleLED() {
  const std::string Slot =
      R"({"led_trigger_simple":"trigger_slot","name":"test-tx","trigger":)";
  for (auto File : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 7; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_led","arguments":[)" +
                           std::to_string(Mode) +
                           R"(],"driver_registrations":[)" + Slot;
      Fields += Mode == 6   ? "0}"
                : Mode == 7 ? std::to_string(HeapBase) + "}"
                            : R"("0x32000000"})";
      if (Mode == 3)
        Fields +=
            R"(,{"led_trigger_simple":"other_slot","name":"test-tx","trigger":"0x32001000"})";
      Fields += "]";
      if (Mode == 7)
        Fields += R"(,"heap":{"size":4096,"fill":0})";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      auto Event = llvm::cantFail(Run.run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      if (Mode && Mode != 6) {
        EXPECT_EQ(Event.State, ExecutionRunState::Failed) << Event.Diagnostic;
        EXPECT_EQ(D->getString("consumed"),
                  Mode >= 3 && Mode <= 5 ? "0x1" : "0x0");
        if (Mode < 3 || Mode == 7)
          EXPECT_EQ(word(Run, symbol(Run, "trigger_slot")), 1u);
      } else {
        ASSERT_EQ(Event.Reason, Reason::Completed) << Event.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), Mode ? "0x0" : "0x32000000");
        EXPECT_EQ(D->getString("active"), "0x0");
        auto &Item = *D->getArray("records")->front().getAsObject();
        EXPECT_EQ(Item.getString("status"), Mode ? "failed" : "released");
        EXPECT_EQ(Item.getString("trigger"), O.getString("return_value"));
        EXPECT_EQ(Item.getString("name"), "test-tx");
        EXPECT_EQ(word(Run, symbol(Run, "trigger_slot")),
                  Mode ? 0u : 0x32000000u);
      }
    }
  }
}

TEST_P(LinuxKernelExecution, IdleUSBRequestTracksReferencesAndArray) {
  checkIdleUSBRequest();
}

TEST_P(LinuxI386Execution, IdleUSBRequestTracksReferencesAndArray) {
  checkIdleUSBRequest();
}

void LinuxKernelExecution::checkIdleUSBRequest() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const auto Sizes = I386 ? std::vector<unsigned>{132, 124}
                          : std::vector<unsigned>{184, 192, 216, 224};
  const unsigned Primary = Sizes.front();
  for (const char *File : {"urb-O0.ko", "urb-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Size : Sizes) {
      SCOPED_TRACE(Size);
      for (unsigned Mode = 0; Mode <= 8; ++Mode) {
        if (Size != Primary && Mode)
          continue;
        SCOPED_TRACE(Mode);
        auto Scene = create(
            File,
            R"(,"symbol":"guest_requests","arguments":[)" +
                std::to_string(Mode) + "," + std::to_string(Size) +
                R"(],"heap":{"size":4096,"fill":165},"usb_urb_size":)" +
                std::to_string(Size),
            (!Mode && Size == Primary)
                ? R"({"instruction_quantum":1,"actions_per_run":1,"limits":{"instructions":3000}})"
                : "{}");
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto &Run = *Scene->Run;
        bool Shared = false;
        for (;;) {
          auto E = llvm::cantFail(Run.run());
          if (E.Reason == Reason::Quantum) {
            auto Snapshot = report(*Scene);
            auto *Pool = Snapshot.getAsObject()->getObject("usb_urbs");
            ASSERT_TRUE(Pool);
            Shared |= Pool->getString("references") == "0x2";
            ASSERT_EQ(llvm::toString(Run.resume()), "");
            continue;
          }
          if (Mode && Mode != 8) {
            EXPECT_EQ(E.State, ExecutionRunState::Failed);
            if (Mode != 1)
              EXPECT_TRUE(E.Diagnostic.find("USB") != std::string::npos ||
                          E.Diagnostic.find("usb_init_urb") !=
                              std::string::npos)
                  << E.Diagnostic;
            break;
          }
          ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
          auto Snapshot = report(*Scene);
          auto *O = Snapshot.getAsObject();
          if (!Mode && Size == Primary)
            EXPECT_TRUE(Shared);
          EXPECT_EQ(O->getString("return_value"), Mode ? "0x7" : "0x2A");
          auto *Pool = O->getObject("usb_urbs");
          ASSERT_TRUE(Pool);
          EXPECT_EQ(Pool->getInteger("size"), Size);
          EXPECT_EQ(Pool->getString("references"), "0x0");
          EXPECT_EQ(Pool->getString("allocations"), Mode ? "0x0" : "0x1");
          EXPECT_EQ(Pool->getString("frees"), Mode ? "0x0" : "0x1");
          EXPECT_EQ(Pool->getString("failed"), Mode ? "0x1" : "0x0");
          EXPECT_EQ(O->getObject("heap")->getString("live"), "0x0");
          break;
        }
      }
    }
  }
  for (auto Bad :
       {I386 ? R"(,"usb_urb_size":132)" : R"(,"usb_urb_size":184)",
        I386 ? R"(,"usb_urb_size":184,"heap":{"size":4096,"fill":0})"
             : R"(,"usb_urb_size":132,"heap":{"size":4096,"fill":0})",
        R"(,"usb_urb_size":200,"heap":{"size":4096,"fill":0})"}) {
    auto Scene = create("urb-O2.ko", Bad);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, WorkerSwitchesTaskAndResumesItsOwnGate) {
  checkKernelThread();
}
TEST_P(LinuxI386Execution, WorkerSwitchesTaskAndResumesItsOwnGate) {
  checkKernelThread();
}

void LinuxKernelExecution::checkKernelThread() {
  const bool Arm = GetParam().ISA == GuestArchitecture::AArch64;
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string Parent =
      Arm ? R"(,"current_task":{"size":4096},"shadow_call_stack":true)"
      : Small
          ? ""
          : R"(,"per_cpu":{"size":4096,"bytes_hex":"00802211"},)"
            R"("import_data":{"const_current_task":{"size":8,"per_cpu_offset":0}})";
  const std::string Task = Arm ? R"(,"task":{"size":4096})" : "";
  const std::string Thread =
      R"(,"kernel_thread":{"function":"guest_threadfn",)"
      R"("name":"guest-test","node":-1,"data":"steps","errno":)";
  const std::string Schedule = Thread + "0" + Task + R"(,"stop_check":2})";
  const std::string Queue =
      Thread + "0" + Task +
      R"(,"stop_check":2,"wake_queue":"ready"},"spinlock_layout":"qspinlock",)"
      R"("waitqueue_abi":{"priority_flag":32,"wake_returns_count":false,"separate_exclusive":false})";
  auto Entry = [&](unsigned Mode) {
    return Parent + R"(,"symbol":"guest_thread","arguments":[)" +
           std::to_string(Mode) + "]";
  };
  for (const char *File : {"thread-O0.ko", "thread-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u}) {
      SCOPED_TRACE(Mode);
      const auto Fields = Entry(Mode) + (Mode == 7   ? Thread + "12}"
                                         : Mode == 2 ? Thread + "0" + Task + "}"
                                         : Mode == 3 ? Queue
                                                     : Schedule);
      auto Scene = create(
          File, Fields,
          Mode == 0
              ? R"({"instruction_quantum":1,"actions_per_run":1,"limits":{"instructions":2000}})"
              : "{}");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      bool InWorker = false, InCaller = false, Stopping = false;
      for (;;) {
        auto E = Run.run();
        ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
        auto Snapshot = report(*Scene);
        auto *O = Snapshot.getAsObject();
        auto *T = O->getObject("kernel_thread");
        ASSERT_TRUE(T);
        auto Phase = T->getString("state");
        if (E->Reason == Reason::Quantum) {
          InWorker |= Phase == "running";
          InCaller |= Phase == "paused";
          Stopping |= Phase == "stopping";
          ASSERT_EQ(llvm::toString(Run.resume()), "");
          continue;
        }
        if (Mode >= 4 && Mode <= 6) {
          EXPECT_EQ(E->State, ExecutionRunState::Failed);
          EXPECT_NE(E->Diagnostic.find(Mode == 6 ? "outside the worker"
                                                 : "live task"),
                    std::string::npos)
              << E->Diagnostic;
          break;
        }
        ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
        uint64_t Result = 0;
        ASSERT_FALSE(
            O->getString("return_value").value_or("").getAsInteger(0, Result));
        EXPECT_EQ(int32_t(Result), Mode == 7   ? -12
                                   : Mode == 2 ? 97
                                   : Mode == 1 ? -4
                                               : -37);
        EXPECT_EQ(Phase, Mode == 7   ? "failed"
                         : Mode == 2 ? "exited"
                                     : "stopped");
        const bool Joined = Mode == 0 || Mode == 3;
        EXPECT_EQ(T->getInteger("checks"), Joined ? 2 : 0);
        EXPECT_EQ(T->getInteger("wakes"), Mode == 3                ? 2
                                          : Mode == 1 || Mode == 7 ? 0
                                                                   : 1);
        if (Mode != 7)
          EXPECT_EQ(T->getInteger("result"), Mode == 1   ? -4
                                             : Mode == 2 ? -13
                                                         : -37);
        EXPECT_EQ(word(Run, symbol(Run, "steps")), Joined      ? 12u
                                                   : Mode == 2 ? 97u
                                                               : 0u);
        if (!Mode) {
          EXPECT_TRUE(InWorker && InCaller && Stopping);
          if (!Small)
            EXPECT_EQ(word(Run, symbol(Run, "worker_handle")),
                      word(Run, symbol(Run, "seen_task")));
        }
        break;
      }
    }
  }

  const std::string Worker =
      R"(,"kernel_thread":{"function":"guest_threadfn","node":0,"data":"steps",)"
      R"("name":"guest/0","name_format":"guest/%d","bind_cpu":0,"nice":-20,)"
      R"("errno":0,"stop_check":2)" +
      Task + "}";
  const std::string Hotplug =
      Small
          ? ""
          : R"(,"driver_registrations":[{"cpuhp":"guest:thread","state":201,)"
            R"("dynamic_end":231,"assigned_state":205,"multi_instance":false,"online_cpu":0,)"
            R"("startup":"cpu_thread_start","teardown":"cpu_thread_stop","errno":0}])";
  for (auto File : {"thread-O0.ko", "thread-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 8; Mode <= 12; ++Mode) {
      SCOPED_TRACE(Mode);
      const auto Fields = Parent +
                          R"(,"symbol":"guest_cpu_thread","arguments":[)" +
                          std::to_string(Mode) + "]" + Worker + Hotplug;
      auto Scene = create(
          File, Fields,
          Mode == 8
              ? R"({"instruction_quantum":1,"actions_per_run":1,"limits":{"instructions":3500}})"
              : "{}");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      bool SawPause = false;
      for (;;) {
        auto E = llvm::cantFail(Run.run());
        auto Snapshot = report(*Scene);
        auto &O = *Snapshot.getAsObject();
        auto *T = O.getObject("kernel_thread");
        ASSERT_TRUE(T);
        if (E.Reason == Reason::Quantum) {
          SawPause |= T->getString("state") == "paused";
          ASSERT_EQ(llvm::toString(Run.resume()), "");
          continue;
        }
        if (Mode != 8) {
          ASSERT_EQ(E.State, ExecutionRunState::Failed);
          const char *Why = Mode == 9    ? "CPU number"
                            : Mode == 12 ? "set_user_nice"
                                         : "kthread_bind";
          EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
          break;
        }
        ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        EXPECT_TRUE(SawPause);
        EXPECT_EQ(O.getString("return_value"), "0x2A");
        EXPECT_EQ(T->getString("state"), "stopped");
        EXPECT_EQ(T->getInteger("result"), -37);
        EXPECT_EQ(T->getInteger("bound_cpu"), 0);
        EXPECT_EQ(T->getInteger("nice"), -20);
        EXPECT_EQ(T->getString("name_format"), "guest/%d");
        EXPECT_EQ(T->getInteger("checks"), 2);
        if (!Small)
          EXPECT_EQ(O.getObject("driver_registrations")->getString("active"),
                    "0x0");
        break;
      }
    }
  }
  for (const auto &Bad : {Thread + "1}", Thread + "12," + R"("stop_check":1})",
                          Thread + "0" + Task + R"(,"bind_cpu":1})",
                          Thread + "0" + Task + R"(,"nice":-21})",
                          Thread + "0" + Task + R"(,"name_format":"guest/%d"})",
                          Thread + R"(12,"nice":19})",
                          Thread + "0" + Task + R"(,"stop_check":0})",
                          Thread + R"(0,"bad":true})"}) {
    auto Scene = create("thread-O2.ko", Entry(0) + Bad);
    EXPECT_FALSE(bool(Scene));
    if (!Scene)
      llvm::consumeError(Scene.takeError());
  }
  auto Mismatch = Schedule;
  Mismatch.replace(Mismatch.find("guest-test"), 10, "wrong");
  for (auto Fields : {Entry(0) + Mismatch, Entry(2) + Schedule}) {
    auto Scene = create("thread-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find("kernel_thread"), std::string::npos)
        << E.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, CPUIDReplaysExplicitGuestQueries) { checkCPUID(); }
TEST_P(LinuxI386Execution, CPUIDReplaysExplicitGuestQueries) { checkCPUID(); }

void LinuxKernelExecution::checkCPUID() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string PV = R"(,"import_data":{"pv_ops":{"size":4096}})";
  const std::string Source = I386 ? "" : PV;
  const std::string Response = R"("eax":64,"ebx":128,"ecx":3,"edx":32})";
  const std::string First = R"({"op":"cpuid","leaf":5,"subleaf":0,)" + Response;
  const std::string Second =
      R"({"op":"cpuid","leaf":7,"subleaf":1,"eax":"0xFFFFFFF0",)"
      R"("ebx":"0x80000001","ecx":9,"edx":42})";
  const std::string Script =
      R"(,"x86_cpuid":{"queries":[)" + First + "," + Second + "]}";
  if (GetParam().ISA == GuestArchitecture::AArch64) {
    auto Scene =
        create("memory-O2.ko", R"(,"symbol":"guest_memory_pages")" + Script);
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
    return;
  }
  const std::string Entry =
      Source + R"(,"symbol":"guest_cpuid","arguments":[5,0])";
  const std::string Gate = R"(,"x86_cpuid":{"pv_ops_offset":168,"queries":[)"
                           R"({"op":"pv_cpuid","leaf":5,"subleaf":0,)" +
                           Response + "]}";
  for (const char *File : {"cpuid-O0.ko", "cpuid-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(
        File, Entry + Script,
        R"({"instruction_quantum":1,"actions_per_run":1,"limits":{"instructions":1000}})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    unsigned Steps = 0;
    uint64_t Count = 0, FirstStep = 0;
    for (;;) {
      auto E = Run.run();
      ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
      auto Snapshot = report(*Scene);
      auto *Q = Snapshot.getAsObject()->getObject("x86_cpuid");
      ASSERT_TRUE(Q);
      uint64_t N = 0;
      ASSERT_FALSE(Q->getString("consumed").value_or("").getAsInteger(0, N));
      ASSERT_TRUE(N == Count || N == Count + 1);
      if (!Count && N)
        FirstStep = llvm::cantFail(Run.inspect()).Instructions;
      Count = N;
      if (E->Reason != Reason::Quantum) {
        ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
        EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
        EXPECT_EQ(Count, 2u);
        break;
      }
      ASSERT_LT(++Steps, 1100u);
      ASSERT_EQ(llvm::toString(Run.resume()), "");
    }
    ASSERT_GT(FirstStep, 1u);
    auto Limited = create(File, Entry + Script,
                          R"({"limits":{"instructions":)" +
                              std::to_string(FirstStep - 1) + "}}");
    ASSERT_TRUE(bool(Limited)) << llvm::toString(Limited.takeError());
    auto End = llvm::cantFail(Limited->Run->run());
    EXPECT_EQ(End.Reason, Reason::InstructionLimit) << End.Diagnostic;
    EXPECT_EQ(report(*Limited)
                  .getAsObject()
                  ->getObject("x86_cpuid")
                  ->getString("consumed"),
              "0x0");

    for (unsigned Mode : {0u, 1u, 2u}) {
      std::string Queries = Mode == 0 ? Second : First;
      if (Mode == 2)
        Queries += "," + First;
      auto Mismatch =
          create(File, Entry + R"(,"x86_cpuid":{"queries":[)" + Queries + "]}");
      ASSERT_TRUE(bool(Mismatch)) << llvm::toString(Mismatch.takeError());
      auto Stop = llvm::cantFail(Mismatch->Run->run());
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
      EXPECT_NE(Stop.Diagnostic.find("x86_cpuid"), std::string::npos);
      EXPECT_EQ(report(*Mismatch)
                    .getAsObject()
                    ->getObject("x86_cpuid")
                    ->getString("consumed"),
                Mode == 0 ? "0x0" : "0x1");
    }
    if (I386)
      continue;
    for (unsigned Mode = 0; Mode <= 6; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields =
          Mode == 6 ? Entry + Gate
                    : PV + R"(,"symbol":"guest_pv_cpuid","arguments":[)" +
                          std::to_string(Mode) + "]" + Gate;
      auto Call = create(File, Fields);
      ASSERT_TRUE(bool(Call)) << llvm::toString(Call.takeError());
      auto Stop = llvm::cantFail(Call->Run->run());
      auto Snapshot = report(*Call);
      auto *O = Snapshot.getAsObject();
      EXPECT_EQ(O->getObject("x86_cpuid")->getString("consumed"),
                Mode ? "0x0" : "0x1");
      auto Data = llvm::cantFail(
          Call->Run->readMemory(symbol(*Call->Run, "output"), 16));
      if (Mode == 0) {
        EXPECT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(O->getString("return_value"), "0x2A");
        EXPECT_EQ(O->getObject("kernel_calls")->getString("pv_ops.cpu.cpuid"),
                  "0x1");
        EXPECT_EQ(read32le(Data.data() + 12), 32u);
      } else {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed) << Stop.Diagnostic;
        EXPECT_EQ(read32le(Data.data()), 5u);
        EXPECT_EQ(read32le(Data.data() + 4), 20u);
        EXPECT_EQ(read32le(Data.data() + 8), 0u);
        EXPECT_EQ(read32le(Data.data() + 12), 22u);
      }
    }
  }
  std::vector<std::string> Bad = {
      Entry + R"(,"x86_cpuid":{"queries":[]})",
      Entry + R"(,"x86_cpuid":{"queries":[{"op":"cpuid","leaf":5}]})",
      Entry +
          R"(,"x86_cpuid":{"queries":[{"op":"cpuid","leaf":"0x100000000","subleaf":0,)" +
          Response + "]}",
      Entry + R"(,"x86_cpuid":{"pv_ops_offset":168,"queries":[)" + First + "]}",
      Entry +
          R"(,"x86_cpuid":{"queries":[{"op":"pv_cpuid","leaf":5,"subleaf":0,)" +
          Response + "]}",
      R"(,"symbol":"guest_cpuid")" + Gate,
      R"(,"symbol":"guest_cpuid","import_data":{"pv_ops":{"size":4096,"writable":true}})" +
          Gate,
      R"(,"symbol":"guest_cpuid","import_data":{"pv_ops":{"size":4096,"bytes_hex":")" +
          std::string(336, '0') + R"(01"}})" + Gate};
  if (I386)
    Bad.push_back(PV + R"(,"symbol":"guest_cpuid")" + Gate);
  for (const auto &Fields : Bad) {
    auto Scene = create("cpuid-O2.ko", Fields);
    ASSERT_FALSE(bool(Scene)) << Fields;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, MatchX86CPUIds) { checkX86CPUIds(); }
TEST_P(LinuxI386Execution, MatchX86CPUIds) { checkX86CPUIds(); }

void LinuxKernelExecution::checkX86CPUIds() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string Entry = R"(,"symbol":"guest_cpu_ids")";
  const std::string Base = R"(,"x86_cpu":{"family":6,"model":15,"stepping":2,)";
  const std::string Test =
      Base + R"("vendor":5,"id_layout":"flags","features":[17,63]})";
  if (GetParam().ISA == GuestArchitecture::AArch64) {
    auto Scene =
        create("memory-O2.ko", R"(,"symbol":"guest_memory_pages")" + Test);
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("x86_cpu"),
              std::string::npos);
    return;
  }
  for (auto Fixture : {"x86_cpu-O0.ko", "x86_cpu-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Run = [&](const std::string &Fields, llvm::StringRef Layout,
                   llvm::StringRef Count) {
      SCOPED_TRACE(Fields);
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      ASSERT_TRUE(O.getObject("x86_cpu"));
      EXPECT_EQ(O.getObject("x86_cpu")->getString("id_layout"), Layout);
      ASSERT_TRUE(O.getObject("kernel_calls"));
      EXPECT_EQ(O.getObject("kernel_calls")->getString("x86_match_cpu"), Count);
    };
    Run(Entry + Test + R"(,"arguments":[1])", "flags", "0x4");
    Run(Entry + Base +
            R"("vendor":5,"id_layout":"legacy","features":[63,17]},"arguments":[0])",
        "legacy", "0x4");
    for (bool Platform : {false, true}) {
      auto CPU = Base + R"("features":[],"cpu_type":2,)" +
                 (Platform ? R"("id_layout":"platform","platform_id":3,)"
                           : R"("id_layout":"typed",)");
      for (auto [Vendor, Hybrid, Index] : {std::tuple{0, false, 1},
                                           {2, false, 1},
                                           {0, true, 0},
                                           {5, false, 2}}) {
        auto Fields = CPU + R"("vendor":)" + std::to_string(Vendor) +
                      R"(,"hybrid":)" + (Hybrid ? "true" : "false") +
                      R"(},"symbol":"guest_typed_ids","arguments":[)" +
                      std::to_string(Platform) + "," +
                      std::to_string(Index + int(Platform)) + "]";
        Run(Fields, Platform ? "platform" : "typed", "0x1");
      }
    }
  }
  auto Fail = [&](const std::string &Fields, llvm::StringRef Why) {
    auto Scene = create("x86_cpu-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why.str()), std::string::npos)
        << Stop.Diagnostic;
  };
  Fail(Entry + R"(,"arguments":[1])", "x86_match_cpu requires x86_cpu");
  const std::string Probe = R"(,"symbol":"guest_cpu_probe","arguments":[)";
  Fail(Probe + (I386 ? R"("0xFFFFFFFE"])" : R"("0xFFFFFFFFFFFFFFFE"])") + Test,
       "table address overflow");
  Fail(Probe + "0]" + Test, "x86 CPU ID");
  for (auto Bad :
       {R"("features":[0])", R"("features":[1,1])", R"("features":[65536])",
        R"("features":[false])", R"("features":[],"hybrid":true)",
        R"("features":[],"platform_id":0)", R"("features":[],"cpu_type":0)",
        R"("features":[],"unexpected":1)"}) {
    auto Scene =
        create("x86_cpu-O2.ko",
               Entry + Base + R"("id_layout":"flags","vendor":5,)" + Bad + "}");
    EXPECT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, BitmapStorageUsesGuestWordsAndOneHeap) {
  checkBitmapStorage();
}
TEST_P(LinuxI386Execution, BitmapStorageUsesGuestWordsAndOneHeap) {
  checkBitmapStorage();
}

void LinuxKernelExecution::checkBitmapStorage() {
  for (auto Fixture : {"memory-O0.ko", "memory-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    const std::string Fields =
        R"(,"symbol":"guest_bitmap_alloc","heap":{"size":4096,"fill":165},"arguments":[)";
    auto Scene = create(Fixture, Fields + "0]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Result = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto *H = Root.getObject("heap");
    ASSERT_TRUE(H);
    EXPECT_EQ(H->getString("allocations"), "0x5");
    EXPECT_EQ(H->getString("frees"), "0x5");
    EXPECT_EQ(H->getString("failed"),
              GetParam().ISA == GuestArchitecture::X86 ? "0x2" : "0x3");
    EXPECT_EQ(H->getString("live"), "0x0");
    for (auto [Mode, Why] : {std::pair{1, "NUMA_NO_NODE"},
                             {2, "NUMA_NO_NODE"},
                             {3, "zone"},
                             {4, "live kernel allocation"}}) {
      SCOPED_TRACE(Mode);
      auto Invalid = create(Fixture, Fields + std::to_string(Mode) + "]");
      ASSERT_TRUE(bool(Invalid)) << llvm::toString(Invalid.takeError());
      auto Stop = llvm::cantFail(Invalid->Run->run());
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
      EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos)
          << Stop.Diagnostic;
    }
  }
}

TEST_P(LinuxKernelExecution, KvmemdupCopiesIntoEitherArenaAndRollsBack) {
  checkKvmemdup();
}
TEST_P(LinuxI386Execution, KvmemdupCopiesIntoEitherArenaAndRollsBack) {
  checkKvmemdup();
}

void LinuxKernelExecution::checkKvmemdup() {
  for (auto File : {"memory-O0.ko", "memory-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode < 8; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Options =
          R"(,"symbol":"guest_kvmemdup","arguments":[)" + std::to_string(Mode) +
          (Mode ? ",4097" : ",17") +
          R"(,0],"kernel_page_size":4096,"heap":{"size":4096,"fill":165,"vmalloc_size":8192})";
      auto Scene = create(File, Options);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &H = *Root.getObject("heap");
      EXPECT_EQ(H.getString("live"), "0x0");
      EXPECT_EQ(H.getString("allocated_bytes"), "0x0");
      EXPECT_EQ(H.getString("allocations"), H.getString("frees"));
      if (Mode >= 4) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find("source is not readable"),
                  std::string::npos)
            << Stop.Diagnostic;
        EXPECT_EQ(H.getString("frees"), "0x1");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      EXPECT_EQ(H.getString("failed"), Mode < 2 ? "0x0" : "0x1");
      EXPECT_EQ(H.getString("peak_bytes"), Mode == 0   ? "0x20"
                                           : Mode == 1 ? "0x2000"
                                                       : "0x0");
      EXPECT_EQ(Root.getObject("kernel_calls")->getString("kvmemdup"), "0x2");
    }
  }
}

TEST_P(LinuxKernelExecution, KreallocPreservesObjectsAndRejectsForeignStorage) {
  checkHeapResize();
}
TEST_P(LinuxI386Execution, KreallocPreservesObjectsAndRejectsForeignStorage) {
  checkHeapResize();
}

void LinuxKernelExecution::checkHeapResize() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const char *Errors[] = {"",
                          "",
                          "live ordinary",
                          "live ordinary",
                          "alignment",
                          "NUMA_NO_NODE",
                          "live ordinary",
                          "live ordinary",
                          "no-fail",
                          "length exceeds"};
  for (auto File : {"memory-O0.ko", "memory-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode < std::size(Errors); ++Mode) {
      SCOPED_TRACE(Mode);
      auto F =
          R"(,"symbol":"guest_resize","arguments":[)" + std::to_string(Mode) +
          R"(],"kernel_page_size":4096,"heap":{"size":4096,"fill":165,"vmalloc_size":4096)";
      if (Mode == 1)
        F += R"(,"krealloc_zero_tail":false)";
      F += "}";
      if (!Mode && !I386)
        F += R"(,"gki":"android13-5.10")";
      auto Scene = create(File, F);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &Root = *Snapshot.getAsObject();
      auto &H = *Root.getObject("heap");
      if (Mode >= 2) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Errors[Mode]), std::string::npos)
            << Stop.Diagnostic;
        EXPECT_EQ(H.getString("live"),
                  Mode == 4 || Mode == 5 || Mode == 7 ? "0x0" : "0x1");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(Root.getString("return_value"), "0x2A");
      EXPECT_EQ(H.getString("failed"), "0x1");
      EXPECT_EQ(H.getString("allocations"), "0x3");
      EXPECT_EQ(H.getString("frees"), "0x3");
      EXPECT_EQ(H.getString("peak_bytes"), "0xA0");
      EXPECT_EQ(H.getString("live"), "0x0");
    }
  }

  for (auto File : {"cache-O0.ko", "cache-O2.ko"}) {
    std::string Options =
        R"(,"symbol":"guest_resize_cache","heap":{"size":4096,"fill":165,"kmalloc_caches":[{"offset":)";
    Options += I386 ? "4" : "8";
    Options += R"(,"size":96}]})";
    auto Scene = create(File, Options);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto &H = *Root.getObject("heap");
    EXPECT_EQ(H.getString("allocations"), "0x2");
    EXPECT_EQ(H.getString("live"), "0x0");
  }
  if (I386)
    return;
  auto Bad = create(
      "memory-O2.ko",
      R"(,"gki":"android14-6.1","symbol":"guest_resize","heap":{"size":4096,"fill":0,"krealloc_zero_tail":false})");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("krealloc_zero_tail"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, KvmallocFallbackHonorsTheSelectedKernel) {
  checkKvmallocFallback();
}
TEST_P(LinuxI386Execution, KvmallocFallbackHonorsTheSelectedKernel) {
  checkKvmallocFallback();
}

void LinuxKernelExecution::checkKvmallocFallback() {
  const bool Arm = GetParam().ISA == GuestArchitecture::AArch64;
  auto Fields = [](unsigned Page, unsigned Mode) {
    std::string F = R"(,"symbol":"guest_kvmalloc","arguments":[)";
    F += std::to_string(Page) + "," + std::to_string(Mode);
    F += R"(],"kernel_page_size":)" + std::to_string(Page);
    F += R"(,"heap":{"size":4096,"fill":165,"vmalloc_size":)";
    F += std::to_string(5 * Page);
    if (Mode == 5)
      F += R"(,"slab_buckets":true,"kvmalloc_align_arg":true)";
    if (Mode == 6)
      F += R"(,"slab_buckets":false,"kvmalloc_align_arg":false)";
    return F;
  };
  auto Check = [&](const char *File, std::string Options, bool Virtual,
                   std::optional<bool> KernelFlags) {
    SCOPED_TRACE(Options);
    auto Scene = create(File, Options);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), Virtual ? "0x2A" : "0x11");
    auto &H = *Root.getObject("heap");
    EXPECT_EQ(H.getBoolean("kvmalloc_requires_gfp_kernel"), KernelFlags);
    EXPECT_EQ(H.getString("failed"), Virtual ? "0x0" : "0x1");
    EXPECT_EQ(H.getString("allocations"), H.getString("frees"));
    EXPECT_EQ(H.getString("live"), "0x0");
  };
  for (auto File : {"memory-O0.ko", "memory-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Page : {4096u, 16384u, 65536u}) {
      if (!Arm && Page != 4096)
        continue;
      for (unsigned Mode = 1; Mode <= 7; ++Mode)
        Check(File, Fields(Page, Mode) + "}",
              Mode == 1 || Mode == 5 || Mode == 6, std::nullopt);
      for (bool Full : {false, true})
        Check(File,
              Fields(Page, 0) + R"(,"kvmalloc_requires_gfp_kernel":)" +
                  (Full ? "true}" : "false}"),
              !Full, Full);
    }
  }
  if (GetParam().ISA != GuestArchitecture::X86)
    for (auto GKI : {"android12-5.10", "android13-5.10", "android13-5.15",
                     "android14-5.15", "android14-6.1", "android15-6.6",
                     "android16-6.12", "android17-6.18"}) {
      const bool Full = llvm::StringRef(GKI).ends_with("5.10") ||
                        llvm::StringRef(GKI) == "android14-5.15";
      Check("memory-O2.ko", Fields(4096, 0) + R"(},"gki":")" + GKI + "\"",
            !Full, Full);
    }
  auto Missing = create("memory-O2.ko", Fields(4096, 0) + "}");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  auto Stop = llvm::cantFail(Missing->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("kvmalloc_requires_gfp_kernel"),
            std::string::npos);
  auto Bad = create(
      "memory-O2.ko",
      Fields(4096, 0) +
          R"(,"kvmalloc_requires_gfp_kernel":true},"gki":"android13-5.15")");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(
      llvm::toString(Bad.takeError()).find("kvmalloc_requires_gfp_kernel"),
      std::string::npos);
}

TEST_P(LinuxKernelExecution, VirtualHeapAllocatesWholeGuestPages) {
  checkVirtualHeap();
}
TEST_P(LinuxI386Execution, VirtualHeapAllocatesWholeGuestPages) {
  checkVirtualHeap();
}

void LinuxKernelExecution::checkVirtualHeap() {
  const bool Arm = GetParam().ISA == GuestArchitecture::AArch64;
  const char *Errors[] = {"",
                          "original device or allocator",
                          "NUMA_NO_NODE",
                          "no-fail policy",
                          "allocation zone",
                          "heap.vmalloc_size",
                          "original device or allocator",
                          "live virtual allocation",
                          "length exceeds",
                          "live virtual allocation"};
  for (auto File : {"vmalloc-O0.ko", "vmalloc-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Page : {4096u, 16384u, 65536u}) {
      if (!Arm && Page != 4096)
        continue;
      SCOPED_TRACE(Page);
      for (unsigned Mode = 0; Mode < std::size(Errors); ++Mode) {
        SCOPED_TRACE(Mode);
        std::string Fields = R"(,"symbol":"guest_virtual","arguments":[)" +
                             std::to_string(Page) + "," + std::to_string(Mode) +
                             R"(],"heap":{"fill":165,"size":4096)";
        if (Mode != 5)
          Fields += R"(,"vmalloc_size":)" + std::to_string(3 * Page);
        Fields += "}";
        if (Arm)
          Fields += R"(,"kernel_page_size":)" + std::to_string(Page);
        auto Scene = create(File, Fields);
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Stop = llvm::cantFail(Scene->Run->run());
        auto Snapshot = report(*Scene);
        auto &Root = *Snapshot.getAsObject();
        auto &H = *Root.getObject("heap");
        if (Mode) {
          EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
          EXPECT_NE(Stop.Diagnostic.find(Errors[Mode]), std::string::npos)
              << Stop.Diagnostic;
          EXPECT_EQ(H.getString("live"),
                    Mode == 1 || (Mode >= 6 && Mode <= 8) ? "0x1" : "0x0");
          if (Mode == 5)
            EXPECT_FALSE(H.get("vmalloc_base"));
          continue;
        }
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(Root.getString("return_value"), "0x2A");
        EXPECT_EQ(H.getString("size"), "0x1000");
        EXPECT_EQ(H.getString("vmalloc_size"),
                  "0x" + llvm::utohexstr(3 * Page));
        EXPECT_EQ(H.getString("peak_bytes"),
                  "0x" + llvm::utohexstr(3 * Page + 16));
        EXPECT_EQ(H.getString("allocated_bytes"), "0x0");
        EXPECT_EQ(H.getString("live"), "0x0");
        EXPECT_EQ(H.getString("failed"), "0x5");
        EXPECT_EQ(H.getString("allocations"), "0x8");
        EXPECT_EQ(H.getString("frees"), "0x8");
      }
    }
  }
  for (const char *Bytes : {"0", "4097", "67108864"}) {
    auto Bad = create(
        "vmalloc-O2.ko",
        std::string(
            R"(,"symbol":"guest_virtual","heap":{"fill":0,"size":4096,"vmalloc_size":)") +
            Bytes + "}");
    EXPECT_FALSE(bool(Bad));
    if (!Bad)
      EXPECT_NE(llvm::toString(Bad.takeError()).find("vmalloc_size"),
                std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, LargeHeapBlocksFollowGuestPageOrders) {
  checkLargeHeap();
}

TEST_P(LinuxI386Execution, LargeHeapBlocksFollowGuestPageOrders) {
  checkLargeHeap();
}

void LinuxKernelExecution::checkLargeHeap() {
  const bool Arm = GetParam().ISA == GuestArchitecture::AArch64;
  const char *Messages[] = {"",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "order does not match",
                            "order does not match",
                            "positive allocation size",
                            "NUMA_NO_NODE",
                            "NUMA_NO_NODE",
                            "length exceeds",
                            "",
                            "",
                            "kernel_page_size"};
  for (auto File : {"memory-O0.ko", "memory-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Page : {4096u, 16384u, 65536u}) {
      if (!Arm && Page != 4096)
        continue;
      SCOPED_TRACE(Page);
      for (size_t Mode = 0; Mode < std::size(Messages); ++Mode) {
        if (Mode == 14 && (!Arm || Page != 4096))
          continue;
        SCOPED_TRACE(Mode);
        std::string Fields = R"(,"symbol":"guest_large_alloc","arguments":[)";
        Fields += std::to_string(Page) + "," + std::to_string(Mode);
        Fields += R"(],"heap":{"fill":165,"size":)";
        Fields += std::to_string(4 * Page) + "}";
        if (Arm && Mode != 14)
          Fields += R"(,"kernel_page_size":)" + std::to_string(Page);
        auto Scene = create(File, Fields);
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Stop = llvm::cantFail(Scene->Run->run());
        auto Snapshot = report(*Scene);
        auto &Root = *Snapshot.getAsObject();
        auto &H = *Root.getObject("heap");
        EXPECT_EQ(H.getString("live"), Mode == 11 ? "0x1" : "0x0");
        if (*Messages[Mode]) {
          EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
          EXPECT_NE(Stop.Diagnostic.find(Messages[Mode]), std::string::npos)
              << Stop.Diagnostic;
          continue;
        }
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(Root.getString("return_value"), "0x2A");
        unsigned Pages = Mode == 12                ? 0
                         : Mode == 3               ? 1
                         : Mode == 1 || Mode == 13 ? 2
                                                   : 4;
        EXPECT_EQ(H.getString("peak_bytes"),
                  "0x" + llvm::utohexstr(Page * Pages));
        EXPECT_EQ(H.getString("failed"), Mode == 12 ? "0x2" : "0x0");
        EXPECT_EQ(H.getString("allocations"), H.getString("frees"));
      }
    }
  }
}

TEST_P(LinuxKernelExecution, HeapNodeAllocationUsesDeclaredArguments) {
  checkNodeHeap();
}

TEST_P(LinuxI386Execution, HeapNodeAllocationUsesDeclaredArguments) {
  checkNodeHeap();
}

void LinuxKernelExecution::checkNodeHeap() {
  const std::string Heap = R"(,"heap":{"size":4096,"fill":165)";
  const std::string Entry = R"(,"symbol":"guest_heap_nodes")";
  for (auto Fixture : {"memory-O0.ko", "memory-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 8; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields =
          Entry + R"(,"arguments":[)" + std::to_string(Mode) + "]" + Heap;
      const bool Buckets = Mode == 4 || Mode == 6 || Mode == 8;
      const bool Align = Mode == 5 || Mode == 6;
      if (Mode >= 3)
        Fields +=
            Buckets ? R"(,"slab_buckets":true)" : R"(,"slab_buckets":false)";
      if (Mode >= 3 && Mode <= 6)
        Fields += Align ? R"(,"kvmalloc_align_arg":true)"
                        : R"(,"kvmalloc_align_arg":false)";
      auto Scene = create(Fixture, Fields + "}");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getString("helper_bytes"), "0x27");
      auto *H = O.getObject("heap");
      ASSERT_TRUE(H);
      EXPECT_EQ(H->getString("live"), "0x0");
      EXPECT_EQ(H->getString("frees"), "0x1");
      if (Mode >= 3)
        EXPECT_EQ(H->getBoolean("slab_buckets"), Buckets);
      if (Mode >= 3 && Mode <= 6)
        EXPECT_EQ(H->getBoolean("kvmalloc_align_arg"), Align);
      std::vector<uint8_t> Bytes(32);
      std::fill(Bytes.begin() + 7, Bytes.begin() + 23, 0x83);
      EXPECT_EQ(llvm::cantFail(Scene->Run->readMemory(HeapBase, 32)), Bytes);
    }
    auto Scene = create(Fixture, Heap + R"(},"symbol":"guest_heap_edges")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    auto *H = O.getObject("heap");
    ASSERT_TRUE(H);
    EXPECT_EQ(H->getString("failed"), "0x1");
    EXPECT_EQ(H->getString("allocations"), "0x1");
    EXPECT_EQ(H->getString("frees"), "0x1");
  }

  for (unsigned Mode : {3u, 5u, 7u, 9u, 10u, 11u, 12u, 13u}) {
    SCOPED_TRACE(Mode);
    auto Fields =
        Entry + R"(,"arguments":[)" + std::to_string(Mode) + "]" + Heap;
    if (Mode == 5)
      Fields += R"(,"slab_buckets":false)";
    if (Mode >= 9)
      Fields += R"(,"slab_buckets":true,"kvmalloc_align_arg":true)";
    auto Scene = create("memory-O2.ko", Fields + "}");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    auto Why = Mode == 3 || Mode == 7 ? "heap.slab_buckets"
               : Mode == 5            ? "heap.kvmalloc_align_arg"
               : Mode == 9            ? "non-null"
               : Mode == 10           ? "alignment"
               : Mode == 13           ? "length exceeds"
                                      : "NUMA_NO_NODE";
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    if (Mode == 13) {
      auto Snapshot = report(*Scene);
      const auto *H = Snapshot.getAsObject()->getObject("heap");
      ASSERT_TRUE(H);
      EXPECT_EQ(H->getString("live"), "0x1");
      EXPECT_EQ(llvm::cantFail(Scene->Run->readMemory(HeapBase, 23)),
                std::vector<uint8_t>(23, 0x83));
    }
  }
  for (auto Field :
       {R"(,"slab_buckets":1})", R"(,"kvmalloc_align_arg":"no"})"}) {
    auto Scene = create("memory-O2.ko", Entry + Heap + Field);
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("boolean"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, MemoryPagesTouchOnlySiMeminfoFields) {
  checkMemoryPages();
}

TEST_P(LinuxI386Execution, MemoryPagesTouchOnlySiMeminfoFields) {
  checkMemoryPages();
}

void LinuxKernelExecution::checkMemoryPages() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const bool Arm = GetParam().ISA == GuestArchitecture::AArch64;
  const unsigned Width = I386 ? 4 : 8;
  const std::string Counts =
      R"(,"memory_pages":{"totalram":1024,"freeram":512,"sharedram":6,"bufferram":12,"totalhigh":128,"freehigh":64})";
  const std::string Entry = R"(,"symbol":"guest_memory_pages")";
  for (auto Fixture : {"memory-O0.ko", "memory-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Page : {4096, 16384, 65536}) {
      if (!Arm && Page != 4096)
        continue;
      SCOPED_TRACE(Page);
      auto Fields =
          Entry + Counts + R"(,"arguments":[)" + std::to_string(Page) + ",0]";
      if (Arm)
        Fields += R"(,"kernel_page_size":)" + std::to_string(Page);
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getString("helper_bytes"), I386 ? "0x1C" : "0x34");
      ASSERT_TRUE(O.getObject("kernel_calls"));
      EXPECT_EQ(O.getObject("kernel_calls")->getString("si_meminfo"), "0x1");
      auto *Memory = O.getObject("memory_pages");
      ASSERT_TRUE(Memory);
      EXPECT_EQ(Memory->getString("totalram"), "0x400");
      EXPECT_EQ(Memory->getString("freehigh"), "0x40");
    }
  }

  // RAM would fit at the end of the arena but the high memory fields
  // would not. Preflight both runs of fields before committing either.
  constexpr uint64_t End = HeapBase + 4096;
  auto Base =
      Entry + R"(,"kernel_page_size":4096,"heap":{"size":4096,"fill":165})";
  auto Scene =
      create("memory-O2.ko", Base + Counts + R"(,"arguments":[4096,)" +
                                 std::to_string(End - 8 * Width) + "]");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto Stop = llvm::cantFail(Scene->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("not writable"), std::string::npos)
      << Stop.Diagnostic;
  for (unsigned I = 1; I <= 4; ++I)
    EXPECT_EQ(word(*Scene->Run, End - I * Width),
              I386 ? 0xa5a5a5a5ULL : 0xa5a5a5a5a5a5a5a5ULL);

  auto Missing = create("memory-O2.ko", Base + R"(,"arguments":[4096,0])");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  auto Unmodeled = llvm::cantFail(Missing->Run->run());
  EXPECT_NE(Unmodeled.Diagnostic.find("si_meminfo"), std::string::npos)
      << Unmodeled.Diagnostic;

  auto Reject = [&](const std::string &Fields, llvm::StringRef Why) {
    auto Bad = create("memory-O2.ko", Fields);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find(Why.str()),
              std::string::npos);
  };
  Reject(Base + R"(,"memory_pages":{"totalram":1024})", "six RAM");
  auto Inconsistent = Counts;
  Inconsistent.replace(Inconsistent.find("512"), 3, "32");
  Reject(Base + Inconsistent, "inconsistent memory_pages");
  if (I386) {
    auto Huge = Counts;
    Huge.replace(Huge.find("1024"), 4, "4294967296");
    Reject(Base + Huge, "exceeds i386");
  }
  if (Arm)
    Reject(Entry + Counts, "requires kernel_page_size");
}

TEST_P(LinuxKernelExecution, BitmapTextUsesReverseChunksAndPartialOutput) {
  checkBitmapText();
}

TEST_P(LinuxI386Execution, BitmapTextUsesReverseChunksAndPartialOutput) {
  checkBitmapText();
}

void LinuxKernelExecution::checkBitmapText() {
  constexpr uint64_t End = HeapBase + 4096;
  for (auto Fixture : {"bitmap-O0.ko", "bitmap-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 6; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields =
          R"(,"symbol":"guest_bitmap_text","heap":{"size":4096,"fill":165},"arguments":[)";
      Fields += std::to_string(Mode) + "," + std::to_string(End) + "]";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode > 2) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        auto Why = Mode == 3   ? "negative"
                   : Mode == 4 ? "not writable"
                   : Mode == 5 ? "not readable"
                               : "overlapping";
        EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      if (Mode > 0)
        EXPECT_EQ(O.getString("helper_bytes"), "0x6");
    }
  }
}

TEST_P(LinuxKernelExecution, BitmapWeightsIgnorePaddingBits) {
  checkBitmapWeights();
}

TEST_P(LinuxI386Execution, BitmapWeightsIgnorePaddingBits) {
  checkBitmapWeights();
}

void LinuxKernelExecution::checkBitmapWeights() {
  for (auto Fixture : {"strings-O0.ko", "strings-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_bitmap_weights")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Result = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("__bitmap_weight"), "0x5");
    EXPECT_EQ(Calls->getString("__bitmap_weight_and"), "0x2");
    EXPECT_EQ(Calls->getString("__bitmap_weight_andnot"), "0x2");
    // 1 + 2 + 3 single words, two pairs of two words and a 4 KiB tail case.
    EXPECT_EQ(O.getString("helper_bytes"),
              GetParam().ISA == GuestArchitecture::X86 ? "0x103C" : "0x1078");
  }
}

TEST_P(LinuxKernelExecution, BitmapFindHonorsStartAndTail) {
  checkBitmapFind();
}

TEST_P(LinuxI386Execution, BitmapFindHonorsStartAndTail) { checkBitmapFind(); }

void LinuxKernelExecution::checkBitmapFind() {
  for (auto Fixture : {"strings-O0.ko", "strings-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(
        Fixture,
        R"(,"symbol":"guest_bitmap_find","bitmap_abi":{"next_bit_args":3})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Result = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("_find_first_bit"), "0x4");
    EXPECT_EQ(Calls->getString("_find_first_zero_bit"), "0x3");
    EXPECT_EQ(Calls->getString("_find_next_bit"), "0x5");
    EXPECT_EQ(Calls->getString("_find_next_zero_bit"), "0x4");
    // Eight set-bit words, seven zero-bit words and a 4 KiB + one word scan.
    EXPECT_EQ(O.getString("helper_bytes"),
              GetParam().ISA == GuestArchitecture::X86 ? "0x1040" : "0x1080");
  }
}

TEST_P(LinuxKernelExecution, BitmapImportsCheckBothInputsAndRanges) {
  checkBitmapImports();
}

TEST_P(LinuxI386Execution, BitmapImportsCheckBothInputsAndRanges) {
  checkBitmapImports();
}

void LinuxKernelExecution::checkBitmapImports() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const unsigned Width = I386 ? 4 : 8;
  const std::string Combined = R"(,"symbol":"guest_bitmap_combined")";
  const std::string Nth = R"(,"symbol":"guest_bitmap_nth","arguments":[0])";
  for (const char *Fixture : {"bitmap-O0.ko", "bitmap-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (
        auto Fields :
        {std::string(R"(,"symbol":"guest_bitmap_legacy")"),
         Combined + R"(,"bitmap_abi":{"next_bit_args":6})",
         Nth + R"(,"bitmap_abi":{"clamp_nth":false})",
         std::string(
             R"(,"symbol":"guest_bitmap_nth","arguments":[1],"bitmap_abi":{"clamp_nth":true})"),
         std::string(R"(,"symbol":"guest_bitmap_logic")"),
         std::string(R"(,"symbol":"guest_bitmap_edit")")}) {
      SCOPED_TRACE(Fields);
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Result = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      const auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Calls);
      if (Calls->get("__bitmap_replace")) {
        EXPECT_EQ(Calls->getString("__bitmap_replace"), "0x2");
        EXPECT_EQ(Calls->getString("__bitmap_and"), "0x3");
        EXPECT_EQ(Calls->getString("__bitmap_or_equal"), "0x2");
        // 42 words for edits, 12 for full comparisons, 9 for early exits.
        EXPECT_EQ(O.getString("helper_bytes"), I386 ? "0xFC" : "0x1F8");
      }
      if (Calls->get("__bitmap_set")) {
        EXPECT_EQ(Calls->getString("__bitmap_set"), "0x3");
        EXPECT_EQ(Calls->getString("__bitmap_clear"), "0x2");
        EXPECT_EQ(O.getString("helper_bytes"), I386 ? "0x2030" : "0x2060");
      }
      if (Calls->get("_find_next_bit")) {
        EXPECT_EQ(Calls->getString("_find_next_bit"), "0x6");
        ASSERT_TRUE(O.getObject("bitmap_abi"));
        EXPECT_EQ(O.getObject("bitmap_abi")->getInteger("next_bit_args"), 6);
      }
    }
  }
  constexpr auto End = HeapBase + 4096;
  for (auto [Mode, Why] : {std::pair{0, "not readable"},
                           {1, "not writable"},
                           {2, "negative"},
                           {3, "bit range overflow"},
                           {4, "address overflow"},
                           {5, "budget"},
                           {6, "not readable"},
                           {7, "not writable"},
                           {8, "not readable"},
                           {9, "partially overlaps"},
                           {10, "budget"},
                           {11, "address overflow"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create(
        "bitmap-O2.ko",
        R"(,"symbol":"guest_bitmap_invalid","heap":{"size":4096,"fill":165},"arguments":[)" +
            std::to_string(End - Width) + "," + std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    EXPECT_EQ(word(*Scene->Run, End - Width),
              I386 ? 0xa5a5a5a5ULL : 0xa5a5a5a5a5a5a5a5ULL);
  }
  for (auto [Fields, Why] : {std::pair{Combined, "bitmap_abi.next_bit_args"},
                             {Nth, "bitmap_abi.clamp_nth"}}) {
    auto Scene = create("bitmap-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
  }
  for (auto Bad :
       {R"({})", R"({"next_bit_args":4})", R"({"next_bit_args":true})",
        R"({"clamp_nth":0})", R"({"clamp_nth":true,"extra":0})"}) {
    auto Scene = create("bitmap-O2.ko", Combined + R"(,"bitmap_abi":)" + Bad);
    EXPECT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, BitmapImportsFollowGKI) {
  struct Case {
    const char *Label;
    unsigned Args;
    std::optional<bool> Clamp;
  };
  for (auto [Label, Args, Clamp] :
       {Case{"android12-5.10", 0, std::nullopt},
        Case{"android13-5.10", 0, std::nullopt},
        Case{"android13-5.15", 6, std::nullopt},
        Case{"android14-5.15", 6, std::nullopt}, Case{"android14-6.1", 3, true},
        Case{"android15-6.6", 3, true}, Case{"android16-6.12", 3, false},
        Case{"android17-6.18", 3, false}}) {
    SCOPED_TRACE(Label);
    auto GKI = (llvm::Twine(R"(,"gki":")") + Label + "\"").str();
    std::string Fields =
        Args == 0   ? R"(,"symbol":"guest_bitmap_legacy")"
        : Args == 6 ? R"(,"symbol":"guest_bitmap_combined")"
        : *Clamp    ? R"(,"symbol":"guest_bitmap_nth","arguments":[1])"
                    : R"(,"symbol":"guest_bitmap_nth","arguments":[0])";
    auto Scene = create("bitmap-O2.ko", GKI + Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Result = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *O = Snapshot.getAsObject();
    EXPECT_EQ(O->getString("return_value"), "0x2A");
    auto *B = O->getObject("bitmap_abi");
    ASSERT_EQ(bool(B), Args != 0);
    if (B) {
      EXPECT_EQ(B->getInteger("next_bit_args"), Args);
      EXPECT_EQ(B->getBoolean("clamp_nth"), Clamp);
    }
    if (Args == 3) {
      auto Modern =
          create("strings-O2.ko", GKI + R"(,"symbol":"guest_bitmap_find")");
      ASSERT_TRUE(bool(Modern)) << llvm::toString(Modern.takeError());
      auto Done = llvm::cantFail(Modern->Run->run());
      ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
      EXPECT_EQ(report(*Modern).getAsObject()->getString("return_value"),
                "0x2A");
    }
  }
  auto Both =
      create("bitmap-O2.ko",
             R"(,"gki":"android14-6.1","bitmap_abi":{"next_bit_args":3})");
  ASSERT_FALSE(bool(Both));
  EXPECT_NE(llvm::toString(Both.takeError()).find("choose gki or bitmap_abi"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, MatchesMountOptionsAndConvertsSubstrings) {
  checkKernelTokens();
}
TEST_P(LinuxI386Execution, MatchesMountOptionsAndConvertsSubstrings) {
  checkKernelTokens();
}

void LinuxKernelExecution::checkKernelTokens() {
  auto Run = [&](const char *File, llvm::StringRef Profile, bool Stack) {
    SCOPED_TRACE(File);
    SCOPED_TRACE(Profile.str());
    const std::string Fields =
        R"(,"symbol":"guest_tokens","heap":{"size":4096,"fill":165})" +
        Profile.str() + (Stack ? R"(,"arguments":[1])" : R"(,"arguments":[0])");
    auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    ASSERT_EQ(O.getString("return_value"), "0x2A");
    if (Profile.contains("match_number"))
      EXPECT_EQ(O.getString("match_number"), Stack ? "stack" : "heap");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("match_token"), "0x3");
    EXPECT_EQ(Calls->getString("match_int"), "0x2");
    EXPECT_EQ(Calls->getString("match_uint"), "0x2");
    const auto *Heap = O.getObject("heap");
    ASSERT_TRUE(Heap);
    EXPECT_EQ(Heap->getString("allocations"), Stack ? "0x1" : "0x8");
    EXPECT_EQ(Heap->getString("frees"), Heap->getString("allocations"));
    EXPECT_EQ(Heap->getString("live"), "0x0");
  };
  for (const char *File : {"tokens-O0.ko", "tokens-O2.ko"}) {
    Run(File, R"(,"match_number":"heap")", false);
    Run(File, R"(,"match_number":"stack")", true);
    auto NoMemory = create(
        File,
        R"(,"symbol":"guest_token_no_memory","match_number":"heap","heap":{"size":8192,"fill":165})");
    ASSERT_TRUE(bool(NoMemory)) << llvm::toString(NoMemory.takeError());
    auto End = llvm::cantFail(NoMemory->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*NoMemory);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    EXPECT_EQ(Root.getObject("heap")->getString("failed"), "0x1");
    EXPECT_EQ(Root.getObject("heap")->getString("live"), "0x0");
  }
  if (GetParam().ISA != GuestArchitecture::X86) {
    Run("tokens-O2.ko", R"(,"gki":"android14-6.1")", false);
    Run("tokens-O2.ko", R"(,"gki":"android15-6.6")", true);
    auto Both = create("tokens-O2.ko",
                       R"(,"gki":"android15-6.6","match_number":"stack")");
    ASSERT_FALSE(bool(Both));
    EXPECT_NE(
        llvm::toString(Both.takeError()).find("choose gki or match_number"),
        std::string::npos);
  }
  auto Bad = create("tokens-O2.ko", R"(,"match_number":"unknown")");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("match_number requires"),
            std::string::npos);
  for (unsigned Step : {0U, 2U}) {
    auto Scene =
        create("tokens-O2.ko",
               (llvm::Twine(R"(,"symbol":"guest_token_step","arguments":[)") +
                llvm::Twine(Step) + ",0,0,0]")
                   .str());
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(End.State, ExecutionRunState::Failed);
    EXPECT_NE(End.Diagnostic.find(Step ? "require gki or match_number"
                                       : "invalid match_token table"),
              std::string::npos)
        << End.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, ConvertsKernelAndUserNumbers) {
  checkKernelNumbers();
}
TEST_P(LinuxI386Execution, ConvertsKernelAndUserNumbers) {
  checkKernelNumbers();
}

void LinuxKernelExecution::checkKernelNumbers() {
  const std::string User =
      R"(,"symbol":"guest_user_numbers","arguments":["0x68000000",4096])"
      R"(,"kstrtobool":"enable-disable")"
      R"(,"user_buffer":{"size":4096,"bytes_hex":"307831660a006f6e002d3132380a00456e"})";
  for (auto File : {"numbers-O0.ko", "numbers-O2.ko"}) {
    SCOPED_TRACE(File);
    for (bool FromUser : {false, true}) {
      auto Scene = create(File, FromUser ? User : R"(,"symbol":"guest_prefix")",
                          R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      if (FromUser) {
        ASSERT_TRUE(O.getObject("user_buffer"));
        auto &B = *O.getObject("user_buffer");
        EXPECT_EQ(B.getString("from_user"), "0x18");
        EXPECT_EQ(B.getString("zero_filled"), "0x1");
        EXPECT_EQ(B.getString("faults"), "0x1");
        EXPECT_EQ(
            O.getObject("kernel_calls")->getString("kstrtobool_from_user"),
            "0x2");
      } else {
        EXPECT_EQ(O.getObject("kernel_calls")->getString("memparse"), "0x3");
        EXPECT_EQ(O.getObject("kernel_calls")->getString("_kstrtoul"), "0x1");
      }
    }
  }
  for (auto Fields :
       {R"(,"symbol":"guest_kstrtobool_from_user","arguments":[1,1,0])",
        R"(,"symbol":"guest_kstrtou16_from_user","arguments":[1,1,0,0])"}) {
    auto Scene = create("numbers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(End.State, ExecutionRunState::Failed);
    EXPECT_NE(End.Diagnostic.find("requires user_buffer"), std::string::npos)
        << End.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, ReaderWriterSemaphoreTransitions) {
  checkRWSemTransitions();
}
TEST_P(LinuxI386Execution, ReaderWriterSemaphoreTransitions) {
  checkRWSemTransitions();
}

void LinuxKernelExecution::checkRWSemTransitions() {
  const std::string Fields =
      R"(,"rwsem_layout":"list-osq","mutex_owner":"0x12345000")";
  for (auto File : {"rwsem-O0.ko", "rwsem-O2.ko"}) {
    SCOPED_TRACE(File);
    for (bool Clear : {false, true}) {
      auto Scene = create(
          File,
          Fields + R"(,"symbol":"guest_rwsem_cycle")" +
              (Clear
                   ? R"(,"arguments":["0x12345000",1],"rwsem_reader_release":"clear")"
                   : R"(,"arguments":["0x12345000",0],"rwsem_reader_release":"retain")"),
          R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getString("rwsem_reader_release"),
                Clear ? "clear" : "retain");
      auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Calls);
      EXPECT_EQ(Calls->getString("down_write_trylock"), "0x3");
      EXPECT_EQ(Calls->getString("downgrade_write"), "0x1");
      EXPECT_EQ(Calls->getString("up_read"), "0x5");
    }
  }
  // The semaphore is in guest memory. Use the same instance across
  // invocations so a blocked writer cannot publish a partial update.
  struct Trial {
    unsigned Held;
    unsigned Operation;
    const char *Diagnostic;
  };
  for (auto T :
       {Trial{2, 1, "would block"}, Trial{1, 9, "rwsem_reader_release"},
        Trial{0, 10, "current writer"}}) {
    SCOPED_TRACE(T.Diagnostic);
    auto Scene =
        create("rwsem-O2.ko",
               Fields + R"(,"symbol":"guest_rwsem_step")" +
                   R"(,"heap":{"size":4096,"fill":165})" + R"(,"arguments":[)" +
                   std::to_string(T.Operation) + R"(,"0x60000000"])",
               R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    GuestInvocationRequest Call;
    Call.Entry = symbol(R, "guest_rwsem_step");
    Call.ABI = ABI;
    for (unsigned Op : {0U, T.Held}) {
      Call.Arguments = {{Op, {}}, {0x60000000, {}}};
      ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
      auto End = llvm::cantFail(R.run());
      ASSERT_TRUE(End.Invocation) << End.Diagnostic;
      EXPECT_EQ(End.Invocation->Value, 42u);
      if (!T.Held)
        break;
    }
    auto Before = llvm::cantFail(R.readMemory(0x60000000, 64));
    ASSERT_EQ(llvm::toString(R.resume()), "");
    auto End = llvm::cantFail(R.run());
    ASSERT_EQ(End.State, ExecutionRunState::Failed);
    EXPECT_NE(End.Diagnostic.find(T.Diagnostic), std::string::npos)
        << End.Diagnostic;
    EXPECT_EQ(llvm::cantFail(R.readMemory(0x60000000, 64)), Before);
  }
}

TEST_P(LinuxKernelExecution, ScansKernelTextWithGuestVariadicArguments) {
  checkKernelScan();
}

TEST_P(LinuxI386Execution, ScansKernelTextWithGuestVariadicArguments) {
  checkKernelScan();
}

void LinuxKernelExecution::checkKernelScan() {
  for (auto File : {"scan-O0.ko", "scan-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(File, R"(,"symbol":"guest_scan")",
                        R"({"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getObject("kernel_calls")->getString("sscanf"), "0x4");
  }

  // Input mismatch keeps the first conversion. An invalid memory
  // destination stops the helper without publishing either write.
  for (unsigned Mode : {0, 1, 2}) {
    SCOPED_TRACE(Mode);
    auto Scene =
        create("scan-O2.ko",
               std::string(R"(,"symbol":"guest_scan_bad","arguments":[)") +
                   std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto End = llvm::cantFail(R.run());
    if (Mode == 2) {
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      auto Snapshot = report(*Scene);
      EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x1");
    } else {
      ASSERT_EQ(End.State, ExecutionRunState::Failed);
      EXPECT_NE(End.Diagnostic.find(Mode ? "overlap" : "writable"),
                std::string::npos)
          << End.Diagnostic;
    }
    auto Actual = llvm::cantFail(R.readMemory(symbol(R, "scan_first"), 4));
    EXPECT_EQ(llvm::support::endian::read32le(Actual.data()),
              Mode == 2 ? 31U : 0xface1357U);
  }
}

TEST_P(LinuxKernelExecution, StringCopiesReportFullLength) {
  checkStringLengths();
}

TEST_P(LinuxI386Execution, StringCopiesReportFullLength) {
  checkStringLengths();
}

void LinuxKernelExecution::checkStringLengths() {
  for (auto Fixture : {"strings-O0.ko", "strings-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_string_lengths")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("strlcpy"), "0x5");
    EXPECT_EQ(Calls->getString("strlcat"), "0x3");
  }
}

TEST_P(LinuxKernelExecution, NetlinkAttributeCopiesRespectExplicitLength) {
  checkAttributeCopies();
}

TEST_P(LinuxI386Execution, NetlinkAttributeCopiesRespectExplicitLength) {
  checkAttributeCopies();
}

void LinuxKernelExecution::checkAttributeCopies() {
  const std::string Options =
      R"(,"symbol":"guest_attribute_copies","arguments":[)";
  for (auto Fixture : {"strings-O0.ko", "strings-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Options + "0]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("nla_memcpy"), "0x3");
    EXPECT_EQ(Calls->getString("nla_strscpy"), "0x4");
    EXPECT_EQ(Calls->getString("nla_strlcpy"), "0x3");
  }
  for (auto [Mode, Why] : {std::pair{"1", "attribute length"},
                           {"2", "negative nla_memcpy"},
                           {"3", "kernel warning"},
                           {"4", "overlapping netlink attribute"},
                           {"5", "destination is not writable"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("strings-O2.ko", Options + Mode + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, StringHelpersUseKernelByteAndPointerRules) {
  for (auto Fixture : {"strings-O0.ko", "strings-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (auto Name : {"guest_strings", "guest_string_copies"}) {
      SCOPED_TRACE(Name);
      auto Scene =
          create(Fixture,
                 std::string(R"(,"heap":{"size":4096,"fill":165},"symbol":")") +
                     Name + "\"");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      const auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Calls);
      if (llvm::StringRef(Name) == "guest_strings") {
        EXPECT_EQ(Calls->getString("strsep"), "0x5");
        EXPECT_EQ(Calls->getString("strnstr"), "0x4");
      } else {
        EXPECT_EQ(Calls->getString("__memmove"), "0x1");
        EXPECT_EQ(Calls->getString("__memset"), "0x1");
        EXPECT_EQ(Calls->getString("__memcpy"), "0x1");
        const auto *Heap = O.getObject("heap");
        ASSERT_TRUE(Heap);
        EXPECT_EQ(Heap->getString("allocations"), "0x4");
        EXPECT_EQ(Heap->getString("frees"), "0x4");
        EXPECT_EQ(Heap->getString("live"), "0x0");
      }
    }
  }
}

TEST_P(LinuxKernelExecution, StringSearchUsesGKIIntegerWidthForMemscan) {
  for (auto Label :
       {"android12-5.10", "android13-5.10", "android13-5.15", "android14-5.15",
        "android14-6.1", "android15-6.6", "android16-6.12", "android17-6.18"}) {
    SCOPED_TRACE(Label);
    auto Fields =
        (llvm::Twine(R"(,"symbol":"guest_memscan","gki":")") + Label + "\"")
            .str();
    auto Scene = create("strings-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *O = Snapshot.getAsObject();
    const bool Full = llvm::StringRef(Label).ends_with("-5.10");
    EXPECT_EQ(O->getString("return_value"), Full ? "0x2A" : "0x28");
    EXPECT_EQ(O->getString("helper_bytes"), Full ? "0x4" : "0x3");
  }
  auto Scene = create("strings-O2.ko", R"(,"symbol":"guest_memscan")");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto Stop = llvm::cantFail(Scene->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("explicit gki"), std::string::npos);
  auto Snapshot = report(*Scene);
  EXPECT_EQ(
      Snapshot.getAsObject()->getObject("kernel_calls")->getString("memscan"),
      "0x3");
}

TEST_P(LinuxKernelExecution, BinaryCompareStopsAfterTheFirstUnequalPair) {
  for (auto Fixture : {"strings-O0.ko", "strings-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"heap":{"size":8192,"fill":97})",
                        R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    constexpr auto Middle = HeapBase + 4096;
    constexpr auto End = Middle + 4096;
    ASSERT_EQ(llvm::toString(R.writeMemory(Middle - 1, {0, 128, 255})), "");
    ASSERT_EQ(llvm::toString(R.writeMemory(End - 3, {0, 128, 254})), "");
    GuestInvocationRequest Call;
    Call.ABI = ABI;
    Call.Entry = symbol(R, "guest_bcmp");
    auto Check = [&](uint64_t A, uint64_t B, uint64_t Count, bool Different) {
      Call.Arguments = {{A, {}}, {B, {}}, {Count, {}}};
      ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
      auto Stop = llvm::cantFail(R.run());
      ASSERT_TRUE(Stop.Invocation) << Stop.Diagnostic;
      EXPECT_EQ(Stop.Invocation->Value, uint64_t(Different));
    };
    Check(0, 0, 0, false);
    Check(Middle - 1, End - 3, 2, false);
    Check(Middle - 1, End - 3, 3, true);
    Check(End - 3, Middle - 1, 4096, true);
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getObject("kernel_calls")->getString("bcmp"), "0x4");
    EXPECT_EQ(O.getString("helper_bytes"), "0x10");
  }
}

TEST_P(LinuxKernelExecution, StringSearchStopsAtTheMatchOrBound) {
  auto Scene = create("strings-O2.ko", R"(,"heap":{"size":8192,"fill":97})",
                      R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
  constexpr auto Middle = HeapBase + 4096;
  constexpr auto End = Middle + 4096;
  GuestInvocationRequest Call;
  Call.ABI = ABI;
  Call.Entry = symbol(R, "guest_scan_end");
  auto Check = [&](uint64_t Source, uint64_t Mode, uint64_t Expected) {
    Call.Arguments = {{Source, {}}, {Mode, {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Stop = llvm::cantFail(R.run());
    ASSERT_TRUE(Stop.Invocation) << Stop.Diagnostic;
    EXPECT_EQ(Stop.Invocation->Value, Expected);
  };
  ASSERT_EQ(llvm::toString(R.writeMemory(End - 1, {'X'})), "");
  Check(End - 1, 0, End - 1);
  Check(End - 1, 2, 0);
  EXPECT_EQ(report(*Scene).getAsObject()->getString("helper_bytes"), "0x2");
  for (auto At : {Middle, End}) {
    ASSERT_EQ(llvm::toString(R.writeMemory(
                  At - 8, {'a', 'b', 'a', 'b', 'a', 'b', 'a', 'c'})),
              "");
    Check(At - 8, 1, At - 6);
  }
  // An overlapping prefix spans the boundary of two readable pages.
  ASSERT_EQ(llvm::toString(R.writeMemory(
                Middle - 4, {'a', 'b', 'a', 'b', 'a', 'b', 'a', 'c'})),
            "");
  Check(Middle - 4, 1, Middle - 2);
  // No access beyond the matching word even with ULONG_MAX logical bits.
  ASSERT_EQ(llvm::toString(R.writeMemory(End - 8, {0, 0, 0, 0, 0, 0, 0, 128})),
            "");
  Check(End - 8, 16, 63);
  Check(Middle - 4, 16, 0);
}

TEST_P(LinuxKernelExecution, StringFailuresLeaveGuestCanariesIntact) {
  for (auto [Mode, Why] : {std::pair{3, "not readable"},
                           {4, "not writable"},
                           {5, "budget"},
                           {6, "overflow"},
                           {7, "overlapping"},
                           {8, "not readable"},
                           {9, "not writable"},
                           {10, "within its capacity"},
                           {11, "not readable"},
                           {12, "within its capacity"},
                           {13, "bitmap is not readable"},
                           {14, "budget"},
                           {15, "bitmap is not readable"},
                           {16, "bitmap is not readable"},
                           {17, "bitmap is not readable"},
                           {18, "bitmap address overflow"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create(
        "strings-O2.ko",
        R"(,"heap":{"size":4096,"fill":165},"bitmap_abi":{"next_bit_args":3})",
        R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    constexpr auto End = HeapBase + 4096;
    if (Mode == 7)
      ASSERT_EQ(llvm::toString(R.writeMemory(HeapBase, {'a', 'b', 'c', 0})),
                "");
    GuestInvocationRequest Call;
    Call.ABI = ABI;
    Call.Entry = symbol(R, "guest_scan_end");
    Call.Arguments = {{Mode == 7 ? HeapBase : End - 1, {}},
                      {uint64_t(Mode), {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Stop = llvm::cantFail(R.run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    EXPECT_EQ(word(R, End - 8), 0xa5a5a5a5a5a5a5a5ULL);
    if (Mode == 7)
      EXPECT_EQ(word(R, HeapBase), 0xa5a5a5a500636261ULL);
  }
}

void LinuxKernelExecution::checkListUpdates() {
  for (auto Fixture : {"list-O0.ko", "list-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_list","arguments":[0])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    // Two neighbour words per insertion, four words per removal.
    EXPECT_EQ(O.getString("helper_bytes"),
              GetParam().ISA == GuestArchitecture::X86 ? "0x30" : "0x60");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    for (auto Name :
         {"__list_add_valid", "__list_add_valid_or_report",
          "__list_del_entry_valid", "__list_del_entry_valid_or_report"})
      EXPECT_EQ(Calls->getString(Name), "0x1") << Name;
  }
}

TEST_P(LinuxKernelExecution, ListValidationLeavesAllUpdatesToGuestCode) {
  checkListUpdates();
}

TEST_P(LinuxI386Execution, ListValidationLeavesAllUpdatesToGuestCode) {
  checkListUpdates();
}

void LinuxKernelExecution::checkBrokenLists() {
  for (auto [Mode, Why] : {std::pair{1, "aliases a neighbour"},
                           {2, "inconsistent kernel list prev.next"},
                           {3, "inconsistent kernel list next.prev"},
                           {4, "aligned neighbours"},
                           {5, "aligned entry"},
                           {6, "not readable"},
                           {7, "aligned neighbours"},
                           {8, "inconsistent kernel list prev.next"},
                           {9, "inconsistent kernel list next.prev"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("list-O2.ko",
                        std::string(R"(,"symbol":"guest_list","arguments":[)") +
                            std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, ListValidationStopsOnBrokenOrInaccessibleLinks) {
  checkBrokenLists();
}

TEST_P(LinuxI386Execution, ListValidationStopsOnBrokenOrInaccessibleLinks) {
  checkBrokenLists();
}

TEST_P(LinuxKernelExecution, GuestInterruptMaskRoundTripsWithoutHelpers) {
  for (auto Fixture : {"irq-O0.ko", "irq-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_irq_masks")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getString("helper_bytes"), "0x0");
  }
}

constexpr char PacketLayoutI386[] =
    R"(,"sk_buff_layout":{"size":192,"len":84,"data_len":88,"tail":160,"end":164,"head":168,"data":172})";
constexpr char PacketLayout[] =
    R"(,"sk_buff_layout":{"size":232,"len":112,"data_len":116,"tail":188,"end":192,"head":200,"data":208})";

TEST_P(LinuxKernelExecution, PacketAllocationsRequireExclusiveOwnership) {
  checkPacketAllocations();
}

TEST_P(LinuxI386Execution, PacketAllocationsRequireExclusiveOwnership) {
  checkPacketAllocations();
}

void LinuxKernelExecution::checkPacketAllocations() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string Layout =
      Small
          ? R"(,"sk_buff_layout":{"size":64,"len":24,"data_len":28,"tail":40,"end":44,"head":48,"data":52})"
          : R"(,"sk_buff_layout":{"size":96,"len":48,"data_len":52,"tail":64,"end":68,"head":72,"data":80})";
  const std::string Fields =
      Small
          ? R"({"sk":8,"_skb_refdst":12,"destructor":16,"_nfct":20,"cloned":32,"active_extensions":33,"transport_header":34,"mac_header":36,"truesize":56,"users":60,"shared_size":24,"dataref":4})"
          : R"({"sk":16,"_skb_refdst":24,"destructor":32,"_nfct":40,"cloned":56,"active_extensions":57,"transport_header":58,"mac_header":60,"truesize":88,"users":92,"shared_size":32,"dataref":8})";
  const std::string Start =
      R"(,"symbol":"guest_skb_cycle","heap":{"size":4096,"fill":165})" + Layout;
  const std::string Options =
      Start + R"(,"skb_allocator":{"alignment":64,"layout":)" + Fields +
      R"(,"capacities":[{"size":42,"capacity":128},{"size":4096,"capacity":4096}]},"arguments":[)";
  for (auto Fixture : {"skb_alloc-O0.ko", "skb_alloc-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (bool Exhausted : {false, true}) {
      auto Scene = create(Fixture, Options + (Exhausted ? "2]" : "0]"));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Exhausted ? "0x63" : "0x2A");
      const auto *Allocator = O.getObject("skb_allocator");
      ASSERT_TRUE(Allocator);
      ASSERT_TRUE(Allocator->getObject("layout"));
      EXPECT_EQ(Allocator->getObject("layout")->getInteger("users"),
                Small ? 60 : 92);
      const auto *H = O.getObject("heap");
      ASSERT_TRUE(H);
      EXPECT_EQ(H->getString("live"), "0x0");
      EXPECT_EQ(H->getString("allocations"), Exhausted ? "0x0" : "0x4");
      EXPECT_EQ(H->getString("frees"), H->getString("allocations"));
    }
  }
  for (auto [Mode, Why] : {std::pair{"1", "missing __alloc_skb capacity"},
                           {"3", "requires zero flags"},
                           {"4", "NUMA_NO_NODE"},
                           {"5", "linked sk_buff"},
                           {"6", "exclusive sk_buff"},
                           {"7", "exclusive sk_buff"},
                           {"8", "exclusive sk_buff"},
                           {"9", "exclusive sk_buff"},
                           {"10", "exclusive sk_buff"},
                           {"11", "private skb_shared_info"},
                           {"12", "private skb_shared_info"},
                           {"13", "original linear storage"},
                           {"14", "original linear storage"},
                           {"15", "original device or allocator"},
                           {"16", "live __alloc_skb"},
                           {"17", "null socket"},
                           {"18", "exclusive sk_buff"},
                           {"19", "exclusive sk_buff"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("skb_alloc-O2.ko", Options + Mode + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *H = Snapshot.getAsObject()->getObject("heap");
    ASSERT_TRUE(H);
    EXPECT_EQ(H->getString("live"), (llvm::StringRef(Mode) == "16" ||
                                     (Mode[1] == 0 && Mode[0] <= '4'))
                                        ? "0x0"
                                        : "0x1");
  }
  for (auto [From, To] : {std::pair{"\"alignment\":64", "\"alignment\":48"},
                          {"\"size\":4096", "\"size\":42"},
                          {"\"capacity\":128", "\"capacity\":32"},
                          {"\"dataref\":", "\"missing\":"},
                          {"\"users\":", "\"cloned_field\":"}}) {
    std::string Bad = Options + "0]";
    Bad.replace(Bad.rfind(From), llvm::StringRef(From).size(), To);
    auto Scene = create("skb_alloc-O2.ko", Bad);
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

std::string receivePacketLayout(bool Small) {
  const std::string Layout =
      Small
          ? R"(,"sk_buff_layout":{"size":64,"len":24,"data_len":28,"tail":40,"end":44,"head":48,"data":52})"
          : R"(,"sk_buff_layout":{"size":96,"len":48,"data_len":52,"tail":64,"end":68,"head":72,"data":80})";
  const std::string Fields =
      Small
          ? R"({"dev":8,"sk":12,"_skb_refdst":16,"destructor":20,"cloned":32,"active_extensions":33,"transport_header":34,"mac_header":36,"truesize":56,"users":60,"shared_size":24,"dataref":4})"
          : R"({"dev":16,"sk":24,"_skb_refdst":32,"destructor":40,"cloned":56,"active_extensions":57,"transport_header":58,"mac_header":60,"truesize":88,"users":92,"shared_size":32,"dataref":8})";
  return Layout + R"(,"skb_allocator":{"alignment":64,"layout":)" + Fields;
}

TEST_P(LinuxKernelExecution, PacketPurgeValidatesAllOwnersBeforeRelease) {
  checkPacketPurge();
}

TEST_P(LinuxI386Execution, PacketPurgeValidatesAllOwnersBeforeRelease) {
  checkPacketPurge();
}

void LinuxKernelExecution::checkPacketPurge() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string Start =
      R"(,"symbol":"guest_packet_purge","spinlock_layout":"qspinlock")";
  const auto Options =
      Start + R"(,"heap":{"size":4096,"fill":165})" +
      receivePacketLayout(Small) +
      R"(,"capacities":[{"size":42,"capacity":128}],"netdev":{"padding":64,"capacities":[{"size":43,"capacity":256,"head_frag":true}]}},"arguments":[)";
  for (auto Fixture : {"skb_alloc-O0.ko", "skb_alloc-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (bool Empty : {false, true}) {
      auto Scene = create(Fixture, Empty ? Start + R"(,"arguments":[7])"
                                         : Options + "0]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      if (!Empty) {
        const auto *Heap = O.getObject("heap");
        ASSERT_TRUE(Heap);
        EXPECT_EQ(Heap->getString("live"), "0x0");
        EXPECT_EQ(Heap->getString("frees"), "0xC");
        EXPECT_EQ(Heap->getString("allocations"), "0xC");
      }
    }
  }
  for (auto [Mode, Why] : {std::pair{1u, "exclusive sk_buff"},
                           {2u, "purge backlink"},
                           {3u, "purge chain length"},
                           {4u, "original linear storage"},
                           {5u, "head overlaps"},
                           {6u, "live __alloc_skb"}}) {
    SCOPED_TRACE(Mode);
    auto Scene =
        create("skb_alloc-O2.ko", Options + std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto Stop = llvm::cantFail(R.run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *Heap = Snapshot.getAsObject()->getObject("heap");
    ASSERT_TRUE(Heap);
    EXPECT_EQ(Heap->getString("live"), "0x3");
    EXPECT_EQ(Heap->getString("frees"), "0x0");
    const unsigned W = Small ? 4 : 8;
    auto First = llvm::cantFail(R.readMemory(HeapBase, 2 * W));
    auto Head = Small ? read32le(First.data() + W) : read64le(First.data() + W);
    ASSERT_NE(Head, 0u);
    auto Links = llvm::cantFail(R.readMemory(Head, 2 * W + 4));
    EXPECT_EQ(Small ? read32le(Links.data()) : read64le(Links.data()),
              HeapBase);
    EXPECT_EQ(read32le(Links.data() + 2 * W), Mode == 3 ? 2u : 3u);
  }
}

TEST_P(LinuxKernelExecution, PacketReleaseHonorsGuestInterruptMask) {
  checkPacketRelease();
}

TEST_P(LinuxI386Execution, PacketReleaseHonorsGuestInterruptMask) {
  checkPacketRelease();
}

void LinuxKernelExecution::checkPacketRelease() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string Layout =
      Small
          ? R"(,"sk_buff_layout":{"size":112,"len":72,"data_len":76,"tail":88,"end":92,"head":96,"data":100})"
          : R"(,"sk_buff_layout":{"size":144,"len":96,"data_len":100,"tail":112,"end":116,"head":120,"data":128})";
  const std::string Fields =
      Small
          ? R"({"sk":12,"_skb_refdst":64,"destructor":68,"cloned":80,"active_extensions":81,"transport_header":82,"mac_header":84,"truesize":104,"users":108,"shared_size":24,"dataref":4)"
          : R"({"sk":24,"_skb_refdst":80,"destructor":88,"cloned":104,"active_extensions":105,"transport_header":106,"mac_header":108,"truesize":136,"users":140,"shared_size":32,"dataref":8)";
  auto Options = [&](std::string CB, unsigned Mode) {
    return R"(,"symbol":"guest_packet_release","heap":{"fill":165,"size":4096})" +
           Layout + R"(,"skb_allocator":{"alignment":64,"layout":)" + Fields +
           CB +
           R"(},"capacities":[{"size":42,"capacity":128}]},"arguments":[)" +
           std::to_string(Mode) + "]";
  };
  const std::string Control = Small ? R"(,"cb":16)" : R"(,"cb":32)";
  for (auto Fixture : {"skb_alloc-O0.ko", "skb_alloc-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {0u, 1u, 4u}) {
      auto Scene = create(Fixture, Options(Mode == 1 ? "" : Control, Mode));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Mode == 4 ? "0x63" : "0x2A");
      const auto *Allocator = O.getObject("skb_allocator");
      ASSERT_TRUE(Allocator);
      const auto *Queue = Allocator->getObject("tx_completion");
      if (Mode == 1) {
        EXPECT_FALSE(Queue);
      } else {
        ASSERT_TRUE(Queue);
        EXPECT_EQ(Queue->getInteger("pending"), Mode == 4 ? 8 : 4);
        ASSERT_TRUE(Queue->getString("head"));
        EXPECT_NE(Queue->getString("head"), "0x0");
      }
      const auto *Heap = O.getObject("heap");
      ASSERT_TRUE(Heap);
      EXPECT_EQ(Heap->getString("live"), Mode == 1   ? "0x0"
                                         : Mode == 4 ? "0x8"
                                                     : "0x4");
      EXPECT_EQ(Heap->getString("failed"), Mode == 4 ? "0x1" : "0x0");
      EXPECT_EQ(Heap->getString("frees"), "0x2");
    }
  }
  for (auto [Mode, Why] : {std::pair{0u, "layout.cb"},
                           {2u, "exclusive sk_buff"},
                           {3u, "live __alloc_skb"}}) {
    auto Scene = create("skb_alloc-O2.ko", Options(Mode ? Control : "", Mode));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
  }
  for (auto Bad : {R"(,"cb":4)", R"(,"cb":33)", R"(,"cb":64)"}) {
    auto Scene = create("skb_alloc-O2.ko", Options(Bad, 0));
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, ReceivePacketAllocationReservesHeadroom) {
  checkReceivePackets();
}

TEST_P(LinuxI386Execution, ReceivePacketAllocationReservesHeadroom) {
  checkReceivePackets();
}

void LinuxKernelExecution::checkReceivePackets() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  auto Options =
      R"(,"symbol":"guest_netdev_cycle","heap":{"size":4096,"fill":165})" +
      receivePacketLayout(Small) +
      R"(,"netdev":{"padding":64,"capacities":[{"size":42,"capacity":256,"head_frag":false},{"size":43,"capacity":256,"head_frag":true},{"size":4096,"capacity":4352,"head_frag":true}]}},"arguments":[)";
  for (auto Fixture : {"skb_alloc-O0.ko", "skb_alloc-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (bool Exhausted : {false, true}) {
      auto Scene = create(Fixture, Options + (Exhausted ? "3]" : "0]"));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Exhausted ? "0x63" : "0x2A");
      const auto *Allocator = O.getObject("skb_allocator");
      ASSERT_TRUE(Allocator);
      ASSERT_TRUE(Allocator->getObject("netdev"));
      EXPECT_EQ(Allocator->getObject("netdev")->getInteger("padding"), 64);
      const auto *H = O.getObject("heap");
      ASSERT_TRUE(H);
      EXPECT_EQ(H->getString("live"), "0x0");
      EXPECT_EQ(H->getString("frees"), Exhausted ? "0x0" : "0x2");
    }
  }
  for (auto [Mode, Why] :
       {std::pair{"1", "missing __netdev_alloc_skb capacity"},
        {"2", "exclusive sk_buff"}}) {
    auto Scene = create("skb_alloc-O2.ko", Options + Mode + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
  }
  for (auto [From, To] : {std::pair{"\"padding\":64", "\"padding\":24"},
                          {"\"size\":43", "\"size\":42"},
                          {"\"capacity\":256", "\"capacity\":64"},
                          {"\"head_frag\":true", "\"head_frag\":1"},
                          {"\"dev\":", "\"unknown\":"}}) {
    std::string Bad = Options + "0]";
    Bad.replace(Bad.rfind(From), llvm::StringRef(From).size(), To);
    auto Scene = create("skb_alloc-O2.ko", Bad);
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, PacketCursorsKeepPayloadAndFragmentBoundaries) {
  checkPacketCursors();
}

TEST_P(LinuxI386Execution, PacketCursorsKeepPayloadAndFragmentBoundaries) {
  checkPacketCursors();
}

void LinuxKernelExecution::checkPacketCursors() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  for (auto Fixture : {"skb-O0.ko", "skb-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene =
        create(Fixture, std::string(Small ? PacketLayoutI386 : PacketLayout) +
                            R"(,"symbol":"guest_packet","arguments":[0])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getString("helper_bytes"), Small ? "0xC8" : "0x108");
    const auto *Layout = O.getObject("sk_buff_layout");
    ASSERT_TRUE(Layout);
    EXPECT_EQ(Layout->getInteger("tail"), Small ? 160 : 188);
    EXPECT_EQ(Layout->getInteger("data"), Small ? 172 : 208);
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("skb_put"), "0x1");
    EXPECT_EQ(Calls->getString("skb_push"), "0x2");
    EXPECT_EQ(Calls->getString("skb_pull"), "0x3");
    EXPECT_EQ(Calls->getString("skb_trim"), "0x2");
  }
}

TEST_P(LinuxKernelExecution, PacketCopyUsesHeadroomAndTheLinearPrefix) {
  checkPacketCopy();
}

TEST_P(LinuxI386Execution, PacketCopyUsesHeadroomAndTheLinearPrefix) {
  checkPacketCopy();
}

void LinuxKernelExecution::checkPacketCopy() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  for (auto Fixture : {"skb-O0.ko", "skb-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene =
        create(Fixture, std::string(Small ? PacketLayoutI386 : PacketLayout) +
                            R"(,"symbol":"guest_packet","arguments":[9])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    // Three full headers, three length-only checks and 11 bytes each way.
    EXPECT_EQ(O.getString("helper_bytes"), Small ? "0x6A" : "0x82");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("skb_copy_bits"), "0x6");
  }
}

TEST_P(LinuxKernelExecution, NetlinkAttributesKeepPayloadAndCheckTailroom) {
  checkPacketAttributes();
}

TEST_P(LinuxI386Execution, NetlinkAttributesKeepPayloadAndCheckTailroom) {
  checkPacketAttributes();
}

void LinuxKernelExecution::checkPacketAttributes() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  auto Options = std::string(Small ? PacketLayoutI386 : PacketLayout) +
                 R"(,"symbol":"guest_attributes","arguments":[)";
  for (auto Fixture : {"skb-O0.ko", "skb-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Options + "0]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("nla_put"), "0x3");
    EXPECT_EQ(Calls->getString("nla_put_64bit"), "0x1");
    EXPECT_EQ(Calls->getString("nla_put_nohdr"), "0x2");
    EXPECT_EQ(Calls->getString("nla_reserve"), "0x3");
    EXPECT_EQ(Calls->getString("nla_reserve_64bit"), "0x1");
    EXPECT_EQ(Calls->getString("nla_reserve_nohdr"), "0x1");
  }
  for (auto [Mode, Why] : {std::pair{"1", "attribute length"},
                           {"2", "attribute length"},
                           {"3", "source is not readable"},
                           {"4", "overlapping netlink attribute"},
                           {"5", "linear sk_buff"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("skb-O2.ko", Options + Mode + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, PacketCursorRejectsIncompleteOrInvalidState) {
  checkPacketCursorRefusals();
}

TEST_P(LinuxI386Execution, PacketCursorRejectsIncompleteOrInvalidState) {
  checkPacketCursorRefusals();
}

void LinuxKernelExecution::checkPacketCursorRefusals() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  for (auto [Mode, Why] : {std::pair{"1", "tailroom"},
                           {"2", "headroom"},
                           {"3", "fragmented data"},
                           {"4", "inconsistent sk_buff"},
                           {"5", "linear sk_buff"},
                           {"6", "length overflow"},
                           {"7", "invalid sk_buff address"},
                           {"8", "data_len exceeds len"},
                           {"10", "headroom"},
                           {"11", "fragmented data"},
                           {"12", "nonnegative int lengths"},
                           {"13", "overlapping skb_copy_bits"},
                           {"14", "destination is not writable"}}) {
    SCOPED_TRACE(Mode);
    auto Scene =
        create("skb-O2.ko",
               std::string(Small ? PacketLayoutI386 : PacketLayout) +
                   R"(,"symbol":"guest_packet","arguments":[)" + Mode + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
  }
  auto Missing =
      create("skb-O2.ko", R"(,"symbol":"guest_packet","arguments":[0])");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  auto Stop = llvm::cantFail(Missing->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("sk_buff_layout"), std::string::npos);
  EXPECT_EQ(report(*Missing).getAsObject()->getString("helper_bytes"), "0x0");
  if (Small) {
    auto Bad = create(
        "skb-O2.ko",
        R"(,"sk_buff_layout":{"size":192,"len":84,"data_len":88,"tail":160,"end":164,"head":168,"data":170})");
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("sk_buff_layout"),
              std::string::npos);
    return;
  }
  for (
      auto Field :
      {R"(,"sk_buff_layout":{})",
       R"(,"sk_buff_layout":{"size":232,"len":112,"data_len":112,"tail":188,"end":192,"head":200,"data":208})",
       R"(,"sk_buff_layout":{"size":232,"len":112,"data_len":116,"tail":188,"end":192,"head":196,"data":208})",
       R"(,"sk_buff_layout":{"size":208,"len":112,"data_len":116,"tail":188,"end":192,"head":200,"data":208})"}) {
    auto Invalid = create("skb-O2.ko", Field);
    ASSERT_FALSE(bool(Invalid)) << Field;
    EXPECT_NE(llvm::toString(Invalid.takeError()).find("sk_buff_layout"),
              std::string::npos);
  }
  auto Linked = create("consumer.ko", std::string(PacketLayout) +
                                          R"(,"kernel_id":"provider")");
  ASSERT_FALSE(bool(Linked));
  EXPECT_NE(llvm::toString(Linked.takeError()).find("without kernel_id"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, PacketCursorChecksRoomBeforeWritingEitherField) {
  auto Scene =
      create("skb-O2.ko",
             std::string(PacketLayout) + R"(,"heap":{"size":4096,"fill":0})",
             R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
  std::vector<uint8_t> Header(232, 0xa5);
  write32le(Header.data() + 112, 12);
  write32le(Header.data() + 116, 0);
  write32le(Header.data() + 188, 20);
  write32le(Header.data() + 192, 40);
  write64le(Header.data() + 200, HeapBase + 512);
  write64le(Header.data() + 208, HeapBase + 520);
  ASSERT_EQ(llvm::toString(R.writeMemory(HeapBase, Header)), "");
  GuestInvocationRequest Call;
  Call.ABI = ABI;
  Call.Entry = symbol(R, "guest_packet_cursor");
  // An empty packet's length fits on this page, but tail and the pointers
  // would fall on the next, unmapped page. Both paths stop at len.
  for (auto Op : {2u, 3u}) {
    Call.Arguments = {{HeapBase + 4096 - 120, {}}, {Op, {}}, {1, {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto NoChange = llvm::cantFail(R.run());
    ASSERT_TRUE(NoChange.Invocation) << NoChange.Diagnostic;
    EXPECT_EQ(NoChange.Invocation->Value, 0u);
  }
  Call.Arguments = {{HeapBase, {}}, {0, {}}, {0x100000014ull, {}}};
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Success = llvm::cantFail(R.run());
  ASSERT_TRUE(Success.Invocation) << Success.Diagnostic;
  EXPECT_EQ(Success.Invocation->Value, HeapBase + 532);
  write32le(Header.data() + 112, 32);
  write32le(Header.data() + 188, 40);
  EXPECT_EQ(llvm::cantFail(R.readMemory(HeapBase, Header.size())), Header);
  Call.Arguments = {{HeapBase, {}}, {0, {}}, {1, {}}};
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Failed = llvm::cantFail(R.run());
  ASSERT_EQ(Failed.State, ExecutionRunState::Failed);
  EXPECT_NE(Failed.Diagnostic.find("tailroom"), std::string::npos);
  EXPECT_EQ(llvm::cantFail(R.readMemory(HeapBase, Header.size())), Header);
}

TEST_P(LinuxKernelExecution, PacketQueuesPreservePayloadLinksAndInterruptMask) {
  checkPacketQueues();
}

TEST_P(LinuxI386Execution, PacketQueuesPreservePayloadLinksAndInterruptMask) {
  checkPacketQueues();
}

void LinuxKernelExecution::checkPacketQueues() {
  for (auto Fixture : {"skb_queue-O0.ko", "skb_queue-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(
        Fixture,
        R"(,"spinlock_layout":"qspinlock","symbol":"guest_queue_round_trip")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_FALSE(O.get("sk_buff_layout"));
    auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("skb_queue_tail"), "0x2");
    EXPECT_EQ(Calls->getString("skb_queue_head"), "0x2");
    EXPECT_EQ(Calls->getString("skb_unlink"), "0x1");
    EXPECT_EQ(Calls->getString("skb_dequeue"), "0x2");
    EXPECT_EQ(Calls->getString("skb_dequeue_tail"), "0x3");
  }
  auto Missing =
      create("skb_queue-O2.ko", R"(,"symbol":"guest_queue_round_trip")");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  auto Stop = llvm::cantFail(Missing->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("spinlock_layout"), std::string::npos);
  EXPECT_EQ(report(*Missing).getAsObject()->getString("helper_bytes"), "0x0");
}

TEST_P(LinuxKernelExecution, PacketQueueRejectsInvalidLinksBeforeAnyStore) {
  checkPacketQueueRefusals();
}

TEST_P(LinuxI386Execution, PacketQueueRejectsInvalidLinksBeforeAnyStore) {
  checkPacketQueueRefusals();
}

void LinuxKernelExecution::checkPacketQueueRefusals() {
  // Head at 0, three packets at 64, 128 and 192, detached node at 256.
  constexpr auto A = HeapBase + 64, B = HeapBase + 128, C = HeapBase + 192;
  constexpr auto Detached = HeapBase + 256;
  std::vector<uint8_t> Good(288, 0xa5);
  const unsigned W = GetParam().ISA == GuestArchitecture::X86 ? 4 : 8;
  const unsigned Length = 2 * W;
  auto Write = [W](uint8_t *Out, uint64_t Value) {
    if (W == 4)
      write32le(Out, uint32_t(Value));
    else
      write64le(Out, Value);
  };
  auto Link = [&](unsigned Offset, uint64_t Next, uint64_t Prev) {
    Write(Good.data() + Offset, Next);
    Write(Good.data() + Offset + W, Prev);
  };
  Link(0, A, C);
  write32le(Good.data() + Length, 3);
  write32le(Good.data() + Length + 4, 0);
  Link(64, B, HeapBase);
  Link(128, C, A);
  Link(192, HeapBase, B);
  Link(256, 0, 0);
  auto Reject = [&](unsigned Op, uint64_t Packet, unsigned Offset,
                    uint64_t Value, const char *Why) {
    SCOPED_TRACE(Why);
    auto Scene = create(
        "skb_queue-O2.ko",
        R"(,"spinlock_layout":"qspinlock","heap":{"size":4096,"fill":0})",
        R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    auto Bytes = Good;
    Write(Bytes.data() + Offset, Value);
    ASSERT_EQ(llvm::toString(R.writeMemory(HeapBase, Bytes)), "");
    GuestInvocationRequest Call;
    Call.ABI = ABI;
    Call.Entry = symbol(R, "guest_packet_queue");
    if (!Packet)
      Packet = symbol(R, "guest_readonly_links");
    Call.Arguments = {{HeapBase, {}}, {Packet, {}}, {Op, {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Stop = llvm::cantFail(R.run());
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    EXPECT_EQ(llvm::cantFail(R.readMemory(HeapBase, Bytes.size())), Bytes);
  };
  Reject(0, Detached, Length + 4, 1, "uncontended");
  Reject(1, Detached, Length, UINT32_MAX, "length overflow");
  Reject(1, A, Length, 3, "detached");
  Reject(0, HeapBase + Length, Length, 3, "packet address");
  Reject(0, Detached + 1, Length, 3, "packet address");
  Reject(0, W == 4 ? uint64_t(UINT32_MAX - 3) : ~uint64_t(7), Length, 3,
         "packet address");
  Reject(1, 0, Length, 3, "not writable");
  Reject(2, Detached, Length, 0, "empty");
  Reject(3, Detached, Length, 1, "endpoints");
  Reject(2, Detached, 64 + W, B, "sentinel");
  Reject(2, Detached, 64, A, "neighbours");
  Reject(3, Detached, 128, A, "backlinks");
  Reject(4, Detached, Length, 3, "not in the queue");
  Reject(4, B, 64, A, "chain");
}

TEST_P(LinuxKernelExecution, RCUReadNestingTracksTheCurrentTask) {
  checkRCURead();
}

TEST_P(LinuxI386Execution, RCUReadNestingTracksTheCurrentTask) {
  checkRCURead();
}

void LinuxKernelExecution::checkRCURead() {
  const bool Arm = GetParam().ISA == GuestArchitecture::AArch64;
  const std::string Task =
      Arm ? R"(,"current_task":{"size":4096},"rcu_read":{"task":"current_task")"
          : R"(,"heap":{"size":4096,"fill":0},"rcu_read":{"task":"0x60000000")";
  const auto Start = R"(,"symbol":"guest_rcu")" + Task;
  const auto Options =
      Start + R"(,"nesting_offset":16,"special_offset":20},"arguments":[)" +
      (Arm ? "0," : R"("0x60000000",)");
  for (auto Fixture : {"rcu-O0.ko", "rcu-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 4; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Scene = create(Fixture, Options + std::to_string(Mode) + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Mode == 4 ? "rcu_read_unlock_special"
                                                 : "rcu_read_lock_nesting"),
                  std::string::npos)
            << Stop.Diagnostic;
      } else {
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      }
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      const auto *Reader = O.getObject("rcu_read");
      ASSERT_TRUE(Reader);
      uint64_t Base = 0;
      ASSERT_FALSE(
          Reader->getString("task").value_or("").getAsInteger(0, Base));
      if (Arm)
        EXPECT_EQ(O.getString("current_task_base"), Reader->getString("task"));
      else
        EXPECT_EQ(Base, HeapBase);
      EXPECT_EQ(Reader->getInteger("nesting_offset"), 16);
      EXPECT_EQ(Reader->getInteger("special_offset"), 20);
      auto Bytes = llvm::cantFail(Scene->Run->readMemory(Base + 16, 8));
      constexpr uint32_t Depth[] = {0, 0, 0x3fffffff, UINT32_MAX, 1};
      EXPECT_EQ(read32le(Bytes.data()), Depth[Mode]);
      EXPECT_EQ(read32le(Bytes.data() + 4), Mode == 4 ? 1u : 0u);
      if (!Mode)
        EXPECT_EQ(O.getString("return_value"), "0x2A");
    }
  }
  for (auto Bad :
       {R"(,"nesting_offset":16})",
        R"(,"nesting_offset":14,"special_offset":20})",
        R"(,"nesting_offset":16,"special_offset":16})",
        R"(,"nesting_offset":16,"special_offset":65536})",
        R"(,"nesting_offset":16,"special_offset":20},"mutex_owner":8192)"}) {
    auto Scene = create("rcu-O2.ko", Start + Bad);
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, WaitEventChecksTaskStateAndQueueOwnership) {
  checkWaitEvent();
}
TEST_P(LinuxI386Execution, WaitEventChecksTaskStateAndQueueOwnership) {
  checkWaitEvent();
}

void LinuxKernelExecution::checkWaitEvent() {
  auto Create = [&](const char *File, unsigned Mode) {
    std::string Fields = R"(,"symbol":"guest_wait_event","arguments":[)";
    Fields += std::to_string(Mode);
    Fields +=
        R"(],"heap":{"size":4096,"fill":0},"spinlock_layout":"qspinlock",)"
        R"("wait_event":{"task":"0x60000000","state_offset":16,)"
        R"("wake_function":"0x51000200","prepare":[{"state":1},)"
        R"({"state":2},{"state":258},{"state":1,"interrupted":true}]})";
    return create(File, Fields);
  };
  for (auto File : {"wait_event-O0.ko", "wait_event-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = Create(File, 0);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto *E = Root.getObject("wait_event");
    ASSERT_NE(E, nullptr);
    EXPECT_EQ(E->getString("initializations"), "0x3");
    EXPECT_EQ(E->getString("finishes"), "0x3");
    EXPECT_EQ(E->getString("interruptions"), "0x1");
    EXPECT_EQ(E->getString("consumed"), "0x4");
    EXPECT_EQ(E->getString("remaining"), "0x0");
    EXPECT_EQ(E->getInteger("state"), 0);
    EXPECT_EQ(E->getString("active_entry"), "0x0");
    EXPECT_EQ(E->getString("active_head"), "0x0");
  }
  const char *Errors[] = {"",
                          "invalid or active init_wait_entry",
                          "task or callback mismatch",
                          "task or callback mismatch",
                          "requires an initialized entry",
                          "unexpected wait_event task state",
                          "prepare observation",
                          "ownership mismatch",
                          "active init_wait_entry",
                          "requires finish_wait",
                          "cannot reset an active",
                          "exhausted wait_event"};
  for (unsigned Mode = 1; Mode < std::size(Errors); ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = Create("wait_event-O2.ko", Mode);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Errors[Mode]), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *E = Snapshot.getAsObject()->getObject("wait_event");
    ASSERT_NE(E, nullptr);
    EXPECT_EQ(E->getString("consumed"), Mode < 7    ? "0x0"
                                        : Mode < 11 ? "0x1"
                                                    : "0x4");
    EXPECT_EQ(E->getInteger("state"), Mode >= 7 && Mode < 11 ? 1 : 0);
  }
}

TEST_P(LinuxKernelExecution, WaitEventDistinguishesTimeExpiryFromWakes) {
  checkTimedWait();
}
TEST_P(LinuxI386Execution, WaitEventDistinguishesTimeExpiryFromWakes) {
  checkTimedWait();
}

void LinuxKernelExecution::checkTimedWait() {
  auto Create = [&](const char *File, unsigned Mode) {
    std::string Fields = R"(,"symbol":"guest_timed_wait","arguments":[)";
    Fields += std::to_string(Mode);
    Fields += R"(],"heap":{"size":4096,"fill":0},"spinlock_layout":"qspinlock",
      "jiffies":7,"monotonic_ns":1,
      "wait_event":{"task":"0x60000000","state_offset":16,
      "wake_function":"0x51000200","prepare":[)";
    Fields += Mode == 1 || Mode == 3 ? R"({"state":1,"resume":"timeout"},)"
                                     : R"({"state":1,"resume":"event"},)";
    Fields += R"({"state":1,"resume":"timeout"},{"state":1},
         {"state":258,"resume":"signal"},{"state":258,"interrupted":true}]})";
    if (Mode != 5) {
      Fields +=
          R"(,"delays":[{"op":"schedule_timeout","timeout":5,"elapsed_ns":20,"ticks":2,"state":)";
      Fields += Mode == 4 ? "2" : "1";
      Fields +=
          R"(},{"op":"schedule_timeout","timeout":3,"elapsed_ns":40,"ticks":4,"state":1},
        {"op":"schedule_timeout","timeout":3,"elapsed_ns":10,"ticks":1,"state":258}])";
    }
    return create(File, Fields);
  };
  for (auto File : {"wait_event-O0.ko", "wait_event-O2.ko"}) {
    auto Scene = Create(File, 0);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getString("monotonic_ns"), "0x47");
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 14u);
    EXPECT_EQ(O.getObject("delays")->getString("consumed"), "0x3");
    const auto *W = O.getObject("wait_event");
    ASSERT_TRUE(W);
    EXPECT_EQ(W->getString("consumed"), "0x5");
    EXPECT_EQ(W->getString("active_entry"), "0x0");
    EXPECT_EQ(W->getInteger("state"), 0);
    for (auto Key : {"event_wakes", "signal_wakes", "timeout_wakes", "finishes",
                     "interruptions"})
      EXPECT_EQ(W->getString(Key), "0x1") << Key;
  }
  const char *Errors[] = {"", "requires an expired", "callback mismatch",
                          "requires an expired", "state disagrees"};
  for (unsigned Mode = 1; Mode < std::size(Errors); ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = Create("wait_event-O2.ko", Mode);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed) << Stop.Diagnostic;
    EXPECT_NE(Stop.Diagnostic.find(Errors[Mode]), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getObject("delays")->getString("consumed"), "0x0");
    EXPECT_EQ(O.getString("monotonic_ns"), "0x1");
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 7u);
    const auto *W = O.getObject("wait_event");
    ASSERT_TRUE(W);
    EXPECT_EQ(W->getInteger("state"), 1);
    EXPECT_NE(W->getString("active_entry"), "0x0");
    EXPECT_EQ(W->getString("timeout_wakes"), "0x0");
  }
  auto Missing = Create("wait_event-O2.ko", 5);
  ASSERT_FALSE(bool(Missing));
  EXPECT_NE(
      llvm::toString(Missing.takeError()).find("requires schedule_timeout"),
      std::string::npos);
}

TEST_P(LinuxKernelExecution, WaitEventResumesOnlyRecordedCalls) {
  checkWaitResume();
}
TEST_P(LinuxI386Execution, WaitEventResumesOnlyRecordedCalls) {
  checkWaitResume();
}

void LinuxKernelExecution::checkWaitResume() {
  auto Create = [&](const char *File, unsigned Mode) {
    std::string Fields = R"(,"symbol":"guest_wait_resume","arguments":[)";
    Fields += std::to_string(Mode);
    Fields +=
        R"(],"heap":{"size":4096,"fill":0},"spinlock_layout":"qspinlock",)"
        R"("wait_event":{"task":"0x60000000","state_offset":16,)"
        R"("wake_function":"0x51000200","prepare":[)";
    Fields +=
        Mode == 7 ? R"({"state":2},)" : R"({"state":2,"resume":"event"},)";
    Fields +=
        R"({"state":8450,"resume":"signal"},{"state":8450,"interrupted":true}]})";
    return create(File, Fields);
  };
  for (auto File : {"wait_event-O0.ko", "wait_event-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = Create(File, 0);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &Root = *Snapshot.getAsObject();
    EXPECT_EQ(Root.getString("return_value"), "0x2A");
    auto *E = Root.getObject("wait_event");
    ASSERT_NE(E, nullptr);
    EXPECT_EQ(E->getString("event_wakes"), "0x1");
    EXPECT_EQ(E->getString("signal_wakes"), "0x1");
    EXPECT_EQ(E->getString("interruptions"), "0x1");
    EXPECT_EQ(E->getString("finishes"), "0x0");
    EXPECT_EQ(E->getString("consumed"), "0x3");
    EXPECT_EQ(E->getInteger("state"), 0);
    EXPECT_EQ(E->getString("active_entry"), "0x0");
    ASSERT_NE(Root.getObject("kernel_calls"), nullptr);
    EXPECT_EQ(Root.getObject("kernel_calls")->getString("schedule"), "0x2");
  }
  const char *Errors[] = {"",
                          "schedule requires an active",
                          "missing schedule",
                          "callback mismatch",
                          "schedule requires an active",
                          "signal wake must",
                          "schedule requires an active",
                          "unexpected schedule"};
  for (unsigned Mode = 1; Mode < std::size(Errors); ++Mode) {
    SCOPED_TRACE(Mode);
    auto Scene = Create("wait_event-O2.ko", Mode);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Errors[Mode]), std::string::npos)
        << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *E = Snapshot.getAsObject()->getObject("wait_event");
    ASSERT_NE(E, nullptr);
    EXPECT_EQ(E->getString("interruptions"), "0x0");
    EXPECT_EQ(E->getString("finishes"), "0x0");
    EXPECT_EQ(E->getString("event_wakes"),
              Mode >= 4 && Mode <= 6 ? "0x1" : "0x0");
    EXPECT_EQ(E->getString("signal_wakes"),
              Mode == 5 || Mode == 6 ? "0x1" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, WaitQueuesFollowBranchFlagsAndReturnTypes) {
  constexpr struct {
    const char *Fields;
    unsigned Flag;
    bool Count, Separate;
  } Cases[] = {
      {R"(,"gki":"android12-5.10")", 0, false, false},
      {R"(,"gki":"android13-5.10")", 0, false, false},
      {R"(,"gki":"android13-5.15")", 32, false, false},
      {R"(,"gki":"android14-5.15")", 32, false, false},
      {R"(,"gki":"android14-6.1")", 32, true, false},
      {R"(,"gki":"android15-6.6")", 32, true, false},
      {R"(,"gki":"android16-6.12")", 16, true, false},
      {R"(,"gki":"android17-6.18")", 16, true, true},
      {R"(,"waitqueue_abi":{"priority_flag":"0x20","wake_returns_count":false,"separate_exclusive":false})",
       32, false, false}};
  for (auto Fixture : {"wait-O0.ko", "wait-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (auto [Fields, Flag, Count, Separate] : Cases) {
      SCOPED_TRACE(Fields);
      auto Config = std::string(Fields) + R"(,"spinlock_layout":"qspinlock")";
      auto Scene =
          create(Fixture,
                 Config + R"(,"symbol":"guest_wait_round_trip","arguments":[)" +
                     std::to_string(Flag) + (Separate ? ",1]" : ",0]"));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      auto *A = O.getObject("waitqueue_abi");
      ASSERT_TRUE(A);
      EXPECT_EQ(A->getInteger("priority_flag"), Flag);
      EXPECT_EQ(A->getBoolean("wake_returns_count"), Count);
      EXPECT_EQ(A->getBoolean("separate_exclusive"), Separate);
      auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Calls);
      for (auto Name : {"__init_waitqueue_head", "__init_swait_queue_head",
                        "__wake_up_sync", "__wake_up_sync_key",
                        "add_wait_queue", "add_wait_queue_exclusive"})
        EXPECT_EQ(Calls->getString(Name), "0x1") << Name;
      EXPECT_EQ(Calls->getString("remove_wait_queue"), Separate ? "0x5"
                                                       : Flag   ? "0x3"
                                                                : "0x2");
      if (Separate)
        EXPECT_EQ(Calls->getString("add_wait_queue_priority_exclusive"), "0x3");
      if (Count) {
        auto Wake = create(Fixture, Config + R"(,"symbol":"guest_wake_count")");
        ASSERT_TRUE(bool(Wake)) << llvm::toString(Wake.takeError());
        Stop = llvm::cantFail(Wake->Run->run());
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(report(*Wake).getAsObject()->getString("return_value"),
                  "0x2A");
      }
    }
  }
}

TEST_P(LinuxI386Execution, WaitQueueUsesGuestPointersAndExplicitABI) {
  for (auto Fixture : {"wait-O0.ko", "wait-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (auto Flag : {0, 16, 32}) {
      SCOPED_TRACE(Flag);
      bool Separate = Flag == 16;
      auto Fields =
          R"(,"spinlock_layout":"qspinlock","waitqueue_abi":{"priority_flag":)" +
          std::to_string(Flag) +
          R"(,"wake_returns_count":true,"separate_exclusive":)" +
          (Separate ? "true}" : "false}");
      for (auto Entry : {R"(,"symbol":"guest_wait_round_trip","arguments":[)" +
                             std::to_string(Flag) + (Separate ? ",1]" : ",0]"),
                         std::string(R"(,"symbol":"guest_wake_count")")}) {
        auto Scene = create(Fixture, Fields + Entry);
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Stop = llvm::cantFail(Scene->Run->run());
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        auto Snapshot = report(*Scene);
        auto &O = *Snapshot.getAsObject();
        EXPECT_EQ(O.getString("return_value"), "0x2A");
        EXPECT_EQ(O.getObject("waitqueue_abi")->getInteger("priority_flag"),
                  Flag);
      }
    }
  }
}

TEST_P(LinuxKernelExecution, WaitQueueRequiresKnownABIForVariantOperations) {
  using Problem = std::pair<const char *, const char *>;
  for (
      auto [Fields, Why] :
      {Problem{R"(,"waitqueue_abi":{})", "spinlock_layout"},
       Problem{
           R"(,"spinlock_layout":"qspinlock","gki":"android14-6.1","waitqueue_abi":{})",
           "choose"},
       Problem{R"(,"spinlock_layout":"qspinlock","waitqueue_abi":{})",
               "priority_flag"},
       Problem{
           R"(,"spinlock_layout":"qspinlock","waitqueue_abi":{"priority_flag":17,"wake_returns_count":true,"separate_exclusive":false})",
           "priority_flag"},
       Problem{
           R"(,"spinlock_layout":"qspinlock","waitqueue_abi":{"priority_flag":32,"wake_returns_count":true,"separate_exclusive":true})",
           "separate_exclusive"},
       Problem{
           R"(,"spinlock_layout":"qspinlock","waitqueue_abi":{"priority_flag":16,"wake_returns_count":0,"separate_exclusive":false})",
           "wake_returns_count"}}) {
    auto Bad = create("wait-O2.ko", Fields);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find(Why), std::string::npos);
  }
  for (
      auto [Fields, Why] :
      {Problem{R"(,"symbol":"guest_wake_count")", "spinlock_layout"},
       Problem{R"(,"spinlock_layout":"qspinlock","symbol":"guest_wake_count")",
               "waitqueue_abi"},
       Problem{
           R"(,"spinlock_layout":"qspinlock","symbol":"guest_wait_round_trip","arguments":[32,0],"gki":"android12-5.10")",
           "add_wait_queue_priority"}}) {
    auto Scene = create("wait-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, WaitQueueRejectsInvalidUpdatesBeforeAnyStore) {
  checkWaitQueueRefusals();
}

TEST_P(LinuxI386Execution, WaitQueueRejectsInvalidUpdatesBeforeAnyStore) {
  checkWaitQueueRefusals();
}

void LinuxKernelExecution::checkWaitQueueRefusals() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const unsigned Width = Small ? 4 : 8, Links = 3 * Width;
  constexpr auto A = HeapBase + 64, B = HeapBase + 128, Other = HeapBase + 192;
  const auto Head = HeapBase + Width;
  std::vector<uint8_t> Good(4096, 0xa5);
  auto List = [&](unsigned Offset, uint64_t Next, uint64_t Prev) {
    writeGuestWord(Good.data() + Offset, Next);
    writeGuestWord(Good.data() + Offset + Width, Prev);
  };
  write32le(Good.data(), 0);
  write32le(Good.data() + 64, 0);
  List(Width, A + Links, B + Links);
  List(64 + Links, B + Links, Head);
  List(128 + Links, Head, A + Links);
  List(192 + Links, 0, 0);
  auto Reject = [&](unsigned Op, uint64_t Entry, unsigned Offset,
                    uint64_t Value, const char *Why, uint64_t Q = HeapBase) {
    SCOPED_TRACE(Why);
    auto Scene = create(
        "wait-O2.ko",
        R"(,"spinlock_layout":"qspinlock","heap":{"size":4096,"fill":0})",
        R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    auto Bytes = Good;
    writeGuestWord(Bytes.data() + Offset, Value);
    ASSERT_EQ(llvm::toString(R.writeMemory(HeapBase, Bytes)), "");
    GuestInvocationRequest Call;
    Call.ABI = ABI;
    Call.Entry = symbol(R, "guest_wait_op");
    if (!Entry)
      Entry = symbol(R, "guest_readonly_wait");
    Call.Arguments = {{Q, {}}, {Entry, {}}, {Op, {}}, {1, {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Stop = llvm::cantFail(R.run());
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    EXPECT_EQ(llvm::cantFail(R.readMemory(HeapBase, Bytes.size())), Bytes);
  };
  Reject(0, Other, 0, 0, "not writable", HeapBase + 4096 - 2 * Width);
  Reject(1, Other, 0, 0, "head address", (Small ? UINT32_MAX : UINT64_MAX) - 7);
  for (auto Op : {2u, 3u, 4u})
    Reject(Op, Other, 0, 0, "callbacks");
  Reject(5, Other, 0, 1, "uncontended");
  Reject(5, Other, 64, 0x20, "ambiguous priority");
  Reject(5, A, 0, 0, "detached");
  Reject(5, Other, 192 + Links, Head, "detached");
  Reject(5, Other, 2 * Width, Head, "empty");
  Reject(5, Other, 2 * Width, A + Links, "tail");
  Reject(5, Other, 64 + Links, A + Links, "backlinks");
  Reject(5, Other, 64 + Links, B + Links + 1, "link");
  Reject(5, A + Width, 0, 0, "overlapping");
  Reject(6, Head, 0, 0, "entry address");
  Reject(6, 0, 0, 0, "not writable");
  Reject(7, Other, 0, 0, "compatible");
  Reject(8, Other, 0, 0, "not in the queue");
  Reject(8, A, 128 + Links + Width, Head, "backlinks");
  Reject(9, Other, 0, 0, "compatible");
}

TEST_P(LinuxKernelExecution, CompletionCountsAndReadyWaits) {
  checkCompletionCounts();
}

TEST_P(LinuxI386Execution, CompletionCountsAndReadyWaits) {
  checkCompletionCounts();
}

void LinuxKernelExecution::checkCompletionCounts() {
  for (auto Fixture : {"completion-O0.ko", "completion-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    std::string Fields =
        R"(,"spinlock_layout":"qspinlock","symbol":"guest_completion_round_trip")";
    if (GetParam().ISA != GuestArchitecture::X86)
      Fields += R"(,"gki":"android16-6.12")";
    auto Scene = create(Fixture, Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("complete"), "0x4");
    EXPECT_EQ(Calls->getString("complete_all"), "0x1");
    EXPECT_EQ(Calls->getString("completion_done"), "0x3");
    EXPECT_EQ(Calls->getString("try_wait_for_completion"), "0x3");
    for (auto Name :
         {"wait_for_completion", "wait_for_completion_timeout",
          "wait_for_completion_io", "wait_for_completion_io_timeout",
          "wait_for_completion_interruptible",
          "wait_for_completion_interruptible_timeout",
          "wait_for_completion_killable",
          "wait_for_completion_killable_timeout", "wait_for_completion_state"})
      EXPECT_EQ(Calls->getString(Name), "0x1") << Name;
  }
}

TEST_P(LinuxKernelExecution, CompletionOnlyExpiresDeclaredFiniteWaits) {
  checkCompletionTimeouts();
}

TEST_P(LinuxI386Execution, CompletionOnlyExpiresDeclaredFiniteWaits) {
  checkCompletionTimeouts();
}

void LinuxKernelExecution::checkCompletionTimeouts() {
  for (auto File : {"completion-O0.ko", "completion-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode < 5; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields =
          R"(,"symbol":"guest_completion_timeout","spinlock_layout":"qspinlock","arguments":[)" +
          std::to_string(Mode) + "]";
      if (Mode != 4)
        Fields += R"(,"driver_policy":{"completion_timeouts":"expire"})";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Event = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      if (Mode) {
        EXPECT_EQ(Event.State, ExecutionRunState::Failed);
        EXPECT_NE(Event.Diagnostic.find(Mode == 1 ? "empty simple wait"
                                                  : "scheduling"),
                  std::string::npos)
            << Event.Diagnostic;
      } else {
        EXPECT_EQ(Event.Reason, Reason::Completed) << Event.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
      }
      if (Mode != 4)
        EXPECT_EQ(
            O.getObject("driver_policy")->getString("expired_completions"),
            Mode ? "0x0" : "0x2");
    }
  }
  for (
      auto Invalid :
      {R"(,"driver_policy":{"completion_timeouts":"expire"})",
       R"(,"spinlock_layout":"qspinlock","driver_policy":{"completion_timeouts":"ok"})"}) {
    auto Bad = create("completion-O2.ko", Invalid);
    EXPECT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, CompletionRejectsSchedulingBeforeMutation) {
  checkCompletionRefusals();
}

TEST_P(LinuxI386Execution, CompletionRejectsSchedulingBeforeMutation) {
  checkCompletionRefusals();
}

void LinuxKernelExecution::checkCompletionRefusals() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const unsigned Width = Small ? 4 : 8;
  const auto End = HeapBase + 2 * Width;
  auto Reject = [&](unsigned Op, uint32_t Done, uint32_t Lock, uint64_t Next,
                    const char *Why, const char *Config, unsigned Delta = 0) {
    SCOPED_TRACE(Op);
    auto Scene =
        create("completion-O2.ko",
               std::string(Config) + R"(,"heap":{"size":4096,"fill":0})",
               R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
    std::vector<uint8_t> Bytes(48, 0x55);
    write32le(Bytes.data(), Done);
    write32le(Bytes.data() + Width, Lock);
    writeGuestWord(Bytes.data() + 2 * Width, Next);
    writeGuestWord(Bytes.data() + 3 * Width, End);
    ASSERT_EQ(llvm::toString(R.writeMemory(HeapBase, Bytes)), "");
    GuestInvocationRequest Call;
    Call.ABI = ABI;
    Call.Entry = symbol(R, "guest_completion_op");
    Call.Arguments = {{HeapBase + Delta, {}}, {Op, {}}, {0, {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Stop = llvm::cantFail(R.run());
    ASSERT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos) << Stop.Diagnostic;
    EXPECT_EQ(llvm::cantFail(R.readMemory(HeapBase, Bytes.size())), Bytes);
  };
  constexpr char Spin[] = R"(,"spinlock_layout":"qspinlock")";
  Reject(1, 0, 0, End, "spinlock_layout", "");
  Reject(1, 0, 0, End, "address", Spin, 1);
  for (unsigned Op : {1u, 2u}) {
    Reject(Op, 2, 0, HeapBase + 32, "empty simple wait", Spin);
    Reject(Op, 2, 1, End, "uncontended", Spin);
  }
  for (unsigned Op : {3u, 4u, 6u})
    Reject(Op, 1, 1, End, "uncontended", Spin);
  for (unsigned Op = 5; Op <= 13; ++Op)
    Reject(Op, 0, 0, End, "scheduling", Spin);
  if (!Small)
    Reject(13, 1, 0, End, "unavailable",
           R"(,"spinlock_layout":"qspinlock","gki":"android14-5.15")");
}

void LinuxKernelExecution::checkSpinlockIRQs() {
  for (auto Fixture : {"spinlock-O0.ko", "spinlock-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {0u, 1u, 2u}) {
      SCOPED_TRACE(Mode);
      auto Scene = create(
          Fixture,
          std::string(
              R"(,"symbol":"guest_spinlock","spinlock_layout":"qspinlock","arguments":[)") +
              std::to_string(Mode) + ",0]",
          R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getString("spinlock_layout"), "qspinlock");
      EXPECT_EQ(O.getString("helper_bytes"), Mode == 0   ? "0x1A"
                                             : Mode == 1 ? "0x1E"
                                                         : "0xD");
      const auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Calls);
      if (Mode == 0) {
        EXPECT_EQ(Calls->getString("_raw_spin_lock_irqsave"), "0x2");
        EXPECT_EQ(Calls->getString("_raw_spin_unlock_irqrestore"), "0x2");
      } else if (Mode == 1) {
        EXPECT_EQ(Calls->getString("_raw_spin_trylock"), "0x2");
        EXPECT_EQ(Calls->getString("_raw_spin_lock"), "0x1");
        EXPECT_EQ(Calls->getString("_raw_spin_unlock"), "0x2");
      } else {
        EXPECT_EQ(Calls->getString("_raw_spin_lock_irq"), "0x1");
        EXPECT_EQ(Calls->getString("_raw_spin_unlock_irq"), "0x1");
      }
    }
  }
}

TEST_P(LinuxKernelExecution, SpinlockGatesPreserveNestedInterruptMasks) {
  checkSpinlockIRQs();
}

TEST_P(LinuxI386Execution, SpinlockGatesPreserveNestedInterruptMasks) {
  checkSpinlockIRQs();
}

void LinuxKernelExecution::checkSpinlockEntry() {
  for (bool Interior : {false, true}) {
    SCOPED_TRACE(Interior);
    auto Scene = create(
        "spinlock-O2.ko",
        R"(,"spinlock_layout":"qspinlock","import_kinds":{"_raw_spin_lock_irqsave":"function"})",
        R"({"pause_stages":["loaded"],"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(R.run()).Reason, Reason::Stage);
    auto Snapshot = report(*Scene);
    auto *Imports = Snapshot.getAsObject()->getObject("declared_imports");
    ASSERT_TRUE(Imports);
    auto *Gate = Imports->getObject("_raw_spin_lock_irqsave");
    ASSERT_TRUE(Gate);
    uint64_t Address = 0;
    ASSERT_FALSE(
        Gate->getString("address").value_or("").getAsInteger(0, Address));
    // Jump directly to the service instruction after the prologue.
    if (Interior)
      Address += GetParam().ISA == GuestArchitecture::AArch64 ? 8 : 3;
    GuestInvocationRequest Call;
    Call.Entry = symbol(R, "guest_spin_at");
    Call.ABI = ABI;
    Call.Arguments = {{Address, {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto E = llvm::cantFail(R.run());
    if (!Interior) {
      ASSERT_TRUE(E.Invocation) << E.Diagnostic;
      EXPECT_EQ(E.Invocation->Value, 42u);
    } else {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find("control left kernel code"),
                std::string::npos)
          << E.Diagnostic;
      EXPECT_EQ(report(*Scene).getAsObject()->getString("helper_bytes"), "0x0");
    }
  }
}

TEST_P(LinuxKernelExecution, SpinlockRequiresThePublishedGateEntry) {
  checkSpinlockEntry();
}

TEST_P(LinuxI386Execution, SpinlockRequiresThePublishedGateEntry) {
  checkSpinlockEntry();
}

void LinuxKernelExecution::checkSpinlockRefusals() {
  for (auto [Args, Why] : {std::pair{"3,0", "aligned"},
                           {"3,1", "aligned"},
                           {"3,4", "not readable"},
                           {"4,0", "not writable"},
                           {"5,0", "would block"},
                           {"6,0", "not locked"},
                           {"7,0", "queues"},
                           {"8,0", "softirqs.lock_offset"}}) {
    SCOPED_TRACE(Args);
    auto Scene = create(
        "spinlock-O2.ko",
        std::string(
            R"(,"symbol":"guest_spinlock","spinlock_layout":"qspinlock","arguments":[)") +
            Args + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
  }
  auto Missing = create("spinlock-O2.ko",
                        R"(,"symbol":"guest_spinlock","arguments":[0,0])");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  auto E = llvm::cantFail(Missing->Run->run());
  EXPECT_EQ(E.State, ExecutionRunState::Failed);
  EXPECT_NE(E.Diagnostic.find("spinlock_layout"), std::string::npos);
  EXPECT_EQ(report(*Missing).getAsObject()->getString("helper_bytes"), "0x0");
  for (auto Field : {R"(,"spinlock_layout":"rt")", R"(,"spinlock_layout":true)",
                     R"(,"spinlock_layout":null)"}) {
    auto Invalid = create("spinlock-O2.ko", Field);
    ASSERT_FALSE(bool(Invalid)) << Field;
    EXPECT_NE(llvm::toString(Invalid.takeError()).find("spinlock_layout"),
              std::string::npos);
  }
  auto Linked =
      create("consumer.ko",
             R"(,"kernel_id":"provider","spinlock_layout":"qspinlock")");
  ASSERT_FALSE(bool(Linked));
  EXPECT_NE(llvm::toString(Linked.takeError()).find("without kernel_id"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, SpinlockRejectsContentionQueuesAndBadLayouts) {
  checkSpinlockRefusals();
}

TEST_P(LinuxI386Execution, SpinlockRejectsContentionQueuesAndBadLayouts) {
  checkSpinlockRefusals();
}

TEST_P(LinuxKernelExecution, MutexInitializationWritesOnlyDeclaredFields) {
  checkMutexInit();
}

TEST_P(LinuxI386Execution, MutexInitializationWritesOnlyDeclaredFields) {
  checkMutexInit();
}

void LinuxKernelExecution::checkMutexInit() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  for (auto Fixture : {"mutex-O0.ko", "mutex-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode : {0u, 1u, 2u, 5u}) {
      SCOPED_TRACE(Mode);
      if (Small && Mode == 5)
        continue;
      const auto *Layout = Small       ? "ilp32-osq"
                           : Mode == 5 ? "lp64-osq-clear-oem"
                                       : "lp64-osq";
      std::string Options =
          std::string(R"(,"symbol":"guest_mutex_init","mutex_layout":")") +
          Layout + "\"";
      if (Mode == 2)
        Options += R"(,"mutex_owner":28672)";
      Options += R"(,"arguments":[)" + std::to_string(Mode) + ",28672]";
      auto Scene = create(Fixture, Options);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getString("mutex_layout"), Layout);
      const auto *Bytes = Small ? (Mode == 2 ? "0x24" : "0x14")
                                : (Mode == 2   ? "0x40"
                                   : Mode == 5 ? "0x30"
                                               : "0x20");
      EXPECT_EQ(O.getString("helper_bytes"), Bytes);
      const auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Calls);
      EXPECT_EQ(
          Calls->getString(Mode == 1 ? "mutex_init_generic" : "__mutex_init"),
          "0x1");
    }
  }
}

TEST_P(LinuxKernelExecution,
       MutexInitializationRequiresDeclaredWritableLayout) {
  for (auto [Options, Why] :
       {std::pair{R"(,"mutex_owner":28672,"arguments":[0,0])", "mutex_layout"},
        {R"(,"arguments":[1,0])", "mutex_layout"},
        {R"(,"mutex_layout":"lp64-osq","arguments":[3,0])", "not writable"},
        {R"(,"mutex_layout":"lp64-osq","arguments":[4,0])", "aligned"},
        {R"(,"mutex_layout":"lp64-osq","arguments":[4,1])", "aligned"},
        {R"(,"mutex_layout":"lp64-osq","arguments":[4,8])", "not writable"},
        {R"(,"mutex_layout":"lp64-osq","arguments":[4,"0xfffffffffffffff8"])",
         "aligned"}}) {
    SCOPED_TRACE(Options);
    auto Scene =
        create("mutex-O2.ko",
               std::string(R"(,"symbol":"guest_mutex_init")") + Options);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
    EXPECT_EQ(report(*Scene).getAsObject()->getString("helper_bytes"), "0x0");
  }
  for (auto Field :
       {R"(,"mutex_layout":"ilp32-osq")", R"(,"mutex_layout":"rt")",
        R"(,"mutex_layout":true)", R"(,"mutex_layout":null)"}) {
    auto Invalid = create("mutex-O2.ko", Field);
    ASSERT_FALSE(bool(Invalid)) << Field;
    EXPECT_NE(llvm::toString(Invalid.takeError()).find("mutex_layout"),
              std::string::npos);
  }
  auto Linked = create("consumer.ko",
                       R"(,"kernel_id":"provider","mutex_layout":"lp64-osq")");
  ASSERT_FALSE(bool(Linked));
  EXPECT_NE(llvm::toString(Linked.takeError()).find("without kernel_id"),
            std::string::npos);
}

TEST_P(LinuxI386Execution, MutexWritesExactlyTwentyBytesOrNone) {
  for (auto Field : {R"(,"mutex_layout":"lp64-osq")",
                     R"(,"mutex_layout":"lp64-osq-clear-oem")",
                     R"(,"mutex_owner":"0x100000000")"}) {
    auto Invalid = create("mutex-O2.ko", Field);
    ASSERT_FALSE(bool(Invalid)) << Field;
    llvm::consumeError(Invalid.takeError());
  }
  // A four-byte aligned object can end at a page boundary. One word less
  // room must leave every byte intact, including owner and wait_lock.
  for (unsigned Space : {20u, 16u}) {
    const uint64_t Address = 0x60001000 - Space;
    auto Scene =
        create("mutex-O2.ko", std::string(R"(,"symbol":"guest_mutex_init",
        "mutex_layout":"ilp32-osq","heap":{"size":4096,"fill":90},
        "arguments":[4,)") + std::to_string(Address) +
                                  "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto E = llvm::cantFail(R.run());
    if (Space == 20) {
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      EXPECT_EQ(word(R, Address), 0u);
      EXPECT_EQ(word(R, Address + 4), 0u);
      EXPECT_EQ(word(R, Address + 8), 0u);
      EXPECT_EQ(word(R, Address + 12), Address + 12);
      EXPECT_EQ(word(R, Address + 16), Address + 12);
    } else {
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find("not writable"), std::string::npos)
          << E.Diagnostic;
      EXPECT_EQ(llvm::cantFail(R.readMemory(Address, Space)),
                std::vector<uint8_t>(Space, 90));
    }
    EXPECT_EQ(report(*Scene).getAsObject()->getString("helper_bytes"),
              Space == 20 ? "0x14" : "0x0");
  }
}

TEST_P(LinuxKernelExecution, MutexOEMWordsMustFitBeforeAnyWrite) {
  auto Scene = create("mutex-O2.ko", R"(,"symbol":"guest_mutex_init",
      "mutex_layout":"lp64-osq-clear-oem","heap":{"size":4096,"fill":90},
      "arguments":[4,"0x60000fe0"])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  auto E = llvm::cantFail(R.run());
  EXPECT_EQ(E.State, ExecutionRunState::Failed);
  EXPECT_NE(E.Diagnostic.find("not writable"), std::string::npos)
      << E.Diagnostic;
  EXPECT_EQ(report(*Scene).getAsObject()->getString("helper_bytes"), "0x0");
  auto Last = R.readMemory(0x60000fe0, 32);
  ASSERT_TRUE(bool(Last)) << llvm::toString(Last.takeError());
  EXPECT_EQ(*Last, std::vector<uint8_t>(32, 90));
}

TEST_P(LinuxKernelExecution, UncontendedMutexUsesGuestOwnerWord) {
  checkMutexOwner();
}

TEST_P(LinuxI386Execution, UncontendedMutexUsesGuestOwnerWord) {
  checkMutexOwner();
}

void LinuxKernelExecution::checkMutexOwner() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  for (auto Fixture : {"mutex-O0.ko", "mutex-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Small ? R"(,"symbol":"guest_mutex",
        "arguments":["0xabc00100"],"mutex_owner":"0xabc00100")"
                                       : R"(,"symbol":"guest_mutex",
        "arguments":["0xffff8000abc00100"],"mutex_owner":"0xffff8000abc00100")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getString("mutex_owner"),
              Small ? "0xABC00100" : "0xFFFF8000ABC00100");
    // Fourteen reads, eight committed owner changes, no other bytes.
    EXPECT_EQ(O.getString("helper_bytes"), Small ? "0x58" : "0xB0");
    ASSERT_TRUE(O.getObject("kernel_calls"));
    EXPECT_EQ(O.getObject("kernel_calls")->getString("mutex_trylock"), "0x3");
    EXPECT_EQ(O.getObject("kernel_calls")->getString("mutex_unlock"), "0x4");
  }
}

TEST_P(LinuxKernelExecution, MutexStatePersistsAcrossNestedCalls) {
  checkNestedMutex();
}

TEST_P(LinuxI386Execution, MutexStatePersistsAcrossNestedCalls) {
  checkNestedMutex();
}

void LinuxKernelExecution::checkNestedMutex() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  auto Owner =
      (X64 || Small)
          ? R"(,"mutex_owner":28672)"
          : R"(,"current_task":{"size":4096},"mutex_owner":"current_task")";
  auto Scene = create(
      "mutex-O2.ko",
      std::string(R"(,"symbol":"guest_mutex_call","arguments":[0])") + Owner,
      R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
  auto Snapshot = report(*Scene);
  const auto &O = *Snapshot.getAsObject();
  uint64_t Task = 0;
  ASSERT_FALSE(O.getString("mutex_owner").value_or("").getAsInteger(0, Task));
  ASSERT_NE(Task, 0u);
  if (X64 || Small)
    EXPECT_EQ(Task, 28672u);
  else
    EXPECT_EQ(O.getString("mutex_owner"), O.getString("current_task_base"));
  const auto Lock = symbol(R, "guest_shared");
  auto Invoke = [&](uint64_t Mode, uint64_t Result, uint64_t Expected) {
    GuestInvocationRequest Call;
    Call.Entry = symbol(R, "guest_mutex_call");
    Call.ABI = ABI;
    Call.Arguments = {{Mode, {}}};
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto E = R.run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    ASSERT_TRUE(E->Invocation) << E->Diagnostic;
    EXPECT_EQ(E->Invocation->Value, Result);
    EXPECT_EQ(word(R, Lock), Expected);
  };
  ASSERT_NO_FATAL_FAILURE(Invoke(0, Task, Task));
  ASSERT_NO_FATAL_FAILURE(Invoke(2, 0, Task));
  ASSERT_NO_FATAL_FAILURE(Invoke(1, 0, 0));
  ASSERT_NO_FATAL_FAILURE(Invoke(2, 1, Task));
  ASSERT_NO_FATAL_FAILURE(Invoke(1, 0, 0));
  ASSERT_EQ(llvm::toString(R.resume()), "");
  auto E = R.run();
  ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
  EXPECT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
}

TEST_P(LinuxKernelExecution, MutexRefusesContentionInvalidMemoryAndUnlocks) {
  checkMutexRefusals();
}

TEST_P(LinuxI386Execution, MutexRefusesContentionInvalidMemoryAndUnlocks) {
  checkMutexRefusals();
}

void LinuxKernelExecution::checkMutexRefusals() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  for (auto [Mode, Why] : {std::pair{1, "current owner"},
                           {3, "aligned nonzero"},
                           {4, "not readable"},
                           {5, "not writable"},
                           {6, Small ? "unsupported i386 kernel helper"
                                     : "unmodeled kernel import"},
                           {7, "waiters and handoff"},
                           {8, "current owner"},
                           {9, "would block"},
                           {10, "would block"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create(
        "mutex-O2.ko",
        std::string(
            R"(,"symbol":"guest_mutex_call","mutex_owner":"0x7000","arguments":[)") +
            std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
  }
  auto Missing =
      create("mutex-O2.ko", R"(,"symbol":"guest_mutex_call","arguments":[0])");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  auto E = llvm::cantFail(Missing->Run->run());
  EXPECT_EQ(E.State, ExecutionRunState::Failed);
  EXPECT_NE(E.Diagnostic.find("unmodeled kernel import: mutex_lock"),
            std::string::npos)
      << E.Diagnostic;
  for (auto Field :
       {R"(,"mutex_owner":0)", R"(,"mutex_owner":9)", R"(,"mutex_owner":true)",
        R"(,"mutex_owner":"current_task")",
        R"(,"current_task":{"size":4096},"mutex_owner":28672)"}) {
    auto Invalid = create("mutex-O2.ko", Field);
    ASSERT_FALSE(bool(Invalid)) << Field;
    llvm::consumeError(Invalid.takeError());
  }
  auto Linked =
      create("consumer.ko", R"(,"kernel_id":"provider","mutex_owner":8)");
  ASSERT_FALSE(bool(Linked));
  const auto Why = llvm::toString(Linked.takeError());
  EXPECT_NE(Why.find("without kernel_id"), std::string::npos) << Why;
}

TEST_P(LinuxKernelExecution, CopiesModuleFileBuffersWithGuestOffsets) {
  checkUserBuffer();
}

TEST_P(LinuxI386Execution, CopiesModuleFileBuffersWithGuestOffsets) {
  checkUserBuffer();
}

void LinuxKernelExecution::checkUserBuffer() {
  const std::string Page =
      R"(,"user_buffer":{"size":4096,"bytes_hex":"010203040506"})";
  auto Read = [](ExecutionRun &R, uint64_t Address, unsigned N) {
    return llvm::cantFail(R.readMemory(Address, N));
  };
  for (const auto *File : {"user_buffer-O0.ko", "user_buffer-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(
        File,
        Page +
            R"(,"symbol":"guest_user_buffer","arguments":["0x68000000",4096])",
        R"({"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto End = llvm::cantFail(R.run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *User = O.getObject("user_buffer");
    ASSERT_TRUE(User);
    EXPECT_EQ(User->getString("base"), "0x68000000");
    EXPECT_EQ(User->getString("size"), "0x1000");
    EXPECT_EQ(User->getString("to_user"), "0x7");
    EXPECT_EQ(User->getString("from_user"), "0xB");
    EXPECT_EQ(User->getString("zero_filled"), "0x6");
    EXPECT_EQ(User->getString("faults"), "0x5");
    EXPECT_EQ(Read(R, 0x68000000, 6),
              (std::vector<uint8_t>{'E', 'R', 'N', 'E', 'L', 6}));
    EXPECT_EQ(Read(R, 0x68000ffe, 2), (std::vector<uint8_t>{'K', 'E'}));
    EXPECT_EQ(Read(R, symbol(R, "guest_pos"), 8),
              (std::vector<uint8_t>{2, 0, 0, 0, 0, 0, 0, 0}));
    EXPECT_EQ(Read(R, symbol(R, "guest_bytes"), 8),
              (std::vector<uint8_t>{0xa5, 'K', 'E', 'K', 'E', 0, 0, 0xad}));
  }

  // An invalid kernel position must not publish bytes to a valid user page.
  auto Failed = create(
      "user_buffer-O2.ko",
      Page +
          R"(,"symbol":"guest_file_bad_position","arguments":["0x68000000"])");
  ASSERT_TRUE(bool(Failed)) << llvm::toString(Failed.takeError());
  auto End = llvm::cantFail(Failed->Run->run());
  EXPECT_EQ(End.State, ExecutionRunState::Failed);
  EXPECT_NE(End.Diagnostic.find("writable"), std::string::npos)
      << End.Diagnostic;
  EXPECT_EQ(Read(*Failed->Run, 0x68000000, 6),
            (std::vector<uint8_t>{1, 2, 3, 4, 5, 6}));
  auto Snapshot = report(*Failed);
  EXPECT_EQ(
      Snapshot.getAsObject()->getObject("user_buffer")->getString("to_user"),
      "0x0");

  auto Missing = create(
      "user_buffer-O2.ko",
      R"(,"symbol":"guest_user_buffer","arguments":["0x68000000",4096])");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  auto Stop = llvm::cantFail(Missing->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("simple_read_from_buffer"), std::string::npos)
      << Stop.Diagnostic;

  for (auto [Bad, Diagnostic] :
       {std::pair{R"({"size":4095})", "whole pages"},
        {R"({"size":67112960})", "positive bound"},
        {R"({"size":4096,"bytes_hex":"a"})", "bytes_hex"},
        {R"({"size":4096,"writable":false})", "unknown field"}}) {
    SCOPED_TRACE(Bad);
    auto Scene =
        create("user_buffer-O2.ko", std::string(R"(,"user_buffer":)") + Bad);
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find(Diagnostic),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, ReplaysUSBControlMessages) { checkUSBControl(); }

TEST_P(LinuxI386Execution, ReplaysUSBControlMessages) { checkUSBControl(); }

void LinuxKernelExecution::checkUSBControl() {
  auto row = [](unsigned Mode) {
    bool Read = Mode <= 2 || Mode >= 9;
    bool Wrapper = Mode >= 7;
    bool Error = Mode == 2 || Mode == 5 || Mode == 8 || Mode == 11;
    std::string S = R"({"device":"0x45000000","request":133,"value":"0xabcd",)"
                    R"("index":"0xfedc","timeout_ms":3001,)";
    S += Read ? R"("request_type":193,)" : R"("request_type":65,)";
    if (Wrapper) {
      S += Read ? R"("op":"recv",)" : R"("op":"send",)";
      S += R"("endpoint":3,"memflags":"0x1800",)";
    } else {
      S += R"("op":"msg",)";
      S += Read ? R"("pipe":"0x80018280",)" : R"("pipe":"0x80018200",)";
    }
    if (Error)
      S += R"("errno":32,)";
    if (Mode == 4)
      S += R"("transferred":2,)";
    if (Mode == 6)
      return S + R"("length":0,"bytes_hex":""})";
    if (!Read)
      S += R"("bytes_hex":"deadbeef",)";
    else if (!Error)
      S += Mode == 1 || Mode == 10 ? R"("bytes_hex":"802a",)"
                                   : R"("bytes_hex":"802a00ff",)";
    return S + R"("length":4})";
  };
  std::string Sequence = R"(,"symbol":"guest_usb_sequence","usb_control":[)";
  for (unsigned I = 0; I <= 12; ++I) {
    if (I)
      Sequence += ",";
    Sequence += row(I);
  }
  for (auto File : {"usb_control-O0.ko", "usb_control-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(File, Sequence + "]", R"({"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getString("helper_bytes"), "0x22");
    auto *U = O.getObject("usb_control");
    ASSERT_TRUE(U);
    EXPECT_EQ(U->getString("transactions"), "0xD");
    EXPECT_EQ(U->getString("consumed"), "0xD");
    const auto &Calls = *O.getObject("kernel_calls");
    EXPECT_EQ(Calls.getString("usb_control_msg"), "0x7");
    EXPECT_EQ(Calls.getString("usb_control_msg_send"), "0x2");
    // Two invalid recv requests return -EINVAL without reaching the bus.
    EXPECT_EQ(Calls.getString("usb_control_msg_recv"), "0x6");
  }

  auto call = [&](unsigned Mode, const std::string &Record) {
    std::string Fields = R"(,"symbol":"guest_usb_control","arguments":[)";
    return create("usb_control-O2.ko", Fields + std::to_string(Mode) +
                                           R"(],"usb_control":[)" + Record +
                                           "]");
  };
  auto changed = [&](unsigned Mode, const std::string &Before,
                     const std::string &After) {
    auto S = row(Mode);
    S.replace(S.find(Before), Before.size(), After);
    return S;
  };
  for (auto [Mode, Record, Diagnostic] :
       {std::tuple{0, row(7), "at op"}, std::tuple{13, row(0), "not writable"},
        std::tuple{14, row(3), "not readable"},
        std::tuple{15, row(9), "exhausted"},
        std::tuple{0, changed(0, "fedc", "feed"), "at index"},
        std::tuple{0, changed(0, "3001", "3000"), "at timeout_ms"},
        std::tuple{5, changed(5, "beef", "aaaa"), "at bytes_hex"},
        std::tuple{9, changed(9, "0x1800", "0x1000"), "at memflags"}}) {
    SCOPED_TRACE(Record);
    auto Scene = call(Mode, Record);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(End.State, ExecutionRunState::Failed);
    EXPECT_NE(End.Diagnostic.find(Diagnostic), std::string::npos)
        << End.Diagnostic;
    auto Snapshot = report(*Scene);
    auto *U = Snapshot.getAsObject()->getObject("usb_control");
    ASSERT_TRUE(U);
    EXPECT_EQ(U->getString("consumed"), Mode == 15 ? "0x1" : "0x0");
  }

  for (auto Bad :
       {changed(0, "0x80018280", "0x80018200"), changed(0, "802a00ff", "0fa"),
        changed(0, "0xabcd", "0x10000"), changed(3, "deadbeef", "dead"),
        changed(4, R"("transferred":2)", R"("transferred":5)"),
        changed(7, R"("endpoint":3)", R"("endpoint":16)"),
        changed(9, R"("request_type":193)", R"("request_type":65)")}) {
    SCOPED_TRACE(Bad);
    auto Scene = call(0, Bad);
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("usb_control"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, I2CChecksMessageArraysAndClientBuffers) {
  checkI2C();
}
TEST_P(LinuxI386Execution, I2CChecksMessageArraysAndClientBuffers) {
  checkI2C();
}

void LinuxKernelExecution::checkI2C() {
  const std::string Inputs = R"(,"symbol":"guest_i2c","arguments":[8,9],"i2c":[
    {"op":"transfer","adapter":8,"messages":[
      {"address":74,"flags":0,"length":1,"bytes_hex":"e1"},
      {"address":74,"flags":1,"length":2,"bytes_hex":"8021"}]},
    {"op":"transfer_unlocked","adapter":8,"messages":[
      {"address":786,"flags":"0x211","length":1,"bytes_hex":"81"},
      {"address":786,"flags":"0x8411","length":2,"bytes_hex":"03ff122540"}]},
    {"op":"buffer_flags","client":9,"flags":512,"length":3,"bytes_hex":"ff1225"},
    {"op":"buffer_flags","client":9,"flags":1,"length":3,"bytes_hex":"ab5200"},
    {"op":"transfer","adapter":8,"completed":1,"messages":[
      {"address":786,"flags":"0x211","length":1,"bytes_hex":"75"},
      {"address":786,"flags":"0x8411","length":2}]},
    {"op":"buffer_flags","client":9,"flags":1,"length":3,"errno":121},
    {"op":"buffer_flags","client":9,"flags":1,"length":3,"completed":0},
    {"op":"transfer","adapter":8,"messages":[
      {"address":74,"flags":0,"length":0,"bytes_hex":""}]},
    {"op":"transfer","adapter":8,"errno":6,"messages":[
      {"address":74,"flags":0,"length":0,"bytes_hex":""}]}])";
  for (auto File : {"i2c-O0.ko", "i2c-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(File, Inputs, R"({"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Log = O.getObject("i2c");
    ASSERT_TRUE(Log);
    EXPECT_EQ(Log->getString("transactions"), "0x9");
    EXPECT_EQ(Log->getString("consumed"), "0x9");
    const auto &Calls = *O.getObject("kernel_calls");
    EXPECT_EQ(Calls.getString("i2c_transfer"), "0x4");
    EXPECT_EQ(Calls.getString("__i2c_transfer"), "0x1");
    EXPECT_EQ(Calls.getString("i2c_transfer_buffer_flags"), "0x4");
  }

  for (auto [Mode, Diagnostic] : {std::pair{1, "writable"},
                                  {2, "overlap"},
                                  {3, "depends"},
                                  {4, "bytes_hex"},
                                  {5, "overlaps"}}) {
    SCOPED_TRACE(Mode);
    std::string Fields = R"(,"symbol":"guest_i2c_pair","arguments":[8,)";
    Fields += std::to_string(Mode) +
              R"(],"i2c":[{"op":"transfer","adapter":8,"messages":[
      {"address":32,"flags":1,"length":2,"bytes_hex":"4a51"},
      {"address":33,"flags":)";
    Fields += Mode == 3 || Mode == 4 ? "0" : "1";
    auto Scene =
        create("i2c-O2.ko", Fields + R"(,"length":2,"bytes_hex":"3344"}]}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto End = llvm::cantFail(R.run());
    ASSERT_EQ(End.State, ExecutionRunState::Failed);
    EXPECT_NE(End.Diagnostic.find(Diagnostic), std::string::npos)
        << End.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getObject("i2c")->getString("consumed"),
              "0x0");
    EXPECT_EQ(llvm::cantFail(R.readMemory(symbol(R, "i2c_result"), 4)),
              (std::vector<uint8_t>{0xab, 0xcd, 0, 0}));
  }

  auto Changed = [&](const std::string &Before, const std::string &After) {
    auto S = Inputs;
    S.replace(S.find(Before), Before.size(), After);
    return S;
  };
  for (auto Bad :
       {Changed("03ff122540", "04ff122540"), Changed("0x8411", "0x8410"),
        Changed("0x211", "0x201"), Changed("ab5200", "ab52"),
        Changed(R"("completed":1)", R"("completed":3)"),
        Changed(R"("errno":121)", R"("errno":121,"bytes_hex":"000102")")}) {
    SCOPED_TRACE(Bad);
    auto Scene = create("i2c-O2.ko", Bad);
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("i2c"), std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, SMBusChecksFramesShortReadsAndAdapterErrors) {
  checkSMBusFrames();
}

TEST_P(LinuxI386Execution, SMBusChecksFramesShortReadsAndAdapterErrors) {
  checkSMBusFrames();
}

void LinuxKernelExecution::checkSMBusFrames() {
  const std::string Inputs = R"(,"symbol":"guest_bus","arguments":[8],"smbus":[
    {"op":"read_byte","client":8,"value":235},
    {"op":"write_byte","client":8,"value":235},
    {"op":"read_byte_data","client":8,"command":136,"value":243},
    {"op":"write_byte_data","client":8,"command":137,"value":115},
    {"op":"read_word_data","client":8,"command":2,"value":"0xff80"},
    {"op":"write_word_data","client":8,"command":3,"value":"0x80ff"},
    {"op":"read_block_data","client":8,"command":4,"bytes_hex":"81fe23"},
    {"op":"write_block_data","client":8,"command":5,"bytes_hex":"81fe23","errno":121},
    {"op":"read_i2c_block_data","client":8,"command":6,"length":6,"bytes_hex":"ffdc7c"},
    {"op":"write_i2c_block_data","client":8,"command":7,"bytes_hex":"ffdc7c"},
    {"op":"read_word_data","client":8,"command":8,"errno":5},
    {"op":"read_block_data","client":8,"command":9,"errno":6},
    {"op":"read_i2c_block_data","client":8,"command":10,"length":32,"bytes_hex":"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"},
    {"op":"write_block_data","client":8,"command":11,"bytes_hex":"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"},
    {"op":"read_byte_data","client":8,"command":12,"errno":121},
    {"op":"write_word_data","client":8,"command":13,"value":"0xfedf","errno":6}])";
  for (auto Fixture : {"smbus-O0.ko", "smbus-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Inputs);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    // Four three-byte transfers, including a failed write, then two
    // 32-byte blocks. Read failures never copy bytes.
    EXPECT_EQ(O.getString("helper_bytes"), "0x4C");
    ASSERT_TRUE(O.getObject("smbus"));
    EXPECT_EQ(O.getObject("smbus")->getString("transactions"), "0x10");
    EXPECT_EQ(O.getObject("smbus")->getString("consumed"), "0x10");
    EXPECT_EQ(
        O.getObject("kernel_calls")->getString("i2c_smbus_read_word_data"),
        "0x2");
  }
  for (const auto &[Old, Replacement, Done] :
       {std::tuple{R"("read_byte")", R"("write_byte")", "0x0"},
        std::tuple{R"("client":8)", R"("client":9)", "0x0"},
        std::tuple{R"("command":136)", R"("command":135)", "0x2"},
        std::tuple{R"("value":115)", R"("value":114)", "0x3"},
        std::tuple{"0x80ff", "0xffff", "0x5"},
        std::tuple{R"("81fe23","errno")", R"("81fe24","errno")", "0x7"},
        std::tuple{R"("length":6)", R"("length":7)", "0x8"}}) {
    SCOPED_TRACE(Old);
    std::string Mismatch = Inputs;
    const auto Pos = Mismatch.find(Old);
    ASSERT_NE(Pos, std::string::npos);
    Mismatch.replace(Pos, llvm::StringRef(Old).size(), Replacement);
    auto Scene = create("smbus-O2.ko", Mismatch);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find("smbus transaction"), std::string::npos)
        << E.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getObject("smbus")->getString("consumed"),
              Done);
  }
}

TEST_P(LinuxKernelExecution, SMBusValidatesOnlyBuffersUsedByTheWrapper) {
  checkSMBusBuffers();
}

TEST_P(LinuxI386Execution, SMBusValidatesOnlyBuffersUsedByTheWrapper) {
  checkSMBusBuffers();
}

void LinuxKernelExecution::checkSMBusBuffers() {
  for (
      auto Transfer :
      {R"(,"symbol":"guest_receive","arguments":[8,0],"smbus":[{"op":"read_block_data","client":8,"command":1,"bytes_hex":"00"}])",
       R"(,"symbol":"guest_transmit","arguments":[8,0],"smbus":[{"op":"write_i2c_block_data","client":8,"command":1,"bytes_hex":"0055","errno":5}])"}) {
    auto Scene = create("smbus-O2.ko", Transfer);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getObject("smbus")->getString("consumed"), "0x0");
    EXPECT_EQ(O.getString("helper_bytes"), "0x0");
  }
  auto Scene = create(
      "smbus-O2.ko",
      R"(,"symbol":"guest_receive","arguments":[8,0],"smbus":[{"op":"read_block_data","client":8,"command":1,"errno":121}])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto E = llvm::cantFail(Scene->Run->run());
  ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
  auto Snapshot = report(*Scene);
  EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"),
            GetParam().ISA == GuestArchitecture::X86 ? "0xFFFFFF87"
                                                     : "0xFFFFFFFFFFFFFF87");
  EXPECT_EQ(Snapshot.getAsObject()->getString("helper_bytes"), "0x0");
}

TEST_P(LinuxKernelExecution, SMBusRejectsMalformedOrAmbiguousInputs) {
  for (
      auto Item :
      {"",
       "null",
       R"({"op":"read_quick","client":8,"value":0})",
       R"({"op":"read_byte","client":0,"value":0})",
       R"({"op":"read_byte","client":"0xfffffffffffff001","value":1})",
       R"({"op":"write_byte","client":8,"command":0,"value":1})",
       R"({"op":"read_byte_data","client":8,"value":1})",
       R"({"op":"read_byte_data","client":8,"command":256,"value":0})",
       R"({"op":"write_byte_data","client":8,"command":0,"value":256})",
       R"({"op":"read_word_data","client":8,"command":0,"value":65536})",
       R"({"op":"write_word_data","client":8,"command":0,"errno":5})",
       R"({"op":"read_byte","client":8,"errno":0})",
       R"({"op":"read_byte","client":8,"errno":4096})",
       R"({"op":"read_byte","client":8,"errno":5,"value":0})",
       R"({"op":"read_block_data","client":8,"command":1,"errno":6,"bytes_hex":""})",
       R"({"op":"read_block_data","client":8,"command":1,"bytes_hex":"xx"})",
       R"({"op":"write_block_data","client":8,"command":1,"bytes_hex":"0"})",
       R"({"op":"read_i2c_block_data","client":8,"command":2,"bytes_hex":"0012","length":1})",
       R"({"op":"read_i2c_block_data","client":8,"command":2,"length":33,"errno":5})",
       R"({"op":"write_i2c_block_data","client":8,"command":1,"bytes_hex":"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20"})"}) {
    auto Scene =
        create("smbus-O2.ko", std::string(R"(,"smbus":[)") + Item + "]");
    ASSERT_FALSE(bool(Scene)) << Item;
    llvm::consumeError(Scene.takeError());
  }
  auto Conflict = create(
      "consumer.ko",
      R"(,"kernel_id":"provider","smbus":[{"op":"read_byte","client":8,"value":1}])");
  ASSERT_FALSE(bool(Conflict));
  EXPECT_NE(llvm::toString(Conflict.takeError()).find("without kernel_id"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, PortIOChecksEachInstructionAndLogicHelper) {
  checkPortIO();
}

TEST_P(LinuxI386Execution, PortIOChecksEachInstructionAndLogicHelper) {
  checkPortIO();
}

void LinuxKernelExecution::checkPortIO() {
  const bool ARM = GetParam().ISA == GuestArchitecture::AArch64;
  const std::string Fields =
      R"(,"symbol":"guest_port","arguments":[768],"port_io":[)"
      R"({"op":"outb","port":46,"value":32},)"
      R"({"op":"inb","port":47,"value":"0xE9"},)"
      R"({"op":"outw","port":768,"value":"0xABCD"},)"
      R"({"op":"inw","port":768,"value":"0x1234"},)"
      R"({"op":"outl","port":128,"value":"0xA5A5B6B6"},)"
      R"({"op":"inl","port":768,"value":"0xFEDCBA98"}])";
  for (const char *File : {"port-O0.ko", "port-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(
        File, Fields,
        R"({"instruction_quantum":1,"actions_per_run":1,"limits":{"instructions":1000}})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    auto E = llvm::cantFail(Run.run());
    unsigned Steps = 0;
    uint64_t Consumed = 0, FirstTransfer = 0;
    while (E.Reason == Reason::Quantum) {
      ASSERT_LT(++Steps, 1100u);
      auto Snapshot = report(*Scene);
      auto *Ports = Snapshot.getAsObject()->getObject("port_io");
      ASSERT_TRUE(Ports);
      uint64_t N = 0;
      ASSERT_FALSE(
          Ports->getString("consumed").value_or("").getAsInteger(0, N));
      ASSERT_TRUE(N == Consumed || N == Consumed + 1);
      if (N == 1 && !Consumed)
        FirstTransfer = llvm::cantFail(Run.inspect()).Instructions;
      Consumed = N;
      llvm::cantFail(Run.resume());
      E = llvm::cantFail(Run.run());
    }
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    EXPECT_EQ(Consumed, 6u);
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getObject("port_io")->getString("transactions"), "0x6");
    if (ARM) {
      for (auto Name : {"logic_inb", "logic_inw", "logic_inl", "logic_outb",
                        "logic_outw", "logic_outl"})
        EXPECT_EQ(O.getObject("kernel_calls")->getString(Name), "0x1");
    } else {
      ASSERT_GT(FirstTransfer, 1u);
      auto Limited = create(File, Fields,
                            R"({"limits":{"instructions":)" +
                                std::to_string(FirstTransfer - 1) + "}}");
      ASSERT_TRUE(bool(Limited)) << llvm::toString(Limited.takeError());
      auto Stop = llvm::cantFail(Limited->Run->run());
      EXPECT_EQ(Stop.Reason, Reason::InstructionLimit) << Stop.Diagnostic;
      auto Partial = report(*Limited);
      EXPECT_EQ(
          Partial.getAsObject()->getObject("port_io")->getString("consumed"),
          "0x0");
    }
  }
  for (const char *Bad : {"[]", R"([{"op":"inw","port":65535,"value":0}])",
                          R"([{"op":"inb","port":1,"value":256}])",
                          R"([{"op":"inl","port":0,"value":"0x100000000"}])",
                          R"([{"op":"outb","port":1,"value":0,"extra":true}])",
                          R"([{"op":"insb","port":1,"value":0}])"}) {
    auto Scene = create("port-O2.ko", std::string(R"(,"port_io":)") + Bad);
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
  for (auto Row : {R"({"op":"inb","port":46,"value":32})",
                   R"({"op":"outb","port":47,"value":32})",
                   R"({"op":"outb","port":46,"value":33})",
                   R"({"op":"outw","port":46,"value":32})",
                   R"({"op":"outb","port":46,"value":32})"}) {
    auto Scene = create(
        "port-O2.ko",
        std::string(R"(,"symbol":"guest_port","arguments":[768],"port_io":[)") +
            Row + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.Reason, Reason::EnvironmentFailure);
    EXPECT_NE(Stop.Diagnostic.find("port_io"), std::string::npos);
    auto Partial = report(*Scene);
    bool Exhausted =
        llvm::StringRef(Row) == R"({"op":"outb","port":46,"value":32})";
    EXPECT_NE(Stop.Diagnostic.find(Exhausted ? "exhausted" : "mismatch"),
              std::string::npos);
    EXPECT_EQ(
        Partial.getAsObject()->getObject("port_io")->getString("consumed"),
        Exhausted ? "0x1" : "0x0");
  }
  auto Missing =
      create("port-O2.ko", R"(,"symbol":"guest_port_byte","arguments":[46])");
  ASSERT_TRUE(bool(Missing)) << llvm::toString(Missing.takeError());
  EXPECT_EQ(llvm::cantFail(Missing->Run->run()).State,
            ExecutionRunState::Failed);
  auto High = create("port-O2.ko",
                     R"(,"symbol":"guest_port_byte","arguments":["0x1002E"],)"
                     R"("port_io":[{"op":"inb","port":46,"value":42}])");
  ASSERT_TRUE(bool(High)) << llvm::toString(High.takeError());
  auto Stop = llvm::cantFail(High->Run->run());
  if (ARM) {
    EXPECT_EQ(Stop.Reason, Reason::EnvironmentFailure);
    return;
  }
  EXPECT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
  EXPECT_EQ(report(*High).getAsObject()->getString("return_value"), "0x2A");
  auto Imm =
      create("port-O2.ko",
             R"(,"symbol":"guest_port_immediate","arguments":["0x1234ABCD"],)"
             R"("port_io":[{"op":"outw","port":136,"value":"0xABCD"},)"
             R"({"op":"inw","port":136,"value":"0xBEEF"}])");
  ASSERT_TRUE(bool(Imm)) << llvm::toString(Imm.takeError());
  EXPECT_EQ(llvm::cantFail(Imm->Run->run()).Reason, Reason::Completed);
  EXPECT_EQ(report(*Imm).getAsObject()->getString("return_value"),
            "0x1234BEEF");
  for (unsigned Mode : {0u, 1u}) {
    auto Invalid = create(
        "port-O2.ko", R"(,"symbol":"guest_port_invalid","arguments":[)" +
                          std::to_string(Mode) +
                          R"(],"port_io":[{"op":"inb","port":46,"value":42}])");
    ASSERT_TRUE(bool(Invalid)) << llvm::toString(Invalid.takeError());
    EXPECT_EQ(llvm::cantFail(Invalid->Run->run()).State,
              ExecutionRunState::Failed);
    auto Partial = report(*Invalid);
    EXPECT_EQ(
        Partial.getAsObject()->getObject("port_io")->getString("consumed"),
        "0x0");
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationOwnsPortReservations) {
  checkPortReservations();
}

TEST_P(LinuxI386Execution, DriverRegistrationOwnsPortReservations) {
  checkPortReservations();
}

void LinuxKernelExecution::checkPortReservations() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  for (const char *File : {"region-O0.ko", "region-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 13; ++Mode) {
      SCOPED_TRACE(Mode);
      for (bool Wide : {false, true}) {
        if ((Wide && (Mode == 6 || Mode == 9 || Mode == 10)) ||
            (!Wide && (Mode == 11 || Mode == 12)))
          continue;
        SCOPED_TRACE(Wide);
        const auto Bits = I386 && !Wide ? "32" : "64";
        auto Fields =
            R"(,"symbol":"guest_region","arguments":[)" + std::to_string(Mode) +
            (Wide ? ",1]" : ",0]") +
            R"(,"import_kinds":{"ioport_resource":"opaque"},)"
            R"("driver_registrations":[{"io_region":"sensor","start":46,"length":2,)"
            R"("flags":"0x400000","address_bits":)" +
            Bits + R"(,"region":)" + (Mode == 13 ? "0}" : R"("0x4A000000"})");
        if (Mode == 6 || Mode == 10)
          Fields +=
              std::string(
                  R"(,{"io_region":"sensor","length":2,"region":"0x4B000000",)") +
              (Mode == 6 ? R"("start":47,"flags":"0x400000"})"
                         : R"("start":46,"flags":0})");
        auto Scene = create(File, Fields + "]");
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Stop = llvm::cantFail(Scene->Run->run());
        auto Snapshot = report(*Scene);
        const auto &O = *Snapshot.getAsObject();
        auto *D = O.getObject("driver_registrations");
        ASSERT_TRUE(D);
        auto *Rows = D->getArray("records");
        ASSERT_TRUE(Rows);
        auto *A = (*Rows)[0].getAsObject();
        ASSERT_TRUE(A);
        EXPECT_EQ(A->getInteger("address_bits"), I386 && !Wide ? 32 : 64);
        bool Pending = (Mode >= 1 && Mode <= 3) || Mode == 11 || Mode == 12;
        bool Live = Mode >= 4 && Mode <= 8;
        EXPECT_EQ(D->getString("consumed"), Pending      ? "0x0"
                                            : Mode == 10 ? "0x2"
                                                         : "0x1");
        EXPECT_EQ(D->getString("active"), Live ? "0x1" : "0x0");
        EXPECT_EQ(A->getString("status"), Pending      ? "pending"
                                          : Live       ? "active"
                                          : Mode == 13 ? "failed"
                                                       : "released");
        if (Mode != 0 && Mode != 5 && Mode != 10 && Mode != 13) {
          EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
          if (Mode == 6)
            EXPECT_NE(Stop.Diagnostic.find("overlapping active"),
                      std::string::npos);
          continue;
        }
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), Mode == 5    ? "0x4A000000"
                                               : Mode == 13 ? "0xC"
                                                            : "0x2A");
        if (Mode == 10)
          EXPECT_EQ((*Rows)[1].getAsObject()->getInteger("release_order"), 2);
      }
    }
  }
  for (
      const char *Bad :
      {R"({"io_region":"dev","start":65535,"length":2,"flags":0,"region":0})",
       R"({"io_region":"dev","start":0,"length":0,"flags":0,"region":0})",
       R"({"io_region":"dev","start":0,"length":2,"flags":1,"region":0})",
       R"({"io_region":"dev","start":0,"length":2,"flags":0,"region":1})",
       R"({"io_region":"dev","start":0,"length":2,"flags":0,"region":0,"address_bits":16})"}) {
    auto BadConfig = create(
        "region-O2.ko",
        std::string(
            R"(,"import_kinds":{"ioport_resource":"opaque"},"driver_registrations":[)") +
            Bad + "]");
    ASSERT_FALSE(bool(BadConfig)) << Bad;
    llvm::consumeError(BadConfig.takeError());
  }
}

TEST_P(LinuxKernelExecution,
       DriverRegistrationCopiesTemporaryPlatformResources) {
  checkPlatformPorts();
}

TEST_P(LinuxI386Execution, DriverRegistrationCopiesTemporaryPlatformResources) {
  checkPlatformPorts();
}

void LinuxKernelExecution::checkPlatformPorts() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  for (const char *File : {"region-O0.ko", "region-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 12; ++Mode) {
      SCOPED_TRACE(Mode);
      for (bool Wide : {false, true}) {
        if ((Wide && Mode >= 1 && Mode <= 3) || (!Wide && Mode == 5))
          continue;
        SCOPED_TRACE(Wide);
        const unsigned Size = I386 ? (Wide ? 40 : 32) : (Wide ? 96 : 64);
        auto Fields =
            R"(,"symbol":"guest_platform_ports","arguments":[)" +
            std::to_string(Mode) + (Wide ? ",1]" : ",0]") +
            R"(,"import_kinds":{"ioport_resource":"opaque"},)"
            R"("driver_policy":{"acpi_resource_checks":"off"},)"
            R"("driver_registrations":[{"platform_device":"guest","id":7,)"
            R"("device":"0x4B000000","io_resources":[)"
            R"({"start":768,"length":8,"name":"ctrl"},{"start":776,"length":2}],)"
            R"("data_hex":"0001ff03","resource_size":)" +
            std::to_string(Size);
        if (Mode == 10)
          Fields += R"(,"resource_errno":12)";
        if (Mode == 11)
          Fields += R"(,"data_errno":12)";
        if (Mode == 12)
          Fields += R"(,"add_errno":19)";
        auto Scene = create(File, Fields + "}]");
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Stop = llvm::cantFail(Scene->Run->run());
        auto Snapshot = report(*Scene);
        auto &O = *Snapshot.getAsObject();
        auto *D = O.getObject("driver_registrations");
        ASSERT_TRUE(D);
        if (Mode && Mode < 10) {
          EXPECT_EQ(Stop.Reason, Reason::EnvironmentFailure) << Stop.Diagnostic;
          EXPECT_EQ(D->getString("active"), "0x1");
          continue;
        }
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), Mode == 0    ? "0x2A"
                                               : Mode == 12 ? "0x13"
                                                            : "0xC");
        EXPECT_EQ(D->getString("active"), "0x0");
        auto *A = D->getArray("records")->front().getAsObject();
        EXPECT_EQ(A->getString("status"), "released");
        EXPECT_EQ(A->getInteger("resource_count"), 2);
        EXPECT_EQ(A->getInteger("resource_status"), Mode == 10 ? -12 : 0);
        EXPECT_EQ(A->getInteger("data_size"), 4);
        EXPECT_EQ(bool(A->get("data_status")), Mode != 10);
        EXPECT_EQ(bool(A->get("add_status")), Mode != 10 && Mode != 11);
        EXPECT_FALSE(A->get("resource_address"));
        if (Mode == 11)
          EXPECT_EQ(A->getInteger("data_status"), -12);
        auto *Calls = O.getObject("kernel_calls");
        EXPECT_EQ(Calls->getString(Mode ? "platform_device_put"
                                        : "platform_device_unregister"),
                  "0x1");
      }
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationTracksGenericNetlinkFamilies) {
  checkGenericNetlink();
}
TEST_P(LinuxI386Execution, DriverRegistrationTracksGenericNetlinkFamilies) {
  checkGenericNetlink();
}

void LinuxKernelExecution::checkGenericNetlink() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string Fields = R"(,"symbol":"guest_genl","arguments":[)";
  const std::string Offset = I386 ? "68" : "96";
  const std::string Head =
      R"({"genl_family":"first_family","name":"sensor","version":1,"module_offset":)" +
      Offset + R"(,"group_size":17,"groups":["sample","change"],)";
  const std::string IDs = R"("id":33,"mcgrp_offset":40,"errno":0})";
  for (const char *File : {"genl-O0.ko", "genl-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 14; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Input = Fields + std::to_string(Mode) +
                   R"(],"driver_registrations":[)" + Head +
                   (Mode == 8 ? R"("errno":17})" : IDs);
      if (Mode == 10 || Mode == 13) {
        Input +=
            R"(,{"genl_family":"next_family","name":"other","version":2,"module_offset":)" +
            Offset + R"(,"errno":0,"id":)" + (Mode == 10 ? "34}" : "33}");
      }
      auto Scene = create(File, Input + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = Scene->Run->run();
      ASSERT_TRUE(bool(End)) << llvm::toString(End.takeError());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      auto *Rows = D->getArray("records");
      ASSERT_TRUE(Rows && !Rows->empty());
      auto *A = Rows->front().getAsObject();
      bool Early = (Mode >= 1 && Mode <= 5) || Mode == 11 || Mode == 12;
      bool Live = Mode == 6 || Mode == 7 || Mode == 9 || Mode == 13;
      EXPECT_EQ(D->getString("consumed"), Early        ? "0x0"
                                          : Mode == 10 ? "0x2"
                                                       : "0x1");
      EXPECT_EQ(D->getString("active"), Live ? "0x1" : "0x0");
      EXPECT_EQ(A->getString("status"), Early       ? "pending"
                                        : Live      ? "active"
                                        : Mode == 8 ? "failed"
                                                    : "released");
      auto &Run = *Scene->Run;
      auto Bytes =
          llvm::cantFail(Run.readMemory(symbol(Run, "first_family"), 36));
      const bool Assigned = !Early && Mode != 8;
      EXPECT_EQ(read32le(Bytes.data()), Assigned    ? (Mode == 6 ? 34u : 33u)
                                        : Mode == 5 ? 11u
                                                    : 0u);
      EXPECT_EQ(read32le(Bytes.data() + 32), Assigned ? (Mode == 7 ? 41u : 40u)
                                             : Mode == 12 ? 30u
                                                          : 0u);
      if (Mode == 0 || Mode == 8 || Mode == 9 || Mode == 10) {
        ASSERT_EQ(End->Reason, Reason::Completed) << End->Diagnostic;
        EXPECT_EQ(O.getString("return_value"), Mode == 8 ? "0x11" : "0x2A");
        if (Mode == 10) {
          ASSERT_EQ(Rows->size(), 2u);
          EXPECT_EQ(A->getInteger("release_order"), 2);
          EXPECT_EQ((*Rows)[1].getAsObject()->getInteger("release_order"), 1);
        }
      } else {
        EXPECT_EQ(End->Reason, Reason::EnvironmentFailure) << End->Diagnostic;
      }
    }
    if (I386)
      continue;
    for (unsigned Mode : {0u, 1u}) {
      auto Scene = create(
          File,
          R"(,"symbol":"guest_modern_genl","arguments":[)" +
              std::to_string(Mode) +
              R"(],"driver_registrations":[{"genl_family":"modern_family",)"
              R"("name":"modern","version":3,"module_offset":112,"id":35,"mcgrp_offset":50,)"
              R"("groups":["sample","change"],"group_size":17,"errno":0}])");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      if (Mode == 0) {
        ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
        EXPECT_EQ(report(*Scene).getAsObject()->getString("return_value"),
                  "0x2A");
      } else {
        EXPECT_EQ(End.Reason, Reason::EnvironmentFailure);
        EXPECT_NE(End.Diagnostic.find("socket-private"), std::string::npos);
      }
    }
  }
  for (const auto *Bad :
       {R"("errno":0})", R"("errno":0,"id":18,"mcgrp_offset":21})",
        R"("errno":0,"id":1024,"mcgrp_offset":21})",
        R"("errno":0,"id":33,"mcgrp_offset":15})",
        R"("errno":0,"id":33,"mcgrp_offset":"0x7FFFFFFF"})",
        R"("errno":0,"id":33})", R"("errno":12})", R"("errno":17,"id":33})",
        R"("errno":22,"mcgrp_offset":40})"}) {
    auto Scene =
        create("genl-O2.ko",
               Fields + R"(0],"driver_registrations":[)" + Head + Bad + "]");
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationMapsOnlyLivePlatformName) {
  checkPlatformName();
}

TEST_P(LinuxI386Execution, DriverRegistrationMapsOnlyLivePlatformName) {
  checkPlatformName();
}

TEST_P(LinuxKernelExecution, DriverRegistrationShowsPrefixOnlyAfterAdd) {
  checkPlatformAddedPrefix();
}
TEST_P(LinuxI386Execution, DriverRegistrationShowsPrefixOnlyAfterAdd) {
  checkPlatformAddedPrefix();
}

void LinuxKernelExecution::checkPlatformAddedPrefix() {
  const std::string Start = R"(,"symbol":"guest_added_view","arguments":[)";
  const std::string Sensor =
      R"(],"driver_registrations":[{"platform_device":"sensor","id":1,)";
  for (auto File : {"platform-O0.ko", "platform-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 7; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields = Start + std::to_string(Mode) + Sensor +
                    R"("added_prefix_hex":"a10000002b000000"}])";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      auto E = llvm::cantFail(Run.run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      auto &Row = *D->getArray("records")->front().getAsObject();
      EXPECT_EQ(Row.getInteger("added_prefix_size"), 8);
      EXPECT_FALSE(Row.get("name_pointer"));
      const bool Mapped = Mode == 2 || Mode == 3 || Mode == 7;
      EXPECT_EQ(Row.getBoolean("prefix_mapped"), Mapped);
      if (Mode >= 1 && Mode <= 5)
        EXPECT_EQ(E.State, ExecutionRunState::Failed) << E.Diagnostic;
      else {
        ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
      }
      EXPECT_EQ(Row.getString("status"),
                Mode == 0 || Mode == 5 || Mode == 6 ? "released" : "active");
      uint64_t Handle = 0;
      ASSERT_FALSE(
          Row.getString("device").value_or("").getAsInteger(0, Handle));
      EXPECT_EQ(Handle % 4096, 4088u);
      auto Data = Run.readMemory(Handle, 8);
      if (Mapped) {
        ASSERT_TRUE(bool(Data)) << llvm::toString(Data.takeError());
        EXPECT_EQ(llvm::toHex(*Data, true), "a10000002b000000");
      } else {
        EXPECT_FALSE(bool(Data));
        llvm::consumeError(Data.takeError());
      }
    }
  }
  for (auto Bad :
       {R"("added_prefix_hex":"01")", R"("added_prefix_hex":"xyz")",
        R"("added_prefix_hex":"0000000000000000","add_errno":12)",
        R"("added_prefix_hex":"0000000000000000","name_pointer":true)",
        R"("added_prefix_hex":"0000000000000000","device":0)"}) {
    auto Scene = create("platform-O2.ko", Start + "0" + Sensor + Bad + "}]");
    if (Scene) {
      auto E = llvm::cantFail(Scene->Run->run());
      EXPECT_EQ(E.State, ExecutionRunState::Failed);
      EXPECT_NE(E.Diagnostic.find("added_prefix_hex"), std::string::npos);
    } else {
      EXPECT_NE(llvm::toString(Scene.takeError()).find("added_prefix_hex"),
                std::string::npos);
    }
  }
}

void LinuxKernelExecution::checkPlatformName() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const char *Prefix =
      R"(,"import_kinds":{"ioport_resource":"opaque"},)"
      R"("driver_registrations":[{"platform_device":"sensor","id":-1,)";
  for (const char *File : {"region-O0.ko", "region-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 9; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields =
          R"(,"symbol":"guest_platform_name","arguments":[)" +
          std::to_string(Mode) + "]" + Prefix +
          (Mode == 9 ? R"("device":"0x4B000000")" : R"("name_pointer":true)");
      if (Mode == 7)
        Fields += R"(,"add_errno":19)";
      auto Scene =
          create(File, Fields + "}]", R"({"pause_stages":["loaded"]})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &Run = *Scene->Run;
      auto Loaded = Run.run();
      ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
      ASSERT_EQ(Loaded->Stage, "loaded");
      auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
      const auto Before = Space->mappedBytes();
      ASSERT_EQ(llvm::toString(Run.resume()), "");
      auto Event = Run.run();
      ASSERT_TRUE(bool(Event)) << llvm::toString(Event.takeError());
      const auto &Stop = *Event;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      const bool Live = Mode == 3 || Mode == 4 || Mode == 6 || Mode >= 8;
      const bool Mapped = Live && Mode != 9;
      EXPECT_EQ(D->getString("active"), Live ? "0x1" : "0x0");
      EXPECT_EQ(Space->mappedBytes(), Before + (Mapped ? 4096 : 0));
      auto *A = D->getArray("records")->front().getAsObject();
      EXPECT_EQ(A->getString("status"), Live ? "active" : "released");
      if (Mode == 0 || Mode == 1 || Mode == 7 || Mode == 8) {
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), Mode == 7 ? "0x13" : "0x2A");
      } else {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed) << Stop.Diagnostic;
      }
      if (Mode == 9) {
        EXPECT_FALSE(A->get("name_address"));
        continue;
      }
      EXPECT_EQ(A->getBoolean("name_pointer"), true);
      uint64_t Page = 0, Handle = 0;
      ASSERT_FALSE(
          A->getString("name_address").value_or("").getAsInteger(0, Page));
      ASSERT_FALSE(A->getString("device").value_or("").getAsInteger(0, Handle));
      EXPECT_EQ(Handle, Page + 4096 - (I386 ? 4 : 8));
      EXPECT_EQ(llvm::cantFail(Space->canAccess(Page, 1, Read)), Mapped);
      EXPECT_EQ(llvm::cantFail(Space->canAccess(Handle, 1, Read)), Mapped);
      EXPECT_FALSE(llvm::cantFail(Space->canAccess(Page + 4096, 1, Read)));
      EXPECT_FALSE(llvm::cantFail(Space->canAccess(Page, 1, Write)));
      EXPECT_FALSE(llvm::cantFail(Space->canAccess(Handle, 1, Execute)));
      if (Mapped)
        EXPECT_EQ(word(Run, Handle), Page);
    }
  }
  for (
      const auto *Bad :
      {R"("name_pointer":false)", R"("name_pointer":1)",
       R"("name_pointer":true,"device":0)",
       R"("name_pointer":true,"device":"0x4B000000")",
       R"("name_pointer":true},{"platform_device":"other","id":1,"device":"0x36000008")",
       R"("name_pointer":true},{"platform_device":"other","id":1,"device":"0x36001000")"}) {
    auto Scene = create("region-O2.ko", std::string(Prefix) + Bad + "}]");
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, IOMappingsPreservePhysicalOffsetsAndLifetimes) {
  checkIOMappings();
}

TEST_P(LinuxI386Execution, IOMappingsPreservePhysicalOffsetsAndLifetimes) {
  checkIOMappings();
}

void LinuxKernelExecution::checkIOMappings() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const bool ARM = GetParam().ISA == GuestArchitecture::AArch64;
  auto Options = [&](unsigned Page, bool Wide) {
    return R"(,"kernel_page_size":)" + std::to_string(Page) +
           R"(,"io_mappings":{"address_bits":)" +
           (Wide || !I386 ? "64" : "32") + R"(,"requests":[)";
  };
  auto Row = [](const char *Op, bool Wide, unsigned Page, unsigned Mode = 0) {
    const char *Address = Mode == 10 ? "0x12340FFF"
                          : Wide     ? "0x112340023"
                                     : "0x12340023";
    std::string S = std::string(R"({"op":")") + Op + R"(","physical":")" +
                    Address + R"(","size":)" + (Mode == 10 ? "2" : "4");
    if (llvm::StringRef(Op).ends_with("_prot"))
      S += R"(,"prot":"0x102")";
    if (Mode == 1)
      return S + R"(,"fail":true})";
    std::string Bytes((Mode == 10 ? 4 : 2) * Page, '0');
    if (Mode == 10)
      Bytes.replace(2 * 4095, 4, "200A");
    else
      Bytes.replace(2 * 0x23, 8, Mode == 7 ? "5a000000" : "3700f12a");
    return S + R"(,"bytes_hex":")" + Bytes + R"("})";
  };
  for (unsigned Page : {4096u, 16384u, 65536u}) {
    if (!ARM && Page != 4096)
      continue;
    SCOPED_TRACE(Page);
    for (bool Wide : {false, true}) {
      SCOPED_TRACE(Wide);
      std::string Fields = R"(,"symbol":"guest_io_memory","arguments":[0])" +
                           Options(Page, Wide) + Row("ioremap", Wide, Page) +
                           "," + Row("ioremap_prot", Wide, Page) + "]}";
      auto Scene =
          create("firmware-O2.ko", Fields, R"({"pause_stages":["loaded"]})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &R = *Scene->Run;
      ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
      auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
      const auto Before = Space->mappedBytes();
      uint64_t Previous = 0;
      for (unsigned Prot : {0u, 1u}) {
        GuestInvocationRequest Call;
        Call.ABI = ABI;
        Call.Entry = symbol(R, "guest_io_open");
        Call.Arguments = {{uint64_t(Wide), {}}, {Prot, {}}};
        ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
        auto Step = llvm::cantFail(R.run());
        ASSERT_TRUE(Step.Invocation) << Step.Diagnostic;
        const auto Address = Step.Invocation->Value;
        ASSERT_NE(Address, 0u);
        ASSERT_NE(Address, Previous);
        EXPECT_EQ(Address % Page, 0x23u);
        EXPECT_EQ(Space->mappedBytes(), Before + Page);
        EXPECT_EQ(word(R, Address), 0x2af10037u);
        EXPECT_FALSE(llvm::cantFail(Space->canAccess(Address, 1, Write)));
        EXPECT_FALSE(llvm::cantFail(Space->canAccess(Address, 1, Execute)));
        EXPECT_FALSE(
            llvm::cantFail(Space->canAccess(Address - 0x23 + Page, 1, Read)));
        auto Snapshot = report(*Scene);
        auto *IO = Snapshot.getAsObject()->getObject("io_mappings");
        ASSERT_TRUE(IO);
        EXPECT_EQ(IO->getString("active"), "0x1");
        EXPECT_EQ(IO->getInteger("address_bits"), Wide || !I386 ? 64 : 32);
        auto *Rows = IO->getArray("records");
        ASSERT_TRUE(Rows && Rows->size() == 2);
        EXPECT_EQ((*Rows)[0].getAsObject()->getString("status"),
                  Prot ? "released" : "active");
        EXPECT_EQ((*Rows)[1].getAsObject()->getString("status"),
                  Prot ? "active" : "pending");
        EXPECT_EQ((*Rows)[1].getAsObject()->getString("prot"), "0x102");
        Call.Entry = symbol(R, "guest_io_close");
        Call.Arguments = {{Address, {}}};
        ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
        auto Closed = llvm::cantFail(R.run());
        ASSERT_TRUE(Closed.Invocation) << Closed.Diagnostic;
        EXPECT_EQ(Closed.Invocation->Value, 17u);
        EXPECT_EQ(Space->mappedBytes(), Before);
        EXPECT_FALSE(llvm::cantFail(Space->canAccess(Address, 1, Read)));
        Previous = Address;
      }
    }
  }

  for (auto *File : {"firmware-O0.ko", "firmware-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 13; ++Mode) {
      if (Mode == 11 && !ARM)
        continue;
      SCOPED_TRACE(Mode);
      const char *Op = Mode == 9    ? "ioremap_cache"
                       : Mode == 11 ? "__ioremap_prot"
                                    : "ioremap";
      auto Fields = R"(,"symbol":"guest_io_memory","arguments":[)" +
                    std::to_string(Mode) + "]" + Options(4096, false) +
                    Row(Op, false, 4096, Mode == 7 ? 0 : Mode);
      if (Mode == 6 || Mode == 7 || Mode == 8)
        Fields += "," + Row(Op, false, 4096, 7);
      auto Scene = create(File, Fields + "]}");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      const auto *IO = O.getObject("io_mappings");
      ASSERT_TRUE(IO);
      if ((Mode >= 2 && Mode <= 6) || Mode == 8 || Mode >= 12) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed) << Stop.Diagnostic;
        if (Mode == 12 || Mode == 13)
          EXPECT_NE(Stop.Diagnostic.find(Mode == 12 ? "negative BIOS"
                                                    : "active I/O mapping"),
                    std::string::npos);
        if (Mode == 4 || Mode == 5)
          EXPECT_NE(Stop.Diagnostic.find("requires an active mapping address"),
                    std::string::npos);
        if (Mode == 6)
          EXPECT_NE(Stop.Diagnostic.find("overlap physical pages"),
                    std::string::npos);
        EXPECT_EQ(IO->getString("consumed"), Mode == 8 ? "0x2" : "0x1");
        EXPECT_EQ(IO->getString("active"),
                  Mode == 2 || Mode == 5 || Mode == 13 ? "0x0" : "0x1");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(IO->getString("active"), "0x0");
      if (Mode == 0) {
        EXPECT_EQ(O.getObject("kernel_calls")->getString("check_signature"),
                  "0x3");
        EXPECT_EQ(O.getString("helper_bytes"), "0xA");
      }
      EXPECT_EQ(IO->getString("released"), Mode == 1   ? "0x0"
                                           : Mode == 7 ? "0x2"
                                                       : "0x1");
      if (Mode == 1)
        EXPECT_EQ(IO->getString("reserved_bytes"), "0x0");
    }
  }

  for (
      const char *Bad :
      {R"({"op":"ioremap","physical":0,"size":1,"bytes_hex":"00"})",
       R"({"op":"ioremap","physical":0,"size":1,"bytes_hex":"00","fail":true})",
       R"({"op":"ioremap","physical":0,"size":0,"fail":true})",
       R"({"op":"ioremap","physical":"0xFFFFFFFFFFFFFFFF","size":2,"fail":true})",
       R"({"op":"ioremap","physical":8,"size":1,"prot":0,"fail":true})",
       R"({"op":"ioremap_prot","physical":8,"size":1,"fail":true})",
       R"({"op":"missing","physical":0,"size":16,"fail":true})"}) {
    auto Scene = create("firmware-O2.ko", Options(4096, false) + Bad + "]}");
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
  for (bool Prot : {false, true}) {
    auto Fields =
        std::string(R"(,"symbol":"guest_io_open","arguments":[0,)") +
        (Prot ? "1" : "0") + "]" + Options(4096, false) +
        (Prot
             ? R"({"op":"ioremap_prot","physical":"0x12340023","size":4,"prot":1,"fail":true})"
             : R"({"op":"ioremap","physical":"0x12340023","size":3,"fail":true})");
    auto Scene = create("firmware-O2.ko", Fields + "]}");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    EXPECT_NE(
        Stop.Diagnostic.find(Prot ? "protection mismatch" : "range mismatch"),
        std::string::npos);
    auto Snapshot = report(*Scene);
    EXPECT_EQ(
        Snapshot.getAsObject()->getObject("io_mappings")->getString("consumed"),
        "0x0");
  }
}

TEST_P(LinuxKernelExecution, FirmwareCallbacksResumeTheCorrectGate) {
  checkFirmwareCallbacks();
}
TEST_P(LinuxI386Execution, FirmwareCallbacksResumeTheCorrectGate) {
  checkFirmwareCallbacks();
}

void LinuxKernelExecution::checkFirmwareCallbacks() {
  const std::string Prefix =
      R"({"op":"request_firmware_nowait","name":"radio.bin",
    "device":"0x5a00","uevent":true,"callback":"fw_received",)";
  const std::string Start = Prefix + R"("gfp":"0xdc0",)";
  const std::string Early = Start + R"("delivery":"before_return",)";
  const std::string Wait =
      Start + R"("delivery":"on_wait","completion":"0x60000000",)";
  const std::string Data = R"("bytes_hex":"00FF2A"})";
  const std::string Missing = R"("missing":true})";
  auto Fields = [](const std::string &Rows, int Later, int Timeout = 73) {
    return R"(,"symbol":"guest_fwasync","spinlock_layout":"qspinlock","heap":{"size":4096,"fill":0},"arguments":["0x60000000",)" +
           std::to_string(Later) + "," + std::to_string(Timeout) +
           R"(],"firmware":[)" + Rows + "]";
  };
  for (auto File : {"fwasync-O0.ko", "fwasync-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Check = [&](const std::string &Rows, int Later, int Timeout,
                     llvm::StringRef Expected) {
      auto Scene = create(File, Fields(Rows, Later, Timeout));
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Expected);
      const auto *F = O.getObject("firmware");
      ASSERT_TRUE(F);
      EXPECT_EQ(F->getString("requests"), "0x1");
      EXPECT_EQ(F->getString("async_requests"), "0x1");
      EXPECT_EQ(F->getString("consumed"), "0x1");
      EXPECT_EQ(F->getString("active"), "0x0");
      EXPECT_EQ(F->getBoolean("pending"), false);
      EXPECT_EQ(F->getString("released"), Expected == "0x2A" ? "0x1" : "0x0");
      EXPECT_EQ(F->getString("missing"), Expected == "0x2B" ? "0x1" : "0x0");
      EXPECT_EQ(F->getString("rejected"), Expected == "0x2C" ? "0x1" : "0x0");
      EXPECT_EQ(F->getString("callbacks"), Expected == "0x2C" ? "0x0" : "0x1");
    };
    Check(Early + Data, 0, 17, "0x2A");
    Check(Early + Missing, 0, 0, "0x2B");
    Check(Wait + R"("context":"0x60000000",)" + Data, 1, 73, "0x2A");
    Check(Wait + Missing, 1, 0, "0x2B");
    Check(Start + R"("errno":12})", 0, 0, "0x2C");
    auto Scene = create(
        File, R"(,"symbol":"guest_static_async","spinlock_layout":"qspinlock",
      "firmware":[{"op":"request_firmware_nowait","name":"radio.bin","device":"0x5a00",
      "uevent":true,"gfp":"0xdc0","callback":"fw_received","delivery":"on_wait",
      "completion_symbol":"fw_done","bytes_hex":"00ff2a"}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
  }
  for (const auto &Bad : std::vector<std::string>{
           Start + Data, Early + R"("completion":8,)" + Data,
           Early + R"("missing":false})", Early + R"("missing":true,)" + Data,
           Start + R"("delivery":"on_wait",)" + Data,
           Start + R"("delivery":"on_wait","completion":9,)" + Data,
           Wait + R"("completion_symbol":"fw_done",)" + Data,
           Early + R"("completion_symbol":"fw_done",)" + Data,
           Start + R"("delivery":"before_return","errno":5})",
           Prefix + R"("gfp":"0x100000000","errno":5})",
           Start + R"("errno":12,"missing":true})"}) {
    SCOPED_TRACE(Bad);
    auto Scene = create("fwasync-O2.ko", Fields(Bad, 0));
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  for (
      const auto &Wrong : std::vector<std::string>{
          Prefix + R"("gfp":1,"errno":12})", Early + R"("context":0,)" + Data,
          R"({"op":"request_firmware_nowait","name":"radio.bin","device":"0x5a00","uevent":false,"callback":"fw_received","gfp":"0xdc0","errno":12})",
          R"({"op":"request_firmware_nowait","name":"radio.bin","device":"0x5a00","uevent":true,"callback":"guest_submit","gfp":"0xdc0","errno":12})"}) {
    auto Scene = create("fwasync-O2.ko", Fields(Wrong, 0));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
    auto Snapshot = report(*Scene);
    const auto *F = Snapshot.getAsObject()->getObject("firmware");
    ASSERT_TRUE(F);
    EXPECT_EQ(F->getString("consumed"), "0x0");
    EXPECT_EQ(F->getString("callbacks"), "0x0");
    EXPECT_EQ(F->getBoolean("pending"), false);
  }
}

TEST_P(LinuxKernelExecution, BufferedFirmwareKeepsCallerOwnership) {
  checkFirmwareBuffers();
}
TEST_P(LinuxI386Execution, BufferedFirmwareKeepsCallerOwnership) {
  checkFirmwareBuffers();
}

void LinuxKernelExecution::checkFirmwareBuffers() {
  const std::string Heap = R"(,"heap":{"size":4096,"fill":165})";
  for (auto Fixture : {"fwbuf-O0.ko", "fwbuf-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Heap + R"(,"symbol":"guest_fwbuf",
      "arguments":["0x60000000"],"firmware":[
      {"op":"request_firmware_into_buf","device":"0x5a00","name":"eeprom","size":7,"bytes_hex":"0081FF"},
      {"op":"request_partial_firmware_into_buf","device":"0x5a00","name":"rom","size":4,"offset":"0x12345678","bytes_hex":"0A80"},
      {"op":"request_firmware_into_buf","device":"0x5a00","name":"absent","size":8,"errno":2}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *F = O.getObject("firmware");
    ASSERT_TRUE(F);
    EXPECT_EQ(F->getString("requests"), "0x3");
    EXPECT_EQ(F->getString("consumed"), "0x3");
    EXPECT_EQ(F->getString("active"), "0x0");
    EXPECT_EQ(F->getString("released"), "0x2");
    EXPECT_EQ(F->getString("reserved_bytes"), "0x2000");
    EXPECT_EQ(F->getString("buffer_requests"), "0x3");
    EXPECT_EQ(F->getString("copied_bytes"), "0x5");
    auto Data = llvm::cantFail(Scene->Run->readMemory(0x60000000, 8));
    EXPECT_EQ(llvm::toHex(Data), "A500812A80A5A5A5");
  }
  const std::string Spec =
      Heap + R"(,"symbol":"guest_fwbuf_request","firmware":[
    {"op":"request_partial_firmware_into_buf","device":"0x5a00","name":"rom","size":8,"offset":17,"bytes_hex":"1122"}])";
  for (const char *Args :
       {R"(["0x60000000","0x60000040",8,18])",
        R"(["0x60000000","0x60000040",7,17])",
        R"(["0x60000000","0x60000003",8,17])",
        R"(["0x60000003","0x60000000",8,17])",
        R"(["0x60000000","0x60000ffc",8,17])", R"(["0x60000000",0,8,17])",
        R"([0,"0x60000040",8,17])"}) {
    SCOPED_TRACE(Args);
    auto Scene = create("fwbuf-O2.ko", Spec + R"(,"arguments":)" + Args);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    auto Snapshot = report(*Scene);
    auto *F = Snapshot.getAsObject()->getObject("firmware");
    ASSERT_TRUE(F);
    EXPECT_EQ(F->getString("consumed"), "0x0");
    EXPECT_EQ(F->getString("copied_bytes"), "0x0");
    EXPECT_EQ(F->getString("active"), "0x0");
    for (uint64_t Addr : {0x60000000, 0x60000040, 0x60000ffc}) {
      auto Data = llvm::cantFail(Scene->Run->readMemory(Addr, 4));
      EXPECT_EQ(llvm::toHex(Data), "A5A5A5A5");
    }
  }
  for (
      const char *Bad :
      {R"({"op":"request_firmware","device":0,"name":"a","size":2,"errno":2})",
       R"({"op":"request_firmware_into_buf","device":0,"name":"a","size":0,"errno":2})",
       R"({"op":"request_firmware_into_buf","device":0,"name":"a","size":1,"bytes_hex":"12AA"})",
       R"({"op":"request_firmware_into_buf","device":0,"name":"a","size":3,"offset":0,"errno":2})",
       R"({"op":"request_partial_firmware_into_buf","device":0,"name":"a","size":3,"errno":2})",
       R"({"op":"request_partial_firmware_into_buf","device":0,"name":"a","offset":3,"errno":2})"}) {
    auto Scene =
        create("fwbuf-O2.ko",
               Heap + R"(,"symbol":"guest_fwbuf","firmware":[)" + Bad + "]");
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, FirmwareRequestsPreserveSeparateLifetimes) {
  checkFirmwareRequests();
}

void LinuxKernelExecution::checkFirmwareRequests() {
  for (auto Fixture : {"firmware-O0.ko", "firmware-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_firmware","firmware":[
      {"op":"request_firmware","device":"0x5a00","name":"board/radio.bin","bytes_hex":"008012ff"},
      {"op":"firmware_request_nowarn","device":"0x5a00","name":"board/missing","errno":2},
      {"op":"request_firmware_direct","device":"0x5a00","name":"board/extra.bin","bytes_hex":"2a"},
      {"op":"firmware_request_platform","device":0,"name":"platform.bin","errno":5}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *F = O.getObject("firmware");
    ASSERT_TRUE(F);
    EXPECT_EQ(F->getString("requests"), "0x4");
    EXPECT_EQ(F->getString("consumed"), "0x4");
    EXPECT_EQ(F->getString("active"), "0x0");
    EXPECT_EQ(F->getString("released"), "0x2");
    EXPECT_EQ(F->getString("reserved_bytes"), "0x4000");
    ASSERT_TRUE(O.getObject("kernel_calls"));
    EXPECT_EQ(O.getObject("kernel_calls")->getString("release_firmware"),
              "0x3");
  }
}

TEST_P(LinuxKernelExecution, FirmwareReleaseBeforeAnyRequestAcceptsOnlyNull) {
  checkFirmwareRelease();
}

void LinuxKernelExecution::checkFirmwareRelease() {
  for (auto Fixture : {"firmware-O0.ko", "firmware-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (bool Null : {true, false}) {
      auto Scene = create(
          Fixture, Null ? R"(,"symbol":"guest_release","arguments":[0])"
                        : R"(,"symbol":"guest_release","arguments":[1])");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      if (!Null) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed);
        EXPECT_NE(E.Diagnostic.find("active descriptor"), std::string::npos)
            << E.Diagnostic;
        continue;
      }
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_FALSE(O.get("firmware"));
      EXPECT_EQ(O.getString("return_value"), "0x11");
      ASSERT_TRUE(O.getObject("kernel_calls"));
      EXPECT_EQ(O.getObject("kernel_calls")->getString("release_firmware"),
                "0x1");
    }
  }
}

TEST_P(LinuxKernelExecution, FirmwareBecomesUnreadableOnRelease) {
  checkFirmwareLifetime();
}

void LinuxKernelExecution::checkFirmwareLifetime() {
  auto Scene = create("firmware-O2.ko", R"(,"firmware":[
    {"op":"request_firmware","device":"0x5a00","name":"board/radio.bin","bytes_hex":"00ff0180"}])",
                      R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
  auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
  const auto Before = Space->mappedBytes();
  GuestInvocationRequest Call;
  Call.ABI = ABI;
  Call.Entry = symbol(R, "guest_acquire");
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Acquired = llvm::cantFail(R.run());
  ASSERT_TRUE(Acquired.Invocation) << Acquired.Diagnostic;
  const auto Object = Acquired.Invocation->Value;
  ASSERT_NE(Object, 0u);
  EXPECT_EQ(Space->mappedBytes(), Before + 8192);
  EXPECT_EQ(word(R, Object), 4u);
  const auto Data =
      word(R, Object + (GetParam().ISA == GuestArchitecture::X86 ? 4 : 8));
  EXPECT_EQ(Data % 65536, 0u);
  EXPECT_EQ(word(R, Data), 0x8001ff00u);
  for (auto Pointer : {Object, Data}) {
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Pointer, 1, Write)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Pointer, 1, Execute)));
  }
  Call.Entry = symbol(R, "guest_release");
  Call.Arguments = {{Object, {}}};
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Released = llvm::cantFail(R.run());
  ASSERT_TRUE(Released.Invocation) << Released.Diagnostic;
  EXPECT_EQ(Released.Invocation->Value, 17u);
  EXPECT_EQ(Space->mappedBytes(), Before);
  EXPECT_FALSE(llvm::cantFail(Space->canAccess(Object, 1, Read)));
  EXPECT_FALSE(llvm::cantFail(Space->canAccess(Data, 1, Read)));
}

TEST_P(LinuxKernelExecution, FirmwareFailuresDoNotConsumeUnmatchedRequests) {
  checkFirmwareFailures();
}

void LinuxKernelExecution::checkFirmwareFailures() {
  const char *Fields = R"(,"firmware":[{"op":"request_firmware",
    "device":"0x5a00","name":"board/radio.bin","bytes_hex":"008012ff"}])";
  struct Case {
    const char *Request, *Error;
    bool Consumed, Active;
  };
  for (auto [Request, Error, Consumed, Active] :
       {Case{R"(,"symbol":"guest_bad_output","arguments":[0])", "not writable",
             false, false},
        Case{R"(,"symbol":"guest_release","arguments":[1])",
             "active descriptor", false, false},
        Case{R"(,"symbol":"guest_double_release")", "active descriptor", true,
             false},
        Case{R"(,"symbol":"guest_firmware")", "exhausted", true, true}}) {
    SCOPED_TRACE(Request);
    auto Scene = create("firmware-O2.ko", std::string(Fields) + Request);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Error), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *F = Snapshot.getAsObject()->getObject("firmware");
    ASSERT_TRUE(F);
    EXPECT_EQ(F->getString("consumed"), Consumed ? "0x1" : "0x0");
    EXPECT_EQ(F->getString("active"), Active ? "0x1" : "0x0");
  }
  for (
      const char *Item :
      {R"({"op":"request_firmware_direct","device":23040,"name":"board/radio.bin","errno":2})",
       R"({"op":"request_firmware","device":0,"name":"board/radio.bin","errno":2})",
       R"({"op":"request_firmware","device":23040,"name":"board/radio.bi","errno":2})"}) {
    auto Scene = create(
        "firmware-O2.ko",
        std::string(R"(,"symbol":"guest_acquire","firmware":[)") + Item + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find("mismatch"), std::string::npos) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto *F = Snapshot.getAsObject()->getObject("firmware");
    ASSERT_TRUE(F);
    EXPECT_EQ(F->getString("consumed"), "0x0");
  }
}

TEST_P(LinuxKernelExecution, FirmwareRequiresOneOutcomeAndBoundedInputs) {
  checkFirmwareInputs();
}

void LinuxKernelExecution::checkFirmwareInputs() {
  for (
      auto Item :
      {"", "false", "{}", R"({"op":"request_firmware","name":"bin","errno":2})",
       R"({"op":"request_firmware","name":"","device":0,"errno":2})",
       R"({"op":"request_firmware_nowait","name":"bin","device":0,"errno":2})",
       R"({"op":"request_firmware","name":"bin","device":0,"errno":0})",
       R"({"op":"request_firmware","name":"bin","device":0,"errno":4096})",
       R"({"op":"request_firmware","name":"bin","device":0,"errno":2,"bytes_hex":"00"})",
       R"({"op":"request_firmware","name":"bin","device":0,"bytes_hex":""})",
       R"({"op":"request_firmware","name":"bin","device":0,"bytes_hex":"z0"})",
       R"({"op":"request_firmware","name":"bin","device":0,"bytes_hex":"0"})"}) {
    SCOPED_TRACE(Item);
    auto Bad =
        create("firmware-O2.ko", std::string(R"(,"firmware":[)") + Item + "]");
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
  for (auto Prefix :
       {R"(,"kernel_id":"provider")", R"(,"memory_limit":143360)"}) {
    auto Bad = create(
        "firmware-O2.ko",
        std::string(Prefix) +
            R"(,"firmware":[{"op":"request_firmware","name":"bin","device":0,"bytes_hex":"00"}])");
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxKernelExecution, DeviceTreeSharesRawCellsAcrossTypedHelpers) {
  checkTreeCells();
}
TEST_P(LinuxI386Execution, DeviceTreeSharesRawCellsAcrossTypedHelpers) {
  checkTreeCells();
}

void LinuxKernelExecution::checkTreeCells() {
  for (auto Fixture : {"of-O0.ko", "of-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_properties",
      "device_tree":[{"device":"0x5a00","fwnode":"0x5b00","of_node":"0x5c00",
        "properties":{"enabled":"","cells":"0102030480ff0042","odd":"00ff0204ff"}}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Tree = O.getObject("device_tree");
    ASSERT_TRUE(Tree);
    EXPECT_EQ(Tree->getString("nodes"), "0x1");
    EXPECT_EQ(Tree->getString("handles"), "0x3");
    EXPECT_EQ(Tree->getString("properties"), "0x3");
    EXPECT_EQ(Tree->getString("bytes"), "0xD");
  }
}

TEST_P(LinuxKernelExecution, DeviceTreeSharesReadOnlyStringsAcrossAPIs) {
  checkTreeStrings();
}
TEST_P(LinuxI386Execution, DeviceTreeSharesReadOnlyStringsAcrossAPIs) {
  checkTreeStrings();
}

void LinuxKernelExecution::checkTreeStrings() {
  const std::string Fields = R"(,"device_tree":[
    {"device":"0x5a00","fwnode":"0x5b00","of_node":"0x5c00",
     "properties":{"colors":"7265640000626c75650072656400","flag":"",
                   "broken":"610062","unterminated":"ff"}}])";
  for (auto Fixture : {"of-O0.ko", "of-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (auto Symbol : {"guest_tree_strings", "guest_partial_strings"}) {
      SCOPED_TRACE(Symbol);
      auto Scene = create(Fixture, Fields + R"(,"symbol":")" + Symbol + "\"");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = Scene->Run->run();
      ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
      ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      const auto *Tree = O.getObject("device_tree");
      ASSERT_TRUE(Tree);
      EXPECT_EQ(Tree->getString("mapped_bytes"), "0x1000");
      EXPECT_EQ(Tree->getString("bytes"), "0x12");
    }
  }
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  for (
      auto [Request, Text] :
      {std::pair{R"(,"symbol":"guest_overwrite_property")", "not writable"},
       std::pair{
           I386
               ? R"(,"symbol":"guest_string_range","arguments":["0x60000ffc",2,0])"
               : R"(,"symbol":"guest_string_range","arguments":["0x60000ff8",2,0])",
           "not writable"},
       std::pair{
           R"(,"symbol":"guest_string_range","arguments":[0,0,"0xffffffff"])",
           "negative"},
       std::pair{
           I386
               ? R"(,"symbol":"guest_string_range","arguments":["0x60000000","0xffffffff",1])"
               : R"(,"symbol":"guest_string_range","arguments":["0x60000000","0xffffffffffffffff",1])",
           "overflows"}}) {
    SCOPED_TRACE(Request);
    auto Scene = create(
        "of-O2.ko", Fields + R"(,"heap":{"size":4096,"fill":165})" + Request);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    EXPECT_EQ(E->State, ExecutionRunState::Failed);
    EXPECT_NE(E->Diagnostic.find(Text), std::string::npos) << E->Diagnostic;
    auto Last = llvm::cantFail(Scene->Run->readMemory(HeapBase + 4088, 8));
    EXPECT_EQ(read64le(Last.data()), 0xa5a5a5a5a5a5a5a5ULL);
  }
}

TEST_P(LinuxKernelExecution, EmptyOFStringFollowsGKIPropertyLengthCheck) {
  for (auto Label : {"", "android12-5.10", "android13-5.10", "android13-5.15",
                     "android14-5.15", "android14-6.1", "android15-6.6",
                     "android16-6.12", "android17-6.18"}) {
    SCOPED_TRACE(Label);
    std::string Fields = R"(,"symbol":"guest_flag_string",
      "device_tree":[{"device":"0x5a00","of_node":"0x5c00","properties":{"flag":""}}])";
    if (*Label)
      Fields += (llvm::Twine(R"(,"gki":")") + Label + "\"").str();
    auto Scene = create("of-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
    const bool Legacy = llvm::StringRef(Label).contains("-5.");
    EXPECT_EQ(report(*Scene).getAsObject()->getString("return_value"),
              Legacy ? "0x54" : "0x3D");
  }
}

TEST_P(LinuxKernelExecution, DeviceTreeBoundsOutputsAndKeepsNodesDistinct) {
  checkTreeOutputs();
}
TEST_P(LinuxI386Execution, DeviceTreeBoundsOutputsAndKeepsNodesDistinct) {
  checkTreeOutputs();
}

void LinuxKernelExecution::checkTreeOutputs() {
  const std::string Fields = R"(,"heap":{"size":4096,"fill":165},
    "device_tree":[
      {"device":"0x5a00","of_node":"0x5c00","properties":{"cells":"0102030480ff0042"}},
      {"device":"0x5b00","fwnode":"0x5a00","properties":{"cells":"11223344"}}])";
  for (
      auto [Request, Expected] :
      {std::pair{
           R"(,"symbol":"guest_property_buffer","arguments":["0x5a00","0x60000ff8",2])",
           0x80ff004201020304ULL},
       std::pair{
           R"(,"symbol":"guest_property_index","arguments":[0,"0x60000ff8"])",
           0x0102030480ff0042ULL},
       std::pair{
           R"(,"symbol":"guest_property_buffer","arguments":["0x5b00","0x60000ff9",1])",
           0xa5a5a511223344a5ULL}}) {
    SCOPED_TRACE(Request);
    auto Scene = create("of-O2.ko", Fields + Request);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
    EXPECT_EQ(report(*Scene).getAsObject()->getString("return_value"), "0x0");
    auto Last = llvm::cantFail(Scene->Run->readMemory(HeapBase + 4088, 8));
    EXPECT_EQ(read64le(Last.data()), Expected);
  }
  for (
      auto [Request, Reason] :
      {std::pair{
           R"(,"symbol":"guest_property_buffer","arguments":["0x5a00","0x60000ffc",2])",
           "writable"},
       std::pair{
           R"(,"symbol":"guest_property_buffer","arguments":["0x5c00","0x60000ff8",2])",
           "handle"},
       std::pair{
           R"(,"symbol":"guest_property_buffer","arguments":["0x5a00","0x60000ff8","0x40000000"])",
           "range"},
       std::pair{
           R"(,"symbol":"guest_property_index","arguments":["0xffffffff","0x60000ff8"])",
           "range"},
       std::pair{R"(,"symbol":"guest_property_count","arguments":[0])",
                 "element size"},
       std::pair{
           R"(,"symbol":"guest_property_name","arguments":["0x5a00","0x60000000"])",
           "unterminated"},
       std::pair{R"(,"symbol":"guest_property_name","arguments":["0x5a00",1])",
                 "readable"}}) {
    SCOPED_TRACE(Request);
    auto Scene = create("of-O2.ko", Fields + Request);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    EXPECT_EQ(E->State, ExecutionRunState::Failed);
    EXPECT_NE(E->Diagnostic.find(Reason), std::string::npos) << E->Diagnostic;
    auto Last = llvm::cantFail(Scene->Run->readMemory(HeapBase + 4088, 8));
    EXPECT_EQ(read64le(Last.data()), 0xa5a5a5a5a5a5a5a5ULL);
  }
}

TEST_P(LinuxI386Execution, DeviceTreeRejectsWideAndErrorHandles) {
  for (auto Handle : {"0x100000000", "0xfffff001", "0xffffffff"}) {
    auto Scene =
        create("of-O2.ko", std::string(R"(,"device_tree":[{"fwnode":")") +
                               Handle + R"(","properties":{}}])");
    ASSERT_FALSE(bool(Scene)) << Handle;
    EXPECT_NE(llvm::toString(Scene.takeError()).find("device_tree handle"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution,
       DeviceTreeRejectsAmbiguousHandlesAndInvalidProperties) {
  for (
      auto Items :
      {"", "null", R"({"properties":{}})", R"({"device":1})",
       R"({"device":0,"properties":{}})",
       R"({"device":"0xfffffffffffff001","properties":{}})",
       R"({"device":1,"properties":{}},{"device":1,"properties":{"x":"00"}})",
       R"({"of_node":1,"properties":{}},{"device":2,"of_node":1,"properties":{}})",
       R"({"fwnode":1,"properties":{"../cells":"ff"}})",
       R"({"fwnode":1,"properties":{"":"ff"}})",
       R"({"fwnode":1,"properties":{"gain":42}})",
       R"({"fwnode":1,"properties":{"gain":"0"}})",
       R"({"device":1,"properties":{"gain":"xx"}})",
       R"({"device":1,"properties":{},"extra":0})"}) {
    auto Scene =
        create("of-O2.ko", std::string(R"(,"device_tree":[)") + Items + "]");
    ASSERT_FALSE(bool(Scene)) << Items;
    llvm::consumeError(Scene.takeError());
  }
  auto Conflict = create(
      "consumer.ko",
      R"(,"kernel_id":"provider","device_tree":[{"device":1,"properties":{}}])");
  ASSERT_FALSE(bool(Conflict));
  EXPECT_NE(llvm::toString(Conflict.takeError()).find("without kernel_id"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, ScheduleTimeoutChecksAndRestoresTheCaller) {
  checkScheduleTask();
}
TEST_P(LinuxI386Execution, ScheduleTimeoutChecksAndRestoresTheCaller) {
  checkScheduleTask();
}

void LinuxKernelExecution::checkScheduleTask() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string Start =
      R"(,"symbol":"guest_schedule","jiffies":1,"monotonic_ns":3,
    "heap":{"size":4096,"fill":165},"delays":[
      {"op":"schedule_timeout","timeout":5,"elapsed_ns":70,"ticks":2,"state":1}])";
  const std::string Task =
      R"(,"schedule_task":{"task":"0x60000000","state_offset":16)";
  for (auto Fixture : {"delay-O0.ko", "delay-O2.ko"}) {
    for (unsigned Width : {4u, 8u}) {
      if (Small && Width == 8)
        continue;
      auto Scene = create(Fixture, Start + Task + R"(,"state_size":)" +
                                       std::to_string(Width) +
                                       R"(},"arguments":["0x60000010",)" +
                                       std::to_string(Width) + ",1,5]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = Scene->Run->run();
      ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
      ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x3");
      EXPECT_EQ(O.getString("monotonic_ns"), "0x49");
      EXPECT_EQ(word(*Scene->Run, JiffiesBase), 3u);
      EXPECT_EQ(word(*Scene->Run, HeapBase + 16),
                Small || Width == 8 ? 0 : 0xa5a5a5a500000000ULL);
    }
  }
  for (bool ReadOnly : {false, true}) {
    auto Fields = ReadOnly ? R"(,"schedule_task":{"task":)" +
                                 std::to_string(JiffiesBase) +
                                 R"(,"state_offset":0},"arguments":[0,0,0,5])"
                           : Task + R"(},"arguments":["0x60000010",4,2,5])";
    auto Scene = create("delay-O2.ko", Start + Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    ASSERT_EQ(E->State, ExecutionRunState::Failed);
    EXPECT_NE(
        E->Diagnostic.find(ReadOnly ? "not writable"
                                    : "unexpected schedule_timeout task state"),
        std::string::npos)
        << E->Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("monotonic_ns"), "0x3");
    EXPECT_EQ(O.getObject("delays")->getString("consumed"), "0x0");
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 1u);
    if (!ReadOnly)
      EXPECT_EQ(uint32_t(word(*Scene->Run, HeapBase + 16)), 2u);
  }
  for (const auto &Fields : {Start, Start + Task + R"(,"state_size":2})",
                             Start + Task + R"(},"mutex_owner":"0x60000100")",
                             Start + Task + R"(,"wake_function":1})",
                             R"(,"symbol":"guest_schedule")" + Task + "}"}) {
    auto Invalid = create("delay-O2.ko", Fields);
    ASSERT_FALSE(bool(Invalid)) << Fields;
    llvm::consumeError(Invalid.takeError());
  }
}

TEST_P(LinuxKernelExecution, InterruptibleSleepReturnsMilliseconds) {
  checkInterruptibleSleep();
}
TEST_P(LinuxI386Execution, InterruptibleSleepReturnsMilliseconds) {
  checkInterruptibleSleep();
}

void LinuxKernelExecution::checkInterruptibleSleep() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  const std::string Fields = R"(,"symbol":"guest_interruptible_series",
    "jiffies":"0xffffffffffffffff","monotonic_ns":3,"tick_hz":250,
    "delays":[
      {"op":"msleep_interruptible","msecs":7,"elapsed_ns":4000000,"ticks":1,"remaining_ticks":2},
      {"op":"msleep_interruptible","msecs":7,"elapsed_ns":0,"ticks":0,"remaining_ticks":3},
      {"op":"msleep_interruptible","msecs":12,"elapsed_ns":16000000,"ticks":4,"remaining_ticks":0}])";
  for (auto File : {"delay-O0.ko", "delay-O2.ko"}) {
    auto Scene = create(File, Fields + (Small ? R"(,"msleep_extra_tick":true)"
                                              : R"(,"gki":"android15-6.6")"));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getObject("delays")->getString("consumed"), "0x3");
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 4u);
  }
  const std::string Call = R"(,"symbol":"guest_interruptible")";
  const std::string Start =
      R"(,"delays":[{"op":"msleep_interruptible","msecs":10,"elapsed_ns":4000000,)";
  auto Partial = Call + Start + R"("ticks":1,"remaining_ticks":2}])";
  auto Base = Partial + R"(,"tick_hz":300,"jiffies":7)";
  auto Valid =
      create("delay-O2.ko", Base + (Small ? "" : R"(,"gki":"android16-6.12")"));
  ASSERT_TRUE(bool(Valid)) << llvm::toString(Valid.takeError());
  auto Stop = llvm::cantFail(Valid->Run->run());
  ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
  EXPECT_EQ(report(*Valid).getAsObject()->getString("return_value"), "0x7");
  for (
      const auto &Bad :
      {Fields, Base + R"(,"msleep_extra_tick":true)",
       Base + R"(,"msleep_extra_tick":1)",
       Call + R"(,"msleep_extra_tick":false)", Partial + R"(,"tick_hz":300)",
       Partial + R"(,"jiffies":2)",
       Call + Start + R"("ticks":8}],"tick_hz":250,"jiffies":7)",
       Call + Start +
           R"("ticks":0,"remaining_ticks":4}],"jiffies":7,"tick_hz":250)",
       Call +
           R"(,"delays":[{"op":"msleep","msecs":0,"remaining_ticks":0,"elapsed_ns":0}])"}) {
    auto Invalid = create("delay-O0.ko", Bad);
    ASSERT_FALSE(bool(Invalid)) << Bad;
    llvm::consumeError(Invalid.takeError());
  }
  if (!Small) {
    auto Conflict =
        create("delay-O0.ko",
               Base + R"(,"gki":"android16-6.12","msleep_extra_tick":false)");
    ASSERT_FALSE(bool(Conflict));
    EXPECT_NE(llvm::toString(Conflict.takeError()).find("choose gki"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, TimeoutWrappersReturnRemainingGuestTicks) {
  checkTimeouts();
}
TEST_P(LinuxI386Execution, TimeoutWrappersReturnRemainingGuestTicks) {
  checkTimeouts();
}

void LinuxKernelExecution::checkTimeouts() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string Forever = I386 ? "0x7fffffff" : "0x7fffffffffffffff";
  const std::string TooLarge = I386 ? "0x80000000" : "0x8000000000000000";
  for (auto Fixture : {"delay-O0.ko", "delay-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(
        Fixture, R"(,"symbol":"guest_timeouts",
      "jiffies":"0xfffffffffffffffe","monotonic_ns":9,
      "delays":[
        {"op":"schedule_timeout_interruptible","timeout":5,"elapsed_ns":12000000,"ticks":3},
        {"op":"schedule_timeout_uninterruptible","timeout":2,"elapsed_ns":12000000,"ticks":3},
        {"op":"schedule_timeout_killable","timeout":0,"elapsed_ns":0,"ticks":0},
        {"op":"schedule_timeout_idle","timeout":")" +
                     Forever + R"(","elapsed_ns":2,"ticks":"0x100000002"}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getString("jiffies"), "0x100000006");
    ASSERT_TRUE(O.getObject("delays"));
    EXPECT_EQ(O.getObject("delays")->getString("consumed"), "0x4");
  }

  const std::string Fields = R"(,"symbol":"guest_timeout","monotonic_ns":7)";
  const std::string Start =
      R"(,"jiffies":19,"delays":[{"op":"schedule_timeout_interruptible","elapsed_ns":1,)";
  for (
      const std::string &Invalid :
      {Start + R"("timeout":")" + TooLarge + R"(","ticks":0}])",
       Start + R"("timeout":1,"ticks":")" + TooLarge + R"("}])",
       Start + R"("timeout":1,"state":1,"ticks":1}])",
       Start + R"("timeout":1}])",
       std::string(
           R"(,"delays":[{"op":"schedule_timeout_idle","timeout":3,"elapsed_ns":1}])")}) {
    auto Scene = create("delay-O0.ko", Fields + Invalid);
    ASSERT_FALSE(bool(Scene)) << Invalid;
    llvm::consumeError(Scene.takeError());
  }

  for (auto Args : {"[0,2]", "[1,1]"}) {
    auto Scene = create("delay-O2.ko",
                        Fields + Start +
                            R"("timeout":1,"ticks":1}],"arguments":)" + Args);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    EXPECT_EQ(E->State, ExecutionRunState::Failed);
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    ASSERT_TRUE(O.getObject("delays"));
    EXPECT_EQ(O.getObject("delays")->getString("consumed"), "0x0");
    EXPECT_EQ(O.getString("monotonic_ns"), "0x7");
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 19u);
  }
}

TEST_P(LinuxKernelExecution, DelaysAdvanceObservedClocksAndReadOnlyTicks) {
  checkDelays();
}
TEST_P(LinuxI386Execution, DelaysAdvanceObservedClocksAndReadOnlyTicks) {
  checkDelays();
}

void LinuxKernelExecution::checkDelays() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const auto Fields = R"(,"symbol":"guest_delays",
    "jiffies":"0xfffffffffffffffe","tick_hz":250,"monotonic_ns":11,
    "realtime_ns":22,"boottime_ns":33,"tai_ns":44,"raw_ns":55,
    "delays":[
      {"op":"msleep","msecs":10,"elapsed_ns":12000000,"ticks":3},
      {"op":"usleep_range","min_us":2000,"max_us":3000,"elapsed_ns":4000000,"ticks":1},
      {"op":"usleep_range_state","min_us":50,"max_us":60,"state":2,"elapsed_ns":50000,"ticks":0},
      {"op":"usleep_range_state","min_us":70,"max_us":90,"state":1026,"elapsed_ns":70000,"ticks":0},
      {"op":"__udelay","usecs":3,"elapsed_ns":3000,"ticks":0},
      {"op":"__ndelay","nsecs":7,"elapsed_ns":7,"ticks":0},
      {"op":"__const_udelay","xloops":4295,"elapsed_ns":1000,"ticks":0}
    ])";
  for (auto Fixture : {"delay-O0.ko", "delay-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene =
        create(Fixture, std::string(Fields) +
                            (I386 ? "" : R"(,"gki":"android16-6.12")"));
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
    EXPECT_EQ(word(*Scene->Run, JiffiesBase),
              (I386 ? UINT32_MAX : UINT64_MAX) - 1);
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getString("jiffies"), "0x2");
    EXPECT_EQ(O.getString("tick_hz"), "0xFA");
    EXPECT_EQ(O.getString("monotonic_ns"), "0xF60872");
    EXPECT_EQ(O.getString("realtime_ns"), "0xF6087D");
    EXPECT_EQ(O.getString("boottime_ns"), "0xF60888");
    EXPECT_EQ(O.getString("tai_ns"), "0xF60893");
    EXPECT_EQ(O.getString("raw_ns"), "0xF6089E");
    ASSERT_TRUE(O.getObject("delays"));
    EXPECT_EQ(O.getObject("delays")->getString("transactions"), "0x7");
    EXPECT_EQ(O.getObject("delays")->getString("consumed"), "0x7");
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 2u);
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(JiffiesBase, 8, Write)));
  }
}

TEST_P(LinuxI386Execution, DelayArgumentsUseWordsAndTicksKeepTheirHighHalf) {
  for (auto Fixture : {"delay-O0.ko", "delay-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_wait_ticks",
      "arguments":["0xffffffff"],"return_u64":true,
      "jiffies":"0xffffffff","monotonic_ns":"0xffffffff",
      "delays":[{"op":"__const_udelay","xloops":"0xffffffff",
                 "elapsed_ns":"0x100000004","ticks":"0x100000003"}])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x200000002");
    EXPECT_EQ(O.getString("jiffies"), "0x200000002");
    EXPECT_EQ(O.getString("monotonic_ns"), "0x200000003");
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 2u);
  }
  for (
      auto Record :
      {R"({"op":"usleep_range","min_us":1,"max_us":4294967296,"elapsed_ns":1000})",
       R"({"op":"__udelay","usecs":4294967296,"elapsed_ns":0})",
       R"({"op":"__ndelay","nsecs":4294967296,"elapsed_ns":0})",
       R"({"op":"__const_udelay","xloops":4294967296,"elapsed_ns":0})"}) {
    auto Scene =
        create("delay-O0.ko", std::string(R"(,"delays":[)") + Record + "]");
    ASSERT_FALSE(bool(Scene)) << Record;
    EXPECT_NE(llvm::toString(Scene.takeError()).find("exceeds guest word"),
              std::string::npos);
  }
}

TEST_P(LinuxI386Execution, SleepMinimumUsesGuestMaxJiffyOffset) {
  // At 2000 Hz this request exceeds the i386 MAX_JIFFY_OFFSET.
  const std::string Request =
      R"(,"symbol":"guest_sleep","arguments":[600000000],
    "tick_hz":2000,"jiffies":0,"delays":[{"op":"msleep",
    "msecs":600000000,"elapsed_ns":600000000000000,"ticks":)";
  auto Short = create("delay-O2.ko", Request + "1073741821}]");
  ASSERT_FALSE(bool(Short));
  EXPECT_NE(llvm::toString(Short.takeError()).find("below msleep timeout"),
            std::string::npos);
  auto Scene = create("delay-O2.ko", Request + "1073741822}]");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto E = llvm::cantFail(Scene->Run->run());
  ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
  EXPECT_EQ(report(*Scene).getAsObject()->getString("return_value"),
            "0x3FFFFFFE");
}

TEST_P(LinuxKernelExecution, SleepTimeoutFollowsTheSelectedGKI) {
  const std::string Request = R"(,"symbol":"guest_sleep","arguments":[10],
    "jiffies":9,"tick_hz":250,
    "delays":[{"op":"msleep","msecs":10,"elapsed_ns":12000000,"ticks":3}],
    "gki":")";
  for (auto Label : {"android12-5.10", "android13-5.10", "android13-5.15",
                     "android14-5.15", "android14-6.1", "android15-6.6"}) {
    auto Scene = create("delay-O0.ko", Request + Label + "\"");
    ASSERT_FALSE(bool(Scene)) << Label;
    EXPECT_NE(llvm::toString(Scene.takeError()).find("below msleep timeout"),
              std::string::npos);
  }
  for (auto Label : {"android16-6.12", "android17-6.18"}) {
    auto Scene = create("delay-O0.ko", Request + Label + "\"");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    ASSERT_EQ(E->Reason, Reason::Completed) << E->Diagnostic;
    EXPECT_EQ(report(*Scene).getAsObject()->getString("return_value"), "0xC");
  }
}

TEST_P(LinuxKernelExecution, DelayCursorPersistsAcrossNestedCalls) {
  auto Scene = create("delay-O2.ko", R"(,"jiffies":7,"gki":"android14-6.1",
    "tick_hz":100,"monotonic_ns":0,"symbol":"guest_sleep","arguments":[10],
    "delays":[
      {"op":"usleep_range_state","min_us":1,"max_us":2,"state":2,"elapsed_ns":1500,"ticks":0},
      {"op":"msleep","msecs":10,"elapsed_ns":20000000,"ticks":2}])",
                      R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
  GuestInvocationRequest Call;
  Call.Entry = symbol(R, "guest_range");
  Call.ABI = ABI;
  Call.Arguments = {{1, {}}, {2, {}}, {2, {}}};
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto E = R.run();
  ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
  ASSERT_TRUE(E->Invocation) << E->Diagnostic;
  EXPECT_EQ(E->Invocation->Value, 1500u);
  EXPECT_EQ(word(R, JiffiesBase), 7u);
  ASSERT_EQ(llvm::toString(R.resume()), "");
  auto Done = R.run();
  ASSERT_TRUE(bool(Done)) << llvm::toString(Done.takeError());
  ASSERT_EQ(Done->Reason, Reason::Completed) << Done->Diagnostic;
  EXPECT_EQ(word(R, JiffiesBase), 9u);
  auto Snapshot = report(*Scene);
  EXPECT_EQ(Snapshot.getAsObject()->getObject("delays")->getString("consumed"),
            "0x2");
}

TEST_P(LinuxKernelExecution, DelayMismatchDoesNotAdvanceOrConsume) {
  checkDelayMismatch();
}
TEST_P(LinuxI386Execution, DelayMismatchDoesNotAdvanceOrConsume) {
  checkDelayMismatch();
}

void LinuxKernelExecution::checkDelayMismatch() {
  const std::string Fields = R"(,"jiffies":7,"monotonic_ns":13,
    "delays":[{"op":"usleep_range_state","min_us":1,"max_us":2,"state":2,"elapsed_ns":1300,"ticks":1}])";
  for (auto Request : {R"(,"symbol":"guest_range","arguments":[0,2,2])",
                       R"(,"symbol":"guest_range","arguments":[1,3,2])",
                       R"(,"symbol":"guest_range","arguments":[1,2,1026])",
                       R"(,"symbol":"guest_sleep","arguments":[1])",
                       R"(,"symbol":"guest_interruptible")"}) {
    SCOPED_TRACE(Request);
    auto Scene = create("delay-O0.ko", Fields + Request);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = Scene->Run->run();
    ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
    EXPECT_EQ(E->State, ExecutionRunState::Failed);
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("monotonic_ns"), "0xD");
    EXPECT_EQ(O.getObject("delays")->getString("consumed"), "0x0");
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 7u);
  }
  auto Short = create("delay-O2.ko", R"(,"symbol":"guest_delays",
    "jiffies":"0xfffffffffffffffe","monotonic_ns":11,
    "delays":[{"op":"msleep","msecs":10,"elapsed_ns":12000000,"ticks":3}])");
  ASSERT_TRUE(bool(Short)) << llvm::toString(Short.takeError());
  auto E = Short->Run->run();
  ASSERT_TRUE(bool(E)) << llvm::toString(E.takeError());
  EXPECT_EQ(E->State, ExecutionRunState::Failed);
  EXPECT_NE(E->Diagnostic.find("exhausted"), std::string::npos)
      << E->Diagnostic;
  EXPECT_EQ(word(*Short->Run, JiffiesBase), 1u);
  EXPECT_EQ(report(*Short).getAsObject()->getString("monotonic_ns"),
            "0xB71B0B");
}

TEST_P(LinuxKernelExecution, DelaysValidateTheWholeSequenceBeforeExecution) {
  for (
      auto Item :
      {"", "null", "{}",
       R"({"op":"msleep_interruptible","msecs":1,"elapsed_ns":1000000})",
       R"({"op":"msleep","msecs":1,"elapsed_ns":999999})",
       R"({"op":"msleep","msecs":2147483648,"elapsed_ns":"0x7fffffffffffffff"})",
       R"({"op":"msleep","msecs":0,"elapsed_ns":1,"ticks":0})",
       R"({"op":"usleep_range","min_us":2,"max_us":1,"elapsed_ns":2000})",
       R"({"op":"usleep_range","min_us":1,"max_us":2,"elapsed_ns":999})",
       R"({"op":"usleep_range","min_us":1,"max_us":1,"state":2,"elapsed_ns":1000})",
       R"({"op":"usleep_range_state","min_us":0,"max_us":1,"state":1,"elapsed_ns":500})",
       R"({"op":"__const_udelay","usecs":1,"elapsed_ns":1000})",
       R"({"op":"__udelay","usecs":1})",
       R"({"op":"__ndelay","nsecs":1,"elapsed_ns":"0x7fffffffffffffff"},{"op":"__udelay","usecs":1,"elapsed_ns":1000})"}) {
    auto Scene = create("mutex-O2.ko",
                        std::string(R"(,"raw_ns":0,"delays":[)") + Item + "]");
    ASSERT_FALSE(bool(Scene)) << Item;
    llvm::consumeError(Scene.takeError());
  }
  auto Missing = create(
      "delay-O2.ko",
      R"(,"jiffies":1,"delays":[{"op":"msleep","msecs":10,"elapsed_ns":12000000}])");
  ASSERT_FALSE(bool(Missing));
  EXPECT_NE(llvm::toString(Missing.takeError()).find("ticks"),
            std::string::npos);
  auto Conflict = create(
      "consumer.ko",
      R"(,"kernel_id":"provider","delays":[{"op":"msleep","msecs":1,"elapsed_ns":1000000}])");
  ASSERT_FALSE(bool(Conflict));
  EXPECT_NE(llvm::toString(Conflict.takeError()).find("without kernel_id"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, CalendarUsesTime64AndSeparateRTCFields) {
  checkCalendar();
}
TEST_P(LinuxI386Execution, CalendarUsesTime64AndSeparateRTCFields) {
  checkCalendar();
}

void LinuxKernelExecution::checkCalendar() {
  for (auto Fixture : {"calendar-O0.ko", "calendar-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_calendar")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_NE(Calls, nullptr);
    EXPECT_EQ(Calls->getString("mktime64"), "0x2");
    EXPECT_EQ(Calls->getString("rtc_valid_tm"), "0x2");
    for (auto Name : {"time64_to_tm", "rtc_time64_to_tm", "rtc_tm_to_time64",
                      "rtc_month_days", "rtc_year_days"})
      EXPECT_EQ(Calls->getString(Name), "0x1") << Name;
  }
  for (auto [Call, Why] :
       {std::pair{R"(,"symbol":"guest_rtc_month_days","arguments":[12,2024])",
                  "invalid RTC month"},
        {R"(,"symbol":"guest_rtc_year_days","arguments":[1,13,2024])",
         "invalid RTC month"},
        {R"(,"symbol":"guest_rtc_valid_tm","arguments":[0])",
         "rtc_time is not readable"}}) {
    SCOPED_TRACE(Call);
    auto Scene = create("calendar-O2.ko", Call);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Why), std::string::npos) << E.Diagnostic;
    EXPECT_EQ(report(*Scene).getAsObject()->getString("helper_bytes"), "0x0");
  }
}

TEST_P(LinuxKernelExecution, FixedTimeUsesObservedClocksAndLP64Ticks) {
  checkFixedTime();
}
TEST_P(LinuxI386Execution, FixedTimeUsesWideClocksAndWordTicks) {
  checkFixedTime();
}

void LinuxKernelExecution::checkFixedTime() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string Time =
      R"(,"jiffies":"0xFFFFFFFFFFFFFFFE","tick_hz":300,"monotonic_ns":0,)"
      R"("realtime_ns":2000000037,"boottime_ns":42,"tai_ns":301,"raw_ns":3222222222)";
  for (auto Fixture : {"time-O0.ko", "time-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Time + R"(,"symbol":"guest_clocks")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(JiffiesBase, 1, Write)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(JiffiesBase, 1, Execute)));
    EXPECT_EQ(word(*Scene->Run, JiffiesBase),
              (I386 ? UINT32_MAX : UINT64_MAX) - 1);
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x0");
    EXPECT_EQ(O.getString("bound_symbols"), "0x2");
    EXPECT_EQ(O.getString("jiffies_address"), "0x30004000");
    EXPECT_EQ(O.getString("jiffies"), "0xFFFFFFFFFFFFFFFE");
    EXPECT_EQ(O.getString("tick_hz"), "0x12C");
    EXPECT_EQ(O.getString("monotonic_ns"), "0x0");
    EXPECT_EQ(O.getString("boottime_ns"), "0x2A");
    EXPECT_EQ(O.getObject("kernel_calls")->getString("ns_to_timespec64"),
              "0x3");
    EXPECT_EQ(O.getString("helper_bytes"), I386 ? "0x48" : "0x30");
    auto Wide = create(
        Fixture, R"(,"jiffies":7,"monotonic_ns":"0x7FFFFFFFFFFFFFFF",)"
                 R"("tai_ns":"0x123456789ABCDEF","symbol":"guest_wide_clock")");
    ASSERT_TRUE(bool(Wide)) << llvm::toString(Wide.takeError());
    E = llvm::cantFail(Wide->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    EXPECT_EQ(report(*Wide).getAsObject()->getString("return_value"), "0x0");
    auto Convert = create(
        Fixture, R"(,"jiffies":0,"tick_hz":300,"symbol":"guest_conversions")");
    ASSERT_TRUE(bool(Convert)) << llvm::toString(Convert.takeError());
    E = llvm::cantFail(Convert->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    EXPECT_EQ(report(*Convert).getAsObject()->getString("return_value"), "0x0");
  }
}

TEST_P(LinuxKernelExecution, RateLimitWindowsTrackSuppressedMessages) {
  checkRateLimit();
}
TEST_P(LinuxI386Execution, RateLimitWindowsTrackSuppressedMessages) {
  checkRateLimit();
}

void LinuxKernelExecution::checkRateLimit() {
  const std::string Fields =
      R"(,"jiffies":3,"heap":{"size":4096,"fill":0},"arguments":["0x60000000"],"ratelimit_layout":)";
  const std::string Legacy =
      R"({"lock_size":4,"counter":"printed","flags_first":false})";
  struct Case {
    std::string Layout;
    const char *Entry;
    bool Logs;
  };
  for (const auto &C :
       {Case{Legacy, "guest_rate_printed", true},
        Case{R"({"lock_size":4,"counter":"printed","flags_first":true})",
             "guest_rate_compact", false},
        Case{R"({"lock_size":64,"counter":"remaining","flags_first":true})",
             "guest_rate_remaining", true}}) {
    SCOPED_TRACE(C.Entry);
    for (auto File : {"time-O0.ko", "time-O2.ko"}) {
      auto Scene =
          create(File, Fields + C.Layout + R"(,"symbol":")" + C.Entry + "\"");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      ASSERT_TRUE(O.getObject("ratelimit_layout"));
      auto *Messages = O.getArray("printk");
      if (!C.Logs) {
        EXPECT_EQ(Messages, nullptr);
        continue;
      }
      ASSERT_TRUE(Messages);
      ASSERT_EQ(Messages->size(), 1u);
      const auto *R = Messages->front().getAsObject();
      ASSERT_TRUE(R);
      EXPECT_EQ(R->getInteger("level"), 4);
      EXPECT_EQ(R->getBoolean("newline"), true);
      EXPECT_EQ(R->getString("text"), "rate_sample: 1 callbacks suppressed");
    }
  }
  auto Fault = create("time-O2.ko",
                      Fields + Legacy + R"(,"symbol":"guest_rate_bad_name")");
  ASSERT_TRUE(bool(Fault)) << llvm::toString(Fault.takeError());
  auto Stop = llvm::cantFail(Fault->Run->run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  auto Bytes = llvm::cantFail(Fault->Run->readMemory(0x60000000, 20));
  EXPECT_EQ(read32le(Bytes.data() + 12), 2u);
  EXPECT_EQ(read32le(Bytes.data() + 16), 1u);
  EXPECT_FALSE(report(*Fault).getAsObject()->get("printk"));
  for (auto Layout :
       {R"({"lock_size":5,"counter":"printed","flags_first":true})",
        R"({"lock_size":4,"counter":"remaining","flags_first":false})",
        R"({"lock_size":4,"counter":"unknown","flags_first":false})"}) {
    auto Invalid = create("time-O2.ko", Fields + Layout);
    ASSERT_FALSE(bool(Invalid));
    llvm::consumeError(Invalid.takeError());
  }
  auto Missing = create("time-O2.ko", R"(,"ratelimit_layout":)" + Legacy);
  ASSERT_FALSE(bool(Missing));
  EXPECT_NE(llvm::toString(Missing.takeError()).find("jiffies"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, TimeRejectsMissingObservationsAndGuestWrites) {
  checkTimeErrors();
}
TEST_P(LinuxI386Execution, TimeRejectsMissingObservationsAndGuestWrites) {
  checkTimeErrors();
}

void LinuxKernelExecution::checkTimeErrors() {
  for (auto [Fields, Message] :
       {std::pair{R"(,"symbol":"guest_tick_write")", ""},
        std::pair{R"(,"symbol":"guest_conversions")", "tick_hz"},
        std::pair{R"(,"symbol":"guest_offset","arguments":[0])", "realtime_ns"},
        std::pair{R"(,"symbol":"guest_offset","arguments":[1])", "boottime_ns"},
        std::pair{R"(,"symbol":"guest_offset","arguments":[2])", "tai_ns"},
        std::pair{R"(,"symbol":"guest_offset","arguments":[3])", "selector"},
        std::pair{R"(,"symbol":"guest_bad_time","monotonic_ns":7)",
                  "writable"}}) {
    auto Scene = create("time-O2.ko", std::string(R"(,"jiffies":0)") + Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed) << Fields;
    if (*Message)
      EXPECT_NE(E.Diagnostic.find(Message), std::string::npos) << E.Diagnostic;
    EXPECT_FALSE(report(*Scene).getAsObject()->get("return_value"));
    EXPECT_EQ(word(*Scene->Run, JiffiesBase), 0u);
  }
  auto Missing = create("time-O2.ko", R"(,"tick_hz":300,"monotonic_ns":7)");
  ASSERT_FALSE(bool(Missing));
  EXPECT_NE(llvm::toString(Missing.takeError()).find("jiffies"),
            std::string::npos);
  auto Conflict =
      create("consumer.ko", R"(,"kernel_id":"provider","jiffies":7)");
  ASSERT_FALSE(bool(Conflict));
  EXPECT_NE(llvm::toString(Conflict.takeError()).find("without kernel_id"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, PrintkCopiesNestedGuestVAList) { checkVAFormat(); }
TEST_P(LinuxI386Execution, PrintkCopiesNestedGuestVAList) { checkVAFormat(); }

TEST_P(LinuxKernelExecution, PrintkUsesDeclaredPendingPointerIDs) {
  checkPendingPointers();
}
TEST_P(LinuxI386Execution, PrintkUsesDeclaredPendingPointerIDs) {
  checkPendingPointers();
}

void LinuxKernelExecution::checkPendingPointers() {
  const bool Small = GetParam().ISA == GuestArchitecture::X86;
  for (auto File : {"modrequest-O0.ko", "modrequest-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode : {0u, 1u, 2u}) {
      SCOPED_TRACE(Mode);
      auto Fields = R"(,"symbol":"guest_pointer_ids","arguments":[)" +
                    std::to_string(Mode) + "]";
      if (Mode != 2)
        Fields += R"(,"driver_policy":{"pointer_ids":"pending"})";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto E = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      if (Mode) {
        EXPECT_EQ(E.State, ExecutionRunState::Failed) << E.Diagnostic;
        EXPECT_NE(E.Diagnostic.find("format conversion"), std::string::npos);
        EXPECT_FALSE(O.get("printk"));
        continue;
      }
      ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
      auto *Rows = O.getArray("printk");
      ASSERT_TRUE(Rows && Rows->size() == 1);
      EXPECT_EQ(Rows->front().getAsObject()->getString("text"),
                Small ? "device=(ptrval) empty=00000000 error=ffffffed"
                      : "device=(____ptrval____) empty=0000000000000000 "
                        "error=ffffffffffffffed");
      EXPECT_EQ(O.getObject("driver_policy")->getString("pointer_ids"),
                "pending");
    }
  }
  auto Bad = create("modrequest-O2.ko",
                    R"(,"driver_policy":{"pointer_ids":"available"})");
  EXPECT_FALSE(bool(Bad));
  llvm::consumeError(Bad.takeError());
}

void LinuxKernelExecution::checkVAFormat() {
  for (auto File : {"modrequest-O0.ko", "modrequest-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode <= 7; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Scene = create(File, R"(,"symbol":"guest_va_format","arguments":[)" +
                                    std::to_string(Mode) + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Event = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      if (Mode >= 2) {
        const char *Why = Mode == 5                ? "nesting limit"
                          : Mode == 7              ? "argument limit"
                          : Mode == 3 || Mode == 6 ? "va_list"
                                                   : "va_format";
        EXPECT_EQ(Event.State, ExecutionRunState::Failed);
        EXPECT_NE(Event.Diagnostic.find(Why), std::string::npos)
            << Event.Diagnostic;
        EXPECT_FALSE(O.get("printk"));
        continue;
      }
      ASSERT_EQ(Event.Reason, Reason::Completed) << Event.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      const auto *Log = O.getArray("printk");
      ASSERT_TRUE(Log && Log->size() == 1);
      const std::string Block =
          Mode ? "ready" : "7 slot   00ab -4294967297 85001 stack 123 %";
      const auto &Entry = *Log->front().getAsObject();
      EXPECT_EQ(Entry.getString("text"), "[" + Block + "] -9 [" + Block + "]");
      EXPECT_EQ(Entry.getInteger("level"), 5);
      EXPECT_EQ(Entry.getBoolean("newline"), true);
    }
  }
}

TEST_P(LinuxKernelExecution, PrintkErrorPointersHaveGuestNamesAndRange) {
  const std::string Expected = "-EBUSY   -EINVAL -EEX -EPROBE_DEFER -EPERM "
                               "-ERECALLCONFLICT -41 -520 -4095";
  for (auto *Fixture : {"O0.ko", "O2.ko"}) {
    auto Scene = create(Fixture, R"(,"symbol":"guest_error_log")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"),
              "0x" + llvm::utohexstr(Expected.size()));
    const auto *Log = O.getArray("printk");
    ASSERT_TRUE(Log && Log->size() == 1 && Log->front().getAsObject());
    const auto &Row = *Log->front().getAsObject();
    EXPECT_EQ(Row.getString("text"), Expected);
    EXPECT_EQ(Row.getInteger("level"), 3);
  }
  for (auto Fields :
       {R"(,"symbol":"guest_bad_error","arguments":[0])",
        R"(,"symbol":"guest_bad_error","arguments":["0xfffffffffffff000"])",
        R"(,"symbol":"guest_bad_error","arguments":["0xfffffff0"])"}) {
    auto Scene = create("O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find("requires an error pointer"), std::string::npos)
        << E.Diagnostic;
    EXPECT_FALSE(report(*Scene).getAsObject()->get("printk"));
  }
}

TEST_P(LinuxKernelExecution, PrintkRetainsTextLevelAndStackArguments) {
  const std::string Expected = "ok 0x29 0007 -3 -10000000001 Z 9 abc %";
  for (auto *Fixture : {"O0.ko", "O2.ko"}) {
    auto Scene = create(Fixture, R"(,"symbol":"guest_log")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"),
              "0x" + llvm::utohexstr(Expected.size()));
    const auto *Log = O.getArray("printk");
    ASSERT_TRUE(Log && Log->size() == 1 && Log->front().getAsObject());
    const auto &Row = *Log->front().getAsObject();
    EXPECT_EQ(Row.getString("text"), Expected);
    EXPECT_EQ(Row.getInteger("level"), 6);
    EXPECT_EQ(Row.getBoolean("newline"), true);
  }
}

TEST_P(LinuxKernelExecution,
       UnsupportedImportsLimitsAndInvalidInputsFailExplicitly) {
  for (auto [Fields, Message] :
       {std::pair{
            R"(,"symbol":"guest_double_free","heap":{"size":4096,"fill":0})",
            "live kernel allocation"},
        std::pair{R"(,"symbol":"guest_heap")", "explicit heap"},
        std::pair{R"(,"symbol":"guest_bad_format")", "format conversion"},
        std::pair{R"(,"symbol":"guest_bad_extension")", "format conversion"},
        std::pair{R"(,"symbol":"guest_missing")", "unavailable_provider"},
        std::pair{R"(,"symbol":"init_module")", "monotonic_ns"}}) {
    auto Scene = create("O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto E = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(E.State, ExecutionRunState::Failed);
    EXPECT_NE(E.Diagnostic.find(Message), std::string::npos) << E.Diagnostic;
    EXPECT_FALSE(report(*Scene).getAsObject()->get("return_value"));
  }
  auto Loop = create("O2.ko", R"(,"symbol":"guest_loop")",
                     R"({"limits":{"instructions":32}})");
  ASSERT_TRUE(bool(Loop)) << llvm::toString(Loop.takeError());
  auto E = llvm::cantFail(Loop->Run->run());
  EXPECT_EQ(E.Reason, Reason::InstructionLimit) << E.Diagnostic;
  EXPECT_EQ(llvm::cantFail(Loop->Run->inspect()).Instructions, 32u);
  for (const char *Extra :
       {R"(,"heap":{"size":4096})", R"(,"heap":{"size":6144,"fill":0})",
        R"(,"heap":{"size":4096,"fill":256})", R"(,"heap":true)",
        R"(,"symbol":"guest_state")", R"(,"symbol":"absent")",
        R"(,"symbol":"guest_add","cleanup":true)", R"(,"entry":1234)",
        R"(,"memory_limit":4096)", R"(,"extra":false)", R"(,"arguments":[1])",
        R"(,"monotonic_ns":"0xffffffffffffffff")", R"(,"tick_hz":11)",
        R"(,"tick_hz":12288)", R"(,"jiffies":-1)",
        R"(,"raw_ns":"0x8000000000000000")"}) {
    auto Bad = create("O0.ko", Extra);
    ASSERT_FALSE(bool(Bad)) << Extra;
    llvm::consumeError(Bad.takeError());
  }
}

INSTANTIATE_TEST_SUITE_P(Backends, LinuxKernelExecution,
                         testing::ValuesIn(Profiles),
                         [](const auto &Info) { return Info.param.Name; });

INSTANTIATE_TEST_SUITE_P(Backends, LinuxI386Execution,
                         testing::Values(Profile{"UnicornI386",
                                                 ExecutionBackendKind::Unicorn,
                                                 GuestArchitecture::X86}),
                         [](const auto &Info) { return Info.param.Name; });

TEST_P(LinuxI386Execution, RegparmAndStackWordsAtBothOptimizationLevels) {
  for (auto Fixture : {"linked-O0.elf", "linked-O2.elf"}) {
    SCOPED_TRACE(Fixture);
    auto Scene =
        create(Fixture,
               R"(,"symbol":"mix_words","arguments":["0xFFFFFFFE",2,3,4,5,6])",
               R"({"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*Scene);
    EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0xB4");
  }
}

TEST_P(LinuxI386Execution, ExplicitPairSpillsAsAUnitAndReturnsInEdxEax) {
  for (auto Fixture : {"linked-O0.elf", "linked-O2.elf"}) {
    SCOPED_TRACE(Fixture);
    for (bool Wide : {false, true}) {
      auto Scene = create(
          Fixture,
          std::string(
              R"(,"symbol":"spill_pair","arguments":[305419896,4294967295,{"u64":"0x8000000000000005"},2])") +
              (Wide ? R"(,"return_u64":true)" : ""),
          R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      auto Snapshot = report(*Scene);
      EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"),
                Wide ? "0x9234567900000002" : "0x2");
    }
  }
}

TEST_P(LinuxI386Execution, PrivateCallBufferAndOriginalEntry) {
  auto Scene =
      create("linked-O2.elf", R"(,"symbol":"accumulate","arguments":[3,16])",
             R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &Run = *Scene->Run;
  auto Load = llvm::cantFail(Run.run());
  ASSERT_EQ(Load.Stage, "loaded") << Load.Diagnostic;
  auto Storage = symbol(Run, "storage");
  auto Read = [&] {
    auto Bytes = llvm::cantFail(Run.readMemory(Storage, 4));
    return llvm::support::endian::read32le(Bytes.data());
  };
  EXPECT_EQ(Read(), 17u);
  GuestInvocationRequest Call;
  Call.Entry = symbol(Run, "increment_word");
  Call.ABI = ABI;
  Call.Buffers = {{4, {0xfe, 0xff, 0xff, 0xff}, true}};
  Call.Arguments = {{0, 0}, {44, {}}};
  llvm::cantFail(Run.invoke(Call));
  auto Result = llvm::cantFail(Run.run());
  ASSERT_TRUE(Result.Invocation) << Result.Diagnostic;
  EXPECT_EQ(Result.Invocation->Value, 42u);
  ASSERT_EQ(Result.Invocation->Buffers.size(), 1u);
  EXPECT_EQ(Result.Invocation->Buffers.front().Bytes,
            (std::vector<uint8_t>{42, 0, 0, 0}));
  EXPECT_EQ(Read(), 17u);
  ASSERT_EQ(llvm::toString(Run.resume()), "");
  auto End = llvm::cantFail(Run.run());
  ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
  EXPECT_EQ(Read(), 42u);
}

TEST_P(LinuxI386Execution, FSImportsPersistAcrossNestedCalls) {
  for (unsigned Offset : {0u, 64u, 4092u}) {
    SCOPED_TRACE(Offset);
    std::string Fields =
        R"(,"symbol":"add_ticks","arguments":[1],"per_cpu":{"size":4096,"bytes_hex":"ffffffff"},"import_data":{"kernel_ticks":{"size":4,"per_cpu_offset":)" +
        std::to_string(Offset) + "}}";
    auto Scene = create("percpu.ko", Fields, R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    auto Loaded = llvm::cantFail(Run.run());
    ASSERT_EQ(Loaded.Stage, "loaded") << Loaded.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("per_cpu_source"), "declared");
    uint64_t Base = 0;
    ASSERT_FALSE(
        O.getString("per_cpu_base").value_or("").getAsInteger(0, Base));
    ASSERT_LE(Base, UINT32_MAX - 4095u);
    ASSERT_TRUE(O.getObject("declared_imports"));
    auto *Slot = O.getObject("declared_imports")->getObject("kernel_ticks");
    ASSERT_TRUE(Slot);
    EXPECT_EQ(Slot->getString("address"),
              "0x" + llvm::utohexstr(Base + Offset));
    EXPECT_EQ(Slot->getString("size"), "0x4");
    GuestInvocationRequest Call;
    Call.Entry = symbol(Run, "add_ticks");
    Call.ABI = ABI;
    Call.Arguments = {{Offset ? 41u : 42u, {}}};
    ASSERT_EQ(llvm::toString(Run.invoke(Call)), "");
    auto Nested = llvm::cantFail(Run.run());
    ASSERT_TRUE(Nested.Invocation) << Nested.Diagnostic;
    EXPECT_EQ(Nested.Invocation->Value, 41u);
    EXPECT_EQ(word(Run, Base + Offset), 41u);
    ASSERT_EQ(llvm::toString(Run.resume()), "");
    auto End = llvm::cantFail(Run.run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    EXPECT_EQ(word(Run, Base + Offset), 42u);
    if (Offset)
      EXPECT_EQ(word(Run, Base), UINT32_MAX);
  }
  auto Bad = create(
      "percpu.ko",
      R"(,"per_cpu":{"size":4096},"import_data":{"kernel_ticks":{"size":4,"per_cpu_offset":4093}})");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("exceeds CPU block"),
            std::string::npos);
}

TEST_P(LinuxI386Execution, RejectsWideValuesAndWrongCPU) {
  for (auto Fields :
       {R"(,"entry":"0x1c1000000")",
        R"(,"symbol":"int_sqrt","arguments":["0x100000000"])",
        R"(,"symbol":"mix_words","arguments":[1,2,3,"0x100000000"])",
        R"(,"symbol":"spill_pair","arguments":[{"u64":-1}])",
        R"(,"symbol":"spill_pair","arguments":[{"u64":1,"value":2}])",
        R"(,"symbol":"spill_pair","arguments":[{}])",
        R"(,"symbol":"spill_pair","entry_abi":false)",
        R"(,"symbol":"spill_pair","entry_abi":"aapcs64")",
        R"(,"entry_abi":"linux_kernel_i386_cdecl")",
        R"(,"symbol":"init_module","entry_abi":"linux_kernel_i386_cdecl")",
        R"(,"symbol":"spill_pair","return_u64":"yes")",
        R"(,"symbol":"init_module","return_u64":true)", R"(,"return_u64":true)",
        R"(,"current_task":{"size":4096})", R"(,"per_cpu":{"size":4096})",
        R"(,"shadow_call_stack":true)"}) {
    auto Bad = create("linked-O0.elf", Fields);
    ASSERT_FALSE(bool(Bad)) << Fields;
    llvm::consumeError(Bad.takeError());
  }
  for (auto CPU :
       {R"({"architecture":"aarch64"})", R"({"contract":"checked-x64-v1"})",
        R"({"architecture":"x86","backend":"kvm"})"}) {
    auto Options = executionCreationFromJSON(
        (llvm::Twine(
             R"({"environment":{"kind":"linux-kernel","module_id":"kernel","cpu":)") +
         CPU + "}}")
            .str());
    ASSERT_TRUE(bool(Options)) << llvm::toString(Options.takeError());
    auto Bad = createLinuxKernelExecution(std::move(*Options),
                                          catalogue("linked-O0.elf"));
    ASSERT_FALSE(bool(Bad)) << CPU;
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxI386Execution, RefusedInvocationKeepsThePausedGuestUsable) {
  auto Scene = create("linked-O2.elf", "", R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &Run = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(Run.run()).Stage, "loaded");
  GuestInvocationRequest Call;
  Call.Entry = symbol(Run, "int_sqrt");
  Call.Arguments = {{UINT32_MAX, {}}};
  Call.ABI = IntegerCallingConvention::SysVAMD64;
  auto WrongABI = Run.invoke(Call);
  ASSERT_TRUE(bool(WrongABI));
  llvm::consumeError(std::move(WrongABI));
  Call.ABI = ABI;
  Call.Arguments[0].Value++;
  auto Wide = Run.invoke(Call);
  ASSERT_TRUE(bool(Wide));
  llvm::consumeError(std::move(Wide));
  Call.Arguments[0].Value--;
  llvm::cantFail(Run.invoke(Call));
  auto Result = llvm::cantFail(Run.run());
  ASSERT_TRUE(Result.Invocation) << Result.Diagnostic;
  EXPECT_EQ(Result.Invocation->Value, 65535u);
}

TEST_P(LinuxI386Execution, DirectMapImportsKeepPhysicalNumbersUnmapped) {
  for (auto [File, Base] : {std::pair{"page-3g.ko", 0xc0000000u},
                            std::pair{"page-1g.ko", 0x40000000u}}) {
    SCOPED_TRACE(File);
    const auto Fields =
        R"(,"import_data":{"empty_zero_page":{"size":4096,"bytes_hex":"2a","i386_page_offset":)" +
        std::to_string(Base) + "}}";
    auto Scene = create(File, Fields + R"(,"symbol":"page_address")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto Done = llvm::cantFail(R.run());
    ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    auto *Imports = O.getObject("declared_imports");
    ASSERT_TRUE(Imports);
    auto *Page = Imports->getObject("empty_zero_page");
    ASSERT_TRUE(Page);
    EXPECT_EQ(Page->getString("i386_page_offset"),
              "0x" + llvm::utohexstr(Base));
    uint64_t VA = 0, PA = 0;
    ASSERT_FALSE(Page->getString("address").value_or("").getAsInteger(0, VA));
    ASSERT_FALSE(
        Page->getString("physical_address").value_or("").getAsInteger(0, PA));
    EXPECT_EQ(VA, Base + PA);
    EXPECT_EQ(PA % 4096, 0u);
    EXPECT_EQ(O.getString("return_value"), Page->getString("physical_address"));
    EXPECT_EQ(word(R, VA), 42u);
    for (auto Address : {PA, VA - 1, VA + 4096}) {
      auto Unmapped = R.readMemory(Address, 1);
      ASSERT_FALSE(bool(Unmapped));
      llvm::consumeError(Unmapped.takeError());
    }
    auto Byte = create(File, Fields + R"(,"symbol":"page_byte")");
    ASSERT_TRUE(bool(Byte)) << llvm::toString(Byte.takeError());
    Done = llvm::cantFail(Byte->Run->run());
    ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
    auto Read = report(*Byte);
    EXPECT_EQ(Read.getAsObject()->getString("return_value"), "0x2A");
  }
}

TEST_P(LinuxI386Execution,
       DirectMapImportsRejectLoadsDataPointersAndWrongBases) {
  auto Reject = [&](const char *File, llvm::StringRef Objects,
                    llvm::StringRef Why) {
    auto Bad = create(File, R"(,"symbol":"page_address","import_data":)" +
                                Objects.str());
    ASSERT_FALSE(bool(Bad)) << File;
    auto Message = llvm::toString(Bad.takeError());
    EXPECT_NE(Message.find(Why.str()), std::string::npos) << Message;
  };
  for (auto File : {"page-load.ko", "page-pointer.ko", "page-1g.ko"})
    Reject(
        File,
        R"({"empty_zero_page":{"size":4096,"i386_page_offset":"0xc0000000"}})",
        "exceeds object");
  Reject("page-3g.ko", R"({"empty_zero_page":{"size":4096}})",
         "exceeds object");
  Reject("page-3g.ko",
         R"({"empty_zero_page":{"size":4096,"i386_page_offset":"0xc0001000"}})",
         "unsupported i386_page_offset");
  Reject("page-3g.ko",
         R"({"empty_zero_page":{"size":4096,"i386_page_offset":"0xc0000000"},
                            "other":{"size":4096,"i386_page_offset":"0x80000000"}})",
         "inconsistent i386_page_offset");
}

TEST_P(LinuxI386Execution, StackEntriesKeepRegisterBasedHelpers) {
  for (auto File : {"services-O0.ko", "services-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(
        File, R"(,"symbol":"stack_sum","entry_abi":"linux_kernel_i386_cdecl",
        "arguments":[1,2,{"u64":"0x1234567887654321"},4],"return_u64":true)",
        R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    ASSERT_EQ(llvm::cantFail(Run.run()).Stage, "loaded");
    GuestInvocationRequest Call;
    Call.Entry = symbol(Run, "stack_variadic");
    Call.ABI = IntegerCallingConvention::LinuxKernelI386CDecl;
    Call.Buffers = {{4, {'a', 'b', 'c', 0}, false}, {4, {}, true}};
    Call.Arguments = {{0, 0},           {27, {}}, {0xFFFFFFF0, {}},
                      {0x12345678, {}}, {0, 1},   {12, {}}};
    Call.ReturnU64 = true;
    ASSERT_EQ(llvm::toString(Run.invoke(Call)), "");
    auto Event = llvm::cantFail(Run.run());
    ASSERT_TRUE(Event.Invocation) << Event.Diagnostic;
    EXPECT_EQ(Event.Invocation->Value, 0x123456790000001AULL);
    ASSERT_EQ(Event.Invocation->Buffers.size(), 2u);
    EXPECT_EQ(Event.Invocation->Buffers[1].Bytes,
              (std::vector<uint8_t>{42, 0, 0, 0}));
    ASSERT_EQ(llvm::toString(Run.resume()), "");
    auto Done = llvm::cantFail(Run.run());
    ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("entry_abi"), "linux_kernel_i386_cdecl");
    EXPECT_EQ(O.getString("return_value"), "0x123456798765432C");
    ASSERT_TRUE(O.getObject("kernel_calls"));
    EXPECT_EQ(O.getObject("kernel_calls")->getString("strlen"), "0x2");
  }
}

TEST_P(LinuxI386Execution, ModuleGatesAndLifecycleUseGuestWords) {
  for (auto Fixture : {"services-O0.ko", "services-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"init_module","cleanup":true)",
                        R"({"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    auto End = llvm::cantFail(Run.run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Phase = llvm::cantFail(Run.readMemory(symbol(Run, "phase"), 4));
    EXPECT_EQ(read32le(Phase.data()), 42u);
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getInteger("init_status"), 0);
    EXPECT_TRUE(O.getBoolean("cleanup_returned").value_or(false));
    const auto *Calls = O.getObject("kernel_calls");
    ASSERT_NE(Calls, nullptr);
    EXPECT_EQ(Calls->getString("__fentry__"), "0x4");
    for (auto Name :
         {"__x86_indirect_thunk_eax", "memmove", "strcmp", "strlen"})
      EXPECT_EQ(Calls->getString(Name), "0x1") << Name;
    EXPECT_FALSE(Calls->get("printk"));
    auto Compare = create(Fixture, R"(,"symbol":"compare")");
    ASSERT_TRUE(bool(Compare)) << llvm::toString(Compare.takeError());
    EXPECT_EQ(llvm::cantFail(Compare->Run->run()).Reason, Reason::Completed);
    auto Result = report(*Compare);
    EXPECT_EQ(Result.getAsObject()->getString("return_value"), "0xFFFFFFFF");
    auto Printed = create(Fixture, R"(,"symbol":"variadic")");
    ASSERT_TRUE(bool(Printed)) << llvm::toString(Printed.takeError());
    auto Done = llvm::cantFail(Printed->Run->run());
    ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
    auto PrintedResult = report(*Printed);
    EXPECT_EQ(PrintedResult.getAsObject()->getString("return_value"), "0x2");
    const auto *Log = PrintedResult.getAsObject()->getArray("printk");
    ASSERT_TRUE(Log);
    ASSERT_EQ(Log->size(), 1u);
    EXPECT_EQ(Log->front().getAsObject()->getString("text"), "42");
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationSeparatesAddressNotifiers) {
  checkAddressNotifiers();
}

TEST_P(LinuxI386Execution, DriverRegistrationSeparatesAddressNotifiers) {
  checkAddressNotifiers();
}

void LinuxKernelExecution::checkAddressNotifiers() {
  for (auto *File : {"modrequest-O0.ko", "modrequest-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode != 9; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields =
          R"(,"symbol":"guest_address_notifiers","arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (Mode != 7)
        Fields += R"(,"driver_policy":{"network_devices":"none"})";
      Fields += R"(,"driver_registrations":[)";
      if (Mode != 7)
        Fields +=
            R"({"netdevice_notifier":"net_observer","callback":"network_event","errno":0},)";
      Fields +=
          R"({"inetaddr_notifier":"ipv4_observer","callback":"network_event","errno":)";
      Fields += Mode == 1 ? "19}," : "0},";
      Fields +=
          Mode == 6 ? R"({"inetaddr_notifier":)" : R"({"inet6addr_notifier":)";
      Fields += Mode == 8 ? R"("ipv4_observer")" : R"("ipv6_observer")";
      Fields += R"(,"callback":"network_event","errno":)";
      Fields += Mode == 2 ? "16}]" : "0}]";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Done = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *Drivers = O.getObject("driver_registrations");
      ASSERT_TRUE(Drivers);
      if (Mode >= 3 && Mode != 7) {
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        const auto *Why = Mode == 4   ? "callback mismatch"
                          : Mode == 6 ? "active notifier"
                          : Mode == 8 ? "overlapping active"
                                      : "empty chain";
        EXPECT_NE(Done.Diagnostic.find(Why), std::string::npos)
            << Done.Diagnostic;
        EXPECT_EQ(Drivers->getString("active"), Mode == 3   ? "0x1"
                                                : Mode == 5 ? "0x3"
                                                            : "0x2");
        continue;
      }
      ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 1   ? "0x13"
                                             : Mode == 2 ? "0x10"
                                                         : "0x2A");
      EXPECT_EQ(Drivers->getString("active"), "0x0");
      EXPECT_EQ(Drivers->getString("consumed"),
                Mode == 1 || Mode == 7 ? "0x2" : "0x3");
      const auto *Rows = Drivers->getArray("records");
      ASSERT_TRUE(Rows && Rows->size() == (Mode == 7 ? 2u : 3u));
      const unsigned Good = Mode == 1 ? 1u : Mode == 2 || Mode == 7 ? 2u : 3u;
      for (unsigned I = 0; I < Rows->size(); ++I) {
        auto *R = (*Rows)[I].getAsObject();
        ASSERT_TRUE(R);
        EXPECT_EQ(R->getString("status"), I < Good    ? "released"
                                          : I == Good ? "failed"
                                                      : "pending");
        if (I < Good)
          EXPECT_EQ(R->getInteger("release_order"), Good - I);
        EXPECT_EQ(R->getString("callback_address"),
                  "0x" + llvm::utohexstr(symbol(*Scene->Run, "network_event")));
      }
    }
  }
}

TEST_P(LinuxI386Execution, NetworkNotifierReadsThreeI386Words) {
  for (auto Fixture : {"modrequest-O0.ko", "modrequest-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode != 5; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields =
          std::string(R"(,"symbol":"guest_netdev_notifier","arguments":[)") +
          std::to_string(Mode) +
          R"(],"driver_policy":{"network_devices":"none"},)" +
          R"("driver_registrations":[{"netdevice_notifier":"net_observer",)" +
          R"("callback":"network_event","errno":)" +
          std::to_string(Mode == 1 ? 16 : 0) + "}]";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      const auto *D = O.getObject("driver_registrations");
      ASSERT_NE(D, nullptr);
      if (Mode >= 2) {
        EXPECT_EQ(End.State, ExecutionRunState::Failed);
        EXPECT_NE(End.Diagnostic.find(Mode == 3 ? "callback mismatch"
                                                : "empty chain"),
                  std::string::npos)
            << End.Diagnostic;
        EXPECT_EQ(D->getString("consumed"), Mode == 4 ? "0x1" : "0x0");
        EXPECT_EQ(D->getString("active"), Mode == 4 ? "0x1" : "0x0");
        continue;
      }
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 1 ? "0x10" : "0x2A");
      EXPECT_EQ(D->getString("consumed"), "0x1");
      EXPECT_EQ(D->getString("active"), "0x0");
      const auto *Records = D->getArray("records");
      ASSERT_TRUE(Records && Records->size() == 1);
      const auto *R = Records->front().getAsObject();
      ASSERT_TRUE(R);
      EXPECT_EQ(R->getString("status"), Mode == 1 ? "failed" : "released");
      EXPECT_EQ(R->getString("callback_address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "network_event")));
    }
  }
  auto Other = create(
      "modrequest-O2.ko",
      R"(,"symbol":"guest_netdev_notifier","driver_policy":{"pci_devices":"none"},"driver_registrations":[{"netdevice_notifier":"net_observer","callback":"network_event","errno":0}])");
  ASSERT_FALSE(bool(Other));
  llvm::consumeError(Other.takeError());
}

void LinuxKernelExecution::checkBluetoothLog() {
  for (auto Fixture : {"modrequest-O0.ko", "modrequest-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, R"(,"symbol":"guest_bluetooth_log")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    auto *Records = O.getArray("printk");
    ASSERT_TRUE(Records);
    ASSERT_EQ(Records->size(), 3u);
    const char *Texts[] = {"Bluetooth: ready 7",
                           "Bluetooth: timeout 4294967297",
                           "Bluetooth: registration failed -19"};
    const int Levels[] = {6, 4, 3};
    for (unsigned I = 0; I < 3; ++I) {
      auto *R = (*Records)[I].getAsObject();
      ASSERT_TRUE(R);
      EXPECT_EQ(R->getString("text"), Texts[I]);
      EXPECT_EQ(R->getInteger("level"), Levels[I]);
      EXPECT_EQ(R->getBoolean("newline"), I != 1);
      EXPECT_EQ(R->getBoolean("continuation"), false);
    }
  }
}

TEST_P(LinuxKernelExecution, BluetoothLogUsesFixedPriorityAndPrefix) {
  checkBluetoothLog();
}

void LinuxKernelExecution::checkReadOnlyBus() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    for (auto Error : {0, 19}) {
      auto Scene = create(
          Fixture,
          std::string(
              R"(,"symbol":"guest_bus_type","driver_registrations":[{"bus_type":"serial_bus","errno":)") +
              std::to_string(Error) + "}]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Error ? "0x13" : "0x2A");
      auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D && D->getArray("records") &&
                  D->getArray("records")->size() == 1);
      EXPECT_EQ(D->getString("active"), "0x0");
      EXPECT_EQ(D->getString("consumed"), "0x1");
      ASSERT_TRUE(O.getObject("kernel_calls"));
      EXPECT_EQ(O.getObject("kernel_calls")->get("bus_unregister") != nullptr,
                !Error);
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationUsesReadOnlyBus) {
  checkReadOnlyBus();
}

TEST_P(LinuxI386Execution, DriverRegistrationUsesReadOnlyBus) {
  checkReadOnlyBus();
}

void LinuxKernelExecution::checkDriverFieldWidth() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  for (bool SPI : {true, false}) {
    for (unsigned Offset :
         {I386 ? (SPI ? 2u : 6u) : 12u, (I386 ? 4u : 8u) * (SPI ? 8 : 4)}) {
      SCOPED_TRACE(Offset);
      std::string Fields =
          R"(,"symbol":"init_module","driver_registrations":[)";
      Fields +=
          SPI ? R"({"bus":"spi","driver":"spi","errno":0,"driver_offset":)"
              : R"({"bus":"sdio","driver":"legacy_driver","errno":0,"owner_offset":)";
      auto Bad =
          create("drivers-O2.ko", Fields + std::to_string(Offset) + "}]");
      ASSERT_FALSE(bool(Bad));
      auto Reason = llvm::toString(Bad.takeError());
      EXPECT_NE(Reason.find(SPI ? "driver_offset" : "owner_offset"),
                std::string::npos)
          << Reason;
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksFieldWidth) {
  checkDriverFieldWidth();
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksFieldWidth) {
  checkDriverFieldWidth();
}

void LinuxKernelExecution::checkFirmwarePolicy() {
  for (auto Firmware : {false, true}) {
    auto Scene = create(
        "drivers-O2.ko",
        Firmware
            ? R"(,"symbol":"guest_firmware_policy","driver_policy":{"usb_disabled":false,"firmware_drivers_only":true})"
            : R"(,"symbol":"guest_firmware_policy","driver_policy":{"usb_disabled":true,"firmware_drivers_only":false})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), Firmware ? "0x6" : "0x1");
    ASSERT_TRUE(O.getObject("driver_policy"));
    EXPECT_EQ(O.getObject("driver_policy")->getBoolean("firmware_drivers_only"),
              Firmware);
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyControlsFirmwareAndUSB) {
  checkFirmwarePolicy();
}

TEST_P(LinuxI386Execution, DriverPolicyControlsFirmwareAndUSB) {
  checkFirmwarePolicy();
}

void LinuxKernelExecution::checkIdleTimers() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const unsigned W = I386 ? 4 : 8;
  auto Timer = [](unsigned Offset, unsigned Size) {
    return std::string(R"({"symbol":"timeout","offset":)") +
           std::to_string(Offset) + R"(,"size":)" + std::to_string(Size) + "}";
  };
  for (auto *File : {"platform-O0.ko", "platform-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode : {0u, 1u, 2u, 3u, 4u, 5u}) {
      if (I386 && (Mode == 3 || Mode == 5))
        continue;
      SCOPED_TRACE(Mode);
      const unsigned Size = (Mode == 3 || Mode == 5) ? 56 : 5 * W;
      std::string Fields = R"(,"symbol":"guest_idle_timer","arguments":[)";
      Fields += std::to_string(Mode) + R"(],"driver_policy":{"idle_timers":[)" +
                Timer(W, Size) + "]}";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Done = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *Policy = O.getObject("driver_policy");
      ASSERT_TRUE(Policy && Policy->getArray("idle_timers") &&
                  Policy->getArray("idle_timers")->size() == 1);
      const auto &T = *Policy->getArray("idle_timers")->front().getAsObject();
      EXPECT_EQ(T.getString("address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "timeout") + W));
      if (Mode == 0 || Mode == 5) {
        EXPECT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
        EXPECT_EQ(T.getString("checks"), "0x2");
      } else {
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        EXPECT_NE(Done.Diagnostic.find(Mode == 2 ? "no matching idle timer"
                                                 : "zero-initialized"),
                  std::string::npos)
            << Done.Diagnostic;
        EXPECT_EQ(T.getString("checks"), Mode == 4 ? "0x1" : "0x0");
      }
    }
  }
  for (const auto &Bad :
       {std::string(), Timer(1, 5 * W), Timer(W, 6 * W), Timer(5 * W, 5 * W),
        Timer(W, 5 * W) + "," + Timer(2 * W, 5 * W)}) {
    auto Scene = create(
        "platform-O2.ko",
        R"(,"symbol":"guest_idle_timer","driver_policy":{"idle_timers":[)" +
            Bad + "]}");
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksIdleTimers) {
  checkIdleTimers();
}
TEST_P(LinuxI386Execution, DriverRegistrationChecksIdleTimers) {
  checkIdleTimers();
}

void LinuxKernelExecution::checkPCIFiles() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string Parent =
      R"(,"pci_driver":"controller","device_driver_offset":)" +
      std::to_string(I386 ? 16 : 32);
  constexpr const char *Diagnostic[] = {"",
                                        "",
                                        "",
                                        "",
                                        "parent mismatch",
                                        "object or owner mismatch",
                                        "callback mismatch",
                                        "mode mismatch",
                                        "registration name mismatch",
                                        "parent mismatch",
                                        "active driver_file",
                                        "active PCI driver",
                                        "name already registered",
                                        "no matching active driver",
                                        "callback mismatch"};
  for (auto *File : {"driver_files-O0.ko", "driver_files-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode != std::size(Diagnostic); ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_driver_files","arguments":[)";
      Fields += std::to_string(Mode) + R"(],"driver_registrations":[)";
      if (Mode != 11) {
        Fields +=
            R"({"bus":"pci","driver":"controller","module_name":"guest_files","errno":)";
        Fields += Mode == 1 ? "19}," : "0},";
      }
      Fields +=
          R"({"driver_file":"status","name":"status","mode":292,"show":"show_status")";
      Fields += Parent + R"(,"errno":)";
      Fields += Mode == 2 ? "12}," : "0},";
      Fields += R"({"driver_file":"level","name":)";
      Fields += Mode == 12 ? R"("status")" : R"("level")";
      Fields += R"(,"mode":420,"show":"show_level","store":"store_level")";
      Fields += Parent + R"(,"errno":)";
      Fields += Mode == 3 ? "16}]" : "0}]";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Done = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *State = O.getObject("driver_registrations");
      ASSERT_TRUE(State);
      if (*Diagnostic[Mode]) {
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        EXPECT_NE(Done.Diagnostic.find(Diagnostic[Mode]), std::string::npos)
            << Done.Diagnostic;
        if (Mode == 11)
          EXPECT_EQ(State->getString("consumed"), "0x0");
        if (Mode == 9 || Mode == 10 || Mode == 14)
          EXPECT_EQ(State->getString("active"), "0x3");
        continue;
      }
      ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 1   ? "0x13"
                                             : Mode == 2 ? "0xC"
                                             : Mode == 3 ? "0x10"
                                                         : "0x2A");
      EXPECT_EQ(State->getString("active"), "0x0");
      const auto *Rows = State->getArray("records");
      ASSERT_TRUE(Rows && Rows->size() == 3);
      const unsigned Good = Mode ? Mode - 1 : 3;
      for (unsigned I = 0; I != 3; ++I) {
        const auto &R = *(*Rows)[I].getAsObject();
        EXPECT_EQ(R.getString("status"), I < Good    ? "released"
                                         : I == Good ? "failed"
                                                     : "pending");
        if (I < Good)
          EXPECT_EQ(R.getInteger("release_order"), Good - I);
        if (!I)
          continue;
        auto Hex = [&](auto S, unsigned Offset = 0) {
          return "0x" + llvm::utohexstr(symbol(*Scene->Run, S) + Offset);
        };
        EXPECT_EQ(R.getString("address"), Hex(I == 1 ? "status" : "level"));
        EXPECT_EQ(R.getString("parent"), Hex("controller", I386 ? 16 : 32));
        EXPECT_EQ(R.getString("show_address"),
                  Hex(I == 1 ? "show_status" : "show_level"));
        if (I == 2)
          EXPECT_EQ(R.getString("store_address"), Hex("store_level"));
        else
          EXPECT_FALSE(R.get("store_address"));
      }
    }
  }

  for (
      const char *Bad :
      {R"("mode":292,"show":"show_status","device_driver_offset":2)",
       R"("mode":292,"show":"show_status","device_driver_offset":4096)",
       R"("mode":292,"store":"store_level","device_driver_offset":16)",
       R"("mode":420,"show":"show_status","device_driver_offset":16)",
       R"("mode":511,"show":"show_status","store":"store_level","device_driver_offset":16)",
       R"("mode":292,"show":"status","device_driver_offset":16)"}) {
    std::string Fields =
        R"(,"symbol":"guest_driver_files","driver_registrations":[{"driver_file":"status","pci_driver":"controller","name":"status","errno":0,)";
    auto Scene = create("driver_files-O2.ko", Fields + Bad + "}]");
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksPCIDriverFiles) {
  checkPCIFiles();
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksPCIDriverFiles) {
  checkPCIFiles();
}

TEST_P(LinuxKernelExecution, DriverRegistrationOwnsGuestDirectories) {
  checkDirectories();
}

TEST_P(LinuxI386Execution, DriverRegistrationOwnsGuestDirectories) {
  checkDirectories();
}

void LinuxKernelExecution::checkDirectories() {
  constexpr const char *ProcErrors[] = {"",
                                        "",
                                        "name or parent mismatch",
                                        "no matching active proc",
                                        "no matching active directory",
                                        "",
                                        "",
                                        "requires an empty",
                                        "inactive directory parent",
                                        "duplicate directory",
                                        "",
                                        "no matching active directory",
                                        "aliases guest memory",
                                        "",
                                        "no matching active proc"};
  constexpr const char *ObjectErrors[] = {"",
                                          "",
                                          "",
                                          "requires an attached",
                                          "no matching active directory",
                                          "",
                                          "",
                                          "requires an attached",
                                          "inactive directory parent",
                                          "requires a caller reference",
                                          "",
                                          "",
                                          "",
                                          "no matching active directory"};

  for (auto *File : {"driver_files-O0.ko", "driver_files-O2.ko"}) {
    SCOPED_TRACE(File);
    for (bool Proc : {true, false}) {
      SCOPED_TRACE(Proc);
      const std::string Key = Proc ? "proc_mkdir" : "kobject_create_and_add";
      const std::string Entry =
          Proc ? "guest_proc_directories" : "guest_sysfs_objects";
      const unsigned Count =
          Proc ? std::size(ProcErrors) : std::size(ObjectErrors);
      for (unsigned Mode = 0; Mode < Count; ++Mode) {
        SCOPED_TRACE(Mode);
        const bool NoRoot = Mode == (Proc ? 1u : 2u);
        const bool NoChild = Mode == (Proc ? 10u : 12u);
        const bool Tree = Proc && (Mode == 5 || Mode == 6);
        const bool Child =
            (Mode >= 5 && Mode <= 9) || NoChild || (!Proc && Mode == 11);
        const auto *Error = Proc ? ProcErrors[Mode] : ObjectErrors[Mode];
        std::string Fields = R"(,"symbol":")" + Entry + R"(","arguments":[)" +
                             std::to_string(Mode) + "]";
        if (Proc && Mode == 12)
          Fields += R"(,"heap":{"size":4096,"fill":0})";
        Fields += R"(,"driver_registrations":[)";
        auto Add = [&](const char *Name, uint64_t Parent, uint64_t Directory) {
          if (Fields.back() != '[')
            Fields += ',';
          Fields += "{\"" + Key + "\":\"" + Name +
                    "\",\"parent\":" + std::to_string(Parent) +
                    ",\"directory\":" + std::to_string(Directory) + "}";
        };
        const uint64_t Parent = Proc && Mode == 12   ? 0x60000000
                                : Proc && Mode == 13 ? 0
                                                     : 0x4a000000;
        Add("driver", Parent, NoRoot ? 0 : 0x4b000000);
        if (!Proc && Mode == 11)
          Add("driver", Parent, 0x4b001000);
        else if (Child)
          Add("stats", 0x4b000000, NoChild ? 0 : 0x4b001000);
        if (Tree) {
          Add(Mode == 5 ? "z" : "a", 0x4b000000, 0x4b002000);
          Add(Mode == 5 ? "a" : "z", 0x4b000000, 0x4b003000);
        } else if (Proc && Mode == 9) {
          Add("stats", 0x4b000000, 0x4b002000);
        }
        auto Scene = create(File, Fields + "]");
        ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
        auto Stop = llvm::cantFail(Scene->Run->run());
        auto Snapshot = report(*Scene);
        const auto &O = *Snapshot.getAsObject();
        auto *State = O.getObject("driver_registrations");
        ASSERT_TRUE(State);
        auto *Rows = State->getArray("records");
        ASSERT_TRUE(Rows && !Rows->empty());
        auto &Root = *(*Rows)[0].getAsObject();
        if (*Error) {
          EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
          EXPECT_NE(Stop.Diagnostic.find(Error), std::string::npos)
              << Stop.Diagnostic;
          if (Proc && (Mode == 2 || Mode == 12))
            EXPECT_EQ(State->getString("consumed"), "0x0");
          if (Mode == 7 || Mode == 9)
            EXPECT_EQ(State->getString("active"), "0x2");
          if (!Proc && Mode == 9)
            EXPECT_EQ(Root.getString("references"), "0x1");
          continue;
        }
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        EXPECT_EQ(O.getString("return_value"),
                  NoRoot || NoChild ? "0xC" : "0x2A");
        const bool Retained = !Proc && Mode == 10;
        EXPECT_EQ(State->getString("active"), Retained ? "0x1" : "0x0");
        EXPECT_EQ(Root.getString("status"), NoRoot     ? "failed"
                                            : Retained ? "active"
                                                       : "released");
        if (!Proc) {
          EXPECT_EQ(Root.getBoolean("detached"), !NoRoot);
          EXPECT_EQ(Root.getString("references"), Retained ? "0x1" : "0x0");
        }
        if (NoChild)
          EXPECT_EQ((*Rows)[1].getAsObject()->getString("status"), "failed");
        if (Tree) {
          ASSERT_EQ(Rows->size(), 4u);
          for (unsigned I = 0; I < 4; ++I)
            EXPECT_EQ((*Rows)[I].getAsObject()->getInteger("release_order"),
                      Mode == 6 && I >= 2 ? I - 1 : 4 - I);
        } else if (!Proc && Child && !NoChild) {
          EXPECT_EQ(Root.getInteger("release_order"), Mode == 5 ? 2 : 1);
          EXPECT_EQ((*Rows)[1].getAsObject()->getInteger("release_order"),
                    Mode == 5 ? 1 : 2);
        }
      }
    }
  }

  const std::string Prefix =
      R"(,"symbol":"guest_proc_directories","driver_registrations":[)";
  for (
      const char *Bad :
      {R"({"proc_mkdir":"x","parent":8})",
       R"({"kobject_create_and_add":"x","directory":8})",
       R"({"proc_mkdir":"a/b","parent":8,"directory":16})",
       R"({"proc_mkdir":"23","parent":0,"directory":16})",
       R"({"proc_mkdir":"x","parent":8,"directory":8})",
       R"({"proc_mkdir":"x","parent":7,"directory":8})",
       R"({"proc_mkdir":"x","parent":8,"directory":"0x30002000"})",
       R"({"proc_mkdir":"x","parent":8,"directory":16},{"proc_mkdir":"y","parent":0,"directory":8})",
       R"({"proc_mkdir":"x","parent":8,"directory":16},{"kobject_create_and_add":"y","parent":16,"directory":24})"}) {
    auto Scene = create("driver_files-O2.ko", Prefix + Bad + "]");
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

void LinuxKernelExecution::checkPlatformDevice() {
  const std::string Prefix = R"({"platform_device":"sensor","id":-1,"device":)";
  const std::string Device = Prefix + R"("0x4B000000")";
  const std::string Array =
      R"(,"resources":"guest_resources","resource_count":2)";
  constexpr const char *Why[] = {"",
                                 "device id",
                                 "device name",
                                 "requires the declared",
                                 "resource array mismatch",
                                 "resource array mismatch",
                                 "resource array mismatch",
                                 "active platform device",
                                 "release does not match",
                                 "release does not match",
                                 "active platform device",
                                 "",
                                 "",
                                 "",
                                 "already attempted",
                                 ""};
  for (const auto *File : {"platform-O0.ko", "platform-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode != std::size(Why); ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_platform","arguments":[)";
      Fields += std::to_string(Mode) + R"(],"driver_registrations":[)" + Device;
      if (Mode == 15) {
        Fields +=
            R"(,"resources":"wide_resources","resource_count":2,"resource_size":)";
        Fields += GetParam().ISA == GuestArchitecture::X86 ? "40" : "96";
      } else if (Mode != 12)
        Fields += Array;
      auto Scene = create(File, Fields + "}]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Done = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *State = O.getObject("driver_registrations");
      ASSERT_TRUE(State);
      if (Mode == 11) {
        // The guest tries to dereference an opaque handle.
        EXPECT_NE(Done.Reason, Reason::Completed);
        EXPECT_EQ(State->getString("active"), "0x1");
      } else if (*Why[Mode]) {
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        EXPECT_NE(Done.Diagnostic.find(Why[Mode]), std::string::npos)
            << Done.Diagnostic;
        EXPECT_EQ(State->getString("consumed"), Mode < 3 ? "0x0" : "0x1");
        EXPECT_EQ(State->getString("active"),
                  Mode < 3 || Mode == 10 ? "0x0" : "0x1");
      } else {
        ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
        EXPECT_EQ(O.getString("return_value"), "0x2A");
        EXPECT_EQ(State->getString("active"), "0x0");
        auto *Calls = O.getObject("kernel_calls");
        ASSERT_TRUE(Calls);
        EXPECT_EQ(Calls->get("platform_device_add_resources") == nullptr,
                  Mode == 12);
      }
    }

    enum { Success, NoMatch, NoDevice, NoResources, AddFailure, DriverFailure };
    for (unsigned Test = Success; Test <= DriverFailure; ++Test) {
      SCOPED_TRACE(Test);
      std::string Fields = R"(,"symbol":"init_module","cleanup":true,"dmi":)";
      Fields += Test == NoMatch ? "{}" : R"({"sys_vendor":"NeverD"})";
      Fields += R"(,"driver_registrations":[)";
      Fields += Test == NoDevice ? Prefix + "0" : Device + Array;
      if (Test == NoResources)
        Fields += R"(,"resource_errno":12)";
      if (Test == AddFailure)
        Fields += R"(,"add_errno":16)";
      Fields += R"(},{"bus":"platform","driver":"sensor","errno":)";
      Fields += Test == DriverFailure ? "5}]" : "0}]";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Done = llvm::cantFail(Scene->Run->run());
      ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getInteger("init_status"), Test == Success         ? 0
                                             : Test == DriverFailure ? -5
                                                                     : -19);
      EXPECT_EQ(O.getBoolean("cleanup_returned"), Test == Success);
      auto *DMI = O.getObject("dmi");
      auto *State = O.getObject("driver_registrations");
      auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(DMI && State && Calls);
      EXPECT_EQ(DMI->getString("callbacks_returned"),
                Test == NoMatch ? "0x0" : "0x1");
      EXPECT_EQ(State->getString("active"), "0x0");
      const auto *Rows = State->getArray("records");
      ASSERT_TRUE(Rows && Rows->size() == 2);
      const auto &P = *Rows->front().getAsObject();
      const auto &Driver = *Rows->back().getAsObject();
      EXPECT_EQ(P.getString("status"), Test == NoMatch    ? "pending"
                                       : Test == NoDevice ? "failed"
                                                          : "released");
      EXPECT_EQ(Driver.getString("status"), Test == Success ? "released"
                                            : Test == DriverFailure
                                                ? "failed"
                                                : "pending");
      const bool Added = Test == Success || Test == DriverFailure;
      EXPECT_EQ(Calls->get("platform_device_unregister") != nullptr, Added);
      EXPECT_EQ(Calls->get("platform_device_put") != nullptr,
                Test == NoResources || Test == AddFailure);
      if (Test == NoMatch || Test == NoDevice) {
        EXPECT_FALSE(P.get("resource_status"));
        EXPECT_FALSE(P.get("add_status"));
        continue;
      }
      EXPECT_EQ(P.getInteger("resource_status"), Test == NoResources ? -12 : 0);
      if (Test == NoResources)
        EXPECT_FALSE(P.get("add_status"));
      else
        EXPECT_EQ(P.getInteger("add_status"), Test == AddFailure ? -16 : 0);
      EXPECT_EQ(P.getInteger("release_order"), Test == Success ? 2 : 1);
      if (Test == Success)
        EXPECT_EQ(Driver.getInteger("release_order"), 1);
    }
  }
  for (const auto &Bad :
       {Prefix + "3", Device + R"(,"resource_count":1)",
        Device + R"(,"resources":"guest_resources","resource_count":1)",
        Device + Array + R"(,"resource_errno":5)",
        Device + Array + R"(,"resource_size":96)",
        Device + Array + R"(,"resource_errno":12,"add_errno":1)",
        Prefix + "0" + Array, Device + R"(,"add_errno":4096)",
        Device + "}," + Device,
        std::string(R"({"platform_device":"x","id":-3,"device":0)")}) {
    SCOPED_TRACE(Bad);
    auto Scene = create("platform-O2.ko",
                        R"(,"symbol":"init_module","driver_registrations":[)" +
                            Bad + "}]");
    ASSERT_FALSE(bool(Scene));
    auto Diagnostic = llvm::toString(Scene.takeError());
    EXPECT_NE(Diagnostic.find("platform"), std::string::npos) << Diagnostic;
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationOwnsPlatformDevices) {
  checkPlatformDevice();
}

TEST_P(LinuxI386Execution, DriverRegistrationOwnsPlatformDevices) {
  checkPlatformDevice();
}

void LinuxKernelExecution::checkPlatformRegistrations() {
  for (auto *File : {"platform-O0.ko", "platform-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode != 12; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_platform_full","arguments":[)";
      Fields += std::to_string(Mode);
      Fields +=
          R"(],"driver_registrations":[{"platform_device_full":"sensor","id":-1)";
      if (Mode != 10)
        Fields += R"(,"resources":"guest_resources","resource_count":2)";
      Fields += Mode == 1 ? R"(,"device":0,"errno":16}])"
                          : R"(,"device":"0x4B000000","errno":0}])";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Done = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *S = O.getObject("driver_registrations");
      ASSERT_TRUE(S && S->getArray("records") &&
                  S->getArray("records")->size() == 1);
      if (Mode >= 2 && Mode != 10) {
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        EXPECT_NE(Done.Diagnostic.find(Mode == 11 ? "release does not match"
                                                  : "platform"),
                  std::string::npos)
            << Done.Diagnostic;
        EXPECT_EQ(S->getString("consumed"), Mode == 11 ? "0x1" : "0x0");
        continue;
      }
      ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 1 ? "0x10" : "0x2A");
      EXPECT_EQ(S->getString("active"), "0x0");
      const auto &R = *S->getArray("records")->front().getAsObject();
      EXPECT_EQ(R.getString("status"), Mode == 1 ? "failed" : "released");
      EXPECT_EQ(R.getInteger("errno"), Mode == 1 ? 16 : 0);
      EXPECT_FALSE(R.get("add_status"));
      EXPECT_FALSE(R.get("resource_status"));
    }

    for (unsigned Mode = 0; Mode != 13; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_platform_groups","arguments":[)";
      Fields += std::to_string(Mode);
      Fields +=
          R"(],"driver_registrations":[{"platform_devices":["standalone"],"errno":)";
      Fields += Mode == 1 ? "19}," : "0},";
      Fields +=
          R"({"platform_devices":["left","right"],"array":"panels","errno":)";
      Fields += Mode == 2 ? "16}," : "0},";
      Fields +=
          R"({"platform_drivers":["sensor","hub"],"array":"drivers","errno":)";
      Fields += Mode == 3 ? "5}]" : "0}]";
      auto Scene = create(File, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Done = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *S = O.getObject("driver_registrations");
      ASSERT_TRUE(S);
      if (Mode >= 4 && Mode <= 11) {
        EXPECT_EQ(Done.State, ExecutionRunState::Failed);
        EXPECT_NE(Done.Diagnostic.find("platform"), std::string::npos)
            << Done.Diagnostic;
        EXPECT_EQ(S->getString("consumed"), Mode < 6   ? "0x1"
                                            : Mode < 8 ? "0x2"
                                                       : "0x3");
        continue;
      }
      ASSERT_EQ(Done.Reason, Reason::Completed) << Done.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 1   ? "0x13"
                                             : Mode == 2 ? "0x10"
                                             : Mode == 3 ? "0x5"
                                                         : "0x2A");
      EXPECT_EQ(S->getString("active"), Mode == 12 ? "0x1" : "0x0");
      const auto *Rows = S->getArray("records");
      ASSERT_TRUE(Rows && Rows->size() == 3);
      for (size_t I = 0; I != 3; ++I) {
        const auto &R = *(*Rows)[I].getAsObject();
        bool Failed = Mode == I + 1, Pending = Mode > 0 && Mode <= I;
        EXPECT_EQ(R.getString("status"), Failed                 ? "failed"
                                         : Pending              ? "pending"
                                         : Mode == 12 && I == 1 ? "active"
                                                                : "released");
        auto *Orders = R.getArray("unregister_order");
        ASSERT_TRUE(Orders && Orders->size() == (I == 0 ? 1u : 2u));
        EXPECT_EQ(Orders->front().getAsInteger(),
                  Failed || Pending || (Mode == 12 && I == 1) ? 0
                  : I                                         ? 2
                                                              : 1);
        if (I)
          EXPECT_EQ(Orders->back().getAsInteger(), Failed || Pending ? 0 : 1);
      }
    }
  }
  for (
      auto Bad :
      {R"({"platform_drivers":["hub"],"errno":0})",
       R"({"platform_devices":["left","left"],"array":"panels","errno":0})",
       R"({"platform_devices":["left","right","standalone"],"array":"panels","errno":0})",
       R"({"platform_devices":["__this_module"],"errno":0})",
       R"({"platform_device_full":"sensor","id":1,"device":0,"errno":0})",
       R"({"platform_device_full":"sensor","id":-1,"device":8,"errno":16})"}) {
    auto Scene = create(
        "platform-O2.ko",
        std::string(R"(,"symbol":"init_module","driver_registrations":[)") +
            Bad + "]");
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksPlatformTablesAndInfo) {
  checkPlatformRegistrations();
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksPlatformTablesAndInfo) {
  checkPlatformRegistrations();
}

void LinuxKernelExecution::checkSlabCache() {
  constexpr const char *Why[] = {"",
                                 "object of this cache",
                                 "object of this cache",
                                 "live objects",
                                 "flags mismatch",
                                 "no constructor",
                                 "name mismatch",
                                 "size, alignment",
                                 "size, alignment",
                                 "",
                                 "",
                                 "original device",
                                 "",
                                 "no matching active cache",
                                 "explicit heap",
                                 "no matching active cache",
                                 "",
                                 "",
                                 "flags mismatch"};
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode < std::size(Why); ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_slab","arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (Mode != 14)
        Fields += R"(,"heap":{"size":4096,"fill":165})";
      Fields +=
          R"(,"driver_registrations":[{"kmem_cache":"packets","alignment":4,"object_size":)";
      Fields += std::to_string(Mode == 10 ? 4097 : 62);
      if (Mode >= 16)
        Fields += Mode == 16   ? R"(,"flags":8192)"
                  : Mode == 17 ? R"(,"flags":"0x120000")"
                               : R"(,"flags":16)";
      Fields += Mode == 9 ? R"(,"cache":0})" : R"(,"cache":"0x4B000000"})";
      Fields += R"(,{"kmem_cache":"events","alignment":4,"object_size":56)";
      if (Mode >= 16)
        Fields += R"(,"flags":16)";
      Fields += R"(,"cache":)";
      Fields += Mode == 12 ? R"(0}])" : R"("0x4B001000"}])";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      auto *State = O.getObject("driver_registrations");
      ASSERT_TRUE(State && State->getArray("records") &&
                  State->getArray("records")->size() == 2);
      const auto &A = *(*State->getArray("records"))[0].getAsObject();
      const auto &B = *(*State->getArray("records"))[1].getAsObject();
      if (*Why[Mode]) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Why[Mode]), std::string::npos)
            << Stop.Diagnostic;
        if (Mode >= 4 && Mode <= 8)
          EXPECT_EQ(State->getString("consumed"), "0x0");
        if (Mode == 1 || Mode == 3 || Mode == 11)
          EXPECT_EQ(A.getString("live"), "0x1");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      const bool Allocated = !Mode || Mode >= 16;
      EXPECT_EQ(O.getString("return_value"), Allocated ? "0x2A" : "0xC");
      EXPECT_EQ(State->getString("consumed"), Mode == 9 ? "0x1" : "0x2");
      EXPECT_EQ(State->getString("active"), "0x0");
      EXPECT_EQ(A.getString("status"), Mode == 9 ? "failed" : "released");
      EXPECT_EQ(B.getString("status"), Mode == 9    ? "pending"
                                       : Mode == 12 ? "failed"
                                                    : "released");
      EXPECT_EQ(A.getString("live"), "0x0");
      EXPECT_EQ(B.getString("live"), "0x0");
      for (const auto *Cache : {&A, &B}) {
        EXPECT_EQ(Cache->getString("allocations"), Allocated ? "0x1" : "0x0");
        EXPECT_EQ(Cache->getString("frees"), Allocated ? "0x1" : "0x0");
      }
      if (Mode >= 16) {
        EXPECT_EQ(A.getString("flags"), Mode == 16 ? "0x2000" : "0x120000");
        EXPECT_EQ(B.getString("flags"), "0x10");
      }
      if (Allocated) {
        EXPECT_EQ(B.getInteger("release_order"), 1);
        EXPECT_EQ(A.getInteger("release_order"), 2);
      }
      auto *Heap = O.getObject("heap");
      ASSERT_TRUE(Heap);
      EXPECT_EQ(Heap->getString("allocated_bytes"), "0x0");
      EXPECT_EQ(Heap->getString("failed"), Mode == 10 ? "0x1" : "0x0");
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksSlabArguments) {
  constexpr const char *Why[] = {"",
                                 "",
                                 "",
                                 "args mismatch",
                                 "args mismatch",
                                 "args mismatch",
                                 "args mismatch",
                                 "aligned",
                                 "aligned",
                                 "flags mismatch",
                                 "",
                                 "expected null",
                                 "not readable",
                                 "declaration mismatch"};
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode < std::size(Why); ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_slab_args","arguments":[)";
      Fields += std::to_string(Mode);
      Fields +=
          R"(],"driver_registrations":[{"kmem_cache":"items","object_size":24,"flags":16)";
      const bool Null = Mode == 2 || Mode == 11;
      const unsigned Size = Null ? 0 : Mode == 1 ? 32 : 40;
      Fields += Null ? R"(,"alignment":0)" : R"(,"alignment":8)";
      if (Mode != 13)
        Fields += R"(,"args_size":)" + std::to_string(Size);
      Fields += Mode == 10 ? R"(,"cache":0}])" : R"(,"cache":"0x4B000000"}])";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      const auto *D = O.getObject("driver_registrations");
      ASSERT_TRUE(D);
      EXPECT_EQ(D->getString("active"), "0x0");
      if (*Why[Mode]) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Why[Mode]), std::string::npos)
            << Stop.Diagnostic;
        EXPECT_EQ(D->getString("consumed"), "0x0");
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), Mode == 10 ? "0xC" : "0x2A");
      const auto *Records = D->getArray("records");
      ASSERT_TRUE(Records);
      ASSERT_EQ(Records->size(), 1u);
      const auto &Cache = *(*Records)[0].getAsObject();
      EXPECT_EQ(Cache.getString("status"), Mode == 10 ? "failed" : "released");
      EXPECT_EQ(Cache.getString("flags"), "0x10");
      EXPECT_EQ(Cache.getInteger("args_size"), Size);
    }
  }
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksPrivateSlabCaches) {
  checkSlabCache();
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksPrivateSlabCaches) {
  checkSlabCache();
}

TEST_P(LinuxKernelExecution, DriverPolicySeparatesACPITablesAndDeviceWalks) {
  checkACPITables();
}

TEST_P(LinuxI386Execution, DriverPolicySeparatesACPITablesAndDeviceWalks) {
  checkACPITables();
}

void LinuxKernelExecution::checkACPITables() {
  const std::string Entry = R"(,"symbol":"guest_acpi_tables")";
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 5; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields = Entry + R"(,"arguments":[)" + std::to_string(Mode) + "]";
      Fields += Mode == 4 ? R"(,"driver_policy":{"acpi_devices":"none")"
                          : R"(,"driver_policy":{"acpi_tables":"none")";
      if (Mode != 5)
        Fields += Mode == 1 ? R"(,"acpi_resources_enforced":true)"
                            : R"(,"acpi_resources_enforced":false)";
      auto Scene = create(Fixture, Fields + "}");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode >= 2) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        auto Why = Mode == 2   ? "not writable"
                   : Mode == 3 ? "non-null ACPI table"
                   : Mode == 4 ? "acpi_get_table"
                               : "acpi_resources_are_enforced";
        EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), Mode ? "0x2B" : "0x2A");
      EXPECT_EQ(O.getString("helper_bytes"),
                GetParam().ISA == GuestArchitecture::X86 ? "0x8" : "0x10");
      auto *P = O.getObject("driver_policy");
      ASSERT_TRUE(P);
      EXPECT_EQ(P->getString("acpi_tables"), "none");
      EXPECT_EQ(P->getBoolean("acpi_resources_enforced"), bool(Mode));
    }
  }
  for (auto Field : {R"("acpi_tables":[])", R"("acpi_resources_enforced":1)"}) {
    auto Scene =
        create("drivers-O2.ko", Entry + R"(,"driver_policy":{)" + Field + "}");
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("acpi_"),
              std::string::npos);
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyReadsObservedBacklight) {
  checkBacklight();
}

TEST_P(LinuxI386Execution, DriverPolicyReadsObservedBacklight) {
  checkBacklight();
}

void LinuxKernelExecution::checkBacklight() {
  const std::string Base =
      R"(,"symbol":"guest_backlight","driver_policy":{"acpi_backlight":{"type":"vendor")";
  for (unsigned Mode = 0; Mode <= 5; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Fields = Base;
    if (Mode != 2 && Mode != 4)
      Fields +=
          Mode == 0 ? R"(,"auto_detect":true)" : R"(,"auto_detect":false)";
    Fields += R"(}},"arguments":[)" + std::to_string(Mode) + "]";
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    if (Mode == 2 || Mode == 3 || Mode == 5) {
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
      auto Why = Mode == 2   ? "auto_detect"
                 : Mode == 3 ? "native"
                             : "not writable";
      EXPECT_NE(Stop.Diagnostic.find(Why), std::string::npos)
          << Stop.Diagnostic;
      continue;
    }
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *P = O.getObject("driver_policy");
    ASSERT_TRUE(P && P->getObject("acpi_backlight"));
    auto *B = P->getObject("acpi_backlight");
    EXPECT_EQ(B->getString("type"), "vendor");
    if (Mode == 4)
      EXPECT_FALSE(B->get("auto_detect"));
    else
      EXPECT_EQ(B->getBoolean("auto_detect"), Mode == 0);
  }
}

void LinuxKernelExecution::checkACPIWalk() {
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 7; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_acpi_walk","arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (Mode != 7)
        Fields += R"(,"driver_policy":{"acpi_devices":"none"})";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode >= 2) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Mode == 7   ? "acpi_walk_namespace"
                                       : Mode >= 5 ? "callback"
                                                   : "device walk"),
                  std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      ASSERT_TRUE(O.getObject("driver_policy"));
      EXPECT_EQ(O.getObject("driver_policy")->getString("acpi_devices"),
                "none");
    }
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyAcceptsOnlyEmptyACPIDeviceWalks) {
  checkACPIWalk();
}

TEST_P(LinuxI386Execution, DriverPolicyAcceptsOnlyEmptyACPIDeviceWalks) {
  checkACPIWalk();
}

TEST_P(LinuxKernelExecution, DriverPolicyRequiresExplicitEmptyACPIMatches) {
  checkACPIMatches();
}

TEST_P(LinuxI386Execution, DriverPolicyRequiresExplicitEmptyACPIMatches) {
  checkACPIMatches();
}

void LinuxKernelExecution::checkACPIMatches() {
  const char *Reasons[] = {"",
                           "not readable",
                           "non-null ACPI iterator",
                           "unmodeled kernel import: acpi_dev_present",
                           "not readable",
                           "not readable"};
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode < std::size(Reasons); ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_acpi_match","arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (Mode != 3)
        Fields += R"(,"driver_policy":{"acpi_devices":"none"})";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Reasons[Mode]), std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getString("helper_bytes"), "0x20");
      const auto *Calls = O.getObject("kernel_calls");
      ASSERT_TRUE(Calls);
      for (auto Name : {"acpi_dev_present", "acpi_dev_get_first_match_dev",
                        "acpi_dev_get_next_match_dev"})
        EXPECT_EQ(Calls->getString(Name), "0x1") << Name;
    }
  }
}

void LinuxKernelExecution::checkIdleQueues() {
  for (unsigned Mode : {0, 1, 2, 6}) {
    SCOPED_TRACE(Mode);
    auto Scene = create(
        "drivers-O2.ko",
        std::string(
            R"(,"symbol":"guest_idle_queue","driver_policy":{"idle_workqueues":["0x4B000000"]},"arguments":[)") +
            std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    if (Mode) {
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
      EXPECT_NE(Stop.Diagnostic.find("no matching active resource"),
                std::string::npos)
          << Stop.Diagnostic;
      continue;
    }
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    auto *Policy = O.getObject("driver_policy");
    ASSERT_TRUE(Policy && Policy->getArray("idle_workqueues") &&
                Policy->getArray("idle_workqueues")->size() == 1);
    EXPECT_EQ((*Policy->getArray("idle_workqueues"))[0].getAsString(),
              "0x4B000000");
    auto *Calls = O.getObject("kernel_calls");
    ASSERT_TRUE(Calls);
    EXPECT_EQ(Calls->getString("__flush_workqueue"), "0x1");
    EXPECT_EQ(Calls->getString("flush_workqueue"), "0x1");
    EXPECT_EQ(Calls->getString("drain_workqueue"), "0x1");
  }
  for (
      auto Bad :
      {R"(,"driver_policy":{"acpi_devices":"all"})",
       R"(,"driver_policy":{"acpi_backlight":{}})",
       R"(,"driver_policy":{"acpi_backlight":{"type":"undefined"}})",
       R"(,"driver_policy":{"acpi_backlight":{"type":"native","auto_detect":0}})",
       R"(,"driver_policy":{"cxl_bus_wq":8})",
       R"(,"driver_policy":{"cxl_bus_wq":8,"idle_workqueues":[16]})",
       R"(,"driver_policy":{"idle_workqueues":[]})",
       R"(,"driver_policy":{"idle_workqueues":[0]})",
       R"(,"driver_policy":{"idle_workqueues":[8,8]})",
       R"(,"driver_policy":{"idle_workqueues":[7]})",
       R"(,"driver_policy":{"idle_workqueues":["0xfffffffffffffff8"]})",
       R"(,"driver_policy":{"idle_workqueues":[8192]},"driver_registrations":[{"kmem_cache":"obj","alignment":4,"object_size":12,"cache":8192}])",
       R"(,"driver_registrations":[{"kmem_cache":"obj","alignment":3,"object_size":12,"cache":8192}])",
       R"(,"driver_registrations":[{"kmem_cache":"obj","alignment":4,"object_size":0,"cache":8192}])",
       R"(,"driver_registrations":[{"kmem_cache":"obj","alignment":4,"object_size":24,"flags":1,"cache":8}])",
       R"(,"driver_registrations":[{"kmem_cache":"obj","alignment":4,"object_size":24,"flags":"0x100000010","cache":8}])",
       R"(,"driver_registrations":[{"kmem_cache":"obj","alignment":4,"object_size":24,"args_size":0,"cache":8}])",
       R"(,"driver_registrations":[{"kmem_cache":"obj","alignment":4,"object_size":24,"args_size":36,"cache":8}])",
       R"(,"driver_registrations":[{"kmem_cache":"obj","alignment":4,"object_size":24,"args_size":40,"flags":8192,"cache":8}])",
       R"(,"driver_registrations":[{"kmem_cache":"obj","alignment":32,"object_size":12,"cache":8192}])"}) {
    auto Scene = create("drivers-O2.ko", Bad);
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxKernelExecution, DriverPolicyFlushesDeclaredIdleQueuesOnly) {
  checkIdleQueues();
}

TEST_P(LinuxI386Execution, DriverPolicyFlushesDeclaredIdleQueuesOnly) {
  checkIdleQueues();
}

TEST_P(LinuxKernelExecution, DriverPolicyKeepsPendingExternalWork) {
  checkIdleQueueWork();
}
TEST_P(LinuxI386Execution, DriverPolicyKeepsPendingExternalWork) {
  checkIdleQueueWork();
}

void LinuxKernelExecution::checkIdleQueueWork() {
  for (unsigned Mode : {3, 4, 5, 7, 8}) {
    SCOPED_TRACE(Mode);
    const bool Pending = Mode != 4 && Mode != 8;
    std::string Fields =
        R"(,"symbol":"guest_idle_queue","driver_policy":{"idle_workqueues":["0x4B000000"])";
    if (Mode >= 7)
      Fields += R"(,"cxl_bus_wq":"0x4B000000")";
    Fields += R"(},"arguments":[)" + std::to_string(Mode) + "]" + DeferredTask;
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    if (Pending) {
      EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
      EXPECT_NE(Stop.Diagnostic.find("cannot drain pending work"),
                std::string::npos)
          << Stop.Diagnostic;
    } else {
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    }
    auto Snapshot = report(*Scene);
    auto *Work = Snapshot.getAsObject()->getObject("deferred_work");
    ASSERT_TRUE(Work);
    EXPECT_EQ(Work->getString("pending"), Pending ? "0x1" : "0x0");
    if (Mode >= 7) {
      const auto &O = *Snapshot.getAsObject();
      ASSERT_TRUE(O.getObject("kernel_calls") && O.getObject("driver_policy"));
      EXPECT_EQ(O.getObject("kernel_calls")->getString("cxl_bus_drain"), "0x1");
      EXPECT_EQ(O.getObject("driver_policy")->getString("cxl_bus_wq"),
                "0x4B000000");
    }
  }
}

TEST_P(LinuxI386Execution, DeferredWorkRejectsOverwideQueues) {
  for (auto Handle : {"0x100000000", "0xfffffff8"}) {
    std::string Fields = DeferredTask;
    Fields.replace(Fields.find("0x4B000000"), 10, Handle);
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_FALSE(bool(Scene)) << Fields;
    EXPECT_NE(llvm::toString(Scene.takeError()).find("deferred work queue"),
              std::string::npos);
  }
}

TEST_P(LinuxI386Execution, DriverResourcesRejectOverwideHandles) {
  for (
      auto Fields :
      {R"(,"driver_policy":{"idle_workqueues":["0x100000000"]})",
       R"(,"driver_registrations":[{"workqueue":"a","queue":"0x100000000","flags":0,"max_active":0}])",
       R"(,"driver_registrations":[{"workqueue":"a","queue":"0xfffffff8","flags":0,"max_active":0}])",
       R"(,"driver_registrations":[{"workqueue":"a","queue":8,"flags":0,"max_active":0}],"driver_policy":{"idle_workqueues":[8]})",
       R"(,"driver_registrations":[{"kmem_cache":"a","object_size":8,"alignment":4,"cache":"0xfffffff8"}])"}) {
    auto Scene = create("drivers-O2.ko", Fields);
    ASSERT_FALSE(bool(Scene)) << Fields;
    llvm::consumeError(Scene.takeError());
  }
}

TEST_P(LinuxI386Execution, DriverRegistrationTracksACPIBusType) {
  checkACPIBus();
}

void LinuxKernelExecution::checkRWLocks() {
  const char *Why[] = {"",
                       "would block",
                       "would block",
                       "mode mismatch",
                       "mode mismatch",
                       "queues",
                       "overflow",
                       "pending state",
                       "aligned",
                       "not writable",
                       "rwlock_layout",
                       "mode mismatch",
                       "mode mismatch",
                       "pending state",
                       "",
                       "not readable"};
  for (auto File : {"rwlock-O0.ko", "rwlock-O2.ko"}) {
    SCOPED_TRACE(File);
    for (unsigned Mode = 0; Mode < std::size(Why); ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_rwlock","arguments":[)";
      Fields += std::to_string(Mode) + "]";
      Fields += Mode == 10 ? R"(,"spinlock_layout":"qspinlock")"
                           : R"(,"rwlock_layout":"qrwlock")";
      auto Scene = create(File, Fields, R"({"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (*Why[Mode]) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Why[Mode]), std::string::npos)
            << Stop.Diagnostic;
        continue;
      }
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(O.getString("rwlock_layout"), "qrwlock");
      EXPECT_FALSE(O.get("spinlock_layout"));
      EXPECT_EQ(O.getString("helper_bytes"), Mode ? "0x18" : "0x72");
      if (!Mode) {
        const auto &Calls = *O.getObject("kernel_calls");
        EXPECT_EQ(Calls.getString("_raw_read_trylock"), "0x2");
        EXPECT_EQ(Calls.getString("_raw_write_trylock"), "0x3");
      }
    }
  }
  auto Invalid =
      create("rwlock-O2.ko",
             R"(,"symbol":"guest_rwlock","rwlock_layout":"qspinlock")");
  ASSERT_FALSE(bool(Invalid));
  EXPECT_NE(llvm::toString(Invalid.takeError()).find("requires qrwlock"),
            std::string::npos);
}

TEST_P(LinuxKernelExecution, QueuedRWLocksCheckBothWords) { checkRWLocks(); }
TEST_P(LinuxI386Execution, QueuedRWLocksCheckBothWords) { checkRWLocks(); }

void LinuxKernelExecution::checkRWLockIRQs() {
  for (auto File : {"rwlock-O0.ko", "rwlock-O2.ko"}) {
    SCOPED_TRACE(File);
    auto Scene = create(
        File, R"(,"symbol":"guest_rwlock_irq","rwlock_layout":"qrwlock")",
        R"({"instruction_quantum":1})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    EXPECT_EQ(O.getString("helper_bytes"), "0x5A");
    const auto &Calls = *O.getObject("kernel_calls");
    for (auto Name :
         {"_raw_read_lock_irq", "_raw_read_unlock_irq", "_raw_write_lock_irq",
          "_raw_write_unlock_irq", "_raw_read_lock_irqsave",
          "_raw_write_lock_irqsave", "_raw_read_unlock_irqrestore",
          "_raw_write_unlock_irqrestore"})
      EXPECT_EQ(Calls.getString(Name), "0x1") << Name;
  }
}

TEST_P(LinuxKernelExecution, QueuedRWLocksRestoreNestedIRQState) {
  checkRWLockIRQs();
}

TEST_P(LinuxI386Execution, QueuedRWLocksRestoreNestedIRQState) {
  checkRWLockIRQs();
}

void LinuxKernelExecution::checkPlainSpinlocks() {
  const char *Why[] = {"", "would block", "pending state", "not locked",
                       "spinlock_layout"};
  for (auto Fixture : {"drivers-O0.ko", "drivers-O2.ko"}) {
    for (unsigned Mode = 0; Mode <= 4; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_plain_lock","arguments":[)";
      Fields += std::to_string(Mode) + "]";
      if (Mode != 4)
        Fields += R"(,"spinlock_layout":"qspinlock")";
      auto Scene = create(Fixture, Fields);
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto Stop = llvm::cantFail(Scene->Run->run());
      if (Mode) {
        EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
        EXPECT_NE(Stop.Diagnostic.find(Why[Mode]), std::string::npos)
            << Stop.Diagnostic;
      } else {
        ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
        auto Snapshot = report(*Scene);
        EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x2A");
      }
    }
  }
}

TEST_P(LinuxKernelExecution, PlainSpinlocksRejectInvalidTransitions) {
  checkPlainSpinlocks();
}

TEST_P(LinuxI386Execution, PlainSpinlocksRejectInvalidTransitions) {
  checkPlainSpinlocks();
}

TEST_P(LinuxI386Execution, FirmwareRejectsOverwideDevice) {
  auto Bad = create("firmware-O2.ko", R"(,"symbol":"guest_firmware","firmware":[
    {"op":"request_firmware","device":"0x100000000","name":"board/radio.bin","errno":2}])");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("device"), std::string::npos);
}

TEST_P(LinuxI386Execution, BluetoothLogReadsStackArguments) {
  checkBluetoothLog();
}

TEST_P(LinuxI386Execution, DriverRegistrationOnlyDestroysEmptyIDRs) {
  checkEmptyIDR();
}

TEST_P(LinuxI386Execution, DriverRegistrationOnlyCleansEmptyXArrays) {
  checkEmptyXArrays();
}

TEST_P(LinuxI386Execution, DriverPolicyObservesDisabledDebugFS) {
  checkDisabledDebugFS();
}

TEST_P(LinuxI386Execution, DriverPolicyDoesNotAssumeDebugFSState) {
  checkDebugFSErrors();
}

TEST_P(LinuxI386Execution, DriverPolicyRequiresExplicitHyperVInitialization) {
  checkVMBusInitialization();
}

TEST_P(LinuxI386Execution, DriverPolicyRequiresExplicitEmptyPCIInventory) {
  checkEmptyPCIInventory();
}

TEST_P(LinuxI386Execution, DriverPolicyOnlyAnswersExplicitRescheduleCheck) {
  checkReschedulePolicy();
}

TEST_P(LinuxI386Execution, DriverRegistrationBindsBusNotifierToFunction) {
  checkBusNotifier();
}

TEST_P(LinuxI386Execution, DriverRegistrationValidatesBusNotifierBeforeRun) {
  checkBadBusNotifier();
}

TEST_P(LinuxI386Execution, DMIQueriesReturnGuestPointersAndMatchSystemTables) {
  checkDMIQueries();
}

TEST_P(LinuxI386Execution, DMIValidatesSelectedRecordsAndProtectsStrings) {
  checkDMIValidation();
}

TEST_P(LinuxI386Execution, FirmwareRequestsPreserveSeparateLifetimes) {
  checkFirmwareRequests();
}

TEST_P(LinuxI386Execution, FirmwareReleaseBeforeAnyRequestAcceptsOnlyNull) {
  checkFirmwareRelease();
}

TEST_P(LinuxI386Execution, FirmwareBecomesUnreadableOnRelease) {
  checkFirmwareLifetime();
}

TEST_P(LinuxI386Execution, FirmwareFailuresDoNotConsumeUnmatchedRequests) {
  checkFirmwareFailures();
}

TEST_P(LinuxI386Execution, FirmwareRequiresOneOutcomeAndBoundedInputs) {
  checkFirmwareInputs();
}

void LinuxKernelExecution::checkModuleRequests() {
  const bool I386 = GetParam().ISA == GuestArchitecture::X86;
  const std::string First = R"({"name":"nhc_udp","wait":false,"result":-2})";
  const std::string Second =
      R"({"name":"demo-7-net-0f-4294967297-13","wait":true,"result":256})";
  const std::string Last = R"({"name":"nhc_udp","wait":false,"result":0})";
  for (auto Fixture : {"modrequest-O0.ko", "modrequest-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode < 5; ++Mode) {
      SCOPED_TRACE(Mode);
      auto Fields =
          std::string(Mode == 4 ? R"(,"symbol":"guest_unsupported_format")"
                                : R"(,"symbol":"guest_requests")");
      Fields += R"(,"module_requests":[)" + First;
      if (Mode == 0)
        Fields += "," + Second + "," + Last;
      if (Mode == 1)
        Fields +=
            R"(,{"name":"demo-7-net-0f-4294967297-13","wait":false,"result":0})";
      if (Mode == 2)
        Fields += R"(,{"name":"other","wait":true,"result":0})";
      auto Scene = create(Fixture, Fields + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      const auto *R = O.getObject("module_requests");
      ASSERT_NE(R, nullptr);
      const auto *Rows = R->getArray("records");
      ASSERT_TRUE(Rows);
      EXPECT_FALSE(O.get("printk"));
      if (Mode) {
        EXPECT_EQ(End.State, ExecutionRunState::Failed);
        const char *Why = Mode == 4   ? "wide kernel character"
                          : Mode == 3 ? "exhausted"
                                      : "name or wait";
        EXPECT_NE(End.Diagnostic.find(Why), std::string::npos)
            << End.Diagnostic;
        EXPECT_EQ(R->getString("consumed"), Mode == 4 ? "0x0" : "0x1");
        EXPECT_EQ(Rows->size(), Mode == 4 ? 0u : 1u);
        continue;
      }
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      EXPECT_EQ(O.getString("return_value"), "0x2A");
      EXPECT_EQ(R->getString("requests"), "0x3");
      EXPECT_EQ(R->getString("consumed"), "0x3");
      ASSERT_EQ(Rows->size(), 3u);
      EXPECT_EQ((*Rows)[0].getAsObject()->getInteger("result"), -2);
      EXPECT_EQ((*Rows)[1].getAsObject()->getBoolean("wait"), true);
      EXPECT_EQ((*Rows)[1].getAsObject()->getInteger("result"), 256);
      EXPECT_EQ((*Rows)[2].getAsObject()->getString("name"), "nhc_udp");
      EXPECT_EQ((*Rows)[2].getAsObject()->getBoolean("wait"), false);
    }
    auto Scene = create(Fixture, R"(,"symbol":"guest_variadic")");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    const auto *Log = O.getArray("printk");
    ASSERT_TRUE(Log);
    ASSERT_EQ(Log->size(), 1u);
    const auto &Row = *Log->front().getAsObject();
    constexpr llvm::StringLiteral Expected =
        "abc 7 -5 123 -41 -4294967297 1020304050607080 -EBUSY -4000 19";
    EXPECT_EQ(Row.getString("text"), Expected);
    EXPECT_EQ(Row.getBoolean("newline"), true);
    EXPECT_EQ(Row.getInteger("level"), 5);
    EXPECT_EQ(O.getString("return_value"),
              "0x" + llvm::utohexstr(Expected.size()));
  }
  for (const char *Bad :
       {"[]", "{}", "null", "[1]",
        R"([{"name":"foo","wait":false,"result":1}])",
        R"([{"name":"foo","wait":true,"result":65536}])",
        R"([{"name":"foo","wait":false,"result":-4096}])",
        R"([{"name":"foo","wait":0,"result":0}])",
        R"([{"name":"","wait":true,"result":0}])",
        R"([{"name":"foo","wait":true}])", R"([{"name":"foo","result":0}])",
        R"([{"name":"foo","wait":true,"result":0,"extra":1}])"}) {
    auto Scene = create(
        "modrequest-O2.ko",
        std::string(R"(,"symbol":"guest_requests","module_requests":)") + Bad);
    ASSERT_FALSE(bool(Scene)) << Bad;
    llvm::consumeError(Scene.takeError());
  }
  unsigned MaxName = I386 ? 59 : 55;
  for (unsigned N : {MaxName, MaxName + 1}) {
    auto Scene = create(
        "modrequest-O2.ko",
        std::string(
            R"(,"symbol":"guest_requests","module_requests":[{"name":")") +
            std::string(N, 'x') + R"(","wait":true,"result":0}])");
    if (N == MaxName)
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    else {
      ASSERT_FALSE(bool(Scene));
      llvm::consumeError(Scene.takeError());
    }
  }
}

TEST_P(LinuxKernelExecution, FormattedModuleRequestsAreOrderedAndExplicit) {
  checkModuleRequests();
}

TEST_P(LinuxI386Execution, VariadicModuleRequestsUseStackWordsOnly) {
  checkModuleRequests();
}

void LinuxKernelExecution::checkTextSearch() {
  auto ops = [](const char *Table, unsigned Error, bool Destroy) {
    std::string Row = R"({"textsearch":")";
    Row += Table;
    Row += R"(","name":"demo","init":"demo_init","find":"demo_find",)";
    Row += R"("get_pattern":"demo_pattern","get_pattern_len":"demo_length",)";
    if (Destroy)
      Row += R"("destroy":"demo_destroy",)";
    return Row + R"("errno":)" + std::to_string(Error) + "}";
  };
  for (auto Fixture : {"textsearch-O0.ko", "textsearch-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (unsigned Mode = 0; Mode <= 10; ++Mode) {
      SCOPED_TRACE(Mode);
      std::string Fields = R"(,"symbol":"guest_search","arguments":[)";
      Fields += std::to_string(Mode == 9 ? 2 : Mode == 10 ? 3 : Mode);
      Fields += R"(],"driver_registrations":[)";
      Fields += ops("demo_ops", Mode == 1 ? 17 : 0, Mode == 2);
      if (Mode == 3 || Mode == 10)
        Fields += "," + ops("duplicate_ops", Mode == 3 ? 17 : 0, true);
      auto Scene = create(Fixture, Fields + "]");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto End = llvm::cantFail(Scene->Run->run());
      auto Snapshot = report(*Scene);
      const auto &O = *Snapshot.getAsObject();
      const auto *R = O.getObject("driver_registrations");
      ASSERT_TRUE(R);
      if ((Mode >= 4 && Mode <= 7) || Mode >= 9) {
        const char *Errors[] = {"find mismatch",
                                "textsearch owner mismatch",
                                "textsearch list.next mismatch",
                                "registration name mismatch",
                                "",
                                "destroy mismatch",
                                "selector already in use"};
        EXPECT_EQ(End.State, ExecutionRunState::Failed);
        EXPECT_NE(End.Diagnostic.find(Errors[Mode - 4]), std::string::npos)
            << End.Diagnostic;
        EXPECT_EQ(R->getString("active"),
                  Mode == 4 || Mode == 10 ? "0x1" : "0x0");
        continue;
      }
      ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
      const bool I386 = GetParam().ISA == GuestArchitecture::X86;
      EXPECT_EQ(O.getString("return_value"),
                Mode == 1   ? (I386 ? "0xFFFFFFEF" : "0xFFFFFFFFFFFFFFEF")
                : Mode == 8 ? "0x8"
                            : "0x2A");
      const auto *Records = R->getArray("records");
      ASSERT_TRUE(Records);
      ASSERT_EQ(Records->size(), Mode == 3 ? 2u : 1u);
      const auto &Row = *Records->front().getAsObject();
      EXPECT_EQ(Row.getString("status"), Mode == 1   ? "failed"
                                         : Mode == 8 ? "active"
                                                     : "released");
      EXPECT_EQ(Row.getString("name"), "demo");
      EXPECT_EQ(Row.getString("textsearch"), "demo_ops");
      EXPECT_EQ(Row.getString("get_pattern_len_address"),
                "0x" + llvm::utohexstr(symbol(*Scene->Run, "demo_length")));
      EXPECT_EQ(bool(Row.get("destroy_address")), Mode == 2);
      if (Mode == 3)
        EXPECT_EQ((*Records)[1].getAsObject()->getString("status"), "failed");
    }
  }
  for (auto Row :
       {ops("short_ops", 0, false), ops("missing", 0, false),
        std::string(R"({"textsearch":"demo_ops","name":"demo","errno":0})")}) {
    auto Scene = create("textsearch-O2.ko",
                        R"(,"symbol":"guest_search","driver_registrations":[)" +
                            Row + "]");
    ASSERT_FALSE(bool(Scene));
    llvm::consumeError(Scene.takeError());
  }
  auto Scene = create(
      "textsearch-O2.ko",
      R"(,"symbol":"guest_search","driver_registrations":[{"misc":"demo_ops","errno":0}])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto End = llvm::cantFail(Scene->Run->run());
  EXPECT_EQ(End.State, ExecutionRunState::Failed);
  EXPECT_NE(End.Diagnostic.find("expected misc, observed textsearch"),
            std::string::npos)
      << End.Diagnostic;
}

TEST_P(LinuxKernelExecution, DriverRegistrationChecksTextSearchOperations) {
  checkTextSearch();
}

TEST_P(LinuxI386Execution, SharesOnlyDeclaredImportsAcrossModules) {
  checkSharedImports();
}

TEST_P(LinuxI386Execution, DriverRegistrationUsesLinkedKernel) {
  checkLinkedBus();
}

TEST_P(LinuxI386Execution, DriverRegistrationUnwindsInGuestCode) {
  checkBusUnwind();
}

TEST_P(LinuxI386Execution, DriverRegistrationUsesBusCallingConvention) {
  checkBusArguments();
}

TEST_P(LinuxI386Execution, DriverRegistrationDistinguishesUSBDeviceDriver) {
  checkUSBSelection();
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksEmbeddedOwner) {
  checkEmbeddedOwner();
}

TEST_P(LinuxI386Execution, DriverRegistrationChecksTextSearchOperations) {
  checkTextSearch();
  auto Scene = create(
      "textsearch-O2.ko",
      R"(,"symbol":"guest_search","driver_registrations":[{"pernet_device":"demo_ops","exit":"demo_destroy"}])");
  ASSERT_FALSE(bool(Scene));
  EXPECT_NE(llvm::toString(Scene.takeError())
                .find("unsupported i386 driver registration"),
            std::string::npos);
}

TEST_P(LinuxI386Execution, HeapAndCachePointersUseFourByteGuestWords) {
  const std::string Heap = R"(,"symbol":"guest_allocations","heap":{
    "size":4096,"fill":165,"kmalloc_caches":[
      {"offset":4,"size":32},{"offset":0,"size":64},{"offset":4092,"size":96}]})";
  for (auto Fixture : {"heap-O0.ko", "heap-O2.ko"}) {
    SCOPED_TRACE(Fixture);
    auto Scene = create(Fixture, Heap + R"(,"arguments":[0])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &Run = *Scene->Run;
    auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(CacheTableBase, 4, Write)));
    EXPECT_FALSE(
        llvm::cantFail(Space->canAccess(CacheTableBase + 4092, 4, Execute)));
    auto Table = llvm::cantFail(Run.readMemory(CacheTableBase, 4096));
    for (unsigned Offset : {0u, 4u, 4092u}) {
      auto Pointer = read32le(Table.data() + Offset);
      EXPECT_EQ(Pointer, CacheHandleBase + Offset);
      EXPECT_FALSE(llvm::cantFail(Space->canAccess(Pointer, 1, Read)));
    }
    EXPECT_EQ(read32le(Table.data() + 8), 0u);
    auto End = llvm::cantFail(Run.run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("return_value"), "0x2A");
    const auto *H = O.getObject("heap");
    ASSERT_TRUE(H);
    EXPECT_EQ(H->getString("kmalloc_cache_count"), "0x3");
    EXPECT_EQ(H->getString("live"), "0x0");
    EXPECT_EQ(H->getString("allocated_bytes"), "0x0");
    EXPECT_EQ(H->getString("peak_bytes"), "0x1000");
    EXPECT_EQ(H->getString("allocations"), "0x8");
    EXPECT_EQ(H->getString("frees"), "0x8");
    EXPECT_EQ(H->getString("failed"), "0x1");
  }
  for (auto [Mode, Text] : {std::pair{1, "slot"}, std::pair{2, "does not fit"},
                            std::pair{3, "size overflow"},
                            std::pair{5, "live kernel allocation"}}) {
    SCOPED_TRACE(Mode);
    auto Scene = create("heap-O2.ko", Heap + R"(,"arguments":[)" +
                                          std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto End = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(End.State, ExecutionRunState::Failed);
    EXPECT_NE(End.Diagnostic.find(Text), std::string::npos) << End.Diagnostic;
  }
  auto Large = create("heap-O2.ko", Heap + R"(,"arguments":[6])");
  ASSERT_TRUE(bool(Large)) << llvm::toString(Large.takeError());
  auto End = llvm::cantFail(Large->Run->run());
  ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
  auto Snapshot = report(*Large);
  EXPECT_EQ(Snapshot.getAsObject()->getString("return_value"), "0x0");
  for (unsigned Offset : {2u, 6u, 4094u, 4096u, UINT32_MAX}) {
    SCOPED_TRACE(Offset);
    auto Bad = create(
        "heap-O0.ko",
        std::string(
            R"(,"symbol":"guest_allocations","heap":{"size":4096,"fill":0,"kmalloc_caches":[{"size":64,"offset":)") +
            std::to_string(Offset) + "}]}");
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("aligned offsets"),
              std::string::npos);
  }
}

TEST_P(LinuxI386Execution, ModuleLinksVersionedCodeAndData) {
  auto Scene = create(
      "consumer.ko",
      R"(,"kernel_id":"provider","symbol":"update_counter","arguments":[7])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &Run = *Scene->Run;
  auto Total = llvm::cantFail(Run.modules().lookupExport("provider", "total"));
  ASSERT_TRUE(Total);
  ASSERT_EQ(Total->Kind, modules::SymbolKind::Data);
  auto End = llvm::cantFail(Run.run());
  ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
  auto Value = llvm::cantFail(Run.readMemory(Total->Address, 4));
  EXPECT_EQ(read32le(Value.data()), 42u);
  auto Result = report(*Scene);
  EXPECT_EQ(Result.getAsObject()->getString("return_value"), "0x3B");
  EXPECT_EQ(Result.getAsObject()->getString("checked_versions"), "0x2");
  auto Bad = create("mismatch.ko", R"(,"kernel_id":"provider")");
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("version mismatch: total"),
            std::string::npos);
  auto Missing = create("consumer.ko", "");
  ASSERT_FALSE(bool(Missing));
  EXPECT_NE(llvm::toString(Missing.takeError()).find("total"),
            std::string::npos);
}

TEST(LinuxKernelRelocation, I386RELWrapsInOneWord) {
  uint8_t Bytes[5] = {0xa5};
  auto Field = llvm::MutableArrayRef(Bytes).drop_front();
  for (unsigned Type : {R_386_PC32, R_386_PLT32}) {
    EXPECT_EQ(llvm::cantFail(relocationWidth(Arch::X86, Type)), 4u);
    write32le(Field.data(), 0xfffffffc);
    llvm::cantFail(
        relocate(Arch::X86, Type, Field, 0x40000001, 0xe1000020, -4));
    EXPECT_EQ(read32le(Field.data()), 0xa100001bu);
    EXPECT_EQ(Bytes[0], 0xa5);
  }
  write32le(Field.data(), 11);
  llvm::cantFail(relocate(Arch::X86, R_386_32, Field, 0x4000, 0xfffffff8, 11));
  EXPECT_EQ(read32le(Field.data()), 3u);
  EXPECT_NE(
      llvm::toString(relocate(Arch::X86, R_386_32, Field, 0, 1ULL << 32, 0)),
      "");
  EXPECT_NE(llvm::toString(
                relocate(Arch::X86, R_386_32, Field, UINT32_MAX - 2, 0, 0)),
            "");
  EXPECT_EQ(read32le(Field.data()), 3u);
  auto Unsupported = relocationWidth(Arch::X86, R_386_GOT32);
  ASSERT_FALSE(bool(Unsupported));
  llvm::consumeError(Unsupported.takeError());
}

class LinuxPerCPUExecution : public LinuxKernelExecution {};

TEST_P(LinuxPerCPUExecution, DataAddressArithmeticDoesNotExposePreviousPage) {
  const std::string Fields =
      R"(,"symbol":"compute_address","import_data":{"external_data":{"size":4096,"bytes_hex":"2a"}})";
  auto Scene = create("address-IMM.ko", Fields + R"(,"arguments":[0])");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto Stop = llvm::cantFail(Scene->Run->run());
  ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
  auto Snapshot = report(*Scene);
  const auto &O = *Snapshot.getAsObject();
  auto *Imports = O.getObject("declared_imports");
  ASSERT_TRUE(Imports);
  auto *Data = Imports->getObject("external_data");
  ASSERT_TRUE(Data);
  uint64_t Address = 0;
  ASSERT_FALSE(
      Data->getString("address").value_or("").getAsInteger(0, Address));
  EXPECT_EQ(O.getString("return_value"), "0x" + llvm::utohexstr(Address - 1));
  for (unsigned Mode : {2u, 3u}) {
    auto Next = create("address-IMM.ko", Fields + R"(,"arguments":[)" +
                                             std::to_string(Mode) + "]");
    ASSERT_TRUE(bool(Next)) << llvm::toString(Next.takeError());
    auto End = llvm::cantFail(Next->Run->run());
    ASSERT_EQ(End.Reason, Reason::Completed) << End.Diagnostic;
    auto Result = report(*Next);
    EXPECT_EQ(Result.getAsObject()->getString("return_value"),
              "0x" + llvm::utohexstr(Mode == 2 ? 42 : Address - 4096));
  }
  auto Read = create("address-IMM.ko", Fields + R"(,"arguments":[1])");
  ASSERT_TRUE(bool(Read)) << llvm::toString(Read.takeError());
  EXPECT_EQ(llvm::cantFail(Read->Run->run()).State, ExecutionRunState::Failed);
  for (auto Fixture :
       {"address-LOAD.ko", "address-DATA.ko", "address-FAR.ko"}) {
    auto Bad = create(Fixture, Fields);
    ASSERT_FALSE(bool(Bad)) << Fixture;
    EXPECT_NE(llvm::toString(Bad.takeError()).find("exceeds object"),
              std::string::npos)
        << Fixture;
  }
}

TEST_P(LinuxPerCPUExecution, StaticCallTailKeyPreservesItsFlag) {
  auto Scene = create(
      "static_call.ko",
      R"(,"symbol":"read_tail_key","import_kinds":{"__SCT__sample":"function"})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto Stop = llvm::cantFail(Scene->Run->run());
  ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
  auto Snapshot = report(*Scene);
  auto &O = *Snapshot.getAsObject();
  auto *Imports = O.getObject("declared_imports");
  ASSERT_TRUE(Imports);
  auto *Target = Imports->getObject("__SCT__sample");
  ASSERT_TRUE(Target);
  uint64_t Address = 0;
  ASSERT_FALSE(
      Target->getString("address").value_or("").getAsInteger(0, Address));
  EXPECT_EQ(Address & 3, 0u);
  EXPECT_EQ(O.getString("return_value"), "0x" + llvm::utohexstr(Address + 1));
  ASSERT_TRUE(O.getObject("kernel_calls"));
  EXPECT_TRUE(O.getObject("kernel_calls")->empty());
}

TEST_P(LinuxPerCPUExecution,
       IndirectCallsAndTailTransfersKeepGuestFlagsAndStack) {
  auto Scene = create("thunks.ko", R"(,"symbol":"call_registers")");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto E = llvm::cantFail(Scene->Run->run());
  ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
  auto Snapshot = report(*Scene);
  const auto *O = Snapshot.getAsObject();
  ASSERT_TRUE(O && O->getObject("kernel_calls"));
  auto *Calls = O->getObject("kernel_calls");
  EXPECT_EQ(O->getString("return_value"), "0xF");
  EXPECT_EQ(Calls->size(), 15u);
  EXPECT_EQ(Calls->getString("__x86_indirect_thunk_rax"), "0x1");
  EXPECT_EQ(Calls->getString("__x86_indirect_thunk_r11"), "0x2");
  auto Bad = create("thunks.ko", R"(,"symbol":"unknown_register")");
  ASSERT_TRUE(bool(Bad)) << llvm::toString(Bad.takeError());
  auto Error = llvm::cantFail(Bad->Run->run());
  EXPECT_EQ(Error.State, ExecutionRunState::Failed);
  EXPECT_NE(Error.Diagnostic.find("__x86_indirect_thunk_r16"),
            std::string::npos);
}

TEST_P(LinuxPerCPUExecution, BothImagesUseTheInitialCPUAndPrivateWrites) {
  for (const bool Module : {false, true}) {
    SCOPED_TRACE(Module);
    auto Scene =
        Module
            ? create(
                  "percpu.ko",
                  R"(,"kernel_id":"provider","symbol":"add_ticks","arguments":[7])")
            : create("percpu.elf", R"(,"symbol":"add_ticks","arguments":[7])");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    const auto Owner = Module ? "provider" : "kernel";
    auto Target =
        llvm::cantFail(R.modules().lookupExport(Owner, "kernel_ticks"));
    ASSERT_TRUE(Target);
    EXPECT_EQ(Target->Kind, modules::SymbolKind::Data);
    ASSERT_EQ(Target->Address, 0xffffffff81001040ULL);
    EXPECT_EQ(llvm::cantFail(R.modules().lookupSymbol(Owner, "kernel_ticks")),
              Target->Address);
    auto Unmapped = R.readMemory(64, 8);
    ASSERT_FALSE(bool(Unmapped));
    llvm::consumeError(Unmapped.takeError());
    EXPECT_EQ(word(R, Target->Address), 35u);
    auto E = llvm::cantFail(R.run());
    ASSERT_EQ(E.Reason, Reason::Completed) << E.Diagnostic;
    EXPECT_EQ(word(R, Target->Address), 42u);
    auto Snapshot = report(*Scene);
    const auto *O = Snapshot.getAsObject();
    EXPECT_EQ(O->getString("per_cpu_base"), "0xFFFFFFFF81001000");
    EXPECT_EQ(O->getString("per_cpu_size"), "0x48");
    EXPECT_EQ(O->getString("return_value"), "0x2A");
    if (Module) {
      EXPECT_EQ(O->getString("bound_symbols"), "0x1");
      EXPECT_EQ(O->getString("checked_versions"), "0x1");
    }
  }
}

std::vector<Profile> profilesFor(GuestArchitecture ISA) {
  std::vector<Profile> Matching;
  for (auto P : Profiles)
    if (P.ISA == ISA)
      Matching.push_back(P);
  return Matching;
}
INSTANTIATE_TEST_SUITE_P(Backends, LinuxPerCPUExecution,
                         testing::ValuesIn(profilesFor(GuestArchitecture::X64)),
                         [](const auto &Info) { return Info.param.Name; });

TEST_P(LinuxPerCPUExecution, StandaloneGSContextIsPrivateAndPersists) {
  for (unsigned Repeat = 0; Repeat < 2; ++Repeat) {
    auto Scene = create(
        "thunks.ko",
        R"(,"symbol":"next_cpu_counter","per_cpu":{"size":4096,"bytes_hex":"000000000000000029"})",
        R"({"pause_stages":["loaded"]})");
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto Loaded = llvm::cantFail(R.run());
    ASSERT_EQ(Loaded.Stage, "loaded") << Loaded.Diagnostic;
    auto Snapshot = report(*Scene);
    const auto &O = *Snapshot.getAsObject();
    EXPECT_EQ(O.getString("per_cpu_source"), "declared");
    EXPECT_EQ(O.getString("per_cpu_size"), "0x1000");
    EXPECT_FALSE(O.get("current_task_base"));
    uint64_t Base = 0;
    ASSERT_FALSE(
        O.getString("per_cpu_base").value_or("").getAsInteger(0, Base));
    auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
    EXPECT_TRUE(llvm::cantFail(Space->canAccess(Base, PageSize, Read | Write)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Base, 1, Execute)));
    EXPECT_FALSE(
        llvm::cantFail(Space->canAccess(Base, 1, Read | UserAccessible)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Base - 1, 1, Read)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Base + PageSize, 1, Read)));
    EXPECT_EQ(word(R, Base + 8), 41u);
    GuestInvocationRequest Call;
    Call.Entry = symbol(R, "next_cpu_counter");
    Call.ABI = ABI;
    ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
    auto Nested = llvm::cantFail(R.run());
    ASSERT_TRUE(Nested.Invocation) << Nested.Diagnostic;
    EXPECT_EQ(Nested.Invocation->Value, 42u);
    ASSERT_EQ(llvm::toString(R.resume()), "");
    auto Result = llvm::cantFail(R.run());
    ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
    EXPECT_EQ(word(R, Base + 8), 43u);
  }
}

TEST_P(LinuxKernelExecution, PerCPUImportsShareDeclaredBytes) {
  for (uint64_t Offset : {0U, 8U, 0x14020U, 0x45ff8U}) {
    SCOPED_TRACE(Offset);
    std::string Fields =
        R"(,"symbol":"add_ticks","arguments":[7],"per_cpu":{"size":286720,"bytes_hex":"230000000000000029"},"import_data":{"kernel_ticks":{"size":8,"per_cpu_offset":)" +
        std::to_string(Offset) + "}}";
    if (!X64)
      Fields +=
          R"(,"current_task":{"size":65536,"bytes_hex":"1200"},"shadow_call_stack":true)";
    auto Scene = create("percpu.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto &R = *Scene->Run;
    auto Result = llvm::cantFail(R.run());
    ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
    auto Snapshot = report(*Scene);
    auto &O = *Snapshot.getAsObject();
    ASSERT_TRUE(O.getObject("declared_imports"));
    auto *Row = O.getObject("declared_imports")->getObject("kernel_ticks");
    ASSERT_TRUE(Row);
    EXPECT_EQ(Row->getString("kind"), "per_cpu");
    EXPECT_EQ(Row->getString("size"), "0x8");
    EXPECT_EQ(Row->getBoolean("writable"), true);
    uint64_t Base = 0, Address = 0, Relative = 0;
    ASSERT_FALSE(
        O.getString("per_cpu_base").value_or("").getAsInteger(0, Base));
    ASSERT_FALSE(
        Row->getString("address").value_or("").getAsInteger(0, Address));
    ASSERT_FALSE(Row->getString("per_cpu_offset")
                     .value_or("")
                     .getAsInteger(0, Relative));
    EXPECT_EQ(Relative, Offset);
    EXPECT_EQ(Address, Base + Offset);
    if (!X64) {
      EXPECT_EQ(O.getString("initial_per_cpu_offset"),
                O.getString("per_cpu_base"));
      uint64_t Task = 0;
      ASSERT_FALSE(
          O.getString("current_task_base").value_or("").getAsInteger(0, Task));
      EXPECT_LT(Task + 65536, Base);
      EXPECT_EQ(word(R, Task), 18u);
    }
    EXPECT_EQ(word(R, Address), Offset == 0 ? 42u : Offset == 8 ? 48u : 7u);
    EXPECT_EQ(word(R, Base), Offset == 0 ? 42u : 35u);
    EXPECT_EQ(word(R, Base + 8), Offset == 8 ? 48u : 41u);
  }
}

TEST_P(LinuxKernelExecution, RejectsInvalidPerCPUImportRanges) {
  for (auto Item :
       {R"({"per_cpu_offset":4096,"size":8})",
        R"({"per_cpu_offset":4089,"size":8})",
        R"({"per_cpu_offset":"0xffffffffffffffff","size":8})",
        R"({"per_cpu_offset":0,"size":0})",
        R"({"per_cpu_offset":0,"size":4097})",
        R"({"per_cpu_offset":-1,"size":8})", R"({"per_cpu_offset":8})",
        R"({"per_cpu_offset":0,"size":8,"writable":false})",
        R"({"per_cpu_offset":0,"size":8,"bytes_hex":"01"})"}) {
    SCOPED_TRACE(Item);
    auto Bad = create(
        "percpu.ko",
        std::string(
            R"(,"per_cpu":{"size":4096},"import_data":{"kernel_ticks":)") +
            Item + "}");
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
  auto Missing = create(
      "percpu.ko",
      R"(,"import_data":{"kernel_ticks":{"per_cpu_offset":0,"size":8}})");
  ASSERT_FALSE(bool(Missing));
  EXPECT_NE(llvm::toString(Missing.takeError()).find("requires per_cpu"),
            std::string::npos);
}

TEST_P(LinuxPerCPUExecution, ExplicitGSDoesNotShadowALinkedKernel) {
  for (auto [File, Extra] :
       {std::pair{"percpu.elf", ""},
        std::pair{"percpu.ko", R"(,"kernel_id":"provider")"}}) {
    auto Bad = create(File, std::string(R"(,"per_cpu":{"size":4096})") + Extra);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("without kernel_id"),
              std::string::npos);
  }
  for (auto Invalid : {"true", "{}", R"({"size":7})", R"({"size":1052672})",
                       R"({"size":4096,"bytes_hex":"ga"})"}) {
    auto Bad = create("thunks.ko", std::string(R"(,"per_cpu":)") + Invalid);
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
  }
}

TEST_P(LinuxPerCPUExecution, RejectsArmOnlyState) {
  for (auto Fields :
       {R"(,"shadow_call_stack":true)", R"(,"current_task":{"size":4096})",
        R"(,"per_cpu_offset":0)"}) {
    auto Scene = create("O2.ko", Fields);
    ASSERT_FALSE(bool(Scene));
    EXPECT_NE(llvm::toString(Scene.takeError()).find("arm64"),
              std::string::npos);
  }
}

class LinuxArmTaskExecution : public LinuxKernelExecution {};

TEST_P(LinuxArmTaskExecution, PerCPUOffsetSelectsLinkedData) {
  constexpr struct {
    const char *Fields, *Offset;
    unsigned First;
  } Cases[] = {
      {"", "0x0", 51},
      {R"(,"per_cpu_offset":8)", "0x8", 92},
      {R"(,"per_cpu_offset":"0xfffffffffffffff8")", "0xFFFFFFFFFFFFFFF8", 42}};
  for (auto Fixture : {"O0.ko", "O2.ko"}) {
    SCOPED_TRACE(Fixture);
    for (auto [Fields, Offset, First] : Cases) {
      SCOPED_TRACE(Offset);
      auto Scene = create(
          Fixture,
          std::string(Fields) +
              R"(,"symbol":"guest_next_cpu_value","current_task":{"size":4096})",
          R"({"pause_stages":["loaded"],"instruction_quantum":1})");
      ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
      auto &R = *Scene->Run;
      ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
      auto Snapshot = report(*Scene);
      const auto *O = Snapshot.getAsObject();
      EXPECT_EQ(O->getString("initial_per_cpu_offset"), Offset);
      EXPECT_FALSE(O->get("per_cpu_base"));
      GuestInvocationRequest Call;
      Call.ABI = ABI;
      Call.Entry = symbol(R, "guest_next_cpu_value");
      ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
      auto Nested = llvm::cantFail(R.run());
      ASSERT_TRUE(Nested.Invocation) << Nested.Diagnostic;
      EXPECT_EQ(Nested.Invocation->Value, First);
      ASSERT_EQ(llvm::toString(R.resume()), "");
      auto Stop = llvm::cantFail(R.run());
      ASSERT_EQ(Stop.Reason, Reason::Completed) << Stop.Diagnostic;
      EXPECT_EQ(report(*Scene).getAsObject()->getString("return_value"),
                "0x" + llvm::utohexstr(First + 1));
    }
  }
}

TEST_P(LinuxArmTaskExecution, TaskPersistsAcrossSeparateShadowStacks) {
  auto Scene = create(
      "O2.ko",
      R"(,"symbol":"guest_current","current_task":{"size":4096,"bytes_hex":"000000000000000029"},"shadow_call_stack":true)",
      R"({"pause_stages":["loaded"],"instruction_quantum":1})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  auto Loaded = llvm::cantFail(R.run());
  ASSERT_EQ(Loaded.Stage, "loaded") << Loaded.Diagnostic;
  auto Snapshot = report(*Scene);
  const auto *O = Snapshot.getAsObject();
  ASSERT_TRUE(O);
  auto Base = [&](const char *Field) {
    uint64_t V = 0;
    EXPECT_FALSE(O->getString(Field).value_or("").getAsInteger(0, V));
    return V;
  };
  const auto Task = Base("current_task_base");
  const auto Outer = Base("shadow_stack_base");
  const auto Inner = Base("invocation_shadow_stack_base");
  EXPECT_EQ(Base("current_task_size"), PageSize);
  EXPECT_EQ(Base("shadow_stack_size"), PageSize);
  EXPECT_NE(Outer, Inner);
  auto Space = llvm::cantFail(Scene->ResolveSpace("kernel"));
  for (auto Address : {Task, Inner, Outer}) {
    EXPECT_TRUE(
        llvm::cantFail(Space->canAccess(Address, PageSize, Read | Write)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Address, 1, Execute)));
    EXPECT_FALSE(
        llvm::cantFail(Space->canAccess(Address, 1, Read | UserAccessible)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Address - 1, 1, Read)));
    EXPECT_FALSE(llvm::cantFail(Space->canAccess(Address + PageSize, 1, Read)));
  }
  EXPECT_EQ(word(R, Task + 8), 41u);
  GuestInvocationRequest Call;
  Call.Entry = symbol(R, "guest_current");
  Call.ABI = ABI;
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Nested = llvm::cantFail(R.run());
  ASSERT_TRUE(Nested.Invocation) << Nested.Diagnostic;
  EXPECT_EQ(Nested.Invocation->Value, 42u);
  EXPECT_EQ(Nested.Invocation->Instructions, 8u);
  EXPECT_EQ(word(R, Inner), CallReturnPC);
  EXPECT_EQ(word(R, Outer), 0u);
  ASSERT_EQ(llvm::toString(R.resume()), "");
  auto Result = llvm::cantFail(R.run());
  ASSERT_EQ(Result.Reason, Reason::Completed) << Result.Diagnostic;
  EXPECT_EQ(word(R, Task + 8), 43u);
  EXPECT_EQ(word(R, Outer), ReturnPC);
  EXPECT_EQ(word(R, Inner), CallReturnPC);
  EXPECT_EQ(llvm::cantFail(R.inspect()).Instructions, 16u);
}

TEST_P(LinuxArmTaskExecution, RejectsInvalidOrUnbalancedState) {
  for (auto Fields :
       {R"(,"per_cpu":{"size":4096},"per_cpu_offset":0)",
        R"(,"per_cpu_offset":true)",
        R"(,"per_cpu_offset":"0x10000000000000000")", R"(,"current_task":true)",
        R"(,"current_task":{})", R"(,"current_task":{"size":1})",
        R"(,"current_task":{"size":0})", R"(,"current_task":{"size":69632})",
        R"(,"current_task":{"size":4096,"bytes_hex":"1"})",
        R"(,"current_task":{"size":4096,"bytes_hex":"gg"})",
        R"(,"current_task":{"size":4096,"offset":1})",
        R"(,"shadow_call_stack":1)",
        R"(,"shadow_call_stack":true,"memory_limit":143360)"}) {
    auto Bad = create("O2.ko", Fields);
    ASSERT_FALSE(bool(Bad)) << Fields;
    llvm::consumeError(Bad.takeError());
  }
  for (auto [Fields, Message] :
       {std::pair{R"(,"symbol":"guest_current","shadow_call_stack":true)",
                  "checked execution"},
        std::pair{
            R"(,"symbol":"guest_task_write","current_task":{"size":4096})",
            "checked execution"},
        std::pair{
            R"(,"symbol":"guest_shadow_underflow","shadow_call_stack":true)",
            "unmapped"},
        std::pair{
            R"(,"symbol":"guest_shadow_unbalanced","shadow_call_stack":true)",
            "unbalanced shadow stack"}}) {
    auto Scene = create("O2.ko", Fields);
    ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
    auto Stop = llvm::cantFail(Scene->Run->run());
    EXPECT_EQ(Stop.State, ExecutionRunState::Failed) << Fields;
    EXPECT_NE(Stop.Diagnostic.find(Message), std::string::npos)
        << Stop.Diagnostic;
    EXPECT_FALSE(report(*Scene).getAsObject()->get("return_value"));
  }
  auto Scene = create("O2.ko", R"(,"shadow_call_stack":true)",
                      R"({"pause_stages":["loaded"]})");
  ASSERT_TRUE(bool(Scene)) << llvm::toString(Scene.takeError());
  auto &R = *Scene->Run;
  ASSERT_EQ(llvm::cantFail(R.run()).Stage, "loaded");
  GuestInvocationRequest Call;
  Call.ABI = ABI;
  Call.Entry = symbol(R, "guest_shadow_unbalanced");
  ASSERT_EQ(llvm::toString(R.invoke(Call)), "");
  auto Stop = llvm::cantFail(R.run());
  EXPECT_EQ(Stop.State, ExecutionRunState::Failed);
  EXPECT_NE(Stop.Diagnostic.find("unbalanced shadow stack"), std::string::npos);
}

INSTANTIATE_TEST_SUITE_P(
    Backends, LinuxArmTaskExecution,
    testing::ValuesIn(profilesFor(GuestArchitecture::AArch64)),
    [](const auto &Info) { return Info.param.Name; });

TEST(LinuxKernelMapping, FlatArm64SeparatesAnalysisAndGuestAddresses) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  Image.Base = 0;
  auto &Text = Image.addSegment(".text", 0, 5 * PageSize);
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.FileSz = Text.Size;
  Text.Data.resize(Text.FileSz);
  write64le(Text.Data.data() + 16, 0x8000);
  write64le(Text.Data.data() + 24, 12);
  write32le(Text.Data.data() + 56, 0x644d5241);
  write32le(Text.Data.data() + 0x3040, 0xd65f03c0);
  Image.Raw.assign(Text.Data.begin(), Text.Data.end());
  auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
  Meta->ReadOnlyData = {0x2000, 0x3000};
  Image.AArch64LinuxKernel = Meta;
  for (uint64_t Linked : {0ULL, 0xffffffc080000000ULL}) {
    SCOPED_TRACE(Linked);
    Meta->LinkedTextBase = Linked;
    auto Plan = mapKernelImage(Image, Text.Size);
    ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
    const auto Guest = Linked ? Linked : Arm64GuestBase;
    EXPECT_EQ(Plan->Image.Base, Guest);
    EXPECT_EQ(Plan->Size, Text.Size);
    ASSERT_EQ(Plan->Image.Regions.size(), 3u);
    EXPECT_EQ(Plan->Image.Regions[1].Address, Guest + 0x2000);
    EXPECT_EQ(Plan->Image.Regions[1].Permissions, Read);
    EXPECT_EQ(read32le(Plan->Image.Regions[2].Bytes.data() + 64), 0xd65f03c0u);
    const auto &Layout = static_cast<const KernelLayout &>(*Plan->RuntimeData);
    EXPECT_EQ(Layout.AnalysisBase, 0u);
    EXPECT_EQ(Layout.KernelPageSize, 16384u);
    EXPECT_FALSE(Layout.executable(0x3040));
    EXPECT_FALSE(Layout.executable(Guest + 0x2040));
    EXPECT_TRUE(Layout.executable(Guest + 0x3040));
    modules::ModuleSymbol Symbol{"callable", 0x3040, 4};
    EXPECT_EQ(llvm::cantFail(Layout.resolveSymbol("callable", Symbol)),
              Guest + 0x3040);
    EXPECT_EQ(Image.Base, 0u);
    EXPECT_EQ(Text.VA, 0u);
  }
  for (auto Linked : {0xffffffc080000001ULL, 0xfffffffffffff000ULL}) {
    Meta->LinkedTextBase = Linked;
    auto Bad = mapKernelImage(Image, Text.Size);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("text base"),
              std::string::npos);
  }
  Meta->LinkedTextBase = 0;
  write64le(Text.Data.data() + 24, 13);
  write64le(Image.Raw.data() + 24, 13);
  auto BigEndian = mapKernelImage(Image, Text.Size);
  ASSERT_FALSE(bool(BigEndian));
  EXPECT_NE(llvm::toString(BigEndian.takeError()).find("little-endian"),
            std::string::npos);
}

TEST(LinuxKernelMapping, SplitsLegacyArm64EFIOnlyAtProvenBoundaries) {
  constexpr uint64_t Link = 0xffffffc000080000;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0;
  Image.Raw.assign(0x8000, 0);
  auto *H = Image.Raw.data();
  write32le(H, 0x91005a4d);
  write32le(H + 4, 0x140003ff);
  write64le(H + 8, 0x80000);
  write64le(H + 16, 0x9000);
  write32le(H + 56, 0x644d5241);
  write32le(H + 0x1000, 0xd65f03c0);
  write32le(H + 0x5800, 0xd65f03c0);
  H[0x7000] = 42;
  auto &Header = Image.addSegment("<PE headers>", 0, 0x1000);
  Header.Flags = SegmentFlags::Readable;
  Header.FileSz = Header.Size;
  Header.Data.assign(H, H + Header.FileSz);
  auto &Text = Image.addSegment(".text", 0x1000, 0x8000);
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Writable |
               SegmentFlags::Executable;
  Text.FileOff = 0x1000;
  Text.FileSz = 0x7000;
  Text.Data.assign(H + Text.FileOff, H + Image.Raw.size());
  auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
  Meta->LinkedTextBase = Link;
  // The init boundary itself need not be a published text label.
  Meta->EmbeddedTextStarts = {0x1000, 0x2000, 0x5040, 0x5800};
  Meta->ReadOnlyData = {0x3000, 0x4000};
  Meta->LinkerAddresses[0x5000].Name = "_sinittext";
  Meta->LinkerAddresses[0x5804].Name = "_einittext";
  Meta->LinkerAddresses[0x7000].Name = "init_thread_union";
  Meta->EmbeddedData.emplace_back(0x7000, 0x1000);
  Image.AArch64LinuxKernel = Meta;

  auto Plan = mapKernelImage(Image, 0x9000);
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  const auto &Regions = Plan->Image.Regions;
  ASSERT_EQ(Regions.size(), 6u);
  const uint64_t Starts[] = {0, 0x1000, 0x3000, 0x5000, 0x6000, 0x7000};
  const unsigned Flags[] = {Read,           Read | Execute, Read,
                            Read | Execute, Read,           Read | Write};
  for (size_t I = 0; I < Regions.size(); ++I) {
    EXPECT_EQ(Regions[I].Address, Link + Starts[I]);
    EXPECT_EQ(Regions[I].Permissions, Flags[I]);
  }
  ASSERT_EQ(Regions.back().Bytes.size(), 0x2000u);
  EXPECT_EQ(Regions.back().Bytes[0], 42u);
  EXPECT_EQ(Regions.back().Bytes[0x1000], 0u);
  const auto &Layout = static_cast<const KernelLayout &>(*Plan->RuntimeData);
  EXPECT_TRUE(Layout.executable(Link + 0x1000));
  EXPECT_TRUE(Layout.executable(Link + 0x5800));
  EXPECT_FALSE(Layout.executable(Link + 0x5800, 8));
  for (auto Offset : {0, 0x3000, 0x4000, 0x5804, 0x6000, 0x7000, 0x8000})
    EXPECT_FALSE(Layout.executable(Link + Offset));

  auto Reject = [&] {
    auto Bad = mapKernelImage(Image, 0x9000);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("writable executable"),
              std::string::npos);
  };
  H[4] ^= 1;
  Reject();
  H[4] ^= 1;
  ++Text.FileOff;
  Reject();
  --Text.FileOff;
  Meta->ReadOnlyData.second = 0x5004;
  Reject();
  Meta->ReadOnlyData.second = 0x4000;
  Meta->LinkerAddresses[0x6000].Name = "_einittext";
  Reject();
  Meta->LinkerAddresses.erase(0x6000);
  Meta->EmbeddedTextStarts.push_back(0x7000);
  Reject();
  Meta->EmbeddedTextStarts.pop_back();
  Meta->EmbeddedTextStarts = {0x1000, 0x2000, 0x6000};
  Reject();
  Meta->EmbeddedTextStarts = {0x1000, 0x2000, 0x5000};
  Meta->EmbeddedData.front().second += 1;
  Reject();
  Meta->EmbeddedData.front().second -= 1;
  Meta->LinkerAddresses.erase(0x7000);
  Reject();
}

TEST(LinuxKernelMapping,
     LegacyBootSeparatesPointersVersionValuesAndPackedData) {
  constexpr uint64_t Link = 0xffffff8008080000;
  constexpr uint64_t Table = 0x6000;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  Image.Base = 0;
  Image.Raw.assign(0x9000, 0);
  auto *H = Image.Raw.data();
  write32le(H, 0x14001400); // b _sinittext
  write64le(H + 8, 0x80000);
  write64le(H + 16, Image.Raw.size());
  write32le(H + 56, 0x644d5241);
  std::copy_n("alpha\0zeta", 11, H + 0x3030);
  auto &S = Image.addSegment("Image", 0, Image.Raw.size());
  S.FileSz = S.Size;
  S.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
  Meta->LinkedTextBase = Link;
  Meta->ReadOnlyData = {0x3000, 0x4000};
  Meta->EmbeddedTextStarts = {0x1100, 0x5040};
  Meta->LinkerAddresses[0x1000].Name = "_stext";
  Meta->LinkerAddresses[0x2000].Name = "__hyp_text_end";
  Meta->LinkerAddresses[0x5000].Name = "_sinittext";
  Meta->LinkerAddresses[0x5800].Name = "_einittext";
  Meta->EmbeddedData = {{0x7000, 0x1000}, {0x8000, 17}};
  linux_arm64::KernelSymbols Symbols;
  Symbols.LegacyBoot = AArch64LinuxLegacyBoot{0x2000, 0x7000};
  Meta->EmbeddedTextNames =
      std::make_shared<linux_arm64::KernelTextNames>(Symbols);
  Meta->ExportBoundaries = {
      {"__start___ksymtab", 0x3000},     {"__stop___ksymtab", 0x3010},
      {"__start___ksymtab_gpl", 0x3010}, {"__stop___ksymtab_gpl", 0x3020},
      {"__start___kcrctab", 0x3020},     {"__stop___kcrctab", 0x3028},
      {"__start___kcrctab_gpl", 0x3028}, {"__stop___kcrctab_gpl", 0x3030}};
  Image.AArch64LinuxKernel = Meta;
  Meta->BootRelocations = {Table, 9 * 24};
  const auto Record = [&](unsigned I, uint64_t Offset, uint64_t Value) {
    auto *At = H + Table + I * 24;
    write64le(At, Link + Offset);
    write64le(At + 8, R_AARCH64_RELATIVE);
    write64le(At + 16, Value);
  };
  Record(0, 0x2000, Link - 0x80000);
  Record(1, 0x3000, Link + 0x1100);
  Record(2, 0x3008, Link + 0x3030);
  Record(3, 0x3010, Link + 0x8000);
  Record(4, 0x3018, Link + 0x3036);
  Record(5, 0x3028, 0xffffffff);
  Record(6, 0x3020, 9);
  Record(7, 0x8001, Link + 0x1100);
  Record(8, 0x8009, Link + 0x2000);
  const auto Map = [&](uint64_t Available = 0x9000) {
    S.Data.assign(Image.Raw.begin(), Image.Raw.end());
    return mapKernelImage(Image, Available);
  };
  auto Plan = Map();
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  const auto &Layout = static_cast<const KernelLayout &>(*Plan->RuntimeData);
  EXPECT_EQ(Layout.Relocations, 9u);
  EXPECT_TRUE(Layout.executable(Link + 0x1100));
  EXPECT_FALSE(Layout.executable(Link + 0x2004));
  EXPECT_FALSE(Layout.executable(Link + 0x8000));
  const auto &Regions = Plan->Image.Regions;
  ASSERT_EQ(Regions.size(), 6u);
  EXPECT_EQ(Regions.front().Permissions, Read);
  EXPECT_EQ(read64le(Regions[1].Bytes.data() + 0x1000), Link - 0x80000);
  EXPECT_EQ(read64le(Regions[2].Bytes.data() + 0x20), 9u);
  EXPECT_EQ(read64le(Regions[2].Bytes.data() + 0x28), 0xffffffffu);
  EXPECT_EQ(Regions.back().Permissions, Read | Write);
  EXPECT_EQ(read64le(Regions.back().Bytes.data() + 0x1001), Link + 0x1100);
  EXPECT_EQ(read64le(Regions.back().Bytes.data() + 0x1009), Link + 0x2000);
  EXPECT_EQ(read64le(S.Data.data() + 0x8001), 0u);
  const auto Reject = [&] {
    auto Bad = Map();
    ASSERT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
    EXPECT_EQ(read64le(S.Data.data() + 0x8001), 0u);
  };
  // The final page-directory pages are part of the boot allocation,
  // even if the raw file stops at the end of the data segment.
  write64le(H + 16, 0xc000);
  Record(8, 0x8009, Link + 0xb000);
  Reject(); // boot size exceeds the available RAM
  auto Extended = Map(0xc000);
  ASSERT_TRUE(bool(Extended)) << llvm::toString(Extended.takeError());
  EXPECT_EQ(Extended->Image.MappedBytes, 0xc000u);
  const auto &Tail = Extended->Image.Regions.back();
  EXPECT_EQ(Tail.Permissions, Read | Write);
  ASSERT_EQ(Tail.Bytes.size(), 0x5000u);
  EXPECT_EQ(read64le(Tail.Bytes.data() + 0x1009), Link + 0xb000);
  EXPECT_EQ(read64le(Tail.Bytes.data() + 0x4000), 0u);
  const auto &Full = static_cast<const KernelLayout &>(*Extended->RuntimeData);
  EXPECT_TRUE(Full.range(Link + 0xbfff));
  EXPECT_FALSE(Full.executable(Link + 0xb000));
  EXPECT_FALSE(Full.range(Link + 0xc000));
  Meta->BootEnd = 0xb000;
  auto Conflict = Map(0xc000);
  ASSERT_FALSE(bool(Conflict));
  llvm::consumeError(Conflict.takeError());
  Meta->BootEnd = 0;
  write64le(H + 16, 0x8000);
  Record(8, 0x8009, Link + 0x2000);
  Reject();
  write64le(H + 16, 0x9000);
  Meta->BootRelocations.second = 0;
  Reject();
  Meta->BootRelocations.second = 9 * 24;
  Record(0, 0x2000, Link - 0x1000);
  Reject();
  Record(0, 0x2008, Link);
  Reject();
  Record(0, 0x2000, Link - 0x80000);
  Record(8, 0x8009, 9);
  Reject();
  Record(8, 0x8009, Link - 0x80000);
  Reject();
  Record(8, 0x800a, Link);
  Reject();
  Record(8, 0x1001, Link);
  Reject();
  Record(7, 0x8001, 0);
  Record(8, 0x8008, 0);
  Reject();
  Record(8, 0x8009, Link);
  Meta->EmbeddedData.pop_back();
  Reject();
  Meta->EmbeddedData.emplace_back(0x8000, 17);
  write32le(H, 0x14000400);
  Reject();
}

TEST(LinuxKernelMapping, Arm64BootRelaUsesPrivateDataAndRejectsConflicts) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  Image.Base = 0;
  auto &Text = Image.addSegment(".text", 0, 5 * PageSize);
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.FileSz = Text.Size;
  Text.Data.resize(Text.FileSz);
  constexpr uint64_t Link = 0xffff800008000000;
  constexpr uint64_t Table = 0x2200;
  auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
  Meta->LinkedTextBase = Link;
  Meta->ReadOnlyData = {0x2000, 0x3000};
  Meta->BootRelocations = {Table, 72};
  Image.AArch64LinuxKernel = Meta;
  auto *Bytes = Text.Data.data();
  auto Record = [&](size_t Index, uint64_t Field, uint64_t Info,
                    uint64_t Value) {
    auto *At = Bytes + Table + Index * 24;
    write64le(At, Field);
    write64le(At + 8, Info);
    write64le(At + 16, Value);
  };
  Record(0, Link + 0x3040, R_AARCH64_RELATIVE, Link + 0x1050);
  Record(1, Link + 0x2110, R_AARCH64_RELATIVE, Link + 0x5000);
  Record(2, Link + 0x3048, R_AARCH64_ABS64, 0);
  write64le(Bytes + 0x2110, Link + 0x5000);
  write32le(Bytes + 0x3048, 0xd65f03c0);
  auto Plan = mapKernelImage(Image, Text.Size);
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  const auto &Layout = static_cast<const KernelLayout &>(*Plan->RuntimeData);
  EXPECT_EQ(Layout.Relocations, 2u);
  ASSERT_EQ(Plan->Image.Regions.size(), 3u);
  const auto *Guest = Plan->Image.Regions[2].Bytes.data();
  EXPECT_EQ(read64le(Guest + 0x40), Link + 0x1050);
  EXPECT_EQ(read32le(Guest + 0x48), 0xd65f03c0u);
  EXPECT_EQ(read64le(Bytes + 0x3040), 0u);
  EXPECT_TRUE(Layout.executable(Link + 0x303c, 4));
  EXPECT_FALSE(Layout.executable(Link + 0x303c, 8));
  EXPECT_FALSE(Layout.executable(Link + 0x3040, 4));
  EXPECT_FALSE(Layout.executable(Link + 0x3044, 4));
  EXPECT_TRUE(Layout.executable(Link + 0x3048, 4));
  // With a zero slide, a null addend produces an actual null slot.
  Record(2, Link + 0x3050, R_AARCH64_RELATIVE, 0);
  auto Null = mapKernelImage(Image, Text.Size);
  ASSERT_TRUE(bool(Null)) << llvm::toString(Null.takeError());
  const auto &NullLayout =
      static_cast<const KernelLayout &>(*Null->RuntimeData);
  EXPECT_EQ(NullLayout.Relocations, 3u);
  EXPECT_FALSE(NullLayout.executable(Link + 0x3050, 4));
  EXPECT_EQ(read64le(Null->Image.Regions[2].Bytes.data() + 0x50), 0u);
  auto Reject = [&]() {
    auto Bad = mapKernelImage(Image, Text.Size);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("relocation"),
              std::string::npos);
    EXPECT_EQ(read64le(Bytes + 0x3040), 0u);
  };
  for (auto Offset : {0x3040u, 0x3048u, 0x3041u, 0x2200u, 0x5000u}) {
    SCOPED_TRACE(Offset);
    Record(2, Link + Offset, R_AARCH64_RELATIVE, Link + 0x1050);
    Reject();
  }
  Record(2, Link + 0x3050, R_AARCH64_RELATIVE, Link + 0x5001);
  Reject();
  Record(2, Link + 0x3050, R_AARCH64_RELATIVE, 8);
  Reject();
  Record(2, Link + 0x3048, R_AARCH64_RELATIVE, 0);
  Reject();
  Record(2, Link + 0x3050, (1ULL << 32) | R_AARCH64_RELATIVE, Link);
  Reject();
  Meta->BootRelocations.second = 47;
  Reject();
  Meta->BootRelocations = {Text.Size - 16, 24};
  Reject();
  Meta->BootRelocations = {Table, 48};
  Meta->LinkedTextBase.reset();
  Reject();
}

TEST(LinuxKernelMapping, RequiresASeparatePhysicalRangeForZeroBasedPerCPU) {
#ifndef NEVERD_KERNEL_FIXTURE_DIR
  GTEST_SKIP() << "kernel fixtures unavailable";
#else
  auto Image = ELFLoader().load(
      std::filesystem::path(NEVERD_KERNEL_FIXTURE_DIR) / "X64-percpu.elf");
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto Exports = linuxKernelExports(*Image);
  ASSERT_EQ(Exports.size(), 1u);
  EXPECT_EQ(Exports[0].Address, 64u);
  auto Plan = mapKernelImage(*Image, 3 * PageSize);
  ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
  ASSERT_EQ(Plan->Image.Regions.size(), 3u);
  EXPECT_EQ(Plan->Image.MappedBytes, 3 * PageSize);
  EXPECT_EQ(Plan->Image.Regions[1].Permissions, Read | Write);
  const auto &Layout = static_cast<const KernelLayout &>(*Plan->RuntimeData);
  EXPECT_FALSE(Layout.range(64));
  EXPECT_FALSE(Layout.executable(0xffffffff81001040ULL));
  KernelProviders Provider;
  EXPECT_FALSE(Provider.append(Arch::X64, *Plan));
  ASSERT_TRUE(Provider.Exports.contains("kernel_ticks"));
  EXPECT_EQ(Provider.Exports.find("kernel_ticks")->second.Address, 64u);
  for (auto Physical : {0x100000, 0x101002, 0x102000, 0x104000}) {
    SCOPED_TRACE(Physical);
    auto Bytes = llvm::toStringRef(Image->Raw).str();
    const auto At = Image->ELFMetadata->ProgramHeaderFileOffset +
                    Image->ELFMetadata->ProgramHeaderEntrySize;
    write64le(Bytes.data() + At + offsetof(Elf64_Phdr, p_paddr), Physical);
    auto Conflict = ELFLoader().loadBuffer({Bytes, "overlap"});
    ASSERT_TRUE(bool(Conflict)) << llvm::toString(Conflict.takeError());
    auto Bad = mapKernelImage(*Conflict, 3 * PageSize);
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("per-CPU load range"),
              std::string::npos);
  }
#endif
}

TEST(LinuxKernelMapping, SeparatesMixedSegments) {
#ifndef NEVERD_KERNEL_FIXTURE_DIR
  GTEST_SKIP() << "kernel fixtures unavailable";
#else
  auto Image = ELFLoader().load(
      std::filesystem::path(NEVERD_KERNEL_FIXTURE_DIR) / "X64-linked.elf");
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->Segments.size(), 2u);
  const auto RW = SegmentFlags::Readable | SegmentFlags::Writable;
  const auto Base = Image->Segments[0].VA;
  for (auto Flags : {RW | SegmentFlags::Executable, RW}) {
    Image->Segments[0].Flags = Flags;
    auto Plan = mapKernelImage(*Image, 8192);
    ASSERT_TRUE(bool(Plan)) << llvm::toString(Plan.takeError());
    EXPECT_EQ(Plan->Image.Base, Base);
    ASSERT_EQ(Plan->Image.Regions.size(), 2u);
    EXPECT_EQ(Plan->Image.Regions[0].Permissions, Read | Execute);
    EXPECT_EQ(Plan->Image.Regions[1].Permissions, Read | Write);
    const auto &Layout = static_cast<const KernelLayout &>(*Plan->RuntimeData);
    EXPECT_TRUE(Layout.executable(Base));
    EXPECT_FALSE(Layout.executable(0));
    EXPECT_FALSE(Layout.executable(Base + 4096));
    for (const auto &S : Image->Sections)
      if (S.Name == "__ex_table")
        EXPECT_FALSE(Layout.executable(S.VA));
  }
  for (auto &S : Image->Sections)
    if (S.Name == ".text")
      ++S.FileOff;
  auto Bad = mapKernelImage(*Image, 8192);
  ASSERT_FALSE(bool(Bad));
  EXPECT_NE(llvm::toString(Bad.takeError()).find("disagrees"),
            std::string::npos);
#endif
}

TEST(LinuxKernelRelocation, RejectsWrongOpcodesSignedOverflowAndForeignKinds) {
  uint8_t Field[4]{};
  EXPECT_NE(llvm::toString(relocate(Arch::AArch64, R_AARCH64_CALL26, Field,
                                    0x4000, 0x5000, 0)),
            "");
  write32le(Field, 0x94000000);
  EXPECT_NE(llvm::toString(relocate(Arch::AArch64, R_AARCH64_CALL26, Field,
                                    0x4000, 0x8004000, 0)),
            "");
  EXPECT_EQ(llvm::toString(relocate(Arch::AArch64, R_AARCH64_CALL26, Field,
                                    0x4000, 0x3ffc, 0)),
            "");
  EXPECT_EQ(read32le(Field), 0x97ffffffu);
  write32le(Field, 0);
  EXPECT_NE(llvm::toString(
                relocate(Arch::X64, R_X86_64_32S, Field, 0, 0x80000000, 0)),
            "");
  EXPECT_EQ(llvm::toString(relocate(Arch::X64, R_X86_64_32S, Field, 0,
                                    0xffffffff80000000ULL, 0)),
            "");
  EXPECT_EQ(read32le(Field), 0x80000000u);
  EXPECT_NE(llvm::toString(
                relocate(Arch::X64, R_X86_64_PC32, Field, 0x1000, 0x1100, -4)),
            "");
  auto Unsupported = relocationWidth(Arch::X64, R_AARCH64_CALL26);
  ASSERT_FALSE(bool(Unsupported));
  llvm::consumeError(Unsupported.takeError());
}
} // namespace
} // namespace neverd::emulation
