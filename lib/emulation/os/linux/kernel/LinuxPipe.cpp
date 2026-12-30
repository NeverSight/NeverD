//===- LinuxPipe.cpp - Anonymous pipes in the guest descriptor table ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Linux pipefs readiness counts slots. A short write may merge with the
/// last occupied page even when poll does not advertise another free slot.

#include "LinuxFiles.h"
#include "LinuxIOVectors.h"
#include "LinuxSignals.h"
#include "LinuxUserMemory.h"

#include "llvm/Support/Endian.h"

#include <deque>

namespace neverd::emulation::linux_model {
namespace {
using Reply = std::optional<uint64_t>;
constexpr uint32_t BytesAvailable = 0x541b; // FIONREAD
} // namespace

llvm::Expected<Reply> LinuxFiles::pipeStore(uint64_t Address,
                                            llvm::ArrayRef<uint8_t> Bytes,
                                            ProcessResult &Result) {
  auto Written = writeUserMemory(CPU, Layout, Address, Bytes);
  if (!Written)
    return Written.takeError();
  if (*Written == UserWriteResult::MixedAccess)
    return unsupported(Result, "partial pipe copy to user memory is unmodeled");
  return Reply(*Written == UserWriteResult::Stored ? 0
                                                   : uint64_t(0) - BadAddress);
}

struct LinuxFiles::PipeQueue {
  explicit PipeQueue(uint64_t Size) : PageSize(Size) {}
  const uint64_t PageSize;
  struct Page {
    std::vector<uint8_t> Bytes;
    size_t Offset;
    bool Packet;
  };
  std::deque<Page> Pages;
  // References held by dup and a suspended read/write keep their end open.
  // Neither endpoint is retained by its peer or by the shared queue.
  std::weak_ptr<Descriptor> Reader, Writer;
  uint32_t Unread = 0;

  size_t mergeSize(uint64_t Size) const {
    const size_t Tail = Size % PageSize;
    if (Pages.empty() || Pages.back().Packet ||
        Tail > PageSize - Pages.back().Bytes.size())
      return 0;
    return Tail;
  }
  uint64_t room(uint64_t Size) const {
    return (PipeSlots - Pages.size()) * PageSize + mergeSize(Size);
  }
};

llvm::Expected<Reply> LinuxFiles::openPipe(uint64_t Address, uint32_t Flags,
                                           ProcessResult &Result) {
  if (Flags & ~(OpenNonBlock | OpenCloseOnExec | OpenExclusive | directFlag()))
    return Reply(uint64_t(0) - InvalidArgument);
  if (Flags & OpenExclusive) // O_NOTIFICATION_PIPE
    return unsupported(Result,
                       "pipe watch queues require a notification provider");
  const auto Reader = nextDescriptor();
  if (Reader == Options->DescriptorLimit)
    return Reply(uint64_t(0) - TooManyFiles);
  const auto Writer = nextDescriptor(Reader + 1);
  if (Writer == Options->DescriptorLimit)
    return Reply(uint64_t(0) - TooManyFiles);
  uint8_t Pair[8];
  llvm::support::endian::write32le(Pair, Reader);
  llvm::support::endian::write32le(Pair + 4, Writer);
  auto R = pipeStore(Address, Pair, Result);
  if (!R || !*R || **R)
    return R;

  // Install both only after a successful copy. Neither number is consumed
  // by EMFILE or EFAULT.
  auto Q = std::make_shared<PipeQueue>(Layout.PageSize);
  const auto Base = Flags & uint32_t(OpenNonBlock);
  auto ReadEnd = std::make_shared<Descriptor>(OpenPipe{Q, Base});
  auto WriteEnd = std::make_shared<Descriptor>(
      OpenPipe{Q, 1u | Base | (Flags & directFlag())});
  Q->Reader = ReadEnd;
  Q->Writer = WriteEnd;
  Descriptors.emplace(Reader, std::move(ReadEnd));
  Descriptors.emplace(Writer, std::move(WriteEnd));
  opened(Reader, Flags);
  opened(Writer, Flags);
  return Reply(0);
}

LinuxFiles::Readiness LinuxFiles::pipeReadiness(const OpenPipe &End,
                                                uint32_t Events) const {
  const auto &Q = *End.Queue;
  if (End.reader()) {
    unsigned Ready = Q.Unread ? Events & (0x001 | 0x040) : 0;
    return {Ready | (Q.Writer.expired() ? 0x010u : 0u), {}, {}};
  }
  unsigned Ready = Q.Pages.size() < PipeSlots ? Events & (0x004 | 0x100) : 0;
  return {Ready | (Q.Reader.expired() ? 0x008u : 0u), {}, {}};
}

llvm::Expected<Reply> LinuxFiles::pipeIoctl(const OpenPipe &End,
                                            uint32_t Request, uint64_t Argument,
                                            ProcessResult &Result) {
  if (Request == TerminalGetAttributes || Request == TerminalGetProcessGroup ||
      Request == TerminalGetWindowSize)
    return Reply(uint64_t(0) - NotTerminal);
  if (Request != BytesAvailable)
    return unsupported(Result, "unmodeled pipe ioctl");
  uint8_t Count[4];
  llvm::support::endian::write32le(Count, End.Queue->Unread);
  return pipeStore(Argument, Count, Result);
}

class LinuxFiles::PipeWait final : public KernelWait {
public:
  PipeWait(LinuxFiles &Files, std::shared_ptr<Descriptor> Owner,
           GuestBuffers Output)
      : Files(Files), Owner(std::move(Owner)), TID(Files.CurrentTask),
        Size(std::min(Output.Size, Files.Layout.maxReadWriteCount())),
        Output(std::move(Output)) {}
  PipeWait(LinuxFiles &Files, std::shared_ptr<Descriptor> Owner, uint64_t Size,
           llvm::ArrayRef<WriteBuffer> Input)
      : Files(Files), Owner(std::move(Owner)), TID(Files.CurrentTask),
        Size(Size), Input(Input.begin(), Input.end()) {}

  bool ready() const override {
    const auto &Q = *end().Queue;
    if (end().reader())
      return Q.Unread || Q.Writer.expired();
    return Q.Reader.expired() || Q.room(Size);
  }
  std::optional<uint64_t> nextWake() const override { return std::nullopt; }
  bool restartOnSignal(const LinuxSignalAction &Action) const override {
    return Action.Flags & 0x10000000; // SA_RESTART
  }
  llvm::Expected<Reply> interrupt(ProcessResult &) override {
    return Reply(uint64_t(0) - InterruptedCall);
  }
  void retainMaterializedBuffers() {
    // The vector metadata is already owned. Guest addresses are read on
    // resumption. Only transient libc buffers need an owned byte copy.
    for (auto &B : Input)
      if (auto *Text = std::get_if<llvm::StringRef>(&B.Source)) {
        Owned.push_back(Text->take_front(B.Size).str());
        B.Source = llvm::StringRef(Owned.back());
      }
  }
  llvm::Expected<Reply> resume(ProcessResult &Result) override {
    if (!ready())
      return unsupported(Result, "pipe resumed without a readiness change");
    auto &Q = *end().Queue;
    if (end().reader())
      return read(Q, Result);
    if (Q.Reader.expired()) {
      if (!Files.Signals)
        return unsupported(Result, "broken pipe requires a guest signal model");
      if (!Files.Signals->sendThread(SignalPipe, TID, Result))
        return Reply();
      return Reply(uint64_t(0) - BrokenPipe);
    }
    return write(Q);
  }

private:
  const OpenPipe &end() const { return std::get<OpenPipe>(*Owner); }

  llvm::Expected<Reply> read(PipeQueue &Q, ProcessResult &Result) {
    uint64_t Done = 0;
    ReadCursor Cursor(Output);
    while (!Q.Pages.empty() && Done != Size) {
      auto &P = Q.Pages.front();
      const auto Data = llvm::ArrayRef(P.Bytes).drop_front(P.Offset);
      const auto Part = Data.take_front(Size - Done);
      if (Output.Vectored) {
        // pipe_read advances the queue only for complete pipe buffers. A
        // fault can leave the copied prefix visible in earlier iovecs.
        auto Stored = Cursor.store(Files.CPU, Files.Layout, Part);
        if (!Stored)
          return Stored.takeError();
        if (*Stored != Part.size())
          return Reply(Done ? Done : uint64_t(0) - BadAddress);
      } else {
        auto R =
            Files.pipeStore(Output.Ranges.front().Address + Done, Part, Result);
        if (!R || !*R)
          return R;
        if (**R)
          return Reply(Done ? Done : **R);
      }
      Done += Part.size();
      const bool Packet = P.Packet;
      const auto Used = Packet ? Data.size() : Part.size();
      Q.Unread -= Used;
      P.Offset += Used;
      if (P.Offset == P.Bytes.size())
        Q.Pages.pop_front();
      if (Packet)
        break;
    }
    return Reply(Done);
  }

  llvm::Expected<Reply> write(PipeQueue &Q) {
    uint64_t Done = 0, Offset = 0;
    auto Buffers = llvm::ArrayRef(Input);
    size_t Merge = Q.mergeSize(Size);
    while (Done < Size && (Merge || Q.Pages.size() < PipeSlots)) {
      const size_t Count = Merge ? Merge : std::min(Q.PageSize, Size - Done);
      // No bytes of this page become visible on a payload fault.
      std::vector<uint8_t> Page(Count);
      auto Out = llvm::MutableArrayRef(Page);
      while (!Out.empty()) {
        while (Buffers.front().Size == Offset) {
          Buffers = Buffers.drop_front();
          Offset = 0;
        }
        const auto &B = Buffers.front();
        const size_t Take = std::min<uint64_t>(B.Size - Offset, Out.size());
        if (const auto *Text = std::get_if<llvm::StringRef>(&B.Source))
          std::copy_n(Text->bytes_begin() + Offset, Take, Out.begin());
        else {
          const auto Source = std::get<uint64_t>(B.Source) + Offset;
          auto Access =
              Files.CPU.canAccess(Source, Take, Read | UserAccessible);
          if (!Access)
            return Access.takeError();
          if (!*Access)
            return Reply(Done ? Done : uint64_t(0) - BadAddress);
          if (auto E = Files.CPU.read(Source, Out.take_front(Take)))
            return std::move(E);
        }
        Offset += Take;
        Out = Out.drop_front(Take);
      }
      if (Merge) {
        auto &Last = Q.Pages.back().Bytes;
        Last.insert(Last.end(), Page.begin(), Page.end());
        Merge = 0;
      } else
        Q.Pages.push_back(
            {std::move(Page), 0, bool(end().Flags & Files.directFlag())});
      Q.Unread += Count;
      Done += Count;
    }
    return Reply(Done);
  }

  LinuxFiles &Files;
  std::shared_ptr<Descriptor> Owner;
  const uint64_t TID, Size;
  GuestBuffers Output;
  std::vector<WriteBuffer> Input;
  std::deque<std::string> Owned;
};

llvm::Expected<Reply> LinuxFiles::readPipe(std::shared_ptr<Descriptor> Owner,
                                           GuestBuffers Output,
                                           ProcessResult &Result,
                                           ThreadContext *Thread) {
  const auto &End = std::get<OpenPipe>(*Owner);
  if (!Output.Size)
    return Reply(0);
  auto Pending =
      std::make_unique<PipeWait>(*this, std::move(Owner), std::move(Output));
  if ((End.Flags & OpenNonBlock) && !Pending->ready())
    return Reply(uint64_t(0) - TryAgain);
  return awaitDescriptors(std::move(Pending), Result, Thread);
}

llvm::Expected<Reply> LinuxFiles::writePipe(std::shared_ptr<Descriptor> Owner,
                                            llvm::ArrayRef<WriteBuffer> Buffers,
                                            ProcessResult &Result,
                                            ThreadContext *Thread) {
  const auto &End = std::get<OpenPipe>(*Owner);
  if (End.reader())
    return Reply(uint64_t(0) - BadDescriptor);
  uint64_t Size = 0;
  for (const auto &B : Buffers)
    Size += std::min(B.Size, Layout.maxReadWriteCount() - Size);
  if (!Size)
    return Reply(0);
  if (!(End.Flags & OpenNonBlock) && !End.Queue->Reader.expired() &&
      Size > Layout.PageSize && Size > End.Queue->room(Size))
    return unsupported(
        Result, "blocking pipe writes across multiple fills are unmodeled");
  auto Pending =
      std::make_unique<PipeWait>(*this, std::move(Owner), Size, Buffers);
  if (!Pending->ready()) {
    if (End.Flags & OpenNonBlock)
      return Reply(uint64_t(0) - TryAgain);
    Pending->retainMaterializedBuffers();
  }
  return awaitDescriptors(std::move(Pending), Result, Thread);
}
} // namespace neverd::emulation::linux_model
