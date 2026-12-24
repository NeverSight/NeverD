// Interface languages: bundled catalogs, the first-launch default and live
// switching of the production window.
#include "ConnectionsDialog.h"
#include "DiagnosticText.h"
#include "Docking.h"
#include "ExportDataDialog.h"
#include "Language.h"
#include "MainWindow.h"
#include "PatchEditor.h"
#include "Session.h"
#include "SetTypeDialog.h"
#include "Theme.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>

using namespace neverd::gui;

namespace {
#include "WorkerDiagnostics.def"

QString resourceLocale(QString code) { return code.replace('-', '_'); }
constexpr char WindowContext[] = "neverd::gui::MainWindow";
} // namespace

class LanguageSwitchTests final : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() {
    QVERIFY(settingsDirectory_.isValid());
    // These tests never touch the real application's preferences.
    QCoreApplication::setOrganizationName(QStringLiteral("NeverDTests"));
    QCoreApplication::setApplicationName(QStringLiteral("LanguageSwitchTests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       settingsDirectory_.path());
    configureDocking();
  }

  void bundledCatalogsCoverEveryLocale() {
    QCOMPARE(languages().size(), 11);
    QCOMPARE(languages().front().code, QStringLiteral("en"));
    for (const auto &language : languages()) {
      QTranslator translator;
      QVERIFY2(translator.load(QStringLiteral(":/i18n/neverd_") +
                               resourceLocale(language.code) +
                               QStringLiteral(".qm")),
               qPrintable(language.code));
      if (language.code == QLatin1String("en"))
        continue;
      for (const auto &[context, source] :
           {std::pair{"Menus", "&File"}, std::pair{"Actions", "&Open..."},
            std::pair{WindowContext, "Functions"},
            std::pair{"QFileDialog", "&Look in:"},
            std::pair{"QFileDialog", "Files of &type:"},
            std::pair{"McpConnectionManager", "Disconnected"},
            std::pair{"Actions", "Version comparison &graph…"},
            std::pair{"neverd::gui::LineageDialog", "Version comparison graph"},
            std::pair{"neverd::gui::LineagePageView", "Rows per page"},
            std::pair{"neverd::gui::LineageSession", "Version graph loaded."},
            // The unwind dialog keeps its texts in a .def table; they once
            // missed every catalog.
            std::pair{"UnwindInfoDialog", "Unwind information at %1"},
            std::pair{"UnwindInfoDialog", "Refresh"},
            // These messages arrive as English worker data, not tr() calls.
            std::pair{"PatchDiagnostic",
                      "unsupported conditional branch encoding"},
            std::pair{"PatchDiagnostic", "unsupported patch action"},
            std::pair{"PatchDiagnostic",
                      "This patch replaces additional instructions."},
            std::pair{"PatchDiagnostic", "Unknown assembler dialect"},
            // The IR reference: its two actions, its window and its views.
            std::pair{"Actions", "Explain &operation…"},
            std::pair{"Actions", "IR &reference…"},
            std::pair{"neverd::gui::IRReferenceDialog", "IR reference"},
            std::pair{"neverd::gui::IRHelpView",
                      "Select an operation to see what it does."}}) {
        const auto text = translator.translate(context, source);
        QVERIFY2(!text.isEmpty(),
                 qPrintable(language.code + QStringLiteral(": ") +
                            QLatin1String(source)));
      }
    }
  }

  void fixedWorkerFailuresAreTranslatedOnlyAsWholeMessages() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      // Exercise the production lookup, including the order of the key table.
      for (const auto *reason : kWorkerMessages) {
        const auto original = QString::fromLatin1(reason);
        const auto display = workerDiagnostic("load", original);
        QVERIFY2(!display.isEmpty() &&
                     ((original == display) == (language.code == "en")),
                 qPrintable(language.code + ": " + original));
        // A file name, tool output or future, qualified error is still data.
        for (const auto &text :
             {original + ".txt", original + ": note", "/tmp/" + original,
              original + QChar::Null + "X"})
          QCOMPARE(workerDiagnostic("load", text), text);
      }
    }
    applyLanguage(QStringLiteral("zh-CN"));
    QCOMPARE(workerDiagnostic("load", "This engine cannot find symbol tables"),
             QStringLiteral("此引擎无法查找符号表。"));
    const auto raw = QStringLiteral("No version graph is loaded");
    const QJsonObject reply{{"error", QJsonObject{{"message", raw}}}};
    QCOMPARE(workerFailureText(reply), QStringLiteral("尚未加载版本图。"));
    QCOMPARE(reply.value("error").toObject().value("message").toString(), raw);
    // The caller owns the fallback; it isn't necessarily a worker diagnostic.
    QCOMPARE(workerFailureText({}, raw), raw);
  }

  void inventoryAndStringDiagnosticsKeepEngineValues() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    const auto encoding = QStringLiteral("Unknown string encoding: %1 & Σ");
    const auto limit =
        QStringLiteral("min_length must be an integer from 1 to 12345");
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      const bool english = language.code == "en";
      for (const auto &[op, raw] :
           {std::pair{
                "computed_strings",
                QStringLiteral("Computed strings require x64 or AArch64")},
            std::pair{
                "x87_capabilities",
                QStringLiteral("This engine does not report x87 capabilities")},
            std::pair{"string_options", encoding},
            std::pair{"string_options", limit}}) {
        const auto shown = workerDiagnostic(op, raw);
        QVERIFY(!shown.isEmpty());
        QCOMPARE(shown == raw, english);
      }
      QVERIFY(workerDiagnostic("string_options", encoding).contains("%1 & Σ"));
      QVERIFY(workerDiagnostic("string_options", limit).contains("12345"));
      QCOMPARE(workerDiagnostic("string_options", limit + "x"), limit + "x");
    }
  }

  void patchMessagesFollowLanguageWithoutTranslatingData() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    const auto reason =
        QStringLiteral("unsupported conditional branch encoding");
    const auto detail = QStringLiteral("compiler: /tmp/a&b/%1: ") + reason;
    const auto zh = QStringLiteral("不支持这种条件分支编码。");
    applyLanguage(QStringLiteral("zh-CN"));
    QCOMPARE(patchDiagnostic(reason), zh);
    QCOMPARE(workerDiagnostic("patch_preview", reason), zh);
    QCOMPARE(workerDiagnostic("patch_apply", reason), zh);
    QCOMPARE(workerDiagnostic("source_patch", "Unknown compiler"),
             QStringLiteral("未知的编译器。"));
    QCOMPARE(workerDiagnostic("patches", "The query queue budget was reached."),
             QStringLiteral("查询队列已满。"));
    QCOMPARE(workerDiagnostic("rename", reason), reason);
    QCOMPARE(patchDiagnostic(detail), detail);
    QCOMPARE(patchDiagnostic(reason + u'\0' + detail), reason + u'\0' + detail);
    QCOMPARE(patchDiagnostic(zh), zh);
    applyLanguage(QStringLiteral("en"));
    QCOMPARE(patchDiagnostic(reason), reason);
  }

  void patchMessagesKeepAddressesLimitsAndCompilerText() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    const auto process =
        QStringLiteral("source compiler: process failed (-1): ");
    const auto compilerOutput =
        QStringLiteral("a %1.cpp:7\n  note: &Δ <type>\n");
    const auto row =
        QStringLiteral("nothing is patched in 0x10..+2 (row at 0x20)");
    const auto limit =
        QStringLiteral("a project holds at most 256 separate patches");
    const auto address = QStringLiteral("0x34 is in no segment of the image");
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      const bool english = language.code == "en";
      for (const auto &text :
           {process + compilerOutput, row, limit, address,
            QStringLiteral("unsupported conditional branch encoding"),
            QStringLiteral(
                "patch preview is stale; preview the current bytes again"),
            QStringLiteral("source compiler: Unknown compiler"),
            QStringLiteral("This patch replaces additional instructions.")}) {
        const auto shown = patchDiagnostic(text);
        QVERIFY2(!shown.isEmpty() && (shown == text) == english,
                 qPrintable(language.code + ": " + text));
      }
      QVERIFY(
          patchDiagnostic(process + compilerOutput).endsWith(compilerOutput));
      QVERIFY(patchDiagnostic(row).contains("0x10..+2"));
      QVERIFY(patchDiagnostic(row).contains("0x20"));
      QVERIFY(patchDiagnostic(limit).contains("256"));
      QVERIFY(patchDiagnostic(address).contains("0x34"));
    }
    applyLanguage(QStringLiteral("zh-CN"));
    QCOMPARE(patchDiagnostic("nothing is patched at 0x1a"),
             QStringLiteral("地址 0x1a 处没有补丁。"));
    QCOMPARE(patchDiagnostic("cannot read the input file /tmp/%2 & %1: I/O"),
             QStringLiteral("无法读取输入文件：/tmp/%2 & %1: I/O"));
    for (const auto &raw :
         {"nothing is patched at %1", "nothing is patched at 0x1a: note",
          "unrecognized reason (row at 0x12)",
          "a project holds at most ?? separate patches",
          "source: unsupported conditional branch encoding"}) {
      QCOMPARE(patchDiagnostic(raw), QString::fromLatin1(raw));
    }
  }

  void operandAndNameFailuresKeepTheAddressOrTypeAsData() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    const auto reason = QStringLiteral(
        "The instruction at 0x00F4 has no number or displacement from a "
        "register to show as a structure offset");
    const auto missing = QStringLiteral("no structure or union named ");
    const auto name = QStringLiteral("A&%2<slot>::Δ");
    const auto symbol =
        QStringLiteral("No function or name matches that symbol");
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      const auto fit = workerDiagnostic("local_types_fit", reason);
      QCOMPARE(workerDiagnostic("operand_format", reason), fit);
      QCOMPARE(workerDiagnostic("resolve", reason), reason);
      QVERIFY(fit.contains("0x00F4"));
      const auto type = workerDiagnostic("operand_format", missing + name);
      QVERIFY(type.endsWith(name));
      const auto lookup = workerDiagnostic("resolve", symbol);
      const bool english = language.code == "en";
      QCOMPARE(fit == reason, english);
      QCOMPARE(type == missing + name, english);
      QCOMPARE(lookup == symbol, english);
    }
    applyLanguage(QStringLiteral("zh-CN"));
    const auto bad =
        QStringLiteral("The instruction at %1 has no number to format");
    QCOMPARE(workerDiagnostic("operand_format", bad), bad);
    QCOMPARE(workerDiagnostic("operand_format",
                              "No instruction starts at 0x12 (source)"),
             QStringLiteral("No instruction starts at 0x12 (source)"));
    QCOMPARE(workerDiagnostic("resolve", symbol),
             QStringLiteral("未找到与该符号匹配的函数或名称。"));
  }

  void disconnectedTypeDialogShowsTheWorkerFailureInTheCurrentLanguage() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    Session session(QStringLiteral("/unused/neverd-worker"));
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      SetTypeDialog dialog(session, 0, std::nullopt, {});
      const auto *status = dialog.findChild<QLabel *>("setTypeStatus");
      QVERIFY(status);
      QTRY_VERIFY(!status->text().isEmpty());
      const auto expected = QCoreApplication::translate(
          "QueryDiagnostic", "Analysis worker is not available.");
      QVERIFY2(status->text().contains(expected), qPrintable(status->text()));
    }
  }

  void disconnectedPreviewUsesTheActiveLanguageAndErrorInk() {
    const auto saved = currentLanguage();
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] {
      theme.setChoice(choice);
      applyLanguage(saved);
    });
    applyLanguage(QStringLiteral("zh-CN"));
    theme.setMode(Theme::Mode::Dark);
    Session session(QStringLiteral("/unused/neverd-worker"));
    QWidget parent;
    PatchEditor editor(session, 0, "bytes", {}, &parent);
    parent.show();
    QVERIFY(QTest::qWaitForWindowExposed(&parent));
    auto *preview = editor.findChild<QPlainTextEdit *>("patchPreview");
    auto *box = editor.findChild<QDialogButtonBox *>();
    auto *cancel = editor.findChild<QPushButton *>("patchCancel");
    QVERIFY(preview && box && cancel);
    QTRY_COMPARE(preview->toPlainText(),
                 QStringLiteral("分析工作进程不可用。"));
    QCOMPARE(box->button(QDialogButtonBox::Cancel), cancel);
    QCOMPARE(cancel->text(), QStringLiteral("取消"));
    preview->selectAll();
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      const auto spans = preview->extraSelections();
      QCOMPARE(spans.size(), 1);
      QCOMPARE(spans.first().format.foreground().color(),
               theme.chrome("IconError"));
      QCOMPARE(preview->textCursor().selectedText(), preview->toPlainText());
    }
    applyLanguage(QStringLiteral("en"));
    QTRY_COMPARE(cancel->text(), QStringLiteral("Cancel"));
    QTRY_COMPARE(preview->toPlainText(),
                 QStringLiteral("Analysis worker is not available."));
    auto *apply = editor.findChild<QPushButton *>("patchApply");
    QVERIFY(apply && !apply->isEnabled());
    applyLanguage(QStringLiteral("zh-CN"));
    QTRY_COMPARE(preview->toPlainText(),
                 QStringLiteral("分析工作进程不可用。"));
    QVERIFY(!apply->isEnabled());
  }

  void firstLaunchDefaultsToEnglish() {
    QSettings().remove(QStringLiteral("ui/language"));
    QCOMPARE(currentLanguage(), QStringLiteral("en"));
  }

  void connectionTabsFitTheirTranslatedTitlesOnOpen() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    Session session(QStringLiteral("/unused/neverd-worker"));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      ConnectionsDialog dialog(session, mcp, broker);
      dialog.show();
      auto *tabs = dialog.findChild<QTabBar *>();
      QVERIFY(tabs);
      for (int i = 0; i < tabs->count(); ++i)
        QVERIFY(!tabs->tabIcon(i).isNull());
      QVERIFY2(tabs->width() >= tabs->sizeHint().width(),
               qPrintable(QStringLiteral("%1: %2 available, %3 needed")
                              .arg(language.code)
                              .arg(tabs->width())
                              .arg(tabs->sizeHint().width())));
    }
  }

  void exportFormatKeepsItsFileOnlyQualifier() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    Session session(QStringLiteral("/unused/neverd-worker"));
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      ExportDataDialog dialog(session, 1, 0);
      auto *format = dialog.findChild<QComboBox *>("exportFormat");
      QVERIFY(format);
      format->setCurrentIndex(format->count() - 1);
      dialog.show();
      // In Russian the long end-address label used to take the space
      // needed by the last words of the format.
      dialog.resize(495, 348);
      QVERIFY2(format->width() >= format->sizeHint().width(),
               qPrintable(QStringLiteral("%1: %2 available, %3 needed")
                              .arg(language.code)
                              .arg(format->width())
                              .arg(format->sizeHint().width())));
    }
  }

  void liveSwitchRetranslatesTheWindowAndPersists() {
    Session session(QStringLiteral("/unused/neverd-worker"));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    QTemporaryDir layout;
    MainWindow window(session, mcp, broker);
    window.setLayoutPath(layout.filePath(QStringLiteral("layout.json")));
    window.initializeLayout();
    const auto fileMenu = [&] {
      return window.menuBar()->actions().value(0)->text();
    };
    const auto functionsTitle = [&] {
      for (auto *dock :
           window.findChildren<KDDockWidgets::QtWidgets::DockWidget *>())
        if (dock->uniqueName() == QLatin1String("functions"))
          return dock->title();
      return QString();
    };
    for (const auto &language : languages()) {
      QTranslator catalog;
      QVERIFY(catalog.load(QStringLiteral(":/i18n/neverd_") +
                           resourceLocale(language.code) +
                           QStringLiteral(".qm")));
      const auto translated = [&](const char *context, const char *source) {
        const auto text = catalog.translate(context, source);
        return text.isEmpty() ? QString::fromUtf8(source) : text;
      };
      applyLanguage(language.code);
      mcp.retranslate();
      QTRY_COMPARE(fileMenu(), translated("Menus", "&File"));
      QCOMPARE(functionsTitle(), translated(WindowContext, "Functions"));
      QCOMPARE(mcp.status(),
               translated("McpConnectionManager", "Disconnected"));
      QCOMPARE(QSettings().value(QStringLiteral("ui/language")).toString(),
               language.code);
      QCOMPARE(currentLanguage(), language.code);
      QCOMPARE(QApplication::layoutDirection(),
               language.code == QLatin1String("ar") ? Qt::RightToLeft
                                                    : Qt::LeftToRight);
    }
    applyLanguage(QStringLiteral("unsupported-locale"));
    QCOMPARE(currentLanguage(), QStringLiteral("ar"));
    applyLanguage(QStringLiteral("en"));
    QTRY_COMPARE(fileMenu(), QStringLiteral("&File"));
    QCOMPARE(functionsTitle(), QStringLiteral("Functions"));
  }

private:
  QTemporaryDir settingsDirectory_;
};

QTEST_MAIN(LanguageSwitchTests)
#include "LanguageSwitchTests.moc"
