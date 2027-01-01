//===- TerminalClipboard.cpp - Paste a screenshot on request -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A terminal can be remote or headless. Never initialize the window system
/// on startup, poll the clipboard, or send an OSC clipboard read request.
//===----------------------------------------------------------------------===//
#include "Config.h"
#include "Terminal.h"
#include "client/ImageInput.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QProcess>
#include <cstdio>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace neverd::harness {
namespace {
constexpr char Request[] = "NeverD/1 image/png\n";
}

int serveClipboardImage(int argc, char **argv) {
  char line[sizeof(Request)] = {};
  if (!std::fgets(line, sizeof(line), stdin) || QByteArrayView(line) != Request)
    return 2;
#ifdef Q_OS_WIN
  if (::_setmode(::_fileno(stdout), _O_BINARY) == -1)
    return 2;
#endif
#ifdef Q_OS_MACOS
  qputenv("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", "1");
#endif
  QGuiApplication app(argc, argv);
  const auto *clipboard = QGuiApplication::clipboard();
  const auto *mime = clipboard ? clipboard->mimeData() : nullptr;
  if (!mime || !mime->hasImage())
    return 1;
  QString error;
  const auto png = imagePng(clipboard->image(), error);
  if (png.isEmpty())
    return 1;
  const auto size = static_cast<size_t>(png.size());
  return std::fwrite(png.constData(), 1, size, stdout) == size &&
                 std::fflush(stdout) == 0
             ? 0
             : 1;
}

QByteArray clipboardImage() {
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
  if (qEnvironmentVariableIsEmpty("DISPLAY") &&
      qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
    return {};
#endif
  QProcess reader;
  reader.setStandardErrorFile(QProcess::nullDevice());
  reader.start(QCoreApplication::applicationFilePath(), {ClipboardReader});
  reader.write(Request);
  reader.closeWriteChannel();
  if (!reader.waitForFinished(8000)) {
    reader.kill();
    reader.waitForFinished(1000);
    return {};
  }
  if (reader.exitStatus() != QProcess::NormalExit || reader.exitCode())
    return {};
  auto png = reader.readAllStandardOutput();
  if (png.size() > kImageStoredBytes || !png.startsWith("\x89PNG\r\n\x1a\n"))
    return {};
  return png;
}
} // namespace neverd::harness
