// Interface languages: bundled catalogs, the first-launch default and live
// switching of the production window.
#include "ConnectionsDialog.h"
#include "Docking.h"
#include "ExportDataDialog.h"
#include "Language.h"
#include "MainWindow.h"
#include "Session.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QApplication>
#include <QComboBox>
#include <QMenuBar>
#include <QScopeGuard>
#include <QSettings>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>

using namespace neverd::gui;

namespace {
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
