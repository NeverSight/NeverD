//===- BackupGuiTests.cpp - Tool Center backup round trips ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Drive the shipped window and its own workspace subprocess. Only the
/// surrounding fixture changes devices or takes away a native credential.
//===----------------------------------------------------------------------===//


#include <QDir>
#include <QDirListing>
#include <QFile>
#include <QFileInfo>
#include <QGenericPlugin>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QJSValue>
#include <QProcess>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryFile>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>
#include <QtTest>

namespace {
enum class PickerMode { Save, Open, Folder };

QByteArray readFile(const QString &path) {
  QFile file(path);
  QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.errorString()));
  return file.readAll();
}

QMap<QString, QByteArray> snapshots(const QString &store) {
  QMap<QString, QByteArray> result;
  for (const auto &file :
       QDirListing(store, {"*.json"}, QDirListing::IteratorFlag::Recursive))
    result.insert(QDir(store).relativeFilePath(file.filePath()),
                  readFile(file.filePath()));
  return result;
}

class BackupGuiTests : public QObject {
  Q_OBJECT
public:
  explicit BackupGuiTests(const QString &test) : Test(test) {
    qApp->installEventFilter(this);
  }

private:
  const QString Test;
  QQuickWindow *Window = nullptr;
  QObject *Dialog = nullptr;

  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::Expose &&
        object->objectName() == "harnessWindow") {
      qApp->removeEventFilter(this);
      Window = qobject_cast<QQuickWindow *>(object);
      QTimer::singleShot(0, Window, [this] {
        const auto status =
            QTest::qExec(this, QStringList{"neverd-harness-gui", Test, "-v2",
                                           "-o", "result.txt,txt"});
        QCoreApplication::exit(status);
      });
    }
    return false;
  }

  const QString Root = QDir::currentPath();
  const QString Home = Root + "/Harness home";
  const QString Store = Home + "/client-backups";
  const QString Codex = Root + "/config.toml";
  const QString Claude = Root + "/.claude.json";
  const QString Omp = Root + "/omp/mcp.json";
  const QString Peer = qEnvironmentVariable("NEVERD_TEST_PEER");
  // Both '#' and a literal percent escape must survive the URL round trip.
  const QString OriginalKey =
      Root + QString::fromUtf16(u"/vault-\u4e2d\u6587 #1 %23 + & [A].ndkey");

  QQuickItem *visible(const QString &name) const {
    QList<QQuickItem *> items{Window->contentItem()};
    while (!items.isEmpty()) {
      auto *item = items.takeLast();
      if (!item->isVisible())
        continue;
      if (item->objectName() == name)
        return item;
      items.append(item->childItems());
    }
    return nullptr;
  }

  QQuickItem *control(const QString &name) const {
    QTRY_VERIFY2(visible(name) && visible(name)->width() > 0, qPrintable(name));
    return visible(name);
  }

  void click(const QString &name) {
    // A page switch can populate the repeater before the outer layouts
    // have positioned its rows on Cocoa. Hit the rendered frame.
    QSignalSpy frames(Window, &QQuickWindow::frameSwapped);
    Window->update();
    QTRY_VERIFY2(!frames.isEmpty(), qPrintable(name));
    auto *item = control(name);
    QVERIFY2(item->isEnabled(), qPrintable(name));
    const auto center = [&] {
      return item->mapToScene(item->boundingRect().center());
    };
    // A visible delegate may still be below the scroll view. Use a
    // pixel wheel event, not a direct call to the button or its handler.
    for (auto *view = item->parentItem(); view; view = view->parentItem()) {
      if (!view->clip())
        continue;
      const auto y = [&] { return view->mapFromScene(center()).y(); };
      if (y() >= 0 && y() < view->height())
        continue;
      const auto point = view->mapToScene(view->boundingRect().center());
      QWheelEvent wheel(point, Window->mapToGlobal(point),
                        {0, qRound(view->height() / 2 - y())}, {}, Qt::NoButton,
                        Qt::NoModifier, Qt::ScrollUpdate, false);
      QCoreApplication::sendEvent(Window, &wheel);
      QTRY_VERIFY2(y() >= 0 && y() < view->height(), qPrintable(name));
    }
    QVERIFY2(QRectF(QPointF(), Window->size()).contains(center()),
             qPrintable(name));
    const auto point = center().toPoint();
    QTest::mousePress(Window, Qt::LeftButton, {}, point);
    const auto pressed = item->property("pressed");
    QTest::mouseRelease(Window, Qt::LeftButton, {}, point);
    QVERIFY2(!pressed.isValid() || pressed.toBool(), qPrintable(name));
    QCoreApplication::processEvents();
    const auto problem = Dialog->property("problem").toString();
    QVERIFY2(problem.isEmpty(), qPrintable(name + ": " + problem));
  }

  void enter(const QString &name, const QString &path) {
    click(name);
    auto *field = control(name);
    QTRY_VERIFY(field->hasActiveFocus());
    // Commit a path as input, including spaces and non-ASCII characters.
    // No system clipboard, file dialog history, or binding replacement.
    QInputMethodEvent input;
    const auto typed = QDir::toNativeSeparators(path);
    input.setCommitString(typed);
    QCoreApplication::sendEvent(Window->activeFocusItem(), &input);
    QCOMPARE(field->property("text").toString(), typed);
  }

  void confirm(const QString &expected) {
    auto *client =
        qmlContext(Window)->contextProperty("controller").value<QObject *>();
    QSignalSpy result(client,
                      SIGNAL(backupEncryptionFinished(int, QVariantMap)));
    QVERIFY(result.isValid());
    click("confirmEncryption");
    QTRY_COMPARE_WITH_TIMEOUT(result.size(), 1, 15000);
    const auto reply = result.first().last().toMap();
    QCOMPARE(reply.value("registration").toString(), expected);
    if (expected == "import-preview") {
      QCOMPARE(reply.value("available").toInt(), 2);
      QCOMPARE(reply.value("rows").toList().size(), 3);
      for (const auto &row : reply.value("rows").toList()) {
        const auto title = row.toMap().value("title").toString();
        auto *label = control("backupImport-" + title);
        const auto detail =
            title == "Claude Code"
                ? QCoreApplication::translate(
                      "BackupKeys",
                      "Skipped: local history or unavailable profile")
                : QCoreApplication::translate("BackupKeys",
                                              "Versions to import: %1")
                      .arg(2);
        QVERIFY(label->property("text").toString().endsWith(detail));
      }
      QVERIFY(control("confirmEncryption")->isEnabled());
    } else {
      const auto notice =
          control("backupBatchNotice")->property("text").toString();
      QVERIFY(!notice.isEmpty());
      if (expected == "key-blocked")
        QCOMPARE(notice,
                 QCoreApplication::translate(
                     "BackupOverview",
                     "Operation blocked. Check the key, backup folder "
                     "and permissions. Use a new destination when saving."));
      QVERIFY(!visible("confirmEncryption"));
    }
  }

  void action(int index) {
    click("manageBackupKeys");
    auto *picker = control("backupKeyAction");
    QTRY_VERIFY(picker->hasActiveFocus());
    QCOMPARE(picker->property("currentIndex").toInt(), 0);
    for (int i = 0; i < index; ++i)
      QTest::keyClick(Window, Qt::Key_Down);
    QCOMPARE(picker->property("currentIndex").toInt(), index);
    QVERIFY(!control("confirmEncryption")->isEnabled());
  }

  void choose(int index, const QString &key, const QString &folder = {}) {
    action(index);
    if (!folder.isEmpty())
      enter("backupFolderPath", folder);
    if (!key.isEmpty())
      enter("backupKeyPath", key);
    QVERIFY(control("confirmEncryption")->isEnabled());
  }

  void browse(PickerMode kind, const QString &path,
              const QByteArray &collision = {}) {
    const bool folder = kind == PickerMode::Folder;
    const auto button = folder ? "chooseBackupFolder" : "chooseBackupKey";
    auto *field = control(folder ? "backupFolderPath" : "backupKeyPath");
    auto *picker = Dialog->findChild<QObject *>(folder ? "backupFolderDialog"
                                                       : "backupKeyDialog");
    QVERIFY(picker);
    QVERIFY(field->property("text").toString().isEmpty());
    QVERIFY(!control("confirmEncryption")->isEnabled());

    // Start inside the disposable fixture. Never assign the selection,
    // call a QML handler or put the desired path in the form.
    QVERIFY(picker->setProperty(
        "currentFolder", QUrl::fromLocalFile(QFileInfo(path).absolutePath())));
    QSignalSpy accepted(picker, SIGNAL(accepted()));
    QSignalSpy rejected(picker, SIGNAL(rejected()));
    QVERIFY(accepted.isValid() && rejected.isValid());
    click(button);
    QTRY_VERIFY(picker->property("visible").toBool());
    enter("pickerName", QFileInfo(path).fileName());
    click("pickerAccept");
    QTRY_COMPARE_WITH_TIMEOUT(accepted.size(), 1, 10000);
    QCOMPARE(rejected.size(), 0);
    QTRY_VERIFY(!picker->property("visible").toBool());
    QCOMPARE(QDir::fromNativeSeparators(field->property("text").toString()),
             path);
    if (kind == PickerMode::Save)
      QVERIFY(!QFileInfo::exists(path));

    // Another writer can claim the selected name before Apply. Reopen
    // Save on that existing file, but never agree to replace it.
    if (!collision.isEmpty()) {
      QVERIFY(kind == PickerMode::Save);
      QFile existing(path);
      QVERIFY(existing.open(QIODevice::NewOnly | QIODevice::WriteOnly));
      QCOMPARE(existing.write(collision), collision.size());
      existing.close();
    }

    // Cancelling a reopened in-window dialog must retain the earlier
    // choice and must not issue a second acceptance.
    const bool ready = control("confirmEncryption")->isEnabled();
    click(button);
    QTRY_VERIFY(picker->property("visible").toBool());
    if (!collision.isEmpty()) {
      enter("pickerName", QFileInfo(path).fileName());
      click("pickerAccept");
      click("pickerDecline");
    }
    click("pickerCancel");
    QTRY_COMPARE_WITH_TIMEOUT(rejected.size(), 1, 10000);
    QCOMPARE(accepted.size(), 1);
    QTRY_VERIFY(!picker->property("visible").toBool());
    QCOMPARE(QDir::fromNativeSeparators(field->property("text").toString()),
             path);
    QCOMPARE(control("confirmEncryption")->isEnabled(), ready);
    const auto mode = folder                     ? "folder"
                      : kind == PickerMode::Open ? "open"
                                                 : "save";
    qInfo().noquote() << "Harness picker:" << QGuiApplication::platformName()
                      << mode << "accept + cancel";
  }

  void createHistories() {
    for (const auto &suffix : QStringList{"Codex", "Claude", "omp"}) {
      click("connect" + suffix);
      click("disconnect" + suffix);
      QVERIFY(control("connect" + suffix)->isEnabled());
    }
    QCOMPARE(readFile(Codex), "# original-secret\n");
    QCOMPARE(snapshots(Store).size(), 6);
    click("backupOverview");
    click("encryptBackups");
    click("toolCenterBack");
    QVERIFY(!QFileInfo::exists(Store + "/protection"));
  }

  void encrypt() {
    click("encryptBackups");
    confirm("encrypted");
    QVERIFY(QFileInfo::exists(Store + "/protection"));
    QVERIFY(control("manageBackupKeys")->isEnabled());
  }

  QMap<QString, QByteArray> liveSettings() const {
    QMap<QString, QByteArray> files;
    for (const auto &path : {Codex, Claude, Omp})
      if (QFileInfo::exists(path))
        files.insert(path, readFile(path));
    return files;
  }

  void expectBlocked() {
    const auto marker = readFile(Store + "/protection");
    const auto before = snapshots(Store);
    const auto settings = liveSettings();
    confirm("key-blocked");
    QVERIFY(readFile(Store + "/protection") == marker);
    QVERIFY(snapshots(Store) == before);
    QVERIFY(liveSettings() == settings);
  }

  void checkOverwrite(int index, const QByteArray &original) {
    // Only approve a replacement prompt for the key just issued by this run.
    const auto path = Root + "/fixture.ndkey";
    const QFileInfo file(path);
    QVERIFY(file.isFile() && !file.isSymLink() && readFile(path) == original);
    const auto marker = readFile(Store + "/protection");
    const auto before = snapshots(Store);
    const auto settings = liveSettings();
    const auto unchanged = [&] {
      QVERIFY(readFile(path) == original);
      QVERIFY(readFile(Store + "/protection") == marker);
      QVERIFY(snapshots(Store) == before);
      QVERIFY(liveSettings() == settings);
    };

    action(index);
    auto *field = control("backupKeyPath");
    auto *picker = Dialog->findChild<QObject *>("backupKeyDialog");
    QVERIFY(picker &&
            picker->setProperty("currentFolder", QUrl::fromLocalFile(Root)));
    QSignalSpy accepted(picker, SIGNAL(accepted()));
    QSignalSpy rejected(picker, SIGNAL(rejected()));
    QVERIFY(accepted.isValid() && rejected.isValid());
    click("chooseBackupKey");
    QTRY_VERIFY(picker->property("visible").toBool());
    enter("pickerName", file.fileName());
    click("pickerAccept");
    click("pickerDecline");
    // Declining the question returns to Save; it doesn't cancel Save itself.
    QVERIFY(picker->property("visible").toBool());
    QCOMPARE(accepted.size(), 0);
    QCOMPARE(rejected.size(), 0);
    QVERIFY(field->property("text").toString().isEmpty());
    QVERIFY(!control("confirmEncryption")->isEnabled());
    unchanged();
    click("pickerCancel");
    QTRY_COMPARE(rejected.size(), 1);
    QTRY_VERIFY(!picker->property("visible").toBool());
    QCOMPARE(accepted.size(), 0);
    QVERIFY(!control("confirmEncryption")->isEnabled());
    unchanged();
    const auto operation = index == 0 ? "create" : "rotate";
    qInfo() << "Picker case:" << operation << "cancelled overwrite";

    click("chooseBackupKey");
    QTRY_VERIFY(picker->property("visible").toBool());
    enter("pickerName", file.fileName());
    click("pickerAccept");
    click("pickerConfirm");
    QTRY_COMPARE_WITH_TIMEOUT(accepted.size(), 1, 10000);
    QTRY_VERIFY(!picker->property("visible").toBool());
    QCOMPARE(rejected.size(), 1);
    QCOMPARE(QDir::fromNativeSeparators(field->property("text").toString()),
             path);
    QVERIFY(control("confirmEncryption")->isEnabled());
    unchanged();
    confirm("key-blocked");
    unchanged();
    qInfo() << "Picker case:" << operation
            << "confirmed overwrite, Apply blocked";
  }

  void denyKeyWrite(const QString &folder) {
    // Revoke permission after Save so the OS can't reject the choice
    // before the workspace sees it. Only touch this new, empty fixture.
#ifdef Q_OS_WIN
    // Windows' read-only attribute on a directory doesn't prevent writes.
    const auto acl = [&](const QString &action, const QString &rights) {
      return QProcess::execute(
          qEnvironmentVariable("SystemRoot") + "/System32/icacls.exe",
          {QDir::toNativeSeparators(folder), action, "*S-1-1-0" + rights});
    };
    QCOMPARE(acl("/deny", ":(WD,AD)"), 0);
    const auto restore = qScopeGuard([&] { acl("/remove:d", {}); });
#else
    const auto original = QFile::permissions(folder);
    QVERIFY(QFile::setPermissions(folder, QFile::ReadOwner | QFile::ExeOwner));
    const auto restore =
        qScopeGuard([&] { QFile::setPermissions(folder, original); });
#endif
    // Probe the same operation as BackupCipher, not mkdir or an attribute.
    QTemporaryFile probe(folder + "/probe-XXXXXX");
    QVERIFY(!probe.open());
    expectBlocked();
    QVERIFY(QDir(folder).exists());
    QVERIFY(QDir(folder).isEmpty(QDir::AllEntries | QDir::Hidden |
                                 QDir::NoDotAndDotDot));
  }

  void recover(const QString &wrong, const QString &right) {
    click("backupOverview");
    QVERIFY(!control("encryptBackups")->isEnabled());
    const auto before = snapshots(Store);
    const auto key = readFile(wrong);
    action(0);
    browse(PickerMode::Open, wrong);
    expectBlocked();
    QVERIFY(readFile(wrong) == key);
    QVERIFY(!control("encryptBackups")->isEnabled());
    qInfo() << "Picker case: wrong key refused, still locked";
    action(0);
    browse(PickerMode::Open, right);
    confirm("key-recovered");
    QVERIFY(control("encryptBackups")->isEnabled());
    QVERIFY(snapshots(Store) == before);
  }

private slots:
  void initTestCase() {
    QVERIFY(QCoreApplication::arguments().contains("--data-dir=" + Home));
    if (Test != "automaticBackup") {
#ifdef Q_OS_MACOS
      QCOMPARE(QGuiApplication::platformName(), "cocoa");
#elif defined(Q_OS_WIN)
      QCOMPARE(QGuiApplication::platformName(), "windows");
#else
      QCOMPARE(QGuiApplication::platformName(), "xcb");
#endif
    }
    QVERIFY(QTest::qWaitForWindowExposed(Window));
    Window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(Window));
    QVERIFY(!Window->grabWindow().isNull());
    Dialog = Window->findChild<QObject *>("toolCenter");
    QVERIFY(Dialog);
    click("externalClients");
    const auto rows = Dialog->property("clients");
    const auto clients = rows.metaType() == QMetaType::fromType<QJSValue>()
                             ? rows.value<QJSValue>().toVariant().toList()
                             : rows.toList();
    QMap<QString, QString> paths;
    for (const auto &row : clients)
      paths.insert(row.toMap().value("id").toString(),
                   row.toMap().value("path").toString());
    QCOMPARE(paths.value("codex"), Codex);
    QCOMPARE(paths.value("claude-code"), Claude);
    QCOMPARE(paths.value("omp"), Omp);
  }

  void automaticBackup() {
    // Check the production QML resources and the real, nested Browse
    // button even in offline CTest. Pick only a filename; don't add a
    // source or run it. Escape should close the picker, not the form.
    click("toolCenterBack");
    click("addProcessPlugin");
    const auto name = QString::fromUtf16(u"notes #1 %23 \u4e2d\u6587.json");
    QFile example(Root + "/" + name);
    QVERIFY(example.open(QIODevice::NewOnly | QIODevice::WriteOnly));
    example.close();
    auto *picker = Dialog->findChild<QObject *>("toolFileDialog");
    QVERIFY(picker);
    QVERIFY(picker->setProperty("currentFolder", QUrl::fromLocalFile(Root)));
    click("browseTool");
    QCOMPARE(control("pickerName")->window(), Window);
    enter("pickerName", name);
    click("pickerAccept");
    const auto chosen = [&] {
      return QDir::fromNativeSeparators(
          control("toolPath")->property("text").toString());
    };
    QTRY_COMPARE(chosen(), example.fileName());
    click("browseTool");
    QTRY_VERIFY(visible("pickerName"));
    QTest::keyClick(Window, Qt::Key_Escape);
    QTRY_VERIFY(!visible("pickerName"));
    QVERIFY(visible("toolPath"));
    QCOMPARE(chosen(), example.fileName());
    click("toolCenterBack");
    click("externalClients");
    createHistories();
    click("toolCenterBack");
    click("restoreCodex");
    QCOMPARE(control("backupVersion")->property("count").toInt(), 2);
    QVERIFY(control("restoreDiff")
                ->property("text")
                .toString()
                .contains("+ [mcp_servers.neverd]"));
    click("toolCenterBack");
    QCOMPARE(readFile(Codex), "# original-secret\n");
    click("restoreCodex");
    click("confirmRestore");
    QVERIFY(control("disconnectCodex")->isEnabled());
    QVERIFY(readFile(Codex).startsWith("# original-secret\n"));
    QCOMPARE(snapshots(Store).size(), 7);
  }

  void pickerEdgeCases() {
    createHistories();
    encrypt();
    const auto settings = liveSettings();
    const auto before = snapshots(Store);

    const auto folder = Root + "/key destination";
    QVERIFY(QDir().mkdir(folder));
    const auto collision = folder + "/collision.ndkey";
    action(0);
    browse(PickerMode::Save, collision);
    denyKeyWrite(folder);
    qInfo() << "Picker case: unwritable folder, no partial key";

    // The exclusive create in browse also verifies write access was restored.
    const QByteArray sentinel("existing file\n");
    action(0);
    browse(PickerMode::Save, collision, sentinel);
    QVERIFY(readFile(collision) == sentinel);
    expectBlocked();
    QVERIFY(readFile(collision) == sentinel);
    qInfo() << "Picker case: file appeared before Apply, not overwritten";

    const auto key = Root + "/spare.ndkey";
    choose(0, key);
    confirm("key-created");
    const auto original = readFile(key);
    const auto entries = QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot;
    const auto occupied = Root + "/occupied";
    const auto destination = occupied + "/client-backups";
    QVERIFY(QDir().mkpath(destination));
    const auto saved = destination + "/keep.ndkey";
    QVERIFY(QFile::copy(collision, saved));
    action(2);
    browse(PickerMode::Folder, occupied);
    expectBlocked();
    QCOMPARE(QDir(occupied).entryList(entries), QStringList{"client-backups"});
    QCOMPARE(QDir(destination).entryList(entries), QStringList{"keep.ndkey"});
    QVERIFY(readFile(saved) == sentinel);
    qInfo() << "Picker case: existing export left intact";

    QVERIFY(readFile(key) == original);
    QVERIFY(snapshots(Store) == before);
    QVERIFY(liveSettings() == settings);
  }

  void enrollAndRotate() {
    createHistories();
    encrypt();
    const auto before = snapshots(Store);
    QCOMPARE(before.size(), 6);
    const auto &old = OriginalKey;
    action(0);
    browse(PickerMode::Save, old);
    confirm("key-created");
    const auto original = readFile(old);
    QVERIFY(original.startsWith("NDK1:"));
    qInfo() << "Picker case: Chinese, spaces and literal URL punctuation";
    choose(1, old);
    expectBlocked();
    QVERIFY(readFile(old) == original);
    QVERIFY(snapshots(Store) == before);
    choose(1, Root + "/fixture.ndkey");
    confirm("rotated");
    const auto rotated = snapshots(Store);
    QCOMPARE(rotated.keys(), before.keys());
    for (auto it = rotated.cbegin(); it != rotated.cend(); ++it) {
      QVERIFY(before.value(it.key()).startsWith("NDB2:"));
      QVERIFY(it.value().startsWith("NDB2:"));
      QVERIFY(it.value() != before.value(it.key()));
    }
    const auto next = readFile(Root + "/fixture.ndkey");
    QVERIFY(next.startsWith("NDK1:") && next != original);
    // This same key must still recover the store after the credential is lost.
    checkOverwrite(0, next);
    checkOverwrite(1, next);
    QCOMPARE(readFile(Codex), "# original-secret\n");
  }

  void recoverAndExport() {
    recover(OriginalKey, Root + "/fixture.ndkey");
    const auto parent = Root + "/" + QString(75, 'a') + "/" + QString(76, 'b') +
                        "/transfer-" + QString(112, 'w');
    QVERIFY(parent.size() > 300);
    QVERIFY(QDir().mkpath(parent));
    action(2);
    browse(PickerMode::Folder, parent);
    confirm("exported");
    const auto exported = parent + "/client-backups";
    QCOMPARE(snapshots(exported).size(), 6);
    QVERIFY(snapshots(exported) == snapshots(Store));
    QVERIFY(QFileInfo::exists(exported + "/protection"));
    QVERIFY(!QFileInfo::exists(exported + "/credentials"));
    for (const auto &file :
         QDirListing(exported, QDirListing::IteratorFlag::Recursive))
      QVERIFY(!file.fileName().endsWith(".ndkey"));
    qInfo() << "Picker case: long export path, characters:" << parent.size();
    // Stage only this verified export for the existing peer exchange.
    QVERIFY(QDir().rename(exported, Root + "/client-backups"));
  }

  void importPeer() {
    click("connectClaude");
    const auto existing = readFile(Claude);
    click("backupOverview");
    encrypt();
    const auto local = Root + "/local.ndkey";
    choose(0, local);
    confirm("key-created");
    const auto before = snapshots(Store);
    QCOMPARE(before.size(), 1);
    const auto source = Peer + "/client-backups";
    choose(3, local, source);
    confirm("key-blocked");
    choose(3, Peer + "/fixture.ndkey", source);
    confirm("import-preview");
    QVERIFY(snapshots(Store) == before);
    click("toolCenterBack");
    QVERIFY(snapshots(Store) == before);
    action(3);
    browse(PickerMode::Folder, source);
    browse(PickerMode::Open, Peer + "/fixture.ndkey");
    confirm("import-preview");
    confirm("imported");
    const auto after = snapshots(Store);
    QCOMPARE(after.size(), 7);
    QVERIFY(after.value(before.firstKey()) == before.first());
    for (const auto &record : after)
      QVERIFY(record.startsWith("NDB2:"));
    QCOMPARE(readFile(Claude), existing);
    QCOMPARE(readFile(Codex), "# local-only\n");
    QVERIFY(!QFileInfo::exists(Omp));
  }

  void recoverAndRestore() {
    const auto existing = readFile(Claude);
    recover(Peer + "/fixture.ndkey", Root + "/local.ndkey");
    click("selectBackup-codex");
    click("selectBackup-omp");
    click("previewRestore");
    for (const auto &id : QStringList{"codex", "omp"})
      QVERIFY(
          !control("batchDiff-" + id)->property("text").toString().isEmpty());
    QCOMPARE(readFile(Codex), "# local-only\n");
    QVERIFY(!QFileInfo::exists(Omp));
    // An edit after review invalidates only this row. The other client
    // must still restore, and a second review must preserve the new edit.
    QFile file(Codex);
    QVERIFY(file.open(QIODevice::Append));
    const QByteArray later("# edited after preview\n");
    QCOMPARE(file.write(later), later.size());
    file.close();
    const auto edited = readFile(Codex);
    click("confirmBackupBatch");
    QVERIFY(control("backupBatchNotice"));
    QCOMPARE(readFile(Codex), edited);
    QVERIFY(readFile(Omp).contains(Home.toUtf8()));
    click("selectBackup-codex");
    click("previewRestore");
    QVERIFY(control("batchDiff-codex"));
    click("confirmBackupBatch");
    QVERIFY(readFile(Codex).startsWith(edited));
    click("toolCenterBack");
    for (const auto &suffix : QStringList{"Codex", "omp"})
      QVERIFY(control("disconnect" + suffix)->isEnabled());
    QVERIFY(readFile(Codex).startsWith("# local-only\n"));
    QVERIFY(!readFile(Codex).contains("original-secret"));
    for (const auto &path : {Codex, Omp})
      QVERIFY(readFile(path).contains(Home.toUtf8()));
    QCOMPARE(readFile(Claude), existing);
  }
};
} // namespace

// A test-only Qt generic plugin: no automation switches, credential overrides
// or test dependencies in the installed desktop executable.
class BackupGuiPlugin final : public QGenericPlugin {
  Q_OBJECT
  Q_PLUGIN_METADATA(IID QGenericPluginFactoryInterface_iid FILE
                    "BackupGuiPlugin.json")
public:
  QObject *create(const QString &, const QString &test) override {
    if (test != "automaticBackup" &&
        (qgetenv("RUNNER_ENVIRONMENT") != "github-hosted" ||
         qgetenv("GITHUB_ACTIONS") != "true"))
      return nullptr;
    return new BackupGuiTests(test);
  }
};

#include "BackupGuiTests.moc"
