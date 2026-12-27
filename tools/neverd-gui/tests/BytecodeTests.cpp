//===- BytecodeTests.cpp - VM documents in the workbench ------------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The real worker and the regular workbench docks, without a recovery dialog.
//===----------------------------------------------------------------------===//

#include "BytecodeView.h"
#include "CodeView.h"
#include "Docking.h"
#include "InputFormat.h"
#include "Language.h"
#include "ListingView.h"
#include "MainWindow.h"
#include "OutputWindow.h"
#include "QuickStartDialog.h"
#include "SettingsKeys.h"
#include "Theme.h"
#include "WindowFrame.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include "neverd/analysis/PythonVersions.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <cmath>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>

using namespace neverd::gui;

namespace {
QByteArray fixture(const QString &manifest, const QString &key) {
  QFile file(QStringLiteral(TEST_MANIFESTS "/") + manifest + ".json");
  if (!file.open(QIODevice::ReadOnly))
    return {};
  const auto entries =
      QJsonDocument::fromJson(file.readAll()).object()["fixtures"].toArray();
  for (const auto &entry : entries) {
    const auto item = entry.toObject();
    if (item["id"] == key || item["name"] == key)
      return QByteArray::fromBase64(
          item[item.contains("bytes") ? "bytes" : "data"]
              .toString()
              .toLatin1());
  }
  return {};
}

QuickStartDialog *visibleQuickStart() {
  for (auto *window : QApplication::topLevelWidgets())
    if (auto *dialog = qobject_cast<QuickStartDialog *>(window);
        dialog && dialog->isVisible())
      return dialog;
  return nullptr;
}

struct Workbench {
  QTemporaryDir dir;
  Session session{QString::fromLocal8Bit(TEST_WORKER)};
  McpConnectionManager mcp;
  GuiSessionBroker broker;
  MainWindow window{session, mcp, broker};

  explicit Workbench(bool visible = true) {
    window.setLayoutPath(dir.filePath("layout.json"));
    window.resize(1400, 900);
    window.setAsksForDebugInfo(false);
    if (!visible)
      return;
    window.initializeLayout();
    window.show();
  }

  QString write(const QString &name, const QByteArray &data) {
    QFile file(dir.filePath(name));
    if (data.isEmpty() || !file.open(QIODevice::WriteOnly) ||
        file.write(data) != data.size())
      return {};
    return file.fileName();
  }

  void capture(const QString &name) {
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (folder.isEmpty())
      return;
    QTest::qWait(120);
    QVERIFY(window.grab().save(QDir(folder).filePath(name + ".png")));
  }

  QAction *action(ActionId id) { return window.actions().action(id); }

  KDDockWidgets::QtWidgets::DockWidget *dock(const QString &name) {
    for (auto *item :
         window.findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
      if (item->uniqueName() == name)
        return item;
    return nullptr;
  }

  CodeText *source() {
    for (auto *code : window.findChildren<CodeView *>())
      if (code->isVisible() && code->text()->complete())
        return code->text();
    return nullptr;
  }

  ListingView *listing() {
    for (auto *listing : window.findChildren<ListingView *>())
      if (listing->isVisible())
        return listing;
    return nullptr;
  }
};

bool dropFile(QWidget *target, const QString &path) {
  QMimeData mime;
  mime.setUrls({QUrl::fromLocalFile(path)});
  QDragEnterEvent enter(QPointF(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                        Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(target, &enter);
  if (!enter.isAccepted() || enter.dropAction() != Qt::CopyAction)
    return false;
  QDragMoveEvent move(QPointF(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                      Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(target, &move);
  if (!move.isAccepted() || move.dropAction() != Qt::CopyAction)
    return false;
  QDropEvent drop(QPointF(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                  Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(target, &drop);
  return drop.isAccepted() && drop.dropAction() == Qt::CopyAction;
}

} // namespace

class BytecodeTests final : public QObject {
  Q_OBJECT
  QTemporaryDir settingsDir;

private slots:
  void initTestCase() {
    QVERIFY(settingsDir.isValid());
    QCoreApplication::setOrganizationName("NeverDTests");
    QCoreApplication::setApplicationName("BytecodeTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       settingsDir.path());
    QSettings().setValue(settings::OpenInNewInstance, false);
    QSettings().setValue(settings::AutoSignatures, false);
    WindowFrame::frameDialogs(*qApp);
    Theme::instance().apply();
    configureDocking();
  }

  void noRecoveryItemsInFileMenu() {
    Workbench bench;
    auto *file = bench.window.actions().menu("File");
    QVERIFY(file);
    bench.action(ActionId::OptionsPalette)->trigger();
    auto *palette = bench.window.findChild<QDialog *>("commandPalette");
    QVERIFY(palette && palette->isVisible());
    auto *commands = palette->findChild<QListWidget *>();
    QVERIFY(commands);
    QSet<QString> available;
    for (int i = 0; i < commands->count(); ++i)
      available.insert(commands->item(i)->data(Qt::UserRole).toString());
    for (const auto id : {ActionId::FileLuaRecovery, ActionId::FileJVMRecovery,
                          ActionId::FilePythonRecovery}) {
      auto *action = bench.action(id);
      QVERIFY(!file->actions().contains(action));
      QVERIFY2(available.contains(action->objectName()),
               qPrintable(action->objectName()));
    }
    palette->reject();
  }

  void dropIntoWorkbench_data() {
    QTest::addColumn<QString>("manifest");
    QTest::addColumn<QString>("key");
    QTest::addColumn<QString>("name");
    QTest::addColumn<QString>("opcode");
    QTest::addColumn<QString>("snippet");
    QTest::newRow("renamed Lua")
        << QString("lua/fixtures/dumps") << QString("5.4.8/capture/debug")
        << QString("chunk.bin") << QString("CLOSURE") << QString("function(");
    QTest::newRow("LuaJIT, nonzero root")
        << QString("lua/fixtures/dumps") << QString("jit-W/capture/debug")
        << QString("jit.bin") << QString("FNEW") << QString("function(");
    QTest::newRow("renamed Java")
        << QString("jvm/fixtures/classes") << QString("java-17")
        << QString("Sample.bin") << QString("invokespecial")
        << QString("super();");
    QTest::newRow("renamed Python")
        << QString("python/fixtures/artifacts") << QString("program0.pyc")
        << QString("program.dat") << QString("LOAD_CONST")
        << QString("def arithmetic");
    QTest::newRow("PYZ") << QString("python/fixtures/artifacts")
                         << QString("members.pyz") << QString("members.pyz")
                         << QString("LOAD_CONST") << QString("def conditional");
    QTest::newRow("partly readable JAR")
        << QString("jvm/fixtures/jars") << QString("mixed")
        << QString("mixed.JAR") << QString("invokespecial")
        << QString("super();");
    QTest::newRow("JAR") << QString("jvm/fixtures/jars") << QString("multi")
                         << QString("multi.jar") << QString("invokespecial")
                         << QString("super();");
  }

  void dropIntoWorkbench() {
    QFETCH(QString, manifest);
    QFETCH(QString, key);
    QFETCH(QString, name);
    QFETCH(QString, opcode);
    QFETCH(QString, snippet);
    Workbench bench;
    const QString path = bench.write(name, fixture(manifest, key));
    QVERIFY(!path.isEmpty());
    bool prompted = false;
    QTimer guard;
    connect(&guard, &QTimer::timeout, this, [&] {
      if (auto *dialog =
              qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
        prompted = true;
        dialog->reject();
      }
    });
    guard.start(20);
    QVERIFY(dropFile(&bench.window, path));
    QTRY_VERIFY_WITH_TIMEOUT(prompted || bench.source(), 10000);
    QVERIFY(!prompted);
    QVERIFY(bench.source()->allText().contains(snippet));
    QVERIFY(bench.listing());
    QVERIFY(bench.listing()->searchText().contains(opcode));
    auto *copy = bench.window.findChild<QToolButton *>("bytecodeCopyListing");
    QVERIFY(copy && copy->isVisible() && copy->isEnabled());
    copy->click();
    QCOMPARE(QApplication::clipboard()->text(), bench.listing()->searchText());
    QVERIFY(!bench.session.loaded());
    QVERIFY(!bench.session.dirty());
    QVERIFY(!bench.listing()->currentAddress());
    QVERIFY(!bench.source()->currentAddress());
    QVERIFY(bench.window.windowTitle().contains(name));
    QVERIFY(bench.action(ActionId::FileClose)->isEnabled());
    QVERIFY(bench.action(ActionId::ViewPseudocode)->isEnabled());
    QVERIFY(!bench.action(ActionId::EditRename)->isEnabled());
    QVERIFY(!bench.action(ActionId::FileSave)->isEnabled());
    QVERIFY(!bench.session.selection().contains("address"));
    QCOMPARE(QSettings().value(settings::RecentFiles).toStringList().first(),
             path);
    bench.capture(name);
    bench.action(ActionId::FileClose)->trigger();
    QVERIFY(!bench.source());
    QVERIFY(!bench.listing()->displaysBytecode());
    QVERIFY(!bench.action(ActionId::FileClose)->isEnabled());
  }
  void pythonSignatures() {
    using namespace neverd::python;
    for (const auto &release : Releases) {
      QVERIFY(versionFromMagic(release.Signature) != 0);
      QCOMPARE(versionFromMagic(release.Signature, release.Version),
               release.Version);
      if (release.Version >= 106 && release.Version <= 207)
        QCOMPARE(versionFromMagic(release.Signature + 1), release.Version);
    }
    QCOMPARE(versionFromMagic(0x0a0d0d16), 305u);
    QCOMPARE(versionFromMagic(0x0a0d0d16, 306), 0u);
    QCOMPARE(versionFromMagic(0x0a0dffff), 0u);
  }

  void signaturesDoNotClaimNativeOrUnrelatedInputs() {
    Workbench bench;
    const auto check = [&](const QString &name, const QByteArray &data) {
      const auto path = bench.write(name, data);
      QVERIFY(!path.isEmpty());
      QCOMPARE(inputFormat(path).Bytecode, BytecodeKind::None);
    };
    check("universal.bin", QByteArray::fromHex("cafebabe0000000201000007"));
    check("data.zip", QByteArray::fromHex("504b0304"));
    check("setup.pkg", QByteArray("xar!"));
    check("native.java", QByteArray::fromHex("7f454c4602010100"));
    check("native.lua", QByteArray::fromHex("4d5a9000"));
    check("data.bin", QByteArray::fromHex("ffff0d0a12345678"));
    check("regular.bin", QByteArray("return 1"));
  }

  void quickStartAndLineNavigation() {
    Workbench bench(false);
    const auto path =
        bench.write("Sample.class", fixture("jvm/fixtures/classes", "java-17"));
    QVERIFY(!path.isEmpty());
    bench.window.showQuickStart();
    QTRY_VERIFY(visibleQuickStart());
    QVERIFY(dropFile(visibleQuickStart(), path));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    QVERIFY(!visibleQuickStart());
    auto *listing = bench.listing();
    auto *source = bench.source();
    QVERIFY(listing);
    QCOMPARE(source->language(), QString("java"));
    QTest::keyClick(listing, Qt::Key_Down);
    QCOMPARE(listing->bytecodeRow(), 1);
    QCOMPARE(source->cursorLine(), 1);
    source->setCursorLine(2);
    QCOMPARE(listing->bytecodeRow(), 2);
    auto *filter = bench.window.findChild<QLineEdit *>("bytecodeFilter");
    auto *tree = bench.window.findChild<QTreeView *>("bytecodeList");
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(filter && tree && method);
    QCOMPARE(tree->model()->rowCount(), 8);
    filter->setText("ARITH");
    QCOMPARE(tree->model()->rowCount(), 1);
    QVERIFY(source->allText().contains("super();"));
    QTest::keyClick(filter, Qt::Key_Return);
    QVERIFY(source->allText().contains("arithmetic"));
    QVERIFY(listing->searchText().contains("iadd"));
    QVERIFY(!listing->searchText().contains("invokespecial"));
    filter->clear();
    QCOMPARE(tree->model()->rowCount(), 8);
    const int add = listing->searchText().indexOf("iadd");
    QVERIFY(listing->selectSearchRange(add, 4));
    QCOMPARE(source->cursorLine(), 2);
    QCOMPARE(listing->bytecodeRow(), 2);
    QVERIFY(!listing->byteSelection());
    source->setCursorLine(3);
    QCOMPARE(listing->bytecodeRow(), 4);
    bench.action(ActionId::WindowsResetDesktop)->trigger();
    QTRY_VERIFY(bench.source() && bench.listing());
    QCOMPARE(bench.listing()->bytecodeRow(), 4);
    QCOMPARE(bench.source()->cursorLine(), 3);
    bench.action(ActionId::ViewPseudocode)->trigger();
    QVERIFY(bench.source()->allText().contains("arithmetic"));
    method->setCurrentIndex(
        method->findText("sampleNative", Qt::MatchStartsWith));
    QVERIFY(!source->complete());
    QVERIFY(source->allText().isEmpty());
    QVERIFY(listing->searchText().isEmpty());
    method->setCurrentIndex(0);
    QVERIFY(source->allText().contains("super();"));
  }

  void sourceOnlyAndFailedReplacement() {
    Workbench bench;
    const auto source = bench.write("hello.py", "print('hello')\n");
    const auto bad = bench.write("bad.pyc", QByteArray::fromHex("6f0d0d0a"));
    bench.window.openFile(source);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    QCOMPARE(bench.source()->allText(), QString("print('hello')"));
    QVERIFY(bench.listing());
    QVERIFY(bench.listing()->searchText().isEmpty());
    QVERIFY(!bench.listing()->currentAddress());
    const auto before = QSettings().value(settings::RecentFiles);
    QSignalSpy failed(&bench.session, &Session::openFailed);
    QVERIFY(dropFile(bench.source()->viewport(), bad));
    QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 10000);
    QCOMPARE(QSettings().value(settings::RecentFiles), before);
    QVERIFY(bench.source());
    QCOMPARE(bench.source()->allText(), QString("print('hello')"));
    QCOMPARE(bench.write("hello.py", "print(42)\n"), source);
    bench.action(ActionId::FileReload)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(bench.source()->allText(), QString("print(42)"),
                              10000);
  }

  void pythonPackageSwitchesMembers() {
    Workbench bench;
    const QString path = bench.write(
        "owned.pkg", fixture("python/fixtures/artifacts", "owned.pkg"));
    QVERIFY(!path.isEmpty());
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *box = bench.window.findChild<QComboBox *>("bytecodeComponent");
    QVERIFY(box && box->isVisible());
    QCOMPARE(box->currentText(), QString("entry"));
    const QString first = bench.source()->allText();
    const int child = box->findText("owned.child");
    QVERIFY(child >= 0);
    box->setCurrentIndex(child);
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->allText().contains("conditional"),
        10000);
    QVERIFY(bench.listing()->searchText().contains("LOAD_CONST"));
    box->setCurrentIndex(box->findText("entry"));
    QVERIFY(bench.source());
    QCOMPARE(bench.source()->allText(), first);
  }

  void nativeAndScriptAreIndependent() {
    Workbench bench;
    const auto native = bench.write(
        "owned.so", fixture("python/fixtures/artifacts", "owned.so"));
    const auto script =
        bench.write("example.lua", "local a = 2\nreturn a + 4\n");
    QVERIFY(!native.isEmpty());
    bench.window.openFile(native);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), 15000);
    bench.window.openFile(script);
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->language() == "lua", 10000);
    QVERIFY(!bench.session.loaded());
    QVERIFY(!bench.listing()->currentAddress());
    QVERIFY(!bench.action(ActionId::FileSave)->isEnabled());
    bench.window.openFile(native);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), 15000);
    QVERIFY(bench.listing());
    QVERIFY(!bench.listing()->displaysBytecode());
    QVERIFY(!bench.source());
    QVERIFY(bench.window.findChild<QTreeView *>("functionsList")->isVisible());
    QVERIFY(!bench.window.findChild<QTreeView *>("bytecodeList")->isVisible());
  }

  void immediateMemberChangeAfterNativeFile() {
    Workbench bench;
    const auto binary = bench.write(
        "owned.so", fixture("python/fixtures/artifacts", "owned.so"));
    const auto jar =
        bench.write("multi.jar", fixture("jvm/fixtures/jars", "multi"));
    bench.window.openFile(binary);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), 15000);
    bool selected = false;
    connect(&bench.session, &Session::bytecodeOpened, &bench.window, [&] {
      auto *member = bench.window.findChild<QComboBox *>("bytecodeComponent");
      if (!member || member->count() != 4)
        return;
      member->setCurrentIndex(1);
      selected = true;
    });
    bench.window.openFile(jar);
    QTRY_VERIFY_WITH_TIMEOUT(selected, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->status().contains("Java 11"), 10000);
    QVERIFY(!bench.session.loaded());
    QVERIFY(bench.listing()->searchText().contains("invokespecial"));
  }

  void luaPrototypeNavigation() {
    const auto previous = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(previous); });
    applyLanguage(QStringLiteral("zh-CN"));
    Workbench bench;
    const auto file = bench.write(
        "capture.luac", fixture("lua/fixtures/dumps", "5.4.8/capture/debug"));
    QVERIFY(dropFile(&bench.window, file));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *listing = bench.listing();
    auto *code = bench.source();
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(listing && method && method->count() == 3);
    const auto metrics = QFontMetricsF(listing->viewport()->font());
    const int height = int(std::ceil(metrics.lineSpacing()));
    QTest::mouseClick(listing->viewport(), Qt::LeftButton, Qt::NoModifier,
                      QPoint(80, 5 * height + height / 2));
    QCOMPARE(listing->bytecodeRow(), 5);
    QCOMPARE(code->cursorLine(), 23);
    QVERIFY(listing->searchText().contains("0x00000203"));
    QVERIFY(code->allText().contains("kept"));
    bench.capture("lua-linked");
    const auto mainText = code->allText();
    method->setCurrentIndex(1);
    QVERIFY(code->allText() != mainText);
    QVERIFY(listing->searchText().contains("CLOSURE"));
    method->setCurrentIndex(0);
    QCOMPARE(code->allText(), mainText);
  }

  void severalMappingsKeepTheChosenInstruction() {
    Workbench bench;
    const auto file = bench.write(
        "Features.class", fixture("jvm/fixtures/classes", "lambda-generics"));
    QVERIFY(dropFile(&bench.window, file));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(method);
    method->setCurrentIndex(method->findText("add(", Qt::MatchStartsWith));
    auto *listing = bench.listing();
    auto *code = bench.source();
    QVERIFY(listing && code);
    QVERIFY(listing->searchText().contains("invokedynamic"));
    listing->selectBytecodeRow(1);
    QCOMPARE(code->cursorLine(), 1);
    // The two instructions both contribute to lines 2 and 3. Following
    // either cursor should not throw away the other, still valid choice.
    code->setCursorLine(2);
    QCOMPARE(listing->bytecodeRow(), 1);
    listing->selectBytecodeRow(0);
    QCOMPARE(code->cursorLine(), 2);
  }

  void instructionsSurviveAnUnsupportedBody() {
    Workbench bench;
    const auto file =
        bench.write("Point.class", fixture("jvm/fixtures/classes", "record"));
    QVERIFY(dropFile(&bench.window, file));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    auto *code = bench.source();
    QVERIFY(method);
    const auto before = code->allText();
    QVERIFY(!before.isEmpty());
    method->setCurrentIndex(method->findText("toString(", Qt::MatchStartsWith));
    QVERIFY(!code->complete());
    QVERIFY(code->allText().isEmpty());
    QVERIFY(code->status().contains("Bytecode only"));
    QVERIFY(bench.listing()->searchText().contains("invokedynamic"));
    QVERIFY(!bench.window.findChild<BytecodeView *>()->exportSource(
        bench.dir.filePath("absent.java")));
    bench.capture("no-source");
    method->setCurrentIndex(0);
    QCOMPARE(code->allText(), before);
  }

  void moveBetweenCodeAndInstructions() {
    Workbench bench;
    const auto path = bench.write(
        "sample.pyc", fixture("python/fixtures/artifacts", "program0.pyc"));
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *code = bench.source();
    auto *listing = bench.listing();
    QVERIFY(listing);
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(method && method->count() > 2);
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    QTest::keyClick(listing, Qt::Key_End, Qt::ControlModifier);
    QCOMPARE(listing->bytecodeRow(), 59);
    QVERIFY(listing->verticalScrollBar()->value() > 0);
    QTest::keyClick(listing, Qt::Key_Home, Qt::ControlModifier);
    QCOMPARE(listing->bytecodeRow(), 0);
    QCOMPARE(listing->verticalScrollBar()->value(), 0);
    method->setCurrentIndex(1);
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    code->setCursorLine(1);
    QTest::keyClick(code, Qt::Key_Tab);
    QTRY_VERIFY(listing->hasFocus());
    QTest::keyClick(listing, Qt::Key_Tab);
    QTRY_VERIFY(code->hasFocus());
    QCOMPARE(code->cursorLine(), 1);
    QTest::keyClick(code, Qt::Key_Down,
                    Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(method->currentIndex(), 2);
    QVERIFY(bench.listing()->searchText().contains("COMPARE_OP"));
    QTest::keyClick(code, Qt::Key_Up, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(method->currentIndex(), 1);
    QVERIFY(code->allText().contains("arithmetic"));
  }

  void synchronizationUsesTheCodePreference() {
    const auto restore = qScopeGuard(
        [] { QSettings().remove(QStringLiteral("code/synchronize")); });
    QSettings().setValue(QStringLiteral("code/synchronize"), false);
    Workbench bench;
    const auto path =
        bench.write("Sample.class", fixture("jvm/fixtures/classes", "java-17"));
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *code = bench.source();
    auto *listing = bench.listing();
    QVERIFY(listing);
    listing->selectBytecodeRow(2);
    QCOMPARE(code->cursorLine(), 0);
    code->setCursorLine(1);
    QCOMPARE(listing->bytecodeRow(), 2);
    bool toggled = false;
    QTimer probe;
    connect(&probe, &QTimer::timeout, this, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu)
        return;
      probe.stop();
      auto *follow = menu->findChild<QAction *>("codeSynchronize");
      if (follow && !follow->isChecked()) {
        follow->trigger();
        toggled = true;
      }
      menu->close();
    });
    probe.start(5);
    emit code->contextMenuRequested(
        code->viewport()->mapToGlobal(QPoint(40, 40)));
    QVERIFY(toggled);
    listing->selectBytecodeRow(1);
    listing->selectBytecodeRow(2);
    QCOMPARE(code->cursorLine(), 2);
    code->setCursorLine(1);
    QCOMPARE(listing->bytecodeRow(), 1);
  }

  void reopenDocumentsIndependently() {
    Workbench bench;
    const auto path =
        bench.write("multi.jar", fixture("jvm/fixtures/jars", "multi"));
    QVERIFY(dropFile(&bench.window, path));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *functions = bench.dock("functions");
    auto *assembly = bench.dock("disassembly-a");
    auto *pseudo = bench.dock("pseudocode-a");
    auto *member = bench.window.findChild<QComboBox *>("bytecodeComponent");
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(functions && assembly && pseudo && member && method);
    functions->forceClose();
    QVERIFY(member->isVisible() && method->isVisible());
    member->setCurrentIndex(
        member->findText("META-INF/versions/11/Sample.class"));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->status().contains("Java 11"), 10000);
    method->setCurrentIndex(method->findText("bucket", Qt::MatchStartsWith));
    QVERIFY(bench.listing()->searchText().contains("lookupswitch"));
    pseudo->forceClose();
    QVERIFY(!bench.source());
    bench.action(ActionId::ViewPseudocode)->trigger();
    QTRY_VERIFY(bench.source() &&
                bench.source()->allText().contains("case 12:"));
    assembly->forceClose();
    method->setCurrentIndex(
        method->findText("arithmetic", Qt::MatchStartsWith));
    bench.action(ActionId::ViewDisassembly)->trigger();
    QTRY_VERIFY(bench.listing() &&
                bench.listing()->searchText().contains("iadd"));
    bench.action(ActionId::ViewFunctions)->trigger();
    QTRY_VERIFY(functions->isVisible());
    auto *tree = bench.window.findChild<QTreeView *>("bytecodeList");
    QVERIFY(tree && tree->isVisible());
    QCOMPARE(tree->currentIndex().data().toString(), method->currentText());
    QVERIFY(bench.source() && bench.source()->allText().contains("arithmetic"));
  }

  void functionCommandsUseTheVisibleIndex() {
    Workbench bench;
    const auto file =
        bench.write("Sample.class", fixture("jvm/fixtures/classes", "java-17"));
    bench.window.openFile(file);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *tree = bench.window.findChild<QTreeView *>("bytecodeList");
    auto *filter = bench.window.findChild<QLineEdit *>("bytecodeFilter");
    QVERIFY(tree && filter);
    tree->setFocus();
    QTRY_VERIFY(tree->hasFocus());
    QTest::keyClick(tree, Qt::Key_Down);
    const auto title = tree->currentIndex().data().toString();
    QVERIFY(title.startsWith("arithmetic"));
    bench.action(ActionId::EditCopy)->trigger();
    QCOMPARE(QApplication::clipboard()->text(), title);
    bench.action(ActionId::SearchInView)->trigger();
    QTRY_VERIFY(filter->hasFocus());
    QTest::keyClicks(filter, "bucket");
    QTest::keyClick(filter, Qt::Key_Return);
    QVERIFY(bench.listing()->searchText().contains("lookupswitch"));
    QCOMPARE(tree->model()->rowCount(), 1);
  }

  void groupedDesktopIsNotReplacedByBytecode() {
    Workbench bench;
    auto *functions = bench.dock("functions");
    auto *assembly = bench.dock("disassembly-a");
    auto *hex = bench.dock("hex-1");
    QVERIFY(functions && assembly && hex);
    assembly->addDockWidgetAsTab(functions);
    assembly->raise();
    QTRY_COMPARE(functions->group(), assembly->group());
    bench.action(ActionId::WindowsSaveDesktop)->trigger();
    const auto path = bench.write(
        "sample.pyc", fixture("python/fixtures/artifacts", "program0.pyc"));
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    QVERIFY(bench.listing() && functions->isVisible());
    QVERIFY(!hex->isOpen());
    auto *tree = bench.window.findChild<QTreeView *>("bytecodeList");
    QVERIFY(tree && tree->isVisible());
    QTest::keyClick(tree, Qt::Key_Down);
    bench.action(ActionId::WindowsLoadDesktop)->trigger();
    bench.capture("reload-layout");
    QTRY_VERIFY(bench.listing());
    QTRY_VERIFY(tree->isVisible());
    QTRY_VERIFY(bench.source());
    QVERIFY(bench.source()->allText().contains("return"));
    QVERIFY(!hex->isOpen());
    bench.action(ActionId::FileClose)->trigger();
    QTRY_COMPARE(functions->group(), assembly->group());
    QVERIFY(hex->isOpen());
  }

  void temporaryDesktop() {
    Workbench bench;
    auto *band = bench.window.findChild<QToolBar *>("toolbarNavigationBand");
    auto *hex = bench.dock("hex-1");
    auto *log =
        bench.window.findChild<OutputWindow *>()->findChild<QPlainTextEdit *>();
    QVERIFY(band && band->isVisible() && hex && hex->isOpen() && log);
    const auto path = bench.write("hello.py", "print(True)\n");
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    QVERIFY(!band->isVisible());
    QVERIFY(!hex->isOpen());
    QVERIFY(log->toPlainText().section('\n', -1).contains("hello.py"));
    QVERIFY(!log->toPlainText().section('\n', -1).startsWith("Loading"));
    bench.capture("source-only");
    bench.action(ActionId::WindowsResetDesktop)->trigger();
    QTRY_VERIFY(bench.source() && bench.listing());
    QVERIFY(!band->isVisible());
    QVERIFY(!hex->isOpen());
    bench.action(ActionId::FileClose)->trigger();
    QTRY_VERIFY(band->isVisible() && hex->isOpen());
    band->hide();
    hex->forceClose();
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    bench.action(ActionId::FileClose)->trigger();
    QVERIFY(!band->isVisible());
    QVERIFY(!hex->isOpen());
  }

  void multiReleaseArchive() {
    const auto previous = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(previous); });
    applyLanguage(QStringLiteral("zh-CN"));
    Workbench bench;
    const auto file =
        bench.write("multi.jar", fixture("jvm/fixtures/jars", "multi"));
    QSignalSpy opened(&bench.session, &Session::bytecodeOpened);
    bench.window.openFile(file);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    QCOMPARE(opened.size(), 1);
    const auto report = opened.at(0).at(1).toJsonObject();
    for (const auto &function : report["functions"].toArray())
      QCOMPARE(function.toObject()["component"].toInt(), 3);
    auto *component = bench.window.findChild<QComboBox *>("bytecodeComponent");
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(component && method && component->isVisible());
    QCOMPARE(component->count(), 4);
    QCOMPARE(component->currentText(), QString("Sample.class"));
    QVERIFY(bench.source()->status().contains("Java 8"));
    component->setCurrentIndex(
        component->findText("META-INF/versions/11/Sample.class"));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->status().contains("Java 11"), 10000);
    QCOMPARE(method->count(), 8);
    method->setCurrentIndex(method->findText("bucket", Qt::MatchStartsWith));
    const auto text = bench.listing()->searchText();
    QVERIFY(text.contains("lookupswitch"));
    QVERIFY(text.contains("-8:28"));
    QVERIFY(text.contains("default:34"));
    bench.listing()->selectBytecodeRow(4);
    QCOMPARE(bench.source()->cursorLine(), 5);
    bench.capture("switch");
    component->setCurrentIndex(component->findText("Sample.java"));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->allText().contains("class Sample"),
        10000);
    QCOMPARE(method->count(), 1);
    QVERIFY(bench.listing()->searchText().isEmpty());
    component->setCurrentIndex(component->findText("Sample.class"));
    QTRY_VERIFY(bench.source() &&
                bench.listing()->searchText().contains("invokespecial"));
    QCOMPARE(method->count(), 8);
  }

  void changedPackageDoesNotMixComponents() {
    Workbench bench;
    const auto path = bench.write(
        "owned.pkg", fixture("python/fixtures/artifacts", "owned.pkg"));
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *box = bench.window.findChild<QComboBox *>("bytecodeComponent");
    auto *view = bench.window.findChild<BytecodeView *>();
    QVERIFY(box && view);
    const auto before = bench.source()->allText();
    QCOMPARE(bench.write("owned.pkg",
                         fixture("python/fixtures/artifacts", "members.pyz")),
             path);
    QSignalSpy notice(view, &BytecodeView::notice);
    box->setCurrentIndex(box->findText("owned.child"));
    QTRY_VERIFY_WITH_TIMEOUT(!notice.isEmpty(), 10000);
    QVERIFY(!bench.source());
    QVERIFY(bench.listing()->searchText().isEmpty());
    for (auto *label : bench.window.findChildren<QLabel *>())
      QVERIFY(!label->isVisible() || !label->text().contains("Loading…"));
    bench.capture("changed");
    box->setCurrentIndex(box->findText("entry"));
    QTRY_VERIFY(bench.source());
    QCOMPARE(bench.source()->allText(), before);
  }

  void textInputs_data() {
    QTest::addColumn<QString>("name");
    QTest::addColumn<QString>("language");
    QTest::addColumn<QString>("text");
    QTest::newRow("Python source") << QString("hello.py") << QString("python")
                                   << QString("# greeting\nprint(42)\n");
    QTest::newRow("Lua source") << QString("hello.lua") << QString("lua")
                                << QString("-- greeting\nreturn 42\n");
    QTest::newRow("Java source") << QString("Hello.java") << QString("java")
                                 << QString("// greeting\nclass Hello {}\n");
  }

  void textInputs() {
    QFETCH(QString, name);
    QFETCH(QString, language);
    QFETCH(QString, text);
    Workbench bench;
    const QByteArray bytes = QByteArray::fromHex("efbbbf") +
                             QString(text).replace("\n", "\r\n").toUtf8();
    const auto file = bench.write(name, bytes);
    QVERIFY(dropFile(&bench.window, file));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    QCOMPARE(bench.source()->language(), language);
    QVERIFY(bench.listing() && bench.listing()->searchText().isEmpty());
    auto *view = bench.window.findChild<BytecodeView *>();
    QVERIFY(view);
    const auto target = bench.dir.filePath("export-" + name);
    QVERIFY(view->exportSource(target));
    QFile saved(target);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(saved.readAll(), bytes);
    QCOMPARE(bench.source()->allText(), text.chopped(1));
  }

  void originalBytesAndReadOnlyExport() {
    Workbench bench;
    const QByteArray bytes("# coding: latin-1\r\nprint('caf\xe9')\r\n");
    const auto file = bench.write("latin.py", bytes);
    bench.window.openFile(file);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *view = bench.window.findChild<BytecodeView *>();
    QVERIFY(view);
    QVERIFY(bench.source()->allText().contains(QString::fromUtf8("café")));
    const auto to = bench.dir.filePath("copy.py");
    QVERIFY(!view->exportSource(file));
    QVERIFY(view->exportSource(to));
    QVERIFY(!view->exportSource(to));
    for (const auto &path : {file, to}) {
      QFile result(path);
      QVERIFY(result.open(QIODevice::ReadOnly));
      QCOMPARE(result.readAll(), bytes);
    }
    bench.action(ActionId::FileClose)->trigger();
    QVERIFY(!view->exportSource(bench.dir.filePath("closed.py")));
  }

  void cancelViewsDoesNotCancelAnOpen() {
    Workbench bench;
    const auto path = bench.write("a.lua", "return 1\n");
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    const auto jar =
        bench.write("lib.jar", fixture("jvm/fixtures/jars", "multi"));
    bench.window.openFile(jar);
    bench.session.cancelReads();
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->language() == "java", 10000);
    QVERIFY(!bench.session.opening());
    auto *component = bench.window.findChild<QComboBox *>("bytecodeComponent");
    QVERIFY(component);
    component->setCurrentIndex(1);
    bench.session.cancelReads();
    QVERIFY(!bench.source());
    component->setCurrentIndex(0);
    QTRY_VERIFY(bench.source());
    component->setCurrentIndex(1);
    component->setCurrentIndex(2);
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->status().contains("Java 21"), 10000);
  }

  void newestOpenWins() {
    Workbench bench;
    QString first = bench.write("one.py", "print('not this')\n");
    QString last = bench.write("last.lua", "return 123\n");
    QSignalSpy done(&bench.session, &Session::bytecodeOpened);
    bench.window.openFile(first);
    bench.window.openFile(last);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    QCOMPARE(done.size(), 1);
    QVERIFY(bench.source()->allText().contains("return 123"));
    const auto recent = QSettings().value(settings::RecentFiles).toStringList();
    QVERIFY(!recent.contains(first));
    QCOMPARE(recent.first(), last);
  }

  void languageChangeKeepsTheCurrentBody() {
    const auto previous = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(previous); });
    applyLanguage(QStringLiteral("en"));
    Workbench bench;
    const auto path = bench.write(
        "capture.luac", fixture("lua/fixtures/dumps", "5.4.8/capture/debug"));
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *filter = bench.window.findChild<QLineEdit *>("bytecodeFilter");
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    auto *copy = bench.window.findChild<QToolButton *>("bytecodeCopyListing");
    auto *listing = bench.listing();
    auto *code = bench.source();
    QVERIFY(filter && method && listing && copy);
    listing->selectBytecodeRow(5);
    QCOMPARE(code->cursorLine(), 23);
    const auto version = code->documentVersion();
    const auto original = method->currentText();
    const auto originalStatus = code->status();
    const auto originalTip = copy->toolTip();
    const auto originalFilter = filter->placeholderText();
    applyLanguage(QStringLiteral("zh-CN"));
    QTRY_VERIFY(filter->placeholderText() != originalFilter);
    QCOMPARE(method->currentText(), BytecodeView::tr("Main chunk"));
    QVERIFY(method->currentText() != original);
    QVERIFY(code->status() != originalStatus);
    QVERIFY(copy->toolTip() != originalTip);
    QCOMPARE(copy->accessibleName(), copy->toolTip());
    QCOMPARE(code->cursorLine(), 23);
    QCOMPARE(listing->bytecodeRow(), 5);
    QCOMPARE(code->documentVersion(), version);
    filter->setText(QStringLiteral("1"));
    method->setCurrentIndex(1);
    const auto otherBody = code->documentVersion();
    applyLanguage(QStringLiteral("en"));
    QTRY_COMPARE(filter->placeholderText(), originalFilter);
    QCOMPARE(filter->text(), QStringLiteral("1"));
    QCOMPARE(method->currentIndex(), 1);
    QCOMPARE(method->currentText(), QStringLiteral("Prototype 1"));
    QCOMPARE(method->itemText(0), original);
    QCOMPARE(code->documentVersion(), otherBody);
    QCOMPARE(copy->toolTip(), originalTip);
  }

  void themesAndNarrowWindows_data() {
    QTest::addColumn<int>("theme");
    QTest::addColumn<QString>("language");
    QTest::addColumn<int>("width");
    QTest::newRow("dark") << int(Theme::Choice::Dark) << QString("zh-CN")
                          << 1400;
    QTest::newRow("light") << int(Theme::Choice::Light) << QString("en")
                           << 1180;
    QTest::newRow("hc-dark")
        << int(Theme::Choice::HighContrastDark) << QString("ar") << 1040;
    QTest::newRow("hc-light")
        << int(Theme::Choice::HighContrastLight) << QString("de") << 1230;
    QTest::newRow("system")
        << int(Theme::Choice::System) << QString("ja") << 1070;
  }

  void themesAndNarrowWindows() {
    QFETCH(int, theme);
    QFETCH(QString, language);
    QFETCH(int, width);
    auto &style = Theme::instance();
    const auto savedTheme = style.choice();
    const auto savedLanguage = currentLanguage();
    const auto restore = qScopeGuard([&] {
      applyLanguage(savedLanguage);
      style.setChoice(savedTheme);
      style.apply();
    });
    applyLanguage(language);
    style.setChoice(Theme::Choice(theme));
    style.apply();
    Workbench bench;
    bench.window.resize(width, 770);
    const auto path = bench.write(
        "sample.pyc", fixture("python/fixtures/artifacts", "program0.pyc"));
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *tree = bench.window.findChild<QTreeView *>("bytecodeList");
    auto *box = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(tree && tree->isVisible() && box && box->isVisible());
    QVERIFY(bench.listing());
    QVERIFY(bench.source()->viewport()->width() > 100);
    QVERIFY(bench.listing()->viewport()->width() > 100);
    QCOMPARE(box->count(), 14);
    const auto top = [&](QWidget *view) {
      return view->mapTo(&bench.window, QPoint()).y();
    };
    QTRY_COMPARE(top(bench.listing()->viewport()),
                 top(bench.source()->viewport()));
    bench.capture(QString::fromLatin1(QTest::currentDataTag()));
    QTest::keyClick(tree, Qt::Key_Down);
    QCOMPARE(box->currentIndex(), 1);
    QVERIFY(bench.source()->allText().contains("return"));
    QVERIFY(bench.listing()->searchReady());
    QCOMPARE(bench.source()->language(), QString("python"));
  }
};

QTEST_MAIN(BytecodeTests)
#include "BytecodeTests.moc"
