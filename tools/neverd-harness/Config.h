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
inline constexpr int kStorageVersion = 1;
inline constexpr qint64 kMaxStateBytes = 8 * 1024 * 1024;
inline constexpr qint64 kMaxPreviewBytes = 256 * 1024;
// An execution row carries at most this much of a tool's result; the whole
// result stays in the run's record and its evidence. Rows travel to the
// window together, so the protocol's frame limit allows thousands of them.
inline constexpr qint64 kMaxExecutionResultBytes = 8 * 1024;
inline constexpr int kFunctionContextSourceLines = 50;
inline constexpr int kFunctionContextPreviewLines = 10;
inline constexpr qsizetype kFunctionContextPreviewCharacters = 1200;
inline constexpr int kFunctionContextReferenceRows = 12;
inline constexpr int kMaxFunctionContexts = 8;
// Keep the total row allowance of one eight-filter group. Larger requests
// share that allowance across at most four groups on the same revision.
inline constexpr int kStringFilterGroupSize = 8;
inline constexpr int kMaxStringFilterTerms = 4 * kStringFilterGroupSize;
inline constexpr int kProjectSearchPage = 80;
inline constexpr int kProjectSearchExcerpt = 320;
inline constexpr int kScriptSeconds = 10;
inline constexpr int kScriptMemoryMiB = 64;
inline constexpr int kScriptOutputBytes = 48 * 1024;
inline constexpr int kDraftSaveDelayMs = 500;
// Windows caption drag starts after one logical pixel of click jitter.
inline constexpr int kTitleDragThresholdPx = 2;
inline constexpr int kCaptureSettleMs = 200;
// How long a second start waits to reach the window already running.
inline constexpr int kInstanceProbeMs = 500;
inline constexpr int kChatTitleCharacters = 24;
// A single optional request labels each new desktop conversation.
inline constexpr int kTitleQuestionCharacters = 4096;
inline constexpr int kTitleOutputTokens = 256;
inline constexpr int kTitleTimeoutSeconds = 20;
inline constexpr qint64 kDefaultGoalTokens = 100000;
inline constexpr int kDefaultGoalRounds = 20;
// Memory maintenance waits for an idle interaction, outside foreground work.
inline constexpr int kMemoryIdleDelayMs = 15000;
// Retrieval is a compact index. Complete records are fetched with read_memory.
inline constexpr int kMemoryRecallCharacters = 6000;
inline constexpr int kMemoryIndexExcerptCharacters = 240;
// Bound the extraction input to one completed exchange, never a full session.
inline constexpr int kMemorySourceCharacters = 24000;
// Memory text replaces the configured API key only when it is at least this
// long; shorter placeholders would match ordinary text.
inline constexpr int kMinRedactedCredentialLength = 8;
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_CONFIG_H
