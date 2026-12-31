//===- ResearchRuntime.h - Project and object orchestration -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One conversation with optional, explicitly requested subagents.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_RESEARCHRUNTIME_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_RESEARCHRUNTIME_H
#include "AnalysisSession.h"
#include "ExecutionTrace.h"
#include "HarnessLoop.h"
#include "SessionUsage.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QVariantList>
#include <functional>
#include <optional>

namespace neverd::harness {
class CollaborationAgent;
class ExpertCheck;
class ExpertBatch;
class ProjectWork;
class SeriesChannel;
struct ObjectImportHost {
  QPointer<HarnessLoop> Loop;
  QString Scope;
  std::function<void(const AnalysisObject &)> Imported;
};
struct RequestObjectImport {
  std::function<void(ObjectImportHost, const QString &sourceId,
                     const QString &path, const QString &reason,
                     std::shared_ptr<plugin::ActionCall>)>
      Request;
  std::function<void(ObjectImportHost, const QString &id,
                     const QString &digest)>
      Resume;
};

// Bound by the desktop to its source session, not the current selection.
using RequestThreadFork =
    std::function<QJsonObject(const QString &title, const QString &through)>;

// Resolved once for the owning conversation at the start of each turn.
struct PromptInstructions {
  QString Text;
  bool Replace = false;
};

struct ResearchRunOptions {
  QString SessionId;
  bool CompactOnly = false;
  QJsonObject CompactSelection;
  bool SideConversation = false;
  std::shared_ptr<RunBudget> Budget;
  QJsonObject Goal;
  std::function<bool()> CanReviewGoal;
  QString WorkerPath;
  QString ToolHome, GuiAttachment;
  QString UserPrompt;
  // User corrections included in the first request of a revised turn.
  QStringList InitialUpdates;
  QJsonArray Images;
  PromptInstructions Instructions;
  RequestObjectImport ImportObject;
  RequestThreadFork ForkThread;
  QPointer<CollaborationAgent> PeerAgent;
  ProjectWork *Work = nullptr;
  std::shared_ptr<const AnswerSchema> OutputSchema;
  bool UseAnalysisRole = true;
  ToolAccess Access = ToolAccess::Full;
  bool EagerTools = false;
  bool ReviewAllGaps = false;
  bool UseMemory = true;
  bool GenerateMemory = false;
};
class ResearchRuntime final : public QObject {
  Q_OBJECT
public:
  explicit ResearchRuntime(QObject *parent = nullptr);
  // Only the on-disk transcript carries the receipt for an in-flight reply.
  static QJsonObject autosave(QJsonObject conversation,
                              const ResearchRuntime *runtime);
  void markSavePending(QJsonObject &conversation) const;
  static bool recoverChat(const Project &project, const QString &session,
                          QJsonObject &conversation, QString &error);
  bool compact(const Project &project, const ModelProfile &profile,
               const QString &key, const QString &session, bool side,
               QString &error, const QJsonObject &selection = {});
  bool compactOnly() const { return Root && Root->CompactOnly; }
  bool deferCompaction();
  bool awaitingConfirmation() const { return CompactIntent && !Running; }
  bool prepareSummary(const ModelProfile &profile, const QString &key);
  bool previewDue() const {
    return Forecast.value("due").toBool() && canPrepare();
  }
  bool discardCompaction();
  void messageEdited(const QJsonObject &usage);
  static QVariantMap savedPreviewTotals(const QString &directory);
  SessionUsage &sessionUsage() { return SessionTotals; }
  void finishInputs(QJsonObject &conversation);
  bool start(const Project &project, const ModelProfile &profile, QString key,
             QString mcp, const QString &prompt, const QString &objectId,
             QJsonArray sharedMemory, QString &error,
             ResearchRunOptions options = {});
  void cancel();
  // Foreground and background have different lifetimes. A fresh prompt,
  // including a side-chat prompt, must not retire a dispatched worker.
  bool openConversation(const Project &project, const QString &session,
                        QString &error);
  bool hasExperts() const { return ActiveBatch || !Experts.isEmpty(); }
  bool startBatch(const Project &project, const ModelProfile &profile,
                  const QString &key, const QJsonObject &settings,
                  QString &error, SeriesChannel *channel = nullptr,
                  ProjectWork *work = nullptr);
  QVariantMap expertBatch() const { return LastBatch.toVariantMap(); }
  bool acceptsExpert() const {
    return AsyncAllowed && !Cancelling && !compactOnly() && !reviewPending();
  }
  bool armExpertCheck(const Project &project, const QJsonObject &settings,
                      QString &error);
  bool startExpert(const Project &project, const ModelProfile &profile,
                   const QString &key, const QString &mcp,
                   const QString &worker, const QJsonObject &settings,
                   const QJsonArray &history, bool question, QString &error);
  void clearExpertChecks();
  QVariantList expertTeam() const;
  QVariantMap expertActivity() const;
  QJsonObject expertReceipt(const QString &name) const;
  QString expertAnswer(const QString &name, const QString &job) const;
  bool steerExpert(const QString &name, const QString &job,
                   const QString &text);
  bool cancelExpert(const QString &name, const QString &job);
  void stopExperts();
  void retireEngines();
  bool ownsAttachedSession(const QString &objectId,
                           const QString &identity) const;
  QString selectedObjectId() const { return SelectedId; }
  bool reviewPending() const { return PendingReviews != 0; }
  bool canSteer() const {
    return Running && !Cancelling && Root && Root->canSteer();
  }
  bool steer(const QString &inputId, const QString &text, QString &error,
             const QString &userText = {});
  bool running() const { return Running; }
  // Only a named function refused in this run, not an arbitrary address.
  bool reportedUnknownMode(const QString &objectId) const {
    return UnknownModeObjects.contains(objectId);
  }
  QString resultStatus() const { return Root ? Root->status() : QString{}; }
  QString reviewError() const {
    return resultStatus() == "partial" ? Root->reviewError() : QString{};
  }
  QVariantList progress() const;
  QVariantMap contextUsage() const;
  QJsonObject turnUsage() const { return TurnUsage; }
  QJsonObject turnUsage(const QJsonArray &messages) const;
  QString runId() const { return RunId; }
  QJsonObject goalReport() const { return GoalReport; }
  bool reviewingGoal() const { return !GoalReviewer.isNull(); }
  QVariantList execution() const { return Trace.rows(); }
  QJsonObject forkContext(const QString &visibleAnswer) const {
    return Root ? Root->forkContext(visibleAnswer) : QJsonObject{};
  }
signals:
  void changed();
  void expertChanged();
  void expertProgress();
  void expertFinished(const QJsonObject &receipt);
  void batchFinished(const QJsonObject &receipt);
  void previewStorageError(const QString &error);
  void executionRow(const QString &runId, qsizetype index,
                    const QJsonObject &record);
  void textDelta(const QString &text);
  void steeringApplied(const QString &inputId);
  void artifactsChanged();
  // Local read feedback is not part of the replayable extraction source.
  void memorySource(const QJsonObject &source, const QJsonObject &reads);
  void finished(const QString &text, const QString &error, bool cancelled);

private:
  using Call = std::shared_ptr<plugin::ActionCall>;
  struct QuestionLimits {
    qint64 Tokens;
    int Seconds;
  };
  struct Task {
    std::optional<AnalysisObject> Object;
    QString Prompt;
    int Depth = 0;
    Call Parent;
    QString Name, Path, Brief;
    bool Resume = false;
    bool Delegated = false; // The parent model supplied the assignment.
    QJsonObject Seed;
    QByteArray
        ExpectedContext; // Bound once, when the resumed job gets its slot.
    std::optional<QuestionLimits> Question;
  };
  HarnessLoop *node(const Task &task, SessionUsage *account = nullptr,
                    ProjectWork *work = nullptr);
  bool openRun(QString &error);
  QString validateMember(Task &task, bool autoResume = false,
                         bool batch = false) const;
  QString memberStorage(Task &task, bool autoResume) const;
  bool prepareSubtask(Task &task, QString &error);
  // An expert owns a private runtime and audit. Only per-chat admission,
  // usage and the result inbox live across foreground turns.
  friend class ExpertBatch;
  ExpertBatch *ActiveBatch = nullptr;
  QJsonObject LastBatch;
  QSet<QString> BatchNames;
  bool loadBatch(const QString &directory, const QString &project,
                 const QString &session, QString &error);
  QString launchExpert(Task task, const Project &project,
                       const ModelProfile &profile, const QString &key,
                       const QString &mcp, const QString &worker,
                       std::shared_ptr<ExpertCheck> check, QString &error);
  class ExpertJob;
  bool AsyncAllowed = false, ExpertRefreshPending = false;
  QMap<QString, ExpertJob *> Experts;
  QList<ExpertJob *> WaitingExperts;
  QJsonArray ExpertInbox;
  // Approvals are user input in this process only. A child receives exactly
  // its own staged-file interface, never the parent's set of grants.
  QMap<QString, std::shared_ptr<ExpertCheck>> ArmedChecks;
  std::shared_ptr<ExpertCheck> Delivery;
  std::shared_ptr<ExpertCheck> approveCheck(const Project &project,
                                            const QJsonObject &settings,
                                            QString &error) const;
  bool recordExpert(const QJsonObject &entry, QString &error);
  bool enqueueExpert(ExpertJob *job, QString &error);
  void dispatchExpert(Task task, Call call);
  void drainExperts();
  int occupiedSlots() const;
  QJsonObject expertRecord(const QString &name) const;
  // read_subagent is a serial action on the foreground loop only. Its
  // cancellation ends the wait, not the independent expert it observed.
  Call ExpertWait;
  QString AwaitedJob;
  void readExpert(Call call);
  void configure(HarnessLoop *loop, const AnalysisObject *object, int depth,
                 QString &error);
  bool AdvisorUsed = false;
  void consultAdvisor(Call call, const QString &question);
  void configureSubtasks(HarnessLoop *loop, const QString &bound, int depth,
                         QString &error);
  void queueSubtask(HarnessLoop *loop, const QString &bound, int depth,
                    Call call, bool resume);
  void drainSubtasks();
  void configureBuiltins(HarnessLoop *loop, const QString &bound,
                         bool hostTools, QString &error);
  void runScript(const HarnessLoop &loop, const QString &bound, Call call);
  // What to tell the model when the code spells out a value one byte away
  // from a record of its task, else nothing. Each difference is raised once.
  QString literalIssue(const HarnessLoop &loop, const QString &code);
  const AnalysisObject *objectForTool(const QString &bound,
                                      const QString &requested,
                                      QString &error) const;
  bool objectInScope(const QString &bound, const QString &id) const;
  bool analysisToolsAvailable(const QString &bound,
                              const QStringList &tools) const;
  void queryObject(const AnalysisObject &target, Call call, const QString &tool,
                   const QJsonObject &arguments);
  void queryEngine(AnalysisSession *engine, const AnalysisObject &target,
                   Call call, const QString &tool, const QJsonObject &arguments,
                   AnalysisSession::Done done);
  void queryStringFilters(const AnalysisObject &target, Call call,
                          const QString &tool, QStringList terms,
                          const QJsonObject &arguments);
  void inspectFunctions(
      const AnalysisObject &target, Call call, QStringList entries,
      const QString &revision, const QString &references, bool grouped,
      const QStringList &views,
      std::function<void(AnalysisSession *, const QJsonObject &)> recordGroup);
  void queryFunctionContext(AnalysisSession *engine,
                            const AnalysisObject &target, Call call,
                            const QString &address, const QString &revision,
                            const QString &references, bool showShortBody,
                            const QStringList &views,
                            AnalysisSession::Done done);
  void queryFunctionViews(AnalysisSession *engine, const AnalysisObject &target,
                          Call call, QStringList views, QJsonObject context,
                          AnalysisSession::Done done);
  void withEngine(const AnalysisObject &object, Call call,
                  std::function<void(AnalysisSession *)> ready);
  bool audit(QJsonObject event, QString &error);
  static void reply(Call call, QJsonObject result);
  Project ProjectValue;
  ModelProfile Profile;
  QString Key, McpPath, WorkerPath, RunId, SelectedId;
  QString ToolHome, GuiAttachment;
  RequestObjectImport ImportObject;
  RequestThreadFork ForkThread;
  QPointer<CollaborationAgent> PeerAgent;
  QString SessionId, ContextDirectory, UserPrompt;
  PromptInstructions Instructions;
  bool SideConversation = false;
  QJsonObject Goal, GoalReport;
  QPointer<ModelClient> GoalReviewer;
  void reviewGoal(const QString &answer, std::function<void()> finish);
  QJsonArray SharedMemory;
  QJsonArray MemoryEvidence;
  QJsonObject MemoryReads;
  bool UseMemory = true, GenerateMemory = false;
  bool UseAnalysisRole = true;
  ToolAccess Access = ToolAccess::Full;
  bool EagerTools = false;
  bool ReviewAllGaps = false;
  std::shared_ptr<RunBudget> Budget;
  // Rows stay in creation order. Only live workers need a model, tools and
  // history. The root also owns the conversation after a run finishes.
  QMap<qsizetype, HarnessLoop *> Nodes;
  QVariantList ProgressRows;
  QVariantMap progressRow(qsizetype index, const HarnessLoop &loop) const;
  QHash<QString, AnalysisSession *> Engines;
  QHash<QString, QList<std::function<void(AnalysisSession *)>>> EngineWaiters;
  QHash<QString, QList<Call>> EngineCalls;
  QSet<QString> DependencyObjects;
  QSet<QString> ReportedSlips;
  /// The objects whose reads NeverD refused in this run for want of an ARM
  /// or Thumb mode, and whether the answer was asked to name the modes.
  QStringList ModeRefusals;
  /// The ARM/Thumb modes the model assumes, by object name.
  QMap<QString, QJsonObject> AssumedModes;
  /// Objects with a function NeverD named but could not decode for want of
  /// a mode: only they are offered assumed modes.
  QSet<QString> UnknownModeObjects;
  bool ModesRequested = false;
  QList<Task> Subtasks;
  QSet<QString> BusySubagents;
  int StartingNodes = 0;
  QPointer<HarnessLoop> Root;
  bool PlainTurn = false, CompactIntent = false;
  QPointer<HarnessLoop> Preview;
  PreparedChat Prepared;
  QJsonObject BackgroundUsage, TurnBackground;
  QVariantMap PreviewTotals, Forecast;
  QElapsedTimer LastAnswer;
  qint64 LastTokens = 0, SummaryMs = 0;
  void forecastPreview(qint64 idleMs);
  SessionUsage SessionTotals;
  bool recordPreview(const QString &id, const QString &state,
                     const QJsonObject &phases = {});
  bool canPrepare() const;
  QFile AuditFile;
  ExecutionTrace Trace;
  QMap<qsizetype, QString> ActiveTools;
  QString LastTool;
  int TraceRevision = 0, FinishedTools = 0, FailedTools = 0, EvidenceCount = 0;
  QElapsedTimer Clock;
  qint64 LastActivityAtMs = 0;
  QJsonObject TurnUsage;
  bool Running = false;
  bool Cancelling = false;
  int PendingReviews = 0;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_RESEARCHRUNTIME_H
