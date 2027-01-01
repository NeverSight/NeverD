//===- ProjectStoreTests.cpp - Harness persistence regression tests
//---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Verify project relocation, isolated memories and atomic failed imports with
/// real temporary files. No binary execution or model service is involved.
//===----------------------------------------------------------------------===//

#include "Config.h"
#include "app/HarnessController.h"
#include "app/ReplyVersions.h"
#include "platform/AppPaths.h"
#include "project/ProjectStore.h"
#include "runtime/ArmFunctionModes.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QUuid>
#include <QtTest>
#include <memory>

using namespace neverd::harness;

class ProjectStoreTests : public QObject {
  Q_OBJECT
private slots:
  void segmentedReplyVersionsRoundTrip() {
    QTemporaryDir temp;
    QString error;
    const auto project = ProjectStore::create(temp.path(), "Replies", error);
    QVERIFY2(project, qPrintable(error));
    QJsonObject value;
    QVERIFY(ProjectStore::readConversation(*project, value, error));
    const auto pair = [](QString text) {
      const auto row = [](const QString &role, const QString &text,
                          const QString &status) {
        return QJsonObject{
            {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
            {"role", role},
            {"text", text},
            {"status", status},
            {"objectId", ""},
            {"createdAt", "2026-12-14T10:00:00.123Z"}};
      };
      return QJsonArray{row("user", "question", "saved"),
                        row("assistant", text, "succeeded")};
    };
    const auto current = pair("current");
    const auto old = pair(QString(kMaxStateBytes * 2 / 3, 'a'));
    const auto other = pair(QString(kMaxStateBytes * 2 / 3, 'b'));
    const auto id = current.first().toObject()["id"].toString();
    value["messages"] = current;
    value["replyVersions"] = QJsonObject{
        {id, QJsonObject{{"current", 2},
                         {"versions", QJsonArray{old, other, QJsonArray{}}}}}};
    QVERIFY2(ProjectStore::saveConversation(*project, value, error),
             qPrintable(error));
    QJsonObject restored;
    QVERIFY2(ProjectStore::readConversation(*project, restored, error),
             qPrintable(error));
    QCOMPARE(restored, value);
    const auto path = QDir(ProjectStore::stateDirectory(*project))
                          .filePath("router/conversation.json");
    QJsonObject disk;
    QVERIFY(ProjectStore::readJson(path, disk, error));
    QVERIFY(!disk["messageSegments"].toArray().isEmpty());
    auto index = disk["replyIndex"].toArray().first().toObject();
    // A well-formed pair in a hidden continuation cannot be the owner of
    // its own version set: there would be no way to restore these answers.
    auto unreachable = index;
    unreachable["id"] = old.first().toObject()["id"];
    disk["replyIndex"] = QJsonArray{unreachable};
    QVERIFY(ProjectStore::writeJson(path, disk, error));
    QVERIFY(!ProjectStore::readConversation(*project, restored, error));
    QVERIFY(!error.isEmpty());
    error.clear();
    for (const auto lengths : {QJsonArray{0, 2, 2}, QJsonArray{-1, 2, 0},
                               QJsonArray{2, 200, 0}, QJsonArray{2, 1, 0}}) {
      index["lengths"] = lengths;
      disk["replyIndex"] = QJsonArray{index};
      QVERIFY(ProjectStore::writeJson(path, disk, error));
      QVERIFY(!ProjectStore::readConversation(*project, restored, error));
      QVERIFY(!error.isEmpty());
      error.clear();
    }

    // A version switch must restore the whole transcript, even if the
    // provider's expanded public history cannot fit one router state file.
    const auto earlier = old.first().toObject()["id"].toString();
    const auto followUp = pair("last reply");
    value["messages"] =
        QJsonArray{old.at(0), old.at(1), followUp.at(0), followUp.at(1)};
    value["replyVersions"] = QJsonObject{
        {earlier,
         QJsonObject{{"current", 0},
                     {"versions", QJsonArray{QJsonArray{}, other, current}}}}};
    QJsonObject usage, context;
    QString notice;
    QVERIFY2(saveReplyRevision(*project, {}, ModelProfile{}, value, usage,
                               notice, error),
             qPrintable(error));
    QVERIFY(!notice.isEmpty());
    QVERIFY(ProjectStore::readConversation(*project, restored, error));
    QCOMPARE(restored, value);
    const auto router = QFileInfo(path).absoluteDir();
    QVERIFY(ProjectStore::readJson(router.filePath("context.json"), context,
                                   error));
    const auto retained = context["groups"].toArray();
    QCOMPARE(retained.size(), 1);
    QCOMPARE(retained.first().toObject()["answer"].toString(), "last reply");
  }

  void segmentedTranscriptKeepsOneCommittedRevision() {
    QTemporaryDir temp;
    QString error;
    const auto project = ProjectStore::create(temp.path(), "History", error);
    QVERIFY2(project, qPrintable(error));
    const QDir router(
        QDir(ProjectStore::stateDirectory(*project)).filePath("router"));
    const auto path = router.filePath("conversation.json");
    QJsonObject saved;
    QVERIFY(ProjectStore::readConversation(*project, saved, error));
    QJsonArray rows;
    for (int i = 0; i < 18; ++i)
      rows.append(QJsonObject{
          {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
          {"role", i % 2 ? "assistant" : "user"},
          {"status", i % 2 ? "succeeded" : "saved"},
          {"text", QString(kMaxStateBytes / 8, QChar('a' + i))},
          {"objectId", ""},
          {"createdAt", "2026-12-14T10:00:00.123Z"}});
    saved["messages"] = rows;
    QVERIFY2(ProjectStore::saveConversation(*project, saved, error),
             qPrintable(error));
    QJsonObject index, restored;
    QVERIFY(ProjectStore::readJson(path, index, error));
    const auto parts = index["messageSegments"].toArray();
    QVERIFY(parts.size() > 1);
    QCOMPARE(index["messages"].toArray().last(), rows.last());
    QVERIFY(ProjectStore::readConversation(*project, restored, error));
    QCOMPARE(restored, saved);

    // The new tail cannot be stored. No prefix referenced by the last
    // successful commit may be removed, even after a historical edit.
    auto changed = rows.first().toObject();
    changed["text"] = "Updated";
    rows[0] = changed;
    auto edit = saved;
    edit["messages"] = rows;
    edit["draft"] = QString(kMaxStateBytes, 'x');
    QVERIFY(!ProjectStore::saveConversation(*project, edit, error));
    error.clear();
    QVERIFY(ProjectStore::readConversation(*project, restored, error));
    QCOMPARE(restored, saved);
    edit["draft"] = "";
    QVERIFY(ProjectStore::saveConversation(*project, edit, error));
    QVERIFY(ProjectStore::readConversation(*project, restored, error));
    QCOMPARE(restored, edit);
    QVERIFY(
        !router.exists("conversation-" + parts.first().toString() + ".json"));
    QVERIFY(ProjectStore::readJson(path, index, error));
    const auto name = "conversation-" +
                      index["messageSegments"].toArray().first().toString() +
                      ".json";
    QFile part(router.filePath(name));
    QVERIFY(part.open(QIODevice::Append));
    QCOMPARE(part.write(" "), 1);
    part.close();
    // A parseable replacement is still a different revision.
    QVERIFY(!ProjectStore::readConversation(*project, restored, error));
    QVERIFY(part.remove());
    error.clear();
    QVERIFY(!ProjectStore::readConversation(*project, restored, error));
    error.clear();
    index["messageSegments"] = QJsonArray{"../unrelated"};
    QVERIFY(ProjectStore::writeJson(path, index, error));
    QVERIFY(!ProjectStore::readConversation(*project, restored, error));
  }

  void partialRepliesSurviveReopening() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    const auto created = ProjectStore::create(temp.path(), "History", error);
    QVERIFY2(created, qPrintable(error));
    QVERIFY(QDir(temp.path()).rename(".nd-harness", ".nd-agent"));
    const auto project = ProjectStore::open(temp.path(), error);
    QVERIFY2(project, qPrintable(error));
    const auto newId = [] {
      return QUuid::createUuid().toString(QUuid::WithoutBraces);
    };
    for (const auto &session : {QString{}, newId()}) {
      QJsonObject saved;
      QVERIFY(ProjectStore::readConversation(*project, saved, error, session));
      QJsonObject reply{
          {"id", newId()},       {"role", "assistant"},
          {"status", "partial"}, {"text", "Findings so far"},
          {"objectId", ""},      {"createdAt", "2026-12-14T10:00:00.123Z"}};
      saved["messages"] = QJsonArray{reply};
      QVERIFY(ProjectStore::saveConversation(*project, saved, error, session));
      QJsonObject restored;
      QVERIFY2(
          ProjectStore::readConversation(*project, restored, error, session),
          qPrintable(error));
      QCOMPARE(restored, saved);

      reply["role"] = "user";
      saved["messages"] = QJsonArray{reply};
      QVERIFY(ProjectStore::saveConversation(*project, saved, error, session));
      QVERIFY(
          !ProjectStore::readConversation(*project, restored, error, session));
      error.clear();

      reply["role"] = "assistant";
      reply["status"] = "unknown";
      saved["messages"] = QJsonArray{reply};
      QVERIFY(ProjectStore::saveConversation(*project, saved, error, session));
      QVERIFY(
          !ProjectStore::readConversation(*project, restored, error, session));
      error.clear();
    }
  }

  void opensLegacyStateWithoutCreatingAParallelProject() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QDir root(temp.path());
    QString error;
    const auto created = ProjectStore::create(root.path(), "Existing", error);
    QVERIFY2(created, qPrintable(error));
    QVERIFY(root.exists(".nd-harness/project.json"));
    QVERIFY(root.rename(".nd-harness", ".nd-agent"));
    const auto opened = ProjectStore::open(root.path(), error);
    QVERIFY2(opened, qPrintable(error));
    QCOMPARE(opened->Id, created->Id);
    QCOMPARE(ProjectStore::stateDirectory(*opened), root.filePath(".nd-agent"));
    QVERIFY(!ProjectStore::create(root.path(), "Duplicate", error));
    QVERIFY(!root.exists(".nd-harness"));
    QVERIFY(isHarnessStatePath(".nd-agent/project.json"));
    QVERIFY(isHarnessStatePath(".ND-HARNESS/project.json"));
  }

  // Paths a model supplies are judged as text, before any file call could
  // resolve a network path and contact its host.
  void modelPathsNeverReachOtherMachines() {
    for (const auto *remote :
         {"\\\\attacker\\share\\x", "//attacker/share/x", "\\/attacker/x",
          "/\\attacker/x", "\\\\?\\UNC\\host\\s", "file://attacker/share/x",
          " \\\\attacker\\x"})
      QVERIFY2(isRemotePath(QString::fromLatin1(remote)), remote);
    for (const auto *local :
         {"C:\\Windows\\kernel32.dll", "/usr/lib/libc.so", "file:///tmp/x",
          "file://localhost/tmp/x", "notes/a.md", "kernel32.dll"})
      QVERIFY2(!isRemotePath(QString::fromLatin1(local)), local);
    for (const auto *inside : {"notes/a.md", "reports\\r.md", "a/./b.txt"})
      QVERIFY2(isContainedRelativePath(QString::fromLatin1(inside)), inside);
    for (const auto *outside :
         {"", "/etc/passwd", "C:\\x.txt", "C:x.txt", "../secret",
          "notes/../../x", "notes\\..\\..\\x", "//attacker/share/x",
          "\\\\attacker\\share"})
      QVERIFY2(!isContainedRelativePath(QString::fromLatin1(outside)), outside);
  }

  void agentStateIsPrivateInAnyLetterCase() {
    for (const auto *state :
         {".nd-harness", ".nd-harness/project.json", ".ND-Harness/project.json",
          ".nd-harness\\memory.json", "./.Nd-Harness/x", " .nd-harness/x"})
      QVERIFY2(isHarnessStatePath(QString::fromLatin1(state)), state);
    for (const auto *other : {"notes/.nd-harness/x", ".nd-harness-notes/x",
                              "reports/a.md", "", "."})
      QVERIFY2(!isHarnessStatePath(QString::fromLatin1(other)), other);
  }

  void discoversInstalledDesktopProgramsFromTheCliDirectory() {
    const auto workbench = qEnvironmentVariable("NEVERD_TEST_GUI_WORKBENCH");
    if (workbench.isEmpty())
      QSKIP("Requires the joint desktop build.");
    QCOMPARE(QFileInfo(findDesktopExecutable({})), QFileInfo(workbench));
    QCOMPARE(QFileInfo(findHarnessGuiExecutable()),
             QFileInfo(qEnvironmentVariable("NEVERD_TEST_GUI_HARNESS")));
    QCOMPARE(QFileInfo(findHarnessCliExecutable()),
             QFileInfo(qEnvironmentVariable("NEVERD_TEST_HARNESS_CLI")));
  }

  void savedWorkbenchPathFollowsTheRenameInItsOwnInstallation() {
    QTemporaryDir installation;
    QVERIFY(installation.isValid());
#ifdef Q_OS_WIN
    const QString suffix = ".exe";
#else
    const QString suffix;
#endif
    const QString old = installation.filePath("neverd-qt" + suffix);
    const QString current = installation.filePath("neverd-gui" + suffix);
    const QString cli = installation.filePath("neverd" + suffix);
    QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), cli));
    QVERIFY(findDesktopExecutable(old).isEmpty());
    QVERIFY(findDesktopExecutable(installation.path()).isEmpty());

    QVERIFY(QFile::copy(cli, old));
    QCOMPARE(findDesktopExecutable(installation.path()), old);
    QVERIFY(QFile::copy(cli, current));
    QCOMPARE(findDesktopExecutable(old), old);
    QCOMPARE(findDesktopExecutable(installation.path()), current);
    QVERIFY(QFile::remove(old));
    QCOMPARE(findDesktopExecutable(old), current);
    QCOMPARE(findDesktopExecutable(QUrl::fromLocalFile(old).toString()),
             current);
    QCOMPARE(findDesktopExecutable(installation.path()), current);
    QVERIFY(findDesktopExecutable(installation.filePath("custom" + suffix))
                .isEmpty());
#ifdef Q_OS_MACOS
    const QString entry = "Contents/MacOS/neverd-gui";
    const QString bundle = installation.filePath("neverd-gui.app");
    const QString program = QDir(bundle).filePath(entry);
    QVERIFY(QDir().mkpath(QFileInfo(program).absolutePath()));
    QVERIFY(QFile::rename(current, program));
    const QString oldBundle = installation.filePath("neverd-qt.app");
    const QString legacy = QDir(oldBundle).filePath("Contents/MacOS/neverd-qt");
    QVERIFY(QDir().mkpath(QFileInfo(legacy).absolutePath()));
    QVERIFY(QFile::copy(cli, legacy));
    QCOMPARE(findDesktopExecutable(oldBundle), legacy);
    QVERIFY(QFile::remove(program));
    QCOMPARE(findDesktopExecutable(installation.path()), legacy);
    QVERIFY(QFile::copy(cli, program));
    QCOMPARE(findDesktopExecutable(installation.path()), program);
    QVERIFY(QFile::remove(legacy));
    QCOMPARE(findDesktopExecutable(oldBundle), program);
    QVERIFY(QDir(oldBundle).removeRecursively());
    QCOMPARE(findDesktopExecutable(QUrl::fromLocalFile(oldBundle).toString()),
             program);
    QCOMPARE(findDesktopExecutable(legacy), program);
    const QString mcp = QDir(bundle).filePath("Contents/MacOS/neverd-mcp");
    QVERIFY(QFile::copy(program, mcp));
    QCOMPARE(findMcpExecutable(oldBundle, {}), mcp);
#endif
  }

#ifdef Q_OS_MACOS
  void finderProductAndCommandLineUseSeparateFiles() {
    QTemporaryDir installation;
    const QString bin = installation.filePath("bin");
    const QString bundle = installation.filePath("Applications/NeverD.app");
    const QString contents = QDir(bundle).filePath("Contents");
    const QString macos = QDir(contents).filePath("MacOS");
    QVERIFY(QDir().mkpath(bin));
    QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(),
                        QDir(bin).filePath("neverd")));
    QVERIFY(findDesktopExecutable(bin).isEmpty());

    QVERIFY(QDir().mkpath(macos));
    const QString gui = QDir(macos).filePath("NeverD");
    QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), gui));
    QFile info(QDir(contents).filePath("Info.plist"));
    QVERIFY(info.open(QIODevice::WriteOnly));
    info.write("<plist version=\"1.0\"><dict><key>CFBundleExecutable</key>"
               "<string>NeverD</string></dict></plist>");
    info.close();
    QCOMPARE(findDesktopExecutable(bin), gui);
    QCOMPARE(findDesktopExecutable(bundle), gui);
    for (const auto *old :
         {"neverd-qt.app", "neverd-gui.app", "neverd-qt", "neverd-gui"})
      QCOMPARE(findDesktopExecutable(QDir(bin).filePath(QLatin1String(old))),
               gui);
    const QString current =
        QDir(bin).filePath("neverd-gui.app/Contents/MacOS/neverd-gui");
    QVERIFY(QDir().mkpath(QFileInfo(current).absolutePath()));
    QVERIFY(QFile::copy(gui, current));
    QCOMPARE(findDesktopExecutable(bin), current);
    QCOMPARE(findDesktopExecutable(bundle), gui);
    QVERIFY(QDir(bundle).removeRecursively());
    QCOMPARE(findDesktopExecutable(bundle), current);
    QCOMPARE(findDesktopExecutable(gui), current);
    QVERIFY(findDesktopExecutable(installation.filePath("custom/NeverD.app"))
                .isEmpty());
  }
#endif

  void helpersFollowTheConfiguredBundleAndInstallation() {
    QTemporaryDir workspace;
    const QString bundle = workspace.filePath("NeverD with spaces.app");
    const QString programs = QDir(bundle).filePath("Contents/MacOS");
    QVERIFY(QDir().mkpath(programs));
    QCOMPARE(ndProgramDirectory(QUrl::fromLocalFile(bundle).toString()),
             programs);
#ifdef Q_OS_WIN
    const QString suffix = ".exe";
#else
    const QString suffix;
#endif
    const auto mcp = QDir(programs).filePath("neverd-mcp" + suffix);
    const auto worker = QDir(programs).filePath("neverd-worker" + suffix);
    for (const auto &file : {mcp, worker}) {
      QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), file));
      QVERIFY(QFile::setPermissions(file, QFile::permissions(file) |
                                              QFile::ExeOwner));
    }
    QCOMPARE(findMcpExecutable(bundle, {}), mcp);
    QCOMPARE(findMcpExecutable({}, QUrl::fromLocalFile(mcp).toString()), mcp);
    QCOMPARE(findWorkerExecutable(bundle, {}), worker);
    QCOMPARE(findWorkerExecutable({}, mcp), worker);
    QVERIFY(findMcpExecutable(bundle, workspace.filePath("missing-program"))
                .isEmpty());
    QVERIFY(QFile::remove(worker));
    QVERIFY(findWorkerExecutable(bundle, mcp).isEmpty());
#ifndef Q_OS_WIN
    QVERIFY(QFile::setPermissions(mcp, QFile::ReadOwner | QFile::WriteOwner));
    QVERIFY(findMcpExecutable({}, mcp).isEmpty());
#endif
  }

  void foreignAbsolutePathsSurviveOpenAndSave() {
    QTemporaryDir workspace;
    QString error;
    auto project =
        ProjectStore::create(workspace.filePath("project"), "portable", error);
    QVERIFY(project);
    QFile file(workspace.filePath("object.bin"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("object identity");
    file.close();
    QVERIFY(ProjectStore::addObject(
        *project, ProjectStore::fingerprint(file.fileName()), error));
#ifdef Q_OS_WIN
    const QString foreign = "/opt/research/external object.bin";
#else
    const QString foreign = "E:/research/external object.bin";
#endif
    project->Objects[0].Path = foreign;
    QVERIFY(ProjectStore::save(*project, error));
    auto reopened = ProjectStore::open(project->Directory, error);
    QVERIFY(reopened);
    QCOMPARE(reopened->Objects[0].Path, foreign);
    QVERIFY(ProjectStore::save(*reopened, error));
    QJsonObject document;
    QVERIFY(ProjectStore::readJson(
        QDir(ProjectStore::stateDirectory(*project)).filePath("project.json"),
        document, error));
    QCOMPARE(
        document["objects"].toArray().first().toObject()["path"].toString(),
        foreign);
  }

  // A person types function modes as ADDRESS:mode entries. What is kept
  // spells each address one way, so two spellings of one address are one.
  void functionModesAreTypedAsAddressAndMode_data() {
    QTest::addColumn<QString>("typed");
    QTest::addColumn<bool>("taken");
    QTest::addColumn<QString>("kept");
    QTest::newRow("none") << "  " << true << "";
    QTest::newRow("one") << "0x1874:arm" << true << "0x1874:arm";
    QTest::newRow("in address order")
        << " 0x1880 : Thumb ,0X0424:ARM" << true << "0x424:arm, 0x1880:thumb";
    QTest::newRow("address zero") << "0x0:thumb" << true << "0x0:thumb";
    QTest::newRow("no mode") << "0x1874" << false << "";
    QTest::newRow("another mode") << "0x1874:aarch64" << false << "";
    QTest::newRow("a decimal address") << "6260:arm" << false << "";
    QTest::newRow("beyond 32 bits") << "0x100000000:arm" << false << "";
    QTest::newRow("an address twice")
        << "0x1874:arm, 0x01874:thumb" << false << "";
    // A list copied from an answer has other marks between its entries.
    QTest::newRow("copied from an answer")
        << QStringLiteral("0x3a8:arm\u3001 0x3ac:arm\uFF1B0x1874\uFF1Athumb\n"
                          "0x10 : ARM,")
        << true << "0x10:arm, 0x3a8:arm, 0x3ac:arm, 0x1874:thumb";
    QTest::newRow("words between entries")
        << "0x1874:arm and 0x10:thumb" << false << "";
    QTest::newRow("a longer mode") << "0x1874:armv7" << false << "";
  }
  void functionModesAreTypedAsAddressAndMode() {
    QFETCH(QString, typed);
    QFETCH(bool, taken);
    QFETCH(QString, kept);
    const auto modes = arm_function_modes::parse(typed);
    QCOMPARE(modes.has_value(), taken);
    if (modes)
      QCOMPARE(arm_function_modes::text(*modes), kept);
  }

  // NeverD keeps the modes beside the file. The Harness reads and saves
  // them through the worker and shows what the asserted functions begin
  // with, since NeverD decodes as told.
  void functionModesAreKeptBesideTheFile() {
    QTemporaryDir workspace;
    QString error;
    // A workbench folder whose worker is the fixture.
    const QDir installation(workspace.filePath("workbench"));
    QVERIFY(installation.mkpath("."));
    auto fixture = QDir(QCoreApplication::applicationDirPath())
                       .filePath("NeverDHarnessFixtureMcp");
    QString worker = installation.filePath("neverd-worker");
#ifdef Q_OS_WIN
    fixture += ".exe";
    worker += ".exe";
#endif
    QVERIFY(QFile::copy(fixture, worker));
    auto project =
        ProjectStore::create(workspace.filePath("project"), "project", error);
    QVERIFY2(project, qPrintable(error));
    const auto add = [&](const QString &name, const QByteArray &bytes) {
      QFile file(workspace.filePath(name));
      if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        return false;
      file.close();
      return ProjectStore::addObject(
          *project, ProjectStore::fingerprint(file.fileName()), error);
    };
    QVERIFY2(add("arm.bin", "arm image") && add("x86.bin", "x86 image") &&
                 add("locked.bin", "arm-locked image"),
             qPrintable(error));
    HarnessController controller(workspace.filePath("global"));
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.openProject(project->Directory));
    QVERIFY(controller.updateSettings(false, false, installation.path()));
    QSignalSpy notices(&controller, &HarnessController::notice);
    const auto id = [&](int index) { return project->Objects[index].Id; };
    const auto state = [&] {
      return controller.functionModes()["state"].toString();
    };
    const auto settled = [&] {
      return state() != "reading" && state() != "saving";
    };

    controller.readFunctionModes(project->Id, id(0));
    QCOMPARE(state(), QString("reading"));
    QTRY_VERIFY(settled());
    QCOMPARE(state(), QString("ready"));
    QCOMPARE(controller.functionModes()["name"].toString(), QString("arm.bin"));
    QCOMPARE(controller.functionModes()["text"].toString(), QString());

    // What is not a list of entries is refused before anything is asked.
    controller.applyFunctionModes(project->Id, id(0), "0x1874");
    QCOMPARE(state(), QString("failed"));
    QVERIFY(controller.functionModes()["error"].toString().contains(":thumb"));
    QCOMPARE(controller.functionModes()["text"].toString(), QString("0x1874"));

    controller.applyFunctionModes(project->Id, id(0),
                                  "0x1880:thumb, 0x1874:ARM");
    QCOMPARE(state(), QString("saving"));
    QVERIFY(controller.reviewBusy());
    QTRY_VERIFY(settled());
    QCOMPARE(state(), QString("saved"));
    QVERIFY(!controller.reviewBusy());
    QCOMPARE(controller.functionModes()["text"].toString(),
             QString("0x1874:arm, 0x1880:thumb"));
    const auto decoded = controller.functionModes()["decoded"].toList();
    QCOMPARE(decoded.size(), 2);
    QCOMPARE(decoded[0].toMap()["address"].toString(), QString("0x1874"));
    QCOMPARE(decoded[0].toMap()["mode"].toString(), QString("arm"));
    QCOMPARE(decoded[0].toMap()["code"].toString(),
             QString("push {r11, lr}; add r11, sp, #4"));
    QCOMPARE(decoded[1].toMap()["code"].toString(), QString("bx lr"));
    QCOMPARE(notices.size(), 1);

    // The loader's refusal is shown, and what was saved before stays.
    controller.applyFunctionModes(project->Id, id(0), "0x1874:arm, 0xbad:arm");
    QTRY_VERIFY(settled());
    QCOMPARE(state(), QString("failed"));
    QCOMPARE(controller.functionModes()["error"].toString(),
             QString("ARM function mode hint at 0xbad did not decode a "
                     "reachable instruction in the asserted mode"));
    QCOMPARE(notices.size(), 1);
    controller.readFunctionModes(project->Id, id(0));
    QTRY_VERIFY(settled());
    QCOMPARE(controller.functionModes()["text"].toString(),
             QString("0x1874:arm, 0x1880:thumb"));

    // An empty field asserts nothing.
    controller.applyFunctionModes(project->Id, id(0), "");
    QTRY_VERIFY(settled());
    QCOMPARE(state(), QString("saved"));
    QVERIFY(controller.functionModes()["decoded"].toList().isEmpty());
    controller.readFunctionModes(project->Id, id(0));
    QTRY_VERIFY(settled());
    QCOMPARE(controller.functionModes()["text"].toString(), QString());

    // An image that is not 32-bit ARM takes none, and nothing is written
    // beside it.
    controller.readFunctionModes(project->Id, id(1));
    QTRY_VERIFY(settled());
    QCOMPARE(state(), QString("unsupported"));
    controller.applyFunctionModes(project->Id, id(1), "0x1000:arm");
    QTRY_VERIFY(settled());
    QCOMPARE(state(), QString("failed"));
    QCOMPARE(controller.functionModes()["error"].toString(),
             arm_function_modes::unsupported());
    QVERIFY(!QFile::exists(workspace.filePath("x86.bin.load")));

    // A file NeverD cannot write beside says so.
    controller.applyFunctionModes(project->Id, id(2), "0x1000:arm");
    QTRY_VERIFY(settled());
    QCOMPARE(state(), QString("failed"));
    QVERIFY(
        controller.functionModes()["error"].toString().contains("writer lock"));
    QVERIFY(!controller.reviewBusy());
  }

  // The same through NeverD's own worker, on a 32-bit ARM image that does
  // not record the mode of the function NEVERD_HARNESS_TEST_ARM_FUNCTION
  // names as ADDRESS:mode.
  void nativeWorkerKeepsFunctionModes() {
    const auto worker = qEnvironmentVariable("NEVERD_HARNESS_TEST_WORKER");
    const auto image = qEnvironmentVariable("NEVERD_HARNESS_TEST_ARM_BINARY");
    const auto asserted =
        qEnvironmentVariable("NEVERD_HARNESS_TEST_ARM_FUNCTION");
    if (worker.isEmpty() || image.isEmpty() || asserted.isEmpty())
      QSKIP("Set NEVERD_HARNESS_TEST_WORKER, NEVERD_HARNESS_TEST_ARM_BINARY "
            "and NEVERD_HARNESS_TEST_ARM_FUNCTION to test function modes "
            "with NeverD.");
    QTemporaryDir workspace;
    QString error;
    QVERIFY(QFile::copy(image, workspace.filePath("image.bin")));
    auto project =
        ProjectStore::create(workspace.filePath("project"), "project", error);
    QVERIFY2(project, qPrintable(error));
    QVERIFY2(ProjectStore::addObject(
                 *project,
                 ProjectStore::fingerprint(workspace.filePath("image.bin")),
                 error),
             qPrintable(error));
    const auto object = project->Objects.first();
    const auto modes = arm_function_modes::parse(asserted);
    QVERIFY(modes && modes->size() == 1);
    QObject owner;
    QJsonObject answer;
    const auto answered = [&](QJsonObject result) {
      answer = std::move(result);
      answer["answered"] = true;
    };
    const auto wait = [&] {
      return QTest::qWaitFor([&] { return answer["answered"].toBool(); },
                             60000);
    };
    arm_function_modes::read(worker, object, 60, &owner, answered);
    QVERIFY(wait());
    QVERIFY2(answer["supported"].toBool() &&
                 answer["text"].toString().isEmpty(),
             QJsonDocument(answer).toJson().constData());

    answer = {};
    arm_function_modes::apply(worker, object, *modes, 60, &owner, answered);
    QVERIFY(wait());
    QVERIFY2(!answer.contains("error"), qPrintable(answer["error"].toString()));
    QCOMPARE(answer["text"].toString(), arm_function_modes::text(*modes));
    const auto decoded = answer["decoded"].toArray();
    QCOMPARE(decoded.size(), 1);
    QVERIFY2(!decoded[0].toObject()["code"].toString().isEmpty(),
             QJsonDocument(answer).toJson().constData());

    // A later reader of the file finds them, and an assertion on an address
    // that does not decode is refused with what was saved left alone.
    answer = {};
    arm_function_modes::read(worker, object, 60, &owner, answered);
    QVERIFY(wait());
    QCOMPARE(answer["text"].toString(), arm_function_modes::text(*modes));
    auto unreachable = *modes;
    unreachable["0xfffffff0"] = "arm";
    answer = {};
    arm_function_modes::apply(worker, object, unreachable, 60, &owner,
                              answered);
    QVERIFY(wait());
    QVERIFY2(answer.contains("error"),
             QJsonDocument(answer).toJson().constData());
    answer = {};
    arm_function_modes::read(worker, object, 60, &owner, answered);
    QVERIFY(wait());
    QCOMPARE(answer["text"].toString(), arm_function_modes::text(*modes));
  }

  void scriptHintsFollowObjectBindingsWithoutChangingTheProject() {
    QTemporaryDir workspace;
    const auto global = workspace.filePath("global");
    const auto folder = workspace.filePath("project");
    const auto source = workspace.filePath("script.PY");
    QString error;
    QString id, hash;
    {
      HarnessController controller(global);
      QVERIFY(controller.initialize(error));
      QVERIFY(controller.createProject("scripts", folder));
      const struct {
        QString Name;
        QByteArray Bytes;
        QString Language;
      } samples[] = {
          {"chunk.bin", QByteArray::fromHex("1b4c756154"), "lua"},
          {"renamed.dat", QByteArray::fromHex("cafebabe0000003d"), "java"},
          {"native.lua", QByteArray::fromHex("7f454c4602010100"), {}},
          {"module.dat", QByteArray::fromHex("0061736d01000000"), "wasm"},
          {"page.HTM", "<p>Hi</p>", "web"},
          {"unmanaged.dll", "MZ", {}},
          {"script.PY", "print(1)", "python"}};
      for (const auto &sample : samples) {
        QFile file(workspace.filePath(sample.Name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(sample.Bytes), sample.Bytes.size());
        file.close();
        controller.addObject(file.fileName());
        QTRY_VERIFY(!controller.busy());
        const auto object = controller.selectedObject();
        QCOMPARE(object["name"].toString(), sample.Name);
        QCOMPARE(object["scriptLanguage"].toString(), sample.Language);
      }
      id = controller.selectedObjectId();
      hash = controller.selectedObject()["sha256"].toString();
      QCOMPARE(hash, ProjectStore::fingerprint(source).Sha256);
      QVERIFY(controller.prepareClose());
    }

    QJsonObject saved;
    const auto path =
        QDir(ProjectStore::stateDirectory(folder)).filePath("project.json");
    QVERIFY(ProjectStore::readJson(path, saved, error));
    for (const auto &object : saved["objects"].toArray())
      QVERIFY(!object.toObject().contains("scriptLanguage"));

    HarnessController reopened(global);
    QVERIFY(reopened.initialize(error));
    const auto project = reopened.activeId();
    reopened.selectObject(id);
    QTRY_COMPARE(reopened.selectedObject()["scriptLanguage"].toString(),
                 "python");
    const auto objects = reopened.activeProject()["objects"].toList();
    QCOMPARE(objects.size(), 7);
    const auto language = [&](int row) {
      return objects.at(row).toMap().value("scriptLanguage").toString();
    };
    QCOMPARE(language(0), "lua");
    QCOMPARE(language(1), "java");
    QVERIFY(language(2).isEmpty());
    QCOMPARE(language(3), "wasm");
    QCOMPARE(language(4), "web");
    QVERIFY(language(5).isEmpty());
    QCOMPARE(language(6), "python");
    QJsonObject after;
    QVERIFY(ProjectStore::readJson(path, after, error));
    QCOMPARE(after, saved);

    const auto moved = workspace.filePath("script.lua");
    QVERIFY(QFile::rename(source, moved));
    reopened.relocateObject(project, id, moved);
    QTRY_VERIFY(!reopened.busy());
    QCOMPARE(reopened.selectedObjectId(), id);
    QCOMPARE(reopened.selectedObject()["sha256"].toString(), hash);
    QCOMPARE(reopened.selectedObject()["scriptLanguage"].toString(), "lua");
  }

  void relocatedObjectKeepsMemoryAndRejectsDifferentBytes() {
    QTemporaryDir workspace;
    QString error;
    auto project =
        ProjectStore::create(workspace.filePath("project"), "project", error);
    QVERIFY(project);
    QFile source(workspace.filePath("original.bin"));
    QVERIFY(source.open(QIODevice::WriteOnly));
    source.write("same binary");
    source.close();
    QVERIFY(ProjectStore::addObject(
        *project, ProjectStore::fingerprint(source.fileName()), error));
    const auto original = project->Objects[0];
    QVERIFY(ProjectStore::appendMemory(*project, original, "retained evidence",
                                       error));
    const auto contextPath =
        QDir(ProjectStore::objectDirectory(*project, original))
            .filePath("context.json");
    const QJsonObject context{{"checkpoint", "same object context"}};
    QVERIFY(ProjectStore::writeJson(contextPath, context, error));
    const auto relocated = workspace.filePath("移动后的文件.bin");
    QVERIFY(QFile::rename(source.fileName(), relocated));
    HarnessController controller(workspace.filePath("global"));
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.openProject(project->Directory));
    controller.selectObject(original.Id);
    controller.relocateObject(project->Id, original.Id, relocated);
    QVERIFY(controller.createProject("other", workspace.filePath("other")));
    const auto other = controller.activeId();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(controller.activeId(), other);
    QVERIFY(controller.selectProject(project->Id));
    controller.selectObject(original.Id);
    QCOMPARE(controller.selectedObject()["path"].toString(), relocated);
    QCOMPARE(controller.memory().size(), 1);
    auto reopened = ProjectStore::open(project->Directory, error);
    QVERIFY(reopened);
    QCOMPARE(reopened->Objects[0].Id, original.Id);
    QJsonObject after;
    QVERIFY(ProjectStore::readJson(contextPath, after, error));
    QCOMPARE(after, context);
    QFile different(workspace.filePath("different.bin"));
    QVERIFY(different.open(QIODevice::WriteOnly));
    different.write("different bytes");
    different.close();
    QVERIFY(!ProjectStore::relocateObject(
        *reopened, original.Id, ProjectStore::fingerprint(different.fileName()),
        error));
    QCOMPARE(reopened->Objects[0].Path, relocated);
    QCOMPARE(ProjectStore::open(project->Directory, error)->Objects[0].Path,
             relocated);
  }

  void relocatedObjectBringsItsNeverDProject() {
    QTemporaryDir workspace;
    QString error;
    auto project =
        ProjectStore::create(workspace.filePath("project"), "project", error);
    QVERIFY(project);
    QFile source(workspace.filePath("firmware.bin"));
    QVERIFY(source.open(QIODevice::WriteOnly));
    source.write("arm image");
    source.close();
    QVERIFY(ProjectStore::addObject(
        *project, ProjectStore::fingerprint(source.fileName()), error));
    const auto original = project->Objects[0];
    // What the modes sheet saved, and a writer lock of the old place.
    const QDir old(workspace.filePath("firmware.bin.neverd"));
    QVERIFY(old.mkpath("local"));
    const QByteArray load =
        "{\"arm_function_modes\":{\"0x1874\":\"arm\"},\"loader\":\"auto\"}";
    const auto write = [](const QString &path, const QByteArray &bytes) {
      QFile file(path);
      return file.open(QIODevice::WriteOnly) &&
             file.write(bytes) == bytes.size();
    };
    QVERIFY(write(old.filePath("load.json"), load));
    QVERIFY(write(old.filePath("renames.json"), "{}"));
    QVERIFY(write(old.filePath("local/writer.lock"), "held"));
    QVERIFY(QDir(workspace.path()).mkpath("moved"));
    const auto relocated = workspace.filePath("moved/firmware.bin");
    QVERIFY(QFile::rename(source.fileName(), relocated));
    HarnessController controller(workspace.filePath("global"));
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.openProject(project->Directory));
    QSignalSpy notices(&controller, &HarnessController::notice);
    controller.relocateObject(project->Id, original.Id, relocated);
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(notices.size(), 1);
    QVERIFY(notices.first().first().toString().contains("NeverD project"));
    const QDir brought(relocated + ".neverd");
    QFile carriedLoad(brought.filePath("load.json"));
    QVERIFY(carriedLoad.open(QIODevice::ReadOnly));
    QCOMPARE(carriedLoad.readAll(), load);
    QVERIFY(brought.exists("renames.json"));
    QVERIFY(!brought.exists("local/writer.lock"));
    QVERIFY(brought.exists(".gitignore"));
    // A file with a project of its own keeps it.
    QStringList carried;
    const auto other = workspace.filePath("other.bin");
    QVERIFY(QDir(workspace.path()).mkpath("other.bin.neverd"));
    QVERIFY(write(other + ".neverd/load.json", "{}"));
    QVERIFY(ProjectStore::carryNeverDProject(relocated, other, carried, error));
    QVERIFY(carried.isEmpty());
    QFile own(other + ".neverd/load.json");
    QVERIFY(own.open(QIODevice::ReadOnly));
    QCOMPARE(own.readAll(), QByteArray("{}"));
    QVERIFY(ProjectStore::carryNeverDProject(workspace.filePath("nothing.bin"),
                                             workspace.filePath("new.bin"),
                                             carried, error));
    QVERIFY(carried.isEmpty() &&
            !QFileInfo::exists(workspace.filePath("new.bin.neverd")));
  }

  void emptyExistingConfigurationIsNotReset() {
    QTemporaryDir workspace;
    QString error;
    const QString path = workspace.filePath("config.json");
    QVERIFY(ProjectStore::writeJson(path, {}, error));
    HarnessController controller(workspace.path());
    QVERIFY(!controller.initialize(error));
    QJsonObject after;
    QVERIFY(ProjectStore::readJson(path, after, error));
    QVERIFY(after.isEmpty());
  }

  void switchingProjectsKeepsDraftsAndAsyncImportsScoped() {
    QTemporaryDir workspace;
    QString error;
    const QString global = workspace.filePath("global");
    QString firstId;
    QString secondId;
    {
      HarnessController controller(global);
      QVERIFY(controller.initialize(error));
      QVERIFY(controller.createProject("first", workspace.filePath("first")));
      firstId = controller.activeId();
      controller.setDraft("keep this project draft");
      QFile binary(workspace.filePath("with space.bin"));
      QVERIFY(binary.open(QIODevice::WriteOnly));
      binary.write("asynchronous fingerprint input");
      binary.close();
      controller.addObject(binary.fileName());
      QVERIFY(controller.createProject("second", workspace.filePath("second")));
      secondId = controller.activeId();
      QVERIFY(controller.draft().isEmpty());
      controller.setDraft("second project request");
      QVERIFY(controller.saveRequest(""));
      QTRY_VERIFY(!controller.busy());
      QCOMPARE(controller.activeId(), secondId);
      QCOMPARE(controller.activeProject()["objects"].toList().size(), 0);
      QVERIFY(controller.selectProject(firstId));
      QCOMPARE(controller.draft(), QString("keep this project draft"));
      QCOMPARE(controller.activeProject()["objects"].toList().size(), 1);
      QCOMPARE(controller.messages().size(), 0);
      QVERIFY(controller.prepareClose());
    }
    HarnessController reopened(global);
    QVERIFY(reopened.initialize(error));
    QCOMPARE(reopened.activeId(), firstId);
    QCOMPARE(reopened.draft(), QString("keep this project draft"));
    QVERIFY(reopened.selectProject(secondId));
    QCOMPARE(reopened.messages().size(), 1);
    QCOMPARE(reopened.messages()[0].toMap()["text"].toString(),
             QString("second project request"));
  }

  // Removing a project forgets it and deletes nothing: the folder keeps what
  // was typed, and opens again in the same session because its lock went too.
  void removedProjectLeavesTheListAndKeepsItsFolder() {
    QTemporaryDir workspace;
    QString error;
    const QString global = workspace.filePath("global");
    const QString first = workspace.filePath("first");
    QString firstId;
    {
      HarnessController controller(global);
      QVERIFY(controller.initialize(error));
      QVERIFY(controller.createProject("first", first));
      firstId = controller.activeId();
      QVERIFY(controller.createProject("second", workspace.filePath("second")));
      QVERIFY(controller.createProject("third", workspace.filePath("third")));
      QVERIFY(controller.selectProject(firstId));
      controller.setDraft("typed before the project was removed");
      QSignalSpy errors(&controller, &HarnessController::operationError);
      QVERIFY(controller.removeProject(first));
      QCOMPARE(errors.count(), 0);
      QCOMPARE(controller.projects().size(), 2);
      // The project that followed it is the open one.
      QCOMPARE(controller.activeProject()["name"].toString(),
               QString("second"));
      QVERIFY(controller.draft().isEmpty());
      QVERIFY(
          QFileInfo(QDir(first).filePath(".nd-harness/project.json")).isFile());
      QVERIFY(!controller.removeProject(first));
      QVERIFY(controller.openProject(first));
      QCOMPARE(errors.count(), 0);
      QCOMPARE(controller.activeId(), firstId);
      QCOMPARE(controller.draft(),
               QString("typed before the project was removed"));
      // One that is not open leaves without changing which one is.
      QVERIFY(controller.removeProject(workspace.filePath("third")));
      QCOMPARE(controller.activeId(), firstId);
      QVERIFY(controller.removeProject(first));
      QCOMPARE(controller.activeProject()["name"].toString(),
               QString("second"));
      QCOMPARE(errors.count(), 0);
      QVERIFY(controller.prepareClose());
    }
    HarnessController reopened(global);
    QVERIFY(reopened.initialize(error));
    QCOMPARE(reopened.projects().size(), 1);
    QCOMPARE(reopened.unavailableProjects().size(), 0);
    QCOMPARE(reopened.activeProject()["name"].toString(), QString("second"));
  }

  void removingTheLastProjectLeavesNoneOpen() {
    QTemporaryDir workspace;
    QString error;
    const QString global = workspace.filePath("global");
    const QString only = workspace.filePath("only");
    {
      HarnessController controller(global);
      QVERIFY(controller.initialize(error));
      QVERIFY(controller.createProject("only", only));
      controller.setDraft("a saved request");
      QVERIFY(controller.saveRequest(""));
      QFile note(QDir(only).filePath("note.txt"));
      QVERIFY(note.open(QIODevice::WriteOnly));
      note.close();
      controller.refreshFiles();
      QCOMPARE(controller.files().size(), 1);
      QVERIFY(controller.removeProject(only));
      QVERIFY(controller.activeId().isEmpty());
      QVERIFY(controller.activeProject().isEmpty());
      QCOMPARE(controller.projects().size(), 0);
      QCOMPARE(controller.messages().size(), 0);
      QCOMPARE(controller.files().size(), 0);
      // Nothing is open to take a draft, and nothing is written for one.
      controller.setDraft("typed with no project open");
      QVERIFY(controller.draft().isEmpty());
      QVERIFY(controller.prepareClose());
    }
    QJsonObject config;
    QVERIFY(ProjectStore::readJson(QDir(global).filePath("config.json"), config,
                                   error));
    QCOMPARE(config["projects"].toArray().size(), 0);
    HarnessController reopened(global);
    QVERIFY(reopened.initialize(error));
    QVERIFY(reopened.activeId().isEmpty());
    QVERIFY(reopened.openProject(only));
    QCOMPARE(reopened.messages().size(), 1);
  }

  // A folder deleted outside the Harness: the project leaves the list all the
  // same, and its folder is not made again to hold a draft.
  void aProjectWhoseFolderIsGoneIsRemovedWithoutMakingItAgain() {
#ifdef Q_OS_WIN
    // Windows keeps a folder in place while a file in it is open, and an
    // open project holds its lock file.
    QSKIP("An open project's folder cannot be deleted on Windows.");
#endif
    QTemporaryDir workspace;
    QString error;
    const QString lost = workspace.filePath("lost");
    HarnessController controller(workspace.filePath("global"));
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.createProject("kept", workspace.filePath("kept")));
    QVERIFY(controller.createProject("lost", lost));
    controller.setDraft("typed before the folder was deleted");
    QVERIFY(QDir(lost).removeRecursively());
    QSignalSpy errors(&controller, &HarnessController::operationError);
    QVERIFY(controller.removeProject(lost));
    QCOMPARE(errors.count(), 0);
    QVERIFY(!QFileInfo::exists(lost));
    QCOMPARE(controller.projects().size(), 1);
    QCOMPARE(controller.activeProject()["name"].toString(), QString("kept"));
    QVERIFY(controller.prepareClose());
    QVERIFY(!QFileInfo::exists(lost));
  }

  // Folders that are gone when the Harness starts stay listed, each on its own
  // row with the reason, until the person removes them or they come back.
  void foldersGoneAtStartStayListedUntilRemoved() {
    QTemporaryDir workspace;
    QString error;
    const QString global = workspace.filePath("global");
    const QString away = workspace.filePath("away");
    const QString gone = workspace.filePath("gone");
    const QString parked = workspace.filePath("parked");
    {
      HarnessController controller(global);
      QVERIFY(controller.initialize(error));
      QVERIFY(controller.createProject("kept", workspace.filePath("kept")));
      QVERIFY(controller.createProject("away", away));
      QVERIFY(controller.createProject("gone", gone));
      QVERIFY(controller.prepareClose());
    }
    QVERIFY(QDir().rename(away, parked));
    QVERIFY(QDir(gone).removeRecursively());
    {
      HarnessController controller(global);
      QSignalSpy errors(&controller, &HarnessController::operationError);
      QVERIFY(controller.initialize(error));
      QCoreApplication::processEvents();
      // The rows say it; no sheet interrupts the start.
      QCOMPARE(errors.count(), 0);
      QCOMPARE(controller.projects().size(), 1);
      const auto unavailable = controller.unavailableProjects();
      QCOMPARE(unavailable.size(), 2);
      QCOMPARE(unavailable[0].toMap()["name"].toString(), QString("away"));
      QCOMPARE(unavailable[0].toMap()["directory"].toString(), away);
      QVERIFY(!unavailable[0].toMap()["issue"].toString().isEmpty());
      // Two missing folders are two entries: removing one keeps the other.
      QVERIFY(controller.removeProject(gone));
      QCOMPARE(controller.unavailableProjects().size(), 1);
      QCOMPARE(controller.unavailableProjects()[0].toMap()["name"].toString(),
               QString("away"));
      QVERIFY(!controller.removeProject(gone));
      QVERIFY(!QFileInfo::exists(gone));
      // Trying one that is still away says why and keeps its row.
      QVERIFY(!controller.openProject(away));
      QCOMPARE(errors.count(), 1);
      QCOMPARE(controller.unavailableProjects().size(), 1);
      QVERIFY(controller.prepareClose());
    }
    QVERIFY(QDir().rename(parked, away));
    {
      HarnessController controller(global);
      QVERIFY(controller.initialize(error));
      QCOMPARE(controller.projects().size(), 2);
      QCOMPARE(controller.unavailableProjects().size(), 0);
      QVERIFY(controller.prepareClose());
    }
    QVERIFY(QDir().rename(away, parked));
    HarnessController controller(global);
    QVERIFY(controller.initialize(error));
    QCOMPARE(controller.unavailableProjects().size(), 1);
    // It comes back while the Harness runs: a click on its row opens it.
    QVERIFY(QDir().rename(parked, away));
    QVERIFY(controller.openProject(away));
    QCOMPARE(controller.unavailableProjects().size(), 0);
    QCOMPARE(controller.projects().size(), 2);
    QCOMPARE(controller.activeProject()["name"].toString(), QString("away"));
    QVERIFY(controller.prepareClose());
    QJsonObject config;
    QVERIFY(ProjectStore::readJson(QDir(global).filePath("config.json"), config,
                                   error));
    QCOMPARE(config["projects"].toArray().size(), 2);
  }

  // Asked to, removal deletes the project's own state and nothing beside it:
  // what the person keeps in the folder stays, and nothing writes the state
  // back afterwards.
  void removingWithItsRecordsDeletesTheStateAndNothingElse() {
    QTemporaryDir workspace;
    QString error;
    const QString global = workspace.filePath("global");
    const QString folder = workspace.filePath("project");
    const QString state = QDir(folder).filePath(".nd-harness");
    {
      HarnessController controller(global);
      QVERIFY(controller.initialize(error));
      QVERIFY(controller.createProject("kept", workspace.filePath("kept")));
      QVERIFY(controller.createProject("project", folder));
      QVERIFY(QDir(folder).mkpath("reports"));
      for (const char *name : {"note.txt", "reports/result.md"}) {
        QFile file(QDir(folder).filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("the person's own");
      }
      controller.setDraft("a request");
      QVERIFY(controller.saveRequest(""));
      QVERIFY(controller.createSideChat());
      controller.setDraft("typed and not saved");
      QSignalSpy errors(&controller, &HarnessController::operationError);
      QVERIFY(controller.removeProject(folder, true));
      QCOMPARE(errors.count(), 0);
      QVERIFY(!QFileInfo::exists(state));
      QVERIFY(QFileInfo(QDir(folder).filePath("note.txt")).isFile());
      QVERIFY(QFileInfo(QDir(folder).filePath("reports/result.md")).isFile());
      QCOMPARE(controller.projects().size(), 1);
      QCOMPARE(controller.activeProject()["name"].toString(), QString("kept"));
      // The folder is a project no longer.
      QVERIFY(!controller.openProject(folder));
      QCOMPARE(errors.count(), 1);
      QVERIFY(controller.prepareClose());
      QVERIFY(!QFileInfo::exists(state));
    }
    HarnessController reopened(global);
    QVERIFY(reopened.initialize(error));
    QCOMPARE(reopened.projects().size(), 1);
    QCOMPARE(reopened.unavailableProjects().size(), 0);
    // And it can become one again, from nothing.
    QVERIFY(reopened.createProject("again", folder));
    QCOMPARE(reopened.messages().size(), 0);
    QVERIFY(reopened.prepareClose());
  }

  // A link where the state folder should be is not followed: what it points
  // at is not in the project's folder.
  void aLinkInPlaceOfTheStateIsNotFollowed() {
#ifdef Q_OS_WIN
    QSKIP("Making a link to a folder needs a privilege on Windows.");
#endif
    QTemporaryDir workspace;
    QString error;
    const QString folder = workspace.filePath("project");
    const QString link = QDir(folder).filePath(".nd-harness");
    const QString elsewhere = workspace.filePath("elsewhere");
    {
      HarnessController setup(workspace.filePath("setup"));
      QVERIFY(setup.initialize(error));
      QVERIFY(setup.createProject("linked", folder));
      QVERIFY(setup.prepareClose());
    }
    QVERIFY(QDir().rename(link, elsewhere));
    QVERIFY(QFile::link(elsewhere, link));
    HarnessController controller(workspace.filePath("global"));
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.openProject(folder));
    QSignalSpy errors(&controller, &HarnessController::operationError);
    QVERIFY(controller.removeProject(folder, true));
    QCOMPARE(errors.count(), 1);
    QVERIFY(errors[0][0].toString().contains(".nd-harness"));
    QCOMPARE(controller.projects().size(), 0);
    QVERIFY(QFileInfo(QDir(elsewhere).filePath("project.json")).isFile());
    QVERIFY(QFileInfo(link).isSymLink());
    QVERIFY(controller.prepareClose());
  }

  // Records are deleted only under the project's own lock. A folder that did
  // not open because another Harness has it open keeps everything, and so does
  // a folder that is not on the list at all.
  void recordsOfAProjectOpenElsewhereAreNotDeleted() {
    QTemporaryDir workspace;
    QString error;
    const QString folder = workspace.filePath("project");
    const QString state = QDir(folder).filePath(".nd-harness");
    const QString second = workspace.filePath("second");
    auto holder =
        std::make_unique<HarnessController>(workspace.filePath("first"));
    QVERIFY(holder->initialize(error));
    QVERIFY(holder->createProject("held", folder));
    QVERIFY(ProjectStore::writeJson(
        QDir(second).filePath("config.json"),
        {{"version", kStorageVersion}, {"projects", QJsonArray{folder}}},
        error));
    HarnessController controller(second);
    QVERIFY(controller.initialize(error));
    QCOMPARE(controller.projects().size(), 0);
    QCOMPARE(controller.unavailableProjects().size(), 1);
    QVERIFY(controller.unavailableProjects()[0].toMap()["records"].toBool());
    QSignalSpy errors(&controller, &HarnessController::operationError);
    QVERIFY(!controller.removeProject(folder, true));
    QCOMPARE(errors.count(), 1);
    QVERIFY(QFileInfo(QDir(state).filePath("project.json")).isFile());
    QCOMPARE(controller.unavailableProjects().size(), 1);

    const auto stranger =
        ProjectStore::create(workspace.filePath("stranger"), "stranger", error);
    QVERIFY(stranger.has_value());
    QVERIFY(!controller.removeProject(stranger->Directory, true));
    QVERIFY(QFileInfo(ProjectStore::stateDirectory(*stranger)).isDir());

    // Once the other Harness lets go, the same request deletes them.
    QVERIFY(holder->prepareClose());
    holder.reset();
    QVERIFY(controller.removeProject(folder, true));
    QCOMPARE(errors.count(), 1);
    QVERIFY(!QFileInfo::exists(state));
    QCOMPARE(controller.unavailableProjects().size(), 0);
    QVERIFY(controller.prepareClose());
  }

  void sharedMemoryFollowsToggleWithoutCopyingConversations() {
    QTemporaryDir workspace;
    QString error;
    auto first =
        ProjectStore::create(workspace.filePath("first"), "first", error);
    auto second =
        ProjectStore::create(workspace.filePath("second"), "second", error);
    QVERIFY(first && second);
    QFile binary(workspace.filePath("shared.bin"));
    QVERIFY(binary.open(QIODevice::WriteOnly));
    binary.write("shared identity");
    binary.close();
    const auto fingerprint = ProjectStore::fingerprint(binary.fileName());
    QVERIFY(ProjectStore::addObject(*first, fingerprint, error));
    QVERIFY(ProjectStore::addObject(*second, fingerprint, error));
    QVERIFY(ProjectStore::appendMemory(*first, first->Objects[0],
                                       "source finding", error));
    HarnessController controller(workspace.filePath("global"));
    QVERIFY(controller.initialize(error));
    QVERIFY(controller.openProject(first->Directory));
    controller.setDraft("private conversation");
    QVERIFY(controller.saveRequest(""));
    QVERIFY(controller.openProject(second->Directory));
    controller.selectObject(second->Objects[0].Id);
    QCOMPARE(controller.sharedMemory().size(), 0);
    QVERIFY(controller.updateSettings(true, false, ""));
    QCOMPARE(controller.sharedMemory().size(), 1);
    QCOMPARE(controller.memory().size(), 0);
    QCOMPARE(controller.messages().size(), 0);
    QVERIFY(controller.updateSettings(false, false, ""));
    QCOMPARE(controller.sharedMemory().size(), 0);
    QJsonArray original;
    QVERIFY(
        ProjectStore::readMemory(*first, first->Objects[0], original, error));
    QCOMPARE(original.size(), 1);
  }

  void projectReopensAndRelocates() {
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    QString error;
    const auto original = ProjectStore::create(workspace.filePath("研究项目 A"),
                                               "API 研究", error);
    QVERIFY2(original.has_value(), qPrintable(error));
    auto project = *original;
    QFile binary(QDir(project.Directory).filePath("测试 object.bin"));
    QVERIFY(binary.open(QIODevice::WriteOnly));
    binary.write("stable binary bytes");
    binary.close();
    QVERIFY(ProjectStore::addObject(
        project, ProjectStore::fingerprint(binary.fileName()), error));
    auto reopened = ProjectStore::open(project.Directory, error);
    QVERIFY2(reopened.has_value(), qPrintable(error));
    QCOMPARE(reopened->Objects.size(), 1);
    QCOMPARE(reopened->Id, project.Id);
    QVERIFY(!ProjectStore::create(project.Directory, "overwrite", error));
    const QString moved = workspace.filePath("搬迁后的目录");
    QVERIFY(QDir().rename(project.Directory, moved));
    reopened = ProjectStore::open(moved, error);
    QVERIFY2(reopened.has_value(), qPrintable(error));
    QCOMPARE(reopened->Objects[0].Path,
             QDir(moved).absoluteFilePath("测试 object.bin"));
    QCOMPARE(reopened->Objects[0].Sha256, project.Objects[0].Sha256);
  }

  void memoryIsIsolatedPortableAndDeduplicated() {
    QTemporaryDir workspace;
    QString error;
    auto first =
        ProjectStore::create(workspace.filePath("first"), "first", error);
    auto second =
        ProjectStore::create(workspace.filePath("second"), "second", error);
    QVERIFY(first && second);
    QFile binary(workspace.filePath("same.dll"));
    QVERIFY(binary.open(QIODevice::WriteOnly));
    binary.write("one binary, two independent contexts");
    binary.close();
    const auto fingerprint = ProjectStore::fingerprint(binary.fileName());
    QVERIFY(ProjectStore::addObject(*first, fingerprint, error));
    QVERIFY(ProjectStore::addObject(*second, fingerprint, error));
    QVERIFY(first->Objects[0].Id != second->Objects[0].Id);
    QVERIFY(ProjectStore::appendMemory(*first, first->Objects[0],
                                       "Evidence: manual note.", error));
    QJsonArray records;
    QVERIFY(
        ProjectStore::readMemory(*second, second->Objects[0], records, error));
    QCOMPARE(records.size(), 0);
    const QString package = workspace.filePath("记忆.ndmemory.json");
    QVERIFY(
        ProjectStore::exportMemory(*first, first->Objects[0], package, error));
    QVERIFY(ProjectStore::importMemory(*second, second->Objects[0], package,
                                       error));
    QVERIFY(ProjectStore::importMemory(*second, second->Objects[0], package,
                                       error));
    QVERIFY(
        ProjectStore::readMemory(*second, second->Objects[0], records, error));
    QCOMPARE(records.size(), 1);
    QCOMPARE(records[0].toObject().value("originProjectId").toString(),
             first->Id);

    QJsonObject conflicting;
    QVERIFY(ProjectStore::readJson(package, conflicting, error));
    auto changed = conflicting["records"].toArray();
    auto record = changed[0].toObject();
    record["text"] = "Conflicting claim under the same provenance ID";
    changed[0] = record;
    conflicting["records"] = changed;
    QVERIFY(ProjectStore::writeJson(package, conflicting, error));
    QVERIFY(!ProjectStore::importMemory(*second, second->Objects[0], package,
                                        error));
    QJsonArray after;
    QVERIFY(
        ProjectStore::readMemory(*second, second->Objects[0], after, error));
    QCOMPARE(after, records);
    conflicting["sha256"] = QString(64, '0');
    QVERIFY(ProjectStore::writeJson(package, conflicting, error));
    QVERIFY(!ProjectStore::importMemory(*second, second->Objects[0], package,
                                        error));
    QVERIFY(
        ProjectStore::readMemory(*second, second->Objects[0], after, error));
    QCOMPARE(after, records);
  }

  void malformedProjectIsRejectedWithoutRewrite() {
    QTemporaryDir workspace;
    QString error;
    auto project =
        ProjectStore::create(workspace.filePath("project"), "project", error);
    QVERIFY(project.has_value());
    const QString path =
        QDir(ProjectStore::stateDirectory(*project)).filePath("project.json");
    QJsonObject invalid;
    QVERIFY(ProjectStore::readJson(path, invalid, error));
    invalid["id"] = "../../outside";
    QVERIFY(ProjectStore::writeJson(path, invalid, error));
    QVERIFY(!ProjectStore::open(project->Directory, error));
    QJsonObject after;
    QVERIFY(ProjectStore::readJson(path, after, error));
    QCOMPARE(after, invalid);
  }
};

QTEST_GUILESS_MAIN(ProjectStoreTests)
#include "ProjectStoreTests.moc"
