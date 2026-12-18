//===- Stdio.cpp - Harness command transport ------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared framing only. The workspace and MCP keep independent protocols.
//===----------------------------------------------------------------------===//

#include "Stdio.h"

#include "client/HarnessProtocol.h"

#include <QCoreApplication>
#include <cerrno>
#include <cstdio>
#include <thread>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace neverd::harness {
namespace {
// Only the reader thread blocks on stdin. Each admitted frame is dispatched
// in the event loop before the reader queues another one.
void readRequests(QObject &server,
                  const std::function<bool(const QByteArray &)> &frame,
                  std::function<void(bool)> close) {
  QByteArray pending;
  char buffer[4096];
  bool invalid = false;
  while (!invalid) {
#ifdef Q_OS_WIN
    const auto count = _read(_fileno(stdin), buffer, sizeof(buffer));
#else
    const auto count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
#endif
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0) {
      invalid = count < 0 || !pending.isEmpty();
      break;
    }
    pending.append(buffer, count);
    while (true) {
      const auto end = pending.indexOf('\n');
      if (end < 0) {
        invalid = pending.size() >= wire::kMaxFrameBytes;
        break;
      }
      if (end >= wire::kMaxFrameBytes) {
        invalid = true;
        break;
      }
      QMetaObject::invokeMethod(
          &server, [&] { invalid = !frame(pending.first(end + 1)); },
          Qt::BlockingQueuedConnection);
      if (invalid)
        break;
      pending.remove(0, end + 1);
    }
  }
  QMetaObject::invokeMethod(
      &server, [close, invalid] { close(invalid); }, Qt::QueuedConnection);
}
} // namespace

bool writeStdio(const QByteArray &frame) {
  const auto size = static_cast<size_t>(frame.size());
  return std::fwrite(frame.constData(), 1, size, stdout) == size &&
         std::fflush(stdout) == 0;
}

int serveStdio(QObject &server, std::function<bool(const QByteArray &)> frame,
               std::function<void(bool)> close) {
#ifdef Q_OS_WIN
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#else
  std::signal(SIGPIPE, SIG_IGN);
#endif
  std::thread reader([&] { readRequests(server, frame, close); });
  const auto result = QCoreApplication::exec();
  reader.join();
  return result;
}
} // namespace neverd::harness
