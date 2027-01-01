//===- DesktopLifecycleTests.cpp - Window placement and shutdown tests ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Verify Harness window placement, desktop signal handling and safe removal
/// of temporary files left by terminated processes.
//===----------------------------------------------------------------------===//

#include "../../neverd-gui/app/DesktopShutdown.h"
#include "platform/HarnessWindowPlacement.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QScreen>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QWindow>

#ifndef Q_OS_WIN
#include <csignal>
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
int Failures = 0;
void check(bool condition, const char *what) {
  if (!condition) {
    qCritical() << "FAILED:" << what;
    ++Failures;
  }
}

void placementTests() {
  QSettings settings;
  settings.clear();
  const QRect available = QGuiApplication::primaryScreen()->availableGeometry();
  QRect centered;
  {
    QWindow window;
    window.setMinimumSize(QSize(100, 100));
    window.resize(available.width() + 200, available.height() + 200);
    neverd::harness::HarnessWindowPlacement placement(window);
    centered = window.geometry();
    check(available.contains(centered), "oversized first window fits screen");
    window.resize(200, 150);
  }
  {
    QWindow window;
    window.setMinimumSize(QSize(100, 100));
    window.resize(std::min(300, available.width()),
                  std::min(200, available.height()));
    neverd::harness::HarnessWindowPlacement placement(window);
    centered = window.geometry();
    const QPoint delta = centered.center() - available.center();
    check(qAbs(delta.x()) <= 1 && qAbs(delta.y()) <= 1,
          "first window is centered");
    const QRect moved(available.topLeft() + QPoint(10, 20), QSize(200, 150));
    window.setGeometry(moved);
    placement.show();
    check(centered != moved, "test positions differ");
    QCoreApplication::processEvents();
    // The initial mapping correction is complete; now move as a user would.
    window.setGeometry(moved);
    QCoreApplication::processEvents();
    placement.save();
    check(settings.value(neverd::harness::HarnessWindowPlacement::SettingsKey)
                  .toRect() == moved,
          "window geometry is saved");
  }
  const QRect saved =
      settings.value(neverd::harness::HarnessWindowPlacement::SettingsKey)
          .toRect();
  {
    QWindow window;
    window.setMinimumSize(QSize(100, 100));
    window.resize(200, 150);
    neverd::harness::HarnessWindowPlacement placement(window);
    check(window.geometry() == saved, "valid saved geometry is restored");
  }
  for (const QVariant &invalid :
       {QVariant(QRect(available.right() + 5000, available.bottom() + 5000, 200,
                       150)),
        QVariant(QRect(0, 0, -1, -1)), QVariant(QStringLiteral("corrupt"))}) {
    settings.setValue(neverd::harness::HarnessWindowPlacement::SettingsKey,
                      invalid);
    QWindow window;
    window.setMinimumSize(QSize(100, 100));
    window.resize(200, 150);
    neverd::harness::HarnessWindowPlacement placement(window);
    check(window.geometry() ==
              QRect(QPoint(available.x() + (available.width() - 200) / 2,
                           available.y() + (available.height() - 150) / 2),
                    QSize(200, 150)),
          "invalid or off-screen geometry falls back to center");
  }
  settings.clear();
  {
    QWindow window;
    window.resize(200, 150);
    neverd::harness::HarnessWindowPlacement placement(window, false);
    placement.save();
    check(!settings.contains(
              neverd::harness::HarnessWindowPlacement::SettingsKey),
          "capture windows do not save geometry");
  }
}

#ifndef Q_OS_WIN
int child(QGuiApplication &app, int signal) {
  neverd::gui::DesktopShutdown shutdown;
  QTemporaryDir directory(
      neverd::gui::desktopTempTemplate(QStringLiteral("NeverD-gui-")));
  if (!directory.isValid())
    return 2;
  QTimer::singleShot(0, &app, [signal] { ::kill(::getpid(), signal); });
  QTimer::singleShot(5000, &app, [&app] { app.exit(3); });
  return app.exec();
}

void writeFile(const QString &path) {
  QFile file(path);
  if (file.open(QIODevice::WriteOnly))
    file.write("keep");
}

bool exists(const QString &path) {
  struct stat info{};
  return ::lstat(QFile::encodeName(path).constData(), &info) == 0;
}

void cleanupTests() {
  // macOS TMPDIR plus the default test name and socket suffix can exceed
  // sockaddr_un::sun_path. Keep the socket fixtures under a short private root.
  QTemporaryDir root(QStringLiteral("/tmp/nd-lifecycle-XXXXXX"));
  check(root.isValid(), "cleanup test root");
  if (!root.isValid())
    return;
  const QString temporary = root.filePath("tmp");
  const QString runtime = root.filePath("run");
  QDir().mkpath(temporary);
  QDir().mkpath(runtime + "/neverd-instances");

  for (int signal : {SIGTERM, SIGINT}) {
    QProcess process;
    process.start(QCoreApplication::applicationFilePath(),
                  {signal == SIGTERM ? "--child-term" : "--child-int"});
    const bool finished = process.waitForFinished(10000);
    check(finished && process.exitStatus() == QProcess::NormalExit &&
              process.exitCode() == 128 + signal,
          "termination signal exits the event loop normally");
    if (!finished) {
      process.kill();
      process.waitForFinished();
    }
  }
  const pid_t forked = ::fork();
  if (forked == 0)
    ::_exit(0);
  ::waitpid(forked, nullptr, 0);
  const QString dead = QString::number(forked);
  const QString live = QString::number(::getpid());

  const QString outside = root.filePath("outside");
  QDir().mkpath(outside);
  writeFile(outside + "/keep");

  const QString stale = temporary + "/NeverD-gui-" + dead + "-Ab12Cd";
  QDir().mkpath(stale + "/nested");
  writeFile(stale + "/nested/file");
  check(::symlink(QFile::encodeName(outside).constData(),
                  QFile::encodeName(stale + "/link").constData()) == 0,
        "create link inside the stale directory");
  const QString session = temporary + "/neverd-session-Xy34Za";
  QDir().mkpath(session);
  {
    QFile owner(session + "/.neverd-owner");
    check(owner.open(QIODevice::WriteOnly), "write session owner");
    owner.write(dead.toUtf8());
  }
  const QString legacySession = temporary + "/neverd-session-Legacy";
  QDir().mkpath(legacySession);
  const QString active = temporary + "/NeverD-gui-" + live + "-Ab12Cd";
  QDir().mkpath(active);
  const QString unrelated = temporary + "/other-" + dead + "-Ab12Cd";
  QDir().mkpath(unrelated);
  const QString legacy = temporary + "/NeverD-Ab12Cd";
  QDir().mkpath(legacy);
  const QString link = temporary + "/NeverD-gui-" + dead + "-Link12";
  check(::symlink(QFile::encodeName(outside).constData(),
                  QFile::encodeName(link).constData()) == 0,
        "create link with a stale directory name");
  const QString regular = temporary + "/NeverD-gui-" + dead + "-File12";
  writeFile(regular);

  auto makeSocket = [](const QString &name) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const QByteArray encoded = QFile::encodeName(name);
    if (fd < 0 ||
        encoded.size() >= static_cast<qsizetype>(sizeof(address.sun_path))) {
      if (fd >= 0)
        ::close(fd);
      return -1;
    }
    std::memcpy(address.sun_path, encoded.constData(), encoded.size() + 1);
    if (::bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) !=
            0 ||
        ::listen(fd, 4) != 0) {
      ::close(fd);
      return -1;
    }
    return fd;
  };
  const QString staleSocket = runtime + "/neverd-instances/" + dead + "-1";
  const QString liveSocket = runtime + "/neverd-instances/" + live + "-1";
  const QString staleHarness =
      temporary + "/neverd-harness-0123456789abcdef01234567";
  const QString liveHarness =
      temporary + "/neverd-harness-89abcdef0123456701234567";
  const QString otherSocket = temporary + "/other-socket";
  int fd = makeSocket(staleSocket);
  check(fd >= 0, "create stale instance socket");
  if (fd >= 0)
    ::close(fd);
  const int liveFd = makeSocket(liveSocket);
  fd = makeSocket(staleHarness);
  check(fd >= 0, "create stale harness socket");
  if (fd >= 0)
    ::close(fd);
  const int harnessFd = makeSocket(liveHarness);
  fd = makeSocket(otherSocket);
  if (fd >= 0)
    ::close(fd);

  neverd::gui::removeStaleDesktopFiles(temporary, runtime);
  check(!exists(stale), "stale directory removed");
  check(!exists(session), "stale session directory removed");
  check(exists(legacySession), "legacy session directory preserved");
  check(exists(active), "live process directory preserved");
  check(exists(unrelated), "unrelated directory preserved");
  check(exists(legacy), "directory without owner preserved");
  check(exists(link), "symbolic link preserved");
  check(exists(outside + "/keep"), "symbolic link target preserved");
  check(exists(regular), "regular file with directory name preserved");
  check(!exists(staleSocket), "stale instance socket removed");
  check(exists(liveSocket), "live instance socket preserved");
  check(!exists(staleHarness), "stale harness socket removed");
  check(exists(liveHarness), "live harness socket preserved");
  check(exists(otherSocket), "unrelated socket preserved");
  if (liveFd >= 0)
    ::close(liveFd);
  if (harnessFd >= 0)
    ::close(harnessFd);
}
#endif
} // namespace

int main(int argc, char **argv) {
  QTemporaryDir settings;
  if (!settings.isValid())
    return 2;
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                     settings.path());
  QGuiApplication app(argc, argv);
  QCoreApplication::setOrganizationName("NeverSightTests");
  QCoreApplication::setApplicationName("DesktopLifecycleTests");
#ifndef Q_OS_WIN
  if (argc == 2 && QByteArray(argv[1]) == "--child-term")
    return child(app, SIGTERM);
  if (argc == 2 && QByteArray(argv[1]) == "--child-int")
    return child(app, SIGINT);
#endif
  placementTests();
#ifndef Q_OS_WIN
  cleanupTests();
#endif
  if (Failures == 0)
    qInfo() << "Desktop lifecycle tests passed";
  return Failures == 0 ? 0 : 1;
}
