//===- HarnessProcess.cpp - Harness CLI subprocess client -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read Harness protocol output independently of subprocess diagnostics.

#include "HarnessProcess.h"

#include "HarnessProtocol.h"
#include "platform/AppPaths.h"
#include "platform/JsonFrame.h"

#include <QDebug>
#include <QMetaMethod>
#include <QScopedValueRollback>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace neverd::harness {
namespace {
constexpr int kProcessCloseGraceMs = 1000;
}

HarnessProcess::HarnessProcess(QObject *parent) : QObject(parent) {
#ifdef Q_OS_WIN
  Process.setCreateProcessArgumentsModifier(
      [](auto *args) { args->flags |= CREATE_NO_WINDOW; });
#endif
  connect(&Process, &QProcess::readyReadStandardOutput, this,
          &HarnessProcess::readOutput);
  connect(&Process, &QProcess::readyReadStandardError, this, [this] {
    const auto bytes = Process.readAllStandardError().trimmed();
    if (bytes.isEmpty())
      return;
    const auto message = QString::fromUtf8(bytes);
    if (isSignalConnected(QMetaMethod::fromSignal(&HarnessProcess::diagnostic)))
      emit diagnostic(message);
    else
      qWarning().noquote() << message;
  });
  connect(&Process, &QProcess::errorOccurred, this, [this](auto error) {
    if (error == QProcess::FailedToStart || error == QProcess::WriteError ||
        error == QProcess::ReadError)
      fail(tr("NeverD Harness CLI: %1").arg(Process.errorString()));
  });
  connect(&Process, &QProcess::finished, this, [this](int, auto) {
    readOutput();
    fail(tr("NeverD Harness CLI disconnected."));
  });
}

HarnessProcess::~HarnessProcess() { close(); }

bool HarnessProcess::start(const QString &directory, const QString &language,
                           QString &error) {
  if (active())
    return false;
  const auto program = findHarnessCliExecutable();
  if (program.isEmpty()) {
    error = tr("The installed NeverD Harness CLI is missing.");
    return false;
  }
  Failed = false;
  Input.clear();
  Transcript.clear();
  QStringList arguments{"serve", "--stdio"};
  if (!directory.isEmpty())
    arguments.append({"--data-dir", directory});
  if (!language.isEmpty())
    arguments.append({"--language", language});
  Process.start(program, arguments);
  return true;
}

bool HarnessProcess::initialize(const QString &mode, QJsonObject options) {
  Workbench = mode == "workbench";
  options["command"] = "initialize";
  options["protocol"] = wire::kVersion;
  options["mode"] = mode;
  options["transcriptFrames"] = true;
  return send(options);
}

bool HarnessProcess::active() const {
  return Process.state() != QProcess::NotRunning;
}

bool HarnessProcess::send(const QJsonObject &message) {
  const auto bytes = wire::encode(message);
  return !Failed && active() && !bytes.isEmpty() &&
         Process.write(bytes) == bytes.size();
}

bool HarnessProcess::waitForOutput(int milliseconds) {
  return Process.waitForReadyRead(milliseconds);
}

void HarnessProcess::readOutput() {
  Input.append(Process.readAllStandardOutput());
  while (!Closing && !Failed) {
    const auto end = Input.indexOf('\n');
    if (end < 0) {
      if (Input.size() >= wire::kMaxFrameBytes)
        fail(tr("NeverD Harness CLI output exceeds the protocol frame limit."));
      return;
    }
    const auto document = wire::decode(Input.first(end + 1));
    Input.remove(0, end + 1);
    if (!document.isObject()) {
      fail(tr("Invalid NeverD Harness CLI response."));
      return;
    }
    const auto message = document.object();
    if (message["type"] != "transcript_part" && Transcript.isEmpty()) {
      emit received(message);
      continue;
    }
    // No intervening event or partial tail may escape to either client.
    const auto part =
        QByteArray::fromBase64(message["data"].toString().toLatin1(),
                               QByteArray::AbortOnBase64DecodingErrors);
    if (message["type"] != "transcript_part" || part.isEmpty() ||
        message["offset"].toInteger(-1) != Transcript.size() ||
        !message["last"].isBool() ||
        Transcript.size() + part.size() > wire::kMaxTranscriptUpdateBytes)
      return fail(tr("Invalid NeverD Harness CLI response."));
    Transcript += part;
    if (!message["last"].toBool())
      continue;
    const auto whole = QJsonDocument::fromJson(Transcript).object();
    Transcript.clear();
    if (!wire::transcriptUpdate(whole["type"], Workbench) &&
        (Workbench || whole["type"] != "response"))
      return fail(tr("Invalid NeverD Harness CLI response."));
    emit received(whole);
  }
}

void HarnessProcess::fail(const QString &error) {
  if (Closing || Failed)
    return;
  Failed = true;
  emit failed(error);
}

void HarnessProcess::close() {
  if (!active())
    return;
  const QScopedValueRollback closing(Closing, true);
  Process.closeWriteChannel();
  if (!Process.waitForFinished(kProcessCloseGraceMs)) {
    Process.kill();
    Process.waitForFinished(kProcessCloseGraceMs);
  }
  Input.clear();
  Transcript.clear();
}
} // namespace neverd::harness
