//===- WorkspaceClient.h - Harness workspace client ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Cache workspace state and expose actions and change signals to its views.

#ifndef NEVERD_TOOLS_HARNESS_CLIENT_WORKSPACECLIENT_H
#define NEVERD_TOOLS_HARNESS_CLIENT_WORKSPACECLIENT_H

#include "HarnessProcess.h"
#include "HarnessProtocol.h"

#include <QSet>
#include <QTimer>
#include <QUrl>
#include <type_traits>

namespace neverd::harness {
class WorkspaceClient;

class SideChatClient final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString id READ id CONSTANT)
  Q_PROPERTY(QString title READ title NOTIFY titleChanged)
  Q_PROPERTY(QString draft READ draft WRITE setDraft NOTIFY draftChanged)
  Q_PROPERTY(int stashedCursor READ stashedCursor NOTIFY draftChanged)
  Q_PROPERTY(QVariantList messages READ messages NOTIFY messagesChanged)
  Q_PROPERTY(QVariantList inheritedMessages READ inheritedMessages CONSTANT)
  Q_PROPERTY(QString forkedAt READ forkedAt CONSTANT)
  Q_PROPERTY(QVariantList pendingInputs READ pendingInputs NOTIFY draftChanged)
  Q_PROPERTY(bool queuePaused READ queuePaused NOTIFY draftChanged)
  Q_PROPERTY(QVariantList draftContext READ draftContext NOTIFY draftChanged)
  Q_PROPERTY(bool running READ running NOTIFY runChanged)
  Q_PROPERTY(QVariantList progress READ progress NOTIFY runChanged)
  Q_PROPERTY(QVariantMap expertActivity READ expertActivity NOTIFY runChanged)
  Q_PROPERTY(QVariantList expertTeam READ expertTeam NOTIFY runChanged)
  Q_PROPERTY(QVariantMap expertBatch READ expertBatch NOTIFY runChanged)
  Q_PROPERTY(QVariantMap contextUsage READ contextUsage NOTIFY runChanged)

public:
  SideChatClient(WorkspaceClient &workspace, const QString &id);
  QString id() const { return Id; }
  QString forkedAt() const { return State.value("forkedAt").toString(); }
  QJsonArray messageRows() const { return State.value("messages").toArray(); }
  QVariantList inheritedMessages() const {
    return State.value("inheritedMessages").toArray().toVariantList();
  }
#define HARNESS_SIDE_PROPERTY(Type, Name, Signal)                              \
  Type Name() const { return State.value(#Name).toVariant().value<Type>(); }
#include "WorkspaceProtocol.def"
#undef HARNESS_SIDE_PROPERTY
  Q_INVOKABLE void setDraft(const QString &text);
  Q_INVOKABLE void cancel();
  Q_INVOKABLE void resumeQueue();
  Q_INVOKABLE void discardQueuedInput(const QString &id);

signals:
  void draftChanged();
  void messagesChanged();
  void titleChanged();
  void runChanged();

private:
  friend class WorkspaceClient;
  bool update(const QJsonObject &message);
  void notify();

  WorkspaceClient &Workspace;
  QString Id;
  qint64 PendingDraftId = 0;
  QJsonObject State;
  QSet<QByteArray> Changed;
};

class WorkspaceClient final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QVariantList projects READ projects NOTIFY workspaceChanged)
  Q_PROPERTY(QVariantList unavailableProjects READ unavailableProjects NOTIFY
                 workspaceChanged)
  Q_PROPERTY(
      QVariantMap activeProject READ activeProject NOTIFY workspaceChanged)
  Q_PROPERTY(QString activeId READ activeId NOTIFY workspaceChanged)
  Q_PROPERTY(
      QString selectedObjectId READ selectedObjectId NOTIFY objectChanged)
  Q_PROPERTY(
      QVariantMap selectedObject READ selectedObject NOTIFY objectChanged)
  Q_PROPERTY(QVariantList messages READ messages NOTIFY messagesChanged)
  Q_PROPERTY(QString draft READ draft NOTIFY conversationChanged)
  Q_PROPERTY(int stashedCursor READ stashedCursor NOTIFY conversationChanged)
  Q_PROPERTY(QVariantList files READ files NOTIFY filesChanged)
  Q_PROPERTY(QVariantList memory READ memory NOTIFY objectChanged)
  Q_PROPERTY(QVariantList sharedMemory READ sharedMemory NOTIFY objectChanged)
  Q_PROPERTY(QString dataDirectory READ dataDirectory CONSTANT)
  Q_PROPERTY(int chatNameLimit READ chatNameLimit CONSTANT)
  Q_PROPERTY(QString guiPath READ guiPath NOTIFY settingsChanged)
  Q_PROPERTY(QString additionalInstructions READ additionalInstructions NOTIFY
                 settingsChanged)
  Q_PROPERTY(bool sharing READ sharing NOTIFY settingsChanged)
  Q_PROPERTY(bool useMemory READ useMemory NOTIFY settingsChanged)
  Q_PROPERTY(bool generateMemory READ generateMemory NOTIFY settingsChanged)
  Q_PROPERTY(QString memoryStatus READ memoryStatus NOTIFY memoryChanged)
  Q_PROPERTY(bool memoryWorking READ memoryWorking NOTIFY memoryChanged)
  Q_PROPERTY(QVariantList projectMemory READ projectMemory NOTIFY objectChanged)
  Q_PROPERTY(bool lightTheme READ lightTheme NOTIFY settingsChanged)
  Q_PROPERTY(QString toolAccess READ toolAccess NOTIFY settingsChanged)
  Q_PROPERTY(bool autoAddAnalysisObjects READ autoAddAnalysisObjects NOTIFY
                 settingsChanged)
  Q_PROPERTY(QVariantList analysisObjectApprovals READ analysisObjectApprovals
                 NOTIFY analysisObjectApprovalsChanged)
  Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
  Q_PROPERTY(QString previewTitle READ previewTitle NOTIFY previewChanged)
  Q_PROPERTY(QString previewPath READ previewPath NOTIFY previewChanged)
  Q_PROPERTY(QString previewText READ previewText NOTIFY previewChanged)
  Q_PROPERTY(
      QVariantMap modelSettings READ modelSettings NOTIFY settingsChanged)
  Q_PROPERTY(
      QVariantMap sessionModel READ sessionModel NOTIFY sessionModelChanged)
  Q_PROPERTY(QVariantMap sideSessionModel READ sideSessionModel NOTIFY
                 sessionModelChanged)
  Q_PROPERTY(QVariantMap expertLimits READ expertLimits NOTIFY settingsChanged)
  Q_PROPERTY(QString mcpPath READ mcpPath NOTIFY settingsChanged)
  Q_PROPERTY(bool modelConfigured READ modelConfigured NOTIFY settingsChanged)
  Q_PROPERTY(bool credentialBusy READ credentialBusy NOTIFY credentialChanged)
  Q_PROPERTY(QVariantMap savedSubscriptions READ savedSubscriptions NOTIFY
                 settingsChanged)
  Q_PROPERTY(
      QVariantMap savedApiSettings READ savedApiSettings NOTIFY settingsChanged)
  Q_PROPERTY(QVariantMap subscriptionLogin READ subscriptionLogin NOTIFY
                 subscriptionLoginChanged)
  Q_PROPERTY(
      QString credentialStatus READ credentialStatus NOTIFY credentialChanged)
  Q_PROPERTY(bool running READ running NOTIFY runChanged)
  Q_PROPERTY(QVariantList progress READ progress NOTIFY runChanged)
  Q_PROPERTY(QVariantMap expertActivity READ expertActivity NOTIFY runChanged)
  Q_PROPERTY(QVariantList expertTeam READ expertTeam NOTIFY workspaceChanged)
  Q_PROPERTY(QVariantMap expertBatch READ expertBatch NOTIFY workspaceChanged)
  Q_PROPERTY(QVariantMap contextUsage READ contextUsage NOTIFY runChanged)
  Q_PROPERTY(neverd::harness::SideChatClient *sideChat READ sideChat NOTIFY
                 sideChatChanged)
  Q_PROPERTY(QVariantList sideChats READ sideChats NOTIFY sideChatsChanged)
  Q_PROPERTY(QVariantMap goal READ goal NOTIFY goalChanged)
  Q_PROPERTY(
      QVariantList pendingInputs READ pendingInputs NOTIFY conversationChanged)
  Q_PROPERTY(bool queuePaused READ queuePaused NOTIFY conversationChanged)
  Q_PROPERTY(QVariantMap evidence READ evidence NOTIFY evidenceChanged)
  Q_PROPERTY(bool evidenceBusy READ evidenceBusy NOTIFY evidenceChanged)
  Q_PROPERTY(bool reviewBusy READ reviewBusy NOTIFY reviewChanged)
  Q_PROPERTY(QVariantList changes READ changes NOTIFY reviewChanged)
  Q_PROPERTY(
      QVariantMap functionModes READ functionModes NOTIFY functionModesChanged)
  Q_PROPERTY(
      QVariantList draftContext READ draftContext NOTIFY conversationChanged)
  Q_PROPERTY(
      QString connectionStatus READ connectionStatus NOTIFY connectionChanged)
  Q_PROPERTY(
      bool testingConnection READ testingConnection NOTIFY connectionChanged)

public:
  explicit WorkspaceClient(const QString &directory, QObject *parent = nullptr);
  bool initialize(const QString &project, QString &error,
                  bool automaticTitles = false);
  bool connected() const { return Ready; }
  bool supportsRelatedChats() const { return RelatedChats; }
  bool supportsPassageThreads() const { return PassageThreads; }
  void captureDiagnostics();
  QString dataDirectory() const { return Directory; }
  int chatNameLimit() const;
  SideChatClient *sideChat() const { return Side; }
  QJsonArray messageRows() const { return State.value("messages").toArray(); }
  Q_INVOKABLE bool prepareClose();
  /// Ask the CLI to write later messages in interface \p language.
  void setLanguage(const QString &language);
  Q_INVOKABLE QString pathFromUrl(const QString &url) const;
  Q_INVOKABLE QString fileLinkPath(const QString &link) const;
  Q_INVOKABLE bool revealFileLink(const QString &link, const QString &expected);
  Q_INVOKABLE QString shortcutText(const QString &sequence) const;
#define HARNESS_PROPERTY(Type, Name, Signal)                                   \
  Type Name() const { return State.value(#Name).toVariant().value<Type>(); }
#include "WorkspaceProtocol.def"
#undef HARNESS_PROPERTY
  Q_INVOKABLE void reloadCredential();
  Q_INVOKABLE void beginSubscriptionLogin(const QString &provider);
  Q_INVOKABLE void openSubscriptionLogin();
  Q_INVOKABLE void cancelSubscriptionLogin();
  Q_INVOKABLE bool signOutSubscription(const QString &provider);
  Q_INVOKABLE bool armExpertCheck(bool side, const QVariantMap &settings);
  Q_INVOKABLE bool startExpert(bool side, const QVariantMap &settings);
  Q_INVOKABLE bool askExpert(bool side, const QVariantMap &settings);
  Q_INVOKABLE bool steerExpert(bool side, const QString &name,
                               const QString &job, const QString &text);
  Q_INVOKABLE QString expertAnswer(bool side, const QString &name,
                                   const QString &job);
  Q_INVOKABLE QVariantMap previewBatch(const QString &manifest);
  Q_INVOKABLE bool startBatch(bool side, const QVariantMap &settings);
  Q_INVOKABLE bool cancelExpert(bool side, const QString &name,
                                const QString &job);
  // Closing the sidebar also dismisses navigation events still in transit.
  Q_INVOKABLE void dismissPendingViews() {
    ShowEvidence = false;
    ShowChat = false;
  }
  Q_INVOKABLE QVariantMap researchPlan(bool side = false);
  Q_INVOKABLE bool applyChange(const QString &id, bool undo = false);
  Q_INVOKABLE void dismissChange(const QString &id);
  Q_INVOKABLE void refreshResearch();
  Q_INVOKABLE bool createProject(const QString &name, const QString &directory);
  Q_INVOKABLE bool openProject(const QString &directory);
  Q_INVOKABLE bool removeProject(const QString &directory,
                                 bool deleteRecords = false);
  Q_INVOKABLE bool selectProject(const QString &id);
  Q_INVOKABLE bool exportSession(const QString &projectId,
                                 const QString &sessionId,
                                 const QString &sideChatId,
                                 const QUrl &destination);
  QString sessionMarkdown(const QString &projectId, const QString &sessionId,
                          const QString &sideChatId);
  Q_INVOKABLE bool exportCurrentSession(const QString &fileName, bool side);
  /// Export a named chat from a typed path without replacing an existing file.
  bool exportToPath(const QVariantMap &project, const QString &sessionId,
                    const QString &sideId, const QString &fileName);
  Q_INVOKABLE bool renameSession(const QString &projectId,
                                 const QString &sessionId,
                                 const QString &sideChatId,
                                 const QString &name);
  Q_INVOKABLE bool swapDraft(bool side, int cursor);
  Q_INVOKABLE bool setSessionPinned(const QString &projectId, const QString &id,
                                    bool pinned);
  Q_INVOKABLE bool archiveSession(const QString &projectId, const QString &id);
  Q_INVOKABLE bool restoreSession(const QString &projectId, const QString &id);
  Q_INVOKABLE bool deleteSession(const QString &projectId, const QString &id);
  Q_INVOKABLE bool createSession(const QString &projectId);
  Q_INVOKABLE bool selectSession(const QString &projectId, const QString &id);
  Q_INVOKABLE void selectObject(const QString &id);
  Q_INVOKABLE void addObject(const QString &path);
  Q_INVOKABLE bool resolveAnalysisObjectApproval(const QString &id, bool allow);
  Q_INVOKABLE bool rememberAnalysisObjectApproval(const QString &id,
                                                  bool allow);
  Q_INVOKABLE void relocateObject(const QString &projectId,
                                  const QString &objectId, const QString &path);
  Q_INVOKABLE void readFunctionModes(const QString &projectId,
                                     const QString &objectId);
  Q_INVOKABLE void applyFunctionModes(const QString &projectId,
                                      const QString &objectId,
                                      const QString &text);
  Q_INVOKABLE void setDraft(const QString &text);
  Q_INVOKABLE bool saveRequest(const QString &objectId);
  Q_INVOKABLE void refreshFiles();
  Q_INVOKABLE void toggleDirectory(const QString &path);
  Q_INVOKABLE void previewFile(const QString &path);
  Q_INVOKABLE void openTextLink(const QString &link);
  Q_INVOKABLE void closePreview();
  Q_INVOKABLE void showProjectFolder();
  Q_INVOKABLE bool updateSettings(bool sharing, bool lightTheme,
                                  const QString &guiPath);
  Q_INVOKABLE QVariantMap manageTools(const QStringList &args);
  Q_INVOKABLE bool updateToolAccess(const QString &mode);
  Q_INVOKABLE bool previewPeerReport(const QString &projectId,
                                     const QString &sessionId,
                                     const QString &peer,
                                     const QString &report);
  Q_INVOKABLE bool collaboration(const QString &projectId,
                                 const QString &sessionId,
                                 const QVariantMap &request);
  Q_INVOKABLE bool updateCoordination(const QString &projectId,
                                      const QString &sessionId,
                                      const QString &mode,
                                      const QString &topic);
  Q_INVOKABLE bool updateAdditionalInstructions(const QString &text);
  Q_INVOKABLE bool updateSessionModel(const QVariantMap &changes);
  Q_INVOKABLE QVariantMap promptSettings();
  Q_INVOKABLE QVariantMap promptSettingsFor(const QVariantMap &target);
  Q_INVOKABLE bool updatePromptSettings(const QVariantMap &changes);
  Q_INVOKABLE bool updateProjectWorkspaceSettings(bool sharing, bool lightTheme,
                                                  const QString &guiPath,
                                                  bool autoAddObjects,
                                                  const QString &projectId,
                                                  const QString &mode);
  Q_INVOKABLE bool updateWorkspaceSettings(bool sharing, bool lightTheme,
                                           const QString &guiPath,
                                           bool autoAddObjects);
  Q_INVOKABLE void openEvidenceInGui(const QString &id, int choice = -1);
  Q_INVOKABLE void proposeRename(const QString &id, const QString &name);
  Q_INVOKABLE bool reviewInGui(const QString &id);
  Q_INVOKABLE void openInGui(const QString &objectId);
  Q_INVOKABLE bool addMemory(const QString &objectId, const QString &text);
  Q_INVOKABLE bool transferMemory(const QString &projectId,
                                  const QString &objectId, const QString &path,
                                  bool importing);
  Q_INVOKABLE void refreshMemory();
  Q_INVOKABLE bool updateMemorySettings(bool use, bool generate);
  Q_INVOKABLE bool editMemory(const QString &objectId, const QString &id,
                              const QString &text);
  Q_INVOKABLE bool forgetMemory(const QString &objectId, const QString &id);
  Q_INVOKABLE void organizeMemory(bool retryFailures = true);
  Q_INVOKABLE bool updateModelSettings(const QVariantMap &settings,
                                       const QString &key, bool clearKey,
                                       const QString &mcpPath);
  Q_INVOKABLE bool configureAdvisor(const QString &server, const QString &model,
                                    bool automatic);
  Q_INVOKABLE bool configureAdvisorOptions(const QString &server,
                                           const QString &model, bool automatic,
                                           bool effort);
  Q_INVOKABLE void askAdvisor(const QString &requestId, const QString &server,
                              const QString &model, const QString &text);
  Q_INVOKABLE void cancelAdvisor(const QString &requestId);
  Q_INVOKABLE void testConnection(const QVariantMap &settings,
                                  const QString &key, bool clearKey);
  Q_INVOKABLE void cancelConnectionTest();
  Q_INVOKABLE QVariantMap modelDefaults(const QString &model,
                                        const QUrl &server, int serverContext,
                                        int serverOutput) const;
  Q_INVOKABLE void requestModelContext(int requestId,
                                       const QVariantMap &settings,
                                       const QString &key, bool clearKey);
  Q_INVOKABLE void cancelModelContext();
  Q_INVOKABLE void requestModelList(int requestId, const QVariantMap &settings,
                                    const QString &key, bool clearKey);
  Q_INVOKABLE void cancelModelList();
  Q_INVOKABLE bool sendRequest(const QString &objectId);
  Q_INVOKABLE bool compactSession(bool side);
  Q_INVOKABLE bool compactSelected(bool side, const QVariantMap &selection);
  Q_INVOKABLE bool setContextProtection(bool side,
                                        const QVariantMap &selection);
  Q_INVOKABLE QVariantMap usageReport(bool side, const QVariantMap &tariff);
  Q_INVOKABLE bool manageCompaction(bool side, const QString &runId,
                                    const QString &action);
  Q_INVOKABLE bool regenerateAnswer(const QString &answerId, bool side);
  Q_INVOKABLE bool editAndResend(const QString &questionId, const QString &text,
                                 bool side);
  Q_INVOKABLE bool selectReplyVersion(const QString &answerId, int index,
                                      bool side);
  Q_INVOKABLE bool editMessage(const QString &id, const QString &text,
                               bool side);
  Q_INVOKABLE bool submitRequest(const QString &objectId, const QString &mode);
  Q_INVOKABLE void discardQueuedInput(const QString &id);
  Q_INVOKABLE bool resumeInputQueue();
  /// Post an editor submission without waiting for the CLI. A nonzero
  /// ticket settles after the corresponding state update, even on rejection.
  Q_INVOKABLE qint64 postInput(const QString &objectId, const QString &runId,
                               bool side);
  Q_INVOKABLE bool steerDraft(const QString &objectId, const QString &runId,
                              bool side);
  Q_INVOKABLE bool steerQueuedInput(const QString &id, const QString &runId,
                                    bool side);
  Q_INVOKABLE bool updateQueuedInput(const QString &id, const QString &action,
                                     const QString &text, bool side);
  Q_INVOKABLE QVariantList execution(const QString &runId);
  Q_INVOKABLE bool openEvidence(const QString &id, qint64 offset = 0);
  Q_INVOKABLE void inspectObject(const QString &objectId, const QString &query,
                                 const QString &representation);
  Q_INVOKABLE void attachObjectReference(const QString &objectId,
                                         const QString &query,
                                         bool side = false);
  Q_INVOKABLE void attachSelection(const QString &text, const QString &title,
                                   bool side = false);
  Q_INVOKABLE void attachAnchoredPassage(const QVariantMap &anchor,
                                         const QString &title, bool side);
  Q_INVOKABLE QVariantList relatedChats();
  Q_INVOKABLE QVariantMap passageThread(const QVariantMap &request);
  Q_INVOKABLE void attachPassage(const QString &text, const QString &title,
                                 bool side, const QString &messageId,
                                 int start);
  Q_INVOKABLE void attachEvidence(const QString &id, bool side = false);
  Q_INVOKABLE void attachPreview(bool side = false);
  Q_INVOKABLE bool attachImage(const QString &projectId,
                               const QString &sessionId, bool side,
                               const QString &title, const QString &png);
  Q_INVOKABLE void removeContext(int index, bool side = false);
  Q_INVOKABLE void createSideChatFromSelection(const QString &text);
  Q_INVOKABLE void cancelRun();
  Q_INVOKABLE bool createSideChat();
  Q_INVOKABLE QVariantMap previewNextContext(bool side);
  Q_INVOKABLE QVariantMap previewPublicDraft(bool side);
  Q_INVOKABLE bool createPublicDraft(bool side, const QVariantMap &selection);
  Q_INVOKABLE QVariantMap previewBranch(const QString &id, bool side);
  Q_INVOKABLE QVariantMap previewThread(const QString &id, bool side);
  Q_INVOKABLE bool forkThread(const QString &id, bool side,
                              const QString &revision);
  Q_INVOKABLE bool prepareReplyRecovery(const QString &id, bool side,
                                        bool repair);
  Q_INVOKABLE bool rewindSession(const QString &id, bool side,
                                 const QString &revision);
  Q_INVOKABLE bool branchFromMessage(const QString &id, bool side,
                                     const QString &revision);
  Q_INVOKABLE bool selectSideChat(const QString &id);
  Q_INVOKABLE bool sendSideRequest();
  Q_INVOKABLE bool submitSideRequest(const QString &mode);
  Q_INVOKABLE void quoteSideAnswer(const QString &messageId);
  Q_INVOKABLE bool startGoal(const QString &objective, qint64 tokenBudget,
                             int roundLimit);
  Q_INVOKABLE bool updateGoal(const QString &objective, qint64 tokenBudget,
                              int roundLimit);
  Q_INVOKABLE bool resumeGoal();
  Q_INVOKABLE void pauseGoal();

signals:
  void inputSettled(qint64 ticket, bool accepted);
  void workspaceChanged();
  void objectChanged();
  void messagesChanged();
  void conversationChanged();
  void filesChanged();
  void settingsChanged();
  void sessionModelChanged();
  void analysisObjectApprovalsChanged();
  void memoryChanged();
  void busyChanged();
  void previewChanged();
  void credentialChanged();
  void subscriptionLoginChanged();
  void runChanged();
  void sideChatsChanged();
  void goalChanged();
  void evidenceChanged();
  void reviewChanged();
  void functionModesChanged();
  void connectionChanged();
  void sideChatChanged();
  void operationError(const QString &message);
  void notice(const QString &message);
  void modelSettingsSaved();
  void gatewayTested(int requestId, const QVariantMap &result);
  void backupEncryptionFinished(int requestId, const QVariantMap &result);
  void modelContextResolved(int requestId, int tokens, const QString &error,
                            const QVariantMap &capabilities);
  void passageUpdated(const QVariantMap &thread);
  void advisorResolved(const QString &requestId, const QString &answer,
                       const QString &error);
  void modelListResolved(int requestId, const QVariantList &models,
                         const QString &error);
  void evidenceOpened(const QString &id, const QString &title);
  void sideChatOpened();

private:
  friend class SideChatClient;
  template <typename T> T call(const QString &name, const QJsonArray &args) {
    const auto result = request(name, args);
    if constexpr (!std::is_void_v<T>)
      return result.toVariant().value<T>();
  }
  QJsonValue request(const QString &name, const QJsonArray &args,
                     const QString &sideId = {});
  bool waitFor(const bool &completed);
  void receive(const QJsonObject &message);
  void fail(const QString &error);
  void notify();

  QString Directory, TransportError;
  HarnessProcess Process;
  QTimer NotifyTimer;
  QJsonObject State;
  QSet<QByteArray> Changed;
  QList<QJsonObject> Events;
  SideChatClient *Side = nullptr;
  QJsonValue Reply;
  QSet<qint64> Posted;
  qint64 RequestId = 0;
  qint64 PendingDraftId = 0;
  bool Ready = false;
  bool RelatedChats = false;
  bool PassageThreads = false;
  bool Initialized = false;
  bool ReplyReceived = false;
  bool ShowEvidence = true, ShowChat = true;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_CLIENT_WORKSPACECLIENT_H
