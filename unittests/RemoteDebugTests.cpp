//===- RemoteDebugTests.cpp - GDB remote serial protocol client -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The GDB remote client's framing, run-length expansion, stop replies and
/// signal names, and sessions with stubs the test serves on a local TCP
/// socket. One describes its registers as GDB does: a refused packet sent
/// again, a reply whose checksum fails asked for again, acknowledgements
/// stopped, a description in two files and in parts, registers in
/// run-length data read from 'g' where the stub reads no single register,
/// memory in chunks the packet size bounds, breakpoints, console output
/// before a stop, a breakpoint stepped past where the thread stands, a run
/// interrupted when it does not stop, the program resumed without waiting
/// and its stop taken later, threads, and the session detached.
/// The other describes them as lldb-server does: offsets in no order of
/// their numbers, parts of registers, a register past the 'g' packet read
/// on its own, the program counter by its role, an auxiliary vector of
/// escaped bytes, the shared libraries of the process, and a reply of a
/// wrong checksum refused. A command's standard input and output serve as
/// the stream on POSIX hosts.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/remote/GdbRemote.h"

#include "llvm/ADT/StringExtras.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace neverd::remote;
using namespace std::chrono_literals;

namespace {

TEST(GdbRemote, FramingEscapesAndExpansion) {
  EXPECT_EQ(frame("g"), "$g#67");
  EXPECT_EQ(frame("a#b"),
            "$a}\x03"
            "b#" +
                llvm::utohexstr(uint8_t('a' + '}' + 3 + 'b'), true, 2));
  // A run's count is its character less 29: ' ' repeats the byte 3 times.
  auto Runs = expand("0* 1");
  ASSERT_TRUE(bool(Runs));
  EXPECT_EQ(*Runs, "00001");
  auto Escaped = expand("x}\x03y");
  ASSERT_TRUE(bool(Escaped));
  EXPECT_EQ(*Escaped, "x#y");
  auto Bad = expand("*3");
  ASSERT_FALSE(bool(Bad));
  llvm::consumeError(Bad.takeError());
  auto Dangling = expand("ab}");
  ASSERT_FALSE(bool(Dangling));
  llvm::consumeError(Dangling.takeError());
}

TEST(GdbRemote, StopRepliesReadTheirFields) {
  auto T = parseStop("T05thread:p1.2a;10:0010000000000000;watch:7fff00;");
  ASSERT_TRUE(bool(T));
  EXPECT_EQ(T->Type, StopReply::Signal);
  EXPECT_EQ(T->Code, 5u);
  EXPECT_EQ(T->Thread, 0x2au);
  EXPECT_EQ(T->WatchAddress, 0x7fff00u);
  EXPECT_EQ(T->Pairs["10"], "0010000000000000");
  // A watchpoint as lldb's stubs report it: "4210712 0 18446744073709551615".
  auto L = parseStop("T05thread:1f;reason:watchpoint;description:"
                     "343231303731322030203138343436373434303733373039353531"
                     "363135;");
  ASSERT_TRUE(bool(L));
  EXPECT_EQ(L->WatchAddress, 0x404018u);
  auto W = parseStop("W00;process:1f");
  ASSERT_TRUE(bool(W));
  EXPECT_EQ(W->Type, StopReply::Exited);
  auto X = parseStop("X0b");
  ASSERT_TRUE(bool(X));
  EXPECT_EQ(X->Type, StopReply::Terminated);
  EXPECT_EQ(X->Code, 11u);
  auto Bad = parseStop("OK");
  ASSERT_FALSE(bool(Bad));
  llvm::consumeError(Bad.takeError());
}

TEST(GdbRemote, SignalNamesFollowTheirNumbering) {
  EXPECT_EQ(signalName(5, SignalNumbers::GDB), "SIGTRAP");
  EXPECT_EQ(signalName(17, SignalNumbers::GDB), "SIGSTOP");
  EXPECT_EQ(signalName(10, SignalNumbers::GDB), "SIGBUS");
  EXPECT_EQ(signalName(19, SignalNumbers::Linux), "SIGSTOP");
  EXPECT_EQ(signalName(10, SignalNumbers::Linux), "SIGUSR1");
  // A host's numbers agree with GDB's only on some signals.
  EXPECT_EQ(signalName(11, SignalNumbers::Host), "SIGSEGV");
  EXPECT_EQ(signalName(10, SignalNumbers::Host), "");
  EXPECT_EQ(signalName(19, SignalNumbers::Host), "");
  EXPECT_EQ(signalName(200, SignalNumbers::GDB), "");
}

// The stub's sockets, as each host has them.
#ifdef _WIN32
using Socket = SOCKET;
void closeSocket(Socket S) { closesocket(S); }
void startSockets() {
  WSADATA Data;
  WSAStartup(MAKEWORD(2, 2), &Data);
}
#else
using Socket = int;
void closeSocket(Socket S) { ::close(S); }
void startSockets() {}
#endif

/// Whether \p S has bytes, or a connection, to take within \p Milliseconds.
bool readable(Socket S, int Milliseconds) {
  fd_set Set;
  FD_ZERO(&Set);
  FD_SET(S, &Set);
  timeval Wait;
  Wait.tv_sec = Milliseconds / 1000;
  Wait.tv_usec = (Milliseconds % 1000) * 1000;
  return select(int(S) + 1, &Set, nullptr, nullptr, &Wait) > 0;
}

/// Send \p Bytes, without a signal where the client has gone.
void sendBytes(Socket S, const std::string &Bytes) {
#ifdef MSG_NOSIGNAL
  ::send(S, Bytes.data(), Bytes.size(), MSG_NOSIGNAL);
#else
  ::send(S, Bytes.data(), int(Bytes.size()), 0);
#endif
}

/// '#', '$', '}' and '*' escaped, as a stub sends binary data.
std::string escape(llvm::StringRef Data) {
  std::string Out;
  for (char C : Data) {
    if (C == '#' || C == '$' || C == '}' || C == '*') {
      Out.push_back('}');
      Out.push_back(char(C ^ 0x20));
    } else {
      Out.push_back(C);
    }
  }
  return Out;
}

/// A stub on 127.0.0.1 that serves one session, as the protocol's stubs do:
/// describing its registers as GDB does, or as lldb-server does.
class FakeStub {
public:
  enum Style { GDB, LLDB };

  explicit FakeStub(Style Kind) : Kind(Kind) {
    startSockets();
    Listen = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in A{};
    A.sin_family = AF_INET;
    A.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(Listen, reinterpret_cast<sockaddr *>(&A), sizeof A);
    ::listen(Listen, 1);
    socklen_t Size = sizeof A;
    ::getsockname(Listen, reinterpret_cast<sockaddr *>(&A), &Size);
    Port = ntohs(A.sin_port);
    for (unsigned K = 0; K < Memory.size(); ++K)
      Memory[K] = uint8_t(K * 3 + 1);
    Thread = std::thread([this] { serve(); });
  }
  ~FakeStub() {
    Done = true;
    if (Thread.joinable())
      Thread.join();
    closeSocket(Listen);
  }
  std::string spec() const { return "127.0.0.1:" + std::to_string(Port); }
  std::vector<std::string> packets() {
    std::lock_guard<std::mutex> Lock(LogMutex);
    return Log;
  }

private:
  static constexpr uint64_t kBase = 0x1000;

  void put(Socket S, const std::string &Data, bool Corrupt = false) {
    uint8_t Sum = 0;
    for (char C : Data)
      Sum += uint8_t(C);
    if (Corrupt)
      Sum ^= 0xFF;
    const std::string Packet =
        "$" + Data + "#" + llvm::utohexstr(Sum, /*LowerCase=*/true, 2);
    sendBytes(S, Packet);
    LastReply = Data;
  }

  std::string description(const std::string &File) const {
    if (Kind == LLDB)
      // Offsets in the order of Linux's user_regs_struct, eax part of rax,
      // the program counter known by its role, xmm0 past the 'g' packet.
      return "<?xml version=\"1.0\"?><target><architecture>x86_64"
             "</architecture><feature>"
             "<reg name=\"rax\" bitsize=\"64\" regnum=\"0\" offset=\"16\" "
             "encoding=\"uint\" group=\"General Purpose Registers\"/>"
             "<reg name=\"rbx\" bitsize=\"64\" regnum=\"1\" offset=\"8\" "
             "group=\"General Purpose Registers\"/>"
             "<reg name=\"ip64\" bitsize=\"64\" regnum=\"2\" offset=\"0\" "
             "group=\"General Purpose Registers\" generic=\"pc\"/>"
             "<reg name=\"eax\" bitsize=\"32\" regnum=\"3\" offset=\"16\" "
             "group=\"General Purpose Registers\" value_regnums=\"0\"/>"
             "<reg name=\"xmm0\" bitsize=\"128\" regnum=\"4\" offset=\"24\" "
             "encoding=\"vector\" group=\"Floating Point Registers\"/>"
             "<reg name=\"r12\" bitsize=\"64\" regnum=\"12\" offset=\"40\" "
             "group=\"System Registers\"/>"
             "<reg name=\"r12d\" bitsize=\"32\" regnum=\"13\" "
             "group=\"System Registers\" value_regnums=\"12\"/>"
             "</feature></target>";
    if (File == "target.xml")
      return "<?xml version=\"1.0\"?><target><architecture>i386:x86-64"
             "</architecture><xi:include href=\"core.xml\"/></target>";
    return "<feature name=\"org.gnu.gdb.i386.core\">"
           "<vector id=\"v4f\" type=\"ieee_single\" count=\"4\"/>"
           "<reg name=\"rax\" bitsize=\"64\" type=\"int64\"/>"
           "<!--reg name=\"no0\" bitsize=\"64\"/>"
           "<reg name=\"no1\" bitsize=\"64\"/-->"
           "<reg name=\"rbx\" bitsize=\"64\"/>"
           "<reg name=\"rip\" bitsize=\"64\" type=\"code_ptr\" regnum=\"16\"/>"
           "<reg name=\"eflags\" bitsize=\"32\" type=\"i386_eflags\"/>"
           "<reg name=\"st0\" bitsize=\"80\" type=\"i387_ext\"/>"
           "<reg name=\"xmm0\" bitsize=\"128\" type=\"v4f\"/>"
           "</feature>";
  }

  std::string reply(const std::string &P) {
    if (P.rfind("qSupported", 0) == 0)
      return Kind == LLDB
                 ? "PacketSize=20000;qXfer:features:read+;QStartNoAckMode+;"
                   "qXfer:auxv:read+;native-signals+;"
                   "qXfer:libraries-svr4:read+"
                 : "PacketSize=80;qXfer:features:read+;QStartNoAckMode+;"
                   "vContSupported+";
    if (P == "vCont?")
      return "vCont;c;C;s;S";
    if (P.rfind("qXfer:features:read:", 0) == 0) {
      const std::string Rest = P.substr(20);
      const std::string File = Rest.substr(0, Rest.find(':'));
      const std::string Range = Rest.substr(Rest.find(':') + 1);
      const uint64_t Offset =
          std::stoull(Range.substr(0, Range.find(',')), nullptr, 16);
      const std::string Text = description(File);
      // Parts of at most 40 bytes, the last marked 'l'.
      const std::string Part =
          Text.substr(std::min<size_t>(Offset, Text.size()), 40);
      return (Offset + 40 >= Text.size() ? "l" : "m") + Part;
    }
    if (P.rfind("qXfer:libraries-svr4:read::", 0) == 0) {
      // Two libraries, the first's name with a character XML names.
      const std::string Text =
          "<library-list-svr4 version=\"1.0\" main-lm=\"0x1\">"
          "<library name=\"/lib/ld&amp;x.so\" lm=\"0x1\" "
          "l_addr=\"0x7ffff7fc5000\" l_ld=\"0x2\"/>"
          "<library name=\"/usr/lib/libm.so.6\" lm=\"0x3\" "
          "l_addr=\"0x7ffff7e00000\" l_ld=\"0x4\"/>"
          "</library-list-svr4>";
      const uint64_t Offset =
          std::stoull(P.substr(P.rfind(':') + 1), nullptr, 16);
      const std::string Part =
          Text.substr(std::min<size_t>(Offset, Text.size()), 40);
      return (Offset + 40 >= Text.size() ? "l" : "m") + Part;
    }
    if (P.rfind("qXfer:auxv:read::", 0) == 0) {
      // AT_PHDR, then AT_ENTRY with bytes the protocol escapes, AT_NULL.
      std::string Vector;
      const auto Word = [&](uint64_t V) {
        for (unsigned K = 0; K < 8; ++K)
          Vector.push_back(char(V >> (8 * K)));
      };
      Word(3), Word(0x400040), Word(9), Word(0x55237d2a24), Word(0), Word(0);
      return "l" + escape(Vector);
    }
    if (P == "g") {
      if (Kind == LLDB)
        // ip64, rbx, rax by their offsets; xmm0 lies past the end.
        return "3412000000000000"
               "0200000000000000"
               "0100000000000000";
      // rax, rbx as a run of zeros, rip, eflags; st0 and xmm0 unknown.
      return "8877665544332211"
             "0*," +
             Rip + "46020000" + std::string(20, 'x') + std::string(32, 'x');
    }
    if (P[0] == 'p') {
      if (Kind == GDB)
        return "";
      const unsigned Number = std::stoul(P.substr(1), nullptr, 16);
      if (Number == 4)
        return "00112233445566778899aabbccddeeff";
      if (Number == 2)
        return "3412000000000000";
      if (Number == 12)
        return "8877665544332211";
      if (Number == 13)
        return "88776655";
      return "E45";
    }
    if (P[0] == 'm') {
      const uint64_t At = std::stoull(P.substr(1), nullptr, 16);
      const uint64_t Len = std::stoull(P.substr(P.find(',') + 1), nullptr, 16);
      if (At < kBase || At + Len > kBase + Memory.size() || Len > 48)
        return "E14";
      return llvm::toHex(llvm::ArrayRef(Memory).slice(At - kBase, Len), true);
    }
    if (P[0] == 'M') {
      const uint64_t At = std::stoull(P.substr(1), nullptr, 16);
      const std::string Bytes = llvm::fromHex(P.substr(P.find(':') + 1));
      std::memcpy(Memory.data() + (At - kBase), Bytes.data(), Bytes.size());
      return "OK";
    }
    if (P.rfind("Z0,", 0) == 0) {
      Breakpoint = std::stoull(P.substr(3), nullptr, 16);
      return "OK";
    }
    if (P.rfind("z0,", 0) == 0) {
      Breakpoint = 0;
      return "OK";
    }
    if (P.rfind("Z2,", 0) == 0)
      return "";
    if (P.rfind("P10=", 0) == 0) {
      Rip = P.substr(4);
      return "OK";
    }
    if (P == "qfThreadInfo")
      return "m1,2";
    if (P == "qsThreadInfo")
      return "l";
    if (P == "Hg2" || P == "D")
      return "OK";
    if (P == "?")
      return "S05";
    if (P == "qProcessInfo" && Kind == LLDB)
      return "pid:1f;ostype:linux;endian:little;ptrsize:8;";
    return "";
  }

  void serve() {
    if (!readable(Listen, 5000))
      return;
    const Socket S = ::accept(Listen, nullptr, nullptr);
#ifdef SO_NOSIGPIPE
    int NoSignal = 1;
    setsockopt(S, SOL_SOCKET, SO_NOSIGPIPE, &NoSignal, sizeof NoSignal);
#endif
    std::string In;
    bool Acks = true, RefusedFirst = false, CorruptedOnce = false,
         CorruptedList = false;
    while (!Done) {
      if (!readable(S, 50))
        continue;
      char Buffer[4096];
      const auto Got = ::recv(S, Buffer, int(sizeof Buffer), 0);
      if (Got <= 0)
        break;
      In.append(Buffer, size_t(Got));
      while (!In.empty()) {
        if (In[0] == '+') {
          In.erase(0, 1);
          continue;
        }
        if (In[0] == '-') {
          // The client asks for the last reply again.
          In.erase(0, 1);
          put(S, LastReply);
          continue;
        }
        if (In[0] == '\x03') {
          In.erase(0, 1);
          if (Running) {
            Running = false;
            put(S, "T02thread:2;");
          }
          continue;
        }
        const size_t Hash = In.find('#');
        if (In[0] != '$' || Hash == std::string::npos || In.size() < Hash + 3)
          break;
        const std::string Packet = In.substr(1, Hash - 1);
        In.erase(0, Hash + 3);
        {
          std::lock_guard<std::mutex> Lock(LogMutex);
          Log.push_back(Packet);
        }
        if (!RefusedFirst) {
          // Refuse the first packet once: the client sends it again.
          RefusedFirst = true;
          sendBytes(S, "-");
          continue;
        }
        if (Acks)
          sendBytes(S, "+");
        if (Packet == "QStartNoAckMode") {
          put(S, "OK");
          Acks = false;
          continue;
        }
        if (Packet == "vCont;c") {
          if (Breakpoint == kBase + 4 && Rip == "0010000000000000") {
            Rip = "0410000000000000";
            put(S, "O" + llvm::toHex("hello\n", true));
            put(S, "T05thread:p1.2;10:0410000000000000;swbreak:;");
          } else {
            Running = true;
          }
          continue;
        }
        if (Packet.rfind("vCont;s", 0) == 0) {
          // A step where a breakpoint stands traps there again.
          if (Rip == "0410000000000000" && Breakpoint != kBase + 4)
            Rip = "0510000000000000";
          put(S, "T05thread:2;");
          continue;
        }
        if (Packet == "k")
          break;
        const std::string Answer = reply(Packet);
        if (Kind == LLDB && Packet == "qfThreadInfo" && !CorruptedList) {
          CorruptedList = true;
          put(S, Answer, /*Corrupt=*/true);
          continue;
        }
        if (Packet.rfind("qSupported", 0) == 0 && !CorruptedOnce) {
          // A reply whose checksum fails, while packets are acknowledged:
          // the client asks for it again.
          CorruptedOnce = true;
          put(S, Answer, /*Corrupt=*/true);
          continue;
        }
        put(S, Answer);
      }
    }
    closeSocket(S);
  }

  Style Kind;
  Socket Listen{};
  uint16_t Port = 0;
  std::thread Thread;
  std::atomic<bool> Done{false};
  std::vector<uint8_t> Memory = std::vector<uint8_t>(0x200);
  uint64_t Breakpoint = 0;
  bool Running = false;
  std::string Rip = "0010000000000000";
  std::string LastReply;
  std::mutex LogMutex;
  std::vector<std::string> Log;
};

/// Whether \p Want appears in \p Log in its order, not necessarily
/// together.
bool inOrder(const std::vector<std::string> &Log,
             const std::vector<std::string> &Want) {
  size_t Next = 0;
  for (const std::string &Packet : Log)
    if (Next < Want.size() && Packet == Want[Next])
      ++Next;
  return Next == Want.size();
}

#ifndef _WIN32
TEST(GdbRemote, ACommandServesTheStreamOnItsStandardInputAndOutput) {
  // cat answers each byte with itself, and leaves when its input closes.
  auto Stream = Transport::spawn({"cat"});
  ASSERT_TRUE(bool(Stream)) << llvm::toString(Stream.takeError());
  ASSERT_FALSE(bool((*Stream)->write("$g#67")));
  std::string Back;
  while (Back.size() < 5) {
    auto More = (*Stream)->read(2000ms);
    ASSERT_TRUE(bool(More)) << llvm::toString(More.takeError());
    ASSERT_FALSE(More->empty());
    Back += *More;
  }
  EXPECT_EQ(Back, "$g#67");
  auto Quiet = (*Stream)->read(50ms);
  ASSERT_TRUE(bool(Quiet));
  EXPECT_TRUE(Quiet->empty());
  Stream->reset();
  auto Missing = Transport::spawn({"neverd-no-such-stub-command"});
  ASSERT_FALSE(bool(Missing));
  EXPECT_NE(llvm::toString(Missing.takeError()).find("does not start"),
            std::string::npos);
}
#endif

TEST(GdbRemote, ASessionWithAStubThatDescribesItsRegistersAsGDBDoes) {
  FakeStub Stub(FakeStub::GDB);
  auto Stream = Transport::connect(Stub.spec(), 2000ms);
  ASSERT_TRUE(bool(Stream)) << llvm::toString(Stream.takeError());
  Session S(std::move(*Stream), 2000ms);
  ASSERT_FALSE(bool(S.start()));
  EXPECT_EQ(S.features().at("PacketSize"), "80");
  EXPECT_EQ(S.architecture(), "i386:x86-64");
  EXPECT_EQ(S.signalNumbers(), SignalNumbers::GDB);
  EXPECT_TRUE(S.littleEndian());
  EXPECT_FALSE(S.byteOrderStated());
  ASSERT_EQ(S.registers().size(), 6u);
  // Offsets after the registers numbered below; rip numbered 16 and the
  // rest after it.
  const struct {
    const char *Name;
    unsigned Number, Offset;
    bool General;
  } Layout[] = {{"rax", 0, 0, true},    {"rbx", 1, 8, true},
                {"rip", 16, 16, true},  {"eflags", 17, 24, true},
                {"st0", 18, 28, false}, {"xmm0", 19, 38, false}};
  for (size_t K = 0; K < std::size(Layout); ++K) {
    EXPECT_EQ(S.registers()[K].Name, Layout[K].Name);
    EXPECT_EQ(S.registers()[K].Number, Layout[K].Number);
    EXPECT_EQ(S.registers()[K].Offset, Layout[K].Offset);
    EXPECT_EQ(S.registers()[K].General, Layout[K].General) << K;
  }
  ASSERT_NE(S.programCounterRegister(), nullptr);
  EXPECT_EQ(S.programCounterRegister()->Name, "rip");
  // Registers, rbx in run-length data, st0 and xmm0 unknown.
  auto Values = S.readRegisters();
  ASSERT_TRUE(bool(Values)) << llvm::toString(Values.takeError());
  EXPECT_EQ((*Values)[0], (std::vector<uint8_t>{0x88, 0x77, 0x66, 0x55, 0x44,
                                                0x33, 0x22, 0x11}));
  EXPECT_EQ((*Values)[1], std::vector<uint8_t>(8, 0));
  EXPECT_EQ((*Values)[3], (std::vector<uint8_t>{0x46, 0x02, 0, 0}));
  EXPECT_TRUE((*Values)[4].empty());
  EXPECT_TRUE((*Values)[5].empty());
  // Memory in chunks the packet size bounds, and written back.
  auto Bytes = S.readMemory(0x1000, 300);
  ASSERT_TRUE(bool(Bytes)) << llvm::toString(Bytes.takeError());
  ASSERT_EQ(Bytes->size(), 300u);
  for (unsigned K = 0; K < 300; ++K)
    EXPECT_EQ((*Bytes)[K], uint8_t(K * 3 + 1)) << K;
  ASSERT_FALSE(bool(S.writeMemory(0x1010, {9, 8, 7})));
  auto Again = S.readMemory(0x1010, 3);
  ASSERT_TRUE(bool(Again));
  EXPECT_EQ(*Again, (std::vector<uint8_t>{9, 8, 7}));
  auto Outside = S.readMemory(0x9000, 4);
  ASSERT_FALSE(bool(Outside));
  EXPECT_NE(llvm::toString(Outside.takeError()).find("0x9000"),
            std::string::npos);
  // A breakpoint the run stops at, after the program's console output.
  ASSERT_FALSE(bool(S.setPoint(0, 0x1004, 1)));
  llvm::Error Watch = S.setPoint(2, 0x1100, 4);
  ASSERT_TRUE(bool(Watch));
  EXPECT_NE(llvm::toString(std::move(Watch)).find("does not support"),
            std::string::npos);
  auto Stop = S.resume(false, 2000ms);
  ASSERT_TRUE(bool(Stop)) << llvm::toString(Stop.takeError());
  EXPECT_EQ(Stop->Code, 5u);
  EXPECT_EQ(Stop->Thread, 2u);
  EXPECT_EQ(Stop->Output, "hello\n");
  EXPECT_EQ(Stop->Pairs["10"], "0410000000000000");
  // On again from the breakpoint: lifted for a step of the stopped thread,
  // set again, and the program runs on until it is interrupted.
  auto Interrupted = S.resume(false, 200ms);
  ASSERT_TRUE(bool(Interrupted)) << llvm::toString(Interrupted.takeError());
  EXPECT_EQ(Interrupted->Code, 2u);
  EXPECT_TRUE(inOrder(Stub.packets(),
                      {"z0,1004,1", "vCont;s:2", "Z0,1004,1", "vCont;c"}));
  auto Step = S.resume(true, 2000ms);
  ASSERT_TRUE(bool(Step));
  EXPECT_EQ(Step->Code, 5u);
  // On without waiting: nothing of a running program is read, a wait that
  // runs out says it still runs, and an interrupt takes its stop.
  EXPECT_FALSE(S.running());
  auto NotRunning = S.wait(100ms);
  ASSERT_FALSE(bool(NotRunning));
  llvm::consumeError(NotRunning.takeError());
  auto Went = S.go();
  ASSERT_TRUE(bool(Went)) << llvm::toString(Went.takeError());
  EXPECT_FALSE(Went->has_value());
  EXPECT_TRUE(S.running());
  auto WhileRunning = S.readRegisters();
  ASSERT_FALSE(bool(WhileRunning));
  EXPECT_NE(llvm::toString(WhileRunning.takeError()).find("is running"),
            std::string::npos);
  auto Still = S.wait(100ms);
  ASSERT_TRUE(bool(Still)) << llvm::toString(Still.takeError());
  EXPECT_FALSE(Still->has_value());
  EXPECT_TRUE(S.running());
  auto Taken = S.interrupt();
  ASSERT_TRUE(bool(Taken)) << llvm::toString(Taken.takeError());
  EXPECT_EQ(Taken->Code, 2u);
  EXPECT_FALSE(S.running());
  ASSERT_EQ(S.points().size(), 1u);
  EXPECT_EQ(S.points()[0].Address, 0x1004u);
  // This stub lists no shared libraries.
  auto NoList = S.libraries();
  ASSERT_FALSE(bool(NoList));
  EXPECT_NE(llvm::toString(NoList.takeError()).find("libraries-svr4"),
            std::string::npos);
  auto Threads = S.threads();
  ASSERT_TRUE(bool(Threads)) << llvm::toString(Threads.takeError());
  EXPECT_EQ(*Threads, (std::vector<uint64_t>{1, 2}));
  ASSERT_FALSE(bool(S.selectThread(2)));
  ASSERT_FALSE(
      bool(S.writeRegister(S.registers()[2], {0, 0x20, 0, 0, 0, 0, 0, 0})));
  auto PC = S.programCounter();
  ASSERT_TRUE(bool(PC));
  EXPECT_EQ(*PC, 0x2000u);
  // This stub gives no auxiliary vector.
  auto Entry = S.entryAddress();
  ASSERT_TRUE(bool(Entry));
  EXPECT_FALSE(Entry->has_value());
  auto Reason = S.stopReason();
  ASSERT_TRUE(bool(Reason));
  EXPECT_EQ(Reason->Code, 5u);
  ASSERT_FALSE(bool(S.detach()));
}

TEST(GdbRemote, ASessionWithAStubThatDescribesItsRegistersAsLLDBDoes) {
  FakeStub Stub(FakeStub::LLDB);
  auto Stream = Transport::connect(Stub.spec(), 2000ms);
  ASSERT_TRUE(bool(Stream)) << llvm::toString(Stream.takeError());
  Session S(std::move(*Stream), 2000ms);
  ASSERT_FALSE(bool(S.start()));
  EXPECT_EQ(S.signalNumbers(), SignalNumbers::Linux);
  EXPECT_TRUE(S.littleEndian());
  EXPECT_TRUE(S.byteOrderStated());
  ASSERT_EQ(S.registers().size(), 7u);
  // r12d has no offset of its own: it lies where r12, which its
  // description names by a decimal number, does.
  const struct {
    const char *Name;
    unsigned Offset;
    bool General, Derived;
  } Layout[] = {{"rax", 16, true, false},   {"rbx", 8, true, false},
                {"ip64", 0, true, false},   {"eax", 16, true, true},
                {"xmm0", 24, false, false}, {"r12", 40, false, false},
                {"r12d", 40, false, true}};
  for (size_t K = 0; K < std::size(Layout); ++K) {
    EXPECT_EQ(S.registers()[K].Name, Layout[K].Name);
    EXPECT_EQ(S.registers()[K].Offset, Layout[K].Offset);
    EXPECT_EQ(S.registers()[K].General, Layout[K].General) << K;
    EXPECT_EQ(S.registers()[K].Derived, Layout[K].Derived) << K;
  }
  ASSERT_NE(S.programCounterRegister(), nullptr);
  EXPECT_EQ(S.programCounterRegister()->Name, "ip64");
  // Each register from its offset; xmm0 on its own past the 'g' packet.
  auto Values = S.readRegisters();
  ASSERT_TRUE(bool(Values)) << llvm::toString(Values.takeError());
  EXPECT_EQ((*Values)[0], (std::vector<uint8_t>{1, 0, 0, 0, 0, 0, 0, 0}));
  EXPECT_EQ((*Values)[1], (std::vector<uint8_t>{2, 0, 0, 0, 0, 0, 0, 0}));
  EXPECT_EQ((*Values)[3], (std::vector<uint8_t>{1, 0, 0, 0}));
  ASSERT_EQ((*Values)[4].size(), 16u);
  EXPECT_EQ((*Values)[4][15], 0xffu);
  EXPECT_EQ((*Values)[6], (std::vector<uint8_t>{0x88, 0x77, 0x66, 0x55}));
  // Only the registers asked for: none past the 'g' packet is read.
  const size_t Before = Stub.packets().size();
  auto General = S.readRegisters(
      [](const Register &R) { return R.General && !R.Derived; });
  ASSERT_TRUE(bool(General));
  EXPECT_TRUE((*General)[4].empty());
  EXPECT_EQ(Stub.packets().size(), Before + 1);
  auto PC = S.programCounter();
  ASSERT_TRUE(bool(PC));
  EXPECT_EQ(*PC, 0x1234u);
  // The shared libraries, their names as XML wrote them out.
  auto Libraries = S.libraries();
  ASSERT_TRUE(bool(Libraries)) << llvm::toString(Libraries.takeError());
  ASSERT_EQ(Libraries->size(), 2u);
  EXPECT_EQ((*Libraries)[0].Name, "/lib/ld&x.so");
  EXPECT_EQ((*Libraries)[0].Bias, 0x7ffff7fc5000u);
  EXPECT_EQ((*Libraries)[1].Name, "/usr/lib/libm.so.6");
  EXPECT_EQ((*Libraries)[1].Bias, 0x7ffff7e00000u);
  // The entry address from an auxiliary vector of escaped bytes.
  auto Entry = S.entryAddress();
  ASSERT_TRUE(bool(Entry)) << llvm::toString(Entry.takeError());
  EXPECT_EQ(*Entry, std::optional<uint64_t>(0x55237d2a24));
  // A register the stub refuses names the refusal.
  auto Refused = S.readRegister(S.registers()[1]);
  ASSERT_FALSE(bool(Refused));
  EXPECT_NE(llvm::toString(Refused.takeError()).find("error 45"),
            std::string::npos);
  // Without acknowledgements a reply of a wrong checksum is an error, and
  // the session goes on with the next reply.
  auto Corrupted = S.threads();
  ASSERT_FALSE(bool(Corrupted));
  EXPECT_NE(llvm::toString(Corrupted.takeError()).find("checksum"),
            std::string::npos);
  auto Threads = S.threads();
  ASSERT_TRUE(bool(Threads)) << llvm::toString(Threads.takeError());
  EXPECT_EQ(*Threads, (std::vector<uint64_t>{1, 2}));
}

} // namespace
