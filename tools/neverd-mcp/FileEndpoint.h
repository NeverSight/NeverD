//===- FileEndpoint.h - Local file engine rendezvous ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Native local stream sockets and short-lived startup/retirement exclusion.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_MCP_FILEENDPOINT_H
#define NEVERD_TOOLS_NEVERD_MCP_FILEENDPOINT_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#else
#include <poll.h>
#endif

namespace neverd::binmcp::local {
#ifdef _WIN32
using Handle = SOCKET;
using Event = WSAPOLLFD;
inline constexpr Handle Invalid = INVALID_SOCKET;
#else
using Handle = int;
using Event = pollfd;
inline constexpr Handle Invalid = -1;
#endif

class Socket {
public:
  explicit Socket(Handle Value = Invalid) : FD(Value) {}
  ~Socket();
  Socket(const Socket &) = delete;
  Socket &operator=(const Socket &) = delete;
  Socket(Socket &&Other) noexcept;
  Socket &operator=(Socket &&Other) noexcept;
  explicit operator bool() const { return FD != Invalid; }
  Event event() const;
  Socket acceptClient() const;
  bool read(void *Data, std::size_t Size) const;
  bool write(const void *Data, std::size_t Size) const;
  bool writeFrame(const unsigned char (&Header)[4],
                  const std::string &Body) const;

private:
  Handle FD;
};

int wait(std::vector<Event> &Events, int Milliseconds);
std::uint64_t processId();

struct Endpoint {
  explicit Endpoint(const std::filesystem::path &File,
                    std::chrono::seconds Idle);
  std::filesystem::path Input, Executable, Directory, Address;
  std::string Identity;
  std::chrono::seconds Idle;

  void checkInput() const;
  Socket connectOrLaunch() const;
  Socket listen() const;
  void removeSocket() const;

private:
  std::string Generation;
};

/// Held only while publishing a listener or retiring an empty listener.
/// Neither running an analysis nor waiting for a result holds this lock.
class Gate {
public:
  explicit Gate(const Endpoint &Target);
  ~Gate();
  Gate(const Gate &) = delete;
  Gate &operator=(const Gate &) = delete;

private:
#ifdef _WIN32
  HANDLE Mutex;
#else
  int Directory;
#endif
};
} // namespace neverd::binmcp::local
#endif // NEVERD_TOOLS_NEVERD_MCP_FILEENDPOINT_H
