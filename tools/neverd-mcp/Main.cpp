//===- Main.cpp - The neverd-mcp executable -------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Launch arguments, the protocol's own output descriptor, and the backend.
///
//===----------------------------------------------------------------------===//

#include "ClientSetup.h"
#include "FileEngine.h"
#include "ResourceLimits.h"
#include "Server.h"
#include "StdioTransport.h"
#include "common/IdleMemory.h"
#include "common/binary/Backend.h"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace {
using namespace neverd::binmcp;
using namespace neverd::binary_tools;

constexpr const char *Usage =
    "Usage: neverd-mcp [--stdio] (--file INPUT | --attach CREDENTIAL_FILE)\n"
    "       neverd-mcp --setup CLIENT (--file INPUT | --attach FILE)\n"
    "                  [--name NAME] [--config PATH] [--dry-run]\n"
    "\n"
    "NeverD's read-only MCP server (MCP 2025-11-25, newline JSON-RPC on\n"
    "stdio).\n"
    "  --file INPUT        read-only, share analysis for the same input\n"
    "  --no-share          use a private in-process file engine\n"
    "  --engine-idle-seconds N   retire an idle shared file engine after N "
    "seconds\n"
    "  --trace-engine      report the shared engine PID on stderr\n"
    "  --attach FILE       query the workbench session shared through FILE\n"
    "  --setup CLIENT      add this server, run as given, to CLIENT's MCP\n"
    "                      configuration: claude-desktop, claude-code (the\n"
    "                      project's .mcp.json here), cursor, windsurf,\n"
    "                      vscode or codex. Other servers and settings stay;\n"
    "                      the file it replaces is kept beside it\n"
    "  --name NAME         the server's name there (neverd)\n"
    "  --config PATH       write PATH instead of the client's own file\n"
    "  --dry-run           print the configuration instead of writing it\n";

/// This executable's own path, which a client's configuration starts.
std::filesystem::path ownExecutable(const std::string &Invoked) {
#if defined(_WIN32)
  std::wstring Path(32768, L'\0');
  const DWORD Length =
      GetModuleFileNameW(nullptr, Path.data(), static_cast<DWORD>(Path.size()));
  if (Length > 0 && Length < Path.size()) {
    Path.resize(Length);
    return std::filesystem::path(Path);
  }
#elif defined(__APPLE__)
  uint32_t Size = 0;
  _NSGetExecutablePath(nullptr, &Size);
  std::string Path(Size, '\0');
  if (_NSGetExecutablePath(Path.data(), &Size) == 0) {
    Path.resize(std::char_traits<char>::length(Path.c_str()));
    std::error_code Failure;
    auto Resolved = std::filesystem::weakly_canonical(Path, Failure);
    return Failure ? std::filesystem::path(Path) : Resolved;
  }
#else
  std::error_code Failure;
  auto Resolved = std::filesystem::read_symlink("/proc/self/exe", Failure);
  if (!Failure)
    return Resolved;
#endif
  return std::filesystem::absolute(
      std::filesystem::path(std::u8string(Invoked.begin(), Invoked.end())));
}

std::string utf8(const std::filesystem::path &Path) {
  const auto Text = Path.u8string();
  return std::string(Text.begin(), Text.end());
}

/// Adds this server, started with \p Served, to \p Client's configuration.
int setup(SetupClient Client, const std::string &Invoked,
          const std::vector<std::string> &Served, const std::string &Name,
          const std::optional<std::string> &Config, bool DryRun) {
  const std::filesystem::path Path =
      Config ? std::filesystem::absolute(std::filesystem::path(
                   std::u8string(Config->begin(), Config->end())))
             : setupConfigPath(Client, SetupEnvironment::current());
  std::string Existing;
  if (std::filesystem::exists(Path)) {
    std::ifstream In(Path, std::ios::binary);
    Existing.assign(std::istreambuf_iterator<char>(In), {});
    if (!In.good() && !In.eof())
      throw std::runtime_error("cannot read " + utf8(Path));
  }
  const std::string Command = utf8(ownExecutable(Invoked));
  std::string Text;
  try {
    Text = setupConfigText(Client, Existing, Name, Command, Served);
  } catch (const std::exception &Failure) {
    throw std::runtime_error(
        utf8(Path) + " was left as it is: " + Failure.what() +
        (validSetupName(Name)
             ? "; add the server to it by hand:\n" +
                   setupEntryText(Client, Name, Command, Served)
             : std::string()));
  }
  if (DryRun) {
    std::cout << "# " << utf8(Path) << "\n" << Text;
    return 0;
  }
  const auto Backup = writeSetupConfig(Path, Text);
  std::cout << "neverd-mcp: " << setupClientTitle(Client) << " now lists the "
            << Name << " server in " << utf8(Path) << "\n";
  if (Backup)
    std::cout << "neverd-mcp: the file it replaced is " << utf8(*Backup)
              << "\n";
  std::cout << "neverd-mcp: restart " << setupClientTitle(Client)
            << " to load it; the entry approves no tool in advance\n";
  return 0;
}

std::filesystem::path pathOf(const std::string &Text) {
  return std::filesystem::path(std::u8string(Text.begin(), Text.end()));
}

/// Reserves the protocol's output before the engine loads anything that may
/// print: C stdio and C++ streams then write to stderr.
int protocolOutput() {
  std::fflush(stdout);
#ifdef _WIN32
  const int Output = _dup(_fileno(stdout));
  if (Output < 0 || _dup2(_fileno(stderr), _fileno(stdout)) != 0)
    throw std::runtime_error("Cannot isolate protocol output");
  _setmode(Output, _O_BINARY);
  _setmode(_fileno(stdin), _O_BINARY);
#else
  const int Output = ::dup(STDOUT_FILENO);
  if (Output < 0 || ::dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
    throw std::runtime_error("Cannot isolate protocol output");
  (void)::fcntl(Output, F_SETFD, FD_CLOEXEC);
#endif
  return Output;
}

std::size_t readInput(char *Into, std::size_t Size) {
  for (;;) {
#ifdef _WIN32
    const int Count = _read(0, Into, static_cast<unsigned>(Size));
#else
    const auto Count = ::read(STDIN_FILENO, Into, Size);
    if (Count < 0 && errno == EINTR)
      continue;
#endif
    return Count > 0 ? static_cast<std::size_t>(Count) : 0;
  }
}

bool writeOutput(int Output, std::string_view Line) {
  while (!Line.empty()) {
#ifdef _WIN32
    const int Count =
        _write(Output, Line.data(), static_cast<unsigned>(Line.size()));
#else
    const auto Count = ::write(Output, Line.data(), Line.size());
    if (Count < 0 && errno == EINTR)
      continue;
#endif
    if (Count <= 0)
      return false;
    Line.remove_prefix(static_cast<std::size_t>(Count));
  }
  return true;
}

int run(const std::vector<std::string> &Arguments) {
  std::optional<std::string> File, Attach, SetupFor, Name, Config;
  bool DryRun = false;
  std::optional<int> Timeout;
  bool Host = false, Private = false, Trace = false;
  for (std::size_t I = 1; I < Arguments.size(); ++I) {
    const auto &Argument = Arguments[I];
    if (Argument == "--stdio")
      continue;
    if (Argument == "--dry-run") {
      DryRun = true;
      continue;
    }
    if (Argument == "--help" || Argument == "-h") {
      std::cout << Usage;
      return 0;
    }
    if (Argument == "--version") {
      std::cout << "neverd-mcp 0.2.0 (MCP " << ProtocolVersion << ")\n";
      return 0;
    }
    if (Argument == "--engine-host") {
      Host = true;
      continue;
    }
    if (Argument == "--no-share") {
      Private = true;
      continue;
    }
    if (Argument == "--trace-engine") {
      Trace = true;
      continue;
    }
    if (Argument == "--engine-idle-seconds" && !Timeout &&
        I + 1 < Arguments.size()) {
      const auto &Value = Arguments[++I];
      int N = 0;
      auto End = Value.data() + Value.size();
      auto Parsed = std::from_chars(Value.data(), End, N);
      if (Parsed.ec != std::errc{} || Parsed.ptr != End || N <= 0 ||
          N > neverd::limits::mcp::kMaxEngineIdleSeconds) {
        std::cerr << "neverd-mcp: invalid engine idle interval\n";
        return 2;
      }
      Timeout = N;
      continue;
    }
    if (Argument == "--worker" || Argument.rfind("--worker=", 0) == 0) {
      std::cerr << "neverd-mcp: --worker is no longer used: neverd-mcp runs "
                   "the engine itself; pass only --file INPUT\n";
      return 2;
    }
    std::optional<std::string> *Slot = nullptr;
    std::string Value;
    for (auto [Flag, Into] :
         {std::pair{"--file", &File}, std::pair{"--attach", &Attach},
          std::pair{"--setup", &SetupFor}, std::pair{"--name", &Name},
          std::pair{"--config", &Config}}) {
      const std::string Option = Flag;
      if (Argument == Option && I + 1 < Arguments.size()) {
        Slot = Into;
        Value = Arguments[++I];
      } else if (Argument.rfind(Option + "=", 0) == 0) {
        Slot = Into;
        Value = Argument.substr(Option.size() + 1);
      }
    }
    if (!Slot || *Slot || Value.empty()) {
      std::cerr << "neverd-mcp: invalid argument " << Argument << "\n" << Usage;
      return 2;
    }
    *Slot = std::move(Value);
  }
  if (File.has_value() == Attach.has_value()) {
    std::cerr << "neverd-mcp: use either --file INPUT or --attach "
                 "CREDENTIAL_FILE\n"
              << Usage;
    return 2;
  }
  if (((Attach || SetupFor) && (Host || Private || Trace || Timeout)) ||
      (Private && (Host || Trace || Timeout))) {
    std::cerr << "neverd-mcp: incompatible file engine options\n" << Usage;
    return 2;
  }
  if (!SetupFor && (Name || Config || DryRun)) {
    std::cerr << "neverd-mcp: --name, --config and --dry-run go with "
                 "--setup CLIENT\n"
              << Usage;
    return 2;
  }
  if (SetupFor) {
    const auto Client = setupClientNamed(*SetupFor);
    if (!Client) {
      std::cerr << "neverd-mcp: --setup takes one of " << setupClientNames()
                << "\n";
      return 2;
    }
    const std::string Served = File ? *File : *Attach;
    try {
      return setup(*Client, Arguments.front(),
                   {File ? "--file" : "--attach",
                    utf8(std::filesystem::absolute(std::filesystem::path(
                        std::u8string(Served.begin(), Served.end()))))},
                   Name.value_or("neverd"), Config, DryRun);
    } catch (const std::exception &Failure) {
      std::cerr << "neverd-mcp: " << Failure.what() << "\n";
      return 1;
    }
  }
  try {
    const auto Idle = std::chrono::seconds(
        Timeout.value_or(neverd::limits::mcp::kEngineIdleSeconds));
    if (Host) {
      hostFileEngine(pathOf(*File), Idle, Trace);
      return 0;
    }
    const int Output = protocolOutput();
    std::unique_ptr<Backend> Session;
    if (File && !Private)
      Session = connectFileEngine(pathOf(*File), Idle, Trace);
    else if (File)
      Session = openInput(pathOf(*File));
    else
      Session = std::make_unique<AttachBackend>(pathOf(*Attach));
    Server Service(*Session);
    return serve(
        Service, *Session, readInput,
        [Output](std::string_view Line) { return writeOutput(Output, Line); },
        neverd::tools::releaseUnusedMemory);
  } catch (const std::exception &Failure) {
    std::cerr << "neverd-mcp: " << Failure.what() << "\n";
    return 1;
  }
}
} // namespace

#ifdef _WIN32
int wmain(int Count, wchar_t **Arguments) {
  try {
    std::vector<std::string> UTF8;
    for (int I = 0; I < Count; ++I) {
      const auto Size =
          WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Arguments[I], -1,
                              nullptr, 0, nullptr, nullptr);
      if (Size <= 0 || Size > ::neverd::limits::mcp::kMainSizeLimit)
        throw std::invalid_argument("Invalid launch argument");
      std::string Text(Size, '\0');
      if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Arguments[I], -1,
                              Text.data(), Size, nullptr, nullptr) != Size)
        throw std::invalid_argument("Invalid launch argument");
      Text.pop_back();
      UTF8.push_back(std::move(Text));
    }
    return run(UTF8);
#else
int main(int Count, char **Arguments) {
  std::signal(SIGPIPE, SIG_IGN);
  try {
    return run({Arguments, Arguments + Count});
#endif
  } catch (const std::exception &Failure) {
    std::cerr << "neverd-mcp: " << Failure.what() << "\n";
    return 1;
  }
}
