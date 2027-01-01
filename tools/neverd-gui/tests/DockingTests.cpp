//===- DockingTests.cpp - Floating pane drag regressions ------------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the production docking chrome with native window drag targets.
//===----------------------------------------------------------------------===//

#include "../Config.h"
#include "Docking.h"
#include "Icons.h"
#include "MainWindow.h"
#include "NativeWindowStates.h"
#include "QuickStartDialog.h"
#include "Session.h"
#include "SettingsKeys.h"
#include "Theme.h"
#include "TitleBar.h"
#include "WindowFrame.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCursor>
#include <QDeadlineTimer>
#include <QDebug>
#include <QDir>
#include <QEnterEvent>
#include <QFile>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QHelpEvent>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStyle>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QWindow>
#include <algorithm>
#include <chrono>
#include <future>
#include <kddockwidgets/KDDockWidgets.h>
#include <kddockwidgets/LayoutSaver.h>
#include <kddockwidgets/core/DropArea.h>
#include <kddockwidgets/core/DropIndicatorOverlay.h>
#include <kddockwidgets/core/FloatingWindow.h>
#include <kddockwidgets/core/Group.h>
#include <kddockwidgets/core/MainWindow.h>
#include <kddockwidgets/core/TitleBar.h>
#include <kddockwidgets/qtwidgets/views/DockWidget.h>
#include <kddockwidgets/qtwidgets/views/MainWindow.h>
#include <kddockwidgets/qtwidgets/views/Separator.h>
#include <kddockwidgets/qtwidgets/views/TabBar.h>
#include <kddockwidgets/qtwidgets/views/TitleBar.h>
#include <memory>
#include <thread>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#elif defined(Q_OS_MACOS)
#include <ApplicationServices/ApplicationServices.h>
#endif

using namespace neverd::gui;
namespace KD = KDDockWidgets;

namespace {
bool onWayland() {
  return QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
}

bool canPostPointerEvents() {
#ifdef Q_OS_MACOS
  if (QGuiApplication::platformName() == QLatin1String("cocoa"))
    return CGPreflightPostEventAccess();
#endif
  return true;
}

QString quoted(const QString &text) {
  const QByteArray json =
      QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
  return QString::fromUtf8(json.mid(1, json.size() - 2));
}

/// Only enabled by the disposable GNOME test compositor. QtTest alone cannot
/// provide the trusted pointer serial that Wayland requires to start QDrag.
bool shell(const QString &script) {
  QProcess process;
  process.start(QStringLiteral("gdbus"),
                {QStringLiteral("call"), QStringLiteral("--session"),
                 QStringLiteral("--dest"), QStringLiteral("org.gnome.Shell"),
                 QStringLiteral("--object-path"),
                 QStringLiteral("/org/gnome/Shell"), QStringLiteral("--method"),
                 QStringLiteral("org.gnome.Shell.Eval"), script});
  if (!process.waitForFinished() || process.exitCode() != 0)
    return false;
  const QByteArray result = process.readAllStandardOutput();
  if (!result.startsWith("(true,"))
    qWarning() << result;
  return result.startsWith("(true,");
}

QString nativeWindow(const QWidget &window) {
  return QStringLiteral(
             "global.get_window_actors().map(a => a.meta_window)"
             ".filter(w => w.get_pid() === %1 && w.get_title() === %2).at(-1)")
      .arg(QCoreApplication::applicationPid())
      .arg(quoted(window.windowTitle()));
}

bool place(QWidget &window, QPoint position) {
  if (!onWayland()) {
    window.move(position);
    window.raise();
    window.activateWindow();
    return QTest::qWaitForWindowActive(&window);
  }
  return shell(
      QStringLiteral(
          "(() => { const w = %1; if (!w) throw Error('missing window');"
          "Main.overview.hide(); w.move_frame(true, %2, %3);"
          "Main.activateWindow(w); })()")
          .arg(nativeWindow(window))
          .arg(position.x())
          .arg(position.y()));
}

class Pointer {
  QPointer<QWidget> Pressed;

public:
  bool click(QWidget &widget) {
    const QPoint point = widget.rect().center();
    if (!move(widget, point, false))
      return false;
    QTest::qWait(50);
    if (!button(widget, point, true))
      return false;
    QTest::qWait(50);
    return button(widget, point, false);
  }

  bool move(QWidget &widget, QPoint point, bool held) {
    if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
      QWidget *receiver = Pressed ? Pressed.data() : &widget;
      const QPoint global = widget.mapToGlobal(point);
      QMouseEvent event(QEvent::MouseMove, receiver->mapFromGlobal(global),
                        global, Qt::NoButton,
                        held ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(receiver, &event);
      return true;
    }
    if (onWayland()) {
      QWidget *window = widget.window();
      const QPoint local = widget.mapTo(window, point) +
                           QPoint(window->windowHandle()->frameMargins().left(),
                                  window->windowHandle()->frameMargins().top());
      const qreal scale = window->devicePixelRatioF();
      return shell(
          QStringLiteral(
              "(() => { const w = %1; if (!w) throw Error('missing window');"
              "const r = w.get_buffer_rect(); "
              "global.neverdTestPointer.notify_absolute_motion("
              "imports.gi.GLib.get_monotonic_time(), r.x + %2, r.y + %3); })()")
              .arg(nativeWindow(*window))
              .arg(qRound(local.x() * scale))
              .arg(qRound(local.y() * scale)));
    }
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QLatin1String("windows")) {
      // Send motion through the same native input queue as the buttons. A
      // cursor warp can change position without advancing a system move loop.
      QWidget *window = widget.window();
      const QPoint local = widget.mapTo(window, point);
      const qreal scale = window->devicePixelRatioF();
      POINT native{qRound(local.x() * scale), qRound(local.y() * scale)};
      if (!ClientToScreen(reinterpret_cast<HWND>(window->winId()), &native))
        return false;
      const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
      const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
      if (width <= 1 || height <= 1)
        return false;
      // Win32 absolute mouse coordinates span the inclusive 16-bit range.
      constexpr qint64 absoluteMaximum = 65535;
      INPUT input{};
      input.type = INPUT_MOUSE;
      input.mi.dx =
          static_cast<LONG>((native.x - GetSystemMetrics(SM_XVIRTUALSCREEN)) *
                            absoluteMaximum / (width - 1));
      input.mi.dy =
          static_cast<LONG>((native.y - GetSystemMetrics(SM_YVIRTUALSCREEN)) *
                            absoluteMaximum / (height - 1));
      input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE |
                         MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE_NOCOALESCE;
      return SendInput(1, &input, sizeof(input)) == 1;
    }
#endif
    const QPoint global = widget.mapToGlobal(point);
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
      QCursor::setPos(global);
      return true;
    }
#ifdef Q_OS_MACOS
    // Cocoa's QCursor::setPos posts an ordinary mouse-moved event. Sending it
    // before a held drag would inject a second, incompatible event type.
    if (QGuiApplication::platformName() == QLatin1String("cocoa"))
      return nativeMouse(held ? kCGEventLeftMouseDragged : kCGEventMouseMoved,
                         global);
#endif
    QCursor::setPos(global);
    QWidget *receiver = Pressed ? Pressed.data() : &widget;
    QMouseEvent event(QEvent::MouseMove, receiver->mapFromGlobal(global),
                      global, Qt::NoButton,
                      held ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(receiver, &event);
    return true;
  }

  bool button(QWidget &widget, QPoint point, bool pressed) {
    // An offscreen widget has no OS window to receive native mouse input,
    // including when the test host itself is Windows or macOS.
    if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
      if (pressed) {
        Pressed = &widget;
        QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, point);
      } else {
        QWidget *receiver = Pressed ? Pressed.data() : &widget;
        QTest::mouseRelease(receiver, Qt::LeftButton, Qt::NoModifier,
                            receiver->mapFromGlobal(widget.mapToGlobal(point)));
        Pressed.clear();
      }
      return true;
    }
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
      QProcess process;
      process.start(
          QStringLiteral("xdotool"),
          {pressed ? QStringLiteral("mousedown") : QStringLiteral("mouseup"),
           QStringLiteral("1")});
      return process.waitForFinished() && process.exitCode() == 0;
    }
    if (onWayland())
      return shell(QStringLiteral("global.neverdTestPointer.notify_button("
                                  "imports.gi.GLib.get_monotonic_time(), 1, "
                                  "imports.gi.Clutter.ButtonState.%1)")
                       .arg(pressed ? QStringLiteral("PRESSED")
                                    : QStringLiteral("RELEASED")));
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QLatin1String("windows")) {
      INPUT input{};
      input.type = INPUT_MOUSE;
      input.mi.dwFlags = pressed ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
      return SendInput(1, &input, sizeof(input)) == 1;
    }
#elif defined(Q_OS_MACOS)
    if (QGuiApplication::platformName() == QLatin1String("cocoa"))
      return nativeMouse(pressed ? kCGEventLeftMouseDown : kCGEventLeftMouseUp,
                         QCursor::pos());
#endif
    if (pressed) {
      Pressed = &widget;
      QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, point);
    } else {
      QWidget *receiver = Pressed ? Pressed.data() : &widget;
      QTest::mouseRelease(receiver, Qt::LeftButton, Qt::NoModifier,
                          receiver->mapFromGlobal(widget.mapToGlobal(point)));
      Pressed.clear();
    }
    return true;
  }

#ifdef Q_OS_WIN
  std::future<std::pair<bool, bool>> finishWindowsDrag(QWidget &widget,
                                                       QPoint destination) {
    const auto scale = widget.window()->devicePixelRatioF();
    const auto local = widget.mapTo(widget.window(), destination);
    POINT position{qRound(local.x() * scale), qRound(local.y() * scale)};
    const auto handle = reinterpret_cast<HWND>(widget.window()->winId());
    ClientToScreen(handle, &position);
    const DWORD thread = GetWindowThreadProcessId(handle, nullptr);
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    // A system resize runs a native modal loop. Its completion must not depend
    // on Qt timers; only copied native coordinates cross the thread boundary.
    return std::async(std::launch::async, [=] {
      // Press delivery can wait behind initial widget/model work. Do not send
      // the complete drag before Windows has begun tracking that press.
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(3);
      bool tracking = false;
      while (std::chrono::steady_clock::now() < deadline) {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (GetGUIThreadInfo(thread, &info) && (info.flags & GUI_INMOVESIZE) &&
            info.hwndMoveSize == handle) {
          tracking = true;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      INPUT motion{};
      motion.type = INPUT_MOUSE;
      motion.mi.dx = LONG(qint64(position.x - left) * 65535 / (width - 1));
      motion.mi.dy = LONG(qint64(position.y - top) * 65535 / (height - 1));
      motion.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE |
                          MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE_NOCOALESCE;
      const bool moved = tracking && SendInput(1, &motion, sizeof(motion)) == 1;
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      INPUT release{};
      release.type = INPUT_MOUSE;
      release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
      const bool released = SendInput(1, &release, sizeof(release)) == 1;
      const auto finishDeadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(3);
      bool finished = false;
      while (std::chrono::steady_clock::now() < finishDeadline) {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (GetGUIThreadInfo(thread, &info) &&
            (!(info.flags & GUI_INMOVESIZE) || info.hwndMoveSize != handle)) {
          finished = true;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      return std::make_pair(moved, released && finished);
    });
  }
#endif

#ifdef Q_OS_MACOS
  std::future<std::pair<bool, bool>> finishNativeDrag(QPoint destination) {
    // Cocoa tracks a system move or resize in an AppKit loop that does not
    // service Qt timers. Deliver motion and release independently of that loop.
    // Only copied screen coordinates cross threads; widgets stay on the GUI
    // thread.
    return std::async(std::launch::async, [destination] {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      const bool moved = nativeMouse(kCGEventLeftMouseDragged, destination);
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      const bool released = nativeMouse(kCGEventLeftMouseUp, destination);
      return std::make_pair(moved, released);
    });
  }

private:
  static bool nativeMouse(CGEventType type, QPoint point) {
    CGEventRef event = CGEventCreateMouseEvent(
        nullptr, type, CGPointMake(point.x(), point.y()), kCGMouseButtonLeft);
    if (!event)
      return false;
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
    return true;
  }
#endif
};

struct Desktop {
  KD::QtWidgets::MainWindow Window{QStringLiteral("drag-workbench")};
  KD::QtWidgets::DockWidget Target{QStringLiteral("target")};
  KD::QtWidgets::DockWidget Source{QStringLiteral("source")};

  Desktop() {
    Window.setWindowTitle(QStringLiteral("Docking test workbench"));
    const QSize screen = Window.screen()->availableGeometry().size();
    Window.resize(std::min(950, screen.width() * 3 / 5),
                  std::min(650, screen.height() * 2 / 3));
    WindowFrame::attach(Window);
    Target.setTitle(QStringLiteral("Target pane"));
    Target.setWidget(new QLabel(QStringLiteral("Target")));
    Source.setTitle(QStringLiteral("Source pane"));
    Source.setIcon(QApplication::style()->standardIcon(QStyle::SP_FileIcon));
    auto *source = new QPushButton(QStringLiteral("Source"));
    source->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    Source.setWidget(source);
    Window.addDockWidget(&Target, KD::Location_OnLeft);
    Target.addDockWidgetAsTab(&Source);
    Window.show();
  }

  QWidget *floatSource() {
    Source.setFloating(true);
    auto *floating = Source.QWidget::window();
    const QSize screen = Window.screen()->availableGeometry().size();
    floating->resize(std::min(450, screen.width() / 3),
                     std::min(350, screen.height() / 2));
    // A window manager may map a new window below the focused one. Without a
    // compositor, one entirely behind the workbench would never be exposed.
    floating->raise();
    return floating;
  }

  /// What a test saw of \p Widget's top-level window when it was not exposed.
  static QByteArray windowState(const QWidget *Widget) {
    const QWindow *Handle = Widget->windowHandle();
    const QRect Frame = Widget->frameGeometry();
    return QStringLiteral(
               "%1: widget visible %2, handle %3, handle visible %4, exposed "
               "%5, frame %6,%7 %8x%9")
        .arg(QString::fromLatin1(Widget->metaObject()->className()))
        .arg(Widget->isVisible())
        .arg(Handle != nullptr)
        .arg(Handle && Handle->isVisible())
        .arg(Handle && Handle->isExposed())
        .arg(Frame.x())
        .arg(Frame.y())
        .arg(Frame.width())
        .arg(Frame.height())
        .toUtf8();
  }

  KD::QtWidgets::TitleBar *titleBar() const {
    for (auto *bar :
         Source.QWidget::window()->findChildren<KD::QtWidgets::TitleBar *>())
      if (bar->isVisible())
        return bar;
    return nullptr;
  }

  QAbstractButton *lockButton() const {
    return Source.QWidget::window()->findChild<QAbstractButton *>(
        QStringLiteral("floatingLockButton"));
  }
};
} // namespace

class DockingTests : public QObject {
  Q_OBJECT
  QTemporaryDir Settings;

private slots:
  void initTestCase() {
    QVERIFY(Settings.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("NeverDTests"));
    QCoreApplication::setApplicationName(QStringLiteral("DockingTests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       Settings.path());
    Theme::instance().apply();
    configureDocking();
    if (onWayland() && qEnvironmentVariableIsSet("NEVERD_TEST_GNOME_POINTER")) {
      QVERIFY(shell(QStringLiteral(
          "Main.overview.hide(); global.neverdTestPointer = "
          "imports.gi.Clutter.get_default_backend().get_default_seat()"
          ".create_virtual_device(imports.gi.Clutter.InputDeviceType.POINTER_"
          "DEVICE); global.neverdTestPointer.notify_absolute_motion("
          "imports.gi.GLib.get_monotonic_time(), global.stage.width / 2, "
          "global.stage.height / 2);")));
      // A pointer left at (0, 0) can reopen GNOME's overview via its hot
      // corner after startup, consuming the first window-control gestures.
      QTest::qWait(750); // Finish leaving the compositor's startup overview.
    }
  }

  void dividerFollowsTheWholeDockEdge_data() {
    QTest::addColumn<int>("choice");
    QTest::addColumn<bool>("beside");
    for (auto choice :
         {Theme::Choice::Dark, Theme::Choice::Light,
          Theme::Choice::HighContrastDark, Theme::Choice::HighContrastLight,
          Theme::Choice::System}) {
      const auto tag = Theme::choiceName(choice).toLatin1();
      QTest::newRow((tag + "-beside").constData()) << int(choice) << true;
      QTest::newRow((tag + "-stacked").constData()) << int(choice) << false;
    }
  }

  void dividerFollowsTheWholeDockEdge() {
    QFETCH(int, choice);
    QFETCH(bool, beside);
    auto &theme = Theme::instance();
    const auto restore = qScopeGuard(
        [&theme, previous = theme.choice()] { theme.setChoice(previous); });
    theme.setChoice(Theme::Choice(choice));
    Desktop desktop;
    KD::QtWidgets::DockWidget branch(QStringLiteral("branch"));
    branch.setWidget(new QLabel(QStringLiteral("Branch")));
    desktop.Window.addDockWidget(&branch, beside ? KD::Location_OnBottom
                                                 : KD::Location_OnRight);
    KD::QtWidgets::DockWidget pane(QStringLiteral("other"));
    pane.setWidget(new QLabel(QStringLiteral("Other pane")));
    desktop.Window.addDockWidget(&pane, beside ? KD::Location_OnRight
                                               : KD::Location_OnBottom);
    QVERIFY(QTest::qWaitForWindowExposed(&desktop.Window));
    QWidget *divider = nullptr;
    for (QWidget *edge :
         desktop.Window.findChildren<KD::QtWidgets::Separator *>()) {
      if (edge->isVisible() && (edge->height() > edge->width()) == beside) {
        divider = edge;
        break;
      }
    }
    QVERIFY(divider);
    const auto geometry = divider->geometry();
    QCOMPARE(beside ? divider->width() : divider->height(), 5);
    const auto at = [beside](int cross, int along) {
      return beside ? QPoint(cross, along) : QPoint(along, cross);
    };
    const auto idle = theme.chrome("DockSeparator");
    const auto active = theme.chrome("ResizeTrack");
    const auto shows = [&](const QColor &ink) {
      // A partial grab can shift a snapped edge by a pixel at fractional
      // scale. Inspect the composited window, including the T-junction.
      const auto image = desktop.Window.grab().toImage();
      const auto scale = image.devicePixelRatio();
      const auto origin = divider->mapTo(&desktop.Window, QPoint());
      const auto start = origin * scale;
      const QPoint size(divider->width(), divider->height());
      const auto extent = (origin + size) * scale - start;
      const auto center = (origin + at(2, 0)) * scale - start;
      const int width = beside ? extent.x() : extent.y();
      const int length = beside ? extent.y() : extent.x();
      for (int c = 0; c < width; ++c) {
        // Sample the thickness away from the ends: the high-contrast
        // tab outline there can use the same color as the resize track.
        if (c != (beside ? center.x() : center.y()) &&
            (ink != active ||
             image.pixelColor(start + at(c, length / 4)) != ink))
          continue;
        for (int i = 0; i < length; ++i)
          if (image.pixelColor(start + at(c, i)) != ink)
            return false;
      }
      return true;
    };
    // Enter close to an end, not inside the old centered grip.
    const auto point = at(2, 12);
    QEnterEvent enter(point, divider->mapTo(&desktop.Window, point),
                      divider->mapToGlobal(point));
    QCoreApplication::sendEvent(divider, &enter);
    // Wait for the midpoint to settle before checking both ends.
    const auto middle = [&] {
      const auto image = divider->grab().toImage();
      return image.pixelColor(image.rect().center());
    };
    QTRY_COMPARE(middle(), active);
    QCOMPARE(divider->geometry(), geometry);
    const auto captures = qEnvironmentVariable("NEVERD_DOCK_CAPTURE_DIR");
    const auto capture = [&](const QString &prefix) {
      return captures.isEmpty() ||
             (QDir().mkpath(captures) &&
              desktop.Window.grab().save(captures + prefix +
                                         QTest::currentDataTag() + ".png"));
    };
    QVERIFY(capture("/divider-"));
    QVERIFY(shows(active));
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(divider, &leave);
    QTRY_VERIFY(shows(idle));
#ifndef Q_OS_WIN
    // KDDockWidgets checks the real button state on Windows. Elsewhere
    // verify a press lights both ends immediately, even during a drag.
    const auto move = at(24, 0);
    QTest::mousePress(divider, Qt::LeftButton, {}, point);
    const bool pressed = shows(active);
    QTest::mouseMove(divider, point + move);
    QCoreApplication::sendEvent(divider, &leave);
    const bool held = shows(active);
    const bool captured = capture("/held-");
    QTest::mouseRelease(divider, Qt::LeftButton, {}, point);
    QVERIFY(captured);
    QVERIFY(pressed);
    QVERIFY(held);
    QCOMPARE(divider->geometry(), geometry.translated(move));
    QCoreApplication::sendEvent(divider, &leave);
    QTRY_VERIFY(shows(idle));
#endif
  }

  void crowdedDockTitles_data() {
    QTest::addColumn<int>("choice");
    QTest::addColumn<bool>("mirrored");
    for (auto choice :
         {Theme::Choice::Dark, Theme::Choice::Light,
          Theme::Choice::HighContrastDark, Theme::Choice::HighContrastLight,
          Theme::Choice::System}) {
      const auto tag = Theme::choiceName(choice).toLatin1();
      QTest::newRow(tag.constData()) << int(choice) << false;
      QTest::newRow((tag + "-rtl-large").constData()) << int(choice) << true;
    }
  }

  void crowdedDockTitles() {
    QFETCH(int, choice);
    QFETCH(bool, mirrored);
    auto &theme = Theme::instance();
    const auto previous = theme.choice();
    const auto restore = qScopeGuard([&] {
      QToolTip::hideText();
      theme.setChoice(previous);
    });
    theme.setChoice(Theme::Choice(choice));
    Desktop desktop;
    desktop.Target.setTitle(QStringLiteral("Imports"));
    desktop.Target.setIcon(icon("imports"));
    desktop.Source.setTitle(QStringLiteral("Intermediate representation-A"));
    desktop.Source.setIcon(icon("pseudocode"));
    QVERIFY(QTest::qWaitForWindowExposed(&desktop.Window));
    QTabBar *bar = desktop.Window.findChild<KD::QtWidgets::TabBar *>();
    QVERIFY(bar);
    if (mirrored) {
      bar->setLayoutDirection(Qt::RightToLeft);
      auto font = bar->font();
      font.setPixelSize(22);
      bar->setFont(font);
    }
    QCOMPARE(bar->tabText(1), desktop.Source.title());
    QCOMPARE(bar->elideMode(), Qt::ElideMiddle);
    bar->resize(bar->sizeHint());
    const int shortWidth = bar->tabRect(0).width();
    const int longWidth = bar->tabRect(1).width();
    const auto fullSize = bar->size();
    const auto captures = qEnvironmentVariable("NEVERD_DOCK_CAPTURE_DIR");
    const auto capture = [&](const QString &state) {
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        QVERIFY(bar->grab().save(captures + "/tabs-" + QTest::currentDataTag() +
                                 "-" + state + ".png"));
      }
    };
    capture("full");
    // Only the long title gives way. Two otherwise identical sibling
    // views must still look different after the middle has gone.
    bar->resize(fullSize.width() - bar->fontMetrics().horizontalAdvance(
                                       QStringLiteral("representation")),
                fullSize.height());
    const QRect narrow = bar->tabRect(1);
    QCOMPARE(bar->tabRect(0).width(), shortWidth);
    QVERIFY(narrow.width() < longWidth);
    QVERIFY(bar->rect().contains(narrow));
    capture("narrow");
    const auto first = bar->grab(narrow).toImage();
    desktop.Source.setTitle(QStringLiteral("Intermediate representation-B"));
    QCOMPARE(bar->tabRect(1), narrow);
    QVERIFY(first != bar->grab(narrow).toImage());
    const QPoint at = narrow.center();
    QHelpEvent help(QEvent::ToolTip, at, bar->mapToGlobal(at));
    QCoreApplication::sendEvent(bar, &help);
    QCOMPARE(QTextDocumentFragment::fromHtml(QToolTip::text()).toPlainText(),
             desktop.Source.title());

    // Keep the scroll controls rather than reducing every title to initials.
    bar->resize(narrow.width() + shortWidth / 2, fullSize.height());
    QVERIFY(bar->tabRect(1).width() > shortWidth);
    QList<QToolButton *> arrows;
    for (auto *button :
         bar->findChildren<QToolButton *>(Qt::FindDirectChildrenOnly))
      if (button->arrowType() == Qt::LeftArrow ||
          button->arrowType() == Qt::RightArrow)
        arrows.append(button);
    QCOMPARE(arrows.size(), 2);
    for (auto *arrow : arrows) {
      QVERIFY(arrow->isVisible());
      QVERIFY(arrow->width() >=
              ::neverd::limits::gui_config::kIconButtonFaceSize);
    }
    QVERIFY(!arrows[0]->geometry().intersects(arrows[1]->geometry()));
    if (!arrows[0]->isEnabled())
      arrows.swapItemsAt(0, 1);
    QVERIFY(arrows[0]->isEnabled());
    QVERIFY(!arrows[1]->isEnabled());
    capture("overflow");
    const int selected = bar->currentIndex();
    const QRect beforeScroll = bar->tabRect(0);
    arrows[0]->setAttribute(Qt::WA_UnderMouse, false);
    const auto enabledArrow = arrows[0]->grab().toImage();
    arrows[0]->setAttribute(Qt::WA_UnderMouse);
    const auto hovered = arrows[0]->grab().toImage();
    QVERIFY(hovered != enabledArrow);
    capture("scroll-hover");
    arrows[0]->setDown(true);
    QVERIFY(arrows[0]->grab().toImage() != hovered);
    arrows[0]->setDown(false);
    arrows[0]->setAttribute(Qt::WA_UnderMouse, false);
    QTest::mouseClick(arrows[0], Qt::LeftButton);
    QCOMPARE(bar->currentIndex(), selected);
    QVERIFY(bar->tabRect(0) != beforeScroll);
    QVERIFY(!arrows[0]->isEnabled());
    QVERIFY(arrows[1]->isEnabled());
    QVERIFY(enabledArrow != arrows[0]->grab().toImage());
    capture("scrolled");
    // The replacement title ends in B, not A. Fit the current titles so
    // a different glyph advance cannot leave a spare pixel to distribute.
    bar->resize(bar->sizeHint());
    QCOMPARE(bar->tabRect(0).width(), shortWidth);
    QCOMPARE(bar->tabText(1), desktop.Source.title());

    // A single tab in a thin side pane has no other tabs to scroll to.
    QVERIFY(desktop.Target.close());
    QCOMPARE(bar->count(), 1);
    bar->resize(shortWidth, fullSize.height());
    QVERIFY(bar->rect().contains(bar->tabRect(0)));
    for (auto *arrow : arrows)
      QVERIFY(!arrow->isVisible());
    capture("single");
  }

  void floatingCaption_data() {
    QTest::addColumn<bool>("nativeCaption");
    QTest::newRow("custom") << false;
    QTest::newRow("native-preference") << true;
  }

  void floatingCaption() {
    QFETCH(bool, nativeCaption);
    QSettings().setValue(settings::NativeTitleBar, nativeCaption);
    Desktop desktop;
    // On a fresh X11 desktop show() can return before the workbench is
    // mapped. Detach the pane from an exposed workbench, sharing the original
    // first-window budget between both native windows.
    const QDeadlineTimer startup(30000);
    QVERIFY2(QTest::qWaitForWindowExposed(&desktop.Window, startup),
             Desktop::windowState(&desktop.Window).constData());
    auto *floating = desktop.floatSource();
    QVERIFY2(QTest::qWaitForWindowExposed(floating, startup),
             (Desktop::windowState(floating) + "; " +
              Desktop::windowState(&desktop.Window))
                 .constData());
    QVERIFY(desktop.titleBar());
    auto *maximize = floating->findChild<QAbstractButton *>(
        QStringLiteral("floatingMaximizeButton"));
    auto *minimize = floating->findChild<QAbstractButton *>(
        QStringLiteral("floatingMinimizeButton"));
    QVERIFY(maximize && maximize->isVisible());
    QVERIFY(minimize && minimize->isVisible());
    QVERIFY(desktop.lockButton() && desktop.lockButton()->isChecked());
    auto *close = floating->findChild<QAbstractButton *>(
        QStringLiteral("floatingCloseButton"));
    QVERIFY(close && close->isVisible());
    auto *dock = floating->findChild<QAbstractButton *>(
        QStringLiteral("floatingDockButton"));
    QVERIFY(dock && dock->isVisible());
    const auto *lockButton = desktop.lockButton();
    QCOMPARE(lockButton->iconSize(), QSize(16, 16));
    // Read the two pane actions together. Restore and Close must stay
    // adjacent, including when the caption is mirrored.
    QCOMPARE(qAbs(dock->x() - lockButton->x()), dock->width());
    QVERIFY(qAbs(minimize->x() - dock->x()) > dock->width());
    QCOMPARE(qAbs(maximize->x() - close->x()), maximize->width());
    // The floating caption uses the same square targets as the main window.
    for (auto *button : {minimize, maximize, close, dock, desktop.lockButton()})
      QCOMPARE(button->size(), QSize(36, 36));
    // A shrink can be followed by input before the next paint. A stale drag
    // region must not cover any controls in that interval.
    floating->setUpdatesEnabled(false);
    for (const int width : {900, 450}) {
      floating->resize(width, 350);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
      for (auto *button :
           {maximize, minimize, close, dock, desktop.lockButton()})
        QCOMPARE(
            floating->childAt(button->mapTo(floating, button->rect().center())),
            button);
    }
    floating->setUpdatesEnabled(true);
    if (onWayland()) {
      QVERIFY(floating->windowFlags() & Qt::FramelessWindowHint);
      QCOMPARE(floating->windowHandle()->frameMargins(), QMargins());
    }
    // The padlock shows the lock, closed while locked and open once unlocked,
    // over the caption's own color rather than a checked fill.
    auto *lock = desktop.lockButton();
    auto *moveArea = floating->findChild<QWidget *>(
        QStringLiteral("floatingWindowMoveArea"));
    QVERIFY(moveArea);
    const auto lockOverCaption = [&] {
      const QImage window = floating->grab().toImage();
      const auto at = [&](QWidget *widget, QPoint point) {
        return window.pixelColor(widget->mapTo(floating, point) *
                                 floating->devicePixelRatio());
      };
      return at(lock, QPoint(2, lock->height() / 2)) ==
             at(moveArea, moveArea->rect().center());
    };
    QCOMPARE(lock->icon().cacheKey(), icon(QStringLiteral("lock")).cacheKey());
    QVERIFY(lockOverCaption());
    lock->setChecked(false);
    QCOMPARE(lock->icon().cacheKey(),
             toolIcon(QStringLiteral("lock_open")).cacheKey());
    QVERIFY(lockOverCaption());
    lock->setChecked(true);
    QSettings().remove(settings::NativeTitleBar);
  }

  // A frame paints its shadow in a margin the compositor blends with the
  // desktop.  QtWayland settles a surface's pixel format as the native
  // window is made, and KDDockWidgets makes the workbench's and a floating
  // window's before their frames come: without an alpha channel from then
  // on, the shadow shows as a black band.
  void framedSurfacesHaveAnAlphaChannel() {
    if (!onWayland())
      QSKIP("Checks the format QtWayland settles when a surface is made.");
    Desktop desktop;
    auto *floating = desktop.floatSource();
    QVERIFY(QTest::qWaitForWindowExposed(floating, 30000));
    QVERIFY(QTest::qWaitForWindowExposed(&desktop.Window, 30000));
    for (QWidget *window :
         {static_cast<QWidget *>(&desktop.Window), floating}) {
      QVERIFY(window->windowFlags() & Qt::FramelessWindowHint);
      QVERIFY(window->windowHandle()->format().hasAlpha());
    }
  }

  void retiredFloatingCaptionDoesNotRestoreFocus() {
    Desktop desktop;
    auto *floating = desktop.floatSource();
    QVERIFY(QTest::qWaitForWindowExposed(floating));
    floating->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(floating));
    QPointer<KD::QtWidgets::TitleBar> caption = desktop.titleBar();
    QVERIFY(caption);
    auto *controller = caption->titleBar()->floatingWindow();
    QVERIFY(controller && controller->dropArea());

    // An active floating caption still restores its pane's keyboard focus.
    auto *content = desktop.Source.widget();
    content->setFocus();
    QVERIFY(content->hasFocus());
    content->clearFocus();
    QFocusEvent focus(QEvent::FocusIn, Qt::ActiveWindowFocusReason);
    QApplication::sendEvent(caption, &focus);
    QVERIFY(content->hasFocus());

    auto *destination = desktop.Window.mainWindow()->dropArea();
    destination->addMultiSplitter(controller->dropArea(),
                                  KD::Location_OnBottom);
    QCOMPARE(desktop.Source.QWidget::window(), &desktop.Window);
    QVERIFY(caption);
    QCOMPARE(controller->dropArea(), nullptr);
    // Drop transfers and destroys the layout before deferred deletion of its
    // old caption. Hiding the drag preview can synchronously reactivate that
    // caption on Cocoa. Deliver that same event before processing deletes.
    QApplication::sendEvent(caption, &focus);
    QVERIFY(desktop.Source.isVisible());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QTRY_VERIFY(!caption);
    QVERIFY(place(desktop.Window, desktop.Window.pos()));
    content->setFocus();
    QTRY_VERIFY(content->hasFocus());
  }

  void customFloatingMoveAndResize() {
    if (!onWayland() || !qEnvironmentVariableIsSet("NEVERD_TEST_GNOME_POINTER"))
      QSKIP("Uses the isolated compositor for trusted move/resize input.");
    Desktop desktop;
    QWidget *floating = desktop.floatSource();
    QVERIFY(QTest::qWaitForWindowExposed(&desktop.Window));
    QVERIFY(QTest::qWaitForWindowExposed(floating));
    QTest::qWait(250);
    QVERIFY(place(*floating, QPoint(1100, 180)));
    QTest::qWait(100);
    QVERIFY(
        shell(QStringLiteral("global.neverdBeforeMove = (%1).get_frame_rect();")
                  .arg(nativeWindow(*floating))));
    Pointer pointer;
    auto *handle = floating->findChild<QWidget *>(
        QStringLiteral("floatingWindowMoveArea"));
    QVERIFY(handle && handle->isVisible());
    const QPoint start = handle->mapTo(floating, handle->rect().center());
    QVERIFY(pointer.move(*floating, start, false));
    QTest::qWait(50);
    QVERIFY(pointer.button(*floating, start, true));
    QTest::qWait(50);
    QVERIFY(pointer.move(*floating, start + QPoint(80, 60), true));
    QTest::qWait(100);
    QVERIFY(pointer.button(*floating, start, false));
    QVERIFY(shell(QStringLiteral("(() => {const r = (%1).get_frame_rect();"
                                 "if(r.x === global.neverdBeforeMove.x && "
                                 "r.y === global.neverdBeforeMove.y) throw "
                                 "Error('window did not move');})()")
                      .arg(nativeWindow(*floating))));
    const QSize size = floating->size();
    const QPoint corner = floating->rect().bottomRight() - QPoint(2, 2);
    QVERIFY(pointer.move(*floating, corner, false));
    QTest::qWait(50);
    QVERIFY(pointer.button(*floating, corner, true));
    QTest::qWait(50);
    QVERIFY(pointer.move(*floating, corner + QPoint(80, 60), true));
    QTest::qWait(100);
    QVERIFY(pointer.button(*floating, corner, false));
    QTRY_VERIFY(floating->width() > size.width() &&
                floating->height() > size.height());
    QVERIFY(desktop.Source.isFloating());
  }

  void floatingEdgesResizeWithoutDocking_data() {
    QTest::addColumn<int>("edges");
    QTest::addColumn<bool>("locked");
    for (bool locked : {false, true})
      for (auto [name, edges] :
           {std::pair{"left", Qt::Edges(Qt::LeftEdge)},
            {"right", Qt::Edges(Qt::RightEdge)},
            {"top", Qt::Edges(Qt::TopEdge)},
            {"bottom", Qt::Edges(Qt::BottomEdge)},
            {"top-left", Qt::TopEdge | Qt::LeftEdge},
            {"top-right", Qt::TopEdge | Qt::RightEdge},
            {"bottom-left", Qt::BottomEdge | Qt::LeftEdge},
            {"bottom-right", Qt::BottomEdge | Qt::RightEdge}})
        QTest::newRow(qPrintable(QString::fromLatin1(name) +
                                 (locked ? "-locked" : "-unlocked")))
            << int(edges) << locked;
  }

  void framedWindowEdgesResize_data() {
    QTest::addColumn<bool>("quickStart");
    QTest::addColumn<int>("edges");
    QTest::addColumn<bool>("restored");
    QTest::addColumn<bool>("maximized");
    for (const bool quickStart : {false, true})
      for (const auto [name, edges] :
           {std::pair{"left", Qt::Edges(Qt::LeftEdge)},
            {"right", Qt::Edges(Qt::RightEdge)},
            {"top", Qt::Edges(Qt::TopEdge)},
            {"bottom", Qt::Edges(Qt::BottomEdge)},
            {"top-left", Qt::TopEdge | Qt::LeftEdge},
            {"bottom-right", Qt::BottomEdge | Qt::RightEdge}})
        QTest::newRow(qPrintable(
            QString(quickStart ? "quick-start-" : "workbench-") + name))
            << quickStart << int(edges) << false << false;
    QTest::newRow("workbench-right-restored")
        << false << int(Qt::RightEdge) << true << false;
    QTest::newRow("workbench-right-maximized")
        << false << int(Qt::RightEdge) << false << true;
  }

  void quickStartChoosesWorkbenchSize_data() {
    QTest::addColumn<bool>("greeting");
    QTest::addColumn<bool>("openRecent");
    QTest::newRow("startup-go") << true << false;
    QTest::newRow("startup-recent") << true << true;
    QTest::newRow("workbench-go") << false << false;
    QTest::newRow("workbench-recent") << false << true;
  }

  void quickStartChoosesWorkbenchSize() {
#ifdef TEST_WORKER
    QFETCH(bool, greeting);
    QFETCH(bool, openRecent);
    QTemporaryDir project;
    const auto path = project.filePath(QStringLiteral("quick-start.bin"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("fixture"), 7);
    file.close();
    const auto previousRecent = QSettings().value(settings::RecentFiles);
    const auto restoreRecent = qScopeGuard(
        [&] { QSettings().setValue(settings::RecentFiles, previousRecent); });
    QSettings().setValue(settings::RecentFiles, QStringList{path});
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker);
    window.setLayoutPath(project.filePath(QStringLiteral("layout.json")));
    window.setAsksForDebugInfo(false);
    window.resize(950, 620);
    if (!greeting)
      window.showWorkbench();
    window.showQuickStart();
    QPointer<QuickStartDialog> dialog;
    for (auto *widget : QApplication::topLevelWidgets())
      if (auto *start = qobject_cast<QuickStartDialog *>(widget);
          start && start->isVisible())
        dialog = start;
    QVERIFY(dialog);
    QVERIFY(QTest::qWaitForWindowExposed(dialog));
    if (openRecent) {
      auto *recent = dialog->findChild<QListWidget *>("quickStartRecent");
      QVERIFY(recent);
      QCOMPARE(recent->count(), 1);
      recent->setCurrentRow(0);
      QTest::keyClick(recent, Qt::Key_Return);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    } else {
      QTest::keyClick(dialog, Qt::Key_Escape);
    }
    QTRY_VERIFY(window.isVisible());
    QTRY_VERIFY(!dialog);
    QTRY_COMPARE(window.isMaximized(), greeting);
    QVERIFY(!window.isFullScreen());
#else
    QSKIP("Requires the fixture worker.");
#endif
  }

  void workbenchReopensWindowed_data() {
    QTest::addColumn<bool>("maximized");
    QTest::addColumn<bool>("fullScreen");
    QTest::addColumn<bool>("legacy");
    QTest::newRow("normal") << false << false << false;
    QTest::newRow("maximized") << true << false << false;
    QTest::newRow("f11-from-normal") << false << true << false;
    QTest::newRow("f11-from-maximized") << true << true << false;
    QTest::newRow("legacy-fullscreen-normal") << false << true << true;
    QTest::newRow("legacy-fullscreen-maximized") << true << true << true;
  }

  void workbenchReopensWindowed() {
#ifdef TEST_WORKER
    QFETCH(bool, maximized);
    QFETCH(bool, fullScreen);
    QFETCH(bool, legacy);
    QByteArray geometry;
    const QSize available = QGuiApplication::primaryScreen()->availableSize();
    QRect normal(QPoint(40, 40), QSize(std::min(950, available.width() - 80),
                                       std::min(620, available.height() - 80)));
    {
      QWidget previous;
      auto *frame = WindowFrame::attach(previous);
      QVERIFY(frame);
      previous.setGeometry(normal);
      previous.show();
      QVERIFY(QTest::qWaitForWindowExposed(&previous));
#ifdef Q_OS_MACOS
      test::NativeWindowStates previousApplied(*previous.windowHandle());
#endif
      // X11 can quantize a requested size at fractional scale. Save the
      // normal geometry accepted by the window manager.
      QTest::qWait(250);
      normal = previous.geometry();
      if (maximized) {
        previous.showMaximized();
        QTRY_VERIFY(previous.isMaximized());
        if (QGuiApplication::platformName() == QLatin1String("windows"))
          QTRY_COMPARE(previous.size(),
                       previous.screen()->availableGeometry().size());
      }
#ifdef Q_OS_MACOS
      const QRect availableBeforeFullScreen =
          previous.screen()->availableGeometry();
#endif
      if (fullScreen) {
#ifdef Q_OS_MACOS
        if (QGuiApplication::platformName() == QLatin1String("cocoa")) {
          previous.raise();
          previous.activateWindow();
          if (!QTest::qWaitForWindowActive(&previous))
            QSKIP("Cocoa full-screen validation requires a foreground window.");
        }
#endif
        if (legacy)
          previous.setWindowState(previous.windowState() |
                                  Qt::WindowFullScreen);
        else
          frame->toggleFullScreen();
        QTRY_VERIFY(previous.isFullScreen());
        if (QGuiApplication::platformName() == QLatin1String("windows"))
          QTRY_COMPARE(previous.size(), previous.screen()->geometry().size());
      }
      if (legacy)
        normal = previous.normalGeometry();
      geometry =
          legacy ? previous.saveGeometry() : frame->saveWindowedGeometry();
#ifdef Q_OS_MACOS
      if (fullScreen &&
          QGuiApplication::platformName() == QLatin1String("cocoa")) {
        // The saved geometry is the restart input. Finish the old fixture's
        // native transition and restore the desktop work area before the new
        // window receives input; QWidget's state flag changes before AppKit.
        QTRY_VERIFY(previousApplied.is(Qt::WindowFullScreen));
        QVERIFY(test::setNativeFullScreen(previous, false));
        QTRY_COMPARE(previous.screen()->availableGeometry(),
                     availableBeforeFullScreen);
      }
#endif
    }
    QTemporaryDir project;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker);
    window.setLayoutPath(project.filePath(QStringLiteral("layout.json")));
    // Startup restores the geometry while the native workbench is still hidden,
    // before a file is loaded and before its first Show event.
    QVERIFY(window.restoreWindowedGeometry(geometry));
    QVERIFY(!window.isFullScreen());
    const QSize expectedNormal =
        legacy ? window.normalGeometry().size() : normal.size();
    window.setAsksForDebugInfo(false);
    const auto path = project.filePath(QStringLiteral("resize.bin"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("fixture"), 7);
    file.close();
    window.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    window.showWorkbench();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const QRect screen = window.screen()->geometry();
    QTRY_VERIFY(!window.isFullScreen());
    QCOMPARE(window.isMaximized(), maximized);
    auto *bar = window.findChild<TitleBar *>();
    QVERIFY(bar && bar->isVisible());
    for (const char *name :
         {"minimizeButton", "maximizeButton", "closeButton"}) {
      auto *button = bar->findChild<QAbstractButton *>(QLatin1String(name));
      QVERIFY(button);
      QVERIFY2(button->isVisible(), name);
      QVERIFY(screen.contains(button->mapToGlobal(button->rect().center())));
    }
    if (maximized) {
      if (!canPostPointerEvents())
        QSKIP("Cocoa native restore-button input requires event-posting "
              "permission; startup state and controls were checked above.");
      auto *restore = bar->findChild<QAbstractButton *>("maximizeButton");
      if (onWayland())
        QVERIFY(shell(QStringLiteral("Main.activateWindow(%1);")
                          .arg(nativeWindow(window))));
      else {
        window.raise();
        window.activateWindow();
      }
      QVERIFY(QTest::qWaitForWindowActive(&window));
      QSignalSpy restoreClicks(restore, &QAbstractButton::clicked);
      Pointer pointer;
      QVERIFY(pointer.click(*restore));
      QTRY_COMPARE(restoreClicks.size(), 1);
      QTRY_VERIFY_WITH_TIMEOUT(!window.isMaximized(), 2000);
    }
    if (maximized &&
        QGuiApplication::platformName() == QLatin1String("offscreen"))
      QSKIP(
          "Restored native geometry needs a window manager; state and controls "
          "were checked above.");
    QTRY_COMPARE_WITH_TIMEOUT(window.size(), expectedNormal, 2000);
    if (QGuiApplication::platformName() == QLatin1String("windows")) {
#ifdef Q_OS_WIN
      QVERIFY(place(window, window.screen()->availableGeometry().topLeft() +
                                QPoint(1, 1)));
      constexpr int shadow =
          ::neverd::limits::gui_config::kWindowFrameShadowExtent;
      const QPoint start(window.width() / 2, window.height() - shadow - 1);
      Pointer pointer;
      const auto handle = reinterpret_cast<HWND>(window.winId());
      const auto scale = window.devicePixelRatioF();
      POINT position{qRound(start.x() * scale), qRound(start.y() * scale)};
      QVERIFY(ClientToScreen(handle, &position));
      QTRY_COMPARE(SendMessageW(handle, WM_NCHITTEST, 0,
                                MAKELPARAM(position.x, position.y)),
                   LRESULT(HTBOTTOM));
      QCOMPARE(WindowFromPoint(position), handle);
      QVERIFY(pointer.button(window, start, false));
      QVERIFY(pointer.move(window, start, false));
      QTest::qWait(50);
      QVERIFY(pointer.button(window, start, true));
      auto completion =
          pointer.finishWindowsDrag(window, start + QPoint(0, 20));
      QTRY_VERIFY_WITH_TIMEOUT(completion.wait_for(std::chrono::milliseconds(
                                   0)) == std::future_status::ready,
                               5000);
      const auto [moved, released] = completion.get();
      QVERIFY(moved && released);
      QTRY_VERIFY_WITH_TIMEOUT(window.height() > expectedNormal.height(), 2000);
#endif
    }
    const auto captures = qEnvironmentVariable("NEVERD_DOCK_CAPTURE_DIR");
    if (!captures.isEmpty()) {
      QDir().mkpath(captures);
      QVERIFY(window.grab().save(captures + '/' + QTest::currentDataTag() +
                                 QStringLiteral("-reopened.png")));
    }
#else
    QSKIP("Requires the fixture worker.");
#endif
  }

  void oldFullscreenLayoutsKeepStartupGeometry_data() {
    QTest::addColumn<bool>("globalLayout");
    QTest::newRow("project-only") << false;
    QTest::newRow("global-and-project") << true;
  }

  void oldFullscreenLayoutsKeepStartupGeometry() {
#ifdef TEST_WORKER
    QFETCH(bool, globalLayout);
    QTemporaryDir project;
    const QString binary = project.filePath(QStringLiteral("layout.bin"));
    QFile file(binary);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("fixture"), 7);
    file.close();
    const QString layout = project.filePath(QStringLiteral("fullscreen.json"));
    QByteArray geometry;
    QSize normal;
    {
      Session session(QString::fromLocal8Bit(TEST_WORKER));
      McpConnectionManager mcp;
      GuiSessionBroker broker;
      MainWindow previous(session, mcp, broker);
      previous.setLayoutPath(project.filePath(QStringLiteral("previous.json")));
      previous.initializeLayout();
      previous.showWorkbench();
      previous.setAsksForDebugInfo(false);
      previous.openFile(binary);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
      const QRect available = previous.screen()->availableGeometry();
      previous.resize(std::min(950, available.width() - 80),
                      std::min(620, available.height() - 80));
      QTest::qWait(250);
      normal = previous.size();
      geometry = previous.saveWindowedGeometry();
#ifdef Q_OS_MACOS
      test::NativeWindowStates previousApplied(*previous.windowHandle());
#endif
      previous.actions().action(ActionId::ViewFullScreen)->trigger();
      QTRY_VERIFY(previous.isFullScreen());
      if (QGuiApplication::platformName() == QLatin1String("windows"))
        QTRY_COMPARE(previous.size(), previous.screen()->geometry().size());
      // Use the real serializers: older desktop and project files include the
      // main-window state independently of Qt's ui/geometry2 value.
      if (globalLayout)
        QVERIFY(KD::LayoutSaver().saveToFile(layout));
      session.saveDatabaseState();
#ifdef Q_OS_MACOS
      if (QGuiApplication::platformName() == QLatin1String("cocoa")) {
        // Keep the serialized full-screen state, not its temporary desktop
        // work area. The next fixture must start after AppKit leaves the Space.
        QTRY_VERIFY(previousApplied.is(Qt::WindowFullScreen));
        QVERIFY(test::setNativeFullScreen(previous, false));
        QTRY_COMPARE(previous.screen()->availableGeometry(), available);
      }
#endif
    }
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    MainWindow window(session, mcp, broker);
    window.setLayoutPath(layout);
    QVERIFY(window.restoreWindowedGeometry(geometry));
    window.initializeLayout();
    QVERIFY(!window.isFullScreen());
    window.showWorkbench();
    window.setAsksForDebugInfo(false);
    window.openFile(binary);
    QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
    QVERIFY(!window.isFullScreen());
    QCOMPARE(window.size(), normal);
    auto *bar = window.findChild<TitleBar *>();
    QVERIFY(bar && bar->isVisible());
    for (const char *name :
         {"minimizeButton", "maximizeButton", "closeButton"}) {
      auto *button = bar->findChild<QAbstractButton *>(QLatin1String(name));
      QVERIFY(button && button->isVisible());
    }
#else
    QSKIP("Requires the fixture worker.");
#endif
  }

  void framedWindowEdgesResize() {
    const auto platform = QGuiApplication::platformName();
    if (platform != QLatin1String("windows") &&
        platform != QLatin1String("xcb") && !onWayland())
      QSKIP("Checks Windows and Linux native frame input.");
    if (onWayland() && !qEnvironmentVariableIsSet("NEVERD_TEST_GNOME_POINTER"))
      QSKIP("Wayland needs the isolated compositor's native pointer.");
    QFETCH(bool, quickStart);
    QFETCH(int, edges);
    QFETCH(bool, restored);
    QFETCH(bool, maximized);
#if !defined(TEST_WORKER)
    QSKIP("Requires the fixture worker for a loaded production workbench.");
#else
    QTemporaryDir project;
    Session session(QString::fromLocal8Bit(TEST_WORKER));
    McpConnectionManager mcp;
    GuiSessionBroker broker;
    std::unique_ptr<QWidget> window;
    // Keep the complete 60-pixel edge gesture on small runner desktops.
    const QRect available =
        QGuiApplication::primaryScreen()->availableGeometry();
    const QRect testArea = available.adjusted(80, 80, -80, -80);
    const QSize initialSize = QSize(950, 620).boundedTo(testArea.size());
    if (quickStart) {
      auto dialog = std::make_unique<QuickStartDialog>(
          [](QWidget *) { return QString(); });
      auto *title = new TitleBar(*dialog);
      QVERIFY(WindowFrame::attach(*dialog, title));
      window = std::move(dialog);
    } else {
      auto workbench = std::make_unique<MainWindow>(session, mcp, broker);
      workbench->setLayoutPath(project.filePath(QStringLiteral("layout.json")));
      workbench->initializeLayout();
      const auto path = project.filePath(QStringLiteral("resize.bin"));
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      QCOMPARE(file.write("fixture"), 7);
      file.close();
      // Opening the file shows the workbench. Set its initial size before
      // Wayland starts configuring that first surface.
      workbench->resize(initialSize);
      workbench->openFile(path);
      QTRY_VERIFY_WITH_TIMEOUT(session.loaded(), 7000);
      window = std::move(workbench);
    }
    window->resize(initialSize);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    QTest::qWait(250);
    const QSize normal = window->size();
    test::NativeWindowStates applied(*window->windowHandle());
    if (restored) {
      window->showMaximized();
      QTRY_VERIFY(applied.is(Qt::WindowMaximized));
      window->showNormal();
      QTRY_VERIFY(applied.is(Qt::WindowNoState));
      QTRY_COMPARE(window->size(), normal);
    }
    if (maximized) {
      window->showMaximized();
      QTRY_VERIFY(applied.is(Qt::WindowMaximized));
      if (platform == QLatin1String("windows"))
        QTRY_COMPARE(window->size(),
                     window->screen()->availableGeometry().size());
      if (onWayland())
        QVERIFY(shell(QStringLiteral("Main.activateWindow(%1);")
                          .arg(nativeWindow(*window))));
      // The compositor can still animate its input surface after Qt has
      // received the maximized size.
      QTest::qWait(500);
    } else {
      QVERIFY(place(*window, testArea.topLeft()));
      QTest::qWait(100);
      QVERIFY(available.contains(
          window->frameGeometry().adjusted(-60, -60, 60, 60)));
    }
    const QSize initial = window->size();
    const int shadow =
        maximized ? 0 : ::neverd::limits::gui_config::kWindowFrameShadowExtent;
    QPoint start = window->rect().center(), delta;
    if (edges & Qt::LeftEdge) {
      start.setX(shadow + 1);
      delta.setX(-60);
    } else if (edges & Qt::RightEdge) {
      start.setX(initial.width() - shadow - 2);
      delta.setX(maximized ? -60 : 60);
    }
    if (edges & Qt::TopEdge) {
      start.setY(shadow + 1);
      delta.setY(-60);
    } else if (edges & Qt::BottomEdge) {
      start.setY(initial.height() - shadow - 2);
      delta.setY(60);
    }
    if (!maximized || platform == QLatin1String("windows")) {
      const QMargins margins(shadow, shadow, shadow, shadow);
      // A scrollbar can occupy the right midpoint even when maximized.
      // That track intentionally receives clicks instead of resizing the
      // window. Choose an exposed part of the same edge, not a corner.
      if ((edges == int(Qt::LeftEdge) || edges == int(Qt::RightEdge)) &&
          qobject_cast<QScrollBar *>(window->childAt(start))) {
        for (int y = shadow; y < initial.height() - shadow; ++y) {
          const QPoint candidate(start.x(), y);
          if (WindowFrame::edgesAt(candidate, initial, margins) ==
                  Qt::Edges(edges) &&
              !qobject_cast<QScrollBar *>(window->childAt(candidate))) {
            start = candidate;
            break;
          }
        }
      }
      QCOMPARE(WindowFrame::edgesAt(start, initial, margins), Qt::Edges(edges));
      QVERIFY2(!qobject_cast<QScrollBar *>(window->childAt(start)),
               "The native resize gesture must not target a scrollbar");
    }
    Pointer pointer;
    QVERIFY(pointer.button(*window, QPoint(), false));
#ifdef Q_OS_WIN
    const auto handle = reinterpret_cast<HWND>(window->winId());
    QVERIFY(GetWindowLongPtrW(handle, GWL_STYLE) & WS_THICKFRAME);
    const auto scale = window->devicePixelRatioF();
    POINT native{qRound(start.x() * scale), qRound(start.y() * scale)};
    QVERIFY(ClientToScreen(handle, &native));
    const auto hit =
        SendMessageW(handle, WM_NCHITTEST, 0, MAKELPARAM(native.x, native.y));
    const auto expected = edges == int(Qt::LeftEdge)     ? HTLEFT
                          : edges == int(Qt::RightEdge)  ? HTRIGHT
                          : edges == int(Qt::TopEdge)    ? HTTOP
                          : edges == int(Qt::BottomEdge) ? HTBOTTOM
                          : edges == int(Qt::TopEdge | Qt::LeftEdge)
                              ? HTTOPLEFT
                              : HTBOTTOMRIGHT;
    QCOMPARE(hit, LRESULT(expected));
#endif
    QVERIFY(pointer.move(*window, start, false));
    QTest::qWait(50);
    QVERIFY(pointer.button(*window, start, true));
#ifdef Q_OS_WIN
    auto completion = pointer.finishWindowsDrag(*window, start + delta);
    QTRY_VERIFY_WITH_TIMEOUT(completion.wait_for(std::chrono::milliseconds(
                                 0)) == std::future_status::ready,
                             5000);
    const auto [moved, released] = completion.get();
    QVERIFY(moved);
    QVERIFY(released);
#else
    QTest::qWait(100);
    const bool moved = pointer.move(*window, start + delta, true);
    QTest::qWait(200);
    const bool released = pointer.button(*window, QPoint(), false);
    QVERIFY(moved);
    QVERIFY(released);
#endif
    if (maximized && platform != QLatin1String("windows")) {
      QVERIFY(window->isMaximized());
      QVERIFY(applied.is(Qt::WindowMaximized));
      QCOMPARE(window->size(), initial);
      QCOMPARE(window->contentsMargins().left(), 0);
      QCOMPARE(window->contentsMargins().right(), 0);
      return;
    }
    if (maximized) {
      QTRY_VERIFY(!window->isMaximized());
      QTRY_VERIFY2_WITH_TIMEOUT(
          window->width() < initial.width(),
          qPrintable(QStringLiteral("Before %1x%2, after %3x%4")
                         .arg(initial.width())
                         .arg(initial.height())
                         .arg(window->width())
                         .arg(window->height())),
          2000);
    } else if (delta.x())
      QTRY_VERIFY_WITH_TIMEOUT(window->width() > initial.width(), 2000);
    else
      QCOMPARE(window->width(), initial.width());
    if (delta.y())
      QTRY_VERIFY_WITH_TIMEOUT(window->height() > initial.height(), 2000);
    else if (maximized)
      QTRY_COMPARE(
          window->height(),
          initial.height() +
              2 * ::neverd::limits::gui_config::kWindowFrameShadowExtent);
    else
      QCOMPARE(window->height(), initial.height());
#endif
  }

  void doubleClickDetachStartsLocked() {
    Desktop desktop;
    desktop.floatSource();
    desktop.Source.setFloating(false);
    QTRY_VERIFY(!desktop.Source.isFloating());
    auto *bar = desktop.Window.findChild<KD::QtWidgets::TabBar *>();
    QVERIFY(bar);
    QTest::mouseDClick(bar, Qt::LeftButton, Qt::NoModifier,
                       bar->tabRect(bar->currentIndex()).center());
    QTRY_VERIFY(desktop.Source.isFloating());
    QVERIFY(desktop.lockButton() && desktop.lockButton()->isChecked());
  }

  void explicitDockIgnoresLock() {
    if (!canPostPointerEvents())
      QSKIP("Cocoa native mouse input requires event-posting permission.");
    Desktop desktop;
    auto *floating = desktop.floatSource();
    QVERIFY(QTest::qWaitForWindowExposed(floating));
    QTest::qWait(250);
    QVERIFY(place(*floating, QPoint(100, 100)));
    QTest::qWait(100);
    QVERIFY(desktop.lockButton() && desktop.lockButton()->isChecked());
    QAbstractButton *dock = nullptr;
    for (auto *button : desktop.titleBar()->findChildren<QAbstractButton *>())
      if (button->isVisible() &&
          button->toolTip() == QStringLiteral("Dock window"))
        dock = button;
    QVERIFY(dock && dock->isEnabled());
    Pointer pointer;
    QVERIFY(pointer.click(*dock));
    QTRY_VERIFY(!desktop.Source.isFloating());
    QCOMPARE(desktop.Source.QWidget::window(), &desktop.Window);
    QVERIFY(desktop.Source.widget()->isVisible());
  }

  void lockedDragsStayFloating_data() {
    QTest::addColumn<bool>("tab");
    QTest::newRow("caption") << false;
    QTest::newRow("tab") << true;
  }

  void lockedDragsStayFloating() {
    if (!canPostPointerEvents())
      QSKIP("Cocoa native mouse input requires event-posting permission.");
    if (QGuiApplication::platformName() == QLatin1String("offscreen"))
      QSKIP("Dragging needs a native window manager.");
    if (onWayland() && !qEnvironmentVariableIsSet("NEVERD_TEST_GNOME_POINTER"))
      QSKIP("Wayland needs the isolated compositor's native pointer.");
    QFETCH(bool, tab);
    Desktop desktop;
    auto *floating = desktop.floatSource();
    QVERIFY(QTest::qWaitForWindowExposed(&desktop.Window));
    QVERIFY(QTest::qWaitForWindowExposed(floating));
    QTest::qWait(250);
    QVERIFY(place(desktop.Window, QPoint(20, 50)));
    QVERIFY(place(*floating, QPoint(320, 250)));
    QTest::qWait(100);
    QVERIFY(desktop.lockButton() && desktop.lockButton()->isChecked());
    QWidget *source = floating->findChild<QWidget *>(
        QStringLiteral("floatingWindowMoveArea"));
    QVERIFY(source && source->isVisible());
    QPoint start = source->rect().center();
    if (tab) {
      auto *tabs = floating->findChild<KD::QtWidgets::TabBar *>();
      QVERIFY(tabs);
      source = tabs;
      start = tabs->tabRect(tabs->currentIndex()).center();
    }
    const QPoint before = floating->pos();
    if (onWayland())
      QVERIFY(shell(
          QStringLiteral("global.neverdBeforeMove = (%1).get_frame_rect();")
              .arg(nativeWindow(*floating))));
    Pointer pointer;
    auto *area = desktop.Window.mainWindow()->dropArea();
    bool moved = false;
    bool preview = false;
    bool released = false;
    QVERIFY(pointer.move(*source, start, false));
    QTest::qWait(50);
    QVERIFY(pointer.button(*source, start, true));
#ifdef Q_OS_MACOS
    QTimer observePreview;
    connect(&observePreview, &QTimer::timeout, &desktop.Window,
            [&] { preview |= area->dropIndicatorOverlay()->isVisible(); });
    observePreview.start(50);
    auto completion = pointer.finishNativeDrag(
        desktop.Window.mapToGlobal(desktop.Window.rect().center()));
    QTRY_VERIFY_WITH_TIMEOUT(completion.wait_for(std::chrono::milliseconds(
                                 0)) == std::future_status::ready,
                             5000);
    const auto completed = completion.get();
    moved = completed.first;
    released = completed.second;
    observePreview.stop();
#else
    QTimer::singleShot(50, &desktop.Window, [&] {
      moved =
          pointer.move(desktop.Window, desktop.Window.rect().center(), true);
    });
    QTimer::singleShot(250, &desktop.Window, [&] {
      preview = area->dropIndicatorOverlay()->isVisible();
      released = pointer.button(desktop.Window, QPoint(), false);
    });
#endif
    QTRY_VERIFY_WITH_TIMEOUT(released, 5000);
    QTest::qWait(150);
    QVERIFY(moved);
    QVERIFY(!preview);
    QVERIFY(desktop.Source.isFloating());
    QCOMPARE(desktop.Source.QWidget::window(), floating);
    QVERIFY(desktop.lockButton()->isChecked());
    if (!tab) {
      if (onWayland())
        QVERIFY(shell(
            QStringLiteral("(() => {const r = (%1).get_frame_rect();"
                           "if (r.x === global.neverdBeforeMove.x && "
                           "r.y === global.neverdBeforeMove.y) "
                           "throw Error('locked caption cannot move');})()")
                .arg(nativeWindow(*floating))));
      else
        QTRY_VERIFY(floating->pos() != before);
    }
  }

  void floatingEdgesResizeWithoutDocking() {
    if (!canPostPointerEvents())
      QSKIP("Cocoa native mouse input requires event-posting permission.");
    if (QGuiApplication::platformName() == QLatin1String("offscreen"))
      QSKIP("Resizing needs native windows.");
    if (onWayland() && !qEnvironmentVariableIsSet("NEVERD_TEST_GNOME_POINTER"))
      QSKIP("Wayland needs the isolated compositor's native pointer.");
    QFETCH(int, edges);
    QFETCH(bool, locked);
    Desktop desktop;
    QPointer<QWidget> floating = desktop.floatSource();
    QVERIFY(QTest::qWaitForWindowExposed(&desktop.Window));
    QVERIFY(QTest::qWaitForWindowExposed(floating));
    QTest::qWait(250);
    QVERIFY(place(desktop.Window, QPoint(20, 50)));
    QVERIFY(place(*floating, QPoint(320, 250)));
    QTest::qWait(100);
    QVERIFY(desktop.lockButton() && desktop.lockButton()->isChecked());
    Pointer pointer;
    if (!locked) {
      QVERIFY(pointer.click(*desktop.lockButton()));
      QTRY_VERIFY(!desktop.lockButton()->isChecked());
    }
    const QSize size = floating->size();
    // Hit the painted edge, not the transparent outer shadow. Windows passes
    // fully transparent pixels through to whichever window lies underneath.
    const QMargins shadow = floating->contentsMargins();
    QPoint start = floating->rect().center();
    QPoint delta;
    if (edges & Qt::LeftEdge) {
      start.setX(shadow.left() + 1);
      delta.setX(-60);
    } else if (edges & Qt::RightEdge) {
      start.setX(size.width() - shadow.right() - 2);
      delta.setX(60);
    }
    if (edges & Qt::TopEdge) {
      start.setY(shadow.top() + 1);
      delta.setY(-60);
    } else if (edges & Qt::BottomEdge) {
      start.setY(size.height() - shadow.bottom() - 2);
      delta.setY(60);
    }
    auto *area = desktop.Window.mainWindow()->dropArea();
    QSignalSpy floatingChanges(&desktop.Source,
                               &KD::QtWidgets::DockWidget::isFloatingChanged);
    bool preview = false;
    bool moved = false;
    bool released = false;
    QVERIFY(pointer.move(*floating, start, false));
    QTest::qWait(50);
    QVERIFY(pointer.button(*floating, start, true));
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    QTimer observePreview;
    connect(&observePreview, &QTimer::timeout, &desktop.Window,
            [&] { preview |= area->dropIndicatorOverlay()->isVisible(); });
    observePreview.start(50);
#ifdef Q_OS_WIN
    auto completion = pointer.finishWindowsDrag(*floating, start + delta);
#else
    auto completion =
        pointer.finishNativeDrag(floating->mapToGlobal(start + delta));
#endif
    QTRY_VERIFY_WITH_TIMEOUT(completion.wait_for(std::chrono::milliseconds(
                                 0)) == std::future_status::ready,
                             5000);
    const auto completed = completion.get();
    moved = completed.first;
    released = completed.second;
    observePreview.stop();
#else
    QTimer::singleShot(50, &desktop.Window, [&] {
      if (floating)
        moved = pointer.move(*floating, start + delta, true);
    });
    QTimer::singleShot(250, &desktop.Window, [&] {
      preview = area->dropIndicatorOverlay()->isVisible();
      released = pointer.button(desktop.Window, QPoint(), false);
    });
#endif
    QTRY_VERIFY_WITH_TIMEOUT(released, 5000);
    QTest::qWait(200);
    QVERIFY(moved);
    QVERIFY(!preview);
    QVERIFY(desktop.Source.isFloating());
    QCOMPARE(floatingChanges.size(), 0);
    QVERIFY(floating);
    if (delta.x())
      QTRY_VERIFY(floating->width() > size.width());
    else
      QCOMPARE(floating->width(), size.width());
    if (delta.y())
      QTRY_VERIFY(floating->height() > size.height());
    else
      QCOMPARE(floating->height(), size.height());
    QVERIFY(!area->dropIndicatorOverlay()->isVisible());
  }

  void floatingWindowStates() {
    if (!canPostPointerEvents())
      QSKIP("Cocoa native mouse input requires event-posting permission.");
    if (QGuiApplication::platformName() == QLatin1String("offscreen"))
      QSKIP("Requires a native window manager.");
    Desktop desktop;
    QWidget *floating = desktop.floatSource();
    QVERIFY(QTest::qWaitForWindowExposed(&desktop.Window));
    QVERIFY(QTest::qWaitForWindowExposed(floating));
    QTest::qWait(250);
    QVERIFY(place(*floating, QPoint(100, 100)));
    QTest::qWait(100);
    const QSize normalSize = floating->size();
    auto *maximize = floating->findChild<QAbstractButton *>(
        QStringLiteral("floatingMaximizeButton"));
    QVERIFY(maximize && maximize->isVisible());
    QSignalSpy maximizedClicks(maximize, &QAbstractButton::clicked);
    Pointer pointer;
    int clicks = 0;
    for (bool maximized : {true, false}) {
      const QPoint center = maximize->rect().center();
      QVERIFY(pointer.move(*maximize, center, false));
      QTest::qWait(50);
      QVERIFY(pointer.button(*maximize, center, true));
      QTest::qWait(50);
      QVERIFY(pointer.button(*maximize, center, false));
      ++clicks;
      QTRY_COMPARE(maximizedClicks.size(), clicks);
      QTRY_COMPARE(floating->isMaximized(), maximized);
      // Qt reports the new state before the compositor finishes moving the
      // caption buttons to their final screen positions.
      QTest::qWait(500);
    }
    QTRY_COMPARE(floating->size(), normalSize);
    auto *minimize = floating->findChild<QAbstractButton *>(
        QStringLiteral("floatingMinimizeButton"));
    QVERIFY(minimize && minimize->isVisible());
    QSignalSpy minimizedClicks(minimize, &QAbstractButton::clicked);
    const QPoint center = minimize->rect().center();
    QVERIFY(pointer.move(*minimize, center, false));
    QTest::qWait(50);
    QVERIFY(pointer.button(*minimize, center, true));
    QTest::qWait(50);
    QVERIFY(pointer.button(*minimize, center, false));
    QTRY_COMPARE(minimizedClicks.size(), 1);
    QTest::qWait(500);
    // Wayland does not report the minimized state back to the Qt client.
    // Verify the actual compositor window instead of QWidget's cached state.
    if (onWayland())
      QVERIFY(shell(QStringLiteral("if (!(%1).minimized) "
                                   "throw Error('window did not minimize');")
                        .arg(nativeWindow(*floating))));
    else
      QTRY_VERIFY(floating->isMinimized());
    floating->showNormal();
    // Restore as a user selecting the window in the desktop would. Wayland
    // can reject an activation request from an unfocused client.
    QVERIFY(place(*floating, QPoint(100, 100)));
    QTRY_VERIFY(!floating->isMinimized());
    QVERIFY(QTest::qWaitForWindowExposed(floating));
    if (onWayland())
      QTRY_VERIFY(shell(QStringLiteral("if ((%1).minimized) "
                                       "throw Error('window did not restore');")
                            .arg(nativeWindow(*floating))));
    QTRY_COMPARE(floating->size(), normalSize);
    test::NativeWindowStates applied(*floating->windowHandle());
#ifdef Q_OS_MACOS
    QVERIFY(neverd::gui::test::setNativeFullScreen(*floating, true));
#else
    floating->showFullScreen();
#endif
    QTRY_VERIFY_WITH_TIMEOUT(applied.is(Qt::WindowFullScreen), 10000);
    QTRY_VERIFY(floating->isFullScreen());
#ifdef Q_OS_MACOS
    QVERIFY(neverd::gui::test::setNativeFullScreen(*floating, false));
#else
    floating->showNormal();
#endif
    QTRY_VERIFY_WITH_TIMEOUT(applied.is(Qt::WindowNoState), 10000);
    QTRY_VERIFY(!floating->isFullScreen());
    QTRY_COMPARE(floating->size(), normalSize);
    QVERIFY(desktop.titleBar());
    QVERIFY(desktop.Source.isFloating());
    QVERIFY(desktop.Source.widget()->isVisible());
  }

  void dragIntoWorkbench_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<bool>("tab");
    QTest::addColumn<int>("location");
    QTest::addColumn<QString>("placement");
    for (const auto &placement :
         {QStringLiteral("separate"), QStringLiteral("overlap"),
          QStringLiteral("maximized")})
      for (bool dark : {false, true})
        for (bool tab : {false, true})
          for (auto location :
               {KD::DropLocation_Center, KD::DropLocation_Right,
                KD::DropLocation_Bottom, KD::DropLocation_None}) {
            const auto name = QStringLiteral("%1-%2-%3-%4")
                                  .arg(dark ? "dark" : "light")
                                  .arg(tab ? "tab" : "caption")
                                  .arg(static_cast<int>(location))
                                  .arg(placement);
            QTest::newRow(qPrintable(name))
                << dark << tab << static_cast<int>(location) << placement;
          }
  }

  void dragIntoWorkbench() {
    if (!canPostPointerEvents())
      QSKIP("Cocoa native mouse input requires event-posting permission.");
    if (QGuiApplication::platformName() == QLatin1String("offscreen"))
      QSKIP("Dragging needs native windows; run under X11, Wayland, Windows or "
            "macOS.");
    if (onWayland() && !qEnvironmentVariableIsSet("NEVERD_TEST_GNOME_POINTER"))
      QSKIP("Wayland needs the isolated compositor's native pointer.");
    if (QGuiApplication::platformName() == QLatin1String("xcb") &&
        QStandardPaths::findExecutable(QStringLiteral("xdotool")).isEmpty())
      QSKIP("X11 native pointer input needs xdotool.");
    QFETCH(bool, dark);
    QFETCH(bool, tab);
    QFETCH(int, location);
    QFETCH(QString, placement);
    Theme::instance().setMode(dark ? Theme::Mode::Dark : Theme::Mode::Light);
    Theme::instance().apply();
    Desktop desktop;
    QWidget *floating = desktop.floatSource();
    QVERIFY(QTest::qWaitForWindowExposed(&desktop.Window));
    QVERIFY(QTest::qWaitForWindowExposed(floating));
    QTest::qWait(250); // Allow the compositor's initial placement to finish.
    QVERIFY(place(desktop.Window, QPoint(20, 50)));
    const qreal scale = onWayland() ? desktop.Window.devicePixelRatioF() : 1;
    QVERIFY(
        place(*floating,
              placement != QLatin1String("separate")
                  ? QPoint(20 + qRound(300 * scale), 50 + qRound(200 * scale))
                  : QPoint(qRound(desktop.Window.width() * scale) + 60, 180)));
    if (placement == QLatin1String("maximized")) {
      floating->showMaximized();
      QTRY_VERIFY(floating->isMaximized());
      QTest::qWait(250);
    }
    QTest::qWait(100);
    const QPointer<QWindow> native = floating->windowHandle();
    const auto originalStates = native->windowStates();
    if (onWayland())
      QVERIFY(shell(
          QStringLiteral("global.neverdBeforeDrag = (%1).get_frame_rect();")
              .arg(nativeWindow(*floating))));
    QVERIFY(desktop.lockButton() && desktop.lockButton()->isChecked());
    Pointer pointer;
    QVERIFY(pointer.click(*desktop.lockButton()));
    QTRY_VERIFY(!desktop.lockButton()->isChecked());
    QWidget *source = desktop.titleBar();
    QVERIFY(source);
    auto *caption =
        source->findChild<QWidget *>(QStringLiteral("floatingWindowMoveArea"));
    QVERIFY(caption);
    QPoint start = caption->geometry().center();
    if (tab) {
      auto *tabs = floating->findChild<KD::QtWidgets::TabBar *>();
      QVERIFY(tabs);
      source = tabs;
      start = tabs->tabRect(tabs->currentIndex()).center();
    }
    QVERIFY(pointer.move(*source, start, false));
    QTest::qWait(50);
    QVERIFY(pointer.button(*source, start, true));
    bool moved = false;
    bool preview = false;
    bool released = false;
    QPoint destination;
    auto *area = desktop.Window.mainWindow()->dropArea();
    QString dragState;
    auto recordDrag = [&](const char *phase) {
      QDebug state(&dragState);
      state << phase << "grabber" << QWidget::mouseGrabber() << "buttons"
            << QGuiApplication::mouseButtons() << "drop"
            << area->currentDropLocation() << "overlay"
            << area->dropIndicatorOverlay()->isVisible() << "cursor"
            << QCursor::pos() << "source" << floating->geometry() << "target"
            << desktop.Window.geometry() << "destination"
            << desktop.Window.mapToGlobal(destination);
#ifdef Q_OS_WIN
      state << "native button" << bool(GetKeyState(VK_LBUTTON) & 0x8000)
            << "physical button" << bool(GetAsyncKeyState(VK_LBUTTON) & 0x8000);
#endif
    };
    // Queue the whole gesture before dispatching the press: it may enter a
    // native move loop. Separate timers also run in Wayland's QDrag loop.
    QTimer::singleShot(50, &desktop.Window, [&] {
      moved = pointer.move(*source, start + QPoint(0, 50), true);
    });
    QTimer::singleShot(150, &desktop.Window, [&] {
      recordDrag("before target motion");
      moved &=
          pointer.move(desktop.Window, desktop.Window.rect().center(), true);
    });
    QTimer::singleShot(350, &desktop.Window, [&] {
      recordDrag("before indicator motion");
      destination = location == KD::DropLocation_None
                        ? QPoint(100, 100)
                        : desktop.Window.mapFromGlobal(
                              area->dropIndicatorOverlay()->posForIndicator(
                                  static_cast<KD::DropLocation>(location)));
      moved &= pointer.move(desktop.Window, destination, true);
    });
    QTimer::singleShot(550, &desktop.Window, [&] {
      preview = area->currentDropLocation() == location;
      if (!preview)
        qWarning() << "Drop target mismatch: requested" << location << "actual"
                   << int(area->currentDropLocation()) << "cursor"
                   << QCursor::pos() << "destination"
                   << desktop.Window.mapToGlobal(destination) << "workbench"
                   << desktop.Window.geometry() << "floating"
                   << floating->geometry() << "overlay visible"
                   << area->dropIndicatorOverlay()->isVisible();
      const QString captures = qEnvironmentVariable("NEVERD_SHORTCUT_CAPTURES");
      if (!captures.isEmpty()) {
        QDir().mkpath(captures);
        const QString name = QString::fromLatin1(QTest::currentDataTag());
        desktop.Window.grab().save(captures + "/" + name + "-preview.png");
        floating->grab().save(captures + "/" + name + "-floating.png");
        if (onWayland())
          QProcess::execute(
              QStringLiteral("gdbus"),
              {QStringLiteral("call"), QStringLiteral("--session"),
               QStringLiteral("--dest"),
               QStringLiteral("org.gnome.Shell.Screenshot"),
               QStringLiteral("--object-path"),
               QStringLiteral("/org/gnome/Shell/Screenshot"),
               QStringLiteral("--method"),
               QStringLiteral("org.gnome.Shell.Screenshot.Screenshot"),
               QStringLiteral("false"), QStringLiteral("false"),
               captures + "/" + name + "-desktop.png"});
        else
          desktop.Window.screen()->grabWindow(0).save(captures + "/" + name +
                                                      "-desktop.png");
      }
      recordDrag("before release");
      released = pointer.button(desktop.Window, destination, false);
    });
    QTRY_VERIFY_WITH_TIMEOUT(released, 5000);
    // Native input is queued. A cancelled drag is still floating before its
    // release arrives; wait for dispatch before destroying its drop target.
    // Wayland ends QDrag through the data-device protocol, without updating
    // Qt's ordinary mouse-button state. Its hidden preview marks completion.
    if (!onWayland())
      QTRY_COMPARE(QGuiApplication::mouseButtons(),
                   Qt::MouseButtons(Qt::NoButton));
    QTRY_VERIFY(!area->dropIndicatorOverlay()->isVisible());
    QVERIFY(moved);
    QVERIFY2(preview, qPrintable(dragState));
    QTRY_COMPARE(desktop.Source.isFloating(),
                 location == KD::DropLocation_None);
    QVERIFY(desktop.Source.widget()->isVisible());
    if (location == KD::DropLocation_None) {
      QCOMPARE(desktop.Source.QWidget::window(), floating);
      QTRY_VERIFY(!floating->isMinimized());
      QTest::qWait(300);
      QCOMPARE(floating->windowHandle(), native.data());
      if (onWayland()) {
        QCOMPARE(native->windowStates(), originalStates);
        QVERIFY(shell(
            QStringLiteral(
                "(() => {const w = %1;"
                "if(w.minimized) throw Error('still minimized');"
                "const r = w.get_frame_rect(), b = global.neverdBeforeDrag;"
                "if(r.x !== b.x || r.y !== b.y || r.width !== b.width || "
                "r.height !== b.height)"
                "throw Error('cancel changed native geometry');"
                "})()")
                .arg(nativeWindow(*floating))));
      }
      auto *button = qobject_cast<QPushButton *>(desktop.Source.widget());
      QSignalSpy clicks(button, &QPushButton::clicked);
      // The compositor can keep the target above a cancelled maximized
      // source. Its center is covered at 150% scale; use exposed content.
      const QPoint point(button->width() * 3 / 4, button->height() * 3 / 4);
      QVERIFY(pointer.move(*button, point, false));
      QTest::qWait(50);
      QVERIFY(pointer.button(*button, point, true));
      QTest::qWait(50);
      QVERIFY(pointer.button(*button, point, false));
      QTRY_COMPARE(clicks.size(), 1);
    } else {
      QCOMPARE(desktop.Source.QWidget::window(), &desktop.Window);
      QCOMPARE(desktop.Source.group() == desktop.Target.group(),
               location == KD::DropLocation_Center);
    }
  }
};

int main(int argc, char **argv) {
  WindowFrame::prepareNativeWindows();
  QApplication app(argc, argv);
  DockingTests tests;
  return QTest::qExec(&tests, argc, argv);
}

#include "DockingTests.moc"
