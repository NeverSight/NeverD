//===- X87CapabilitiesTests.cpp - Capability presentation contracts
//--------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared-report joins, dispatcher failures, read-only inspection and real
/// worker integration. Optional captures use isolated test preferences.
//===----------------------------------------------------------------------===//

#include "EngineClient.h"
#include "Language.h"
#include "QueryService.h"
#include "Theme.h"
#include "X87CapabilitiesDialog.h"
#include "X87CapabilitiesModel.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QHeaderView>
#include <QImage>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>

using namespace neverd::gui;

namespace {
QJsonObject dimensions(const QString &Consumer = "concrete") {
  return {{"source_mode", "x86-64"},       {"abi", "system-v"},
          {"state_path", "owned-context"}, {"consumer", Consumer},
          {"backend", "portable"},         {"destination", "arm64"}};
}

QJsonObject report() {
  QJsonArray Coverage;
  for (const auto *Consumer : {"concrete", "translation"}) {
    auto Cell = dimensions(Consumer);
    Cell.remove("abi");
    Cell.insert("coverage_class", "finite");
    const bool Concrete = Cell.value("consumer") == QLatin1String("concrete");
    Cell.insert("implemented", Concrete);
    Cell.insert("numerical", Concrete ? "exact" : "unsupported");
    Cell.insert("architectural_state", "conservative-unknown");
    Cell.insert("profile", "fixture-explicit-profile");
    Cell.insert("reason", Concrete ? "finite-only" : "translation-unqualified");
    Cell.insert("requirements",
                "Known incoming payload; valid control word; "
                "masked exceptions. <b>This is plain text.</b>");
    Cell.insert("test_sources", "owned/fixture.cpp");
    Coverage.append(Cell);
  }
  auto Source = dimensions();
  for (const auto *Key : {"consumer", "backend", "destination"})
    Source.remove(Key);
  Source.insert("available", true);
  Source.insert("default_path", false);
  Source.insert("long_double", "binary80; ABI-specific padding");
  Source.insert("call_contract", "External state requires authentication");
  return {{"schema_version", 1},
          {"scope", "static-inventory; no host probe, execution or proof"},
          {"matrix_contract", "Unlisted combinations are unsupported"},
          {"precision", "Exact-only by default"},
          {"evidence", "Source references do not qualify passing runs"},
          {"forms", QJsonArray{QJsonObject{{"id", "FADD_ST"},
                                           {"mnemonic", "FADD"},
                                           {"operands", "ST0, STi"},
                                           {"coverage_class", "finite"}},
                               QJsonObject{{"id", "FSUB_ST"},
                                           {"mnemonic", "FSUB"},
                                           {"operands", "ST0, STi"},
                                           {"coverage_class", "finite"}}}},
          {"coverage", Coverage},
          {"source_paths", QJsonArray{Source}}};
}

struct Harness {
  QList<QJsonObject> Sent;
  QueryService Queries;
  Harness()
      : Queries([this](const QString &Operation, const QJsonObject &Payload,
                       const QString &Revision) {
          const auto ID = QString::number(Sent.size() + 1);
          Sent.append({{"request_id", ID},
                       {"operation", Operation},
                       {"payload", Payload},
                       {"revision", Revision}});
          return ID;
        }) {
    Queries.setAvailable(true);
  }
  void reply(int Index, QJsonObject Payload = report(), QString Error = {}) {
    const auto Request = Sent.at(Index);
    Queries.receive(
        {{"type", "response"},
         {"protocol_major", 1},
         {"request_id", Request.value("request_id")},
         {"operation", Request.value("operation")},
         {"project_id", ""},
         {"revision", "0"},
         {"status", Error.isEmpty() ? "ok" : "error"},
         {"payload", Payload},
         {"error", QJsonObject{{"code", Error}, {"message", Error}}}});
  }
};
} // namespace

class X87CapabilitiesTests final : public QObject {
  Q_OBJECT
  QTemporaryDir Settings;
private slots:
  void initTestCase() {
    QVERIFY(Settings.isValid());
    QCoreApplication::setOrganizationName("NeverDTests");
    QCoreApplication::setApplicationName("X87CapabilitiesTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       Settings.path());
  }
  void numericalAndStateClaimsRemainSeparate() {
    X87CapabilitiesModel Model;
    QString Error;
    QVERIFY2(Model.setReport(report(), Error), qPrintable(Error));
    QCOMPARE(Model.report(), report());
    Model.setDimensions(dimensions());
    QCOMPARE(Model.rowCount(), 2);
    QCOMPARE(Model.data(Model.index(0, 3)).toString(), "exact");
    QCOMPARE(Model.data(Model.index(0, 4)).toString(), "conservative-unknown");
    QCOMPARE(Model.capability(0), Model.capability(1));
    QVERIFY(!Model.sourcePath().value("default_path").toBool());
    Model.setDimensions(dimensions("translation"));
    QVERIFY(!Model.capability(0).value("implemented").toBool());
    QCOMPARE(Model.capability(0).value("reason").toString(),
             "translation-unqualified");
    auto Unlisted = dimensions();
    Unlisted.insert("source_mode", "i386");
    Model.setDimensions(Unlisted);
    QVERIFY(Model.capability(0).isEmpty());
    QVERIFY(Model.sourcePath().isEmpty());
    QCOMPARE(Model.data(Model.index(0, 3)).toString(), "unsupported");
  }
  void malformedOrNewSchemasClearPreviousClaims() {
    X87CapabilitiesModel Model;
    QString Error;
    for (int Mutation = 0; Mutation != 4; ++Mutation) {
      QVERIFY(Model.setReport(report(), Error));
      auto Bad = report();
      if (Mutation == 0)
        Bad.insert("schema_version", 2);
      if (Mutation == 1)
        Bad.insert("forms", QJsonArray{});
      auto Cells = Bad.value("coverage").toArray();
      if (Mutation == 2)
        Cells.append(Cells.first());
      if (Mutation == 3) {
        auto Cell = Cells.first().toObject();
        Cell.insert("implemented", "yes");
        Cells.replace(0, Cell);
      }
      Bad.insert("coverage", Cells);
      QVERIFY(!Model.setReport(Bad, Error));
      QVERIFY(!Error.isEmpty());
      QCOMPARE(Model.rowCount(), 0);
      QVERIFY(Model.report().isEmpty());
    }
  }
  void localizedSupportRemainsSearchableByReportValue() {
    const auto Saved = currentLanguage();
    const auto Restore = qScopeGuard([&] { applyLanguage(Saved); });
    applyLanguage("zh-CN");
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    Dialog.show();
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    auto Report = report();
    auto Cells = Report.value("coverage").toArray();
    auto Cell = Cells.first().toObject();
    Cell.insert("numerical", "supported-exact");
    Cell.insert("reason", "unsupported-or-malformed-encoding");
    Cell.insert("requirements", "none");
    Cells.replace(0, Cell);
    Report.insert("coverage", Cells);
    H.reply(0, Report);
    auto *Table = Dialog.findChild<QTableView *>("x87Forms");
    auto *Search = Dialog.findChild<QLineEdit *>("x87Filter");
    auto *Details = Dialog.findChild<QPlainTextEdit *>("x87Details");
    auto *Model = Dialog.findChild<X87CapabilitiesModel *>();
    auto *Status = Dialog.findChild<QLabel *>("x87Status");
    QVERIFY(Table && Search && Details && Model && Status);
    QTRY_COMPARE(Table->model()->rowCount(), 2);
    auto *Consumer = Dialog.findChild<QComboBox *>("consumer");
    QVERIFY(Consumer);
    QCOMPARE(Consumer->currentText(), QStringLiteral("具体执行"));
    QCOMPARE(Consumer->currentData().toString(), "concrete");
    QCOMPARE(Consumer->toolTip(), "concrete");
    QCOMPARE(Model->data(Model->index(0, 3)), QStringLiteral("精确支持"));
    QCOMPARE(Model->data(Model->index(0, 4)), QStringLiteral("保守判定为未知"));
    QVERIFY(Model->data(Model->index(0, 4), Qt::ToolTipRole)
                .toString()
                .contains("conservative-unknown"));
    QVERIFY(Details->toPlainText().contains(
        QStringLiteral("编码不受支持或格式有误")));
    QVERIFY(Details->toPlainText().contains("owned/fixture.cpp"));
    QVERIFY(Details->toPlainText().contains(
        "External state requires authentication"));
    Search->setText(QStringLiteral("保守判定"));
    QCOMPARE(Table->model()->rowCount(), 2);
    Search->setText("conservative-unknown");
    QCOMPARE(Table->model()->rowCount(), 2);
    Table->setCurrentIndex(Table->model()->index(1, 0));
    applyLanguage("en");
    QTRY_COMPARE(Dialog.windowTitle(), "x87 support");
    QCOMPARE(Consumer->currentData().toString(), "concrete");
    QCOMPARE(Consumer->currentText(), "concrete");
    QTRY_VERIFY(
        Details->toPlainText().contains("unsupported-or-malformed-encoding"));
    QCOMPARE(Table->currentIndex().row(), 1);
    QCOMPARE(Model->report(), Report);
    QCOMPARE(H.Sent.size(), 1);
    Search->setText("unlisted-filter");
    applyLanguage("zh-CN");
    QTRY_VERIFY(Status->text().contains(QStringLiteral("种指令形式")));
    Search->clear();
    Consumer->setCurrentIndex(Consumer->findData("translation"));
    QCOMPARE(Consumer->currentText(), QStringLiteral("二进制翻译"));
    QCOMPARE(Consumer->toolTip(), "translation");
    QCOMPARE(Model->data(Model->index(0, 3)), QStringLiteral("不支持"));
    QVERIFY(Details->toPlainText().contains("translation-unqualified"));
    Dialog.findChild<QPushButton *>("x87Reload")->click();
    QTRY_COMPARE(H.Sent.size(), 2);
    H.reply(1, {}, "This engine does not report x87 capabilities");
    QTRY_VERIFY(Status->text().contains(QStringLiteral("不提供 x87")));
    applyLanguage("en");
    QTRY_VERIFY(Status->text().contains(
        "This engine does not report x87 capabilities"));
    QCOMPARE(H.Sent.size(), 2);
  }
  void inspectionUsesOnlyTheReadDispatcher() {
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    auto *Model = Dialog.findChild<X87CapabilitiesModel *>();
    auto *Status = Dialog.findChild<QLabel *>("x87Status");
    Dialog.show();
    Dialog.setProviderAvailable(false, false);
    QVERIFY(Status->text().contains("disconnected"));
    Dialog.setProviderAvailable(true, false);
    QVERIFY(H.Sent.isEmpty());
    QVERIFY(Status->text().contains("does not provide"));
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    QCOMPARE(H.Sent.first().value("operation").toString(), "x87_capabilities");
    QVERIFY(H.Sent.first().value("payload").toObject().isEmpty());
    H.reply(0);
    QTRY_COMPARE(Model->rowCount(), 2);
    QCOMPARE(H.Queries.revision(), "0");
    QVERIFY(H.Queries.projectId().isEmpty());
    auto *Details = Dialog.findChild<QPlainTextEdit *>("x87Details");
    QVERIFY(Details->toPlainText().contains("<b>This is plain text.</b>"));
    auto *Consumer = Dialog.findChild<QComboBox *>("consumer");
    Consumer->setCurrentText("translation");
    QVERIFY(Details->toPlainText().contains("translation-unqualified"));
    auto *Search = Dialog.findChild<QLineEdit *>("x87Filter");
    Search->setFocus();
    QTest::keyClicks(Search, "nothing-matches");
    QCOMPARE(Dialog.findChild<QTableView *>("x87Forms")->model()->rowCount(),
             0);
    QVERIFY(Details->toPlainText().contains("Clear the filter"));
    Search->clear();
    QTest::keyClick(Search, Qt::Key_Tab);
    QVERIFY(Dialog.focusWidget() != Search);
    QCOMPARE(H.Sent.size(), 1);
    Dialog.setProviderAvailable(false, false);
    QCOMPARE(Model->rowCount(), 0);
    QVERIFY(Status->text().contains("disconnected"));
    QTest::keyClick(&Dialog, Qt::Key_Escape);
    QVERIFY(!Dialog.isVisible());
  }
  void filterKeepsAPreviewAndReturnsFromNoResults() {
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    auto *Search = Dialog.findChild<QLineEdit *>("x87Filter");
    auto *Table = Dialog.findChild<QTableView *>("x87Forms");
    auto *Details = Dialog.findChild<QPlainTextEdit *>("x87Details");
    auto *Status = Dialog.findChild<QLabel *>("x87Status");
    QVERIFY(Table && Search && Details && Status);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    H.reply(0);
    QTRY_COMPARE(Table->model()->rowCount(), 2);
    Search->setText("FSUB");
    QCOMPARE(Table->model()->rowCount(), 1);
    QVERIFY(Details->toPlainText().startsWith("FSUB_ST"));
    QVERIFY(Status->text().contains("1 / 2"));
    Search->setText("no matches");
    QCOMPARE(Table->model()->rowCount(), 0);
    QVERIFY(!Table->currentIndex().isValid());
    QVERIFY(!Details->toPlainText().contains("FSUB_ST"));
    auto *Hint = Table->viewport()->findChild<QLabel *>();
    QVERIFY(Hint && Hint->isVisible() && !Hint->text().isEmpty());
    Search->clear();
    QVERIFY(!Hint->isVisible());
    QCOMPARE(Table->currentIndex(), Table->model()->index(0, 0));
    QVERIFY(Table->selectionModel()->isRowSelected(0));
    QVERIFY(Details->toPlainText().startsWith("FADD_ST"));
    QVERIFY(!Status->text().contains("1 / 2"));
    // A profile can change which rows match without changing the filter.
    Search->setText("exact");
    auto *Consumer = Dialog.findChild<QComboBox *>("consumer");
    QVERIFY(Consumer);
    Consumer->setCurrentText("translation");
    QCOMPARE(Table->model()->rowCount(), 0);
    QVERIFY(Hint->isVisible());
    Consumer->setCurrentText("concrete");
    QCOMPARE(Table->currentIndex().row(), 0);
    QVERIFY(!Hint->isVisible());
    Search->setText("no matches");
    Dialog.setProviderAvailable(false, false);
    QVERIFY(!Hint->isVisible());
    QVERIFY(Details->toPlainText().isEmpty());
    QVERIFY(Status->text().contains("disconnected"));
    Search->clear();
    QVERIFY(Status->text().contains("disconnected"));
    QCOMPARE(H.Sent.size(), 1);
  }

  void browseFromTheFilterWithoutLosingTextOrFocus() {
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    auto *Search = Dialog.findChild<QLineEdit *>("x87Filter");
    auto *Table = Dialog.findChild<QTableView *>("x87Forms");
    auto *Details = Dialog.findChild<QPlainTextEdit *>("x87Details");
    QVERIFY(Table && Search && Details);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    H.reply(0);
    QTRY_COMPARE(Table->model()->rowCount(), 2);
    Search->setFocus();
    Search->setText("st0");
    Search->selectAll();
    QTest::keyClick(Search, Qt::Key_Down);
    QCOMPARE(Table->currentIndex().row(), 1);
    QVERIFY(Details->toPlainText().startsWith("FSUB_ST"));
    QCOMPARE(Dialog.focusWidget(), Search);
    QCOMPARE(Search->selectedText(), "st0");
    Search->clear();
    QCOMPARE(Table->currentIndex().row(), 1);
    QTest::keyClick(Search, Qt::Key_Up);
    QCOMPARE(Table->currentIndex().row(), 0);
    QVERIFY(Details->toPlainText().startsWith("FADD_ST"));
    QTest::keyClick(Search, Qt::Key_Tab);
    QCOMPARE(Dialog.focusWidget(), Table);
    QTest::keyClick(Table, Qt::Key_Tab);
    QCOMPARE(Dialog.focusWidget(), Details);
    QTest::keyClick(Details, Qt::Key_Backtab, Qt::ShiftModifier);
    QCOMPARE(Dialog.focusWidget(), Table);
    QCOMPARE(Table->currentIndex(), Table->model()->index(0, 0));
    QCOMPARE(H.Sent.size(), 1);
  }

  void clearingFilterKeepsTheLateFormInView() {
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    auto *Search = Dialog.findChild<QLineEdit *>("x87Filter");
    auto *Table = Dialog.findChild<QTableView *>("x87Forms");
    auto *Details = Dialog.findChild<QPlainTextEdit *>("x87Details");
    QVERIFY(Search && Table && Details);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    auto Report = report();
    auto Forms = Report.value("forms").toArray();
    auto Form = Forms.first().toObject();
    for (int I = 0; I < 48; ++I) {
      Form.insert("id", QString("FADD_%1").arg(I));
      Forms.prepend(Form);
    }
    Report.insert("forms", Forms);
    H.reply(0, Report);
    QTRY_COMPARE(Table->model()->rowCount(), Forms.size());
    Search->setFocus();
    Search->setText("FSUB");
    QCOMPARE(Table->model()->rowCount(), 1);
    QVERIFY(Details->toPlainText().startsWith("FSUB_ST"));
    Search->clear();
    QCoreApplication::processEvents();
    const int Last = Forms.size() - 1;
    QCOMPARE(Table->currentIndex().row(), Last);
    QVERIFY(Table->selectionModel()->isRowSelected(Last));
    QVERIFY(Table->rowViewportPosition(Last) >= 0);
    QVERIFY(Table->rowViewportPosition(Last) + Table->rowHeight(Last) <=
            Table->viewport()->height());
    QCOMPARE(Dialog.focusWidget(), Search);
    QCOMPARE(H.Sent.size(), 1);
  }

  void unavailableReportKeepsTheQueryWithoutStaleControls() {
    auto &Palette = Theme::instance();
    Palette.apply();
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    auto *Search = Dialog.findChild<QLineEdit *>("x87Filter");
    auto *Table = Dialog.findChild<QTableView *>("x87Forms");
    auto *Details = Dialog.findChild<QPlainTextEdit *>("x87Details");
    auto *Status = Dialog.findChild<QLabel *>("x87Status");
    auto *Reload = Dialog.findChild<QPushButton *>("x87Reload");
    auto *Consumer = Dialog.findChild<QComboBox *>("consumer");
    QVERIFY(Search && Table && Details && Status && Reload && Consumer);
    Dialog.setProviderAvailable(true, false);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    const int UnavailableHeight = Dialog.height();
    const auto Capture = qEnvironmentVariable("NEVERD_X87_GUI_CAPTURES");
    if (!Capture.isEmpty()) {
      QVERIFY(QDir().mkpath(Capture));
      QVERIFY(Dialog.grab().save(QDir(Capture).filePath("x87-offline.png")));
    }
    QVERIFY(Status->isVisible() && Status->text().contains("does not provide"));
    QVERIFY(!Reload->isEnabled());
    QVERIFY(Search->isVisible() && Search->isEnabled());
    QVERIFY(
        Search->contentsRect().marginsRemoved(Search->textMargins()).width() >=
        Search->fontMetrics().horizontalAdvance(Search->placeholderText()));
    QVERIFY(!Consumer->isVisible() && !Table->isVisible() &&
            !Details->isVisible());
    Search->setFocus();
    QTest::keyClicks(Search, "FSUB");
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    H.reply(0);
    QTRY_VERIFY(Details->toPlainText().startsWith("FSUB_ST"));
    QVERIFY(Consumer->isVisible() && Table->isVisible() &&
            Details->isVisible());
    QVERIFY(Dialog.height() > UnavailableHeight);
    Consumer->setCurrentText("translation");
    Dialog.resize(Dialog.width(), Dialog.height() + 60);
    const auto ChosenSize = Dialog.size();
    Dialog.setProviderAvailable(false, false);
    QVERIFY(!Consumer->isVisible() && !Table->isVisible() &&
            !Details->isVisible());
    QVERIFY(Status->isVisible() && Status->text().contains("disconnected"));
    QCOMPARE(Dialog.size(), ChosenSize);
    QCOMPARE(Dialog.focusWidget(), Search);
    QCOMPARE(Search->text(), "FSUB");
    Search->clear();
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 2);
    H.reply(1);
    QTRY_COMPARE(Table->model()->rowCount(), 2);
    QCOMPARE(Consumer->currentData().toString(), "translation");
    QCOMPARE(Dialog.size(), ChosenSize);
  }

  void palettesLeaveReaderWidthsAndSelectionsAlone() {
    auto &Palette = Theme::instance();
    const auto Choice = Palette.choice();
    const auto Restore = qScopeGuard([&] { Palette.setChoice(Choice); });
    Palette.setMode(Theme::Mode::Dark);
    Palette.apply();
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    auto *Table = Dialog.findChild<QTableView *>("x87Forms");
    auto *Details = Dialog.findChild<QPlainTextEdit *>("x87Details");
    QVERIFY(Table && Details);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    H.reply(0);
    QTRY_COMPARE(Table->model()->rowCount(), 2);
    QCoreApplication::processEvents();
    Table->setColumnWidth(0, Table->columnWidth(0) + 48);
    const int Chosen = Table->columnWidth(0);
    const auto Literal = Details->toPlainText();
    QVERIFY(Details->find("<b>This is plain text.</b>"));
    for (auto Mode : {Theme::Mode::HighContrastLight, Theme::Mode::Light,
                      Theme::Mode::HighContrastDark, Theme::Mode::Dark}) {
      Palette.setMode(Mode);
      QCoreApplication::processEvents();
      QCOMPARE(Table->columnWidth(0), Chosen);
      QCOMPARE(Details->toPlainText(), Literal);
      QCOMPARE(Details->textCursor().selectedText(),
               "<b>This is plain text.</b>");
      Table->setFocus();
      Details->setFocus(Qt::TabFocusReason);
      QTRY_VERIFY(Details->hasFocus());
      const auto Capture = qEnvironmentVariable("NEVERD_X87_GUI_CAPTURES");
      if (!Capture.isEmpty()) {
        QVERIFY(QDir().mkpath(Capture));
        const auto Name = QString("x87-details-%1.png")
                              .arg(Theme::choiceName(Palette.choice()));
        QVERIFY(Dialog.grab().save(QDir(Capture).filePath(Name)));
      }
      const auto Focused = Details->grab().toImage();
      const int X = Focused.width() / 2;
      QCOMPARE(Focused.pixelColor(X, Focused.height() - 1),
               Palette.chrome("FieldFocus"));
      QCOMPARE(Focused.pixelColor(X, 0) == Palette.chrome("FieldFocus"),
               Palette.highContrast());
    }
    QCOMPARE(H.Sent.size(), 1);
    auto *Reload = Dialog.findChild<QPushButton *>("x87Reload");
    QVERIFY(Reload);
    Reload->click();
    QTRY_COMPARE(H.Sent.size(), 2);
    H.reply(1);
    QTRY_COMPARE(Table->model()->rowCount(), 2);
    QCOMPARE(Table->columnWidth(0), Chosen);
    const auto Profile = Table->model()->index(0, 5);
    QCOMPARE(Profile.data(Qt::ToolTipRole).toString(),
             Profile.data().toString());
  }

  void returnInTheFilterDoesNotReload() {
    // Reload was the dialog's default by Qt's choice of its first push
    // button, so Return in the filter fetched the inventory again.
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    H.reply(0);
    auto *Search = Dialog.findChild<QLineEdit *>("x87Filter");
    QVERIFY(Search && Search->isClearButtonEnabled());
    QVERIFY(!Search->textMargins().isNull());
    Search->setFocus();
    QTest::keyClick(Search, Qt::Key_Return);
    QTest::qWait(50);
    QCOMPARE(H.Sent.size(), 1);
    QVERIFY(Dialog.isVisible());
    // The button itself still takes the key.
    auto *Reload = Dialog.findChild<QPushButton *>("x87Reload");
    QVERIFY(Reload && Reload->isFlat() && !Reload->icon().isNull());
    Reload->setFocus();
    QTest::keyClick(Reload, Qt::Key_Return);
    QTRY_COMPARE(H.Sent.size(), 2);
    // No button is the default; Close, the way on from an inventory that is
    // only read, wears the accent.
    QStringList Accented;
    for (const auto *Button : Dialog.findChildren<QPushButton *>()) {
      QVERIFY2(!Button->isDefault() && !Button->autoDefault(),
               qPrintable(Button->text()));
      if (Button->property("mainAction").toBool())
        Accented.append(Button->text());
    }
    QCOMPARE(Accented, QStringList{QStringLiteral("Close")});
  }

  void reloadKeepsItsWidthAcrossThemes() {
    auto &Palette = Theme::instance();
    const auto Choice = Palette.choice();
    const auto Restore = qScopeGuard([&] { Palette.setChoice(Choice); });
    Palette.setMode(Theme::Mode::Dark);
    Palette.apply();
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    auto *Reload = Dialog.findChild<QPushButton *>("x87Reload");
    QVERIFY(Reload);
    const int Width = Reload->sizeHint().width();
    for (auto Mode : {Theme::Mode::Light, Theme::Mode::HighContrastLight,
                      Theme::Mode::HighContrastDark, Theme::Mode::Dark}) {
      Palette.setMode(Mode);
      QCOMPARE(Reload->sizeHint().width(), Width);
    }
  }

  void errorsAndRetiredResponsesNeverBecomeSupport() {
    Harness H;
    X87CapabilitiesDialog Dialog(H.Queries);
    auto *Model = Dialog.findChild<X87CapabilitiesModel *>();
    auto *Status = Dialog.findChild<QLabel *>("x87Status");
    Dialog.setProviderAvailable(true, true);
    QTRY_COMPARE(H.Sent.size(), 1);
    H.reply(0, {}, "unsupported");
    QTRY_VERIFY(Status->text().contains("unsupported"));
    QCOMPARE(Model->rowCount(), 0);
    Dialog.findChild<QPushButton *>("x87Reload")->click();
    QTRY_COMPARE(H.Sent.size(), 2);
    Dialog.setProviderAvailable(false, false);
    H.reply(1);
    QTest::qWait(1);
    QCOMPARE(Model->rowCount(), 0);
    QVERIFY(Status->text().contains("disconnected"));
  }
  void realWorkerReportAndCaptures() {
#ifdef TEST_REAL_WORKER
    EngineClient Client;
    QueryService Queries(&Client);
    X87CapabilitiesDialog Dialog(Queries);
    QSignalSpy Sent(&Client, &EngineClient::sendRequested);
    connect(&Client, &EngineClient::message, &Dialog,
            [&](const QJsonObject &Message) {
              if (Message.value("type") == QLatin1String("hello")) {
                Queries.setAvailable(true);
                Dialog.setProviderAvailable(true,
                                            Message.value("capabilities")
                                                .toArray()
                                                .contains("x87_capabilities"));
              }
            });
    Client.start(TEST_REAL_WORKER);
    Dialog.show();
    auto *Model = Dialog.findChild<X87CapabilitiesModel *>();
    QTRY_VERIFY_WITH_TIMEOUT(Model->rowCount() > 0, 15000);
    QCOMPARE(Sent.size(), 1);
    QCOMPARE(Sent.first().first().toJsonObject().value("operation").toString(),
             "x87_capabilities");
    QCOMPARE(Queries.revision(), "0");
    const auto RawReport = Model->report();
    X87CapabilitiesModel Projection;
    QString Error;
    QVERIFY2(Projection.setReport(RawReport, Error), qPrintable(Error));
    const auto RawCoverage = RawReport.value("coverage").toArray();
    for (const auto *Consumer : {"llvm", "high-c", "llvm-c", "translation"}) {
      const auto Selected = dimensions(Consumer);
      Projection.setDimensions(Selected);
      bool SawAdmitted = false, SawRefused = false;
      for (int Row = 0; Row != Projection.rowCount(); ++Row) {
        const auto Form = Projection.form(Row);
        QJsonObject Expected;
        for (const auto &Value : RawCoverage) {
          const auto Cell = Value.toObject();
          bool Matches =
              Cell.value("coverage_class") == Form.value("coverage_class");
          for (auto It = Selected.begin(); It != Selected.end(); ++It)
            if (It.key() != "abi")
              Matches &= Cell.value(It.key()) == It.value();
          if (Matches) {
            QVERIFY(Expected.isEmpty());
            Expected = Cell;
          }
        }
        QVERIFY(!Expected.isEmpty());
        QCOMPARE(Projection.capability(Row), Expected);
        SawAdmitted |= Expected.value("implemented").toBool();
        SawRefused |= !Expected.value("implemented").toBool();
      }
      QVERIFY(SawAdmitted);
      QVERIFY(SawRefused);
    }
    const auto Selected = dimensions("translation");
    for (auto It = Selected.begin(); It != Selected.end(); ++It) {
      auto *Selector = Dialog.findChild<QComboBox *>(It.key());
      QVERIFY(Selector);
      QVERIFY(Selector->findText(It.value().toString()) >= 0);
      Selector->setCurrentText(It.value().toString());
    }
    Dialog.findChild<QLineEdit *>("x87Filter")->setText("m80");
    auto *Details = Dialog.findChild<QPlainTextEdit *>("x87Details");
    QTRY_VERIFY(Details->toPlainText().contains(
        "explicit-portable-x87-translation-v1"));
    auto *Table = Dialog.findChild<QTableView *>("x87Forms");
    QVERIFY(Table->model()->rowCount() > 0);
    QCOMPARE(Table->model()->index(0, 4).data().toString(),
             "conservative-unknown");
    const auto Capture = qEnvironmentVariable("NEVERD_X87_GUI_CAPTURES");
    if (!Capture.isEmpty()) {
      QVERIFY(QDir().mkpath(Capture));
      for (auto Mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
        Theme::instance().setMode(Mode);
        Theme::instance().apply();
        for (const auto Size : {QSize(1100, 850), QSize(720, 620)}) {
          Dialog.resize(Size);
          QTest::qWait(20);
          const auto Name =
              QString("x87-%1-%2.png")
                  .arg(Mode == Theme::Mode::Light ? "light" : "dark")
                  .arg(Size.width());
          QVERIFY(Dialog.grab().save(QDir(Capture).filePath(Name)));
        }
      }
      Dialog.setLayoutDirection(Qt::RightToLeft);
      QTest::qWait(20);
      QVERIFY(Dialog.grab().save(QDir(Capture).filePath("x87-rtl.png")));
      Dialog.setProviderAvailable(true, false);
      QTest::qWait(20);
      QVERIFY(
          Dialog.grab().save(QDir(Capture).filePath("x87-unavailable.png")));
    }
    Client.stop();
#else
    QSKIP("Real worker was not enabled in this build");
#endif
  }
};

QTEST_MAIN(X87CapabilitiesTests)
#include "X87CapabilitiesTests.moc"
