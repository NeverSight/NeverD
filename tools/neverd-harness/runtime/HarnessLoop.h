//===- HarnessLoop.h - Stateful model and tool loop -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Independent agent context with shared token accounting and NPH dispatch.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_HARNESSLOOP_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_HARNESSLOOP_H
#include "ChatDelivery.h"
#include "ContextUsage.h"
#include "CountCertificate.h"
#include "EvidenceReview.h"
#include "NphTools.h"
#include "ReadCheck.h"
#include "models/ModelClient.h"
#include "project/ResearchPlan.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QMap>
#include <QPair>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <memory>
#include <optional>

namespace neverd::harness {
class AnswerSchema;
class ProjectWork;
/// Single-use, in-memory result of compacting a specific saved chat.
struct PreparedChat {
  QJsonObject Source;
  QJsonArray Retained;
  qsizetype Summarized = 0;
  bool ExactSource = false;
  bool matches(const QJsonObject &context);
  QString Summary;
};
struct RunBudget {
  int Steps = 0, Active = 0;
  // Ordinary conversations account for usage without a cumulative ceiling.
  // Only an explicitly configured goal supplies a positive token limit.
  qint64 TokenLimit = 0, Tokens = 0, Reserved = 0;
  bool Estimated = false, LimitReached = false;
  // The same admission and settlement rules apply to tool-free goal reviews.
  qint64 reserve(ModelProfile &profile, qint64 estimate);
  void settle(const ModelTurn &turn, const ContextUsage &measured,
              qint64 estimate, qint64 reservation,
              std::optional<ModelProtocol> chatProtocol = std::nullopt);
  // All loops in one reply share these counters. A goal can span replies.
  struct {
    ChatPhases Phases;
    qint64 Input = 0, Output = 0, ModelMs = 0;
    qint64 SummaryInput = 0, SummaryOutput = 0, Reasoning = 0;
    int Summaries = 0;
    bool ReasoningIncomplete = false, SummaryIncomplete = false;
    std::optional<qint64> Cached;
    bool Estimated = false, Incomplete = false, CacheIncomplete = false;
  } Turn;
};
class HarnessLoop final : public QObject {
  Q_OBJECT
public:
  HarnessLoop(QString projectId, QString id, ModelProfile profile, QString key,
              std::shared_ptr<RunBudget> budget, QObject *parent = nullptr);
  /// A loop destroyed while it runs, or while its tools close, returns its
  /// share of the run budget.
  ~HarnessLoop() override;
  void start(QString system, QString prompt, QString sessionPath,
             QString toolHome = {}, QJsonObject initialContext = {});
  void cancel();
  bool canSteer() const;
  bool canEndTurn() const;
  bool steer(const QString &inputId, const QString &text);
  NphTools &tools() { return Tools; }
  ModelClient &modelClient() { return Client; }
  const ModelClient &modelClient() const { return Client; }
  QString id() const { return Id; }
  QString requestText() const { return Prompt; }
  QString status() const { return Status; }
  QString activity() const { return Activity; }
  int steps() const { return Steps; }
  const QJsonObject &answerEffort() const { return AnswerEffort; }
  bool running() const { return Running; }
  double liveTps() const { return Client.liveTps(); }
  QJsonObject forkContext(const QString &visibleAnswer) const;
  // A new delegate receives public history as data, never a parent's
  // provider continuation, pending effects, or usage measurements.
  QJsonObject subagentContext(bool inherit);
  /// Workspace opt-in only; preparing Qt defaults must not start a request.
  static bool shouldPrepareReadTls(const ModelProfile &profile,
                                   ToolAccess access);
  static QJsonObject subagentSeed(const ModelProfile &profile,
                                  const QString &checkpoint,
                                  const QJsonArray &past,
                                  const QString &current = {});
  QJsonObject SubagentIdentity;
  static QString protectedText(const QJsonObject &group);
  static QString historicalRequest(const QString &prompt, bool edited = false,
                                   bool excerpt = false);
  static QJsonObject publicHistory(const ModelProfile &profile,
                                   const QJsonArray &messages);
  std::optional<QByteArray> streamingChatBase() const;
  QVariantMap contextUsage() const;
  void refreshEditedUsage(const QJsonObject &saved);
  // The project root is supplied by the runtime, never by saved history.
  QString ProjectDirectory;
  QJsonArray InputImages;
  QStringList InitialUpdates;
  QJsonObject currentUserMessage() const;
  ProjectWork *Work = nullptr;
  bool prepareReport(const QJsonObject &receipt, QString &error);
  // The workspace owns approval decisions. Session files contain only a
  // reference, never an authorization to execute a saved tool call.
  using SaveImport = std::function<bool(const QString &digest, QString &error)>;
  bool prepareImport(const QString &id, const SaveImport &save, QString &error);
  std::function<void(const QString &id, const QString &digest)> ResumeImport;
  std::function<void(bool cancelled)> CloseImport;
  bool resumingImport() const {
    return WaitingImport && Running && !Completing && !Cancelling;
  }
  void finishImportRecovery(const QJsonObject &result, QString error = {});
  // A confirmed write in an unfinished session is already a tool turn.
  bool canSubmitResult() const {
    return !AllowTextContinuation ||
           (!Usage.TextOnlyHistory &&
            (!ReportPaths.isEmpty() || !ImportFacts.isEmpty() ||
             !ActivePlan.isEmpty() || Notes.hasNotes()));
  }
  // A failed audit write stops before the next model request/tool effect.
  std::function<bool(const QJsonObject &, QString &)> Audit;
  std::shared_ptr<const AnswerSchema> OutputSchema;
  bool AllowTextContinuation = false;
  // In a series the handoff is a staged proposal, not a model verdict.
  bool FinishOnProposal = false;
  // An isolated study catalog, not permission to run a script in chat.
  bool CalculationTrial = false;
  enum class CalculationForm { Single, LocalPair, Certified };
  CalculationForm calculationForm() const;
  QString CalculationSystem;
  // Optional alternate role for plain turns with no advertised tools.
  QString ConversationSystem;
  // Span emitted by the runtime, never inferred from role or user text.
  struct {
    qsizetype Start = 0;
    qsizetype Length = 0;
  } BackendAdvice;
  bool CompactOnly = false;
  QString requestPhase() const;
  QJsonObject CompactSelection;
  bool PrepareOnly = false;
  PreparedChat Prepared;
  bool PreviewPending = false;
  bool joiningPreview() const { return PreviewWait.isValid(); }
  void resolvePreview(const QString &summary);
  QString RejectedPrompt, StopReason;
  static constexpr QLatin1StringView FollowUpSeparator{"\n\nUser follow-up:\n"};
  static constexpr QLatin1StringView UnfinishedReply{"Unfinished reply:\n"};
  QString ReplyRecovery;
  QJsonObject RecoveryDetail;
  ChatDelivery Delivery;
  QString DeliveryStatus;
  qsizetype SavedCharacters = 0;
  bool HandoffBlocked = false;
  // Link a retained turn to its transcript without sending IDs to the model.
  QString TranscriptRunId;
  void recordContextAttempts(QJsonObject &usage,
                             const QJsonArray &messages) const;
  bool ReviewAllGaps = false;
  // The first pause before a request that got no answer is sent again.
  int TransientRetryDelayMs = model_limits::kTransientRetryDelayMs;
  /// Times a request that got no answer is sent again: a plain chat's, or a
  /// research step's (model_limits).
  int transientRetryLimit() const;
  int ChatTurnLimitMs = model_limits::kMaxChatTurnMs;
  // A root goal round accepts one report. Check at dispatch as well as
  // when advertising tools: one response may contain multiple calls.
  NphTools::Availability CanReportGoal;
  std::function<QJsonObject(const QString &)> ReadResultEvidence;
  std::function<QJsonArray()> DecompilationRepresentations;
  // Canonical object ID for an independent read. Empty means a barrier.
  std::function<QString(const ModelToolCall &)> ReadObject;
  /// What the runtime still needs a submitted result to tell the user, or
  /// nothing. The model is answered with it in place of a delivery.
  std::function<QString(const QJsonObject &)> DeliveryRequest;
  QString submitResult(const plugin::Json &result, QJsonObject &response);
  QJsonObject submittedResult() const { return SubmittedResult; }
  QString reviewError() const {
    return SubmittedResult.value("review_error").toString();
  }
  bool updateInvestigation(const QJsonObject &changes, QString &error);
  std::function<bool(QJsonObject &, QString &)> ReadPlan;
  bool preparePlan(const QJsonObject &plan, QString &error);
  void recordPlan(const QJsonObject &plan);
  QString resolveEvidence(const QString &reference, QString &error) const;
  bool hasScriptResult(const QString &name) const {
    return SavedScripts.contains(name);
  }
  QJsonObject investigation() const { return Notes.snapshot(); }
  QJsonArray evidenceIds() const {
    return QJsonArray::fromStringList(ObservedEvidence.values());
  }
  // Records read in this task as label and evidence ID, the latest first.
  QList<std::pair<QString, QString>> records() const { return Notes.records(); }
signals:
  void preparedUsed();
  void previewUnused();
  void changed();
  void textDelta(const QString &text);
  void steeringApplied(const QString &inputId);
  void finished(const QString &text, const QString &error, bool cancelled);

private:
  static constexpr auto kTaskInProgress =
      "Task in progress; continue from the checkpoint.";
  static QString stateHash(const QJsonObject &state);
  static bool publicAnswer(const QJsonObject &reply, const QString &answer,
                           bool deepSeekChat);
  static bool publicPair(const QJsonObject &group, const QString &answer,
                         bool deepSeekChat);
  static qsizetype appendRequestTimeline(QJsonArray &messages,
                                         const QJsonArray &groups,
                                         qsizetype first,
                                         qsizetype pairedFrom = 0);
  void startTurn();
  struct TurnProfile {
    ModelProfile Request;
    QString Reason, Preferred;
    bool NeedsJudge = false;
    bool LowReadEffort = false;
    bool RecordIndex = false;
    int ReviewTokens = 0;
    bool VerifyCalculation = false;
    bool GuardCalculation = false;
    bool CrossCalculation = false;
    bool LocalCalculation = false;
    std::optional<CountCertificate> CountProof;
    bool CountFallback = false;
    int ExpectedOutputSavings = 0;
    QString CalculationClass;
    std::optional<int> CalculationForecast;
    qint64 CalculationCost = 0;
  };
  TurnProfile profileForTurn() const;
  QString previousReadAnswer() const;
  void configureReadTrial();
  void applyReadEffort(TurnProfile &turn) const;
  enum class ReadGuidance { Normal, Paths, Next, Answer };
  ReadGuidance readGuidance() const;
  bool reviewingReads() const { return SerialReadTrial && ReadReview; }
  bool reviewReadReply(ModelTurn &turn);
  bool checkingRead() const {
    return SerialReadTrial && LocalRead && LocalRead->ready();
  }
  bool bufferReadReply() const {
    return reviewingReads() || checkingRead() || ReadCitationOffered;
  }
  bool acceptReadAnswer(ModelTurn &turn, const QString &citation);
  bool startReadJudge(ModelTurn &turn, const char *initialForm);
  bool finishReadJudge(ModelTurn &turn, ReadCheck::Comparison &comparison);
  bool startEffortJudge(TurnProfile &turn);
  void finishEffortJudge(const ModelTurn &turn);
  void next();
  bool tryLocalReduction(const TurnProfile &turn, const QString &instructions,
                         qint64 before, const QJsonObject &full);
  void appendText(const QString &text, const ModelTurn *final = nullptr);
  QString visibleDraft() const;
  void finishChatTimeout(bool unfinishedText);
  void expirePreflight();
  void finishOutputLimit(const QString &text, bool plainText);
  void rejectInput(const QString &reason = {});
  void rejectCooldown(int waitMs);
  QJsonArray continuationInput(const ModelProfile &profile,
                               const QString &instructions, qint64 &estimate);
  bool needsTextOnlyHistory(const QJsonArray &groups) const;
  bool continueText(const ModelTurn &turn);
  bool acceptContinuation(ModelTurn &turn);
  void sendTurn(TurnProfile turn, const QString &instructions,
                const QJsonArray &input, const QJsonArray &tools,
                const QJsonObject &estimate);
  QJsonArray history(const QString &checkpoint, const QJsonArray &groups,
                     const QJsonArray &current,
                     const QJsonObject &work = {}) const;
  bool reserveRequest(ModelProfile &requestProfile, const QJsonObject &request);
  void settleRequest(const ModelTurn &turn);
  void scheduleRetry(const ModelTurn &turn);
  void waitForRetry(QJsonObject event, int delay, int attempt,
                    int serverWaitMs);
  bool startRetry();
  bool endRetry(const QString &outcome);
  void checkPreviewDeadline();
  void beginCompaction(bool forReplay);
  QString checkpointHint() const;
  void keepHistory(const QString &reason);
  void deferCheckpoint(const QString &cause);
  void compactNext();
  bool tryChatPrefix(const QJsonArray &older);
  void sendCheckpoint(ModelProfile profile, const QString &system,
                      const QJsonArray &input, const QJsonArray &tools);
  void acceptCompaction(const ModelTurn &turn);
  QList<QJsonObject> interruptedResults() const;
  bool prepareEffect(QJsonObject pending, QString &error,
                     const SaveImport &save = {});
  bool saveSnapshot(const QJsonObject &snapshot, QString &error);
  void rememberReport(const QString &path);
  void rememberImport(const QJsonObject &result);
  qsizetype observationBytes() const {
    return FileReadFacts.size() + ReportPaths.size() + ImportFacts.size();
  }
  bool restoreResearch(const QJsonObject &context, QString &error);
  bool recoverEffect(QJsonObject &group, bool native, QString &error);
  bool sealEffect(QJsonObject &group, const QJsonObject &pending, bool native,
                  const QJsonObject &result, QString summary,
                  const QString &kind, QString &error);
  bool saveToolProgress();
  bool persist(const QString &answer, const QJsonArray &items, QString &error,
               bool commitReply = false);
  QJsonObject contextSnapshot(const QString &answer, const QJsonArray &items,
                              const QJsonObject &pending = {}) const;
  void describeResearchTools();
  void describeDecompilationRepresentations();
  void recordOperation(const ModelToolCall &call);
  void queueObjectReads();
  void invokeNext();
  bool beginCountFallback();
  void finishText(const QString &text);
  void finishModelFailure(const QString &text, const QString &error,
                          bool outputLimited = false);
  void deliverSubmission();
  QJsonArray investigationHistory(const QString &checkpoint,
                                  const QJsonArray &groups,
                                  const QJsonArray &current) const;
  QString requestInstructions() const;
  bool preferDirectFileReply() const;
  void appendUpdate(const QString &text);
  bool applySteering();
  void complete(QString text, QString error = {}, bool interrupted = false,
                const QString &draft = {});
  bool audit(QJsonObject event);
  QString Id, Key, System, Prompt, SessionPath, ToolHome;
  QString Status, Activity, Answer;
  ModelProfile Profile;
  // Only posted answer requests, never estimates or background summaries.
  QJsonObject AnswerEffort;
  // Keep request sizing and receipt calibration on the same instructions.
  int ReviewTokens = 0;
  bool CompactCalculation = false;
  // Isolated verification trial. A failed program and a disputed result
  // share one correction opportunity. Never promote stdout to an answer.
  enum class CalculationPhase {
    Off,
    Compute,
    Review,
    Repair,
    Final,
    Direct,
    Complement,
    Reconcile,
    LocalPair,
    CountFallback
  };
  CalculationPhase Calculation = CalculationPhase::Off;
  // Only the opening input is visible to a blind solver or a fresh Auto
  // answer. A fallback must not inherit a failed calculation exchange.
  QJsonArray CalculationOpening;
  // Only the trusted interpretation of this turn's original request.
  std::optional<CountCertificate> CountProof;
  QString CalculationValue, CalculationCode;
  // The verdict is scoped to this user turn, including transport retries.
  bool JudgingEffort = false;
  QString EffortVerdict;
  QString EffortJudgeModel;
  enum class ToolBatch { None, Single, Multiple, Declined, Failed };
  ToolBatch LastBatch = ToolBatch::None;
  bool FileReadsOnly = true;
  bool SerialReadTrial = false;
  bool ReadReview = false;
  std::unique_ptr<ReadCheck> LocalRead;
  bool RecheckingRead = false;
  bool ReadConclusions = false;
  bool ReadBinding = false;
  bool ReadCitation = false;
  bool ReadAnchor = false;
  bool ReadRoles = false;
  bool ReadSerialPrompt = false;
  bool ReadOnePass = false;
  bool ReadQuickRoute = false;
  bool ReadRecordIndex = false;
  bool ReadIndexedDraft = false;
  QString ReadSystem;
  bool CitingRead = false;
  bool ReadCitationOffered = false;
  enum class ReadReader { Off, Corroborate, Quote, Locate, Choose };
  ReadReader Reader = ReadReader::Off;
  struct ReadJudgment {
    ModelTurn Draft;
    ReadCheck::Witness Witness;
    ReadCheck::Choices Menu;
  };
  std::optional<ReadJudgment> ReadingDraft;
  QStringList ReadSources;
  bool ReadIdle = false, ReadStalled = false, CompactRead = false;
  std::shared_ptr<RunBudget> Budget;
  ModelClient Client;
  QString StreamedText;
  QByteArray ChatBase;
  QString PrefixArm, PreviousChatInput, ChatInput;
  QString ContinuationPrefix;
  qint64 FullChatInput = 0;
  int TextFollowups = 0;
  qsizetype MatchingLength = 0, RequestedOverlap = 0;
  QString JoinMarker, AlternateMarker;
  QString CompletionMarker;
  QString BoundaryCursor, DisputedSuffix, SourceMarker;
  struct {
    QString Suffix, MissingNumber, PossibleEnding, Receipt;
    // Only a complete, still private run offers this second selector.
    QString OmitField;
    // Only for a single echoed field followed by a checked remainder.
    QString RepeatField = {}, WithRepeat = {};
  } ExceptionChoice;
  struct {
    qsizetype Space = -1;
    QString Omit, Keep;
    // Exact model-written source prefix pending a fresh selection.
    QString Pending;
  } Edit;
  bool DecimalLine = false, CheckFieldSpacing = false;
  qsizetype SourceTailAt = -1;
  bool RetryingBoundary = false, VerifyFieldSuffix = false;
  bool ReissuingWord = false;
  enum class TextFormat { Plain, Fields, Json, Csv };
  TextFormat Format = TextFormat::Plain;
  bool RetryingStructure = false;
  bool structured() const { return Format != TextFormat::Plain; }
  // May be used on the wire, never as a visible or recoverable draft.
  QString JsonRestart;
  QString CsvRetryMarker;
  const QString &continuationDraft() const {
    return JsonRestart.isEmpty() ? ContinuationPrefix : JsonRestart;
  }
  bool jsonRestart(QStringView suffix, qsizetype skip) const;
  void retryStructure();
  bool ambiguousJoin(QStringView reply, qsizetype skip) const;
  bool PlainChat = false, PublicReply = false, RecoveringOverflow = false;
  bool AnswerRequested = false, ProviderRejected = false, FormatCut = false;
  bool TextOnlyTrial = false;
  bool RebuiltThinkingReply = false;
  bool WaitingImport = false;
  NphTools Tools;
  QJsonArray PastGroups, History, Current, VisibleTools;
  QJsonObject WorkContext;
  QList<ModelToolCall> Calls;
  // One shared fork point per uninterrupted group of sibling delegations.
  QJsonObject DelegationSeed;
  QList<QJsonObject> Results;
  QSet<qsizetype> FinishedCalls;
  enum class ToolSave { None, OnRetry, AfterBatch };
  ToolSave PendingToolSave = ToolSave::None;
  qsizetype NextCall = 0;
  QSet<qsizetype> InFlightCalls;
  // Only the first unblocked call per object competes for a slot.
  QHash<QString, QList<qsizetype>> ReadQueues;
  QMap<qsizetype, QString> ReadyReads;
  bool SerialCallActive = false;
  QList<QPair<QString, QString>> PendingSteers;
  bool Steered = false;
  ContextUsage Usage;
  // A smaller destination must accept the question before it can replace
  // the source history. Until then the original is still on disk.
  std::optional<ContextUsage> BeforeHandoff;
  QString Checkpoint, CompactSource, CompactSummary, CheckpointPreview;
  // The active task can carry small exact observations independently of
  // the model's prose. Never ask the next summarizer to transcribe them.
  QByteArray FileReadFacts, ReportPaths, ImportFacts;
  QString ModelCheckpoint;
  QString CompactRetryReason;
  QJsonArray RetainedGroups, RetainedCurrent;
  // Indices in PastGroups, valid only while planning the current checkpoint.
  QList<qsizetype> ExcerptSources;
  QJsonArray ProjectedGroups;
  qint64 ProjectionSaving = 0;
  // Shared snapshots live only until the reply is published. Persist
  // transcript positions, never another copy of messages or native items.
  struct PostedHistory {
    QJsonArray Groups;
    qsizetype First, PairedFrom;
    qint64 Estimate;
    bool Summary, Followup;
    // Only checkpoint requests set an exclusive end in Groups. For a
    // character-sliced segment, don't attribute entire messages to the POST.
    qsizetype SummaryEnd = -1;
    bool Segment = false;
  };
  QList<PostedHistory> Posted;
  qsizetype FirstSent = 0, PairedFrom = 0;
  qsizetype SummarizedGroups = 0;
  QList<qsizetype> ExchangeStarts, RetainedExchangeStarts;
  qsizetype CompactOffset = 0, CompactEnd = 0;
  qsizetype CompactRetryLimit = 0;
  bool CompactRetryAfterLimit = false;
  bool CompactOutputLimited = false;
  qint64 CompactBeforeEstimate = 0;
  QJsonObject CheckpointBackoff;
  qint64 RequestReservation = 0, RequestEstimate = 0;
  int Steps = 0, CompactRequests = 0, SummaryRetries = 0;
  // Requests sent again in a row because the last one got no answer.
  int TransientRetries = 0;
  QJsonObject Retry;
  QElapsedTimer RetryClock;
  // One direction in this loop only. Shared goal accounting is independent.
  qint64 FirstInput = -1, ReplayInput = 0, UncachedReplayInput = 0;
  bool ReplayCheckpoint = false, CheckpointDeclined = false;
  struct ScriptProgress {
    int Calls = 0, Failures = 0, Timeouts = 0;
    qint64 Milliseconds = 0;
    QMap<QString, QString> Unused;
    bool FailedCheck = false;
  } Scripts;
  // Aliases live as long as the loop, including across context checkpoints.
  QMap<QString, QString> SavedScripts;
  bool Running = false, Cancelling = false, Completing = false;
  bool ChatExpired = false;
  QElapsedTimer PreviewWait;
  QTimer ChatTimer;
  QTimer PreflightTimer;
  bool PreflightExpired = false;
  bool RequestSent = false;
  bool RequestedAnswerCorrection = false;
  bool RequestedArgumentCorrection = false;
  // A blank reply and an output cutoff share one tool-free recovery.
  bool RequestedShorterReply = false;
  bool RetryingEmpty = false;
  bool PendingSubmissionRepair = false, DeferredForRepair = false;
  // A review only applies until the next distinct successful operation.
  // Call IDs and plan edits do not identify work.
  QSet<QByteArray> CompletedCalls;
  struct SubmissionReview {
    QString Reason;
    bool Reminded = false;
  } PendingReview;
  QStringList PendingWork, BlockedWork;
  QString ActivePlan;
  InvestigationNotes Notes;
  EvidenceReview Review;
  QSet<QString> ObservedEvidence;
  struct ReviewCheckpoint {
    QJsonObject Receipt;
    QString Answer;
    QStringList EvidenceIds;
    QJsonArray Findings;
    bool RequestedBindingRepair = false;
  };
  ReviewCheckpoint Candidate;
  QJsonObject SubmittedResult;
  QString SubmittedAnswer;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_HARNESSLOOP_H
