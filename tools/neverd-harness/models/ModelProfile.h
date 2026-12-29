//===- ModelProfile.h - Model endpoint and run policy -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validated provider configuration. Credentials are referenced, never
/// embedded.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_MODELS_MODELPROFILE_H
#define NEVERD_TOOLS_HARNESS_MODELS_MODELPROFILE_H

#include "Subscription.h"

#include <QJsonObject>
#include <QString>
#include <QUrl>
#include <optional>

namespace neverd::harness {
enum class ModelProtocol { Responses, Messages, ChatCompletions };

struct ModelProfile {
  ModelProtocol Protocol = ModelProtocol::Responses;
  QString BaseUrl = "https://api.openai.com/v1";
  QString Model;
  QString CredentialId;
  // A subscription is never an API key, even at the same endpoint.
  Subscription Plan = Subscription::None;
  // Runtime-only credential lookup for subscriptions and previews of
  // the inactive API connection. Never deserialize a storage location.
  QString CredentialHome;
  // Only sent to OpenCode Go. Never derived from a prompt or a file path.
  QString OpenCodeSession;
  void bindConversation(const QString &project, const QString &session);
  bool subscribed() const { return Plan != Subscription::None; }
  static ModelProfile subscriptionDefaults(Subscription provider);
  // Protocol is always a concrete wire format. With automatic routing the
  // saved connection retains a separate default for unrecognized models.
  std::optional<ModelProtocol> ProtocolDefault;
  QString ProtocolHome;
  void applyModelRoute();
  bool tryAlternateProtocol();
  void confirmProtocol() const;
  bool isSubscriptionEndpoint() const;
  // Independent opt-ins for consultation and tool-free difficulty checks.
  QString AdvisorModel;
  bool AutomaticAdvisor = false;
  bool EffortAdvisor = false;
  void useAdvisorModel(const QString &model);
  QString AnthropicVersion = "2026-10-21";
  QString CompletionTokenField = "auto";
  // A server-directed correction lives on the run copy, never in settings.
  QString ChatTokenTrial;
  bool ShareChatTokenField = true;
  QString ReasoningEffort;
  // Model-scoped, advisory values. The user's output allowance is preserved
  // even when a provider advertises a smaller per-response ceiling.
  QJsonObject Capabilities;
  QString ImageInput = "auto";
  bool allowsImages() const;
  static QJsonObject capabilities(const QJsonObject &entry);
  // Local history and queue policies include gateway aliases. Only
  // deepSeekChat() selects DeepSeek-specific Chat request fields.
  bool deepSeekFamily() const;
  bool officialDeepSeek() const;
  QString deepSeekEffort() const;
  bool deepSeekChat() const;
  QString chatTokenField() const;
  void confirmChatTokenField() const;
  int chatOutputLimit() const;
  // Resolve the empty (Auto) setting only on a copy for one model request.
  enum class EffortTask { Quick, Conversation, Analysis, Deep };
  // Return the preferred level; the request may need a supported alternative.
  QString useAutomaticEffort(EffortTask task, bool compactedText = false);
  bool useTightTextEffort();
  void useShortReplyEffort(bool plainChat);
  // For isolated, tool-free goal or difficulty reviews.
  void useReviewEffort();
  // For request-local, tool-free recovery and optional chat checkpoints.
  void useTextContinuationEffort();
  bool tightChatCheckpoint() const;
  void usePreflightEffort(bool afterTruncation);
  // Store the last resolved limit as well as the choice to follow the server.
  static constexpr int kDefaultContextTokens = 128000;
  static constexpr int kDefaultOutputTokens = 8192;
  int ContextTokens = kDefaultContextTokens;
  bool FollowModelContext = false;
  int OutputTokens = kDefaultOutputTokens;
  // Local presets do not imply permission to refresh from the server.
  bool UseModelDefaults = false;
  int TimeoutSeconds = 120;
  int MaxAgents = 4;
  int MaxDepth = 3;

  // Process-local text replay arm; not part of profile storage or identity.
  enum class ChatTrial { Control, Earlier, Retention, RequestsOnly };
  ChatTrial Trial = ChatTrial::Control;
  QString protocolName() const;
  QUrl endpoint() const;
  QUrl modelsEndpoint() const;
  QString identity() const;
  qint64 compactionThreshold() const;
  int compactionOutputTokens(bool afterTruncation = false) const;
  QJsonObject toJson() const;
  bool validate(QString &error, bool requireModel = true) const;
  /// Whether an API key may travel to this profile's server: over HTTPS, or
  /// over plain HTTP only to this computer.
  bool carriesKeysSafely() const;
  /// Whether \p first and \p second address the same server (scheme, host
  /// and port), to which a saved API key belongs.
  static bool sameServer(const QString &first, const QString &second);
  static std::optional<ModelProfile> fromJson(const QJsonObject &value,
                                              QString &error);
};

namespace model_limits {
// Bound local shortcuts, not the difficulty of an unrecognized question.
inline constexpr qsizetype kQuickChatCharacters = 128;
inline constexpr int kLinkedConstraintCount = 2;
// One-shot focus is repeated in each summary segment, never the answer.
inline constexpr int kCompactFocusCharacters = 1024;
// One optional classification before an ambiguous answer, not a tool turn.
inline constexpr qsizetype kEffortJudgeCharacters = 2048;
inline constexpr int kEffortJudgeOutputTokens = 128;
inline constexpr int kEffortJudgeSeconds = 8;
// Read-review study only. Round the previous serial arm's P95 summed
// first-progress wait (4164 ms) up to a whole second, per idle gap.
inline constexpr int kReadIdleNoticeMs = 5000;
inline constexpr qint64 kMaxResponseBytes = 16 * 1024 * 1024;
inline constexpr qint64 kMaxEventBytes = 8 * 1024 * 1024;
// A 256k completion can repeat hundreds of bytes of SSE metadata per token.
// Chat Completions and Responses budget up to 1 KiB per frame separately
// from decoded output. Idle Responses framing still has the body limit.
inline constexpr qint64 kMaxChatStreamBytes = 256 * 1024 * 1024;
// DeepSeek can send queue comments for up to ten minutes before inference.
inline constexpr int kDeepSeekQueueMs = 10 * 60 * 1000;
// Automatic preflight is optional. It gets at most one configured idle
// interval (capped at 30 s) across all segments, corrections and waits.
inline constexpr int kPreflightLimitMs = 30 * 1000;
// Opt-in experiment. Only spend part of an already due preflight waiting
// for an identical summary. This is not another request or idle timeout.
inline constexpr int kPreviewJoinMs = 250;
// Bound the entire plain reply, including preflight, backoff and continuation.
// Leave room for a 256k answer at about 20 tokens/s plus the initial wait.
inline constexpr int kMaxChatTurnMs = 4 * 60 * 60 * 1000;
// A plain reply may span four output windows. Shortening a reasoning-only
// first response uses one follow-up too; further requests require new text.
inline constexpr int kMaxTextFollowups = 3;
// Ask for a small exact overlap on a word boundary, not a full replay.
inline constexpr int kContinuationTailCharacters = 24;
inline constexpr qint64 kMaxCredentialBytes = 16 * 1024;
// RFC 8628 §3.5 and the providers' device authorization contracts.
inline constexpr int kDevicePollSeconds = 5;
inline constexpr int kDeviceSlowDownSeconds = 5;
inline constexpr int kDeviceSeconds = 300;
inline constexpr int kSubscriptionAuthTimeoutMs = 30000;
inline constexpr int kRevokeTimeoutMs = 5000;
inline constexpr int kRefreshAheadSeconds = 60;
inline constexpr int kAccessSeconds = 3600;
inline constexpr auto kGrokApi = "https://api.x.ai/v1";
inline constexpr auto kGrokModel = "grok-4.7";
inline constexpr auto kOpenCodeApi = "https://opencode.ai/inference/go";
inline constexpr auto kOpenCodeModel = "kimi-k3";
inline constexpr int kConnectionTestOutputTokens = 1024;
inline constexpr int kContextLookupTimeoutMs = 8000;
inline constexpr int kStartupContextReuseMs = 15000;
inline constexpr int kContextEnvelopeTokens = 256;
// After exhausting checkpoint correction, defer up to two small follow-ups
// on the same history. Retry a temporary service failure one turn sooner.
inline constexpr int kCheckpointBackoffTurns = 2;
// Compact before the input allowance fills, leaving room for the summary
// request itself. Keep recent complete exchanges only within the target.
inline constexpr int kAutoCompactPercent = 80;
// Require one input allowance of uncached replay and a current miss covering
// at least this fraction of the allowance. Capacity counts all input.
inline constexpr int kReplayHistoryPercent = 25;
inline constexpr int kCompactTargetPercent = 50;
// Reserve part of retained history for exact earlier user requests.
inline constexpr int kCompactUserPercent = 25;
// For an oversized public request, bound each edge and the intervening
// source span separately. The serialized retention budget still wins.
inline constexpr int kChatExcerptCharacters = 256;
// Model-selected sentences share the middle span; the local fallback
// limits each candidate to an equal share.
inline constexpr int kChatRevisionExcerpts = 4;
// Keep the latest exchanges intact; only older public replies with a
// transcript source are candidates for a temporary, tool-free projection.
inline constexpr int kFullRecentReplies = 2;
inline constexpr int kTrialUserPercent = 40;
inline constexpr int kTrialAutoCompactPercent = 70;
inline constexpr int kCompactOutputTokens = 4096;
// Target the visible handoff at half the ordinary completion allowance.
// Reasoning headroom and truncation retries must not enlarge this target.
inline constexpr int kCheckpointTargetTokens = kCompactOutputTokens / 2;
// At this allowance DeepSeek can spend an entire summary or a routine
// answer after compaction on reasoning. Leave room to close summary JSON.
inline constexpr int kTightTextOutputTokens = 128;
inline constexpr int kTightCheckpointTarget = kTightTextOutputTokens / 2;
// Reasoning and checkpoint text share the same completion budget.
inline constexpr int kReasoningCompactOutputTokens = 16384;
inline constexpr int kCompactOutputDivisor = 8;
// A local heuristic, not a provider tokenizer or an exact context guarantee.
inline constexpr int kEstimatedBytesPerToken = 3;
// Smaller of the two public prose overestimates in
// deepSeekCompressionMeasurements (rounded down). Only a soft decision, never a
// discount on the hard wire budget.
inline constexpr int kColdProseSavingPercent = 20;
inline constexpr int kRunAutosaveMs = 1000;
inline constexpr int kStreamUiUpdateMs = 40;
inline constexpr int kOutputRateSampleMs = 500;
// A request that got no answer is sent again this many times, after a pause
// that doubles from the first and never exceeds the last. A research step,
// which no person waits on reply by reply, is sent again more often: its
// pauses add up to 90 seconds of a busy or failing service, a plain chat's
// to 6.
inline constexpr int kTransientRetries = 2;
inline constexpr int kResearchTransientRetries = 6;
inline constexpr int kTransientRetryDelayMs = 2000;
inline constexpr int kTransientRetryMaxDelayMs = 30000;
inline constexpr int kProcessExitWaitMs = 1000;
inline constexpr int kMaxToolTextCharacters = 65536;
inline constexpr int kToolSearchResultCount = 4;
} // namespace model_limits
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_MODELS_MODELPROFILE_H
