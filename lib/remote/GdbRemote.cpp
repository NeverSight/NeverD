//===- GdbRemote.cpp - GDB remote serial protocol client ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The client side of the GDB remote serial protocol, as GDB's manual
/// ("Remote Protocol") describes it: packet framing and acknowledgement,
/// run-length encoding and binary escapes, qSupported, QStartNoAckMode,
/// qXfer reads of the target description and of the auxiliary vector, '?',
/// 'g', 'p', 'P', 'm', 'M', 'Z'/'z', 'vCont' or 'c'/'s', the interrupt byte,
/// qfThreadInfo, 'Hg', 'D' and 'k', and the stop replies 'S', 'T', 'W', 'X'
/// and the console output 'O' before them. It also reads what LLDB's stubs
/// add, as LLDB's notes on its extensions to the protocol
/// (lldb-gdb-remote.txt) describe them: a register's offset and the
/// registers it is part of in the target description, a stop's reason and
/// description, the native-signals feature, and qProcessInfo's byte order
/// and system.
//===----------------------------------------------------------------------===//

#include "neverd/remote/GdbRemote.h"

#include "neverd/remote/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <mutex>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#else
extern char **environ;
#endif
#endif

namespace neverd::remote {
namespace {

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "remote: " + Message);
}

/// A wait for the stub that ran out.
class TimedOut : public llvm::ErrorInfo<TimedOut> {
public:
  static char ID;
  explicit TimedOut(std::chrono::milliseconds Wait) : Wait(Wait) {}
  void log(llvm::raw_ostream &OS) const override {
    OS << "remote: the stub sent nothing within " << Wait.count() << " ms";
  }
  std::error_code convertToErrorCode() const override {
    return std::make_error_code(std::errc::timed_out);
  }

private:
  std::chrono::milliseconds Wait;
};
char TimedOut::ID;

/// SIGTRAP, in GDB's numbering and every host's.
constexpr unsigned kTrapSignal = 5;
/// The auxiliary vector's end and its entry address (AT_NULL, AT_ENTRY).
constexpr uint64_t kAuxvNull = 0;
constexpr uint64_t kAuxvEntry = 9;

#ifdef _WIN32
using SocketHandle = SOCKET;
const SocketHandle kNoSocket = INVALID_SOCKET;
void closeSocket(SocketHandle S) { closesocket(S); }
int lastError() { return WSAGetLastError(); }
bool startSockets() {
  static std::once_flag Once;
  static bool Started = false;
  std::call_once(Once, [] {
    WSADATA Data;
    Started = WSAStartup(MAKEWORD(2, 2), &Data) == 0;
  });
  return Started;
}
#else
using SocketHandle = int;
const SocketHandle kNoSocket = -1;
// A stub that has gone gives an error, no signal: by the send's flag, or on
// hosts without it by the socket's option.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
void closeSocket(SocketHandle S) { ::close(S); }
int lastError() { return errno; }
bool startSockets() { return true; }
#endif

/// Wait until \p S may be read (or written, \p Write) within \p Timeout.
bool ready(SocketHandle S, bool Write, std::chrono::milliseconds Timeout) {
#ifdef _WIN32
  // A connection that fails shows among the exceptions, not the writes.
  fd_set Set, Failed;
  FD_ZERO(&Set);
  FD_SET(S, &Set);
  FD_ZERO(&Failed);
  FD_SET(S, &Failed);
  timeval Wait;
  Wait.tv_sec = long(Timeout.count() / 1000);
  Wait.tv_usec = long((Timeout.count() % 1000) * 1000);
  return select(0, Write ? nullptr : &Set, Write ? &Set : nullptr,
                Write ? &Failed : nullptr, &Wait) > 0;
#else
  pollfd P{S, short(Write ? POLLOUT : POLLIN), 0};
  int Result;
  do
    Result = ::poll(&P, 1, int(Timeout.count()));
  while (Result < 0 && errno == EINTR);
  return Result > 0;
#endif
}

class SocketTransport final : public Transport {
public:
  explicit SocketTransport(SocketHandle S) : S(S) {
#ifdef SO_NOSIGPIPE
    int On = 1;
    setsockopt(S, SOL_SOCKET, SO_NOSIGPIPE, &On, sizeof On);
#endif
  }
  ~SocketTransport() override { closeSocket(S); }

  llvm::Error write(llvm::StringRef Bytes) override {
    while (!Bytes.empty()) {
#ifdef _WIN32
      const int Sent = ::send(S, Bytes.data(), int(Bytes.size()), 0);
#else
      const ssize_t Sent = ::send(S, Bytes.data(), Bytes.size(), kSendFlags);
      if (Sent < 0 && errno == EINTR)
        continue;
#endif
      if (Sent <= 0)
        return failure("the connection to the stub failed while writing (" +
                       llvm::Twine(lastError()) + ")");
      Bytes = Bytes.drop_front(size_t(Sent));
    }
    return llvm::Error::success();
  }

  llvm::Expected<std::string> read(std::chrono::milliseconds Timeout) override {
    if (!ready(S, /*Write=*/false, Timeout))
      return std::string();
    char Buffer[4096];
#ifdef _WIN32
    const int Got = ::recv(S, Buffer, int(sizeof Buffer), 0);
#else
    ssize_t Got;
    do
      Got = ::recv(S, Buffer, sizeof Buffer, 0);
    while (Got < 0 && errno == EINTR);
#endif
    if (Got == 0)
      return failure("the stub closed the connection");
    if (Got < 0)
      return failure("the connection to the stub failed while reading (" +
                     llvm::Twine(lastError()) + ")");
    return std::string(Buffer, size_t(Got));
  }

private:
  SocketHandle S;
};

#ifndef _WIN32
/// A command whose standard input and output are one end of a socket pair;
/// the other end is the stream.
class CommandTransport final : public Transport {
public:
  CommandTransport(SocketHandle S, pid_t Command)
      : S(S), Stream(std::make_unique<SocketTransport>(S)), Command(Command) {}
  ~CommandTransport() override {
    // Its input ends: the command leaves by itself, what it still writes
    // read and dropped, or is ended with the group it leads.
    ::shutdown(S, SHUT_WR);
    int Status = 0;
    bool Left = false;
    for (unsigned Waited = 0;
         !Left && Waited < limits::remote::kCommandExitMilliseconds;
         Waited += 10) {
      char Dropped[4096];
      if (ready(S, /*Write=*/false, std::chrono::milliseconds(10)))
        (void)::recv(S, Dropped, sizeof Dropped, 0);
      Left = ::waitpid(Command, &Status, WNOHANG) != 0;
    }
    Stream.reset();
    if (Left)
      return;
    ::kill(-Command, SIGKILL);
    ::kill(Command, SIGKILL);
    ::waitpid(Command, &Status, 0);
  }

  llvm::Error write(llvm::StringRef Bytes) override {
    return Stream->write(Bytes);
  }
  llvm::Expected<std::string> read(std::chrono::milliseconds Timeout) override {
    return Stream->read(Timeout);
  }

private:
  SocketHandle S;
  std::unique_ptr<SocketTransport> Stream;
  pid_t Command;
};
#endif

/// Connect \p S to \p Address within \p Timeout.
bool connectWithin(SocketHandle S, const sockaddr *Address, socklen_t Size,
                   std::chrono::milliseconds Timeout) {
#ifdef _WIN32
  u_long On = 1, Off = 0;
  ioctlsocket(S, FIONBIO, &On);
  const bool Started =
      ::connect(S, Address, Size) == 0 || WSAGetLastError() == WSAEWOULDBLOCK;
  bool Connected = Started && ready(S, /*Write=*/true, Timeout);
  if (Connected) {
    int Error = 0, Length = sizeof Error;
    Connected = getsockopt(S, SOL_SOCKET, SO_ERROR,
                           reinterpret_cast<char *>(&Error), &Length) == 0 &&
                Error == 0;
  }
  ioctlsocket(S, FIONBIO, &Off);
  return Connected;
#else
  const int Flags = ::fcntl(S, F_GETFL, 0);
  ::fcntl(S, F_SETFL, Flags | O_NONBLOCK);
  const bool Started = ::connect(S, Address, Size) == 0 || errno == EINPROGRESS;
  bool Connected = Started && ready(S, /*Write=*/true, Timeout);
  if (Connected) {
    int Error = 0;
    socklen_t Length = sizeof Error;
    Connected = ::getsockopt(S, SOL_SOCKET, SO_ERROR, &Error, &Length) == 0 &&
                Error == 0;
  }
  ::fcntl(S, F_SETFL, Flags);
  return Connected;
#endif
}

int hexDigit(char C) {
  return llvm::isHexDigit(C) ? int(llvm::hexDigitValue(C)) : -1;
}

/// Bytes from their hexadecimal digits; a pair of 'x' is a byte the stub
/// has no value of, which makes the whole value unknown.
std::optional<std::vector<uint8_t>> fromHexBytes(llvm::StringRef Hex,
                                                 bool &Unknown) {
  if (Hex.size() % 2)
    return std::nullopt;
  std::vector<uint8_t> Out;
  for (size_t K = 0; K < Hex.size(); K += 2) {
    if (Hex[K] == 'x' && Hex[K + 1] == 'x') {
      Unknown = true;
      Out.push_back(0);
      continue;
    }
    const int Hi = hexDigit(Hex[K]), Lo = hexDigit(Hex[K + 1]);
    if (Hi < 0 || Lo < 0)
      return std::nullopt;
    Out.push_back(uint8_t(Hi << 4 | Lo));
  }
  return Out;
}

llvm::Error replyError(const llvm::Twine &What, llvm::StringRef Reply) {
  if (Reply.empty())
    return failure("the stub does not support " + What);
  if (Reply.size() == 3 && Reply[0] == 'E')
    return failure("the stub refused " + What + " (error " +
                   Reply.drop_front() + ")");
  return failure("the stub answered " + What + " with '" +
                 Reply.take_front(64) + "'");
}

/// \p Text with XML's five named characters written out.
std::string unescapeXML(llvm::StringRef Text) {
  static constexpr std::pair<llvm::StringLiteral, char> Named[] = {
      {"&amp;", '&'},
      {"&lt;", '<'},
      {"&gt;", '>'},
      {"&quot;", '"'},
      {"&apos;", '\''}};
  std::string Out;
  while (!Text.empty()) {
    bool Taken = false;
    for (const auto &[Name, Character] : Named)
      if (Text.consume_front(Name)) {
        Out.push_back(Character);
        Taken = true;
        break;
      }
    if (Taken)
      continue;
    Out.push_back(Text.front());
    Text = Text.drop_front();
  }
  return Out;
}

/// Visit each tag of the XML \p Text with its element's name, the tag's
/// text and what follows it. A comment may hold tags, as QEMU's
/// descriptions comment registers out: none of them counts.
llvm::Error eachTag(
    llvm::StringRef Text,
    llvm::function_ref<llvm::Error(llvm::StringRef Element, llvm::StringRef Tag,
                                   llvm::StringRef After)>
        Visit) {
  llvm::StringRef Rest = Text;
  while (true) {
    const size_t Open = Rest.find('<');
    if (Open == llvm::StringRef::npos)
      return llvm::Error::success();
    if (Rest.substr(Open).starts_with("<!--")) {
      const size_t End = Rest.find("-->", Open + 4);
      if (End == llvm::StringRef::npos)
        return llvm::Error::success();
      Rest = Rest.drop_front(End + 3);
      continue;
    }
    const size_t Close = Rest.find('>', Open);
    if (Close == llvm::StringRef::npos)
      return llvm::Error::success();
    const llvm::StringRef Tag = Rest.slice(Open + 1, Close);
    Rest = Rest.drop_front(Close + 1);
    if (llvm::Error E = Visit(
            Tag.take_until([](char C) { return llvm::isSpace(C) || C == '/'; }),
            Tag, Rest))
      return E;
  }
}

/// The value of attribute \p Name of the XML tag \p Tag.
std::optional<std::string> attribute(llvm::StringRef Tag,
                                     llvm::StringRef Name) {
  for (size_t At = Tag.find(Name); At != llvm::StringRef::npos;
       At = Tag.find(Name, At + 1)) {
    if (At > 0 && !llvm::isSpace(Tag[At - 1]))
      continue;
    llvm::StringRef Rest = Tag.drop_front(At + Name.size()).ltrim();
    if (!Rest.consume_front("="))
      continue;
    Rest = Rest.ltrim();
    if (Rest.empty() || (Rest[0] != '"' && Rest[0] != '\''))
      continue;
    const char Quote = Rest[0];
    Rest = Rest.drop_front();
    const size_t End = Rest.find(Quote);
    if (End == llvm::StringRef::npos)
      return std::nullopt;
    return Rest.take_front(End).str();
  }
  return std::nullopt;
}

} // namespace

llvm::Expected<std::unique_ptr<Transport>>
Transport::connect(llvm::StringRef Spec, std::chrono::milliseconds Timeout) {
  if (!startSockets())
    return failure("the host's sockets do not start");
  if (Spec.consume_front("unix:")) {
#ifdef _WIN32
    return failure("a Unix socket needs a POSIX host");
#else
    sockaddr_un Address{};
    Address.sun_family = AF_UNIX;
    if (Spec.empty())
      return failure("unix: names no socket's path");
    if (Spec.size() >= sizeof Address.sun_path)
      return failure("the Unix socket path " + Spec + " is too long");
    std::memcpy(Address.sun_path, Spec.data(), Spec.size());
    const SocketHandle S = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (S == kNoSocket)
      return failure("a Unix socket does not open");
    if (!connectWithin(S, reinterpret_cast<sockaddr *>(&Address),
                       sizeof Address, Timeout)) {
      closeSocket(S);
      return failure("nothing listens at the Unix socket " + Spec);
    }
    return std::make_unique<SocketTransport>(S);
#endif
  }
  // host:port, the host perhaps empty (this host) or a bracketed IPv6 one.
  const size_t Colon = Spec.rfind(':');
  if (Colon == llvm::StringRef::npos)
    return failure("the stub " + Spec + " is no host:port");
  std::string Host = Spec.take_front(Colon).str();
  const std::string Port = Spec.drop_front(Colon + 1).str();
  if (Host.size() >= 2 && Host.front() == '[' && Host.back() == ']')
    Host = Host.substr(1, Host.size() - 2);
  if (Host.empty())
    Host = "127.0.0.1";
  addrinfo Hints{};
  Hints.ai_family = AF_UNSPEC;
  Hints.ai_socktype = SOCK_STREAM;
  addrinfo *Found = nullptr;
  if (getaddrinfo(Host.c_str(), Port.c_str(), &Hints, &Found) != 0 || !Found)
    return failure("the stub's address " + Spec + " does not resolve");
  for (addrinfo *A = Found; A; A = A->ai_next) {
    const SocketHandle S =
        ::socket(A->ai_family, A->ai_socktype, A->ai_protocol);
    if (S == kNoSocket)
      continue;
    if (connectWithin(S, A->ai_addr, socklen_t(A->ai_addrlen), Timeout)) {
      freeaddrinfo(Found);
      int On = 1;
      setsockopt(S, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char *>(&On),
                 sizeof On);
      return std::make_unique<SocketTransport>(S);
    }
    closeSocket(S);
  }
  freeaddrinfo(Found);
  return failure("nothing listens at " + Spec);
}

llvm::Expected<std::unique_ptr<Transport>>
Transport::spawn(llvm::ArrayRef<std::string> Command) {
  if (Command.empty())
    return failure("no stub command is given");
#ifdef _WIN32
  return failure("a stub command needs a POSIX host");
#else
  int Pair[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM, 0, Pair) != 0)
    return failure("a socket pair does not open (" + llvm::Twine(errno) + ")");
  // The command's input and output are one end; this end stays here.
  ::fcntl(Pair[0], F_SETFD, FD_CLOEXEC);
  posix_spawn_file_actions_t Actions;
  posix_spawn_file_actions_init(&Actions);
  posix_spawn_file_actions_adddup2(&Actions, Pair[1], STDIN_FILENO);
  posix_spawn_file_actions_adddup2(&Actions, Pair[1], STDOUT_FILENO);
  if (Pair[1] != STDIN_FILENO && Pair[1] != STDOUT_FILENO)
    posix_spawn_file_actions_addclose(&Actions, Pair[1]);
  // It leads a group of its own, which ends with it.
  posix_spawnattr_t Attributes;
  posix_spawnattr_init(&Attributes);
  posix_spawnattr_setflags(&Attributes, POSIX_SPAWN_SETPGROUP);
  posix_spawnattr_setpgroup(&Attributes, 0);
  std::vector<char *> Arguments;
  for (const std::string &Argument : Command)
    Arguments.push_back(const_cast<char *>(Argument.c_str()));
  Arguments.push_back(nullptr);
#ifdef __APPLE__
  char **Environment = *_NSGetEnviron();
#else
  char **Environment = environ;
#endif
  pid_t Child = 0;
  const int Failed = ::posix_spawnp(&Child, Arguments[0], &Actions, &Attributes,
                                    Arguments.data(), Environment);
  posix_spawnattr_destroy(&Attributes);
  posix_spawn_file_actions_destroy(&Actions);
  ::close(Pair[1]);
  if (Failed) {
    ::close(Pair[0]);
    return failure("the stub command " + Command.front() +
                   " does not start: " + std::strerror(Failed));
  }
  return std::make_unique<CommandTransport>(Pair[0], Child);
#endif
}

std::string frame(llvm::StringRef Data) {
  std::string Body;
  for (char C : Data) {
    if (C == '#' || C == '$' || C == '}' || C == '*') {
      Body.push_back('}');
      Body.push_back(char(C ^ 0x20));
    } else {
      Body.push_back(C);
    }
  }
  uint8_t Sum = 0;
  for (char C : Body)
    Sum += uint8_t(C);
  return "$" + Body + "#" + llvm::utohexstr(Sum, /*LowerCase=*/true, 2);
}

llvm::Expected<std::string> expand(llvm::StringRef Data) {
  // Runs first: '*' and a count repeat the byte before it.
  std::string Runs;
  for (size_t K = 0; K < Data.size(); ++K) {
    if (Data[K] != '*') {
      Runs.push_back(Data[K]);
      continue;
    }
    if (Runs.empty() || K + 1 >= Data.size())
      return failure("a reply's run repeats nothing");
    const int Count = int(uint8_t(Data[K + 1])) - 29;
    if (Count < 0)
      return failure("a reply's run has a count below zero");
    Runs.append(size_t(Count), Runs.back());
    ++K;
  }
  // Then escapes: '}' and a byte XORed with 0x20.
  std::string Out;
  for (size_t K = 0; K < Runs.size(); ++K) {
    if (Runs[K] != '}') {
      Out.push_back(Runs[K]);
      continue;
    }
    if (K + 1 >= Runs.size())
      return failure("a reply ends in an escape");
    Out.push_back(char(Runs[++K] ^ 0x20));
  }
  return Out;
}

llvm::Expected<StopReply> parseStop(llvm::StringRef Reply) {
  if (Reply.size() < 3 || !llvm::is_contained("STWX", Reply[0]) ||
      hexDigit(Reply[1]) < 0 || hexDigit(Reply[2]) < 0)
    return failure("the stub's stop reply is '" + Reply.take_front(64) + "'");
  StopReply R;
  R.Code = unsigned(hexDigit(Reply[1]) << 4 | hexDigit(Reply[2]));
  R.Type = Reply[0] == 'W'   ? StopReply::Exited
           : Reply[0] == 'X' ? StopReply::Terminated
                             : StopReply::Signal;
  llvm::StringRef Rest = Reply.drop_front(3);
  while (!Rest.empty()) {
    llvm::StringRef Pair;
    std::tie(Pair, Rest) = Rest.split(';');
    if (Pair.empty())
      continue;
    const auto [Key, Value] = Pair.split(':');
    R.Pairs[Key.str()] = Value.str();
    uint64_t Number = 0;
    if (Key == "thread") {
      // A multiprocess id is "p<pid>.<tid>".
      llvm::StringRef Id = Value;
      if (Id.consume_front("p"))
        Id = Id.split('.').second;
      if (!Id.getAsInteger(16, Number))
        R.Thread = Number;
    } else if ((Key == "watch" || Key == "rwatch" || Key == "awatch") &&
               !Value.getAsInteger(16, Number)) {
      R.WatchAddress = Number;
    }
  }
  // lldb's stubs name a watchpoint's address in the stop's description:
  // the text "address index address-hit" in hexadecimal digits.
  if (const auto Reason = R.Pairs.find("reason");
      !R.WatchAddress && Reason != R.Pairs.end() &&
      Reason->second == "watchpoint") {
    std::string Text;
    uint64_t Address = 0;
    if (const auto Description = R.Pairs.find("description");
        Description != R.Pairs.end() &&
        llvm::tryGetFromHex(Description->second, Text) &&
        !llvm::StringRef(Text).split(' ').first.getAsInteger(10, Address))
      R.WatchAddress = Address;
  }
  return R;
}

Session::Session(std::unique_ptr<Transport> Stream,
                 std::chrono::milliseconds Timeout)
    : Stream(std::move(Stream)), Timeout(Timeout) {}

llvm::Error Session::send(llvm::StringRef Packet) {
  const std::string Framed = frame(Packet);
  for (unsigned Try = 0; Try < limits::remote::kMaxRetransmits; ++Try) {
    if (llvm::Error E = Stream->write(Framed))
      return E;
    if (!Acknowledging)
      return llvm::Error::success();
    // Its acknowledgement: '+', or '-' to send it again.
    while (true) {
      if (Pending.empty()) {
        llvm::Expected<std::string> More = Stream->read(Timeout);
        if (!More)
          return More.takeError();
        if (More->empty())
          return llvm::make_error<TimedOut>(Timeout);
        Pending += *More;
      }
      const char C = Pending.front();
      if (C == '+') {
        Pending.erase(0, 1);
        return llvm::Error::success();
      }
      if (C == '-') {
        Pending.erase(0, 1);
        break;
      }
      // A reply before its acknowledgement: keep it for receive().
      if (C == '$' || C == '%')
        return llvm::Error::success();
      Pending.erase(0, 1);
    }
  }
  return failure("the stub refused packet '" + Packet.take_front(32) + "' " +
                 llvm::Twine(limits::remote::kMaxRetransmits) + " times");
}

llvm::Expected<std::string> Session::receive(std::chrono::milliseconds Wait) {
  while (true) {
    const size_t Start = Pending.find_first_of("$%");
    const size_t Hash = Start == std::string::npos ? std::string::npos
                                                   : Pending.find('#', Start);
    if (Start == std::string::npos || Hash == std::string::npos ||
        Pending.size() < Hash + 3) {
      if (Pending.size() > limits::remote::kMaxPacketBytes)
        return failure("the stub sent more than " +
                       llvm::Twine(limits::remote::kMaxPacketBytes) +
                       " bytes without a whole packet");
      llvm::Expected<std::string> More = Stream->read(Wait);
      if (!More)
        return More.takeError();
      if (More->empty())
        return llvm::make_error<TimedOut>(Wait);
      Pending += *More;
      continue;
    }
    const bool Notification = Pending[Start] == '%';
    const std::string Body = Pending.substr(Start + 1, Hash - Start - 1);
    const std::string Sum = Pending.substr(Hash + 1, 2);
    Pending.erase(0, Hash + 3);
    // An asynchronous notification is none of the replies awaited.
    if (Notification)
      continue;
    uint8_t Computed = 0;
    for (char C : Body)
      Computed += uint8_t(C);
    const int Hi = hexDigit(Sum[0]), Lo = hexDigit(Sum[1]);
    const bool Good = Hi >= 0 && Lo >= 0 && uint8_t(Hi << 4 | Lo) == Computed;
    if (Acknowledging) {
      if (llvm::Error E = Stream->write(Good ? "+" : "-"))
        return std::move(E);
      if (!Good)
        continue;
    }
    // Without acknowledgements nothing asks for the reply again.
    if (!Good)
      return failure("a reply's checksum does not match its data");
    return expand(Body);
  }
}

llvm::Expected<std::string> Session::request(llvm::StringRef Packet) {
  if (llvm::Error E = send(Packet))
    return std::move(E);
  return receive(Timeout);
}

llvm::Expected<std::string> Session::readObject(llvm::StringRef Object,
                                                llvm::StringRef Annex) {
  std::string Text;
  const uint64_t Part = std::max<uint64_t>(PacketBytes / 2, 64);
  while (true) {
    llvm::Expected<std::string> Reply =
        request(("qXfer:" + Object + ":read:" + Annex + ":" +
                 llvm::utohexstr(Text.size()) + "," + llvm::utohexstr(Part))
                    .str());
    if (!Reply)
      return Reply.takeError();
    if (Reply->empty() || ((*Reply)[0] != 'm' && (*Reply)[0] != 'l'))
      return replyError("reading " + Object + " " + Annex, *Reply);
    Text.append(*Reply, 1);
    if ((*Reply)[0] == 'l')
      return Text;
    if (Reply->size() == 1)
      return failure("the stub's " + Object + " " + Annex +
                     " goes on without data");
    if (Text.size() > limits::remote::kMaxObjectBytes)
      return failure("the stub's " + Object + " " + Annex + " is larger than " +
                     llvm::Twine(limits::remote::kMaxObjectBytes) + " bytes");
  }
}

SignalNumbers Session::signalNumbers() const {
  const auto It = Features.find("native-signals");
  if (It == Features.end() || It->second != "+")
    return SignalNumbers::GDB;
  // Linux numbers its signals otherwise on these architectures.
  static constexpr llvm::StringLiteral OwnTables[] = {"mips", "sparc", "alpha",
                                                      "hppa", "parisc"};
  const bool General = llvm::none_of(OwnTables, [&](llvm::StringRef Name) {
    return llvm::StringRef(Architecture).contains(Name);
  });
  return System == "linux" && General ? SignalNumbers::Linux
                                      : SignalNumbers::Host;
}

llvm::Error Session::live() const {
  if (Ended)
    return failure("the program has ended");
  if (Running)
    return failure("the program is running: wait for its stop or interrupt "
                   "it first");
  return llvm::Error::success();
}

llvm::Error Session::start() {
  llvm::Expected<std::string> Reply =
      request("qSupported:swbreak+;hwbreak+;vContSupported+;"
              "xmlRegisters=i386,arm,aarch64");
  if (!Reply)
    return Reply.takeError();
  for (llvm::StringRef Rest = *Reply; !Rest.empty();) {
    llvm::StringRef Item;
    std::tie(Item, Rest) = Rest.split(';');
    if (Item.empty())
      continue;
    if (Item.contains('=')) {
      const auto [Key, Value] = Item.split('=');
      Features[Key.str()] = Value.str();
    } else if (Item.ends_with("+") || Item.ends_with("-") ||
               Item.ends_with("?")) {
      Features[Item.drop_back().str()] = Item.take_back().str();
    } else {
      Features[Item.str()] = "+";
    }
  }
  if (auto It = Features.find("PacketSize"); It != Features.end()) {
    uint64_t Size = 0;
    if (!llvm::StringRef(It->second).getAsInteger(16, Size) && Size >= 64)
      PacketBytes = std::min<uint64_t>(Size, limits::remote::kMaxPacketBytes);
  }
  if (auto It = Features.find("QStartNoAckMode");
      It != Features.end() && It->second == "+") {
    llvm::Expected<std::string> Ok = request("QStartNoAckMode");
    if (!Ok)
      return Ok.takeError();
    if (*Ok == "OK")
      Acknowledging = false;
  }
  llvm::Expected<std::string> Cont = request("vCont?");
  if (!Cont)
    return Cont.takeError();
  if (llvm::StringRef(*Cont).starts_with("vCont"))
    Features["vCont"] = *Cont;
  return readDescription();
}

llvm::Error Session::readDescription() {
  if (auto It = Features.find("qXfer:features:read");
      It == Features.end() || It->second != "+")
    return failure("the stub describes no registers (qXfer:features:read)");
  struct Found {
    Register R;
    std::optional<unsigned> Number, Offset, Container;
  };
  std::vector<Found> Listed;
  std::vector<std::string> Files{"target.xml"};
  // The types a description defines as vectors and unions: no general
  // register has one.
  std::vector<std::string> VectorTypes;
  for (size_t F = 0; F < Files.size(); ++F) {
    if (F >= limits::remote::kMaxDescriptionFiles)
      return failure("the target description includes more than " +
                     llvm::Twine(limits::remote::kMaxDescriptionFiles) +
                     " files");
    llvm::Expected<std::string> Text = readObject("features", Files[F]);
    if (!Text)
      return Text.takeError();
    // Each tag: <architecture>, <xi:include href=...>, <vector>, <union>,
    // <reg ...>.
    if (llvm::Error E = eachTag(
            *Text,
            [&](llvm::StringRef Element, llvm::StringRef Tag,
                llvm::StringRef After) -> llvm::Error {
              if (Element == "architecture") {
                Architecture = After.take_until([](char C) { return C == '<'; })
                                   .trim()
                                   .str();
              } else if (Element == "xi:include") {
                if (std::optional<std::string> Href = attribute(Tag, "href"))
                  if (!llvm::is_contained(Files, *Href))
                    Files.push_back(*Href);
              } else if (Element == "vector" || Element == "union") {
                if (std::optional<std::string> Id = attribute(Tag, "id"))
                  VectorTypes.push_back(*Id);
              } else if (Element == "reg") {
                std::optional<std::string> Name = attribute(Tag, "name");
                std::optional<std::string> Bits = attribute(Tag, "bitsize");
                Found Item;
                if (!Name || !Bits ||
                    llvm::StringRef(*Bits).getAsInteger(10, Item.R.Bits) ||
                    !Item.R.Bits || Item.R.Bits % 8)
                  return failure(
                      "the target description holds a register without "
                      "a name or a size of whole bytes");
                Item.R.Name = *Name;
                const auto Number = [&](llvm::StringRef Key,
                                        std::optional<unsigned> &To,
                                        unsigned Radix) -> llvm::Error {
                  std::optional<std::string> Text = attribute(Tag, Key);
                  if (!Text)
                    return llvm::Error::success();
                  // value_regnums lists the registers it is part of, in
                  // decimal; the first holds it.
                  llvm::StringRef First =
                      llvm::StringRef(*Text).split(',').first;
                  unsigned Value = 0;
                  if (First.getAsInteger(Radix, Value))
                    return failure("register " + *Name + " has the " + Key +
                                   " " + *Text);
                  To = Value;
                  return llvm::Error::success();
                };
                if (llvm::Error E = Number("regnum", Item.Number, 10))
                  return E;
                if (llvm::Error E = Number("offset", Item.Offset, 10))
                  return E;
                if (llvm::Error E = Number("value_regnums", Item.Container, 10))
                  return E;
                Item.R.Group = attribute(Tag, "group").value_or("");
                Item.R.Type =
                    attribute(Tag, "type")
                        .value_or(attribute(Tag, "encoding").value_or(""));
                Item.R.Generic = attribute(Tag, "generic").value_or("");
                Item.R.Derived = Item.Container.has_value();
                Listed.push_back(std::move(Item));
              }
              return llvm::Error::success();
            }))
      return E;
  }
  if (Listed.empty())
    return failure("the target description names no registers");
  // Numbers follow the last given, from 0.
  unsigned Next = 0;
  for (Found &Item : Listed) {
    Item.R.Number = Item.Number.value_or(Next);
    Next = Item.R.Number + 1;
  }
  llvm::stable_sort(Listed, [](const Found &A, const Found &B) {
    return A.R.Number < B.R.Number;
  });
  // 'g' gives each register at its offset, or after those numbered below
  // it; a part of another register lies where that one does.
  unsigned End = 0;
  for (Found &Item : Listed) {
    if (Item.Offset) {
      Item.R.Offset = *Item.Offset;
    } else if (!Item.R.Derived) {
      Item.R.Offset = End;
    } else {
      const auto Holder = llvm::find_if(Listed, [&](const Found &Other) {
        return Other.R.Number == *Item.Container;
      });
      if (Holder == Listed.end())
        return failure("register " + Item.R.Name +
                       " is part of a register the description lacks");
      Item.R.Offset = Holder->Offset.value_or(Holder->R.Offset);
    }
    if (!Item.R.Derived)
      End = std::max(End, Item.R.Offset + Item.R.Bits / 8);
  }
  static constexpr llvm::StringLiteral FloatTypes[] = {
      "ieee_half", "ieee_single", "ieee_double", "ieee_quad", "bfloat16",
      "i387_ext",  "arm_fpa_ext", "ieee754",     "vector"};
  for (Found &Item : Listed) {
    Register &R = Item.R;
    if (!R.Group.empty())
      R.General = llvm::StringRef(R.Group).contains_insensitive("general");
    else
      R.General = !llvm::is_contained(FloatTypes, R.Type) &&
                  !llvm::is_contained(VectorTypes, R.Type);
    Registers.push_back(std::move(R));
  }
  // The byte order: GDB's for the architecture when no program says
  // otherwise, unless the stub says its own (lldb's qProcessInfo).
  static constexpr llvm::StringLiteral BigByDefault[] = {
      "mips", "powerpc", "rs6000", "sparc",     "s390",
      "m68k", "hppa",    "or1k",   "microblaze"};
  LittleEndian = llvm::none_of(BigByDefault, [&](llvm::StringRef Name) {
    return llvm::StringRef(Architecture).contains(Name);
  });
  llvm::Expected<std::string> Info = request("qProcessInfo");
  if (!Info)
    return Info.takeError();
  for (llvm::StringRef Rest = *Info; !Rest.empty();) {
    llvm::StringRef Pair;
    std::tie(Pair, Rest) = Rest.split(';');
    const auto [Key, Value] = Pair.split(':');
    if (Key == "ostype")
      System = Value.str();
    if (Key != "endian" || (Value != "little" && Value != "big"))
      continue;
    LittleEndian = Value == "little";
    ByteOrderStated = true;
  }
  return llvm::Error::success();
}

const Register *Session::programCounterRegister() const {
  for (const Register &R : Registers)
    if (R.Generic == "pc")
      return &R;
  for (llvm::StringRef Name : {"pc", "rip", "eip", "pswa"})
    for (const Register &R : Registers)
      if (R.Name == Name)
        return &R;
  return nullptr;
}

llvm::Expected<StopReply> Session::stop(std::chrono::milliseconds Wait) {
  std::string Output;
  while (true) {
    llvm::Expected<std::string> Reply = receive(Wait);
    if (!Reply)
      return Reply.takeError();
    // Console output: 'O' and its hexadecimal text, until the stop.
    if (Reply->size() > 1 && (*Reply)[0] == 'O' && *Reply != "OK") {
      bool Unknown = false;
      if (std::optional<std::vector<uint8_t>> Text =
              fromHexBytes(llvm::StringRef(*Reply).drop_front(), Unknown))
        Output.append(Text->begin(), Text->end());
      continue;
    }
    llvm::Expected<StopReply> R = parseStop(*Reply);
    if (!R)
      return R.takeError();
    R->Output = std::move(Output);
    if (R->Thread)
      CurrentThread = R->Thread;
    Ended = R->Type != StopReply::Signal;
    Running = false;
    return R;
  }
}

llvm::Expected<StopReply> Session::stopReason() {
  if (llvm::Error E = send("?"))
    return std::move(E);
  return stop(Timeout);
}

llvm::Expected<std::vector<uint8_t>> Session::readRegister(const Register &R) {
  if (llvm::Error E = live())
    return std::move(E);
  if (ReadsOneRegister) {
    llvm::Expected<std::string> Reply =
        request("p" + llvm::utohexstr(R.Number));
    if (!Reply)
      return Reply.takeError();
    if (!Reply->empty()) {
      if (Reply->size() == 3 && (*Reply)[0] == 'E')
        return replyError("reading register " + R.Name, *Reply);
      bool Unknown = false;
      std::optional<std::vector<uint8_t>> Bytes = fromHexBytes(*Reply, Unknown);
      if (!Bytes || Bytes->size() != R.Bits / 8)
        return failure("the stub gives register " + R.Name + " as '" +
                       llvm::StringRef(*Reply).take_front(64) + "'");
      return Unknown ? std::vector<uint8_t>() : std::move(*Bytes);
    }
    ReadsOneRegister = false;
  }
  llvm::Expected<std::vector<std::vector<uint8_t>>> All =
      readRegisters([&](const Register &Other) { return &Other == &R; });
  if (!All)
    return All.takeError();
  return std::move((*All)[size_t(&R - Registers.data())]);
}

llvm::Expected<std::vector<std::vector<uint8_t>>>
Session::readRegisters(llvm::function_ref<bool(const Register &)> Wanted) {
  if (llvm::Error E = live())
    return std::move(E);
  llvm::Expected<std::string> Reply = request("g");
  if (!Reply)
    return Reply.takeError();
  if (Reply->size() == 3 && (*Reply)[0] == 'E')
    return replyError("reading the registers", *Reply);
  if (Reply->size() % 2)
    return failure("the stub's registers are no hexadecimal bytes");
  std::vector<std::vector<uint8_t>> Values(Registers.size());
  for (size_t K = 0; K < Registers.size(); ++K) {
    const Register &R = Registers[K];
    if (Wanted && !Wanted(R))
      continue;
    const size_t At = size_t(R.Offset) * 2, Digits = R.Bits / 4;
    if (At + Digits <= Reply->size()) {
      bool Unknown = false;
      std::optional<std::vector<uint8_t>> Bytes =
          fromHexBytes(llvm::StringRef(*Reply).substr(At, Digits), Unknown);
      if (!Bytes)
        return failure("the stub's registers are no hexadecimal bytes");
      if (!Unknown)
        Values[K] = std::move(*Bytes);
      continue;
    }
    // Past the 'g' packet's end: on its own, where the stub reads one.
    if (!ReadsOneRegister)
      continue;
    llvm::Expected<std::vector<uint8_t>> One = readRegister(R);
    if (!One)
      return One.takeError();
    Values[K] = std::move(*One);
  }
  return Values;
}

llvm::Expected<std::optional<uint64_t>> Session::programCounter() {
  const Register *PC = programCounterRegister();
  if (!PC || PC->Bits > 64)
    return std::nullopt;
  llvm::Expected<std::vector<uint8_t>> Bytes = readRegister(*PC);
  if (!Bytes)
    return Bytes.takeError();
  if (Bytes->empty())
    return std::nullopt;
  uint64_t Value = 0;
  for (size_t K = 0; K < Bytes->size(); ++K)
    Value |= uint64_t((*Bytes)[LittleEndian ? K : Bytes->size() - 1 - K])
             << (8 * K);
  return Value;
}

llvm::Error Session::writeRegister(const Register &R,
                                   llvm::ArrayRef<uint8_t> Value) {
  if (llvm::Error E = live())
    return E;
  if (Value.size() != R.Bits / 8)
    return failure("register " + R.Name + " takes " + llvm::Twine(R.Bits / 8) +
                   " bytes, not " + llvm::Twine(Value.size()));
  llvm::Expected<std::string> Reply =
      request("P" + llvm::utohexstr(R.Number) + "=" +
              llvm::toHex(Value, /*LowerCase=*/true));
  if (!Reply)
    return Reply.takeError();
  if (*Reply != "OK")
    return replyError("writing register " + R.Name, *Reply);
  return llvm::Error::success();
}

llvm::Expected<std::vector<uint8_t>> Session::readMemory(uint64_t Address,
                                                         uint64_t Size) {
  if (llvm::Error E = live())
    return std::move(E);
  if (Size > limits::remote::kMaxMemoryBytes)
    return failure("a read of " + llvm::Twine(Size) + " bytes is more than " +
                   llvm::Twine(limits::remote::kMaxMemoryBytes));
  std::vector<uint8_t> Out;
  const uint64_t Chunk = std::max<uint64_t>((PacketBytes - 32) / 2, 16);
  while (Out.size() < Size) {
    const uint64_t At = Address + Out.size();
    const uint64_t Want = std::min<uint64_t>(Chunk, Size - Out.size());
    llvm::Expected<std::string> Reply =
        request("m" + llvm::utohexstr(At) + "," + llvm::utohexstr(Want));
    if (!Reply)
      return Reply.takeError();
    bool Unknown = false;
    std::optional<std::vector<uint8_t>> Bytes =
        Reply->size() == 3 && (*Reply)[0] == 'E'
            ? std::nullopt
            : fromHexBytes(*Reply, Unknown);
    if (!Bytes || Bytes->empty() || Bytes->size() > Want || Unknown)
      return failure("the stub reads no memory at 0x" + llvm::utohexstr(At));
    Out.insert(Out.end(), Bytes->begin(), Bytes->end());
  }
  return Out;
}

llvm::Error Session::writeMemory(uint64_t Address,
                                 llvm::ArrayRef<uint8_t> Bytes) {
  if (llvm::Error E = live())
    return E;
  const uint64_t Chunk = std::max<uint64_t>((PacketBytes - 64) / 2, 16);
  for (uint64_t Done = 0; Done < Bytes.size();) {
    const uint64_t Take = std::min<uint64_t>(Chunk, Bytes.size() - Done);
    llvm::Expected<std::string> Reply = request(
        "M" + llvm::utohexstr(Address + Done) + "," + llvm::utohexstr(Take) +
        ":" + llvm::toHex(Bytes.slice(Done, Take), /*LowerCase=*/true));
    if (!Reply)
      return Reply.takeError();
    if (*Reply != "OK")
      return replyError(
          "writing memory at 0x" + llvm::utohexstr(Address + Done), *Reply);
    Done += Take;
  }
  return llvm::Error::success();
}

llvm::Error Session::point(bool Set, const Point &P) {
  if (llvm::Error E = live())
    return E;
  llvm::Expected<std::string> Reply =
      request(((Set ? "Z" : "z") + llvm::Twine(P.Kind) + "," +
               llvm::utohexstr(P.Address) + "," + llvm::utohexstr(P.Size))
                  .str());
  if (!Reply)
    return Reply.takeError();
  if (*Reply != "OK")
    return replyError(llvm::Twine(Set ? "setting " : "clearing ") +
                          (P.Kind == 0   ? "a breakpoint"
                           : P.Kind == 1 ? "a hardware breakpoint"
                                         : "a watchpoint") +
                          " at 0x" + llvm::utohexstr(P.Address),
                      *Reply);
  return llvm::Error::success();
}

llvm::Error Session::setPoint(unsigned Kind, uint64_t Address, unsigned Size) {
  if (Kind > 4)
    return failure("no point has the kind " + llvm::Twine(Kind));
  const Point P{Kind, Address, Size};
  if (llvm::Error E = point(/*Set=*/true, P))
    return E;
  Points.push_back(P);
  return llvm::Error::success();
}

llvm::Error Session::clearPoint(unsigned Kind, uint64_t Address,
                                unsigned Size) {
  const Point P{Kind, Address, Size};
  if (llvm::Error E = point(/*Set=*/false, P))
    return E;
  llvm::erase_if(Points, [&](const Point &Q) {
    return Q.Kind == Kind && Q.Address == Address && Q.Size == Size;
  });
  return llvm::Error::success();
}

llvm::Error Session::launch(bool Step) {
  const auto Cont = Features.find("vCont");
  const bool ByCont =
      Cont != Features.end() &&
      llvm::StringRef(Cont->second).contains(Step ? ";s" : ";c");
  std::string Packet = Step ? "s" : "c";
  if (ByCont) {
    Packet = Step ? "vCont;s" : "vCont;c";
    if (Step && CurrentThread)
      Packet += ":" + llvm::utohexstr(*CurrentThread, /*LowerCase=*/true);
  }
  if (llvm::Error E = send(Packet))
    return E;
  Running = true;
  return llvm::Error::success();
}

llvm::Expected<std::optional<StopReply>>
Session::wait(std::chrono::milliseconds Wait) {
  if (!Running)
    return failure("the program is not running");
  llvm::Expected<StopReply> R = stop(Wait);
  if (R)
    return std::optional<StopReply>(std::move(*R));
  if (llvm::Error E =
          llvm::handleErrors(R.takeError(), [](const TimedOut &) {}))
    return std::move(E);
  return std::nullopt;
}

llvm::Expected<StopReply> Session::interrupt() {
  if (!Running)
    return failure("the program is not running");
  if (llvm::Error E = Stream->write(llvm::StringRef("\x03", 1)))
    return std::move(E);
  return stop(Timeout);
}

llvm::Expected<StopReply> Session::run(bool Step,
                                       std::chrono::milliseconds Wait) {
  if (llvm::Error E = launch(Step))
    return std::move(E);
  llvm::Expected<std::optional<StopReply>> R = wait(Wait);
  if (!R)
    return R.takeError();
  if (*R)
    return std::move(**R);
  // Still running: interrupt it, and read the stop that follows.
  return interrupt();
}

llvm::Expected<std::optional<StopReply>>
Session::leaveBreakpoint(bool Step, std::chrono::milliseconds Wait) {
  // A breakpoint where the thread stands would stop it there again: lift
  // it for one step, as GDB does.
  std::vector<Point> Lifted;
  if (llvm::any_of(Points, [](const Point &P) { return P.Kind <= 1; })) {
    llvm::Expected<std::optional<uint64_t>> PC = programCounter();
    if (!PC)
      return PC.takeError();
    if (*PC)
      for (const Point &P : Points)
        if (P.Kind <= 1 && P.Address == **PC)
          Lifted.push_back(P);
  }
  if (Lifted.empty())
    return std::nullopt;
  for (const Point &P : Lifted)
    if (llvm::Error E = point(/*Set=*/false, P))
      return std::move(E);
  llvm::Expected<StopReply> Stepped = run(/*Step=*/true, Wait);
  // Set again where the program still lives to take them.
  if (!Ended)
    for (const Point &P : Lifted)
      if (llvm::Error E = point(/*Set=*/true, P)) {
        if (!Stepped)
          llvm::consumeError(Stepped.takeError());
        return std::move(E);
      }
  if (!Stepped)
    return Stepped.takeError();
  // A step that ends otherwise than by its trap ends the resumption.
  if (Step || Stepped->Type != StopReply::Signal ||
      Stepped->Code != kTrapSignal)
    return std::optional<StopReply>(std::move(*Stepped));
  return std::nullopt;
}

llvm::Expected<StopReply> Session::resume(bool Step,
                                          std::chrono::milliseconds Wait) {
  if (llvm::Error E = live())
    return std::move(E);
  llvm::Expected<std::optional<StopReply>> Left = leaveBreakpoint(Step, Wait);
  if (!Left)
    return Left.takeError();
  if (*Left)
    return std::move(**Left);
  return run(Step, Wait);
}

llvm::Expected<std::optional<StopReply>> Session::go() {
  if (llvm::Error E = live())
    return std::move(E);
  llvm::Expected<std::optional<StopReply>> Left =
      leaveBreakpoint(/*Step=*/false, Timeout);
  if (!Left || *Left)
    return Left;
  if (llvm::Error E = launch(/*Step=*/false))
    return std::move(E);
  return std::nullopt;
}

llvm::Expected<std::vector<Session::Library>> Session::libraries() {
  if (llvm::Error E = live())
    return std::move(E);
  if (auto It = Features.find("qXfer:libraries-svr4:read");
      It == Features.end() || It->second != "+")
    return failure("the stub lists no shared libraries "
                   "(qXfer:libraries-svr4:read)");
  llvm::Expected<std::string> Text = readObject("libraries-svr4", "");
  if (!Text)
    return Text.takeError();
  // <library name="..." lm="..." l_addr="..." l_ld="..."/>, one a library.
  std::vector<Library> Out;
  if (llvm::Error E = eachTag(
          *Text,
          [&](llvm::StringRef Element, llvm::StringRef Tag,
              llvm::StringRef) -> llvm::Error {
            if (Element != "library")
              return llvm::Error::success();
            std::optional<std::string> Name = attribute(Tag, "name");
            std::optional<std::string> Bias = attribute(Tag, "l_addr");
            Library L;
            if (!Name || !Bias ||
                llvm::StringRef(*Bias).getAsInteger(0, L.Bias))
              return failure("the stub lists a shared library without a "
                             "name or its address");
            L.Name = unescapeXML(*Name);
            Out.push_back(std::move(L));
            if (Out.size() > limits::remote::kMaxLibraries)
              return failure("the stub lists more than " +
                             llvm::Twine(limits::remote::kMaxLibraries) +
                             " shared libraries");
            return llvm::Error::success();
          }))
    return std::move(E);
  return Out;
}

llvm::Expected<std::vector<uint64_t>> Session::threads() {
  if (llvm::Error E = live())
    return std::move(E);
  std::vector<uint64_t> Out;
  for (llvm::StringRef Ask = "qfThreadInfo";; Ask = "qsThreadInfo") {
    llvm::Expected<std::string> Reply = request(Ask);
    if (!Reply)
      return Reply.takeError();
    if (*Reply == "l")
      return Out;
    if (Reply->empty() || (*Reply)[0] != 'm')
      return replyError("listing the threads", *Reply);
    for (llvm::StringRef Rest = llvm::StringRef(*Reply).drop_front();
         !Rest.empty();) {
      llvm::StringRef Id;
      std::tie(Id, Rest) = Rest.split(',');
      if (Id.consume_front("p"))
        Id = Id.split('.').second;
      uint64_t Thread = 0;
      if (Id.getAsInteger(16, Thread))
        return failure("the stub lists the thread '" + Id + "'");
      Out.push_back(Thread);
      if (Out.size() > limits::remote::kMaxThreads)
        return failure("the stub lists more than " +
                       llvm::Twine(limits::remote::kMaxThreads) + " threads");
    }
  }
}

llvm::Error Session::selectThread(uint64_t Thread) {
  llvm::Expected<std::string> Reply = request("Hg" + llvm::utohexstr(Thread));
  if (!Reply)
    return Reply.takeError();
  if (*Reply != "OK")
    return replyError("selecting thread " + llvm::utohexstr(Thread), *Reply);
  CurrentThread = Thread;
  return llvm::Error::success();
}

llvm::Expected<std::optional<uint64_t>> Session::entryAddress() {
  if (auto It = Features.find("qXfer:auxv:read");
      It == Features.end() || It->second != "+")
    return std::nullopt;
  const Register *PC = programCounterRegister();
  if (!PC || (PC->Bits != 32 && PC->Bits != 64))
    return std::nullopt;
  llvm::Expected<std::string> Vector = readObject("auxv", "");
  if (!Vector)
    return Vector.takeError();
  // Pairs of words, a type and its value, to the type 0 (AT_NULL).
  const size_t Word = PC->Bits / 8;
  const auto WordAt = [&](size_t At) {
    uint64_t V = 0;
    for (size_t K = 0; K < Word; ++K)
      V |= uint64_t(uint8_t((*Vector)[At + (LittleEndian ? K : Word - 1 - K)]))
           << (8 * K);
    return V;
  };
  for (size_t At = 0; At + 2 * Word <= Vector->size(); At += 2 * Word) {
    const uint64_t Type = WordAt(At);
    if (Type == kAuxvNull)
      break;
    if (Type == kAuxvEntry)
      return WordAt(At + Word);
  }
  return failure("the program's auxiliary vector gives no entry address");
}

llvm::Error Session::detach() {
  llvm::Expected<std::string> Reply = request("D");
  if (!Reply)
    return Reply.takeError();
  if (*Reply != "OK")
    return replyError("detaching", *Reply);
  return llvm::Error::success();
}

llvm::Error Session::kill() {
  // A stub may close the connection on 'k' without a reply.
  if (llvm::Error E = send("k"))
    return E;
  llvm::Expected<std::string> Reply = receive(Timeout);
  if (!Reply)
    llvm::consumeError(Reply.takeError());
  return llvm::Error::success();
}

llvm::StringRef signalName(unsigned Number, SignalNumbers Numbers) {
  // GDB's numbering (its signals.def), Linux's general table (its
  // asm-generic/signal.h), and the numbers every host shares with both.
  static constexpr llvm::StringLiteral GDB[] = {
      "",        "SIGHUP",  "SIGINT",    "SIGQUIT", "SIGILL",   "SIGTRAP",
      "SIGABRT", "SIGEMT",  "SIGFPE",    "SIGKILL", "SIGBUS",   "SIGSEGV",
      "SIGSYS",  "SIGPIPE", "SIGALRM",   "SIGTERM", "SIGURG",   "SIGSTOP",
      "SIGTSTP", "SIGCONT", "SIGCHLD",   "SIGTTIN", "SIGTTOU",  "SIGIO",
      "SIGXCPU", "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH", "SIGLOST",
      "SIGUSR1", "SIGUSR2", "SIGPWR",    "SIGPOLL"};
  static constexpr llvm::StringLiteral Linux[] = {
      "",        "SIGHUP",  "SIGINT",    "SIGQUIT", "SIGILL",    "SIGTRAP",
      "SIGABRT", "SIGBUS",  "SIGFPE",    "SIGKILL", "SIGUSR1",   "SIGSEGV",
      "SIGUSR2", "SIGPIPE", "SIGALRM",   "SIGTERM", "SIGSTKFLT", "SIGCHLD",
      "SIGCONT", "SIGSTOP", "SIGTSTP",   "SIGTTIN", "SIGTTOU",   "SIGURG",
      "SIGXCPU", "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH",  "SIGIO",
      "SIGPWR",  "SIGSYS"};
  static constexpr llvm::StringLiteral Shared[] = {
      "",        "SIGHUP",  "SIGINT",  "SIGQUIT", "SIGILL", "SIGTRAP",
      "SIGABRT", "",        "SIGFPE",  "SIGKILL", "",       "SIGSEGV",
      "",        "SIGPIPE", "SIGALRM", "SIGTERM"};
  const llvm::ArrayRef<llvm::StringLiteral> Table =
      Numbers == SignalNumbers::GDB     ? llvm::ArrayRef(GDB)
      : Numbers == SignalNumbers::Linux ? llvm::ArrayRef(Linux)
                                        : llvm::ArrayRef(Shared);
  return Number < Table.size() ? llvm::StringRef(Table[Number])
                               : llvm::StringRef();
}

} // namespace neverd::remote
