//===- ChatEvidence.h - Read one citation in place -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATEVIDENCE_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATEVIDENCE_H

#include "ChatStyle.h"

#include <QFrame>

class QLabel;
class QPlainTextEdit;
class QToolButton;

namespace neverd::harness::syntax {
class EditorHighlighter;
}

namespace neverd::gui::pluginui {
/// One read-only shelf. Never interpret a location in the text as a link.
class ChatEvidence final : public QFrame {
  Q_OBJECT

public:
  ChatEvidence(const AppearanceContext *appearance, QWidget *parent);
  void present(const QJsonObject &page, const QString &number);
  void unavailable(const QString &reason);
  void refresh();

signals:
  void openRequested();
  void dismissed();

protected:
  void resizeEvent(QResizeEvent *event) override;

private:
  void fitHeader();
  const AppearanceContext *Appearance;
  QLabel *Title, *Hint;
  QToolButton *Open, *Close;
  QPlainTextEdit *Text;
  harness::syntax::EditorHighlighter *Syntax;
  QString Address, Language, Number;
  bool HasMore = false;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATEVIDENCE_H
