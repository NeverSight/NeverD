//===- ChatTranscript.h - Floating Harness messages -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H

#include <QCoreApplication>
#include <QFont>
#include <QList>
#include <QScrollArea>
#include <functional>

class QJsonArray;
class QToolButton;
class QUrl;
class QVBoxLayout;

namespace neverd::gui::pluginui {

/// The outline of a user message, which the panel's style sheet draws in the
/// workbench's border color (an outline the high contrast themes need).
inline constexpr int BubbleBorderWidth = 1;

class ChatTranscript final : public QScrollArea {
  Q_DECLARE_TR_FUNCTIONS(neverd::gui::pluginui::ChatTranscript)

public:
  using OpenLink = std::function<void(const QUrl &)>;
  using RequestExecution = std::function<void(const QString &)>;
  using CodeFont = std::function<QFont()>;
  enum class Tool { Copy, Edit, Reuse, Quote };
  using MakeButton = std::function<QToolButton *(Tool, QWidget *)>;
  using Activate = std::function<void(Tool, const QString &, const QString &)>;

  ChatTranscript(OpenLink openLink, RequestExecution requestExecution,
                 CodeFont codeFont, MakeButton makeButton, Activate activate,
                 QWidget *parent);
  void setCommandsEnabled(bool enabled);
  bool findText(const QString &query, bool previous = false);
  void scrollToTail();
  QString markdown() const;
  void replaceTail(qsizetype first, const QJsonArray &entries);
  void updateExecution(const QString &runId, qsizetype first,
                       const QJsonArray &records);
  bool empty() const { return Bubbles.isEmpty(); }

protected:
  void changeEvent(QEvent *event) override;

private:
  class Bubble;
  bool viewportEvent(QEvent *event) override;
  int messageWidth() const;

  OpenLink Navigate;
  RequestExecution RequestLog;
  CodeFont Code;
  MakeButton Button;
  Activate Trigger;
  bool CommandsEnabled = true;
  qsizetype Match = -1;
  QString LastQuery;
  QVBoxLayout *Messages = nullptr;
  QList<Bubble *> Bubbles;
  bool FollowingTail = true;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATTRANSCRIPT_H
