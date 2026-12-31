//===- ProcessorPluginTests.cpp - Open, graph and F5 with a real worker --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "CodeView.h"
#include "DisassemblyView.h"
#include "Docking.h"
#include "GraphView.h"
#include "ListingView.h"
#include "LoadFileDialog.h"
#include "MainWindow.h"
#include "PluginManagerDialog.h"
#include "Session.h"
#include "SettingsKeys.h"
#include "Theme.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>
#include <QWindow>

using namespace neverd::gui;

class ProcessorPluginTests : public QObject {
  Q_OBJECT
  QTemporaryDir settingsDir;
  static constexpr int OpenTimeoutMs = 30000;

  static void chooseFile(QFileDialog *file, const QString &path) {
    file->selectFile(path);
    if (auto *name = file->findChild<QLineEdit *>("fileNameEdit"))
      name->setText(path);
    static_cast<QDialog *>(file)->accept();
  }

private slots:
  void initTestCase() {
    QVERIFY(settingsDir.isValid());
    QCoreApplication::setOrganizationName("NeverDTests");
    QCoreApplication::setApplicationName("ProcessorPluginTests");
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       settingsDir.path());
    QSettings().setValue(settings::OpenInNewInstance, false);
    Theme::instance().apply();
    configureDocking();
  }

  void rawAlignmentDoesNotRebaseAProcessor() {
    QJsonObject plugin{{"loader", "plugin"},
                       {"plugin", "Custom"},
                       {"processor", "raw8"},
                       {"loadable", true},
                       {"lift", true}};
    QJsonObject binary{
        {"loader", "binary"}, {"loadable", true}, {"code_offset", 3}};
    LoadFileDialog dialog("example.bin", QJsonArray{plugin, binary});
    auto *list = dialog.findChild<QListWidget *>("loaders");
    auto *entry = dialog.findChild<QLineEdit *>("entry");
    auto *offset = dialog.findChild<QLineEdit *>("offset");
    auto *ok = dialog.findChild<QPushButton *>("ok");
    QVERIFY(list && entry && offset && ok);
    QCOMPARE(dialog.options().plugin, QStringLiteral("Custom"));
    QCOMPARE(dialog.options().offset, Address(0));
    QVERIFY(!dialog.options().entry);
    entry->setText("xyz");
    QVERIFY(!ok->isEnabled());
    entry->setText("0");
    offset->setText("0x12");
    list->setCurrentRow(1);
    QCOMPARE(offset->text(), QStringLiteral("0x3"));
    QVERIFY(entry->text().isEmpty());
    list->setCurrentRow(0);
    QVERIFY(ok->isEnabled());
    QCOMPARE(dialog.options().offset, Address(0x12));
    QCOMPARE(dialog.options().entry, std::optional<Address>(0));
    plugin["processor"] = "missing";
    dialog.setOptions(plugin, false, false);
    QCOMPARE(dialog.row(), -1);
    QVERIFY(!ok->isEnabled());
  }

  void processorConfigurationRoundTrips() {
    QJsonObject row{{"loader", "plugin"},
                    {"plugin", "Example"},
                    {"processor", "custom"},
                    {"loadable", true},
                    {"configuration", "split=1:1"}};
    LoadFileDialog dialog("image.bin", QJsonArray{row});
    auto *edit = dialog.findChild<QLineEdit *>("processorConfiguration");
    QVERIFY(edit && edit->isEnabled());
    QCOMPARE(dialog.options().processor, QStringLiteral("custom"));
    edit->setText("split=2:3");
    QCOMPARE(dialog.options().processor, QStringLiteral("custom:split=2:3"));
    row["processor"] = "custom:split=7:8";
    dialog.setOptions(row, false, false);
    QCOMPARE(dialog.row(), 0);
    QCOMPARE(edit->text(), QStringLiteral("split=7:8"));
  }

  void bundledAndTrustedProcessorsUseTheWorkbench() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QDir sdk(QString::fromUtf8(TEST_PROCESSOR_SDK));
    const auto path = directory.filePath(QStringLiteral("synthetic zen2.bin"));
    QCOMPARE(
        QProcess::execute(
            QString::fromUtf8(TEST_PROCESSOR_PYTHON),
            {sdk.filePath(
                 "../../plugins/architectures/zenella/architecture_demo.py"),
             path}),
        0);
    const auto registration = directory.filePath("processors.json");
    QVERIFY(!QFile::exists(registration));
    qputenv("NEVERD_PROCESSOR_REGISTRY", registration.toUtf8());
    // This preference must never send a processor through a native fast pass.
    SourceDefaults::instance().setFast(true);
    Session session(
        qEnvironmentVariable("NEVERD_TEST_INSTALLED_WORKER",
                             QString::fromLocal8Bit(TEST_REAL_WORKER)));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow workbench(session, mcp, broker);
    auto *window = &workbench;
    window->setLayoutPath(directory.filePath("layout.json"));
    window->resize(1400, 900);
    window->initializeLayout();
    window->show();
    auto sourceView = [&]() -> CodeView * {
      for (auto *view : window->findChildren<CodeView *>())
        if (view->representation() == "source")
          return view;
      return nullptr;
    };
    auto capture = [](QWidget *widget, const QString &name) {
      const auto folder =
          qEnvironmentVariable("NEVERD_TEST_PROCESSOR_SCREENSHOTS");
      if (!folder.isEmpty())
        QVERIFY(widget->grab().save(QDir(folder).filePath(name + ".png")));
    };
    LoadOptions selected;
    QStringList loaders;
    QString requestedFile = path;
    QString manual;
    QTimer answer;
    connect(&answer, &QTimer::timeout, this, [&] {
      if (auto *file =
              qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
        chooseFile(file, requestedFile);
        return;
      }
      auto *dialog =
          qobject_cast<LoadFileDialog *>(QApplication::activeModalWidget());
      if (!dialog)
        return;
      answer.stop();
      auto *list = dialog->findChild<QListWidget *>("loaders");
      if (list)
        for (int i = 0; i < list->count(); ++i) {
          loaders << list->item(i)->text();
          if (!manual.isEmpty() && list->item(i)->text().contains(manual))
            list->setCurrentRow(i);
        }
      selected = dialog->options();
      capture(dialog, manual.isEmpty() ? "open" : "manual");
      if (selected.loader == "plugin")
        dialog->accept();
      else
        dialog->reject();
    });
    QTRY_VERIFY_WITH_TIMEOUT(session.connected(), OpenTimeoutMs);
    auto *open = window->actions().action(ActionId::FileOpen);
    QVERIFY(open && open->isEnabled());
    answer.start(10);
    open->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!answer.isActive(), OpenTimeoutMs);
    QCOMPARE(selected.loader, QStringLiteral("plugin"));
    QCOMPARE(selected.plugin, QStringLiteral("Zenella"));
    QCOMPARE(selected.processor, QStringLiteral("amd_zen2_ucode"));
    QVERIFY(!loaders.join(' ').contains("tiny8"));
    QVERIFY(!QFile::exists(registration));
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), OpenTimeoutMs);
    QCOMPARE(session.architecture(), selected.processor);
    QCOMPARE(session.format(), QStringLiteral("Plugin"));
    QCOMPARE(session.entryAddress(), Address(0x380));
    QVERIFY(!session.idleAnalysis());
    auto *assembly = window->disassembly();
    auto *listing = assembly->listing();
    QTRY_COMPARE_WITH_TIMEOUT(assembly->currentFunction(),
                              std::optional<Address>(0x380), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(listing->currentLineText().contains("mov.q"),
                             OpenTimeoutMs);
    QVERIFY(listing->currentLineText().contains("rcx"));
    capture(window, "listing");
    window->activateWindow();
    QTRY_VERIFY(window->isActiveWindow());
    listing->setFocus();
    QTRY_VERIFY(listing->hasFocus());
    QTest::keyClick(window->windowHandle(), Qt::Key_Space);
    auto *graph = assembly->graph();
    QTRY_VERIFY_WITH_TIMEOUT(assembly->graphMode() && graph->loaded(),
                             OpenTimeoutMs);
    QCOMPARE(graph->nodes().size(), 3);
    QCOMPARE(graph->edges().size(), 2);
    QCOMPARE(graph->nodes().front().start, Address(0x380));
    QSet<Address> successors;
    for (const auto &edge : graph->edges())
      successors.insert(graph->nodes()[edge.to].start);
    QCOMPARE(successors, (QSet<Address>{0x398, 0x3a4}));
    QVERIFY(graph->setCursorAddress(0x390));
    capture(window, "graph");
    graph->setFocus();
    const auto selectedBlock = graph->nodes().front().box;
    QVERIFY(graph->visibleScene().contains(selectedBlock));
    QTest::keyClick(window->windowHandle(), Qt::Key_F5);
    QTRY_VERIFY_WITH_TIMEOUT(sourceView(), OpenTimeoutMs);
    auto *code = sourceView()->text();
    QTRY_VERIFY_WITH_TIMEOUT(code->complete(), OpenTimeoutMs);
    const auto source = code->allText();
    QVERIFY2(source.contains("uc_1fc0("), qPrintable(source));
    QVERIFY2(source.contains("state->rcx"), qPrintable(source));
    QVERIFY(source.contains("0x2A"));
    QVERIFY(source.contains("0x55"));
    QVERIFY(source.contains("if ("));
    QVERIFY(!source.contains("#include"));
    QVERIFY(graph->visibleScene().contains(selectedBlock));
    code->selectAddress(0x390);
    QCOMPARE(code->currentAddress(), std::optional<Address>(0x390));
    QVERIFY(code->cursorLineText().contains("if ("));
    capture(window, "pseudocode");
    code->setFocus();
    code->selectAddress(0x3a4);
    QVERIFY(code->cursorLineText().contains("0x55"));
    QTest::keyClick(code, Qt::Key_Tab);
    QTRY_COMPARE(assembly->currentAddress(), std::optional<Address>(0x3a4));

    // The worker can already be running when the user imports a processor.
    // Registration in the plugin manager must not require a restart.
    {
      auto *manage = window->actions().action(ActionId::OptionsPlugins);
      QVERIFY(manage && manage->isEnabled());
      manage->trigger();
      auto *manager = window->findChild<PluginManagerDialog *>();
      QVERIFY(manager && QTest::qWaitForWindowExposed(manager));
      auto *list = manager->findChild<QTreeWidget *>("pluginManagerList");
      auto *toggle = manager->findChild<QPushButton *>("pluginManagerToggle");
      auto *remove =
          manager->findChild<QPushButton *>("pluginManagerUninstall");
      QVERIFY(list && toggle && remove);
      const auto matches = list->findItems("Zenella", Qt::MatchExactly);
      QCOMPARE(matches.size(), 1);
      list->setCurrentItem(matches.front());
      QVERIFY(toggle->isEnabled() && !remove->isEnabled());
      QVERIFY(!QFile::exists(registration));
      auto *details =
          manager->findChild<QPlainTextEdit *>("pluginManagerDetails");
      QVERIFY(details &&
              details->toPlainText().section('\n', 0, 0).endsWith("Zenella"));
      capture(manager, "bundled");
      auto entries = [&] {
        QFile settings(registration);
        if (!settings.open(QIODevice::ReadOnly))
          return QJsonArray{};
        return QJsonDocument::fromJson(settings.readAll())
            .object()["plugins"]
            .toArray();
      };
      toggle->click();
      QCOMPARE(entries(), QJsonArray({QJsonObject{{"bundled", "Zenella"},
                                                  {"enabled", false}}}));
      toggle->click();
      QVERIFY(entries().isEmpty());
      const auto thirdParty = sdk.filePath("examples/tiny_arch.py");
      auto *add = manager->findChild<QPushButton *>("pluginManagerProcessor");
      QVERIFY(add);
      bool confirmed = false, prompted = false;
      QTimer choose;
      connect(&choose, &QTimer::timeout, manager, [&] {
        auto *modal = QApplication::activeModalWidget();
        if (auto *file = qobject_cast<QFileDialog *>(modal)) {
          chooseFile(file, thirdParty);
        } else if (auto *question = qobject_cast<QMessageBox *>(modal)) {
          prompted = question->informativeText() ==
                     QFileInfo(thirdParty).canonicalFilePath();
          question
              ->button(prompted && confirmed ? QMessageBox::Yes
                                             : QMessageBox::Cancel)
              ->click();
        }
      });
      choose.start(10);
      add->click();
      QVERIFY(prompted);
      QVERIFY(entries().isEmpty());
      prompted = false;
      confirmed = true;
      add->click();
      choose.stop();
      QVERIFY(prompted);
      QCOMPARE(entries().size(), 1);
      QCOMPARE(entries().first().toObject().value("path").toString(),
               QFileInfo(thirdParty).canonicalFilePath());
      QVERIFY(remove->isEnabled());
      capture(manager, "registration");
      manager->close();
    }
    // Same window and worker, no header match. Select a completely different
    // file/ISA from the loader list. Address zero must not mean "no function".
    requestedFile = directory.filePath("tiny.bin");
    QFile tiny(requestedFile);
    QVERIFY(tiny.open(QIODevice::WriteOnly));
    QCOMPARE(tiny.write(QByteArray::fromHex("10292001ff")), 5);
    tiny.close();
    manual = QStringLiteral("tiny8");
    answer.start(10);
    open->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!answer.isActive(), OpenTimeoutMs);
    QCOMPARE(selected.processor, manual);
    QTRY_COMPARE_WITH_TIMEOUT(session.architecture(), manual, OpenTimeoutMs);
    auto *next = window->disassembly();
    QTRY_COMPARE_WITH_TIMEOUT(next->currentFunction(),
                              std::optional<Address>(0), OpenTimeoutMs);
    window->activateWindow();
    QTRY_VERIFY(window->isActiveWindow());
    if (next->graphMode())
      next->graph()->setFocus();
    else
      next->listing()->setFocus();
    QTest::keyClick(window->windowHandle(), Qt::Key_F5);
    QTRY_VERIFY_WITH_TIMEOUT(
        sourceView() && sourceView()->text()->complete() &&
            sourceView()->text()->allText().contains("tiny_main("),
        OpenTimeoutMs);
    const auto tinySource = sourceView()->text()->allText();
    QVERIFY(tinySource.contains("state->acc"));
    QVERIFY(tinySource.contains("0x2A"));
    QVERIFY(!tinySource.contains("uc_1fc0"));
    capture(window, "tiny8");
    const auto database = directory.filePath("custom.nddb");
    QSignalSpy packed(&session, &Session::databaseSaved);
    session.packDatabase(database);
    QTRY_COMPARE_WITH_TIMEOUT(packed.size(), 1, OpenTimeoutMs);
    QVERIFY(packed.first().first().toBool());

    // Startup commands can run before even the first listing request. They
    // must follow the initial jump, just like Space and F5 during navigation.
    const auto fresh = directory.filePath("direct.bin");
    QVERIFY(QFile::copy(path, fresh));
    window->runAfterOpen({"graph", "decompile"});
    window->openFile(fresh);
    QTRY_COMPARE_WITH_TIMEOUT(session.architecture(),
                              QStringLiteral("amd_zen2_ucode"), OpenTimeoutMs);
    QTRY_VERIFY_WITH_TIMEOUT(window->disassembly()->graphMode() &&
                                 window->disassembly()->graph()->loaded(),
                             OpenTimeoutMs);
    QCOMPARE(window->disassembly()->graph()->nodes().size(), 3);
    QTRY_VERIFY_WITH_TIMEOUT(
        sourceView() && sourceView()->text()->complete() &&
            sourceView()->text()->allText().contains("uc_1fc0("),
        OpenTimeoutMs);

    // The live mapping owns read-only reports. Selecting one must not
    // replace the active document or retain its contents on the next open.
    // A closed dock owns the plugin actions; discover its menu via the
    // actual menu bar, not by assuming a QObject parent for the dock.
    QMenu *menu = nullptr;
    for (auto *action : window->menuBar()->actions())
      if (action->menu() &&
          action->menu()->objectName() == "processPluginsMenu")
        menu = action->menu();
    QVERIFY(menu);
    emit menu->aboutToShow();
    QMenu *reports = nullptr;
    for (auto *action : menu->actions())
      if (action->menu() && action->menu()->objectName() == "processorReports")
        reports = action->menu();
    QVERIFY(reports && reports->menuAction()->isVisible());
    for (auto *item : reports->actions())
      if (item->text() == QStringLiteral("listing"))
        item->trigger();
    auto *report = window->findChild<QPlainTextEdit *>("processorReport");
    QVERIFY(report && report->isReadOnly());
    QVERIFY(report->toPlainText().contains(".match_reg 43 "));
    QVERIFY(report->toPlainText().contains("; Slot 63 @ 0x1fff"));
    QCOMPARE(session.architecture(), QStringLiteral("amd_zen2_ucode"));
    capture(window, "report");

    // Tiny8 has no identifying header. Reopening a packed database must
    // restore its manual processor choice, not guess it from the bytes.
    window->openFile(database);
    QTRY_COMPARE_WITH_TIMEOUT(session.architecture(), manual, OpenTimeoutMs);
    QCOMPARE(session.entryAddress(), Address(0));
    QVERIFY(report->toPlainText().isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(window->disassembly()->currentFunction(),
                              std::optional<Address>(0), OpenTimeoutMs);
  }
};
QTEST_MAIN(ProcessorPluginTests)
#include "ProcessorPluginTests.moc"
