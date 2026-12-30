//===- BytecodeTests.cpp - VM documents in the workbench ------------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The real worker and the regular workbench docks, without a recovery dialog.
//===----------------------------------------------------------------------===//

#include "../Config.h"
#include "BytecodeView.h"
#include "CodeTextTestAccess.h"
#include "CodeView.h"
#include "Docking.h"
#include "DocumentFixtures.h"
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
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocalSocket>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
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
#include <cstddef>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>
#include <string_view>

using namespace neverd::gui;

namespace {
using neverd::gui::test::fixture;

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

  void capture(const QString &name, QWidget *target = nullptr) {
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (folder.isEmpty())
      return;
    QTest::qWait(120);
    QVERIFY((target ? target : &window)
                ->grab()
                .save(QDir(folder).filePath(name + ".png")));
  }

  void checkLocalizedDocument(const QString &name) {
    auto *view = window.findChild<BytecodeView *>();
    auto *middle = dock("disassembly-a");
    auto *copy = window.findChild<QToolButton *>("bytecodeCopyListing");
    QVERIFY(view && middle && copy && source() && listing());
    const auto version = source()->documentVersion();
    const auto row = listing()->bytecodeRow();
    const auto title = middle->title();
    const auto tooltip = copy->toolTip();
    const auto previous = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(previous); });
    applyLanguage(QStringLiteral("zh-CN"));
    QTRY_VERIFY(middle->title() != title);
    QCOMPARE(middle->title(), view->listingTitle());
    QVERIFY(copy->toolTip() != tooltip);
    QCOMPARE(copy->accessibleName(), copy->toolTip());
    QCOMPARE(source()->documentVersion(), version);
    QCOMPARE(listing()->bytecodeRow(), row);
    capture(name + "-zh");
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

  void checkPCJump() {
    auto *pane = listing();
    QVERIFY(pane && pane->cursorLine());
    pane->setFocus();
    QTRY_VERIFY(pane->hasFocus());
    QTest::keyClick(pane, Qt::Key_End, Qt::ControlModifier);
    const int last = pane->bytecodeRow();
    const auto pc = pane->cursorLine()->row["pc"].toInteger(-1);
    QVERIFY(pc >= 0);
    QTest::keyClick(pane, Qt::Key_Home, Qt::ControlModifier);
    QTest::keyClick(pane, Qt::Key_G);
    QPointer<QDialog> dialog = window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog);
    auto *field = dialog->findChild<QLineEdit *>();
    QVERIFY(field);
    QTRY_VERIFY(field->hasFocus());
    field->setText(QString::number(pc));
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY(!dialog && pane->hasFocus());
    QCOMPARE(pane->bytecodeRow(), last);
    QVERIFY(!pane->currentAddress());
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
    bench.checkPCJump();
    bench.action(ActionId::FileClose)->trigger();
    QVERIFY(!bench.source());
    QVERIFY(!bench.listing()->displaysBytecode());
    QVERIFY(!bench.action(ActionId::FileClose)->isEnabled());
  }
  void dropWebSourceInPlace() {
    Workbench bench;
    const auto body =
        QStringLiteral("function increment(n) {\r\n  return n + 1;\r\n}");
    const auto input = QStringLiteral("// 中文\r\n") + body +
                       QStringLiteral("\r\nfunction zero() { return 0; }\r\n");
    const auto path = bench.write("demo.js", input.toUtf8());
    QSignalSpy errors(&bench.session, &Session::openFailed);
    QVERIFY(dropFile(&bench.window, path));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source() || !errors.empty(), 10000);
    QVERIFY(bench.source() && !QApplication::activeModalWidget());
    auto *listing = bench.listing();
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(listing && method);
    QVERIFY(listing->searchText().contains("return n + 1;"));
    QVERIFY(!listing->currentAddress());
    // With parser ranges, the first pane keeps the full file while the
    // other starts on the first section, not a duplicate of the entire file.
    if (method->count() > 1) {
      QCOMPARE(method->currentIndex(), 1);
      QCOMPARE(method->currentText(), QString("increment · L2"));
      QCOMPARE(CodeTextTestAccess::gutterNumber(*bench.source(), 0), 2);
      QCOMPARE(CodeTextTestAccess::gutterNumber(*bench.source(), 2), 4);
      QCOMPARE(listing->bytecodeRow(), 1);
      QVERIFY(!bench.source()->allText().contains("function zero("));
      method->setCurrentIndex(0);
    }
    QCOMPARE(CodeTextTestAccess::gutterNumber(*bench.source(), 0), 1);
    const auto *comment = listing->cursorLine();
    QVERIFY(comment && comment->styled.spanAt(0));
    QVERIFY(!comment->styled.spanAt(0)->address);
    QVERIFY(bench.source()->allText().contains("function zero("));
    QCOMPARE(bench.source()->language(), QString("javascript"));
    auto *copy = bench.window.findChild<QToolButton *>("bytecodeCopyListing");
    QVERIFY(copy && copy->isEnabled());
    // A source-only SDK does not offer syntax ranges.
    if (method->count() > 1) {
      QCOMPARE(method->count(), 3);
      QVERIFY(method->itemText(1) != method->itemText(0));
      QVERIFY(!method->itemText(2).contains("return"));
      method->setCurrentIndex(1);
      QCOMPARE(bench.source()->allText(), QString(body).replace("\r\n", "\n"));
      QCOMPARE(listing->bytecodeRow(), 1);
      listing->selectBytecodeRow(2);
      QCOMPARE(bench.source()->cursorLine(), 1);
      bench.source()->setCursorLine(2);
      QCOMPARE(listing->bytecodeRow(), 3);
      method->setCurrentIndex(2);
      QCOMPARE(listing->bytecodeRow(), 4);
      QCOMPARE(CodeTextTestAccess::gutterNumber(*bench.source(), 0), 5);
      QVERIFY(!bench.source()->allText().contains("increment"));
      QVERIFY(listing->searchText().contains("increment"));
    }
    copy->click();
    QCOMPARE(QApplication::clipboard()->text(), input);
    auto *view = bench.window.findChild<BytecodeView *>();
    QVERIFY(view);
    QJsonObject location{{"document", "web"},
                         {"view", "source"},
                         {"function", 0},
                         {"offset", 1}};
    const auto before = method->currentIndex();
    for (const auto &change : QList<QJsonObject>{{{"document", "cil"}},
                                                 {{"view", "instructions"}},
                                                 {{"function", 17}},
                                                 {{"component", 2}},
                                                 {{"address", "0x1"}},
                                                 {{"offset", 5}},
                                                 {{"offset", -1}}}) {
      auto bad = location;
      bad.insert(change.begin().key(), change.begin().value());
      QVERIFY(!view->locate(bad).result());
      QCOMPARE(method->currentIndex(), before);
    }
    QVERIFY(view->locate(location).result());
    QCOMPARE(method->currentIndex(), 0);
    QCOMPARE(bench.source()->cursorLine(), 1);
    QCOMPARE(listing->bytecodeRow(), 1);
    if (method->count() > 1)
      method->setCurrentIndex(1);
    bench.capture("web-document");
    bench.checkLocalizedDocument("web-document");
  }

  void dropManagedAndWasmInPlace() {
    Workbench bench;
    const auto wasm =
        bench.write("calculator.bin", neverd::gui::test::calculatorWasm());
    QSignalSpy errors(&bench.session, &Session::openFailed);
    QVERIFY(dropFile(&bench.window, wasm));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source() || !errors.empty(), 10000);
    QVERIFY(bench.source() && !QApplication::activeModalWidget());
    auto *listing = bench.listing();
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(listing && method);
    QCOMPARE(method->count(), 2);
    QVERIFY(listing->searchText().contains("i32.add"));
    QVERIFY(bench.source()->allText().contains("int32_t add("));
    QVERIFY(!listing->currentAddress());
    method->setCurrentIndex(1);
    QVERIFY(listing->searchText().contains("i32.sub"));
    QVERIFY(bench.source()->allText().contains("int32_t sub("));
    auto *view = bench.window.findChild<BytecodeView *>();
    QVERIFY(view);
    const QJsonObject location{{"document", "wasm"},
                               {"view", "instructions"},
                               {"function", 1},
                               {"offset", 2}};
    QVERIFY(view->locate(location).result());
    QCOMPARE(method->currentIndex(), 0);
    QCOMPARE(listing->bytecodeRow(), 2);
    const auto cursor = view->context()["document_selection"].toObject();
    QCOMPARE(cursor["view"].toString(), QString("instructions"));
    QCOMPARE(cursor["function"].toInt(), 1);
    QCOMPARE(cursor["offset"].toInt(), 2);
    bench.capture("wasm-document");
    bench.checkLocalizedDocument("wasm-document");
    bench.checkPCJump();

    const auto dll = QStringLiteral(TEST_MANIFESTS "/Inputs/cil/Methods.dll");
    QVERIFY(dropFile(bench.source()->viewport(), dll));
    QTRY_VERIFY_WITH_TIMEOUT(method->count() > 2 || !errors.empty(), 10000);
    QVERIFY(errors.empty() && !QApplication::activeModalWidget());
    const int index = method->findText("L::Add", Qt::MatchStartsWith);
    QVERIFY(index >= 0);
    method->setCurrentIndex(index);
    QVERIFY(listing->searchText().contains("ldarg.0"));
    QVERIFY(!listing->currentAddress());
    QVERIFY(bench.source() &&
            bench.source()->allText().contains("int32_t L__Add("));
    QVERIFY(!view->locate(location).result());
    auto add = view->context()["document_selection"].toObject();
    add.insert("document", "cil");
    add.insert("view", "instructions");
    add.insert("offset", 2);
    QVERIFY(view->locate(add).result());
    QCOMPARE(listing->bytecodeRow(), 2);
    bench.capture("cil-document");
    bench.checkLocalizedDocument("cil-document");
    bench.checkPCJump();
    const int guarded = method->findText("L::Guarded", Qt::MatchStartsWith);
    QVERIFY(guarded >= 0);
    // The last focused pane has no body in the next method. The chat chip
    // must still refer to the instruction that is actually on screen.
    bench.source()->setFocus();
    QTRY_VERIFY(bench.source()->hasFocus());
    method->setCurrentIndex(guarded);
    QVERIFY(!listing->searchText().isEmpty());
    QVERIFY(!bench.source());
    const auto onlyVM = view->context()["document_selection"].toObject();
    QCOMPARE(onlyVM["view"].toString(), QString("instructions"));
    QCOMPARE(onlyVM["offset"].toInt(-1), listing->bytecodeRow());
    QCOMPARE(onlyVM["pc"], listing->cursorLine()->row.value("pc"));
    QSignalSpy changes(view, &BytecodeView::positionChanged);
    listing->selectBytecodeRow(1);
    QVERIFY(!changes.isEmpty());
    QCOMPARE(view->context()["document_selection"].toObject()["offset"].toInt(),
             1);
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
    const auto check = [&](const QString &name, const QByteArray &data,
                           BytecodeKind expected = BytecodeKind::None,
                           const QString &label = {}) {
      const auto path = bench.write(name, data);
      QVERIFY(!path.isEmpty());
      const auto format = inputFormat(path);
      QCOMPARE(format.Bytecode, expected);
      if (!label.isEmpty())
        QCOMPARE(format.Label, label);
      const auto suffix = QFileInfo(name).suffix().toLower().toStdString();
      QCOMPARE(neverd::script::identifyFile(data.toStdString(), suffix),
               expected);
    };
    check("universal.bin", QByteArray::fromHex("cafebabe0000000201000007"));
    check("data.zip", QByteArray::fromHex("504b0304"));
    check("setup.pkg", QByteArray("xar!"));
    check("native.java", QByteArray::fromHex("7f454c4602010100"));
    check("native.lua", QByteArray::fromHex("4d5a9000"));
    check("data.bin", QByteArray::fromHex("ffff0d0a12345678"));
    check("regular.bin", QByteArray("return 1"));
    const auto wasm = QByteArray::fromHex("0061736d01000000");
    check("renamed.py", wasm, BytecodeKind::Wasm, "WASM");
    check("bad.js", QByteArray::fromHex("0061736d02000000"), BytecodeKind::None,
          "WASM");
    check("stub.wasm", wasm.left(4));
    check("plain.wasm", "not a module");
    check("saved.nddb", wasm, BytecodeKind::None, "NDDB");
    QByteArray project(72, '\0');
    project.replace(0, 15, "SQLite format 3");
    project.replace(68, 4, "NDDB");
    check("saved.js", project, BytecodeKind::None, "NDDB");
    check("native.jar", QByteArray::fromHex("6465780a30333500"));
    check("universal.class", QByteArray::fromHex("cafebabe00000002"));
    check("renamed.lua", QByteArray::fromHex("cafebabe0000002d"),
          BytecodeKind::Java);
    check("mixed.JAR", QByteArray::fromHex("504b0304"), BytecodeKind::Java);
    check("source.LUA", "return 1", BytecodeKind::Lua);
    check("source.PY", "pass", BytecodeKind::Python);
    check("source.java", "class A {}", BytecodeKind::Java);
    for (auto suffix : {"js", "MJS", "cjs", "jsx", "tsx", "html", "htm", "css"})
      check(QStringLiteral("text.") + suffix, "// café\n", BytecodeKind::Web,
            "WEB");
    check("data.json", "{}");
    check("video.ts", "const i = 0");
    check("native.css", QByteArray::fromHex("7f454c4602010100"),
          BytecodeKind::None, "ELF");
    check("native.html", "MZtext", BytecodeKind::None, "PE");
    check("archive.js", QByteArray::fromHex("504b0304"));
    check("binary.cjs", QByteArray("const n=0;\0more", 15));
    check("binary.jsx", QByteArray::fromHex("fffe4100"));
    const auto cookie = QByteArray::fromHex("4d45490c0b0a0b0e");
    for (int size : {24, 88}) {
      const auto trailer = cookie + QByteArray(size - cookie.size(), '\0');
      check("archive.pkg", "payload" + trailer, BytecodeKind::Python);
      check("native.pkg", "MZ" + trailer);
      check("unrelated.pkg", trailer + "x");
    }

    QFile assembly(QStringLiteral(TEST_MANIFESTS "/Inputs/cil/Methods.dll"));
    QVERIFY(assembly.open(QIODevice::ReadOnly));
    const auto cli = assembly.readAll();
    // This PE32 fixture has its CLR directory at 0x168 and the .text
    // section maps RVA 0x2008 to the CLI header at file offset 0x208.
    QVERIFY(cli.size() >= 0x250);
    check("renamed.bin", cli, BytecodeKind::Cil, "CIL");
    check("renamed.js", cli, BytecodeKind::Cil, "CIL");
    // Shift its directory and section tables to the PE32+ offsets, within
    // the existing header padding, without moving the section data.
    auto plus = cli;
    plus.replace(0x108, 0xf8, cli.mid(0xf8, 0xf8));
    plus.replace(0x84, 2, QByteArray::fromHex("6486"));
    plus[0x94] = char(0xf0);
    plus[0x99] = 2;
    plus[0x104] = 16;
    check("renamed.exe", plus, BytecodeKind::Cil, "CIL");
    for (auto offset : {0x3c, 0x80, 0x94, 0x98, 0xf4, 0x168, 0x16c, 0x208}) {
      auto damaged = cli;
      damaged.replace(offset, 4, QByteArray(4, '\0'));
      check("native.dll", damaged, BytecodeKind::None, "PE");
    }
    check("short.exe", cli.left(0x210), BytecodeKind::None, "PE");
    // Quick Start should not walk sections or load the whole image merely
    // to draw the badge of an ordinary PE. Count reads beyond the signature.
    const auto bounded = [](const QByteArray &image, BytecodeKind expected,
                            int maxReads, std::size_t maxBytes) {
      const std::string_view bytes(image.constData(), image.size());
      int reads = 0;
      std::size_t requested = 0;
      bool outside = false;
      const auto input = neverd::script::probe(
          bytes.substr(0, 8), "dll", bytes.size(),
          [&](auto offset, char *out, std::size_t count) {
            ++reads;
            requested += count;
            if (offset > bytes.size() || count > bytes.size() - offset) {
              outside = true;
              return false;
            }
            return bytes.copy(out, count, offset) == count;
          });
      QCOMPARE(input.Reader, expected);
      QVERIFY(!outside);
      QVERIFY(reads <= maxReads);
      QVERIFY(requested <= maxBytes);
    };
    bounded(cli, BytecodeKind::Cil, 4, 452);
    auto native = cli;
    native.replace(0x168, 8, QByteArray(8, '\0'));
    bounded(native, BytecodeKind::None, 2, 260);
    native.replace(0x3c, 4, QByteArray(4, char(0xff)));
    bounded(native, BytecodeKind::None, 1, 4);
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
    QVERIFY(!bench.action(ActionId::JumpAnywhere)->isEnabled());
    QVERIFY(bench.action(ActionId::JumpFunction)->isEnabled());
    method->setCurrentIndex(0);
    QVERIFY(bench.action(ActionId::JumpAnywhere)->isEnabled());
    QVERIFY(source->allText().contains("super();"));
  }

  void jumpByDisplayedLineAndPC() {
    Workbench bench;
    bench.window.openFile(bench.write(
        "Sample.class", fixture("jvm/fixtures/classes", "java-17")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *code = bench.source();
    auto *listing = bench.listing();
    QVERIFY(listing);
    QVERIFY(bench.action(ActionId::JumpAnywhere)->isEnabled());
    QVERIFY(!bench.action(ActionId::JumpByName)->isEnabled());
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    QTest::keyClick(code, Qt::Key_Right);
    QCOMPARE(code->cursorColumn(), 1);
    QTest::keyClick(code, Qt::Key_G);
    QPointer<QDialog> dialog =
        bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog && dialog->isVisible() && !dialog->isModal());
    auto *field = dialog->findChild<QLineEdit *>();
    auto *buttons = dialog->findChild<QDialogButtonBox *>();
    QVERIFY(field && buttons);
    QTRY_VERIFY(field->hasFocus());
    auto *jump = buttons->button(QDialogButtonBox::Ok);
    QVERIFY(jump);
    for (const auto *bad : {"", "0", "-1", "0x3", "999999999999999999999"}) {
      field->setText(bad);
      QVERIFY(!jump->isEnabled());
    }
    field->setText(QString::number(code->lineCount() + 1));
    QVERIFY(!jump->isEnabled());
    QTest::keyClick(field, Qt::Key_Return);
    QVERIFY(dialog && dialog->isVisible());
    QCOMPARE(code->cursorLine(), 0);
    field->setText("3");
    QVERIFY(jump->isEnabled());
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY(!dialog && code->hasFocus());
    QCOMPARE(code->cursorLine(), 2);
    QCOMPARE(listing->bytecodeRow(), 2);
    QCOMPARE(listing->cursorLine()->row.value("pc").toInt(), 4);
    QVERIFY(bench.action(ActionId::JumpBack)->isEnabled());
    QTest::keyClick(code, Qt::Key_Escape);
    QCOMPARE(code->cursorLine(), 0);
    QCOMPARE(code->cursorColumn(), 1);
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    QVERIFY(bench.action(ActionId::JumpForward)->isEnabled());
    QTest::keyClick(code, Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(code->cursorLine(), 2);

    // Simulate a long title containing QMenu control characters. The
    // target must stay recognizable and the tooltip keeps the whole name.
    auto *methods = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(methods);
    methods->setItemText(methods->currentIndex(),
                         "a&b\t" + QString(180, 'W') + "_method");
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    QTest::keyClick(listing, Qt::Key_G);
    dialog = bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog && dialog->isVisible());
    field = dialog->findChild<QLineEdit *>();
    buttons = dialog->findChild<QDialogButtonBox *>();
    QVERIFY(field && buttons);
    // The third row is PC 4. A row index must not resolve as an instruction.
    field->setText("0002");
    QVERIFY(!buttons->button(QDialogButtonBox::Ok)->isEnabled());
    QVERIFY(!field->accessibleDescription().isEmpty());
    bench.capture("jump-pc-gap", dialog);
    field->setText("0000");
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY(!dialog && listing->hasFocus());
    QCOMPARE(listing->bytecodeRow(), 0);
    // A cursor move updates the place we leave; it isn't another stop.
    listing->selectBytecodeRow(1);
    QTest::keyClick(listing, Qt::Key_Escape);
    QCOMPARE(listing->bytecodeRow(), 2);
    QTest::keyClick(listing, Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(listing->bytecodeRow(), 1);
    QVERIFY(!listing->currentAddress());
    QVERIFY(!code->currentAddress());
    QMenu *menu = nullptr;
    for (auto *bar : bench.window.findChildren<QToolBar *>())
      if (auto *button = qobject_cast<QToolButton *>(
              bar->widgetForAction(bench.action(ActionId::JumpBack))))
        menu = button->menu();
    QVERIFY(menu);
    emit menu->aboutToShow();
    QCOMPARE(menu->actions().size(), 2);
    QVERIFY(menu->actions().first()->text().endsWith("PC 4"));
    const auto *item = menu->actions().first();
    QVERIFY(!item->text().contains(u'\t'));
    QVERIFY(item->text().contains("a&&b"));
    QVERIFY(item->text().size() < item->statusTip().size());
    QVERIFY(item->statusTip().contains(QString(180, 'W')));
    QVERIFY(menu->actions().last()->text().endsWith(":1"));
    menu->actions().last()->trigger();
    QTRY_VERIFY(code->hasFocus());
    QCOMPARE(code->cursorLine(), 0);
    QCOMPARE(code->cursorColumn(), 1);
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    QVERIFY(bench.action(ActionId::JumpForward)->isEnabled());
  }

  void cancelJumpKeepsReader() {
    Workbench bench;
    bench.window.openFile(bench.write(
        "Sample.class", fixture("jvm/fixtures/classes", "java-17")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *listing = bench.listing();
    QVERIFY(listing);
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    const auto row = listing->bytecodeRow();
    QTest::keyClick(listing, Qt::Key_G);
    QPointer<QDialog> dialog =
        bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog);
    auto *field = dialog->findChild<QLineEdit *>();
    QVERIFY(field);
    QTRY_VERIFY(field->hasFocus());
    field->setText("99999");
    QTest::keyClick(field, Qt::Key_Escape);
    QTRY_VERIFY(!dialog && listing->hasFocus());
    QCOMPARE(listing->bytecodeRow(), row);
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
  }

  void jumpToOriginalWebLine() {
    Workbench bench;
    bench.window.openFile(bench.write(
        "demo.js",
        "// header\r\nfunction increment(n) {\r\n  return n + 1;\r\n}\r\n"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *code = bench.source();
    auto *listing = bench.listing();
    QVERIFY(listing);
    QVERIFY(bench.action(ActionId::JumpAnywhere)->isEnabled());
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    const int first = CodeTextTestAccess::gutterNumber(*code, 0);
    QVERIFY(first == 1 || first == 2);
    QTest::keyClick(code, Qt::Key_G);
    QPointer<QDialog> dialog =
        bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog);
    auto *field = dialog->findChild<QLineEdit *>();
    QVERIFY(field);
    field->setText("3");
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY(!dialog);
    QCOMPARE(code->cursorLine(), 3 - first);
    QCOMPARE(listing->bytecodeRow(), 2);
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    QTest::keyClick(listing, Qt::Key_G);
    dialog = bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog);
    field = dialog->findChild<QLineEdit *>();
    QVERIFY(field);
    field->setText("1");
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY(!dialog && listing->hasFocus());
    QCOMPARE(listing->bytecodeRow(), 0);
    // No section covers the comment. A source-only SDK shows the whole file.
    QCOMPARE(code->cursorLine(), first == 1 ? 0 : 3 - first);
    QTest::keyClick(listing, Qt::Key_Escape);
    QCOMPARE(listing->bytecodeRow(), 2);
    QCOMPARE(code->cursorLine(), 3 - first);
  }

  void jumpFunctionAndEvidenceHistory() {
    Workbench bench;
    bench.window.openFile(bench.write(
        "Sample.class", fixture("jvm/fixtures/classes", "java-17")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *code = bench.source();
    auto *view = bench.window.findChild<BytecodeView *>();
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    auto *filter = bench.window.findChild<QLineEdit *>("bytecodeFilter");
    auto *functions = bench.dock("functions");
    QVERIFY(view && method && filter && functions);
    QVERIFY(bench.action(ActionId::JumpFunction)->isEnabled());
    functions->forceClose();
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    code->setCursorLine(1);
    auto position = view->context()["document_selection"].toObject();
    position.insert("document", view->identity()["document"]);
    QTest::keyClick(code, Qt::Key_P, Qt::ControlModifier);
    QTRY_VERIFY(filter->hasFocus());
    QTest::keyClick(filter, Qt::Key_Down);
    QVERIFY(filter->hasFocus());
    QCOMPARE(method->currentIndex(), 0);
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    QTest::keyClicks(filter, "arith");
    QTest::keyClick(filter, Qt::Key_Return);
    QTRY_VERIFY(code->hasFocus());
    QVERIFY(method->currentText().startsWith("arithmetic"));
    code->setCursorLine(3);
    QCOMPARE(bench.listing()->bytecodeRow(), 4);
    view->setSynchronized(false);
    bench.listing()->selectBytecodeRow(2);
    auto outside = position;
    outside.insert("offset", 99999);
    QVERIFY(!view->locate(outside).result());
    QVERIFY(method->currentText().startsWith("arithmetic"));
    QVERIFY(view->locate(position).result());
    QCOMPARE(method->currentIndex(), 0);
    QCOMPARE(code->cursorLine(), 1);
    bench.action(ActionId::JumpBack)->trigger();
    QVERIFY(method->currentText().startsWith("arithmetic"));
    QCOMPARE(code->cursorLine(), 3);
    QCOMPARE(bench.listing()->bytecodeRow(), 2);
    bench.action(ActionId::JumpBack)->trigger();
    QCOMPARE(method->currentIndex(), 0);
    QCOMPARE(code->cursorLine(), 1);
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    QVERIFY(bench.action(ActionId::JumpForward)->isEnabled());
    QTest::keyClick(code, Qt::Key_G);
    QPointer<QDialog> dialog =
        bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog && dialog->isVisible());
    method->setCurrentIndex(2);
    QTRY_VERIFY(!dialog);
    QVERIFY(!bench.action(ActionId::JumpForward)->isEnabled());
    bench.action(ActionId::FileClose)->trigger();
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    QVERIFY(!bench.action(ActionId::JumpAnywhere)->isEnabled());
  }

  void sourceOnlyJumpNeverTreatsLabelAsAddress() {
    Workbench bench;
    bench.window.openFile(
        bench.write("hello.py", "# typed value\nL_ABC: int = 2\n"));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *code = bench.source();
    auto *listing = bench.listing();
    QVERIFY(listing);
    QVERIFY(!code->addressLabel("L_ABC"));
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    QTest::keyClick(listing, Qt::Key_G);
    QPointer<QDialog> dialog =
        bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog);
    auto *field = dialog->findChild<QLineEdit *>();
    QVERIFY(field);
    field->setText("2");
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY(!dialog && code->hasFocus());
    QCOMPARE(code->cursorLine(), 1);
    QVERIFY(!code->currentAddress());
    QVERIFY(!listing->cursorLine());
    QVERIFY(bench.action(ActionId::JumpBack)->isEnabled());
    QTest::keyClick(code, Qt::Key_G);
    dialog = bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog);
    bench.window.openFile(bench.write("next.py", "print(1)\n"));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->allText() == "print(1)", 10000);
    QTRY_VERIFY(!dialog);
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    QVERIFY(!bench.action(ActionId::JumpForward)->isEnabled());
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
    auto *view = bench.window.findChild<BytecodeView *>();
    QVERIFY(view);
    auto entry = view->context()["document_selection"].toObject();
    entry.insert("document", "python");
    const int child = box->findText("owned.child");
    QVERIFY(child >= 0);
    box->setCurrentIndex(child);
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->allText().contains("conditional"),
        10000);
    QVERIFY(bench.listing()->searchText().contains("LOAD_CONST"));
    auto other = view->context()["document_selection"].toObject();
    other.insert("document", "python");
    QVERIFY(entry["component"] != other["component"]);
    auto local = other;
    local["offset"] = 1;
    QVERIFY(view->locate(local).result());
    QVERIFY(bench.action(ActionId::JumpBack)->isEnabled());
    auto *filter = bench.window.findChild<QLineEdit *>("bytecodeFilter");
    QVERIFY(filter);
    filter->setText("mismatch");
    QVERIFY(view->locate(entry).result());
    QVERIFY(filter->text().isEmpty());
    QVERIFY(bench.action(ActionId::JumpBack)->isEnabled());
    QVERIFY(view->stops(false).first().contains("owned.child"));
    QVERIFY(!bench.action(ActionId::JumpForward)->isEnabled());
    QCOMPARE(box->currentText(), QString("entry"));
    QVERIFY(bench.source());
    QCOMPARE(bench.source()->allText(), first);
    // Re-read the correct member and the actual line, not just its root.
    bench.action(ActionId::JumpBack)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(box->currentIndex(), child, 10000);
    const auto restored = view->context()["document_selection"].toObject();
    QCOMPARE(restored["component"], other["component"]);
    QCOMPARE(restored["function"], other["function"]);
    QCOMPARE(restored["view"], other["view"]);
    QCOMPARE(restored["offset"].toInt(-1), 1);
    bench.action(ActionId::JumpForward)->trigger();
    QTRY_COMPARE(box->currentText(), QString("entry"));
    QCOMPARE(bench.source()->allText(), first);
    const auto stops = view->stops(false);
    // A non-initial member is re-read. Its existence isn't proof that a
    // requested row exists. Wait for verification before acknowledging it.
    QLocalSocket peer;
    peer.connectToServer(bench.window.instanceServer().serverName());
    QTRY_COMPARE(peer.state(), QLocalSocket::ConnectedState);
    peer.write("{\"cmd\":\"get_info\"}\n");
    QTRY_VERIFY(peer.canReadLine());
    auto request =
        QJsonDocument::fromJson(peer.readLine()).object()["reader"].toObject();
    QVERIFY(!request.isEmpty());
    request["cmd"] = "handoff";
    request["kind"] = "document";
    auto outside = other;
    outside["offset"] = 99999;
    request["position"] = outside;
    peer.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    QTRY_VERIFY_WITH_TIMEOUT(peer.canReadLine(), 10000);
    QCOMPARE(
        QJsonDocument::fromJson(peer.readLine()).object()["status"].toString(),
        QString("rejected"));
    QCOMPARE(box->currentText(), QString("entry"));
    QCOMPARE(bench.source()->allText(), first);
    QCOMPARE(view->stops(false), stops);

    request["position"] = other;
    peer.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    QTRY_VERIFY_WITH_TIMEOUT(peer.canReadLine(), 10000);
    QCOMPARE(
        QJsonDocument::fromJson(peer.readLine()).object()["status"].toString(),
        QString("revealed"));
    QCOMPARE(box->currentIndex(), child);
    QVERIFY(bench.source()->allText().contains("conditional"));
    other["component"] = 123456;
    QVERIFY(!view->locate(other).result());
    QCOMPARE(box->currentIndex(), child);
    bench.action(ActionId::JumpBack)->trigger();
    QTRY_COMPARE(box->currentText(), QString("entry"));
    QCOMPARE(view->stops(false), stops);
  }

  void memberHistoryVerifiesBeforeReplacing() {
    Workbench bench;
    const auto bytes = fixture("python/fixtures/artifacts", "owned.pkg");
    const auto path = bench.write("owned.pkg", bytes);
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *box = bench.window.findChild<QComboBox *>("bytecodeComponent");
    auto *view = bench.window.findChild<BytecodeView *>();
    QVERIFY(box && view);
    const int child = box->findText("owned.child");
    QVERIFY(child >= 0);
    const auto entry = bench.source()->allText();
    box->setCurrentIndex(child);
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->allText().contains("conditional"),
        10000);
    QVERIFY(view->canGoBack());
    bench.action(ActionId::JumpBack)->trigger();
    QTRY_COMPARE(box->currentText(), QString("entry"));
    const auto forward = view->stops(true);
    QCOMPARE(forward.size(), 1);
    QSignalSpy notice(view, &BytecodeView::notice);
    QCOMPARE(bench.write("owned.pkg",
                         fixture("python/fixtures/artifacts", "members.pyz")),
             path);
    bench.action(ActionId::JumpForward)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!notice.isEmpty(), 10000);
    QCOMPARE(box->currentText(), QString("entry"));
    QCOMPARE(bench.source()->allText(), entry);
    QVERIFY(!view->canGoBack());
    QCOMPARE(view->stops(true), forward);
    // The failed stop wasn't consumed. Retry once the same file is back.
    QCOMPARE(bench.write("owned.pkg", bytes), path);
    bench.action(ActionId::JumpForward)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(box->currentIndex(), child, 10000);
    QVERIFY(!view->canGoForward());
    QVERIFY(bench.source()->allText().contains("conditional"));
  }

  void filterSupersedesPendingHistory_data() {
    QTest::addColumn<int>("key");
    QTest::newRow("open-filter") << int(Qt::Key_P);
    QTest::newRow("edit-filter") << int(Qt::Key_B);
    QTest::newRow("confirm-current-function") << int(Qt::Key_Return);
  }

  void filterSupersedesPendingHistory() {
    QFETCH(int, key);
    Workbench bench;
    bench.window.openFile(
        bench.write("multi.jar", fixture("jvm/fixtures/jars", "multi")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *view = bench.window.findChild<BytecodeView *>();
    auto *box = bench.window.findChild<QComboBox *>("bytecodeComponent");
    auto *filter = bench.window.findChild<QLineEdit *>("bytecodeFilter");
    QVERIFY(view && box && filter);
    auto *code = bench.source();
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    box->setCurrentIndex(box->findText("META-INF/versions/11/Sample.class"));
    QTRY_VERIFY_WITH_TIMEOUT(
        code->complete() && code->status().contains("Java 11"), 10000);
    bench.action(ActionId::JumpBack)->trigger();
    QTRY_VERIFY(code->hasFocus() && code->status().contains("Java 8"));
    const auto forward = view->stops(true);
    QCOMPARE(forward.size(), 1);
    if (key != Qt::Key_P) {
      QTest::keyClick(code, Qt::Key_P, Qt::ControlModifier);
      QTRY_VERIFY(filter->hasFocus());
    }
    auto &queries = bench.session.queries();
    QTRY_VERIFY(!queries.hasPending());
    // Queue the member read and interact before yielding to its delivery.
    bench.action(ActionId::JumpForward)->trigger();
    QVERIFY(queries.hasPending());
    if (key == Qt::Key_P)
      QTest::keyClick(code, Qt::Key_P, Qt::ControlModifier);
    else if (key == Qt::Key_B)
      QTest::keyClicks(filter, "b");
    else
      QTest::keyClick(filter, Qt::Key_Return);
    QTRY_VERIFY(!queries.hasPending());
    QCOMPARE(box->currentText(), QString("Sample.class"));
    QCOMPARE(view->stops(true), forward);
    QVERIFY(!view->canGoBack());
    QCOMPARE(filter->text(), key == Qt::Key_B ? QString("b") : QString());
    QTRY_VERIFY(key == Qt::Key_Return ? code->hasFocus() : filter->hasFocus());
  }

  void filterWhileLoadingMember() {
    Workbench bench;
    bench.window.openFile(
        bench.write("multi.jar", fixture("jvm/fixtures/jars", "multi")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *box = bench.window.findChild<QComboBox *>("bytecodeComponent");
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    auto *filter = bench.window.findChild<QLineEdit *>("bytecodeFilter");
    auto *tree = bench.window.findChild<QTreeView *>("bytecodeList");
    QVERIFY(box && method && filter && tree);
    filter->setFocus();
    QTRY_VERIFY(filter->hasFocus());
    box->setCurrentIndex(box->findText("META-INF/versions/11/Sample.class"));
    QVERIFY(bench.session.queries().hasPending());
    QTest::keyClicks(filter, "bucket");
    QTRY_VERIFY(!bench.session.queries().hasPending());
    QVERIFY(bench.source() && bench.source()->status().contains("Java 11"));
    QCOMPARE(filter->text(), QString("bucket"));
    QCOMPARE(tree->model()->rowCount(), 1);
    QVERIFY(!method->currentText().startsWith("bucket"));
    QTest::keyClick(filter, Qt::Key_Return);
    QVERIFY(method->currentText().startsWith("bucket"));
  }

  void nativeAndScriptAreIndependent() {
    Workbench bench;
    const auto jumpTip = bench.action(ActionId::JumpAnywhere)->statusTip();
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
    QVERIFY(bench.action(ActionId::JumpAnywhere)->statusTip() != jumpTip);
    bench.window.openFile(native);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), 15000);
    QVERIFY(bench.listing());
    QVERIFY(!bench.listing()->displaysBytecode());
    QCOMPARE(bench.action(ActionId::JumpAnywhere)->statusTip(), jumpTip);
    QVERIFY(!bench.source());
    QVERIFY(bench.window.findChild<QTreeView *>("functionsList")->isVisible());
    QVERIFY(!bench.window.findChild<QTreeView *>("bytecodeList")->isVisible());
  }

  void restartKeepsDocument_data() {
    QTest::addColumn<bool>("nativeFirst");
    QTest::newRow("after a native project") << true;
    QTest::newRow("document only") << false;
  }

  void restartKeepsDocument() {
    QFETCH(bool, nativeFirst);
    Workbench bench;
    if (nativeFirst) {
      const auto native = bench.write(
          "owned.so", fixture("python/fixtures/artifacts", "owned.so"));
      bench.window.openFile(native);
      QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), 15000);
    }
    const auto path =
        bench.write("Sample.class", fixture("jvm/fixtures/classes", "java-17"));
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source() && bench.session.connected() &&
                                 bench.source()->language() == "java",
                             15000);
    auto *listing = bench.listing();
    QVERIFY(listing && listing->displaysBytecode());
    listing->selectBytecodeRow(1);
    const auto text = bench.source()->allText();
    const auto recent = QSettings().value(settings::RecentFiles);
    const auto title = bench.window.windowTitle();
    QVERIFY(title.contains(path));
    QSignalSpy opened(&bench.session, &Session::opened);
    auto *restart = bench.action(ActionId::OptionsRestartWorker);
    QVERIFY(restart->isEnabled());
    restart->trigger();
    QVERIFY(!bench.session.connected());
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.connected() && !bench.session.opening(), 15000);
    QCOMPARE(opened.size(), 0);
    QVERIFY(!bench.session.loaded());
    QVERIFY(bench.source());
    QCOMPARE(bench.source()->allText(), text);
    QVERIFY(listing->displaysBytecode());
    QCOMPARE(listing->bytecodeRow(), 1);
    QCOMPARE(bench.window.windowTitle(), title);
    QCOMPARE(QSettings().value(settings::RecentFiles), recent);
    QVERIFY(bench.action(ActionId::FileClose)->isEnabled());
  }

  void restartReopensOnlyAnActiveNativeProject() {
    Workbench bench;
    const auto native = bench.write(
        "owned.so", fixture("python/fixtures/artifacts", "owned.so"));
    bench.window.openFile(native);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded(), 15000);
    QSignalSpy opened(&bench.session, &Session::opened);
    auto *restart = bench.action(ActionId::OptionsRestartWorker);
    restart->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 15000);
    QCOMPARE(bench.session.projectPath(), native);
    bench.action(ActionId::FileClose)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        !bench.session.loaded() && bench.session.connected(), 15000);
    restart->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.session.connected() && !bench.session.opening(), 15000);
    QCOMPARE(opened.size(), 1);
    QVERIFY(!bench.session.loaded());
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
    QTest::keyClick(tree, Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(filter->hasFocus());
    QVERIFY(!bench.window.findChild<QDialog *>("findInViewDialog"));
    QTest::keyClicks(filter, "bucket");
    QTest::keyClick(filter, Qt::Key_Return);
    QVERIFY(bench.listing()->searchText().contains("lookupswitch"));
    QCOMPARE(tree->model()->rowCount(), 1);
  }

  void findInDocumentPanes() {
    Workbench bench;
    bench.window.openFile(bench.write(
        "Sample.class", fixture("jvm/fixtures/classes", "java-17")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *listing = bench.listing();
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(listing && method);
    QVERIFY(!bench.action(ActionId::SearchText)->isEnabled());
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    QTest::keyClick(listing, Qt::Key_F, Qt::ControlModifier);
    QPointer<QDialog> dialog =
        bench.window.findChild<QDialog *>("findInViewDialog");
    QVERIFY(dialog && dialog->isVisible());
    auto *field = dialog->findChild<QLineEdit *>("findInViewText");
    auto *scope = dialog->findChild<QLabel *>("findInViewScope");
    auto *status = dialog->findChild<QLabel *>("findInViewStatus");
    auto *next = dialog->findChild<QPushButton *>("findInViewNext");
    QVERIFY(field && scope && status && next);
    QVERIFY(scope->text().startsWith("Bytecode:"));
    QTRY_VERIFY(field->hasFocus());
    field->setText("invokespecial");
    QTRY_COMPARE(listing->selectedText(), QString("invokespecial"));
    QVERIFY(!bench.action(ActionId::JumpBack)->isEnabled());
    bench.capture("find-bytecode", dialog);
    method->setCurrentIndex(
        method->findText("sampleNative", Qt::MatchStartsWith));
    QCOMPARE(status->text(), QString("No searchable text available"));
    QVERIFY(!next->isEnabled());
    method->setCurrentIndex(0);
    QTRY_VERIFY(next->isEnabled());

    // A new document reuses both docks, but not the previous search.
    bench.window.openFile(
        bench.write("demo.js", "// start\nconst value = 7;\n"));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->allText().contains("value"), 10000);
    QTRY_VERIFY(!dialog);
    auto *code = bench.source();
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    QTest::keyClick(code, Qt::Key_F, Qt::ControlModifier);
    dialog = bench.window.findChild<QDialog *>("findInViewDialog");
    QVERIFY(dialog);
    field = dialog->findChild<QLineEdit *>("findInViewText");
    scope = dialog->findChild<QLabel *>("findInViewScope");
    QVERIFY(field && scope && scope->text().startsWith("Source:"));
    QTRY_VERIFY(field->hasFocus());
    field->setText("value");
    QTRY_COMPARE(code->selectedText(), QString("value"));
    QTest::keyClick(field, Qt::Key_Escape);
    QTRY_VERIFY(!dialog && code->hasFocus());
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    QTest::keyClick(listing, Qt::Key_F, Qt::ControlModifier);
    dialog = bench.window.findChild<QDialog *>("findInViewDialog");
    QVERIFY(dialog);
    field = dialog->findChild<QLineEdit *>("findInViewText");
    scope = dialog->findChild<QLabel *>("findInViewScope");
    QVERIFY(field && scope && scope->text().startsWith("Original source:"));
    field->setText("start");
    QTRY_COMPARE(listing->selectedText(), QString("start"));
    QVERIFY(!listing->currentAddress());
    bench.capture("find-original", dialog);
    bench.action(ActionId::FileClose)->trigger();
    QTRY_VERIFY(!dialog);
  }

  void instructionHandoffKeepsFunctionsClosed_data() {
    QTest::addColumn<bool>("floating");
    QTest::newRow("tabbed") << false;
    QTest::newRow("floating") << true;
  }

  void instructionHandoffKeepsFunctionsClosed() {
    QFETCH(bool, floating);
    Workbench bench;
    bench.window.openFile(bench.write(
        "Sample.class", fixture("jvm/fixtures/classes", "java-17")));
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *view = bench.window.findChild<BytecodeView *>();
    auto *functions = bench.dock("functions");
    auto *assembly = bench.dock("disassembly-a");
    auto *pseudo = bench.dock("pseudocode-a");
    auto *code = bench.source();
    auto *listing = bench.listing();
    QVERIFY(view && functions && assembly && pseudo && listing);
    functions->forceClose();
    if (floating) {
      assembly->setFloating(true);
      QTRY_VERIFY(listing->window() != &bench.window && listing->isVisible());
      listing->window()->resize(680, 490);
      bench.window.activateWindow();
    } else {
      assembly->addDockWidgetAsTab(pseudo);
      pseudo->setAsCurrentTab();
      QTRY_VERIFY(!listing->isVisible());
    }
    auto *owner = listing->window();
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    auto position = view->context()["document_selection"].toObject();
    position["document"] = view->identity()["document"];
    position["view"] = "instructions";
    position["offset"] = 2;

    QLocalSocket peer;
    peer.connectToServer(bench.window.instanceServer().serverName());
    QTRY_COMPARE(peer.state(), QLocalSocket::ConnectedState);
    peer.write("{\"cmd\":\"get_info\"}\n");
    QTRY_VERIFY(peer.canReadLine());
    auto request =
        QJsonDocument::fromJson(peer.readLine()).object()["reader"].toObject();
    QVERIFY(!request.isEmpty());
    request["cmd"] = "handoff";
    request["kind"] = "document";
    request["position"] = position;
    peer.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    QTRY_VERIFY(peer.canReadLine());
    QCOMPARE(
        QJsonDocument::fromJson(peer.readLine()).object()["status"].toString(),
        QString("revealed"));
    QTRY_VERIFY(listing->isVisible() && listing->hasFocus());
    QCOMPARE(listing->bytecodeRow(), 2);
    const auto shown = view->context()["document_selection"].toObject();
    QCOMPARE(shown["view"].toString(), QString("instructions"));
    QCOMPARE(shown["offset"].toInt(-1), 2);
    QVERIFY(!functions->isOpen());
    QCOMPARE(listing->window(), owner);
    bench.capture(floating ? "floating-handoff" : "tabbed-handoff", owner);
    QTest::keyClick(listing, Qt::Key_Escape);
    QTRY_VERIFY(code->isVisible() && code->hasFocus());
    QCOMPARE(code->cursorLine(), 0);
    QTest::keyClick(code, Qt::Key_Return, Qt::ControlModifier);
    QTRY_VERIFY(listing->isVisible() && listing->hasFocus());
    QCOMPARE(listing->bytecodeRow(), 2);
    QCOMPARE(listing->window(), owner);
    QVERIFY(!functions->isOpen());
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
    bench.listing()->setFocus();
    QTRY_VERIFY(bench.listing()->hasFocus());
    component->setCurrentIndex(component->findText("Sample.java"));
    QTRY_VERIFY_WITH_TIMEOUT(
        bench.source() && bench.source()->allText().contains("class Sample"),
        10000);
    QCOMPARE(method->count(), 1);
    QVERIFY(bench.listing()->searchText().isEmpty());
    auto *view = bench.window.findChild<BytecodeView *>();
    QVERIFY(view);
    const auto onlySource = view->context()["document_selection"].toObject();
    QCOMPARE(onlySource["view"].toString(), QString("source"));
    QCOMPARE(onlySource["offset"].toInt(-1), bench.source()->cursorLine());
    QCOMPARE(onlySource["component_name"].toString(), QString("Sample.java"));
    QVERIFY(!onlySource.contains("pc"));
    QSignalSpy changes(view, &BytecodeView::positionChanged);
    bench.source()->setCursorLine(1);
    QVERIFY(!changes.isEmpty());
    QCOMPARE(view->context()["document_selection"].toObject()["offset"].toInt(),
             1);
    // The same Java method name and PC occur in both releases. History
    // must keep the member and the pane, not just the method index.
    QVERIFY(view->canGoBack());
    const auto last = view->stops(false).first();
    QVERIFY(last.contains("versions/11/Sample.class"));
    QVERIFY(last.contains("bucket"));
    QVERIFY(last.endsWith("PC 31"));
    bench.capture("member-source");
    bench.action(ActionId::JumpBack)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(component->currentText(),
                              QString("META-INF/versions/11/Sample.class"),
                              10000);
    QVERIFY(method->currentText().startsWith("bucket"));
    QTRY_VERIFY(bench.listing()->hasFocus());
    QCOMPARE(bench.listing()->bytecodeRow(), 4);
    QCOMPARE(bench.source()->cursorLine(), 5);
    bench.capture("member-return");
    bench.action(ActionId::JumpForward)->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(component->currentText(), QString("Sample.java"),
                              10000);
    QTRY_VERIFY(bench.source() && bench.source()->hasFocus());
    QCOMPARE(bench.source()->cursorLine(), 1);
    component->setCurrentIndex(component->findText("Sample.class"));
    QTRY_VERIFY(bench.source() &&
                bench.listing()->searchText().contains("invokespecial"));
    QCOMPARE(method->count(), 8);
  }

  void copyFeedbackBelongsToTheCurrentPaneAndBody() {
    Workbench bench;
    const auto file =
        bench.write("Sample.class", fixture("jvm/fixtures/classes", "java-17"));
    bench.window.openFile(file);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    auto *listing =
        bench.window.findChild<QToolButton *>("bytecodeCopyListing");
    auto *source = bench.window.findChild<QToolButton *>("bytecodeCopySource");
    auto *save = bench.window.findChild<QToolButton *>("bytecodeSaveSource");
    auto *method = bench.window.findChild<QComboBox *>("bytecodeMethod");
    QVERIFY(listing && source && save && method);
    for (auto *tool : {listing, source, save}) {
      QVERIFY(tool->isVisible() && tool->isEnabled());
      QVERIFY(tool->focusPolicy() & Qt::TabFocus);
      QVERIFY(tool->width() >= 28 && tool->height() >= 28);
      QCOMPARE(tool->size(), listing->size());
      QCOMPARE(tool->toolTip(), tool->accessibleName());
    }
    const auto glyph = [](QToolButton *tool) {
      return tool->icon().pixmap(QSize(16, 16), 1.0).toImage();
    };
    const auto idle = glyph(listing);
    const auto sourceName = source->accessibleName();
    QCOMPARE(glyph(source), idle);
    QVERIFY(idle != glyph(save));
    const auto position = method->geometry();
    QTest::mouseMove(listing, listing->rect().center());
    bench.capture("copy-hover");
    QTest::mouseClick(listing, Qt::LeftButton);
    QCOMPARE(QApplication::clipboard()->text(), bench.listing()->searchText());
    const auto done = glyph(listing);
    QVERIFY(idle != done);
    QCOMPARE(glyph(source), idle);
    QVERIFY(!listing->accessibleDescription().isEmpty());
    QTest::mouseMove(bench.source()->viewport(), QPoint(12, 12));
    bench.capture("copy-listing");
    source->setFocus(Qt::TabFocusReason);
    QTest::keyClick(source, Qt::Key_Space);
    QCOMPARE(QApplication::clipboard()->text().trimmed(),
             bench.source()->allText().trimmed());
    QCOMPARE(glyph(source), done);
    QCOMPARE(glyph(listing), idle);
    QVERIFY(listing->accessibleDescription().isEmpty());
    bench.capture("copy-source");
    // Another copy restarts the acknowledgement, not the button identity.
    source->click();
    QCOMPARE(glyph(source), done);
    QCOMPARE(source->accessibleName(), sourceName);
    QCOMPARE(source->accessibleDescription(), source->toolTip());
    QCOMPARE(method->geometry(), position);
    QTRY_COMPARE_WITH_TIMEOUT(glyph(source), idle, 3000);
    QCOMPARE(source->toolTip(), sourceName);
    QVERIFY(source->accessibleDescription().isEmpty());
    source->click();
    QCOMPARE(glyph(source), done);
    method->setCurrentIndex((method->currentIndex() + 1) % method->count());
    QCOMPARE(glyph(source), idle);
    QVERIFY(source->accessibleDescription().isEmpty());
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
    QVERIFY(!bench.action(ActionId::JumpAnywhere)->isEnabled());
    QVERIFY(!bench.action(ActionId::JumpFunction)->isEnabled());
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

  void startupDocumentSupersedesPendingPrompt_data() {
    QTest::addColumn<bool>("askLoader");
    QTest::newRow("native debug information") << false;
    QTest::newRow("ask loader") << true;
  }

  void startupDocumentSupersedesPendingPrompt() {
    QFETCH(bool, askLoader);
    Workbench bench(false);
    const auto first =
        askLoader ? bench.write("first.lua", "return 1\n")
                  : bench.write("owned.so", fixture("python/fixtures/artifacts",
                                                    "owned.so"));
    const auto last = bench.write("last.py", "print(42)\n");
    QVERIFY(!first.isEmpty() && !last.isEmpty());
    // Neither deferred startup prompt should overwrite the user's newer open
    // when the first worker handshake arrives.
    QVERIFY(bench.session.starting());
    if (askLoader)
      bench.window.askHowToLoad(first);
    else
      bench.window.openFile(first);
    bench.window.openFile(last);
    QTRY_VERIFY_WITH_TIMEOUT(bench.session.loaded() || bench.source(), 15000);
    QVERIFY(!bench.session.loaded());
    QVERIFY(bench.source());
    QCOMPARE(bench.source()->language(), QStringLiteral("python"));
    QVERIFY(bench.window.windowTitle().contains(last));
    const auto recent = QSettings().value(settings::RecentFiles).toStringList();
    QCOMPARE(recent.first(), last);
    QVERIFY(!recent.contains(first));
  }

  void recentDocumentReplacedByDirectory() {
    Workbench bench;
    const auto path = bench.write("page.js", "const value = 1;\n");
    bench.window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(bench.source(), 10000);
    bench.action(ActionId::FileClose)->trigger();
    QVERIFY(QFile::remove(path));
    QVERIFY(QDir().mkdir(path));
    int requests = 0;
    QuickStartDialog start([&](QWidget *) {
      ++requests;
      return QString();
    });
    start.show();
    auto *list = start.findChild<QListWidget *>("quickStartRecent");
    auto *choose = start.findChild<QToolButton *>("quickStartChooseFile");
    QVERIFY(list && choose && list->currentItem());
    QCOMPARE(list->currentItem()->text(), QStringLiteral("page.js"));
    QVERIFY(choose->isVisible());
    QTest::keyClick(list, Qt::Key_Return);
    QCOMPARE(requests, 1);
    QVERIFY(start.isVisible());
    QCOMPARE(start.start(), QuickStartDialog::Start::None);
    QCOMPARE(list->currentRow(), 0);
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
    for (const auto *key :
         {"bytecodeCopyListing", "bytecodeCopySource", "bytecodeSaveSource"}) {
      auto *button = bench.window.findChild<QToolButton *>(key);
      QVERIFY(button && button->isVisible());
      const auto glyph = button->icon().pixmap(QSize(16, 16), 1.0).toImage();
      const auto ink = style.chrome("IconInline");
      QVERIFY(ink.isValid());
      int pixels = 0;
      for (int y = 0; y < glyph.height(); ++y)
        for (int x = 0; x < glyph.width(); ++x)
          if (glyph.pixelColor(x, y) == ink)
            ++pixels;
      QVERIFY(pixels >= 8);
    }
    const auto top = [&](QWidget *view) {
      return view->mapTo(&bench.window, QPoint()).y();
    };
    QTRY_COMPARE(top(bench.listing()->viewport()),
                 top(bench.source()->viewport()));
    bench.capture(QString::fromLatin1(QTest::currentDataTag()));
    // The lens is part of the filter, not an inert action sitting on top
    // of the edit. Test the actual hit target including mirrored layouts.
    auto *filter = bench.window.findChild<QLineEdit *>("bytecodeFilter");
    QVERIFY(filter && filter->isVisible());
    tree->setFocus();
    QTRY_VERIFY(tree->hasFocus());
    constexpr int lens = ::neverd::limits::gui_config::kTitleBarCenterPadding +
                         ::neverd::limits::gui_config::kTitleBarLensSize / 2;
    const QPoint point(filter->isRightToLeft() ? filter->width() - lens : lens,
                       filter->height() / 2);
    QTest::mouseClick(bench.window.windowHandle(), Qt::LeftButton, {},
                      filter->mapTo(&bench.window, point));
    QTRY_VERIFY(filter->hasFocus());
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_Down);
    QCOMPARE(box->currentIndex(), 1);
    QVERIFY(bench.source()->allText().contains("return"));
    QVERIFY(bench.listing()->searchReady());
    QCOMPARE(bench.source()->language(), QString("python"));
    auto *code = bench.source();
    code->setFocus();
    QTRY_VERIFY(code->hasFocus());
    QTest::keyClick(code, Qt::Key_G);
    QPointer<QDialog> dialog =
        bench.window.findChild<QDialog *>("documentJump");
    QVERIFY(dialog && dialog->isVisible());
    auto *field = dialog->findChild<QLineEdit *>();
    QVERIFY(field && !field->accessibleName().isEmpty());
    QTRY_VERIFY(field->hasFocus());
    const auto tag = QString::fromLatin1(QTest::currentDataTag());
    bench.capture("jump-line-" + tag, dialog);
    field->setText("0");
    QVERIFY(!field->accessibleDescription().isEmpty());
    bench.capture("jump-line-error-" + tag, dialog);
    QTest::keyClick(field, Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    QCOMPARE(box->currentIndex(), 1);
  }
};

QTEST_MAIN(BytecodeTests)
#include "BytecodeTests.moc"
