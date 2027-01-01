//===- Config.h - Harness application storage policy ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Versioned local storage and presentation limits for the Harness application.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_CONFIG_H
#define NEVERD_TOOLS_HARNESS_CONFIG_H

#include <QtGlobal>

namespace neverd::harness {
// Synchronous, study-only enumeration of explicitly bounded integer tuples.
inline constexpr int kCountQueryCharacters = 1024;
inline constexpr int kCountMagnitude = 1'000'000;
inline constexpr int kCountPopulation = 65'536;
inline constexpr int kCountTermVisits = 1'000'000;

// Tool names are shared by the model adapters and the stdio gateway.
inline constexpr int kPublicToolNameCharacters = 64;
// Local, model-chosen names in one conversation, not provider call IDs.
inline constexpr int kSubagentNameCharacters = 64;
inline constexpr int kSubagentBriefCharacters = 512;
inline constexpr int kSubagentListPage = 40;
// Explicitly shared labels and live cards, never excerpts from a chat.
inline constexpr int kWorkTopicCharacters = 96;
inline constexpr qsizetype kWorkCardLimit = 3;
// Optional NeverD Collab v1 channel. The wire limit allows JSON escaping.
inline constexpr int kCollabMessageBytes = 8192;
inline constexpr int kCollabProfileBytes = 16 * 1024;
inline constexpr int kCollabTokenCharacters = 64;
inline constexpr int kCollabPageSize = 32;
inline constexpr int kCollabPageBytes = 2 * 1024 * 1024;
inline constexpr int kCollabPollSeconds = 15;
inline constexpr int kCollabPollBackoffMs = 250;
inline constexpr int kCollabTimeoutMs = 35'000;
// A per-chat grant always limits rounds. Monetary limits are opt-in; no
// provider price is inferred when a grant omits the budget and rate.
inline constexpr int kCollabDefaultRounds = 4;
inline constexpr int kCollabMaxRounds = 32;
inline constexpr int kCollabAgentOutputTokens = 1024;
inline constexpr int kCollabMaxRateMillis =
    100'000'000; // USD mills per million tokens
inline constexpr qint64 kCollabMaxBudgetMicros = 100'000'000'000;
inline constexpr int kCollabPollRetries = 3;
inline constexpr int kCollabPeerWaitMs = 180'000;
// Only the latest delivery per expert goes in the chat's compact inbox.
// The run audit and named transcript retain the full result.
inline constexpr int kExpertNoteCharacters = 4096;
// Zero means no cumulative cap. Per-request and script timeouts still apply.
inline constexpr int kDefaultExpertAttempts = 0;
inline constexpr qint64 kDefaultExpertTokens = 0;
// Optional wall clock for one answer, including time in the team queue.
inline constexpr int kDefaultExpertSeconds = 0;
inline constexpr int kToolNameDigestCharacters = 12;
inline constexpr int kToolProcessPollMs = 20;
// Claude and Copilot report pending while a stdio server starts.
inline constexpr int kClientStatusPollMs = 250;
// Presentation only. Silence is not a timeout or a reason to retry.
inline constexpr int kQuietRunMs = 15000;
inline constexpr int kStorageVersion = 1;
// Normalize screenshots in the GUI before they cross the CLI frame boundary.
inline constexpr int kImagesPerInput = 8;
inline constexpr int kImageMaxSide = 4096;
inline constexpr qint64 kImageInputPixels = 40'000'000;
inline constexpr qint64 kImageSourceBytes = 32 * 1024 * 1024;
inline constexpr qint64 kImageStoredBytes = 4 * 1024 * 1024;
inline constexpr qint64 kImagesPerRequestBytes = 32 * 1024 * 1024;
inline constexpr qint64 kMaxStateBytes = 8 * 1024 * 1024;
// Base64 client file plus restore metadata, optionally sealed and Base64
// encoded once more for the text-only private storage boundary.
inline constexpr qint64 kMaxClientBackupBytes = 2 * kMaxStateBytes;
// Count the newest snapshot too. Each retained version may contain an
// entire client file, so bound disk usage per registration.
inline constexpr int kDefaultClientBackupVersions = 10;
inline constexpr int kMaxClientBackupVersions = 50;
// Metadata only. Removing an operation never removes a client snapshot.
inline constexpr int kMaxClientRestoreBatches = 50;
// A session is still materialized for editing and export. Bound the total
// independently of the size of each atomic state file.
inline constexpr qint64 kMaxTranscriptBytes = 128 * 1024 * 1024;
namespace wire {
// The line limit includes the newline. Only a negotiated history update can
// span lines, allowing one additional frame for its enclosing metadata.
inline constexpr qsizetype kMaxFrameBytes = 16 * 1024 * 1024;
inline constexpr qsizetype kMaxTranscriptUpdateBytes =
    kMaxTranscriptBytes + kMaxFrameBytes;
} // namespace wire
inline constexpr qint64 kMaxPreviewBytes = 256 * 1024;
// The opt-in editor keeps the original bytes in each tab for comparison.
// The chat preview and its context attachment limits remain independent.
inline constexpr qint64 kMaxEditorBytes = 2 * 1024 * 1024;
// Live positions kept across the editor's two directions, not file snapshots.
inline constexpr int kEditorNavigationLocations = 50;
// A page of the editor's commit history, newest first.
inline constexpr int kGitHistoryPageSize = 40;
// One Git command (including hooks and explicit remote operations).
inline constexpr int kGitCommandTimeoutMs = 120000;
// A prefix is enough to distinguish a script header or a document signature.
inline constexpr qsizetype kSourceLanguageProbeCharacters = 4096;
// Qt retries the remaining word at each visual break. In a highlighted,
// minified line those rescans dominate layout. Switch to character wrapping
// after a 4K run without whitespace; never shorten or split the source.
inline constexpr qsizetype kMaxPreviewWordCharacters = 4096;
// An execution row carries at most this much of a tool's result; the whole
// result stays in the run's record and its evidence. Rows travel to the
// window together, so the protocol's frame limit allows thousands of them.
inline constexpr qint64 kMaxExecutionResultBytes = 8 * 1024;
inline constexpr int kFunctionContextSourceLines = 50;
inline constexpr int kFunctionContextPreviewLines = 10;
inline constexpr qsizetype kFunctionContextPreviewCharacters = 1200;
inline constexpr int kFunctionContextReferenceRows = 12;
inline constexpr int kMaxFunctionContexts = 8;
// A conversation's instructions name the objects of a project this small;
// a larger one is listed on request.
inline constexpr int kObjectRosterSize = 8;
inline constexpr int kObjectRosterNameCharacters = 80;
// After a person asserts ARM or Thumb function modes, the window shows what
// the first of those functions now begin with.
inline constexpr int kFunctionModePreviewFunctions = 16;
inline constexpr int kFunctionModePreviewInstructions = 3;
// Keep the total row allowance of one eight-filter group. Larger requests
// share that allowance across at most four groups on the same revision.
inline constexpr int kStringFilterGroupSize = 8;
inline constexpr int kMaxStringFilterTerms = 4 * kStringFilterGroupSize;
inline constexpr int kProjectSearchPage = 80;
inline constexpr int kProjectSearchExcerpt = 320;
// Keep a prefix of each command stream or HTTP body in the model transcript.
inline constexpr qsizetype kHostResultBytes = 64 * 1024;
// Brute-force checks that ran into a 10 s limit in recorded analysis runs
// finished in 11 to 37 s when replayed; a few never finish.
inline constexpr int kScriptSeconds = 60;
inline constexpr int kScriptMemoryMiB = 64;
inline constexpr int kScriptOutputBytes = 48 * 1024;
// Copy check of a script's literals against the records of its task. An
// integer literal counts as data from four bytes, a leading zero digit aside,
// and a typed table from eight bytes.
inline constexpr qsizetype kLiteralMinHexDigits = 7;
inline constexpr qsizetype kLiteralMinRunBytes = 8;
// A compared value holds at least this many different bytes, and at least
// half its length: padding, masks and counters resemble each other.
inline constexpr qsizetype kLiteralMinDistinctBytes = 3;
// Equal bytes required on each side of a differing byte, and around it in
// all, before a typed run counts as a copy of a recorded one.
inline constexpr qsizetype kLiteralSideBytes = 3;
inline constexpr qsizetype kLiteralMatchBytes = 7;
// Bytes shown on each side of a differing byte.
inline constexpr qsizetype kLiteralShownSideBytes = 4;
// Alignments tried for one three-byte sequence that a record repeats.
inline constexpr qsizetype kLiteralAnchorPlaces = 64;
// Work bounds: record text and typed data compared for one script.
inline constexpr qsizetype kLiteralRecordCharacters = 256 * 1024;
inline constexpr qsizetype kLiteralScriptBytes = 16 * 1024;
inline constexpr qsizetype kLiteralScriptIntegers = 256;
// An integer this close to an address a record names is itself an address.
inline constexpr quint64 kLiteralAddressSlack = 1024 * 1024;
// Differences named in one refusal.
inline constexpr qsizetype kLiteralReportedSlips = 4;
// Keep enough neighbouring text to distinguish repeated rendered quotes.
// Both budgets count UTF-16 code units, as in QTextDocument.
inline constexpr qsizetype kPassageContextCharacters = 32;
inline constexpr int kDraftSaveDelayMs = 500;
// Windows caption drag starts after one logical pixel of click jitter.
inline constexpr int kTitleDragThresholdPx = 2;
inline constexpr int kCaptureSettleMs = 200;
// How long a second start waits to reach the window already running.
inline constexpr int kInstanceProbeMs = 500;
inline constexpr int kChatTitleCharacters = 24;
// Automatic titles are short excerpts. Allow the full technical name in a
// manual title, with the same 200-character budget as Claude Code /rename.
inline constexpr int kManualTitleCharacters = 200;
// A single optional request labels each new desktop conversation. Its output
// allowance covers a reasoning model's thought as well as the title: such a
// model spent several hundred tokens before writing 24 characters.
inline constexpr int kTitleQuestionCharacters = 4096;
inline constexpr int kTitleOutputTokens = 1024;
inline constexpr int kTitleTimeoutSeconds = 20;
// Zero keeps metering without a cumulative cap. Each goal still has a
// positive round limit, independent of the model's per-request limits.
inline constexpr qint64 kDefaultGoalTokens = 0;
inline constexpr int kDefaultGoalRounds = 256;
// A review is a separate, tool-free request, not a new work round.
inline constexpr int kGoalReviewLimit = 3;
inline constexpr int kGoalReviewOutputTokens = 2048;
// One opt-in second opinion; enough space for reasoning and a short review.
inline constexpr int kAdvisorOutputTokens = 4096;
inline constexpr int kGoalStallRounds = 3;
// Goal counters must round-trip through the JSON state and QML numbers.
inline constexpr qint64 kMaxGoalCounter = (qint64{1} << 53) - 1;
// Memory maintenance waits for an idle interaction, outside foreground work.
inline constexpr int kMemoryIdleDelayMs = 15000;
// UTF-8 byte cap on the initial memory block and on a compact search index.
// Only read_memory expands individual records with their source attribution.
inline constexpr int kMemoryRecallBytes = 6000;
inline constexpr int kMemoryIndexExcerptCharacters = 240;
// One hit in a topic key/title outweighs a few incidental body matches.
inline constexpr int kMemoryTitleMatchWeight = 4;
// Bound the extraction input to one completed exchange, never a full session.
inline constexpr int kMemorySourceCharacters = 24000;
// Memory text replaces the configured API key only when it is at least this
// long; shorter placeholders would match ordinary text.
inline constexpr int kMinRedactedCredentialLength = 8;
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_CONFIG_H
