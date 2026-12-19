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
#include <functional>

using namespace neverd::harness;

// On Windows the DPAPI blobs already stay inside the temporary directory.
#ifndef Q_OS_WIN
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

  void recoverRotateAndTransfer() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto root = QDir(temp.path()).canonicalPath();
    QVERIFY(!root.isEmpty());
    auto device = [](const QString &dir) {
      for (const auto *name :
           {"HOME", "USERPROFILE", "APPDATA", "XDG_CONFIG_HOME", "CODEX_HOME",
            "CLAUDE_CONFIG_DIR", "COPILOT_HOME"})
        QVERIFY(qputenv(name, QFile::encodeName(dir)));
      QVERIFY(qputenv("PI_CODING_AGENT_DIR", QFile::encodeName(dir + "/omp")));
      qunsetenv("OPENCODE_CONFIG");
    };
    const auto first = root + "/A";
    const auto second = root + "/B";
    QVERIFY(QDir().mkpath(first));
    QVERIFY(QDir().mkpath(second));
    device(first);
    auto command = first + "/old-cli";
    QStringList arguments{"gateway", "--stdio", "--data-dir",
                          first + "/Harness"};
    const auto manage = [&](const QStringList &args) {
      return gatewayBackups(args, command, arguments);
    };
    const auto run = [&](const QStringList &args) {
      return manage(args).value("registration").toString();
    };
    const auto edit = [&](const QString &action, const QString &id) {
      return manageGatewayClient(action, id, command, arguments);
    };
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
    QVERIFY(!keyring::Keys.values().contains(offline.right(44)));
#endif
    QCOMPARE(run({"rotate-backups", key}), "key-blocked");
    QCOMPARE(readFile(key), offline);
    const auto originalPolicy = readFile(policy);
    auto loseKey = [&] {
#ifdef Q_OS_WIN
      QVERIFY(QDir(folder + "/credentials").removeRecursively());
#else
      keyring::Keys.clear();
#endif
      QVERIFY(manage({"backup-overview"}).value("locked").toBool());
    };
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
    QCOMPARE(run({"rotate-backups", next}), "rotated");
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
#ifndef Q_OS_WIN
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
    const auto parent = root + "/transfer";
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
    device(second);
    command = second + "/new-cli";
    arguments.last() = second + "/Harness";
    const QByteArray settings("# local-only\n");
    const auto local = second + "/config.toml";
    QVERIFY(writeFile(local, settings));
    QCOMPARE(edit("connect", "claude-code").value("registration"), "added");
    QCOMPARE(run({"encrypt-backups"}), "encrypted");
    const auto keep = edit("history", "claude-code");
    const auto existing = readFile(second + "/.claude.json");
    QCOMPARE(run({"preview-import", source, key}), "key-blocked");
    const auto preview = manage({"preview-import", source, active});
    QCOMPARE(preview.value("available").toInt(), 2);
    QCOMPARE(preview.value("rows").toList().size(), 3);
    const auto revision = preview.value("revision").toString();
    const QStringList apply{"import-backups", source, active, revision};
    QCOMPARE(run({"import-backups", source, active, "stale"}), "key-blocked");
    const auto archive = records(source).firstKey();
    const auto good = readFile(archive);
    QVERIFY(writeFile(archive, "invalid"));
    QCOMPARE(run(apply), "key-blocked");
    QVERIFY(writeFile(archive, good));
    QCOMPARE(run(apply), "imported");
    QCOMPARE(run(apply), "key-blocked");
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
      QVERIFY(!plan.value("diff").toString().contains(first));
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
    QCOMPARE(readFile(path), untouched);
  }
};

QTEST_GUILESS_MAIN(BackupTests)
#include "BackupTests.moc"
