//===- DesktopShutdown.h - Desktop signals and temporary files ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Turn termination signals into normal event-loop exits, and remove temporary
/// desktop resources whose owning process no longer exists.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_GUI_APP_DESKTOPSHUTDOWN_H
#define NEVERD_TOOLS_GUI_APP_DESKTOPSHUTDOWN_H

#include "neverd/support/NumericInput.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSocketNotifier>
#include <QString>
#include <QtGlobal>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>

#ifndef Q_OS_WIN
#include <cerrno>
#include <csignal>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace neverd::gui {

inline QString desktopTempTemplate(const QString &prefix) {
  return QDir::tempPath() + QLatin1Char('/') + prefix +
         QString::number(QCoreApplication::applicationPid()) +
         QStringLiteral("-XXXXXX");
}

class DesktopShutdown {
public:
  DesktopShutdown() {
#ifndef Q_OS_WIN
    if (writeFd() != -1 || ::pipe(Pipe) != 0)
      return;
    for (int fd : Pipe) {
      const int flags = ::fcntl(fd, F_GETFL);
      const int descriptorFlags = ::fcntl(fd, F_GETFD);
      if (flags < 0 || descriptorFlags < 0 ||
          ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
          ::fcntl(fd, F_SETFD, descriptorFlags | FD_CLOEXEC) < 0) {
        closePipe();
        return;
      }
    }
    writeFd() = Pipe[1];
    received() = 0;
    Notifier =
        std::make_unique<QSocketNotifier>(Pipe[0], QSocketNotifier::Read);
    const int readFd = Pipe[0];
    QObject::connect(
        Notifier.get(), &QSocketNotifier::activated, Notifier.get(), [readFd] {
          unsigned char bytes[16];
          while (::read(readFd, bytes, sizeof(bytes)) < 0 && errno == EINTR) {
          }
          const int signal = received();
          if (signal != 0) {
            // Exit unconditionally: a termination request must not
            // be blocked by an interactive close confirmation.
            QCoreApplication::exit(128 + signal);
          }
        });
    struct sigaction action{};
    action.sa_handler = &DesktopShutdown::handle;
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, SIGTERM);
    sigaddset(&action.sa_mask, SIGINT);
    action.sa_flags = SA_RESTART;
    for (int i = 0; i < 2; ++i) {
      if (::sigaction(handledSignals()[i], nullptr, &Previous[i]) != 0)
        continue;
      // Preserve signals ignored by the caller, as background jobs do.
      if (!(Previous[i].sa_flags & SA_SIGINFO) &&
          Previous[i].sa_handler == SIG_IGN)
        continue;
      Installed[i] = ::sigaction(handledSignals()[i], &action, nullptr) == 0;
    }
#endif
  }

  ~DesktopShutdown() {
#ifndef Q_OS_WIN
    if (Pipe[0] == -1)
      return;
    sigset_t blocked, previous;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGTERM);
    sigaddset(&blocked, SIGINT);
    const bool masked = ::pthread_sigmask(SIG_BLOCK, &blocked, &previous) == 0;
    for (int i = 0; i < 2; ++i)
      if (Installed[i])
        ::sigaction(handledSignals()[i], &Previous[i], nullptr);
    writeFd() = -1;
    Notifier.reset();
    closePipe();
    if (masked)
      ::pthread_sigmask(SIG_SETMASK, &previous, nullptr);
#endif
  }

  DesktopShutdown(const DesktopShutdown &) = delete;
  DesktopShutdown &operator=(const DesktopShutdown &) = delete;

private:
#ifndef Q_OS_WIN
  static const int *handledSignals() {
    static const int Values[2] = {SIGTERM, SIGINT};
    return Values;
  }
  static volatile std::sig_atomic_t &writeFd() {
    static volatile std::sig_atomic_t Value = -1;
    return Value;
  }
  static volatile std::sig_atomic_t &received() {
    static volatile std::sig_atomic_t Value = 0;
    return Value;
  }
  static void handle(int signal) {
    const int saved = errno;
    if (received() != 0) {
      // A second request forces termination if normal cleanup cannot finish.
      ::signal(signal, SIG_DFL);
      ::raise(signal);
    } else {
      received() = signal;
      const unsigned char byte = 1;
      const int fd = writeFd();
      if (fd >= 0) {
        [[maybe_unused]] const ssize_t written = ::write(fd, &byte, 1);
      }
    }
    errno = saved;
  }
  void closePipe() {
    for (int &fd : Pipe) {
      if (fd >= 0)
        ::close(fd);
      fd = -1;
    }
  }

  int Pipe[2] = {-1, -1};
  struct sigaction Previous[2]{};
  bool Installed[2] = {false, false};
  std::unique_ptr<QSocketNotifier> Notifier;
#endif
};

namespace desktop_cleanup {

#ifndef Q_OS_WIN
inline std::optional<pid_t> parsePid(std::string_view text) {
  if (text.empty())
    return std::nullopt;
  for (char c : text)
    if (c < '0' || c > '9')
      return std::nullopt;
  const auto value = neverd::parseUnsignedDecimalOrHex(text);
  if (!value || *value == 0 ||
      *value > static_cast<uint64_t>(std::numeric_limits<pid_t>::max()))
    return std::nullopt;
  return static_cast<pid_t>(*value);
}

inline bool processGone(pid_t pid) {
  return ::kill(pid, 0) != 0 && errno == ESRCH;
}

inline bool isAsciiAlnum(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9');
}

/// Parse <prefix><pid>-<six characters generated by QTemporaryDir>.
inline std::optional<pid_t> directoryOwner(std::string_view name) {
  for (std::string_view prefix : {std::string_view("NeverD-gui-")}) {
    if (!name.starts_with(prefix))
      continue;
    name.remove_prefix(prefix.size());
    constexpr size_t Suffix = 7;
    if (name.size() <= Suffix)
      return std::nullopt;
    const size_t separator = name.size() - Suffix;
    if (name[separator] != '-')
      return std::nullopt;
    for (char c : name.substr(separator + 1))
      if (!isAsciiAlnum(c))
        return std::nullopt;
    return parsePid(name.substr(0, separator));
  }
  return std::nullopt;
}

inline bool sessionDirectoryName(std::string_view name) {
  constexpr std::string_view Prefix = "neverd-session-";
  if (!name.starts_with(Prefix) || name.size() != Prefix.size() + 6)
    return false;
  for (char c : name.substr(Prefix.size()))
    if (!isAsciiAlnum(c))
      return false;
  return true;
}

inline std::optional<pid_t> sessionOwner(int directory, const char *name) {
  const int child = ::openat(directory, name,
                             O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (child < 0)
    return std::nullopt;
  struct stat parent{};
  std::optional<pid_t> result;
  if (::fstat(child, &parent) == 0 && parent.st_uid == ::geteuid()) {
    const int fd = ::openat(child, ".neverd-owner",
                            O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd >= 0) {
      struct stat info{};
      if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
          info.st_uid == ::geteuid()) {
        char buffer[32];
        const ssize_t count = ::read(fd, buffer, sizeof(buffer));
        if (count > 0 && count < static_cast<ssize_t>(sizeof(buffer)))
          result =
              parsePid(std::string_view(buffer, static_cast<size_t>(count)));
      }
      ::close(fd);
    }
  }
  ::close(child);
  return result;
}

inline std::optional<pid_t> instanceOwner(std::string_view name) {
  const size_t separator = name.find('-');
  if (separator == std::string_view::npos ||
      !parsePid(name.substr(separator + 1)))
    return std::nullopt;
  return parsePid(name.substr(0, separator));
}

inline bool harnessSocketName(std::string_view name) {
  constexpr std::string_view Prefix = "neverd-harness-";
  constexpr size_t HashLength = 24;
  if (!name.starts_with(Prefix) || name.size() != Prefix.size() + HashLength)
    return false;
  for (char c : name.substr(Prefix.size()))
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return false;
  return true;
}

inline bool removeContents(int directory, dev_t device) {
  const int copy = ::fcntl(directory, F_DUPFD_CLOEXEC, 0);
  if (copy < 0)
    return false;
  DIR *stream = ::fdopendir(copy);
  if (!stream) {
    ::close(copy);
    return false;
  }
  bool complete = true;
  const uid_t user = ::geteuid();
  while (dirent *entry = ::readdir(stream)) {
    const std::string_view name(entry->d_name);
    if (name == "." || name == "..")
      continue;
    struct stat info{};
    if (::fstatat(directory, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
      if (errno != ENOENT)
        complete = false;
      continue;
    }
    if (info.st_uid != user || info.st_dev != device) {
      complete = false;
      continue;
    }
    if (S_ISDIR(info.st_mode)) {
      const int child =
          ::openat(directory, entry->d_name,
                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (child < 0) {
        complete = false;
        continue;
      }
      struct stat opened{};
      const bool same = ::fstat(child, &opened) == 0 &&
                        opened.st_dev == info.st_dev &&
                        opened.st_ino == info.st_ino && opened.st_uid == user;
      const bool removed = same && removeContents(child, device);
      ::close(child);
      if (!removed || ::unlinkat(directory, entry->d_name, AT_REMOVEDIR) != 0)
        complete = false;
    } else if (::unlinkat(directory, entry->d_name, 0) != 0 &&
               errno != ENOENT) {
      complete = false;
    }
  }
  ::closedir(stream);
  return complete;
}

inline bool sameEntry(const struct stat &a, const struct stat &b) {
  return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_uid == b.st_uid;
}

inline bool socketRefused(const QString &path) {
  const QByteArray encoded = QFile::encodeName(path);
  sockaddr_un address{};
  if (encoded.size() >= static_cast<qsizetype>(sizeof(address.sun_path)))
    return false;
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, encoded.constData(),
              static_cast<size_t>(encoded.size()) + 1);
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return false;
  ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  const int flags = ::fcntl(fd, F_GETFL);
  if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    ::close(fd);
    return false;
  }
  const int result = ::connect(fd, reinterpret_cast<const sockaddr *>(&address),
                               sizeof(address));
  const bool refused = result != 0 && errno == ECONNREFUSED;
  ::close(fd);
  return refused;
}

#endif

} // namespace desktop_cleanup

/// Remove only recognized NeverD entries owned by this user. Legacy entries
/// without a recorded owner, live processes and symbolic links are preserved.
inline void removeStaleDesktopFiles(const QString &temporary = QDir::tempPath(),
                                    const QString &runtime = {}) {
#ifndef Q_OS_WIN
  using namespace desktop_cleanup;
  const uid_t user = ::geteuid();
  const auto openDirectory = [](const QString &path, bool noFollow) -> DIR * {
    const QByteArray encoded = QFile::encodeName(path);
    const int fd =
        ::open(encoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC |
                                        (noFollow ? O_NOFOLLOW : 0));
    if (fd < 0)
      return nullptr;
    DIR *stream = ::fdopendir(fd);
    if (!stream)
      ::close(fd);
    return stream;
  };

  if (!temporary.isEmpty()) {
    if (DIR *stream = openDirectory(temporary, false)) {
      const int directory = ::dirfd(stream);
      while (dirent *entry = ::readdir(stream)) {
        const std::string_view name(entry->d_name);
        const auto owner = sessionDirectoryName(name)
                               ? sessionOwner(directory, entry->d_name)
                               : directoryOwner(name);
        const bool harness = !owner && harnessSocketName(name);
        if ((!owner || !processGone(*owner)) && !harness)
          continue;
        struct stat info{};
        if (::fstatat(directory, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) !=
                0 ||
            info.st_uid != user)
          continue;
        if (harness) {
          if (S_ISSOCK(info.st_mode) &&
              socketRefused(
                  QDir(temporary).filePath(QFile::decodeName(entry->d_name)))) {
            struct stat current{};
            if (::fstatat(directory, entry->d_name, &current,
                          AT_SYMLINK_NOFOLLOW) == 0 &&
                sameEntry(info, current))
              ::unlinkat(directory, entry->d_name, 0);
          }
          continue;
        }
        if (!S_ISDIR(info.st_mode))
          continue;
        const int child =
            ::openat(directory, entry->d_name,
                     O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (child < 0)
          continue;
        struct stat opened{};
        const bool removed = ::fstat(child, &opened) == 0 &&
                             sameEntry(info, opened) &&
                             removeContents(child, opened.st_dev);
        ::close(child);
        struct stat current{};
        if (removed &&
            ::fstatat(directory, entry->d_name, &current,
                      AT_SYMLINK_NOFOLLOW) == 0 &&
            sameEntry(info, current))
          ::unlinkat(directory, entry->d_name, AT_REMOVEDIR);
      }
      ::closedir(stream);
    }
  }

  if (!runtime.isEmpty()) {
    const QString instances = QDir(runtime).filePath("neverd-instances");
    if (DIR *stream = openDirectory(instances, true)) {
      const int directory = ::dirfd(stream);
      struct stat parent{};
      if (::fstat(directory, &parent) == 0 && parent.st_uid == user) {
        while (dirent *entry = ::readdir(stream)) {
          const auto owner = instanceOwner(entry->d_name);
          if (!owner || !processGone(*owner))
            continue;
          struct stat info{};
          if (::fstatat(directory, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) ==
                  0 &&
              S_ISSOCK(info.st_mode) && info.st_uid == user) {
            struct stat current{};
            if (::fstatat(directory, entry->d_name, &current,
                          AT_SYMLINK_NOFOLLOW) == 0 &&
                sameEntry(info, current))
              ::unlinkat(directory, entry->d_name, 0);
          }
        }
      }
      ::closedir(stream);
    }
  }
#else
  Q_UNUSED(temporary);
  Q_UNUSED(runtime);
#endif
}

} // namespace neverd::gui

#endif // NEVERD_TOOLS_GUI_APP_DESKTOPSHUTDOWN_H
