//===- ChatPicker.h - Local conversation actions ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One anchored picker for slash completion and keyboard browsing. The latter
/// has its own search field: browsing never borrows or replaces the draft.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATPICKER_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATPICKER_H

#include "ChatStyle.h"

#include <QFrame>
#include <QList>
#include <functional>

class QAction;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;

namespace neverd::gui::pluginui {
class ChatShortcuts;
class ChatPicker final : public QFrame {
public:
  struct Item {
    QString Title, Icon;
    const char *Ink;
    std::function<void(const QString &)> Choose;
    QString Key, Shortcut, Detail;
    bool Argument = false;
    bool Enabled = true;
    // A fixed option, not a free-text argument. Tab uses the canonical
    // token; the localized title and any aliases also select this row.
    QStringList Tokens = {};
    QString Alias = {};
    // Unavailable actions stay hidden unless they can explain how to proceed.
    QString DisabledReason = {};
    bool matchesKey(const QString &term) const {
      return !term.isEmpty() && (term.compare(Key, Qt::CaseInsensitive) == 0 ||
                                 term.compare(Alias, Qt::CaseInsensitive) == 0);
    }
  };
  using Options = QList<Item>;
  using Provider = std::function<Options(bool consumesInput)>;

  ChatPicker(const AppearanceContext *appearance, QPlainTextEdit *editor,
             QWidget *anchor, QWidget *parent);
  void bind(ChatShortcuts &keys, Provider commands);
  void openCommands();
  void refreshCommands();
  void refreshIcons();
  bool complete();
  void browse(Options options, const QString &hint, const QString &query = {},
              const QString &emptyNotice = {});
  // Keep a field's text intact while searching an asynchronous list.
  void suggest(QLineEdit *field, Options options, const QString &hint,
               const QString &notice, QAction *refresh);
  bool suggesting() const { return Field != nullptr; }
  static bool isCommand(const QString &text);
  bool completing() const { return Inline && !isHidden(); }
  bool blocksSubmission() const;
  void dismiss(bool focus = true);
  void accept(bool explicitChoice = false);

private:
  class ChoiceRow;
  void filter(const QString &query, bool refresh = false);
  void place();
  bool eventFilter(QObject *target, QEvent *event) override;
  void paintEvent(QPaintEvent *event) override;
  bool navigate(QKeyEvent *key);

  Colors Color;
  QPlainTextEdit *Editor;
  QWidget *Anchor;
  QLineEdit *Search;
  QLineEdit *Field = nullptr;
  QAction *Refresh = nullptr;
  QString Notice;
  QListWidget *Rows;
  ChoiceRow *Delegate;
  QLabel *Empty;
  Options Entries;
  Provider Commands;
  QString Argument;
  int CompletionRevision = -1;
  bool Inline = false;
  bool CommandSearch = false;
  bool Navigated = false;
  bool Composing = false;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATPICKER_H
