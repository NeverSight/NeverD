//===- ChangeReviewTests.cpp - Real ND apply/save/undo contracts ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "runtime/ChangeReview.h"
#include "runtime/WorkbenchLink.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

using namespace neverd::harness;
namespace {
QJsonObject awaitReply(std::function<void(WorkerSession::Done)> start) {
  QEventLoop loop;
  QTimer deadline;
  deadline.setSingleShot(true);
  QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
  QJsonObject result;
  bool finished = false;
  start([&](QJsonObject reply) {
    result = reply;
    finished = true;
    loop.quit();
  });
  deadline.start(25000);
  if (!finished)
    loop.exec();
  return finished ? result : QJsonObject{{"error", "Test deadline exceeded."}};
}
} // namespace
class ChangeReviewTests final : public QObject {
  Q_OBJECT
  QString Worker;
  std::unique_ptr<QTemporaryDir> Directory;
  Project Owner;
  QJsonObject propose(const QString &kind, const QString &after) {
    return awaitReply([&](auto done) {
      ChangeReview::propose(
          Owner,
          {{"object_id", Owner.Objects[0].Id},
           {"kind", kind},
           {"address", "ValidatePacket"},
           {"after", after},
           {"rationale", "Checked fixture declaration"},
           {"type_names",
            kind == "types" ? QJsonArray{"HarnessPacketHeader"} : QJsonArray{}},
           {"evidence_ids", QJsonArray{}}},
          Worker, 15, this, done);
    });
  }
  QJsonObject apply(const QJsonObject &proposal, bool undo = false) {
    return awaitReply([&](auto done) {
      ChangeReview::apply(Owner, proposal["id"].toString(), undo, Worker, 15,
                          this, done);
    });
  }
private slots:
  void init() {
    Worker = qEnvironmentVariable("NEVERD_HARNESS_ND_WORKER");
    const auto fixture = qEnvironmentVariable("NEVERD_HARNESS_FIXTURE");
    if (Worker.isEmpty() || fixture.isEmpty())
      QSKIP(
          "Set NEVERD_HARNESS_ND_WORKER and NEVERD_HARNESS_FIXTURE to run real "
          "ND command tests.");
    Directory = std::make_unique<QTemporaryDir>();
    QString error;
    auto project =
        ProjectStore::create(Directory->filePath("project"), "Review", error);
    QVERIFY2(project.has_value(), qPrintable(error));
    Owner = *project;
    const auto path = Directory->filePath("sample.dll");
    QVERIFY(QFile::copy(fixture, path));
    QVERIFY2(
        ProjectStore::addObject(Owner, ProjectStore::fingerprint(path), error),
        qPrintable(error));
  }
  void applyAndUndo_data() {
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("after");
    QTest::newRow("comment")
        << QString("comment")
        << QString("Returns -5 when the payload checksum differs.");
    QTest::newRow("rename")
        << QString("rename") << QString("ValidatePacketReviewed");
    QTest::newRow("function_type")
        << QString("function_type")
        << QString("int ValidatePacket(const unsigned char *data, unsigned int "
                   "length);");
    QTest::newRow("types")
        << QString("types")
        << QString(
               "struct HarnessPacketHeader { unsigned short magic; unsigned "
               "char kind; unsigned char flags; unsigned short size; "
               "unsigned short checksum; };");
  }
  void applyAndUndo() {
    QFETCH(QString, kind);
    QFETCH(QString, after);
    const auto proposed = propose(kind, after);
    QVERIFY2(!proposed.contains("error"),
             QJsonDocument(proposed).toJson().constData());
    QCOMPARE(proposed["status"].toString(), "pending");
    const auto proposal = proposed["proposal"].toObject();
    const auto applied = apply(proposal);
    QVERIFY2(!applied.contains("error"),
             QJsonDocument(applied).toJson().constData());
    QCOMPARE(applied["status"].toString(), "applied");
    QVERIFY(applied["proposal"].toObject()["receipt"].isObject());
    const auto undone = apply(proposal, true);
    QVERIFY2(!undone.contains("error"),
             QJsonDocument(undone).toJson().constData());
    QCOMPARE(undone["status"].toString(), "undone");
    const auto restored = propose(kind, after);
    QVERIFY2(!restored.contains("error"),
             QJsonDocument(restored).toJson().constData());
    QCOMPARE(restored["proposal"].toObject()["before"], proposal["before"]);
    QCOMPARE(apply(proposal, true)["error"].isString(), true);
  }
  void unavailableWriterNeverReceivesTheRequest() {
    const auto reply = awaitReply([&](auto done) {
      workbench::send(
          this,
          {{"server", QUuid::createUuid().toString(QUuid::WithoutBraces)}},
          {{"kind", "rename"}}, 5, done);
    });
    QCOMPARE(reply["status"].toString(), "rejected");
    QVERIFY(!reply["message"].toString().isEmpty());
  }
  void markedRenameRejectsReuseAndInterveningHistory() {
    WorkerSession writer;
    const auto opened = awaitReply([&](auto done) {
      writer.start(Worker, Owner.Objects.first(), false, 15, done);
    });
    QCOMPARE(opened["status"].toString(), "ok");
    const auto request = [&](const QString &operation,
                             const QJsonObject &args) {
      return awaitReply([&](auto done) {
        writer.request(operation, args,
                       operation == "rename" || operation == "undo", done);
      });
    };
    const auto history = [&] {
      return request("history", {{"limit", 1}, {"review", true}})["payload"]
          .toObject();
    };
    const auto entry =
        request("resolve", {{"query", "ValidatePacket"}})["payload"].toObject();
    QCOMPARE(entry["function_address"], entry["address"]);
    QCOMPARE(entry["name"].toString(), "ValidatePacket");
    const auto base = history();
    QCOMPARE(base["state_revision"].toString().size(), 64);
    QJsonObject change{
        {"address", entry["address"]},
        {"name", "LengthReviewed"},
        {"review_id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"review_hash", QString(64, 'a')},
        {"state_revision", base["state_revision"]}};
    QCOMPARE(request("rename", change)["status"].toString(), "ok");
    const auto committed = history();
    QCOMPARE(committed["last_review"].toObject()["id"], change["review_id"]);
    QVERIFY(committed["state_revision"] != base["state_revision"]);
    // The name and in-memory command still match, but only the durable
    // history may prove the outcome of a lost acknowledgement.
    const auto log = Owner.Objects.first().Path + ".neverd/local/history.json";
    const auto held = log + ".previous";
    QVERIFY(QFile::rename(log, held));
    const auto missing = request("history", {{"limit", 1}, {"review", true}});
    QCOMPARE(missing["status"].toString(), "error");
    QCOMPARE(missing["error"].toObject()["code"].toString(), "stale_project");
    QVERIFY(QFile::rename(held, log));
    QCOMPARE(history(), committed);
    change["name"] = "ChangedWithoutReview";
    change["state_revision"] = committed["state_revision"];
    // Even a fresh transport revision must not allow an old id with new
    // parameters.
    QCOMPARE(request("rename", change)["status"].toString(), "error");
    QCOMPARE(history(), committed);
    QCOMPARE(request("rename", {{"address", entry["address"]},
                                {"name", "LaterManualName"}})["status"]
                 .toString(),
             "ok");
    const auto later = history();
    QVERIFY(later["state_revision"] != committed["state_revision"]);
    QCOMPARE(request("undo", change)["status"].toString(), "error");
    QCOMPARE(history(), later);
    change["review_id"] = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QCOMPARE(request("rename", change)["status"].toString(), "error");
    QCOMPARE(history(), later);
    QCOMPARE(ProjectStore::fingerprint(Owner.Objects.first().Path).Sha256,
             Owner.Objects.first().Sha256);
    awaitReply([&](auto done) { writer.stop([done] { done({}); }); });
  }
  void changedBeforeValueAndInterveningHistoryAreRejected() {
    const auto first = propose("comment", "first")["proposal"].toObject();
    const auto stale = propose("comment", "stale")["proposal"].toObject();
    QVERIFY(!first.isEmpty());
    QVERIFY(!stale.isEmpty());
    auto result = apply(first);
    QCOMPARE(result["status"].toString(), "applied");
    result = apply(stale);
    QCOMPARE(result["status"].toString(), "conflict");
    const auto later = propose("rename", "LaterRename")["proposal"].toObject();
    result = apply(later);
    QCOMPARE(result["status"].toString(), "applied");
    result = apply(first, true);
    QCOMPARE(result["status"].toString(), "applied");
    QVERIFY(result["error"].toString().contains("history changed"));
    result = apply(later, true);
    QCOMPARE(result["status"].toString(), "undone");
  }
  // A name or comment equal to the current one is reported to the caller. It
  // never becomes a review item with nothing to review.
  void unchangedValueIsNotAReviewItem() {
    const QDir changes(
        QDir(ProjectStore::stateDirectory(Owner)).filePath("changes"));
    auto result = propose("comment", "");
    QVERIFY2(result["error"].toString().contains("equals the current one"),
             QJsonDocument(result).toJson().constData());
    QVERIFY(!result.contains("proposal"));
    result = propose("rename", "ValidatePacket");
    QVERIFY2(result["error"].toString().contains("equals the current one"),
             QJsonDocument(result).toJson().constData());
    QVERIFY(changes.entryList(QDir::Files).isEmpty());
    // Clearing a comment that exists is a change.
    const auto noted = propose("comment", "note")["proposal"].toObject();
    QCOMPARE(apply(noted)["status"].toString(), "applied");
    QCOMPARE(propose("comment", "")["status"].toString(), "pending");
  }
  void changedBinaryIsRejectedBeforeCommand() {
    const auto proposed = propose("comment", "reviewed");
    QVERIFY(!proposed.contains("error"));
    QFile file(Owner.Objects[0].Path);
    QVERIFY(file.open(QIODevice::Append));
    file.write("changed");
    file.close();
    const auto result = apply(proposed["proposal"].toObject());
    QCOMPARE(result["status"].toString(), "failed");
    QVERIFY(result["error"].toString().contains("SHA-256"));
  }
};
QTEST_GUILESS_MAIN(ChangeReviewTests)
#include "ChangeReviewTests.moc"
