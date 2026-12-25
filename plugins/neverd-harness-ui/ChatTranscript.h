//===- ChatTranscript.h - Floating Harness messages -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H

#include <QCoreApplication>
#include <QList>
#include <QScrollArea>
#include <functional>

class QJsonArray;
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
  using OpenLink = std::function<void(const QUrl &)>;
  using RequestExecution = std::function<void(const QString &)>;
  enum class Tool { Copy, Edit, Reuse, Quote, Fork, Rewind };
  using MakeButton = std::function<QToolButton *(Tool, QWidget *)>;
  using Activate = std::function<void(Tool, const QString &, const QString &)>;

  ChatTranscript(OpenLink openLink, RequestExecution requestExecution,
                 const AppearanceContext *appearance, MakeButton makeButton,
                 Activate activate, QWidget *parent);
  void setCommandsEnabled(bool enabled);
  void setThreadControls(bool available) { ThreadControls = available; }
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
  void scrollToTail();
  bool readPage(int key, bool pressed);
  void restoreLastQuestion();
  bool hasRuns() const;
  void showRun(const QString &id = {});
  void browseRuns(ChatPicker &picker, const QString &query);
  void browseEvidence(ChatPicker &picker, const QString &query);
  QString markdown() const;
  void browseQuestions(ChatPicker &picker, const QString &query, bool jump);
  void browseOutline(ChatPicker &picker);
  void copyReply(ChatPicker &picker, const QString &number,
                 bool immediately = false);
  void zoom(int delta);
  void replaceTail(qsizetype first, const QJsonArray &entries);
  void updateExecution(const QString &runId, qsizetype first,
                       const QJsonArray &records);
  bool empty() const { return Bubbles.isEmpty(); }

protected:
  void changeEvent(QEvent *event) override;

private:
  struct Passage {
    QString Text, Kind;
    int Row, Position;
  };
  QList<Passage> questions() const;
  QList<Passage> answerParts(int number) const;
  QList<Passage> outline() const;
  void goTo(const Passage &passage);
  class Bubble;
  bool viewportEvent(QEvent *event) override;
  int messageWidth() const;

  OpenLink Navigate;
  RequestExecution RequestLog;
  const AppearanceContext *Appearance;
  QToolButton *Latest = nullptr;
  int Zoom = 0;
  MakeButton Button;
  Activate Trigger;
  bool CommandsEnabled = true;
  bool ThreadControls = false;
  struct Hit {
    qsizetype Row = -1;
    int Position = -1;
    bool operator==(const Hit &) const = default;
  };
  QList<Hit> Hits;
  qsizetype Current = -1;
  void updateLatest();
  QString LastQuery;
  QVBoxLayout *Messages = nullptr;
  QList<Bubble *> Bubbles;
  bool FollowingTail = true;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H
