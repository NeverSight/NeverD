//===- ChatPassage.h - Quoted text and inline follow-ups -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// References use rendered offsets. A passage conversation has its own
/// editor and never borrows the main draft, selection or attachments.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATPASSAGE_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATPASSAGE_H

#include "ChatStyle.h"

#include <QFrame>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QTimer>

class QLabel;
class QScrollArea;
class QToolButton;
class QVBoxLayout;

namespace neverd::gui::pluginui {
class ComposerField;
class MessageText;

/// One line in the composer or a saved question, even for several quotes.
class ChatQuotes final : public QWidget {
  Q_OBJECT
public:
  ChatQuotes(const AppearanceContext *appearance, bool editable,
             QWidget *parent);
  void setQuotes(const QJsonArray &quotes);
  void append(const QJsonObject &anchor);
  const QJsonArray &quotes() const { return Quotes; }
  void refresh();

signals:
  void jump(const QJsonObject &anchor);

protected:
  void resizeEvent(QResizeEvent *event) override;

private:
  void fit();
  Colors Color;
  QJsonArray Quotes;
  qsizetype Current = 0;
  QToolButton *Earlier, *Link, *Later, *Remove = nullptr;
};

class ChatPassage final : public QFrame {
  Q_OBJECT
public:
  ChatPassage(const AppearanceContext *appearance, QWidget *parent);
  void open(const QJsonObject &anchor);
  void archive(const QJsonObject &anchor);
  void receive(const QJsonObject &thread, const QString &error = {});
  void flush();
  void refresh();
  void submit();
  void focusEditor();
  void setQuoteEnabled(bool enabled);
  void reset();
  QWidget *editor() const;
  QString id() const { return Thread["id"].toString(); }
  const QJsonObject &anchor() const { return Anchor; }

signals:
  void request(const QJsonObject &values);
  void dismiss();
  void jump(const QJsonObject &anchor);
  void quote(const QString &text);

private:
  void updateActions();
  void render(bool restyle = false);
  void issue(const QString &action);
  const AppearanceContext *Appearance;
  ChatQuotes *Source;
  QToolButton *Close, *Send, *Share, *Replace;
  QScrollArea *Scroll;
  QVBoxLayout *Answers;
  QLabel *Notice;
  ComposerField *Field;
  QTimer Save;
  QJsonObject Anchor, Thread, Incoming;
  bool CanQuote = true;
  struct Turn {
    QLabel *Question;
    MessageText *Answer;
    ChatQuotes *Source;
    QString Text;
  };
  QList<Turn> Turns;
  bool Pending = false;
  bool Archived = false;
  bool Following = true;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATPASSAGE_H
