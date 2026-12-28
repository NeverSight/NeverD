//===- FileEngine.cpp - Shared file analysis -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The engine process answers one bounded MCP file query at a time. It
/// never owns a client's JSON-RPC IDs, cancellation state or result store.
//===----------------------------------------------------------------------===//

#include "FileEngine.h"

#include "FileEndpoint.h"
#include "ResourceLimits.h"
#include "common/IdleMemory.h"
#include "common/binary/ARMModes.h"
#include "common/binary/Tools.h"
#include "neverd-worker/ResourceLimits.h"

#include <algorithm>
#include <bitset>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace neverd::binmcp {
namespace {
using namespace local;
using namespace binary_tools;
using namespace std::chrono;
using namespace neverd::limits::mcp;
using Clock = steady_clock;

// Replies are worker responses, not client result snapshots. Allow the
// complete encoded page plus its revision and project envelope.
constexpr std::size_t MaxReply =
    ::neverd::limits::worker::kProtocolMaxBackendBytes + kStdioMaxLine;

void sendBytes(const Socket &Peer, const std::string &Bytes) {
  const auto N = static_cast<std::uint32_t>(Bytes.size());
  const unsigned char Header[] = {
      static_cast<unsigned char>(N >> 24), static_cast<unsigned char>(N >> 16),
      static_cast<unsigned char>(N >> 8), static_cast<unsigned char>(N)};
  if (!Peer.writeFrame(Header, Bytes))
    throw std::runtime_error("Cannot send local file engine frame");
}

void sendFrame(const Socket &Peer, const Json &Message, std::size_t Limit) {
  sendBytes(Peer, transport::serializeJson(Message, Limit));
}

std::string receiveBytes(const Socket &Peer, std::size_t Limit) {
  unsigned char Header[4];
  if (!Peer.read(Header, sizeof(Header)))
    throw std::runtime_error("Local file engine connection closed");
  const auto N = (std::uint32_t(Header[0]) << 24) |
                 (std::uint32_t(Header[1]) << 16) |
                 (std::uint32_t(Header[2]) << 8) | Header[3];
  if (!N || N > Limit)
    throw std::runtime_error("Invalid local file engine frame size");
  std::string Bytes(N, '\0');
  if (!Peer.read(Bytes.data(), N))
    throw std::runtime_error("Truncated local file engine frame");
  return Bytes;
}

Json receiveFrame(const Socket &Peer, std::size_t Limit) {
  return transport::parseJson(receiveBytes(Peer, Limit), Limit);
}

// A new or possibly retired connection needs confirmation. On an active
// connection only the reply should wake the reader.
constexpr char Admit = '?', Active = '!';

class Connection final : public Backend {
  std::vector<std::string> Offered;
  std::unique_ptr<Backend> Private;
  Endpoint Target;
  bool Trace;
  Socket Peer;
  Clock::time_point ActiveUntil{};

  void open() {
    Target.checkInput();
    auto Next = Target.connectOrLaunch();
    sendFrame(Next, {{"identity", Target.Identity}}, kStdioMaxLine);
    const auto Started = receiveFrame(Next, kStdioMaxLine);
    if (Started.contains("failure"))
      throw std::runtime_error(Started.at("failure").get<std::string>());
    const auto PID = Started.at("pid").get<std::uint64_t>();
    Offered = Started.at("operations").get<std::vector<std::string>>();
    if (Trace)
      std::cerr << "neverd-mcp: engine pid=" << PID << '\n';
    Peer = std::move(Next);
    ActiveUntil = {};
  }

  // False means only the slot probe was sent, so a retired host can be
  // replaced. Once the query is on the wire a lost reply must not replay it.
  bool submit(const Json &Request) {
    // Finish encoding before reserving a slot: the host serves these in
    // order and cannot make progress past a preempted encoder.
    const auto Bytes =
        transport::serializeJson(Request, transport::MaxJsonBytes);
    if (Clock::now() < ActiveUntil) {
      // Host::used() starts the idle interval after our last call. Recheck
      // after posting the probe in case we were descheduled across expiry.
      // On expiry close the unfinished slot before attempting a new hello.
      if (!Peer.write(&Active, 1) || Clock::now() >= ActiveUntil)
        return false;
    } else {
      char Byte;
      if (!Peer.write(&Admit, 1) || !Peer.read(&Byte, 1) || Byte != Admit)
        return false;
    }
    sendBytes(Peer, Bytes);
    return true;
  }

public:
  Connection(const std::filesystem::path &Input, seconds Idle, bool Trace)
      : Target(Input, Idle), Trace(Trace) {
    open();
  }

  Json call(const Json &Request) {
    const auto Start = Clock::now();
    if (!submit(Request)) {
      Peer = Socket();
      open();
      if (!submit(Request))
        throw std::runtime_error("Local file engine unavailable");
    }
    auto Reply = receiveFrame(Peer, MaxReply);
    ActiveUntil = Start + Target.Idle;
    if (Reply.contains("failure"))
      throw std::runtime_error(Reply.at("failure").get<std::string>());
    return Reply;
  }

  bool attached() const override { return false; }

  bool offers(const std::string &Operation) const override {
    return Private ? Private->offers(Operation)
                   : std::ranges::find(Offered, Operation) != Offered.end();
  }

  Json query(const std::string &Operation, const Json &Payload,
             const std::optional<std::string> &Revision) override {
    // Assuming a mode reloads the image. Never change a peer's decoding
    // choices, even transiently or on a failed request.
    if (!Private && Operation == arm_modes::AssumeOperation) {
      Target.checkInput();
      auto Session = openInput(Target.Input);
      Target.checkInput();
      auto Reply = Session->query(Operation, Payload, Revision);
      if (member(Reply, "status") == "ok") {
        Private = std::move(Session);
        Peer = Socket();
      }
      return Reply;
    }
    if (Private)
      return Private->query(Operation, Payload, Revision);
    return call({{"op", Operation},
                 {"payload", Payload},
                 {"revision", Revision ? Json(*Revision) : Json(nullptr)}});
  }

  Json namedIndexPage(Json &Payload,
                      const std::optional<std::string> &Revision) override {
    if (Private)
      return Private->namedIndexPage(Payload, Revision);
    auto Reply =
        call({{"op", "xrefs"},
              {"payload", Payload},
              {"named", true},
              {"revision", Revision ? Json(*Revision) : Json(nullptr)}});
    if (auto It = Reply.find("resolved_address"); It != Reply.end()) {
      Payload["address"] = std::move(*It);
      Reply.erase(It);
    }
    return Reply;
  }

  Json sampleFunctions(const Json &Payload,
                       const std::optional<std::string> &Revision) override {
    if (Private)
      return Private->sampleFunctions(Payload, Revision);
    return call({{"op", "functions"},
                 {"payload", Payload},
                 {"sample", true},
                 {"revision", Revision ? Json(*Revision) : Json(nullptr)}});
  }

  Json decompileText(const Json &Payload,
                     const std::optional<std::string> &Revision) override {
    if (Private)
      return Private->decompileText(Payload, Revision);
    return call({{"op", "decompile"},
                 {"payload", Payload},
                 {"text", true},
                 {"revision", Revision ? Json(*Revision) : Json(nullptr)}});
  }

  bool hasIdleWork() const override {
    return Private && Private->hasIdleWork();
  }
  bool idleStep() override { return Private && Private->idleStep(); }
};

// Only completed, successful reads. Formatting, temporary names, resource
// snapshots, cancellation and all request IDs stay in the frontend.
bool shareable(const Json &Request, const Json &Result) {
  if (member(Result, "status") != "ok")
    return false;
  if (member(Request, "op") == "xrefs")
    return member(Request, "named") == true &&
           member(member(Result, "payload"), "source") == "index";
  return member(Request, "op") == "decompile" &&
         member(Request, "text") == true;
}

class Host {
  Endpoint Target;
  Socket Listener;
  bool Trace;
  std::unique_ptr<Backend> Engine;
  std::vector<std::string> Offered;
  std::vector<Socket> Clients;
  Clock::time_point Deadline, Maintenance;
  Clock::time_point Purge = Clock::time_point::max();

  void used() {
    const auto Now = Clock::now();
    Deadline = Now + Target.Idle;
    Maintenance = Now + milliseconds(kStdioIdleGracePeriodMilliseconds);
    Purge = Now + milliseconds(kStdioIdlePurgeMilliseconds);
  }

  void join() {
    auto Client = Listener.acceptClient();
    try {
      const auto Hello = receiveFrame(Client, kStdioMaxLine);
      if (Hello.at("identity") != Target.Identity)
        throw std::runtime_error("File engine identity mismatch");
      if (Clients.size() >= kEngineMaxClients)
        throw std::runtime_error("Too many clients of this file engine");
      Target.checkInput();
      if (!Engine) {
        Engine = openInput(Target.Input);
        Target.checkInput();
        for (const auto &Tool : projectTools())
          if (Engine->offers(Tool.Operation))
            Offered.push_back(Tool.Operation);
      }
      sendFrame(Client, {{"pid", processId()}, {"operations", Offered}},
                kStdioMaxLine);
      Clients.push_back(std::move(Client));
      used();
    } catch (const std::exception &Error) {
      // A bad input is a launch error, just as it is for a private engine.
      sendFrame(Client, {{"failure", Error.what()}}, kStdioMaxLine);
    }
  }

  Json execute(const Json &Request) {
    try {
      const auto &Op = Request.at("op").get_ref<const std::string &>();
      // The transport is for file reads only. In particular it must never
      // expose the worker's open, edit, or mode-changing commands.
      if (Op == arm_modes::AssumeOperation ||
          (Op != "resolve" &&
           !std::ranges::any_of(projectTools(), [&](const Tool &T) {
             return T.Operation == Op;
           })))
        throw std::runtime_error("Unknown file engine operation");
      const auto &Payload = Request.at("payload");
      std::optional<std::string> Revision;
      if (!Request.at("revision").is_null())
        Revision = Request.at("revision").get<std::string>();
      if (Op == "xrefs" && Request.value("named", false)) {
        if (member(Payload, "source") != "index")
          throw std::runtime_error("Named reads require the reference index");
        auto Page = Payload;
        auto Reply = Engine->namedIndexPage(Page, Revision);
        if (member(Reply, "status") == "ok")
          Reply["resolved_address"] = std::move(Page.at("address"));
        return Reply;
      }
      if (Op == "decompile" && Request.value("text", false))
        return Engine->decompileText(Payload, Revision);
      if (Op == "functions" && Request.value("sample", false))
        return Engine->sampleFunctions(Payload, Revision);
      return Engine->query(Op, Payload, Revision);
    } catch (const std::exception &Error) {
      return {{"failure", Error.what()}};
    }
  }

  void dispatch(std::vector<Event> &Events) {
    // Admit ready peers together so they can send in parallel. Never
    // wait to fill a batch; take at most one request per frontend per round.
    std::vector<std::size_t> Ready;
    std::bitset<kEngineMaxClients> Taken, Failed;
    auto admit = [&] {
      for (std::size_t I = 0; I < Clients.size(); ++I) {
        if (Taken[I] || !Events[I + 1].revents)
          continue;
        Taken.set(I);
        char Byte;
        const auto &Peer = Clients[I];
        if (Peer.read(&Byte, 1) &&
            (Byte == Active || (Byte == Admit && Peer.write(&Admit, 1))))
          Ready.push_back(I);
        else
          Failed.set(I);
      }
    };
    admit();

    // Frontends encode the operation, payload and revision without the
    // stdio ID. Match the bytes exactly (including numeric types), not just
    // the function address or a hash. Links are assigned by each frontend.
    struct Reply {
      std::string Bytes;
      std::size_t End;
    };
    std::map<std::string, Reply> Replies;
    auto Named = Replies.end();
    std::size_t Remaining = kEngineBatchBytes, Executed = 0, Shared = 0;
    for (std::size_t Pos = 0; Pos < Ready.size(); ++Pos) {
      const auto Index = Ready[Pos];
      const auto &Peer = Clients[Index];
      try {
        auto Key = receiveBytes(Peer, transport::MaxJsonBytes);
        // A different read can publish new virtual references without
        // changing the project revision. Only adjacent, already admitted
        // identical reads can share this page.
        if (Named != Replies.end() &&
            (Named->first != Key || Pos >= Named->second.End)) {
          Remaining += Named->first.size() + Named->second.Bytes.size();
          Replies.erase(Named);
          Named = Replies.end();
        }
        if (const auto It = Replies.find(Key);
            It != Replies.end() && Pos < It->second.End) {
          ++Shared;
          sendBytes(Peer, It->second.Bytes);
          continue;
        }
        const auto Request = transport::parseJson(Key, transport::MaxJsonBytes);
        ++Executed;
        const auto Result = execute(Request);
        auto Bytes = transport::serializeJson(Result, MaxReply);
        if (Clients.size() > 1 && Key.size() + Bytes.size() <= Remaining &&
            shareable(Request, Result)) {
          // Include peers that arrived during analysis. Freeze the eligible
          // prefix *before* publishing the result: later calls must execute
          // again, even if they are admitted during another slow query.
          if (Taken.count() < Clients.size() && local::wait(Events, 0))
            admit();
          if (Pos + 1 < Ready.size()) {
            Remaining -= Key.size() + Bytes.size();
            auto It =
                Replies
                    .insert_or_assign(std::move(Key),
                                      Reply{std::move(Bytes), Ready.size()})
                    .first;
            if (member(Request, "op") == "xrefs")
              Named = It;
            sendBytes(Peer, It->second.Bytes);
            continue;
          }
        }
        sendBytes(Peer, Bytes);
      } catch (const std::exception &) {
        // A dropped reader must not discard an answer owed to its peers.
        Failed.set(Index);
      }
    }
    if (Executed) {
      used();
      if (Trace)
        std::cerr << "neverd-mcp: requests=" << Executed + Shared
                  << " executions=" << Executed << '\n';
    }
    for (std::size_t I = 0; I < Clients.size(); ++I)
      if (Failed[I])
        Clients[I] = Socket();
    std::erase_if(Clients, [](const auto &Peer) { return !Peer; });
  }

public:
  Host(const std::filesystem::path &Input, seconds Idle, bool Trace)
      : Target(Input, Idle), Listener(Target.listen()), Trace(Trace),
        Deadline(Clock::now() + seconds(kEngineStartupSeconds)) {}

  void run() {
    if (Trace)
      std::cerr << "neverd-mcp: listening pid=" << processId() << '\n';
    bool Accepted = false;
    for (;;) {
      std::vector<Event> Events{Listener.event()};
      for (const auto &Client : Clients)
        Events.push_back(Client.event());
      const auto Now = Clock::now();
      if ((Accepted && Clients.empty()) || Now >= Deadline) {
        // A new frontend may have connected after the last poll. Serialize
        // only the final check and unlink with connectOrLaunch().
        Gate Lock(Target);
        if (!local::wait(Events, 0)) {
          Listener = Socket();
          Target.removeSocket();
          return;
        }
      } else {
        auto Wake = Deadline;
        if (Engine && Engine->hasIdleWork())
          Wake = std::min(Wake, Maintenance);
        else
          Wake = std::min(Wake, Purge);
        const auto Delay = std::max(
            0LL,
            static_cast<long long>(ceil<milliseconds>(Wake - Now).count()));
        if (!local::wait(Events, static_cast<int>(Delay))) {
          const auto AfterWait = Clock::now();
          if (AfterWait >= Deadline)
            continue;
          if (Engine && Engine->hasIdleWork() && AfterWait >= Maintenance) {
            Engine->idleStep();
            Maintenance = Clock::now() + milliseconds(kStdioServeMilliseconds);
          } else if (AfterWait >= Purge) {
            // The engine, not the stdio client, owns the analysis heap.
            neverd::tools::releaseUnusedMemory();
            Purge = Clock::time_point::max();
            if (Trace)
              std::cerr << "neverd-mcp: idle purge\n";
          }
          continue;
        }
      }
      dispatch(Events);
      if (Events[0].revents) {
        Accepted = true;
        try {
          join();
        } catch (const std::exception &) {
          // The connecting frontend went away during the handshake.
        }
      }
    }
  }
};
} // namespace

std::unique_ptr<binary_tools::Backend>
connectFileEngine(const std::filesystem::path &Input, seconds Idle,
                  bool Trace) {
  return std::make_unique<Connection>(Input, Idle, Trace);
}

void hostFileEngine(const std::filesystem::path &Input, seconds Idle,
                    bool Trace) {
  Host(Input, Idle, Trace).run();
}
} // namespace neverd::binmcp
