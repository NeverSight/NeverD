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
#include "ObjectInspectorView.h"

#include <QAction>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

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
    const auto Plan = qEnvironmentVariable("NEVERD_OBJECT_REPLAY_PLAN");
    const auto Output = qEnvironmentVariable("NEVERD_OBJECT_REPLAY_OUTPUT");
    const auto Saved = qEnvironmentVariable("NEVERD_OBJECT_REPLAY_SAVED_PLAN");
    ObjectInspectorView View(TEST_OBJECT_WORKER);
    View.setInput(Input);
    View.show();
    auto *Import = View.findChild<QAction *>("objectImportPlan");
    auto *Export = View.findChild<QAction *>("objectExportCopy");
    auto *Save = View.findChild<QAction *>("objectSavePlan");
    auto *Status = View.findChild<QLabel *>("objectStatus");
    auto *Preview = View.findChild<QPlainTextEdit *>("objectEditPreview");
    QVERIFY(Import && Export && Save && Status && Preview);
    QTRY_VERIFY_WITH_TIMEOUT(Import->isEnabled(), 15000);
    chooseFile(View, Plan);
    Import->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Export->isEnabled(), 15000);
    const auto Mode =
        QJsonDocument::fromJson(read(Plan)).object().value("mode").toString();
    if (Mode == "gguf_reconstruction" || Mode == "web_rewrite")
      QVERIFY(Preview->toPlainText().contains("Output range"));
    if (Mode == "gguf_reconstruction")
      QVERIFY(Preview->toPlainText().contains("Unreferenced input ranges"));
    if (!Saved.isEmpty()) {
      QVERIFY(Save->isEnabled());
      chooseFile(View, Saved);
      Save->trigger();
      QVERIFY(!read(Saved).isEmpty());
    }
    chooseFile(View, Output);
    Export->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(
        Status->text().contains("Exported a validated copy"), 15000);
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
  }

  void oneStagedPlanRunsInBothDirections() {
    QTemporaryDir Root;
    const auto Source = Root.filePath("sample.o");
    const auto Original = QByteArray::fromStdString(fixture::elfUserNote());
    QVERIFY(write(Source, Original));
    ObjectInspectorView View(TEST_OBJECT_WORKER);
    View.setInput(Source);
    View.show();
    auto *Tree = View.findChild<QTreeWidget *>("objectStructure");
    auto *Fields = View.findChild<QTableWidget *>("objectFields");
    auto *Stage = View.findChild<QAction *>("objectStageEdit");
    auto *Save = View.findChild<QAction *>("objectSavePlan");
    auto *Import = View.findChild<QAction *>("objectImportPlan");
    auto *Export = View.findChild<QAction *>("objectExportCopy");
    QVERIFY(Tree && Fields && Stage && Save && Import && Export);
    QTRY_VERIFY_WITH_TIMEOUT(tableItem(Tree, "notes"), 15000);
    Tree->setCurrentItem(tableItem(Tree, "notes"));
    QTRY_VERIFY_WITH_TIMEOUT(Stage->isEnabled(), 15000);
    QTimer::singleShot(0, &View, [&View] {
      if (auto *Dialog = View.findChild<QInputDialog *>()) {
        Dialog->setTextValue("5265766973656421");
        Dialog->accept();
      }
    });
    Stage->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Save->isEnabled(), 15000);
    const auto PlanPath = Root.filePath("qt-plan.json");
    chooseFile(View, PlanPath);
    Save->trigger();
    const auto SavedPlan = QJsonDocument::fromJson(read(PlanPath)).object();
    QVERIFY(!SavedPlan.isEmpty());
    const auto CLIOutput = Root.filePath("cli-copy.o");
    const auto CLIPreview = cli(
        {"objedit", Source, "--plan", PlanPath, "--apply", "-o", CLIOutput});
    QCOMPARE(CLIPreview.value("published").toBool(), true);

    auto Rebound = cli({"objedit", Source, "--new-plan"})["plan"].toObject();
    QCOMPARE(Rebound["sha256"], SavedPlan["sha256"]);
    Rebound["operations"] = SavedPlan["operations"];
    const auto CLIPlan = Root.filePath("cli-plan.json");
    QVERIFY(write(CLIPlan, QJsonDocument(Rebound).toJson()));
    chooseFile(View, CLIPlan);
    Import->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(Export->isEnabled(), 15000);
    const auto QtOutput = Root.filePath("qt-copy.o");
    chooseFile(View, QtOutput);
    Export->trigger();
    const auto *Status = View.findChild<QLabel *>("objectStatus");
    QTRY_VERIFY_WITH_TIMEOUT(
        Status->text().contains("Exported a validated copy"), 15000);
    QVERIFY(!read(QtOutput).isEmpty());
    QCOMPARE(read(QtOutput), read(CLIOutput));
    QCOMPARE(read(Source), Original);
  }
};

QTEST_MAIN(ObjectInspectorViewTests)
#include "ObjectInspectorViewTests.moc"
