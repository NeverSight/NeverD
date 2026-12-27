//===- MemoryTests.cpp - Durable memory lifecycle contracts ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "Config.h"
#include "app/HarnessController.h"
#include "platform/Translation.h"
#include "project/MemoryStore.h"
#include "runtime/MemoryLearner.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>
#include <utility>

using namespace neverd::harness;
namespace {
QString uid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
QJsonObject sourceFor(const Project &project, bool object = false) {
  QJsonArray evidence;
  if (object)
    evidence.append(QJsonObject{{"id", uid()},
                                {"objectId", project.Objects[0].Id},
                                {"runId", uid()},
                                {"sha256", project.Objects[0].Sha256},
                                {"tool", "decompile"},
                                {"address", "0x140001000"},
                                {"revision", "7"},
                                {"complete", true},
                                {"successful", true}});
  return {{"version", 1},
          {"projectId", project.Id},
          {"objectId", object ? project.Objects[0].Id : ""},
          {"sha256", object ? project.Objects[0].Sha256 : ""},
          {"runId", uid()},
          {"agentId", uid()},
          {"sessionId", ""},
          {"createdAt",
           QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
          {"requestOrigin", object ? "delegated" : "user"},
          {"request", "以后先看导出函数。不要设置模型调用次数上限。"},
          {"answer", "GetMessageW 位于 0x140001000，调用 NtUserGetMessage。"},
          {"evidence", evidence}};
}
QJsonObject preference(const QString &text = "先检查导出函数。") {
  return {{"key", "analysis-entry"},     {"title", "优先检查导出函数"},
          {"category", "preference"},    {"text", text},
          {"basis", "request"},          {"quote", "以后先看导出函数。"},
          {"evidence_ids", QJsonArray{}}};
}
QJsonObject finding(const QJsonObject &source) {
  return {{"key", "GetMessageW-call"},
          {"title", "GetMessageW 调用关系"},
          {"category", "finding"},
          {"text", source["answer"]},
          {"basis", "answer"},
          {"quote", source["answer"]},
          {"evidence_ids",
           QJsonArray{source["evidence"].toArray()[0].toObject()["id"]}}};
}
QJsonObject response(const QString &text) {
  return {
      {"status", "completed"},
      {"output", QJsonArray{QJsonObject{
                     {"type", "message"},
                     {"role", "assistant"},
                     {"content", QJsonArray{QJsonObject{{"type", "output_text"},
                                                        {"text", text}}}}}}},
      {"usage", QJsonObject{{"input_tokens", 12}, {"output_tokens", 7}}}};
}
QJsonObject callMemory(const QString &name, const QString &callId,
                       const QJsonObject &args) {
  return {
      {"status", "completed"},
      {"output", QJsonArray{QJsonObject{
                     {"type", "function_call"},
                     {"call_id", callId},
                     {"name", name},
                     {"arguments", QString::fromUtf8(QJsonDocument(args).toJson(
                                       QJsonDocument::Compact))}}}}};
}
struct Workspace {
  QTemporaryDir Directory;
  Project Value;
  QString Error;
  Workspace() {
    const auto project =
        ProjectStore::create(Directory.filePath("project"), "research", Error);
    if (!project)
      return;
    Value = *project;
    QFile file(Directory.filePath("object.dll"));
    if (!file.open(QIODevice::WriteOnly)) {
      Error = file.errorString();
      return;
    }
    file.write("unique test binary bytes");
    file.close();
    ProjectStore::addObject(Value, ProjectStore::fingerprint(file.fileName()),
                            Error);
  }
};
class Server : public QObject {
public:
  QTcpServer Tcp;
  QList<QJsonObject> Requests;
  QList<QPointer<QTcpSocket>> Sockets;
  Server() {
    Tcp.listen(QHostAddress::LocalHost);
    connect(&Tcp, &QTcpServer::newConnection, this, [this] {
      auto *socket = Tcp.nextPendingConnection();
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
  ModelProfile profile(ModelProtocol protocol = ModelProtocol::Responses) {
    ModelProfile profile;
    profile.Model = "fixture";
    profile.Protocol = protocol;
    profile.BaseUrl = QString("http://127.0.0.1:%1/v1").arg(Tcp.serverPort());
    return profile;
  }
  void respond(int index, const QJsonObject &body) {
    const auto bytes = QJsonDocument(body).toJson(QJsonDocument::Compact);
    Sockets[index]->write(
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        "Connection: close\r\nContent-Length: " +
        QByteArray::number(bytes.size()) + "\r\n\r\n" + bytes);
    Sockets[index]->disconnectFromHost();
  }
};
} // namespace
class MemoryTests : public QObject {
  Q_OBJECT
private slots:
  void sourceErrorFollowsInterfaceLanguage() {
    Workspace workspace;
    QVERIFY2(workspace.Error.isEmpty(), qPrintable(workspace.Error));
    const auto restore = qScopeGuard(
        [language = interfaceLanguage()] { installTranslations(language); });
    for (const auto &code : {"en", "zh-CN", "ar", "en"}) {
      installTranslations(code);
      QString error;
      QVERIFY(!MemoryLearner::enqueue(workspace.Value, {}, {}, error));
      QVERIFY(!error.isEmpty());
      QCOMPARE(error == "Invalid completed-work memory source.",
               interfaceLanguage() == "en");
    }
  }
  // Redaction removes keys and local paths without eating the text around
  // them: URLs, evidence links, identifiers and CJK sentences survive.
  void redactionKeepsTheSurroundingText() {
    QCOMPARE(MemoryStore::redact("See https://example.com/a and "
                                 "nd-evidence://abc for details."),
             QString("See https://example.com/a and nd-evidence://abc for "
                     "details."));
    QCOMPARE(MemoryStore::redact("kiosk-mode-enabled-for-everyone stays"),
             QString("kiosk-mode-enabled-for-everyone stays"));
    QCOMPARE(MemoryStore::redact("key sk-abcdefghijklmnop1234 used"),
             QString("key [REDACTED] used"));
    QCOMPARE(MemoryStore::redact("Opened C:\\Users\\me\\a.exe today"),
             QString("Opened [LOCAL_PATH] today"));
    QCOMPARE(
        MemoryStore::redact(QString::fromUtf8(
            "\xe6\x96\x87\xe4\xbb\xb6/home/me/x.bin\xe9\x87\x8c\xe7\x9a\x84"
            "\xe5\x87\xbd\xe6\x95\xb0")),
        QString::fromUtf8("\xe6\x96\x87\xe4\xbb\xb6[LOCAL_PATH]\xe9\x87\x8c"
                          "\xe7\x9a\x84\xe5\x87\xbd\xe6\x95\xb0"));
    QCOMPARE(MemoryStore::redact("Entry at 0x401000", "x"),
             QString("Entry at 0x401000"));
    QCOMPARE(MemoryStore::redact("token abcdefgh123 here", "abcdefgh123"),
             QString("token [REDACTED] here"));
  }

  void malformedExistingMemoryIsNotReset() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    QString error;
    const auto path = QDir(ProjectStore::stateDirectory(workspace.Value))
                          .filePath("router/memory.json");
    QVERIFY(ProjectStore::writeJson(path, {}, error));
    QJsonArray records;
    QVERIFY(!MemoryStore::read(workspace.Value, {}, records, error));
    QVERIFY(
        !MemoryStore::append(workspace.Value, {}, "Do not overwrite", error));
    QJsonObject unchanged;
    QVERIFY(ProjectStore::readJson(path, unchanged, error));
    QVERIFY(unchanged.isEmpty());
  }
  void projectAndObjectSurviveRestartWithoutMixing() {
    Workspace workspace;
    QVERIFY2(workspace.Error.isEmpty(), qPrintable(workspace.Error));
    auto &project = workspace.Value;
    QString error;
    QVERIFY(MemoryStore::append(project, {}, "项目按 API 链路研究。", error));
    QVERIFY(ProjectStore::appendMemory(project, project.Objects[0],
                                       "Object-only note", error));
    const auto reopened = ProjectStore::open(project.Directory, error);
    QVERIFY(reopened);
    QJsonArray records;
    QVERIFY(MemoryStore::read(*reopened, {}, records, error));
    QCOMPARE(records.size(), 1);
    QCOMPARE(records[0].toObject()["text"], "项目按 API 链路研究。");
    QVERIFY(
        MemoryStore::read(*reopened, project.Objects[0].Id, records, error));
    QCOMPARE(records.size(), 1);
    QCOMPARE(records[0].toObject()["text"], "Object-only note");
    QVERIFY(!MemoryStore::read(*reopened, uid(), records, error));
  }
  void extractionIsAtomicAndRequiresRealQuotesAndEvidence() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    QString error;
    int added;
    auto source = sourceFor(workspace.Value, true);
    auto invalid = finding(source);
    invalid["evidence_ids"] = QJsonArray{uid()};
    QVERIFY(!MemoryStore::consolidate(
        workspace.Value, source, {finding(source), invalid}, added, error));
    QJsonArray records;
    QVERIFY(MemoryStore::read(workspace.Value, workspace.Value.Objects[0].Id,
                              records, error));
    QVERIFY(records.isEmpty());
    invalid = finding(source);
    invalid["quote"] = "Invented source text";
    QVERIFY(!MemoryStore::consolidate(workspace.Value, source, {invalid}, added,
                                      error));
    error.clear();
    QVERIFY(MemoryStore::consolidate(workspace.Value, source, {finding(source)},
                                     added, error));
    QCOMPARE(added, 1);
    source["agentId"] = uid();
    source["evidence"] = QJsonArray{};
    invalid["quote"] = source["answer"];
    invalid["evidence_ids"] = QJsonArray{};
    QVERIFY(!MemoryStore::consolidate(workspace.Value, source, {invalid}, added,
                                      error));
    source["sha256"] = QString(64, '0');
    QVERIFY(
        !MemoryStore::consolidate(workspace.Value, source, {}, added, error));
  }
  void conflictRequiresConfirmationAndForgetPreventsResurrection() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    auto source = sourceFor(workspace.Value);
    QString error;
    int added;
    QVERIFY(MemoryStore::consolidate(workspace.Value, source, {preference()},
                                     added, error));
    QVERIFY(MemoryStore::consolidate(workspace.Value, source, {preference()},
                                     added, error));
    QCOMPARE(added, 0);
    source["agentId"] = uid();
    QVERIFY(MemoryStore::consolidate(workspace.Value, source,
                                     {preference("导出函数只作为次要入口。")},
                                     added, error));
    QJsonArray records;
    QVERIFY(MemoryStore::read(workspace.Value, {}, records, error));
    QVERIFY(records.isEmpty());
    QVERIFY(MemoryStore::read(workspace.Value, {}, records, error, true));
    QCOMPARE(records.size(), 2);
    for (const auto &record : records)
      QCOMPARE(record.toObject()["state"], "needs_review");
    const auto id = records[0].toObject()["id"].toString();
    QVERIFY(
        MemoryStore::edit(workspace.Value, {}, id, "先检查导出函数。", error));
    QVERIFY(MemoryStore::read(workspace.Value, {}, records, error));
    QCOMPARE(records.size(), 1);
    QVERIFY(MemoryStore::forget(workspace.Value, {}, id, error));
    source["agentId"] = uid();
    QVERIFY(MemoryStore::consolidate(workspace.Value, source, {preference()},
                                     added, error));
    QCOMPARE(added, 0);
    QVERIFY(MemoryStore::read(workspace.Value, {}, records, error));
    QVERIFY(records.isEmpty());
  }
  void lateExtractionCannotDisplaceAConfirmedPreference() {
    Workspace workspace;
    const auto &project = workspace.Value;
    auto source = sourceFor(project);
    auto note = preference("Use npm for Atlas.");
    note["key"] = "atlas-package-manager";
    note["title"] = "Atlas package manager";
    source["request"] = "Use npm for Atlas.";
    note["quote"] = source["request"];
    int added = 0;
    QString error;
    QVERIFY(MemoryStore::consolidate(project, source, {note}, added, error));
    QJsonArray rows;
    QVERIFY(MemoryStore::read(project, {}, rows, error));
    QCOMPARE(rows.size(), 1);
    const auto id = rows.first().toObject()["id"].toString();
    QVERIFY(MemoryStore::edit(project, {}, id, "Use pnpm for Atlas.", error));
    QVERIFY(MemoryStore::read(project, {}, rows, error));
    const auto confirmed = QDateTime::fromString(
        rows.first().toObject()["editedAt"].toString(), Qt::ISODateWithMs);
    QVERIFY(confirmed.isValid());

    // Cancelling a request is insufficient: its pending packet may be
    // retried after reopening the project. User confirmation wins a tie.
    for (auto time : {confirmed.addMSecs(-1), confirmed}) {
      source["agentId"] = uid();
      source["createdAt"] = time.toString(Qt::ISODateWithMs);
      QVERIFY(MemoryStore::consolidate(project, source, {note}, added, error));
      QCOMPARE(added, 0);
      bool applied = false;
      QVERIFY(MemoryStore::sourceApplied(project, source, applied, error));
      QVERIFY(applied);
      QVERIFY(MemoryStore::read(project, {}, rows, error));
      QCOMPARE(rows.size(), 1);
      QCOMPARE(rows.first().toObject()["text"], "Use pnpm for Atlas.");
    }
    // A genuinely newer contradictory request still needs review.
    source["agentId"] = uid();
    source["createdAt"] = confirmed.addMSecs(1).toString(Qt::ISODateWithMs);
    QVERIFY(MemoryStore::consolidate(project, source, {note}, added, error));
    QCOMPARE(added, 1);
    QVERIFY(MemoryStore::read(project, {}, rows, error));
    QVERIFY(rows.isEmpty());
    QVERIFY(MemoryStore::read(project, {}, rows, error, true));
    QCOMPARE(rows.size(), 2);
    for (const auto &row : std::as_const(rows))
      QCOMPARE(row.toObject()["state"], "needs_review");
  }
  void forgottenObjectNotesStayOutOfSharedRecall() {
    Workspace workspace;
    QVERIFY2(workspace.Error.isEmpty(), qPrintable(workspace.Error));
    const auto &project = workspace.Value;
    const auto &object = project.Objects[0];
    const auto source = sourceFor(project, true);
    int added = 0;
    QString error;
    QVERIFY(MemoryStore::consolidate(project, source, {finding(source)}, added,
                                     error));
    QJsonArray rows;
    QVERIFY(MemoryStore::read(project, object.Id, rows, error));
    QCOMPARE(rows.size(), 1);
    auto original = rows.first().toObject();
    original["sha256"] = object.Sha256;
    original["sourceProject"] = "peer";
    auto sameKey = original;
    sameKey["id"] = uid();
    sameKey["text"] = "An older version of this finding.";
    auto sameText = original;
    sameText["id"] = uid();
    sameText["key"] = "different-topic";
    auto unrelated = sameText;
    unrelated["id"] = uid();
    unrelated["text"] = "A different finding.";
    auto otherVersion = unrelated;
    otherVersion["id"] = uid();
    otherVersion["sha256"] = QString(64, 'f');
    auto pending = unrelated;
    pending["id"] = uid();
    pending["state"] = "needs_review";
    QJsonArray shared{original, sameKey,   sameText, otherVersion,
                      pending,  unrelated, unrelated};
    QVERIFY(MemoryStore::forget(project, object.Id, original["id"].toString(),
                                error));
    QVERIFY(MemoryStore::collect(project, object.Id, shared, rows, error));
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().toObject()["id"], unrelated["id"]);
    QVERIFY(MemoryStore::read(project, object.Id, rows, error, false, &shared));
    QVERIFY(rows.isEmpty());
    QCOMPARE(shared, QJsonArray{unrelated});
  }
  void forgettingAnEditedNoteAlsoExcludesItsPortableId() {
    Workspace workspace;
    QVERIFY2(workspace.Error.isEmpty(), qPrintable(workspace.Error));
    const auto &project = workspace.Value;
    const auto &object = project.Objects[0];
    const auto path = workspace.Directory.filePath("before-edit.json");
    QString error;
    QVERIFY(MemoryStore::append(project, object.Id, "Old wording", error));
    QVERIFY(MemoryStore::exportFile(project, object.Id, path, error));
    QJsonArray rows;
    QVERIFY(MemoryStore::read(project, object.Id, rows, error));
    auto copy = rows.first().toObject();
    const auto id = copy["id"].toString();
    copy["sha256"] = object.Sha256;
    QVERIFY(MemoryStore::edit(project, object.Id, id, "Corrected", error));
    QVERIFY(MemoryStore::forget(project, object.Id, id, error));

    // An old copy need not have the same topic or text as the forgotten one.
    QJsonArray shared{copy};
    QVERIFY(MemoryStore::read(project, object.Id, rows, error, false, &shared));
    QVERIFY(rows.isEmpty());
    QVERIFY(shared.isEmpty());
    QVERIFY(MemoryStore::importFile(project, object.Id, path, error));
    QVERIFY(MemoryStore::read(project, object.Id, rows, error));
    QVERIFY(rows.isEmpty());
  }
  void forgettingIsLocalEvenWithSharedMemoryEnabled() {
    Workspace local, peer;
    QVERIFY2(local.Error.isEmpty(), qPrintable(local.Error));
    QVERIFY2(peer.Error.isEmpty(), qPrintable(peer.Error));
    const auto &id = local.Value.Objects[0].Id;
    const auto &other = peer.Value.Objects[0].Id;
    QString error;
    QVERIFY(MemoryStore::append(peer.Value, other, "Codec entry", error));
    QVERIFY(MemoryStore::append(peer.Value, other, "Keep this", error));
    HarnessController controller(local.Directory.filePath("global"));
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.openProject(peer.Value.Directory));
    QVERIFY(controller.openProject(local.Value.Directory));
    controller.selectObject(id);
    QVERIFY(controller.updateSettings(true, false, ""));
    QCOMPARE(controller.sharedMemory().size(), 2);
    QVERIFY(controller.addMemory(id, "CODEC  entry"));
    QCOMPARE(controller.memory().size(), 1);
    const auto note = controller.memory().first().toMap()["id"].toString();
    QVERIFY(controller.forgetMemory(id, note));
    QVERIFY(controller.memory().isEmpty());
    QCOMPARE(controller.sharedMemory().size(), 1);
    QCOMPARE(controller.sharedMemory().first().toMap()["text"].toString(),
             "Keep this");
    QJsonArray original;
    QVERIFY(MemoryStore::read(peer.Value, other, original, error));
    QCOMPARE(original.size(), 2);
  }
  void automaticRecordsRemainPortableAndBoundToExactBytes() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    QString error;
    const auto source = sourceFor(workspace.Value, true);
    int added;
    QVERIFY(MemoryStore::consolidate(workspace.Value, source, {finding(source)},
                                     added, error));
    const auto path = workspace.Directory.filePath("export.ndmemory.json");
    QVERIFY(ProjectStore::exportMemory(
        workspace.Value, workspace.Value.Objects[0], path, error));
    auto second = ProjectStore::create(workspace.Directory.filePath("second"),
                                       "second", error);
    QVERIFY(second);
    QVERIFY(ProjectStore::addObject(
        *second, ProjectStore::fingerprint(workspace.Value.Objects[0].Path),
        error));
    QVERIFY(
        ProjectStore::importMemory(*second, second->Objects[0], path, error));
    QVERIFY(
        ProjectStore::importMemory(*second, second->Objects[0], path, error));
    QJsonArray records;
    QVERIFY(MemoryStore::read(*second, second->Objects[0].Id, records, error));
    QCOMPARE(records.size(), 1);
    QCOMPARE(records[0].toObject()["source"].toObject()["quote"],
             source["answer"]);
    second->Objects[0].Sha256 = QString(64, 'f');
    QVERIFY(
        !ProjectStore::importMemory(*second, second->Objects[0], path, error));
    QFile exported(path);
    QVERIFY(exported.open(QIODevice::ReadOnly));
    QVERIFY(!exported.readAll().contains(workspace.Directory.path().toUtf8()));
  }
  void relevanceIndexIsBoundedAndProjectIsolationIsExplicit() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    QString error;
    const auto id = workspace.Value.Objects[0].Id;
    QVERIFY(MemoryStore::append(workspace.Value, id,
                                "GetMessageW 调用 NtUserGetMessage。", error));
    QVERIFY(MemoryStore::append(workspace.Value, id,
                                "Unrelated graphics render pipeline", error));
    QVERIFY(MemoryStore::append(workspace.Value, {},
                                "研究消息机制时保留调用证据。", error));
    QJsonArray records;
    QVERIFY(MemoryStore::collect(workspace.Value, id, {}, records, error));
    const auto index =
        MemoryStore::recall(records, "GetMessageW 的调用关系", 1800);
    QVERIFY(index.contains("GetMessageW"));
    QVERIFY(!index.contains("graphics"));
    QVERIFY(index.size() < 2200);
    auto foreign = records[0].toObject();
    foreign["id"] = uid();
    foreign["sha256"] = QString(64, '0');
    foreign["text"] = "Different binary note";
    QVERIFY(
        MemoryStore::collect(workspace.Value, id, {foreign}, records, error));
    QVERIFY(!QJsonDocument(records).toJson().contains("Different binary note"));
  }
  void matchingUsesTheEntireNoteButOnlyShowsTheRelevantWindow() {
    const auto needle = QStringLiteral("GetMessageW");
    const auto body = QStringLiteral("Not in the preview: ") +
                      QString(2000, 'a') + " " + needle +
                      QStringLiteral(" 返回值要区分。") + QString(1000, 'b');
    const auto id = uid();
    QJsonObject note{{"id", id},
                     {"text", body},
                     {"source", QJsonObject{{"quote", "full source only"}}}};
    const QJsonObject noise{{"id", uid()}, {"text", "ordinary message"}};
    const auto query = QStringLiteral("请查GetMessageW的返回值");
    const QJsonArray notes{noise, note};
    const auto index = MemoryStore::recall(notes, query, 1024);
    QVERIFY(index.contains(needle));
    QVERIFY(index.contains("返回值"));
    QVERIFY(!index.contains("Not in the preview"));
    QVERIFY(!index.contains("ordinary message"));
    QVERIFY(!index.contains("full source only"));
    const auto results = MemoryStore::search(notes, query, 1024);
    QCOMPARE(results.size(), 1);
    const auto hit = results.first().toObject();
    QCOMPARE(hit["id"], id);
    QVERIFY(hit["text"].toString().contains(needle));
    QVERIFY(hit["text"].toString().size() <= kMemoryIndexExcerptCharacters);
    QVERIFY(!hit.contains("source"));
    QCOMPARE(note["text"], body);
  }
  void preferAWindowContainingAllMatchedBodyTerms() {
    const QString gap(500, 'z');
    const QString isolated = "GetMessageW in another example";
    const QString pair = "Atlas checks GetMessageW 返回值";
    const QJsonObject note{{"id", uid()},
                           {"title", "GetMessageW"},
                           {"text", isolated + gap + " Atlas " + gap + pair}};
    const QString query = "Atlas GetMessageW返回值";
    const auto hits = MemoryStore::search({note}, query, 2048);
    QCOMPARE(hits.size(), 1);
    const auto window = hits.first().toObject()["text"].toString();
    QVERIFY(window.contains(pair));
    QVERIFY(!window.contains(isolated));
    QVERIFY(window.size() <= kMemoryIndexExcerptCharacters);
    QVERIFY(MemoryStore::recall({note}, query, 2048).contains(pair));

    // Adding terms already present in the preview should not crop a
    // different passage (or unexpectedly spend more of the byte budget).
    auto together = note;
    together["text"] =
        gap + "GetMessageW " + QString(80, 'x') + " Atlas 返回值" + gap;
    const auto one = MemoryStore::search({together}, "GetMessageW", 2048);
    QCOMPARE(MemoryStore::search({together}, query, 2048), one);

    // With no common window keep the earliest longest match. Do not join
    // distant passages into a sentence the source never contained.
    auto apart = note;
    apart["text"] = isolated + gap + "Atlas 返回值";
    const auto fallback = MemoryStore::search({apart}, query, 2048);
    QCOMPARE(fallback.size(), 1);
    QVERIFY(
        fallback.first().toObject()["text"].toString().startsWith(isolated));
  }
  void overlappingHitsCountOnceAndKeepTheirOriginalCase() {
    // Five overlapping body terms outrank one title term, even when that
    // title repeats in the body and scope. Repeated occurrences score once.
    const QJsonArray notes{
        QJsonObject{{"id", "repeat"}, {"text", QString("AB ").repeated(300)}},
        QJsonObject{{"id", "title"},
                    {"title", "BC"},
                    {"scopeName", "bc"},
                    {"text", QString(400, 'z') + "bC"}},
        QJsonObject{{"id", "body"}, {"text", QString(400, 'z') + "aBcDef"}}};
    const auto index = MemoryStore::search(notes, "ab BC cd de ef AB", 2048);
    QCOMPARE(index.size(), 3);
    QCOMPARE(index.at(0).toObject()["id"], "body");
    QVERIFY(index.at(0).toObject()["text"].toString().endsWith("aBcDef"));
    QCOMPARE(index.at(1).toObject()["id"], "title");
    QVERIFY(index.at(1).toObject()["text"].toString().endsWith("bC"));
    QCOMPARE(index.at(2).toObject()["id"], "repeat");
  }
  void recallAndSearchRespectStateAndHaveDifferentPreferencePolicies() {
    auto pref = preference();
    pref["id"] = uid();
    auto disputed = pref;
    disputed["id"] = uid();
    disputed["text"] = "disputed sample";
    disputed["state"] = "needs_review";
    auto old = disputed;
    old["id"] = uid();
    old["text"] = "obsolete sample";
    old["state"] = "superseded";
    const QJsonArray records{pref, disputed, old};
    const auto index = MemoryStore::recall(records, "sample", 1800);
    QVERIFY(index.contains(pref["text"].toString()));
    QVERIFY(!index.contains("disputed"));
    QVERIFY(!index.contains("obsolete"));
    QVERIFY(MemoryStore::search(records, "sample", 1800).isEmpty());
    QCOMPARE(MemoryStore::search(records, "导出函数", 1800).size(), 1);
    // A standing preference is a fallback, not a match that can displace
    // the actual topic, even if it comes first in the notebook.
    const QJsonObject hit{{"id", uid()}, {"text", "GetMessageW 🧩"}};
    const auto ranked = MemoryStore::recall({pref, hit}, "GetMessageW", 1800);
    QVERIFY(ranked.contains("GetMessageW"));
    QVERIFY(ranked.indexOf("GetMessageW") < ranked.indexOf("导出函数"));
    QCOMPARE(MemoryStore::search({pref, hit}, "🧩", 1800).size(), 1);
    QVERIFY(MemoryStore::search({pref, hit}, "⚙", 1800).isEmpty());
    QCOMPARE(MemoryStore::search({pref, hit}, {}, 1800).size(), 2);
  }
  void recallBudgetsIncludeJsonEscapesAndInstructions() {
    const QJsonArray records{
        QJsonObject{{"id", uid()}, {"text", QStringLiteral("消息 \"😀\"")}},
        QJsonObject{{"id", uid()}, {"text", QStringLiteral("消息 🧭")}}};
    const auto hits = MemoryStore::search(records, "消息", 2048);
    QCOMPARE(hits.size(), 2);
    const auto bytes =
        QJsonDocument(hits).toJson(QJsonDocument::Compact).size();
    QCOMPARE(MemoryStore::search(records, "消息", bytes), hits);
    QCOMPARE(MemoryStore::search(records, "消息", bytes - 1).size(), 1);
    const auto both = MemoryStore::recall(records, "消息", 2048);
    QVERIFY(!both.isEmpty());
    QCOMPARE(MemoryStore::recall(records, "消息", both.toUtf8().size()), both);
    const auto smaller =
        MemoryStore::recall(records, "消息", both.toUtf8().size() - 1);
    QVERIFY(!smaller.isEmpty());
    QVERIFY(smaller.toUtf8().size() < both.toUtf8().size());
    QVERIFY(MemoryStore::recall(records, "消息", bytes).isEmpty());
  }
  void extractionReceivesRelevantRowsNotForegroundInstructions() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    QString error;
    for (int i = 0; i < 30; ++i)
      QVERIFY(MemoryStore::append(
          workspace.Value, {}, QString::number(i) + QString(240, 'z'), error));
    QVERIFY(MemoryStore::append(workspace.Value, {}, "GetMessageW 对照笔记",
                                error));
    auto source = sourceFor(workspace.Value);
    QVERIFY(MemoryLearner::enqueue(workspace.Value, source, {}, error));
    Server server;
    MemoryLearner learner;
    QSignalSpy finished(&learner, &MemoryLearner::finished);
    QVERIFY(learner.start(workspace.Value,
                          MemoryLearner::pending(workspace.Value, error),
                          server.profile(), {}, error));
    QTRY_COMPARE(server.Requests.size(), 1);
    const auto content = server.Requests.first()["input"]
                             .toArray()
                             .first()
                             .toObject()["content"]
                             .toString();
    const auto input = QJsonDocument::fromJson(content.toUtf8()).object();
    const auto rows = input["existing_index"].toArray();
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().toObject()["text"], "GetMessageW 对照笔记");
    QVERIFY(!content.contains("read_memory"));
    server.respond(0, response(R"({"memories":[]})"));
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY2(finished[0][2].toString().isEmpty(),
             qPrintable(finished[0][2].toString()));
  }
  void tightExtractionBudgetPreservesQuotesAndWholeEvidence() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    const auto &project = workspace.Value;
    auto source = sourceFor(project, true);
    source["request"] = "Check GetMessageW first.";
    // An odd leading unit puts a surrogate pair across the packet limit.
    source["answer"] =
        "X" + QStringLiteral("🧩").repeated(kMemorySourceCharacters / 2);
    QJsonArray evidence;
    for (int i = 0; i < 32; ++i)
      evidence.append(sourceFor(project, true)["evidence"].toArray().first());
    source["evidence"] = evidence;
    QString error;
    QVERIFY(MemoryStore::append(project, project.Objects[0].Id,
                                "GetMessageW note", error));
    QVERIFY(MemoryLearner::enqueue(project, source, {}, error));
    const auto pending = MemoryLearner::pending(project, error);
    const auto answer = pending["answer"].toString();
    QCOMPARE(answer.size(), kMemorySourceCharacters - 1);
    QVERIFY(answer.isValidUtf16());
    QVERIFY(pending["input_truncated"].toBool());
    Server server;
    auto profile = server.profile();
    profile.ContextTokens = 4096;
    profile.OutputTokens = 512;
    MemoryLearner learner;
    QSignalSpy finished(&learner, &MemoryLearner::finished);
    QVERIFY2(learner.start(project, pending, profile, {}, error),
             qPrintable(error));
    QTRY_COMPARE(server.Requests.size(), 1);
    const auto content = server.Requests.first()["input"]
                             .toArray()
                             .first()
                             .toObject()["content"]
                             .toString();
    const auto input = QJsonDocument::fromJson(content.toUtf8()).object();
    QVERIFY(input["input_truncated"].toBool());
    QVERIFY(input["existing_index"].isArray());
    QVERIFY(input["existing_index"].toArray().isEmpty());
    QCOMPARE(input["request"], source["request"]);
    const auto kept = input["answer"].toString();
    QVERIFY(!kept.isEmpty() && kept.size() < answer.size());
    QVERIFY(kept.isValidUtf16() && answer.startsWith(kept));
    const auto retained = input["evidence"].toArray();
    QVERIFY(!retained.isEmpty() && retained.size() < evidence.size());
    for (qsizetype i = 0; i < retained.size(); ++i)
      QCOMPARE(retained[i], evidence.at(i));
    server.respond(0, response(R"({"memories":[]})"));
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY2(finished[0][2].toString().isEmpty(),
             qPrintable(finished[0][2].toString()));
  }
  void sourcesRedactSecretsAndResumeAfterCancellation() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    Server server;
    auto source = sourceFor(workspace.Value);
    source["request"] = source["request"].toString() +
                        " custom-provider-secret sk-testabcdefghijklmnop";
    QString error;
    QVERIFY(MemoryLearner::enqueue(workspace.Value, source,
                                   "custom-provider-secret", error));
    auto pending = MemoryLearner::pending(workspace.Value, error);
    QVERIFY(!pending.isEmpty());
    QVERIFY(
        !QJsonDocument(pending).toJson().contains("custom-provider-secret"));
    QVERIFY(!QJsonDocument(pending).toJson().contains("sk-test"));
    MemoryLearner learner;
    QSignalSpy finished(&learner, &MemoryLearner::finished);
    QVERIFY(
        learner.start(workspace.Value, pending, server.profile(), {}, error));
    QTRY_COMPARE(server.Requests.size(), 1);
    learner.cancel();
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY(!MemoryLearner::pending(workspace.Value, error).isEmpty());
    QVERIFY(
        learner.start(workspace.Value, pending, server.profile(), {}, error));
    QTRY_COMPARE(server.Requests.size(), 2);
    server.respond(1, response("{\"memories\":[]}"));
    QTRY_COMPARE(finished.size(), 2);
    QVERIFY2(finished.last()[2].toString().isEmpty(),
             qPrintable(finished.last()[2].toString()));
    QVERIFY(MemoryLearner::pending(workspace.Value, error).isEmpty());
  }
  void projectFindingsKeepTheirObjectAndVersionBindings() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    QString error;
    auto source = sourceFor(workspace.Value, true);
    source["objectId"] = "";
    source["sha256"] = "";
    source["requestOrigin"] = "user";
    int added;
    QVERIFY(MemoryStore::consolidate(workspace.Value, source, {finding(source)},
                                     added, error));
    QFile other(workspace.Directory.filePath("other.dll"));
    QVERIFY(other.open(QIODevice::WriteOnly));
    other.write("a different object");
    other.close();
    QVERIFY(ProjectStore::addObject(
        workspace.Value, ProjectStore::fingerprint(other.fileName()), error));
    QJsonArray records;
    QVERIFY(MemoryStore::collect(workspace.Value, workspace.Value.Objects[0].Id,
                                 {}, records, error));
    QCOMPARE(records.size(), 1);
    QVERIFY(MemoryStore::collect(workspace.Value, workspace.Value.Objects[1].Id,
                                 {}, records, error));
    QVERIFY(records.isEmpty());
    auto &first = workspace.Value.Objects[0];
    first.Sha256 = QString(64, 'a');
    QJsonObject memory;
    const auto path =
        QDir(ProjectStore::objectDirectory(workspace.Value, first))
            .filePath("memory.json");
    QVERIFY(ProjectStore::readJson(path, memory, error));
    memory["sha256"] = first.Sha256;
    QVERIFY(ProjectStore::writeJson(path, memory, error));
    QVERIFY(MemoryStore::collect(workspace.Value, {}, {}, records, error));
    QVERIFY(records.isEmpty());
  }
  void delegatedTasksCannotCreateUserPreferences() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    const auto source = sourceFor(workspace.Value, true);
    QString error;
    int added;
    QVERIFY(!MemoryStore::consolidate(workspace.Value, source, {preference()},
                                      added, error));
    QJsonArray records;
    QVERIFY(MemoryStore::read(workspace.Value, workspace.Value.Objects[0].Id,
                              records, error));
    QVERIFY(records.isEmpty());
  }
  void rejectedExtractionNeedsExplicitRetryAndCompletedSourceIsIdempotent() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    Server server;
    MemoryLearner learner;
    auto source = sourceFor(workspace.Value);
    QString error;
    QVERIFY(MemoryLearner::enqueue(workspace.Value, source, {}, error));
    source = MemoryLearner::pending(workspace.Value, error);
    QSignalSpy finished(&learner, &MemoryLearner::finished);
    QVERIFY(
        learner.start(workspace.Value, source, server.profile(), {}, error));
    QTRY_COMPARE(server.Requests.size(), 1);
    server.respond(0, response("{\"memories\":false}"));
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY(!finished.last()[2].toString().isEmpty());
    QVERIFY(MemoryLearner::pending(workspace.Value, error).isEmpty());
    QVERIFY(MemoryLearner::retryFailed(workspace.Value, error));
    source = MemoryLearner::pending(workspace.Value, error);
    QVERIFY(!source.isEmpty());
    QVERIFY(
        learner.start(workspace.Value, source, server.profile(), {}, error));
    QTRY_COMPARE(server.Requests.size(), 2);
    server.respond(1, response("{\"memories\":[]}"));
    QTRY_COMPARE(finished.size(), 2);
    QVERIFY(finished.last()[2].toString().isEmpty());
    // The record commit can precede the separate source-status write.
    // Reopening that pending packet must not issue another model request.
    source["status"] = "pending";
    const auto path = QDir(MemoryStore::sourceDirectory(workspace.Value))
                          .filePath(source["agentId"].toString() + ".json");
    QVERIFY(ProjectStore::writeJson(path, source, error));
    QVERIFY(MemoryLearner::pending(workspace.Value, error).isEmpty());
    QCOMPARE(server.Requests.size(), 2);
  }
  void extractionUsesEveryProvider_data() {
    QTest::addColumn<int>("protocol");
    QTest::newRow("responses") << int(ModelProtocol::Responses);
    QTest::newRow("messages") << int(ModelProtocol::Messages);
    QTest::newRow("chat-completions") << int(ModelProtocol::ChatCompletions);
  }
  void extractionUsesEveryProvider() {
    QFETCH(int, protocol);
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    Server server;
    MemoryLearner learner;
    QString error;
    auto source = sourceFor(workspace.Value);
    QVERIFY(MemoryLearner::enqueue(workspace.Value, source, {}, error));
    source = MemoryLearner::pending(workspace.Value, error);
    QSignalSpy finished(&learner, &MemoryLearner::finished);
    QVERIFY(learner.start(workspace.Value, source,
                          server.profile(ModelProtocol(protocol)), {}, error));
    QTRY_COMPARE(server.Requests.size(), 1);
    const QJsonObject arguments{{"memories", QJsonArray{preference()}}};
    const auto encoded = QString::fromUtf8(
        QJsonDocument(arguments).toJson(QJsonDocument::Compact));
    QJsonObject body;
    if (ModelProtocol(protocol) == ModelProtocol::Responses)
      body = {{"status", "completed"},
              {"output", QJsonArray{QJsonObject{{"type", "function_call"},
                                                {"call_id", "extract"},
                                                {"name", "record_memories"},
                                                {"arguments", encoded}}}}};
    else if (ModelProtocol(protocol) == ModelProtocol::Messages)
      body = {{"id", "extract"},
              {"role", "assistant"},
              {"type", "message"},
              {"content", QJsonArray{QJsonObject{{"type", "tool_use"},
                                                 {"id", "extract"},
                                                 {"name", "record_memories"},
                                                 {"input", arguments}}}},
              {"stop_reason", "tool_use"}};
    else
      body = {
          {"choices",
           QJsonArray{QJsonObject{
               {"finish_reason", "tool_calls"},
               {"message",
                QJsonObject{{"role", "assistant"},
                            {"tool_calls",
                             QJsonArray{QJsonObject{
                                 {"id", "extract"},
                                 {"type", "function"},
                                 {"function",
                                  QJsonObject{{"name", "record_memories"},
                                              {"arguments", encoded}}}}}}}}}}}};
    server.respond(0, body);
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY2(finished[0][2].toString().isEmpty(),
             qPrintable(finished[0][2].toString()));
    QJsonArray records;
    QVERIFY(MemoryStore::read(workspace.Value, {}, records, error));
    QCOMPARE(records.size(), 1);
    QCOMPARE(records[0].toObject()["source"].toObject()["agentId"],
             source["agentId"]);
  }
  void readFeedbackStaysLocalAndDoesNotOutliveItsRevision() {
    Workspace workspace;
    QVERIFY(workspace.Error.isEmpty());
    auto &project = workspace.Value;
    const auto &object = project.Objects.first();
    const auto path = QDir(ProjectStore::objectDirectory(project, object))
                          .filePath("memory.json");
    QString error;
    QVERIFY(MemoryStore::append(project, object.Id, "Codec first", error));
    QVERIFY(MemoryStore::append(project, object.Id, "Codec second", error));
    const QJsonObject foreign{{"id", uid()},
                              {"sha256", object.Sha256},
                              {"sourceProject", "other"},
                              {"text", "Codec shared"}};
    QJsonArray rows;
    QVERIFY(MemoryStore::collect(project, object.Id, {foreign}, rows, error));
    QCOMPARE(rows.size(), 3);
    const auto first = rows[0].toObject();
    const auto second = rows[1].toObject();
    const auto id = second["id"].toString();
    QJsonObject reads;
    MemoryStore::noteRead(reads, rows[2].toObject());
    MemoryStore::noteRead(reads, second);
    QVERIFY(MemoryStore::commitReads(project, reads, error));
    QVERIFY(MemoryStore::commitReads(project, reads, error));
    reads = {};
    MemoryStore::noteRead(reads, first);
    QVERIFY(MemoryStore::commitReads(project, reads, error));
    QJsonObject doc;
    QVERIFY(ProjectStore::readJson(path, doc, error));
    const auto counts = doc["readUsage"].toObject();
    QCOMPARE(counts.size(), 2);
    QCOMPARE(counts[id].toObject()["count"].toInteger(), 2);
    QVERIFY(MemoryStore::collect(project, object.Id, {}, rows, error));
    QCOMPARE(MemoryStore::search(rows, "Codec", 2048).first().toObject()["id"],
             id);

    const auto portable = workspace.Directory.filePath("export.ndmemory.json");
    QVERIFY(MemoryStore::exportFile(project, object.Id, portable, error));
    QJsonObject exported;
    QVERIFY(ProjectStore::readJson(portable, exported, error));
    QVERIFY(!exported.contains("readUsage"));
    QCOMPARE(exported["records"], doc["records"]);
    QVERIFY(MemoryStore::importFile(project, object.Id, portable, error));
    QVERIFY(ProjectStore::readJson(path, doc, error));
    QCOMPARE(doc["readUsage"].toObject(), counts);

    // With equal counts the more recent open wins, not insertion order.
    doc["readUsage"] = QJsonObject{
        {first["id"].toString(),
         QJsonObject{{"count", 2}, {"lastReadAt", "2025-01-01T12:00:00.000Z"}}},
        {id, QJsonObject{{"count", 2},
                         {"lastReadAt", "2025-01-01T12:00:01.000Z"}}}};
    QVERIFY(ProjectStore::writeJson(path, doc, error));
    QVERIFY(MemoryStore::collect(project, object.Id, {}, rows, error));
    QCOMPARE(MemoryStore::search(rows, "Codec", 2048).first().toObject()["id"],
             id);

    reads = {};
    MemoryStore::noteRead(reads, second);
    MemoryStore::noteRead(reads, first);
    QVERIFY(
        MemoryStore::edit(project, object.Id, id, "Codec corrected", error));
    QVERIFY(
        MemoryStore::forget(project, object.Id, first["id"].toString(), error));
    QVERIFY(MemoryStore::commitReads(project, reads, error));
    QVERIFY(ProjectStore::readJson(path, doc, error));
    QVERIFY(doc["readUsage"].toObject().isEmpty());
    QCOMPARE(doc["records"].toArray().size(), 1);

    doc["readUsage"] = QJsonObject{{id, QJsonObject{{"count", -1}}}};
    QVERIFY(ProjectStore::writeJson(path, doc, error));
    QVERIFY(!MemoryStore::collect(project, object.Id, {}, rows, error));
    QVERIFY(!error.isEmpty());
  }
  void onlyAnExplicitReadInACompletedRunImprovesRecall() {
    QTemporaryDir directory;
    Server server;
    HarnessController controller(directory.filePath("global"));
    QString error;
    QVERIFY(controller.initialize(error));
    QVERIFY(
        controller.createProject("research", directory.filePath("project")));
    QVERIFY(controller.updateModelSettings(
        server.profile().toJson().toVariantMap(), {}, false, {}));
    QVERIFY(controller.updateMemorySettings(true, true));
    QVERIFY(controller.addMemory({}, "Dispatch first"));
    QVERIFY(controller.addMemory({}, "Dispatch second"));
    const auto project =
        ProjectStore::open(directory.filePath("project"), error);
    QVERIFY(project);
    QJsonArray original;
    QVERIFY(MemoryStore::read(*project, {}, original, error));
    const auto first = original.first().toObject().value("id");
    const auto second = original.last().toObject().value("id");
    const auto path = QDir(ProjectStore::stateDirectory(*project))
                          .filePath("router/memory.json");
    QJsonObject before;
    QVERIFY(ProjectStore::readJson(path, before, error));
    QSignalSpy finished(&controller, &HarnessController::runFinished);
    controller.setDraft("Dispatch");
    QVERIFY(controller.sendRequest({}));
    QTRY_COMPARE(server.Requests.size(), 1);
    server.respond(
        0, callMemory("search_memory", "search", {{"query", "Dispatch"}}));
    QTRY_COMPARE(server.Requests.size(), 2);
    const auto search =
        QJsonDocument(server.Requests[1]["input"].toArray()).toJson();
    QVERIFY(search.contains("Dispatch second"));
    QVERIFY(!search.contains("originProjectId"));
    server.respond(1, callMemory("read_memory", "open", {{"id", second}}));
    QTRY_COMPARE(server.Requests.size(), 3);
    QVERIFY(QJsonDocument(server.Requests[2]["input"].toArray())
                .toJson()
                .contains("originProjectId"));
    server.respond(2, callMemory("read_memory", "repeat", {{"id", second}}));
    QTRY_COMPARE(server.Requests.size(), 4);
    QJsonObject during;
    QVERIFY(ProjectStore::readJson(path, during, error));
    QCOMPARE(during, before);
    server.respond(3, response("Reviewed."));
    QTRY_COMPARE(finished.size(), 1);
    QJsonObject after;
    QVERIFY(ProjectStore::readJson(path, after, error));
    const auto usage = after["readUsage"].toObject();
    QCOMPARE(usage.size(), 1);
    QCOMPARE(usage[second.toString()].toObject()["count"].toInteger(), 1);
    QCOMPARE(after["records"].toArray(), original);
    const auto pending = MemoryLearner::pending(*project, error);
    QVERIFY(!pending.isEmpty());
    QVERIFY(!pending.contains("memoryReads"));
    QVERIFY(pending["evidence"].toArray().isEmpty());
    const auto reopened = ProjectStore::open(project->Directory, error);
    QVERIFY(reopened);
    QJsonArray rows;
    QVERIFY(MemoryStore::collect(*reopened, {}, {}, rows, error));
    QCOMPARE(
        MemoryStore::search(rows, "Dispatch", 2048).first().toObject()["id"],
        second);
    QCOMPARE(MemoryStore::search(rows, "Dispatch first", 2048)
                 .first()
                 .toObject()["id"],
             first);
    QVERIFY(MemoryStore::search(rows, "unrelated", 2048).isEmpty());
    QVERIFY(!QJsonDocument(rows).toJson().contains("readUsage"));
    QVERIFY(controller.updateMemorySettings(true, false));
    QVERIFY(controller.createSession(project->Id));
    controller.setDraft("Dispatch");
    QVERIFY(controller.sendRequest({}));
    QTRY_COMPARE(server.Requests.size(), 5);
    const auto prompt = server.Requests[4]["instructions"].toString();
    QVERIFY(prompt.contains("Dispatch second"));
    QVERIFY(prompt.indexOf("Dispatch second") <
            prompt.indexOf("Dispatch first"));
    QVERIFY(!prompt.contains("readUsage"));
    server.respond(4, callMemory("read_memory", "off", {{"id", first}}));
    QTRY_COMPARE(server.Requests.size(), 6);
    server.respond(5, response("Reviewed again."));
    QTRY_COMPARE(finished.size(), 2);
    QJsonObject disabled;
    QVERIFY(ProjectStore::readJson(path, disabled, error));
    QCOMPARE(disabled, after);
    QVERIFY(controller.forgetMemory({}, second.toString()));
    QVERIFY(ProjectStore::readJson(path, after, error));
    QVERIFY(after["readUsage"].toObject().isEmpty());
  }
  void cancelledOpenDoesNotCarryOverToANewSession() {
    QTemporaryDir directory;
    Server server;
    HarnessController controller(directory.filePath("global"));
    QString error;
    QVERIFY(controller.initialize(error));
    QVERIFY(
        controller.createProject("research", directory.filePath("project")));
    QVERIFY(controller.updateModelSettings(
        server.profile().toJson().toVariantMap(), {}, false, {}));
    QVERIFY(controller.updateMemorySettings(true, true));
    QVERIFY(controller.addMemory({}, "Dispatch first"));
    const auto project =
        ProjectStore::open(directory.filePath("project"), error);
    QVERIFY(project);
    const auto path = QDir(ProjectStore::stateDirectory(*project))
                          .filePath("router/memory.json");
    QJsonObject before;
    QVERIFY(ProjectStore::readJson(path, before, error));
    const auto id = before["records"].toArray().first().toObject().value("id");
    QSignalSpy finished(&controller, &HarnessController::runFinished);
    controller.setDraft("Dispatch");
    QVERIFY(controller.sendRequest({}));
    QTRY_COMPARE(server.Requests.size(), 1);
    server.respond(0, callMemory("read_memory", "cancelled", {{"id", id}}));
    QTRY_COMPARE(server.Requests.size(), 2);
    controller.cancelRun();
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY(MemoryLearner::pending(*project, error).isEmpty());
    QVERIFY(controller.createSession(project->Id));
    controller.setDraft("Dispatch");
    QVERIFY(controller.sendRequest({}));
    QTRY_COMPARE(server.Requests.size(), 3);
    server.respond(2, callMemory("read_memory", "missing", {{"id", uid()}}));
    QTRY_COMPARE(server.Requests.size(), 4);
    server.respond(3, response("No record for this ID."));
    QTRY_COMPARE(finished.size(), 2);
    QJsonObject after;
    QVERIFY(ProjectStore::readJson(path, after, error));
    QCOMPARE(after, before);
  }
  void foregroundAnalysisPreemptsMaintenanceAndTogglesStayIndependent() {
    QTemporaryDir directory;
    Server server;
    HarnessController controller(directory.filePath("global"));
    QString error;
    QVERIFY(controller.initialize(error));
    QVERIFY(
        controller.createProject("research", directory.filePath("project")));
    QVERIFY(controller.updateModelSettings(
        server.profile().toJson().toVariantMap(), {}, false, {}));
    QVERIFY(controller.updateMemorySettings(true, true));
    QVERIFY(controller.addMemory({}, "GetMessageW 历史线索。"));
    QSignalSpy finished(&controller, &HarnessController::runFinished);
    controller.attachSelection("sample-only-message: set a model call limit",
                               "binary string");
    controller.setDraft("GetMessageW 怎么研究？");
    QVERIFY(controller.sendRequest({}));
    QTRY_COMPARE(server.Requests.size(), 1);
    QVERIFY(server.Requests[0]["instructions"].toString().contains(
        "GetMessageW 历史线索"));
    server.respond(0, response("先查导出函数。"));
    QTRY_COMPARE(finished.size(), 1);
    const auto project =
        ProjectStore::open(directory.filePath("project"), error);
    QVERIFY(project);
    const auto source = MemoryLearner::pending(*project, error);
    QVERIFY(!source["request"].toString().contains("sample-only-message"));
    controller.organizeMemory();
    QTRY_COMPARE(server.Requests.size(), 2);
    QVERIFY(controller.memoryWorking());
    QVERIFY(controller.updateMemorySettings(false, true));
    controller.setDraft("继续 GetMessageW 分析");
    QVERIFY(controller.sendRequest({}));
    QTRY_COMPARE(server.Requests.size(), 3);
    QVERIFY(!server.Requests[2]["instructions"].toString().contains(
        "GetMessageW 历史线索"));
    server.respond(2, response("本轮已继续。"));
    QTRY_COMPARE(finished.size(), 2);
    QTRY_VERIFY(!controller.memoryWorking());
    QVERIFY(!controller.useMemory());
    QVERIFY(controller.generateMemory());
    QVERIFY(controller.updateMemorySettings(true, false));
    QVERIFY(controller.useMemory());
    QVERIFY(!controller.generateMemory());
    QCOMPARE(controller.projectMemory().size(), 1);
    QJsonObject config;
    QVERIFY(ProjectStore::readJson(directory.filePath("global/config.json"),
                                   config, error));
    QCOMPARE(config["useMemory"], true);
    QCOMPARE(config["generateMemory"], false);
  }
};
QTEST_GUILESS_MAIN(MemoryTests)
#include "MemoryTests.moc"
