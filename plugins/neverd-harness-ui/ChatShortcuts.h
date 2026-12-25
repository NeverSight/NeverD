//===- ChatShortcuts.h - Keyboard scope for embedded chat -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A docked panel shares its window with the workbench. Registering a second
/// QShortcut for e.g. Save or Show Commands would make the host's shortcut
/// ambiguous. Intercept only keys bound in the focused part of the chat.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATSHORTCUTS_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATSHORTCUTS_H

#include <QApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QWidget>
#include <functional>
#include <utility>

namespace neverd::gui::pluginui {
class ChatShortcuts final : public QObject {
public:
  explicit ChatShortcuts(QWidget *panel) : QObject(panel) {
    connect(qApp, &QApplication::focusChanged, this,
            [this, panel](QWidget *before, QWidget *after) {
              Composing = false;
              if (before)
                before->removeEventFilter(this);
              if (after && after->window() == panel->window() &&
                  (panel == after || panel->isAncestorOf(after)))
                after->installEventFilter(this);
            });
  }

  void bind(QWidget *scope, const QKeySequence &key,
            std::function<void()> run) {
    Commands.append({scope, key[0], std::move(run)});
  }

private:
  struct Command {
    QWidget *Scope;
    QKeyCombination Key;
    std::function<void()> Run;
  };
  QList<Command> Commands;
  bool Composing = false;

  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::InputMethod)
      Composing =
          !static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty();
    if (Composing || (event->type() != QEvent::ShortcutOverride &&
                      event->type() != QEvent::KeyPress))
      return false;
    const auto *key = static_cast<QKeyEvent *>(event);
    // Qt can report Shift+Tab as either Shift+Tab or Backtab.
    const auto combination =
        key->key() == Qt::Key_Backtab
            ? QKeyCombination(key->modifiers() | Qt::ShiftModifier, Qt::Key_Tab)
            : key->keyCombination();
    auto *widget = static_cast<QWidget *>(object);
    for (const auto &command : std::as_const(Commands)) {
      if (command.Key != combination ||
          !(command.Scope == widget || command.Scope->isAncestorOf(widget)))
        continue;
      event->accept();
      if (event->type() == QEvent::KeyPress && !key->isAutoRepeat())
        command.Run();
      return true;
    }
    return false;
  }
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATSHORTCUTS_H
