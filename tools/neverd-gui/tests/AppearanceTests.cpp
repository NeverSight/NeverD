//===- AppearanceTests.cpp - Owned desktop appearance -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Windows, menus, fonts and icons keep the application appearance with a
/// conflicting desktop theme or a retired native-caption preference.
//===----------------------------------------------------------------------===//

#include "../Config.h"
#include "ActionRegistry.h"
#include "AddressSpace.h"
#include "AnalysisPlugins.h"
#include "ChooserView.h"
#include "CodeTextTestAccess.h"
#include "CodeView.h"
#include "CommandInput.h"
#include "ComparisonDialog.h"
#include "ConnectionsDialog.h"
#include "DeclareTypesDialog.h"
#include "DevicePixels.h"
#include "DialogReturnKey.h"
#include "DisassemblyView.h"
#include "Docking.h"
#include "DwarfPromptDialog.h"
#include "EmptyState.h"
#include "ExportDataDialog.h"
#include "FilterExcerpt.h"
#include "FunctionEditDialog.h"
#include "GnomeModalDialogs.h"
#include "HighlightLocks.h"
#include "HoverFade.h"
#include "IconLabel.h"
#include "Icons.h"
#include "InstructionInspectorDialog.h"
#include "InterpreterRecoveryDialog.h"
#include "JVMRecoveryDialog.h"
#include "JumpDialog.h"
#include "Language.h"
#include "LoadFileDialog.h"
#include "LoadHeading.h"
#include "LoadQuestionDialog.h"
#include "MapPromptDialog.h"
#include "ModelScanDialog.h"
#include "NavigationBand.h"
#include "OutputWindow.h"
#include "PdbPromptDialog.h"
#include "QuickStartDialog.h"
#include "ReportTable.h"
#include "ReviewAppearance.h"
#include "RewriteFunctionDialog.h"
#include "ScriptRecoveryDialog.h"
#include "SecondaryTextDelegate.h"
#include "Session.h"
#include "SetTypeDialog.h"
#include "SettingsKeys.h"
#include "ShortcutHint.h"
#include "SoftwareUpdateDialog.h"
#include "SymbolTablePromptDialog.h"
#include "Theme.h"
#include "TitleBar.h"
#include "WindowFrame.h"
#include "WorkbenchStyle.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QAbstractButton>
#include <QAbstractFileIconProvider>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialogButtonBox>
#include <QDir>
#include <QEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontDialog>
#include <QFontInfo>
#include <QFormLayout>
#include <QGlyphRun>
#include <QGraphicsItem>
#include <QGraphicsView>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHoverEvent>
#include <QImage>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QSplitter>
#include <QSplitterHandle>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOption>
#include <QSvgRenderer>
#include <QTabBar>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTextLayout>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QToolTip>
#include <QTranslator>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <functional>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>
#include <kddockwidgets/qtwidgets/views/MainWindow.h>
#include <memory>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace neverd::gui;

namespace {
/// \p color composited over the opaque \p surface.
QColor over(const QColor &color, const QColor &surface) {
  const qreal a = color.alphaF();
  return QColor::fromRgbF(color.redF() * a + surface.redF() * (1 - a),
                          color.greenF() * a + surface.greenF() * (1 - a),
                          color.blueF() * a + surface.blueF() * (1 - a));
}

/// WCAG's relative luminance of the opaque \p color.
qreal luminance(const QColor &color) {
  const auto channel = [](qreal c) {
    return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF()) +
         0.0722 * channel(color.blueF());
}

/// WCAG's contrast ratio of \p ink, composited over the opaque \p surface.
qreal contrast(const QColor &ink, const QColor &surface) {
  const qreal a = luminance(over(ink, surface)), b = luminance(surface);
  return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

// A keyboard target must be obvious without framing all four sides of
// a large panel in the normal themes.
void checkFieldFocus(const QImage &image, const QColor &paper) {
  auto &theme = Theme::instance();
  const int x = image.width() / 2, y = image.height() / 2;
  const auto mark = image.pixelColor(x, image.height() - 1);
  QCOMPARE(mark, theme.chrome("FieldFocus"));
  QVERIFY(contrast(mark, paper) >= 3.0);
  for (const auto &side : {image.pixelColor(x, 0), image.pixelColor(0, y),
                           image.pixelColor(image.width() - 1, y)}) {
    if (theme.highContrast())
      QCOMPARE(side, mark);
    else
      QVERIFY(contrast(side, paper) < 2.0);
  }
}

void addControlThemes() {
  QTest::addColumn<int>("mode");
  QTest::newRow("dark") << int(Theme::Mode::Dark);
  QTest::newRow("light") << int(Theme::Mode::Light);
  QTest::newRow("hc-dark") << int(Theme::Mode::HighContrastDark);
  QTest::newRow("hc-light") << int(Theme::Mode::HighContrastLight);
}

using test::addThemeChoices;

/// A dock only as wide as the function name, before its icon and scroll bar.
int nameOnlyWidth(const ChooserView &list) {
  const auto *table = list.table();
  return std::max(table->header()->sectionSizeHint(0),
                  ::neverd::limits::gui_config::kChooserViewFunctionNameDigits *
                      table->fontMetrics().horizontalAdvance('0'));
}

/// \p count rows of a list of functions.
QJsonArray functionRows(int count) {
  QJsonArray rows;
  for (int i = 0; i < count; ++i)
    rows.append(QJsonObject{
        {"display_name", QStringLiteral("function_%1").arg(i)},
        {"address",
         QStringLiteral("0x%1").arg(0x1000 + i * 16, 16, 16, QLatin1Char('0'))},
        {"size", 64}});
  return rows;
}

/// Whether \p a and \p b differ by at most \p tolerance in every channel.
bool withinTolerance(const QColor &a, const QColor &b, int tolerance) {
  return std::abs(a.red() - b.red()) <= tolerance &&
         std::abs(a.green() - b.green()) <= tolerance &&
         std::abs(a.blue() - b.blue()) <= tolerance;
}
} // namespace

class AppearanceTests final : public QObject {
  Q_OBJECT
public:
  static void initMain() {
    gnome::prepareModalDialogs();
    WindowFrame::prepareNativeWindows();
  }

private slots:
  void initTestCase() {
    QVERIFY(settings_.isValid());
    QVERIFY(!QCoreApplication::testAttribute(Qt::AA_Use96Dpi));
    QCoreApplication::setOrganizationName(QStringLiteral("NeverDTests"));
    QCoreApplication::setApplicationName(QStringLiteral("AppearanceTests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       settings_.path());
    QSettings().setValue(settings::NativeTitleBar, true);
    WindowFrame::frameDialogs(*qApp);
    gnome::detachModalDialogs(*qApp);
    Theme::instance().apply();
    configureDocking();
  }

  void captionCloseKeepsTheCodiconMaskAtDisplayScale() {
    using namespace ::neverd::limits::gui_config;
    QWidget window;
    QToolButton button;
    button.resize(kTitleBarButtonWidth, kTitleBarHeight);
    const QIcon close = icon(QStringLiteral("chrome_close"));
    QVERIFY(!close.isNull());
    const qreal scale = button.devicePixelRatioF();
    QImage rendered(button.size() * scale, QImage::Format_ARGB32_Premultiplied);
    rendered.setDevicePixelRatio(scale);
    rendered.fill(Qt::transparent);
    QImage expected = rendered;
    {
      QPainter painter(&rendered);
      TitleBar::paintWindowControl(painter, button, window,
                                   TitleBar::WindowControl::Close);
    }
    {
      QPainter painter(&expected);
      constexpr int side = kTitleBarCloseIconSize;
      QCOMPARE(side, 14);
      painter.drawPixmap(qRound((button.width() - side) / 2.0),
                         qRound((button.height() - side) / 2.0),
                         close.pixmap(QSize(side, side), scale));
    }
    QCOMPARE(rendered.convertToFormat(QImage::Format_Alpha8),
             expected.convertToFormat(QImage::Format_Alpha8));
  }

  void compactWindowAndToolFaces_data() { addControlThemes(); }
  void compactWindowAndToolFaces() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    theme.apply();
    QWidget window;
    window.resize(420, 100);
    TitleBar bar(window);
    bar.resize(window.width(), bar.sizeHint().height());
    QToolButton tool(&window);
    tool.setGeometry(10, 48, 34, 34);
    tool.setFocusPolicy(Qt::NoFocus);
    tool.setIcon(icon("folder"));
    tool.setIconSize(QSize(16, 16));
    window.show();
    QCoreApplication::processEvents();
    auto *close = bar.findChild<QAbstractButton *>("closeButton");
    QVERIFY(close && close->isVisible());
    QCOMPARE(close->size(), QSize(36, 36));
    QCOMPARE(close->geometry().right(), bar.width() - 1);
    auto *minimize = bar.findChild<QAbstractButton *>("minimizeButton");
    auto *maximize = bar.findChild<QAbstractButton *>("maximizeButton");
    QVERIFY(minimize && maximize && minimize->isVisible() &&
            maximize->isVisible());
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    for (auto *button :
         {static_cast<QAbstractButton *>(&tool), minimize, maximize, close}) {
      if (button != &tool)
        QCOMPARE(button->size(), close->size());
      button->setAttribute(Qt::WA_UnderMouse, false);
      const QImage idle = button->grab().toImage();
      button->setAttribute(Qt::WA_UnderMouse);
      const QImage hover = button->grab().toImage();
      button->setDown(true);
      const QImage down = button->grab().toImage();
      button->setDown(false);
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        const auto prefix = captures + '/' + QTest::currentDataTag();
        const auto name = button == &tool   ? "tool"
                          : button == close ? "close"
                                            : button->objectName();
        QVERIFY(window.grab().save(prefix + "-" + name + ".png"));
      }
      if (button == &tool)
        button->setAttribute(Qt::WA_UnderMouse, false);
      else {
        // A hidden native window need not send a matching Leave.
        button->hide();
        QVERIFY(!button->underMouse());
        button->show();
      }
      // The margin belongs to the button but stays unpainted.
      constexpr int side = 24;
      const int margin = (button->width() - side) / 2;
      const auto pixel = [&](const QImage &image, int x) {
        return image.pixelColor(QPoint(x, button->height() / 2) *
                                image.devicePixelRatio());
      };
      const QPoint edge(margin - 2, button->height() / 2);
      for (const auto *painted : {&hover, &down}) {
        QCOMPARE(pixel(*painted, margin - 2), pixel(idle, margin - 2));
        QCOMPARE(pixel(*painted, button->width() - margin + 1),
                 pixel(idle, button->width() - margin + 1));
      }
      if (button == close || !theme.highContrast())
        QVERIFY(pixel(hover, margin + 1) != pixel(idle, margin + 1));
      QCOMPARE(button->grab().toImage(), idle);
      if (button == minimize || button == maximize)
        continue;
      QSignalSpy clicks(button, &QAbstractButton::clicked);
      QTest::mouseClick(button, Qt::LeftButton, {}, edge);
      QCOMPARE(clicks.size(), 1);
    }
  }

  void iconToolFocusFollowsTheKeyboard_data() { addControlThemes(); }
  void iconToolFocusFollowsTheKeyboard() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    theme.apply();
    QWidget window;
    window.resize(200, 48);
    QLineEdit path(&window);
    path.setGeometry(8, 8, 142, 32);
    QToolButton browse(&window);
    browse.setGeometry(158, 8, 32, 32);
    browse.setIcon(icon("open"));
    browse.setIconSize(QSize(16, 16));
    browse.setCheckable(true);
    browse.setFocusPolicy(Qt::StrongFocus);
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    const auto edge = [&](const QString &state) {
      const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        window.grab().save(captures + '/' + QTest::currentDataTag() + state +
                           ".png");
      }
      const auto image = browse.grab().toImage();
      constexpr int face = ::neverd::limits::gui_config::kIconButtonFaceSize;
      const QPoint left((browse.width() - face) / 2, browse.height() / 2);
      return image.pixelColor(left * image.devicePixelRatio());
    };

    // Pointer focus must not add a ring to the selected plate.
    path.setFocus();
    QTest::mouseClick(&browse, Qt::LeftButton);
    browse.setFocus(Qt::MouseFocusReason);
    QVERIFY(browse.hasFocus() && browse.isChecked());
    browse.setAttribute(Qt::WA_UnderMouse, false);
    const auto clicked = edge("-click");
    path.setFocus();
    QTest::keyClick(&path, Qt::Key_Tab);
    QVERIFY(browse.hasFocus() && browse.isChecked());
    const auto tabbed = edge("-tab");
    const auto fill = theme.chrome("ToolButtonChecked");
    QCOMPARE(clicked, fill);
    QVERIFY(contrast(tabbed, fill) >= 3.0);
    if (theme.highContrast())
      QCOMPARE(tabbed, theme.chrome("Focus"));
    else
      QVERIFY(withinTolerance(
          tabbed, QColor(tabbed.red(), tabbed.red(), tabbed.red()), 10));
  }

  void toolTipsOnlyOutlineInHighContrast_data() { addControlThemes(); }
  void toolTipsOnlyOutlineInHighContrast() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    theme.apply();
    QWidget anchor;
    anchor.show();
    QCoreApplication::processEvents();
    QToolTip::showText(anchor.mapToGlobal(QPoint(40, 40)),
                       QStringLiteral("Close"), &anchor);
    const auto hide = qScopeGuard([] { QToolTip::hideText(); });
    QWidget *tip = nullptr;
    for (auto *widget : QApplication::topLevelWidgets())
      if (widget->windowType() == Qt::ToolTip && widget->isVisible())
        tip = widget;
    QVERIFY(tip);
    const QImage image = tip->grab().toImage();
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(
          image.save(captures + '/' + QTest::currentDataTag() + "-tip.png"));
    }
    QCOMPARE(image.pixelColor(0, 0).alpha(), 0);
    QCOMPARE(image.pixelColor(image.width() / 2, 0),
             theme.chrome(theme.highContrast() ? "Border" : "ToolTipBase"));
    QVERIFY(
        contrast(theme.chrome("ToolTipText"), theme.chrome("ToolTipBase")) >=
        (theme.highContrast() ? 7.0 : 4.5));
  }

  void titleBarDistinguishesHoverFromAnOpenCommand_data() { addThemeChoices(); }

  void titleBarDistinguishesHoverFromAnOpenCommand() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    const auto field = theme.chrome("CommandCenter");
    const auto hover = theme.chrome("CommandCenterHover");
    const auto held = theme.chrome("TitleBarPressed");
    const auto key = theme.chrome("KeyHint");
    const qreal minimum = theme.highContrast() ? 7.0 : 4.5;
    QVERIFY(contrast(theme.chrome("TitleBarText"), over(key, field)) >=
            minimum);
    for (const auto &surface : {hover, held})
      QVERIFY(contrast(theme.chrome("MenuSelectionText"), over(key, surface)) >=
              minimum);
    QVERIFY(contrast(theme.chrome("QuietFocus"), hover) >= 3.0);
    QVERIFY(contrast(theme.chrome("CommandCenterHint"), field) >= 4.5);
    QVERIFY(contrast(theme.chrome("TitleBarText"), hover) >= 4.5);
    QVERIFY(contrast(theme.chrome("MenuSelectionText"), held) >= 4.5);
    for (const auto &surface : {hover, held})
      QVERIFY(contrast(theme.chrome("IconNavigation"), surface) >= 3.0);
    if (theme.highContrast()) {
      QVERIFY(contrast(theme.chrome("CommandCenterHoverBorder"), held) >= 3.0);
    } else {
      QVERIFY(contrast(held, field) > contrast(hover, field));
      QVERIFY(contrast(theme.chrome("RowIconNavigation"),
                       theme.chrome("ListSelection")) >= 3.0);
    }

    // The filename and binding stay put when the field reacts. Even on
    // high contrast paper the lens distinguishes a hover from idle.
    QWidget window;
    TitleBar title(window, new QMenuBar);
    QAction command;
    command.setShortcut(QKeySequence("Ctrl+Shift+P"));
    title.setCommandCenterAction(&command);
    title.setCommandCenterText(QStringLiteral("Canvas & Studio.bin"), {});
    window.resize(1240, 90);
    title.resize(window.width(), title.sizeHint().height());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *center = title.findChild<QAbstractButton *>("commandCenter");
    QVERIFY(center && center->isVisible());
    window.setAttribute(Qt::WA_KeyboardFocusChange, false);
    center->setAttribute(Qt::WA_UnderMouse, false);
    const auto rest = center->grab().toImage();
    center->setAttribute(Qt::WA_UnderMouse);
    const auto pointing = center->grab().toImage();
    center->setDown(true);
    const auto opened = center->grab().toImage();
    center->setDown(false);
    QCOMPARE(pointing.size(), rest.size());
    QCOMPARE(opened.size(), rest.size());
    QVERIFY(pointing != rest);
    QVERIFY(opened != pointing);
    QCOMPARE(center->grab().toImage(), pointing);
    if (const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
        !folder.isEmpty()) {
      const auto stem = folder + "/center-" + QTest::currentDataTag();
      QVERIFY(rest.save(stem + ".png"));
      QVERIFY(pointing.save(stem + "-hover.png"));
      QVERIFY(opened.save(stem + "-open.png"));
    }

    // A popup deactivates its window on some desktops. The open menu
    // should still identify itself against the dimmed titles beside it.
    QMenuBar bar;
    bar.setNativeMenuBar(false);
    auto *menu = bar.addMenu(QStringLiteral("&File"));
    menu->addAction(QStringLiteral("Open"));
    bar.resize(280, bar.sizeHint().height());
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));
    const auto item = bar.actionGeometry(menu->menuAction());
    QTest::mouseClick(&bar, Qt::LeftButton, {}, item.center());
    QTRY_VERIFY(menu->isVisible());
    const auto image = bar.grab().toImage();
    menu->close();
    const QPoint inset(item.left() + 4, item.center().y());
    QCOMPARE(image.pixelColor(inset * image.devicePixelRatio()), held);
  }

  void closeButtonKeepsTheGlyphClearWithoutAHotFill() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    for (const auto mode :
         {Theme::Mode::Light, Theme::Mode::Dark, Theme::Mode::HighContrastLight,
          Theme::Mode::HighContrastDark}) {
      theme.setMode(mode);
      theme.apply();
      const auto bar = theme.chrome("TitleBar");
      const auto hover = theme.chrome("WindowCloseHover");
      const auto down = theme.chrome("WindowClosePressed");
      const auto ink = theme.chrome("WindowCloseText");
      const bool normal =
          mode == Theme::Mode::Light || mode == Theme::Mode::Dark;
      QVERIFY(hover != down);
      for (const auto &fill : {hover, down}) {
        QVERIFY(contrast(ink, fill) >= (normal ? 4.5 : 7.0));
        if (normal) {
          // The cross, not a solid red tile, should stand out.
          QVERIFY(fill.red() > fill.green());
          QVERIFY(contrast(fill, bar) < 2.0);
        }
      }
      if (normal)
        QVERIFY(contrast(down, bar) > contrast(hover, bar));
    }
  }

  void dialogCaptionsMatchTheirCommands() {
    ActionRegistry actions;
    const auto check = [&](const QDialog &dialog, ActionId id) {
      const auto *action = actions.action(id);
      QVERIFY2(dialog.testAttribute(Qt::WA_SetWindowIcon),
               qPrintable(action->objectName()));
      QVERIFY(!dialog.windowIcon().isNull());
      QCOMPARE(dialog.windowIcon().pixmap(16).toImage(),
               action->icon().pixmap(16).toImage());
    };
    check(SoftwareUpdateDialog{}, ActionId::HelpCheckUpdates);
    check(ModelScanDialog(QString{}, nullptr), ActionId::OptionsModelScan);
    check(JVMRecoveryDialog(QString{}), ActionId::FileJVMRecovery);
    check(ScriptRecoveryDialog(QString{}), ActionId::FileLuaRecovery);
    check(ScriptRecoveryDialog(QString{}, nullptr, ScriptLanguage::Python),
          ActionId::FilePythonRecovery);
    Session session(QStringLiteral("unused-worker"));
    check(ExportDataDialog(session, 0, 0), ActionId::EditExportData);
    check(RewriteFunctionDialog(session, 0, nullptr),
          ActionId::EditPatchRewriteFunction);
    const InterpreterRecoveryDialog options({});
    QCOMPARE(options.windowIcon().pixmap(16).toImage(),
             icon(QStringLiteral("options")).pixmap(16).toImage());
  }

  void artifactPathKeepsItsOwnPicker_data() {
    QTest::addColumn<QString>("prefix");
    for (auto *name : {"lua", "python", "jvm"})
      QTest::newRow(name) << QString::fromLatin1(name);
  }

  void artifactPathKeepsItsOwnPicker() {
    QFETCH(QString, prefix);
    const bool jvm = prefix == "jvm";
    std::unique_ptr<QDialog> dialog;
    if (jvm)
      dialog = std::make_unique<JVMRecoveryDialog>(QString{});
    else
      dialog = std::make_unique<ScriptRecoveryDialog>(
          QString{}, nullptr,
          prefix == "python" ? ScriptLanguage::Python : ScriptLanguage::Lua);
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog.get()));
    auto *path = dialog->findChild<QLineEdit *>(prefix + "Path");
    QVERIFY(path);
    auto *browse = path->findChild<QToolButton *>();
    QVERIFY(browse && browse->isVisible() && !browse->icon().isNull());
    QVERIFY(!browse->accessibleName().isEmpty() &&
            !browse->toolTip().isEmpty());
    auto *results = dialog->findChild<QComboBox *>(
        prefix + (jvm ? "Results" : "Prototypes"));
    QVERIFY(results && !results->count() && !results->isVisible());
    // The first view gives the unused export row back to the editor.
    for (auto *suffix :
         {"Copy", jvm ? "ExportView" : "ExportSource", "ExportReport"}) {
      auto *action = dialog->findChild<QPushButton *>(prefix + suffix);
      QVERIFY(action && !action->isVisible() && !action->isEnabled());
    }
    if (prefix == "python") {
      auto *native = dialog->findChild<QPushButton *>("pythonNative");
      QVERIFY(native && !native->isVisible());
    }

    // The embedded button, not the window's primary action, owns Return.
    QVERIFY(QObject::disconnect(browse, &QToolButton::clicked, dialog.get(),
                                nullptr));
    QSignalSpy clicks(browse, &QToolButton::clicked);
    path->setFocus();
    QTest::keyClick(path, Qt::Key_Tab);
    QCOMPARE(dialog->focusWidget(), browse);
    QTest::keyClick(browse, Qt::Key_Return);
    QTest::keyClick(browse, Qt::Key_Enter, Qt::KeypadModifier);
    QCOMPARE(clicks.size(), 2);
    path->setEnabled(false);
    QVERIFY(!browse->isEnabled());
    auto *primary = dialog->findChild<QPushButton *>(
        prefix + (jvm ? "Inspect" : "Recover"));
    QVERIFY(primary);
    if (jvm) {
      QVERIFY(primary->property("mainAction").toBool());
      for (auto *button : dialog->findChildren<QPushButton *>())
        QVERIFY(!button->isDefault() && !button->autoDefault());
    } else {
      QVERIFY(primary->isDefault());
    }
  }

  void scriptArtifactMnemonicTargetsThePath() {
    for (auto language : {ScriptLanguage::Lua, ScriptLanguage::Python}) {
      ScriptRecoveryDialog dialog(QString{}, nullptr, language);
      auto *path = dialog.findChild<QLineEdit *>(
          language == ScriptLanguage::Lua ? "luaPath" : "pythonPath");
      QVERIFY(path);
      const auto labels = dialog.findChildren<QLabel *>();
      const auto artifact =
          std::find_if(labels.cbegin(), labels.cend(), [](const QLabel *label) {
            return label->text() == ScriptRecoveryDialog::tr("&Artifact");
          });
      QVERIFY(artifact != labels.cend());
      QCOMPARE((*artifact)->buddy(), path);
    }
  }

  void graphEmphasisSeparatesSelectionFromTheRoute_data() {
    addControlThemes();
  }

  void graphEmphasisSeparatesSelectionFromTheRoute() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode(mode));
    const auto canvas = theme.color(ColorRole::GraphBackground);
    const auto node = theme.color(ColorRole::GraphNodeBody);
    const auto outline = theme.color(ColorRole::GraphNodeBorderSelected);
    const auto route = theme.color(ColorRole::GraphEdgeHighlight);
    const auto chosen = theme.color(ColorRole::GraphEdgeSelected);
    QVERIFY(contrast(outline, canvas) >= 3.0);
    QVERIFY(contrast(outline, node) >= 3.0);
    QVERIFY(contrast(route, canvas) >= 3.0);
    QVERIFY(contrast(chosen, canvas) >= 3.0);
    QVERIFY(contrast(theme.color(ColorRole::GraphOverviewViewport), canvas) >=
            3.0);
    QVERIFY(route != chosen && route != outline);
    if (!theme.highContrast()) {
      // The frame locates the node. The path, not the perimeter, carries color.
      QVERIFY(outline.hsvSaturationF() < route.hsvSaturationF());
      QVERIFY(route.hsvSaturationF() < 0.9);
    }
  }

  void hoverFeedbackFollowsTheLastTarget_data() { addControlThemes(); }

  void hoverFeedbackFollowsTheLastTarget() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode(mode));
    QWidget owner;
    HoverFade hover(owner);
    QCOMPARE(hover.amount(), 0.0);
    hover.setActive(true);
    if (theme.highContrast())
      QCOMPARE(hover.amount(), 1.0);
    QTRY_COMPARE(hover.amount(), 1.0);
    hover.setActive(false);
    // Grabbing a fading divider must not wait for the next frame.
    hover.setActive(true, true);
    QCOMPARE(hover.amount(), 1.0);
    hover.setActive(false);
    if (theme.highContrast())
      QCOMPARE(hover.amount(), 0.0);
    QTRY_COMPARE(hover.amount(), 0.0);
  }

  void quickStartTextContrast_data() { addControlThemes(); }

  void quickStartTextContrast() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    theme.setMode(Theme::Mode(mode));
    const auto side = theme.chrome("QuickStartSide");
    const auto history = theme.chrome("QuickStartHistory");
    QVERIFY(history.isValid());
    QVERIFY(contrast(history, theme.chrome("Base")) >= 4.5);
    if (!theme.highContrast()) {
      // History is warm, but neither a folder nor a missing file.
      QVERIFY(history.red() > history.green() &&
              history.green() > history.blue());
      QVERIFY(history.hue() < theme.chrome("IconFolder").hue());
      QVERIFY(history.green() - history.blue() >
              theme.chrome("IconError").green() -
                  theme.chrome("IconError").blue());
      if (theme.dark())
        QVERIFY(luminance(over(theme.chrome("QuickStartPressed"), side)) <=
                luminance(over(theme.chrome("QuickStartActionHover"), side)));
    }
    QVERIFY(contrast(theme.chrome("QuickStartMetadataText"), side) >= 4.5);
    const auto selected = theme.chrome("QuickStartSelection");
    const auto detail = theme.chrome("QuickStartSelectionDetail");
    QVERIFY(detail.isValid());
    QVERIFY(contrast(detail, selected) >= 4.5);
    if (!theme.highContrast()) {
      // Only the file type, not both panels, should carry a hue.
      QVERIFY(selected.hsvSaturationF() < 0.10);
      QVERIFY(theme.chrome("QuickStartDefaultAction").hsvSaturationF() < 0.10);
    }
    const auto key = theme.chrome("QuickStartKeyText");
    QVERIFY(contrast(key, side) >= 4.5);
    // The Return target fills its existing keycap. Other keys show the
    // action through the middle, including during a press.
    const auto cap = theme.chrome("QuickStartKeyBorder");
    const auto ink =
        theme.highContrast() ? side : theme.chrome("QuickStartTitle");
    QVERIFY(contrast(ink, cap) >= 4.5);
    for (const char *role : {"QuickStartDefaultAction", "QuickStartActionHover",
                             "QuickStartPressed"}) {
      const auto face = over(theme.chrome(role), side);
      QVERIFY2(contrast(key, face) >= 4.5, role);
      QVERIFY2(contrast(history, face) >= 3.0, role);
      QVERIFY2(contrast(theme.chrome("QuickStartTitle"), face) >= 4.5, role);
      QVERIFY2(contrast(theme.chrome("QuickStartSecondaryText"), face) >= 4.5,
               role);
    }
  }

  void quickStartWrapsAtTheNextStep() {
    QuickStartDialog dialog([](QWidget *) { return QString(); });
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>("quickStartRecent");
    QVERIFY(list && !list->count());
    // Both sentences fit alone, but not as a single line. Compare the same
    // translated hint with and without an explicit break at the next step.
    const QString lead = QStringLiteral("The files you open appear here.");
    const QString next =
        QStringLiteral("Choose New, or drop a file on this window.");
    list->setAccessibleDescription(lead + u'\n' + next);
    const auto twoLines = list->viewport()->grab().toImage();
    list->setAccessibleDescription(lead + u' ' + next);
    QCOMPARE(list->viewport()->grab().toImage(), twoLines);
    list->setLayoutDirection(Qt::RightToLeft);
    QCOMPARE(list->viewport()->grab().toImage(), twoLines);
  }

  void quickStartHistoryFocus_data() { addThemeChoices(); }

  void quickStartHistoryFocus() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard([&theme, previous = theme.choice()] {
      QSettings().remove(settings::RecentFiles);
      theme.setChoice(previous);
    });
    theme.setChoice(Theme::Choice(choice));
    const QString sample = settings_.filePath("archive.bin");
    QVERIFY(QFile(sample).open(QIODevice::WriteOnly));
    QSettings().setValue(
        settings::RecentFiles,
        QStringList{sample, settings_.filePath("missing.bin")});
    QuickStartDialog dialog([](QWidget *) { return QString(); });
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>("quickStartRecent");
    auto *pick = dialog.findChild<QToolButton *>("quickStartChooseFile");
    auto *startup = dialog.findChild<QCheckBox *>("quickStartAtStartup");
    QVERIFY(list && pick && startup);
    QVERIFY(!pick->isVisible());
    const auto actions = dialog.findChildren<QPushButton *>("quickStartAction");
    QCOMPARE(actions.size(), 3);
    auto *previous = actions.last();
    QVERIFY(previous->isDefault());
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      QVERIFY(dialog.grab().save(captures + "/quick-start-history-" +
                                 QTest::currentDataTag() + ".png"));
      QVERIFY(previous->parentWidget()
                  ->grab(previous->geometry())
                  .save(captures + "/previous-" + QTest::currentDataTag() +
                        ".png"));
    }
    list->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(list->hasFocus());
    const auto initial = list->geometry();
    QTest::keyClick(list, Qt::Key_Down);
    QTRY_VERIFY(pick->isVisible());
    QCOMPARE(list->currentRow(), 1);
    QCOMPARE(list->geometry(), initial);
    qreal weakest = 21;
    for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      if (direction == Qt::RightToLeft) {
        dialog.setLayoutDirection(direction);
        dialog.resize(dialog.minimumSize());
        QCoreApplication::processEvents();
      }
      QVERIFY(startup->isVisible());
      QVERIFY(startup->parentWidget()->rect().contains(startup->geometry()));
      const auto row = list->visualItemRect(list->currentItem());
      dialog.setAttribute(Qt::WA_KeyboardFocusChange, false);
      const auto plain = list->viewport()->grab(row).toImage();
      dialog.setAttribute(Qt::WA_KeyboardFocusChange);
      const auto focused = list->viewport()->grab(row).toImage();
      if (!captures.isEmpty()) {
        const auto stem = dialog.isRightToLeft() ? "/recent-rtl-" : "/recent-";
        QVERIFY(dialog.grab().save(captures + stem + QTest::currentDataTag() +
                                   ".png"));
      }
      // Compare only the keyboard cue against the selected face it covers,
      // not against the unselected background outside the row.
      qreal edge = 1;
      const int y = focused.height() / 2;
      for (int x = 0; x < qRound(8 * focused.devicePixelRatio()); ++x)
        edge = std::max(
            edge, contrast(focused.pixelColor(x, y), plain.pixelColor(x, y)));
      weakest = std::min(weakest, edge);
    }
    QVERIFY2(weakest >= 3.0, qPrintable(QString::number(weakest)));
  }

  void quickStartKeepsReturnDistinctFromHover_data() { addThemeChoices(); }

  void quickStartKeepsReturnDistinctFromHover() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    bool picked = false;
    QuickStartDialog dialog([&](QWidget *) {
      picked = true;
      return QString();
    });
    dialog.show();
    QCoreApplication::processEvents();
    const auto actions = dialog.findChildren<QPushButton *>("quickStartAction");
    QCOMPARE(actions.size(), 3);
    auto *start = actions[0];
    auto *go = actions[1];
    QVERIFY(start->isDefault() && !go->isDefault() && !actions[2]->isEnabled());
    const QPoint center = go->rect().center();
    QEnterEvent enter(center, go->mapTo(&dialog, center),
                      go->mapToGlobal(center));
    QCoreApplication::sendEvent(go, &enter);
    const auto pixel = [](QPushButton *button, int inset) {
      // Composite the translucent row over the actual side pane.
      const QImage image =
          button->parentWidget()->grab(button->geometry()).toImage();
      const int x = static_cast<int>(inset * image.devicePixelRatio());
      return image.pixelColor(button->isRightToLeft() ? image.width() - 1 - x
                                                      : x,
                              image.height() / 2);
    };
    const auto side = theme.chrome("QuickStartSide");
    const auto hover = over(theme.chrome("QuickStartActionHover"), side);
    QTRY_VERIFY(withinTolerance(pixel(go, 10), hover, 1));
    if (theme.highContrast())
      QCOMPARE(pixel(go, 0), theme.chrome("ButtonHoverBorder"));
    else
      QCOMPARE(pixel(go, 0), pixel(go, 10));
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      QVERIFY(dialog.grab().save(captures + "/quick-start-" +
                                 QTest::currentDataTag() + ".png"));
    }
    // Leave both leading margins clear. Return fills just the existing
    // shortcut key, even when high contrast gives both faces the same tint.
    constexpr int padding =
        ::neverd::limits::gui_config::kQuickStartDialogActionPadding;
    const auto face = over(theme.chrome("QuickStartDefaultAction"), side);
    const int insideKey = start->width() - padding - 4;
    for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      dialog.setLayoutDirection(direction);
      QVERIFY(withinTolerance(pixel(start, padding / 2), face, 1));
      QVERIFY(withinTolerance(pixel(go, padding / 2), hover, 1));
      QCOMPARE(pixel(actions[2], padding / 2), side);
      QCOMPARE(pixel(start, insideKey), theme.chrome("QuickStartKeyBorder"));
      QVERIFY(withinTolerance(pixel(go, insideKey), hover, 1));
    }
    go->setDown(true);
    QVERIFY(withinTolerance(pixel(go, 10),
                            over(theme.chrome("QuickStartPressed"), side), 1));
    go->setDown(false);
    QTest::keyClick(&dialog, Qt::Key_Return);
    QVERIFY(picked);
  }

  void dialogTitlesUseSpareSpaceForTheCommand_data() { addControlThemes(); }

  void dialogTitlesUseSpareSpaceForTheCommand() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, choice = theme.choice()] { theme.setChoice(choice); });
    theme.setMode(Theme::Mode(mode));
    theme.apply();
    QWidget window;
    window.setWindowTitle(QStringLiteral("Jump"));
    TitleBar bar(window);
    bar.resize(420, bar.sizeHint().height());
    const auto caption = [&](const QIcon &mark) {
      window.setWindowIcon(mark);
      return bar.grab().toImage();
    };
    for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      window.setLayoutDirection(direction);
      window.setWindowTitle(QStringLiteral("Jump"));
      const auto plain = caption({});
      QCOMPARE(caption(icon("app")), plain);
      QVERIFY(caption(icon("jump")) != plain);
      // A long translation gets the same room as a title without a glyph.
      window.setWindowTitle(QString(150, QLatin1Char('W')));
      const auto longTitle = caption({});
      QCOMPARE(caption(icon("jump")), longTitle);
    }
  }

  void dialogsUseOwnedChrome_data() {
    QTest::addColumn<QString>("kind");
    QTest::addColumn<bool>("dark");
    for (const char *kind :
         {"dialog", "file", "font", "color", "message", "input", "quick-start"})
      for (const bool dark : {false, true})
        QTest::newRow(
            qPrintable(QString::fromLatin1(kind) + (dark ? "-dark" : "-light")))
            << QString::fromLatin1(kind) << dark;
  }

  void dialogsUseOwnedChrome() {
    QFETCH(QString, kind);
    QFETCH(bool, dark);
    Theme::instance().setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Theme::instance().apply();
    std::unique_ptr<QDialog> dialog;
    if (kind == "file")
      dialog =
          std::make_unique<QFileDialog>(nullptr, "Open file", settings_.path());
    else if (kind == "font") {
      dialog = std::make_unique<QFontDialog>(Theme::defaultCodeFont());
      static_cast<QFontDialog *>(dialog.get())
          ->setOption(QFontDialog::MonospacedFonts);
    } else if (kind == "color")
      dialog = std::make_unique<QColorDialog>();
    else if (kind == "message")
      dialog = std::make_unique<QMessageBox>(QMessageBox::Information,
                                             "Analysis", "Analysis complete.");
    else if (kind == "input")
      dialog = std::make_unique<QInputDialog>();
    else if (kind == "quick-start")
      dialog = std::make_unique<QuickStartDialog>(
          [](QWidget *) { return QString(); });
    else
      dialog = std::make_unique<QDialog>();
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog.get()));
    QVERIFY(dialog->windowFlags() & Qt::FramelessWindowHint);
    QVERIFY(dialog->windowFlags() & Qt::NoDropShadowWindowHint);
    QVERIFY(!dialog->testAttribute(Qt::WA_DontShowOnScreen));
    auto *bar = dialog->findChild<TitleBar *>(Qt::FindDirectChildrenOnly);
    QVERIFY(bar && bar->isVisible());
    auto *close = bar->findChild<QAbstractButton *>("closeButton");
    QVERIFY(close && close->isVisible());
    QCOMPARE(close->size(), QSize(36, 36));
    QCOMPARE(dialog->windowHandle()->frameMargins(), QMargins());
    QVERIFY(QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs));
    QCOMPARE(
        dialog->palette().color(QPalette::Window),
        Theme::instance().chrome(kind == "quick-start" ? "Base" : "Window"));
    if (kind == "quick-start") {
      auto *minimize = bar->findChild<QAbstractButton *>("minimizeButton");
      QVERIFY(minimize && minimize->isVisible());
      const QSize normal = dialog->size();
      QTest::mouseClick(minimize, Qt::LeftButton);
      QTRY_VERIFY(dialog->isMinimized());
      dialog->showNormal();
      QTRY_VERIFY(!dialog->isMinimized());
      QCOMPARE(dialog->size(), normal);
    }
    if (auto *fonts = qobject_cast<QFontDialog *>(dialog.get()))
      QCOMPARE(fonts->currentFont().family(),
               Theme::defaultCodeFont().family());
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(dialog->grab().save(captures + '/' + QTest::currentDataTag() +
                                  ".png"));
    }
    QTest::mouseClick(close, Qt::LeftButton);
    QTRY_VERIFY(!dialog->isVisible());
  }

  // The same on Wayland, where no test can read the desktop back: the
  // shadow composites only if the dialog's surface has an alpha channel, and
  // QtWayland settles that as the native window is made, which Qt does
  // before the dialog is polished and its frame comes.
  void framedDialogSurfaceHasAnAlphaChannel_data() {
    QTest::addColumn<QString>("kind");
    for (const char *kind :
         {"dialog", "early-native", "quick-start", "early-native-quick-start"})
      QTest::newRow(kind) << QString::fromLatin1(kind);
  }

  void framedDialogSurfaceHasAnAlphaChannel() {
    if (!QGuiApplication::platformName().startsWith(QLatin1String("wayland")))
      QSKIP("Checks the format QtWayland settles when a surface is made.");
    QFETCH(QString, kind);
    std::unique_ptr<QDialog> dialog;
    if (kind.endsWith(QLatin1String("quick-start")))
      dialog = std::make_unique<QuickStartDialog>(
          [](QWidget *) { return QString(); }, nullptr);
    else {
      dialog = std::make_unique<QDialog>();
      dialog->resize(320, 240);
    }
    if (kind.startsWith(QLatin1String("early-native")))
      dialog->winId();
    dialog->show();
    QVERIFY(QTest::qWaitForWindowExposed(dialog.get()));
    QVERIFY(dialog->windowFlags() & Qt::FramelessWindowHint);
    QVERIFY(dialog->windowHandle()->format().hasAlpha());
  }

  void windowShadowCompositesWithDesktop_data() {
    QTest::addColumn<QString>("kind");
    QTest::addColumn<bool>("modal");
    for (const char *kind :
         {"dialog", "early-native", "quick-start", "early-native-quick-start"})
      for (const bool modal : {false, true})
        QTest::newRow(
            qPrintable(QString::fromLatin1(kind) + (modal ? "-exec" : "-show")))
            << QString::fromLatin1(kind) << modal;
  }

  void windowShadowCompositesWithDesktop() {
    if (QGuiApplication::platformName() != QLatin1String("windows"))
      QSKIP("Checks Windows desktop composition, not a widget-only capture");
    QFETCH(QString, kind);
    QFETCH(bool, modal);
    class Backdrop final : public QWidget {
      void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(64, 192, 128));
      }
    } backdrop;
    backdrop.resize(1000, 720);
    backdrop.move(backdrop.screen()->availableGeometry().topLeft() +
                  QPoint(40, 40));
    backdrop.show();
    QVERIFY(QTest::qWaitForWindowExposed(&backdrop));
    std::unique_ptr<QDialog> dialog;
    if (kind.endsWith(QLatin1String("quick-start")))
      dialog = std::make_unique<QuickStartDialog>(
          [](QWidget *) { return QString(); }, modal ? nullptr : &backdrop);
    else {
      dialog = std::make_unique<QDialog>(&backdrop);
      dialog->resize(320, 240);
    }
    if (kind.startsWith(QLatin1String("early-native")))
      dialog->winId();
    dialog->move(backdrop.mapToGlobal(QPoint(40, 40)));
    const auto capture = [&] {
      const QPoint origin = dialog->mapToGlobal(QPoint());
      return dialog->screen()
          ->grabWindow(0, origin.x(), origin.y(), dialog->width(),
                       dialog->height())
          .toImage();
    };
    const auto check = [&] {
      QVERIFY(QTest::qWaitForWindowExposed(dialog.get()));
      // A hidden native window can still report its previous screen position.
      // Check placement only after showing it, before sampling the shadow.
      QVERIFY(backdrop.rect().contains(
          backdrop.mapFromGlobal(dialog->mapToGlobal(QPoint()))));
#ifdef Q_OS_WIN
      // A native sizing border must not inset our frameless client area.
      // Otherwise fractional-scale screen mapping samples an inner shadow
      // pixel even though the backing store paints at the window origin.
      const auto handle = reinterpret_cast<HWND>(dialog->winId());
      RECT frame{}, client{};
      POINT origin{};
      QVERIFY(GetWindowRect(handle, &frame));
      QVERIFY(GetClientRect(handle, &client));
      QVERIFY(ClientToScreen(handle, &origin));
      QCOMPARE(origin.x, frame.left);
      QCOMPARE(origin.y, frame.top);
      QCOMPARE(client.right - client.left, frame.right - frame.left);
      QCOMPARE(client.bottom - client.top, frame.bottom - frame.top);
#endif
      const QImage painted = dialog->grab().toImage();
      QVERIFY(painted.pixelColor(0, 0).alpha() <
              painted.pixelColor(painted.width() / 2, painted.height() / 2)
                  .alpha());
      QImage composite(1, 1, QImage::Format_ARGB32_Premultiplied);
      composite.fill(QColor(64, 192, 128));
      {
        QPainter painter(&composite);
        painter.drawImage(QPoint(), painted, QRect(0, 0, 1, 1));
      }
      QTRY_COMPARE(capture().pixelColor(0, 0), composite.pixelColor(0, 0));
      const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        QVERIFY(capture().save(captures + '/' + QTest::currentDataTag() +
                               "-desktop.png"));
      }
    };
    if (modal) {
      QTimer::singleShot(0, dialog.get(), [&] {
        const auto close = qScopeGuard([&] { dialog->reject(); });
        check();
      });
      dialog->exec();
    } else {
      dialog->show();
      check();
    }
  }

  void desktopThemeCannotSupplyColorsOrClearIcon() {
    const auto previous = Theme::instance().mode();
    const auto oldName = QIcon::themeName();
    const auto oldPaths = QIcon::themeSearchPaths();
    const auto restore = qScopeGuard([&] {
      QIcon::setThemeName(oldName);
      QIcon::setThemeSearchPaths(oldPaths);
      Theme::instance().setMode(previous);
      Theme::instance().apply();
    });
    QTemporaryDir icons;
    QVERIFY(icons.isValid());
    QDir().mkpath(icons.filePath("test/16x16/actions"));
    QFile index(icons.filePath("test/index.theme"));
    QVERIFY(index.open(QIODevice::WriteOnly));
    index.write("[Icon Theme]\nName=test\nDirectories=16x16/actions\n"
                "[16x16/actions]\nSize=16\nType=Fixed\nContext=Actions\n");
    index.close();
    for (const auto *name : {"edit-clear", "edit-clear-locationbar-rtl"}) {
      QFile file(
          icons.filePath(QString("test/16x16/actions/%1.svg").arg(name)));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" "
                 "height=\"16\">"
                 "<rect width=\"16\" height=\"16\" fill=\"#ff00ff\"/></svg>");
    }
    QIcon::setThemeSearchPaths({icons.path()});
    QIcon::setThemeName("test");
    QVERIFY(QIcon::hasThemeIcon("edit-clear"));
    for (const auto mode : {Theme::Mode::Dark, Theme::Mode::Light}) {
      Theme::instance().setMode(mode);
      Theme::instance().apply();
      const QPalette expected = QApplication::palette();
      QPalette injected;
      for (int role = 0; role < QPalette::NColorRoles; ++role)
        if (role != QPalette::NoRole)
          injected.setColor(QPalette::ColorRole(role), Qt::magenta);
      QApplication::setPalette(injected);
      QApplication::setFont(QFont("monospace", 24));
      Theme::instance().apply();
      for (int role = 0; role < QPalette::NColorRoles; ++role)
        if (role != QPalette::NoRole)
          for (const auto group :
               {QPalette::Active, QPalette::Inactive, QPalette::Disabled})
            QCOMPARE(
                QApplication::palette().color(group, QPalette::ColorRole(role)),
                expected.color(group, QPalette::ColorRole(role)));
      QCOMPARE(QFontInfo(QApplication::font()).family(), QString("Noto Sans"));
      QLineEdit edit("clear this");
      edit.setClearButtonEnabled(true);
      edit.show();
      QVERIFY(QTest::qWaitForWindowExposed(&edit));
      auto *clear = edit.findChild<QToolButton *>();
      QVERIFY(clear && clear->isVisible());
      const auto image = clear->icon().pixmap(16, 16).toImage();
      QVERIFY(!image.isNull());
      for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
          QVERIFY(image.pixelColor(x, y) != QColor(Qt::magenta));
      QTest::mouseClick(clear, Qt::LeftButton);
      QVERIFY(edit.text().isEmpty());
    }
  }

  void quickFilterLeavesTheLeadingEdgeForSearchAndTheTrailingEdgeForClear() {
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Functions);
    list.resize(380, 240);
    list.show();
    list.focusFilter();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    auto *edit = list.findChild<QLineEdit *>("chooserFilter");
    QVERIFY(edit && edit->isVisible());
    for (auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      list.setLayoutDirection(direction);
      const bool rtl = edit->isRightToLeft();
      const auto margins = edit->textMargins();
      const int leading = rtl ? margins.right() : margins.left();
      QVERIFY(leading >= ::neverd::limits::gui_config::kTitleBarLensSize);
      QCOMPARE(rtl ? margins.left() : margins.right(), 0);
      edit->setText("example");
      auto *clear = edit->findChild<QToolButton *>();
      QTRY_VERIFY(clear && clear->isVisible());
      QCOMPARE(clear->geometry().center().x() < edit->width() / 2, rtl);
      // The lens is part of the editor, not a tool button or a dead spot.
      const QPoint lens(rtl ? edit->width() - leading / 2 : leading / 2,
                        edit->height() / 2);
      QVERIFY(!edit->childAt(lens));
      QTest::mouseClick(edit, Qt::LeftButton, {}, lens);
      QCOMPARE(edit->text(), QStringLiteral("example"));
      QTest::mouseClick(clear, Qt::LeftButton);
      QVERIFY(edit->text().isEmpty());
      // A Latin hint in an RTL window (and the reverse) belongs next to
      // the lens, not under the trailing button while it fades out.
      for (const auto script : {Qt::LeftToRight, Qt::RightToLeft})
        QVERIFY(QStyle::visualAlignment(script, edit->alignment())
                    .testFlag(rtl ? Qt::AlignRight : Qt::AlignLeft));
    }
  }

  void menusAndButtonOrderAreOwned() {
    Theme::instance().apply();
    QMenuBar bar;
    bar.addMenu("File");
    bar.ensurePolished();
    QVERIFY(!bar.isNativeMenuBar());
    QCOMPARE(bar.style()->styleHint(QStyle::SH_DialogButtonLayout),
             int(QDialogButtonBox::GnomeLayout));
    QMenu menu;
    menu.addAction("Open");
    menu.ensurePolished();
    QVERIFY(menu.windowFlags() & Qt::NoDropShadowWindowHint);
  }

  void menusKeepActionIconsWithPlatformDefaults() {
    const QDir icons(QStringLiteral(":/neverd/icons"));
    for (const auto &name : icons.entryList({"*.svg"}, QDir::Files)) {
      const QSvgRenderer renderer(icons.filePath(name));
      QVERIFY2(renderer.isValid(), qPrintable(name));
    }
    // The macOS platform enables this after QApplication is constructed.
    QCoreApplication::setAttribute(Qt::AA_DontShowIconsInMenus, true);
    Theme::instance().apply();
    QVERIFY(!QCoreApplication::testAttribute(Qt::AA_DontShowIconsInMenus));
    ActionRegistry registry;
    for (auto *action : registry.allActions()) {
      QVERIFY2(!action->icon().pixmap(16, 16).isNull(),
               qPrintable(action->objectName()));
      QVERIFY2(action->isIconVisibleInMenu(), qPrintable(action->objectName()));
    }
    Session session(QStringLiteral("unused-worker"));
    OutputWindow output(session);
    const std::unique_ptr<QMenu> context(output.createLogMenu());
    for (auto *action : context->actions()) {
      if (action->isSeparator())
        continue;
      QVERIFY(!action->icon().pixmap(16, 16).isNull());
      QVERIFY(action->isIconVisibleInMenu());
    }
  }

  void workbenchMenuHierarchy_data() { addThemeChoices(); }
  void workbenchMenuHierarchy() {
    QFETCH(int, choice);
    // Use the same optional workbench catalog as the compact chat captures.
    QTranslator workbench;
    const auto translation = qEnvironmentVariable("NEVERD_REVIEW_TRANSLATION");
    if (!translation.isEmpty()) {
      QVERIFY(workbench.load(translation));
      QVERIFY(qApp->installTranslator(&workbench));
    }
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard([&theme, previous = theme.choice()] {
      theme.setChoice(previous);
      theme.apply();
    });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    Session session(QStringLiteral("unused-worker"));
    ActionRegistry registry;
    QMenuBar bar;
    bar.setNativeMenuBar(false);
    registry.buildMenus(&bar, [](QMenu *, const QString &) {});
    // Follow a symbol from the edit command to its view or dialog heading.
    const auto glyph = [&](ActionId id) { return registry.action(id)->icon(); };
    QCOMPARE(glyph(ActionId::EditDefineString).cacheKey(),
             glyph(ActionId::ViewStrings).cacheKey());
    QCOMPARE(glyph(ActionId::EditMakeAlignment).cacheKey(),
             icon("jump_segment").cacheKey());
    QCOMPARE(glyph(ActionId::EditOperandEnum).cacheKey(),
             icon("type_enum").cacheKey());
    // Opposite operations must remain distinct even without color.
    const auto mask = [&](ActionId id) {
      return glyph(id).pixmap(16, 16).toImage().convertToFormat(
          QImage::Format_Alpha8);
    };
    QVERIFY(mask(ActionId::EditSplitVariable) !=
            mask(ActionId::EditUnsplitVariable));
    QVERIFY(mask(ActionId::EditMapVariable) !=
            mask(ActionId::EditUnmapVariable));
    QVERIFY(mask(ActionId::EditCallType) != mask(ActionId::EditResetCallTypes));
    QVERIFY(mask(ActionId::EditStackFrame) != mask(ActionId::EditStackPointer));
    // The Plugins menu is built by its owner, outside Menus.def.
    AnalysisPlugins plugins(session, registry);
    bar.insertMenu(registry.menu("Help")->menuAction(), plugins.menu());
    QList<QMenu *> menus;
    for (auto *action : bar.actions())
      menus.append(action->menu());
    QCOMPARE(menus.size(), 9);
    menus << registry.menu("OpenSubviews") << registry.menu("Analysis");
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty())
      QVERIFY(QDir().mkpath(captures));
    for (auto *menu : menus) {
      QVERIFY(menu);
      QList<QAction *> commands;
      for (auto *action : menu->actions()) {
        if (action->isSeparator() || !action->isVisible())
          continue;
        QVERIFY2(action->isIconVisibleInMenu() && !action->icon().isNull(),
                 qPrintable(action->text()));
        if (!action->menu() && action->isEnabled())
          commands.append(action);
      }
      QVERIFY2(commands.size() >= 2, qPrintable(menu->title()));
      menu->popup(QPoint(16, 16));
      QTRY_VERIFY(menu->isVisible());
      menu->setActiveAction(nullptr);
      const auto idle = menu->grab().toImage();
      const auto row = menu->actionGeometry(commands[1]);
      QVERIFY(row.isValid());
      menu->setActiveAction(commands[0]);
      QTest::keyClick(menu, Qt::Key_Down);
      QCOMPARE(menu->activeAction(), commands[1]);
      commands[0]->setEnabled(false);
      const auto active = menu->grab().toImage();
      QCOMPARE(menu->actionGeometry(commands[1]), row);
      const auto dpr = idle.devicePixelRatio();
      const QRect selected(row.topLeft() * dpr, row.size() * dpr);
      QVERIFY2(idle.copy(selected) != active.copy(selected),
               qPrintable(commands[1]->text()));
      if (!captures.isEmpty()) {
        const auto file = captures + "/menubar-" + QTest::currentDataTag() +
                          "-" + menu->objectName();
        QVERIFY(idle.save(file + ".png"));
        QVERIFY(active.save(file + "-active.png"));
      }
      QTest::keyClick(menu, Qt::Key_Escape);
      QTRY_VERIFY(!menu->isVisible());
      commands[0]->setEnabled(true);
    }
  }

  void copyLogSelectionKeepsTheDraft() {
    Session session(QStringLiteral("unused-worker"));
    OutputWindow output(session);
    auto *line = output.findChild<QLineEdit *>("outputCommand");
    auto *log = output.findChild<QPlainTextEdit *>("outputLog");
    auto *copy = output.findChild<QToolButton *>("outputCopyButton");
    auto *clear = output.findChild<QToolButton *>("outputClearButton");
    QVERIFY(line && log && copy && clear);
    output.resize(600, 170);
    output.show();
    QVERIFY(QTest::qWaitForWindowExposed(&output));
    const auto draft = QStringLiteral("24 + 36");
    line->setText(draft);
    output.append("one");
    output.append("two");
    output.append("three");
    QVERIFY(!copy->isEnabled());
    auto selection = log->textCursor();
    selection.setPosition(7);
    selection.setPosition(0, QTextCursor::KeepAnchor);
    log->setTextCursor(selection);
    QVERIFY(copy->isEnabled());
    line->setFocus();
    const auto idle = copy->icon().cacheKey();
    QTest::mouseClick(copy, Qt::LeftButton);
    QCOMPARE(output.focusWidget(), line);
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("one\ntwo"));
    QCOMPARE(copy->icon().cacheKey(), icon("copied").cacheKey());
    log->selectAll();
    QCOMPARE(copy->icon().cacheKey(), idle);
    copy->setFocus(Qt::TabFocusReason);
    QTest::keyClick(copy, Qt::Key_Return);
    QCOMPARE(QGuiApplication::clipboard()->text(), log->toPlainText());
    clear->click();
    QVERIFY(!copy->isEnabled());
    QCOMPARE(copy->icon().cacheKey(), idle);
    QCOMPARE(line->text(), draft);
  }

  void outputHistoryIsOnlyAPreview_data() { addThemeChoices(); }
  void outputHistoryIsOnlyAPreview() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto key = QStringLiteral("output/history");
    const auto saved = QSettings().value(key);
    const auto restore = qScopeGuard([&, previous = theme.choice()] {
      theme.setChoice(previous);
      if (saved.isValid())
        QSettings().setValue(key, saved);
      else
        QSettings().remove(key);
    });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    QSettings().remove(key);
    Session session(QStringLiteral("unused-worker"));
    OutputWindow output(session);
    auto *line = output.findChild<QLineEdit *>("outputCommand");
    auto *log = output.findChild<QPlainTextEdit *>("outputLog");
    auto *help = output.findChild<QToolButton *>("outputHelp");
    auto *clear = output.findChild<QToolButton *>("outputClearButton");
    QVERIFY(line && log && help && clear);
    output.resize(640, 150);
    output.show();
    QVERIFY(QTest::qWaitForWindowExposed(&output));
    line->setFocus();
    const auto draft = QStringLiteral("24 + 36");
    line->setText(draft);
    QTest::keyClick(line, Qt::Key_Up);
    QCOMPARE(line->text(), draft);
    // Pick up commands submitted elsewhere after the pane opened.
    const QStringList history{"help", "32 * 8", "128 + 14"};
    QSettings().setValue(key, history);
    for (auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      output.setLayoutDirection(direction);
      QTest::keyClick(line, Qt::Key_Down);
      QCOMPARE(line->text(), draft);
      QTest::keyClick(line, Qt::Key_Up, Qt::ShiftModifier);
      QCOMPARE(line->text(), draft);
      line->setSelection(7, -2);
      const auto size = line->size();
      QTest::keyClick(line, Qt::Key_Up);
      QCOMPARE(line->text(), history.back());
      QTest::keyClick(line, Qt::Key_Up);
      QCOMPARE(line->text(), history.at(1));
      const auto margins = line->textMargins();
      QCOMPARE(margins.left() > 0, direction == Qt::RightToLeft);
      QCOMPARE(margins.right() > 0, direction == Qt::LeftToRight);
      QCOMPARE(line->size(), size);
      QVERIFY(log->document()->isEmpty());
      QTest::keyClick(line, Qt::Key_Down);
      QTest::keyClick(line, Qt::Key_Down);
      QCOMPARE(line->text(), draft);
      QCOMPARE(line->selectedText(), QStringLiteral("36"));
      QCOMPARE(line->cursorPosition(), 5);
      QVERIFY(line->textMargins().isNull());

      line->setCursorPosition(2);
      QTest::keyClick(line, Qt::Key_Up);
      QTest::mouseClick(help, Qt::LeftButton);
      QVERIFY(!log->document()->isEmpty());
      QTest::mouseClick(clear, Qt::LeftButton);
      QCOMPARE(output.focusWidget(), line);
      QCOMPARE(line->text(), history.back());
      QTest::keyClick(line, Qt::Key_Escape);
      QCOMPARE(line->text(), draft);
      QCOMPARE(line->cursorPosition(), 2);
      QVERIFY(!line->hasSelectedText());
      QCOMPARE(QSettings().value(key).toStringList(), history);
    }
    QTest::keyClick(line, Qt::Key_Up);
    output.resize(180, 150);
    QTRY_COMPARE(help->toolButtonStyle(), Qt::ToolButtonIconOnly);
    QTRY_VERIFY(line->width() > help->width() * 2);
    QVERIFY(!help->accessibleName().isEmpty());
    QTRY_VERIFY(line->textMargins().isNull());
    QCOMPARE(line->text(), history.back());
    QCOMPARE(line->toolTip(), QStringLiteral("3/3"));
    QCOMPARE(line->accessibleDescription(), line->toolTip());
    output.resize(640, 150);
    QTRY_COMPARE(help->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
    QTRY_VERIFY(!line->textMargins().isNull());
    QTest::keyClick(line, Qt::Key_Up);
    QVERIFY(line->toolTip().isEmpty());
    QCOMPARE(line->accessibleDescription(), QStringLiteral("2/3"));
    QTest::keyClick(line, Qt::Key_Up);
    QCOMPARE(line->text(), history.front());
    QTest::keyClick(line, Qt::Key_Return);
    QVERIFY(line->text().isEmpty() && line->textMargins().isNull());
    QVERIFY(line->accessibleDescription().isEmpty());
    QVERIFY(log->toPlainText().startsWith("> help"));
    QCOMPARE(QSettings().value(key).toStringList().back(), history.front());

    output.setLayoutDirection(Qt::LeftToRight);
    QTRY_VERIFY(help->x() < line->x() && line->x() < clear->x());
    QTest::keyClick(line, Qt::Key_Up);
    auto inLog = log->textCursor();
    inLog.movePosition(QTextCursor::Start);
    inLog.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    log->setTextCursor(inLog);
    auto *copy = output.findChild<QToolButton *>("outputCopyButton");
    QVERIFY(copy && copy->isEnabled());
    QTest::mouseClick(copy, Qt::LeftButton);
    QCOMPARE(line->text(), history.front());
    QCOMPARE(line->accessibleDescription(), QStringLiteral("3/3"));
    QCOMPARE(QGuiApplication::clipboard()->text(), inLog.selectedText());
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      QVERIFY(output.grab().save(captures + "/output-history-" +
                                 QTest::currentDataTag() + ".png"));
    }
  }

  void outputMarkersFollowTheLog_data() {
    QTest::addColumn<int>("mode");
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight})
      QTest::newRow(qPrintable(QString::number(int(mode)))) << int(mode);
  }

  void outputMarkersFollowTheLog() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restore = qScopeGuard([&] { theme.setMode(previous); });
    theme.setMode(Theme::Mode(mode));
    theme.apply();
    for (const auto *role : {"RowIconNavigation", "IconWarning", "IconError"})
      QVERIFY2(contrast(theme.chrome(role), theme.chrome("Base")) >= 4.5, role);

    Session session(QStringLiteral("unused-worker"));
    OutputWindow output(session);
    output.resize(520, 220);
    output.show();
    QVERIFY(QTest::qWaitForWindowExposed(&output));
    auto *log = output.findChild<QPlainTextEdit *>();
    auto *gutter = output.findChild<QWidget *>("outputMarkers");
    QVERIFY(log && gutter);
    output.append(QStringLiteral("note"));
    output.append(QStringLiteral("warning\ncontinued"), 1);
    output.append(QString(300, 'x'), 2);
    QTRY_VERIFY(log->horizontalScrollBar()->isVisible());
    const auto markers = gutter->grab().toImage();
    // Two separate bands of ink: no marks beside notes or continuations.
    int bands = 0;
    bool inside = false;
    for (int y = 0; y < markers.height(); ++y) {
      bool ink = false;
      for (int x = 0; x < markers.width(); ++x)
        if (contrast(markers.pixelColor(x, y), markers.pixelColor(0, 0)) >= 1.5)
          ink = true;
      if (ink && !inside)
        ++bands;
      inside = ink;
    }
    QCOMPARE(bands, 2);
    log->horizontalScrollBar()->setValue(log->horizontalScrollBar()->maximum());
    QCOMPARE(gutter->grab().toImage(), markers);

    log->clear();
    output.append(QStringLiteral("warning"), 1);
    output.setLayoutDirection(Qt::RightToLeft);
    QTRY_VERIFY(gutter->geometry().left() >
                log->viewport()->geometry().right());
    QVERIFY(log->rect().contains(gutter->geometry()));
    // Keep even a left-to-right diagnostic beside its marker in an RTL UI.
    const auto start = [&] {
      return log->cursorRect(QTextCursor(log->document())).left();
    };
    QTRY_VERIFY(start() > log->viewport()->width() / 2);
    output.setLayoutDirection(Qt::LeftToRight);
    QTRY_VERIFY(start() < log->viewport()->width() / 2);
    QCOMPARE(log->toPlainText(), QStringLiteral("warning"));

    log->clear();
    output.append(QStringLiteral("Project: Reading notes"));
    output.append(QStringLiteral("There are unsaved changes."), 1);
    output.append(
        QStringLiteral("Could not save the project.\nThe folder is read-only."),
        2);
    QTextCursor end(log->document());
    end.movePosition(QTextCursor::End);
    QCOMPARE(end.charFormat().foreground().color(), theme.chrome("IconError"));

    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(output.grab().save(captures + "/output-" +
                                 QTest::currentDataTag() + ".png"));
    }

    // A paragraph of diagnostics should be quieter than a destructive
    // command, but the two contrast modes retain the full severity cue.
    const QColor error = theme.chrome("IconError");
    const QColor action = theme.chrome("IconAnalysis");
    if (theme.highContrast())
      QCOMPARE(error, action);
    else
      QVERIFY(error.saturation() < action.saturation());
    QVERIFY(error.red() > error.green() && error.red() > error.blue());
  }

  void menuColumnsStayTogether_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
  }

  void menuColumnsStayTogether() {
    QFETCH(bool, dark);
    Theme::instance().setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Theme::instance().apply();
    QMenu menu;
    menu.ensurePolished();
    QStyleOption option;
    option.initFrom(&menu);
    const int iconExtent =
        menu.style()->pixelMetric(QStyle::PM_SmallIconSize, &option, &menu);
    QCOMPARE(iconExtent,
             ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize);
    QPixmap marker(iconExtent, iconExtent);
    marker.fill(Qt::magenta);
    auto *withIcon = menu.addAction(QIcon(marker), "Menu entry");
    withIcon->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_O));
    withIcon->setShortcutVisibleInContextMenu(true);
    auto *plain = menu.addAction("Menu entry");
    auto *checked = menu.addAction("Menu entry");
    checked->setCheckable(true);
    checked->setChecked(true);
    auto *checkedIcon = menu.addAction(QIcon(marker), "Menu entry");
    checkedIcon->setCheckable(true);
    checkedIcon->setChecked(true);
    auto *submenu = menu.addMenu(QIcon(marker), "Menu entry");
    submenu->addAction("Child entry");
    // Rendering columns does not need popup activation. Cocoa can dismiss
    // an unfocused popup before an exposure wait, unrelated to its layout.
    menu.resize(menu.sizeHint());
    const auto capture = menu.grab().toImage();
    const qreal dpr = capture.devicePixelRatio();
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(capture.save(captures + "/menu-columns-" +
                           QTest::currentDataTag() + ".png"));
    }
    // Measure painted columns: Qt adds its icon column after item padding,
    // so checking the style-sheet literal alone misses a double reservation.
    const auto bounds = [&](QAction *action, auto matches, int fromX) {
      const QRect row = menu.actionGeometry(action);
      QRect ink;
      for (int y = qRound(row.top() * dpr);
           y < qRound((row.bottom() + 1) * dpr); ++y)
        for (int x = fromX; x < capture.width(); ++x) {
          const auto pixel = capture.pixelColor(x, y);
          if (matches(pixel))
            ink |= QRect(x, y, 1, 1);
        }
      return ink;
    };
    const auto magenta = [](const QColor &pixel) {
      return pixel.red() > 243 && pixel.green() < 12 && pixel.blue() > 243;
    };
    const QRect iconInk = bounds(withIcon, magenta, 0);
    QVERIFY(!iconInk.isEmpty());
    // Subpixel antialiasing need not paint any glyph pixel in the exact
    // foreground color. Measure contrast against the menu background.
    const auto background = Theme::instance().chrome("Menu");
    const auto textInk = [&](const QColor &pixel) {
      return std::max({qAbs(pixel.red() - background.red()),
                       qAbs(pixel.green() - background.green()),
                       qAbs(pixel.blue() - background.blue())}) > 24;
    };
    const QRect labelInk = bounds(withIcon, textInk, iconInk.right() + 1);
    QVERIFY(!labelInk.isEmpty());
    const qreal gap = (labelInk.left() - iconInk.right() - 1) / dpr;
    qInfo() << "Menu icon-to-label gap" << gap << "DPR" << dpr
            << "icon physical bounds" << iconInk << "label bounds" << labelInk;
    QVERIFY(gap >= 6 && gap <= 10);
    for (auto *action : {plain, checked, checkedIcon, submenu->menuAction()}) {
      const QRect label = bounds(action, textInk, iconInk.right() + 1);
      QVERIFY(!label.isEmpty());
      QCOMPARE(label.left(), labelInk.left());
    }
    // Checking a command must not move the icon.
    QCOMPARE(bounds(checkedIcon, magenta, 0).left(), iconInk.left());
    if (!captures.isEmpty()) {
      ActionRegistry registry;
      QMenuBar bar;
      registry.buildMenus(&bar, [](QMenu *, const QString &) {});
      for (const auto *name : {"menuFile", "menuEdit", "menuOptions"}) {
        auto *actual = bar.findChild<QMenu *>(QLatin1String(name));
        QVERIFY(actual);
        actual->ensurePolished();
        actual->resize(actual->sizeHint());
        QVERIFY(actual->grab().save(captures + "/" + QLatin1String(name) + "-" +
                                    QTest::currentDataTag() + ".png"));
      }
    }
  }

  void menuChecksLeaveIconsAndShortcutsAlone_data() {
    QTest::addColumn<int>("mode");
    QTest::addColumn<bool>("rtl");
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight})
      for (bool rtl : {false, true})
        QTest::addRow("%d-%s", int(mode), rtl ? "rtl" : "ltr")
            << int(mode) << rtl;
  }

  void menuChecksLeaveIconsAndShortcutsAlone() {
    QFETCH(int, mode);
    QFETCH(bool, rtl);
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] { theme.setMode(Theme::Mode::Dark); });
    theme.setMode(Theme::Mode(mode));
    QMenu menu;
    menu.setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
    // Even an icon with a distinct On pixmap keeps its usual drawing.
    QPixmap marker(16, 16);
    marker.fill(Qt::magenta);
    QIcon icon(marker);
    marker.fill(Qt::green);
    icon.addPixmap(marker, QIcon::Normal, QIcon::On);
    auto *command = menu.addAction(icon, "Symbolic simplification");
    command->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_S));
    command->setShortcutVisibleInContextMenu(true);
    menu.addAction("Without an icon");
    menu.addAction(icon, "Disabled")->setEnabled(false);
    auto *sub = menu.addMenu("Submenu");
    sub->addAction("Child");
    for (auto *action : menu.actions())
      action->setCheckable(true);
    menu.ensurePolished();
    menu.resize(menu.sizeHint());
    const QImage off = menu.grab().toImage();
    for (auto *action : menu.actions())
      action->setChecked(true);
    QCOMPARE(menu.sizeHint(), menu.size());
    const QImage on = menu.grab().toImage();
    QCOMPARE(on.size(), off.size());
    const qreal dpr = on.devicePixelRatio();
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(on.save(captures + "/menu-checked-" + QTest::currentDataTag() +
                      ".png"));
    }
    // Only the trailing mark may change, before the chevron on a submenu.
    for (auto *action : menu.actions()) {
      const QRect row = menu.actionGeometry(action);
      QRect change;
      for (int y = qRound(row.top() * dpr);
           y < qRound((row.bottom() + 1) * dpr); ++y)
        for (int x = 0; x < on.width(); ++x)
          if (on.pixel(x, y) != off.pixel(x, y))
            change |= QRect(x, y, 1, 1);
      QVERIFY2(!change.isEmpty(), qPrintable(action->text()));
      namespace config = ::neverd::limits::gui_config;
      const int edge =
          rtl ? qRound(row.x() * dpr) : qRound((row.right() + 1) * dpr);
      const int gap = rtl ? change.left() - edge : edge - change.right() - 1;
      const int arrow =
          action->menu() ? config::kWorkbenchStyleMenuArrowSize : 0;
      QVERIFY(gap >= qFloor(arrow * dpr));
      QVERIFY(
          gap + change.width() <=
          qCeil((arrow + config::kWorkbenchStyleMenuItemPaddingRight) * dpr));
    }
  }

  void menuShowsOnlyThePrimaryShortcut_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
  }

  void menuShowsOnlyThePrimaryShortcut() {
    QFETCH(bool, dark);
    Theme::instance().setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Theme::instance().apply();
    ActionRegistry registry;
    QMenuBar bar;
    registry.buildMenus(&bar, [](QMenu *, const QString &) {});
    auto *comment = registry.action(ActionId::EditRepeatableComment);
    auto *comments = bar.findChild<QMenu *>(QStringLiteral("menuComments"));
    QVERIFY(comments);
    QCOMPARE(comments->actions(), QList({comment}));

    struct InspectableMenu : QMenu {
      using QMenu::initStyleOption;
    } menu;
    menu.addAction(registry.action(ActionId::EditRename));
    menu.addAction(comment);
    menu.addAction(registry.action(ActionId::EditBookmark));
    menu.ensurePolished();
    menu.resize(menu.sizeHint());
    QStyleOptionMenuItem option;
    menu.initStyleOption(&option, comment);
    QCOMPARE(option.text, QStringLiteral("Enter &comment...\t;"));
    QVERIFY(option.reservedShortcutWidth >=
            option.fontMetrics.horizontalAdvance(QStringLiteral(";")));
    QCOMPARE(comment->shortcuts(), QList({QKeySequence(Qt::Key_Semicolon),
                                          QKeySequence(Qt::Key_Slash)}));
    QCOMPARE(comment->iconText(), QStringLiteral("Enter comment"));
    QCOMPARE(comment->toolTip(), QStringLiteral("Enter comment (;, /)"));
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(menu.grab().save(captures + "/comment-menu-" +
                               QTest::currentDataTag() + ".png"));
    }
    // A language change keeps the menu compact and preserves both bindings.
    registry.retranslate();
    menu.initStyleOption(&option, comment);
    QCOMPARE(option.text, QStringLiteral("Enter &comment...\t;"));
    QCOMPARE(comment->text(), QStringLiteral("Enter &comment..."));
    QCOMPARE(comment->shortcuts().size(), 2);
  }

  void menuShortcutsReadQuieterThanCommands_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<bool>("rtl");
    QTest::newRow("light") << false << false;
    QTest::newRow("dark") << true << false;
    QTest::newRow("light-rtl") << false << true;
    QTest::newRow("dark-rtl") << true << true;
  }

  void menuShortcutsReadQuieterThanCommands() {
    QFETCH(bool, dark);
    QFETCH(bool, rtl);
    Theme::instance().setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Theme::instance().apply();
    QMenu menu;
    menu.setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
    auto *quiet = menu.addAction(QStringLiteral("Menu entry"));
    quiet->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_O));
    auto *highlighted = menu.addAction(QStringLiteral("Menu entry"));
    highlighted->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_O));
    // Match ActionRegistry. Cocoa hides shortcuts in standalone menus by
    // default, leaving the test to compare the two words of the label.
    for (auto *action : {quiet, highlighted})
      action->setShortcutVisibleInContextMenu(true);
    menu.ensurePolished();
    menu.resize(menu.sizeHint());
    menu.setActiveAction(highlighted);
    const auto capture = menu.grab().toImage();
    const qreal dpr = capture.devicePixelRatio();
    // The label and the shortcut are the two runs of ink the widest gap in a
    // row separates; each reads by its strongest contrast with the row.
    const auto contrasts = [&](QAction *action, const QColor &background) {
      // Inside the row, clear of the highlight's rounded corners and of the
      // menu's padding, only text differs from the row's background.
      const QRect row = menu.actionGeometry(action).adjusted(3, 3, -3, -3);
      const auto distance = [&](const QColor &pixel) {
        return std::max({qAbs(pixel.red() - background.red()),
                         qAbs(pixel.green() - background.green()),
                         qAbs(pixel.blue() - background.blue())});
      };
      const int left = qRound(row.left() * dpr);
      const int right = qRound((row.right() + 1) * dpr);
      QVector<int> columns(right - left);
      for (int y = qRound(row.top() * dpr);
           y < qRound((row.bottom() + 1) * dpr); ++y)
        for (int x = left; x < right; ++x)
          columns[x - left] =
              std::max(columns[x - left], distance(capture.pixelColor(x, y)));
      if (rtl)
        std::reverse(columns.begin(), columns.end());
      int split = -1, widest = 0, last = -1;
      for (int x = 0; x < columns.size(); ++x) {
        if (columns[x] <= 24)
          continue;
        if (last >= 0 && x - last > widest) {
          widest = x - last;
          split = x;
        }
        last = x;
      }
      int label = 0, shortcut = 0;
      for (int x = 0; x < columns.size(); ++x)
        (x < split ? label : shortcut) =
            std::max(x < split ? label : shortcut, columns[x]);
      return std::pair(label, shortcut);
    };
    // The resting shortcut is secondary but still legible. A style sheet
    // rule for menu items would paint it with the label's pen again.
    const auto [label, shortcut] =
        contrasts(quiet, Theme::instance().chrome("Menu"));
    QVERIFY2(
        shortcut < label * 0.85,
        qPrintable(
            QStringLiteral("label %1, shortcut %2").arg(label).arg(shortcut)));
    const auto [activeLabel, activeShortcut] =
        contrasts(highlighted, Theme::instance().chrome("MenuSelection"));
    QVERIFY2(activeShortcut >= activeLabel * 0.9,
             qPrintable(QStringLiteral("label %1, shortcut %2")
                            .arg(activeLabel)
                            .arg(activeShortcut)));
  }

  void popupMenuSelectionIsNeutralGray_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<QColor>("fill");
    QTest::newRow("dark") << true << QColor(44, 45, 46);
    QTest::newRow("light") << false << QColor(232, 233, 234);
  }

  void popupMenuSelectionIsNeutralGray() {
    QFETCH(bool, dark);
    QFETCH(QColor, fill);
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    QVERIFY(contrast(theme.chrome(QStringLiteral("MenuSelectionText")), fill) >=
            7.0);

    QMenuBar bar;
    ActionRegistry registry;
    registry.buildMenus(&bar, [](QMenu *, const QString &) {});
    auto *file = registry.menu(QStringLiteral("File"));
    auto *produce = registry.menu(QStringLiteral("ProduceFile"));
    QVERIFY(file && produce);
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    for (const auto &[menu, action] :
         {std::pair{file, produce->menuAction()},
          std::pair{produce, registry.action(ActionId::FileExportListing)}}) {
      menu->ensurePolished();
      menu->resize(menu->sizeHint());
      menu->setActiveAction(action);
      const QImage image = menu->grab().toImage();
      const QRect row = menu->actionGeometry(action);
      QVERIFY(row.isValid());
      const QPoint point(row.center().x(), row.top() + 2);
      QCOMPARE(image.pixelColor(point * image.devicePixelRatio()), fill);
      if (!captures.isEmpty()) {
        QVERIFY(QDir().mkpath(captures));
        const QString name =
            menu->objectName() +
            (dark ? QStringLiteral("-dark.png") : QStringLiteral("-light.png"));
        QVERIFY(image.save(QDir(captures).filePath(name)));
      }
    }
  }

  void comboPopupHighlightStaysQuiet_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void comboPopupHighlightStaysQuiet() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);

    QComboBox combo;
    combo.addItems({QStringLiteral("Pseudocode"), QStringLiteral("LowIR")});
    combo.ensurePolished();
    auto *view = combo.view();
    view->setFixedSize(200, 90);
    view->ensurePolished();
    // Highlight a candidate without committing it or opening a native popup.
    view->setCurrentIndex(combo.model()->index(1, 0));
    auto *viewport = view->viewport();
    const QImage image = viewport->grab().toImage();

    // After a key moves the highlight, the pointer may still be on row zero.
    // That row must look exactly as it did without the pointer.
    const QPoint center = view->visualRect(combo.model()->index(0, 0)).center();
    QHoverEvent hover(QEvent::HoverMove, center, viewport->mapToGlobal(center),
                      center);
    QCoreApplication::sendEvent(viewport, &hover);
    QCOMPARE(viewport->grab().toImage(), image);

    const QRect row = view->visualRect(view->currentIndex());
    QVERIFY(row.isValid());
    const QPoint sample =
        QPoint(row.right() - 8, row.center().y()) * image.devicePixelRatio();
    QVERIFY(image.rect().contains(sample));
    const QColor fill = image.pixelColor(sample);
    QCOMPARE(fill, view->palette().highlight().color());
    QCOMPARE(fill, theme.chrome("ListSelection"));
    const auto menu = theme.chrome("Menu");
    // Stronger than a menu hover, quieter than the open tool above it.
    QVERIFY2(fill.hsvSaturationF() < 0.20, qPrintable(fill.name()));
    QVERIFY(contrast(fill, menu) >
            contrast(theme.chrome("MenuSelection"), menu));
    QVERIFY(contrast(fill, menu) <
            contrast(theme.chrome("ToolButtonChecked"), menu));
    QCOMPARE(view->palette().highlightedText().color(),
             theme.chrome("MenuSelectionText"));
    QVERIFY(contrast(theme.chrome("MenuSelectionText"), fill) >= 7.0);
  }

  void dialogGlyphsFollowThemeWithoutLosingStatus() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    const auto jump = icon(QStringLiteral("jump"));
    JumpTarget target(jump, 64, nullptr);
    QLabel *symbol = nullptr;
    for (auto *label : target.findChildren<QLabel *>())
      if (!label->pixmap().isNull())
        symbol = label;
    QVERIFY(symbol);
    IconLabel status(icon(QStringLiteral("refresh")), nullptr);
    const auto warning = icon(QStringLiteral("message_warning"));
    status.setIcon(warning);
    for (const auto mode :
         {Theme::Mode::Light, Theme::Mode::Dark, Theme::Mode::HighContrastLight,
          Theme::Mode::HighContrastDark}) {
      theme.setMode(mode);
      theme.apply();
      const int side = target.style()->pixelMetric(QStyle::PM_SmallIconSize);
      QCOMPARE(symbol->pixmap().toImage(), jump.pixmap(side, side).toImage());
      QCOMPARE(status.pixmap().toImage(), warning.pixmap(side, side).toImage());
    }
  }

  void jumpHistoryKeepsTheExpressionEditable_data() { addThemeChoices(); }

  void jumpHistoryKeepsTheExpressionEditable() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard([&theme, previous = theme.choice()] {
      QSettings().remove("jump/history");
      theme.setChoice(previous);
    });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    QStringList history;
    // The full name must overflow even with the narrower Windows font.
    const auto scope =
        QStringLiteral("module::document::selection_controller::").repeated(3);
    for (int i = 1; i <= 20; ++i)
      history << scope + QStringLiteral("restore_selection_at_cursor+0x%1")
                             .arg(16 * i, 2, 16);
    QSettings().setValue("jump/history", history);
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    JumpDialog dialog(session, space, std::nullopt);
    auto *list = dialog.findChild<QListWidget *>("jumpMatches");
    auto *input = dialog.findChild<QLineEdit *>("jumpInput");
    auto *status = dialog.findChild<QLabel *>("jumpStatus");
    QVERIFY(list && input && status);
    // At 150% the preview can stack below the list. Keep the normal dialog
    // height so a page still spans more than one arrow-key step.
    dialog.resize(760, dialog.height());
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QCOMPARE(list->count(), history.size());
    QCOMPARE(dialog.focusWidget(), input);

    // Compare the same row and state. Only the offset at the far end
    // changes, and the full expression cannot fit beside the clock.
    auto *first = list->item(0);
    const auto row = list->visualItemRect(first);
    QVERIFY(QFontMetrics(first->font()).horizontalAdvance(first->text()) >
            row.width());
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      QVERIFY(dialog.grab().save(captures + "/jump-history-" +
                                 QTest::currentDataTag() + ".png"));
    }
    const auto before = list->viewport()->grab(row).toImage();
    first->setText(history[1]);
    QVERIFY(list->viewport()->grab(row).toImage() != before);
    first->setText(history[0]);

    // Tab can park a current row without selecting it. The first Down
    // still previews the first history entry, not the next one.
    list->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(list->hasFocus());
    input->setFocus(Qt::BacktabFocusReason);
    QTest::keyClick(input, Qt::Key_Down);
    QCOMPARE(list->selectedItems().value(0), first);
    // A second row can be under the mouse while Return still uses the
    // first. High contrast already distinguishes them with its outlines.
    const auto originalDirection = dialog.layoutDirection();
    for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      dialog.setLayoutDirection(direction);
      auto *second = list->item(1);
      QTest::mouseMove(list->viewport(), list->visualItemRect(second).center());
      QCOMPARE(dialog.focusWidget(), input);
      QCOMPARE(list->selectedItems().value(0), first);
      const auto image = list->viewport()->grab().toImage();
      const auto margin = [&](QListWidgetItem *item, int inset) {
        const auto rect = list->visualItemRect(item);
        const auto point = QStyle::visualPos(
            direction, rect, QPoint(rect.left() + inset, rect.center().y()));
        return image.pixelColor(point * image.devicePixelRatio());
      };
      if (!captures.isEmpty())
        QVERIFY(dialog.grab().save(captures +
                                   (direction == Qt::LeftToRight
                                        ? "/jump-selected-"
                                        : "/jump-selected-rtl-") +
                                   QTest::currentDataTag() + ".png"));
      QCOMPARE(margin(first, 2), margin(first, 5));
      QCOMPARE(margin(second, 2), margin(second, 5));
      if (!theme.highContrast()) {
        QCOMPARE(margin(first, 2), theme.chrome("ListSelection"));
        QVERIFY(margin(first, 2) != margin(second, 2));
      }
    }
    dialog.setLayoutDirection(originalDirection);
    QTest::keyClick(input, Qt::Key_Up);
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                      row.center());
    QCOMPARE(list->currentRow(), 0);
    QCOMPARE(dialog.focusWidget(), input);
    QTest::keyClick(input, Qt::Key_Down, Qt::ShiftModifier);
    QCOMPARE(list->currentRow(), 0);
    QTest::keyClick(input, Qt::Key_PageDown);
    const int page = list->currentRow();
    QVERIFY(page > 1);
    QCOMPARE(status->text(), QStringLiteral("%1 / 20").arg(page + 1));
    QTest::keyClick(input, Qt::Key_PageUp);
    QVERIFY(list->currentRow() < page);
    QCOMPARE(dialog.focusWidget(), input);
    QTest::keyClicks(dialog.focusWidget(), "main");
    QCOMPARE(input->text(), "main");
    QCOMPARE(list->count(), 0);
    QVERIFY(status->text().isEmpty());
    // Until the new expression resolves, a code gutter would suggest
    // that there is already a destination to read.
    auto *hint = dialog.findChild<QLabel *>("jumpPreviewHint");
    QVERIFY(hint && hint->isVisible());
    const auto paper = hint->parentWidget()->grab().toImage();
    if (!captures.isEmpty())
      QVERIFY(dialog.grab().save(captures + "/jump-typing-" +
                                 QTest::currentDataTag() + ".png"));
    QCOMPARE(paper.pixelColor(4, 4), paper.pixelColor(paper.width() - 5, 4));
    QVERIFY(hint->text().isEmpty());
  }

  void stackedJumpHistoryPagesFromTheInput() {
    const auto cleanup =
        qScopeGuard([] { QSettings().remove("jump/history"); });
    QStringList history;
    for (int i = 0; i < 10; ++i)
      history << QStringLiteral("main+%1").arg(i);
    QSettings().setValue("jump/history", history);
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    JumpDialog dialog(session, space, std::nullopt);
    auto *list = dialog.findChild<QListWidget *>("jumpMatches");
    auto *input = dialog.findChild<QLineEdit *>("jumpInput");
    auto *panes = dialog.findChild<QSplitter *>();
    QVERIFY(list && input && panes);
    dialog.resize(520, 340);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QTRY_COMPARE(panes->orientation(), Qt::Vertical);
    // A small logical desktop stacks the panes even at the default width.
    // Leave the list open at its smallest height above the preview.
    panes->setSizes({1, panes->height()});
    QTest::keyClick(input, Qt::Key_Down);
    QCOMPARE(list->currentRow(), 0);
    QTest::keyClick(input, Qt::Key_PageDown);
    const int page = list->currentRow();
    QVERIFY(page > 1);
    QTest::keyClick(input, Qt::Key_PageUp);
    QVERIFY(list->currentRow() < page);
    QCOMPARE(dialog.focusWidget(), input);
    QVERIFY(input->text().isEmpty());
  }

  void jumpHistoryKeepsTheWholeHintVisible_data() { addThemeChoices(); }

  void jumpHistoryKeepsTheWholeHintVisible() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard([&theme, previous = theme.choice()] {
      QSettings().remove("jump/history");
      theme.setChoice(previous);
    });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    QSettings().setValue("jump/history", QStringList{"main", "main+16"});
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    JumpDialog dialog(session, space, std::nullopt);
    auto *hint = dialog.findChild<QLabel *>("jumpPreviewHint");
    auto *panes = dialog.findChild<QSplitter *>();
    auto *input = dialog.findChild<QLineEdit *>("jumpInput");
    QVERIFY(hint && panes && input);
    auto large = hint->font();
    large.setPixelSize(2 * QFontInfo(large).pixelSize());
    hint->setFont(large);
    dialog.resize(760, 340);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    panes->setSizes({520, 180});
    dialog.resize(760, 1);
    QCoreApplication::processEvents();
    auto *viewport = hint->parentWidget();
    const auto needed = [=] { return hint->heightForWidth(viewport->width()); };
    QVERIFY(needed() > hint->fontMetrics().height());
    QTRY_VERIFY(viewport->height() >= needed());
    QTRY_VERIFY(hint->height() >= hint->heightForWidth(hint->width()));
    // The viewport can grow before its splitter or the outer window.
    // Check the visible lines, not just the child's requested geometry.
    QTRY_VERIFY(hint->visibleRegion().boundingRect().height() >= needed());
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      QVERIFY(dialog.grab().save(captures + "/jump-wrapped-" +
                                 QTest::currentDataTag() + ".png"));
    }
    const int narrow = dialog.minimumHeight();
    panes->setSizes({250, 450});
    QTRY_VERIFY(dialog.minimumHeight() < narrow);
    QCOMPARE(dialog.focusWidget(), input);
  }

  void jumpHistoryReservesThePendingAddress_data() { addThemeChoices(); }

  void jumpHistoryReservesThePendingAddress() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard([&theme, previous = theme.choice()] {
      QSettings().remove("jump/history");
      theme.setChoice(previous);
    });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    QSettings().setValue("jump/history", QStringList{"main", "main+16"});
    // No worker: inspect the interval after Down and before an address
    // can be displayed. The resolved layout is checked by the workbench.
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    JumpDialog dialog(session, space, std::nullopt);
    auto *input = dialog.findChild<QLineEdit *>("jumpInput");
    auto *status = dialog.findChild<QLabel *>("jumpStatus");
    auto *address = dialog.findChild<QLabel *>("jumpTarget");
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    QVERIFY(input && status && address && buttons);
    dialog.resize(340, 420);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QTest::keyClick(input, Qt::Key_Down);
    QCOMPARE(status->text(), "1 / 2");
    QVERIFY(!address->isVisible() && address->text().isEmpty());
    QTRY_VERIFY(status->geometry().bottom() < buttons->geometry().top());
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      QCoreApplication::processEvents();
      QVERIFY(dialog.grab().save(captures + "/jump-pending-" +
                                 QTest::currentDataTag() + ".png"));
    }
    const auto position = status->geometry();
    QTest::keyClick(input, Qt::Key_Down);
    QCOMPARE(status->text(), "2 / 2");
    QCoreApplication::processEvents();
    QCOMPARE(status->geometry(), position);
    QCOMPARE(dialog.focusWidget(), input);
    QVERIFY(input->text().isEmpty());
  }

  void clearJumpHistoryFromTheList() {
    const auto cleanup = qScopeGuard([] {
      QSettings().remove("jump/history");
      QSettings().remove(settings::RecentFiles);
    });
    const QStringList files{"canvas.bin"};
    QSettings().setValue(settings::RecentFiles, files);
    JumpDialog::remember("first");
    JumpDialog::remember("second");
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    JumpDialog dialog(session, space, std::nullopt);
    auto *list = dialog.findChild<QListWidget *>("jumpMatches");
    auto *input = dialog.findChild<QLineEdit *>("jumpInput");
    auto *hint = dialog.findChild<QLabel *>("jumpPreviewHint");
    auto *status = dialog.findChild<QLabel *>("jumpStatus");
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    QVERIFY(list && input && hint && status && buttons);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    const auto open = [&](const QPoint &point) {
      auto *view = list->viewport();
      QContextMenuEvent event(QContextMenuEvent::Mouse, point,
                              view->mapToGlobal(point));
      QApplication::sendEvent(view, &event);
      return qobject_cast<QMenu *>(QApplication::activePopupWidget());
    };
    QCOMPARE(list->count(), 2);
    list->setCurrentRow(0);
    auto *menu = open(list->visualItemRect(list->currentItem()).center());
    QVERIFY(menu);
    QTest::keyClick(menu, Qt::Key_Escape);
    QCOMPARE(list->count(), 2);
    QCOMPARE(status->text(), "1 / 2");

    // The whole list, including its blank area, offers the same command.
    const auto blank = list->viewport()->rect().bottomLeft() + QPoint(8, -8);
    QVERIFY(!list->itemAt(blank));
    menu = open(blank);
    QVERIFY(menu);
    QCOMPARE(menu->actions().size(), 1);
    auto *clear = menu->actions().first();
    QCOMPARE(clear->text(), JumpDialog::tr("Clear jump history"));
    QVERIFY(!clear->icon().isNull());
    QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier,
                      menu->actionGeometry(clear).center());
    QTRY_COMPARE(list->count(), 0);
    QVERIFY(!list->isVisible());
    QVERIFY(hint->isVisible());
    QCOMPARE(hint->text(), JumpDialog::tr("No recent jumps"));
    QCOMPARE(status->text(), input->toolTip());
    QVERIFY(!buttons->button(QDialogButtonBox::Ok)->isEnabled());
    QCOMPARE(dialog.focusWidget(), input);
    QVERIFY(!QSettings().contains("jump/history"));
    QCOMPARE(QSettings().value(settings::RecentFiles).toStringList(), files);
    JumpDialog reopened(session, space, std::nullopt);
    QCOMPARE(reopened.findChild<QListWidget *>("jumpMatches")->count(), 0);
  }

  void loadFileKeepsItsChoicesAndFeedbackTogether_data() { addThemeChoices(); }

  void loadFileKeepsItsChoicesAndFeedbackTogether() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    const QJsonArray rows{QJsonObject{{"loader", "macho"},
                                      {"processor", "arm"},
                                      {"text", "Mach-O file (EXECUTE). ARM"},
                                      {"loadable", true}},
                          QJsonObject{{"loader", "binary"},
                                      {"text", "Binary file"},
                                      {"loadable", true},
                                      {"detected", "arm"},
                                      {"guesses", QJsonArray()},
                                      {"evidence", "ARM Little-endian"}}};
    LoadFileDialog dialog("/demo/Release/Canvas.bin", rows);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>("loaders");
    auto *modes = dialog.findChild<QLineEdit *>("armFunctionModes");
    auto *analysis = dialog.findChild<QCheckBox *>("analysis");
    auto *note = dialog.findChild<QLabel *>("note");
    auto *ok = dialog.findChild<QPushButton *>("ok");
    QVERIFY(list && modes && analysis && note && ok);
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    auto *debug = dialog.findChild<QCheckBox *>("debugInfo");
    QVERIFY(buttons && debug);
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    const auto capture = [&](const QString &state) {
      if (!folder.isEmpty()) {
        QDir().mkpath(folder);
        QVERIFY(dialog.grab().save(folder + '/' + QTest::currentDataTag() +
                                   "-load-" + state + ".png"));
      }
    };
    dialog.resize(1, dialog.height());
    QCoreApplication::processEvents();
    capture("header");
    const auto firstOption = analysis->mapTo(&dialog, QPoint());
    const auto acceptAt = ok->mapTo(&dialog, QPoint());
    auto *processor = dialog.findChild<QLabel *>("loadProcessor");
    QVERIFY(processor && processor->isVisible());
    auto *form = dialog.findChild<QFormLayout *>();
    QVERIFY(form);
    const auto *caption = form->labelForField(modes);
    QVERIFY(caption);
    QVERIFY(!caption->geometry().intersects(modes->geometry()));
    if (caption->geometry().bottom() >= modes->y()) {
      const auto leading = [&](const QWidget *widget) {
        return dialog.isRightToLeft() ? widget->geometry().right()
                                      : widget->x();
      };
      QCOMPARE(leading(processor), leading(modes));
    } else {
      QVERIFY(modes->width() >=
              modes->fontMetrics().horizontalAdvance(modes->placeholderText()));
    }
    QVERIFY(list->property("readPanel").toBool());
    modes->setFocus();
    modes->setText("0x200:arm, 0x200:thumb");
    QTRY_VERIFY(note->isVisible() && !ok->isEnabled());
    QCoreApplication::processEvents();
    capture("invalid");
    const auto optionOnError = analysis->mapTo(&dialog, QPoint());
    const auto acceptOnError = ok->mapTo(&dialog, QPoint());
    const bool singleLine = note->heightForWidth(note->width()) <=
                            note->heightForWidth(QWIDGETSIZE_MAX);
    const bool besideField =
        modes->geometry().bottom() < note->y() &&
        note->geometry().bottom() < analysis->parentWidget()->y();
    QCOMPARE(dialog.focusWidget(), modes);
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Down);
    QTRY_VERIFY(!modes->isVisible() && ok->isEnabled());
    QCoreApplication::processEvents();
    capture("binary");
    auto *tree = dialog.findChild<QTreeWidget *>("processors");
    QVERIFY(tree && tree->isVisible() && tree->property("readPanel").toBool());
    QVERIFY(besideField);
    QVERIFY(note->isVisible());
    QVERIFY(note->geometry().bottom() < analysis->parentWidget()->y());
    QTest::keyClick(list, Qt::Key_Up);
    QTRY_VERIFY(modes->isVisible() && !ok->isEnabled());
    QCOMPARE(modes->text(), QStringLiteral("0x200:arm, 0x200:thumb"));
    QCOMPARE(caption->palette().color(QPalette::WindowText),
             theme.chrome("IconError"));
    QCOMPARE(note->palette().color(QPalette::WindowText),
             theme.chrome("SecondaryText"));

    // Keep both formats visible even if the reading size changes after open.
    auto large = list->font();
    large.setPixelSize(list->fontMetrics().height() + 4);
    list->setFont(large);
    list->doItemsLayout();
    QTRY_VERIFY(
        list->viewport()->rect().contains(list->visualItemRect(list->item(1))));

    modes->clear();
    QTRY_VERIFY(!note->isVisible() && ok->isEnabled());
    QCoreApplication::processEvents();
    capture("large");
    QCOMPARE(analysis->mapTo(&dialog, QPoint()).y(),
             debug->mapTo(&dialog, QPoint()).y());
    QVERIFY(!buttons->centerButtons());
    if (singleLine) {
      QCOMPARE(optionOnError, firstOption);
      QCOMPARE(acceptOnError, acceptAt);
    }
  }

  void loadListKeepsFiveCompleteRows() {
    QJsonArray members;
    for (int i = 0; i < 6; ++i)
      members.append(QJsonObject{{"loader", "macho"},
                                 {"processor", "arm"},
                                 {"text", QStringLiteral("Canvas%1.o").arg(i)},
                                 {"loadable", true},
                                 {"archive_member", i}});
    LoadFileDialog dialog("/demo/Release/libCanvas.a", members);
    auto *list = dialog.findChild<QListWidget *>("loaders");
    QVERIFY(list && list->count() == 6);
    // Model a taller fallback font in one member, not necessarily the first.
    auto tall = list->font();
    tall.setPixelSize(2 * list->fontMetrics().height());
    list->item(2)->setFont(tall);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QVERIFY(list->sizeHintForRow(2) > list->sizeHintForRow(0));
    const auto room = list->viewport()->rect();
    QVERIFY(list->visualItemRect(list->item(0)).top() >= room.top());
    QVERIFY(list->visualItemRect(list->item(4)).bottom() <= room.bottom());
    QVERIFY(list->visualItemRect(list->item(5)).top() > room.bottom());
    QTest::keyClick(list, Qt::Key_End);
    QTRY_COMPARE(list->currentRow(), 5);
    QTRY_VERIFY(list->visualItemRect(list->item(5)).bottom() <= room.bottom());
  }

  void loadModeFeedbackLeavesOptionsReadable() {
    const QJsonArray rows{QJsonObject{{"loader", "binary"},
                                      {"text", "Binary file"},
                                      {"loadable", true},
                                      {"detected", "x86_64"}},
                          QJsonObject{{"loader", "macho"},
                                      {"processor", "arm"},
                                      {"text", "Mach-O"},
                                      {"loadable", true}}};
    LoadFileDialog dialog("/demo/Canvas.bin", rows);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>("loaders");
    auto *modes = dialog.findChild<QLineEdit *>("armFunctionModes");
    auto *note = dialog.findChild<QLabel *>("note");
    QVERIFY(list && modes && note);
    dialog.resize(1, dialog.height());
    QTest::keyClick(list, Qt::Key_Down);
    QTRY_VERIFY(modes->isVisible());
    modes->setFocus();
    QTest::keyClicks(modes, "0x200:arm, 0x200:thumb");
    QTRY_VERIFY(note->isVisible());
    QCoreApplication::processEvents();
    // The custom title bar must not replace the form's width floor.
    QVERIFY(dialog.width() >=
            ::neverd::limits::gui_config::kLoadFileDialogDialogWidth);
    for (const auto *box : dialog.findChildren<QCheckBox *>()) {
      QVERIFY(box->width() >= box->minimumSizeHint().width());
      QVERIFY(box->height() >= box->minimumSizeHint().height());
      QVERIFY(box->parentWidget()->rect().contains(box->geometry()));
    }
    QVERIFY(note->height() >= note->heightForWidth(note->width()));
    const auto size = dialog.size();
    modes->setText("0x200:arm, 0x204:thumb");
    QTRY_VERIFY(!note->isVisible());
    QCoreApplication::processEvents();
    QCOMPARE(dialog.focusWidget(), modes);
    QCOMPARE(dialog.size(), size);
  }

  void loadingPointsToTheFirstInvalidField() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode::Dark);
    const QJsonArray rows{QJsonObject{{"loader", "binary"},
                                      {"text", "Binary file"},
                                      {"loadable", true},
                                      {"detected", "x86_64"},
                                      {"guesses", QJsonArray()},
                                      {"evidence", "AMD64"}},
                          QJsonObject{{"loader", "macho"},
                                      {"processor", "arm"},
                                      {"text", "Mach-O"},
                                      {"loadable", true}}};
    LoadFileDialog dialog("canvas.bin", rows);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>("loaders");
    auto *base = dialog.findChild<QLineEdit *>("base");
    auto *entry = dialog.findChild<QLineEdit *>("entry");
    auto *modes = dialog.findChild<QLineEdit *>("armFunctionModes");
    auto *note = dialog.findChild<QLabel *>("note");
    auto *ok = dialog.findChild<QPushButton *>("ok");
    QVERIFY(list && base && entry && modes && note && ok && ok->isEnabled());
    const auto hint = note->text();
    const int width = dialog.width();
    base->setFocus();
    const QString pasted = QStringLiteral("0x") + QString(510, 'f') + u'!';
    base->setText(pasted);
    dialog.layout()->activate();
    QVERIFY(!ok->isEnabled());
    QCOMPARE(dialog.width(), width);
    QVERIFY(base->accessibleDescription().contains(pasted));
    QCOMPARE(dialog.focusWidget(), base);
    auto *mark = dialog.findChild<QLabel *>("loadNoteIcon");
    QVERIFY(mark && mark->isVisible());
    QVERIFY(note->alignment().testFlag(Qt::AlignTop));
    QCOMPARE(note->y(), mark->y());
    QVERIFY(qAbs(mark->height() - note->heightForWidth(QWIDGETSIZE_MAX)) <= 1);
    QLabel *label = nullptr;
    for (auto *candidate : dialog.findChildren<QLabel *>())
      if (candidate->buddy() == base)
        label = candidate;
    QVERIFY(label);
    QVERIFY(note->text().contains(withoutMnemonic(label->text())));
    QVERIFY(note->text().contains("0x") && note->text().contains(u'!'));
    QVERIFY(!note->text().contains(pasted));
    QVERIFY(note->minimumSizeHint().width() <= note->width());
    for (const auto mode :
         {Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight, Theme::Mode::Dark}) {
      theme.setMode(mode);
      QCOMPARE(label->palette().color(QPalette::WindowText),
               theme.chrome("IconError"));
      const int side = mark->style()->pixelMetric(QStyle::PM_SmallIconSize);
      QCOMPARE(mark->pixmap().toImage(),
               icon("message_critical")
                   .pixmap(QSize(side, side), mark->devicePixelRatioF())
                   .toImage());
    }

    entry->setText("later");
    QVERIFY(entry->accessibleDescription().isEmpty());
    base->setText("0x20");
    QCOMPARE(label->palette().color(QPalette::WindowText),
             theme.chrome("WindowText"));
    QVERIFY(base->accessibleDescription().isEmpty());
    QVERIFY(entry->accessibleDescription().contains("later"));
    list->setCurrentRow(1);
    QVERIFY(entry->accessibleDescription().isEmpty());
    QVERIFY(!mark->isVisible() && !note->isVisible() && ok->isEnabled());
    modes->setText("invalid");
    QVERIFY(!ok->isEnabled() && !modes->accessibleDescription().isEmpty());
    list->setCurrentRow(0);
    QVERIFY(modes->accessibleDescription().isEmpty());
    QCOMPARE(entry->text(), QStringLiteral("later"));
    QVERIFY(!ok->isEnabled());
    entry->clear();
    QVERIFY(ok->isEnabled() && entry->accessibleDescription().isEmpty());
    QCOMPARE(note->text(), hint);
    QCOMPARE(note->palette().color(QPalette::WindowText),
             theme.chrome("SecondaryText"));
  }

  void loadQuestionLeavesRoomForThePolishedAnswers() {
    DwarfPromptDialog dialog(QJsonObject{{"location", "input"}});
    // Model a pair of wide translated actions without requiring a specific
    // system font. The heading can wrap, but neither answer may be clipped.
    dialog.setFixedWidth(300);
    dialog.setStyleSheet(
        QStringLiteral("QDialogButtonBox QPushButton { min-width: 150px; }"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    QVERIFY(buttons);
    QTRY_VERIFY(buttons->width() >= buttons->sizeHint().width());
    for (auto *button : buttons->buttons()) {
      QVERIFY(buttons->rect().contains(button->geometry()));
      QVERIFY(button->width() >= button->sizeHint().width());
    }
    QCOMPARE_GE(dialog.height(),
                dialog.layout()->totalHeightForWidth(dialog.width()));
  }

  void loadQuestionsNameTheirActions_data() { addThemeChoices(); }

  void loadQuestionsNameTheirActions() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    const auto check = [](QDialog &dialog, const QString &load,
                          const QString &skip) {
      dialog.show();
      QVERIFY(QTest::qWaitForWindowExposed(&dialog));
      const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
      if (!folder.isEmpty()) {
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(dialog.grab().save(folder + "/" + dialog.objectName() + "-" +
                                   QTest::currentDataTag() + ".png"));
      }
      auto *buttons = dialog.findChild<QDialogButtonBox *>();
      auto *yes = dialog.findChild<QPushButton *>("yes");
      auto *no = dialog.findChild<QPushButton *>("no");
      QVERIFY(buttons && yes && no && yes->isDefault());
      QVERIFY(!buttons->centerButtons());
      QCOMPARE(yes->text(), load);
      QCOMPARE(no->text(), skip);
      for (auto *answer : {yes, no}) {
        QVERIFY(!answer->accessibleDescription().isEmpty());
        QVERIFY(buttons->rect().contains(answer->geometry()));
        QVERIFY(answer->width() >= answer->sizeHint().width());
      }
      QTest::keyClick(&dialog, Qt::Key_Escape);
      QCOMPARE(dialog.result(), int(QDialog::Rejected));
    };
    DwarfPromptDialog dwarf(
        {{"location", "split"}, {"path", "/Canvas/build/Gallery.debug"}});
    check(dwarf, DwarfPromptDialog::tr("Load DWARF"),
          DwarfPromptDialog::tr("Skip DWARF"));
    SymbolTablePromptDialog symbols(
        {{"table", ".symtab"},
         {"names", QJsonArray{"draw", "resize", "close"}}});
    check(symbols, SymbolTablePromptDialog::tr("Load table"),
          SymbolTablePromptDialog::tr("Skip table"));
    Session session(QStringLiteral("unused-worker"));
    // The workbench asks after the worker has replied. Let the unused
    // worker report its translated start error before building this prompt.
    QTRY_VERIFY(!session.starting());
    const QJsonObject server{{"url", "https://symbols.example.org"}};
    PdbPromptDialog pdb(
        session, {},
        {{"file", "Gallery.pdb"}, {"servers", QJsonArray{server}}});
    check(pdb, PdbPromptDialog::tr("Download PDB"),
          PdbPromptDialog::tr("Skip PDB"));
    QCOMPARE(pdb.windowTitle(), PdbPromptDialog::tr("Load PDB file"));
    QVERIFY(!pdb.findChild<QNetworkAccessManager *>());
    auto *yes = pdb.findChild<QPushButton *>("yes");
    QVERIFY(yes &&
            yes->accessibleDescription().contains("symbols.example.org"));
  }

  void pdbPromptAlignsBothLocations_data() { addThemeChoices(); }
  void pdbPromptAlignsBothLocations() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    Session session(QStringLiteral("unused-worker"));
    QTRY_VERIFY(!session.starting());
    const auto original = QStringLiteral("C:/Projects/Canvas/") +
                          QStringLiteral("build/").repeated(16) +
                          QStringLiteral("Gallery & Notes.pdb");
    const auto copy =
        QStringLiteral("/Users/studio/Canvas/Gallery & Notes.pdb");
    const QJsonObject reference{
        {"recorded", original},
        {"file", "Gallery & Notes.pdb"},
        {"found", QJsonObject{{"location", "beside"}, {"path", copy}}}};
    PdbPromptDialog dialog(session, {}, reference);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *recorded = dialog.findChild<QLabel *>("recorded");
    auto *path = dialog.findChild<QLabel *>("path");
    auto *yes = dialog.findChild<QPushButton *>("yes");
    auto *no = dialog.findChild<QPushButton *>("no");
    QVERIFY(recorded && path && yes && no);
    QVERIFY(recorded->isVisible() && path->isVisible() && yes->isDefault());
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!folder.isEmpty()) {
      QVERIFY(QDir().mkpath(folder));
      QVERIFY(dialog.grab().save(folder + "/pdb-" + QTest::currentDataTag() +
                                 ".png"));
    }
    QCOMPARE(yes->text(), PdbPromptDialog::tr("Load PDB"));
    QCOMPARE(no->text(), PdbPromptDialog::tr("Skip PDB"));
    QCOMPARE(recorded->palette().color(QPalette::WindowText),
             theme.chrome("SecondaryText"));
    QCOMPARE(path->palette().color(QPalette::WindowText),
             theme.chrome("WindowText"));
    QCOMPARE(path->font().family(), recorded->font().family());
    QCOMPARE(path->alignment(), recorded->alignment());
    QCOMPARE(recorded->accessibleName(), original);
    QCOMPARE(path->accessibleName(), QDir::toNativeSeparators(copy));
    for (auto *answer : {yes, no}) {
      QVERIFY(
          answer->accessibleDescription().contains(recorded->accessibleName()));
      QVERIFY(answer->accessibleDescription().contains(path->accessibleName()));
    }
  }
  void pdbPromptFitsThePolishedPathLines() {
    Session session(QStringLiteral("unused-worker"));
    const QJsonObject reference{
        {"recorded", "C:/Projects/Canvas/Source/Gallery.pdb"},
        {"file", "Gallery.pdb"},
        {"found",
         QJsonObject{{"location", "beside"}, {"path", "/Canvas/Gallery.pdb"}}}};
    PdbPromptDialog dialog(session, {}, reference);
    dialog.setStyleSheet(
        QStringLiteral("QLabel#recorded, QLabel#path { font-size: 24px; }"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!folder.isEmpty()) {
      QVERIFY(QDir().mkpath(folder));
      QVERIFY(dialog.grab().save(folder + "/pdb-large.png"));
    }
    QVERIFY(dialog.height() >=
            dialog.layout()->totalHeightForWidth(dialog.width()));
  }

  void loadHeadingsRespectTheReadingWeight() {
    for (const auto weight :
         {QFont::Normal, QFont::DemiBold, QFont::ExtraBold}) {
      QWidget parent;
      QVBoxLayout layout(&parent);
      auto *title = new QLabel(&parent);
      auto reading = title->font();
      reading.setPixelSize(17);
      reading.setStyleName({});
      reading.setWeight(weight);
      title->setFont(reading);
      addLoadHeading(layout, *title, QStringLiteral("map_file"));
      QCOMPARE(title->font().pixelSize(), reading.pixelSize());
      if (weight < QFont::Bold)
        QVERIFY(title->font().weight() > weight);
      else
        QCOMPARE(title->font().weight(), weight);
    }
  }

  void mapQuestionComparesBuilds_data() { addThemeChoices(); }

  void mapQuestionComparesBuilds() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    const auto path = QStringLiteral("/Canvas/build/release/Gallery.map");
    QJsonObject reference{
        {"path", path},
        {"match", "mismatch"},
        {"reason", "stamp"},
        {"stamp", QJsonObject{{"map", "20261221"}, {"image", "20261225"}}},
        {"dialect", "lld"},
        {"functions", 12},
        {"names", QJsonArray{"Canvas", "Gallery"}}};
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    // Capture the actual reading size. The separate single-label stress
    // test below is not representative of an open dialog at startup.
    const auto check = [&](MapPromptDialog &dialog, const QString &name) {
      auto *yes = dialog.findChild<QPushButton *>("yes");
      auto *no = dialog.findChild<QPushButton *>("no");
      auto *summary = dialog.findChild<QLabel *>("description");
      auto *title = dialog.findChild<QLabel *>("question");
      QVERIFY(yes && no && summary && title);
      QCOMPARE(no->text(), MapPromptDialog::tr("Skip MAP"));
      QCOMPARE(QFontInfo(summary->font()).pixelSize(),
               QFontInfo(title->font()).pixelSize());
      QVERIFY(title->font().weight() > summary->font().weight());
      QVERIFY(summary->text().contains("12"));
      QCOMPARE(summary->toolTip(), QStringLiteral("Canvas\nGallery"));
      for (const auto *button : {no, yes}) {
        QVERIFY(button->accessibleDescription().contains(
            QDir::toNativeSeparators(path)));
        QVERIFY(button->accessibleDescription().contains(summary->toolTip()));
        QVERIFY(button->width() >= button->sizeHint().width());
        QVERIFY(dialog.rect().contains(
            button->mapTo(&dialog, button->rect().bottomRight())));
      }
      for (auto *label : dialog.findChildren<QLabel *>())
        if (label->isVisible() && label->wordWrap())
          QVERIFY2(label->height() >= label->heightForWidth(label->width()),
                   qPrintable(label->objectName()));
      if (!folder.isEmpty()) {
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(dialog.grab().save(folder + "/map-" + name + "-" +
                                   QTest::currentDataTag() + ".png"));
      }
    };
    MapPromptDialog dialog(reference);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *no = dialog.findChild<QPushButton *>("no");
    QVERIFY(no && no->isDefault());
    auto *yes = dialog.findChild<QPushButton *>("yes");
    auto *map = dialog.findChild<QLabel *>("mapStamp");
    auto *input = dialog.findChild<QLabel *>("inputStamp");
    QVERIFY(yes && map && input);
    QCOMPARE(yes->text(), MapPromptDialog::tr("Load anyway"));
    QVERIFY(map->text().contains("20261221"));
    QVERIFY(input->text().contains("20261225"));
    for (auto *answer : {no, yes}) {
      QVERIFY(answer->accessibleDescription().contains(map->accessibleName()));
      QVERIFY(
          answer->accessibleDescription().contains(input->accessibleName()));
    }
    QCOMPARE(map->x(), input->x());
    QCOMPARE(map->width(), input->width());
    QVERIFY(map->width() >= map->fontMetrics().horizontalAdvance(map->text()));
    auto *owner = dialog.findChild<QLabel *>("mapStampLabel");
    QVERIFY(owner);
    if (dialog.isRightToLeft())
      QVERIFY(owner->x() > map->geometry().right());
    else
      QVERIFY(owner->geometry().right() < map->x());
    QVERIFY(map->geometry().bottom() < input->y());
    check(dialog, "stamp");
    QTest::keyClick(no, Qt::Key_Return);
    QVERIFY(!dialog.isVisible());
    QCOMPARE(dialog.result(), int(QDialog::Rejected));

    reference["reason"] = "section";
    reference["section"] = QJsonObject{
        {"name", ".text"},
        {"map", QJsonObject{{"address", "0x4000"}, {"size", "128"}}},
        {"image", QJsonObject{{"address", "0x4800"}, {"size", "512"}}}};
    MapPromptDialog section(reference);
    section.show();
    QVERIFY(QTest::qWaitForWindowExposed(&section));
    check(section, "section");
    auto *placement = section.findChild<QLabel *>("mapExtent");
    auto *actual = section.findChild<QLabel *>("inputExtent");
    QVERIFY(placement && actual);
    QVERIFY(placement->text().contains("0x4000"));
    QVERIFY(placement->text().contains("128"));
    QVERIFY(actual->text().contains("0x4800"));
    QVERIFY(actual->text().contains("512"));
    section.hide();

    const QString longName = QStringLiteral(".gallery_") + QString(128, u'x') +
                             QStringLiteral("_end");
    auto placements = reference.value("section").toObject();
    placements["name"] = longName;
    reference["section"] = placements;
    MapPromptDialog named(reference);
    named.show();
    QVERIFY(QTest::qWaitForWindowExposed(&named));
    auto *name = named.findChild<QLabel *>("sectionName");
    QVERIFY(name && name->text().contains(QChar(0x2026)));
    QVERIFY(name->toolTip().contains(longName));
    QCOMPARE(named.width(), section.width());
    auto *skip = named.findChild<QPushButton *>("no");
    QVERIFY(skip && skip->accessibleDescription().contains(longName));
    named.hide();

    reference["reason"] = "outside";
    reference["outside"] = 3;
    MapPromptDialog outside(reference);
    outside.show();
    QVERIFY(QTest::qWaitForWindowExposed(&outside));
    check(outside, "outside");
    auto *count = outside.findChild<QLabel *>("outsideCode");
    QVERIFY(count && count->text().contains("3") &&
            count->text().contains("12"));
    outside.hide();
    reference["match"] = "verified";
    MapPromptDialog verified(reference);
    verified.show();
    QVERIFY(QTest::qWaitForWindowExposed(&verified));
    check(verified, "verified");
    auto *load = verified.findChild<QPushButton *>("yes");
    QVERIFY(load && load->isDefault());
    QCOMPARE(load->text(), MapPromptDialog::tr("Load MAP"));
    QTest::keyClick(load, Qt::Key_Return);
    QCOMPARE(verified.result(), int(QDialog::Accepted));
  }

  void loadQuestionStandsOutAtTheWindowsReadingWeight() {
    auto reading = QApplication::font();
    const auto restore =
        qScopeGuard([reading] { QApplication::setFont(reading); });
    reading.setStyleName({});
    reading.setWeight(QFont::DemiBold);
    QApplication::setFont(reading);

    MapPromptDialog dialog(
        QJsonObject{{"path", "Gallery.map"}, {"functions", 12}});
    auto *title = dialog.findChild<QLabel *>("question");
    auto *summary = dialog.findChild<QLabel *>("description");
    QVERIFY(title && summary);
    QCOMPARE(summary->font().weight(), QFont::DemiBold);
    QCOMPARE(title->font().weight(), QFont::Bold);
    QCOMPARE(QFontInfo(title->font()).pixelSize(),
             QFontInfo(summary->font()).pixelSize());
  }

  void loadQuestionRefitsAnOpenWarning_data() { addThemeChoices(); }
  void loadQuestionRefitsAnOpenWarning() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    const auto path = QStringLiteral("/Canvas/") +
                      QStringLiteral("build/").repeated(16) +
                      QStringLiteral("Gallery.map");
    MapPromptDialog dialog(QJsonObject{
        {"path", path},
        {"match", "mismatch"},
        {"reason", "stamp"},
        {"stamp", QJsonObject{{"map", "20261221"}, {"image", "20261225"}}},
        {"dialect", "lld"},
        {"functions", 12}});
    dialog.setFixedWidth(380);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *warning = dialog.findChild<QLabel *>("description");
    auto *no = dialog.findChild<QPushButton *>("no");
    QVERIFY(warning && no && no->isDefault());
    const auto original = warning->font();
    const int height = dialog.height();
    auto large = original;
    large.setPixelSize(22);
    warning->setFont(large);
    // On Cocoa the native resize can arrive after the layout request.
    QTRY_COMPARE_GE(warning->height(),
                    warning->heightForWidth(warning->width()));
    QTRY_COMPARE_GE(dialog.height(),
                    dialog.layout()->totalHeightForWidth(dialog.width()));
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!folder.isEmpty()) {
      QVERIFY(QDir().mkpath(folder));
      QVERIFY(dialog.grab().save(folder + "/map-large-" +
                                 QTest::currentDataTag() + ".png"));
    }
    QVERIFY(no->isDefault());
    warning->setFont(original);
    QTRY_COMPARE(dialog.height(), height);
    QVERIFY(no->isDefault());
  }

  void loadQuestionKeepsItsAnswerAndIconAcrossThemes() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode::Dark);
    LoadQuestionDialog::Text prompt;
    prompt.glyph = QStringLiteral("names");
    prompt.question = QStringLiteral("Continue?");
    LoadQuestionDialog question(QStringLiteral("loadQuestion"), prompt);
    QLabel *heading = nullptr;
    for (auto *label : question.findChildren<QLabel *>())
      if (!label->pixmap().isNull())
        heading = label;
    QVERIFY(heading);
    question.show();
    question.activateWindow();
    QTRY_VERIFY(question.isActiveWindow());
    auto *yes = question.findChild<QPushButton *>("yes");
    auto *no = question.findChild<QPushButton *>("no");
    QVERIFY(yes && no);
    QTRY_VERIFY(yes->hasFocus());
    auto *answer = yes;
    for (const auto mode :
         {Theme::Mode::Light, Theme::Mode::Dark, Theme::Mode::HighContrastLight,
          Theme::Mode::HighContrastDark, Theme::Mode::Dark}) {
      // Also check the other answer on returning to the ordinary palette.
      if (mode == Theme::Mode::HighContrastLight) {
        answer = no;
        answer->setFocus(Qt::TabFocusReason);
        QVERIFY(answer->hasFocus());
      }
      theme.setMode(mode);
      QCOMPARE(question.focusWidget(), answer);
      QVERIFY(answer->isDefault());
      if (!theme.highContrast()) {
        auto *secondary = answer == yes ? no : yes;
        secondary->setAttribute(Qt::WA_UnderMouse, false);
        const auto image = secondary->grab().toImage();
        // No transparent inset: the secondary face reaches the same top
        // and bottom as the default action, even at Retina density.
        QCOMPARE(image.pixelColor(image.width() / 2, 0),
                 theme.chrome("ChoiceField"));
        QCOMPARE(image.pixelColor(image.width() / 2, image.height() - 1),
                 theme.chrome("ChoiceField"));
        QCOMPARE(image.pixelColor(image.width() / 2,
                                  qRound(3 * image.devicePixelRatio())),
                 theme.chrome("ChoiceField"));
      }
      const int side = heading->style()->pixelMetric(QStyle::PM_SmallIconSize);
      QCOMPARE(heading->pixmap().toImage(),
               icon(prompt.glyph).pixmap(side, side).toImage());
    }
    QSignalSpy rejected(&question, &QDialog::rejected);
    QTest::keyClick(no, Qt::Key_Return);
    QCOMPARE(rejected.count(), 1);
  }

  void themeFollowsTheDesktopWhileChosen() {
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] {
      theme.setMode(Theme::Mode::Dark);
      theme.apply();
    });
    theme.setMode(Theme::Mode::Dark);
    QSignalSpy changed(&theme, &Theme::changed);
    // The desktop's scheme, which the offscreen platform does not know: an
    // unknown one keeps the theme shown.
    const Qt::ColorScheme desktop =
        QGuiApplication::styleHints()->colorScheme();
    const Theme::Mode expected = desktop == Qt::ColorScheme::Light
                                     ? Theme::Mode::Light
                                     : Theme::Mode::Dark;
    theme.setChoice(Theme::Choice::System);
    QCOMPARE(theme.choice(), Theme::Choice::System);
    QCOMPARE(QSettings().value(QStringLiteral("appearance/theme")).toString(),
             QStringLiteral("system"));
    QCOMPARE(theme.mode(), expected);
    QCOMPARE(changed.count(), expected == Theme::Mode::Dark ? 0 : 1);
    changed.clear();
    // It takes the desktop's light or dark mode as it changes.
    theme.followColorScheme(Qt::ColorScheme::Dark);
    theme.followColorScheme(Qt::ColorScheme::Light);
    QCOMPARE(theme.mode(), Theme::Mode::Light);
    changed.clear();
    theme.followColorScheme(Qt::ColorScheme::Dark);
    QCOMPARE(theme.mode(), Theme::Mode::Dark);
    QCOMPARE(changed.count(), 1);
    theme.followColorScheme(Qt::ColorScheme::Light);
    QCOMPARE(theme.mode(), Theme::Mode::Light);
    QCOMPARE(changed.count(), 2);
    QCOMPARE(qApp->palette().color(QPalette::Window),
             theme.chrome(QStringLiteral("Window")));
    QCOMPARE(theme.chrome(QStringLiteral("Window")), QColor(0xF3F3F3));
    theme.followColorScheme(Qt::ColorScheme::Light);
    QCOMPARE(changed.count(), 2);
    theme.followColorScheme(Qt::ColorScheme::Dark);
    QCOMPARE(theme.mode(), Theme::Mode::Dark);
    QCOMPARE(theme.chrome(QStringLiteral("Window")), QColor(0x252526));
    theme.followColorScheme(Qt::ColorScheme::Unknown);
    QCOMPARE(theme.mode(), Theme::Mode::Dark);
    // A theme chosen by name stays whatever the desktop does.
    theme.setChoice(Theme::Choice::Light);
    QCOMPARE(theme.mode(), Theme::Mode::Light);
    QCOMPARE(QSettings().value(QStringLiteral("appearance/theme")).toString(),
             QStringLiteral("light"));
    theme.followColorScheme(Qt::ColorScheme::Dark);
    QCOMPARE(theme.mode(), Theme::Mode::Light);
    QCOMPARE(Theme::choiceFromName(QStringLiteral("system")),
             Theme::Choice::System);
    QCOMPARE(Theme::choiceFromName(QStringLiteral("bogus")),
             Theme::Choice::Dark);
  }

  void fieldsDistinguishTypingFromChoosing_data() { addControlThemes(); }

  void fieldsDistinguishTypingFromChoosing() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    QWidget window;
    auto *layout = new QVBoxLayout(&window);
    auto *field = new QLineEdit;
    auto *choice = new QComboBox;
    auto *editable = new QComboBox;
    editable->setEditable(true);
    auto *spin = new QSpinBox;
    auto *notes = new QPlainTextEdit;
    auto *search = makeFilterEdit(&window);
    layout->addWidget(search);
    layout->addWidget(field);
    layout->addWidget(choice);
    layout->addWidget(editable);
    layout->addWidget(spin);
    layout->addWidget(notes);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    layout->addWidget(buttons);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    choice->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(choice->hasFocus());
    // Sample the straight top edge and the fill above the label.
    const auto color = [](QWidget *widget, int y) {
      const QImage image = widget->grab().toImage();
      return image.pixelColor(image.width() / 2,
                              qRound(y * image.devicePixelRatio()));
    };
    auto *closeControl = buttons->button(QDialogButtonBox::Close);
    closeControl->setAttribute(Qt::WA_UnderMouse, false);
    QVERIFY(!closeControl->isDefault());
    if (!theme.highContrast())
      QCOMPARE(color(closeControl, 3), theme.chrome("ChoiceField"));
    field->setAttribute(Qt::WA_UnderMouse, false);
    const auto input = color(field, 3);
    const auto surface = theme.chrome("Window");
    QCOMPARE(input, theme.chrome("TextField"));
    QCOMPARE(color(editable, 3), input);
    QCOMPARE(color(spin, 3), input);
    const auto idlePaper = color(notes, 3);
    const auto idleRim = color(notes, 0);
    const auto writingArea = notes->viewport()->geometry();
    const auto option = color(choice, 3);
    if (theme.highContrast()) {
      // Preserve the desktop's black or white canvas. The arrow and the
      // outline, not another shade, identify a selector.
      QCOMPARE(input, surface);
      QCOMPARE(option, surface);
      for (const auto *role : {"InputBorder", "FieldHover", "FieldFocus"})
        QVERIFY(contrast(theme.chrome(role), surface) >= 3.0);
    } else if (theme.dark()) {
      // Lift paths and notes off a dark dialog instead of cutting black
      // holes in it. Pickers sit between the canvas and the writing surface.
      QVERIFY(luminance(input) > luminance(option));
      QVERIFY(luminance(option) > luminance(surface));
    } else {
      QVERIFY(luminance(input) > luminance(surface));
      QVERIFY(luminance(option) < luminance(surface));
    }
    QCOMPARE(color(field, 0), theme.chrome("InputBorder"));
    const auto restingEdge = color(field, 0);
    field->setAttribute(Qt::WA_UnderMouse);
    const auto hoverEdge = color(field, 0);
    QCOMPARE(hoverEdge, theme.chrome("FieldHover"));
    QVERIFY(hoverEdge != restingEdge);
    QCOMPARE(color(field, 3), input);
    field->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(field->hasFocus());
    checkFieldFocus(field->grab().toImage(), input);
    // Clicking a control that's already focused doesn't send FocusIn.
    QTest::mouseClick(field, Qt::LeftButton);
    QVERIFY(field->hasFocus());
    QCOMPARE(color(field, 0),
             theme.highContrast() ? theme.chrome("FieldFocus") : hoverEdge);
    // A path keeps its fill. A large writing area lifts the paper instead
    // of tracing the whole perimeter on Tab or initial focus.
    QCOMPARE(color(field, 3), input);
    notes->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(notes->hasFocus());
    QCOMPARE(color(notes, 3), input);
    const auto rim = color(notes, 0);
    if (theme.highContrast()) {
      QCOMPARE(rim, theme.chrome("FieldFocus"));
      QCOMPARE(idleRim, theme.chrome("InputBorder"));
    } else {
      if (theme.dark()) {
        QCOMPARE(rim, input);
        QCOMPARE(idleRim, idlePaper);
      } else {
        QCOMPARE(rim, idleRim);
        QVERIFY(contrast(rim, input) < 1.3);
      }
      QVERIFY(luminance(idlePaper) > luminance(surface));
      QVERIFY(luminance(idlePaper) < luminance(input));
      QVERIFY(contrast(theme.chrome("PlaceholderText"), idlePaper) >= 4.5);
    }
    QCOMPARE(notes->viewport()->geometry(), writingArea);
    field->setFocus(Qt::MouseFocusReason);
    QTRY_VERIFY(field->hasFocus());
    QCOMPARE(color(field, 0),
             theme.highContrast() ? theme.chrome("FieldFocus") : hoverEdge);
    QCOMPARE(color(notes, 3), idlePaper);
    notes->setFocus(Qt::MouseFocusReason);
    QTRY_VERIFY(notes->hasFocus());
    QCOMPARE(color(notes, 0), rim);
    QCOMPARE(color(notes, 3), input);
    search->setFocus(Qt::ShortcutFocusReason);
    QTRY_VERIFY(search->hasFocus());
    QCOMPARE(color(search, 0),
             theme.chrome(theme.highContrast() ? "FieldFocus" : "InputBorder"));
    if (!theme.highContrast()) {
      const auto fill = color(search, 3);
      QCOMPARE(fill, theme.chrome("CommandInputActive"));
      QVERIFY(luminance(fill) > luminance(surface));
      QVERIFY(contrast(theme.chrome("PlaceholderText"), fill) >= 4.5);
    }
    // Clear the query, not the window. Keep the native trailing button,
    // including its automatic visibility and keyboard focus behavior.
    search->setText(QStringLiteral("preview"));
    auto *clear = search->findChild<QToolButton *>();
    QVERIFY(clear);
    QTRY_VERIFY(clear->isVisible());
    QCOMPARE(clear->icon().pixmap(16).toImage(),
             rowIcon(QStringLiteral("output_clear")).pixmap(16).toImage());
    QTest::mouseClick(clear, Qt::LeftButton);
    QVERIFY(search->text().isEmpty());
    QVERIFY(search->hasFocus());
    field->setFocus(Qt::BacktabFocusReason);
    QTRY_VERIFY(field->hasFocus());
    checkFieldFocus(field->grab().toImage(), input);
    for (const auto &fill : {input, color(choice, 3)}) {
      QVERIFY(fill != theme.chrome("ListSelection"));
      QVERIFY(contrast(theme.chrome("PlaceholderText"), fill) >= 4.5);
      QVERIFY(contrast(theme.chrome("FieldFocus"), fill) >= 3.0);
    }

    // These composite fields pass mouse events to the embedded editor.
    // Only the enclosing field paints a focus indicator.
    for (auto *box :
         {static_cast<QWidget *>(editable), static_cast<QWidget *>(spin)}) {
      box->setFocus(Qt::TabFocusReason);
      QTRY_VERIFY(box->hasFocus());
      checkFieldFocus(box->grab().toImage(), input);
      auto *child = box->findChild<QLineEdit *>();
      QVERIFY(child);
      QTest::mouseClick(child, Qt::LeftButton);
      QVERIFY(box->hasFocus());
      const auto image = box->grab().toImage();
      QCOMPARE(image.pixelColor(image.width() / 2, image.height() - 1),
               theme.highContrast() ? theme.chrome("FieldFocus") : hoverEdge);
    }

    // A standalone sample edit misses Qt's first measurement in QInputDialog.
    QTimer::singleShot(0, &window, [&] {
      auto *dialog = window.findChild<QInputDialog *>();
      QVERIFY(dialog);
      const auto close = qScopeGuard([&] { dialog->reject(); });
      auto *prompt = dialog->findChild<QLineEdit *>("commandInputField");
      auto *box = dialog->findChild<QDialogButtonBox *>();
      QVERIFY(prompt && box);
      auto *cancel = box->button(QDialogButtonBox::Cancel);
      QVERIFY(cancel);
      prompt->setFocus(Qt::ShortcutFocusReason);
      QTRY_VERIFY(prompt->hasFocus());
      QCOMPARE(
          color(prompt, 0),
          theme.chrome(theme.highContrast() ? "FieldFocus" : "InputBorder"));
      QVERIFY(prompt->height() > field->sizeHint().height());
      if (!theme.highContrast()) {
        QCOMPARE(color(prompt, 3), theme.chrome("CommandInputActive"));
        cancel->setAttribute(Qt::WA_UnderMouse, false);
        QCOMPARE(color(cancel, 3), theme.chrome("ChoiceField"));
      }
    });
    commandInput(&window, {"Save", "Name:", "save", "Save", {}}, {});
  }

  void declarationActionsStayPutAtMinimumSize_data() { addThemeChoices(); }

  void declarationActionsStayPutAtMinimumSize() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    std::function<void(const QJsonObject &)> reply;
    DeclareTypesDialog dialog(
        QStringLiteral("c"),
        QStringLiteral("struct Packet {\n    wire_length_t length;\n};"),
        [&](const QString &, const QString &, auto done) { reply = done; });
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *editor = dialog.findChild<QPlainTextEdit *>("declareEditor");
    auto *problems = dialog.findChild<QListWidget *>("declareProblems");
    auto *position = dialog.findChild<QLabel *>("declarePosition");
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    auto *declare = dialog.findChild<QPushButton *>("declare");
    QVERIFY(editor && problems && position && buttons && declare);
    const auto capture = [&](const QString &state) {
      const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
      if (!folder.isEmpty()) {
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(dialog.grab().save(folder + "/declare-" + state + "-" +
                                   QTest::currentDataTag() + ".png"));
      }
    };
    capture("open");
    const auto opening = dialog.size();
    // Use the actual resize limit. An answer should take space from the
    // editor, not grow the window or displace the next click.
    dialog.resize(1, 1);
    QCoreApplication::processEvents();
    const auto action = [&] {
      return QRect(declare->mapTo(&dialog, QPoint()), declare->size());
    };
    capture("narrow");
    const QRect target = action();
    const auto size = dialog.size();
    declare->click();
    QVERIFY(reply && editor->isReadOnly());
    QCoreApplication::processEvents();
    QCOMPARE(action(), target);
    const QJsonObject problem{{"line", 2},
                              {"column", 5},
                              {"message", "Unknown type 'wire_length_t' in the "
                                          "declaration of member 'length'."}};
    reply({{"problems", QJsonArray{problem}}});
    QCoreApplication::processEvents();
    capture("problem");
    QVERIFY(problems->isVisible());
    QCOMPARE(problems->count(), 1);
    auto *entry = problems->item(0);
    QStyleOptionViewItem row;
    row.initFrom(problems);
    row.rect = problems->visualItemRect(entry);
    row.text = entry->text();
    row.icon = entry->icon();
    row.decorationSize = problems->iconSize();
    row.features = QStyleOptionViewItem::HasDisplay |
                   QStyleOptionViewItem::HasDecoration |
                   QStyleOptionViewItem::WrapText;
    // Measure the visible text, not the selection background: the latter
    // can extend past the viewport and can also fit an elided string.
    const auto visible =
        cellTextRect(row, *problems).intersected(problems->viewport()->rect());
    const int needed =
        row.fontMetrics.boundingRect(visible, Qt::TextWordWrap, row.text)
            .height();
    QVERIFY2(visible.height() >= needed,
             qPrintable(QStringLiteral("Need %1 px, have %2 at width %3")
                            .arg(needed)
                            .arg(visible.height())
                            .arg(visible.width())));
    QCOMPARE(problems->verticalScrollBar()->maximum(), 0);
    QCOMPARE(dialog.focusWidget(), editor);
    QCOMPARE(dialog.size(), size);
    QCOMPARE(action(), target);
    QVERIFY(size.width() < opening.width());
    QVERIFY(position->geometry().bottom() < buttons->y());
    QVERIFY(dialog.contentsRect().contains(target));
    QVERIFY(declare->width() >= declare->sizeHint().width());
    for (auto *label : dialog.findChildren<QLabel *>())
      if (label->isVisible() && label->wordWrap())
        QVERIFY(label->height() >= label->heightForWidth(label->width()));
    editor->insertPlainText(QStringLiteral("unsigned "));
    QCoreApplication::processEvents();
    QVERIFY(!problems->isVisible());
    QCOMPARE(action(), target);
    dialog.resize(dialog.sizeHint());
    QTRY_COMPARE(position->geometry().center().y(),
                 buttons->geometry().center().y());
  }

  void typeResetKeepsItsRoleBesideApply() {
    Session session(QStringLiteral("unused-worker"));
    SetTypeDialog dialog(session, 0, std::nullopt, QStringLiteral("reader"));
    auto *reset = dialog.findChild<QPushButton *>("setTypeReset");
    auto *apply = dialog.findChild<QPushButton *>("setTypeApply");
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    QVERIFY(reset && apply && buttons);
    QVERIFY(reset->isFlat() && !reset->icon().isNull());
    QCOMPARE(reset->iconSize(), QSize(14, 14));
    QCOMPARE(buttons->buttonRole(reset), QDialogButtonBox::ResetRole);
    QVERIFY(apply->isDefault());
  }

  void declarationErrorFollowsTheWindow() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode::Dark);
    Session session(QStringLiteral("unused-worker"));
    SetTypeDialog dialog(session, 0, std::nullopt, QStringLiteral("reader"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *box = dialog.findChild<QDialogButtonBox *>();
    auto *status = dialog.findChild<QLabel *>("setTypeStatus");
    QVERIFY(status && box);
    QTRY_VERIFY(box->button(QDialogButtonBox::Close));
    auto *close = box->button(QDialogButtonBox::Close);
    for (auto mode : {Theme::Mode::Light, Theme::Mode::HighContrastDark,
                      Theme::Mode::HighContrastLight, Theme::Mode::Dark}) {
      theme.setMode(mode);
      QCOMPARE(status->palette().color(QPalette::WindowText),
               theme.chrome("IconError"));
      QCOMPARE(dialog.focusWidget(), close);
    }
    QTest::keyClick(close, Qt::Key_Return);
    QTRY_VERIFY(!dialog.isVisible());
  }

  void inspectorCopyCommandsLeaveTheAccentToClose() {
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    DisassemblyView view(session, space);
    InstructionInspectorDialog dialog(session, view);
    for (const auto *name : {"copyInstructionInspector", "copyInstructionIR"}) {
      const auto *copy = dialog.findChild<QPushButton *>(name);
      QVERIFY(copy && copy->isFlat() && !copy->icon().isNull());
      QCOMPARE(copy->iconSize(), QSize(14, 14));
      QVERIFY(!copy->text().isEmpty());
      QVERIFY(!copy->property("mainAction").toBool());
    }
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    QVERIFY(buttons && buttons->button(QDialogButtonBox::Close));
    QVERIFY(buttons->button(QDialogButtonBox::Close)
                ->property("mainAction")
                .toBool());
  }

  void secondaryButtonsRestOnTheWindow() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      theme.apply();
      const QColor surface = theme.chrome("Window");
      QWidget window;
      QPushButton button(&window);
      button.resize(100, 32);
      button.ensurePolished();
      // Sample a blank face, not the label or the rounded corners.
      const auto face = [&] {
        QImage image(button.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(surface);
        button.render(&image, {}, {}, QWidget::RenderFlags());
        return image;
      };
      const QPoint center = button.rect().center();
      const QPoint edge(0, center.y());
      const auto plain = face();
      QCOMPARE(plain.pixelColor(center), surface);
      if (!theme.highContrast()) {
        const auto ink = button.palette().color(QPalette::ButtonText);
        QVERIFY(ink.saturation() < theme.chrome("ListSelection").saturation());
        for (const auto &color : {surface, theme.chrome("ButtonHover"),
                                  theme.chrome("ButtonPressed")}) {
          QVERIFY(color.saturation() <
                  theme.chrome("ListSelection").saturation());
          QVERIFY(contrast(ink, color) >= 4.5);
        }
      }
      QVERIFY(plain.pixelColor(edge) != surface);
      button.setFlat(true);
      const auto command = face();
      QCOMPARE(command.pixelColor(center), surface);
      QCOMPARE(command.pixelColor(edge) == surface, !theme.highContrast());
      button.setAttribute(Qt::WA_UnderMouse);
      QMouseEvent move(QEvent::MouseMove, center, button.mapToGlobal(center),
                       Qt::NoButton, Qt::NoButton, Qt::NoModifier);
      QCoreApplication::sendEvent(&button, &move);
      const auto hover = face();
      QVERIFY(hover != command);
      button.setDown(true);
      const auto pressed = face();
      QVERIFY(pressed != hover);
      button.setDown(false);
      button.setCheckable(true);
      button.setChecked(true);
      QCOMPARE(face(), pressed);
      button.setEnabled(false);
      const auto disabled = face();
      QCOMPARE(disabled.pixelColor(center), surface);
      QCOMPARE(disabled.pixelColor(edge) == surface, !theme.highContrast());
      button.setAttribute(Qt::WA_UnderMouse, false);
      QCOMPARE(face(), disabled);
    }
  }

  void primaryActionGivesPressFeedbackWithoutLosingContrast_data() {
    addControlThemes();
  }

  void primaryActionGivesPressFeedbackWithoutLosingContrast() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    QPushButton button;
    button.setDefault(true);
    button.resize(100, 32);
    button.ensurePolished();
    const auto fill = [&] {
      const QImage image = button.grab().toImage();
      return image.pixelColor(image.rect().center());
    };
    const auto normal = fill();
    button.setAttribute(Qt::WA_UnderMouse);
    const QPoint center = button.rect().center();
    QMouseEvent move(QEvent::MouseMove, center, button.mapToGlobal(center),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&button, &move);
    const auto hover = fill();
    QCOMPARE(hover, theme.chrome("ButtonPrimaryHover"));
    if (theme.highContrast()) {
      const QImage image = button.grab().toImage();
      QCOMPARE(image.pixelColor(0, image.height() / 2),
               theme.chrome("ButtonHoverBorder"));
    } else {
      QVERIFY(normal != hover);
    }
    button.setDown(true);
    const auto pressed = fill();
    QVERIFY(pressed != normal && pressed != hover);
    QCOMPARE(pressed, theme.chrome("ButtonPrimaryPressed"));
    for (const auto &color : {normal, hover, pressed})
      QVERIFY(contrast(theme.chrome("ButtonPrimaryText"), color) >=
              (theme.highContrast() ? 7.0 : 4.5));
  }

  void aToolButtonThatIsOnTakesAQuietGray_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void aToolButtonThatIsOnTakesAQuietGray() {
    // A toggle that is on, and a button whose menu is open, fill with a
    // neutral gray a step beyond the hover gray, under a label at 7:1: the
    // selection blue was too loud there.
    QFETCH(bool, dark);
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] { theme.setMode(Theme::Mode::Dark); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    const QColor fill = theme.chrome(QStringLiteral("ToolButtonChecked"));
    const QColor hover = theme.chrome(QStringLiteral("ToolBarHover"));
    const QColor window = theme.chrome(QStringLiteral("Window"));
    const int spread = std::max({fill.red(), fill.green(), fill.blue()}) -
                       std::min({fill.red(), fill.green(), fill.blue()});
    QVERIFY2(spread <= 12, qPrintable(fill.name()));
    QVERIFY2(contrast(fill, window) > contrast(hover, window),
             qPrintable(QStringLiteral("%1 against %2 on %3")
                            .arg(fill.name(), hover.name(), window.name())));
    QVERIFY(contrast(theme.chrome(QStringLiteral("ToolButtonCheckedText")),
                     fill) >= 7.0);
  }

  void highContrastThemesReadClearly_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void highContrastThemesReadClearly() {
    QFETCH(bool, dark);
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] { theme.setMode(Theme::Mode::Dark); });
    theme.setMode(dark ? Theme::Mode::HighContrastDark
                       : Theme::Mode::HighContrastLight);
    QVERIFY(theme.highContrast());
    QCOMPARE(theme.dark(), dark);
    QCOMPARE(Theme::modeName(theme.mode()),
             dark ? QStringLiteral("dark") : QStringLiteral("light"));
    // A translucent color is composited over its surface first; a tint
    // \p under text, over the surface \p under itself sits on.
    const auto check = [&](const char *ink, const char *surface, qreal least,
                           const char *under = nullptr) {
      QColor behind = theme.chrome(QLatin1String(surface));
      if (under)
        behind = over(behind, theme.chrome(QLatin1String(under)));
      const qreal value = contrast(theme.chrome(QLatin1String(ink)), behind);
      QVERIFY2(value >= least,
               qPrintable(QStringLiteral("%1 on %2: %3:1, under %4:1")
                              .arg(QLatin1String(ink), QLatin1String(surface))
                              .arg(value, 0, 'f', 2)
                              .arg(least)));
    };
    // Text, at the 7:1 of WCAG's enhanced contrast.
    for (const auto &[ink, surface] : {std::pair{"WindowText", "Window"},
                                       {"Text", "Base"},
                                       {"Text", "Input"},
                                       {"MenuText", "Menu"},
                                       {"ButtonText", "Button"},
                                       {"ButtonPrimaryText", "ButtonPrimary"},
                                       {"TabActiveText", "TabActive"},
                                       {"TabInactiveText", "TabBar"},
                                       {"TabHoverText", "TabHover"},
                                       {"StatusBarText", "StatusBar"},
                                       {"TitleBarText", "TitleBar"},
                                       {"MenuBarText", "MenuBar"},
                                       {"HeaderText", "HeaderBackground"},
                                       {"ToolTipText", "ToolTipBase"},
                                       {"DockTitleText", "DockTitle"},
                                       {"QuickStartTitle", "QuickStartSide"}})
      check(ink, surface, 7.0);
    // Highlighted and hovered items keep their text at 7:1 on their tint.
    check("MenuSelectionText", "MenuSelection", 7.0, "Menu");
    check("ListSelectionText", "ListSelection", 7.0, "Base");
    check("Text", "Hover", 7.0, "Base");
    check("ToolButtonCheckedText", "ToolButtonChecked", 7.0);
    // Secondary text, links and selections, at the 4.5:1 of the minimum.
    for (const auto &[ink, surface] :
         {std::pair{"SecondaryText", "Window"},
          {"PlaceholderText", "Input"},
          {"Link", "Base"},
          {"HighlightedText", "Highlight"},
          {"QuickStartSelectionText", "QuickStartSelection"}})
      check(ink, surface, 4.5);
    // WCAG exempts what cannot be used; Visual Studio Code's disabled gray is
    // 4:1 on the light theme's white, still legible.
    check("DisabledText", "Window", 3.0);
    // Every line and outline, at the 3:1 of non-text contrast.
    for (const auto &[line, surface] :
         {std::pair{"Border", "Window"},
          {"InputBorder", "Input"},
          {"Focus", "Window"},
          {"CheckboxBorder", "CheckboxBackground"},
          {"MenuSeparator", "Menu"},
          {"MenuSelectionBorder", "Menu"},
          {"MenuBarSelectionBorder", "MenuBar"},
          {"StatusBarBorder", "StatusBar"},
          {"TabSeparator", "TabBar"},
          {"TabActiveBorder", "TabActive"},
          {"ListSelectionBorder", "Base"},
          {"ToolBarHoverBorder", "ToolBar"},
          {"ButtonHoverBorder", "Window"},
          {"ButtonPrimaryBorder", "Window"},
          {"DockSeparator", "Window"},
          {"WindowEdge", "Window"},
          {"Separator", "ToolBar"},
          {"ScrollbarSliderActive", "Base"}})
      check(line, surface, 3.0);
    // The analysis views' text on their surfaces.
    const auto view = [&](ColorRole ink, ColorRole surface, qreal least) {
      const qreal value = contrast(theme.color(ink), theme.color(surface));
      QVERIFY2(value >= least,
               qPrintable(QStringLiteral("view role %1 on %2: %3:1")
                              .arg(int(ink))
                              .arg(int(surface))
                              .arg(value, 0, 'f', 2)));
    };
    view(ColorRole::ListingPlain, ColorRole::ListingBackground, 7.0);
    view(ColorRole::CodeDefault, ColorRole::CodeBackground, 7.0);
    view(ColorRole::HexByte, ColorRole::HexBackground, 7.0);
    view(ColorRole::ListingSelectionText, ColorRole::ListingSelection, 7.0);
    view(ColorRole::HexCurrentText, ColorRole::HexCurrent, 7.0);
    // The same syntax and metadata checks run across all four palettes
    // in analysisTextKeepsContrastOnCurrentAndLinkedRows.
    view(ColorRole::ListingCurrentLineBorder, ColorRole::ListingBackground,
         3.0);
    view(ColorRole::ListingHighlightBorder, ColorRole::ListingBackground, 3.0);
    // The cursor's highlight outlines a word and leaves its syntax colors on
    // the view's own background.
    QCOMPARE(theme.color(ColorRole::ListingHighlight).alpha(), 0);
  }

  void highContrastFollowsTheDesktop() {
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] { theme.setMode(Theme::Mode::Dark); });
    theme.setMode(Theme::Mode::Dark);
    theme.setChoice(Theme::Choice::System);
    using platform::DesktopContrast;
    // A desktop that asks for high contrast gets the high contrast theme of
    // its brightness, whatever its color scheme says.
    theme.followDesktop(Qt::ColorScheme::Light, DesktopContrast::HighDark);
    QCOMPARE(theme.mode(), Theme::Mode::HighContrastDark);
    QCOMPARE(theme.chrome(QStringLiteral("Window")), QColor(Qt::black));
    theme.followDesktop(Qt::ColorScheme::Unknown, DesktopContrast::HighLight);
    QCOMPARE(theme.mode(), Theme::Mode::HighContrastLight);
    QCOMPARE(theme.chrome(QStringLiteral("Window")), QColor(Qt::white));
    // Turning high contrast off returns to the scheme's theme.
    theme.followDesktop(Qt::ColorScheme::Dark, DesktopContrast::Normal);
    QCOMPARE(theme.mode(), Theme::Mode::Dark);
    // A high contrast theme chosen by name stays.
    theme.setChoice(Theme::Choice::HighContrastLight);
    QCOMPARE(QSettings().value(QStringLiteral("appearance/theme")).toString(),
             QStringLiteral("hc-light"));
    theme.followDesktop(Qt::ColorScheme::Dark, DesktopContrast::HighDark);
    QCOMPARE(theme.mode(), Theme::Mode::HighContrastLight);
    QCOMPARE(Theme::choiceFromName(QStringLiteral("hc-dark")),
             Theme::Choice::HighContrastDark);
    // Only a high contrast theme adds its style sheet, which keeps an outline
    // around every menu bar item.
    const QString overlay =
        QStringLiteral("QMenuBar::item { border: 1px solid transparent");
    QVERIFY(qApp->styleSheet().contains(overlay));
    theme.setMode(Theme::Mode::Light);
    QVERIFY(!qApp->styleSheet().contains(overlay));
  }

  void highContrastOutlinesWhatOthersFill_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void highContrastOutlinesWhatOthersFill() {
    QFETCH(bool, dark);
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] { theme.setMode(Theme::Mode::Dark); });
    theme.setMode(dark ? Theme::Mode::HighContrastDark
                       : Theme::Mode::HighContrastLight);
    {
      QMenu menu;
      menu.addAction(QStringLiteral("First"));
      auto *highlighted = menu.addAction(QStringLiteral("Second"));
      menu.ensurePolished();
      menu.resize(menu.sizeHint());
      menu.setActiveAction(highlighted);
      const QImage image = menu.grab().toImage();
      const QRect row = menu.actionGeometry(highlighted);
      const qreal dpr = image.devicePixelRatio();
      const auto at = [&](int x, int y) {
        return image.pixelColor(qRound(x * dpr), qRound(y * dpr));
      };
      // The highlighted item keeps the menu's color, at most tinted, and takes
      // an outline along its middle row's ends.
      const QColor outline =
          theme.chrome(QStringLiteral("MenuSelectionBorder"));
      const QColor tint = over(theme.chrome(QStringLiteral("MenuSelection")),
                               theme.chrome(QStringLiteral("Menu")));
      const int middle = row.top() + row.height() / 2;
      QCOMPARE(at(row.left(), middle), outline);
      // The menu snaps the far edge, not the start of the last logical
      // pixel. At 150% the latter can already be inside the highlight.
      QCOMPARE(image.pixelColor(qRound((row.right() + 1) * dpr) - 1,
                                qRound(middle * dpr)),
               outline);
      QVERIFY(withinTolerance(at(row.left() + 2, middle), tint, 1));
      // Its text stays legible on the tint.
      qreal best = 1;
      for (int y = row.top() + 3; y <= row.bottom() - 3; ++y)
        for (int x = row.left() + 3; x <= row.right() - 3; ++x)
          best = std::max(best, contrast(at(x, y), tint));
      QVERIFY2(best >= 7, qPrintable(QString::number(best)));
    }
    // The views' highlight of the word under the cursor, and of search
    // matches, outlines the word and keeps the background.
    {
      QImage canvas(40, 20, QImage::Format_ARGB32);
      const QColor background = theme.color(ColorRole::ListingBackground);
      canvas.fill(background);
      QPainter painter(&canvas);
      paintHighlight(painter, QRectF(4.5, 2, 20.25, 16),
                     ColorRole::ListingHighlight);
      painter.end();
      const QColor outline = theme.color(ColorRole::ListingHighlightBorder);
      QCOMPARE(canvas.pixelColor(4, 10), outline);
      QCOMPARE(canvas.pixelColor(12, 2), outline);
      QCOMPARE(canvas.pixelColor(24, 10), outline);
      QCOMPARE(canvas.pixelColor(12, 10), background);
    }
    // A list's selected row takes one outline around all its cells, with its
    // text in the list's color.
    QStandardItemModel model(3, 2);
    for (int row = 0; row < model.rowCount(); ++row)
      for (int column = 0; column < model.columnCount(); ++column)
        model.setItem(row, column, new QStandardItem(QStringLiteral("Cell")));
    QTreeView view;
    view.setModel(&model);
    view.setRootIsDecorated(false);
    view.header()->hide();
    view.resize(320, 120);
    view.setColumnWidth(0, 160);
    view.selectionModel()->select(model.index(1, 0),
                                  QItemSelectionModel::Select |
                                      QItemSelectionModel::Rows);
    // Item delegates draw a selected row's own text in this color.
    view.ensurePolished();
    QCOMPARE(view.palette().color(QPalette::HighlightedText),
             theme.chrome(QStringLiteral("ListSelectionText")));
    const QImage image = view.grab().toImage();
    const QPoint origin = view.viewport()->mapTo(&view, QPoint());
    const qreal dpr = image.devicePixelRatio();
    const auto at = [&](const QPoint &point) {
      return image.pixelColor(qFloor((point.x() + origin.x() + 0.5) * dpr),
                              qFloor((point.y() + origin.y() + 0.5) * dpr));
    };
    const QRect first = view.visualRect(model.index(1, 0));
    const QRect second = view.visualRect(model.index(1, 1));
    const QColor outline = theme.chrome(QStringLiteral("ListSelectionBorder"));
    // Qt paints a one-logical-pixel style sheet border over the selection.
    // At 125% even the most covered pixel can be only 3/4 border. Compare
    // its actual coverage rather than accepting an arbitrary nearby color.
    const auto tint = over(theme.chrome(QStringLiteral("ListSelection")),
                           theme.chrome(QStringLiteral("Base")));
    const auto horizontalEdge = [&](QPoint point) {
      const qreal start = (point.y() + origin.y()) * dpr;
      const qreal pixel = qFloor(start + dpr / 2);
      const qreal coverage = qMin(start + dpr, pixel + 1) - qMax(start, pixel);
      if (coverage == 1)
        return at(point) == outline;
      QColor stroke = outline;
      stroke.setAlphaF(coverage);
      return withinTolerance(at(point), over(stroke, tint), 1);
    };
    const int middle = first.center().y();
    QVERIFY(horizontalEdge(QPoint(first.center().x(), first.top())));
    QVERIFY(horizontalEdge(QPoint(second.center().x(), second.bottom())));
    QCOMPARE(at(QPoint(first.left(), middle)), outline);
    QCOMPARE(at(QPoint(second.right(), middle)), outline);
    QVERIFY(at(QPoint(first.right(), middle)) != outline);
    QVERIFY(at(QPoint(second.left(), middle)) != outline);
  }

  void messageBoxesKeepSmallStatusIcons() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    const int side = ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
    for (const auto mode :
         {Theme::Mode::Light, Theme::Mode::Dark, Theme::Mode::HighContrastLight,
          Theme::Mode::HighContrastDark}) {
      theme.setMode(mode);
      for (const auto kind :
           {QMessageBox::Question, QMessageBox::Warning, QMessageBox::Critical,
            QMessageBox::Information}) {
        QMessageBox box(kind, QStringLiteral("Layouts"),
                        QStringLiteral("Workspace"), QMessageBox::Ok);
        box.ensurePolished();
        QCOMPARE(box.icon(), kind);
        QCOMPARE(box.iconPixmap().deviceIndependentSize(), QSizeF(side, side));
        const auto captures =
            qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
        if (kind == QMessageBox::Critical && !captures.isEmpty()) {
          box.setWindowTitle(QStringLiteral("Save project"));
          box.setText(QStringLiteral("Could not save the project."));
          box.setInformativeText(QStringLiteral("The folder is read-only."));
          box.show();
          QVERIFY(QTest::qWaitForWindowExposed(&box));
          QVERIFY(box.grab().save(captures + "/critical-" +
                                  QString::number(int(mode)) + ".png"));
        }
      }
    }
  }

  void messageBoxKeepsItsQuestionBelowTheTitleOnThemeChange_data() {
    QTest::addColumn<bool>("chooseYes");
    QTest::newRow("keep-cancel") << false;
    QTest::newRow("tab-to-yes") << true;
  }

  void messageBoxKeepsItsQuestionBelowTheTitleOnThemeChange() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode::Light);
    QMessageBox box(QMessageBox::Question, QStringLiteral("Save layout"),
                    QStringLiteral("Replace layout?"),
                    QMessageBox::Yes | QMessageBox::Cancel);
    box.setDefaultButton(QMessageBox::Cancel);
    auto font = box.font();
    font.setPixelSize(24);
    box.setFont(font);
    box.show();
    QVERIFY(QTest::qWaitForWindowExposed(&box));
    QFETCH(bool, chooseYes);
    auto *answer = qobject_cast<QPushButton *>(
        box.button(chooseYes ? QMessageBox::Yes : QMessageBox::Cancel));
    QVERIFY(answer);
    if (chooseYes)
      answer->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(answer->hasFocus());
    QVERIFY(answer->isDefault());
    auto *bar = box.findChild<TitleBar *>(Qt::FindDirectChildrenOnly);
    auto *text = box.findChild<QLabel *>("qt_msgbox_label");
    auto *glyph = box.findChild<QLabel *>("qt_msgboxex_icon_label");
    QVERIFY(bar && text && glyph);
    QCOMPARE_GE(glyph->height(), text->fontMetrics().height());
    const auto margins = box.contentsMargins();
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::HighContrastLight,
          Theme::Mode::HighContrastDark, Theme::Mode::Light}) {
      theme.setMode(mode);
      QCOMPARE(box.contentsMargins(), margins);
      QVERIFY(text->geometry().top() > bar->geometry().bottom());
      // QMessageBox reports its configured default even when Return
      // would press a different, temporarily focused auto-default button.
      QCOMPARE(box.standardButton(box.defaultButton()), QMessageBox::Cancel);
      QCOMPARE(box.focusWidget(), answer);
      QVERIFY(answer->isDefault());
    }
    QTest::keyClick(&box, Qt::Key_Return);
    QCOMPARE(box.clickedButton(), answer);
  }

  void messageBoxFitsTheDetailsToggle() {
    QMessageBox box(QMessageBox::Critical, QStringLiteral("Save"),
                    QStringLiteral("Cannot save."), QMessageBox::Ok);
    box.setDetailedText(QStringLiteral("Destination unavailable."));
    box.show();
    QVERIFY(QTest::qWaitForWindowExposed(&box));
    const auto buttons = box.buttons();
    QCOMPARE(buttons.size(), 2);
    auto *toggle = buttons.first() == box.button(QMessageBox::Ok)
                       ? buttons.last()
                       : buttons.first();
    QVERIFY(toggle->width() >= toggle->sizeHint().width());
    toggle->click();
    QVERIFY(box.isVisible());
    QVERIFY(toggle->width() >= toggle->sizeHint().width());
  }

  void emptyResultsKeepTheTextInShortViews() {
    const auto capture = [](const QIcon &mark, int height) {
      QListView view;
      auto *hint = emptyStateLabel(view, QStringLiteral("No results"), mark);
      hint->show();
      view.resize(320, height);
      view.show();
      return hint->grab().toImage();
    };
    const auto mark = icon(QStringLiteral("keyboard"));
    const QImage plain = capture({}, 220);
    const QImage marked = capture(mark, 220);
    QCOMPARE(marked.size(), plain.size());
    QVERIFY(marked != plain);
    // A decorative glyph must give way to the text, never move it.
    const auto row = plain.rect().adjusted(0, plain.height() / 2, 0, 0);
    QCOMPARE(marked.copy(row), plain.copy(row));
    QCOMPARE(capture(mark, 54), capture({}, 54));
  }

  void emptyTableKeepsALineBetweenHeaderAndScrollBar() {
    QStandardItemModel model(0, 2);
    QTableView table;
    table.setModel(&model);
    table.verticalHeader()->hide();
    table.setColumnWidth(0, 440);
    auto *empty = emptyStateLabel(table, QStringLiteral("No results"));
    empty->show();
    table.resize(320, table.minimumSizeHint().height());
    table.show();
    QVERIFY(QTest::qWaitForWindowExposed(&table));
    QVERIFY(table.horizontalScrollBar()->isVisible());
    QVERIFY(empty->height() >= empty->heightForWidth(empty->width()));
  }

  void fileDialogDistinguishesProjectsAndInputs() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QFileDialog dialog(nullptr, QString(), root.path());
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    dialog.ensurePolished();
    const auto *provider = dialog.iconProvider();
    QCOMPARE(provider, fileIcons());
    // These are hints from the name, not a request to open or parse the file.
    QCOMPARE(
        provider->icon(QFileInfo(root.filePath("demo.exe.NDDB"))).cacheKey(),
        rowIcon("pack_database").cacheKey());
    for (const auto &[name, glyph] : {std::pair{"sample.BIN", "bytes"},
                                      {"example.dylib", "type_libraries"},
                                      {"module.pdb", "symbol_file"},
                                      {"sample.map", "map_file"},
                                      {"plain", "file"},
                                      {"sample.nddb.backup", "file"}})
      QCOMPARE(provider->icon(QFileInfo(root.filePath(name))).cacheKey(),
               icon(glyph).cacheKey());
    const auto folder = root.filePath(QStringLiteral("notes.bin"));
    QVERIFY(QDir().mkdir(folder));
    QCOMPARE(provider->icon(QFileInfo(folder)).cacheKey(),
             rowIcon("folder").cacheKey());
    const auto standard = [&](QStyle::StandardPixmap pixmap) {
      return dialog.style()->standardIcon(pixmap, nullptr, &dialog).cacheKey();
    };
    QCOMPARE(standard(QStyle::SP_DirClosedIcon), rowIcon("folder").cacheKey());
    QCOMPARE(standard(QStyle::SP_DirOpenIcon), rowIcon("open").cacheKey());
    QCOMPARE(standard(QStyle::SP_DialogOpenButton), icon("open").cacheKey());
  }

  void chooserRecognizesPlacesByPathNotName() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto *provider = fileIcons();
    const auto home = rowIcon("place_home");
    QVERIFY(!home.isNull());
    QCOMPARE(provider->icon(QFileInfo(QDir::homePath())).cacheKey(),
             home.cacheKey());
    QCOMPARE(qApp->style()->standardIcon(QStyle::SP_DirHomeIcon).cacheKey(),
             home.cacheKey());
    QStringList seen{QDir::homePath()};
    for (const auto &[where, glyph] :
         {std::pair{QStandardPaths::DesktopLocation, "computer"},
          std::pair{QStandardPaths::DocumentsLocation, "place_documents"},
          std::pair{QStandardPaths::DownloadLocation, "place_downloads"}}) {
      const auto path = QStandardPaths::writableLocation(where);
      if (!seen.contains(path) && QFileInfo(path).isDir()) {
        QCOMPARE(provider->icon(QFileInfo(path)).cacheKey(),
                 rowIcon(glyph).cacheKey());
        seen.append(path);
      }
    }
    // A project can contain a 'Downloads' directory of its own.
    QVERIFY(QDir(root.path()).mkdir("Downloads"));
    QCOMPARE(provider->icon(QFileInfo(root.filePath("Downloads"))).cacheKey(),
             rowIcon("folder").cacheKey());
  }

  void fileLocationUsesTextOnlyWhenClosed() {
    QTest::failOnWarning(QRegularExpression("^QPainter::begin:"));
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QFileDialog dialog(nullptr, QString(), root.path());
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    auto *path = dialog.findChild<QComboBox *>("lookInCombo");
    QVERIFY(path);
    dialog.ensurePolished();
    const int row = path->currentIndex();
    QVERIFY(row >= 0);
    QVERIFY(!path->currentText().isEmpty());
    QVERIFY(!path->itemIcon(row).isNull());
    const auto label = path->grab().toImage();
    const auto other = icon("bookmark");
    path->setItemIcon(row, other);
    // Rows still own icons. Only the closed field shows just the path.
    QCOMPARE(path->itemIcon(row).cacheKey(), other.cacheKey());
    QCOMPARE(path->view()->iconSize(), QSize(16, 16));
    QCOMPARE(path->grab().toImage(), label);
  }

  void fileDetailsKeepNamesReadableAndResizable() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QFile file(root.filePath("Reading notes.md"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    QFileDialog dialog(nullptr, QString(), root.path());
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    const auto original = dialog.saveState();
    const auto restore = qScopeGuard([&] { dialog.restoreState(original); });
    dialog.setViewMode(QFileDialog::Detail);
    auto *view = dialog.findChild<QTreeView *>("treeView");
    QVERIFY(view);
    dialog.show();
    QTRY_VERIFY(view->isVisible());
    QTRY_VERIFY(view->model()->rowCount(view->rootIndex()) > 0);
    auto *header = view->header();
    for (int i = 1; i < header->count(); ++i)
      header->showSection(i);
    // A wide Places pane or a long file type must not leave just the icon.
    const int room = view->fontMetrics().horizontalAdvance("Reading notes.md") +
                     ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
    view->setFixedWidth(2 * room);
    QTRY_VERIFY(view->viewport()->width() <= 2 * room);
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QTRY_VERIFY(view->columnWidth(0) >= room);
    QCOMPARE(header->sectionResizeMode(0), QHeaderView::Interactive);
    const int chosen = view->columnWidth(0) + 35;
    view->setColumnWidth(0, chosen);
    QVERIFY(QDir(root.path()).mkdir("Subfolder"));
    QTRY_COMPARE(view->model()->rowCount(view->rootIndex()), 2);
    QCoreApplication::processEvents();
    QCOMPARE(view->columnWidth(0), chosen);
    view->setFixedWidth(900);
    QTRY_COMPARE(header->length(), view->viewport()->width());
    QVERIFY(view->columnWidth(0) > chosen);
  }

  void fileDialogSeparatesPlacesFromFiles_data() { addThemeChoices(); }

  void fileDialogSeparatesPlacesFromFiles() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QList<QUrl> places;
    for (auto name : {"Projects", "Examples", "Recent work", "Documents"}) {
      const auto folder = root.filePath(name);
      QVERIFY(QDir().mkdir(folder));
      places << QUrl::fromLocalFile(folder);
    }
    for (auto name : {"Canvas.bin", "Shapes.obj", "Project notes.md"}) {
      QFile sample(root.filePath(QStringLiteral("Projects/") + name));
      QVERIFY(sample.open(QIODevice::WriteOnly));
    }
    QFileDialog dialog(nullptr, "Open file", root.filePath("Projects"));
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    const auto original = dialog.saveState();
    const auto reset = qScopeGuard([&] { dialog.restoreState(original); });
    dialog.setViewMode(QFileDialog::Detail);
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setSidebarUrls(places);
    dialog.resize(810, 520);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QTreeView *>("treeView");
    QVERIFY(list && list->isVisible());
    auto *sidebar = dialog.findChild<QListView *>("sidebar");
    QVERIFY(sidebar && sidebar->model()->rowCount() >= 2);
    sidebar->setCurrentIndex(sidebar->model()->index(0, 0));
    QTRY_COMPARE(list->model()->rowCount(list->rootIndex()), 3);
    QTest::mouseMove(
        sidebar->viewport(),
        sidebar->visualRect(sidebar->model()->index(1, 0)).center());
    QCoreApplication::processEvents();
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      QVERIFY(dialog.grab().save(captures + "/picker-" +
                                 QTest::currentDataTag() + ".png"));
    }
    // Navigation belongs to the dialog; files keep the document surface.
    const auto paper = [](QAbstractItemView *view) {
      const auto image = view->viewport()->grab().toImage();
      return image.pixelColor(image.width() / 2, image.height() - 5);
    };
    QCOMPARE(paper(sidebar), theme.chrome("Window"));
    QCOMPARE(paper(list), theme.chrome("Base"));
    const auto firstFile = list->model()->index(0, 0, list->rootIndex());
    QVERIFY(sidebar->sizeHintForRow(0) > list->visualRect(firstFile).height());
  }

  void fileDialogFitsItsPlacesOnce() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto folder = root.filePath(QStringLiteral("Shared documents"));
    QVERIFY(QDir().mkdir(folder));
    QFileDialog dialog(nullptr, QString(), root.path());
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    // Qt remembers the sidebar separately from the workbench settings.
    const auto original = dialog.saveState();
    const auto restore = qScopeGuard([&] { dialog.restoreState(original); });
    dialog.setSidebarUrls({QUrl::fromLocalFile(folder)});
    auto *places = dialog.findChild<QListView *>("sidebar");
    QVERIFY(places);
    auto *split = qobject_cast<QSplitter *>(places->parentWidget());
    QVERIFY(split);
    // Start narrow, regardless of the width Qt remembered last time.
    split->setSizes({places->minimumSizeHint().width(), dialog.width()});
    dialog.show();
    QTRY_VERIFY(places->isVisible());
    auto *back = dialog.findChild<QToolButton *>("backButton");
    auto *forward = dialog.findChild<QToolButton *>("forwardButton");
    QVERIFY(back && forward);
    QCOMPARE(back->iconSize(), QSize(14, 14));
    QCOMPARE(back->size(), QSize(28, 28));
    QTRY_COMPARE(qAbs(forward->x() - back->x()), 28);
    const int needed = places->sizeHintForColumn(0);
    QVERIFY(needed > 0);
    QVERIFY(places->viewport()->width() >= needed);
    QVERIFY(places->width() < split->widget(1)->width());

    // Do not fight a user making more room for the file list.
    split->setSizes({places->minimumSizeHint().width(), dialog.width()});
    const int chosen = places->width();
    QVERIFY(chosen < needed);
    dialog.hide();
    dialog.show();
    QCOMPARE(places->width(), chosen);
  }

  void referencesPointTheWayWithoutSqueezingTheSymbol_data() {
    addControlThemes();
  }

  void referencesPointTheWayWithoutSqueezingTheSymbol() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView view(session, space, ChooserKind::CrossReferences);
    auto &model = view.model();
    model.setLocalRows({QJsonObject{{"from", "0x10"}, {"to", "0x30"}},
                        QJsonObject{{"from", "0x30"}, {"to", "0x10"}},
                        QJsonObject{{"from", "0x20"}, {"to", "0x20"}},
                        QJsonObject{{"from", "0x20"}}});
    const auto glyph = [&](int row) {
      return model.index(row, 0)
          .data(Qt::DecorationRole)
          .value<QIcon>()
          .cacheKey();
    };
    QCOMPARE(glyph(0), rowIcon("up").cacheKey());
    QCOMPARE(glyph(1), rowIcon("down").cacheKey());
    for (int row : {2, 3}) {
      QVERIFY(model.index(row, 0).data().toString().isEmpty());
      QCOMPARE(glyph(row), rowIcon("xrefs").cacheKey());
    }
    auto *table = view.table();
    view.resize(700, 240);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    // None of these four fields sorts. Clicking a heading must not
    // display a sort arrow for an order the worker never applied.
    QVERIFY(!table->header()->isSortIndicatorShown());
    QVERIFY(!table->header()->sectionsClickable());
    const int name = table->columnWidth(2);
    const int address = table->columnWidth(3);
    view.resize(940, 240);
    QTRY_VERIFY(table->columnWidth(2) > name);
    QCOMPARE(table->columnWidth(3), address);

    // Under pressure elide the high digits, not the low ones beyond
    // the viewport. Restore the full address as soon as it fits.
    auto *header = table->header();
    const int leastName =
        std::max(header->defaultSectionSize(), header->sectionSizeHint(2));
    const int smallAddress = (header->sectionSizeHint(3) + address) / 2;
    const int chrome = view.width() - table->viewport()->width();
    view.resize(chrome + table->columnWidth(0) + table->columnWidth(1) +
                    leastName + smallAddress,
                view.height());
    QCoreApplication::processEvents();
    QVERIFY(table->columnWidth(3) >= header->sectionSizeHint(3));
    QVERIFY(table->columnWidth(3) < address);
    QCOMPARE(table->horizontalScrollBar()->maximum(), 0);
    view.resize(940, 240);
    QTRY_COMPARE(table->columnWidth(3), address);
    table->setColumnWidth(2, name);
    view.resize(820, 240);
    QCOMPARE(table->columnWidth(2), name);
    QCOMPARE(table->header()->sectionResizeMode(2), QHeaderView::Interactive);

    // Tightening the window must not leave the selected target behind
    // the scroll bar. Do not bring it back after scrolling away by hand.
    const auto current = model.index(3, 0);
    table->setCurrentIndex(current);
    const auto row = table->visualRect(current);
    const int cut = table->viewport()->height() - row.center().y();
    QVERIFY(row.isValid() && cut > row.height() / 2);
    view.resize(view.width(), view.height() - cut);
    QTRY_VERIFY(table->visualRect(current).bottom() <
                table->viewport()->height());
    QVERIFY(table->visualRect(current).top() >= 0);
    QCOMPARE(table->currentIndex(), current);
    table->verticalScrollBar()->setValue(0);
    QVERIFY(table->visualRect(current).bottom() >= table->viewport()->height());
    view.resize(view.width(), view.height() - row.height());
    QCoreApplication::processEvents();
    QCOMPARE(table->verticalScrollBar()->value(), 0);
    QCOMPARE(table->currentIndex(), current);
  }

  void resizeKeepsAVisibleReportTargetWithoutMovingAcross() {
    QStandardItemModel model(5, 3);
    ReportTable table(nullptr, &model, "resizeTarget");
    table.resize(420, 340);
    table.setColumnWidth(2, table.width());
    table.selectRow(4);
    table.show();
    QVERIFY(QTest::qWaitForWindowExposed(&table));
    auto *across = table.horizontalScrollBar();
    const int offset = across->maximum();
    QVERIFY(offset > 0);
    across->setValue(offset);
    const auto current = table.currentIndex();
    QCOMPARE(current.row(), 4);
    auto visible = [&] {
      const auto row = table.visualRect(current);
      return row.top() >= 0 && row.bottom() < table.viewport()->height();
    };
    QVERIFY(visible());
    table.resize(table.width(), table.height() - table.viewport()->height() +
                                    3 * table.rowHeight(0));
    QTRY_VERIFY(visible());
    QCOMPARE(table.currentIndex(), current);
    QCOMPARE(across->value(), offset);
    table.scrollToTop();
    QVERIFY(!visible());
    table.resize(table.width(), table.height() - table.rowHeight(0));
    QCoreApplication::processEvents();
    QCOMPARE(table.verticalScrollBar()->value(), 0);
  }

  void narrowChoosersShowTheMatchWithoutChangingTheValue_data() {
    addControlThemes();
  }

  void narrowChoosersShowTheMatchWithoutChangingTheValue() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    // A row icon is not a filter hit, even at high contrast.
    for (auto role : {"RowIconList", "RowIconSearch", "RowIconNavigation"})
      QVERIFY(!withinTolerance(theme.chrome(role), theme.chrome("FilterMatch"),
                               12));
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    const QString full =
        QStringLiteral("Controller").repeated(12) + "Preview<Item>";
    for (const auto kind : {ChooserKind::Functions, ChooserKind::Strings}) {
      ChooserView view(session, space, kind);
      auto *table = view.table();
      view.resize(nameOnlyWidth(view) + 42, 220);
      view.show();
      QVERIFY(QTest::qWaitForWindowExposed(&view));
      view.setFilterText(QStringLiteral("pREview"));
      auto &model = view.model();
      QTRY_COMPARE(model.filter(), QStringLiteral("pREview"));
      model.setLocalRows({QJsonObject{
          {"display_name", full}, {"text", full}, {"address", "0x1800"}}});
      const auto cell = model.index(0, kind == ChooserKind::Strings ? 3 : 0);
      table->setCurrentIndex(cell);
      QVERIFY(view.selectedText().contains(full));
      QVERIFY(!table->fontMetrics()
                   .elidedText(full, Qt::ElideRight,
                               table->columnWidth(cell.column()))
                   .contains("Preview"));
      const auto showsHit = [&] {
        const auto image =
            table->viewport()->grab(table->visualRect(cell)).toImage();
        // Skip the symbol on the leading edge. Probe the actual painted
        // hit, not the full value which is available at every width.
        const auto ink = theme.chrome("FilterMatch");
        const int skip =
            qCeil((table->iconSize().width() + 8) * image.devicePixelRatio());
        for (int y = 0; y < image.height(); ++y)
          for (int x = skip; x < image.width() - skip; ++x)
            if (withinTolerance(image.pixelColor(x, y), ink, 12))
              return true;
        return false;
      };
      QVERIFY(showsHit());
      table->clearSelection();
      QVERIFY(showsHit());
      // Rows from the preceding search remain during debounce, not its
      // accents. A new query must not light up those old rows either.
      view.setFilterText(QStringLiteral("Controller"));
      QVERIFY(!showsHit());
      QCOMPARE(cell.data().toString(), full);
    }
  }

  void longResultsKeepTheMatchedText() {
    const QFontMetricsF metrics(qApp->font());
    const QString prefix = QStringLiteral("DocumentHistory").repeated(5);
    const QString suffix = QStringLiteral("Deployment").repeated(5);
    const QString title = prefix + "Preview" + suffix;
    const qreal width = metrics.horizontalAdvance("…oryPreviewDeplo…");
    for (auto mode : {Qt::ElideRight, Qt::ElideMiddle}) {
      const auto plain = metrics.elidedText(title, mode, width);
      QVERIFY(!plain.contains("Preview"));
      QCOMPARE(filterExcerpt(title, {}, metrics, width, mode), plain);
      QCOMPARE(filterExcerpt(title, {"other"}, metrics, width, mode), plain);
      const auto hit =
          filterExcerpt(title, {"pREview", "other"}, metrics, width, mode);
      QVERIFY(hit.contains("Preview"));
      QVERIFY(hit.startsWith(QChar(0x2026)) && hit.endsWith(QChar(0x2026)));
      QVERIFY(metrics.horizontalAdvance(hit) <= width);
      // If even the hit between two ellipses won't fit, keep the name's
      // identity rather than returning the same partial hit for every row.
      const auto tiny = metrics.horizontalAdvance("…Preview…") - 1;
      QCOMPARE(filterExcerpt(title, {"Preview"}, metrics, tiny, mode),
               metrics.elidedText(title, mode, tiny));
      const QString tail = prefix + "PreviewCard";
      QVERIFY(filterExcerpt(tail, {"preview"}, metrics, width, mode)
                  .endsWith("PreviewCard"));
    }
  }

  void commandPickerUsesOneSurface_data() { addControlThemes(); }
  void commandPickerUsesOneSurface() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    theme.apply();

    QDialog popup(nullptr, Qt::Popup | Qt::FramelessWindowHint);
    popup.setObjectName("commandPalette");
    QListWidget list(&popup);
    list.resize(300, 110);
    list.addItem("Open");
    list.setCurrentRow(0);
    list.ensurePolished();
    const auto row = list.visualItemRect(list.item(0));
    const auto paper = theme.chrome("Window");
    const auto frame = list.viewport()->grab().toImage();
    const auto at = [&](QPoint p) {
      return frame.pixelColor(p * frame.devicePixelRatio());
    };
    QCOMPARE(at(QPoint(row.center().x(), row.bottom() + 5)), paper);
    if (!theme.highContrast()) {
      QCOMPARE(at(row.center()), theme.chrome("ListSelection"));
      QCOMPARE(at(row.topLeft()), paper);
    }
    const auto single = keyHintSize(list.fontMetrics(), "J");
    QVERIFY(single.width() >= single.height());
    const auto chord = keyHintSize(list.fontMetrics(), "Ctrl+Shift+P");
    QCOMPARE(chord.height(), single.height());
    QVERIFY(chord.width() > single.width());
    const auto capImage = [chord](Qt::LayoutDirection direction) {
      QImage image(chord, QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::transparent);
      QPainter painter(&image);
      painter.setLayoutDirection(direction);
      paintKeyHint(painter, image.rect(), QStringLiteral("⌘F"), Qt::gray);
      painter.end();
      return image;
    };
    QCOMPARE(capImage(Qt::RightToLeft), capImage(Qt::LeftToRight));

    // A literal comma and a multi-stroke chord are two alternatives,
    // regardless of punctuation in their native labels.
    const auto labels = shortcutLabels(
        {QKeySequence(Qt::CTRL | Qt::Key_Comma),
         QKeySequence(Qt::CTRL | Qt::Key_K, Qt::CTRL | Qt::Key_U)});
    QCOMPARE(labels.size(), 2);
    const QSize group = keyHintsSize(list.fontMetrics(), labels);
    const auto first = keyHintSize(list.fontMetrics(), labels.first());
    const auto last = keyHintSize(list.fontMetrics(), labels.last());
    QVERIFY(group.width() > first.width() + last.width());
    const auto groupImage = [&](Qt::LayoutDirection direction) {
      QImage image(group, QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::transparent);
      QPainter painter(&image);
      painter.setFont(list.font());
      paintKeyHints(painter, image.rect(), labels, direction, Qt::gray);
      painter.end();
      return image;
    };
    const auto ltr = groupImage(Qt::LeftToRight);
    const auto rtl = groupImage(Qt::RightToLeft);
    QCOMPARE(ltr.copy(QRect(QPoint(), first)),
             rtl.copy(QRect(QPoint(group.width() - first.width(), 0), first)));
    QCOMPARE(ltr.copy(QRect(QPoint(group.width() - last.width(), 0), last)),
             rtl.copy(QRect(QPoint(), last)));
    QCOMPARE(ltr.pixelColor(first.width(), group.height() / 2).alpha(), 0);

    const auto match = theme.chrome("FilterMatch");
    for (const auto &surface : {paper, theme.chrome("Base")})
      for (auto role : {"ListSelection", "Hover", "MenuSelection"})
        QVERIFY(contrast(match, over(theme.chrome(role), surface)) >=
                (theme.highContrast() ? 7.0 : 4.5));

    // The shortcut sits on a second, tinted surface. Check the painted ink
    // on an unselected command, not the list's text against the window.
    list.setItemDelegate(new SecondaryTextDelegate(
        std::nullopt, &list, SecondaryTextDelegate::Hint::Shortcut));
    auto *entry = new QListWidgetItem("Find", &list);
    entry->setData(SecondaryTextDelegate::SecondaryTextRole, "Ctrl+Shift+P");
    const QRect bounds = list.visualItemRect(entry);
    const auto image = list.viewport()->grab().toImage();
    const auto cap = over(theme.chrome("KeyHint"), paper);
    qreal strongest = 1;
    const int end =
        bounds.right() -
        ::neverd::limits::gui_config::kSecondaryTextDelegateSecondaryMargin;
    // Skip the edge of the keycap, including its high-contrast outline.
    for (int y = bounds.center().y() - 3; y <= bounds.center().y() + 3; ++y)
      for (int x = end - chord.width() + 4; x < end - 3; ++x)
        strongest = std::max(
            strongest,
            contrast(image.pixelColor(QPoint(x, y) * image.devicePixelRatio()),
                     cap));
    QVERIFY2(strongest >= 4.5, qPrintable(QString::number(strongest)));
  }

  void outputCommandFocusStaysQuiet_data() { addControlThemes(); }

  void outputCommandFocusStaysQuiet() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    QWidget row;
    auto *layout = new QHBoxLayout(&row);
    auto *other = new QLineEdit;
    auto *command = new QLineEdit;
    command->setObjectName("outputCommand");
    layout->addWidget(other);
    layout->addWidget(command, 1);
    row.show();
    QVERIFY(QTest::qWaitForWindowExposed(&row));
    other->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(other->hasFocus());
    const auto bounds = command->geometry();
    const auto color = [command](int y) {
      const auto image = command->grab().toImage();
      return image.pixelColor(image.width() / 2,
                              qRound(y * image.devicePixelRatio()));
    };
    if (!theme.highContrast())
      QCOMPARE(color(0), theme.chrome("Input"));
    command->setFocus(Qt::ShortcutFocusReason);
    QTRY_VERIFY(command->hasFocus());
    QCOMPARE(command->geometry(), bounds);
    if (theme.highContrast()) {
      QCOMPARE(color(0), theme.chrome("FieldFocus"));
    } else {
      const auto fill = color(3);
      QCOMPARE(color(0), theme.chrome("InputBorder"));
      QVERIFY(contrast(color(0), fill) < 2.0);
      QVERIFY(contrast(theme.chrome("PlaceholderText"), fill) >= 4.5);
      if (theme.dark())
        QVERIFY(luminance(fill) > luminance(theme.chrome("Input")));
    }
  }

  void listRowsUseSmallIconsByDefault() {
    // The command palette and file completions leave iconSize() unset.
    // Check the size the view actually passes to the row delegate.
    struct List : QListView {
      using QListView::initViewItemOption;
    };
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    for (const auto mode :
         {Theme::Mode::Light, Theme::Mode::Dark, Theme::Mode::HighContrastLight,
          Theme::Mode::HighContrastDark}) {
      theme.setMode(mode);
      theme.apply();
      List list;
      list.ensurePolished();
      const int side =
          ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
      QStyleOptionViewItem row;
      list.initViewItemOption(&row);
      QCOMPARE(row.decorationSize, QSize(side, side));

      list.setIconSize(QSize(2 * side, 2 * side));
      list.initViewItemOption(&row);
      QCOMPARE(row.decorationSize, list.iconSize());
    }
  }

  void subviewsShareOneQuietSelection_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("dark") << true;
    QTest::newRow("light") << false;
  }

  void subviewsShareOneQuietSelection() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);

    const QColor fill = theme.chrome("ListSelection");
    const QColor text = theme.chrome("ListSelectionText");
    const QColor base = theme.chrome("Base");
    QVERIFY2(fill.hsvSaturationF() < 0.20, qPrintable(fill.name()));
    QVERIFY(contrast(fill, base) > contrast(theme.chrome("Hover"), base));
    QVERIFY(contrast(text, fill) >= 7.0);
    const QColor cube = theme.chrome("RowIconList");
    QVERIFY(contrast(cube, fill) >= 3.0);
    QVERIFY(contrast(theme.chrome("IconNavigation"), fill) >= 3.0);
    // Adjacent subviews must stand out from the quiet Functions column
    // without competing with the names in their own rows.
    for (const auto *role : {"IconNavigation", "IconLibrary", "IconSearch",
                             "IconEdit", "IconTransform", "IconFolder"}) {
      const QColor ink =
          theme.chrome(QStringLiteral("Row") + QLatin1String(role));
      QVERIFY2(contrast(ink, fill) >= 3.0, role);
      QVERIFY2(contrast(ink, base) > contrast(cube, base), role);
      // Keep repeated glyphs quieter than the corresponding command.
      const auto command = theme.chrome(QLatin1String(role));
      QVERIFY2(contrast(ink, base) < contrast(command, base), role);
      QVERIFY2(contrast(ink, base) < contrast(theme.chrome("Text"), base),
               role);
    }

    QStandardItemModel model;
    auto *parent = new QStandardItem(QStringLiteral("start"));
    parent->appendRow(new QStandardItem(QStringLiteral("child")));
    model.appendRow(parent);
    const QModelIndex index = model.index(0, 0);
    const auto check = [&](QAbstractItemView &view) {
      view.setModel(&model);
      view.resize(320, 120);
      view.selectionModel()->select(index, QItemSelectionModel::Select);
      view.ensurePolished();
      const QImage image = view.grab().toImage();
      const QRect row = view.visualRect(index);
      QVERIFY(row.isValid());
      const auto at = [&](int x) {
        return image.pixelColor(
            view.viewport()->mapTo(&view, QPoint(x, row.center().y())) *
            image.devicePixelRatio());
      };
      QCOMPARE(at(row.right() - 6), fill);
      QCOMPARE(view.palette().highlightedText().color(), text);
      // Tree indentation must not leave a strip of text-selection blue.
      if (row.left() > 0)
        QCOMPARE(at(1), fill);
    };
    for (auto name : {"exportsList", "functionsList", "focusFunctionsList"}) {
      QTreeView tree;
      tree.setObjectName(QLatin1String(name));
      check(tree);
    }
    QListView list;
    check(list);
    QTableView table;
    check(table);
  }

  void recentFileBadgesStayDistinctOnSelection() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    QHash<QString, QString> roles;
#define NEVERD_RECENT_FORMAT(Magic, Label, Badge)                              \
  roles.insert(QStringLiteral(Label), QStringLiteral(#Badge));
#define NEVERD_RECENT_DATABASE(Label, Badge)                                   \
  NEVERD_RECENT_FORMAT(, Label, Badge)
#define NEVERD_RECENT_BINARY(Label, Badge) NEVERD_RECENT_FORMAT(, Label, Badge)
#define NEVERD_RECENT_MISSING(Label, Badge) NEVERD_RECENT_FORMAT(, Label, Badge)
#include "RecentFormats.def"
    // A missing path is not a saved project (amber).
    QCOMPARE(roles.value(QStringLiteral("?")), QStringLiteral("IconError"));
    for (auto mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
      theme.setMode(mode);
      const auto selected = theme.chrome("QuickStartSelection");
      QCOMPARE(selected, theme.chrome("ListSelection"));
      QSet<QRgb> formats;
      for (const auto *label : {"ELF", "PE", "MACH", "NDDB", "BIN"}) {
        const auto ink = theme.chrome(roles.value(QLatin1String(label)));
        QVERIFY2(ink.isValid(), label);
        // BIN must not look disabled alongside the other formats.
        QVERIFY2(ink.hsvSaturationF() >= 0.20, label);
        formats.insert(ink.rgb());
      }
      QCOMPARE(formats.size(), 5);
      for (const auto &role : roles) {
        const auto ink = theme.chrome(role);
        for (const auto &surface :
             {theme.chrome("Base"), theme.chrome("Hover"), selected})
          QVERIFY2(contrast(ink, surface) >= 4.5, qPrintable(role));
      }
    }
  }

  void repeatedFunctionIconsLeaveTheTabAndSpecialRowsAlone() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Functions);
    auto rows = functionRows(3);
    for (const auto &[at, flag] :
         {std::pair{1, "library"}, std::pair{2, "thunk"}}) {
      auto row = rows.at(at).toObject();
      row.insert(QLatin1String(flag), true);
      rows[at] = row;
    }
    // The worker calls a thunk into a library a thunk in Names, even
    // when both flags are set in Functions.
    rows.append(QJsonObject{{"thunk", true}, {"library", true}});
    auto &model = list.model();
    model.setLocalRows(rows);
    ChooserModel names(session, space, ChooserKind::Names);
    names.setLocalRows({QJsonObject{{"kind", "function"}},
                        QJsonObject{{"kind", "library"}},
                        QJsonObject{{"kind", "thunk"}}});
    const auto glyph = [&](int i) {
      return model.index(i, 0).data(Qt::DecorationRole).value<QIcon>();
    };
    const auto plain = glyph(0);
    const auto tab = icon(QStringLiteral("functions"));
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      const auto cube = plain.pixmap(32, 32).toImage();
      const auto header = tab.pixmap(32, 32).toImage();
      QVERIFY(!cube.isNull());
      QCOMPARE(cube.createAlphaMask(), header.createAlphaMask());
      QCOMPARE(cube == header, theme.highContrast());
      QCOMPARE(glyph(1).cacheKey(), icon("function_library").cacheKey());
      QCOMPARE(glyph(2).cacheKey(), icon("function_thunk").cacheKey());
      QCOMPARE(glyph(3).cacheKey(), glyph(2).cacheKey());
      for (int i = 0; i < names.rowCount(); ++i) {
        auto name = names.index(i, 0);
        QCOMPARE(name.data(Qt::DecorationRole).value<QIcon>().cacheKey(),
                 glyph(i).cacheKey());
        QCOMPARE(name.data(Qt::ForegroundRole),
                 model.index(i, 0).data(Qt::ForegroundRole));
        QCOMPARE(names.index(i, 2).data(Qt::ForegroundRole).value<QColor>(),
                 theme.color(ColorRole::ChooserMetadata));
      }
      // The glyph distinguishes the kind. Leave the row fill to hover
      // and selection, even with adjacent library and import functions.
      for (int row : {1, 2})
        for (int col = 0; col < model.columnCount(); ++col)
          QVERIFY(!model.index(row, col).data(Qt::BackgroundRole).isValid());
    }
  }

  void commandsKeepAccessKeysOutOfCaptions() {
    QCOMPARE(withoutMnemonic("Save && &Close"), QString("Save & Close"));
    QCOMPARE(withoutMnemonic("Jump to function (&F)..."),
             QString("Jump to function..."));
    QCOMPARE(commandTitle("跳转到函数(&F)..."), QString("跳转到函数"));
    QCOMPARE(commandTitle("跳转到函数…（&F）"), QString("跳转到函数"));
    QCOMPARE(commandTitle("Go to &name…"), QString("Go to name"));
    QCOMPARE(commandTitle("R&&D (F)"), QString("R&D (F)"));
  }

  void workbenchCommandsHaveQuietDistinctTones() {
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, choice = theme.choice()] { theme.setChoice(choice); });
    for (auto mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
      theme.setMode(mode);
      const auto file = theme.chrome("IconFile");
      const auto search = theme.chrome("IconSearch");
      const auto view = theme.chrome("IconView");
      QVERIFY(file != view && view != search && file != search);
      // A supporting command is less colorful, not half-disabled.
      const auto supporting = theme.chrome("IconInline");
      QVERIFY(supporting.hsvSaturationF() < view.hsvSaturationF());
      for (const auto *surface : {"ToolBar", "ToolBarHover", "Window"})
        QVERIFY2(contrast(supporting, theme.chrome(surface)) >= 4.5, surface);
      // Measure a whole stroke of each rendered family. List-row ink
      // alone is too faint on a pressed button in the dark toolbar.
      for (const auto &[name, use] : {std::pair{"jump_function", IconUse::Jump},
                                      {"search_bytes", IconUse::Family},
                                      {"graph", IconUse::Family},
                                      {"hex", IconUse::Family},
                                      {"exports", IconUse::Family},
                                      {"imports", IconUse::Family}}) {
        const auto image = icon(name, use).pixmap(64, 64).toImage();
        QColor ink;
        for (int y = 0; y < image.height() && !ink.isValid(); ++y)
          for (int x = 0; x < image.width(); ++x)
            if (image.pixelColor(x, y).alpha() == 255) {
              ink = image.pixelColor(x, y);
              break;
            }
        QVERIFY2(ink.isValid(), name);
        QVERIFY2(contrast(ink, theme.chrome("ToolBar")) >=
                     (theme.dark() ? 5.8 : 4.0),
                 name);
        for (const auto *surface : {"ToolBarHover", "ToolButtonChecked"})
          QVERIFY2(contrast(ink, theme.chrome(surface)) >=
                       (theme.dark() ? 4.2 : 3.1),
                   name);
      }
      // Most commands start disabled. Keep thin strokes on the empty
      // toolbar recognizable, without matching the available actions.
      const auto disabled =
          icon("save").pixmap(QSize(16, 16), 1.0, QIcon::Disabled).toImage();
      int peak = 0;
      for (int y = 0; y < disabled.height(); ++y)
        for (int x = 0; x < disabled.width(); ++x)
          peak = std::max(peak, qAlpha(disabled.pixel(x, y)));
      QVERIFY(peak >= 100 && peak < 128);
      const auto warning = theme.chrome("IconWarning");
      QVERIFY(file.saturation() < warning.saturation());
      // A folder is warmer than Save, but never as vivid as an alert.
      for (const auto *role : {"IconFolder", "RowIconFolder"}) {
        const auto ink = theme.chrome(role);
        QVERIFY2(ink.red() > ink.green() && ink.green() > ink.blue(), role);
        QVERIFY2(ink.saturation() < warning.saturation(), role);
      }
      for (const auto *role :
           {"IconFile", "IconFolder", "IconSearch", "IconSettings",
            "IconNavigation", "IconView", "IconTransform", "IconEdit",
            "IconAnalysis", "IconLibrary", "IconList"}) {
        const auto color = theme.chrome(role);
        // Thin strokes must still read as colored next to neutral labels.
        QVERIFY2(color.hsvSaturationF() >= 0.22, role);
        QVERIFY2(contrast(color, theme.chrome("ToolBar")) >= 4.0, role);
        QVERIFY2(contrast(color, theme.chrome("ListSelection")) >= 3.0, role);
      }
    }
  }

  void fieldsAndCheckedOptionsStayDistinctFromCommands() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    for (auto mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
      theme.setMode(mode);
      const auto input = theme.chrome("TextField");
      for (const auto *role : {"InputBorder", "FieldHover"})
        QVERIFY(theme.chrome(role).saturationF() < 0.10);
      const auto cue = theme.chrome("FieldFocus");
      QVERIFY(cue.blue() > cue.green() && cue.green() > cue.red());
      QVERIFY(cue.saturationF() < theme.chrome("Focus").saturationF());
      const auto checked = theme.chrome("CheckboxChecked");
      QVERIFY(input != theme.chrome("Button"));
      QVERIFY(checked != theme.chrome("ButtonPrimary"));
      QVERIFY(contrast(QColor(Qt::white), checked) >= 4.5);
      QVERIFY(contrast(theme.chrome("CheckboxCheckedBorder"),
                       theme.chrome("Window")) >= 3.0);
      QVERIFY(contrast(theme.chrome("FieldFocus"), input) >= 3.0);
      QLineEdit field;
      field.ensurePolished();
      const auto hint = field.palette().color(QPalette::PlaceholderText);
      QCOMPARE(hint, theme.chrome("PlaceholderText"));
      QVERIFY(contrast(hint, input) >= 4.5);
      QVERIFY(contrast(theme.chrome("SecondaryText"), theme.chrome("Window")) >=
              4.5);
    }
  }

  void addressesSupportTheNameWithoutLosingContrast() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserModel model(session, space, ChooserKind::Functions);
    QJsonArray rows = functionRows(2);
    auto library = rows.at(1).toObject();
    library.insert("library", true);
    rows[1] = library;
    model.setLocalRows(rows);
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      const auto page = theme.chrome("Base");
      const auto address =
          model.index(0, 2).data(Qt::ForegroundRole).value<QColor>();
      QCOMPARE(address, theme.color(ColorRole::ChooserMetadata));
      QVERIFY(contrast(address, page) >= 4.5);
      QVERIFY(!model.index(0, 0).data(Qt::ForegroundRole).isValid());
      QCOMPARE(model.index(1, 0).data(Qt::ForegroundRole).value<QColor>(),
               theme.color(ColorRole::ListingLibraryName));
      for (int i = 1; i < model.columnCount(); ++i)
        QCOMPARE(model.index(1, i).data(Qt::ForegroundRole).value<QColor>(),
                 address);
      if (theme.highContrast())
        QCOMPARE(address, theme.chrome("Text"));
      else
        QVERIFY(contrast(address, page) < contrast(theme.chrome("Text"), page));
      const auto gutter = theme.color(ColorRole::ArrowsBackground);
      for (auto role : {ColorRole::ArrowJump, ColorRole::ArrowConditional})
        QVERIFY(contrast(theme.color(role), gutter) >= 3.0);
    }
  }

  void restingScrollThumbKeepsBothEdgesDraggable() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    struct Bar : QScrollBar {
      using QScrollBar::initStyleOption;
      using QScrollBar::QScrollBar;
    };
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      for (auto orientation : {Qt::Horizontal, Qt::Vertical}) {
        Bar bar(orientation);
        const bool vertical = orientation == Qt::Vertical;
        bar.resize(vertical ? QSize(12, 240) : QSize(240, 12));
        bar.setRange(0, 100);
        bar.setPageStep(25);
        bar.setValue(50);
        bar.ensurePolished();
        QStyleOptionSlider opt;
        bar.initStyleOption(&opt);
        const auto thumb = bar.style()->subControlRect(
            QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSlider, &bar);
        const auto across = [&](int i) {
          return vertical ? QPoint(i, thumb.center().y())
                          : QPoint(thumb.center().x(), i);
        };
        for (int edge : {0, 11})
          QCOMPARE(bar.style()->hitTestComplexControl(QStyle::CC_ScrollBar,
                                                      &opt, across(edge), &bar),
                   QStyle::SC_ScrollBarSlider);
        const auto image = bar.grab().toImage();
        const qreal dpr = image.devicePixelRatio();
        const QColor ink = image.pixelColor(thumb.center() * dpr);
        const int margin = theme.highContrast() ? 0 : 2;
        for (int i = 0; i < 12; ++i) {
          const QPointF center = (QPointF(across(i)) + QPointF(0.5, 0.5)) * dpr;
          const QPoint pixel(qFloor(center.x()), qFloor(center.y()));
          QCOMPARE(image.pixelColor(pixel) == ink,
                   i >= margin && i < 12 - margin);
        }
      }
    }
  }

  void selectedRowsKeepTheirIconColorOnLight() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] {
      theme.setChoice(choice);
      theme.apply();
    });
    theme.setMode(Theme::Mode::Light);
    theme.apply();
    // Whether \p pixel is \p ink laid over \p fill with at least a quarter of
    // its strength, as the antialiased edge of a thin stroke is: it lies on the
    // line from the fill to the ink.
    const auto isInk = [](QRgb pixel, QRgb fill, QRgb ink) {
      const double seen[3] = {double(qRed(pixel) - qRed(fill)),
                              double(qGreen(pixel) - qGreen(fill)),
                              double(qBlue(pixel) - qBlue(fill))};
      const double full[3] = {double(qRed(ink) - qRed(fill)),
                              double(qGreen(ink) - qGreen(fill)),
                              double(qBlue(ink) - qBlue(fill))};
      const double length =
          full[0] * full[0] + full[1] * full[1] + full[2] * full[2];
      if (length < 1)
        return false;
      const double along =
          (seen[0] * full[0] + seen[1] * full[1] + seen[2] * full[2]) / length;
      double off = 0;
      for (int i = 0; i < 3; ++i)
        off += (seen[i] - along * full[i]) * (seen[i] - along * full[i]);
      return along >= 0.25 && off <= 36;
    };
    for (auto kind : {ChooserKind::Functions, ChooserKind::Imports}) {
      const bool functions = kind == ChooserKind::Functions;
      const auto *name = functions ? "functionsList" : "importsList";
      const QRgb group =
          theme.chrome(functions ? "RowIconList" : "RowIconNavigation").rgb();
      Session session(QStringLiteral("unused-worker"));
      AddressSpace space;
      ChooserView list(session, space, kind);
      list.table()->setObjectName(QLatin1String(name));
      list.model().setLocalRows(
          functions ? functionRows(3)
                    : QJsonArray{QJsonObject{{"name", "puts"},
                                             {"address", "0x1000"}}});
      list.resize(360, 160);
      list.show();
      QVERIFY(QTest::qWaitForWindowExposed(&list));
      const QModelIndex first = list.table()->model()->index(0, 0);
      list.table()->selectionModel()->select(
          first, QItemSelectionModel::Select | QItemSelectionModel::Rows);
      QCoreApplication::processEvents();
      const QImage image =
          list.table()->viewport()->grab().toImage().convertToFormat(
              QImage::Format_RGB32);
      const qreal dpr = image.devicePixelRatio();
      const QRect cell = list.table()->visualRect(first);
      const QRect iconArea(qRound(cell.left() * dpr), qRound(cell.top() * dpr),
                           qRound(24 * dpr), qRound(cell.height() * dpr));
      // The corner of the row is its fill.
      const QRgb fill = image.pixel(iconArea.left(), iconArea.top());
      int pixels = 0;
      for (int y = iconArea.top(); y <= iconArea.bottom(); ++y)
        for (int x = iconArea.left(); x <= iconArea.right(); ++x)
          pixels += isInk(image.pixel(x, y), fill, group);
      QVERIFY2(pixels > 0, name);
    }
  }

  void deviceBoxesPaintAsStyleSheetsAtWholeScales_data() {
    QTest::addColumn<QString>("rule");
    QTest::addColumn<QSize>("size");
    QTest::addColumn<QColor>("fill");
    QTest::addColumn<QColor>("border");
    QTest::addColumn<int>("edges");
    QTest::addColumn<int>("radius");
    QTest::addColumn<qreal>("scale");
    const int all = Qt::TopEdge | Qt::LeftEdge | Qt::RightEdge | Qt::BottomEdge;
    const QColor none;
    const QColor faint = QColor::fromRgba(0x660E639Cu);
    struct Box {
      const char *name;
      QSize size;
      QColor fill, border;
      int edges, radius;
    };
    const Box boxes[] = {
        {"field", {120, 24}, QColor(0xFFFFFF), QColor(0xCECECE), all, 2},
        {"tool-hover", {24, 24}, QColor(0xE1E1E1), none, all, 3},
        {"editor", {120, 60}, QColor(0xFFFFFF), none, 0, 2},
        {"tool-focus", {24, 22}, none, QColor(0x0090F1), all, 3},
        {"check", {16, 16}, QColor(0xFFFFFF), QColor(0x919191), all, 3},
        {"radio", {16, 16}, QColor(0x007ACC), QColor(0x007ACC), all, 8},
        {"card", {300, 80}, QColor(0xFFFFFF), QColor(0xE5E5E5), all, 6},
        {"faint-fill", {75, 26}, faint, none, all, 2},
        {"faint-border", {60, 20}, QColor(0xFFFFFF), faint, all, 2},
        {"menu", {180, 120}, QColor(0x252526), QColor(0x454545), all, 0},
        {"heading",
         {90, 22},
         QColor(0xF3F3F3),
         QColor(0xE5E5E5),
         Qt::RightEdge | Qt::BottomEdge,
         0},
        {"status",
         {300, 22},
         QColor(0x007ACC),
         QColor(0xE5E5E5),
         Qt::TopEdge,
         0}};
    for (const Box &box : boxes)
      for (const qreal scale : {1.0, 2.0}) {
        QString rule =
            QStringLiteral("QWidget { background: %1; border: none; ")
                .arg(box.fill.isValid() ? box.fill.name(QColor::HexArgb)
                                        : QStringLiteral("none"));
        const std::pair<Qt::Edge, const char *> sides[] = {
            {Qt::TopEdge, "top"},
            {Qt::RightEdge, "right"},
            {Qt::BottomEdge, "bottom"},
            {Qt::LeftEdge, "left"}};
        for (const auto &[edge, side] : sides)
          if (box.edges & edge)
            rule +=
                QStringLiteral("border-%1: 1px solid %2; ")
                    .arg(QLatin1String(side),
                         box.border.isValid() ? box.border.name(QColor::HexArgb)
                                              : QStringLiteral("transparent"));
        if (box.radius)
          rule += QStringLiteral("border-radius: %1px; ").arg(box.radius);
        rule += QLatin1Char('}');
        QTest::newRow(qPrintable(
            QStringLiteral("%1-%2x").arg(QLatin1String(box.name)).arg(scale)))
            << rule << box.size << box.fill << box.border << box.edges
            << box.radius << scale;
      }
  }

  void deviceBoxesPaintAsStyleSheetsAtWholeScales() {
    QFETCH(QString, rule);
    QFETCH(QSize, size);
    QFETCH(QColor, fill);
    QFETCH(QColor, border);
    QFETCH(int, edges);
    QFETCH(int, radius);
    QFETCH(qreal, scale);
    // The workbench paints its controls' boxes itself; where every logical
    // pixel covers whole device pixels, a box is exactly the style sheet's.
    const auto canvas = [&] {
      QImage image((size + QSize(8, 8)) * scale,
                   QImage::Format_ARGB32_Premultiplied);
      image.setDevicePixelRatio(scale);
      image.fill(QColor(0x808080));
      return image;
    };
    QImage expected = canvas();
    QWidget styled;
    styled.setAttribute(Qt::WA_StyledBackground);
    styled.setStyleSheet(rule);
    styled.resize(size);
    styled.ensurePolished();
    styled.render(&expected, QPoint(4, 4), QRegion(), QWidget::RenderFlags());
    QImage actual = canvas();
    {
      QPainter painter(&actual);
      painter.translate(4, 4);
      // As Qt clips a widget's painting to the widget.
      painter.setClipRect(QRect(QPoint(), size));
      DeviceBox box;
      box.fill = fill;
      box.border = border.isValid() ? border : QColor(Qt::transparent);
      box.edges = Qt::Edges(edges);
      box.radius = radius;
      paintDeviceBox(painter, QRect(QPoint(), size), box);
    }
    QCOMPARE(actual, expected);
  }

  void controlsKeepTheirLinesOnDevicePixels_data() {
    QTest::addColumn<QString>("kind");
    QTest::addColumn<qreal>("scale");
    for (const char *kind :
         {"field", "button", "default", "check", "group", "heading", "tab"})
      for (const qreal scale : {1.0, 1.25, 1.5, 1.75})
        QTest::newRow(qPrintable(
            QStringLiteral("%1-%2x").arg(QLatin1String(kind)).arg(scale)))
            << QString::fromLatin1(kind) << scale;
  }

  void controlsKeepTheirLinesOnDevicePixels() {
    QFETCH(QString, kind);
    QFETCH(qreal, scale);
    Theme::instance().setMode(Theme::Mode::Light);
    Theme::instance().apply();
    const Theme &theme = Theme::instance();
    QWidget window;
    window.setAttribute(Qt::WA_StyledBackground);
    window.setStyleSheet(QStringLiteral("QWidget#surface { background: %1; }")
                             .arg(theme.chrome("Window").name()));
    window.setObjectName(QStringLiteral("surface"));
    window.resize(220, 120);
    // The control's box, in the window, and the colors a line across it may
    // take: the surface, the box's border and its fill.
    QWidget *control = nullptr;
    QRect box;
    QList<QColor> allowed = {theme.chrome("Window")};
    // Headings without labels, so only the header's own lines cross them.
    QStandardItemModel headings(0, 2);
    headings.setHorizontalHeaderLabels(
        {QStringLiteral(" "), QStringLiteral(" ")});
    if (kind == QLatin1String("field")) {
      control = new QLineEdit(&window);
      allowed << theme.chrome("InputBorder") << theme.chrome("TextField");
    } else if (kind == QLatin1String("button") ||
               kind == QLatin1String("default")) {
      auto *button = new QPushButton(&window);
      button->setDefault(kind == QLatin1String("default"));
      control = button;
      allowed << theme.chrome(button->isDefault() ? "ButtonPrimary"
                                                  : "ButtonBorder");
    } else if (kind == QLatin1String("check")) {
      control = new QCheckBox(&window);
      allowed << theme.chrome("CheckboxBorder")
              << theme.chrome("CheckboxBackground");
    } else if (kind == QLatin1String("group")) {
      control = new QGroupBox(&window);
      allowed << theme.chrome("Border");
    } else if (kind == QLatin1String("tab")) {
      // Tabs without labels, the first selected.
      auto *tabs = new QTabBar(&window);
      tabs->addTab(QStringLiteral(" "));
      tabs->addTab(QStringLiteral(" "));
      control = tabs;
      allowed << theme.chrome("TabBar") << theme.chrome("TabActive")
              << theme.chrome("TabHover") << theme.chrome("TabActiveBorder");
    } else {
      auto *view = new QTreeView(&window);
      view->setModel(&headings);
      control = view;
      allowed << theme.chrome("Border") << theme.chrome("HeaderBackground")
              << theme.chrome("Base");
    }
    // At rest: a field with focus takes the focus color's outline.
    control->setFocusPolicy(Qt::NoFocus);
    control->setGeometry(13, 17, 150, 60);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    if (auto *check = qobject_cast<QCheckBox *>(control)) {
      QStyleOptionButton option;
      option.initFrom(check);
      box = check->style()->subElementRect(QStyle::SE_CheckBoxIndicator,
                                           &option, check);
    } else if (auto *group = qobject_cast<QGroupBox *>(control)) {
      QStyleOptionGroupBox option;
      option.initFrom(group);
      option.subControls = QStyle::SC_GroupBoxFrame;
      box = group->style()->subControlRect(QStyle::CC_GroupBox, &option,
                                           QStyle::SC_GroupBoxFrame, group);
    } else if (auto *view = qobject_cast<QTreeView *>(control)) {
      box = view->header()->geometry();
    } else if (auto *tabs = qobject_cast<QTabBar *>(control)) {
      box = tabs->tabRect(0);
    } else {
      box = control->rect();
    }
    box.translate(control->pos());
    // Each logical offset puts the box at another quarter of a device pixel.
    for (int offset = 0; offset < 4; ++offset) {
      QImage image(QSize(240, 140) * scale,
                   QImage::Format_ARGB32_Premultiplied);
      image.setDevicePixelRatio(scale);
      image.fill(theme.chrome("Window"));
      window.render(&image, QPoint(offset, offset));
      const QRect device(
          QPoint(qFloor((box.left() + offset) * scale) - 2,
                 qFloor((box.top() + offset) * scale) - 2),
          QPoint(qCeil((box.right() + 1 + offset) * scale) + 1,
                 qCeil((box.bottom() + 1 + offset) * scale) + 1));
      const auto check = [&](QPoint pixel) {
        const QColor color = image.pixelColor(pixel);
        return std::any_of(
            allowed.begin(), allowed.end(),
            [&](const QColor &c) { return c.rgb() == color.rgb(); });
      };
      const int middleY = (device.top() + device.bottom()) / 2;
      const int middleX = (device.left() + device.right()) / 2;
      for (int x = device.left(); x <= device.right(); ++x)
        QVERIFY2(check({x, middleY}),
                 qPrintable(QStringLiteral("offset %1: %2 at (%3, %4)")
                                .arg(offset)
                                .arg(image.pixelColor(x, middleY).name())
                                .arg(x)
                                .arg(middleY)));
      for (int y = device.top(); y <= device.bottom(); ++y)
        QVERIFY2(check({middleX, y}),
                 qPrintable(QStringLiteral("offset %1: %2 at (%3, %4)")
                                .arg(offset)
                                .arg(image.pixelColor(middleX, y).name())
                                .arg(middleX)
                                .arg(y)));
    }
  }

  void controlsThatCannotActRecede_data() {
    QTest::addColumn<int>("mode");
    QTest::addColumn<QString>("kind");
    QTest::addColumn<qreal>("scale");
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight})
      for (const char *kind : {"button", "field"})
        for (const qreal scale : {1.0, 1.25})
          QTest::newRow(qPrintable(QStringLiteral("%1-%2-%3x")
                                       .arg(int(mode))
                                       .arg(QLatin1String(kind))
                                       .arg(scale)))
              << int(mode) << QString::fromLatin1(kind) << scale;
  }

  void controlsThatCannotActRecede() {
    QFETCH(int, mode);
    QFETCH(QString, kind);
    QFETCH(qreal, scale);
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] { theme.setMode(Theme::Mode::Dark); });
    theme.setMode(Theme::Mode(mode));
    theme.apply();
    const QColor surface = theme.chrome("Window");
    QWidget window;
    window.setAttribute(Qt::WA_StyledBackground);
    window.setStyleSheet(QStringLiteral("QWidget#surface { background: %1; }")
                             .arg(surface.name()));
    window.setObjectName(QStringLiteral("surface"));
    window.resize(220, 120);
    QWidget *control = kind == QLatin1String("field")
                           ? static_cast<QWidget *>(new QLineEdit(&window))
                           : new QPushButton(&window);
    control->setEnabled(false);
    control->setGeometry(13, 17, 150, 60);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QImage image(QSize(240, 140) * scale, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(scale);
    image.fill(surface);
    window.render(&image);
    // What the box may show: the surface, its plate, and its edge, which lies
    // on half the plate since a box fills to the middle of its border.
    const QColor fill = theme.chrome("ControlDisabled");
    const QColor line = theme.chrome("ControlDisabledBorder");
    const QColor plate = over(fill, surface);
    QColor half = fill;
    half.setAlphaF(fill.alphaF() / 2);
    const QColor edge = line.alpha() ? over(line, over(half, surface)) : plate;
    const QRect box = control->geometry();
    const QRect device(
        QPoint(qFloor(box.left() * scale) - 2, qFloor(box.top() * scale) - 2),
        QPoint(qCeil((box.right() + 1) * scale) + 1,
               qCeil((box.bottom() + 1) * scale) + 1));
    const QPoint middle = device.center();
    // Its lines lie on whole device pixels: no pixel across it is a blend.
    const auto known = [&](QPoint pixel) {
      const QColor color = image.pixelColor(pixel);
      return withinTolerance(color, surface, 1) ||
             withinTolerance(color, plate, 1) ||
             withinTolerance(color, edge, 1);
    };
    for (int x = device.left(); x <= device.right(); ++x)
      QVERIFY2(known({x, middle.y()}),
               qPrintable(QStringLiteral("%1 at (%2, %3)")
                              .arg(image.pixelColor(x, middle.y()).name())
                              .arg(x)
                              .arg(middle.y())));
    for (int y = device.top(); y <= device.bottom(); ++y)
      QVERIFY2(known({middle.x(), y}),
               qPrintable(QStringLiteral("%1 at (%2, %3)")
                              .arg(image.pixelColor(middle.x(), y).name())
                              .arg(middle.x())
                              .arg(y)));
    QVERIFY2(withinTolerance(image.pixelColor(middle), plate, 1),
             qPrintable(image.pixelColor(middle).name()));
    // The edge, where the theme draws one, is the first pixel of the box.
    int first = device.left();
    while (first < middle.x() &&
           withinTolerance(image.pixelColor(first, middle.y()), surface, 0))
      ++first;
    QVERIFY(first < middle.x());
    QVERIFY2(withinTolerance(image.pixelColor(first, middle.y()), edge, 1),
             qPrintable(image.pixelColor(first, middle.y()).name()));
    if (theme.highContrast()) {
      // An outline alone, at the 3:1 of non-text contrast.
      QCOMPARE(plate, surface);
      QVERIFY(contrast(edge, surface) >= 3.0);
      return;
    }
    // The disabled plate stays quieter than an enabled button's edge.
    QVERIFY2(contrast(plate, surface) >= 1.04,
             qPrintable(QString::number(contrast(plate, surface))));
    for (const QColor &part : {plate, edge})
      QVERIFY2(contrast(part, surface) <= 1.25,
               qPrintable(QString::number(contrast(part, surface))));
    QVERIFY(contrast(plate, surface) <
            contrast(theme.chrome("ButtonBorder"), surface));
  }

  void functionFactsAreSelectableButMissingSizesAreNotInputs() {
    FunctionEditDialog dialog(
        QJsonObject{{"name", "sample"}, {"purged_bytes", 0}},
        QStringLiteral(".text:0000000000401000"),
        QStringLiteral(".text:0000000000401040"));
    auto *name = dialog.findChild<QLineEdit *>("name");
    auto *purged = dialog.findChild<QLineEdit *>("purged");
    QVERIFY(name && purged);
    QVERIFY(name->isEnabled() && !name->isReadOnly() && name->hasFrame());
    QCOMPARE(purged->text(), QStringLiteral("0x0"));
    int known = 0, missing = 0;
    for (auto *field : dialog.findChildren<QLineEdit *>()) {
      if (field == name)
        continue;
      QVERIFY(field->isReadOnly() && !field->hasFrame());
      if (field->text().isEmpty()) {
        ++missing;
        QVERIFY(!field->isEnabled());
        QVERIFY(!field->placeholderText().isEmpty());
        QVERIFY(!field->toolTip().isEmpty());
      } else {
        ++known;
        QVERIFY(field->isEnabled());
        field->selectAll();
        QCOMPARE(field->selectedText(), field->text());
      }
    }
    QCOMPARE(known, 3);
    QCOMPARE(missing, 3);
    QVERIFY(dialog.changedAttributes().isEmpty());
  }

  void exportKeepsItsFieldsAndActionsAtMinimumSize_data() {
    addControlThemes();
  }

  void exportKeepsItsFieldsAndActionsAtMinimumSize() {
    QFETCH(int, mode);
    Theme::instance().setMode(Theme::Mode(mode));
    Theme::instance().apply();
    Session session(QStringLiteral("unused-worker"));
    ExportDataDialog dialog(session, 1, 0);
    auto *format = dialog.findChild<QComboBox *>("exportFormat");
    auto *start = dialog.findChild<QLineEdit *>("exportStart");
    auto *end = dialog.findChild<QLineEdit *>("exportEnd");
    auto *save = dialog.findChild<QPushButton *>("exportSave");
    auto *status = dialog.findChild<QLabel *>("exportStatus");
    QVERIFY(format && start && end && save && status);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    // A pending status change can accidentally repair the button row's
    // minimum width. Resize after the initial validation has finished.
    QTRY_VERIFY(status->text().contains("valid address range"));
    // The form can wrap a label above its field. A translated command can
    // be wider than the standard button even after that row has wrapped.
    save->setText("Save to another file...");
    for (auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      dialog.setLayoutDirection(direction);
      // Exercise the actual resize limit, not only the layout's hint.
      dialog.resize(1, 1);
      QTRY_VERIFY(save->width() >= save->sizeHint().width());
      const QWidget *fields[] = {start, end, format};
      for (const auto *field : fields)
        QVERIFY(field->height() >= field->minimumSizeHint().height());
      QVERIFY(dialog.contentsRect().contains(
          save->mapTo(&dialog, save->rect().bottomRight())));
    }
  }

  void exportAccentFollowsTheFormatEvenWithoutAPreview() {
    Session session(QStringLiteral("unused-worker"));
    ExportDataDialog dialog(session, 1, 0);
    auto *format = dialog.findChild<QComboBox *>("exportFormat");
    auto *copy = dialog.findChild<QPushButton *>("exportCopy");
    auto *save = dialog.findChild<QPushButton *>("exportSave");
    auto *status = dialog.findChild<QLabel *>("exportStatus");
    auto *preview = dialog.findChild<QPlainTextEdit *>("exportPreview");
    QVERIFY(format && copy && save && status && preview);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QVERIFY(copy->property("mainAction").toBool());
    QVERIFY(!save->property("mainAction").toBool());
    QTRY_VERIFY(status->text().contains("valid address range"));
    const auto error = status->text();
    QCOMPARE(status->textFormat(), Qt::PlainText);
    QVERIFY(status->geometry().bottom() < preview->geometry().top());
    format->setCurrentIndex(format->count() - 1); // Raw bytes (file only)
    QVERIFY(!copy->property("mainAction").toBool());
    QVERIFY(save->property("mainAction").toBool());
    QVERIFY(!save->isEnabled() && !copy->isEnabled());
    QCOMPARE(status->text(), error);
    format->setCurrentIndex(0);
    QVERIFY(copy->property("mainAction").toBool());
    QVERIFY(!save->property("mainAction").toBool());
    for (auto *button : dialog.findChildren<QPushButton *>())
      QVERIFY(!button->isDefault() && !button->autoDefault());
  }

  void operatorGraphUsesThemeColors() {
    auto &palette = Theme::instance();
    const auto choice = palette.choice();
    const auto restore = qScopeGuard([&] { palette.setChoice(choice); });
    palette.setMode(Theme::Mode::Dark);
    ModelScanDialog dialog(QString{}, nullptr);
    auto *tree = dialog.findChild<QTreeWidget *>("modelEvidence");
    auto *view = dialog.findChild<QGraphicsView *>("modelOperatorGraph");
    QVERIFY(tree && view);
    auto *row = new QTreeWidgetItem(tree, {"Example"});
    row->setData(0, Qt::UserRole,
                 QJsonDocument::fromJson(R"({
      "node_count": 2, "nodes": [
        {"id":"a","op_type":"Input"},
        {"id":"b","op_type":"Output","input_edges":[{"node":"a"}]}
      ]})")
                     .object());
    tree->setCurrentItem(row);
    auto *scene = view->scene();
    QCOMPARE(scene->items().size(), 5);
    // Changing theme must not rebuild the graph and lose the selection.
    for (auto *item : scene->items())
      if (qgraphicsitem_cast<QGraphicsLineItem *>(item))
        item->setSelected(true);
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      palette.setMode(mode);
      QCOMPARE(scene->selectedItems().size(), 1);
      for (auto *item : scene->items()) {
        if (auto *box = qgraphicsitem_cast<QGraphicsRectItem *>(item))
          QCOMPARE(box->pen().color(),
                   palette.color(ColorRole::GraphNodeBorder));
        if (auto *line = qgraphicsitem_cast<QGraphicsLineItem *>(item))
          QCOMPARE(line->pen().color(),
                   palette.color(ColorRole::GraphEdgeNormal));
        if (auto *text = qgraphicsitem_cast<QGraphicsSimpleTextItem *>(item))
          QCOMPARE(text->brush(), dialog.palette().brush(QPalette::Text));
      }
    }
  }

  void connectionCatalogDistinguishesHoverFromSelection_data() {
    subviewsShareOneQuietSelection_data();
  }

  void connectionCatalogDistinguishesHoverFromSelection() {
    QFETCH(bool, dark);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Session session(QStringLiteral("/unused/neverd-worker"));
    McpConnectionManager client;
    GuiSessionBroker broker;
    ConnectionsDialog dialog(session, client, broker);
    auto *list = dialog.findChild<QListWidget *>("mcpCatalog");
    auto *hint = dialog.findChild<QLabel *>("mcpCatalogHint");
    QVERIFY(list && hint);
    dialog.resize(800, 550);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    hint->hide();
    list->addItems({"one", "two", "three"});
    list->setCurrentRow(1);
    list->setFocus(Qt::TabFocusReason);
    const auto center = [&](int i) {
      return list->visualItemRect(list->item(i)).center();
    };
    QTRY_VERIFY(list->viewport()->rect().contains(center(2)));
    const QPoint target = center(2);
    QHoverEvent hover(QEvent::HoverMove, target,
                      list->viewport()->mapToGlobal(target), target);
    QApplication::sendEvent(list->viewport(), &hover);
    const auto image = list->grab().toImage();
    const auto fill = [&](int i) {
      return image.pixelColor(list->viewport()->mapTo(list, center(i)) *
                              image.devicePixelRatio());
    };
    QVERIFY(fill(0) != fill(2));
    QCOMPARE(list->currentRow(), 1);
    QCOMPARE(fill(0), theme.chrome("ReadPanel"));
    // Preserve the workbench's separation between the hovered row and
    // the chosen tool even though this panel is lighter than a dock.
    QVERIFY(contrast(fill(1), fill(2)) >=
            contrast(theme.chrome("ListSelection"), theme.chrome("Hover")));
    QVERIFY(contrast(theme.chrome("ListSelectionText"), fill(1)) >= 7);
    // Hover keeps the keyboard cue. Clicking the already current row
    // switches to pointer mode, and the next arrow key brings it back.
    const auto viewport = list->viewport()->geometry();
    checkFieldFocus(image, fill(0));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                      center(1));
    QVERIFY(list->hasFocus());
    QCOMPARE(list->currentRow(), 1);
    const auto clicked = list->grab().toImage();
    QCOMPARE(clicked.pixelColor(clicked.width() / 2, clicked.height() - 1),
             theme.chrome("InputBorder"));
    QTest::keyClick(list, Qt::Key_Down);
    QCOMPARE(list->currentRow(), 2);
    checkFieldFocus(list->grab().toImage(), fill(0));
    QCOMPARE(list->viewport()->geometry(), viewport);
  }

  void exportPreviewKeepsItsPlaceOnKeyboardFocus_data() { addControlThemes(); }

  void exportPreviewKeepsItsPlaceOnKeyboardFocus() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    Session session(QStringLiteral("unused-worker"));
    ExportDataDialog dialog(session, 1, 0);
    auto *start = dialog.findChild<QLineEdit *>("exportStart");
    auto *preview = dialog.findChild<QPlainTextEdit *>("exportPreview");
    QVERIFY(start && preview && preview->isReadOnly());
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    start->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(start->hasFocus());
    const auto viewport = preview->viewport()->geometry();
    const auto rest = preview->grab().toImage();
    const auto edge = [](const QImage &image) {
      return image.pixelColor(image.width() / 2, 0);
    };
    const auto paper = rest.pixelColor(rest.rect().center());
    if (theme.highContrast()) {
      QCOMPARE(paper, theme.chrome("Base"));
      QVERIFY(contrast(edge(rest), paper) >= 3.0);
    } else {
      // A small preview sits above the dialog, not below it like a code view.
      QVERIFY(paper.lightness() > theme.chrome("Window").lightness());
      if (theme.dark())
        QVERIFY(paper.lightness() < theme.chrome("TextField").lightness());
    }
    QVERIFY(contrast(theme.chrome("Text"), paper) >= 4.5);

    preview->setFocus(Qt::MouseFocusReason);
    QTRY_VERIFY(preview->hasFocus());
    const auto clicked = preview->grab().toImage();
    QCOMPARE(preview->viewport()->geometry(), viewport);
    QCOMPARE(clicked.pixelColor(clicked.rect().center()), paper);
    if (!theme.highContrast()) {
      QVERIFY(edge(clicked) != edge(rest));
      QVERIFY(contrast(edge(clicked), paper) < 2.0);
    }

    start->setFocus(Qt::TabFocusReason);
    preview->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(preview->hasFocus());
    const auto focused = preview->grab().toImage();
    QCOMPARE(preview->viewport()->geometry(), viewport);
    QCOMPARE(focused.pixelColor(focused.rect().center()), paper);
    checkFieldFocus(focused, paper);
    QTest::mouseClick(preview->viewport(), Qt::LeftButton);
    QVERIFY(preview->hasFocus());
    const auto reclicked = preview->grab().toImage();
    QCOMPARE(edge(reclicked), edge(clicked));
    QCOMPARE(
        reclicked.pixelColor(reclicked.width() / 2, reclicked.height() - 1),
        edge(clicked));
    QTest::keyClick(preview, Qt::Key_PageDown);
    checkFieldFocus(preview->grab().toImage(), paper);
    QCOMPARE(preview->viewport()->geometry(), viewport);
  }

  void exportGroupsTheStatusWithThePreview_data() { addThemeChoices(); }

  void exportGroupsTheStatusWithThePreview() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    Session session(QStringLiteral("unused-worker"));
    ExportDataDialog dialog(session, 0x401000, 0x4010ff);
    auto *end = dialog.findChild<QLineEdit *>("exportEnd");
    auto *format = dialog.findChild<QComboBox *>("exportFormat");
    auto *start = dialog.findChild<QLineEdit *>("exportStart");
    auto *status = dialog.findChild<QLabel *>("exportStatus");
    auto *preview = dialog.findChild<QPlainTextEdit *>("exportPreview");
    QVERIFY(start && end && format && status && preview);
    end->setText("0x4010G0");
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QTRY_VERIFY(status->text().contains("valid address range"));
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    const auto capture = [&](QWidget *widget, const QString &state) {
      QVERIFY(QDir().mkpath(captures));
      QVERIFY(widget->grab().save(captures + "/export-" + state + "-" +
                                  QTest::currentDataTag() + ".png"));
    };
    if (!captures.isEmpty()) {
      format->showPopup();
      QTRY_VERIFY(format->view()->isVisible());
      capture(format->view()->window(), "formats");
      format->hidePopup();
    }
    format->setCurrentIndex(format->count() - 1);
    // The title of a field and the status beside its glyph belong on the
    // leading edge of the form, even when the text runs the other way.
    for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      dialog.setLayoutDirection(direction);
      const auto edge =
          direction == Qt::RightToLeft ? Qt::AlignRight : Qt::AlignLeft;
      for (auto *label : dialog.findChildren<QLabel *>()) {
        if (label != status && label->buddy() != start &&
            label->buddy() != end && label->buddy() != format)
          continue;
        for (const auto script : {Qt::LeftToRight, Qt::RightToLeft})
          QVERIFY(QStyle::visualAlignment(script, label->alignment())
                      .testFlag(edge));
      }
    }
    QTRY_COMPARE(start->x(), preview->x());
    if (!captures.isEmpty())
      capture(&dialog, "mirrored");
    const auto wide = dialog.size();
    dialog.resize(1, 1);
    preview->setFocus(Qt::TabFocusReason);
    // Wrap the entire group instead of leaving one address beside its
    // caption and the next below, with different available widths.
    QTRY_COMPARE(start->width(), preview->width());
    QCOMPARE(end->width(), start->width());
    QCOMPARE(format->width(), start->width());
    QTRY_VERIFY(format->width() >= format->sizeHint().width());
    QTRY_VERIFY(status->height() >= status->heightForWidth(status->width()));
    if (!captures.isEmpty())
      capture(&dialog, "compact");
    const int above = status->geometry().top() - format->geometry().bottom();
    const int below = preview->geometry().top() - status->geometry().bottom();
    QVERIFY(below > 1 && below < above);
    QCOMPARE(preview->accessibleName(), format->currentText());
    QCOMPARE(preview->accessibleDescription(), status->text());
    for (int i = 0; i < format->count(); ++i)
      QVERIFY(!format->itemIcon(i).isNull());
    QVERIFY(format->iconSize().isEmpty());
    QVERIFY(!format->view()->iconSize().isEmpty());
    // The closed field should render the complete label even in RTL.
    // A zero-size icon can still shift and clip its first characters.
    const auto labelled = format->grab().toImage();
    format->setItemIcon(format->currentIndex(), QIcon());
    QCOMPARE(labelled, format->grab().toImage());
    const QWidget *fields[] = {start, end, format};
    for (const auto *field : fields)
      QVERIFY(field->height() >= field->minimumSizeHint().height());
    dialog.resize(wide);
    QTRY_VERIFY(start->width() < preview->width());
    QTRY_COMPARE(start->width(), end->width());
    QTRY_COMPARE(end->width(), format->width());
    QCOMPARE(dialog.focusWidget(), preview);
  }

  void exportRangeFeedbackFollowsTheInvalidBound() {
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    Session session(QStringLiteral("unused-worker"));
    ExportDataDialog dialog(session, 0x401000, 0x4010ff);
    auto *start = dialog.findChild<QLineEdit *>("exportStart");
    auto *end = dialog.findChild<QLineEdit *>("exportEnd");
    auto *format = dialog.findChild<QComboBox *>("exportFormat");
    auto *status = dialog.findChild<QLabel *>("exportStatus");
    QVERIFY(start && end && format && status);
    QLabel *first = nullptr, *last = nullptr;
    for (auto *label : dialog.findChildren<QLabel *>()) {
      if (label->buddy() == start)
        first = label;
      if (label->buddy() == end)
        last = label;
    }
    QVERIFY(first && last);
    end->setText("0x4010G0");
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    end->setFocus();
    QTRY_VERIFY(status->text().contains("valid address range"));
    QVERIFY(status->text().contains(last->text()));
    QCOMPARE(end->accessibleDescription(), status->text());
    QVERIFY(start->accessibleDescription().isEmpty());
    format->setCurrentIndex(format->count() - 1);
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    for (auto choice :
         {Theme::Choice::Light, Theme::Choice::Dark,
          Theme::Choice::HighContrastLight, Theme::Choice::HighContrastDark,
          Theme::Choice::System}) {
      theme.setChoice(choice);
      QCOMPARE(first->palette().color(QPalette::WindowText),
               theme.chrome("WindowText"));
      QCOMPARE(last->palette().color(QPalette::WindowText),
               theme.chrome("IconError"));
      QCOMPARE(end->accessibleDescription(), status->text());
      QCOMPARE(dialog.focusWidget(), end);
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        QVERIFY(dialog.grab().save(captures + "/export-bound-" +
                                   Theme::choiceName(choice) + ".png"));
      }
    }
    // Editing retires the old error immediately. A range limit applies to
    // the pair, not to the spelling of one of the addresses.
    end->setText("0xffffffffffffffff");
    QVERIFY(end->accessibleDescription().isEmpty());
    QCOMPARE(last->palette().color(QPalette::WindowText),
             theme.chrome("WindowText"));
    QTRY_VERIFY(status->text().contains("at most"));
    QCOMPARE(start->accessibleDescription(), status->text());
    QCOMPARE(end->accessibleDescription(), status->text());
    const int width = dialog.width();
    start->setText(QString(512, 'f'));
    QTRY_VERIFY(status->text().contains("valid address range"));
    QVERIFY(status->text().contains(first->text()));
    QVERIFY(end->accessibleDescription().isEmpty());
    QCOMPARE(dialog.width(), width);
  }

  void exportRetranslatesWithoutRestartingTheRead() {
    Session session(QStringLiteral("unused-worker"));
    ExportDataDialog dialog(session, 0x1000, 0);
    auto *start = dialog.findChild<QLineEdit *>("exportStart");
    auto *format = dialog.findChild<QComboBox *>("exportFormat");
    auto *save = dialog.findChild<QPushButton *>("exportSave");
    auto *status = dialog.findChild<QLabel *>("exportStatus");
    QVERIFY(start && format && save && status);
    const int raw = format->count() - 1;
    format->setCurrentIndex(raw);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QTRY_VERIFY(status->text().contains("valid address range"));
    const QString error = status->text();
    QSignalSpy formats(format, &QComboBox::currentIndexChanged);
    // This target does not embed catalogs. Lengthen the live translations
    // and mirror the form while the user still has an invalid range.
    class Longer final : public QTranslator {
    public:
      bool isEmpty() const override { return false; }
      QString translate(const char *context, const char *source, const char *,
                        int) const override {
        if (qstrcmp(context, "neverd::gui::ExportDataDialog") == 0)
          return QStringLiteral("Translated: ") + QString::fromUtf8(source);
        return {};
      }
    } longer;
    dialog.setLayoutDirection(Qt::RightToLeft);
    QCoreApplication::installTranslator(&longer);
    const auto restore =
        qScopeGuard([&] { QCoreApplication::removeTranslator(&longer); });
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LanguageChange);
    QCOMPARE(dialog.windowTitle(), QStringLiteral("Translated: Export data"));
    QCOMPARE(status->text(), QStringLiteral("Translated: ") + error);
    QCOMPARE(start->accessibleDescription(), status->text());
    QCOMPARE(start->layoutDirection(), Qt::LeftToRight);
    QCOMPARE(start->text(), QStringLiteral("0x1000"));
    QCOMPARE(format->currentText(),
             QStringLiteral("Translated: Raw bytes (file only)"));
    QCOMPARE(format->currentIndex(), raw);
    QVERIFY(formats.isEmpty());
    QCOMPARE(save->text(), QStringLiteral("Translated: Save as..."));
    QVERIFY(!save->isEnabled() && save->property("mainAction").toBool());
    dialog.resize(1, 1);
    QTRY_VERIFY(format->width() >= format->sizeHint().width());
    QVERIFY(save->width() >= save->sizeHint().width());
    QVERIFY(status->height() >= status->heightForWidth(status->width()));
  }

  void functionBoundsFitBesideTranslatedCaptions_data() { addThemeChoices(); }

  void functionBoundsFitBesideTranslatedCaptions() {
    QFETCH(int, choice);
    test::ReviewLanguage language;
    QVERIFY(language.install());
    auto &theme = Theme::instance();
    const auto saved = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(saved); });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    FunctionEditDialog dialog(
        QJsonObject{{"name", "read_record"}, {"purged_bytes", 16}},
        QStringLiteral(".text.start:0000000000401000"),
        QStringLiteral(".text.start:0000000000401040"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *name = dialog.findChild<QLineEdit *>("name");
    auto *start = dialog.findChild<QLineEdit *>("start");
    auto *end = dialog.findChild<QLineEdit *>("end");
    auto *purged = dialog.findChild<QLineEdit *>("purged");
    QVERIFY(name && start && end && purged);
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!folder.isEmpty()) {
      QVERIFY(QDir().mkpath(folder));
      QVERIFY(dialog.grab().save(folder + "/function-" +
                                 QTest::currentDataTag() + ".png"));
    }
    dialog.resize(1, 1);
    dialog.layout()->activate();
    // Even at minimum width, the segment and low digits must both fit.
    const int inset =
        ::neverd::limits::gui_config::kWorkbenchStyleFieldTextInset;
    for (const auto *bound : {start, end}) {
      QCOMPARE(bound->layoutDirection(), Qt::LeftToRight);
      const int text = bound->fontMetrics().horizontalAdvance(bound->text());
      QVERIFY(bound->width() >= text + 2 * inset);
    }
    // A wider caption in the lower group must also move the upper fields.
    QLabel *caption = nullptr;
    for (auto *label : dialog.findChildren<QLabel *>())
      if (label->buddy() == purged)
        caption = label;
    QVERIFY(caption);
    caption->setText(QStringLiteral("Stack space released by the callee"));
    dialog.adjustSize();
    dialog.layout()->activate();
    QCOMPARE(name->geometry().left(), purged->geometry().left());
    QCOMPARE(name->geometry().right(), purged->geometry().right());
  }

  void editFunctionStartsItsFieldsAndItsFlagsLevel() {
    // Two forms stood one above the other, each with a label column of its
    // own width, so the frame sizes' fields started 17 pixels to the right
    // of the name's.  And the box of flags, which has no title, kept the
    // room of one above its frame, whose top then stood 8 pixels below the
    // first field's.
    Theme::instance().setMode(Theme::Mode::Dark);
    Theme::instance().apply();
    FunctionEditDialog dialog(QJsonObject{{"name", "sub_401000"}},
                              QStringLiteral(".text:0000000000401000"),
                              QStringLiteral(".text:0000000000401040"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    const auto at = [&dialog](const QWidget *widget) {
      return widget->mapTo(&dialog, QPoint());
    };
    const auto fields = dialog.findChildren<QLineEdit *>();
    QVERIFY(fields.size() >= 7);
    const auto *name = dialog.findChild<QLineEdit *>(QStringLiteral("name"));
    const auto *color =
        dialog.findChild<QPushButton *>(QStringLiteral("color"));
    QVERIFY(name && color);
    for (const QLineEdit *field : fields)
      QCOMPARE(at(field).x(), at(name).x());
    QCOMPARE(at(color).x(), at(name).x());
    auto *flags = dialog.findChild<QGroupBox *>();
    QVERIFY(flags && flags->title().isEmpty());
    QStyleOptionGroupBox box;
    box.initFrom(flags);
    box.subControls = QStyle::SC_GroupBoxFrame;
    box.lineWidth = 1;
    const QRect frame = flags->style()->subControlRect(
        QStyle::CC_GroupBox, &box, QStyle::SC_GroupBoxFrame, flags);
    QCOMPARE(at(flags).y() + frame.top(), at(name).y());
    const auto panel = flags->grab().toImage();
    QCOMPARE(panel.pixelColor(panel.width() / 2,
                              qRound(3 * panel.devicePixelRatio())),
             Theme::instance().chrome("ChoiceField"));
    // A box with a title still keeps its room.
    QGroupBox titled(QStringLiteral("Options"));
    titled.resize(160, 80);
    titled.show();
    QVERIFY(QTest::qWaitForWindowExposed(&titled));
    QStyleOptionGroupBox other;
    other.initFrom(&titled);
    other.text = titled.title();
    other.subControls = QStyle::SC_GroupBoxFrame | QStyle::SC_GroupBoxLabel;
    other.lineWidth = 1;
    QVERIFY(titled.style()
                ->subControlRect(QStyle::CC_GroupBox, &other,
                                 QStyle::SC_GroupBoxFrame, &titled)
                .top() > 0);
  }

  void aMainActionWearsTheAccentOfADefault_data() {
    QTest::addColumn<int>("mode");
    QTest::addColumn<bool>("enabled");
    QTest::addColumn<qreal>("scale");
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight})
      for (const bool enabled : {true, false})
        for (const qreal scale : {1.0, 1.25})
          QTest::newRow(qPrintable(QStringLiteral("%1-%2-%3x")
                                       .arg(int(mode))
                                       .arg(enabled ? "can-act" : "cannot-act")
                                       .arg(scale)))
              << int(mode) << enabled << scale;
  }

  void aMainActionWearsTheAccentOfADefault() {
    // A window of tools has no default button, since Return in its filter
    // must press nothing.  For a while its main action had no accent either:
    // the plugin manager showed "Import plugin…" in the gray of every other
    // command, and the user asked that no window be left in one color.  The
    // main action wears what a dialog's default wears, to the pixel, and is
    // not the default.
    QFETCH(int, mode);
    QFETCH(bool, enabled);
    QFETCH(qreal, scale);
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] { theme.setMode(Theme::Mode::Dark); });
    theme.setMode(Theme::Mode(mode));
    theme.apply();
    const QColor surface = theme.chrome("Window");
    QWidget window;
    window.setAttribute(Qt::WA_StyledBackground);
    window.setStyleSheet(QStringLiteral("QWidget#surface { background: %1; }")
                             .arg(surface.name()));
    window.setObjectName(QStringLiteral("surface"));
    window.resize(400, 70);
    auto *accept = new QPushButton(QStringLiteral("Import plugin…"), &window);
    auto *main = new QPushButton(QStringLiteral("Import plugin…"), &window);
    auto *plain = new QPushButton(QStringLiteral("Import plugin…"), &window);
    accept->setDefault(true);
    showAsMainAction(*main);
    int left = 13;
    for (QPushButton *button : {accept, main, plain}) {
      button->setEnabled(enabled);
      // Neither the pointer of a real screen nor the focus a window gives its
      // first control may tell the three apart.
      button->setFocusPolicy(Qt::NoFocus);
      button->setAttribute(Qt::WA_TransparentForMouseEvents);
      button->setGeometry(left, 17, 118, 32);
      left += 128;
    }
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(!main->isDefault());
    QVERIFY(!main->autoDefault());
    const auto drawn = [&](QPushButton *button) {
      QImage image(button->size() * scale, QImage::Format_ARGB32_Premultiplied);
      image.setDevicePixelRatio(scale);
      image.fill(surface);
      button->render(&image);
      return image;
    };
    const QImage accepted = drawn(accept);
    QCOMPARE(drawn(main), accepted);
    // Even on a black canvas, the primary outline identifies the action.
    // Disabled high contrast buttons share one subdued outline.
    const QImage ordinary = drawn(plain);
    if (enabled || !theme.highContrast())
      QVERIFY(ordinary != accepted);
    // Marked once it is shown, a button takes the accent just the same, and
    // gives it up again when a window passes it to another command.
    showAsMainAction(*plain);
    QCOMPARE(drawn(plain), accepted);
    showAsMainAction(*plain, false);
    QCOMPARE(drawn(plain), ordinary);
  }

  void aFlatGroupBoxFramesNothing_data() {
    QTest::addColumn<qreal>("scale");
    for (const qreal scale : {1.0, 1.25, 2.0})
      QTest::newRow(qPrintable(QStringLiteral("%1x").arg(scale))) << scale;
  }

  void aFlatGroupBoxFramesNothing() {
    // Offline package review shows its registry fields only while their
    // group is checked; unchecked, the group drew a frame around nothing.  A
    // flat group keeps the rule beside its title and no sides.
    QFETCH(qreal, scale);
    Theme::instance().setMode(Theme::Mode::Dark);
    Theme::instance().apply();
    const QColor surface = Theme::instance().chrome("Window");
    const QColor line = Theme::instance().chrome("Border");
    QGroupBox framed(QStringLiteral("Include declarations"));
    QGroupBox flat(QStringLiteral("Include declarations"));
    flat.setFlat(true);
    // Device pixels of the frame's color down the left edge, and along the
    // row that holds most of them, drawn at the scale asked for whatever
    // the screen's own is.
    int down[2] = {0, 0}, across[2] = {0, 0};
    QSize size;
    int index = 0;
    for (QGroupBox *box : {&framed, &flat}) {
      box->setCheckable(true);
      box->setChecked(false);
      box->resize(240, 64);
      box->show();
      QVERIFY(QTest::qWaitForWindowExposed(box));
      QImage image(QSize(240, 64) * scale, QImage::Format_ARGB32_Premultiplied);
      image.setDevicePixelRatio(scale);
      image.fill(surface);
      box->render(&image);
      size = image.size();
      for (int y = 0; y < image.height(); ++y) {
        down[index] += image.pixelColor(0, y).rgb() == line.rgb();
        int row = 0;
        for (int x = 0; x < image.width(); ++x)
          row += image.pixelColor(x, y).rgb() == line.rgb();
        across[index] = qMax(across[index], row);
      }
      ++index;
    }
    // A frame's side runs down more than half the box; a rule ends where it
    // began, as thick as one pixel of the layout at this scale.
    QVERIFY2(down[0] > size.height() / 2, qPrintable(QString::number(down[0])));
    QVERIFY2(down[1] <= qCeil(scale), qPrintable(QString::number(down[1])));
    // The rule still runs across, broken only by the title.
    QVERIFY2(across[1] > size.width() / 4,
             qPrintable(QString::number(across[1])));
  }

  void tableCornerContinuesTheHeader() {
    auto &theme = Theme::instance();
    const auto original = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(original); });
    QTableView table;
    QStandardItemModel model(2, 2);
    table.setModel(&model);
    table.show();
    for (const auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      const QPoint middle =
          QRect(table.verticalHeader()->x(), table.horizontalHeader()->y(),
                table.verticalHeader()->width(),
                table.horizontalHeader()->height())
              .center();
      const auto image = table.grab().toImage();
      QCOMPARE(image.pixelColor(middle * image.devicePixelRatio()),
               theme.chrome("HeaderBackground"));
    }
  }

  void columnFeedbackFollowsOnlyClickableHeadings_data() { addThemeChoices(); }

  void columnFeedbackFollowsOnlyClickableHeadings() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    QStandardItemModel model;
    model.setHorizontalHeaderLabels({"Function", "Start", "Size"});
    for (auto surface : {"HeaderBackground", "HeaderHover", "HeaderPressed"})
      for (auto ink : {"HeaderText", "HeaderSortedText"})
        QVERIFY(contrast(theme.chrome(ink), theme.chrome(surface)) >=
                (theme.highContrast() ? 7.0 : 4.5));
    for (const auto &name : {"area", "perimeter", "tiles"}) {
      model.appendRow(
          {new QStandardItem(rowIcon("functions"), name),
           new QStandardItem(QString::number(1000 + model.rowCount())),
           new QStandardItem(QString::number(24 + model.rowCount()))});
    }
    QTreeView view;
    view.setRootIsDecorated(false);
    view.setModel(&model);
    view.resize(410, 132);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    auto *header = view.header();
    auto *face = header->viewport();
    header->resizeSection(0, 164);
    header->setSortIndicatorShown(true);
    header->setSortIndicator(0, Qt::AscendingOrder);
    // Deliver pointer events through the window. Moving the system cursor
    // need not produce a hover event before the next section grab on Cocoa.
    auto *window = view.windowHandle();
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      view.setLayoutDirection(direction);
      const auto middle = [&](int column) {
        const int x = header->sectionViewportPosition(column) +
                      header->sectionSize(column) / 2;
        return face->mapTo(&view, QPoint(x, face->height() / 2));
      };
      const auto section = [&] {
        return face
            ->grab(QRect(header->sectionViewportPosition(1), 0,
                         header->sectionSize(1), face->height()))
            .toImage();
      };
      header->setSectionsClickable(false);
      QTest::mouseMove(window, middle(0));
      const auto fixed = section();
      QTest::mouseMove(window, middle(1));
      QCOMPARE(section(), fixed);
      header->setSectionsClickable(true);
      QTest::mouseMove(window, middle(0));
      const auto idle = section();
      QTest::mouseMove(window, middle(1));
      const auto hover = section();
      QVERIFY(hover != idle);
      QCOMPARE(header->sortIndicatorSection(), 0);
      if (!captures.isEmpty() && direction == Qt::LeftToRight)
        QVERIFY(view.grab().save(captures + "/headings-" +
                                 QTest::currentDataTag() + ".png"));
      QTest::mousePress(window, Qt::LeftButton, {}, middle(1));
      const auto pressed = section();
      QTest::mouseRelease(window, Qt::LeftButton, {}, middle(1));
      QVERIFY(pressed != hover);
      QCOMPARE(header->sortIndicatorSection(), 1);
      QTest::mouseMove(window, middle(2));
      QVERIFY(section() != idle);
      header->setSortIndicator(0, Qt::AscendingOrder);
      QCOMPARE(section(), idle);
    }
  }

  void columnHeadingsStartWithTheirColumnsAndKeepTheirWeight() {
    // Qt centers a table's headings over cells that start at the left and
    // draws them bold while a cell of their column is selected, where a
    // tree's list keeps them left and plain: x87 support's headings turned
    // bold with its first row, and Binary comparison's and the version
    // graph's stood centered beside lists whose headings start at the left.
    Theme::instance().apply();
    QStandardItemModel model(2, 2);
    model.setHorizontalHeaderLabels(
        {QStringLiteral("Function"), QStringLiteral("Address")});
    for (int row = 0; row < 2; ++row)
      for (int column = 0; column < 2; ++column)
        model.setItem(row, column, new QStandardItem(QStringLiteral("cell")));
    QTableView table;
    QTreeView tree;
    for (QAbstractItemView *view : {static_cast<QAbstractItemView *>(&table),
                                    static_cast<QAbstractItemView *>(&tree)}) {
      view->setModel(&model);
      view->resize(400, 160);
      view->show();
      QVERIFY(QTest::qWaitForWindowExposed(view));
    }
    for (const QHeaderView *header :
         {table.horizontalHeader(), tree.header()}) {
      QCOMPARE(header->defaultAlignment(),
               Qt::Alignment(Qt::AlignLeft | Qt::AlignVCenter));
      QVERIFY(!header->highlightSections());
    }
    // A selected row leaves the headings as they are drawn without one.
    // The pair of pictures is taken again if it differs: a native window
    // can become active between the two, once, and headings that turn bold
    // differ every time.
    const auto drawnAlike = [&table] {
      table.selectRow(0);
      QCoreApplication::processEvents();
      const QImage selected = table.horizontalHeader()->grab().toImage();
      table.clearSelection();
      table.setCurrentIndex(QModelIndex());
      QCoreApplication::processEvents();
      return table.horizontalHeader()->grab().toImage() == selected;
    };
    QTRY_VERIFY(drawnAlike());
  }

  void aSortedHeadingKeepsItsTitleClearOfItsChevron_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<Qt::LayoutDirection>("direction");
    for (const bool dark : {false, true})
      for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft})
        QTest::newRow(qPrintable(QStringLiteral("%1-%2")
                                     .arg(dark ? "dark" : "light")
                                     .arg(direction == Qt::LeftToRight
                                              ? "left-to-right"
                                              : "right-to-left")))
            << dark << direction;
  }

  void aSortedHeadingKeepsItsTitleClearOfItsChevron() {
    // The style sheet draws a heading's chevron in the end of its section and
    // lays the title out over the whole padded section, so a title that ends
    // there, as a column of numbers' does, ran into the chevron once its
    // column was sorted.
    QFETCH(bool, dark);
    QFETCH(Qt::LayoutDirection, direction);
    Theme::instance().setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Theme::instance().apply();
    // The interface's direction, as a language that reads from right to left
    // sets it: a heading's title is laid out by the painter's direction.
    QGuiApplication::setLayoutDirection(direction);
    const auto restore = qScopeGuard(
        [] { QGuiApplication::setLayoutDirection(Qt::LeftToRight); });
    QStandardItemModel model(2, 2);
    model.setHorizontalHeaderLabels(
        {QStringLiteral("Name"), QStringLiteral("Length")});
    model.setHeaderData(1, Qt::Horizontal,
                        int(Qt::AlignRight | Qt::AlignVCenter),
                        Qt::TextAlignmentRole);
    QTreeView view;
    view.setModel(&model);
    QHeaderView *header = view.header();
    header->setStretchLastSection(false);
    header->resizeSection(0, 120);
    header->resizeSection(1, 120);
    header->setSortIndicatorShown(true);
    header->setSortIndicator(1, Qt::AscendingOrder);
    view.resize(400, 160);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    const QImage image = header->grab().toImage();
    const qreal scale = image.devicePixelRatio();
    // The columns of the second section, inside its lines, that carry
    // anything but its ground, scanned in from the end its chevron stands at.
    const int start = header->sectionViewportPosition(1);
    const QColor ground = image.pixelColor(qRound((start + 8) * scale), 1);
    const int top = qRound(3 * scale);
    const int bottom = image.height() - qRound(4 * scale);
    const int first = qRound((start + 2) * scale);
    const int last = qRound((start + header->sectionSize(1) - 3) * scale);
    const auto inked = [&](int x) {
      for (int y = top; y < bottom; ++y)
        if (!withinTolerance(image.pixelColor(x, y), ground, 24))
          return true;
      return false;
    };
    const bool mirrored = direction == Qt::RightToLeft;
    const int step = mirrored ? 1 : -1;
    const auto inside = [&](int x) { return x >= first && x <= last; };
    int x = mirrored ? first : last;
    while (inside(x) && !inked(x))
      x += step;
    QVERIFY2(inside(x), "no chevron drawn");
    // Even when the next column is hovered, the chevron belongs
    // unambiguously to the sorted column on either side of the table.
    const int inset =
        mirrored ? x - qRound(start * scale)
                 : qRound((start + header->sectionSize(1)) * scale) - 1 - x;
    QVERIFY2(
        inset >= qRound(4 * scale),
        qPrintable(
            QStringLiteral("%1 pixels between chevron and edge").arg(inset)));
    // The chevron's own columns, and a title's that touches them.
    while (inside(x) && inked(x))
      x += step;
    int clear = 0;
    while (inside(x) && !inked(x)) {
      x += step;
      ++clear;
    }
    QVERIFY2(inside(x), "no title drawn beside the chevron");
    QVERIFY2(clear >= qRound(3 * scale),
             qPrintable(QStringLiteral("%1 clear columns between the chevron "
                                       "and the title")
                            .arg(clear)));
  }

  void namesInAListReadLeftToRightInARightToLeftInterface_data() {
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::newRow("left-to-right") << Qt::LeftToRight;
    QTest::newRow("right-to-left") << Qt::RightToLeft;
  }

  void namesInAListReadLeftToRightInARightToLeftInterface() {
    // Code reads from left to right in every interface language. A cell laid
    // out from right to left moved the leading dot of a name to its end
    // (".text" read "text."), so the names, which stand at the interface's
    // start of their column as its words do, keep their order.
    QFETCH(Qt::LayoutDirection, direction);
    Theme::instance().setMode(Theme::Mode::Light);
    Theme::instance().apply();
    QGuiApplication::setLayoutDirection(direction);
    const auto restore = qScopeGuard(
        [] { QGuiApplication::setLayoutDirection(Qt::LeftToRight); });
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    // The name of an import is its third column, which has no icon.
    ChooserView list(session, space, ChooserKind::Imports);
    constexpr int NameColumn = 2;
    QCOMPARE(list.model().column(NameColumn).format,
             ChooserModel::Format::Name);
    // A short mark and then a tall stroke, so that the order shows in the
    // first and last columns of ink whatever the font.
    const QString name = QStringLiteral(".l");
    list.model().setLocalRows({QJsonObject{{"name", name}}});
    list.resize(560, 140);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    const QModelIndex cell = list.model().index(0, NameColumn);
    const QRect rect = list.table()->visualRect(cell);
    const QImage image = list.table()->viewport()->grab().toImage();
    const qreal scale = image.devicePixelRatio();
    const int left = qRound((rect.left() + 2) * scale);
    const int right = qRound((rect.right() - 2) * scale);
    const int top = qRound((rect.top() + 1) * scale);
    const int bottom = qRound((rect.bottom() - 1) * scale);
    const QColor ground = image.pixelColor(left, top);
    // How many rows of a column carry anything but the cell's ground.
    const auto extent = [&](int x) {
      int first = -1, last = -1;
      for (int y = top; y <= bottom; ++y)
        if (!withinTolerance(image.pixelColor(x, y), ground, 24)) {
          if (first < 0)
            first = y;
          last = y;
        }
      return first < 0 ? 0 : last - first + 1;
    };
    int first = -1, last = -1;
    for (int x = left; x <= right; ++x)
      if (extent(x) > 0) {
        if (first < 0)
          first = x;
        last = x;
      }
    QVERIFY2(first >= 0, "no name drawn");
    QVERIFY2(extent(first) * 2 < extent(last),
             qPrintable(QStringLiteral("the name starts with a column %1 "
                                       "rows high and ends with one %2")
                            .arg(extent(first))
                            .arg(extent(last))));
    const bool mirrored = direction == Qt::RightToLeft;
    const int before = first - left, after = right - last;
    QVERIFY2(mirrored ? after < before : before < after,
             qPrintable(QStringLiteral("%1 columns before the name, %2 after")
                            .arg(before)
                            .arg(after)));
    // What the cell holds, and what a copy of its row says, are the name
    // itself, with no mark for the direction in it.
    QCOMPARE(cell.data().toString(), name);
    list.table()->setCurrentIndex(cell);
    list.table()->selectionModel()->select(
        cell, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QCOMPARE(
        list.selectedText().section(QLatin1Char('\t'), NameColumn, NameColumn),
        name);
  }

  void aListOfFunctionsFitsItsColumnsToItsWidth() {
    // A narrow list of functions, as the dock beside the listing is, clipped
    // its name's column at the edge and kept the other columns behind a
    // scroll bar. The name now takes the room the columns after it leave, and
    // those columns stand aside for it, the start last of all.
    Theme::instance().setMode(Theme::Mode::Light);
    Theme::instance().apply();
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Functions);
    constexpr int Segment = 1, Start = 2, Length = 3;
    QCOMPARE(list.model().column(Segment).format,
             ChooserModel::Format::SegmentOf);
    QCOMPARE(list.model().column(Start).format, ChooserModel::Format::Address);
    QCOMPARE(list.model().column(Length).format, ChooserModel::Format::Hex);
    list.model().setLocalRows(functionRows(60));
    // The focus sidebar loads while hidden. Fitting the heading before
    // first show is not a drag of the name divider.
    QHeaderView *header = list.table()->header();
    header->resizeSection(0, header->sectionSizeHint(0));
    // Wide enough for every column, which gives each its starting width.
    list.resize(1200, 400);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    QVector<int> wanted(header->count());
    for (int column = 0; column < header->count(); ++column) {
      QVERIFY(!header->isSectionHidden(column));
      wanted[column] = header->sectionSize(column);
    }
    QCOMPARE(header->length(), list.table()->viewport()->width());
    const int digit = list.table()->fontMetrics().horizontalAdvance('0');
    // The name's least width is twenty digits and the room of its icon, which
    // no more than this much is.
    const int most = std::max(header->sectionSizeHint(0), 20 * digit + 40);
    int widest = 0;
    int shownBefore = 0;
    for (const int width : {200, 240, 280, 302, 330, 360, 400, 440, 460, 500,
                            520, 560, 600, 700, 900, 1200}) {
      list.resize(width, 400);
      QCoreApplication::processEvents();
      const QString where = QStringLiteral("at %1 pixels: ").arg(width);
      QVERIFY2(
          list.table()->horizontalScrollBar()->maximum() == 0,
          qPrintable(where +
                     QStringLiteral("a scroll bar of %1")
                         .arg(list.table()->horizontalScrollBar()->maximum())));
      QCOMPARE(header->length(), list.table()->viewport()->width());
      const int name = header->sectionSize(0);
      QVERIFY2(name >= 20 * digit,
               qPrintable(where + QStringLiteral("a name of %1").arg(name)));
      // The columns stay in the order start, length, segment: a column stays
      // only if those that rank before it do.
      const std::array<int, 3> ranking{Start, Length, Segment};
      int shown = 0;
      for (const int column : ranking)
        shown += !header->isSectionHidden(column);
      for (int rank = 0; rank < shown; ++rank)
        QVERIFY2(
            !header->isSectionHidden(ranking[rank]),
            qPrintable(where + QStringLiteral("column %1 is hidden "
                                              "while one after it is shown")
                                   .arg(ranking[rank])));
      // A shown column has its starting width, and a hidden one that would
      // have left the name its least is no hidden one.
      for (int rank = 0; rank < shown; ++rank)
        QCOMPARE(header->sectionSize(ranking[rank]), wanted[ranking[rank]]);
      if (shown < 3)
        QVERIFY2(name - wanted[ranking[shown]] < most,
                 qPrintable(where +
                            QStringLiteral("column %1 is hidden with %2 pixels "
                                           "to spare")
                                .arg(ranking[shown])
                                .arg(name - wanted[ranking[shown]] - most)));
      // A list shows more columns as it grows, and grows its name once it
      // shows no more.
      QVERIFY2(shown >= shownBefore,
               qPrintable(where + QStringLiteral("fewer columns")));
      if (shown == shownBefore)
        QVERIFY2(name >= widest,
                 qPrintable(where + QStringLiteral("a narrower name")));
      shownBefore = shown;
      widest = name;
    }
    QCOMPARE(shownBefore, 3);
    // Even the start must stand aside when the name needs all the room.
    // At a small font a 240-pixel dock can legitimately fit both columns.
    list.resize(nameOnlyWidth(list), 400);
    QCoreApplication::processEvents();
    QVERIFY(header->isSectionHidden(Start));
    QVERIFY(header->isSectionHidden(Length));
    QVERIFY(header->isSectionHidden(Segment));
    QCOMPARE(header->sectionSize(0), list.table()->viewport()->width());
    // A list without a preferred column still keeps every column.
    ChooserView names(session, space, ChooserKind::Names);
    names.resize(240, 400);
    names.show();
    QVERIFY(QTest::qWaitForWindowExposed(&names));
    for (int column = 0; column < names.model().columnCount(); ++column)
      QVERIFY(!names.table()->header()->isSectionHidden(column));
  }

  void functionNameDividerFollowsTheMouse() {
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Functions);
    list.model().setLocalRows(functionRows(60));
    list.resize(1200, 400);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    auto *header = list.table()->header();
    auto *grip = header->viewport();
    QVERIFY(!header->isSectionHidden(1));
    const int initial = header->sectionSize(0);
    const int segment = header->sectionSize(1);
    const auto drag = [&](int delta) {
      const QPoint from(header->sectionViewportPosition(0) +
                            header->sectionSize(0) - 1,
                        grip->height() / 2);
      const QPoint to = from + QPoint(delta, 0);
      QTest::mouseMove(grip, from);
      QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, from);
      QTest::mouseMove(grip, to);
      QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, to);
      QCoreApplication::processEvents();
    };
    drag(-80);
    QCOMPARE(header->sectionSize(0), initial - 80);
    drag(120);
    QCOMPARE(header->sectionSize(0), initial + 40);
    drag(-80);
    QCOMPARE(header->sectionSize(0), initial - 40);
    QCOMPARE(header->sectionSize(1), segment);
    header->setSortIndicator(3, Qt::AscendingOrder);
    QCOMPARE(header->sectionSize(0), initial - 40);
    list.resize(nameOnlyWidth(list), 400);
    QCoreApplication::processEvents();
    QCOMPARE(header->sectionSize(0), list.table()->viewport()->width());
    list.resize(1200, 400);
    QCoreApplication::processEvents();
    QCOMPARE(header->sectionSize(0), initial - 40);
    QCOMPARE(header->sectionSize(1), segment);
  }

  void aListOfFunctionsKeepsTheColumnItIsSortedBy() {
    // A list in an order it does not show reads as no order at all, so the
    // column it is sorted by is the first to stay, ahead of the start.
    Theme::instance().setMode(Theme::Mode::Light);
    Theme::instance().apply();
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Functions);
    constexpr int Start = 2, Length = 3;
    list.model().setLocalRows(functionRows(60));
    list.resize(1200, 400);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    QHeaderView *header = list.table()->header();
    const int startWidth = header->sectionSize(Start);
    const int lengthWidth = header->sectionSize(Length);
    QVERIFY2(lengthWidth <= startWidth, "the length is the wider column");
    // The narrowest list that shows the start shows nothing after it.
    int width = 200;
    for (; width < 1200; width += 2) {
      list.resize(width, 400);
      QCoreApplication::processEvents();
      if (!header->isSectionHidden(Start))
        break;
    }
    QVERIFY(!header->isSectionHidden(Start));
    QVERIFY(header->isSectionHidden(Length));
    // Sorted by its length, the same list shows that column instead.
    header->setSortIndicator(Length, Qt::AscendingOrder);
    QVERIFY(!header->isSectionHidden(Length));
    QVERIFY(header->isSectionHidden(Start));
    QCOMPARE(list.table()->horizontalScrollBar()->maximum(), 0);
    // And it goes back to the start once the length is no longer the order.
    header->setSortIndicator(Start, Qt::AscendingOrder);
    QVERIFY(!header->isSectionHidden(Start));
    QVERIFY(header->isSectionHidden(Length));
  }

  void copyingFromANarrowListOfFunctionsTakesEveryColumn() {
    // What a copy holds does not depend on how wide the list is: the columns
    // that a narrow list has no room for are copied with the others.
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Functions);
    list.model().setLocalRows(functionRows(3));
    list.resize(1200, 300);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    const auto copied = [&](int width) {
      list.resize(width, 300);
      QCoreApplication::processEvents();
      const QModelIndex first = list.model().index(1, 0);
      list.table()->setCurrentIndex(first);
      list.table()->selectionModel()->select(
          first,
          QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
      return list.selectedText();
    };
    const QString wide = copied(1200);
    const QString narrow = copied(nameOnlyWidth(list));
    QVERIFY(list.table()->header()->isSectionHidden(2));
    QCOMPARE(narrow, wide);
    const QStringList fields = narrow.split(QLatin1Char('\t'));
    QCOMPARE(fields.size(), 4);
    QCOMPARE(fields.at(0), QStringLiteral("function_1"));
    QVERIFY(!fields.at(2).isEmpty());
    QVERIFY(!fields.at(3).isEmpty());
  }

  void narrowAddressesKeepTheirDistinctDigits_data() {
    QTest::addColumn<int>("column");
    QTest::newRow("segment and address") << 0;
    QTest::newRow("start address") << 2;
    QTest::newRow("hex length") << 3;
  }

  void narrowAddressesKeepTheirDistinctDigits() {
    QFETCH(int, column);
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    space.reset({QJsonObject{
        {"start", "0x1000"}, {"end", "0x2000"}, {"name", "<PE headers>"}}});
    ChooserView list(session, space,
                     column == 0 ? ChooserKind::Strings
                                 : ChooserKind::Functions);
    auto &model = list.model();
    model.setLocalRows({QJsonObject{{"address", "0x1001"}, {"size", 41}},
                        QJsonObject{{"address", "0x1002"}, {"size", 42}}});
    auto *table = list.table();
    table->ensurePolished();
    const auto first = model.index(0, column);
    const auto second = model.index(1, column);
    if (column == 0)
      QVERIFY(first.data().toString().startsWith("<PE headers>:"));
    QVERIFY(first.data() != second.data());
    // Paint both cells at the same position with no focus or selection.
    // Right elision used to make the two addresses look identical.
    const auto paint = [&](const QModelIndex &index) {
      QStyleOptionViewItem item;
      item.initFrom(table);
      item.widget = table;
      item.textElideMode = table->textElideMode();
      const int digits = column == 0 ? 14 : 6;
      const auto font = index.data(Qt::FontRole).value<QFont>();
      item.rect = QRect(
          0, 0, QFontMetrics(font).horizontalAdvance(QString(digits, '0')), 32);
      QImage image(item.rect.size(), QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::transparent);
      QPainter painter(&image);
      table->itemDelegateForIndex(index)->paint(&painter, item, index);
      painter.end();
      return image;
    };
    QVERIFY(paint(first) != paint(second));
  }

  void stringTypesReadAsMetadata() {
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    for (const auto kind :
         {ChooserKind::Strings, ChooserKind::StringReferences}) {
      ChooserView list(session, space, kind);
      auto &model = list.model();
      model.setLocalRows(
          {QJsonObject{{"type", "windows-1252"}, {"text", "Hello"}}});
      const int type = model.columnCount() - 2;
      const QModelIndex cell = model.index(0, type);
      QCOMPARE(cell.data().toString(), QStringLiteral("windows-1252"));
      QCOMPARE(cell.data(Qt::ForegroundRole).value<QColor>(),
               Theme::instance().color(ColorRole::ChooserMetadata));
      QVERIFY(!model.index(0, type + 1).data(Qt::ForegroundRole).isValid());
      QCOMPARE(cell.data(Qt::TextAlignmentRole).toInt(), int(Qt::AlignCenter));
      QCOMPARE(
          model.headerData(type, Qt::Horizontal, Qt::TextAlignmentRole).toInt(),
          int(Qt::AlignCenter));
      const int width = list.table()->columnWidth(type);
      const auto metrics = list.table()->fontMetrics();
      QVERIFY(width >= metrics.horizontalAdvance(cell.data().toString()));
      QVERIFY(width < 24 * metrics.horizontalAdvance('0'));
    }
  }

  void stringListsKeepTheirTextInView_data() {
    QTest::addColumn<int>("kind");
    QTest::newRow("strings") << int(ChooserKind::Strings);
    QTest::newRow("references") << int(ChooserKind::StringReferences);
    QTest::newRow("computed") << int(ChooserKind::ComputedStrings);
  }

  void stringListsKeepTheirTextInView() {
    QFETCH(int, kind);
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    // The window manager can constrain a top-level window on a scaled
    // display. Give the pane under test its own width, as in the workbench.
    QWidget window;
    ChooserView list(session, space, ChooserKind(kind), &window);
    auto &model = list.model();
    auto *table = list.table();
    auto *header = table->header();
    const int text = model.columnCount() - 1;
    model.setLocalRows({QJsonObject{{"address", "0x401200"},
                                    {"length", 8},
                                    {"type", "UTF-8"},
                                    {"function", "openFile"},
                                    {"disasm", "message"},
                                    {"status", "conditional"},
                                    {"string_address", "0x402000"},
                                    {"text", "<b>Hi</b>\n"}}});
    const QSize wide(1400, 280);
    list.resize(wide);
    window.resize(wide);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QCOMPARE(list.size(), wide);
    QCOMPARE(header->hiddenSectionCount(), 0);
    table->setCurrentIndex(model.index(0, 0));
    const auto original = list.selectedText();
    QCOMPARE(original.split(QLatin1Char('\t')).size(), model.columnCount());
    QVERIFY(original.endsWith(QStringLiteral("<b>Hi</b>\\n")));
    const auto target = list.referenceTarget();
    // Keep the user's address width across both transitions.
    const int addressWidth = header->sectionSize(0) + 50;
    header->resizeSection(0, addressWidth);
    const auto literal = model.index(0, text);

    // A narrow split used to leave the entire string beyond the right edge.
    list.resize(280, 280);
    QTRY_COMPARE(header->sectionSize(text), table->viewport()->width());
    QCOMPARE(table->horizontalScrollBar()->maximum(), 0);
    QCOMPARE(list.selectedText(), original);
    QCOMPARE(list.referenceTarget(), target);
    QCOMPARE(table->currentIndex(), literal);
    const QPoint at = table->visualRect(literal).center();
    QHelpEvent event(QEvent::ToolTip, at, table->viewport()->mapToGlobal(at));
    QCoreApplication::sendEvent(table->viewport(), &event);
    const auto tip = QToolTip::text();
    QToolTip::hideText();
    QVERIFY(tip.contains(QStringLiteral("401200")));
    QVERIFY(tip.contains(QStringLiteral("&lt;b&gt;Hi&lt;/b&gt;")));

    if (model.kind() == ChooserKind::ComputedStrings) {
      const auto *report = list.findChild<QLabel *>("computedStringsStatus");
      const auto *scan = list.findChild<QPushButton *>("computedStringsScan");
      const auto *details =
          list.findChild<QPushButton *>("computedStringsDetails");
      QVERIFY(report && scan && details);
      QTRY_VERIFY(report->y() > scan->geometry().bottom());
      QVERIFY(report->width() >= scan->width() + details->width());
    } else {
      // When the order is by encoding, that column outranks the address.
      const int type = text - 1;
      header->setSortIndicator(type, Qt::AscendingOrder);
      list.resize(36 * table->fontMetrics().horizontalAdvance('0') + 80, 280);
      QTRY_VERIFY(!header->isSectionHidden(type));
      QVERIFY(header->isSectionHidden(0));
      QVERIFY(header->sectionSize(text) >=
              20 * table->fontMetrics().horizontalAdvance('0'));
    }
    list.resize(wide);
    QTRY_COMPARE(header->hiddenSectionCount(), 0);
    QCOMPARE(header->sectionSize(0), addressWidth);
    QCOMPARE(header->length(), table->viewport()->width());
    QCOMPARE(list.selectedText(), original);
  }

  void narrowStringListNavigatesByTheVisibleCell() {
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Strings);
    QJsonArray rows;
    for (int i = 0; i < 40; ++i)
      rows.append(
          QJsonObject{{"address", QStringLiteral("0x%1").arg(i + 1, 0, 16)},
                      {"text", QString::number(i)}});
    list.model().setLocalRows(rows);
    list.resize(240, 200);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    auto *table = list.table();
    QVERIFY(table->isColumnHidden(0));
    list.revealAddress(40);
    QCOMPARE(table->currentIndex().row(), 39);
    QVERIFY(table->viewport()->rect().intersects(
        table->visualRect(table->currentIndex())));
    QTest::keyClick(table, Qt::Key_Up);
    QCOMPARE(table->currentIndex().row(), 38);
    QCOMPARE(list.currentAddress(), std::optional<Address>(39));
  }

  void aCellThatCutsItsTextShortTellsItAll() {
    // A narrow list cuts a long name short with an ellipsis, so that what the
    // name says is in a tooltip: the whole name, and the linkage name after
    // it if the row has one. A cell that shows all of its text has no
    // tooltip of its own.
    Theme::instance().setMode(Theme::Mode::Light);
    Theme::instance().apply();
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Functions);
    const QString longName = QStringLiteral(
        "std::__cxx11::basic_string<char, std::char_traits<char>, "
        "std::allocator<char>>::_M_construct");
    list.model().setLocalRows(QJsonArray{
        QJsonObject{{"display_name", longName}, {"address", "0x1000"}},
        QJsonObject{{"display_name", longName},
                    {"linkage_name", "_ZNSt7__cxx1112basic_string"},
                    {"address", "0x2000"}},
        QJsonObject{{"display_name", "foo"},
                    {"linkage_name", "_Z3foov"},
                    {"address", "0x3000"}},
        QJsonObject{{"display_name", "bar"}, {"address", "0x4000"}},
        QJsonObject{{"display_name", "<b>Preview</b>" + longName},
                    {"address", "0x5000"}}});
    list.resize(302, 300);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    QCoreApplication::processEvents();
    const auto tooltipOf = [&](int row) {
      // A tooltip that is hidden stays for a moment, with its text.
      QToolTip::hideText();
      if (!QTest::qWaitFor([] { return !QToolTip::isVisible(); }, 2000)) {
        QTest::qFail("Previous tooltip is still visible", __FILE__, __LINE__);
        return QString();
      }
      const QRect cell = list.table()->visualRect(list.model().index(row, 0));
      const QPoint at = cell.center();
      QHelpEvent event(QEvent::ToolTip, at,
                       list.table()->viewport()->mapToGlobal(at));
      QCoreApplication::sendEvent(list.table()->viewport(), &event);
      return QToolTip::isVisible() ? QToolTip::text() : QString();
    };
    QCOMPARE(tooltipOf(0), longName);
    QCOMPARE(tooltipOf(1), longName + QLatin1Char('\n') +
                               QStringLiteral("_ZNSt7__cxx1112basic_string"));
    QCOMPARE(tooltipOf(2), QStringLiteral("_Z3foov"));
    QCOMPARE(tooltipOf(3), QString());
    QVERIFY(tooltipOf(4).contains("&lt;b&gt;Preview&lt;/b&gt;"));
    QToolTip::hideText();
  }

  void anEmptyListSaysSoWhereItsRowsWouldBe_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
  }

  void anEmptyListSaysSoWhereItsRowsWouldBe() {
    // A list with nothing to show left its rows' area blank, with only
    // "0 items" in the status line far below. It now says so over the rows'
    // area, once it has settled: not while it waits for its rows.
    QFETCH(bool, dark);
    Theme &theme = Theme::instance();
    theme.setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    theme.apply();
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    ChooserView list(session, space, ChooserKind::Bookmarks);
    list.model().setLocalRows({});
    list.resize(420, 260);
    list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    auto *empty = list.findChild<QLabel *>(QStringLiteral("chooserEmpty"));
    QVERIFY(empty);
    QVERIFY(empty->isVisible());
    QCOMPARE(empty->text(), ChooserView::tr("No items"));
    // Centered in the rows' area, a little above its middle, and out of the
    // pointer's way.
    const QRect area = list.table()->viewport()->rect();
    QVERIFY2(area.contains(empty->geometry()),
             qPrintable(QStringLiteral("%1 outside %2")
                            .arg(QDebug::toString(empty->geometry()))
                            .arg(QDebug::toString(area))));
    QVERIFY(qAbs(empty->geometry().center().x() - area.center().x()) <= 1);
    QVERIFY(empty->geometry().center().y() < area.center().y());
    QVERIFY(empty->testAttribute(Qt::WA_TransparentForMouseEvents));
    // It is drawn, in a color that reads on the rows' ground.
    const QImage image = list.table()->viewport()->grab().toImage();
    const qreal scale = image.devicePixelRatio();
    const QRect box(qRound(empty->x() * scale), qRound(empty->y() * scale),
                    qRound(empty->width() * scale),
                    qRound(empty->height() * scale));
    const QColor ground =
        image.pixelColor(box.left() + 1, box.top() + box.height() / 2);
    qreal reading = 0;
    for (int y = box.top(); y <= box.bottom(); ++y)
      for (int x = box.left(); x <= box.right(); ++x)
        reading = std::max(reading, contrast(image.pixelColor(x, y), ground));
    QVERIFY2(
        reading >= 3.0,
        qPrintable(
            QStringLiteral("the text reads at %1:1").arg(reading, 0, 'f', 2)));
    QVERIFY2(contrast(theme.chrome(QLatin1String("SecondaryText")), ground) >=
                 4.5,
             "the color of the text is below 4.5:1 on the ground");
    // Rows take it away, and their absence brings it back.
    list.model().setLocalRows(
        QJsonArray{QJsonObject{{"address", "0x1000"}, {"text", "mark"}}});
    QVERIFY(!empty->isVisible());
    list.model().setLocalRows({});
    QVERIFY(empty->isVisible());
    // A filter that matches nothing says so in its own words, and while the
    // filter waits to search the list is not yet empty.
    list.setFilterText(QStringLiteral("zzz"));
    QVERIFY(!empty->isVisible());
    QTRY_VERIFY(empty->isVisible());
    QCOMPARE(empty->text(), ChooserView::tr("No results"));
  }

  void theComparisonSettingsToggleShowsItsDisclosure_data() {
    QTest::addColumn<int>("mode");
    QTest::addColumn<Qt::LayoutDirection>("direction");
    for (const auto mode :
         {Theme::Mode::Light, Theme::Mode::Dark, Theme::Mode::HighContrastLight,
          Theme::Mode::HighContrastDark})
      for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft})
        QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(int(mode)).arg(
            direction == Qt::LeftToRight ? "left-to-right" : "right-to-left")))
            << int(mode) << direction;
  }

  void theComparisonSettingsToggleShowsItsDisclosure() {
    // Among the row's buttons the bare word "Settings" did not look like
    // something to press. It opens the panel below the row, which its
    // chevron says as a disclosure's does: it points to the end of the line
    // while the panel is closed and down while it is open.
    QFETCH(int, mode);
    QFETCH(Qt::LayoutDirection, direction);
    Theme::instance().setMode(Theme::Mode(mode));
    Theme::instance().apply();
    QGuiApplication::setLayoutDirection(direction);
    const auto restore = qScopeGuard(
        [] { QGuiApplication::setLayoutDirection(Qt::LeftToRight); });
    ComparisonDialog dialog(QStringLiteral("unused-worker"), QString(),
                            nullptr);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *toggle = dialog.findChild<QToolButton *>("comparisonSettings");
    auto *panel = dialog.findChild<QCheckBox *>("comparisonAnalyzeRegions");
    QVERIFY(toggle && panel);
    const Qt::ArrowType closed =
        direction == Qt::RightToLeft ? Qt::LeftArrow : Qt::RightArrow;
    QVERIFY(!panel->isVisible());
    QCOMPARE(toggle->arrowType(), closed);
    // Shrink the mark, not the target. A platform's default tool icon
    // can be taller than the word beside it.
    QCOMPARE(toggle->iconSize(), QSize(12, 12));
    QVERIFY(toggle->height() >= 24);
    // The chevron has room beside the word, and what is drawn changes when
    // the panel opens.
    const int word = toggle->fontMetrics().horizontalAdvance(toggle->text());
    QVERIFY2(toggle->width() >= word + 12,
             qPrintable(QStringLiteral("%1 wide for a word %2 wide")
                            .arg(toggle->width())
                            .arg(word)));
    const QImage shut = toggle->grab().toImage();
    toggle->click();
    QVERIFY(panel->isVisible());
    QCOMPARE(toggle->arrowType(), Qt::DownArrow);
    QVERIFY(toggle->grab().toImage() != shut);
    toggle->click();
    QVERIFY(!panel->isVisible());
    QCOMPARE(toggle->arrowType(), closed);
  }

  void splitterHighlightSpansTheTrack() {
    for (const auto direction : {Qt::Vertical, Qt::Horizontal}) {
      const bool upright = direction == Qt::Vertical;
      const auto at = [upright](int offset, int distance) {
        return upright ? QPoint(2 + offset, distance)
                       : QPoint(distance, 2 + offset);
      };
      QImage frame(upright ? QSize(5, 201) : QSize(201, 5),
                   QImage::Format_ARGB32_Premultiplied);
      frame.fill(Qt::white);
      QPainter painter(&frame);
      paintDeviceSeparator(painter, QRect(at(0, 0), at(0, 200)), direction,
                           Qt::gray, 3, Qt::black);
      painter.end();
      // The highlight runs along the entire seam without filling the
      // grab area. Both sides of a long divider must agree with its middle.
      for (const int distance : {0, 1, 100, 199, 200}) {
        for (const int offset : {-1, 0, 1})
          QCOMPARE(frame.pixelColor(at(offset, distance)), QColor(Qt::black));
        for (const int offset : {-2, 2})
          QCOMPARE(frame.pixelColor(at(offset, distance)), QColor(Qt::white));
      }
    }
  }

  void splitterHandlesKeepAHairlineInTheirRoom_data() {
    QTest::addColumn<int>("orientation");
    QTest::addColumn<int>("room");
    QTest::addColumn<qreal>("scale");
    // The theme's own handle is the hairline; a wider one is a gutter
    // between panes whose controls would otherwise touch the line.
    for (const auto orientation : {Qt::Horizontal, Qt::Vertical})
      for (const int room : {1, 13})
        for (const qreal scale : {1.0, 1.25, 1.5, 1.75, 2.0})
          QTest::newRow(qPrintable(
              QStringLiteral("%1-%2-%3x")
                  .arg(orientation == Qt::Horizontal ? "beside" : "above")
                  .arg(room)
                  .arg(scale)))
              << int(orientation) << room << scale;
  }

  void splitterHandlesKeepAHairlineInTheirRoom() {
    QFETCH(int, orientation);
    QFETCH(int, room);
    QFETCH(qreal, scale);
    Theme::instance().setMode(Theme::Mode::Dark);
    Theme::instance().apply();
    const Theme &theme = Theme::instance();
    const QColor surface = theme.chrome("Window");
    const QColor line = theme.chrome("DockSeparator");
    QSplitter splitter{Qt::Orientation(orientation)};
    splitter.setAutoFillBackground(true);
    auto *first = new QWidget;
    auto *second = new QWidget;
    splitter.addWidget(first);
    splitter.addWidget(second);
    splitter.setChildrenCollapsible(false);
    splitter.setHandleWidth(room);
    splitter.resize(240, 140);
    splitter.show();
    QVERIFY(QTest::qWaitForWindowExposed(&splitter));
    QImage image(QSize(240, 140) * scale, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(scale);
    image.fill(surface);
    splitter.render(&image);
    // Across the handle, from one pane to the other: the surface, and one
    // device pixel of the hairline in the middle.  A handle filled whole was
    // a band as wide as its room.
    const bool beside = orientation == Qt::Horizontal;
    const int from =
        beside ? first->geometry().right() + 1 : first->geometry().bottom() + 1;
    const int to =
        beside ? second->geometry().left() : second->geometry().top();
    QCOMPARE(to - from, room);
    const int begin = qFloor(from * scale), end = qCeil(to * scale);
    const int along = qRound((beside ? 70 : 120) * scale);
    int lines = 0, before = 0, after = 0;
    for (int at = begin; at < end; ++at) {
      const QColor color =
          image.pixelColor(beside ? QPoint(at, along) : QPoint(along, at));
      if (color.rgb() == line.rgb()) {
        ++lines;
        continue;
      }
      QVERIFY2(
          color.rgb() == surface.rgb(),
          qPrintable(QStringLiteral("%1 at %2").arg(color.name()).arg(at)));
      ++(lines ? after : before);
    }
    QCOMPARE(lines, qFloor(scale));
    QVERIFY2(std::abs(before - after) <= 2,
             qPrintable(
                 QStringLiteral("%1 before, %2 after").arg(before).arg(after)));

    // The same long line must light up on hover and stay lit when the
    // pointer leaves during a drag. The gutter never changes width.
    auto *handle = splitter.handle(1);
    const auto geometry = handle->geometry();
    const QPoint point = beside ? QPoint(handle->rect().center().x(), 8)
                                : QPoint(8, handle->rect().center().y());
    const auto hover = [&](bool inside) {
      const QPoint outside(-1, -1);
      const QPoint pos = inside ? point : outside;
      QHoverEvent event(inside ? QEvent::HoverEnter : QEvent::HoverLeave, pos,
                        handle->mapToGlobal(pos), inside ? outside : point);
      QCoreApplication::sendEvent(handle, &event);
    };
    const auto shows = [&](const QColor &ink) {
      image.fill(surface);
      splitter.render(&image);
      const int cross = begin + before;
      const int length = beside ? image.height() : image.width();
      for (int i = 4; i < length - 4; ++i)
        if (image.pixelColor(beside ? QPoint(cross, i) : QPoint(i, cross)) !=
            ink)
          return false;
      return true;
    };
    const QColor active = theme.chrome("ResizeTrack");
    hover(true);
    QVERIFY(shows(active));
    QCOMPARE(handle->geometry(), geometry);
    QTest::mousePress(handle, Qt::LeftButton, {}, point);
    hover(false);
    const bool held = shows(active);
    QTest::mouseRelease(handle, Qt::LeftButton, {}, point);
    hover(false);
    QVERIFY(held);
    QVERIFY(shows(line));
    QCOMPARE(handle->geometry(), geometry);
  }

  void longMenusScrollWithinOneColumn_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
  }

  void longMenusScrollWithinOneColumn() {
    QFETCH(bool, dark);
    Theme::instance().setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Theme::instance().apply();
    class Menu : public QMenu {
    public:
      using QMenu::columnCount;
      using QMenu::QMenu;
    };
    QWidget anchor;
    anchor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&anchor));
    Menu menu(&anchor);
    auto *first = menu.addAction("First command");
    menu.ensurePolished();
    const QRect available = anchor.screen()->availableGeometry();
    const QRect screen = anchor.screen()->geometry();
    const int rowHeight = menu.actionGeometry(first).height();
    QVERIFY(rowHeight > 0);
    // Windows/KDE may use the taskbar area for popups; Cocoa/GNOME use the
    // available area. Overflow either policy, regardless of resolution/font.
    const int rows = screen.height() / rowHeight + 12;
    for (int i = 1; i < rows; ++i)
      menu.addAction(QString("Command %1").arg(i));
    auto *last = menu.actions().last();
    QSignalSpy triggered(&menu, &QMenu::triggered);
    menu.popup(available.topLeft() + QPoint(20, 20));
    QVERIFY(menu.isVisible());
    QCOMPARE(menu.columnCount(), 1);
    QVERIFY(menu.height() <= screen.height());
    const int left = menu.actionGeometry(first).left();
    for (auto *action : menu.actions())
      QCOMPARE(menu.actionGeometry(action).left(), left);
    QVERIFY(menu.actionGeometry(last).top() >= menu.height());

    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(menu.grab().save(captures + "/long-menu-" +
                               QTest::currentDataTag() + ".png"));
    }
    const auto wheel = [&](int delta) {
      const QPoint center = menu.rect().center();
      QWheelEvent event(center, menu.mapToGlobal(center), {}, QPoint(0, delta),
                        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
      QApplication::sendEvent(&menu, &event);
    };
    const int beforeWheel = menu.actionGeometry(first).top();
    wheel(-120);
    const int afterWheel = menu.actionGeometry(first).top();
    QVERIFY(afterWheel < beforeWheel);
    wheel(120);
    QVERIFY(menu.actionGeometry(first).top() > afterWheel);

    // The bottom scroller consumes a click and scrolls without activating a
    // command or dismissing the popup. Moving away stops its repeat timer.
    const int scrollerHeight = menu.style()->pixelMetric(
        QStyle::PM_MenuScrollerHeight, nullptr, &menu);
    QVERIFY(scrollerHeight > 0);
    const QPoint down(menu.width() / 2, menu.height() - scrollerHeight / 2 - 1);
    const int beforeArrow = menu.actionGeometry(first).top();
    QTest::mouseClick(&menu, Qt::LeftButton, Qt::NoModifier, down);
    QTRY_VERIFY(menu.actionGeometry(first).top() < beforeArrow);
    QTest::mouseMove(&menu, menu.rect().center());
    QVERIFY(menu.isVisible());
    QCOMPARE(triggered.count(), 0);

    QTest::keyClick(&menu, Qt::Key_End);
    QCOMPARE(menu.activeAction(), last);
    QVERIFY(menu.rect().contains(menu.actionGeometry(last).center()));
    QTest::keyClick(&menu, Qt::Key_Home);
    QCOMPARE(menu.activeAction(), first);
    QVERIFY(menu.rect().contains(menu.actionGeometry(first).center()));
    QTest::keyClick(&menu, Qt::Key_Escape);
    QVERIFY(!menu.isVisible());
  }

  void navigationLegendFitsTheFontAndWrapsAsEntries() {
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    NavigationBand band(session, space);
    QFont large = band.font();
    large.setPixelSize(24);
    band.setFont(large);
    band.resize(2400, 100);
    const int lineHeight = band.minimumSizeHint().height() - 24;
    QVERIFY(lineHeight >= band.fontMetrics().height());
    band.resize(268, 100);
    const int height = band.minimumSizeHint().height();
    QVERIFY(height >= 24 + 2 * lineHeight);
    band.resize(268, height);
    for (auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      band.setLayoutDirection(direction);
      QImage image(band.size(), QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::transparent);
      band.render(&image, {}, {}, QWidget::DrawChildren);
      const int x = direction == Qt::LeftToRight ? 8 : band.width() - 9;
      QCOMPARE(image.pixelColor(x, 24 + lineHeight / 2),
               Theme::instance().color(ColorRole::NavLibraryFunction));
      QSignalSpy jumps(&band, &NavigationBand::navigateRequested);
      QTest::mouseClick(&band, Qt::LeftButton, {}, QPoint(x, height - 4));
      QCOMPARE(jumps.size(), 0);
    }
  }

  void analysisTextKeepsContrastOnCurrentAndLinkedRows_data() {
    addControlThemes();
  }

  void analysisTextKeepsContrastOnCurrentAndLinkedRows() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    // An outlined high-contrast row leaves the page visible. In ordinary
    // themes the row fill can otherwise wash out small digits and comments.
    const auto check = [&](ColorRole ink, QColor paper) {
      const auto color = theme.color(ink);
      const auto ratio = contrast(color, paper);
      QVERIFY2(ratio >= 4.5, qPrintable(QStringLiteral("%1 on %2: %3:1")
                                            .arg(color.name(), paper.name())
                                            .arg(ratio, 0, 'f', 2)));
    };
    const auto current = theme.color(ColorRole::ListingCurrentLine);
    const auto listing = theme.color(ColorRole::ListingBackground);
    for (const auto role : {ColorRole::PrefixRegularFunction,
                            ColorRole::PrefixLibraryFunction,
                            ColorRole::PrefixData,
                            ColorRole::PrefixInstruction,
                            ColorRole::PrefixUnexplored,
                            ColorRole::PrefixExternal,
                            ColorRole::ListingMnemonic,
                            ColorRole::ListingFlowMnemonic,
                            ColorRole::ListingRegister,
                            ColorRole::ListingNumber,
                            ColorRole::ListingCodeName,
                            ColorRole::ListingDataName,
                            ColorRole::ListingString,
                            ColorRole::ListingLibraryName,
                            ColorRole::ListingImportName,
                            ColorRole::ListingError,
                            ColorRole::ListingComment,
                            ColorRole::ListingAutoComment,
                            ColorRole::ListingXref,
                            ColorRole::ListingOpcodeBytes}) {
      check(role, listing);
      check(role, over(current, listing));
    }
    const auto code = theme.color(ColorRole::CodeBackground);
    const auto linked = theme.color(ColorRole::CodeLinkedLine);
    for (const auto role :
         {ColorRole::CodeKeyword, ColorRole::CodeControl, ColorRole::CodeType,
          ColorRole::CodeNumber, ColorRole::CodeString, ColorRole::CodeComment,
          ColorRole::CodeFunction, ColorRole::CodeVariable,
          ColorRole::CodeConstant, ColorRole::CodeLineNumber,
          ColorRole::CodePreprocessor}) {
      check(role, code);
      check(role, over(current, code));
      check(role, over(linked, code));
    }
  }

  void typeEvidenceReadsOnRowsAndPreviews_data() { addControlThemes(); }

  void typeEvidenceReadsOnRowsAndPreviews() {
    QFETCH(int, mode);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(previous); });
    theme.setMode(Theme::Mode(mode));
    const auto base = theme.chrome("Base");
    for (const auto role :
         {ColorRole::FitExact, ColorRole::FitPartial, ColorRole::FitOutside,
          ColorRole::ChooserMetadata, ColorRole::ListingStructOffset}) {
      const auto ink = theme.color(role);
      for (const auto &paper :
           {base, over(theme.chrome("Hover"), base), theme.chrome("Window")})
        QVERIFY2(contrast(ink, paper) >= 4.5,
                 qPrintable(ink.name() + " on " + paper.name()));
    }
  }

  void navigationSwatchesAndHexInksStayLegible() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      for (auto role :
           {ColorRole::NavRegularFunction, ColorRole::NavLibraryFunction,
            ColorRole::NavInstruction, ColorRole::NavData,
            ColorRole::NavUnexplored, ColorRole::NavExternal}) {
        const auto ink = theme.color(role);
        QVERIFY2(contrast(ink, theme.chrome(QStringLiteral("ToolBar"))) >= 3.0,
                 qPrintable(ink.name()));
      }
      if (!theme.highContrast())
        QVERIFY(contrast(theme.color(ColorRole::HexCurrent),
                         theme.color(ColorRole::ListingSelection)) >= 3.0);
      QVERIFY(contrast(theme.color(ColorRole::HexCurrentText),
                       theme.color(ColorRole::HexCurrent)) >= 7.0);
      for (auto role : {ColorRole::HexAddress, ColorRole::HexZero,
                        ColorRole::HexUnmapped, ColorRole::HexAscii}) {
        const auto ink = theme.color(role);
        QVERIFY2(contrast(ink, theme.color(ColorRole::HexBackground)) >= 4.5,
                 qPrintable(ink.name()));
      }
    }
  }

  void locationStatusKeepsTheWholeSelectableLine() {
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    DisassemblyView view(session, space);
    auto *status =
        view.findChild<QLabel *>(QString(), Qt::FindDirectChildrenOnly);
    QVERIFY(status);
    QCOMPARE(status->textFormat(), Qt::PlainText);
    QVERIFY(status->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
    const auto full =
        QStringLiteral("00123456 0000000000111100: <b>") + QString(100, 'x');
    status->setText(full);
    status->resize(225, status->sizeHint().height());
    const auto at = status->rect().center();
    QHelpEvent event(QEvent::ToolTip, at, status->mapToGlobal(at));
    QApplication::sendEvent(status, &event);
    const auto tip = QToolTip::text();
    QToolTip::hideText();
    QVERIFY(tip.contains(QStringLiteral("&lt;b&gt;")));
    status->setSelection(0, full.size());
    QCOMPARE(status->selectedText(), full);
  }

  void navigationStripKeepsItsFullHitArea() {
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    space.reset({QJsonObject{{"start", "0x1000"}, {"end", "0x2000"}}});
    NavigationBand band(session, space);
    band.resize(band.sizeHint());
    QImage image(band.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    band.render(&image, {}, {}, QWidget::DrawChildren);
    const int x = band.width() / 2;
    const QColor strip = Theme::instance().color(ColorRole::NavUnmapped);
    for (int y = 0; y < 24; ++y)
      QCOMPARE(image.pixelColor(x, y) == strip, y >= 6 && y < 18);
    QSignalSpy jumps(&band, &NavigationBand::navigateRequested);
    for (int y : {1, 12, 23, 26})
      QTest::mouseClick(&band, Qt::LeftButton, {}, QPoint(x, y));
    QCOMPARE(jumps.size(), 3);
    QCOMPARE(jumps.at(0), jumps.at(1));
    QCOMPARE(jumps.at(1), jumps.at(2));
  }

  void navigationHoverPreviewsWithoutMovingTheCursor_data() {
    addThemeChoices();
  }

  void navigationHoverPreviewsWithoutMovingTheCursor() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    Session session(QStringLiteral("unused-worker"));
    AddressSpace space;
    space.reset({QJsonObject{
        {"start", "0x1000"}, {"end", "0x2000"}, {"name", ".text"}}});
    // Cocoa can constrain a top-level window to the scaled screen. Grab
    // the wide child so the legend has room for the address on every host.
    QWidget host;
    NavigationBand band(session, space, &host);
    band.setCurrent(0x1100);
    band.resize(1500, band.sizeHint().height());
    host.resize(band.sizeHint());
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QCOMPARE(band.width(), 1500);
    QSignalSpy jumps(&band, &NavigationBand::navigateRequested);
    for (auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      band.setLayoutDirection(direction);
      const auto before = band.grab().toImage();
      const QPointF at(band.width() / 2, 12);
      QMouseEvent hover(QEvent::MouseMove, at, band.mapToGlobal(at),
                        Qt::NoButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(&band, &hover);
      const auto preview = band.grab().toImage();
      const int w = preview.width(), h = preview.height();
      const int y = qRound(24 * band.devicePixelRatioF());
      const QRect readout(direction == Qt::RightToLeft ? 0 : w * 3 / 4, y,
                          w / 4, h - y);
      QVERIFY2(preview.copy(readout) != before.copy(readout),
               direction == Qt::RightToLeft ? "RTL" : "LTR");
      const QRect current(0, 0, w / 5, y);
      QCOMPARE(preview.copy(current), before.copy(current));
      QCOMPARE(jumps.size(), 0);
      if (!captures.isEmpty()) {
        const auto prefix = captures + "/nav-" + QTest::currentDataTag() +
                            (direction == Qt::LeftToRight ? "-ltr" : "-rtl");
        QVERIFY(before.save(prefix + ".png"));
        QVERIFY(preview.save(prefix + "-hover.png"));
      }

      // A scrub keeps its preview even in the gutters. Only pressing or
      // dragging navigates; an idle move never jumps.
      const auto ratio = preview.devicePixelRatio();
      const auto tick = [&](QPointF p) {
        return QPoint(qRound((p.x() - 1) * ratio), qRound(20 * ratio));
      };
      const auto ink = Theme::instance().chrome("Text");
      QCOMPARE(preview.pixelColor(tick(at)), ink);
      QMouseEvent press(QEvent::MouseButtonPress, at, band.mapToGlobal(at),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(&band, &press);
      QCOMPARE(jumps.size(), 1);
      QCOMPARE(band.grab().toImage(), preview);
      const QPointF to(at.x() + 100, 23);
      QMouseEvent drag(QEvent::MouseMove, to, band.mapToGlobal(to),
                       Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(&band, &drag);
      const auto scrub = band.grab().toImage();
      QCOMPARE(scrub.pixelColor(tick(to)), ink);
      QCOMPARE(scrub.pixelColor(tick(at)), before.pixelColor(tick(at)));
      QVERIFY(scrub.copy(readout) != preview.copy(readout));
      QMouseEvent release(QEvent::MouseButtonRelease, to, band.mapToGlobal(to),
                          Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(&band, &release);
      QCOMPARE(jumps.size(), 2);
      QVERIFY(jumps.at(0) != jumps.at(1));
      jumps.clear();

      // Drop an overlong prefix, not the digits; compare with the same
      // location in a nameless region in both reading directions.
      const auto region = [&](const QString &name) {
        space.reset({QJsonObject{
            {"start", "0x1000"}, {"end", "0x2000"}, {"name", name}}});
        return band.grab().toImage().copy(readout);
      };
      const auto longName = region(QString(400, 'x'));
      QVERIFY(longName != before.copy(readout));
      QCOMPARE(longName, region(QString()));
      QCOMPARE(scrub.copy(readout), region(QStringLiteral(".text")));

      QEvent leave(QEvent::Leave);
      QApplication::sendEvent(&band, &leave);
      QCOMPARE(band.grab().toImage(), before);
    }
  }

  void foldSummariesStayQuieterThanTheCurrentLine() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    for (auto mode : {Theme::Mode::Dark, Theme::Mode::Light}) {
      theme.setMode(mode);
      const QColor page = theme.color(ColorRole::CodeBackground);
      const QColor fold = theme.color(ColorRole::CodeFold);
      QVERIFY(contrast(fold, page) <
              contrast(theme.color(ColorRole::ListingCurrentLine), page));
      QVERIFY(contrast(theme.color(ColorRole::CodeComment), fold) >= 4.5);
      QVERIFY(contrast(theme.color(ColorRole::CodeFoldMarker), fold) >= 4.5);
      QVERIFY(contrast(fold, page) <
              contrast(theme.color(ColorRole::CodeLinkedLine), page));
    }
  }

  void codeModesFollowDockWidth_data() { addThemeChoices(); }

  void codeModesFollowDockWidth() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    Session session(QStringLiteral("unused-worker"));
    CodeView view(session, CodeView::pseudocodeRepresentation());
    CodeTextTestAccess::showSourcePage(
        *view.text(),
        {{"text", "int area(int x, int y) { return x * y; }"},
         {"byte_offset", 0},
         {"library_regions",
          QJsonArray{QJsonObject{
              {"id", "area-op"},
              {"display_name", "product"},
              {"foldable", true},
              {"mapping_status", "mapped"},
              {"spans", QJsonArray{QJsonObject{{"begin_byte", 32},
                                               {"end_byte", 37}}}}}}},
         {"dialect", "c"}});
    auto *selector = view.findChild<QComboBox *>();
    auto *fast = view.findChild<QToolButton *>("codeFastMode");
    auto *assembly = view.findChild<QToolButton *>("codeAssemblyMode");
    auto *stack = view.findChild<QToolButton *>("codeStackLayout");
    auto *optimize = view.findChild<QToolButton *>("sourceOptimization");
    auto *lock = view.findChild<QToolButton *>("codeLock");
    auto *fold = view.findChild<QToolButton *>("codeFoldLibrary");
    QVERIFY(selector && fast && assembly && stack && fold && optimize && lock);
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    auto *row = selector->parentWidget();
    view.resize(900, 280);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    lock->setChecked(true);
    const auto version = view.text()->documentVersion();
    for (auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      view.setLayoutDirection(direction);
      for (int width : {240, 300, 900}) {
        view.resize(width, view.height());
        const bool compact = width != 900;
        const auto style =
            compact ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon;
        QTRY_COMPARE(assembly->toolButtonStyle(), style);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        if (width == 240)
          QTRY_VERIFY(assembly->y() > selector->geometry().bottom());
        if (width == 900)
          QTRY_VERIFY(assembly->y() <= selector->geometry().bottom());
        QTRY_VERIFY(row->rect().contains(lock->geometry()));
        QCOMPARE(row->grab().toImage().pixelColor(0, 0),
                 theme.chrome("HeaderBackground"));
        QList<QRect> occupied{selector->geometry()};
        for (auto *mode : {fast, assembly, stack, fold, optimize, lock}) {
          QVERIFY(mode->isVisible());
          if (mode != lock) {
            QCOMPARE(mode->toolButtonStyle(), style);
            QVERIFY(!mode->text().isEmpty());
          }
          QVERIFY(!mode->toolTip().isEmpty());
          QVERIFY(row->rect().contains(mode->geometry()));
          for (const auto &previous : std::as_const(occupied))
            QVERIFY(!previous.intersects(mode->geometry()));
          occupied.append(mode->geometry());
        }
        QVERIFY(view.locked());
        QCOMPARE(view.text()->documentVersion(), version);
        if (!captures.isEmpty() && direction == Qt::LeftToRight) {
          const auto name = width == 240 ? "/code-stacked-"
                            : compact    ? "/code-narrow-"
                                         : "/code-wide-";
          QVERIFY(row->grab().save(captures + name + QTest::currentDataTag() +
                                   ".png"));
        }
      }
    }
  }

  void codeSelectorReadsAsAToolRatherThanAField() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    Session session(QStringLiteral("unused-worker"));
    CodeView view(session, CodeView::pseudocodeRepresentation());
    auto *selector = view.findChild<QComboBox *>();
    QVERIFY(selector && !selector->hasFrame());
    view.resize(640, 260);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    for (auto mode :
         {Theme::Mode::Dark, Theme::Mode::Light, Theme::Mode::HighContrastDark,
          Theme::Mode::HighContrastLight}) {
      theme.setMode(mode);
      view.text()->setFocus();
      selector->setAttribute(Qt::WA_UnderMouse, false);
      // Read the straight top edge and the space above the lettering.
      const auto color = [&](int y) {
        const QImage image = selector->grab().toImage();
        return image.pixelColor(image.width() / 2,
                                qRound(y * image.devicePixelRatio()));
      };
      if (theme.highContrast()) {
        QCOMPARE(color(0), theme.chrome("InputBorder"));
        continue;
      }
      // The selector paints neither edge nor fill over the toolbar.
      QCOMPARE(color(0).alpha(), 0);
      QCOMPARE(color(2).alpha(), 0);
      selector->setAttribute(Qt::WA_UnderMouse, true);
      QCOMPARE(color(2), theme.chrome("ToolBarHover"));
      selector->setAttribute(Qt::WA_UnderMouse, false);
      selector->setFocus(Qt::TabFocusReason);
      QTRY_VERIFY(selector->hasFocus());
      checkFieldFocus(selector->grab().toImage(), theme.chrome("ToolBar"));
      view.text()->setFocus();
      selector->setFocus(Qt::MouseFocusReason);
      QTRY_VERIFY(selector->hasFocus());
      QCOMPARE(color(0).alpha(), 0);
    }
  }

  void narrowBarsOfferMoreInsteadOfForward_data() { addThemeChoices(); }
  void narrowBarsOfferMoreInsteadOfForward() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    theme.apply();
    QWidget window;
    auto *layout = new QVBoxLayout(&window);
    auto *menus = new QMenuBar;
    menus->setNativeMenuBar(false);
    layout->addWidget(menus);
    auto *tools = new QToolBar;
    layout->addWidget(tools);
    for (int i = 1; i <= 12; ++i) {
      const auto title = QStringLiteral("View %1").arg(i);
      menus->addMenu(title)->addAction(title);
      tools->addAction(icon("open"), title);
    }
    // Do not let the menu bar's size hint widen the entire test window.
    menus->setFixedWidth(220);
    tools->setFixedWidth(220);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto more = icon("overflow").pixmap(16, 16).toImage();
    QVERIFY(!more.isNull());
    for (auto *strip :
         {static_cast<QWidget *>(menus), static_cast<QWidget *>(tools)}) {
      auto *button = strip->findChild<QToolButton *>(
          strip == menus ? "qt_menubar_ext_button" : "qt_toolbar_ext_button");
      QVERIFY(button);
      QTRY_VERIFY(button->isVisible());
      QVERIFY(button->width() >= 16);
      QCOMPARE(button->icon().pixmap(16, 16).toImage(), more);
    }
    const auto path = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!path.isEmpty())
      QVERIFY(window.grab().save(path + "/overflow-" + QTest::currentDataTag() +
                                 ".png"));
  }

  void tabHoverKeepsSelectionOnItsOwnEdge_data() { addThemeChoices(); }
  void tabHoverKeepsSelectionOnItsOwnEdge() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    QTabBar bar;
    bar.ensurePolished();
    const auto face = [&](QStyle::State state) {
      QStyleOptionTab tab;
      tab.initFrom(&bar);
      tab.rect = QRect(0, 0, 140, 32);
      tab.state = state;
      QImage image(tab.rect.size(), QImage::Format_RGB32);
      image.fill(theme.chrome("TabBar"));
      QPainter painter(&image);
      bar.style()->drawControl(QStyle::CE_TabBarTabShape, &tab, &painter, &bar);
      painter.end();
      return image;
    };
    const auto idle = face(QStyle::State_Enabled);
    const auto over = face(QStyle::State_Enabled | QStyle::State_MouseOver);
    const auto current = QStyle::State_Enabled | QStyle::State_Selected;
    QCOMPARE(face(QStyle::State_MouseOver), idle);
    QCOMPARE(face(current | QStyle::State_MouseOver), face(current));
    if (theme.highContrast()) {
      QCOMPARE(over.pixelColor(70, 0), idle.pixelColor(70, 0));
      QCOMPARE(over.pixelColor(70, 31), theme.chrome("TabSeparator"));
      QCOMPARE(face(current).pixelColor(70, 0),
               theme.chrome("TabActiveBorder"));
    } else {
      const auto wash = over.pixelColor(70, 16);
      QCOMPARE(wash, theme.chrome("TabHover"));
      QVERIFY(contrast(wash, idle.pixelColor(70, 16)) >= 1.06);
      QVERIFY(contrast(theme.chrome("TabHoverText"), wash) >= 4.5);
    }
    QCOMPARE(theme.chrome("MenuBarSelection"), theme.chrome("ToolBarHover"));
    // The tab strip, heading and page read as three related planes.
    // A flat high contrast theme uses its existing lines instead.
    if (!theme.highContrast()) {
      const auto page = theme.chrome("TabActive");
      const auto heading = theme.chrome("HeaderBackground");
      const auto strip = theme.chrome("TabBar");
      QVERIFY(contrast(heading, page) > 1.0);
      QVERIFY(contrast(heading, page) < contrast(strip, page));
      QCOMPARE(strip, theme.chrome("TabSeparator"));
    }
  }

  void hoveringATabDoesNotMakeItLookCurrent() {
    auto &theme = Theme::instance();
    const auto choice = theme.choice();
    const auto restore = qScopeGuard([&] { theme.setChoice(choice); });
    for (auto mode : {Theme::Mode::Dark, Theme::Mode::Light}) {
      theme.setMode(mode);
      QTabBar bar;
      bar.ensurePolished();
      QStyleOptionTab tab;
      tab.initFrom(&bar);
      tab.rect = QRect(0, 0, 180, 36);
      tab.text = QStringLiteral("Segments");
      tab.state = QStyle::State_Enabled;
      const auto draw = [&] {
        QImage image(tab.rect.size(), QImage::Format_RGB32);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        bar.style()->drawControl(QStyle::CE_TabBarTab, &tab, &painter, &bar);
        painter.end();
        // Measure the lettering against the same strip in all three states.
        const QColor fill = theme.chrome("TabBar");
        qreal strongest = 1;
        for (int y = 0; y < image.height(); ++y)
          for (int x = 0; x < image.width(); ++x)
            strongest =
                std::max(strongest, contrast(image.pixelColor(x, y), fill));
        return strongest;
      };
      const auto idle = draw();
      tab.state |= QStyle::State_MouseOver;
      const auto hover = draw();
      tab.state |= QStyle::State_Selected;
      const auto unfocused = draw();
      tab.state |= QStyle::State_Active;
      const auto current = draw();
      QVERIFY(idle < hover);
      QVERIFY(hover < unfocused);
      QVERIFY(unfocused < current);
    }
  }

  void dockTabTitleFollowsPaneFocus_data() {
    QTest::addColumn<int>("mode");
    QTest::newRow("dark") << int(Theme::Mode::Dark);
    QTest::newRow("light") << int(Theme::Mode::Light);
    QTest::newRow("hc-dark") << int(Theme::Mode::HighContrastDark);
    QTest::newRow("hc-light") << int(Theme::Mode::HighContrastLight);
  }

  void dockTabTitleFollowsPaneFocus() {
    QFETCH(int, mode);
    Theme &theme = Theme::instance();
    const auto restore = qScopeGuard([&] { theme.setMode(Theme::Mode::Dark); });
    theme.setMode(Theme::Mode(mode));
    const QColor mark = theme.chrome("TabActiveBorder");
    QVERIFY(contrast(mark, theme.chrome("TabActive")) >= 3.0);

    namespace KD = KDDockWidgets;
    KD::QtWidgets::MainWindow window("tab-focus");
    KD::QtWidgets::DockWidget left("Functions"), right("View");
    for (auto *dock : {&left, &right}) {
      dock->setWidget(new QLineEdit);
      window.addDockWidget(dock, KD::Location_OnRight);
    }
    window.resize(560, 200);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto bars = window.findChildren<QTabBar *>();
    QCOMPARE(bars.size(), 2);
    QHash<QTabBar *, QImage> previous;
    // A grab of the tab alone misses the unused part of a dock's strip.
    const auto desktop = window.grab().toImage();
    for (auto *bar : bars) {
      const auto *stack = bar->parentWidget();
      const QPoint edge(stack->width() - 8, bar->geometry().center().y());
      const QPoint point =
          stack->mapTo(&window, QStyle::visualPos(stack->layoutDirection(),
                                                  stack->rect(), edge));
      QCOMPARE(desktop.pixelColor(point * desktop.devicePixelRatio()),
               theme.chrome("TabBar"));
    }
    for (auto *dock : {&right, &left}) {
      dock->widget()->setFocus(Qt::MouseFocusReason);
      QTRY_VERIFY(dock->widget()->hasFocus());
      qreal focused = 1, other = 1;
      for (auto *bar : bars) {
        const QImage image = bar->grab(bar->tabRect(0)).toImage();
        // In high contrast both selected tabs have identical ink and
        // paper. The title itself must still tell us which pane is active.
        if (previous.contains(bar)) {
          QCOMPARE(image.size(), previous[bar].size());
          QVERIFY(image != previous[bar]);
        }
        previous.insert(bar, image);
        const auto fill = theme.chrome("TabActive");
        auto &strength = bar->tabText(0) == dock->title() ? focused : other;
        QRect ink;
        for (int y = 0; y < image.height(); ++y)
          for (int x = 0; x < image.width(); ++x) {
            const auto pixel = image.pixelColor(x, y);
            strength = std::max(strength, contrast(pixel, fill));
            if (pixel == mark)
              ink |= QRect(x, y, 1, 1);
          }
        // High contrast needs a visible selection even in the other pane:
        // there the current and background tabs have the very same fill.
        if (theme.highContrast()) {
          QVERIFY(!ink.isEmpty());
          QCOMPARE(ink.top(), 0);
        } else {
          QVERIFY(ink.isEmpty());
        }
      }
      if (!theme.highContrast()) {
        QVERIFY(other >= 4.5);
        QVERIFY(focused > other);
      }
    }
  }

  void tabCloseFollowsThePointer_data() { addThemeChoices(); }
  void tabCloseFollowsThePointer() {
    QFETCH(int, choice);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    QTabBar tabs;
    tabs.setTabsClosable(true);
    tabs.setExpanding(false);
    tabs.addTab(icon(QStringLiteral("functions")), QStringLiteral("Functions"));
    tabs.addTab(icon(QStringLiteral("file")), QStringLiteral("NeverD View-A"));
    tabs.addTab(icon(QStringLiteral("strings")), QStringLiteral("Strings"));
    tabs.setCurrentIndex(1);
    tabs.resize(tabs.sizeHint());
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));
    auto side = static_cast<QTabBar::ButtonPosition>(tabs.style()->styleHint(
        QStyle::SH_TabBar_CloseButtonPosition, nullptr, &tabs));
    auto *button = qobject_cast<QAbstractButton *>(tabs.tabButton(1, side));
    QVERIFY(button && button->isVisible());
    const auto room = button->geometry();
    const auto folder = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    auto capture = [&](const QString &state) {
      if (!folder.isEmpty()) {
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(tabs.grab().save(folder + "/tabs-" + state + "-" +
                                 QTest::currentDataTag() + ".png"));
      }
    };
    button->setAttribute(Qt::WA_UnderMouse, false);
    capture("idle");
    const QImage idle = button->grab().toImage();
    button->setAttribute(Qt::WA_UnderMouse);
    capture("hover");
    const QImage hover = button->grab().toImage();
    button->setDown(true);
    capture("down");
    const QImage down = button->grab().toImage();
    button->setDown(false);
    QCOMPARE(button->geometry(), room);
    QCOMPARE(tabs.currentIndex(), 1);
    QVERIFY(idle != hover);
    QVERIFY(hover != down);
    button->setAttribute(Qt::WA_UnderMouse, false);
    QCOMPARE(button->grab().toImage(), idle);

    // Crossing an inactive tab reveals its close mark before the pointer
    // reaches the button. Both that wash and the button need enough contrast.
    const QColor mark = idle.pixelColor(idle.width() / 2, idle.height() / 2);
    QVERIFY(contrast(mark, theme.chrome("TabHover")) >= 3.0);
    for (const auto *face : {&idle, &hover, &down}) {
      const auto paper =
          face->pixelColor(face->width() / 2, face->height() / 5);
      QVERIFY(contrast(mark, over(paper, theme.chrome("TabActive"))) >= 3.0);
    }
  }

  void tabCloseIconKeepsItsSizeAndInset_data() {
    QTest::addColumn<bool>("docked");
    QTest::addColumn<bool>("dark");
    for (const bool docked : {false, true})
      for (const bool dark : {false, true})
        QTest::newRow(qPrintable(QString(docked ? "dock" : "plain") +
                                 (dark ? "-dark" : "-light")))
            << docked << dark;
  }

  void tabCloseIconKeepsItsSizeAndInset() {
    QFETCH(bool, docked);
    QFETCH(bool, dark);
    Theme::instance().setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Theme::instance().apply();
    KDDockWidgets::QtWidgets::MainWindow window("tab-appearance");
    QTabBar plain;
    QTabBar *tabs = &plain;
    if (docked) {
      auto *dock = new KDDockWidgets::QtWidgets::DockWidget("NeverD View-A");
      dock->setWidget(new QWidget);
      window.addDockWidget(dock, KDDockWidgets::Location_OnLeft);
      window.resize(320, 160);
      window.show();
      QVERIFY(QTest::qWaitForWindowExposed(&window));
      tabs = window.findChild<QTabBar *>();
      QVERIFY(tabs);
    } else {
      tabs->setTabsClosable(true);
      tabs->addTab(QStringLiteral("NeverD View-A"));
      tabs->show();
      QVERIFY(QTest::qWaitForWindowExposed(tabs));
    }
    const auto side =
        static_cast<QTabBar::ButtonPosition>(tabs->style()->styleHint(
            QStyle::SH_TabBar_CloseButtonPosition, nullptr, tabs));
    auto *button = tabs->tabButton(0, side);
    QVERIFY(button);
    const auto capture = button->grab().toImage();
    QRect ink;
    // The close glyph's muted blue is distinct from the neutral tab and hover
    // backgrounds. Measure its visible stroke, not just the button's geometry.
    for (int y = 0; y < capture.height(); ++y)
      for (int x = 0; x < capture.width(); ++x) {
        const auto color = capture.pixelColor(x, y);
        if (color.blue() - color.red() > 15 && color.red() > 70)
          ink |= QRect(x, y, 1, 1);
      }
    const qreal dpr = capture.devicePixelRatio();
    const bool rtl = tabs->isRightToLeft();
    const QRect tab = tabs->tabRect(0);
    const qreal endInset =
        rtl ? button->x() - tab.left() + ink.left() / dpr
            : tab.right() + 1 - button->x() - (ink.right() + 1) / dpr;
    qInfo() << "Tab close button" << button->size() << "DPR" << dpr
            << "glyph physical bounds" << ink << "logical end inset"
            << endInset;
    const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(tabs->grab().save(captures + "/tab-close-" +
                                QTest::currentDataTag() + ".png"));
    }
    // At fractional DPR, antialiasing can leave an edge pixel below the color
    // threshold. Allow one physical pixel, not a fraction of the logical size.
    QVERIFY((ink.width() + 1) / dpr >= 8);
    QVERIFY((ink.height() + 1) / dpr >= 8);
    // The visual center and the click target must agree on both axes.
    QVERIFY(std::abs(ink.left() + ink.right() + 1 - capture.width()) <= 2);
    QVERIFY(std::abs(ink.top() + ink.bottom() + 1 - capture.height()) <= 2);
    // A correctly sized glyph must also have room before the tab's outer edge.
    // Tab text padding alone does not inset Qt's separate close-button widget.
    QVERIFY(endInset >= 8);
    // The button stands the style's inset in from the separator that ends the
    // tab.  Qt's common style kept that room until Qt 6.11; the workbench
    // style keeps it since.
    QCOMPARE(rtl ? button->x() - tab.left() - 1
                 : tab.right() - 1 - button->geometry().right(),
             ::neverd::limits::gui_config::kWorkbenchStyleTabButtonInset);
    if (docked) {
      // Preserve the docking library's workaround for closing a moving tab.
      QCOMPARE(tabs->style()->styleHint(QStyle::SH_Widget_Animation_Duration,
                                        nullptr, tabs),
               0);
    }
  }

  void tabButtonsKeepTheirInset_data() {
    QTest::addColumn<QTabBar::Shape>("shape");
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::addColumn<QRect>("tab");
    QTest::addColumn<QRect>("leading");
    QTest::addColumn<QRect>("trailing");
    const int inset =
        ::neverd::limits::gui_config::kWorkbenchStyleTabButtonInset;
    // A tab away from its bar's origin, with a button 20 pixels square on
    // each side.  Along a horizontal tab the last column is its separator.
    const QRect across(100, 10, 120, 30), along(10, 100, 30, 120);
    const QRect nearStart(100 + inset, 15, 20, 20),
        nearEnd(219 - 20 - inset, 15, 20, 20);
    for (const auto shape : {QTabBar::RoundedNorth, QTabBar::RoundedSouth,
                             QTabBar::TriangularNorth}) {
      const QByteArray name = shape == QTabBar::RoundedSouth ? "south"
                              : shape == QTabBar::RoundedNorth
                                  ? "north"
                                  : "triangular-north";
      QTest::newRow(name.constData())
          << shape << Qt::LeftToRight << across << nearStart << nearEnd;
      // Right to left the tab is the same one seen in a mirror.
      QTest::newRow((name + "-right-to-left").constData())
          << shape << Qt::RightToLeft << across
          << QRect(220 - 20 - inset, 15, 20, 20)
          << QRect(101 + inset, 15, 20, 20);
    }
    // A west tab reads upwards, so its leading button is the lower one; an
    // east tab reads downwards.
    const QRect upper(15, 100 + inset, 20, 20),
        lower(15, 220 - 20 - inset, 20, 20);
    QTest::newRow("west") << QTabBar::RoundedWest << Qt::LeftToRight << along
                          << lower << upper;
    QTest::newRow("east") << QTabBar::RoundedEast << Qt::LeftToRight << along
                          << upper << lower;
  }

  void tabButtonsKeepTheirInset() {
    QFETCH(QTabBar::Shape, shape);
    QFETCH(Qt::LayoutDirection, direction);
    QFETCH(QRect, tab);
    QFETCH(QRect, leading);
    QFETCH(QRect, trailing);
    Theme::instance().setMode(Theme::Mode::Dark);
    Theme::instance().apply();
    QTabBar bar;
    QStyleOptionTab option;
    option.initFrom(&bar);
    option.shape = shape;
    option.direction = direction;
    option.rect = tab;
    option.leftButtonSize = option.rightButtonSize = QSize(20, 20);
    QCOMPARE(bar.style()->subElementRect(QStyle::SE_TabBarTabLeftButton,
                                         &option, &bar),
             leading);
    QCOMPARE(bar.style()->subElementRect(QStyle::SE_TabBarTabRightButton,
                                         &option, &bar),
             trailing);
  }

  void spinBoxTextKeepsTheFieldInset_data() {
    QTest::addColumn<Qt::LayoutDirection>("direction");
    QTest::newRow("left-to-right") << Qt::LeftToRight;
    QTest::newRow("right-to-left") << Qt::RightToLeft;
  }

  void spinBoxTextKeepsTheFieldInset() {
    QFETCH(Qt::LayoutDirection, direction);
    Theme::instance().setMode(Theme::Mode::Dark);
    Theme::instance().apply();
    const int inset =
        ::neverd::limits::gui_config::kWorkbenchStyleFieldTextInset;
    QWidget window;
    window.setLayoutDirection(direction);
    auto *box = new QSpinBox(&window);
    box->setRange(0, 255);
    box->setValue(255);
    box->move(10, 10);
    window.resize(300, 120);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    box->resize(box->sizeHint());
    auto *editor = box->findChild<QLineEdit *>();
    QVERIFY(editor);
    const QRect field = editor->geometry();
    const bool mirrored = direction == Qt::RightToLeft;
    // On the side the buttons leave free the style sheet's box gives the
    // editor the inset at most: its padding makes no second room for the
    // buttons.  The editor's text margin makes up the rest, and keeps the
    // text as far from the buttons.
    const int room = mirrored ? box->width() - 1 - field.right() : field.left();
    QVERIFY2(room <= inset, qPrintable(QStringLiteral("%1").arg(room)));
    const QMargins margins = editor->textMargins();
    QCOMPARE(room + (mirrored ? margins.right() : margins.left()), inset);
    QCOMPARE(mirrored ? margins.left() : margins.right(), inset);
    if (mirrored)
      return;
    // Seen: the number stands clear of the frame.  Its first column of ink
    // is the editor's own two pixels further in, give or take how a
    // platform draws the digit's edge.
    const QImage image =
        box->grab().toImage().convertToFormat(QImage::Format_RGB32);
    int ink = -1;
    for (int x = 1; x < image.width() - 1 && ink < 0; ++x)
      for (int y = 4; y < image.height() - 4 && ink < 0; ++y)
        if (qGray(image.pixel(x, y)) > 150)
          ink = x;
    QVERIFY2(ink >= inset * image.devicePixelRatio(),
             qPrintable(QStringLiteral("%1").arg(ink)));
  }

  void currentItemIsFramedInHighContrastOnly_data() {
    QTest::addColumn<bool>("table");
    QTest::addColumn<bool>("selected");
    QTest::addColumn<bool>("highContrast");
    // A table's cell selected or not, and a tree's row at rest.  The style
    // sheet paints a tree's selected row itself, fill and no frame.  A
    // high-contrast theme frames the current item; the others show it by
    // its selection or hover fill alone.
    for (const bool highContrast : {true, false}) {
      const char *theme = highContrast ? "high-contrast" : "dark";
      QTest::addRow("%s-table-cell", theme) << true << false << highContrast;
      QTest::addRow("%s-table-selected-cell", theme)
          << true << true << highContrast;
      QTest::addRow("%s-tree-row", theme) << false << false << highContrast;
    }
  }

  void currentItemIsFramedInHighContrastOnly() {
    QFETCH(bool, table);
    QFETCH(bool, selected);
    QFETCH(bool, highContrast);
    auto &theme = Theme::instance();
    const auto mode = theme.mode();
    const auto restore = qScopeGuard([&] {
      theme.setMode(mode);
      theme.apply();
    });
    theme.setMode(highContrast ? Theme::Mode::HighContrastDark
                               : Theme::Mode::Dark);
    theme.apply();
    std::unique_ptr<QAbstractItemView> view;
    if (table)
      view = std::make_unique<QTableView>();
    else
      view = std::make_unique<QTreeView>();
    view->ensurePolished();
    // The item as a delegate hands it to the view's style while the view has
    // keyboard focus on it.
    QStyleOptionViewItem item;
    item.initFrom(view.get());
    item.widget = view.get();
    item.rect = QRect(4, 4, 120, 24);
    item.text = QStringLiteral("cell");
    item.features = QStyleOptionViewItem::HasDisplay;
    item.state |=
        QStyle::State_Enabled | QStyle::State_Active | QStyle::State_HasFocus;
    if (selected)
      item.state |= QStyle::State_Selected;
    QImage image(128, 32, QImage::Format_ARGB32_Premultiplied);
    image.fill(Theme::instance().chrome(QStringLiteral("Base")));
    {
      QPainter painter(&image);
      view->style()->drawControl(QStyle::CE_ItemViewItem, &item, &painter,
                                 view.get());
      // A tree outlines its current row itself, as QTreeView::drawRow does:
      // the frame of the whole row, with the view as its style object and
      // no widget.
      if (!table) {
        QStyleOptionFocusRect row;
        row.QStyleOption::operator=(item);
        row.state |= QStyle::State_KeyboardFocusChange;
        row.styleObject = view.get();
        view->style()->drawPrimitive(QStyle::PE_FrameFocusRect, &row, &painter);
      }
    }
    const QColor focus = Theme::instance().chrome(QStringLiteral("Focus"));
    int framed = 0;
    for (int y = 0; y < image.height(); ++y)
      for (int x = 0; x < image.width(); ++x)
        if (image.pixelColor(x, y) == focus)
          ++framed;
    // The straight runs of the four sides, short of the rounded corners.
    if (highContrast)
      QVERIFY2(framed >= 2 * (item.rect.width() + item.rect.height()) - 24,
               qPrintable(QString::number(framed)));
    else
      QCOMPARE(framed, 0);
  }

  void interfaceGlyphsFollowTheChosenRegion() {
    const auto original = currentLanguage();
    const QLocale desktop;
    const auto restore = qScopeGuard([&] {
      QLocale::setDefault(desktop);
      applyLanguage(original);
    });
    // The same regional TTC face can still shape a different comma, stop
    // or Han character when the system locale differs from the UI.
    const auto sample = [](const QFont &font) {
      QImage image(440, 54, QImage::Format_RGB32);
      image.fill(Qt::black);
      QPainter painter(&image);
      painter.setFont(font);
      painter.setPen(Qt::white);
      painter.drawText(2, 38, QStringLiteral("8，34。骨、直、角、海、户"));
      painter.end();
      return image;
    };
    for (const auto *language : {"zh-CN", "zh-TW", "ja", "ko"}) {
      const QLocale other(QLatin1String(language) == "zh-TW" ? "zh_CN"
                                                             : "zh_TW");
      QLocale::setDefault(other);
      applyLanguage(QLatin1String(language));
      QCOMPARE(QLocale(), other);
      QLineEdit field;
      field.ensurePolished();
      for (auto font :
           {QApplication::font(), field.font(), Theme::instance().codeFont()}) {
        font.setPixelSize(26);
        QLocale::setDefault(other);
        const auto actual = sample(font);
        QLocale::setDefault(QLocale(QLatin1String(language)));
        font.unsetFeature(QFont::Tag("locl"));
        QCOMPARE(actual, sample(font));
      }
    }
    applyLanguage(QStringLiteral("en"));
    QVERIFY(!QApplication::font().isFeatureSet(QFont::Tag("locl")));
    QVERIFY(!Theme::instance().codeFont().isFeatureSet(QFont::Tag("locl")));
  }

  void bundledFontsCoverInterfaceLanguages() {
    const auto original = currentLanguage();
    const auto restore = qScopeGuard([&] { applyLanguage(original); });
    for (const auto &language : languages()) {
      applyLanguage(language.code);
      const auto sample =
          QString::fromUtf8("Open 中國 日本語 한글 العربية Русский →");
      QTextLayout layout(sample, QApplication::font());
      layout.beginLayout();
      auto line = layout.createLine();
      line.setLineWidth(2000);
      layout.endLayout();
      const auto runs = layout.glyphRuns(0, -1, QTextLayout::RetrieveAll);
      QVERIFY(!runs.isEmpty());
      for (const auto &run : runs) {
        QString text;
        for (const auto index : run.stringIndexes())
          text += sample.at(index);
        const auto diagnostic =
            QStringLiteral("%1: %2 rendered [%3]")
                .arg(language.code, run.rawFont().familyName(), text);
        const auto family = run.rawFont().familyName();
        QVERIFY2(family == "Noto Sans" || family == "Noto Sans Arabic" ||
                     family == "Noto Sans Symbols 2" ||
                     family == "JetBrains Mono NL" ||
                     family.startsWith("Noto Sans CJK "),
                 qPrintable(diagnostic));
        for (const auto glyph : run.glyphIndexes())
          QVERIFY(glyph != 0);
      }
    }
    auto code = Theme::defaultCodeFont();
    QCOMPARE(QFontInfo(code).family(), QString("JetBrains Mono NL"));
    QVERIFY(QFontInfo(code).fixedPitch());
    QVERIFY(QFontDatabase::isFixedPitch(code.family()));
    for (const int size : {6, 10, 14, 24, 48}) {
      code.setPointSize(size);
      const QFontMetricsF metrics(code);
      QCOMPARE(metrics.horizontalAdvance("WWWW"),
               metrics.horizontalAdvance("iiii"));
    }
  }

  void defaultFontSizesFollowThePlatform() {
    Theme::instance().apply();
    const auto ui = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    const auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const auto code = Theme::defaultCodeFont();
    const auto reading = QApplication::font();
#ifdef Q_OS_WIN
    QCOMPARE(QFontInfo(reading).pixelSize(),
             std::max(13, QFontInfo(ui).pixelSize()));
    QVERIFY(QFontInfo(reading).weight() >= QFont::DemiBold);
    QCOMPARE(QFontInfo(code).weight(), QFont::Bold);
    QCOMPARE(code.hintingPreference(), QFont::PreferNoHinting);
#else
    QCOMPARE(reading.pointSizeF(), ui.pointSizeF());
    QCOMPARE(reading.pixelSize(), ui.pixelSize());
#endif
    QCOMPARE(code.pointSizeF(), reading.pointSizeF());
    QCOMPARE(code.pixelSize(), reading.pixelSize());
    QLineEdit field("Address or expression");
    field.ensurePolished();
    QCOMPARE(QFontInfo(field.font()).pixelSize(),
             QFontInfo(reading).pixelSize());
    qInfo() << "Platform font sizes: UI" << ui.pointSizeF() << "pt /"
            << QFontInfo(ui).pixelSize() << "px; code" << code.pointSizeF()
            << "pt /" << QFontInfo(code).pixelSize() << "px; system fixed font"
            << fixed.pointSizeF() << "pt; screen DPI"
            << QGuiApplication::primaryScreen()->logicalDotsPerInch() << "DPR"
            << QGuiApplication::primaryScreen()->devicePixelRatio();
  }

  void startupFontOverrideLeavesSavedChoiceIntact() {
    auto &theme = Theme::instance();
    const auto original = theme.codeFont();
    const auto restore = qScopeGuard([&] { theme.setCodeFont(original); });
    QFont custom = original;
    custom.setPointSize(17);
    custom.setBold(true);
    theme.setCodeFont(custom);
    const auto saved = QSettings().value("appearance/codeFont");
    theme.startWithDefaultCodeFont();
    theme.apply();
    QCOMPARE(theme.codeFont(), Theme::defaultCodeFont());
    QCOMPARE(QSettings().value("appearance/codeFont"), saved);
  }

  void codeFontZoomPreservesFractionalAndPixelSizes_data() {
    QTest::addColumn<bool>("pixels");
    QTest::newRow("fractional-points") << false;
    QTest::newRow("logical-pixels") << true;
  }

  void codeFontZoomPreservesFractionalAndPixelSizes() {
    QFETCH(bool, pixels);
    auto &theme = Theme::instance();
    const auto original = theme.codeFont();
    const auto restore = qScopeGuard([&] { theme.setCodeFont(original); });
    QFont chosen = original;
    chosen.setItalic(true);
    if (pixels)
      chosen.setPixelSize(18);
    else
      chosen.setPointSizeF(10.5);
    theme.setCodeFont(chosen);
    theme.apply();
    QCOMPARE(theme.codeFont().pointSizeF(), chosen.pointSizeF());
    QCOMPARE(theme.codeFont().pixelSize(), chosen.pixelSize());
    const qreal initial =
        pixels ? QFontInfo(chosen).pointSizeF() : chosen.pointSizeF();
    theme.zoomCodeFont(1);
    QCOMPARE(theme.codeFont().pointSizeF(), initial + 1);
    theme.zoomCodeFont(-1);
    QCOMPARE(theme.codeFont().pointSizeF(), initial);
    theme.resetCodeFontSize();
    const auto defaults = Theme::defaultCodeFont();
    QCOMPARE(theme.codeFont().pointSizeF(), defaults.pointSizeF());
    QCOMPARE(theme.codeFont().pixelSize(), defaults.pixelSize());
    QCOMPARE(theme.codeFont().family(), chosen.family());
    QVERIFY(theme.codeFont().italic());
    QLineEdit field;
    field.ensurePolished();
    QCOMPARE(QFontInfo(field.font()).pixelSize(),
             QFontInfo(defaults).pixelSize());
  }

  void clientResizeKeepsOppositeEdgesAndBounds_data() {
    QTest::addColumn<bool>("restartAtMaximum");
    QTest::newRow("held-through-maximum") << false;
    QTest::newRow("restart-at-maximum") << true;
  }

  void clientResizeKeepsOppositeEdgesAndBounds() {
    QFETCH(bool, restartAtMaximum);
    const QString platform = QGuiApplication::platformName();
    if (platform != "offscreen" && platform != "cocoa")
      QSKIP("These platforms use native resize; docking tests drive it.");
    QWidget window;
    window.setMinimumSize(240, 180);
    window.setMaximumSize(500, 400);
    QVERIFY(WindowFrame::attach(window));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    for (const auto edges :
         {Qt::Edges(Qt::LeftEdge), Qt::Edges(Qt::RightEdge),
          Qt::Edges(Qt::TopEdge), Qt::Edges(Qt::BottomEdge),
          Qt::LeftEdge | Qt::TopEdge, Qt::RightEdge | Qt::TopEdge,
          Qt::LeftEdge | Qt::BottomEdge, Qt::RightEdge | Qt::BottomEdge}) {
      window.setGeometry(100, 100, 320, 240);
      QCoreApplication::processEvents();
      const QRect original = window.geometry();
      const QPoint press(edges & Qt::LeftEdge    ? 2
                         : edges & Qt::RightEdge ? window.width() - 3
                                                 : window.width() / 2,
                         edges & Qt::TopEdge      ? 2
                         : edges & Qt::BottomEdge ? window.height() - 3
                                                  : window.height() / 2);
      QPoint global = window.mapToGlobal(press);
      const auto send = [&](QEvent::Type type, QPoint at) {
        QMouseEvent event(
            type, window.mapFromGlobal(at), at,
            type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
            type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
            Qt::NoModifier);
        QCoreApplication::sendEvent(window.windowHandle(), &event);
      };
      send(QEvent::MouseButtonPress, global);
      const QPoint delta(edges & Qt::LeftEdge    ? -40
                         : edges & Qt::RightEdge ? 40
                                                 : 0,
                         edges & Qt::TopEdge      ? -30
                         : edges & Qt::BottomEdge ? 30
                                                  : 0);
      send(QEvent::MouseMove, global + delta * 100);
      QCOMPARE(window.width(), delta.x() ? 500 : original.width());
      QCOMPARE(window.height(), delta.y() ? 400 : original.height());
      // Cocoa may classify the constrained maximum as a zoomed window.
      // Reproduce that notification on the headless backend as well.
      if (platform == QLatin1String("offscreen")) {
        window.windowHandle()->setWindowStates(Qt::WindowMaximized);
        QWindowStateChangeEvent maximized(Qt::WindowNoState);
        QCoreApplication::sendEvent(window.windowHandle(), &maximized);
      }
      QVERIFY(QWidget::mouseGrabber() == &window);
      if (platform == QLatin1String("offscreen")) {
        window.windowHandle()->setWindowStates(Qt::WindowNoState);
        QWindowStateChangeEvent restored(Qt::WindowMaximized);
        QCoreApplication::sendEvent(window.windowHandle(), &restored);
      }
      if (restartAtMaximum) {
        send(QEvent::MouseButtonRelease, global + delta * 100);
        const QPoint edge(edges & Qt::LeftEdge    ? 2
                          : edges & Qt::RightEdge ? window.width() - 3
                                                  : window.width() / 2,
                          edges & Qt::TopEdge      ? 2
                          : edges & Qt::BottomEdge ? window.height() - 3
                                                   : window.height() / 2);
        global = window.mapToGlobal(edge);
        send(QEvent::MouseButtonPress, global);
      }
      QVERIFY2(QWidget::mouseGrabber() == &window,
               qPrintable(QStringLiteral("Resize lost its grab in state %1")
                              .arg(int(window.windowState()))));
      // Cocoa can report the same normal state during a geometry change.
      // That notification must not end the gesture before its release.
      QWindowStateChangeEvent unchanged(window.windowState());
      QCoreApplication::sendEvent(window.windowHandle(), &unchanged);
      send(QEvent::MouseMove, global - delta * 100);
      QCOMPARE(window.width(), delta.x() ? 240 : original.width());
      QCOMPARE(window.height(), delta.y() ? 180 : original.height());
      if (restartAtMaximum) {
        send(QEvent::MouseButtonRelease, global - delta * 100);
        if (edges & Qt::LeftEdge)
          QCOMPARE(window.geometry().right(), original.right());
        else
          QCOMPARE(window.x(), original.x());
        if (edges & Qt::TopEdge)
          QCOMPARE(window.geometry().bottom(), original.bottom());
        else
          QCOMPARE(window.y(), original.y());
        continue;
      }
      send(QEvent::MouseMove, global + delta);
      send(QEvent::MouseButtonRelease, global + delta);
      QCOMPARE(window.width(), original.width() + (delta.x() ? 40 : 0));
      QCOMPARE(window.height(), original.height() + (delta.y() ? 30 : 0));
      if (edges & Qt::LeftEdge)
        QCOMPARE(window.geometry().right(), original.right());
      else
        QCOMPARE(window.x(), original.x());
      if (edges & Qt::TopEdge)
        QCOMPARE(window.geometry().bottom(), original.bottom());
      else
        QCOMPARE(window.y(), original.y());
    }
  }

private:
  QTemporaryDir settings_;
};

// QTEST_MAIN forces 96 DPI, which masks Cocoa's native point-size behavior.
// Appearance checks and their captures must use the same DPI as the product.
int main(int argc, char **argv) {
  AppearanceTests::initMain();
  QApplication app(argc, argv);
  AppearanceTests tests;
  return QTest::qExec(&tests, argc, argv);
}
#include "AppearanceTests.moc"
