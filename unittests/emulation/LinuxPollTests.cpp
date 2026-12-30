//===- LinuxPollTests.cpp - Poll and epoll ownership and ABI ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Independent bitmap and stream-state checks for the shared LP64 kernel.

#include "gtest/gtest.h"
#include "os/linux/kernel/LinuxServices.h"

#include "neverd/emulation/ExecutionConfiguration.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation {
namespace {
using linux_model::ServiceKind;
constexpr uint64_t Base = 0x20000000;
template <class T> T require(llvm::Expected<T> Value) {
  if (!Value)
    llvm::report_fatal_error(Value.takeError());
  return std::move(*Value);
}
void require(llvm::Error E) {
  if (E)
    llvm::report_fatal_error(std::move(E));
}
class LinuxPoll : public testing::TestWithParam<GuestArchitecture> {
protected:
  std::optional<BackendSelection> Backend;
  ProcessOptions Options;
  ProcessResult Report{};
  linux_model::MemoryLayout Layout{0x800000000000ULL, 4096};
  std::unique_ptr<linux_model::LinuxServices> Kernel;
  ExecutionBackend &cpu() { return *Backend->CPU; }
  void SetUp() override {
    ExecutionConfiguration C;
    C.Backend = ExecutionBackendKind::Unicorn;
    C.Architecture = GetParam();
    C.Contract = GetParam() == GuestArchitecture::X64
                     ? ExecutionContract::CheckedUserX64
                     : ExecutionContract::CheckedUserAArch64;
    auto P = require(probeExecutionBackend(C));
    if (P.Availability != BackendAvailability::Available)
      GTEST_SKIP() << P.Reason;
    Backend.emplace(require(createExecutionBackend(C, 4 * 1024 * 1024)));
    require(
        cpu().addressSpace()->map(Base, 8192, Read | Write | UserAccessible));
    Options.LinuxFiles.emplace().DescriptorLimit = 16;
    Options.LinuxFiles->Files["/input"] = {1, 2};
    Options.LinuxTime.emplace().AdvanceOnIdle = true;
    Options.LinuxTime->Clocks[1] = {100, 0};
    LinuxStreamConnection C0;
    C0.Peer = {2, 0, 0x23, 0x29, 127, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
    C0.ExpectedSend = {1, 2, 3};
    C0.Receive = {7, 8};
    C0.ReceiveEOF = true;
    Options.LinuxNetwork.emplace().Connections = {C0};
    require(cpu().write(Base, C0.Peer));
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
  }
  void word(uint64_t Address, uint64_t Value) {
    uint8_t Bytes[8];
    llvm::support::endian::write64le(Bytes, Value);
    require(cpu().write(Address, Bytes));
  }
  uint64_t word(uint64_t Address) {
    uint8_t Bytes[8];
    require(cpu().read(Address, Bytes));
    return llvm::support::endian::read64le(Bytes);
  }
  std::optional<uint64_t> call(ServiceKind K, uint64_t A = 0, uint64_t B = 0,
                               uint64_t C = 0, uint64_t D = 0, uint64_t E = 0,
                               uint64_t F = 0) {
    return require(Kernel->handle(K, {0, 0, {A, B, C, D, E, F}, {}}));
  }
  std::optional<uint64_t> poll(uint64_t Address, uint64_t Count,
                               uint64_t Timeout = Base + 96,
                               linux_model::ThreadContext *Thread = nullptr) {
    const uint64_t Number = GetParam() == GuestArchitecture::X64 ? 271 : 73;
    return require(Kernel->handle(
        {0, Number, {Address, Count, Timeout, 0, 0, 0}, {}}, Thread));
  }
  void entry(unsigned Index, int32_t FD, uint16_t Events,
             uint16_t Returned = 0xa5a5) {
    word(Base + 256 + Index * 8,
         uint32_t(FD) | (uint64_t(Events) << 32) | (uint64_t(Returned) << 48));
  }
  uint16_t events(unsigned Index) { return word(Base + 256 + Index * 8) >> 48; }
  unsigned eventSize() {
    return GetParam() == GuestArchitecture::X64 ? 12 : 16;
  }
  void registration(uint32_t Events, uint64_t Data) {
    uint8_t Bytes[16]{};
    llvm::support::endian::write32le(Bytes, Events);
    llvm::support::endian::write64le(Bytes + eventSize() - 8, Data);
    require(
        cpu().write(Base + 128, llvm::ArrayRef(Bytes).take_front(eventSize())));
  }
  std::optional<uint64_t> epoll(uint64_t FD, uint64_t Output = Base + 512,
                                uint64_t Maximum = 1, uint64_t MS = 0,
                                linux_model::ThreadContext *Thread = nullptr) {
    const uint64_t Number = GetParam() == GuestArchitecture::X64 ? 281 : 22;
    return require(Kernel->handle(
        {0, Number, {FD, Output, Maximum, MS, 0, 0}, {}}, Thread));
  }
  uint64_t socket() {
    auto FD = call(ServiceKind::Socket, 2, 1, 6).value();
    EXPECT_EQ(call(ServiceKind::Connect, FD, Base, 16), 0u);
    return FD;
  }
  uint64_t file() {
    const uint8_t Name[] = {'/', 'i', 'n', 'p', 'u', 't', 0};
    require(cpu().write(Base + 32, Name));
    return call(ServiceKind::OpenAt, uint32_t(-100), Base + 32, 0).value();
  }
};

TEST_P(LinuxPoll, PerEntryResultsDuplicatesNegativeAndInvalidDescriptors) {
  ASSERT_EQ(socket(), 3u);
  entry(0, 3, 1 | 0x40);
  entry(1, 3, 4 | 0x100);
  entry(2, -1, 0xffff);
  entry(3, 99, 0);
  entry(4, 99, 0xffff);
  EXPECT_EQ(poll(Base + 256, 5), 4u);
  EXPECT_EQ(events(0), 0x41u);
  EXPECT_EQ(events(1), 0x104u);
  EXPECT_EQ(events(2), 0u);
  EXPECT_EQ(events(3), 0x20u);
  EXPECT_EQ(events(4), 0x20u);
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 128, 8), 2u);
  entry(0, 3, 1);
  EXPECT_EQ(poll(Base + 256, 1),
            1u); // EOF stays readable, without HUP invention.
  EXPECT_EQ(events(0), 1u);
}
TEST_P(LinuxPoll, RegularFilesIgnoreCursorAndUnsupportedEventBits) {
  ASSERT_EQ(file(), 3u);
  entry(0, 3, 0xffff);
  EXPECT_EQ(poll(Base + 256, 1), 1u);
  EXPECT_EQ(events(0), 0x145u);
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 128, 8), 2u);
  EXPECT_EQ(poll(Base + 256, 1), 1u);
  EXPECT_EQ(events(0), 0x145u);
}
TEST_P(LinuxPoll, ArrivalTimeoutAndRawRemainingTimespecShareVirtualClock) {
  auto &C = Options.LinuxNetwork->Connections[0];
  C.Receive.clear();
  C.ReceiveEOF = false;
  C.ReceiveEvents = {{{0x5a}, 0, 0, 7}};
  ASSERT_EQ(socket(), 3u);
  entry(0, 3, 1);
  word(Base + 104, 11);
  EXPECT_EQ(poll(Base + 256, 1), 1u);
  EXPECT_EQ(Kernel->clock().elapsed(), 7u);
  EXPECT_EQ(word(Base + 104), 4u);
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 128, 1), 1u);
  C.ReceiveQuietUntilNS = 100;
  entry(0, 3, 1);
  EXPECT_EQ(poll(Base + 256, 1), 0u);
  EXPECT_EQ(events(0), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 11u);
  EXPECT_EQ(word(Base + 104), 0u);
}
TEST_P(LinuxPoll, QuietDurationStartsAtConnectAndIsSharedByAliases) {
  auto &Connections = Options.LinuxNetwork->Connections;
  Connections[0].Receive.clear();
  Connections[0].ReceiveEOF = false;
  Connections[0].ReceiveQuietAfterConnectNS = 6'000'000'000ULL;
  Connections.resize(2, Connections.front());
  ASSERT_TRUE(Kernel->clock().advanceTo(71, Report));
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  entry(0, 4, 1);
  // Split the interval across two non-integral seconds. Both the seconds
  // and the remaining milliseconds must contribute to the deadline.
  EXPECT_EQ(call(ServiceKind::Poll, Base + 256, 1, 2999), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 2'999'000'071ULL);
  EXPECT_EQ(call(ServiceKind::ReceiveFrom, 4, Base + 128, 1, 0x40),
            uint64_t(-11)); // MSG_DONTWAIT observes the same quiet interval.
  EXPECT_EQ(call(ServiceKind::Poll, Base + 256, 1, 3001), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 6'000'000'071ULL);
  EXPECT_EQ(events(0), 0u);
  entry(0, 4, 1);
  EXPECT_FALSE(call(ServiceKind::Poll, Base + 256, 1, 1));
  EXPECT_EQ(Kernel->clock().elapsed(), 6'000'000'072ULL);
  EXPECT_EQ(Report.Diagnostic, "socket readiness has no offline observation "
                               "(TCP connection index 0, read readiness), "
                               "receive quiet through 6000000071 ns elapsed");
  EXPECT_EQ(events(0), 0xa5a5u);
  EXPECT_FALSE(call(ServiceKind::ReceiveFrom, 4, Base + 128, 1, 0x40));
  ASSERT_EQ(call(ServiceKind::Close, 4), 0u);
  ASSERT_EQ(socket(), 3u);
  entry(0, 3, 1);
  // The recycled FD gets its own six seconds, beyond 32-bit nanoseconds.
  EXPECT_EQ(call(ServiceKind::Poll, Base + 256, 1, 6000), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 12'000'000'072ULL);
  EXPECT_EQ(events(0), 0u);
  EXPECT_FALSE(call(ServiceKind::Poll, Base + 256, 1, 1));
  EXPECT_EQ(Report.Diagnostic, "socket readiness has no offline observation "
                               "(TCP connection index 1, read readiness), "
                               "receive quiet through 12000000072 ns elapsed");
}
TEST_P(LinuxPoll, AliasConsumptionAndFDReuseKeepThePendingDeadline) {
  auto &Connections = Options.LinuxNetwork->Connections;
  Connections.push_back(Connections.front());
  auto &First = Connections.front();
  First.Receive.clear();
  First.ReceiveEOF = false;
  First.ReceiveEvents = {{{0x5a}, 0, 0, 15}};
  First.ReceiveQuietAfterConnectNS = 10;
  Options.LinuxTime->NanosecondsPerInstruction = 1;
  auto &Clock = Kernel->clock();
  ASSERT_TRUE(Clock.accountInstructions(10, Report));
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);

  entry(0, 4, 1);
  word(Base + 104, 10);
  linux_model::ThreadContext Thread;
  ASSERT_FALSE(poll(Base + 256, 1, Base + 96, &Thread));
  ASSERT_TRUE(Thread.Pending);
  EXPECT_EQ(Thread.Pending->nextWake(), 15u);
  ASSERT_TRUE(Clock.accountInstructions(15, Report));
  ASSERT_TRUE(Thread.Pending->ready());

  // Another consumer wins after the readiness check. Reusing its FD must
  // neither wake the watched alias nor restart the original ten nanoseconds.
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 128, 1), 1u);
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  ASSERT_EQ(socket(), 3u);
  EXPECT_FALSE(require(Thread.Pending->resume(Report)));
  EXPECT_FALSE(Thread.Pending->ready());
  EXPECT_EQ(Thread.Pending->nextWake(), 20u);
  EXPECT_EQ(events(0), 0xa5a5u);
  EXPECT_EQ(word(Base + 104), 10u);

  ASSERT_TRUE(Clock.advanceTo(20, Report));
  ASSERT_TRUE(Thread.Pending->ready());
  EXPECT_EQ(require(Thread.Pending->resume(Report)), 0u);
  EXPECT_EQ(events(0), 0u);
  EXPECT_EQ(word(Base + 104), 0u);
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 128, 2), 2u);
  EXPECT_EQ(Clock.elapsed(), 20u);
}

TEST_P(LinuxPoll, ReconnectingToSamePeerStartsNewSendAndQuietWindows) {
  auto &Connections = Options.LinuxNetwork->Connections;
  LinuxStreamConnection Endpoint;
  Endpoint.Peer = Connections.front().Peer;
  Connections.assign(3, Endpoint);
  Connections[0].ExpectedSend = {0x11};
  Connections[0].ReceiveQuietAfterConnectNS = 10'000'000;
  Connections[1].ConnectErrno = 111;
  Connections[2].ExpectedSend = {0x22, 0x33};
  Connections[2].ReceiveQuietUntilNS = 3'000'000;

  ASSERT_EQ(socket(), 3u);
  require(cpu().write(Base + 128, Connections[0].ExpectedSend));
  ASSERT_EQ(call(ServiceKind::SendTo, 3, Base + 128, 1), 1u);
  entry(0, 3, 1);
  ASSERT_EQ(call(ServiceKind::Poll, Base + 256, 1, 1), 0u);
  EXPECT_EQ(events(0), 0u);
  ASSERT_EQ(Kernel->clock().elapsed(), 1'000'000u);
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);

  ASSERT_EQ(call(ServiceKind::Socket, 2, 1, 6), 3u);
  ASSERT_EQ(call(ServiceKind::Connect, 3, Base, 16), uint64_t(-111));
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  ASSERT_EQ(socket(), 3u);
  // The old byte no longer matches. The rejected send must leave the new
  // stream at offset zero despite reusing both the descriptor and peer.
  EXPECT_FALSE(call(ServiceKind::SendTo, 3, Base + 128, 1));
  EXPECT_EQ(Report.Diagnostic,
            "outgoing TCP bytes differ from the offline contract at "
            "stream offset 0 (buffer offset 0): expected 0x22, "
            "actual 0x11 (connection index 2)");
  require(cpu().write(Base + 128, Connections[2].ExpectedSend));
  ASSERT_EQ(call(ServiceKind::SendTo, 3, Base + 128, 2), 2u);

  // The last deadline is absolute, not relative to either successful connect.
  entry(0, 3, 1);
  ASSERT_EQ(call(ServiceKind::Poll, Base + 256, 1, 2), 0u);
  EXPECT_EQ(events(0), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 3'000'000u);
  entry(0, 3, 1);
  const uint64_t PendingEntry = word(Base + 256);
  EXPECT_FALSE(call(ServiceKind::Poll, Base + 256, 1, 1));
  EXPECT_EQ(word(Base + 256), PendingEntry);
  EXPECT_EQ(Kernel->clock().elapsed(), 3'000'001u);
  EXPECT_EQ(Report.Diagnostic,
            "socket readiness has no offline observation "
            "(TCP connection index 2, read readiness), "
            "sent bytes 2, receive quiet through 3000000 ns elapsed");
}

TEST_P(LinuxPoll, PendingPollStopsAtFirstUncoveredDescriptor) {
  auto &Connections = Options.LinuxNetwork->Connections;
  Connections.front().Receive.clear();
  Connections.front().ReceiveEOF = false;
  Connections.front().ReceiveQuietAfterConnectNS = 50;
  Connections.resize(2, Connections.front());
  Connections[0].ReceiveEvents = {{{0x5a}, 0, 0, 24}};
  Connections[1].ReceiveQuietAfterConnectNS = 7;
  ASSERT_TRUE(Kernel->clock().advanceTo(17, Report));
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(socket(), 4u);
  ASSERT_EQ(call(ServiceKind::Dup, 4), 5u);
  ASSERT_EQ(call(ServiceKind::Close, 4), 0u);

  // At the exact deadline the short interval still covers FD 5, while the
  // other socket's declared arrival wins over timeout.
  entry(0, 5, 1);
  entry(1, 3, 1);
  word(Base + 104, 7);
  ASSERT_EQ(poll(Base + 256, 2), 1u);
  EXPECT_EQ(events(0), 0u);
  EXPECT_EQ(events(1), 1u);
  ASSERT_EQ(Kernel->clock().elapsed(), 24u);
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 128, 1), 1u);

  // The first descriptor is known quiet past the wait's deadline, but the
  // second stops being covered on the very next nanosecond.
  entry(0, 3, 1);
  entry(1, 5, 1);
  word(Base + 104, 3);
  linux_model::ThreadContext Thread;
  ASSERT_FALSE(poll(Base + 256, 2, Base + 96, &Thread));
  ASSERT_TRUE(Thread.Pending);
  EXPECT_FALSE(Thread.Pending->ready());
  ASSERT_EQ(Thread.Pending->nextWake(), 25u);
  ASSERT_TRUE(Kernel->clock().advanceTo(25, Report));
  EXPECT_TRUE(Thread.Pending->ready());
  EXPECT_FALSE(require(Thread.Pending->resume(Report)));
  EXPECT_EQ(Report.Diagnostic, "socket readiness has no offline observation "
                               "(TCP connection index 1, read readiness), "
                               "receive quiet through 24 ns elapsed");
  EXPECT_EQ(events(0), 0xa5a5u);
  EXPECT_EQ(events(1), 0xa5a5u);
  EXPECT_EQ(word(Base + 104), 3u);
}

TEST_P(LinuxPoll, PendingErrorOutranksAnArrivalAndAFutureWake) {
  auto &Connections = Options.LinuxNetwork->Connections;
  Connections.front().Receive.clear();
  Connections.front().ReceiveEOF = false;
  Connections.resize(3, Connections.front());
  Connections[0].ReceiveEvents = {{{1}, 0, 0, 30}};
  Connections[1].ReceiveEvents = {{{2}, 0, 0, 7}};
  Connections[2].ReceiveQuietAfterConnectNS = 6;
  for (unsigned I = 0; I != 3; ++I) {
    ASSERT_EQ(socket(), 3u + I);
    entry(I, 3 + I, 1);
  }
  word(Base + 104, 20);
  linux_model::ThreadContext Thread;
  ASSERT_FALSE(poll(Base + 256, 3, Base + 96, &Thread));
  ASSERT_TRUE(Thread.Pending);
  EXPECT_FALSE(Thread.Pending->ready());
  EXPECT_EQ(Thread.Pending->nextWake(), 7u);

  // The second slot is readable now, but the last has no observation.
  ASSERT_TRUE(Kernel->clock().advanceTo(7, Report));
  EXPECT_TRUE(Thread.Pending->ready());
  EXPECT_FALSE(Thread.Pending->nextWake());
  EXPECT_FALSE(require(Thread.Pending->resume(Report)));
  EXPECT_EQ(Report.Diagnostic, "socket readiness has no offline observation "
                               "(TCP connection index 2, read readiness), "
                               "receive quiet through 6 ns elapsed");
  for (unsigned I = 0; I != 3; ++I)
    EXPECT_EQ(events(I), 0xa5a5u);
  EXPECT_EQ(word(Base + 104), 20u);
  EXPECT_EQ(Kernel->clock().elapsed(), 7u);
}

TEST_P(LinuxPoll, SuspendedAliasesKeepEverySlotAcrossALargeArray) {
  constexpr unsigned Count = 65;
  Options.LinuxFiles->DescriptorLimit = Count;
  auto &C = Options.LinuxNetwork->Connections.front();
  C.Receive.clear();
  C.ReceiveEOF = false;
  C.ReceiveEvents = {{{0x5a}, 0, 0, 9}};
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);
  constexpr int32_t FDs[] = {3, -1, 4, -1};
  for (unsigned I = 0; I != Count; ++I)
    entry(I, FDs[I % 4], 1);
  word(Base + 104, 15);
  linux_model::ThreadContext Thread;
  ASSERT_FALSE(poll(Base + 256, Count, Base + 96, &Thread));
  ASSERT_TRUE(Thread.Pending);
  EXPECT_EQ(Thread.Pending->nextWake(), 9u);
  ASSERT_TRUE(Kernel->clock().advanceTo(9, Report));
  EXPECT_TRUE(Thread.Pending->ready());
  for (unsigned I = 0; I != Count; ++I)
    EXPECT_EQ(events(I), 0xa5a5u);
  EXPECT_EQ(require(Thread.Pending->resume(Report)), 33u);
  for (unsigned I = 0; I != Count; ++I)
    EXPECT_EQ(events(I), I % 2 ? 0u : 1u) << I;
  EXPECT_EQ(word(Base + 104), 6u);
  EXPECT_EQ(call(ServiceKind::Read, 4, Base + 128, 1), 1u);
}

TEST_P(LinuxPoll, StreamIOKeepsTheConnectRelativeQuietEnd) {
  auto &C = Options.LinuxNetwork->Connections.front();
  C.ReceiveEvents = {{C.Receive, 0, 0, 1000000}};
  C.Receive.clear();
  C.ReceiveEOF = false;
  C.ReceiveQuietAfterConnectNS = 2000000;
  ASSERT_EQ(socket(), 3u);
  entry(0, 3, 1);
  ASSERT_EQ(call(ServiceKind::Poll, Base + 256, 1, 2), 1u);
  EXPECT_EQ(Kernel->clock().elapsed(), 1000000u);
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 128, 8), 2u);
  require(cpu().write(Base + 128, C.ExpectedSend));
  ASSERT_EQ(call(ServiceKind::SendTo, 3, Base + 128, C.ExpectedSend.size()),
            C.ExpectedSend.size());

  EXPECT_EQ(call(ServiceKind::Poll, Base + 256, 1, 1), 0u);
  EXPECT_EQ(events(0), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 2000000u);
  entry(0, 3, 1);
  EXPECT_FALSE(call(ServiceKind::Poll, Base + 256, 1, 1));
  EXPECT_EQ(Kernel->clock().elapsed(), 2000001u);
  EXPECT_EQ(Report.Diagnostic, "socket readiness has no offline observation "
                               "(TCP connection index 0, read readiness), "
                               "sent bytes 3, receive events consumed 1/1, "
                               "receive quiet through 2000000 ns elapsed");
  EXPECT_EQ(events(0), 0xa5a5u);

  entry(0, 3, 4);
  EXPECT_FALSE(call(ServiceKind::Poll, Base + 256, 1, 0));
  EXPECT_EQ(Report.Diagnostic, "socket readiness has no offline observation "
                               "(TCP connection index 0, write readiness)");
}

TEST_P(LinuxPoll, UnrepresentableQuietEndDoesNotConsumeTheConnection) {
  auto &Connections = Options.LinuxNetwork->Connections;
  Connections[0].Receive.clear();
  Connections[0].ReceiveEOF = false;
  Connections[0].ReceiveEvents = {{{0x5a}, 0, 0, 100}};
  Connections[0].ReceiveQuietAfterConnectNS = 20;
  Connections.resize(2, Connections.front());
  Connections[1].ReceiveQuietAfterConnectNS = INT64_MAX - 1;
  ASSERT_EQ(call(ServiceKind::Socket, 2, 1, 6), 3u);
  EXPECT_FALSE(call(ServiceKind::Connect, 3, Base, 16));
  EXPECT_EQ(Report.Diagnostic, "invalid offline receive end time");
  ASSERT_TRUE(Kernel->clock().advanceTo(80, Report));
  ASSERT_EQ(call(ServiceKind::Connect, 3, Base, 16), 0u);
  entry(0, 3, 1);
  EXPECT_EQ(call(ServiceKind::Poll, Base + 256, 1, 1), 1u);
  EXPECT_EQ(Kernel->clock().elapsed(), 100u);
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 128, 1), 1u);
  EXPECT_EQ(call(ServiceKind::Poll, Base + 256, 1, 0), 0u);
  ASSERT_EQ(call(ServiceKind::Socket, 2, 1, 6), 4u);
  for (unsigned Attempt = 0; Attempt != 2; ++Attempt) {
    EXPECT_FALSE(call(ServiceKind::Connect, 4, Base, 16));
    EXPECT_EQ(Report.Diagnostic,
              "offline receive quiet interval has no finite end");
  }
}
TEST_P(LinuxPoll, SuspendedInputsAreCopiedButOutputPermissionsAreRechecked) {
  auto &C = Options.LinuxNetwork->Connections[0];
  C.Receive.clear();
  C.ReceiveEOF = false;
  C.ReceiveEvents = {{{0x5a}, 0, 0, 7}};
  ASSERT_EQ(socket(), 3u);
  entry(0, 3, 1);
  word(Base + 104, 20);
  linux_model::ThreadContext Thread;
  EXPECT_FALSE(poll(Base + 256, 1, Base + 96, &Thread));
  ASSERT_TRUE(Thread.Pending);
  EXPECT_FALSE(Thread.Pending->ready());
  EXPECT_EQ(Thread.Pending->nextWake(), 7u);
  entry(0, -1,
        4); // Only the entry's output field is overwritten on completion.
  word(Base + 104, 999);
  EXPECT_TRUE(Kernel->clock().advanceTo(7, Report));
  EXPECT_EQ(require(Thread.Pending->resume(Report)), 1u);
  EXPECT_EQ(word(Base + 256), 0x00010004ffffffffULL);
  EXPECT_EQ(word(Base + 104), 13u);
  Thread.Pending.reset();
  C.ReceiveEvents[0].ReadyAtNS = 30;
  entry(0, 3, 1);
  EXPECT_FALSE(poll(Base + 256, 1, Base + 96, &Thread));
  ASSERT_TRUE(Thread.Pending);
  require(cpu().addressSpace()->protect(Base, 4096, Read | UserAccessible));
  EXPECT_TRUE(Kernel->clock().advanceTo(20, Report));
  EXPECT_EQ(require(Thread.Pending->resume(Report)), uint64_t(-14));
}
TEST_P(LinuxPoll, ZeroCountDeadlinesAndMillisAdapterDoNotNeedGKI) {
  word(Base + 104, 7);
  EXPECT_EQ(poll(1, 0), 0u);
  EXPECT_EQ(word(Base + 104), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 7u);
  word(Base + 104, 7);
  EXPECT_EQ(poll(Layout.UserLimit + 1, 0), uint64_t(-14));
  EXPECT_EQ(word(Base + 104), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 14u);
  EXPECT_EQ(call(ServiceKind::Poll, 0, 0, 2), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 2000014u);
  EXPECT_FALSE(call(ServiceKind::Poll, 0, 0, uint32_t(-1)));
  EXPECT_EQ(Report.Diagnostic,
            "descriptor wait requires a virtual readiness schedule");
}
TEST_P(LinuxPoll, MissingReadObservationReportsAcceptedBytesAcrossAliases) {
  auto &C = Options.LinuxNetwork->Connections.front();
  C.Receive.clear();
  C.ReceiveEOF = false;
  C.MaxSend = 2;
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);
  require(cpu().write(Base + 128, C.ExpectedSend));
  ASSERT_EQ(call(ServiceKind::SendTo, 4, Base + 128, C.ExpectedSend.size()),
            2u);

  entry(0, 3, 1);
  EXPECT_FALSE(call(ServiceKind::Poll, Base + 256, 1, 1));
  EXPECT_EQ(Report.Diagnostic, "socket readiness has no offline observation "
                               "(TCP connection index 0, read readiness), "
                               "sent bytes 2");
  EXPECT_EQ(events(0), 0xa5a5u);
  EXPECT_EQ(Kernel->clock().elapsed(), 0u);
}

TEST_P(LinuxPoll, UnknownReadObservationDoesNotPublishEarlierWriteReadiness) {
  auto &C = Options.LinuxNetwork->Connections.front();
  C.Receive.clear();
  C.ReceiveEOF = false;
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);
  require(cpu().write(Base + 128, C.ExpectedSend));
  ASSERT_EQ(call(ServiceKind::SendTo, 4, Base + 128, 2), 2u);

  // One contracted byte remains, so the write interest alone is ready.
  entry(0, 4, 4);
  ASSERT_EQ(call(ServiceKind::Poll, Base + 256, 1, 1), 1u);
  ASSERT_EQ(events(0), 4u);

  entry(0, 4, 4);
  entry(1, 3, 1);
  EXPECT_FALSE(call(ServiceKind::Poll, Base + 256, 2, 1));
  EXPECT_EQ(Report.Diagnostic, "socket readiness has no offline observation "
                               "(TCP connection index 0, read readiness), "
                               "sent bytes 2");
  EXPECT_EQ(events(0), 0xa5a5u);
  EXPECT_EQ(events(1), 0xa5a5u);
  EXPECT_EQ(Kernel->clock().elapsed(), 0u);
}

TEST_P(LinuxPoll, UnknownReadinessAndClosedDescriptorsNeverBecomeTimeouts) {
  auto &C = Options.LinuxNetwork->Connections[0];
  C.Receive.clear();
  C.ReceiveEOF = false;
  ASSERT_EQ(socket(), 3u);
  entry(0, 3, 1);
  EXPECT_FALSE(poll(Base + 256, 1));
  EXPECT_EQ(events(0), 0xa5a5u);
  C.ReceiveEvents = {{{0x5a}, 0, 0, 7}};
  word(Base + 104, 20);
  linux_model::ThreadContext Thread;
  EXPECT_FALSE(poll(Base + 256, 1, Base + 96, &Thread));
  ASSERT_TRUE(Thread.Pending);
  EXPECT_EQ(call(ServiceKind::Close, 3), 0u);
  ASSERT_EQ(file(), 3u);
  EXPECT_TRUE(Thread.Pending->ready());
  EXPECT_FALSE(require(Thread.Pending->resume(Report)));
  EXPECT_EQ(Report.Diagnostic, "poll descriptor changed while waiting");
  EXPECT_EQ(events(0), 0xa5a5u);
}
TEST_P(LinuxPoll, PollAdmissionAndOrderedCopiesPreserveEarlierFields) {
  EXPECT_EQ(poll(Base + 256, 17), uint64_t(-22));
  EXPECT_EQ(poll(1, 1), uint64_t(-14));
  word(Base + 96, UINT64_MAX);
  EXPECT_EQ(poll(1, 17), uint64_t(-22));
  word(Base + 96, 0);
  word(Base + 4088, 99);
  word(Base + 4096, 99);
  require(
      cpu().addressSpace()->protect(Base + 4096, 4096, Read | UserAccessible));
  EXPECT_EQ(poll(Base + 4088, 2), uint64_t(-14));
  EXPECT_EQ(word(Base + 4088), (uint64_t(0x20) << 48) | 99);
  EXPECT_EQ(word(Base + 4096), 99u);
}
TEST_P(LinuxPoll, CloseRangePreservesAliasesAndSkipsUnusedNumbers) {
  auto Range = [&](uint64_t First, uint64_t Last, uint64_t Flags) {
    return require(Kernel->handle({0, 436, {First, Last, Flags}, {}}));
  };
  ASSERT_EQ(call(ServiceKind::EventFD2, 1), 3u);
  ASSERT_EQ(call(ServiceKind::Dup3, 3, 7), 7u);
  ASSERT_EQ(call(ServiceKind::Dup3, 3, 9), 9u);
  ASSERT_EQ(call(ServiceKind::EpollCreate1), 4u);
  registration(1, 0x4321);
  ASSERT_EQ(call(ServiceKind::EpollCtl, 4, 1, 7, Base + 128), 0u);
  EXPECT_EQ(Range(8, 7, 0), uint64_t(-22));
  EXPECT_EQ(Range(0, UINT32_MAX, 1), uint64_t(-22));
  EXPECT_EQ(Range(UINT32_MAX, UINT32_MAX, 0), 0u);
  EXPECT_EQ(Range(5, UINT64_MAX, 6), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 1), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 7, 1), 1u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 9, 1), 1u);
  // Marking an empty slot must not leak to a newly opened descriptor.
  ASSERT_EQ(call(ServiceKind::Dup, 3), 5u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 5, 1), 0u);
  EXPECT_EQ(Range(5, 7, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 7, 1), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::Fcntl, 9, 1), 1u);
  // The registration is owned by the still-live open description.
  EXPECT_EQ(epoll(4), 1u);
  EXPECT_EQ(word(Base + 512 + eventSize() - 8), 0x4321u);
  EXPECT_EQ(Range(3, 3, 2), 0u);
  EXPECT_EQ(epoll(4), 1u);
  EXPECT_EQ(Range(9, UINT32_MAX, 0), 0u);
  EXPECT_EQ(epoll(4), 0u);
  EXPECT_EQ(call(ServiceKind::Dup3, 4, 9), 9u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 9, 1), 0u);
}

TEST_P(LinuxPoll, CloseRangeStopsBeforeUnsharingALiveThreadGroup) {
  Kernel->setTaskProvider(
      [] { return std::vector<linux_model::ProcTask>{{41, 'R'}, {42, 'S'}}; });
  ASSERT_EQ(call(ServiceKind::EventFD2), 3u);
  EXPECT_FALSE(call(ServiceKind::CloseRange, 3, 3, 2));
  EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 1), 0u);
}

TEST_P(LinuxPoll, EpollPwait2ReadsNanosecondsBeforeMaskAndDoesNotWriteBack) {
  constexpr uint64_t Time = Base + 4096;
  auto Wait = [&](uint64_t FD, uint64_t Address, uint64_t Mask = 0,
                  uint64_t Size = 0) {
    return require(
        Kernel->handle({0, 441, {FD, Base + 512, 1, Address, Mask, Size}, {}}));
  };
  ASSERT_EQ(call(ServiceKind::EpollCreate1), 3u);
  word(Base + 512, UINT64_MAX);
  EXPECT_EQ(Wait(99, 1, 1, 4), uint64_t(-14));
  word(Time, UINT64_MAX);
  EXPECT_EQ(Wait(99, Time), uint64_t(-22));
  word(Time, 0);
  word(Time + 8, 1000000000);
  EXPECT_EQ(Wait(3, Time, 1, 8), uint64_t(-22));
  word(Time + 8, 0);
  EXPECT_EQ(Wait(3, Time, 1, 4), uint64_t(-22));
  EXPECT_EQ(Wait(3, Time, 1, 8), uint64_t(-14));
  EXPECT_EQ(Wait(3, Time), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 0u);
  word(Time, 1);
  word(Time + 8, 17);
  require(cpu().addressSpace()->protect(Time, 4096, Read | UserAccessible));
  EXPECT_EQ(Wait(3, Time), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 1000000017u);
  EXPECT_EQ(word(Time), 1u);
  EXPECT_EQ(word(Time + 8), 17u);
  EXPECT_EQ(word(Base + 512), UINT64_MAX);
  ASSERT_EQ(call(ServiceKind::EventFD2, 1), 4u);
  registration(1, 77);
  ASSERT_EQ(call(ServiceKind::EpollCtl, 3, 1, 4, Base + 128), 0u);
  EXPECT_EQ(Wait(3, 0), 1u);
  EXPECT_EQ(word(Base + 512 + eventSize() - 8), 77u);
  EXPECT_EQ(Wait(3, Time), 1u);
  EXPECT_EQ(Kernel->clock().elapsed(), 1000000017u);
}

TEST_P(LinuxPoll, AbsentDescriptorCallsPrecedeAllGuestArgumentChecks) {
  auto &K = Options.LinuxKernel.emplace();
  K.UnavailableSyscalls.insert(LinuxUnavailableSyscall::CloseRange);
  K.UnavailableSyscalls.insert(LinuxUnavailableSyscall::EpollPwait2);
  K.UnavailableSyscalls.insert(LinuxUnavailableSyscall::Statx);
  K.UnavailableSyscalls.insert(LinuxUnavailableSyscall::FaccessAt2);
  EXPECT_EQ(call(ServiceKind::CloseRange, 1, 0, 1), uint64_t(-38));
  EXPECT_EQ(call(ServiceKind::EpollPwait2, 99, 1, 0, 1), uint64_t(-38));
  EXPECT_EQ(call(ServiceKind::Statx, 99, 1, 0x6000, 1), uint64_t(-38));
  EXPECT_EQ(call(ServiceKind::FaccessAt2, 99, 1, 8, 0), uint64_t(-38));
  K.UnavailableSyscalls.clear();
  K.GKI = AndroidGKIKernel::Android13_5_10;
  EXPECT_EQ(call(ServiceKind::CloseRange, 1, 0, 1), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::EpollPwait2, 99, 1, 0, 1), uint64_t(-38));
  K.GKI = AndroidGKIKernel::Android13_5_15;
  EXPECT_EQ(call(ServiceKind::EpollPwait2, 99, 1, 0, 1), uint64_t(-14));
}

TEST_P(LinuxPoll, EpollLevelOneShotModifyAndOpaqueDataRoundTrip) {
  ASSERT_EQ(socket(), 3u);
  EXPECT_EQ(call(ServiceKind::EpollCreate, 0), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::EpollCreate1, 1), uint64_t(-22));
  ASSERT_EQ(call(ServiceKind::EpollCreate1, 0), 4u);
  registration(1 | (1u << 30), 0x1234567887654321ULL);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 1, 3, Base + 128), 0u);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 1, 3, Base + 128), uint64_t(-17));
  word(Base + 512, UINT64_MAX);
  EXPECT_EQ(epoll(4), 1u);
  EXPECT_EQ(uint32_t(word(Base + 512)), 1u);
  EXPECT_EQ(word(Base + 512 + eventSize() - 8), 0x1234567887654321ULL);
  if (eventSize() == 16)
    EXPECT_EQ(word(Base + 512) >> 32, UINT32_MAX);
  EXPECT_EQ(epoll(4), 0u);
  registration(1, 77);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 3, 3, Base + 128), 0u);
  EXPECT_EQ(epoll(4), 1u);
  EXPECT_EQ(epoll(4), 1u);
  EXPECT_EQ(word(Base + 512 + eventSize() - 8), 77u);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 2, 3, 1), 0u);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 2, 3, 1), uint64_t(-2));
  EXPECT_EQ(epoll(4), 0u);
}
TEST_P(LinuxPoll, SynchronousEpollDeliversOnceThenWaitsForTheDeadline) {
  auto &C = Options.LinuxNetwork->Connections.front();
  C.Receive.clear();
  C.ReceiveEOF = false;
  C.ReceiveEvents = {{{0x5a}, 0, 0, 7}};
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::EpollCreate1), 4u);
  registration(1 | (1u << 30), 77);
  ASSERT_EQ(call(ServiceKind::EpollCtl, 4, 1, 3, Base + 128), 0u);

  ASSERT_EQ(epoll(4, Base + 512, 1, 1), 1u);
  EXPECT_EQ(Kernel->clock().elapsed(), 7u);
  EXPECT_EQ(uint32_t(word(Base + 512)), 1u);
  EXPECT_EQ(word(Base + 512 + eventSize() - 8), 77u);

  // The unread byte is still there, but the one-shot registration is off.
  word(Base + 512, UINT64_MAX);
  word(Base + 520, UINT64_MAX);
  EXPECT_EQ(epoll(4, Base + 512, 1, 1), 0u);
  EXPECT_EQ(Kernel->clock().elapsed(), 1'000'007u);
  EXPECT_EQ(word(Base + 512), UINT64_MAX);
  EXPECT_EQ(word(Base + 520), UINT64_MAX);
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 128, 1), 1u);
}

TEST_P(LinuxPoll, EpollDupCloseReuseAndRegistrationIdentity) {
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::EpollCreate1), 4u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 5u);
  ASSERT_EQ(call(ServiceKind::Dup, 4), 6u);
  registration(1, 13);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 1, 3, Base + 128), 0u);
  registration(1, 15);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 1, 5, Base + 128), 0u);
  EXPECT_EQ(epoll(6), 1u);
  EXPECT_EQ(word(Base + 512 + eventSize() - 8), 13u);
  EXPECT_EQ(epoll(6), 1u);
  EXPECT_EQ(word(Base + 512 + eventSize() - 8), 15u);
  EXPECT_EQ(call(ServiceKind::Close, 4), 0u);
  EXPECT_EQ(call(ServiceKind::Close, 3), 0u);
  ASSERT_EQ(file(), 3u);
  EXPECT_EQ(epoll(6, Base + 512, 4),
            2u); // Closed registration remains via dup.
  EXPECT_EQ(call(ServiceKind::Close, 5), 0u);
  EXPECT_EQ(epoll(6),
            0u); // Last open description release removes both watches.
  EXPECT_EQ(call(ServiceKind::Read, 6, Base + 128, 8), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Write, 6, Base + 128, 8), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Lseek, 6, 0, 0), uint64_t(-29));
}
TEST_P(LinuxPoll, EpollWaitOwnsSetAcrossCloseAndRechecksLiveModifications) {
  auto &C = Options.LinuxNetwork->Connections[0];
  C.Receive.clear();
  C.ReceiveEOF = false;
  C.ReceiveEvents = {{{9}, 0, 0, 7}};
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::EpollCreate1), 4u);
  ASSERT_EQ(call(ServiceKind::Dup, 4), 5u);
  registration(1, 13);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 1, 3, Base + 128), 0u);
  linux_model::ThreadContext Thread;
  EXPECT_FALSE(epoll(4, Base + 512, 1, 1, &Thread));
  ASSERT_TRUE(Thread.Pending);
  EXPECT_EQ(call(ServiceKind::Close, 4), 0u);
  registration(1, 99);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 5, 3, 3, Base + 128), 0u);
  EXPECT_TRUE(Kernel->clock().advanceTo(7, Report));
  EXPECT_EQ(require(Thread.Pending->resume(Report)), 1u);
  EXPECT_EQ(word(Base + 512 + eventSize() - 8), 99u);
}
TEST_P(LinuxPoll, EpollErrorPriorityUnsupportedModesAndOutputFaults) {
  EXPECT_EQ(epoll(99, 0, 0), uint64_t(-22));
  EXPECT_EQ(epoll(99, Layout.UserLimit, 1), uint64_t(-14));
  EXPECT_EQ(epoll(99), uint64_t(-9));
  ASSERT_EQ(socket(), 3u);
  ASSERT_EQ(call(ServiceKind::EpollCreate1), 4u);
  ASSERT_EQ(file(), 5u);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 99, 1, 99, 1), uint64_t(-14));
  registration(1, 12);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 1, 5, Base + 128), uint64_t(-1));
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 1, 4, Base + 128), uint64_t(-22));
  registration(1 | (1u << 31), 12);
  EXPECT_FALSE(call(ServiceKind::EpollCtl, 4, 1, 3, Base + 128));
  registration(1 | (1u << 30), 12);
  EXPECT_EQ(call(ServiceKind::EpollCtl, 4, 1, 3, Base + 128), 0u);
  require(
      cpu().addressSpace()->protect(Base + 4096, 4096, Read | UserAccessible));
  const auto At = Base + 4096 - (eventSize() - 8);
  EXPECT_EQ(epoll(4, At), uint64_t(-14));
  EXPECT_EQ(uint32_t(word(At)), 1u); // Event mask survives failed data field.
  EXPECT_EQ(epoll(4), 1u);           // Failed output did not disable ONESHOT.
}
INSTANTIATE_TEST_SUITE_P(Architectures, LinuxPoll,
                         testing::Values(GuestArchitecture::X64,
                                         GuestArchitecture::AArch64));
} // namespace
} // namespace neverd::emulation
