//===- ProcessTests.cpp - The neverd-mcp executable -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Launches the server on this test's own executable, with the real engine,
/// and reads it as a client does.
///
//===----------------------------------------------------------------------===//

#include "common/transport/Json.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
#endif

namespace {
#ifndef _WIN32
using neverd::transport::Json;

void require(bool Condition, const std::string &Message) {
  if (!Condition)
    throw std::runtime_error(Message);
}

class Process {
  int Input = -1, Output = -1, Errors = -1;
  pid_t PID = -1;
  std::string Pending;

public:
  explicit Process(const std::vector<std::string> &Arguments) {
    int In[2], Out[2], Err[2];
    require(::pipe(In) == 0 && ::pipe(Out) == 0 && ::pipe(Err) == 0,
            "pipes for the server");
    posix_spawn_file_actions_t Actions;
    posix_spawn_file_actions_init(&Actions);
    posix_spawn_file_actions_adddup2(&Actions, In[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&Actions, Out[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&Actions, Err[1], STDERR_FILENO);
    for (const int FD : {In[0], In[1], Out[0], Out[1], Err[0], Err[1]})
      posix_spawn_file_actions_addclose(&Actions, FD);
    std::vector<char *> Argv;
    for (const auto &Argument : Arguments)
      Argv.push_back(const_cast<char *>(Argument.c_str()));
    Argv.push_back(nullptr);
    const int Status =
        posix_spawn(&PID, Argv[0], &Actions, nullptr, Argv.data(), environ);
    posix_spawn_file_actions_destroy(&Actions);
    ::close(In[0]);
    ::close(Out[1]);
    ::close(Err[1]);
    Input = In[1];
    Output = Out[0];
    Errors = Err[0];
    require(Status == 0, "the server starts");
  }

  ~Process() {
    for (const int FD : {Input, Output, Errors})
      if (FD >= 0)
        ::close(FD);
    if (PID > 0) {
      ::kill(PID, SIGKILL);
      while (::waitpid(PID, nullptr, 0) < 0 && errno == EINTR) {
      }
    }
  }

  void send(const Json &Message) {
    const auto Line = Message.dump() + "\n";
    require(::write(Input, Line.data(), Line.size()) ==
                static_cast<ssize_t>(Line.size()),
            "a request is written");
  }

  /// The next line the server writes, which must be one JSON message.
  Json receive(std::chrono::seconds Limit = std::chrono::seconds(90)) {
    const auto Deadline = std::chrono::steady_clock::now() + Limit;
    for (;;) {
      if (const auto End = Pending.find('\n'); End != std::string::npos) {
        const auto Line = Pending.substr(0, End);
        Pending.erase(0, End + 1);
        return neverd::transport::parseJson(Line);
      }
      const auto Left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            Deadline - std::chrono::steady_clock::now())
                            .count();
      require(Left > 0, "the server answers in time");
      pollfd Ready{Output, POLLIN, 0};
      if (::poll(&Ready, 1, static_cast<int>(Left)) <= 0)
        continue;
      char Buffer[65536];
      const auto Count = ::read(Output, Buffer, sizeof(Buffer));
      require(Count > 0, "the server keeps its output open");
      Pending.append(Buffer, static_cast<std::size_t>(Count));
    }
  }

  struct Exit {
    int Status;
    std::string Output, Diagnostics;
  };
  /// Closes the input, and returns the exit status and the rest of the
  /// output and of stderr.
  Exit finish() {
    ::close(Input);
    Input = -1;
    std::string Rest, Diagnostics;
    char Buffer[4096];
    for (ssize_t Count; (Count = ::read(Output, Buffer, sizeof(Buffer))) > 0;)
      Rest.append(Buffer, static_cast<std::size_t>(Count));
    for (ssize_t Count; (Count = ::read(Errors, Buffer, sizeof(Buffer))) > 0;)
      Diagnostics.append(Buffer, static_cast<std::size_t>(Count));
    int Status = 0;
    while (::waitpid(PID, &Status, 0) < 0 && errno == EINTR) {
    }
    PID = -1;
    return {WIFEXITED(Status) ? WEXITSTATUS(Status) : -1, Pending + Rest,
            Diagnostics};
  }
};

Json request(int ID, const char *Method, Json Params = Json::object()) {
  return {{"jsonrpc", "2.0"},
          {"id", ID},
          {"method", Method},
          {"params", std::move(Params)}};
}

Json call(Process &Server, int ID, const char *Tool, Json Arguments) {
  Server.send(request(ID, "tools/call",
                      {{"name", Tool}, {"arguments", std::move(Arguments)}}));
  const auto Reply = Server.receive();
  require(Reply["id"] == ID && Reply.contains("result"),
          std::string(Tool) + ": " + Reply.dump());
  return Reply["result"];
}

std::string text(const Json &Result) {
  return Result["content"][0]["text"].get<std::string>();
}

void launchArguments(const std::string &Binary) {
  for (const auto &[Arguments, Expected] :
       std::vector<std::pair<std::vector<std::string>, int>>{
           {{Binary, "--help"}, 0},
           {{Binary}, 2},
           {{Binary, "--worker", "/bin/true", "--file", Binary}, 2},
           {{Binary, "--file", Binary, "--attach", Binary}, 2},
           {{Binary, "--file", "/nonexistent/neverd-input"}, 1}}) {
    Process Server(Arguments);
    const auto Ended = Server.finish();
    require(Ended.Status == Expected, Arguments.back() + " exits " +
                                          std::to_string(Ended.Status) + ": " +
                                          Ended.Diagnostics);
  }
}

void session(const std::string &Binary, const std::string &Input) {
  Process Server({Binary, "--stdio", "--file", Input});
  Server.send(request(1, "initialize",
                      {{"protocolVersion", "2025-11-25"},
                       {"capabilities", Json::object()},
                       {"clientInfo", {{"name", "test"}, {"version", "1"}}}}));
  require(Server.receive()["result"]["protocolVersion"] == "2025-11-25",
          "initialize");
  Server.send({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
  Server.send(request(2, "tools/list"));
  const auto Tools = Server.receive()["result"]["tools"];
  require(std::any_of(Tools.begin(), Tools.end(),
                      [](const auto &Tool) {
                        return Tool["name"] == "read_stack_frame";
                      }),
          "the external catalog includes stack frames");

  const auto Metadata = neverd::transport::parseJson(
      text(call(Server, 3, "project_metadata", Json::object())));
  require(Metadata.contains("revision") && Metadata.contains("sha256"),
          "metadata: " + Metadata.dump());
  std::ifstream raw(Input, std::ios::binary);
  unsigned char signature[4]{};
  raw.read(reinterpret_cast<char *>(signature), sizeof(signature));
  const auto bytes = neverd::transport::parseJson(text(call(
      Server, 11, "read_file_bytes", {{"file_offset", "0x0"}, {"size", 4}})));
  std::ostringstream expected;
  expected << std::hex << std::setfill('0');
  for (auto byte : signature)
    expected << std::setw(2) << unsigned(byte);
  require(raw.good() && bytes.at("data") == expected.str() &&
              bytes.at("bytes_read") == 4 && !bytes.at("eof").get<bool>(),
          "original file signature: " + bytes.dump());
  const auto size = std::filesystem::file_size(Input);
  std::ostringstream last;
  last << "0x" << std::hex << size - 1;
  const auto tail = neverd::transport::parseJson(
      text(call(Server, 12, "read_file_bytes",
                {{"file_offset", last.str()}, {"size", 32}})));
  require(tail.at("bytes_read") == 1 && tail.at("eof") == true &&
              tail.at("next_file_offset").is_null(),
          "partial EOF read: " + tail.dump());
  std::ostringstream end;
  end << "0x" << std::hex << size;
  const auto eof = neverd::transport::parseJson(
      text(call(Server, 15, "read_file_bytes", {{"file_offset", end.str()}})));
  require(eof.at("bytes_read") == 0 && eof.at("eof") == true,
          "exact EOF: " + eof.dump());
  require(call(Server, 16, "read_file_bytes",
               {{"file_offset", "0xffffffffffffffff"}})
                  .at("isError") == true,
          "offset past EOF");
  const auto headers = neverd::transport::parseJson(
      text(call(Server, 13, "inspect_binary", {{"view", "headers"}})));
  require(headers.at("headers").is_object() && !headers.at("headers").empty(),
          "structured headers");
  for (const auto *view : {"sections", "segments", "exports", "relocations"}) {
    const auto table = neverd::transport::parseJson(text(
        call(Server, 14, "inspect_binary", {{"view", view}, {"limit", 1}})));
    require(table.at("view") == view && table.at("items").is_array() &&
                table.at("items").size() <= 1,
            "bounded layout page: " + table.dump());
    if (std::string(view) == "sections")
      require(table.at("items").at(0).contains("file_off"),
              "section on-disk offset");
  }
  const auto Functions = neverd::transport::parseJson(
      text(call(Server, 4, "list_functions", {{"filter", "main"}})));
  require(Functions["columns"][0] == "address" && !Functions["rows"].empty(),
          "functions: " + Functions.dump());

  const auto Source =
      call(Server, 5, "read_decompilation", {{"address", "main"}});
  const auto Whole = text(Source);
  require(Source["isError"] == false, "decompile main: " + Whole);
  const auto Header =
      neverd::transport::parseJson(Whole.substr(0, Whole.find('\n')));
  require(Header.contains("address") && Header.contains("total_lines"),
          "the code header: " + Header.dump());

  const auto Tree = call(Server, 6, "list_call_tree", {{"function", "main"}});
  require(Tree["isError"] == false, "call tree: " + text(Tree));
  const auto Disassembly =
      call(Server, 7, "read_disassembly", {{"address", "main"}, {"limit", 4}});
  require(Disassembly["isError"] == false &&
              text(Disassembly).find('\n') != std::string::npos,
          "disassembly: " + text(Disassembly));
  // The usage text below is in this executable.
  const auto Found = neverd::transport::parseJson(
      text(call(Server, 10, "search",
                {{"kind", "text"}, {"pattern", "usage: neverd-mcp"}})));
  require(Found["columns"][1] == "context" && !Found["rows"].empty(),
          "a text search: " + Found.dump());
  const auto Unknown = call(Server, 8, "read_decompilation",
                            {{"address", "no_such_function_anywhere"}});
  require(Unknown["isError"] == true, "an unknown name is an error");

  Server.send(
      request(9, "resources/read", {{"uri", "neverd://project/metadata"}}));
  const auto Resource = Server.receive();
  require(Resource["result"]["contents"][0]["mimeType"] == "application/json",
          "the metadata resource: " + Resource.dump());
  const auto Ended = Server.finish();
  require(Ended.Status == 0 && Ended.Output.empty(),
          "the server ends with its input: " + Ended.Diagnostics);
}

/// A file the engine cannot load still serves its identity and bytes, and
/// every other tool says why it has no image.
void unloadableFile(const std::string &Binary) {
  const auto Folder = std::filesystem::temp_directory_path() /
                      ("neverd-mcp-unloadable-" + std::to_string(::getpid()));
  std::filesystem::create_directories(Folder);
  const auto Input = Folder / "notes.dat";
  {
    std::ofstream Out(Input, std::ios::binary);
    Out << "Not an image: just data\n";
  }
  Process Server({Binary, "--stdio", "--file", Input.string()});
  Server.send(request(1, "initialize",
                      {{"protocolVersion", "2025-11-25"},
                       {"capabilities", Json::object()},
                       {"clientInfo", {{"name", "test"}, {"version", "1"}}}}));
  require(Server.receive()["result"]["protocolVersion"] == "2025-11-25",
          "an unloadable file still starts a session");
  Server.send({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
  Server.send(request(7, "tools/list"));
  const auto Tools = Server.receive()["result"]["tools"];
  std::vector<std::string> Names;
  for (const auto &Tool : Tools)
    Names.push_back(Tool.at("name").get<std::string>());
  std::sort(Names.begin(), Names.end());
  require(Names ==
              std::vector<std::string>{"inspect_binary_overview",
                                       "optimize_llvm_ir", "project_metadata",
                                       "read_file_bytes", "simplify_expression",
                                       "solve_constraints"},
          "only tools that need no image are advertised; solve_constraints "
          "requires neverd_solve_constraints_json_v2 in the loaded SDK; got " +
              Json(Names).dump());
  Server.send(request(8, "resources/list"));
  const auto Resources = Server.receive()["result"]["resources"];
  require(Resources.size() == 1 &&
              Resources[0]["uri"] == "neverd://project/metadata",
          "there is no list of functions without an image");
  const auto Metadata = neverd::transport::parseJson(
      text(call(Server, 2, "project_metadata", Json::object())));
  const auto Refusal = Metadata.value("load_error", std::string());
  require(Metadata.value("sha256", std::string()).size() == 64 &&
              Metadata.value("file_size", std::string()) == "24" &&
              !Refusal.empty() &&
              Refusal.find(Folder.string()) == std::string::npos,
          "the file's identity and the engine's reason: " + Metadata.dump());
  const auto Bytes = neverd::transport::parseJson(text(call(
      Server, 3, "read_file_bytes", {{"file_offset", "0x0"}, {"size", 3}})));
  require(Bytes.at("data") == "4e6f74" && Bytes.at("bytes_read") == 3,
          "the file's bytes: " + Bytes.dump());
  const auto Overview = neverd::transport::parseJson(
      text(call(Server, 4, "inspect_binary_overview", Json::object())));
  require(Overview.contains("metadata") && !Overview.contains("sections") &&
              Overview["metadata"].contains("load_error"),
          "the overview of a file without an image: " + Overview.dump());
  const auto Refused =
      call(Server, 5, "read_disassembly", {{"address", "0x0"}, {"limit", 4}});
  require(Refused["isError"] == true &&
              text(Refused).find("read_file_bytes") != std::string::npos &&
              text(Refused).find(Folder.string()) == std::string::npos,
          "an image query names the reason and what still reads: " +
              text(Refused));
  // A query that reads no image is the engine's to answer.
  const auto Solved = call(Server, 6, "solve_constraints",
                           {{"expression", "x + 1 == 0"}, {"width", 8}});
  require(Solved["isError"] == false &&
              text(Solved).find("\"sat\"") != std::string::npos &&
              text(Solved).find("0xff") != std::string::npos,
          "a constraint without an image: " + text(Solved));
  const auto Ended = Server.finish();
  std::filesystem::remove_all(Folder);
  require(Ended.Status == 0,
          "the file session ends with its input: " + Ended.Diagnostics);
}
#endif
} // namespace

int main(int Count, char **Arguments) {
#ifdef _WIN32
  (void)Count;
  (void)Arguments;
  std::cout << "SKIP: the process test runs on POSIX hosts\n";
  return 77;
#else
  if (Count != 2) {
    std::cerr << "usage: neverd-mcp-process-tests NEVERD_MCP\n";
    return 2;
  }
  std::signal(SIGPIPE, SIG_IGN);
  try {
    // The test's own executable is a native input with a main.
    char Self[4096];
    const auto Length = ::readlink("/proc/self/exe", Self, sizeof(Self) - 1);
    const std::string Input =
        Length > 0 ? std::string(Self, static_cast<std::size_t>(Length))
                   : std::string(Arguments[0]);
    launchArguments(Arguments[1]);
    session(Arguments[1], Input);
    unloadableFile(Arguments[1]);
  } catch (const std::exception &Failure) {
    std::cout << "FAIL " << Failure.what() << "\n";
    return 1;
  }
  std::cout << "PASS\n";
  return 0;
#endif
}
