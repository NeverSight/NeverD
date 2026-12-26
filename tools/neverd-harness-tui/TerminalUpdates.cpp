//===- TerminalUpdates.cpp - Packaged NeverD updates ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the installed updater beside Harness. Never run an installer inside the
/// screen.

#include "TerminalUpdates.h"

#include "TerminalScreen.h"
#include "platform/AppPaths.h"

#include "neverd/ReleaseIdentity.h"

#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QSettings>

namespace neverd::harness::terminal {
namespace {
QSettings preferences() {
#ifdef Q_OS_DARWIN
  return QSettings("neversight.dev", "NeverD");
#else
  return QSettings("NeverSight", "NeverD");
#endif
}

QString channel() {
  auto value = preferences()
                   .value("updates/channel",
                          qEnvironmentVariable("NEVERD_UPDATE_CHANNEL"))
                   .toString();
  if (value == "nightly" || value == "stable")
    return value;
  return QLatin1String(neverd::ReleaseChannel) == "stable" ? "stable"
                                                           : "nightly";
}

bool autoCheck() {
  return preferences()
      .value("updates/autoCheck",
             QLatin1String(neverd::ReleaseChannel) != "dev")
      .toBool();
}

QString updater() {
  const auto cli = findHarnessCliExecutable();
  if (cli.isEmpty())
    return {};
#ifdef Q_OS_WIN
  constexpr auto program = "neverd.exe";
#else
  constexpr auto program = "neverd";
#endif
  auto file = QFileInfo(QFileInfo(cli).dir(), program);
  return file.isFile() && file.isExecutable() ? file.absoluteFilePath()
                                              : QString{};
}

void configureUpdater(QProcess &process, const QString &program) {
  process.setProgram(program);
#ifdef Q_OS_LINUX
  // The portable CLI links its bundled libcrypto but loads curl at runtime.
  // RUNPATH does not cover curl's indirect dependency on libssl. Use the
  // matching pair only for the updater, leaving the terminal and CLI alone.
  const auto bin = QFileInfo(program).canonicalPath();
  if (bin.isEmpty())
    return;
  const auto lib = QDir(bin).absoluteFilePath("../lib");
  if (!QFileInfo::exists(lib + "/libssl.so.3") ||
      !QFileInfo::exists(lib + "/libcrypto.so.3"))
    return;
  const auto directory = QDir(lib).canonicalPath();
  if (directory.isEmpty() || directory.contains(':'))
    return;
  auto environment = QProcessEnvironment::systemEnvironment();
  auto search = environment.value("LD_LIBRARY_PATH");
  if (!search.isEmpty())
    search.prepend(':');
  environment.insert("LD_LIBRARY_PATH", directory + search);
  process.setProcessEnvironment(environment);
#endif
}
} // namespace

int runInstalledUpdate(const TerminalState &state) {
  QProcess update;
  configureUpdater(update, state.updateProgram);
  update.setProcessChannelMode(QProcess::ForwardedChannels);
  update.setInputChannelMode(QProcess::ForwardedInputChannel);
  update.setArguments({"update", "--channel", state.installUpdate});
  update.start();
  if (!update.waitForStarted() || !update.waitForFinished(-1) ||
      update.exitStatus() != QProcess::NormalExit)
    return 1;
  return update.exitCode();
}

void WorkspaceScreen::updateSignals() {
  UpdateTimeout.setSingleShot(true);
  UpdateTimeout.setInterval(60000);
  connect(&UpdateTimeout, &QTimer::timeout, this, [this] {
    UpdateReport = guiText("neverd::harness::HarnessUpdate",
                           "Could not check for updates: %1")
                       .arg(guiText("ContextMeter", "Timed out"));
    UpdateCheck.kill();
  });
  connect(&UpdateCheck, &QProcess::errorOccurred, this,
          [this](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart)
              return;
            UpdateTimeout.stop();
            UpdateReport = UpdateCheck.errorString();
            if (OnUpdates)
              updates();
            Screen.PostEvent(Event::Custom);
          });
  connect(
      &UpdateCheck, &QProcess::finished, this,
      [this](int code, QProcess::ExitStatus exit) {
        UpdateTimeout.stop();
        const auto output =
            QString::fromUtf8(UpdateCheck.readAllStandardOutput()).trimmed();
        const auto errors =
            QString::fromUtf8(UpdateCheck.readAllStandardError()).trimmed();
        // Cancellation and timeout can race with a normal exit. Never offer
        // a result that the user cancelled or that belongs to another channel.
        if (UpdateCancelled || channel() != UpdateChannel) {
          UpdateReport.clear();
          if (OnUpdates && UpdateCancelled)
            Feedback = TerminalText::tr("cancelled");
        } else if (code == 0 && exit == QProcess::NormalExit &&
                   UpdateReport.isEmpty()) {
          UpdateReport = output;
          for (const auto &line : output.split('\n'))
            if (line.startsWith("Available: "))
              UpdateOffer = line.mid(11).trimmed();
          if (UpdateOffer.isEmpty() && output.contains("Update available: no"))
            UpdateReport.prepend(guiText("neverd::harness::HarnessUpdate",
                                         "You are up to date.") +
                                 "\n\n");
        } else if (UpdateReport.isEmpty()) {
          auto message = errors.isEmpty() ? output : errors.section('\n', -1);
          if (message.isEmpty())
            message = UpdateCheck.errorString();
          UpdateReport = guiText("neverd::harness::HarnessUpdate",
                                 "Could not check for updates: %1")
                             .arg(message);
        }
        if (OnUpdates)
          updates();
        else if (!UpdateOffer.isEmpty()) {
          const auto skipped =
              preferences().value("updates/skippedTag").toString();
          if (skipped != UpdateOffer && skipped != "v" + UpdateOffer &&
              Feedback.isEmpty())
            Feedback = guiText("Main", "Update available") + "  ·  " +
                       UpdateOffer + "  /updates";
        }
        Screen.PostEvent(Event::Custom);
      });
  if (autoCheck())
    checkUpdates(false);
}

void WorkspaceScreen::checkUpdates(bool manual) {
  if (UpdateCheck.state() != QProcess::NotRunning)
    return;
  State.updateProgram = updater();
  if (State.updateProgram.isEmpty()) {
    if (manual)
      Feedback =
          TerminalText::tr("The installed neverd update command is missing.");
    return;
  }
  UpdateCancelled = false;
  if (manual)
    Feedback.clear();
  UpdateReport.clear();
  UpdateOffer.clear();
  UpdateChannel = channel();
  UpdateCheck.setStandardInputFile(QProcess::nullDevice());
  configureUpdater(UpdateCheck, State.updateProgram);
  UpdateCheck.setArguments({"update", "--check", "--channel", UpdateChannel});
  UpdateTimeout.start();
  UpdateCheck.start();
  if (manual)
    updates();
}

void WorkspaceScreen::updates() {
  const auto title = guiText("WorkspaceSettings", "Updates");
  const auto active = channel();
  picker(title + "  ·  " +
         guiText("Main", "Current version: %1")
             .arg(QString::fromLatin1(neverd::ReleaseId)));
  OnUpdates = true;
  Back = [this] { workspaceSettings(); };
  if (UpdateCheck.state() != QProcess::NotRunning) {
    choose(guiText("neverd::harness::HarnessUpdate", "Checking for updates…") +
               "  ·  " + guiText("Main", "Cancel"),
           [this] {
             UpdateTimeout.stop();
             UpdateCancelled = true;
             UpdateCheck.kill();
           });
    return;
  }
  choose(guiText("WorkspaceSettings", "Check for Updates…"),
         [this] { checkUpdates(true); });
  if (!UpdateReport.isEmpty()) {
    auto label = UpdateOffer.isEmpty()
                     ? guiText("Main", "Software Update")
                     : guiText("Main", "Available: %1").arg(UpdateOffer);
    choose(label, [this, label] {
      reader(label, UpdateReport);
      Back = [this] { updates(); };
    });
    Selected = 1;
  }
  if (!UpdateOffer.isEmpty() && active == UpdateChannel) {
    choose(guiText("Main", "Download") + "  ·  " + UpdateOffer, [this] {
      confirm(
          guiText("Main", "Software Update"),
          UpdateReport + "\n\n" +
              TerminalText::tr(
                  "Close the workspace and run the NeverD updater?"),
          [this] {
            if (!Client.connected() || Ticket)
              return;
            State.installUpdate = UpdateChannel;
            quit();
          },
          [this] { updates(); });
    });
    choose(guiText("Main", "Copy Install Command"),
           [this] { copyText("neverd update --channel " + UpdateChannel); });
    choose(guiText("Main", "Skip this version"), [this] {
      preferences().setValue("updates/skippedTag", "v" + UpdateOffer);
      UpdateOffer.clear();
      chat();
    });
  }
  choose(guiText("WorkspaceSettings", "Update channel") + "  ·  " +
             (active == "stable" ? guiText("WorkspaceSettings", "Stable")
                                 : guiText("WorkspaceSettings", "Nightly")),
         [this, active] {
           auto title = guiText("WorkspaceSettings", "Update channel");
           picker(title);
           Back = [this] { updates(); };
           for (auto value : QStringList{"stable", "nightly"}) {
             choose((value == active ? "• " : "  ") +
                        (value == "stable"
                             ? guiText("WorkspaceSettings", "Stable")
                             : guiText("WorkspaceSettings", "Nightly")),
                    [this, value] {
                      preferences().setValue("updates/channel", value);
                      UpdateReport.clear();
                      UpdateOffer.clear();
                      updates();
                    });
           }
         });
  choose((autoCheck() ? "[✓] " : "[ ] ") +
             guiText("WorkspaceSettings", "Check for updates on startup"),
         [this] {
           preferences().setValue("updates/autoCheck", !autoCheck());
           updates();
         });
}
} // namespace neverd::harness::terminal
