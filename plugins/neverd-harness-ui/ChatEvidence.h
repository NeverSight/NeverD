//===- ChatEvidence.h - Read one citation in place -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATEVIDENCE_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATEVIDENCE_H

#include "ChatStyle.h"

#include <QFrame>
#include <QList>
#include <QTimer>

class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QToolButton;

namespace neverd::gui {
class ElidedLabel;
}

namespace neverd::harness::syntax {
class EditorHighlighter;
}

namespace neverd::gui::pluginui {
/// One read-only shelf. Never interpret a location in the text as a link.
class ChatEvidence final : public QFrame {
  Q_OBJECT

public:
  ChatEvidence(const AppearanceContext *appearance, QWidget *parent);
  static QString documentRow(bool instructions, qint64 line);
  void present(const QJsonObject &page, const QString &number);
  void unavailable(const QString &reason);
  void refresh();
  void copyShortcut();
  void showFind();
  bool stepFind(int step);
  bool closeFind();

signals:
  void openRequested();
  void dismissed();

protected:
  void resizeEvent(QResizeEvent *event) override;

private:
  void findMatch(int step);
  void copy();
  void updateCopy();
  void fitHeader();
  void fitHeight();
  const AppearanceContext *Appearance;
  QHBoxLayout *Header;
  ElidedLabel *Title, *Hint;
  QToolButton *Search, *Copy, *Open, *Close;
  QPlainTextEdit *Text;
  QLineEdit *Find = nullptr;
  QLabel *Count = nullptr;
  QList<int> Hits;
  qsizetype Current = -1;
  harness::syntax::EditorHighlighter *Syntax;
  QTimer Feedback;
  QString Address, DocumentTitle, List, Range, Language, Number, Preview;
  bool HasMore = false;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATEVIDENCE_H
