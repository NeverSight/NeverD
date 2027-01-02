//===- NativeUiTests.cpp - Workbench UI plugin qualification -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ActionRegistry.h"
#include "AnalysisPlugins.h"
#include "BytecodeView.h"
#include "CodeView.h"
#include "DisassemblyView.h"
#ifdef TEST_DOCUMENT_WORKER
#include "DocumentFixtures.h"
#endif
#include "Docking.h"
#include "GuiPluginUiHost.h"
#include "ListingView.h"
#include "LoadFileDialog.h"
#include "MainWindow.h"
#include "OutputWindow.h"
#include "PluginManagerDialog.h"
#include "PluginServices.h"
#include "Session.h"
#include "SettingsKeys.h"
#include "Theme.h"
#include "WindowFrame.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#ifdef TEST_HARNESS_UI
#include "../../neverd-harness/tests/GuiModelServer.h"
#endif

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QDirListing>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontInfo>
#include <QIcon>
#include <QImage>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QStyle>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QTranslator>
#include <QTreeWidget>
#include <QWheelEvent>
#include <QWindow>
#include <memory>
#include <numbers>

using namespace neverd::gui;

namespace {
class ScopedTestSettings {
public:
  explicit ScopedTestSettings(const QString &name)
      : Organization(QCoreApplication::organizationName()),
        Application(QCoreApplication::applicationName()),
        Format(QSettings::defaultFormat()) {
    QCoreApplication::setOrganizationName("NeverDNativeUiTests");
    QCoreApplication::setApplicationName(name);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       Directory.path());
  }
  ~ScopedTestSettings() {
    QCoreApplication::setOrganizationName(Organization);
    QCoreApplication::setApplicationName(Application);
    QSettings::setDefaultFormat(Format);
  }
  bool isValid() const { return Directory.isValid(); }
  QString filePath(const QString &name) const {
    return Directory.filePath(name);
  }

private:
  QTemporaryDir Directory;
  QString Organization, Application;
  QSettings::Format Format;
};

// Keep each live plugin fixture out of the user's saved chats and settings.
[[nodiscard]] auto useHarnessHome(const QString &path) {
  const auto prior = qgetenv("NEVERD_HARNESS_HOME");
  qputenv("NEVERD_HARNESS_HOME", path.toUtf8());
  return qScopeGuard([prior] {
    if (prior.isNull())
      qunsetenv("NEVERD_HARNESS_HOME");
    else
      qputenv("NEVERD_HARNESS_HOME", prior);
  });
}

bool write(const QString &path, const QByteArray &bytes) {
  QFile file(path);
  return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool write(const QString &path, const QJsonObject &object) {
  return write(path, QJsonDocument(object).toJson());
}

/// Whether \p view stands where a new conversation opens in \p window: at
/// the golden section of the free room across, on the side a line starts
/// from, and in the middle down.
bool restsIn(const QWidget &window, const QWidget &view) {
  const double share = view.layoutDirection() == Qt::RightToLeft
                           ? std::numbers::phi - 1
                           : 2 - std::numbers::phi;
  return view.pos() == QPoint(qRound(share * (window.width() - view.width())),
                              (window.height() - view.height()) / 2);
}

void captureChat(QWidget *widget, const QString &name) {
  const auto out = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
  if (out.isEmpty())
    return;
  QVERIFY(QDir().mkpath(out));
  QVERIFY(widget->grab().save(QDir(out).filePath(name + ".png")));
}

void checkChatIcon(const QIcon &icon, const char *role) {
  const auto mark = icon.pixmap(16, 16).toImage();
  QVERIFY(!mark.isNull());
  QCOMPARE(mark, icon.pixmap(16, 16, QIcon::Active).toImage());
  QCOMPARE(mark, icon.pixmap(16, 16, QIcon::Selected).toImage());
  const auto target = Theme::instance().chrome(QLatin1String(role));
  for (int y = 0; y < mark.height(); ++y)
    for (int x = 0; x < mark.width(); ++x) {
      const auto sample = mark.pixelColor(x, y);
      if (sample.alpha() > 128 && qAbs(sample.red() - target.red()) <= 1 &&
          qAbs(sample.green() - target.green()) <= 1 &&
          qAbs(sample.blue() - target.blue()) <= 1)
        return;
    }
  QFAIL(role);
}

// Sample the strip, including the surface below the button. Keep the pointer
// on the same tool through the press, without invoking its command.
void checkChatFeedback(QAbstractButton *button, const QString &name) {
  QVERIFY(button && button->isVisible() && button->isEnabled());
  auto *strip = button->parentWidget();
  const auto rect = button->geometry();
  const auto image = [&] { return strip->grab(rect).toImage(); };
  button->setAttribute(Qt::WA_UnderMouse, false);
  const auto idle = image();
  button->setAttribute(Qt::WA_UnderMouse);
  const auto hover = image();
  captureChat(strip, name + "-hover");
  if (Theme::instance().highContrast() && qobject_cast<QToolButton *>(button)) {
    // In contrast themes hover changes the outline. The mark is already
    // full strength before a pointer or keyboard reaches it.
    const int inset = qRound(8 * idle.devicePixelRatio());
    const auto inside = idle.rect().adjusted(inset, inset, -inset, -inset);
    QVERIFY(!inside.isEmpty());
    QCOMPARE(idle.copy(inside), hover.copy(inside));
  }
  button->setDown(true);
  const auto pressed = image();
  captureChat(strip, name + "-pressed");
  button->setDown(false);
  button->setAttribute(Qt::WA_UnderMouse, false);
  QVERIFY(hover != idle && pressed != hover && pressed != idle);
  QCOMPARE(button->geometry(), rect);
  QCOMPARE(image(), idle);
}

void checkChatWindow(QDialog *dialog, QWidget *panel) {
  QVERIFY(dialog && dialog->isVisible());
  QCOMPARE(dialog->windowHandle()->transientParent(),
           panel->window()->windowHandle());
  QCOMPARE(dialog->windowModality(), Qt::WindowModal);
  // Qt::Sheet gives a polished dialog a second, opaque native frame on macOS.
  QCOMPARE(dialog->windowType(), Qt::Dialog);
  QVERIFY(dialog->windowFlags().testFlag(Qt::FramelessWindowHint));
  QVERIFY(dialog->windowFlags().testFlag(Qt::NoDropShadowWindowHint));
  QVERIFY(dialog->testAttribute(Qt::WA_TranslucentBackground));
  // A window can have no native shadow but still paint a black gradient
  // of its own. The attached window must be opaque right to its hairline.
  QVERIFY(QTest::qWaitForWindowExposed(dialog));
  const auto frame = dialog->grab().toImage();
  const auto &theme = Theme::instance();
  const auto stroke =
      theme.highContrast() ? qRound(frame.devicePixelRatio()) : 1;
  const int x = frame.width() / 2;
  const int y = frame.height() / 2;
  for (int n = 0; n < stroke; ++n)
    for (const auto point : {QPoint(n, y), QPoint(frame.width() - 1 - n, y),
                             QPoint(x, n), QPoint(x, frame.height() - 1 - n)})
      QCOMPARE(frame.pixelColor(point), theme.chrome("FloatingWindowBorder"));
  for (const auto point :
       {QPoint(stroke, y), QPoint(frame.width() - 1 - stroke, y),
        QPoint(x, frame.height() - 1 - stroke)})
    QCOMPARE(frame.pixelColor(point),
             dialog->palette().color(dialog->backgroundRole()));
}

// Sample the physical edge, not the widget's logical margin. A second
// frame (or a few fading pixels of shadow) must not surround a sheet.
void checkDecisionFrame(QDialog *dialog) {
  QVERIFY(dialog->windowFlags().testFlag(Qt::NoDropShadowWindowHint));
  const auto frame = dialog->grab().toImage();
  const auto &theme = Theme::instance();
  const auto check = [&](int inset, const QColor &color) {
    const int x = frame.width() / 2;
    const int y = frame.height() / 2;
    for (const auto point :
         {QPoint(inset, y), QPoint(frame.width() - 1 - inset, y),
          QPoint(x, inset), QPoint(x, frame.height() - 1 - inset)})
      QCOMPARE(frame.pixelColor(point), color);
  };
  const int stroke =
      theme.highContrast() ? qRound(frame.devicePixelRatio()) : 1;
  for (int inset = 0; inset < stroke; ++inset)
    check(inset, theme.chrome("FloatingWindowBorder"));
  check(stroke, theme.chrome("Window"));
  for (const auto &corner :
       {frame.rect().topLeft(), frame.rect().topRight(),
        frame.rect().bottomLeft(), frame.rect().bottomRight()})
    QCOMPARE(frame.pixelColor(corner).alpha(), 0);
  // The workbench's tighter button outline must not peek through the
  // rounded answers, even when high contrast draws both contours.
  for (const auto *button :
       dialog->findChildren<QPushButton *>(Qt::FindDirectChildrenOnly)) {
    const auto point =
        (button->pos() + QPoint(2, 0)) * frame.devicePixelRatio();
    QCOMPARE(frame.pixelColor(point), theme.chrome("Window"));
  }
}

// Sample the parent's composited pixels. Grabbing only the mark misses the
// square tool-button wash the workbench can paint behind a caption control.
void checkChatClose(QToolButton *button, const QString &name) {
  QVERIFY(button && button->isVisible() && button->isEnabled());
  auto *bar = button->parentWidget();
  const auto snapshot = [&] { return bar->grab(button->geometry()).toImage(); };
  button->setAttribute(Qt::WA_UnderMouse, false);
  const auto idle = snapshot();
  const auto center = idle.rect().center();
  const auto inside = center + QPoint(qRound(11 * idle.devicePixelRatio()), 0);
  const auto outside = center + QPoint(qRound(14 * idle.devicePixelRatio()), 0);
  QVERIFY(idle.rect().contains(outside));
  const auto &theme = Theme::instance();
  button->setAttribute(Qt::WA_UnderMouse);
  for (const bool down : {false, true}) {
    button->setDown(down);
    auto image = snapshot();
    if (!name.isEmpty())
      captureChat(bar, name + (down ? "-pressed" : "-hover"));
    const auto face =
        theme.chrome(down ? "WindowClosePressed" : "WindowCloseHover");
    QCOMPARE(image.pixelColor(inside), face);
    QCOMPARE(image.pixelColor(outside), idle.pixelColor(outside));
    // At fractional scales the thin diagonal may have no opaque pixel.
    // At least one pixel must still approach the contrast ink.
    const auto text = theme.chrome("WindowCloseText");
    bool found = false;
    for (int y = 0; y < image.height() && !found; ++y)
      for (int x = 0; x < image.width(); ++x) {
        const auto ink = image.pixelColor(x, y);
        if (qAbs(ink.red() - text.red()) < 32 &&
            qAbs(ink.green() - text.green()) < 32 &&
            qAbs(ink.blue() - text.blue()) < 32) {
          found = true;
          break;
        }
      }
    QVERIFY(found);
  }
  button->setDown(false);
  button->setAttribute(Qt::WA_UnderMouse, false);
  QCOMPARE(snapshot(), idle);
}

void clickChatAction(QWidget *panel, const char *name) {
  auto *button = panel->findChild<QToolButton *>("NeverDHarnessMore");
  auto *menu = panel->findChild<QMenu *>("NeverDHarnessMoreMenu");
  QVERIFY(button && menu);
  QTest::mouseClick(button, Qt::LeftButton);
  QTRY_VERIFY(menu->isVisible());
  QCOMPARE(menu->windowHandle()->transientParent(),
           panel->window()->windowHandle());
  auto *action = menu->findChild<QAction *>(QLatin1String(name));
  QVERIFY(action && action->isEnabled());
  const auto area = menu->actionGeometry(action);
  QVERIFY(!area.isEmpty() && menu->rect().contains(area.center()));
  QTest::mouseClick(menu, Qt::LeftButton, {}, area.center());
  QTRY_VERIFY(!menu->isVisible());
}

void dropHarnessImage(QPlainTextEdit *prompt) {
  QImage screenshot(80, 40, QImage::Format_RGB32);
  screenshot.fill(Qt::darkCyan);
  QMimeData mime;
  mime.setImageData(screenshot);
  const QPointF dropPoint = prompt->viewport()->rect().center();
  QDragEnterEvent enter(dropPoint, Qt::CopyAction, &mime, Qt::LeftButton,
                        Qt::NoModifier);
  QDropEvent drop(dropPoint, Qt::CopyAction, &mime, Qt::LeftButton,
                  Qt::NoModifier);
  QApplication::sendEvent(prompt->viewport(), &enter);
  QApplication::sendEvent(prompt->viewport(), &drop);
  QVERIFY(drop.isAccepted());
}

// Preedit is visible ink, not a draft. The hint must return after
// cancellation, and the next composition must commit exactly once.
void checkPreedit(QPlainTextEdit *field, const QString &name) {
  const auto hint = field->placeholderText();
  QVERIFY(!hint.isEmpty() && field->toPlainText().isEmpty());
  QInputMethodEvent compose("ni", {});
  QApplication::sendEvent(field, &compose);
  captureChat(field, name);
  QVERIFY(field->placeholderText().isEmpty());
  QVERIFY(field->toPlainText().isEmpty());
  QInputMethodEvent cancel;
  QApplication::sendEvent(field, &cancel);
  QCOMPARE(field->placeholderText(), hint);
  QVERIFY(field->toPlainText().isEmpty());
  QInputMethodEvent retry("ni", {});
  QApplication::sendEvent(field, &retry);
  QInputMethodEvent commit;
  commit.setCommitString(QStringLiteral("你"));
  QApplication::sendEvent(field, &commit);
  QCOMPARE(field->toPlainText(), QStringLiteral("你"));
  field->clear();
  QCOMPARE(field->placeholderText(), hint);
}

QString prepareInspector(const QString &dir, const QString &id) {
  const QFileInfo module(QStringLiteral(TEST_NATIVE_UI));
  if (!QDir().mkpath(dir) ||
      !QFile::copy(module.filePath(), QDir(dir).filePath(module.fileName())))
    return {};
  const auto path = QDir(dir).filePath("plugin.json");
  const QJsonObject component{
      {"id", "inspector"},
      {"kind", "gui-native"},
      {"interface", "neverd.gui-ui.v1"},
      {"entry", QJsonObject{{"library", module.fileName()}}}};
  if (!write(path, QJsonObject{{"schema", "neverd.plugin-package.v2"},
                               {"id", id},
                               {"name", "Selection Inspector"},
                               {"version", "1.0.0"},
                               {"components", QJsonArray{component}}}))
    return {};
  return path;
}

#ifdef TEST_HARNESS_UI
// Hold the title through the space reserved for the workbench footer, across
// the window edge, and into the desktop. A chat update can request layout
// between any two samples; neither surface should lose the grab point.
void pullChatIntoWindow(QWidget &panel) {
  auto *bar = panel.findChild<QWidget *>("NeverDHarnessTitleBar");
  QVERIFY(bar && !panel.isWindow());
  const auto size = panel.size();
  const int edge = panel.parentWidget()->height() - panel.geometry().bottom();
  const auto grip = bar->rect().center();
  const auto start = bar->mapToGlobal(grip);
  QTest::mousePress(bar, Qt::LeftButton, Qt::NoModifier, grip);
  for (const int dy : {edge / 2, edge - 2, edge, edge + 40}) {
    const auto target = start + QPoint(0, dy);
    QMouseEvent move(QEvent::MouseMove, bar->mapFromGlobal(target), target,
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(bar, &move);
    QCOMPARE(bar->mapToGlobal(grip), target);
    QEvent layout(QEvent::LayoutRequest);
    QCoreApplication::sendEvent(&panel, &layout);
    QCoreApplication::processEvents();
    QCOMPARE(bar->mapToGlobal(grip), target);
    QCOMPARE(panel.size(), size);
  }
  QTest::mouseRelease(bar, Qt::LeftButton, Qt::NoModifier, grip);
  QVERIFY(panel.isWindow());
}

using neverd::harness::test::answer;
using neverd::harness::test::ModelServer;

void prepareWorkbench() {
  static const bool docking = (configureDocking(), true);
  Q_UNUSED(docking);
}

QJsonObject call(const QString &name, const QString &id,
                 const QJsonObject &arguments = {}) {
  return {{"type", "function_call"},
          {"name", name},
          {"call_id", id},
          {"arguments", QString::fromUtf8(QJsonDocument(arguments).toJson(
                            QJsonDocument::Compact))}};
}

QJsonObject outputFor(const QJsonObject &request, const QString &id) {
  for (const auto &value : request.value("input").toArray()) {
    const auto item = value.toObject();
    if (item.value("type") == "function_call_output" &&
        item.value("call_id") == id)
      return QJsonDocument::fromJson(item.value("output").toString().toUtf8())
          .object();
  }
  return {};
}
#endif
} // namespace

class NativeUiTests final : public QObject {
  Q_OBJECT

public:
  static void initMain() { WindowFrame::prepareNativeWindows(); }

private slots:
  void initTestCase() { WindowFrame::frameDialogs(*qApp); }

  void nativeComponentsOwnTheirViewsAndFollowProjectEpoch() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto first = prepareInspector(dir.filePath("one"), "fixture.one");
    const auto second = prepareInspector(dir.filePath("two"), "fixture.two");
    QVERIFY(!first.isEmpty() && !second.isEmpty());

    Session session(QStringLiteral(TEST_WORKER));
    auto &jobs = session.pluginServices().jobs();
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); }, [](const auto &) {});
    window.resize(640, 480);
    window.show();
    QString error;
    QVERIFY2(jobs.install(first, error), qPrintable(error));
    QVERIFY2(jobs.install(second, error), qPrintable(error));
    QVERIFY(!jobs.catalog().snapshot("fixture.one")->Record.Enabled);
    const auto labels = [&] {
      return window.findChildren<QLabel *>("NativeSelectionInspector");
    };
    QVERIFY(labels().isEmpty());
    const auto input = dir.filePath("one.bin");
    const auto next = dir.filePath("two.bin");
    QVERIFY(write(input, QByteArray("fixture")));
    QVERIFY(write(next, QByteArray("fixture")));
    session.open(input);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    session.publishSelection(0x1010, {}, "disassembly");
    neverd::plugin::Diagnostic diagnostic;
    QVERIFY(jobs.catalog().setEnabled("fixture.one", true, diagnostic));
    QVERIFY(jobs.catalog().setEnabled("fixture.two", true, diagnostic));
    QTRY_COMPARE(labels().size(), 2);
    auto *a = labels().front();
    auto *b = labels().back();
    QTRY_VERIFY(!a->geometry().intersects(b->geometry()));
    QVERIFY(window.rect().contains(a->geometry()));
    QVERIFY(window.rect().contains(b->geometry()));
    QCOMPARE(a->text(), QStringLiteral("0x1010"));
    session.publishSelection(0x1020, {}, "disassembly");
    QTRY_COMPARE(a->text(), QStringLiteral("0x1020"));

    QPointer<QLabel> oldA(a), oldB(b);
    session.open(next);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded() && session.filePath() == next,
                             7000);
    session.publishSelection(0x2010, {}, "disassembly");
    QTRY_VERIFY(oldA.isNull() && oldB.isNull());
    QTRY_COMPARE(labels().size(), 2);
    QCOMPARE(labels().front()->text(), QStringLiteral("0x2010"));
    // The host took each view along after what its module kept below the
    // activation's lifetime, which may watch the view until it goes itself.
    QVERIFY(!qApp->property("nativeSelectionViewWentFirst").toBool());
    QVERIFY(jobs.catalog().setEnabled("fixture.one", false, diagnostic));
    QTRY_COMPARE(labels().size(), 1);
    QVERIFY(!qApp->property("nativeSelectionViewWentFirst").toBool());
    QVERIFY(labels().front()->close());
    QTRY_VERIFY(labels().isEmpty());
    QVERIFY(jobs.catalog().component("fixture.two"));
  }

#ifdef TEST_HARNESS_UI
  void bundledHarnessDefaultsOnAndPreservesSavedDisablement() {
    const ScopedTestSettings settingsDirectory("BundledHarness");
    QVERIFY(settingsDirectory.isValid());
    constexpr auto id = "neverd.harness-ui";
    constexpr auto pathKey = "guiPlugins/installed/neverd.harness-ui";
    constexpr auto enabledKey = "guiPlugins/enabled/neverd.harness-ui";
    const auto manifest = QStringLiteral(TEST_HARNESS_UI);
    const auto oldManifest = settingsDirectory.filePath("old/plugin.json");

    const auto check = [&](bool expectedEnabled, bool toggleEnabled) {
      Session session(QStringLiteral(TEST_WORKER));
      auto &services = session.pluginServices();
      QWidget window;
      GuiPluginUiHost host(
          window, session, [&] { return window.rect(); }, [](const auto &) {});
      services.restorePlugins(manifest);
      const auto installations = services.pluginInstallations();
      QCOMPARE(installations.size(), 1);
      const auto &agent = installations.first();
      QCOMPARE(agent.Id, QString::fromLatin1(id));
      QCOMPARE(agent.Path, manifest);
      QVERIFY(agent.Bundled);
      QCOMPARE(agent.Enabled, expectedEnabled);
      QCOMPARE(
          bool(window.findChild<QAbstractButton *>("NeverDHarnessLauncher")),
          expectedEnabled);

      PluginManagerDialog manager(services);
      auto *uninstall =
          manager.findChild<QPushButton *>("pluginManagerUninstall");
      QVERIFY(uninstall && !uninstall->isEnabled());
      services.uninstallPlugin(id);
      QCOMPARE(services.pluginInstallations().size(), 1);
      QString error;
      QVERIFY2(services.installPlugin(manifest, error), qPrintable(error));
      if (toggleEnabled) {
        auto *toggle = manager.findChild<QPushButton *>("pluginManagerToggle");
        QVERIFY(toggle && toggle->isEnabled());
        toggle->click();
        QTRY_COMPARE(
            bool(window.findChild<QAbstractButton *>("NeverDHarnessLauncher")),
            !expectedEnabled);
        QCOMPARE(QSettings().value(enabledKey, true).toBool(),
                 !expectedEnabled);
      }
    };

    check(true, false);
    QVERIFY(!QSettings().contains(pathKey));
    QSettings().setValue("guiPlugins/enabled/neverd.agent-ui", false);
    QSettings().setValue("guiPlugins/neverd.agent-ui/launcherVisible", false);
    check(false, false);
    QVERIFY(!QSettings()
                 .value("guiPlugins/neverd.harness-ui/launcherVisible", true)
                 .toBool());
    QSettings().setValue("guiPlugins/neverd.harness-ui/launcherVisible", true);
    QSettings().setValue(pathKey, oldManifest);
    QSettings().setValue(enabledKey, true);
    check(true, true);
    QCOMPARE(QSettings().value(pathKey).toString(), oldManifest);
    check(false, true);
    check(true, false);
  }

  void agentVisibilityIsExplicitAndRestorable() {
    const ScopedTestSettings settings("HarnessVisibility");
    QVERIFY(settings.isValid());
    constexpr auto id = "neverd.harness-ui";
    constexpr auto hintId = "NeverDHarnessLauncherHint";
    const auto manifest = QStringLiteral(TEST_HARNESS_UI);
    const auto action = [](const QList<QAction *> &actions, const char *name) {
      for (auto *entry : actions)
        if (entry->objectName() == QLatin1String(name))
          return entry;
      return static_cast<QAction *>(nullptr);
    };

    {
      Session session(QStringLiteral(TEST_WORKER));
      QWidget window;
      GuiPluginUiHost host(
          window, session, [&] { return window.rect(); }, [](const auto &) {});
      ActionRegistry registry;
      AnalysisPlugins plugins(session, registry, nullptr, manifest, &host);
      window.resize(1000, 700);
      window.show();
      auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
      auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
      auto *prompt = window.findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
      QVERIFY(ball && panel && prompt);
      QVERIFY(ball->isVisible() && panel->isHidden());
      QVERIFY(!window.findChild<QToolButton *>("NeverDHarnessPin"));

      const auto menuActions = [&]() -> QList<QAction *> {
        for (auto *entry : plugins.menu()->actions())
          if (auto *menu = entry->menu();
              menu && menu->title() == "NeverD Harness")
            return menu->actions();
        return {};
      };
      auto *toggle = action(menuActions(), "NeverDHarnessLauncherVisibility");
      auto *open = action(menuActions(), "NeverDHarnessOpenChat");
      QVERIFY(toggle && toggle->isChecked() && open);
      QCOMPARE(ball->accessibleName(), QStringLiteral("Ask Agent"));
      QVERIFY(ball->toolTip().startsWith(ball->accessibleName()));
      QCOMPARE(toggle->text(), QStringLiteral("Show Ask Agent button"));
      QCOMPARE(open->text(), QStringLiteral("Open NeverD Harness"));
      QCOMPARE(open->shortcut(), QKeySequence(QStringLiteral("Ctrl+Alt+I")));

      // Hovering previews nothing; a click opens the conversation, and it
      // stays open when the pointer and the keyboard go elsewhere.
      QEnterEvent enter(QPointF(10, 10), QPointF(10, 10),
                        ball->mapToGlobal(QPoint(10, 10)));
      QCoreApplication::sendEvent(ball, &enter);
      QTest::qWait(350);
      QVERIFY(panel->isHidden());
      ball->click();
      QVERIFY(panel->isVisible());
      // Without a binary, the composer says to open one where the context
      // chip would be, and Send waits for it.
      auto *chip =
          panel->findChild<QAbstractButton *>("NeverDHarnessIncludeContext");
      auto *noBinary = panel->findChild<QLabel *>("NeverDHarnessNoBinary");
      auto *send = panel->findChild<QPushButton *>("NeverDHarnessSend");
      QVERIFY(chip && noBinary && send);
      QVERIFY(noBinary->isVisible() && !chip->isVisible());
      prompt->setPlainText("A question");
      QVERIFY(!send->isEnabled() && noBinary->isVisible());
      prompt->clear();
      QEvent leave(QEvent::Leave);
      QCoreApplication::sendEvent(panel, &leave);
      QTest::qWait(350);
      QVERIFY(panel->isVisible());
      ball->click();
      QVERIFY(panel->isHidden());
      // The shortcut opens and focuses the conversation, takes the keyboard
      // back to it from elsewhere, and closes it from inside.
      window.setFocusPolicy(Qt::StrongFocus);
      window.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&window));
      open->trigger();
      QVERIFY(panel->isVisible() && ball->isChecked());
      QTRY_COMPARE(QApplication::focusWidget(), prompt);
      window.setFocus();
      QTRY_COMPARE(QApplication::focusWidget(), &window);
      open->trigger();
      QVERIFY(panel->isVisible());
      QTRY_COMPARE(QApplication::focusWidget(), prompt);
      open->trigger();
      QVERIFY(panel->isHidden() && !ball->isChecked());
      QTRY_COMPARE(QApplication::focusWidget(), &window);
      // A click on the button leaves the keyboard in the view, so Escape
      // gives it back there rather than to the button.
      QTest::mouseClick(ball, Qt::LeftButton);
      QVERIFY(panel->isVisible());
      QTRY_COMPARE(QApplication::focusWidget(), prompt);
      QTest::keyClick(prompt, Qt::Key_Escape);
      QVERIFY(panel->isHidden());
      QTRY_COMPARE(QApplication::focusWidget(), &window);

      const QPoint at = ball->rect().center();
      QContextMenuEvent context(QContextMenuEvent::Mouse, at,
                                ball->mapToGlobal(at));
      QCoreApplication::sendEvent(ball, &context);
      auto *contextMenu = ball->findChild<QMenu *>();
      QVERIFY(contextMenu);
      const auto entries = contextMenu->actions();
      QVERIFY(!entries.isEmpty());
      entries.last()->trigger();
      contextMenu->close();
      QVERIFY(ball->isHidden() && panel->isHidden());
      QVERIFY(!toggle->isChecked());
      auto *hint = window.findChild<QMessageBox *>(hintId);
      QVERIFY(hint && hint->text().contains(toggle->text()));
      hint->accept();
      QTRY_VERIFY(!window.findChild<QMessageBox *>(hintId));
      window.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&window));
      // The shortcut still opens the conversation without the button.
      open->trigger();
      QVERIFY(panel->isVisible() && ball->isHidden());
      QTRY_COMPARE(QApplication::focusWidget(), prompt);
      open->trigger();
      QVERIFY(panel->isHidden());
      toggle->trigger();
      QVERIFY(ball->isVisible() && panel->isHidden() && !ball->isChecked());
      toggle->trigger();
      QVERIFY(ball->isHidden());
      QVERIFY(!window.findChild<QMessageBox *>(hintId));

      QString error;
      QPointer<QAction> oldToggle(toggle);
      QVERIFY2(session.pluginServices().setPluginEnabled(id, false, error),
               qPrintable(error));
      QTRY_VERIFY(oldToggle.isNull());
      QVERIFY(menuActions().isEmpty());
    }

    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); }, [](const auto &) {});
    QSettings().setValue("guiPlugins/enabled/neverd.harness-ui", true);
    session.pluginServices().restorePlugins(manifest);
    auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(ball && ball->isHidden() && panel && panel->isHidden());
    const auto actions = host.menuActions(id);
    QCOMPARE(actions.size(), 2);
    action(actions, "NeverDHarnessLauncherVisibility")->trigger();
    QVERIFY(!ball->isHidden() && panel->isHidden());
  }

  void launcherUsesASingleSurface_data() {
    QTest::addColumn<int>("mode");
    QTest::newRow("dark") << int(Theme::Mode::Dark);
    QTest::newRow("light") << int(Theme::Mode::Light);
    QTest::newRow("hc-dark") << int(Theme::Mode::HighContrastDark);
    QTest::newRow("hc-light") << int(Theme::Mode::HighContrastLight);
  }
  void launcherUsesASingleSurface() {
    QFETCH(int, mode);
    const ScopedTestSettings settings("HarnessLauncherAppearance");
    QVERIFY(settings.isValid());
    // Mixed CJK/Latin is the original crowded label.
    QSettings().setValue("ui/language", "zh-CN");
    auto &theme = Theme::instance();
    const auto previous = theme.mode();
    const auto restore = qScopeGuard([&] {
      theme.setMode(previous);
      theme.apply();
    });
    theme.setMode(Theme::Mode(mode));
    theme.apply();
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); }, [](const auto &) {});
    window.resize(800, 560);
    window.show();
    ActionRegistry registry;
    AnalysisPlugins plugins(session, registry, nullptr,
                            QStringLiteral(TEST_HARNESS_UI), &host);
    auto *button = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    QVERIFY(button);
    QTRY_VERIFY(button->isVisible() && button->width() > button->height());
    QVERIFY(button->height() >= 44);
    QCOMPARE(button->focusPolicy(), Qt::TabFocus);
    button->clearFocus();
    button->setAttribute(Qt::WA_UnderMouse, false);
    const auto capture = [&](const char *state) {
      const auto image = button->grab().toImage();
      const auto dir = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
      if (!dir.isEmpty()) {
        const auto file =
            QString("%1-%2.png").arg(QTest::currentDataTag(), state);
        if (!QDir().mkpath(dir) || !image.save(QDir(dir).filePath(file)))
          QTest::qFail("Could not capture launcher", __FILE__, __LINE__);
      }
      return image;
    };
    const auto idle = capture("idle");
    QCOMPARE(button->accessibleName(), QStringLiteral("询问 Agent"));
    QVERIFY(button->toolTip().contains(button->accessibleName()));
    const auto at = [&](int x, int y) {
      return idle.pixelColor(qRound(x * idle.devicePixelRatio()),
                             qRound(y * idle.devicePixelRatio()));
    };
    const int middle = button->height() / 2;
    // The gap around the glyph and the trailing padding share one fill.
    QCOMPARE(at(10, middle), at(button->width() - 10, middle));
    bool glyph = false;
    for (int x = 16; x < 32; ++x)
      for (int y = middle - 8; y < middle + 8; ++y)
        glyph |= at(x, y) != at(10, middle);
    QVERIFY(glyph);
    button->setAttribute(Qt::WA_UnderMouse, true);
    const auto hover = capture("hover");
    QVERIFY(hover != idle);
    button->setDown(true);
    QVERIFY(capture("pressed") != hover);
    button->setDown(false);
    button->setAttribute(Qt::WA_UnderMouse, false);
    button->setChecked(true);
    QVERIFY(capture("open") != idle);
    button->setChecked(false);
    window.activateWindow();
    QTRY_VERIFY(window.isActiveWindow());
    // Automatic focus on startup must not put a ring back around the
    // launcher. The same control reached with Tab needs that ring.
    button->clearFocus();
    button->setFocus(Qt::ActiveWindowFocusReason);
    QTRY_VERIFY(button->hasFocus());
    QCOMPARE(capture("activation"), idle);
    button->clearFocus();
    button->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(button->hasFocus());
    QVERIFY(capture("focus") != idle);
  }

  void launcherDragsWithoutClickingAndKeepsPanelInBounds() {
    const ScopedTestSettings settings("HarnessLauncherDrag");
    QVERIFY(settings.isValid());
    Session session(QStringLiteral(TEST_WORKER));
    auto &jobs = session.pluginServices().jobs();
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); }, [](const auto &) {});
    window.resize(1000, 700);
    window.show();
    QString error;
    QVERIFY2(jobs.install(QStringLiteral(TEST_HARNESS_UI), error),
             qPrintable(error));
    neverd::plugin::Diagnostic diagnostic;
    QVERIFY(jobs.catalog().setEnabled("neverd.harness-ui", true, diagnostic));
    auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(ball && panel);
    QTRY_VERIFY(ball->geometry().right() > 900 && ball->isVisible());
    // The labelled button: wider than tall.
    QVERIFY(ball->width() > ball->height());

    const auto drag = [&](QPoint target) {
      const auto center = ball->rect().center();
      QTest::mousePress(ball, Qt::LeftButton, Qt::NoModifier, center);
      const auto global = window.mapToGlobal(target + center);
      QMouseEvent move(QEvent::MouseMove, ball->mapFromGlobal(global), global,
                       Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
      QCoreApplication::sendEvent(ball, &move);
      QCoreApplication::processEvents();
      QTest::mouseRelease(ball, Qt::LeftButton, Qt::NoModifier, center);
    };
    QSignalSpy clicks(ball, &QAbstractButton::clicked);
    drag({45, 24});
    QTRY_COMPARE(ball->pos(), QPoint(45, 24));
    QCOMPARE(clicks.count(), 0);
    QVERIFY(!panel->isVisible());

    // Wherever the button is, the conversation opens at the golden section
    // of the workbench and stays there while the button moves.
    QTest::mouseClick(ball, Qt::LeftButton);
    QCOMPARE(clicks.count(), 1);
    QTRY_VERIFY(panel->isVisible() && restsIn(window, *panel));

    drag({45, 314});
    QTRY_COMPARE(ball->pos(), QPoint(45, 314));
    QVERIFY(panel->isVisible() && restsIn(window, *panel));
    QCOMPARE(clicks.count(), 1);

    // Let go at the side, the button docks there as its mark alone.
    drag({1400, 1100});
    QTRY_VERIFY(window.rect().contains(ball->geometry()) &&
                ball->geometry().right() > 900);
    QTRY_COMPARE(ball->width(), ball->height());
    // A small workbench keeps both inside; the conversation may then cover
    // the button, and closes by its own button or Escape.
    window.resize(500, 380);
    QTRY_VERIFY(window.rect().contains(ball->geometry()) &&
                window.rect().contains(panel->geometry()) &&
                panel->geometry().center().x() <= window.rect().center().x());
    QTest::mouseClick(ball, Qt::LeftButton);
    QCOMPARE(clicks.count(), 2);
    QVERIFY(!panel->isVisible());
    // Dragged away from the side, it is the labelled button again.
    window.resize(1000, 700);
    drag({300, 300});
    QTRY_VERIFY(ball->width() > ball->height());
  }

  // A tool window must paint its own surface. The title and empty space
  // around the welcome text are not covered by the composer or suggestions.
  static void checkChatSurface(QWidget *panel) {
    const auto image = panel->grab().toImage();
    const auto &theme = Theme::instance();
    const auto surface =
        theme.chrome(theme.mode() == Theme::Mode::Dark ? "Window" : "Base")
            .rgba();
    for (const auto &point :
         {QPoint(panel->width() / 2, 4), QPoint(5, panel->height() / 2),
          QPoint(panel->width() - 6, panel->height() / 3),
          QPoint(panel->width() / 2, panel->height() - 4)}) {
      const auto pixel = image.pixelColor(point * image.devicePixelRatio());
      QCOMPARE(pixel.alpha(), 255);
      QCOMPARE(pixel.rgba(), surface);
    }
  }

  void chatDecisionsFollowTheFloatingWindow_data() {
    harnessComposerFitsTheWorkbench_data();
  }

  void chatDecisionsFollowTheFloatingWindow() {
    QFETCH(int, theme);
    QFETCH(QString, language);
    ScopedTestSettings settings("HarnessWindow");
    QVERIFY(settings.isValid());
    // The plugin translates its own captions. The host supplies the file
    // chooser's standard controls when recording a localized preview.
    QTranslator workbench;
    const auto translation = qEnvironmentVariable("NEVERD_REVIEW_TRANSLATION");
    if (!translation.isEmpty()) {
      QVERIFY(workbench.load(translation));
      QVERIFY(qApp->installTranslator(&workbench));
    }
    const auto home = useHarnessHome(settings.filePath("."));
    auto &palette = Theme::instance();
    const auto prior = palette.choice();
    const auto direction = qApp->layoutDirection();
    const auto restore = qScopeGuard([&] {
      qApp->setLayoutDirection(direction);
      palette.setChoice(prior);
      palette.apply();
    });
    QSettings().setValue("ui/language", language);
    qApp->setLayoutDirection(language == "ar" ? Qt::RightToLeft
                                              : Qt::LeftToRight);
    palette.setChoice(Theme::Choice(theme));
    palette.apply();
    const auto binary = settings.filePath("preview.bin");
    QVERIFY(write(binary, QByteArray("fixture")));
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); }, [](const auto &) {});
    window.setGeometry(40, 70, 690, 660);
    WindowFrame::attach(window);
    window.show();
    session.open(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    ActionRegistry registry;
    AnalysisPlugins plugins(session, registry, nullptr,
                            QStringLiteral(TEST_HARNESS_UI), &host);
    auto *launcher =
        window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(launcher && panel);
    launcher->click();
    auto *prompt = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    auto *chats = panel->findChild<QToolButton *>("NeverDHarnessChats");
    auto *history = panel->findChild<QMenu *>("NeverDHarnessChatMenu");
    auto *fresh = panel->findChild<QToolButton *>("NeverDHarnessNewChat");
    QVERIFY(prompt && chats && history && fresh);
    QTRY_VERIFY(fresh->isVisible() && fresh->isEnabled());
    auto *dismiss = panel->findChild<QToolButton *>("NeverDHarnessClose");
    QVERIFY(dismiss);
    const auto checkReopen = [&] {
      // A close click can hide the window before Qt delivers Leave. The
      // next click belongs to the launcher, not the old caption.
      QTest::mouseMove(dismiss, dismiss->rect().center());
      dismiss->setAttribute(Qt::WA_UnderMouse);
      QTest::mouseClick(dismiss, Qt::LeftButton);
      QTRY_VERIFY(!panel->isVisible());
      QTest::mouseMove(launcher, launcher->rect().center());
      QTest::mouseClick(launcher, Qt::LeftButton);
      QTRY_VERIFY(panel->isVisible() && dismiss->isVisible());
      QVERIFY(!dismiss->rect().contains(dismiss->mapFromGlobal(
          launcher->mapToGlobal(launcher->rect().center()))));
      captureChat(dismiss->parentWidget(),
                  QString::fromLatin1(QTest::currentDataTag()) +
                      (panel->isWindow() ? "-reopen-floating" : "-reopen"));
      QVERIFY(!dismiss->isDown());
      QVERIFY(!dismiss->underMouse());
      QTRY_VERIFY(chats->isEnabled());
    };
    checkReopen();
    QVERIFY(!QTest::currentTestFailed());
    fresh->click();
    QTRY_VERIFY(chats->isEnabled());
    // Searching chats and switching in either direction used to present
    // three identical bubbles. They must differ even without any color.
    auto *rows = panel->findChild<QListWidget *>("NeverDHarnessChoices");
    QVERIFY(rows);
    prompt->setPlainText("/");
    QTRY_VERIFY(rows->isVisible());
    QList<QImage> chatMarks;
    for (int i = 0; i < rows->count(); ++i) {
      const auto *item = rows->item(i);
      const auto description =
          item->data(Qt::AccessibleDescriptionRole).toString();
      if (!description.contains("/resume") && !description.contains("/next") &&
          !description.contains("/previous"))
        continue;
      const auto mark = item->icon().pixmap(16, 16).toImage().convertToFormat(
          QImage::Format_Alpha8);
      QVERIFY(!mark.isNull() && !chatMarks.contains(mark));
      chatMarks.append(mark);
      if (description.contains("/next"))
        rows->scrollToItem(item, QAbstractItemView::PositionAtCenter);
    }
    QCOMPARE(chatMarks.size(), 3);
    captureChat(panel, QString::fromLatin1(QTest::currentDataTag()) +
                           "-session-commands");
    QTest::keyClick(prompt, Qt::Key_Escape);
    prompt->setPlainText("Keep this draft");
    // Open the same menu in all three places. It already has a native
    // handle when its owner changes. A widget parent alone does not prove
    // that the window manager presents the question on the right window.
    enum class Step {
      Embedded,
      Detached,
      CloseWithQuestion,
      Reopened,
      Redocked
    };
    for (const auto step :
         {Step::Embedded, Step::Detached, Step::CloseWithQuestion,
          Step::Reopened, Step::Redocked}) {
      const bool detached = step != Step::Embedded && step != Step::Redocked;
      if (panel->isWindow() != detached) {
        clickChatAction(panel, "NeverDHarnessFloat");
        QTRY_VERIFY(panel->isWindow() == detached && panel->isVisible());
        if (detached)
          panel->move(window.pos() + QPoint(210, 30));
      }
      if (step == Step::Detached) {
        checkReopen();
        QVERIFY(!QTest::currentTestFailed());
      }
      if (step == Step::Embedded || step == Step::Detached ||
          step == Step::Redocked)
        checkChatClose(dismiss,
                       QString::fromLatin1(QTest::currentDataTag()) +
                           (detached ? "-floating-close" : "-embedded-close"));
      QVERIFY(!QTest::currentTestFailed());
      auto *owner = panel->window()->windowHandle();
      QVERIFY(owner);
      if (step == Step::Embedded || step == Step::Detached) {
        auto *images =
            panel->findChild<QToolButton *>("NeverDHarnessAddImages");
        QVERIFY(images && images->isVisible() && images->isEnabled());
        images->click();
        QPointer<QFileDialog> picker = panel->findChild<QFileDialog *>();
        QVERIFY(picker && picker->isVisible());
        QCOMPARE(picker->fileMode(), QFileDialog::ExistingFiles);
        checkChatWindow(picker, panel);
        picker->setDirectory(settings.filePath("."));
        captureChat(picker, QString::fromLatin1(QTest::currentDataTag()) +
                                (detached ? "-images-floating" : "-images"));
        QTest::keyClick(picker, Qt::Key_Escape);
        QTRY_VERIFY(!picker && !QApplication::activeModalWidget());
        QCOMPARE(prompt->toPlainText(), "Keep this draft");
      }
      chats->click();
      QTRY_VERIFY(history->isVisible());
      QCOMPARE(history->windowHandle()->transientParent(), owner);
      if (step == Step::Embedded || step == Step::Detached) {
        auto *other = history->findChild<QAction *>("NeverDHarnessSession:");
        QVERIFY(other && !other->isChecked());
        const auto pos = history->actionGeometry(other).center();
        QTest::mouseMove(history, pos);
        QTest::mousePress(history, Qt::RightButton, {}, pos);
        // Cocoa can generate ContextMenu on press; Windows on release.
        QContextMenuEvent context(QContextMenuEvent::Mouse, pos,
                                  history->mapToGlobal(pos));
        if (detached)
          QApplication::sendEvent(history, &context);
        QTest::mouseRelease(history, Qt::RightButton, {}, pos);
        if (!detached)
          QApplication::sendEvent(history, &context);
        QTRY_VERIFY(panel->findChild<QMenu *>("NeverDHarnessChatActions"));
        auto *actions = panel->findChild<QMenu *>("NeverDHarnessChatActions");
        QTRY_VERIFY(actions->isVisible());
        QVERIFY(history->isVisible());
        QCOMPARE(history->activeAction(), other);
        QVERIFY(!other->isChecked());
        QCOMPARE(
            panel->findChildren<QMenu *>("NeverDHarnessChatActions").size(), 1);
        QVERIFY(!actions->geometry().contains(history->mapToGlobal(pos)));
        auto *remove = actions->findChild<QAction *>("NeverDHarnessDeleteChat");
        QVERIFY(remove && remove->isEnabled());
        checkChatIcon(remove->icon(), "IconError");
        for (auto [name, role] :
             {std::pair{"NeverDHarnessRenameChat", "RowIconEdit"},
              std::pair{"NeverDHarnessPinChat", "RowIconNavigation"}}) {
          const auto *entry =
              actions->findChild<QAction *>(QLatin1String(name));
          const auto *main = history->findChild<QAction *>(
              QLatin1String(name), Qt::FindDirectChildrenOnly);
          QVERIFY(entry && main);
          checkChatIcon(entry->icon(), role);
          QCOMPARE(main->icon().pixmap(16, 16).toImage(),
                   entry->icon().pixmap(16, 16).toImage());
        }
        const auto *archive =
            actions->findChild<QAction *>("NeverDHarnessArchiveChat");
        QVERIFY(archive);
        checkChatIcon(archive->icon(), "RowIconTransform");
        actions->setActiveAction(remove);
        const auto prefix = QString::fromLatin1(QTest::currentDataTag()) +
                            (detached ? "-floating" : "-embedded");
        captureChat(history, prefix + "-history");
        captureChat(actions, prefix + "-chat-actions");
        QTest::keyClick(actions, Qt::Key_Escape);
        QTRY_COMPARE(QApplication::activePopupWidget(), history);
        QVERIFY(history->isVisible() && !other->menu() && !other->isChecked());
        QCOMPARE(prompt->toPlainText(), "Keep this draft");
      }
      auto *clear = history->findChild<QAction *>("NeverDHarnessClearChats");
      QVERIFY(clear && clear->isEnabled());
      QTest::mouseClick(history, Qt::LeftButton, Qt::NoModifier,
                        history->actionGeometry(clear).center());
      QTRY_VERIFY(!history->isVisible());
      QPointer<QDialog> question =
          panel->findChild<QDialog *>("NeverDHarnessConfirmRemoval");
      QVERIFY(question && question->isVisible());
      QCOMPARE(QApplication::activeModalWidget(), question.data());
      QCOMPARE(question->windowHandle()->transientParent(), owner);
      auto *cancel = question->findChild<QPushButton *>("NeverDHarnessDismiss");
      QVERIFY(cancel && cancel->isVisible() && cancel->isEnabled());
      if (step == Step::Detached) {
        if (QGuiApplication::platformName() == "cocoa")
          QTRY_COMPARE(QApplication::widgetAt(
                           cancel->mapToGlobal(cancel->rect().center())),
                       cancel);
        captureChat(question, QString::fromLatin1(QTest::currentDataTag()) +
                                  "-detached-clear");
        checkDecisionFrame(question);
        auto *clearButton =
            question->findChild<QPushButton *>("NeverDHarnessConfirmDelete");
        QVERIFY(clearButton && !clearButton->isDefault());
        QTRY_COMPARE(question->focusWidget(), cancel);
        QTest::keyClick(cancel, Qt::Key_Tab);
        QTRY_COMPARE(question->focusWidget(), clearButton);
        checkDecisionFrame(question);
        QTest::keyClick(clearButton, Qt::Key_Return);
        QVERIFY(question && question->isVisible());
      }
      if (step == Step::CloseWithQuestion) {
        // Closing the owner is never consent, and must not strand a
        // modal window on the workbench.
        panel->close();
        QVERIFY(panel->isHidden());
        QVERIFY(!QApplication::activeModalWidget());
        QTRY_VERIFY(!question);
        launcher->click();
        QTRY_VERIFY(panel->isWindow() && panel->isVisible());
      } else {
        if (step == Step::Reopened)
          QTest::keyClick(cancel, Qt::Key_Escape);
        else if (step == Step::Redocked) {
          auto *close =
              question->findChild<QToolButton *>("NeverDHarnessDecisionClose");
          checkChatClose(close, QString::fromLatin1(QTest::currentDataTag()) +
                                    "-dialog-close");
          QVERIFY(!QTest::currentTestFailed());
          QTest::mouseClick(close, Qt::LeftButton);
        } else
          QTest::mouseClick(cancel, Qt::LeftButton);
        QTRY_VERIFY(!question && !QApplication::activeModalWidget());
        QVERIFY(panel->isVisible() && panel->isEnabled());
      }
      QCOMPARE(prompt->toPlainText(), "Keep this draft");
    }
  }

  void conversationMovesResizesAndRemembersItsPlace() {
    const ScopedTestSettings settings("HarnessChatPlace");
    QVERIFY(settings.isValid());
    QSettings().setValue("ui/language", "zh-CN");
    // Standalone runs also need the workbench's menu icon policy on macOS.
    Theme::instance().apply();
    const auto open = [&](Session &session, QWidget &window,
                          GuiPluginUiHost &) -> QWidget * {
      auto &jobs = session.pluginServices().jobs();
      window.resize(1080, 780);
      window.show();
      QString error;
      jobs.install(QStringLiteral(TEST_HARNESS_UI), error);
      neverd::plugin::Diagnostic diagnostic;
      jobs.catalog().setEnabled("neverd.harness-ui", true, diagnostic);
      auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
      if (!ball)
        return nullptr;
      ball->click();
      return window.findChild<QWidget *>("NeverDHarnessChat");
    };
    // Press on the title, move once by delta and let go.
    const auto dragTitle = [](QWidget &title, QPoint delta) {
      const QPoint grip(title.width() / 2, title.height() / 2);
      QTest::mousePress(&title, Qt::LeftButton, Qt::NoModifier, grip);
      const QPoint target = title.mapToGlobal(grip) + delta;
      QMouseEvent move(QEvent::MouseMove, title.mapFromGlobal(target), target,
                       Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
      QCoreApplication::sendEvent(&title, &move);
      QCoreApplication::processEvents();
      QTest::mouseRelease(&title, Qt::LeftButton, Qt::NoModifier,
                          title.mapFromGlobal(target));
    };
    QRect moved;
    {
      Session session(QStringLiteral(TEST_WORKER));
      QWidget window;
      GuiPluginUiHost host(
          window, session, [&] { return window.rect(); }, [](const auto &) {});
      auto *panel = open(session, window, host);
      QVERIFY(panel);
      // First at the golden section across the workbench, left of its
      // middle: 199 of the 520 free pixels before it, and the middle down.
      QTRY_VERIFY(panel->isVisible() && restsIn(window, *panel));
      QCOMPARE(panel->pos(), QPoint(199, 70));
      auto *title = panel->findChild<QWidget *>("NeverDHarnessTitleBar");
      QVERIFY(title);
      const QRect before = panel->geometry();
      // The title moves the window.
      dragTitle(*title, QPoint(220, -40));
      QTRY_COMPARE(panel->geometry().topLeft(),
                   before.topLeft() + QPoint(220, -40));
      QCOMPARE(panel->size(), before.size());
      // Its left edge resizes it.
      const QPoint edge(2, panel->height() / 2);
      QTest::mousePress(panel, Qt::LeftButton, Qt::NoModifier, edge);
      const QPoint wider = panel->mapToGlobal(edge) + QPoint(-80, 0);
      QMouseEvent stretch(QEvent::MouseMove, panel->mapFromGlobal(wider), wider,
                          Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
      QCoreApplication::sendEvent(panel, &stretch);
      QCoreApplication::processEvents();
      QTest::mouseRelease(panel, Qt::LeftButton, Qt::NoModifier,
                          panel->mapFromGlobal(wider));
      QTRY_COMPARE(panel->width(), before.width() + 80);
      QCOMPARE(panel->geometry().right(), before.right() + 220);
      moved = panel->geometry();
      // It stays inside the workbench when the workbench shrinks, and keeps
      // its share of the room when it grows again.
      window.resize(700, 500);
      QTRY_VERIFY(window.rect().contains(panel->geometry()));
      window.resize(1080, 780);
      QTRY_COMPARE(panel->geometry(), moved);
    }
    {
      // The next workbench opens it where it was left.
      Session session(QStringLiteral(TEST_WORKER));
      QWidget window;
      GuiPluginUiHost host(
          window, session, [&] { return window.rect(); }, [](const auto &) {});
      auto *panel = open(session, window, host);
      QVERIFY(panel);
      QTRY_COMPARE(panel->geometry(), moved);
      // A double click on its title puts it back where it opens at its
      // first size and forgets the place.
      auto *title = panel->findChild<QWidget *>("NeverDHarnessTitleBar");
      QTest::mouseDClick(title, Qt::LeftButton, Qt::NoModifier,
                         QPoint(title->width() / 2, title->height() / 2));
      QTRY_VERIFY(panel->size() == QSize(560, 640) && restsIn(window, *panel));
      QVERIFY(!QSettings().contains("guiPlugins/neverd.harness-ui/chatPlace"));
      QVERIFY(!QSettings().contains("guiPlugins/neverd.harness-ui/chatSize"));
      // Away from there it stands where it is let go; near it, it snaps
      // back and keeps that place while the workbench resizes.
      const QPoint rest = panel->pos();
      dragTitle(*title, QPoint(150, 40));
      QTRY_COMPARE(panel->pos(), rest + QPoint(150, 40));
      dragTitle(*title, QPoint(-140, -35));
      QTRY_COMPARE(panel->pos(), rest);
      window.resize(900, 740);
      QTRY_VERIFY(panel->pos() != rest && restsIn(window, *panel));
      // Little room to move as a child. Pulling the title past the edge
      // frees the same conversation, including its unsubmitted draft.
      window.resize(540, 620);
      QTRY_VERIFY(window.rect().contains(panel->geometry()) &&
                  panel->width() < 540 && panel->height() < 620);
      QCOMPARE(panel->geometry().center(), window.rect().center());
      auto *draft = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
      QVERIFY(draft);
      // With nothing to inspect, leave the whole row to the hint. A
      // dangling transfer arrow and three unavailable starters waste room.
      auto *empty = panel->findChild<QLabel *>("NeverDHarnessNoBinary");
      auto *transfer = panel->findChild<QToolButton *>("NeverDHarnessTransfer");
      QVERIFY(empty && empty->isVisible() && transfer && transfer->isHidden());
      QTRY_VERIFY(empty->width() >=
                  empty->fontMetrics().horizontalAdvance(empty->text()));
      for (auto *item :
           panel->findChildren<QAbstractButton *>("NeverDHarnessSuggestion"))
        QVERIFY(item->isHidden());
      draft->setPlainText("Unsent question");
      const auto start = panel->mapToGlobal(QPoint{});
      dragTitle(*title, {140, 90});
      QTRY_VERIFY(panel->isWindow());
      QCOMPARE(panel->parentWidget(), &window);
      QCOMPARE(panel->pos(), start + QPoint(140, 90));
      checkChatSurface(panel);
      auto *toggle = panel->findChild<QToolButton *>("NeverDHarnessMore");
      QVERIFY(toggle && toggle->isVisible());
      const auto toggleWindow = [&] {
        // This path works without an active keyboard focus. The composer
        // test also exercises the same menu with Return.
        QTest::mouseClick(toggle, Qt::LeftButton);
        auto *menu = toggle->findChild<QMenu *>("NeverDHarnessMoreMenu");
        QTRY_VERIFY(menu && menu->isVisible());
        auto *windowAction = menu->findChild<QAction *>("NeverDHarnessFloat");
        QVERIFY(windowAction && windowAction->isEnabled());
        QVERIFY(windowAction->isIconVisibleInMenu() &&
                !windowAction->icon().isNull());
        const auto icon = windowAction->icon();
        QCOMPARE(icon.pixmap(16, 16, QIcon::Active).toImage(),
                 icon.pixmap(16, 16, QIcon::Normal).toImage());
        captureChat(panel, panel->isWindow() ? "free-panel" : "docked-panel");
        captureChat(menu, panel->isWindow() ? "free-menu" : "docked-menu");
        const auto area = menu->actionGeometry(windowAction);
        QVERIFY(!area.isEmpty() && menu->rect().contains(area.center()));
        QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, area.center());
        QTRY_VERIFY(!menu->isVisible());
      };
      dragTitle(*title, {80, 50});
      QCOMPARE(panel->pos(), start + QPoint(220, 140));
      // A system drag can end without delivering a release to the title.
      panel->move(panel->pos() + QPoint(15, 5));
      QTRY_COMPARE(QSettings()
                       .value("guiPlugins/neverd.harness-ui/chatWindow")
                       .toByteArray(),
                   panel->saveGeometry());
      const QRect free = panel->geometry();
      window.resize(800, 780);
      QWidget focus;
      focus.resize(700, 500);
      focus.show();
      host.lendViews(focus, [&] { return focus.rect(); });
      QTRY_VERIFY(panel->parentWidget() == &focus && panel->isWindow() &&
                  panel->isVisible());
      QTRY_COMPARE(panel->geometry(), free);
      checkChatSurface(panel);
      host.returnViews();
      QTRY_VERIFY(panel->parentWidget() == &window && panel->isWindow() &&
                  panel->isVisible());
      QCOMPARE(panel->geometry(), free);
      QPointer<QWidget> alive(panel);
      panel->close();
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
      QVERIFY(alive && panel->isHidden());
      auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
      QVERIFY(ball);
      ball->click();
      QTRY_VERIFY(panel->isWindow() && panel->isVisible());
      QCOMPARE(panel->geometry(), free);
      QCOMPARE(draft->toPlainText(), "Unsent question");
      checkChatSurface(panel);
      toggleWindow();
      QTRY_VERIFY(!panel->isWindow() && restsIn(window, *panel));
      checkChatSurface(panel);
      QCOMPARE(draft->toPlainText(), "Unsent question");
      dragTitle(*title, {60, 40});
      QVERIFY(!restsIn(window, *panel));
      QTest::mouseClick(toggle, Qt::LeftButton);
      auto *menu = toggle->findChild<QMenu *>("NeverDHarnessMoreMenu");
      QTRY_VERIFY(menu && menu->isVisible());
      auto *reset = menu->findChild<QAction *>("NeverDHarnessResetPosition");
      QVERIFY(reset && menu->actions().last() == reset);
      QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier,
                        menu->actionGeometry(reset).center());
      QTRY_VERIFY(!menu->isVisible() && restsIn(window, *panel));
      QCOMPARE(draft->toPlainText(), "Unsent question");
      toggleWindow();
      QTRY_VERIFY(panel->isWindow() && panel->isVisible());
    }
    {
      Session session(QStringLiteral(TEST_WORKER));
      QWidget window;
      GuiPluginUiHost host(
          window, session, [&] { return window.rect(); }, [](const auto &) {});
      auto *panel = open(session, window, host);
      QVERIFY(panel);
      QTRY_VERIFY(panel->isWindow() && panel->isVisible());
      checkChatSurface(panel);
      auto *title = panel->findChild<QWidget *>("NeverDHarnessTitleBar");
      QVERIFY(title);
      QTest::mouseDClick(title, Qt::LeftButton, Qt::NoModifier,
                         QPoint(title->width() / 2, title->height() / 2));
      QTRY_VERIFY(!panel->isWindow() && restsIn(window, *panel));
    }
  }

  void conversationOpensAtTheGoldenSection_data() {
    QTest::addColumn<bool>("mirrored");
    QTest::newRow("left-to-right") << false;
    QTest::newRow("right-to-left") << true;
  }

  // The conversation opens left of the workbench's middle, or right of it
  // where lines start at the right.
  void conversationOpensAtTheGoldenSection() {
    QFETCH(bool, mirrored);
    const ScopedTestSettings settings("HarnessChatRest");
    QVERIFY(settings.isValid());
    const auto direction = QGuiApplication::layoutDirection();
    const auto restore = qScopeGuard(
        [direction] { QGuiApplication::setLayoutDirection(direction); });
    QGuiApplication::setLayoutDirection(mirrored ? Qt::RightToLeft
                                                 : Qt::LeftToRight);
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); }, [](const auto &) {});
    window.resize(1000, 700);
    window.show();
    QString error;
    QVERIFY2(session.pluginServices().jobs().install(
                 QStringLiteral(TEST_HARNESS_UI), error),
             qPrintable(error));
    neverd::plugin::Diagnostic diagnostic;
    QVERIFY(session.pluginServices().jobs().catalog().setEnabled(
        "neverd.harness-ui", true, diagnostic));
    auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(ball && panel);
    QTRY_VERIFY(ball->isVisible());
    ball->click();
    // 440 pixels of room across: the smaller golden part before the
    // conversation, on the side its lines start from.
    QTRY_VERIFY(panel->isVisible());
    QTRY_COMPARE(panel->size(), QSize(560, 640));
    QTRY_COMPARE(panel->pos(), QPoint(mirrored ? 272 : 168, 30));
  }

  // Focus mode lends a window of its own to the views; they go there where
  // they were, shown or hidden, its window takes the plugins' shortcuts, and
  // they come back when it is returned or destroyed.
  void viewsGoWhereTheHostLendsThem() {
    const ScopedTestSettings settings("HarnessLentViews");
    QVERIFY(settings.isValid());
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); }, [](const auto &) {});
    ActionRegistry registry;
    AnalysisPlugins plugins(session, registry, nullptr,
                            QStringLiteral(TEST_HARNESS_UI), &host);
    window.resize(1000, 700);
    window.show();
    auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    auto *prompt = window.findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    QVERIFY(ball && panel && prompt);
    QTRY_VERIFY(ball->isVisible() && panel->isHidden());

    auto workspace = std::make_unique<QWidget>();
    workspace->setFocusPolicy(Qt::StrongFocus);
    workspace->resize(1200, 800);
    workspace->show();
    // Below a caption 40 pixels high, as a floating window's.
    const QRect area(0, 40, 1200, 760);
    host.lendViews(*workspace, [&] { return area; });
    QCOMPARE(ball->window(), workspace.get());
    QCOMPARE(panel->window(), workspace.get());
    QTRY_VERIFY(ball->isVisible() && panel->isHidden());
    QTRY_VERIFY(area.contains(ball->geometry()) &&
                ball->geometry().right() > 1100 &&
                ball->geometry().bottom() > 700);
    // The shortcut opens the conversation in the workspace, at its golden
    // section even in the larger host, and closes it again.
    workspace->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(workspace.get()));
    workspace->setFocus();
    QTest::keyClick(workspace.get(), Qt::Key_I,
                    Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(panel->isVisible() && ball->isChecked());
    QTRY_VERIFY(restsIn(*workspace, *panel));
    QVERIFY(area.contains(panel->geometry()));
    QTRY_COMPARE(QApplication::focusWidget(), prompt);
    QTest::keyClick(prompt, Qt::Key_I, Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(panel->isHidden() && !ball->isChecked());

    ball->click();
    QVERIFY(panel->isVisible());
    host.returnViews();
    QCOMPARE(ball->window(), &window);
    QCOMPARE(panel->window(), &window);
    QTRY_VERIFY(ball->isVisible() && panel->isVisible() &&
                restsIn(window, *panel));
    QVERIFY(window.rect().contains(ball->geometry()));

    // A workspace destroyed while it holds the views gives them back first.
    host.lendViews(*workspace, [&] { return area; });
    QCOMPARE(panel->window(), workspace.get());
    const QPointer<QWidget> keptBall(ball), keptPanel(panel);
    workspace.reset();
    QVERIFY(keptBall && keptPanel);
    QCOMPARE(ball->window(), &window);
    QCOMPARE(panel->window(), &window);
    QTRY_VERIFY(ball->isVisible() && panel->isVisible());
    ball->click();
    QVERIFY(panel->isHidden());
  }

  void agentLauncherClearsReviewActions() {
    const ScopedTestSettings settings("HarnessReviewFooter");
    QVERIFY(settings.isValid());
    const auto home = useHarnessHome(settings.filePath("."));
    Theme::instance().apply();
    prepareWorkbench();
    Session session(QStringLiteral(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker, QStringLiteral(TEST_HARNESS_UI));
    window.setLayoutPath(settings.filePath("layout.json"));
    window.resize(1200, 760);
    window.showWorkbench();
    auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    QVERIFY(ball);
    QTRY_VERIFY(ball->isVisible());
    auto *review = window.actions().action(ActionId::FilePackageReview);
    review->trigger();
    auto *stop = window.findChild<QPushButton *>("packageStop");
    QVERIFY(stop);
    const auto clear = [&] {
      return ball->isVisible() && stop->isVisible() &&
             ball->geometry().bottom() < stop->mapTo(&window, QPoint()).y();
    };
    QTRY_VERIFY(clear());
    window.resize(860, 600);
    QCoreApplication::processEvents();
    QTRY_VERIFY(clear());
    const int above = ball->y();
    window.actions().action(ActionId::FileCompare)->trigger();
    QTRY_VERIFY(!stop->isVisible() && ball->y() > above);
    review->trigger();
    QTRY_VERIFY(clear());
  }

  // In focus mode, F pressed three times, the Ask Agent button and the
  // conversation are in the workspace that covers the workbench, clear of
  // its command line, and they come back with the workbench.
  void askHarnessFollowsFocusMode() {
    const ScopedTestSettings settings("HarnessFocusMode");
    QVERIFY(settings.isValid());
    const auto home = useHarnessHome(settings.filePath("."));
    Theme::instance().apply();
    QSettings().setValue(settings::OpenInNewInstance, false);
    prepareWorkbench();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto binary = directory.filePath("focus.bin");
    QVERIFY(write(binary, QByteArray("fixture")));
    Session session(QStringLiteral(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker, QStringLiteral(TEST_HARNESS_UI));
    window.setLayoutPath(directory.filePath("layout.json"));
    window.resize(1400, 900);
    window.initializeLayout();
    window.show();
    QTimer loads;
    QObject::connect(&loads, &QTimer::timeout, [] {
      if (auto *dialog =
              qobject_cast<LoadFileDialog *>(QApplication::activeModalWidget()))
        dialog->accept();
    });
    loads.start(10);
    window.openFile(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    auto *prompt = window.findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    QVERIFY(ball && panel && prompt);
    QTRY_VERIFY(ball->isVisible() && panel->isHidden());

    auto *mode = window.actions().action(ActionId::ViewFocusMode);
    QTRY_VERIFY(mode->isEnabled());
    // Enter while a jump is in flight, then open chat before the automatic
    // pseudocode preview arrives. Only an explicit command may take focus.
    auto *listing = window.disassembly()->listing();
    QTRY_VERIFY(!listing->jumpPending() && listing->currentFunction());
    QSignalSpy documents(&window, &MainWindow::codeDocumentOpened);
    listing->jumpTo(*listing->currentFunction() + 0x140);
    QVERIFY(listing->jumpPending());
    mode->trigger();
    QVERIFY(mode->isChecked());
    auto *workspace = window.disassembly()->window();
    QVERIFY(workspace != &window);
    QCOMPARE(ball->window(), workspace);
    QCOMPARE(panel->window(), workspace);
    ball->click();
    QTRY_COMPARE(documents.size(), 1);
    QCOMPARE(workspace->focusWidget(), prompt);
    QTRY_COMPARE(QApplication::focusWidget(), prompt);
    ball->click();
    QTRY_VERIFY(workspace->isMaximized() && ball->isVisible());
    auto *output = workspace->findChild<OutputWindow *>();
    QVERIFY(output && output->commandLine());
    const auto *line = output->commandLine();
    QTRY_VERIFY(line->isVisible());
    // A maximized state can precede its resize. Compare both widgets in
    // the same layout pass instead of remembering the old Y coordinate.
    const auto commandTop = [&] {
      return line->mapTo(workspace, QPoint()).y();
    };
    QTRY_VERIFY(workspace->rect().contains(ball->geometry()) &&
                ball->geometry().center().x() > workspace->width() / 2 &&
                ball->geometry().bottom() < commandTop() &&
                ball->geometry().bottom() > commandTop() - 3 * ball->height());
    // The plugins' shortcut works in the workspace's window.
    workspace->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(workspace));
    QTest::keyClick(window.disassembly(), Qt::Key_I,
                    Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(panel->isVisible() && ball->isChecked());
    QTRY_COMPARE(QApplication::focusWidget(), prompt);
    QTRY_VERIFY(workspace->rect().contains(panel->geometry()) &&
                panel->geometry().bottom() < commandTop());

    clickChatAction(panel, "NeverDHarnessFloat");
    QTRY_VERIFY(panel->isWindow() && panel->isVisible());
    QVERIFY(QTest::qWaitForWindowActive(panel));
    QTRY_COMPARE(QApplication::focusWidget(), prompt);
    QTest::keyClick(prompt, Qt::Key_I, Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY_WITH_TIMEOUT(panel->isHidden() && !ball->isChecked(), 1500);
    ball->click();
    QTRY_VERIFY(panel->isWindow() && panel->isVisible());
    clickChatAction(panel, "NeverDHarnessFloat");
    QTRY_COMPARE(panel->window(), workspace);

    // Leaving focus mode brings both back, the conversation still open.
    mode->trigger();
    QVERIFY(!mode->isChecked());
    QCOMPARE(ball->window(), &window);
    QCOMPARE(panel->window(), &window);
    QTRY_VERIFY(ball->isVisible() && panel->isVisible());
    QTRY_VERIFY(window.rect().contains(panel->geometry()));
    QTRY_COMPARE(panel->size(), QSize(560, 640));
    auto *fresh = panel->findChild<QToolButton *>("NeverDHarnessNewChat");
    QTRY_VERIFY(fresh && fresh->isEnabled());
    captureChat(&window, "in-workbench");
  }

  void harnessComposerFitsTheWorkbench_data() {
    QTest::addColumn<int>("theme");
    QTest::addColumn<QString>("language");
    using Choice = Theme::Choice;
    QTest::newRow("dark") << int(Choice::Dark) << QString("zh-CN");
    QTest::newRow("light") << int(Choice::Light) << QString("zh-CN");
    QTest::newRow("hc-dark") << int(Choice::HighContrastDark) << QString("ar");
    QTest::newRow("hc-light")
        << int(Choice::HighContrastLight) << QString("de");
    QTest::newRow("system") << int(Choice::System) << QString("en");
  }

  void harnessComposerFitsTheWorkbench() {
    QFETCH(int, theme);
    QFETCH(QString, language);
    ScopedTestSettings settings("HarnessComposer");
    QVERIFY(settings.isValid());
    auto &palette = Theme::instance();
    const auto prior = palette.choice();
    const auto direction = qApp->layoutDirection();
    const auto home = useHarnessHome(settings.filePath("."));
    const auto restore = qScopeGuard([&] {
      qApp->setLayoutDirection(direction);
      palette.setChoice(prior);
      palette.apply();
    });
    QSettings().setValue("ui/language", language);
    qApp->setLayoutDirection(language == "ar" ? Qt::RightToLeft
                                              : Qt::LeftToRight);
    palette.setChoice(Theme::Choice(theme));
    palette.apply();
    // A deliberately long model name, with a restricted list of levels.
    const QString modelName = "local/desktop-preview-2026-12-instruct";
    const QJsonObject effort{{"supported_levels", QJsonArray{"low", "high"}}};
    const QJsonObject model{{"protocol", "responses"},
                            {"model", modelName},
                            {"url", "http://127.0.0.1:1/responses"},
                            {"capabilities", QJsonObject{{"effort", effort}}}};
    QVERIFY(write(settings.filePath("config.json"),
                  QJsonObject{{"version", 1},
                              {"projects", QJsonArray{}},
                              {"model", model}}));
    const auto binary = settings.filePath("preview.bin");
    QVERIFY(write(binary, QByteArray("fixture")));
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); }, [](const auto &) {});
    window.resize(1024, 740);
    window.show();
    session.open(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    session.pluginServices().setSelectionProvider(
        [] { return QJsonObject{{"function_address", "0x11000"}}; });
    session.pluginServices().refreshContext();
    ActionRegistry registry;
    AnalysisPlugins plugins(session, registry, nullptr,
                            QStringLiteral(TEST_HARNESS_UI), &host);
    auto *launcher =
        window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    const auto capture = [](QWidget *widget, const QString &name) {
      captureChat(widget,
                  QString::fromLatin1(QTest::currentDataTag()) + "-" + name);
    };
    auto *introCard = window.findChild<QWidget *>("NeverDHarnessTeaching");
    QTRY_VERIFY(introCard && introCard->isVisible());
    auto *done =
        introCard->findChild<QPushButton *>("NeverDHarnessTeachingDone");
    QVERIFY(done && introCard->rect().contains(done->geometry()));
    QCOMPARE(done->focusPolicy(), Qt::TabFocus);
    capture(introCard, "intro");
    // The host uses a tighter corner than this plugin. Its button plate
    // must not peek through the chat's larger arc. Sample the card/pill
    // just above the face and inside its transparent corner.
    const auto checkCorner = [](QPushButton *button) {
      const auto image = button->parentWidget()->grab().toImage();
      const auto rect = button->geometry();
      const auto at = [&](QPoint point) {
        return image.pixelColor(point * image.devicePixelRatio());
      };
      QCOMPARE(at(rect.topLeft() + QPoint(2, 0)),
               at(QPoint(rect.center().x(), rect.top() - 2)));
    };
    checkCorner(done);
    QVERIFY(launcher && panel);
    launcher->click();
    auto *box = panel->findChild<QWidget *>("NeverDHarnessComposer");
    auto *choice = panel->findChild<QToolButton *>("NeverDHarnessSettings");
    auto *picker = panel->findChild<QToolButton *>("NeverDHarnessEffort");
    auto *send = panel->findChild<QPushButton *>("NeverDHarnessSend");
    auto *prompt = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    QVERIFY(box && choice && picker && send && prompt);
    QTRY_COMPARE(choice->text(), modelName);
    QTRY_VERIFY(picker->isVisible());
    QVERIFY(choice->accessibleName().contains(modelName));
    QVERIFY(QSettings()
                .value("guiPlugins/neverd.harness-ui/teachingShown")
                .toBool());
    QVERIFY(!introCard->isVisible());
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    prompt->setFocus(Qt::OtherFocusReason);
    QTRY_VERIFY(prompt->hasFocus());
    const auto suggestions =
        panel->findChildren<QAbstractButton *>("NeverDHarnessSuggestion");
    QCOMPARE(suggestions.size(), 3);
    // Once the model name and attachment have arrived, the starters
    // should rest one layout gap above the composer, not a blank row.
    const auto starterGap = [&] {
      const auto *last = suggestions.last();
      return box->mapTo(panel, QPoint()).y() -
             last->mapTo(panel, QPoint(0, last->height())).y();
    };
    QTRY_COMPARE(starterGap(), box->parentWidget()->layout()->spacing());
    capture(panel, "panel");
    checkChatSurface(panel);
    const auto prefix = QString::fromLatin1(QTest::currentDataTag()) + "-";
    auto *chats = panel->findChild<QToolButton *>("NeverDHarnessChats");
    checkChatFeedback(chats, prefix + "history");
    checkChatFeedback(choice, prefix + "model");
    QVERIFY(!QTest::currentTestFailed());
    const auto beforeFocus = chats->grab().toImage();
    chats->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(chats->hasFocus());
    QVERIFY(chats->grab().toImage() != beforeFocus);
    capture(chats->parentWidget(), "history-focus");
    prompt->setFocus(Qt::OtherFocusReason);
    QTRY_VERIFY(prompt->hasFocus());
    QList<QImage> marks;
    for (auto *item : suggestions) {
      QVERIFY(item->isVisible() && item->isEnabled());
      const auto icon = item->icon();
      const auto mark = icon.pixmap(16, 16).toImage();
      QVERIFY(!mark.isNull() && !marks.contains(mark));
      QCOMPARE(icon.pixmap(16, 16, QIcon::Active).toImage(), mark);
      QCOMPARE(icon.pixmap(16, 16, QIcon::Selected).toImage(), mark);
      marks.append(mark);
    }
    // A keyboard highlight must be immediate, keep the same icon, and
    // not reflow the label. A live theme change must retint all three.
    if (Theme::Choice(theme) == Theme::Choice::Dark) {
      const auto before = suggestions.at(1)->geometry();
      suggestions.at(1)->setFocus(Qt::TabFocusReason);
      QTRY_VERIFY(suggestions.at(1)->hasFocus());
      QCOMPARE(suggestions.at(1)->geometry(), before);
      capture(panel, "focused-action");
      prompt->setFocus(Qt::OtherFocusReason);
      const auto original = panel->styleSheet();
      palette.setChoice(Theme::Choice::Light);
      palette.apply();
      QTRY_VERIFY(panel->styleSheet() != original);
      QTRY_VERIFY(suggestions.at(0)->icon().pixmap(16, 16).toImage() !=
                  marks.at(0));
      checkChatSurface(panel);
      capture(panel, "switched-light");
      palette.setChoice(Theme::Choice::Dark);
      palette.apply();
      QTRY_VERIFY(panel->styleSheet() == original);
      for (int i = 0; i < suggestions.size(); ++i)
        QTRY_COMPARE(suggestions.at(i)->icon().pixmap(16, 16).toImage(),
                     marks.at(i));
      checkChatSurface(panel);
    }
    checkPreedit(prompt,
                 QString::fromLatin1(QTest::currentDataTag()) + "-preedit");
    // No second, workbench-painted field or rectangular Send outline should
    // show through a composer with its own surface.
    const auto image = box->grab().toImage();
    const auto at = [&](QPoint point) {
      return image.pixelColor(point * image.devicePixelRatio());
    };
    const auto paper = at(QPoint(5, prompt->geometry().center().y()));
    QCOMPARE(at(prompt->geometry().topLeft() + QPoint(4, 0)), paper);
    QCOMPARE(at(send->geometry().topLeft() + QPoint(2, 0)), paper);
    if (Theme::Choice(theme) == Theme::Choice::Light)
      QVERIFY(paper.rgba() != palette.chrome("Base").rgba());
    // Local commands must not escape to the model, or steal the first
    // keystroke from an IME or a draft. Test both ways into the same list.
    auto *commands = panel->findChild<QToolButton *>("NeverDHarnessCommands");
    auto *options = panel->findChild<QListWidget *>("NeverDHarnessChoices");
    auto *query = panel->findChild<QLineEdit *>("NeverDHarnessFilter");
    QVERIFY(commands && options && query);
    QTest::keyClicks(prompt, "/");
    QTRY_VERIFY(options->isVisible());
    QVERIFY(prompt->hasFocus() && options->count() > 5);
    capture(panel, "commands");
    // Hover previews a different row, but Enter still belongs to the
    // keyboard selection and the composer keeps focus.
    QTest::keyClick(prompt, Qt::Key_Down);
    QCOMPARE(options->currentRow(), 1);
    checkChatIcon(options->currentItem()->icon(), "IconSettings");
    auto *viewport = options->viewport();
    const auto hoverRow = options->visualItemRect(options->item(2));
    QTest::mouseMove(viewport,
                     options->visualItemRect(options->item(0)).center());
    const auto idleRow = viewport->grab(hoverRow).toImage();
    QTest::mouseMove(viewport, hoverRow.center());
    QTRY_VERIFY(viewport->grab(hoverRow).toImage() != idleRow);
    QCOMPARE(options->currentRow(), 1);
    QVERIFY(prompt->hasFocus());
    capture(panel, "commands-hover");
    // Leave the leading inset clear even when the keyboard selection is
    // different from the row under the mouse. Compare the same two edges
    // in light, dark and both high-contrast directions.
    const auto current = options->visualItemRect(options->currentItem());
    const auto choices = viewport->grab().toImage();
    const auto inset = [&](const QRect &area, int x) {
      const auto point =
          QStyle::visualPos(options->layoutDirection(), area,
                            QPoint(area.left() + x, area.center().y()));
      return choices.pixelColor(point * choices.devicePixelRatio());
    };
    QCOMPARE(inset(current, 4), inset(current, 7));
    if (!palette.highContrast())
      QVERIFY(inset(current, 4) != inset(hoverRow, 4));
    prompt->clear();
    QTest::keyClicks(prompt, "/");
    const auto *intro = panel->findChild<QWidget *>("NeverDHarnessWelcome");
    QVERIFY(intro && !intro->isVisible());
    // Return must not run an incidental first match. In particular "/" on
    // its own must not create a new chat, nor "/a" archive the active one.
    QTest::keyClick(prompt, Qt::Key_Up);
    QTest::keyClick(prompt, Qt::Key_PageUp);
    QTest::keyClick(prompt, Qt::Key_Return);
    QVERIFY(options->isVisible());
    QCOMPARE(prompt->toPlainText(), "/");
    QTest::keyClicks(prompt, "archi");
    QTest::keyClick(prompt, Qt::Key_Up);
    QTest::keyClick(prompt, Qt::Key_Return);
    QVERIFY(options->isVisible());
    QCOMPARE(prompt->toPlainText(), "/archive");
    prompt->setPlainText("/");
    prompt->moveCursor(QTextCursor::End);
    QTest::keyClicks(prompt, "eff");
    QCOMPARE(options->count(), 1);
    checkChatIcon(options->item(0)->icon(), "RowIconList");
    QTest::keyClick(prompt, Qt::Key_Escape);
    QVERIFY(panel->isVisible() && !options->isVisible());
    QCOMPARE(prompt->toPlainText(), "/eff");
    QTRY_VERIFY(intro->isVisible());
    for (const auto &literal :
         {"/* short comment */", "// note", "/tmp/input.txt", "/usr/bin",
          "line one\n/effort"}) {
      prompt->setPlainText(literal);
      QVERIFY(!options->isVisible());
    }
    prompt->clear();
    // A slash command consumes the input. It cannot stash itself.
    QTest::keyClicks(prompt, "/stash");
    QCOMPARE(options->count(), 0);
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(prompt->toPlainText(), "/stash");
    prompt->clear();
    QTest::keyClicks(prompt, "/eff");
    QTest::keyClick(prompt, Qt::Key_Tab);
    QCOMPARE(prompt->toPlainText(), "/effort ");
    // Only Auto, low and high are available on this connection. A trailing
    // space keeps the parent command, unsupported levels stay in the draft.
    QCOMPARE(options->count(), 4);
    QTest::keyClicks(prompt, "max");
    QCOMPARE(options->count(), 0);
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(prompt->toPlainText(), "/effort max");
    prompt->setPlainText("/effort");
    QTest::keyClick(prompt, Qt::Key_Return);
    auto *efforts = picker->findChild<QMenu *>();
    QTRY_VERIFY(efforts && efforts->isVisible());
    QVERIFY(prompt->toPlainText().isEmpty());
    QTest::keyClick(efforts, Qt::Key_Escape);
    QTRY_VERIFY(!efforts->isVisible());
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    prompt->setFocus();
    prompt->setPlainText("Draft · 一\nSecond line");
    QTRY_VERIFY(send->isEnabled());
    checkChatFeedback(send, prefix + "send");
    auto cursor = prompt->textCursor();
    cursor.setPosition(7);
    cursor.setPosition(3, QTextCursor::KeepAnchor);
    prompt->setTextCursor(cursor);
    // A docked chat shares a top-level window with the workbench.
    // Its shortcuts have to win over real host actions only while inside.
    int hostCalls = 0;
    auto *hostPalette = window.addAction(
        "Host palette", QKeySequence("Ctrl+Shift+P"), [&] { ++hostCalls; });
    window.addAction("Host save", QKeySequence::Save, [&] { ++hostCalls; });
    QTest::keySequence(prompt, hostPalette->shortcut());
    QTRY_VERIFY(query->isVisible() && query->hasFocus());
    for (auto keys : {std::pair{"/help", "/shortcuts"},
                      std::pair{"/settings", "/config"}}) {
      query->setText(keys.first);
      QVERIFY(options->count() > 0);
      const auto label = options->currentItem()->text();
      query->setText(keys.second);
      QCOMPARE(options->count(), 1);
      QCOMPARE(options->currentItem()->text(), label);
    }
    query->setText("nothing could match");
    QVERIFY(!options->count());
    QTest::keyClick(query, Qt::Key_Return);
    QVERIFY(query->isVisible());
    query->setText("stash");
    QTRY_COMPARE(options->count(), 1);
    QTest::keyClick(query, Qt::Key_Return);
    QVERIFY(!query->isVisible());
    QCOMPARE(prompt->toPlainText(), QString());
    // An empty composer must not look as if the stashed text was lost.
    auto *recover =
        panel->findChild<QToolButton *>("NeverDHarnessRestoreDraft");
    QVERIFY(recover && recover->isVisible());
    const auto restoreLabel = recover->accessibleName();
    QVERIFY(!restoreLabel.isEmpty());
    QTRY_VERIFY(box->rect().contains(recover->geometry()));
    QTRY_VERIFY(recover->width() > recover->minimumSizeHint().width() + 25);
    capture(panel, "restore-draft");
    // A pasted slash command and the visible chip are different actions:
    // accepting /stash consumes that command, clicking the chip swaps text.
    prompt->setPlainText("/stash");
    QTRY_COMPARE(options->count(), 1);
    QCOMPARE(options->item(0)->text(), restoreLabel);
    QVERIFY(recover->accessibleName() != restoreLabel);
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(prompt->toPlainText(), "Draft · 一\nSecond line");
    QVERIFY(recover->isHidden());
    QTest::keySequence(prompt, QKeySequence::Save);
    QTRY_VERIFY(recover->isVisible());
    prompt->setPlainText("Other draft");
    QVERIFY(recover->accessibleName() != restoreLabel);
    recover->click();
    QCOMPARE(prompt->toPlainText(), "Draft · 一\nSecond line");
    QTest::keySequence(prompt, QKeySequence::Save);
    QCOMPARE(prompt->toPlainText(), "Other draft");
    prompt->clear();
    QCOMPARE(recover->accessibleName(), restoreLabel);
    QTest::keySequence(prompt, QKeySequence::Save);
    QCOMPARE(prompt->toPlainText(), "Draft · 一\nSecond line");
    QCOMPARE(prompt->textCursor().position(), 3);
    QCOMPARE(prompt->textCursor().anchor(), 7);
    QVERIFY(recover->isHidden());
    QCOMPARE(hostCalls, 0);
    QTest::keySequence(prompt, QKeySequence("Ctrl+/"));
    QTRY_VERIFY(query->hasFocus());
    query->setText("Ctrl + S");
    QTRY_COMPARE(options->count(), 1);
    query->setText(
        QKeySequence(QKeySequence::Save).toString(QKeySequence::NativeText));
    QTRY_COMPARE(options->count(), 1);
    capture(panel, "shortcut-match");
    if (Theme::Choice(theme) == Theme::Choice::Dark) {
      const auto filter = query->text();
      const auto row = options->currentRow();
      const auto mark = [&] {
        return options->item(0)->icon().pixmap(16, 16).toImage();
      };
      const auto original = mark();
      QVERIFY(!original.isNull());
      palette.setChoice(Theme::Choice::Light);
      palette.apply();
      QTRY_VERIFY(query->isVisible() && options->count() == 1 &&
                  mark() != original);
      QCOMPARE(query->text(), filter);
      QCOMPARE(options->currentRow(), row);
      capture(panel, "switched-commands");
      palette.setChoice(Theme::Choice::Dark);
      palette.apply();
      QTRY_VERIFY(options->count() == 1 && mark() == original);
    }
    QTest::keyClick(query, Qt::Key_Escape);
    QCOMPARE(prompt->toPlainText(), "Draft · 一\nSecond line");
    QCOMPARE(hostCalls, 0);
    prompt->clear();
    picker->click();
    auto *menu = picker->findChild<QMenu *>();
    QVERIFY(menu);
    QTRY_VERIFY(menu->isVisible());
    QStringList keys;
    for (auto *action : menu->actions())
      keys << action->data().toString();
    QCOMPARE(keys, QStringList({"", "low", "high"}));
    capture(menu, "levels");
    QTest::keyClick(menu, Qt::Key_Escape);
    QTRY_VERIFY(!menu->isVisible());
    window.resize(360, 375);
    QTRY_VERIFY(window.rect().contains(panel->geometry()));
    QTRY_VERIFY(panel->width() <= 360);
    QVERIFY(!choice->geometry().intersects(picker->geometry()));
    QVERIFY(!picker->geometry().intersects(send->geometry()));
    QVERIFY(box->rect().contains(choice->geometry()));
    QVERIFY(box->rect().contains(send->geometry()));
    QVERIFY(choice->width() >= 24);
    // The current label plus its chevron survive a long model identifier.
    QVERIFY(picker->width() >= picker->fontMetrics().horizontalAdvance(
                                   menu->actions().front()->text()) +
                                   24);
    capture(panel, "narrow");
    commands->click();
    QTRY_VERIFY(query->isVisible());
    const auto *sheet = panel->findChild<QWidget *>("NeverDHarnessPicker");
    QVERIFY(sheet && panel->rect().contains(sheet->geometry()));
    QVERIFY(options->viewport()->height() >= options->sizeHintForRow(0));
    QTest::keyClick(query, Qt::Key_End, Qt::ControlModifier);
    QTest::keyClick(query, Qt::Key_Down);
    capture(panel, "compact-commands");
    QTest::keyClick(query, Qt::Key_Escape);
    QVERIFY(!query->isVisible() && panel->isVisible());
    auto *toggle = panel->findChild<QToolButton *>("NeverDHarnessMore");
    QVERIFY(toggle);
    const auto toggleWindow = [&] {
      toggle->click();
      auto *menu = toggle->findChild<QMenu *>("NeverDHarnessMoreMenu");
      QTRY_VERIFY(menu && menu->isVisible());
      auto *windowAction = menu->findChild<QAction *>("NeverDHarnessFloat");
      QVERIFY(windowAction && windowAction->isEnabled());
      // No draft: just Text size and the Enter choice, with no stale
      // submenus when switching between mounted and detached.
      QCOMPARE(menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly).size(),
               2);
      QCOMPARE(menu->findChildren<QMenu *>("NeverDHarnessEnterMenu").size(), 1);
      QVERIFY(!menu->findChild<QAction *>("NeverDHarnessAction:savedraft"));
      capture(menu, panel->isWindow() ? "more-window" : "more");
      menu->setActiveAction(windowAction);
      QTest::keyClick(menu, Qt::Key_Return);
      QTRY_VERIFY(!menu->isVisible());
    };
    toggleWindow();
    QTRY_VERIFY(panel->isWindow() && panel->isVisible());
    panel->resize(650, 565);
    capture(panel, "detached");
    checkChatSurface(panel);
    toggleWindow();
    QTRY_VERIFY(!panel->isWindow() && panel->isVisible());
    checkChatSurface(panel);
    QVERIFY(!QFileInfo::exists(settings.filePath("workbench")));
    window.resize(360, 375);
    // Local prompt settings are independent of this draft and don't create
    // a workbench, consult credentials, or start a chat just by opening.
    // Moving a top-level offscreen window back can leave the host inactive.
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    prompt->setPlainText("A draft before opening settings");
    const auto openPrompt = [&] {
      toggle->click();
      auto *menu = toggle->findChild<QMenu *>("NeverDHarnessMoreMenu");
      QTRY_VERIFY(menu && menu->isVisible());
      auto *action = menu->findChild<QAction *>("NeverDHarnessAction:prompt");
      QVERIFY(action && action->isEnabled());
      menu->setActiveAction(action);
      QTest::keyClick(menu, Qt::Key_Return);
      QTRY_VERIFY(!prompt->isVisible());
      // Closing a detached popup on the offscreen platform can leave
      // no active window. Re-activate the host before typing.
      window.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&window));
    };
    openPrompt();
    auto *field =
        panel->findChild<QPlainTextEdit *>("NeverDHarnessInstructions");
    auto *replace = panel->findChild<QCheckBox *>("NeverDHarnessReplace");
    auto *save = panel->findChild<QPushButton *>("NeverDHarnessSavePrompt");
    auto *file = panel->findChild<QPushButton *>("NeverDHarnessFileScope");
    auto *chat = panel->findChild<QPushButton *>("NeverDHarnessChatScope");
    auto *reset = panel->findChild<QToolButton *>("NeverDHarnessResetPrompt");
    QVERIFY(field && replace && save && file && chat && reset);
    QTRY_VERIFY(field->isVisible());
    capture(panel, "compact-preferences");
    checkCorner(chat);
    checkCorner(save);
    QTRY_VERIFY(field->hasFocus());
    checkPreedit(field, QString::fromLatin1(QTest::currentDataTag()) +
                            "-instructions-preedit");
    QVERIFY(chat->isChecked());
    QVERIFY(!save->isEnabled() && !reset->isEnabled());
    QVERIFY(!QFileInfo::exists(settings.filePath("workbench")));
    // The thumb is at the trailing edge, not just the style's tiny
    // checkbox hit area beside the label. Mirror it for RTL.
    const QPoint thumb(replace->isRightToLeft() ? 18 : replace->width() - 18,
                       replace->height() / 2);
    QTest::mouseClick(replace, Qt::LeftButton, {}, thumb);
    QVERIFY(replace->isChecked());
    QVERIFY(!save->isEnabled());
    auto *notice = panel->findChild<QLabel *>("NeverDHarnessHint");
    QVERIFY(notice && notice->isVisible());
    QTRY_VERIFY(notice->height() >= notice->heightForWidth(notice->width()));
    QVERIFY(!notice->text().isEmpty());
    QVERIFY(!notice->geometry().intersects(replace->geometry()));
    QVERIFY(!notice->geometry().intersects(save->geometry()));
    capture(panel, "prompt-empty-override");
    replace->setFocus(Qt::TabFocusReason);
    QTest::keyClick(replace, Qt::Key_Space);
    QVERIFY(!replace->isChecked());
    QTest::keyClick(replace, Qt::Key_Space);
    QVERIFY(replace->isChecked());
    field->setPlainText("Use Italian.");
    QVERIFY(save->isEnabled());
    if (Theme::Choice(theme) == Theme::Choice::Dark) {
      // Repainting the editor must not reload saved settings over an edit.
      auto cursor = field->textCursor();
      cursor.setPosition(4);
      cursor.setPosition(11, QTextCursor::KeepAnchor);
      field->setTextCursor(cursor);
      const auto before = panel->styleSheet();
      palette.setChoice(Theme::Choice::Light);
      palette.apply();
      QTRY_VERIFY(panel->styleSheet() != before);
      QCOMPARE(field->textCursor().selectedText(), QStringLiteral("Italian"));
      QVERIFY(replace->isChecked() && save->isEnabled());
      capture(panel, "switched-settings");
      palette.setChoice(Theme::Choice::Dark);
      palette.apply();
      QTRY_COMPARE(panel->styleSheet(), before);
      QCOMPARE(field->toPlainText(), QStringLiteral("Use Italian."));
      QVERIFY(chat->isChecked());
    }
    file->click();
    QVERIFY(!replace->isChecked() && field->toPlainText().isEmpty());
    field->setPlainText("Write short paragraphs.");
    chat->click();
    QCOMPARE(field->toPlainText(), "Use Italian.");
    QVERIFY(replace->isChecked());
    window.resize(650, 640);
    QTRY_VERIFY(panel->width() > 400);
    capture(panel, "preferences");
    // The file and chat instructions live on one softly filled paper.
    // An opaque editor viewport would punch a white hole in the light theme.
    if (Theme::Choice(theme) == Theme::Choice::Light) {
      const auto sheet = field->grab().toImage();
      QVERIFY(sheet.pixelColor(sheet.rect().center()).rgba() !=
              palette.chrome("Base").rgba());
    }
    QTest::mouseClick(field->viewport(), Qt::LeftButton);
    QTRY_COMPARE(QApplication::focusWidget(), field);
    QTest::keySequence(field, QKeySequence::Save);
    QCOMPARE(hostCalls, 0);
    QTRY_VERIFY(prompt->isVisible());
    QCOMPARE(prompt->toPlainText(), "A draft before opening settings");
    openPrompt();
    QCOMPARE(field->toPlainText(), "Use Italian.");
    reset->click();
    QVERIFY(!replace->isChecked() && field->toPlainText().isEmpty());
    file->click();
    QCOMPARE(field->toPlainText(), "Write short paragraphs.");
    // Exercise the editor itself, not whichever tab retained focus.
    QTest::mouseClick(field->viewport(), Qt::LeftButton);
    QTRY_COMPARE(QApplication::focusWidget(), field);
    QTest::keyClick(field, Qt::Key_Escape);
    QTRY_VERIFY(prompt->isVisible());
    openPrompt();
    QCOMPARE(field->toPlainText(), "Use Italian.");
    reset->click();
    save->click();
    QTRY_VERIFY(prompt->isVisible());
    QCOMPARE(prompt->toPlainText(), "A draft before opening settings");
  }

  void workbenchModelPicker_data() { harnessComposerFitsTheWorkbench_data(); }

  void workbenchModelPicker() {
    QFETCH(int, theme);
    QFETCH(QString, language);
    ScopedTestSettings settings("HarnessModelPicker");
    QVERIFY(settings.isValid());
    auto &palette = Theme::instance();
    const auto prior = palette.choice();
    const auto direction = qApp->layoutDirection();
    const auto home = useHarnessHome(settings.filePath("."));
    const auto restore = qScopeGuard([&] {
      qApp->setLayoutDirection(direction);
      palette.setChoice(prior);
      palette.apply();
    });
    QSettings().setValue("ui/language", language);
    qApp->setLayoutDirection(language == "ar" ? Qt::RightToLeft
                                              : Qt::LeftToRight);
    palette.setChoice(Theme::Choice(theme));
    palette.apply();
    ModelServer model;
    QVERIFY(model.Tcp.listen(QHostAddress::LocalHost));
    QJsonObject profile{
        {"protocol", "responses"},
        {"model", "studio/reasoner"},
        {"url",
         QString("http://127.0.0.1:%1/responses").arg(model.Tcp.serverPort())},
        {"reasoningEffort", "medium"}};
    QVERIFY(write(settings.filePath("config.json"),
                  QJsonObject{{"version", 1},
                              {"projects", QJsonArray{}},
                              {"generateMemory", false},
                              {"mcpPath", QStringLiteral(TEST_MCP)},
                              {"model", profile}}));
    const auto binary = settings.filePath("preview.bin");
    QVERIFY(write(binary, QByteArray("fixture")));
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect().adjusted(0, 0, 0, -32); },
        [](const auto &) {});
    window.resize(1024, 790);
    window.show();
    session.open(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    session.pluginServices().setSelectionProvider(
        [] { return QJsonObject{{"function_address", "0x11000"}}; });
    session.pluginServices().refreshContext();
    ActionRegistry registry;
    AnalysisPlugins plugins(session, registry, nullptr,
                            QStringLiteral(TEST_HARNESS_UI), &host);
    auto *launcher =
        window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(panel && launcher);
    launcher->click();
    const auto capture = [panel](const QString &name) {
      captureChat(panel,
                  QString::fromLatin1(QTest::currentDataTag()) + "-" + name);
    };
    const auto tool = [panel](const char *name) {
      return panel->findChild<QToolButton *>(QLatin1String(name));
    };
    auto *prompt = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    auto *button = tool("NeverDHarnessSettings");
    auto *menu = panel->findChild<QMenu *>("NeverDHarnessModelMenu");
    auto *more = panel->findChild<QMenu *>("NeverDHarnessMoreMenu");
    QVERIFY(button && menu && prompt && more);
    QTRY_COMPARE(button->text(), "studio/reasoner");
    QTRY_VERIFY(button->isEnabled());
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    panel->resize(664, 552);
    const QString prefix = QString::fromLatin1(QTest::currentDataTag()) + "-";
    auto *moreButton = tool("NeverDHarnessMore");
    QVERIFY(moreButton);
    const auto menuFace = [&] {
      auto *strip = moreButton->parentWidget();
      const auto image = strip->grab(moreButton->geometry()).toImage();
      // Inside the face but clear of the horizontal ellipsis.
      return image.pixelColor(image.rect().center() +
                              QPoint(0, qRound(8 * image.devicePixelRatio())));
    };
    moreButton->setAttribute(Qt::WA_UnderMouse, false);
    const auto idle = menuFace();
    moreButton->click();
    QTRY_VERIFY(more->isVisible());
    moreButton->setAttribute(Qt::WA_UnderMouse, false);
    QCOMPARE(menuFace(), palette.chrome("ToolButtonChecked"));
    captureChat(moreButton->parentWidget(), prefix + "more-open");
    captureChat(more, prefix + "more");
    // Keep the same landmarks across the menu and the slash picker.
    for (auto [name, role] :
         {std::pair{"NeverDHarnessAction:settings", "IconSettings"},
          std::pair{"NeverDHarnessAction:prompt", "RowIconList"},
          std::pair{"NeverDHarnessAction:help", "SecondaryText"},
          std::pair{"NeverDHarnessFloat", "RowIconNavigation"}}) {
      const auto *entry = more->findChild<QAction *>(QLatin1String(name));
      QVERIFY(entry);
      checkChatIcon(entry->icon(), role);
    }
    more->hide();
    moreButton->setAttribute(Qt::WA_UnderMouse, false);
    QCOMPARE(menuFace(), idle);
    const QString draft = language == "zh-CN"
                              ? QStringLiteral("帮我整理一下这段说明。")
                              : QStringLiteral("Summarize the notes.");
    prompt->setPlainText(draft);
    auto *field = panel->findChild<QLineEdit *>("NeverDHarnessModelId");
    QVERIFY(field);
    const auto editModel = [&] {
      button->click();
      QTRY_VERIFY(menu->isVisible());
      auto *owner = panel->window();
      QCOMPARE(menu->windowHandle()->transientParent(), owner->windowHandle());
      captureChat(menu, prefix + "model-menu");
      auto *choose = menu->findChild<QAction *>("NeverDHarnessSetChatModel");
      QVERIFY(choose && choose->isEnabled());
      checkChatIcon(choose->icon(), "RowIconEdit");
      checkChatIcon(menu->actions().last()->icon(), "IconSettings");
      QTest::mouseClick(menu, Qt::LeftButton, {},
                        menu->actionGeometry(choose).center());
      owner->activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(owner));
      QTRY_VERIFY(field->hasFocus());
    };
    editModel();
    QVERIFY(field->isVisible());
    QCOMPARE(field->text(), "studio/reasoner");
    capture("model-id");
    auto *arrow = tool("NeverDHarnessModelList");
    QVERIFY(arrow && arrow->isVisible() && arrow->isEnabled());
    QVERIFY(!arrow->accessibleName().isEmpty());
    checkChatFeedback(arrow, prefix + "model-list");
    const auto x = arrow->mapTo(field, arrow->rect().center()).x();
    QCOMPARE(x < field->width() / 2, field->isRightToLeft());
    QVERIFY(model.Catalog.isEmpty() && model.Requests.isEmpty());

    auto *filter = panel->findChild<QLineEdit *>("NeverDHarnessFilter");
    auto *rows = panel->findChild<QListWidget *>("NeverDHarnessChoices");
    QVERIFY(filter && rows);
    QTest::mouseClick(arrow, Qt::LeftButton);
    QTRY_VERIFY(filter->isVisible());
    QTRY_COMPARE(model.Catalog.size(), 1);
    const QJsonObject models{
        {"data", QJsonArray{"studio/chat-v2", "studio/reasoner",
                            "morph-dsv41flash-1214", "family/model-for-review",
                            "studio/chat-v2"}}};
    capture("loading");
    ModelServer::sendJson(model.Catalog.first(), models);
    QTRY_COMPARE(rows->count(), 4);
    QCOMPARE(rows->currentRow(), 1);
    QVERIFY(!rows->currentItem()->icon().isNull());
    capture("models");
    // Enter without moving keeps the actual current ID, not the first ID.
    QTest::keyClick(filter, Qt::Key_Return);
    QVERIFY(!filter->isVisible());
    QTRY_VERIFY(field->hasFocus());
    QCOMPARE(field->text(), "studio/reasoner");
    QTest::keyClick(field, Qt::Key_Down);
    QTRY_VERIFY(filter->isVisible());
    QCOMPARE(rows->count(), 4);
    QCOMPARE(model.Catalog.size(), 1);
    auto *refresh = panel->findChild<QAction *>("NeverDHarnessRefreshModels");
    QVERIFY(refresh && refresh->isEnabled());
    refresh->trigger();
    QTRY_COMPARE(model.Catalog.size(), 2);
    QTest::keyClicks(filter, "deepseek");
    ModelServer::sendJson(model.Catalog.last(), models);
    QTRY_VERIFY(refresh->isEnabled());
    QCOMPARE(filter->text(), "deepseek");
    QCOMPARE(rows->count(), 1);
    QCOMPARE(rows->currentItem()->text(), "morph-dsv41flash-1214");
    capture("model-search");
    QTest::keyClick(filter, Qt::Key_Return);
    QCOMPARE(field->text(), "morph-dsv41flash-1214");
    QCOMPARE(button->text(), "studio/reasoner");
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_COMPARE(button->text(), "morph-dsv41flash-1214");
    QTRY_VERIFY(!field->isVisible());
    QCOMPARE(prompt->toPlainText(), draft);

    // The second editor is cold. Escape cancels only this request, not the
    // editor. A failed retry still allows an exact manually typed ID.
    editModel();
    QVERIFY(field->isVisible());
    field->setText("family/private-revision");
    QTest::keyClick(field, Qt::Key_Down, Qt::AltModifier);
    QTRY_COMPARE(model.Catalog.size(), 3);
    QTest::keyClick(filter, Qt::Key_Escape);
    QTRY_VERIFY(!filter->isVisible() && field->isVisible());
    QTRY_COMPARE(model.Catalog.last()->state(),
                 QAbstractSocket::UnconnectedState);
    QCOMPARE(field->text(), "family/private-revision");
    arrow->click();
    QTRY_COMPARE(model.Catalog.size(), 4);
    ModelServer::sendJson(model.Catalog.last(),
                          {{"error", "not a public message"}});
    QTRY_VERIFY(refresh->isEnabled());
    auto *note = panel->findChild<QLabel *>("NeverDHarnessNoMatches");
    QVERIFY(note && note->isVisible() &&
            !note->text().contains("not a public"));
    capture("model-error");
    QTest::keyClick(filter, Qt::Key_Escape);
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_COMPARE(button->text(), "family/private-revision");
    QCOMPARE(prompt->toPlainText(), draft);

    // Direct arguments and the effort menu share the same session override.
    // A translated label is accepted, and explicit Auto is not inheritance.
    auto *effort = tool("NeverDHarnessEffort");
    QVERIFY(effort);
    const auto inherited = effort->text();
    prompt->setFocus();
    prompt->setPlainText("/effort ");
    QTRY_VERIFY(rows->isVisible());
    QCOMPARE(rows->count(), 7);
    const auto low = rows->item(2)->text();
    const auto high = rows->item(4)->text();
    QVERIFY(!rows->item(3)->icon().isNull());
    capture("effort");
    prompt->moveCursor(QTextCursor::End);
    QTest::keyClicks(prompt, "h");
    QCOMPARE(rows->count(), 1);
    QTest::keyClick(prompt, Qt::Key_Tab);
    QCOMPARE(prompt->toPlainText(), "/effort high");
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(effort->isEnabled() && effort->text().contains(high));
    QVERIFY(prompt->toPlainText().isEmpty());
    prompt->setPlainText(QStringLiteral("／effort ") + low);
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(effort->isEnabled() && effort->text().contains(low));
    prompt->setPlainText("/effort default");
    QCOMPARE(rows->count(), 1);
    const auto automatic = rows->currentItem()->text();
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(effort->isEnabled() && effort->text().contains(automatic));
    QVERIFY(effort->text() != inherited);

    prompt->setPlainText(draft);
    tool("NeverDHarnessCommands")->click();
    QTRY_VERIFY(filter->hasFocus());
    filter->setText("effort global");
    QCOMPARE(rows->count(), 1);
    QTest::keyClick(filter, Qt::Key_Return);
    QTRY_COMPARE(effort->text(), inherited);
    QCOMPARE(prompt->toPlainText(), draft);
    QCOMPARE(button->text(), "family/private-revision");
    QCOMPARE(model.Catalog.size(), 4);

    prompt->setPlainText("/effort high");
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(effort->isEnabled() && effort->text().contains(high));
    prompt->setPlainText(draft);

    // The same picker belongs to the floating chat. A long catalog opens
    // on the current ID, not on the first visible row.
    pullChatIntoWindow(*panel);
    panel->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(panel));
    tool("NeverDHarnessMore")->click();
    QTRY_VERIFY(more->isVisible());
    captureChat(more, prefix + "more-floating");
    auto *settingsEntry =
        more->findChild<QAction *>("NeverDHarnessAction:settings");
    QVERIFY(settingsEntry);
    more->setActiveAction(settingsEntry);
    captureChat(more, prefix + "more-active");
    more->hide();
    editModel();
    QVERIFY(field->isVisible());
    const auto closedArrow = arrow->icon().pixmap(16, 16).toImage();
    arrow->click();
    QTRY_COMPARE(model.Catalog.size(), 5);
    // Navigate the two local choices before the remote list arrives. The
    // highlight tracks the ID, even when its row number changes.
    QCOMPARE(rows->count(), 2);
    QTest::keyClick(filter, Qt::Key_Up);
    QCOMPARE(rows->currentItem()->text(), "studio/reasoner");
    QJsonArray many;
    for (int i = 0; i < 24; ++i)
      many.append(QString("studio/preview-v%1").arg(i + 1));
    many[15] = button->text();
    const QJsonObject restricted{
        {"id", "studio/preview-v17"},
        {"effort", QJsonObject{{"supported_levels", QJsonArray{"low"}}}}};
    many[16] = restricted;
    ModelServer::sendJson(model.Catalog.last(), {{"data", many}});
    QTRY_COMPARE(rows->count(), 25);
    QCOMPARE(rows->currentItem()->text(), "studio/reasoner");
    QCOMPARE(rows->currentRow(), 24);
    QTest::keyClick(filter, Qt::Key_Escape);
    arrow->click();
    QTRY_VERIFY(filter->hasFocus());
    QCOMPARE(rows->currentRow(), 15);
    QVERIFY(rows->viewport()->rect().contains(
        rows->visualItemRect(rows->currentItem())));
    auto *scroll = rows->verticalScrollBar();
    const int priorRow = scroll->value();
    QVERIFY(priorRow > 5);
    const auto middle = rows->viewport()->rect().center();
    QWheelEvent up(middle, rows->viewport()->mapToGlobal(middle), {},
                   QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                   Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(rows->viewport(), &up);
    QCOMPARE(scroll->value(), priorRow - 5);
    QCOMPARE(rows->currentRow(), 15);
    QVERIFY(closedArrow != arrow->icon().pixmap(16, 16).toImage());
    QTest::keyClick(filter, Qt::Key_Down);
    QCOMPARE(rows->currentRow(), 16);
    QVERIFY(rows->currentItem()->icon().isNull());
    QVERIFY(!rows->item(15)->icon().isNull());
    panel->resize(362, 418);
    QTRY_COMPARE(panel->size(), QSize(362, 418));
    QTRY_VERIFY(filter->isVisible() && filter->hasFocus());
    QVERIFY(filter->width() <= panel->width());
    capture("models-narrow");
    QTest::keyClick(filter, Qt::Key_Return);
    QCOMPARE(field->text(), "studio/preview-v17");
    QCOMPARE(arrow->icon().pixmap(16, 16).toImage(), closedArrow);
    // A pinned high is not available here. Preview Auto; do not mutate the
    // actual model or effort while browsing or on Escape.
    auto *draftEffort = tool("NeverDHarnessModelEffort");
    QVERIFY(draftEffort && draftEffort->isVisible());
    QVERIFY(draftEffort->text().contains(automatic));
    QVERIFY(effort->text().contains(high));
    capture("model-preview");
    QTest::keyClick(field, Qt::Key_Escape);
    QTRY_VERIFY(!field->isVisible());
    QCOMPARE(button->text(), "family/private-revision");
    QCOMPARE(prompt->toPlainText(), draft);
    QVERIFY(effort->text().contains(high));
    panel->resize(664, 552);
    editModel();
    QVERIFY(field->isVisible());
    arrow->click();
    QTRY_COMPARE(model.Catalog.size(), 6);
    ModelServer::sendJson(model.Catalog.last(),
                          {{"data", QJsonArray{restricted}}});
    QTRY_VERIFY(refresh->isEnabled());
    filter->setText("preview");
    QCOMPARE(rows->count(), 1);
    QTest::mouseClick(rows->viewport(), Qt::LeftButton, {},
                      rows->visualItemRect(rows->item(0)).center());
    QCOMPARE(field->text(), "studio/preview-v17");
    // A canceled or failed refresh must not drop a staged ID's limits.
    arrow->click();
    QTRY_VERIFY(filter->isVisible());
    refresh->trigger();
    QTRY_COMPARE(model.Catalog.size(), 7);
    QTest::keyClick(filter, Qt::Key_Escape);
    QTRY_COMPARE(model.Catalog.last()->state(),
                 QAbstractSocket::UnconnectedState);
    QVERIFY(draftEffort->text().contains(automatic));
    arrow->click();
    QTRY_VERIFY(filter->isVisible());
    QVERIFY(refresh->isEnabled());
    refresh->trigger();
    QTRY_COMPARE(model.Catalog.size(), 8);
    ModelServer::sendJson(model.Catalog.last(), {{"error", "retry later"}});
    QTRY_VERIFY(refresh->isEnabled());
    QVERIFY(note->isVisible());
    QCOMPARE(rows->count(), 3);
    QTest::keyClick(filter, Qt::Key_Escape);
    QVERIFY(draftEffort->text().contains(automatic));
    draftEffort->click();
    auto *levels = draftEffort->findChild<QMenu *>();
    QTRY_VERIFY(levels && levels->isVisible());
    QCOMPARE(levels->windowHandle()->transientParent(), panel->windowHandle());
    captureChat(levels, prefix + "model-effort-menu");
    // Following the global medium setting resolves to Auto on this ID.
    // Never advertise a level that the runtime cannot send.
    QVERIFY(levels->actions().last()->text().contains(automatic));
    QAction *pickLow = nullptr;
    for (auto *choice : levels->actions()) {
      QVERIFY(!choice->data().isValid() ||
              choice->data().toString().isEmpty() ||
              choice->data().toString() == "low");
      if (choice->data().toString() == "low")
        pickLow = choice;
    }
    QVERIFY(pickLow);
    QTest::mouseClick(levels, Qt::LeftButton, {},
                      levels->actionGeometry(pickLow).center());
    QTRY_VERIFY(draftEffort->text().contains(low));
    QVERIFY(effort->text().contains(high));
    QCOMPARE(button->text(), "family/private-revision");
    capture("model-pair");
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_COMPARE(button->text(), "studio/preview-v17");
    QTRY_VERIFY(effort->text().contains(low));
    QCOMPARE(prompt->toPlainText(), draft);
    QVERIFY(model.Requests.isEmpty());
    clickChatAction(panel, "NeverDHarnessFloat");
    QTRY_VERIFY(!panel->isWindow());
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
  }

  void workbenchTaskCommands_data() { harnessComposerFitsTheWorkbench_data(); }

  void workbenchTaskCommands() {
    QFETCH(int, theme);
    QFETCH(QString, language);
    ScopedTestSettings settings("HarnessTasks");
    QVERIFY(settings.isValid());
    const auto home = useHarnessHome(settings.filePath("."));
    auto &palette = Theme::instance();
    const auto prior = palette.choice();
    const auto direction = qApp->layoutDirection();
    const auto restore = qScopeGuard([&] {
      qApp->setLayoutDirection(direction);
      palette.setChoice(prior);
      palette.apply();
    });
    QSettings().setValue("ui/language", language);
    qApp->setLayoutDirection(language == "ar" ? Qt::RightToLeft
                                              : Qt::LeftToRight);
    palette.setChoice(Theme::Choice(theme));
    palette.apply();
    ModelServer model;
    QVERIFY(model.Tcp.listen(QHostAddress::LocalHost));
    const QJsonObject profile{
        {"protocol", "responses"},
        {"model", "writer"},
        {"advisorModel", "reviewer"},
        {"url",
         QString("http://127.0.0.1:%1/responses").arg(model.Tcp.serverPort())},
        {"reasoningEffort", "medium"}};
    const QJsonObject config{{"version", 1},
                             {"projects", QJsonArray{}},
                             {"generateMemory", false},
                             {"mcpPath", QStringLiteral(TEST_MCP)},
                             {"model", profile}};
    QVERIFY(write(settings.filePath("config.json"), config));
    const auto binary = settings.filePath("notes.bin");
    QVERIFY(write(binary, QByteArray("notes")));
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect().adjusted(0, 0, 0, -32); },
        [](const auto &) {});
    window.resize(1024, 790);
    window.show();
    session.open(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 12000);
    session.pluginServices().setSelectionProvider([] {
      return QJsonObject{{"function_address", "0x11000"},
                         {"selection_text", "selection-must-stay-local"}};
    });
    session.pluginServices().refreshContext();
    ActionRegistry registry;
    AnalysisPlugins plugins(session, registry, nullptr,
                            QStringLiteral(TEST_HARNESS_UI), &host);
    auto *launcher =
        window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(panel && launcher);
    launcher->click();
    const auto capture = [panel](const QString &name) {
      captureChat(panel,
                  QString::fromLatin1(QTest::currentDataTag()) + "-" + name);
    };
    const auto button = [panel](const char *name) {
      return panel->findChild<QAbstractButton *>(QLatin1String(name));
    };
    auto *prompt = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    auto *choices = panel->findChild<QListWidget *>("NeverDHarnessChoices");
    auto *search = panel->findChild<QLineEdit *>("NeverDHarnessFilter");
    auto *fresh = button("NeverDHarnessNewChat");
    auto *task = panel->findChild<QWidget *>("NeverDHarnessTaskPage");
    auto *field = panel->findChild<QPlainTextEdit *>("NeverDHarnessTaskText");
    auto *tokens = panel->findChild<QLineEdit *>("NeverDHarnessGoalTokens");
    auto *rounds = panel->findChild<QLineEdit *>("NeverDHarnessGoalRounds");
    auto *models = panel->findChild<QComboBox *>("NeverDHarnessAdvisorModels");
    auto *submit = button("NeverDHarnessTaskSubmit");
    auto *send = button("NeverDHarnessSend");
    auto *close = button("NeverDHarnessTaskClose");
    auto *goal = button("NeverDHarnessGoalStatus");
    auto *pause = button("NeverDHarnessPauseGoal");
    QVERIFY(prompt && choices && fresh && search && task && field && rounds &&
            tokens && models && submit && send && close && goal && pause);
    QTRY_VERIFY_WITH_TIMEOUT(fresh->isEnabled(), 12000);
    prompt->setFocus();
    QTRY_VERIFY(prompt->hasFocus());
    const auto size = panel->size();
    // Empty history explains why rewind is unavailable. A disabled
    // command must never submit the slash text as a model question.
    for (const auto &command : {"/rewind", "/undo"}) {
      prompt->setPlainText(command);
      QTRY_COMPARE(choices->count(), 1);
      const auto *row = choices->item(0);
      QVERIFY(!(row->flags() & Qt::ItemIsEnabled));
      QVERIFY(!send->isEnabled());
      QVERIFY(
          row->data(Qt::AccessibleDescriptionRole).toString().contains('\n'));
      if (QByteArray(command) == "/rewind")
        capture("rewind-empty");
      QTest::keyClick(prompt, Qt::Key_Return);
      QCOMPARE(prompt->toPlainText(), command);
      QVERIFY(choices->isVisible());
    }
    const QString objective = "整理本周的会议笔记，按日期列出行动项。";
    prompt->setPlainText("/goal " + objective);
    QTRY_COMPARE(choices->count(), 1);
    QVERIFY(send->isEnabled());
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(task->isVisible());
    QVERIFY(field->hasFocus() && submit->isEnabled());
    QCOMPARE(field->toPlainText(), objective);
    QVERIFY(rounds->text().toInt() > 0);
    rounds->setText("0");
    QVERIFY(!submit->isEnabled());
    rounds->setText("4");
    tokens->setText("250000");
    QVERIFY(submit->isEnabled());
    auto *note = task->findChild<QLabel *>("NeverDHarnessTaskNote");
    auto *error = task->findChild<QLabel *>("NeverDHarnessTaskError");
    QVERIFY(note && error && note->isVisible() && !error->isVisible());
    QTRY_VERIFY(note->height() >= note->heightForWidth(note->width()));
    capture("goal");
    QTest::keyClick(field, Qt::Key_Escape);
    QTRY_VERIFY(prompt->hasFocus());
    QCOMPARE(panel->size(), size);
    QVERIFY(prompt->toPlainText().isEmpty());
    const QString draft = "draft-must-stay-local";
    prompt->setPlainText(draft);
    button("NeverDHarnessCommands")->click();
    QTRY_VERIFY(search->isVisible());
    const QString question = "这份计划还缺什么？";
    search->setText("/advisor " + question);
    QTRY_COMPARE(choices->count(), 1);
    QTest::keyClick(search, Qt::Key_Return);
    QTRY_VERIFY(task->isVisible());
    QCOMPARE(models->currentText(), "reviewer");
    QVERIFY(models->findText("writer") >= 0);
    QCOMPARE(field->toPlainText(), question);
    QVERIFY(submit->isEnabled());
    capture("advisor");
    QVERIFY(!QFileInfo::exists(settings.filePath("workbench")));
    QVERIFY(model.Requests.isEmpty() && model.Catalog.isEmpty());
    if (Theme::Choice(theme) != Theme::Choice::Dark) {
      close->click();
      QTRY_VERIFY(prompt->hasFocus());
      QCOMPARE(prompt->toPlainText(), draft);
      return;
    }

    // One independent question: no ambient context, draft, tools or turn.
    models->setEditText("reader");
    submit->click();
    QVERIFY(!submit->isEnabled());
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 1, 20000);
    const auto request = model.Requests.first();
    QCOMPARE(request["model"].toString(), "reader");
    QVERIFY(request["tools"].toArray().isEmpty());
    const auto body = QJsonDocument(request).toJson();
    QVERIFY(body.contains(question.toUtf8()));
    QVERIFY(!body.contains(draft.toUtf8()));
    QVERIFY(!body.contains("selection-must-stay-local"));
    const QString opinion = "给每个行动项补上负责人和截止日期。";
    model.respond(0, answer(opinion));
    QTRY_COMPARE_WITH_TIMEOUT(field->toPlainText(), opinion, 12000);
    QVERIFY(field->isReadOnly());
    capture("advisor-answer");
    submit->click();
    QCOMPARE(field->toPlainText(), question);
    QVERIFY(!field->isReadOnly());
    submit->click();
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 2, 12000);
    close->click();
    QTRY_VERIFY(prompt->hasFocus());
    QCOMPARE(prompt->toPlainText(), draft);
    QTRY_COMPARE(model.Sockets.at(1)->state(),
                 QAbstractSocket::UnconnectedState);
    QVERIFY(
        panel->findChildren<QWidget *>("NeverDHarnessUserMessage").isEmpty());

    prompt->setPlainText("/goal " + objective);
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(task->isVisible());
    rounds->setText("4");
    tokens->setText("250000");
    submit->click();
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 3, 20000);
    QCOMPARE(model.Requests.last()["model"].toString(), "writer");
    const auto firstRound = QJsonDocument(model.Requests.last()).toJson();
    QVERIFY(firstRound.contains(objective.toUtf8()));
    QVERIFY(!firstRound.contains(opinion.toUtf8()));
    QTRY_VERIFY(goal->isVisible() && goal->isEnabled() && task->isHidden());
    capture("goal-running");
    for (const auto &command : {"/rewind", "/advisor"}) {
      prompt->setPlainText(command);
      QTRY_COMPARE(choices->count(), 1);
      QVERIFY(!(choices->item(0)->flags() & Qt::ItemIsEnabled));
      QTest::keyClick(prompt, Qt::Key_Return);
      QCOMPARE(prompt->toPlainText(), command);
    }
    // Only the unqualified command can open a running, read-only goal.
    prompt->setPlainText("/goal replacement");
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(prompt->toPlainText(), "/goal replacement");
    prompt->setPlainText("/goal");
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(pause->isVisible());
    QVERIFY(!submit->isVisible() && field->isReadOnly());
    capture("goal-pause");
    pause->click();
    QTRY_VERIFY_WITH_TIMEOUT(fresh->isEnabled() && task->isHidden(), 12000);
    QCOMPARE(panel->size(), size);
    QVERIFY(goal->isVisible());
    goal->click();
    QTRY_VERIFY(submit->isVisible() && submit->isEnabled());
    QCOMPARE(field->toPlainText(), objective);
    QCOMPARE(tokens->text(), "250000");
    QCOMPARE(rounds->text(), "4");
    rounds->setText("1");
    QVERIFY(!submit->isEnabled());
    rounds->setText("4");
    const auto revision = objective + "标注负责人。";
    field->setPlainText(revision);
    button("NeverDHarnessNewGoal")->click();
    QVERIFY(field->toPlainText().isEmpty());
    button("NeverDHarnessResumeGoal")->click();
    QCOMPARE(field->toPlainText(), revision);
    capture("goal-resume");
    submit->click();
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 4, 20000);
    QVERIFY(QJsonDocument(model.Requests.last())
                .toJson()
                .contains(revision.toUtf8()));
    QTRY_VERIFY(goal->isVisible() && task->isHidden());
    button("NeverDHarnessSend")->click();
    QTRY_VERIFY_WITH_TIMEOUT(fresh->isEnabled(), 12000);
    QCOMPARE(model.Requests.size(), 4);
  }

  void workbenchPassageThreads_data() {
    harnessComposerFitsTheWorkbench_data();
  }

  void workbenchPassageThreads() {
    QFETCH(int, theme);
    QFETCH(QString, language);
    ScopedTestSettings settings("HarnessPassages");
    QVERIFY(settings.isValid());
    const auto home = useHarnessHome(settings.filePath("."));
    auto &palette = Theme::instance();
    const auto prior = palette.choice();
    const auto direction = qApp->layoutDirection();
    const auto restore = qScopeGuard([&] {
      qApp->setLayoutDirection(direction);
      palette.setChoice(prior);
      palette.apply();
    });
    QSettings().setValue("ui/language", language);
    qApp->setLayoutDirection(language == "ar" ? Qt::RightToLeft
                                              : Qt::LeftToRight);
    palette.setChoice(Theme::Choice(theme));
    palette.apply();
    ModelServer model;
    QVERIFY(model.Tcp.listen(QHostAddress::LocalHost));
    const QJsonObject profile{
        {"protocol", "responses"},
        {"model", "writer"},
        {"url",
         QString("http://127.0.0.1:%1/responses").arg(model.Tcp.serverPort())}};
    QVERIFY(write(settings.filePath("config.json"),
                  QJsonObject{{"version", 1},
                              {"projects", QJsonArray{}},
                              {"generateMemory", false},
                              {"mcpPath", QStringLiteral(TEST_MCP)},
                              {"model", profile}}));
    const auto binary = settings.filePath("notes.bin");
    QVERIFY(write(binary, QByteArray("notes")));
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect().adjusted(0, 0, 0, -32); },
        [](const auto &) {});
    window.resize(1024, 790);
    window.show();
    session.open(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 12000);
    session.pluginServices().setSelectionProvider([] {
      return QJsonObject{{"function_address", "0x11000"},
                         {"selection_text", "main-selection-only"}};
    });
    session.pluginServices().refreshContext();
    ActionRegistry registry;
    AnalysisPlugins plugins(session, registry, nullptr,
                            QStringLiteral(TEST_HARNESS_UI), &host);
    auto *launcher =
        window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(panel && launcher);
    launcher->click();
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    const auto button = [panel](const char *name) {
      return panel->findChild<QAbstractButton *>(QLatin1String(name));
    };
    auto *prompt = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    auto *composer = panel->findChild<QWidget *>("NeverDHarnessComposer");
    auto *shelf = panel->findChild<QWidget *>("NeverDHarnessPassage");
    auto *history = panel->findChild<QScrollArea *>("NeverDHarnessTranscript");
    auto *field =
        panel->findChild<QPlainTextEdit *>("NeverDHarnessPassagePrompt");
    auto *ask = button("NeverDHarnessAskSelection");
    auto *quote = button("NeverDHarnessQuoteSelection");
    auto *fresh = button("NeverDHarnessNewChat");
    QVERIFY(prompt && composer && shelf && history && field && ask && quote &&
            fresh);
    QTRY_VERIFY(fresh->isEnabled());
    prompt->setPlainText("main-question-only");
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 1, 20000);
    const QString phrase = "向下取整";
    model.respond(
        0,
        answer("最初，向下取整。\n\n" +
               QStringLiteral("A question about rounding.\n\n").repeated(18) +
               "第二次，**向下取整**。\n\n" +
               QStringLiteral("A different paragraph.\n\n").repeated(20)));
    QTRY_VERIFY(fresh->isEnabled());
    auto *reply = panel->findChild<QWidget *>("NeverDHarnessReply");
    QVERIFY(reply);
    auto *text = reply->findChild<QTextBrowser *>("NeverDHarnessMessageText");
    QVERIFY(text);
    QTRY_VERIFY(text->toPlainText().count(phrase) == 2);
    const auto occurrence =
        text->document()->find(phrase, text->document()->find(phrase));
    QVERIFY(!occurrence.isNull());
    const auto size = panel->size();
    const QString draft = "keep main draft";
    prompt->setPlainText(draft);
    auto cursor = prompt->textCursor();
    cursor.setPosition(5);
    cursor.setPosition(2, QTextCursor::KeepAnchor);
    prompt->setTextCursor(cursor);
    auto *bar = history->verticalScrollBar();
    QTRY_VERIFY(bar->maximum() > 0);
    bar->setValue(bar->maximum() / 2);
    text->setFocus();
    text->setTextCursor(occurrence);
    QTRY_VERIFY(quote->isVisible() && ask->isVisible());
    QVERIFY(!shelf->isVisible());
    captureChat(panel,
                QString::fromLatin1(QTest::currentDataTag()) + "-selection");
    quote->click();
    auto *jump = composer->findChild<QToolButton *>("NeverDHarnessJumpQuote");
    auto *remove =
        composer->findChild<QToolButton *>("NeverDHarnessRemoveQuote");
    QVERIFY(jump && remove);
    QTRY_VERIFY(jump->isVisible() && remove->isVisible());
    QCOMPARE(prompt->toPlainText(), draft);
    QCOMPARE(prompt->textCursor().anchor(), 5);
    QCOMPARE(prompt->textCursor().position(), 2);
    bar->setValue(0);
    jump->click();
    QTRY_VERIFY(!text->extraSelections().isEmpty());
    QCOMPARE(text->extraSelections().first().cursor.selectionStart(),
             occurrence.selectionStart());
    auto *back = button("NeverDHarnessBackToReading");
    QTRY_VERIFY(back && back->isVisible());
    back->click();
    QTRY_VERIFY(text->extraSelections().isEmpty());
    remove->click();
    QVERIFY(!jump->isVisible());
    bar->setValue(bar->maximum() / 2);
    const auto reading = bar->value();
    text->setFocus();
    text->setTextCursor(QTextCursor(text->document()));
    text->setTextCursor(occurrence);
    QTRY_VERIFY(ask->isVisible());
    ask->click();
    QTRY_VERIFY(shelf->isVisible() && field->hasFocus() &&
                !field->isReadOnly());
    QCOMPARE(shelf->window(), panel->window());
    QCOMPARE(panel->size(), size);
    auto *passages =
        shelf->findChild<QScrollArea *>("NeverDHarnessPassageHistory");
    auto *hint = shelf->findChild<QLabel *>("NeverDHarnessPassageHint");
    QVERIFY(passages && hint);
    // The introduction must start in view, even when the translation wraps.
    QTRY_VERIFY(hint->isVisible() && !hint->text().isEmpty());
    QTRY_COMPARE(passages->verticalScrollBar()->value(), 0);
    const QString followUp = "follow-up-only";
    field->setPlainText(followUp);
    captureChat(panel,
                QString::fromLatin1(QTest::currentDataTag()) + "-follow-up");
    QTest::keyClick(field, Qt::Key_Escape);
    QTRY_VERIFY(shelf->isHidden() && text->hasFocus());
    QTRY_VERIFY(qAbs(bar->value() - reading) <= 2);
    QCOMPARE(prompt->toPlainText(), draft);
    QCOMPARE(prompt->textCursor().position(), 2);
    const auto resume = [&] { return button("NeverDHarnessResumePassage"); };
    QTRY_VERIFY(resume() && resume()->isVisible());
    resume()->click();
    QTRY_COMPARE(field->toPlainText(), followUp);
    QCOMPARE(model.Requests.size(), 1);
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 2, 12000);
    const auto request = model.Requests.last();
    QVERIFY(request["tools"].toArray().isEmpty());
    const auto body = QJsonDocument(request).toJson();
    QVERIFY(body.contains(followUp.toUtf8()));
    QVERIFY(body.contains(phrase.toUtf8()));
    QVERIFY(!body.contains("main-question-only") &&
            !body.contains("main-selection-only"));
    QVERIFY(!body.contains("different paragraph") &&
            !body.contains(draft.toUtf8()));
    model.respond(1, answer("side-answer-only"));
    auto *share = button("NeverDHarnessSharePassage");
    QTRY_VERIFY(share && share->isVisible() && !field->isReadOnly());
    QCOMPARE(prompt->toPlainText(), draft);
    QCOMPARE(panel->findChildren<QWidget *>("NeverDHarnessUserMessage").size(),
             1);
    captureChat(panel, QString::fromLatin1(QTest::currentDataTag()) +
                           "-follow-up-answer");
    share->click();
    QTRY_VERIFY(prompt->hasFocus());
    QCOMPARE(prompt->toPlainText(), draft + "\n\n> side-answer-only\n\n");
    prompt->undo();
    QCOMPARE(prompt->toPlainText(), draft);
    // Opening a related chat is explicit. Reuse the single inline picker
    // and the usual draft switch, even for the empty original session ID.
    fresh->click();
    QTRY_VERIFY(fresh->isEnabled() && prompt->toPlainText().isEmpty());
    prompt->setPlainText("第二个问题");
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 3, 20000);
    model.respond(2, answer("Current conversation"));
    QTRY_VERIFY(fresh->isEnabled());
    auto *rows = panel->findChild<QListWidget *>("NeverDHarnessChoices");
    auto *search = panel->findChild<QLineEdit *>("NeverDHarnessFilter");
    QVERIFY(rows && search);
    prompt->setFocus();
    prompt->setPlainText("/related");
    QTRY_VERIFY(rows->isVisible() && rows->count() == 1);
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(search->isVisible() && rows->count() == 1);
    QCOMPARE(rows->window(), panel->window());
    QVERIFY(!rows->item(0)->toolTip().contains("main-selection-only"));
    captureChat(panel, QString::fromLatin1(QTest::currentDataTag()) +
                           "-related-chats");
    QTest::keyClick(search, Qt::Key_Return);
    QTRY_COMPARE(prompt->toPlainText(), draft);
    QTRY_VERIFY(bar->maximum() > 0 && bar->value() < bar->maximum() / 2);
    QCOMPARE(panel->size(), size);
    QCOMPARE(model.Requests.size(), 3);
  }

  void workbenchUpdatesFollowTheirTurn_data() {
    harnessComposerFitsTheWorkbench_data();
  }

  void workbenchUpdatesFollowTheirTurn() {
    QFETCH(int, theme);
    QFETCH(QString, language);
    ScopedTestSettings settings("HarnessUpdates");
    QVERIFY(settings.isValid());
    const bool savedSteer = Theme::Choice(theme) == Theme::Choice::Light;
    if (savedSteer)
      QSettings().setValue("guiPlugins/neverd.harness-ui/followUp", "steer");
    auto &palette = Theme::instance();
    const auto prior = palette.choice();
    const auto direction = qApp->layoutDirection();
    const auto home = useHarnessHome(settings.filePath("."));
    const auto restore = qScopeGuard([&] {
      qApp->setLayoutDirection(direction);
      palette.setChoice(prior);
      palette.apply();
    });
    QSettings().setValue("ui/language", language);
    qApp->setLayoutDirection(language == "ar" ? Qt::RightToLeft
                                              : Qt::LeftToRight);
    palette.setChoice(Theme::Choice(theme));
    palette.apply();
    ModelServer model;
    QVERIFY(model.Tcp.listen(QHostAddress::LocalHost));
    QJsonObject profile{
        {"protocol", "responses"},
        {"model", "local"},
        {"url",
         QString("http://127.0.0.1:%1/responses").arg(model.Tcp.serverPort())},
        {"reasoningEffort", "medium"},
        {"steerReplies", true}};
    const QJsonObject config{{"version", 1},
                             {"projects", QJsonArray{}},
                             {"generateMemory", false},
                             {"mcpPath", QStringLiteral(TEST_MCP)},
                             {"model", profile}};
    QVERIFY(write(settings.filePath("config.json"), config));
    const auto binary = settings.filePath("preview.bin");
    QVERIFY(write(binary, QByteArray("fixture")));
    Session session(QStringLiteral(TEST_WORKER));
    QWidget window;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect().adjusted(0, 0, 0, -32); },
        [](const auto &) {});
    window.resize(1024, 790);
    window.show();
    session.open(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    session.pluginServices().setSelectionProvider(
        [] { return QJsonObject{{"function_address", "0x11000"}}; });
    session.pluginServices().refreshContext();
    ActionRegistry registry;
    AnalysisPlugins plugins(session, registry, nullptr,
                            QStringLiteral(TEST_HARNESS_UI), &host);
    auto *launcher =
        window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(panel && launcher);
    launcher->click();
    const auto capture = [panel](const QString &name) {
      captureChat(panel,
                  QString::fromLatin1(QTest::currentDataTag()) + "-" + name);
    };
    const auto tool = [panel](const char *name) {
      return panel->findChild<QToolButton *>(QLatin1String(name));
    };
    auto *prompt = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    auto *queue = tool("NeverDHarnessQueue");
    auto *steer = tool("NeverDHarnessSteer");
    auto *fresh = tool("NeverDHarnessNewChat");
    QVERIFY(prompt && queue && steer && fresh);
    QTRY_VERIFY(fresh->isEnabled());
    // A wider, shorter view must not revert to the opening size when
    // the transcript, activity line, queue or update controls change.
    const QSize chosen(744, 602);
    panel->resize(chosen);
    // The original and the update can be identical. Editing the latter
    // must still address its own message, both on screen and on replay.
    const bool duplicate = Theme::Choice(theme) == Theme::Choice::Dark;
    const QString initial =
        duplicate ? "目前如何了？" : "整理一下这周的工作笔记。";
    const QString addition = duplicate ? initial : "按时间排列，只保留三条。";
    const QString revised = "按日期排序，保留前三条。";
    if (duplicate) {
      session.pluginServices().setSelectionProvider([] {
        return QJsonObject{{"function_address", "0x11000"},
                           {"selection_text", "original version selection"}};
      });
      session.pluginServices().refreshContext();
    }
    prompt->setPlainText(initial);
    QTest::keyClick(prompt, Qt::Key_Return);
    QVERIFY(prompt->toPlainText().isEmpty());
    QPointer<QWidget> question =
        panel->findChild<QWidget *>("NeverDHarnessUserMessage");
    QVERIFY(question && question->isVisible());
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 1, 12000);
    QVERIFY(question && question->isVisible());
    QCOMPARE(panel->findChildren<QWidget *>("NeverDHarnessUserMessage").size(),
             1);
    QCOMPARE(panel->size(), chosen);
    auto *status = panel->findChild<QLabel *>("NeverDHarnessStatus");
    QVERIFY(status);
    QTRY_VERIFY(status->isVisible());
    // A long unbroken activity name is not a window size constraint.
    const auto activity = status->text();
    status->setText(QString(160, 'x'));
    QCOMPARE(panel->sizeHint(), chosen);
    status->setText(activity);
    prompt->setPlainText(addition);
    QTRY_VERIFY(steer->isVisible() && steer->isEnabled());
    auto *enqueue = tool("NeverDHarnessEnqueue");
    QVERIFY(enqueue && enqueue->isVisible());
    const auto checkActions = [&](bool enterSteers) {
      // The strip's first layout may still be at its hidden, icon-only width.
      for (auto *action : {steer, enqueue}) {
        QTRY_COMPARE(action->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
        QTRY_VERIFY(action->width() >= action->sizeHint().width());
        QCOMPARE(action->text().contains(u'↵'),
                 (action == steer) == enterSteers);
      }
    };
    checkActions(savedSteer);
    capture(savedSteer ? "enter-steer" : "enter-queue");
    if (savedSteer) {
      // Images cannot steer. Temporarily mark the queue, without changing
      // the saved preference or sending anything.
      dropHarnessImage(prompt);
      QTRY_VERIFY(steer->isHidden() && enqueue->text().contains(u'↵'));
      auto *remove = tool("NeverDHarnessRemoveImage");
      QVERIFY(remove);
      remove->click();
      QTRY_VERIFY(steer->isVisible() && steer->text().contains(u'↵'));
    }
    if (Theme::Choice(theme) == Theme::Choice::Dark) {
      tool("NeverDHarnessMore")->click();
      auto *more = panel->findChild<QMenu *>("NeverDHarnessMoreMenu");
      QTRY_VERIFY(more && more->isVisible());
      auto *choices = more->findChild<QMenu *>("NeverDHarnessEnterMenu");
      QVERIFY(choices);
      auto *now = choices->findChild<QAction *>("NeverDHarnessEnter:steer");
      auto *later = choices->findChild<QAction *>("NeverDHarnessEnter:queue");
      QVERIFY(now && later && later->isChecked() && !now->isChecked());
      more->setActiveAction(choices->menuAction());
      QTest::keyClick(more, Qt::Key_Right);
      QTRY_VERIFY(choices->isVisible());
      choices->setActiveAction(now);
      captureChat(choices, "workbench-enter-choice");
      QTest::keyClick(choices, Qt::Key_Return);
      QTRY_VERIFY(!more->isVisible());
      QCOMPARE(
          QSettings().value("guiPlugins/neverd.harness-ui/followUp").toString(),
          QStringLiteral("steer"));
      checkActions(true);
      capture("enter-steer");
    }
    // Neither the shared shortcut nor the old workbench alias changes Enter.
    QTest::keyClick(prompt, Qt::Key_Return,
                    Qt::ControlModifier |
                        (savedSteer ? Qt::NoModifier : Qt::ShiftModifier));
    QTRY_VERIFY(queue->isVisible() && queue->isEnabled());
    QTRY_VERIFY(prompt->toPlainText().isEmpty());
    QCOMPARE(model.Requests.size(), 1);
    const QString draft = "下次再问。";
    prompt->setPlainText(draft);
    queue->click();
    auto *menu = queue->findChild<QMenu *>("NeverDHarnessQueueMenu");
    QTRY_VERIFY(menu && menu->isVisible());
    auto *move = menu->findChild<QAction *>("NeverDHarnessQueue:steer");
    QVERIFY(move && move->isEnabled());
    menu->close();
    move->trigger();
    QTRY_VERIFY(!queue->isVisible());
    QTRY_VERIFY(!prompt->isReadOnly());
    QCOMPARE(prompt->toPlainText(), draft);
    QTRY_VERIFY(model.Requests.size() >= 2);
    const auto update =
        QJsonDocument(model.Requests.at(1)["input"].toArray()).toJson();
    QVERIFY(update.contains(addition.toUtf8()));
    QVERIFY(!update.contains(draft.toUtf8()));
    QCOMPARE(update.count(initial.toUtf8()), duplicate ? 2 : 1);
    auto *reply = panel->findChild<QWidget *>("NeverDHarnessReply");
    QVERIFY(reply);
    auto *replySpeaker = reply->findChild<QLabel *>("NeverDHarnessSpeaker");
    QVERIFY(replySpeaker);
    QCOMPARE(replySpeaker->text(), QStringLiteral("NeverD"));
    QCOMPARE(panel->size(), chosen);
    capture("updated");
    model.respond(
        1, answer("1. 统一主题配色。\n2. 改进会话切换。\n3. 复核交互细节。"));
    QTRY_VERIFY(fresh->isEnabled());
    QVERIFY(!panel->findChild<QLabel *>("NeverDHarnessBrief"));
    QCOMPARE(prompt->toPlainText(), draft);
    // The live clock is visible but disabled until the final messages
    // frame arrives, which can be later than the idle state notification.
    auto *toggle = tool("NeverDHarnessTurnDetails");
    QTRY_VERIFY(toggle && toggle->isVisible() && toggle->isEnabled());
    QVERIFY(!toggle->accessibleName().isEmpty());
    // Exercise the in-composer route, not just Ctrl+Shift+P. The accepted
    // update is part of the turn; only the original question is a target.
    auto *passages = panel->findChild<QListWidget *>("NeverDHarnessChoices");
    auto *filter = panel->findChild<QLineEdit *>("NeverDHarnessFilter");
    QVERIFY(passages && filter);
    panel->window()->activateWindow();
    prompt->setFocus();
    QTRY_VERIFY(prompt->hasFocus() && !prompt->isReadOnly());
    prompt->selectAll();
    QTest::keyClick(prompt, Qt::Key_Slash);
    QCOMPARE(prompt->toPlainText(), QStringLiteral("/"));
    QTRY_VERIFY(passages->isVisible());
    capture("chat-commands");
    for (const auto *key : {"/goal", "/advisor", "/rewind"}) {
      bool visible = false;
      for (int i = 0; i < passages->count(); ++i) {
        auto *row = passages->item(i);
        if (row->data(Qt::AccessibleDescriptionRole).toString().contains(key)) {
          visible = (row->flags() & Qt::ItemIsEnabled) &&
                    passages->viewport()->rect().contains(
                        passages->visualItemRect(row).center());
          break;
        }
      }
      QVERIFY2(visible, key);
    }
    prompt->setPlainText("/rewind");
    QTRY_VERIFY(passages->isVisible() && passages->currentItem());
    QCOMPARE(passages->count(), 1);
    capture("rewind-command");
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(filter->isVisible() && passages->currentItem());
    QCOMPARE(passages->count(), 1);
    QCOMPARE(passages->currentItem()->text(), initial);
    QTest::keyClick(filter, Qt::Key_Escape);
    QVERIFY(prompt->toPlainText().isEmpty());
    // An opinion starts with just the question. Importing a reply is a
    // deliberate, undoable edit, not an implicit send or a clipboard swap.
    prompt->setPlainText("/advisor Check");
    QTest::keyClick(prompt, Qt::Key_Return);
    auto *latest = tool("NeverDHarnessAdvisorReply");
    auto *opinion = panel->findChild<QPlainTextEdit *>("NeverDHarnessTaskText");
    QVERIFY(latest && opinion);
    QTRY_VERIFY(latest->isVisible());
    QCOMPARE(opinion->toPlainText(), "Check");
    latest->click();
    QVERIFY(opinion->toPlainText().startsWith("Check\n\n1. 统一主题配色。"));
    capture("advisor-review");
    opinion->undo();
    QCOMPARE(opinion->toPlainText(), "Check");
    QTest::keyClick(opinion, Qt::Key_Escape);
    QTRY_VERIFY(prompt->hasFocus());
    QCOMPARE(model.Requests.size(), 2);
    prompt->setPlainText(draft);
    // A populated chat adds a navigation section to More and a Find
    // command to History. The two menus must agree about that action.
    auto *more = panel->findChild<QMenu *>("NeverDHarnessMoreMenu");
    auto *history = panel->findChild<QMenu *>("NeverDHarnessChatMenu");
    QVERIFY(more && history);
    tool("NeverDHarnessMore")->click();
    QTRY_VERIFY(more->isVisible());
    const auto *find = more->findChild<QAction *>("NeverDHarnessAction:find");
    QVERIFY(find && find->isEnabled());
    checkChatIcon(find->icon(), "RowIconSearch");
    const auto searchMark = find->icon().pixmap(16, 16).toImage();
    const auto prefix = QString::fromLatin1(QTest::currentDataTag());
    captureChat(more, prefix + "-reading-more");
    QTest::keyClick(more, Qt::Key_Escape);
    QTRY_VERIFY(!more->isVisible());
    tool("NeverDHarnessChats")->click();
    QTRY_VERIFY(history->isVisible());
    const auto *search = history->findChild<QAction *>("NeverDHarnessFindChat");
    QVERIFY(search);
    QCOMPARE(search->icon().pixmap(16, 16).toImage(), searchMark);
    captureChat(history, prefix + "-reading-history");
    QTest::keyClick(history, Qt::Key_Escape);
    QTRY_VERIFY(!history->isVisible());
    QCOMPARE(prompt->toPlainText(), draft);
    // The queue menu was a separate popup. Give the host keyboard focus
    // again before checking where Tab lands.
    auto *owner = toggle->window();
    owner->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(owner));
    toggle->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(toggle->hasFocus());
    capture("turn-focus");
    const auto chip = toggle->grab().toImage();
    const auto edge = chip.pixelColor(chip.width() / 2, 0);
    if (palette.highContrast()) {
      QCOMPARE(edge, palette.chrome("Focus"));
    } else {
      // The outline belongs between the paper and the secondary text,
      // not at the same strength as the label.
      const auto paper = palette.chrome(palette.dark() ? "Window" : "Base");
      const auto ink = palette.chrome("TabActiveText");
      const auto weight = (edge.lightnessF() - paper.lightnessF()) /
                          (ink.lightnessF() - paper.lightnessF());
      QVERIFY(weight >= 0.35 && weight <= 0.60);
    }
    QTest::mouseClick(toggle, Qt::LeftButton);
    auto *details = panel->findChild<QLabel *>("NeverDHarnessTurnStats");
    QTRY_VERIFY(details && details->isVisible());
    QVERIFY(details->text().contains("12") && details->text().contains("7"));
    // With no extra request there is no separate commentary usage row.
    QVERIFY2(details->text().count('\n') >= 2, qPrintable(details->text()));
    QTRY_VERIFY2(details->height() >= details->heightForWidth(details->width()),
                 qPrintable(details->text()));
    QCOMPARE(panel->findChildren<QWidget *>("NeverDHarnessReply").size(), 1);
    QCOMPARE(model.Requests.size(), 2);
    // Expanding details can bring up a vertical scroll bar. A user bubble
    // must not lose its trailing edge to the narrower viewport, also in RTL.
    auto *thread = panel->findChild<QScrollArea *>("NeverDHarnessTranscript");
    QVERIFY(thread);
    QTRY_VERIFY(thread->widget()->width() <= thread->viewport()->width());
    capture("turn");
    const int expandedHeight = reply->height();
    QTest::mouseClick(toggle, Qt::LeftButton);
    QTRY_VERIFY(details->isHidden());
    QTRY_VERIFY(reply->height() < expandedHeight);
    auto *text = reply->findChild<QTextBrowser *>("NeverDHarnessMessageText");
    QVERIFY(text);
    QTRY_VERIFY(text->pos().y() - toggle->geometry().bottom() < 14);
    QCOMPARE(panel->size(), chosen);
    capture("answered");
    // A saved update has its own pencil even though the bridge moves
    // its bubble before the reply. Escape and Save both return the draft.
    const auto users =
        panel->findChildren<QWidget *>("NeverDHarnessUserMessage");
    QCOMPARE(users.size(), 2);
    auto *correction = users[0] == question ? users[1] : users[0];
    auto *change =
        correction->findChild<QToolButton *>("NeverDHarnessEditMessage");
    QTRY_VERIFY(change && change->isVisible() && change->isEnabled());
    auto *copyUpdate =
        correction->findChild<QToolButton *>("NeverDHarnessCopyMessage");
    auto *reuseUpdate =
        correction->findChild<QToolButton *>("NeverDHarnessReuseMessage");
    QVERIFY(copyUpdate && reuseUpdate);
    QVERIFY(!change->accessibleName().isEmpty());
    const auto x = change->geometry().center().x();
    QVERIFY((copyUpdate->geometry().center().x() < x) !=
            (reuseUpdate->geometry().center().x() < x));
    QTest::mouseClick(change, Qt::LeftButton);
    QTRY_COMPARE(prompt->toPlainText(), addition);
    auto *save = tool("NeverDHarnessSaveEdit");
    auto *primary = panel->findChild<QPushButton *>("NeverDHarnessSend");
    auto *editing = panel->findChild<QLabel *>("NeverDHarnessEditing");
    QVERIFY(save && primary && editing);
    QTRY_VERIFY(save->isVisible() && save->isEnabled());
    QVERIFY(correction->property("editingSource").toBool());
    QVERIFY(!question->property("editingSource").toBool());
    QCOMPARE(primary->text(), reuseUpdate->accessibleName());
    QCOMPARE(editing->text(), primary->text());
    QVERIFY(!save->text().isEmpty() && save->text() != primary->text());
    prompt->setPlainText("  ");
    QVERIFY(!save->isEnabled() && !primary->isEnabled());
    prompt->setPlainText("取消修改。");
    QTest::keyClick(prompt, Qt::Key_Escape);
    QCOMPARE(prompt->toPlainText(), draft);
    QVERIFY(!correction->property("editingSource").toBool());
    change->click();
    QCOMPARE(prompt->toPlainText(), addition);
    QTest::keyClick(prompt, Qt::Key_Return, Qt::ShiftModifier);
    QVERIFY(prompt->toPlainText().size() > addition.size());
    QCOMPARE(model.Requests.size(), 2);
    prompt->setPlainText(revised);
    capture("edit-update");
    QVERIFY(save->isEnabled());
    QTest::keyClick(prompt, Qt::Key_Return, Qt::ControlModifier);
    QTRY_COMPARE(prompt->toPlainText(), draft);
    QTRY_COMPARE(correction->findChild<QTextBrowser *>()->toPlainText(),
                 revised);
    QVERIFY(!correction->property("editingSource").toBool());
    QVERIFY(question);
    QCOMPARE(question->findChild<QTextBrowser *>()->toPlainText(), initial);
    QCOMPARE(model.Requests.size(), 2);
    QCOMPARE(panel->size(), chosen);
    QVERIFY(thread->widget()->rect().contains(correction->geometry()));
    capture("edited-update");
    // The short body no longer determines the width: the localized
    // "You · Update · Edited" must fit as soon as Save returns.
    auto *speaker = correction->findChild<QLabel *>("NeverDHarnessSpeaker");
    QVERIFY(speaker && !speaker->text().isEmpty());
    const int singleLine =
        speaker->fontMetrics().horizontalAdvance(speaker->text());
    QTRY_VERIFY2(speaker->width() >= singleLine, qPrintable(speaker->text()));
    // Clamp the mounted panel while its host is applying its chosen size.
    const int maximum = panel->maximumWidth();
    panel->setMaximumWidth(panel->minimumWidth());
    QTRY_VERIFY(thread->widget()->width() <= thread->viewport()->width());
    QTRY_VERIFY(thread->widget()->rect().contains(correction->geometry()));
    QTRY_VERIFY(change->isVisible() && change->isEnabled());
    QTRY_VERIFY(
        speaker->width() >= singleLine ||
        (speaker->wordWrap() &&
         speaker->heightForWidth(speaker->width()) <= speaker->height()));
    capture("edited-update-narrow");
    QCOMPARE(panel->width(), panel->minimumWidth());
    QVERIFY(!speaker->geometry().intersects(copyUpdate->geometry()));
    reuseUpdate->click();
    QTRY_COMPARE(prompt->toPlainText(), revised);
    QTRY_VERIFY(save->isVisible() && save->width() >= save->sizeHint().width());
    QVERIFY(!editing->geometry().intersects(save->geometry()));
    capture("send-from-here-narrow");
    QTest::keyClick(prompt, Qt::Key_Escape);
    QCOMPARE(prompt->toPlainText(), draft);
    QCOMPARE(model.Requests.size(), 2);
    panel->setMaximumWidth(maximum);
    panel->resize(chosen);
    // Use the same quiet selection on the draft and the displayed prose.
    // High contrast retains the workbench's original foreground pair.
    const auto checkSelection = [&] {
      const auto colors = text->palette();
      QCOMPARE(prompt->palette().highlight().color(),
               colors.highlight().color());
      if (palette.highContrast()) {
        QCOMPARE(colors.highlight().color(), palette.chrome("Highlight"));
        QCOMPARE(colors.highlightedText().color(),
                 palette.chrome("HighlightedText"));
      } else {
        QVERIFY(colors.highlight().color() != palette.chrome("Highlight"));
        QCOMPARE(colors.highlightedText().color(),
                 palette.chrome("TabActiveText"));
      }
    };
    checkSelection();
    if (Theme::Choice(theme) == Theme::Choice::Dark) {
      const auto selection = text->document()->find("统一主题配色");
      QVERIFY(!selection.isNull());
      text->setTextCursor(selection);
      const auto ink = [&] {
        return text->textCursor().charFormat().foreground().color();
      };
      const auto original = ink();
      capture("reply-selected");
      palette.setChoice(Theme::Choice::Light);
      palette.apply();
      QTRY_VERIFY(ink().lightness() < original.lightness());
      QCOMPARE(text->textCursor().selectedText(), "统一主题配色");
      QCOMPARE(prompt->toPlainText(), draft);
      checkChatSurface(panel);
      checkSelection();
      capture("reply-switch");
      QCOMPARE(model.Requests.size(), 2);

      palette.setChoice(Theme::Choice::Dark);
      palette.apply();
      QTRY_COMPARE(ink(), original);
      text->setTextCursor(QTextCursor(text->document()));
      prompt->setPlainText("整理下周的笔记。");
      QTest::keyClick(prompt, Qt::Key_Return);
      QTRY_COMPARE(model.Requests.size(), 3);
      const auto next =
          QJsonDocument(model.Requests.at(2)["input"].toArray()).toJson();
      QCOMPARE(next.count(initial.toUtf8()), 1);
      QCOMPARE(next.count(revised.toUtf8()), 1);
      auto *stream = model.Sockets.at(2);
      stream->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                    "Connection: close\r\n\r\n"
                    "data: {\"type\":\"response.output_text.delta\","
                    "\"delta\":\"先整理待办事项。\"}\n\n");
      stream->flush();
      const auto displayed = [&](const QString &part) {
        for (auto *row :
             panel->findChildren<QTextBrowser *>("NeverDHarnessMessageText"))
          if (row->isVisible() && row->toPlainText().contains(part))
            return true;
        return false;
      };
      QTRY_VERIFY(displayed("先整理待办事项"));
      QCOMPARE(panel->size(), chosen);
      prompt->setFocus(Qt::OtherFocusReason);
      prompt->setPlainText("别查了");
      QTRY_VERIFY(steer->isVisible() && steer->isEnabled());
      pullChatIntoWindow(*panel);
      QCOMPARE(panel->focusWidget(), prompt);
      checkChatSurface(panel);
      QCOMPARE(prompt->toPlainText(), "别查了");
      capture("streaming");

      // The user's update appears before the CLI receipt. Only the
      // resumed model request can acknowledge it and finish the reply.
      QElapsedTimer timer;
      timer.start();
      QTest::keyClick(prompt, Qt::Key_Return);
      QVERIFY(prompt->toPlainText().isEmpty());
      QVERIFY(displayed("别查了"));
      if (!qEnvironmentVariableIsEmpty("NEVERD_HARNESS_UI_CAPTURES")) {
        qInfo() << "live input: compact staged ms" << timer.elapsed();
        capture("sending");
      }
      QTRY_COMPARE(model.Requests.size(), 4);
      QTRY_COMPARE(stream->state(), QAbstractSocket::UnconnectedState);
      const auto resumed =
          QJsonDocument(model.Requests.last()["input"].toArray()).toJson();
      QVERIFY(resumed.contains(QStringLiteral("整理下周的笔记").toUtf8()));
      QCOMPARE(resumed.count(QStringLiteral("别查了").toUtf8()), 1);
      QVERIFY(!resumed.contains(QStringLiteral("先整理待办事项").toUtf8()));
      QVERIFY(!fresh->isEnabled());
      const auto lastActivity = [&] {
        for (const auto *label :
             panel->findChildren<QLabel *>("NeverDHarnessExecutionLatest"))
          if (label->isVisible())
            return label->text();
        return QString{};
      };
      QTRY_COMPARE(lastActivity(), "已收到补充");
      capture("received");
      model.respond(3, answer("好的，已停止。"));
      QTRY_VERIFY(fresh->isEnabled() && status->isHidden());
      QTRY_VERIFY(displayed("好的，已停止。"));
      QCOMPARE(model.Requests.size(), 4);
      QVERIFY(displayed("别查了"));
      auto *send = panel->findChild<QPushButton *>("NeverDHarnessSend");
      QVERIFY(send && !send->isEnabled());
      QCOMPARE(panel->size(), chosen);
      capture("stopped");
      prompt->setPlainText("只列标题。");
      QTest::keyClick(prompt, Qt::Key_Return);
      QTRY_COMPARE(model.Requests.size(), 5);
      QCOMPARE(panel->size(), chosen);

      // At the minimum size, scroll a long draft rather than collapsing
      // the Stop button or enlarging the window during generation.
      panel->resize(panel->minimumSize());
      prompt->setPlainText(QString(500, 'x'));
      QTRY_VERIFY(steer->isVisible() && prompt->verticalScrollBar()->maximum());
      capture("short-streaming");
      QCOMPARE(send->size(), send->sizeHint());
      model.respond(4, answer("下周工作计划"));
      QTRY_VERIFY(displayed("下周工作计划") && fresh->isEnabled());
      QCOMPARE(panel->size(), panel->minimumSize());

      // Stop overtakes an update in the CLI while the local UI still
      // displays the old turn. Don't lose or replay the rejected draft.
      panel->resize(chosen);
      prompt->setPlainText("另起一份通知。");
      QTest::keyClick(prompt, Qt::Key_Return);
      QTRY_COMPARE(model.Requests.size(), 6);
      const QString unsent = "  未发送的草稿 🗒\n下一行。  ";
      prompt->setPlainText(unsent);
      auto cursor = prompt->textCursor();
      cursor.setPosition(5);
      cursor.setPosition(2, QTextCursor::KeepAnchor);
      prompt->setTextCursor(cursor);
      QTRY_VERIFY(steer->isVisible() && steer->isEnabled());
      send->click();
      steer->click();
      QVERIFY(displayed("未发送的草稿"));
      QTRY_VERIFY(!prompt->isReadOnly() && fresh->isEnabled());
      QCOMPARE(prompt->toPlainText(), unsent);
      QCOMPARE(prompt->textCursor().position(), 2);
      QCOMPARE(prompt->textCursor().anchor(), 5);
      QVERIFY(!displayed("未发送的草稿"));
      QTRY_COMPARE(model.Sockets.last()->state(),
                   QAbstractSocket::UnconnectedState);
      QCOMPARE(model.Requests.size(), 6);

      // Slash commands use the same direct stop, not another model turn.
      prompt->setPlainText("A short list.");
      QTest::keyClick(prompt, Qt::Key_Return);
      QTRY_COMPARE(model.Requests.size(), 7);
      QTRY_VERIFY(!prompt->isReadOnly());
      prompt->setPlainText("/stop");
      QTest::keyClick(prompt, Qt::Key_Return);
      QTRY_VERIFY(fresh->isEnabled());
      QTRY_COMPARE(model.Sockets.last()->state(),
                   QAbstractSocket::UnconnectedState);
      QVERIFY(prompt->toPlainText().isEmpty());
      QCOMPARE(model.Requests.size(), 7);

      // The old transcript may start with exactly the same question.
      // Its initial replay isn't an acknowledgement of a new send.
      auto &catalog = session.pluginServices().jobs().catalog();
      neverd::plugin::Diagnostic diagnostic;
      QPointer<QWidget> retiring(panel);
      QVERIFY(catalog.setEnabled("neverd.harness-ui", false, diagnostic));
      QTRY_VERIFY(!retiring && !catalog.retiring("neverd.harness-ui"));
      QVERIFY(write(settings.filePath("config.json"), QByteArray("invalid")));
      QVERIFY(catalog.setEnabled("neverd.harness-ui", true, diagnostic));
      auto *again =
          window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
      QVERIFY(again);
      again->click();
      auto *repeat = window.findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
      QVERIFY(repeat);
      repeat->setPlainText(initial);
      QTest::keyClick(repeat, Qt::Key_Return);
      QVERIFY(repeat->toPlainText().isEmpty());
      QTRY_VERIFY(!repeat->isReadOnly());
      QCOMPARE(repeat->toPlainText(), initial);
      QCOMPARE(model.Requests.size(), 7);

      // Preview does not require a working model. A preparation failure
      // disconnects the CLI; keep the edit for an explicit retry without
      // consuming the underlying draft or overwriting the old question.
      // Escape belongs to the focused chat, not the workbench. Let the
      // window system finish each focus handoff before typing again.
      const auto reopenChat = [&] {
        again->click();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        again->click();
        QTRY_VERIFY(repeat->hasFocus());
      };
      reopenChat();
      auto *restart = window.findChild<QToolButton *>("NeverDHarnessNewChat");
      QTRY_VERIFY(restart && restart->isEnabled());
      const auto oldQuestions =
          window.findChildren<QWidget *>("NeverDHarnessUserMessage");
      QVERIFY(oldQuestions.size() >= 2);
      auto *reuse = oldQuestions.first()->findChild<QToolButton *>(
          "NeverDHarnessReuseMessage");
      auto *resend = window.findChild<QPushButton *>("NeverDHarnessSend");
      QVERIFY(reuse && resend && reuse->isEnabled());
      repeat->setPlainText(unsent);
      reuse->click();
      QCOMPARE(repeat->toPlainText(), initial);
      const QString attempted = "  重新提问。  ";
      repeat->setPlainText(attempted);
      auto at = repeat->textCursor();
      at.setPosition(4);
      repeat->setTextCursor(at);
      resend->click();
      QVERIFY(repeat->isReadOnly());
      QTest::keyClick(repeat, Qt::Key_Escape);
      QTRY_VERIFY(!repeat->isReadOnly());
      QCOMPARE(repeat->toPlainText(), attempted);
      QCOMPARE(repeat->textCursor().position(), 4);
      QVERIFY(!resend->isEnabled());
      QCOMPARE(model.Requests.size(), 7);
      QCOMPARE(
          window.findChildren<QWidget *>("NeverDHarnessUserMessage").size(),
          oldQuestions.size());
      QVERIFY(write(settings.filePath("config.json"), config));
      QVERIFY(repeat->hasFocus());
      QTest::keyClick(repeat, Qt::Key_Escape);
      QCOMPARE(repeat->toPlainText(), unsent);
      // The disconnected process's edit keys are not valid in the new one.
      reopenChat();
      QTRY_VERIFY(restart->isEnabled());
      auto *current = window.findChild<QWidget *>("NeverDHarnessChat");
      QVERIFY(current);
      auto *context =
          current->findChild<QAbstractButton *>("NeverDHarnessIncludeContext");
      auto *images = current->findChild<QWidget *>("NeverDHarnessImages");
      QVERIFY(context && images);
      session.pluginServices().setSelectionProvider([] {
        return QJsonObject{{"function_address", "0x11000"},
                           {"selection_text", "not part of the new turn"}};
      });
      session.pluginServices().refreshContext();
      context->setChecked(true);
      dropHarnessImage(repeat);
      QTRY_VERIFY(images->isVisible());
      auto selectionInDraft = repeat->textCursor();
      selectionInDraft.setPosition(5);
      selectionInDraft.setPosition(2, QTextCursor::KeepAnchor);
      repeat->setTextCursor(selectionInDraft);
      const auto questions = [&] {
        return current->findChildren<QWidget *>("NeverDHarnessUserMessage");
      };
      QTRY_COMPARE(questions().size(), oldQuestions.size());
      auto *editFirst = questions().first()->findChild<QToolButton *>(
          "NeverDHarnessEditMessage");
      QVERIFY(editFirst && editFirst->isEnabled());
      editFirst->click();
      QCOMPARE(repeat->toPlainText(), initial);
      QVERIFY(!images->isVisible() && !context->isVisible());
      repeat->setPlainText(attempted);
      captureChat(current, "compact-send-from-here");
      QTest::keyClick(repeat, Qt::Key_Return);
      // No local echo at the end, no second submission while preparing.
      QCOMPARE(questions().size(), oldQuestions.size());
      QVERIFY(repeat->isReadOnly() && !resend->isEnabled());
      resend->click();
      QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 8, 12000);
      QTRY_COMPARE(repeat->toPlainText(), unsent);
      QCOMPARE(repeat->textCursor().anchor(), 5);
      QCOMPARE(repeat->textCursor().position(), 2);
      QVERIFY(images->isVisible() && context->isChecked());
      QCOMPARE(questions().size(), 1);
      auto *updatedText = questions().first()->findChild<QTextBrowser *>();
      QVERIFY(updatedText &&
              updatedText->toPlainText().contains(attempted.trimmed()));
      const auto request =
          QJsonDocument(model.Requests.at(7)["input"].toArray()).toJson();
      QCOMPARE(request.count(attempted.toUtf8()), 1);
      QVERIFY(request.contains("original version selection"));
      QVERIFY(!request.contains(initial.toUtf8()));
      QVERIFY(!request.contains(revised.toUtf8()));
      QVERIFY(!request.contains("A short list."));
      QVERIFY(!request.contains("未发送的草稿"));
      QVERIFY(!request.contains("not part of the new turn"));
      QVERIFY(!request.contains("input_image"));
      model.respond(7, answer("这是最新回复。"));
      QTRY_VERIFY(restart->isEnabled());
      const auto previous = [&] {
        return current->findChild<QToolButton *>("NeverDHarnessPreviousAnswer");
      };
      const auto following = [&] {
        return current->findChild<QToolButton *>("NeverDHarnessNextAnswer");
      };
      const auto version = [&] {
        auto *label =
            current->findChild<QLabel *>("NeverDHarnessAnswerVersion");
        return label && label->isVisible() ? label->text() : QString{};
      };
      QTRY_COMPARE(version(), "2 / 2");
      QTRY_VERIFY(previous() && previous()->isVisible() &&
                  previous()->isEnabled());
      QVERIFY(following() && !following()->isEnabled());
      captureChat(current, "compact-answer-2");
      previous()->click();
      QVERIFY(!previous()->isEnabled());
      QTRY_COMPARE(questions().size(), oldQuestions.size());
      // Restoring a turn with updates inserts new bubbles. The layout
      // shows them on the next event, after the command receipt.
      QTRY_COMPARE(version(), "1 / 2");
      QTRY_VERIFY(following() && following()->isVisible() &&
                  following()->isEnabled());
      QCOMPARE(questions().first()->findChild<QTextBrowser *>()->toPlainText(),
               initial);
      QCOMPARE(questions().last()->findChild<QTextBrowser *>()->toPlainText(),
               "A short list.");
      QVERIFY(previous() && !previous()->isEnabled());
      auto *transcript =
          current->findChild<QScrollArea *>("NeverDHarnessTranscript");
      QVERIFY(transcript);
      QTRY_VERIFY(transcript->viewport()->rect().contains(following()->mapTo(
          transcript->viewport(), following()->rect().center())));
      captureChat(current, "compact-answer-1");
      following()->click();
      QTRY_COMPARE(questions().size(), 1);
      QTRY_COMPARE(version(), "2 / 2");
      QTRY_VERIFY(previous() && previous()->isVisible() &&
                  previous()->isEnabled());
      auto *review = questions().first()->findChild<QToolButton *>(
          "NeverDHarnessEditMessage");
      QVERIFY(review && review->isEnabled());
      review->click();
      QCOMPARE(repeat->toPlainText(), attempted);
      QTest::keyClick(repeat, Qt::Key_Escape);
      QCOMPARE(repeat->toPlainText(), unsent);
      QCOMPARE(repeat->textCursor().anchor(), 5);
      QCOMPARE(repeat->textCursor().position(), 2);
      QVERIFY(images->isVisible() && context->isChecked());
      QCOMPARE(model.Requests.size(), 8);

      // Repeat from the received update, not from its parent question.
      // The old answer and following turns stay in version 1 only.
      previous()->click();
      QTRY_COMPARE(version(), "1 / 2");
      QTRY_VERIFY(restart->isEnabled());
      const auto restored = questions();
      QCOMPARE(restored.size(), oldQuestions.size());
      auto *priorUpdate = restored.at(1);
      QCOMPARE(priorUpdate->findChild<QTextBrowser *>()->toPlainText(),
               revised);
      auto *updateAgain =
          priorUpdate->findChild<QToolButton *>("NeverDHarnessReuseMessage");
      QVERIFY(updateAgain && updateAgain->isEnabled());
      updateAgain->click();
      QCOMPARE(repeat->toPlainText(), revised);
      const QString follow = "只看还没有完成的工作。";
      repeat->setPlainText(follow);
      QCOMPARE(model.Requests.size(), 8);
      resend->click();
      QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 9, 12000);
      QTRY_COMPARE(repeat->toPlainText(), unsent);
      const auto changed =
          QJsonDocument(model.Requests.at(8)["input"].toArray()).toJson();
      QCOMPARE(changed.count(initial.toUtf8()), 1);
      QCOMPARE(changed.count(follow.toUtf8()), 1);
      QVERIFY(!changed.contains(revised.toUtf8()));
      QVERIFY(!changed.contains("统一主题配色"));
      QVERIFY(!changed.contains("A short list."));
      QVERIFY(!changed.contains("input_image"));
      model.respond(8, answer("只剩最后一项。"));
      QTRY_COMPARE(version(), "3 / 3");
      QTRY_VERIFY(previous() && previous()->isEnabled());
      captureChat(current, "compact-answer-3");
      previous()->click();
      QTRY_COMPARE(version(), "2 / 3");
      QTRY_VERIFY(previous() && previous()->isEnabled());
      previous()->click();
      QTRY_COMPARE(version(), "1 / 3");
      QTRY_VERIFY(restart->isEnabled());
      QCOMPARE(questions().size(), oldQuestions.size());
      QCOMPARE(questions().at(1)->findChild<QTextBrowser *>()->toPlainText(),
               revised);
      QCOMPARE(repeat->toPlainText(), unsent);
      QCOMPARE(repeat->textCursor().anchor(), 5);
      QCOMPARE(repeat->textCursor().position(), 2);
      QVERIFY(images->isVisible() && context->isChecked());
      QCOMPARE(model.Requests.size(), 9);

      // The restored image can be sent on its own. The empty caption
      // must not hide either entry point for adding one to that turn.
      repeat->clear();
      QTRY_VERIFY(resend->isEnabled());
      resend->click();
      QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 10, 12000);
      model.respond(9, answer("收到图片。"));
      QTRY_VERIFY(restart->isEnabled());
      QTRY_COMPARE(questions().size(), oldQuestions.size() + 1);
      auto *photo = questions().last();
      auto *caption =
          photo->findChild<QToolButton *>("NeverDHarnessEditMessage");
      auto *fromPhoto =
          photo->findChild<QToolButton *>("NeverDHarnessReuseMessage");
      QTRY_VERIFY(caption && caption->isVisible() && caption->isEnabled());
      QVERIFY(fromPhoto && fromPhoto->isVisible() && fromPhoto->isEnabled());
      repeat->setPlainText(unsent);
      caption->click();
      QVERIFY(repeat->toPlainText().isEmpty() && !resend->isEnabled());
      repeat->setPlainText("描述这张图片。");
      // The reader can scroll elsewhere while editing. On an accepted
      // resend show the replacement, not an unrelated earlier version.
      auto *scroll = transcript->verticalScrollBar();
      QTRY_VERIFY(scroll->maximum() > 0);
      scroll->setValue(0);
      QTest::keyClick(repeat, Qt::Key_Return);
      QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 11, 12000);
      const auto captioned =
          QJsonDocument(model.Requests.at(10)["input"].toArray()).toJson();
      QCOMPARE(captioned.count("input_image"), 1);
      QVERIFY(captioned.contains("描述这张图片。"));
      QVERIFY(!captioned.contains("收到图片。"));
      model.respond(10, answer("一块青色。"));
      QTRY_VERIFY(restart->isEnabled());
      QTRY_COMPARE(repeat->toPlainText(), unsent);
      QCOMPARE(questions().size(), oldQuestions.size() + 1);
      QTRY_COMPARE(scroll->value(), scroll->maximum());
      captureChat(current, "compact-caption");
    }
  }

#ifdef TEST_DOCUMENT_WORKER
  void documentChatPreviewsAndRevealsTheSelectedLine_data() {
    using namespace neverd::gui::test;
    QTest::addColumn<QString>("name");
    QTest::addColumn<QByteArray>("input");
    QTest::addColumn<QJsonObject>("target");
    QTest::addColumn<QString>("line");
    QTest::newRow("web")
        << QString("tiles.js")
        << QByteArray(
               "function tiles(n) {\n  return n * 5; // <b>& 中文\r\n}\n") +
               QByteArray("// return n * 5; in\u00a0another example\n") +
               QByteArray("// return n * 5; in another example\n").repeated(17)
        << QJsonObject{{"function", 0}} << QString("return n * 5;");
    QTest::newRow("web-module")
        << QString("pricing.js")
        << QByteArray(
               "// Price\nexport function total(n) {\n  return n * 2;\n}\n")
        << QJsonObject{{"function", 1}} << QString("return n * 2;");
    QTest::newRow("lua") << QString("closures.luac")
                         << fixture("lua/fixtures/dumps", "5.4.8/capture/debug")
                         << QJsonObject{{"function", 0}}
                         << QString("r0_0 = function(");
    QTest::newRow("java") << QString("gallery.jar")
                          << fixture("jvm/fixtures/jars", "multi")
                          << QJsonObject{{"component", 3}, {"function", 0}}
                          << QString("super();");
    QTest::newRow("java-instructions")
        << QString("gallery.jar") << fixture("jvm/fixtures/jars", "multi")
        << QJsonObject{{"component", 3},
                       {"function", 0},
                       {"view", "instructions"}}
        << QString("invokespecial");
    QTest::newRow("python")
        << QString("example.pyz")
        << fixture("python/fixtures/artifacts", "members.pyz")
        << QJsonObject{{"component", 1}, {"function", 0}}
        << QString("return ((first)");
    QTest::newRow("wasm") << QString("calculator.wasm") << calculatorWasm()
                          << QJsonObject{{"function", 1}} << QString("return");
    QFile dll(QStringLiteral(TEST_MANIFESTS "/Inputs/cil/Methods.dll"));
    QVERIFY(dll.open(QIODevice::ReadOnly));
    QTest::newRow("cil") << QString("Methods.dll") << dll.readAll()
                         << QJsonObject{{"function", 0x0600000F}}
                         << QString("return");
  }

  void documentChatPreviewsAndRevealsTheSelectedLine() {
    QFETCH(QString, name);
    QFETCH(QByteArray, input);
    QFETCH(QJsonObject, target);
    QFETCH(QString, line);
    QVERIFY(!input.isEmpty());
    ScopedTestSettings settings("HarnessDocument");
    QVERIFY(settings.isValid());
    const auto home = useHarnessHome(settings.filePath("."));
    QSettings().setValue(settings::OpenInNewInstance, false);
    Theme::instance().apply();
    prepareWorkbench();
    ModelServer model;
    QVERIFY(model.Tcp.listen(QHostAddress::LocalHost));
    const QJsonObject profile{
        {"protocol", "responses"},
        {"model", "mock"},
        {"url",
         QString("http://127.0.0.1:%1/responses").arg(model.Tcp.serverPort())},
        {"timeoutSeconds", 8}};
    const QJsonObject config{{"version", 1},
                             {"projects", QJsonArray {}},
                             {"sharing", false},
                             {"generateMemory", false},
                             { "model",
                               profile }};
    QVERIFY(write(settings.filePath("config.json"), config));
    const auto path = settings.filePath(name);
    QVERIFY(write(path, input));
    Session session(QStringLiteral(TEST_DOCUMENT_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker, QStringLiteral(TEST_HARNESS_UI));
    window.setLayoutPath(settings.filePath("layout.json"));
    window.resize(1420, 960);
    window.initializeLayout();
    window.show();
    window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<BytecodeView *>(), 10000);
    auto *source = window.findChild<BytecodeView *>()->code()->text();
    const bool module = name == "pricing.js";
    if (module) {
      auto *sections = window.findChild<QComboBox *>("bytecodeMethod");
      QVERIFY(sections);
      if (sections->count() == 1)
        QSKIP("Optional Web parser is not available");
      QCOMPARE(sections->currentIndex(), 1);
    }
    // Opening a multi-stage reader may retire the initial plugin binding.
    // Do not hold a hidden launcher across deferred widget destruction.
    const auto launcher = [&] {
      return window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    };
    QTRY_VERIFY(launcher() && launcher()->isVisible());
    launcher()->click();
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(panel);
    QTRY_VERIFY(panel->isVisible());
    auto *prompt = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    auto *send = panel->findChild<QPushButton *>("NeverDHarnessSend");
    auto *chip =
        panel->findChild<QAbstractButton *>("NeverDHarnessIncludeContext");
    QVERIFY(prompt && send && chip);
    if (module) {
      QTRY_VERIFY(chip->text().contains("total · L2"));
      QCOMPARE(chip->text().count(" · L"), 1);
    }
    const bool instructions = target["view"] == "instructions";
    if (!instructions)
      target["view"] = "source";
    prompt->setPlainText("Find the matching rows, then read the second line.");
    QTRY_VERIFY(send->isEnabled());
    send->click();
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 1, 10000);
    model.respond(0, call("inspect_binary_overview", "info"));
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 2, 10000);
    QJsonObject search{{"part", "matches"},
                       {"view", target["view"]},
                       { "filter",
                         line }};
    if (target.contains("component"))
      search["component"] = target["component"];
    if (name == "tiles.js")
      search["limit"] = 12;
    model.respond(1, call("list_script_code", "matches", search));
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 3, 10000);
    const auto found = outputFor(model.Requests.last(), "matches");
    const auto matches = found.value("evidence_id").toString();
    QVERIFY2(!matches.isEmpty(), QJsonDocument(found).toJson().constData());
    target["offset"] = 1;
    target["limit"] = 1;
    model.respond(2, call("read_script_code", "body", target));
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 4, 10000);
    const auto page = outputFor(model.Requests.last(), "body");
    const auto id = page.value("evidence_id").toString();
    QVERIFY2(!id.isEmpty(), QJsonDocument(page).toJson().constData());
    const auto link = QStringLiteral("nd-evidence://") + id;
    const auto resultsLink = QStringLiteral("nd-evidence://") + matches;
    const QJsonObject finding{{"claim", "Read the second line"},
                              { "evidence_ids",
                                QJsonArray {
                                  matches,
                                  id
                                } }};
    const QJsonObject result{{"answer", "Matches [1](" + resultsLink +
                                            ") and the second line [2](" +
                                            link + ")."},
                             {"findings",
                              QJsonArray {
                                finding
                              }},
                             { "unresolved",
                               QJsonArray {} }};
    model.respond(3, call("submit_result", "done", {{ "result", result }}));
    const auto replyText = [&]() -> QTextBrowser * {
      auto *reply = panel->findChild<QWidget *>("NeverDHarnessReply");
      return reply
                 ? reply->findChild<QTextBrowser *>("NeverDHarnessMessageText")
                 : nullptr;
    };
    QTRY_VERIFY(replyText() &&
                replyText()->toPlainText().contains("second line"));
    auto *reply = replyText();
    prompt->setPlainText("Keep this draft");
    const auto click = [&](const QString &number, const QString &url) {
      const auto citation = reply->document()->find(number);
      QVERIFY(citation.hasSelection());
      auto left = citation;
      left.setPosition(citation.selectionStart());
      const auto point = (reply->cursorRect(left).center() +
                          reply->cursorRect(citation).center()) /
                         2;
      QTRY_COMPARE(reply->anchorAt(point), url);
      QTest::mouseClick(reply->viewport(), Qt::LeftButton, {}, point);
    };
    auto *preview =
        panel->findChild<QPlainTextEdit *>("NeverDHarnessEvidenceText");
    auto *open = panel->findChild<QToolButton *>("NeverDHarnessOpenEvidence");
    auto *copy = panel->findChild<QToolButton *>("NeverDHarnessCopyEvidence");
    auto *previewFind =
        panel->findChild<QToolButton *>("NeverDHarnessFindEvidence");
    auto *title = panel->findChild<QLabel *>("NeverDHarnessEvidenceTitle");
    QVERIFY(preview && open && copy && previewFind && title);
    const auto original = panel->size();
    const auto chipBefore = chip->text();
    const auto checkShelf = [&] {
      QVERIFY(previewFind->isVisible() && !previewFind->icon().isNull());
      QCOMPARE(previewFind->accessibleName(), "Find in preview");
      QVERIFY(!previewFind->geometry().intersects(copy->geometry()));
      QVERIFY(!title->geometry().intersects(previewFind->geometry()));
      // A full accessible name doesn't mean the label has room to paint it.
      // Check the first visible layout, before another turn or theme change.
      const auto metrics = title->fontMetrics();
      const int width = metrics.horizontalAdvance(title->text());
      QVERIFY2(width <= title->contentsRect().width() + 1,
               qPrintable(QString("%1 needs %2 px, got %3")
                              .arg(title->text())
                              .arg(width)
                              .arg(title->contentsRect().width())));
      if (title->text() != title->accessibleName()) {
        QVERIFY(!title->text().isEmpty());
        QVERIFY(title->text().contains(u'…') ||
                title->accessibleName().endsWith(title->text()));
        QVERIFY(!title->toolTip().isEmpty());
      }
      QVERIFY(!preview->horizontalScrollBar()->isVisible());
    };
    click("1", resultsLink);
    QTRY_VERIFY(preview->isVisible());
    QVERIFY(preview->isReadOnly() && copy->isVisible() && !open->isVisible());
    const auto results = preview->document()->toRawText().replace(
        QChar::ParagraphSeparator, u'\n');
    QVERIFY2(results.contains(line), qPrintable(results));
    QVERIFY(!results.contains("\"rows\"") && !results.contains("\"columns\""));
    const QString row = instructions ? "VM row 2" : module ? "L3" : "L2";
    QVERIFY2(results.contains(row), qPrintable(results));
    if (name == "gallery.jar")
      QVERIFY(results.contains("Sample.class"));
    QVERIFY(title->accessibleName().contains(
        instructions ? "Instruction matches" : "Source matches"));
    if (name == "tiles.js") {
      QVERIFY(title->accessibleName().contains("1–12 / 19"));
      QVERIFY(!results.contains("1–12 / 19"));
    } else if (module) {
      QVERIFY(!title->accessibleName().contains(" / "));
    }
    QCOMPARE(source->cursorLine(), 0);
    QCOMPARE(chip->text(), chipBefore);
    QCOMPARE(panel->size(), original);
    checkShelf();
    captureChat(panel, QString("matches-") + QTest::currentDataTag());
    if (QGuiApplication::platformName() == "offscreen") {
      copy->click();
      QCOMPARE(QGuiApplication::clipboard()->text(), results);
      preview->setFocus();
      QTRY_VERIFY(preview->hasFocus());
      preview->setTextCursor(preview->document()->find(line));
      QCOMPARE(copy->accessibleName(), "Copy selection");
      QTest::keySequence(preview, QKeySequence::Copy);
      QCOMPARE(QGuiApplication::clipboard()->text(), line);
    }
    if (name == "tiles.js") {
      // A long page stays inside the shelf. Preserve the literal text,
      // selected passage and the unsent draft across live theme changes.
      QVERIFY(results.contains("  return n * 5; // <b>& 中文"));
      // A mounted card otherwise returns to its chosen size on relayout.
      const auto maximum = panel->maximumSize();
      const auto narrow = QSize(panel->minimumWidth(), 480)
                              .expandedTo(panel->minimumSize())
                              .boundedTo(maximum);
      const auto restoreSize = qScopeGuard([&] {
        panel->setMaximumSize(maximum);
        panel->resize(original);
      });
      panel->setMaximumSize(narrow);
      panel->resize(narrow);
      QCOMPARE(panel->size(), narrow);
      QTRY_VERIFY(preview->verticalScrollBar()->maximum() > 0);
      preview->setTextCursor(preview->document()->find(line));
      auto &palette = Theme::instance();
      const auto prior = palette.choice();
      const auto restore = qScopeGuard([&] {
        palette.setChoice(prior);
        palette.apply();
      });
      using Choice = Theme::Choice;
      const auto choices = {Choice::Dark, Choice::Light,
                            Choice::HighContrastDark, Choice::HighContrastLight,
                            Choice::System};
      for (auto choice : choices) {
        palette.setChoice(choice);
        palette.apply();
        QCoreApplication::processEvents();
        QCOMPARE(panel->size(), narrow);
        QCOMPARE(preview->textCursor().selectedText(), line);
        QVERIFY(!open->isVisible() && copy->isVisible());
        // Omit the redundant evidence prefix before cutting the match type.
        const auto scope = QStringLiteral("Source matches · 1–12 / 19");
        if (title->fontMetrics().horizontalAdvance(scope) <=
            title->contentsRect().width())
          QVERIFY2(title->text().endsWith(scope), qPrintable(title->text()));
        QVERIFY(title->accessibleName().startsWith("Evidence 1"));
        QCOMPARE(prompt->toPlainText(), "Keep this draft");
        checkShelf();
        captureChat(panel, QString("narrow-matches-%1").arg(int(choice)));
      }
      // A focused shelf searches its saved text, not the conversation or
      // the omitted seven hits. Leave the chat's current match in place.
      auto *chatFind = panel->findChild<QLineEdit *>("NeverDHarnessFind");
      auto *history =
          panel->findChild<QScrollArea *>("NeverDHarnessTranscript");
      QVERIFY(chatFind && history);
      prompt->setFocus();
      QTRY_VERIFY(prompt->hasFocus());
      QTest::keySequence(prompt, QKeySequence::Find);
      QTRY_VERIFY(chatFind->hasFocus());
      chatFind->setText("second line");
      QTest::keySequence(chatFind, QKeySequence("Ctrl+G"));
      QTRY_COMPARE(reply->textCursor().selectedText(), "second line");
      const auto chatMatch = chatFind->accessibleDescription();
      preview->setFocus();
      QTRY_VERIFY(preview->hasFocus());
      const auto first = preview->document()->find(line);
      const auto second = preview->document()->find(line, first);
      QVERIFY(second.hasSelection());
      preview->setTextCursor(second);
      QCoreApplication::processEvents();
      const auto reading = history->verticalScrollBar()->value();
      QTest::keySequence(preview, QKeySequence::Find);
      auto *find = panel->findChild<QLineEdit *>("NeverDHarnessEvidenceFind");
      auto *count =
          panel->findChild<QLabel *>("NeverDHarnessEvidenceFindCount");
      QVERIFY(find && count);
      QTRY_VERIFY(find->hasFocus());
      QCOMPARE(find->text(), line);
      QCOMPARE(find->accessibleDescription(), "2 / 12");
      QTest::keyClick(find, Qt::Key_Return, Qt::ShiftModifier);
      QCOMPARE(preview->textCursor().selectionStart(), first.selectionStart());
      QTest::keySequence(find, QKeySequence("Ctrl+Shift+G"));
      QCOMPARE(find->accessibleDescription(), "12 / 12");
      QTRY_VERIFY(preview->verticalScrollBar()->value() > 0);
      for (auto choice : choices) {
        palette.setChoice(choice);
        palette.apply();
        QCoreApplication::processEvents();
        QCOMPARE(panel->size(), narrow);
        QVERIFY(find->hasFocus() && !open->isVisible() &&
                !previewFind->isVisible());
        QVERIFY(count->isVisible() &&
                count->width() >= count->sizeHint().width());
        QVERIFY(!find->geometry().intersects(count->geometry()));
        QCOMPARE(find->accessibleDescription(), "12 / 12");
        QCOMPARE(preview->textCursor().selectedText(), line);
        QCOMPARE(chatFind->text(), "second line");
        captureChat(panel, QString("narrow-preview-find-%1").arg(int(choice)));
      }
      QTest::keyClick(find, Qt::Key_Return);
      QCOMPARE(find->accessibleDescription(), "1 / 12");
      find->setText("second line");
      QCOMPARE(find->accessibleDescription(), "No matches");
      QVERIFY(!preview->textCursor().hasSelection());
      // Pasting or selecting the literal NBSP must not match the ten
      // otherwise identical excerpts with an ordinary space.
      const auto phrase = QStringLiteral("in\u00a0another");
      find->setText(phrase);
      QCOMPARE(find->accessibleDescription(), "1 / 1");
      QCOMPARE(preview->textCursor().selectedText(), phrase);
      QTest::keyClick(find, Qt::Key_Escape);
      QTRY_VERIFY(preview->hasFocus());
      // Clicking Find should also work while the composer owns focus. It
      // searches just the evidence, never the transcript or draft.
      prompt->setFocus();
      QTRY_VERIFY(prompt->hasFocus());
      QTest::mouseClick(previewFind, Qt::LeftButton);
      QTRY_VERIFY(find->hasFocus());
      QCOMPARE(find->text(), phrase);
      QCOMPARE(find->accessibleDescription(), "1 / 1");
      find->setText("RETURN N * 5;");
      QCOMPARE(preview->textCursor().selectedText(), line);
      QTest::keyClick(find, Qt::Key_Escape);
      QTRY_VERIFY(!find->isVisible() && preview->hasFocus());
      QVERIFY(title->isVisible() && !open->isVisible());
      checkShelf();
      QCOMPARE(preview->textCursor().selectedText(), line);
      QCOMPARE(chatFind->text(), "second line");
      QCOMPARE(chatFind->accessibleDescription(), chatMatch);
      QCOMPARE(reply->textCursor().selectedText(), "second line");
      QCOMPARE(history->verticalScrollBar()->value(), reading);
      QCOMPARE(prompt->toPlainText(), "Keep this draft");
      QCOMPARE(model.Requests.size(), 4);
      QTest::keyClick(preview, Qt::Key_Escape);
      QTRY_VERIFY(!preview->isVisible() && chatFind->isVisible());
      chatFind->setFocus();
      QTRY_VERIFY(chatFind->hasFocus());
      QTest::keyClick(chatFind, Qt::Key_Escape);
      QTRY_VERIFY(!chatFind->isVisible());
    }
    QCOMPARE(panel->size(), original);
    click("2", link);
    QTRY_VERIFY(open->isVisible() && open->isEnabled());
    QVERIFY(preview->isVisible() && !preview->textCursor().hasSelection());
    QCOMPARE(copy->accessibleName(), "Copy preview");
    QVERIFY(title->accessibleName().contains(row));
    QVERIFY(!title->accessibleName().contains("1–12 / 19"));
    checkShelf();
    QVERIFY2(preview->toPlainText().contains(line),
             qPrintable(preview->toPlainText()));
    if (name == "tiles.js" && QGuiApplication::platformName() == "offscreen") {
      // Copy the saved text, not a rich rendering or normalized newlines.
      copy->click();
      QCOMPARE(QGuiApplication::clipboard()->text(),
               QStringLiteral("  return n * 5; // <b>& 中文\r\n"));
    }
    const auto excerpt = preview->document()->find(line);
    QVERIFY(!excerpt.isNull());
    // The citation is plain selectable text with the same syntax as its
    // source pane, not a Markdown code fence or a gray metadata dump.
    QTRY_VERIFY(!excerpt.block().layout()->formats().empty());
    QCOMPARE(source->cursorLine(), 0);
    if (module) {
      QVERIFY2(title->accessibleName().contains("total · L3"),
               qPrintable(title->accessibleName()));
    }
    captureChat(panel, QString("document-") + QTest::currentDataTag());
    QTest::mouseClick(open, Qt::LeftButton);
    if (instructions) {
      QTRY_COMPARE(window.disassembly()->listing()->bytecodeRow(), 1);
      QTRY_VERIFY(chip->text().contains("VM row 2 · PC 1"));
    } else {
      QTRY_COMPARE(source->cursorLine(), 1);
      QVERIFY(source->allText().section(u'\n', 1, 1).contains(line));
    }
    QVERIFY(!window.disassembly()->listing()->currentAddress());
    QTRY_VERIFY(!panel->isVisible());
    QVERIFY(!QApplication::activeModalWidget() && !broker.enabled());
    QTRY_VERIFY(launcher() && launcher()->isVisible());
    launcher()->click();
    QTRY_VERIFY(panel->isVisible());
    QCOMPARE(prompt->toPlainText(), "Keep this draft");
    QCOMPARE(model.Requests.size(), 4);
    QVERIFY(!preview->isVisible());
  }
#endif

  void harnessChatUsesTheLiveWorkbenchAndReopensAfterHiding_data() {
    QTest::addColumn<bool>("native");
    // The mock engine uses a fixture digest, not a real input identity.
    if (!qEnvironmentVariableIsEmpty("NEVERD_HARNESS_ND_WORKER") &&
        !qEnvironmentVariableIsEmpty("NEVERD_HARNESS_FIXTURE"))
      QTest::newRow("attached-worker") << true;
    QTest::newRow("external-mcp") << false;
  }

  void harnessChatUsesTheLiveWorkbenchAndReopensAfterHiding() {
    QFETCH(bool, native);
    ScopedTestSettings settings("harness-chat");
    QVERIFY(settings.isValid());
    const auto captures = qEnvironmentVariable("NEVERD_HARNESS_UI_CAPTURES");
    if (!captures.isEmpty()) {
      QVERIFY(QDir().mkpath(captures));
      Theme::instance().apply();
    }
    const auto capture = [&](QWidget *widget, const QString &name) {
      if (!captures.isEmpty())
        QVERIFY(widget->grab().save(QDir(captures).filePath(name + ".png")));
    };
    ModelServer model;
    QVERIFY(model.Tcp.listen(QHostAddress::LocalHost));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto restoreHome = useHarnessHome(dir.path());
    const QJsonObject profile{
        {"protocol", "responses"},
        {"model", "mock"},
        {"url",
         QString("http://127.0.0.1:%1/responses").arg(model.Tcp.serverPort())},
        {"timeoutSeconds", 8}};
    const auto configPath = dir.filePath("config.json");
    const QJsonObject config{
        {"version", 1},
        {"projects", QJsonArray{}},
        {"sharing", false},
        {"lightTheme", false},
        {"guiPath", ""},
        {"generateMemory", false},
        {"mcpPath", native ? QString{} : QStringLiteral(TEST_MCP)},
        {"model", profile}};
    QVERIFY(write(configPath, config));
    const auto binary = dir.filePath(native ? "sample.dll" : "sample.bin");
    if (native)
      QVERIFY(
          QFile::copy(qEnvironmentVariable("NEVERD_HARNESS_FIXTURE"), binary));
    else
      QVERIFY(write(binary, QByteArray("fixture")));

    Session session(native ? qEnvironmentVariable("NEVERD_HARNESS_ND_WORKER")
                           : QStringLiteral(TEST_WORKER));
    auto &jobs = session.pluginServices().jobs();
    QWidget window;
    QString navigated;
    GuiPluginUiHost host(
        window, session, [&] { return window.rect(); },
        [&](const auto &address) { navigated = address; });
    window.resize(1000, 700);
    window.show();
    session.open(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    const auto address = native ? hexAddress(session.entryAddress())
                                : QStringLiteral("0xffff800012340000");
    session.pluginServices().setSelectionProvider([address] {
      return QJsonObject{{"address", address},
                         {"function_address", address},
                         {"selection_text", "Live workbench selection"}};
    });
    session.pluginServices().refreshContext();
    QString error;
    QVERIFY2(jobs.install(QStringLiteral(TEST_HARNESS_UI), error),
             qPrintable(error));
    neverd::plugin::Diagnostic diagnostic;
    QVERIFY(jobs.catalog().setEnabled("neverd.harness-ui", true, diagnostic));
    QTRY_VERIFY(window.findChild<QAbstractButton *>("NeverDHarnessLauncher"));
    auto *ball = window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *panel = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(panel);
    QVERIFY(!panel->isVisible());
    // The button is a toggle that follows the conversation.
    QVERIFY(ball->isCheckable() && !ball->isChecked());
    ball->click();
    QTRY_VERIFY(panel->isVisible());
    QVERIFY(ball->isChecked());
    auto *status = panel->findChild<QLabel *>("NeverDHarnessStatus");
    QVERIFY(status);
    QTRY_VERIFY(status->text().isEmpty());
    QVERIFY(!QFileInfo::exists(dir.filePath("workbench")));
    QCOMPARE(model.Requests.size(), 0);
    QVERIFY(window.rect().contains(panel->geometry()));
    QVERIFY(!panel->geometry().intersects(ball->geometry()));
    auto *modelChoice =
        panel->findChild<QToolButton *>("NeverDHarnessSettings");
    auto *effort = panel->findChild<QToolButton *>("NeverDHarnessEffort");
    auto *composer = panel->findChild<QWidget *>("NeverDHarnessComposer");
    QVERIFY(modelChoice && effort && composer);
    QVERIFY(composer->isAncestorOf(modelChoice));
    QVERIFY(composer->isAncestorOf(effort));
    QTRY_COMPARE(modelChoice->text(), QStringLiteral("mock"));
    const auto defaultEffort = effort->text();
    QVERIFY(!modelChoice->toolTip().contains("127.0.0.1"));
    QVERIFY(!effort->accessibleName().isEmpty());
    capture(panel, "welcome");
    window.resize(520, 410);
    QTRY_VERIFY(window.rect().contains(panel->geometry()));
    QVERIFY(panel->height() > 0);
    capture(panel, "compact");
    auto *send = panel->findChild<QPushButton *>("NeverDHarnessSend");
    QVERIFY(send);
    for (auto *control :
         {static_cast<QWidget *>(modelChoice), static_cast<QWidget *>(effort),
          static_cast<QWidget *>(send)}) {
      const QRect box(control->mapTo(composer, QPoint()), control->size());
      QVERIFY(control->isVisible() && composer->rect().contains(box));
      QVERIFY(box.width() >= 24 && box.height() >= 24);
    }
    QVERIFY(!modelChoice->geometry().intersects(effort->geometry()));
    window.resize(1000, 700);

    // The local menu uses the profile's allowed levels, including Auto. It
    // must not start analysis, bind a worker or write the shared profile.
    effort->click();
    auto *choices = effort->findChild<QMenu *>();
    QVERIFY(choices);
    QTRY_VERIFY(choices->isVisible());
    capture(choices, "effort");
    QAction *high = nullptr;
    for (auto *choice : choices->actions()) {
      if (choice->data() == QStringLiteral("high"))
        high = choice;
      QVERIFY(choice->data().toString() != "off");
    }
    QVERIFY(high);
    QVERIFY(choices->actions().front()->isChecked());
    choices->setActiveAction(high);
    QTest::keyClick(choices, Qt::Key_Return);
    QTRY_VERIFY(!choices->isVisible());
    QTRY_VERIFY(effort->isEnabled() && effort->text() != defaultEffort);
    const auto pickedEffort = effort->text();
    QVERIFY(!QFileInfo::exists(dir.filePath("workbench")));
    QCOMPARE(model.Requests.size(), 0);

    auto *prompt = panel->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    QVERIFY(prompt);
    // Drop and discard a screenshot without sending any question, even
    // when the selection chip is active. No local upload should be needed.
    auto *addImages = panel->findChild<QToolButton *>("NeverDHarnessAddImages");
    auto *images = panel->findChild<QWidget *>("NeverDHarnessImages");
    QVERIFY(addImages && images);
    QTRY_VERIFY(addImages->isVisible() && addImages->isEnabled());
    dropHarnessImage(prompt);
    QTRY_VERIFY(images->isVisible() && send->isEnabled());
    QVERIFY(prompt->toPlainText().isEmpty());
    auto *tile = images->findChild<QToolButton *>("NeverDHarnessImage");
    auto *removeImage =
        images->findChild<QToolButton *>("NeverDHarnessRemoveImage");
    QVERIFY(tile && removeImage);
    QTRY_VERIFY(!tile->icon().isNull());
    tile->click();
    QPointer<QDialog> imagePreview =
        panel->findChild<QDialog *>("NeverDHarnessImagePreview");
    QVERIFY(imagePreview);
    checkChatWindow(imagePreview, panel);
    imagePreview->reject();
    QTRY_VERIFY(!imagePreview && !QApplication::activeModalWidget());
    removeImage->click();
    QTRY_VERIFY(!images->isVisible() && !send->isEnabled());

    // Check the real picker's successful path too. Nonblocking show() must
    // still deliver filesSelected, without starting a model request.
    QImage sample(48, 24, QImage::Format_RGB32);
    sample.fill(Qt::darkCyan);
    const auto path = settings.filePath("image sample.png");
    QVERIFY(sample.save(path));
    addImages->click();
    QPointer<QFileDialog> picker = panel->findChild<QFileDialog *>();
    QVERIFY(picker && picker->isVisible());
    picker->setFocus();
    picker->selectFile(path);
    QTRY_COMPARE(picker->selectedFiles().size(), 1);
    QCOMPARE(QFileInfo(picker->selectedFiles().first()), QFileInfo(path));
    QVERIFY(QMetaObject::invokeMethod(picker, "accept"));
    QTRY_VERIFY(!picker && images->isVisible() && send->isEnabled());
    auto *picked = images->findChild<QToolButton *>("NeverDHarnessRemoveImage");
    QVERIFY(picked);
    picked->click();
    QTRY_VERIFY(!images->isVisible() && !send->isEnabled());
    QVERIFY(!QFileInfo::exists(dir.filePath("workbench")));
    QCOMPARE(model.Requests.size(), 0);
    // With a binary, the composer names what a question takes along.
    auto *chip =
        panel->findChild<QAbstractButton *>("NeverDHarnessIncludeContext");
    QVERIFY(chip && chip->isCheckable() && chip->isChecked());
    QTRY_VERIFY(
        chip->isVisible() &&
        !panel->findChild<QLabel *>("NeverDHarnessNoBinary")->isVisible());
    // A question is prose: the prompt types in the interface font, though the
    // workbench types its text fields in the code font.
    {
      const QString sheet = qApp->styleSheet();
      const auto restoreSheet =
          qScopeGuard([&] { qApp->setStyleSheet(sheet); });
      qApp->setStyleSheet(QStringLiteral(
          "QPlainTextEdit[readOnly=\"false\"] { font: 23px \"Courier\"; }"));
      QTRY_COMPARE(prompt->font().family(), QApplication::font().family());
      QVERIFY(QFontInfo(prompt->font()).pixelSize() != 23);
    }
    // It grows with its lines and shows every one of them without scrolling,
    // up to a limit; past it, it scrolls.
    const int least = prompt->height();
    prompt->setPlainText("one\ntwo");
    QTRY_COMPARE(prompt->verticalScrollBar()->maximum(), 0);
    const int two = prompt->height();
    prompt->setPlainText("one\ntwo\nthree");
    QTRY_VERIFY(prompt->height() > two);
    QTRY_COMPARE(prompt->verticalScrollBar()->maximum(), 0);
    prompt->setPlainText(QStringLiteral("line\n").repeated(12));
    QTRY_VERIFY(prompt->verticalScrollBar()->maximum() > 0);
    const int most = prompt->height();
    prompt->setPlainText(QStringLiteral("line\n").repeated(20));
    QTRY_VERIFY(prompt->verticalScrollBar()->maximum() > 6);
    QCOMPARE(prompt->height(), most);
    prompt->clear();
    QTRY_COMPARE(prompt->height(), least);
    prompt->setPlainText("Inspect the current instruction");
    prompt->moveCursor(QTextCursor::End);
    QTest::keyClick(prompt, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(prompt->toPlainText(), "Inspect the current instruction\n");
    QTest::keyClicks(prompt, "Include the listing.");
    QCOMPARE(model.Requests.size(), 0);
    QVERIFY(send->isEnabled());
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 1, 12000);
    const auto request = QJsonDocument(model.Requests.front()).toJson();
    QCOMPARE(
        model.Requests.front()["reasoning"].toObject()["effort"].toString(),
        QStringLiteral("high"));
    QVERIFY(!effort->isEnabled());
    QFile unchanged(configPath);
    QVERIFY(unchanged.open(QIODevice::ReadOnly));
    QCOMPARE(QJsonDocument::fromJson(unchanged.readAll()).object(), config);
    unchanged.close();
    QVERIFY(request.contains("Live workbench selection"));
    QVERIFY(request.contains(
        "Inspect the current instruction\\nInclude the listing."));
    // Empty Return must not press Stop. While composing, Return belongs
    // to the input method, not to either follow-up action.
    QTest::keyClick(prompt, Qt::Key_Return);
    prompt->setPlainText("Draft a follow-up");
    prompt->moveCursor(QTextCursor::End);
    QTest::keyClick(prompt, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(prompt->toPlainText(), "Draft a follow-up\n");
    QInputMethodEvent preedit("ni", {});
    QApplication::sendEvent(prompt, &preedit);
    QTest::keyClick(prompt, Qt::Key_Return);
    QInputMethodEvent cancel;
    QApplication::sendEvent(prompt, &cancel);
    QCOMPARE(prompt->toPlainText().trimmed(), "Draft a follow-up");
    QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, {},
                     true);
    QApplication::sendEvent(prompt, &repeat);
    auto *enqueue = panel->findChild<QToolButton *>("NeverDHarnessEnqueue");
    auto *queue = panel->findChild<QToolButton *>("NeverDHarnessQueue");
    auto *pause = panel->findChild<QToolButton *>("NeverDHarnessQueuePause");
    QVERIFY(enqueue && queue && pause);
    QVERIFY(enqueue->isVisible() && enqueue->isEnabled());
    QVERIFY(!queue->isVisible());
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(queue->isVisible() && queue->isEnabled());
    QTRY_VERIFY(prompt->toPlainText().isEmpty());
    QCOMPARE(queue->property("count").toInt(), 1);
    QCOMPARE(model.Requests.size(), 1);
    pause->click();
    QTRY_VERIFY(pause->isChecked() && pause->isEnabled());
    prompt->setPlainText("Another question");
    if (native)
      QTest::keyClick(prompt, Qt::Key_Enter, Qt::KeypadModifier);
    else
      enqueue->click();
    QTRY_COMPARE(queue->property("count").toInt(), 2);
    QTRY_VERIFY(!prompt->isReadOnly());
    QVERIFY(pause->isChecked());
    prompt->setPlainText("Draft a follow-up");
    capture(panel, "queue");
    const auto chooseQueued = [&](QString text, QString action) {
      QTRY_VERIFY(queue->isEnabled());
      queue->click();
      auto *menu = queue->findChild<QMenu *>("NeverDHarnessQueueMenu");
      QTRY_VERIFY(menu && menu->isVisible());
      QCOMPARE(menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly).size(),
               menu->actions().size());
      auto *row = menu->actions().first();
      QVERIFY2(row->text().contains(text), qPrintable(row->text()));
      auto *operations = row->menu();
      QVERIFY(operations);
      auto *item =
          operations->findChild<QAction *>("NeverDHarnessQueue:" + action);
      QVERIFY(item && item->isEnabled());
      menu->setActiveAction(row);
      QTest::keyClick(menu, Qt::Key_Right);
      QTRY_VERIFY(operations->isVisible());
      operations->setActiveAction(item);
      QTest::keyClick(operations, Qt::Key_Return);
      QTRY_VERIFY(!menu->isVisible());
      window.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&window));
    };
    chooseQueued("Draft a follow-up", "down");
    chooseQueued("Another question", "edit");
    QTRY_COMPARE(prompt->toPlainText(), "Another question");
    QCOMPARE(send->text(), "Save");
    auto *saveOnly = panel->findChild<QToolButton *>("NeverDHarnessSaveEdit");
    QVERIFY(saveOnly && !saveOnly->isVisible());
    prompt->setPlainText("Revised question");
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_COMPARE(prompt->toPlainText(), "Draft a follow-up");
    chooseQueued("Revised question", "discard");
    QTRY_COMPARE(queue->property("count").toInt(), 1);
    chooseQueued("Draft a follow-up", "discard");
    QTRY_VERIFY(!queue->isVisible());
    QCOMPARE(prompt->toPlainText(), "Draft a follow-up");
    QCOMPARE(model.Requests.size(), 1);
    ball->click();
    QVERIFY(!panel->isVisible());
    QVERIFY(!ball->isChecked());
    model.respond(0, call("list_objects", "objects"));
    QTRY_COMPARE(model.Requests.size(), 2);
    auto *latest = panel->findChild<QLabel *>("NeverDHarnessExecutionLatest");
    auto *execution =
        panel->findChild<QToolButton *>("NeverDHarnessExecutionToggle");
    auto *rows = panel->findChild<QTreeWidget *>("NeverDHarnessExecutionRows");
    QVERIFY(latest && execution && rows);
    QTRY_VERIFY(latest->text().contains("list_objects"));
    ball->click();
    QVERIFY(latest->isVisible());
    execution->click();
    QTRY_VERIFY(rows->isVisible() && rows->topLevelItemCount() == 1);
    QVERIFY(rows->topLevelItem(0)->text(1).startsWith("Done"));
    ball->click();
    QVERIFY(!panel->isVisible());
    const auto objects =
        outputFor(model.Requests.at(1), "objects").value("objects").toArray();
    QCOMPARE(objects.size(), 1);
    const auto id = objects.first().toObject().value("id").toString();
    QVERIFY(!id.isEmpty());
    model.respond(1, call("spawn_subagent", "delegate",
                          {{"object_id", id}, {"task", "Read the listing"}}));
    QTRY_COMPARE(model.Requests.size(), 3);
    QTRY_COMPARE(rows->topLevelItemCount(), 2);
    QCOMPARE(rows->topLevelItem(1)->text(1), QStringLiteral("Running"));
    const auto query = native ? QStringLiteral("ValidatePacket") : address;
    const QJsonObject args{{"address", query}, {"limit", 2}};
    model.respond(
        2, native ? call("read_disassembly", "listing", args)
                  : call("nd_query", "listing",
                         {{"tool", "read_disassembly"}, {"arguments", args}}));
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 4, 10000);
    const auto listing = outputFor(model.Requests.at(3), "listing");
    const auto evidence = listing.value("evidence_id").toString();
    QVERIFY2(!evidence.isEmpty(), QJsonDocument(listing).toJson().constData());
    // Direct native reads compact the redundant URL to just the ID.
    const auto link = QStringLiteral("nd-evidence://") + evidence;
    if (!native)
      QCOMPARE(listing.value("evidence_url").toString(), link);
    QTRY_COMPARE(rows->topLevelItemCount(), 3);
    QTRY_VERIFY(rows->topLevelItem(2)->text(1).startsWith("Done"));
    QVERIFY(rows->topLevelItem(2)->text(0).contains("read_disassembly"));
    QVERIFY(rows->topLevelItem(2)->text(0).contains(query));
    // Both the object and the project submit their evidence-backed replies.
    const auto submit = [&](const QString &callId, const QString &text) {
      const QJsonObject finding{{"claim", "Read the current instruction"},
                                {"evidence_ids", QJsonArray{evidence}}};
      const QJsonObject result{{"answer", text},
                               {"findings", QJsonArray{finding}},
                               {"unresolved", QJsonArray{}}};
      return call("submit_result", callId, {{"result", result}});
    };
    model.respond(3, submit("object-result",
                            QString("Read the [listing](%1).").arg(link)));
    QTRY_COMPARE(model.Requests.size(), 5);
    const auto delegated = outputFor(model.Requests.at(4), "delegate");
    QVERIFY(delegated["evidence_ids"].toArray().contains(evidence));
    const auto result =
        QString("Verified the listing. [1](%1)\n\n"
                "**Selection**\n\nThe two rows are adjacent. "
                "Compare their addresses in the preview.\n\n"
                "**所选范围**\n\n点击上面的证据编号，在这里对照原文。"
                "需要操作时，再在工作台打开。\n\n"
                "**Addresses**\n\n`0xffff800012340000`  ·  first row\n\n"
                "`0xffff800012340001`  ·  second row.")
            .arg(link) +
        QStringLiteral("\n\nMore listing details.").repeated(12) +
        QStringLiteral(" [1](%1)").arg(link) +
        QStringLiteral("\n\nMore listing details.").repeated(12);
    model.respond(4, submit("project-result", result));
    const auto replyText = [&] {
      auto *reply = panel->findChild<QWidget *>("NeverDHarnessReply");
      return reply
                 ? reply->findChild<QTextBrowser *>("NeverDHarnessMessageText")
                 : nullptr;
    };
    QTRY_VERIFY(replyText() &&
                replyText()->toPlainText().contains("Verified the listing."));
    QVERIFY(!panel->isVisible());
    ball->click();
    QVERIFY(panel->isVisible());
    const auto *user = panel->findChild<QWidget *>("NeverDHarnessUserMessage");
    QVERIFY(user && user->geometry().left() >
                        replyText()->parentWidget()->geometry().left());
    auto *history = panel->findChild<QScrollArea *>("NeverDHarnessTranscript");
    QVERIFY(history);
    auto *scroll = history->verticalScrollBar();
    QTRY_VERIFY(scroll->maximum() > 0);
    QTRY_COMPARE(scroll->value(), scroll->maximum());
    if (!captures.isEmpty()) {
      scroll->setValue(0);
      capture(panel, "chat");
      scroll->setValue(scroll->maximum());
    }
    QVERIFY(rows->isVisible());
    const auto draftBefore = prompt->toPlainText();
    const auto caretBefore = prompt->textCursor().position();
    const auto launcherName = ball->accessibleName();
    const auto placement = panel->geometry();
    const auto evidenceText = [&] {
      return panel->findChild<QPlainTextEdit *>("NeverDHarnessEvidenceText");
    };
    emit rows->itemActivated(rows->topLevelItem(2), 0);
    QTRY_VERIFY(evidenceText() && evidenceText()->isVisible());
    QVERIFY(evidenceText()->isReadOnly() &&
            !evidenceText()->toPlainText().isEmpty());
    QVERIFY(navigated.isEmpty());
    QCOMPARE(panel->geometry(), placement);
    QVERIFY(history->isVisible() && composer->isVisible());
    auto *open = panel->findChild<QToolButton *>("NeverDHarnessOpenEvidence");
    auto *hint = panel->findChild<QLabel *>("NeverDHarnessEvidenceHint");
    QVERIFY(open && hint);
    capture(panel, "peek-row");
    if (native) {
      QVERIFY(open->isVisible() && open->isEnabled());
      const auto text = evidenceText()->toPlainText();
      QTest::mouseClick(open, Qt::LeftButton);
      QTRY_VERIFY(addressValue(navigated));
      QTRY_VERIFY(!panel->isVisible());
      QVERIFY(ball->isVisible() && !ball->isChecked());
      QCOMPARE(ball->accessibleName(), "Back to chat");
      capture(ball, "return-to-chat");
      ball->click();
      QTRY_VERIFY(panel->isVisible());
      QVERIFY(!evidenceText()->isVisible());
      QCOMPARE(ball->accessibleName(), launcherName);
      QCOMPARE(panel->geometry(), placement);
      QCOMPARE(prompt->toPlainText(), draftBefore);
      QCOMPARE(prompt->textCursor().position(), caretBefore);
      const auto resolved = navigated;
      navigated.clear();

      // The floating and embedded views use the same peek/return path.
      pullChatIntoWindow(*panel);
      const auto floating = panel->geometry();
      scroll->setValue(0);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
      const auto fullHeight = history->viewport()->height();
      // Exercise the rendered citation, including mouse hit testing, rather
      // than emitting a navigation signal on behalf of the browser.
      auto *answer = replyText();
      const auto citation = answer->document()->find("1");
      QVERIFY(citation.hasSelection());
      const auto point = [&] {
        auto cursor = citation;
        cursor.setPosition(citation.selectionStart());
        return (answer->cursorRect(cursor).center() +
                answer->cursorRect(citation).center()) /
               2;
      };
      QTRY_COMPARE(answer->anchorAt(point()), link);
      QVERIFY(history->viewport()->rect().contains(
          answer->viewport()->mapTo(history->viewport(), point())));
      QTest::mouseClick(answer->viewport(), Qt::LeftButton, {}, point());
      QTRY_VERIFY(evidenceText()->isVisible());
      QCOMPARE(evidenceText()->toPlainText(), text);
      QCOMPARE(answer->extraSelections().size(), 1);
      QCOMPARE(answer->extraSelections().first().cursor.selectedText(), "1");
      auto *title = panel->findChild<QLabel *>("NeverDHarnessEvidenceTitle");
      QVERIFY(title && title->accessibleName().contains("Evidence 1"));
      QCOMPARE(scroll->value(), 0);
      QVERIFY(navigated.isEmpty());
      capture(panel, "peek-link");
      evidenceText()->setFocus();
      QTest::keyClick(evidenceText(), Qt::Key_Escape);
      QTRY_VERIFY(!evidenceText()->isVisible());
      QVERIFY(panel->isVisible() && navigated.isEmpty());
      QCOMPARE(scroll->value(), 0);
      QVERIFY(answer->extraSelections().isEmpty());
      QTest::mouseClick(answer->viewport(), Qt::LeftButton, {}, point());
      QTRY_VERIFY(evidenceText()->isVisible());
      QTest::mouseClick(answer->viewport(), Qt::LeftButton, {}, point());
      QTRY_VERIFY(!evidenceText()->isVisible());
      QVERIFY(answer->extraSelections().isEmpty() && navigated.isEmpty());

      // Wait for the transcript to reclaim the shelf before placing the
      // next link. The same evidence can appear much later in the reply.
      QTRY_COMPARE(history->viewport()->height(), fullHeight);
      auto bottom = answer->document()->find("More listing details. 1");
      QVERIFY(bottom.hasSelection());
      const auto right = answer->cursorRect(bottom).center();
      bottom.setPosition(bottom.selectionEnd() - 1);
      const auto last = (right + answer->cursorRect(bottom).center()) / 2;
      QCOMPARE(answer->anchorAt(last), link);
      const auto inChat = [&] {
        return answer->viewport()->mapTo(history->viewport(), last);
      };
      scroll->setValue(scroll->value() + inChat().y() -
                       history->viewport()->height() +
                       answer->fontMetrics().height());
      const auto reading = scroll->value();
      QVERIFY(history->viewport()->rect().contains(inChat()));
      QTest::mouseClick(answer->viewport(), Qt::LeftButton, {}, last);
      QTRY_VERIFY(evidenceText()->isVisible());
      QTRY_VERIFY(history->viewport()->height() < fullHeight);
      capture(panel, "peek-low");
      QTRY_VERIFY(history->viewport()->rect().contains(inChat()));
      QCOMPARE(answer->extraSelections().first().cursor.selectionStart(),
               bottom.position());
      QTest::keyClick(answer, Qt::Key_Escape);
      QTRY_VERIFY(!evidenceText()->isVisible());
      QTRY_COMPARE(scroll->value(), reading);
      QTRY_COMPARE(history->viewport()->height(), fullHeight);
      QTest::mouseClick(answer->viewport(), Qt::LeftButton, {}, last);
      QTRY_VERIFY(evidenceText()->isVisible() && scroll->value() > reading);
      const int adjusted = scroll->value();
      scroll->setValue(adjusted - answer->fontMetrics().height());
      const int manual = scroll->value();
      QVERIFY(manual != reading);
      QTest::keyClick(answer, Qt::Key_Escape);
      QTRY_VERIFY(!evidenceText()->isVisible());
      QTRY_COMPARE(history->viewport()->height(), fullHeight);
      QCOMPARE(scroll->value(), manual);

      scroll->setValue(0);
      QTest::mouseClick(answer->viewport(), Qt::LeftButton, {}, point());
      QTRY_VERIFY(evidenceText()->isVisible());
      QVERIFY(open->isVisible());
      open->click();
      QTRY_COMPARE(navigated, resolved);
      QTRY_VERIFY(!panel->isVisible());
      ball->click();
      QTRY_VERIFY(panel->isWindow() && panel->isVisible());
      QCOMPARE(panel->geometry(), floating);
      QCOMPARE(prompt->toPlainText(), draftBefore);
      QCOMPARE(prompt->textCursor().position(), caretBefore);
      QCOMPARE(scroll->value(), 0);

      // A visible preview isn't a permission to jump after a change.
      navigated.clear();
      emit replyText() -> anchorClicked(QUrl(link));
      QTRY_VERIFY(evidenceText()->isVisible() && open->isVisible());
      const auto revision = session.revision();
      session.rename(*addressValue(resolved), QStringLiteral("renamed"));
      QTRY_VERIFY(session.revision() != revision);
      if (open->isVisible())
        open->click();
      QTRY_VERIFY(hint->isVisible() &&
                  hint->accessibleName().contains("closed analysis session"));
      QVERIFY(!open->isVisible() && navigated.isEmpty());
      QVERIFY(panel->isVisible() && evidenceText()->isVisible());
      QCOMPARE(evidenceText()->toPlainText(), text);
      capture(panel, "peek-stale");
      clickChatAction(panel, "NeverDHarnessFloat");
      QTRY_VERIFY(!panel->isWindow());
      QVERIFY(evidenceText()->isVisible() && !open->isVisible());
    } else {
      // A numeric argument is not a resolved location from a native read.
      QTRY_VERIFY(hint->isVisible() &&
                  hint->accessibleName().contains("Historical evidence only"));
      QVERIFY(!open->isVisible() && navigated.isEmpty());
    }
    QCOMPARE(prompt->toPlainText(), draftBefore);
    QCOMPARE(model.Requests.size(), 5);

    QPointer<QWidget> oldPanel(panel);
    QVERIFY(jobs.catalog().setEnabled("neverd.harness-ui", false, diagnostic));
    QTRY_VERIFY(oldPanel.isNull());
    QVERIFY(!window.findChild<QAbstractButton *>("NeverDHarnessLauncher"));

    // Opening a saved conversation does not read the model configuration.
    QVERIFY(write(configPath, QByteArray("invalid model configuration")));
    QTRY_VERIFY(!jobs.catalog().retiring("neverd.harness-ui"));

    // Complete this disposable trace with two local failures. Nothing
    // should ask the model again or put raw arguments on the clipboard.
    QStringList traces;
    using Flag = QDirListing::IteratorFlag;
    for (const auto &f :
         QDirListing(dir.filePath("workbench"), {"events.jsonl"},
                     Flag::Recursive | Flag::IncludeHidden))
      traces.append(f.filePath());
    QCOMPARE(traces.size(), 1);
    {
      QFile trace(traces.first());
      QVERIFY(trace.open(QIODevice::Append));
      for (const auto &name : {"load_notes", "format_table"}) {
        const QJsonObject entry{
            {"kind", "tool_result"},
            {"tool", name},
            {"callId", name},
            {"node", QJsonObject{{"label", "Notebook"}}},
            {"result",
             QJsonObject{
                 {"error", QJsonObject{{"message", "Section unavailable."}}},
                 {"privateField", "Never export this"}}}};
        auto record =
            QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
        QCOMPARE(trace.write(record), record.size());
      }
    }
    QVERIFY(jobs.catalog().setEnabled("neverd.harness-ui", true, diagnostic));
    auto *reopenedBall =
        window.findChild<QAbstractButton *>("NeverDHarnessLauncher");
    auto *reopened = window.findChild<QWidget *>("NeverDHarnessChat");
    QVERIFY(reopenedBall && reopened);
    reopenedBall->click();
    QTRY_VERIFY(reopened->isVisible());
    QTRY_VERIFY(reopened->findChild<QWidget *>("NeverDHarnessReply"));
    auto *previousReply = reopened->findChild<QWidget *>("NeverDHarnessReply");
    auto *savedText =
        previousReply->findChild<QTextBrowser *>("NeverDHarnessMessageText");
    QVERIFY(savedText &&
            savedText->toPlainText().contains("Verified the listing."));
    QCOMPARE(model.Requests.size(), 5);
    QVERIFY(reopened->isVisible());
    auto *savedExecution =
        previousReply->findChild<QToolButton *>("NeverDHarnessExecutionToggle");
    auto *savedRows =
        previousReply->findChild<QTreeWidget *>("NeverDHarnessExecutionRows");
    QVERIFY(savedExecution && savedRows);
    QCOMPARE(savedRows->topLevelItemCount(), 0);
    // Check the translation on a real trace. Text-only replies below should
    // have timing details but no empty log to open.
    const auto savedLanguage = QSettings().value("ui/language");
    QSettings().setValue("ui/language", "zh-CN");
    QEvent changeLanguage(QEvent::LanguageChange);
    QApplication::sendEvent(reopenedBall, &changeLanguage);
    QTRY_VERIFY(savedExecution->text().startsWith(QStringLiteral("执行记录")));
    QSettings().setValue("ui/language", savedLanguage);
    QApplication::sendEvent(reopenedBall, &changeLanguage);
    QTRY_VERIFY(savedExecution->text().startsWith("Execution"));
    savedExecution->click();
    QTRY_COMPARE(savedRows->topLevelItemCount(), 7);
    for (int row : {3, 4}) {
      QVERIFY(savedRows->topLevelItem(row)->text(0).contains("submit_result"));
      QVERIFY(savedRows->topLevelItem(row)->text(1).startsWith("Done"));
    }
    QVERIFY(savedRows->topLevelItem(2)->text(0).contains("read_disassembly"));
    auto *failures =
        previousReply->findChild<QToolButton *>("NeverDHarnessFailures");
    auto *copyFailures =
        previousReply->findChild<QToolButton *>("NeverDHarnessCopyFailures");
    QVERIFY(failures && copyFailures);
    QTRY_VERIFY(failures->isVisible() && copyFailures->isVisible());
    QVERIFY(failures->text().contains('2'));
    failures->click();
    QVERIFY(failures->isChecked());
    for (int i = 0; i != 7; ++i)
      QCOMPARE(savedRows->topLevelItem(i)->isHidden(), i < 5);
    savedRows->setCurrentItem(savedRows->topLevelItem(5));
    auto *errorLine =
        previousReply->findChild<QLabel *>("NeverDHarnessCallFailure");
    QTRY_VERIFY(errorLine && errorLine->isVisible());
    QVERIFY(errorLine->text().contains("Section unavailable."));
    // A folded-out diagnostic stays next to the filtered calls, not at
    // the old bottom of the unfiltered log.
    QTRY_VERIFY(errorLine->y() - savedRows->geometry().bottom() <=
                errorLine->fontMetrics().height());
    QTRY_VERIFY(savedRows->visualItemRect(savedRows->topLevelItem(6)).bottom() <
                savedRows->viewport()->height());
    capture(reopened, "failed-calls");
    QSettings().setValue("ui/language", "zh-CN");
    QApplication::sendEvent(reopenedBall, &changeLanguage);
    QTRY_VERIFY(failures->text().contains(QStringLiteral("失败")));
    capture(reopened, "zh-failed-calls");
    QSettings().setValue("ui/language", savedLanguage);
    QApplication::sendEvent(reopenedBall, &changeLanguage);
    QTRY_VERIFY(failures->text().contains("Failed"));
    if (QGuiApplication::platformName() == "offscreen") {
      copyFailures->click();
      checkChatIcon(copyFailures->icon(), "IconEdit");
      const auto copied = QGuiApplication::clipboard()->text();
      QVERIFY(copied.contains("load_notes") && copied.contains("format_table"));
      QVERIFY(copied.contains("Section unavailable."));
      QVERIFY(!copied.contains("Never export this") &&
              !copied.contains("read_disassembly"));
      QTest::keySequence(savedRows, QKeySequence::Copy);
      const auto single = QGuiApplication::clipboard()->text();
      QVERIFY(single.contains("load_notes") &&
              !single.contains("format_table"));
    }
    failures->click();
    QVERIFY(!savedRows->topLevelItem(2)->isHidden());
    savedRows->setCurrentItem(savedRows->topLevelItem(2));
    QTRY_VERIFY(!errorLine->isVisible());
    navigated.clear();
    savedRows->setFocus();
    QTRY_VERIFY(savedRows->hasFocus());
    emit savedRows->itemActivated(savedRows->topLevelItem(2), 0);
    auto *savedHint =
        reopened->findChild<QLabel *>("NeverDHarnessEvidenceHint");
    auto *savedPreview =
        reopened->findChild<QPlainTextEdit *>("NeverDHarnessEvidenceText");
    auto *savedOpen =
        reopened->findChild<QToolButton *>("NeverDHarnessOpenEvidence");
    QTRY_VERIFY(savedPreview && savedPreview->isVisible());
    QVERIFY(!savedPreview->toPlainText().isEmpty());
    QVERIFY(savedHint && savedHint->isVisible() &&
            savedHint->accessibleName().contains("Historical evidence only"));
    QVERIFY(savedOpen && !savedOpen->isVisible());
    capture(reopened, "peek-saved");
    QVERIFY(savedRows->hasFocus());
    QTest::keyClick(savedRows, Qt::Key_Escape);
    QTRY_VERIFY(!savedPreview->isVisible());
    QVERIFY(navigated.isEmpty());
    QCOMPARE(model.Requests.size(), 5);

    QVERIFY(write(configPath, config));
    auto *reopenedPrompt =
        reopened->findChild<QPlainTextEdit *>("NeverDHarnessPrompt");
    auto *reopenedSend =
        reopened->findChild<QPushButton *>("NeverDHarnessSend");
    QVERIFY(reopenedPrompt && reopenedSend);
    auto *savedModel =
        reopened->findChild<QToolButton *>("NeverDHarnessSettings");
    QVERIFY(savedModel && savedModel->text() != "mock");
    reopenedPrompt->setPlainText("Continue");
    QTRY_COMPARE(savedModel->text(), QStringLiteral("mock"));
    QCOMPARE(model.Requests.size(), 5);
    QTest::keyClick(reopenedPrompt, Qt::Key_Enter, Qt::KeypadModifier);
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 6, 12000);
    model.respond(5, answer("## Example\n\nA short `value`.\n\n"
                            "```cpp\nint total = 3;\n```\n\n"
                            "> Keep this line\n\nContinued."));
    QTRY_COMPARE(reopenedSend->text(), QStringLiteral("Send"));

    // This is still the same attached client. Local edit, find and thread
    // management neither call the provider nor take over the original draft.
    auto *startChat =
        reopened->findChild<QToolButton *>("NeverDHarnessNewChat");
    auto *historyButton =
        reopened->findChild<QToolButton *>("NeverDHarnessChats");
    auto *menu = reopened->findChild<QMenu *>("NeverDHarnessChatMenu");
    auto *find = reopened->findChild<QLineEdit *>("NeverDHarnessFind");
    QVERIFY(startChat && historyButton && menu && find);
    QTRY_VERIFY(startChat->isEnabled() && historyButton->isEnabled());
    reopenedPrompt->setPlainText("Keep this draft");
    // The popup used to change effort can leave the host inactive on
    // platforms without a window manager. Exercise real scoped shortcuts.
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    reopenedPrompt->setFocus();
    QTRY_COMPARE(QApplication::focusWidget(), reopenedPrompt);
    auto *passages = reopened->findChild<QListWidget *>("NeverDHarnessChoices");
    auto *filter = reopened->findChild<QLineEdit *>("NeverDHarnessFilter");
    QVERIFY(passages && filter);
    const auto showPicker = [&](const QString &sequence) {
      QTest::keySequence(reopenedPrompt, QKeySequence(sequence));
      QTRY_VERIFY(passages->isVisible() && filter->hasFocus());
    };
    // The composer delegates navigation to the transcript only when
    // empty. Up recalls prompt history; Ctrl+Up reuses the last question.
    auto *reader =
        reopened->findChild<QScrollArea *>("NeverDHarnessTranscript");
    QVERIFY(reader && reader->verticalScrollBar()->maximum() > 0);
    auto *bar = reader->verticalScrollBar();
    const auto held = bar->value();
    QTest::keyClick(reopenedPrompt, Qt::Key_Home);
    QCOMPARE(held, bar->value());
    reopenedPrompt->clear();
    QTest::keyClick(reopenedPrompt, Qt::Key_Home);
    QTRY_COMPARE(bar->value(), 0);
    QTest::keyClick(reopenedPrompt, Qt::Key_PageDown);
    QTRY_VERIFY(bar->value() > 0 && bar->value() < bar->maximum());
    QTest::keyClick(reopenedPrompt, Qt::Key_End);
    QTRY_COMPARE(bar->value(), bar->maximum());
    QTest::keyClick(reopenedPrompt, Qt::Key_Up);
    QTRY_VERIFY(passages->isVisible() && filter->hasFocus());
    QTest::keyClick(filter, Qt::Key_Escape);
    QTest::keyClick(reopenedPrompt, Qt::Key_Up, Qt::ControlModifier);
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Continue");
    reopenedPrompt->undo();
    QCOMPARE(reopenedPrompt->toPlainText(), QString());
    reopenedPrompt->setPlainText("Keep this draft");
    showPicker("Ctrl+/");
    filter->setText("Ctrl+Up");
    QTRY_COMPARE(passages->count(), 1);
    capture(reopened, "shortcut-recall");
    QTest::keyClick(filter, Qt::Key_Escape);
    showPicker("Ctrl+R");
    QTRY_COMPARE(passages->count(), 2);
    filter->setText("Include the listing");
    QTRY_COMPARE(passages->count(), 1);
    capture(reopened, "prompt-history");
    QTest::keyClick(filter, Qt::Key_Return);
    QVERIFY(reopenedPrompt->toPlainText().contains("Include the listing"));
    reopenedPrompt->undo();
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    // These shortcuts only reach entries already displayed in this
    // conversation. Even a selected historical link still needs verification.
    const auto runCommand = [&](const QString &name) {
      showPicker("Ctrl+Shift+P");
      filter->setText(name);
      QTRY_COMPARE(passages->count(), 1);
      QTest::keyClick(filter, Qt::Key_Return);
    };
    savedExecution->click();
    QTRY_VERIFY(!savedRows->isVisible());
    // A trip through the execution history and outline has one return
    // point. Anchor a particular line of a repeated paragraph, not its text
    // or its old pixel position.
    const int mark = savedText->toPlainText().indexOf(
        "More listing details.", savedText->toPlainText().size() / 3);
    QVERIFY(mark > 0);
    const auto lineY = [&] {
      QTextCursor line(savedText->document());
      line.setPosition(mark);
      return savedText->viewport()
          ->mapTo(reader->viewport(), savedText->cursorRect(line).topLeft())
          .y();
    };
    bar->setValue(bar->value() + lineY() - 5);
    QTRY_COMPARE(lineY(), 5);
    runCommand("/runs");
    QTRY_VERIFY(passages->isVisible());
    filter->setText("Include the listing");
    QTRY_COMPARE(passages->count(), 1);
    capture(reopened, "runs");
    QTest::keyClick(filter, Qt::Key_Return);
    QTRY_VERIFY(savedRows->isVisible());
    QTRY_VERIFY(reopened->rect().intersects(
        QRect(savedRows->mapTo(reopened, QPoint{}), savedRows->size())));
    capture(reopened, "execution");
    auto *back = reader->findChild<QToolButton *>("NeverDHarnessBackToReading");
    auto *tailButton = reader->findChild<QToolButton *>("NeverDHarnessLatest");
    QTRY_VERIFY(back && back->isVisible() && !back->icon().isNull());
    QVERIFY(tailButton &&
            (!tailButton->isVisible() ||
             !back->geometry().intersects(tailButton->geometry())));
    QVERIFY(lineY() < 0);
    reopenedPrompt->setFocus();
    runCommand("/evidence");
    QTRY_VERIFY(passages->isVisible() && passages->count() == 1);
    capture(reopened, "evidence");
    QTest::keyClick(filter, Qt::Key_Return);
    QTRY_VERIFY(savedPreview->isVisible());
    QVERIFY(savedHint->isVisible() && !savedOpen->isVisible());
    QVERIFY(navigated.isEmpty());
    auto *closePeek =
        reopened->findChild<QToolButton *>("NeverDHarnessCloseEvidence");
    QVERIFY(closePeek && closePeek->isVisible());
    closePeek->click();
    QTRY_VERIFY(!savedPreview->isVisible());
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    QCOMPARE(model.Requests.size(), 6);
    showPicker("Ctrl+Shift+J");
    QVERIFY(passages->count() >= 3);
    capture(reopened, "outline");
    QTest::keyClick(filter, Qt::Key_Return);
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    auto *codeCopy =
        reopened->findChild<QToolButton *>("NeverDHarnessCopyCode");
    QTRY_VERIFY(codeCopy && codeCopy->isVisible());
    QVERIFY(back->isVisible());
    const auto oldHeight = savedText->height();
    runCommand("/larger");
    QTRY_VERIFY(savedText->height() > oldHeight);
    capture(reopened, "back-to-reading");
    back->click();
    QTRY_VERIFY(!back->isVisible());
    QTRY_VERIFY(qAbs(lineY() - 5) <= 2);
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    runCommand("/resetzoom");
    QTRY_COMPARE(savedText->height(), oldHeight);
    if (QGuiApplication::platformName() == "offscreen") {
      codeCopy->click();
      QCOMPARE(QGuiApplication::clipboard()->text(), "int total = 3;");
      QTest::keySequence(reopenedPrompt, QKeySequence("Ctrl+Shift+C"));
      QVERIFY(QGuiApplication::clipboard()->text().startsWith("## Example"));
      QVERIFY(QGuiApplication::clipboard()->text().contains("Keep this line"));
    }
    QCOMPARE(model.Requests.size(), 6);
    QTest::keySequence(reopenedPrompt, QKeySequence::Find);
    QTRY_VERIFY(find->isVisible());
    QTRY_COMPARE(QApplication::focusWidget(), find);
    find->setText("Verified the listing");
    QTRY_COMPARE(savedText->textCursor().selectedText(),
                 "Verified the listing");
    capture(reopened, "search");
    auto *filters =
        reopened->findChild<QToolButton *>("NeverDHarnessFindOptions");
    auto *counter = reopened->findChild<QLabel *>("NeverDHarnessFindCount");
    QVERIFY(filters && counter && counter->isVisible());
    QVERIFY(filters->isVisible() && !filters->icon().isNull());
    QVERIFY(!filters->geometry().intersects(find->geometry()));
    QVERIFY(!filters->geometry().intersects(counter->geometry()));
    QCOMPARE(counter->text(), QStringLiteral("1 / 1"));
    // Literal, non-overlapping matches across markup, not Markdown
    // destinations, execution data or text in a different chat.
    find->setText("the listing");
    QTRY_COMPARE(counter->text(), QStringLiteral("1 / 2"));
    QTest::keySequence(find, QKeySequence("Ctrl+G"));
    QCOMPARE(counter->text(), QStringLiteral("2 / 2"));
    QCOMPARE(savedText->textCursor().selectedText(),
             QStringLiteral("the listing"));
    QTest::keyClick(find, Qt::Key_Return);
    QCOMPARE(counter->text(), QStringLiteral("1 / 2"));
    QTest::keySequence(find, QKeySequence("Ctrl+Shift+G"));
    QCOMPARE(counter->text(), QStringLiteral("2 / 2"));
    const auto filterBy = [&](QString option) {
      filters->click();
      auto *menu = filters->findChild<QMenu *>();
      QTRY_VERIFY(menu && menu->isVisible());
      if (option == "replies")
        capture(menu, "search-options");
      auto *action = menu->findChild<QAction *>("NeverDHarnessFind:" + option);
      QVERIFY(action);
      menu->setActiveAction(action);
      QTest::keyClick(menu, Qt::Key_Return);
      window.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&window));
      QTRY_VERIFY(find->hasFocus());
    };
    filterBy("replies");
    QCOMPARE(counter->text(), QStringLiteral("1 / 1"));
    QCOMPARE(savedText->textCursor().selectedText(),
             QStringLiteral("the listing"));
    find->setText("listing");
    QCOMPARE(counter->text(), QStringLiteral("1 / 25"));
    QTRY_VERIFY(counter->width() >= counter->sizeHint().width());
    capture(reopened, "search-replies");
    filterBy("questions");
    QCOMPARE(counter->text(), QStringLiteral("1 / 1"));
    QVERIFY(!savedText->textCursor().hasSelection());
    find->setText("LISTING");
    filterBy("case");
    QCOMPARE(find->accessibleDescription(), QStringLiteral("No matches"));
    QTRY_VERIFY(counter->width() >= counter->sizeHint().width());
    capture(reopened, "no-matches");
    filterBy("all");
    filterBy("case");
    find->setText("nd-evidence://");
    QCOMPARE(find->accessibleDescription(), QStringLiteral("No matches"));
    QCOMPARE(model.Requests.size(), 6);
    QTest::keyClick(find, Qt::Key_Escape);
    QTRY_VERIFY(reopened->isVisible() && !find->isVisible());
    // A selected occurrence in a reply is the starting point, not the
    // same words in an earlier question or a background editor.
    const auto here = savedText->document()->find("the listing");
    QVERIFY(here.hasSelection());
    savedText->setFocus();
    savedText->setTextCursor(here);
    QTRY_VERIFY(savedText->hasFocus());
    QTest::keySequence(savedText, QKeySequence::Find);
    QTRY_VERIFY(find->hasFocus());
    QCOMPARE(find->text(), QStringLiteral("the listing"));
    QCOMPARE(counter->text(), QStringLiteral("2 / 2"));
    QCOMPARE(savedText->textCursor().selectionStart(), here.selectionStart());
    QTest::keyClick(find, Qt::Key_Down, Qt::AltModifier);
    auto *optionsMenu = filters->findChild<QMenu *>();
    QTRY_VERIFY(optionsMenu && optionsMenu->isVisible());
    QTest::keyClick(optionsMenu, Qt::Key_Escape);
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QTRY_VERIFY(find->hasFocus());
    QTest::keyClick(find, Qt::Key_Escape);
    QTRY_VERIFY(!find->isVisible());
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    QCOMPARE(model.Requests.size(), 6);
    const auto newestQuestion = [&]() -> QWidget * {
      const auto entries =
          reopened->findChildren<QWidget *>("NeverDHarnessUserMessage");
      return entries.isEmpty() ? nullptr : entries.last();
    };
    QVERIFY(newestQuestion());
    auto *reuse =
        newestQuestion()->findChild<QToolButton *>("NeverDHarnessReuseMessage");
    auto *quote =
        previousReply->findChild<QToolButton *>("NeverDHarnessQuoteMessage");
    auto *copy =
        newestQuestion()->findChild<QToolButton *>("NeverDHarnessCopyMessage");
    QVERIFY(reuse && quote && copy);
    if (QGuiApplication::platformName() == "offscreen") {
      copy->click();
      QCOMPARE(QGuiApplication::clipboard()->text(), "Continue");
    }
    reuse->click();
    QCOMPARE(reopenedPrompt->toPlainText(), "Continue");
    QCOMPARE(reuse->accessibleName(), "Send from here");
    QCOMPARE(reopenedSend->text(), "Send from here");
    auto *saveEdit =
        reopened->findChild<QToolButton *>("NeverDHarnessSaveEdit");
    QVERIFY(saveEdit && saveEdit->isVisible() && saveEdit->isEnabled());
    QCOMPARE(saveEdit->text(), "Save");
    QCOMPARE(model.Requests.size(), 6);
    QTest::keyClick(reopenedPrompt, Qt::Key_Escape);
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    quote->click();
    QVERIFY(reopenedPrompt->toPlainText().startsWith(
        "Keep this draft\n\n> Verified"));
    reopenedPrompt->undo();
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    auto *editReply =
        previousReply->findChild<QToolButton *>("NeverDHarnessEditMessage");
    QVERIFY(editReply && editReply->isVisible() && editReply->isEnabled());
    editReply->click();
    QCOMPARE(reopenedSend->text(), "Save");
    QVERIFY(!saveEdit->isVisible());
    QTest::keyClick(reopenedPrompt, Qt::Key_Escape);
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    auto *edit =
        newestQuestion()->findChild<QToolButton *>("NeverDHarnessEditMessage");
    QVERIFY(edit && edit->isEnabled());
    edit->click();
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Continue");
    QCOMPARE(reopenedSend->text(), "Send from here");
    QTest::keyClick(reopenedPrompt, Qt::Key_Escape);
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    edit->click();
    reopenedPrompt->setPlainText("Revised question");
    capture(reopened, "editing");
    saveEdit->click();
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    QTRY_COMPARE(newestQuestion()->findChild<QTextBrowser *>()->toPlainText(),
                 "Revised question");
    QCOMPARE(model.Requests.size(), 6);
    capture(reopened, "edited");

    // Branch previews are explicit. Opening or cancelling one cannot replace
    // a draft. A rewind starts a new chat and must not send the question.
    auto *moreChat = reopened->findChild<QToolButton *>("NeverDHarnessMore");
    auto *moreActions = reopened->findChild<QMenu *>("NeverDHarnessMoreMenu");
    QVERIFY(moreChat && moreActions);
    // Export opens a file dialog, not the plugin's own confirmation.
    // It must follow the same owner after the panel leaves the workbench.
    clickChatAction(reopened, "NeverDHarnessFloat");
    QTRY_VERIFY(reopened->isWindow());
    clickChatAction(reopened, "NeverDHarnessAction:export");
    auto *formats = reopened->findChild<QListWidget *>("NeverDHarnessChoices");
    QTRY_VERIFY(formats && formats->isVisible() && formats->count() == 2);
    QTest::mouseClick(formats->viewport(), Qt::LeftButton, Qt::NoModifier,
                      formats->visualItemRect(formats->item(1)).center());
    QPointer<QFileDialog> fileDialog = reopened->findChild<QFileDialog *>();
    QVERIFY(fileDialog);
    checkChatWindow(fileDialog, reopened);
    fileDialog->reject();
    QTRY_VERIFY(!fileDialog && !QApplication::activeModalWidget());
    // Exercise both hosts for the same draft and branch confirmations.
    if (native) {
      clickChatAction(reopened, "NeverDHarnessFloat");
      QTRY_VERIFY(!reopened->isWindow());
    }
    auto *chatOwner = reopened->window();
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");

    // An /export argument only suggests a name. It must never silently
    // choose a folder, overwrite a document, or become a model message.
    const auto report = dir.filePath("Review notes.md");
    QVERIFY(write(report, QByteArray("existing")));
    chatOwner->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(chatOwner));
    auto *commands =
        reopened->findChild<QToolButton *>("NeverDHarnessCommands");
    QVERIFY(commands && commands->isEnabled());
    QTest::mouseClick(commands, Qt::LeftButton);
    QTRY_VERIFY(passages->isVisible());
    filter->setText("/export " + report);
    QCOMPARE(passages->count(), 1);
    QTest::keyClick(filter, Qt::Key_Return);
    auto *save =
        reopened->findChild<QFileDialog *>("NeverDHarnessSaveMarkdown");
    QTRY_VERIFY(save && save->isVisible());
    checkChatWindow(save, reopened);
    QCOMPARE(save->acceptMode(), QFileDialog::AcceptSave);
    QCOMPARE(save->selectedFiles().size(), 1);
    QCOMPARE(QFileInfo(save->selectedFiles().first()).fileName(),
             "Review notes.md");
    QVERIFY(save->directory().absolutePath() != dir.path());
    save->reject();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QFile existing(report);
    QVERIFY(existing.open(QIODevice::ReadOnly));
    QCOMPARE(existing.readAll(), "existing");
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    QCOMPARE(model.Requests.size(), 6);

    // A durable copy is deliberately separate from the in-memory swap slot.
    // Confirming it must neither send the question nor capture this address.
    const auto draftAction = [&](const QString &key) {
      moreChat->click();
      QTRY_VERIFY(moreActions->isVisible());
      const auto matches =
          moreActions->findChildren<QAction *>("NeverDHarnessAction:" + key);
      QCOMPARE(matches.size(), 1);
      auto *action = matches.first();
      QVERIFY(action->isEnabled());
      auto *drafts = qobject_cast<QMenu *>(action->parent());
      QVERIFY(drafts && drafts != moreActions);
      if (key == "loaddraft") {
        QList<QImage> marks;
        for (auto *entry : drafts->actions()) {
          if (entry->isSeparator())
            continue;
          const auto mark =
              entry->icon().pixmap(16, 16).toImage().convertToFormat(
                  QImage::Format_Alpha8);
          QVERIFY(!mark.isNull() && !marks.contains(mark));
          marks.append(mark);
        }
        capture(drafts, "draft-actions");
      }
      moreActions->hide();
      chatOwner->activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(chatOwner));
      action->trigger();
    };
    auto *draftChip =
        reopened->findChild<QToolButton *>("NeverDHarnessRestoreDraft");
    auto *draftContext =
        reopened->findChild<QAbstractButton *>("NeverDHarnessIncludeContext");
    QVERIFY(draftChip && draftContext);
    draftContext->setChecked(true);
    auto draftCursor = reopenedPrompt->textCursor();
    draftCursor.setPosition(4);
    reopenedPrompt->setTextCursor(draftCursor);
    const auto saveCopy = [&] {
      return reopened->findChild<QDialog *>("NeverDHarnessConfirmDraft");
    };
    draftAction("savedraft");
    QTRY_VERIFY(saveCopy() && saveCopy()->isVisible());
    checkDecisionFrame(saveCopy());
    QCOMPARE(saveCopy()->windowHandle()->transientParent(),
             chatOwner->windowHandle());
    QTest::keyClick(saveCopy(), Qt::Key_Escape);
    QTRY_VERIFY(!saveCopy());
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    draftAction("savedraft");
    QTRY_VERIFY(saveCopy() && saveCopy()->isVisible());
    auto *acceptDraft =
        saveCopy()->findChild<QPushButton *>("NeverDHarnessKeepDraft");
    QVERIFY(acceptDraft);
    capture(saveCopy(), "save-draft");
    acceptDraft->click();
    QTRY_VERIFY(!saveCopy() && !reopenedPrompt->isReadOnly());
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    QVERIFY(draftContext->isChecked());
    reopenedPrompt->clear();
    QTRY_VERIFY(draftChip->isVisible() && draftChip->isEnabled());
    capture(reopened, "saved-copy");
    draftChip->click();
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    QCOMPARE(reopenedPrompt->textCursor().position(), 4);
    QVERIFY(!draftContext->isChecked());
    reopenedPrompt->setPlainText("Unrelated draft");
    draftAction("loaddraft");
    QTRY_COMPARE(reopenedPrompt->toPlainText(),
                 "Unrelated draft\n\nKeep this draft");
    reopenedPrompt->undo();
    QCOMPARE(reopenedPrompt->toPlainText(), "Unrelated draft");
    reopenedPrompt->setPlainText("Keep this draft");
    draftAction("deletedraft");
    auto *forget =
        reopened->findChild<QDialog *>("NeverDHarnessConfirmRemoval");
    QTRY_VERIFY(forget && forget->isVisible());
    QCOMPARE(forget->windowHandle()->transientParent(),
             chatOwner->windowHandle());
    auto *removeCopy =
        forget->findChild<QPushButton *>("NeverDHarnessConfirmDelete");
    QVERIFY(removeCopy);
    removeCopy->click();
    QTRY_VERIFY(
        !reopened->findChild<QDialog *>("NeverDHarnessConfirmRemoval") &&
        !reopenedPrompt->isReadOnly());
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    reopenedPrompt->clear();
    QVERIFY(!draftChip->isVisible());
    QCOMPARE(model.Requests.size(), 6);
    reopenedPrompt->setPlainText("Keep this draft");
    moreChat->click();
    QTRY_VERIFY(moreActions->isVisible());
    capture(moreActions, "more-conversation");
    auto *fork = moreActions->findChild<QAction *>("NeverDHarnessAction:fork");
    QVERIFY(fork && fork->isEnabled());
    moreActions->hide();
    chatOwner->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(chatOwner));
    fork->trigger();
    QTRY_VERIFY(passages->isVisible() && passages->count() == 2);
    QTest::keyClick(filter, Qt::Key_Return);
    const auto preview = [&] {
      return reopened->findChild<QDialog *>("NeverDHarnessConfirmThread");
    };
    QTRY_VERIFY(preview() && preview()->isVisible());
    checkDecisionFrame(preview());
    QCOMPARE(preview()->windowHandle()->transientParent(),
             chatOwner->windowHandle());
    QTest::keyClick(preview(), Qt::Key_Escape);
    QTRY_VERIFY(!preview());
    if (reopened->isWindow()) {
      clickChatAction(reopened, "NeverDHarnessFloat");
      QTRY_VERIFY(!reopened->isWindow());
    }
    QCOMPARE(reopenedPrompt->toPlainText(), "Keep this draft");

    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    reopenedPrompt->setFocus();
    showPicker("Ctrl+Shift+P");
    filter->setText("/rewind");
    QCOMPARE(passages->count(), 1);
    const auto rewindLabel = passages->currentItem()->text();
    filter->setText("/undo");
    QCOMPARE(passages->count(), 1);
    QCOMPARE(passages->currentItem()->text(), rewindLabel);
    QTest::keyClick(filter, Qt::Key_Return);
    QTRY_VERIFY(passages->isVisible() && passages->count() == 2);
    filter->setText("Revised");
    QTRY_COMPARE(passages->count(), 1);
    capture(reopened, "rewind");
    QTest::keyClick(filter, Qt::Key_Return);
    QTRY_VERIFY(preview() && preview()->isVisible());
    capture(preview(), "confirm-rewind");
    auto *create =
        preview()->findChild<QPushButton *>("NeverDHarnessCreateThread");
    QVERIFY(create);
    create->click();
    QTRY_VERIFY(!preview() && historyButton->isEnabled());
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Revised question");
    auto *include =
        reopened->findChild<QAbstractButton *>("NeverDHarnessIncludeContext");
    QVERIFY(include && !include->isChecked());
    QCOMPARE(
        reopened->findChildren<QWidget *>("NeverDHarnessUserMessage").size(),
        1);
    QCOMPARE(model.Requests.size(), 6);
    capture(reopened, "rewound-draft");

    historyButton->click();
    QTRY_VERIFY(menu->isVisible());
    QAction *rewound = nullptr;
    for (auto *choice : menu->actions())
      if (choice->isChecked())
        rewound = choice;
    QVERIFY(rewound && !rewound->data().toString().isEmpty());
    const auto rewoundName = rewound->objectName();
    QTest::mouseClick(menu, Qt::RightButton, Qt::NoModifier,
                      menu->actionGeometry(rewound).center());
    auto *manage = reopened->findChild<QMenu *>("NeverDHarnessChatActions");
    QTRY_VERIFY(manage && manage->isVisible());
    auto *archive = manage->findChild<QAction *>("NeverDHarnessArchiveChat");
    QVERIFY(archive);
    manage->hide();
    archive->trigger();
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    QTRY_VERIFY(historyButton->isEnabled());
    QCOMPARE(model.Requests.size(), 6);

    // A saved effort belongs to the chat, not the panel or its next draft.
    auto *localEffort =
        reopened->findChild<QToolButton *>("NeverDHarnessEffort");
    QVERIFY(localEffort && localEffort->isEnabled());
    QTRY_COMPARE(localEffort->text(), pickedEffort);
    savedModel->click();
    auto *modelMenu = reopened->findChild<QMenu *>("NeverDHarnessModelMenu");
    QVERIFY(modelMenu);
    QTRY_VERIFY(modelMenu->isVisible());
    capture(modelMenu, "model-menu");
    auto *choose = modelMenu->findChild<QAction *>("NeverDHarnessSetChatModel");
    QVERIFY(choose);
    modelMenu->hide();
    choose->trigger();
    auto *modelId = reopened->findChild<QLineEdit *>("NeverDHarnessModelId");
    QVERIFY(modelId && modelId->isVisible());
    modelId->setText("mock-local");
    capture(reopened, "pick-model");
    QTest::keyClick(modelId, Qt::Key_Return);
    QTRY_COMPARE(savedModel->text(), QStringLiteral("mock-local"));
    QTRY_VERIFY(!modelId->isVisible() && startChat->isEnabled());
    QCOMPARE(localEffort->text(), pickedEffort);
    startChat->click();
    QTRY_VERIFY(!newestQuestion() && reopenedPrompt->toPlainText().isEmpty());
    QTRY_VERIFY(startChat->isEnabled());
    QCOMPARE(localEffort->text(), defaultEffort);
    QCOMPARE(savedModel->text(), QStringLiteral("mock"));
    reopenedPrompt->setPlainText("Second draft");
    capture(reopened, "second-draft");
    historyButton->click();
    QTRY_VERIFY(menu->isVisible());
    capture(menu, "sessions");
    auto *original = menu->findChild<QAction *>("NeverDHarnessSession:");
    QVERIFY(original);
    menu->hide();
    original->trigger();
    QTRY_VERIFY(newestQuestion());
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Keep this draft");
    QCOMPARE(localEffort->text(), pickedEffort);
    QCOMPARE(savedModel->text(), QStringLiteral("mock-local"));
    capture(reopened, "original-draft");
    // The cycle order is the same as History, including the initial chat
    // whose key is the empty string. Like the standalone composer, macOS
    // uses physical Control so the system's Command+Tab is untouched.
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    reopenedPrompt->setFocus();
    QTRY_VERIFY(reopenedPrompt->hasFocus());
#ifdef Q_OS_MACOS
    const auto cycle = Qt::MetaModifier;
#else
    const auto cycle = Qt::ControlModifier;
#endif
    QTest::keyClick(reopenedPrompt, Qt::Key_Tab, cycle);
    QTRY_COMPARE(reopenedPrompt->toPlainText(), QStringLiteral("Second draft"));
    QTRY_VERIFY(historyButton->isEnabled());
    QCOMPARE(localEffort->text(), defaultEffort);
    QCOMPARE(savedModel->text(), QStringLiteral("mock"));
    QTest::keyClick(reopenedPrompt, Qt::Key_Backtab, cycle | Qt::ShiftModifier);
    QTRY_COMPARE(reopenedPrompt->toPlainText(),
                 QStringLiteral("Keep this draft"));
    QTRY_VERIFY(historyButton->isEnabled());
    QCOMPARE(localEffort->text(), pickedEffort);
    QCOMPARE(savedModel->text(), QStringLiteral("mock-local"));
    QCOMPARE(model.Requests.size(), 6);
    QCOMPARE(newestQuestion()->findChild<QTextBrowser *>()->toPlainText(),
             "Revised question");
    historyButton->click();
    QTRY_VERIFY(menu->isVisible());
    auto *rename = menu->findChild<QAction *>("NeverDHarnessRenameChat");
    QVERIFY(rename);
    menu->hide();
    rename->trigger();
    auto *name = reopened->findChild<QLineEdit *>("NeverDHarnessChatName");
    QVERIFY(name && name->isVisible());
    name->setText("Design & review");
    QTest::keyClick(name, Qt::Key_Return);
    QTRY_VERIFY(!name->isVisible() && historyButton->isEnabled());
    historyButton->click();
    QTRY_VERIFY(menu->isVisible());
    original = menu->findChild<QAction *>("NeverDHarnessSession:");
    QVERIFY(original && original->text().contains("Design && review"));
    QAction *second = nullptr;
    for (auto *choice : menu->actions())
      if (choice->objectName().startsWith("NeverDHarnessSession:") &&
          choice != original)
        second = choice;
    QVERIFY(second);
    menu->hide();
    second->trigger();
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Second draft");
    QCOMPARE(localEffort->text(), defaultEffort);
    QCOMPARE(model.Requests.size(), 6);

    // The right mouse button must not activate the row first. Escape is
    // safe, and deleting a different row preserves this chat's draft.
    const auto rowAction = [&](const char *action, bool keyboard) {
      historyButton->click();
      QTRY_VERIFY(menu->isVisible());
      auto *row = menu->findChild<QAction *>("NeverDHarnessSession:");
      QVERIFY(row && !row->isChecked());
      if (keyboard) {
        menu->setActiveAction(row);
        QContextMenuEvent context(QContextMenuEvent::Keyboard, QPoint{},
                                  QPoint{});
        QApplication::sendEvent(menu, &context);
      } else {
        QTest::mouseClick(menu, Qt::RightButton, Qt::NoModifier,
                          menu->actionGeometry(row).center());
      }
      auto *actions = reopened->findChild<QMenu *>("NeverDHarnessChatActions");
      QVERIFY(actions);
      QTRY_VERIFY(actions->isVisible());
      QVERIFY(menu->isVisible());
      QCOMPARE(menu->activeAction(), row);
      if (!keyboard && QByteArray(action) == "NeverDHarnessDeleteChat")
        capture(actions, "chat-actions");
      auto *item = actions->findChild<QAction *>(QLatin1String(action));
      QVERIFY(item && item->isEnabled());
      actions->setActiveAction(item);
      if (!keyboard && QByteArray(action) == "NeverDHarnessDeleteChat")
        QTest::mouseClick(actions, Qt::LeftButton, {},
                          actions->actionGeometry(item).center());
      else
        QTest::keyClick(actions, Qt::Key_Return);
      QTRY_VERIFY(!menu->isVisible() && !QApplication::activePopupWidget());
    };
    const auto confirmation = [&] {
      return reopened->findChild<QDialog *>("NeverDHarnessConfirmRemoval");
    };
    rowAction("NeverDHarnessPinChat", false);
    QTRY_VERIFY(historyButton->isEnabled());
    rowAction("NeverDHarnessRenameChat", true);
    QTRY_VERIFY(name->isVisible());
    QCOMPARE(name->text(), QStringLiteral("Design & review"));
    name->setText("Check & revise");
    QTest::keyClick(name, Qt::Key_Return);
    QTRY_VERIFY(!name->isVisible() && historyButton->isEnabled());
    rowAction("NeverDHarnessRowPrompt", false);
    auto *target = reopened->findChild<QLabel *>("NeverDHarnessPromptTarget");
    auto *field =
        reopened->findChild<QPlainTextEdit *>("NeverDHarnessInstructions");
    auto *savePrompt =
        reopened->findChild<QPushButton *>("NeverDHarnessSavePrompt");
    auto *fileTab =
        reopened->findChild<QPushButton *>("NeverDHarnessFileScope");
    QVERIFY(target && field && savePrompt && fileTab);
    QTRY_VERIFY(target->isVisible() && field->isVisible());
    QCOMPARE(target->text(), QStringLiteral("Check & revise"));
    QVERIFY(!fileTab->isVisible());
    field->setPlainText("List the changes in reverse chronological order.");
    capture(reopened, "other-chat-prompt");
    savePrompt->click();
    QTRY_VERIFY(!field->isVisible() && historyButton->isEnabled());
    QCOMPARE(reopenedPrompt->toPlainText(), QStringLiteral("Second draft"));
    rowAction("NeverDHarnessRowPrompt", true);
    QTRY_VERIFY(field->isVisible());
    QCOMPARE(field->toPlainText(),
             "List the changes in reverse chronological order.");
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    field->setFocus();
    QTRY_VERIFY(field->hasFocus());
    QTest::keyClick(field, Qt::Key_Escape);
    QTRY_VERIFY(!field->isVisible() && historyButton->isEnabled());
    QCOMPARE(model.Requests.size(), 6);
    rowAction("NeverDHarnessDeleteChat", false);
    QTRY_VERIFY(confirmation() && confirmation()->isVisible());
    QTest::keyClick(confirmation(), Qt::Key_Escape);
    QTRY_VERIFY(!confirmation());
    QCOMPARE(reopenedPrompt->toPlainText(), QStringLiteral("Second draft"));
    rowAction("NeverDHarnessDeleteChat", true);
    QTRY_VERIFY(confirmation() && confirmation()->isVisible());
    auto *remove =
        confirmation()->findChild<QPushButton *>("NeverDHarnessConfirmDelete");
    QVERIFY(remove && !remove->isDefault());
    remove->click();
    QTRY_VERIFY(!confirmation() && historyButton->isEnabled());
    QCOMPARE(reopenedPrompt->toPlainText(), QStringLiteral("Second draft"));
    historyButton->click();
    QTRY_VERIFY(menu->isVisible());
    QVERIFY(!menu->findChild<QAction *>("NeverDHarnessSession:"));
    auto *clear = menu->findChild<QAction *>("NeverDHarnessClearChats");
    QVERIFY(clear);
    menu->hide();
    clear->trigger();
    QTRY_VERIFY(confirmation() && confirmation()->isVisible());
    auto *warning =
        confirmation()->findChild<QLabel *>("NeverDHarnessDecisionDetail");
    QVERIFY(warning && warning->text().contains("Archived chats are kept"));
    QVERIFY(warning->wordWrap() &&
            warning->height() >= warning->heightForWidth(warning->width()));
    capture(confirmation(), "clear-chats");
    QTest::keyClick(confirmation(), Qt::Key_Escape);
    QTRY_VERIFY(!confirmation());
    QCOMPARE(reopenedPrompt->toPlainText(), QStringLiteral("Second draft"));
    historyButton->click();
    QTRY_VERIFY(menu->isVisible());
    clear = menu->findChild<QAction *>("NeverDHarnessClearChats");
    QVERIFY(clear);
    menu->hide();
    clear->trigger();
    QTRY_VERIFY(confirmation() && confirmation()->isVisible());
    remove =
        confirmation()->findChild<QPushButton *>("NeverDHarnessConfirmDelete");
    QVERIFY(remove);
    remove->click();
    QTRY_VERIFY(!confirmation() && historyButton->isEnabled());
    QTRY_VERIFY(reopenedPrompt->toPlainText().isEmpty());
    QCOMPARE(savedModel->text(), QStringLiteral("mock"));
    QCOMPARE(localEffort->text(), defaultEffort);
    QVERIFY(!newestQuestion());
    // Clearing visible history must leave an archived chat and draft intact.
    historyButton->click();
    QTRY_VERIFY(menu->isVisible());
    auto *archived = menu->findChild<QAction *>("NeverDHarnessArchivedChats");
    QVERIFY(archived);
    menu->hide();
    archived->trigger();
    QTRY_VERIFY(passages->isVisible() && passages->count() == 1);
    capture(reopened, "archived");
    QTest::keyClick(filter, Qt::Key_Return);
    QTRY_VERIFY(historyButton->isEnabled());
    historyButton->click();
    QTRY_VERIFY(menu->isVisible());
    auto *restored = menu->findChild<QAction *>(rewoundName);
    QVERIFY(restored);
    menu->hide();
    restored->trigger();
    QTRY_COMPARE(reopenedPrompt->toPlainText(), "Revised question");
    QCOMPARE(model.Requests.size(), 6);
    reopenedPrompt->setPlainText("Another draft");
    QTRY_VERIFY(startChat->isEnabled());
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    reopenedPrompt->setFocus();
    QTRY_COMPARE(QApplication::focusWidget(), reopenedPrompt);
    QTest::keySequence(reopenedPrompt, QKeySequence::New);
    QTRY_VERIFY(reopenedPrompt->toPlainText().isEmpty());
    QCOMPARE(model.Requests.size(), 6);

    // A real pause must survive the answer, not just change an icon. Hide
    // and reopen the panel, then explicitly resume. Preserve the next draft
    // and do not transmit either the unchecked selection or the draft.
    QTRY_VERIFY(startChat->isEnabled());
    const auto noSelection = [&] {
      if (include->isChecked())
        include->click();
      QVERIFY(!include->isChecked());
    };
    noSelection();
    reopenedPrompt->setPlainText("请概括这次改动。");
    reopenedSend->click();
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 7, 12000);
    QVERIFY(!QJsonDocument(model.Requests.at(6))
                 .toJson()
                 .contains("Live workbench selection"));
    auto *after = reopened->findChild<QToolButton *>("NeverDHarnessEnqueue");
    auto *heldQueue = reopened->findChild<QToolButton *>("NeverDHarnessQueue");
    auto *resumeQueue =
        reopened->findChild<QToolButton *>("NeverDHarnessQueuePause");
    QVERIFY(after && heldQueue && resumeQueue);
    noSelection();
    const QString followUp = QStringLiteral("列一下验证步骤。");
    reopenedPrompt->setPlainText(followUp);
    QTRY_VERIFY(after->isVisible() && after->isEnabled());
    after->click();
    QTRY_VERIFY(heldQueue->isVisible() && heldQueue->isEnabled());
    resumeQueue->click();
    QTRY_VERIFY(heldQueue->isEnabled() && resumeQueue->isChecked());
    const QString nextDraft = QStringLiteral("我再对照一下。");
    reopenedPrompt->setPlainText(nextDraft);
    reopenedBall->click();
    QTRY_VERIFY(!reopened->isVisible());
    model.respond(6, answer("将窗口操作收进了更多菜单。"));
    QTRY_COMPARE(reopenedSend->text(), QStringLiteral("Send"));
    reopenedBall->click();
    QTRY_VERIFY(heldQueue->isVisible() && heldQueue->isEnabled());
    QCOMPARE(model.Requests.size(), 7);
    QCOMPARE(reopenedPrompt->toPlainText(), nextDraft);
    resumeQueue->click();
    QTRY_COMPARE_WITH_TIMEOUT(model.Requests.size(), 8, 12000);
    const auto requestAgain = QJsonDocument(model.Requests.at(7)).toJson();
    QVERIFY(requestAgain.contains(followUp.toUtf8()));
    QVERIFY(!requestAgain.contains(nextDraft.toUtf8()));
    QVERIFY(!requestAgain.contains("Live workbench selection"));
    // Searching a streaming conversation updates the count without moving
    // off the selected question when the answer adds a second occurrence.
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    reopenedPrompt->setFocus();
    QTRY_VERIFY(reopenedPrompt->hasFocus());
    QTest::keySequence(reopenedPrompt, QKeySequence::Find);
    QTRY_VERIFY(find->isVisible());
    find->setText(QStringLiteral("验证步骤"));
    QTRY_COMPARE(counter->text(), QStringLiteral("1 / 1"));
    model.respond(
        7, answer("## 验证步骤\n\n1. 打开新会话。\n2. 拖出窗口，再收回工作台。"
                  "\n3. 确认未发送的草稿仍在。"));
    QTRY_VERIFY(!heldQueue->isVisible() && startChat->isEnabled());
    QTRY_COMPARE(counter->text(), QStringLiteral("1 / 2"));
    QCOMPARE(newestQuestion()
                 ->findChild<QTextBrowser *>()
                 ->textCursor()
                 .selectedText(),
             QStringLiteral("验证步骤"));
    QTest::keyClick(find, Qt::Key_Escape);
    QCOMPARE(reopenedPrompt->toPlainText(), nextDraft);

    // A language switch also applies to lazy menus and the row-specific
    // action. Fork through a completed reply without sending another turn.
    QSettings().setValue("ui/language", "zh-CN");
    QEvent languageChange(QEvent::LanguageChange);
    QApplication::sendEvent(reopenedBall, &languageChange);
    QTRY_COMPARE(moreChat->toolTip(), QStringLiteral("更多操作"));
    auto *speaker = reopened->findChild<QLabel *>("NeverDHarnessSpeaker");
    auto *timing =
        reopened->findChild<QToolButton *>("NeverDHarnessTurnDetails");
    QVERIFY(speaker && timing);
    QVERIFY(
        !reopened->findChild<QToolButton *>("NeverDHarnessExecutionToggle"));
    QTRY_COMPARE(speaker->text(), QStringLiteral("你"));
    QTRY_VERIFY(
        timing->toolTip().startsWith(QStringLiteral("查看 token 用量")));
    capture(reopened, "zh-chat");
    moreChat->click();
    QTRY_VERIFY(moreActions->isVisible());
    capture(moreActions, "zh-more");
    auto *usage =
        moreActions->findChild<QAction *>("NeverDHarnessAction:usage");
    QVERIFY(usage && usage->isEnabled());
    moreActions->setActiveAction(usage);
    QTest::keyClick(moreActions, Qt::Key_Return);
    auto *meter =
        reopened->findChild<QToolButton *>("NeverDHarnessContextMeter");
    QVERIFY(meter && meter->isVisible());
    const auto usageMenu = [&] {
      return reopened->findChild<QMenu *>("NeverDHarnessUsage");
    };
    QTRY_VERIFY(usageMenu() && usageMenu()->isVisible());
    auto *requests = usageMenu()->findChild<QLabel *>("NeverDHarnessRequests");
    auto *reported = usageMenu()->findChild<QLabel *>("NeverDHarnessReported");
    QVERIFY(requests && reported);
    QCOMPARE(requests->text(),
             QStringLiteral("本会话共 2 次请求 · 其中标题 0 次"));
    QCOMPARE(reported->text(), QStringLiteral("已上报：输入 24 / 输出 14"));
    capture(usageMenu(), "zh-usage");
    QTest::keyClick(usageMenu(), Qt::Key_Escape);
    QTRY_VERIFY(!usageMenu()->isVisible());
    QTest::mouseClick(meter, Qt::LeftButton);
    QTRY_VERIFY(usageMenu()->isVisible());
    QTest::keyClick(usageMenu(), Qt::Key_Escape);
    QCOMPARE(reopenedPrompt->toPlainText(), nextDraft);
    QCOMPARE(model.Requests.size(), 8);
    auto replies = reopened->findChildren<QWidget *>("NeverDHarnessReply");
    QCOMPARE(replies.size(), 2);
    auto *reply = replies.last()->findChild<QTextBrowser *>();
    QVERIFY(reply);
    QContextMenuEvent contextMenu(QContextMenuEvent::Mouse, QPoint(8, 6),
                                  reply->viewport()->mapToGlobal(QPoint(8, 6)));
    QApplication::sendEvent(reply->viewport(), &contextMenu);
    QTRY_VERIFY(qobject_cast<QMenu *>(QApplication::activePopupWidget()));
    auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    auto *branch = popup->findChild<QAction *>("NeverDHarnessBranch");
    QVERIFY(branch);
    popup->setActiveAction(branch);
    QTest::keyClick(popup, Qt::Key_Return);
    QTRY_VERIFY(preview() && preview()->isVisible());
    capture(preview(), "zh-fork");
    auto *excerpt =
        preview()->findChild<QLabel *>("NeverDHarnessDecisionQuote");
    QVERIFY(excerpt && excerpt->text().startsWith(QStringLiteral("验证步骤")));
    create = preview()->findChild<QPushButton *>("NeverDHarnessCreateThread");
    QVERIFY(create);
    create->click();
    QTRY_VERIFY(historyButton->isEnabled() &&
                reopenedPrompt->toPlainText().isEmpty());
    QTRY_COMPARE(reopened->findChildren<QWidget *>("NeverDHarnessReply").size(),
                 2);
    QCOMPARE(model.Requests.size(), 8);
  }
#endif
};

QTEST_MAIN(NativeUiTests)
#include "NativeUiTests.moc"
