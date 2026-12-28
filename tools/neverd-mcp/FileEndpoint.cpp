//===- FileEndpoint.cpp - Native file rendezvous -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Publish one local socket per input generation and installation. An engine
/// is another invocation of this executable, never a shell or a TCP service.
//===----------------------------------------------------------------------===//

#include "FileEndpoint.h"

#include "ResourceLimits.h"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <afunix.h>
#include <shlobj.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
extern char **environ;
#endif

namespace neverd::binmcp::local {
namespace {
namespace fs = std::filesystem;
using namespace std::chrono;
using namespace neverd::limits::mcp;

std::string utf8(const fs::path &Path) {
  const auto Bytes = Path.u8string();
  return {Bytes.begin(), Bytes.end()};
}

#ifdef _WIN32
int socketError() { return WSAGetLastError(); }
bool interrupted() { return socketError() == WSAEINTR; }
bool absent(int Error) {
  return Error == WSAECONNREFUSED || Error == ERROR_FILE_NOT_FOUND;
}

struct NativeHandle {
  HANDLE Value;
  ~NativeHandle() {
    if (Value != INVALID_HANDLE_VALUE && Value)
      CloseHandle(Value);
  }
};

fs::path program() {
  std::wstring Path(kMainSizeLimit, L'\0');
  const auto Size = GetModuleFileNameW(nullptr, Path.data(), Path.size());
  if (!Size || Size >= Path.size())
    throw std::runtime_error("Cannot locate the running MCP executable");
  Path.resize(Size);
  return fs::canonical(Path);
}

fs::path userDirectory() {
  WSADATA Data;
  if (WSAStartup(MAKEWORD(2, 2), &Data) != 0)
    throw std::runtime_error("Cannot initialize local sockets");
  // Use the user's profile ACL, never a possibly shared TEMP directory.
  PWSTR Base = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &Base)))
    throw std::runtime_error("Cannot locate the local user profile");
  DWORD Session = 0;
  ProcessIdToSessionId(GetCurrentProcessId(), &Session);
  auto Dir = fs::path(Base) / (L"ND-MCP-" + std::to_wstring(Session));
  CoTaskMemFree(Base);
  fs::create_directory(Dir);
  auto Attr = GetFileAttributesW(Dir.c_str());
  if (Attr == INVALID_FILE_ATTRIBUTES || (Attr & FILE_ATTRIBUTE_REPARSE_POINT))
    throw std::runtime_error("Invalid MCP runtime directory");
  return Dir;
}

std::string generation(const fs::path &Path) {
  NativeHandle File{
      CreateFileW(Path.c_str(), GENERIC_READ,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
  BY_HANDLE_FILE_INFORMATION Info{};
  FILE_BASIC_INFO Times{};
  if (File.Value == INVALID_HANDLE_VALUE ||
      !GetFileInformationByHandle(File.Value, &Info) ||
      !GetFileInformationByHandleEx(File.Value, FileBasicInfo, &Times,
                                    sizeof(Times)))
    throw std::runtime_error("Cannot identify file for shared analysis");
  return std::to_string(Info.dwVolumeSerialNumber) + ":" +
         std::to_string(Info.nFileIndexHigh) + ":" +
         std::to_string(Info.nFileIndexLow) + ":" +
         std::to_string(Info.nFileSizeHigh) + ":" +
         std::to_string(Info.nFileSizeLow) + ":" +
         std::to_string(Times.LastWriteTime.QuadPart) + ":" +
         std::to_string(Times.ChangeTime.QuadPart);
}

void launch(const Endpoint &Target) {
  std::wstring Args = L"\"" + Target.Executable.native() +
                      L"\" --engine-host --engine-idle-seconds " +
                      std::to_wstring(Target.Idle.count()) + L" --file \"" +
                      Target.Input.native() + L"\"";
  STARTUPINFOW Startup{};
  Startup.cb = sizeof(Startup);
  PROCESS_INFORMATION Child{};
  if (!CreateProcessW(Target.Executable.c_str(), Args.data(), nullptr, nullptr,
                      FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP,
                      nullptr, nullptr, &Startup, &Child))
    throw std::system_error(GetLastError(), std::system_category(),
                            "Starting file engine");
  CloseHandle(Child.hThread);
  CloseHandle(Child.hProcess);
}
#else
int socketError() { return errno; }
bool interrupted() { return errno == EINTR; }
bool absent(int Error) { return Error == ENOENT || Error == ECONNREFUSED; }

fs::path program() {
#ifdef __APPLE__
  std::uint32_t Size = 0;
  _NSGetExecutablePath(nullptr, &Size);
  std::string Path(Size, '\0');
  if (_NSGetExecutablePath(Path.data(), &Size) != 0)
    throw std::runtime_error("Cannot locate the running MCP executable");
  return fs::canonical(Path.c_str());
#else
  return fs::canonical("/proc/self/exe");
#endif
}

fs::path userDirectory() {
  const auto Dir =
      fs::path("/tmp") / ("neverd-mcp-" + std::to_string(geteuid()));
  if (mkdir(Dir.c_str(), 0700) < 0 && errno != EEXIST)
    throw std::system_error(errno, std::generic_category(),
                            "Creating MCP runtime directory");
  struct stat Info{};
  if (lstat(Dir.c_str(), &Info) || !S_ISDIR(Info.st_mode) ||
      Info.st_uid != geteuid() || (Info.st_mode & 0077))
    throw std::runtime_error(
        "MCP runtime directory must be private to the current user");
  return Dir;
}

std::string generation(const fs::path &Path) {
  struct stat Info{};
  if (stat(Path.c_str(), &Info) || !S_ISREG(Info.st_mode) ||
      access(Path.c_str(), R_OK))
    throw std::runtime_error("Cannot identify file for shared analysis");
#ifdef __APPLE__
  const auto Changed = Info.st_ctimespec, Written = Info.st_mtimespec;
#else
  const auto Changed = Info.st_ctim, Written = Info.st_mtim;
#endif
  return std::to_string(Info.st_dev) + ":" + std::to_string(Info.st_ino) + ":" +
         std::to_string(Info.st_size) + ":" + std::to_string(Changed.tv_sec) +
         ":" + std::to_string(Changed.tv_nsec) + ":" +
         std::to_string(Written.tv_sec) + ":" + std::to_string(Written.tv_nsec);
}

void launch(const Endpoint &Target) {
  // No inherited client pipes: the first launcher can exit at any time.
  posix_spawn_file_actions_t Actions;
  posix_spawnattr_t Attributes;
  auto check = [](int Status) {
    if (Status)
      throw std::system_error(Status, std::generic_category(),
                              "Starting file engine");
  };
  check(posix_spawn_file_actions_init(&Actions));
  check(posix_spawnattr_init(&Attributes));
  struct Cleanup {
    posix_spawn_file_actions_t &Actions;
    posix_spawnattr_t &Attributes;
    ~Cleanup() {
      posix_spawn_file_actions_destroy(&Actions);
      posix_spawnattr_destroy(&Attributes);
    }
  } Guard{Actions, Attributes};
  for (int FD : {0, 1, 2})
    check(posix_spawn_file_actions_addopen(&Actions, FD, "/dev/null",
                                           FD == 0 ? O_RDONLY : O_WRONLY, 0));
  short Flags = POSIX_SPAWN_SETPGROUP;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
  Flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#elif defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 34)
  check(posix_spawn_file_actions_addclosefrom_np(&Actions, 3));
#endif
#endif
  check(posix_spawnattr_setflags(&Attributes, Flags));
  check(posix_spawnattr_setpgroup(&Attributes, 0));
  std::string Args[] = {Target.Executable.native(),
                        "--engine-host",
                        "--engine-idle-seconds",
                        std::to_string(Target.Idle.count()),
                        "--file",
                        Target.Input.native()};
  std::vector<char *> Argv;
  for (auto &Arg : Args)
    Argv.push_back(Arg.data());
  Argv.push_back(nullptr);
  pid_t Child;
  // A frontend can outlive several idle/restart cycles.
  std::signal(SIGCHLD, SIG_IGN);
  check(posix_spawn(&Child, Target.Executable.c_str(), &Actions, &Attributes,
                    Argv.data(), environ));
}
#endif

sockaddr_un address(const fs::path &Path) {
  sockaddr_un Native{};
  Native.sun_family = AF_UNIX;
  const auto Name = utf8(Path);
  if (Name.size() >= sizeof(Native.sun_path))
    throw std::runtime_error(
        "MCP local socket path is too long; use --no-share");
  std::memcpy(Native.sun_path, Name.c_str(), Name.size() + 1);
  return Native;
}

Handle stream() {
  const auto FD = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (FD == Invalid)
    throw std::system_error(socketError(), std::system_category(),
                            "Local MCP sockets unavailable; use --no-share");
#ifndef _WIN32
  fcntl(FD, F_SETFD, FD_CLOEXEC);
#endif
  return FD;
}
} // namespace

std::uint64_t processId() {
#ifdef _WIN32
  return GetCurrentProcessId();
#else
  return getpid();
#endif
}

Socket::~Socket() {
  if (FD == Invalid)
    return;
#ifdef _WIN32
  closesocket(FD);
#else
  close(FD);
#endif
}

Socket::Socket(Socket &&Other) noexcept
    : FD(std::exchange(Other.FD, Invalid)) {}
Socket &Socket::operator=(Socket &&Other) noexcept {
  std::swap(FD, Other.FD);
  return *this;
}

Event Socket::event() const { return {FD, POLLIN, 0}; }

Socket Socket::acceptClient() const {
  auto Peer = ::accept(FD, nullptr, nullptr);
  if (Peer == Invalid)
    throw std::system_error(socketError(), std::system_category(),
                            "Accepting local MCP client");
  Socket Client(Peer);
#ifdef _WIN32
  DWORD Timeout = kEngineTransferSeconds * 1000;
#else
  timeval Timeout{kEngineTransferSeconds, 0};
#endif
  for (int Option : {SO_RCVTIMEO, SO_SNDTIMEO})
    if (setsockopt(Peer, SOL_SOCKET, Option,
                   reinterpret_cast<const char *>(&Timeout),
                   sizeof(Timeout)) != 0)
      throw std::system_error(socketError(), std::system_category(),
                              "Configuring local MCP client");
  return Client;
}

bool Socket::read(void *Buffer, std::size_t Size) const {
  auto *Into = static_cast<char *>(Buffer);
  while (Size) {
    const auto N = recv(FD, Into, static_cast<int>(Size), 0);
    if (N < 0 && interrupted())
      continue;
    if (N <= 0)
      return false;
    Into += N;
    Size -= N;
  }
  return true;
}

bool Socket::write(const void *Buffer, std::size_t Size) const {
  auto *From = static_cast<const char *>(Buffer);
  while (Size) {
    const auto N = send(FD, From, static_cast<int>(Size), 0);
    if (N < 0 && interrupted())
      continue;
    if (N <= 0)
      return false;
    From += N;
    Size -= N;
  }
  return true;
}

bool Socket::writeFrame(const unsigned char (&Header)[4],
                        const std::string &Body) const {
#ifdef _WIN32
  return write(Header, sizeof(Header)) && write(Body.data(), Body.size());
#else
  // Publish the length and payload together without copying a shared reply
  // or waking a reader for the length alone. Resume a short write in place.
  iovec Parts[] = {{const_cast<unsigned char *>(Header), sizeof(Header)},
                   {const_cast<char *>(Body.data()), Body.size()}};
  ssize_t Sent;
  do {
    Sent = writev(FD, Parts, 2);
  } while (Sent < 0 && interrupted());
  if (Sent <= 0)
    return false;
  const auto N = static_cast<std::size_t>(Sent);
  if (N < sizeof(Header))
    return write(Header + N, sizeof(Header) - N) &&
           write(Body.data(), Body.size());
  const auto Offset = N - sizeof(Header);
  return write(Body.data() + Offset, Body.size() - Offset);
#endif
}

int wait(std::vector<Event> &Events, int Milliseconds) {
#ifdef _WIN32
  int Ready =
      WSAPoll(Events.data(), static_cast<ULONG>(Events.size()), Milliseconds);
#else
  int Ready = poll(Events.data(), Events.size(), Milliseconds);
#endif
  if (Ready < 0) {
    if (interrupted())
      return 0;
    throw std::system_error(socketError(), std::system_category(),
                            "Waiting for MCP clients");
  }
  return Ready;
}

Gate::Gate(const Endpoint &Target) {
#ifdef _WIN32
  const auto Name = L"Local\\NeverD.MCP." + Target.Address.filename().wstring();
  Mutex = CreateMutexW(nullptr, FALSE, Name.c_str());
  if (!Mutex)
    throw std::system_error(GetLastError(), std::system_category(),
                            "Creating MCP launch lock");
  auto Status = WaitForSingleObject(Mutex, INFINITE);
  if (Status != WAIT_OBJECT_0 && Status != WAIT_ABANDONED) {
    CloseHandle(Mutex);
    throw std::runtime_error("Cannot acquire MCP launch lock");
  }
#else
  Directory = open(Target.Directory.c_str(),
                   O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
  if (Directory < 0)
    throw std::system_error(errno, std::generic_category(),
                            "Opening MCP runtime directory");
  while (flock(Directory, LOCK_EX) < 0) {
    if (errno == EINTR)
      continue;
    const auto Error = errno;
    close(Directory);
    throw std::system_error(Error, std::generic_category(),
                            "Acquiring MCP launch lock");
  }
#endif
}

Gate::~Gate() {
#ifdef _WIN32
  ReleaseMutex(Mutex);
  CloseHandle(Mutex);
#else
  close(Directory);
#endif
}

Endpoint::Endpoint(const fs::path &File, seconds Idle)
    : Input(fs::canonical(File)), Executable(program()),
      Directory(userDirectory()), Idle(Idle) {
  if (!fs::is_regular_file(Input))
    throw std::runtime_error("--file must name an existing local input file");
  Generation = generation(Input);
  // The short hash only names a socket. The peers check the full identity
  // before opening or querying a file, including versions of both files.
  Identity = utf8(Input) + '\0' + Generation + '\0' + utf8(Executable) + '\0' +
             generation(Executable) + '\0' + std::to_string(Idle.count());
  std::uint64_t Name = 14695981039346656037ULL;
  for (unsigned char C : Identity)
    Name = (Name ^ C) * 1099511628211ULL;
  Address = Directory / std::to_string(Name);
  (void)address(Address);
}

void Endpoint::checkInput() const {
  if (Generation != generation(Input))
    throw std::runtime_error(
        "Analysis input changed; reopen this --file session");
}

Socket Endpoint::listen() const {
  const auto Native = address(Address);
  auto FD = stream();
  Socket Listener(FD);
  if (::bind(FD, reinterpret_cast<const sockaddr *>(&Native), sizeof(Native)) !=
          0 ||
      ::listen(FD, kEngineMaxClients) != 0)
    throw std::system_error(socketError(), std::system_category(),
                            "Starting local MCP listener");
  return Listener;
}

void Endpoint::removeSocket() const {
#ifdef _WIN32
  WIN32_FIND_DATAW Entry{};
  auto Found = FindFirstFileW(Address.c_str(), &Entry);
  if (Found == INVALID_HANDLE_VALUE) {
    if (GetLastError() == ERROR_FILE_NOT_FOUND)
      return;
    throw std::system_error(GetLastError(), std::system_category(),
                            "Checking MCP socket");
  }
  FindClose(Found);
  if (!(Entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
      Entry.dwReserved0 != IO_REPARSE_TAG_AF_UNIX)
    throw std::runtime_error("Unsafe MCP socket path");
  if (!DeleteFileW(Address.c_str()))
    throw std::system_error(GetLastError(), std::system_category(),
                            "Removing MCP socket");
#else
  struct stat Info{};
  if (lstat(Address.c_str(), &Info) == 0 &&
      (!S_ISSOCK(Info.st_mode) || Info.st_uid != geteuid()))
    throw std::runtime_error("Unsafe MCP socket path");
  fs::remove(Address);
#endif
}

Socket Endpoint::connectOrLaunch() const {
  const auto Native = address(Address);
  Gate Lock(*this);
  const auto Deadline = steady_clock::now() + seconds(kEngineStartupSeconds);
  bool Launched = false;
  for (;;) {
    auto FD = stream();
    Socket Client(FD);
    if (::connect(FD, reinterpret_cast<const sockaddr *>(&Native),
                  sizeof(Native)) == 0)
      return Client;
    const auto Error = socketError();
    if (!absent(Error)
#ifdef _WIN32
        && !(GetFileAttributesW(Address.c_str()) == INVALID_FILE_ATTRIBUTES &&
             GetLastError() == ERROR_FILE_NOT_FOUND)
#endif
    )
      throw std::system_error(Error, std::system_category(),
                              "Connecting to local MCP engine");
    if (!Launched) {
      // Only a refused/unbound socket can be stale. Never replace a live one.
      removeSocket();
      checkInput();
      launch(*this);
      Launched = true;
    } else if (steady_clock::now() >= Deadline)
      throw std::runtime_error("Local MCP engine did not start; use --no-share "
                               "for private analysis");
    std::this_thread::sleep_for(milliseconds(kEngineStartupPollMs));
  }
}
} // namespace neverd::binmcp::local
