//===- HarnessWindowFrame.h - Application-painted Quick window --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Qt Quick frame adapter using the workbench's native window integration.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSWINDOWFRAME_H
#define NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSWINDOWFRAME_H

#include <QColor>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <memory>
#include <optional>

class QAbstractNativeEventFilter;
class QWindow;

namespace neverd::harness {
class HarnessWindowFrame final : public QObject {
  Q_OBJECT
  Q_PROPERTY(int shadowMargin READ shadowMargin NOTIFY stateChanged)
  Q_PROPERTY(int titleHeight READ titleHeight CONSTANT)
  Q_PROPERTY(int buttonWidth READ buttonWidth CONSTANT)
  Q_PROPERTY(bool maximized READ maximized NOTIFY stateChanged)

public:
  explicit HarnessWindowFrame(QObject *parent = nullptr);
  ~HarnessWindowFrame() override;
  void attach(QWindow &window);
  int shadowMargin() const;
  int titleHeight() const;
  int buttonWidth() const;
  bool maximized() const;
  Q_INVOKABLE void minimize();
  Q_INVOKABLE void toggleMaximized();
  Q_INVOKABLE void pressTitle(QPointF anchor);
  Q_INVOKABLE void cancelTitleDrag();
  Q_INVOKABLE QColor chromeColor(const QString &name, bool light) const;
  /// A role of the workbench's code-view colors (ThemeColors.def).
  Q_INVOKABLE QColor themeColor(const QString &name, bool light) const;

signals:
  void stateChanged();

protected:
  bool eventFilter(QObject *object, QEvent *event) override;

private:
  Qt::Edges edgesAt(QPoint point) const;
  void moveTitle(QPointF pointer, bool released);
  void prepareResize();
  void updateState();
  void showEdges(Qt::Edges edges);
  void finishManualGesture();
  QPointer<QWindow> Window;
  std::unique_ptr<QAbstractNativeEventFilter> NativeFilter;
  Qt::Edges ShownEdges;
  Qt::Edges Resizing;
  QPoint GestureOrigin;
  QRect GestureGeometry;
  std::optional<QPointF> MoveAnchor;
  bool Moving = false;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSWINDOWFRAME_H
