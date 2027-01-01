//===- WebReviewTests.cpp - Offline package GUI contracts ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// C++ journal, model and production worker cases. No target runtime or script
/// is used to generate fixtures or analyze evidence.
///
//===----------------------------------------------------------------------===//

#include "Docking.h"
#include "MainWindow.h"
#include "PackageArchiveFixture.h"
#include "Session.h"
#include "Theme.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"
#include "web/FindingModel.h"
#include "web/PackageReviewDialog.h"
#include "web/PackageSession.h"
#include "web/ReviewJournal.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFontInfo>
#include <QGroupBox>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>

using namespace neverd::gui::web;

namespace {
QString id(char C) { return QString(64, QLatin1Char(C)); }
QJsonObject summary() {
  return {{"package_assessment_id", id('a')},
          {"review_root_id", id('b')},
          {"review_head_id", id('d')}};
}
QJsonArray decisions() {
  return {QJsonObject{{"decision_id", id('c')},
                      {"package_assessment_id", id('a')},
                      {"finding_id", id('e')},
                      {"parent_head_id", id('b')},
                      {"disposition", "needs_review"},
                      {"decision_index", 0},
                      {"assertion_source", "caller"}},
          QJsonObject{{"decision_id", id('d')},
                      {"package_assessment_id", id('a')},
                      {"finding_id", id('e')},
                      {"parent_head_id", id('c')},
                      {"disposition", "false_positive"},
                      {"decision_index", 1},
                      {"assertion_source", "caller"}}};
}
bool write(const QString &Path, const QByteArray &Bytes) {
  QFile File(Path);
  return File.open(QIODevice::WriteOnly) && File.write(Bytes) == Bytes.size();
}
QString artifact(const PackageSession &Session, int Index) {
  return Session.artifacts()[Index].toObject()["artifact_id"].toString();
}
constexpr int TimeoutMs = 15000;
} // namespace

class WebReviewTests : public QObject {
  Q_OBJECT
  bool WebAvailable = false;
private slots:
  void initTestCase() {
    neverd::gui::configureDocking();
    neverd::gui::Theme::instance().apply();
    PackageSession Probe(QString::fromLocal8Bit(TEST_WEB_WORKER));
    QTRY_VERIFY_WITH_TIMEOUT(!Probe.busy(), TimeoutMs);
    WebAvailable = Probe.ready();
    if (!WebAvailable)
      QCOMPARE(Probe.error(), QStringLiteral("capability_unavailable"));
  }
  void journalRoundTripAndAtomicRefusal() {
    QTemporaryDir Directory;
    const auto Path = Directory.filePath(QStringLiteral("review.ndreview"));
    const auto Journal = ReviewJournal::create(summary(), decisions());
    QString Error;
    QVERIFY(ReviewJournal::save(Path, Journal, Error));
    QVERIFY(Error.isEmpty());
    const auto Loaded = ReviewJournal::load(Path, Error);
    QVERIFY(Loaded);
    QCOMPARE(*Loaded, Journal);
    auto Invalid = Journal;
    Invalid["notes"] = "PRIVATE_NOTE";
    QVERIFY(!ReviewJournal::save(Path, Invalid, Error));
    QCOMPARE(Error, QStringLiteral("invalid_review_journal"));
    QCOMPARE(*ReviewJournal::load(Path, Error), Journal);
    QFile File(Path);
    QVERIFY(File.open(QIODevice::ReadOnly));
    QVERIFY(!File.readAll().contains("PRIVATE_NOTE"));
    QVERIFY(!ReviewJournal::save(
        Directory.filePath(QStringLiteral("missing/review")), Journal, Error));
  }

  void journalSchemaAndChainRefusals_data() {
    QTest::addColumn<int>("Mutation");
    for (int I = 0; I < 8; ++I)
      QTest::newRow(qPrintable(QString::number(I))) << I;
  }
  void journalSchemaAndChainRefusals() {
    QFETCH(int, Mutation);
    auto Journal = ReviewJournal::create(summary(), decisions());
    auto Rows = Journal["decisions"].toArray();
    auto Row = Rows[1].toObject();
    switch (Mutation) {
    case 0:
      Journal["profile"] = "future";
      break;
    case 1:
      Journal["schema_version"] = 2;
      break;
    case 2:
      Row["disposition"] = "safe";
      break;
    case 3:
      Row["parent_head_id"] = id('b');
      break;
    case 4:
      Row["decision_index"] = 0;
      break;
    case 5:
      Row["assertion_source"] = "analyzer";
      break;
    case 6:
      Row["finding_id"] = QString(64, u'G');
      break;
    case 7:
      Row["notes"] = "PRIVATE_NOTE";
      break;
    }
    Rows[1] = Row;
    Journal["decisions"] = Rows;
    QVERIFY(!ReviewJournal::valid(Journal));
  }

  void journalDuplicateAndByteBudgets() {
    QTemporaryDir Directory;
    const auto Path = Directory.filePath(QStringLiteral("review.ndreview"));
    const auto Journal = ReviewJournal::create(summary(), decisions());
    auto Bytes = QJsonDocument(Journal).toJson(QJsonDocument::Compact);
    Bytes.replace("\"schema_version\":1",
                  "\"schema_version\":1,\"schema_version\":1");
    QVERIFY(write(Path, Bytes));
    QString Error;
    QVERIFY(!ReviewJournal::load(Path, Error));
    QCOMPARE(Error, QStringLiteral("invalid_review_journal"));
    QVERIFY(write(Path, QByteArray(MaxJournalBytes + 1, 'x')));
    QVERIFY(!ReviewJournal::load(Path, Error));
    QCOMPARE(Error, QStringLiteral("review_journal_byte_budget_exceeded"));
    auto TooMany = Journal;
    QJsonArray Rows;
    for (int I = 0; I < 257; ++I)
      Rows.append(decisions()[0]);
    TooMany["decisions"] = Rows;
    QVERIFY(!ReviewJournal::valid(TooMany));
  }

  void modelKeepsEvidenceSeparateFromAssertions() {
    FindingModel Model;
    QJsonObject Finding{{"finding_id", id('e')},
                        {"kind", "coverage"},
                        {"evidence_status", "not_selected"},
                        {"binding", "none"},
                        {"confidence", "coverage_only"},
                        {"disposition", "accepted_risk"},
                        {"disposition_source", "caller_assertion"}};
    Model.setRows({Finding});
    QCOMPARE(Model.rowCount(), 1);
    QCOMPARE(Model.columnCount(), 7);
    QCOMPARE(Model.data(Model.index(0, 3), Qt::DisplayRole).toString(),
             QStringLiteral("coverage_only"));
    QCOMPARE(Model.data(Model.index(0, 4), Qt::DisplayRole).toString(),
             QStringLiteral("accepted_risk"));
    QVERIFY(!Model.flags(Model.index(0, 4)).testFlag(Qt::ItemIsEditable));
    QVERIFY(Model.finding(-1).isEmpty());
    Model.setRows({});
    QCOMPARE(Model.rowCount(), 0);
  }

  void productionWorkerPagesAndRestartRestore() {
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    QTemporaryDir Directory;
    QVERIFY(write(Directory.filePath(QStringLiteral("a.package.json")),
                  R"({"name":"PRIVATE_NAME","version":"1.0.0"})"));
    for (int I = 0; I < 140; ++I)
      QVERIFY(write(Directory.filePath(QStringLiteral("z.%1.txt").arg(I)),
                    "PRIVATE_BODY"));
    PackageSession Session(QString::fromLocal8Bit(TEST_WEB_WORKER));
    QTRY_VERIFY_WITH_TIMEOUT(Session.ready(), TimeoutMs);
    QVERIFY(Session.canRestore());
    Session.previewCapture(Directory.path());
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    QVERIFY(!Session.preview().isEmpty());
    Session.commitPreview();
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    QCOMPARE(Session.artifacts().size(), 142);
    Session.assess(artifact(Session, 1), QStringLiteral("package-json"));
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    QVERIFY2(!Session.findings().isEmpty(), qPrintable(Session.error()));
    const auto Finding =
        Session.findings()[0].toObject()["finding_id"].toString();
    Session.review(Finding, QStringLiteral("needs_review"));
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    Session.review(Finding, QStringLiteral("false_positive"));
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    const auto Saved = Session.journal();
    QCOMPARE(Saved["decisions"].toArray().size(), 2);
    QVERIFY(!QJsonDocument(Saved).toJson().contains("PRIVATE"));
    Session.cancel();
    PackageSession Fresh(QString::fromLocal8Bit(TEST_WEB_WORKER));
    QTRY_VERIFY_WITH_TIMEOUT(Fresh.ready(), TimeoutMs);
    Fresh.previewCapture(Directory.path());
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh.busy(), TimeoutMs);
    Fresh.commitPreview();
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh.busy(), TimeoutMs);
    Fresh.assess(artifact(Fresh, 1), QStringLiteral("package-json"));
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh.busy(), TimeoutMs);
    QCOMPARE(Fresh.assessment()["package_assessment_id"],
             Saved["package_assessment_id"]);
    const auto Root = Fresh.assessment()["review_head_id"];
    auto Tampered = Saved;
    auto Rows = Tampered["decisions"].toArray();
    auto Last = Rows[1].toObject();
    Last["decision_id"] = id('f');
    Rows[1] = Last;
    Tampered["decisions"] = Rows;
    Tampered["review_head_id"] = id('f');
    QVERIFY(ReviewJournal::valid(Tampered));
    Fresh.restore(Tampered);
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh.busy(), TimeoutMs);
    QCOMPARE(Fresh.error(), QStringLiteral("package_review_chain_mismatch"));
    QCOMPARE(Fresh.assessment()["review_head_id"], Root);
    QCOMPARE(Fresh.assessment()["decision_count"].toInteger(), 0);
    Fresh.restore(Saved);
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh.busy(), TimeoutMs);
    QVERIFY2(Fresh.error().isEmpty(), qPrintable(Fresh.error()));
    QCOMPARE(Fresh.journal(), Saved);
    Fresh.restore(Saved);
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh.busy(), TimeoutMs);
    QCOMPARE(Fresh.journal(), Saved);
  }

  void productionArchiveAndDeclaredRegistryEvidence() {
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    QTemporaryDir Directory;
    const auto Tar = neverd::web::test::finishTar(neverd::web::test::tarMember(
        "package/package.json",
        R"({"name":"PRIVATE_NAME","version":"1.0.0"})"));
    const auto Bytes = QByteArray::fromStdString(Tar);
    QVERIFY(write(Directory.filePath(QStringLiteral("a.package.tar")), Bytes));
    const auto Digest =
        QCryptographicHash::hash(Bytes, QCryptographicHash::Sha512).toBase64();
    QVERIFY(write(Directory.filePath(QStringLiteral("b.registry.json")),
                  "{\"name\":\"PRIVATE_NAME\",\"version\":\"1.0.0\",\"dist\":{"
                  "\"integrity\":\"sha512-" +
                      Digest + "\"}}"));
    QVERIFY(write(
        Directory.filePath(QStringLiteral("c.descriptor.json")),
        R"({"schema_version":1,"source":"PRIVATE_SOURCE","retrieved_at":"2026-10-12T01:00:00Z"})"));
    PackageSession Session(QString::fromLocal8Bit(TEST_WEB_WORKER));
    QTRY_VERIFY_WITH_TIMEOUT(Session.ready(), TimeoutMs);
    Session.previewCapture(Directory.path());
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    Session.commitPreview();
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    Session.extractArchive(artifact(Session, 1), QStringLiteral("tar"));
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    QVERIFY2(!Session.members().isEmpty(), qPrintable(Session.error()));
    Session.assess(
        Session.members()[0].toObject()["member_id"].toString(),
        QStringLiteral("package-json"),
        {artifact(Session, 1), artifact(Session, 2), artifact(Session, 3)});
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    QVERIFY2(!Session.findings().isEmpty(), qPrintable(Session.error()));
    QVERIFY(Session.assessment()["publisher_authenticated"] ==
            QJsonValue(false));
    QVERIFY(!QJsonDocument(Session.findings()).toJson().contains("PRIVATE"));
    bool FoundDigest = false;
    for (const auto &V : Session.findings()) {
      const auto Row = V.toObject();
      if (Row["kind"] == QJsonValue("integrity")) {
        QCOMPARE(Row["evidence_status"].toString(), QStringLiteral("match"));
        QCOMPARE(Row["binding"].toString(),
                 QStringLiteral("original_contains_declared_root_manifest"));
        FoundDigest = true;
      }
    }
    QVERIFY(FoundDigest);
  }

  void changedEvidenceCannotInheritReview() {
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    QTemporaryDir Directory;
    const auto Path = Directory.filePath(QStringLiteral("a.package.json"));
    QVERIFY(write(Path, R"({"name":"PRIVATE_NAME","version":"1.0.0"})"));
    PackageSession Session(QString::fromLocal8Bit(TEST_WEB_WORKER));
    QTRY_VERIFY_WITH_TIMEOUT(Session.ready(), TimeoutMs);
    Session.previewCapture(Directory.path());
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    Session.commitPreview();
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    Session.assess(artifact(Session, 1), QStringLiteral("package-json"));
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    const auto Old = Session.journal();
    QVERIFY(write(Path, R"({"name":"PRIVATE_NAME","version":"2.0.0"})"));
    Session.previewCapture(Directory.path());
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    Session.commitPreview();
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    Session.assess(artifact(Session, 1), QStringLiteral("package-json"));
    QTRY_VERIFY_WITH_TIMEOUT(!Session.busy(), TimeoutMs);
    QVERIFY(Old["package_assessment_id"] !=
            Session.assessment()["package_assessment_id"]);
    Session.restore(Old);
    QCOMPARE(Session.error(), QStringLiteral("review_journal_owner_mismatch"));
    QCOMPARE(Session.assessment()["decision_count"].toInteger(), 0);
  }

  void widgetLayoutAndStopStayAccessible() {
    auto *Dialog =
        new PackageReviewDialog(QString::fromLocal8Bit(TEST_WEB_WORKER));
    Dialog->resize(640, 720);
    Dialog->setLayoutDirection(Qt::RightToLeft);
    auto Font = Dialog->font();
    Font.setPointSize(16);
    Dialog->setFont(Font);
    Dialog->show();
    auto *Table =
        Dialog->findChild<QTableView *>(QStringLiteral("packageFindings"));
    auto *Details = Dialog->findChild<QPlainTextEdit *>(
        QStringLiteral("packageFindingDetails"));
    QVERIFY(Table);
    QVERIFY(Details && Details->isReadOnly());
    QVERIFY(
        Dialog->findChild<QComboBox *>(QStringLiteral("packageDisposition")));
    QTRY_VERIFY_WITH_TIMEOUT(!Dialog->findChild<PackageSession *>()->busy(),
                             TimeoutMs);
    QCOMPARE(Dialog->findChild<PackageSession *>()->ready(), WebAvailable);
    for (auto *Button : Dialog->findChildren<QPushButton *>())
      QVERIFY(Button->focusPolicy() != Qt::NoFocus);
    Dialog->findChild<PackageSession *>()->cancel();
    QVERIFY(!Dialog->findChild<PackageSession *>()->ready());
    QVERIFY(Dialog->close());
  }

  void archiveFieldsRemainUsableInAShortWindow() {
    PackageReviewDialog Dialog(QString::fromLocal8Bit(TEST_WEB_WORKER));
    Dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    Dialog.resize(640, 480);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    auto *Container = Dialog.findChild<QComboBox *>("packageContainer");
    auto *Member = Dialog.findChild<QComboBox *>("packageMember");
    auto *Extract = Dialog.findChild<QPushButton *>("packageExtract");
    auto *Registry = Dialog.findChild<QGroupBox *>("packageRegistry");
    auto *Original = Dialog.findChild<QComboBox *>("packageRegistryOriginal");
    auto *Table = Dialog.findChild<QTableView *>("packageFindings");
    auto *Save = Dialog.findChild<QPushButton *>("packageSave");
    QVERIFY(Container && Member && Extract && Registry && Original && Table &&
            Save);
    for (auto Direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      Dialog.setLayoutDirection(Direction);
      Container->setCurrentIndex(1);
      Registry->setChecked(true);
      QTRY_VERIFY(Original->isVisible());
      QVERIFY(Member->isVisible() && Extract->isVisible());
      // With everything in a single fixed-height column, a combo box
      // could shrink to a hairline or disappear altogether.
      for (auto *Box : {Container, Member, Original})
        QTRY_VERIFY(Box->height() >= Box->sizeHint().height());
      QVERIFY(Table->viewport()->height() >=
              Table->verticalHeader()->defaultSectionSize());
      auto *Scroll = Dialog.findChild<QScrollArea *>();
      QVERIFY(Scroll && Scroll->verticalScrollBar()->maximum() > 0);
      const auto SaveAt = Save->mapTo(&Dialog, QPoint());
      Scroll->verticalScrollBar()->setValue(
          Scroll->verticalScrollBar()->maximum());
      QTRY_VERIFY(!Table->visibleRegion().isEmpty());
      // A wrapped label must not push the last row and the horizontal
      // scroll bar beyond the bottom of the scrollable body.
      QVERIFY(
          Table->mapTo(Scroll->viewport(), QPoint(0, Table->height())).y() <=
          Scroll->viewport()->height());
      QCOMPARE(Save->mapTo(&Dialog, QPoint()), SaveAt);
      QVERIFY(Dialog.rect().contains(QRect(SaveAt, Save->size())));
      Container->setCurrentIndex(0);
      QVERIFY(!Member->isVisible() && !Extract->isVisible());
      Registry->setChecked(false);
      QVERIFY(!Original->isVisible());
    }
    Dialog.resize(1100, 780);
    QTRY_COMPARE(
        Dialog.findChild<QScrollArea *>()->verticalScrollBar()->maximum(), 0);
  }

  void filteringKeepsTheReportInPlace_data() {
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::newRow("ltr") << Qt::LeftToRight;
    QTest::newRow("rtl") << Qt::RightToLeft;
  }

  void filteringKeepsTheReportInPlace() {
    QFETCH(Qt::LayoutDirection, direction);
    PackageReviewDialog Dialog(QString::fromLocal8Bit(TEST_WEB_WORKER));
    Dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    Dialog.setLayoutDirection(direction);
    Dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Dialog));
    auto *Model = Dialog.findChild<FindingModel *>();
    auto *Table = Dialog.findChild<QTableView *>("packageFindings");
    auto *Search = Dialog.findChild<QLineEdit *>("packageFindingFilter");
    auto *Details = Dialog.findChild<QPlainTextEdit *>("packageFindingDetails");
    auto *Disposition = Dialog.findChild<QComboBox *>("packageDisposition");
    auto *Scroll = Dialog.findChild<QScrollArea *>();
    QVERIFY(Model && Table && Search && Details && Disposition && Scroll);
    auto *Empty = Table->viewport()->findChild<QLabel *>();
    QVERIFY(Empty && !Empty->isVisible());
    QVERIFY(!Details->isVisible() && !Disposition->isVisible());
    Search->setText(QStringLiteral("manifest"));
    Model->setRows(
        {QJsonObject{{"kind", "metadata"}}, QJsonObject{{"kind", "manifest"}}});
    QCOMPARE(Table->model()->rowCount(), 1);
    QTRY_COMPARE(Table->currentIndex(), Table->model()->index(0, 0));
    QVERIFY(Table->selectionModel()->isRowSelected(0));
    QTRY_VERIFY(Details->isVisible() && Disposition->isVisible());
    QVERIFY(Details->toPlainText().contains("manifest"));
    QVERIFY(!Table->currentIndex()
                 .data(Qt::DecorationRole)
                 .value<QIcon>()
                 .isNull());
    QTRY_COMPARE(Scroll->verticalScrollBar()->maximum(), 0);
    Disposition->setCurrentIndex(1);
    Search->setText(QStringLiteral("absent"));
    QTRY_VERIFY(Empty->isVisible());
    QCOMPARE(Table->model()->rowCount(), 0);
    QVERIFY(Details->isVisible() && Details->toPlainText().isEmpty());
    QVERIFY(Disposition->isVisible());
    QCOMPARE(Disposition->currentIndex(), 1);
    Search->clear();
    QTRY_VERIFY(!Empty->isVisible());
    QCOMPARE(Table->model()->rowCount(), 2);
  }

  void theWindowKeepsTheWorkbenchsManners() {
    // "Preview file…" was the window's default by Qt's choice of its first
    // push button, so Return in the finding filter opened a file chooser.
    // The window also set a font of at least 12 points where every other
    // takes the desktop's size, and framed registry fields it did not show.
    auto *Dialog =
        new PackageReviewDialog(QString::fromLocal8Bit(TEST_WEB_WORKER));
    Dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(Dialog));
    QTRY_VERIFY_WITH_TIMEOUT(!Dialog->findChild<PackageSession *>()->busy(),
                             TimeoutMs);
    bool Opened = false;
    QTimer Watch;
    connect(&Watch, &QTimer::timeout, Dialog, [&Opened] {
      if (auto *Chooser =
              qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
        Opened = true;
        Chooser->reject();
      }
    });
    Watch.start(10);
    auto *Filter =
        Dialog->findChild<QLineEdit *>(QStringLiteral("packageFindingFilter"));
    QVERIFY(Filter);
    Filter->setFocus();
    QTest::keyClick(Filter, Qt::Key_Return);
    QTest::qWait(100);
    QVERIFY(!Opened);
    QVERIFY(Dialog->isVisible());
    QVERIFY(Filter->isClearButtonEnabled());
    QVERIFY(!Filter->textMargins().isNull());
    Filter->setText(QStringLiteral("example"));
    auto *Clear = Filter->findChild<QToolButton *>();
    QTRY_VERIFY(Clear && Clear->isVisible());
    QTest::mouseClick(Clear, Qt::LeftButton);
    QVERIFY(Filter->text().isEmpty());
    // No button is the default.  The step every review starts with wears
    // the accent all the same: no window is left in one color.
    QStringList Accented;
    for (const auto *Button : Dialog->findChildren<QPushButton *>()) {
      QVERIFY2(!Button->isDefault() && !Button->autoDefault(),
               qPrintable(Button->text()));
      if (Button->property("mainAction").toBool())
        Accented.append(Button->text());
      else
        QVERIFY2(Button->isFlat() && !Button->icon().isNull(),
                 qPrintable(Button->text()));
    }
    QCOMPARE(Accented, QStringList{QStringLiteral("Preview file…")});
    QCOMPARE(QFontInfo(Dialog->font()).pointSizeF(),
             QFontInfo(QApplication::font()).pointSizeF());
    QVERIFY(Dialog->findChild<QGroupBox *>(QStringLiteral("packageRegistry"))
                ->isFlat());
    Dialog->findChild<PackageSession *>()->cancel();
    QVERIFY(Dialog->close());
  }

  void capturedClaudePackageWhenSupplied() {
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    const auto Base =
        qEnvironmentVariable("NEVERD_CLAUDE_CODE_21296_CROSS_DIR");
    if (Base.isEmpty())
      QSKIP("Captured Claude platform packages not supplied");
    auto *Dialog =
        new PackageReviewDialog(QString::fromLocal8Bit(TEST_WEB_WORKER));
    auto *Session = Dialog->findChild<PackageSession *>();
    QTRY_VERIFY_WITH_TIMEOUT(Session->ready(), TimeoutMs);
    Session->previewCapture(Base + QStringLiteral("/darwin-arm64/input"));
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    Session->commitPreview();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QCOMPARE(Session->artifacts().size(), 4);
    QCOMPARE(Session->artifacts()[1].toObject()["blob_sha256"].toString(),
             QStringLiteral("50fbf594d6526c9aae7d66b8b45a08d89ae6b863e2bc9777bf"
                            "b277d6521a7458"));
    auto *Artifact =
        Dialog->findChild<QComboBox *>(QStringLiteral("packageArtifact"));
    Artifact->setCurrentIndex(Artifact->findData(artifact(*Session, 1)));
    auto *Container =
        Dialog->findChild<QComboBox *>(QStringLiteral("packageContainer"));
    Container->setCurrentIndex(Container->findData(QStringLiteral("tgz")));
    auto *Extract =
        Dialog->findChild<QPushButton *>(QStringLiteral("packageExtract"));
    QVERIFY(Extract->isEnabled());
    Extract->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QCOMPARE(Session->members().size(), 4);
    auto *Member =
        Dialog->findChild<QComboBox *>(QStringLiteral("packageMember"));
    Member->setCurrentIndex(Member->findData(
        Session->members()[1].toObject()["member_id"].toString()));
    Dialog->findChild<QGroupBox *>(QStringLiteral("packageRegistry"))
        ->setChecked(true);
    for (const auto &[Name, Index] :
         {std::pair{"packageRegistryOriginal", 1},
          std::pair{"packageRegistryMetadata", 2},
          std::pair{"packageRegistryDescriptor", 3}}) {
      auto *Combo = Dialog->findChild<QComboBox *>(QString::fromLatin1(Name));
      Combo->setCurrentIndex(Combo->findData(artifact(*Session, Index)));
    }
    auto *Assess =
        Dialog->findChild<QPushButton *>(QStringLiteral("packageAssess"));
    QVERIFY(Assess->isEnabled());
    Assess->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY2(!Session->findings().isEmpty(), qPrintable(Session->error()));
    QVERIFY(!Session->assessment()["publisher_authenticated"].toBool());
    QCOMPARE(Session->assessment()["decision_count"].toInteger(), 0);
    QJsonArray Integrity;
    for (const auto &V : Session->findings())
      if (V.toObject()["kind"] == QJsonValue("integrity"))
        Integrity.append(V);
    QCOMPARE(Integrity.size(), 1);
    QCOMPARE(Integrity[0].toObject()["evidence_status"].toString(),
             QStringLiteral("match"));
    QCOMPARE(Integrity[0].toObject()["digest_algorithm"].toString(),
             QStringLiteral("sha512"));
    QCOMPARE(Integrity[0].toObject()["binding"].toString(),
             QStringLiteral("original_contains_declared_root_manifest"));
    Dialog->show();
    QCoreApplication::processEvents();
    const auto ReceiptPath = qEnvironmentVariable("NEVERD_GUI_WEB_RECEIPT");
    if (!ReceiptPath.isEmpty()) {
      QVERIFY(write(ReceiptPath, QJsonDocument(Session->assessment())
                                     .toJson(QJsonDocument::Indented)));
      QVERIFY(Dialog->grab().save(ReceiptPath + QStringLiteral(".png")));
    }
    QVERIFY(Dialog->close());
  }
  void droppedEvidenceAndJournalsOnlyPreview() {
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    QTemporaryDir Directory;
    const auto Path = Directory.filePath("package.json");
    const auto Saved = Directory.filePath("example.ndreview");
    QVERIFY(write(Path, R"({"name":"example","version":"1.0.0"})"));
    QString Error;
    QVERIFY(ReviewJournal::save(
        Saved, ReviewJournal::create(summary(), decisions()), Error));
    QWidget Owner;
    QVBoxLayout Contents(&Owner);
    PackageReviewDialog Page(QString::fromLocal8Bit(TEST_WEB_WORKER), &Owner,
                             neverd::gui::ToolPlacement::Dock);
    Contents.addWidget(&Page);
    auto *Session = Page.findChild<PackageSession *>();
    auto *Commit = Page.findChild<QPushButton *>("packageCommit");
    auto *Assess = Page.findChild<QPushButton *>("packageAssess");
    auto *Restore = Page.findChild<QPushButton *>("packageRestore");
    auto *Status = Page.findChild<QLabel *>("packageJournalStatus");
    QVERIFY(Session && Commit && Assess && Restore && Status);
    // The first drop creates the page before its private worker is ready.
    // A newer drop wins. Neither one may implicitly capture any bytes.
    QSignalSpy Preview(Session, &PackageSession::previewReady);
    Page.capturePath(Directory.filePath("superseded.json"));
    Page.capturePath(Path);
    Owner.show();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QCOMPARE(Preview.size(), 1);
    QVERIFY(!Session->preview().isEmpty() && Session->artifacts().isEmpty());
    QVERIFY(Commit->isEnabled() && !Assess->isEnabled());
    Commit->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY(Assess->isEnabled() && Session->assessment().isEmpty());
    Assess->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY2(!Session->findings().isEmpty(), qPrintable(Session->error()));
    const auto Before = Session->journal();
    QVERIFY(!Restore->isEnabled());
    QSignalSpy Changes(Session, &PackageSession::changed);
    Page.openJournal(Saved);
    QVERIFY(Status->text().contains("2 assertions") && Restore->isEnabled());
    QCOMPARE(Changes.count(), 0);
    QCOMPARE(Session->journal(), Before);
    // A refused replacement must not leave the previous journal armed.
    QVERIFY(write(Saved, "{}"));
    Page.openJournal(Saved);
    QVERIFY(Status->text().contains("invalid_review_journal"));
    QVERIFY(!Restore->isEnabled());
    QCOMPARE(Changes.count(), 0);
    QCOMPARE(Session->journal(), Before);
    if (QGuiApplication::platformName() == "offscreen") {
      bool Offered = false;
      QTimer Watch;
      connect(&Watch, &QTimer::timeout, &Page, [&] {
        if (auto *Chooser = qobject_cast<QFileDialog *>(
                QApplication::activeModalWidget())) {
          Offered = Chooser->acceptMode() == QFileDialog::AcceptSave;
          Chooser->reject();
        }
      });
      Watch.start(10);
      auto *Filter = Page.findChild<QLineEdit *>("packageFindingFilter");
      QVERIFY(Filter);
      Filter->setFocus();
      QTRY_VERIFY(Filter->hasFocus());
      QTest::keySequence(Filter, QKeySequence::Save);
      QVERIFY(Offered);
      QCOMPARE(Session->journal(), Before);
    }
    QVERIFY(Page.requestWorkbenchClose(&Owner));
    QVERIFY(Session->ready());
  }

  void reviewUsesTheDocumentWidth() {
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    QTemporaryDir Directory;
    const auto Manifest = Directory.filePath("package.json");
    QVERIFY(write(Manifest, R"({"name":"paper","version":"1.0.0"})"));
    QWidget Window;
    QVBoxLayout Layout(&Window);
    Layout.setContentsMargins(0, 0, 0, 0);
    PackageReviewDialog Page(QString::fromLocal8Bit(TEST_WEB_WORKER), &Window,
                             neverd::gui::ToolPlacement::Dock);
    Layout.addWidget(&Page);
    Window.resize(1270, 610);
    Window.show();
    auto *Session = Page.findChild<PackageSession *>();
    auto *Capture = Page.findChild<QPushButton *>("packageCommit");
    auto *Assess = Page.findChild<QPushButton *>("packageAssess");
    auto *Container = Page.findChild<QComboBox *>("packageContainer");
    auto *Table = Page.findChild<QTableView *>("packageFindings");
    auto *Search = Page.findChild<QLineEdit *>("packageFindingFilter");
    auto *Raw = Page.findChild<QPlainTextEdit *>("packageFindingDetails");
    auto *Body = Page.findChild<QScrollArea *>();
    QVERIFY(Session && Capture && Assess && Container && Table && Search &&
            Raw && Body);
    Page.capturePath(Manifest);
    QTRY_VERIFY_WITH_TIMEOUT(Capture->isEnabled(), TimeoutMs);
    Capture->click();
    QTRY_VERIFY_WITH_TIMEOUT(Assess->isEnabled(), TimeoutMs);
    QVERIFY(Container->isVisible());
    QVERIFY(Assess->property("mainAction").toBool());
    auto *Hint = Page.findChild<QLabel *>("packageEmptyFindings");
    QVERIFY(Hint && Hint->isVisible() && !Hint->text().isEmpty());
    Assess->click();
    QTRY_VERIFY_WITH_TIMEOUT(Table->model()->rowCount() > 1, TimeoutMs);
    QTRY_VERIFY(!Container->isVisible());
    QVERIFY(!Hint->isVisible());
    auto *Choose = Page.findChild<QPushButton *>("packagePreview");
    QVERIFY(Choose && Choose->isFlat() && !Choose->icon().isNull());
    // The area, not just "Coverage / Not selected", distinguishes these
    // rows. Find them by the displayed name and by the original token.
    QVERIFY(!Table->isColumnHidden(2));
    Search->setText("original_integrity");
    QTRY_COMPARE(Table->model()->rowCount(), 1);
    const auto Binding = Table->model()->index(0, 2);
    QCOMPARE(Binding.data(Qt::ToolTipRole).toString(), "original_integrity");
    const auto Label = Binding.data().toString();
    QVERIFY(!Label.isEmpty() && !Label.contains('_'));
    Search->setText(Label);
    QCOMPARE(Table->model()->rowCount(), 1);
    Search->clear();
    QTRY_VERIFY(Table->model()->rowCount() > 1);
    Table->setCurrentIndex(Table->model()->index(0, 0));
    auto *Options = Page.findChild<QToolButton *>("packageInputs");
    auto *Reading = Page.findChild<QTabWidget *>("packageReading");
    auto *Summary = Page.findChild<QTableView *>("packageFindingSummary");
    QVERIFY(Options && Reading && Summary);
    QVERIFY(Options->isVisible() && Summary->isVisible());
    QTRY_COMPARE(Body->verticalScrollBar()->maximum(), 0);
    const auto Left = [Table, Reading, &Page] {
      return Table->mapTo(&Page, QPoint()).x() + Table->width() <=
             Reading->mapTo(&Page, QPoint()).x();
    };
    QTRY_VERIFY(Left());
    // Both the selected finding and the disposition should fit in the
    // default left pane, including after the vertical scrollbar appears.
    Window.resize(940, 610);
    QTRY_VERIFY(Left());
    QTRY_COMPARE(Table->horizontalScrollBar()->maximum(), 0);
    QCOMPARE(Table->model()
                 ->headerData(4, Qt::Horizontal, Qt::DisplayRole)
                 .toString(),
             QStringLiteral("Disposition"));
    for (auto Role : {Qt::ToolTipRole, Qt::AccessibleTextRole})
      QCOMPARE(Table->model()->headerData(4, Qt::Horizontal, Role).toString(),
               QStringLiteral("Analyst disposition"));
    const int ManualWidth = Table->columnWidth(2) + 16;
    Table->setColumnWidth(2, ManualWidth);
    Window.resize(1270, 610);
    QTRY_COMPARE(Table->horizontalScrollBar()->maximum(), 0);
    QCOMPARE(Table->columnWidth(2), ManualWidth);
    auto *Choice = Page.findChild<QComboBox *>("packageArtifact");
    auto *Format = Page.findChild<QComboBox *>("packageManifestFormat");
    QVERIFY(Choice && Format);
    QVERIFY(!Choice->currentText().contains("opaque"));
    QCOMPARE(Choice->currentData().toString(), artifact(*Session, 0));
    QCOMPARE(Format->currentText(), QStringLiteral("package.json"));
    QCOMPARE(Format->currentData().toString(), QStringLiteral("package-json"));
    const auto Journal = Session->journal();
    const auto Index = Table->model()->index(1, 0);
    Table->setCurrentIndex(Index);
    const auto Id = Index.siblingAtColumn(6).data();
    QVERIFY(!Id.toString().isEmpty());
    QCOMPARE(Summary->model()->index(6, 1).data(), Id);
    Reading->setCurrentWidget(Raw);
    QVERIFY(Raw->isVisible() && Raw->toPlainText().contains(Id.toString()));
    Options->click();
    QTRY_VERIFY(Container->isVisible());
    Options->click();
    QTRY_VERIFY(!Container->isVisible());
    QCOMPARE(Table->currentIndex(), Index);
    QCOMPARE(Reading->currentWidget(), Raw);
    Window.setLayoutDirection(Qt::RightToLeft);
    QTRY_VERIFY(Reading->mapTo(&Page, QPoint()).x() + Reading->width() <=
                Table->mapTo(&Page, QPoint()).x());
    Window.resize(400, 530);
    QTRY_VERIFY(Table->mapTo(&Page, QPoint()).y() + Table->height() <=
                Reading->mapTo(&Page, QPoint()).y());
    QTRY_COMPARE(Body->horizontalScrollBar()->maximum(), 0);
    Search->setText("no finding has this id");
    QTRY_COMPARE(Table->model()->rowCount(), 0);
    QVERIFY(Hint->isVisible());
    QVERIFY(Raw->toPlainText().isEmpty());
    QCOMPARE(Summary->model()->rowCount(), 0);
    QCOMPARE(Session->journal(), Journal);
  }

  void recordKeepsTheSelectedFindingAfterSorting() {
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    QTemporaryDir Directory;
    QVERIFY(write(Directory.filePath("a.package.json"),
                  R"({"name":"example","version":"1.0.0"})"));
    QVERIFY(write(Directory.filePath("b.package.json"),
                  R"({"name":"example","version":"2.0.0"})"));
    QWidget Owner;
    PackageReviewDialog Page(QString::fromLocal8Bit(TEST_WEB_WORKER), &Owner,
                             neverd::gui::ToolPlacement::Dock);
    auto *Session = Page.findChild<PackageSession *>();
    auto *Table = Page.findChild<QTableView *>("packageFindings");
    auto *Details = Page.findChild<QPlainTextEdit *>("packageFindingDetails");
    auto *Filter = Page.findChild<QLineEdit *>("packageFindingFilter");
    auto *Choice = Page.findChild<QComboBox *>("packageDisposition");
    auto *Record = Page.findChild<QPushButton *>("packageRecord");
    QVERIFY(Session && Table && Details && Filter && Choice && Record);
    Page.capturePath(Directory.path());
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    Session->commitPreview();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QCOMPARE(Session->artifacts().size(), 3);
    Session->assess(artifact(*Session, 1), "package-json");
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    const auto First = Session->assessment().value("package_assessment_id");
    // The only "needs_review" row will sort below every "unreviewed" row.
    QVERIFY(Table->model()->rowCount() > 2);
    Table->sortByColumn(4, Qt::DescendingOrder);
    Table->setCurrentIndex(Table->model()->index(1, 0));
    const auto ID = Table->currentIndex().siblingAtColumn(6).data().toString();
    QVERIFY(!ID.isEmpty() && Record->isEnabled());
    Choice->setCurrentIndex(Choice->findData(QStringLiteral("needs_review")));
    Record->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QCOMPARE(Table->currentIndex().row(), Table->model()->rowCount() - 1);
    QCOMPARE(Table->currentIndex().siblingAtColumn(6).data().toString(), ID);
    QVERIFY(Details->toPlainText().contains(ID));
    Session->assess(artifact(*Session, 2), "package-json");
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY(!Session->assessment().isEmpty() &&
            Session->assessment().value("package_assessment_id") != First);
    QCOMPARE(Table->currentIndex().row(), 0);

    // If the updated row no longer matches, don't select another finding.
    Filter->setText("unreviewed");
    QVERIFY(Record->isEnabled());
    Record->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY(Table->model()->rowCount() && !Table->currentIndex().isValid());
    QVERIFY(Details->toPlainText().isEmpty() && !Record->isEnabled());
  }

  void failedWorkerStartWaitsForAnotherExplicitPreview() {
    QTemporaryDir Directory;
    QVERIFY(Directory.isValid());
    QWidget Owner;
    PackageReviewDialog Page(Directory.filePath("missing-worker"), &Owner,
                             neverd::gui::ToolPlacement::Dock);
    auto *Preview = Page.findChild<QPushButton *>("packagePreview");
    QPointer<PackageSession> Old = Page.findChild<PackageSession *>();
    QVERIFY(Old && Preview);
    const auto Path = Directory.filePath("package.json");
    QVERIFY(write(Path, "{}"));
    Page.capturePath(Path);
    QTRY_VERIFY_WITH_TIMEOUT(!Old || !Old->busy(), TimeoutMs);
    QVERIFY(Old && !Old->ready() && Preview->isEnabled());
    Page.hide();
    Page.show();
    Page.capturePath({});
    QVERIFY(Old);
    Page.capturePath(Path);
    QVERIFY(Old.isNull());
    QPointer<PackageSession> Retry = Page.findChild<PackageSession *>();
    QVERIFY(Retry);
    QTRY_VERIFY_WITH_TIMEOUT(!Retry || !Retry->busy(), TimeoutMs);
    QVERIFY(Retry && !Retry->ready() && Preview->isEnabled());
  }

  void stoppedTabKeepsItsJournalUntilANewCapture() {
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    QTemporaryDir Directory;
    const auto Path = Directory.filePath("package.json");
    const auto Saved = Directory.filePath("retained.ndreview");
    QVERIFY(write(Path, R"({"name":"example","version":"1.0.0"})"));
    QWidget Owner;
    QVBoxLayout Contents(&Owner);
    PackageReviewDialog Page(QString::fromLocal8Bit(TEST_WEB_WORKER), &Owner,
                             neverd::gui::ToolPlacement::Dock);
    Contents.addWidget(&Page);
    Owner.show();
    QPointer<PackageSession> Old = Page.findChild<PackageSession *>();
    auto *Preview = Page.findChild<QPushButton *>("packagePreview");
    auto *Commit = Page.findChild<QPushButton *>("packageCommit");
    auto *Assess = Page.findChild<QPushButton *>("packageAssess");
    auto *Stop = Page.findChild<QPushButton *>("packageStop");
    auto *Save = Page.findChild<QPushButton *>("packageSave");
    auto *Filter = Page.findChild<QLineEdit *>("packageFindingFilter");
    auto *Model = Page.findChild<FindingModel *>();
    QVERIFY(Old && Preview && Commit && Assess && Stop && Save && Filter &&
            Model);
    Page.capturePath(Path);
    QTRY_VERIFY_WITH_TIMEOUT(!Old->busy(), TimeoutMs);
    Commit->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Old->busy(), TimeoutMs);
    Assess->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Old->busy(), TimeoutMs);
    QVERIFY(!Old->findings().isEmpty());
    Old->review(Old->findings()[0].toObject()["finding_id"].toString(),
                QStringLiteral("needs_review"));
    QTRY_VERIFY_WITH_TIMEOUT(!Old->busy(), TimeoutMs);
    const auto Before = Old->journal();
    QCOMPARE(Before["decisions"].toArray().size(), 1);
    Filter->setText("manifest");
    Stop->click();
    Page.hide();
    Page.show();
    Page.capturePath({});
    Page.openJournal(Directory.filePath("missing.ndreview"));
    QVERIFY(Old && !Old->ready() && Preview->isEnabled() && Save->isEnabled());
    QCOMPARE(Old->journal(), Before);

    // A fresh worker owns no previous evidence. Even a failed preview
    // must leave the displayed report and its save/close guard intact.
    Page.capturePath(Directory.filePath("missing.json"));
    auto *Fresh = Page.findChild<PackageSession *>();
    QVERIFY(Old.isNull() && Fresh);
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh->busy(), TimeoutMs);
    QVERIFY(Fresh->ready() && !Fresh->error().isEmpty());
    QVERIFY(!Commit->isEnabled() && !Assess->isEnabled());
    QVERIFY(Save->isEnabled() && Model->rowCount() > 0);
    QCOMPARE(Filter->text(), "manifest");
    Page.capturePath(Path);
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh->busy(), TimeoutMs);
    QVERIFY(Commit->isEnabled() && !Assess->isEnabled());
    QVERIFY(Fresh->artifacts().isEmpty() && Fresh->assessment().isEmpty());
    bool Asked = false;
    QTimer::singleShot(0, &Page, [&] {
      if (auto *Box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
        Asked = true;
        Box->button(QMessageBox::Cancel)->click();
      }
    });
    Commit->click();
    QVERIFY(Asked && !Fresh->busy() && Fresh->artifacts().isEmpty());
    QVERIFY(Save->isEnabled() && Model->rowCount() > 0);
    if (QGuiApplication::platformName() != "offscreen")
      return;
    QTimer Select;
    connect(&Select, &QTimer::timeout, &Page, [&] {
      if (auto *File =
              qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
        File->selectFile(Saved);
        if (auto *Name = File->findChild<QLineEdit *>("fileNameEdit"))
          Name->setText(Saved);
        static_cast<QDialog *>(File)->accept();
      }
    });
    Select.start(10);
    Save->click();
    Select.stop();
    QString Error;
    const auto SavedJournal = ReviewJournal::load(Saved, Error);
    QVERIFY2(SavedJournal.has_value(), qPrintable(Error));
    QCOMPARE(*SavedJournal, Before);
    QVERIFY(Page.requestWorkbenchClose(&Owner));
    Commit->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Fresh->busy(), TimeoutMs);
    QVERIFY(!Fresh->artifacts().isEmpty() && Fresh->assessment().isEmpty());
    QVERIFY(Assess->isEnabled() && !Save->isEnabled());
    QCOMPARE(Model->rowCount(), 0);
  }

  void embeddedReviewKeepsItsOwnKeysAndOneScrollArea() {
    using Theme = neverd::gui::Theme;
    auto &Palette = Theme::instance();
    const auto Prior = Palette.choice();
    const auto Reset = qScopeGuard([&] {
      Palette.setChoice(Prior);
      Palette.apply();
    });
    QWidget Window;
    auto *Layout = new QVBoxLayout(&Window);
    Layout->setContentsMargins(0, 0, 0, 0);
    auto *Outside = new QLineEdit(&Window);
    Layout->addWidget(Outside);
    auto *Host = new QScrollArea(&Window);
    Host->setWidgetResizable(true);
    Layout->addWidget(Host, 1);
    auto *Page =
        new PackageReviewDialog(QString::fromLocal8Bit(TEST_WEB_WORKER), Host,
                                neverd::gui::ToolPlacement::Dock);
    Host->setWidget(Page);
    QVERIFY(!Page->isWindow() && !Page->testAttribute(Qt::WA_DeleteOnClose));
    auto *Body = Page->findChild<QScrollArea *>();
    auto *Container = Page->findChild<QComboBox *>("packageContainer");
    auto *Registry = Page->findChild<QGroupBox *>("packageRegistry");
    auto *Filter = Page->findChild<QLineEdit *>("packageFindingFilter");
    auto *Table = Page->findChild<QTableView *>("packageFindings");
    auto *Save = Page->findChild<QPushButton *>("packageSave");
    auto *Stop = Page->findChild<QPushButton *>("packageStop");
    QVERIFY(Body && Container && Registry && Filter && Table && Save && Stop);
    QAction GlobalFind(&Window), GlobalSave(&Window);
    GlobalFind.setShortcut(QKeySequence::Find);
    GlobalSave.setShortcut(QKeySequence::Save);
    Window.addAction(&GlobalFind);
    Window.addAction(&GlobalSave);
    QSignalSpy Finds(&GlobalFind, &QAction::triggered);
    QSignalSpy Saves(&GlobalSave, &QAction::triggered);
    Window.resize(360, 540);
    Window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&Window));
    auto *Session = Page->findChild<PackageSession *>();
    auto *Intro = Page->findChild<QLabel *>("packageIntro");
    auto *Choose = Page->findChild<QPushButton *>("packagePreview");
    auto *Commit = Page->findChild<QPushButton *>("packageCommit");
    auto *Manifest = Page->findChild<QComboBox *>("packageManifestFormat");
    QVERIFY(Session && Intro && Choose && Commit && Manifest);
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY(Intro->isVisible() && !Container->isVisible());
    QVERIFY(!Commit->isVisible() && !Filter->isVisible());
    if (!WebAvailable) {
      QVERIFY(!Session->ready());
      return;
    }
    QTemporaryDir Directory;
    const auto Archive = Directory.filePath("local.TAR");
    const auto Tar = neverd::web::test::finishTar(neverd::web::test::tarMember(
        "package/package.json", R"({"name":"local","version":"1.0.0"})"));
    QVERIFY(write(Archive, QByteArray::fromStdString(Tar)));
    Page->capturePath(Archive);
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY(Intro->isVisible() && Intro->text().contains("local.TAR"));
    QVERIFY(Commit->isVisible() && Commit->property("mainAction").toBool());
    auto *Note = Page->findChild<QLabel *>("packagePreviewNote");
    QVERIFY(Note && Note->isVisible() && Note->text().contains("bytes"));
    // Keep the confirm button under the preview, not at the opposite
    // end of a tall page. Reuse it for subsequent captures.
    QTRY_VERIFY(Commit->mapTo(Page, QPoint()).y() >
                Note->mapTo(Page, Note->rect().bottomLeft()).y());
    QCOMPARE(Commit->parentWidget(), Intro->parentWidget());
    // Constraining the region alone is insufficient: a vertically
    // stretching label can leave a screenful of space on either side
    // of the single line that is actually painted.
    Window.resize(1280, 900);
    QTRY_COMPARE(Body->verticalScrollBar()->maximum(), 0);
    QTRY_VERIFY(Note->height() <= Note->fontMetrics().lineSpacing() * 2);
    const int BandHeight = Commit->geometry().bottom() - Intro->y() + 1;
    QVERIFY(BandHeight < Intro->fontMetrics().lineSpacing() * 7);
    QVERIFY(Intro->y() > Intro->parentWidget()->height() / 4);
    QVERIFY(Commit->geometry().bottom() <
            Intro->parentWidget()->height() * 3 / 4);
    Window.resize(360, 540);
    QTRY_VERIFY(Note->height() >= Note->heightForWidth(Note->width()));
    QVERIFY(Choose->isFlat() && !Choose->icon().isNull());
    QVERIFY(!Container->isVisible() && Session->artifacts().isEmpty());
    Commit->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY(Container->isVisible() && Filter->isVisible());
    QCOMPARE(Container->currentData().toString(), QStringLiteral("tar"));
    QVERIFY(!Intro->isVisible() && !Commit->isVisible());
    QVERIFY(Choose->isFlat() && !Choose->icon().isNull());
    auto *Inspect = Page->findChild<QPushButton *>("packageExtract");
    QVERIFY(Inspect && Inspect->property("mainAction").toBool());
    QVERIFY(Session->members().isEmpty() && Session->assessment().isEmpty());
    Registry->setChecked(true);
    const auto Captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!Captures.isEmpty())
      QVERIFY(QDir().mkpath(Captures));
    for (const auto Choice :
         {Theme::Choice::Dark, Theme::Choice::Light,
          Theme::Choice::HighContrastDark, Theme::Choice::HighContrastLight,
          Theme::Choice::System}) {
      Palette.setChoice(Choice);
      Palette.apply();
      for (auto Direction : {Qt::LeftToRight, Qt::RightToLeft}) {
        Window.setLayoutDirection(Direction);
        QCoreApplication::processEvents();
        QCOMPARE(Window.size(), QSize(360, 540));
        QCOMPARE(Host->horizontalScrollBar()->maximum(), 0);
        QCOMPARE(Host->verticalScrollBar()->maximum(), 0);
        QCOMPARE(Body->horizontalScrollBar()->maximum(), 0);
        QVERIFY(Body->verticalScrollBar()->maximum() > 0);
        QVERIFY(Container->height() >= Container->sizeHint().height());
        for (auto *Button : {Save, Stop})
          QVERIFY(Page->rect().contains(
              QRect(Button->mapTo(Page, QPoint()), Button->size())));
        if (!Captures.isEmpty()) {
          const QString Tag = Direction == Qt::RightToLeft ? "-rtl" : "";
          QVERIFY(Page->grab().save(QDir(Captures).filePath(
              "package-tab-" + Theme::choiceName(Choice) + Tag + ".png")));
        }
      }
    }
    Table->setFocus();
    QTRY_VERIFY(Table->hasFocus());
    Filter->setText("manifest");
    Body->verticalScrollBar()->setValue(0);
    QTest::keySequence(Table, QKeySequence::Find);
    QTRY_VERIFY(Filter->hasFocus() && !Filter->visibleRegion().isEmpty());
    QCOMPARE(Filter->selectedText(), "manifest");
    QVERIFY(!Save->isEnabled());
    QTest::keySequence(Filter, QKeySequence::Save);
    QCOMPARE(Finds.count(), 0);
    QCOMPARE(Saves.count(), 0);
    Outside->setFocus();
    QTRY_VERIFY(Outside->hasFocus());
    QTest::keySequence(Outside, QKeySequence::Find);
    QTest::keySequence(Outside, QKeySequence::Save);
    QCOMPARE(Finds.count(), 1);
    QCOMPARE(Saves.count(), 1);
    const auto Lock = Directory.filePath("package-lock.json");
    QVERIFY(write(Lock, R"({"lockfileVersion":3,"packages":{}})"));
    Body->verticalScrollBar()->setValue(Body->verticalScrollBar()->maximum());
    Page->capturePath(Lock);
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QTRY_VERIFY(Note && !Note->visibleRegion().isEmpty());
    QVERIFY(Note->text().contains("package-lock.json"));
    QVERIFY(!Commit->visibleRegion().isEmpty());
    // The new defaults apply to the new evidence only.
    QCOMPARE(Container->currentData().toString(), QStringLiteral("tar"));
    QCOMPARE(Manifest->currentData().toString(),
             QStringLiteral("package-json"));
    Commit->click();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QCOMPARE(Container->currentData().toString(), QStringLiteral("root"));
    QCOMPARE(Manifest->currentData().toString(), QStringLiteral("npm-lock"));
    QVERIFY(Note->isHidden());
    QVERIFY(Session->assessment().isEmpty());
  }

  void unsavedAssertionsSurviveEscapeAndWorkerStop_data() {
    QTest::addColumn<bool>("Docked");
    QTest::newRow("standalone") << false;
    QTest::newRow("workbench") << true;
  }

  void unsavedAssertionsSurviveEscapeAndWorkerStop() {
    QFETCH(bool, Docked);
    if (!WebAvailable)
      QSKIP("Offline backend omitted");
    QTemporaryDir Directory;
    QVERIFY(write(Directory.filePath(QStringLiteral("a.package.json")),
                  R"({"name":"PRIVATE_NAME","version":"1.0.0"})"));
    neverd::gui::Session Native(QString::fromLocal8Bit(TEST_WEB_WORKER));
    McpConnectionManager MCP;
    GuiSessionBroker Broker;
    neverd::gui::MainWindow Parent(Native, MCP, Broker);
    Parent.setLayoutPath(Directory.filePath(QStringLiteral("layout.json")));
    Parent.resize(1280, 840);
    Parent.initializeLayout();
    Parent.show();
    auto *Open =
        Parent.actions().action(neverd::gui::ActionId::FilePackageReview);
    if (Docked)
      Open->trigger();
    QPointer<PackageReviewDialog> Dialog =
        Docked ? Parent.findChild<PackageReviewDialog *>()
               : new PackageReviewDialog(Native.workerPath(), &Parent);
    QVERIFY(Dialog);
    QCOMPARE(Dialog->isWindow(), !Docked);
    if (!Docked)
      Dialog->show();
    QTRY_VERIFY(Dialog->isVisible());
    auto *Session = Dialog->findChild<PackageSession *>();
    QTRY_VERIFY_WITH_TIMEOUT(Session->ready(), TimeoutMs);
    Session->previewCapture(Directory.path());
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    Session->commitPreview();
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    Session->assess(artifact(*Session, 1), QStringLiteral("package-json"));
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY(!Session->findings().isEmpty());
    QSignalSpy Finished(Dialog, &QDialog::finished);
    QWidget *QuestionOwner = nullptr;
    const auto Answer = [&](QMessageBox::StandardButton Choice) {
      QuestionOwner = nullptr;
      QTimer::singleShot(0, &Parent, [Choice, &QuestionOwner] {
        auto *Box =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (Box) {
          QuestionOwner = Box->parentWidget();
          Box->button(Choice)->click();
        }
      });
    };
    auto *Record = Dialog->findChild<QPushButton *>("packageRecord");
    auto *Disposition = Dialog->findChild<QComboBox *>("packageDisposition");
    QVERIFY(Record && Record->isEnabled() && Disposition);
    Disposition->setCurrentIndex(1);
    Record->click();
    if (Docked) {
      // The first user assertion is still in flight. Its old head has a
      // decision count of zero, but quitting already needs confirmation.
      QVERIFY(Session->busy());
      Answer(QMessageBox::Cancel);
      QVERIFY(!Dialog->requestWorkbenchClose(&Parent));
      QCOMPARE(QuestionOwner, &Parent);
    }
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    const auto Before = Session->journal();
    QCOMPARE(Before["decisions"].toArray().size(), 1);
    if (Docked) {
      // Another tab can still veto the workbench close after our consent.
      Answer(QMessageBox::Discard);
      QVERIFY(Dialog->requestWorkbenchClose(&Parent));
      QCOMPARE(QuestionOwner, &Parent);
      QVERIFY(Session->ready() && Dialog->isVisible());
      QCOMPARE(Session->journal(), Before);
      // A background tab and a closed tab still own the same unsaved
      // assertions. Neither confirming nor cancelling quit finishes it.
      using Dock = KDDockWidgets::QtWidgets::DockWidget;
      Dock *Review = nullptr, *Listing = nullptr;
      for (auto *Pane : Parent.findChildren<Dock *>()) {
        if (Pane->isAncestorOf(Dialog))
          Review = Pane;
        if (Pane->uniqueName() == "disassembly-a")
          Listing = Pane;
      }
      QVERIFY(Review && Listing);
      auto *Filter = Dialog->findChild<QLineEdit *>("packageFindingFilter");
      auto *Table = Dialog->findChild<QTableView *>("packageFindings");
      QVERIFY(Filter && Table);
      // Offscreen platforms need the host explicitly reactivated after
      // closing the two modal questions above.
      Parent.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&Parent));
      Table->setFocus();
      QTRY_VERIFY(Table->hasFocus());
      QTest::keySequence(Table, QKeySequence::Find);
      QTRY_VERIFY(Filter->hasFocus());
      Filter->setText("manifest");
      Listing->setAsCurrentTab();
      QTRY_VERIFY(Listing->widget()->isVisible() && !Dialog->isVisible());
      for (bool Hidden : {false, true}) {
        if (Hidden)
          Review->toggleAction()->trigger();
        QTRY_COMPARE(Review->isOpen(), !Hidden);
        Answer(QMessageBox::Cancel);
        QVERIFY(!Parent.close());
        QCOMPARE(QuestionOwner, &Parent);
        QVERIFY(Parent.isVisible() && Listing->widget()->isVisible());
        QVERIFY(Dialog && !Dialog->isVisible() && Session->ready());
        QCOMPARE(Review->isOpen(), !Hidden);
        QCOMPARE(Session->journal(), Before);
      }
      Open->trigger();
      QTRY_VERIFY(Dialog && Dialog->isVisible());
      QCOMPARE(Filter->text(), "manifest");
      QCOMPARE(Finished.count(), 0);
      QCOMPARE(Session->journal(), Before);
      // Leave the tab open on the final quit. KDDockWidgets forwards
      // close to the guest too; the dialog must not veto the host.
      QVERIFY(Review->isOpen());
    } else {
      Answer(QMessageBox::Cancel);
      QTest::keyClick(Dialog, Qt::Key_Escape);
      QVERIFY(Dialog && Dialog->isVisible());
      QCOMPARE(Finished.count(), 0);
      QCOMPARE(Session->journal(), Before);
      Answer(QMessageBox::Cancel);
      QVERIFY(!Dialog->close());
      QCOMPARE(Session->journal(), Before);
    }
    Session->cancel();
    QVERIFY(!Session->ready());
    QVERIFY(Dialog->findChild<QPushButton *>(QStringLiteral("packageSave"))
                ->isEnabled());
    QCOMPARE(Session->journal(), Before);
    Answer(QMessageBox::Discard);
    if (!Docked) {
      Dialog->reject();
      QCOMPARE(Finished.count(), 1);
      QTRY_VERIFY(Dialog.isNull());
    }
    QVERIFY(Parent.close());
    if (Docked) {
      QCOMPARE(QuestionOwner, &Parent);
      QCOMPARE(Finished.count(), 0);
      QVERIFY(!Parent.isVisible());
    }
  }
  void omittedBackendHasNoImplicitFallback() {
    if (WebAvailable)
      QSKIP("This case qualifies the backend-omission build");
    QWidget Owner;
    PackageReviewDialog Page(QString::fromLocal8Bit(TEST_WEB_WORKER), &Owner,
                             neverd::gui::ToolPlacement::Dock);
    QPointer<PackageSession> Session = Page.findChild<PackageSession *>();
    auto *Preview = Page.findChild<QPushButton *>("packagePreview");
    QVERIFY(Session && Preview);
    QTRY_VERIFY_WITH_TIMEOUT(!Session->busy(), TimeoutMs);
    QVERIFY(!Session->ready() && !Session->canRestore());
    QCOMPARE(Session->error(), QStringLiteral("capability_unavailable"));
    QVERIFY(!Preview->isEnabled());
    Page.capturePath("package.json");
    QVERIFY(Session && !Session->busy());
  }
};

QTEST_MAIN(WebReviewTests)
#include "WebReviewTests.moc"
