//===- LinuxEventFD.cpp - Shared Linux event counters ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Each eventfd owns one counter. Reads consume it before copying to userspace.
/// Writes import the value before sleeping and must have room for that value.

#include "LinuxFiles.h"
#include "LinuxIOVectors.h"
#include "LinuxKernelAvailability.h"
#include "LinuxTime.h"
#include "LinuxUserMemory.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_model {
namespace {
constexpr uint32_t Semaphore = 1;
using Reply = std::optional<uint64_t>;
} // namespace

uint64_t LinuxFiles::openEventFD(uint32_t Initial, uint32_t Flags) {
  if (Flags & ~(Semaphore | OpenNonBlock | OpenCloseOnExec))
    return uint64_t(0) - InvalidArgument;
  const auto FD = nextDescriptor();
  if (FD == Options->DescriptorLimit)
    return uint64_t(0) - TooManyFiles;
  Descriptors.emplace(FD, std::make_shared<Descriptor>(EventCounter{
                              Initial, Flags & ~uint32_t(OpenCloseOnExec)}));
  opened(FD, Flags);
  return FD;
}

class LinuxFiles::CounterWait final : public KernelWait {
public:
  CounterWait(LinuxFiles &Files, std::shared_ptr<Descriptor> Owner,
              GuestBuffers Output, std::optional<uint64_t> Add = {},
              uint64_t Completed = 0)
      : Files(Files), Owner(std::move(Owner)), Output(std::move(Output)),
        Add(Add), Completed(Completed) {}

  bool ready() const override {
    return Add ? counter().canAdd(*Add)
               : Files.descriptorReadiness(*Owner, 1).Available;
  }
  std::optional<uint64_t> nextWake() const override {
    return Add ? std::nullopt : Files.descriptorReadiness(*Owner, 1).Wake;
  }
  bool restartOnSignal(const LinuxSignalAction &Action) const override {
    return !Completed && (Action.Flags & 0x10000000); // SA_RESTART
  }
  llvm::Expected<Reply> interrupt(ProcessResult &) override {
    return Reply(Completed ? Completed : uint64_t(0) - InterruptedCall);
  }
  llvm::Expected<Reply> resume(ProcessResult &Result) override {
    if (!ready())
      return unsupported(Result, "counter resumed without a readiness change");
    if (Add) {
      counter().Count += *Add;
      return Reply(Completed + sizeof(uint64_t));
    }
    uint64_t Value;
    if (auto *Timer = std::get_if<TimerCounter>(Owner.get())) {
      const auto Now = Files.Clock->elapsed();
      const auto State = Timer->observe(Now);
      if (State.Remaining > uint64_t(INT64_MAX) - Now)
        return unsupported(Result, TimerRange);
      Value = State.Ticks;
      Timer->Deadline.reset();
      if (State.Remaining)
        Timer->Deadline = Now + State.Remaining;
    } else {
      auto &C = counter();
      Value = C.Flags & Semaphore ? 1 : C.Count;
      C.Count -= Value;
    }
    uint8_t Bytes[sizeof(Value)];
    llvm::support::endian::write64le(Bytes, Value);
    if (Output.Vectored) {
      // Both providers consume their count before copying. eventfd needs
      // all eight bytes, while timerfd_read_iter returns a nonempty prefix.
      ReadCursor Cursor(Output);
      auto Copied = Cursor.store(Files.CPU, Files.Layout, Bytes);
      if (!Copied)
        return Copied.takeError();
      if (*Copied == sizeof(Value) ||
          (*Copied && std::holds_alternative<TimerCounter>(*Owner)))
        return Reply(*Copied);
      return Reply(uint64_t(0) - BadAddress);
    }
    auto Stored = writeUserMemory(Files.CPU, Files.Layout,
                                  Output.Ranges.front().Address, Bytes);
    if (!Stored)
      return Stored.takeError();
    if (*Stored == UserWriteResult::MixedAccess)
      return unsupported(Result, "partial counter output fault is unmodeled");
    if (*Stored == UserWriteResult::BadAddress)
      return Reply(uint64_t(0) - BadAddress);
    return Reply(sizeof(Value));
  }

private:
  EventCounter &counter() const { return std::get<EventCounter>(*Owner); }
  LinuxFiles &Files;
  // A close and reuse of the fd number cannot redirect suspended I/O.
  std::shared_ptr<Descriptor> Owner;
  GuestBuffers Output;
  std::optional<uint64_t> Add;
  uint64_t Completed;
};

llvm::Expected<Reply> LinuxFiles::readCounter(std::shared_ptr<Descriptor> Owner,
                                              GuestBuffers Output,
                                              bool TimerIter,
                                              ProcessResult &Result,
                                              ThreadContext *Thread) {
  if (Output.Size < sizeof(uint64_t))
    return Reply(uint64_t(0) - InvalidArgument);
  const auto *Event = std::get_if<EventCounter>(Owner.get());
  const auto Flags =
      Event ? Event->Flags : std::get<TimerCounter>(*Owner).Flags;
  if (Output.Vectored && !Event && !TimerIter) {
    // The older timerfd .read gets only the first iovec. An exact record
    // advances to the next nonempty entry. With no clock advance between
    // entries a nonblocking second call gets EAGAIN, preserving the prefix.
    const auto First = Output.Ranges.front();
    if (First.Size < sizeof(uint64_t))
      return Reply(uint64_t(0) - InvalidArgument);
    if (First.Size == sizeof(uint64_t) && !(Flags & OpenNonBlock)) {
      for (auto R : llvm::ArrayRef(Output.Ranges).drop_front()) {
        if (!R.Size)
          continue;
        if (R.Size >= sizeof(uint64_t))
          return unsupported(
              Result, "multiple blocking legacy timerfd reads are unmodeled");
        break;
      }
    }
    Output = GuestBuffers(First.Address, First.Size);
  }
  auto Pending =
      std::make_unique<CounterWait>(*this, std::move(Owner), std::move(Output));
  if ((Flags & OpenNonBlock) && !Pending->ready())
    return Reply(uint64_t(0) - TryAgain);
  return awaitDescriptors(std::move(Pending), Result, Thread);
}

llvm::Expected<Reply>
LinuxFiles::writeEventFD(std::shared_ptr<Descriptor> Owner,
                         llvm::ArrayRef<WriteBuffer> Buffers,
                         const std::optional<LinuxKernelOptions> &Kernel,
                         ProcessResult &Result, ThreadContext *Thread) {
  auto &C = std::get<EventCounter>(*Owner);
  uint64_t Done = 0;
  auto Error = [&](uint64_t Code) {
    return Reply(Done ? Done : uint64_t(0) - Code);
  };

  // eventfd implements .write. The VFS loops over vectors, returning the
  // completed prefix on the first short transfer or later error.
  while (!Buffers.empty()) {
    const auto &B = Buffers.front();
    Buffers = Buffers.drop_front();
    if (Done && !B.Size)
      continue; // Advancing an iov_iter skips following empty entries.
    if (B.Size < sizeof(uint64_t))
      return Error(InvalidArgument);
    if (B.Size > sizeof(uint64_t)) {
      auto Exact = Kernel ? eventFDExactWrite(*Kernel) : std::nullopt;
      if (!Exact)
        return unsupported(
            Result,
            "oversized eventfd write requires gki or eventfd_exact_write");
      if (*Exact)
        return Error(InvalidArgument);
    }
    uint64_t Value;
    if (auto *Text = std::get_if<llvm::StringRef>(&B.Source)) {
      Value = llvm::support::endian::read64le(Text->data());
    } else {
      const auto Address = std::get<uint64_t>(B.Source);
      auto Access =
          CPU.canAccess(Address, sizeof(Value), Read | UserAccessible);
      if (!Access)
        return Access.takeError();
      if (!*Access)
        return Error(BadAddress);
      auto ReadValue = CPU.readInteger(Address, sizeof(Value));
      if (!ReadValue)
        return ReadValue.takeError();
      Value = *ReadValue;
    }
    if (Value == UINT64_MAX)
      return Error(InvalidArgument);
    if (!C.canAdd(Value)) {
      if (C.Flags & OpenNonBlock)
        return Error(TryAgain);
      if (B.Size == sizeof(Value) &&
          llvm::any_of(Buffers, [](const auto &Next) { return Next.Size; }))
        return unsupported(Result,
                           "blocking inside an eventfd vector is unmodeled");
      return awaitDescriptors(
          std::make_unique<CounterWait>(*this, std::move(Owner), GuestBuffers{},
                                        Value, Done),
          Result, Thread);
    }
    C.Count += Value;
    Done += sizeof(Value);
    if (B.Size > sizeof(Value))
      break;
  }
  return Reply(Done);
}
} // namespace neverd::emulation::linux_model
