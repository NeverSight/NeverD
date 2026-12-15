//===- WindowFrameTests.cpp - Native Harness frame checks -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the Windows resize contract through native hit testing and real
/// maximize/restore transitions, independently of the QML decoration.
//===----------------------------------------------------------------------===//

#include "platform/HarnessWindowFrame.h"

#include <QGuiApplication>
#include <QMouseEvent>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStyleHints>
#include <QWindow>
#include <QtTest>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace neverd::harness;

class WindowFrameTests : public QObject {
  Q_OBJECT
private:
  static LRESULT hit(QWindow &window, QPoint point) {
    const auto handle = reinterpret_cast<HWND>(window.winId());
    POINT position{qRound(point.x() * window.devicePixelRatio()),
                   qRound(point.y() * window.devicePixelRatio())};
    ClientToScreen(handle, &position);
    return SendMessageW(handle, WM_NCHITTEST, 0,
                        MAKELPARAM(position.x, position.y));
  }

private slots:
  void initTestCase() {
    // Under another platform plugin winId() is no window handle.
    QVERIFY2(QGuiApplication::platformName() == "windows",
             "The native frame checks need the windows platform plugin.");
  }

  void framelessWindowRetainsNativeResizeEdges() {
    QWindow window;
    window.setFlags(Qt::Window | Qt::FramelessWindowHint |
                    Qt::NoDropShadowWindowHint | Qt::WindowDoesNotAcceptFocus);
    window.setMinimumSize({500, 300});
    window.setGeometry(80, 80, 900, 640);
    HarnessWindowFrame frame;
    frame.attach(window);
    const auto style =
        GetWindowLongPtrW(reinterpret_cast<HWND>(window.winId()), GWL_STYLE);
    QVERIFY(style & WS_THICKFRAME);
    QVERIFY(!(style & WS_CAPTION));
    QCOMPARE(hit(window, {1, 1}), LRESULT(HTTOPLEFT));
    QCOMPARE(hit(window, {450, 1}), LRESULT(HTTOP));
    QCOMPARE(hit(window, {1, 320}), LRESULT(HTLEFT));
    QCOMPARE(hit(window, {898, 320}), LRESULT(HTRIGHT));
    QCOMPARE(hit(window, {450, 638}), LRESULT(HTBOTTOM));
    QCOMPARE(hit(window, {898, 638}), LRESULT(HTBOTTOMRIGHT));
    QCOMPARE(hit(window, {450, 320}), LRESULT(HTCLIENT));
  }

  void titleDragKeepsTheGrabPointAndReleases() {
    struct DragWindow final : QQuickWindow {
      bool SystemMove = false;
      bool nativeEvent(const QByteArray &type, void *message,
                       qintptr *result) override {
        const auto *msg = static_cast<const MSG *>(message);
        if (msg->message == WM_SYSCOMMAND &&
            (msg->wParam & 0xfff0) == SC_MOVE) {
          SystemMove = true;
          *result = 0;
          return true;
        }
        return QQuickWindow::nativeEvent(type, message, result);
      }
    } window;
    window.setFlags(Qt::Window | Qt::FramelessWindowHint |
                    Qt::NoDropShadowWindowHint | Qt::WindowDoesNotAcceptFocus);
    window.setGeometry(80, 80, 800, 500);
    HarnessWindowFrame frame;
    frame.attach(window);
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("windowFrame", &frame);
    QQmlComponent component(
        &engine, QUrl::fromLocalFile(QFINDTESTDATA("../ui/WindowDrag.qml")));
    std::unique_ptr<QObject> drag(component.create());
    QVERIFY2(drag, qPrintable(component.errorString()));
    auto *strip = qobject_cast<QQuickItem *>(drag.get());
    QVERIFY(strip);
    strip->setParentItem(window.contentItem());
    // The conversation title starts to the right of the project sidebar.
    strip->setPosition({250, 10});
    strip->setSize({550, 40});
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const auto start = window.position();
    const QPoint grip(360, 30);
    QTest::mousePress(&window, Qt::LeftButton, {}, grip);
    QTest::qWait(QGuiApplication::styleHints()->mousePressAndHoldInterval() +
                 10);
    QTest::mouseMove(&window, grip + QPoint(1, 1));
    QCOMPARE(window.position(), start);
    QTest::mouseMove(&window, grip + QPoint(46, 28));
    QCOMPARE(window.position(), start + QPoint(46, 28));
    QTest::mouseMove(&window, grip - QPoint(26, 10));
    QCOMPARE(window.position(), start + QPoint(20, 18));
    for (int i = 0; i < 5; ++i) {
      QTest::mouseMove(&window, grip + QPoint(60, 0));
      QTest::mouseMove(&window, grip - QPoint(60, 0));
    }
    // The last move can be coalesced into the button-up event.
    const QPoint releasePoint = grip + QPoint(14, 6);
    QMouseEvent release(QEvent::MouseButtonRelease, releasePoint,
                        window.mapToGlobal(releasePoint), Qt::LeftButton,
                        Qt::NoButton, {});
    QCoreApplication::sendEvent(&window, &release);
    const auto drop = window.position();
    QTest::mouseMove(&window, grip + QPoint(40, 20));
    QCOMPARE(window.position(), drop);
    QVERIFY(!strip->property("pressed").toBool());

    // A small deliberate movement of the brand strip should track right away.
    strip->setPosition({0, 10});
    const QPoint brand(90, 30);
    QTest::mousePress(&window, Qt::LeftButton, {}, brand);
    QTest::mouseMove(&window, brand + QPoint(3, 0));
    const auto firstStep = window.position() - drop;
    QTest::mouseRelease(&window, Qt::LeftButton, {}, brand);
    QCOMPARE(firstStep, QPoint(3, 0));
    QCOMPARE(drop, start + QPoint(34, 24));
    strip->setPosition({250, 10});
    QTest::mouseDClick(&window, Qt::LeftButton, {}, grip);
    QTRY_VERIFY(frame.maximized());
    const QPoint mouse = window.mapToGlobal(grip + QPoint(30, 90));
    QTest::mousePress(&window, Qt::LeftButton, {}, grip);
    QTest::mouseMove(&window, grip + QPoint(30, 90));
    QTRY_VERIFY(!frame.maximized());
    QCOMPARE(window.size(), QSize(800, 500));
    const QPoint restored = window.mapFromGlobal(mouse);
    QCOMPARE(restored.y(), grip.y() + frame.shadowMargin());
    QTest::mouseRelease(&window, Qt::LeftButton, {}, restored);
    QVERIFY(!strip->property("pressed").toBool());
    QVERIFY(!window.SystemMove);
  }

  void maximizeRestoreKeepsControlsAndResizeAdmission() {
    QWindow window;
    window.setFlags(Qt::Window | Qt::FramelessWindowHint |
                    Qt::NoDropShadowWindowHint | Qt::WindowDoesNotAcceptFocus);
    window.setMinimumSize({500, 300});
    window.setGeometry(80, 80, 900, 640);
    HarnessWindowFrame frame;
    frame.attach(window);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    frame.toggleMaximized();
    QTRY_VERIFY(frame.maximized());
    QCOMPARE(frame.shadowMargin(), 0);
    QCOMPARE(hit(window, {1, window.height() / 2}), LRESULT(HTLEFT));
    frame.toggleMaximized();
    QTRY_VERIFY(!frame.maximized());
    QVERIFY(frame.shadowMargin() > 0);
    QCOMPARE(window.size(), QSize(900, 640));
    frame.minimize();
    QTRY_VERIFY(window.windowStates().testFlag(Qt::WindowMinimized));
    window.showNormal();
    QTRY_VERIFY(!window.windowStates().testFlag(Qt::WindowMinimized));
    window.close();
  }
};

int main(int argc, char **argv) {
  QGuiApplication app(argc, argv);
  WindowFrameTests tests;
  return QTest::qExec(&tests, argc, argv);
}

#include "WindowFrameTests.moc"
