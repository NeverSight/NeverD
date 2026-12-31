//===- ChatTranscript.h - Floating Harness messages -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H

#include "ChatImages.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QScrollArea>
#include <functional>

class QJsonArray;
class QTextBrowser;
class QTimer;
class QToolButton;
class QUrl;
class QVBoxLayout;

namespace neverd::gui::pluginui {
class AppearanceContext;

/// The outline of a user message, which the panel's style sheet draws in the
/// workbench's border color (an outline the high contrast themes need).
inline constexpr int BubbleBorderWidth = 1;

class ChatPicker;
class ChatTranscript final : public QScrollArea {
  Q_DECLARE_TR_FUNCTIONS(neverd::gui::pluginui::ChatTranscript)

public:
  using OpenLink = std::function<void(const QUrl &, QTextBrowser *)>;
  using RequestExecution = std::function<void(const QString &)>;
  enum class Tool {
    Copy,
    Edit,
    Reuse,
    Quote,
    Fork,
    Rewind,
    SendFromHere,
    PreviousAnswer,
    NextAnswer
  };
  using MakeButton = std::function<QToolButton *(Tool, QWidget *)>;
  using Activate = std::function<void(Tool, const QString &, const QString &)>;

  ChatTranscript(OpenLink openLink, RequestExecution requestExecution,
                 const AppearanceContext *appearance, MakeButton makeButton,
                 Activate activate, QWidget *parent);
  void setCommandState(bool enabled, const QString &editingKey);
  void setProgress(const QJsonObject &state);
  void refreshAppearance();
  void setPassageControls(bool available);
  void setQuoteEnabled(bool enabled);
  std::function<void(const QJsonObject &)> AskPassage, QuotePassage, ShowQuote;
  bool jumpToPassage(const QJsonObject &anchor, bool preview = false);
  void closePassagePreview();
  bool hasPassageMark() const { return !MarkedPassage.isNull(); }
  void clearPassage();
  void setThreadControls(bool available) { ThreadControls = available; }
  bool supportsThreads() const { return ThreadControls; }
  void setReplyControls(bool available) { ReplyControls = available; }
  std::function<void(const QString &, int)> SelectReplyVersion;
  bool canBranch(Tool action) const;
  void browseThreads(ChatPicker &picker, Tool action, const QString &query);
  enum class Role { All, Questions, Replies };
  struct Query {
    QString Text;
    Role Speaker;
    Qt::CaseSensitivity Casing;
  };
  struct Results {
    qsizetype Current, Total;
  };
  QString selectedLine() const;
  Results findText(const Query &query, int step, qsizetype changedFrom);
  void scrollToTail(bool visitLive = false);
  bool canReturn() const;
  void returnToReading();
  bool readPage(int key, bool pressed);
  void restoreLastQuestion();
  bool hasRuns() const;
  void showRun(const QString &id = {});
  void browseRuns(ChatPicker &picker, const QString &query);
  void browseEvidence(ChatPicker &picker, const QString &query);
  void markCitation(QTextBrowser *body, const QUrl &url);
  void clearCitation();
  void revealCitation();
  QString citationNumber() const;
  QString markdown() const;
  void jumpToQuestion(const QString &handle);
  void browseQuestions(ChatPicker &picker, const QString &query, bool jump);
  void browseOutline(ChatPicker &picker, const QString &query);
  QString latestReply() const;
  void copyReply(ChatPicker &picker, const QString &number,
                 bool immediately = false);
  void zoom(int delta);
  // The pending row is visual only. Wire offsets and history operations
  // always refer to confirmed messages.
  ReadImage ReadPicture;
  std::function<void(const ChatImage &)> AttachPicture;
  void stageInput(const QString &text, bool steering,
                  const ChatPictures &pictures, const QJsonArray &quotes);
  bool retractInput();
  void replaceTail(qsizetype first, const QJsonArray &entries, bool posted);
  void updateExecution(const QString &runId, qsizetype first,
                       const QJsonArray &records);
  bool empty() const { return Bubbles.isEmpty() && !Outgoing; }

protected:
  void changeEvent(QEvent *event) override;

private:
  struct Passage {
    QString Text, Kind;
    int Row, Position;
  };
  QList<Passage> questions() const;
  QList<Passage> answerParts(int number) const;

  void goTo(const Passage &passage);
  class Bubble;
  bool viewportEvent(QEvent *event) override;
  int messageWidth() const;

  OpenLink Navigate;
  RequestExecution RequestLog;
  const AppearanceContext *Appearance;
  struct ReadingPoint {
    QPointer<QTextBrowser> Body;
    int Position = 0;
    int Top = 0;
  };
  ReadingPoint visibleLine() const;
  void rememberReading();
  void positionLine(const ReadingPoint &point);
  void labelNavigation();
  void layoutNavigation();
  ReadingPoint Departure;
  QPointer<QTextBrowser> Citation;
  int BeforePreview = 0, AfterPreview = -1;
  QToolButton *Back = nullptr;
  QToolButton *Latest = nullptr;
  int Zoom = 0;
  MakeButton Button;
  Activate Trigger;
  bool CommandsEnabled = true;
  QString EditingKey;
  bool PassageControls = false;
  QPointer<QTextBrowser> MarkedPassage;
  QJsonObject MarkAnchor;
  int applyPassageMark(const QJsonObject &anchor);
  int BeforePassage = 0, AfterPassage = -1;
  QFrame *SelectionBar = nullptr;
  QToolButton *Ask = nullptr, *Quote = nullptr;
  QPointer<QTextBrowser> Selecting;
  void selectionChanged(QTextBrowser *body);
  void useSelection(bool ask);
  bool ThreadControls = false;
  bool ReplyControls = false;
  struct Hit {
    qsizetype Row = -1;
    int Position = -1;
    bool operator==(const Hit &) const = default;
  };
  QList<Hit> Hits;
  qsizetype Current = -1;
  void updateLatest();
  void updateTime();
  void updateProgress();
  QJsonObject Progress;
  QTimer *Clock = nullptr;
  QString LastQuery;
  QVBoxLayout *Messages = nullptr;
  QList<Bubble *> Bubbles;
  Bubble *Outgoing = nullptr;
  bool FollowingTail = true;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H
