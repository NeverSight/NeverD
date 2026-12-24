//===- NeverDCmdDebug.cpp - Drive a program under a GDB remote stub -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The `debug` command: connect to a GDB remote stub (gdbserver, lldb-server,
/// QEMU's gdbstub) and run the operations --do lists on one session, each
/// reported in turn. With --binary, an address may be a function's name, and
/// addresses the program stops at or registers hold are named by the
/// function that holds them; where the program lies past its link addresses
/// comes from the stub's auxiliary vector, or --load-bias.
///
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"

#include "neverd/remote/GdbRemote.h"
#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

using namespace llvm;

namespace neverd::cli {
namespace {

std::string hexAddress(uint64_t Value) {
  return "0x" + utohexstr(Value, /*LowerCase=*/true);
}

Error problem(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

/// The program's functions and data symbols, from --binary, and how far
/// past its link addresses it lies.
class Program {
public:
  ~Program() {
    if (Session)
      neverd_session_destroy(Session);
  }

  Error load(StringRef Path) {
    Session = neverd_session_create();
    const std::string File = Path.str();
    if (neverd_session_load(Session, File.c_str()) != 1)
      return problem("cannot load " + Path + ": " + takeLastError(Session));
    if (neverd_session_discover_functions(Session) < 0)
      return problem("function discovery failed: " + takeLastError(Session));
    for (int K = 0, N = neverd_func_count(Session); K < N; ++K)
      Spans.push_back({neverd_func_entry(Session, K),
                       uint64_t(std::max(neverd_func_size(Session, K), 0)), K});
    llvm::sort(Spans,
               [](const Span &A, const Span &B) { return A.Entry < B.Entry; });
    // The symbols that are no functions: data an address may name.
    const char *Listed = neverd_data_symbols_json(Session);
    if (!Listed)
      return problem("cannot list the symbols of " + Path + ": " +
                     takeLastError(Session));
    Expected<json::Value> Rows = json::parse(Listed);
    neverd_free_string(Listed);
    if (!Rows)
      return Rows.takeError();
    if (const json::Array *List = Rows->getAsArray())
      for (const json::Value &Row : *List) {
        const json::Object *Symbol = Row.getAsObject();
        uint64_t Address = 0;
        if (!Symbol || Symbol->getBoolean("literal").value_or(false) ||
            Symbol->getString("addr").value_or("").getAsInteger(0, Address))
          continue;
        Data.push_back({Address,
                        uint64_t(Symbol->getInteger("size").value_or(0)),
                        Symbol->getString("name").value_or("").str()});
      }
    llvm::stable_sort(Data, [](const Datum &A, const Datum &B) {
      return A.Address < B.Address;
    });
    return Error::success();
  }

  bool loaded() const { return Session != nullptr; }
  uint64_t linkEntry() const { return neverd_session_entry_addr(Session); }
  uint64_t Bias = 0;

  /// An address: a number, or the name of a function or of a data symbol.
  Expected<uint64_t> address(StringRef Text) const {
    uint64_t Value = 0;
    if (!Text.getAsInteger(0, Value))
      return Value;
    if (Session) {
      const std::string Name = Text.str();
      const int Index = neverd_func_find_by_name(Session, Name.c_str());
      if (Index >= 0)
        return neverd_func_entry(Session, Index) + Bias;
      for (const Datum &D : Data)
        if (D.Name == Text)
          return D.Address + Bias;
    }
    return problem("no address, function or symbol named " + Text);
  }

  /// What holds \p Address, as "name+0x10": a function, or a data symbol.
  std::string name(uint64_t Address) const {
    if (!Session || Address < Bias)
      return "";
    const uint64_t Link = Address - Bias;
    const auto Offset = [&](std::string Text, uint64_t Start) {
      if (Link != Start)
        Text += "+" + hexAddress(Link - Start);
      return Text;
    };
    auto It = llvm::upper_bound(
        Spans, Link, [](uint64_t A, const Span &S) { return A < S.Entry; });
    const auto Function = [&](const Span &S) {
      const char *Name = neverd_func_name(Session, S.Index);
      std::string Text = Name ? Name : "";
      neverd_free_string(Name);
      return Offset(std::move(Text), S.Entry);
    };
    const Span *Before = It == Spans.begin() ? nullptr : &*std::prev(It);
    if (Before &&
        (Link == Before->Entry || Link - Before->Entry < Before->Size))
      return Function(*Before);
    // A symbol of no size names its own address alone.
    auto Sym = llvm::upper_bound(
        Data, Link, [](uint64_t A, const Datum &D) { return A < D.Address; });
    if (Sym != Data.begin()) {
      --Sym;
      if (Link == Sym->Address || Link - Sym->Address < Sym->Size)
        return Offset(Sym->Name, Sym->Address);
    }
    // A function of no known size reaches to the next one, as far as the
    // image holds bytes: where a symbol table gives no sizes, the nearest
    // name before an address is its name.
    unsigned char Byte = 0;
    if (Before && !Before->Size &&
        neverd_read_bytes(Session, Link, &Byte, 1) == 1)
      return Function(*Before);
    return "";
  }

private:
  struct Span {
    uint64_t Entry, Size;
    int Index;
  };
  struct Datum {
    uint64_t Address, Size;
    std::string Name;
  };
  neverd_session_t Session = nullptr;
  std::vector<Span> Spans;
  std::vector<Datum> Data;
};

/// What the header of the program's file states: whether it is an ELF
/// file, and its byte order (an ELF file's data encoding, a Mach-O file's
/// magic, or a PE file's, always little).
struct FileHead {
  bool ELF = false;
  std::optional<bool> Little;
};

FileHead readHead(StringRef Path) {
  FileHead Out;
  ErrorOr<std::unique_ptr<MemoryBuffer>> File =
      MemoryBuffer::getFileSlice(Path, 8, 0);
  if (!File)
    return Out;
  const StringRef Head = (*File)->getBuffer();
  if (Head.starts_with("\x7f"
                       "ELF") &&
      Head.size() > 5) {
    Out.ELF = true;
    if (Head[5] == 1 || Head[5] == 2)
      Out.Little = Head[5] == 1;
  } else if (Head.starts_with("MZ") || Head.starts_with("\xcf\xfa\xed\xfe") ||
             Head.starts_with("\xce\xfa\xed\xfe")) {
    Out.Little = true;
  } else if (Head.starts_with("\xfe\xed\xfa\xcf") ||
             Head.starts_with("\xfe\xed\xfa\xce")) {
    Out.Little = false;
  }
  return Out;
}

/// The bytes of a value in the target's order, from a number.
std::vector<uint8_t> valueBytes(uint64_t Value, unsigned Size, bool Little) {
  std::vector<uint8_t> Out(Size);
  for (unsigned K = 0; K < Size && K < 8; ++K)
    Out[Little ? K : Size - 1 - K] = uint8_t(Value >> (8 * K));
  return Out;
}

/// A value's bytes as a number in the target's order, where it fits.
std::optional<uint64_t> numberOf(ArrayRef<uint8_t> Bytes, bool Little) {
  if (Bytes.empty() || Bytes.size() > 8)
    return std::nullopt;
  uint64_t V = 0;
  for (size_t K = 0; K < Bytes.size(); ++K)
    V |= uint64_t(Bytes[Little ? K : Bytes.size() - 1 - K]) << (8 * K);
  return V;
}

/// The size of a software breakpoint's instruction on \p Architecture.
unsigned breakpointBytes(StringRef Architecture) {
  if (Architecture.contains("aarch64") || Architecture.contains("arm") ||
      Architecture.contains("riscv") || Architecture.contains("mips") ||
      Architecture.contains("powerpc"))
    return 4;
  return 1;
}

json::Object stopJSON(const remote::StopReply &R, remote::Session &S,
                      const Program &P) {
  json::Object Out{{"kind", R.Type == remote::StopReply::Exited ? "exited"
                            : R.Type == remote::StopReply::Terminated
                                ? "terminated"
                                : "stopped"}};
  if (R.Type == remote::StopReply::Exited) {
    Out["status"] = R.Code;
  } else {
    Out["signal"] = R.Code;
    if (StringRef Name = remote::signalName(R.Code, S.signalNumbers());
        !Name.empty())
      Out["signal_name"] = Name;
  }
  if (R.Thread)
    Out["thread"] = hexAddress(*R.Thread);
  // Why: lldb's "reason", or GDB's swbreak, hwbreak and watchpoint keys.
  if (auto It = R.Pairs.find("reason"); It != R.Pairs.end())
    Out["reason"] = It->second;
  else if (R.Pairs.count("swbreak") || R.Pairs.count("hwbreak"))
    Out["reason"] = "breakpoint";
  if (R.WatchAddress) {
    Out["reason"] = "watchpoint";
    Out["watch_address"] = hexAddress(*R.WatchAddress);
    if (std::string Name = P.name(*R.WatchAddress); !Name.empty())
      Out["watch_symbol"] = Name;
  }
  if (!R.Output.empty())
    Out["output"] = R.Output;
  if (R.Type != remote::StopReply::Signal)
    return Out;
  // The program counter: as the reply gives it, or read from the stub.
  std::optional<uint64_t> Counter;
  if (const remote::Register *PC = S.programCounterRegister()) {
    const auto Found = llvm::find_if(R.Pairs, [&](const auto &Pair) {
      unsigned Number = 0;
      return !StringRef(Pair.first).getAsInteger(16, Number) &&
             Number == PC->Number;
    });
    std::string Bytes;
    if (Found != R.Pairs.end() && tryGetFromHex(Found->second, Bytes))
      Counter =
          numberOf(arrayRefFromStringRef<uint8_t>(Bytes), S.littleEndian());
  }
  if (!Counter) {
    Expected<std::optional<uint64_t>> Read = S.programCounter();
    if (Read)
      Counter = *Read;
    else
      Out["pc_error"] = toString(Read.takeError());
  }
  if (Counter) {
    Out["pc"] = hexAddress(*Counter);
    if (std::string Name = P.name(*Counter); !Name.empty())
      Out["symbol"] = Name;
  }
  return Out;
}

json::Object registerJSON(const remote::Register &R, ArrayRef<uint8_t> Value,
                          const remote::Session &S, const Program &P) {
  json::Object Row{{"name", R.Name}, {"bits", R.Bits}};
  if (Value.empty()) {
    Row["value"] = nullptr;
    return Row;
  }
  Row["bytes"] = toHex(Value, /*LowerCase=*/true);
  if (auto V = numberOf(Value, S.littleEndian())) {
    Row["value"] = hexAddress(*V);
    if (std::string Name = P.name(*V); !Name.empty())
      Row["symbol"] = Name;
  }
  return Row;
}

const remote::Register *findRegister(const remote::Session &S, StringRef Name) {
  for (const remote::Register &R : S.registers())
    if (R.Name == Name)
      return &R;
  return nullptr;
}

/// Run one operation; its report or why it failed.
Expected<json::Object> runOperation(remote::Session &S, const Program &P,
                                    ArrayRef<StringRef> Words,
                                    std::chrono::milliseconds Run) {
  const StringRef Op = Words.front();
  const auto Need = [&](size_t N) -> Error {
    if (Words.size() != N + 1)
      return problem(Op + " takes " + Twine(N) + " arguments");
    return Error::success();
  };
  json::Object Out{{"op", Op.str()}};
  if (Op == "features") {
    json::Object Features;
    for (const auto &[Key, Value] : S.features())
      Features[Key] = Value;
    Out["features"] = std::move(Features);
    return Out;
  }
  if (Op == "state") {
    auto R = S.stopReason();
    if (!R)
      return R.takeError();
    Out["stop"] = stopJSON(*R, S, P);
    return Out;
  }
  if (Op == "regs") {
    // The general registers, as GDB lists them, or every one.
    const bool All = Words.size() == 2 && Words[1] == "all";
    if (Words.size() > 2 || (Words.size() == 2 && !All))
      return problem("regs takes nothing, or all");
    const auto Shown = [&](const remote::Register &R) {
      return All || (R.General && !R.Derived);
    };
    auto Values = S.readRegisters(Shown);
    if (!Values)
      return Values.takeError();
    json::Array Rows;
    for (size_t K = 0; K < S.registers().size(); ++K)
      if (Shown(S.registers()[K]))
        Rows.push_back(registerJSON(S.registers()[K], (*Values)[K], S, P));
    Out["registers"] = std::move(Rows);
    return Out;
  }
  if (Op == "reg") {
    if (Error E = Need(1))
      return std::move(E);
    const remote::Register *R = findRegister(S, Words[1]);
    if (!R)
      return problem("the target has no register " + Words[1]);
    auto Value = S.readRegister(*R);
    if (!Value)
      return Value.takeError();
    json::Array Rows;
    Rows.push_back(registerJSON(*R, *Value, S, P));
    Out["registers"] = std::move(Rows);
    return Out;
  }
  if (Op == "wreg") {
    if (Error E = Need(2))
      return std::move(E);
    const remote::Register *R = findRegister(S, Words[1]);
    if (!R)
      return problem("the target has no register " + Words[1]);
    if (R->Bits > 64)
      return problem("wreg writes registers of at most 64 bits");
    auto V = P.address(Words[2]);
    if (!V)
      return V.takeError();
    if (Error E =
            S.writeRegister(*R, valueBytes(*V, R->Bits / 8, S.littleEndian())))
      return std::move(E);
    return Out;
  }
  if (Op == "mem") {
    if (Error E = Need(2))
      return std::move(E);
    auto At = P.address(Words[1]);
    if (!At)
      return At.takeError();
    uint64_t Size = 0;
    if (Words[2].getAsInteger(0, Size))
      return problem("mem takes a size, not " + Words[2]);
    auto Bytes = S.readMemory(*At, Size);
    if (!Bytes)
      return Bytes.takeError();
    Out["address"] = hexAddress(*At);
    if (std::string Name = P.name(*At); !Name.empty())
      Out["symbol"] = Name;
    Out["bytes"] = toHex(*Bytes, /*LowerCase=*/true);
    return Out;
  }
  if (Op == "wmem") {
    if (Error E = Need(2))
      return std::move(E);
    auto At = P.address(Words[1]);
    if (!At)
      return At.takeError();
    std::string Bytes;
    if (!tryGetFromHex(Words[2], Bytes))
      return problem("wmem takes hexadecimal bytes");
    if (Error E = S.writeMemory(*At, arrayRefFromStringRef<uint8_t>(Bytes)))
      return std::move(E);
    Out["address"] = hexAddress(*At);
    return Out;
  }
  // Breakpoints, hardware breakpoints and watchpoints, set and cleared.
  struct PointOp {
    StringRef Name;
    unsigned Kind;
    bool Set;
  };
  static const PointOp Points[] = {{"break", 0, true},  {"clear", 0, false},
                                   {"hbreak", 1, true}, {"hclear", 1, false},
                                   {"watch", 2, true},  {"unwatch", 2, false},
                                   {"rwatch", 3, true}, {"unrwatch", 3, false},
                                   {"awatch", 4, true}, {"unawatch", 4, false}};
  for (const PointOp &Point : Points) {
    if (Op != Point.Name)
      continue;
    // A watchpoint takes its size; a breakpoint may take its kind, the
    // size of its instruction where the code is not the architecture's
    // usual (2 for Thumb or compressed RISC-V code).
    const bool Watch = Point.Kind >= 2;
    if (Words.size() != 3 && (Watch || Words.size() != 2))
      return problem(Op + (Watch ? " takes an address and a size"
                                 : " takes an address, and a kind where the "
                                   "code needs another"));
    auto At = P.address(Words[1]);
    if (!At)
      return At.takeError();
    uint64_t Size = breakpointBytes(S.architecture());
    if (Words.size() == 3 &&
        (Words[2].getAsInteger(0, Size) || !Size || Size > 64))
      return problem(Op + " takes a " + (Watch ? "size" : "kind") +
                     " of 1 to 64, not " + Words[2]);
    if (Error E = Point.Set ? S.setPoint(Point.Kind, *At, unsigned(Size))
                            : S.clearPoint(Point.Kind, *At, unsigned(Size)))
      return std::move(E);
    Out["address"] = hexAddress(*At);
    if (std::string Name = P.name(*At); !Name.empty())
      Out["symbol"] = Name;
    return Out;
  }
  if (Op == "continue" || Op == "step") {
    if (Error E = Need(0))
      return std::move(E);
    auto R = S.resume(Op == "step", Run);
    if (!R)
      return R.takeError();
    Out["stop"] = stopJSON(*R, S, P);
    return Out;
  }
  if (Op == "threads") {
    if (Error E = Need(0))
      return std::move(E);
    auto Threads = S.threads();
    if (!Threads)
      return Threads.takeError();
    json::Array Ids;
    for (uint64_t T : *Threads)
      Ids.push_back(hexAddress(T));
    Out["threads"] = std::move(Ids);
    return Out;
  }
  if (Op == "thread") {
    if (Error E = Need(1))
      return std::move(E);
    uint64_t Thread = 0;
    if (Words[1].getAsInteger(0, Thread))
      return problem("thread takes a thread id");
    if (Error E = S.selectThread(Thread))
      return std::move(E);
    return Out;
  }
  if (Op == "detach" || Op == "kill") {
    if (Error E = Need(0))
      return std::move(E);
    if (Error E = Op == "detach" ? S.detach() : S.kill())
      return std::move(E);
    return Out;
  }
  return problem("no operation " + Op + "; see neverd debug --help");
}

void printText(const json::Object &Report) {
  outs() << Report.getString("op").value_or("");
  if (auto Error = Report.getString("error")) {
    outs() << ": error: " << *Error << "\n";
    return;
  }
  if (const json::Array *Regs = Report.getArray("registers")) {
    outs() << "\n";
    for (const json::Value &V : *Regs) {
      const json::Object &R = *V.getAsObject();
      outs() << "  " << left_justify(R.getString("name").value_or(""), 8)
             << " ";
      if (auto Value = R.getString("value"))
        outs() << *Value;
      else if (auto Bytes = R.getString("bytes"))
        outs() << "bytes " << *Bytes;
      else
        outs() << "<unavailable>";
      if (auto Fn = R.getString("symbol"))
        outs() << " <" << *Fn << ">";
      outs() << "\n";
    }
    return;
  }
  if (const json::Object *Stop = Report.getObject("stop")) {
    const StringRef Kind = Stop->getString("kind").value_or("");
    outs() << ": " << Kind;
    if (Kind == "exited")
      outs() << " with status " << Stop->getInteger("status").value_or(0);
    else if (auto Name = Stop->getString("signal_name"))
      outs() << " by " << *Name;
    else
      outs() << " by signal " << Stop->getInteger("signal").value_or(0);
    if (auto Reason = Stop->getString("reason"))
      outs() << " (" << *Reason << ")";
    if (auto PC = Stop->getString("pc"))
      outs() << " at " << *PC;
    if (auto Fn = Stop->getString("symbol"))
      outs() << " <" << *Fn << ">";
    if (auto Thread = Stop->getString("thread"))
      outs() << " thread " << *Thread;
    if (auto Watched = Stop->getString("watch_address")) {
      outs() << " touching " << *Watched;
      if (auto Symbol = Stop->getString("watch_symbol"))
        outs() << " <" << *Symbol << ">";
    }
    if (auto Problem = Stop->getString("pc_error"))
      outs() << " (no program counter: " << *Problem << ")";
    outs() << "\n";
    if (auto Output = Stop->getString("output")) {
      outs() << "  output: " << *Output;
      if (!Output->ends_with("\n"))
        outs() << "\n";
    }
    return;
  }
  if (const json::Object *Features = Report.getObject("features")) {
    outs() << "\n";
    std::vector<std::string> Keys;
    for (const auto &Item : *Features)
      Keys.push_back(Item.first.str());
    llvm::sort(Keys);
    for (const std::string &Key : Keys)
      outs() << "  " << Key << " " << Features->getString(Key).value_or("")
             << "\n";
    return;
  }
  if (auto Bytes = Report.getString("bytes")) {
    outs() << " " << Report.getString("address").value_or("");
    if (auto Symbol = Report.getString("symbol"))
      outs() << " <" << *Symbol << ">";
    outs() << ": " << *Bytes;
  } else if (const json::Array *Threads = Report.getArray("threads")) {
    for (const json::Value &T : *Threads)
      outs() << " " << T.getAsString().value_or("");
  } else if (auto At = Report.getString("address")) {
    outs() << " " << *At;
    if (auto Fn = Report.getString("symbol"))
      outs() << " <" << *Fn << ">";
  }
  outs() << "\n";
}

} // namespace

int runDebug() {
  using namespace std::chrono;
  Program P;
  if (!DebugBinary.empty())
    if (Error E = P.load(DebugBinary)) {
      WithColor::error() << toString(std::move(E)) << "\n";
      return 1;
    }
  const milliseconds Reply(DebugReplyMs.getValue());
  const milliseconds Run(DebugRunMs.getValue());
  auto Stream = remote::Transport::connect(DebugConnect, Reply);
  if (!Stream) {
    WithColor::error() << toString(Stream.takeError()) << "\n";
    return 1;
  }
  remote::Session S(std::move(*Stream), Reply);
  if (Error E = S.start()) {
    WithColor::error() << toString(std::move(E)) << "\n";
    return 1;
  }
  json::Object Result{{"architecture", S.architecture().str()}};
  // The byte order: as given; else the stub's own word, the header of the
  // program's file, or the order GDB takes for the architecture.
  const FileHead Head =
      DebugBinary.empty() ? FileHead() : readHead(DebugBinary);
  StringRef OrderFrom = S.byteOrderStated() ? "stub" : "architecture";
  if (!DebugByteOrder.empty()) {
    if (DebugByteOrder != "little" && DebugByteOrder != "big") {
      WithColor::error() << "--byte-order takes little or big\n";
      return 1;
    }
    S.setLittleEndian(DebugByteOrder == "little");
    OrderFrom = "given";
  } else if (!S.byteOrderStated() && Head.Little) {
    S.setLittleEndian(*Head.Little);
    OrderFrom = "binary";
  }
  Result["byte_order"] = S.littleEndian() ? "little" : "big";
  Result["byte_order_from"] = OrderFrom;
  // Where the program lies past its link addresses: as given, or its entry
  // as the stub's auxiliary vector gives it less its link entry.
  if (!DebugLoadBias.empty()) {
    if (StringRef(DebugLoadBias).getAsInteger(0, P.Bias)) {
      WithColor::error() << "--load-bias takes a number\n";
      return 1;
    }
    Result["load_bias"] = hexAddress(P.Bias);
    Result["load_bias_from"] = "given";
  } else if (P.loaded()) {
    // The auxiliary vector of a process names the entry of its ELF
    // program; no other format's.
    std::optional<uint64_t> Entry;
    if (Head.ELF) {
      auto Read = S.entryAddress();
      if (!Read) {
        WithColor::error() << toString(Read.takeError()) << "\n";
        return 1;
      }
      Entry = *Read;
    }
    if (Entry) {
      P.Bias = *Entry - P.linkEntry();
      Result["load_bias"] = hexAddress(P.Bias);
      Result["load_bias_from"] = "auxv";
    } else {
      WithColor::warning() << "the stub gives no entry address for the "
                              "program (the auxiliary vector of an ELF "
                              "program): it is taken at its link addresses; "
                              "--load-bias sets where it lies\n";
      Result["load_bias"] = hexAddress(0);
      Result["load_bias_from"] = "none";
    }
  }
  if (!JsonOutput) {
    outs() << "connected: " << S.architecture() << ", " << S.registers().size()
           << " registers, " << (S.littleEndian() ? "little" : "big")
           << "-endian (" << OrderFrom << ")";
    if (auto Bias = Result.getString("load_bias"))
      outs() << ", load bias " << *Bias << " ("
             << Result.getString("load_bias_from").value_or("") << ")";
    outs() << "\n";
  }
  // The operations, parted by ';', each its words parted by spaces.
  json::Array Reports;
  bool Failed = false;
  SmallVector<StringRef, 16> Operations;
  StringRef(DebugOperations).split(Operations, ';', -1, false);
  for (StringRef Text : Operations) {
    SmallVector<StringRef, 4> Words;
    Text.split(Words, ' ', -1, false);
    if (Words.empty())
      continue;
    Expected<json::Object> Report = runOperation(S, P, Words, Run);
    json::Object Row;
    if (Report) {
      Row = std::move(*Report);
    } else {
      Row = json::Object{{"op", Words.front().str()},
                         {"error", toString(Report.takeError())}};
      Failed = true;
    }
    if (!JsonOutput)
      printText(Row);
    Reports.push_back(std::move(Row));
    if (Failed)
      break;
  }
  if (JsonOutput) {
    Result["operations"] = std::move(Reports);
    outs() << formatv("{0:2}", json::Value(std::move(Result))) << "\n";
  }
  return Failed ? 1 : 0;
}

} // namespace neverd::cli
