//===- HarnessWindowFrame.cpp - Application-painted Quick window ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reuse the desktop's platform hooks, palette and frame metrics. The adapter
/// translates QWindow input; QML paints the caption, controls and shadow.
//===----------------------------------------------------------------------===//

#include "HarnessWindowFrame.h"

#include "../../neverd-harness/Config.h"
#include "../../neverd-qt/Config.h"
#include "../../neverd-qt/app/WindowFramePlatform.h"

#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QMargins>
#include <QMouseEvent>
#include <QStyleHints>
#include <QWindow>
#include <algorithm>

namespace neverd::harness {
namespace {
namespace metrics = ::neverd::limits::gui_config;
namespace platform = ::neverd::gui::platform;
struct ChromeColor {
  const char *Name;
  const char *Light;
  const char *Dark;
};
constexpr ChromeColor ChromeColors[] = {
#define NEVERD_CHROME_COLOR(Name, Light, Dark, LightHighContrast,              \
                            DarkHighContrast)                                  \
  {#Name, Light, Dark},
#include "../../neverd-qt/app/ChromeColors.def"
};
constexpr ChromeColor ThemeColors[] = {
#define NEVERD_THEME_COLOR(Name, Light, Dark, LightHighContrast,               \
                           DarkHighContrast)                                   \
  {#Name, Light, Dark},
#include "../../neverd-qt/app/ThemeColors.def"
};
} // namespace

HarnessWindowFrame::HarnessWindowFrame(QObject *parent) : QObject(parent) {}

HarnessWindowFrame::~HarnessWindowFrame() {
  NativeFilter.reset();
  finishManualGesture();
  showEdges({});
}

void HarnessWindowFrame::attach(QWindow &window) {
  Window = &window;
  window.create();
  window.installEventFilter(this);
  NativeFilter = platform::createResizeFilter(
      window, [this](QPoint point) { return edgesAt(point); },
      [this] { prepareResize(); });
  connect(&window, &QWindow::windowStateChanged, this,
          &HarnessWindowFrame::updateState);
  updateState();
}

int HarnessWindowFrame::shadowMargin() const {
  return Window && Window->windowStates() &
                       (Qt::WindowMaximized | Qt::WindowFullScreen)
             ? 0
             : metrics::kWindowFrameShadowExtent;
}

int HarnessWindowFrame::titleHeight() const { return metrics::kTitleBarHeight; }
int HarnessWindowFrame::buttonWidth() const {
  return metrics::kTitleBarButtonWidth;
}
bool HarnessWindowFrame::maximized() const {
  return Window && Window->windowStates().testFlag(Qt::WindowMaximized);
}

QColor HarnessWindowFrame::chromeColor(const QString &name, bool light) const {
  for (const auto &color : ChromeColors)
    if (name == QLatin1String(color.Name))
      return QColor(QLatin1String(light ? color.Light : color.Dark));
  qWarning("Unknown Harness chrome color: %s", qPrintable(name));
  return {};
}

QColor HarnessWindowFrame::themeColor(const QString &name, bool light) const {
  for (const auto &color : ThemeColors)
    if (name == QLatin1String(color.Name))
      return QColor(QLatin1String(light ? color.Light : color.Dark));
  qWarning("Unknown Harness theme color: %s", qPrintable(name));
  return {};
}

void HarnessWindowFrame::updateState() {
  platform::configureFrame(*Window);
  const int margin = shadowMargin();
  platform::setShadowMargins(*Window, QMargins(margin, margin, margin, margin));
  emit stateChanged();
}

void HarnessWindowFrame::minimize() { Window->showMinimized(); }

void HarnessWindowFrame::toggleMaximized() {
  cancelTitleDrag();
  if (maximized())
    Window->showNormal();
  else
    Window->showMaximized();
}

void HarnessWindowFrame::pressTitle(QPointF anchor) {
  showEdges({});
  MoveAnchor = anchor;
  Moving = false;
}

void HarnessWindowFrame::cancelTitleDrag() {
  MoveAnchor.reset();
  Moving = false;
}

void HarnessWindowFrame::moveTitle(QPointF pointer, bool released) {
  if (!Moving) {
    const QPointF delta = pointer - Window->mapToGlobal(*MoveAnchor);
#ifdef Q_OS_WIN
    Q_UNUSED(released);
    // Keep small caption adjustments responsive and stay out of the Windows
    // system move loop, where shaking can minimize other windows.
    if (std::max(qAbs(delta.x()), qAbs(delta.y())) < kTitleDragThresholdPx)
      return;
#else
    if (released || delta.manhattanLength() <
                        QGuiApplication::styleHints()->startDragDistance())
      return;
    if (Window->startSystemMove()) {
      cancelTitleDrag();
      return;
    }
#endif
    if (maximized()) {
      const auto fraction = MoveAnchor->x() / Window->width();
      platform::restoreForResize(*Window);
      Window->showNormal();
      updateState();
      if (!MoveAnchor)
        return;
      const auto margin = shadowMargin();
      MoveAnchor->setX(margin + fraction * (Window->width() - 2 * margin));
      MoveAnchor->ry() += margin;
    }
    Moving = true;
  }
  const auto position = (pointer - *MoveAnchor).toPoint();
  if (Window->position() != position)
    Window->setPosition(position);
}

Qt::Edges HarnessWindowFrame::edgesAt(QPoint point) const {
  if (!Window ||
      Window->windowStates() & (Qt::WindowMinimized | Qt::WindowFullScreen))
    return {};
  const int margin = shadowMargin();
  const QRect bounds(QPoint(), Window->size());
  const QRect visible = bounds.adjusted(margin, margin, -margin, -margin);
  constexpr int inset = metrics::kWindowFrameResizeInset;
  constexpr int corner = metrics::kWindowFrameCornerReach;
  const QRect inner = visible.adjusted(inset, inset, -inset, -inset);
  if (!bounds.contains(point) || inner.contains(point))
    return {};
  Qt::Edges edges;
  if (point.x() < inner.left())
    edges |= Qt::LeftEdge;
  else if (point.x() > inner.right())
    edges |= Qt::RightEdge;
  if (point.y() < inner.top())
    edges |= Qt::TopEdge;
  else if (point.y() > inner.bottom())
    edges |= Qt::BottomEdge;
  if (edges & (Qt::LeftEdge | Qt::RightEdge)) {
    if (point.y() < visible.top() + corner)
      edges |= Qt::TopEdge;
    else if (point.y() > visible.bottom() - corner)
      edges |= Qt::BottomEdge;
  }
  if (edges & (Qt::TopEdge | Qt::BottomEdge)) {
    if (point.x() < visible.left() + corner)
      edges |= Qt::LeftEdge;
    else if (point.x() > visible.right() - corner)
      edges |= Qt::RightEdge;
  }
  return edges;
}

void HarnessWindowFrame::showEdges(Qt::Edges edges) {
  if (edges == ShownEdges)
    return;
  if (ShownEdges)
    QGuiApplication::restoreOverrideCursor();
  if (edges) {
    const bool horizontal = edges & (Qt::LeftEdge | Qt::RightEdge);
    const bool vertical = edges & (Qt::TopEdge | Qt::BottomEdge);
    Qt::CursorShape shape = horizontal ? Qt::SizeHorCursor : Qt::SizeVerCursor;
    if (horizontal && vertical)
      shape = bool(edges & Qt::LeftEdge) == bool(edges & Qt::TopEdge)
                  ? Qt::SizeFDiagCursor
                  : Qt::SizeBDiagCursor;
    QGuiApplication::setOverrideCursor(shape);
  }
  ShownEdges = edges;
}

void HarnessWindowFrame::prepareResize() {
  showEdges({});
  if (!maximized())
    return;
  const QRect visible = Window->geometry();
  platform::restoreForResize(*Window);
  Window->showNormal();
  updateState();
  const int margin = shadowMargin();
  Window->setGeometry(visible.adjusted(-margin, -margin, margin, margin));
}

void HarnessWindowFrame::finishManualGesture() {
  cancelTitleDrag();
  if (!Resizing)
    return;
  Resizing = {};
  if (Window)
    Window->setMouseGrabEnabled(false);
}

bool HarnessWindowFrame::eventFilter(QObject *object, QEvent *event) {
  if (object != Window)
    return false;
  if (event->type() == QEvent::Show)
    updateState();
  if (event->type() == QEvent::Hide || event->type() == QEvent::UngrabMouse ||
      event->type() == QEvent::WindowDeactivate) {
    finishManualGesture();
    showEdges({});
  }
  if (event->type() == QEvent::Leave)
    showEdges({});
  if (event->type() != QEvent::MouseMove &&
      event->type() != QEvent::MouseButtonPress &&
      event->type() != QEvent::MouseButtonRelease)
    return false;
  auto *mouse = static_cast<QMouseEvent *>(event);
  if (MoveAnchor) {
    const bool released = event->type() == QEvent::MouseButtonRelease &&
                          mouse->button() == Qt::LeftButton;
    if (released || (event->type() == QEvent::MouseMove &&
                     mouse->buttons() & Qt::LeftButton))
      moveTitle(mouse->globalPosition(), released);
    // Let the MouseArea see the release so its next click starts cleanly.
    if (!(mouse->buttons() & Qt::LeftButton))
      cancelTitleDrag();
    return event->type() == QEvent::MouseMove && Moving;
  }
  if (Resizing) {
    const QPoint delta = mouse->globalPosition().toPoint() - GestureOrigin;
    QRect next = GestureGeometry;
    if (Resizing & (Qt::LeftEdge | Qt::RightEdge)) {
      next.setWidth(
          std::clamp(GestureGeometry.width() +
                         (Resizing & Qt::LeftEdge ? -delta.x() : delta.x()),
                     Window->minimumWidth(), Window->maximumWidth()));
      if (Resizing & Qt::LeftEdge)
        next.moveRight(GestureGeometry.right());
    }
    if (Resizing & (Qt::TopEdge | Qt::BottomEdge)) {
      next.setHeight(
          std::clamp(GestureGeometry.height() +
                         (Resizing & Qt::TopEdge ? -delta.y() : delta.y()),
                     Window->minimumHeight(), Window->maximumHeight()));
      if (Resizing & Qt::TopEdge)
        next.moveBottom(GestureGeometry.bottom());
    }
    Window->setGeometry(next);
    if (event->type() == QEvent::MouseButtonRelease)
      finishManualGesture();
    return true;
  }
  const auto edges = edgesAt(mouse->position().toPoint());
  if (event->type() == QEvent::MouseMove && mouse->buttons() == Qt::NoButton)
    showEdges(edges);
  if (event->type() != QEvent::MouseButtonPress ||
      mouse->button() != Qt::LeftButton || !edges)
    return false;
  prepareResize();
  if (!Window->startSystemResize(edges)) {
    Resizing = edges;
    GestureOrigin = mouse->globalPosition().toPoint();
    GestureGeometry = Window->geometry();
    Window->setMouseGrabEnabled(true);
  }
  return true;
}
} // namespace neverd::harness
