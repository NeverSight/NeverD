//===- SideChat.h - Independent project side conversation -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A separate transcript and analysis context that can run beside the main
/// chat.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_APP_SIDECHAT_H
#define NEVERD_TOOLS_HARNESS_APP_SIDECHAT_H
#include "project/ConversationInput.h"
#include "runtime/ResearchRuntime.h"

#include <QTimer>

namespace neverd::harness {
struct ReplyRevision;
class SideChat final : public QObject {
  Q_OBJECT
public:
  SideChat(Project project, QString id, QObject *parent = nullptr);
  bool load(QString &error);
  bool inherit(const QJsonObject &conversation, const QJsonObject &context,
               QString &error, bool rewind = false);
  bool flush(QString &error);
  void updateProject(const Project &project) { ProjectValue = project; }
  bool send(const ModelProfile &profile, QString key, QString mcp,
            QJsonArray sharedMemory, QString &error,
            const QString &mode = "queue");
  bool startNext(const ModelProfile &profile, QString key, QString mcp,
                 QJsonArray sharedMemory, QString &error,
                 const ReplyRevision *revision = nullptr);
  QJsonObject revisionSource() const { return Conversation; }
  bool commitRevision(const ModelProfile &profile, const QJsonObject &revision,
                      QString &error);
  bool compact(const ModelProfile &profile, const QString &key, QString &error,
               const QJsonObject &selection);
  QString projectId() const { return ProjectValue.Id; }
  QVariantList pendingInputs() const {
    return Conversation["pendingInputs"].toArray().toVariantList();
  }
  bool queuePaused() const { return Conversation["queuePaused"].toBool(); }
  QVariantList draftContext() const {
    return Conversation["context"].toArray().toVariantList();
  }
  bool setContext(const QJsonArray &context, QString &error);
  int stashedCursor() const { return savedDraftCursor(Conversation); }
  bool swapDraft(int cursor, QString &error);
  QString id() const { return Id; }
  QString title() const { return Title; }
  QString draft() const { return Conversation["draft"].toString(); }
  QJsonArray transcript() const { return Conversation["messages"].toArray(); }
  QJsonObject branchOrigin() const {
    return Conversation["branchOrigin"].toObject();
  }
  QVariantList messages() const;
  QVariantList inheritedMessages() const;
  QString forkedAt() const { return Conversation["forkedAt"].toString(); }
  bool running() const { return Runtime.running(); }
  bool hasExperts() const { return Runtime.hasExperts(); }
  QVariantList expertTeam() const { return Runtime.expertTeam(); }
  QVariantMap expertBatch() const { return Runtime.expertBatch(); }
  QVariantMap expertActivity() const { return Runtime.expertActivity(); }
  ResearchRuntime *chatRuntime() { return &Runtime; }
  QString runId() const { return Runtime.runId(); }
  QVariantList execution() const { return Runtime.execution(); }
  QVariantList progress() const { return Runtime.progress(); }
  QVariantMap contextUsage() const;
  ToolAccess Access = ToolAccess::Full;
  QString ToolHome, WorkerPath;
  PromptInstructions Instructions;
  RequestObjectImport ImportObject;
  RequestThreadFork ForkThread;
  bool UseMemory = true, GenerateMemory = false;
  bool AutomaticTitles = false;
  void retireEngines() { Runtime.retireEngines(); }
  bool reviewPending() const { return Runtime.reviewPending(); }
  void setDraft(const QString &text);
  void setRecoveryDraft(const QString &text);
  void cancel();
  void resumeQueue();
  bool rename(const QString &title);
  bool editMessage(const QString &id, const QString &text);
  void discardQueuedInput(const QString &id);
  bool steerQueuedInput(const Project &project, const QString &id,
                        QString &error);
  bool updateQueuedInput(const QString &id, const QString &action,
                         const QString &text);
  QString answer(const QString &messageId) const;
signals:
  void messagesChanged();
  void draftChanged();
  void titleChanged();
  void runChanged();
  void operationError(const QString &error);
  void compacted(const QString &message);
  void previewDue(const QString &run);
  void finished();
  void nextInputRequested();
  void artifactsChanged();
  void memorySource(const QJsonObject &source, const QJsonObject &reads);

private:
  bool commitDraft(const QJsonObject &updated, QString &error);
  void updateAnswer(const QString &text, const QString &status, bool append,
                    const QJsonObject &turnUsage = {});
  Project ProjectValue;
  QString Id, Title, MessageId;
  QJsonObject Conversation;
  ResearchRuntime Runtime;
  QTimer SaveTimer, StreamTimer;
  bool Dirty = false;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_APP_SIDECHAT_H
