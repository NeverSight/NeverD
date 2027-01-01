//===- ObjectInspectorViewTests.cpp - Real object inspection and export ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Exercise Object Inspector through the workbench's real worker and CLI.
//
//===----------------------------------------------------------------------===//

#include "../../../unittests/object/ObjectInspectorFixture.h"
#include "ActionRegistry.h"
#include "BidiText.h"
#include "EngineClient.h"
#include "ObjectInspectorView.h"
#include "Theme.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QTranslator>
#include <QTreeWidget>
#include <QVBoxLayout>

using neverd::gui::ObjectInspectorView;
namespace fixture = neverd::object::test;

class ObjectInspectorViewTests final : public QObject {
  Q_OBJECT

  static bool write(const QString &Path, const QByteArray &Bytes) {
    QFile File(Path);
    return File.open(QIODevice::WriteOnly) && File.write(Bytes) == Bytes.size();
  }

  static QByteArray read(const QString &Path) {
    QFile File(Path);
    return File.open(QIODevice::ReadOnly) ? File.readAll() : QByteArray();
  }

  static QJsonObject cli(const QStringList &Arguments) {
    QProcess Process;
    Process.start(TEST_OBJECT_CLI, Arguments);
    if (!Process.waitForFinished(15000) || Process.exitCode())
      return {};
    return QJsonDocument::fromJson(Process.readAllStandardOutput()).object();
  }

  static QTreeWidgetItem *tableItem(QTreeWidget *Tree, const QString &ID) {
    for (int I = 0; I < Tree->topLevelItemCount(); ++I) {
      auto *Item = Tree->topLevelItem(I);
      if (Item->data(0, Qt::UserRole) == ID)
        return Item;
    }
    return nullptr;
  }

  static void chooseFile(QWidget &View, const QString &Path) {
    QTimer::singleShot(0, &View, [&View, Path] {
      if (auto *Dialog = View.findChild<QFileDialog *>()) {
        Dialog->selectFile(Path);
        QMetaObject::invokeMethod(Dialog, "accept");
      } else if (auto *Modal = QApplication::activeModalWidget()) {
        Modal->close();
      }
    });
  }

  static QLineEdit *valueEditor(QWidget &View) {
    for (auto *Editor : View.findChildren<QLineEdit *>("objectValueEditor"))
      if (Editor->isVisible())
        return Editor;
    return nullptr;
  }

  struct InspectorAppearance {
    using Theme = neverd::gui::Theme;
    QTranslator Language;
    Qt::LayoutDirection Direction = QApplication::layoutDirection();
    Theme &Colors = Theme::instance();
    Theme::Choice Original = Colors.choice();

    ~InspectorAppearance() {
      QApplication::removeTranslator(&Language);
      QApplication::setLayoutDirection(Direction);
      Colors.setChoice(Original);
      Colors.apply();
    }

    bool apply() {
      const auto File = qEnvironmentVariable("NEVERD_REVIEW_TRANSLATION");
      if (!File.isEmpty()) {
        if (!Language.load(File) || !QApplication::installTranslator(&Language))
          return false;
        QApplication::setLayoutDirection(
            QLocale(Language.language()).textDirection());
      }
      Colors.setChoice(Theme::Choice::Dark);
      Colors.apply();
      return true;
    }

    void capture(ObjectInspectorView &View, const QString &Name) {
      const auto Captures = qEnvironmentVariable("NEVERD_OBJECT_SCREENSHOTS");
      if (Captures.isEmpty())
        return;
      QDir().mkpath(Captures);
      const auto Size = View.size();
      View.resize(1360, 720);
      for (const auto Choice :
           {Theme::Choice::Dark, Theme::Choice::Light,
            Theme::Choice::HighContrastDark, Theme::Choice::HighContrastLight,
            Theme::Choice::System}) {
        Colors.setChoice(Choice);
        Colors.apply();
        QApplication::processEvents();
        QVERIFY(View.grab().save(Captures + "/" + Name + "-" +
                                 Theme::choiceName(Choice) + ".png"));
      }
      Colors.setChoice(Theme::Choice::Dark);
      Colors.apply();
      View.resize(Size);
    }
  };

private slots:
  void initTestCase() {
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  }

  void benchmark() {
    const auto Path = qEnvironmentVariable("NEVERD_OBJECT_BENCH_INPUT");
    if (Path.isEmpty())
      QSKIP("Set NEVERD_OBJECT_BENCH_INPUT to run the benchmark");
    const auto waitForField = [](QTableWidget &Table, const QString &Name) {
      QDeadlineTimer Deadline(15000);
      while (!Deadline.hasExpired()) {
        QCoreApplication::processEvents();
        if (const auto *Item = Table.item(0, 0);
            Item && (Name.isEmpty() || Item->text().contains(Name)))
          return true;
        QTest::qWait(1);
      }
      return false;
    };
    QElapsedTimer Timer;
    Timer.start();
    const auto Worker =
        qEnvironmentVariable("NEVERD_OBJECT_BENCH_WORKER", TEST_OBJECT_WORKER);
    ObjectInspectorView View(Worker);
    View.setInput(Path);
    View.show();
    auto *Table = View.findChild<QTableWidget *>("objectFields");
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Filter = View.findChild<QLineEdit *>("objectFilter");
    QVERIFY(Table && Tree && Filter);
    QVERIFY(waitForField(*Table, {}));
    QJsonObject Result{{"first_table_ms", Timer.nsecsElapsed() / 1e6}};
    auto *Symbols = tableItem(Tree, "symbols");
    QVERIFY(Symbols);
    Tree->setCurrentItem(Symbols);
    QVERIFY(waitForField(*Table, {}));
    QJsonArray Times;
    for (int I = 0; I < 22; ++I) {
      const auto Name = QStringLiteral("fixture_symbol_%1").arg(9000 + I);
      Filter->setText(Name);
      Timer.restart();
      QTest::keyClick(Filter, Qt::Key_Return);
      QVERIFY(waitForField(*Table, Name));
      if (I >= 2)
        Times.append(Timer.nsecsElapsed() / 1e6);
    }
    Result["filter_ms"] = Times;
    qInfo().noquote() << "OBJECT_BENCH"
                      << QJsonDocument(Result).toJson(QJsonDocument::Compact);
  }

  void replayPreparedPlan() {
    const auto Input = qEnvironmentVariable("NEVERD_OBJECT_REPLAY_INPUT");
    if (Input.isEmpty())
      QSKIP("Set NEVERD_OBJECT_REPLAY_INPUT and the plan/output paths");
    const auto Plan =
        QJsonDocument::fromJson(
            read(qEnvironmentVariable("NEVERD_OBJECT_REPLAY_PLAN")))
            .object();
    const auto Output = qEnvironmentVariable("NEVERD_OBJECT_REPLAY_OUTPUT");
    const auto Saved = qEnvironmentVariable("NEVERD_OBJECT_REPLAY_SAVED_PLAN");
    // The wire format still interoperates with CLI clients. Exercise it
    // directly: the GUI no longer has plan dialogs or a preview tab.
    EngineClient Client;
    QSignalSpy Messages(&Client, &EngineClient::message);
    Client.start(TEST_OBJECT_WORKER);
    QTRY_VERIFY_WITH_TIMEOUT(!Messages.isEmpty(), 15000);
    QCOMPARE(Messages.takeFirst().first().toJsonObject()["type"].toString(),
             QStringLiteral("hello"));
    for (const QString &Action :
         {QStringLiteral("preview"), QStringLiteral("apply")}) {
      QJsonObject Request{{"action", Action}, {"plan", Plan}};
      if (Action == "apply")
        Request["output"] = Output;
      if (Plan.contains("slice"))
        Request["slice"] = Plan["slice"];
      const auto Id = Client.request("object_inspect",
                                     {{"path", Input}, {"options", Request}});
      const auto Finished = [&] {
        return !Messages.isEmpty() &&
               Messages.last().first().toJsonObject()["request_id"] == Id &&
               Messages.last().first().toJsonObject()["status"] != "progress";
      };
      QTRY_VERIFY_WITH_TIMEOUT(Finished(), 15000);
      const auto Message = Messages.takeLast().first().toJsonObject();
      QCOMPARE(Message["status"].toString(), QStringLiteral("ok"));
      const auto Result = Message["payload"].toObject();
      QVERIFY2(Result["status"] == "ok", QJsonDocument(Result).toJson());
      if (Action == "apply")
        QVERIFY(Result["published"].toBool());
      else if (!Saved.isEmpty())
        QVERIFY(
            write(Saved, QJsonDocument(Request["plan"].toObject()).toJson()));
    }
  }

  void rightClickEditsThePointedRow() {
    QTemporaryDir Root;
    const auto Path = Root.filePath("original.o");
    const auto Original = QByteArray::fromStdString(fixture::machoUserNote());
    QVERIFY(write(Path, Original));
    neverd::gui::ActionRegistry Registry;
    ObjectInspectorView View(TEST_OBJECT_WORKER, nullptr, &Registry);
    View.resize(940, 470);
    View.show();
    View.setInput(Path);
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    QVERIFY(Fields && Tree);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "notes"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "notes"));
    QTRY_COMPARE_WITH_TIMEOUT(Fields->rowCount(), 2, 15000);
    Fields->setCurrentCell(0, 0);
    const auto Point = Fields->visualItemRect(Fields->item(1, 0)).center();
    QContextMenuEvent MenuEvent(QContextMenuEvent::Mouse, Point,
                                Fields->viewport()->mapToGlobal(Point));
    QApplication::sendEvent(Fields->viewport(), &MenuEvent);
    auto *Menu = Fields->findChild<QMenu *>("objectFieldMenu");
    QVERIFY(Menu && Menu->isVisible());
    QCOMPARE(Fields->currentRow(), 1);
    auto *Edit = Menu->actions().first();
    QCOMPARE(Edit->objectName(), QString("objectEditValue"));
    QVERIFY(Edit->isEnabled());
    QTest::mouseClick(Menu, Qt::LeftButton, {},
                      Menu->actionGeometry(Edit).center());
    auto *Value = Fields->findChild<QLineEdit *>("objectValueEditor");
    QVERIFY(Value);
    QTRY_VERIFY(Value->isVisible() && Value->hasSelectedText());
    QCOMPARE(Value->text(), "Original");
    QSignalSpy Reactivated(Fields, &QTableWidget::activated);
    QTest::keyClicks(Value, "Revised!");
    QTest::keyClick(Value, Qt::Key_Return);
    auto *Save = View.findChild<QToolButton *>("objectSaveAsButton");
    QVERIFY(Save);
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled(), 15000);
    QCOMPARE(Reactivated.count(), 0);
    QVERIFY(!valueEditor(View));
    QCOMPARE(Fields->item(1, 1)->text(), "Revised!");
    QCOMPARE(Fields->item(1, 4)->text(), "Edited");
    QCOMPARE(read(Path), Original);
    const auto Copy = Root.filePath("revised.o");
    chooseFile(View, Copy);
    Save->click();
    // Creation on disk can precede the worker's publication receipt.
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled() && QFile::exists(Copy), 15000);
    auto Expected = Original;
    Expected.replace(Expected.indexOf("Original"), 8, "Revised!");
    QCOMPARE(read(Copy), Expected);
    QCOMPARE(read(Path), Original);
    QVERIFY(View.requestWorkbenchClose(&View));

    // The per-row reset reverts the live field, not the copy already saved.
    QContextMenuEvent Again(QContextMenuEvent::Mouse, Point,
                            Fields->viewport()->mapToGlobal(Point));
    QApplication::sendEvent(Fields->viewport(), &Again);
    auto *Changed = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    QVERIFY(Changed && Changed->isVisible());
    QAction *Restore = nullptr;
    for (auto *Action : Changed->actions())
      if (Action->text() == "Restore original value")
        Restore = Action;
    QVERIFY(Restore && Restore->isEnabled());
    QTest::mouseClick(Changed, Qt::LeftButton, {},
                      Changed->actionGeometry(Restore).center());
    QCOMPARE(Fields->item(1, 1)->text(), "Original");
    QVERIFY(!Save->isEnabled());
    QCOMPARE(read(Copy), Expected);
    QCOMPARE(read(Path), Original);
  }

  void commandsFitNarrowViews() {
    QTemporaryDir Root;
    const auto Path = Root.filePath("fixture.macho");
    QVERIFY(write(Path, QByteArray::fromStdString(fixture::machoUserNote())));
    ObjectInspectorView View(TEST_OBJECT_WORKER);
    View.setInput(Path);
    View.resize(1080, 488);
    View.show();
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Filter = View.findChild<QLineEdit *>("objectFilter");
    auto *Status = View.findChild<QLabel *>("objectStatus");
    auto *Previous = View.findChild<QPushButton *>("objectPreviousPage");
    auto *Next = View.findChild<QPushButton *>("objectNextPage");
    auto *Extract = View.findChild<QPushButton *>("objectExtractMember");
    QVERIFY(Fields && Filter && Status && Previous && Next && Extract);
    QTRY_VERIFY_WITH_TIMEOUT(Fields->rowCount() > 0, 15000);
    QVERIFY(!Previous->isVisible() && !Next->isVisible());
    // Exercise the widest footer on this small, single-page fixture.
    for (auto *Button : {Previous, Next, Extract})
      Button->show();
    Status->setText("1–100 of 101");
    const auto *Header = Fields->horizontalHeader();
    for (auto Direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      View.setLayoutDirection(Direction);
      View.resize(480, 420);
      QTRY_VERIFY(View.width() <= 480);
      QTRY_VERIFY(Status->width() >=
                  Status->fontMetrics().horizontalAdvance(Status->text()));
      QVERIFY(Filter->width() >= Filter->sizeHint().width());
      QVERIFY(Fields->columnWidth(0) >= Header->defaultSectionSize());
      QCOMPARE(Previous->mapTo(&View, QPoint()).y(),
               Next->mapTo(&View, QPoint()).y());
      for (auto *B : View.findChildren<QPushButton *>()) {
        if (!B->isVisible())
          continue;
        QVERIFY2(
            View.rect().contains(QRect(B->mapTo(&View, QPoint()), B->size())),
            qPrintable(B->text()));
        QVERIFY2(B->width() >= B->sizeHint().width(), qPrintable(B->text()));
      }
      const int NarrowHeight = Fields->viewport()->height();
      View.resize(1180, 420);
      QTRY_VERIFY(Fields->viewport()->height() > NarrowHeight);
      QCOMPARE(Previous->mapTo(&View, QPoint()).y(),
               Extract->mapTo(&View, QPoint()).y());
    }
  }

  void translatedTablesKeepWorkerNamesSearchable() {
    class Labels final : public QTranslator {
    public:
      bool isEmpty() const override { return false; }
      QString translate(const char *Context, const char *Source, const char *,
                        int) const override {
        if (qstrcmp(Context, "ObjectStructure") == 0 &&
            qstrcmp(Source, "Dynamic Libraries") == 0)
          return QStringLiteral("Bibliothèques dynamiques");
        return {};
      }
    } Translator;
    QVERIFY(QCoreApplication::installTranslator(&Translator));
    const auto Remove =
        qScopeGuard([&] { QCoreApplication::removeTranslator(&Translator); });

    QTemporaryDir Root;
    const auto Path = Root.filePath("sample.o");
    QVERIFY(write(Path, QByteArray::fromStdString(fixture::machoUserNote())));
    ObjectInspectorView View(TEST_OBJECT_WORKER);
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Filter = View.findChild<QLineEdit *>("objectStructureFilter");
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    QVERIFY(Tree && Filter && Fields);
    View.show();
    View.setInput(Path);
    QTRY_VERIFY_WITH_TIMEOUT(Fields->rowCount() > 0, 15000);
    for (const auto &Term :
         {QStringLiteral("bibliothèques"), QStringLiteral("dynamic libraries"),
          QStringLiteral("DYLIBS")}) {
      Filter->setText(Term);
      auto *Current = Tree->currentItem();
      QVERIFY(Current && !Current->isHidden());
      QCOMPARE(Current->text(0), QStringLiteral("Bibliothèques dynamiques"));
      QCOMPARE(Current->data(0, Qt::UserRole).toString(),
               QStringLiteral("dylibs"));
      QCOMPARE(Current->toolTip(0), QStringLiteral("Dynamic Libraries"));
      Filter->clear();
    }
    QVERIFY(!Fields->showGrid());
  }

  void filteringReplacesMachOFieldDetails() {
    QTemporaryDir Root;
    const auto Path = Root.filePath("fixture.macho");
    QVERIFY(write(Path, QByteArray::fromStdString(fixture::machoUserNote())));
    ObjectInspectorView View(TEST_OBJECT_WORKER);
    View.setInput(Path);
    View.show();
    auto *Filter = View.findChild<QLineEdit *>("objectFilter");
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Details = View.findChild<QPlainTextEdit *>("objectDetails");
    auto *Status = View.findChild<QLabel *>("objectStatus");
    auto *Previous = View.findChild<QPushButton *>("objectPreviousPage");
    auto *Next = View.findChild<QPushButton *>("objectNextPage");
    QVERIFY(Filter && Fields && Details && Status && Previous && Next);
    auto *Tables = View.findChild<QLineEdit *>("objectStructureFilter");
    QVERIFY(Tables && Tables->isClearButtonEnabled());
    QVERIFY(!Filter->textMargins().isNull());
    QCOMPARE(Tables->textMargins(), Filter->textMargins());
    QTRY_VERIFY_WITH_TIMEOUT(Fields->rowCount() > 1, 15000);
    QVERIFY(!Previous->isVisible() && !Next->isVisible());
    const auto First = Details->toPlainText();
    QVERIFY(First.contains("macho.header.magic"));
    Details->selectAll();

    const auto Search = [&](const QString &Text) {
      Filter->setText(Text);
      QTest::keyClick(Filter, Qt::Key_Return);
    };
    Search("filetype");
    Search("FLAGS");
    QTRY_COMPARE_WITH_TIMEOUT(Fields->rowCount(), 1, 15000);
    QCOMPARE(Fields->item(0, 0)->text(), "flags");
    QVERIFY(Details->toPlainText().contains("macho.header.flags"));
    QVERIFY(!Details->toPlainText().contains("macho.header.magic"));
    QCOMPARE(Details->textCursor().position(), 0);
    QVERIFY(!Details->textCursor().hasSelection());
    QVERIFY(!Details->document()->isUndoAvailable());

    Search("nonexistent-field");
    QTRY_COMPARE_WITH_TIMEOUT(Status->text(), "No results", 15000);
    QCOMPARE(Fields->rowCount(), 0);
    QVERIFY(!Previous->isVisible() && !Next->isVisible());
    QVERIFY(Details->toPlainText().isEmpty());
    Search("magic");
    QTRY_COMPARE_WITH_TIMEOUT(Details->toPlainText(), First, 15000);
  }

  void certificateOpensAtPhysicalOffset() {
    QTemporaryDir Root;
    const auto Path = Root.filePath("fixture.exe");
    QVERIFY(write(Path, QByteArray::fromStdString(fixture::certificatePE())));
    auto Expected = cli({"objdump", Path, "--table=directories", "--json"});
    QVERIFY(!Expected.isEmpty());
    ObjectInspectorView View(TEST_OBJECT_WORKER);
    View.setInput(Path);
    View.show();
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    QVERIFY(Tree && Fields);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "directories"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "directories"));
    QTRY_COMPARE_WITH_TIMEOUT(Fields->rowCount(),
                              Expected["rows"].toArray().size(), 15000);
    Fields->setCurrentCell(4, 0);
    QCOMPARE(Fields->item(4, 0)->data(Qt::UserRole).toJsonObject(),
             Expected["rows"].toArray().at(4).toObject());
    QVERIFY(Fields->item(4, 1)->text().contains("File offset"));
    QVERIFY(Fields->item(4, 1)->text().contains("0x400"));
    QCOMPARE(Fields->item(4, 2)->text(), "0x10");
    QVERIFY(!(Fields->item(4, 1)->flags() & Qt::ItemIsEditable));
    QVERIFY(!(Fields->item(4, 2)->flags() & Qt::ItemIsEditable));

    QPushButton *Target = nullptr, *Disassemble = nullptr;
    for (auto *Button : View.findChildren<QPushButton *>()) {
      if (Button->text() == "Target Hex")
        Target = Button;
      if (Button->text() == "Disassembly")
        Disassemble = Button;
    }
    QVERIFY(Target && Disassemble && Target->isEnabled());
    QVERIFY(!Disassemble->isEnabled());
    Target->click();
    auto *Hex = View.findChild<QPlainTextEdit *>("objectFileHex");
    QTRY_VERIFY_WITH_TIMEOUT(Hex->toPlainText().contains("000000000400"),
                             15000);
    QVERIFY(Hex->toPlainText().contains("43 45 52 54 44 41 54 41"));
    // Neither a completed nor a late read belongs to the next field.
    Fields->setCurrentCell(0, 0);
    QVERIFY(Hex->toPlainText().isEmpty() && !Hex->isVisible());
    Fields->setCurrentCell(4, 0);
    Target->click();
    Fields->setCurrentCell(0, 0);
    auto *Cancel = View.findChild<QPushButton *>("objectCancel");
    QVERIFY(Cancel && !Cancel->isEnabled());
  }

  void boundedFolderHeading() {
    QTemporaryDir Root;
    const auto Name = QString(120, QLatin1Char('a')) + "-artifacts";
    QVERIFY(QDir(Root.path()).mkdir(Name));
    neverd::gui::ActionRegistry Registry;
    ObjectInspectorView View(TEST_OBJECT_WORKER, nullptr, &Registry);
    View.resize(480, 445);
    View.show();
    View.setInput(Root.filePath(Name));
    auto *Glyph = View.findChild<QLabel *>("objectInputIcon");
    auto *Title = View.findChild<QLabel *>("objectSummary");
    auto *Info = View.findChild<QLabel *>("objectInputInfo");
    QVERIFY(Glyph && Title && Info);
    for (auto Direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      View.setLayoutDirection(Direction);
      QTRY_VERIFY(View.width() <= 480);
      QTRY_VERIFY(Title->isVisible() && Glyph->isVisible() &&
                  Info->isVisible());
      QVERIFY(!Title->wordWrap() && !Info->wordWrap());
      QTRY_VERIFY(Title->text().endsWith("acts"));
      QVERIFY(Title->text().size() < Name.size());
      QCOMPARE(Title->accessibleName(), Name);
      QVERIFY(Title->toolTip().contains(Name));
      QVERIFY(Info->toolTip().contains(QDir(Root.path()).dirName()));
    }
    View.setInput({});
    QVERIFY(!Glyph->isVisible() && !Info->isVisible());
  }

  void findAndEditInWorkbench() {
    QTemporaryDir Root;
    const auto Source = Root.filePath("module.o");
    const auto Bytes = QByteArray::fromStdString(fixture::machoUserNote());
    QVERIFY(write(Source, Bytes));
    neverd::gui::ActionRegistry Registry;
    ObjectInspectorView View(TEST_OBJECT_WORKER, nullptr, &Registry);
    View.resize(940, 445);
    View.show();
    auto *Empty = View.findChild<QLabel *>("objectEmptyHint");
    QVERIFY(Empty && Empty->isVisible() && !Empty->text().isEmpty());
    QVERIFY(!View.findChild<QToolButton *>("inspectFile"));
    QVERIFY(!View.findChild<QToolButton *>("inspectDirectory"));
    QVERIFY(!View.findChild<QWidget *>("objectEditBar"));
    QVERIFY(!View.findChild<QWidget *>("objectEditPreview"));
    QVERIFY(!View.findChild<QAction *>("objectSavePlan"));
    for (auto *Button : View.findChildren<QAbstractButton *>())
      QVERIFY(!Button->isVisible());
    View.followTarget(Source);
    QVERIFY(!Empty->isVisible());
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Tables = View.findChild<QLineEdit *>("objectStructureFilter");
    auto *Find = View.findChild<QPushButton *>("objectFindEditable");
    auto *Cancel = View.findChild<QPushButton *>("objectCancel");
    auto *Edit = View.findChild<QToolButton *>("objectEditValueButton");
    auto *Export = View.findChild<QToolButton *>("objectSaveAsButton");
    auto *Undo = View.findChild<QToolButton *>("objectUndoButton");
    auto *Redo = View.findChild<QToolButton *>("objectRedoButton");
    auto *Status = View.findChild<QLabel *>("objectStatus");
    auto *Details = View.findChild<QPlainTextEdit *>("objectDetails");
    auto *Heading = View.findChild<QLabel *>("objectSummary");
    auto *Format = View.findChild<QLabel *>("objectInputInfo");
    QVERIFY(Fields && Tree && Tables && Find && Cancel && Heading && Format &&
            Edit && Export && Undo && Redo && Status && Details);
    QTRY_VERIFY_WITH_TIMEOUT(Fields->rowCount() && Find->isEnabled(), 15000);
    QTRY_COMPARE(Heading->text(), QStringLiteral("module.o"));
    QVERIFY(Format->text().contains("macho"));
    QVERIFY(Edit->isEnabled() && !Export->isEnabled());
    QVERIFY(Find->isHidden());
    const auto First = Details->toPlainText();
    QVERIFY(First.contains("Editable"));
    QVERIFY(First.contains("Byte order: little-endian"));
    QVERIFY(First.contains("Field: File offset 0x0 (+0x4)"));
    QCOMPARE(Fields->item(0, 3)->text(),
             QStringLiteral("File offset 0x0 (+0x4)"));
    // A display label must not change the coordinates copied for other tools.
    Fields->setFocus();
    QTest::keySequence(Fields, QKeySequence::Copy);
    const auto Copied = QApplication::clipboard()->text();
    QVERIFY(Copied.contains("\tfile 0x0 (+0x4)"));
    QVERIFY(!Copied.contains("File offset"));
    QTest::keyClick(Fields, Qt::Key_Return);
    QTRY_VERIFY(valueEditor(View));
    QCOMPARE(valueEditor(View)->selectedText(), "0xfeedfacf");
    QTest::keyClick(valueEditor(View), Qt::Key_Escape);
    QTRY_VERIFY(!valueEditor(View));

    // A miss or cancellation must not navigate through a series of tables.
    Tables->setText("dylibs");
    QTRY_VERIFY_WITH_TIMEOUT(Find->isVisible() && Find->isEnabled(), 15000);
    const auto *Initial = Tree->currentItem();
    QVERIFY(Initial == tableItem(Tree, "dylibs"));
    QCOMPARE(Fields->rowCount(), 0);
    const auto EmptyDetails = Details->toPlainText();
    Find->click();
    QTRY_VERIFY_WITH_TIMEOUT(Status->text().contains("No editable"), 15000);
    QCOMPARE(Details->toPlainText(), EmptyDetails);
    Tables->clear();
    Find->click();
    QVERIFY(Cancel->isEnabled());
    Cancel->click();
    QCOMPARE(Tree->currentItem(), Initial);
    QCOMPARE(Details->toPlainText(), EmptyDetails);
    Tree->setCurrentItem(tableItem(Tree, "notes"));
    QTRY_COMPARE_WITH_TIMEOUT(Fields->rowCount(), 2, 15000);
    Find->click();
    QTRY_VERIFY_WITH_TIMEOUT(valueEditor(View), 15000);
    auto *Editor = valueEditor(View);
    QVERIFY(Details->toPlainText().contains("Editable"));
    QVERIFY(!QApplication::activeModalWidget());
    const auto Original = QStringLiteral("4f726967696e616c");
    const auto Revised = QStringLiteral("5265766973656421");
    QCOMPARE(Editor->text(), "Original");
    QVERIFY(Editor->hasSelectedText());
    auto *Apply = Editor->findChild<QToolButton *>();
    QVERIFY(Apply && Apply->isEnabled());
    const auto Tick = Apply->icon();
    QTest::keyClicks(Editor, "aa");
    QVERIFY(!Apply->isEnabled());
    QTest::keyClick(Editor, Qt::Key_Return);
    QVERIFY(Status->text().contains("8 printable"));
    QVERIFY(Editor->hasFocus() && !Export->isEnabled());
    QTest::keyClick(Editor, Qt::Key_Escape);
    QTRY_VERIFY(!valueEditor(View));
    QVERIFY(!Export->isEnabled() && !Undo->isEnabled());
    QTest::keyClick(Fields, Qt::Key_F2);
    QTRY_VERIFY(valueEditor(View));
    Editor = valueEditor(View);
    QCOMPARE(Editor->selectedText(), "Original");
    QTest::keyClicks(Editor, "Revised!");
    Apply = Editor->findChild<QToolButton *>();
    QVERIFY(Apply && Apply->isVisible() && Apply->isEnabled());
    QTest::mouseClick(Apply, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(Undo->isEnabled() && Export->isEnabled(), 15000);
    QVERIFY(!valueEditor(View));
    QCOMPARE(Fields->item(Fields->currentRow(), 1)->text(), "Revised!");
    Fields->setFocus();
    QTest::keySequence(Fields, QKeySequence::Copy);
    QVERIFY(QApplication::clipboard()->text().contains("\tRevised!\t"));
    // Recolor only generated byte changes, preserving the reader's selection.
    auto *Report = Details;
    using neverd::gui::ColorRole;
    using neverd::gui::Theme;
    const auto From = Report->document()->find(Original);
    const auto To = Report->document()->find(Revised);
    QCOMPARE(From.block().text(), QStringLiteral("−  ") + Original);
    QCOMPARE(To.block().text(), QStringLiteral("+  ") + Revised);
    Report->setTextCursor(To);
    auto &Colors = Theme::instance();
    const auto Choice = Colors.choice();
    const auto Restore = qScopeGuard([&] {
      Colors.setChoice(Choice);
      Colors.apply();
    });
    for (auto Mode : {Theme::Mode::Light, Theme::Mode::HighContrastDark,
                      Theme::Mode::HighContrastLight, Theme::Mode::Dark}) {
      Colors.setMode(Mode);
      Colors.apply();
      // A white checkbox glyph disappears against the light editor.
      const auto Ink = Colors.chrome("IconEdit");
      const auto Mark = Tick.pixmap(32, 32).toImage();
      bool Found = false;
      for (int Y = 0; Y < Mark.height() && !Found; ++Y)
        for (int X = 0; X < Mark.width(); ++X)
          Found |= Mark.pixelColor(X, Y) == Ink;
      QVERIFY(Found);
      QCOMPARE(From.charFormat().foreground().color(),
               Colors.color(ColorRole::DiffRemoved));
      QCOMPARE(To.charFormat().foreground().color(),
               Colors.color(ColorRole::DiffAdded));
      QCOMPARE(Report->textCursor().selectedText(), Revised);
      QCOMPARE(Fields->item(Fields->currentRow(), 3)->foreground().color(),
               Colors.chrome("SecondaryText"));
      QCOMPARE(Fields->item(Fields->currentRow(), 4)->foreground().color(),
               Colors.color(ColorRole::DiffChanged));
      QVERIFY(Export->isEnabled());
    }
    for (auto Direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      View.setLayoutDirection(Direction);
      View.resize(480, 445);
      QTRY_VERIFY(View.width() <= 480);
      for (auto *Control : {Edit, Undo, Redo, Export}) {
        QVERIFY(Control->isVisible());
        QTRY_VERIFY(View.rect().contains(
            QRect(Control->mapTo(&View, QPoint()), Control->size())));
      }
      QTest::keyClick(Fields, Qt::Key_Return);
      QTRY_VERIFY(valueEditor(View));
      QCOMPARE(valueEditor(View)->layoutDirection(), Qt::LeftToRight);
      QCOMPARE(valueEditor(View)->selectedText(), "Revised!");
      QTest::keyClick(valueEditor(View), Qt::Key_Escape);
      QTRY_VERIFY(!valueEditor(View));
    }
    View.followTarget(Source);
    View.setInput(Root.filePath("unrelated.bin"));
    QCOMPARE(Heading->accessibleDescription(),
             QDir::toNativeSeparators(Source));
    QVERIFY(Export->isEnabled());
    QTest::keySequence(Fields, QKeySequence::Undo);
    QVERIFY(!Export->isEnabled() && Redo->isEnabled());
    QVERIFY(!Details->toPlainText().contains(Revised));
    QTest::keySequence(Fields, QKeySequence::Redo);
    QVERIFY(Export->isEnabled());
    QTest::keyClick(Fields, Qt::Key_Return);
    QTRY_VERIFY(valueEditor(View));
    QTest::keyClicks(valueEditor(View), "Original");
    QTest::keyClick(valueEditor(View), Qt::Key_Return);
    QTRY_VERIFY(!Export->isEnabled());
    QVERIFY(View.requestWorkbenchClose(&View));
    QCOMPARE(read(Source), Bytes);
    View.followTarget({});
    QVERIFY(Empty->isVisible() && !View.hasInput());
    QVERIFY(!Heading->isVisible() && !Fields->rowCount());
    QVERIFY(Details->toPlainText().isEmpty());
    for (auto *Button : View.findChildren<QAbstractButton *>())
      QVERIFY(!Button->isVisible());
  }

  void editedFieldsStayWithTheirInput() {
    QTemporaryDir Root;
    const auto First = Root.filePath("first.o");
    const auto Other = Root.filePath("other.o");
    const auto Saved = Root.filePath("saved.o");
    const auto Bytes = QByteArray::fromStdString(fixture::elfUserNote());
    QVERIFY(write(First, Bytes) && write(Other, Bytes));
    neverd::gui::ActionRegistry Registry;
    QWidget Owner;
    QVBoxLayout Layout(&Owner);
    ObjectInspectorView View(TEST_OBJECT_WORKER, &Owner, &Registry);
    Layout.addWidget(&View);
    QLineEdit Outside(&Owner);
    Layout.addWidget(&Outside);
    auto *Find = View.findChild<QPushButton *>("objectFindEditable");
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Edit = View.findChild<QAction *>("objectEditValue");
    auto *Save = View.findChild<QAction *>("objectSaveAs");
    auto *Undo = View.findChild<QAction *>("objectUndo");
    auto *Redo = View.findChild<QAction *>("objectRedo");
    QVERIFY(Tree && Fields && Find && Edit && Save && Undo && Redo);
    Owner.show();
    View.followTarget(First);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "notes"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "notes"));
    Outside.setFocus();
    QTRY_VERIFY_WITH_TIMEOUT(Edit->isEnabled(), 15000);
    QVERIFY(Outside.hasFocus());
    Edit->trigger();
    QTRY_VERIFY(valueEditor(View));
    QTest::keyClicks(valueEditor(View), "Revised!");
    // A user can switch files while still typing. Committing the first
    // edit starts a worker request; ask about it before leaving this file.
    bool AskedToSwitch = false, Switched = false;
    QTimer Dismiss;
    connect(&Dismiss, &QTimer::timeout, &Owner, [&] {
      if (auto *Box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
        AskedToSwitch = Box->text().contains("first.o");
        Box->reject();
      }
    });
    Dismiss.start(10);
    QVERIFY(!View.requestTargetChange(&Owner, [&] { Switched = true; }));
    QTRY_VERIFY_WITH_TIMEOUT(AskedToSwitch, 15000);
    Dismiss.stop();
    QVERIFY(!Switched && Undo->isEnabled() && Save->isEnabled());
    View.followTarget(First);
    View.setInput(Other);
    QVERIFY(Undo->isEnabled() && Save->isEnabled());

    const auto CheckClose = [&](QMessageBox::StandardButton Choice,
                                bool Accepted, bool SaveFile = false) {
      bool Asked = false, Picked = false;
      QTimer Answer, Picker;
      Picker.setSingleShot(true);
      connect(&Picker, &QTimer::timeout, &Owner, [&] {
        auto *File =
            qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (!File)
          return;
        Picked = File->parentWidget() == &Owner;
        if (SaveFile) {
          File->selectFile(Saved);
          QMetaObject::invokeMethod(File, "accept");
        } else {
          File->close();
        }
      });
      Answer.setSingleShot(true);
      connect(&Answer, &QTimer::timeout, &Owner, [&] {
        auto *Box =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!Box)
          return;
        Asked =
            Box->parentWidget() == &Owner && Box->text().contains("first.o");
        if (Choice == QMessageBox::Save)
          Picker.start(0);
        if (auto *Button = Box->button(Choice))
          Button->click();
        else
          Box->reject();
      });
      Answer.start(0);
      QCOMPARE(View.requestWorkbenchClose(&Owner), Accepted);
      QCOMPARE(Asked, Choice != QMessageBox::NoButton);
      QCOMPARE(Picked, Choice == QMessageBox::Save);
    };
    View.hide();
    CheckClose(QMessageBox::Cancel, false);
    // Another workbench page can still veto a close after Discard.
    CheckClose(QMessageBox::Discard, true);
    CheckClose(QMessageBox::Save, false);
    QVERIFY(!QFile::exists(Saved));
    QSignalSpy Ready(&View, &ObjectInspectorView::workbenchCloseReady);
    CheckClose(QMessageBox::Save, false, true);
    QTRY_COMPARE_WITH_TIMEOUT(Ready.count(), 1, 15000);
    auto Expected = Bytes;
    Expected.replace(Expected.indexOf("Original"), 8, "Revised!");
    QCOMPARE(read(Saved), Expected);
    QCOMPARE(read(First), Bytes);
    CheckClose(QMessageBox::NoButton, true);
    View.show();
    View.followTarget(Other);
    QVERIFY(!Undo->isEnabled() && !Redo->isEnabled() && !Save->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "notes"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "notes"));
    QTRY_VERIFY_WITH_TIMEOUT(Edit->isEnabled(), 15000);
    Edit->trigger();
    QTRY_VERIFY(valueEditor(View));
    QCOMPARE(valueEditor(View)->selectedText(), "Original");
    QTest::keyClick(valueEditor(View), Qt::Key_Escape);
    QTRY_VERIFY(!valueEditor(View));
    QCOMPARE(read(Other), Bytes);
  }

  void editAndCliSaveTheSameCopy() {
    QTemporaryDir Root;
    const auto Source = Root.filePath("sample.o");
    const auto Original = QByteArray::fromStdString(fixture::elfUserNote());
    QVERIFY(write(Source, Original));
    ObjectInspectorView View(TEST_OBJECT_WORKER);
    View.setInput(Source);
    View.show();
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Edit = View.findChild<QAction *>("objectEditValue");
    auto *Save = View.findChild<QAction *>("objectSaveAs");
    QVERIFY(Tree && Fields && Edit && Save);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "notes"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "notes"));
    QTRY_VERIFY_WITH_TIMEOUT(Edit->isEnabled(), 15000);
    const auto Field = Fields->item(Fields->currentRow(), 0)
                           ->data(Qt::UserRole)
                           .toJsonObject();
    Edit->trigger();
    QTRY_VERIFY(valueEditor(View));
    QTest::keyClicks(valueEditor(View), "Revised!");
    QTest::keyClick(valueEditor(View), Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled(), 15000);

    auto Plan = cli({"objedit", Source, "--new-plan"})["plan"].toObject();
    const QJsonObject Change{{"field", Field["id"]},
                             {"old_bytes", Field["bytes"]},
                             {"new_bytes", "5265766973656421"}};
    Plan["operations"] = QJsonArray{Change};
    const auto CLIPlan = Root.filePath("cli-plan.json");
    QVERIFY(write(CLIPlan, QJsonDocument(Plan).toJson()));
    const auto CLIOutput = Root.filePath("cli-copy.o");
    const auto Applied =
        cli({"objedit", Source, "--plan", CLIPlan, "--apply", "-o", CLIOutput});
    QCOMPARE(Applied.value("published").toBool(), true);
    const auto QtOutput = Root.filePath("qt-copy.o");
    chooseFile(View, QtOutput);
    QSignalSpy CloseReady(&View, &ObjectInspectorView::workbenchCloseReady);
    Save->trigger();
    QVERIFY(!Tree->isEnabled());
    QVERIFY(!View.requestWorkbenchClose(&View));
    QTRY_COMPARE_WITH_TIMEOUT(CloseReady.count(), 1, 15000);
    QVERIFY(Tree->isEnabled());
    QVERIFY(!read(QtOutput).isEmpty());
    QCOMPARE(read(QtOutput), read(CLIOutput));
    QCOMPARE(read(Source), Original);
  }

  void versionIsEditedAsANumberAndReopenedFromDisk() {
    QTemporaryDir Root;
    const auto Source = Root.filePath("document.exe");
    const auto Signed = Root.filePath("signed.exe");
    const auto Copy = Root.filePath("document.edited.exe");
    const auto Original = QByteArray::fromStdString(fixture::peUserMetadata());
    QVERIFY(write(Source, Original));
    QVERIFY(write(Signed, QByteArray::fromStdString(fixture::certificatePE())));
    neverd::gui::ActionRegistry Registry;
    ObjectInspectorView View(TEST_OBJECT_WORKER, nullptr, &Registry);
    View.resize(1040, 565);
    View.followTarget(Source);
    View.show();
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Edit = View.findChild<QAction *>("objectEditValue");
    auto *Save = View.findChild<QAction *>("objectSaveAs");
    auto *Status = View.findChild<QLabel *>("objectStatus");
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    QVERIFY(Fields && Edit && Status && Save && Tree);
    const auto Version = [&]() -> QTableWidgetItem * {
      for (int I = 0; I < Fields->rowCount(); ++I)
        if (Fields->item(I, 0)->text() == "MajorImageVersion")
          return Fields->item(I, 1);
      return nullptr;
    };
    QTRY_VERIFY_WITH_TIMEOUT(Version(), 15000);
    Fields->scrollToItem(Version(), QAbstractItemView::PositionAtCenter);
    const auto Point = Fields->visualItemRect(Version()).center();
    QTest::mouseClick(Fields->viewport(), Qt::LeftButton, {}, Point);
    QTest::mouseDClick(Fields->viewport(), Qt::LeftButton, {}, Point);
    QTRY_VERIFY(valueEditor(View));
    QCOMPARE(valueEditor(View)->selectedText(), "0");
    QTest::keyClicks(valueEditor(View), "65536");
    QTest::keyClick(valueEditor(View), Qt::Key_Return);
    QVERIFY(valueEditor(View) && !Save->isEnabled());
    QTest::keyClicks(valueEditor(View), "1025");
    QTest::keyClick(valueEditor(View), Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled(), 15000);
    QCOMPARE(Version()->text(), "1025");
    chooseFile(View, Source);
    Save->trigger();
    QVERIFY(Status->text().contains("Existing files"));
    QCOMPARE(read(Source), Original);
    chooseFile(View, Copy);
    Save->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Tree->isEnabled(), 15000);
    QCOMPARE(read(Source), Original);
    QCOMPARE(read(Copy).mid(0x98 + 44, 2).toHex(), "0104");
    // A reload is different from merely revealing the dock again.
    QVERIFY(write(Source, read(Copy)));
    View.followTarget(Source, true);
    QTRY_VERIFY_WITH_TIMEOUT(Version(), 15000);
    Fields->setCurrentItem(Version());
    QVERIFY(Edit->isEnabled() && !Save->isEnabled());
    Edit->trigger();
    QTRY_VERIFY(valueEditor(View));
    QCOMPARE(valueEditor(View)->selectedText(), "1025");
    QTest::keyClick(valueEditor(View), Qt::Key_Escape);
    QTRY_VERIFY(!valueEditor(View));
    View.followTarget(Signed);
    QTRY_VERIFY_WITH_TIMEOUT(Version(), 15000);
    Fields->setCurrentItem(Version());
    QVERIFY(Edit->isEnabled() && !Save->isEnabled());
    // On the offscreen platform the last file chooser still owns
    // activation. F2 is a widget shortcut and needs real table focus.
    View.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&View));
    Fields->setFocus();
    QTRY_VERIFY(Fields->hasFocus());
    QTest::keyClick(Fields, Qt::Key_F2);
    QTRY_VERIFY(valueEditor(View));
    QCOMPARE(valueEditor(View)->selectedText(), "0");
    QTest::keyClick(valueEditor(View), Qt::Key_Escape);
    QTRY_VERIFY(!valueEditor(View));
  }

  void peDirectoryEditsPreserveTheOtherWord() {
    InspectorAppearance Appearance;
    QVERIFY(Appearance.apply());
    QTemporaryDir Root;
    const auto Path = Root.filePath("directories.exe");
    const auto Copy = Root.filePath("copy.exe");
    auto PE = neverd::web::test::nativePE();
    // Put the fixture's one section at RVA 0x5000. A directory is a
    // pair of DWORDs, even in PE32+.
    constexpr int Header = 0x98, Section = Header + 240;
    constexpr int Entry = Header + 112 + 3 * 8;
    fixture::nativePut(PE, Header + 16, 0x5000, 4);
    fixture::nativePut(PE, Header + 20, 0x5000, 4);
    fixture::nativePut(PE, Header + 56, 0x6000, 4);
    fixture::nativePut(PE, Section + 8, 512, 4);
    fixture::nativePut(PE, Section + 12, 0x5000, 4);
    fixture::nativePut(PE, Entry, 0x5000, 4);
    fixture::nativePut(PE, Entry + 4, 0x1b0, 4);
    // A second entry without a mapped target must still show both words.
    fixture::nativePut(PE, Entry + 4 * 8, 0x9000, 4);
    fixture::nativePut(PE, Entry + 4 * 8 + 4, 0xffffffff, 4);
    const auto Bytes = QByteArray::fromStdString(PE);
    QVERIFY(write(Path, Bytes));
    neverd::gui::ActionRegistry Registry;
    ObjectInspectorView View(TEST_OBJECT_WORKER, nullptr, &Registry);
    View.resize(1100, 640);
    View.followTarget(Path);
    View.show();
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Details = View.findChild<QPlainTextEdit *>("objectDetails");
    auto *Edit = View.findChild<QAction *>("objectEditValue");
    auto *Save = View.findChild<QAction *>("objectSaveAs");
    auto *Undo = View.findChild<QAction *>("objectUndo");
    auto *Redo = View.findChild<QAction *>("objectRedo");
    QVERIFY(Tree && Fields && Details && Edit && Save && Undo && Redo);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "directories"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "directories"));
    QTRY_COMPARE_WITH_TIMEOUT(Fields->rowCount(), 16, 15000);
    Fields->setCurrentCell(3, 0);
    QVERIFY(Edit->isEnabled());
    QCOMPARE(Fields->item(7, 2)->text(), "0xffffffff");
    Appearance.capture(View, "directory");
    Edit->trigger();
    QTRY_VERIFY(valueEditor(View));
    auto *Value = valueEditor(View);
    QCOMPARE(Value->selectedText(), "0x5000");
    QVERIFY(!Fields->isColumnHidden(2));
    QCOMPARE(Fields->horizontalHeaderItem(2)->text(),
             ObjectInspectorView::tr("Size"));
    auto *Address = Fields->item(3, 1);
    auto *Size = Fields->item(3, 2);
    QVERIFY(Address->text().contains("0x5000"));
    QCOMPARE(Size->text(), "0x1b0");
    QVERIFY(Details->toPlainText().contains("432"));
    QVERIFY(Details->toPlainText().contains("00 50 00 00  |  b0 01 00 00"));
    QCOMPARE(Fields->item(0, 2)->text(), "0x0");
    Appearance.capture(View, "directory-address");
    QTest::keyClicks(Value, "0x100000000");
    QTest::keyClick(Value, Qt::Key_Return);
    QCOMPARE(valueEditor(View), Value);
    QVERIFY(Value->hasSelectedText() && !Save->isEnabled());
    QTest::keyClicks(Value, "0x5010");
    QTest::keyClick(Value, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled(), 15000);
    QVERIFY(Address->text().contains("0x5010"));
    QCOMPARE(Size->text(), "0x1b0");

    View.resize(590, 490);
    Fields->setCurrentItem(Size);
    QTest::keyClick(Fields, Qt::Key_F2);
    QTRY_VERIFY(valueEditor(View));
    QCOMPARE(valueEditor(View)->selectedText(), "0x1b0");
    QTRY_VERIFY(
        Fields->viewport()->rect().contains(valueEditor(View)->geometry()));
    View.resize(1100, 640);
    Appearance.capture(View, "directory-size");
    QTest::keyClicks(valueEditor(View), "12");
    QTest::keyClick(valueEditor(View), Qt::Key_Return);
    QTRY_COMPARE(Size->text(), "0xc");
    QVERIFY(Address->text().contains("0x5010"));
    // Replacing the previous diff must not paint the summary as added bytes.
    auto *Document = Details->document();
    QCOMPARE(Document->find("0x5010").charFormat().foreground().style(),
             Qt::NoBrush);
    QCOMPARE(Document->find("10 50 00 00").charFormat().foreground().color(),
             neverd::gui::Theme::instance().color(
                 neverd::gui::ColorRole::DiffAdded));
    Undo->trigger();
    QCOMPARE(Size->text(), "0x1b0");
    QVERIFY(Address->text().contains("0x5010"));
    Redo->trigger();
    QCOMPARE(Size->text(), "0xc");
    Fields->setCurrentCell(1, 0);
    Fields->setCurrentItem(Size);
    QCOMPARE(Document->find("0x5010").charFormat().foreground().style(),
             Qt::NoBrush);
    Fields->setFocus();
    QTest::keySequence(Fields, QKeySequence::Copy);
    QVERIFY(QApplication::clipboard()->text().contains("\t0x5010\t0xc\t"));

    const auto Point = Fields->visualItemRect(Size).center();
    QContextMenuEvent MenuEvent(QContextMenuEvent::Mouse, Point,
                                Fields->viewport()->mapToGlobal(Point));
    QApplication::sendEvent(Fields->viewport(), &MenuEvent);
    auto *Menu = Fields->findChild<QMenu *>("objectFieldMenu");
    QVERIFY(Menu && QTest::qWaitForWindowExposed(Menu));
    auto *Raw = Menu->findChild<QAction *>("objectEditBytes");
    QCOMPARE(Menu->actions().first()->text(),
             ObjectInspectorView::tr("Edit size"));
    QCOMPARE(Menu->actions().at(1)->text(),
             ObjectInspectorView::tr("Edit address"));
    QVERIFY(Raw && Raw->isEnabled());
    QTest::mouseClick(Menu, Qt::LeftButton, {},
                      Menu->actionGeometry(Raw).center());
    QTRY_VERIFY(valueEditor(View));
    QCOMPARE(valueEditor(View)->selectedText(), "10 50 00 00 0c 00 00 00");
    Appearance.capture(View, "directory-bytes");
    QTest::keyClick(valueEditor(View), Qt::Key_Escape);
    QTRY_VERIFY(!valueEditor(View));
    chooseFile(View, Copy);
    Save->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled() && QFile::exists(Copy), 15000);
    auto Expected = Bytes;
    Expected.replace(Entry, 8, QByteArray::fromHex("105000000c000000"));
    QCOMPARE(read(Copy), Expected);
    QCOMPARE(read(Path), Bytes);

    Tree->setCurrentItem(tableItem(Tree, "headers"));
    QTRY_VERIFY_WITH_TIMEOUT(Fields->rowCount() > 30, 15000);
    QVERIFY(Fields->isColumnHidden(2));
    QCOMPARE(Fields->horizontalHeaderItem(1)->text(),
             ObjectInspectorView::tr("Value"));
    Tree->setCurrentItem(tableItem(Tree, "directories"));
    QTRY_COMPARE_WITH_TIMEOUT(Fields->rowCount(), 16, 15000);
    QCOMPARE(Fields->item(3, 2)->text(), "0xc");
  }

  void storedHeaderValuesUseTheirOwnWidthsAndSaveACopy() {
    InspectorAppearance Appearance;
    QVERIFY(Appearance.apply());
    QTemporaryDir Root;
    const auto Source = Root.filePath("headers.exe");
    const auto Copy = Root.filePath("headers.edited.exe");
    const auto Bytes = QByteArray::fromStdString(fixture::certificatePE());
    QVERIFY(write(Source, Bytes));
    neverd::gui::ActionRegistry Registry;
    ObjectInspectorView View(TEST_OBJECT_WORKER, nullptr, &Registry);
    View.resize(1060, 620);
    View.followTarget(Source);
    View.show();
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Edit = View.findChild<QAction *>("objectEditValue");
    auto *Save = View.findChild<QAction *>("objectSaveAs");
    auto *Undo = View.findChild<QAction *>("objectUndo");
    auto *Redo = View.findChild<QAction *>("objectRedo");
    auto *Find = View.findChild<QPushButton *>("objectFindEditable");
    auto *Compare = View.findChild<QPushButton *>("objectCompareCopy");
    QVERIFY(Fields && Edit && Save && Find && Undo && Redo && Compare);
    QSignalSpy Pair(&View, &ObjectInspectorView::compareCopyRequested);
    QTRY_VERIFY_WITH_TIMEOUT(Fields->rowCount() > 30 && Edit->isEnabled(),
                             15000);
    QVERIFY(Find->isHidden());
    for (int I = 0; I < Fields->rowCount(); ++I) {
      QVERIFY2(Fields->item(I, 1)->flags().testFlag(Qt::ItemIsEditable),
               qPrintable(Fields->item(I, 0)->text()));
      QVERIFY(Fields->item(I, 4)->text() != "Read-only");
    }
    const auto Field = [Fields](const QString &Name) -> QTableWidgetItem * {
      for (int I = 0; I < Fields->rowCount(); ++I)
        if (Fields->item(I, 0)->text() == Name)
          return Fields->item(I, 1);
      return nullptr;
    };
    const auto Begin = [&](const QString &Name, const QString &Value) {
      auto *Cell = Field(Name);
      QVERIFY(Cell);
      Fields->setCurrentItem(Cell);
      Fields->setFocus();
      QTest::keyClick(Fields, Qt::Key_F2);
      QTRY_VERIFY(valueEditor(View));
      QCOMPARE(valueEditor(View)->selectedText(), Value);
    };
    auto *Magic = Field("Magic");
    QVERIFY(Magic);
    Fields->setCurrentItem(Magic);
    Fields->scrollToItem(Magic, QAbstractItemView::PositionAtTop);
    Appearance.capture(View, "header");
    Begin("Magic", "0x20b");
    QVERIFY(valueEditor(View));
    QTest::keyClick(valueEditor(View), Qt::Key_Escape);
    QTRY_VERIFY(!valueEditor(View));
    auto *Linker = Field("MajorLinkerVersion");
    QVERIFY(Linker);
    Fields->scrollToItem(Linker);
    const auto Point = Fields->visualItemRect(Linker).center();
    QContextMenuEvent Context(QContextMenuEvent::Mouse, Point,
                              Fields->viewport()->mapToGlobal(Point));
    QApplication::sendEvent(Fields->viewport(), &Context);
    auto *Menu = Fields->findChild<QMenu *>("objectFieldMenu");
    QVERIFY(Menu && Menu->isVisible());
    QCOMPARE(Menu->actions().first(), Edit);
    QVERIFY(Edit->isEnabled());
    // Let the platform expose the popup before clicking. Otherwise its
    // queued activation can arrive after the inline editor has opened.
    QVERIFY(QTest::qWaitForWindowExposed(Menu));
    QTest::mouseClick(Menu, Qt::LeftButton, {},
                      Menu->actionGeometry(Edit).center());
    // The offscreen platform has no window manager to reactivate the
    // owner when a popup goes away. Use real focus for the next shortcut.
    View.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&View));
    QTRY_VERIFY(valueEditor(View) && valueEditor(View)->hasFocus());
    QCOMPARE(valueEditor(View)->selectedText(), "0x0");
    Appearance.capture(View, "editor");
    auto *Editor = valueEditor(View);
    QVERIFY(Editor);
    for (const auto *Invalid : {"256", "-1", "0x", "0x100", "1.2"}) {
      QTest::keyClicks(Editor, Invalid);
      QTest::keyClick(Editor, Qt::Key_Return);
      QCOMPARE(valueEditor(View), Editor);
      QVERIFY(Editor->hasSelectedText() && !Save->isEnabled());
    }
    QTest::keyClicks(Editor, "255");
    QTest::keyClick(Editor, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled(), 15000);
    QCOMPARE(Field("MajorLinkerVersion")->text(), "0xff");
    Begin("ImageBase", "0x140000000");
    Editor = valueEditor(View);
    QVERIFY(Editor);
    QTest::keyClicks(Editor, "18446744073709551616");
    QTest::keyClick(Editor, Qt::Key_Return);
    QCOMPARE(valueEditor(View), Editor);
    QTest::keyClicks(Editor, "0x180000000");
    QTest::keyClick(Editor, Qt::Key_Return);
    QTRY_COMPARE(Field("ImageBase")->text(), "0x180000000");
    Undo->trigger();
    QCOMPARE(Field("ImageBase")->text(), "0x140000000");
    Redo->trigger();
    QCOMPARE(Field("ImageBase")->text(), "0x180000000");
    auto SaveTo = [&](QMessageBox::StandardButton Choice) {
      bool Asked = false;
      QTimer Answer;
      connect(&Answer, &QTimer::timeout, &View, [&] {
        if (auto *Confirm = qobject_cast<QMessageBox *>(
                QApplication::activeModalWidget())) {
          Asked =
              Confirm->parentWidget() == &View &&
              Confirm->defaultButton() == Confirm->button(QMessageBox::Cancel);
          if (auto *Button = Confirm->button(Choice))
            Button->click();
          else
            Confirm->reject();
        }
      });
      Answer.start(10);
      chooseFile(View, Copy);
      Save->trigger();
      QVERIFY(Asked);
    };
    SaveTo(QMessageBox::Cancel);
    QVERIFY(!QFile::exists(Copy));
    QVERIFY(Save->isEnabled());
    QVERIFY(Compare->isHidden());
    SaveTo(QMessageBox::Save);
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled() && QFile::exists(Copy), 15000);
    auto Expected = Bytes;
    Expected[0x98 + 2] = char(255);
    Expected.replace(0x98 + 24, 8, QByteArray::fromHex("0000008001000000"));
    QCOMPARE(read(Copy), Expected);
    QCOMPARE(read(Source), Bytes);
    QTRY_VERIFY(Compare->isVisible());
    auto *Status = View.findChild<QLabel *>("objectStatus");
    QVERIFY(Status);
    QCOMPARE(Status->text(),
             ObjectInspectorView::tr("Saved %1 · Signature may be invalid")
                 .arg(neverd::gui::leftToRight("headers.edited.exe")));
    Appearance.capture(View, "saved");
    Compare->click();
    QCOMPARE(Pair.size(), 1);
    QCOMPARE(Pair.first().at(0).toString(), Source);
    QCOMPARE(Pair.first().at(1).toString(), Copy);
    Undo->trigger();
    QVERIFY(Compare->isHidden());
    Redo->trigger();
    QVERIFY(Compare->isVisible());
  }

  void numericEditsFollowTheFileNotTheHost_data() {
    QTest::addColumn<QByteArray>("Bytes");
    QTest::addColumn<QString>("Name");
    QTest::addColumn<int>("Offset");
    QTest::addColumn<QByteArray>("Stored");
    // Sectionless big-endian PowerPC64 ELF object. e_flags is a four-byte
    // field at 0x30. No cross compiler is needed to exercise the delegate.
    QTest::newRow("elf64-be")
        << QByteArray::fromHex("7f454c4602020100 0000000000000000"
                               "0001001500000001 0000000000000000"
                               "0000000000000000 0000000000000000"
                               "0000000000400000 0000004000000000")
        << QString("e_flags") << 48 << QByteArray::fromHex("00000002");
    QTest::newRow("elf64-le")
        << QByteArray::fromStdString(fixture::elfUserNote())
        << QString("e_flags") << 48 << QByteArray::fromHex("02000000");
    QTest::newRow("coff") << QByteArray::fromStdString(
                                 fixture::coffUserMetadata())
                          << QString("TimeDateStamp") << 4
                          << QByteArray::fromHex("02000000");
    QTest::newRow("macho") << QByteArray::fromStdString(
                                  fixture::machoUserNote())
                           << QString("reserved") << 28
                           << QByteArray::fromHex("02000000");
  }

  void numericEditsFollowTheFileNotTheHost() {
    QFETCH(QByteArray, Bytes);
    QFETCH(QString, Name);
    QFETCH(int, Offset);
    QFETCH(QByteArray, Stored);
    QTemporaryDir Root;
    const auto Path = Root.filePath("module.o");
    const auto Copy = Root.filePath("copy.o");
    QVERIFY(write(Path, Bytes));
    neverd::gui::ActionRegistry Registry;
    ObjectInspectorView View(TEST_OBJECT_WORKER, nullptr, &Registry);
    View.resize(1040, 580);
    View.followTarget(Path);
    View.show();
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Save = View.findChild<QAction *>("objectSaveAs");
    QVERIFY(Fields && Save);
    QTRY_VERIFY_WITH_TIMEOUT(Fields->rowCount() > 0, 15000);
    const auto Match = Fields->findItems(Name, Qt::MatchExactly);
    QCOMPARE(Match.size(), 1);
    Fields->setCurrentItem(Match.first());
    Fields->setFocus();
    QTest::keyClick(Fields, Qt::Key_F2);
    QTRY_VERIFY(valueEditor(View));
    QTest::keyClicks(valueEditor(View), "0x2");
    QTest::keyClick(valueEditor(View), Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled(), 15000);
    chooseFile(View, Copy);
    Save->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled() && QFile::exists(Copy), 15000);
    QCOMPARE(read(Path), Bytes);
    Bytes.replace(Offset, Stored.size(), Stored);
    QCOMPARE(read(Copy), Bytes);
  }

  void versionPartsRoundTripInDisplayOrder() {
    const auto Compiler = QStandardPaths::findExecutable("llvm-rc");
    const auto Linker = QStandardPaths::findExecutable("lld-link");
    if (Compiler.isEmpty() || Linker.isEmpty())
      QSKIP("llvm-rc and lld-link are needed for a resource-only DLL");
    QTemporaryDir Root;
    const auto RC = Root.filePath("version.rc");
    const auto Res = Root.filePath("version.res");
    const auto DLL = Root.filePath("input.dll");
    const auto Output = Root.filePath("copy.dll");
    QVERIFY(write(RC, "1 VERSIONINFO\nFILEVERSION 1,2,3,4\n"
                      "PRODUCTVERSION 5,6,7,8\nBEGIN\nEND\n"));
    QCOMPARE(QProcess::execute(Compiler, {"-no-preprocess", "-fo", Res, RC}),
             0);
    QCOMPARE(QProcess::execute(Linker, {"-dll", "-noentry", "-machine:x64",
                                        "-out:" + DLL, Res}),
             0);
    const auto Original = read(DLL);
    QVERIFY(!Original.isEmpty());
    ObjectInspectorView View(TEST_OBJECT_WORKER);
    View.resize(960, 510);
    View.show();
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Edit = View.findChild<QAction *>("objectEditValue");
    auto *Save = View.findChild<QAction *>("objectSaveAs");
    QVERIFY(Tree && Fields && Edit && Save);
    View.followTarget(DLL);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "version"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "version"));
    QTRY_VERIFY_WITH_TIMEOUT(Edit->isEnabled(), 15000);
    QCOMPARE(Fields->item(0, 1)->text(), "1.2.3.4");
    Fields->setCurrentCell(1, 0);
    Edit->trigger();
    QTRY_VERIFY(valueEditor(View));
    auto *Value = valueEditor(View);
    QCOMPARE(Value->selectedText(), "5.6.7.8");
    for (const auto *Invalid : {"2.3", "1.65536.4.5", "1..2.3", "1.2.3.4.5"}) {
      QTest::keyClicks(Value, Invalid);
      QTest::keyClick(Value, Qt::Key_Return);
      QVERIFY(Value->hasFocus() && !Save->isEnabled());
    }
    QTest::keyClicks(Value, "32768.23.4.65535");
    QTest::keyClick(Value, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled(), 15000);
    QCOMPARE(Fields->item(1, 1)->text(), "32768.23.4.65535");
    chooseFile(View, Output);
    Save->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Tree->isEnabled(), 15000);
    QVERIFY(QFile::exists(Output));
    QCOMPARE(read(DLL), Original);
    View.followTarget(Output);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "version"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "version"));
    QTRY_VERIFY_WITH_TIMEOUT(Edit->isEnabled(), 15000);
    QCOMPARE(Fields->item(0, 1)->text(), "1.2.3.4");
    QCOMPARE(Fields->item(1, 1)->text(), "32768.23.4.65535");
  }

  void changingTheTargetInvalidatesPendingReads() {
    QTemporaryDir Root;
    const auto Large = Root.filePath("large.macho");
    auto Blob = fixture::machoUserNote();
    Blob.append(88, 'a');
    fixture::nativePut(Blob, 240, 96, 8);
    QVERIFY(write(Large, QByteArray::fromStdString(Blob)));
    const auto Other = Root.filePath("other.exe");
    QVERIFY(write(Other, QByteArray::fromStdString(fixture::peUserMetadata())));
    neverd::gui::ActionRegistry Registry;
    ObjectInspectorView View(TEST_OBJECT_WORKER, nullptr, &Registry);
    View.resize(930, 475);
    View.show();
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Edit = View.findChild<QAction *>("objectEditValue");
    auto *Save = View.findChild<QAction *>("objectSaveAs");
    auto *Input = View.findChild<QLabel *>("objectSummary");
    QVERIFY(Fields && Tree && Save && Edit && Input);
    View.followTarget(Large);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "notes"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "notes"));
    QTRY_COMPARE_WITH_TIMEOUT(Fields->rowCount(), 2, 15000);
    Fields->setCurrentCell(1, 0);
    Edit->trigger();
    QVERIFY(!Edit->isEnabled());
    View.followTarget(Other);
    QTRY_VERIFY_WITH_TIMEOUT(Fields->rowCount() > 0, 15000);
    QCOMPARE(Input->text(), "other.exe");
    QVERIFY(!valueEditor(View) && !Save->isEnabled());
    QVERIFY(!tableItem(Tree, "notes"));

    View.followTarget(Large);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "notes"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "notes"));
    QTRY_COMPARE_WITH_TIMEOUT(Fields->rowCount(), 2, 15000);
    Fields->setCurrentCell(1, 0);
    Edit->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(valueEditor(View), 15000);
    QCOMPARE(valueEditor(View)->selectedText(), "Original" + QString(88, 'a'));
    QTest::keyClick(valueEditor(View), Qt::Key_Escape);
    View.followTarget({});
    QVERIFY(!View.hasInput());
    QCOMPARE(Fields->rowCount(), 0);
    QVERIFY(!Save->isEnabled());
  }
};

QTEST_MAIN(ObjectInspectorViewTests)
#include "ObjectInspectorViewTests.moc"
