//===- ProtocolTests.cpp - MCP lifecycle, tools and resources -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The server over a backend that records each query and answers what the
/// case sets; no engine runs.
///
//===----------------------------------------------------------------------===//

#include "Server.h"
#include "StdioTransport.h"
#include "Testing.h"
#include "common/binary/FileCache.h"
#include "common/binary/ResourceLimits.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#ifdef __linux__
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>
#endif

using namespace neverd::binmcp;
using namespace neverd::binary_tools;
using neverd::binmcp::test::require;
namespace transport = neverd::transport;

namespace {
struct FakeBackend final : Backend {
  bool Attached = false;
  struct Call {
    std::string Operation;
    Json Payload;
    std::optional<std::string> Revision;
  };
  std::vector<Call> Calls;
  Json Response{{"type", "response"},
                {"status", "ok"},
                {"revision", "42"},
                {"payload", {{"items", Json::array()}}}};
  /// Answers in turn, before Response.
  std::deque<Json> Replies;
  std::atomic<unsigned> IdleSteps = 0, IdleWork = 0;

  explicit FakeBackend(bool Attached = false) : Attached(Attached) {}
  Json query(const std::string &Operation, const Json &Payload,
             const std::optional<std::string> &Revision) override {
    Calls.push_back({Operation, Payload, Revision});
    if (Replies.empty())
      return Response;
    auto Next = std::move(Replies.front());
    Replies.pop_front();
    return Next;
  }
  bool attached() const override { return Attached; }
  bool hasIdleWork() const override { return IdleSteps < IdleWork; }
  bool idleStep() override {
    ++IdleSteps;
    return true;
  }
};

Json request(const char *Method, Json Params = nullptr, Json ID = 1) {
  Json Message{{"jsonrpc", "2.0"}, {"method", Method}};
  if (!ID.is_null())
    Message["id"] = std::move(ID);
  if (!Params.is_null())
    Message["params"] = std::move(Params);
  return Message;
}

Json initialize() {
  return request("initialize",
                 {{"protocolVersion", std::string(ProtocolVersion)},
                  {"capabilities", Json::object()},
                  {"clientInfo", {{"name", "test"}, {"version", "1"}}}});
}

void ready(Server &Service) {
  require(Service.handle(initialize())["protocolVersion"] ==
              std::string(ProtocolVersion),
          "initialize answers the protocol version");
  Service.handle(request("notifications/initialized", nullptr, nullptr));
}

int rpcError(Server &Service, const Json &Message) {
  try {
    Service.handle(Message);
  } catch (const RpcError &Error) {
    return Error.Code;
  }
  throw std::runtime_error("expected an RPC error for " + Message.dump());
}

Json call(Server &Service, const char *Tool, Json Arguments = Json::object()) {
  return Service.handle(request(
      "tools/call", {{"name", Tool}, {"arguments", std::move(Arguments)}}));
}

std::string text(const Json &Result, std::size_t Index = 0) {
  return Result.at("content").at(Index).at("text").get<std::string>();
}

/// The header line of a code result, and the code after it.
std::pair<Json, std::string> code(const Json &Result) {
  const auto Whole = text(Result);
  const auto Newline = Whole.find('\n');
  return {transport::parseJson(Whole.substr(0, Newline)),
          Newline == std::string::npos ? "" : Whole.substr(Newline + 1)};
}

/// The lines serve() writes for \p Input, once it has read all of it.
std::vector<Json> served(Server &Service, Backend &Session, std::string Input) {
  std::size_t At = 0;
  std::string Output;
  const auto Status = serve(
      Service, Session,
      [&](char *Into, std::size_t Size) {
        const auto Count = std::min(Size, Input.size() - At);
        std::copy_n(Input.data() + At, Count, Into);
        At += Count;
        return Count;
      },
      [&](std::string_view Line) {
        Output += Line;
        return true;
      });
  require(Status == 0, "serve ends when its input does");
  std::vector<Json> Lines;
  for (std::size_t Start = 0; Start < Output.size();) {
    const auto End = Output.find('\n', Start);
    Lines.push_back(transport::parseJson(Output.substr(Start, End - Start)));
    Start = End + 1;
  }
  return Lines;
}

std::string line(const Json &Message) { return Message.dump() + "\n"; }
} // namespace

MCP_TEST(HandshakeAndLifecycle) {
  FakeBackend Session;
  Server Service(Session);
  require(rpcError(Service, request("tools/list")) == -32002,
          "tools wait for initialization");
  ready(Service);
  const auto Tools = Service.handle(request("tools/list"))["tools"];
  // Only a 32-bit ARM image's own session decodes with assumed modes.
  require(Tools.size() == projectTools().size() - 1,
          "all shared project tools");
  for (const auto &Listed : Tools) {
    require(!Listed.contains("operation"), "the operation is not listed");
    require(Listed["annotations"]["readOnlyHint"] == true, "tools only read");
  }
  require(rpcError(Service, initialize()) == -32600, "one initialization");
}

MCP_TEST(AClientMayAskForFilesByName) {
  // Where the host keeps the input, its project and what was read with it.
  const std::string Folder = "/volumes/case 12";
  const Json Metadata{
      {"status", "ok"},
      {"revision", "42"},
      {"payload",
       {{"path", Folder + "/sample.exe"},
        {"architecture", "x86_64"},
        {"sha256", "ab"},
        {"project", {{"folder", Folder + "/sample.exe.neverd"}}},
        {"pdb", {{"path", Folder + "/symbols/sample.pdb"}, {"mode", "file"}}},
        {"map", nullptr},
        {"debug_info",
         {{"enabled", true},
          {"kind", "pdb"},
          {"path", Folder + "/symbols/sample.pdb"},
          {"files",
           Json::array({{{"kind", "pdb"},
                         {"path", Folder + "/symbols/sample.pdb"}}})}}}}}};
  const Json Headers{
      {"status", "ok"},
      {"revision", "42"},
      {"payload",
       {{"view", "headers"},
        {"headers",
         {{"file_path", Folder + "/sample.exe"},
          // The image's own record of where it was built stays.
          {"dynamic", {{"pdb_path", "C:\\build\\sample.pdb"}}},
          {"debug_info",
           {{"path", Folder + "/sample.exe"},
            {"files", Json::array({{{"path", Folder + "/sample.exe"}}})}}}}}}}};
  const auto Read = [&](bool Named) {
    FakeBackend Session;
    Server Service(Session);
    Json Capabilities = Json::object();
    if (Named)
      Capabilities["experimental"] = {{"neverd", {{"nameFiles", true}}}};
    Service.handle(request(
        "initialize", {{"protocolVersion", std::string(ProtocolVersion)},
                       {"capabilities", std::move(Capabilities)},
                       {"clientInfo", {{"name", "test"}, {"version", "1"}}}}));
    Service.handle(request("notifications/initialized", nullptr, nullptr));
    Session.Response = Metadata;
    auto Text = text(call(Service, "project_metadata"));
    Session.Response = Headers;
    Text += text(call(Service, "inspect_binary", {{"view", "headers"}}));
    return Text;
  };
  for (const bool Asked : {false, true}) {
    FakeBackend Session;
    Server Service(Session);
    Json Capabilities = Json::object();
    if (Asked)
      Capabilities["experimental"] = {{"neverd", {{"nameFiles", true}}}};
    const auto Answer = Service.handle(request(
        "initialize", {{"protocolVersion", std::string(ProtocolVersion)},
                       {"capabilities", std::move(Capabilities)},
                       {"clientInfo", {{"name", "test"}, {"version", "1"}}}}));
    const bool Said =
        member(member(member(Answer["capabilities"], "experimental"), "neverd"),
               "nameFiles") == true;
    require(Said == Asked, "the server says back that it names files");
  }
  const auto Located = Read(false);
  require(Located.find(Folder + "/sample.exe") != std::string::npos,
          "a client that does not ask reads the input's location");
  const auto Named = Read(true);
  require(Named.find("/volumes/") == std::string::npos,
          "no answer locates a file: " + Named);
  const auto Shown =
      transport::parseJson(Named.substr(0, Named.find("}{") + 1));
  require(Shown["path"] == "sample.exe" && Shown["pdb"]["path"] == "sample.pdb",
          "the input and its debug file go by name: " + Shown.dump());
  require(Shown["debug_info"]["files"][0]["path"] == "sample.pdb" &&
              Shown["debug_info"]["path"] == "sample.pdb",
          "every file a load read goes by name");
  require(Named.find("\"file_path\":\"sample.exe\"") != std::string::npos &&
              Named.find("build") != std::string::npos,
          "the headers name the input and keep the image's own record");
}

MCP_TEST(MetadataDescribesTheInputNotTheWorkersWork) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "7"},
      {"payload",
       {{"path", "sample.exe"},
        {"architecture", "x86_64"},
        {"format", "PE"},
        {"function_count", 12},
        {"analyzed", false},
        {"sha256", "ab"},
        {"analysis_sections_supported", true},
        {"browse_cache", {{"enabled", true}, {"hits", 0}, {"misses", 3}}},
        {"listing_facts", {{"bytes", 0}, {"hits", 0}}},
        {"listing_page_deltas", 0},
        {"named_view_renders", 4},
        {"prepared_views_made", 0},
        {"names_prepared", 2},
        {"store_keeps_settled", 0}}}};
  const auto Shown =
      transport::parseJson(text(call(Service, "project_metadata")));
  for (const char *Kept : {"path", "architecture", "format", "function_count",
                           "sha256", "revision"})
    require(Shown.contains(Kept), std::string("keeps ") + Kept);
  for (const char *Counter :
       {"analysis_sections_supported", "browse_cache", "listing_facts",
        "listing_page_deltas", "named_view_renders", "prepared_views_made",
        "names_prepared", "store_keeps_settled"})
    require(!Shown.contains(Counter),
            std::string("leaves out ") + Counter + ": " + Shown.dump());
}

MCP_TEST(AnAgentReadsARMModesInItsOwnTerms) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  // A client lists the tools first, which settles once whether this session
  // decodes with assumed modes: this image is no 32-bit ARM one.
  Service.handle(request("tools/list"));
  // The modes a person asserted are their word, not the image's: they show,
  // and the rest of the load choice stays the workbench's bookkeeping.
  Session.Response = {
      {"status", "ok"},
      {"revision", "42"},
      {"payload",
       {{"architecture", "arm"},
        {"load_options",
         {{"loader", "auto"}, {"arm_function_modes", {{"0x1874", "arm"}}}}}}}};
  auto Metadata = transport::parseJson(text(call(Service, "project_metadata")));
  require(Metadata["arm_function_modes"]["0x1874"] == "arm" &&
              !Metadata.contains("load_options"),
          "asserted modes show: " + Metadata.dump());
  Session.Response["payload"]["load_options"] = {{"loader", "auto"}};
  Metadata = transport::parseJson(text(call(Service, "project_metadata")));
  require(!Metadata.contains("arm_function_modes"),
          "an image with none asserted says nothing of them");

  const Json ARM{{"status", "ok"},
                 {"revision", "42"},
                 {"payload", {{"architecture", "arm"}}}};
  const Json MIPS{{"status", "ok"},
                  {"revision", "42"},
                  {"payload", {{"architecture", "mips"}}}};
  const auto Failure = [](const char *Code, const char *Message) {
    return Json{{"status", "error"},
                {"revision", "42"},
                {"error", {{"code", Code}, {"message", Message}}}};
  };
  const auto Read = [&](const char *Tool, std::deque<Json> Replies) {
    Session.Calls.clear();
    Session.Replies = std::move(Replies);
    const auto Result = call(Service, Tool, {{"address", "0x1874"}});
    require(Result["isError"] == true, "a failure stays one");
    Session.Replies.clear();
    return transport::parseJson(text(Result))["error"];
  };
  // The engine names its command line's option for a function without a
  // mode. An agent has no command line.
  auto Error =
      Read("read_decompilation",
           {Failure("analysis_failed",
                    "ARM/Thumb mode cannot be established for function at "
                    "0x1874; supply --arm-function-mode=0xADDRESS:arm|thumb")});
  auto Message = Error["message"].get<std::string>();
  require(Error["code"] == "instruction_mode_unknown" &&
              Message.rfind("ARM/Thumb mode cannot be established for "
                            "function at 0x1874. The person who loaded",
                            0) == 0 &&
              Message.find("--") == std::string::npos &&
              Message.find("0xADDRESS:arm or 0xADDRESS:thumb") !=
                  std::string::npos,
          "the remedy is one an agent can pass on: " + Message);
  require(Session.Calls.size() == 1, "which needs no second question");
  // No instruction decodes at an address: on a 32-bit ARM image for want of
  // a mode, on another for its own reasons.
  const char *Undecoded = "unknown or conflicting instruction mode at address";
  Error = Read("read_disassembly", {Failure("engine_error", Undecoded), ARM});
  Message = Error["message"].get<std::string>();
  require(Error["code"] == "instruction_mode_unknown" &&
              Message.rfind(std::string(Undecoded) + ". The person", 0) == 0,
          "an ARM image's reader is told who supplies the mode: " + Message);
  Error = Read("read_disassembly", {Failure("engine_error", Undecoded), MIPS});
  require(Error["code"] == "engine_error" && Error["message"] == Undecoded,
          "another image's failure is the engine's: " + Error.dump());
  Error =
      Read("read_disassembly", {Failure("engine_error", "no such address")});
  require(Error["message"] == "no such address" && Session.Calls.size() == 1,
          "and any other failure is left alone");
}

MCP_TEST(AnAgentAssumesARMModesForItsOwnSession) {
  const Json ARM32{
      {"status", "ok"},
      {"revision", "7"},
      {"payload",
       {{"architecture", "arm"},
        {"bitness", 32},
        {"load_options",
         {{"loader", "auto"}, {"arm_function_modes", {{"0x100", "thumb"}}}}}}}};
  const auto Offered = [](Server &Service) {
    // Kept: a loop over a member of the temporary would outlive it.
    const auto Listed = Service.handle(request("tools/list"));
    for (const auto &Tool : Listed.at("tools"))
      if (Tool.at("name") == "assume_arm_modes")
        return true;
    return false;
  };
  // Only a 32-bit ARM image NeverD loads by its own format, in a session of
  // its own, decodes again with assumed modes.
  {
    FakeBackend Session;
    Session.Response = ARM32;
    Server Service(Session);
    ready(Service);
    require(Offered(Service), "a 32-bit ARM image offers assumptions");
  }
  for (const auto &[Field, Value] : std::vector<std::pair<std::string, Json>>{
           {"architecture", "x86_64"}, {"bitness", 64}}) {
    FakeBackend Session;
    Session.Response = ARM32;
    Session.Response["payload"][Field] = Value;
    Server Service(Session);
    ready(Service);
    require(!Offered(Service), "another image does not: " + Field);
  }
  {
    FakeBackend Session;
    Session.Response = ARM32;
    Session.Response["payload"]["load_options"] = {{"loader", "binary"},
                                                   {"processor", "thumb"}};
    Server Service(Session);
    ready(Service);
    require(!Offered(Service), "nor a binary file read as one processor");
  }
  {
    FakeBackend Session(/*Attached=*/true);
    Session.Response = ARM32;
    Server Service(Session);
    ready(Service);
    require(!Offered(Service), "nor a workbench's session");
  }

  FakeBackend Session;
  Session.Response = ARM32;
  Server Service(Session);
  ready(Service);
  require(Offered(Service), "listed for this session");
  const auto Assume = [&](Json Modes, std::deque<Json> Replies) {
    Session.Calls.clear();
    Session.Replies = std::move(Replies);
    auto Result = call(Service, "assume_arm_modes", {{"modes", Modes}});
    Session.Replies.clear();
    return Result;
  };
  const auto Decoded = [](const char *Revision) {
    return Json{
        {"status", "ok"}, {"revision", Revision}, {"payload", Json::object()}};
  };
  const auto Entry = [](const char *Address, const char *Mode) {
    return Json{{"address", Address}, {"mode", Mode}};
  };
  // The person's modes and the assumed ones decode the image again, and the
  // answer keeps them apart.
  auto Result =
      Assume(Json::array({Entry("0x00001874", "arm")}), {ARM32, Decoded("8")});
  auto Answer = transport::parseJson(text(Result));
  require(Result["isError"] == false && Session.Calls.size() == 2 &&
              Session.Calls[1].Operation == "assume_arm_modes" &&
              Session.Calls[1].Payload["arm_function_modes"] ==
                  Json{{"0x100", "thumb"}, {"0x1874", "arm"}},
          "both decode: " + Session.Calls.back().Payload.dump());
  require(Answer["revision"] == "8" &&
              Answer["assumed"] == Json{{"0x1874", "arm"}} &&
              Answer["asserted"] == Json{{"0x100", "thumb"}},
          "assumed apart from asserted: " + text(Result));
  // Another adds to them; the person's own mode needs no assumption.
  Result =
      Assume(Json::array({Entry("0x2000", "thumb"), Entry("0x100", "thumb")}),
             {Decoded("9")});
  Answer = transport::parseJson(text(Result));
  require(Session.Calls.size() == 1 &&
              Session.Calls[0].Payload["arm_function_modes"] ==
                  Json{{"0x100", "thumb"},
                       {"0x1874", "arm"},
                       {"0x2000", "thumb"}} &&
              Answer["assumed"] == Json{{"0x1874", "arm"}, {"0x2000", "thumb"}},
          "added: " + text(Result));
  // An assumption cannot replace the person's word, nor name no address.
  for (const auto &Refused :
       {Entry("0x100", "arm"), Entry("0x100000000", "arm")}) {
    Result = Assume(Json::array({Refused}), {});
    require(Result["isError"] == true && Session.Calls.empty(),
            "refused before the engine is asked: " + text(Result));
  }
  require(text(Result).find("32-bit address") != std::string::npos &&
              text(Assume(Json::array({Entry("0x100", "arm")}), {}))
                      .find("asserted 0x100:thumb") != std::string::npos,
          "and says why");
  // A decode the engine refuses leaves the assumptions as they were.
  Result = Assume(Json::array({Entry("0x3000", "arm")}),
                  {{{"status", "error"},
                    {"revision", "9"},
                    {"error",
                     {{"code", "invalid_request"},
                      {"message", "no instruction decodes at 0x3000"}}}}});
  require(Result["isError"] == true, "a refused decode fails");
  Result = Assume(Json::array(), {Decoded("10")});
  Answer = transport::parseJson(text(Result));
  require(Session.Calls[0].Payload["arm_function_modes"] ==
                  Json{{"0x100", "thumb"}} &&
              Answer["assumed"] == Json::object(),
          "an empty list drops every assumption, and 0x3000 was never one: " +
              text(Result));
  // Where the session can assume modes, the remedy for a missing one says
  // how.
  Session.Calls.clear();
  Session.Replies = {
      {{"status", "error"},
       {"revision", "10"},
       {"error",
        {{"code", "analysis_failed"},
         {"message", "ARM/Thumb mode cannot be established for function at "
                     "0x1874; supply --arm-function-mode=0xADDRESS:arm|"
                     "thumb"}}}}};
  Result = call(Service, "read_decompilation", {{"address", "0x1874"}});
  auto Error = transport::parseJson(text(Result))["error"];
  auto Message = Error["message"].get<std::string>();
  require(Message.find("assume_arm_modes decodes the function") !=
                  std::string::npos &&
              Error["function"] == "0x1874" && Session.Calls.size() == 1,
          "the remedy names the tool and the function: " + Error.dump());
  // Bytes at a bare address may be a literal pool: no assumption is offered.
  Session.Replies = {
      {{"status", "error"},
       {"revision", "10"},
       {"error",
        {{"code", "engine_error"},
         {"message", "unknown or conflicting instruction mode at address"}}}}};
  Result = call(Service, "read_disassembly", {{"address", "0x1940"}});
  Error = transport::parseJson(text(Result))["error"];
  Message = Error["message"].get<std::string>();
  require(Error["code"] == "instruction_mode_unknown" &&
              !Error.contains("function") &&
              Message.find("assume_arm_modes") == std::string::npos,
          "a bare address is no function to assume a mode for: " +
              Error.dump());
}

MCP_TEST(FileCacheCapsOnlyTightenAndNeverSelectTheUnlimitedSentinel) {
  using namespace neverd::binary_tools::detail;
  constexpr std::size_t MiB = 1u << 20;
  for (const auto Available :
       {std::optional<std::uint64_t>{},
        std::optional<std::uint64_t>{std::uint64_t{8} << 30}}) {
    auto Full = fileCacheFor(Available);
    require(Full.AnalysisBytes == 64 * MiB && Full.ViewBytes == 128 * MiB,
            "preserve the upstream per-cache ceilings");
  }
  auto Tight = fileCacheFor(400 * MiB);
  require(Tight.AnalysisBytes == 10 * MiB && Tight.ViewBytes == 20 * MiB,
          "share limited headroom across the retained caches");
  require(fileCacheFor(0).AnalysisBytes == neverd::sdk::kMinAnalysisCacheLimit,
          "zero must not reset the SDK to its larger default");
}

#ifdef __linux__
MCP_TEST(CgroupHeadroomIncludesMountRootAndParentPressure) {
  namespace fs = std::filesystem;
  const auto Root = fs::temp_directory_path() /
                    ("neverd-mcp-cgroup-" + std::to_string(getpid()));
  require(fs::create_directory(Root), "unique test cgroup root");
  struct Cleanup {
    fs::path Dir;
    ~Cleanup() {
      std::error_code Ignored;
      fs::remove_all(Dir, Ignored);
    }
  } Guard{Root};
  fs::create_directories(Root / "job/leaf");
  auto Read = [&](std::string Group, std::string Base) {
    std::istringstream Groups("3:cpu:/unused\n0::" + Group + "\n");
    std::istringstream Mounts("1 2 0:1 / /dev rw - tmpfs tmpfs rw\n"
                              "3 4 0:2 " +
                              Base + " " + Root.string() +
                              " ro,nosuid shared:9 - cgroup2 cgroup rw\n");
    return neverd::binary_tools::detail::cgroupHeadroom(Groups, Mounts);
  };
  std::ofstream(Root / "memory.max") << "max\n";
  std::ofstream(Root / "job/memory.max") << "8192\n";
  std::ofstream(Root / "job/memory.high") << "7168\n";
  std::ofstream(Root / "job/memory.current") << "7000\n";
  std::ofstream(Root / "job/leaf/memory.max") << "4096\n";
  std::ofstream(Root / "job/leaf/memory.current") << "1024\n";
  require(Read("/slice/job/leaf", "/slice") == 168, "tightest ancestor");
  std::ofstream(Root / "job/memory.current") << "8193\n";
  require(Read("/slice/job/leaf", "/slice") == 0, "headroom saturates");
  std::ofstream(Root / "memory.max") << "8589934592\n";
  require(Read("/", "/") == (std::uint64_t{8} << 30), "container root");
  require(!Read("/slice/../job", "/slice") && !Read("/other", "/slice"),
          "outside of visible mount");
  for (const auto *Bad : {"max", "", "-1", "48bytes", "18446744073709551616"}) {
    std::ofstream(Root / "memory.max") << Bad << '\n';
    require(!Read("/", "/"), "invalid or unlimited counter");
  }
}
#endif

MCP_TEST(OverviewUsesSampleCountWhenAPeerDiscoversBetweenReads) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  auto First = Session.Response;
  First["payload"] = {{"function_count", 1}, {"function_inventory", "initial"}};
  auto Sample = Session.Response;
  Sample["payload"]["total"] = 2;
  Sample["payload"]["function_inventory"] = "discovered";
  Session.Replies = {First, Session.Response, Sample, Session.Response};
  auto Result =
      transport::parseJson(text(call(Service, "inspect_binary_overview")));
  require(Result.at("metadata").at("function_count") == 2 &&
              Result.at("functions").at("total") == 2 &&
              Result.at("metadata").at("function_inventory") == "discovered",
          "one inventory for sample and count: " + Result.dump());
}

MCP_TEST(AnOverviewOfAFileWithoutAnImageIsItsMetadata) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {{"status", "ok"},
                      {"revision", "1"},
                      {"payload",
                       {{"path", "notes.dat"},
                        {"file_size", "24"},
                        {"sha256", "ab"},
                        {"load_error", "unknown binary format: notes.dat"}}}};
  Session.Calls.clear();
  const auto Overview =
      transport::parseJson(text(call(Service, "inspect_binary_overview")));
  require(Session.Calls.size() == 1 && Session.Calls[0].Operation == "metadata",
          "no image query follows the metadata of a file without one");
  require(Overview["metadata"]["load_error"] ==
                  "unknown binary format: notes.dat" &&
              !Overview.contains("sections") &&
              !Overview["metadata"].contains("revision"),
          "the overview is what the file is and why: " + Overview.dump());
}

MCP_TEST(ACurrentClientGetsItsProtocolRevision) {
  FakeBackend Session;
  Server Service(Session);
  auto Message = initialize();
  Message["params"]["protocolVersion"] = "2025-06-18";
  require(Service.handle(Message)["protocolVersion"] == "2025-06-18",
          "2025-06-18 is answered in kind");
}

MCP_TEST(PagesAddressesAndModuleCopiesTakeARevisionGuard) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  // A copy: a loop over a member of handle()'s temporary would read it after
  // the temporary is destroyed.
  const auto Tools = Service.handle(request("tools/list"))["tools"];
  for (const auto &Listed : Tools) {
    const auto &Properties = Listed["inputSchema"]["properties"];
    const auto Name = Listed["name"].get<std::string>();
    const bool Guarded = Properties.contains("offset") ||
                         Properties.contains("address") ||
                         Name == "optimize_llvm_ir";
    require(Properties.contains("expected_revision") == Guarded, Name);
  }
}

MCP_TEST(AddressAndRevisionRemainStrings) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  const auto Result = call(Service, "list_xrefs",
                           {{"address", "0xffffffffffffffff"},
                            {"limit", 2},
                            {"expected_revision", "18446744073709551615"}});
  require(Result["isError"] == false, "the call succeeds");
  require(Session.Calls.size() == 1 && Session.Calls[0].Operation == "xrefs" &&
              Session.Calls[0].Payload ==
                  Json{{"address", "0xffffffffffffffff"}, {"limit", 2}} &&
              Session.Calls[0].Revision == "18446744073709551615",
          "the worker gets the address and revision as given");
}

MCP_TEST(IndexedReferencesResolveOnlyTheNamedAddress) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  auto Resolved = Session.Response;
  Resolved["payload"] = {{"address", "0x401002"}};
  Session.Response["payload"]["source"] = "index";
  Session.Replies.push_back(Resolved);
  auto Result = call(Service, "list_xrefs",
                     {{"address", "loc_401002"},
                      {"source", "index"},
                      {"direction", "from"},
                      {"expected_revision", "42"}});
  require(!Result.at("isError").get<bool>() && Session.Calls.size() == 2 &&
              Session.Calls[0].Operation == "resolve" &&
              Session.Calls[0].Payload ==
                  Json{{"query", "loc_401002"}, {"address_only", true}} &&
              Session.Calls[0].Revision == "42" &&
              Session.Calls[1].Operation == "xrefs" &&
              Session.Calls[1].Payload.at("address") == "0x401002" &&
              Session.Calls[1].Revision == "42",
          "an indexed label must not request function ownership");
}

MCP_TEST(IndexedLabelsNavigateOnlyAfterCheckingTheResolvedByte) {
  FakeBackend Session;
  Session.Attached = true;
  Queries Reader(Session);
  auto Label = Session.Response;
  Label["payload"] = {{"address", "0x401002"}};
  auto Page = Session.Response;
  Page["payload"] = {
      {"items", Json::array()}, {"total", 0}, {"source", "index"}};
  Session.Replies = {Label, Page};
  Session.Response["payload"] = {{"address", "0x401002"}, {"bytes_read", 1}};
  const Json Input{{"address", "loc_401002"}, {"source", "index"}};
  Json Location;
  const auto Result = Reader.invoke("list_xrefs", Input, &Location);
  require(!Result.value("isError", false) && Session.Calls.size() == 3 &&
              Session.Calls[2].Operation == "bytes" &&
              Session.Calls[2].Payload.at("address") == "0x401002" &&
              Session.Calls[2].Revision == "42" &&
              Location.at("address") == "0x401002",
          "a named page must not authorize a jump from its label alone");
  Session.Calls.clear();
  Label["status"] = "error";
  Label["error"] = {{"code", "invalid_request"}, {"message", "unknown label"}};
  Session.Replies = {Label};
  const auto Missing = Reader.invoke("list_xrefs", Input, &Location);
  require(Missing.at("isError") && Location.is_null() &&
              Session.Calls.size() == 1 &&
              Session.Calls[0].Operation == "resolve",
          "a failed lookup must not issue an index read or a location probe");
}

MCP_TEST(RecordReadsFieldBytesAtTheLayoutRevision) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Replies.push_back(
      {{"status", "ok"},
       {"revision", "42"},
       {"payload",
        {{"defined", true},
         {"size", 4},
         {"members",
          Json::array({{{"kind", "field"}, {"offset", 0}, {"size", 2}},
                       {{"kind", "bitfield"}, {"offset", 2}, {"size", 1}},
                       {{"kind", "field"}, {"offset", 3}, {"size", 1}}})}}}});
  Session.Replies.push_back(
      {{"status", "ok"},
       {"revision", "42"},
       {"payload", {{"data", "112233"}, {"mapping_status", "partial"}}}});
  const auto Result = call(Service, "read_local_type",
                           {{"name", "Record"}, {"address", "0x1000"}});
  const auto Record = transport::parseJson(text(Result));
  require(Result["isError"] == false && Record["mapping_status"] == "partial",
          "partial mapped data is explicit");
  require(Session.Calls.size() == 2 &&
              Session.Calls[0].Operation == "local_type" &&
              Session.Calls[1].Operation == "bytes" &&
              Session.Calls[1].Revision == "42",
          "field bytes are pinned to the type layout revision");
  const auto &Members = Record["members"];
  require(Members[0]["bytes"] == "1122" &&
              Members[1]["storage_bytes"] == "33" &&
              !Members[2].contains("bytes"),
          "only fully mapped members carry bytes");
}

MCP_TEST(ValidationRejectsPathChangesAndUnboundedPages) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  const std::vector<std::pair<const char *, Json>> Cases{
      {"list_functions", {{"limit", 513}}},
      {"list_functions", {{"offset", -1}}},
      {"list_functions", {{"limit", true}}},
      {"list_functions", {{"limit", 1.5}}},
      {"project_metadata", {{"path", "/new/input"}}},
      {"read_file_bytes", {{"file_offset", "main"}}},
      {"read_file_bytes", {{"file_offset", "0x0"}, {"size", 4097}}},
      {"inspect_binary", {{"view", "invalid"}}},
      {"inspect_binary", {{"view", "sections"}, {"limit", 0}}},
      {"read_bytes", {{"address", "0x10000000000000000"}}},
      {"read_bytes", {{"address", 9007199254740993ULL}}},
      {"read_bytes", {{"address", "0X10"}}},
      {"read_bytes", {{"address", "name\nwith a line"}}},
      {"read_decompilation", {{"address", "0x1"}, {"representation", "shell"}}},
      {"read_decompilation",
       {{"address", "0x1"},
        {"source_options",
         {{"llvm_optimization", "custom"}, {"llvm_passes", {"external"}}}}}},
      {"symbolic_explore", {{"address", "f"}, {"max_steps", 0}}},
      {"symbolic_explore", {{"address", "f"}, {"max_paths", 1000000}}},
      {"concolic_execute",
       {{"address", "f"},
        {"register_seeds", {{{"offset", 0}, {"bytes", 1}, {"value", 0}}}}}},
      {"concolic_execute",
       {{"address", "f"},
        {"register_seeds",
         {{{"offset", 0}, {"bytes", 1}, {"value", "0x12"}, {"path", "a"}}}}}},
      {"emulate_process", {{"profile", "linux-elf64-v1"}, {"path", "other"}}},
      {"emulate_process",
       {{"profile", "android-aarch64-api28-v1"},
        {"android", {{"entry_symbol", "f"}, {"path", "other"}}}}},
      {"emulate_driver_init", {{"scenario", Json::object()}}},
      {"emulate_driver_init", {{"timeout_milliseconds", 0}}},
      {"solve_constraints", {{"expression", std::string("1\0+0", 4)}}},
      {"simplify_expression", {{"expression", "a"}, {"width", -1}}},
      {"optimize_llvm_ir", {{"ir", "x"}, {"exhaustive", true}}},
      {"open", {{"path", "/new/input"}}},
      {"rename", {{"name", "new"}}},
      {"read_disassembly", Json::array()}};
  for (const auto &[Tool, Arguments] : Cases)
    require(rpcError(Service, request("tools/call",
                                      {{"name", Tool},
                                       {"arguments", Arguments}})) == -32602,
            std::string(Tool) + " " + Arguments.dump());
  require(Session.Calls.empty(), "no rejected call reaches the worker");
}

MCP_TEST(DesktopLocationsComeFromTheReadNotTheQuestion) {
  FakeBackend Session;
  Queries Reader(Session);
  const Json Input{{"address", "0x11"}};
  Json Location;
  Reader.invoke("read_disassembly", Input, &Location);
  require(Location.is_null(), "an empty instruction window has no target");

  Session.Response["payload"]["items"] =
      Json::array({{{"address", "0x11"}, {"mnemonic", "ret"}}});
  Reader.invoke("read_disassembly", {{"address", "0x11"}, {"mnemonic", "mov"}},
                &Location);
  require(Location["address"] == "0x11",
          "presentation filters do not erase a decoded address");

  Session.Response["payload"] = {
      {"entry", "0x10"}, {"nodes", Json::array()}, {"edges", Json::array()}};
  Reader.invoke("read_cfg", Input, &Location);
  require(Location["address"] == "0x10" && Location["view"] == "graph",
          "a graph targets the containing function, not an interior query");
  Session.Response["payload"] = {{"address", "0x10"}, {"text", "return 1;"}};
  Reader.invoke("read_decompilation", {{"address", "0x11"}, {"exact", true}},
                &Location);
  require(Location["address"] == "0x10" && Location["view"] == "pseudocode",
          "the decompiler supplies the function entry");

  Session.Response["payload"] = {{"items", Json::array()}, {"total", 0}};
  Session.Calls.clear();
  Reader.invoke("list_xrefs", Input);
  require(Session.Calls.size() == 1,
          "no location probe for an ordinary tool call");

  const auto Page = Session.Response;
  Session.Replies.push_back(Page);
  Session.Response["payload"] = {{"address", "0x11"}, {"bytes_read", 1}};
  Reader.invoke("list_xrefs", Input, &Location);
  require(Location["address"] == "0x11" && Location["revision"] == "42" &&
              Session.Calls.back().Operation == "bytes" &&
              Session.Calls.back().Revision == "42" &&
              Session.Calls.back().Payload["size"] == 1,
          "empty references can still identify a mapped byte at that revision");

  Session.Replies.push_back(Page);
  Session.Response["revision"] = "43";
  const auto Result = Reader.invoke("list_xrefs", Input, &Location);
  require(
      Location.is_null() && !Result.value("isError", false),
      "a different revision cannot confer a location or erase a valid read");
}

MCP_TEST(DisassemblyJSONRetainsTheTextPage) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"payload",
       {{"complete", true},
        {"items", Json::array({{{"address", "0x10"}, {"mnemonic", "ret"}}})}}}};
  const auto [Header, Body] =
      code(call(Service, "read_disassembly", {{"address", "0x10"}}));
  auto Page = Json::parse(text(call(
      Service, "read_disassembly", {{"address", "0x10"}, {"format", "json"}})));
  require(Page.at("text") == Body && Body.find("ret") != std::string::npos,
          "both formats carry the instruction");
  Page.erase("text");
  require(Page == Header && !Session.Calls.back().Payload.contains("format"),
          "identical pagination and engine request");
  // A window that reached bytes of no known instruction mode says where.
  Session.Response["payload"]["complete"] = false;
  Session.Response["payload"]["next_address"] = "0x14";
  Session.Response["payload"]["stopped"] = "no instruction mode at 0x14";
  const auto [Stopped, Rows] =
      code(call(Service, "read_disassembly", {{"address", "0x10"}}));
  require(Stopped.at("stopped") == "no instruction mode at 0x14" &&
              Stopped.at("next_address") == "0x14" &&
              Rows.find("ret") != std::string::npos,
          "the rows before the stop, and why it stopped: " + Stopped.dump());
}

MCP_TEST(AWasmModuleReadsAsItsCPageByPage) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "1"},
      {"payload",
       {{"function", "add"},
        {"offset", 0},
        {"total_lines", 3},
        {"next_offset", 2},
        {"complete", false},
        {"left_out", Json::array({{{"index", 1},
                                   {"name", "wide"},
                                   {"refusal", "reads v128 values"}}})},
        {"text", "int32_t add(int32_t a0, int32_t a1) {\n    return a0 + "
                 "a1;\n"}}}};
  const auto [Header, Body] = code(
      call(Service, "read_wasm_source", {{"function", "add"}, {"limit", 2}}));
  require(Session.Calls.back().Operation == "wasm_source" &&
              Session.Calls.back().Payload.at("limit") == 2 &&
              Session.Calls.back().Payload.at("function") == "add",
          "the function and page the reader asked for");
  require(Header.at("function") == "add" && Header.at("next_offset") == 2 &&
              Header.at("complete") == false &&
              Header.at("left_out").at(0).at("name") == "wide" &&
              Body.rfind("int32_t add(", 0) == 0,
          "the C, where it continues, and what it leaves out: " +
              Header.dump());
  Session.Response = {{"status", "ok"},
                      {"revision", "1"},
                      {"payload",
                       {{"part", "data"},
                        {"total", 1},
                        {"offset", 0},
                        {"next_offset", nullptr},
                        {"complete", true},
                        {"items", Json::array({{{"index", 0},
                                                {"address", "0x400"},
                                                {"size", 3},
                                                {"file_offset", "0x45"},
                                                {"bytes", "6b6579"}}})}}}};
  const auto Listed =
      Json::parse(text(call(Service, "list_wasm_module", {{"part", "data"}})));
  require(Session.Calls.back().Operation == "wasm_module" &&
              Session.Calls.back().Payload.at("part") == "data",
          "the part the reader asked for");
  require(Listed.at("columns") == Json::array({"index", "address", "size",
                                               "file_offset", "bytes"}) &&
              Listed.at("rows").at(0) ==
                  Json::array({0, "0x400", 3, "0x45", "6b6579"}),
          "each segment's address, size, file offset and bytes: " +
              Listed.dump());
}

MCP_TEST(PythonBytecodeReadsAsItsCodeObjects) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {{"status", "ok"},
                      {"revision", "1"},
                      {"payload",
                       {{"status", "disassembly_only"},
                        {"total", 1},
                        {"offset", 0},
                        {"next_offset", nullptr},
                        {"complete", true},
                        {"items", Json::array({{{"id", "1"},
                                                {"name", "check"},
                                                {"first_line", 2},
                                                {"status", "disassembly_only"},
                                                {"instructions", 4}}})}}}};
  const auto Listed =
      Json::parse(text(call(Service, "list_python_code", Json::object())));
  require(Session.Calls.back().Operation == "python_code_list",
          "the listing the reader asked for");
  require(Listed.at("status") == "disassembly_only" &&
              Listed.at("rows").at(0) ==
                  Json::array({"1", "check", 2, "disassembly_only", 4}),
          "each code object by id, name, line and how far it reads: " +
              Listed.dump());
  Session.Response = {{"status", "ok"},
                      {"revision", "1"},
                      {"payload",
                       {{"function", "check"},
                        {"offset", 0},
                        {"total_lines", 2},
                        {"next_offset", nullptr},
                        {"complete", true},
                        {"text", "# check, code object 1\n     2     3  "
                                 "LOAD_GLOBAL 1 (KEY)\n"}}}};
  const auto [Header, Body] =
      code(call(Service, "read_python_code", {{"function", "check"}}));
  require(Session.Calls.back().Operation == "python_code" &&
              Session.Calls.back().Payload.at("function") == "check",
          "the code object the reader asked for");
  require(Header.at("function") == "check" && Header.at("complete") == true &&
              Body.find("LOAD_GLOBAL 1 (KEY)") != std::string::npos,
          "its instructions with what they load: " + Body);
}

MCP_TEST(GuiResourcesAndNavigationRequireAttachment) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  rpcError(Service,
           request("resources/read", {{"uri", "neverd://gui/selection"}}));
  FakeBackend Workbench(true);
  Server Attached(Workbench);
  ready(Attached);
  const auto Result = call(Attached, "navigate_gui", {{"address", "0x123"}});
  require(Result["isError"] == false, "navigation runs");
  require(Workbench.Calls.at(0).Operation == "navigate", "navigate runs");
  rpcError(Attached,
           request("resources/read",
                   {{"uri", "neverd://project/navigate?address=0x1"}}));
  const auto Tools = Attached.handle(request("tools/list"))["tools"];
  require(Tools.size() == projectTools().size() - 1 + workbenchTools().size(),
          "a workbench adds its own tools, and decodes no assumed modes");
  require(Tools.back()["annotations"]["readOnlyHint"] == false,
          "navigation is no read");
}

MCP_TEST(AnalysisIsExplicitAndKeepsBoundedReports) {
  FakeBackend Session(true);
  Server Service(Session);
  ready(Service);
  for (const auto *Operation : {"emulate_process", "emulate_driver_init",
                                "symbolic_explore", "optimize_llvm_ir"})
    require(
        rpcError(Service, request("resources/read",
                                  {{"uri", std::string("neverd://project/") +
                                               Operation}})) == -32002,
        "resource reads cannot implicitly run an analysis");
  require(Session.Calls.empty(), "no implicit worker call");

  Session.Replies.push_back(
      {{"status", "ok"},
       {"revision", "42"},
       {"payload", {{"address", "0x1020"}, {"function_address", "0x1000"}}}});
  Session.Response["payload"] = {{"ok", true},
                                 {"complete", false},
                                 {"exact", false},
                                 {"paths", Json::array()}};
  auto Result = call(Service, "symbolic_explore",
                     {{"address", "label"}, {"include_expressions", true}});
  const auto Report = transport::parseJson(text(Result));
  require(Session.Calls.size() == 2 &&
              Session.Calls[0].Operation == "resolve" &&
              Session.Calls[1].Operation == "symbolic_explore" &&
              Session.Calls[1].Payload ==
                  Json{{"address", "0x1000"}, {"include_expressions", true}},
          "symbolic queries resolve names to the containing function");
  require(!Result.at("isError").get<bool>() && Report["complete"] == false &&
              Report["paths"] == Json::array() && Report["revision"] == "42",
          "a partial report is evidence and retains empty arrays");

  Session.Response["payload"] = {
      {"ok", false}, {"error", "syntax"}, {"offset", 2}};
  Result = call(Service, "solve_constraints", {{"expression", "x+"}});
  require(Result["isError"] == true &&
              transport::parseJson(text(Result))["offset"] == 2,
          "typed SDK errors reach the tool caller");
}

MCP_TEST(ResourcesAreScopedAndPaginated) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Service.handle(
      request("resources/read",
              {{"uri", "neverd://project/"
                       "functions?offset=20&limit=10&expected_revision=42"}}));
  require(Session.Calls.back().Operation == "functions" &&
              Session.Calls.back().Payload ==
                  Json{{"offset", 20}, {"limit", 10}} &&
              Session.Calls.back().Revision == "42",
          "a resource page reaches the worker");
  for (const char *URI :
       {"file:///etc/passwd", "https://example.com/", "neverd://other/metadata",
        "neverd://project/functions?limit=1&limit=2",
        "neverd://user@project/metadata", "neverd://project:1/metadata",
        "neverd://project/functions?limit=x"})
    rpcError(Service, request("resources/read", {{"uri", URI}}));
}

MCP_TEST(ErrorsAndBudgetAreNotSuccessfulEmptyResults) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {{"status", "error"},
                      {"revision", "42"},
                      {"error", {{"code", "stale_revision"}}}};
  require(call(Service, "project_metadata")["isError"] == true,
          "an error is an error");
  Session.Response = {
      {"status", "ok"},
      {"revision", "42"},
      {"payload", {{"text", std::string(MaxCachedResults, 'x')}}}};
  const auto Result = call(Service, "project_metadata");
  require(Result["isError"] == true, "an oversized result is an error");
  require(transport::parseJson(text(Result))["status"] == "budget_exceeded",
          "an oversized result says so");
}

MCP_TEST(LargeResultsReturnBoundedRevisionStableResourcePages) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  std::string Large;
  for (std::size_t I = 0; I < MaxResult; ++I)
    Large += "\xE4\xB8\xAD\xE6\x96\x87\n";
  const Json Expected{{"status", "ok"},
                      {"revision", "42"},
                      {"project_id", "project-1"},
                      {"payload", {{"text", Large}}}};
  Session.Response = Expected;
  const auto Result = call(Service, "project_metadata");
  require(Result["isError"] == false, "a large result is no error");
  require(Result["content"][0]["type"] == "resource_link",
          "a large result is linked");
  const auto URI = Result["content"][0]["uri"].get<std::string>();
  Session.Response = {{"status", "ok"}, {"revision", "43"}};
  std::string Whole;
  for (std::size_t Offset = 0;;) {
    const auto Read = Service.handle(request(
        "resources/read", {{"uri", URI + "?offset=" + std::to_string(Offset) +
                                       "&limit=65536&expected_revision=42"}}));
    const auto Page =
        transport::parseJson(Read["contents"][0]["text"].get<std::string>());
    require(Page["revision"] == "42", "pages keep their revision");
    Whole += Page["text"].get<std::string>();
    if (Page["complete"] == true)
      break;
    Offset = Page["next_offset"].get<std::size_t>();
  }
  require(Whole == compactResult("metadata", Json::object(), Expected).first,
          "the pages make up the result");
  require(Session.Calls.size() == 1, "pages are read from the snapshot");
  rpcError(Service,
           request("resources/read", {{"uri", URI + "?expected_revision=43"}}));
}

MCP_TEST(ToolsReturnWhatAnAgentReads) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"type", "response"},
      {"protocol_major", 1},
      {"request_id", "9"},
      {"operation", "decompile"},
      {"analysis_state", "complete"},
      {"project_id", "project-1"},
      {"revision", "7"},
      {"status", "ok"},
      {"payload",
       {{"address", "0x401000"},
        {"representation", "c"},
        {"dialect", "c"},
        {"text", "int main(void) {\n    return 0;\n}\n"},
        {"control_flow",
         {{"status", "partial"}, {"unresolved_terminator_count", 1}}},
        {"offset", 0},
        {"total_lines", 3},
        {"next_offset", nullptr},
        {"complete", true},
        {"rows", Json::array({{{"line", 0}, {"address", "0x401000"}}})},
        {"source_variables", Json::array({{{"name", "v"}}})},
        {"source_calls", Json::array()}}}};
  auto Result = call(Service, "read_decompilation", {{"address", "0x401000"}});
  require(Result["isError"] == false && !Result.contains("structuredContent"),
          "a code result is text alone");
  auto [Header, Code] = code(Result);
  require(Header == Json{{"revision", "7"},
                         {"address", "0x401000"},
                         {"representation", "c"},
                         {"control_flow",
                          Session.Response["payload"]["control_flow"]},
                         {"offset", 0},
                         {"total_lines", 3},
                         {"complete", true}},
          "the header: " + Header.dump());
  require(Code == "int main(void) {\n    return 0;\n}\n", "the code");
  Result = call(Service, "read_decompilation",
                {{"address", "0x401000"}, {"format", "json"}});
  auto Object = Json::parse(text(Result));
  require(Object.at("text") == Code, "JSON retains the complete code");
  Object.erase("text");
  require(Object == Header && !Session.Calls.back().Payload.contains("format"),
          "the JSON page has the same metadata and format stays in MCP");
  // exact=true asks for the engine's spelling, which is the same here.
  Result = call(Service, "read_decompilation",
                {{"address", "0x401000"}, {"exact", true}});
  require(code(Result).second == Code, "the exact code");
  require(!Session.Calls.back().Payload.contains("exact"),
          "exact is the server's");
  // The complete worker response stays available as a resource.
  const auto Contents = Service.handle(
      request("resources/read",
              {{"uri", "neverd://project/decompile?address=0x401000"}}));
  require(transport::parseJson(
              Contents["contents"][0]["text"].get<std::string>())["payload"]
              .contains("rows"),
          "a resource keeps the rows");
}

MCP_TEST(FastCodePageRetainsItsRouteAndRequestsOnlyOneFunction) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {{"status", "ok"},
                      {"payload",
                       {{"representation", "fast"},
                        {"dialect", "c"},
                        {"complete", false},
                        {"text", "uint64_t f();\n"}}}};
  const auto [Header, Body] =
      code(call(Service, "read_decompilation",
                {{"address", "0x10"}, {"representation", "fast"}}));
  require(Header.at("representation") == "fast" && Body == "uint64_t f();\n",
          "the page identifies the fast route and keeps its spelling");
  require(Session.Calls.size() == 1 &&
              Session.Calls.front().Payload.at("function_only") == true,
          "one page reads the selected body");
}

MCP_TEST(AssemblyPagesKeepTheirRouteAndUnabridgedSpelling) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  const std::string Text = "uint64_t f(void) {\n    __asm {\n";
  for (const char *View : {"asm", "asm-att", "asm-c", "asm-c-att"}) {
    Session.Calls.clear();
    Session.Response = {{"status", "ok"},
                        {"revision", "3"},
                        {"payload",
                         {{"address", "0x10"},
                          {"representation", View},
                          {"dialect", "c"},
                          {"mapping_status", "instruction_anchors"},
                          {"partial", true},
                          {"offset", 0},
                          {"next_offset", 2},
                          {"complete", false},
                          {"text", Text}}}};
    const auto [Header, Body] =
        code(call(Service, "read_decompilation",
                  {{"address", "0x10"}, {"representation", View}}));
    require(Header.at("representation") == View &&
                Header.at("dialect") == "c" && Header.at("partial") == true &&
                Header.at("next_offset") == 2 &&
                Header.at("mapping_status") == "instruction_anchors",
            "a partial assembly page keeps its route, language and cursor");
    require(Body == Text && !Header.contains("legend"),
            "a C wrapper does not turn assembly into abbreviated C");
    require(Session.Calls.size() == 1 &&
                Session.Calls.front().Payload.at("representation") == View &&
                !Session.Calls.front().Payload.contains("function_only"),
            "assembly reads neither a whole C listing nor the fast route");
  }
}

MCP_TEST(TablesAreColumnsAndRows) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "3"},
      {"payload",
       {{"items", Json::array({{{"addr", "0x1000"},
                                {"address", "0x1000"},
                                {"name", "main"},
                                {"display_name", "main"},
                                {"engine_name", "sub_1000"},
                                {"size", 42},
                                {"library", false},
                                {"thunk", true},
                                {"exported", true},
                                {"library_annotations", Json::array()}}})},
        {"total", 1},
        {"offset", 0},
        {"next_offset", nullptr},
        {"complete", true}}}};
  auto Result = call(Service, "list_functions", {{"limit", 1}});
  require(text(Result) ==
              R"({"revision":"3","total":1,"offset":0,"next_offset":null,)"
              R"("complete":true,"columns":["address","name","size","flags"],)"
              R"("rows":[["0x1000","main",42,"thunk,exported"]]})",
          "a function page: " + text(Result));
  call(Service, "list_strings", {{"filter", "http"}});
  require(Session.Calls.back().Payload ==
              Json{{"filter", "http"}, {"text_limit", DefaultStringTextLimit}},
          "strings are cut by default");
  call(Service, "find_string_references", {{"filter", "passw"}});
  require(Session.Calls.back().Operation == "string_references" &&
              Session.Calls.back().Payload == Json{{"filter", "passw"}},
          "string references take the filter");
  Session.Response = {{"status", "ok"},
                      {"revision", "3"},
                      {"payload",
                       {{"total", 3},
                        {"offset", 0},
                        {"next_offset", nullptr},
                        {"complete", true},
                        {"items", Json::array({{{"address", "0x10"},
                                                {"module", "ws2_32.dll"},
                                                {"name", "connect"}},
                                               {{"address", "0x18"},
                                                {"module", "kernel32.dll"},
                                                {"name", "CreateFileW"}},
                                               {{"address", "0x20"},
                                                {"module", "ws2_32.dll"},
                                                {"name", "send"}}})}}}};
  Result = call(Service, "list_imports");
  require(text(Result) ==
              R"({"revision":"3","total":3,"offset":0,"next_offset":null,)"
              R"("complete":true,"modules":{"ws2_32.dll":["connect","send"],)"
              R"("kernel32.dll":["CreateFileW"]}})",
          "imports group by module: " + text(Result));
}

MCP_TEST(StringReferencesCutLongTextsOnACharacter) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  std::string Long(199, 'a');
  Long += "\xE4\xB8\xAD";
  Session.Response = {{"status", "ok"},
                      {"revision", "1"},
                      {"payload",
                       {{"items", Json::array({{{"address", "0x10"},
                                                {"function", "main"},
                                                {"function_address", "0x4"},
                                                {"kind", "read"},
                                                {"text", Long},
                                                {"via", nullptr}}})}}}};
  const auto Page =
      transport::parseJson(text(call(Service, "find_string_references")));
  const auto &Rows = Page["rows"];
  require(Page["columns"].back() == "function_address" &&
              Rows[0].back() == "0x4",
          "a reference retains the owning function's entry: " + Page.dump());
  require(Rows[0][3] == std::string(199, 'a') + "\xE2\x80\xA6",
          "a character the limit splits is left out: " + Rows.dump());
}

MCP_TEST(NamesResolveToAddressesFirst) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Replies = {
      {{"status", "ok"},
       {"revision", "5"},
       {"payload", {{"address", "0x2a90"}, {"function_address", "0x2a90"}}}},
      {{"status", "ok"},
       {"revision", "5"},
       {"payload", {{"text", "int main(void);\n"}}}}};
  const auto Result =
      call(Service, "read_decompilation", {{"address", "main"}});
  require(Result["isError"] == false, "the call succeeds");
  require(Session.Calls.size() == 2 &&
              Session.Calls[0].Operation == "resolve" &&
              Session.Calls[0].Payload == Json{{"query", "main"}} &&
              Session.Calls[1].Operation == "decompile" &&
              Session.Calls[1].Payload == Json{{"address", "0x2a90"}},
          "a name resolves first");
  // A name the worker does not know is reported, and nothing else runs.
  Session.Calls.clear();
  Session.Replies = {{{"status", "error"},
                      {"revision", "5"},
                      {"error", {{"code", "not_found"}, {"message", "No x"}}}}};
  require(call(Service, "read_cfg", {{"address", "x"}})["isError"] == true &&
              Session.Calls.size() == 1,
          "an unknown name is an error");
}

MCP_TEST(RegisterTracesNameTheInstructionAndKind) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "5"},
      {"payload",
       {{"register", "rdi"},
        {"instruction", "0x1010"},
        {"kind", "definitions"},
        {"unknown", false},
        {"value", nullptr},
        {"items", Json::array({{{"address", "0x1004"},
                                {"kind", "write"},
                                {"name", ""},
                                {"context", "mov rdi, rax"}}})}}}};
  const auto Result = call(Service, "trace_register",
                           {{"address", "0x1000"},
                            {"instruction", "0x1010"},
                            {"register", "rdi"},
                            {"kind", "definitions"}});
  require(Result["isError"] == false, "the trace succeeds");
  require(Session.Calls.back().Operation == "register_flow" &&
              Session.Calls.back().Payload == Json{{"address", "0x1000"},
                                                   {"instruction", "0x1010"},
                                                   {"register", "rdi"},
                                                   {"kind", "definitions"}},
          "the worker gets the function, instruction, register and kind");
  require(text(Result).find("mov rdi, rax") != std::string::npos,
          "the definition's instruction is shown: " + text(Result));
  require(rpcError(Service,
                   request("tools/call", {{"name", "trace_register"},
                                          {"arguments",
                                           {{"address", "0x1000"},
                                            {"instruction", "0x1010"},
                                            {"kind", "reaching"}}}})) == -32602,
          "an unknown kind is refused");
}

MCP_TEST(ClassesReadOneRowAClass) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "4"},
      {"payload",
       {{"total", 1},
        {"offset", 0},
        {"complete", true},
        {"items",
         Json::array(
             {{{"address", "0x2000"},
               {"name", "Tile"},
               {"abi", "itanium"},
               {"typeinfo", "0x2000"},
               {"bases",
                Json::array(
                    {{{"name", "Square"}, {"offset", 0}, {"virtual", false}},
                     {{"name", "Named"}, {"offset", 16}, {"virtual", true}}})},
               {"vtables",
                Json::array(
                    {{{"address", "0x3010"},
                      {"offset", 0},
                      {"slots",
                       Json::array(
                           {{{"function", "0x1000"},
                             {"name", "Tile::area() const"}},
                            {{"function", "0x1010"}},
                            {{"symbol", "__cxa_pure_virtual"}}})}}})}}})}}}};
  const auto Page = transport::parseJson(
      text(call(Service, "list_classes", {{"filter", "Tile"}})));
  require(Session.Calls.back().Operation == "classes" &&
              Session.Calls.back().Payload == Json{{"filter", "Tile"}},
          "the worker gets the filter");
  require(Page["columns"] ==
              Json::array({"name", "abi", "typeinfo", "bases", "vtables"}),
          "columns: " + Page.dump());
  const auto &Row = Page["rows"][0];
  require(Row[0] == "Tile" &&
              Row[3] == Json::array({"Square", "virtual Named"}),
          "a class and its bases: " + Page.dump());
  require(Row[4] == Json::array(
                        {{{"address", "0x3010"},
                          {"offset", 0},
                          {"slots", Json::array({"Tile::area() const", "0x1010",
                                                 "__cxa_pure_virtual"})}}}),
          "each slot by name, else address, else symbol: " + Page.dump());
}

MCP_TEST(CallArgumentsReadOneRowAReference) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "3"},
      {"payload",
       {{"callee", "0x10"},
        {"callers", 2},
        {"complete", true},
        {"calls", Json::array({{{"caller", "0x40"},
                                {"caller_name", "first"},
                                {"site", "0x48"},
                                {"line", "v0 = pick(arg0, 3);"},
                                {"call", "pick(arg0, 3)"},
                                {"arguments", Json::array({"arg0", "3"})}},
                               {{"caller", "0x60"},
                                {"site", "0x66"},
                                {"line", "keep = pick;"}}})}}}};
  const auto Page = transport::parseJson(
      text(call(Service, "list_call_arguments",
                {{"address", "0x10"}, {"max_callers", 4}})));
  require(Session.Calls.back().Operation == "call_arguments" &&
              Session.Calls.back().Payload ==
                  Json{{"address", "0x10"}, {"max_callers", 4}},
          "the worker gets the callee and the count");
  require(Page["columns"] ==
              Json::array({"caller", "site", "call", "arguments"}),
          "columns: " + Page.dump());
  require(Page["rows"][0] == Json::array({"first", "0x48", "pick(arg0, 3)",
                                          Json::array({"arg0", "3"})}),
          "a call reads its arguments: " + Page.dump());
  require(Page["rows"][1] ==
              Json::array({"0x60", "0x66", "keep = pick;", nullptr}),
          "a reference that is no call keeps its line: " + Page.dump());
  require(Page["callers"] == 2 && Page["complete"] == true,
          "the count of callers: " + Page.dump());
  require(rpcError(Service,
                   request("tools/call", {{"name", "list_call_arguments"},
                                          {"arguments",
                                           {{"address", "0x10"},
                                            {"max_callers", 0}}}})) == -32602,
          "a count of no callers is refused");
}

MCP_TEST(GraphToolsTakeNamesAndWaypoints) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "1"},
      {"payload",
       {{"segments",
         Json::array({{{"from", "0x10"},
                       {"to", "0x30"},
                       {"shortest", 2},
                       {"node_count", 3},
                       {"complete", true},
                       {"paths", Json::array({Json::array(
                                     {"0x10", "0x20", "0x30"})})}}})},
        {"unconnected", 0},
        {"max_depth", 16},
        {"nodes",
         Json::array(
             {{{"address", "0x10"}, {"name", "main"}, {"kind", "function"}},
              {{"address", "0x20"}, {"name", "sub_20"}, {"kind", "function"}},
              {{"address", "0x30"},
               {"name", "connect"},
               {"kind", "import"}}})}}}};
  const auto Result = call(Service, "find_call_paths",
                           {{"from", "main"},
                            {"via", Json::array({"sub_20"})},
                            {"to", "connect"},
                            {"shortest_only", true}});
  require(
      Session.Calls.back().Operation == "call_paths" &&
          Session.Calls.back().Payload ==
              Json{{"waypoints", Json::array({"main", "sub_20", "connect"})},
                   {"shortest_only", true}},
      "waypoints run from, via, to");
  require(code(Result).second ==
              "main@0x10 -> connect@import: shortest 2, 3 nodes on paths\n"
              "  main@0x10 -> sub_20 -> connect@import",
          "paths read as lines: " + code(Result).second);
  call(Service, "list_call_tree", {{"function", "connect"}, {"callers", true}});
  require(Session.Calls.back().Operation == "call_tree" &&
              Session.Calls.back().Payload ==
                  Json{{"root", "connect"}, {"direction", "callers"}},
          "a tree of callers");
  call(Service, "list_call_tree", {{"address", "0x10"}});
  require(Session.Calls.back().Payload ==
              Json{{"root", "0x10"}, {"direction", "callees"}},
          "address selects the same tree root");
  for (const auto &Args :
       {Json::object(), Json{{"address", "0x10"}, {"function", "other"}}})
    require(rpcError(Service, request("tools/call", {{"name", "list_call_tree"},
                                                     {"arguments", Args}})) ==
                -32602,
            "the call tree takes exactly one root");
  for (const auto &Arguments :
       {Json{{"from", "main"}, {"to", ""}},
        Json{{"from", "main"}, {"to", "x"}, {"via", "y"}},
        Json{{"from", "main"}, {"to", "x"}, {"shortest_only", 1}}})
    require(rpcError(Service, request("tools/call",
                                      {{"name", "find_call_paths"},
                                       {"arguments", Arguments}})) == -32602,
            Arguments.dump());
}

MCP_TEST(CallTreesIndentEachLevel) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "1"},
      {"payload",
       {{"direction", "callees"},
        {"depth_limited", false},
        {"complete", true},
        {"nodes", Json::array({{{"address", "0x10"},
                                {"name", "main"},
                                {"kind", "function"},
                                {"depth", 0}},
                               {{"address", "0x20"},
                                {"name", "sub_20"},
                                {"kind", "function"},
                                {"depth", 1}},
                               {{"address", "0x30"},
                                {"name", "connect"},
                                {"kind", "import"},
                                {"depth", 2}}})},
        {"edges", Json::array({Json::array({"0x10", "0x20"}),
                               Json::array({"0x20", "0x30"}),
                               Json::array({"0x10", "0x30"})})}}}};
  const auto [Header, Tree] =
      code(call(Service, "list_call_tree", {{"function", "main"}}));
  require(Tree == "main@0x10\n  sub_20\n    connect@import",
          "the tree: " + Tree);
  require(Header == Json{{"revision", "1"},
                         {"direction", "callees"},
                         {"depth_limited", false},
                         {"complete", true}},
          "the header: " + Header.dump());
}

MCP_TEST(GeneratedPageProjectionKeepsNestedKeysAndBounds) {
  Json Page{{"rows", Json::array({1, 2})},
            {"options", {{"rows", 3}}},
            {"text", "rows: \"quoted\"\n"}};
  for (const auto &Number : {Json(42), Json(1.25), Json(-0.0)}) {
    Page["value"] = Number;
    const auto Text = Page.dump();
    auto Expected = Page;
    Expected.erase("rows");
    const auto Projected =
        transport::projectGeneratedObject(Text, Text.size(), {"rows"});
    require(Projected.dump() == Expected.dump(), "page projection lost data");
    try {
      (void)transport::projectGeneratedObject(Text, Text.size() - 1, {"rows"});
      require(false, "projection bypassed the original frame size limit");
    } catch (const transport::Error &Failure) {
      require(Failure.code == "invalid_frame", Failure.what());
    }
  }
}

MCP_TEST(CompleteFilePageAlreadyContainsTheDefinition) {
  FakeBackend Engine;
  Server Service(Engine);
  ready(Service);
  const std::string Prelude = "// π\r\n\r\n";
  const std::string Body = "int f(void) {\n    return 0;\n}";
  Engine.Response = {
      {"status", "ok"},
      {"revision", "7"},
      {"payload",
       {{"address", "0x10"},
        {"representation", "c"},
        {"text", Prelude + Body},
        {"offset", 0},
        {"total_lines", 5},
        {"next_offset", nullptr},
        {"complete", true},
        {"prelude", {{"lines", 2}, {"end_byte", Prelude.size()}}}}}};
  const Json Args{
      {"address", "0x10"}, {"expected_revision", "7"}, {"exact", true}};
  const auto [Header, Text] = code(call(Service, "read_decompilation", Args));
  require(Engine.Calls.size() == 1 && Engine.Calls.front().Revision == "7",
          "a complete first page needs only one backend read");
  require(Text == Body && Header == Json{{"revision", "7"},
                                         {"address", "0x10"},
                                         {"representation", "c"},
                                         {"prelude_lines", 2},
                                         {"offset", 2},
                                         {"total_lines", 5},
                                         {"complete", true}},
          "the definition retains its bytes and absolute line numbers");
  auto Options = Args;
  Options["prelude"] = true;
  require(code(call(Service, "read_decompilation", Options)).second ==
              Prelude + Body,
          "the full page is still available");
  Options.erase("prelude");
  Options["exact"] = false;
  Options["format"] = "json";
  auto Page = Json::parse(text(call(Service, "read_decompilation", Options)));
  require(
      Page.at("text") == Body && Page.at("offset") == 2 &&
          Engine.Calls.size() == 3,
      "the reading view needs neither a definition nor a whole-file reread");
}

MCP_TEST(SourcePagesStartAtTheDefinition) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  const Json First{{"status", "ok"},
                   {"revision", "2"},
                   {"payload",
                    {{"address", "0x10"},
                     {"dialect", "c"},
                     {"text", "#include <stdint.h>\n\nint f(void) {\n"},
                     {"offset", 0},
                     {"total_lines", 5},
                     {"next_offset", 3},
                     {"complete", false},
                     {"prelude", {{"lines", 2}, {"end_byte", 21}}}}}};
  Session.Replies = {First,
                     {{"status", "ok"},
                      {"revision", "2"},
                      {"payload",
                       {{"address", "0x10"},
                        {"dialect", "c"},
                        {"text", "int f(void) {\n    return 0;\n}\n"},
                        {"offset", 2},
                        {"total_lines", 5},
                        {"next_offset", nullptr},
                        {"complete", true}}}}};
  auto [Header, Code] =
      code(call(Service, "read_decompilation", {{"address", "0x10"}}));
  // The first page did not hold the whole function, which is read after
  // the definition, from its first line, to number its temporaries.
  require(Session.Calls.size() == 3 &&
              Session.Calls[1].Payload ==
                  Json{{"address", "0x10"}, {"offset", 2}} &&
              Session.Calls[1].Revision == "2",
          "the definition is read at its revision");
  require(Session.Calls[2].Payload == Json{{"address", "0x10"},
                                           {"offset", 0},
                                           {"limit", MaxDecompilationLines}} &&
              Session.Calls[2].Revision == "2",
          "the whole function is read at the page's revision");
  require(Header["prelude_lines"] == 2, "the header counts the prelude");
  require(Code == "int f(void) {\n    return 0;\n}\n", "the definition");
  // With prelude=true, the page is the one the worker gives.
  Session.Calls.clear();
  Session.Replies = {First};
  const auto Whole = code(call(Service, "read_decompilation",
                               {{"address", "0x10"}, {"prelude", true}}))
                         .second;
  require(Session.Calls.size() == 2 && Whole.rfind("#include", 0) == 0,
          "the prelude on request");
}

MCP_TEST(LlvmCReadsInTheShortSpellingToo) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Replies = {
      {{"status", "ok"},
       {"revision", "4"},
       {"payload",
        {{"address", "0x10"},
         {"representation", "llvmc"},
         {"text", "uint64_t f(uint32_t a) {\n    return a;\n}\n"},
         {"offset", 0},
         {"total_lines", 3},
         {"next_offset", nullptr},
         {"complete", true}}}}};
  const auto [Header, Code] =
      code(call(Service, "read_decompilation",
                {{"address", "0x10"}, {"representation", "llvmc"}}));
  require(Code == "u64 f(u32 a) {\n    return a;\n}\n", "LLVM-C: " + Code);
  require(Header["legend"].get<std::string>().find("iN/uN") !=
              std::string::npos,
          "the legend lists the types");
}

MCP_TEST(StatementHintPreservesTheOriginalCursor) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  const auto Page = [](const std::string &Text, int Offset, Json Next) {
    return Json{{"status", "ok"},
                {"project_id", "one"},
                {"revision", "3"},
                {"payload",
                 {{"address", "0x10"},
                  {"dialect", "c"},
                  {"text", Text},
                  {"offset", Offset},
                  {"total_lines", 10},
                  {"next_offset", Next},
                  {"complete", Next.is_null()}}}};
  };
  const std::string Head = "/* neverd.entry: 0x10 */\nint f(void) {\n"
                           "    _Alignas(16) struct frame_f {\n";
  const std::string Middle = "        uint32_t var_m8;\n    } stack_storage;\n"
                             "    int32_t t1_0;\n    int32_t t2_1;\n";
  const std::string Tail = "    int32_t first = 7;\n    return first;\n}\n";
  Session.Replies = {Page(Head, 0, 3), Page(Head + Middle + Tail, 0, nullptr)};
  const auto First =
      code(call(Service, "read_decompilation", {{"address", "0x10"}}));
  require(
      First.first.at("body_offset") == 7 &&
          First.first.at("next_offset") == 3 && !First.first.at("complete") &&
          First.second == Head,
      "a shortcut to the initializer keeps the frame and declaration cursor");
  Session.Calls.clear();
  Session.Replies = {
      Page("        uint32_t var_m8;\n    } stack_storage;\n", 3, 5)};
  const auto Again = code(call(Service, "read_decompilation",
                               {{"address", "0x10"}, {"offset", 3}}));
  require(Again.first.at("body_offset") == 7 && Session.Calls.size() == 1,
          "a later declaration page reuses the same offset");
  Session.Replies = {Page(Tail, 7, nullptr)};
  const auto Last = code(call(Service, "read_decompilation",
                              {{"address", "0x10"}, {"offset", 7}}));
  require(!Last.first.contains("body_offset") &&
              Last.second.find(" = 7;") != std::string::npos,
          "initializers remain visible, with no backward hint");
}

MCP_TEST(TemporariesReadAlikeOnEveryPage) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  const auto Page = [](const char *Text, int Offset, Json Next) {
    return Json{{"status", "ok"},
                {"project_id", "one"},
                {"revision", "3"},
                {"payload",
                 {{"address", "0x10"},
                  {"dialect", "c"},
                  {"text", Text},
                  {"offset", Offset},
                  {"total_lines", 4},
                  {"next_offset", Next},
                  {"complete", Next.is_null()}}}};
  };
  const char *Head = "int32_t f(void) {\n    int32_t t7_2;\n";
  const char *Tail = "    t7_2 = 1;\n    return t7_2;\n}\n";
  // The second page, then the whole function from its first line.
  Session.Replies = {Page(Tail, 2, nullptr), Page(Head, 0, 2),
                     Page(Tail, 2, nullptr)};
  const auto [Header, Code] = code(call(Service, "read_decompilation",
                                        {{"address", "0x10"}, {"offset", 2}}));
  require(Code == "    t1 = 1;\n    return t1;\n}\n",
          "the page numbers the temporary as the function does: " + Code);
  require(Header["legend"].get<std::string>().find("tN") != std::string::npos,
          "the legend says so");
  require(Session.Calls.size() == 3 && Session.Calls[1].Revision == "3" &&
              Session.Calls[2].Payload["offset"] == 2,
          "the function is read page by page at the page's revision");
  Session.Calls.clear();
  Session.Replies = {Page(Tail, 2, nullptr)};
  const auto Same =
      code(call(Service, "read_decompilation",
                {{"address", "0x10"}, {"offset", 2}, {"limit", 2}}));
  require(Same.second == Code && Session.Calls.size() == 1,
          "a later page at the same revision only needs its own text");
  for (const char *Project : {"one", "two"}) {
    Session.Calls.clear();
    auto Last = Page(Tail, 2, nullptr);
    auto First = Page("int f() { int t1; int t7_2;\n", 0, 2);
    First["revision"] = Last["revision"] = "4";
    First["project_id"] = Last["project_id"] = Project;
    Session.Replies = {Last, First, Last};
    const auto Fresh = code(call(Service, "read_decompilation",
                                 {{"address", "0x10"}, {"offset", 2}}));
    require(Fresh.second.find("t2 = 1") != std::string::npos &&
                Session.Calls.size() == 3,
            "another revision or project owns a different numbering");
  }
}

MCP_TEST(SnapshotCacheEvictionIsExplicit) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {{"status", "ok"},
                      {"revision", "42"},
                      {"payload", {{"text", std::string(MaxResult, 'x')}}}};
  std::string First;
  for (int I = 0; I < 5; ++I) {
    const auto Result = call(Service, "project_metadata");
    if (First.empty())
      First = Result["structuredContent"]["resource_uri"].get<std::string>();
  }
  require(Service.snapshotCount() == MaxSnapshots, "four snapshots are kept");
  require(Service.snapshotBytes() <= MaxCachedResults, "within the budget");
  require(rpcError(Service, request("resources/read", {{"uri", First}})) ==
              -32002,
          "the oldest is gone");
}

MCP_TEST(StandardStdioNotWorkerFraming) {
  FakeBackend Session;
  Server Service(Session);
  const auto Lines =
      served(Service, Session,
             line(initialize()) +
                 line(request("notifications/initialized", nullptr, nullptr)));
  require(Lines.size() == 1, "a notification has no response");
  require(Lines[0]["id"] == 1 && Lines[0]["result"]["protocolVersion"] ==
                                     std::string(ProtocolVersion),
          "initialize is answered");
}

MCP_TEST(OnlyRequestsInitializeAndOnlyNotificationsSignalReadiness) {
  FakeBackend Session;
  Server Service(Session);
  auto NoID = initialize();
  NoID.erase("id");
  const auto Lines = served(
      Service, Session,
      line(Json{{"jsonrpc", "2.0"}, {"id", 99}, {"result", Json::object()}}) +
          line(NoID) + line(initialize()) +
          line(request("notifications/initialized", nullptr, 2)) +
          line(request("tools/list", nullptr, 3)) +
          line(request("notifications/initialized", nullptr, nullptr)) +
          line(request("tools/list", nullptr, 4)) +
          line(request("notifications/cancelled", {{"requestId", 99}}, 5)));
  require(Lines.size() == 5 && Lines[0].contains("result"),
          "id-less initialize neither starts a session nor elicits a reply");
  require(Lines[1]["error"]["code"] == -32601 &&
              Lines[2]["error"]["code"] == -32002,
          "a request cannot act as the initialized notification");
  require(Lines[3]["result"]["tools"].is_array(),
          "the actual notification makes tools available");
  require(Lines[4]["error"]["code"] == -32601, "only notifications cancel");
}

MCP_TEST(MalformedJsonAndBatchReportProtocolErrors) {
  FakeBackend Session;
  Server Service(Session);
  const auto Lines = served(Service, Session,
                            "{bad}\n[]\n{}\n{\"jsonrpc\":\"2.0\",\"id\":true,"
                            "\"method\":\"ping\"}\n{\"a\":1,\"a\":2}\n");
  // The reader refuses what it cannot parse or route at once, while the
  // executor answers the rest, so the two kinds interleave.
  std::vector<int> Codes;
  for (const auto &Each : Lines)
    Codes.push_back(Each["error"]["code"].get<int>());
  std::sort(Codes.begin(), Codes.end());
  require(Codes == std::vector<int>{-32700, -32700, -32600, -32600, -32600},
          "each line is a protocol error");
}

MCP_TEST(AnOverlongMessageEndsTheInput) {
  FakeBackend Session;
  Server Service(Session);
  const auto Lines = served(Service, Session,
                            line(request("ping")) + std::string(MaxLine, ' ') +
                                "\n" + line(request("ping", nullptr, 2)));
  // The reader refuses the long line while the executor answers the ping.
  require(Lines.size() == 2, "the ping and the refusal, nothing after them");
  const bool PingFirst = Lines[0]["id"] == 1;
  require(Lines[PingFirst ? 0 : 1]["id"] == 1 &&
              Lines[PingFirst ? 1 : 0]["error"]["code"] == -32600,
          "the ping before it is answered, and the line refused");
}

MCP_TEST(IdleAnalysisRunsWhileNoRequestWaits) {
  FakeBackend Session;
  Session.IdleWork = 3;
  Server Service(Session);
  // The input stays open until the backend has finished its idle work.
  std::string Output;
  const auto Status = serve(
      Service, Session,
      [&, Calls = 0](char *Into, std::size_t Size) mutable -> std::size_t {
        if (Calls++ == 0) {
          const auto First = line(request("ping"));
          std::copy_n(First.data(), std::min(Size, First.size()), Into);
          return First.size();
        }
        // Wait out the idle steps, then end the input.
        for (int Wait = 0; Wait < 200 && Session.hasIdleWork(); ++Wait)
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return 0;
      },
      [&](std::string_view Text) {
        Output += Text;
        return true;
      });
  require(Status == 0 && Session.IdleSteps == 3, "every idle step ran");
  require(transport::parseJson(Output.substr(0, Output.find('\n')))["id"] == 1,
          "the ping is answered");
}

MCP_TEST(PurgeOncePerIdleSpellAndResume) {
  FakeBackend Session;
  Server Service(Session);
  static std::atomic<unsigned> Purges;
  Purges = 0;
  std::string Output;
  const auto Status = serve(
      Service, Session,
      [Calls = 0](char *Into, std::size_t Size) mutable -> std::size_t {
        if (Calls++ != 0)
          return 0;
        for (int I = 0; I < 500 && !Purges.load(); ++I)
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::this_thread::sleep_for(std::chrono::milliseconds(
            neverd::limits::mcp::kStdioIdlePurgeMilliseconds + 50));
        const auto Ping = line(request("ping"));
        std::copy_n(Ping.data(), std::min(Size, Ping.size()), Into);
        return Ping.size();
      },
      [&](std::string_view Text) {
        Output += Text;
        return true;
      },
      [] { ++Purges; });
  require(Status == 0 && Purges == 1, "idle purge does not repeat on a timer");
  require(transport::parseJson(Output.substr(0, Output.find('\n')))["id"] == 1,
          "accept requests after purging");
}

MCP_TEST(AnAnsweredIdMayBeSentAgain) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  // The second ping, with the first one's id, is read while the first answer
  // is being written: the answer is out, so the id is free.
  std::mutex Lock;
  std::condition_variable Changed;
  bool Answered = false, SecondRead = false;
  std::string Output;
  const auto Status = serve(
      Service, Session,
      [&, Calls = 0](char *Into, std::size_t Size) mutable -> std::size_t {
        std::unique_lock Guard(Lock);
        const auto Call = Calls++;
        if (Call == 2) {
          SecondRead = true;
          Changed.notify_all();
          return 0;
        }
        if (Call == 1)
          Changed.wait(Guard, [&] { return Answered; });
        const auto Ping = line(request("ping", nullptr, 7));
        std::copy_n(Ping.data(), std::min(Size, Ping.size()), Into);
        return Ping.size();
      },
      [&](std::string_view Text) {
        std::unique_lock Guard(Lock);
        Output += Text;
        if (!Answered) {
          Answered = true;
          Changed.notify_all();
          // Return once the reader has taken the second ping.
          Changed.wait_for(Guard, std::chrono::seconds(5),
                           [&] { return SecondRead; });
        }
        return true;
      });
  require(Status == 0, "serve ends with its input");
  const auto Second = transport::parseJson(Output.substr(
      Output.find('\n') + 1,
      Output.find('\n', Output.find('\n') + 1) - Output.find('\n') - 1));
  require(Second["id"] == 7 && Second.contains("result"),
          "the id is answered again: " + Output);
}

MCP_TEST(ACancelledRequestIsNotAnswered) {
  // The first call holds the executor until the cancellation is read.
  struct Blocking final : Backend {
    std::mutex Lock;
    std::condition_variable Changed;
    bool Released = false;
    unsigned Queries = 0;
    Json query(const std::string &, const Json &,
               const std::optional<std::string> &) override {
      std::unique_lock Guard(Lock);
      ++Queries;
      Changed.wait(Guard, [&] { return Released; });
      return {{"status", "ok"}, {"revision", "1"}, {"payload", Json::object()}};
    }
    bool attached() const override { return false; }
  } Session;
  Server Service(Session);
  const auto Call = [](int ID) {
    return line(request(
        "tools/call",
        {{"name", "project_metadata"}, {"arguments", Json::object()}}, ID));
  };
  std::deque<std::string> Input{
      line(initialize()) +
          line(request("notifications/initialized", nullptr, nullptr)) +
          Call(2) + Call(3) + Call(3),
      line(request("notifications/cancelled", {{"requestId", 3}}, nullptr))};
  std::string Output;
  const auto Status = serve(
      Service, Session,
      [&](char *Into, std::size_t Size) -> std::size_t {
        if (Input.size() == 1) {
          // Hold the cancellation until the first call is running.
          for (int Wait = 0; Wait < 500; ++Wait) {
            {
              std::lock_guard Guard(Session.Lock);
              if (Session.Queries)
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
          }
        }
        if (Input.empty()) {
          {
            std::lock_guard Guard(Session.Lock);
            Session.Released = true;
          }
          Session.Changed.notify_all();
          return 0;
        }
        auto Next = std::move(Input.front());
        Input.pop_front();
        require(Next.size() <= Size, "the test chunk fits");
        std::copy(Next.begin(), Next.end(), Into);
        return Next.size();
      },
      [&](std::string_view Text) {
        Output += Text;
        return true;
      });
  require(Status == 0, "serve ends with its input");
  std::vector<Json> Lines;
  for (std::size_t Start = 0; Start < Output.size();) {
    const auto End = Output.find('\n', Start);
    Lines.push_back(transport::parseJson(Output.substr(Start, End - Start)));
    Start = End + 1;
  }
  // initialize, the duplicate id 3 and the call 2; the cancelled 3 has no
  // response.  The reader refuses the duplicate while initialize runs.
  const auto Answer = [&](int ID) {
    for (const auto &Each : Lines)
      if (Each["id"] == ID)
        return Each;
    throw std::runtime_error("no response to " + std::to_string(ID));
  };
  require(Lines.size() == 3, "three responses: " + Output);
  require(Answer(3)["error"]["code"] == -32000,
          "a duplicate id waiting is refused");
  require(Answer(2)["result"]["isError"] == false,
          "the running call is answered");
  require(Session.Queries == 1, "the cancelled call never ran");
}

MCP_TEST(ImmediateSearchKeepsTheLastHitWhileMoreCodeIsBeingScanned) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Replies.push_back(
      {{"status", "ok"},
       {"revision", "2"},
       {"payload",
        {{"complete", false},
         {"next_address", "0x1000"},
         {"items", Json::array({{{"address", "0x1000"}}})}}}});
  Session.Response = {{"status", "ok"},
                      {"revision", "2"},
                      {"payload",
                       {{"complete", false},
                        {"building", true},
                        {"next_address", nullptr},
                        {"decoded_bytes", 256},
                        {"progress_address", "0x1100"},
                        {"items", Json::array()}}}};
  const auto Result =
      call(Service, "search",
           {{"kind", "immediate"}, {"pattern", "42"}, {"limit", 2}});
  const auto Page = Json::parse(text(Result));
  require(Page.at("building") == true && Page.at("complete") == false &&
              Page.at("next_address") == "0x1000" &&
              Page.at("progress_address") == "0x1100" &&
              Page.at("decoded_bytes") == 256 && Page.at("rows").size() == 1,
          "an empty indexing step keeps the last match and publishes scan "
          "progress");
}

MCP_TEST(SearchesNameTheCodeTheyFind) {
  FakeBackend Session;
  Server Service(Session);
  ready(Service);
  Session.Response = {
      {"status", "ok"},
      {"revision", "4"},
      {"payload",
       {{"complete", true},
        {"next_address", nullptr},
        {"items", Json::array({{{"address", "0x7004"},
                                {"context", "proxy read too long"},
                                {"segment", ".fini"},
                                {"offset", 4}}})}}}};
  auto Result =
      call(Service, "search", {{"kind", "text"}, {"pattern", "proxy"}});
  require(Session.Calls.back().Payload == Json{{"kind", "text"},
                                               {"pattern", "proxy"},
                                               {"limit", DefaultSearchLimit}},
          "a search is bounded by default");
  require(text(Result) ==
              R"({"revision":"4","complete":true,"next_address":null,)"
              R"("columns":["address","context"],)"
              R"("rows":[["0x7004","proxy read too long"]]})",
          "a text match shows its text: " + text(Result));
  // An immediate search takes its steps and the page after a step's end,
  // then names each match's function and instruction.
  Session.Calls.clear();
  Session.Replies = {
      {{"status", "ok"}, {"revision", "4"}, {"payload", {{"building", true}}}},
      {{"status", "ok"},
       {"revision", "4"},
       {"payload",
        {{"building", false},
         {"complete", false},
         {"next_address", "0x2bd7"},
         {"coverage", "partial"},
         {"items", Json::array({{{"address", "0x2bd7"},
                                 {"context", "Immediate 0x40000000"}}})}}}},
      {{"status", "ok"},
       {"revision", "4"},
       {"payload",
        {{"complete", true},
         {"next_address", nullptr},
         {"decoded_bytes", 4096},
         {"undecoded_ranges", Json::array({{{"from", "0x3000"},
                                            {"to", "0x3001"},
                                            {"reason", "decode_failure"}}})},
         {"items", Json::array()}}}},
      {{"status", "ok"},
       {"revision", "4"},
       {"payload", {{"function_address", "0x2a90"}, {"name", "main"}}}},
      {{"status", "ok"},
       {"revision", "4"},
       {"payload",
        {{"items", Json::array({{{"mnemonic", "mov"},
                                 {"operands", "edx, 0x40000000"}}})}}}}};
  Result =
      call(Service, "search",
           {{"kind", "immediate"}, {"pattern", "0x40000000"}, {"limit", 5}});
  require(Session.Calls.size() == 5 && Session.Calls[1].Operation == "search" &&
              Session.Calls[2].Payload["from"] == "0x2bd7" &&
              Session.Calls[2].Payload["limit"] == 4 &&
              Session.Calls[3].Operation == "resolve" &&
              Session.Calls[4].Operation == "disasm" &&
              Session.Calls[4].Revision == "4",
          "the steps and the page after them, then the function and "
          "instruction at that revision");
  require(
      text(Result) ==
          R"({"revision":"4","complete":true,"next_address":null,)"
          R"("coverage":"partial","building":false,"decoded_bytes":4096,)"
          R"("undecoded_ranges":[{"from":"0x3000","reason":"decode_failure","to":"0x3001"}],)"
          R"("columns":["address","function","instruction"],)"
          R"("rows":[["0x2bd7","main","mov edx, 0x40000000"]]})",
      "an immediate shows its instruction: " + text(Result));
  // A sequence of instructions names its function and shows the
  // instructions its steps took, with no listing read for them.
  Session.Calls.clear();
  Session.Replies = {
      {{"status", "ok"},
       {"revision", "4"},
       {"payload",
        {{"building", false},
         {"complete", true},
         {"next_address", nullptr},
         {"coverage", "decoded_executable_ranges"},
         {"items",
          Json::array({{{"address", "0x2bd0"},
                        {"end", "0x2bdc"},
                        {"context", "mov rdi, 0x10; call 0x401040"}}})}}}},
      {{"status", "ok"},
       {"revision", "4"},
       {"payload", {{"function_address", "0x2a90"}, {"name", "main"}}}}};
  Result = call(Service, "search",
                {{"kind", "instructions"},
                 {"pattern", "mov reg64, imm; ...; call ->malloc"},
                 {"limit", 5}});
  require(Session.Calls.size() == 2 && Session.Calls[0].Operation == "search" &&
              Session.Calls[0].Payload["kind"] == "instructions" &&
              Session.Calls[1].Operation == "resolve",
          "a sequence search, then the function of each match");
  require(text(Result) ==
              R"({"revision":"4","complete":true,"next_address":null,)"
              R"("coverage":"decoded_executable_ranges","building":false,)"
              R"("columns":["address","function","instructions"],)"
              R"("rows":[["0x2bd0","main","mov rdi, 0x10; call 0x401040"]]})",
          "a sequence shows its instructions: " + text(Result));
  const Json Unbounded{{"kind", "bytes"}, {"pattern", "90"}, {"limit", 513}};
  require(rpcError(Service,
                   request("tools/call", {{"name", "search"},
                                          {"arguments", Unbounded}})) == -32602,
          "a search page is bounded");
}
