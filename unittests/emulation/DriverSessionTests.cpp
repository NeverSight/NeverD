//===- DriverSessionTests.cpp - Original bounded-driver fixtures ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Original bounded-driver fixtures.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"
#include "os/windows/driver/DriverImage.h"
#include "os/windows/kernel/WindowsKernelLayout.h"

#include "neverd/emulation/CPU.h"
#include "neverd/emulation/DriverSession.h"
#include "neverd/emulation/ProcessObserver.h"

#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace neverd::emulation {
namespace {
std::filesystem::path fixture(const char *Name) {
  return std::filesystem::path(NEVERD_DRIVER_FIXTURES) /
         (std::string(Name) + ".sys");
}

const DriverAPIEvent *findCall(const DriverResult &Result, const char *Name) {
  auto Found =
      std::find_if(Result.Calls.begin(), Result.Calls.end(),
                   [&](const auto &Call) { return Call.Name == Name; });
  return Found == Result.Calls.end() ? nullptr : &*Found;
}

TEST(DriverSession, DirectRejectsUnobservableScenarioOptionsBeforeLoading) {
  for (unsigned Mode = 0; Mode != 4; ++Mode) {
    SCOPED_TRACE(Mode);
    DriverOptions Options;
    Options.Contract = ExecutionContract::DirectDriverX64;
    Options.TraceMemoryWrites = false;
    const char *Expected = nullptr;
    if (Mode == 0) {
      Options.Scheduling = DriverScheduling{1, 1};
      Expected = "instruction-driven scheduling";
    } else if (Mode == 1) {
      Options.TraceMemoryWrites = true;
      Expected = "trace_memory_writes=false";
    } else if (Mode == 2) {
      Options.CPUID = {{0, std::nullopt, {0, 0, 0, 0}}};
      Expected = "cannot apply scenario cpuid";
    } else {
      Options.StackBase = 0xffff800000100000ULL;
      Expected = "requires the profile stack base";
    }
    auto Result = emulateDriver("missing-direct-driver.sys", Options);
    ASSERT_FALSE(bool(Result));
    EXPECT_NE(llvm::toString(Result.takeError()).find(Expected),
              std::string::npos);
  }
}

TEST(DriverSession, RejectsPendingInitializationBeforeDeliveringScenario) {
  DriverOptions Options;
  Options.Requests.push_back({DriverRequestKind::Create});
  Options.Unload = true;
  auto Result = emulateDriver(fixture("pendingentry"), Options);
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::ModelError);
  EXPECT_EQ(Result->NTStatus, 0x103u);
  EXPECT_TRUE(Result->Requests.empty());
  EXPECT_FALSE(Result->UnloadCompleted);
  EXPECT_NE(Result->Diagnostic.find("DriverEntry must return STATUS_SUCCESS"),
            std::string::npos);
}

TEST(DriverEmulation, ReturnsSuccessAndObservesDriverObjectWrites) {
  auto Result = emulateDriver(fixture("success"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::Returned) << Result->Diagnostic;
  ASSERT_TRUE(Result->NTStatus);
  EXPECT_EQ(*Result->NTStatus, 0u);
  EXPECT_GT(Result->Instructions, 0u);
  EXPECT_EQ(Result->ImageBase, 0x180000000ULL);
  EXPECT_NE(Result->DriverObject, 0u);
  EXPECT_GE(Result->DriverUnload, Result->ImageBase);
  EXPECT_GE(Result->MajorFunctions[0], Result->ImageBase);
  EXPECT_FALSE(Result->Writes.empty());
}

TEST(DriverEmulation, PreservesFailingNTStatusAsNormalReturn) {
  auto Result = emulateDriver(fixture("failure"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::Returned) << Result->Diagnostic;
  ASSERT_TRUE(Result->NTStatus);
  EXPECT_EQ(*Result->NTStatus, 0xc0000001u);
}

TEST(DriverEmulation, UnsupportedImportStopsWithoutInventingSuccess) {
  auto Result = emulateDriver(fixture("unknown"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::UnsupportedAPI)
      << Result->Diagnostic;
  EXPECT_FALSE(Result->NTStatus);
  EXPECT_NE(Result->Diagnostic.find("NeverDUnsupportedFixtureAPI"),
            std::string::npos);
}

TEST(DriverEmulation, InvalidGuestMemoryStopsWithObservations) {
  auto Result = emulateDriver(fixture("fault"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::MemoryFault) << Result->Diagnostic;
  EXPECT_GT(Result->Instructions, 0u);
  EXPECT_FALSE(Result->NTStatus);
  ASSERT_TRUE(Result->Fault);
  EXPECT_EQ(Result->Fault->Kind, "unmapped_memory");
  EXPECT_EQ(Result->Fault->Address, 0x12345000ULL);
  EXPECT_EQ(Result->Fault->Size, 8u);
  EXPECT_EQ(Result->Fault->Access, "write");
  EXPECT_EQ(Result->Fault->PC, Result->PC);
}

TEST(DriverEmulation, SectionWriteProtectionIsEnforced) {
  auto Result = emulateDriver(fixture("readonly"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::MemoryFault) << Result->Diagnostic;
  EXPECT_FALSE(Result->NTStatus);
}

TEST(DriverEmulation, UnknownCPUEnvironmentDoesNotSilentlyExecuteCLI) {
  auto Result = emulateDriver(fixture("privileged"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::UnsupportedInstruction)
      << Result->Diagnostic;
  EXPECT_FALSE(Result->NTStatus);
}

TEST(DriverEmulation, ReadingOpaqueDriverSectionStopsInsteadOfInventingState) {
  auto Result = emulateDriver(fixture("opaque"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::ModelError) << Result->Diagnostic;
  EXPECT_FALSE(Result->NTStatus);
}

TEST(DriverEmulation, StackPivotIntoDriverObjectStopsBeforeAPIDispatch) {
  auto Result = emulateDriver(fixture("opaqueargument"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::ModelError) << Result->Diagnostic;
  EXPECT_NE(
      Result->Diagnostic.find("stack pointer exceeds the invocation stack"),
      std::string::npos);
  EXPECT_FALSE(Result->Fault);
  EXPECT_TRUE(Result->Calls.empty());
}

TEST(DriverEmulation, CurrentThreadReadUsesTheActiveExecutionIdentity) {
  auto Result = emulateDriver(fixture("gs"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::Returned) << Result->Diagnostic;
  EXPECT_EQ(Result->NTStatus, 0u);
}

TEST(DriverEmulation, KernelAPIPointersUseCheckedGuestMemory) {
  auto Result = emulateDriver(fixture("apifault"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::MemoryFault) << Result->Diagnostic;
  EXPECT_FALSE(Result->NTStatus);
}

TEST(DriverEmulation, InfiniteLoopExhaustsExactInstructionBudget) {
  DriverOptions Options;
  Options.InstructionLimit = 50;
  auto Result = emulateDriver(fixture("loop"), Options);
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::InstructionLimit)
      << Result->Diagnostic;
  EXPECT_EQ(Result->Instructions, 50u);
  EXPECT_FALSE(Result->NTStatus);
}

TEST(DriverEmulation, ModelsStringsPoolAndDeviceCreation) {
  auto Result = emulateDriver(fixture("devices"));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  ASSERT_EQ(Result->Stop, DriverStopReason::Returned) << Result->Diagnostic;
  ASSERT_TRUE(Result->NTStatus);
  EXPECT_EQ(*Result->NTStatus, 0u);
  ASSERT_EQ(Result->Devices.size(), 1u);
  EXPECT_EQ(Result->Devices[0].Name, "\\Device\\NeverDTest");
  EXPECT_EQ(Result->Devices[0].Type, 0x22u);
  EXPECT_NE(Result->Devices[0].Address, 0u);
  EXPECT_NE(Result->Devices[0].Extension, 0u);
  EXPECT_GE(Result->DriverUnload, Result->ImageBase);
  EXPECT_EQ(Result->MajorFunctions[0], Result->MajorFunctions[14]);
  EXPECT_GE(Result->MajorFunctions[14], Result->ImageBase);
  EXPECT_NE(findCall(*Result, "RtlInitUnicodeString"), nullptr);
  EXPECT_NE(findCall(*Result, "ExFreePoolWithTag"), nullptr);
  EXPECT_NE(findCall(*Result, "IoCreateSymbolicLink"), nullptr);
  const auto *Allocation = findCall(*Result, "ExAllocatePoolWithTag");
  ASSERT_NE(Allocation, nullptr);
  ASSERT_TRUE(Allocation->Result);
  EXPECT_NE(*Allocation->Result, 0u);
  EXPECT_TRUE(std::any_of(Result->Writes.begin(), Result->Writes.end(),
                          [&](const auto &Write) {
                            return Write.Address == *Allocation->Result &&
                                   Write.Value == 0x1122334455667788ULL;
                          }));
}

TEST(DriverEmulation, ObservationBudgetStopsExecution) {
  DriverOptions Options;
  Options.EventLimit = 1;
  auto Result = emulateDriver(fixture("devices"), Options);
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::EventLimit) << Result->Diagnostic;
  EXPECT_FALSE(Result->NTStatus);
}

TEST(DriverEmulation, WallClockDeadlineStopsWithNoInstructionBudgetExhaustion) {
  DriverOptions Options;
  Options.InstructionLimit = UINT64_MAX;
  Options.EventLimit = 1000000;
  Options.TimeoutMilliseconds = 1;
  auto Result = emulateDriver(fixture("loop"), Options);
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::Timeout) << Result->Diagnostic;
  EXPECT_LT(Result->Instructions, Options.InstructionLimit);
  EXPECT_FALSE(Result->NTStatus);
}

TEST(DriverEmulation, InvalidResourceLimitsAreRequestErrors) {
  for (unsigned Case = 0; Case < 7; ++Case) {
    SCOPED_TRACE(Case);
    DriverOptions Options;
    switch (Case) {
    case 0:
      Options.InstructionLimit = 0;
      break;
    case 1:
      Options.MemoryLimit = 0;
      break;
    case 2:
      Options.EventLimit = 0;
      break;
    case 3:
      Options.TimeoutMilliseconds = 0;
      break;
    case 4:
      Options.MemoryLimit = UINT64_MAX;
      break;
    case 5:
      Options.EventLimit = UINT64_MAX;
      break;
    case 6:
      Options.TimeoutMilliseconds = UINT64_MAX;
      break;
    }
    auto Result = emulateDriver(fixture("success"), Options);
    ASSERT_FALSE(static_cast<bool>(Result));
    EXPECT_FALSE(llvm::toString(Result.takeError()).empty());
  }
}

TEST(DriverEmulation, RegistryServiceNameCannotInjectAPath) {
  DriverOptions Options;
  Options.ServiceName = "..\\OtherService";
  auto Result = emulateDriver(fixture("success"), Options);
  ASSERT_FALSE(static_cast<bool>(Result));
  EXPECT_NE(llvm::toString(Result.takeError()).find("service name"),
            std::string::npos);
}

TEST(DriverEmulation, MemoryBudgetIncludesStackAndKernelEnvironment) {
  DriverOptions Options;
  Options.MemoryLimit = 1024 * 1024;
  auto Result = emulateDriver(fixture("success"), Options);
  ASSERT_FALSE(static_cast<bool>(Result));
  EXPECT_NE(llvm::toString(Result.takeError()).find("memory limit"),
            std::string::npos);
}

class DriverStackObserver final : public ProcessObserver {
public:
  std::optional<ProcessStackView> EntryStack;
  std::optional<uint64_t> EntrySP;

  llvm::Expected<std::vector<ExecutionWatch>>
  started(ProcessView &Process) override {
    EntryStack = Process.stack();
    auto SP = Process.readRegister(CPURegister::X64SP);
    if (!SP)
      return SP.takeError();
    EntrySP = (*SP)[0];
    return std::vector<ExecutionWatch>{};
  }

  llvm::Expected<std::optional<std::vector<ExecutionWatch>>>
  watched(ProcessView &, uint64_t) override {
    return std::nullopt;
  }
};

class DriverStackConfiguration
    : public testing::TestWithParam<ExecutionBackendKind> {};

TEST_P(DriverStackConfiguration, HighCanonicalStackExecutesSameEntry) {
  DriverOptions Options;
  Options.Backend = GetParam();
  Options.Contract = ExecutionContract::CheckedX64;
  auto Backend = createExecutionBackend(Options.Backend, Options.Contract,
                                        Options.MemoryLimit);
  if (!Backend) {
    auto Error = Backend.takeError();
    const bool Unavailable = Error.isA<BackendUnavailableError>();
    const auto Reason = llvm::toString(std::move(Error));
    if (Unavailable)
      GTEST_SKIP() << Reason;
    FAIL() << Reason;
  }
  Backend->CPU.reset();

  for (const char *Name : {"success", "devices", "gs"}) {
    SCOPED_TRACE(Name);
    const auto Path = fixture(Name);
    DriverStackObserver DefaultObserver;
    auto Default = observeDriver(Path, Options, DefaultObserver);
    ASSERT_TRUE(bool(Default)) << llvm::toString(Default.takeError());
    ASSERT_EQ(Default->Stop, DriverStopReason::Returned) << Default->Diagnostic;
    ASSERT_TRUE(DefaultObserver.EntryStack);
    ASSERT_TRUE(DefaultObserver.EntrySP);
    EXPECT_EQ(DefaultObserver.EntryStack->Base, profile::StackBase);
    EXPECT_GE(*DefaultObserver.EntrySP, profile::StackBase);
    EXPECT_LT(*DefaultObserver.EntrySP,
              profile::StackBase + profile::StackSize);

    Options.StackBase = 0xffff800000100000ULL;
    DriverStackObserver HighObserver;
    auto High = observeDriver(Path, Options, HighObserver);
    ASSERT_TRUE(bool(High)) << llvm::toString(High.takeError());
    ASSERT_EQ(High->Stop, DriverStopReason::Returned) << High->Diagnostic;
    ASSERT_TRUE(HighObserver.EntryStack);
    ASSERT_TRUE(HighObserver.EntrySP);
    EXPECT_EQ(HighObserver.EntryStack->Base, Options.StackBase);
    EXPECT_EQ(HighObserver.EntryStack->Size, profile::StackSize);
    EXPECT_GE(*HighObserver.EntrySP, Options.StackBase);
    EXPECT_LT(*HighObserver.EntrySP, Options.StackBase + profile::StackSize);
    EXPECT_EQ(*HighObserver.EntrySP - Options.StackBase,
              *DefaultObserver.EntrySP - profile::StackBase);
    EXPECT_EQ(High->NTStatus, Default->NTStatus);
    EXPECT_EQ(High->Instructions, Default->Instructions);
    EXPECT_EQ(High->Calls.size(), Default->Calls.size());
    EXPECT_EQ(High->Devices.size(), Default->Devices.size());
    Options.StackBase = profile::StackBase;
  }
}

INSTANTIATE_TEST_SUITE_P(
    Backends, DriverStackConfiguration,
    testing::Values(ExecutionBackendKind::Unicorn, ExecutionBackendKind::KVM,
                    ExecutionBackendKind::WHP, ExecutionBackendKind::HVF),
    [](const testing::TestParamInfo<ExecutionBackendKind> &Info) {
      return std::string(executionBackendName(Info.param));
    });

TEST(DriverEmulation, InvalidCustomStackFailsBeforeImageLoading) {
  for (uint64_t StackBase : {uint64_t(0), profile::StackBase + 1,
                             profile::CanonicalKernelMin - profile::PageSize,
                             UINT64_MAX - profile::StackSize + 1}) {
    DriverOptions Options;
    Options.StackBase = StackBase;
    auto Run = emulateDriver("absent-stack-driver.sys", Options);
    ASSERT_FALSE(bool(Run));
    EXPECT_NE(llvm::toString(Run.takeError()).find("stack_base"),
              std::string::npos);
  }
}

TEST(DriverEmulation, ImageCannotOverlapCustomStack) {
  DriverOptions Options;
  Options.StackBase = 0xffff800000100000ULL;
  Options.LoadAddress = Options.StackBase;
  auto Run = emulateDriver(fixture("success"), Options);
  ASSERT_FALSE(bool(Run));
  EXPECT_NE(llvm::toString(Run.takeError()).find("reserved emulation memory"),
            std::string::npos);
  auto Invalid =
      loadDriverImage(fixture("success"), Options.MemoryLimit, 0, UINT64_MAX);
  ASSERT_FALSE(bool(Invalid));
  EXPECT_NE(llvm::toString(Invalid.takeError()).find("invalid primary stack"),
            std::string::npos);
}

class DriverImageValidation : public ::testing::Test {
protected:
  std::vector<uint8_t> Bytes;
  std::unique_ptr<llvm::object::COFFObjectFile> Object;
  std::filesystem::path Directory;

  void SetUp() override {
    auto Buffer = llvm::MemoryBuffer::getFile(fixture("devices").string());
    ASSERT_TRUE(static_cast<bool>(Buffer));
    const auto Data = (*Buffer)->getBuffer();
    Bytes.assign(Data.bytes_begin(), Data.bytes_end());
    llvm::MemoryBufferRef Reference(
        llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                        Bytes.size()),
        "driver-image-test");
    auto Parsed = llvm::object::COFFObjectFile::create(Reference);
    ASSERT_TRUE(static_cast<bool>(Parsed))
        << llvm::toString(Parsed.takeError());
    Object = std::move(*Parsed);
    llvm::SmallString<128> Temporary;
    ASSERT_FALSE(
        llvm::sys::fs::createUniqueDirectory("neverd-driver-test", Temporary));
    Directory = Temporary.str().str();
  }

  void TearDown() override {
    std::error_code Ignored;
    std::filesystem::remove_all(Directory, Ignored);
  }

  size_t offset(const void *Address) const {
    return static_cast<const uint8_t *>(Address) - Bytes.data();
  }

  void put16(const void *Address, uint16_t Value) {
    llvm::support::endian::write16le(Bytes.data() + offset(Address), Value);
  }

  void put32(const void *Address, uint32_t Value) {
    llvm::support::endian::write32le(Bytes.data() + offset(Address), Value);
  }

  void put64(const void *Address, uint64_t Value) {
    llvm::support::endian::write64le(Bytes.data() + offset(Address), Value);
  }

  std::filesystem::path writeModified() {
    const auto Path = Directory / "invalid.sys";
    std::ofstream Output(Path, std::ios::binary);
    Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
    Output.close();
    EXPECT_TRUE(Output);
    return Path;
  }

  void replaceEntry(llvm::ArrayRef<uint8_t> Code) {
    uintptr_t Entry = 0;
    auto Error = Object->getRvaPtr(
        Object->getPE32PlusHeader()->AddressOfEntryPoint, Entry);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    const auto Offset = offset(reinterpret_cast<const void *>(Entry));
    ASSERT_LE(Offset + Code.size(), Bytes.size());
    std::copy(Code.begin(), Code.end(), Bytes.begin() + Offset);
  }

  // Append a real DIR64 block to existing file padding, leaving all original
  // imports and code intact. The target is the first eight bytes of that data
  // section; at the preferred base the loader must not alter those bytes.
  struct RelocationFixture {
    size_t BlockOffset;
    uint64_t TargetAddress;
    std::array<uint8_t, 8> TargetBytes;
  };

  std::optional<RelocationFixture> addBaseRelocation() {
    const auto *Directory =
        Object->getDataDirectory(llvm::COFF::BASE_RELOCATION_TABLE);
    if (!Directory)
      return std::nullopt;
    for (const auto &Reference : Object->sections()) {
      const auto *Section = Object->getCOFFSection(Reference);
      const uint64_t Offset =
          (uint64_t(Section->VirtualSize) + 3) & ~uint64_t(3);
      if ((Section->Characteristics & llvm::COFF::IMAGE_SCN_MEM_EXECUTE) ||
          Section->VirtualSize < 8 || Offset + 12 > Section->SizeOfRawData)
        continue;
      const size_t Raw = Section->PointerToRawData;
      const size_t Block = Raw + Offset;
      const uint32_t RVA = Section->VirtualAddress;
      llvm::support::endian::write32le(Bytes.data() + Block, RVA & ~4095u);
      llvm::support::endian::write32le(Bytes.data() + Block + 4, 12);
      llvm::support::endian::write16le(
          Bytes.data() + Block + 8,
          (llvm::COFF::IMAGE_REL_BASED_DIR64 << 12) | (RVA & 4095));
      llvm::support::endian::write16le(Bytes.data() + Block + 10, 0);
      put32(&Section->VirtualSize, Offset + 12);
      put32(&Directory->RelativeVirtualAddress, RVA + Offset);
      put32(&Directory->Size, 12);
      put16(&Object->getCOFFHeader()->Characteristics,
            Object->getCharacteristics() &
                ~llvm::COFF::IMAGE_FILE_RELOCS_STRIPPED);
      RelocationFixture Result{Block, Object->getImageBase() + RVA, {}};
      std::copy_n(Bytes.begin() + Raw, 8, Result.TargetBytes.begin());
      return Result;
    }
    return std::nullopt;
  }

  void rejects() {
    const auto Path = writeModified();
    auto Image = loadDriverImage(Path, 64 * 1024 * 1024);
    ASSERT_FALSE(static_cast<bool>(Image));
    const std::string Message = llvm::toString(Image.takeError());
    EXPECT_FALSE(Message.empty());
  }
};

TEST_F(DriverImageValidation, CurrentThreadComparisonsPreserveFlagsAndBudget) {
  // MOV rax,gs:[0x188]; CMP rax,gs:[0x188]; SETNE al; MOVZX eax,al; RET.
  const std::array<uint8_t, 25> Code = {
      0x65, 0x48, 0x8b, 0x04, 0x25, 0x88, 0x01, 0x00, 0x00,
      0x65, 0x48, 0x3b, 0x04, 0x25, 0x88, 0x01, 0x00, 0x00,
      0x0f, 0x95, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3};
  replaceEntry(Code);
  const auto Path = writeModified();
  auto Result = emulateDriver(Path);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::Returned) << Result->Diagnostic;
  EXPECT_EQ(Result->NTStatus, 0u);
  EXPECT_EQ(Result->Instructions, 5u);

  DriverOptions Options;
  Options.InstructionLimit = 1;
  Result = emulateDriver(Path, Options);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::InstructionLimit);
  EXPECT_EQ(Result->Instructions, 1u);
}

TEST_F(DriverImageValidation, PrivateProcessorViewRejectsOrdinaryAddressReads) {
  // First admit the GS field, then attempt an ordinary absolute address read.
  std::array<uint8_t, 20> Code = {0x65, 0x48, 0x8b, 0x04, 0x25, 0x88, 0x01,
                                  0x00, 0x00, 0x48, 0xa1, 0,    0,    0,
                                  0,    0,    0,    0,    0,    0xc3};
  llvm::support::endian::write64le(Code.data() + 11,
                                   profile::ProcessorEnvironmentBase +
                                       windows::GSCurrentThreadOffset);
  replaceEntry(Code);
  auto Result = emulateDriver(writeModified());
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::ModelError) << Result->Diagnostic;
  EXPECT_NE(Result->Diagnostic.find("processor view"), std::string::npos);
  EXPECT_EQ(Result->Instructions, 2u);
  EXPECT_FALSE(Result->NTStatus);
}

TEST_F(DriverImageValidation, UnknownProcessorFieldRemainsUnsupported) {
  // The neighboring field is not part of the declared current-thread view.
  std::array<uint8_t, 10> Code = {0x65, 0x48, 0x8b, 0x04, 0x25,
                                  0,    0,    0,    0,    0xc3};
  llvm::support::endian::write32le(
      Code.data() + 5, windows::GSCurrentThreadOffset + profile::PointerSize);
  replaceEntry(Code);
  auto Result = emulateDriver(writeModified());
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::UnsupportedInstruction);
  EXPECT_EQ(Result->Instructions, 0u);
  EXPECT_FALSE(Result->NTStatus);
}

TEST_F(DriverImageValidation,
       UndefinedDoubleShiftRetainsItsReasonBeforeScenarioDispatch) {
  // shrd ax, dx, 17 has an undefined destination and flags, followed by ret.
  constexpr uint8_t Code[] = {0x66, 0x0f, 0xac, 0xd0, 0x11, 0xc3};
  replaceEntry(Code);
  DriverOptions Options;
  Options.Backend = ExecutionBackendKind::Unicorn;
  Options.Contract = ExecutionContract::CheckedX64;
  Options.Requests.push_back({DriverRequestKind::Create});
  Options.Unload = true;
  auto Result = emulateDriver(writeModified(), Options);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::UnsupportedInstruction);
  EXPECT_EQ(Result->Instructions, 1u);
  EXPECT_FALSE(Result->NTStatus);
  EXPECT_TRUE(Result->Calls.empty());
  EXPECT_TRUE(Result->Requests.empty());
  EXPECT_FALSE(Result->UnloadCompleted);
  EXPECT_NE(Result->Diagnostic.find("double-shift count 17"),
            std::string::npos);
  EXPECT_NE(Result->Diagnostic.find("16-bit"), std::string::npos);
  EXPECT_NE(Result->Diagnostic.find("undefined"), std::string::npos);
  ASSERT_TRUE(Result->Fault);
  EXPECT_EQ(Result->Fault->Kind, "invalid_instruction");
  EXPECT_EQ(Result->Fault->PC, Result->PC);
}

TEST_F(DriverImageValidation, ExecuteOnlyCodeDoesNotRequireDataReadPermission) {
  bool Changed = false;
  for (const auto &Reference : Object->sections()) {
    const auto *Section = Object->getCOFFSection(Reference);
    if (Section->Characteristics & llvm::COFF::IMAGE_SCN_MEM_EXECUTE) {
      put32(&Section->Characteristics,
            Section->Characteristics & ~(llvm::COFF::IMAGE_SCN_MEM_READ |
                                         llvm::COFF::IMAGE_SCN_MEM_WRITE));
      Changed = true;
    }
  }
  ASSERT_TRUE(Changed);
  auto Result = emulateDriver(writeModified());
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  EXPECT_EQ(Result->Stop, DriverStopReason::Returned) << Result->Diagnostic;
  ASSERT_TRUE(Result->NTStatus);
  EXPECT_EQ(*Result->NTStatus, 0u);
  EXPECT_EQ(Result->Devices.size(), 1u);
}

TEST_F(DriverImageValidation, RejectsNonNativeSubsystem) {
  put16(&Object->getPE32PlusHeader()->Subsystem,
        llvm::COFF::IMAGE_SUBSYSTEM_WINDOWS_CUI);
  rejects();
}

TEST_F(DriverImageValidation, RejectsTruncatedRawSection) {
  Bytes.pop_back();
  rejects();
}

TEST_F(DriverImageValidation, RejectsEntryInHeaders) {
  put32(&Object->getPE32PlusHeader()->AddressOfEntryPoint, 0x100);
  rejects();
}

TEST_F(DriverImageValidation, RejectsOverlappingVirtualSections) {
  auto Section = Object->section_begin();
  const auto FirstRVA = Object->getCOFFSection(*Section)->VirtualAddress;
  ++Section;
  ASSERT_NE(Section, Object->section_end());
  put32(&Object->getCOFFSection(*Section)->VirtualAddress, FirstRVA);
  rejects();
}

TEST_F(DriverImageValidation, RejectsReservedKernelModelAddressRange) {
  put64(&Object->getPE32PlusHeader()->ImageBase, 0x70000000);
  rejects();
}

TEST_F(DriverImageValidation, RejectsReservedProcessorViewAddressRange) {
  put64(&Object->getPE32PlusHeader()->ImageBase,
        profile::ProcessorEnvironmentBase);
  rejects();
}

TEST_F(DriverImageValidation, PreferredBasePreservesDIR64TargetBytes) {
  const auto Relocation = addBaseRelocation();
  ASSERT_TRUE(Relocation);
  auto Image = loadDriverImage(writeModified(), 64 * 1024 * 1024);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (const auto &Region : Image->Regions) {
    if (Region.Address != Relocation->TargetAddress)
      continue;
    ASSERT_GE(Region.Bytes.size(), 8u);
    EXPECT_TRUE(std::equal(Relocation->TargetBytes.begin(),
                           Relocation->TargetBytes.end(),
                           Region.Bytes.begin()));
    return;
  }
  FAIL() << "relocation target region was not mapped";
}

TEST_F(DriverImageValidation, RejectsOversizedBaseRelocationBlock) {
  const auto Relocation = addBaseRelocation();
  ASSERT_TRUE(Relocation);
  llvm::support::endian::write32le(Bytes.data() + Relocation->BlockOffset + 4,
                                   0x10000000);
  rejects();
}

TEST_F(DriverImageValidation, RejectsNonX64BaseRelocationType) {
  const auto Relocation = addBaseRelocation();
  ASSERT_TRUE(Relocation);
  llvm::support::endian::write16le(Bytes.data() + Relocation->BlockOffset + 8,
                                   llvm::COFF::IMAGE_REL_BASED_HIGHLOW << 12);
  rejects();
}

TEST_F(DriverImageValidation, RejectsImportDirectoryWithoutNullDescriptor) {
  const auto *Directory = Object->getDataDirectory(llvm::COFF::IMPORT_TABLE);
  ASSERT_NE(Directory, nullptr);
  ASSERT_NE(uint32_t(Directory->RelativeVirtualAddress), 0u);
  put32(&Directory->Size,
        sizeof(llvm::object::coff_import_directory_table_entry));
  rejects();
}

TEST_F(DriverImageValidation, RejectsUnmappedImportLookupWithoutIteratingIt) {
  const auto *Directory = Object->getDataDirectory(llvm::COFF::IMPORT_TABLE);
  ASSERT_NE(Directory, nullptr);
  uintptr_t Address = 0;
  auto Error = Object->getRvaPtr(Directory->RelativeVirtualAddress, Address);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  const auto *Descriptor =
      reinterpret_cast<const llvm::object::coff_import_directory_table_entry *>(
          Address);
  put32(&Descriptor->ImportLookupTableRVA, 0xfffff000);
  rejects();
}

TEST_F(DriverImageValidation, RejectsNonKernelImportProvider) {
  const auto *Directory = Object->getDataDirectory(llvm::COFF::IMPORT_TABLE);
  ASSERT_NE(Directory, nullptr);
  uintptr_t Address = 0;
  auto Error = Object->getRvaPtr(Directory->RelativeVirtualAddress, Address);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  const auto *Descriptor =
      reinterpret_cast<const llvm::object::coff_import_directory_table_entry *>(
          Address);
  Error = Object->getRvaPtr(Descriptor->NameRVA, Address);
  ASSERT_FALSE(static_cast<bool>(Error)) << llvm::toString(std::move(Error));
  ASSERT_EQ(std::string(reinterpret_cast<const char *>(Address)),
            "ntoskrnl.exe");
  const char OtherProvider[] = "user32xx.dll";
  std::copy_n(OtherProvider, sizeof(OtherProvider),
              Bytes.data() + offset(reinterpret_cast<const void *>(Address)));
  rejects();
}

TEST_F(DriverImageValidation, ReservesEveryKernelImportModuleSpan) {
  const auto *Header = Object->getPE32PlusHeader();
  for (unsigned I = 0; I < profile::KernelModuleCount; ++I) {
    const uint64_t Base =
        profile::KernelModuleBase + I * profile::KernelModuleStride;
    for (const uint64_t Address :
         {Base, Base + profile::KernelModuleStride - 0x10000}) {
      SCOPED_TRACE(Address);
      put64(&Header->ImageBase, Address);
      auto Image = loadDriverImage(writeModified(), 64 * 1024 * 1024);
      ASSERT_FALSE(bool(Image));
      EXPECT_NE(llvm::toString(Image.takeError()).find("reserved"),
                std::string::npos);
    }
  }
  put64(&Header->ImageBase,
        profile::KernelModuleBase +
            profile::KernelModuleCount * profile::KernelModuleStride);
  auto Image = loadDriverImage(writeModified(), 64 * 1024 * 1024);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
}

class DriverImportProvider
    : public DriverImageValidation,
      public testing::WithParamInterface<ExecutionBackendKind> {
protected:
  void replaceProvider(llvm::StringRef Module) {
    const auto *Table = Object->getDataDirectory(llvm::COFF::IMPORT_TABLE);
    ASSERT_NE(Table, nullptr);
    uintptr_t Address = 0;
    auto Error = Object->getRvaPtr(Table->RelativeVirtualAddress, Address);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    const auto *Descriptor = reinterpret_cast<
        const llvm::object::coff_import_directory_table_entry *>(Address);
    Error = Object->getRvaPtr(Descriptor->NameRVA, Address);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    ASSERT_EQ(std::string(reinterpret_cast<const char *>(Address)),
              "ntoskrnl.exe");
    const auto At = offset(reinterpret_cast<const void *>(Address));
    ASSERT_LT(Module.size(), sizeof("ntoskrnl.exe"));
    std::fill_n(Bytes.begin() + At, sizeof("ntoskrnl.exe"), 0);
    std::copy(Module.begin(), Module.end(), Bytes.begin() + At);
  }

  void requireBackend() {
    auto Backend = createExecutionBackend(
        GetParam(), ExecutionContract::CheckedX64, 64 * 1024 * 1024);
    if (!Backend) {
      auto Error = Backend.takeError();
      const bool Unavailable = Error.isA<BackendUnavailableError>();
      const auto Reason = llvm::toString(std::move(Error));
      if (Unavailable)
        GTEST_SKIP() << Reason;
      FAIL() << Reason;
    }
  }
};

TEST_P(DriverImportProvider, UnusedImportsDoNotRequireInventedImplementations) {
  requireBackend();
  if (HasFatalFailure() || IsSkipped())
    return;
  const auto Original = Bytes;
  for (const char *Module : {"FLTMGR.SYS", "NDIS.SYS", "NETIO.SYS"}) {
    SCOPED_TRACE(Module);
    std::copy(Original.begin(), Original.end(), Bytes.begin());
    replaceProvider(Module);
    ASSERT_FALSE(HasFatalFailure());
    // Independently authored DriverEntry: return STATUS_SUCCESS without calls.
    replaceEntry({0x31, 0xc0, 0xc3});
    DriverOptions Options;
    Options.Backend = GetParam();
    Options.Contract = ExecutionContract::CheckedX64;
    auto Result = emulateDriver(writeModified(), Options);
    ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
    EXPECT_EQ(Result->Stop, DriverStopReason::Returned) << Result->Diagnostic;
    EXPECT_EQ(Result->NTStatus, 0u);
    EXPECT_EQ(Result->Instructions, 2u);
    EXPECT_TRUE(Result->Calls.empty());
  }
}

TEST_P(DriverImportProvider, ExecutedImportsRetainProviderQualifiedRefusal) {
  requireBackend();
  if (HasFatalFailure() || IsSkipped())
    return;
  const auto Original = Bytes;
  for (const char *Module : {"FLTMGR.SYS", "NDIS.SYS", "NETIO.SYS"}) {
    SCOPED_TRACE(Module);
    std::copy(Original.begin(), Original.end(), Bytes.begin());
    replaceProvider(Module);
    ASSERT_FALSE(HasFatalFailure());
    DriverOptions Options;
    Options.Backend = GetParam();
    Options.Contract = ExecutionContract::CheckedX64;
    Options.Requests.push_back({DriverRequestKind::Create});
    Options.Unload = true;
    auto Result = emulateDriver(writeModified(), Options);
    ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
    EXPECT_EQ(Result->Stop, DriverStopReason::UnsupportedAPI)
        << Result->Diagnostic;
    EXPECT_EQ(Result->Diagnostic,
              "unsupported import: " + llvm::StringRef(Module).lower() +
                  "!RtlInitUnicodeString");
    EXPECT_GT(Result->Instructions, 0u);
    EXPECT_FALSE(Result->NTStatus);
    EXPECT_TRUE(Result->Calls.empty());
    EXPECT_TRUE(Result->Requests.empty());
    EXPECT_FALSE(Result->UnloadCompleted);
  }
}

INSTANTIATE_TEST_SUITE_P(
    Backends, DriverImportProvider,
    testing::Values(ExecutionBackendKind::Unicorn, ExecutionBackendKind::KVM,
                    ExecutionBackendKind::WHP, ExecutionBackendKind::HVF),
    [](const testing::TestParamInfo<ExecutionBackendKind> &Info) {
      return std::string(executionBackendName(Info.param));
    });

TEST_F(DriverImageValidation, RejectsInvalidLoadConfigurationSize) {
  const auto *Directory =
      Object->getDataDirectory(llvm::COFF::LOAD_CONFIG_TABLE);
  ASSERT_NE(Directory, nullptr);
  for (const auto &Reference : Object->sections()) {
    const auto *Section = Object->getCOFFSection(Reference);
    if (Section->SizeOfRawData >= 8 &&
        !(Section->Characteristics & llvm::COFF::IMAGE_SCN_MEM_EXECUTE)) {
      // Size zero avoids requiring any cookie layout during LLVM's parse. The
      // execution profile still rejects presence of the directory itself.
      llvm::support::endian::write32le(Bytes.data() + Section->PointerToRawData,
                                       0);
      put32(&Directory->RelativeVirtualAddress, Section->VirtualAddress);
      put32(&Directory->Size, 8);
      rejects();
      return;
    }
  }
  FAIL() << "fixture needs a file-backed nonexecutable section";
}

TEST(DriverImage, MapsVirtualZeroFillAndOriginalPermissions) {
  auto Buffer = llvm::MemoryBuffer::getFile(fixture("success").string());
  ASSERT_TRUE(bool(Buffer));
  auto Object =
      llvm::object::COFFObjectFile::create((*Buffer)->getMemBufferRef());
  ASSERT_TRUE(bool(Object)) << llvm::toString(Object.takeError());
  auto Image = loadDriverImage(fixture("success"), 64 * 1024 * 1024);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Base, 0x180000000ULL);
  ASSERT_FALSE(Image->Regions.empty());
  EXPECT_EQ(Image->Regions.front().Address, Image->Base);
  EXPECT_EQ(Image->Regions.front().Permissions, 1u);
  ASSERT_EQ(Image->Regions.size(),
            size_t((*Object)->getCOFFHeader()->NumberOfSections) + 1);
  const auto HeaderSize = (*Object)->getPE32PlusHeader()->SizeOfHeaders;
  ASSERT_GE(Image->Regions.front().Bytes.size(), HeaderSize);
  EXPECT_EQ(std::memcmp(Image->Regions.front().Bytes.data(),
                        (*Buffer)->getBufferStart(), HeaderSize),
            0);
  bool HasExecutable = false;
  bool HasWritableZeroFill = false;
  for (const auto &Region : Image->Regions) {
    EXPECT_EQ(Region.Address % 4096, 0u);
    EXPECT_EQ(Region.Bytes.size() % 4096, 0u);
    HasExecutable |= (Region.Permissions & 4) != 0;
    if ((Region.Permissions & 2) &&
        std::all_of(Region.Bytes.begin(), Region.Bytes.end(),
                    [](uint8_t Byte) { return Byte == 0; }))
      HasWritableZeroFill = true;
  }
  EXPECT_TRUE(HasExecutable);
  EXPECT_TRUE(HasWritableZeroFill);
}
} // namespace
} // namespace neverd::emulation
