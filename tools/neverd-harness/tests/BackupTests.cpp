//===- BackupTests.cpp - Private backup migration and access --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ToolCommands.h"
#include "platform/Keyring.h"

#include <QDirListing>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace neverd::harness;

// On Windows the DPAPI blobs already stay inside the temporary directory.
#ifndef Q_OS_WIN
namespace neverd::harness::keyring {
static QMap<QString, QByteArray> Keys;
bool store(const QString &id, const QByteArray &secret, QString &) {
  if (!id.startsWith("backup:") || Keys.contains(id))
    return false;
  Keys.insert(id, secret);
  return true;
}
bool read(const QString &id, QByteArray &secret, QString &) {
  secret = Keys.value(id);
  return !secret.isEmpty();
}
bool remove(const QString &id) { return Keys.remove(id); }
} // namespace neverd::harness::keyring
#endif

namespace {
QByteArray readFile(const QString &path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool writeFile(const QString &path, const QByteArray &bytes) {
  QFile file(path);
  return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QMap<QString, QByteArray> records(const QString &directory) {
  QMap<QString, QByteArray> result;
  for (const auto &file :
       QDirListing(directory, {"*.json"}, QDirListing::IteratorFlag::Recursive))
    result.insert(file.filePath(), readFile(file.filePath()));
  return result;
}
} // namespace

class BackupTests : public QObject {
  Q_OBJECT
private slots:
  void protectExistingAndFutureBackups() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto root = QDir(directory.path()).canonicalPath();
    QVERIFY(!root.isEmpty());
    for (const auto name :
         {"HOME", "USERPROFILE", "APPDATA", "XDG_CONFIG_HOME", "CODEX_HOME",
          "CLAUDE_CONFIG_DIR", "PI_CODING_AGENT_DIR", "COPILOT_HOME"})
      QVERIFY(qputenv(name, QFile::encodeName(root)));
    qunsetenv("OPENCODE_CONFIG");
    const auto home = root + "/Harness";
    const auto path = root + "/config.toml";
    const auto store = home + "/client-backups";
    const auto marker = store + "/protection";
    const auto command = QCoreApplication::applicationFilePath();
    const QStringList arguments{"gateway", "--stdio", "--data-dir", home};
    const auto batch = [&](const QStringList &args) {
      return gatewayBackups(args, command, arguments);
    };
    const auto client = [&](const QString &action) {
      return manageGatewayClient(action, "codex", command, arguments, nullptr,
                                 path);
    };
    const auto protect = [&] {
      return batch({"encrypt-backups"}).value("registration").toString();
    };
    const QByteArray original("# private-setting\r\n");
    QVERIFY(writeFile(path, original));
    QCOMPARE(client("connect").value("registration"), "added");
    QCOMPARE(client("disconnect").value("registration"), "removed");
    QCOMPARE(client("connect").value("registration"), "added");
    const auto profile = readFile(path);
    const auto history = client("history");
    const auto old = records(store);
    QCOMPARE(old.size(), 3);
    const auto head =
        store + "/" + QDir(store).entryList({"codex-*.json"}).value(0);
    QVERIFY(old.contains(head));
    const auto date = QFileInfo(head).lastModified();
    const auto archive =
        (old.firstKey() == head ? old.lastKey() : old.firstKey());
    QVERIFY(writeFile(archive, "broken"));
    QCOMPARE(protect(), "encryption-blocked");
    QVERIFY(!QFile::exists(marker));
    QVERIFY(writeFile(archive, old.value(archive)));
    QCOMPARE(protect(), "encrypted");
    QCOMPARE(readFile(path), profile);
    QCOMPARE(QFileInfo(head).lastModified(), date);
    QCOMPARE(client("history"), history);
    const auto encrypted = records(store);
    QCOMPARE(encrypted.keys(), old.keys());
    for (const auto &record : encrypted) {
      QVERIFY(record.startsWith("NDB2:"));
      QVERIFY(!record.contains("content"));
      QVERIFY(!record.contains(original.toBase64()));
    }
    // Interrupted migration: reuse the enrolled key and seal only the
    // remaining plaintext. No plaintext fallback on an ordinary read.
    QVERIFY(writeFile(archive, old.value(archive)));
    QCOMPARE(protect(), "encrypted");
    QVERIFY(readFile(archive).startsWith("NDB2:"));
    QVERIFY(readFile(archive) != encrypted.value(archive));
    QCOMPARE(readFile(head), encrypted.value(head));
    const auto policy = readFile(marker);
    QVERIFY(!policy.isEmpty());
    QVERIFY(writeFile(marker, policy.left(40)));
    QCOMPARE(client("disconnect").value("registration"), "backup-locked");
    QCOMPARE(protect(), "encryption-blocked");
    QVERIFY(writeFile(marker, policy));
#ifndef Q_OS_WIN
    QCOMPARE(keyring::Keys.size(), 1);
    const auto saved = keyring::Keys;
    keyring::Keys.clear();
    QVERIFY(batch({"backup-overview"}).value("locked").toBool());
    QCOMPARE(protect(), "encryption-blocked");
    QCOMPARE(client("disconnect").value("registration"), "backup-locked");
    QVERIFY(keyring::Keys.isEmpty());
    keyring::Keys = saved;
#endif
    auto damaged = encrypted.value(head);
    damaged[50] = damaged[50] == 'A' ? 'B' : 'A';
    QVERIFY(writeFile(head, damaged));
    QCOMPARE(client("disconnect").value("registration"), "backup-failed");
    QCOMPARE(readFile(path), profile);
    QCOMPARE(readFile(head), damaged);
    QVERIFY(writeFile(head, encrypted.value(head)));
    const auto id = history.value("versions")
                        .toList()
                        .last()
                        .toMap()
                        .value("id")
                        .toString();
    const auto plan = batch({"preview-backups", "restore", "codex", path, id});
    QCOMPARE(plan.value("changes").toInt(), 1);
    const auto result = batch(QStringList{"apply-backups", "restore",
                                          plan.value("revision").toString()} +
                              plan.value("decisions").toStringList());
    QCOMPARE(result.value("updated").toInt(), 1);
    QCOMPARE(readFile(path), original);
    const auto batchId = result.value("batchId").toString();
    const auto undo = batch({"preview-backups", "undo", batchId, "codex"});
    QCOMPARE(undo.value("changes").toInt(), 1);
    QCOMPARE(batch(QStringList{"apply-backups", "undo", batchId,
                               undo.value("revision").toString()} +
                   undo.value("decisions").toStringList())
                 .value("updated")
                 .toInt(),
             1);
    QCOMPARE(readFile(path), profile);
    const auto revision = client("history").value("revision").toString();
    QCOMPARE(manageGatewayClient("set-retention", "codex", command, arguments,
                                 nullptr, path, "2", revision)
                 .value("registration"),
             "history-updated");
    const auto retained = records(store);
    QCOMPARE(retained.size(), 2);
    for (const auto &record : retained)
      QVERIFY(record.startsWith("NDB2:"));
    QCOMPARE(protect(), "encrypted");
    QCOMPARE(records(store), retained);
    // A newly added JSON client must be protected without another opt-in.
    // A valid ciphertext for another registration is not its preimage.
    const auto other = root + "/.claude.json";
    const QByteArray json(R"({"userSetting":"keep","number":1.100})");
    QVERIFY(writeFile(other, json));
    const auto claude = [&](const QString &action) {
      return manageGatewayClient(action, "claude-code", command, arguments,
                                 nullptr, other);
    };
    QCOMPARE(claude("connect").value("registration"), "added");
    const auto otherHead =
        store + "/" + QDir(store).entryList({"claude-code-*.json"}).value(0);
    const auto savedJson = readFile(otherHead);
    QVERIFY(savedJson.startsWith("NDB2:") &&
            !savedJson.contains(json.toBase64()));
    const auto added = readFile(other);
    QVERIFY(writeFile(otherHead, readFile(head)));
    QCOMPARE(claude("disconnect").value("registration"), "backup-failed");
    QCOMPARE(readFile(other), added);
    QVERIFY(writeFile(otherHead, savedJson));
    QCOMPARE(claude("disconnect").value("registration"), "removed");
    QCOMPARE(readFile(other), json);
    QCOMPARE(readFile(path), profile);
  }
};

QTEST_GUILESS_MAIN(BackupTests)
#include "BackupTests.moc"
