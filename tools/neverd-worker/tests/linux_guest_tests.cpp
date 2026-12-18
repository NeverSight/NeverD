//===- linux_guest_tests.cpp - A worker's Linux guest environment ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares Linux guests over a temporary library root with merged-/usr
/// symbolic links, a 32-bit library beside a 64-bit one, a link loop, a file
/// outside the library directories and sparse libraries at the size limit,
/// reading dependencies from a table instead of an engine.
///
//===----------------------------------------------------------------------===//

#ifdef _WIN32
// Creating symbolic links needs a privilege Windows test hosts lack.
int main() { return 77; }
#else
#include "LinuxGuest.h"
#include "ResourceLimits.h"

#include "neverd/emulation/Limits.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdlib.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
namespace fs = std::filesystem;
using neverd::transport::Error;
using neverd::worker::Json;
using namespace neverd::limits::worker;
using neverd::limits::emulation::kMaxLinuxFileBytes;

int Failures = 0;
void expect(bool Condition, const std::string &What) {
  if (!Condition) {
    std::cerr << "FAILED: " << What << "\n";
    ++Failures;
  }
}

void write(const fs::path &Path, const std::string &Bytes) {
  fs::create_directories(Path.parent_path());
  std::ofstream(Path, std::ios::binary) << Bytes;
}

std::string hex(const std::string &Bytes) {
  return neverd::worker::hexOf(Bytes);
}

// The library root: /lib is /usr/lib, /lib64 holds the interpreter's link
// and two files no interpreter can be, /usr/lib keeps a 32-bit libz and
// /usr/lib64 the 64-bit one, and /home holds an ELF file of the program's
// architecture that is no library.
struct Root {
  fs::path Path;
  Root() {
    Path = fs::temp_directory_path() /
           ("neverd-linux-guest-" + std::to_string(::getpid()));
    fs::remove_all(Path);
    const auto Multiarch = Path / "usr/lib/x86_64-linux-gnu";
    write(Multiarch / "ld-linux-x86-64.so.2", "interpreter");
    write(Multiarch / "libc.so.6", "c library");
    write(Multiarch / "libm.so.6", "math");
    write(Multiarch / "libstdc++.so.6.0.33", "c++ library");
    fs::create_symlink("libstdc++.so.6.0.33", Multiarch / "libstdc++.so.6");
    fs::create_symlink("usr/lib", Path / "lib");
    fs::create_directories(Path / "lib64");
    fs::create_symlink("/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2",
                       Path / "lib64/ld-linux-x86-64.so.2");
    write(Path / "usr/lib/libz.so.1", "32-bit zlib");
    write(Path / "usr/lib64/libz.so.1", "64-bit zlib");
    fs::create_symlink("libloop.so.1", Multiarch / "libloop.so.1");
    write(Path / "lib64/ld-text.so.1", "no ELF file");
    write(Path / "lib64/ld-x86.so.1", "32-bit interpreter");
    write(Path / "home/user/private.so", "private");
    write(Path / "usr/lib64/libedge.so.1", "");
  }
  ~Root() { fs::remove_all(Path); }
};

void setRoot(const char *Value) {
  if (Value)
    ::setenv("NEVERD_LINUX_LIBRARY_ROOT", Value, 1);
  else
    ::unsetenv("NEVERD_LINUX_LIBRARY_ROOT");
}

Json report(const char *Architecture, Json Interpreter,
            std::vector<std::string> Needed) {
  return {{"architecture", Architecture},
          {"interpreter", std::move(Interpreter)},
          {"needed", std::move(Needed)}};
}

std::vector<std::string> paths(const Json &Options) {
  std::vector<std::string> Out;
  for (const auto &File : Options.at("linux_files").at("files"))
    Out.push_back(File.at("path").get<std::string>());
  return Out;
}
} // namespace

int main() {
  const Root R;
  const auto Multiarch = R.Path / "usr/lib/x86_64-linux-gnu";
  std::map<fs::path, Json> Reports{
      {"program", report("x86_64", "/lib64/ld-linux-x86-64.so.2",
                         {"libstdc++.so.6", "libc.so.6"})},
      {"static", report("x86_64", nullptr, {})},
      {"missing",
       report("x86_64", "/lib64/ld-linux-x86-64.so.2", {"libnope.so.1"})},
      {"looping",
       report("x86_64", "/lib64/ld-linux-x86-64.so.2", {"libloop.so.1"})},
      {"riscv", report("riscv64", "/lib/ld-linux-riscv64-lp64d.so.1", {})},
#if defined(__aarch64__)
      {"foreign", report("x86_64", "/lib64/ld-linux-x86-64.so.2", {})},
#else
      {"foreign", report("aarch64", "/lib/ld-linux-aarch64.so.1", {})},
#endif
      // A program names its interpreter and a library path as it likes.
      {"private interpreter", report("x86_64", "/home/user/private.so", {})},
      {"climbing interpreter",
       report("x86_64", "/lib64/../home/user/private.so", {})},
      {"text interpreter", report("x86_64", "/lib64/ld-text.so.1", {})},
      {"x86 interpreter", report("x86_64", "/lib64/ld-x86.so.1", {})},
      {"private library", report("x86_64", "/lib64/ld-linux-x86-64.so.2",
                                 {"/home/user/private.so"})},
      {"climbing library", report("x86_64", "/lib64/ld-linux-x86-64.so.2",
                                  {"/usr/lib64/../../home/user/private.so"})},
      {"library path", report("x86_64", "/lib64/ld-linux-x86-64.so.2",
                              {"/usr/lib64/libz.so.1"})},
      {"edge",
       report("x86_64", "/lib64/ld-linux-x86-64.so.2", {"libedge.so.1"})},
      {Multiarch / "ld-linux-x86-64.so.2", report("x86_64", nullptr, {})},
      {R.Path / "lib64/ld-x86.so.1", report("x86", nullptr, {})},
      {R.Path / "home/user/private.so", report("x86_64", nullptr, {})},
      {R.Path / "usr/lib64/libedge.so.1", report("x86_64", nullptr, {})},
      {Multiarch / "libstdc++.so.6.0.33",
       report("x86_64", nullptr, {"libm.so.6", "libc.so.6"})},
      {Multiarch / "libc.so.6",
       report("x86_64", nullptr, {"ld-linux-x86-64.so.2"})},
      {Multiarch / "libm.so.6", report("x86_64", nullptr, {"libz.so.1"})},
      {R.Path / "usr/lib/libz.so.1", report("x86", nullptr, {})},
      {R.Path / "usr/lib64/libz.so.1", report("x86_64", nullptr, {})}};
  std::set<fs::path> Opened;
  const neverd::worker::DependencyReader Read = [&](const fs::path &File) {
    Opened.insert(File);
    const auto Found = Reports.find(File);
    if (Found == Reports.end())
      throw Error("engine_error", "no report for " + File.string());
    return Found->second;
  };
  const auto Declare = [&](const char *Program, Json &Options) {
    try {
      neverd::worker::declareLinuxGuest(Options, std::string("6869"),
                                        kGuestUnixTime, Program, Read);
      return std::string();
    } catch (const Error &Problem) {
      return std::string(Problem.what());
    }
  };
  setRoot(R.Path.string().c_str());

  // The interpreter at the path PT_INTERP names, then the libraries in the
  // order they are needed, each where the interpreter finds it first: the
  // multiarch directory through the merged /lib, and the 64-bit libz past the
  // 32-bit one. The C library's own interpreter is not supplied twice.
  Json Options = Json::object();
  const auto Problem = Declare("program", Options);
  expect(Problem.empty(), "a dynamic program declares: " + Problem);
  if (!Problem.empty())
    return 1;
  expect(paths(Options) ==
             std::vector<std::string>{"/lib64/ld-linux-x86-64.so.2",
                                      "/lib/x86_64-linux-gnu/libstdc++.so.6",
                                      "/lib/x86_64-linux-gnu/libc.so.6",
                                      "/lib/x86_64-linux-gnu/libm.so.6",
                                      "/usr/lib64/libz.so.1"},
         "libraries are supplied in load order where they are found first");
  const auto &Files = Options.at("linux_files").at("files");
  expect(Files[0].at("bytes_hex") == hex("interpreter"),
         "the interpreter's bytes follow its links under the root");
  expect(Files[1].at("bytes_hex") == hex("c++ library"),
         "a versioned library is read through its link");
  expect(Files[4].at("bytes_hex") == hex("64-bit zlib"),
         "a 32-bit library is passed over");
  const auto &Status = Files[2].at("metadata");
  expect(Status.at("device") == kGuestLibraryDevice &&
             Status.at("inode") == kGuestLibraryFirstInode + 2 &&
             Status.at("uid") == 0 && Status.at("gid") == 0 &&
             Status.at("size") == 9 && Status.at("blocks") == 1 &&
             Status.at("block_size") == kGuestLibraryBlockSize &&
             (Status.at("mode").get<std::uint32_t>() & ~kGuestPermissionBits) ==
                 kGuestRegularFile &&
             Status.at("modification_time").at("seconds") == 0,
         "libraries carry a status independent of the host");
  expect(Options.at("linux_files").at("stdin_hex") == "6869",
         "the input is the standard input pipe");
  expect(Options.at("linux_files").at("working_directory") ==
             kGuestWorkingDirectory,
         "relative names resolve from the root");
  expect(Options.at("linux_files").at("stream_metadata").size() == 3,
         "the three standard streams are pipes");
  const auto &Signals = Options.at("linux_signals");
  expect(Signals.at("actions").size() == kGuestSignalCount &&
             Signals.at("actions")[8] == Json({{"signal", 9},
                                               {"handler", 0},
                                               {"flags", 0},
                                               {"restorer", 0},
                                               {"mask", 0}}) &&
             Signals.at("initial_mask") == 0 &&
             Signals.at("alternate_stack_disabled") == true,
         "every signal starts at its default disposition, none blocked");
  expect(Options.at("linux_kernel").at("unavailable_syscalls") ==
             Json({"rseq"}),
         "rseq is absent");
  expect(Options.at("linux_kernel").at("uname") ==
             Json({{"nodename", kGuestNodeName},
                   {"release", kGuestKernelRelease},
                   {"version", kGuestKernelVersion},
                   {"domainname", kGuestDomainName}}),
         "uname reports a fixed identity, not the host's");
  // Realtime, the monotonic clocks, boot time and process CPU time, which a
  // sleep advances except CPU time; coarse and thread clocks stay unknown.
  const auto clock = [](int ID, std::int64_t Seconds) {
    return Json({{"id", ID}, {"seconds", Seconds}, {"nanoseconds", 0}});
  };
  expect(
      Options.at("linux_time") ==
          Json({{"clocks",
                 {clock(0, kGuestUnixTime), clock(1, kGuestUptimeSeconds),
                  clock(2, kGuestCPUTimeSeconds), clock(4, kGuestUptimeSeconds),
                  clock(7, kGuestUptimeSeconds)}},
                {"timezone",
                 {{"minutes_west", kGuestMinutesWest}, {"dst_time", 0}}},
                {"advance_on_idle", true}}),
      "clocks start fixed and advance by sleeps");
  Json Later = Json::object();
  neverd::worker::declareLinuxGuest(Later, std::nullopt, 1234567890, "static",
                                    Read);
  expect(Later.at("linux_time").at("clocks")[0] == clock(0, 1234567890),
         "a requested Unix time starts realtime");

  // A static program needs nothing from the root.
  Json Static = Json::object();
  expect(Declare("static", Static).empty() && paths(Static).empty(),
         "a static program declares no files");

  // A library the root lacks, or a link loop, is refused by name.
  Json Refused = Json::object();
  expect(Declare("missing", Refused).find("libnope.so.1") != std::string::npos,
         "a missing library is named");
  expect(Declare("looping", Refused).find("libloop.so.1") != std::string::npos,
         "a link loop ends the search");

  // The program names its interpreter and any library path, so neither is
  // read unless it is directly in a library directory, and the interpreter
  // must be an ELF file of the program's architecture.
  for (const char *Program : {"private interpreter", "climbing interpreter",
                              "private library", "climbing library"}) {
    const auto Problem = Declare(Program, Refused);
    expect(Problem.find("is not in a directory") != std::string::npos &&
               Problem.find("/usr/lib64") != std::string::npos,
           std::string(Program) +
               " is refused with the directories: " + Problem);
  }
  expect(!Opened.contains(R.Path / "home/user/private.so"),
         "a file outside the library directories is never read");
  expect(Declare("text interpreter", Refused).find("not an x86_64 ELF") !=
             std::string::npos,
         "an interpreter that is no ELF file is refused");
  expect(Declare("x86 interpreter", Refused).find("not an x86_64 ELF") !=
             std::string::npos,
         "another architecture's interpreter is refused");
  Json ByPath = Json::object();
  expect(Declare("library path", ByPath).empty() &&
             paths(ByPath).back() == "/usr/lib64/libz.so.1",
         "a library named by a path in a library directory is supplied");

  // The interpreter, every library and standard input share the engine's
  // file catalogue, paths and terminators included, and a library past it is
  // refused before it is read.
  const std::uint64_t Fixed =
      std::string("hi").size() +
      std::string("/lib64/ld-linux-x86-64.so.2").size() + 1 +
      std::string("interpreter").size() +
      std::string("/usr/lib64/libedge.so.1").size() + 1;
  fs::resize_file(R.Path / "usr/lib64/libedge.so.1",
                  kMaxLinuxFileBytes - Fixed);
  Json Edge = Json::object();
  expect(Declare("edge", Edge).empty() && paths(Edge).size() == 2,
         "libraries that fill the catalogue exactly are supplied");
  fs::resize_file(R.Path / "usr/lib64/libedge.so.1",
                  kMaxLinuxFileBytes - Fixed + 1);
  Opened.clear();
  expect(Declare("edge", Refused).find(std::to_string(kMaxLinuxFileBytes)) !=
             std::string::npos,
         "a library one byte past the catalogue is refused");
  expect(!Opened.contains(R.Path / "usr/lib64/libedge.so.1"),
         "a library past the catalogue is refused before it is read");

  // Only the architectures with library directories have libraries.
  expect(Declare("riscv", Refused).find("x86_64, aarch64") != std::string::npos,
         "an architecture without library directories is refused by name");

  // Without a configured root, only a program of the host's own
  // architecture on a Linux host has one.
  setRoot(nullptr);
  expect(Declare("foreign", Refused).find("NEVERD_LINUX_LIBRARY_ROOT") !=
             std::string::npos,
         "another architecture needs a configured root");

  // An engine without dependency reports runs static programs only.
  Json Unread = Json::object();
  neverd::worker::declareLinuxGuest(Unread, std::nullopt, kGuestUnixTime,
                                    "program", {});
  expect(paths(Unread).empty() &&
             !Unread.at("linux_files").contains("stdin_hex"),
         "no reader declares no libraries and no input without one");

  if (Failures)
    return 1;
  std::cout << "Linux guest tests passed\n";
  return 0;
}
#endif
