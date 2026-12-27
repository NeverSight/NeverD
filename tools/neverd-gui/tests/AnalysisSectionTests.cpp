//===- AnalysisSectionTests.cpp - Analysis image workbench checks --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Analysis image workbench qualification.
///
//===----------------------------------------------------------------------===//

// Real-engine workbench: the add-section dialog, normal views and project save.
#include "CodeView.h"
#include "DisassemblyView.h"
#include "Docking.h"
#include "GraphView.h"
#include "MainWindow.h"
#include "ProjectDatabase.h"
#include "Session.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QWindow>
#include <QtEndian>

using namespace neverd::gui;

namespace {
QByteArray image() {
  QByteArray data(126, '\0');
  data.replace(0, 7, QByteArray::fromHex("7f454c46020101"));
  const auto put = [&]<typename T>(int offset, T value) {
    qToLittleEndian(value, data.data() + offset);
  };
  put(16, quint16(2));
  put(18, quint16(62));
  put(20, quint32(1));
  put(24, quint64(0x400078));
  put(32, quint64(64));
  put(52, quint16(64));
  put(54, quint16(56));
  put(56, quint16(1));
  put(58, quint16(64));
  put(64, quint32(1));
  put(68, quint32(5));
  put(80, quint64(0x400000));
  put(88, quint64(0x400000));
  put(96, quint64(data.size()));
  put(104, quint64(data.size()));
  put(112, quint64(4096));
  data.replace(120, 6, QByteArray::fromHex("b807000000c3"));
  return data;
}
bool write(const QString &path, const QByteArray &data) {
  QFile file(path);
  return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}
} // namespace

class AnalysisSectionTests final : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("NeverDTests"));
    QCoreApplication::setApplicationName(QStringLiteral("AnalysisSections"));
    QSettings().clear();
    configureDocking();
  }

  void dialogAndNativeViews() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto binary = directory.filePath(QStringLiteral("original.elf"));
    const auto bytes = directory.filePath(QStringLiteral("recovered.bin"));
    QVERIFY(write(binary, image()));
    QVERIFY(write(bytes, QByteArray::fromHex("b82a000000c3")));
    Session session(QString::fromLocal8Bit(TEST_REAL_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker);
    window.setAsksForDebugInfo(false);
    window.setLayoutPath(directory.filePath(QStringLiteral("layout.json")));
    window.resize(1400, 900);
    window.initializeLayout();
    window.show();
    session.open(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 10000);
    auto *add = window.actions().action(ActionId::EditAddAnalysisSection);
    QTRY_VERIFY(add->isEnabled());
    // Focus mode puts the disassembly in front of the original workbench.
    auto *mode = window.actions().action(ActionId::ViewFocusMode);
    QTRY_VERIFY(mode->isEnabled());
    mode->trigger();
    auto *workspace = window.disassembly()->window();
    QVERIFY(workspace != &window);
    workspace->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(workspace));
    window.disassembly()->focusContent();
    add->trigger();
    auto *question = qobject_cast<QDialog *>(QApplication::activeModalWidget());
    QVERIFY(question);
    QCOMPARE(question->windowHandle()->transientParent(),
             workspace->windowHandle());
    question->reject();
    mode->trigger();
    QTRY_COMPARE(window.disassembly()->window(), &window);

    add->trigger();
    auto *dialog =
        window.findChild<QDialog *>(QStringLiteral("addAnalysisSection"));
    QVERIFY(dialog);
    auto *buttons = dialog->findChild<QDialogButtonBox *>();
    const auto field = [&](const char *name) {
      return dialog->findChild<QLineEdit *>(QString::fromLatin1(name));
    };
    auto *path = field("sectionFile");
    QVERIFY(path);
    auto *browse = path->findChild<QToolButton *>();
    QVERIFY(browse && !browse->icon().isNull());
    auto *ok = buttons->button(QDialogButtonBox::Ok);
    QVERIFY(ok->isDefault());
    auto *form = dialog->findChild<QFormLayout *>();
    auto *error = dialog->findChild<QLabel *>(QStringLiteral("sectionError"));
    auto *permissions = dialog->findChild<QComboBox *>();
    auto *define = dialog->findChild<QCheckBox *>();
    auto *address = field("sectionAddress");
    auto *name = field("sectionName");
    auto *function = field("sectionFunction");
    QVERIFY(form && error && permissions && define && address && name &&
            function);
    const auto rejects = [&](QWidget *target) {
      ok->click();
      QVERIFY(!error->text().isEmpty());
      QCOMPARE(dialog->focusWidget(), target);
      QCOMPARE(target->accessibleDescription(), error->text());
      QCOMPARE(form->labelForField(target)->property("statusTone").toString(),
               QStringLiteral("error"));
    };
    rejects(path);
    QCOMPARE(error->textFormat(), Qt::PlainText);
    QVERIFY(error->alignment().testFlag(Qt::AlignTop));
    path->setText(bytes);
    QVERIFY(error->text().isEmpty());
    QVERIFY(path->accessibleDescription().isEmpty());
    name->clear();
    rejects(name);
    name->setText(QStringLiteral(".from_dialog"));
    address->setText(QStringLiteral("0x0"));
    rejects(address);
    const auto addressNote = error->text();
    address->setText(QStringLiteral("0x400078"));
    QVERIFY(error->text().isEmpty());
    permissions->setCurrentText(QStringLiteral("r"));
    rejects(permissions);
    QVERIFY(error->text() != addressNote);
    define->setChecked(false);
    QVERIFY(error->text().isEmpty());
    QVERIFY(!form->labelForField(function)->isEnabled());
    QVERIFY(!function->isEnabled());
    QVERIFY(!function->text().isEmpty());
    define->setChecked(true);
    permissions->setCurrentText(QStringLiteral("rx"));
    function->clear();
    rejects(function);
    function->setText(QStringLiteral("dialog_returns_42"));
    // Reject overlap and keep the same dialog editable for correction.
    ok->click();
    QTRY_VERIFY(!error->text().isEmpty());
    QVERIFY(dialog->isVisible());
    QTRY_VERIFY(ok->isEnabled());
    QVERIFY(function->accessibleDescription().isEmpty());
    address->setText(QStringLiteral("0x500000"));
    QVERIFY(error->text().isEmpty());
    QPointer<QDialog> guard(dialog);
    ok->click();
    QTRY_VERIFY(!guard);
    QTRY_COMPARE(window.disassembly()->currentFunction(),
                 std::optional<Address>(0x500000));
    QVERIFY(session.dirty());
    window.actions().action(ActionId::ViewPseudocode)->trigger();
    CodeView *code = nullptr;
    QTRY_VERIFY(([&] {
      for (auto *view : window.findChildren<CodeView *>())
        if (view->representation() == QLatin1String("source"))
          code = view;
      return code != nullptr;
    })());
    QTRY_VERIFY(
        code->text()->allText().contains(QStringLiteral("dialog_returns_42")));
    QVERIFY2(code->text()->allText().contains(QStringLiteral("return 0x2A;")),
             qPrintable(code->text()->allText()));
    window.actions().action(ActionId::ViewToggleGraph)->trigger();
    QTRY_VERIFY(!window.disassembly()->graph()->nodes().isEmpty());
    QSignalSpy saved(&session, &Session::databaseSaved);
    session.packDatabase(session.databasePath());
    QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 10000);
    QVERIFY(saved.last().at(0).toBool());
    QString errorText;
    const auto database =
        ProjectDatabase::read(session.databasePath(), &errorText);
    QVERIFY2(database, qPrintable(errorText));
    QVERIFY(database->sidecars
                .value(QStringLiteral(".neverd-analysis-sections.json"))
                .contains(".from_dialog"));
    QFile source(binary);
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(source.readAll(), image());
    // A reopened project uses the same native function identity and code.
    QSignalSpy opened(&session, &Session::opened);
    session.open(session.databasePath());
    QTRY_VERIFY_WITH_TIMEOUT(!opened.isEmpty(), 10000);
    bool seen = false;
    session.read(QStringLiteral("analysis_sections"), {}, &window,
                 [&](const QJsonObject &payload) {
                   seen = payload.value("sections").toArray().size() == 1;
                 });
    QTRY_VERIFY(seen);
    bool removed = false;
    session.removeAnalysisSection(QStringLiteral(".from_dialog"),
                                  [&](const QJsonObject &) { removed = true; });
    QTRY_VERIFY(removed);
    QVERIFY(session.dirty());
    // Finish with a clean project so window teardown never needs a prompt.
    session.save();
    QTRY_VERIFY(!session.dirty());
    QTRY_VERIFY(!session.queries().hasPending());
  }
};

QTEST_MAIN(AnalysisSectionTests)
#include "AnalysisSectionTests.moc"
