//===- LinuxNetwork.cpp - Offline stream contracts -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validated virtual connection attempts and shared stream state.

#include "LinuxNetwork.h"

#include "LinuxFiles.h"
#include "LinuxTime.h"

#include "neverd/emulation/Limits.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"

#include <algorithm>
#include <cstring>

namespace neverd::emulation::linux_model {
namespace {
constexpr unsigned SockaddrInSize = 16;
constexpr unsigned SinZeroOffset = 8;

bool connectError(uint32_t Error) {
  return Error == 0 || Error == 4 || Error == 111 || Error == 110 ||
         Error == 101 || Error == 113 || Error == 13;
}
llvm::Error receiveEvents(llvm::ArrayRef<LinuxNetworkReceive> Events,
                          uint64_t SentLimit, bool Datagram, uint64_t &Bytes) {
  if (Events.size() >
      ::neverd::limits::emulation::kLinuxNetworkReceiveEventsSizeLimit)
    return failure("offline network has too many receive events");
  uint64_t Previous = 0, PreviousTime = 0;
  for (const auto &E : Events) {
    if (E.AfterSend < Previous || E.AfterSend > SentLimit ||
        (E.Error && E.Error != 4 && E.Error != 11) ||
        (E.Error && !E.Bytes.empty()) ||
        (!Datagram && !E.Error && E.Bytes.empty()) ||
        (Datagram && E.Bytes.size() > 65507))
      return failure("invalid offline receive event");
    if (E.ReadyAtNS) {
      if (E.Error || *E.ReadyAtNS > uint64_t(INT64_MAX) ||
          *E.ReadyAtNS < PreviousTime)
        return failure("invalid offline receive event time");
      PreviousTime = *E.ReadyAtNS;
    }
    Previous = E.AfterSend;
    Bytes += E.Bytes.size();
  }
  return llvm::Error::success();
}
llvm::Error receiveEnd(llvm::ArrayRef<LinuxNetworkReceive> Events,
                       std::optional<uint64_t> EOFTime,
                       std::optional<uint64_t> QuietTime) {
  uint64_t Last = 0;
  for (const auto &E : Events)
    if (E.ReadyAtNS)
      Last = *E.ReadyAtNS;
  for (auto T : {EOFTime, QuietTime})
    if (T && (*T < Last || *T > uint64_t(INT64_MAX)))
      return failure("invalid offline receive end time");
  // The quiet interval is inclusive; its first unknown nanosecond must fit.
  if (QuietTime && *QuietTime == uint64_t(INT64_MAX))
    return failure("offline receive quiet interval has no finite end");
  return llvm::Error::success();
}
} // namespace
bool hasTimedReceives(const LinuxNetworkOptions &Options) {
  auto Timed = [](const auto &C) {
    return C.ReceiveQuietUntilNS ||
           llvm::any_of(C.ReceiveEvents,
                        [](const auto &E) { return E.ReadyAtNS.has_value(); });
  };
  return llvm::any_of(Options.Connections,
                      [&](const auto &C) {
                        return C.ReceiveEOFAtNS ||
                               C.ReceiveQuietAfterConnectNS || Timed(C);
                      }) ||
         llvm::any_of(Options.DatagramConnections, Timed);
}
uint16_t networkAddressFamily(llvm::ArrayRef<uint8_t> Address) {
  if (Address.size() < 2)
    return 0;
  const auto Family = llvm::support::endian::read16le(Address.data());
  if (Family == 2 && Address.size() == SockaddrInSize &&
      llvm::all_of(Address.drop_front(SinZeroOffset),
                   [](uint8_t V) { return V == 0; }))
    return Family;
  if (Family == 10 && Address.size() == 28)
    return Family;
  return 0;
}
llvm::Error validateNetworkOptions(const LinuxNetworkOptions &Options,
                                   uint64_t *PayloadBytes) {
  using ::neverd::limits::emulation::kMaxNetworkConnections;
  const auto Streams = Options.Connections.size();
  const auto Datagrams = Options.DatagramConnections.size();
  if (Streams > kMaxNetworkConnections ||
      Datagrams > kMaxNetworkConnections - Streams)
    return failure("offline network has too many connection attempts");
  if (const auto &F = Options.TCPConnectFailures) {
    if (!F->Count || !F->Error || !connectError(F->Error))
      return failure("invalid offline TCP connection failure contract");
    if (F->AfterConnections && *F->AfterConnections > Streams)
      return failure("after_connections exceeds the number of TCP connections");
    // Counted failures retain only a uint32_t cursor, not connection entries.
    // The explicit count and the execution budget bound their consumption.
  }
  uint64_t Bytes = 0;
  auto ValidateStream = [&](const LinuxStreamConnection &C) -> llvm::Error {
    if (!networkAddressFamily(C.Peer) || !connectError(C.ConnectErrno) ||
        !C.MaxSend ||
        C.MaxSend > ::neverd::limits::emulation::
                        kLinuxNetworkValidateNetworkOptionsCMaxSendLimit ||
        !C.MaxReceive ||
        C.MaxReceive >
            ::neverd::limits::emulation::
                kLinuxNetworkValidateNetworkOptionsCMaxReceiveLimit ||
        (C.ConnectErrno && (!C.ExpectedSend.empty() || !C.Receive.empty() ||
                            C.ReceiveEOF || !C.ReceiveEvents.empty())) ||
        (!C.Receive.empty() && !C.ReceiveEvents.empty()))
      return failure("invalid offline TCP connection contract");
    const bool Quiet = C.ReceiveQuietUntilNS || C.ReceiveQuietAfterConnectNS;
    if ((C.ReceiveEOFAtNS && !C.ReceiveEOF) ||
        (Quiet && (C.ReceiveEOF || C.ConnectErrno)) ||
        (C.ConnectErrno && C.ReceiveEOFAtNS) ||
        (C.ReceiveQuietUntilNS && C.ReceiveQuietAfterConnectNS))
      return failure("invalid offline TCP receive schedule");
    if (C.ReceiveQuietAfterConnectNS &&
        *C.ReceiveQuietAfterConnectNS >= uint64_t(INT64_MAX))
      return failure("offline receive quiet interval has no finite end");
    if (auto E = receiveEnd(C.ReceiveEvents, C.ReceiveEOFAtNS,
                            C.ReceiveQuietUntilNS))
      return E;
    Bytes += C.ExpectedSend.size() + C.Receive.size();
    if (auto E =
            receiveEvents(C.ReceiveEvents, C.ExpectedSend.size(), false, Bytes))
      return E;
    if (Bytes > ::neverd::limits::emulation::
                    kLinuxNetworkValidateNetworkOptionsBytesLimit)
      return failure("offline network stream byte limit exceeded");
    return llvm::Error::success();
  };
  auto ValidateDatagram = [&](const LinuxDatagramConnection &C) -> llvm::Error {
    if (!networkAddressFamily(C.Peer) || !connectError(C.ConnectErrno) ||
        C.ExpectedSend.size() >
            ::neverd::limits::emulation::
                kLinuxNetworkValidateNetworkOptionsCExpectedSendSizeLimit ||
        (C.ConnectErrno &&
         (!C.ExpectedSend.empty() || !C.ReceiveEvents.empty())))
      return failure("invalid offline UDP connection contract");
    if (networkAddressFamily(C.Peer) == 10 &&
        !llvm::all_of(llvm::ArrayRef(C.Peer).slice(4, 4),
                      [](uint8_t V) { return V == 0; }))
      return failure("offline UDP requires zero IPv6 flow information");
    if (C.ConnectErrno && C.ReceiveQuietUntilNS)
      return failure("invalid offline UDP receive schedule");
    if (auto E = receiveEnd(C.ReceiveEvents, {}, C.ReceiveQuietUntilNS))
      return E;
    for (const auto &Packet : C.ExpectedSend) {
      if (Packet.size() > 65507)
        return failure("offline UDP datagram exceeds the supported size");
      Bytes += Packet.size();
    }
    if (auto E =
            receiveEvents(C.ReceiveEvents, C.ExpectedSend.size(), true, Bytes))
      return E;
    if (Bytes > ::neverd::limits::emulation::
                    kLinuxNetworkValidateNetworkOptionsBytesLimit)
      return failure("offline network byte limit exceeded");
    return llvm::Error::success();
  };
  auto ConnectionError = [](llvm::Error E, llvm::StringRef Protocol,
                            size_t Index) {
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        llvm::formatv("{0} ({1} connection index {2})",
                      llvm::toString(std::move(E)), Protocol, Index)
            .str());
  };
  for (size_t I = 0; I != Streams; ++I)
    if (auto E = ValidateStream(Options.Connections[I]))
      return ConnectionError(std::move(E), "TCP", I);
  for (size_t I = 0; I != Datagrams; ++I)
    if (auto E = ValidateDatagram(Options.DatagramConnections[I]))
      return ConnectionError(std::move(E), "UDP", I);
  if (PayloadBytes)
    *PayloadBytes = Bytes;
  return llvm::Error::success();
}

bool LinuxFiles::isSocket(uint32_t FD) const {
  auto I = Descriptors.find(FD);
  return I != Descriptors.end() &&
         std::holds_alternative<OpenSocket>(*I->second);
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::network(ServiceKind Kind, const ProcessServiceEvent &Event,
                    const std::optional<LinuxNetworkOptions> &Network,
                    ProcessResult &Result, ThreadContext *Thread) {
  using Reply = std::optional<uint64_t>;
  const auto &A = Event.Arguments;
  if (!Options || !Network)
    return unsupported(Result,
                       "socket services require linux_files and linux_network");
  uint64_t TransferSize = A[2];
  if (Kind == ServiceKind::SendTo || Kind == ServiceKind::ReceiveFrom) {
    // import_single_range bounds the iterator before sockfd_lookup.
    TransferSize = std::min(TransferSize, Layout.maxReadWriteCount());
    if (!Layout.containsUserRange(A[1], TransferSize))
      return Reply(uint64_t(0) - BadAddress);
  }
  if (Kind == ServiceKind::Socket) {
    const uint32_t Family = A[0], Type = A[1], Protocol = A[2];
    const auto BaseType = Type & ~uint32_t(OpenCloseOnExec | OpenNonBlock);
    if ((Family != 2 && Family != 10) || (BaseType != 1 && BaseType != 2) ||
        (Protocol != 0 && Protocol != (BaseType == 1 ? 6u : 17u)))
      return unsupported(Result,
                         "only offline IPv4/IPv6 TCP/UDP sockets are modeled");
    const auto FD = nextDescriptor();
    if (FD == Options->DescriptorLimit)
      return Reply(uint64_t(0) - TooManyFiles);
    Descriptors.emplace(FD,
                        std::make_shared<Descriptor>(OpenSocket{Family, Type}));
    opened(FD, Type);
    return Reply(FD);
  }
  const auto I = Descriptors.find(uint32_t(A[0]));
  if (I == Descriptors.end())
    return Reply(uint64_t(0) - BadDescriptor);
  auto *Socket = std::get_if<OpenSocket>(I->second.get());
  if (Kind == ServiceKind::Connect)
    return connectSocket(Socket, A[1], uint32_t(A[2]), *Network, Result);
  if (!Socket)
    return Reply(uint64_t(0) - NotSocket);
  const bool Datagram = (Socket->Flags & 0xf) == 2;
  if (Kind == ServiceKind::SetSocketOption ||
      Kind == ServiceKind::GetSocketOption) {
    const uint32_t Level = A[1], Name = A[2];
    if (Level != 1 || (Name != 20 && Name != 21))
      return unsupported(Result, "unmodeled socket option");
    auto &Seconds =
        Name == 20 ? Socket->ReceiveTimeoutSeconds : Socket->SendTimeoutSeconds;
    auto Accessible = [&](uint64_t Address, uint64_t Size,
                          unsigned Permissions) -> llvm::Expected<bool> {
      if (Address > Layout.UserLimit || Size > Layout.UserLimit - Address)
        return false;
      return CPU.canAccess(Address, Size, Permissions | UserAccessible);
    };
    uint8_t Timeval[16]{};
    if (Kind == ServiceKind::SetSocketOption) {
      if (int32_t(A[4]) < 16)
        return Reply(uint64_t(0) - InvalidArgument);
      auto Readable = Accessible(A[3], 16, Read);
      if (!Readable)
        return Readable.takeError();
      if (!*Readable)
        return Reply(uint64_t(0) - BadAddress);
      if (auto E = CPU.read(A[3], Timeval))
        return std::move(E);
      const int64_t Sec = llvm::support::endian::read64le(Timeval);
      const int64_t Usec = llvm::support::endian::read64le(Timeval + 8);
      if (Usec < 0 || Usec >= 1000000)
        return Reply(uint64_t(0) - 33); // EDOM
      // Whole seconds avoid inventing the guest kernel's HZ and rounding.
      // Keep negative seconds distinct from zero (immediate vs infinite).
      if (Usec || Sec > ::neverd::limits::emulation::kMaxNetworkTimeoutSeconds)
        return unsupported(
            Result, "socket timeout requires whole seconds up to one day");
      Seconds = Sec;
      return Reply(0);
    }
    auto LengthReadable = Accessible(A[4], 4, Read | Write);
    if (!LengthReadable)
      return LengthReadable.takeError();
    if (!*LengthReadable)
      return Reply(uint64_t(0) - BadAddress);
    uint8_t LengthBytes[4];
    if (auto E = CPU.read(A[4], LengthBytes))
      return std::move(E);
    const int32_t Length = llvm::support::endian::read32le(LengthBytes);
    if (Length < 0)
      return Reply(uint64_t(0) - InvalidArgument);
    const uint32_t Count = std::min<uint32_t>(Length, 16);
    if (Count) {
      auto Writable = Accessible(A[3], Count, Write);
      if (!Writable)
        return Writable.takeError();
      if (!*Writable)
        return Reply(uint64_t(0) - BadAddress);
      llvm::support::endian::write64le(Timeval, std::max<int64_t>(Seconds, 0));
      if (auto E = CPU.write(A[3], llvm::ArrayRef(Timeval).take_front(Count)))
        return std::move(E);
    }
    llvm::support::endian::write32le(LengthBytes, Count);
    if (auto E = CPU.write(A[4], LengthBytes))
      return std::move(E);
    return Reply(0);
  }
  if (Kind == ServiceKind::ReceiveFrom)
    return receiveSocket(I->second, A[1], TransferSize, Result, Thread,
                         uint32_t(A[3]), A[4], A[5]);
  // Linux sendto reads addrlen only when a destination address is supplied.
  if (A[4])
    return unsupported(
        Result,
        Datagram ? "UDP explicit destinations require a routing contract"
                 : "TCP explicit peer output or send destination is unmodeled");
  const uint32_t Flags = A[3];
  if (Datagram)
    return transferDatagram(*Socket, true, A[1], TransferSize, Result, Flags);
  // Admitted sends use the supplied byte contract. MSG_NOSIGNAL only affects
  // signal delivery on EPIPE.
  if (Flags & ~uint32_t(0x4000 | 0x40))
    return unsupported(Result, "unmodeled TCP transfer flags");
  return transferSocket(*Socket, true, A[1], TransferSize, Result, Flags);
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::connectSocket(OpenSocket *Socket, uint64_t Address, uint32_t Size,
                          const LinuxNetworkOptions &Network,
                          ProcessResult &Result) {
  using Reply = std::optional<uint64_t>;
  // __sys_connect looks up the FD, then imports the sockaddr before
  // sock_from_file or the protocol's connect operation can report errors.
  using ::neverd::limits::emulation::kLinuxNetworkLinuxFilesNetworkSizeLimit;
  uint8_t Storage[kLinuxNetworkLinuxFilesNetworkSizeLimit];
  if (Size > sizeof(Storage))
    return Reply(uint64_t(0) - InvalidArgument);
  llvm::MutableArrayRef<uint8_t> Peer(Storage, Size);
  if (Size) {
    if (!Layout.containsUserRange(Address, Size))
      return Reply(uint64_t(0) - BadAddress);
    auto Accessible = CPU.canAccess(Address, Size, Read | UserAccessible);
    if (!Accessible)
      return Accessible.takeError();
    if (!*Accessible)
      return Reply(uint64_t(0) - BadAddress);
    if (auto E = CPU.read(Address, Peer))
      return std::move(E);
  }
  if (!Socket)
    return Reply(uint64_t(0) - NotSocket);
  if (Size < sizeof(uint16_t))
    return Reply(uint64_t(0) - InvalidArgument);
  const auto Family = llvm::support::endian::read16le(Peer.data());
  if (Family == 0)
    return unsupported(Result, "AF_UNSPEC socket disconnect is unmodeled");
  const bool Datagram = (Socket->Flags & 0xf) == 2;
  if (Socket->Datagram)
    return unsupported(Result, "UDP reconnect requires a new route contract");
  if (Socket->Connection)
    return Reply(uint64_t(0) - 106); // EISCONN
  if (Socket->Failed)
    return unsupported(Result, "a failed socket must be closed before reuse");
  const bool IPv4 = Socket->Family == 2;
  if (IPv4) {
    if (Size < SockaddrInSize)
      return Reply(uint64_t(0) - InvalidArgument);
    if (Family != Socket->Family)
      return Reply(uint64_t(0) - 97); // EAFNOSUPPORT
    // IPv4 connect uses only the family, port and address after import.
    // Match the local copy against the canonical peer in the offline input.
    Peer = Peer.take_front(SockaddrInSize);
    std::fill(Peer.begin() + SinZeroOffset, Peer.end(), 0);
  }
  if (!Datagram && (Socket->Flags & OpenNonBlock))
    return unsupported(Result,
                       "asynchronous TCP connection completion is unmodeled");
  if (!IPv4 && networkAddressFamily(Peer) != Socket->Family)
    return unsupported(Result, "peer requires a canonical matching sockaddr");
  if (Datagram) {
    if (NextDatagramConnection == Network.DatagramConnections.size() ||
        !Peer.equals(Network.DatagramConnections[NextDatagramConnection].Peer))
      return unsupported(Result,
                         "UDP peer has no matching offline route observation");
    const auto &C = Network.DatagramConnections[NextDatagramConnection++];
    if (C.ConnectErrno) {
      // EINTR can be retried on this description. No successful route or
      // packet state is published by a failed attempt.
      Socket->Failed = C.ConnectErrno != 4;
      return Reply(uint64_t(0) - C.ConnectErrno);
    }
    Socket->Datagram = &C;
    return Reply(0);
  }
  const uint64_t AttemptNumber =
      uint64_t(TCPConnectFailuresConsumed) + NextConnection + 1;
  if (const auto &F = Network.TCPConnectFailures;
      F && NextConnection ==
               F->AfterConnections.value_or(Network.Connections.size())) {
    if (TCPConnectFailuresConsumed < F->Count) {
      ++TCPConnectFailuresConsumed;
      Socket->Failed = true;
      return Reply(uint64_t(0) - F->Error);
    }
    if (NextConnection == Network.Connections.size()) {
      const auto Reason =
          llvm::formatv(
              "TCP connection failure contract exhausted after {0} "
              "supplied failures (attempt {1} has no supplied result), "
              "peer_hex={2}",
              TCPConnectFailuresConsumed, AttemptNumber,
              llvm::toHex(Peer, true))
              .str();
      return unsupported(Result, Reason.c_str());
    }
  }
  const bool MissingResult = NextConnection == Network.Connections.size();
  if (MissingResult || !Peer.equals(Network.Connections[NextConnection].Peer)) {
    const auto Reason =
        llvm::formatv("TCP peer has no matching offline connection attempt "
                      "(attempt {0}, connection index {1} {2}), peer_hex={3}",
                      AttemptNumber, NextConnection,
                      MissingResult ? "has no supplied result"
                                    : "has a different peer",
                      llvm::toHex(Peer, true))
            .str();
    return unsupported(Result, Reason.c_str());
  }
  const auto &C = Network.Connections[NextConnection];
  if (C.ConnectErrno) {
    ++NextConnection;
    Socket->Failed = true;
    return Reply(uint64_t(0) - C.ConnectErrno);
  }
  if (C.ReceiveQuietAfterConnectNS) {
    if (!Clock || !Clock->advancesOnIdle())
      return unsupported(Result,
                         "timed network input requires virtual idle time");
    const uint64_t Start = Clock->elapsed();
    if (*C.ReceiveQuietAfterConnectNS >= uint64_t(INT64_MAX) - Start)
      return unsupported(Result,
                         "offline receive quiet interval has no finite end");
    const uint64_t End = Start + *C.ReceiveQuietAfterConnectNS;
    if (auto E = receiveEnd(C.ReceiveEvents, {}, End))
      return unsupported(Result, llvm::toString(std::move(E)).c_str());
    Socket->ConnectQuietEnd = End;
  }
  Socket->Connection = &C;
  Socket->ConnectionIndex = NextConnection++;
  return Reply(0);
}

std::optional<uint64_t>
LinuxFiles::receiveSocketError(OpenSocket &Socket,
                               const LinuxNetworkReceive &Event,
                               bool MayReturnAgain, ProcessResult &Result) {
  if (Event.Error == 11 && !MayReturnAgain)
    return unsupported(Result,
                       "EAGAIN receive requires nonblocking or timeout state");
  ++Socket.ReceiveEvent;
  return uint64_t(0) - Event.Error;
}

llvm::Expected<std::optional<uint64_t>>
LinuxFiles::transferSocket(OpenSocket &Socket, bool Send, uint64_t Address,
                           uint64_t Size, ProcessResult &Result,
                           uint32_t Flags) {
  using Reply = std::optional<uint64_t>;
  if ((Socket.Flags & 0xf) == 2)
    return transferDatagram(Socket, Send, Address, Size, Result, Flags);
  if (!Socket.Connection)
    return unsupported(Result,
                       "TCP transfer requires a completed offline connection");
  if (!Size)
    return Reply(0);
  const auto &C = *Socket.Connection;
  const LinuxNetworkReceive *Event = nullptr;
  if (!Send && !C.ReceiveEvents.empty() &&
      Socket.ReceiveEvent < C.ReceiveEvents.size()) {
    Event = &C.ReceiveEvents[Socket.ReceiveEvent];
    if (Socket.Sent < Event->AfterSend)
      return unsupported(Result,
                         "TCP receive event awaits declared outgoing bytes");
    assert(!Event->Error && "receive errors complete before data transfer");
  }
  const auto &Bytes = Send ? C.ExpectedSend : Event ? Event->Bytes : C.Receive;
  auto &Position = Send ? Socket.Sent : Socket.Received;
  const uint64_t Remaining = Bytes.size() - Position;
  if (!Send && !Remaining) {
    if (C.ReceiveEOF)
      return Reply(0);
    return unsupported(Result, "TCP receive readiness has no offline input");
  }
  const auto Count = std::min<uint64_t>(Size, Send ? C.MaxSend : C.MaxReceive);
  if (Send && Count > Remaining) {
    const auto Reason =
        llvm::formatv(
            "outgoing TCP stream exceeds its offline contract at "
            "stream offset {0} (request size {1}, size after max_send "
            "{2}, bytes remaining {3}, connection index {4})",
            Position, Size, Count, Remaining, Socket.ConnectionIndex)
            .str();
    return unsupported(Result, Reason.c_str());
  }
  const auto Transfer = std::min(Count, Remaining);
  auto Accessible =
      CPU.canAccess(Address, Transfer, (Send ? Read : Write) | UserAccessible);
  if (!Accessible)
    return Accessible.takeError();
  // Cross-page partial socket transfers are not covered by this atomic
  // offline contract. Do not consume a prefix or claim an errno ordering.
  if (!*Accessible)
    return unsupported(Result,
                       "TCP transfer requires a completely accessible buffer");
  const auto Expected = llvm::ArrayRef(Bytes).slice(Position, Transfer);
  if (Send) {
    std::vector<uint8_t> Actual(Transfer);
    if (auto E = CPU.read(Address, Actual))
      return std::move(E);
    // Skip equal words without reading past either buffer. The byte scan
    // then stops in the first differing word or in the final partial word.
    size_t Prefix = 0;
    while (Actual.size() - Prefix >= sizeof(uint64_t) &&
           std::memcmp(Actual.data() + Prefix, Expected.data() + Prefix,
                       sizeof(uint64_t)) == 0)
      Prefix += sizeof(uint64_t);
    const auto Difference = std::mismatch(Actual.begin() + Prefix, Actual.end(),
                                          Expected.begin() + Prefix);
    if (Difference.first != Actual.end()) {
      const auto Offset = Difference.first - Actual.begin();
      const auto Reason =
          llvm::formatv(
              "outgoing TCP bytes differ from the offline contract at "
              "stream offset {0} (buffer offset {1}): expected {2:x2}, "
              "actual {3:x2} (connection index {4})",
              Position + Offset, Offset, *Difference.second, *Difference.first,
              Socket.ConnectionIndex)
              .str();
      return unsupported(Result, Reason.c_str());
    }
  } else if (auto E = CPU.write(Address, Expected))
    return std::move(E);
  Position += Transfer;
  if (Event && Position == Bytes.size()) {
    ++Socket.ReceiveEvent;
    Position = 0;
  }
  return Reply(Transfer);
}
} // namespace neverd::emulation::linux_model
