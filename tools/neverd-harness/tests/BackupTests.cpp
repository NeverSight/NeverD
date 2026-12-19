//===- BackupTests.cpp - Private backup migration and access --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ToolCommands.h"
#include "gateway/BackupCipher.h"
#include "platform/Keyring.h"

#include <QDirListing>
#include <QFile>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>
#include <functional>
#if defined(Q_OS_MACOS) && defined(NEVERD_HARNESS_NATIVE_BACKUP_TESTS)
#include <Security/Security.h>
#endif

using namespace neverd::harness;

// On Windows the DPAPI blobs already stay inside the temporary directory.
#if !defined(Q_OS_WIN) && !defined(NEVERD_HARNESS_NATIVE_BACKUP_TESTS)
#define NEVERD_TEST_MEMORY_KEYRING
namespace neverd::harness::keyring {
static QMap<QString, QByteArray> Keys;
static std::function<void()> OnStore;
bool store(const QString &id, const QByteArray &secret, QString &) {
  if (!id.startsWith("backup:") || Keys.contains(id))
    return false;
  Keys.insert(id, secret);
  if (OnStore)
    OnStore();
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
#ifdef NEVERD_HARNESS_NATIVE_BACKUP_TESTS
  void initTestCase() {
    // Never use a developer's login keychain in the ordinary test build.
    QVERIFY(qgetenv("RUNNER_ENVIRONMENT") == "github-hosted");
    QVERIFY(qgetenv("GITHUB_ACTIONS") == "true");
#ifdef Q_OS_MACOS
    // Fail on a permission prompt instead of blocking a headless runner.
    // This applies to the test process only, never to Harness itself.
    QCOMPARE(SecKeychainSetUserInteractionAllowed(false), errSecSuccess);
#endif
#ifndef Q_OS_WIN
    // Open the disposable credential service before redirecting the agent
    // profiles. Report its own error, not a generic migration failure.
    const auto id =
        "backup:" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString error;
    QByteArray value;
    QVERIFY2(keyring::store(id, "fixture", error), qPrintable(error));
    const bool found = keyring::read(id, value, error);
    QVERIFY(keyring::remove(id));
    QVERIFY2(found, qPrintable(error));
    QCOMPARE(value, "fixture");
#endif
  }
#endif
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
#ifdef NEVERD_TEST_MEMORY_KEYRING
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

  void rotateInactiveHistories() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto root = QDir(temp.path()).canonicalPath();
    QVERIFY(!root.isEmpty());
    const auto home = root + "/Harness";
    const auto folder = home + "/client-backups";
    const auto command = root + "/cli";
    const QStringList arguments{"gateway", "--stdio", "--data-dir", home};
    const auto use = [&](const char *name) {
      QVERIFY(qputenv("CODEX_HOME", QFile::encodeName(root + "/" + name)));
    };
    const auto edit = [&](const QString &action) {
      return manageGatewayClient(action, "codex", command, arguments);
    };
    use("plain");
    QCOMPARE(edit("connect").value("registration"), "added");
    const auto plain = records(folder);
    QCOMPARE(plain.size(), 1);
    use("encrypted");
    QCOMPARE(edit("connect").value("registration"), "added");
    QCOMPARE(gatewayBackups({"encrypt-backups"}, command, arguments)
                 .value("registration"),
             "encrypted");
    const auto history = edit("history");
    const auto old = records(folder);
    QCOMPARE(old.size(), 2);
    use("current");
    QCOMPARE(gatewayBackups({"rotate-backups", root + "/new.ndkey"}, command,
                            arguments)
                 .value("registration"),
             "rotated");
    const auto after = records(folder);
    QCOMPARE(after.keys(), old.keys());
    QCOMPARE(after.value(plain.firstKey()), plain.first());
    use("encrypted");
    QCOMPARE(edit("history"), history);
  }

private:
  QString command;
  QStringList arguments;

  void device(const QString &dir, const QString &executable) {
    QVERIFY(QDir().mkpath(dir));
    // macOS resolves the user's Keychain preferences through HOME. Keep
    // the disposable runner's selected keychain and isolate the three
    // clients via their explicit profile directories instead.
#if !defined(Q_OS_MACOS) || !defined(NEVERD_HARNESS_NATIVE_BACKUP_TESTS)
    QVERIFY(qputenv("HOME", QFile::encodeName(dir)));
#endif
    for (const auto *name : {"USERPROFILE", "APPDATA", "XDG_CONFIG_HOME",
                             "CODEX_HOME", "CLAUDE_CONFIG_DIR", "COPILOT_HOME"})
      QVERIFY(qputenv(name, QFile::encodeName(dir)));
    QVERIFY(qputenv("PI_CODING_AGENT_DIR", QFile::encodeName(dir + "/omp")));
    qunsetenv("OPENCODE_CONFIG");
    command = dir + "/" + executable;
    arguments = {"gateway", "--stdio", "--data-dir", dir + "/Harness"};
    for (const auto &id : QStringList{"codex", "claude-code", "omp"})
      QVERIFY(
          edit("status", id).value("path").toString().startsWith(dir + "/"));
  }

  QVariantMap manage(const QStringList &args) const {
    return gatewayBackups(args, command, arguments);
  }
  QString run(const QStringList &args) const {
    return manage(args).value("registration").toString();
  }
  QVariantMap edit(const QString &action, const QString &id) const {
    return manageGatewayClient(action, id, command, arguments);
  }

  // Only open accounts minted in this fixture's own temporary profile.
  // Never use an ID supplied by the transfer to delete a credential.
  bool openCurrent(BackupCipher &current) const {
    const auto home = arguments.last();
    const auto marker =
        QJsonDocument::fromJson(readFile(home + "/client-backups/protection"))
            .object();
    return current.unlock(home, marker.value("id").toString(),
                          marker.value("account").toString());
  }

  void loseKey() {
    BackupCipher current;
    QVERIFY(openCurrent(current));
    current.discard(arguments.last());
    QVERIFY(manage({"backup-overview"}).value("locked").toBool());
  }

private slots:
  void recoverRotateAndTransfer() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto root = QDir(temp.path()).canonicalPath();
    QVERIFY(!root.isEmpty());
    const auto first = root + "/A";
    device(first, "old-cli");
    if (QTest::currentTestFailed())
      return;
    const auto path = first + "/config.toml";
    const auto folder = arguments.last() + "/client-backups";
    const auto policy = folder + "/protection";
    const auto key = root + "/offline.ndkey";
    const auto next = root + "/rotated.ndkey";
    QVERIFY(writeFile(path, "# original-secret\n"));
    for (const auto &id : QStringList{"codex", "claude-code", "omp"}) {
      QCOMPARE(edit("connect", id).value("registration"), "added");
      QCOMPARE(edit("disconnect", id).value("registration"), "removed");
    }
    const auto untouched = readFile(path);
    QCOMPARE(run({"create-backup-key", key}), "key-blocked");
    QCOMPARE(run({"encrypt-backups"}), "encrypted");
    const auto encrypted = records(folder);
    const auto history = edit("history", "codex");
    QCOMPARE(run({"create-backup-key", folder + "/bad.ndkey"}), "key-blocked");
    QCOMPARE(run({"create-backup-key", key}), "key-created");
    const auto offline = readFile(key);
    QVERIFY(offline.startsWith("NDK1:"));
    QVERIFY(!readFile(policy).contains(offline.right(44)));
    QVERIFY(!QJsonDocument::fromVariant(manage({"backup-overview"}))
                 .toJson()
                 .contains(offline.right(44)));
#ifndef Q_OS_WIN
    QVERIFY(!(QFile::permissions(key) & (QFile::ReadGroup | QFile::ReadOther)));
#endif
#ifdef NEVERD_TEST_MEMORY_KEYRING
    QVERIFY(!keyring::Keys.values().contains(offline.right(44)));
#endif
    QCOMPARE(run({"rotate-backups", key}), "key-blocked");
    QVERIFY(readFile(key) == offline);
    const auto originalPolicy = readFile(policy);
    loseKey();
    auto wrong = offline;
    wrong[45] = wrong[45] == 'A' ? 'B' : 'A';
    QVERIFY(writeFile(root + "/wrong.ndkey", wrong));
    QCOMPARE(run({"recover-backups", root + "/wrong.ndkey"}), "key-blocked");
    QCOMPARE(readFile(policy), originalPolicy);
    auto damaged = originalPolicy;
    damaged.replace("profiles", "modified");
    QVERIFY(damaged != originalPolicy && writeFile(policy, damaged));
    QCOMPARE(run({"recover-backups", key}), "key-blocked");
    QCOMPARE(readFile(policy), damaged);
    QVERIFY(writeFile(policy, originalPolicy));
    QCOMPARE(records(folder), encrypted);
    QCOMPARE(run({"recover-backups", key}), "key-recovered");
    QCOMPARE(edit("history", "codex"), history);
    QCOMPARE(records(folder), encrypted);
    BackupCipher previousKey;
    QVERIFY(openCurrent(previousKey));
    QCOMPARE(run({"rotate-backups", next}), "rotated");
    BackupCipher retired;
    QVERIFY(!retired.unlock(arguments.last(), previousKey.id(),
                            previousKey.account()));
    QCOMPARE(edit("history", "codex"), history);
    const auto rotated = records(folder);
    QCOMPARE(rotated.keys(), encrypted.keys());
    for (const auto &name : rotated.keys()) {
      QVERIFY(rotated.value(name).startsWith("NDB2:"));
      QVERIFY(rotated.value(name) != encrypted.value(name));
    }
    loseKey();
    QCOMPARE(run({"recover-backups", key}), "key-blocked");
    QCOMPARE(run({"recover-backups", next}), "key-recovered");
    QCOMPARE(edit("history", "codex"), history);
    auto active = next;
#ifdef NEVERD_TEST_MEMORY_KEYRING
    // Interrupt rotation after publishing the new policy and before
    // converting the last client. Reopen with neither native key.
    const auto victim =
        folder + "/" + QDir(folder).entryList({"omp-*.json"}).value(0);
    const auto previous = readFile(victim);
    QVERIFY(!previous.isEmpty());
    active = root + "/resumable.ndkey";
    keyring::OnStore = [&] { QVERIFY(writeFile(victim, "damaged")); };
    const auto interrupted = run({"rotate-backups", active});
    keyring::OnStore = {};
    QCOMPARE(interrupted, "key-blocked");
    QVERIFY(manage({"backup-overview"}).value("rotating").toBool());
    QCOMPARE(edit("connect", "codex").value("registration"), "backup-locked");
    QVERIFY(writeFile(victim, previous));
    loseKey();
    QCOMPARE(run({"recover-backups", active}), "key-recovered");
    QCOMPARE(run({"resume-rotation"}), "rotated");
    QVERIFY(!manage({"backup-overview"}).value("rotating").toBool());
    QCOMPARE(edit("history", "codex"), history);
#endif
    QCOMPARE(readFile(path), untouched);
    auto parent = root + "/transfer";
#ifdef NEVERD_HARNESS_NATIVE_BACKUP_TESTS
    if (!qEnvironmentVariableIsEmpty("NEVERD_TEST_EXPORT"))
      parent = QDir::fromNativeSeparators(
          qEnvironmentVariable("NEVERD_TEST_EXPORT"));
#endif
    const auto source = parent + "/client-backups";
    QVERIFY(QDir().mkpath(parent));
    QCOMPARE(run({"export-backups", parent}), "exported");
    QCOMPARE(run({"export-backups", parent}), "key-blocked");
    QCOMPARE(records(source).size(), 6);
    QVERIFY(!QFileInfo::exists(source + "/credentials"));
    for (const auto &file :
         QDirListing(source, QDirListing::IteratorFlag::Recursive))
      QVERIFY(!file.fileName().endsWith(".ndkey"));

    loseKey();
    if (QTest::currentTestFailed())
      return;
#ifdef NEVERD_HARNESS_NATIVE_BACKUP_TESTS
    // The CI transport wraps this test-only key for each peer. It is
    // never placed in the exported client-backups directory.
    QVERIFY(QFile::copy(active, parent + "/fixture.ndkey"));
#endif
    restoreTransfer(root + "/B", source, active, key);
    QCOMPARE(readFile(path), untouched);
  }

#ifdef NEVERD_HARNESS_NATIVE_BACKUP_TESTS
  void importPeer() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto root = QDir(temp.path()).canonicalPath();
    QVERIFY(!root.isEmpty());
    const auto peer = QDir::currentPath();
    restoreTransfer(root + "/peer", peer + "/client-backups",
                    peer + "/fixture.ndkey", {});
  }
#endif

private:
  void restoreTransfer(const QString &second, const QString &source,
                       const QString &active, const QString &retiredKey) {
    device(second, "new-cli");
    if (QTest::currentTestFailed())
      return;
    const auto localKey = second + "/local.ndkey";
    const QByteArray settings("# local-only\n");
    const auto local = second + "/config.toml";
    QVERIFY(writeFile(local, settings));
    QCOMPARE(edit("connect", "claude-code").value("registration"), "added");
    QCOMPARE(run({"encrypt-backups"}), "encrypted");
    QCOMPARE(run({"create-backup-key", localKey}), "key-created");
    const auto keep = edit("history", "claude-code");
    const auto existing = readFile(second + "/.claude.json");
    const bool peer = retiredKey.isEmpty();
    QCOMPARE(run({"preview-import", source, peer ? localKey : retiredKey}),
             "key-blocked");
    const auto before = records(source);
    QCOMPARE(before.size(), 6);
    const auto preview = manage({"preview-import", source, active});
    QCOMPARE(preview.value("available").toInt(), 2);
    QCOMPARE(preview.value("rows").toList().size(), 3);
    const auto revision = preview.value("revision").toString();
    const QStringList apply{"import-backups", source, active, revision};
    QCOMPARE(run({"import-backups", source, active, "stale"}), "key-blocked");
    if (!peer) {
      const auto archive = before.firstKey();
      QVERIFY(writeFile(archive, "invalid"));
      QCOMPARE(run(apply), "key-blocked");
      QVERIFY(writeFile(archive, before.value(archive)));
    }
    QCOMPARE(run(apply), "imported");
    QCOMPARE(run(apply), "key-blocked");
    QCOMPARE(records(source), before);
    // An imported history must survive loss and re-enrollment of the
    // destination credential, without access to the source keyring.
    loseKey();
    QCOMPARE(run({"recover-backups", active}), "key-blocked");
    QCOMPARE(run({"recover-backups", localKey}), "key-recovered");
    QCOMPARE(edit("history", "claude-code"), keep);
    QCOMPARE(readFile(second + "/.claude.json"), existing);
    QCOMPARE(readFile(local), settings);
    QVERIFY(!QFileInfo::exists(second + "/omp"));
    const auto imported = records(arguments.last() + "/client-backups");
    // Four imported archives, two index-only heads and the local Claude head.
    QCOMPARE(imported.size(), 7);
    QCOMPARE(manage({"backup-overview"}).value("count").toInt(), 5);
    for (const auto &data : imported)
      QVERIFY(data.startsWith("NDB2:") && !data.contains("original-secret"));
    for (const auto &id : QStringList{"codex", "omp"}) {
      const auto versions = edit("history", id).value("versions").toList();
      QCOMPARE(versions.size(), 2);
      const auto version = versions.first().toMap().value("id").toString();
      if (id == "codex") {
        const QByteArray other(
            "[mcp_servers.neverd]\ncommand = 'user-entry'\n");
        QVERIFY(writeFile(local, other));
        QCOMPARE(manageGatewayClient("preview", id, command, arguments, nullptr,
                                     {}, version)
                     .value("registration"),
                 "restore-blocked");
        QCOMPARE(readFile(local), other);
        QVERIFY(writeFile(local, settings));
      }
      const auto plan = manageGatewayClient("preview", id, command, arguments,
                                            nullptr, {}, version);
      QCOMPARE(plan.value("registration"), "preview");
      QVERIFY(!plan.value("diff").toString().contains("old-cli"));
      QCOMPARE(manageGatewayClient("restore", id, command, arguments, nullptr,
                                   {}, version,
                                   plan.value("revision").toString())
                   .value("registration"),
               "restored");
      QCOMPARE(edit("status", id).value("registration"), "connected");
    }
    QVERIFY(readFile(local).startsWith(settings));
    QVERIFY(!readFile(local).contains("original-secret"));
    QVERIFY(!readFile(local).contains("old-cli"));
    QVERIFY(readFile(local).contains("new-cli"));
    loseKey();
  }
};

QTEST_GUILESS_MAIN(BackupTests)
#include "BackupTests.moc"
