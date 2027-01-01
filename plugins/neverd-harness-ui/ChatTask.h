//===- ChatTask.h - Confirm a goal or one-time question -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// In-card task confirmation. Editing these fields never changes the draft
/// or the workspace's model settings.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATTASK_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATTASK_H

#include "ChatStyle.h"

#include <QJsonObject>
#include <QString>
#include <QTimer>
#include <QWidget>
#include <functional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QToolButton;

namespace neverd::gui::pluginui {
class ComposerField;

class ChatTask final : public QWidget {
public:
  using Apply = std::function<void(const QString &, const QJsonObject &)>;
  ChatTask(const AppearanceContext *appearance, Apply apply,
           std::function<void()> close, QWidget *parent);
  void open(bool goal, const QString &prefill, const QJsonObject &state,
            const QString &latestReply);
  void setBusy(bool busy);
  void showAnswer(const QString &answer, const QString &error);
  void refreshIcons();
  void retranslate();
  void focusField();

private:
  struct Draft {
    QString Text, Tokens, Rounds;
  };
  void load(const Draft &draft);
  void switchGoal(bool resume);
  void updateActions();
  void submit();

  Colors Color;
  Apply Send;
  QLabel *Mark, *Title, *Info, *BudgetLabel, *RoundsLabel, *Note, *Error;
  QLabel *Progress;
  QScrollArea *Area;
  QComboBox *Models;
  ComposerField *Field;
  QLineEdit *Tokens, *Rounds;
  QPushButton *Resume, *New, *Close, *Submit, *Pause;
  QToolButton *ReplyAction;
  QTimer Feedback;
  QJsonObject State;
  Draft Alternate;
  QString Question, Answer, Failure, Latest;
  bool Goal = false;
  bool Active = false;
  bool Editing = false;
  bool Busy = false;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATTASK_H
