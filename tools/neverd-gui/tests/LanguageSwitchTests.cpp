// Interface languages: bundled catalogs, the first-launch default and live
// switching of the production window.
#include "AddressSpace.h"
#include "CodeTextTestAccess.h"
#include "CodeView.h"
#include "ComparisonModel.h"
#include "ConnectionsDialog.h"
#include "DiagnosticText.h"
#include "Docking.h"
#include "ExportDataDialog.h"
#include "FindInViewDialog.h"
#include "JumpDialog.h"
#include "Language.h"
#include "LoadFileDialog.h"
#include "MainWindow.h"
#include "PatchEditor.h"
#include "Session.h"
#include "SetTypeDialog.h"
#include "Theme.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QTranslator>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>
#include <utility>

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
            std::pair{"Menus", "Review tools"},
            std::pair{"Actions", "Object Inspector"},
            std::pair{"Actions", "Inspect object file…"},
            std::pair{"Actions", "Inspect artifact folder…"},
            std::pair{"Actions", "Offline package &review"},
            std::pair{"Actions", "Compare &binaries"},
            std::pair{"Actions", "Version comparison &graph"},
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
                            QString::fromUtf8(source)));
      }
    }
  }

  void loadGroupsFitTranslatedOptions() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    const QJsonArray formats{QJsonObject{{"loader", "macho"},
                                         {"processor", "arm"},
                                         {"text", "Mach-O"},
                                         {"loadable", true}}};
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      LoadFileDialog dialog("Canvas.o", formats);
      const auto boxes = dialog.findChildren<QCheckBox *>();
      QCOMPARE(boxes.size(), 3);
      auto *modes = dialog.findChild<QLineEdit *>("armFunctionModes");
      QVERIFY(modes);
      QLabel *caption = nullptr;
      for (auto *label : dialog.findChildren<QLabel *>())
        if (label->buddy() == modes)
          caption = label;
      QVERIFY(caption);
      auto font = dialog.font();
      font.setPixelSize(20);
      for (auto *box : boxes)
        box->setFont(font);
      // Long captions may wrap above the editor, not over its example.
      caption->setFont(font);
      dialog.show();
      dialog.resize(1, dialog.height());
      QCoreApplication::processEvents();
      QVERIFY2(modes->width() >= modes->fontMetrics().horizontalAdvance(
                                     modes->placeholderText()),
               qPrintable(language.code));
      QVERIFY(!caption->geometry().intersects(modes->geometry()));
      for (const auto *box : boxes) {
        QVERIFY2(box->width() >= box->minimumSizeHint().width(),
                 qPrintable(language.code + ": " + box->objectName()));
        QVERIFY(box->parentWidget()->rect().contains(box->geometry()));
      }
    }
  }

  void functionMatchReasonsFollowTheInterfaceLanguage() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    // Check the GUI keys against the engine's complete rule vocabulary,
    // including steps with a semicolon inside the English sentence.
    static constexpr std::pair<const char *, const char *> reasons[] = {
#define NEVERD_DIFF_FUNCTION_STEP(Id, Name, Confidence, Description)           \
  {Name, Description},
#include "neverd/diff/MatchSteps.def"
    };
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      QJsonArray steps;
      QStringList english, translated;
      for (const auto &[key, message] : reasons) {
        const auto method = ComparisonModel::matchStepText(key);
        QVERIFY2(!method.isEmpty() && method != QLatin1String(key), key);
        const auto original = QString::fromLatin1(message);
        const auto reason = ComparisonModel::matchExplanation(
            {{"step", key}, {"explanation", original}});
        if (language.code == QLatin1String("en"))
          QCOMPARE(reason, original);
        else
          QVERIFY2(!reason.isEmpty() && reason != original, message);
        steps.append(key);
        english << original;
        translated << reason;
      }
      const auto all = english.join("; ");
      QCOMPARE(ComparisonModel::matchExplanation(
                   {{"steps", steps}, {"explanation", all}}),
               translated.join("; "));
      QCOMPARE(ComparisonModel::matchExplanation(
                   {{"step", "future"}, {"explanation", english.first()}}),
               english.first());
      steps.append("future");
      QCOMPARE(ComparisonModel::matchExplanation(
                   {{"steps", steps}, {"explanation", all}}),
               all);
      steps.removeLast();
      const auto detail = all + " · extra";
      QCOMPARE(ComparisonModel::matchExplanation(
                   {{"steps", steps}, {"explanation", detail}}),
               detail);
    }
  }

  void splitComparisonLabelsPreserveUnknownValues() {
    static constexpr const char *changes[] = {
#define NEVERD_DIFF_CHANGE(Id, Bit, Letter, Name, Description) Name,
#include "neverd/diff/ChangeKinds.def"
    };
    for (const auto *key : changes) {
      const auto text = ComparisonModel::changeKindText(key);
      QVERIFY2(!text.isEmpty() && text != QLatin1String(key), key);
    }
    for (const auto *key : {"identical", "moved", "constant", "operand",
                            "replaced", "inserted", "deleted", "uncertain"}) {
      const auto text = ComparisonModel::instructionChangeText(key);
      QVERIFY2(!text.isEmpty() && text != QLatin1String(key), key);
    }
    // A known ID in another field is not a reason to rewrite it.
    QCOMPARE(ComparisonModel::matchStepText("entry"), QString("entry"));
    QCOMPARE(ComparisonModel::changeKindText("constant"), QString("constant"));
    QCOMPARE(ComparisonModel::instructionChangeText("symbol_name"),
             QString("symbol_name"));
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("zh-CN"));
    QCOMPARE(ComparisonModel::changeKindText("entry"),
             QStringLiteral("入口块"));
    QCOMPARE(ComparisonModel::matchStepText("symbol_name"),
             QStringLiteral("符号名"));
    QCOMPARE(ComparisonModel::matchStepText("symbol_name_v2"),
             QString("symbol_name_v2"));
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

  void connectionFeedbackFollowsTabAndLanguage() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("en"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    ConnectionsDialog dialog(session, mcp, broker);
    dialog.resize(600, 440);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *tabs = dialog.findChild<QTabBar *>();
    auto *list = dialog.findChild<QListWidget *>();
    auto *empty = dialog.findChild<QLabel *>("mcpCatalogHint");
    auto *result = dialog.findChild<QPlainTextEdit *>("mcpResult");
    auto *prompt = dialog.findChild<QLabel *>("mcpResultHint");
    QVERIFY(tabs && list && empty && result && prompt);
    QVERIFY(empty->isVisible() && prompt->isVisible());
    QCOMPARE(list->count(), 0);
    QCOMPARE(empty->text(),
             QStringLiteral("Connect to a server to list its catalog."));
    QCOMPARE(list->toolTip(), empty->text());
    QCOMPARE(list->accessibleDescription(), empty->text());
    QCOMPARE(result->accessibleDescription(), prompt->text());
    QVERIFY(result->toPlainText().isEmpty());
    result->setPlainText(QStringLiteral("preview"));
    QVERIFY(prompt->isHidden() && result->accessibleDescription().isEmpty());
    result->clear();
    QVERIFY(prompt->isVisible());

    tabs->setCurrentIndex(1);
    for (const auto *button : dialog.findChildren<QPushButton *>())
      if (button->text() == "Schema" || button->text() == "Call tool" ||
          button->text() == "Cancel call")
        QVERIFY(!button->isVisible());
    tabs->setCurrentIndex(2);
    QCOMPARE(empty->text(), QStringLiteral("No calls yet."));
    applyLanguage(QStringLiteral("zh-CN"));
    QTRY_COMPARE(empty->text(), QStringLiteral("暂无调用记录。"));
    QCOMPARE(list->accessibleName(), tabs->tabText(2));
    QCOMPARE(list->toolTip(), empty->text());
    QCOMPARE(list->accessibleDescription(), empty->text());
    QVERIFY(!mcp.connected() && !broker.enabled());
  }

  void connectionHintsFitShortTranslatedPanes() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("de"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    ConnectionsDialog dialog(session, mcp, broker);
    auto font = dialog.font();
    font.setPixelSize(18);
    dialog.setFont(font);
    auto *tabs = dialog.findChild<QTabBar *>();
    auto *catalog = dialog.findChild<QLabel *>("mcpCatalogHint");
    auto *result = dialog.findChild<QLabel *>("mcpResultHint");
    QVERIFY(tabs && catalog && result);
    result->setFont(font);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    for (int tab : {1, 2, 0}) {
      tabs->setCurrentIndex(tab);
      dialog.resize(760, 486);
      for (auto *hint : {catalog, result}) {
        QTRY_VERIFY(hint->isVisible() &&
                    hint->height() >= hint->heightForWidth(hint->width()));
      }
    }
  }

  void connectionArgumentsRetireStaleErrors() {
    const auto saved = currentLanguage();
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] {
      theme.setChoice(choice);
      applyLanguage(saved);
    });
    applyLanguage(QStringLiteral("en"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    ConnectionsDialog dialog(session, mcp, broker);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *args = dialog.findChild<QLineEdit *>("mcpArguments");
    auto *status = dialog.findChild<QLabel *>("mcpClientStatus");
    auto *transport = dialog.findChild<QComboBox *>("mcpTransport");
    QVERIFY(args && status && transport);
    // Invalid input is refused locally, without starting a server.
    args->setText(QStringLiteral("[1]"));
    QTest::keyClick(args, Qt::Key_Return);
    QCOMPARE(status->text(),
             QStringLiteral("Arguments must be a JSON array of strings."));
    QCOMPARE(args->accessibleDescription(), status->text());
    applyLanguage(QStringLiteral("zh-CN"));
    QTRY_COMPARE(status->text(),
                 QStringLiteral("参数必须是 JSON 字符串数组。"));
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      QTRY_COMPARE(status->palette().color(QPalette::WindowText),
                   theme.chrome("IconError"));
    }
    args->setText(QStringLiteral("[]"));
    QVERIFY(args->accessibleDescription().isEmpty());
    QVERIFY(!status->text().contains("JSON"));
    const auto idle = status->text();
    args->setText(QStringLiteral("{"));
    QTest::keyClick(args, Qt::Key_Return);
    QVERIFY(status->text().contains("JSON"));
    transport->setCurrentIndex(1);
    QCOMPARE(status->text(), idle);
    QVERIFY(args->isHidden() && args->accessibleDescription().isEmpty());
    QVERIFY(!mcp.connected() && !broker.enabled());
  }

  void connectionSelectionFollowsTheCatalogWithoutReplayingActions() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("en"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    ConnectionsDialog dialog(session, mcp, broker);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>();
    auto *tabs = dialog.findChild<QTabBar *>();
    QPlainTextEdit *arguments = nullptr;
    for (auto *edit : dialog.findChildren<QPlainTextEdit *>())
      if (!edit->isReadOnly())
        arguments = edit;
    auto *connection = dialog.findChild<QPushButton *>("mcpConnect");
    auto *transport = dialog.findChild<QComboBox *>("mcpTransport");
    QVERIFY(list && tabs && arguments && connection && transport);
    mcp.connectStdio(TEST_PYTHON, {TEST_SERVER});
    // The transport is already running while the catalog is loading.
    QCOMPARE(connection->text(), QStringLiteral("Disconnect"));
    QVERIFY(!transport->isEnabled());
    connection->click();
    QTRY_COMPARE(connection->text(), QStringLiteral("Connect"));
    QVERIFY(connection->isEnabled());
    QVERIFY(!mcp.connected() && !mcp.hasTransport());

    auto *endpoint = dialog.findChild<QLineEdit *>("mcpEndpoint");
    auto *args = dialog.findChild<QLineEdit *>("mcpArguments");
    QVERIFY(endpoint && args);
    endpoint->setText(TEST_PYTHON);
    args->setText(QString::fromUtf8(
        QJsonDocument(QJsonArray{TEST_SERVER}).toJson(QJsonDocument::Compact)));
    endpoint->setFocus();
    QTRY_VERIFY(endpoint->hasFocus());
    // Starting the transport disables the field. The same Return must
    // not activate Disconnect as focus moves to the next control.
    QSignalSpy clicks(connection, &QPushButton::clicked);
    QTest::keyClick(endpoint, Qt::Key_Return);
    QCOMPARE(clicks.count(), 1);
    QTRY_COMPARE(mcp.tools().size(), 1);
    QTRY_COMPARE(mcp.resources().size(), 1);

    // Tools have names, not call IDs. A retranslation must preserve both
    // the current row and the contents and selection of the draft.
    list->setCurrentRow(0);
    QVERIFY(arguments->isVisible());
    arguments->setPlainText(QStringLiteral(R"({"page":3})"));
    arguments->selectAll();
    applyLanguage(QStringLiteral("zh-CN"));
    QTRY_COMPARE(list->currentRow(), 0);
    QCOMPARE(arguments->textCursor().selectedText(), arguments->toPlainText());
    QCOMPARE(arguments->toPlainText(), QStringLiteral(R"({"page":3})"));
    QVERIFY(mcp.callHistory().isEmpty());

    // A restored resource selection must not submit another read.
    tabs->setCurrentIndex(1);
    QCOMPARE(list->currentRow(), -1);
    list->setCurrentRow(0);
    QTRY_VERIFY(mcp.lastResult().contains("fixture resource"));
    mcp.retranslate();
    QCOMPARE(list->currentRow(), 0);
    QCOMPARE(mcp.callHistory().size(), 1);
    QVERIFY(!arguments->isVisible());

    tabs->setCurrentIndex(0);
    list->setCurrentRow(0);
    QVERIFY(arguments->isVisible());
    connection->click();
    QCOMPARE(list->count(), 0);
    QVERIFY(!arguments->isVisible());
    // The list clears synchronously. The process stops asynchronously.
    QVERIFY(!connection->isEnabled() || !mcp.hasTransport());
    QTRY_VERIFY(connection->isEnabled() && transport->isEnabled());
    QVERIFY(!mcp.hasTransport());
    mcp.connectStdio(TEST_PYTHON, {TEST_SERVER});
    QTRY_COMPARE(list->count(), 1);
    QCOMPARE(list->currentRow(), -1);
    QVERIFY(!arguments->isVisible());
    QVERIFY(!broker.enabled());
    mcp.disconnectServer();
  }

  void longToolNamesLeaveRoomForSchema() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("en"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    ConnectionsDialog dialog(session, mcp, broker);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>();
    auto *title = dialog.findChild<QLabel *>("mcpSelection");
    QVERIFY(list && title);
    // A catalog selection, not a published server or a tool call.
    const auto name = QStringLiteral("<b>Preview</b>") + QString(400, 'x');
    auto *tool = new QListWidgetItem(name, list);
    tool->setData(Qt::UserRole,
                  QVariantMap{{"name", name}, {"description", name}});
    list->setCurrentItem(tool);
    dialog.resize(580, 480);
    QTRY_VERIFY(dialog.width() < 1000);
    QCOMPARE(title->textFormat(), Qt::PlainText);
    QCOMPARE(title->accessibleName(), name);
    QVERIFY(title->text().size() < name.size());
    QVERIFY(!title->toolTip().contains("<b>Preview</b>"));
    QPushButton *schema = nullptr;
    for (auto *button : dialog.findChildren<QPushButton *>())
      if (button->text() == "Schema")
        schema = button;
    QVERIFY(schema && schema->isVisible() && schema->isEnabled());
    QVERIFY(schema->width() >= schema->sizeHint().width());
    schema->click();
    auto *preview = dialog.findChild<QDialog *>("toolSchemaDialog");
    QVERIFY(preview && preview->isVisible());
    dialog.findChild<QTabBar *>()->setCurrentIndex(1);
    bool keepsName = false;
    for (const auto *label : preview->findChildren<QLabel *>())
      keepsName |= label->accessibleName() == name;
    QVERIFY(keepsName);
    QVERIFY(!mcp.connected() && !broker.enabled());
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

  void jumpDialogFollowsLanguage() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("en"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    AddressSpace space;
    JumpDialog dialog(session, space, std::nullopt);
    auto *input = dialog.findChild<QLineEdit *>("jumpInput");
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    QVERIFY(input && buttons);
    dialog.show();
    input->setText(QStringLiteral("main+20"));
    input->setSelection(0, 4);
    for (const auto *code : {"zh-CN", "ar", "en"}) {
      applyLanguage(QString::fromLatin1(code));
      QTRY_COMPARE(dialog.windowTitle(), JumpDialog::tr("Jump anywhere"));
      QCOMPARE(buttons->button(QDialogButtonBox::Ok)->text(),
               JumpDialog::tr("Jump"));
      QCOMPARE(input->accessibleName(), dialog.windowTitle());
      QCOMPARE(input->toolTip(),
               JumpDialog::tr(
                   "Enter jumps to the expression; arrows choose a match."));
      QCOMPARE(input->text(), QStringLiteral("main+20"));
      QCOMPARE(input->selectedText(), QStringLiteral("main"));
    }
  }

  void findOptionsFitANarrowWindow() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("es"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    CodeView view(session, CodeView::pseudocodeRepresentation());
    auto *text = view.text();
    text->showRecovered("python", "return width * height");
    FindInViewDialog dialog(nullptr);
    dialog.search(text, nullptr);
    dialog.show();
    auto *input = dialog.findChild<QLineEdit *>("findInViewText");
    auto *scope = dialog.findChild<QLabel *>("findInViewScope");
    auto *match = dialog.findChild<QCheckBox *>("findInViewCase");
    auto *words = dialog.findChild<QCheckBox *>("findInViewWords");
    auto *wrap = dialog.findChild<QCheckBox *>("findInViewWrap");
    auto *edge = dialog.findChild<QLabel *>("findInViewBoundary");
    QVERIFY(input && scope && match && words && wrap && edge);
    QTRY_VERIFY(input->hasFocus());
    wrap->setChecked(false);
    input->setText("width");
    QTRY_COMPARE(text->selectedText(), input->text());
    QTest::keyClick(input, Qt::Key_Return);
    QVERIFY(edge->isVisible());

    // Let whole options move down before widening the floating window.
    dialog.resize(1, 1);
    dialog.layout()->activate();
    const auto folder = qEnvironmentVariable("NEVERD_GUI_TEST_CAPTURES");
    if (!folder.isEmpty())
      QVERIFY(dialog.grab().save(folder + "/find-narrow-es.png"));
    QVERIFY(wrap->y() > match->geometry().bottom());
    for (auto *option : {match, words, wrap})
      QVERIFY(option->width() >= option->sizeHint().width());
    QVERIFY(scope->height() >= scope->heightForWidth(scope->width()));
    QVERIFY(input->y() > scope->geometry().bottom());
    QCOMPARE(input->geometry().left(), dialog.layout()->contentsRect().left());
    QVERIFY(edge->y() > wrap->geometry().bottom());
    const int narrowHeight = dialog.minimumHeight();
    dialog.resize(dialog.sizeHint().width(), narrowHeight);
    QTRY_COMPARE(wrap->y(), match->y());
    QVERIFY(dialog.minimumHeight() < narrowHeight);
    QVERIFY(input->hasFocus() && edge->isVisible());
    QCOMPARE(text->selectedText(), input->text());
  }

  void findRangeFollowsLanguageWithoutStepping() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("en"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    CodeView view(session, CodeView::pseudocodeRepresentation());
    auto *text = view.text();
    text->showRecovered("python", "return width * height");
    FindInViewDialog dialog(nullptr);
    dialog.search(text, nullptr, FindInViewDialog::Content::Bytecode);
    dialog.show();
    auto *input = dialog.findChild<QLineEdit *>("findInViewText");
    auto *wrap = dialog.findChild<QCheckBox *>("findInViewWrap");
    auto *edge = dialog.findChild<QLabel *>("findInViewBoundary");
    auto *status = dialog.findChild<QLabel *>("findInViewStatus");
    QVERIFY(input && wrap && edge && status);
    QLabel *caption = nullptr;
    for (auto *label : dialog.findChildren<QLabel *>())
      if (label->buddy() == input)
        caption = label;
    QVERIFY(caption);
    wrap->setChecked(false);
    input->setText("width");
    QTRY_COMPARE(text->selectedText(), QStringLiteral("width"));
    QTest::keyClick(input, Qt::Key_Return);
    QVERIFY(edge->isVisible());
    for (const auto *code : {"zh-CN", "ar", "en"}) {
      applyLanguage(QString::fromLatin1(code));
      QTRY_COMPARE(edge->text(), FindInViewDialog::tr("End of search range"));
      QVERIFY(edge->isVisible());
      QCOMPARE(text->selectedText(), input->text());
      QVERIFY(input->accessibleDescription().contains(edge->text()));
      QVERIFY(input->accessibleDescription().contains(status->text()));
      dialog.layout()->activate();
      QVERIFY(!edge->geometry().intersects(status->geometry()));
      QVERIFY(caption->geometry().bottom() < input->y());
      const auto content = dialog.layout()->contentsRect();
      QCOMPARE(input->geometry().left(), content.left());
      QCOMPARE(input->geometry().right(), content.right());
      const auto folder = qEnvironmentVariable("NEVERD_GUI_TEST_CAPTURES");
      if (!folder.isEmpty())
        QVERIFY(dialog.grab().save(folder + "/find-end-" + code + ".png"));
    }
    wrap->setChecked(true);
    QVERIFY(!edge->isVisible());
    QCOMPARE(input->accessibleDescription(), status->text());
  }

  void foldedPageFollowsLanguage() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("en"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    CodeView view(session, CodeView::pseudocodeRepresentation());
    auto *text = view.text();
    auto *status = view.findChild<QLabel *>("codeStatus");
    QVERIFY(status);
    const QString head = QStringLiteral("// header\n");
    const QString body = QStringLiteral("int area() { return 2; }\n");
    const QString tail = QStringLiteral("// note\n");
    CodeTextTestAccess::showSourcePage(
        *text,
        {{"text", head + body + tail},
         {"byte_offset", 0},
         {"library_regions", QJsonArray{}},
         {"prelude", QJsonObject{{"lines", 1}, {"end_byte", head.size()}}},
         {"epilogue",
          QJsonObject{{"lines", 1}, {"begin_byte", head.size() + body.size()}}},
         {"mapping_status", "instruction_anchors"},
         {"dialect", "c"}});
    text->setPreludeFolded(true);
    text->setEpilogueFolded(true);
    const auto version = text->documentVersion();
    const auto source = text->allText();
    view.resize(800, 300);
    view.show();
    for (const auto &language : {QStringLiteral("zh-CN"), QStringLiteral("ar"),
                                 QStringLiteral("en")}) {
      applyLanguage(language);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::LanguageChange);
      QVERIFY(text->preludeFolded());
      QVERIFY(text->epilogueFolded());
      const auto lines = CodeTextTestAccess::shownLines(*text);
      QCOMPARE(lines.size(), 3);
      QVERIFY(lines.first().contains(
          CodeText::tr("%n lines of includes and declarations", nullptr, 1)));
      QCOMPARE(lines.at(1), body.trimmed());
      QVERIFY(lines.last().contains(
          CodeText::tr("%n lines of attributes and metadata", nullptr, 1)));
      QVERIFY(
          status->text().contains(CodeText::tr("rows linked to instructions")));
      QCOMPARE(text->documentVersion(), version);
      QCOMPARE(text->allText(), source);
    }
    text->setPreludeFolded(false);
    text->setEpilogueFolded(false);
    applyLanguage(QStringLiteral("zh-CN"));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LanguageChange);
    QVERIFY(!text->preludeFolded() && !text->epilogueFolded());
    text->setPreludeFolded(true);
    QVERIFY(CodeTextTestAccess::shownLines(*text).first().contains(
        CodeText::tr("%n lines of includes and declarations", nullptr, 1)));
  }

  void pseudocodeToolbarFollowsLanguage() {
    const auto saved = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(saved); });
    applyLanguage(QStringLiteral("en"));
    Session session(QStringLiteral("/unused/neverd-worker"));
    CodeView view(session, CodeView::pseudocodeRepresentation());
    auto *text = view.text();
    CodeTextTestAccess::showSourcePage(
        *text, {{"text", "int area(int x, int y) { return x * y; }"},
                {"mapping_status", "instruction_anchors"},
                {"dialect", "c"}});
    QVERIFY(text->complete());
    text->selectAll();
    const auto version = text->documentVersion();
    const auto selection = text->selectedText();
    QVERIFY(!selection.isEmpty());
    view.resize(960, 300);
    view.show();
    auto *selector = view.findChild<QComboBox *>();
    auto *fast = view.findChild<QToolButton *>("codeFastMode");
    auto *assembly = view.findChild<QToolButton *>("codeAssemblyMode");
    auto *stack = view.findChild<QToolButton *>("codeStackLayout");
    auto *optimize = view.findChild<QToolButton *>("sourceOptimization");
    auto *lock = view.findChild<QToolButton *>("codeLock");
    QVERIFY(selector && fast && assembly && stack && optimize && lock);
    auto *fold = view.findChild<QToolButton *>("codeFoldLibrary");
    QVERIFY(fold && fold->isHidden());
    lock->setChecked(true);
    QSignalSpy changed(&view, &CodeView::representationChanged);
    // A second, inactive tab must keep its own choice when its menu changes.
    CodeView ir(session, QStringLiteral("low"), &view);
    ir.hide();
    auto *other = ir.findChild<QComboBox *>();
    QVERIFY(other);
    QSignalSpy irChanged(&ir, &CodeView::representationChanged);
    const auto captures = qEnvironmentVariable("NEVERD_GUI_TEST_CAPTURES");
    if (!captures.isEmpty())
      QVERIFY(QDir().mkpath(captures));
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::LanguageChange);
      if (!captures.isEmpty()) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QVERIFY(selector->parentWidget()->grab().save(captures + "/f5-" +
                                                      language.code + ".png"));
      }
      QCOMPARE(fast->text(), CodeView::tr("Fast"));
      QCOMPARE(assembly->text(), CodeView::tr("Assembly only"));
      QCOMPARE(stack->text(), CodeView::tr("Stack layout"));
      QCOMPARE(fold->text(), CodeView::tr("Fold library code"));
      QVERIFY(
          text->status().contains(CodeText::tr("rows linked to instructions")));
      QCOMPARE(optimize->text(), CodeView::tr("Optimization"));
      QCOMPARE(optimize->toolTip(),
               CodeView::tr("Transform the current function"));
      QCOMPARE(
          lock->toolTip(),
          CodeView::tr("Keep this function while the disassembly moves on"));
      for (int i = 0; i < selector->count(); ++i)
        QCOMPARE(selector->itemText(i),
                 CodeView::titleOf(selector->itemData(i).toString()));
      QCOMPARE(view.representation(), CodeView::pseudocodeRepresentation());
      QCOMPARE(text->documentVersion(), version);
      QCOMPARE(text->selectedText(), selection);
      QCOMPARE(ir.representation(), QStringLiteral("low"));
      QCOMPARE(other->itemText(
                   other->findData(CodeView::pseudocodeRepresentation())),
               selector->currentText());
      QVERIFY(irChanged.isEmpty());
      QVERIFY(view.locked());
      QVERIFY(changed.isEmpty());
    }
    applyLanguage(QStringLiteral("en"));
    QTRY_COMPARE(fast->text(), QStringLiteral("Fast"));
    QCOMPARE(selector->currentText(), QStringLiteral("Pseudocode"));

    // A longer caption alone can exceed the available space. No splitter
    // movement should be necessary in either direction.
    class LongCaption final : public QTranslator {
    public:
      bool isEmpty() const override { return false; }
      QString translate(const char *context, const char *source, const char *,
                        int) const override {
        if (qstrcmp(context, "neverd::gui::CodeView") == 0 &&
            qstrcmp(source, "Assembly only") == 0)
          return QString(200, QLatin1Char('W'));
        return {};
      }
    } caption;
    auto *row = selector->parentWidget();
    const int width = row->width();
    QTRY_COMPARE(assembly->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
    QVERIFY(QCoreApplication::installTranslator(&caption));
    QTRY_COMPARE(assembly->toolButtonStyle(), Qt::ToolButtonIconOnly);
    QCOMPARE(row->width(), width);
    QVERIFY(QCoreApplication::removeTranslator(&caption));
    QTRY_COMPARE(assembly->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
    QCOMPARE(row->width(), width);
    QCOMPARE(text->documentVersion(), version);
    QCOMPARE(text->selectedText(), selection);
    QVERIFY(changed.isEmpty());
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
