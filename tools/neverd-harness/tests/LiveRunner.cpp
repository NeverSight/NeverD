//===- LiveRunner.cpp - Explicit model integration runner -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the same controller as the GUI. Secrets enter only through stdin.
//===----------------------------------------------------------------------===//
#include "app/HarnessController.h"
#include "models/Credentials.h"
#include "project/MemoryStore.h"
#include "runtime/ResearchRuntime.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <cstdio>

using namespace neverd::harness;

// One-shot acceptance uses the production model/tool loop without updating a
// controller profile or putting the stdin credential in the system keyring.
static int ephemeralRun(QCoreApplication &app, const QJsonObject &options) {
  QString error;
  const auto profile =
      ModelProfile::fromJson(options["model"].toObject(), error);
  const auto key = options["apiKey"].toString();
  if (!profile || !profile->validate(error) ||
      !Credentials::validateKey(key, error) ||
      (!key.isEmpty() && !profile->carriesKeysSafely())) {
    QTextStream(stderr) << (error.isEmpty() ? "Unsafe model URL" : error)
                        << '\n';
    return 2;
  }
  QTemporaryDir directory;
  auto project =
      ProjectStore::create(directory.path(), "Harness live validation", error);
  if (!project ||
      !ProjectStore::addObject(
          *project, ProjectStore::fingerprint(options["binary"].toString()),
          error)) {
    QTextStream(stderr) << error << '\n';
    return 2;
  }
  // A project-wide run can exercise independent reads on separate workers.
  // A single fixture keeps the original, selected-object scope.
  if (options.contains("additionalBinaries") &&
      !options.value("additionalBinaries").isArray()) {
    QTextStream(stderr) << "additionalBinaries must be an array of paths.\n";
    return 2;
  }
  const auto additional = options.value("additionalBinaries").toArray();
  for (const auto &path : additional) {
    if (!ProjectStore::addObject(
            *project, ProjectStore::fingerprint(path.toString()), error)) {
      QTextStream(stderr) << error << '\n';
      return 2;
    }
  }
  ResearchRuntime runtime;
  QObject::connect(
      &runtime, &ResearchRuntime::finished, &app,
      [&](const QString &text, const QString &issue, bool cancelled) {
        const QJsonObject result{
            {"text", text},
            {"error", issue},
            {"cancelled", cancelled},
            {"context", QJsonObject::fromVariantMap(runtime.contextUsage())},
            {"execution", QJsonArray::fromVariantList(runtime.execution())}};
        const bool written = ProjectStore::writeJson(
            options["output"].toString(), result, error);
        if (!written)
          QTextStream(stderr) << error << '\n';
        app.exit(written && issue.isEmpty() && !cancelled ? 0 : 1);
      });
  ResearchRunOptions run;
  run.WorkerPath = options["worker"].toString();
  run.EagerTools = options["eager"].toBool();
  run.UseMemory = false;
  const auto selected =
      additional.isEmpty() ? project->Objects.front().Id : QString{};
  if (!runtime.start(*project, *profile, key, options["mcp"].toString(),
                     options["prompt"].toString(), selected, {}, error, run)) {
    QTextStream(stderr) << error << '\n';
    return 2;
  }
  return app.exec();
}

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  QFile input;
  if (!input.open(stdin, QIODevice::ReadOnly))
    return 2;
  QJsonParseError parse;
  const auto document = QJsonDocument::fromJson(input.readAll(), &parse);
  if (parse.error != QJsonParseError::NoError || !document.isObject())
    return 2;
  const auto options = document.object();
  if (options["ephemeral"].toBool())
    return ephemeralRun(app, options);
  HarnessController controller(options["dataDir"].toString());
  QString error;
  bool failed = false;
  QObject::connect(&controller, &HarnessController::operationError, &app,
                   [&](const QString &text) {
                     failed = true;
                     QTextStream(stderr) << text << '\n';
                   });
  const auto waitForCredentials = [&] {
    QEventLoop loop;
    const auto connection = QObject::connect(
        &controller, &HarnessController::credentialChanged, &loop, [&] {
          if (!controller.credentialBusy())
            loop.quit();
        });
    if (controller.credentialBusy())
      loop.exec();
    QObject::disconnect(connection);
  };
  if (!controller.initialize(error)) {
    QTextStream(stderr) << error;
    return 2;
  }
  waitForCredentials();
  if (options["model"].isObject() &&
      !controller.updateModelSettings(
          options["model"].toObject().toVariantMap(),
          options["apiKey"].toString(), false, options["mcp"].toString()))
    return 2;
  waitForCredentials();
  if (failed || !controller.credentialStatus().isEmpty()) {
    QTextStream(stderr) << controller.credentialStatus();
    return 2;
  }
  if (options["configureOnly"].toBool()) {
    QTextStream(stdout) << "Configuration saved; credential omitted.\n";
    return 0;
  }
  const QString projectPath = options["project"].toString();
  if (QFileInfo(QDir(projectPath).filePath(".nd-harness/project.json"))
          .exists()) {
    if (!controller.openProject(projectPath))
      return 2;
  } else if (!controller.createProject("Harness live validation", projectPath))
    return 2;
  QJsonObject completed;
  bool awaitingMemory = false;
  auto finish = [&] {
    completed["memoryStatus"] = controller.memoryStatus();
    completed["projectMemory"] =
        QJsonArray::fromVariantList(controller.projectMemory());
    QJsonArray memories;
    const auto project = ProjectStore::open(projectPath, error);
    if (project)
      for (const auto &object : project->Objects) {
        QJsonArray records;
        if (MemoryStore::read(*project, object.Id, records, error, true))
          memories.append(QJsonObject{{"objectId", object.Id},
                                      {"name", object.Name},
                                      {"records", records}});
      }
    completed["objectMemories"] = memories;
    QString writeError;
    if (!ProjectStore::writeJson(options["output"].toString(), completed,
                                 writeError)) {
      QTextStream(stderr) << writeError;
      app.exit(2);
      return;
    }
    const auto issue = completed["error"].toString();
    QTextStream(stdout) << (issue.isEmpty() ? "Run succeeded.\n"
                                            : "Run failed: " + issue + "\n");
    app.exit(issue.isEmpty() ? 0 : 1);
  };
  auto maintain = [&] {
    const auto project = ProjectStore::open(projectPath, error);
    if (!controller.generateMemory() || !project ||
        MemoryLearner::pending(*project, error).isEmpty()) {
      finish();
      return;
    }
    controller.organizeMemory(false);
  };
  QObject::connect(&controller, &HarnessController::memoryChanged, &app, [&] {
    if (awaitingMemory && !controller.memoryWorking())
      QTimer::singleShot(0, &app, maintain);
  });
  auto start = [&] {
    if (options["memoryOnly"].toBool()) {
      awaitingMemory = true;
      maintain();
      return;
    }
    controller.setDraft(options["prompt"].toString());
    if (!controller.sendRequest(""))
      app.exit(2);
  };
  QObject::connect(&controller, &HarnessController::runFinished, &app,
                   [&](const QString &, const QString &text,
                       const QString &issue, bool cancelled) {
                     completed = {{"text", text},
                                  {"error", issue},
                                  {"cancelled", cancelled},
                                  {"progress", QJsonArray::fromVariantList(
                                                   controller.progress())}};
                     if (options["waitForMemory"].toBool() && issue.isEmpty() &&
                         controller.generateMemory()) {
                       awaitingMemory = true;
                       QTimer::singleShot(0, &app, maintain);
                     } else
                       finish();
                   });
  QObject::connect(&controller, &HarnessController::runChanged, &app, [&] {
    for (const auto &entry : controller.progress()) {
      const auto row = entry.toMap();
      QTextStream(stdout) << row["label"].toString() << " | "
                          << row["state"].toString() << " | "
                          << row["activity"].toString() << '\n';
    }
  });
  if (controller.activeProject()["objects"].toList().isEmpty() &&
      !options["binary"].toString().isEmpty()) {
    QObject::connect(&controller, &HarnessController::busyChanged, &app, [&] {
      if (!controller.busy())
        QTimer::singleShot(0, &app, start);
    });
    controller.addObject(options["binary"].toString());
  } else
    QTimer::singleShot(0, &app, start);
  return app.exec();
}
