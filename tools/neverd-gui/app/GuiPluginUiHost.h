//===- GuiPluginUiHost.h - Mount native plugin views ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_GUIPLUGINUIHOST_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_GUIPLUGINUIHOST_H

#include <QCoreApplication>
#include <QFuture>
#include <QList>
#include <QObject>
#include <QRect>
#include <QSet>
#include <functional>

class QAction;
class QWidget;

namespace neverd::gui {
class PluginJobs;
class Session;

class GuiPluginUiHost final : public QObject {
  Q_DECLARE_TR_FUNCTIONS(neverd::gui::GuiPluginUiHost)

public:
  using Navigate = std::function<void(const QString &)>;
  /// Views float in the part of \p workbench that \p available gives, in the
  /// workbench's coordinates.
  GuiPluginUiHost(QWidget &workbench, Session &session,
                  std::function<QRect()> available, Navigate navigate);
  ~GuiPluginUiHost() override;
  std::function<void(QWidget *, const QString &)> previewObservation;
  std::function<QFuture<bool>(const QJsonObject &)> locateDocument;
  bool contains(const QWidget *widget) const;
  QList<QAction *> menuActions(const QString &pluginId) const;
  /// Moves every view onto \p surface, another window the person works in,
  /// to float in the part \p available gives in the surface's coordinates.
  /// Its window takes the plugins' menu shortcuts too. Focus mode lends its
  /// workspace this way. The views come back with returnViews(), or by
  /// themselves when the surface is destroyed.
  void lendViews(QWidget &surface, std::function<QRect()> available);
  void returnViews();
  /// Default launchers must leave page actions accessible. A manually
  /// positioned view stays where it was placed.
  void keepClear(QWidget &control);

private:
  class Binding;
  bool eventFilter(QObject *object, QEvent *event) override;
  void moveViews(QWidget &surface, std::function<QRect()> available);
  void scheduleLayout();
  void layoutViews();
  void clearActions(QRect &geometry, int gap, int top) const;

  QWidget &Workbench;
  QWidget *Surface;
  Session &Project;
  PluginJobs &Jobs;
  std::function<QRect()> WorkbenchArea;
  std::function<QRect()> Available;
  QMetaObject::Connection SurfaceGone;
  Navigate Jump;
  QList<Binding *> Bindings;
  QSet<QWidget *> Controls;
  bool LayoutQueued = false;
};
} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_GUIPLUGINUIHOST_H
