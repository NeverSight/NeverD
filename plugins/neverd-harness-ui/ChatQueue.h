//===- ChatQueue.h - Workbench follow-ups -----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A compact view of the runtime's queue, never a second dispatch loop.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATQUEUE_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATQUEUE_H

#include "ChatStyle.h"

#include <QJsonArray>
#include <QWidget>

class QMenu;
class QToolButton;

namespace neverd::gui::pluginui {
class ChatQueue final : public QWidget {
  Q_OBJECT

public:
  explicit ChatQueue(const AppearanceContext *appearance, QWidget *parent);
  void replace(const QJsonArray &entries, bool paused);
  void display(bool running, bool canCompose, bool enabled, bool canSteer,
               bool preferSteer);
  void submitDefault();
  bool enterSteers() const { return EnterAction == Steer; }
  void setTurn(const QString &run, bool legacy);
  QString turn() const { return Run; }
  void retranslate();
  bool empty() const { return Entries.isEmpty(); }
  bool paused() const { return Paused; }
  bool contains(const QString &key) const;
  QString message(const QString &key) const;
  void openMenu();

signals:
  void followUp(const QString &mode);
  void promote(const QString &key, const QString &run);
  void change(const QString &key, const QString &operation);

private:
  void resizeEvent(QResizeEvent *event) override;
  void fit();

  Colors Color;
  QToolButton *Summary;
  QToolButton *Pause;
  QToolButton *Enqueue;
  QToolButton *Steer;
  QToolButton *EnterAction;
  QMenu *Menu;
  QJsonArray Entries;
  bool Paused = false;
  bool Legacy = false;
  QString Run, Pressed;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATQUEUE_H
