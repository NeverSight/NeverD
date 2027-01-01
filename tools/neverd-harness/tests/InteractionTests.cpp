//===- InteractionTests.cpp - Investigation interaction contracts --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "Config.h"
#include "app/ConversationTitle.h"
#include "app/HarnessController.h"
#include "app/HarnessWorkbenchController.h"
#include "client/HarnessProcess.h"
#include "client/HarnessProtocol.h"
#include "client/WorkspaceClient.h"
#include "common/binary/ResourceLimits.h"
#include "models/ProviderCodec.h"
#include "platform/AppPaths.h"
#include "project/ConversationInput.h"
#include "project/EvidenceStore.h"
#include "project/ProjectStore.h"
#include "project/ResearchPlan.h"
#include "runtime/ChangeReview.h"
#include "runtime/ContextUsage.h"
#include "runtime/EvidenceCapture.h"
#include "runtime/WorkerSession.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>
#include <QUuid>
#include <QtTest>

using namespace neverd::harness;
namespace {
class ModelServer final : public QObject {
public:
  QTcpServer Listener;
  QList<QJsonObject> Requests;
  QList<QPointer<QTcpSocket>> Sockets;
  ModelServer() {
    Listener.listen(QHostAddress::LocalHost);
    connect(&Listener, &QTcpServer::newConnection, this, [this] {
      auto *socket = Listener.nextPendingConnection();
      auto bytes = std::make_shared<QByteArray>();
      connect(socket, &QTcpSocket::readyRead, this, [this, socket, bytes] {
        *bytes += socket->readAll();
        const auto end = bytes->indexOf("\r\n\r\n");
        if (end < 0)
          return;
        qsizetype length = 0;
        for (const auto &line : bytes->left(end).split('\n'))
          if (line.toLower().startsWith("content-length:"))
            length = line.mid(15).trimmed().toLongLong();
        if (bytes->size() < end + 4 + length)
          return;
        Requests.append(
            QJsonDocument::fromJson(bytes->mid(end + 4, length)).object());
        Sockets.append(socket);
        socket->disconnect(this);
      });
    });
  }
  ModelProfile
  profile(ModelProtocol protocol = ModelProtocol::Responses) const {
    ModelProfile profile;
    profile.Protocol = protocol;
    profile.Model = "mock";
    profile.BaseUrl =
        QString("http://127.0.0.1:%1/%2")
            .arg(Listener.serverPort())
            .arg(protocol == ModelProtocol::Responses  ? "responses"
                 : protocol == ModelProtocol::Messages ? "messages"
                                                       : "chat/completions");
    return profile;
  }
  void respond(int index, ModelProtocol protocol, const QString &text,
               const QStringList &calls = {}, const QJsonObject &arguments = {},
               const QString &idSuffix = "-id") {
    QJsonObject value;
    QJsonArray content, tools;
    const auto encodedArguments = QString::fromUtf8(
        QJsonDocument(arguments).toJson(QJsonDocument::Compact));
    if (protocol == ModelProtocol::Responses) {
      if (!text.isEmpty())
        content.append(QJsonObject{
            {"type", "message"},
            {"role", "assistant"},
            {"content", QJsonArray{QJsonObject{{"type", "output_text"},
                                               {"text", text}}}}});
      for (const auto &name : calls)
        content.append(QJsonObject{{"type", "function_call"},
                                   {"call_id", name + idSuffix},
                                   {"name", name},
                                   {"arguments", encodedArguments}});
      value = {{"status", "completed"},
               {"output", content},
               {"usage", QJsonObject{{"input_tokens", 20},
                                     {"output_tokens", 10},
                                     {"input_tokens_details",
                                      QJsonObject{{"cached_tokens", 12}}}}}};
    } else if (protocol == ModelProtocol::Messages) {
      if (!text.isEmpty())
        content.append(QJsonObject{{"type", "text"}, {"text", text}});
      for (const auto &name : calls)
        content.append(QJsonObject{{"type", "tool_use"},
                                   {"id", name + idSuffix},
                                   {"name", name},
                                   {"input", arguments}});
      value = {
          {"id", "turn"},
          {"type", "message"},
          {"role", "assistant"},
          {"content", content},
          {"stop_reason", calls.isEmpty() ? "end_turn" : "tool_use"},
          {"usage", QJsonObject{{"input_tokens", 20}, {"output_tokens", 10}}}};
    } else {
      for (const auto &name : calls)
        tools.append(QJsonObject{
            {"id", name + idSuffix},
            {"type", "function"},
            {"function",
             QJsonObject{{"name", name}, {"arguments", encodedArguments}}}});
      QJsonObject message{{"role", "assistant"}, {"content", text}};
      if (!tools.isEmpty())
        message["tool_calls"] = tools;
      value = {{"choices", QJsonArray{QJsonObject{
                               {"message", message},
                               {"finish_reason",
                                calls.isEmpty() ? "stop" : "tool_calls"}}}},
               {"usage",
                QJsonObject{{"prompt_tokens", 20}, {"completion_tokens", 10}}}};
    }
    sendJson(index, value);
  }
  void cutOff(int index, ModelProtocol protocol, const QString &text) {
    if (protocol == ModelProtocol::Responses) {
      const QJsonObject message{
          {"type", "message"},
          {"role", "assistant"},
          {"content",
           QJsonArray{QJsonObject{{"type", "output_text"}, {"text", text}}}}};
      sendJson(
          index,
          {{"status", "incomplete"},
           {"incomplete_details", QJsonObject{{"reason", "max_output_tokens"}}},
           {"output",
            QJsonArray{QJsonObject{{"type", "reasoning"},
                                   {"encrypted_content", "private-draft"}},
                       message}}});
    } else if (protocol == ModelProtocol::Messages) {
      sendJson(index, {{"stop_reason", "max_tokens"},
                       {"content", QJsonArray{QJsonObject{{"type", "text"},
                                                          {"text", text}}}}});
    } else {
      const QJsonObject choice{
          {"finish_reason", "length"},
          {"message", ProviderCodec::message("assistant", text)}};
      sendJson(index, {{"choices", QJsonArray{choice}}});
    }
  }
  void sendJson(int index, const QJsonObject &value, int status = 200) {
    const auto data = QJsonDocument(value).toJson(QJsonDocument::Compact);
    auto *socket = Sockets[index].data();
    socket->write("HTTP/1.1 " + QByteArray::number(status) +
                  " Reply\r\nContent-Type: "
                  "application/json\r\nConnection: close\r\nContent-Length: " +
                  QByteArray::number(data.size()) + "\r\n\r\n" + data);
    socket->disconnectFromHost();
  }
};

QJsonArray longTranscript() {
  QJsonArray rows;
  for (int i = 0; i < 18; ++i)
    rows.append(QJsonObject{
        {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"role", i % 2 ? "assistant" : "user"},
        {"status", i % 2 ? "succeeded" : "saved"},
        {"text", QString("第%1行:").arg(i) + QString(kMaxStateBytes / 8, 'a')},
        {"objectId", ""},
        {"createdAt", "2026-12-14T10:00:00.123Z"}});
  return rows;
}
} // namespace
class InteractionTests final : public QObject {
  Q_OBJECT
private slots:
  void toolCenterSharesGrantsWithModelSteps() {
    QTemporaryDir directory;
    ModelServer server;
    const auto home = directory.filePath("tool home");
    QString error;
    WorkspaceClient workspace(home);
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    auto executable = QDir(QCoreApplication::applicationDirPath())
                          .filePath("NeverDHarnessFixtureMcp");
#ifdef Q_OS_WIN
    executable += ".exe";
#endif
    const auto result = workspace.manageTools(
        {"add-mcp", "docs", "--", executable, "--file", "private argument"});
    QVERIFY2(!result.contains("error"),
             qPrintable(result.value("error").toString()));
    QCOMPARE(result.value("providers").toList().size(), 1);
    const auto config =
        QJsonDocument::fromJson(result.value("gateway").toString().toUtf8());
    const auto gateway = config["mcpServers"]["neverd"].toObject();
    QCOMPARE(gateway["command"].toString(), findHarnessCliExecutable());
    QCOMPARE(gateway["args"].toArray(),
             (QJsonArray{"gateway", "--stdio", "--data-dir", home}));
    QVERIFY(!QJsonDocument::fromVariant(result).toJson().contains(
        "private argument"));
    QVERIFY(workspace.manageTools({"add-mcp", "docs", "--", executable})
                .contains("error"));
    QVERIFY(workspace.createProject("Hub", directory.filePath("project")));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    const auto grant = [&](const QString &action, const QString &consumer) {
      return !workspace.manageTools({action, "docs", consumer})
                  .contains("error");
    };
    const auto visible = [&](int index) {
      return QJsonDocument(server.Requests[index]["tools"].toArray())
          .toJson()
          .contains("docs__read_cfg");
    };
    QVERIFY(grant("grant", "external"));
    workspace.setDraft("Check the tool list");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    QVERIFY(!visible(0));
    server.respond(0, ModelProtocol::Responses, "No grant");
    QTRY_VERIFY(!workspace.running());

    QVERIFY(grant("grant", "agent"));
    workspace.setDraft("Read the fixture");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 2);
    QVERIFY(visible(1));
    server.respond(1, ModelProtocol::Responses, {}, {"docs__read_cfg"});
    QTRY_COMPARE(server.Requests.size(), 3);
    const auto input =
        QJsonDocument(server.Requests[2]["input"].toArray()).toJson();
    QVERIFY(input.contains("neverd://result/1"));
    QVERIFY(!input.contains("private argument"));

    // Revoke after the model sees the frozen set but before its next call.
    QVERIFY(grant("revoke", "agent"));
    server.respond(2, ModelProtocol::Responses, {}, {"docs__read_cfg"}, {},
                   "-again");
    QTRY_COMPARE(server.Requests.size(), 4);
    QVERIFY(!visible(3));
    QVERIFY(QJsonDocument(server.Requests[3]["input"].toArray())
                .toJson()
                .contains("revoked"));
    server.respond(3, ModelProtocol::Responses, "Done");
    QTRY_VERIFY(!workspace.running());
    QVERIFY(grant("grant", "agent"));
    QVERIFY(workspace.updateToolAccess("read-only"));
    workspace.setDraft("Check the tool list again");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 5);
    QVERIFY(!visible(4));
    server.respond(4, ModelProtocol::Responses, "No external tools");
    QTRY_VERIFY(!workspace.running());
    QVERIFY(workspace.manageTools({"remove", "docs"})
                .value("providers")
                .toList()
                .isEmpty());
    QVERIFY(workspace.prepareClose());
  }
  void fetchModelsThroughTheWorkspaceBeforeSavingSettings() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ModelServer server;
    WorkspaceClient workspace(directory.path());
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    const auto saved = workspace.modelSettings();
    QSignalSpy done(&workspace, &WorkspaceClient::modelListResolved);
    workspace.requestModelList(
        42, {{"url", server.profile().BaseUrl}, {"protocol", "responses"}}, {},
        false);
    QTRY_COMPARE(server.Requests.size(), 1);
    const QJsonObject effort{
        {"supported_levels", QJsonArray{"low", "high", "max"}},
        {"default_level", "high"}};
    const QJsonObject model{{"id", "sample"},
                            {"context_window", 65536},
                            {"max_output_tokens", 4096},
                            {"effort", effort}};
    server.sendJson(0, {{"data", QJsonArray{model}}});
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done[0][0].toInt(), 42);
    const auto models = done[0][1].toList();
    QCOMPARE(models.size(), 1);
    QCOMPARE(models.front().toMap()["id"].toString(), "sample");
    QCOMPARE(models.front().toMap()["contextTokens"].toInt(), 65536);
    const auto caps = models.front().toMap()["capabilities"].toMap();
    QCOMPARE(caps["max_output_tokens"].toInt(), 4096);
    QCOMPARE(QJsonObject::fromVariantMap(caps["effort"].toMap()), effort);
    QVERIFY(done[0][2].toString().isEmpty());
    QCOMPARE(workspace.modelSettings(), saved);
    QVERIFY(workspace.prepareClose());
  }

  void toolAccessAppliesToMainAndSideRequests() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ModelServer server;
    QVERIFY(server.Listener.isListening());
    const auto home = directory.filePath("home");
    QString error;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QCOMPARE(workspace.toolAccess(), "full");
      QVERIFY(!workspace.updateToolAccess("anything"));
      QCOMPARE(workspace.toolAccess(), "full");
      QVERIFY(workspace.createProject("Notes", directory.filePath("notes")));
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      QVERIFY(workspace.updateToolAccess("read-only"));
      QCOMPARE(workspace.toolAccess(), "read-only");
      workspace.setDraft("Read the project index");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      const auto tools =
          QJsonDocument(server.Requests[0]["tools"].toArray()).toJson();
      QVERIFY(tools.contains("list_objects"));
      QVERIFY(!tools.contains("write_report"));
      QVERIFY(!tools.contains("add_analysis_object"));
      QVERIFY(!tools.contains("run_python"));
      QVERIFY(!tools.contains("spawn_subagent"));
      QVERIFY(!workspace.updateToolAccess("full"));
      QCOMPARE(workspace.toolAccess(), "read-only");
      // A saved prompt takes effect next turn, not midway through a tool loop.
      const QString extra = "Start with a one-line summary.";
      QVERIFY(workspace.updateAdditionalInstructions(extra));
      QCOMPARE(workspace.additionalInstructions(), extra);
      // The model can return a name it saw on a previous turn.
      server.respond(0, ModelProtocol::Responses, {}, {"write_report"});
      QTRY_COMPARE(server.Requests.size(), 2);
      QVERIFY(!server.Requests[1]["instructions"].toString().contains(extra));
      QVERIFY(QJsonDocument(server.Requests[1]["input"].toArray())
                  .toJson()
                  .contains("tool_absent_from_step"));
      server.respond(1, ModelProtocol::Responses, "No changes made.");
      QTRY_VERIFY(!workspace.running());

      QVERIFY(workspace.createSideChat());
      QVERIFY(workspace.updateToolAccess("chat-only"));
      QVERIFY(!workspace.startGoal("Review", 0, 3));
      workspace.sideChat()->setDraft("Summarize this chat");
      QVERIFY(workspace.sendSideRequest());
      QTRY_COMPARE(server.Requests.size(), 3);
      QVERIFY(server.Requests[2]["tools"].toArray().isEmpty());
      QCOMPARE(server.Requests[2]["instructions"].toString().count(extra), 1);
      QVERIFY(!workspace.updateToolAccess("full"));
      server.respond(2, ModelProtocol::Responses, "Summary");
      QTRY_VERIFY(!workspace.sideChat()->running());
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize({}, error), qPrintable(error));
    QCOMPARE(reopened.toolAccess(), "chat-only");
    reopened.setDraft("Only use this chat");
    QVERIFY(reopened.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 4);
    QVERIFY(server.Requests[3]["tools"].toArray().isEmpty());
    reopened.setDraft("Waiting");
    QVERIFY(reopened.submitRequest("", "queue"));
    reopened.cancelRun();
    QTRY_VERIFY(!reopened.running());
    QVERIFY(reopened.queuePaused());
    QVERIFY(!reopened.updateToolAccess("full"));
    QCOMPARE(reopened.toolAccess(), "chat-only");
    const auto queued = reopened.pendingInputs();
    QCOMPARE(queued.size(), 1);
    reopened.discardQueuedInput(queued.first().toMap()["id"].toString());
    reopened.attachSelection("Excerpt", "Context", false);
    reopened.setDraft("Summarize this excerpt.");
    QVERIFY(reopened.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 5);
    QVERIFY(server.Requests[4]["tools"].toArray().isEmpty());
    server.respond(4, ModelProtocol::Responses, {}, {"write_report"});
    QTRY_VERIFY(!reopened.running());
    QCOMPARE(server.Requests.size(), 5);
    QVERIFY(reopened.updateToolAccess("full"));
    QVERIFY(!reopened.autoAddAnalysisObjects());
    QVERIFY(reopened.prepareClose());
  }

  void dependencyImportsRespectWorkspaceApprovals() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVERIFY(QDir(directory.path()).mkdir("bin"));
    ModelServer server;
    QVERIFY(server.Listener.isListening());
    const auto home = directory.filePath("agent");
    const auto first = directory.filePath("first");
    const auto second = directory.filePath("second");
    const auto binary = [&](const QString &name) {
      QFile file(directory.filePath("bin/" + name));
      return file.open(QIODevice::WriteOnly) && file.write("fixture") == 7
                 ? file.fileName()
                 : QString{};
    };
    const auto source = binary("program.exe");
    const auto dependency = binary("child.dll");
    const auto denied = binary("denied.dll");
    const auto cancelled = binary("cancelled.dll");
    const auto automatic = binary("auto.dll");
    QVERIFY(!source.isEmpty() && !dependency.isEmpty() && !denied.isEmpty() &&
            !cancelled.isEmpty() && !automatic.isEmpty());

    QString error;
    WorkspaceClient workspace(home);
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(!workspace.autoAddAnalysisObjects());
    QVERIFY(workspace.createProject("First", first));
    const auto firstId = workspace.activeId();
    workspace.addObject(source);
    QTRY_VERIFY(!workspace.selectedObjectId().isEmpty());
    const auto sourceId = workspace.selectedObjectId();
    QVERIFY(workspace.createProject("Second", second));
    const auto secondId = workspace.activeId();
    QVERIFY(workspace.selectProject(firstId));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));

    const auto propose = [&](int index, const QString &path) {
      server.respond(index, ModelProtocol::Responses, {},
                     {"add_analysis_object"},
                     {{"path", path},
                      {"source_object_id", sourceId},
                      {"reason", "Imported by program.exe"}},
                     QString::number(index));
    };
    const auto output = [&](int index, const QString &tool) {
      for (const auto &entry : server.Requests.at(index)["input"].toArray()) {
        const auto item = entry.toObject();
        if (item["type"] == "function_call_output" &&
            item["call_id"] == tool + QString::number(index - 1))
          return QJsonDocument::fromJson(item["output"].toString().toUtf8())
              .object();
      }
      return QJsonObject{};
    };
    const auto pending = [&] {
      return workspace.analysisObjectApprovals().value(0).toMap();
    };
    const auto objectCount = [&](const QString &path) {
      QString issue;
      const auto project = ProjectStore::open(path, issue);
      return project ? project->Objects.size() : qsizetype{-1};
    };

    QVERIFY(workspace.createSession(firstId));
    const auto mainId = workspace.activeProject()["sessionId"].toString();
    QVERIFY(!mainId.isEmpty());
    workspace.setDraft("Trace the dependency");
    QVERIFY(workspace.sendRequest(sourceId));
    QTRY_COMPARE(server.Requests.size(), 1);
    QVERIFY(QJsonDocument(server.Requests[0]["tools"].toArray())
                .toJson()
                .contains("add_analysis_object"));
    propose(0, "CHILD.DLL");
    QTRY_COMPARE(workspace.analysisObjectApprovals().size(), 1);
    QCOMPARE(pending()["project"].toString(), "First");
    QCOMPARE(pending()["projectId"].toString(), firstId);
    QCOMPARE(pending()["sessionId"].toString(), mainId);
    QVERIFY(pending().contains("sideChatId"));
    QVERIFY(pending()["sideChatId"].toString().isEmpty());
    QCOMPARE(pending()["source"].toString(), "program.exe");
    QVERIFY(QFileInfo(pending()["path"].toString()) == QFileInfo(dependency));
    QCOMPARE(server.Requests.size(), 1);
    QCOMPARE(objectCount(first), 1);
    QVERIFY(workspace.selectProject(secondId));
    const auto approval = pending()["id"].toString();
    QVERIFY(!workspace.resolveAnalysisObjectApproval("wrong-id", true));
    QVERIFY(workspace.resolveAnalysisObjectApproval(approval, true));
    QVERIFY(!workspace.resolveAnalysisObjectApproval(approval, true));
    QTRY_COMPARE(server.Requests.size(), 2);
    const auto added = output(1, "add_analysis_object");
    const auto dependencyId = added["objectId"].toString();
    QVERIFY(!dependencyId.isEmpty());
    QCOMPARE(added["decision"].toString(), "approved");
    QCOMPARE(objectCount(first), 2);
    QCOMPARE(objectCount(second), 0);
    QCOMPARE(workspace.activeId(), secondId);

    server.respond(
        1, ModelProtocol::Responses, {}, {"spawn_subagent"},
        {{"object_id", dependencyId}, {"task", "Analyze child.dll"}});
    QTRY_COMPARE(server.Requests.size(), 3);
    QVERIFY(QJsonDocument(server.Requests[2])
                .toJson()
                .contains(dependencyId.toUtf8()));
    propose(2, "denied.dll");
    QTRY_COMPARE(workspace.analysisObjectApprovals().size(), 1);
    QCOMPARE(pending()["source"].toString().toLower(), "child.dll");
    QVERIFY(workspace.resolveAnalysisObjectApproval(pending()["id"].toString(),
                                                    false));
    QTRY_COMPARE(server.Requests.size(), 4);
    QVERIFY(output(3, "add_analysis_object")["error"].toString().contains(
        "declined"));
    QCOMPARE(objectCount(first), 2);
    server.respond(3, ModelProtocol::Responses, "Dependency inspected");
    QTRY_COMPARE(server.Requests.size(), 5);
    QVERIFY(workspace.selectProject(firstId));
    server.respond(4, ModelProtocol::Responses, "Dependency inspected");
    QTRY_VERIFY(!workspace.running());

    workspace.setDraft("Cancel an unanswered approval");
    QVERIFY(workspace.sendRequest(sourceId));
    QTRY_COMPARE(server.Requests.size(), 6);
    propose(5, "cancelled.dll");
    QTRY_COMPARE(workspace.analysisObjectApprovals().size(), 1);
    const auto cancelledId = pending()["id"].toString();
    workspace.cancelRun();
    QTRY_VERIFY(!workspace.running());
    QVERIFY(workspace.analysisObjectApprovals().isEmpty());
    QVERIFY(!workspace.resolveAnalysisObjectApproval(cancelledId, true));
    QCOMPARE(objectCount(first), 2);

    QVERIFY(workspace.createSideChat());
    const auto sideId = workspace.sideChat()->id();
    workspace.sideChat()->setDraft("Review the dependency in a side chat");
    QVERIFY(workspace.sendSideRequest());
    QTRY_COMPARE(server.Requests.size(), 7);
    propose(6, "denied.dll");
    QTRY_COMPARE(workspace.analysisObjectApprovals().size(), 1);
    QCOMPARE(pending()["projectId"].toString(), firstId);
    QCOMPARE(pending()["sessionId"].toString(), mainId);
    QCOMPARE(pending()["sideChatId"].toString(), sideId);
    QVERIFY(workspace.resolveAnalysisObjectApproval(pending()["id"].toString(),
                                                    false));
    QTRY_COMPARE(server.Requests.size(), 8);
    server.respond(7, ModelProtocol::Responses, "Side request declined");
    QTRY_VERIFY(!workspace.sideChat()->running());
    QCOMPARE(objectCount(first), 2);

    QVERIFY(workspace.updateWorkspaceSettings(false, false, "", true));
    workspace.setDraft("Continue with automatic approval");
    QVERIFY(workspace.sendRequest(sourceId));
    QTRY_COMPARE(server.Requests.size(), 9);
    propose(8, "auto.dll");
    QTRY_COMPARE(server.Requests.size(), 10);
    QCOMPARE(output(9, "add_analysis_object")["decision"].toString(),
             "automatic");
    QVERIFY(workspace.analysisObjectApprovals().isEmpty());
    QCOMPARE(objectCount(first), 3);
    server.respond(9, ModelProtocol::Responses,
                   "Automatic dependency inspected");
    QTRY_VERIFY(!workspace.running());

    QJsonObject defaults;
    QVERIFY(ProjectStore::readJson(QDir(home).filePath("config.json"), defaults,
                                   error));
    QVERIFY(defaults["autoAddAnalysisObjects"].toBool());

    // An explicit project prompt takes precedence over a permissive default.
    // The ordinary decisions above did not silently change that default.
    const auto mode = [&] {
      return workspace.activeProject()["objectApprovalMode"].toString();
    };
    QCOMPARE(mode(), "inherit");
    QVERIFY(workspace.updateProjectWorkspaceSettings(false, false, "", true,
                                                     firstId, "ask"));
    workspace.setDraft("Decide for this project");
    QVERIFY(workspace.sendRequest(sourceId));
    QTRY_COMPARE(server.Requests.size(), 11);
    propose(10, "cancelled.dll");
    QTRY_COMPARE(workspace.analysisObjectApprovals().size(), 1);
    const auto remembered = pending()["id"].toString();
    QVERIFY(workspace.selectProject(secondId));
    QVERIFY(!workspace.rememberAnalysisObjectApproval(cancelledId, false));
    QVERIFY(workspace.rememberAnalysisObjectApproval(remembered, false));
    QVERIFY(!workspace.rememberAnalysisObjectApproval(remembered, true));
    QTRY_COMPARE(server.Requests.size(), 12);
    QVERIFY(output(11, "add_analysis_object")["error"].toString().contains(
        "declined"));
    QCOMPARE(mode(), "inherit");
    QCOMPARE(workspace.activeId(), secondId);
    server.respond(11, ModelProtocol::Responses,
                   "Staying with existing objects");
    QVERIFY(workspace.selectProject(firstId));
    QTRY_VERIFY(!workspace.running());
    QCOMPARE(mode(), "deny");
    // A denied import remains an error to the model, not a failed tool
    // in the user's activity summary. Check saved as well as live decisions.
    const auto checkDeclined = [&] {
      const auto message = workspace.messages().last().toMap();
      const auto usage = message["turnUsage"].toMap();
      QCOMPARE(usage["failedTools"].toInt(), 0);
      QCOMPARE(usage["effort"].toMap()["reason"].toString(), "object_declined");
      const auto records = workspace.execution(message["runId"].toString());
      QCOMPARE(records.size(), 1);
      const auto row = records.first().toMap();
      QCOMPARE(row["state"].toString(), "skipped");
      QCOMPARE(row["result"].toMap()["error_code"].toString(), "denied");
    };
    checkDeclined();

    // Subsequent requests are declined, without a second prompt or a write.
    workspace.setDraft("Use the saved preference");
    QVERIFY(workspace.sendRequest(sourceId));
    QTRY_COMPARE(server.Requests.size(), 13);
    propose(12, "denied.dll");
    QTRY_COMPARE(server.Requests.size(), 14);
    QVERIFY(output(13, "add_analysis_object")["error"].toString().contains(
        "declined"));
    QVERIFY(workspace.analysisObjectApprovals().isEmpty());
    QCOMPARE(objectCount(first), 3);
    server.respond(13, ModelProtocol::Responses, "Not added");
    QTRY_VERIFY(!workspace.running());
    checkDeclined();

    // Explicitly revert to the default ask policy, then opt in on a side chat.
    QVERIFY(workspace.updateProjectWorkspaceSettings(false, false, "", false,
                                                     firstId, "inherit"));
    QVERIFY(!workspace.autoAddAnalysisObjects());
    QVERIFY(workspace.selectSideChat(sideId));
    workspace.sideChat()->setDraft("Remember this decision");
    QVERIFY(workspace.sendSideRequest());
    QTRY_COMPARE(server.Requests.size(), 15);
    propose(14, "denied.dll");
    QTRY_COMPARE(workspace.analysisObjectApprovals().size(), 1);
    QCOMPARE(pending()["sideChatId"].toString(), sideId);
    QVERIFY(workspace.rememberAnalysisObjectApproval(pending()["id"].toString(),
                                                     true));
    QTRY_COMPARE(server.Requests.size(), 16);
    QCOMPARE(output(15, "add_analysis_object")["decision"].toString(),
             "approved");
    server.respond(15, ModelProtocol::Responses, "This addition was approved");
    QTRY_VERIFY(!workspace.sideChat()->running());
    QCOMPARE(mode(), "allow");
    QCOMPARE(objectCount(first), 4);
    QVERIFY(!workspace.autoAddAnalysisObjects());
    workspace.setDraft("Apply the project's saved choice");
    QVERIFY(workspace.sendRequest(sourceId));
    QTRY_COMPARE(server.Requests.size(), 17);
    propose(16, "cancelled.dll");
    QTRY_COMPARE(server.Requests.size(), 18);
    QCOMPARE(output(17, "add_analysis_object")["decision"].toString(),
             "automatic");
    QVERIFY(workspace.analysisObjectApprovals().isEmpty());
    QCOMPARE(objectCount(first), 5);
    server.respond(17, ModelProtocol::Responses, "Done");
    QTRY_VERIFY(!workspace.running());
    QVERIFY(workspace.prepareClose());
    QJsonObject config;
    QVERIFY(ProjectStore::readJson(QDir(home).filePath("config.json"), config,
                                   error));
    QVERIFY(!config["autoAddAnalysisObjects"].toBool());
    QCOMPARE(config["projectObjectApprovals"].toObject().size(), 1);
  }

  void projectObjectApprovalIsPrivateAndResettable() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto home = directory.filePath("settings");
    const auto project = directory.filePath("project");
    const auto other = directory.filePath("other");
    QString error;
    QString projectId;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Report", project));
      projectId = workspace.activeId();
      QVERIFY(!workspace.autoAddAnalysisObjects());
      QCOMPARE(workspace.activeProject()["objectApprovalMode"].toString(),
               "inherit");
      QVERIFY(!workspace.updateProjectWorkspaceSettings(false, false, "", true,
                                                        projectId, "invalid"));
      QVERIFY(!workspace.autoAddAnalysisObjects());
      QVERIFY(workspace.updateProjectWorkspaceSettings(false, false, "", false,
                                                       projectId, "allow"));
      QVERIFY(workspace.createProject("Report", other));
      QCOMPARE(workspace.activeProject()["objectApprovalMode"].toString(),
               "inherit");
      // A stale settings form may not write to another project.
      QVERIFY(!workspace.updateProjectWorkspaceSettings(false, false, "", true,
                                                        projectId, "deny"));
      QVERIFY(!workspace.autoAddAnalysisObjects());
      QVERIFY(workspace.prepareClose());
    }
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.selectProject(projectId));
      QCOMPARE(workspace.activeProject()["objectApprovalMode"].toString(),
               "allow");
      QVERIFY(workspace.updateProjectWorkspaceSettings(false, false, "", false,
                                                       projectId, "inherit"));
      QCOMPARE(workspace.activeProject()["objectApprovalMode"].toString(),
               "inherit");
      QJsonObject config;
      QVERIFY(ProjectStore::readJson(QDir(home).filePath("config.json"), config,
                                     error));
      QVERIFY(config["projectObjectApprovals"].toObject().isEmpty());
      QVERIFY(workspace.updateProjectWorkspaceSettings(false, false, "", false,
                                                       projectId, "deny"));
      QVERIFY(workspace.removeProject(project));
      QVERIFY(workspace.openProject(project));
      QCOMPARE(workspace.activeId(), projectId);
      QCOMPARE(workspace.activeProject()["objectApprovalMode"].toString(),
               "inherit");
      QVERIFY(workspace.prepareClose());
    }
  }

  void projectHasIndependentConversations() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto home = directory.filePath("home");
    const auto folder = directory.filePath("project");
    QString error;
    WorkspaceClient workspace(home);
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Study", folder));
    workspace.setDraft("First question");
    QVERIFY(workspace.saveRequest(""));
    const auto sessions =
        workspace.projects().first().toMap()["sessions"].toList();
    QCOMPARE(sessions.size(), 1);
    QCOMPARE(sessions.first().toMap()["title"].toString(), "First question");
    QCOMPARE(workspace.activeProject()["sessionTitle"].toString(),
             "First question");
    QVERIFY(workspace.prepareClose());
  }

  void relatedChatsKeepEvidenceBoundToItsObject() {
    QTemporaryDir dir;
    QString error;
    const auto folder = dir.filePath("project");
    auto project = ProjectStore::create(folder, "Reading", error);
    QVERIFY2(project, qPrintable(error));
    const auto uuid = [] {
      return QUuid::createUuid().toString(QUuid::WithoutBraces);
    };
    const AnalysisObject first{uuid(), "Notes", "a", QString(64, 'a')};
    const AnalysisObject second{uuid(), "Notes", "b", QString(64, 'b')};
    project->Objects = {first, second};
    QVERIFY(ProjectStore::save(*project, error));
    SessionIndex index;
    const auto same = uuid();
    index.Ids.append({same, uuid(), uuid()});
    const auto missing = uuid();
    for (const auto &session : index.Ids) {
      const auto &object = session == index.Ids.at(2) ? second : first;
      const auto address = session == index.Ids.last() ? "0x24" : "0x20";
      auto record = EvidenceStore::descriptor(
          *project, object, uuid(), "sample", {{"address", address}}, {});
      QVERIFY(EvidenceStore::save(*project, record, "private content", error));
      const auto prompt =
          ConversationInput::capture("Question", object.Id).message();
      // Each capture has a different ID. The other link has the same
      // spelling in all sessions, but there is no such evidence on disk.
      const auto text = QString("[1](nd-evidence://%1) [2](nd-evidence://%2)")
                            .arg(record["id"].toString(), missing);
      auto reply =
          ConversationInput::capture(text, object.Id).message("succeeded");
      reply["role"] = "assistant";
      QJsonObject chat;
      QVERIFY(ProjectStore::readConversation(*project, chat, error, session));
      chat["messages"] = QJsonArray{prompt, reply};
      QVERIFY(ProjectStore::saveConversation(*project, chat, error, session));
    }
    QVERIFY(index.save(*project, error));
    WorkspaceClient workspace(dir.filePath("home"));
    QVERIFY2(workspace.initialize(folder, error), qPrintable(error));
    const auto matches = workspace.relatedChats();
    QCOMPARE(matches.size(), 1);
    const auto hit = matches.first().toMap();
    QCOMPARE(hit["id"].toString(), same);
    QVERIFY(hit["detail"].toString().contains("0x20"));
    QVERIFY(workspace.evidence().isEmpty());
  }

  void relatedChatsUseConfirmedReferencesOnly() {
    QTemporaryDir dir;
    ModelServer server;
    WorkspaceClient workspace(dir.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", dir.filePath("project")));
    const auto project = workspace.activeId();
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    QVERIFY(workspace.updateMemorySettings(true, false));
    const auto send = [&](const QString &excerpt) {
      const auto next = server.Requests.size() + 1;
      workspace.attachSelection(excerpt, "Note", false);
      workspace.setDraft("What changed?");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), next);
      server.respond(next - 1, ModelProtocol::Responses, "Private reply");
      QTRY_VERIFY(!workspace.running());
    };
    send("Room A");
    send("Room B");
    const auto question = workspace.messages().at(2).toMap()["id"];
    QVERIFY(workspace.renameSession(project, "", "", "Original"));
    QVERIFY(workspace.createSession(project));
    send("Room B annex");
    workspace.attachSelection("Room B", "Draft", false);
    QVERIFY(workspace.relatedChats().isEmpty());
    QVERIFY(workspace.createSession(project));
    const auto current = workspace.activeProject()["sessionId"].toString();
    send("Room B");
    send("Room B");
    workspace.setDraft("Unsent note");
    const auto matches = workspace.relatedChats();
    QCOMPARE(matches.size(), 1);
    const auto hit = matches.first().toMap();
    QCOMPARE(hit["id"].toString(), QString{});
    QCOMPARE(hit["title"].toString(), QString("Original"));
    QCOMPARE(hit["question"], question);
    QCOMPARE(hit["count"].toInt(), 1);
    QVERIFY(!QJsonDocument::fromVariant(matches).toJson().contains(
        "Private reply"));
    QCOMPARE(workspace.activeProject()["sessionId"].toString(), current);
    QCOMPARE(workspace.draft(), QString("Unsent note"));
    QCOMPARE(server.Requests.size(), 5);
    QVERIFY(workspace.archiveSession(project, ""));
    QVERIFY(workspace.relatedChats().isEmpty());
  }

  void independentPassagesStayWithAnswerVersions() {
    QTemporaryDir dir;
    ModelServer server;
    const auto home = dir.filePath("home");
    const auto project = dir.filePath("project");
    const auto protocol = ModelProtocol::Responses;
    QString error;
    QVariantMap original;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Notes", project));
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      workspace.setDraft("Private main question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      server.respond(0, protocol,
                     "Sensitive prefix. Round down. Private suffix.");
      QTRY_VERIFY(!workspace.running());
      const auto row = [&] { return workspace.messages().at(1).toMap(); };
      const auto id = row()["id"].toString();
      original = {{"messageId", id},
                  {"version", 1},
                  {"start", 18},
                  {"text", "Round down."},
                  {"prefix", "Sensitive prefix. "},
                  {"suffix", " Private suffix."}};
      const auto thread = [&](const QString &action,
                              const QString &draft = QString{}) {
        return workspace.passageThread(
            {{"action", action}, {"anchor", original}, {"draft", draft}});
      };
      const auto opened = thread("open");
      QVERIFY2(!opened["id"].toString().isEmpty(),
               qPrintable(opened["error"].toString()));
      QCOMPARE(server.Requests.size(), 1);
      workspace.setDraft("Unsent main draft");
      QVERIFY(!thread("save", "Why?").contains("error"));
      QCOMPARE(thread("open")["draft"].toString(), "Why?");
      QTRY_VERIFY(row()["hasFollowUpDraft"].toBool());
      QSignalSpy updates(&workspace, &WorkspaceClient::passageUpdated);
      const auto started = thread("send", "Why?");
      QVERIFY2(started["busy"].toBool(),
               qPrintable(started["error"].toString()));
      QTRY_COMPARE(server.Requests.size(), 2);
      QVERIFY(!workspace.running());
      const auto request = server.Requests.at(1);
      const auto body = QJsonDocument(request).toJson();
      QVERIFY(body.contains("Round down.") && body.contains("Why?"));
      QVERIFY(!body.contains("Sensitive prefix") &&
              !body.contains("Private suffix"));
      QVERIFY(!body.contains("Private main question") &&
              !body.contains("Unsent main draft"));
      QVERIFY(!request.contains("previous_response_id"));
      QVERIFY(request["tools"].toArray().isEmpty());
      QVERIFY(thread("open")["busy"].toBool());
      server.respond(1, protocol, "Only in this thread.");
      QTRY_VERIFY(!updates.isEmpty() &&
                  !updates.last().at(0).toMap()["busy"].toBool());
      QTRY_COMPARE(row()["followUpCount"].toInt(), 1);
      QCOMPARE(workspace.messages().size(), 2);
      QCOMPARE(workspace.draft(), "Unsent main draft");
      QVERIFY(workspace.sideChats().isEmpty());
      const auto answered = thread("open");
      QCOMPARE(answered["id"], opened["id"]);
      QCOMPARE(
          answered["history"].toList().first().toMap()["answer"].toString(),
          "Only in this thread.");
      QCOMPARE(answered["draft"].toString(), QString{});
      // Explicitly quote back. No surrounding text should be in the main
      // prompt.
      workspace.attachAnchoredPassage(original, "Quote", false);
      QTRY_COMPARE(workspace.draftContext().size(), 1);
      QCOMPARE(workspace.draftContext()
                   .first()
                   .toMap()["passage"]
                   .toMap()["prefix"]
                   .toString(),
               "Sensitive prefix. ");
      workspace.setDraft("Continue the main answer");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 3);
      const auto main = QJsonDocument(server.Requests.at(2)).toJson();
      QVERIFY(!main.contains("Only in this thread.") && !main.contains("Why?"));
      QVERIFY(!main.contains("passage") && !main.contains("messageId"));
      // Independent transport: cancelling the follow-up must not cancel the
      // main question.
      QVERIFY(thread("send", "Give an example")["busy"].toBool());
      QTRY_COMPARE(server.Requests.size(), 4);
      QVERIFY(QJsonDocument(server.Requests.at(3))
                  .toJson()
                  .contains("Only in this thread."));
      QCOMPARE(thread("cancel")["draft"].toString(), "Give an example");
      QVERIFY(workspace.running());
      server.respond(2, protocol, "Main answer is done.");
      QTRY_VERIFY(!workspace.running());
      QVERIFY(workspace.regenerateAnswer(id, false));
      QTRY_COMPARE(server.Requests.size(), 5);
      server.respond(4, protocol, "Round down.");
      QTRY_VERIFY(!workspace.running());
      QTRY_COMPARE(row()["replyVersion"].toInt(), 2);
      QVERIFY(!row().contains("followUpCount"));
      QVERIFY(thread("open").contains("error"));
      QVERIFY(workspace.selectReplyVersion(row()["id"].toString(), 0, false));
      QTRY_COMPARE(row()["followUpCount"].toInt(), 1);
      QCOMPARE(thread("open")["draft"].toString(), "Give an example");
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(project, error), qPrintable(error));
    const auto saved =
        reopened.passageThread({{"action", "open"}, {"anchor", original}});
    QCOMPARE(saved["history"].toList().size(), 1);
    QCOMPARE(saved["draft"].toString(), "Give an example");
    QCOMPARE(server.Requests.size(), 5);

    // A rejected request is not an answer. Preserve both the old answer
    // and the current question; do not replay it on the user's behalf.
    QSignalSpy rejected(&reopened, &WorkspaceClient::passageUpdated);
    const auto retry = reopened.passageThread({{"action", "send"},
                                               {"anchor", original},
                                               {"id", saved["id"]},
                                               {"draft", saved["draft"]}});
    QVERIFY(retry["busy"].toBool());
    QTRY_COMPARE(server.Requests.size(), 6);
    server.sendJson(5, {{"error", QJsonObject{{"message", "denied"}}}}, 400);
    QTRY_VERIFY(!rejected.isEmpty() &&
                !rejected.last().at(0).toMap()["busy"].toBool());
    const auto errorState = rejected.last().at(0).toMap();
    QVERIFY(!errorState["error"].toString().isEmpty());
    QCOMPARE(errorState["draft"], saved["draft"]);
    QCOMPARE(errorState["history"], saved["history"]);
    QCOMPARE(server.Requests.size(), 6);
    QVERIFY(reopened.prepareClose());
  }

  void editTranscript_data() {
    QTest::addColumn<bool>("side");
    QTest::newRow("main") << false;
    QTest::newRow("side") << true;
  }
  void editTranscript() {
    QFETCH(bool, side);
    QTemporaryDir directory;
    ModelServer server;
    const auto home = directory.filePath("home");
    const auto project = directory.filePath("project");
    QString error;
    const QString question = "Revised question";
    const QString reply = "Two lines:\n    **revised**  ";
    const auto protocol = ModelProtocol::Responses;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Notes", project));
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      if (side)
        QVERIFY(workspace.createSideChat());
      auto *chat = side ? workspace.sideChat() : nullptr;
      QCOMPARE(bool(chat), side);
      const auto messages = [&] {
        return chat ? chat->messages() : workspace.messages();
      };
      const auto running = [&] {
        return chat ? chat->running() : workspace.running();
      };
      const auto setDraft = [&](const QString &text) {
        if (chat)
          chat->setDraft(text);
        else
          workspace.setDraft(text);
      };
      const auto edit = [&](int index, const QString &text) {
        const auto id = messages().at(index).toMap()["id"].toString();
        return workspace.editMessage(id, text, side);
      };
      setDraft("Old question");
      QVERIFY(side ? workspace.sendSideRequest() : workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      QTRY_VERIFY(running());
      QTRY_COMPARE(messages().size(), 2);
      QVERIFY(!edit(1, "Not in flight"));
      server.respond(0, protocol, "Old reply");
      QTRY_VERIFY(!running());
      setDraft("Later question");
      QVERIFY(side ? workspace.sendSideRequest() : workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 2);
      server.respond(1, protocol, "Later reply");
      QTRY_VERIFY(!running());
      const auto original = messages();
      QCOMPARE(original.size(), 4);
      setDraft("Keep this draft");
      QVERIFY(!edit(0, "  "));
      QVERIFY(edit(0, question));
      QVERIFY(edit(1, reply));
      QTRY_COMPARE(messages()[1].toMap()["text"].toString(), reply);
      QCOMPARE(messages()[0].toMap()["text"].toString(), question);
      QVERIFY(messages()[0].toMap()["edited"].toBool());
      QVERIFY(messages()[1].toMap()["edited"].toBool());
      for (int i : {0, 1}) {
        auto expected = original.at(i).toMap();
        expected["text"] = i ? reply : question;
        expected["edited"] = true;
        QCOMPARE(messages().at(i).toMap(), expected);
      }
      workspace.attachPassage("reply", "Quoted excerpt", side,
                              original[3].toMap()["id"].toString(), 6);
      QCOMPARE(messages().mid(2), original.mid(2));
      QCOMPARE(chat ? chat->draft() : workspace.draft(), "Keep this draft");
      QCOMPARE(server.Requests.size(), 2);
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(project, error), qPrintable(error));
    auto *chat = side ? reopened.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    const auto restored = chat ? chat->messages() : reopened.messages();
    QCOMPARE(restored.size(), 4);
    QCOMPARE(restored[0].toMap()["text"].toString(), question);
    QCOMPARE(restored[1].toMap()["text"].toString(), reply);
    const auto context = chat ? chat->draftContext() : reopened.draftContext();
    QCOMPARE(context.size(), 1);
    const auto anchor = context.front().toMap()["passage"].toMap();
    QCOMPARE(anchor["messageId"], restored[3].toMap()["id"]);
    QCOMPARE(anchor["start"].toInt(), 6);
    QVERIFY(restored[1].toMap()["edited"].toBool());
    QVERIFY(side ? reopened.sendSideRequest() : reopened.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 3);
    const auto input = server.Requests[2]["input"].toArray();
    QVERIFY(input.contains(ProviderCodec::message("user", question)));
    QVERIFY(input.contains(ProviderCodec::message("assistant", reply)));
    const auto serialized = QJsonDocument(input).toJson();
    QVERIFY(serialized.contains("Quoted excerpt"));
    QVERIFY(!serialized.contains("messageId"));
    QVERIFY(!serialized.contains("passage"));
    QVERIFY(!serialized.contains("Old question"));
    QVERIFY(!serialized.contains("Old reply"));
    QVERIFY(serialized.contains("Later reply"));
    server.respond(2, protocol, "Done");
    QTRY_VERIFY(!(chat ? chat->running() : reopened.running()));
    const auto sent = chat ? chat->messages() : reopened.messages();
    QCOMPARE(sent.size(), 6);
    QCOMPARE(sent[4].toMap()["context"].toList(), context);
    QVERIFY(reopened.prepareClose());
  }

  void resendWithinConversation_data() { editTranscript_data(); }
  void resendWithinConversation() {
    QFETCH(bool, side);
    QTemporaryDir temporary;
    ModelServer server;
    const auto home = temporary.filePath("home");
    const auto project = temporary.filePath("project");
    const auto protocol = ModelProtocol::Responses;
    QString error, session, sideId;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Notes", project));
      QVERIFY(workspace.updateMemorySettings(true, false));
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      if (side)
        QVERIFY(workspace.createSideChat());
      auto *chat = side ? workspace.sideChat() : nullptr;
      QCOMPARE(bool(chat), side);
      session = workspace.activeProject()["sessionId"].toString();
      if (chat)
        sideId = chat->id();
      const auto rows = [&] {
        return chat ? chat->messages() : workspace.messages();
      };
      const auto running = [&] {
        return chat ? chat->running() : workspace.running();
      };
      const auto draft = [&](const QString &text) {
        if (chat)
          chat->setDraft(text);
        else
          workspace.setDraft(text);
      };
      const auto send = [&](const QString &text) {
        draft(text);
        return side ? workspace.sendSideRequest() : workspace.sendRequest("");
      };
      const auto id = [&](int i) {
        return rows().at(i).toMap()["id"].toString();
      };
      workspace.attachSelection("Recorded deadline", "Project notes", side);
      QVERIFY(send("A question"));
      QTRY_COMPARE(server.Requests.size(), 1);
      QTRY_COMPARE(rows().size(), 2);
      QVERIFY(!workspace.regenerateAnswer(id(1), side));
      server.respond(0, protocol, "Original answer");
      QTRY_VERIFY(!running());
      QVERIFY(send("Follow-up"));
      QTRY_COMPARE(server.Requests.size(), 2);
      server.respond(1, protocol, "Later answer");
      QTRY_VERIFY(!running());
      const auto old = rows();
      QCOMPARE(old.size(), 4);
      const auto prompt = id(0);
      const auto answer = id(1);
      draft("My unsent draft");
      workspace.attachPassage("reply", "Later answer", side, id(3), 0);
      const auto attachments =
          chat ? chat->draftContext() : workspace.draftContext();
      QCOMPARE(attachments.size(), 1);
      QVERIFY(!workspace.editAndResend(prompt, "  ", side));
      QVERIFY(!workspace.editAndResend(answer, "Wrong role", side));
      QVERIFY(!workspace.regenerateAnswer(prompt, side));
      QVERIFY(workspace.editAndResend(prompt, "Edited question", side));
      QTRY_COMPARE(server.Requests.size(), 3);
      QVERIFY(!workspace.regenerateAnswer(answer, side));
      const auto input =
          QJsonDocument(server.Requests[2]["input"].toArray()).toJson();
      QVERIFY(input.contains("Edited question"));
      QVERIFY(input.contains("Recorded deadline"));
      QVERIFY(!input.contains("A question"));
      QVERIFY(!input.contains("Original answer"));
      QVERIFY(!input.contains("Later answer"));
      QVERIFY(!input.contains("My unsent draft"));
      server.sendJson(
          2, {{"error", QJsonObject{{"message", "Unavailable choice"}}}}, 400);
      QTRY_VERIFY(!running());
      QTRY_COMPARE(rows().size(), 2);
      QCOMPARE(rows().last().toMap()["status"].toString(), "failed");
      QCOMPARE(rows().last().toMap()["replyVersion"].toInt(), 2);
      const auto failed = id(1);
      QVERIFY(workspace.regenerateAnswer(failed, side));
      QTRY_COMPARE(server.Requests.size(), 4);
      QVERIFY(!workspace.selectReplyVersion(id(1), 0, side));
      const auto retry =
          QJsonDocument(server.Requests[3]["input"].toArray()).toJson();
      QVERIFY(retry.contains("Edited question"));
      QVERIFY(retry.contains("Recorded deadline"));
      QVERIFY(!retry.contains("Unavailable choice"));
      server.respond(3, protocol, "New answer");
      QTRY_VERIFY(!running());
      QTRY_COMPARE(rows().last().toMap()["text"].toString(), "New answer");
      QCOMPARE(rows().last().toMap()["replyVersion"].toInt(), 3);
      QCOMPARE(rows().last().toMap()["replyVersionCount"].toInt(), 3);
      QVERIFY(!workspace.selectReplyVersion(failed, 0, side));
      QVERIFY(!workspace.selectReplyVersion(id(1), 3, side));
      QVERIFY(!workspace.selectReplyVersion(id(1), -1, side));

      // A failed publication must not leave the router following a
      // different answer from the one still visible to the user.
      const auto owner = side ? sideId : session;
      const auto root = QDir(project).filePath(".nd-harness");
      const auto directory =
          owner.isEmpty() ? root : root + "/sessions/" + owner;
      const auto record = directory + "/router/conversation.json";
      const auto context = directory + "/router/context.json";
      QJsonObject history, restored;
      QVERIFY2(ProjectStore::readJson(context, history, error),
               qPrintable(error));
      const auto visible = rows();
      QVERIFY(QFile::rename(record, record + ".saved"));
      QVERIFY(QDir().mkdir(record));
      QVERIFY(!workspace.selectReplyVersion(id(1), 0, side));
      QCOMPARE(rows(), visible);
      QVERIFY(ProjectStore::readJson(context, restored, error));
      QCOMPARE(restored, history);
      QVERIFY(QDir().rmdir(record));
      QVERIFY(QFile::rename(record + ".saved", record));
      QVERIFY(workspace.selectReplyVersion(id(1), 0, side));
      QTRY_COMPARE(rows().size(), 4);
      QCOMPARE(id(0), prompt);
      QCOMPARE(id(1), answer);
      QCOMPARE(rows().mid(2), old.mid(2));
      QVERIFY(workspace.selectReplyVersion(answer, 1, side));
      QTRY_COMPARE(rows().size(), 2);
      QCOMPARE(id(1), failed);
      QVERIFY(workspace.selectReplyVersion(failed, 2, side));
      QCOMPARE(chat ? chat->draft() : workspace.draft(), "My unsent draft");
      QCOMPARE(chat ? chat->draftContext() : workspace.draftContext(),
               attachments);
      QCOMPARE(server.Requests.size(), 4);
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(project, error), qPrintable(error));
    auto *chat = side ? reopened.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    QCOMPARE(reopened.activeProject()["sessionId"].toString(), session);
    if (chat)
      QCOMPARE(chat->id(), sideId);
    const auto restored = chat ? chat->messages() : reopened.messages();
    QCOMPARE(restored.size(), 2);
    QCOMPARE(restored.last().toMap()["text"].toString(), "New answer");
    QCOMPARE(restored.last().toMap()["replyVersionCount"].toInt(), 3);
    QCOMPARE(chat ? chat->draft() : reopened.draft(), "My unsent draft");
    // Export the displayed thread, never the flattened on-disk alternatives.
    const auto markdown = [&] {
      return reopened.sessionMarkdown(reopened.activeId(), session, sideId);
    };
    const auto latest = markdown();
    QVERIFY(latest.contains("New answer"));
    QVERIFY(!latest.contains("Original answer"));
    QVERIFY(!latest.contains("Later answer"));
    QVERIFY(!latest.contains("Unavailable choice"));
    QVERIFY(!latest.contains("My unsent draft"));
    QVERIFY(reopened.selectReplyVersion(
        restored.last().toMap()["id"].toString(), 0, side));
    const auto earlier = markdown();
    QVERIFY(earlier.contains("Original answer"));
    QVERIFY(earlier.contains("Later answer"));
    QVERIFY(!earlier.contains("New answer"));
    QVERIFY(side ? reopened.sendSideRequest() : reopened.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 5);
    const auto request =
        QJsonDocument(server.Requests.last()["input"].toArray()).toJson();
    QVERIFY(request.contains("Original answer"));
    QVERIFY(request.contains("Recorded deadline"));
    QVERIFY(request.contains("Follow-up"));
    QVERIFY(!request.contains("New answer"));
    QVERIFY(!request.contains("Edited question"));
    QVERIFY(!request.contains("Unavailable choice"));
    server.respond(4, protocol, "Done");
    QTRY_VERIFY(!(chat ? chat->running() : reopened.running()));
    QVERIFY(reopened.prepareClose());
  }

  void resendFromUpdate_data() {
    QTest::addColumn<int>("wire");
    QTest::addColumn<bool>("side");
    QTest::newRow("main") << int(ModelProtocol::Responses) << false;
    QTest::newRow("side") << int(ModelProtocol::Responses) << true;
    QTest::newRow("chat") << int(ModelProtocol::ChatCompletions) << false;
    QTest::newRow("chat-side") << int(ModelProtocol::ChatCompletions) << true;
    QTest::newRow("messages") << int(ModelProtocol::Messages) << false;
    QTest::newRow("messages-side") << int(ModelProtocol::Messages) << true;
  }
  void resendFromUpdate() {
    QFETCH(bool, side);
    QFETCH(int, wire);
    const auto protocol = ModelProtocol(wire);
    QTemporaryDir directory;
    ModelServer server;
    const auto home = directory.filePath("home");
    const auto project = directory.filePath("project");
    QString error, session, sideId, oldAnswer, revisedAnswer;
    const auto request = [&] {
      const auto field =
          protocol == ModelProtocol::Responses ? "input" : "messages";
      return QJsonDocument(server.Requests.last()[field].toArray()).toJson();
    };
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Calendar", project));
      QVERIFY(workspace.updateMemorySettings(true, false));
      QVERIFY(workspace.updateModelSettings(
          server.profile(protocol).toJson().toVariantMap(), "", false, ""));
      if (side)
        QVERIFY(workspace.createSideChat());
      auto *chat = side ? workspace.sideChat() : nullptr;
      QCOMPARE(bool(chat), side);
      session = workspace.activeProject()["sessionId"].toString();
      if (chat)
        sideId = chat->id();
      const auto rows = [&] {
        return chat ? chat->messages() : workspace.messages();
      };
      const auto running = [&] {
        return chat ? chat->running() : workspace.running();
      };
      const auto draft = [&](const QString &text) {
        if (chat)
          chat->setDraft(text);
        else
          workspace.setDraft(text);
      };
      const auto send = [&](const QString &text) {
        draft(text);
        return side ? workspace.sendSideRequest() : workspace.sendRequest("");
      };
      const auto row = [&](int index) { return rows().at(index).toMap(); };
      QVERIFY(send("Earlier topic"));
      QTRY_COMPARE(server.Requests.size(), 1);
      server.respond(0, protocol, "Earlier reply");
      QTRY_VERIFY(!running());
      QVERIFY(send("Plan a visit"));
      QTRY_COMPARE(server.Requests.size(), 2);
      QTRY_COMPARE(rows().size(), 4);
      const auto run = row(3)["runId"].toString();
      // The first two corrections look identical. Target the second by ID.
      for (int i = 0; i < 3; ++i) {
        draft(i == 2 ? "Later correction" : "Visit on Thursday");
        if (i == 1)
          workspace.attachSelection("Saved route", "Map", side);
        QVERIFY(workspace.steerDraft("", run, side));
        QTRY_COMPARE(server.Requests.size(), 3 + i);
      }
      server.respond(4, protocol, "Obsolete itinerary");
      QTRY_VERIFY(!running());
      QVERIFY(send("Later question"));
      QTRY_COMPARE(server.Requests.size(), 6);
      server.respond(5, protocol, "Later reply");
      QTRY_VERIFY(!running());
      QTRY_COMPARE(rows().size(), 9);
      const auto old = rows();
      oldAnswer = row(3)["id"].toString();
      const auto edited = row(5)["id"].toString();
      QVERIFY(row(5)["canResend"].toBool());
      draft("Private draft");
      workspace.attachSelection("Draft only", "Do not send", side);
      QVERIFY(workspace.editAndResend(edited, "  Change to Friday", side));
      QVERIFY(!workspace.editAndResend(edited, "Duplicate", side));
      QTRY_COMPARE(server.Requests.size(), 7);
      const auto input = request();
      for (const auto *text :
           {"Earlier topic", "Earlier reply", "Plan a visit",
            "Visit on Thursday", "  Change to Friday", "Saved route"})
        QCOMPARE(input.count(text), 1);
      QVERIFY(input.indexOf("Visit on Thursday") <
              input.indexOf("  Change to Friday"));
      for (const auto *text :
           {"Later correction", "Obsolete itinerary", "Later question",
            "Later reply", "Private draft", "Draft only", "Duplicate"})
        QVERIFY(!input.contains(text));
      server.respond(6, protocol, "Friday plan");
      QTRY_VERIFY(!running());
      QTRY_COMPARE(rows().size(), 6);
      QCOMPARE(rows().mid(0, 2), old.mid(0, 2));
      QCOMPARE(row(3)["replyVersion"].toInt(), 2);
      QCOMPARE(row(5)["text"].toString(), "  Change to Friday");
      QCOMPARE(row(5)["inputKind"].toString(), "steer");
      QVERIFY(!row(5).contains("runId"));
      QVERIFY(!row(3)["runId"].toString().isEmpty());
      QVERIFY(row(3)["runId"].toString() != run);
      revisedAnswer = row(3)["id"].toString();
      QVERIFY(!workspace.editAndResend(edited, "Stale", side));
      // Retry the complete current turn, not just its initial question.
      QVERIFY(workspace.regenerateAnswer(revisedAnswer, side));
      QTRY_COMPARE(server.Requests.size(), 8);
      QCOMPARE(request().count("Change to Friday"), 1);
      QVERIFY(!request().contains("Friday plan"));
      server.respond(7, protocol, "Alternative plan");
      QTRY_VERIFY(!running());
      QVERIFY(workspace.selectReplyVersion(row(3)["id"].toString(), 0, side));
      QTRY_COMPARE(rows().size(), 9);
      QCOMPARE(rows().mid(4), old.mid(4));
      QVERIFY(workspace.selectReplyVersion(oldAnswer, 1, side));
      QTRY_COMPARE(rows().size(), 6);
      QCOMPARE(server.Requests.size(), 8);
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(project, error), qPrintable(error));
    auto *chat = side ? reopened.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    QCOMPARE(reopened.activeProject()["sessionId"].toString(), session);
    if (chat)
      QCOMPARE(chat->id(), sideId);
    const auto selected = chat ? chat->messages() : reopened.messages();
    QCOMPARE(selected.size(), 6);
    QCOMPARE(selected[3].toMap()["id"].toString(), revisedAnswer);
    QCOMPARE(selected[3].toMap()["replyVersionCount"].toInt(), 3);
    QCOMPARE(chat ? chat->draft() : reopened.draft(), "Private draft");
    QVERIFY(side ? reopened.sendSideRequest() : reopened.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 9);
    const auto input = request();
    for (const auto *text :
         {"Plan a visit", "Visit on Thursday", "Saved route",
          "Change to Friday", "Friday plan", "Private draft", "Draft only"})
      QCOMPARE(input.count(text), 1);
    for (const auto *text :
         {"Later correction", "Alternative plan", "Later reply"})
      QVERIFY(!input.contains(text));
    server.respond(8, protocol, "Done");
    QTRY_VERIFY(!(chat ? chat->running() : reopened.running()));
    QVERIFY(reopened.prepareClose());
  }

  void editSteeredTurn_data() { editTranscript_data(); }
  void editSteeredTurn() {
    QFETCH(bool, side);
    QTemporaryDir directory;
    ModelServer server;
    const auto home = directory.filePath("home");
    const auto project = directory.filePath("project");
    QString error;
    const QString prompt = "When is the meeting?";
    const QString updated = "Move it to Friday.";
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Notes", project));
      QVERIFY(workspace.updateMemorySettings(true, false));
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      if (side)
        QVERIFY(workspace.createSideChat());
      auto *chat = side ? workspace.sideChat() : nullptr;
      QCOMPARE(bool(chat), side);
      const auto draft = [&](const QString &text) {
        if (chat)
          chat->setDraft(text);
        else
          workspace.setDraft(text);
      };
      const auto rows = [&] {
        return side ? chat->messages() : workspace.messages();
      };
      draft(prompt);
      QVERIFY(side ? workspace.sendSideRequest() : workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      const auto run = rows()[1].toMap()["runId"].toString();
      // Identical text, different row. In storage both updates follow the
      // answer, while the transcript draws both of them before the answer.
      draft(prompt);
      workspace.attachSelection("Original notes", "Calendar", side);
      QVERIFY(workspace.steerDraft("", run, side));
      QTRY_COMPARE(server.Requests.size(), 2);
      QTRY_COMPARE(rows().size(), 3);
      const auto id = rows()[2].toMap()["id"].toString();
      QVERIFY(!workspace.editMessage(id, "While running", side));
      // The model already received this input. Even before the next
      // autosave, reopening must not mistake it for an undelivered update.
      const auto stored = ProjectStore::open(project, error);
      QVERIFY2(stored, qPrintable(error));
      const auto session =
          chat ? chat->id() : workspace.activeProject()["sessionId"].toString();
      QJsonObject record;
      QVERIFY2(ProjectStore::readConversation(*stored, record, error, session),
               qPrintable(error));
      const auto applied = record["messages"].toArray().at(2).toObject();
      QCOMPARE(applied["id"].toString(), id);
      QCOMPARE(applied["status"].toString(), "saved");
      draft("Send two invitations.");
      QVERIFY(workspace.steerDraft("", run, side));
      QTRY_COMPARE(server.Requests.size(), 3);
      server.respond(2, ModelProtocol::Responses, "Schedule");
      QTRY_VERIFY(!(chat ? chat->running() : workspace.running()));
      const auto before = rows();
      QCOMPARE(before.size(), 4);
      draft("Keep my draft.");
      QVERIFY(!workspace.editMessage(id, "  ", side));
      QVERIFY(workspace.editMessage(id, updated, side));
      auto expected = before;
      auto revised = before[2].toMap();
      revised["text"] = updated;
      revised["edited"] = true;
      expected[2] = revised;
      QTRY_COMPARE(rows(), expected);
      QVERIFY(workspace.editMessage(before[1].toMap()["id"].toString(),
                                    "Edited answer", side));
      const auto preview = workspace.previewNextContext(side);
      const auto sources = preview["sources"].toList();
      QCOMPARE(sources.size(), 4);
      QCOMPARE(sources[2].toMap()["id"].toString(), id);
      QCOMPARE(sources[2].toMap()["kind"].toString(), "full");
      QVERIFY(sources[2].toMap()["edited"].toBool());
      QCOMPARE(server.Requests.size(), 3);
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(project, error), qPrintable(error));
    auto *chat = side ? reopened.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    const auto restored = chat ? chat->messages() : reopened.messages();
    QCOMPARE(restored.size(), 4);
    QCOMPARE(restored[2].toMap()["text"].toString(), updated);
    QCOMPARE(chat ? chat->draft() : reopened.draft(), "Keep my draft.");
    QVERIFY(side ? reopened.sendSideRequest() : reopened.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 4);
    const auto request =
        QJsonDocument(server.Requests.last()["input"].toArray()).toJson();
    QCOMPARE(request.count(prompt.toUtf8()), 1);
    QCOMPARE(request.count(updated.toUtf8()), 1);
    QCOMPARE(request.count("Original notes"), 1);
    QCOMPARE(request.count("Send two invitations."), 1);
    QVERIFY(request.indexOf(prompt.toUtf8()) <
            request.indexOf(updated.toUtf8()));
    QVERIFY(request.indexOf(updated.toUtf8()) <
            request.indexOf("Send two invitations."));
    QVERIFY(request.indexOf("Send two invitations.") <
            request.indexOf("Edited answer"));
    server.respond(3, ModelProtocol::Responses, "All set");
    QTRY_VERIFY(!(chat ? chat->running() : reopened.running()));
    QVERIFY(reopened.prepareClose());
  }

  void restoreSteeredAnswer_data() { editTranscript_data(); }
  void restoreSteeredAnswer() {
    QFETCH(bool, side);
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    QVERIFY(workspace.updateMemorySettings(true, false));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    if (side)
      QVERIFY(workspace.createSideChat());
    auto *chat = side ? workspace.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    const auto draft = [&](const QString &text) {
      if (side)
        chat->setDraft(text);
      else
        workspace.setDraft(text);
    };
    const auto rows = [&] {
      return side ? chat->messages() : workspace.messages();
    };
    const auto running = [&] {
      return side ? chat->running() : workspace.running();
    };
    const auto send = [&] {
      return side ? workspace.sendSideRequest() : workspace.sendRequest("");
    };
    draft("Plan a meeting");
    QVERIFY(send());
    QTRY_COMPARE(server.Requests.size(), 1);
    server.respond(0, ModelProtocol::Responses, "Initial calendar");
    QTRY_VERIFY(!running());
    const auto first = rows().last().toMap()["id"].toString();
    QVERIFY(workspace.regenerateAnswer(first, side));
    QTRY_COMPARE(server.Requests.size(), 2);
    const auto active = rows().last().toMap();
    draft("Use the new deadline");
    workspace.attachSelection("Friday morning", "Notes", side);
    QVERIFY(workspace.steerDraft("", active["runId"].toString(), side));
    QTRY_COMPARE(server.Requests.size(), 3);
    server.respond(2, ModelProtocol::Responses, "Revised calendar");
    QTRY_VERIFY(!running());
    QTRY_COMPARE(rows().size(), 3);
    QVERIFY(workspace.selectReplyVersion(active["id"].toString(), 0, side));
    QTRY_COMPARE(rows().size(), 2);
    QVERIFY(workspace.selectReplyVersion(first, 1, side));
    QTRY_COMPARE(rows().size(), 3);
    // Restored public history is indexed by message, not by run.
    QVERIFY(workspace.editMessage(rows()[2].toMap()["id"].toString(),
                                  "Use the revised deadline", side));
    QVERIFY(workspace.editMessage(rows()[0].toMap()["id"].toString(),
                                  "Plan a workshop", side));
    const auto sources = workspace.previewNextContext(side)["sources"].toList();
    QCOMPARE(sources.size(), 3);
    QCOMPARE(sources[0].toMap()["kind"].toString(), "request");
    QCOMPARE(sources[1].toMap()["kind"].toString(), "full");
    QCOMPARE(sources[2].toMap()["kind"].toString(), "full");
    draft("Write an invitation");
    QVERIFY(send());
    QTRY_COMPARE(server.Requests.size(), 4);
    const auto request =
        QJsonDocument(server.Requests.last()["input"].toArray()).toJson();
    QVERIFY(!request.contains("Plan a meeting"));
    QVERIFY(!request.contains("Use the new deadline"));
    QCOMPARE(request.count("Plan a workshop"), 1);
    QCOMPARE(request.count("Use the revised deadline"), 1);
    QCOMPARE(request.count("Friday morning"), 1);
    QVERIFY(request.contains("Revised calendar"));
    QVERIFY(request.indexOf("Use the revised deadline") <
            request.indexOf("Revised calendar"));
    QVERIFY(!request.contains("Initial calendar"));
    server.respond(3, ModelProtocol::Responses, "Invitation");
    QTRY_VERIFY(!running());
    QVERIFY(workspace.prepareClose());
  }

  void projectFileLinkActions() {
    QTemporaryDir temp;
    WorkspaceClient workspace(temp.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    const auto project = temp.filePath("First project");
    QVERIFY(workspace.createProject("One", project));
    const auto write = [](const QString &name) {
      QFile file(name);
      return file.open(QIODevice::WriteOnly) &&
             file.write("Only test data") > 0;
    };
    const QString relative = QString::fromUtf8("notes/文件 name.bat");
    QVERIFY(QDir(project).mkpath("notes"));
    const auto path = QDir(project).filePath(relative);
    QVERIFY(write(path));
    const auto expected =
        QDir::toNativeSeparators(QFileInfo(path).canonicalFilePath());
    const auto local = QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded);
    QCOMPARE(workspace.fileLinkPath(local), expected);
    QCOMPARE(workspace.fileLinkPath(relative), expected);
    QCOMPARE(workspace.fileLinkPath(QDir::toNativeSeparators(path)), expected);
    QCOMPARE(workspace.fileLinkPath(QDir::toNativeSeparators(relative)),
             expected);
    QCOMPARE(
        workspace.fileLinkPath(QString::fromUtf8("notes/文件%20name.bat#L30")),
        expected);
    QVERIFY(write(temp.filePath("outside.txt")));
    QVERIFY(write(QDir(project).filePath(".nd-harness/hidden.txt")));
    for (const auto &bad : {"notes", "notes/missing.txt", "../outside.txt",
                            ".nd-harness/hidden.txt", "file://host/remote",
                            "https://example.invalid/link", "//host/path",
                            "nd-evidence://id", "%2F%2Fhost/path", "%00path"})
      QVERIFY2(workspace.fileLinkPath(bad).isEmpty(), bad);
#ifndef Q_OS_WIN
    const auto alias = QDir(project).filePath("notes/alias");
    QVERIFY(QFile::link(temp.filePath("outside.txt"), alias));
    QVERIFY(workspace.fileLinkPath("notes/alias").isEmpty());
#endif
    QVERIFY(workspace.createProject("Two", temp.filePath("Two")));
    QVERIFY(workspace.fileLinkPath(local).isEmpty());
    // The project changed while the context menu was open. Never launch
    // the desktop or the file on a stale click.
    QVERIFY(!workspace.revealFileLink(relative, expected));
    QVERIFY(workspace.prepareClose());
  }

  void restoreUnsentDrafts() {
    QTemporaryDir directory;
    const auto home = directory.filePath("home");
    const auto project = directory.filePath("notes");
    const QString first = "  继续 👋\n@";
    QString error;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Notes", project));
      QVERIFY(!workspace.swapDraft(false, 0));
      workspace.setDraft(first);
      workspace.attachSelection("Private excerpt", "Note", false);
      QVERIFY(!workspace.swapDraft(false, first.size() + 1));
      QCOMPARE(workspace.draft(), first);
      QVERIFY(workspace.swapDraft(false, 4));
      QCOMPARE(workspace.stashedCursor(), 4);
      QVERIFY(workspace.draft().isEmpty());
      QVERIFY(workspace.draftContext().isEmpty());
      QVERIFY(workspace.createSideChat());
      auto *chat = workspace.sideChat();
      QVERIFY(chat);
      QCOMPARE(chat->stashedCursor(), -1);
      chat->setDraft("Side only");
      QVERIFY(workspace.swapDraft(true, 0));
      QVERIFY(chat->draft().isEmpty());
      QCOMPARE(chat->stashedCursor(), 0);
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(project, error), qPrintable(error));
    const auto sessions =
        reopened.projects().first().toMap()["sessions"].toList();
    QVERIFY(sessions.first().toMap()["hasDraft"].toBool());
    QCOMPARE(reopened.stashedCursor(), 4);
    reopened.setDraft("Next");
    QVERIFY(reopened.swapDraft(false, 2));
    QCOMPARE(reopened.draft(), first);
    QCOMPARE(reopened.draftContext().size(), 1);
    QCOMPARE(reopened.stashedCursor(), 2);
    auto *chat = reopened.sideChat();
    QVERIFY(chat);
    QVERIFY(reopened.swapDraft(true, 0));
    QCOMPARE(chat->draft(), "Side only");
    QCOMPARE(chat->stashedCursor(), -1);
    QVERIFY(chat->draftContext().isEmpty());
    QVERIFY(reopened.swapDraft(false, 4));
    QCOMPARE(reopened.draft(), "Next");
    QVERIFY(reopened.draftContext().isEmpty());
    reopened.setDraft("");
    QVERIFY(reopened.swapDraft(false, 0));
    QCOMPARE(reopened.draft(), first);
    QCOMPARE(reopened.stashedCursor(), -1);
    QVERIFY(reopened.pendingInputs().isEmpty());
    QVERIFY(reopened.messages().isEmpty());
    QVERIFY(chat->messages().isEmpty());
    QVERIFY(reopened.prepareClose());
  }

  void exportSnapshotsTheRequestedSessionWithoutSwitching() {
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    const auto project = workspace.activeId();
    const auto target = QUrl::fromLocalFile(directory.filePath("会话 #1.md"));
    const auto read = [&] {
      QFile file(target.toLocalFile());
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    };
    QVERIFY(!workspace.exportSession(project, "", "", target));
    QVERIFY(!QFile::exists(target.toLocalFile()));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    workspace.attachSelection("Private attachment", "Reference", false);
    workspace.setDraft("比较两个版本");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    workspace.setDraft("Still queued");
    QVERIFY(workspace.submitRequest("", "queue"));
    QVERIFY(workspace.exportSession(project, "", "", target));
    const auto snapshot = read();
    QVERIFY(snapshot.contains("running"));
    QVERIFY(!snapshot.contains("Still queued"));
    QCOMPARE(workspace.pendingInputs().size(), 1);
    workspace.discardQueuedInput(
        workspace.pendingInputs().first().toMap()["id"].toString());
    const QString answer = "结果：\n\n```cpp\n  return 42;\n```";
    server.respond(0, ModelProtocol::Responses, answer);
    QTRY_VERIFY(!workspace.running());
    QVERIFY(workspace.createSideChat());
    const auto side = workspace.sideChat()->id();
    workspace.sideChat()->setDraft("Side question");
    QVERIFY(workspace.sendSideRequest());
    QTRY_COMPARE(server.Requests.size(), 2);
    server.respond(1, ModelProtocol::Responses, "Side answer");
    QTRY_VERIFY(!workspace.sideChat()->running());
    QVERIFY(workspace.exportCurrentSession("branch.md", true));
    QFile branch(directory.filePath("project/branch.md"));
    QVERIFY(branch.open(QIODevice::ReadOnly));
    const auto branchText = branch.readAll();
    QVERIFY(branchText.contains(answer.toUtf8()));
    QVERIFY(branchText.contains("Side answer"));
    QVERIFY(!workspace.exportCurrentSession(target.toLocalFile(), false));
    QCOMPARE(read(), snapshot);

    workspace.setDraft("Unsent draft");
    QVERIFY(workspace.archiveSession(project, ""));
    const auto replacement = workspace.activeProject()["sessionId"].toString();
    QVERIFY(workspace.createProject("Other", directory.filePath("other")));
    const auto current = workspace.activeId();
    workspace.setDraft("Current draft");
    QVERIFY(workspace.exportSession(project, "", "", target));
    const auto markdown = read();
    QVERIFY(markdown.contains(QString("比较两个版本").toUtf8()));
    QVERIFY(markdown.contains(answer.toUtf8()));
    QVERIFY(!markdown.contains("Private attachment"));
    QVERIFY(!markdown.contains("draft"));
    QVERIFY(!markdown.contains("Side answer"));
    QVERIFY(!markdown.contains("turnUsage"));
    QVERIFY(!workspace.exportSession(project, replacement, side, target));
    QVERIFY(!workspace.exportSession(project, "../bad", "", target));
    QVERIFY(workspace.deleteSession(project, ""));
    QVERIFY(!workspace.exportSession(project, "", "", target));
    QCOMPARE(read(), markdown);
    QCOMPARE(workspace.activeId(), current);
    QCOMPARE(workspace.draft(), "Current draft");
    QCOMPARE(server.Requests.size(), 2);
    QVERIFY(workspace.prepareClose());
  }

  void continuePlainTextAtTheOutputLimit_data() {
    QTest::addColumn<int>("wire");
    QTest::addColumn<bool>("side");
    QTest::newRow("main") << int(ModelProtocol::Responses) << false;
    QTest::newRow("side restarts from the beginning")
        << int(ModelProtocol::Responses) << true;
    QTest::newRow("messages") << int(ModelProtocol::Messages) << false;
    QTest::newRow("chat") << int(ModelProtocol::ChatCompletions) << false;
  }
  void continuePlainTextAtTheOutputLimit() {
    QFETCH(int, wire);
    QFETCH(bool, side);
    const auto protocol = ModelProtocol(wire);
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    QVERIFY(workspace.updateModelSettings(
        server.profile(protocol).toJson().toVariantMap(), "", false, ""));
    if (side)
      QVERIFY(workspace.createSideChat());
    auto *chat = side ? workspace.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    const auto send = [&](const QString &text) {
      if (chat) {
        chat->setDraft(text);
        return workspace.sendSideRequest();
      }
      workspace.setDraft(text);
      return workspace.sendRequest("");
    };
    const auto running = [&] {
      return chat ? chat->running() : workspace.running();
    };
    const auto messages = [&] {
      return chat ? chat->messages() : workspace.messages();
    };
    const QString prefix = "月色明，  \n";
    const QString ending = "鸟声清。";
    QVERIFY(send("Write two lines"));
    QTRY_COMPARE(server.Requests.size(), 1);
    server.cutOff(0, protocol, prefix);
    QTRY_COMPARE(server.Requests.size(), 2);
    const auto retry = server.Requests[1];
    QVERIFY(!retry.contains("tools"));
    QVERIFY(!QJsonDocument(retry).toJson().contains("private-draft"));
    const auto key =
        protocol == ModelProtocol::Responses ? "input" : "messages";
    const auto input = retry[key].toArray();
    QVERIFY(input.size() >= 3);
    QCOMPARE(input.at(input.size() - 2).toObject(),
             ProviderCodec::message("assistant", prefix));
    QTRY_COMPARE(messages().last().toMap()["text"].toString(), prefix);
    server.respond(1, protocol, side ? prefix + ending : ending);
    QTRY_VERIFY(!running());
    QCOMPARE(messages().size(), 2);
    QCOMPARE(messages().last().toMap()["status"].toString(), "succeeded");
    QCOMPARE(messages().last().toMap()["text"].toString(), prefix + ending);
    QVERIFY(send("Next question"));
    QTRY_COMPARE(server.Requests.size(), 3);
    const auto history = server.Requests[2][key].toArray();
    QCOMPARE(history.size(), server.Requests[0][key].toArray().size() + 2);
    QCOMPARE(history.at(history.size() - 2).toObject(),
             ProviderCodec::message("assistant", prefix + ending));
    server.respond(2, protocol, "Next answer");
    QTRY_VERIFY(!running());
    QVERIFY(workspace.prepareClose());
  }

  void summaryDoesNotConsumeTheFirstChatReply() {
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    auto profile = server.profile();
    profile.ContextTokens = 64000;
    profile.OutputTokens = 8192;
    QVERIFY(workspace.updateModelSettings(profile.toJson().toVariantMap(), "",
                                          false, ""));

    // The first turn fits, but its measured usage triggers a checkpoint
    // before the next question. The older text exceeds the retained suffix.
    workspace.setDraft(QString(24000, u'春'));
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    const QJsonObject message{
        {"type", "message"},
        {"role", "assistant"},
        {"content",
         QJsonArray{QJsonObject{{"type", "output_text"}, {"text", "Noted."}}}}};
    server.sendJson(0, {{"status", "completed"},
                        {"output", QJsonArray{message}},
                        {"usage", QJsonObject{{"input_tokens", 52000},
                                              {"output_tokens", 18}}}});
    QTRY_VERIFY(!workspace.running());

    workspace.setDraft("Write two lines about spring");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 2);
    QCOMPARE(server.Requests[1]["instructions"].toString(),
             compactionInstructions());
    server.respond(
        1, profile.Protocol,
        R"({"objective":"Spring","facts":[],"evidence":[],"open_questions":[],"next_steps":[]})");
    QTRY_COMPARE(server.Requests.size(), 3);
    server.cutOff(2, profile.Protocol, "微风拂过，");
    QTRY_COMPARE(server.Requests.size(), 4);
    QVERIFY(!server.Requests[3].contains("tools"));
    QVERIFY(QJsonDocument(server.Requests[3]["input"].toArray())
                .toJson()
                .contains("Spring"));
    server.respond(3, profile.Protocol, "柳条轻摇。");
    QTRY_VERIFY(!workspace.running());
    const auto answer = workspace.messages().last().toMap();
    QCOMPARE(answer["status"].toString(), "succeeded");
    QCOMPARE(answer["text"].toString(), "微风拂过，柳条轻摇。");
    QCOMPARE(server.Requests.size(), 4);
    QVERIFY(workspace.prepareClose());
  }

  void segmentedTranscriptReopensAndExportsBeyondOneFrame() {
    QTemporaryDir temp;
    QString error;
    const auto path = temp.filePath("project");
    QVERIFY(QDir().mkpath(path));
    const auto project = ProjectStore::create(path, "Notes", error);
    QVERIFY2(project, qPrintable(error));
    QJsonObject saved;
    QVERIFY(ProjectStore::readConversation(*project, saved, error));
    const auto rows = longTranscript();
    saved["messages"] = rows;
    QVERIFY2(ProjectStore::saveConversation(*project, saved, error),
             qPrintable(error));
    WorkspaceClient workspace(temp.filePath("home"));
    QVERIFY2(workspace.initialize(path, error), qPrintable(error));
    QCOMPARE(workspace.messages().size(), rows.size());
    const auto markdown = temp.filePath("all.md");
    QVERIFY(workspace.exportSession(workspace.activeId(), {}, {},
                                    QUrl::fromLocalFile(markdown)));
    QFile file(markdown);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto text = QString::fromUtf8(file.readAll());
    // The heading also contains the start of the first message.
    qsizetype offset = text.indexOf(u'\n');
    QVERIFY(offset > 0);
    for (const auto &row : rows) {
      const auto body = row.toObject()["text"].toString();
      const auto start = text.indexOf(u'第', offset);
      QVERIFY(start >= offset);
      QVERIFY(QStringView(text).mid(start, body.size()) == body);
      offset = start + body.size();
    }
    QVERIFY(workspace.prepareClose());
  }

  void workbenchReopensSegmentedPreview() {
    QTemporaryDir home;
    QFile input(home.filePath("sample"));
    QVERIFY(input.open(QIODevice::WriteOnly));
    QCOMPARE(input.write("sample"), 6);
    input.close();
    const QJsonObject context{{"loaded", true},
                              {"input_path", input.fileName()},
                              {"project_id", "example"},
                              {"epoch", "one"}};
    QString error;
    const auto binding =
        WorkbenchConversation::open(home.path(), context, error);
    QVERIFY2(binding, qPrintable(error));
    QVERIFY(QDir().mkpath(binding->Directory));
    const auto project =
        ProjectStore::create(binding->Directory, binding->Name, error);
    QVERIFY2(project, qPrintable(error));
    QJsonObject saved;
    QVERIFY(ProjectStore::readConversation(*project, saved, error));
    const auto rows = longTranscript();
    saved["messages"] = rows;
    QVERIFY2(ProjectStore::saveConversation(*project, saved, error),
             qPrintable(error));

    // Reopen through the plugin's client without attaching a worker or a model.
    QJsonObject update;
    HarnessProcess process;
    connect(&process, &HarnessProcess::failed, this,
            [&](const QString &text) { error = text; });
    connect(&process, &HarnessProcess::received, this,
            [&](const QJsonObject &message) {
              if (message["type"] == "error")
                error = message["text"].toString();
              else if (message["type"] != "ready")
                update = message;
            });
    QVERIFY2(process.start(home.path(), "en", error), qPrintable(error));
    QVERIFY(process.initialize("workbench", {{"context", context}}));
    QTRY_VERIFY_WITH_TIMEOUT(!update.isEmpty() || !error.isEmpty(), 15000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(update["type"].toString(), "messages");
    QJsonArray restored;
    QVERIFY(wire::replaceTail(restored, update));
    QCOMPARE(restored.size(), rows.size());
    for (qsizetype i = 0; i < rows.size(); ++i) {
      const auto entry = restored.at(i).toObject();
      const auto original = rows.at(i).toObject();
      for (const auto *field : {"role", "status", "text"})
        QVERIFY(entry[field] == original[field]);
      QVERIFY(!entry.contains("id"));
      QVERIFY(!entry.contains("objectId"));
    }
  }

  void continuationKeepsOnlyPublicChatAndHonorsModelLimits() {
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    auto profile = server.profile(ModelProtocol::ChatCompletions);
    profile.OutputTokens = 8192;
    profile.CompletionTokenField = "max_tokens";
    profile.Capabilities = {
        {"max_output_tokens", 2048},
        {"effort",
         QJsonObject{{"supported_levels", QJsonArray{"low", "high"}}}}};
    QVERIFY(workspace.updateModelSettings(profile.toJson().toVariantMap(), "",
                                          false, ""));
    workspace.setDraft("请以蓝风筝结尾");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    QCOMPARE(server.Requests[0]["max_tokens"].toInt(), 2048);
    QCOMPARE(server.Requests[0]["reasoning_effort"].toString(), "low");
    auto message = ProviderCodec::message("assistant", "记住了。");
    message["reasoning_content"] = "not-public";
    const QJsonObject usage{
        {"prompt_tokens", 24},
        {"completion_tokens", 20},
        {"completion_tokens_details", QJsonObject{{"reasoning_tokens", 12}}}};
    server.sendJson(
        0, {{"choices", QJsonArray{QJsonObject{{"message", message},
                                               {"finish_reason", "stop"}}}},
            {"usage", usage}});
    QTRY_VERIFY(!workspace.running());
    QCOMPARE(workspace.contextUsage()["reasoningTokens"].toInt(), 12);
    workspace.setDraft("写一首诗");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 2);
    // The classifier is isolated from tools and assistant history. The
    // gateway offers only low and high, so a medium verdict is invalid.
    QVERIFY(!server.Requests[1].contains("tools"));
    QVERIFY(!QJsonDocument(server.Requests[1]).toJson().contains("not-public"));
    server.respond(1, profile.Protocol, "medium");
    QTRY_COMPARE(server.Requests.size(), 3);
    QVERIFY(workspace.modelSettings()["reasoningEffort"].toString().isEmpty());
    QVERIFY(!server.Requests[2].contains("reasoning_effort"));
    const auto effort = [&] {
      return workspace.contextUsage()["run"].toMap()["effort"].toMap();
    };
    QTRY_COMPARE(effort()["level"].toString(), "default");
    QCOMPARE(effort()["preferred"].toString(), "medium");
    QCOMPARE(effort()["reason"].toString(), "fallback");
    server.cutOff(2, profile.Protocol, "微风拂过，");
    QTRY_COMPARE(server.Requests.size(), 4);
    const auto request = server.Requests[3];
    QVERIFY(!request.contains("tools"));
    QCOMPARE(request["max_tokens"].toInt(), 2048);
    QCOMPARE(request["reasoning_effort"].toString(), "low");
    QTRY_COMPARE(effort()["reason"].toString(), "recovery");
    QCOMPARE(effort()["level"].toString(), "low");
    QCOMPARE(effort()["first"].toMap()["level"].toString(), "default");
    const auto bytes = QJsonDocument(request).toJson();
    QVERIFY(bytes.contains("蓝风筝"));
    QVERIFY(!bytes.contains("not-public"));
    server.respond(3, profile.Protocol, "飞起蓝风筝。");
    QTRY_VERIFY(!workspace.running());
    QCOMPARE(workspace.messages().last().toMap()["text"].toString(),
             "微风拂过，飞起蓝风筝。");
    const auto phases = workspace.messages()
                            .last()
                            .toMap()["turnUsage"]
                            .toMap()["phases"]
                            .toMap();
    QCOMPARE(phases["judge"].toMap()["requests"].toInt(), 1);
    QCOMPARE(workspace.messages()
                 .last()
                 .toMap()["turnUsage"]
                 .toMap()["effort"]
                 .toMap(),
             effort());
    QVERIFY(workspace.prepareClose());
  }

  void deepSeekPlainHistory_data() {
    QTest::addColumn<QString>("reason");
    QTest::addColumn<bool>("unexpectedCall");
    for (const auto *reason :
         {"length", "aborted", "insufficient_system_resource",
          "content_filter"})
      QTest::newRow(reason) << QString(reason) << false;
    QTest::newRow("unsolicited-call") << QString("aborted") << true;
  }
  void deepSeekPlainHistory() {
    QFETCH(QString, reason);
    QFETCH(bool, unexpectedCall);
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    auto profile = server.profile(ModelProtocol::ChatCompletions);
    profile.Model = "deepseek-flash";
    QVERIFY(workspace.updateModelSettings(profile.toJson().toVariantMap(), "",
                                          false, ""));
    workspace.setDraft("Write a poem");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    QCOMPARE(server.Requests.first()["max_tokens"].toInt(),
             profile.OutputTokens);
    auto message = ProviderCodec::message("assistant", "Blue kite");
    message["reasoning_content"] = "private-marker";
    const QJsonObject choice{{"finish_reason", reason}, {"message", message}};
    server.sendJson(0, {{"choices", QJsonArray{choice}}});
    if (reason == "length") {
      QTRY_COMPARE(server.Requests.size(), 2);
      QVERIFY(!server.Requests[1].contains("tools"));
      server.respond(1, profile.Protocol, " flies.");
    }
    QTRY_VERIFY(!workspace.running());
    const auto reply = workspace.messages().last().toMap();
    if (reason == "content_filter") {
      QCOMPARE(reply["status"].toString(), "failed");
      QCOMPARE(server.Requests.size(), 1);
    } else {
      QCOMPARE(reply["status"].toString(),
               reason == "length" ? "succeeded" : "interrupted");
      QVERIFY(!workspace.queuePaused());
      QVERIFY(reply["text"].toString().startsWith("Blue kite"));
      QVERIFY(!reply["text"].toString().contains("private-marker"));
      const auto index = server.Requests.size();
      workspace.setDraft("Next line");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), index + 1);
      const auto request = server.Requests.last();
      QVERIFY(!request.contains("tools"));
      const auto bytes = QJsonDocument(request).toJson();
      QVERIFY(bytes.contains("Blue kite"));
      QVERIFY(!bytes.contains("reasoning_content"));
      QVERIFY(!bytes.contains("Unfinished task:"));
      if (unexpectedCall)
        server.respond(index, profile.Protocol, {}, {"not_advertised"});
      else
        server.respond(index, profile.Protocol, "Done.");
      QTRY_VERIFY(!workspace.running() || server.Requests.size() > index + 1);
      QCOMPARE(server.Requests.size(), index + 1);
      QCOMPARE(workspace.messages().last().toMap()["status"].toString(),
               unexpectedCall ? "interrupted" : "succeeded");
    }
    QVERIFY(workspace.prepareClose());
  }

  void compactPlainChat_data() {
    QTest::addColumn<QString>("mode");
    for (const auto *mode :
         {"main", "side", "cancel", "overflow", "rejected", "generic", "auth",
          "call", "empty", "editing", "tiny-main", "tiny-side"})
      QTest::newRow(mode) << QString(mode);
  }
  void compactPlainChat() {
    QFETCH(QString, mode);
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    const auto profile = server.profile();
    QVERIFY(workspace.updateModelSettings(profile.toJson().toVariantMap(), "",
                                          false, ""));
    const QJsonObject overflow{
        {"error", QJsonObject{{"code", "context_length_exceeded"},
                              {"message", "Input too long"}}}};
    if (mode == "empty" || mode == "editing") {
      workspace.setDraft("Rejected question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      if (mode == "editing")
        workspace.setDraft("New draft");
      server.sendJson(0, overflow, 400);
      QTRY_VERIFY(!workspace.running());
      QCOMPARE(workspace.draft(),
               mode == "empty" ? "Rejected question" : "New draft");
      QVERIFY(!workspace.queuePaused());
      workspace.setDraft("Smaller question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 2);
      QVERIFY(!QJsonDocument(server.Requests[1])
                   .toJson()
                   .contains("Rejected question"));
      server.respond(1, profile.Protocol, "OK");
      QTRY_VERIFY(!workspace.running());
      QVERIFY(workspace.prepareClose());
      return;
    }
    const bool tiny = mode.startsWith("tiny-");
    workspace.setDraft(tiny ? "Hi" : "Please keep the last line.");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    server.respond(0, profile.Protocol, tiny ? "OK" : QString(6000, u'春'));
    QTRY_VERIFY(!workspace.running());
    const auto original = workspace.messages();
    const bool side = mode == "side" || mode == "tiny-side";
    const bool manual = side || tiny || mode == "main" || mode == "cancel";
    if (side)
      QVERIFY(workspace.createSideChat());
    auto *chat = side ? workspace.sideChat() : nullptr;
    const auto running = [&] {
      return chat ? chat->running() : workspace.running();
    };
    if (manual) {
      if (chat)
        chat->setDraft("Still editing");
      else
        workspace.setDraft("Still editing");
      if (tiny) {
        QSignalSpy notices(&workspace, &WorkspaceClient::notice);
        QSignalSpy errors(&workspace, &WorkspaceClient::operationError);
        for (int i = 1; i <= 2; ++i) {
          QVERIFY(workspace.compactSession(side));
          QTRY_VERIFY(notices.size() == i || !errors.isEmpty() ||
                      server.Requests.size() > 1);
          QCOMPARE(server.Requests.size(), 1);
          QVERIFY(errors.isEmpty());
          QTRY_VERIFY(!running());
          QCOMPARE(workspace.messages(), original);
          QCOMPARE(chat ? chat->draft() : workspace.draft(), "Still editing");
          const auto usage =
              chat ? chat->contextUsage() : workspace.contextUsage();
          QCOMPARE(usage["compactions"].toInt(), 0);
          QCOMPARE(usage["summaryInput"].toInt(), 0);
        }
        QVERIFY(workspace.prepareClose());
        return;
      }
      QVERIFY(workspace.compactSession(side));
    } else {
      workspace.setDraft("What was the last line?");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 2);
      if (mode == "generic" || mode == "auth") {
        const QJsonObject invalid{
            {"error", QJsonObject{{"message", "Input too long"}}}};
        server.sendJson(1, mode == "auth" ? overflow : invalid,
                        mode == "auth" ? 401 : 400);
        QTRY_VERIFY(!running());
        QCOMPARE(server.Requests.size(), 2);
        QCOMPARE(workspace.messages().last().toMap()["status"].toString(),
                 "failed");
        QVERIFY(workspace.prepareClose());
        return;
      }
      server.sendJson(1, overflow, 400);
    }
    const int summary = manual ? 1 : 2;
    QTRY_COMPARE(server.Requests.size(), summary + 1);
    QCOMPARE(server.Requests[summary]["instructions"].toString(),
             compactionInstructions());
    QVERIFY(!server.Requests[summary].contains("tools"));
    if (mode == "cancel") {
      workspace.cancelRun();
      QTRY_VERIFY(!running());
      QCOMPARE(workspace.messages(), original);
      QCOMPARE(workspace.draft(), "Still editing");
      workspace.setDraft("Continue.");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 3);
      QVERIFY(QJsonDocument(server.Requests[2]).toJson().contains("春春春"));
      server.respond(2, profile.Protocol, "Done.");
      QTRY_VERIFY(!running());
      QVERIFY(workspace.prepareClose());
      return;
    }
    server.respond(
        summary, profile.Protocol,
        R"({"objective":"Spring","facts":[],"evidence":[],"open_questions":[],"next_steps":[]})");
    if (manual) {
      QTRY_VERIFY(!running());
      QCOMPARE(workspace.messages(), original);
      QCOMPARE(chat ? chat->draft() : workspace.draft(), "Still editing");
      if (chat)
        QVERIFY(chat->messages().isEmpty());
      QCOMPARE(server.Requests.size(), 2);
    } else {
      QTRY_COMPARE(server.Requests.size(), 4);
      const auto retry = server.Requests[3];
      QVERIFY(!retry.contains("tools"));
      QVERIFY(ContextUsage::estimate(retry) <
              ContextUsage::estimate(server.Requests[1]));
      QVERIFY(
          QJsonDocument(retry).toJson().contains("What was the last line?"));
      if (mode == "rejected")
        server.sendJson(3, overflow, 400);
      else if (mode == "call")
        server.respond(3, profile.Protocol, {}, {"unexpected"});
      else
        server.respond(3, profile.Protocol, "Done.");
      QTRY_VERIFY(!running());
      QCOMPARE(server.Requests.size(), 4);
      QCOMPARE(workspace.messages().last().toMap()["status"].toString(),
               mode == "overflow" ? "succeeded" : "interrupted");
      QVERIFY(!workspace.queuePaused());
    }
    const auto usage = chat ? chat->contextUsage() : workspace.contextUsage();
    QCOMPARE(usage["checkpointPreview"].toString(), "Spring");
    QCOMPARE(usage["summaryInput"].toInt(), 20);
    QCOMPARE(usage["summaryOutput"].toInt(), 10);
    QCOMPARE(usage["compactions"].toInt(), 1);
    QVERIFY(workspace.prepareClose());
  }

  void textContinuationStops_data() {
    QTest::addColumn<QString>("outcome");
    for (const auto *name : {"cut", "suffix", "busy", "echo", "cancel", "tool",
                             "attachment", "fence"})
      QTest::newRow(name) << QString(name);
  }
  void textContinuationStops() {
    QFETCH(QString, outcome);
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    if (outcome == "attachment")
      workspace.attachSelection("Note", "Reference", false);
    workspace.setDraft("Write two lines");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    const auto protocol = ModelProtocol::Responses;
    const QString prefix =
        outcome == "fence" ? "~~~txt\nFirst line\n" : "First line";
    server.cutOff(0, protocol, prefix);
    QTRY_COMPARE(server.Requests.size(), 2);
    const auto retry = server.Requests[1];
    if (outcome == "fence") {
      server.respond(1, protocol, "~~~");
      QTRY_VERIFY(!workspace.running());
      const auto reply = workspace.messages().last().toMap();
      QCOMPARE(reply["status"].toString(), "succeeded");
      QCOMPARE(reply["text"].toString(), prefix + "~~~");
    } else if (outcome == "attachment") {
      QVERIFY(!QJsonDocument(retry).toJson().contains("First line"));
      server.respond(1, protocol, "Short answer");
      QTRY_VERIFY(!workspace.running());
      QCOMPARE(workspace.messages().last().toMap()["text"].toString(),
               "Short answer");
    } else {
      QVERIFY(!retry.contains("tools"));
      if (outcome == "cancel")
        workspace.cancelRun();
      else if (outcome == "tool")
        server.respond(1, protocol, {}, {"unexpected"});
      else if (outcome == "echo")
        server.respond(1, protocol, "First line");
      else if (outcome == "busy") {
        server.sendJson(1, {{"error", QJsonObject{{"message", "busy"}}}}, 503);
        QTRY_COMPARE(server.Requests.size(), 3);
        QCOMPARE(server.Requests[2], retry);
        server.sendJson(2, {{"error", QJsonObject{{"message", "denied"}}}},
                        401);
      } else {
        const QString draft = "First line\nSecond";
        server.cutOff(1, protocol, outcome == "suffix" ? "\nSecond" : draft);
        QTRY_COMPARE(server.Requests.size(), 3);
        QVERIFY(!server.Requests[2].contains("tools"));
        // A third response with no new prose must not restart the loop.
        server.cutOff(2, protocol, draft);
      }
      QTRY_VERIFY(!workspace.running());
      const auto reply = workspace.messages().last().toMap();
      QCOMPARE(reply["status"].toString(), outcome == "cancel" ? "cancelled"
                                           : outcome == "busy" ? "failed"
                                                               : "interrupted");
      QCOMPARE(reply["text"].toString().count("First line"), 1);
      if (outcome == "cut" || outcome == "suffix")
        QVERIFY(reply["text"].toString().startsWith("First line\nSecond"));
    }
    const int attempts =
        outcome == "cut" || outcome == "suffix" || outcome == "busy" ? 3 : 2;
    QCOMPARE(server.Requests.size(), attempts);
    if (outcome == "cut" || outcome == "suffix" || outcome == "busy" ||
        outcome == "echo") {
      workspace.setDraft("Continue from the last line");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), attempts + 1);
      const auto input = server.Requests[attempts]["input"].toArray();
      QCOMPARE(input.size(), server.Requests[0]["input"].toArray().size() + 2);
      const auto partial = input.at(input.size() - 2).toObject();
      const auto body = partial["content"].toString();
      QCOMPARE(partial, ProviderCodec::message("assistant", body));
      QVERIFY(body.contains("Unfinished"));
      QCOMPARE(body.count(prefix), 1);
      QVERIFY(body.endsWith(outcome == "cut" || outcome == "suffix"
                                ? "First line\nSecond"
                                : "First line"));
      const auto wire = QJsonDocument(input).toJson();
      QVERIFY(!wire.contains("private-draft"));
      QVERIFY(!wire.contains("Continue exactly"));
      QVERIFY(!wire.contains("HTTP 503"));
      server.respond(attempts, protocol, "Last line.");
      QTRY_VERIFY(!workspace.running());
    }
    QVERIFY(workspace.prepareClose());
  }

  void replyLimitLeavesTheConversationUsable_data() {
    QTest::addColumn<bool>("side");
    QTest::addColumn<bool>("queued");
    QTest::newRow("main") << false << false;
    QTest::newRow("side") << true << false;
    QTest::newRow("pending main input") << false << true;
    QTest::newRow("pending side input") << true << true;
  }
  void replyLimitLeavesTheConversationUsable() {
    QFETCH(bool, side);
    QFETCH(bool, queued);
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    if (side)
      QVERIFY(workspace.createSideChat());
    auto *chat = side ? workspace.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    const auto send = [&](const QString &text) {
      if (chat) {
        chat->setDraft(text);
        return workspace.sendSideRequest();
      }
      workspace.setDraft(text);
      return workspace.sendRequest("");
    };
    const auto running = [&] {
      return chat ? chat->running() : workspace.running();
    };
    const auto messages = [&] {
      return chat ? chat->messages() : workspace.messages();
    };
    QVERIFY(send("Write a poem"));
    QTRY_COMPARE(server.Requests.size(), 1);
    if (queued)
      QVERIFY(send("Wait for me"));
    const QJsonObject cutOff{
        {"status", "incomplete"},
        {"incomplete_details", QJsonObject{{"reason", "max_output_tokens"}}}};
    server.sendJson(0, cutOff);
    QTRY_COMPARE(server.Requests.size(), 2);
    auto retry = cutOff;
    retry["output"] = QJsonArray{
        QJsonObject{
            {"type", "message"},
            {"content", QJsonArray{QJsonObject{{"type", "output_text"},
                                               {"text", "First line"}}}}},
        QJsonObject{{"type", "function_call"},
                    {"arguments", "incomplete-call"}}};
    server.sendJson(1, retry);
    QTRY_VERIFY(!running());
    QCOMPARE(server.Requests.size(), 2);
    const auto reply = messages().last().toMap();
    QCOMPARE(reply["status"].toString(), "interrupted");
    QCOMPARE(reply["text"].toString().count("First line"), 1);
    QVERIFY(!reply["text"].toString().contains("incomplete-call"));
    QCOMPARE(chat ? chat->queuePaused() : workspace.queuePaused(), queued);
    if (queued) {
      const auto pending =
          chat ? chat->pendingInputs() : workspace.pendingInputs();
      QCOMPARE(pending.size(), 1);
      QCOMPARE(pending.first().toMap()["text"].toString(), "Wait for me");
    } else {
      QVERIFY(send("What is 2 + 2?"));
      QTRY_COMPARE(server.Requests.size(), 3);
      const auto next = QJsonDocument(server.Requests[2]).toJson();
      QVERIFY(!next.contains("incomplete-call"));
      QVERIFY(!next.contains("First line"));
      server.respond(2, ModelProtocol::Responses, "Four");
      QTRY_VERIFY(!running());
      QCOMPARE(messages().at(1).toMap()["status"].toString(), "interrupted");
      QCOMPARE(messages().last().toMap()["status"].toString(), "succeeded");
      QCOMPARE(messages().last().toMap()["text"].toString(), "Four");
    }
    QVERIFY(workspace.prepareClose());
  }

  void fallbackTitlesShowWhenTheQuestionContinues() {
    const auto title = [](const QString &question) {
      const QJsonObject message{{"role", "user"}, {"text", question}};
      return conversationTitle({{"messages", QJsonArray{message}}});
    };
    QCOMPARE(title("Inspect the current instruction"),
             QStringLiteral("Inspect the current…"));
    const auto exact = QString(kChatTitleCharacters, 'x');
    QCOMPARE(title(exact), exact);
    const auto stem = exact.left(kChatTitleCharacters - 2);
    QCOMPARE(title(stem + QStringLiteral("e\u0301a")),
             stem + QStringLiteral("…"));
    QCOMPARE(title(stem + QStringLiteral("🌦️a")), stem + QStringLiteral("…"));
    QCOMPARE(title(QString(kChatTitleCharacters + 1, QChar(0x4e00))),
             QString(kChatTitleCharacters - 1, QChar(0x4e00)) +
                 QStringLiteral("…"));
    QCOMPARE(
        conversationTitle({{"customTitle", "Inspect the current instruction"}}),
        QStringLiteral("Inspect the current instruction"));
  }

  void firstQuestionTitlesStayWithTheirConversation() {
    QTemporaryDir directory;
    ModelServer server;
    const auto home = directory.filePath("home");
    const auto folder = directory.filePath("project");
    const auto protocol = ModelProtocol::Responses;
    QString error, project;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error, true), qPrintable(error));
      QVERIFY(workspace.createProject("Notes", folder));
      project = workspace.activeId();
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      workspace.attachSelection("Attached note", "Reference", false);
      workspace.setDraft("比较这两版目录的变化");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 2);
      const int title = server.Requests[0].contains("tools") ? 1 : 0;
      const auto request = server.Requests[title];
      QVERIFY(!request.contains("tools"));
      // A reasoning model thinks inside the same allowance before it writes
      // the title. A live one needed up to about 800 tokens for 24 characters.
      QCOMPARE(request["max_output_tokens"].toInt(), kTitleOutputTokens);
      QVERIFY(kTitleOutputTokens >= 1024);
      const auto input = request["input"].toArray();
      QCOMPARE(input.size(), 1);
      QCOMPARE(input.first().toObject()["content"].toString(),
               "比较这两版目录的变化");
      QVERIFY(!QJsonDocument(request).toJson().contains("Attached note"));
      QCOMPARE(workspace.activeProject()["sessionTitle"].toString(),
               "比较这两版目录的变化");
      // The reply can finish while its title is still pending.
      server.respond(1 - title, protocol, "Main answer");
      QTRY_VERIFY(!workspace.running());
      workspace.setDraft("Draft stays here");
      QVERIFY(workspace.archiveSession(project, ""));
      workspace.setDraft("Other draft");
      server.respond(title, protocol, "目录版本对比");
      QTRY_COMPARE(workspace.projects()
                       .first()
                       .toMap()["archived"]
                       .toList()
                       .first()
                       .toMap()["title"]
                       .toString(),
                   "目录版本对比");
      QCOMPARE(workspace.draft(), "Other draft");
      QVERIFY(workspace.activeProject()["sessionTitle"].toString().isEmpty());
      QVERIFY(workspace.restoreSession(project, ""));
      QVERIFY(workspace.selectSession(project, ""));
      QCOMPARE(workspace.draft(), "Draft stays here");
      QCOMPARE(workspace.messages().size(), 2);
      QCOMPARE(workspace.messages().last().toMap()["text"].toString(),
               "Main answer");
      workspace.setDraft("Follow up");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 3);
      QVERIFY(server.Requests[2].contains("tools"));
      server.respond(2, protocol, "Follow-up answer");
      QTRY_VERIFY(!workspace.running());

      QVERIFY(workspace.createSideChat());
      workspace.sideChat()->setDraft("Summarize appendix B");
      QVERIFY(workspace.sendSideRequest());
      QTRY_COMPARE(server.Requests.size(), 5);
      const int branchTitle = server.Requests[3].contains("tools") ? 4 : 3;
      const auto branch = server.Requests[branchTitle]["input"].toArray();
      QCOMPARE(branch.size(), 1);
      QCOMPARE(branch.first().toObject()["content"].toString(),
               "Summarize appendix B");
      server.respond(branchTitle, protocol, "Appendix B summary");
      QTRY_COMPARE(workspace.sideChat()->title(), "Appendix B summary");
      QVERIFY(workspace.sideChat()->running());
      server.respond(7 - branchTitle, protocol, "Side answer");
      QTRY_VERIFY(!workspace.sideChat()->running());
      QCOMPARE(workspace.activeProject()["sessionTitle"].toString(),
               "目录版本对比");
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(folder, error, true), qPrintable(error));
    QCOMPARE(reopened.activeProject()["sessionTitle"].toString(),
             "目录版本对比");
    QVERIFY(reopened.sideChat());
    QCOMPARE(reopened.sideChat()->title(), "Appendix B summary");
    QCOMPARE(server.Requests.size(), 5);
    QVERIFY(reopened.prepareClose());
  }

  void effortAdvisorConsentIsScoped() {
    QTemporaryDir directory;
    ModelServer server;
    const auto profile = server.profile();
    QString error;
    WorkspaceClient workspace(directory.filePath("home"));
    QVERIFY(workspace.initialize({}, error));
    auto settings = profile.toJson().toVariantMap();
    settings["advisorModel"] = "injected";
    settings["effortAdvisor"] = true;
    QVERIFY(workspace.updateModelSettings(settings, "", false, ""));
    QVERIFY(!workspace.modelSettings()["effortAdvisor"].toBool());
    QVERIFY(
        !workspace.configureAdvisorOptions("stale", "reviewer", false, true));
    QVERIFY(
        !workspace.configureAdvisorOptions(profile.BaseUrl, " ", false, true));
    QVERIFY(workspace.configureAdvisorOptions(profile.BaseUrl, "reviewer",
                                              false, true));
    QVERIFY(workspace.updateModelSettings(profile.toJson().toVariantMap(), "",
                                          false, ""));
    QVERIFY(workspace.modelSettings()["effortAdvisor"].toBool());
    QVERIFY(!workspace.modelSettings()["automaticAdvisor"].toBool());
    settings["url"] = "https://other.example.org/v1";
    QVERIFY(workspace.updateModelSettings(settings, "", false, ""));
    QVERIFY(!workspace.modelSettings()["effortAdvisor"].toBool());
    QVERIFY(!workspace.modelSettings().contains("advisorModel"));
  }

  void automaticAdvisorIsOptInAndToolFree() {
    QTemporaryDir directory;
    ModelServer server;
    const auto home = directory.filePath("home");
    const auto profile = server.profile();
    QString error;
    {
      WorkspaceClient workspace(home);
      QVERIFY(workspace.initialize({}, error));
      QVERIFY(workspace.createProject("Notes", directory.filePath("notes")));
      QVERIFY(workspace.updateModelSettings(profile.toJson().toVariantMap(), "",
                                            false, ""));
      QVERIFY(!workspace.modelSettings().value("automaticAdvisor").toBool());
      QVERIFY(!workspace.configureAdvisor("stale", "reviewer", true));
      QVERIFY(!workspace.configureAdvisor(profile.BaseUrl, " ", true));
      QVERIFY(workspace.configureAdvisor(profile.BaseUrl, "reviewer", true));
      QVERIFY(workspace.updateToolAccess("read-only"));
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient workspace(home);
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QCOMPARE(workspace.modelSettings().value("advisorModel").toString(),
             "reviewer");
    QVERIFY(workspace.modelSettings().value("automaticAdvisor").toBool());
    workspace.setDraft("A private example");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    const auto advertised = [&server](int i) {
      return QJsonDocument(server.Requests[i]["tools"].toArray())
          .toJson()
          .contains("ask_advisor");
    };
    QVERIFY(advertised(0));
    server.respond(0, profile.Protocol, {}, {"ask_advisor"},
                   {{"question", "Which tradeoff should I check?"}});
    QTRY_COMPARE(server.Requests.size(), 2);
    const auto consult = server.Requests[1];
    QCOMPARE(consult["model"].toString(), "reviewer");
    QVERIFY(consult["tools"].toArray().isEmpty());
    QVERIFY(!consult.contains("previous_response_id"));
    QVERIFY(QJsonDocument(consult).toJson().contains("Which tradeoff"));
    QVERIFY(!QJsonDocument(consult).toJson().contains("A private example"));
    server.respond(1, profile.Protocol, "Check the maintenance cost.");
    QTRY_COMPARE(server.Requests.size(), 3);
    QCOMPARE(server.Requests[2]["model"].toString(), "mock");
    QVERIFY(!advertised(2));
    QVERIFY(QJsonDocument(server.Requests[2])
                .toJson()
                .contains("maintenance cost"));
    server.respond(2, profile.Protocol, "Complete answer.");
    QTRY_VERIFY(!workspace.running());
    QCOMPARE(workspace.messages().size(), 2);
    QVERIFY(workspace.createSideChat());
    workspace.sideChat()->setDraft("Question without consulting");
    QVERIFY(workspace.sendSideRequest());
    QTRY_COMPARE(server.Requests.size(), 4);
    QVERIFY(advertised(3));
    server.respond(3, profile.Protocol, "Direct answer.");
    QTRY_VERIFY(!workspace.sideChat()->running());
    QVERIFY(workspace.updateToolAccess("chat-only"));
    workspace.setDraft("No tools");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 5);
    QVERIFY(!advertised(4));
    server.respond(4, profile.Protocol, "No tools used.");
    QTRY_VERIFY(!workspace.running());
    QVERIFY(workspace.updateToolAccess("full"));
    QVERIFY(workspace.configureAdvisor(profile.BaseUrl, "reviewer", false));
    workspace.setDraft("No advisor");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 6);
    QVERIFY(!advertised(5));
    server.respond(5, profile.Protocol, "No advisor used.");
    QTRY_VERIFY(!workspace.running());
    QCOMPARE(server.Requests.size(), 6);
  }

  void advisorOnlySendsThePreview() {
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY(workspace.initialize({}, error, false));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    const auto profile = server.profile();
    QVERIFY(workspace.updateModelSettings(profile.toJson().toVariantMap(), "",
                                          false, ""));
    workspace.setDraft("Private draft");
    QSignalSpy replies(&workspace, &WorkspaceClient::advisorResolved);
    workspace.askAdvisor("a", "https://stale.invalid", "other", "review");
    QTRY_COMPARE(replies.size(), 1);
    QVERIFY(!replies.takeFirst()[2].toString().isEmpty());
    QCOMPARE(server.Requests.size(), 0);
    workspace.askAdvisor("b", profile.BaseUrl, "other",
                         "Check this conclusion");
    QTRY_COMPARE(server.Requests.size(), 1);
    const auto request = server.Requests.first();
    QCOMPARE(request["model"].toString(), "other");
    QVERIFY(request["tools"].toArray().isEmpty());
    QVERIFY(!request.contains("previous_response_id"));
    const auto json = QJsonDocument(request).toJson();
    QVERIFY(json.contains("Check this conclusion"));
    QVERIFY(!json.contains("Private draft"));
    workspace.cancelAdvisor("stale");
    server.respond(0, ModelProtocol::Responses, "Review result");
    QTRY_COMPARE(replies.size(), 1);
    const auto reply = replies.takeFirst();
    QCOMPARE(reply[0].toString(), "b");
    QCOMPARE(reply[1].toString(), "Review result");
    QVERIFY(reply[2].toString().isEmpty());
    workspace.askAdvisor("c", profile.BaseUrl, "other", "Cancel this");
    QTRY_COMPARE(server.Requests.size(), 2);
    workspace.cancelAdvisor("c");
    workspace.askAdvisor("d", profile.BaseUrl, "other", "Try again");
    QTRY_COMPARE(server.Requests.size(), 3);
    server.respond(2, ModelProtocol::Responses, "Fresh result");
    QTRY_COMPARE(replies.size(), 1);
    QCOMPARE(replies.first()[0].toString(), "d");
    QCOMPARE(workspace.modelSettings()["model"].toString(), "mock");
    QCOMPARE(workspace.draft(), "Private draft");
    QVERIFY(workspace.messages().isEmpty());
  }

  void rewindRestoresDraftWithoutChangingSource() {
    QTemporaryDir directory;
    ModelServer server;
    const auto home = directory.filePath("home");
    const auto folder = directory.filePath("project");
    QString error, project, original, newId;
    {
      WorkspaceClient workspace(home);
      QVERIFY(workspace.initialize({}, error, false));
      QVERIFY(workspace.createProject("Notes", folder));
      project = workspace.activeId();
      original = workspace.activeProject()["sessionId"].toString();
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      workspace.setDraft("First question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      server.respond(0, ModelProtocol::Responses, "First answer");
      QTRY_VERIFY(!workspace.running());
      const auto first = workspace.messages()[0].toMap()["id"].toString();
      const auto stale = workspace.previewBranch(first, false);
      workspace.setDraft("Second question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 2);
      server.respond(1, ModelProtocol::Responses, "Future answer");
      QTRY_VERIFY(!workspace.running());
      workspace.setDraft("Separate draft");
      const auto source = workspace.messages();
      QCOMPARE(source.size(), 4);
      QVERIFY(
          !workspace.rewindSession(first, false, stale["revision"].toString()));
      const auto answer = source[1].toMap()["id"].toString();
      QVERIFY(!workspace.rewindSession(
          answer, false,
          workspace.previewBranch(answer, false)["revision"].toString()));
      const auto second = source[2].toMap()["id"].toString();
      const auto rev =
          workspace.previewBranch(second, false)["revision"].toString();
      QVERIFY(workspace.rewindSession(second, false, rev));
      QCOMPARE(workspace.messages().size(), 2);
      QCOMPARE(workspace.draft(), "Second question");
      newId = workspace.activeProject()["sessionId"].toString();
      QVERIFY(newId != original);
      QCOMPARE(server.Requests.size(), 2);
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient workspace(home);
    QVERIFY(workspace.initialize({}, error, false));
    QVERIFY(workspace.selectSession(project, newId));
    QCOMPARE(workspace.draft(), "Second question");
    workspace.setDraft("New question");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 3);
    const auto request = QJsonDocument(server.Requests.last()).toJson();
    QVERIFY(request.contains("First answer"));
    QVERIFY(!request.contains("Future answer"));
    QVERIFY(!request.contains("Second question"));
    server.respond(2, ModelProtocol::Responses, "New answer");
    QTRY_VERIFY(!workspace.running());
    QVERIFY(workspace.selectSession(project, original));
    QCOMPARE(workspace.messages().size(), 4);
    QCOMPARE(workspace.draft(), "Separate draft");
    QVERIFY(workspace.createSideChat());
    const auto side = workspace.sideChat()->id();
    workspace.sideChat()->setDraft("Side question");
    QVERIFY(workspace.sendSideRequest());
    QTRY_COMPARE(server.Requests.size(), 4);
    server.respond(3, ModelProtocol::Responses, "Side answer");
    QTRY_VERIFY(!workspace.sideChat()->running());
    const auto question =
        workspace.sideChat()->messages()[0].toMap()["id"].toString();
    QVERIFY(workspace.rewindSession(
        question, true,
        workspace.previewBranch(question, true)["revision"].toString()));
    QVERIFY(workspace.sideChat()->id() != side);
    QCOMPARE(workspace.sideChat()->draft(), "Side question");
    QVERIFY(workspace.sideChat()->messages().isEmpty());
    QVERIFY(workspace.selectSideChat(side));
    QCOMPARE(workspace.sideChat()->messages().size(), 2);
    QCOMPARE(server.Requests.size(), 4);
  }

  void manualTitlesSurviveLateNamingAndRestart() {
    QTemporaryDir directory;
    ModelServer server;
    const auto home = directory.filePath("home");
    const auto folder = directory.filePath("project");
    const QString title = "目录 · Performance review for December";
    const QString sideTitle = "Appendix – independent notes";
    QString error;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error, true), qPrintable(error));
      QVERIFY(workspace.createProject("Notes", folder));
      const auto project = workspace.activeId();
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      workspace.setDraft("First question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 2);
      const int naming = server.Requests.first().contains("tools") ? 1 : 0;
      workspace.setDraft("Unsent main");
      QVERIFY(workspace.renameSession(project, "", "", "  " + title + "  "));
      QCOMPARE(workspace.activeProject()["sessionTitle"].toString(), title);
      server.respond(naming, ModelProtocol::Responses, "Late title");
      server.respond(1 - naming, ModelProtocol::Responses, "First answer");
      QTRY_VERIFY(!workspace.running());
      QCOMPARE(workspace.draft(), "Unsent main");
      QCOMPARE(workspace.messages().last().toMap()["text"].toString(),
               "First answer");
      QCOMPARE(workspace.activeProject()["sessionTitle"].toString(), title);

      QVERIFY(workspace.createSideChat());
      const auto side = workspace.sideChat()->id();
      workspace.sideChat()->setDraft("Related question");
      QVERIFY(workspace.sendSideRequest());
      QTRY_COMPARE(server.Requests.size(), 4);
      const int sideNaming = server.Requests[2].contains("tools") ? 3 : 2;
      QVERIFY(workspace.renameSession(project, "", side, sideTitle));
      workspace.sideChat()->setDraft("Unsent side");
      server.respond(sideNaming, ModelProtocol::Responses, "Late side title");
      server.respond(5 - sideNaming, ModelProtocol::Responses, "Side answer");
      QTRY_VERIFY(!workspace.sideChat()->running());
      QCOMPARE(workspace.sideChat()->title(), sideTitle);
      QCOMPARE(workspace.sideChat()->draft(), "Unsent side");

      QVERIFY(workspace.createSession(project));
      const auto other = workspace.activeProject()["sessionId"].toString();
      QVERIFY(!workspace.renameSession(project, other, side, "Wrong parent"));
      QVERIFY(!workspace.renameSession(project, "", "", "   "));
      QVERIFY(!workspace.renameSession(
          project, "", "", QString(kManualTitleCharacters + 1, 'x')));
      QVERIFY(!workspace.renameSession(project, "unknown", "", title));
      QVERIFY(workspace.renameSession(project, other, "", "Before sending"));
      workspace.setDraft("Next question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 5);
      QVERIFY(server.Requests.last().contains("tools"));
      server.respond(4, ModelProtocol::Responses, "Next answer");
      QTRY_VERIFY(!workspace.running());
      QCOMPARE(workspace.activeProject()["sessionTitle"].toString(),
               "Before sending");
      QVERIFY(workspace.renameSession(project, "", "", title + " #2"));
      QCOMPARE(workspace.activeProject()["sessionId"].toString(), other);
      QVERIFY(workspace.selectSession(project, ""));
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(folder, error, true), qPrintable(error));
    QCOMPARE(reopened.activeProject()["sessionTitle"].toString(),
             title + " #2");
    QCOMPARE(reopened.draft(), "Unsent main");
    QVERIFY(reopened.sideChat());
    QCOMPARE(reopened.sideChat()->title(), sideTitle);
    QCOMPARE(reopened.sideChat()->draft(), "Unsent side");
    QCOMPARE(server.Requests.size(), 5);
    QVERIFY(reopened.prepareClose());
  }

  void invalidTitleKeepsTheFirstQuestion() {
    QTemporaryDir directory;
    ModelServer server;
    QString error;
    WorkspaceClient workspace(directory.filePath("home"));
    QVERIFY2(workspace.initialize({}, error, true), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    const auto protocol = ModelProtocol::ChatCompletions;
    QVERIFY(workspace.updateModelSettings(
        server.profile(protocol).toJson().toVariantMap(), "", false, ""));
    workspace.setDraft("Review the notes");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 2);
    const int title = server.Requests[0].contains("tools") ? 1 : 0;
    server.respond(title, protocol, "Title\nExtra text");
    server.respond(1 - title, protocol, "Reviewed");
    QTRY_VERIFY(!workspace.running());
    QCOMPARE(workspace.activeProject()["sessionTitle"].toString(),
             "Review the notes");
    QCOMPARE(workspace.messages().last().toMap()["text"].toString(),
             "Reviewed");
    QVERIFY(workspace.prepareClose());
  }

  void pinsKeepConversationIdentityAndDrafts() {
    QTemporaryDir directory;
    const auto home = directory.filePath("home");
    const auto folder = directory.filePath("notebook");
    QString error, project, newer;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Notebook", folder));
      project = workspace.activeId();
      workspace.setDraft("Original draft");
      QVERIFY(workspace.createSession(project));
      newer = workspace.activeProject()["sessionId"].toString();
      workspace.setDraft("Newer draft");
      QVERIFY(workspace.setSessionPinned(project, "", true));
      QVERIFY(workspace.setSessionPinned(project, "", true));
      const auto rows =
          workspace.projects().first().toMap()["sessions"].toList();
      QCOMPARE(rows.size(), 2);
      QCOMPARE(rows.first().toMap()["id"].toString(), QString{});
      QCOMPARE(rows.first().toMap()["number"].toInt(), 1);
      QVERIFY(rows.first().toMap()["pinned"].toBool());
      QCOMPARE(workspace.activeProject()["sessionId"].toString(), newer);
      QCOMPARE(workspace.draft(), "Newer draft");
      QVERIFY(workspace.createProject("Other", directory.filePath("other")));
      QVERIFY(!workspace.activeProject()["sessionPinned"].toBool());
      QVERIFY(workspace.setSessionPinned(project, newer, true));
      QVERIFY(workspace.activeId() != project);
      QVERIFY(workspace.prepareClose());
    }
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.selectProject(project));
      QVERIFY(workspace.activeProject()["sessionPinned"].toBool());
      QVERIFY(workspace.setSessionPinned(project, newer, false));
      QVERIFY(workspace.archiveSession(project, ""));
      QVERIFY(!workspace.setSessionPinned(project, "", false));
      QVERIFY(workspace.restoreSession(project, ""));
      QVERIFY(workspace.selectSession(project, ""));
      QVERIFY(workspace.activeProject()["sessionPinned"].toBool());
      QCOMPARE(workspace.draft(), "Original draft");
      QVERIFY(workspace.deleteSession(project, ""));
      QCOMPARE(workspace.draft(), "Newer draft");
      QVERIFY(!workspace.activeProject()["sessionPinned"].toBool());
      QVERIFY(!workspace.setSessionPinned(project, "", true));
      QJsonObject index;
      QVERIFY(ProjectStore::readJson(folder + "/.nd-harness/sessions.json",
                                     index, error));
      QVERIFY(!index.contains("pinned"));
    }
  }

  void invalidPinListsAreRejected() {
    QTemporaryDir directory;
    const Project project{"test", "Notebook", directory.path(), {}};
    const auto state = ProjectStore::stateDirectory(project);
    QVERIFY(QDir().mkpath(state));
    QString error;
    SessionIndex index;
    for (const auto &invalid : QList<QJsonValue>{
             true, QJsonArray{1}, QJsonArray{"", ""}, QJsonArray{"missing"}}) {
      QVERIFY(ProjectStore::writeJson(state + "/sessions.json",
                                      {{"version", 1},
                                       {"active", ""},
                                       {"sessions", QJsonArray{""}},
                                       {"pinned", invalid}},
                                      error));
      QVERIFY(!SessionIndex::load(project, index, error));
    }
  }

  void archivedConversationsStayWithTheirProject() {
    QTemporaryDir directory;
    const auto home = directory.filePath("home");
    const auto first = directory.filePath("first");
    const auto state = QDir(first).filePath(".nd-harness");
    const auto original = state + "/router/conversation.json";
    QString error, project, other, replacement, branch;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("One", first));
      project = workspace.activeId();
      QVERIFY(workspace.addMemory("", "Keep this project memory"));
      workspace.setDraft("First topic");
      QVERIFY(workspace.saveRequest(""));
      QVERIFY(workspace.createSideChat());
      branch = state + "/sessions/" + workspace.sideChat()->id();
      workspace.sideChat()->setDraft("Side draft");
      for (const auto &root : {state, branch})
        QVERIFY(
            ProjectStore::writeJson(ProjectStore::subagentPath(root, "notes"),
                                    {{"test", true}}, error));
      QVERIFY(ProjectStore::writeJson(state + "/router/subagent-notes.bak.json",
                                      {{"keep", true}}, error));
      workspace.setDraft("Draft before archiving");
      QVERIFY(workspace.archiveSession(project, ""));
      replacement = workspace.activeProject()["sessionId"].toString();
      QVERIFY(!replacement.isEmpty());
      QVERIFY(workspace.draft().isEmpty());
      QVERIFY(!workspace.sideChat());
      QVERIFY(!workspace.selectSession(project, ""));
      const auto view = workspace.projects().first().toMap();
      QCOMPARE(view["sessions"].toList().size(), 1);
      QCOMPARE(view["archived"].toList().size(), 1);
      QCOMPARE(view["archived"].toList().first().toMap()["title"].toString(),
               "First topic");
      workspace.setDraft("Second topic");
      QVERIFY(workspace.saveRequest(""));
      QVERIFY(workspace.createProject("Two", directory.filePath("second")));
      other = workspace.activeId();
      QVERIFY(workspace.prepareClose());
    }
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QCOMPARE(workspace.activeId(), other);
      QVERIFY(workspace.restoreSession(project, ""));
      QCOMPARE(workspace.activeId(), other);
      QVERIFY(workspace.selectSession(project, ""));
      QCOMPARE(workspace.draft(), "Draft before archiving");
      QVERIFY(workspace.sideChat());
      QCOMPARE(workspace.sideChat()->draft(), "Side draft");
      for (const auto &root : {state, branch})
        QCOMPARE(ProjectStore::subagentNames(root), QStringList{"notes"});
      QVERIFY(workspace.deleteSession(project, ""));
      for (const auto &root : {state, branch})
        QVERIFY(!QFileInfo::exists(ProjectStore::subagentPath(root, "notes")));
      QVERIFY(QFileInfo::exists(state + "/router/subagent-notes.bak.json"));
      QVERIFY(!QFileInfo::exists(original));
      QVERIFY(!QFileInfo::exists(branch + "/router/conversation.json"));
      QCOMPARE(workspace.activeProject()["sessionId"].toString(), replacement);
      QCOMPARE(workspace.projectMemory().size(), 1);
      QVERIFY(!workspace.deleteSession(project, ""));
      QVERIFY(!workspace.deleteSession(project, "../router"));
      QVERIFY(workspace.archiveSession(project, replacement));
      QVERIFY(workspace.deleteSession(project, replacement));
      QVERIFY(!QFileInfo::exists(state + "/sessions/" + replacement +
                                 "/router/conversation.json"));
      QVERIFY(workspace.messages().isEmpty());
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(first, error), qPrintable(error));
    QCOMPARE(reopened.projectMemory().size(), 1);
    QVERIFY(!reopened.selectSession(project, ""));
    QVERIFY(!reopened.selectSession(project, replacement));
    const auto firstView = reopened.projects().first().toMap();
    QCOMPARE(firstView["sessions"].toList().size(), 1);
    QVERIFY(firstView["archived"].toList().isEmpty());
    QVERIFY(reopened.prepareClose());
  }

  void failedSessionIndexWritePreservesOriginalAndBranches() {
    QTemporaryDir directory;
    HarnessController controller(directory.filePath("home"));
    QString error;
    QVERIFY(controller.initialize(error));
    const auto folder = directory.filePath("project");
    QVERIFY(controller.createProject("Study", folder));
    const auto project = controller.activeId();
    controller.setDraft("Keep this conversation");
    QVERIFY(controller.saveRequest(""));
    QVERIFY(controller.createSideChat());
    const auto branch = controller.sideChat()->id();
    controller.sideChat()->setDraft("Keep the side draft");
    QVERIFY(controller.flush(error));

    // A directory in the index file's place forces QSaveFile to fail.
    const auto state = QDir(folder).filePath(".nd-harness");
    const auto child = ProjectStore::subagentPath(state, "notes");
    QVERIFY(ProjectStore::writeJson(child, {{"keep", true}}, error));
    QVERIFY(QDir().mkdir(state + "/sessions.json"));
    QVERIFY(!controller.setSessionPinned(project, "", true));
    QVERIFY(!controller.activeProject()["sessionPinned"].toBool());
    QVERIFY(!controller.deleteSession(project, ""));
    QVERIFY(QFileInfo::exists(child));
    QCOMPARE(controller.messages().size(), 1);
    QVERIFY(controller.sideChat());
    QCOMPARE(controller.sideChat()->id(), branch);
    QJsonObject record;
    QVERIFY(ProjectStore::readJson(state + "/router/conversation.json", record,
                                   error));
    QCOMPARE(record["messages"].toArray().first().toObject()["text"].toString(),
             "Keep this conversation");
    QVERIFY(ProjectStore::readJson(state + "/sessions/" + branch +
                                       "/router/conversation.json",
                                   record, error));
    QCOMPARE(record["draft"].toString(), "Keep the side draft");
    QVERIFY(QFileInfo::exists(state + "/side-chats.json"));
  }

  void outputSpeedFollowsTheActiveStream() {
    QTemporaryDir directory;
    ModelServer server;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    workspace.setDraft("Summarize my notes");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    const auto speed = [&] {
      return workspace.contextUsage()["run"].toMap()["liveTps"].toDouble();
    };
    QCOMPARE(speed(), 0.0);
    auto *socket = server.Sockets.first().data();
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                  "Connection: close\r\n\r\n: heartbeat\n\n");
    socket->write("data: {\"type\":\"response.output_text.delta\","
                  "\"delta\":\"Summary of the two sections.\"}\n\n");
    socket->flush();
    QTRY_VERIFY(speed() > 0.0);
    QTRY_COMPARE(speed(), 0.0);
    QVERIFY(workspace.running());
    socket->write(
        "data: {\"type\":\"response.completed\",\"response\":{"
        "\"status\":\"completed\",\"output\":[{\"type\":\"message\","
        "\"role\":\"assistant\",\"content\":[{\"type\":\"output_text\","
        "\"text\":\"Summary of the two sections.\"}]}],"
        "\"usage\":{\"input_tokens\":100,\"output_tokens\":7}}}\n\n");
    socket->disconnectFromHost();
    QTRY_VERIFY(!workspace.running());
    QCOMPARE(speed(), 0.0);
    const auto usage = workspace.messages().last().toMap()["turnUsage"].toMap();
    QCOMPARE(usage["output"].toLongLong(), 7);
    QVERIFY(usage["modelMs"].toLongLong() > 0);
    QVERIFY(usage["modelMs"].toLongLong() <= usage["elapsedMs"].toLongLong());
    QVERIFY(workspace.prepareClose());
  }

  void switchSessionsWhileRepliesAreInFlight() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ModelServer server;
    QVERIFY(server.Listener.isListening());
    const auto home = directory.filePath("home");
    const auto folder = directory.filePath("project");
    QString error, project, second;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Study", folder));
      project = workspace.activeId();
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      QFile sample(directory.filePath("shared.bin"));
      QVERIFY(sample.open(QIODevice::WriteOnly));
      QCOMPARE(sample.write("shared fixture"), 14);
      sample.close();
      workspace.addObject(sample.fileName());
      QTRY_VERIFY(!workspace.selectedObjectId().isEmpty());
      QVERIFY(workspace.addMemory(workspace.selectedObjectId(),
                                  "Shared object note"));
      QVERIFY(
          workspace.addMemory("", "Project note shared by both conversations"));
      workspace.setDraft("Private first question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      QVERIFY(!workspace.archiveSession(project, ""));
      QVERIFY(!workspace.deleteSession(project, ""));
      workspace.setDraft("Draft A");
      QVERIFY(workspace.createSession(project));
      second = workspace.activeProject()["sessionId"].toString();
      QVERIFY(!second.isEmpty());
      QVERIFY(!workspace.running());
      QVERIFY(workspace.messages().isEmpty());
      QVERIFY(workspace.draft().isEmpty());
      QVERIFY(workspace.pendingInputs().isEmpty());
      QVERIFY(workspace.contextUsage().isEmpty());
      QCOMPARE(workspace.projectMemory().size(), 1);
      QCOMPARE(workspace.activeProject()["objects"].toList().size(), 1);
      workspace.selectObject(workspace.activeProject()["objects"]
                                 .toList()
                                 .first()
                                 .toMap()["id"]
                                 .toString());
      QCOMPARE(workspace.memory().size(), 1);
      workspace.setDraft("Second topic");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 2);
      QVERIFY(!workspace.messages().last().toMap().contains("turnUsage"));
      QVERIFY(!QJsonDocument(server.Requests[1])
                   .toJson()
                   .contains("Private first question"));
      QVERIFY(!QJsonDocument(server.Requests[1])
                   .toJson()
                   .contains("Independent side chat"));
      server.respond(0, ModelProtocol::Responses, "Private first answer");
      server.respond(1, ModelProtocol::Responses, "Second answer");
      QTRY_VERIFY(!workspace.running());
      QCOMPARE(workspace.messages().size(), 2);
      QCOMPARE(workspace.messages().last().toMap()["text"].toString(),
               "Second answer");
      QVERIFY(workspace.createSideChat());
      QVERIFY(workspace.sideChat());
      QCOMPARE(workspace.sideChat()
                   ->inheritedMessages()
                   .first()
                   .toMap()["text"]
                   .toString(),
               "Second topic");
      workspace.sideChat()->setDraft("Side draft B");
      workspace.setDraft("Draft B");
      QVERIFY(!workspace.selectSession(project, "../bad"));
      QVERIFY(!workspace.selectSession(project, workspace.sideChat()->id()));
      QCOMPARE(workspace.activeProject()["sessionId"].toString(), second);
      QVERIFY(workspace.selectSession(project, ""));
      QTRY_VERIFY(!workspace.running());
      QVERIFY(!workspace.sideChat());
      QVERIFY(workspace.sideChats().isEmpty());
      QCOMPARE(workspace.draft(), "Draft A");
      QCOMPARE(workspace.messages().last().toMap()["text"].toString(),
               "Private first answer");
      QVERIFY(workspace.selectSession(project, second));
      QCOMPARE(workspace.draft(), "Draft B");
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(folder, error), qPrintable(error));
    QCOMPARE(reopened.activeProject()["sessionId"].toString(), second);
    QCOMPARE(reopened.projects().first().toMap()["sessions"].toList().size(),
             2);
    QCOMPARE(reopened.draft(), "Draft B");
    const auto usage = reopened.messages().last().toMap()["turnUsage"].toMap();
    QCOMPARE(usage["input"].toLongLong(), 20);
    QCOMPARE(usage["output"].toLongLong(), 10);
    QCOMPARE(usage["cached"].toLongLong(), 12);
    QVERIFY(usage["modelMs"].toLongLong() > 0);
    QVERIFY(!usage["cacheIncomplete"].toBool());
    QVERIFY(usage["elapsedMs"].toLongLong() > 0);
    QVERIFY(!reopened.messages().first().toMap().contains("turnUsage"));
    QVERIFY(reopened.sideChat());
    QCOMPARE(reopened.sideChat()->draft(), "Side draft B");
    reopened.setDraft("Follow up");
    QVERIFY(reopened.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 3);
    const auto prompt = QJsonDocument(server.Requests[2]).toJson();
    QVERIFY(prompt.contains("Second answer"));
    QVERIFY(!prompt.contains("Private first answer"));
    server.respond(2, ModelProtocol::Responses, "Done");
    QTRY_VERIFY(!reopened.running());
    QVERIFY(reopened.selectSession(project, ""));
    QCOMPARE(reopened.draft(), "Draft A");
    QCOMPARE(reopened.messages().size(), 2);
    QVERIFY(reopened.prepareClose());
  }

  void projectConversationsKeepSeparateGoalsAndQueues() {
    QTemporaryDir directory;
    ModelServer server;
    const auto folder = directory.filePath("study");
    const auto home = directory.filePath("home");
    QString error, second;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("Study", folder));
      const auto project = workspace.activeId();
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      QVERIFY(workspace.createSession(project));
      second = workspace.activeProject()["sessionId"].toString();
      QVERIFY(workspace.startGoal("Second objective", 100000, 2));
      QTRY_COMPARE(server.Requests.size(), 1);
      workspace.setDraft("Next instruction");
      QVERIFY(workspace.submitRequest("", "queue"));
      QCOMPARE(workspace.pendingInputs().size(), 1);
      QVERIFY(workspace.selectSession(project, ""));
      QVERIFY(!workspace.running());
      QCOMPARE(workspace.goal()["status"].toString(), "none");
      QVERIFY(workspace.pendingInputs().isEmpty());
      workspace.setDraft("Original session draft");
      server.respond(0, ModelProtocol::Responses, "Scope recorded");
      QTRY_COMPARE(server.Requests.size(), 2);
      QVERIFY(QJsonDocument(server.Requests[1])
                  .toJson()
                  .contains("Next instruction"));
      server.respond(1, ModelProtocol::Responses, "Next instruction done");
      QTRY_VERIFY(!workspace.projects()
                       .first()
                       .toMap()["sessions"]
                       .toList()
                       .first()
                       .toMap()["running"]
                       .toBool());
      QCOMPARE(workspace.draft(), "Original session draft");
      QVERIFY(workspace.messages().isEmpty());
      QVERIFY(workspace.prepareClose());
    }
    WorkspaceClient reopened(home);
    QVERIFY2(reopened.initialize(folder, error), qPrintable(error));
    QCOMPARE(reopened.draft(), "Original session draft");
    QCOMPARE(reopened.goal()["status"].toString(), "none");
    QVERIFY(reopened.selectSession(reopened.activeId(), second));
    QCOMPARE(reopened.goal()["objective"].toString(), "Second objective");
    QCOMPARE(reopened.messages().last().toMap()["text"].toString(),
             "Next instruction done");
    QVERIFY(reopened.pendingInputs().isEmpty());
    QVERIFY(reopened.prepareClose());
  }

  void workspaceAndTerminalUseTheCli() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ModelServer server;
    QVERIFY(server.Listener.isListening());
    const auto home = directory.filePath("agent");
    const auto first = directory.filePath("project");
    QString firstId, error;
    {
      WorkspaceClient workspace(home);
      QVERIFY2(workspace.initialize({}, error), qPrintable(error));
      QVERIFY(workspace.createProject("First", first));
      firstId = workspace.activeId();
      QVERIFY(!firstId.isEmpty());
      QVERIFY(workspace.createProject("Second", directory.filePath("second")));
      QVERIFY(workspace.activeId() != firstId);
      QCOMPARE(workspace.projects().size(), 2);
      QVERIFY(workspace.selectProject(firstId));
      QCOMPARE(workspace.activeId(), firstId);

      QFile sample(directory.filePath("object.bin"));
      QVERIFY(sample.open(QIODevice::WriteOnly));
      QCOMPARE(sample.write("fixture"), 7);
      sample.close();
      workspace.addObject(sample.fileName());
      QTRY_VERIFY(!workspace.selectedObjectId().isEmpty());
      const auto objectId = workspace.selectedObjectId();
      QVERIFY(workspace.addMemory(objectId, "Object memory"));
      QCOMPARE(workspace.memory().size(), 1);
      QVERIFY(workspace.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      QVERIFY(workspace.modelConfigured());
      workspace.setDraft("Workspace question");
      QCOMPARE(workspace.draft(), "Workspace question");
      QVERIFY(workspace.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      server.respond(0, ModelProtocol::Responses, {}, {"list_objects"});
      QTRY_COMPARE(server.Requests.size(), 2);
      QVERIFY(
          QJsonDocument(server.Requests[1]).toJson().contains("object.bin"));
      server.respond(1, ModelProtocol::Responses, "Workspace answer");
      QTRY_VERIFY(!workspace.running());
      const auto messages = workspace.messages();
      QCOMPARE(messages.size(), 2);
      const auto answer = messages.last().toMap();
      QCOMPARE(answer.value("text").toString(), "Workspace answer");
      QVERIFY(!workspace.execution(answer.value("runId").toString()).isEmpty());
      QVERIFY(workspace.createSideChat());
      QVERIFY(workspace.sideChat());
      const auto inherited = workspace.sideChat()->inheritedMessages();
      QCOMPARE(inherited.size(), messages.size());
      QCOMPARE(inherited.last().toMap().value("text").toString(),
               "Workspace answer");
      workspace.sideChat()->setDraft("Side chat draft");
      QCOMPARE(workspace.sideChat()->draft(), "Side chat draft");
      QVERIFY(workspace.prepareClose());
    }
    {
      WorkspaceClient reopened(home);
      QVERIFY2(reopened.initialize(first, error), qPrintable(error));
      QCOMPARE(reopened.activeId(), firstId);
      QCOMPARE(reopened.messages().last().toMap().value("text").toString(),
               "Workspace answer");
      QVERIFY(reopened.sideChat());
      QCOMPARE(reopened.sideChat()->draft(), "Side chat draft");
      QVERIFY(reopened.prepareClose());
    }
    QProcess terminal;
    terminal.start(findHarnessCliExecutable(),
                   {"run", "--data-dir", home, "--project", first, "--prompt",
                    "Terminal question"});
    QTRY_COMPARE(server.Requests.size(), 3);
    server.respond(2, ModelProtocol::Responses, "Terminal answer");
    QTRY_COMPARE(terminal.state(), QProcess::NotRunning);
    QCOMPARE(terminal.exitCode(), 0);
    QCOMPARE(terminal.readAllStandardOutput().trimmed(), "Terminal answer");
  }

  // The list is edited through the same pipe as everything else. A project
  // that is working stays; once it stops, its side conversation and its
  // place in the list go together.
  void removingAProjectGoesThroughTheCli() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ModelServer server;
    const auto first = directory.filePath("first");
    const auto second = directory.filePath("second");
    QString error;
    WorkspaceClient workspace(directory.filePath("agent"));
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Second", second));
    const auto secondId = workspace.activeId();
    QVERIFY(workspace.createProject("First", first));
    QVERIFY(workspace.createSideChat());
    QVERIFY(workspace.sideChat());
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    workspace.setDraft("still working");
    QVERIFY(workspace.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    QSignalSpy errors(&workspace, &WorkspaceClient::operationError);
    QVERIFY(!workspace.removeProject(first));
    QTRY_COMPARE(errors.count(), 1);
    QCOMPARE(workspace.projects().size(), 2);
    workspace.cancelRun();
    QTRY_VERIFY(!workspace.running());
    QVERIFY(workspace.removeProject(first));
    QCOMPARE(workspace.projects().size(), 1);
    QCOMPARE(workspace.activeId(), secondId);
    QVERIFY(!workspace.sideChat());
    QCOMPARE(workspace.messages().size(), 0);
    // Its records go with the other one, asked for through the same pipe.
    QVERIFY(workspace.removeProject(second, true));
    QVERIFY(workspace.activeId().isEmpty());
    QCOMPARE(workspace.projects().size(), 0);
    QCOMPARE(errors.count(), 1);
    QVERIFY(!QFileInfo::exists(QDir(second).filePath(".nd-harness")));
    QVERIFY(
        QFileInfo(QDir(first).filePath(".nd-harness/project.json")).isFile());
    QVERIFY(workspace.openProject(first));
    QCOMPARE(workspace.messages().size(), 2);
    QVERIFY(workspace.sideChat());
    QVERIFY(workspace.prepareClose());
  }
  void workerSessionAnswersEachCommandOnce() {
    // A command's callback runs once, and the session takes the next command
    // after it. A moved-from std::function may keep its callable (libc++
    // keeps a small one), which left the session busy and answered the open
    // and the last command a second time when the worker exited.
    QTemporaryDir directory;
    QFile fixture(directory.filePath("object.bin"));
    QVERIFY(fixture.open(QIODevice::WriteOnly));
    fixture.write("plain");
    fixture.close();
    const auto fingerprint = ProjectStore::fingerprint(fixture.fileName());
    QVERIFY2(fingerprint.Error.isEmpty(), qPrintable(fingerprint.Error));
    const AnalysisObject object{"object", "object.bin", fixture.fileName(),
                                fingerprint.Sha256};
    const auto executable = QDir(QCoreApplication::applicationDirPath())
                                .filePath(
#ifdef Q_OS_WIN
                                    "NeverDHarnessFixtureMcp.exe"
#else
                                    "NeverDHarnessFixtureMcp"
#endif
                                );
    WorkerSession session;
    int opened = 0, answered = 0, stopped = 0;
    QJsonObject result;
    session.start(executable, object, true, 5, [&](QJsonObject value) {
      ++opened;
      result = value;
    });
    QTRY_COMPARE_WITH_TIMEOUT(opened, 1, 10000);
    QCOMPARE(result["status"].toString(), "ok");
    for (int command = 1; command <= 2; ++command) {
      session.request("resolve", {{"address", "0x1000"}}, false,
                      [&](QJsonObject value) {
                        ++answered;
                        result = value;
                      });
      QTRY_COMPARE_WITH_TIMEOUT(answered, command, 10000);
      QVERIFY2(result["status"].toString() == "ok",
               QJsonDocument(result).toJson().constData());
    }
    session.stop([&] { ++stopped; });
    QTRY_COMPARE_WITH_TIMEOUT(stopped, 1, 10000);
    QCOMPARE(opened, 1);
    QCOMPARE(answered, 2);
  }

  void uncertainWritesAreNotAutomaticallyRetried_data() {
    QTest::addColumn<QString>("mode");
    QTest::addColumn<QString>("state");
    QTest::newRow("lost-acknowledgement")
        << QString("lost_write") << QString("uncertain");
    QTest::newRow("saved-without-history-receipt")
        << QString("history_error") << QString("applied_unverified");
    QTest::newRow("invalid-history-after-save")
        << QString("history_invalid") << QString("applied_unverified");
    QTest::newRow("interrupted-before-history-receipt")
        << QString("history_wait") << QString("applied_unverified");
  }
  void uncertainWritesAreNotAutomaticallyRetried() {
    QFETCH(QString, mode);
    QFETCH(QString, state);
    QTemporaryDir directory;
    QString error;
    auto project =
        ProjectStore::create(directory.filePath("project"), "Review", error);
    QVERIFY(project.has_value());
    QFile fixture(directory.filePath("object.bin"));
    QVERIFY(fixture.open(QIODevice::WriteOnly));
    fixture.write(mode.toUtf8());
    fixture.close();
    QVERIFY(ProjectStore::addObject(
        *project, ProjectStore::fingerprint(fixture.fileName()), error));
    const auto executable = QDir(QCoreApplication::applicationDirPath())
                                .filePath(
#ifdef Q_OS_WIN
                                    "NeverDHarnessFixtureMcp.exe"
#else
                                    "NeverDHarnessFixtureMcp"
#endif
                                );
    QJsonObject result;
    bool done = false;
    ChangeReview::propose(*project,
                          {{"object_id", project->Objects[0].Id},
                           {"kind", "comment"},
                           {"address", "0x1000"},
                           {"after", "new"},
                           {"rationale", "fixture"},
                           {"evidence_ids", QJsonArray{}}},
                          executable, 5, this, [&](auto value) {
                            result = value;
                            done = true;
                          });
    QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
    QVERIFY2(!result.contains("error"),
             QJsonDocument(result).toJson().constData());
    const auto id = result["proposal"].toObject()["id"].toString();
    done = false;
    auto owner = std::make_unique<QObject>();
    ChangeReview::apply(*project, id, false, executable, 5, owner.get(),
                        [&](auto value) {
                          result = value;
                          done = true;
                        });
    if (mode == "history_wait") {
      QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(fixture.fileName() + ".verifying"),
                               10000);
      QVERIFY(!done);
      owner.reset();
    } else {
      QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
      QCOMPARE(result["status"].toString(), state);
    }
    project = ProjectStore::open(directory.filePath("project"), error);
    QVERIFY(project.has_value());
    const auto saved = ChangeReview::list(*project, error);
    QCOMPARE(saved.size(), 1);
    QCOMPARE(saved.first().toMap()["status"].toString(), state);
    QFile marker(fixture.fileName() + ".accepted");
    QVERIFY(marker.open(QIODevice::ReadOnly));
    QCOMPARE(marker.readAll(), QByteArray("accepted\n"));
    marker.close();
    done = false;
    ChangeReview::apply(*project, id, false, executable, 5, this,
                        [&](auto value) {
                          result = value;
                          done = true;
                        });
    QVERIFY(done);
    QVERIFY(result.contains("error"));
    QVERIFY(marker.open(QIODevice::ReadOnly));
    QCOMPARE(marker.readAll(), QByteArray("accepted\n"));
  }
  void sideQueueKeepsCapturedContextAndDraft() {
    ModelServer server;
    QTemporaryDir directory;
    QString error;
    auto project =
        ProjectStore::create(directory.filePath("project"), "Side", error);
    QVERIFY(project.has_value());
    SideChat chat(*project, QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(chat.load(error));
    chat.setDraft("first");
    QVERIFY(chat.send(server.profile(), "", "", {}, error));
    QTRY_COMPARE(server.Requests.size(), 1);
    QVERIFY(chat.setContext(
        QJsonArray{QJsonObject{{"kind", "selection"},
                               {"title", "Captured source"},
                               {"text", "immutable selected expression"}}},
        error));
    chat.setDraft("second");
    QVERIFY(chat.send(server.profile(), "", "", {}, error));
    chat.setDraft("unsent");
    QVERIFY(chat.setContext({}, error));
    server.respond(0, ModelProtocol::Responses, "one");
    QTRY_VERIFY(!chat.running());
    QVERIFY(chat.startNext(server.profile(), "", "", {}, error));
    QTRY_COMPARE(server.Requests.size(), 2);
    const auto wire = QJsonDocument(server.Requests[1]).toJson();
    QVERIFY(wire.contains("immutable selected expression"));
    QVERIFY(!wire.contains("unsent"));
    QCOMPARE(chat.draft(), "unsent");
    server.respond(1, ModelProtocol::Responses, "two");
    QTRY_VERIFY(!chat.running());
    SideChat restored(*project, chat.id());
    QVERIFY(restored.load(error));
    QCOMPARE(restored.draft(), "unsent");
    QCOMPARE(restored.messages().size(), 4);
  }
  void hidingSidebarDiscardsQueuedNavigationButAllowsNextOpen() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QString error;
    const auto folder = directory.filePath("project");
    auto project = ProjectStore::create(folder, "Evidence", error);
    QVERIFY2(project, qPrintable(error));
    AnalysisObject object{QUuid::createUuid().toString(QUuid::WithoutBraces),
                          "sample", "fixture", QString(64, 'a')};
    project->Objects.append(object);
    QVERIFY(ProjectStore::save(*project, error));
    auto evidence = EvidenceStore::descriptor(
        *project, object, QUuid::createUuid().toString(QUuid::WithoutBraces),
        "sample", {}, {});
    const auto id = evidence["id"].toString();
    QVERIFY(EvidenceStore::save(*project, evidence, "test record", error));
    WorkspaceClient workspace(directory.filePath("settings"));
    QVERIFY2(workspace.initialize(folder, error), qPrintable(error));
    QSignalSpy opened(&workspace, &WorkspaceClient::evidenceOpened);
    QVERIFY(workspace.openEvidence(id));
    // The response is in the cache. Navigation is still queued by the GUI.
    workspace.dismissPendingViews();
    QTRY_COMPARE(workspace.evidence().value("id").toString(), id);
    QCoreApplication::processEvents();
    QCOMPARE(opened.size(), 0);
    QVERIFY(workspace.openEvidence(id));
    QTRY_COMPARE(opened.size(), 1);
    QCOMPARE(opened[0][0].toString(), id);
    QVERIFY(workspace.prepareClose());
  }

  void scriptInspectionRejectsPathsAndNativeLocations() {
    QTemporaryDir directory;
    QString error;
    const auto folder = directory.filePath("project");
    auto project = ProjectStore::create(folder, "Evidence", error);
    QVERIFY2(project, qPrintable(error));
    AnalysisObject object{QUuid::createUuid().toString(QUuid::WithoutBraces),
                          "sample", "fixture", QString(64, 'a')};
    project->Objects.append(object);
    QVERIFY(ProjectStore::save(*project, error));
    HarnessController controller(directory.filePath("home"));
    QVERIFY2(controller.initialize(error), qPrintable(error));
    QVERIFY(controller.openProject(folder));
    QSignalSpy errors(&controller, &HarnessController::operationError);
    QSignalSpy changes(&controller, &HarnessController::evidenceChanged);
    for (const auto &kind :
         {QStringLiteral("script-list"), QStringLiteral("script-read")}) {
      for (const auto *query :
           {"[]", R"({"path":"fixture"})", R"({"component":"0"})",
            R"({"component":-1})", R"({"offset":1.5})",
            R"({"offset":2147483648})", R"({"view":"native"})",
            R"({"part":"matches","view":"source"})",
            R"({"part":"matches","filter":"a"})",
            R"({"part":"matches","view":"native","filter":"a"})",
            R"({"part":"functions","view":"source","filter":"a"})",
            R"({"filter":true})", R"({"part":"unknown"})",
            R"({"function":false})"}) {
        controller.inspectObject(object.Id, QString::fromLatin1(query), kind);
        QCOMPARE(errors.size(), 1);
        QCOMPARE(errors.takeFirst().first().toString(),
                 "Invalid script inspection parameters.");
        QVERIFY(!controller.evidenceBusy());
        QVERIFY(changes.isEmpty());
      }
    }
    constexpr int limit = neverd::limits::binary_tools::kToolsFilterMaxLength;
    const QJsonObject search{{"part", "matches"},
                             {"view", "source"},
                             {"filter", QString(limit + 1, 'a')}};
    controller.inspectObject(object.Id,
                             QString::fromUtf8(QJsonDocument(search).toJson()),
                             "script-list");
    QCOMPARE(errors.size(), 1);
    QCOMPARE(errors.takeFirst().first().toString(),
             QStringLiteral("Use at most %1 characters for this search.")
                 .arg(limit));
    QVERIFY(!controller.evidenceBusy());
    QVERIFY(changes.isEmpty());
    // A saved script inspection must not offer a native action even when
    // the old record has plausible workbench coordinates.
    auto record = EvidenceStore::descriptor(
        *project, object, QUuid::createUuid().toString(QUuid::WithoutBraces),
        "read_script_code", {{"view", "source"}}, {});
    record["revision"] = "7";
    record["address"] = "0x4000";
    record["analysisProject"] = "other";
    record["location"] = QJsonObject{{"revision", "7"},
                                     {"view", "disasm"},
                                     {"state", QString(64, 'd')},
                                     {"rva", "0x1000"}};
    QVERIFY(EvidenceStore::save(*project, record, "historical text", error));
    QVERIFY(controller.openEvidence(record["id"].toString()));
    const auto saved = controller.evidence();
    QCOMPARE(saved["representation"].toString(), "script-read");
    QCOMPARE(saved["text"].toString(), "historical text");
    QVERIFY(!saved["hasWorkbenchLocation"].toBool());
    QVERIFY(saved["address"].toString().isEmpty());
  }

  void longDocumentJsonPagesKeepTheStoredBytes() {
    QTemporaryDir directory;
    QString error;
    auto project =
        ProjectStore::create(directory.filePath("book"), "Preview", error);
    QVERIFY2(project, qPrintable(error));
    AnalysisObject object{QUuid::createUuid().toString(QUuid::WithoutBraces),
                          "invoice.js", "fixture", QString(64, 'a')};
    project->Objects.append(object);
    auto record = EvidenceStore::descriptor(
        *project, object, QUuid::createUuid().toString(QUuid::WithoutBraces),
        "read_script_code", {{"format", "json"}, {"view", "source"}}, {});
    const auto id = record["id"].toString();
    // Page two starts inside this run of U+FEFF in both representations,
    // independently of the JSON header's exact length.
    const auto code = QString(kMaxPreviewBytes / 3 + 1, u'\ufeff') +
                      QString::fromUtf8("例🧭\"\\").repeated(48000);
    const QJsonObject value{
        {"language", "web"}, {"function", 0}, {"text", code}};
    const auto stored =
        QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
    QVERIFY(EvidenceStore::save(*project, record, stored, error));
    for (const auto view :
         {EvidenceStore::View::Reader, EvidenceStore::View::Stored}) {
      QString joined;
      qint64 offset = 0;
      do {
        QVERIFY2(EvidenceStore::read(*project, id, record, error, offset, view),
                 qPrintable(error));
        QCOMPARE(record["offset"].toInteger(), offset);
        joined += record["text"].toString();
        const auto next = record["nextOffset"].toInteger();
        QVERIFY(next > offset || (offset > 0 && next < 0));
        offset = next;
      } while (offset >= 0);
      if (view == EvidenceStore::View::Stored) {
        QCOMPARE(joined, stored);
      } else {
        const auto end = joined.indexOf('\n');
        QVERIFY(end > 0);
        const auto header =
            QJsonDocument::fromJson(joined.left(end).toUtf8()).object();
        QCOMPARE(header["language"].toString(), "web");
        QVERIFY(!header.contains("text"));
        QCOMPARE(joined.mid(end + 1), code);
      }
    }
  }
  void evidenceAndPlanSurviveRestartAndRejectWrongObject() {
    QTemporaryDir directory;
    QString error;
    auto project =
        ProjectStore::create(directory.filePath("project"), "Evidence", error);
    QVERIFY(project.has_value());
    AnalysisObject object{QUuid::createUuid().toString(QUuid::WithoutBraces),
                          "sample", "fixture", QString(64, 'a')};
    project->Objects.append(object);
    const QString text =
        QString(kMaxPreviewBytes - 1, 'a') + QString::fromUtf8("中🙂末");
    auto evidence = EvidenceStore::descriptor(
        *project, object, QUuid::createUuid().toString(QUuid::WithoutBraces),
        "read_disassembly", {{"address", "0x140001000"}}, {});
    const auto id = evidence["id"].toString();
    QVERIFY(EvidenceStore::save(*project, evidence, text, error));
    QVERIFY(EvidenceStore::read(*project, id, evidence, error));
    QString joined = evidence["text"].toString();
    const auto offset = evidence["nextOffset"].toInteger();
    QVERIFY(offset > kMaxPreviewBytes);
    QVERIFY(EvidenceStore::read(*project, id, evidence, error, offset));
    joined += evidence["text"].toString();
    QCOMPARE(joined, text);
    const QJsonObject plan{
        {"steps", QJsonArray{QJsonObject{{"id", "one"},
                                         {"title", "Validate"},
                                         {"status", "completed"},
                                         {"summary", "Checked return"},
                                         {"evidence_ids", QJsonArray{id}}}}},
        {"questions", QJsonArray{"Caller contract?"}}};
    QVERIFY(ResearchPlan::save(*project, "", plan, "run", error));
    QJsonObject restored;
    QVERIFY(ResearchPlan::read(*project, "", restored, error));
    QCOMPARE(restored["steps"], plan["steps"]);
    QVERIFY(ResearchPlan::read(
        *project, QUuid::createUuid().toString(QUuid::WithoutBraces), restored,
        error));
    QVERIFY(restored["steps"].toArray().isEmpty());
    const auto reference = EvidenceStore::reference(evidence);
    project->Objects[0].Sha256 = QString(64, 'b');
    QVERIFY(!EvidenceStore::read(*project, id, evidence, error));
    QVERIFY(!EvidenceStore::validateBindings(*project, {reference}, error));
    QVERIFY(!ResearchPlan::save(*project, "", plan, "run", error));
  }
  void snapshotEvidenceOutlivesItsMcpProcess_data() {
    QTest::addColumn<QString>("fileName");
    QTest::addColumn<bool>("complete");
    QTest::newRow("all pages") << QString("object.bin") << true;
    QTest::newRow("skipped character") << QString("gap.bin") << false;
    QTest::newRow("premature end") << QString("short.bin") << false;
  }
  void snapshotEvidenceOutlivesItsMcpProcess() {
    QFETCH(QString, fileName);
    QFETCH(bool, complete);
    QTemporaryDir directory;
    QString error;
    auto project =
        ProjectStore::create(directory.filePath("project"), "Snapshot", error);
    QVERIFY(project.has_value());
    QFile fixture(directory.filePath(fileName));
    QVERIFY(fixture.open(QIODevice::WriteOnly));
    fixture.write("local fixture");
    fixture.close();
    QVERIFY(ProjectStore::addObject(
        *project, ProjectStore::fingerprint(fixture.fileName()), error));
    const auto object = project->Objects[0];
    const auto executable = QDir(QCoreApplication::applicationDirPath())
                                .filePath(
#ifdef Q_OS_WIN
                                    "NeverDHarnessFixtureMcp.exe"
#else
                                    "NeverDHarnessFixtureMcp"
#endif
                                );
    QJsonObject result;
    QString evidenceId;
    {
      AnalysisSession engine;
      engine.start(executable, object, AnalysisSession::Transport::Mcp, 5,
                   [&](auto reply) { result = reply; });
      QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty(), 10000);
      QVERIFY2(engine.ready(), QJsonDocument(result).toJson().constData());
      result = {};
      engine.call("read_cfg", {}, [&](auto reply) { result = reply; });
      QTRY_VERIFY(!result.isEmpty());
      bool done = false;
      EvidenceCapture::captureAndSave(
          &engine, *project, object,
          QUuid::createUuid().toString(QUuid::WithoutBraces), "read_cfg", {},
          result, [&](auto captured) {
            result = captured;
            done = true;
          });
      QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
      QCOMPARE(result["evidence_complete"].toBool(), complete);
      QCOMPARE(result.contains("evidence_issue"), !complete);
      evidenceId = result["evidence_id"].toString();
    }
    AnalysisSession replacement;
    result = {};
    replacement.start(executable, object, AnalysisSession::Transport::Mcp, 5,
                      [&](auto reply) { result = reply; });
    QTRY_VERIFY(!result.isEmpty());
    QVERIFY(replacement.ready());
    result = {};
    replacement.readResource("neverd://result/1",
                             [&](auto reply) { result = reply; });
    QTRY_VERIFY(!result.isEmpty());
    QVERIFY(result.contains("error"));
    QString content;
    qint64 offset = 0;
    do {
      QJsonObject page;
      QVERIFY2(EvidenceStore::read(*project, evidenceId, page, error, offset),
               qPrintable(error));
      QCOMPARE(page["complete"].toBool(), complete);
      content += page["text"].toString();
      offset = page["nextOffset"].toInteger();
    } while (offset >= 0);
    const auto expected = QString::fromUcs4(U"\U0001F50D") +
                          QString(600000, QChar(0x7ed3)) + " snapshot end";
    // An inconsistent second page cannot replace or extend the verified first.
    QVERIFY(content == (complete ? expected : expected.left(32769)));
  }
  void executionTracePreservesObjectAndSkippedCalls() {
    ExecutionTrace trace;
    trace.observe(
        {{"kind", "tool_request"},
         {"agentId", "analyst"},
         {"callId", "one"},
         {"tool", "nd_query"},
         {"elapsedMs", 10},
         {"node", QJsonObject{{"label", "sample.dll"},
                              {"objectId", "object"},
                              {"depth", 1}}},
         {"arguments",
          QJsonObject{{"tool", "read_cfg"},
                      {"arguments", "{\"address\":\"0x140001000\"}"}}}});
    trace.observe({{"kind", "tool_result"},
                   {"agentId", "analyst"},
                   {"callId", "one"},
                   {"elapsedMs", 55},
                   {"result", QJsonObject{{"evidence_id", "saved"}}}});
    const auto first = trace.rows()[0].toMap();
    QCOMPARE(first["address"].toString(), "0x140001000");
    QCOMPARE(first["objectId"].toString(), "object");
    QCOMPARE(first["elapsedMs"].toLongLong(), 45);
    trace.observe({{"kind", "tool_skipped"},
                   {"agentId", "analyst"},
                   {"callId", "two"},
                   {"tool", "read_cfg"},
                   {"result", QJsonObject{{"skipped", true}}}});
    QCOMPARE(trace.rows()[1].toMap()["state"].toString(), "skipped");

    const auto outcome = [&](const QString &tool, const QString &code) {
      const auto index =
          trace.observe({{"kind", "tool_result"},
                         {"agentId", "analyst"},
                         {"callId", tool + code},
                         {"tool", tool},
                         {"result", QJsonObject{{"error_code", code},
                                                {"error", "unchanged"}}}});
      return trace.record(*index)["state"].toString();
    };
    QCOMPARE(outcome("add_analysis_object", "denied"), "skipped");
    QCOMPARE(outcome("add_analysis_object", "object_import"), "failed");
    QCOMPARE(outcome("other", "denied"), "failed");
  }
  void contextDistanceUsesCurrentOccupation() {
    ModelProfile profile;
    profile.ContextTokens = 10000;
    profile.OutputTokens = 1000;
    QCOMPARE(profile.compactionThreshold(), 7200);
    ContextUsage usage;
    usage.observe(profile.Protocol,
                  {{"input_tokens", 6000}, {"output_tokens", 200}}, {});
    QCOMPARE(usage.toJson(profile)["remainingToCompaction"].toInteger(), 1000);
    usage.observe(profile.Protocol,
                  {{"input_tokens", 6300}, {"output_tokens", 100}}, {});
    QCOMPARE(usage.Tokens, 6400);
    QCOMPARE(usage.toJson(profile)["remainingToCompaction"].toInteger(), 800);
    usage.reset({{"input", "small checkpoint"}});
    QVERIFY(usage.toJson(profile)["remainingToCompaction"].toInteger() > 6000);
  }
  void manageQueuedFollowUps_data() {
    QTest::addColumn<bool>("side");
    QTest::newRow("main") << false;
    QTest::newRow("side") << true;
  }
  void manageQueuedFollowUps() {
    QFETCH(bool, side);
    ModelServer server;
    QTemporaryDir directory;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    if (side)
      QVERIFY(workspace.createSideChat());
    auto *chat = side ? workspace.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    const auto setDraft = [&](const QString &text) {
      if (chat)
        chat->setDraft(text);
      else
        workspace.setDraft(text);
    };
    const auto send = [&](const QString &text) {
      setDraft(text);
      return chat ? workspace.sendSideRequest() : workspace.sendRequest("");
    };
    const auto pending = [&] {
      return chat ? chat->pendingInputs() : workspace.pendingInputs();
    };
    const auto paused = [&] {
      return chat ? chat->queuePaused() : workspace.queuePaused();
    };
    const auto running = [&] {
      return chat ? chat->running() : workspace.running();
    };
    const auto resume = [&] {
      if (chat)
        chat->resumeQueue();
      else
        QVERIFY(workspace.resumeInputQueue());
    };
    const auto update = [&](const QString &id, const QString &action,
                            const QString &text = {}) {
      return workspace.updateQueuedInput(id, action, text, side);
    };

    QVERIFY(send("current"));
    QTRY_COMPARE(server.Requests.size(), 1);
    QVERIFY(send("later question"));
    workspace.attachSelection("frozen excerpt", "Chapter", side);
    QVERIFY(send("typo"));
    QCOMPARE(pending().size(), 2);
    const auto first = pending().first().toMap()["id"].toString();
    auto captured = pending().last().toMap();
    QVERIFY(!captured["context"].toList().isEmpty());
    const auto id = captured["id"].toString();
    QVERIFY(!update(first, "up"));
    QVERIFY(!update(id, "down"));
    QVERIFY(!update("stale", "pause"));
    QVERIFY(!workspace.updateQueuedInput(id, "pause", "", !side));
    QVERIFY(!update(id, "edit", "without pausing"));
    QVERIFY(update(id, "up"));
    QCOMPARE(pending().first().toMap(), captured);
    QVERIFY(update(id, "down"));
    QVERIFY(update(first, "down"));
    QVERIFY(update(id, "pause"));
    QVERIFY(paused());
    QVERIFY(running());
    QVERIFY(!update(id, "edit", "  \n "));
    QVERIFY(update(id, "edit", "revised\nquestion"));
    captured["text"] = "revised\nquestion";
    QCOMPARE(pending().first().toMap(), captured);
    server.respond(0, ModelProtocol::Responses, "first result");
    QTRY_VERIFY(!running());
    QVERIFY(send("last question"));
    QVERIFY(paused());
    QCOMPARE(pending().size(), 3);
    QCOMPARE(server.Requests.size(), 1);
    setDraft("unsent draft");
    resume();
    QTRY_COMPARE(server.Requests.size(), 2);
    const auto request = QJsonDocument(server.Requests[1]).toJson();
    QVERIFY(request.contains("revised"));
    QVERIFY(request.contains("frozen excerpt"));
    QVERIFY(!request.contains("later question"));
    QVERIFY(!update(id, "pause"));
    QVERIFY(update(first, "pause"));
    resume();
    QVERIFY(!paused());
    QCOMPARE(server.Requests.size(), 2);
    server.respond(1, ModelProtocol::Responses, "second result");
    QTRY_COMPARE(server.Requests.size(), 3);
    QVERIFY(
        QJsonDocument(server.Requests[2]).toJson().contains("later question"));
    server.respond(2, ModelProtocol::Responses, "third result");
    QTRY_COMPARE(server.Requests.size(), 4);
    server.respond(3, ModelProtocol::Responses, "done");
    QTRY_VERIFY(!running());
    QVERIFY(pending().isEmpty());
    QCOMPARE(chat ? chat->draft() : workspace.draft(), "unsent draft");
  }
  void steerQueuedFollowUp_data() { manageQueuedFollowUps_data(); }
  void steerQueuedFollowUp() {
    QFETCH(bool, side);
    ModelServer server;
    QTemporaryDir directory;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    QVERIFY(workspace.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    if (side)
      QVERIFY(workspace.createSideChat());
    auto *chat = side ? workspace.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    const auto draft = [&](const QString &text) {
      if (chat)
        chat->setDraft(text);
      else
        workspace.setDraft(text);
    };
    const auto send = [&](const QString &text) {
      draft(text);
      return chat ? workspace.sendSideRequest() : workspace.sendRequest("");
    };
    const auto queue = [&] {
      return chat ? chat->pendingInputs() : workspace.pendingInputs();
    };
    const auto messages = [&] {
      return chat ? chat->messages() : workspace.messages();
    };
    const auto running = [&] {
      return chat ? chat->running() : workspace.running();
    };
    QVERIFY(send("Current task"));
    QTRY_COMPARE(server.Requests.size(), 1);
    const auto run = messages().last().toMap()["runId"].toString();
    QVERIFY(!run.isEmpty());
    const auto usage = chat ? chat->contextUsage() : workspace.contextUsage();
    QVERIFY(usage["run"].toMap()["canSteer"].toBool());
    auto *stream = server.Sockets.first().data();
    stream->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                  "Connection: close\r\n\r\n"
                  "data: {\"type\":\"response.output_text.delta\","
                  "\"delta\":\"Abandoned draft\"}\n\n");
    stream->flush();
    QTRY_COMPARE(messages()[1].toMap()["text"], "Abandoned draft");
    draft("First waiting");
    QVERIFY(workspace.steerDraft("", "previous-run", side));
    workspace.attachSelection("Frozen excerpt", "Chapter", side);
    QVERIFY(send("Correction"));
    QVERIFY(send("Last waiting"));
    const auto before = queue();
    QCOMPARE(before.size(), 3);
    const auto selected = before[1].toMap();
    const auto id = selected["id"].toString();
    QVERIFY(workspace.updateQueuedInput(id, "pause", {}, side));
    QVERIFY(
        workspace.updateQueuedInput(id, "edit", "Revised correction", side));
    workspace.attachSelection("Private draft", "Draft", side);
    draft("Still typing");
    const auto captured = queue();
    QVERIFY(!workspace.steerQueuedInput(id, "previous-run", side));
    QVERIFY(!workspace.steerQueuedInput(id, run, !side));
    QVERIFY(!workspace.steerQueuedInput("gone", run, side));
    QCOMPARE(queue(), captured);
    QVERIFY(workspace.steerQueuedInput(id, run, side));
    QVERIFY(!workspace.steerQueuedInput(id, run, side));
    QCOMPARE(queue(), QVariantList({before.first(), before.last()}));
    QVERIFY(chat ? chat->queuePaused() : workspace.queuePaused());
    QCOMPARE(chat ? chat->draft() : workspace.draft(), "Still typing");
    QCOMPARE((chat ? chat->draftContext() : workspace.draftContext())
                 .first()
                 .toMap()["text"],
             "Private draft");
    QCOMPARE(messages().size(), 3);
    const auto pending = messages().last().toMap();
    QCOMPARE(pending["id"], id);
    QCOMPARE(pending["context"], selected["context"]);
    QCOMPARE(pending["inputKind"], "steer");
    // The old request never answers. The user should not have to wait for
    // its timeout to steer the running turn.
    QTRY_COMPARE_WITH_TIMEOUT(server.Requests.size(), 2, 2000);
    const auto body = QJsonDocument(server.Requests[1]).toJson();
    // An interrupted first reply is still ordinary chat. Offering the
    // research submission path here can turn an edit into a tool loop.
    const auto tools = server.Requests[1]["tools"].toArray();
    QCOMPARE(tools, server.Requests[0]["tools"].toArray());
    for (const auto &tool : tools)
      QVERIFY(tool.toObject()["name"] != "submit_result");
    QVERIFY(server.Requests[1]["instructions"].toString().contains(
        "Answer ordinary chat directly"));
    QVERIFY(body.contains("start with one brief factual update"));
    QVERIFY(body.contains("No commentary after the result"));
    QCOMPARE(body.count("Revised correction"), 1);
    QVERIFY(body.contains("Frozen excerpt"));
    QVERIFY(!body.contains("First waiting") && !body.contains("Last waiting") &&
            !body.contains("Private draft"));
    QTRY_COMPARE(messages().last().toMap()["status"], "saved");
    QCOMPARE(messages()[1].toMap()["text"], "");
    server.respond(1, ModelProtocol::Responses, "Revised answer");
    QTRY_VERIFY(!running());
    QCOMPARE(messages().size(), 3);
    QCOMPARE(messages()[1].toMap()["runId"], run);
    QCOMPARE(messages()[1].toMap()["status"], "succeeded");
    QCOMPARE(messages()[1].toMap()["text"], "Revised answer");
    const auto last = before.last().toMap()["id"].toString();
    QVERIFY(!workspace.steerQueuedInput(last, run, side));
    if (chat)
      chat->resumeQueue();
    else
      QVERIFY(workspace.resumeInputQueue());
    QTRY_COMPARE(server.Requests.size(), 3);
    QVERIFY(!workspace.steerQueuedInput(last, run, side));
    QCOMPARE(queue(), QVariantList{before.last()});
    server.respond(2, ModelProtocol::Responses, "Next answer");
    QTRY_COMPARE(server.Requests.size(), 4);
    server.respond(3, ModelProtocol::Responses, "Done");
    QTRY_VERIFY(!running());
    QCOMPARE(messages().size(), 7);
    QCOMPARE(server.Requests.size(), 4);
    QVERIFY(queue().isEmpty());
  }
  void steeringCannotChangeScopeOrPromoteRecovery() {
    ModelServer server;
    QTemporaryDir directory;
    HarnessController controller(directory.filePath("home"));
    QString error;
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.createProject("Notes", directory.filePath("project")));
    QFile sample(directory.filePath("object.bin"));
    QVERIFY(sample.open(QIODevice::WriteOnly));
    QCOMPARE(sample.write("fixture"), 7);
    sample.close();
    controller.addObject(sample.fileName());
    QTRY_VERIFY(!controller.selectedObjectId().isEmpty());
    QVERIFY(controller.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    controller.setDraft("Project task");
    QVERIFY(controller.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    controller.setDraft("Only this object");
    QVERIFY(controller.sendRequest(controller.selectedObjectId()));
    const auto queued = controller.pendingInputs();
    QCOMPARE(queued.size(), 1);
    QVERIFY(!controller.steerQueuedInput(
        queued.first().toMap()["id"].toString(),
        controller.messages().last().toMap()["runId"].toString(), false));
    QCOMPARE(controller.pendingInputs(), queued);
    QCOMPARE(controller.messages().size(), 2);
    controller.cancelRun();
    QTRY_VERIFY(!controller.running());

    QVERIFY(controller.createSideChat());
    auto *chat = controller.sideChat();
    chat->setDraft("Independent task");
    QVERIFY(controller.sendSideRequest());
    QTRY_COMPARE(server.Requests.size(), 2);
    chat->setRecoveryDraft("Text-only recovery");
    QVERIFY(controller.sendSideRequest());
    const auto recovery = chat->pendingInputs();
    QCOMPARE(recovery.size(), 1);
    QVERIFY(recovery.first().toMap()["textRecovery"].toBool());
    QVERIFY(!controller.steerQueuedInput(
        recovery.first().toMap()["id"].toString(), chat->runId(), true));
    QCOMPARE(chat->pendingInputs(), recovery);
    QCOMPARE(controller.pendingInputs(), queued);
    chat->cancel();
    QTRY_VERIFY(!chat->running());
  }
  void queuedInputsKeepOrderAndDraft() {
    ModelServer server;
    QTemporaryDir directory;
    HarnessController controller(directory.filePath("global"));
    QString error;
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.createProject("queue", directory.filePath("project")));
    QVERIFY(controller.updateModelSettings(
        server.profile().toJson().toVariantMap(), "", false, ""));
    controller.setDraft("first");
    QVERIFY(controller.sendRequest(""));
    QTRY_COMPARE(server.Requests.size(), 1);
    controller.setDraft("second");
    QVERIFY(controller.sendRequest(""));
    controller.setDraft("third");
    QVERIFY(controller.sendRequest(""));
    QCOMPARE(controller.pendingInputs().size(), 2);
    controller.setDraft("unsent draft");
    server.respond(0, ModelProtocol::Responses, "first answer");
    QTRY_COMPARE(server.Requests.size(), 2);
    QVERIFY(QJsonDocument(server.Requests[1]).toJson().contains("second"));
    QVERIFY(!QJsonDocument(server.Requests[1]).toJson().contains("third"));
    server.respond(1, ModelProtocol::Responses, "second answer");
    QTRY_COMPARE(server.Requests.size(), 3);
    server.respond(2, ModelProtocol::Responses, "third answer");
    QTRY_VERIFY(!controller.running());
    QCOMPARE(controller.pendingInputs().size(), 0);
    QCOMPARE(controller.draft(), "unsent draft");
    QCOMPARE(controller.messages().size(), 6);
  }
  void stopAndRestartRequireQueueResume() {
    ModelServer server;
    QTemporaryDir directory;
    {
      HarnessController controller(directory.filePath("global"));
      QString error;
      QVERIFY(controller.initialize(error));
      QVERIFY(controller.createProject("queue", directory.filePath("project")));
      QVERIFY(controller.updateModelSettings(
          server.profile().toJson().toVariantMap(), "", false, ""));
      controller.setDraft("running");
      QVERIFY(controller.sendRequest(""));
      QTRY_COMPARE(server.Requests.size(), 1);
      controller.setDraft("saved queued request");
      QVERIFY(controller.sendRequest(""));
      controller.cancelRun();
      QTRY_VERIFY(!controller.running());
      QVERIFY(controller.queuePaused());
      QCOMPARE(controller.pendingInputs().size(), 1);
    }
    HarnessController reopened(directory.filePath("global"));
    QString error;
    QVERIFY(reopened.initialize(error));
    QVERIFY(reopened.queuePaused());
    QCOMPARE(reopened.pendingInputs().size(), 1);
    QCOMPARE(server.Requests.size(), 1);
    QVERIFY(reopened.resumeInputQueue());
    QTRY_COMPARE(server.Requests.size(), 2);
    server.respond(1, ModelProtocol::Responses, "resumed");
    QTRY_VERIFY(!reopened.running());
  }
  void evidenceNotesRetainCorrectAndWithdrawFindings() {
    InvestigationNotes notes;
    QCOMPARE(notes.addSource("read-1", "read", "receipt-1"), "R1");
    const QJsonArray grouped{"receipt-2", "receipt-3"};
    const auto tag = notes.addSource("read-2", "inspect_function", {}, grouped);
    QCOMPARE(notes.snapshot()["sources"]
                 .toObject()[tag]
                 .toObject()["evidence_ids"]
                 .toArray(),
             grouped);
    QString error;
    QJsonObject fact{{"id", "units"},
                     {"claim", "Seconds"},
                     {"answers", QJsonArray{"units"}},
                     {"sources", QJsonArray{"R1"}}};
    QJsonObject change{{"findings", QJsonArray{fact}},
                       {"questions", QJsonArray{"Verify the duration"}}};
    QVERIFY(notes.update(change, error));
    change["findings"] = QJsonArray{};
    change["questions"] = QJsonArray{};
    QVERIFY(notes.update(change, error));
    QCOMPARE(notes.snapshot()["findings"].toArray(), QJsonArray{fact});
    fact["sources"] = QJsonArray{"R9"};
    change["findings"] = QJsonArray{fact};
    QVERIFY(!notes.update(change, error));
    QCOMPARE(notes.snapshot()["findings"]
                 .toArray()
                 .first()
                 .toObject()["claim"]
                 .toString(),
             "Seconds");
    fact["sources"] = QJsonArray{"R1"};
    fact["claim"] = "Milliseconds";
    change["findings"] = QJsonArray{fact};
    QVERIFY(notes.update(change, error));
    QCOMPARE(notes.snapshot()["findings"].toArray(), QJsonArray{fact});
    change["withdraw"] = QJsonArray{"units"};
    change["findings"] = QJsonArray{};
    QVERIFY(notes.update(change, error));
    QVERIFY(notes.snapshot()["findings"].toArray().isEmpty());
  }
  void steeringSettlesPendingCalls_data() {
    QTest::addColumn<int>("protocol");
    QTest::newRow("responses") << int(ModelProtocol::Responses);
    QTest::newRow("messages") << int(ModelProtocol::Messages);
    QTest::newRow("chat") << int(ModelProtocol::ChatCompletions);
  }
  void steeringSettlesPendingCalls() {
    QFETCH(int, protocol);
    const auto codec = ModelProtocol(protocol);
    ModelServer server;
    QTemporaryDir directory;
    auto budget = std::make_shared<RunBudget>();
    HarnessLoop loop("project", "root", server.profile(codec), "", budget);
    QString error;
    std::shared_ptr<neverd::plugin::ActionCall> first;
    int secondCalls = 0;
    QVERIFY(loop.tools().add(
        "first", "First read", {}, [&](auto call) { first = call; }, error));
    QVERIFY(loop.tools().add(
        "second", "Second read", {},
        [&](auto call) {
          ++secondCalls;
          NphTools::succeed(call, {{"unexpected", true}});
        },
        error));
    loop.start("Test only", "Original request",
               directory.filePath("context.json"));
    QTRY_COMPARE(server.Requests.size(), 1);
    server.respond(0, codec, "", {"first", "second"});
    QTRY_VERIFY(first != nullptr);
    QVERIFY(loop.steer("correction",
                       "Only identify parameters. Do not enter the callee."));
    QCoreApplication::processEvents();
    QCOMPARE(server.Requests.size(), 1);
    NphTools::succeed(first, {{"evidence", "completed first read"}});
    QTRY_COMPARE(server.Requests.size(), 2);
    QCOMPARE(secondCalls, 0);
    const auto wire = QJsonDocument(server.Requests[1]).toJson();
    QVERIFY(wire.contains("completed first read"));
    QVERIFY(wire.contains("Not executed"));
    QVERIFY(wire.contains("Only identify parameters"));
    QVERIFY(wire.indexOf("Not executed") <
            wire.indexOf("Only identify parameters"));
    server.respond(1, codec, "parameters identified");
    QTRY_VERIFY(!loop.running());
    QJsonObject saved;
    QVERIFY(ProjectStore::readJson(directory.filePath("context.json"), saved,
                                   error));
    QVERIFY(saved["groups"]
                .toArray()
                .last()
                .toObject()["prompt"]
                .toString()
                .contains("Only identify parameters"));
  }
  void emptyAnswersFailWithoutBreakingTheConversation_data() {
    QTest::addColumn<int>("protocol");
    QTest::newRow("responses") << int(ModelProtocol::Responses);
    QTest::newRow("messages") << int(ModelProtocol::Messages);
    QTest::newRow("chat") << int(ModelProtocol::ChatCompletions);
  }
  void emptyAnswersFailWithoutBreakingTheConversation() {
    QFETCH(int, protocol);
    const auto codec = ModelProtocol(protocol);
    ModelServer server;
    QTemporaryDir directory;
    const auto context = directory.filePath("context.json");
    auto budget = std::make_shared<RunBudget>();
    QString error;
    const auto read = [](auto call) {
      NphTools::succeed(call, {{"evidence", "read the listing"}});
    };
    // Every assistant turn a request carries says something or calls tools.
    const auto assistantTurnsSaySomething =
        [codec](const QJsonObject &request) {
          const auto entries =
              request[codec == ModelProtocol::Responses ? "input" : "messages"]
                  .toArray();
          for (const auto &value : entries) {
            const auto entry = value.toObject();
            if (entry["role"] != "assistant")
              continue;
            const auto content = entry["content"];
            const bool said = content.isArray() ? !content.toArray().isEmpty()
                                                : !content.toString().isEmpty();
            if (!said && !entry.contains("tool_calls"))
              return false;
          }
          return true;
        };
    {
      // A tool round, then a turn that ends with nothing.
      HarnessLoop loop("project", "root", server.profile(codec), "", budget);
      QVERIFY(loop.tools().add("read", "Read", {}, read, error));
      loop.start("Test only", "First question", context);
      QTRY_COMPARE(server.Requests.size(), 1);
      server.respond(0, codec, "", {"read"});
      QTRY_COMPARE(server.Requests.size(), 2);
      server.respond(1, codec, "");
      QTRY_VERIFY(!loop.running());
      QCOMPARE(loop.status(), "failed");
      QCOMPARE(loop.activity(), "The model returned an empty answer.");
    }
    {
      // The next run carries no empty assistant turn and the tool result
      // once.
      HarnessLoop loop("project", "root", server.profile(codec), "", budget);
      QVERIFY(loop.tools().add("read", "Read", {}, read, error));
      loop.start("Test only", "Second question", context);
      QTRY_COMPARE(server.Requests.size(), 3);
      const auto &request = server.Requests[2];
      QVERIFY2(assistantTurnsSaySomething(request),
               QJsonDocument(request).toJson().constData());
      const auto wire = QJsonDocument(request).toJson(QJsonDocument::Compact);
      QCOMPARE(wire.count("read the listing"), 1);
      QVERIFY(wire.contains("Second question"));
      server.respond(2, codec, "second answer");
      QTRY_VERIFY(!loop.running());
      QCOMPARE(loop.status(), "succeeded");
    }
    {
      // With steering pending, the turn continues without the empty one.
      HarnessLoop loop("project", "root", server.profile(codec), "", budget);
      loop.start("Test only", "Third question", "");
      QTRY_COMPARE(server.Requests.size(), 4);
      QVERIFY(loop.steer("correction", "Look at the callers too."));
      server.respond(3, codec, "");
      QTRY_COMPARE(server.Requests.size(), 5);
      QVERIFY(loop.running());
      const auto &request = server.Requests[4];
      QVERIFY(
          QJsonDocument(request).toJson().contains("Look at the callers too."));
      QVERIFY2(assistantTurnsSaySomething(request),
               QJsonDocument(request).toJson().constData());
      server.respond(4, codec, "callers checked");
      QTRY_VERIFY(!loop.running());
      QCOMPARE(loop.status(), "succeeded");
    }
  }
  void steeringDuringFinalAnswerKeepsTaskOpen() {
    ModelServer server;
    auto budget = std::make_shared<RunBudget>();
    HarnessLoop loop("project", "root", server.profile(), "", budget);
    loop.start("Test", "Initial question", "");
    QTRY_COMPARE(server.Requests.size(), 1);
    QSignalSpy deltas(&loop, &HarnessLoop::textDelta);
    QSignalSpy applied(&loop, &HarnessLoop::steeringApplied);
    auto *socket = server.Sockets.first().data();
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                  "Connection: close\r\n\r\n"
                  "data: {\"type\":\"response.output_text.delta\","
                  "\"delta\":\"Unfinished old text\"}\n\n");
    socket->flush();
    QTRY_VERIFY(!deltas.isEmpty());
    QVERIFY(loop.steer("new-input", "Also verify the return value."));
    QVERIFY(loop.steer("more", "Only show the result."));
    QTRY_COMPARE_WITH_TIMEOUT(server.Requests.size(), 2, 2000);
    QVERIFY(loop.running());
    QCOMPARE(applied.size(), 2);
    QVERIFY(loop.answerEffort()["reason"] != "correction");
    const auto body = QJsonDocument(server.Requests[1]).toJson();
    QCOMPARE(body.count("Initial question"), 1);
    QVERIFY(!body.contains("Unfinished old text"));
    QCOMPARE(body.count("Also verify the return value"), 1);
    QCOMPARE(body.count("Only show the result"), 1);
    QVERIFY(body.indexOf("Also verify") < body.indexOf("Only show"));
    QVERIFY(budget->Turn.Incomplete);
    server.respond(1, ModelProtocol::Responses, "verified");
    QTRY_VERIFY(!loop.running());
    QCOMPARE(loop.status(), "succeeded");
    QCOMPARE(server.Requests.size(), 2);
    QCOMPARE(budget->Reserved, 0);
  }
  void steerUsesTheSameTurn_data() {
    QTest::addColumn<bool>("side");
    QTest::addColumn<QString>("update");
    QTest::addColumn<QString>("answer");
    QTest::newRow("stop") << false << "别查了" << "好的。";
    QTest::newRow("typo") << true << "别差" << "好的。";
    QTest::newRow("revise") << false << "Stop searching and summarize."
                            << "Saturday at ten.";
    QTest::newRow("quoted") << true << "Traduis « stop » en allemand."
                            << "Stopp";
  }

  void steerUsesTheSameTurn() {
    QFETCH(bool, side);
    QFETCH(QString, update);
    QFETCH(QString, answer);
    ModelServer server;
    QTemporaryDir directory;
    WorkspaceClient workspace(directory.filePath("home"));
    QString error;
    QVERIFY2(workspace.initialize({}, error), qPrintable(error));
    QVERIFY(workspace.createProject("Notes", directory.filePath("project")));
    auto profile = server.profile().toJson().toVariantMap();
    // Even a previously opted-in profile must not fork a second responder.
    profile["steerReplies"] = true;
    QVERIFY(workspace.updateModelSettings(profile, "", false, ""));
    if (side)
      QVERIFY(workspace.createSideChat());
    auto *chat = side ? workspace.sideChat() : nullptr;
    QCOMPARE(bool(chat), side);
    const auto draft = [&](const QString &text) {
      if (chat)
        chat->setDraft(text);
      else
        workspace.setDraft(text);
    };
    const auto messages = [&] {
      return chat ? chat->messages() : workspace.messages();
    };
    const auto running = [&] {
      return chat ? chat->running() : workspace.running();
    };
    workspace.attachSelection("A tea party", "Notes", side);
    QSignalSpy receipts(&workspace, &WorkspaceClient::inputSettled);
    draft("Write");
    draft("Write an invitation for Saturday at ten.");
    const auto initial = workspace.postInput("", "", side);
    QVERIFY(initial);
    QVERIFY(receipts.isEmpty());
    QTRY_COMPARE(receipts.size(), 1);
    QCOMPARE(receipts.first().first().toLongLong(), initial);
    QVERIFY(receipts.first().last().toBool());
    QTRY_COMPARE(server.Requests.size(), 1);
    const auto run = messages().last().toMap()["runId"].toString();
    QVERIFY(!run.isEmpty());

    // No client-side language classifier. Even a one-word update goes to
    // the main model, with the original task, and stays in the transcript.
    workspace.attachSelection("Second excerpt", "Notes", side);
    draft(update);
    const auto followUp = workspace.postInput("", run, side);
    QVERIFY(followUp > initial);
    QCOMPARE(receipts.size(), 1);
    // Further typing must not swallow this acknowledgement or be
    // overwritten by the previous draft's echo.
    draft("Next note");
    QTRY_COMPARE(receipts.size(), 2);
    QCOMPARE(receipts.last().first().toLongLong(), followUp);
    QVERIFY(receipts.last().last().toBool());
    QTRY_COMPARE_WITH_TIMEOUT(server.Requests.size(), 2, 2000);
    QCOMPARE(chat ? chat->draft() : workspace.draft(), "Next note");
    QVERIFY(running());
    const auto request = server.Requests.last();
    const auto input = QJsonDocument(request["input"].toArray()).toJson();
    QCOMPARE(input.count("Write an invitation"), 1);
    QVERIFY(input.contains("A tea party") && input.contains("Second excerpt"));
    QCOMPARE(input.count(update.toUtf8()), 1);
    QVERIFY(request["instructions"].toString().contains("latest user"));
    QCOMPARE(messages().last().toMap()["text"], update);
    QCOMPARE(messages().last().toMap()["inputKind"], "steer");
    QCOMPARE(messages().at(1).toMap()["text"], "");
    server.respond(1, ModelProtocol::Responses, answer);
    QTRY_VERIFY(!running());
    QCOMPARE(server.Requests.size(), 2);
    QCOMPARE(messages().size(), 3);
    QCOMPARE(messages().at(1).toMap()["runId"], run);
    QCOMPARE(messages().at(1).toMap()["text"], answer);
    QVERIFY(!messages().last().toMap().contains("steerReply"));
    const auto phases = messages()[1].toMap()["turnUsage"].toMap()["phases"];
    QVERIFY(!phases.toMap().contains("commentary"));
    QCOMPARE(chat ? chat->draft() : workspace.draft(), "Next note");
    draft("");
    const auto rejected = workspace.postInput("", "", side);
    QVERIFY(rejected > followUp);
    QTRY_COMPARE(receipts.size(), 3);
    QCOMPARE(receipts.last().first().toLongLong(), rejected);
    QVERIFY(!receipts.last().last().toBool());
    QCOMPARE(server.Requests.size(), 2);
  }
  void steerVisibleChatDraft_data() {
    QTest::addColumn<QString>("setting");
    QTest::addColumn<QString>("update");
    QTest::addColumn<QString>("expected");
    QTest::newRow("auto") << "" << "Use a warmer greeting." << "medium";
    QTest::newRow("complex") << "" << "Analyze the trade-offs." << "high";
    // Automatic effort still recognizes directives at the beginning of a
    // later message, independently of the original question's language.
    QTest::newRow("explicit") << "" << "Think deeply about the greeting."
                              << "high";
    QTest::newRow("ar") << "" << "فكر بعمق في التحية." << "high";
    QTest::newRow("de") << "" << "Denk gründlich nach." << "high";
    QTest::newRow("es") << "" << "Piensa detenidamente." << "high";
    QTest::newRow("fr") << "" << "Réfléchis bien." << "high";
    QTest::newRow("it") << "" << "Pensa attentamente." << "high";
    QTest::newRow("ja") << "" << "よく考えてください。" << "high";
    QTest::newRow("ko") << "" << "깊이 생각해 주세요." << "high";
    QTest::newRow("ru") << "" << "Подумай внимательно." << "high";
    QTest::newRow("zh-CN") << "" << "请仔细思考。" << "high";
    QTest::newRow("zh-TW") << "" << "請仔細思考。" << "high";
    QTest::newRow("manual-override") << "low" << "请深入思考。" << "low";
    QTest::newRow("manual") << "medium" << "Use a warmer greeting."
                            << "medium";
  }
  void steerVisibleChatDraft() {
    QFETCH(QString, setting);
    QFETCH(QString, update);
    QFETCH(QString, expected);
    ModelServer server;
    auto profile = server.profile();
    profile.Model = "morph-dsv41flash-1214";
    profile.ReasoningEffort = setting;
    profile.Capabilities = {
        {"effort", QJsonObject{{"supported_levels",
                                QJsonArray{"low", "medium", "high"}}}}};
    auto budget = std::make_shared<RunBudget>();
    HarnessLoop loop("project", "root", profile, "", budget);
    loop.AllowTextContinuation = true;
    QSignalSpy deltas(&loop, &HarnessLoop::textDelta);
    loop.start("Test", "Hello", "");
    QTRY_COMPARE(server.Requests.size(), 1);
    auto *socket = server.Sockets.first().data();
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                  "Connection: close\r\n\r\n"
                  "data: {\"type\":\"response.output_text.delta\","
                  "\"delta\":\"Hello back\"}\n\n");
    socket->flush();
    QTRY_VERIFY(!deltas.isEmpty());
    QVERIFY(loop.steer("new-input", update));
    QTRY_COMPARE(server.Requests.size(), 2);
    QCOMPARE(
        server.Requests.last()["reasoning"].toObject()["effort"].toString(),
        expected);
    if (setting.isEmpty() && expected == "medium") {
      QVERIFY(loop.answerEffort()["reason"] != "steer");
      QVERIFY(loop.steer("more", "Keep it short."));
      QTRY_COMPARE(server.Requests.size(), 3);
      QCOMPARE(loop.answerEffort()["level"], "medium");
      const auto input = server.Requests.last()["input"].toArray();
      QCOMPARE(input.size(), 3);
      QCOMPARE(input.at(0).toObject()["content"], "Hello");
      QCOMPARE(input.at(1).toObject()["content"], update);
      QCOMPARE(input.at(2).toObject()["content"], "Keep it short.");
    }
    server.respond(server.Requests.size() - 1, profile.Protocol, "Welcome!");
    QTRY_VERIFY(!loop.running());
    QCOMPARE(loop.status(), "succeeded");
  }
  void stopWinsOverSteering() {
    ModelServer server;
    auto budget = std::make_shared<RunBudget>();
    HarnessLoop loop("project", "root", server.profile(), "", budget);
    loop.start("Test", "Initial question", "");
    QTRY_COMPARE(server.Requests.size(), 1);
    QVERIFY(loop.steer("correction", "Only verify the return value."));
    loop.cancel();
    QTRY_VERIFY(!loop.running());
    QCOMPARE(loop.status(), "cancelled");
    QCOMPARE(server.Requests.size(), 1);
  }
};
QTEST_GUILESS_MAIN(InteractionTests)
#include "InteractionTests.moc"
