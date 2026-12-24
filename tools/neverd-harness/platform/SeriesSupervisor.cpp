//===- SeriesSupervisor.cpp - Rejoin one outstanding local operation -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A private pipe connects the CLI to the process which owns the project,
/// model and expert jobs. Only the CLI owns a leased trial or updater. Loss
/// of the worker cannot interrupt it or start a second copy. The receipt and
/// continuation are consumed together, never read from the project.
//===----------------------------------------------------------------------===//
#include "SeriesSupervisor.h"

#include "JsonFrame.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QProcess>
#include <QUuid>
#include <cstdio>

namespace neverd::harness {
namespace {
bool sendFrame(const QJsonObject &message) {
  const auto bytes = wire::encode(message);
  return !bytes.isEmpty() &&
         std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout) ==
             size_t(bytes.size()) &&
         std::fflush(stdout) == 0;
}

// The trusted plan supplies all executables, input paths and required
// counts. Never take a shell command or an approval from a JSON frame.
QJsonObject execute(const Project &project, const QString &manifest,
                    const QJsonObject &saved) {
  const auto fail = [](const QString &error) {
    return QJsonObject{{"error", error}};
  };
  BatchPlan plan;
  QString error;
  const auto binding = saved["binding"].toObject();
  const auto state = saved["state"].toObject();
  const auto id = state["batch_id"].toString();
  const auto round = state["round"].toInt();
  const int timeout = binding["timeout"].toInt();
  if (!plan.load(project, manifest, error))
    return fail(error);
  if (plan.Batches.isEmpty() || binding["revision"] != plan.revision() ||
      QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id ||
      round < 1 || timeout <= 0)
    return fail("Invalid or changed supervised plan.");
  const auto runs =
      QDir(ProjectStore::stateDirectory(plan.ProjectRoot)).filePath("runs/");
  const auto root = QDir(runs).filePath(id);
  const auto dir = root + "/round-" + QString::number(round);
  const auto chain = dir + "/toolchain";
  const auto operation = saved["operation"].toString();
  QEventLoop loop;
  QJsonObject result;
  auto done = [&](QJsonObject verdict) {
    result = std::move(verdict);
    loop.quit();
  };
  if (operation == "update") {
    const auto fixes = root + "/fixes-" + QString::number(round) + ".json";
    const auto next =
        root + "/round-" + QString::number(round + 1) + "/toolchain";
    if (batchTree(fixes).Digest != saved["fixes_sha256"].toString())
      return fail("The approved fixes changed before the update.");
    const auto argv = plan.updateCommand(chain, fixes, next);
    builtin::runCommand(&loop, plan.ProjectRoot, argv, timeout, done);
  } else {
    const auto index = saved["index"].toInteger(-1);
    const auto rows = saved["items"].toArray();
    if (index < 0 || index >= rows.size() || index >= plan.Items.size())
      return fail("Invalid supervised trial index.");
    const auto &item = plan.Items[index];
    const auto row = rows.at(index).toObject();
    QString proposal, output;
    if (operation == "scan") {
      output = dir + "/outputs/" + item.output();
    } else if (operation == "candidate") {
      const auto run = saved["checking"].toObject()["run_id"].toString();
      if (QUuid(run).isNull() ||
          QUuid(run).toString(QUuid::WithoutBraces) != run)
        return fail("Invalid supervised run.");
      const auto path = QDir(runs).filePath(run);
      output = path + "/trial";
      proposal = path + "/delivery/" + item.Id + ".json";
    } else {
      return fail("Unexpected supervised operation.");
    }
    auto trial = BatchTrial::forItem(
        item, row["input_sha256"].toString(), chain, saved["chain"].toString(),
        output, proposal, row["require_replay"].toBool(), timeout);
    trial.run(&loop, plan, done);
  }
  if (result.isEmpty())
    loop.exec();
  if (operation == "update" && result.value("exit_code") == 0) {
    const auto next =
        root + "/round-" + QString::number(round + 1) + "/toolchain";
    const auto files = batchTree(next);
    if (!files.Error.isEmpty())
      return fail(files.Error);
    result["toolchain_sha256"] = files.Digest;
  }
  return result;
}
} // namespace

QJsonObject SeriesPipe::exchange(const QJsonObject &request) {
  // Only a supervised, single-flight CLI worker uses this synchronous
  // channel. The interactive runtime never waits on a pipe.
  if (!sendFrame(request))
    return {};
  QByteArray line;
  char buffer[4096];
  while (std::fgets(buffer, sizeof(buffer), stdin)) {
    line.append(buffer);
    if (line.size() > wire::kMaxFrameBytes)
      return {};
    if (line.endsWith('\n'))
      return wire::decode(line).object();
  }
  return {};
}

int superviseSeries(const QStringList &arguments, const QString &directory,
                    const QString &manifest, int limit) {
  Project project;
  project.Directory = QDir(directory).canonicalPath();
  if (project.Directory.isEmpty())
    return 2;
  QJsonObject saved, result;
  QJsonArray recoveries;
  for (;;) {
    QProcess process;
    process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    process.start(QCoreApplication::applicationFilePath(),
                  QStringList{"--series-worker-pipe"} + arguments);
    if (!process.waitForStarted())
      return 1;
    const auto pid = process.processId();
    std::fprintf(stderr, "series worker pid=%lld\n",
                 static_cast<long long>(pid));
    std::fflush(stderr);
    QJsonObject final;
    bool opened = false;
    for (;;) {
      if (!process.canReadLine()) {
        if (process.bytesAvailable() >= wire::kMaxFrameBytes)
          return 1;
        if (process.waitForReadyRead(-1))
          continue;
        if (!process.canReadLine())
          break;
      }
      const auto message =
          wire::decode(process.readLine(wire::kMaxFrameBytes + 1)).object();
      const auto op = message["op"].toString();
      QJsonObject response;
      if (op == "open" && !opened) {
        opened = true;
        if (saved.isEmpty())
          response = {{"fresh", true}};
        else
          response = {{"saved", saved}, {"result", result}};
      } else if (op == "execute" && opened && saved.isEmpty()) {
        saved = message["saved"].toObject();
        std::fprintf(stderr, "series operation=%s index=%lld round=%d\n",
                     qPrintable(saved.value("operation").toString()),
                     static_cast<long long>(saved.value("index").toInteger()),
                     saved.value("state").toObject().value("round").toInt());
        std::fflush(stderr);
        result = execute(project, manifest, saved);
        response = {{"result", result}};
      } else if (op == "consume" && opened && !saved.isEmpty()) {
        saved = {};
        result = {};
        response = {{"retired", true}};
      } else if (!message["status"].toString().isEmpty() && final.isEmpty()) {
        final = message;
        continue;
      } else {
        return 1;
      }
      const auto bytes = wire::encode(response);
      if (bytes.isEmpty())
        return 1;
      if (process.state() == QProcess::NotRunning ||
          process.write(bytes) != bytes.size())
        break;
    }
    if (process.state() != QProcess::NotRunning && !process.waitForFinished(-1))
      return 1;
    if (!final.isEmpty()) {
      final["recovered_operations"] = recoveries;
      if (!sendFrame(final))
        return 1;
      return final["accepted"] == true &&
                     process.exitStatus() == QProcess::NormalExit &&
                     process.exitCode() == 0
                 ? 0
                 : 1;
    }
    // Never restart on a model request, a publish intent, an ordinary
    // rejection or missing evidence. No receipt means no permission to retry.
    if (process.exitStatus() != QProcess::CrashExit || saved.isEmpty() ||
        result.isEmpty() || recoveries.size() >= limit) {
      std::fputs("No recoverable operation or restart limit reached.\n",
                 stderr);
      return 1;
    }
    recoveries.append(
        QJsonObject{{"pid", pid},
                    {"operation", saved["operation"]},
                    {"batch_id", saved["state"].toObject()["batch_id"]}});
  }
}
} // namespace neverd::harness
