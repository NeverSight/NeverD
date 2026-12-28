//===- ChatFind.h - Workbench chat search ----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Search only the rendered messages in the visible workbench conversation.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATFIND_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATFIND_H

#include "ChatStyle.h"
#include "ChatTranscript.h"

class QAction;
class QLabel;
class QLineEdit;
class QMenu;
class QToolButton;

namespace neverd::gui::pluginui {
class ChatFind final : public QWidget {
  Q_OBJECT
public:
  ChatFind(const AppearanceContext *appearance, QWidget *parent);
  QLineEdit *field() const { return Field; }
  ChatTranscript::Query query() const;
  void display(qsizetype current, qsizetype count) {
    display(Field, Count, current, count);
  }
  static void display(QLineEdit *field, QLabel *label, qsizetype current,
                      qsizetype count);
  void showOptions();
  void updateOptions();
  void reset();

signals:
  void changed();

protected:
  void changeEvent(QEvent *event) override;

private:
  Colors Color;
  QLineEdit *Field;
  QLabel *Count;
  QToolButton *Options;
  QMenu *Menu;
  QAction *All, *Questions, *Replies, *Exact;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATFIND_H
