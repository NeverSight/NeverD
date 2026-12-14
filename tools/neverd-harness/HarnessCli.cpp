//===- HarnessCli.cpp - Headless NeverD Harness commands ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Serve both Harness frontends or run a request directly from a terminal.

#include "app/HarnessController.h"
#include "bridge/HarnessWorkbench.h"
#include "bridge/HarnessWorkspace.h"
#include "client/HarnessProtocol.h"
#include "platform/AppPaths.h"
#include "platform/Translation.h"
#include "platform/WorkbenchSettings.h"
#include "runtime/AnswerSchema.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QTimer>
#include <cerrno>
#include <cstdio>
#include <memory>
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
constexpr int kClosePollMs = 20;

class HarnessServer final : public QObject {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::HarnessServer)

public:
  HarnessServer(const QString &home, QFile &output)
      : Home(home), Output(output) {}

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
        reject(tr("Incompatible or repeated NeverD Harness CLI initialization."));
        return;
      }
      const auto publish = [this](const auto &message) { post(message); };
      const auto mode = request.value("mode");
      if (mode == "workspace") {
        Workspace = std::make_unique<HarnessWorkspace>(Home, publish);
        QString error;
        if (!Workspace->initialize(
                request.value("project").toString(),
                request.value("interactiveObjectApprovals") == QJsonValue(true),
                error))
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
    post(reply);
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
      qWarning("NeverD Harness CLI could not save the session during shutdown.");
      ExitCode = 1;
    }
    QCoreApplication::exit(ExitCode);
  }

private:
  void post(const QJsonObject &message) {
    if (Closing || ExitCode)
      return;
    auto frame = wire::encode(message);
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
    if (Output.write(frame) != frame.size() || !Output.flush() ||
        message.value("fatal").toBool())
      ExitCode = 1;
  }

  QString Home;
  QFile &Output;
  std::unique_ptr<HarnessWorkspace> Workspace;
  std::unique_ptr<HarnessWorkbench> Workbench;
  bool Closing = false;
  int ExitCode = 0;
};

// Only the reader thread blocks on stdin. Each admitted frame is dispatched
// in the event loop before the reader queues another one.
void readRequests(HarnessServer &server) {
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
      const auto document = wire::decode(pending.first(end + 1));
      if (!document.isObject()) {
        invalid = true;
        break;
      }
      pending.remove(0, end + 1);
      QMetaObject::invokeMethod(
          &server,
          [&server, request = document.object()] { server.dispatch(request); },
          Qt::BlockingQueuedConnection);
    }
  }
  QMetaObject::invokeMethod(
      &server,
      [&server, invalid] {
        if (invalid)
          server.reject(
              HarnessServer::tr("Invalid NeverD Harness CLI input frame."));
        server.close();
      },
      Qt::QueuedConnection);
}

int serve(const QString &home) {
#ifdef Q_OS_WIN
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#else
  std::signal(SIGPIPE, SIG_IGN);
#endif
  QFile output;
  if (!output.open(stdout, QIODevice::WriteOnly)) {
    qCritical("Cannot open NeverD Harness CLI output.");
    return 1;
  }
  HarnessServer server(home, output);
  std::thread reader([&server] { readRequests(server); });
  const auto result = QCoreApplication::exec();
  reader.join();
  return result;
}

int run(const QString &home, const QCommandLineParser &parser) {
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
      qCritical().noquote() << "Invalid output schema:" << error;
      return 1;
    }
    controller.setHeadlessOutputSchema(std::move(schema));
  }
  if (!initializeWorkspace(controller, lock, project, error)) {
    qCritical().noquote() << error;
    return 1;
  }
  QObject::connect(
      &controller, &HarnessController::operationError, &controller,
      [](const auto &message) { qCritical().noquote() << message; });
  QObject::connect(
      &controller, &HarnessController::runFinished, &controller,
      [structured = !schemaPath.isNull()](const QString &, const QString &text,
                                          const QString &error, bool cancelled,
                                          const QString &reviewError) {
        if (!text.isEmpty() && (!structured || (!cancelled && error.isEmpty())))
          QTextStream(stdout) << text << Qt::endl;
        if (!error.isEmpty())
          qCritical().noquote() << error;
        else if (!reviewError.isEmpty())
          qWarning().noquote()
              << "Partial result. Evidence review interrupted:" << reviewError;
        QCoreApplication::exit(cancelled || !error.isEmpty() ? 1 : 0);
      });
  bool started = false;
  const auto start = [&] {
    if (started || controller.credentialBusy())
      return;
    started = true;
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
  QCommandLineParser parser;
  parser.setApplicationDescription("NeverD Harness headless runtime");
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addPositionalArgument("command", "serve --stdio or run");
  parser.addOption({"stdio", "Serve the Harness protocol on standard streams."});
  parser.addOption({"data-dir", "Harness data directory.", "directory"});
  parser.addOption({"project", "Existing Harness project for run.", "directory"});
  parser.addOption({"object", "Limit run to this analysis object ID.", "id"});
  parser.addOption({"prompt", "Question to analyze with run.", "text"});
  parser.addOption({"language",
                    "Interface language for messages (default: the NeverD "
                    "workbench's).",
                    "code"});
  parser.addOption({"eager-tools",
                    "Include all available tool definitions from "
                    "the start of a headless run."});
  parser.addOption({"review-all-gaps",
                    "Also review reported unknowns and gaps with indirect "
                    "leads once during a headless run."});
  parser.addOption({"empty-analysis-role",
                    "Omit role instructions for analysis nodes. "
                    "Checkpoint instructions remain independent."});
  parser.addOption(
      {"output-schema",
       "Validate the run's final JSON against a local draft-7 schema.",
       "file"});
  parser.process(app);
  neverd::harness::installTranslations(parser.isSet("language")
                                         ? parser.value("language")
                                         : neverd::harness::workbenchLanguage());
  const auto commands = parser.positionalArguments();
  const auto home = neverd::harness::harnessHome(parser.value("data-dir"));
  if (commands.size() == 1 && commands.front() == "serve" &&
      parser.isSet("stdio") && !parser.isSet("project") &&
      !parser.isSet("object") && !parser.isSet("prompt") &&
      !parser.isSet("output-schema") && !parser.isSet("empty-analysis-role") &&
      !parser.isSet("eager-tools") && !parser.isSet("review-all-gaps"))
    return neverd::harness::serve(home);
  if (commands.size() == 1 && commands.front() == "run" &&
      !parser.isSet("stdio") && !parser.value("project").isEmpty() &&
      !parser.value("prompt").trimmed().isEmpty())
    return neverd::harness::run(home, parser);
  parser.showHelp(2);
}
