// Real workbench, worker and engine: Y edits locals and global objects.
#include "CodeView.h"
#include "DisassemblyView.h"
#include "Docking.h"
#include "GraphView.h"
#include "ListingView.h"
#include "MainWindow.h"
#include "OutputWindow.h"
#include "PaintCheck.h"
#include "Session.h"
#include "SetTypeDialog.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QDataStream>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFontInfo>
#include <QInputDialog>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

using namespace neverd::gui;

namespace {
QString fixture(const QTemporaryDir &Directory, const QByteArray &Override = {},
                quint32 Permissions = 5) {
  const QByteArray Code =
      Override.isEmpty()
          ? QByteArray::fromHex(
                "53e80f0000004889c38b43040343085bc3909090904889f8c3")
          : Override;
  QByteArray Bytes;
  QDataStream Out(&Bytes, QIODevice::WriteOnly);
  Out.setByteOrder(QDataStream::LittleEndian);
  const QByteArray Ident =
      QByteArray::fromHex("7f454c46020101000000000000000000");
  Out.writeRawData(Ident.constData(), Ident.size());
  Out << quint16(2) << quint16(62) << quint32(1) << quint64(0x400078)
      << quint64(64) << quint64(0) << quint32(0) << quint16(64) << quint16(56)
      << quint16(1) << quint16(64) << quint16(0) << quint16(0);
  Out << quint32(1) << Permissions << quint64(0) << quint64(0x400000)
      << quint64(0x400000) << quint64(120 + Code.size())
      << quint64(120 + Code.size()) << quint64(4096);
  Bytes += Code;
  const QString Path = Directory.filePath(QStringLiteral("source-types.elf"));
  QFile File(Path);
  return File.open(QIODevice::WriteOnly) && File.write(Bytes) == Bytes.size()
             ? Path
             : QString();
}
// Navigation and presentation cases need a stable user-owned entry before
// the first view asks discovery for it. Function creation has separate tests.
QString createdFunctionFixture(const QTemporaryDir &Directory,
                               const QByteArray &Code,
                               quint32 Permissions = 5) {
  const QString Path = fixture(Directory, Code, Permissions);
  if (Path.isEmpty() || !QDir().mkpath(Path + ".neverd"))
    return {};
  QFile Functions(Path + ".neverd/functions.json");
  const QByteArray State = R"json([{"addr":"0x400078","state":"created"}])json";
  return Functions.open(QIODevice::WriteOnly) &&
                 Functions.write(State) == State.size()
             ? Path
             : QString();
}
// A symbol gives LLVM C the exact global object rather than an anonymous
// byte range covering the entire load segment.
bool nameGlobalObject(const QString &Path) {
  QFile File(Path);
  if (!File.open(QIODevice::ReadWrite))
    return false;
  QByteArray Bytes = File.readAll();
  while (Bytes.size() % 8)
    Bytes += '\0';
  const quint64 Symbols = Bytes.size();
  QByteArray Extra;
  QDataStream Out(&Extra, QIODevice::WriteOnly);
  Out.setByteOrder(QDataStream::LittleEndian);
  Out << quint64(0) << quint64(0) << quint64(0);
  Out << quint32(1) << quint8(0x11) << quint8(0) << quint16(1)
      << quint64(0x4000B8) << quint64(8);
  const quint64 Strings = Symbols + Extra.size();
  const QByteArray Names("\0GlobalRoot\0", 12);
  Out.writeRawData(Names.constData(), Names.size());
  while ((Symbols + Extra.size()) % 8)
    Out << quint8(0);
  const quint64 Sections = Symbols + Extra.size();
  const auto Section = [&](quint32 Type, quint64 Flags, quint64 Address,
                           quint64 Offset, quint64 Size, quint32 Link,
                           quint32 Info, quint64 Align, quint64 Entry) {
    Out << quint32(0) << Type << Flags << Address << Offset << Size << Link
        << Info << Align << Entry;
  };
  Section(0, 0, 0, 0, 0, 0, 0, 0, 0);
  Section(1, 3, 0x4000B8, 0xB8, 8, 0, 0, 8, 0);
  Section(1, 6, 0x400078, 0x78, 11, 0, 0, 1, 0);
  Section(2, 0, 0, Symbols, 48, 4, 1, 8, 24);
  Section(3, 0, 0, Strings, Names.size(), 0, 0, 1, 0);
  Bytes += Extra;
  QDataStream Header(&Bytes, QIODevice::ReadWrite);
  Header.setByteOrder(QDataStream::LittleEndian);
  Header.device()->seek(40);
  Header << Sections;
  Header.device()->seek(60);
  Header << quint16(5);
  return File.seek(0) && File.write(Bytes) == Bytes.size();
}
} // namespace

class SourceVariableTypesTests : public QObject {
  Q_OBJECT
  QTemporaryDir Settings;
  quint64 StalePaints = 0;
private slots:
  void init() { StalePaints = PaintCheck::stalePaints(); }

  void cleanup() {
    // No view kept a row that another state of it had painted.
    QCOMPARE(PaintCheck::stalePaints(), StalePaints);
  }

  void initTestCase() {
    // The views that repaint rows of themselves are compared, at each paint,
    // with all of themselves painted afresh.
    PaintCheck::setEnabled(true);
    QCoreApplication::setOrganizationName("NeverDTests");
    QCoreApplication::setApplicationName("SourceVariableTypes");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       Settings.path());
    configureDocking();
  }
  void instructionInspectorFollowsTheDisassemblySelection() {
    QTemporaryDir Directory;
    const auto Path = createdFunctionFixture(
        Directory, QByteArray::fromHex("b82a00000083c007b803000000c3"));
    QVERIFY(!Path.isEmpty());
    // An inspector opens on the page the user left the last one on, and on
    // the explanation where there was none.
    QSettings().remove(QStringLiteral("inspector/page"));
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.initializeLayout();
    Window.show();
    auto *Action = Window.actions().action(ActionId::ViewInstructionIR);
    auto *Explain = Window.actions().action(ActionId::HelpInstruction);
    QCOMPARE(Action->shortcut(), QKeySequence(QStringLiteral("Shift+V")));
    QCOMPARE(Action->shortcutContext(), Qt::WidgetWithChildrenShortcut);
    // The one entry for what is known of an instruction no longer says LowIR.
    QCOMPARE(Action->text(), QStringLiteral("Inspect instruction…"));
    QVERIFY(!Action->isEnabled() && !Explain->isEnabled());
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    auto *View = Window.disassembly();
    View->navigate(0x40007d);
    View->listing()->setFocus();
    QTRY_VERIFY_WITH_TIMEOUT(View->onInstruction() &&
                                 View->currentAddress() == 0x40007d &&
                                 Action->isEnabled() && Explain->isEnabled(),
                             30000);
    // The context menu has the inspector, and no second entry that explains.
    bool InContextMenu = false;
    bool ExplainInContextMenu = true;
    QTimer::singleShot(0, this, [&] {
      if (auto *Menu =
              qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
        InContextMenu = Menu->actions().contains(Action);
        ExplainInContextMenu = Menu->actions().contains(Explain);
        Menu->close();
      }
    });
    View->contextMenuRequested(View->mapToGlobal(View->rect().center()));
    QVERIFY(InContextMenu);
    QVERIFY(!ExplainInContextMenu);
    Window.activateWindow();
    Window.actions().action(ActionId::WindowsFocusCommand)->trigger();
    auto *Output = Window.findChild<OutputWindow *>();
    QVERIFY(Output);
    auto *Command = qobject_cast<QLineEdit *>(Output->commandLine());
    QVERIFY(Command);
    Command->setFocus();
    QTRY_VERIFY(Command->hasFocus());
    QTest::keyClick(Command, 'V', Qt::ShiftModifier);
    QCOMPARE(Command->text(), QStringLiteral("V"));
    const auto InspectorName = QStringLiteral("instructionInspectorDialog");
    QVERIFY(!View->findChild<QDialog *>(InspectorName));
    Window.activateWindow();
    View->focusContent();
    QTRY_VERIFY(View->listing()->hasFocus());
    QTest::keyClick(View->listing(), Qt::Key_V, Qt::ShiftModifier);
    auto *Dialog = View->findChild<QDialog *>(InspectorName);
    QVERIFY(Dialog && Dialog->isVisible() && !Dialog->isModal());
    auto *Tabs = Dialog->findChild<QTabWidget *>();
    auto *Body = Dialog->findChild<QTextBrowser *>("instructionExplanation");
    auto *Operations = Dialog->findChild<QTreeWidget *>("instructionLowIR");
    auto *Med = Dialog->findChild<QTreeWidget *>("instructionMedIR");
    auto *Json = Dialog->findChild<QPlainTextEdit *>();
    auto *Heading = Dialog->findChild<QLabel *>("instructionInspectorHeading");
    auto *Follow = Dialog->findChild<QCheckBox *>("instructionInspectorFollow");
    auto *Copy = Dialog->findChild<QPushButton *>("copyInstructionInspector");
    auto *CopyJson = Dialog->findChild<QPushButton *>("copyInstructionIR");
    QVERIFY(Tabs && Body && Operations && Med && Json && Heading && Follow &&
            Copy && CopyJson);
    QCOMPARE(Tabs->count(), 4);
    QCOMPARE(Dialog->windowTitle(), QStringLiteral("Instruction inspector"));
    // What the instruction does comes first, from the reference.
    QVERIFY(Tabs->currentWidget() == Body);
    QVERIFY(Heading->text().startsWith(QStringLiteral("add eax")));
    QTRY_VERIFY_WITH_TIMEOUT(
        Body->toPlainText().contains("Adds the source to the destination"),
        30000);
    QVERIFY(Copy->isVisibleTo(Dialog) && Copy->isEnabled());
    QVERIFY(!CopyJson->isVisibleTo(Dialog));
    // Then the operations the engine lifts it to.
    Tabs->setCurrentWidget(Operations);
    QTRY_VERIFY_WITH_TIMEOUT(
        !Operations
             ->findItems("INT_ADD", Qt::MatchExactly | Qt::MatchRecursive, 1)
             .isEmpty(),
        30000);
    const auto *Add =
        Operations->findItems("INT_ADD", Qt::MatchExactly, 1).value(0);
    QVERIFY(Add && !Add->parent());
    QVERIFY(!Add->icon(0).pixmap(Operations->iconSize()).isNull());
    QCOMPARE(Add->text(2), QStringLiteral("EAX"));
    QCOMPARE(Add->text(3), QStringLiteral("EAX, 0x7"));
    QVERIFY(Add->toolTip(2).contains("4 B"));
    QVERIFY(Operations->isColumnHidden(4));
    QVERIFY(Tabs->tabText(Tabs->indexOf(Operations)).startsWith("LowIR ("));
    QVERIFY(CopyJson->isVisibleTo(Dialog) && !Copy->isVisibleTo(Dialog));
    QVERIFY(CopyJson->isEnabled() && Json->toPlainText().isEmpty());
    if (QApplication::platformName() == QLatin1String("offscreen")) {
      CopyJson->click();
      const auto Copied =
          QJsonDocument::fromJson(QApplication::clipboard()->text().toUtf8())
              .object();
      QCOMPARE(addressValue(Copied.value("address")),
               std::optional<Address>(0x40007d));
      QVERIFY(Json->toPlainText().isEmpty());
    }
    // And the operations of the optimized function that descend from it: the
    // optimizer folded 0x2a + 7, so the add is a copy of 0x31.
    QVERIFY(Med->topLevelItemCount() == 0);
    Tabs->setCurrentWidget(Med);
    QTRY_VERIFY_WITH_TIMEOUT(
        !Med->findItems("COPY", Qt::MatchExactly, 1).isEmpty(), 30000);
    const auto *Folded = Med->findItems("COPY", Qt::MatchExactly, 1).value(0);
    QVERIFY(Folded);
    QVERIFY(!Folded->icon(0).pixmap(Med->iconSize()).isNull());
    QCOMPARE(Folded->text(3), QStringLiteral("0x31"));
    QVERIFY(!Folded->text(0).isEmpty());
    QVERIFY(Med->isColumnHidden(4));
    QVERIFY(Tabs->tabText(Tabs->indexOf(Med)).startsWith("MedIR ("));
    QVERIFY(Copy->isVisibleTo(Dialog) && Copy->isEnabled());
    QVERIFY(!CopyJson->isVisibleTo(Dialog));
    if (QApplication::platformName() == QLatin1String("offscreen")) {
      Copy->click();
      const auto Copied = QApplication::clipboard()->text();
      QVERIFY(Copied.contains("COPY") && Copied.contains("0x31"));
    }
    // The next instruction has its own MedIR; the page follows the cursor.
    View->navigate(0x400080);
    QTRY_VERIFY_WITH_TIMEOUT(
        Med->findItems("0x31", Qt::MatchExactly, 3).isEmpty() &&
            !Med->findItems("0x3", Qt::MatchExactly, 3).isEmpty(),
        30000);
    View->navigate(0x40007d);
    QTRY_VERIFY_WITH_TIMEOUT(
        !Med->findItems("0x31", Qt::MatchExactly, 3).isEmpty(), 30000);
    // The engine's report as it is.
    Tabs->setCurrentWidget(Json);
    const auto ReportAddress = [Json] {
      return addressValue(QJsonDocument::fromJson(Json->toPlainText().toUtf8())
                              .object()
                              .value("address"));
    };
    QTRY_COMPARE(ReportAddress(), std::optional<Address>(0x40007d));
    QVERIFY(CopyJson->isVisibleTo(Dialog) && CopyJson->isEnabled());
    View->navigate(0x400080);
    QTRY_COMPARE_WITH_TIMEOUT(ReportAddress(), std::optional<Address>(0x400080),
                              30000);
    QVERIFY(Operations
                ->findItems("INT_ADD", Qt::MatchExactly | Qt::MatchRecursive, 1)
                .isEmpty());
    QVERIFY(
        !Operations->findItems("0x3", Qt::MatchContains | Qt::MatchRecursive, 3)
             .isEmpty());
    // Not following keeps the instruction while the cursor moves on.
    QVERIFY(Follow->isChecked());
    Follow->setChecked(false);
    View->navigate(0x40007d);
    QTRY_VERIFY_WITH_TIMEOUT(View->currentAddress() == 0x40007d, 30000);
    QCOMPARE(ReportAddress(), std::optional<Address>(0x400080));
    QVERIFY(Heading->text().startsWith(QStringLiteral("mov eax")));
    Follow->setChecked(true);
    QTRY_COMPARE_WITH_TIMEOUT(ReportAddress(), std::optional<Address>(0x40007d),
                              30000);
    QVERIFY(Heading->text().startsWith(QStringLiteral("add eax")));
    View->navigate(0x400080);
    QTRY_COMPARE_WITH_TIMEOUT(ReportAddress(), std::optional<Address>(0x400080),
                              30000);
    View->setGraphMode(true);
    QTRY_VERIFY_WITH_TIMEOUT(View->graphMode() && View->graph()->loaded() &&
                                 View->currentAddress() == 0x400080,
                             30000);
    QTest::keyClick(View->graph(), Qt::Key_Up);
    QTRY_COMPARE_WITH_TIMEOUT(ReportAddress(), std::optional<Address>(0x40007d),
                              30000);
    QVERIFY(
        !Operations
             ->findItems("INT_ADD", Qt::MatchExactly | Qt::MatchRecursive, 1)
             .isEmpty());
    // An instruction the optimizer left nothing of says so.
    Tabs->setCurrentWidget(Med);
    QTRY_VERIFY_WITH_TIMEOUT(
        !Med->findItems("0x31", Qt::MatchExactly, 3).isEmpty(), 30000);
    QTest::keyClick(View->graph(), Qt::Key_Up);
    QTRY_VERIFY_WITH_TIMEOUT(View->currentAddress() == 0x400078, 30000);
    QTRY_VERIFY_WITH_TIMEOUT(
        Med->topLevelItemCount() == 1 &&
            Med->topLevelItem(0)->text(0).startsWith("No MedIR operation"),
        30000);
    QVERIFY(Tabs->tabText(Tabs->indexOf(Med)) == QStringLiteral("MedIR"));
    QVERIFY(!Copy->isEnabled());
    QPointer<QDialog> Closed = Dialog;
    Dialog->close();
    QTRY_VERIFY(!Closed);
    Window.activateWindow();
    View->focusContent();
    QTRY_VERIFY(View->graph()->hasFocus());
    QTest::keyClick(View->graph(), Qt::Key_V, Qt::ShiftModifier);
    QPointer<QDialog> GraphDialog = View->findChild<QDialog *>(InspectorName);
    QVERIFY(GraphDialog && GraphDialog->isVisible());
    QTRY_COMPARE(QApplication::activeWindow(), GraphDialog.data());
    // The page the last inspector was left on is the one the next opens on.
    auto *GraphTabs = GraphDialog->findChild<QTabWidget *>();
    QVERIFY(GraphTabs);
    QVERIFY(GraphTabs->currentWidget() ==
            GraphDialog->findChild<QTreeWidget *>("instructionMedIR"));
    QTest::keyClick(GraphDialog.data(), Qt::Key_Escape);
    QTRY_VERIFY(!GraphDialog);
    // Help > Explain instruction opens the same inspector on its explanation.
    Window.activateWindow();
    View->focusContent();
    QTRY_VERIFY(View->graph()->hasFocus());
    QTRY_VERIFY(Explain->isEnabled());
    Explain->trigger();
    QPointer<QDialog> Explained = View->findChild<QDialog *>(InspectorName);
    QVERIFY(Explained && Explained->isVisible());
    QVERIFY(Explained->findChild<QTabWidget *>()->currentWidget() ==
            Explained->findChild<QTextBrowser *>("instructionExplanation"));
    QTRY_VERIFY_WITH_TIMEOUT(
        Explained->findChild<QTextBrowser *>("instructionExplanation")
            ->toPlainText()
            .contains("Copies the source operand to the destination"),
        30000);
    QTest::keyClick(Explained.data(), Qt::Key_Escape);
    QTRY_VERIFY(!Explained);
  }

  void longSourceSearchSurvivesResizing_data() {
    QTest::addColumn<QString>("Representation");
    QTest::newRow("pseudocode") << "source";
    QTest::newRow("llvm-c") << "llvmc";
  }
  void longSourceSearchSurvivesResizing() {
    QFETCH(QString, Representation);
    QTemporaryDir Directory;
    const auto Path =
        createdFunctionFixture(Directory, QByteArray::fromHex("b82a000000c3"));
    QVERIFY(!Path.isEmpty());
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    const QString Needle = QStringLiteral("visible_tail_marker");
    const QString Name = QString(160, QLatin1Char('n')) + Needle;
    bool Renamed = false;
    Session.rename(0x400078, Name, {}, [&] { Renamed = true; });
    QTRY_VERIFY_WITH_TIMEOUT(Renamed, 30000);
    CodeText Code(Session);
    Code.resize(560, 280);
    Code.show();
    Code.load(0x400078, Representation);
    QTRY_VERIFY_WITH_TIMEOUT(Code.complete(), 30000);
    const int Match = Code.allText().indexOf(Needle);
    QVERIFY(Match >= 0);
    auto *Across = Code.horizontalScrollBar();
    const int Extent = Across->maximum() + Code.viewport()->width();
    QVERIFY(Code.selectSearchRange(Match, Needle.size()));
    QCOMPARE(Code.selectedText(), Needle);
    QVERIFY(Across->value() > 0);
    // A resize changes the viewport, not the document's horizontal extent.
    // Searching a far-right match must not reduce the next range calculation.
    for (const int Width : {640, 480, 800, 560}) {
      Code.resize(Width, 280);
      QTRY_COMPARE(Across->maximum() + Code.viewport()->width(), Extent);
      QVERIFY(Code.selectSearchRange(Match, Needle.size()));
      QCOMPARE(Code.selectedText(), Needle);
      QVERIFY(Code.cursorViewportRect().left() >= 0);
      QVERIFY(Code.cursorViewportRect().left() <= Code.viewport()->width());
    }
  }
  void immediateAndRegisterNavigation_data() {
    QTest::addColumn<QString>("Kind");
    QTest::newRow("immediate") << "immediate";
    QTest::newRow("definition") << "definition";
    QTest::newRow("value") << "value";
  }
  void immediateAndRegisterNavigation() {
    QFETCH(QString, Kind);
    QTemporaryDir Directory;
    const auto Path = createdFunctionFixture(
        Directory, QByteArray::fromHex("b82a00000089c183c007c3"));
    QVERIFY(!Path.isEmpty());
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    Window.disassembly()->navigate(0x40007D);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentItem(),
                              std::optional<Address>(0x40007D), 30000);
    Window.disassembly()->listing()->setFocus();
    auto *Action = Window.actions().action(
        Kind == "immediate"    ? ActionId::SearchImmediate
        : Kind == "definition" ? ActionId::FindRegisterDefinition
                               : ActionId::FindRegisterValue);
    QTRY_VERIFY(Action->isEnabled());
    bool Input = false, Value = false;
    QTimer Timer;
    connect(&Timer, &QTimer::timeout, this, [&] {
      if (auto *Dialog =
              qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
        Input = true;
        Dialog->setTextValue(Kind == "immediate" ? "42" : "eax");
        Dialog->accept();
      } else if (auto *Message = Window.findChild<QMessageBox *>(
                     QStringLiteral("registerValueDialog"));
                 Message && Message->isVisible()) {
        QCOMPARE(Message->windowModality(), Qt::NonModal);
        QVERIFY(!QApplication::activeModalWidget());
        Value = Message->text().contains("0x2A") &&
                Message->text().contains("before instruction");
        Message->accept();
      }
    });
    Timer.start(10);
    Action->trigger();
    if (Kind == "value")
      QTRY_VERIFY_WITH_TIMEOUT(Value, 30000);
    else
      QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentAddress(),
                                std::optional<Address>(0x400078), 30000);
    if (Kind == "immediate")
      QVERIFY(Input);
    Timer.stop();
  }
  void dataPresentationDialogs_data() {
    QTest::addColumn<QString>("Kind");
    QTest::newRow("enum") << "enum";
    QTest::newRow("array") << "array";
    QTest::newRow("alignment") << "alignment";
  }
  void dataPresentationDialogs() {
    QFETCH(QString, Kind);
    QTemporaryDir Directory;
    const auto Path = createdFunctionFixture(
        Directory,
        QByteArray::fromHex("554889e5b80b0000005dc3") + QByteArray(96, '\0'));
    QVERIFY(!Path.isEmpty());
    if (Kind == "alignment") {
      // This dialog edits a chosen data item. A byte row gives the chosen
      // address a stable boundary inside the automatically grouped padding.
      QFile Item(Path + ".neverd/items.json");
      const QByteArray Boundary =
          R"json([{"addr":"0x4000a0","kind":"byte","size":1}])json";
      QVERIFY(Item.open(QIODevice::WriteOnly));
      QCOMPARE(Item.write(Boundary), Boundary.size());
    }
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    bool Declared = false;
    Session.declareTypes("c", "enum GUI_FLAGS { GUI_READ = 1, GUI_WRITE = 2 };",
                         [&](const QJsonObject &) { Declared = true; });
    QTRY_VERIFY_WITH_TIMEOUT(Declared, 30000);
    const Address Address = 0x400078 + (Kind == "enum"    ? 4
                                        : Kind == "array" ? 11
                                                          : 40);
    Window.disassembly()->navigate(Address);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentAddress(),
                              std::optional<neverd::gui::Address>(Address),
                              30000);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentItem(),
                              std::optional<neverd::gui::Address>(Address),
                              30000);
    Window.disassembly()->listing()->setFocus();
    auto *Action = Window.actions().action(
        Kind == "enum"    ? ActionId::EditOperandEnum
        : Kind == "array" ? ActionId::EditMakeArray
                          : ActionId::EditMakeAlignment);
    QTRY_VERIFY(Action->isEnabled());
    bool Opened = false, Saved = false;
    QString Target;
    bool HasHint = false, Labelled = false;
    QStringList Totals, Expected;
    bool LimitFeedback = false;
    QTimer Editor;
    connect(&Editor, &QTimer::timeout, this, [&] {
      auto *Dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!Dialog || Dialog->objectName() != "dataPresentationDialog")
        return;
      auto *Location = Dialog->findChild<QLabel *>("dataPresentationAddress");
      if (Location && Location->isVisible() &&
          Location->textInteractionFlags().testFlag(Qt::TextSelectableByMouse))
        Target = Location->text();
      auto *Hint = Dialog->findChild<QLabel *>("dataPresentationHint");
      HasHint = Hint && Hint->isVisible() && Hint->wordWrap() &&
                !Hint->text().isEmpty();
      const auto HasLabel = [Dialog](QWidget *Field) {
        for (auto *Label : Dialog->findChildren<QLabel *>())
          if (Label->isVisible() && Label->buddy() == Field)
            return true;
        return false;
      };
      auto *Type = Dialog->findChild<QLineEdit *>("dataPresentationType");
      if (Kind == "enum") {
        Labelled = HasLabel(Type);
        Type->setText("GUI_FLAGS");
        Dialog->findChild<QCheckBox *>("enumFlags")->setChecked(true);
      } else if (Kind == "array") {
        auto *Width = Dialog->findChild<QSpinBox *>("arrayElementSize");
        auto *Count = Dialog->findChild<QSpinBox *>("arrayCount");
        Labelled = HasLabel(Width) && HasLabel(Count) && HasLabel(Type);
        auto *Total = Dialog->findChild<QLabel *>("arrayTotalBytes");
        const auto Record = [&] {
          if (Total && Total->isVisible())
            Totals.append(Total->text());
          Expected.append(Dialog->locale().toString(qint64(Width->value()) *
                                                    Count->value()));
        };
        auto *Ok = Dialog->findChild<QDialogButtonBox *>()->button(
            QDialogButtonBox::Ok);
        const auto NormalHint = Hint ? Hint->text() : QString();
        Record();
        Width->setValue(Width->maximum());
        Count->setValue(Count->maximum());
        Record(); // The product can exceed 32 bits.
        const bool Warned =
            !Ok->isEnabled() && Hint && Hint->text() != NormalHint;
        Width->setValue(4);
        LimitFeedback = Warned && Ok->isEnabled() && Hint->text() == NormalHint;
        Record();
        Count->setValue(4);
        Record();
      } else {
        Labelled = HasLabel(Dialog->findChild<QComboBox *>("dataAlignment"));
      }
      Opened = true;
      Dialog->accept();
    });
    Editor.start(20);
    Action->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Opened, 30000);
    Editor.stop();
    QCOMPARE(Target, hexAddress(Address));
    QVERIFY(HasHint);
    QVERIFY(Labelled);
    QCOMPARE(Totals, Expected);
    if (Kind == "array")
      QVERIFY(LimitFeedback);
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
          Session.read(
              "listing",
              {{"address", hexAddress(Address)}, {"before", 0}, {"after", 40}},
              &Window, [&](const QJsonObject &Reply) {
                const auto Text =
                    QString::fromUtf8(QJsonDocument(Reply).toJson());
                Saved =
                    Text.contains(Kind == "enum" ? "GUI_READ | GUI_WRITE | 0x8"
                                  : Kind == "array" ? "array element"
                                                    : "align");
              });
          return Saved;
        })(),
        30000);
    // Close asks about journaled edits too. Finish saving this temporary
    // project before closing it without an interactive confirmation.
    Session.save();
    QTRY_VERIFY_WITH_TIMEOUT(!Session.dirty(), 30000);
    Session.closeFile();
    Window.close();
  }
  void returnAppliesAStackCorrectionAndNeverResets() {
    // Reset was the stack dialogs' default by Qt's choice of their first push
    // button, so Return in the offset field discarded the corrections it was
    // meant to state, and Apply stood before Cancel where every other
    // dialog's primary action follows it.
    QTemporaryDir Directory;
    const auto Path = fixture(
        Directory, QByteArray::fromHex(
                       "4883ec2848897c2418e8c3ff0f00488b4424184883c428c3"));
    QVERIFY(!Path.isEmpty());
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    Window.disassembly()->navigate(0x400078);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentItem(),
                              std::optional<Address>(0x400078), 30000);
    Window.disassembly()->listing()->setFocus();
    auto *Action = Window.actions().action(ActionId::EditStackPointer);
    QTRY_VERIFY(Action->isEnabled());
    int Resets = 0, Applies = 0;
    bool Seen = false, Accepts = false, ResetTakesFocusDefault = true;
    int Height = 0, Needed = 0;
    QTimer Editor;
    connect(&Editor, &QTimer::timeout, this, [&] {
      auto *Dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      // A dialog is the active modal widget before it is the active window,
      // and until then a key belongs to the window behind it: Return there
      // is the listing's "Jump to operand".
      if (!Dialog || Dialog->objectName() != "stackFrameDialog" ||
          !Dialog->isActiveWindow())
        return;
      Editor.stop();
      auto *Box = Dialog->findChild<QDialogButtonBox *>();
      auto *After = Dialog->findChild<QLineEdit *>("stackPointerAfter");
      QPushButton *Apply = nullptr, *Reset = nullptr, *Cancel = nullptr;
      for (auto *Button : Box->buttons()) {
        auto *Push = qobject_cast<QPushButton *>(Button);
        switch (Box->buttonRole(Button)) {
        case QDialogButtonBox::ResetRole:
          Reset = Push;
          break;
        case QDialogButtonBox::RejectRole:
          Cancel = Push;
          break;
        default:
          Apply = Push;
        }
      }
      if (!After || !Apply || !Reset || !Cancel) {
        Dialog->reject();
        return;
      }
      connect(Reset, &QPushButton::clicked, this, [&Resets] { ++Resets; });
      connect(Apply, &QPushButton::clicked, this, [&Applies] { ++Applies; });
      // The accept role stands after Cancel in the workbench's layout; the
      // standard Apply's own role stands before it.
      Accepts = Box->buttonRole(Apply) == QDialogButtonBox::AcceptRole;
      ResetTakesFocusDefault = Reset->autoDefault() || Reset->isDefault();
      Height = Dialog->height();
      Needed = Dialog->layout()->totalHeightForWidth(Dialog->width());
      Seen = true;
      After->setFocus();
      QTest::keyClick(After, Qt::Key_Return);
      if (Dialog->isVisible())
        Dialog->reject();
    });
    Editor.start(20);
    Action->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Seen, 30000);
    QCOMPARE(Resets, 0);
    QCOMPARE(Applies, 1);
    QVERIFY(Accepts);
    QVERIFY(!ResetTakesFocusDefault);
    // Four lines stand as tall as they need, not adrift in the height the
    // table of stack variables takes.
    QCOMPARE(Height, Needed);
  }

  void stackFrameDialogs_data() {
    QTest::addColumn<QString>("Offset");
    QTest::addColumn<QString>("Width");
    QTest::addColumn<QString>("After");
    QTest::newRow("decimal") << "-16" << "8" << "-40";
    QTest::newRow("leading-zero-decimal") << "-016" << "08" << "-040";
    QTest::newRow("explicit-hex") << "-0x10" << "0x8" << "-0x28";
  }
  void stackFrameDialogs() {
    QFETCH(QString, Offset);
    QFETCH(QString, Width);
    QFETCH(QString, After);
    QTemporaryDir Directory;
    const auto Path = fixture(
        Directory, QByteArray::fromHex(
                       "4883ec2848897c2418e8c3ff0f00488b4424184883c428c3"));
    QVERIFY(!Path.isEmpty());
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    Window.disassembly()->navigate(0x40007C);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentFunction(),
                              std::optional<Address>(0x400078), 30000);
    Window.disassembly()->listing()->setFocus();
    auto *Action = Window.actions().action(ActionId::EditStackFrame);
    QTRY_VERIFY(Action->isEnabled());
    bool Opened = false;
    QTimer Editor;
    connect(&Editor, &QTimer::timeout, this, [&] {
      auto *Dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!Dialog || Dialog->objectName() != "stackFrameDialog")
        return;
      auto *Table = Dialog->findChild<QTableWidget *>("stackVariablesTable");
      if (!Table) {
        Dialog->reject();
        return;
      }
      for (int Row = 0; Row < Table->rowCount(); ++Row)
        if (Table->item(Row, 0)->text() == "-16") {
          Table->item(Row, 0)->setText(Offset);
          Table->item(Row, 1)->setText(Width);
          Table->item(Row, 2)->setText("gui_saved_context");
          Table->item(Row, 3)->setText("uint64_t");
          Opened = true;
        }
      Dialog->findChild<QPushButton *>("stackFrameApply")->click();
    });
    Editor.start(20);
    Action->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Opened, 30000);
    Editor.stop();
    bool Saved = false;
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
          Session.read(
              "stack_frame", {{"address", "0x400078"}}, &Window,
              [&](const QJsonObject &Reply) {
                const auto Variables = Reply.value("policy")
                                           .toObject()
                                           .value("variables")
                                           .toArray();
                Saved = Variables.size() == 1 &&
                        Variables[0].toObject().value("offset").toInteger() ==
                            -16 &&
                        Variables[0].toObject().value("bytes").toInt() == 8;
              });
          return Saved;
        })(),
        30000);
    // The SP editor uses the same numeric grammar as stack slots. All three
    // spellings retain the actual sub rsp, 40 transition and the named slot.
    Window.disassembly()->navigate(0x400078);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentItem(),
                              std::optional<Address>(0x400078), 30000);
    Window.disassembly()->listing()->setFocus();
    Action = Window.actions().action(ActionId::EditStackPointer);
    QTRY_VERIFY(Action->isEnabled());
    bool PointerOpened = false;
    QTimer PointerEditor;
    connect(&PointerEditor, &QTimer::timeout, this, [&] {
      auto *Dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!Dialog || Dialog->objectName() != "stackFrameDialog")
        return;
      auto *Input = Dialog->findChild<QLineEdit *>("stackPointerAfter");
      if (!Input) {
        Dialog->reject();
        return;
      }
      Input->setText(After);
      PointerOpened = true;
      PointerEditor.stop();
      Dialog->findChild<QPushButton *>("stackFrameApply")->click();
    });
    PointerEditor.start(20);
    Action->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(PointerOpened, 30000);
    Saved = false;
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
          Session.read("stack_frame", {{"address", "0x400078"}}, &Window,
                       [&](const QJsonObject &Reply) {
                         const auto Policy = Reply.value("policy").toObject();
                         const auto Points = Policy.value("points").toArray();
                         Saved =
                             Points.size() == 1 &&
                             Points[0].toObject().value("after").toInteger() ==
                                 -40 &&
                             Policy.value("variables").toArray().size() == 1;
                       });
          return Saved;
        })(),
        30000);
    Session.save();
    QTRY_VERIFY_WITH_TIMEOUT(!Session.dirty(), 30000);
    Session.closeFile();
    Window.close();
  }
  void unknownStackPointerRequiresAnExplicitValue() {
    QTemporaryDir Directory;
    const auto Path =
        fixture(Directory, QByteArray::fromHex("4883e4f0488b0424c3"));
    QVERIFY(!Path.isEmpty());
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    Window.disassembly()->navigate(0x400078);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentFunction(),
                              std::optional<Address>(0x400078), 30000);
    Window.disassembly()->listing()->setFocus();
    auto *Action = Window.actions().action(ActionId::EditStackPointer);
    QTRY_VERIFY(Action->isEnabled());
    bool Opened = false, Empty = false;
    QTimer Editor;
    connect(&Editor, &QTimer::timeout, this, [&] {
      auto *Dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!Dialog || Dialog->objectName() != "stackFrameDialog")
        return;
      auto *After = Dialog->findChild<QLineEdit *>("stackPointerAfter");
      Opened = After != nullptr;
      Empty = After && After->text().isEmpty();
      Editor.stop();
      Dialog->reject();
    });
    Editor.start(20);
    QTimer::singleShot(30000, &Window, [] {
      if (auto *Dialog =
              qobject_cast<QDialog *>(QApplication::activeModalWidget()))
        Dialog->reject();
    });
    Action->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Opened, 30000);
    QVERIFY2(Empty, "An unknown SP must not offer zero as a correction");
    Session.closeFile();
    Window.close();
  }
  void globalType_data() {
    QTest::addColumn<QString>("Location");
    QTest::addColumn<bool>("Template");
    QTest::newRow("data") << "data" << false;
    QTest::newRow("pseudocode") << "source" << false;
    QTest::newRow("llvm-c") << "llvmc" << false;
    QTest::newRow("template-data") << "data" << true;
    QTest::newRow("template-pseudocode") << "source" << true;
    QTest::newRow("template-llvm-c") << "llvmc" << true;
  }
  void globalType() {
    QFETCH(QString, Location);
    QFETCH(bool, Template);
    const QString TypeName =
        Template ? "gui::Box<gui::Pair<int, unsigned int>, 3>" : "GUI_CONTEXT";
    const bool DataListing = Location != "source";
    const bool LLVMC = Location == "llvmc";
    QTemporaryDir Directory;
    const auto Path = createdFunctionFixture(
        Directory,
        QByteArray::fromHex("488b05390000008b4004c3") + QByteArray(96, '\0'),
        7);
    QVERIFY(!Path.isEmpty());
    QVERIFY(nameGlobalObject(Path));
    QFile Item(Path + ".neverd/items.json");
    const QByteArray Definition =
        R"json([{"addr":"0x4000b8","kind":"qword","size":8}])json";
    QVERIFY(Item.open(QIODevice::WriteOnly));
    QCOMPARE(Item.write(Definition), Definition.size());
    Item.close();
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    bool Declared = false;
    Session.declareTypes(
        "c",
        "struct " + TypeName + " { unsigned int State; unsigned int Length; };",
        [&](const QJsonObject &Reply) {
          Declared = Reply.value("problems").toArray().isEmpty();
        });
    QTRY_VERIFY_WITH_TIMEOUT(Declared, 30000);
    const auto OpenCode = [&]() -> CodeText * {
      for (auto *View : Window.findChildren<CodeView *>())
        if (View->representation() == (LLVMC ? "llvmc" : "source"))
          return View->text();
      return nullptr;
    };
    Window.disassembly()->navigate(DataListing ? 0x4000B8 : 0x400078);
    QTRY_COMPARE_WITH_TIMEOUT(
        Window.disassembly()->currentItem(),
        std::optional<Address>(DataListing ? 0x4000B8 : 0x400078), 30000);
    if (DataListing) {
      Window.disassembly()->listing()->setFocus();
      QVERIFY(Window.disassembly()->onData());
    } else {
      Window.actions()
          .action(LLVMC ? ActionId::ViewLLVMC : ActionId::ViewPseudocode)
          ->trigger();
      QTRY_VERIFY_WITH_TIMEOUT(OpenCode() && !OpenCode()->loading(), 30000);
      QVERIFY2(OpenCode()->findText("GlobalRoot", true),
               qPrintable(OpenCode()->allText()));
      OpenCode()->setFocus();
      QTRY_VERIFY(OpenCode()->renameTarget() &&
                  OpenCode()->renameTarget()->value("object").toBool());
    }
    auto *Action = Window.actions().action(ActionId::EditSetType);
    QTRY_VERIFY(Action->isEnabled());
    QTimer Editor;
    bool Edited = false, Inspected = false;
    int Stage = 0;
    QString Diagnostic;
    connect(&Editor, &QTimer::timeout, this, [&] {
      auto *Dialog =
          qobject_cast<SetTypeDialog *>(QApplication::activeModalWidget());
      if (!Dialog)
        return;
      auto *Field = Dialog->findChild<QLineEdit *>("setTypeField");
      auto *Apply = Dialog->findChild<QPushButton *>("setTypeApply");
      Diagnostic = Dialog->findChild<QLabel *>("setTypeSubject")->text();
      if (!Field->isEnabled())
        return;
      if (!Stage) {
        Inspected = Diagnostic.contains("global object") &&
                    Diagnostic.contains("0x4000b8") && !Field->text().isEmpty();
        if (Template) {
          QTest::keyClicks(Field, "struct gui::Bo");
          auto *Completion = Dialog->findChild<QCompleter *>();
          QVERIFY(Completion);
          QVERIFY(QMetaObject::invokeMethod(Completion, "activated",
                                            Q_ARG(QString, TypeName)));
          QCOMPARE(Field->text(), "struct " + TypeName);
          QTest::keyClicks(Field, " *");
        } else {
          QTest::keyClicks(Field, "struct " + TypeName + " *");
        }
        ++Stage;
      } else if (Apply->isEnabled()) {
        Edited = true;
        Editor.stop();
        Apply->click();
      }
    });
    QTimer::singleShot(30000, &Window, [] {
      if (auto *Dialog =
              qobject_cast<SetTypeDialog *>(QApplication::activeModalWidget()))
        Dialog->reject();
    });
    Editor.start(10);
    // Exercise the keyboard binding used by the workbench.
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Y);
    QTRY_VERIFY_WITH_TIMEOUT(Edited, 30000);
    QVERIFY2(Inspected, qPrintable(Diagnostic));
    if (DataListing) {
      Window.disassembly()->navigate(0x400078);
      QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentFunction(),
                                std::optional<Address>(0x400078), 30000);
      Window.actions()
          .action(LLVMC ? ActionId::ViewLLVMC : ActionId::ViewPseudocode)
          ->trigger();
    }
    QTRY_VERIFY_WITH_TIMEOUT(OpenCode() && !OpenCode()->loading() &&
                                 OpenCode()->allText().contains("->Length"),
                             30000);
    Session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(!OpenCode()->allText().contains("->Length"),
                             30000);
    Session.redo();
    QTRY_VERIFY_WITH_TIMEOUT(OpenCode()->allText().contains("->Length"), 30000);
  }
  void localType_data() {
    QTest::addColumn<QString>("Representation");
    QTest::newRow("pseudocode") << "source";
    QTest::newRow("llvm-c") << "llvmc";
  }
  void localType() {
    QFETCH(QString, Representation);
    QTemporaryDir Directory;
    const QString Path = fixture(Directory);
    QVERIFY(!Path.isEmpty());
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    bool Declared = false;
    Session.declareTypes("c",
                         "struct GUI_CONTEXT { unsigned int State; unsigned "
                         "int Length; unsigned int Flags; };",
                         [&](const QJsonObject &Reply) {
                           Declared =
                               Reply.value("problems").toArray().isEmpty();
                         });
    QTRY_VERIFY_WITH_TIMEOUT(Declared, 30000);
    Window.disassembly()->navigate(0x400078);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentFunction(),
                              std::optional<Address>(0x400078), 30000);
    Window.actions()
        .action(Representation == "source" ? ActionId::ViewPseudocode
                                           : ActionId::ViewLLVMC)
        ->trigger();
    CodeView *View = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
          for (auto *Candidate : Window.findChildren<CodeView *>())
            if (Candidate->representation() == Representation)
              View = Candidate;
          return View && View->text()->complete();
        })(),
        30000);
    auto *Code = View->text();
    // Both writers assign the fixture's only call to a local. Its ordinal
    // is not its identity, even when no shared frame survives recovery.
    const QString Call = QStringLiteral(" = sub_40008D(");
    QCOMPARE(Code->allText().count(Call), 1);
    QVERIFY(Code->findText(Call, true));
    const auto Name = Code->cursorLineText().section('=', 0, 0).trimmed();
    QVERIFY(!Name.isEmpty());
    QVERIFY(Code->findText(Name, true));
    Code->setFocus();
    QTRY_VERIFY(Code->renameTarget() &&
                Code->renameTarget()->contains("variable_id"));
    auto *Layout = View->findChild<QToolButton *>("codeStackLayout");
    QVERIFY(Layout && Layout->isVisible() && Layout->isEnabled());
    const auto Target = Code->renameTarget();
    const auto Version = Code->documentVersion();
    Layout->click();
    const auto Other = Code->renameTarget();
    Layout->click();
    QVERIFY(Other == Target && Code->renameTarget() == Target);
    QCOMPARE(Code->documentVersion(), Version);
    QTimer Editor;
    bool Edited = false, Refused = false;
    int Stage = 0;
    QString Diagnostic;
    connect(&Editor, &QTimer::timeout, this, [&] {
      auto *Dialog =
          qobject_cast<SetTypeDialog *>(QApplication::activeModalWidget());
      if (!Dialog)
        return;
      auto *Field = Dialog->findChild<QLineEdit *>("setTypeField");
      auto *Status = Dialog->findChild<QLabel *>("setTypeStatus");
      auto *Apply = Dialog->findChild<QPushButton *>("setTypeApply");
      Diagnostic = Dialog->findChild<QLabel *>("setTypeSubject")->text() +
                   " / " + Status->text() + " / " + Field->text();
      if (!Field || !Field->isEnabled())
        return;
      if (Stage == 0) {
        QTest::keyClicks(Field, "unsigned int");
        Stage = 1;
      } else if (Stage == 1 && Status->text().startsWith(QStringLiteral("✗"))) {
        Refused = !Apply->isEnabled();
        Field->selectAll();
        QTest::keyClicks(Field, "struct GUI_CONTEXT *");
        Stage = 2;
      } else if (Stage == 2 && Apply->isEnabled()) {
        Editor.stop();
        Edited = true;
        Apply->click();
      }
    });
    QTimer::singleShot(30000, &Window, [] {
      if (auto *Dialog =
              qobject_cast<SetTypeDialog *>(QApplication::activeModalWidget()))
        Dialog->reject();
    });
    Editor.start(10);
    Window.actions().action(ActionId::EditSetType)->trigger();
    QVERIFY2(Edited && Refused,
             qPrintable(QString::number(Stage) + ": " + Diagnostic));
    QTRY_VERIFY_WITH_TIMEOUT(Code->allText().contains("->Length") &&
                                 Code->allText().contains("->Flags"),
                             30000);
    Session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(!Code->allText().contains("->Length"), 30000);
    Session.redo();
    QTRY_VERIFY_WITH_TIMEOUT(Code->allText().contains("->Length"), 30000);
    QVERIFY2(Session.lastError().isEmpty(), qPrintable(Session.lastError()));
  }
  void callSiteType_data() {
    QTest::addColumn<QString>("Representation");
    QTest::newRow("pseudocode") << "source";
    QTest::newRow("llvm-c") << "llvmc";
  }
  void callSiteType() {
    QFETCH(QString, Representation);
    QTemporaryDir Directory;
    const auto Code =
        QByteArray::fromHex(
            "bf07000000be0b000000ba0d000000e82c000000bf11000000e822000000c3")
            .leftJustified(64, char(0x90)) +
        QByteArray::fromHex("89f8c3");
    const auto Path = fixture(Directory, Code);
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    Window.disassembly()->navigate(0x400078);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentFunction(),
                              std::optional<Address>(0x400078), 30000);
    Window.actions()
        .action(Representation == "source" ? ActionId::ViewPseudocode
                                           : ActionId::ViewLLVMC)
        ->trigger();
    CodeView *View = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
          for (auto *Candidate : Window.findChildren<CodeView *>())
            if (Candidate->representation() == Representation)
              View = Candidate;
          return View && !View->text()->loading() &&
                 View->text()->allText().contains("sub_4000B8(7");
        })(),
        30000);
    QVERIFY(View->text()->findText("sub_4000B8(7", true));
    View->text()->setFocus();
    QTRY_VERIFY(Window.actions().action(ActionId::EditCallType)->isEnabled());
    bool Edited = false, Primary = false, Wraps = false;
    QTimer Editor;
    connect(&Editor, &QTimer::timeout, this, [&] {
      auto *Dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (auto *Picker = qobject_cast<QInputDialog *>(Dialog);
          Picker && Picker->windowTitle() == "Select call instruction") {
        Picker->accept();
        return;
      }
      if (!Dialog || Dialog->objectName() != "callTypeDialog")
        return;
      Dialog->findChild<QPlainTextEdit *>("callTypeDeclaration")
          ->setPlainText("uint64_t call(uint32_t first, ...);");
      Dialog->findChild<QPlainTextEdit *>("callTypeActuals")
          ->setPlainText("unsigned int\nunsigned int");
      Edited = true;
      Editor.stop();
      // Apply is the step that comes next and Reset never takes Return.
      const auto *Apply = Dialog->findChild<QPushButton *>("callTypeApply");
      const auto *Reset = Dialog->findChild<QPushButton *>("callTypeReset");
      Primary =
          Apply->isDefault() && !Reset->isDefault() && !Reset->autoDefault();
      // The line about variadic arguments is longer than the dialog is
      // wide at a desktop's font, where it ended at "default p": it wraps.
      for (const auto *Label : Dialog->findChildren<QLabel *>())
        if (Label->text().startsWith("Actual variadic"))
          Wraps = Label->wordWrap();
      Dialog->findChild<QPushButton *>("callTypeApply")->click();
    });
    Editor.start(10);
    QTimer::singleShot(30000, &Window, [] {
      auto *Dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (Dialog)
        Dialog->reject();
    });
    Window.actions().action(ActionId::EditCallType)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Edited, 30000);
    QVERIFY(Primary);
    QVERIFY(Wraps);
    QTRY_VERIFY_WITH_TIMEOUT(
        View->text()->allText().contains("(*)(uint32_t, ...)"), 30000);
    QVERIFY2(Session.lastError().isEmpty(), qPrintable(Session.lastError()));
    Session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(
        !View->text()->allText().contains("(*)(uint32_t, ...)"), 30000);
    Session.redo();
    QTRY_VERIFY_WITH_TIMEOUT(
        View->text()->allText().contains("(*)(uint32_t, ...)"), 30000);
    Window.activateWindow();
    View->text()->setFocus();
    QTRY_VERIFY_WITH_TIMEOUT(
        !View->text()->loading() &&
            Window.actions().action(ActionId::EditResetCallTypes)->isEnabled(),
        30000);
    Window.actions().action(ActionId::EditResetCallTypes)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        !View->text()->allText().contains("(*)(uint32_t, ...)"), 30000);
  }
  void variableAssociations() {
    QTemporaryDir Directory;
    const auto Path = fixture(
        Directory,
        QByteArray::fromHex("4883ec2848897c2418e87aff0f00488b7c24184883c701e86c"
                            "ff0f004889442418e862ff0f00488b4424184883c428c3"));
    Session Session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager Mcp;
    GuiSessionBroker Broker;
    MainWindow Window(Session, Mcp, Broker);
    Window.setAsksForDebugInfo(false);
    Window.setLayoutPath(Directory.filePath("layout.json"));
    Window.resize(1400, 900);
    Window.initializeLayout();
    Window.show();
    Session.open(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Session.loaded(), 30000);
    Window.disassembly()->navigate(0x400078);
    QTRY_COMPARE_WITH_TIMEOUT(Window.disassembly()->currentFunction(),
                              std::optional<Address>(0x400078), 30000);
    Window.actions().action(ActionId::ViewPseudocode)->trigger();
    CodeView *View = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
          for (auto *Candidate : Window.findChildren<CodeView *>())
            if (Candidate->representation() == "source")
              View = Candidate;
          return View && !View->text()->loading() &&
                 View->text()->allText().contains("var_m10");
        })(),
        30000);
    QVERIFY(View->text()->findText("var_m10", true));
    View->text()->setFocus();
    QTRY_VERIFY(View->text()->renameTarget() &&
                View->text()->renameTarget()->contains("variable_id"));
    QTRY_VERIFY(
        Window.actions().action(ActionId::EditSplitVariable)->isEnabled());
    Window.actions().action(ActionId::EditSplitVariable)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!View->text()->loading() &&
                                 !View->text()->allText().contains("var_m10"),
                             30000);
    QVERIFY2(Session.lastError().isEmpty(), qPrintable(Session.lastError()));
    Window.actions().action(ActionId::EditResetVariables)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(View->text()->allText().contains("var_m10"),
                             30000);
    Session.undo();
    QTRY_VERIFY_WITH_TIMEOUT(!View->text()->allText().contains("var_m10"),
                             30000);
  }
};
QTEST_MAIN(SourceVariableTypesTests)
#include "SourceVariableTypesTests.moc"
