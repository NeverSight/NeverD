//===- LinuxGuest.cpp - What a worker's Linux guest starts with -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares the environment `printf input | guest` gives a Linux guest run
/// from /: its standard streams are pipes, stdin holding the input and then
/// end of file;
/// its signals have their default dispositions; its clocks stand still while
/// it computes and advance by its sleeps without waiting; the kernel has no
/// rseq, as one built without CONFIG_RSEQ, and a fixed identity instead of the
/// host's. A
/// dynamically linked program runs its own interpreter over its own libraries,
/// supplied from a library root the worker is configured with, never from a
/// path a request names. The program names them, so only an ELF file of its
/// own architecture directly in one of the root's library directories is
/// supplied, and none larger than the engine's file catalogue holds is read:
/// a program cannot name any other host file for the guest to open. The engine
/// reads no host file beyond the program, and every other open is ENOENT.
///
//===----------------------------------------------------------------------===//

#include "LinuxGuest.h"

#include "ResourceLimits.h"

#include "neverd/emulation/Limits.h"
#include "neverd/emulation/ProcessReportFields.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <set>
#include <system_error>
#include <utility>
#include <vector>

namespace neverd::worker {
namespace {
namespace fs = std::filesystem;
namespace field = emulation::process_report;
using namespace limits::worker;
using limits::emulation::kMaxLinuxFileBytes;
using transport::Error;

struct LibraryDirectory {
  std::string_view Architecture, Path;
};
constexpr LibraryDirectory LibraryDirectories[] = {
#define NEVERD_LINUX_LIBRARY_DIRECTORY(Architecture, Path) {Architecture, Path},
#include "LinuxLibraryDirectories.def"
#undef NEVERD_LINUX_LIBRARY_DIRECTORY
};

// Linux's clock IDs, as a guest names them on every architecture.
enum ClockID : int {
  Realtime = 0,
  Monotonic = 1,
  ProcessCPUTime = 2,
  MonotonicRaw = 4,
  BootTime = 7
};

#if defined(__linux__) && defined(__x86_64__)
constexpr std::string_view HostArchitecture = "x86_64";
#elif defined(__linux__) && defined(__aarch64__)
constexpr std::string_view HostArchitecture = "aarch64";
#else
constexpr std::string_view HostArchitecture;
#endif

Json epoch() { return {{field::Seconds, 0}, {field::Nanoseconds, 0}}; }

Json pipe(std::uint64_t Inode) {
  return {{field::FileDevice, kGuestPipeDevice},
          {field::FileInode, Inode},
          {field::FileMode, kGuestPipeMode},
          {field::FileLinkCount, 1},
          {field::FileUID, kGuestIdentity},
          {field::FileGID, kGuestIdentity},
          {field::Size, 0},
          {field::FileBlockSize, kGuestPipeBlockSize},
          {field::FileBlocks, 0},
          {field::FileAccessTime, epoch()},
          {field::FileModificationTime, epoch()},
          {field::FileChangeTime, epoch()}};
}

// The host file the guest path Guest names under Root, resolving symbolic
// links as the guest sees them: an absolute target from Root, a relative one
// from the link's directory. None unless it ends at a regular file.
std::optional<fs::path> underRoot(const fs::path &Root,
                                  std::string_view Guest) {
  std::vector<std::string> Pending;
  const auto Push = [&Pending](std::string_view Text) {
    std::vector<std::string> Parts;
    for (std::size_t Start = 0; Start <= Text.size();) {
      auto End = Text.find('/', Start);
      if (End == std::string_view::npos)
        End = Text.size();
      if (End > Start)
        Parts.emplace_back(Text.substr(Start, End - Start));
      Start = End + 1;
    }
    Pending.insert(Pending.end(), Parts.rbegin(), Parts.rend());
  };
  const auto Host = [&Root](const std::vector<std::string> &Parts) {
    fs::path Path = Root;
    for (const auto &Part : Parts)
      Path /= Part;
    return Path;
  };
  Push(Guest);
  std::vector<std::string> Resolved;
  unsigned Links = 0;
  while (!Pending.empty()) {
    std::string Part = std::move(Pending.back());
    Pending.pop_back();
    if (Part == ".")
      continue;
    if (Part == "..") {
      if (!Resolved.empty())
        Resolved.pop_back();
      continue;
    }
    Resolved.push_back(std::move(Part));
    std::error_code Problem;
    const auto Path = Host(Resolved);
    const auto Status = fs::symlink_status(Path, Problem);
    if (Problem || !fs::exists(Status))
      return std::nullopt;
    if (!fs::is_symlink(Status))
      continue;
    if (++Links > kGuestLibraryLinkLimit)
      return std::nullopt;
    const auto Target = fs::read_symlink(Path, Problem).generic_string();
    if (Problem)
      return std::nullopt;
    Resolved.pop_back();
    if (!Target.empty() && Target.front() == '/')
      Resolved.clear();
    Push(Target);
  }
  std::error_code Problem;
  auto Path = Host(Resolved);
  if (!fs::is_regular_file(Path, Problem))
    return std::nullopt;
  return Path;
}

// Whether Guest names a file directly in one of Architecture's library
// directories, as the program spells it: a path that leaves them, even one
// that comes back, does not.
bool inLibraryDirectory(std::string_view Guest, std::string_view Architecture) {
  const auto Slash = Guest.rfind('/');
  if (Slash == std::string_view::npos)
    return false;
  const auto Name = Guest.substr(Slash + 1);
  if (Name.empty() || Name == "." || Name == "..")
    return false;
  for (const auto &Directory : LibraryDirectories)
    if (Directory.Architecture == Architecture &&
        Directory.Path == Guest.substr(0, Slash))
      return true;
  return false;
}

// The library directories of Architecture, or the architectures that have
// any when Architecture is empty, as a list for a message.
std::string listOf(std::string_view Architecture) {
  std::vector<std::string_view> Items;
  for (const auto &Directory : LibraryDirectories) {
    if (!Architecture.empty() && Directory.Architecture != Architecture)
      continue;
    const auto Item =
        Architecture.empty() ? Directory.Architecture : Directory.Path;
    if (std::find(Items.begin(), Items.end(), Item) == Items.end())
      Items.push_back(Item);
  }
  std::string List;
  for (const auto Item : Items)
    List += (List.empty() ? "" : ", ") + std::string(Item);
  return List;
}

// The guest's files, read under the library root within the bytes the
// engine's file catalogue holds. Standard input shares those bytes.
class Catalogue {
public:
  explicit Catalogue(std::uint64_t InputBytes) : Bytes(InputBytes) {}

  // The size of Host, which the catalogue has room for at the guest path
  // Guest; a file it has no room for is refused before it is read.
  std::uint64_t room(const std::string &Guest, const fs::path &Host) const {
    std::error_code Problem;
    const std::uint64_t Length = fs::file_size(Host, Problem);
    if (Problem)
      throw Error("unsupported",
                  "Could not read " + Guest + " under the Linux library root");
    const std::uint64_t Cost = Guest.size() + 1;
    if (Bytes > kMaxLinuxFileBytes || Cost > kMaxLinuxFileBytes - Bytes ||
        Length > kMaxLinuxFileBytes - Bytes - Cost)
      throw Error("resource_limit",
                  "The interpreter, libraries and standard input of the "
                  "program need more than the " +
                      std::to_string(kMaxLinuxFileBytes) +
                      " bytes an emulated process's files may hold; " + Guest +
                      " alone is " + std::to_string(Length) + " bytes");
    return Length;
  }

  // Adds the Length bytes of Host, which room measured, at the guest path
  // Guest with a status that does not depend on the host's file system.
  void add(const std::string &Guest, const fs::path &Host,
           std::uint64_t Length) {
    std::error_code Problem;
    const auto Permissions = fs::status(Host, Problem).permissions();
    std::string Content(Length, '\0');
    std::ifstream In(Host, std::ios::binary);
    if (Problem ||
        !In.read(Content.data(), static_cast<std::streamsize>(Content.size())))
      throw Error("unsupported",
                  "Could not read " + Guest + " under the Linux library root");
    Bytes += Guest.size() + 1 + Length;
    Files.push_back(
        {{field::Path, Guest},
         {field::Bytes, hexOf(Content)},
         {field::FileMetadata,
          {{field::FileDevice, kGuestLibraryDevice},
           {field::FileInode, Inode++},
           {field::FileMode,
            kGuestRegularFile | (static_cast<std::uint32_t>(Permissions) &
                                 kGuestPermissionBits)},
           {field::FileLinkCount, 1},
           {field::FileUID, 0},
           {field::FileGID, 0},
           {field::Size, Length},
           {field::FileBlockSize, kGuestLibraryBlockSize},
           {field::FileBlocks,
            (Length + kGuestLibraryStatBlock - 1) / kGuestLibraryStatBlock},
           {field::FileAccessTime, epoch()},
           {field::FileModificationTime, epoch()},
           {field::FileChangeTime, epoch()}}}});
  }

  Json take() { return std::move(Files); }

private:
  Json Files = Json::array();
  std::uint64_t Inode = kGuestLibraryFirstInode;
  std::uint64_t Bytes;
};

// The interpreter Program names and every library it needs, transitively, in
// the order the interpreter loads them, within a catalogue that also holds
// InputBytes of standard input; nothing for a static program.
Json libraries(const fs::path &Program, const DependencyReader &Read,
               std::uint64_t InputBytes) {
  // An engine that cannot report dependencies runs only static programs.
  if (!Read)
    return Json::array();
  const Json Report = Read(Program);
  const auto &Interpreter = Report.at(field::Interpreter);
  if (Interpreter.is_null())
    return Json::array();
  const auto Architecture = Report.at(field::Architecture).get<std::string>();
  if (listOf(Architecture).empty())
    throw Error("unsupported", "Linux libraries are supplied for " +
                                   listOf({}) +
                                   " programs; this dynamically linked "
                                   "program is " +
                                   Architecture);
  const auto Root = linuxLibraryRoot(Architecture);
  if (!Root)
    throw Error("unsupported",
                "A dynamically linked " + Architecture +
                    " program needs a Linux library root that holds its "
                    "interpreter and libraries; set NEVERD_LINUX_LIBRARY_ROOT");
  const auto Where = " under the Linux library root " + Root->string();
  // The program names its interpreter, and any library it names by path, so
  // each must be in a library directory before anything under it is read.
  const auto Outside = [&](const std::string &What) {
    return Error("unsupported", What + " is not in a directory Linux " +
                                    Architecture +
                                    " libraries are supplied "
                                    "from: " +
                                    listOf(Architecture));
  };
  const auto Path = Interpreter.get<std::string>();
  if (!inLibraryDirectory(Path, Architecture))
    throw Outside("The interpreter " + Path);
  const auto Host = underRoot(*Root, Path);
  if (!Host)
    throw Error("unsupported", "The interpreter " + Path + " is not" + Where);
  Catalogue Files(InputBytes);
  const auto Length = Files.room(Path, *Host);
  bool Native = false;
  try {
    Native = Read(*Host).at(field::Architecture) == Architecture;
  } catch (const Error &) {
  }
  if (!Native)
    throw Error("unsupported", "The interpreter " + Path + Where +
                                   " is not an " + Architecture + " ELF file");
  Files.add(Path, *Host, Length);
  // The interpreter answers to its own file name, which the C library needs.
  std::set<std::string> Seen{fs::path(Path).filename().string()};
  std::deque<std::string> Pending;
  for (const auto &Name : Report.at(field::Needed))
    Pending.push_back(Name.get<std::string>());
  while (!Pending.empty()) {
    const std::string Name = std::move(Pending.front());
    Pending.pop_front();
    if (!Seen.insert(Name).second)
      continue;
    // A name with a slash is a path the interpreter opens as it stands.
    std::vector<std::string> Candidates;
    if (Name.find('/') != std::string::npos) {
      if (Name.front() != '/')
        throw Error("unsupported", "The library path " + Name +
                                       " is relative to a working directory "
                                       "the guest does not have");
      if (!inLibraryDirectory(Name, Architecture))
        throw Outside("The library path " + Name);
      Candidates.push_back(Name);
    } else {
      for (const auto &Directory : LibraryDirectories)
        if (Directory.Architecture == Architecture)
          Candidates.push_back(std::string(Directory.Path) + "/" + Name);
    }
    bool Found = false;
    for (const auto &Guest : Candidates) {
      const auto File = underRoot(*Root, Guest);
      if (!File)
        continue;
      // Even a file the interpreter would pass over must fit before it is
      // read, since which one it takes depends on what is in it.
      const auto Size = Files.room(Guest, *File);
      // Another architecture's library, or a file that is no ELF at all, is
      // passed over as the interpreter passes it over.
      Json Dependencies;
      try {
        Dependencies = Read(*File);
      } catch (const Error &) {
        continue;
      }
      if (Dependencies.at(field::Architecture) != Architecture)
        continue;
      Files.add(Guest, *File, Size);
      for (const auto &Next : Dependencies.at(field::Needed))
        Pending.push_back(Next.get<std::string>());
      Found = true;
      break;
    }
    if (!Found)
      throw Error("unsupported",
                  "The library " + Name + " the program needs is not" + Where);
  }
  return Files.take();
}
} // namespace

std::string hexOf(std::string_view Bytes) {
  static constexpr char Digits[] = "0123456789abcdef";
  std::string Hex;
  Hex.reserve(Bytes.size() * 2);
  for (unsigned char Byte : Bytes) {
    Hex += Digits[Byte >> 4];
    Hex += Digits[Byte & 15];
  }
  return Hex;
}

std::optional<fs::path> linuxLibraryRoot(std::string_view Architecture) {
  if (const char *Root = std::getenv("NEVERD_LINUX_LIBRARY_ROOT");
      Root && *Root)
    return fs::path(Root);
  if (!HostArchitecture.empty() && Architecture == HostArchitecture)
    return fs::path("/");
  return std::nullopt;
}

void declareLinuxGuest(Json &Options,
                       const std::optional<std::string> &InputHex,
                       std::int64_t UnixTime, const fs::path &Program,
                       const DependencyReader &Read) {
  Json Files{{field::Files,
              libraries(Program, Read, InputHex ? InputHex->size() / 2 : 0)},
             {field::StreamMetadata,
              {{field::StreamInput, pipe(kGuestPipeFirstInode)},
               {field::StreamOutput, pipe(kGuestPipeFirstInode + 1)},
               {field::StreamError, pipe(kGuestPipeFirstInode + 2)}}}};
  Files[field::LinuxWorkingDirectory] = kGuestWorkingDirectory;
  if (InputHex)
    Files[field::StandardInput] = *InputHex;
  Options[field::LinuxFiles] = std::move(Files);
  Json Actions = Json::array();
  for (int Signal = 1; Signal <= kGuestSignalCount; ++Signal)
    Actions.push_back({{field::SignalNumber, Signal},
                       {field::SignalHandler, 0},
                       {field::SignalFlags, 0},
                       {field::SignalRestorer, 0},
                       {field::SignalMask, 0}});
  Options[field::LinuxSignals] = {{field::SignalActions, std::move(Actions)},
                                  {field::SignalInitialMask, 0},
                                  {field::SignalAlternateStackDisabled, true}};
  // Idle advancement moves realtime, the monotonic clocks and boot time on
  // from where they start, and keeps process CPU time; the engine admits no
  // other clock beside it, so the coarse and thread clocks stay unknown and
  // stop a guest that reads them.
  Json Clocks = Json::array();
  for (const auto &[ID, Seconds] :
       {std::pair{Realtime, UnixTime},
        std::pair{Monotonic, kGuestUptimeSeconds},
        std::pair{ProcessCPUTime, kGuestCPUTimeSeconds},
        std::pair{MonotonicRaw, kGuestUptimeSeconds},
        std::pair{BootTime, kGuestUptimeSeconds}})
    Clocks.push_back({{field::ClockID, ID},
                      {field::Seconds, Seconds},
                      {field::Nanoseconds, 0}});
  Options[field::LinuxTime] = {
      {field::Clocks, std::move(Clocks)},
      {field::Timezone,
       {{field::MinutesWest, kGuestMinutesWest}, {field::DSTTime, 0}}},
      {field::AdvanceOnIdle, true}};
  Options[field::LinuxKernel] = {
      {field::UnavailableSyscalls, {"rseq"}},
      {field::KernelIdentity,
       {{field::KernelNodeName, kGuestNodeName},
        {field::KernelRelease, kGuestKernelRelease},
        {field::KernelVersion, kGuestKernelVersion},
        {field::KernelDomainName, kGuestDomainName}}}};
}
} // namespace neverd::worker
