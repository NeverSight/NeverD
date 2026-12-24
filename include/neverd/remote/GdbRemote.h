//===- GdbRemote.h - GDB remote serial protocol client --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A client of the GDB remote serial protocol, as gdbserver, lldb-server and
/// QEMU's gdbstub serve it: packets framed by '$' and a checksum, their
/// acknowledgements until the stub stops asking for them, run-length and
/// escaped data; the stub's features, its target description (each
/// register's name, size, number and place in the 'g' packet, from
/// target.xml and the files it includes), registers and memory read and
/// written, breakpoints and watchpoints set and cleared, the program
/// continued or stepped to its next stop, past a breakpoint where it stands,
/// or continued without waiting and its stop taken or forced later; its
/// threads, its auxiliary vector, its shared libraries and its byte order,
/// and the session detached or the program killed. The stub is reached
/// where it listens, or run as a command that speaks on its standard input
/// and output. Every wait is bounded; a stub that answers no packet in time
/// is an error, and a program that runs past its time is interrupted.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_REMOTE_GDBREMOTE_H
#define NEVERD_REMOTE_GDBREMOTE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace neverd::remote {

/// A byte stream to a stub: a TCP connection ("host:port"), or on POSIX
/// hosts a Unix socket ("unix:/path") or the standard input and output of a
/// command that serves the protocol there ("gdbserver - program").
class Transport {
public:
  virtual ~Transport() = default;
  /// Write all of \p Bytes.
  virtual llvm::Error write(llvm::StringRef Bytes) = 0;
  /// Read what arrives within \p Timeout: at least a byte, or nothing when
  /// the wait ran out; an error when the stream ends or fails.
  virtual llvm::Expected<std::string>
  read(std::chrono::milliseconds Timeout) = 0;

  static llvm::Expected<std::unique_ptr<Transport>>
  connect(llvm::StringRef Spec, std::chrono::milliseconds Timeout);
  /// Run \p Command, found on the PATH, with its standard input and output
  /// as the stream. The command ends with the transport: it is left a
  /// moment to end by itself once its input closes, then ended.
  static llvm::Expected<std::unique_ptr<Transport>>
  spawn(llvm::ArrayRef<std::string> Command);
};

/// A register the target description names.
struct Register {
  std::string Name;
  unsigned Bits = 0;
  /// Its number in 'p' and 'P' packets and in stop replies.
  unsigned Number = 0;
  /// Its offset in the 'g' packet's bytes: as the description gives it
  /// (lldb-server), or after the registers numbered below it (GDB).
  unsigned Offset = 0;
  std::string Group;
  /// Its type in a GDB description, or its encoding in lldb's.
  std::string Type;
  /// The role lldb's description gives it: "pc", "sp", "fp", "flags", ...
  std::string Generic;
  /// Part of another register (lldb's value_regnums), as eax is of rax.
  bool Derived = false;
  /// In the general group, as GDB's "info registers" lists them: the group
  /// the description gives, or for none a type of no float or vector.
  bool General = true;
};

/// How a stub numbers the signals of its stop replies.
enum class SignalNumbers : uint8_t {
  /// GDB's own numbering, the protocol's.
  GDB,
  /// Linux's, on the architectures that share its general table.
  Linux,
  /// Some host's: only the numbers every host shares have a name.
  Host,
};

/// Why the program stopped.
struct StopReply {
  enum Kind : uint8_t { Signal, Exited, Terminated } Type = Signal;
  /// The signal, or the exit status.
  unsigned Code = 0;
  std::optional<uint64_t> Thread;
  /// What the stop reply gave: its "key:value" pairs, register numbers
  /// among them in hexadecimal.
  std::map<std::string, std::string> Pairs;
  /// The address a watchpoint's access touched.
  std::optional<uint64_t> WatchAddress;
  /// Console output the program wrote before it stopped.
  std::string Output;
};

class Session {
public:
  /// A breakpoint or a watchpoint the session has set.
  struct Point {
    unsigned Kind;
    uint64_t Address;
    unsigned Size;
  };
  /// A shared library of the process: its name as the dynamic linker has
  /// it, and how far past its link addresses it lies.
  struct Library {
    std::string Name;
    uint64_t Bias = 0;
  };

  explicit Session(std::unique_ptr<Transport> Stream,
                   std::chrono::milliseconds Timeout);

  /// Ask for the stub's features, and stop acknowledging packets where it
  /// allows; then read its target description.
  llvm::Error start();

  const std::map<std::string, std::string> &features() const {
    return Features;
  }
  /// The architecture the target description names, as "i386:x86-64".
  llvm::StringRef architecture() const { return Architecture; }
  const std::vector<Register> &registers() const { return Registers; }
  /// The program counter: lldb's "pc" role, or its name on the target.
  const Register *programCounterRegister() const;
  /// Whether the target is little-endian, as its registers are sent: the
  /// stub's own word where it gives one (lldb's qProcessInfo), else the
  /// order GDB takes for the architecture when no program says otherwise.
  bool littleEndian() const { return LittleEndian; }
  /// Whether the stub itself said the byte order.
  bool byteOrderStated() const { return ByteOrderStated; }
  /// Take the byte order from elsewhere: the program's file, or the user.
  void setLittleEndian(bool Little) { LittleEndian = Little; }
  /// How stop replies number their signals: GDB's numbering, unless the
  /// stub says it gives its host's (lldb's native-signals) and which host.
  SignalNumbers signalNumbers() const;
  /// Whether the program has exited or was terminated: nothing of it is
  /// read, written or resumed after that.
  bool ended() const { return Ended; }

  /// Send \p Packet and wait for its reply, unescaped and expanded.
  llvm::Expected<std::string> request(llvm::StringRef Packet);
  /// The object \p Object (\p Annex) the stub's qXfer reads give, whole.
  llvm::Expected<std::string> readObject(llvm::StringRef Object,
                                         llvm::StringRef Annex);

  /// Why the program last stopped ('?').
  llvm::Expected<StopReply> stopReason();
  /// The values of the registers \p Wanted picks (every one without it),
  /// in the order of registers(), each in the target's byte order; one not
  /// picked, or the stub gives no value of, is empty.
  llvm::Expected<std::vector<std::vector<uint8_t>>>
  readRegisters(llvm::function_ref<bool(const Register &)> Wanted = nullptr);
  llvm::Expected<std::vector<uint8_t>> readRegister(const Register &R);
  llvm::Error writeRegister(const Register &R, llvm::ArrayRef<uint8_t> Value);
  /// The program counter's value, where the stub gives it.
  llvm::Expected<std::optional<uint64_t>> programCounter();
  llvm::Expected<std::vector<uint8_t>> readMemory(uint64_t Address,
                                                  uint64_t Size);
  llvm::Error writeMemory(uint64_t Address, llvm::ArrayRef<uint8_t> Bytes);

  /// Breakpoints (software 0, hardware 1) and watchpoints (write 2, read 3,
  /// access 4) of \p Kind at \p Address, of \p Size bytes or the size of a
  /// breakpoint instruction.
  llvm::Error setPoint(unsigned Kind, uint64_t Address, unsigned Size);
  llvm::Error clearPoint(unsigned Kind, uint64_t Address, unsigned Size);
  llvm::ArrayRef<Point> points() const { return Points; }

  /// Continue, or step the current thread one instruction, and wait at most
  /// \p Run for the next stop; a program still running then is interrupted,
  /// and its stop is returned. A breakpoint where the thread stands is
  /// lifted for one step first, so that the program leaves it.
  llvm::Expected<StopReply> resume(bool Step, std::chrono::milliseconds Run);
  /// Continue without waiting for the next stop: wait() or interrupt()
  /// takes it. A stop is returned at once where leaving a breakpoint ended
  /// otherwise than by its step.
  llvm::Expected<std::optional<StopReply>> go();
  /// Whether the program runs: until its stop is taken nothing of it is
  /// read or written.
  bool running() const { return Running; }
  /// The running program's next stop, or none where it still runs after
  /// \p Wait.
  llvm::Expected<std::optional<StopReply>> wait(std::chrono::milliseconds Wait);
  /// Interrupt the running program and take its stop.
  llvm::Expected<StopReply> interrupt();
  /// The shared libraries of the process, as the stub lists them
  /// (qXfer:libraries-svr4).
  llvm::Expected<std::vector<Library>> libraries();
  llvm::Expected<std::vector<uint64_t>> threads();
  /// Read registers of, and step, thread \p Thread from now on.
  llvm::Error selectThread(uint64_t Thread);
  /// The program's entry address as its auxiliary vector gives it
  /// (AT_ENTRY), or none for a stub that gives no vector.
  llvm::Expected<std::optional<uint64_t>> entryAddress();
  llvm::Error detach();
  llvm::Error kill();

private:
  llvm::Error send(llvm::StringRef Packet);
  llvm::Expected<std::string> receive(std::chrono::milliseconds Timeout);
  llvm::Expected<StopReply> stop(std::chrono::milliseconds Timeout);
  llvm::Expected<StopReply> run(bool Step, std::chrono::milliseconds Run);
  /// Send the packet that resumes the program, or steps its current thread.
  llvm::Error launch(bool Step);
  /// Step the thread off a breakpoint where it stands, lifted for that
  /// step; the stop that ends the resumption there, or none to go on.
  llvm::Expected<std::optional<StopReply>>
  leaveBreakpoint(bool Step, std::chrono::milliseconds Run);
  llvm::Error point(bool Set, const Point &P);
  /// An error for a program that has ended, or that runs.
  llvm::Error live() const;
  llvm::Error readDescription();

  std::unique_ptr<Transport> Stream;
  std::chrono::milliseconds Timeout;
  std::string Pending;
  bool Acknowledging = true;
  std::map<std::string, std::string> Features;
  std::string Architecture;
  std::vector<Register> Registers;
  bool LittleEndian = true;
  bool ByteOrderStated = false;
  /// The host's system as the stub names it (lldb's ostype), or empty.
  std::string System;
  bool Ended = false;
  bool Running = false;
  uint64_t PacketBytes = 4096;
  /// Whether the stub answers 'p', until it answers it with nothing.
  bool ReadsOneRegister = true;
  std::vector<Point> Points;
  std::optional<uint64_t> CurrentThread;
};

/// \p Data as the protocol frames it: "$", the data with '#', '$', '}' and
/// '*' escaped, "#" and the checksum.
std::string frame(llvm::StringRef Data);

/// A reply's data with its runs expanded, then its escapes undone, as GDB
/// reads them; an error for a run that repeats nothing or an escape at the
/// end.
llvm::Expected<std::string> expand(llvm::StringRef Data);

/// The stop reply \p Reply ("S", "T", "W", "X"), read.
llvm::Expected<StopReply> parseStop(llvm::StringRef Reply);

/// The name of signal \p Number in the numbering \p Numbers; empty where
/// it has none.
llvm::StringRef signalName(unsigned Number, SignalNumbers Numbers);

} // namespace neverd::remote

#endif // NEVERD_REMOTE_GDBREMOTE_H
