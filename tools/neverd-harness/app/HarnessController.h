//===- HarnessController.h - Harness desktop application state --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Own the CLI workspace state, project storage and project-bound actions.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_HARNESSCONTROLLER_H
#define NEVERD_TOOLS_HARNESS_APP_HARNESSCONTROLLER_H

#include "SideChat.h"
#include "models/SubscriptionAuth.h"
#include "project/ConversationInput.h"
#include "project/EvidenceStore.h"
#include "project/GoalState.h"
#include "project/ProjectStore.h"
#include "runtime/MemoryLearner.h"
#include "runtime/ResearchRuntime.h"

#include <QDeadlineTimer>
#include <QHash>
#include <QJsonObject>
#include <QLockFile>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <memory>
#include <optional>
#include <vector>

namespace neverd::harness {
class ProjectWork;
struct ReplyRevision;
class Collaboration;
struct WorkbenchConversation;
class ModelMetadataLookup;
class GatewayProbe;
enum class ShutdownStatus { Ready, Pending, Failed };

class HarnessController final : public QObject {
  Q_OBJECT

public:
  explicit HarnessController(QString directory, QObject *parent = nullptr,
                             QNetworkAccessManager *loginNetwork = nullptr);
  bool initialize(QString &error);
  // The terminal login command must not open projects or load their keys.
  bool initializeModelOnly(QString &error);
  // Managing the workbench's own sessions doesn't require a model or
  // authorization to access the live analysis.
  bool openWorkbenchChats(const WorkbenchConversation &conversation,
                          QString &error);
  enum class ChatScope { Current, Archived, Related };
  QJsonObject chatList(const WorkbenchConversation *preview, ChatScope scope,
                       QString &error) const;
  QVariantList relatedChats();
  QJsonObject workbenchUsage(const WorkbenchConversation *preview,
                             const QString &id, QString &error) const;
  QJsonObject workbenchEvidence(const WorkbenchConversation *preview,
                                const QString &id, bool includePage) const;
  QJsonObject workbenchPromptSettings(const WorkbenchConversation *preview,
                                      const QString &active,
                                      const QString &target,
                                      QString &error) const;
  bool updateWorkbenchPromptSettings(const QString &target,
                                     const QJsonObject &before,
                                     const QJsonObject &layers, QString &error);
  QJsonObject workbenchDraft(const WorkbenchConversation *preview) const;
  QJsonObject workbenchGoal(const WorkbenchConversation *preview,
                            QString &error) const;
  void addWorkbenchGoalStatus(QJsonObject &state) const;
  QJsonObject workbenchAdvisor(QString &server, QString &error) const;
  bool storeWorkbenchDraft(const QString &text, int cursor);
  bool activateWorkbenchChat(QString &error);
  bool copyWorkbenchChat(qsizetype row, bool rewind);
  bool deleteWorkbenchChats(const QStringList &ids, bool clear);
  bool initializeWorkbench(const WorkbenchConversation &conversation,
                           const QString &attachment, QString &error);
  void addWorkbenchModels(QJsonObject &result,
                          const WorkbenchConversation *preview,
                          bool readSettings = false) const;
  void requestWorkbenchModelList(const WorkbenchConversation *preview,
                                 const QString &id, int requestId);
  QJsonArray workbenchModelChoices() const;
  bool updateWorkbenchModel(const WorkbenchConversation *preview,
                            const QString &id, const QJsonObject &overrides,
                            QString &error);
  bool reloadWorkbenchModel(QString &error);
  bool setWorkbenchEffort(const QString &level, QString &error);
  bool submitWorkbenchInput(const QString &text, const QString &selection,
                            const QString &title, const QString &mode,
                            const QJsonArray &uploads = {},
                            const QJsonArray &quotes = {});
  bool flush(QString &error);
  ShutdownStatus prepareShutdown();
  bool prepareClose();
  QVariantList projects() const;
  QVariantList unavailableProjects() const;
  QVariantMap activeProject() const;
  QString activeId() const { return ActiveId; }
  QString selectedObjectId() const { return SelectedObjectId; }
  QVariantMap selectedObject() const;
  QVariantList messages() const;
  int stashedCursor() const { return savedDraftCursor(activeConversation()); }
  bool swapDraft(bool side, int cursor);
  QString draft() const {
    return activeConversation().value("draft").toString();
  }
  QVariantList files() const { return Files; }
  QVariantList memory() const { return Memory; }
  QVariantList sharedMemory() const { return SharedMemory; }
  QString dataDirectory() const { return DataDirectory; }
  QString guiPath() const { return GuiPath; }
  QString additionalInstructions() const { return GlobalPrompt.Text; }
  QVariantMap promptSettings();
  QVariantMap promptSettingsFor(const QVariantMap &target);
  bool updatePromptSettings(const QVariantMap &changes);
  bool sharing() const { return Sharing; }
  bool useMemory() const { return UseMemory; }
  bool generateMemory() const { return GenerateMemory; }
  QString memoryStatus() const { return MemoryStatus; }
  bool memoryWorking() const { return Learner.running(); }
  QVariantList projectMemory() const { return ProjectMemory; }
  bool lightTheme() const { return LightTheme; }
  QString toolAccess() const;
  bool updateToolAccess(const QString &mode);
  bool previewPeerReport(const QString &projectId, const QString &sessionId,
                         const QString &peer, const QString &report);
  bool collaboration(const QString &projectId, const QString &sessionId,
                     const QVariantMap &request);
  bool updateCoordination(const QString &projectId, const QString &sessionId,
                          const QString &mode, const QString &topic);
  bool updateAdditionalInstructions(const QString &text);
  bool autoAddAnalysisObjects() const { return AutoAddAnalysisObjects; }
  QVariantList analysisObjectApprovals() const;
  bool busy() const { return PendingImports != 0; }
  QString previewTitle() const { return PreviewTitle; }
  QString previewPath() const { return PreviewPath; }
  QString previewText() const { return PreviewText; }
  QVariantMap modelSettings() const;
  QVariantMap sessionModel() const;
  QVariantMap sideSessionModel() const;
  bool updateSessionModel(const QVariantMap &changes);
  QString mcpPath() const { return McpPath; }
  bool modelConfigured() const { return !Profile.Model.isEmpty(); }
  bool credentialBusy() const { return CredentialJobs != 0; }
  QString credentialStatus() const;
  void reloadCredential();
  QVariantMap subscriptionLogin() const;
  QVariantMap savedSubscriptions() const;
  QVariantMap savedApiSettings() const;
  void beginSubscriptionLogin(const QString &provider);
  void openSubscriptionLogin();
  void cancelSubscriptionLogin();
  bool signOutSubscription(const QString &provider);
  bool running() const;
  QVariantList progress() const;
  QVariantList expertTeam() const;
  QVariantMap expertBatch() const;
  QVariantMap previewBatch(const QString &manifest);
  bool startBatch(bool side, const QVariantMap &settings);
  bool startSupervisedBatch(const QVariantMap &settings,
                            SeriesChannel &channel);
  QJsonObject rollbackBatch(const QString &manifest, const QString &expected,
                            QString &error) const;
  QVariantMap expertActivity() const;
  QVariantMap expertLimits() const;
  bool hasExperts() const;
  bool armExpertCheck(bool side, const QVariantMap &settings);
  bool startExpert(bool side, const QVariantMap &settings);
  bool askExpert(bool side, const QVariantMap &settings);
  bool steerExpert(bool side, const QString &name, const QString &job,
                   const QString &text);
  QJsonObject expertReceipt(const QString &name) const;
  QString expertAnswer(bool side, const QString &name, const QString &job);
  bool cancelExpert(bool side, const QString &name, const QString &job);
  QVariantMap contextUsage() const;
  SideChat *sideChat() const;
  QVariantList sideChats() const;
  QVariantMap goal() const;
  QVariantList pendingInputs() const {
    return activeConversation()["pendingInputs"].toArray().toVariantList();
  }
  bool queuePaused() const {
    return activeConversation()["queuePaused"].toBool();
  }
  QVariantMap evidence() const { return Evidence.toVariantMap(); }
  bool evidenceBusy() const { return InspectionJobs.contains(ActiveId); }
  bool reviewBusy() const { return WritingProjects.contains(ActiveId); }
  /// The ARM/Thumb function modes of the object last asked about, as its
  /// sheet shows them: {"projectId", "objectId", "name", "state", "text",
  /// "error", "decoded", "more"}.
  QVariantMap functionModes() const { return FunctionModes.toVariantMap(); }
  QVariantList changes();
  QVariantMap researchPlan(bool side = false);
  bool applyChange(const QString &id, bool undo = false);
  void dismissChange(const QString &id);
  void refreshResearch();
  QVariantList draftContext() const {
    return activeConversation()["context"].toArray().toVariantList();
  }
  QString connectionStatus() const { return ConnectionStatus; }
  bool testingConnection() const { return TestClient != nullptr; }

  bool createProject(const QString &name, const QString &directory);
  bool openProject(const QString &directory);
  bool removeProject(const QString &directory, bool deleteRecords = false);
  bool selectProject(const QString &id);
  QString sessionMarkdown(const QString &projectId, const QString &sessionId,
                          const QString &sideChatId);
  bool renameSession(const QString &projectId, const QString &sessionId,
                     const QString &sideChatId, const QString &name);
  bool setSessionPinned(const QString &projectId, const QString &id,
                        bool pinned);
  bool archiveSession(const QString &projectId, const QString &id);
  bool restoreSession(const QString &projectId, const QString &id);
  bool deleteSession(const QString &projectId, const QString &id);
  bool createSession(const QString &projectId);
  bool selectSession(const QString &projectId, const QString &id);
  void selectObject(const QString &id);
  void addObject(const QString &path);
  bool resolveAnalysisObjectApproval(const QString &id, bool allow);
  bool rememberAnalysisObjectApproval(const QString &id, bool allow);
  void relocateObject(const QString &projectId, const QString &objectId,
                      const QString &path);
  /// Reads the function modes NeverD loads the object with.
  void readFunctionModes(const QString &projectId, const QString &objectId);
  /// Saves the modes \p text asserts as part of how NeverD loads the object.
  void applyFunctionModes(const QString &projectId, const QString &objectId,
                          const QString &text);
  void setDraft(const QString &text);
  bool saveRequest(const QString &objectId);
  void refreshFiles();
  void toggleDirectory(const QString &path);
  void previewFile(const QString &path);
  void openTextLink(const QString &link);
  void closePreview();
  void showProjectFolder();
  bool updateSettings(bool sharing, bool lightTheme, const QString &guiPath);
  QVariantMap manageTools(const QStringList &args);
  bool updateProjectWorkspaceSettings(bool sharing, bool lightTheme,
                                      const QString &guiPath,
                                      bool autoAddObjects,
                                      const QString &projectId,
                                      const QString &mode);
  bool updateWorkspaceSettings(bool sharing, bool lightTheme,
                               const QString &guiPath, bool autoAddObjects);
  void enableInteractiveObjectApprovals() { InteractiveObjectApprovals = true; }
  void enableAutomaticTitles() { AutomaticTitles = true; }
  void openEvidenceInGui(const QString &id, int choice = -1);
  static QString historicalEvidence();
  void proposeRename(const QString &id, const QString &name);
  bool reviewInGui(const QString &id);
  void openInGui(const QString &objectId);
  bool addMemory(const QString &objectId, const QString &text);
  bool transferMemory(const QString &projectId, const QString &objectId,
                      const QString &path, bool importing);
  void refreshMemory();
  bool updateMemorySettings(bool use, bool generate);
  bool editMemory(const QString &objectId, const QString &id,
                  const QString &text);
  bool forgetMemory(const QString &objectId, const QString &id);
  void organizeMemory(bool retryFailures = true);
  bool updateModelSettings(const QVariantMap &settings, const QString &key,
                           bool clearKey, const QString &mcpPath);
  bool configureAdvisor(const QString &server, const QString &model,
                        bool automatic);
  bool configureAdvisorOptions(const QString &server, const QString &model,
                               bool automatic, bool effort);
  void askAdvisor(const QString &requestId, const QString &server,
                  const QString &model, const QString &text);
  QVariantMap workbenchPassage(const WorkbenchConversation &preview,
                               const QVariantMap &request) const;
  void cancelAdvisor(const QString &requestId);
  void testConnection(const QVariantMap &settings, const QString &key,
                      bool clearKey);
  void cancelConnectionTest();
  void requestModelContext(int requestId, const QVariantMap &settings,
                           const QString &key, bool clearKey);
  void cancelModelContext();
  void requestModelList(int requestId, const QVariantMap &settings,
                        const QString &key, bool clearKey);
  void cancelModelList();
  void cancelModelLookup();
  bool sendRequest(const QString &objectId);
  bool compactSession(bool side);
  bool compactSelected(bool side, const QVariantMap &selection);
  bool setContextProtection(bool side, const QVariantMap &selection);
  QVariantMap usageReport(bool side, const QVariantMap &tariff);
  bool manageCompaction(bool side, const QString &runId, const QString &action);
  bool regenerateAnswer(const QString &answerId, bool side);
  bool editAndResend(const QString &questionId, const QString &text, bool side);
  bool selectReplyVersion(const QString &answerId, int index, bool side);
  bool editMessage(const QString &id, const QString &text, bool side);
  void setHeadlessOutputSchema(std::shared_ptr<const AnswerSchema> schema) {
    HeadlessOutputSchema = std::move(schema);
  }
  bool submitRequest(const QString &objectId, const QString &mode,
                     bool verbatim = false);
  void disableHeadlessAnalysisRole() { UseAnalysisRole = false; }
  void setEagerHeadlessTools(bool enabled) { EagerTools = enabled; }
  void setHeadlessReviewAllGaps(bool enabled) { ReviewAllGaps = enabled; }
  void discardQueuedInput(const QString &id);
  bool steerDraft(const QString &objectId, const QString &runId, bool side);
  bool steerQueuedInput(const QString &id, const QString &runId, bool side);
  bool updateQueuedInput(const QString &id, const QString &action,
                         const QString &text, bool side);
  bool resumeInputQueue();
  QVariantList execution(const QString &runId);
  bool openEvidence(const QString &id, qint64 offset = 0);
  void inspectObject(const QString &objectId, const QString &query,
                     const QString &representation);
  void attachObjectReference(const QString &objectId, const QString &query,
                             bool side = false);
  void attachSelection(const QString &text, const QString &title,
                       bool side = false);
  void attachAnchoredPassage(const QVariantMap &anchor, const QString &title,
                             bool side);
  QVariantMap passageThread(const QVariantMap &request);
  void attachPassage(const QString &text, const QString &title, bool side,
                     const QString &messageId, int start);
  void attachEvidence(const QString &id, bool side = false);
  void attachPreview(bool side = false);
  bool attachImage(const QString &projectId, const QString &sessionId,
                   bool side, const QString &title, const QString &png);
  void removeContext(int index, bool side = false);
  void createSideChatFromSelection(const QString &text);
  void cancelRun();
  bool createSideChat();
  QVariantMap previewNextContext(bool side);
  QVariantMap previewPublicDraft(bool side);
  bool createPublicDraft(bool side, const QVariantMap &selection);
  QVariantMap previewBranch(const QString &id, bool side);
  QVariantMap previewThread(const QString &id, bool side);
  bool forkThread(const QString &id, bool side, const QString &revision);
  bool prepareReplyRecovery(const QString &id, bool side, bool repair);
  bool rewindSession(const QString &id, bool side, const QString &revision);
  bool branchFromMessage(const QString &id, bool side, const QString &revision);
  bool selectSideChat(const QString &id);
  bool sendSideRequest();
  bool submitSideRequest(const QString &mode);
  void quoteSideAnswer(const QString &messageId);
  bool startGoal(const QString &objective, qint64 tokenBudget, int roundLimit);
  bool updateGoal(const QString &objective, qint64 tokenBudget, int roundLimit);
  bool resumeGoal();
  void pauseGoal();

signals:
  void workspaceChanged();
  void conversationChanged();
  void messagesChanged();
  void objectChanged();
  void filesChanged();
  void settingsChanged();
  void sessionModelChanged();
  void analysisObjectApprovalsChanged();
  void memoryChanged();
  void credentialChanged();
  void subscriptionLoginChanged();
  void modelSettingsSaved();
  void gatewayTested(int requestId, const QJsonObject &result);
  void backupEncryptionFinished(int requestId, const QJsonObject &result);
  void modelContextResolved(int requestId, int tokens, const QString &error,
                            const QJsonObject &capabilities = {});
  void passageUpdated(const QVariantMap &thread);
  void advisorResolved(const QString &requestId, const QString &answer,
                       const QString &error);
  void modelListResolved(int requestId, const QJsonArray &models,
                         const QString &error);
  void busyChanged();
  void previewChanged();
  void operationError(const QString &message);
  void notice(const QString &message);
  void desktopUrlRequested(const QString &url, const QString &error);
  void runChanged();
  void expertFinished(const QJsonObject &receipt);
  void batchFinished(const QJsonObject &receipt);
  void executionRow(const QString &runId, qsizetype index,
                    const QJsonObject &record);
  void sideChatChanged();
  void sideChatsChanged();
  void goalChanged();
  void evidenceChanged();
  void evidenceOpened(const QString &id, const QString &title);
  void reviewChanged();
  void functionModesChanged();
  void sideChatOpened();
  void connectionChanged();
  void runFinished(const QString &projectId, const QString &text,
                   const QString &error, bool cancelled,
                   const QString &reviewError);

private:
  // A callback stays bound to the conversation that started the work, even
  // when the user switches to another conversation in the same project.
  struct SessionKey {
    QString ProjectId, Id;
    bool operator==(const SessionKey &) const = default;
    friend size_t qHash(const SessionKey &session, size_t seed = 0) noexcept {
      return qHashMulti(seed, session.ProjectId, session.Id);
    }
  };
  SessionKey activeSession() const {
    return {ActiveId, SessionIndexes.value(ActiveId).Active};
  }
  ResearchRuntime *chatRuntime(bool side) const;
  ResearchRuntime *ensureRuntime(const SessionKey &session);
  enum class Assignment { Arm, Direct, Question, Batch };
  bool prepareExpert(bool side, const QVariantMap &settings, Assignment mode,
                     SeriesChannel *channel = nullptr);
  QJsonArray completedHistory(bool side) const;
  void discardInactiveCompactions(bool all);
  QJsonObject activeConversation() const {
    return Conversations.value(activeSession());
  }
  bool loadSession(const Project &project, const QString &id, QString &error);
  bool commitNewSession(const Project &project, const QJsonObject &seed,
                        const QJsonObject &context, QString *detachedId);
  bool createSessionWithHistory(const QString &projectId,
                                const QJsonObject &seed,
                                const QJsonObject &context,
                                QString *detachedId = nullptr);
  RequestThreadFork threadForkFor(const SessionKey &session,
                                  const QString &sideId = {});
  QJsonObject forkFrom(const SessionKey &session, const QString &sideId,
                       const QString &title, const QString &id,
                       const QString &revision);
  bool activateSession(const Project &project, SessionIndex index);
  enum class SessionAction { Archive, Restore, Delete };
  bool changeSession(const SessionKey &session, SessionAction action);
  bool commitSessionIndex(const Project &project, SessionIndex index,
                          const QStringList &removed);
  bool sessionBusy(const SessionKey &session, bool includePaused = false) const;
  void showSession(const Project &project);
  void releaseSession(const SessionKey &session);
  void releaseSessions(const QString &projectId);
  QStringList projectSideChatIds(const QString &projectId) const;
  using ObjectImportCall = std::shared_ptr<plugin::ActionCall>;
  struct ObjectImport {
    QString Id, ProjectId, SessionId, SideChatId, SourceName, Path, Reason;
    ObjectImportCall Call;
    ObjectImportHost Host;
    QString RecordPath;
    QJsonObject Record;
    bool active() const;
    bool save(const QString &phase, QString &error);
    void retireOnCheckpoint() const;
    void fail(const QString &error, const char *code = "object_import") const;
    void decline() const;
  };
  RequestObjectImport objectImportFor(const SessionKey &session,
                                      const QString &sideChatId = {});
  void requestObjectImport(const SessionKey &session, const QString &sideChatId,
                           ObjectImportHost host, const QString &sourceId,
                           const QString &path, const QString &reason,
                           ObjectImportCall call);
  void resumeObjectImport(const SessionKey &session, const QString &sideChatId,
                          ObjectImportHost host, const QString &id,
                          const QString &digest);
  void queueObjectApproval(ObjectImport request);
  bool decideObjectApproval(const QString &id, bool allow, bool remember);
  QString projectObjectApprovalMode(const Project &project) const;
  QString effectiveObjectApproval(const Project &project) const;
  void setObjectApproval(const Project &project, const QString &mode);
  void fingerprintObject(const QString &path,
                         std::function<void(FingerprintResult)> ready);
  void importRequestedObject(ObjectImport request);
  static void finishObjectImport(const ObjectImport &request,
                                 const AnalysisObject &object,
                                 const char *decision);
  void objectAdded(const Project &project);
  std::optional<ModelProfile> readConfiguredModel(QJsonObject &config,
                                                  QString &error) const;
  bool loadConfiguration(QJsonObject &config, QString &error);
  Project *findProject(const QString &id);
  const Project *findProject(const QString &id) const;
  const AnalysisObject *findObject(const Project &project,
                                   const QString &id) const;
  bool bindProject(Project project, QString &error);
  void releaseProject(qsizetype index);
  void leaveActiveProject();
  bool saveSettings(QString &error);
  bool readModelKey(QString &key, QString &error) const;
  bool keyMayTravel(const ModelProfile &source, const ModelProfile &candidate,
                    const QString &key, QString &error) const;
  std::optional<ModelProfile> formProfile(const QVariantMap &settings,
                                          const QString &key, bool clearKey,
                                          QString &error,
                                          bool requireModel) const;
  bool commitModelSettings(const ModelProfile &profile, const QString &mcpPath,
                           const QString &newKey, bool signOut = false);
  std::optional<ModelProfile> connectionProfile(const QVariantMap &settings,
                                                QString &key, bool clearKey,
                                                QString &error,
                                                bool requireModel = true) const;
  ModelMetadataLookup *createModelList(int requestId, const QString &source);
  void refreshModelContext();
  void startModelContext(int requestId, const ModelProfile &profile,
                         const QString &key);
  void removeCredential(const ModelProfile &profile, bool revoke = true);
  bool writeCatalog(QString &error);
  void readMemoryViews();
  void queueMemory(const QString &projectId, const QJsonObject &source,
                   const QJsonObject &reads);
  void scheduleMemory();
  void drainMemory();
  void foregroundStarted();
  void collectFiles(const QString &path, int depth);
  void updateAnswer(const SessionKey &session, const QString &messageId,
                    const QString &text, const QString &status, bool append,
                    const QJsonObject &turnUsage = {});
  QString resolveMcp() const;
  QString resolveWorker() const;
  bool projectHasAnalysis(const QString &projectId) const;
  QJsonArray sharedMemoryFor(const Project &project);
  bool loadSideChats(const Project &project, const SessionKey &session,
                     QString &error);
  bool saveSideIndex(const Project &project, QString &error);
  void connectSideChat(SideChat *chat, const SessionKey &session);
  QVariantMap branchHistory(const QString &id, bool side,
                            QJsonArray &kept) const;
  QJsonObject branchOrigin(bool side, const QString &kind,
                           const QString &message) const;
  bool createBranch(const Project &project, const QJsonObject &conversation,
                    const QJsonObject &context, bool rewind = false);
  bool startCompaction(bool side, const QJsonObject &selection);
  bool beginRequest(const SessionKey &session, const QString &prompt,
                    const QString &objectId, bool goalRound,
                    const QJsonObject &input = {},
                    const ReplyRevision *revision = nullptr);
  bool commitConversation(const SessionKey &session, const QJsonObject &value,
                          bool revised = false);
  bool startSideRequest(const QString &mode, const ReplyRevision *revision);
  bool changeReply(const QString &id, bool side,
                   const std::optional<QString> &edit,
                   const std::optional<int> &selection);
  bool submitCapturedInput(const ConversationInput &input, const QString &mode);
  bool dispatchQueuedInput(const SessionKey &session);
  bool setQueuePaused(const SessionKey &session, bool paused);
  bool appendContext(const QJsonObject &reference, bool side);
  bool runGoalRound(const SessionKey &session);
  void goalRunChanged(const SessionKey &session, const QString &goalId);
  void goalRunFinished(const SessionKey &session, const QString &goalId,
                       const QString &error, bool cancelled);
  void pauseSessionGoal(const SessionKey &session);
  QString DataDirectory;
  QString WorkbenchAttachment;
  std::optional<QString> WorkbenchEffort;
  bool WorkbenchClient = false;
  QJsonObject WorkbenchPrompts;
  bool readWorkbenchPrompts(const Project &project, QJsonObject &entry,
                            QString &error) const;
  bool writeWorkbenchPrompts(const Project &project, QJsonObject entry,
                             QString &error);
  // A listed folder that did not open: its name as far as it is known,
  // and the reason.
  struct UnavailableProject {
    QString Name, Directory, Issue;
  };
  QList<Project> Projects;
  QList<UnavailableProject> Unavailable;
  QStringList KnownDirectories;
  std::vector<std::unique_ptr<QLockFile>> ProjectLocks;
  QString ActiveId;
  QString SelectedObjectId;
  QString GuiPath;
  PromptInstructions GlobalPrompt;
  QJsonObject ProjectPrompts;
  bool loadPromptSettings(const QJsonObject &config);
  QJsonObject projectPrompts(const Project &project) const;
  QVariantMap promptSnapshot(const SessionKey &session) const;
  PromptInstructions
  resolvedPrompt(const Project &project,
                 const std::optional<QString> &session = std::nullopt) const;
  void forgetSessionPrompt(const Project &project, const QString &id);
  bool Sharing = false;
  bool UseMemory = true, GenerateMemory = true;
  MemoryLearner Learner;
  QTimer MemoryTimer;
  QString MemoryStatus;
  QVariantList ProjectMemory;
  bool LightTheme = false;
  ToolAccess Access = ToolAccess::Full;
  bool AutoAddAnalysisObjects = false;
  QJsonObject ProjectObjectApprovals;
  bool InteractiveObjectApprovals = false;
  bool AutomaticTitles = false;
  QList<ObjectImport> ObjectApprovals;
  int PendingImports = 0;
  bool DraftDirty = false;
  QHash<QString, SessionIndex> SessionIndexes;
  QTimer DraftTimer;
  QSet<QString> ExpandedDirectories;
  QVariantList Files;
  QVariantList Memory;
  QVariantList SharedMemory;
  QString PreviewTitle;
  QString PreviewPath;
  QString PreviewText;
  // Only Profile owns the connection. Session settings are local choices,
  // never imported from an analysis project or saved into its transcript.
  ModelProfile Profile;
  SubscriptionLogin Login;
  std::optional<ModelProfile> BeforeSubscription;
  // Only inactive subscriptions. Profile owns the active connection.
  QHash<QString, ModelProfile> SavedSubscriptions;
  std::optional<QJsonObject> ModelOnly;
  QHash<SessionKey, QJsonObject> SessionModels;
  QString modelChoicePath(const QString &directory, const SessionKey &session,
                          bool workbench) const;
  bool loadSessionModel(const Project &project, const QString &id,
                        QString &error);
  void forgetSessionModel(const Project &project, const QString &id);
  ModelProfile effectiveModel(const SessionKey &session) const;
  ModelProfile chatModel(bool side) const;
  QVariantMap sessionModelView(const SessionKey &session, bool side) const;
  bool saveSessionModel(const QString &directory, const SessionKey &session,
                        bool workbench, const ModelProfile &base,
                        const QJsonObject &overrides, QString &error);
  int CredentialJobs = 0;
  QString CachedCredentialId, CachedKey, CredentialError;
  QString McpPath, ConnectionStatus;
  // A follow-up owns no workspace tools, editor or main-run cancellation.
  struct PassageRun {
    SessionKey Session;
    QString Key;
    QJsonObject State;
    ModelClient *Client = nullptr;
  };
  QHash<QString, PassageRun> PassageRuns;
  void cancelPassage(const QString &id);
  void finishPassage(const QString &id, const ModelTurn &turn);
  QPointer<ModelClient> AdvisorClient;
  QString AdvisorId;
  QPointer<ModelClient> TestClient;
  QPointer<GatewayProbe> Probe;
  int ToolRequestId = 0;
  bool EncryptingBackups = false;
  QPointer<ModelMetadataLookup> ContextLookup, ListLookup;
  // The most recent explicit list for the current connection. Only the
  // selected model's public limits can enter a conversation preference.
  QString ListedFor;
  QJsonArray ListedModels;
  int ContextRequestId = 0;
  QDeadlineTimer StartupContextExpiry;
  int StartupContextTokens = 0;
  QJsonObject StartupCapabilities;
  QHash<QString, ProjectWork *> WorkBoards;
  QHash<QString, Collaboration *> Channels;
  ProjectWork *sharedWork(const SessionKey &session) const;
  QHash<SessionKey, ResearchRuntime *> Runtimes;
  std::shared_ptr<const AnswerSchema> HeadlessOutputSchema;
  bool UseAnalysisRole = true;
  bool EagerTools = false;
  bool ReviewAllGaps = false;
  QHash<SessionKey, QJsonObject> Conversations;
  QTimer RunSaveTimer, StreamTimer;
  QSet<SessionKey> DirtyRuns;
  QHash<QString, SideChat *> SideChats;
  QHash<SessionKey, QStringList> SideChatIds;
  QHash<SessionKey, QString> ActiveSideIds;
  QHash<SessionKey, GoalState> Goals;
  QHash<SessionKey, std::shared_ptr<RunBudget>> GoalBudgets;
  bool startChange(const QString &id, bool undo, bool live);
  void linkWorkbench(const QJsonObject &peer, const QJsonObject &record,
                     const SessionKey &session, const QString &uri);
  void receiveObservation(const QJsonObject &message, const QJsonObject &record,
                          const SessionKey &session);
  QJsonArray Workbenches;
  QJsonObject Evidence;
  QHash<QString, AnalysisSession *> Inspectors;
  QSet<QString> InspectionJobs;
  QSet<QString> WritingProjects;
  QJsonObject FunctionModes;
  /// Counts the requests for function modes: an answer to an earlier one
  /// is dropped.
  quint64 FunctionModesRequest = 0;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_HARNESSCONTROLLER_H
