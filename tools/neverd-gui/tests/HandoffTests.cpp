//===- HandoffTests.cpp - Linked desktop qualification ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "BytecodeView.h"
#include "ChooserView.h"
#include "CodeView.h"
#include "DisassemblyView.h"
#include "Docking.h"
#include "ListingView.h"
#include "MainWindow.h"
#include "PluginServices.h"
#include "Theme.h"
#include "WindowFrame.h"
#include "app/QuickMarkdownDocument.h"
#include "client/WorkspaceClient.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"
#include "platform/HarnessAppearance.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickView>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QWindow>

using namespace neverd::gui;
using neverd::harness::WorkspaceClient;

namespace {
QByteArray bytes(const QString &file) {
  QFile input(file);
  return input.open(QIODevice::ReadOnly) ? input.readAll() : QByteArray{};
}
QMessageBox *dialog(QWidget &window, const QString &name) {
  for (auto *box : window.findChildren<QMessageBox *>(name))
    if (box->isVisible())
      return box;
  return nullptr;
}
// Repeater delegates belong to the visual tree, not the QObject tree.
QQuickItem *control(QQuickItem *root, const QString &name) {
  if (root->isVisible() && root->objectName() == name)
    return root;
  for (auto *child : root->childItems())
    if (auto *match = control(child, name))
      return match;
  return nullptr;
}
bool click(QQuickView &panel, const QString &name) {
  auto *button = control(panel.rootObject(), name);
  return button && button->isEnabled() &&
         QMetaObject::invokeMethod(button, "click");
}
} // namespace

class HandoffTests final : public QObject {
  Q_OBJECT
  QTemporaryDir root;
  QString input;
  QByteArray original;

private slots:
  void initTestCase() {
    QVERIFY(root.isValid());
    QCoreApplication::setOrganizationName("NeverDHandoffTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.path());
    qputenv("NEVERD_HARNESS_HOME", root.path().toUtf8());
    // Exercise the same window chrome and palette as a normal workbench.
    WindowFrame::frameDialogs(*qApp);
    Theme::instance().apply();
    configureDocking();
    qmlRegisterSingletonType(QUrl::fromLocalFile(TEST_QML "Theme.qml"),
                             "NeverD.Harness", 1, 0, "Theme");
    qmlRegisterType<neverd::harness::QuickMarkdownDocument>(
        "NeverD.Harness", 1, 0, "MarkdownDocument");
    input = root.filePath("sample.dll");
    const auto fixture = qEnvironmentVariable("NEVERD_HARNESS_FIXTURE");
    if (!fixture.isEmpty())
      QVERIFY(QFile::copy(fixture, input));
    else {
      const auto compiler = QStandardPaths::findExecutable("clang");
      const auto linker = QStandardPaths::findExecutable("lld-link");
      if (compiler.isEmpty() || linker.isEmpty())
        QSKIP("Provide NEVERD_HARNESS_FIXTURE or install clang and lld-link.");
      const auto object = root.filePath("codec.obj");
      QCOMPARE(
          QProcess::execute(compiler, {"--target=x86_64-pc-windows-msvc", "-O1",
                                       "-c", TEST_CODEC, "-o", object}),
          0);
      QCOMPARE(QProcess::execute(linker,
                                 {"/dll", "/noentry", "/out:" + input, object}),
               0);
    }
    original = bytes(input);
    QVERIFY(!original.isEmpty());
  }

  void attachedEvidence() {
    const auto file = root.filePath("attached.dll");
    QVERIFY(QFile::copy(input, file));
    Session session(QStringLiteral(TEST_WORKER));
    session.open(file);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 30000);
    GuiSessionBroker broker;
    connect(&broker, &GuiSessionBroker::queryRequested, &session,
            &Session::externalQuery);
    connect(&session, &Session::externalResponse, &broker,
            &GuiSessionBroker::reply);
    const auto context = session.pluginServices().currentContext();
    broker.setSelection(context);
    broker.setWorkerCapabilities(session.workerCapabilities());
    QVERIFY2(broker.start(), qPrintable(broker.status()));
    QProcess client;
    client.start(TEST_PYTHON, {"-I", "-B", TEST_EVIDENCE, TEST_HARNESS_CLI});
    QVERIFY(client.waitForStarted());
    const QJsonObject fixture{{"context", context},
                              {"attachment", broker.credentialFile()}};
    client.write(QJsonDocument(fixture).toJson(QJsonDocument::Compact) + '\n');
    client.closeWriteChannel();
    QTRY_VERIFY_WITH_TIMEOUT(client.state() == QProcess::NotRunning, 60000);
    QVERIFY2(client.exitStatus() == QProcess::NormalExit &&
                 client.exitCode() == 0,
             client.readAllStandardError().constData());
  }

  void scriptContextFollowsWorkbench() {
    Session session(QStringLiteral(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker shared;
    MainWindow window(session, mcp, shared, QStringLiteral(TEST_HARNESS_UI));
    window.setLayoutPath(root.filePath("document-layout.json"));
    window.resize(1400, 900);
    window.initializeLayout();
    window.show();
    QFile file(root.filePath("notes.js"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write("function doubleValue(n) {\n  return n + n;\n}\n") > 0);
    file.close();
    window.openFile(file.fileName());
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<BytecodeView *>(), 10000);
    QVERIFY(!session.loaded());
    QVERIFY(
        !session.pluginServices().currentContext().value("loaded").toBool());
    // The document is ready before the plugin host has necessarily laid
    // out its new binding. Do not pin the retired project's hidden button.
    const auto visibleButton =
        [&window](const QString &name) -> QAbstractButton * {
      for (auto *button : window.findChildren<QAbstractButton *>(name))
        if (button->isVisible())
          return button;
      return nullptr;
    };
    QTRY_VERIFY_WITH_TIMEOUT(visibleButton("NeverDHarnessLauncher"), 10000);
    visibleButton("NeverDHarnessLauncher")->click();
    QTRY_VERIFY_WITH_TIMEOUT(visibleButton("NeverDHarnessIncludeContext"),
                             10000);
    auto *chip = visibleButton("NeverDHarnessIncludeContext");
    QVERIFY(chip->text().contains("notes.js"));
    auto *document = window.findChild<BytecodeView *>();
    document->code()->text()->setCursorLine(1);
    QTRY_VERIFY(chip->text().contains("L2"));
    QVERIFY(!chip->text().contains("0x"));
    QVERIFY(!shared.enabled());
    auto &plugins = session.pluginServices();
    const auto context = plugins.currentContext("neverd.harness-ui");
    QCOMPARE(context["document"].toString(), QString("web"));
    QCOMPARE(context["document_selection"].toObject()["offset"].toInt(-1), 1);
    QVERIFY(!plugins.currentContext("other.plugin").contains("input_path"));
    QVERIFY(!plugins.jobs().context().contains("document_selection"));
    QVERIFY(!context.contains("address"));
    GuiSessionBroker broker;
    broker.setDocument(context);
    QVERIFY2(broker.start(), qPrintable(broker.status()));
    QProcess client;
    client.start(TEST_PYTHON, {"-I", "-B", TEST_EVIDENCE, TEST_HARNESS_CLI});
    QVERIFY(client.waitForStarted());
    const QJsonObject fixture{{"context", context},
                              {"attachment", broker.credentialFile()}};
    client.write(QJsonDocument(fixture).toJson(QJsonDocument::Compact) + '\n');
    client.closeWriteChannel();
    QTRY_VERIFY_WITH_TIMEOUT(client.state() == QProcess::NotRunning, 60000);
    QVERIFY2(client.exitStatus() == QProcess::NormalExit &&
                 client.exitCode() == 0,
             client.readAllStandardError().constData());
    // Reselecting the same file must still revoke the previous project owner.
    window.openFile(file.fileName());
    QTRY_VERIFY(plugins.currentContext("neverd.harness-ui")["project_id"] !=
                context["project_id"]);
    QVERIFY(!shared.enabled());
  }

  void documentEvidenceOpensInMainWindow() {
    // No chat plugin is necessary to use a standalone reader.
    Session session(QStringLiteral(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker shared;
    MainWindow window(session, mcp, shared);
    window.setLayoutPath(root.filePath("source-layout.json"));
    window.resize(1400, 900);
    window.initializeLayout();
    window.show();
    QFile file(root.filePath("gallery.js"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write("function paint() {\n  const width = 320;\n"
                       "  return width;\n}\n\n"
                       "export const total = (width, n) => {\n"
                       "  return width * n;\n};\n") > 0);
    file.close();
    window.openFile(file.fileName());
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<BytecodeView *>(), 10000);
    auto *code = window.findChild<BytecodeView *>()->code()->text();
    QCOMPARE(code->cursorLine(), 0);

    QString error;
    WorkspaceClient client(root.filePath("documents-home"));
    connect(&client, &WorkspaceClient::operationError, this,
            [&](const QString &message) { error = message; });
    QVERIFY2(client.initialize({}, error), qPrintable(error));
    QVERIFY(client.createProject("Gallery", root.filePath("gallery")));
    client.addObject(file.fileName());
    QTRY_VERIFY_WITH_TIMEOUT(!client.selectedObjectId().isEmpty(), 10000);
    client.inspectObject(client.selectedObjectId(),
                         R"({"function":0,"view":"source","offset":2})",
                         "script-read");
    QTRY_VERIFY_WITH_TIMEOUT(!client.evidence()["id"].toString().isEmpty() ||
                                 !error.isEmpty(),
                             10000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const auto evidence = client.evidence();
    QCOMPARE(evidence["representation"].toString(), QString("script-read"));
    QVERIFY2(evidence["text"].toString().contains("return width;"),
             qPrintable(evidence["text"].toString()));
    QVERIFY(evidence["address"].toString().isEmpty());
    QVERIFY(!evidence.contains("location"));
    QVERIFY(evidence["hasDocumentLocation"].toBool());
    QVERIFY(!evidence["hasWorkbenchLocation"].toBool());
    auto id = evidence["id"].toString();
    neverd::harness::HarnessAppearance appearance(
        root.filePath("document-look"), QApplication::font());
    QQuickView panel;
    panel.setColor(appearance.chromeColor("Window", appearance.themeMode()));
    panel.rootContext()->setContextProperty("appearance", &appearance);
    panel.setResizeMode(QQuickView::SizeRootObjectToView);
    panel.resize(352, 710);
    panel.setInitialProperties({{"backend", QVariant::fromValue(&client)}});
    panel.setSource(QUrl::fromLocalFile(TEST_QML "EvidenceView.qml"));
    QVERIFY(panel.status() == QQuickView::Ready);
    panel.show();
    QTRY_VERIFY(control(panel.rootObject(), "openEvidenceInGui"));
    QVERIFY(control(panel.rootObject(), "inspect_functions"));
    QVERIFY(!control(panel.rootObject(), "inspect_instructions"));
    QVERIFY(!control(panel.rootObject(), "proposeRename"));
    auto *field = control(panel.rootObject(), "scriptFunction");
    QVERIFY(field);
    QTRY_COMPARE(field->property("text").toString(), QString("0"));
    const auto dir = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    if (!dir.isEmpty()) {
      QTRY_VERIFY(QTest::qWaitForWindowExposed(&panel));
      QVERIFY(panel.grabWindow().save(dir + "/web-rail.png"));
    }
    QVERIFY(click(panel, "openEvidenceInGui"));
    QTRY_VERIFY_WITH_TIMEOUT(code->cursorLine() == 2 || !error.isEmpty() ||
                                 client.evidence().contains("workbenches"),
                             10000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(code->cursorLine(), 2);
    QCOMPARE(window.disassembly()->listing()->bytecodeRow(), 2);
    QVERIFY(!session.loaded() && !shared.enabled() &&
            !QApplication::activeModalWidget());

    // Searching the original file must not jump to the first match,
    // even if the only match is inside an indexed section. A deliberate
    // read verifies that row; a separate action opens it in the workbench.
    auto *filter = control(panel.rootObject(), "scriptFilter");
    auto *scope = control(panel.rootObject(), "scriptScope");
    QVERIFY(filter && scope);
    QVERIFY(scope->setProperty("currentIndex", 1));
    QCOMPARE(scope->property("currentValue").toString(), QString("source"));
    QVERIFY(filter->setProperty("text", "WiDtH * n"));
    QVERIFY(click(panel, "scriptSearch"));
    QTRY_VERIFY_WITH_TIMEOUT(
        control(panel.rootObject(), "scriptMatch0") || !error.isEmpty(), 10000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(!client.evidence()["hasDocumentLocation"].toBool());
    QVERIFY(!control(panel.rootObject(), "openEvidenceInGui"));
    QCOMPARE(code->cursorLine(), 2);
    if (!dir.isEmpty()) {
      QVERIFY(panel.grabWindow().save(dir + "/web-find.png"));
    }
    QVERIFY(click(panel, "scriptMatch0"));
    QTRY_VERIFY_WITH_TIMEOUT(
        client.evidence()["hasDocumentLocation"].toBool() || !error.isEmpty(),
        10000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    id = client.evidence()["id"].toString();
    QCOMPARE(client.evidence()["arguments"].toMap()["offset"].toInt(), 6);
    QVERIFY(client.evidence()["text"].toString().contains("width * n"));
    QCOMPARE(code->cursorLine(), 2);
    QTRY_VERIFY(control(panel.rootObject(), "openEvidenceInGui"));
    if (!dir.isEmpty())
      QVERIFY(panel.grabWindow().save(dir + "/web-verified.png"));
    QVERIFY(click(panel, "openEvidenceInGui"));
    QTRY_COMPARE_WITH_TIMEOUT(code->cursorLine(), 6, 10000);
    QCOMPARE(window.disassembly()->listing()->bytecodeRow(), 6);
    if (!dir.isEmpty())
      QVERIFY(window.grab().save(dir + "/web-return-line-7.png"));
    // Inspecting the hit did not move either cursor or add an intermediate
    // stop. One step takes both panes back to the original citation.
    window.actions().action(ActionId::JumpBack)->trigger();
    QCOMPARE(code->cursorLine(), 2);
    QCOMPARE(window.disassembly()->listing()->bytecodeRow(), 2);
    window.actions().action(ActionId::JumpForward)->trigger();
    QCOMPARE(code->cursorLine(), 6);
    QCOMPARE(window.disassembly()->listing()->bytecodeRow(), 6);

    // Engines with a JS parser also expose sections. The second function
    // begins on original line 6, not on the first line of the whole file.
    auto *method = window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(method);
    if (method->count() > 1) {
      QCOMPARE(method->count(), 3);
      client.inspectObject(client.selectedObjectId(),
                           R"({"function":2,"view":"source","offset":0})",
                           "script-read");
      QTRY_VERIFY_WITH_TIMEOUT((!client.evidence()["id"].toString().isEmpty() &&
                                client.evidence()["id"].toString() != id) ||
                                   !error.isEmpty(),
                               10000);
      QVERIFY2(error.isEmpty(), qPrintable(error));
      id = client.evidence()["id"].toString();
      QVERIFY(client.evidence()["hasDocumentLocation"].toBool());
      QTRY_COMPARE(field->property("text").toString(), QString("2"));
      QVERIFY(click(panel, "openEvidenceInGui"));
      QTRY_COMPARE_WITH_TIMEOUT(method->currentIndex(), 2, 10000);
      QCOMPARE(code->cursorLine(), 0);
      QCOMPARE(window.disassembly()->listing()->bytecodeRow(), 5);
      QVERIFY(code->allText().contains("width * n"));
      QVERIFY(!code->allText().contains("function paint"));
      if (!dir.isEmpty()) {
        QVERIFY(window.grab().save(dir + "/web-return-line-6.png"));
      }
    }

    // A file replacement on disk must not navigate even while its earlier
    // snapshot is still visible in the open workbench.
    code->setCursorLine(1);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QVERIFY(file.write("let replacement = true;\n") > 0);
    file.close();
    client.openEvidenceInGui(id);
    QTRY_VERIFY_WITH_TIMEOUT(!error.isEmpty(), 10000);
    QCOMPARE(code->cursorLine(), 1);
    QVERIFY(client.prepareClose());
  }

  void inspectorFollowsProviderChanges() {
    WorkspaceClient client(root.filePath("provider-home"));
    QString error;
    connect(&client, &WorkspaceClient::operationError, this,
            [&](const QString &issue) { error = issue; });
    QVERIFY2(client.initialize({}, error), qPrintable(error));
    QVERIFY(client.createProject("Providers", root.filePath("providers")));
    const auto file = root.filePath("providers.dll");
    QVERIFY(QFile::copy(input, file));
    client.addObject(file);
    QTRY_VERIFY_WITH_TIMEOUT(!client.selectedObjectId().isEmpty(), 15000);
    const QVariantMap model{{"model", "mock"},
                            {"protocol", "chat-completions"},
                            {"url", "http://127.0.0.1:1/chat/completions"},
                            {"contextTokens", 64000},
                            {"outputTokens", 4096},
                            {"timeoutSeconds", 30}};
    QString previous;
    QString previousPath;
    const QStringList providers{"", "", TEST_MCP, TEST_MCP, TEST_FIXTURE_MCP,
                                ""};
    for (const auto &path : providers) {
      QVERIFY(client.updateModelSettings(model, "", false, path));
      const auto id = client.evidence()["id"];
      client.inspectObject(client.selectedObjectId(), "ValidatePacket", "cfg");
      QTRY_VERIFY_WITH_TIMEOUT(
          client.evidence()["id"] != id || !error.isEmpty(), 30000);
      QVERIFY2(error.isEmpty(), qPrintable(error));
      const auto evidence = client.evidence();
      QVERIFY(evidence["successful"].toBool());
      QVERIFY(evidence["complete"].toBool());
      const auto source = evidence["analysisSession"].toString();
      QVERIFY(!source.isEmpty());
      QCOMPARE(source == previous, !previous.isEmpty() && previousPath == path);
      QCOMPARE(evidence.contains("location"), path.isEmpty());
      QCOMPARE(evidence["representation"].toString(), "cfg");
      QCOMPARE(evidence["hasWorkbenchLocation"].toBool(), path.isEmpty());
      previous = source;
      previousPath = path;
    }
    QVERIFY(client.prepareClose());
  }

  void unbundledWorkbenchOffersHandoffs() {
    Session session(QStringLiteral(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker);
    auto &server = window.instanceServer();
    QVERIFY2(server.listening(), qPrintable(server.errorString()));
    QLocalSocket reader;
    reader.connectToServer(server.serverName());
    QTRY_COMPARE(reader.state(), QLocalSocket::ConnectedState);
    reader.write("{\"cmd\":\"get_info\"}\n");
    QTRY_VERIFY(reader.canReadLine());
    const auto info = QJsonDocument::fromJson(reader.readLine()).object();
    const auto handoff = info["handoff"].toObject();
    QCOMPARE(handoff["version"].toInt(), InstanceServer::HandoffVersion);
    const auto operations = handoff["operations"].toArray();
    for (auto kind : {"location", "rename", "undo", "receipt"})
      QVERIFY2(operations.contains(kind), kind);
  }

  void evidenceRouting() {
    const auto project = root.filePath("routing");
    const auto file = root.filePath("original.dll");
    QVERIFY(QFile::copy(input, file));
    WorkspaceClient client(root.filePath("routing-home"));
    QString error;
    connect(&client, &WorkspaceClient::operationError, this,
            [&](const QString &issue) { error = issue; });
    QVERIFY2(client.initialize({}, error), qPrintable(error));
    QVERIFY(client.createProject("Routing", project));
    client.addObject(file);
    QTRY_VERIFY_WITH_TIMEOUT(!client.selectedObjectId().isEmpty(), 15000);
    client.inspectObject(client.selectedObjectId(), "ValidatePacket", "disasm");
    QTRY_VERIFY_WITH_TIMEOUT(!client.evidence().isEmpty() || !error.isEmpty(),
                             30000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const auto saved = client.evidence();
    QVERIFY(saved["hasWorkbenchLocation"].toBool());
    QCOMPARE(saved["representation"].toString(), "disasm");
    const auto id = saved["id"].toString();
    const auto rva = addressValue(saved["location"].toMap()["rva"].toString());
    QVERIFY(rva);

    // An older workbench can advertise the same open project but cannot
    // receive a review. Discovery must not mark a write as attempted.
    InstanceServer legacy;
    legacy.setInfo([&] {
      return QJsonObject{{"loaded", true},
                         {"project", file},
                         {"generation", "original"},
                         {"revision", "1"},
                         {"sha256", saved["sha256"].toString()}};
    });
    QVERIFY(legacy.start());
    client.proposeRename(id, "ReviewPacket");
    QTRY_VERIFY_WITH_TIMEOUT(!client.changes().isEmpty(), 30000);
    const auto pending = client.changes().first().toMap();
    QVERIFY(!pending["reviewDigest"].toString().isEmpty());
    QVERIFY(client.reviewInGui(pending["id"].toString()));
    QTRY_VERIFY_WITH_TIMEOUT(!client.reviewBusy() && !error.isEmpty(), 15000);
    QCOMPARE(client.changes().first().toMap()["status"].toString(), "pending");
    QVERIFY(!client.changes().first().toMap().contains("writeAttempted"));
    error.clear();
    int deliveries = 0;
    legacy.setHandoffHandler({"rename"}, [&](auto *peer, const auto &) {
      ++deliveries;
      InstanceServer::reply(peer, {{"status", "rejected"}});
    });
    QVERIFY(client.reviewInGui(pending["id"].toString()));
    QTRY_VERIFY_WITH_TIMEOUT(!client.reviewBusy() && !error.isEmpty(), 15000);
    QCOMPARE(deliveries, 0); // A rename requires receipt recovery too.
    QCOMPARE(client.changes().first().toMap()["status"].toString(), "pending");
    error.clear();

    // Independent instance probes with the same build, but distinct projects.
    // They receive no link until the analyst selects a destination.
    InstanceServer first, second;
    const auto moved = root.filePath("moved.dll");
    const auto other = root.filePath("copy.dll");
    QVERIFY(QFile::copy(input, other));
    QVERIFY(QFile::rename(file, moved));
    QString opened;
    auto serve = [&](InstanceServer &server, const QString &path) {
      server.setInfo([&, path] {
        return QJsonObject{{"loaded", true},
                           {"project", path},
                           {"generation", "1/2"},
                           {"revision", "6"},
                           {"sha256", saved["sha256"].toString()}};
      });
      server.setHandoffHandler(
          {"location"},
          [&, path](QLocalSocket *peer, const QJsonObject &request) {
            const auto link = parseDeepLink(request["uri"].toString()).link;
            QVERIFY(link);
            QCOMPARE(link->address(0x70000000),
                     std::optional<Address>(0x70000000 + *rva));
            QCOMPARE(link->sha256, saved["sha256"].toString());
            QCOMPARE(link->shownView(), LinkView::Disasm);
            opened = path;
            InstanceServer::reply(peer, {{"status", "linked"}});
          });
      QVERIFY(server.start());
    };
    serve(first, moved);
    serve(second, other);
    client.openEvidenceInGui(id);
    QTRY_COMPARE_WITH_TIMEOUT(client.evidence()["workbenches"].toList().size(),
                              2, 10000);
    QVERIFY(opened.isEmpty());
    const auto options = client.evidence()["workbenches"].toList();
    client.openEvidenceInGui(
        id, options.first().toString().startsWith(moved) ? 0 : 1);
    QTRY_COMPARE(opened, moved);
    opened.clear();
    // Replacing the original path while the picker is open must not
    // authorize a previously discovered destination.
    client.openEvidenceInGui(id);
    QTRY_COMPARE_WITH_TIMEOUT(client.evidence()["workbenches"].toList().size(),
                              2, 10000);
    QFile replacement(file);
    QVERIFY(replacement.open(QIODevice::WriteOnly));
    replacement.write("different build");
    replacement.close();
    client.openEvidenceInGui(id, 0);
    QTRY_VERIFY_WITH_TIMEOUT(!error.isEmpty() || !opened.isEmpty(), 10000);
    QVERIFY(opened.isEmpty());
    QVERIFY(!error.isEmpty());
    error.clear();
    client.openEvidenceInGui(id);
    QTRY_VERIFY_WITH_TIMEOUT(!error.isEmpty(), 10000);
    QVERIFY(!client.evidence().contains("workbenches"));
    QVERIFY(opened.isEmpty());
    QVERIFY(QFile::remove(file));
    QVERIFY(QFile::rename(moved, file));
    const auto descriptor =
        project + "/.nd-harness/evidence/" + id + "/evidence.json";
    const auto record = QJsonDocument::fromJson(bytes(descriptor)).object();
    const auto changes = client.changes().size();
    for (const QString invalid :
         {"revision", "rva", "state", "view", "address", "complete",
          "successful", "analysisProject"}) {
      auto stale = record;
      auto location = stale["location"].toObject();
      if (invalid == "revision" || invalid == "analysisProject")
        stale[invalid] = "";
      else if (invalid == "complete" || invalid == "successful")
        stale[invalid] = false;
      else if (invalid == "address")
        stale["address"] = "neverd://result/42";
      else
        location.remove(invalid);
      stale["location"] = location;
      // A stored hint must not decide what this session can do.
      stale["hasWorkbenchLocation"] = true;
      QFile out(descriptor);
      QVERIFY(out.open(QIODevice::WriteOnly));
      out.write(QJsonDocument(stale).toJson());
      out.close();
      error.clear();
      QVERIFY(client.openEvidence(id));
      QVERIFY2(!client.evidence()["hasWorkbenchLocation"].toBool(),
               qPrintable(invalid));
      client.proposeRename(id, "HistoricalName");
      QTRY_VERIFY(!error.isEmpty());
      QVERIFY(!client.evidenceBusy());
      QCOMPARE(client.changes().size(), changes);
      error.clear();
      client.openEvidenceInGui(id);
      QTRY_VERIFY(!error.isEmpty());
      QVERIFY(!client.evidence().contains("workbenches"));
      QVERIFY(opened.isEmpty());
    }
    // A cached inspector row cannot stand in for a missing citation.
    QVERIFY(QFile::remove(descriptor));
    error.clear();
    client.openEvidenceInGui(id);
    QTRY_VERIFY(!error.isEmpty());
    QVERIFY(opened.isEmpty());
    QVERIFY(client.prepareClose());
  }

  void roundTrip() {
    const auto project = root.filePath("investigation");
    const auto worker = QStringLiteral(TEST_WORKER);
    Session session(worker);
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker, QStringLiteral(TEST_HARNESS_UI));
    window.setLayoutPath(root.filePath("layout.json"));
    window.resize(1400, 900);
    window.initializeLayout();
    window.show();
    QVERIFY2(window.instanceServer().listening(),
             qPrintable(window.instanceServer().errorString()));
    session.open(input);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 30000);
    auto workspace = std::make_unique<WorkspaceClient>(root.path());
    QString error;
    const auto observe = [&] {
      connect(workspace.get(), &WorkspaceClient::operationError, this,
              [&](const QString &message) {
                error = message;
                qInfo() << message;
              });
    };
    observe();
    QVERIFY2(workspace->initialize({}, error), qPrintable(error));
    QVERIFY(workspace->createProject("Codec", project));
    workspace->addObject(input);
    QTRY_VERIFY_WITH_TIMEOUT(!workspace->selectedObjectId().isEmpty(), 10000);
    const auto object = workspace->selectedObjectId();
    const auto projectId = workspace->activeId();
    workspace->setDraft("What does ValidatePacket check?");
    QVERIFY(workspace->saveRequest(object));
    // Exercise the shipped standalone panels and their QML bindings, as well
    // as the subprocess protocol, native plugin, dialogs and writer.
    neverd::harness::HarnessAppearance appearance(root.path(),
                                                  QApplication::font());
    auto preferences = appearance.preferences();
    preferences["language"] = "en";
    QCOMPARE(appearance.save(preferences), QString{});
    QQuickView panel;
    panel.setColor(appearance.chromeColor("Window", appearance.themeMode()));
    panel.rootContext()->setContextProperty("appearance", &appearance);
    panel.setResizeMode(QQuickView::SizeRootObjectToView);
    panel.resize(720, 900);
    const auto showPanel = [&](const QString &name) {
      panel.setInitialProperties(
          {{"backend", QVariant::fromValue(workspace.get())}});
      panel.setSource(QUrl::fromLocalFile(TEST_QML + name));
      panel.show();
      return panel.status() == QQuickView::Ready;
    };
    QVERIFY(showPanel("EvidenceView.qml"));
    auto *query = control(panel.rootObject(), "evidenceQuery");
    QVERIFY(query);
    QVERIFY(query->setProperty("text", "PacketChecksum"));
    bool linked = false;
    connect(workspace.get(), &WorkspaceClient::notice, this,
            [&](const QString &notice) {
              qInfo() << notice;
              if (notice.contains("linked"))
                linked = true;
            });
    // Reading a snapshot is local. Opening that snapshot in the workbench
    // must show incoming references at the saved target, not at the draft.
    QVERIFY(click(panel, "inspect_xrefs"));
    QTRY_VERIFY_WITH_TIMEOUT(
        !workspace->evidence().isEmpty() || !error.isEmpty(), 30000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const auto references = workspace->evidence();
    QCOMPARE(references["representation"].toString(), "xrefs");
    QVERIFY(references["hasWorkbenchLocation"].toBool());
    const auto dialogForReferences = []() -> QDialog * {
      for (auto *widget : QApplication::topLevelWidgets())
        if (widget->isVisible() && widget->objectName() == "referencesDialog")
          return qobject_cast<QDialog *>(widget);
      return nullptr;
    };
    QVERIFY(!dialogForReferences());
    QTRY_VERIFY(control(panel.rootObject(), "openEvidenceInGui"));
    QTRY_VERIFY(control(panel.rootObject(), "referenceHeading"));
    const auto captures = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    if (!captures.isEmpty())
      QVERIFY(panel.grabWindow().save(captures + "/evidence.png"));
    // Focus mode covers the original workbench. An external request
    // arrives with the keyboard in Harness, not in the destination pane.
    auto *mode = window.actions().action(ActionId::ViewFocusMode);
    QVERIFY(mode && mode->isEnabled());
    mode->trigger();
    auto *reader = window.disassembly()->window();
    QVERIFY(reader != &window);
    panel.requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(&panel));
    QVERIFY(query->setProperty("text", "not the saved address"));
    QVERIFY(click(panel, "openEvidenceInGui"));
    QTRY_VERIFY_WITH_TIMEOUT(dialogForReferences() || !error.isEmpty(), 10000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    auto *xref = dialogForReferences();
    QVERIFY(xref);
    QCOMPARE(xref->windowHandle()->transientParent(), reader->windowHandle());
    QVERIFY(xref->windowTitle().contains(
        references["address"].toString().sliced(2), Qt::CaseInsensitive));
    // The fixture's call can be inlined. Whether or not there is a
    // reference, wait for the real chooser and compare the two results.
    auto *chooser = xref->findChild<ChooserView *>();
    QVERIFY(chooser);
    const auto snapshot =
        QJsonDocument::fromJson(references["text"].toString().toUtf8())
            .object();
    const auto count = snapshot.value("total").toInt(-1);
    QVERIFY(count >= 0);
    QTRY_VERIFY_WITH_TIMEOUT(!chooser->model().loading(), 10000);
    QCOMPARE(chooser->model().total(), count);
    if (count > 0) {
      const auto rows = snapshot.value("rows").toArray();
      QVERIFY(!rows.isEmpty());
      bool ok = false;
      const auto from =
          rows.first().toArray().first().toString().toULongLong(&ok, 0);
      QVERIFY(ok);
      QTRY_COMPARE_WITH_TIMEOUT(chooser->model().addressAt(0),
                                std::optional<Address>(from), 10000);
    }
    if (!captures.isEmpty())
      QVERIFY(xref->grab().save(captures + "/references.png"));
    QTRY_VERIFY_WITH_TIMEOUT(linked || !error.isEmpty(), 10000);
    QVERIFY2(linked, qPrintable(error));
    xref->reject();
    QTRY_VERIFY(!dialogForReferences());
    mode->trigger();
    QTRY_COMPARE(window.disassembly()->window(), &window);
    panel.requestActivate();
    QVERIFY(query->setProperty("text", "ValidatePacket"));
    QVERIFY(click(panel, "inspect_disasm"));
    QTRY_VERIFY_WITH_TIMEOUT(
        workspace->evidence()["representation"] == "disasm" || !error.isEmpty(),
        30000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    // WorkspaceClient merges the subprocess response first and notifies
    // QML on the next turn. The previous snapshot also had an Open button.
    auto *disassemblyTab = control(panel.rootObject(), "inspect_disasm");
    QVERIFY(disassemblyTab);
    QTRY_VERIFY(disassemblyTab->property("checked").toBool());
    const auto evidence = workspace->evidence();
    const auto id = evidence["id"].toString();
    const auto location = evidence["location"].toMap();
    QVERIFY2(!location.isEmpty(),
             qPrintable(evidence["text"].toString().left(300)));
    const auto address = addressValue(evidence["address"].toString());
    QVERIFY(address);
    QCOMPARE(*address, *addressValue(session.metadata()["base_address"]) +
                           *addressValue(location["rva"].toString()));
    QCOMPARE(evidence["sha256"].toString(),
             QString::fromLatin1(
                 QCryptographicHash::hash(original, QCryptographicHash::Sha256)
                     .toHex()));
    linked = false;
    QVERIFY(!dialogForReferences());
    QVERIFY(query->setProperty("text", "not the saved location"));
    QTRY_VERIFY(control(panel.rootObject(), "openEvidenceInGui"));
    QVERIFY(click(panel, "openEvidenceInGui"));
    QTRY_VERIFY_WITH_TIMEOUT(linked || !error.isEmpty(), 30000);
    QVERIFY(!dialogForReferences());
    QVERIFY2(linked, qPrintable(error));
    QTRY_VERIFY(window.linkHere() &&
                window.linkHere()->address(*addressValue(
                    session.metadata()["base_address"])) == address);

    const auto question = QStringLiteral("Is the length checked before use?");
    auto *prompt = window.findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    auto *transfer = window.findChild<QToolButton *>("NeverDHarnessTransfer");
    QVERIFY(transfer && prompt);
    auto *listing = window.disassembly()->listing();
    listing->setFocus();
    QTRY_VERIFY(!listing->selectedText().trimmed().isEmpty());
    QTest::keyClick(listing, Qt::Key_Home);
    QTest::keyClick(listing, Qt::Key_End, Qt::ShiftModifier);
    const auto selected = listing->selectedText();
    QVERIFY(!selected.trimmed().isEmpty());
    QCOMPARE(
        session.pluginServices().currentContext()["selection_text"].toString(),
        selected);
    QCOMPARE(addressValue(session.pluginServices().currentContext()["address"]),
             address);
    prompt->setPlainText(question);
    const auto preview = [&] {
      return dialog(window, "InvestigationObservation");
    };
    transfer->click();
    QTRY_VERIFY(preview());
    QCOMPARE(preview()->windowHandle()->transientParent(),
             window.windowHandle());
    QVERIFY(preview()->text().contains(question));
    QVERIFY(preview()->text().contains(id));
    QVERIFY(preview()->text().contains(selected));
    preview()->button(QMessageBox::Cancel)->click();
    QTRY_VERIFY(!preview());
    QVERIFY(workspace->draftContext().isEmpty());
    // Move just the workbench chat away. The host still owns consent,
    // but the preview must not open behind the window that requested it.
    auto *launcher =
        window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *chat = window.findChild<QWidget *>("NeverDHarnessChat");
    auto *more = window.findChild<QToolButton *>("NeverDHarnessMore");
    auto *actions = window.findChild<QMenu *>("NeverDHarnessMoreMenu");
    QVERIFY(launcher && chat && more && actions);
    launcher->click();
    QTRY_VERIFY(chat->isVisible());
    more->click();
    QTRY_VERIFY(actions->isVisible());
    auto *toggle = actions->findChild<QAction *>("NeverDHarnessFloat");
    QVERIFY(toggle);
    actions->hide();
    toggle->trigger();
    QTRY_VERIFY(chat->isWindow() && chat->isVisible());
    QVERIFY(transfer->isVisible() && transfer->isEnabled());
    QTest::mouseClick(transfer, Qt::LeftButton);
    QTRY_VERIFY(preview());
    QCOMPARE(preview()->windowHandle()->transientParent(),
             chat->windowHandle());
    preview()->button(QMessageBox::Yes)->click();
    QTRY_COMPARE_WITH_TIMEOUT(workspace->draftContext().size(), 1, 10000);
    QCOMPARE(workspace->draft(), question);
    const auto observation = workspace->draftContext().first().toMap();
    QCOMPARE(observation["objectId"].toString(), object);
    QCOMPARE(workspace->messages().size(), 1);
    transfer->click();
    QTRY_VERIFY(preview());
    QVERIFY(workspace->createProject("Unrelated", root.filePath("elsewhere")));
    QTRY_VERIFY(!preview());
    chat->close();
    QVERIFY(workspace->draftContext().isEmpty());
    QVERIFY(workspace->selectProject(projectId));
    QCOMPARE(workspace->draftContext().size(), 1);

    QVERIFY(workspace->openEvidence(id));
    // WorkspaceClient returns its cache synchronously; QML receives the
    // selected project's evidenceChanged on the next event loop turn.
    QTRY_VERIFY(control(panel.rootObject(), "proposedName"));
    auto *name = control(panel.rootObject(), "proposedName");
    QVERIFY(name->setProperty("text", "CheckPacketLength"));
    QVERIFY(click(panel, "proposeRename"));
    QTRY_VERIFY_WITH_TIMEOUT(!workspace->changes().isEmpty(), 30000);
    const auto proposal = workspace->changes().first().toMap()["id"].toString();
    auto findChange = [&](const QString &id) {
      for (const auto &item : workspace->changes())
        if (item.toMap()["id"] == id)
          return item.toMap();
      return QVariantMap{};
    };
    auto change = [&] { return findChange(proposal); };
    QVERIFY(!change()["reviewDigest"].toString().isEmpty());
    // The workbench holds the writable project. An offline open rejected
    // before dispatch must leave the same review available for live approval.
    const auto digest = change()["reviewDigest"];
    error.clear();
    QVERIFY(workspace->applyChange(proposal));
    QTRY_VERIFY_WITH_TIMEOUT(!workspace->reviewBusy() && !error.isEmpty(),
                             30000);
    QCOMPARE(change()["status"].toString(), "pending");
    QCOMPARE(change()["reviewDigest"], digest);
    QCOMPARE(change()["liveAction"].toString(), "rename");
    QVERIFY(!change().contains("writeAttempted"));
    QVERIFY(!session.canUndo());
    error.clear();
    const auto approval = [&] {
      auto *box = dialog(window, "InvestigationRename");
      return box ? box
                 : dialog(*window.disassembly()->window(),
                          "InvestigationRename");
    };
    mode->trigger();
    reader = window.disassembly()->window();
    QVERIFY(reader != &window);
    QVERIFY(showPanel("ReviewView.qml"));
    QTRY_VERIFY(control(panel.rootObject(), "reviewInGui"));
    QVERIFY(click(panel, "reviewInGui"));
    QTRY_VERIFY_WITH_TIMEOUT(approval(), 20000);
    QCOMPARE(approval()->windowHandle()->transientParent(),
             reader->windowHandle());
    QVERIFY(approval()->text().contains("ValidatePacket"));
    QVERIFY(approval()->text().contains("CheckPacketLength"));
    QVERIFY(approval()->text().contains(id));
    approval()->button(QMessageBox::Cancel)->click();
    QTRY_VERIFY(!workspace->reviewBusy());
    mode->trigger();
    QTRY_COMPARE(window.disassembly()->window(), &window);
    QCOMPARE(change()["status"].toString(), "pending");
    QVERIFY(!session.canUndo());

    // A citation from a different revision must not reach the writer even
    // when its excerpt, build and persisted state still match.
    QFile descriptor(project + "/.nd-harness/evidence/" + id +
                     "/evidence.json");
    const auto savedRecord = bytes(descriptor.fileName());
    auto staleRecord = QJsonDocument::fromJson(savedRecord).object();
    staleRecord["revision"] = "different";
    QVERIFY(showPanel("EvidenceView.qml"));
    QTRY_VERIFY(control(panel.rootObject(), "openEvidenceInGui"));
    QVERIFY(descriptor.open(QIODevice::WriteOnly));
    QVERIFY(descriptor.write(QJsonDocument(staleRecord).toJson()) > 0);
    descriptor.close();
    QVERIFY(workspace->openEvidence(id));
    QTRY_VERIFY(!control(panel.rootObject(), "openEvidenceInGui"));
    QVERIFY(!control(panel.rootObject(), "proposeRename"));
    QVERIFY(!workspace->evidence()["workbenchHint"].toString().isEmpty());
    error.clear();
    QVERIFY(workspace->reviewInGui(proposal));
    QTRY_VERIFY(!error.isEmpty() || approval());
    QVERIFY(!approval());
    QCOMPARE(change()["status"].toString(), "pending");
    QVERIFY(descriptor.open(QIODevice::WriteOnly));
    QCOMPARE(descriptor.write(savedRecord), savedRecord.size());
    descriptor.close();
    QVERIFY(workspace->openEvidence(id));
    QTRY_VERIFY(control(panel.rootObject(), "proposeRename"));

    // A duplicate name is a definitive worker refusal, not a missing
    // receipt. The analyst must be able to dismiss it without a write.
    workspace->proposeRename(id, "PacketChecksum");
    QTRY_COMPARE_WITH_TIMEOUT(workspace->changes().size(), 2, 30000);
    QString duplicate;
    for (const auto &item : workspace->changes())
      if (item.toMap()["id"] != proposal)
        duplicate = item.toMap()["id"].toString();
    QVERIFY(!duplicate.isEmpty());
    error.clear();
    QVERIFY(workspace->reviewInGui(duplicate));
    QTRY_VERIFY_WITH_TIMEOUT(approval(), 20000);
    approval()->button(QMessageBox::Yes)->click();
    QTRY_VERIFY_WITH_TIMEOUT(!workspace->reviewBusy() && !error.isEmpty(),
                             10000);
    QCOMPARE(findChange(duplicate)["status"].toString(), "pending");
    QVERIFY(!findChange(duplicate).contains("receipt"));
    QVERIFY(!session.canUndo());
    workspace->dismissChange(duplicate);
    QCOMPARE(findChange(duplicate)["status"].toString(), "dismissed");
    error.clear();

    // Drop the real desktop channel after the worker's journal commit, before
    // readback. Recover after restarting both the client and the worker.
    QVERIFY(workspace->reviewInGui(proposal));
    QTRY_VERIFY_WITH_TIMEOUT(approval(), 20000);
    connect(
        &session, &Session::renamed, this,
        [&] { window.instanceServer().stop(); }, Qt::SingleShotConnection);
    approval()->button(QMessageBox::Yes)->click();
    QTRY_COMPARE_WITH_TIMEOUT(change()["status"].toString(), "uncertain",
                              30000);
    QTRY_VERIFY(session.canUndo());
    QCOMPARE(change()["liveAction"].toString(), "receipt");
    QVERIFY(!change()["canApply"].toBool());
    QVERIFY(!change()["canDismiss"].toBool());
    QCOMPARE(bytes(input), original);
    panel.setSource({});
    QVERIFY(workspace->prepareClose());
    workspace.reset();

    // The journaled rename now prompts on close, just like a staged note.
    // Decline an extra save: reopening must find the original receipt.
    QVERIFY(session.dirty());
    QVERIFY(!session.hasUncommittedChanges());
    const auto discardOnClose = [] {
      auto *box =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      QVERIFY(box);
      auto *discard = box->button(QMessageBox::Discard);
      if (!discard)
        box->reject();
      QVERIFY(discard);
      discard->click();
    };
    QTimer::singleShot(0, &window, discardOnClose);
    session.closeFile();
    QTRY_VERIFY_WITH_TIMEOUT(!session.loaded(), 30000);
    session.open(input);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded() && session.canUndo(), 30000);
    QVERIFY(window.instanceServer().start());
    workspace = std::make_unique<WorkspaceClient>(root.path());
    observe();
    QVERIFY2(workspace->initialize(project, error), qPrintable(error));
    QCOMPARE(workspace->draft(), question);
    QCOMPARE(workspace->draftContext().first().toMap(), observation);
    QVERIFY(workspace->openEvidence(observation["evidenceId"].toString()));
    QCOMPARE(workspace->evidence()["sourceEvidence"].toString(), id);
    QVERIFY(workspace->evidence()["text"].toString().contains(selected));
    QCOMPARE(change()["status"].toString(), "uncertain");
    QVERIFY(showPanel("ReviewView.qml"));
    QTRY_VERIFY(control(panel.rootObject(), "reviewInGui"));
    QVERIFY(click(panel, "reviewInGui"));
    QTRY_COMPARE_WITH_TIMEOUT(change()["status"].toString(), "applied", 30000);
    QCOMPARE(change()["receipt"].toMap()["name"].toString(),
             "CheckPacketLength");
    QCOMPARE(change()["receipt"].toMap()["cursor"].toInt(), 1);
    QVERIFY(!approval());

    // Intervention while reviewing must neither flush a staged note nor
    // undo the wrong command. Discard the note by explicitly reloading.
    QVERIFY(workspace->reviewInGui(proposal));
    QTRY_VERIFY_WITH_TIMEOUT(approval(), 20000);
    session.setComment(*address, "private note");
    QTRY_VERIFY(session.hasUncommittedChanges());
    QVERIFY(session.dirty());
    approval()->button(QMessageBox::Yes)->click();
    QTRY_VERIFY_WITH_TIMEOUT(!workspace->reviewBusy(), 10000);
    QCOMPARE(change()["status"].toString(), "applied");
    QVERIFY(session.dirty());
    const auto epoch = session.epoch();
    QTimer::singleShot(0, &window, discardOnClose);
    session.closeFile();
    QTRY_VERIFY_WITH_TIMEOUT(!session.loaded() && session.epoch() != epoch,
                             30000);
    session.open(input);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded() && session.canUndo(), 30000);
    QCOMPARE(session.history()["cursor"].toInt(), 1);
    QVERIFY(click(panel, "reviewInGui"));
    // Reopening can still be syncing project files after history is ready.
    // Session::publishReview refuses a write while a command is pending.
    QTRY_VERIFY_WITH_TIMEOUT(approval() && !session.queries().hasCommands(),
                             20000);
    approval()->button(QMessageBox::Yes)->click();
    QTRY_COMPARE_WITH_TIMEOUT(change()["status"].toString(), "undone", 30000);
    QVERIFY(session.dirty());
    QVERIFY(!session.hasUncommittedChanges());
    QCOMPARE(change()["undoReceipt"].toMap()["name"].toString(),
             "ValidatePacket");
    QCOMPARE(bytes(input), original);
    QTRY_VERIFY(session.canRedo());
    session.redo();
    QTRY_VERIFY(session.canUndo());
    error.clear();
    QVERIFY(workspace->openEvidence(id));
    workspace->openEvidenceInGui(id);
    QTRY_VERIFY_WITH_TIMEOUT(!error.isEmpty(), 10000);
    QCOMPARE(workspace->evidence()["id"].toString(), id);
    QVERIFY(workspace->prepareClose());
    QCOMPARE(bytes(input), original);
  }
};

QTEST_MAIN(HandoffTests)
#include "HandoffTests.moc"
