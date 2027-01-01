//===- HarnessWindowPlacement.h - Initial and saved Harness geometry ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Center the first Harness window and restore a later launch's geometry only
/// when that geometry is still visible on a connected screen.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSWINDOWPLACEMENT_H
#define NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSWINDOWPLACEMENT_H

#include <QCoreApplication>
#include <QGuiApplication>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QVariant>
#include <QWindow>
#include <algorithm>
#include <limits>
#include <optional>

namespace neverd::harness {

class HarnessWindowPlacement {
public:
  static constexpr char SettingsKey[] = "ui/harnessWindowGeometry";
  static constexpr char MaximizedKey[] = "ui/harnessWindowMaximized";

  explicit HarnessWindowPlacement(QWindow &window, bool persistent = true)
      : Window(&window), Persistent(persistent) {
    QScreen *primary = QGuiApplication::primaryScreen();
    if (!primary) {
      Normal = window.geometry();
    } else {
      QScreen *target = primary;
      std::optional<QRect> restored;
      if (Persistent) {
        const QVariant value = QSettings().value(SettingsKey);
        if (value.metaType().id() == QMetaType::QRect)
          restored = restorableGeometry(window, value.toRect(), target);
      }
      QRect geometry;
      if (restored) {
        geometry = *restored;
        Maximized = QSettings().value(MaximizedKey, false).toBool();
      } else {
        target = primary;
        geometry = centeredGeometry(window, primary->availableGeometry());
      }
      window.setScreen(target);
      window.setGeometry(geometry);
      Normal = geometry;
      Initial = true;
    }
    if (!Persistent)
      return;
    const auto remember = [this] { rememberNormal(); };
    QObject::connect(&window, &QWindow::xChanged, &Context, remember);
    QObject::connect(&window, &QWindow::yChanged, &Context, remember);
    QObject::connect(&window, &QWindow::widthChanged, &Context, remember);
    QObject::connect(&window, &QWindow::heightChanged, &Context, remember);
    QObject::connect(&window, &QWindow::windowStateChanged, &Context,
                     [this](Qt::WindowState state) {
                       if (state == Qt::WindowMaximized)
                         Maximized = true;
                       else if (state == Qt::WindowNoState)
                         Maximized = false;
                     });
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, &Context,
                     [this] { save(); });
  }

  HarnessWindowPlacement(const HarnessWindowPlacement &) = delete;
  HarnessWindowPlacement &operator=(const HarnessWindowPlacement &) = delete;

  void show() {
    if (!Window)
      return;
    Window->show();
    if (Maximized) {
      Window->showMaximized();
    } else if (Initial) {
      // Some window managers assign their own position when first mapping a
      // window. Apply the chosen placement once more after that mapping.
      const QRect chosen = Normal;
      QTimer::singleShot(0, &Context, [this, chosen] {
        Initial = false;
        if (Window && Window->isVisible() &&
            Window->windowStates() == Qt::WindowNoState &&
            Window->geometry() != chosen)
          Window->setGeometry(chosen);
      });
    }
  }

  void save() {
    if (!Persistent || !Window)
      return;
    rememberNormal();
    if (!Normal.isValid() || Normal.isEmpty())
      return;
    QSettings settings;
    settings.setValue(SettingsKey, Normal);
    settings.setValue(MaximizedKey, Maximized);
  }

  static QRect centeredGeometry(QWindow &window, const QRect &available) {
    const QSize size = fitSize(window, window.size(), available);
    return QRect(
        QPoint(available.x() + (available.width() - size.width()) / 2,
               available.y() + (available.height() - size.height()) / 2),
        size);
  }

  /// Return the saved rectangle when it is on a connected screen. A window
  /// that is partly outside that screen is moved and resized back into it.
  static std::optional<QRect>
  restorableGeometry(QWindow &window, const QRect &saved, QScreen *&target) {
    if (saved.width() <= 0 || saved.height() <= 0)
      return {};
    // Reject corrupt coordinates before doing rectangle arithmetic.
    constexpr qint64 Limit = std::numeric_limits<int>::max() / 4;
    const qint64 x = saved.x(), y = saved.y();
    const qint64 w = saved.width(), h = saved.height();
    if (x < -Limit || x > Limit || y < -Limit || y > Limit || w > Limit ||
        h > Limit)
      return {};
    const auto screens = QGuiApplication::screens();
    for (QScreen *screen : screens) {
      if (screen->availableGeometry().contains(saved) &&
          saved.width() >= window.minimumWidth() &&
          saved.height() >= window.minimumHeight() &&
          saved.width() <= window.maximumWidth() &&
          saved.height() <= window.maximumHeight()) {
        target = screen;
        return saved;
      }
    }
    QScreen *best = nullptr;
    qint64 bestArea = 0;
    for (QScreen *screen : screens) {
      const QRect overlap = screen->availableGeometry().intersected(saved);
      // The top edge must be visible so that the window can be moved.
      if (overlap.isEmpty() ||
          saved.y() > screen->availableGeometry().bottom() ||
          saved.y() < screen->availableGeometry().top() - saved.height())
        continue;
      const qint64 area = qint64(overlap.width()) * overlap.height();
      if (area > bestArea) {
        best = screen;
        bestArea = area;
      }
    }
    if (!best || bestArea * 2 < w * h)
      return {};
    const QRect available = best->availableGeometry();
    const QSize size = fitSize(window, saved.size(), available);
    const int left =
        std::clamp(saved.x(), available.left(),
                   available.left() + available.width() - size.width());
    const int top =
        std::clamp(saved.y(), available.top(),
                   available.top() + available.height() - size.height());
    target = best;
    return QRect(QPoint(left, top), size);
  }

private:
  static QSize fitSize(QWindow &window, QSize requested,
                       const QRect &available) {
    // A screen smaller than the usual minimum still has to contain the window.
    QSize minimum = window.minimumSize();
    if (minimum.width() > available.width() ||
        minimum.height() > available.height()) {
      minimum.setWidth(std::min(minimum.width(), available.width()));
      minimum.setHeight(std::min(minimum.height(), available.height()));
      window.setMinimumSize(minimum);
    }
    const int width = std::clamp(
        requested.width(), window.minimumWidth(),
        std::max(window.minimumWidth(),
                 std::min(window.maximumWidth(), available.width())));
    const int height = std::clamp(
        requested.height(), window.minimumHeight(),
        std::max(window.minimumHeight(),
                 std::min(window.maximumHeight(), available.height())));
    return QSize(std::min(width, available.width()),
                 std::min(height, available.height()));
  }

  void rememberNormal() {
    if (Window && Window->windowStates() == Qt::WindowNoState) {
      const QRect geometry = Window->geometry();
      if (geometry.isValid() && !geometry.isEmpty())
        Normal = geometry;
    }
  }

  QPointer<QWindow> Window;
  bool Persistent;
  bool Maximized = false;
  bool Initial = false;
  QRect Normal;
  QObject Context;
};

} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSWINDOWPLACEMENT_H
