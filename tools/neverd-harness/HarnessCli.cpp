//===- HarnessCli.cpp - Headless NeverD Harness commands ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Serve both Harness frontends or run a request directly from a terminal.

#include "CollaborationCommand.h"
#include "Config.h"
#include "ToolCommands.h"
#include "app/HarnessController.h"
#include "bridge/HarnessWorkbench.h"
#include "bridge/HarnessWorkspace.h"
#include "client/HarnessProtocol.h"
#include "gateway/Gateway.h"
#include "platform/AppPaths.h"
#include "platform/JsonFrame.h"
#include "platform/JsonStdio.h"
#include "platform/SeriesSupervisor.h"
#include "platform/Translation.h"
#include "platform/WorkbenchSettings.h"
#include "project/ProjectStore.h"
#include "runtime/AnswerSchema.h"

#include "neverd/plugin/Config.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QEventLoop>
#include <QJsonDocument>
#include <QTextStream>
#include <QTimer>
#include <cstdio>
#include <memory>
#include <utility>

namespace neverd::harness {
namespace {
constexpr int kClosePollMs = 20;

class HarnessServer final : public QObject {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::HarnessServer)

public:
  explicit HarnessServer(const QString &home) : Home(home) {}

  void dispatch(const QJsonObject &request) {
    if (ExitCode)
      return;
    // The frontend's interface language changed; later messages follow it.
    if (request.value("command") == "language") {
      installTranslations(request.value("language").toString());
      return;
    }
    if (request.value("command") == "initialize") {
      if (Workspace || Workbench ||
          request.value("protocol") != wire::kVersion) {
        reject(
            tr("Incompatible or repeated NeverD Harness CLI initialization."));
        return;
      }
      const auto publish = [this](const auto &message) { post(message); };
      const auto mode = request.value("mode");
      TranscriptFrames = request.value("transcriptFrames").toBool();
      if (mode == "workspace") {
        Workspace = std::make_unique<HarnessWorkspace>(Home, publish);
        QString error;
        if (!Workspace->initialize(request, error))
          reject(error);
      } else if (mode == "workbench" && request.value("context").isObject()) {
        Workbench = std::make_unique<HarnessWorkbench>(Home, publish);
        Workbench->bind(request.value("context").toObject());
      } else {
        reject(tr("Invalid NeverD Harness CLI session mode."));
      }
      return;
    }
    if (!Workspace && !Workbench) {
      reject(tr("Initialize the NeverD Harness CLI session first."));
      return;
    }
    const auto id = request.value("id").toInteger(-1);
    const auto method = request.value("method").toString();
    const auto arguments = request.value("arguments");
    if (request.value("command") != "invoke" || id <= 0 || method.isEmpty() ||
        !arguments.isArray()) {
      reject(tr("Invalid NeverD Harness CLI action request."));
      return;
    }
    const auto args = arguments.toArray();
    const auto result =
        Workspace ? Workspace->dispatch(method, args,
                                        request.value("sideChat").toString())
                  : Workbench->dispatch(method, args);
    QJsonObject reply{{"type", "response"}, {"id", id}};
    if (result)
      reply["result"] = *result;
    else
      reply["error"] =
          tr("Invalid or unavailable Harness action: %1").arg(method);
    post(reply, method == "sessionMarkdown");
  }

  void reject(const QString &error) {
    post({{"type", "error"}, {"fatal", true}, {"text", error}});
  }

  void close() {
    Closing = true;
    const auto status = Workspace   ? Workspace->prepareShutdown()
                        : Workbench ? Workbench->prepareShutdown()
                                    : ShutdownStatus::Ready;
    if (status == ShutdownStatus::Pending) {
      QTimer::singleShot(kClosePollMs, this, &HarnessServer::close);
      return;
    }
    if (status == ShutdownStatus::Failed) {
      qWarning().noquote() << tr(
          "NeverD Harness CLI could not save the session during shutdown.");
      ExitCode = 1;
    }
    QCoreApplication::exit(ExitCode);
  }

private:
  void post(const QJsonObject &message, bool markdown = false) {
    if (Closing || ExitCode)
      return;
    auto data = QJsonDocument(message).toJson(QJsonDocument::Compact);
    // Send one logical update even when restoring a segmented conversation.
    if (data.size() >= wire::kMaxFrameBytes &&
        data.size() <= wire::kMaxTranscriptUpdateBytes && TranscriptFrames &&
        (markdown ||
         wire::transcriptUpdate(message.value("type"), Workbench != nullptr))) {
      constexpr auto chunk = wire::kMaxFrameBytes / 2;
      for (qsizetype i = 0; i < data.size(); i += chunk) {
        const auto part = wire::encode(
            {{"type", "transcript_part"},
             {"offset", i},
             {"last", i + chunk >= data.size()},
             {"data", QString::fromLatin1(data.mid(i, chunk).toBase64())}});
        if (part.isEmpty() || !writeStdio(part)) {
          ExitCode = 1;
          break;
        }
      }
      return;
    }
    auto frame = wire::frame(std::move(data));
    if (frame.isEmpty()) {
      // One oversized answer must not end the session, or the frontend could
      // neither stop the analysis nor save: the request gets an error reply,
      // an update an error notice, and the session goes on.
      const auto text =
          tr("NeverD Harness CLI response exceeds the frame limit.");
      frame =
          wire::encode(message.value("type") == "response"
                           ? QJsonObject{{"type", "response"},
                                         {"id", message.value("id")},
                                         {"error", text}}
                           : QJsonObject{{"type", "error"}, {"text", text}});
    }
    if (!writeStdio(frame) || message.value("fatal").toBool())
      ExitCode = 1;
  }

  QString Home;
  std::unique_ptr<HarnessWorkspace> Workspace;
  std::unique_ptr<HarnessWorkbench> Workbench;
  bool Closing = false, TranscriptFrames = false;
  int ExitCode = 0;
};

int serve(const QString &home) {
  HarnessServer server(home);
  return serveStdio(
      server,
      [&](const QByteArray &frame) {
        const auto document = wire::decode(frame);
        if (!document.isObject())
          return false;
        server.dispatch(document.object());
        return true;
      },
      [&](bool invalid) {
        if (invalid)
          server.reject(
              HarnessServer::tr("Invalid NeverD Harness CLI input frame."));
        server.close();
      });
}

void configureOptions(QCommandLineParser &parser) {
  parser.setApplicationDescription(
      HarnessServer::tr("NeverD Harness headless runtime") + '\n' +
      QCoreApplication::translate(
          "ToolAccessButton", "By default, the model can run commands, change "
                              "files outside the project and use the network "
                              "without asking. It receives the output."));
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addPositionalArgument(
      "command",
      HarnessServer::tr("serve --stdio or run; tools --help; gateway --stdio; "
                        "grok|opencode-go login|use|status|logout; api use") +
          QStringLiteral("; collab listen --collab <file> --project <dir> "
                         "[--once]; collab divide|assign --collab <file> "
                         "--project <dir> --prompt <text>"));
  parser.addOption(
      {"stdio",
       HarnessServer::tr("Serve the Harness protocol on standard streams.")});
  parser.addOption(
      {"data-dir", HarnessServer::tr("Harness data directory."), "directory"});
  parser.addOption({"project",
                    HarnessServer::tr("Existing Harness project for run."),
                    "directory"});
  parser.addOption({"object",
                    HarnessServer::tr("Limit run to this analysis object ID."),
                    "id"});
  parser.addOption(
      {"prompt", HarnessServer::tr("Question to analyze with run."), "text"});
  parser.addOption({"collab",
                    HarnessServer::tr("Trusted JSON profile for run or collab "
                                      "listen|divide|assign. Off by default. "
                                      "No spending limit unless set."),
                    "file"});
  parser.addOption(
      {"once",
       HarnessServer::tr("Exit collab listen after one completed task.")});
  parser.addOption(
      {"ask-expert",
       HarnessServer::tr("Ask or follow up by name without a file or check."),
       "name"});
  parser.addOption(
      {"expert-seconds",
       HarnessServer::tr(
           "Time limit for --ask-expert, including queue time (0: no limit)."),
       "seconds", QString::number(kDefaultExpertSeconds)});
  parser.addOption(
      {"list-experts",
       HarnessServer::tr(
           "List active and recent expert receipts in this chat.")});
  parser.addOption(
      {"read-expert",
       HarnessServer::tr("Read the latest receipt and full answer by name."),
       "name"});
  parser.addOption(
      {"expert",
       HarnessServer::tr(
           "Assign the prompt directly to a named expert. Resume by name."),
       "name"});
  parser.addOption({"batch",
                    HarnessServer::tr("Run a trusted project batch manifest "
                                      "and publish only after full replay."),
                    "manifest"});
  parser.addOption(
      {"recover-crashes",
       HarnessServer::tr("Restart the series worker up to this many times "
                         "during supervised local checks or updates."),
       "count"});
  QCommandLineOption worker("series-worker-pipe");
  worker.setFlags(QCommandLineOption::HiddenFromHelp);
  parser.addOption(worker);
  parser.addOption({"pause-before-repair",
                    HarnessServer::tr("Pause a series before the next repair "
                                      "after a completed repair round.")});
  parser.addOption({"resume-series",
                    HarnessServer::tr("Resume an explicitly paused batch "
                                      "series using its checkpoint SHA-256."),
                    "sha256"});
  parser.addOption({"rollback-release",
                    HarnessServer::tr("Restore the previous batch release only "
                                      "if this release ID is current."),
                    "id"});
  parser.addOption({"check-script",
                    HarnessServer::tr("Absolute path to a trusted local "
                                      "script. Receives the candidate path."),
                    "file"});
  parser.addOption(
      {"deliver",
       HarnessServer::tr(
           "Project-relative UTF-8 file. Replace only after exit code 0."),
       "file"});
  parser.addOption(
      {"attempts",
       HarnessServer::tr(
           "Maximum attempts (0: retry until accepted or stopped)."),
       "count", QString::number(kDefaultExpertAttempts)});
  parser.addOption(
      {"expert-tokens",
       HarnessServer::tr("Token budget across all attempts (0: no limit)."),
       "count", QString::number(kDefaultExpertTokens)});
  parser.addOption(
      {"repair-reserve-tokens",
       HarnessServer::tr("Hold back part of each batch item's --expert-tokens "
                         "until a checked proposal or its replay fails."),
       "count", "0"});
  parser.addOption(
      {"check-timeout-ms",
       HarnessServer::tr("Timeout for each script invocation in milliseconds."),
       "ms", QString::number(plugin::limits::kDefaultActionTimeoutMs)});
  parser.addOption({"language",
                    HarnessServer::tr("Interface language for messages "
                                      "(default: the NeverD workbench's)."),
                    "code"});
  parser.addOption({"eager-tools",
                    HarnessServer::tr("Include all available tool definitions "
                                      "from the start of a headless run.")});
  parser.addOption(
      {"review-all-gaps",
       HarnessServer::tr("Also review reported unknowns and gaps with indirect "
                         "leads once during a headless run.")});
  parser.addOption(
      {"empty-analysis-role",
       HarnessServer::tr("Omit role instructions for analysis nodes. "
                         "Checkpoint instructions remain independent.")});
  parser.addOption(
      {"output-schema",
       HarnessServer::tr(
           "Validate the run's final JSON against a local draft-7 schema."),
       "file"});
}

int connection(const QString &home, const QString &id, const QString &action) {
  QLockFile lock(QDir(home).filePath("agent.lock"));
  lock.setStaleLockTime(0);
  if (action != "status" && (!QDir().mkpath(home) || !lock.tryLock())) {
    qCritical().noquote() << HarnessServer::tr(
        "Close the running Harness or choose another data directory.");
    return 1;
  }
  HarnessController controller(home);
  QString error;
  if (!controller.initializeModelOnly(error)) {
    qCritical().noquote() << error;
    return 1;
  }
  const bool api = id == "api";
  const auto name = subscriptionName(subscriptionFor(id));
  const auto current =
      controller.modelSettings().value("subscription").toString();
  const bool active = api ? current.isEmpty() : current == id;
  const auto other = api ? controller.savedApiSettings()
                         : controller.savedSubscriptions().value(id).toMap();
  const bool configured = active || !other.isEmpty();
  QTextStream out(stdout);
  if (!api && (action == "status" || (action == "logout" && !configured) ||
               (action == "use" && (active || !configured)))) {
    out << (active ? HarnessServer::tr("%1 subscription: configured")
            : configured
                ? HarnessServer::tr("%1 subscription: saved, not active")
                : HarnessServer::tr("%1 subscription: not connected"))
               .arg(name)
        << Qt::endl;
    return action == "use" && !configured ? 1 : 0;
  }

  QEventLoop loop;
  bool saved = false;
  QObject::connect(&controller, &HarnessController::operationError, &loop,
                   [&](const QString &message) {
                     error = message;
                     loop.quit();
                   });
  QObject::connect(&controller, &HarnessController::modelSettingsSaved, &loop,
                   [&] {
                     saved = true;
                     loop.quit();
                   });
  QObject::connect(
      &controller, &HarnessController::subscriptionLoginChanged, &loop, [&] {
        const auto login = controller.subscriptionLogin();
        const auto state = login.value("status").toString();
        if (state == "waiting") {
          out << HarnessServer::tr(
                     "Open %1 and confirm code %2. Do not share it.")
                     .arg(login.value("url").toString(),
                          login.value("code").toString())
              << Qt::endl;
        } else if (state == "failed") {
          error = login.value("message").toString();
          loop.quit();
        } else if (state == "approved") {
          controller.updateModelSettings(login.value("settings").toMap(), {},
                                         false, controller.mcpPath());
        }
      });
  if (action == "logout")
    controller.signOutSubscription(id);
  else if (action == "use") {
    if (active && controller.modelConfigured())
      saved = true;
    else
      controller.updateModelSettings(active ? controller.modelSettings()
                                            : other,
                                     {}, false, controller.mcpPath());
  } else {
    if (id == "opencode-go")
      out << HarnessServer::tr(
                 "Choose a workspace with Go. If Use balance is on, excess "
                 "usage may be charged to your balance.")
          << Qt::endl;
    controller.beginSubscriptionLogin(id);
  }
  if (!saved && error.isEmpty())
    loop.exec();
  // Deletion/revocation of a replaced login may still be in flight.
  QObject::connect(&controller, &HarnessController::credentialChanged, &loop,
                   &QEventLoop::quit);
  while (controller.credentialBusy())
    loop.exec();
  if (!error.isEmpty()) {
    qCritical().noquote() << error;
    return 1;
  }
  out << (api ? HarnessServer::tr("Using custom API settings.")
          : action == "logout"
              ? HarnessServer::tr("Signed out of %1.").arg(name)
              : HarnessServer::tr("%1 subscription: configured").arg(name))
      << Qt::endl;
  return 0;
}

bool expandAnswer(HarnessController &controller, QJsonObject &receipt) {
  if (receipt["status"] != "succeeded" || !receipt["truncated"].toBool())
    return true;
  const auto answer = controller.expertAnswer(
      false, receipt["task_name"].toString(), receipt["job_id"].toString());
  if (answer.isEmpty()) {
    qCritical().noquote() << HarnessServer::tr(
        "Full expert answer unavailable.");
    return false;
  }
  receipt["answer"] = answer;
  receipt.remove("truncated");
  return true;
}

int run(const QString &home, QCommandLineParser &parser) {
  const bool question = parser.isSet("ask-expert");
  const bool direct = question || parser.isSet("expert");
  const bool batch = parser.isSet("batch");
  SeriesPipe pipe;
  QVariantMap assignment;
  if (question) {
    bool tokensOk, secondsOk;
    const auto tokens = parser.value("expert-tokens").toLongLong(&tokensOk);
    const int seconds = parser.value("expert-seconds").toInt(&secondsOk);
    if (!tokensOk || tokens < 0 || tokens > kMaxGoalCounter || !secondsOk ||
        seconds < 0)
      parser.showHelp(2);
    assignment = {{"taskName", parser.value("ask-expert")},
                  {"task", parser.value("prompt")},
                  {"tokenBudget", tokens},
                  {"timeLimitSeconds", seconds}};
  } else if (direct || batch) {
    bool attemptsOk, timeoutOk, tokensOk, reserveOk;
    const int attempts = parser.value("attempts").toInt(&attemptsOk);
    const int timeout = parser.value("check-timeout-ms").toInt(&timeoutOk);
    const auto tokens = parser.value("expert-tokens").toLongLong(&tokensOk);
    const auto reserve =
        parser.value("repair-reserve-tokens").toLongLong(&reserveOk);
    if (!attemptsOk || !timeoutOk || !tokensOk || attempts < 0 ||
        timeout <= 0 || tokens < 0 || !reserveOk || reserve < 0 ||
        (reserve && reserve >= tokens))
      parser.showHelp(2);
    assignment = {{"taskName", parser.value("expert")},
                  {"task", parser.value("prompt")},
                  {"target", parser.value("deliver")},
                  {"script", parser.value("check-script")},
                  {"attempts", attempts},
                  {"timeoutMs", timeout},
                  {"tokenBudget", tokens}};
    if (reserve)
      assignment["repairReserveTokens"] = reserve;
    if (parser.isSet("pause-before-repair"))
      assignment["pauseBeforeRepair"] = true;
    if (parser.isSet("resume-series"))
      assignment["resumeSeries"] = parser.value("resume-series");
  }
  const auto project = parser.value("project");
  const auto object = parser.value("object");
  const auto prompt = parser.value("prompt");
  const auto schemaPath =
      parser.isSet("output-schema") ? parser.value("output-schema") : QString{};
  QLockFile lock(QDir(home).filePath("agent.lock"));
  HarnessController controller(home);
  if (parser.isSet("empty-analysis-role"))
    controller.disableHeadlessAnalysisRole();
  controller.setEagerHeadlessTools(parser.isSet("eager-tools"));
  controller.setHeadlessReviewAllGaps(parser.isSet("review-all-gaps"));
  QString error;
  if (!schemaPath.isNull()) {
    auto schema = AnswerSchema::load(schemaPath, error);
    if (!schema) {
      qCritical().noquote()
          << HarnessServer::tr("Invalid output schema: %1").arg(error);
      return 1;
    }
    controller.setHeadlessOutputSchema(std::move(schema));
  }
  if (!initializeWorkspace(controller, lock, project, error)) {
    qCritical().noquote() << error;
    return 1;
  }
  if (parser.isSet("list-experts")) {
    QTextStream(stdout) << QJsonDocument::fromVariant(controller.expertTeam())
                               .toJson(QJsonDocument::Compact)
                        << Qt::endl;
    return 0;
  }
  if (parser.isSet("read-expert")) {
    auto receipt = controller.expertReceipt(parser.value("read-expert"));
    if (receipt.isEmpty()) {
      qCritical().noquote()
          << HarnessServer::tr("No such expert in this chat.");
      return 1;
    }
    if (!expandAnswer(controller, receipt))
      return 1;
    QTextStream(stdout) << QJsonDocument(receipt).toJson(QJsonDocument::Compact)
                        << Qt::endl;
    return 0;
  }
  if (parser.isSet("rollback-release")) {
    const auto result = controller.rollbackBatch(
        parser.value("batch"), parser.value("rollback-release"), error);
    if (result.isEmpty()) {
      qCritical().noquote() << error;
      return 1;
    }
    QTextStream(stdout) << QJsonDocument(result).toJson(QJsonDocument::Compact)
                        << Qt::endl;
    return 0;
  }
  // A one-shot run cannot wait for a user to resume a saved queue.
  if (controller.queuePaused() && !controller.pendingInputs().isEmpty()) {
    qCritical().noquote() << HarnessServer::tr(
        "Resume or remove the paused requests in Harness before running a new "
        "prompt.");
    return 1;
  }
  QObject::connect(
      &controller, &HarnessController::operationError, &controller,
      [](const auto &message) { qCritical().noquote() << message; });
  if (parser.isSet("collab")) {
    const int status = startCollaboration(controller, parser);
    if (status || parser.positionalArguments().first() == "collab")
      return status;
  }
  // A terminal has no persistent workspace server after exit. Flush the
  // answer immediately, then drain only the accepted background jobs.
  bool answered = direct;
  int exitCode = 0;
  const auto finish = [&] {
    if (answered && !controller.hasExperts())
      QCoreApplication::exit(exitCode);
  };
  QObject::connect(
      &controller, &HarnessController::batchFinished, &controller,
      [&](const QJsonObject &receipt) {
        QTextStream(stdout)
            << QJsonDocument(receipt).toJson(QJsonDocument::Compact)
            << Qt::endl;
        if (receipt["status"] == "paused")
          return QCoreApplication::exit(3);
        QCoreApplication::exit(
            receipt["status"] == "passed" && receipt["accepted"] == true ? 0
                                                                         : 1);
      });
  QObject::connect(&controller, &HarnessController::expertFinished, &controller,
                   [&](QJsonObject receipt) {
                     if (batch)
                       return; // A staged proposal is never the batch result.
                     if (question && !expandAnswer(controller, receipt))
                       exitCode = 1;
                     QTextStream(direct ? stdout : stderr)
                         << QJsonDocument(receipt).toJson(
                                QJsonDocument::Compact)
                         << Qt::endl;
                     const bool succeeded = receipt["status"] == "succeeded";
                     const bool passed = receipt["status"] == "passed";
                     if (question ? !succeeded
                         : direct ? !passed || !receipt["accepted"].toBool()
                                  : !succeeded && !passed)
                       exitCode = 1;
                     finish();
                   });
  QObject::connect(
      &controller, &HarnessController::runFinished, &controller,
      [&, structured = !schemaPath.isNull()](
          const QString &, const QString &text, const QString &error,
          bool cancelled, const QString &reviewError) {
        if (!text.isEmpty() && (!structured || (!cancelled && error.isEmpty())))
          QTextStream(stdout) << text << Qt::endl;
        if (!error.isEmpty())
          qCritical().noquote() << error;
        else if (!reviewError.isEmpty())
          qWarning().noquote()
              << HarnessServer::tr(
                     "Partial result. Evidence review interrupted: %1")
                     .arg(reviewError);
        answered = true;
        if (cancelled || !error.isEmpty())
          exitCode = 1;
        finish();
      });
  bool started = false;
  const auto start = [&] {
    if (started || controller.credentialBusy())
      return;
    started = true;
    if (direct || batch) {
      assignment["projectId"] = controller.activeId();
      assignment["sessionId"] = controller.activeProject().value("sessionId");
      if (batch) {
        const auto manifest = parser.value("batch");
        const auto preview = controller.previewBatch(manifest);
        assignment["manifest"] = manifest;
        assignment["revision"] = preview.value("revision");
        if (preview.isEmpty() ||
            !(parser.isSet("series-worker-pipe")
                  ? controller.startSupervisedBatch(assignment, pipe)
                  : controller.startBatch(false, assignment))) {
          qCritical().noquote()
              << HarnessServer::tr("Cannot start the batch. Review the "
                                   "manifest, model and tool access.");
          QCoreApplication::exit(1);
        }
        return;
      }
      if (!(question ? controller.askExpert(false, assignment)
                     : controller.startExpert(false, assignment))) {
        qCritical().noquote()
            << HarnessServer::tr("Cannot start the expert. Check the model, "
                                 "tool access and agent limits.");
        QCoreApplication::exit(1);
      }
      return;
    }
    controller.setDraft(prompt);
    if (!controller.submitRequest(object, "queue", true))
      QCoreApplication::exit(1);
  };
  QObject::connect(&controller, &HarnessController::credentialChanged,
                   &controller, start);
  QTimer::singleShot(0, &controller, start);
  return QCoreApplication::exec();
}
} // namespace
} // namespace neverd::harness

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  QCoreApplication::setApplicationName("neverd-harness");
  QCoreApplication::setApplicationVersion("0.1.0");
  QCoreApplication::setOrganizationName("NeverSight");
  // Everything after the tools subcommand's "--" belongs to the provider.
  auto args = app.arguments().mid(1);
  int command = 0;
  while (args.value(command) == "--data-dir" ||
         args.value(command) == "--language")
    command += 2;
  if (args.value(command) == "tools") {
    args.removeAt(command);
    QString directory;
    QString language;
    for (int i = 0; i < args.size() && args[i] != "--";) {
      if (args[i] != "--data-dir" && args[i] != "--language") {
        ++i;
        continue;
      }
      auto &value = args[i] == "--language" ? language : directory;
      if (!value.isEmpty() || args.value(i + 1).isEmpty() ||
          args[i + 1] == "--")
        return 2;
      value = args[i + 1];
      args.remove(i, 2);
    }
    neverd::harness::installTranslations(
        language.isEmpty() ? neverd::harness::workbenchLanguage() : language);
    return neverd::harness::runToolCommand(
        neverd::harness::harnessHome(directory), args);
  }
  // Qt builds the help text when registering options. Parse with the same
  // option definitions first so --language also applies to --help and errors.
  QCommandLineParser options;
  neverd::harness::configureOptions(options);
  options.parse(app.arguments());
  neverd::harness::installTranslations(
      options.isSet("language") ? options.value("language")
                                : neverd::harness::workbenchLanguage());
  QCommandLineParser parser;
  neverd::harness::configureOptions(parser);
  parser.process(app);
  const auto commands = parser.positionalArguments();
  const bool question = parser.isSet("ask-expert");
  const bool read = parser.isSet("read-expert");
  const bool list = parser.isSet("list-experts");
  if (question || read || list) {
    if (commands != QStringList{"run"} || parser.value("project").isEmpty() ||
        (question && (parser.value("ask-expert").isEmpty() ||
                      parser.value("prompt").trimmed().isEmpty())) ||
        (read && parser.value("read-expert").isEmpty()) ||
        int(question) + int(read) + int(list) != 1)
      parser.showHelp(2);
    for (const auto &option : parser.optionNames())
      if (option != "language" && option != "data-dir" && option != "project" &&
          option != "list-experts" && option != "read-expert" &&
          option != "ask-expert" &&
          !(question && (option == "prompt" || option == "expert-tokens" ||
                         option == "expert-seconds")))
        parser.showHelp(2);
    return neverd::harness::run(
        neverd::harness::harnessHome(parser.value("data-dir")), parser);
  }
  if (parser.isSet("expert-seconds"))
    parser.showHelp(2);
  if (commands.value(0) == "collab") {
    const auto verb = commands.value(1);
    const bool listen = verb == "listen";
    if (commands.size() != 2 ||
        (!listen && verb != "divide" && verb != "assign") ||
        parser.value("project").isEmpty() || parser.value("collab").isEmpty() ||
        (listen ? parser.isSet("prompt")
                : parser.value("prompt").trimmed().isEmpty()) ||
        (!listen && parser.isSet("once")))
      parser.showHelp(2);
    for (const auto &option : parser.optionNames())
      if (option != "language" && option != "data-dir" && option != "project" &&
          option != "collab" && option != "once" && option != "prompt")
        parser.showHelp(2);
    return neverd::harness::run(
        neverd::harness::harnessHome(parser.value("data-dir")), parser);
  }
  if (parser.isSet("once") ||
      (parser.isSet("collab") &&
       (commands.value(0) != "run" || parser.value("collab").isEmpty() ||
        parser.isSet("batch") || parser.isSet("expert") ||
        parser.isSet("output-schema"))))
    parser.showHelp(2);
  if (commands.value(0) == "api" ||
      neverd::harness::subscriptionFor(commands.value(0)) !=
          neverd::harness::Subscription::None) {
    if (commands.size() != 2 ||
        (commands[0] == "api" && commands[1] != "use") ||
        !QStringList{"login", "use", "status", "logout"}.contains(commands[1]))
      parser.showHelp(2);
    for (const auto &option : parser.optionNames())
      if (option != "language" && option != "data-dir")
        parser.showHelp(2);
    return neverd::harness::connection(
        neverd::harness::harnessHome(parser.value("data-dir")), commands[0],
        commands[1]);
  }
  const bool direct = parser.isSet("expert");
  const bool batch = parser.isSet("batch");
  if ((parser.isSet("resume-series") || parser.isSet("pause-before-repair")) &&
      (!batch || parser.isSet("rollback-release") ||
       (parser.isSet("resume-series") &&
        !neverd::harness::ProjectStore::validHash(
            parser.value("resume-series")))))
    parser.showHelp(2);
  if (parser.isSet("repair-reserve-tokens") &&
      (!batch || !parser.isSet("expert-tokens") ||
       parser.isSet("rollback-release")))
    parser.showHelp(2);
  if (parser.isSet("rollback-release") &&
      (!batch || parser.value("rollback-release").isEmpty() ||
       parser.isSet("attempts") || parser.isSet("expert-tokens") ||
       parser.isSet("check-timeout-ms")))
    parser.showHelp(2);
  if (direct || batch || parser.isSet("check-script") ||
      parser.isSet("deliver") || parser.isSet("attempts") ||
      parser.isSet("expert-tokens") || parser.isSet("check-timeout-ms")) {
    const bool invalid =
        batch ? (direct || parser.isSet("prompt") || parser.isSet("deliver") ||
                 parser.isSet("check-script") ||
                 parser.value("batch").trimmed().isEmpty())
              : (parser.value("expert").isEmpty() ||
                 parser.value("check-script").isEmpty() ||
                 parser.value("deliver").isEmpty());
    if (commands.size() != 1 || commands.front() != "run" || invalid ||
        parser.isSet("object") || parser.isSet("output-schema") ||
        parser.isSet("empty-analysis-role") || parser.isSet("eager-tools") ||
        parser.isSet("review-all-gaps"))
      parser.showHelp(2);
  }
  if (parser.isSet("recover-crashes") || parser.isSet("series-worker-pipe")) {
    const int limit = parser.value("recover-crashes").toInt();
    if (limit <= 0 || !batch || parser.value("project").isEmpty() ||
        parser.isSet("rollback-release") ||
        parser.isSet("pause-before-repair") || parser.isSet("resume-series") ||
        parser.isSet("stdio"))
      parser.showHelp(2);
    if (!parser.isSet("series-worker-pipe"))
      return neverd::harness::superviseSeries(app.arguments().mid(1),
                                              parser.value("project"),
                                              parser.value("batch"), limit);
  }
  const auto home = neverd::harness::harnessHome(parser.value("data-dir"));
  if (commands.size() == 1 &&
      (commands.front() == "serve" || commands.front() == "gateway") &&
      parser.isSet("stdio") && !parser.isSet("project") &&
      !parser.isSet("object") && !parser.isSet("prompt") &&
      !parser.isSet("output-schema") && !parser.isSet("empty-analysis-role") &&
      !parser.isSet("eager-tools") && !parser.isSet("review-all-gaps"))
    return commands.front() == "gateway" ? neverd::harness::runGateway(home)
                                         : neverd::harness::serve(home);
  if (commands.size() == 1 && commands.front() == "run" &&
      !parser.isSet("stdio") && !parser.value("project").isEmpty() &&
      (batch || !parser.value("prompt").trimmed().isEmpty()))
    return neverd::harness::run(home, parser);
  parser.showHelp(2);
}
